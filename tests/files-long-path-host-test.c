/*
 * Host safety test for long path handling in files' lower layer
 * (task.c, trash.c, clip.c) and UTF-8 boundary handling at 255-byte names.
 *
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

#include "ops.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int is_valid_utf8(const char *text);
static int make_dir_p(const char *path);
static int write_text_file(const char *path, const char *content);
static int file_exists(const char *path);
static int run_task_to_end(struct fm_task *task);
static int test_pre_detect_dest(const char *root);
static int test_pre_detect_second_source(const char *root);
static int test_mid_traversal_copy(const char *root);
static int test_mid_traversal_move(const char *root, const char *other_fs);
static int test_mid_traversal_delete(const char *root);
static int test_trash_and_clip_enametoolong(const char *root);
static int test_utf8_name_boundary(const char *root);

/*
 * Runs all long-path and UTF-8 boundary safety tests.
 */
int
main(
	int argc,
	char **argv)
{
	const char *root;
	const char *other_fs;
	int failures;

	if (argc < 2) {
		fprintf(stderr, "usage: %s WORK_DIR [OTHER_FS_DIR]\n", argv[0]);
		return 2;
	}

	root = argv[1];
	other_fs = NULL;
	if (argc >= 3 && argv[2][0] != '\0')
		other_fs = argv[2];

	failures = 0;

	if (test_pre_detect_dest(root) != 0)
		failures++;
	if (test_pre_detect_second_source(root) != 0)
		failures++;
	if (test_mid_traversal_copy(root) != 0)
		failures++;
	if (other_fs != NULL && test_mid_traversal_move(root, other_fs) != 0)
		failures++;
	if (test_mid_traversal_delete(root) != 0)
		failures++;
	if (test_trash_and_clip_enametoolong(root) != 0)
		failures++;
	if (test_utf8_name_boundary(root) != 0)
		failures++;

	if (failures != 0) {
		printf("files-long-path-host-test: FAIL (%d tests failed)\n", failures);
		return 1;
	}

	printf("files-long-path-host-test: PASS\n");
	return 0;
}

/* Validates that a NUL-terminated string contains only complete UTF-8 sequences. */
static int
is_valid_utf8(
	const char *text)
{
	const unsigned char *p;

	p = (const unsigned char *)text;
	while (*p != '\0') {
		if (*p < 0x80U) {
			p++;
		} else if ((*p & 0xe0U) == 0xc0U) {
			if ((p[1] & 0xc0U) != 0x80U)
				return 0;
			p += 2;
		} else if ((*p & 0xf0U) == 0xe0U) {
			if ((p[1] & 0xc0U) != 0x80U || (p[2] & 0xc0U) != 0x80U)
				return 0;
			p += 3;
		} else if ((*p & 0xf8U) == 0xf0U) {
			if ((p[1] & 0xc0U) != 0x80U || (p[2] & 0xc0U) != 0x80U || (p[3] & 0xc0U) != 0x80U)
				return 0;
			p += 4;
		} else {
			return 0;
		}
	}

	return 1;
}

/* Creates a directory and all missing parents without a 1024-byte cap. */
static int
make_dir_p(
	const char *path)
{
	char *copy;
	size_t i;
	int err;

	copy = strdup(path);
	if (copy == NULL)
		return ENOMEM;

	for (i = 1; copy[i] != '\0'; i++) {
		if (copy[i] != '/')
			continue;
		copy[i] = '\0';
		(void)mkdir(copy, 0755);
		copy[i] = '/';
	}

	err = mkdir(copy, 0755);
	if (err != 0 && errno != EEXIST) {
		err = errno;
		free(copy);
		return err;
	}

	free(copy);
	return 0;
}

/* Writes a small text file at path. */
static int
write_text_file(
	const char *path,
	const char *content)
{
	int fd;
	size_t len;
	ssize_t wr;

	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return errno;

	len = strlen(content);
	wr = write(fd, content, len);
	close(fd);
	if (wr < 0 || (size_t)wr != len)
		return EIO;

	return 0;
}

/* Reports whether a path exists via lstat. */
static int
file_exists(
	const char *path)
{
	struct stat st;

	if (lstat(path, &st) == 0)
		return 1;

	return 0;
}

/* Drives a task to completion. */
static int
run_task_to_end(
	struct fm_task *task)
{
	int guard;

	for (guard = 0; guard < 10000; guard++) {
		if (fm_task_step(task, 100) == 0)
			return 0;
	}

	return ETIMEDOUT;
}

/* Builds a nested directory path of approximately target_len bytes under base. */
static int
build_deep_dir(
	const char *base,
	size_t target_len,
	char *out,
	size_t out_size)
{
	size_t len;
	size_t remain;
	char seg[128];

	if (strlen(base) + 1U >= out_size)
		return ENAMETOOLONG;

	strcpy(out, base);
	while ((len = strlen(out)) + 2U < target_len) {
		remain = target_len - len - 1U;
		if (remain > 80U)
			remain = 80U;
		memset(seg, 'd', remain);
		seg[remain] = '\0';
		if (len + 1U + remain >= out_size)
			return ENAMETOOLONG;
		out[len] = '/';
		memcpy(out + len + 1U, seg, remain + 1U);
	}

	return make_dir_p(out);
}

/* Test 1: destination >= 1024 bytes is refused before starting and never truncates into sibling. */
static int
test_pre_detect_dest(
	const char *root)
{
	char base[2048];
	char wanted[2048];
	char truncated[2048];
	char src_file[2048];
	char wrong_file[2048];
	char *srcs[1];
	struct fm_task *task;
	int saved_errno;

	snprintf(base, sizeof(base), "%s/t1", root);
	if (build_deep_dir(base, 1030, wanted, sizeof(wanted)) != 0) {
		printf("t1: FAIL (setup wanted)\n");
		return 1;
	}

	memcpy(truncated, wanted, 1023);
	truncated[1023] = '\0';
	if (make_dir_p(truncated) != 0) {
		printf("t1: FAIL (setup truncated)\n");
		return 1;
	}

	snprintf(src_file, sizeof(src_file), "%s/hello.txt", base);
	if (write_text_file(src_file, "secret\n") != 0) {
		printf("t1: FAIL (setup src)\n");
		return 1;
	}

	srcs[0] = src_file;
	errno = 0;
	task = fm_task_new(FM_TASK_COPY, srcs, 1, wanted);
	saved_errno = errno;
	if (task != NULL) {
		(void)run_task_to_end(task);
		fm_task_free(task);
		snprintf(wrong_file, sizeof(wrong_file), "%s/hello.txt", truncated);
		printf("t1: FAIL (task started instead of refusing; wrong_folder=%d)\n", file_exists(wrong_file));
		return 1;
	}

	if (saved_errno != ENAMETOOLONG) {
		printf("t1: FAIL (errno=%d expected ENAMETOOLONG=%d)\n", saved_errno, ENAMETOOLONG);
		return 1;
	}

	snprintf(wrong_file, sizeof(wrong_file), "%s/hello.txt", truncated);
	if (file_exists(wrong_file)) {
		printf("t1: FAIL (file landed in truncated folder)\n");
		return 1;
	}

	printf("t1_pre_detect_dest: PASS\n");
	return 0;
}

/* Test 2: pre-detectable second source target >= 1024 prevents partial copy of first source. */
static int
test_pre_detect_second_source(
	const char *root)
{
	char base[2048];
	char dest[2048];
	char src1[2048];
	char src2[2048];
	char long_name[140];
	char copied1[2048];
	char *srcs[2];
	struct fm_task *task;
	int saved_errno;

	snprintf(base, sizeof(base), "%s/t2", root);
	if (build_deep_dir(base, 940, dest, sizeof(dest)) != 0) {
		printf("t2: FAIL (setup dest)\n");
		return 1;
	}

	snprintf(src1, sizeof(src1), "%s/ok.txt", base);
	memset(long_name, 'x', 110);
	long_name[110] = '\0';
	snprintf(src2, sizeof(src2), "%s/%s", base, long_name);
	if (write_text_file(src1, "ok\n") != 0 || write_text_file(src2, "long\n") != 0) {
		printf("t2: FAIL (setup srcs)\n");
		return 1;
	}

	srcs[0] = src1;
	srcs[1] = src2;
	errno = 0;
	task = fm_task_new(FM_TASK_COPY, srcs, 2, dest);
	saved_errno = errno;
	if (task != NULL) {
		(void)run_task_to_end(task);
		fm_task_free(task);
		snprintf(copied1, sizeof(copied1), "%s/ok.txt", dest);
		printf("t2: FAIL (task started; partial_copy=%d)\n", file_exists(copied1));
		return 1;
	}

	if (saved_errno != ENAMETOOLONG) {
		printf("t2: FAIL (errno=%d expected ENAMETOOLONG)\n", saved_errno);
		return 1;
	}

	snprintf(copied1, sizeof(copied1), "%s/ok.txt", dest);
	if (file_exists(copied1)) {
		printf("t2: FAIL (partial copy created ok.txt)\n");
		return 1;
	}

	printf("t2_pre_detect_no_partial: PASS\n");
	return 0;
}

/* Test 3: mid-traversal deep children >= 1024 are counted individually while siblings succeed. */
static int
test_mid_traversal_copy(
	const char *root)
{
	char base[2048];
	char src_dir[2048];
	char dest_dir[2048];
	char deep_sub[2048];
	char child_a[2048];
	char child_b[2048];
	char good1[2048];
	char good2[2048];
	char out_good1[2048];
	char out_good2[2048];
	char *srcs[1];
	struct fm_task *task;

	snprintf(base, sizeof(base), "%s/t3", root);
	snprintf(src_dir, sizeof(src_dir), "%s/src", base);
	if (build_deep_dir(base, 845, dest_dir, sizeof(dest_dir)) != 0) {
		printf("t3: FAIL (setup dest)\n");
		return 1;
	}

	if (make_dir_p(src_dir) != 0) {
		printf("t3: FAIL (setup src_dir)\n");
		return 1;
	}

	snprintf(good1, sizeof(good1), "%s/good1.txt", src_dir);
	snprintf(good2, sizeof(good2), "%s/good2.txt", src_dir);
	if (write_text_file(good1, "1\n") != 0 || write_text_file(good2, "2\n") != 0) {
		printf("t3: FAIL (setup good files)\n");
		return 1;
	}

	/* Make a nested directory inside src_dir whose children exceed 1024 when joined under dest_dir. */
	snprintf(deep_sub, sizeof(deep_sub), "%s/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", src_dir);
	if (make_dir_p(deep_sub) != 0) {
		printf("t3: FAIL (setup deep_sub)\n");
		return 1;
	}

	snprintf(child_a, sizeof(child_a), "%s/child_a_1234567890.txt", deep_sub);
	snprintf(child_b, sizeof(child_b), "%s/child_b_1234567890.txt", deep_sub);
	if (write_text_file(child_a, "a\n") != 0 || write_text_file(child_b, "b\n") != 0) {
		printf("t3: FAIL (setup deep children)\n");
		return 1;
	}

	srcs[0] = src_dir;
	task = fm_task_new(FM_TASK_COPY, srcs, 1, dest_dir);
	if (task == NULL) {
		printf("t3: FAIL (fm_task_new returned NULL errno=%d)\n", errno);
		return 1;
	}

	if (run_task_to_end(task) != 0) {
		printf("t3: FAIL (timeout)\n");
		fm_task_free(task);
		return 1;
	}

	snprintf(out_good1, sizeof(out_good1), "%s/src/good1.txt", dest_dir);
	snprintf(out_good2, sizeof(out_good2), "%s/src/good2.txt", dest_dir);
	if (!file_exists(out_good1) || !file_exists(out_good2)) {
		printf("t3: FAIL (siblings not copied: g1=%d g2=%d)\n", file_exists(out_good1), file_exists(out_good2));
		fm_task_free(task);
		return 1;
	}

	if (task->error != ENAMETOOLONG || task->error_count != 2U) {
		printf("t3: FAIL (error=%d error_count=%u expected ENAMETOOLONG and 2)\n", task->error, task->error_count);
		fm_task_free(task);
		return 1;
	}

	fm_task_free(task);
	printf("t3_mid_traversal_copy: PASS (error_count=2)\n");
	return 0;
}

/* Test 4: cross-FS move never deletes source of a child that failed with ENAMETOOLONG. */
static int
test_mid_traversal_move(
	const char *root,
	const char *other_fs)
{
	char src_dir[2048];
	char dest_dir[2048];
	char deep_sub[2048];
	char child_fail[2048];
	char good_src[2048];
	char good_dst[2048];
	char *srcs[1];
	struct fm_task *task;

	snprintf(src_dir, sizeof(src_dir), "%s/t4_src", root);
	if (make_dir_p(src_dir) != 0) {
		printf("t4: FAIL (setup src_dir)\n");
		return 1;
	}

	if (build_deep_dir(other_fs, 870, dest_dir, sizeof(dest_dir)) != 0) {
		printf("t4: FAIL (setup dest_dir)\n");
		return 1;
	}

	snprintf(good_src, sizeof(good_src), "%s/good.txt", src_dir);
	if (write_text_file(good_src, "moved\n") != 0) {
		printf("t4: FAIL (setup good)\n");
		return 1;
	}

	snprintf(deep_sub, sizeof(deep_sub), "%s/mmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmm/nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn", src_dir);
	if (make_dir_p(deep_sub) != 0) {
		printf("t4: FAIL (setup deep_sub)\n");
		return 1;
	}

	snprintf(child_fail, sizeof(child_fail), "%s/keep_me_safe.txt", deep_sub);
	if (write_text_file(child_fail, "must_survive\n") != 0) {
		printf("t4: FAIL (setup child_fail)\n");
		return 1;
	}

	srcs[0] = src_dir;
	task = fm_task_new(FM_TASK_MOVE, srcs, 1, dest_dir);
	if (task == NULL) {
		printf("t4: FAIL (fm_task_new NULL errno=%d)\n", errno);
		return 1;
	}

	if (run_task_to_end(task) != 0) {
		printf("t4: FAIL (timeout)\n");
		fm_task_free(task);
		return 1;
	}

	snprintf(good_dst, sizeof(good_dst), "%s/t4_src/good.txt", dest_dir);
	if (!file_exists(good_dst) || file_exists(good_src)) {
		printf("t4: FAIL (good.txt move state: dst=%d src=%d)\n", file_exists(good_dst), file_exists(good_src));
		fm_task_free(task);
		return 1;
	}

	if (!file_exists(child_fail)) {
		printf("t4: FAIL (uncopied child source was deleted!)\n");
		fm_task_free(task);
		return 1;
	}

	if (task->error != ENAMETOOLONG || task->error_count != 1U) {
		printf("t4: FAIL (error=%d error_count=%u expected ENAMETOOLONG and 1)\n", task->error, task->error_count);
		fm_task_free(task);
		return 1;
	}

	fm_task_free(task);
	printf("t4_mid_traversal_move: PASS (source preserved, error_count=1)\n");
	return 0;
}

/* Test 5: mid-traversal deep child >= 1024 during delete fails only that child and counts it. */
static int
test_mid_traversal_delete(
	const char *root)
{
	char del_dir[2048];
	char deep_dir[2048];
	char deep_file[2048];
	char good_file[2048];
	char *srcs[1];
	struct fm_task *task;

	snprintf(del_dir, sizeof(del_dir), "%s/t5_del", root);
	if (make_dir_p(del_dir) != 0) {
		printf("t5: FAIL (setup del_dir)\n");
		return 1;
	}

	snprintf(good_file, sizeof(good_file), "%s/good.txt", del_dir);
	if (write_text_file(good_file, "bye\n") != 0) {
		printf("t5: FAIL (setup good_file)\n");
		return 1;
	}

	if (build_deep_dir(del_dir, 1015, deep_dir, sizeof(deep_dir)) != 0) {
		printf("t5: FAIL (setup deep_dir)\n");
		return 1;
	}

	snprintf(deep_file, sizeof(deep_file), "%s/over_the_limit_file.txt", deep_dir);
	if (write_text_file(deep_file, "deep\n") != 0) {
		printf("t5: FAIL (setup deep_file)\n");
		return 1;
	}

	srcs[0] = del_dir;
	task = fm_task_new(FM_TASK_DELETE, srcs, 1, NULL);
	if (task == NULL) {
		printf("t5: FAIL (fm_task_new NULL)\n");
		return 1;
	}

	if (run_task_to_end(task) != 0) {
		printf("t5: FAIL (timeout)\n");
		fm_task_free(task);
		return 1;
	}

	if (file_exists(good_file)) {
		printf("t5: FAIL (good_file was not deleted)\n");
		fm_task_free(task);
		return 1;
	}

	if (!file_exists(deep_file)) {
		printf("t5: FAIL (over-long deep_file was deleted despite >= 1024)\n");
		fm_task_free(task);
		return 1;
	}

	if (task->error != ENAMETOOLONG || task->error_count != 1U) {
		printf("t5: FAIL (error=%d error_count=%u expected ENAMETOOLONG and 1)\n", task->error, task->error_count);
		fm_task_free(task);
		return 1;
	}

	fm_task_free(task);
	printf("t5_mid_traversal_delete: PASS (error_count=1)\n");
	return 0;
}

/* Test 6: trash and clip return ENAMETOOLONG instead of truncating. */
static int
test_trash_and_clip_enametoolong(
	const char *root)
{
	char long_env[2048];
	char trash_out[FM_OPS_PATH_MAX];
	char long_src[2048];
	char *srcs[1];
	int err;

	if (build_deep_dir(root, 1020, long_env, sizeof(long_env)) != 0) {
		printf("t6: FAIL (setup long_env)\n");
		return 1;
	}

	setenv("XDG_DATA_HOME", long_env, 1);
	err = fm_trash_path(trash_out, sizeof(trash_out));
	if (err != ENAMETOOLONG) {
		printf("t6: FAIL (fm_trash_path=%d expected ENAMETOOLONG)\n", err);
		return 1;
	}

	setenv("XDG_RUNTIME_DIR", long_env, 1);
	snprintf(long_src, sizeof(long_src), "%s/a.txt", root);
	srcs[0] = long_src;
	err = fm_clip_set(FM_CLIP_COPY, srcs, 1);
	if (err != ENAMETOOLONG) {
		printf("t6: FAIL (fm_clip_set long runtime=%d expected ENAMETOOLONG)\n", err);
		return 1;
	}

	setenv("XDG_RUNTIME_DIR", root, 1);
	snprintf(long_src, sizeof(long_src), "%s/file.txt", long_env);
	srcs[0] = long_src;
	err = fm_clip_set(FM_CLIP_COPY, srcs, 1);
	if (err != ENAMETOOLONG) {
		printf("t6: FAIL (fm_clip_set long path=%d expected ENAMETOOLONG)\n", err);
		return 1;
	}

	printf("t6_trash_and_clip: PASS\n");
	return 0;
}

/* Test 7: 255-byte UTF-8 names never split multi-byte characters on trash or duplicate. */
static int
test_utf8_name_boundary(
	const char *root)
{
	char t7_dir[2048];
	char xdg_dir[2048];
	char name253[260];
	char file_path[2048];
	char *srcs[1];
	struct fm_task *task;
	const char *trashed_base;
	size_t i;

	snprintf(t7_dir, sizeof(t7_dir), "%s/t7", root);
	snprintf(xdg_dir, sizeof(xdg_dir), "%s/t7_xdg", root);
	if (make_dir_p(t7_dir) != 0 || make_dir_p(xdg_dir) != 0) {
		printf("t7: FAIL (setup dirs)\n");
		return 1;
	}

	setenv("XDG_DATA_HOME", xdg_dir, 1);

	/* 1 ASCII byte + 84 x 3-byte UTF-8 "あ" (0xE3 0x81 0x82) = 253 bytes; byte 231 falls mid-sequence. */
	name253[0] = 'a';
	for (i = 0; i < 84U; i++) {
		name253[1U + i * 3U] = (char)0xe3;
		name253[2U + i * 3U] = (char)0x81;
		name253[3U + i * 3U] = (char)0x82;
	}
	name253[253] = '\0';

	snprintf(file_path, sizeof(file_path), "%s/%s", t7_dir, name253);
	if (write_text_file(file_path, "utf8\n") != 0) {
		printf("t7: FAIL (setup utf8 file errno=%d)\n", errno);
		return 1;
	}

	/* Duplicate would add " copy" -> 258 bytes (> 255); must fail cleanly with ENAMETOOLONG. */
	srcs[0] = file_path;
	task = fm_task_new(FM_TASK_DUPLICATE, srcs, 1, t7_dir);
	if (task != NULL) {
		if (run_task_to_end(task) != 0) {
			printf("t7: FAIL (dup timeout)\n");
			fm_task_free(task);
			return 1;
		}
		if (task->error != ENAMETOOLONG) {
			printf("t7: FAIL (dup error=%d expected ENAMETOOLONG)\n", task->error);
			fm_task_free(task);
			return 1;
		}
		fm_task_free(task);
	} else if (errno != ENAMETOOLONG) {
		printf("t7: FAIL (dup fm_task_new errno=%d expected ENAMETOOLONG)\n", errno);
		return 1;
	}

	/* Trashing cuts the trash filename to <= 231 bytes and must NOT cut mid-UTF-8 sequence. */
	task = fm_task_new(FM_TASK_TRASH, srcs, 1, NULL);
	if (task == NULL) {
		printf("t7: FAIL (trash fm_task_new NULL errno=%d)\n", errno);
		return 1;
	}

	if (run_task_to_end(task) != 0) {
		printf("t7: FAIL (trash timeout)\n");
		fm_task_free(task);
		return 1;
	}

	if (task->error != 0 || task->results[0] == NULL) {
		printf("t7: FAIL (trash failed error=%d)\n", task->error);
		fm_task_free(task);
		return 1;
	}

	trashed_base = strrchr(task->results[0], '/');
	trashed_base = (trashed_base != NULL) ? (trashed_base + 1) : task->results[0];
	if (!is_valid_utf8(trashed_base) || strlen(trashed_base) > 255U) {
		printf("t7: FAIL (invalid UTF-8 or >255 in trashed name len=%zu)\n", strlen(trashed_base));
		fm_task_free(task);
		return 1;
	}

	fm_task_free(task);
	printf("t7_utf8_name_boundary: PASS\n");
	return 0;
}
