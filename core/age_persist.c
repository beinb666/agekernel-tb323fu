#include "age/persist.h"
#include "age/spinlock.h"

#define AGE_PERSIST_SLOT_MAGIC 0x53454741U
#define AGE_PERSIST_COMMITTED 0x434f4d4dU

struct age_persist_header {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t slot_size;
    uint32_t slot_count;
    uint32_t checksum;
};

struct age_persist_slot_header {
    uint32_t magic;
    uint32_t record;
    uint64_t generation;
    uint32_t size;
    uint32_t checksum;
    uint32_t committed;
    uint32_t reserved;
};

static bool age_persist_lock(struct age_persist_store *store)
{
    if (!age_bounded_lock_acquire(&store->lock, AGE_LOCK_SPIN_LIMIT)) {
        __atomic_fetch_add(&store->lock_timeouts, 1U, __ATOMIC_RELAXED);
        return false;
    }
    return true;
}

static void age_persist_unlock(struct age_persist_store *store)
{
    age_bounded_lock_release(&store->lock);
}

static void age_persist_zero(void *address, size_t size)
{
    uint8_t *bytes = address;

    while (size--)
        *bytes++ = 0;
}

static void age_persist_copy(void *destination,
                               const void *source,
                               size_t size)
{
    uint8_t *out = destination;
    const uint8_t *in = source;

    while (size--)
        *out++ = *in++;
}

static uint32_t age_persist_checksum(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint32_t hash = 2166136261U;

    while (size--) {
        hash ^= *bytes++;
        hash *= 16777619U;
    }
    return hash;
}

static struct age_persist_slot_header *age_persist_slot(
    struct age_persist_store *store,
    uint32_t index)
{
    return (struct age_persist_slot_header *)(
        store->base + sizeof(struct age_persist_header) +
        (size_t)index * AGE_PERSIST_SLOT_SIZE);
}

static bool age_persist_slot_valid(
    const struct age_persist_slot_header *slot)
{
    const uint8_t *payload = (const uint8_t *)(slot + 1);
    size_t capacity = AGE_PERSIST_SLOT_SIZE - sizeof(*slot);

    return slot->magic == AGE_PERSIST_SLOT_MAGIC &&
           slot->committed == AGE_PERSIST_COMMITTED &&
           slot->record != 0 && slot->size <= capacity &&
           age_persist_checksum(payload, slot->size) == slot->checksum;
}

age_status_t age_persist_init(struct age_persist_store *store,
                                  void *base,
                                  size_t size)
{
    struct age_persist_header *header;
    size_t required = sizeof(*header) +
                      AGE_PERSIST_SLOT_COUNT * AGE_PERSIST_SLOT_SIZE;
    uint32_t checksum;

    if (!store || !base || size < required)
        return AGE_EINVAL;
    age_persist_zero(store, sizeof(*store));
    store->base = base;
    store->size = size;
    header = (struct age_persist_header *)base;
    checksum = header->checksum;
    header->checksum = 0;
    if (header->magic != AGE_PERSIST_MAGIC ||
        header->version != AGE_PERSIST_VERSION ||
        header->struct_size != sizeof(*header) ||
        header->slot_size != AGE_PERSIST_SLOT_SIZE ||
        header->slot_count != AGE_PERSIST_SLOT_COUNT ||
        age_persist_checksum(header, sizeof(*header)) != checksum) {
        age_persist_zero(base, required);
        header->magic = AGE_PERSIST_MAGIC;
        header->version = AGE_PERSIST_VERSION;
        header->struct_size = sizeof(*header);
        header->slot_size = AGE_PERSIST_SLOT_SIZE;
        header->slot_count = AGE_PERSIST_SLOT_COUNT;
        header->checksum = 0;
        header->checksum = age_persist_checksum(header, sizeof(*header));
    } else {
        header->checksum = checksum;
    }
    return AGE_OK;
}

static struct age_persist_slot_header *age_persist_latest(
    struct age_persist_store *store,
    uint32_t record,
    uint32_t *index_out,
    bool *corrupt_out)
{
    struct age_persist_slot_header *latest = NULL;
    uint32_t index;

    if (corrupt_out)
        *corrupt_out = false;

    for (index = 0; index < AGE_PERSIST_SLOT_COUNT; ++index) {
        struct age_persist_slot_header *slot = age_persist_slot(store,
                                                                    index);

        if (slot->record != record)
            continue;
        if (!age_persist_slot_valid(slot)) {
            if (slot->magic == AGE_PERSIST_SLOT_MAGIC &&
                slot->committed == AGE_PERSIST_COMMITTED && corrupt_out)
                *corrupt_out = true;
            continue;
        }
        if (!latest || slot->generation > latest->generation) {
            latest = slot;
            if (index_out)
                *index_out = index;
        }
    }
    return latest;
}

age_status_t age_persist_read(struct age_persist_store *store,
                                  uint32_t record,
                                  void *buffer,
                                  size_t size)
{
    struct age_persist_slot_header *slot;
    bool corrupt;

    if (!store || !record || !buffer || !size)
        return AGE_EINVAL;
    if (!age_persist_lock(store))
        return AGE_ETIMEOUT;
    slot = age_persist_latest(store, record, NULL, &corrupt);
    if (!slot) {
        if (corrupt)
            __atomic_fetch_add(&store->corruption_events, 1U,
                               __ATOMIC_RELAXED);
        age_persist_unlock(store);
        return corrupt ? AGE_ECORRUPT : AGE_ENOENT;
    }
    if (slot->size != size) {
        age_persist_unlock(store);
        return AGE_EVERSION;
    }
    age_persist_copy(buffer, slot + 1, size);
    age_persist_unlock(store);
    return AGE_OK;
}

age_status_t age_persist_write(struct age_persist_store *store,
                                   uint32_t record,
                                   const void *buffer,
                                   size_t size)
{
    struct age_persist_slot_header *latest;
    struct age_persist_slot_header *target;
    uint32_t latest_index = 0;
    uint32_t target_index;
    uint64_t generation = 1;
    size_t capacity = AGE_PERSIST_SLOT_SIZE - sizeof(*target);
    bool corrupt;

    if (!store || !record || record > 2U || !buffer || !size ||
        size > capacity)
        return AGE_EINVAL;
    if (!age_persist_lock(store))
        return AGE_ETIMEOUT;
    latest = age_persist_latest(store, record, &latest_index, &corrupt);
    if (corrupt)
        __atomic_fetch_add(&store->corruption_events, 1U,
                           __ATOMIC_RELAXED);
    if (latest)
        generation = latest->generation + 1U;
    target_index = record == 1U ? 0U : 2U;
    if (latest && latest_index == target_index)
        ++target_index;
    else if (latest && latest_index == target_index + 1U)
        target_index = record == 1U ? 0U : 2U;
    if (target_index >= AGE_PERSIST_SLOT_COUNT) {
        age_persist_unlock(store);
        return AGE_ENOSPC;
    }
    target = age_persist_slot(store, target_index);
    age_persist_zero(target, AGE_PERSIST_SLOT_SIZE);
    target->magic = AGE_PERSIST_SLOT_MAGIC;
    target->record = record;
    target->generation = generation;
    target->size = size;
    age_persist_copy(target + 1, buffer, size);
    target->checksum = age_persist_checksum(target + 1, size);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    target->committed = AGE_PERSIST_COMMITTED;
    age_persist_unlock(store);
    return AGE_OK;
}
