/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for ol_db_watch_* notifications in userland/desktop/libonline/db.[ch].
 *
 * Scenarios are invoked by name from tests/online-db-watch-host-test.sh:
 *   d1 - initial take reports all, subsequent takes report put and deleted keys
 *   d2 - failed pwrite/fsync commits, empty batches and compaction emit nothing
 *   d3 - same key committed 100 times collapses to 1; 1,000-key commit never splits
 *   d4 - exact 20,000 vs 20,001 key limit and 4 MiB byte limit transitions to all=1
 *   d5 - allocator failure on every allocation while recording -> commit 0, all=1
 *   d6 - ol_db_watch_wait immediate ready, no missed race, timeout, stop < 200 ms
 *   d7 - 3 committer threads + 2 mirror threads for 5 seconds with strict visibility
 *   d8 - two independent watchers receive identical sets; reader handle returns EROFS
 */

#include "userland/desktop/libonline/db.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Stress test configuration for D7. */
#define D7_WRITERS		3U
#define D7_KEYS_PER_WRITER	32U
#define D7_TOTAL_KEYS		(D7_WRITERS * D7_KEYS_PER_WRITER)

/*
 * Context shared between the committer and taker threads in D3.
 */
struct d3_ctx {
	struct ol_db *db;
	struct ol_db_watch *watch;
	pthread_mutex_t lock;
	int stop;
	int failed;
	int saw_1000;
};

/*
 * Context for background threads in D6 (wait wakeup and stop latency).
 */
struct d6_ctx {
	struct ol_db *db;
	struct ol_db_watch *watch;
	int wait_result;
	uint64_t done_ms;
};

/*
 * In-memory mirror of the D7 key space protected by its own outer lock.
 *
 * Lock order in D7 is always mirror.lock -> ol_db.lock -> ol_db_watch.lock,
 * verifying that callers may hold their own lock during ol_db_watch_take and
 * ol_db_get without deadlocking against concurrent commits.
 */
struct d7_mirror {
	pthread_mutex_t lock;
	struct ol_db *db;
	struct ol_db_watch *watch;
	uint64_t serial;
	int present[D7_TOTAL_KEYS];
	int ver[D7_TOTAL_KEYS];
};

/*
 * Shared coordinator state for the D7 5-second multi-thread stress scenario.
 */
struct d7_ctx {
	struct ol_db *db;
	struct d7_mirror mirrors[2];
	pthread_mutex_t stop_lock;
	int stop;
	int failed;
};

/*
 * Context passed to one D7 committer thread.
 */
struct d7_writer_arg {
	struct d7_ctx *ctx;
	unsigned tid;
};

/*
 * Context passed to one D7 mirror consumer thread.
 */
struct d7_mirror_arg {
	struct d7_ctx *ctx;
	unsigned idx;
};

#ifdef OL_DB_TEST_HOOKS
/* Fault-injection controls used only in the D2 test-hook build. */
static int hook_pwrite_fail;
static int hook_fsync_fail;
static int hook_rename_count;
#endif

#ifdef OL_DB_WRAP_ALLOC
/* Allocator-wrap controls used only in the D5 OOM build. */
static long alloc_armed;
static long alloc_count;
static long alloc_fail_at;
#endif

static uint64_t now_ms(void);
static int db_put_one(struct ol_db *db, const char *key, const void *val, size_t len);
static int db_del_one(struct ol_db *db, const char *key);
static int changes_has_key(const struct ol_db_changes *ch, const char *key);
static int scenario_d1(const char *dir);
static void *d3_taker_worker(void *arg);
static int scenario_d3(const char *dir);
static int scenario_d4(const char *dir);
static void *d6_waiter_worker(void *arg);
static int scenario_d6(const char *dir);
static int d7_key_index(const char *key);
static int d7_mirror_sync_locked(struct d7_mirror *m);
static void *d7_writer_worker(void *arg);
static void *d7_mirror_worker(void *arg);
static int scenario_d7(const char *dir);
static int scenario_d8(const char *dir);

#ifdef OL_DB_TEST_HOOKS
static int scenario_d2(const char *dir);
#endif

#ifdef OL_DB_WRAP_ALLOC
extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
static int alloc_should_fail(void);
static int scenario_d5(const char *dir);
#endif

#ifdef OL_DB_TEST_HOOKS

/*
 * Fault-injecting pwrite replacement for D2.
 */
ssize_t
ol_db_test_pwrite(
	int fd,
	const void *buf,
	size_t count,
	off_t offset)
{
	if (hook_pwrite_fail != 0) {
		errno = ENOSPC;
		return -1;
	}
	return pwrite(fd, buf, count, offset);
}

/*
 * Fault-injecting fsync replacement for D2.
 */
int
ol_db_test_fsync(
	int fd)
{
	if (hook_fsync_fail != 0) {
		errno = EIO;
		return -1;
	}
	return fsync(fd);
}

/*
 * Passthrough ftruncate replacement for D2.
 */
int
ol_db_test_ftruncate(
	int fd,
	off_t length)
{
	return ftruncate(fd, length);
}

/*
 * Counting rename replacement for D2 to confirm compaction occurred.
 */
int
ol_db_test_rename(
	const char *old_path,
	const char *new_path)
{
	hook_rename_count++;
	return rename(old_path, new_path);
}

/*
 * No-op compaction stage hook for D2.
 */
void
ol_db_test_compact_stage(
	int stage)
{
	(void)stage;
}

#endif

#ifdef OL_DB_WRAP_ALLOC

/*
 * Wrapped malloc injecting ENOMEM at alloc_fail_at when armed.
 */
void *
__wrap_malloc(
	size_t size)
{
	if (alloc_should_fail() != 0) {
		errno = ENOMEM;
		return NULL;
	}
	return __real_malloc(size);
}

/*
 * Wrapped calloc injecting ENOMEM at alloc_fail_at when armed.
 */
void *
__wrap_calloc(
	size_t nmemb,
	size_t size)
{
	if (alloc_should_fail() != 0) {
		errno = ENOMEM;
		return NULL;
	}
	return __real_calloc(nmemb, size);
}

/*
 * Wrapped realloc injecting ENOMEM at alloc_fail_at when armed.
 */
void *
__wrap_realloc(
	void *ptr,
	size_t size)
{
	if (alloc_should_fail() != 0) {
		errno = ENOMEM;
		return NULL;
	}
	return __real_realloc(ptr, size);
}

#endif

/*
 * Dispatches one named watcher test scenario.
 */
int
main(
	int argc,
	char **argv)
{
	const char *name;
	const char *dir;
	int cmp;
	int result;

	/* Requires scenario name and working directory arguments. */
	if (argc < 3) {
		fprintf(stderr, "usage: %s <scenario> <dir>\n", argv[0]);
		return 2;
	}
	name = argv[1];
	dir = argv[2];
	result = 2;

	/* Dispatches the requested scenario. */
	cmp = strcmp(name, "d1");
	if (cmp == 0)
		result = scenario_d1(dir);
#ifdef OL_DB_TEST_HOOKS
	cmp = strcmp(name, "d2");
	if (cmp == 0)
		result = scenario_d2(dir);
#endif
	cmp = strcmp(name, "d3");
	if (cmp == 0)
		result = scenario_d3(dir);
	cmp = strcmp(name, "d4");
	if (cmp == 0)
		result = scenario_d4(dir);
#ifdef OL_DB_WRAP_ALLOC
	cmp = strcmp(name, "d5");
	if (cmp == 0)
		result = scenario_d5(dir);
#endif
	cmp = strcmp(name, "d6");
	if (cmp == 0)
		result = scenario_d6(dir);
	cmp = strcmp(name, "d7");
	if (cmp == 0)
		result = scenario_d7(dir);
	cmp = strcmp(name, "d8");
	if (cmp == 0)
		result = scenario_d8(dir);

	if (result != 0)
		return result;

	/* Succeeded: watcher scenario passed. */
	return 0;
}

/* Returns monotonic time in milliseconds. */
static uint64_t
now_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* Commits one key/value put to db. */
static int
db_put_one(
	struct ol_db *db,
	const char *key,
	const void *val,
	size_t len)
{
	struct ol_batch *batch;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = ol_batch_put(batch, key, val, len);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0)
		return error;

	return 0;
}

/* Commits one key deletion to db. */
static int
db_del_one(
	struct ol_db *db,
	const char *key)
{
	struct ol_batch *batch;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = ol_batch_delete(batch, key);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0)
		return error;

	return 0;
}

/* Tells whether key appears in changes->keys. */
static int
changes_has_key(
	const struct ol_db_changes *ch,
	const char *key)
{
	size_t i;
	int cmp;

	for (i = 0U; i < ch->count; i++) {
		cmp = strcmp(ch->keys[i], key);
		if (cmp == 0)
			return 1;
	}
	return 0;
}

#ifdef OL_DB_WRAP_ALLOC
/* Increments the armed allocation counter and reports whether to fail this call. */
static int
alloc_should_fail(void)
{
	if (alloc_armed == 0)
		return 0;
	alloc_count++;
	if (alloc_fail_at > 0 && alloc_count == alloc_fail_at)
		return 1;
	return 0;
}
#endif

/* D1: First take says all; subsequent takes report only put and deleted keys. */
static int
scenario_d1(
	const char *dir)
{
	char path[512];
	struct ol_db *db;
	struct ol_db_watch *w;
	struct ol_db_changes ch;
	struct ol_batch *batch;
	unsigned damaged;
	int got;
	int error;

	/* Opens DB, inserts one pre-existing key, then opens a watch. */
	(void)snprintf(path, sizeof(path), "%s/d1.db", dir);
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	if (db_put_one(db, "pre/1", "init", 4U) != 0) {
		ol_db_close(db);
		return 1;
	}
	w = NULL;
	error = ol_db_watch_open(db, &w);
	if (error != 0 || w == NULL) {
		fprintf(stderr, "d1: watch_open err=%d\n", error);
		ol_db_close(db);
		return 1;
	}

	/* First take must report all=1, keys=NULL, count=0, serial=1. */
	got = ol_db_watch_take(w, &ch);
	if (got != 1 || ch.all != 1 || ch.keys != NULL || ch.count != 0U || ch.serial != 1U) {
		fprintf(stderr, "d1: first take got=%d all=%d count=%zu serial=%llu\n",
			got, ch.all, ch.count, (unsigned long long)ch.serial);
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	ol_db_changes_clear(&ch);

	/* Second take with no commits must return 0. */
	got = ol_db_watch_take(w, &ch);
	if (got != 0 || ch.all != 0 || ch.keys != NULL || ch.count != 0U) {
		fprintf(stderr, "d1: idle take returned %d\n", got);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}

	/* Empty batch commit must not produce any notification. */
	(void)ol_batch_new(&batch);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || ol_db_watch_take(w, &ch) != 0) {
		fprintf(stderr, "d1: empty batch notified watch\n");
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}

	/* Commits one put and one delete, then checks only those two keys arrive. */
	if (db_put_one(db, "a/new", "v", 1U) != 0 || db_del_one(db, "pre/1") != 0) {
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	got = ol_db_watch_take(w, &ch);
	if (got != 1 || ch.all != 0 || ch.count != 2U || ch.serial != 3U ||
	    changes_has_key(&ch, "a/new") == 0 || changes_has_key(&ch, "pre/1") == 0) {
		fprintf(stderr, "d1: put+del take mismatch got=%d all=%d count=%zu serial=%llu\n",
			got, ch.all, ch.count, (unsigned long long)ch.serial);
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	ol_db_changes_clear(&ch);

	ol_db_watch_close(w);
	ol_db_close(db);

	/* Succeeded: D1 passed. */
	return 0;
}

#ifdef OL_DB_TEST_HOOKS
/* D2: Failed pwrite/fsync commits and compaction emit no spurious watch entries. */
static int
scenario_d2(
	const char *dir)
{
	char path[512];
	char key[32];
	unsigned char *block;
	struct ol_db *db;
	struct ol_db_watch *w;
	struct ol_db_changes ch;
	struct ol_batch *batch;
	unsigned damaged;
	int i;
	int got;
	int error;

	/* Opens DB and drains the initial all=1 take. */
	hook_pwrite_fail = 0;
	hook_fsync_fail = 0;
	hook_rename_count = 0;
	(void)snprintf(path, sizeof(path), "%s/d2.db", dir);
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	w = NULL;
	if (ol_db_watch_open(db, &w) != 0) {
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(w, &ch);
	ol_db_changes_clear(&ch);

	/* Failed pwrite commit must return ENOSPC and emit nothing. */
	hook_pwrite_fail = 1;
	error = db_put_one(db, "fail/pwrite", "x", 1U);
	hook_pwrite_fail = 0;
	if (error != ENOSPC || ol_db_watch_take(w, &ch) != 0) {
		fprintf(stderr, "d2: pwrite fail err=%d notified watch\n", error);
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}

	/* Trigger compaction: rewritten live keys must NOT be added to watch. */
	block = malloc(256U * 1024U);
	if (block == NULL) {
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	memset(block, 'C', 256U * 1024U);
	(void)ol_batch_new(&batch);
	for (i = 0; i < 8; i++) {
		(void)snprintf(key, sizeof(key), "live/%02d", i);
		(void)ol_batch_put(batch, key, "v", 1U);
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		free(block);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(w, &ch);
	ol_db_changes_clear(&ch);

	/* Repeatedly overwrites only "churn" until compaction happens; watch must see only "churn". */
	for (i = 0; i < 24; i++) {
		error = db_put_one(db, "churn", block, 256U * 1024U);
		if (error != 0) {
			free(block);
			ol_db_watch_close(w);
			ol_db_close(db);
			return 1;
		}
		got = ol_db_watch_take(w, &ch);
		if (got != 1 || ch.all != 0 || ch.count != 1U ||
		    strcmp(ch.keys[0], "churn") != 0) {
			fprintf(stderr, "d2: compaction leaked keys at iter %d (count=%zu)\n",
				i, ch.count);
			ol_db_changes_clear(&ch);
			free(block);
			ol_db_watch_close(w);
			ol_db_close(db);
			return 1;
		}
		ol_db_changes_clear(&ch);
		if (hook_rename_count > 0)
			break;
	}
	free(block);
	if (hook_rename_count == 0) {
		fprintf(stderr, "d2: compaction did not trigger\n");
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}

	/* Failed fsync commit must return EIO and emit NOTHING to watch. */
	hook_fsync_fail = 1;
	error = db_put_one(db, "fail/fsync", "x", 1U);
	hook_fsync_fail = 0;
	if (error != EIO || ol_db_watch_take(w, &ch) != 0) {
		fprintf(stderr, "d2: fsync fail err=%d notified watch (all=%d count=%zu)\n",
			error, ch.all, ch.count);
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}

	ol_db_watch_close(w);
	ol_db_close(db);

	/* Succeeded: D2 passed. */
	return 0;
}
#endif

/* Continuously takes from watch during D3 and verifies 1,000-key commit never splits. */
static void *
d3_taker_worker(
	void *arg)
{
	struct d3_ctx *ctx;
	struct ol_db_changes ch;
	int done;
	int got;

	/* Spins taking batches until stopped, asserting each non-empty take has 1,000 keys. */
	ctx = arg;
	for (;;) {
		got = ol_db_watch_take(ctx->watch, &ch);
		if (got != 0) {
			if (ch.all != 0 || ch.count != 1000U) {
				fprintf(stderr, "d3: split or unexpected take all=%d count=%zu\n",
					ch.all, ch.count);
				(void)pthread_mutex_lock(&ctx->lock);
				ctx->failed = 1;
				(void)pthread_mutex_unlock(&ctx->lock);
			} else {
				(void)pthread_mutex_lock(&ctx->lock);
				ctx->saw_1000++;
				(void)pthread_mutex_unlock(&ctx->lock);
			}
			ol_db_changes_clear(&ch);
		}
		(void)pthread_mutex_lock(&ctx->lock);
		done = ctx->stop;
		(void)pthread_mutex_unlock(&ctx->lock);
		if (done != 0)
			break;
	}

	/* Drains one final time after writer finished. */
	got = ol_db_watch_take(ctx->watch, &ch);
	if (got != 0) {
		if (ch.all != 0 || ch.count != 1000U) {
			(void)pthread_mutex_lock(&ctx->lock);
			ctx->failed = 1;
			(void)pthread_mutex_unlock(&ctx->lock);
		} else {
			(void)pthread_mutex_lock(&ctx->lock);
			ctx->saw_1000++;
			(void)pthread_mutex_unlock(&ctx->lock);
		}
		ol_db_changes_clear(&ch);
	}
	return NULL;
}

/* D3: Deduplicating 100 updates of one key to 1, and atomic 1,000-key commits. */
static int
scenario_d3(
	const char *dir)
{
	char path[512];
	char key[32];
	char val[16];
	struct ol_db *db;
	struct ol_db_watch *w;
	struct ol_db_changes ch;
	struct ol_batch *batch;
	struct d3_ctx ctx;
	pthread_t taker;
	unsigned damaged;
	int i;
	int round;
	int got;
	int error;

	/* Opens DB and watch, draining the initial all=1 take. */
	(void)snprintf(path, sizeof(path), "%s/d3.db", dir);
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
		return 1;
	w = NULL;
	if (ol_db_watch_open(db, &w) != 0) {
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(w, &ch);
	ol_db_changes_clear(&ch);

	/* Commits the exact same key 100 times -> watch must collapse to 1 key. */
	for (i = 0; i < 100; i++) {
		(void)snprintf(val, sizeof(val), "v%d", i);
		if (db_put_one(db, "same/key", val, strlen(val)) != 0) {
			ol_db_watch_close(w);
			ol_db_close(db);
			return 1;
		}
	}
	got = ol_db_watch_take(w, &ch);
	if (got != 1 || ch.all != 0 || ch.count != 1U || strcmp(ch.keys[0], "same/key") != 0) {
		fprintf(stderr, "d3: 100 updates did not collapse to 1 (got=%d all=%d count=%zu)\n",
			got, ch.all, ch.count);
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	ol_db_changes_clear(&ch);

	/* Runs 10 rounds of 1,000-key commits while a taker thread spins concurrently. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.db = db;
	ctx.watch = w;
	(void)pthread_mutex_init(&ctx.lock, NULL);
	if (pthread_create(&taker, NULL, d3_taker_worker, &ctx) != 0) {
		(void)pthread_mutex_destroy(&ctx.lock);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	for (round = 0; round < 10; round++) {
		(void)ol_batch_new(&batch);
		for (i = 0; i < 1000; i++) {
			(void)snprintf(key, sizeof(key), "b/%04d", i);
			(void)snprintf(val, sizeof(val), "r%d", round);
			(void)ol_batch_put(batch, key, val, strlen(val));
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			(void)pthread_mutex_lock(&ctx.lock);
			ctx.failed = 1;
			(void)pthread_mutex_unlock(&ctx.lock);
			break;
		}
	}
	(void)pthread_mutex_lock(&ctx.lock);
	ctx.stop = 1;
	(void)pthread_mutex_unlock(&ctx.lock);
	(void)pthread_join(taker, NULL);
	(void)pthread_mutex_destroy(&ctx.lock);
	ol_db_watch_close(w);
	ol_db_close(db);

	if (ctx.failed != 0 || ctx.saw_1000 == 0) {
		fprintf(stderr, "d3: failed=%d saw_1000=%d\n", ctx.failed, ctx.saw_1000);
		return 1;
	}

	/* Succeeded: D3 passed. */
	return 0;
}

/* D4: Exact 20,000 vs 20,001 key count limit and 4 MiB key-byte limit. */
static int
scenario_d4(
	const char *dir)
{
	char path[512];
	char key[520];
	struct ol_db *db;
	struct ol_db_watch *w;
	struct ol_db_changes ch;
	struct ol_batch *batch;
	unsigned damaged;
	unsigned b;
	unsigned k;
	int got;
	int error;

	/* Opens DB and watch, draining the initial all=1 take. */
	(void)snprintf(path, sizeof(path), "%s/d4.db", dir);
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
		return 1;
	w = NULL;
	if (ol_db_watch_open(db, &w) != 0) {
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(w, &ch);
	ol_db_changes_clear(&ch);

	/* Commits exactly 20,000 distinct keys -> must stay all=0 with count=20,000. */
	for (b = 0U; b < 20U; b++) {
		(void)ol_batch_new(&batch);
		for (k = 0U; k < 1000U; k++) {
			(void)snprintf(key, sizeof(key), "k/%05u", b * 1000U + k);
			(void)ol_batch_put(batch, key, "x", 1U);
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_watch_close(w);
			ol_db_close(db);
			return 1;
		}
	}
	got = ol_db_watch_take(w, &ch);
	if (got != 1 || ch.all != 0 || ch.count != 20000U) {
		fprintf(stderr, "d4: 20000 keys got=%d all=%d count=%zu\n", got, ch.all, ch.count);
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	ol_db_changes_clear(&ch);

	/* Commits 20,000 keys plus 1 more -> must coalesce to all=1, keys=NULL, count=0. */
	for (b = 0U; b < 20U; b++) {
		(void)ol_batch_new(&batch);
		for (k = 0U; k < 1000U; k++) {
			(void)snprintf(key, sizeof(key), "k/%05u", b * 1000U + k);
			(void)ol_batch_put(batch, key, "y", 1U);
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_watch_close(w);
			ol_db_close(db);
			return 1;
		}
	}
	if (db_put_one(db, "k/20000", "y", 1U) != 0) {
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	got = ol_db_watch_take(w, &ch);
	if (got != 1 || ch.all != 1 || ch.keys != NULL || ch.count != 0U) {
		fprintf(stderr, "d4: 20001 keys got=%d all=%d count=%zu\n", got, ch.all, ch.count);
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	ol_db_changes_clear(&ch);

	/* After all=1 take, watch returns to per-key tracking. */
	if (db_put_one(db, "after/all", "ok", 2U) != 0) {
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	got = ol_db_watch_take(w, &ch);
	if (got != 1 || ch.all != 0 || ch.count != 1U || strcmp(ch.keys[0], "after/all") != 0) {
		fprintf(stderr, "d4: did not return to per-key mode after all=1\n");
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	ol_db_changes_clear(&ch);

	/* Commits exactly 4 MiB of key bytes (8,192 x 512-byte keys) -> must stay all=0. */
	memset(key, 'z', 512U);
	key[512] = '\0';
	for (b = 0U; b < 8U; b++) {
		(void)ol_batch_new(&batch);
		for (k = 0U; k < 1024U; k++) {
			(void)snprintf(key, 10U, "b%07u_", b * 1024U + k);
			key[9] = '_';
			(void)ol_batch_put(batch, key, "1", 1U);
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_watch_close(w);
			ol_db_close(db);
			return 1;
		}
	}
	got = ol_db_watch_take(w, &ch);
	if (got != 1 || ch.all != 0 || ch.count != 8192U) {
		fprintf(stderr, "d4: exact 4MiB got=%d all=%d count=%zu\n", got, ch.all, ch.count);
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	ol_db_changes_clear(&ch);

	/* Commits 4 MiB of key bytes plus 1 extra byte -> must coalesce to all=1. */
	for (b = 0U; b < 8U; b++) {
		(void)ol_batch_new(&batch);
		for (k = 0U; k < 1024U; k++) {
			(void)snprintf(key, 10U, "b%07u_", b * 1024U + k);
			key[9] = '_';
			(void)ol_batch_put(batch, key, "2", 1U);
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_watch_close(w);
			ol_db_close(db);
			return 1;
		}
	}
	if (db_put_one(db, "x", "2", 1U) != 0) {
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	got = ol_db_watch_take(w, &ch);
	if (got != 1 || ch.all != 1 || ch.keys != NULL || ch.count != 0U) {
		fprintf(stderr, "d4: 4MiB+1 got=%d all=%d count=%zu\n", got, ch.all, ch.count);
		ol_db_changes_clear(&ch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	ol_db_changes_clear(&ch);

	ol_db_watch_close(w);
	ol_db_close(db);

	/* Succeeded: D4 passed. */
	return 0;
}

#ifdef OL_DB_WRAP_ALLOC
/* D5: Every allocation failure inside watch recording keeps commit=0 and sets all=1. */
static int
scenario_d5(
	const char *dir)
{
	char path[512];
	char key[32];
	struct ol_db *db;
	struct ol_db_watch *w;
	struct ol_db_changes ch;
	struct ol_batch *batch;
	unsigned damaged;
	long n;
	long reached;
	int hit_watch_oom;
	int i;
	int got;
	int error;

	/* Opens DB and watch, draining the initial all=1 take. */
	(void)snprintf(path, sizeof(path), "%s/d5.db", dir);
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
		return 1;
	w = NULL;
	if (ol_db_watch_open(db, &w) != 0) {
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(w, &ch);
	ol_db_changes_clear(&ch);

	/* Prepares a 40-key batch so recording exercises keys realloc, buckets calloc and key malloc. */
	batch = NULL;
	if (ol_batch_new(&batch) != 0) {
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	for (i = 0; i < 40; i++) {
		(void)snprintf(key, sizeof(key), "oom/%02d", i);
		if (ol_batch_put(batch, key, "v", 1U) != 0) {
			ol_batch_free(batch);
			ol_db_watch_close(w);
			ol_db_close(db);
			return 1;
		}
	}

	/* Pre-commits all 40 keys so commit pre-allocations stay constant across every n. */
	if (ol_db_commit(db, batch) != 0) {
		ol_batch_free(batch);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(w, &ch);
	ol_db_changes_clear(&ch);

	/* Fails every allocation number 1..N during ol_db_commit with an active watch. */
	hit_watch_oom = 0;
	for (n = 1;; n++) {
		alloc_count = 0;
		alloc_fail_at = n;
		alloc_armed = 1;
		error = ol_db_commit(db, batch);
		alloc_armed = 0;
		reached = alloc_count;

		got = ol_db_watch_take(w, &ch);
		if (error == ENOMEM) {
			/* Commit failed before fsync: watch must remain completely empty. */
			if (got != 0) {
				fprintf(stderr, "d5: n=%ld commit ENOMEM still notified watch\n", n);
				ol_db_changes_clear(&ch);
				ol_batch_free(batch);
				ol_db_watch_close(w);
				ol_db_close(db);
				return 1;
			}
		} else if (error == 0) {
			if (reached >= n) {
				/* Allocation failed inside watch notification: MUST report all=1, never drop. */
				if (got != 1 || ch.all != 1 || ch.keys != NULL || ch.count != 0U) {
					fprintf(stderr, "d5: n=%ld watch OOM did not set all=1 (got=%d all=%d count=%zu)\n",
						n, got, ch.all, ch.count);
					ol_db_changes_clear(&ch);
					ol_batch_free(batch);
					ol_db_watch_close(w);
					ol_db_close(db);
					return 1;
				}
				hit_watch_oom++;
			} else {
				/* Past all allocations: all 40 keys must arrive intact. */
				if (got != 1 || ch.all != 0 || ch.count != 40U) {
					fprintf(stderr, "d5: n=%ld clean commit mismatch got=%d all=%d count=%zu\n",
						n, got, ch.all, ch.count);
					ol_db_changes_clear(&ch);
					ol_batch_free(batch);
					ol_db_watch_close(w);
					ol_db_close(db);
					return 1;
				}
				ol_db_changes_clear(&ch);
				break;
			}
		} else {
			fprintf(stderr, "d5: n=%ld unexpected commit err=%d\n", n, error);
			ol_db_changes_clear(&ch);
			ol_batch_free(batch);
			ol_db_watch_close(w);
			ol_db_close(db);
			return 1;
		}
		ol_db_changes_clear(&ch);
	}

	ol_batch_free(batch);
	ol_db_watch_close(w);
	ol_db_close(db);

	/* Verifies multiple distinct watch allocation points (keys, buckets, key copies) were hit. */
	if (hit_watch_oom < 10) {
		fprintf(stderr, "d5: too few watch OOM points exercised (%d)\n", hit_watch_oom);
		return 1;
	}

	/* Succeeded: D5 passed with zero leaks under ASan. */
	return 0;
}
#endif

/* Helper thread calling ol_db_watch_wait with no timeout in D6. */
static void *
d6_waiter_worker(
	void *arg)
{
	struct d6_ctx *ctx;

	ctx = arg;
	ctx->wait_result = ol_db_watch_wait(ctx->watch, -1);
	ctx->done_ms = now_ms();
	return NULL;
}

/* D6: wait immediate ready, commit between take and wait, timeout, stop < 200 ms. */
static int
scenario_d6(
	const char *dir)
{
	char path[512];
	struct ol_db *db;
	struct ol_db_watch *w;
	struct ol_db_changes ch;
	struct d6_ctx ctx;
	struct timespec nap;
	pthread_t waiter;
	uint64_t t0;
	uint64_t dt;
	unsigned damaged;
	int error;

	/* Opens DB and watch. */
	(void)snprintf(path, sizeof(path), "%s/d6.db", dir);
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
		return 1;
	w = NULL;
	if (ol_db_watch_open(db, &w) != 0) {
		ol_db_close(db);
		return 1;
	}

	/* 1. Initial all=1 is already pending -> wait(0) and wait(1000) return 0 immediately. */
	t0 = now_ms();
	error = ol_db_watch_wait(w, 0);
	if (error != 0 || ol_db_watch_wait(w, 1000) != 0 || now_ms() - t0 > 100ULL) {
		fprintf(stderr, "d6: immediate ready failed err=%d\n", error);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(w, &ch);
	ol_db_changes_clear(&ch);

	/* 2. Commit arriving between take and wait must not be missed. */
	if (db_put_one(db, "between", "1", 1U) != 0) {
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	error = ol_db_watch_wait(w, 1000);
	if (error != 0) {
		fprintf(stderr, "d6: missed commit between take and wait err=%d\n", error);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(w, &ch);
	ol_db_changes_clear(&ch);

	/* 3. Timeout returns ETIMEDOUT when no commits arrive. */
	if (ol_db_watch_wait(w, 0) != ETIMEDOUT) {
		fprintf(stderr, "d6: zero timeout did not return ETIMEDOUT\n");
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	t0 = now_ms();
	error = ol_db_watch_wait(w, 50);
	dt = now_ms() - t0;
	if (error != ETIMEDOUT || dt < 30ULL || dt > 1000ULL) {
		fprintf(stderr, "d6: 50ms timeout err=%d dt=%llu\n", error, (unsigned long long)dt);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}

	/* 4. Waiting thread wakes on commit with 0. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.db = db;
	ctx.watch = w;
	if (pthread_create(&waiter, NULL, d6_waiter_worker, &ctx) != 0) {
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	nap.tv_sec = 0;
	nap.tv_nsec = 30000000L;
	(void)nanosleep(&nap, NULL);
	if (db_put_one(db, "wake", "1", 1U) != 0) {
		ol_db_watch_stop(w);
		(void)pthread_join(waiter, NULL);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	(void)pthread_join(waiter, NULL);
	if (ctx.wait_result != 0) {
		fprintf(stderr, "d6: waiter wake on commit got %d\n", ctx.wait_result);
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(w, &ch);
	ol_db_changes_clear(&ch);

	/* 5. stop wakes a blocked infinite wait with ECANCELED within 200 ms, and stays ECANCELED. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.db = db;
	ctx.watch = w;
	if (pthread_create(&waiter, NULL, d6_waiter_worker, &ctx) != 0) {
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	(void)nanosleep(&nap, NULL);
	t0 = now_ms();
	ol_db_watch_stop(w);
	(void)pthread_join(waiter, NULL);
	if (ctx.wait_result != ECANCELED || ctx.done_ms - t0 > 200ULL) {
		fprintf(stderr, "d6: stop wake err=%d dt=%llu\n",
			ctx.wait_result, (unsigned long long)(ctx.done_ms - t0));
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}
	if (ol_db_watch_wait(w, 1000) != ECANCELED || ol_db_watch_wait(w, -1) != ECANCELED) {
		fprintf(stderr, "d6: wait after stop did not return ECANCELED\n");
		ol_db_watch_close(w);
		ol_db_close(db);
		return 1;
	}

	ol_db_watch_close(w);
	ol_db_close(db);

	/* Succeeded: D6 passed. */
	return 0;
}

/* Maps a D7 key "w/<tid>/<slot>" into [0, D7_TOTAL_KEYS - 1], or -1. */
static int
d7_key_index(
	const char *key)
{
	unsigned tid;
	unsigned slot;
	int matched;

	matched = sscanf(key, "w/%u/%u", &tid, &slot);
	if (matched != 2 || tid >= D7_WRITERS || slot >= D7_KEYS_PER_WRITER)
		return -1;
	return (int)(tid * D7_KEYS_PER_WRITER + slot);
}

/*
 * Applies all pending changes from m->watch into m while m->lock is held.
 *
 * Also checks the strict lock-atomicity invariant: if ol_db_serial(m->db) has
 * already advanced past m->serial, ol_db_watch_take MUST return 1 with a
 * serial at least as large, proving notifications are posted before db->lock
 * is released.
 */
static int
d7_mirror_sync_locked(
	struct d7_mirror *m)
{
	struct ol_db_changes ch;
	char key[64];
	const char *after;
	uint64_t db_serial_now;
	void *val;
	size_t vlen;
	size_t i;
	int idx;
	int got;
	int error;

	/* Samples the database serial while holding mirror lock, then drains watch. */
	db_serial_now = ol_db_serial(m->db);
	got = ol_db_watch_take(m->watch, &ch);
	if (db_serial_now > m->serial) {
		if (got == 0 || ch.serial < db_serial_now) {
			fprintf(stderr, "d7: watch lagged db serial (db=%llu got=%d ch=%llu)\n",
				(unsigned long long)db_serial_now,
				got,
				(unsigned long long)ch.serial);
			ol_db_changes_clear(&ch);
			return 1;
		}
	}
	if (got == 0)
		return 0;
	if (ch.serial < m->serial) {
		fprintf(stderr, "d7: watch serial went backwards %llu < %llu\n",
			(unsigned long long)ch.serial, (unsigned long long)m->serial);
		ol_db_changes_clear(&ch);
		return 1;
	}

	/* Rebuilds the whole mirror on all=1, or refreshes only the returned keys. */
	if (ch.all != 0) {
		memset(m->present, 0, sizeof(m->present));
		memset(m->ver, 0, sizeof(m->ver));
		after = NULL;
		for (;;) {
			error = ol_db_next(m->db, "w/", after, key, sizeof(key));
			if (error == ENOENT)
				break;
			if (error != 0) {
				ol_db_changes_clear(&ch);
				return 1;
			}
			idx = d7_key_index(key);
			if (idx >= 0) {
				val = NULL;
				vlen = 0U;
				error = ol_db_get(m->db, key, &val, &vlen);
				if (error == 0) {
					m->present[idx] = 1;
					m->ver[idx] = atoi((char *)val);
					free(val);
				} else if (error != ENOENT) {
					ol_db_changes_clear(&ch);
					return 1;
				}
			}
			after = key;
		}
	} else {
		for (i = 0U; i < ch.count; i++) {
			idx = d7_key_index(ch.keys[i]);
			if (idx < 0)
				continue;
			val = NULL;
			vlen = 0U;
			error = ol_db_get(m->db, ch.keys[i], &val, &vlen);
			if (error == 0) {
				m->present[idx] = 1;
				m->ver[idx] = atoi((char *)val);
				free(val);
			} else if (error == ENOENT) {
				m->present[idx] = 0;
				m->ver[idx] = 0;
			} else {
				ol_db_changes_clear(&ch);
				return 1;
			}
		}
	}
	m->serial = ch.serial;
	ol_db_changes_clear(&ch);

	/* Succeeded: mirror incorporates all commits up to m->serial. */
	return 0;
}

/* D7 committer thread: commits keys and asserts immediate visibility in mirror 0 after take. */
static void *
d7_writer_worker(
	void *arg)
{
	struct d7_writer_arg *warg;
	struct d7_ctx *ctx;
	char key[64];
	char val[32];
	unsigned slot;
	int ver;
	int idx;
	int done;
	int error;

	warg = arg;
	ctx = warg->ctx;
	ver = 1;
	for (;;) {
		(void)pthread_mutex_lock(&ctx->stop_lock);
		done = ctx->stop;
		(void)pthread_mutex_unlock(&ctx->stop_lock);
		if (done != 0)
			break;

		slot = (unsigned)ver % D7_KEYS_PER_WRITER;
		idx = (int)(warg->tid * D7_KEYS_PER_WRITER + slot);
		(void)snprintf(key, sizeof(key), "w/%u/%u", warg->tid, slot);
		if (ver % 7 == 0) {
			error = db_del_one(ctx->db, key);
		} else {
			(void)snprintf(val, sizeof(val), "%d", ver);
			error = db_put_one(ctx->db, key, val, strlen(val));
		}
		if (error != 0) {
			(void)pthread_mutex_lock(&ctx->stop_lock);
			ctx->failed = 1;
			(void)pthread_mutex_unlock(&ctx->stop_lock);
			break;
		}

		/* Acquires mirror 0's lock, takes, and asserts its own commit is immediately visible. */
		(void)pthread_mutex_lock(&ctx->mirrors[0].lock);
		error = d7_mirror_sync_locked(&ctx->mirrors[0]);
		if (error == 0) {
			if (ver % 7 == 0) {
				if (ctx->mirrors[0].present[idx] != 0)
					error = 1;
			} else {
				if (ctx->mirrors[0].present[idx] == 0 ||
				    ctx->mirrors[0].ver[idx] != ver)
					error = 1;
			}
		}
		(void)pthread_mutex_unlock(&ctx->mirrors[0].lock);
		if (error != 0) {
			fprintf(stderr, "d7: writer %u key %s ver=%d missing from mirror after take\n",
				warg->tid, key, ver);
			(void)pthread_mutex_lock(&ctx->stop_lock);
			ctx->failed = 1;
			(void)pthread_mutex_unlock(&ctx->stop_lock);
			break;
		}
		ver++;
	}
	return NULL;
}

/* D7 mirror consumer thread: waits without locks, then locks mirror and applies take. */
static void *
d7_mirror_worker(
	void *arg)
{
	struct d7_mirror_arg *marg;
	struct d7_ctx *ctx;
	struct d7_mirror *m;
	int wait_err;
	int error;

	marg = arg;
	ctx = marg->ctx;
	m = &ctx->mirrors[marg->idx];
	for (;;) {
		wait_err = ol_db_watch_wait(m->watch, 50);
		if (wait_err == ECANCELED)
			break;
		if (wait_err != 0 && wait_err != ETIMEDOUT) {
			(void)pthread_mutex_lock(&ctx->stop_lock);
			ctx->failed = 1;
			(void)pthread_mutex_unlock(&ctx->stop_lock);
			break;
		}
		(void)pthread_mutex_lock(&m->lock);
		error = d7_mirror_sync_locked(m);
		(void)pthread_mutex_unlock(&m->lock);
		if (error != 0) {
			(void)pthread_mutex_lock(&ctx->stop_lock);
			ctx->failed = 1;
			(void)pthread_mutex_unlock(&ctx->stop_lock);
			break;
		}
	}
	return NULL;
}

/* D7: 3 committer threads + 2 mirror threads for 5 seconds; final mirrors == table. */
static int
scenario_d7(
	const char *dir)
{
	char path[512];
	char key[64];
	struct d7_ctx ctx;
	struct d7_writer_arg wargs[D7_WRITERS];
	struct d7_mirror_arg margs[2];
	struct timespec nap;
	pthread_t writers[D7_WRITERS];
	pthread_t mirrors[2];
	void *val;
	size_t vlen;
	unsigned damaged;
	unsigned i;
	unsigned m;
	int error;

	/* Opens database and initializes two independent mirrors and watches. */
	(void)snprintf(path, sizeof(path), "%s/d7.db", dir);
	memset(&ctx, 0, sizeof(ctx));
	if (ol_db_open(path, OL_DB_WRITE, &ctx.db, &damaged) != 0)
		return 1;
	(void)pthread_mutex_init(&ctx.stop_lock, NULL);
	for (m = 0U; m < 2U; m++) {
		(void)pthread_mutex_init(&ctx.mirrors[m].lock, NULL);
		ctx.mirrors[m].db = ctx.db;
		if (ol_db_watch_open(ctx.db, &ctx.mirrors[m].watch) != 0)
			return 1;
		(void)pthread_mutex_lock(&ctx.mirrors[m].lock);
		(void)d7_mirror_sync_locked(&ctx.mirrors[m]);
		(void)pthread_mutex_unlock(&ctx.mirrors[m].lock);
	}

	/* Starts 2 mirror threads and 3 committer threads for 5 seconds. */
	for (m = 0U; m < 2U; m++) {
		margs[m].ctx = &ctx;
		margs[m].idx = m;
		(void)pthread_create(&mirrors[m], NULL, d7_mirror_worker, &margs[m]);
	}
	for (i = 0U; i < D7_WRITERS; i++) {
		wargs[i].ctx = &ctx;
		wargs[i].tid = i;
		(void)pthread_create(&writers[i], NULL, d7_writer_worker, &wargs[i]);
	}
	nap.tv_sec = 5;
	nap.tv_nsec = 0;
	(void)nanosleep(&nap, NULL);

	/* Stops writers first, joins them, then stops and joins mirror threads. */
	(void)pthread_mutex_lock(&ctx.stop_lock);
	ctx.stop = 1;
	(void)pthread_mutex_unlock(&ctx.stop_lock);
	for (i = 0U; i < D7_WRITERS; i++)
		(void)pthread_join(writers[i], NULL);
	for (m = 0U; m < 2U; m++)
		ol_db_watch_stop(ctx.mirrors[m].watch);
	for (m = 0U; m < 2U; m++)
		(void)pthread_join(mirrors[m], NULL);

	/* Drains any remaining changes and verifies both mirrors match the table exactly. */
	for (m = 0U; m < 2U; m++) {
		(void)pthread_mutex_lock(&ctx.mirrors[m].lock);
		if (d7_mirror_sync_locked(&ctx.mirrors[m]) != 0)
			ctx.failed = 1;
		for (i = 0U; i < D7_TOTAL_KEYS; i++) {
			(void)snprintf(key,
				       sizeof(key),
				       "w/%u/%u",
				       i / D7_KEYS_PER_WRITER,
				       i % D7_KEYS_PER_WRITER);
			val = NULL;
			vlen = 0U;
			error = ol_db_get(ctx.db, key, &val, &vlen);
			if (error == ENOENT) {
				if (ctx.mirrors[m].present[i] != 0) {
					fprintf(stderr, "d7: mirror %u stale key %s\n", m, key);
					ctx.failed = 1;
				}
			} else if (error == 0) {
				if (ctx.mirrors[m].present[i] == 0 ||
				    ctx.mirrors[m].ver[i] != atoi((char *)val)) {
					fprintf(stderr, "d7: mirror %u mismatch on %s\n", m, key);
					ctx.failed = 1;
				}
				free(val);
			} else {
				ctx.failed = 1;
			}
		}
		(void)pthread_mutex_unlock(&ctx.mirrors[m].lock);
	}

	/* Cleans up watches before closing db. */
	for (m = 0U; m < 2U; m++) {
		ol_db_watch_close(ctx.mirrors[m].watch);
		(void)pthread_mutex_destroy(&ctx.mirrors[m].lock);
	}
	(void)pthread_mutex_destroy(&ctx.stop_lock);
	ol_db_close(ctx.db);

	if (ctx.failed != 0)
		return 1;

	/* Succeeded: D7 passed. */
	return 0;
}

/* D8: Two watchers receive identical keys; reader handle returns EROFS. */
static int
scenario_d8(
	const char *dir)
{
	char path[512];
	struct ol_db *wdb;
	struct ol_db *rdb;
	struct ol_db_watch *w1;
	struct ol_db_watch *w2;
	struct ol_db_watch *ro_w;
	struct ol_db_changes c1;
	struct ol_db_changes c2;
	unsigned damaged;
	int error;

	/* Opens writer and reader handles. */
	(void)snprintf(path, sizeof(path), "%s/d8.db", dir);
	wdb = NULL;
	rdb = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &wdb, &damaged) != 0)
		return 1;
	if (ol_db_open(path, 0U, &rdb, &damaged) != 0) {
		ol_db_close(wdb);
		return 1;
	}

	/* Reader handle must reject ol_db_watch_open with EROFS. */
	ro_w = NULL;
	error = ol_db_watch_open(rdb, &ro_w);
	if (error != EROFS || ro_w != NULL) {
		fprintf(stderr, "d8: reader watch_open expected EROFS got %d\n", error);
		ol_db_close(rdb);
		ol_db_close(wdb);
		return 1;
	}

	/* Opens two watchers on writer handle and drains both initial takes. */
	w1 = NULL;
	w2 = NULL;
	if (ol_db_watch_open(wdb, &w1) != 0 || ol_db_watch_open(wdb, &w2) != 0) {
		ol_db_watch_close(w1);
		ol_db_watch_close(w2);
		ol_db_close(rdb);
		ol_db_close(wdb);
		return 1;
	}
	(void)ol_db_watch_take(w1, &c1);
	(void)ol_db_watch_take(w2, &c2);
	ol_db_changes_clear(&c1);
	ol_db_changes_clear(&c2);

	/* Commits three keys and verifies both watchers receive all three independently. */
	if (db_put_one(wdb, "m/1", "a", 1U) != 0 ||
	    db_put_one(wdb, "m/2", "b", 1U) != 0 ||
	    db_del_one(wdb, "m/1") != 0 ||
	    db_put_one(wdb, "m/3", "c", 1U) != 0) {
		ol_db_watch_close(w1);
		ol_db_watch_close(w2);
		ol_db_close(rdb);
		ol_db_close(wdb);
		return 1;
	}
	if (ol_db_watch_take(w1, &c1) != 1 || ol_db_watch_take(w2, &c2) != 1) {
		fprintf(stderr, "d8: one watcher missed commits\n");
		ol_db_changes_clear(&c1);
		ol_db_changes_clear(&c2);
		ol_db_watch_close(w1);
		ol_db_watch_close(w2);
		ol_db_close(rdb);
		ol_db_close(wdb);
		return 1;
	}
	if (c1.all != 0 || c2.all != 0 || c1.count != 3U || c2.count != 3U ||
	    c1.serial != c2.serial ||
	    changes_has_key(&c1, "m/1") == 0 || changes_has_key(&c1, "m/2") == 0 ||
	    changes_has_key(&c1, "m/3") == 0 ||
	    changes_has_key(&c2, "m/1") == 0 || changes_has_key(&c2, "m/2") == 0 ||
	    changes_has_key(&c2, "m/3") == 0) {
		fprintf(stderr, "d8: watcher sets diverged\n");
		ol_db_changes_clear(&c1);
		ol_db_changes_clear(&c2);
		ol_db_watch_close(w1);
		ol_db_watch_close(w2);
		ol_db_close(rdb);
		ol_db_close(wdb);
		return 1;
	}
	ol_db_changes_clear(&c1);
	ol_db_changes_clear(&c2);

	ol_db_watch_close(w1);
	ol_db_watch_close(w2);
	ol_db_close(rdb);
	ol_db_close(wdb);

	/* Succeeded: D8 passed. */
	return 0;
}
