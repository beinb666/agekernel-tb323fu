/* Minimal init_module wrapper for devices without an insmod binary. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef __NR_init_module
#define __NR_init_module 105
#endif

int main(int argc, char **argv)
{
	struct stat st;
	void *buf;
	ssize_t got;
	long rc;
	int fd;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <module.ko>\n", argv[0]);
		return 2;
	}
	fd = open(argv[1], O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		perror("open");
		return 1;
	}
	if (fstat(fd, &st) != 0 || st.st_size <= 0) {
		perror("fstat");
		return 1;
	}
	buf = malloc((size_t)st.st_size);
	if (!buf) {
		perror("malloc");
		return 1;
	}
	got = read(fd, buf, (size_t)st.st_size);
	if (got != st.st_size) {
		perror("read");
		return 1;
	}
	rc = syscall(__NR_init_module, buf, (unsigned long)st.st_size, "");
	if (rc != 0) {
		fprintf(stderr, "init_module: %s\n", strerror(errno));
		return 1;
	}
	printf("init_module: OK\n");
	return 0;
}
