/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for userland/desktop/libonline/keep.[ch] covering CORE-only
 * linking, path/name validation, duplicate suffixes, 10,000 files, deep trees,
 * 1 GiB sparse file streaming, ENOSPC at every write point, read-back EIO,
 * cancellation, symlink safety, and 24-hour stale staging cleanup.
 */

#include "userland/desktop/libonline/keep.h"
#ifndef OL_CORE_LINK_CHECK
#include "userland/desktop/libonline/tls.h"
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

static int test_failures;
static const char *hook_fail_point;
static int hook_fail_countdown;

int ol_keep_test_fail_hook(const char *point);

static void
do_check(
	int cond,
	int line,
	const char *expr)
{
	if (cond == 0) {
		fprintf(stderr, "FAIL line %d: %s\n", line, expr);
		test_failures++;
	}
}

int
ol_keep_test_fail_hook(
	const char *point)
{
	if (hook_fail_point != NULL && point != NULL && strcmp(hook_fail_point, point) == 0) {
		if (hook_fail_countdown <= 0) {
			hook_fail_point = NULL;
			return 1;
		}
		hook_fail_countdown--;
	}
	return 0;
}

static void
mkdir_p(
	const char *path)
{
	char tmp[PATH_MAX];
	char *p;

	(void)snprintf(tmp, sizeof(tmp), "%s", path);
	for (p = tmp + 1; *p != '\0'; p++) {
		if (*p == '/') {
			*p = '\0';
			(void)mkdir(tmp, 0700);
			*p = '/';
		}
	}
	(void)mkdir(tmp, 0700);
}

static int
count_part_dirs(
	const char *parent)
{
	DIR *dp;
	struct dirent *de;
	int cnt;

	dp = opendir(parent);
	if (dp == NULL)
		return -1;
	cnt = 0;
	while ((de = readdir(dp)) != NULL) {
		if (de->d_name[0] == '.' && strstr(de->d_name, ".part-") != NULL)
			cnt++;
	}
	(void)closedir(dp);
	return cnt;
}

static int
find_part_dir(
	const char *parent,
	char *out,
	size_t room)
{
	DIR *dp;
	struct dirent *de;

	dp = opendir(parent);
	if (dp == NULL)
		return 0;
	while ((de = readdir(dp)) != NULL) {
		if (de->d_name[0] == '.' && strstr(de->d_name, ".part-") != NULL) {
			(void)snprintf(out, room, "%s/%s", parent, de->d_name);
			(void)closedir(dp);
			return 1;
		}
	}
	(void)closedir(dp);
	return 0;
}

static void
read_file_exact(
	const char *path,
	char *buf,
	size_t room,
	size_t *len_out)
{
	int fd;
	ssize_t nr;

	*len_out = 0U;
	fd = open(path, O_RDONLY);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	nr = read(fd, buf, room);
	CHECK(nr >= 0);
	if (nr >= 0) {
		*len_out = (size_t)nr;
		if ((size_t)nr < room)
			buf[nr] = '\0';
	}
	(void)close(fd);
}

static void
test_validation_and_space(
	const char *base)
{
	char parent[PATH_MAX];
	struct ol_keep *k;
	struct statvfs svfs;
	uint64_t avail;
	int pfd;
	int err;

	(void)snprintf(parent, sizeof(parent), "%s/val", base);
	mkdir_p(parent);

	k = NULL;
	CHECK(ol_keep_open(NULL, "a", 0U, NULL, &k) == EINVAL);
	CHECK(ol_keep_open(parent, "", 0U, NULL, &k) == EINVAL);
	CHECK(ol_keep_open(parent, "..", 0U, NULL, &k) == EINVAL);
	CHECK(ol_keep_open(parent, "a/b", 0U, NULL, &k) == EINVAL);
	CHECK(ol_keep_open(parent, "a\nb", 0U, NULL, &k) == EINVAL);
	CHECK(ol_keep_open(parent, "x", 0U, NULL, NULL) == EINVAL);

	pfd = open(parent, O_RDONLY);
	CHECK(pfd >= 0);
	CHECK(fstatvfs(pfd, &svfs) == 0);
	(void)close(pfd);
	avail = (uint64_t)svfs.f_bavail * (uint64_t)(svfs.f_frsize > 0 ? svfs.f_frsize : svfs.f_bsize);
	if (avail < UINT64_MAX - (128ULL * 1024ULL * 1024ULL)) {
		err = ol_keep_open(parent, "too_big", avail, NULL, &k);
		CHECK(err == ENOSPC);
		CHECK(k == NULL);
	}

	err = ol_keep_open(parent, "valid", 1024U, NULL, &k);
	CHECK(err == 0);
	CHECK(ol_keep_directory(k, "") == EINVAL);
	CHECK(ol_keep_directory(k, "/abs") == EINVAL);
	CHECK(ol_keep_directory(k, "../escape") == EINVAL);
	CHECK(ol_keep_directory(k, "a/../b") == EINVAL);
	CHECK(ol_keep_directory(k, "a//b") == EINVAL);
	CHECK(ol_keep_directory(k, "a/") == EINVAL);
	CHECK(ol_keep_bytes(k, "../x.txt", "hi", 2U) == EINVAL);
	CHECK(ol_keep_bytes(k, "x\x01.txt", "hi", 2U) == EINVAL);
	CHECK(ol_keep_file(k, "badhash.txt", 0, 1U, "not64hex", 0) == EINVAL);
	ol_keep_abort(k);
	CHECK(count_part_dirs(parent) == 0);
}

static void
test_collisions_and_duplicates(
	const char *base)
{
	char parent[PATH_MAX];
	char name[256];
	char path[PATH_MAX * 2];
	char buf[64];
	size_t len;
	struct ol_keep *k;
	struct stat st;
	int i;

	(void)snprintf(parent, sizeof(parent), "%s/dup", base);
	mkdir_p(parent);

	/* Duplicate file names inside one folder and duplicate folder names. */
	for (i = 0; i < 3; i++) {
		CHECK(ol_keep_open(parent, "Unsent alice 2026-12-29", 64U, NULL, &k) == 0);
		if (i == 0) {
			CHECK(ol_keep_bytes(k, "msg.eml", "first", 5U) == 0);
			CHECK(ol_keep_bytes(k, "msg.eml", "second", 6U) == 0);
			CHECK(ol_keep_bytes(k, "plain", "p1", 2U) == 0);
			CHECK(ol_keep_bytes(k, "plain", "p2", 2U) == 0);
		} else {
			CHECK(ol_keep_bytes(k, "only.txt", "hi", 2U) == 0);
		}
		CHECK(ol_keep_finish(k, name, sizeof(name)) == 0);
		if (i == 0) {
			CHECK(strcmp(name, "Unsent alice 2026-12-29") == 0);
			(void)snprintf(path, sizeof(path), "%s/%s/msg.eml", parent, name);
			read_file_exact(path, buf, sizeof(buf), &len);
			CHECK(len == 5U && memcmp(buf, "first", 5U) == 0);
			(void)snprintf(path, sizeof(path), "%s/%s/msg (2).eml", parent, name);
			read_file_exact(path, buf, sizeof(buf), &len);
			CHECK(len == 6U && memcmp(buf, "second", 6U) == 0);
			(void)snprintf(path, sizeof(path), "%s/%s/plain (2)", parent, name);
			read_file_exact(path, buf, sizeof(buf), &len);
			CHECK(len == 2U && memcmp(buf, "p2", 2U) == 0);
			CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
		} else if (i == 1) {
			CHECK(strcmp(name, "Unsent alice 2026-12-29 (2)") == 0);
		} else {
			CHECK(strcmp(name, "Unsent alice 2026-12-29 (3)") == 0);
		}
	}
	CHECK(count_part_dirs(parent) == 0);
}

static void
test_many_files_and_deep_tree(
	const char *base)
{
	char parent[PATH_MAX];
	char name[256];
	char deep_path[PATH_MAX];
	char file_path[PATH_MAX * 3];
	struct ol_keep *k;
	struct stat st;
	int i;

	(void)snprintf(parent, sizeof(parent), "%s/many", base);
	mkdir_p(parent);

	/* 10,000 files across 100 directories + a 40-level deep path. */
	CHECK(ol_keep_open(parent, "ManyItems", 1024U * 1024U, NULL, &k) == 0);
	for (i = 0; i < 10000; i++) {
		char rel[64];
		char payload[32];
		int n;

		n = snprintf(payload, sizeof(payload), "item-%d", i);
		(void)snprintf(rel, sizeof(rel), "b%02d/f%04d.txt", i / 100, i);
		if (ol_keep_bytes(k, rel, payload, (size_t)n) != 0) {
			CHECK(0);
			ol_keep_abort(k);
			return;
		}
	}

	deep_path[0] = '\0';
	for (i = 0; i < 40; i++) {
		char seg[16];

		(void)snprintf(seg, sizeof(seg), "%sd%02d", i > 0 ? "/" : "", i);
		(void)strncat(deep_path, seg, sizeof(deep_path) - strlen(deep_path) - 1U);
	}
	(void)strncat(deep_path, "/leaf.bin", sizeof(deep_path) - strlen(deep_path) - 1U);
	CHECK(ol_keep_bytes(k, deep_path, "deepdata", 8U) == 0);

	CHECK(ol_keep_finish(k, name, sizeof(name)) == 0);
	CHECK(strcmp(name, "ManyItems") == 0);

	(void)snprintf(file_path, sizeof(file_path), "%s/%s/b99/f9999.txt", parent, name);
	CHECK(stat(file_path, &st) == 0 && st.st_size == 9);
	(void)snprintf(file_path, sizeof(file_path), "%s/%s/%s", parent, name, deep_path);
	CHECK(stat(file_path, &st) == 0 && st.st_size == 8);
	CHECK(count_part_dirs(parent) == 0);
}

static void
test_sparse_1gib_file(
	const char *base)
{
	char parent[PATH_MAX];
	char src_path[PATH_MAX];
	char dst_path[PATH_MAX * 2];
	char name[256];
	uint64_t one_gib;
	int sfd;
	struct ol_keep *k;
	struct stat st;
	char head[8];
	char tail[8];
	int dfd;

	one_gib = 1024ULL * 1024ULL * 1024ULL;
	(void)snprintf(parent, sizeof(parent), "%s/sparse", base);
	mkdir_p(parent);
	(void)snprintf(src_path, sizeof(src_path), "%s/src-sparse.bin", base);

	sfd = open(src_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	CHECK(sfd >= 0);
	if (sfd < 0)
		return;
	CHECK(write(sfd, "HEAD1234", 8U) == 8);
	CHECK(lseek(sfd, (off_t)(one_gib - 8ULL), SEEK_SET) == (off_t)(one_gib - 8ULL));
	CHECK(write(sfd, "TAIL5678", 8U) == 8);

	CHECK(ol_keep_open(parent, "SparseFolder", 1024U, NULL, &k) == 0);
	CHECK(ol_keep_file(k, "big.bin", sfd, one_gib, NULL, 1700000000LL) == 0);
	(void)close(sfd);
	CHECK(ol_keep_finish(k, name, sizeof(name)) == 0);

	(void)snprintf(dst_path, sizeof(dst_path), "%s/%s/big.bin", parent, name);
	CHECK(stat(dst_path, &st) == 0);
	CHECK((uint64_t)st.st_size == one_gib);
	CHECK(st.st_mtime == 1700000000);
	CHECK(st.st_blocks * 512LL < 1024LL * 1024LL);

	dfd = open(dst_path, O_RDONLY);
	CHECK(dfd >= 0);
	if (dfd >= 0) {
		CHECK(pread(dfd, head, 8U, 0) == 8 && memcmp(head, "HEAD1234", 8U) == 0);
		CHECK(pread(dfd, tail, 8U, (off_t)(one_gib - 8ULL)) == 8 && memcmp(tail, "TAIL5678", 8U) == 0);
		(void)close(dfd);
	}
}

static void
test_readback_corruption_and_symlinks(
	const char *base)
{
	char parent[PATH_MAX];
	char part_dir[PATH_MAX];
	char target_file[PATH_MAX * 2];
	char name[256];
	struct ol_keep *k;
	int fd;

	(void)snprintf(parent, sizeof(parent), "%s/corrupt", base);
	mkdir_p(parent);

	/* Mutate one byte inside staging tree before finish -> EIO, temp removed. */
	CHECK(ol_keep_open(parent, "VerifyFail", 64U, NULL, &k) == 0);
	CHECK(ol_keep_bytes(k, "data.txt", "original", 8U) == 0);
	CHECK(find_part_dir(parent, part_dir, sizeof(part_dir)) != 0);
	(void)snprintf(target_file, sizeof(target_file), "%s/data.txt", part_dir);
	fd = open(target_file, O_WRONLY);
	CHECK(fd >= 0);
	if (fd >= 0) {
		CHECK(pwrite(fd, "X", 1U, 0) == 1);
		(void)close(fd);
	}
	CHECK(ol_keep_finish(k, name, sizeof(name)) == EIO);
	ol_keep_abort(k);
	CHECK(count_part_dirs(parent) == 0);

	/* Symlink inside staging dir must be refused without following. */
	CHECK(ol_keep_open(parent, "SymTest", 64U, NULL, &k) == 0);
	CHECK(find_part_dir(parent, part_dir, sizeof(part_dir)) != 0);
	(void)snprintf(target_file, sizeof(target_file), "%s/sym", part_dir);
	CHECK(symlink("/etc/passwd", target_file) == 0);
	CHECK(ol_keep_bytes(k, "sym/evil", "abc", 3U) != 0);
	ol_keep_abort(k);
	CHECK(count_part_dirs(parent) == 0);
}

#ifdef OL_KEEP_TEST_HOOKS
static void
test_enospc_all_write_points(
	const char *base)
{
	static const char *const points[] = {
		"open_mkdir",
		"directory",
		"file_write",
		"file_truncate",
		"bytes_write",
		"finish_fsync_file",
		"finish_fsync_dir",
		"finish_rename"
	};
	char parent[PATH_MAX];
	char src_path[PATH_MAX];
	char name[256];
	size_t i;

	(void)snprintf(parent, sizeof(parent), "%s/enospc", base);
	mkdir_p(parent);
	(void)snprintf(src_path, sizeof(src_path), "%s/src.bin", base);
	{
		int fd = open(src_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		unsigned char zeros[128];

		CHECK(fd >= 0);
		memset(zeros, 0, sizeof(zeros));
		CHECK(write(fd, zeros, sizeof(zeros)) == (ssize_t)sizeof(zeros));
		(void)close(fd);
	}

	for (i = 0U; i < sizeof(points) / sizeof(points[0]); i++) {
		struct ol_keep *k;
		int sfd;
		int err;

		hook_fail_point = points[i];
		hook_fail_countdown = 0;
		k = NULL;
		err = ol_keep_open(parent, "FailSpot", 1024U, NULL, &k);
		if (strcmp(points[i], "open_mkdir") == 0) {
			CHECK(err == ENOSPC && k == NULL);
			CHECK(count_part_dirs(parent) == 0);
			continue;
		}
		CHECK(err == 0 && k != NULL);
		if (strcmp(points[i], "directory") == 0) {
			CHECK(ol_keep_directory(k, "sub") == ENOSPC);
			ol_keep_abort(k);
			CHECK(count_part_dirs(parent) == 0);
			continue;
		}
		if (strcmp(points[i], "file_write") == 0 || strcmp(points[i], "file_truncate") == 0) {
			sfd = open(src_path, O_RDONLY);
			CHECK(sfd >= 0);
			CHECK(ol_keep_file(k, "f.bin", sfd, 128U, NULL, 0) == ENOSPC);
			(void)close(sfd);
			ol_keep_abort(k);
			CHECK(count_part_dirs(parent) == 0);
			continue;
		}
		if (strcmp(points[i], "bytes_write") == 0) {
			CHECK(ol_keep_bytes(k, "b.txt", "hello", 5U) == ENOSPC);
			ol_keep_abort(k);
			CHECK(count_part_dirs(parent) == 0);
			continue;
		}
		CHECK(ol_keep_bytes(k, "sub/b.txt", "hello", 5U) == 0);
		err = ol_keep_finish(k, name, sizeof(name));
		CHECK(err == ENOSPC);
		ol_keep_abort(k);
		CHECK(count_part_dirs(parent) == 0);
	}
	hook_fail_point = NULL;
}
#endif

static void
test_sweep_stale_part_dirs(
	const char *base)
{
	char parent[PATH_MAX];
	char old_part[PATH_MAX * 2];
	char fresh_part[PATH_MAX * 2];
	char other_hidden[PATH_MAX * 2];
	char bad_part[PATH_MAX * 2];
	struct utimbuf ut;
	struct stat st;

	(void)snprintf(parent, sizeof(parent), "%s/sweep", base);
	mkdir_p(parent);
	(void)snprintf(old_part, sizeof(old_part), "%s/.Unsent.part-11111111-2222-4333-8444-555555555555", parent);
	(void)snprintf(fresh_part, sizeof(fresh_part), "%s/.Unsent.part-aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee", parent);
	(void)snprintf(other_hidden, sizeof(other_hidden), "%s/.keepme", parent);
	(void)snprintf(bad_part, sizeof(bad_part), "%s/.foo.part-not-a-uuid", parent);

	mkdir_p(old_part);
	mkdir_p(fresh_part);
	mkdir_p(other_hidden);
	mkdir_p(bad_part);

	ut.actime = time(NULL) - 90000;
	ut.modtime = time(NULL) - 90000;
	CHECK(utime(old_part, &ut) == 0);
	CHECK(utime(other_hidden, &ut) == 0);
	CHECK(utime(bad_part, &ut) == 0);

	ol_keep_sweep(parent);
	CHECK(stat(old_part, &st) != 0 && errno == ENOENT);
	CHECK(stat(fresh_part, &st) == 0);
	CHECK(stat(other_hidden, &st) == 0);
	CHECK(stat(bad_part, &st) == 0);
}

#ifndef OL_CORE_LINK_CHECK
static void
test_cancellation(
	const char *base)
{
	char parent[PATH_MAX];
	struct ol_cancel *c;
	struct ol_keep *k;
	char name[256];

	(void)snprintf(parent, sizeof(parent), "%s/cancel", base);
	mkdir_p(parent);

	c = NULL;
	CHECK(ol_cancel_new(&c) == 0);
	CHECK(ol_keep_open(parent, "CancelMe", 64U, c, &k) == 0);
	CHECK(ol_keep_bytes(k, "a.txt", "1234", 4U) == 0);
	ol_cancel_set(c);
	CHECK(ol_keep_bytes(k, "b.txt", "5678", 4U) == ECANCELED);
	CHECK(ol_keep_finish(k, name, sizeof(name)) == ECANCELED);
	ol_keep_abort(k);
	CHECK(count_part_dirs(parent) == 0);
	CHECK(ol_keep_open(parent, "CancelMe", 64U, c, &k) == ECANCELED);
	ol_cancel_free(c);
}
#endif

int
main(
	int argc,
	char **argv)
{
	const char *mode;
	const char *work;

	if (argc != 3) {
		fprintf(stderr, "usage: %s MODE DIR\n", argv[0]);
		return 2;
	}
	mode = argv[1];
	work = argv[2];
	mkdir_p(work);

	test_validation_and_space(work);
	test_collisions_and_duplicates(work);
	test_sweep_stale_part_dirs(work);

	if (strcmp(mode, "all") == 0) {
		test_many_files_and_deep_tree(work);
		test_sparse_1gib_file(work);
		test_readback_corruption_and_symlinks(work);
#ifdef OL_KEEP_TEST_HOOKS
		test_enospc_all_write_points(work);
#endif
#ifndef OL_CORE_LINK_CHECK
		test_cancellation(work);
#endif
	}

	if (test_failures != 0) {
		printf("online-keep: FAIL (%d)\n", test_failures);
		return 1;
	}
	printf("online-keep: PASS\n");
	return 0;
}
