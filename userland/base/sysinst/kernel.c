/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Kernel installation and /boot/vmunix.old backup management.
 */

#include "sysinst.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int
su_copy_at(int root_fd, const char *src_rel, const char *dst_rel, uint32_t mode)
{
	uint8_t buf[8192];
	int sfd;
	int dfd;
	ssize_t n;

	sfd = openat(root_fd, src_rel, O_RDONLY | O_NOFOLLOW);
	if (sfd < 0)
		return errno;
	dfd = openat(root_fd, dst_rel, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, (mode_t)mode);
	if (dfd < 0) {
		int err = errno;
		close(sfd);
		return err;
	}
	for (;;) {
		n = read(sfd, buf, sizeof(buf));
		if (n < 0) {
			int err = errno;
			close(sfd);
			close(dfd);
			return err;
		}
		if (n == 0)
			break;
		if (write(dfd, buf, (size_t)n) != n) {
			int err = errno;
			close(sfd);
			close(dfd);
			return err;
		}
	}
	close(sfd);
	if (fsync(dfd) != 0) {
		int err = errno;
		close(dfd);
		return err;
	}
	close(dfd);
	return 0;
}

/*
 * Installs new_kernel_rel to boot/vmunix, backing up the previous kernel
 * to boot/vmunix.old only when its SHA-256 differs.
 */
int
su_kernel_apply(int root_fd, const char *new_kernel_rel)
{
	uint8_t cur_sha[32];
	uint8_t new_sha[32];
	int has_cur;
	int err;

	if (new_kernel_rel == NULL)
		return EINVAL;

	err = su_records_sha256_file(root_fd, new_kernel_rel, new_sha);
	if (err != 0)
		return err;

	has_cur = (su_records_sha256_file(root_fd, "boot/vmunix", cur_sha) == 0);
	if (has_cur && memcmp(cur_sha, new_sha, 32U) == 0)
		return 0;

	err = su_copy_at(root_fd, new_kernel_rel, "boot/vmunix.new", 0644U);
	if (err != 0)
		return err;

	if (has_cur) {
		if (unlinkat(root_fd, "boot/vmunix.old.tmp", 0) != 0 && errno != ENOENT)
			return errno;
		if (linkat(root_fd, "boot/vmunix", root_fd, "boot/vmunix.old.tmp", 0) != 0) {
			err = su_copy_at(root_fd, "boot/vmunix", "boot/vmunix.old.tmp", 0644U);
			if (err != 0)
				return err;
		}
		if (renameat(root_fd, "boot/vmunix.old.tmp", root_fd, "boot/vmunix.old") != 0)
			return errno;
	}

	if (renameat(root_fd, "boot/vmunix.new", root_fd, "boot/vmunix") != 0)
		return errno;
	return 0;
}

int
su_kernel_swap_previous(int root_fd)
{
	uint8_t old_sha[32];

	if (su_records_sha256_file(root_fd, "boot/vmunix.old", old_sha) != 0)
		return ENOENT;
	if (renameat(root_fd, "boot/vmunix", root_fd, "boot/vmunix.swap") != 0)
		return errno;
	if (renameat(root_fd, "boot/vmunix.old", root_fd, "boot/vmunix") != 0) {
		(void)renameat(root_fd, "boot/vmunix.swap", root_fd, "boot/vmunix");
		return errno;
	}
	if (renameat(root_fd, "boot/vmunix.swap", root_fd, "boot/vmunix.old") != 0)
		return errno;
	return 0;
}
