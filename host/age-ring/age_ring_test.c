/* Userspace probe for the Arrogance control ring.
 *
 * Maps the IPC window exposed by age_ring_map and drives the ring the same
 * way a controller app would: put a request in a free slot, wait for the
 * resident to answer in place, read back status/response.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "age/ipc.h"

#define AGE_RING_DEVICE "/dev/ageipc"
#define AGE_RING_MAP_SIZE (12UL * 1024UL * 1024UL)

static uint64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static age_status_t ring_call(struct age_ipc_ring *ring, uint32_t opcode,
			      const void *request, uint32_t request_size,
			      void *response, uint32_t response_capacity,
			      uint32_t *response_size)
{
	uint32_t count = ring->slot_count;
	uint32_t index;
	uint32_t state;
	uint32_t actual;
	age_status_t status;
	uint64_t deadline;
	struct age_ipc_ring_slot *slot;
	uint32_t i;

	if (!count)
		return AGE_ESTATE;
	if (request_size > AGE_IPC_RING_SLOT_DATA_SIZE ||
	    response_capacity > AGE_IPC_RING_SLOT_DATA_SIZE)
		return AGE_EINVAL;

	/*
	 * The resident consumes whatever sits at its own `consumer` index and moves
	 * that cursor after each request, so the writer anchors on it too: that keeps
	 * both sides in sync even if an earlier writer (e.g. the boot CPU self-test)
	 * advanced the cursor without touching `producer`.
	 */
	index = __atomic_load_n(&ring->consumer, __ATOMIC_ACQUIRE);
	slot = &ring->slots[index % count];
	if (__atomic_load_n(&slot->state, __ATOMIC_ACQUIRE) != AGE_IPC_RING_FREE)
		return AGE_EBUSY;

	for (i = 0; i < request_size; ++i)
		slot->payload[i] = ((const uint8_t *)request)[i];
	slot->opcode = opcode;
	slot->sequence = index + 1U;
	slot->request_size = request_size;
	slot->response_size = 0U;
	slot->status = AGE_EPENDING;
	__atomic_store_n(&slot->state, AGE_IPC_RING_REQUEST, __ATOMIC_RELEASE);
	__atomic_store_n(&ring->producer, index + 1U, __ATOMIC_RELEASE);

	deadline = now_ms() + 2000U;
	for (;;) {
		state = __atomic_load_n(&slot->state, __ATOMIC_ACQUIRE);
		if (state == AGE_IPC_RING_RESPONSE)
			break;
		if (now_ms() >= deadline)
			return AGE_ETIMEOUT;
	}
	status = slot->status;
	actual = slot->response_size;
	if (actual > response_capacity || actual > AGE_IPC_RING_SLOT_DATA_SIZE) {
		status = AGE_ECORRUPT;
		actual = 0U;
	} else if (actual && response) {
		for (i = 0; i < actual; ++i)
			((uint8_t *)response)[i] = slot->payload[i];
	}
	if (response_size)
		*response_size = actual;
	__atomic_store_n(&slot->state, AGE_IPC_RING_FREE, __ATOMIC_RELEASE);
	return status;
}

int main(void)
{
	struct age_ipc_region *ipc;
	struct age_ipc_info info;
	uint32_t response_size = 0U;
	age_status_t status;
	int fd;
	void *map;

	fd = open(AGE_RING_DEVICE, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", AGE_RING_DEVICE, strerror(errno));
		return 1;
	}
	map = mmap(NULL, AGE_RING_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED,
		   fd, 0);
	if (map == MAP_FAILED) {
		fprintf(stderr, "mmap: %s\n", strerror(errno));
		return 1;
	}
	ipc = map;
	printf("ipc magic=%#x version=%u struct_size=%u runtime_state=%u\n",
	       ipc->magic, ipc->version, ipc->struct_size, ipc->runtime_state);
	printf("boot_generation=%llu resident_mpidr=%#llx\n",
	       (unsigned long long)ipc->boot_generation,
	       (unsigned long long)ipc->resident_mpidr);
	printf("ring slot_count=%u producer=%u consumer=%u\n",
	       ipc->control_ring.slot_count, ipc->control_ring.producer,
	       ipc->control_ring.consumer);

	status = ring_call(&ipc->control_ring, AGE_IPC_PING, NULL, 0U, NULL, 0U,
			   &response_size);
	printf("PING      -> status=%d response_size=%u\n", status, response_size);

	memset(&info, 0, sizeof(info));
	response_size = sizeof(info);
	status = ring_call(&ipc->control_ring, AGE_IPC_GET_INFO, NULL, 0U, &info,
			   sizeof(info), &response_size);
	printf("GET_INFO  -> status=%d response_size=%u\n", status, response_size);
	if (status == AGE_OK && response_size == sizeof(info)) {
		printf("  abi=%#x runtime=%u modules=%u\n", info.abi_version,
		       info.runtime_state, info.loaded_xox_modules);
		printf("  arena=%llu avail=%llu\n",
		       (unsigned long long)info.arena_size,
		       (unsigned long long)info.arena_available);
		printf("  xox_pool=%llu avail=%llu\n",
		       (unsigned long long)info.xox_pool_size,
		       (unsigned long long)info.xox_pool_available);
		printf("  module_heap=%llu avail=%llu limit=%llu\n",
		       (unsigned long long)info.module_heap_size,
		       (unsigned long long)info.module_heap_available,
		       (unsigned long long)info.module_memory_limit);
	}
	munmap(map, AGE_RING_MAP_SIZE);
	close(fd);
	return 0;
}
