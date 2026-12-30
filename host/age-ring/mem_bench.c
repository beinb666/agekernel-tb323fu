/*
 * 跨进程读取的「内核内」基线。
 *
 * paradise 的读是内核模块：解出 PFN 后经线性映射 memcpy（必要时才 vmap）。
 * 这段代码走的是 /proc/<pid>/mem 的 mem_rw 路径，同样在 Linux 内核里做
 * 页表遍历 + 拷贝，只是少了模块自己的 ioctl 与 PTE 拼装，因此可以作为
 * 「Linux 侧读取」的下界参照物，用来和 AGE 的物理窗口读取对比。
 *
 * 用法：mem_bench <pid> <offset> <len> <iters>
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc != 5) {
		fprintf(stderr, "usage: %s <pid> <offset> <len> <iters>\n", argv[0]);
		return 2;
	}

	char path[64];
	unsigned pid = (unsigned)strtoul(argv[1], NULL, 0);
	uint64_t offset = strtoull(argv[2], NULL, 0);
	size_t length = (size_t)strtoul(argv[3], NULL, 0);
	unsigned iterations = (unsigned)strtoul(argv[4], NULL, 0);
	uint8_t *buffer;

	if (!pid || !length || !iterations)
		return 2;

	snprintf(path, sizeof(path), "/proc/%u/mem", pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		perror("open mem");
		return 1;
	}

	buffer = malloc(length);
	if (!buffer)
		return 1;

	/* 预热一次，避免把首次缺页算进基准。 */
	if (pread(fd, buffer, length, (off_t)offset) != (ssize_t)length) {
		perror("pread");
		free(buffer);
		close(fd);
		return 1;
	}

	struct timespec start;
	struct timespec end;
	unsigned index;
	clock_gettime(CLOCK_MONOTONIC, &start);
	for (index = 0; index < iterations; ++index) {
		if (pread(fd, buffer, length, (off_t)offset) != (ssize_t)length) {
			perror("pread");
			break;
		}
	}
	clock_gettime(CLOCK_MONOTONIC, &end);

	uint64_t elapsed_ns = (uint64_t)(end.tv_sec - start.tv_sec) * 1000000000ULL +
		(uint64_t)(end.tv_nsec - start.tv_nsec);
	if (index) {
		uint64_t per_iter_ns = elapsed_ns / index;
		uint64_t pages = (length + 4095U) / 4096U;
		uint64_t kib_per_s = (uint64_t)length * index * 1000000000ULL /
			(elapsed_ns ? elapsed_ns : 1U) / 1024U;
		printf("mem_bench len=%zu iters=%u total_ms=%llu per_iter_us=%llu "
		       "per_page_us=%llu KiBps=%llu\n",
		       length, index,
		       (unsigned long long)(elapsed_ns / 1000000ULL),
		       (unsigned long long)(per_iter_ns / 1000ULL),
		       (unsigned long long)(per_iter_ns / pages / 1000ULL),
		       (unsigned long long)kib_per_s);
	}

	free(buffer);
	close(fd);
	return 0;
}
