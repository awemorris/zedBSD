/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for libc uname() release/version resolution: verifies sysctl
 * lookup (KERN_OSRELEASE / KERN_OSVERSION), fallback to /etc/os-release
 * when sysctl returns ENOENT, default values when neither is available,
 * and truncation at _UTSNAME_LENGTH (65 bytes including NUL).
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/uname-host-test.c -o build/uname-host-test && \
 *     ./build/uname-host-test
 */

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define _UTSNAME_LENGTH		65
#define UNAME_OS_RELEASE	"/etc/os-release"
#define UNAME_OS_RELEASE_SIZE	2048U

#define CTL_KERN		1
#define KERN_OSRELEASE		15
#define KERN_OSVERSION		16

#define KERN_SYS_open		1
#define KERN_SYS_read		2
#define KERN_SYS_close		3
#define KERN_SYS_sysctl		4

#define O_RDONLY		0
#define O_CLOEXEC		0

struct test_utsname {
	char sysname[_UTSNAME_LENGTH];
	char nodename[_UTSNAME_LENGTH];
	char release[_UTSNAME_LENGTH];
	char version[_UTSNAME_LENGTH];
	char machine[_UTSNAME_LENGTH];
};

static const char *stub_sysctl_release;
static const char *stub_sysctl_version;
static const char *stub_os_release_text;
static size_t stub_os_release_offset;
static int stub_open_fd = -1;

static intptr_t
call(
	unsigned number,
	uintptr_t arg0,
	uintptr_t arg1,
	uintptr_t arg2,
	uintptr_t arg3,
	uintptr_t arg4,
	uintptr_t arg5)
{
	(void)arg4;
	(void)arg5;
	if (number == KERN_SYS_sysctl) {
		const int *oid = (const int *)arg0;
		unsigned namelen = (unsigned)arg1;
		char *oldp = (char *)arg2;
		size_t *oldlenp = (size_t *)arg3;
		const char *val = NULL;
		size_t len;

		assert(namelen == 2U);
		assert(oid[0] == CTL_KERN);
		if (oid[1] == KERN_OSRELEASE)
			val = stub_sysctl_release;
		else if (oid[1] == KERN_OSVERSION)
			val = stub_sysctl_version;
		if (val == NULL) {
			errno = ENOENT;
			return -ENOENT;
		}
		len = strlen(val) + 1U;
		if (*oldlenp < len) {
			*oldlenp = len;
			errno = ENOMEM;
			return -ENOMEM;
		}
		memcpy(oldp, val, len);
		*oldlenp = len;
		return 0;
	}
	if (number == KERN_SYS_open) {
		const char *path = (const char *)arg0;

		assert(strcmp(path, UNAME_OS_RELEASE) == 0);
		if (stub_os_release_text == NULL) {
			errno = ENOENT;
			return -ENOENT;
		}
		stub_open_fd = 3;
		stub_os_release_offset = 0U;
		return stub_open_fd;
	}
	if (number == KERN_SYS_read) {
		int fd = (int)arg0;
		char *buf = (char *)arg1;
		size_t cap = (size_t)arg2;
		size_t total;
		size_t avail;

		assert(fd == stub_open_fd);
		total = strlen(stub_os_release_text);
		if (stub_os_release_offset >= total)
			return 0;
		avail = total - stub_os_release_offset;
		if (avail > cap)
			avail = cap;
		memcpy(buf, stub_os_release_text + stub_os_release_offset, avail);
		stub_os_release_offset += avail;
		return (intptr_t)avail;
	}
	if (number == KERN_SYS_close) {
		int fd = (int)arg0;

		assert(fd == stub_open_fd);
		stub_open_fd = -1;
		return 0;
	}
	return -ENOSYS;
}

static void
uname_field(
	const char *text,
	const char *key,
	char *value,
	size_t size)
{
	const char *line;
	const char *start;
	const char *end;
	size_t key_length;
	size_t length;
	int differs;

	key_length = strlen(key);
	line = text;
	for (;;) {
		if (*line == '\0')
			return;
		end = strchr(line, '\n');
		if (end == NULL)
			end = line + strlen(line);
		differs = 1;
		if ((size_t)(end - line) > key_length && line[key_length] == '=')
			differs = strncmp(line, key, key_length);
		if (differs == 0)
			break;
		if (*end == '\0')
			return;
		line = end + 1;
	}
	start = line + key_length + 1U;
	if (end - start >= 2 && start[0] == '"' && end[-1] == '"') {
		start++;
		end--;
	}
	length = (size_t)(end - start);
	if (length >= size)
		length = size - 1U;
	memcpy(value, start, length);
	value[length] = '\0';
}

static int
uname_sysctl_string(
	int leaf,
	char *dst,
	size_t dst_size)
{
	char buffer[256];
	int oid[2];
	size_t length;
	size_t copy_len;
	intptr_t error;

	if (dst_size == 0U)
		return 0;
	oid[0] = CTL_KERN;
	oid[1] = leaf;
	length = sizeof(buffer);
	error = call(KERN_SYS_sysctl, (uintptr_t)oid, 2U, (uintptr_t)buffer, (uintptr_t)&length, 0U, 0U);
	if (error != 0 || length == 0U)
		return 0;
	if (length > sizeof(buffer))
		length = sizeof(buffer);
	buffer[length - 1U] = '\0';
	copy_len = strlen(buffer);
	if (copy_len >= dst_size)
		copy_len = dst_size - 1U;
	memcpy(dst, buffer, copy_len);
	dst[copy_len] = '\0';
	return 1;
}

static void
uname_release(
	struct test_utsname *name)
{
	char text[UNAME_OS_RELEASE_SIZE];
	intptr_t count;
	size_t used;
	int have_release;
	int have_version;
	int saved;
	int fd;

	strcpy(name->release, "unknown");
	strcpy(name->version, "zedBSD");

	saved = errno;
	have_release = uname_sysctl_string(KERN_OSRELEASE, name->release, sizeof(name->release));
	have_version = uname_sysctl_string(KERN_OSVERSION, name->version, sizeof(name->version));
	if (have_release && have_version) {
		errno = saved;
		return;
	}

	fd = (int)call(KERN_SYS_open, (uintptr_t)UNAME_OS_RELEASE, O_RDONLY | O_CLOEXEC, 0, 0, 0, 0);
	if (fd < 0) {
		errno = saved;
		return;
	}

	used = 0;
	while (used < sizeof(text) - 1U) {
		count = call(KERN_SYS_read, fd, (uintptr_t)(text + used), sizeof(text) - 1U - used, 0, 0, 0);
		if (count <= 0)
			break;
		used += (size_t)count;
	}

	text[used] = '\0';
	(void)call(KERN_SYS_close, fd, 0, 0, 0, 0, 0);
	errno = saved;

	if (!have_release)
		uname_field(text, "ZEDBSD_RELEASE", name->release, sizeof(name->release));
	if (!have_version)
		uname_field(text, "ZEDBSD_VERSION", name->version, sizeof(name->version));
}

int
main(
	void)
{
	struct test_utsname u;
	char long_ver[100];

	/* (a) Kernel sysctl returns release and version. */
	memset(&u, 0, sizeof(u));
	stub_sysctl_release = "1.0.0";
	stub_sysctl_version = "zedBSD 1.0.0 (abc 2026-12-01)";
	stub_os_release_text = "ZEDBSD_RELEASE=9.9\nZEDBSD_VERSION=ignored\n";
	errno = EBADF;
	uname_release(&u);
	assert(errno == EBADF);
	assert(strcmp(u.release, "1.0.0") == 0);
	assert(strcmp(u.version, "zedBSD 1.0.0 (abc 2026-12-01)") == 0);

	/* (b) Sysctl returns ENOENT: falls back to /etc/os-release. */
	memset(&u, 0, sizeof(u));
	stub_sysctl_release = NULL;
	stub_sysctl_version = NULL;
	stub_os_release_text = "NAME=zedBSD\nZEDBSD_RELEASE=9.9\nZEDBSD_VERSION=\"zedBSD 9.9\"\n";
	errno = EINVAL;
	uname_release(&u);
	assert(errno == EINVAL);
	assert(strcmp(u.release, "9.9") == 0);
	assert(strcmp(u.version, "zedBSD 9.9") == 0);

	/* (c) Neither sysctl nor os-release available: defaults remain. */
	memset(&u, 0, sizeof(u));
	stub_sysctl_release = NULL;
	stub_sysctl_version = NULL;
	stub_os_release_text = NULL;
	errno = EPERM;
	uname_release(&u);
	assert(errno == EPERM);
	assert(strcmp(u.release, "unknown") == 0);
	assert(strcmp(u.version, "zedBSD") == 0);

	/* (d) Version longer than _UTSNAME_LENGTH (65) is truncated and NUL-terminated. */
	memset(&u, 0, sizeof(u));
	memset(long_ver, 'V', sizeof(long_ver) - 1U);
	long_ver[sizeof(long_ver) - 1U] = '\0';
	stub_sysctl_release = "1.0.0";
	stub_sysctl_version = long_ver;
	uname_release(&u);
	assert(strlen(u.version) == _UTSNAME_LENGTH - 1U);
	assert(u.version[_UTSNAME_LENGTH - 1U] == '\0');

	printf("uname-host-test: PASS\n");
	return 0;
}
