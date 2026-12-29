/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/queue.c over the reusable crash/fault backend
 * (tests/browser-storage-crash.h).
 *
 * Verifies split queue limits and EAGAIN reporting, priority of cookies and
 * localStorage over HTTP cache, FLUSH barrier ordering, automatic retry and
 * close-time final retry for failed user-space writes and removes,
 * superseding of stale retries, read/list consistency while retries are
 * pending, power-loss safety across every stop point, single and burst
 * failure recovery across every call point, 100,000 randomized operations
 * under 0/10/50% failure rates, and 4-thread concurrent stress (100,000 ops).
 */

#include "storage/queue.h"
#include "storage/records.h"
#include "tests/browser-storage-crash.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Test sequence length for power-loss and failure sweeps. */
#define SWEEP_OPS		300U
#define SWEEP_COOKIES		20U
#define SWEEP_LOCAL		3U
#define SWEEP_CACHE		10U
#define SWEEP_KEYS		(SWEEP_COOKIES + SWEEP_LOCAL + SWEEP_CACHE)
#define SWEEP_FLUSHES		5U

/* Key table size and operation count for randomized durability runs. */
#define RAND_USER_KEYS		32U
#define RAND_TOTAL_OPS		100000U

/* Concurrency parameters for the multi-threaded stress test. */
#define CONC_THREADS		4U
#define CONC_OPS_PER_THREAD	25000U

/*
 * One operation in the deterministic 300-operation sweep sequence.
 */
struct sweep_op {
	int is_flush;
	int is_remove;
	unsigned space;
	unsigned key_index;
	char key[16];
	char value[16];
};

/*
 * Arguments passed to the helper thread that waits on a flush barrier.
 */
struct flush_job {
	struct wb_storage_queue *queue;
	struct wb_crash_store *store;
	int saw_all_before;
};

/*
 * Reference value held in the randomized model for one user key.
 */
struct model_entry {
	int present;
	char value[64];
	size_t length;
};

/*
 * Per-thread state for the 4-thread concurrent test.
 */
struct conc_job {
	struct wb_storage_queue *queue;
	unsigned thread_id;
	unsigned ops;
	int failures;
	int final_present[2];
	char final_value[2][32];
};

/* Global count of failed assertions across all test cases. */
static int test_failures;

static void check_cond(int cond, const char *name, const char *detail, int line);
static uint64_t now_ms(void);
static void sleep_ms(unsigned ms);
static uint64_t prng_next(uint64_t *state);
static void set_short_retry(struct wb_storage_queue *queue, uint32_t initial_ms, uint32_t max_ms);
static void build_sweep_ops(struct sweep_op *ops);
static void run_sweep_sequence(struct wb_storage_queue *queue, struct wb_crash_store *store, const struct sweep_op *ops, int *last_pre_stop_flush);
static int parse_step_value(const unsigned char *bytes, size_t length, int *step_out);
static void wait_fail_burst_or_idle(struct wb_crash_store *store, size_t trigger_index, size_t burst);
static void *flush_thread_main(void *argument);
static void *conc_thread_main(void *argument);
static int test_limits_split(void);
static int test_priority_over_cache(void);
static int test_retry_recovers(void);
static int test_retry_on_close(void);
static int test_retry_superseded(void);
static int test_retry_read_and_list(void);
static int test_flush_barrier(void);
static int test_power_loss_300(void);
static int test_fail_sweep_300(void);
static int test_random_100k(void);
static int test_concurrent_4threads(void);

/*
 * Runs the storage queue host tests.
 */
int
main(
	int argc,
	char **argv)
{
	const char *only;
	unsigned long started;
	unsigned long joined;
	int error;

	/* Optional single-test selector from the first argument. */
	only = NULL;
	if (argc > 1)
		only = argv[1];

	/* Installs the POSIX thread table for the queue. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}

	/* Executes each requested test case and prints its individual result. */
	if (only == NULL || strcmp(only, "limits_split") == 0) {
		if (test_limits_split() == 0)
			printf("PASS limits_split\n");
		else
			printf("FAIL limits_split\n");
	}
	if (only == NULL || strcmp(only, "priority_over_cache") == 0) {
		if (test_priority_over_cache() == 0)
			printf("PASS priority_over_cache\n");
		else
			printf("FAIL priority_over_cache\n");
	}
	if (only == NULL || strcmp(only, "retry_recovers") == 0) {
		if (test_retry_recovers() == 0)
			printf("PASS retry_recovers\n");
		else
			printf("FAIL retry_recovers\n");
	}
	if (only == NULL || strcmp(only, "retry_on_close") == 0) {
		if (test_retry_on_close() == 0)
			printf("PASS retry_on_close\n");
		else
			printf("FAIL retry_on_close\n");
	}
	if (only == NULL || strcmp(only, "retry_superseded") == 0) {
		if (test_retry_superseded() == 0)
			printf("PASS retry_superseded\n");
		else
			printf("FAIL retry_superseded\n");
	}
	if (only == NULL || strcmp(only, "retry_read_and_list") == 0) {
		if (test_retry_read_and_list() == 0)
			printf("PASS retry_read_and_list\n");
		else
			printf("FAIL retry_read_and_list\n");
	}
	if (only == NULL || strcmp(only, "flush_barrier") == 0) {
		if (test_flush_barrier() == 0)
			printf("PASS flush_barrier\n");
		else
			printf("FAIL flush_barrier\n");
	}
	if (only == NULL || strcmp(only, "power_loss_300") == 0) {
		if (test_power_loss_300() == 0)
			printf("PASS power_loss_300\n");
		else
			printf("FAIL power_loss_300\n");
	}
	if (only == NULL || strcmp(only, "fail_sweep_300") == 0) {
		if (test_fail_sweep_300() == 0)
			printf("PASS fail_sweep_300\n");
		else
			printf("FAIL fail_sweep_300\n");
	}
	if (only == NULL || strcmp(only, "random_100k") == 0) {
		if (test_random_100k() == 0)
			printf("PASS random_100k\n");
		else
			printf("FAIL random_100k\n");
	}
	if (only == NULL || strcmp(only, "concurrent_4threads") == 0) {
		if (test_concurrent_4threads() == 0)
			printf("PASS concurrent_4threads\n");
		else
			printf("FAIL concurrent_4threads\n");
	}

	/* Confirms every storage thread started by the queue was joined cleanly. */
	started = 0;
	joined = 0;
	browser_threads_posix_counts(&started, &joined);
	check_cond(started == joined, "threads", "every started storage thread was joined", __LINE__);

	/* Reports overall status on the last line. */
	if (test_failures != 0) {
		printf("browser-storage-queue-host-test: FAIL (%d failures)\n", test_failures);
		return 1;
	}

	/* Succeeded: every test case passed. */
	printf("browser-storage-queue-host-test: PASS\n");
	return 0;
}

/* Records a failed assertion and logs its location. */
static void
check_cond(
	int cond,
	const char *name,
	const char *detail,
	int line)
{
	/* Nothing to record when the condition holds. */
	if (cond != 0)
		return;

	/* Increments the failure counter and prints diagnostics. */
	test_failures++;
	printf("  FAIL [%s:%d]: %s\n", name, line, detail);
}

/* Reads the monotonic clock in milliseconds. */
static uint64_t
now_ms(void)
{
	struct timespec ts;

	/* Samples CLOCK_MONOTONIC. */
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * UINT64_C(1000) + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* Sleeps for ms milliseconds. */
static void
sleep_ms(
	unsigned ms)
{
	struct timespec ts;

	/* Converts milliseconds to timespec. */
	ts.tv_sec = (time_t)(ms / 1000U);
	ts.tv_nsec = (long)((ms % 1000U) * 1000000U);
	(void)nanosleep(&ts, NULL);
}

/* Advances a deterministic 64-bit xorshift generator. */
static uint64_t
prng_next(
	uint64_t *state)
{
	uint64_t value;

	/* Xorshift64* step. */
	value = *state;
	value ^= value >> 12;
	value ^= value << 25;
	value ^= value >> 27;
	*state = value;
	return value * UINT64_C(2685821657736338717);
}

/* Configures shortened retry backoff when the queue supports it. */
static void
set_short_retry(
	struct wb_storage_queue *queue,
	uint32_t initial_ms,
	uint32_t max_ms)
{
#ifdef WB_STORAGE_QUEUE_CACHE_LIMIT
	/* Sets the shortened backoff on the queue. */
	wb_storage_queue_set_retry_delay(queue, initial_ms, max_ms);
#else
	(void)queue;
	(void)initial_ms;
	(void)max_ms;
#endif
}

/*
 * Verifies split byte/item limits (48 MiB / 49,152 for cache, 64 MiB / 65,536
 * total, 128 MiB overflow for cookie/localStorage), EAGAIN return code, and
 * take_error recording for rejected user-space writes.
 */
static int
test_limits_split(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	unsigned char *chunk;
	unsigned char *got;
	size_t got_length;
	char key[16];
	unsigned i;
	int before_failures;
	int found;
	int error;

	/* Remembers initial failure count so this function returns its own pass/fail. */
	before_failures = test_failures;

	/* Allocates an 8 MiB payload buffer for filling the cache quota. */
	chunk = malloc(8UL * 1024UL * 1024UL);
	check_cond(chunk != NULL, "limits_split", "allocate 8 MiB chunk", __LINE__);
	if (chunk == NULL)
		return 1;
	memset(chunk, 'C', 8UL * 1024UL * 1024UL);

	/* Opens the queue over a gated crash store. */
	store = NULL;
	queue = NULL;
	error = wb_crash_store_create(&store);
	check_cond(error == 0, "limits_split", "create store", __LINE__);
	error = wb_storage_queue_open(wb_crash_store_calls(), store, &queue);
	check_cond(error == 0, "limits_split", "open queue", __LINE__);

	/* Holds the storage thread in one 0-byte cache write so queued writes pile up. */
	wb_crash_store_set_gate(store, 1);
	error = wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "00", NULL, 0);
	check_cond(error == 0, "limits_split", "gate holder write", __LINE__);
	wb_crash_store_wait_entered(store, 1);

	/* Fills HTTP cache until it refuses; expects exactly 48 MiB (6 x 8 MiB) then EAGAIN. */
	error = 0;
	for (i = 0; i < 10U; i++) {
		snprintf(key, sizeof(key), "c%02x", i);
		error = wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, key, chunk, 8UL * 1024UL * 1024UL);
		if (error != 0)
			break;
	}
	check_cond(i == 6U && error == EAGAIN, "limits_split", "cache fills at 48 MiB and returns EAGAIN", __LINE__);
	check_cond(wb_storage_queue_take_error(queue) == 0, "limits_split", "cache EAGAIN does not set take_error", __LINE__);

	/* While cache is full, both cookie and 3 MiB localStorage writes succeed. */
	error = wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "aa", "cookie-val", 10);
	check_cond(error == 0, "limits_split", "cookie write accepted while cache full", __LINE__);
	memset(chunk, 'L', 3UL * 1024UL * 1024UL);
	error = wb_storage_queue_write(queue, BROWSER_STORAGE_LOCAL, "bb", chunk, 3UL * 1024UL * 1024UL);
	check_cond(error == 0, "limits_split", "3 MiB localStorage write accepted while cache full", __LINE__);

	/* Additional localStorage writes push total past 64 MiB up to 128 MiB. */
	for (i = 0; i < 9U; i++) {
		snprintf(key, sizeof(key), "b%02x", i);
		error = wb_storage_queue_write(queue, BROWSER_STORAGE_LOCAL, key, chunk, 8UL * 1024UL * 1024UL);
		check_cond(error == 0, "limits_split", "user write accepted past 64 MiB up to 128 MiB", __LINE__);
	}

	/* Exceeding 128 MiB for user space returns EAGAIN and records it in take_error. */
	error = wb_storage_queue_write(queue, BROWSER_STORAGE_LOCAL, "b99", chunk, 6UL * 1024UL * 1024UL);
	check_cond(error == EAGAIN, "limits_split", "user write past 128 MiB returns EAGAIN", __LINE__);
	check_cond(wb_storage_queue_take_error(queue) == EAGAIN, "limits_split", "user EAGAIN recorded in take_error", __LINE__);
	check_cond(wb_storage_queue_take_error(queue) == 0, "limits_split", "take_error cleared after read", __LINE__);

	/* Releases the gate, flushes, and verifies cookie and 3 MiB localStorage reached the backend. */
	wb_crash_store_set_gate(store, 0);
	wb_storage_queue_flush(queue);

	got = NULL;
	got_length = 0;
	found = 0;
	error = wb_crash_store_get(store, BROWSER_STORAGE_COOKIES, "aa", &got, &got_length, &found);
	check_cond(error == 0 && found == 1 && got_length == 10 && memcmp(got, "cookie-val", 10) == 0,
	    "limits_split", "cookie reached backend intact", __LINE__);
	free(got);

	got = NULL;
	got_length = 0;
	found = 0;
	error = wb_crash_store_get(store, BROWSER_STORAGE_LOCAL, "bb", &got, &got_length, &found);
	check_cond(error == 0 && found == 1 && got_length == 3UL * 1024UL * 1024UL && got[0] == 'L' &&
	    got[got_length - 1U] == 'L',
	    "limits_split", "3 MiB localStorage reached backend intact", __LINE__);
	free(got);

	/* Tests the cache item limit (49,152) while keeping room for cookies. */
	wb_crash_store_set_gate(store, 1);
	error = wb_storage_queue_remove(queue, BROWSER_STORAGE_CACHE, "00");
	check_cond(error == 0, "limits_split", "cache item gate holder", __LINE__);
	wb_crash_store_wait_entered(store, wb_crash_store_attempts(store) + 1U);
	for (i = 0; i < 49151U; i++) {
		snprintf(key, sizeof(key), "%x", i);
		error = wb_storage_queue_remove(queue, BROWSER_STORAGE_CACHE, key);
		if (error != 0)
			break;
	}
	check_cond(i == 49151U && error == 0, "limits_split", "49152 cache items accepted", __LINE__);
	error = wb_storage_queue_remove(queue, BROWSER_STORAGE_CACHE, "fffff");
	check_cond(error == EAGAIN, "limits_split", "49153rd cache item returns EAGAIN", __LINE__);
	error = wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "cc", "ok", 2);
	check_cond(error == 0, "limits_split", "cookie still accepted when cache hits item limit", __LINE__);

	/* Drains and destroys queue and store. */
	wb_crash_store_set_gate(store, 0);
	wb_storage_queue_close(queue);
	got = NULL;
	found = 0;
	(void)wb_crash_store_get(store, BROWSER_STORAGE_COOKIES, "cc", &got, &got_length, &found);
	check_cond(found == 1 && got_length == 2 && memcmp(got, "ok", 2) == 0,
	    "limits_split", "cookie after cache item limit persisted", __LINE__);
	free(got);
	wb_crash_store_destroy(store);
	free(chunk);

	return test_failures == before_failures ? 0 : 1;
}

/*
 * Verifies that cookie and localStorage writes execute immediately after the
 * single in-flight cache write, ahead of all queued cache writes, preserving
 * FIFO order within each group.
 */
static int
test_priority_over_cache(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	char expected[16];
	char kind;
	unsigned space;
	size_t log_count;
	unsigned i;
	int before_failures;

	/* Opens a logged, gated store. */
	before_failures = test_failures;
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "priority", "create store", __LINE__);
	wb_crash_store_enable_log(store, 1);
	wb_crash_store_set_gate(store, 1);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "priority", "open queue", __LINE__);

	/* Puts one cache write in flight at the gate. */
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "c0", "x", 1) == 0, "priority", "queue c0", __LINE__);
	wb_crash_store_wait_entered(store, 1);

	/* Queues six cache writes, then cookie/localStorage writes, then one more cache write. */
	for (i = 1U; i <= 6U; i++) {
		snprintf(expected, sizeof(expected), "c%u", i);
		check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, expected, "x", 1) == 0, "priority", "queue cache", __LINE__);
	}
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a1", "1", 1) == 0, "priority", "queue a1", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_LOCAL, "a2", "2", 1) == 0, "priority", "queue a2", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a3", "3", 1) == 0, "priority", "queue a3", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "c7", "x", 1) == 0, "priority", "queue c7", __LINE__);

	/* Releases the gate and closes the queue. */
	wb_crash_store_set_gate(store, 0);
	wb_storage_queue_close(queue);

	/* Checks the exact execution sequence: c0, then a1/a2/a3, then c1..c7, then Q. */
	log_count = wb_crash_store_log_count(store);
	check_cond(log_count == 12U, "priority", "log has 11 writes plus close", __LINE__);
	if (log_count >= 11U) {
		check_cond(wb_crash_store_log_entry(store, 0, &kind, &space, key, sizeof(key)) &&
		    kind == 'W' && space == BROWSER_STORAGE_CACHE && strcmp(key, "c0") == 0,
		    "priority", "entry 0 is in-flight c0", __LINE__);
		check_cond(wb_crash_store_log_entry(store, 1, &kind, &space, key, sizeof(key)) &&
		    kind == 'W' && space == BROWSER_STORAGE_COOKIES && strcmp(key, "a1") == 0,
		    "priority", "entry 1 is cookie a1 right after c0", __LINE__);
		check_cond(wb_crash_store_log_entry(store, 2, &kind, &space, key, sizeof(key)) &&
		    kind == 'W' && space == BROWSER_STORAGE_LOCAL && strcmp(key, "a2") == 0,
		    "priority", "entry 2 is local a2 in FIFO order", __LINE__);
		check_cond(wb_crash_store_log_entry(store, 3, &kind, &space, key, sizeof(key)) &&
		    kind == 'W' && space == BROWSER_STORAGE_COOKIES && strcmp(key, "a3") == 0,
		    "priority", "entry 3 is cookie a3 in FIFO order", __LINE__);
		for (i = 1U; i <= 7U; i++) {
			snprintf(expected, sizeof(expected), "c%u", i);
			check_cond(wb_crash_store_log_entry(store, 3U + i, &kind, &space, key, sizeof(key)) &&
			    kind == 'W' && space == BROWSER_STORAGE_CACHE && strcmp(key, expected) == 0,
			    "priority", "cache writes follow in FIFO order", __LINE__);
		}
	}

	wb_crash_store_destroy(store);
	return test_failures == before_failures ? 0 : 1;
}

/*
 * Verifies that a cookie write failing once is retried automatically without
 * a second write, and that EINVAL and EFBIG are not retried.
 */
static int
test_retry_recovers(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	unsigned char *got;
	size_t got_length;
	size_t before_attempts;
	int before_failures;
	int found;

	/* Opens a queue with shortened retry backoff. */
	before_failures = test_failures;
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "retry_recovers", "create store", __LINE__);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "retry_recovers", "open queue", __LINE__);
	set_short_retry(queue, 10, 80);

	/* First attempt fails once with EIO, then backend works. */
	wb_crash_store_fail_at(store, 0, 1, EIO);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "c1", "keep-me", 7) == 0,
	    "retry_recovers", "queue cookie write", __LINE__);
	wb_storage_queue_flush(queue);
	check_cond(wb_storage_queue_take_error(queue) == EIO, "retry_recovers", "take_error reports initial EIO", __LINE__);

	/* Waits for the automatic retry to succeed without closing or rewriting. */
	wb_crash_store_wait_completed(store, 1, 1500);
	got = NULL;
	got_length = 0;
	found = 0;
	(void)wb_crash_store_get(store, BROWSER_STORAGE_COOKIES, "c1", &got, &got_length, &found);
	check_cond(found == 1 && got_length == 7 && memcmp(got, "keep-me", 7) == 0,
	    "retry_recovers", "cookie persisted automatically on retry", __LINE__);
	free(got);

	/* EINVAL and EFBIG from the backend are permanent and must not be retried. */
	before_attempts = wb_crash_store_attempts(store);
	wb_crash_store_fail_at(store, before_attempts, 1, EINVAL);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "e1", "bad", 3) == 0,
	    "retry_recovers", "queue EINVAL write", __LINE__);
	wb_storage_queue_flush(queue);
	check_cond(wb_storage_queue_take_error(queue) == EINVAL, "retry_recovers", "take_error reports EINVAL", __LINE__);
	sleep_ms(40);
	check_cond(wb_crash_store_attempts(store) == before_attempts + 1U,
	    "retry_recovers", "EINVAL was not retried", __LINE__);

	before_attempts = wb_crash_store_attempts(store);
	wb_crash_store_fail_at(store, before_attempts, 1, EFBIG);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_LOCAL, "e2", "big", 3) == 0,
	    "retry_recovers", "queue EFBIG write", __LINE__);
	wb_storage_queue_flush(queue);
	check_cond(wb_storage_queue_take_error(queue) == EFBIG, "retry_recovers", "take_error reports EFBIG", __LINE__);
	sleep_ms(40);
	check_cond(wb_crash_store_attempts(store) == before_attempts + 1U,
	    "retry_recovers", "EFBIG was not retried", __LINE__);

	wb_storage_queue_close(queue);
	wb_crash_store_destroy(store);
	return test_failures == before_failures ? 0 : 1;
}

/*
 * Verifies that pending failed writes are tried once immediately on close
 * (without sleeping for the 5-second backoff), persisting when the backend
 * recovers and returning promptly even when it stays failing.
 */
static int
test_retry_on_close(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	unsigned char *got;
	size_t got_length;
	uint64_t start;
	uint64_t elapsed;
	int before_failures;
	int found;

	/* Part 1: fails before close, recovers before close -> persisted on close without 5s wait. */
	before_failures = test_failures;
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "retry_on_close", "create store 1", __LINE__);
	wb_crash_store_fail_always(store, ENOSPC);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "retry_on_close", "open queue 1", __LINE__);

	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "c1", "v1", 2) == 0, "retry_on_close", "write c1", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_LOCAL, "a1", "v2", 2) == 0, "retry_on_close", "write a1", __LINE__);
	wb_storage_queue_flush(queue);
	check_cond(wb_crash_store_record_count(store, 0) == 0, "retry_on_close", "store empty while failing", __LINE__);

	/* Recovers the backend and closes with the default 5-second retry timer active. */
	wb_crash_store_fail_always(store, 0);
	start = now_ms();
	wb_storage_queue_close(queue);
	elapsed = now_ms() - start;
	check_cond(elapsed < 1000U, "retry_on_close", "close did not wait for 5s timer", __LINE__);

	got = NULL;
	got_length = 0;
	found = 0;
	(void)wb_crash_store_get(store, BROWSER_STORAGE_COOKIES, "c1", &got, &got_length, &found);
	check_cond(found == 1 && got_length == 2 && memcmp(got, "v1", 2) == 0, "retry_on_close", "c1 saved on close", __LINE__);
	free(got);

	got = NULL;
	got_length = 0;
	found = 0;
	(void)wb_crash_store_get(store, BROWSER_STORAGE_LOCAL, "a1", &got, &got_length, &found);
	check_cond(found == 1 && got_length == 2 && memcmp(got, "v2", 2) == 0, "retry_on_close", "a1 saved on close", __LINE__);
	free(got);
	wb_crash_store_destroy(store);

	/* Part 2: stays failing through close -> tries once more and exits promptly. */
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "retry_on_close", "create store 2", __LINE__);
	wb_crash_store_fail_always(store, EIO);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "retry_on_close", "open queue 2", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "c2", "v3", 2) == 0, "retry_on_close", "write c2", __LINE__);
	wb_storage_queue_flush(queue);
	start = now_ms();
	wb_storage_queue_close(queue);
	elapsed = now_ms() - start;
	check_cond(elapsed < 1000U, "retry_on_close", "close returns promptly when backend stays failing", __LINE__);
	check_cond(wb_crash_store_attempts(store) == 2U, "retry_on_close", "initial attempt plus one close attempt", __LINE__);
	wb_crash_store_destroy(store);

	return test_failures == before_failures ? 0 : 1;
}

/*
 * Verifies that a newer write, remove, or clear drops any older failed item
 * for the same key (or space), both when queued and while a failing write is
 * in flight, so an older value never overwrites a newer one.
 */
static int
test_retry_superseded(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	unsigned char *got;
	size_t got_length;
	int before_failures;
	int found;

	/* Opens a queue with shortened retry backoff so stale retries would fire if not dropped. */
	before_failures = test_failures;
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "retry_superseded", "create store 1", __LINE__);
	wb_crash_store_fail_always(store, EIO);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "retry_superseded", "open queue 1", __LINE__);
	set_short_retry(queue, 15, 60);

	/* Fails initial writes for k1 (overwritten), k2 (removed), k3/k4 (cleared). */
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a1", "old1", 4) == 0, "retry_superseded", "write old a1", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a2", "old2", 4) == 0, "retry_superseded", "write old a2", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_LOCAL, "a3", "old3", 4) == 0, "retry_superseded", "write old a3", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_LOCAL, "a4", "old4", 4) == 0, "retry_superseded", "write old a4", __LINE__);
	wb_storage_queue_flush(queue);

	/* Restores backend, then queues newer write, remove, and clear. */
	wb_crash_store_fail_always(store, 0);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a1", "new1", 4) == 0, "retry_superseded", "write new a1", __LINE__);
	check_cond(wb_storage_queue_remove(queue, BROWSER_STORAGE_COOKIES, "a2") == 0, "retry_superseded", "remove a2", __LINE__);
	check_cond(wb_storage_queue_clear(queue, BROWSER_STORAGE_LOCAL) == 0, "retry_superseded", "clear local", __LINE__);
	wb_storage_queue_flush(queue);

	/* Waits past the retry timer to prove no stale retry overwrites the newer state. */
	sleep_ms(60);
	wb_storage_queue_close(queue);

	got = NULL;
	got_length = 0;
	found = 0;
	(void)wb_crash_store_get(store, BROWSER_STORAGE_COOKIES, "a1", &got, &got_length, &found);
	check_cond(found == 1 && got_length == 4 && memcmp(got, "new1", 4) == 0, "retry_superseded", "a1 keeps new1", __LINE__);
	free(got);

	found = 1;
	(void)wb_crash_store_get(store, BROWSER_STORAGE_COOKIES, "a2", NULL, NULL, &found);
	check_cond(found == 0, "retry_superseded", "a2 stays removed", __LINE__);
	check_cond(wb_crash_store_record_count(store, BROWSER_STORAGE_LOCAL) == 0, "retry_superseded", "local space stays cleared", __LINE__);
	wb_crash_store_destroy(store);

	/* Case 2: newer write arrives while an older failing write is in flight in the backend. */
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "retry_superseded", "create store 2", __LINE__);
	wb_crash_store_set_gate(store, 1);
	wb_crash_store_fail_at(store, 0, 1, EIO);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "retry_superseded", "open queue 2", __LINE__);
	set_short_retry(queue, 10, 40);

	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a5", "old5", 4) == 0, "retry_superseded", "queue in-flight old5", __LINE__);
	wb_crash_store_wait_entered(store, 1);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a5", "new5", 4) == 0, "retry_superseded", "queue superseding new5", __LINE__);
	wb_crash_store_set_gate(store, 0);
	wb_storage_queue_flush(queue);
	sleep_ms(40);
	wb_storage_queue_close(queue);

	got = NULL;
	got_length = 0;
	found = 0;
	(void)wb_crash_store_get(store, BROWSER_STORAGE_COOKIES, "a5", &got, &got_length, &found);
	check_cond(found == 1 && got_length == 4 && memcmp(got, "new5", 4) == 0, "retry_superseded", "in-flight old5 discarded for new5", __LINE__);
	free(got);
	wb_crash_store_destroy(store);

	return test_failures == before_failures ? 0 : 1;
}

/*
 * Verifies that read and list reflect pending failed writes and removes in the
 * retry list while the backend still holds stale data.
 */
static int
test_retry_read_and_list(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct wb_buffer out;
	struct wb_buffer keys;
	const char *cursor;
	size_t count;
	size_t i;
	int seen_a0;
	int seen_a1;
	int seen_a2;
	int found;
	int before_failures;
	int error;

	/* Seeds initial records on disk before injecting failure. */
	before_failures = test_failures;
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "retry_read_list", "create store", __LINE__);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "retry_read_list", "open queue", __LINE__);

	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a0", "disk0", 5) == 0, "retry_read_list", "seed a0", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a1", "disk1", 5) == 0, "retry_read_list", "seed a1", __LINE__);
	wb_storage_queue_flush(queue);

	/* Forces mutations to fail so overwrite, new write, and remove all land on the retry list. */
	wb_crash_store_fail_always(store, EIO);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a0", "mem0", 4) == 0, "retry_read_list", "overwrite a0", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a2", "mem2", 4) == 0, "retry_read_list", "new write a2", __LINE__);
	check_cond(wb_storage_queue_remove(queue, BROWSER_STORAGE_COOKIES, "a1") == 0, "retry_read_list", "remove a1", __LINE__);
	wb_storage_queue_flush(queue);

	/* Reads while still failing must answer from the retry list. */
	wb_buffer_init(&out);
	found = 0;
	error = wb_storage_queue_read(queue, BROWSER_STORAGE_COOKIES, "a0", &out, &found);
	check_cond(error == 0 && found == 1 && out.length == 4 && memcmp(out.data, "mem0", 4) == 0,
	    "retry_read_list", "read a0 sees pending retry value", __LINE__);

	wb_buffer_clear(&out);
	found = 0;
	error = wb_storage_queue_read(queue, BROWSER_STORAGE_COOKIES, "a2", &out, &found);
	check_cond(error == 0 && found == 1 && out.length == 4 && memcmp(out.data, "mem2", 4) == 0,
	    "retry_read_list", "read a2 sees pending retry value", __LINE__);

	wb_buffer_clear(&out);
	found = 1;
	error = wb_storage_queue_read(queue, BROWSER_STORAGE_COOKIES, "a1", &out, &found);
	check_cond(error == 0 && found == 0 && out.length == 0,
	    "retry_read_list", "read a1 sees pending retry remove as absent", __LINE__);
	wb_buffer_release(&out);

	/* List while still failing must include a0 (once) and a2, and exclude a1. */
	wb_buffer_init(&keys);
	count = 0;
	error = wb_storage_queue_list(queue, BROWSER_STORAGE_COOKIES, &keys, &count);
	check_cond(error == 0 && count == 2U, "retry_read_list", "list count is 2", __LINE__);
	seen_a0 = 0;
	seen_a1 = 0;
	seen_a2 = 0;
	cursor = (const char *)keys.data;
	for (i = 0; i < count && error == 0; i++) {
		if (strcmp(cursor, "a0") == 0)
			seen_a0++;
		else if (strcmp(cursor, "a1") == 0)
			seen_a1++;
		else if (strcmp(cursor, "a2") == 0)
			seen_a2++;
		cursor += strlen(cursor) + 1U;
	}
	check_cond(seen_a0 == 1 && seen_a1 == 0 && seen_a2 == 1,
	    "retry_read_list", "list adds a2, deduplicates a0, omits removed a1", __LINE__);
	wb_buffer_release(&keys);

	/* Restores backend and closes: final backend contents match the retry state. */
	wb_crash_store_fail_always(store, 0);
	wb_storage_queue_close(queue);
	check_cond(wb_crash_store_record_count(store, BROWSER_STORAGE_COOKIES) == 2U,
	    "retry_read_list", "2 cookies persisted on close", __LINE__);
	wb_crash_store_destroy(store);

	return test_failures == before_failures ? 0 : 1;
}

/* Helper thread that waits on a flush and inspects whether pre-flush records are present. */
static void *
flush_thread_main(
	void *argument)
{
	struct flush_job *job;
	int f0;
	int f1;
	int f2;
	int fu;

	/* Waits until everything queued before this flush finishes. */
	job = argument;
	wb_storage_queue_flush(job->queue);

	/* Verifies all four pre-flush writes are already persisted in the store. */
	f0 = 0;
	f1 = 0;
	f2 = 0;
	fu = 0;
	(void)wb_crash_store_get(job->store, BROWSER_STORAGE_CACHE, "c0", NULL, NULL, &f0);
	(void)wb_crash_store_get(job->store, BROWSER_STORAGE_CACHE, "c1", NULL, NULL, &f1);
	(void)wb_crash_store_get(job->store, BROWSER_STORAGE_CACHE, "c2", NULL, NULL, &f2);
	(void)wb_crash_store_get(job->store, BROWSER_STORAGE_COOKIES, "a1", NULL, NULL, &fu);
	job->saw_all_before = (f0 && f1 && f2 && fu) ? 1 : 0;

	return NULL;
}

/*
 * Verifies that FLUSH neither overtakes earlier cache writes nor is overtaken
 * by later cookie writes.
 */
static int
test_flush_barrier(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct flush_job job;
	pthread_t thread;
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	char kind;
	unsigned space;
	size_t idx;
	size_t pos_c1;
	size_t pos_c2;
	size_t pos_a1;
	size_t pos_a2;
	size_t log_count;
	int before_failures;
	int created;

	/* Opens a logged, gated store. */
	before_failures = test_failures;
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "flush_barrier", "create store", __LINE__);
	wb_crash_store_enable_log(store, 1);
	wb_crash_store_set_gate(store, 1);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "flush_barrier", "open queue", __LINE__);

	/* Queues pre-flush work: c0 in flight, c1/c2 cache, a1 cookie. */
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "c0", "0", 1) == 0, "flush_barrier", "write c0", __LINE__);
	wb_crash_store_wait_entered(store, 1);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "c1", "1", 1) == 0, "flush_barrier", "write c1", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "c2", "2", 1) == 0, "flush_barrier", "write c2", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a1", "1", 1) == 0, "flush_barrier", "write a1", __LINE__);

	/* Starts a thread to enqueue FLUSH, gives it time to link into the queue, then queues post-flush work. */
	memset(&job, 0, sizeof(job));
	job.queue = queue;
	job.store = store;
	created = pthread_create(&thread, NULL, flush_thread_main, &job);
	check_cond(created == 0, "flush_barrier", "start flush thread", __LINE__);
	sleep_ms(60);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a2", "2", 1) == 0, "flush_barrier", "write post-flush a2", __LINE__);
	check_cond(wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "c3", "3", 1) == 0, "flush_barrier", "write post-flush c3", __LINE__);

	/* Releases gate, joins flush thread, and closes queue. */
	wb_crash_store_set_gate(store, 0);
	if (created == 0)
		pthread_join(thread, NULL);
	wb_storage_queue_close(queue);

	check_cond(job.saw_all_before == 1, "flush_barrier", "all pre-flush writes finished before flush returned", __LINE__);

	/* Verifies a1 ran ahead of c1/c2, while post-flush a2 stayed strictly after c1 and c2. */
	pos_c1 = 999U;
	pos_c2 = 999U;
	pos_a1 = 999U;
	pos_a2 = 999U;
	log_count = wb_crash_store_log_count(store);
	for (idx = 0; idx < log_count; idx++) {
		if (!wb_crash_store_log_entry(store, idx, &kind, &space, key, sizeof(key)))
			continue;
		if (kind == 'W' && strcmp(key, "c1") == 0)
			pos_c1 = idx;
		else if (kind == 'W' && strcmp(key, "c2") == 0)
			pos_c2 = idx;
		else if (kind == 'W' && strcmp(key, "a1") == 0)
			pos_a1 = idx;
		else if (kind == 'W' && strcmp(key, "a2") == 0)
			pos_a2 = idx;
	}
	check_cond(pos_a1 < pos_c1 && pos_c1 < pos_c2 && pos_c2 < pos_a2,
	    "flush_barrier", "order is a1 < c1 < c2 < a2 (a2 did not overtake FLUSH)", __LINE__);

	wb_crash_store_destroy(store);
	return test_failures == before_failures ? 0 : 1;
}

/* Builds the deterministic 300-op mixed cookie/localStorage/cache sequence with 5 flushes. */
static void
build_sweep_ops(
	struct sweep_op *ops)
{
	uint64_t rng;
	unsigned i;
	unsigned pick;
	unsigned key_idx;

	/* Uses a fixed seed so every power-loss and failure run replays the exact same sequence. */
	rng = UINT64_C(0x123456789abcdef1);
	for (i = 0; i < SWEEP_OPS; i++) {
		memset(&ops[i], 0, sizeof(ops[i]));
		if (i > 0 && (i % 60U) == 59U) {
			ops[i].is_flush = 1;
			continue;
		}
		pick = (unsigned)(prng_next(&rng) % 100U);
		if (pick < 50U) {
			ops[i].space = BROWSER_STORAGE_COOKIES;
			key_idx = (unsigned)(prng_next(&rng) % SWEEP_COOKIES);
			ops[i].key_index = key_idx;
			snprintf(ops[i].key, sizeof(ops[i].key), "c%02x", key_idx);
		} else if (pick < 75U) {
			ops[i].space = BROWSER_STORAGE_LOCAL;
			key_idx = (unsigned)(prng_next(&rng) % SWEEP_LOCAL);
			ops[i].key_index = SWEEP_COOKIES + key_idx;
			snprintf(ops[i].key, sizeof(ops[i].key), "a%02x", key_idx);
		} else {
			ops[i].space = BROWSER_STORAGE_CACHE;
			key_idx = (unsigned)(prng_next(&rng) % SWEEP_CACHE);
			ops[i].key_index = SWEEP_COOKIES + SWEEP_LOCAL + key_idx;
			snprintf(ops[i].key, sizeof(ops[i].key), "d%02x", key_idx);
		}
		if ((prng_next(&rng) % 5U) == 0U) {
			ops[i].is_remove = 1;
		} else {
			snprintf(ops[i].value, sizeof(ops[i].value), "v%04u", i);
		}
	}
}

/* Replays the 300-op sequence against queue and tracks the last flush before power loss. */
static void
run_sweep_sequence(
	struct wb_storage_queue *queue,
	struct wb_crash_store *store,
	const struct sweep_op *ops,
	int *last_pre_stop_flush)
{
	unsigned i;
	int flush_idx;
	int error;

	/* Replays each operation in order. */
	flush_idx = 0;
	if (last_pre_stop_flush != NULL)
		*last_pre_stop_flush = -1;
	for (i = 0; i < SWEEP_OPS; i++) {
		if (ops[i].is_flush != 0) {
			wb_storage_queue_flush(queue);
			if (last_pre_stop_flush != NULL && wb_crash_store_stopped(store) == 0)
				*last_pre_stop_flush = flush_idx;
			flush_idx++;
		} else if (ops[i].is_remove != 0) {
			error = wb_storage_queue_remove(queue, ops[i].space, ops[i].key);
			check_cond(error == 0, "sweep", "queue remove", __LINE__);
		} else {
			error = wb_storage_queue_write(queue, ops[i].space, ops[i].key, ops[i].value, strlen(ops[i].value));
			check_cond(error == 0, "sweep", "queue write", __LINE__);
		}
	}
}

/* Parses a "vNNNN" step tag into *step_out; returns 1 on valid tag, 0 otherwise. */
static int
parse_step_value(
	const unsigned char *bytes,
	size_t length,
	int *step_out)
{
	int value;
	unsigned i;

	/* Every written tag has exact length 5: 'v' followed by four ASCII digits. */
	if (length != 5U || bytes[0] != 'v')
		return 0;
	value = 0;
	for (i = 1U; i < 5U; i++) {
		if (bytes[i] < '0' || bytes[i] > '9')
			return 0;
		value = value * 10 + (int)(bytes[i] - '0');
	}
	*step_out = value;
	return 1;
}

/*
 * Stops the 300-op mixed workload at every mutation index N = 0..total and
 * verifies that every record holds either a value written to that key or is
 * absent, and never reverts before the last FLUSH that completed before stop.
 */
static int
test_power_loss_300(void)
{
	struct sweep_op ops[SWEEP_OPS];
	int flush_state[SWEEP_FLUSHES][SWEEP_KEYS];
	unsigned flush_op_index[SWEEP_FLUSHES];
	int cur_state[SWEEP_KEYS];
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	unsigned char *got;
	size_t got_length;
	size_t total_mutations;
	size_t stop_n;
	unsigned k;
	unsigned i;
	unsigned space;
	char key[16];
	int flush_idx;
	int last_flush;
	int step;
	int found;
	int had_remove_after;
	int before_failures;

	/* Builds the 300-op sequence and computes the exact expected state at each FLUSH. */
	before_failures = test_failures;
	build_sweep_ops(ops);
	for (k = 0; k < SWEEP_KEYS; k++)
		cur_state[k] = -1;
	flush_idx = 0;
	for (i = 0; i < SWEEP_OPS; i++) {
		if (ops[i].is_flush != 0) {
			if (flush_idx < (int)SWEEP_FLUSHES) {
				for (k = 0; k < SWEEP_KEYS; k++)
					flush_state[flush_idx][k] = cur_state[k];
				flush_op_index[flush_idx] = i;
				flush_idx++;
			}
		} else if (ops[i].is_remove != 0) {
			cur_state[ops[i].key_index] = -1;
		} else {
			cur_state[ops[i].key_index] = (int)i;
		}
	}

	/* Baseline run measures how many backend mutations occur in the unstopped sequence. */
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "power_loss", "create baseline store", __LINE__);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "power_loss", "open baseline queue", __LINE__);
	run_sweep_sequence(queue, store, ops, NULL);
	wb_storage_queue_close(queue);
	total_mutations = wb_crash_store_attempts(store);
	wb_crash_store_destroy(store);
	check_cond(total_mutations > 50U, "power_loss", "baseline ran mutations", __LINE__);

	/* Sweeps every stop index N = 0..total_mutations. */
	for (stop_n = 0; stop_n <= total_mutations; stop_n++) {
		store = NULL;
		queue = NULL;
		check_cond(wb_crash_store_create(&store) == 0, "power_loss", "create store", __LINE__);
		wb_crash_store_stop_at(store, stop_n);
		check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "power_loss", "open queue", __LINE__);
		last_flush = -1;
		run_sweep_sequence(queue, store, ops, &last_flush);
		wb_storage_queue_close(queue);

		/* Verifies every key across all three spaces. */
		for (k = 0; k < SWEEP_KEYS; k++) {
			if (k < SWEEP_COOKIES) {
				space = BROWSER_STORAGE_COOKIES;
				snprintf(key, sizeof(key), "c%02x", k);
			} else if (k < SWEEP_COOKIES + SWEEP_LOCAL) {
				space = BROWSER_STORAGE_LOCAL;
				snprintf(key, sizeof(key), "a%02x", k - SWEEP_COOKIES);
			} else {
				space = BROWSER_STORAGE_CACHE;
				snprintf(key, sizeof(key), "d%02x", k - SWEEP_COOKIES - SWEEP_LOCAL);
			}

			got = NULL;
			got_length = 0;
			found = 0;
			(void)wb_crash_store_get(store, space, key, &got, &got_length, &found);
			if (found != 0) {
				step = -1;
				check_cond(parse_step_value(got, got_length, &step) &&
				    step >= 0 && step < (int)SWEEP_OPS &&
				    ops[step].is_flush == 0 && ops[step].is_remove == 0 &&
				    ops[step].key_index == k,
				    "power_loss", "stored value is one written to this key", __LINE__);
				if (last_flush >= 0 && flush_state[last_flush][k] >= 0) {
					check_cond(step >= flush_state[last_flush][k],
					    "power_loss", "value did not revert before last completed FLUSH", __LINE__);
				}
			} else if (last_flush >= 0 && flush_state[last_flush][k] >= 0) {
				/* Absent after a flush that held a value is valid only if a later op removed this key. */
				had_remove_after = 0;
				for (i = flush_op_index[last_flush] + 1U; i < SWEEP_OPS; i++) {
					if (ops[i].is_flush == 0 && ops[i].is_remove != 0 && ops[i].key_index == k) {
						had_remove_after = 1;
						break;
					}
				}
				check_cond(had_remove_after != 0,
				    "power_loss", "key present at last completed FLUSH was not lost", __LINE__);
			}
			free(got);
		}
		wb_crash_store_destroy(store);
		if (test_failures != before_failures)
			break;
	}

	return test_failures == before_failures ? 0 : 1;
}

/* Waits until an active fail_at burst finishes or the backend stops retrying (idle for 25 ms). */
static void
wait_fail_burst_or_idle(
	struct wb_crash_store *store,
	size_t trigger_index,
	size_t burst)
{
	size_t last_attempts;
	size_t cur_attempts;
	unsigned idle_ms;

	/* If the sequence ended before reaching trigger_index, nothing failed. */
	if (wb_crash_store_attempts(store) <= trigger_index)
		return;

	/* Polls in short slices until the burst finishes or no retries arrive (trailing cache failure). */
	last_attempts = wb_crash_store_attempts(store);
	idle_ms = 0;
	while (wb_crash_store_wait_fail_done(store, 5) == 0) {
		cur_attempts = wb_crash_store_attempts(store);
		if (cur_attempts == last_attempts) {
			idle_ms += 5U;
			if (idle_ms >= 25U)
				break;
		} else {
			last_attempts = cur_attempts;
			idle_ms = 0;
		}
	}
	(void)burst;
}

/*
 * Replays the 300-op sequence failing 1 time and 10 times at every call index
 * N = 0..total_mutations, verifying final cookie and localStorage contents
 * equal the fault-free baseline.
 */
static int
test_fail_sweep_300(void)
{
	static const size_t bursts[2] = { 1U, 10U };
	struct sweep_op ops[SWEEP_OPS];
	struct wb_crash_store *baseline;
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	size_t total_mutations;
	size_t fail_n;
	size_t b;
	int eq_cookies;
	int eq_local;
	int before_failures;

	/* Builds the baseline store with zero injected failures. */
	before_failures = test_failures;
	build_sweep_ops(ops);
	baseline = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&baseline) == 0, "fail_sweep", "create baseline", __LINE__);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), baseline, &queue) == 0, "fail_sweep", "open baseline", __LINE__);
	run_sweep_sequence(queue, baseline, ops, NULL);
	wb_storage_queue_close(queue);
	total_mutations = wb_crash_store_attempts(baseline);

	/* Sweeps 1-failure and 10-failure bursts across every call point N. */
	for (b = 0; b < 2U; b++) {
		for (fail_n = 0; fail_n <= total_mutations; fail_n++) {
			store = NULL;
			queue = NULL;
			check_cond(wb_crash_store_create(&store) == 0, "fail_sweep", "create store", __LINE__);
			wb_crash_store_fail_at(store, fail_n, bursts[b], EIO);
			check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "fail_sweep", "open queue", __LINE__);
			set_short_retry(queue, 1, 1);

			run_sweep_sequence(queue, store, ops, NULL);
			wb_storage_queue_flush(queue);
			wait_fail_burst_or_idle(store, fail_n, bursts[b]);
			wb_storage_queue_close(queue);

			eq_cookies = wb_crash_store_equal(store, baseline, BROWSER_STORAGE_COOKIES);
			eq_local = wb_crash_store_equal(store, baseline, BROWSER_STORAGE_LOCAL);
			check_cond(eq_cookies != 0 && eq_local != 0,
			    "fail_sweep", "final cookie and localStorage match fault-free baseline", __LINE__);
			wb_crash_store_destroy(store);
			if (test_failures != before_failures)
				break;
		}
		if (test_failures != before_failures)
			break;
	}

	wb_crash_store_destroy(baseline);
	return test_failures == before_failures ? 0 : 1;
}

/*
 * Executes 100,000 randomized operations at 0%, 10%, and 50% backend failure
 * rates, checking read/list consistency mid-run and exact final state after
 * recovery and close.
 */
static int
test_random_100k(void)
{
	static const unsigned rates[3] = { 0U, 10U, 50U };
	struct model_entry model[2][RAND_USER_KEYS];
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct wb_buffer out;
	struct wb_buffer keys;
	unsigned char *got;
	size_t got_length;
	size_t list_count;
	size_t expected_count;
	uint64_t rng;
	unsigned r;
	unsigned op;
	unsigned sp_idx;
	unsigned space;
	unsigned k;
	unsigned action;
	char key[16];
	char val[64];
	int found;
	int before_failures;
	int error;

	/* Runs one 100,000-op session for each failure rate. */
	before_failures = test_failures;
	wb_buffer_init(&out);
	wb_buffer_init(&keys);
	for (r = 0; r < 3U; r++) {
		memset(model, 0, sizeof(model));
		store = NULL;
		queue = NULL;
		check_cond(wb_crash_store_create(&store) == 0, "random_100k", "create store", __LINE__);
		wb_crash_store_fail_rate(store, rates[r], UINT64_C(0xabcddcba0001) + r, EIO);
		check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "random_100k", "open queue", __LINE__);
		set_short_retry(queue, 1, 2);

		rng = UINT64_C(0xfeedface0001) + r * UINT64_C(17);
		for (op = 0; op < RAND_TOTAL_OPS; op++) {
			action = (unsigned)(prng_next(&rng) % 100U);
			sp_idx = (unsigned)(prng_next(&rng) & 1U);
			space = sp_idx == 0U ? BROWSER_STORAGE_COOKIES : BROWSER_STORAGE_LOCAL;
			k = (unsigned)(prng_next(&rng) % RAND_USER_KEYS);
			snprintf(key, sizeof(key), "%c%02x", sp_idx == 0U ? 'c' : 'a', k);

			if (action < 58U) {
				/* User-space write. */
				snprintf(val, sizeof(val), "r%u-o%u", rates[r], op);
				error = wb_storage_queue_write(queue, space, key, val, strlen(val));
				check_cond(error == 0, "random_100k", "user write queued", __LINE__);
				model[sp_idx][k].present = 1;
				strcpy(model[sp_idx][k].value, val);
				model[sp_idx][k].length = strlen(val);
			} else if (action < 84U) {
				/* User-space remove. */
				error = wb_storage_queue_remove(queue, space, key);
				check_cond(error == 0, "random_100k", "user remove queued", __LINE__);
				model[sp_idx][k].present = 0;
			} else if (action < 96U) {
				/* Interleaved cache traffic (not part of the user durability model). */
				snprintf(key, sizeof(key), "d%02x", k);
				(void)wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, key, "cache", 5);
			} else if (action < 99U) {
				/* Mid-run read must match the reference model even while failures are active. */
				wb_buffer_clear(&out);
				found = 0;
				error = wb_storage_queue_read(queue, space, key, &out, &found);
				check_cond(error == 0, "random_100k", "mid-run read succeeded", __LINE__);
				check_cond(found == model[sp_idx][k].present, "random_100k", "mid-run read presence matches model", __LINE__);
				if (found != 0 && model[sp_idx][k].present != 0) {
					check_cond(out.length == model[sp_idx][k].length &&
					    memcmp(out.data, model[sp_idx][k].value, out.length) == 0,
					    "random_100k", "mid-run read bytes match model", __LINE__);
				}
			} else {
				/* Mid-run list must match the model key count even while failures are active. */
				wb_buffer_clear(&keys);
				list_count = 0;
				error = wb_storage_queue_list(queue, space, &keys, &list_count);
				expected_count = 0;
				for (k = 0; k < RAND_USER_KEYS; k++) {
					if (model[sp_idx][k].present != 0)
						expected_count++;
				}
				check_cond(error == 0 && list_count == expected_count,
				    "random_100k", "mid-run list count matches model", __LINE__);
			}

			/* Periodically drains the active queue so 100k ops never exceed the 65,536 item cap. */
			if ((op & 255U) == 255U)
				wb_storage_queue_flush(queue);
			if (test_failures != before_failures)
				break;
		}

		/* Recovers the backend before closing; close flushes active queue and retries all pending items. */
		wb_crash_store_fail_rate(store, 0, 0, 0);
		wb_storage_queue_close(queue);

		/* Verifies every user key in the backend matches the model exactly. */
		for (sp_idx = 0; sp_idx < 2U && test_failures == before_failures; sp_idx++) {
			space = sp_idx == 0U ? BROWSER_STORAGE_COOKIES : BROWSER_STORAGE_LOCAL;
			for (k = 0; k < RAND_USER_KEYS; k++) {
				snprintf(key, sizeof(key), "%c%02x", sp_idx == 0U ? 'c' : 'a', k);
				got = NULL;
				got_length = 0;
				found = 0;
				(void)wb_crash_store_get(store, space, key, &got, &got_length, &found);
				check_cond(found == model[sp_idx][k].present,
				    "random_100k", "final presence matches model", __LINE__);
				if (found != 0 && model[sp_idx][k].present != 0) {
					check_cond(got_length == model[sp_idx][k].length &&
					    memcmp(got, model[sp_idx][k].value, got_length) == 0,
					    "random_100k", "final bytes match model", __LINE__);
				}
				free(got);
			}
		}

		wb_crash_store_destroy(store);
		if (test_failures != before_failures)
			break;
	}
	wb_buffer_release(&out);
	wb_buffer_release(&keys);

	return test_failures == before_failures ? 0 : 1;
}

/* Worker body for the 4-thread concurrent stress test. */
static void *
conc_thread_main(
	void *argument)
{
	struct conc_job *job;
	struct wb_buffer out;
	struct wb_buffer keys;
	char priv_key[2][16];
	char shared_key[16];
	char value[32];
	uint64_t rng;
	size_t count;
	unsigned i;
	unsigned sp_idx;
	unsigned space;
	unsigned action;
	int found;
	int error;

	/* Sets up thread-private keys so each worker can verify linearizability on its own keys. */
	job = argument;
	snprintf(priv_key[0], sizeof(priv_key[0]), "a%u", job->thread_id);
	snprintf(priv_key[1], sizeof(priv_key[1]), "b%u", job->thread_id);
	rng = UINT64_C(0x555511110001) + (uint64_t)job->thread_id * UINT64_C(997);
	wb_buffer_init(&out);
	wb_buffer_init(&keys);

	for (i = 0; i < job->ops; i++) {
		action = (unsigned)(prng_next(&rng) % 20U);
		sp_idx = (unsigned)(prng_next(&rng) & 1U);
		space = sp_idx == 0U ? BROWSER_STORAGE_COOKIES : BROWSER_STORAGE_LOCAL;

		if (action < 8U) {
			/* Private user write. */
			snprintf(value, sizeof(value), "t%u-%u", job->thread_id, i);
			error = wb_storage_queue_write(job->queue, space, priv_key[sp_idx], value, strlen(value));
			if (error != 0)
				job->failures++;
			job->final_present[sp_idx] = 1;
			strcpy(job->final_value[sp_idx], value);
		} else if (action < 11U) {
			/* Private user remove. */
			error = wb_storage_queue_remove(job->queue, space, priv_key[sp_idx]);
			if (error != 0)
				job->failures++;
			job->final_present[sp_idx] = 0;
		} else if (action < 13U) {
			/* Private user read verifying the thread's own latest write/remove. */
			wb_buffer_clear(&out);
			found = 0;
			error = wb_storage_queue_read(job->queue, space, priv_key[sp_idx], &out, &found);
			if (error != 0 || found != job->final_present[sp_idx])
				job->failures++;
			else if (found != 0 && (out.length != strlen(job->final_value[sp_idx]) ||
			    memcmp(out.data, job->final_value[sp_idx], out.length) != 0))
				job->failures++;
		} else if (action < 17U) {
			/* Shared cache write. */
			snprintf(shared_key, sizeof(shared_key), "d%u", (unsigned)(prng_next(&rng) % 8U));
			(void)wb_storage_queue_write(job->queue, BROWSER_STORAGE_CACHE, shared_key, "cache-data", 10);
		} else if (action < 19U) {
			/* Shared user-space write. */
			snprintf(shared_key, sizeof(shared_key), "e%u", (unsigned)(prng_next(&rng) % 4U));
			(void)wb_storage_queue_write(job->queue, space, shared_key, "shared", 6);
		} else {
			/* List and take_error under concurrency. */
			wb_buffer_clear(&keys);
			count = 0;
			error = wb_storage_queue_list(job->queue, space, &keys, &count);
			if (error != 0)
				job->failures++;
			(void)wb_storage_queue_take_error(job->queue);
		}

		/* Periodically flushes so queue depth remains bounded across 4 threads. */
		if ((i & 511U) == 511U)
			wb_storage_queue_flush(job->queue);
	}

	wb_buffer_release(&out);
	wb_buffer_release(&keys);
	return NULL;
}

/*
 * Runs 4 concurrent threads (100,000 total ops) under 10% backend failure rate,
 * recovers, closes, and checks thread safety and final private key durability.
 */
static int
test_concurrent_4threads(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct conc_job jobs[CONC_THREADS];
	pthread_t threads[CONC_THREADS];
	int created[CONC_THREADS];
	unsigned char *got;
	size_t got_length;
	char priv_key[16];
	unsigned t;
	unsigned sp_idx;
	unsigned space;
	int found;
	int before_failures;

	/* Opens a queue with 10% failure injection and short retry backoff. */
	before_failures = test_failures;
	store = NULL;
	queue = NULL;
	check_cond(wb_crash_store_create(&store) == 0, "concurrent", "create store", __LINE__);
	wb_crash_store_fail_rate(store, 10U, UINT64_C(0x13579bdf), EIO);
	check_cond(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0, "concurrent", "open queue", __LINE__);
	set_short_retry(queue, 1, 2);

	/* Launches 4 concurrent worker threads. */
	for (t = 0; t < CONC_THREADS; t++) {
		memset(&jobs[t], 0, sizeof(jobs[t]));
		jobs[t].queue = queue;
		jobs[t].thread_id = t;
		jobs[t].ops = CONC_OPS_PER_THREAD;
		created[t] = pthread_create(&threads[t], NULL, conc_thread_main, &jobs[t]);
		check_cond(created[t] == 0, "concurrent", "start worker thread", __LINE__);
	}

	/* Joins all workers and checks their per-thread assertion counters. */
	for (t = 0; t < CONC_THREADS; t++) {
		if (created[t] == 0)
			pthread_join(threads[t], NULL);
		check_cond(jobs[t].failures == 0, "concurrent", "worker thread had zero failures", __LINE__);
	}

	/* Recovers the backend and closes the queue. */
	wb_crash_store_fail_rate(store, 0, 0, 0);
	wb_storage_queue_close(queue);

	/* Checks backend single-threadedness, close count, and final private key persistence. */
	check_cond(wb_crash_store_max_inside(store) == 1, "concurrent", "backend called by one thread at a time", __LINE__);
	check_cond(wb_crash_store_closed(store) == 1, "concurrent", "backend closed once", __LINE__);
	for (t = 0; t < CONC_THREADS; t++) {
		for (sp_idx = 0; sp_idx < 2U; sp_idx++) {
			space = sp_idx == 0U ? BROWSER_STORAGE_COOKIES : BROWSER_STORAGE_LOCAL;
			snprintf(priv_key, sizeof(priv_key), "%c%u", sp_idx == 0U ? 'a' : 'b', t);
			got = NULL;
			got_length = 0;
			found = 0;
			(void)wb_crash_store_get(store, space, priv_key, &got, &got_length, &found);
			check_cond(found == jobs[t].final_present[sp_idx],
			    "concurrent", "final private key presence matches thread state", __LINE__);
			if (found != 0 && jobs[t].final_present[sp_idx] != 0) {
				check_cond(got_length == strlen(jobs[t].final_value[sp_idx]) &&
				    memcmp(got, jobs[t].final_value[sp_idx], got_length) == 0,
				    "concurrent", "final private key value matches thread state", __LINE__);
			}
			free(got);
		}
	}

	wb_crash_store_destroy(store);
	return test_failures == before_failures ? 0 : 1;
}
