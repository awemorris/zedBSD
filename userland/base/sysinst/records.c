/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Installed unit records and SHA-256 helpers for sysinst.
 */

#include "sysinst.h"
#include "../common/sha256.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

void
su_records_hex(const uint8_t sha[32], char out[65])
{
	static const char hex[] = "0123456789abcdef";
	size_t i;

	for (i = 0U; i < 32U; i++) {
		out[i * 2U] = hex[(sha[i] >> 4) & 0xfU];
		out[i * 2U + 1U] = hex[sha[i] & 0xfU];
	}
	out[64] = '\0';
}

int
su_records_sha256_file(int dir_fd, const char *rel_path, uint8_t out[32])
{
	struct command_sha256_context ctx;
	uint8_t buf[8192];
	ssize_t n;
	int fd;

	fd = openat(dir_fd, rel_path, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	command_sha256_init(&ctx);
	for (;;) {
		n = read(fd, buf, sizeof(buf));
		if (n < 0) {
			int err = errno;
			close(fd);
			return err;
		}
		if (n == 0)
			break;
		if (command_sha256_update(&ctx, buf, (size_t)n) != 0) {
			close(fd);
			return EOVERFLOW;
		}
	}
	close(fd);
	command_sha256_final(&ctx, out);
	return 0;
}

int
su_records_read_unit_version(int root_fd, const char *unit_name, char *ver_out, size_t cap)
{
	char buf[4096];
	char *line;
	char *next;
	size_t name_len;
	ssize_t n;
	int fd;

	if (unit_name == NULL || ver_out == NULL || cap == 0U)
		return EINVAL;
	ver_out[0] = '\0';

	fd = openat(root_fd, "var/db/installer/units", O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	n = read(fd, buf, sizeof(buf) - 1U);
	close(fd);
	if (n < 0)
		return errno;
	buf[n] = '\0';

	name_len = strlen(unit_name);
	line = buf;
	while (line != NULL && *line != '\0') {
		next = strchr(line, '\n');
		if (next != NULL)
			*next++ = '\0';
		if (strncmp(line, unit_name, name_len) == 0 && line[name_len] == '\t') {
			snprintf(ver_out, cap, "%s", line + name_len + 1U);
			return 0;
		}
		line = next;
	}
	return ENOENT;
}

int
su_records_write_unit_version(int root_fd, const char *unit_name, const char *ver)
{
	char buf[4096];
	char out[4096];
	size_t out_len;
	size_t name_len;
	char *line;
	char *next;
	int found;
	int fd;
	ssize_t n;

	if (unit_name == NULL || ver == NULL)
		return EINVAL;

	buf[0] = '\0';
	fd = openat(root_fd, "var/db/installer/units", O_RDONLY | O_NOFOLLOW);
	if (fd >= 0) {
		n = read(fd, buf, sizeof(buf) - 1U);
		close(fd);
		if (n > 0)
			buf[n] = '\0';
	}

	out_len = 0U;
	out[0] = '\0';
	name_len = strlen(unit_name);
	found = 0;
	line = buf;
	while (line != NULL && *line != '\0') {
		next = strchr(line, '\n');
		if (next != NULL)
			*next++ = '\0';
		if (line[0] != '\0') {
			if (strncmp(line, unit_name, name_len) == 0 && line[name_len] == '\t') {
				int w = snprintf(out + out_len, sizeof(out) - out_len, "%s\t%s\n", unit_name, ver);
				if (w > 0)
					out_len += (size_t)w;
				found = 1;
			} else {
				int w = snprintf(out + out_len, sizeof(out) - out_len, "%s\n", line);
				if (w > 0)
					out_len += (size_t)w;
			}
		}
		line = next;
	}
	if (!found) {
		int w = snprintf(out + out_len, sizeof(out) - out_len, "%s\t%s\n", unit_name, ver);
		if (w > 0)
			out_len += (size_t)w;
	}

	fd = openat(root_fd, "var/db/installer/units.tmp", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (fd < 0)
		return errno;
	if (write(fd, out, out_len) != (ssize_t)out_len || fsync(fd) != 0) {
		int err = errno;
		close(fd);
		return err;
	}
	close(fd);
	if (renameat(root_fd, "var/db/installer/units.tmp", root_fd, "var/db/installer/units") != 0)
		return errno;
	return 0;
}
