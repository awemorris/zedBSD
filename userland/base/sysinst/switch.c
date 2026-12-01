/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Crash-safe journaled atomic switch for sysinst.
 */

#include "sysinst.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int
su_mkdir_p(int root_fd, const char *rel_path, uint32_t mode)
{
	char tmp[512];
	char *p;

	snprintf(tmp, sizeof(tmp), "%s", rel_path);
	for (p = tmp; *p != '\0'; p++) {
		if (*p == '/' && p != tmp) {
			*p = '\0';
			if (mkdirat(root_fd, tmp, (mode_t)(mode ? mode : 0755U)) != 0 && errno != EEXIST)
				return errno;
			*p = '/';
		}
	}
	if (mkdirat(root_fd, tmp, (mode_t)(mode ? mode : 0755U)) != 0 && errno != EEXIST)
		return errno;
	return 0;
}

static int
su_run_one(int root_fd, const struct su_op *op)
{
	char dst_alt[560];
	struct stat st;

	switch (op->kind) {
	case SU_OP_MKDIR:
		return su_mkdir_p(root_fd, op->dst, op->mode);
	case SU_OP_RENAME:
		if (renameat(root_fd, op->src, root_fd, op->dst) == 0)
			return 0;
		if (errno == ENOENT && fstatat(root_fd, op->dst, &st, AT_SYMLINK_NOFOLLOW) == 0)
			return 0;
		return errno;
	case SU_OP_RENAME_ETC_NEW:
		snprintf(dst_alt, sizeof(dst_alt), "%s.etc-new", op->dst);
		if (renameat(root_fd, op->src, root_fd, dst_alt) == 0)
			return 0;
		if (errno == ENOENT && fstatat(root_fd, dst_alt, &st, AT_SYMLINK_NOFOLLOW) == 0)
			return 0;
		return errno;
	case SU_OP_UNLINK:
		if (unlinkat(root_fd, op->dst, 0) == 0 || errno == ENOENT)
			return 0;
		return errno;
	case SU_OP_RMDIR:
		if (unlinkat(root_fd, op->dst, AT_REMOVEDIR) == 0 || errno == ENOENT || errno == ENOTEMPTY)
			return 0;
		return errno;
	case SU_OP_CHMOD:
		if (fchmodat(root_fd, op->dst, (mode_t)op->mode, AT_SYMLINK_NOFOLLOW) == 0 || errno == ENOENT)
			return 0;
		return errno;
	}
	return EINVAL;
}

int
su_switch_write_journal(int root_fd, const char *rel_path, const struct su_op *ops, size_t count)
{
	char tmp_path[512];
	char line[1200];
	size_t i;
	int fd;

	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", rel_path);
	fd = openat(root_fd, tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return errno;

	for (i = 0U; i < count; i++) {
		int len = snprintf(line, sizeof(line), "%d\t%u\t%s\t%s\n",
		    (int)ops[i].kind, ops[i].mode, ops[i].src, ops[i].dst);
		if (len < 0 || write(fd, line, (size_t)len) != len) {
			int err = errno;
			close(fd);
			return err;
		}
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

int
su_switch_run(int root_fd, const struct su_op *ops, size_t count)
{
	size_t i;
	int err;

	for (i = 0U; i < count; i++) {
		err = su_run_one(root_fd, &ops[i]);
		if (err != 0)
			return err;
	}
	return 0;
}

int
su_switch_resume(int root_fd, const char *journal_rel)
{
	FILE *fp;
	int fd;
	char line[1200];
	struct su_op op;
	int err;

	fd = openat(root_fd, journal_rel, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return (errno == ENOENT) ? 0 : errno;
	fp = fdopen(fd, "r");
	if (fp == NULL) {
		close(fd);
		return errno;
	}
	err = 0;
	while (fgets(line, sizeof(line), fp) != NULL) {
		char *t1 = strchr(line, '\t');
		char *t2;
		char *t3;
		char *nl;
		if (t1 == NULL)
			continue;
		*t1++ = '\0';
		t2 = strchr(t1, '\t');
		if (t2 == NULL)
			continue;
		*t2++ = '\0';
		t3 = strchr(t2, '\t');
		if (t3 == NULL)
			continue;
		*t3++ = '\0';
		nl = strchr(t3, '\n');
		if (nl != NULL)
			*nl = '\0';

		memset(&op, 0, sizeof(op));
		op.kind = (enum su_op_kind)atoi(line);
		op.mode = (uint32_t)strtoul(t1, NULL, 10);
		snprintf(op.src, sizeof(op.src), "%s", t2);
		snprintf(op.dst, sizeof(op.dst), "%s", t3);
		err = su_run_one(root_fd, &op);
		if (err != 0)
			break;
	}
	fclose(fp);
	if (err == 0)
		(void)unlinkat(root_fd, journal_rel, 0);
	return err;
}
