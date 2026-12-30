/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Put before every source file of the host test: /dev/pongtee and the two sysctls of the screen are pretended by fake_tee.c. */
#include <stddef.h>
#include <sys/types.h>
int fake_open(const char *path);
int fake_ioctl(int fd, unsigned long command, void *data);
int fake_close(int fd);
int fake_sysctl(const char *name, void *old, size_t *old_bytes, void *new_value, size_t new_bytes);
ssize_t fake_write(int fd, const void *data, size_t bytes);
#define TEE_OPEN fake_open
#define TEE_IOCTL fake_ioctl
#define TEE_CLOSE fake_close
#define SCREEN_SYSCTL fake_sysctl
#define SCREEN_WRITE fake_write
