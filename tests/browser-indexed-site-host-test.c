/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests storage/indexed-site.c over the crash store behind the real queue,
 * with a clock the test moves by hand, random numbers that are the same every
 * run and a hash the test can force, and in memory only.  The argument is the
 * file of fixed storage keys.
 */

#include "storage/indexed-catalogue.h"
#include "storage/indexed-checkpoint.h"
#include "storage/indexed-database.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-io.h"
#include "storage/indexed-key.h"
#include "storage/indexed-name.h"
#include "storage/indexed-site.h"
#include "storage/indexed-transaction.h"
#include "storage/indexed-tree.h"
#include "storage/indexed-upgrade.h"
#include "storage/indexed-value.h"
#include "storage/queue.h"
#include "storage/records.h"
#include "base/base.h"
#include "tests/browser-storage-crash.h"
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
#include <time.h>

/* The storage keys of the tests. */
#define SITE_A		"https://a.example"
#define SITE_B		"https://b.example"

/* The strings of long values (kept in V records) and of short ones. */
#define LONG_LENGTH	40000U
#define SHORT_LENGTH	8U

/* The hash the test forces to make two storage keys collide. */
#define COLLIDE_HASH	UINT64_C(0x1234)

/* The most failures printed. */
#define PRINT_MAX	30U

/* The failures of an operation. */
enum failure {
	FAIL_STOP,		/* the power goes at the N-th change */
	FAIL_ONCE,		/* the N-th change fails */
	FAIL_LASTING,		/* every change from the N-th on fails for a while */
	FAIL_PLACED,		/* the N-th change happens and is told failed */
	FAIL_PLACED_STOPPED	/* the same, and the engine stops before it tries again */
};

/* The operations of the failure test. */
enum operation {
	OP_CREATE,
	OP_DELETE,
	OP_RECREATE,
	OP_ASIDE,
	OP_COUNT
};

/* The bench: the store of records, the queue and the sites. */
struct bench {
	struct wb_crash_store *disk;
	struct wb_storage_queue *queue;		/* NULL in memory only */
	struct wb_idb_store *store;
	uint64_t now_ms;
	uint64_t random;
	uint64_t forced_hash;			/* 0: the real hash */
	uint64_t days;				/* added to the wall clock */
	unsigned notes;
	int memory;
};

/* The answer of one commit. */
struct answer {
	int told;
	enum wb_idb_result result;
};

static unsigned test_checks;
static unsigned test_failures;
static const char *test_sample_path;

#define CHECK(condition) test_check((condition), #condition, __LINE__)

/* The test's own helpers allocate between these, which the failing allocator skips. */
#ifdef INDEXED_TEST_ALLOC_HOOK
#define ALLOC_PAUSE()	(alloc_paused++)
#define ALLOC_RESUME()	(alloc_paused--)
#else
#define ALLOC_PAUSE()	((void)0)
#define ALLOC_RESUME()	((void)0)
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void __real_free(void *ptr);

/* The most allocations alive at once. */
#define ALLOC_LIVE_MAX	262144U

static pthread_mutex_t alloc_lock = PTHREAD_MUTEX_INITIALIZER;
static void *alloc_live[ALLOC_LIVE_MAX];
static size_t alloc_live_count;
static size_t alloc_calls;
static size_t alloc_fail_at;
static int alloc_armed;
static int alloc_paused;	/* the test's own allocations are not the engine's */
static pthread_t alloc_engine;

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
void __wrap_free(void *ptr);
static int alloc_take(void);
static void alloc_note(void *ptr);
static void alloc_forget(void *ptr);
static size_t alloc_live_now(void);
static void alloc_arm(size_t fail_at);
static size_t alloc_disarm(void);
static void test_alloc_failures(void);
#else
static void test_order(void);
static void test_failures_of_operations(void);
static void test_remove_placed(void);
static void test_stop_before_catalogue(void);
static void test_collision(void);
static void test_remove_newer(void);
static void test_two_keys_catalogues(void);
static void test_same_k_catalogues(void);
static void test_damaged_leaf(void);
static void test_reopen(void);
static void test_memory(void);
static void test_full_disk(void);
static void test_remove_busy(void);
static void test_samples(void);
static void test_day_and_used(void);
static void log_mark(struct bench *bench);
static void log_since(struct bench *bench, char *out, size_t size);
static uint32_t read_catalogue(struct bench *bench, const char *name, struct wb_idb_catalogue *catalogue);
static void put_catalogue(struct bench *bench, const char *name, const struct wb_idb_catalogue *catalogue);
static void set_version(struct bench *bench, const char *name, uint32_t version);
static void first_name(struct bench *bench, const char *prefix, char *out);
static void *release_gate(void *context);
static int hold_manifest_write(struct bench *bench);
#endif

static void test_check(int ok, const char *what, unsigned line);
static uint64_t bench_hash(void *context, const unsigned char *bytes, size_t length);
static int bench_random(void *context, void *bytes, size_t length);
static uint64_t bench_now(void *context);
static uint64_t bench_wall(void *context);
static void bench_wake(void *context);
static void bench_note(void *context, int what, const struct wb_buffer *site, const struct wb_units *name);
static void bench_start(struct bench *bench, int memory);
static void bench_engine_start(struct bench *bench);
static void bench_engine_stop(struct bench *bench);
static void bench_restart(struct bench *bench, int cut);
static void bench_stop(struct bench *bench);
static void settle(struct bench *bench);
static void advance(struct bench *bench, uint64_t ms);
static void commit_done(void *context, enum wb_idb_result result);
static enum wb_idb_result commit(struct bench *bench, struct wb_idb_transaction *transaction);
static void units_of(struct wb_units *units, const char *text);
static struct wb_idb_site *open_site(struct bench *bench, const char *key);
static enum wb_idb_result put_string_record(struct wb_idb_transaction *transaction, uint32_t store, uint32_t key, uint32_t seed, size_t length);
static enum wb_idb_result create(struct bench *bench, struct wb_idb_site *site, const char *name, uint32_t content);
static struct wb_idb_database *open_database(struct bench *bench, struct wb_idb_site *site, const char *name, enum wb_idb_result *result);
static enum wb_idb_result remove_database(struct bench *bench, struct wb_idb_site *site, const char *name);
static enum wb_idb_result add_record(struct bench *bench, struct wb_idb_database *database, uint32_t key, size_t length);
static void content(struct wb_idb_database *database, struct wb_buffer *out);
static void state(struct bench *bench, const char *key, struct wb_buffer *out);
static int same_bytes(const struct wb_buffer *first, const struct wb_buffer *second);
static size_t count_records(struct bench *bench, const char *prefix);
static int count_record(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
static uint64_t site_hash(struct bench *bench, const char *key);

/*
 * Runs the tests of the build.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The queue's thread is made through the POSIX table. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	test_sample_path = argc > 1 ? argv[1] : "tests/data/browser-indexed-site-1.txt";

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_alloc_failures();
#else
	test_order();
	test_failures_of_operations();
	test_remove_placed();
	test_stop_before_catalogue();
	test_collision();
	test_remove_newer();
	test_two_keys_catalogues();
	test_same_k_catalogues();
	test_damaged_leaf();
	test_reopen();
	test_memory();
	test_full_disk();
	test_remove_busy();
	test_samples();
	test_day_and_used();
#endif

	printf("checks=%u failures=%u\n", test_checks, test_failures);
	printf("%s\n", test_failures == 0 ? "PASS" : "FAIL");
	return test_failures == 0 ? 0 : 1;
}

/* Counts one check and prints the first failures. */
static void
test_check(
	int ok,
	const char *what,
	unsigned line)
{
	test_checks++;
	if (ok)
		return;

	/* Only the first few are printed. */
	test_failures++;
	if (test_failures <= PRINT_MAX)
		printf("FAIL line %u: %s\n", line, what);
}

/* The hash: the forced one when set. */
static uint64_t
bench_hash(
	void *context,
	const unsigned char *bytes,
	size_t length)
{
	struct bench *bench;

	bench = context;
	if (bench->forced_hash != 0)
		return bench->forced_hash;
	return wb_storage_hash(bytes, length);
}

/* The numbers, an xorshift of the seed. */
static int
bench_random(
	void *context,
	void *bytes,
	size_t length)
{
	struct bench *bench;
	unsigned char *out;
	size_t i;

	bench = context;
	out = bytes;
	for (i = 0; i < length; i++) {
		bench->random ^= bench->random >> 12;
		bench->random ^= bench->random << 25;
		bench->random ^= bench->random >> 27;
		out[i] = (unsigned char)((bench->random * UINT64_C(2685821657736338717)) >> 56);
	}
	return 0;
}

/* The clock the test moves. */
static uint64_t
bench_now(
	void *context)
{
	struct bench *bench;

	bench = context;
	return bench->now_ms;
}

/* The time since 1970. */
static uint64_t
bench_wall(
	void *context)
{
	struct bench *bench;

	bench = context;
	return UINT64_C(1790000000000) + bench->now_ms + bench->days * 86400000U;
}

/* Nothing to wake: the test runs the store itself. */
static void
bench_wake(
	void *context)
{
	(void)context;
}

/* Counts the lines of the console. */
static void
bench_note(
	void *context,
	int what,
	const struct wb_buffer *site,
	const struct wb_units *name)
{
	struct bench *bench;

	(void)site;
	(void)name;
	bench = context;
	if (what == WB_IDB_NOTE_SET_ASIDE)
		bench->notes++;
}

/* Starts a bench with an empty disk, or one in memory only. */
static void
bench_start(
	struct bench *bench,
	int memory)
{
	memset(bench, 0, sizeof(*bench));
	bench->memory = memory;
	bench->now_ms = 1000000;
	bench->random = UINT64_C(0x9e3779b97f4a7c15);
	if (memory == 0) {
		ALLOC_PAUSE();
		CHECK(wb_crash_store_create(&bench->disk) == 0);
		ALLOC_RESUME();
	}
	bench_engine_start(bench);
}

/* Starts the queue and the sites over the disk. */
static void
bench_engine_start(
	struct bench *bench)
{
	struct wb_idb_io_calls calls;

	if (bench->memory != 0) {
		CHECK(wb_idb_store_open(NULL, NULL, &bench->store) == WB_IDB_OK);
		return;
	}
	CHECK(wb_storage_queue_open(wb_crash_store_calls(), bench->disk, &bench->queue) == 0);
	memset(&calls, 0, sizeof(calls));
	calls.context = bench;
	calls.hash = bench_hash;
	calls.random = bench_random;
	calls.now_ms = bench_now;
	calls.wall_ms = bench_wall;
	calls.wake = bench_wake;
	calls.note = bench_note;
	CHECK(wb_idb_store_open(bench->queue, &calls, &bench->store) == WB_IDB_OK);
}

/* Frees the sites and the queue. */
static void
bench_engine_stop(
	struct bench *bench)
{
	wb_idb_store_close(bench->store);
	bench->store = NULL;
	if (bench->queue != NULL)
		wb_storage_queue_close(bench->queue);
	bench->queue = NULL;
}

/* Starts the engine again over the same records, the power cut first with cut. */
static void
bench_restart(
	struct bench *bench,
	int cut)
{
	if (cut != 0)
		wb_crash_store_cut_now(bench->disk);
	bench_engine_stop(bench);
	wb_crash_store_reset_controls(bench->disk);
	bench_engine_start(bench);
}

/* Frees the bench. */
static void
bench_stop(
	struct bench *bench)
{
	bench_engine_stop(bench);
	if (bench->disk != NULL) {
		ALLOC_PAUSE();
		wb_crash_store_destroy(bench->disk);
		ALLOC_RESUME();
	}
	bench->disk = NULL;
}

/* Runs the store until only what waits for a longer time is left. */
static void
settle(
	struct bench *bench)
{
	uint32_t wait;
	unsigned round;

	for (round = 0; round < 100000U; round++) {
		if (bench->queue != NULL)
			wb_storage_queue_flush(bench->queue);
		wb_idb_store_run(bench->store);
		if (bench->queue != NULL)
			wb_storage_queue_flush(bench->queue);
		wait = wb_idb_store_wait_ms(bench->store);
		if (wait > 50U)
			return;
		bench->now_ms += wait;
	}
	CHECK(0);
}

/* Moves the clock by ms and settles. */
static void
advance(
	struct bench *bench,
	uint64_t ms)
{
	bench->now_ms += ms;
	settle(bench);
}

/* The done of a commit. */
static void
commit_done(
	void *context,
	enum wb_idb_result result)
{
	struct answer *answer;

	answer = context;
	answer->told++;
	answer->result = result;
}

/* Commits a transaction and waits for its answer. */
static enum wb_idb_result
commit(
	struct bench *bench,
	struct wb_idb_transaction *transaction)
{
	static struct answer answer;
	unsigned i;

	memset(&answer, 0, sizeof(answer));
	wb_idb_transaction_commit(transaction, commit_done, &answer);
	if (bench->memory == 0)
		settle(bench);
	for (i = 0; answer.told == 0 && i < 5U; i++)
		advance(bench, WB_IDB_UPGRADE_AGAIN_MS);
	CHECK(answer.told == 1);
	return answer.result;
}

/* UTF-16 units of an ASCII text. */
static void
units_of(
	struct wb_units *units,
	const char *text)
{
	uint16_t unit;
	size_t i;

	ALLOC_PAUSE();
	wb_units_init(units);
	for (i = 0; i < strlen(text); i++) {
		unit = (uint16_t)text[i];
		CHECK(wb_units_append(units, &unit, 1) == 0);
	}
	ALLOC_RESUME();
}

/* The site of a storage key, which must open. */
static struct wb_idb_site *
open_site(
	struct bench *bench,
	const char *key)
{
	struct wb_idb_site *site;

	site = NULL;
	CHECK(wb_idb_site_open(bench->store, (const unsigned char *)key, strlen(key), &site) == WB_IDB_OK);
	return site;
}

/* Puts a record of a number key holding a string of length units made from seed. */
static enum wb_idb_result
put_string_record(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t key,
	uint32_t seed,
	size_t length)
{
	struct wb_idb_key_writer key_writer;
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	struct wb_idb_put put;
	struct wb_buffer value;
	enum wb_idb_result result;
	uint16_t *units;
	size_t i;

	ALLOC_PAUSE();
	wb_idb_key_writer_begin(&key_writer);
	CHECK(wb_idb_key_writer_number(&key_writer, (double)key) == 0);
	CHECK(wb_idb_key_writer_end(&key_writer) == 0);
	units = malloc((length + 1U) * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)('a' + (i + seed) % 26U);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	wb_buffer_init(&value);
	CHECK(wb_idb_value_begin(&writer, &value) == 0);
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	ALLOC_RESUME();
	memset(&put, 0, sizeof(put));
	put.store = store;
	put.key = key_writer.key.data;
	put.key_length = key_writer.key.length;
	put.value = value.data;
	put.length = value.length;
	result = wb_idb_transaction_put(transaction, &put);
	ALLOC_PAUSE();
	wb_buffer_release(&value);
	wb_idb_key_writer_release(&key_writer);
	free(units);
	ALLOC_RESUME();
	return result;
}

/*
 * Makes a database of a name with one store "s" holding records 1 to 3 (the
 * second long), their strings made from content; answers as the site did.
 */
static enum wb_idb_result
create(
	struct bench *bench,
	struct wb_idb_site *site,
	const char *name,
	uint32_t content_seed)
{
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct wb_idb_store_shape shape;
	struct wb_units units;
	enum wb_idb_result result;
	uint32_t store;
	uint32_t i;

	units_of(&units, name);
	database = NULL;
	result = wb_idb_site_new(site, &units, &database);
	wb_units_release(&units);
	if (result != WB_IDB_OK)
		return result;

	/* Its first change of version. */
	transaction = NULL;
	result = wb_idb_upgrade_open(database, 1, &transaction);
	if (result == WB_IDB_OK) {
		memset(&shape, 0, sizeof(shape));
		units_of(&shape.name, "s");
		shape.path.kind = WB_IDB_PATH_NONE;
		wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
		store = 0;
		result = wb_idb_upgrade_store_new(transaction, &shape, &store);
		wb_units_release(&shape.name);
		for (i = 1; result == WB_IDB_OK && i <= 3U; i++)
			result = put_string_record(transaction, store, i, content_seed + i, i == 2U ? LONG_LENGTH : SHORT_LENGTH);
		if (result == WB_IDB_OK)
			result = commit(bench, transaction);
		else
			wb_idb_transaction_abort(transaction);
	}
	result = wb_idb_site_created(site, database, result);
	wb_idb_site_leave(site, database);
	if (bench->memory == 0)
		settle(bench);
	return result;
}

/* The database of a name, NULL when there is none or it cannot be opened. */
static struct wb_idb_database *
open_database(
	struct bench *bench,
	struct wb_idb_site *site,
	const char *name,
	enum wb_idb_result *result)
{
	struct wb_idb_database *database;
	struct wb_units units;
	int present;

	(void)bench;
	units_of(&units, name);
	database = NULL;
	present = 0;
	*result = wb_idb_site_database(site, &units, &database, &present);
	wb_units_release(&units);
	CHECK(present == (database != NULL));
	return database;
}

/* Deletes the database of a name. */
static enum wb_idb_result
remove_database(
	struct bench *bench,
	struct wb_idb_site *site,
	const char *name)
{
	struct wb_units units;
	enum wb_idb_result result;

	units_of(&units, name);
	result = wb_idb_site_remove(site, &units);
	wb_units_release(&units);
	if (bench->memory == 0 && wb_crash_store_stopped(bench->disk) == 0)
		settle(bench);
	return result;
}

/* Commits one more record into the first store of a database. */
static enum wb_idb_result
add_record(
	struct bench *bench,
	struct wb_idb_database *database,
	uint32_t key,
	size_t length)
{
	struct wb_idb_transaction *transaction;
	const struct wb_idb_manifest_store *store;
	enum wb_idb_result result;

	transaction = NULL;
	result = wb_idb_transaction_open(database, 1, &transaction);
	if (result != WB_IDB_OK)
		return result;
	store = wb_vector_at(&database->manifest.stores, 0);
	result = put_string_record(transaction, store->id, key, key, length);
	if (result != WB_IDB_OK) {
		wb_idb_transaction_abort(transaction);
		return result;
	}
	return commit(bench, transaction);
}

/* The logical content of a database: its version, stores and records. */
static void
content(
	struct wb_idb_database *database,
	struct wb_buffer *out)
{
	const struct wb_idb_manifest_store *store;
	struct wb_idb_tree view;
	struct wb_idb_seen seen;
	struct wb_buffer value;
	enum wb_idb_result result;
	int present;
	size_t i;

	ALLOC_PAUSE();
	CHECK(wb_buffer_append(out, &database->manifest.version, sizeof(database->manifest.version)) == 0);
	for (i = 0; i < database->manifest.stores.count; i++) {
		store = wb_vector_at(&database->manifest.stores, i);
		CHECK(wb_buffer_append(out, store->name.data, store->name.length * 2U) == 0);
		wb_idb_database_tree(database, NULL, store->id, WB_IDB_TREE_DATA, 0, &view);
		memset(&seen, 0, sizeof(seen));
		wb_buffer_init(&value);
		present = 0;
		result = wb_idb_tree_step(&view, NULL, 0, 0, 1, &seen, &present);
		while (result == WB_IDB_OK && present != 0) {
			CHECK(wb_buffer_append(out, seen.key.data, seen.key.length) == 0);
			if (seen.outside != 0) {
				value.length = 0;
				CHECK(wb_idb_tree_value(&view, &seen, &value) == WB_IDB_OK);
				CHECK(wb_buffer_append(out, value.data, value.length) == 0);
			} else {
				CHECK(wb_buffer_append(out, seen.payload.data, seen.payload.length) == 0);
			}
			result = wb_idb_tree_step(&view, seen.key.data, seen.key.length, 0, 0, &seen, &present);
		}
		CHECK(result == WB_IDB_OK);
		wb_idb_seen_release(&seen);
		wb_buffer_release(&value);
	}
	ALLOC_RESUME();
}

/*
 * What a page sees of a site: every database it can open, by name, with its
 * content.  A site or database that is stopped is waited for.
 */
static void
state(
	struct bench *bench,
	const char *key,
	struct wb_buffer *out)
{
	static const char *const names[] = { "keep", "x", "y" };
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	enum wb_idb_result result;
	unsigned attempt;
	size_t i;

	ALLOC_PAUSE();
	out->length = 0;
	ALLOC_RESUME();
	site = NULL;
	result = WB_IDB_STOPPED;
	for (attempt = 0; attempt < 4U && result != WB_IDB_OK; attempt++) {
		result = wb_idb_site_open(bench->store, (const unsigned char *)key, strlen(key), &site);
		if (result != WB_IDB_OK)
			advance(bench, WB_IDB_SITE_AGAIN_MS);
	}
	CHECK(result == WB_IDB_OK);
	if (result != WB_IDB_OK)
		return;
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		database = open_database(bench, site, names[i], &result);
		CHECK(result == WB_IDB_OK);
		if (database == NULL)
			continue;
		ALLOC_PAUSE();
		CHECK(wb_buffer_append(out, names[i], strlen(names[i])) == 0);
		ALLOC_RESUME();
		content(database, out);
		wb_idb_site_leave(site, database);
	}
	if (bench->memory == 0)
		settle(bench);
}

/* Whether two states are the same. */
static int
same_bytes(
	const struct wb_buffer *first,
	const struct wb_buffer *second)
{
	if (first->length != second->length)
		return 0;
	if (first->length == 0)
		return 1;
	return memcmp(first->data, second->data, first->length) == 0;
}

/* A count of the names that start with a prefix. */
struct counted {
	const char *prefix;
	size_t count;
};

/* Counts one record. */
static int
count_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct counted *counted;

	(void)bytes;
	(void)length;
	counted = context;
	if (space == BROWSER_STORAGE_INDEXED && strncmp(key, counted->prefix, strlen(counted->prefix)) == 0)
		counted->count++;
	return 0;
}

/* The records of the disk whose names start with prefix. */
static size_t
count_records(
	struct bench *bench,
	const char *prefix)
{
	struct counted counted;

	counted.prefix = prefix;
	counted.count = 0;
	ALLOC_PAUSE();
	CHECK(wb_crash_store_foreach(bench->disk, BROWSER_STORAGE_INDEXED, count_record, &counted) == 0);
	ALLOC_RESUME();
	return counted.count;
}

/* The H the bench gives a storage key. */
static uint64_t
site_hash(
	struct bench *bench,
	const char *key)
{
	return bench_hash(bench, (const unsigned char *)key, strlen(key));
}

#ifndef INDEXED_TEST_ALLOC_HOOK

/* The place in the log a test reads from. */
static size_t log_from;

/* Starts the log of the backend's calls. */
static void
log_mark(
	struct bench *bench)
{
	wb_crash_store_enable_log(bench->disk, 1);
	log_from = wb_crash_store_log_count(bench->disk);
}

/* The writes and removes since the mark, as "Wd Wb Xc ": the kind of call and of record. */
static void
log_since(
	struct bench *bench,
	char *out,
	size_t size)
{
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	char kind;
	unsigned space;
	size_t i;
	size_t used;

	used = 0;
	out[0] = '\0';
	for (i = log_from; wb_crash_store_log_entry(bench->disk, i, &kind, &space, key, sizeof(key)) != 0; i++) {
		if (space != BROWSER_STORAGE_INDEXED || (kind != 'W' && kind != 'X'))
			continue;
		if (used + 4U >= size)
			break;
		out[used++] = kind;
		out[used++] = key[0];
		out[used++] = ' ';
		out[used] = '\0';
	}
}

/* Reads a C record of the disk; gives its length, 0 when there is none. */
static uint32_t
read_catalogue(
	struct bench *bench,
	const char *name,
	struct wb_idb_catalogue *catalogue)
{
	unsigned char *bytes;
	size_t length;
	int found;

	found = 0;
	CHECK(wb_crash_store_get(bench->disk, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
	if (found == 0)
		return 0;
	CHECK(wb_idb_catalogue_read(bytes, length, catalogue) == 0);
	free(bytes);
	return (uint32_t)length;
}

/* Writes a C record straight onto the disk. */
static void
put_catalogue(
	struct bench *bench,
	const char *name,
	const struct wb_idb_catalogue *catalogue)
{
	struct wb_buffer record;

	wb_buffer_init(&record);
	CHECK(wb_idb_catalogue_write(catalogue, &record) == 0);
	CHECK(wb_crash_store_put(bench->disk, BROWSER_STORAGE_INDEXED, name, record.data, record.length) == 0);
	wb_buffer_release(&record);
}

/* Makes a record of a newer version of one on the disk, its checksum right. */
static void
set_version(
	struct bench *bench,
	const char *name,
	uint32_t version)
{
	unsigned char *bytes;
	size_t length;
	uint64_t checksum;
	int found;
	unsigned i;

	found = 0;
	CHECK(wb_crash_store_get(bench->disk, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
	CHECK(found == 1);
	if (found == 0)
		return;

	/* The version is at 12; the checksum at 24 is of the record with it zero. */
	for (i = 0; i < 4U; i++)
		bytes[12 + i] = (unsigned char)(version >> (8U * i));
	memset(bytes + 24, 0, 8);
	checksum = wb_storage_hash(bytes, length);
	for (i = 0; i < 8U; i++)
		bytes[24 + i] = (unsigned char)(checksum >> (8U * i));
	CHECK(wb_crash_store_put(bench->disk, BROWSER_STORAGE_INDEXED, name, bytes, length) == 0);
	free(bytes);
}

/* A first name of the disk that starts with prefix. */
struct first {
	const char *prefix;
	char *out;
};

/* Takes the smallest matching name. */
static int
first_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct first *first;

	(void)bytes;
	(void)length;
	first = context;
	if (space != BROWSER_STORAGE_INDEXED || strncmp(key, first->prefix, strlen(first->prefix)) != 0)
		return 0;
	if (first->out[0] == '\0' || strcmp(key, first->out) < 0)
		snprintf(first->out, WB_IDB_NAME_MAX, "%s", key);
	return 0;
}

/* Gives the smallest name of the disk that starts with prefix. */
static void
first_name(
	struct bench *bench,
	const char *prefix,
	char *out)
{
	struct first first;

	out[0] = '\0';
	first.prefix = prefix;
	first.out = out;
	CHECK(wb_crash_store_foreach(bench->disk, BROWSER_STORAGE_INDEXED, first_record, &first) == 0);
	CHECK(out[0] != '\0');
}

/*
 * Runs the store until the write of an M is in the backend, and holds it
 * there with the gate; 0 when none came.
 */
static int
hold_manifest_write(
	struct bench *bench)
{
	struct timespec wait;
	char log[2048];
	unsigned round;

	wait.tv_sec = 0;
	wait.tv_nsec = 20000000;
	for (round = 0; round < 50U; round++) {
		wb_crash_store_set_gate(bench->disk, 1);
		wb_idb_store_run(bench->store);
		(void)nanosleep(&wait, NULL);
		log_since(bench, log, sizeof(log));
		if (strstr(log, "Wb") != NULL)
			return 1;
		wb_crash_store_set_gate(bench->disk, 0);
		wb_storage_queue_flush(bench->queue);
	}
	return 0;
}

/* Releases the gate of the disk a while later, from a thread of its own. */
static void *
release_gate(
	void *context)
{
	struct timespec wait;

	wait.tv_sec = 0;
	wait.tv_nsec = 50000000;
	(void)nanosleep(&wait, NULL);
	wb_crash_store_set_gate(context, 0);
	return NULL;
}

/* The order of writes and removes of each operation of the table. */
static void
test_order(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	char log[512];
	enum wb_idb_result result;
	size_t base;

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);

	/* A new database: its values and leaf, M, then C. */
	log_mark(&bench);
	CHECK(create(&bench, site, "x", 0) == WB_IDB_OK);
	log_since(&bench, log, sizeof(log));
	CHECK(strcmp(log, "We Wd Wb Wc ") == 0);
	CHECK(wb_idb_site_count(site) == 1);
	CHECK(wb_idb_site_at(site, 0)->name.data[0] == 'x');
	CHECK(create(&bench, site, "x", 0) == WB_IDB_EXISTS);

	/* A delete: M, then C, then the rest. */
	log_mark(&bench);
	CHECK(remove_database(&bench, site, "x") == WB_IDB_OK);
	log_since(&bench, log, sizeof(log));
	CHECK(strncmp(log, "Xb Wc ", 6) == 0);
	CHECK(strstr(log, "Xd") != NULL && strstr(log, "Xe") != NULL);
	CHECK(wb_idb_site_count(site) == 0);
	CHECK(remove_database(&bench, site, "x") == WB_IDB_OK);

	/* A creation whose C fails: M is removed, C is not written again. */
	CHECK(create(&bench, site, "keep", 1) == WB_IDB_OK);
	base = wb_crash_store_attempts(bench.disk);
	log_mark(&bench);
	wb_crash_store_fail_at(bench.disk, base + 3, 1, EIO);
	CHECK(create(&bench, site, "x", 2) == WB_IDB_FAILED);
	advance(&bench, WB_IDB_SITE_AGAIN_MS);
	log_since(&bench, log, sizeof(log));
	CHECK(strncmp(log, "We Wd Wb Wc Xb ", 15) == 0);
	CHECK(strstr(log + 15, "Wc") == NULL);
	CHECK(wb_idb_site_count(site) == 1);

	/* A set-aside: C only, nothing removed. */
	database = open_database(&bench, site, "keep", &result);
	CHECK(result == WB_IDB_OK && database != NULL);
	log_mark(&bench);
	CHECK(wb_idb_site_set_aside(site, database) == WB_IDB_OK);
	log_since(&bench, log, sizeof(log));
	CHECK(strcmp(log, "Wc ") == 0);
	CHECK(bench.notes == 1);
	wb_idb_site_leave(site, database);
	settle(&bench);
	database = open_database(&bench, site, "keep", &result);
	CHECK(result == WB_IDB_OK && database == NULL);
	CHECK(count_records(&bench, "b-") == 1);

	/* A set-aside whose C fails: nothing is opened until it is written. */
	CHECK(create(&bench, site, "y", 3) == WB_IDB_OK);
	database = open_database(&bench, site, "y", &result);
	wb_crash_store_fail_always(bench.disk, EIO);
	CHECK(wb_idb_site_set_aside(site, database) == WB_IDB_STOPPED);
	wb_idb_site_leave(site, database);
	CHECK(create(&bench, site, "x", 4) == WB_IDB_STOPPED);
	advance(&bench, WB_IDB_SITE_AGAIN_MS);
	CHECK(create(&bench, site, "x", 4) == WB_IDB_STOPPED);
	wb_crash_store_fail_always(bench.disk, 0);
	advance(&bench, WB_IDB_SITE_AGAIN_MS);
	CHECK(create(&bench, site, "x", 4) == WB_IDB_OK);

	/* A listed database whose M is gone leaves the list and has none. */
	bench_restart(&bench, 0);
	site = open_site(&bench, SITE_A);
	CHECK(wb_idb_site_count(site) == 1);
	{
		char prefix[64];
		char name[WB_IDB_NAME_MAX];
		struct wb_idb_catalogue catalogue;
		struct wb_idb_name record;

		snprintf(prefix, sizeof(prefix), "c-%016llx-", (unsigned long long)site_hash(&bench, SITE_A));
		first_name(&bench, prefix, name);
		wb_idb_catalogue_init(&catalogue);
		CHECK(read_catalogue(&bench, name, &catalogue) != 0);
		memset(&record, 0, sizeof(record));
		record.kind = 'b';
		record.h = site_hash(&bench, SITE_A);
		record.k = catalogue.k;
		record.database = wb_idb_site_at(site, 0)->number;
		wb_idb_name_write(&record, name);
		wb_crash_store_take(bench.disk, BROWSER_STORAGE_INDEXED, name);
		wb_idb_catalogue_release(&catalogue);
	}
	bench_restart(&bench, 0);
	site = open_site(&bench, SITE_A);
	database = open_database(&bench, site, "x", &result);
	CHECK(result == WB_IDB_OK && database == NULL);
	CHECK(wb_idb_site_count(site) == 0);

	/* The list without it is written by and by. */
	log_mark(&bench);
	settle(&bench);
	log_since(&bench, log, sizeof(log));
	CHECK(strncmp(log, "Wc ", 3) == 0);
	bench_stop(&bench);
}

/* The content of the failure test before the operation: "keep" and "x". */
static void
prepare_operation(
	struct bench *bench)
{
	struct wb_idb_site *site;

	bench_start(bench, 0);
	site = open_site(bench, SITE_A);
	CHECK(create(bench, site, "keep", 10) == WB_IDB_OK);
	CHECK(create(bench, site, "x", 20) == WB_IDB_OK);
	bench_restart(bench, 0);
}

/* Carries out one operation; *between is set once its delete was answered OK. */
static enum wb_idb_result
run_operation(
	struct bench *bench,
	int operation,
	int *deleted)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	enum wb_idb_result result;

	*deleted = 0;
	site = NULL;
	result = wb_idb_site_open(bench->store, (const unsigned char *)SITE_A, strlen(SITE_A), &site);
	if (result != WB_IDB_OK)
		return result;
	if (operation == OP_CREATE)
		return create(bench, site, "y", 30);
	if (operation == OP_DELETE)
		return remove_database(bench, site, "x");
	if (operation == OP_RECREATE) {
		result = remove_database(bench, site, "x");
		if (result != WB_IDB_OK)
			return result;
		*deleted = wb_crash_store_stopped(bench->disk) == 0;
		return create(bench, site, "x", 40);
	}
	database = open_database(bench, site, "x", &result);
	if (database == NULL)
		return result == WB_IDB_OK ? WB_IDB_FAILED : result;
	result = wb_idb_site_set_aside(site, database);
	wb_idb_site_leave(site, database);
	return result;
}

/*
 * Create, delete, recreate and set aside with each failure at every change:
 * after a restart the site holds what was before or what is after, a delete or
 * a create answered OK stays.
 */
static void
test_failures_of_operations(void)
{
	struct bench bench;
	struct wb_buffer before;
	struct wb_buffer after;
	struct wb_buffer middle;
	struct wb_buffer seen;
	enum wb_idb_result result;
	size_t base;
	size_t at;
	size_t attempts;
	int operation;
	int kind;
	int stopped;
	int deleted;
	unsigned runs;
	unsigned failed;
	unsigned i;

	wb_buffer_init(&before);
	wb_buffer_init(&after);
	wb_buffer_init(&middle);
	wb_buffer_init(&seen);
	runs = 0;
	failed = test_failures;
	for (operation = 0; operation < OP_COUNT && test_failures == failed; operation++) {
		/* The states a run may end in, from one without failures. */
		prepare_operation(&bench);
		state(&bench, SITE_A, &before);
		bench_restart(&bench, 0);
		CHECK(run_operation(&bench, operation, &deleted) == WB_IDB_OK);
		bench_restart(&bench, 0);
		state(&bench, SITE_A, &after);
		CHECK(!same_bytes(&before, &after));
		bench_stop(&bench);
		prepare_operation(&bench);
		{
			struct wb_idb_site *site;

			site = open_site(&bench, SITE_A);
			CHECK(remove_database(&bench, site, "x") == WB_IDB_OK);
		}
		state(&bench, SITE_A, &middle);
		bench_stop(&bench);

		for (kind = FAIL_STOP; kind <= FAIL_PLACED_STOPPED && test_failures == failed; kind++) {
			for (at = 0; test_failures == failed; at++) {
				prepare_operation(&bench);

				/* A cut keeps only a part of what no write after it flushed. */
				wb_crash_store_cut_any(bench.disk, 1U << BROWSER_STORAGE_INDEXED, (uint64_t)at * 31U + (uint64_t)kind + 1U);
				base = wb_crash_store_attempts(bench.disk);
				if (kind == FAIL_STOP)
					wb_crash_store_stop_at(bench.disk, base + at);
				if (kind == FAIL_ONCE)
					wb_crash_store_fail_at(bench.disk, base + at, 1, EIO);
				if (kind == FAIL_LASTING)
					wb_crash_store_fail_at(bench.disk, base + at, 1000000U, EIO);
				if (kind == FAIL_PLACED || kind == FAIL_PLACED_STOPPED)
					wb_crash_store_fail_placed(bench.disk, base + at, EIO);
				result = run_operation(&bench, operation, &deleted);
				stopped = wb_crash_store_stopped(bench.disk);
				attempts = wb_crash_store_attempts(bench.disk);
				runs++;
				if (kind == FAIL_ONCE || kind == FAIL_LASTING || kind == FAIL_PLACED) {
					wb_crash_store_fail_at(bench.disk, 0, 0, 0);
					wb_crash_store_fail_placed(bench.disk, 0, 0);
					for (i = 0; i < 3U; i++)
						advance(&bench, WB_IDB_SITE_AGAIN_MS);
				}
				bench_restart(&bench, 1);
				state(&bench, SITE_A, &seen);
				CHECK(same_bytes(&seen, &before) || same_bytes(&seen, &after) || (operation == OP_RECREATE && same_bytes(&seen, &middle)));
				if (result == WB_IDB_OK && stopped == 0)
					CHECK(same_bytes(&seen, &after));
				if (deleted != 0)
					CHECK(!same_bytes(&seen, &before));

				/* The site still works, and what it takes stays. */
				{
					struct wb_idb_site *site;
					struct wb_idb_database *database;

					site = open_site(&bench, SITE_A);
					database = open_database(&bench, site, "keep", &result);
					CHECK(database != NULL);
					if (database != NULL) {
						CHECK(add_record(&bench, database, 9, LONG_LENGTH) == WB_IDB_OK);
						wb_idb_site_leave(site, database);
					}
					settle(&bench);
				}
				bench_stop(&bench);
				if (attempts <= base + at)
					break;
			}
		}
	}
	printf("failures of the operations of a site: %u runs\n", runs);
	wb_buffer_release(&before);
	wb_buffer_release(&after);
	wb_buffer_release(&middle);
	wb_buffer_release(&seen);
}

/* The remove of M "fails but happened": the name is refused until it is removed again, then there is none. */
static void
test_remove_placed(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_database *old;
	enum wb_idb_result result;
	size_t base;

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	old = open_database(&bench, site, "x", &result);
	CHECK(old != NULL);
	base = wb_crash_store_attempts(bench.disk);
	wb_crash_store_fail_placed(bench.disk, base, EIO);
	wb_crash_store_fail_at(bench.disk, base + 1, 1000000U, EIO);
	CHECK(remove_database(&bench, site, "x") == WB_IDB_FAILED);
	CHECK(count_records(&bench, "b-") == 0);
	CHECK(wb_idb_site_count(site) == 0);
	database = open_database(&bench, site, "x", &result);
	CHECK(result == WB_IDB_STOPPED && database == NULL);
	CHECK(create(&bench, site, "x", 2) == WB_IDB_STOPPED);

	/* No commit into the old database reaches a state a page sees. */
	if (old != NULL) {
		(void)add_record(&bench, old, 9, SHORT_LENGTH);
		wb_idb_site_leave(site, old);
	}
	wb_crash_store_fail_at(bench.disk, 0, 0, 0);
	wb_crash_store_fail_placed(bench.disk, 0, 0);
	advance(&bench, WB_IDB_SITE_AGAIN_MS);
	database = open_database(&bench, site, "x", &result);
	CHECK(result == WB_IDB_OK && database == NULL);
	bench_restart(&bench, 0);
	site = open_site(&bench, SITE_A);
	database = open_database(&bench, site, "x", &result);
	CHECK(result == WB_IDB_OK && database == NULL);

	/* The name is made again, under another number. */
	CHECK(create(&bench, site, "x", 3) == WB_IDB_OK);
	CHECK(wb_idb_site_at(site, 0)->number == 2);
	bench_stop(&bench);
}

/* M of a second database written and the engine stopped before C: that number goes, the other stays. */
static void
test_stop_before_catalogue(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_buffer before;
	struct wb_buffer after;
	size_t base;

	wb_buffer_init(&before);
	wb_buffer_init(&after);
	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "keep", 1) == WB_IDB_OK);
	state(&bench, SITE_A, &before);
	base = wb_crash_store_attempts(bench.disk);
	wb_crash_store_stop_at(bench.disk, base + 3);
	(void)create(&bench, site, "x", 2);
	bench_restart(&bench, 0);
	CHECK(count_records(&bench, "b-") == 2);
	state(&bench, SITE_A, &after);
	CHECK(same_bytes(&before, &after));
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "y", 3) == WB_IDB_OK);
	CHECK(count_records(&bench, "b-") == 2);
	CHECK(wb_idb_site_at(site, 1)->number == 3);
	bench_stop(&bench);
	wb_buffer_release(&before);
	wb_buffer_release(&after);
}

/* Two storage keys of one hash: breaking one's C or M leaves the other's records and content. */
static void
test_collision(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_buffer before;
	struct wb_buffer after;
	char c_a[WB_IDB_NAME_MAX];
	char c_b[WB_IDB_NAME_MAX];
	char b_a[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int record;
	int kind;

	wb_buffer_init(&before);
	wb_buffer_init(&after);
	snprintf(c_a, sizeof(c_a), "c-%016llx-0", (unsigned long long)COLLIDE_HASH);
	snprintf(c_b, sizeof(c_b), "c-%016llx-1", (unsigned long long)COLLIDE_HASH);
	for (record = 0; record < 2; record++) {
		for (kind = 0; kind < 3; kind++) {
			bench_start(&bench, 0);
			bench.forced_hash = COLLIDE_HASH;
			site = open_site(&bench, SITE_A);
			CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
			{
				struct wb_idb_catalogue catalogue;
				struct wb_idb_name name;

				wb_idb_catalogue_init(&catalogue);
				CHECK(read_catalogue(&bench, c_a, &catalogue) != 0);
				memset(&name, 0, sizeof(name));
				name.kind = 'b';
				name.h = COLLIDE_HASH;
				name.k = catalogue.k;
				name.database = 1;
				wb_idb_name_write(&name, b_a);
				wb_idb_catalogue_release(&catalogue);
			}
			site = open_site(&bench, SITE_B);
			CHECK(create(&bench, site, "x", 2) == WB_IDB_OK);
			CHECK(count_records(&bench, c_b) == 1);
			state(&bench, SITE_B, &before);
			bench_restart(&bench, 0);

			/* One of A's records goes wrong. */
			if (kind == 0)
				CHECK(wb_crash_store_read_fault(bench.disk, record == 0 ? c_a : b_a, EINVAL, 0) == 0);
			if (kind == 1)
				CHECK(wb_crash_store_read_fault(bench.disk, record == 0 ? c_a : b_a, EIO, 0) == 0);
			if (kind == 2)
				set_version(&bench, record == 0 ? c_a : b_a, 2);
			state(&bench, SITE_B, &after);
			CHECK(same_bytes(&before, &after));
			site = NULL;
			result = wb_idb_site_open(bench.store, (const unsigned char *)SITE_A, strlen(SITE_A), &site);
			if (record == 0 && kind == 0) {
				/* A damaged C is rebuilt from A's M. */
				CHECK(result == WB_IDB_OK);
				database = open_database(&bench, site, "x", &result);
				CHECK(database != NULL);
				wb_idb_site_leave(site, database);
			} else if (record == 0) {
				CHECK(result == WB_IDB_STOPPED);
			} else {
				CHECK(result == WB_IDB_OK);
				database = open_database(&bench, site, "x", &result);
				CHECK(database == NULL);
				CHECK(result == (kind == 0 ? WB_IDB_OK : WB_IDB_STOPPED));
			}
			CHECK(count_records(&bench, "b-") == 2);

			/* Without A's C, B's is found past the gap. */
			wb_crash_store_read_faults_clear(bench.disk);
			wb_crash_store_take(bench.disk, BROWSER_STORAGE_INDEXED, c_a);
			bench_restart(&bench, 0);
			state(&bench, SITE_B, &after);
			CHECK(same_bytes(&before, &after));
			bench_stop(&bench);
		}
	}
	wb_buffer_release(&before);
	wb_buffer_release(&after);
}

/* A database whose M and L are of a newer version is deleted, and its name made again. */
static void
test_remove_newer(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	enum wb_idb_result result;
	char name[WB_IDB_NAME_MAX];
	char prefix[64];

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	database = open_database(&bench, site, "x", &result);
	CHECK(add_record(&bench, database, 4, SHORT_LENGTH) == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	bench_restart(&bench, 0);
	snprintf(prefix, sizeof(prefix), "b-%016llx-", (unsigned long long)site_hash(&bench, SITE_A));
	first_name(&bench, prefix, name);
	set_version(&bench, name, 2);
	prefix[0] = 'a';
	first_name(&bench, prefix, name);
	set_version(&bench, name, 2);
	site = open_site(&bench, SITE_A);
	database = open_database(&bench, site, "x", &result);
	CHECK(result == WB_IDB_STOPPED && database == NULL);
	CHECK(remove_database(&bench, site, "x") == WB_IDB_OK);
	CHECK(create(&bench, site, "x", 2) == WB_IDB_OK);
	database = open_database(&bench, site, "x", &result);
	CHECK(database != NULL);
	wb_idb_site_leave(site, database);
	bench_stop(&bench);
}

/* The names a site lists, joined in their order. */
static void
listing(
	const struct wb_idb_site *site,
	char *out,
	size_t size)
{
	const struct wb_idb_catalogue_database *database;
	size_t i;
	size_t n;
	size_t used;

	used = 0;
	out[0] = '\0';
	for (i = 0; i < wb_idb_site_count(site); i++) {
		database = wb_idb_site_at(site, i);
		used += (size_t)snprintf(out + used, size - used, "%llu:", (unsigned long long)database->number);
		for (n = 0; n < database->name.length && used + 2U < size; n++)
			out[used++] = (char)database->name.data[n];
		out[used++] = ' ';
		out[used] = '\0';
	}
}

/* The pairs set aside in a C record, as "K2:1 K:2 ". */
static void
aside_listing(
	const struct wb_idb_catalogue *catalogue,
	char *out,
	size_t size)
{
	const struct wb_idb_catalogue_aside *aside;
	size_t i;
	size_t used;

	used = 0;
	out[0] = '\0';
	for (i = 0; i < catalogue->aside.count && used < size; i++) {
		aside = wb_vector_at(&catalogue->aside, i);
		used += (size_t)snprintf(out + used, size - used, "%s:%llu ", aside->k == catalogue->k ? "K" : "K2",
		    (unsigned long long)aside->number);
	}
}

/* Two catalogues of one storage key with different Ks: the newer one is used, the other's databases are aside. */
static void
test_two_keys_catalogues(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_catalogue first;
	struct wb_idb_catalogue second;
	struct wb_idb_catalogue written;
	char c0[WB_IDB_NAME_MAX];
	char c1[WB_IDB_NAME_MAX];
	char leaf[WB_IDB_NAME_MAX];
	char list[256];
	static const uint16_t z[] = { 'z' };
	int newer;
	size_t records;

	for (newer = 0; newer < 2; newer++) {
		bench_start(&bench, 0);
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "a", 1) == WB_IDB_OK);
		CHECK(create(&bench, site, "b", 2) == WB_IDB_OK);
		snprintf(c0, sizeof(c0), "c-%016llx-0", (unsigned long long)site_hash(&bench, SITE_A));
		snprintf(c1, sizeof(c1), "c-%016llx-1", (unsigned long long)site_hash(&bench, SITE_A));
		wb_idb_catalogue_init(&first);
		wb_idb_catalogue_init(&second);
		CHECK(read_catalogue(&bench, c0, &first) != 0);
		CHECK(wb_buffer_append(&second.site, first.site.data, first.site.length) == 0);
		second.k = first.k ^ 0x55U;
		second.made = newer != 0 ? first.made + 1U : first.made - 1U;
		second.next = 2;
		second.day = first.day;
		CHECK(wb_idb_catalogue_add(&second, 1, z, 1, 7) == 0);
		put_catalogue(&bench, c1, &second);

		/* z has a record, so that what sets it aside keeps it in the list. */
		snprintf(leaf, sizeof(leaf), "d-%016llx-%016llx-1-1", (unsigned long long)site_hash(&bench, SITE_A), (unsigned long long)second.k);
		CHECK(wb_crash_store_put(bench.disk, BROWSER_STORAGE_INDEXED, leaf, "z", 1) == 0);
		records = count_records(&bench, "d-") + count_records(&bench, "b-") + count_records(&bench, "e-");
		bench_restart(&bench, 0);
		site = open_site(&bench, SITE_A);
		listing(site, list, sizeof(list));
		CHECK(strcmp(list, newer != 0 ? "1:z " : "1:a 2:b ") == 0);
		settle(&bench);
		CHECK(records == count_records(&bench, "d-") + count_records(&bench, "b-") + count_records(&bench, "e-"));

		/* The other C goes once a write after that has succeeded. */
		CHECK(create(&bench, site, "n", 5) == WB_IDB_OK);
		wb_idb_catalogue_init(&written);
		if (newer != 0) {
			CHECK(count_records(&bench, c0) == 0);
			CHECK(read_catalogue(&bench, c1, &written) != 0);
			CHECK(written.k == second.k);
			aside_listing(&written, list, sizeof(list));
			CHECK(strcmp(list, "K2:1 K2:2 ") == 0);
		} else {
			CHECK(count_records(&bench, c1) == 0);
			CHECK(read_catalogue(&bench, c0, &written) != 0);
			CHECK(written.k == first.k);
			aside_listing(&written, list, sizeof(list));
			CHECK(strcmp(list, "K2:1 ") == 0);
		}
		wb_idb_catalogue_release(&first);
		wb_idb_catalogue_release(&second);
		wb_idb_catalogue_release(&written);
		bench_stop(&bench);
	}
}

/* Adds a database of an ASCII name to a catalogue. */
static void
add_entry(
	struct wb_idb_catalogue *catalogue,
	uint64_t number,
	const char *name)
{
	struct wb_units units;

	units_of(&units, name);
	CHECK(wb_idb_catalogue_add(catalogue, number, units.data, units.length, 100) == 0);
	wb_units_release(&units);
}

/*
 * Two catalogues with the same K and time that disagree on every point: the
 * larger next number, the later day, everything either set aside, a database
 * only one lists, one name under two numbers, one number under two names.
 */
static void
test_same_k_catalogues(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_catalogue read;
	struct wb_idb_catalogue first;
	struct wb_idb_catalogue second;
	struct wb_idb_catalogue written;
	struct wb_idb_name record;
	enum wb_idb_result result;
	char c0[WB_IDB_NAME_MAX];
	char c1[WB_IDB_NAME_MAX];
	char m7[WB_IDB_NAME_MAX];
	char list[256];
	size_t records;

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "a", 1) == WB_IDB_OK);
	CHECK(create(&bench, site, "b", 2) == WB_IDB_OK);
	CHECK(create(&bench, site, "c", 3) == WB_IDB_OK);
	CHECK(create(&bench, site, "d", 4) == WB_IDB_OK);
	snprintf(c0, sizeof(c0), "c-%016llx-0", (unsigned long long)site_hash(&bench, SITE_A));
	snprintf(c1, sizeof(c1), "c-%016llx-1", (unsigned long long)site_hash(&bench, SITE_A));
	wb_idb_catalogue_init(&read);
	wb_idb_catalogue_init(&first);
	wb_idb_catalogue_init(&second);
	CHECK(read_catalogue(&bench, c0, &read) != 0);
	CHECK(wb_buffer_append(&first.site, read.site.data, read.site.length) == 0);
	CHECK(wb_buffer_append(&second.site, read.site.data, read.site.length) == 0);
	first.k = second.k = read.k;
	first.made = second.made = read.made;
	first.next = 8;
	second.next = 9;
	first.day = read.day - 2U;
	second.day = read.day - 1U;
	add_entry(&first, 1, "a");
	add_entry(&first, 2, "b");
	add_entry(&first, 3, "old3");
	add_entry(&first, 4, "y4");
	add_entry(&first, 7, "m0");
	add_entry(&second, 3, "c");
	add_entry(&second, 4, "x4");
	add_entry(&second, 5, "only");
	add_entry(&second, 6, "b");
	add_entry(&second, 7, "m1");
	CHECK(wb_idb_catalogue_set_aside(&second, second.k, 1, 3, 0, 0) == 0);
	put_catalogue(&bench, c0, &first);
	put_catalogue(&bench, c1, &second);

	/* The M of number 7 cannot be read. */
	memset(&record, 0, sizeof(record));
	record.kind = 'b';
	record.h = site_hash(&bench, SITE_A);
	record.k = read.k;
	record.database = 7;
	wb_idb_name_write(&record, m7);
	CHECK(wb_crash_store_put(bench.disk, BROWSER_STORAGE_INDEXED, m7, "x", 1) == 0);
	records = count_records(&bench, "d-") + count_records(&bench, "b-") + count_records(&bench, "e-");
	bench_restart(&bench, 0);
	CHECK(wb_crash_store_read_fault(bench.disk, m7, EIO, 0) == 0);
	site = open_site(&bench, SITE_A);
	listing(site, list, sizeof(list));
	CHECK(strcmp(list, "3:c 5:only 6:b 7:m0 ") == 0);
	settle(&bench);
	wb_idb_catalogue_init(&written);
	CHECK(read_catalogue(&bench, c0, &written) != 0);
	CHECK(count_records(&bench, c1) == 0);
	CHECK(written.next == 9);
	CHECK(written.day == read.day);
	aside_listing(&written, list, sizeof(list));
	CHECK(strcmp(list, "K:1 K:2 K:4 ") == 0);
	CHECK(records == count_records(&bench, "d-") + count_records(&bench, "b-") + count_records(&bench, "e-"));
	database = open_database(&bench, site, "c", &result);
	CHECK(database != NULL);
	wb_idb_site_leave(site, database);
	database = open_database(&bench, site, "only", &result);
	CHECK(result == WB_IDB_OK && database == NULL);
	settle(&bench);
	bench_stop(&bench);
	wb_idb_catalogue_release(&read);
	wb_idb_catalogue_release(&first);
	wb_idb_catalogue_release(&second);
	wb_idb_catalogue_release(&written);
}

/* A leaf found damaged while the database is used: set aside, and the name opens empty. */
static void
test_damaged_leaf(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_database *fresh;
	struct wb_idb_tree view;
	struct wb_idb_seen seen;
	enum wb_idb_result result;
	const struct wb_idb_manifest_store *store;
	char name[WB_IDB_NAME_MAX];
	char prefix[64];
	size_t records;
	int present;

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	bench_restart(&bench, 0);
	site = open_site(&bench, SITE_A);
	snprintf(prefix, sizeof(prefix), "d-%016llx-", (unsigned long long)site_hash(&bench, SITE_A));
	first_name(&bench, prefix, name);
	database = open_database(&bench, site, "x", &result);
	CHECK(database != NULL);
	CHECK(wb_crash_store_read_fault(bench.disk, name, EINVAL, 0) == 0);
	store = wb_vector_at(&database->manifest.stores, 0);
	wb_idb_database_tree(database, NULL, store->id, WB_IDB_TREE_DATA, 0, &view);
	memset(&seen, 0, sizeof(seen));
	present = 0;
	CHECK(wb_idb_tree_step(&view, NULL, 0, 0, 1, &seen, &present) == WB_IDB_LOST);
	wb_idb_seen_release(&seen);
	records = count_records(&bench, "d-") + count_records(&bench, "b-") + count_records(&bench, "e-");
	CHECK(wb_idb_site_set_aside(site, database) == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	settle(&bench);
	fresh = open_database(&bench, site, "x", &result);
	CHECK(result == WB_IDB_OK && fresh == NULL);
	CHECK(create(&bench, site, "x", 2) == WB_IDB_OK);
	fresh = open_database(&bench, site, "x", &result);
	CHECK(fresh != NULL);
	wb_idb_site_leave(site, fresh);
	CHECK(count_records(&bench, "d-") + count_records(&bench, "b-") + count_records(&bench, "e-") == records + 3U);
	bench_stop(&bench);
}

/* The number of reads of the log since the mark. */
static size_t
reads_since(
	struct bench *bench)
{
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	char kind;
	unsigned space;
	size_t i;
	size_t reads;

	reads = 0;
	for (i = log_from; wb_crash_store_log_entry(bench->disk, i, &kind, &space, key, sizeof(key)) != 0; i++) {
		if (space == BROWSER_STORAGE_INDEXED && kind == 'R')
			reads++;
	}
	return reads;
}

/* Written, checkpointed, closed and opened again; while its M waits to be written again, no read. */
static void
test_reopen(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_database *again;
	struct wb_buffer before;
	struct wb_buffer after;
	enum wb_idb_result result;
	size_t base;
	uint32_t i;

	wb_buffer_init(&before);
	wb_buffer_init(&after);
	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	database = open_database(&bench, site, "x", &result);
	for (i = 4; i < 10U; i++)
		CHECK(add_record(&bench, database, i, LONG_LENGTH) == WB_IDB_OK);
	wb_idb_checkpoint_start(database);
	settle(&bench);
	content(database, &before);
	wb_idb_site_leave(site, database);
	settle(&bench);
	log_mark(&bench);
	database = open_database(&bench, site, "x", &result);
	CHECK(reads_since(&bench) != 0);
	content(database, &after);
	CHECK(same_bytes(&before, &after));

	/* A checkpoint whose M is told failed, after it was placed, waits to write it again. */
	CHECK(add_record(&bench, database, 10, SHORT_LENGTH) == WB_IDB_OK);
	base = wb_crash_store_attempts(bench.disk);
	wb_crash_store_fail_placed(bench.disk, base + 1, EIO);
	wb_crash_store_fail_at(bench.disk, base + 2, 1000000U, EIO);
	wb_idb_checkpoint_start(database);
	settle(&bench);
	CHECK(wb_idb_checkpoint_rewriting(database) == 1);
	wb_idb_site_leave(site, database);
	settle(&bench);
	log_mark(&bench);
	again = open_database(&bench, site, "x", &result);
	CHECK(again == database);
	CHECK(reads_since(&bench) == 0);
	wb_crash_store_fail_at(bench.disk, 0, 0, 0);
	wb_crash_store_fail_placed(bench.disk, 0, 0);
	wb_idb_site_leave(site, again);
	advance(&bench, 120000);
	log_mark(&bench);
	database = open_database(&bench, site, "x", &result);
	CHECK(reads_since(&bench) != 0);
	wb_idb_site_leave(site, database);
	bench_stop(&bench);
	wb_buffer_release(&before);
	wb_buffer_release(&after);
}

/* A store in memory only: the same operations, with no queue. */
static void
test_memory(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	enum wb_idb_result result;
	char list[256];

	bench_start(&bench, 1);
	CHECK(wb_idb_site_open(bench.store, (const unsigned char *)"3:view:7", 8, &site) == WB_IDB_OK);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	CHECK(create(&bench, site, "y", 2) == WB_IDB_OK);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_EXISTS);
	database = open_database(&bench, site, "x", &result);
	CHECK(database != NULL);
	CHECK(add_record(&bench, database, 4, LONG_LENGTH) == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	wb_idb_store_run(bench.store);
	database = open_database(&bench, site, "x", &result);
	CHECK(database != NULL && database->manifest.version == 1);
	CHECK(wb_idb_site_set_aside(site, database) == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	listing(site, list, sizeof(list));
	CHECK(strcmp(list, "2:y ") == 0);
	CHECK(remove_database(&bench, site, "y") == WB_IDB_OK);
	CHECK(wb_idb_site_count(site) == 0);
	CHECK(create(&bench, site, "y", 3) == WB_IDB_OK);
	CHECK(wb_idb_site_count(site) == 1);
	wb_idb_store_run(bench.store);
	CHECK(wb_idb_store_wait_ms(bench.store) == UINT32_MAX);
	bench_stop(&bench);
}

/* A delete on a full disk: the rest of the records goes first, and C is written at the second try. */
static void
test_full_disk(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	char log[512];
	size_t base;
	int twice;

	for (twice = 0; twice < 2; twice++) {
		bench_start(&bench, 0);
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
		base = wb_crash_store_attempts(bench.disk);
		log_mark(&bench);
		if (twice == 0) {
			wb_crash_store_fail_at(bench.disk, base + 1, 1, ENOSPC);
			CHECK(remove_database(&bench, site, "x") == WB_IDB_OK);
		} else {
			/* M goes, then every write of C fails. */
			wb_crash_store_fail_at(bench.disk, base + 1, 1000000U, ENOSPC);
			CHECK(remove_database(&bench, site, "x") == WB_IDB_FAILED);
		}
		log_since(&bench, log, sizeof(log));
		CHECK(strncmp(log, "Xb Wc X", 7) == 0);
		CHECK(strstr(log, "Xd") != NULL);
		wb_crash_store_fail_at(bench.disk, 0, 0, 0);
		advance(&bench, WB_IDB_SITE_AGAIN_MS);
		bench_restart(&bench, 0);
		site = open_site(&bench, SITE_A);
		CHECK(wb_idb_site_count(site) == 0);
		bench_stop(&bench);
	}
}

/* Commits records until a checkpoint of them would write leaves. */
static void
fill(
	struct bench *bench,
	struct wb_idb_database *database)
{
	uint32_t i;

	for (i = 4; i < 8U; i++)
		CHECK(add_record(bench, database, i, LONG_LENGTH) == WB_IDB_OK);
}

/*
 * A delete while a checkpoint's M is on its way, and while a change of version
 * writes the old M again: the deleted database never comes back, whatever the
 * power does.
 */
static void
test_remove_busy(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct answer answer;
	pthread_t thread;
	enum wb_idb_result result;
	char log[2048];
	char *m;
	size_t base;
	size_t at;
	size_t attempts;
	size_t offset;
	int upgrading;
	int mode;
	int stopped;
	uint32_t store;
	unsigned runs;

	/* A checkpoint's M held in the backend while the delete is asked. */
	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	database = open_database(&bench, site, "x", &result);
	fill(&bench, database);
	log_mark(&bench);
	wb_idb_checkpoint_start(database);
	CHECK(hold_manifest_write(&bench) == 1);
	wb_idb_site_leave(site, database);
	CHECK(pthread_create(&thread, NULL, release_gate, bench.disk) == 0);
	CHECK(remove_database(&bench, site, "x") == WB_IDB_OK);
	CHECK(pthread_join(thread, NULL) == 0);
	log_since(&bench, log, sizeof(log));
	m = strstr(log, "Wb");
	CHECK(m != NULL && strstr(m, "Xb") != NULL);
	CHECK(strstr(strstr(log, "Xb"), "Wb") == NULL);
	advance(&bench, 120000);
	bench_restart(&bench, 0);
	site = open_site(&bench, SITE_A);
	CHECK(wb_idb_site_count(site) == 0);
	database = open_database(&bench, site, "x", &result);
	CHECK(database == NULL);
	bench_stop(&bench);

	/* The same, and the old M of a change of version still to be written, the power going at every change. */
	runs = 0;
	offset = 0;
	for (mode = 0; mode < 3; mode++) {
		upgrading = mode == 2;
		for (at = 0; at < 1000U; at++) {
			bench_start(&bench, 0);
			site = open_site(&bench, SITE_A);
			CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
			database = open_database(&bench, site, "x", &result);
			fill(&bench, database);
			if (upgrading != 0) {
				/* The M of version 2 is placed and told failed: the old one has to be written again. */
				if (offset == 0) {
					char key[BROWSER_STORAGE_KEY_MAX + 1];
					char kind;
					unsigned space;
					size_t i;
					size_t mutation;

					log_mark(&bench);
					base = wb_crash_store_attempts(bench.disk);
					transaction = NULL;
					CHECK(wb_idb_upgrade_open(database, 2, &transaction) == WB_IDB_OK);
					CHECK(commit(&bench, transaction) == WB_IDB_OK);
					mutation = 0;
					for (i = log_from; wb_crash_store_log_entry(bench.disk, i, &kind, &space, key, sizeof(key)) != 0; i++) {
						if (kind != 'W' && kind != 'X')
							continue;
						if (kind == 'W' && key[0] == 'b')
							offset = mutation + 1U;
						mutation++;
					}
					CHECK(offset != 0);
					bench_stop(&bench);
					at--;
					continue;
				}
				base = wb_crash_store_attempts(bench.disk);
				wb_crash_store_fail_placed(bench.disk, base + offset - 1U, EIO);
				transaction = NULL;
				CHECK(wb_idb_upgrade_open(database, 2, &transaction) == WB_IDB_OK);
				store = 0;
				{
					struct wb_idb_store_shape shape;

					memset(&shape, 0, sizeof(shape));
					units_of(&shape.name, "t");
					wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
					CHECK(wb_idb_upgrade_store_new(transaction, &shape, &store) == WB_IDB_OK);
					wb_units_release(&shape.name);
				}
				memset(&answer, 0, sizeof(answer));
				wb_idb_transaction_commit(transaction, commit_done, &answer);
				settle(&bench);
				CHECK(answer.told == 1 && answer.result != WB_IDB_OK);
				CHECK(database->upgrade != NULL);
				wb_crash_store_fail_placed(bench.disk, 0, 0);
			}

			/*
			 * The power goes at the at-th change from here on; a checkpoint
			 * is about to be written (0), has its M in the backend (1), or
			 * the old M of a change of version waits to be written again (2).
			 */
			base = wb_crash_store_attempts(bench.disk);
			wb_crash_store_stop_at(bench.disk, base + at);
			if (mode != 2) {
				log_mark(&bench);
				wb_idb_checkpoint_start(database);
			}
			if (mode == 1)
				CHECK(hold_manifest_write(&bench) == 1);
			wb_idb_site_leave(site, database);
			log_mark(&bench);
			if (mode == 1)
				CHECK(pthread_create(&thread, NULL, release_gate, bench.disk) == 0);
			result = remove_database(&bench, site, "x");
			if (mode == 1)
				CHECK(pthread_join(thread, NULL) == 0);
			stopped = wb_crash_store_stopped(bench.disk);
			advance(&bench, WB_IDB_UPGRADE_AGAIN_MS);
			advance(&bench, 120000);
			attempts = wb_crash_store_attempts(bench.disk);
			runs++;

			/* No M of the deleted database is written after its remove. */
			log_since(&bench, log, sizeof(log));
			m = strstr(log, "Xb");
			CHECK(m != NULL && strstr(m, "Wb") == NULL);
			bench_restart(&bench, 0);
			site = open_site(&bench, SITE_A);
			database = open_database(&bench, site, "x", &result);
			if (stopped == 0)
				CHECK(database == NULL);
			/* Cut before the old M was written again, the new version may be what is there. */
			if (database != NULL) {
				CHECK(database->manifest.version == 1 || (upgrading != 0 && database->manifest.version == 2));
				CHECK(database->manifest.stores.count == database->manifest.version);
				wb_idb_site_leave(site, database);
			}
			bench_stop(&bench);
			if (attempts <= base + at)
				break;
		}
	}
	printf("delete of a busy database: %u runs\n", runs);
}

/* The fixed storage keys make their H and the name of their first C; other forms are refused. */
static void
test_samples(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	char line[512];
	char name[64];
	char origin[128];
	char top[128];
	char key[256];
	char hash[32];
	char first[64];
	char *ended;
	FILE *file;
	unsigned lines;
	size_t base;
	static const char *const refused[] = { "3:view:7", "", "https://a.example^https://b.example^file://", "null" };
	size_t i;

	file = fopen(test_sample_path, "r");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	lines = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (line[0] == '#' || line[0] == '\n')
			continue;
		CHECK(sscanf(line, "%63s %127s %127s %255s %31s %63s", name, origin, top, key, hash, first) == 6);
		lines++;
		CHECK(wb_storage_hash(key, strlen(key)) == strtoull(hash, &ended, 16));
		bench_start(&bench, 0);
		site = open_site(&bench, key);
		CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
		CHECK(count_records(&bench, first) == 1);
		bench_stop(&bench);
	}
	fclose(file);
	CHECK(lines == 5);

	/* Forms that are not stored: nothing is read or written. */
	bench_start(&bench, 0);
	base = wb_crash_store_attempts(bench.disk);
	for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
		site = NULL;
		CHECK(wb_idb_site_open(bench.store, (const unsigned char *)refused[i], strlen(refused[i]), &site) == WB_IDB_FAILED);
		CHECK(site == NULL);
	}
	CHECK(wb_crash_store_attempts(bench.disk) == base);
	bench_stop(&bench);
}

/* A new day writes C on open; a checkpoint that changes the bytes by 1 MiB writes it too. */
static void
test_day_and_used(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_catalogue catalogue;
	enum wb_idb_result result;
	char c0[WB_IDB_NAME_MAX];
	char log[512];
	uint32_t day;
	uint64_t used;
	uint32_t i;

	bench_start(&bench, 0);
	snprintf(c0, sizeof(c0), "c-%016llx-0", (unsigned long long)site_hash(&bench, SITE_A));
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	wb_idb_catalogue_init(&catalogue);
	CHECK(read_catalogue(&bench, c0, &catalogue) != 0);
	day = catalogue.day;
	used = wb_idb_site_at(site, 0)->used;
	/* The long value is one byte a character. */
	CHECK(used > LONG_LENGTH);

	/* The next day, opening writes it. */
	bench.days = 1;
	bench_restart(&bench, 0);
	log_mark(&bench);
	site = open_site(&bench, SITE_A);
	settle(&bench);
	log_since(&bench, log, sizeof(log));
	CHECK(strcmp(log, "Wc ") == 0);
	CHECK(read_catalogue(&bench, c0, &catalogue) != 0);
	CHECK(catalogue.day == day + 1U);

	/* A checkpoint of much data writes the bytes. */
	database = open_database(&bench, site, "x", &result);
	for (i = 4; i < 40U; i++)
		CHECK(add_record(&bench, database, i, LONG_LENGTH) == WB_IDB_OK);
	wb_idb_checkpoint_start(database);
	settle(&bench);
	wb_idb_site_leave(site, database);
	settle(&bench);
	CHECK(read_catalogue(&bench, c0, &catalogue) != 0);
	CHECK(wb_idb_site_at(site, 0)->used > used + 1048576U);
	{
		const struct wb_idb_catalogue_database *listed;

		listed = wb_vector_at(&catalogue.databases, 0);
		CHECK(listed->used == wb_idb_site_at(site, 0)->used);
	}
	wb_idb_catalogue_release(&catalogue);
	bench_stop(&bench);
}

#else

/* Carries out an operation on a fresh engine with the fail_at-th allocation failing. */
static enum wb_idb_result
alloc_operation(
	struct bench *bench,
	int operation)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_units units;
	enum wb_idb_result result;
	int present;

	site = NULL;
	result = wb_idb_site_open(bench->store, (const unsigned char *)SITE_A, strlen(SITE_A), &site);
	if (result != WB_IDB_OK)
		return result;
	if (operation == OP_CREATE)
		return create(bench, site, "y", 30);
	if (operation == OP_DELETE)
		return remove_database(bench, site, "x");
	if (operation == OP_RECREATE) {
		result = remove_database(bench, site, "x");
		if (result != WB_IDB_OK)
			return result;
		return create(bench, site, "x", 40);
	}
	units_of(&units, "x");
	database = NULL;
	present = 0;
	result = wb_idb_site_database(site, &units, &database, &present);
	wb_units_release(&units);
	if (database == NULL)
		return result == WB_IDB_OK ? WB_IDB_FAILED : result;
	result = wb_idb_site_set_aside(site, database);
	wb_idb_site_leave(site, database);
	return result;
}

/* Every allocation of an operation failing, one at a time: before or after, and nothing leaks. */
static void
test_alloc_failures(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_buffer before;
	struct wb_buffer after;
	struct wb_buffer middle;
	struct wb_buffer seen;
	enum wb_idb_result result;
	size_t fail_at;
	size_t calls;
	size_t live;
	int operation;
	unsigned given;
	unsigned done;
	unsigned points;
	unsigned failed;
	unsigned i;

	wb_buffer_init(&before);
	wb_buffer_init(&after);
	wb_buffer_init(&middle);
	wb_buffer_init(&seen);
	CHECK(wb_buffer_reserve(&before, 1048576U) == 0);
	CHECK(wb_buffer_reserve(&after, 1048576U) == 0);
	CHECK(wb_buffer_reserve(&middle, 1048576U) == 0);
	CHECK(wb_buffer_reserve(&seen, 1048576U) == 0);
	given = 0;
	done = 0;
	points = 0;
	failed = test_failures;
	for (operation = 0; operation < OP_COUNT && test_failures == failed; operation++) {
		bench_start(&bench, 0);
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "keep", 10) == WB_IDB_OK);
		CHECK(create(&bench, site, "x", 20) == WB_IDB_OK);
		bench_restart(&bench, 0);
		state(&bench, SITE_A, &before);
		bench_restart(&bench, 0);
		CHECK(alloc_operation(&bench, operation) == WB_IDB_OK);
		bench_restart(&bench, 0);
		state(&bench, SITE_A, &after);
		bench_stop(&bench);
		bench_start(&bench, 0);
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "keep", 10) == WB_IDB_OK);
		state(&bench, SITE_A, &middle);
		bench_stop(&bench);

		for (fail_at = 1; test_failures == failed; fail_at++) {
			live = alloc_live_now();
			bench_start(&bench, 0);
			site = open_site(&bench, SITE_A);
			CHECK(create(&bench, site, "keep", 10) == WB_IDB_OK);
			CHECK(create(&bench, site, "x", 20) == WB_IDB_OK);
			bench_restart(&bench, 0);
			alloc_arm(fail_at);
			result = alloc_operation(&bench, operation);
			settle(&bench);
			for (i = 0; i < 3U; i++)
				advance(&bench, WB_IDB_SITE_AGAIN_MS);
			calls = alloc_disarm();
			bench_restart(&bench, 0);
			state(&bench, SITE_A, &seen);
			if (result == WB_IDB_OK) {
				CHECK(same_bytes(&seen, &after));
				done++;
			} else {
				CHECK(calls >= fail_at);
				CHECK(same_bytes(&seen, &before) || same_bytes(&seen, &after) || (operation == OP_RECREATE && same_bytes(&seen, &middle)));
				given++;
			}
			bench_stop(&bench);
			CHECK(alloc_live_now() == live);
			if (calls < fail_at)
				break;
			points++;
		}
	}
	printf("operations of a site: %u allocation points, %u given up, %u done\n", points, given, done);
	wb_buffer_release(&before);
	wb_buffer_release(&after);
	wb_buffer_release(&middle);
	wb_buffer_release(&seen);
}

/* Tells whether this allocation is the one to fail. */
static int
alloc_take(void)
{
	int fail;

	fail = 0;
	pthread_mutex_lock(&alloc_lock);
	if (alloc_armed != 0 && alloc_paused == 0 && pthread_equal(pthread_self(), alloc_engine)) {
		alloc_calls++;
		if (alloc_calls == alloc_fail_at)
			fail = 1;
	}
	pthread_mutex_unlock(&alloc_lock);
	return fail;
}

/* Keeps a live pointer. */
static void
alloc_note(
	void *ptr)
{
	size_t i;

	if (ptr == NULL)
		return;
	pthread_mutex_lock(&alloc_lock);
	for (i = 0; i < ALLOC_LIVE_MAX; i++) {
		if (alloc_live[i] == NULL) {
			alloc_live[i] = ptr;
			alloc_live_count++;
			break;
		}
	}
	pthread_mutex_unlock(&alloc_lock);
}

/* Forgets a freed pointer. */
static void
alloc_forget(
	void *ptr)
{
	size_t i;

	if (ptr == NULL)
		return;
	pthread_mutex_lock(&alloc_lock);
	for (i = 0; i < ALLOC_LIVE_MAX; i++) {
		if (alloc_live[i] == ptr) {
			alloc_live[i] = NULL;
			alloc_live_count--;
			break;
		}
	}
	pthread_mutex_unlock(&alloc_lock);
}

/* The pointers alive now. */
static size_t
alloc_live_now(void)
{
	size_t count;

	pthread_mutex_lock(&alloc_lock);
	count = alloc_live_count;
	pthread_mutex_unlock(&alloc_lock);
	return count;
}

/* Starts counting the test thread's allocations; the fail_at-th fails (0: none). */
static void
alloc_arm(
	size_t fail_at)
{
	pthread_mutex_lock(&alloc_lock);
	alloc_engine = pthread_self();
	alloc_calls = 0;
	alloc_fail_at = fail_at;
	alloc_armed = 1;
	pthread_mutex_unlock(&alloc_lock);
}

/* Stops counting and gives the number counted. */
static size_t
alloc_disarm(void)
{
	size_t calls;

	pthread_mutex_lock(&alloc_lock);
	alloc_armed = 0;
	calls = alloc_calls;
	pthread_mutex_unlock(&alloc_lock);
	return calls;
}

void *
__wrap_malloc(
	size_t size)
{
	void *ptr;

	if (alloc_take() != 0)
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

	if (alloc_take() != 0)
		return NULL;
	ptr = __real_calloc(nmemb, size);
	alloc_note(ptr);
	return ptr;
}

void *
__wrap_realloc(
	void *ptr,
	size_t size)
{
	void *grown;

	if (alloc_take() != 0)
		return NULL;
	grown = __real_realloc(ptr, size);
	if (grown != NULL) {
		alloc_forget(ptr);
		alloc_note(grown);
	}
	return grown;
}

void
__wrap_free(
	void *ptr)
{
	alloc_forget(ptr);
	__real_free(ptr);
}
#endif
