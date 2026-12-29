/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for userland/desktop/libonline/db.[ch].
 *
 * Scenarios are invoked by name from tests/online-db-host-test.sh:
 *   basic          - puts, deletes, iteration, limits, reopen, reader refresh
 *   limit1m        - 1,000,000 entry ceiling and 1,000,001 rejection (ENOSPC)
 *   trunc          - 200-commit file truncated at every byte length in [lo, hi]
 *   flip           - 1-byte flip at every byte offset plus .bad- pruning
 *   blocks         - 512B and 4096B block corruptions of the final frame
 *   foreign_header - foreign-nonce frame rejection and header copy corruption
 *   concurrent     - 10-second multi-process writer and reader across compactions
 *   tsan           - 4-thread concurrent access on shared writer and reader handles
 *   perf           - 100,000-entry throughput and reopen latency measurements
 *   compact_kill   - SIGKILL at every compaction stage (test-hook build)
 *   faults         - injected ENOSPC/EIO on pwrite, fsync and ftruncate (test-hook build)
 */

#include "userland/desktop/libonline/db.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * Shared state passed to worker threads in the multi-thread concurrency scenario.
 */
struct tsan_ctx {
	struct ol_db *db;
	struct ol_db *writer_db;
	pthread_mutex_t stop_lock;
	int stop;
	int failed;
	int mode;
};

/*
 * Fault-injection state used only in the test-hook build.
 *
 * Accessed only on the single thread of the compact_kill and faults scenarios.
 */
#ifdef OL_DB_TEST_HOOKS
static int hook_kill_stage;
static int hook_pwrite_fail_at;
static int hook_pwrite_partial;
static int hook_pwrite_errno;
static int hook_pwrite_calls;
static int hook_fsync_fail_at;
static int hook_fsync_errno;
static int hook_fsync_calls;
static int hook_ftruncate_fail;
static int hook_rename_calls;
#endif

static uint64_t now_ms(void);
static uint32_t next_rand(uint32_t *state);
static int read_entire_file(const char *path, unsigned char **data_out, size_t *size_out);
static int write_entire_file(const char *path, const unsigned char *data, size_t size);
static int count_bad_files(const char *dir_path, const char *base_name);
static int scenario_basic(const char *dir);
static int scenario_limit1m(const char *dir);
static int scenario_trunc(const char *dir, size_t lo, size_t hi);
static int scenario_flip(const char *dir);
static int scenario_blocks(const char *dir);
static int scenario_foreign_header(const char *dir);
static int scenario_concurrent(const char *dir);
static void *tsan_reader_worker(void *arg);
static void *tsan_refresh_worker(void *arg);
static void *tsan_writer_worker(void *arg);
static int scenario_tsan(const char *dir);
static int scenario_perf(const char *dir);
#ifdef OL_DB_TEST_HOOKS
static int copy_file(const char *src, const char *dst);
static void hooks_reset(void);
static int scenario_compact_kill(const char *dir);
static int scenario_faults(const char *dir);
#endif

#ifdef OL_DB_TEST_HOOKS

/*
 * Fault-injecting replacement for pwrite used by the test-hook build.
 */
ssize_t
ol_db_test_pwrite(
	int fd,
	const void *buf,
	size_t count,
	off_t offset)
{
	ssize_t part;

	hook_pwrite_calls++;
	if (hook_pwrite_fail_at > 0 && hook_pwrite_calls == hook_pwrite_fail_at) {
		if (hook_pwrite_partial != 0 && count > 1U) {
			part = pwrite(fd, buf, count / 2U, offset);
			if (part > 0) {
				hook_pwrite_fail_at = hook_pwrite_calls + 1;
				hook_pwrite_partial = 0;
				return part;
			}
		}
		errno = hook_pwrite_errno;
		return -1;
	}
	return pwrite(fd, buf, count, offset);
}

/*
 * Fault-injecting replacement for fsync used by the test-hook build.
 */
int
ol_db_test_fsync(
	int fd)
{
	hook_fsync_calls++;
	if (hook_fsync_fail_at > 0 && hook_fsync_calls == hook_fsync_fail_at) {
		errno = hook_fsync_errno;
		return -1;
	}
	return fsync(fd);
}

/*
 * Fault-injecting replacement for ftruncate used by the test-hook build.
 */
int
ol_db_test_ftruncate(
	int fd,
	off_t length)
{
	if (hook_ftruncate_fail != 0) {
		errno = EIO;
		return -1;
	}
	return ftruncate(fd, length);
}

/*
 * Counting replacement for rename used by the test-hook build.
 */
int
ol_db_test_rename(
	const char *old_path,
	const char *new_path)
{
	hook_rename_calls++;
	return rename(old_path, new_path);
}

/*
 * Stops the child process with SIGKILL when the target compaction stage arrives.
 */
void
ol_db_test_compact_stage(
	int stage)
{
	if (hook_kill_stage > 0 && stage == hook_kill_stage)
		(void)kill(getpid(), SIGKILL);
}

#endif

/*
 * Dispatches one named database test scenario.
 */
int
main(
	int argc,
	char **argv)
{
	const char *name;
	const char *dir;
	size_t lo;
	size_t hi;
	int cmp;
	int result;

	/* Requires at least the scenario name and working directory. */
	if (argc < 3) {
		fprintf(stderr, "usage: %s <scenario> <dir> [args...]\n", argv[0]);
		return 2;
	}
	name = argv[1];
	dir = argv[2];
	result = 2;

	/* Dispatches the requested scenario. */
	cmp = strcmp(name, "basic");
	if (cmp == 0) {
		result = scenario_basic(dir);
		return result;
	}
	cmp = strcmp(name, "limit1m");
	if (cmp == 0) {
		result = scenario_limit1m(dir);
		return result;
	}
	cmp = strcmp(name, "trunc");
	if (cmp == 0) {
		lo = 0U;
		hi = 999999U;
		if (argc >= 5) {
			lo = (size_t)strtoul(argv[3], NULL, 10);
			hi = (size_t)strtoul(argv[4], NULL, 10);
		}
		result = scenario_trunc(dir, lo, hi);
		return result;
	}
	cmp = strcmp(name, "flip");
	if (cmp == 0) {
		result = scenario_flip(dir);
		return result;
	}
	cmp = strcmp(name, "blocks");
	if (cmp == 0) {
		result = scenario_blocks(dir);
		return result;
	}
	cmp = strcmp(name, "foreign_header");
	if (cmp == 0) {
		result = scenario_foreign_header(dir);
		return result;
	}
	cmp = strcmp(name, "concurrent");
	if (cmp == 0) {
		result = scenario_concurrent(dir);
		return result;
	}
	cmp = strcmp(name, "tsan");
	if (cmp == 0) {
		result = scenario_tsan(dir);
		return result;
	}
	cmp = strcmp(name, "perf");
	if (cmp == 0) {
		result = scenario_perf(dir);
		return result;
	}
#ifdef OL_DB_TEST_HOOKS
	cmp = strcmp(name, "compact_kill");
	if (cmp == 0) {
		result = scenario_compact_kill(dir);
		return result;
	}
	cmp = strcmp(name, "faults");
	if (cmp == 0) {
		result = scenario_faults(dir);
		return result;
	}
#endif

	fprintf(stderr, "unknown scenario: %s\n", name);
	return result;
}

/* Returns monotonic time in milliseconds. */
static uint64_t
now_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* Advances a deterministic 32-bit xorshift PRNG for reproducible corruption tests. */
static uint32_t
next_rand(
	uint32_t *state)
{
	uint32_t x;

	x = *state;
	x ^= x << 13U;
	x ^= x >> 17U;
	x ^= x << 5U;
	*state = x;
	return x;
}

/* Reads an entire file into a malloc'd buffer. */
static int
read_entire_file(
	const char *path,
	unsigned char **data_out,
	size_t *size_out)
{
	struct stat st;
	unsigned char *buf;
	size_t total;
	size_t done;
	ssize_t got;
	int fd;

	*data_out = NULL;
	*size_out = 0U;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	if (fstat(fd, &st) != 0) {
		(void)close(fd);
		return errno;
	}
	total = (size_t)st.st_size;
	buf = malloc(total > 0U ? total : 1U);
	if (buf == NULL) {
		(void)close(fd);
		return ENOMEM;
	}
	done = 0U;
	while (done < total) {
		got = read(fd, buf + done, total - done);
		if (got <= 0) {
			free(buf);
			(void)close(fd);
			return EIO;
		}
		done += (size_t)got;
	}
	(void)close(fd);
	*data_out = buf;
	*size_out = total;
	return 0;
}

/* Writes an entire buffer to a file, truncating any existing contents. */
static int
write_entire_file(
	const char *path,
	const unsigned char *data,
	size_t size)
{
	size_t done;
	ssize_t put;
	int fd;

	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;
	done = 0U;
	while (done < size) {
		put = write(fd, data + done, size - done);
		if (put <= 0) {
			(void)close(fd);
			return EIO;
		}
		done += (size_t)put;
	}
	(void)close(fd);
	return 0;
}

/* Counts files matching "<base_name>.bad-*" in dir_path. */
static int
count_bad_files(
	const char *dir_path,
	const char *base_name)
{
	DIR *d;
	struct dirent *e;
	char prefix[256];
	size_t plen;
	int count;

	(void)snprintf(prefix, sizeof(prefix), "%s.bad-", base_name);
	plen = strlen(prefix);
	d = opendir(dir_path);
	if (d == NULL)
		return -1;
	count = 0;
	for (;;) {
		e = readdir(d);
		if (e == NULL)
			break;
		if (strncmp(e->d_name, prefix, plen) == 0)
			count++;
	}
	(void)closedir(d);
	return count;
}

#ifdef OL_DB_TEST_HOOKS
/* Copies a file byte-for-byte to a destination path. */
static int
copy_file(
	const char *src,
	const char *dst)
{
	unsigned char *buf;
	size_t size;
	int error;

	error = read_entire_file(src, &buf, &size);
	if (error != 0)
		return error;
	error = write_entire_file(dst, buf, size);
	free(buf);
	return error;
}
#endif

/* Tests puts, deletes, iteration, limits, reopen, reader refresh and directory rename. */
static int
scenario_basic(
	const char *dir)
{
	char sub_a[512];
	char sub_b[512];
	char path[1024];
	char key_buf[600];
	char big_key[514];
	unsigned char *big_val;
	struct ol_db *db;
	struct ol_db *reader;
	struct ol_batch *batch;
	void *val;
	size_t vlen;
	unsigned damaged;
	unsigned changed;
	size_t count;
	uint64_t serial;
	int i;
	int error;

	/* Sets up a subdirectory that can be renamed to test reader ENOENT handling. */
	(void)snprintf(sub_a, sizeof(sub_a), "%s/dir_a", dir);
	(void)snprintf(sub_b, sizeof(sub_b), "%s/dir_b", dir);
	(void)mkdir(sub_a, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub_a);

	/* Opens a brand new database in writer mode. */
	db = NULL;
	damaged = 99U;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 0U) {
		fprintf(stderr, "basic: open new failed err=%d damaged=%u\n", error, damaged);
		return 1;
	}
	if (ol_db_serial(db) != 0U || ol_db_count(db, NULL) != 0U) {
		fprintf(stderr, "basic: new db not empty\n");
		ol_db_close(db);
		return 1;
	}

	/* Commits an empty batch and verifies serial stays 0. */
	error = ol_batch_new(&batch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || ol_db_serial(db) != 0U) {
		fprintf(stderr, "basic: empty batch failed\n");
		ol_db_close(db);
		return 1;
	}

	/* Exercises same-batch overwrite, put+delete, delete+put, UTF-8 keys and empty value. */
	error = ol_batch_new(&batch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	if (ol_batch_put(batch, "a/1", "first", 5U) != 0 ||
	    ol_batch_put(batch, "a/1", "second", 6U) != 0 ||
	    ol_batch_put(batch, "a/2", "temp", 4U) != 0 ||
	    ol_batch_delete(batch, "a/2") != 0 ||
	    ol_batch_delete(batch, "a/3") != 0 ||
	    ol_batch_put(batch, "a/3", "reborn", 6U) != 0 ||
	    ol_batch_delete(batch, "missing") != 0 ||
	    ol_batch_put(batch, "b/empty", NULL, 0U) != 0 ||
	    ol_batch_put(batch, "b/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", "utf8", 4U) != 0) {
		fprintf(stderr, "basic: batch populate failed\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || ol_db_serial(db) != 1U) {
		fprintf(stderr, "basic: commit 1 failed err=%d\n", error);
		ol_db_close(db);
		return 1;
	}

	/* Verifies gets, NUL termination, counts and sorted prefix iteration. */
	if (ol_db_count(db, NULL) != 4U ||
	    ol_db_count(db, "a/") != 2U ||
	    ol_db_count(db, "b/") != 2U ||
	    ol_db_count(db, "z/") != 0U) {
		fprintf(stderr, "basic: count mismatch\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_db_get(db, "a/1", &val, &vlen);
	if (error != 0 || vlen != 6U || strcmp((char *)val, "second") != 0) {
		fprintf(stderr, "basic: get a/1 mismatch\n");
		free(val);
		ol_db_close(db);
		return 1;
	}
	free(val);
	error = ol_db_get(db, "a/2", &val, &vlen);
	if (error != ENOENT || val != NULL) {
		fprintf(stderr, "basic: deleted a/2 still present\n");
		free(val);
		ol_db_close(db);
		return 1;
	}
	error = ol_db_get(db, "b/empty", &val, &vlen);
	if (error != 0 || vlen != 0U || val == NULL || ((char *)val)[0] != '\0') {
		fprintf(stderr, "basic: empty value mismatch\n");
		free(val);
		ol_db_close(db);
		return 1;
	}
	free(val);

	/* Verifies ordered iteration with prefix and room limit check. */
	error = ol_db_next(db, "a/", NULL, key_buf, 2U);
	if (error != ERANGE) {
		fprintf(stderr, "basic: expected ERANGE on short room, got %d\n", error);
		ol_db_close(db);
		return 1;
	}
	error = ol_db_next(db, "a/", NULL, key_buf, sizeof(key_buf));
	if (error != 0 || strcmp(key_buf, "a/1") != 0) {
		fprintf(stderr, "basic: next 1 mismatch\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_db_next(db, "a/", key_buf, key_buf, sizeof(key_buf));
	if (error != 0 || strcmp(key_buf, "a/3") != 0) {
		fprintf(stderr, "basic: next 2 mismatch\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_db_next(db, "a/", key_buf, key_buf, sizeof(key_buf));
	if (error != ENOENT) {
		fprintf(stderr, "basic: expected ENOENT at end\n");
		ol_db_close(db);
		return 1;
	}

	/* Exercises invalid keys and size limits + 1. */
	error = ol_batch_new(&batch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	if (ol_batch_put(batch, "", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\nkey", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\x01key", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\x7fkey", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\xc2\x80key", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\xffkey", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\xc0\xafkey", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\xed\xa0\x80key", "x", 1U) != EINVAL) {
		fprintf(stderr, "basic: invalid key accepted\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}

	/* Tests exact 512-byte key (pass) and 513-byte key (EMSGSIZE). */
	memset(big_key, 'k', 513U);
	big_key[513] = '\0';
	if (ol_batch_put(batch, big_key, "x", 1U) != EMSGSIZE) {
		fprintf(stderr, "basic: 513-byte key not rejected with EMSGSIZE\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	big_key[512] = '\0';
	if (ol_batch_put(batch, big_key, "ok512", 5U) != 0) {
		fprintf(stderr, "basic: 512-byte key rejected\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}

	/* Tests exact 1 MiB value (pass) and 1 MiB + 1 value (EMSGSIZE). */
	big_val = malloc(OL_DB_VALUE_MAX + 1U);
	if (big_val == NULL) {
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	memset(big_val, 'V', OL_DB_VALUE_MAX + 1U);
	if (ol_batch_put(batch, "big/over", big_val, OL_DB_VALUE_MAX + 1U) != EMSGSIZE) {
		fprintf(stderr, "basic: 1MiB+1 value not rejected with EMSGSIZE\n");
		free(big_val);
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	if (ol_batch_put(batch, "big/exact", big_val, OL_DB_VALUE_MAX) != 0) {
		fprintf(stderr, "basic: 1MiB value rejected\n");
		free(big_val);
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}

	/* Exceeds 16 MiB payload limit in one batch (must return EMSGSIZE). */
	error = 0;
	for (i = 0; i < 16; i++) {
		(void)snprintf(key_buf, sizeof(key_buf), "p/%02d", i);
		error = ol_batch_put(batch, key_buf, big_val, OL_DB_VALUE_MAX);
		if (error != 0)
			break;
	}
	if (error != EMSGSIZE) {
		fprintf(stderr, "basic: 16MiB payload limit did not trigger EMSGSIZE (got %d)\n", error);
		free(big_val);
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	free(big_val);

	/* Commits the valid items accumulated before hitting EMSGSIZE. */
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		fprintf(stderr, "basic: commit 2 failed err=%d\n", error);
		ol_db_close(db);
		return 1;
	}

	/* Reopens writer and verifies state survives close and open identically. */
	serial = ol_db_serial(db);
	count = ol_db_count(db, NULL);
	ol_db_close(db);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U || ol_db_serial(db) != serial || ol_db_count(db, NULL) != count) {
		fprintf(stderr, "basic: reopen mismatch\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_db_get(db, big_key, &val, &vlen);
	if (error != 0 || vlen != 5U || strcmp((char *)val, "ok512") != 0) {
		fprintf(stderr, "basic: 512-byte key lost on reopen\n");
		free(val);
		ol_db_close(db);
		return 1;
	}
	free(val);

	/* Opens a reader handle, verifies read-only refusal and incremental refresh. */
	reader = NULL;
	error = ol_db_open(path, 0U, &reader, &damaged);
	if (error != 0 || reader == NULL || damaged != 0U) {
		fprintf(stderr, "basic: reader open failed\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_batch_new(&batch);
	if (error == 0) {
		(void)ol_batch_put(batch, "ro/fail", "x", 1U);
		if (ol_db_commit(reader, batch) != EROFS) {
			fprintf(stderr, "basic: reader commit did not return EROFS\n");
			ol_batch_free(batch);
			ol_db_close(reader);
			ol_db_close(db);
			return 1;
		}
		ol_batch_free(batch);
	}
	changed = 99U;
	if (ol_db_refresh(reader, &changed) != 0 || changed != 0U) {
		fprintf(stderr, "basic: idle refresh reported changed=%u\n", changed);
		ol_db_close(reader);
		ol_db_close(db);
		return 1;
	}

	/* Writer appends a new key; reader refreshes and observes it. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "fresh", "yes", 3U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(reader);
		ol_db_close(db);
		return 1;
	}
	if (ol_db_refresh(reader, &changed) != 0 || changed != 1U) {
		fprintf(stderr, "basic: refresh missed commit\n");
		ol_db_close(reader);
		ol_db_close(db);
		return 1;
	}
	error = ol_db_get(reader, "fresh", &val, &vlen);
	if (error != 0 || vlen != 3U || strcmp((char *)val, "yes") != 0) {
		fprintf(stderr, "basic: reader missing fresh key\n");
		free(val);
		ol_db_close(reader);
		ol_db_close(db);
		return 1;
	}
	free(val);

	/* Renames parent directory; refresh must return ENOENT while open handle still reads. */
	ol_db_close(db);
	if (rename(sub_a, sub_b) != 0) {
		fprintf(stderr, "basic: rename dir failed\n");
		ol_db_close(reader);
		return 1;
	}
	if (ol_db_refresh(reader, &changed) != ENOENT) {
		fprintf(stderr, "basic: refresh after dir rename did not return ENOENT\n");
		ol_db_close(reader);
		return 1;
	}
	error = ol_db_get(reader, "fresh", &val, &vlen);
	if (error != 0 || strcmp((char *)val, "yes") != 0) {
		fprintf(stderr, "basic: reader stopped reading after dir rename\n");
		free(val);
		ol_db_close(reader);
		return 1;
	}
	free(val);
	ol_db_close(reader);
	return 0;
}

/* Tests the exact 1,000,000 live-entry limit and ENOSPC on entry 1,000,001. */
static int
scenario_limit1m(
	const char *dir)
{
	char path[512];
	char key[16];
	struct ol_db *db;
	struct ol_batch *batch;
	unsigned damaged;
	unsigned b;
	unsigned k;
	int error;

	(void)snprintf(path, sizeof(path), "%s/limit1m.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		fprintf(stderr, "limit1m: open failed err=%d\n", error);
		return 1;
	}

	/* Inserts 1,000,000 tiny keys in 10 batches of 100,000. */
	for (b = 0U; b < 10U; b++) {
		error = ol_batch_new(&batch);
		if (error != 0) {
			ol_db_close(db);
			return 1;
		}
		for (k = 0U; k < 100000U; k++) {
			(void)snprintf(key, sizeof(key), "%07u", b * 100000U + k);
			error = ol_batch_put(batch, key, "", 0U);
			if (error != 0) {
				fprintf(stderr, "limit1m: batch put failed at %u err=%d\n", b * 100000U + k, error);
				ol_batch_free(batch);
				ol_db_close(db);
				return 1;
			}
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			fprintf(stderr, "limit1m: commit %u failed err=%d\n", b, error);
			ol_db_close(db);
			return 1;
		}
	}
	if (ol_db_count(db, NULL) != OL_DB_ENTRIES_MAX) {
		fprintf(stderr, "limit1m: count %zu != 1000000\n", ol_db_count(db, NULL));
		ol_db_close(db);
		return 1;
	}

	/* Attempts to insert entry 1,000,001, which must fail with ENOSPC. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "z/over", "1", 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != ENOSPC) {
		fprintf(stderr, "limit1m: 1,000,001st entry returned %d instead of ENOSPC\n", error);
		ol_db_close(db);
		return 1;
	}

	/* Overwriting an existing key at 1,000,000 entries must still succeed. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "0000000", "ok", 2U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		fprintf(stderr, "limit1m: overwrite at limit failed err=%d\n", error);
		ol_db_close(db);
		return 1;
	}

	ol_db_close(db);
	return 0;
}

/* Truncates a 200-commit database at every byte length in [lo, hi] and checks clean recovery. */
static int
scenario_trunc(
	const char *dir,
	size_t lo,
	size_t hi)
{
	char src_path[512];
	char work_path[512];
	char key_str[2];
	char val_str[2];
	unsigned char expected_present[201][26];
	char expected_val[201][26];
	size_t end_offset[201];
	unsigned char *src_bytes;
	size_t src_size;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	size_t len;
	size_t expect_k;
	size_t expect_file_size;
	size_t expect_count;
	int c;
	int k;
	int slot;
	int bad_count;
	int error;

	/* Builds the 200-commit reference file and snapshots every commit's exact state. */
	(void)snprintf(src_path, sizeof(src_path), "%s/src.db", dir);
	(void)snprintf(work_path, sizeof(work_path), "%s/work.db", dir);
	memset(expected_present, 0, sizeof(expected_present));
	memset(expected_val, 0, sizeof(expected_val));
	error = ol_db_open(src_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U) {
		fprintf(stderr, "trunc: open src failed\n");
		return 1;
	}
	if (stat(src_path, &st) != 0) {
		ol_db_close(db);
		return 1;
	}
	end_offset[0] = (size_t)st.st_size;
	key_str[1] = '\0';
	val_str[1] = '\0';
	for (c = 1; c <= 200; c++) {
		memcpy(expected_present[c], expected_present[c - 1], 26U);
		memcpy(expected_val[c], expected_val[c - 1], 26U);
		slot = (c - 1) % 26;
		key_str[0] = (char)('a' + slot);
		(void)ol_batch_new(&batch);
		if (c % 7 == 0) {
			(void)ol_batch_delete(batch, key_str);
			expected_present[c][slot] = 0U;
		} else {
			val_str[0] = (char)('0' + (c % 10));
			(void)ol_batch_put(batch, key_str, val_str, 1U);
			expected_present[c][slot] = 1U;
			expected_val[c][slot] = val_str[0];
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0 || stat(src_path, &st) != 0) {
			fprintf(stderr, "trunc: commit %d failed\n", c);
			ol_db_close(db);
			return 1;
		}
		end_offset[c] = (size_t)st.st_size;
	}
	ol_db_close(db);

	/* Loads the complete 200-commit file into memory. */
	error = read_entire_file(src_path, &src_bytes, &src_size);
	if (error != 0) {
		fprintf(stderr, "trunc: read src failed\n");
		return 1;
	}
	if (hi > src_size)
		hi = src_size;

	/* Tests every single truncated length in [lo, hi]. */
	for (len = lo; len <= hi; len++) {
		error = write_entire_file(work_path, src_bytes, len);
		if (error != 0) {
			free(src_bytes);
			return 1;
		}
		damaged = 99U;
		db = NULL;
		error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 0U) {
			fprintf(stderr, "trunc: len=%zu open err=%d damaged=%u\n", len, error, damaged);
			ol_db_close(db);
			free(src_bytes);
			return 1;
		}

		/* Determines the last commit completely contained within len bytes. */
		expect_k = 0U;
		for (k = 1; k <= 200; k++) {
			if (end_offset[k] <= len)
				expect_k = (size_t)k;
		}
		if (ol_db_serial(db) != (uint64_t)expect_k) {
			fprintf(stderr, "trunc: len=%zu serial=%llu expected=%zu\n",
				len, (unsigned long long)ol_db_serial(db), expect_k);
			ol_db_close(db);
			free(src_bytes);
			return 1;
		}

		/* Verifies every key matches the exact snapshot of commit expect_k. */
		expect_count = 0U;
		for (slot = 0; slot < 26; slot++) {
			key_str[0] = (char)('a' + slot);
			got = NULL;
			got_len = 0U;
			error = ol_db_get(db, key_str, &got, &got_len);
			if (expected_present[expect_k][slot] != 0U) {
				expect_count++;
				if (error != 0 || got_len != 1U || ((char *)got)[0] != expected_val[expect_k][slot]) {
					fprintf(stderr, "trunc: len=%zu key=%c mismatch\n", len, key_str[0]);
					free(got);
					ol_db_close(db);
					free(src_bytes);
					return 1;
				}
				free(got);
			} else if (error != ENOENT) {
				fprintf(stderr, "trunc: len=%zu unexpected key=%c\n", len, key_str[0]);
				free(got);
				ol_db_close(db);
				free(src_bytes);
				return 1;
			}
		}
		if (ol_db_count(db, NULL) != expect_count) {
			fprintf(stderr, "trunc: len=%zu count mismatch\n", len);
			ol_db_close(db);
			free(src_bytes);
			return 1;
		}
		ol_db_close(db);

		/* Verifies on-disk truncation size and absence of .bad- files. */
		expect_file_size = end_offset[expect_k];
		if (stat(work_path, &st) != 0 || (size_t)st.st_size != expect_file_size) {
			fprintf(stderr, "trunc: len=%zu file size %zu != expected %zu\n",
				len, (size_t)st.st_size, expect_file_size);
			free(src_bytes);
			return 1;
		}
	}

	/* Confirms no backup files were created during any truncation. */
	bad_count = count_bad_files(dir, "work.db");
	free(src_bytes);
	if (bad_count != 0) {
		fprintf(stderr, "trunc: unexpected .bad- files (%d)\n", bad_count);
		return 1;
	}
	return 0;
}

/* Flips every single byte of a 10-commit file one at a time and verifies damage vs tail rules. */
static int
scenario_flip(
	const char *dir)
{
	char src_path[512];
	char sub_dir[512];
	char work_path[1024];
	char key_str[2];
	char val_str[2];
	size_t frame_start[10];
	size_t frame_end[10];
	unsigned char *src_bytes;
	unsigned char *mut_bytes;
	size_t src_size;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	size_t b;
	int f;
	int hit_frame;
	int expect_damaged;
	int bad_count;
	int r;
	int error;

	/* Builds a compact 10-commit file with distinct keys 'a'..'j'. */
	(void)snprintf(src_path, sizeof(src_path), "%s/src.db", dir);
	error = ol_db_open(src_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	key_str[1] = '\0';
	val_str[1] = '\0';
	for (f = 0; f < 10; f++) {
		if (stat(src_path, &st) != 0) {
			ol_db_close(db);
			return 1;
		}
		frame_start[f] = (size_t)st.st_size;
		key_str[0] = (char)('a' + f);
		val_str[0] = (char)('0' + f);
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, key_str, val_str, 1U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0 || stat(src_path, &st) != 0) {
			ol_db_close(db);
			return 1;
		}
		frame_end[f] = (size_t)st.st_size;
	}
	ol_db_close(db);

	error = read_entire_file(src_path, &src_bytes, &src_size);
	if (error != 0)
		return 1;
	mut_bytes = malloc(src_size);
	if (mut_bytes == NULL) {
		free(src_bytes);
		return 1;
	}

	/* Flips each byte 0..src_size-1 in isolation and checks recovery invariants. */
	for (b = 0U; b < src_size; b++) {
		(void)snprintf(sub_dir, sizeof(sub_dir), "%s/b_%zu", dir, b);
		(void)mkdir(sub_dir, 0700);
		(void)snprintf(work_path, sizeof(work_path), "%s/data.db", sub_dir);
		memcpy(mut_bytes, src_bytes, src_size);
		mut_bytes[b] ^= 0xffU;
		error = write_entire_file(work_path, mut_bytes, src_size);
		if (error != 0) {
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}

		/* Determines which region byte b belongs to. */
		hit_frame = -1;
		for (f = 0; f < 10; f++) {
			if (b >= frame_start[f] && b < frame_end[f]) {
				hit_frame = f;
				break;
			}
		}
		expect_damaged = 1;
		if (hit_frame == 9)
			expect_damaged = 0;

		damaged = 99U;
		db = NULL;
		error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || (int)damaged != expect_damaged) {
			fprintf(stderr, "flip: byte=%zu (frame=%d) err=%d damaged=%u expected=%d\n",
				b, hit_frame, error, damaged, expect_damaged);
			ol_db_close(db);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}

		/* Checks every key: header flips keep all 10; frame flips lose only that frame. */
		for (f = 0; f < 10; f++) {
			key_str[0] = (char)('a' + f);
			got = NULL;
			got_len = 0U;
			error = ol_db_get(db, key_str, &got, &got_len);
			if (f == hit_frame) {
				if (error != ENOENT) {
					fprintf(stderr, "flip: byte=%zu hit frame %d still present\n", b, f);
					free(got);
					ol_db_close(db);
					free(mut_bytes);
					free(src_bytes);
					return 1;
				}
			} else {
				if (error != 0 || got_len != 1U || ((char *)got)[0] != (char)('0' + f)) {
					fprintf(stderr, "flip: byte=%zu lost undamaged frame %d\n", b, f);
					free(got);
					ol_db_close(db);
					free(mut_bytes);
					free(src_bytes);
					return 1;
				}
				free(got);
			}
		}
		ol_db_close(db);

		/* Verifies .bad- presence matches damaged status. */
		bad_count = count_bad_files(sub_dir, "data.db");
		if (bad_count != expect_damaged) {
			fprintf(stderr, "flip: byte=%zu bad_count=%d expected=%d\n",
				b, bad_count, expect_damaged);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
	}

	/* Verifies .bad- retention prunes old backups to at most 3 newest files. */
	(void)snprintf(sub_dir, sizeof(sub_dir), "%s/prune", dir);
	(void)mkdir(sub_dir, 0700);
	(void)snprintf(work_path, sizeof(work_path), "%s/data.db", sub_dir);
	for (r = 0; r < 5; r++) {
		memcpy(mut_bytes, src_bytes, src_size);
		mut_bytes[frame_start[2]] ^= 0x55U;
		error = write_entire_file(work_path, mut_bytes, src_size);
		if (error != 0) {
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 1U) {
			fprintf(stderr, "flip: prune round %d failed\n", r);
			ol_db_close(db);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		ol_db_close(db);
	}
	bad_count = count_bad_files(sub_dir, "data.db");
	free(mut_bytes);
	free(src_bytes);
	if (bad_count != 3) {
		fprintf(stderr, "flip: expected 3 pruned .bad- files, got %d\n", bad_count);
		return 1;
	}
	return 0;
}

/* Corrupts 512B and 4096B blocks of a large final frame with zeros, garbage and earlier file bytes. */
static int
scenario_blocks(
	const char *dir)
{
	char src_path[512];
	char work_path[512];
	char key_buf[32];
	unsigned char chunk_val[1024];
	unsigned char *src_bytes;
	unsigned char *mut_bytes;
	size_t src_size;
	size_t last_start;
	size_t last_len;
	size_t block_size;
	size_t num_blocks;
	size_t blk;
	size_t off;
	size_t span;
	size_t k;
	uint32_t rng;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	int mode;
	int trial;
	int changed_any;
	int bsize_idx;
	int i;
	int error;

	/* Builds 5 earlier commits (~10 KiB of valid earlier frames) then 1 large 48 KiB final commit. */
	(void)snprintf(src_path, sizeof(src_path), "%s/src.db", dir);
	(void)snprintf(work_path, sizeof(work_path), "%s/work.db", dir);
	error = ol_db_open(src_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	for (i = 0; i < 5; i++) {
		(void)ol_batch_new(&batch);
		(void)snprintf(key_buf, sizeof(key_buf), "prev/%d", i);
		memset(chunk_val, (int)('A' + i), sizeof(chunk_val));
		(void)ol_batch_put(batch, key_buf, chunk_val, sizeof(chunk_val));
		(void)snprintf(key_buf, sizeof(key_buf), "prev2/%d", i);
		(void)ol_batch_put(batch, key_buf, chunk_val, sizeof(chunk_val));
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			return 1;
		}
	}
	if (stat(src_path, &st) != 0) {
		ol_db_close(db);
		return 1;
	}
	last_start = (size_t)st.st_size;

	/* Commits the large 48 KiB final batch. */
	(void)ol_batch_new(&batch);
	for (i = 0; i < 48; i++) {
		(void)snprintf(key_buf, sizeof(key_buf), "last/%02d", i);
		memset(chunk_val, (int)('a' + (i % 26)), sizeof(chunk_val));
		(void)ol_batch_put(batch, key_buf, chunk_val, sizeof(chunk_val));
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	if (error != 0)
		return 1;

	error = read_entire_file(src_path, &src_bytes, &src_size);
	if (error != 0)
		return 1;
	mut_bytes = malloc(src_size);
	if (mut_bytes == NULL) {
		free(src_bytes);
		return 1;
	}
	last_len = src_size - last_start;
	rng = 0x12345678U;

	/* Corrupts each individual 512B and 4096B block with zeros, garbage, and earlier frames. */
	for (bsize_idx = 0; bsize_idx < 2; bsize_idx++) {
		block_size = bsize_idx == 0 ? 512U : 4096U;
		num_blocks = (last_len + block_size - 1U) / block_size;
		for (blk = 0U; blk < num_blocks; blk++) {
			for (mode = 0; mode < 3; mode++) {
				memcpy(mut_bytes, src_bytes, src_size);
				off = last_start + blk * block_size;
				span = block_size;
				if (off + span > src_size)
					span = src_size - off;
				if (mode == 0) {
					memset(mut_bytes + off, 0, span);
				} else if (mode == 1) {
					for (k = 0U; k < span; k++)
						mut_bytes[off + k] = (unsigned char)(next_rand(&rng) & 0xffU);
				} else {
					/* Copies bytes from the earlier valid frames of this same DB. */
					memcpy(mut_bytes + off, src_bytes + 32U + ((blk * 131U) % (last_start - 32U - span)), span);
				}
				if (memcmp(mut_bytes + off, src_bytes + off, span) == 0)
					mut_bytes[off] ^= 0xffU;

				error = write_entire_file(work_path, mut_bytes, src_size);
				if (error != 0) {
					free(mut_bytes);
					free(src_bytes);
					return 1;
				}
				damaged = 99U;
				error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
				if (error != 0 || damaged != 0U || ol_db_serial(db) != 5U || ol_db_count(db, NULL) != 10U) {
					fprintf(stderr, "blocks: single bsize=%zu blk=%zu mode=%d err=%d damaged=%u serial=%llu count=%zu\n",
						block_size, blk, mode, error, damaged,
						(unsigned long long)ol_db_serial(db), ol_db_count(db, NULL));
					ol_db_close(db);
					free(mut_bytes);
					free(src_bytes);
					return 1;
				}
				ol_db_close(db);
			}
		}
	}

	/* Runs 500 random multi-block corruptions (mixing 512B and 4096B blocks). */
	for (trial = 0; trial < 500; trial++) {
		block_size = (trial % 2 == 0) ? 512U : 4096U;
		num_blocks = (last_len + block_size - 1U) / block_size;
		memcpy(mut_bytes, src_bytes, src_size);
		changed_any = 0;
		for (blk = 0U; blk < num_blocks; blk++) {
			mode = (int)(next_rand(&rng) % 4U);
			if (mode == 3)
				continue;
			off = last_start + blk * block_size;
			span = block_size;
			if (off + span > src_size)
				span = src_size - off;
			if (mode == 0) {
				memset(mut_bytes + off, 0, span);
			} else if (mode == 1) {
				for (k = 0U; k < span; k++)
					mut_bytes[off + k] = (unsigned char)(next_rand(&rng) & 0xffU);
			} else {
				memcpy(mut_bytes + off, src_bytes + 32U + (next_rand(&rng) % (last_start - 32U - span)), span);
			}
			changed_any = 1;
		}
		if (changed_any == 0 || memcmp(mut_bytes + last_start, src_bytes + last_start, last_len) == 0)
			mut_bytes[last_start] ^= 0xffU;

		error = write_entire_file(work_path, mut_bytes, src_size);
		if (error != 0) {
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		damaged = 99U;
		error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 0U || ol_db_serial(db) != 5U || ol_db_count(db, NULL) != 10U) {
			fprintf(stderr, "blocks: random trial=%d err=%d damaged=%u serial=%llu count=%zu\n",
				trial, error, damaged, (unsigned long long)ol_db_serial(db), ol_db_count(db, NULL));
			ol_db_close(db);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		if (trial == 0 || trial == 499) {
			error = ol_db_get(db, "prev/4", &got, &got_len);
			if (error != 0 || got_len != 1024U || ((unsigned char *)got)[0] != 'E') {
				fprintf(stderr, "blocks: prev/4 content corrupted\n");
				free(got);
				ol_db_close(db);
				free(mut_bytes);
				free(src_bytes);
				return 1;
			}
			free(got);
		}
		ol_db_close(db);
	}

	free(mut_bytes);
	free(src_bytes);
	if (count_bad_files(dir, "work.db") != 0) {
		fprintf(stderr, "blocks: unexpected .bad- files created\n");
		return 1;
	}
	return 0;
}

/* Tests foreign-nonce frame rejection and single-copy vs dual-copy header corruption. */
static int
scenario_foreign_header(
	const char *dir)
{
	char path_a[512];
	char path_b[512];
	char sub[512];
	char work[1024];
	char bad_full[1024];
	unsigned char *bytes_a;
	unsigned char *bytes_b;
	unsigned char *foreign_frame;
	unsigned char *combined;
	unsigned char *bad_bytes;
	size_t size_a;
	size_t size_b;
	size_t foreign_len;
	size_t frame1_end;
	size_t frame2_end;
	size_t bad_size;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	DIR *d;
	struct dirent *e;
	size_t b;
	int i;
	int error;

	/* Creates DB B with 6 commits so its last frame has serial 6 (> DB A's serials). */
	(void)snprintf(path_b, sizeof(path_b), "%s/db_b.db", dir);
	error = ol_db_open(path_b, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	frame1_end = 32U;
	for (i = 0; i < 6; i++) {
		if (stat(path_b, &st) != 0) {
			ol_db_close(db);
			return 1;
		}
		frame1_end = (size_t)st.st_size;
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, "evil", "pwn", 3U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			return 1;
		}
	}
	ol_db_close(db);

	error = read_entire_file(path_b, &bytes_b, &size_b);
	if (error != 0)
		return 1;
	foreign_frame = bytes_b + frame1_end;
	foreign_len = size_b - frame1_end;

	/* Creates DB A with commit 1, commit 2 embedding foreign_frame inside a value, and commit 3. */
	(void)snprintf(path_a, sizeof(path_a), "%s/db_a.db", dir);
	error = ol_db_open(path_a, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		free(bytes_b);
		return 1;
	}
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k1", "v1", 2U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)stat(path_a, &st);
	frame1_end = (size_t)st.st_size;

	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "holder", foreign_frame, foreign_len);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)stat(path_a, &st);
	frame2_end = (size_t)st.st_size;

	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k3", "v3", 2U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);

	error = read_entire_file(path_a, &bytes_a, &size_a);
	if (error != 0) {
		free(bytes_b);
		return 1;
	}

	/* Case 1: Foreign frame inside corrupted middle frame's value must never be recovered. */
	(void)snprintf(sub, sizeof(sub), "%s/f_midval", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(work, sizeof(work), "%s/data.db", sub);
	combined = malloc(size_a + foreign_len + 16U);
	if (combined == NULL) {
		free(bytes_a);
		free(bytes_b);
		return 1;
	}
	memcpy(combined, bytes_a, size_a);
	combined[frame1_end] ^= 0xffU;
	(void)write_entire_file(work, combined, size_a);
	error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 2U ||
	    ol_db_get(db, "evil", &got, &got_len) != ENOENT) {
		fprintf(stderr, "foreign: midval test failed\n");
		ol_db_close(db);
		free(combined);
		free(bytes_a);
		free(bytes_b);
		return 1;
	}
	ol_db_close(db);

	/* Case 2: Foreign frame appended after corruption at the tail must not be recovered or mark damage. */
	(void)snprintf(sub, sizeof(sub), "%s/f_tail", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(work, sizeof(work), "%s/data.db", sub);
	memcpy(combined, bytes_a, size_a);
	memset(combined + size_a, 0xaa, 16U);
	memcpy(combined + size_a + 16U, foreign_frame, foreign_len);
	(void)write_entire_file(work, combined, size_a + 16U + foreign_len);
	error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 3U ||
	    ol_db_get(db, "evil", &got, &got_len) != ENOENT) {
		fprintf(stderr, "foreign: tail test failed err=%d damaged=%u count=%zu\n",
			error, damaged, ol_db_count(db, NULL));
		ol_db_close(db);
		free(combined);
		free(bytes_a);
		free(bytes_b);
		return 1;
	}
	ol_db_close(db);

	/* Case 3: Foreign frame placed after corruption inside a gap before a real frame. */
	(void)snprintf(sub, sizeof(sub), "%s/f_gap", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(work, sizeof(work), "%s/data.db", sub);
	memcpy(combined, bytes_a, frame1_end);
	memset(combined + frame1_end, 0x55, 8U);
	memcpy(combined + frame1_end + 8U, foreign_frame, foreign_len);
	memcpy(combined + frame1_end + 8U + foreign_len, bytes_a + frame2_end, size_a - frame2_end);
	(void)write_entire_file(work, combined, frame1_end + 8U + foreign_len + (size_a - frame2_end));
	error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 2U ||
	    ol_db_get(db, "evil", &got, &got_len) != ENOENT) {
		fprintf(stderr, "foreign: gap test failed\n");
		ol_db_close(db);
		free(combined);
		free(bytes_a);
		free(bytes_b);
		return 1;
	}
	ol_db_close(db);

	/* Header test 1: Flip every byte 0..15 of Copy 0; all 3 records must survive with damaged=1. */
	for (b = 0U; b < 16U; b++) {
		(void)snprintf(sub, sizeof(sub), "%s/h1_%zu", dir, b);
		(void)mkdir(sub, 0700);
		(void)snprintf(work, sizeof(work), "%s/data.db", sub);
		memcpy(combined, bytes_a, size_a);
		combined[b] ^= 0x01U;
		(void)write_entire_file(work, combined, size_a);
		error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 3U) {
			fprintf(stderr, "header: copy0 byte=%zu failed err=%d damaged=%u count=%zu\n",
				b, error, damaged, ol_db_count(db, NULL));
			ol_db_close(db);
			free(combined);
			free(bytes_a);
			free(bytes_b);
			return 1;
		}
		ol_db_close(db);
	}

	/* Header test 2: Corrupt BOTH copies; opens empty with damaged=1 and exact original in .bad-. */
	for (i = 0; i < 4; i++) {
		(void)snprintf(sub, sizeof(sub), "%s/h2_%d", dir, i);
		(void)mkdir(sub, 0700);
		(void)snprintf(work, sizeof(work), "%s/data.db", sub);
		memcpy(combined, bytes_a, size_a);
		if (i == 0) {
			combined[0] ^= 0xffU;
			combined[16] ^= 0xffU;
		} else if (i == 1) {
			combined[8] ^= 0x01U;
			combined[24] ^= 0x02U;
		} else if (i == 2) {
			combined[0] ^= 0xffU;
			combined[24] ^= 0xffU;
		} else {
			memset(combined, 0x5a, 32U);
		}
		(void)write_entire_file(work, combined, size_a);
		error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 0U || ol_db_serial(db) != 0U) {
			fprintf(stderr, "header: both copies case=%d failed\n", i);
			ol_db_close(db);
			free(combined);
			free(bytes_a);
			free(bytes_b);
			return 1;
		}
		ol_db_close(db);

		/* Verifies the .bad- backup contains every byte of the original corrupted file. */
		d = opendir(sub);
		bad_full[0] = '\0';
		if (d != NULL) {
			for (;;) {
				e = readdir(d);
				if (e == NULL)
					break;
				if (strncmp(e->d_name, "data.db.bad-", 12U) == 0) {
					(void)snprintf(bad_full, sizeof(bad_full), "%s/%s", sub, e->d_name);
					break;
				}
			}
			(void)closedir(d);
		}
		if (bad_full[0] == '\0' || read_entire_file(bad_full, &bad_bytes, &bad_size) != 0) {
			fprintf(stderr, "header: missing .bad- in case %d\n", i);
			free(combined);
			free(bytes_a);
			free(bytes_b);
			return 1;
		}
		if (bad_size != size_a || memcmp(bad_bytes, combined, size_a) != 0) {
			fprintf(stderr, "header: .bad- bytes differ in case %d\n", i);
			free(bad_bytes);
			free(combined);
			free(bytes_a);
			free(bytes_b);
			return 1;
		}
		free(bad_bytes);
	}

	free(combined);
	free(bytes_a);
	free(bytes_b);
	return 0;
}

/* Runs a writer process and reader process concurrently for 10 seconds across compactions. */
static int
scenario_concurrent(
	const char *dir)
{
	char path[512];
	char key_buf[32];
	char gen_str[32];
	unsigned char *churn;
	struct ol_db *db;
	struct ol_batch *batch;
	struct stat st;
	ino_t last_ino;
	int inode_changes;
	int refreshes;
	uint64_t start_ms;
	uint64_t prev_serial;
	uint64_t cur_serial;
	uint64_t prev_gen;
	uint64_t cur_gen;
	uint64_t key_gen;
	uint64_t gen;
	void *got;
	size_t got_len;
	unsigned damaged;
	unsigned changed;
	pid_t child;
	int status;
	int k;
	int error;

	/* Creates initial coherent generation 1 before forking. */
	(void)snprintf(path, sizeof(path), "%s/conc.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	(void)ol_batch_new(&batch);
	for (k = 0; k < 10; k++) {
		(void)snprintf(key_buf, sizeof(key_buf), "g/%d", k);
		(void)ol_batch_put(batch, key_buf, "1", 1U);
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	if (error != 0)
		return 1;

	/* Forks the writer process, which commits coherent generations with 256 KiB churn for 10s. */
	child = fork();
	if (child < 0)
		return 1;
	if (child == 0) {
		churn = malloc(256U * 1024U);
		if (churn == NULL)
			_exit(1);
		error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
		if (error != 0)
			_exit(1);
		start_ms = now_ms();
		gen = 2U;
		while (now_ms() - start_ms < 10000ULL) {
			(void)ol_batch_new(&batch);
			(void)snprintf(gen_str, sizeof(gen_str), "%llu", (unsigned long long)gen);
			for (k = 0; k < 10; k++) {
				(void)snprintf(key_buf, sizeof(key_buf), "g/%d", k);
				(void)ol_batch_put(batch, key_buf, gen_str, strlen(gen_str));
			}
			memset(churn, (int)(gen & 0xffU), 256U * 1024U);
			(void)ol_batch_put(batch, "churn", churn, 256U * 1024U);
			error = ol_db_commit(db, batch);
			ol_batch_free(batch);
			if (error != 0) {
				ol_db_close(db);
				free(churn);
				_exit(1);
			}
			gen++;
		}
		ol_db_close(db);
		free(churn);
		_exit(0);
	}

	/* Parent acts as the concurrent reader for 10 seconds, verifying monotonicity and atomicity. */
	error = ol_db_open(path, 0U, &db, &damaged);
	if (error != 0) {
		(void)kill(child, SIGKILL);
		(void)waitpid(child, &status, 0);
		return 1;
	}
	last_ino = 0;
	if (stat(path, &st) == 0)
		last_ino = st.st_ino;
	inode_changes = 0;
	refreshes = 0;
	prev_serial = ol_db_serial(db);
	prev_gen = 0U;
	start_ms = now_ms();
	while (now_ms() - start_ms < 10000ULL) {
		error = ol_db_refresh(db, &changed);
		if (error != 0) {
			fprintf(stderr, "concurrent: reader refresh err=%d\n", error);
			ol_db_close(db);
			(void)waitpid(child, &status, 0);
			return 1;
		}
		if (changed != 0U)
			refreshes++;
		if (stat(path, &st) == 0 && st.st_ino != last_ino) {
			last_ino = st.st_ino;
			inode_changes++;
		}
		cur_serial = ol_db_serial(db);
		if (cur_serial < prev_serial) {
			fprintf(stderr, "concurrent: serial went backwards %llu < %llu\n",
				(unsigned long long)cur_serial, (unsigned long long)prev_serial);
			ol_db_close(db);
			(void)waitpid(child, &status, 0);
			return 1;
		}
		prev_serial = cur_serial;

		/* Verifies all 10 keys report the exact same generation (no torn commits). */
		cur_gen = 0U;
		for (k = 0; k < 10; k++) {
			(void)snprintf(key_buf, sizeof(key_buf), "g/%d", k);
			error = ol_db_get(db, key_buf, &got, &got_len);
			if (error != 0) {
				fprintf(stderr, "concurrent: missing key %s err=%d\n", key_buf, error);
				ol_db_close(db);
				(void)waitpid(child, &status, 0);
				return 1;
			}
			key_gen = (uint64_t)strtoull((char *)got, NULL, 10);
			free(got);
			if (k == 0) {
				cur_gen = key_gen;
			} else if (key_gen != cur_gen) {
				fprintf(stderr, "concurrent: torn batch g/0=%llu g/%d=%llu\n",
					(unsigned long long)cur_gen, k, (unsigned long long)key_gen);
				ol_db_close(db);
				(void)waitpid(child, &status, 0);
				return 1;
			}
		}
		if (cur_gen < prev_gen) {
			fprintf(stderr, "concurrent: generation went backwards %llu < %llu\n",
				(unsigned long long)cur_gen, (unsigned long long)prev_gen);
			ol_db_close(db);
			(void)waitpid(child, &status, 0);
			return 1;
		}
		prev_gen = cur_gen;
	}
	ol_db_close(db);

	/* Waits for writer exit and verifies compactions were observed. */
	if (waitpid(child, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "concurrent: writer exited abnormally\n");
		return 1;
	}
	fprintf(stderr, "concurrent: refreshes=%d compactions=%d final_serial=%llu final_gen=%llu\n",
		refreshes, inode_changes, (unsigned long long)prev_serial, (unsigned long long)prev_gen);
	if (refreshes == 0 || inode_changes == 0) {
		fprintf(stderr, "concurrent: expected refreshes and compactions during 10s run\n");
		return 1;
	}
	return 0;
}

/* Reader thread worker used by the 4-thread TSan scenario. */
static void *
tsan_reader_worker(
	void *arg)
{
	struct tsan_ctx *ctx;
	char key_buf[64];
	void *got;
	size_t got_len;
	int done;
	int error;

	ctx = arg;
	for (;;) {
		(void)pthread_mutex_lock(&ctx->stop_lock);
		done = ctx->stop;
		(void)pthread_mutex_unlock(&ctx->stop_lock);
		if (done != 0)
			break;

		(void)ol_db_serial(ctx->db);
		(void)ol_db_count(ctx->db, "t/");
		error = ol_db_next(ctx->db, "t/", NULL, key_buf, sizeof(key_buf));
		if (error == 0) {
			got = NULL;
			got_len = 0U;
			error = ol_db_get(ctx->db, key_buf, &got, &got_len);
			if (error == 0)
				free(got);
			else if (error != ENOENT) {
				(void)pthread_mutex_lock(&ctx->stop_lock);
				ctx->failed = 1;
				(void)pthread_mutex_unlock(&ctx->stop_lock);
			}
		}
	}
	return NULL;
}

/* Refresh thread worker used by the 4-thread TSan scenario on a shared reader handle. */
static void *
tsan_refresh_worker(
	void *arg)
{
	struct tsan_ctx *ctx;
	unsigned changed;
	int done;
	int error;

	ctx = arg;
	for (;;) {
		(void)pthread_mutex_lock(&ctx->stop_lock);
		done = ctx->stop;
		(void)pthread_mutex_unlock(&ctx->stop_lock);
		if (done != 0)
			break;

		error = ol_db_refresh(ctx->db, &changed);
		if (error != 0) {
			(void)pthread_mutex_lock(&ctx->stop_lock);
			ctx->failed = 1;
			(void)pthread_mutex_unlock(&ctx->stop_lock);
		}
	}
	return NULL;
}

/* Writer thread worker committing updates and churn for the 4-thread TSan scenario. */
static void *
tsan_writer_worker(
	void *arg)
{
	struct tsan_ctx *ctx;
	struct ol_batch *batch;
	unsigned char *churn;
	char key_buf[32];
	char val_buf[32];
	unsigned iter;
	int done;
	int error;

	ctx = arg;
	churn = malloc(128U * 1024U);
	if (churn == NULL)
		return NULL;
	memset(churn, 'C', 128U * 1024U);
	iter = 0U;
	for (;;) {
		(void)pthread_mutex_lock(&ctx->stop_lock);
		done = ctx->stop;
		(void)pthread_mutex_unlock(&ctx->stop_lock);
		if (done != 0)
			break;

		(void)ol_batch_new(&batch);
		(void)snprintf(key_buf, sizeof(key_buf), "t/%u", iter % 16U);
		(void)snprintf(val_buf, sizeof(val_buf), "v%u", iter);
		(void)ol_batch_put(batch, key_buf, val_buf, strlen(val_buf));
		(void)ol_batch_put(batch, "churn", churn, 128U * 1024U);
		error = ol_db_commit(ctx->writer_db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			(void)pthread_mutex_lock(&ctx->stop_lock);
			ctx->failed = 1;
			(void)pthread_mutex_unlock(&ctx->stop_lock);
			break;
		}
		iter++;
	}
	free(churn);
	return NULL;
}

/* Exercises 4 threads sharing a writer handle and 4 threads sharing a reader handle under TSan. */
static int
scenario_tsan(
	const char *dir)
{
	char path[512];
	struct ol_db *wdb;
	struct ol_db *rdb;
	struct ol_batch *batch;
	struct tsan_ctx ctx;
	struct timespec nap;
	pthread_t threads[4];
	pthread_t bg_writer;
	unsigned damaged;
	int i;
	int error;

	(void)snprintf(path, sizeof(path), "%s/tsan.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &wdb, &damaged);
	if (error != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "t/0", "init", 4U);
	error = ol_db_commit(wdb, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(wdb);
		return 1;
	}

	/* Phase 1: 4 threads sharing one writer handle (1 writer + 3 readers). */
	memset(&ctx, 0, sizeof(ctx));
	(void)pthread_mutex_init(&ctx.stop_lock, NULL);
	ctx.db = wdb;
	ctx.writer_db = wdb;
	(void)pthread_create(&threads[0], NULL, tsan_writer_worker, &ctx);
	for (i = 1; i < 4; i++)
		(void)pthread_create(&threads[i], NULL, tsan_reader_worker, &ctx);
	nap.tv_sec = 2;
	nap.tv_nsec = 0;
	(void)nanosleep(&nap, NULL);
	(void)pthread_mutex_lock(&ctx.stop_lock);
	ctx.stop = 1;
	(void)pthread_mutex_unlock(&ctx.stop_lock);
	for (i = 0; i < 4; i++)
		(void)pthread_join(threads[i], NULL);
	if (ctx.failed != 0) {
		fprintf(stderr, "tsan: phase 1 failed\n");
		(void)pthread_mutex_destroy(&ctx.stop_lock);
		ol_db_close(wdb);
		return 1;
	}

	/* Phase 2: 4 threads sharing one reader handle (1 refresher + 3 readers) while writer runs. */
	error = ol_db_open(path, 0U, &rdb, &damaged);
	if (error != 0) {
		(void)pthread_mutex_destroy(&ctx.stop_lock);
		ol_db_close(wdb);
		return 1;
	}
	ctx.db = rdb;
	ctx.writer_db = wdb;
	ctx.stop = 0;
	(void)pthread_create(&bg_writer, NULL, tsan_writer_worker, &ctx);
	(void)pthread_create(&threads[0], NULL, tsan_refresh_worker, &ctx);
	for (i = 1; i < 4; i++)
		(void)pthread_create(&threads[i], NULL, tsan_reader_worker, &ctx);
	(void)nanosleep(&nap, NULL);
	(void)pthread_mutex_lock(&ctx.stop_lock);
	ctx.stop = 1;
	(void)pthread_mutex_unlock(&ctx.stop_lock);
	(void)pthread_join(bg_writer, NULL);
	for (i = 0; i < 4; i++)
		(void)pthread_join(threads[i], NULL);

	(void)pthread_mutex_destroy(&ctx.stop_lock);
	ol_db_close(rdb);
	ol_db_close(wdb);
	if (ctx.failed != 0) {
		fprintf(stderr, "tsan: phase 2 failed\n");
		return 1;
	}
	return 0;
}

/* Measures 100,000 entries in 1,000-entry batches, reopen latency and 1-entry commit latency. */
static int
scenario_perf(
	const char *dir)
{
	char path[512];
	char key[32];
	char val[64];
	struct ol_db *db;
	struct ol_batch *batch;
	unsigned damaged;
	uint64_t t0;
	uint64_t t1;
	uint64_t batch_ms;
	uint64_t open_ms;
	uint64_t single_ms;
	unsigned b;
	unsigned k;
	int error;

	(void)snprintf(path, sizeof(path), "%s/perf.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;

	/* Inserts 100,000 entries in 100 batches of 1,000. */
	memset(val, 'x', 48U);
	val[48] = '\0';
	t0 = now_ms();
	for (b = 0U; b < 100U; b++) {
		(void)ol_batch_new(&batch);
		for (k = 0U; k < 1000U; k++) {
			(void)snprintf(key, sizeof(key), "i/stream/%06u", b * 1000U + k);
			(void)ol_batch_put(batch, key, val, 48U);
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			return 1;
		}
	}
	t1 = now_ms();
	batch_ms = t1 - t0;
	ol_db_close(db);

	/* Measures reopening the 100,000-entry database. */
	t0 = now_ms();
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	t1 = now_ms();
	open_ms = t1 - t0;
	if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 100000U) {
		ol_db_close(db);
		return 1;
	}

	/* Measures committing 1 entry into the 100,000-entry database. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "i/stream/single", val, 48U);
	t0 = now_ms();
	error = ol_db_commit(db, batch);
	t1 = now_ms();
	single_ms = t1 - t0;
	ol_batch_free(batch);
	ol_db_close(db);
	if (error != 0)
		return 1;

	printf("perf: 100k_in_1k_batches=%llums (avg=%.2fms/batch) open_100k=%llums single_commit=%llums\n",
	       (unsigned long long)batch_ms,
	       (double)batch_ms / 100.0,
	       (unsigned long long)open_ms,
	       (unsigned long long)single_ms);
	return 0;
}

#ifdef OL_DB_TEST_HOOKS

/* Resets all fault-injection counters to passthrough behavior. */
static void
hooks_reset(void)
{
	hook_kill_stage = 0;
	hook_pwrite_fail_at = 0;
	hook_pwrite_partial = 0;
	hook_pwrite_errno = 0;
	hook_pwrite_calls = 0;
	hook_fsync_fail_at = 0;
	hook_fsync_errno = 0;
	hook_fsync_calls = 0;
	hook_ftruncate_fail = 0;
	hook_rename_calls = 0;
}

/* Kills a child with SIGKILL at each of the 6 compaction stages and verifies clean recovery. */
static int
scenario_compact_kill(
	const char *dir)
{
	char base_path[512];
	char sub[512];
	char work[1024];
	char new_path[1024];
	char key_buf[32];
	unsigned char *block;
	struct ol_db *db;
	struct ol_batch *batch;
	struct stat st;
	void *got;
	size_t got_len;
	unsigned damaged;
	pid_t child;
	int status;
	int stage;
	int i;
	int error;

	/* Builds a ~5 MiB DB just below the dead-ratio compaction trigger: 20 x 128 KiB live + 19 x 128 KiB churn. */
	hooks_reset();
	(void)snprintf(base_path, sizeof(base_path), "%s/precompact.db", dir);
	block = malloc(128U * 1024U);
	if (block == NULL)
		return 1;
	error = ol_db_open(base_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		free(block);
		return 1;
	}
	(void)ol_batch_new(&batch);
	for (i = 0; i < 20; i++) {
		(void)snprintf(key_buf, sizeof(key_buf), "live/%02d", i);
		memset(block, (int)('A' + i), 128U * 1024U);
		(void)ol_batch_put(batch, key_buf, block, 128U * 1024U);
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(db);
		free(block);
		return 1;
	}
	for (i = 0; i < 19; i++) {
		(void)ol_batch_new(&batch);
		memset(block, (int)('0' + (i % 10)), 128U * 1024U);
		(void)ol_batch_put(batch, "churn", block, 128U * 1024U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			free(block);
			return 1;
		}
	}
	ol_db_close(db);
	if (hook_rename_calls != 0) {
		fprintf(stderr, "compact_kill: compacted too early during setup\n");
		free(block);
		return 1;
	}

	/* Exercises SIGKILL at every compaction stage 1..6. */
	for (stage = 1; stage <= 6; stage++) {
		(void)snprintf(sub, sizeof(sub), "%s/stage_%d", dir, stage);
		(void)mkdir(sub, 0700);
		(void)snprintf(work, sizeof(work), "%s/data.db", sub);
		(void)snprintf(new_path, sizeof(new_path), "%s/data.db.new", sub);
		error = copy_file(base_path, work);
		if (error != 0) {
			free(block);
			return 1;
		}

		child = fork();
		if (child < 0) {
			free(block);
			return 1;
		}
		if (child == 0) {
			hooks_reset();
			hook_kill_stage = stage;
			error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
			if (error != 0)
				_exit(2);
			for (i = 0; i < 4; i++) {
				(void)ol_batch_new(&batch);
				memset(block, (int)('a' + i), 128U * 1024U);
				(void)ol_batch_put(batch, "churn", block, 128U * 1024U);
				(void)ol_batch_put(batch, "after", "yes", 3U);
				(void)ol_db_commit(db, batch);
				ol_batch_free(batch);
			}
			ol_db_close(db);
			_exit(3);
		}
		if (waitpid(child, &status, 0) < 0 || !WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) {
			fprintf(stderr, "compact_kill: stage=%d child did not die from SIGKILL (status=0x%x)\n",
				stage, status);
			free(block);
			return 1;
		}

		/* Verifies reader sees a clean, unmixed database before writer even reopens. */
		hooks_reset();
		error = ol_db_open(work, 0U, &db, &damaged);
		if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 22U) {
			fprintf(stderr, "compact_kill: stage=%d reader open failed err=%d count=%zu\n",
				stage, error, ol_db_count(db, NULL));
			ol_db_close(db);
			free(block);
			return 1;
		}
		ol_db_close(db);

		/* Reopens writer: cleans up .new, reports damaged=0, all 22 keys intact. */
		error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 22U) {
			fprintf(stderr, "compact_kill: stage=%d writer reopen failed err=%d damaged=%u count=%zu\n",
				stage, error, damaged, ol_db_count(db, NULL));
			ol_db_close(db);
			free(block);
			return 1;
		}
		if (stat(new_path, &st) == 0 || count_bad_files(sub, "data.db") != 0) {
			fprintf(stderr, "compact_kill: stage=%d leftover .new or .bad-\n", stage);
			ol_db_close(db);
			free(block);
			return 1;
		}
		for (i = 0; i < 20; i++) {
			(void)snprintf(key_buf, sizeof(key_buf), "live/%02d", i);
			error = ol_db_get(db, key_buf, &got, &got_len);
			if (error != 0 || got_len != 128U * 1024U ||
			    ((unsigned char *)got)[0] != (unsigned char)('A' + i) ||
			    ((unsigned char *)got)[128U * 1024U - 1U] != (unsigned char)('A' + i)) {
				fprintf(stderr, "compact_kill: stage=%d key %s corrupted\n", stage, key_buf);
				free(got);
				ol_db_close(db);
				free(block);
				return 1;
			}
			free(got);
		}
		error = ol_db_get(db, "after", &got, &got_len);
		if (error != 0 || got_len != 3U || strcmp((char *)got, "yes") != 0) {
			fprintf(stderr, "compact_kill: stage=%d missing after key\n", stage);
			free(got);
			ol_db_close(db);
			free(block);
			return 1;
		}
		free(got);
		ol_db_close(db);
	}

	free(block);
	return 0;
}

/* Exercises injected ENOSPC and EIO on pwrite, fsync, ftruncate, backup copy and compaction. */
static int
scenario_faults(
	const char *dir)
{
	char path[512];
	char bad_path[512];
	char comp_path[512];
	char new_path[512];
	unsigned char *orig;
	unsigned char *after_bytes;
	unsigned char *block;
	size_t orig_size;
	size_t after_size;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	int i;
	int error;

	/* Case 1: Partial pwrite fails with ENOSPC -> ftruncate reverts, handle remains usable. */
	hooks_reset();
	(void)snprintf(path, sizeof(path), "%s/f1.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k1", "v1", 2U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}

	hooks_reset();
	hook_pwrite_fail_at = 1;
	hook_pwrite_partial = 1;
	hook_pwrite_errno = ENOSPC;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k2_fail", "should_not_persist", 18U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != ENOSPC) {
		fprintf(stderr, "faults: partial pwrite expected ENOSPC got %d\n", error);
		ol_db_close(db);
		return 1;
	}

	/* Handle must remain usable after rolled-back ENOSPC. */
	hooks_reset();
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k3_ok", "v3", 2U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		fprintf(stderr, "faults: commit after ENOSPC failed err=%d\n", error);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Reopens and verifies only commits that returned 0 exist. */
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 2U ||
	    ol_db_get(db, "k2_fail", &got, &got_len) != ENOENT) {
		fprintf(stderr, "faults: reopen after ENOSPC mismatch\n");
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Case 2: pwrite fails AND ftruncate fails -> handle permanently EIO, reopen recovers. */
	hooks_reset();
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	hook_pwrite_fail_at = 1;
	hook_pwrite_partial = 1;
	hook_pwrite_errno = ENOSPC;
	hook_ftruncate_fail = 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k4_truncfail", "bad", 3U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != EIO) {
		fprintf(stderr, "faults: ftruncate failure expected EIO got %d\n", error);
		ol_db_close(db);
		return 1;
	}
	hooks_reset();
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k5_after_broken", "x", 1U);
	if (ol_db_commit(db, batch) != EIO || ol_db_get(db, "k1", &got, &got_len) != EIO) {
		fprintf(stderr, "faults: broken handle did not stay EIO\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	ol_batch_free(batch);
	ol_db_close(db);

	/* Reopening truncates the partial tail cleanly and keeps only 0-returning commits. */
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 2U ||
	    ol_db_get(db, "k4_truncfail", &got, &got_len) != ENOENT) {
		fprintf(stderr, "faults: reopen after ftruncate failure mismatch\n");
		ol_db_close(db);
		return 1;
	}

	/* Case 3: fsync fails with EIO -> commit returns EIO and handle stays permanently EIO. */
	hooks_reset();
	hook_fsync_fail_at = 1;
	hook_fsync_errno = EIO;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k6_fsyncfail", "x", 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != EIO) {
		fprintf(stderr, "faults: fsync failure expected EIO got %d\n", error);
		ol_db_close(db);
		return 1;
	}
	hooks_reset();
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k7_after_fsync", "x", 1U);
	if (ol_db_commit(db, batch) != EIO || ol_db_get(db, "k1", &got, &got_len) != EIO) {
		fprintf(stderr, "faults: handle after fsync failure did not stay EIO\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	ol_batch_free(batch);
	ol_db_close(db);

	/* Case 4: ENOSPC while copying damaged file to .bad- -> returns ENOSPC, original unchanged. */
	(void)snprintf(bad_path, sizeof(bad_path), "%s/bad_enospc.db", dir);
	hooks_reset();
	error = ol_db_open(bad_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "a", "1", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "b", "2", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);

	error = read_entire_file(bad_path, &orig, &orig_size);
	if (error != 0)
		return 1;
	orig[0] ^= 0xffU;
	(void)write_entire_file(bad_path, orig, orig_size);

	hooks_reset();
	hook_pwrite_fail_at = 1;
	hook_pwrite_errno = ENOSPC;
	db = NULL;
	error = ol_db_open(bad_path, OL_DB_WRITE, &db, &damaged);
	if (error != ENOSPC || db != NULL) {
		fprintf(stderr, "faults: backup ENOSPC expected ENOSPC got %d\n", error);
		ol_db_close(db);
		free(orig);
		return 1;
	}
	error = read_entire_file(bad_path, &after_bytes, &after_size);
	if (error != 0 || after_size != orig_size || memcmp(orig, after_bytes, orig_size) != 0) {
		fprintf(stderr, "faults: original file modified after backup ENOSPC\n");
		free(after_bytes);
		free(orig);
		return 1;
	}
	free(after_bytes);
	free(orig);

	/* Case 5: ENOSPC during compaction -> commit succeeds, .new removed, backoff 4 MiB works. */
	(void)snprintf(comp_path, sizeof(comp_path), "%s/comp_fail.db", dir);
	(void)snprintf(new_path, sizeof(new_path), "%s/comp_fail.db.new", dir);
	hooks_reset();
	block = malloc(256U * 1024U);
	if (block == NULL)
		return 1;
	memset(block, 'Z', 256U * 1024U);
	error = ol_db_open(comp_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		free(block);
		return 1;
	}

	/* Writes 15 x 256 KiB overwrites (~3.75 MiB, just below > 4 MiB threshold). */
	for (i = 0; i < 15; i++) {
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, "churn", block, 256U * 1024U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			free(block);
			return 1;
		}
	}

	/* Commit 16 triggers compaction; fail the 2nd pwrite (inside compaction's .new write). */
	hooks_reset();
	hook_pwrite_fail_at = 2;
	hook_pwrite_errno = ENOSPC;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "churn", block, 256U * 1024U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || stat(new_path, &st) == 0 || hook_rename_calls != 0) {
		fprintf(stderr, "faults: compaction ENOSPC did not clean up and continue err=%d\n", error);
		ol_db_close(db);
		free(block);
		return 1;
	}

	/* Next commit grows < 4 MiB -> must NOT retry compaction yet (rename_calls stays 0). */
	hooks_reset();
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "churn", block, 256U * 1024U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || hook_rename_calls != 0) {
		fprintf(stderr, "faults: compaction retried before 4 MiB growth\n");
		ol_db_close(db);
		free(block);
		return 1;
	}

	/* Growing by another 4 MiB (16 more 256 KiB commits) must trigger compaction and succeed. */
	for (i = 0; i < 16; i++) {
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, "churn", block, 256U * 1024U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			free(block);
			return 1;
		}
	}
	if (hook_rename_calls == 0) {
		fprintf(stderr, "faults: compaction did not retry after 4 MiB growth\n");
		ol_db_close(db);
		free(block);
		return 1;
	}
	ol_db_close(db);
	free(block);
	return 0;
}

#endif
