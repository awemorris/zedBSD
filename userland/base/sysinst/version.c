/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * System version recording and comparison for sysinst.
 */

#include "sysinst.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int
su_read_all_at(int root_fd, const char *rel_path, char *buf, size_t cap, size_t *len_out)
{
	int fd;
	size_t total;
	ssize_t n;

	fd = openat(root_fd, rel_path, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	total = 0U;
	while (total + 1U < cap) {
		n = read(fd, buf + total, cap - 1U - total);
		if (n < 0) {
			int err = errno;
			close(fd);
			return err;
		}
		if (n == 0)
			break;
		total += (size_t)n;
	}
	close(fd);
	buf[total] = '\0';
	if (len_out != NULL)
		*len_out = total;
	return 0;
}

int
su_version_read(int root_fd, const char *rel_path, struct su_version *out)
{
	char buf[1024];
	char *line;
	char *next;
	int err;

	if (out == NULL || rel_path == NULL)
		return EINVAL;
	memset(out, 0, sizeof(*out));

	err = su_read_all_at(root_fd, rel_path, buf, sizeof(buf), NULL);
	if (err != 0)
		return err;

	line = buf;
	while (line != NULL && *line != '\0') {
		next = strchr(line, '\n');
		if (next != NULL)
			*next++ = '\0';
		if (strncmp(line, "tag=", 4) == 0) {
			snprintf(out->tag, sizeof(out->tag), "%s", line + 4);
		} else if (strncmp(line, "published=", 10) == 0) {
			snprintf(out->published, sizeof(out->published), "%s", line + 10);
		} else if (strncmp(line, "mtime=", 6) == 0) {
			out->mtime = strtoull(line + 6, NULL, 10);
		} else if (strncmp(line, "prerelease=", 11) == 0) {
			out->prerelease = atoi(line + 11);
		} else if (strncmp(line, "arch=", 5) == 0) {
			snprintf(out->arch, sizeof(out->arch), "%s", line + 5);
		} else if (strncmp(line, "kernel_sha256=", 14) == 0) {
			snprintf(out->kernel_sha256, sizeof(out->kernel_sha256), "%s", line + 14);
		}
		line = next;
	}
	return 0;
}

int
su_version_write(int root_fd, const char *rel_path, const struct su_version *ver)
{
	char tmp_path[512];
	char content[1024];
	int fd;
	int len;
	size_t written;

	if (ver == NULL || rel_path == NULL)
		return EINVAL;

	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", rel_path);
	len = snprintf(content, sizeof(content),
	    "tag=%s\npublished=%s\nmtime=%llu\nprerelease=%d\narch=%s\nkernel_sha256=%s\n",
	    ver->tag,
	    ver->published,
	    (unsigned long long)ver->mtime,
	    ver->prerelease ? 1 : 0,
	    ver->arch,
	    ver->kernel_sha256);
	if (len < 0 || (size_t)len >= sizeof(content))
		return ENAMETOOLONG;

	fd = openat(root_fd, tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (fd < 0)
		return errno;
	written = 0U;
	while (written < (size_t)len) {
		ssize_t n = write(fd, content + written, (size_t)len - written);
		if (n <= 0) {
			int err = (n < 0) ? errno : EIO;
			close(fd);
			return err;
		}
		written += (size_t)n;
	}
	if (fsync(fd) != 0) {
		int err = errno;
		close(fd);
		return err;
	}
	close(fd);

	if (renameat(root_fd, tmp_path, root_fd, rel_path) != 0)
		return errno;
	return 0;
}

/*
 * Compares two versions: < 0 if a < b, 0 if equal, > 0 if a > b.
 * Uses tarball mtime first when both are nonzero, then published ISO 8601 date,
 * then tag string.
 */
int
su_version_compare(const struct su_version *a, const struct su_version *b)
{
	if (a->mtime != 0U && b->mtime != 0U) {
		if (a->mtime < b->mtime)
			return -1;
		if (a->mtime > b->mtime)
			return 1;
	}
	if (a->published[0] != '\0' && b->published[0] != '\0') {
		int cmp = strcmp(a->published, b->published);
		if (cmp != 0)
			return cmp;
	}
	return strcmp(a->tag, b->tag);
}
