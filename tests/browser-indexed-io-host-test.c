/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/indexed-io: the batches, the table of names, the
 * removes that wait for a flush and the reads, over the crash store and the
 * real storage queue (tests/browser-indexed-rig.h).
 *
 * Built three times by tests/browser-indexed-io-host-test.sh: with ASan and
 * UBSan, with INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (every N-th
 * allocation failing), and with TSan.
 *
 * The expected orders, answers and timings are written here from the rules
 * of the layer, not taken from the code under test.
 */

#define _GNU_SOURCE

#include "tests/browser-indexed-rig.h"
#include "tests/browser-storage-crash.h"

#include "base/base.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-io.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>
#include <browser/storage.h>

#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One mebibyte. */
#define MIB		(1024UL * 1024UL)

/* Names of records of one H (00000000000000aa) and K (00000000000000bb). */
#define NAME_A		"a-00000000000000aa-00000000000000bb-1-1"
#define NAME_B		"a-00000000000000aa-00000000000000bb-1-2"
#define NAME_C		"a-00000000000000aa-00000000000000bb-1-3"
#define NAME_D		"a-00000000000000aa-00000000000000bb-1-4"
#define NAME_E		"a-00000000000000aa-00000000000000bb-1-5"

#ifdef INDEXED_TEST_ALLOC_HOOK
extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void __real_free(void *ptr);

/* The most allocations alive at once. */
#define ALLOC_LIVE_MAX	65536U

/*
 * The wrapped allocator: the live pointers (to count leaks), the number of
 * allocations since it was armed, and which one of them fails.  The queue's
 * thread allocates too, so a mutex covers it all.
 */
static pthread_mutex_t alloc_lock = PTHREAD_MUTEX_INITIALIZER;
static void *alloc_live[ALLOC_LIVE_MAX];
static size_t alloc_live_count;
static size_t alloc_calls;
static size_t alloc_fail_at;
static int alloc_fired;

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
void __wrap_free(void *ptr);
#endif

/* What the done of a batch saw. */
struct done_seen {
	unsigned calls;
	enum wb_idb_result result;
};

/* Counts of executed checks and failures. */
static unsigned test_checks;
static unsigned test_failures;

static void test_check(int ok, const char *what, unsigned line);
static void done_count(void *context, enum wb_idb_result result);
static int store_has(struct rig *rig, const char *name);
static unsigned names_count(struct rig *rig, const char *prefix);
static int names_has(struct rig *rig, const char *name);
static size_t log_writes(struct rig *rig, unsigned space);
static size_t log_find(struct rig *rig, char kind, const char *name, size_t from);
static int batch_put(struct wb_idb_batch *batch, const char *name, size_t length, unsigned char fill);
static void test_batch_order(void);
static void test_batch_failure(void);
static void test_batch_window(void);
static void test_batch_edges(void);
static void test_names_table(void);
static int failing_list(void *context, unsigned space, int (*each)(void *each_context, const char *key), void *each_context);
static void test_list_failure(void);
static void test_queue_full(void);
static void test_close(void);
static void test_no_backend(void);
static void make_record(struct wb_buffer *out, uint32_t kind, const char *body);
static uint64_t record_sum(const struct wb_buffer *record);
static void write_one(struct rig *rig, const char *name, enum wb_idb_result expected);
static void test_waiting_writes(void);
static void test_remove_later(void);
static void test_placed(void);
static size_t log_reads(struct rig *rig, const char *name);
static enum wb_idb_read read_name(struct rig *rig, const char *name);
static void put_record(struct rig *rig, const char *name, uint32_t kind, const char *body);
static void test_read_answers(void);
static void test_read_names(void);
static void test_given_up(void);
static void test_given_up_others(void);
static uint64_t fnv_of_record(const unsigned char *bytes, size_t length);

/* Records one check and names the failing line. */
#define CHECK(ok) test_check((ok), #ok, __LINE__)

#ifdef INDEXED_TEST_ALLOC_HOOK
static int alloc_take(void);
static void alloc_note(void *ptr);
static void alloc_forget(void *ptr);
static size_t alloc_live_now(void);
static void alloc_arm(size_t fail_at);
static void fill_buffer(struct wb_buffer *buffer, size_t length, unsigned char fill);
static void alloc_scenario(size_t fail_at, int *fired);
static void test_alloc_failures(void);
#endif

int
main(void)
{
	int error;

	/* The queue's thread is made through the POSIX table. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_alloc_failures();
#else
	/* Batches, names and dispatch. */
	test_batch_order();
	test_batch_failure();
	test_batch_window();
	test_batch_edges();
	test_names_table();
	test_list_failure();
	test_queue_full();
	test_close();
	test_no_backend();

	/* Waiting writes, removes that wait for a flush and the read-back. */
	test_waiting_writes();
	test_remove_later();
	test_placed();

	/* The reads and the names they keep or give up. */
	test_read_answers();
	test_read_names();
	test_given_up();
	test_given_up_others();
#endif

	/* Reports the counts; the last line says whether all passed. */
	printf("checks=%u failures=%u\n", test_checks, test_failures);
	if (test_failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/* Counts a check and prints it when it failed. */
static void
test_check(
	int ok,
	const char *what,
	unsigned line)
{
	/* Only failures are printed, and only the first ones. */
	test_checks++;
	if (ok)
		return;
	test_failures++;
	if (test_failures <= 40)
		printf("FAIL line %u: %s\n", line, what);
}

/* The done of a batch: counts its calls and keeps the result. */
static void
done_count(
	void *context,
	enum wb_idb_result result)
{
	struct done_seen *seen;

	/* One more call. */
	seen = context;
	seen->calls++;
	seen->result = result;
}

/* Tells whether the store holds a record. */
static int
store_has(
	struct rig *rig,
	const char *name)
{
	int found;
	int error;

	/* Looks it up directly. */
	error = wb_crash_store_get(rig->store, BROWSER_STORAGE_INDEXED, name, NULL, NULL, &found);
	CHECK(error == 0);
	return found;
}

/* Counts the names with a prefix in the layer's table. */
static unsigned
names_count(
	struct rig *rig,
	const char *prefix)
{
	struct wb_idb_entry *entry;
	size_t length;
	unsigned count;
	int compared;

	/* Walks while the names start so. */
	length = strlen(prefix);
	count = 0;
	for (entry = wb_idb_io_names(rig->io, prefix); entry != NULL; entry = wb_idb_table_next(entry)) {
		if (entry->key_length < length)
			break;
		compared = memcmp(entry->key, prefix, length);
		if (compared != 0)
			break;
		count++;
	}
	return count;
}

/* Tells whether a name is in the layer's table. */
static int
names_has(
	struct rig *rig,
	const char *name)
{
	struct wb_idb_entry *entry;
	size_t length;
	int compared;

	/* The first name starting with it is it when it is there. */
	entry = wb_idb_io_names(rig->io, name);
	if (entry == NULL)
		return 0;
	length = strlen(name);
	if (entry->key_length != length)
		return 0;
	compared = memcmp(entry->key, name, length);
	return compared == 0;
}

/* Counts the writes of a space in the store's log. */
static size_t
log_writes(
	struct rig *rig,
	unsigned space)
{
	size_t total;
	size_t i;
	size_t count;
	char kind;
	unsigned found_space;

	/* Every entry of the log that is a write of the space. */
	total = wb_crash_store_log_count(rig->store);
	count = 0;
	for (i = 0; i < total; i++) {
		if (wb_crash_store_log_entry(rig->store, i, &kind, &found_space, NULL, 0) == 0)
			continue;
		if (kind == 'W' && found_space == space)
			count++;
	}
	return count;
}

/* Gives the place of the first log entry of kind and name at from or later, the count when none. */
static size_t
log_find(
	struct rig *rig,
	char kind,
	const char *name,
	size_t from)
{
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	char found_kind;
	size_t total;
	size_t i;

	/* The first match from there. */
	total = wb_crash_store_log_count(rig->store);
	for (i = from; i < total; i++) {
		if (wb_crash_store_log_entry(rig->store, i, &found_kind, NULL, key, sizeof(key)) == 0)
			continue;
		if (found_kind == kind && strcmp(key, name) == 0)
			return i;
	}
	return total;
}

/* Adds a write of length bytes of fill to a batch. */
static int
batch_put(
	struct wb_idb_batch *batch,
	const char *name,
	size_t length,
	unsigned char fill)
{
	struct wb_buffer bytes;
	int error;
	int result;

	/* The bytes. */
	wb_buffer_init(&bytes);
	error = wb_buffer_reserve(&bytes, length + 1U);
	if (error != 0)
		return WB_IDB_NO_MEMORY;
	memset(bytes.data, fill, length);
	bytes.length = length;

	/* The batch takes them. */
	result = wb_idb_batch_write(batch, name, &bytes);
	CHECK(bytes.data == NULL);
	return result;
}

/* The context of the done that opens the second batch. */
struct chain_context {
	struct rig *rig;
	struct done_seen first;
	struct done_seen second;
	size_t log_at_done;
};

/* The done of the first batch: opens the second and writes it. */
static void
chain_done(
	void *context,
	enum wb_idb_result result)
{
	struct chain_context *chain;
	struct wb_idb_batch *batch;
	int error;

	/* What the first saw, and where the store's log stood then. */
	chain = context;
	done_count(&chain->first, result);
	wb_storage_queue_flush(chain->rig->queue);
	chain->log_at_done = wb_crash_store_log_count(chain->rig->store);

	/* The second batch. */
	error = wb_idb_batch_open(chain->rig->io, done_count, &chain->second, &batch);
	CHECK(error == WB_IDB_OK);
	if (error != WB_IDB_OK)
		return;
	CHECK(batch_put(batch, NAME_D, 100, 4) == WB_IDB_OK);
	wb_idb_batch_close(batch);
}

/* The second batch opened in the done of the first is written after all of the first. */
static void
test_batch_order(void)
{
	struct rig rig;
	struct chain_context chain;
	struct wb_idb_batch *batch;
	size_t a;
	size_t b;
	size_t c;
	size_t d;

	/* A batch of three writes, the last one waiting for the window. */
	CHECK(rig_open(&rig) == 0);
	wb_crash_store_enable_log(rig.store, 1);
	memset(&chain, 0, sizeof(chain));
	chain.rig = &rig;
	CHECK(wb_idb_batch_open(rig.io, chain_done, &chain, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_A, 3 * MIB, 1) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_B, 3 * MIB, 2) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_C, 3 * MIB, 3) == WB_IDB_OK);
	CHECK(wb_idb_io_waiting(rig.io) == 3 * MIB);
	wb_idb_batch_close(batch);

	/* Closing calls nothing; the done comes from the pump. */
	CHECK(chain.first.calls == 0);
	rig_settle(&rig);
	CHECK(chain.first.calls == 1);
	CHECK(chain.first.result == WB_IDB_OK);
	CHECK(chain.second.calls == 1);
	CHECK(chain.second.result == WB_IDB_OK);

	/* All of the first had reached the backend when its done ran, and the second came after. */
	a = log_find(&rig, 'W', NAME_A, 0);
	b = log_find(&rig, 'W', NAME_B, 0);
	c = log_find(&rig, 'W', NAME_C, 0);
	d = log_find(&rig, 'W', NAME_D, 0);
	CHECK(a < b && b < c && c < d);
	CHECK(c < chain.log_at_done);
	CHECK(d >= chain.log_at_done);
	rig_close(&rig);
}

/* A failed write drops what was not sent; the done runs once with the first failure. */
static void
test_batch_failure(void)
{
	struct rig rig;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	const char *names[5] = { NAME_A, NAME_B, NAME_C, NAME_D, NAME_E };
	int errors[3] = { EIO, ENOSPC, EDQUOT };
	enum wb_idb_result results[3] = { WB_IDB_FAILED, WB_IDB_FULL, WB_IDB_FULL };
	unsigned i;
	unsigned round;

	for (round = 0; round < 3; round++) {
		/* Five writes of 3 MiB: two fit the window. */
		CHECK(rig_open(&rig) == 0);
		wb_crash_store_enable_log(rig.store, 1);
		wb_crash_store_fail_at(rig.store, 0, 1, errors[round]);
		memset(&seen, 0, sizeof(seen));
		CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
		for (i = 0; i < 5; i++)
			CHECK(batch_put(batch, names[i], 3 * MIB, (unsigned char)i) == WB_IDB_OK);
		wb_idb_batch_close(batch);
		rig_settle(&rig);

		/* Only the two in the queue's hands were written; the rest never. */
		CHECK(seen.calls == 1);
		CHECK(seen.result == results[round]);
		CHECK(log_writes(&rig, BROWSER_STORAGE_INDEXED) == 2);
		CHECK(store_has(&rig, NAME_A) == 0);
		CHECK(store_has(&rig, NAME_B) == 1);
		CHECK(store_has(&rig, NAME_C) == 0);
		CHECK(wb_idb_io_waiting(rig.io) == 0);
		rig_close(&rig);
	}
}

/* A batch of 100 MiB keeps at most 8 MiB in the queue and leaves room for localStorage. */
static void
test_batch_window(void)
{
	struct rig rig;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	char name[64];
	unsigned i;
	int error;

	/* The backend is held, so nothing completes while the batch is filled. */
	CHECK(rig_open(&rig) == 0);
	CHECK(wb_idb_io_ready(rig.io) == WB_IDB_OK);
	wb_crash_store_set_gate(rig.store, 1);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	for (i = 0; i < 100; i++) {
		snprintf(name, sizeof(name), "a-00000000000000aa-00000000000000bb-1-%x", i + 1);
		CHECK(batch_put(batch, name, MIB, (unsigned char)i) == WB_IDB_OK);
	}
	wb_idb_batch_close(batch);

	/* Eight of them are in the queue, the rest wait; a page's write goes through. */
	CHECK(wb_idb_io_waiting(rig.io) == 92 * MIB);
	error = wb_storage_queue_write(rig.queue, BROWSER_STORAGE_LOCAL, "aa", "x", 1);
	CHECK(error == 0);

	/* Then the whole batch goes. */
	wb_crash_store_set_gate(rig.store, 0);
	rig_settle(&rig);
	CHECK(seen.calls == 1);
	CHECK(seen.result == WB_IDB_OK);
	CHECK(wb_crash_store_record_count(rig.store, BROWSER_STORAGE_INDEXED) == 100);
	CHECK(names_count(&rig, "a-") == 100);
	rig_close(&rig);

	/* One record larger than the window goes alone. */
	CHECK(rig_open(&rig) == 0);
	CHECK(wb_idb_io_ready(rig.io) == WB_IDB_OK);
	wb_crash_store_set_gate(rig.store, 1);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_A, 10 * MIB, 1) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_B, 100, 2) == WB_IDB_OK);
	CHECK(wb_idb_io_waiting(rig.io) == 100);
	wb_idb_batch_close(batch);
	wb_crash_store_set_gate(rig.store, 0);
	rig_settle(&rig);
	CHECK(seen.calls == 1);
	CHECK(seen.result == WB_IDB_OK);
	rig_close(&rig);
}

/* Cancel, an empty batch and a closed batch. */
static void
test_batch_edges(void)
{
	struct rig rig;
	struct done_seen seen;
	struct done_seen empty;
	struct wb_idb_batch *batch;

	/* An empty batch's done comes from the pump, not from close. */
	CHECK(rig_open(&rig) == 0);
	memset(&empty, 0, sizeof(empty));
	CHECK(wb_idb_batch_open(rig.io, done_count, &empty, &batch) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	CHECK(empty.calls == 0);
	CHECK(wb_idb_io_wait_ms(rig.io) == 0);
	wb_idb_io_pump(rig.io);
	CHECK(empty.calls == 1);
	CHECK(empty.result == WB_IDB_OK);
	CHECK(wb_idb_io_wait_ms(rig.io) == UINT32_MAX);

	/* A cancelled batch drops what was not sent and fails. */
	wb_crash_store_set_gate(rig.store, 1);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_A, 3 * MIB, 1) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_B, 3 * MIB, 2) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_C, 3 * MIB, 3) == WB_IDB_OK);
	wb_idb_batch_cancel(batch);
	CHECK(wb_idb_batch_result(batch) == WB_IDB_FAILED);
	CHECK(wb_idb_io_waiting(rig.io) == 0);
	CHECK(batch_put(batch, NAME_D, 10, 4) == WB_IDB_FAILED);
	wb_idb_batch_close(batch);
	CHECK(seen.calls == 0);
	wb_crash_store_set_gate(rig.store, 0);
	rig_settle(&rig);
	CHECK(seen.calls == 1);
	CHECK(seen.result == WB_IDB_FAILED);
	CHECK(store_has(&rig, NAME_A) == 1);
	CHECK(store_has(&rig, NAME_C) == 0);
	CHECK(store_has(&rig, NAME_D) == 0);
	rig_close(&rig);
}

/* The table of names through writes and removes. */
static void
test_names_table(void)
{
	struct rig rig;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	struct wb_buffer bytes;

	/* A listed name is in the table from the start. */
	CHECK(rig_open(&rig) == 0);
	CHECK(wb_crash_store_put(rig.store, BROWSER_STORAGE_INDEXED, NAME_A, "old", 3) == 0);
	CHECK(wb_idb_io_ready(rig.io) == WB_IDB_OK);
	CHECK(names_has(&rig, NAME_A) == 1);
	CHECK(names_has(&rig, NAME_B) == 0);

	/* A written new name is in the table as soon as it is added, and stays when written. */
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_B, 10, 1) == WB_IDB_OK);
	CHECK(names_has(&rig, NAME_B) == 1);
	wb_idb_batch_close(batch);
	rig_settle(&rig);
	CHECK(names_has(&rig, NAME_B) == 1);

	/* A failed write of a new name leaves it (it may be there). */
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, EIO);
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_C, 10, 1) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	rig_settle(&rig);
	CHECK(seen.result == WB_IDB_FAILED);
	CHECK(names_has(&rig, NAME_C) == 1);

	/* A remove that succeeded takes the name out. */
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(wb_idb_batch_remove(batch, NAME_A) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	CHECK(names_has(&rig, NAME_A) == 1);
	rig_settle(&rig);
	CHECK(names_has(&rig, NAME_A) == 0);
	CHECK(store_has(&rig, NAME_A) == 0);

	/* A remove followed by a write of the name keeps it, also before the write is done. */
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(wb_idb_batch_remove(batch, NAME_B) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_B, 10, 2) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	rig_settle(&rig);
	CHECK(names_has(&rig, NAME_B) == 1);
	CHECK(store_has(&rig, NAME_B) == 1);

	/* A failed remove keeps the name. */
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, EIO);
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(wb_idb_batch_remove(batch, NAME_B) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	rig_settle(&rig);
	CHECK(names_has(&rig, NAME_B) == 1);

	/* A name no backend gets fails the batch and takes the bytes. */
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	wb_buffer_init(&bytes);
	CHECK(wb_buffer_append(&bytes, "x", 1) == 0);
	CHECK(wb_idb_batch_write(batch, "No Such Name", &bytes) == WB_IDB_FAILED);
	CHECK(bytes.data == NULL);
	wb_idb_batch_close(batch);
	rig_settle(&rig);
	CHECK(seen.result == WB_IDB_FAILED);

	rig_close(&rig);
}

/* Whether the test's backend fails its list. */
static int list_fails;

/* The crash store's list, or a failure while list_fails is set. */
static int
failing_list(
	void *context,
	unsigned space,
	int (*each)(void *each_context, const char *key),
	void *each_context)
{
	const struct browser_storage_calls *calls;

	/* Fails as a disk that cannot be read does. */
	if (list_fails)
		return EIO;
	calls = wb_crash_store_calls();
	return calls->list(context, space, each, each_context);
}

/* A list that fails leaves the layer unusable until a later list succeeds. */
static void
test_list_failure(void)
{
	struct browser_storage_calls calls;
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct wb_idb_io *io;
	struct done_seen seen;
	struct wb_idb_batch *batch;

	/* A queue over the crash store with its own list. */
	CHECK(wb_crash_store_create(&store) == 0);
	CHECK(wb_crash_store_put(store, BROWSER_STORAGE_INDEXED, NAME_A, "old", 3) == 0);
	calls = *wb_crash_store_calls();
	calls.list = failing_list;
	CHECK(wb_storage_queue_open(&calls, store, &queue) == 0);
	CHECK(wb_idb_io_open(queue, NULL, &io) == WB_IDB_OK);

	/* Everything answers STOPPED while the list fails. */
	list_fails = 1;
	CHECK(wb_idb_io_ready(io) == WB_IDB_STOPPED);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(io, done_count, &seen, &batch) == WB_IDB_STOPPED);
	CHECK(batch == NULL);
	CHECK(wb_idb_io_names(io, "a-") == NULL);

	/* The next job lists again. */
	list_fails = 0;
	CHECK(wb_idb_batch_open(io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(wb_idb_io_names(io, "a-") != NULL);
	wb_idb_batch_close(batch);
	wb_idb_io_pump(io);
	CHECK(seen.calls == 1);

	wb_idb_io_close(io);
	wb_storage_queue_close(queue);
	wb_crash_store_destroy(store);
}

/* With no backend the done runs before the queue's call returns; what waits behind is still sent. */
static void
test_no_backend(void)
{
	struct wb_storage_queue *queue;
	struct wb_idb_io *io;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	unsigned char bytes[16];
	unsigned round;

	/* A queue with nowhere to write, as without a profile. */
	CHECK(wb_storage_queue_open(NULL, NULL, &queue) == 0);
	CHECK(wb_idb_io_open(queue, NULL, &io) == WB_IDB_OK);

	/* Three writes that do not fit the window together. */
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_A, 5 * MIB, 1) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_B, 5 * MIB, 2) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_C, 5 * MIB, 3) == WB_IDB_OK);
	wb_idb_batch_close(batch);

	/* Each pump sends the next of them. */
	for (round = 0; round < 8; round++)
		wb_idb_io_pump(io);
	CHECK(seen.calls == 1);
	CHECK(seen.result == WB_IDB_OK);
	CHECK(wb_idb_io_waiting(io) == 0);

	/* A write that must be done now comes back too. */
	memset(bytes, 7, sizeof(bytes));
	CHECK(wb_idb_io_write_now(io, NAME_D, bytes, sizeof(bytes)) == WB_IDB_OK);

	wb_idb_io_close(io);
	wb_storage_queue_close(queue);
}

/* A full queue is tried again and the write is not failed. */
static void
test_queue_full(void)
{
	struct rig rig;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	unsigned char *big;
	unsigned i;
	int error;

	/* Two large localStorage writes fill the queue while the backend is held. */
	CHECK(rig_open(&rig) == 0);
	CHECK(wb_idb_io_ready(rig.io) == WB_IDB_OK);
	big = calloc(40 * MIB, 1);
	CHECK(big != NULL);
	wb_crash_store_set_gate(rig.store, 1);
	for (i = 0; i < 2; i++) {
		error = wb_storage_queue_write(rig.queue, BROWSER_STORAGE_LOCAL, i == 0 ? "aa" : "bb", big, 40 * MIB);
		CHECK(error == 0);
	}
	free(big);

	/* The batch's write is refused and waits; nothing is failed. */
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_A, 100, 1) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	CHECK(wb_idb_io_waiting(rig.io) == 100);
	CHECK(wb_idb_io_wait_ms(rig.io) == 50);

	/* After 50 ms it is tried again, and refused again. */
	rig.now_ms += 50;
	wb_idb_io_pump(rig.io);
	CHECK(wb_idb_io_waiting(rig.io) == 100);
	CHECK(wb_idb_io_wait_ms(rig.io) == 50);
	CHECK(seen.calls == 0);

	/* With room again it goes. */
	wb_crash_store_set_gate(rig.store, 0);
	wb_storage_queue_flush(rig.queue);
	rig_advance(&rig, 50);
	CHECK(seen.calls == 1);
	CHECK(seen.result == WB_IDB_OK);
	CHECK(store_has(&rig, NAME_A) == 1);
	rig_close(&rig);
}

/* Close waits for what was sent and runs no done. */
static void
test_close(void)
{
	struct rig rig;
	struct done_seen seen;
	struct wb_idb_batch *batch;

	/* A batch half sent when the layer is closed. */
	CHECK(rig_open(&rig) == 0);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_A, 5 * MIB, 1) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_B, 5 * MIB, 2) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	wb_idb_io_close(rig.io);
	rig.io = NULL;
	CHECK(seen.calls == 0);
	CHECK(store_has(&rig, NAME_A) == 1);
	CHECK(store_has(&rig, NAME_B) == 0);
	rig_close(&rig);
}

/* A whole record of a kind holding body, as the engine writes one. */
static void
make_record(
	struct wb_buffer *out,
	uint32_t kind,
	const char *body)
{
	size_t start;

	/* Header, body, checksum. */
	wb_buffer_init(out);
	CHECK(wb_idb_record_begin(out, kind, &start) == 0);
	CHECK(wb_buffer_append(out, body, strlen(body)) == 0);
	CHECK(wb_idb_record_end(out, start) == 0);
}

/* The checksum a record holds. */
static uint64_t
record_sum(
	const struct wb_buffer *record)
{
	uint64_t checksum;

	/* Of a record the test made. */
	checksum = 0;
	CHECK(wb_idb_record_checksum(record->data, record->length, &checksum) == 0);
	return checksum;
}

/* Writes a small record in a batch of its own and settles. */
static void
write_one(
	struct rig *rig,
	const char *name,
	enum wb_idb_result expected)
{
	struct done_seen seen;
	struct wb_idb_batch *batch;

	/* One write, one done. */
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig->io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, name, 10, 7) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	rig_settle(rig);
	CHECK(seen.calls == 1);
	CHECK(seen.result == expected);
}

/* The waiting write goes after what was added, waits, and runs no done. */
static void
test_waiting_writes(void)
{
	struct rig rig;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	size_t a;
	size_t c;
	size_t d;

	/* A batch waiting for the window is in front of the write. */
	CHECK(rig_open(&rig) == 0);
	wb_crash_store_enable_log(rig.store, 1);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_A, 3 * MIB, 1) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_B, 3 * MIB, 2) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_C, 3 * MIB, 3) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	CHECK(wb_idb_io_write_now(rig.io, NAME_D, "d", 1) == WB_IDB_OK);
	CHECK(store_has(&rig, NAME_D) == 1);
	CHECK(names_has(&rig, NAME_D) == 1);
	a = log_find(&rig, 'W', NAME_A, 0);
	c = log_find(&rig, 'W', NAME_C, 0);
	d = log_find(&rig, 'W', NAME_D, 0);
	CHECK(a < c && c < d);

	/* The batch is complete, but its done waits for the pump. */
	CHECK(seen.calls == 0);
	CHECK(wb_idb_io_wait_ms(rig.io) == 0);
	wb_idb_io_pump(rig.io);
	CHECK(seen.calls == 1);
	CHECK(seen.result == WB_IDB_OK);

	/* The waiting remove, and the failures of both. */
	CHECK(wb_idb_io_remove_now(rig.io, NAME_D) == WB_IDB_OK);
	CHECK(store_has(&rig, NAME_D) == 0);
	CHECK(names_has(&rig, NAME_D) == 0);
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, EIO);
	CHECK(wb_idb_io_write_now(rig.io, NAME_D, "d", 1) == WB_IDB_FAILED);
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, ENOSPC);
	CHECK(wb_idb_io_write_now(rig.io, NAME_E, "e", 1) == WB_IDB_FULL);
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, EIO);
	CHECK(wb_idb_io_remove_now(rig.io, NAME_A) == WB_IDB_FAILED);
	CHECK(names_has(&rig, NAME_A) == 1);

	/* A best-effort remove. */
	wb_idb_io_remove(rig.io, NAME_B);
	rig_settle(&rig);
	CHECK(store_has(&rig, NAME_B) == 0);
	CHECK(names_has(&rig, NAME_B) == 0);
	rig_close(&rig);
}

/* A remove that waits happens only after a write given after the call succeeded. */
static void
test_remove_later(void)
{
	struct rig rig;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	size_t c;
	size_t x;

	/* A write given before the call does not let the remove go. */
	CHECK(rig_open(&rig) == 0);
	wb_crash_store_enable_log(rig.store, 1);
	CHECK(wb_crash_store_put(rig.store, BROWSER_STORAGE_INDEXED, NAME_A, "a", 1) == 0);
	CHECK(wb_idb_io_ready(rig.io) == WB_IDB_OK);
	wb_crash_store_set_gate(rig.store, 1);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_B, 10, 1) == WB_IDB_OK);
	wb_idb_io_remove_later(rig.io, NAME_A);
	wb_idb_batch_close(batch);
	wb_crash_store_set_gate(rig.store, 0);
	rig_settle(&rig);
	CHECK(seen.result == WB_IDB_OK);
	CHECK(store_has(&rig, NAME_A) == 1);
	CHECK(names_has(&rig, NAME_A) == 1);
	CHECK(wb_idb_io_wait_ms(rig.io) == UINT32_MAX);

	/* A failed write after it does not either. */
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, EIO);
	write_one(&rig, NAME_C, WB_IDB_FAILED);
	CHECK(store_has(&rig, NAME_A) == 1);

	/* A successful one does, and the remove comes after it. */
	write_one(&rig, NAME_D, WB_IDB_OK);
	CHECK(store_has(&rig, NAME_A) == 0);
	CHECK(names_has(&rig, NAME_A) == 0);
	c = log_find(&rig, 'W', NAME_D, 0);
	x = log_find(&rig, 'X', NAME_A, 0);
	CHECK(c < x && x < wb_crash_store_log_count(rig.store));

	/* A write of the name takes the wish back. */
	CHECK(wb_crash_store_put(rig.store, BROWSER_STORAGE_INDEXED, NAME_E, "e", 1) == 0);
	CHECK(rig_restart(&rig, 0) == 0);
	wb_crash_store_enable_log(rig.store, 1);
	wb_idb_io_remove_later(rig.io, NAME_E);
	write_one(&rig, NAME_E, WB_IDB_OK);
	write_one(&rig, NAME_B, WB_IDB_OK);
	CHECK(store_has(&rig, NAME_E) == 1);
	CHECK(log_find(&rig, 'X', NAME_E, 0) == wb_crash_store_log_count(rig.store));

	/* Asked twice, it waits for a write after the later call. */
	wb_idb_io_remove_later(rig.io, NAME_E);
	wb_crash_store_set_gate(rig.store, 1);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_C, 10, 1) == WB_IDB_OK);
	wb_idb_io_remove_later(rig.io, NAME_E);
	wb_idb_batch_close(batch);
	wb_crash_store_set_gate(rig.store, 0);
	rig_settle(&rig);
	CHECK(store_has(&rig, NAME_E) == 1);
	write_one(&rig, NAME_D, WB_IDB_OK);
	CHECK(store_has(&rig, NAME_E) == 0);

	/* What still waits at close is dropped. */
	wb_idb_io_remove_later(rig.io, NAME_B);
	CHECK(rig_restart(&rig, 0) == 0);
	write_one(&rig, NAME_C, WB_IDB_OK);
	CHECK(store_has(&rig, NAME_B) == 1);
	rig_close(&rig);
}

/* The read-back after a failed write. */
static void
test_placed(void)
{
	struct rig rig;
	struct wb_buffer old;
	struct wb_buffer new;
	uint64_t sum;

	/* A new record whose write failed before it was placed. */
	CHECK(rig_open(&rig) == 0);
	make_record(&old, WB_IDB_RECORD_LOG, "old");
	make_record(&new, WB_IDB_RECORD_LOG, "new");
	sum = record_sum(&old);
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, ENOSPC);
	CHECK(wb_idb_io_write_now(rig.io, NAME_A, new.data, new.length) == WB_IDB_FULL);
	CHECK(names_has(&rig, NAME_A) == 1);
	CHECK(wb_idb_io_placed(rig.io, NAME_A, 0, 0) == 0);
	CHECK(names_has(&rig, NAME_A) == 0);

	/* One that was placed and said it failed. */
	wb_crash_store_fail_placed(rig.store, wb_crash_store_attempts(rig.store), EIO);
	CHECK(wb_idb_io_write_now(rig.io, NAME_A, new.data, new.length) == WB_IDB_FAILED);
	CHECK(wb_idb_io_placed(rig.io, NAME_A, 0, 0) == 1);
	CHECK(names_has(&rig, NAME_A) == 1);

	/* Over an old record: not placed. */
	CHECK(wb_idb_io_write_now(rig.io, NAME_B, old.data, old.length) == WB_IDB_OK);
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, EIO);
	CHECK(wb_idb_io_write_now(rig.io, NAME_B, new.data, new.length) == WB_IDB_FAILED);
	CHECK(wb_idb_io_placed(rig.io, NAME_B, 1, sum) == 0);
	CHECK(names_has(&rig, NAME_B) == 1);

	/* Over an old record: placed. */
	wb_crash_store_fail_placed(rig.store, wb_crash_store_attempts(rig.store), EIO);
	CHECK(wb_idb_io_write_now(rig.io, NAME_B, new.data, new.length) == WB_IDB_FAILED);
	CHECK(wb_idb_io_placed(rig.io, NAME_B, 1, sum) == 1);
	CHECK(wb_idb_io_placed(rig.io, NAME_B, 1, record_sum(&new)) == 0);

	/* What cannot be read, what is said absent and what is damaged count as placed. */
	CHECK(wb_crash_store_read_fault(rig.store, NAME_B, EIO, 1) == 0);
	CHECK(wb_idb_io_placed(rig.io, NAME_B, 1, record_sum(&new)) == 1);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_B, ENOENT, 1) == 0);
	CHECK(wb_idb_io_placed(rig.io, NAME_B, 1, record_sum(&new)) == 1);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_B, EINVAL, 1) == 0);
	CHECK(wb_idb_io_placed(rig.io, NAME_B, 1, record_sum(&new)) == 1);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EIO, 1) == 0);
	CHECK(wb_idb_io_placed(rig.io, NAME_A, 0, 0) == 1);

	wb_buffer_release(&old);
	wb_buffer_release(&new);
	rig_close(&rig);
}

/* Records of another H and of this one, to be probed. */
#define NAME_CATALOGUE	"c-00000000000000aa-0"
#define NAME_MANIFEST	"b-00000000000000aa-00000000000000bb-1"
#define OTHER_CATALOGUE	"c-00000000000000cc-0"
#define OTHER_MANIFEST	"b-00000000000000cc-00000000000000bb-1"

/* Counts the reads of a name in the store's log. */
static size_t
log_reads(
	struct rig *rig,
	const char *name)
{
	size_t total;
	size_t count;
	size_t at;

	/* Each match from the last one on. */
	total = wb_crash_store_log_count(rig->store);
	count = 0;
	for (at = log_find(rig, 'R', name, 0); at < total; at = log_find(rig, 'R', name, at + 1U))
		count++;
	return count;
}

/* Reads a record of the kind the name is of and tells the answer; a found one is checked to be whole. */
static enum wb_idb_read
read_name(
	struct rig *rig,
	const char *name)
{
	struct wb_buffer out;
	enum wb_idb_read read;
	uint32_t kind;

	/* The kind of the name's letter. */
	kind = WB_IDB_RECORD_LOG;
	if (name[0] == 'c')
		kind = WB_IDB_RECORD_CATALOGUE;
	if (name[0] == 'b')
		kind = WB_IDB_RECORD_MANIFEST;

	/* Nothing is appended unless it is found. */
	wb_buffer_init(&out);
	read = wb_idb_io_read(rig->io, name, kind, &out);
	if (read == WB_IDB_FOUND)
		CHECK(out.length >= WB_IDB_RECORD_HEADER);
	else
		CHECK(out.length == 0);
	wb_buffer_release(&out);
	return read;
}

/* Puts a whole record of the kind directly into the store. */
static void
put_record(
	struct rig *rig,
	const char *name,
	uint32_t kind,
	const char *body)
{
	struct wb_buffer record;

	/* Made as the engine makes one. */
	make_record(&record, kind, body);
	CHECK(wb_crash_store_put(rig->store, BROWSER_STORAGE_INDEXED, name, record.data, record.length) == 0);
	wb_buffer_release(&record);
}

/* The 64-bit FNV-1a of the records' description, over a record with its checksum field zero. */
static uint64_t
fnv_of_record(
	const unsigned char *bytes,
	size_t length)
{
	uint64_t hash;
	unsigned char byte;
	size_t i;

	/* The checksum field is eight bytes at 24. */
	hash = UINT64_C(14695981039346656037);
	for (i = 0; i < length; i++) {
		byte = bytes[i];
		if (i >= 24 && i < 32)
			byte = 0;
		hash ^= byte;
		hash *= UINT64_C(1099511628211);
	}
	return hash;
}

/* The five answers of one read. */
static void
test_read_answers(void)
{
	struct rig rig;
	struct wb_buffer record;
	struct wb_buffer out;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	uint64_t checksum;
	unsigned i;

	/* Found: the whole record, after what out held. */
	CHECK(rig_open(&rig) == 0);
	wb_crash_store_enable_log(rig.store, 1);
	make_record(&record, WB_IDB_RECORD_LOG, "body");
	put_record(&rig, NAME_A, WB_IDB_RECORD_LOG, "body");
	wb_buffer_init(&out);
	CHECK(wb_buffer_append(&out, "xy", 2) == 0);
	CHECK(wb_idb_io_read(rig.io, NAME_A, WB_IDB_RECORD_LOG, &out) == WB_IDB_FOUND);
	CHECK(out.length == 2 + record.length);
	CHECK(memcmp(out.data + 2, record.data, record.length) == 0);
	wb_buffer_release(&out);

	/* Absent: a name not in the table, without asking the backend. */
	CHECK(read_name(&rig, NAME_B) == WB_IDB_ABSENT);
	CHECK(log_reads(&rig, NAME_B) == 0);

	/* One damaged read is found the second time; two are damage. */
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EINVAL, 1) == 0);
	i = (unsigned)log_reads(&rig, NAME_A);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_FOUND);
	CHECK(log_reads(&rig, NAME_A) == i + 2U);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EINVAL, 2) == 0);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_DAMAGED);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_FOUND);

	/* Another kind is damage too, and a record too large. */
	wb_buffer_init(&out);
	CHECK(wb_idb_io_read(rig.io, NAME_A, WB_IDB_RECORD_LEAF, &out) == WB_IDB_DAMAGED);
	CHECK(out.length == 0);
	wb_buffer_release(&out);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EFBIG, 1) == 0);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_DAMAGED);

	/* Failures whose cause may pass are read again at once and never given up. */
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, ENOMEM, 0) == 0);
	i = (unsigned)log_reads(&rig, NAME_A);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	CHECK(log_reads(&rig, NAME_A) == i + 2U);
	CHECK(wb_idb_io_wait_ms(rig.io) == UINT32_MAX);
	for (i = 0; i < 3600; i++)
		rig_advance(&rig, 1000);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EMFILE, 1) == 0);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EACCES, 1) == 0);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EBUSY, 1) == 0);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	wb_crash_store_read_faults_clear(rig.store);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_FOUND);

	/* A whole record of version 2 stays unknown, an hour later too. */
	CHECK(record.data[12] == 1);
	record.data[12] = 2;
	checksum = fnv_of_record(record.data, record.length);
	for (i = 0; i < 8; i++)
		record.data[24 + i] = (unsigned char)(checksum >> (8U * i));
	CHECK(wb_crash_store_put(rig.store, BROWSER_STORAGE_INDEXED, NAME_A, record.data, record.length) == 0);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	for (i = 0; i < 3600; i++)
		rig_advance(&rig, 1000);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);

	/* A write not yet given to the queue answers with its bytes, a remove with absent. */
	wb_buffer_release(&record);
	make_record(&record, WB_IDB_RECORD_LOG, "unsent");
	wb_crash_store_set_gate(rig.store, 1);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_D, 5 * MIB, 1) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_E, 5 * MIB, 1) == WB_IDB_OK);
	wb_buffer_init(&out);
	CHECK(wb_buffer_append(&out, record.data, record.length) == 0);
	CHECK(wb_idb_batch_write(batch, NAME_B, &out) == WB_IDB_OK);
	CHECK(wb_idb_batch_remove(batch, NAME_C) == WB_IDB_OK);
	wb_buffer_init(&out);
	CHECK(wb_idb_io_read(rig.io, NAME_B, WB_IDB_RECORD_LOG, &out) == WB_IDB_FOUND);
	CHECK(out.length == record.length);
	CHECK(memcmp(out.data, record.data, record.length) == 0);
	wb_buffer_release(&out);
	CHECK(read_name(&rig, NAME_C) == WB_IDB_ABSENT);
	CHECK(read_name(&rig, NAME_E) == WB_IDB_DAMAGED);
	wb_idb_batch_close(batch);
	wb_crash_store_set_gate(rig.store, 0);
	rig_settle(&rig);
	CHECK(seen.calls == 1);
	CHECK(read_name(&rig, NAME_B) == WB_IDB_FOUND);
	wb_buffer_release(&record);
	rig_close(&rig);
}

/* What the reads do with the table of names, one row of it at a time. */
static void
test_read_names(void)
{
	struct rig rig;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	size_t writes;

	/* A listed name is surely there: one lie is unknown, nothing is written or removed. */
	CHECK(rig_open(&rig) == 0);
	wb_crash_store_enable_log(rig.store, 1);
	put_record(&rig, NAME_A, WB_IDB_RECORD_LOG, "a");
	CHECK(wb_idb_io_ready(rig.io) == WB_IDB_OK);
	writes = wb_crash_store_attempts(rig.store);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, ENOENT, 1) == 0);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	CHECK(names_has(&rig, NAME_A) == 1);
	rig_advance(&rig, 2000);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_FOUND);
	CHECK(wb_crash_store_attempts(rig.store) == writes);

	/* A new name whose write failed is absent at once. */
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, EIO);
	write_one(&rig, NAME_B, WB_IDB_FAILED);
	CHECK(names_has(&rig, NAME_B) == 1);
	CHECK(read_name(&rig, NAME_B) == WB_IDB_ABSENT);
	CHECK(names_has(&rig, NAME_B) == 0);

	/* A written name is surely there. */
	write_one(&rig, NAME_B, WB_IDB_OK);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_B, ENOENT, 1) == 0);
	CHECK(read_name(&rig, NAME_B) == WB_IDB_UNKNOWN);
	rig_advance(&rig, 2000);

	/* A failed write over a sure name leaves it sure. */
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, EIO);
	write_one(&rig, NAME_B, WB_IDB_FAILED);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_B, ENOENT, 1) == 0);
	CHECK(read_name(&rig, NAME_B) == WB_IDB_UNKNOWN);
	rig_advance(&rig, 2000);
	CHECK(names_has(&rig, NAME_B) == 1);

	/* A failed remove leaves it maybe there: then "absent" is believed. */
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store), 1, EIO);
	CHECK(wb_idb_io_remove_now(rig.io, NAME_B) == WB_IDB_FAILED);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_B, ENOENT, 1) == 0);
	CHECK(read_name(&rig, NAME_B) == WB_IDB_ABSENT);
	CHECK(names_has(&rig, NAME_B) == 0);

	/* A remove followed by a write that fails leaves it maybe there. */
	memset(&seen, 0, sizeof(seen));
	wb_crash_store_fail_at(rig.store, wb_crash_store_attempts(rig.store) + 1U, 1, EIO);
	CHECK(wb_idb_batch_open(rig.io, done_count, &seen, &batch) == WB_IDB_OK);
	CHECK(wb_idb_batch_remove(batch, NAME_A) == WB_IDB_OK);
	CHECK(batch_put(batch, NAME_A, 10, 3) == WB_IDB_OK);
	wb_idb_batch_close(batch);
	rig_settle(&rig);
	CHECK(seen.result == WB_IDB_FAILED);
	CHECK(names_has(&rig, NAME_A) == 1);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_ABSENT);
	CHECK(names_has(&rig, NAME_A) == 0);

	/* A read before the completion of a remove is absent, not a failure. */
	put_record(&rig, NAME_C, WB_IDB_RECORD_LOG, "c");
	CHECK(rig_restart(&rig, 0) == 0);
	CHECK(wb_idb_io_ready(rig.io) == WB_IDB_OK);
	wb_idb_io_remove(rig.io, NAME_C);
	CHECK(read_name(&rig, NAME_C) == WB_IDB_ABSENT);
	rig_settle(&rig);
	CHECK(read_name(&rig, NAME_C) == WB_IDB_ABSENT);
	rig_close(&rig);
}

/* A name that stays unreadable is given up after 42 seconds, with four reads. */
static void
test_given_up(void)
{
	struct rig rig;
	unsigned second;
	unsigned i;

	/* One record with EIO, beside a catalogue of its H that reads. */
	CHECK(rig_open(&rig) == 0);
	wb_crash_store_enable_log(rig.store, 1);
	put_record(&rig, NAME_A, WB_IDB_RECORD_LOG, "a");
	put_record(&rig, NAME_CATALOGUE, WB_IDB_RECORD_CATALOGUE, "c");
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EIO, 0) == 0);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	for (i = 0; i < 1000; i++)
		CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	for (second = 1; second <= 41; second++) {
		rig_advance(&rig, 1000);
		CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
		if (second == 1)
			CHECK(log_reads(&rig, NAME_A) == 1);
		if (second == 2)
			CHECK(log_reads(&rig, NAME_A) == 2);
		if (second == 11)
			CHECK(log_reads(&rig, NAME_A) == 2);
		if (second == 12)
			CHECK(log_reads(&rig, NAME_A) == 3);
	}
	CHECK(log_reads(&rig, NAME_A) == 3);
	rig_advance(&rig, 1000);
	CHECK(log_reads(&rig, NAME_A) == 4);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_GIVEN_UP);
	CHECK(log_reads(&rig, NAME_A) == 4);
	CHECK(wb_idb_io_wait_ms(rig.io) == UINT32_MAX);

	/* A write of it makes it readable again. */
	wb_crash_store_read_faults_clear(rig.store);
	write_one(&rig, NAME_A, WB_IDB_OK);
	CHECK(read_name(&rig, NAME_A) != WB_IDB_GIVEN_UP);

	/* One good read before the fourth forgets the count. */
	put_record(&rig, NAME_B, WB_IDB_RECORD_LOG, "b");
	CHECK(rig_restart(&rig, 0) == 0);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_B, EIO, 2) == 0);
	CHECK(read_name(&rig, NAME_B) == WB_IDB_UNKNOWN);
	rig_advance(&rig, 2000);
	CHECK(read_name(&rig, NAME_B) == WB_IDB_UNKNOWN);
	rig_advance(&rig, 10000);
	CHECK(read_name(&rig, NAME_B) == WB_IDB_FOUND);
	CHECK(wb_idb_io_wait_ms(rig.io) == UINT32_MAX);
	rig_close(&rig);

	/* When nothing reads, an hour later it is still unknown, and it is read every 30 s. */
	CHECK(rig_open(&rig) == 0);
	wb_crash_store_enable_log(rig.store, 1);
	put_record(&rig, NAME_A, WB_IDB_RECORD_LOG, "a");
	put_record(&rig, NAME_CATALOGUE, WB_IDB_RECORD_CATALOGUE, "c");
	CHECK(wb_idb_io_ready(rig.io) == WB_IDB_OK);
	wb_crash_store_fail_reads(rig.store, EIO);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	CHECK(read_name(&rig, NAME_CATALOGUE) == WB_IDB_UNKNOWN);
	for (second = 1; second <= 3600; second++)
		rig_advance(&rig, 1000);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
	CHECK(read_name(&rig, NAME_CATALOGUE) == WB_IDB_UNKNOWN);
	CHECK(wb_idb_io_wait_ms(rig.io) <= 30000);
	CHECK(log_reads(&rig, NAME_A) > 100);

	/* The disk coming back ends it. */
	wb_crash_store_fail_reads(rig.store, 0);
	rig_advance(&rig, 30000);
	CHECK(read_name(&rig, NAME_A) == WB_IDB_FOUND);
	CHECK(read_name(&rig, NAME_CATALOGUE) == WB_IDB_FOUND);
	rig_close(&rig);
}

/* What proves the disk reads: a catalogue or manifest of the H, or any catalogue. */
static void
test_given_up_others(void)
{
	const char *others[4] = { NAME_MANIFEST, OTHER_CATALOGUE, OTHER_MANIFEST, NAME_B };
	uint32_t kinds[4] = { WB_IDB_RECORD_MANIFEST, WB_IDB_RECORD_CATALOGUE, WB_IDB_RECORD_MANIFEST, WB_IDB_RECORD_LOG };
	enum wb_idb_read answers[4] = { WB_IDB_GIVEN_UP, WB_IDB_GIVEN_UP, WB_IDB_UNKNOWN, WB_IDB_UNKNOWN };
	struct rig rig;
	unsigned round;
	unsigned second;

	for (round = 0; round < 4; round++) {
		/* The failing record and one other that reads. */
		CHECK(rig_open(&rig) == 0);
		put_record(&rig, NAME_A, WB_IDB_RECORD_LOG, "a");
		put_record(&rig, others[round], kinds[round], "o");
		CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EIO, 0) == 0);
		CHECK(read_name(&rig, NAME_A) == WB_IDB_UNKNOWN);
		for (second = 1; second <= 43; second++)
			rig_advance(&rig, 1000);
		CHECK(read_name(&rig, NAME_A) == answers[round]);
		rig_close(&rig);
	}
}

#ifdef INDEXED_TEST_ALLOC_HOOK
/* Counts an allocation and tells whether it is the one that fails. */
static int
alloc_take(void)
{
	int fail;

	/* One count for every thread. */
	pthread_mutex_lock(&alloc_lock);

	fail = 0;
	if (alloc_fail_at != 0) {
		alloc_calls++;
		if (alloc_calls == alloc_fail_at) {
			fail = 1;
			alloc_fired = 1;
		}
	}

	pthread_mutex_unlock(&alloc_lock);

	return fail;
}

/* Remembers a live pointer. */
static void
alloc_note(
	void *ptr)
{
	/* A null pointer is nothing. */
	if (ptr == NULL)
		return;
	pthread_mutex_lock(&alloc_lock);

	if (alloc_live_count < ALLOC_LIVE_MAX)
		alloc_live[alloc_live_count++] = ptr;

	pthread_mutex_unlock(&alloc_lock);
}

/* Forgets a freed pointer; one the wrapper never gave is left alone. */
static void
alloc_forget(
	void *ptr)
{
	size_t i;

	/* Finds it from the newest. */
	if (ptr == NULL)
		return;
	pthread_mutex_lock(&alloc_lock);

	for (i = alloc_live_count; i > 0; i--) {
		if (alloc_live[i - 1U] == ptr) {
			alloc_live[i - 1U] = alloc_live[--alloc_live_count];
			break;
		}
	}

	pthread_mutex_unlock(&alloc_lock);
}

void *
__wrap_malloc(
	size_t size)
{
	void *ptr;

	if (alloc_take())
		return NULL;
	ptr = __real_malloc(size);
	alloc_note(ptr);
	return ptr;
}

void *
__wrap_calloc(
	size_t nmemb,
	size_t size)
{
	void *ptr;

	if (alloc_take())
		return NULL;
	ptr = __real_calloc(nmemb, size);
	alloc_note(ptr);
	return ptr;
}

void *
__wrap_realloc(
	void *old,
	size_t size)
{
	void *ptr;

	if (alloc_take())
		return NULL;
	alloc_forget(old);
	ptr = __real_realloc(old, size);
	alloc_note(ptr);
	return ptr;
}

void
__wrap_free(
	void *ptr)
{
	alloc_forget(ptr);
	__real_free(ptr);
}

/* The live allocations now. */
static size_t
alloc_live_now(void)
{
	size_t count;

	pthread_mutex_lock(&alloc_lock);

	count = alloc_live_count;

	pthread_mutex_unlock(&alloc_lock);

	return count;
}

/* Makes the fail_at-th allocation from now fail (0 for none). */
static void
alloc_arm(
	size_t fail_at)
{
	pthread_mutex_lock(&alloc_lock);

	alloc_calls = 0;
	alloc_fail_at = fail_at;
	alloc_fired = 0;

	pthread_mutex_unlock(&alloc_lock);
}

/* Fills a buffer with length bytes of fill. */
static void
fill_buffer(
	struct wb_buffer *buffer,
	size_t length,
	unsigned char fill)
{
	/* Before the failures are armed. */
	wb_buffer_init(buffer);
	CHECK(wb_buffer_reserve(buffer, length + 1U) == 0);
	memset(buffer->data, fill, length);
	buffer->length = length;
}

/* A run through the layer with one allocation failing. */
static void
alloc_scenario(
	size_t fail_at,
	int *fired)
{
	struct rig rig;
	struct done_seen seen;
	struct wb_idb_batch *batch;
	struct wb_buffer record;
	struct wb_buffer first;
	struct wb_buffer large;
	struct wb_buffer last;
	enum wb_idb_read read;
	int opened;
	int all_added;
	int error;
	unsigned second;

	/* The bench with two records. */
	CHECK(rig_open(&rig) == 0);
	put_record(&rig, NAME_A, WB_IDB_RECORD_LOG, "a");
	put_record(&rig, NAME_CATALOGUE, WB_IDB_RECORD_CATALOGUE, "c");
	make_record(&record, WB_IDB_RECORD_LOG, "e");
	fill_buffer(&first, 100, 1);
	fill_buffer(&large, 9 * MIB, 2);
	fill_buffer(&last, 100, 3);
	alloc_arm(fail_at);

	/* A batch of writes, a window's worth and more. */
	memset(&seen, 0, sizeof(seen));
	opened = 0;
	all_added = 0;
	error = wb_idb_batch_open(rig.io, done_count, &seen, &batch);
	if (error == WB_IDB_OK) {
		opened = 1;
		all_added = 1;
		if (wb_idb_batch_write(batch, NAME_B, &first) != WB_IDB_OK)
			all_added = 0;
		if (wb_idb_batch_write(batch, NAME_C, &large) != WB_IDB_OK)
			all_added = 0;
		if (wb_idb_batch_write(batch, NAME_D, &last) != WB_IDB_OK)
			all_added = 0;
		if (wb_idb_batch_remove(batch, NAME_E) != WB_IDB_OK)
			all_added = 0;
		wb_idb_batch_close(batch);
	}

	/* The other ways of writing and removing. */
	wb_idb_io_remove_later(rig.io, NAME_B);
	(void)wb_idb_io_write_now(rig.io, NAME_E, record.data, record.length);
	wb_idb_io_remove(rig.io, NAME_D);
	rig_settle(&rig);
	(void)wb_idb_io_placed(rig.io, NAME_B, 0, 0);

	/* A record that exists is never absent or damaged for lack of memory. */
	read = read_name(&rig, NAME_A);
	CHECK(read == WB_IDB_FOUND || read == WB_IDB_UNKNOWN);
	CHECK(wb_crash_store_read_fault(rig.store, NAME_A, EIO, 4) == 0);
	read = read_name(&rig, NAME_A);
	CHECK(read == WB_IDB_UNKNOWN || read == WB_IDB_FOUND);
	for (second = 1; second <= 43; second++)
		rig_advance(&rig, 1000);
	read = read_name(&rig, NAME_A);
	CHECK(read != WB_IDB_DAMAGED && read != WB_IDB_ABSENT);
	rig_settle(&rig);

	/* The done came once, and said OK only when everything was written. */
	if (opened != 0) {
		CHECK(seen.calls == 1);
		if (seen.result == WB_IDB_OK) {
			CHECK(all_added != 0);
			CHECK(store_has(&rig, NAME_C) == 1);
		}
	} else {
		CHECK(seen.calls == 0);
	}

	/* Everything goes. */
	wb_buffer_release(&record);
	wb_buffer_release(&first);
	wb_buffer_release(&large);
	wb_buffer_release(&last);
	rig_close(&rig);
	pthread_mutex_lock(&alloc_lock);

	*fired = alloc_fired;
	alloc_fail_at = 0;

	pthread_mutex_unlock(&alloc_lock);
}

/* Every N-th allocation fails once, until a run has fewer allocations than N. */
static void
test_alloc_failures(void)
{
	size_t before;
	size_t n;
	int fired;

	/* The first run sets up what is allocated once. */
	alloc_scenario(0, &fired);
	before = alloc_live_now();

	/* Each allocation in turn. */
	for (n = 1; n < 3000; n++) {
		alloc_scenario(n, &fired);
		CHECK(alloc_live_now() == before);
		if (fired == 0)
			break;
	}
	CHECK(n < 3000);
	printf("allocation failures tried: %zu\n", n);
}
#endif
