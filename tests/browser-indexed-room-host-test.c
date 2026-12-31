/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the limits of IndexedDB: the room of a site and the budget of all
 * sites, the ledger of the sites not read, the refusal of a write that would
 * pass a limit and the checkpoint a full site asks for, over the crash store
 * behind the real queue and in memory only.  Every expected number is worked
 * out from the limits and from the lengths of the strings put, never taken
 * from what the code answered before.
 */

#include "storage/indexed-catalogue.h"
#include "storage/indexed-database.h"
#include "storage/indexed-io.h"
#include "storage/indexed-key.h"
#include "storage/indexed-ledger.h"
#include "storage/indexed-name.h"
#include "storage/indexed-room.h"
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

/* The storage keys of the tests. */
#define SITE_A		"https://a.example"
#define SITE_B		"https://b.example"
#define SITE_C		"https://c.example"
#define SITE_D		"https://d.example"

/* Long strings are kept in V records, short ones inside their leaf. */
#define LONG_LENGTH	40000U
#define SHORT_LENGTH	10U
#define SMALL_LENGTH	1000U
#define HUGE_LENGTH	1100000U

/*
 * A free space of 8,000,000 on an empty disk: all sites may take a fifth of
 * it, 1,600,000, and one site a quarter of that, 400,000.
 */
#define SMALL_FREE	UINT64_C(8000000)
#define SMALL_SITE	UINT64_C(400000)

#define GIB		(UINT64_C(1024) * 1024U * 1024U)
#define MIB		(UINT64_C(1024) * 1024U)

/* The indexes of the store that has many. */
#define INDEXES		20U

/* The most failures printed. */
#define PRINT_MAX	30U

/* The bench: the store of records, the queue and the sites. */
struct bench {
	struct wb_crash_store *disk;
	struct wb_storage_queue *queue;		/* NULL in memory only */
	struct wb_idb_store *store;
	uint64_t now_ms;
	uint64_t random;
	int memory;
};

/* The answer of one commit. */
struct answer {
	int told;
	enum wb_idb_result result;
};

/* The bytes and the number of the D, L and V records of one site. */
struct weight {
	char prefix_d[WB_IDB_NAME_MAX];
	char prefix_a[WB_IDB_NAME_MAX];
	char prefix_e[WB_IDB_NAME_MAX];
	uint64_t bytes;
	uint64_t count;
};

static unsigned test_checks;
static unsigned test_failures;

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

static size_t alloc_calls;
static size_t alloc_fail_at;
static int alloc_armed;
static int alloc_paused;	/* the test's own allocations are not the engine's */
static pthread_t alloc_engine;
static pthread_mutex_t alloc_lock = PTHREAD_MUTEX_INITIALIZER;

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
void __wrap_free(void *ptr);
static int alloc_take(void);
static void alloc_arm(size_t fail_at);
static size_t alloc_disarm(void);
static void test_alloc_first_open(void);
static void test_alloc_put(void);
static void test_alloc_commit(void);
static void test_alloc_unloaded(void);
#else
static void test_limits(void);
static void test_full_site(void);
static void test_open_given_back(void);
static void test_values_of_the_log(void);
static void test_clear_frees(void);
static void test_one_checkpoint(void);
static void test_held_down(void);
static void test_memory(void);
static void test_ledger(void);
static void build_full(struct bench *bench, struct wb_idb_database **database);
static uint32_t read_used(struct bench *bench, const char *key, uint64_t *used);
static void site_name(const char *key, char *out);
static void damage_record(struct bench *bench, const char *name);
static void set_version(struct bench *bench, const char *name, uint32_t version);
static enum wb_idb_result delete_record(struct bench *bench, struct wb_idb_database *database, uint32_t key);
static enum wb_idb_result clear_store(struct bench *bench, struct wb_idb_database *database);
static void check_weight(struct bench *bench, const char *key, const struct wb_idb_database *database);
static int weigh_record(void *context, unsigned space, const char *name, const unsigned char *bytes, size_t length);
static unsigned records_of(struct wb_idb_database *database);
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
static void bench_restart(struct bench *bench);
static void bench_stop(struct bench *bench);
static void flush(struct bench *bench);
static void settle(struct bench *bench);
static void advance(struct bench *bench, uint64_t ms);
static void commit_done(void *context, enum wb_idb_result result);
static enum wb_idb_result commit(struct bench *bench, struct wb_idb_transaction *transaction);
static void units_of(struct wb_units *units, const char *text);
static struct wb_idb_site *open_site(struct bench *bench, const char *key);
static struct wb_idb_database *make_database(struct bench *bench, struct wb_idb_site *site, const char *name, unsigned indexes);
static struct wb_idb_database *open_database(struct wb_idb_site *site, const char *name);
static struct wb_idb_transaction *open_write(struct wb_idb_database *database);
static enum wb_idb_result put_string(struct wb_idb_transaction *transaction, uint32_t key, size_t length);
static enum wb_idb_result add_committed(struct bench *bench, struct wb_idb_database *database, uint32_t key, size_t length);
static unsigned fill(struct bench *bench, struct wb_idb_transaction *transaction, uint32_t first, size_t length);

/*
 * Runs the tests of the build.
 */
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
	setvbuf(stdout, NULL, _IONBF, 0);

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_alloc_first_open();
	test_alloc_put();
	test_alloc_commit();
	test_alloc_unloaded();
#else
	test_limits();
	test_full_site();
	test_open_given_back();
	test_values_of_the_log();
	test_clear_frees();
	test_one_checkpoint();
	test_held_down();
	test_memory();
	test_ledger();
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

/* The hash of the engine. */
static uint64_t
bench_hash(
	void *context,
	const unsigned char *bytes,
	size_t length)
{
	(void)context;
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
	return UINT64_C(1790000000000) + bench->now_ms;
}

/* Nothing to wake: the test runs the store itself. */
static void
bench_wake(
	void *context)
{
	(void)context;
}

/* The lines of the console are not looked at. */
static void
bench_note(
	void *context,
	int what,
	const struct wb_buffer *site,
	const struct wb_units *name)
{
	(void)context;
	(void)what;
	(void)site;
	(void)name;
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

/* Starts the engine again over the same records; the free space set stays. */
static void
bench_restart(
	struct bench *bench)
{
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

/* Waits until the queue has done what it was given. */
static void
flush(
	struct bench *bench)
{
	if (bench->queue != NULL)
		wb_storage_queue_flush(bench->queue);
}

/* Runs the store until only what waits for a longer time is left. */
static void
settle(
	struct bench *bench)
{
	uint32_t wait;
	unsigned round;

	for (round = 0; round < 100000U; round++) {
		flush(bench);
		wb_idb_store_run(bench->store);
		flush(bench);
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

/*
 * Makes a database of a name with one store "s", which has indexes of the
 * whole value; the database is left open.
 */
static struct wb_idb_database *
make_database(
	struct bench *bench,
	struct wb_idb_site *site,
	const char *name,
	unsigned indexes)
{
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct wb_idb_store_shape shape;
	struct wb_idb_index_shape index;
	struct wb_units units;
	struct wb_units path;
	struct wb_buffer after;
	char index_name[16];
	enum wb_idb_result result;
	uint32_t store;
	uint32_t id;
	int finished;
	unsigned i;

	units_of(&units, name);
	database = NULL;
	CHECK(wb_idb_site_new(site, &units, &database) == WB_IDB_OK);
	wb_units_release(&units);
	if (database == NULL)
		return NULL;

	/* Its first change of version makes the store and its indexes. */
	transaction = NULL;
	CHECK(wb_idb_upgrade_open(database, 1, &transaction) == WB_IDB_OK);
	memset(&shape, 0, sizeof(shape));
	units_of(&shape.name, "s");
	shape.path.kind = WB_IDB_PATH_NONE;
	wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
	store = 0;
	CHECK(wb_idb_upgrade_store_new(transaction, &shape, &store) == WB_IDB_OK);
	wb_units_release(&shape.name);
	for (i = 0; i < indexes; i++) {
		memset(&index, 0, sizeof(index));
		snprintf(index_name, sizeof(index_name), "i%u", i);
		units_of(&index.name, index_name);
		units_of(&path, "");
		index.path.kind = WB_IDB_PATH_ONE;
		wb_vector_init(&index.path.strings, sizeof(struct wb_units));
		CHECK(wb_vector_push(&index.path.strings, &path) == 0);
		id = 0;
		CHECK(wb_idb_upgrade_index_new(transaction, store, &index, &id) == WB_IDB_OK);
		wb_buffer_init(&after);
		finished = 0;
		while (finished == 0) {
			result = wb_idb_upgrade_index_step(transaction, store, id, &after, &finished);
			CHECK(result == WB_IDB_OK);
			if (result != WB_IDB_OK)
				break;
		}
		wb_buffer_release(&after);
		wb_vector_release(&index.path.strings);
		wb_units_release(&path);
		wb_units_release(&index.name);
	}
	result = commit(bench, transaction);
	CHECK(result == WB_IDB_OK);
	CHECK(wb_idb_site_created(site, database, result) == WB_IDB_OK);
	if (bench->memory == 0)
		settle(bench);
	return database;
}

/* The database of a name, which must open. */
static struct wb_idb_database *
open_database(
	struct wb_idb_site *site,
	const char *name)
{
	struct wb_idb_database *database;
	struct wb_units units;
	int present;

	units_of(&units, name);
	database = NULL;
	present = 0;
	CHECK(wb_idb_site_database(site, &units, &database, &present) == WB_IDB_OK);
	wb_units_release(&units);
	CHECK(database != NULL);
	return database;
}

/* A transaction that writes, which must open. */
static struct wb_idb_transaction *
open_write(
	struct wb_idb_database *database)
{
	struct wb_idb_transaction *transaction;

	transaction = NULL;
	CHECK(wb_idb_transaction_open(database, 1, &transaction) == WB_IDB_OK);
	return transaction;
}

/* Puts into the first store a record of a number key whose value is a string of length units. */
static enum wb_idb_result
put_string(
	struct wb_idb_transaction *transaction,
	uint32_t key,
	size_t length)
{
	const struct wb_idb_manifest_store *store;
	struct wb_idb_key_writer key_writer;
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	struct wb_idb_item tag;
	struct wb_idb_put put;
	struct wb_buffer value;
	enum wb_idb_result result;
	uint16_t tag_unit;
	uint16_t *units;
	size_t i;

	store = wb_vector_at(&transaction->database->manifest.stores, 0);
	if (transaction->upgrade != NULL)
		return WB_IDB_FAILED;
	ALLOC_PAUSE();
	wb_idb_key_writer_begin(&key_writer);
	CHECK(wb_idb_key_writer_number(&key_writer, (double)key) == 0);
	CHECK(wb_idb_key_writer_end(&key_writer) == 0);
	units = malloc((length + 1U) * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)('a' + (i + key) % 26U);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	wb_buffer_init(&value);
	CHECK(wb_idb_value_begin(&writer, &value) == 0);
	tag_unit = 's';
	memset(&tag, 0, sizeof(tag));
	tag.type = WB_IDB_ITEM_STRING;
	tag.units = &tag_unit;
	tag.length = 1;
	CHECK(wb_idb_value_put(&writer, &tag) == 0);
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	ALLOC_RESUME();
	memset(&put, 0, sizeof(put));
	put.store = store->id;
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

/* Commits one more record. */
static enum wb_idb_result
add_committed(
	struct bench *bench,
	struct wb_idb_database *database,
	uint32_t key,
	size_t length)
{
	struct wb_idb_transaction *transaction;
	enum wb_idb_result result;

	transaction = open_write(database);
	if (transaction == NULL)
		return WB_IDB_FAILED;
	result = put_string(transaction, key, length);
	if (result != WB_IDB_OK) {
		wb_idb_transaction_abort(transaction);
		return result;
	}
	return commit(bench, transaction);
}

/*
 * Puts records of one length from the key first until one is refused.  The
 * refused one writes nothing: the number of changes of the disk stays.  Gives
 * the number of records taken.
 */
static unsigned
fill(
	struct bench *bench,
	struct wb_idb_transaction *transaction,
	uint32_t first,
	size_t length)
{
	enum wb_idb_result result;
	size_t before;
	unsigned taken;

	before = 0;
	for (taken = 0; taken < 10000U; taken++) {
		flush(bench);
		if (bench->disk != NULL)
			before = wb_crash_store_attempts(bench->disk);
		result = put_string(transaction, first + taken, length);
		if (result == WB_IDB_OK)
			continue;
		CHECK(result == WB_IDB_FULL);
		flush(bench);
		if (bench->disk != NULL)
			CHECK(wb_crash_store_attempts(bench->disk) == before);
		return taken;
	}
	CHECK(0);
	return taken;
}

#ifndef INDEXED_TEST_ALLOC_HOOK

/* The limits decided from the free space and from what is kept. */
static void
test_limits(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	uint64_t used;
	uint64_t all;
	unsigned variant;

	/* An empty disk: 100 GB free, no answer and a failed answer give 4 GiB and 1 GiB. */
	for (variant = 0; variant < 3U; variant++) {
		bench_start(&bench, 0);
		if (variant == 0)
			wb_crash_store_set_space(bench.disk, UINT64_C(100000000000), 0);
		if (variant == 2)
			wb_crash_store_set_space(bench.disk, UINT64_C(1), EIO);
		site = open_site(&bench, SITE_A);
		database = make_database(&bench, site, "x", 0);
		CHECK(database->room->budget->limit == 4U * GIB);
		CHECK(database->room->limit == GIB);
		CHECK(database->room->budget->held_down == 0);
		bench_stop(&bench);
	}

	/* 4 GB free and what is kept: a fifth of their sum, a quarter of it a site. */
	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "x", 0);
	CHECK(add_committed(&bench, database, 1, HUGE_LENGTH) == WB_IDB_OK);
	CHECK(read_used(&bench, SITE_A, &used) == 1);
	CHECK(used >= HUGE_LENGTH);
	wb_crash_store_set_space(bench.disk, UINT64_C(4000000000), 0);
	bench_restart(&bench);
	site = open_site(&bench, SITE_A);
	database = open_database(site, "x");
	all = (UINT64_C(4000000000) + used) / 5U;
	CHECK(database->room->budget->limit == all);
	CHECK(database->room->limit == all / 4U);
	CHECK(database->room->budget->held_down == 0);
	bench_stop(&bench);
}

/* A full site refuses long values, short ones and values of many index keys, and goes on. */
static void
test_full_site(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	size_t length;
	unsigned indexes;
	unsigned taken;
	unsigned least;
	unsigned most;
	unsigned variant;

	for (variant = 0; variant < 3U; variant++) {
		/*
		 * 400,000 bytes: at most 9 strings of 40,000 units; 1,000-unit strings
		 * take between 1,000 and 1,400 each; with 20 indexes of the whole
		 * value, 21 times that, each index key at most 3 bytes a unit.
		 */
		indexes = 0;
		length = LONG_LENGTH;
		least = 9;
		most = 9;
		if (variant == 1) {
			length = SMALL_LENGTH;
			least = 285;
			most = 399;
		}
		if (variant == 2) {
			indexes = INDEXES;
			length = SMALL_LENGTH;
			least = 6;
			most = 19;
		}
		bench_start(&bench, 0);
		wb_crash_store_set_space(bench.disk, SMALL_FREE, 0);
		site = open_site(&bench, SITE_A);
		database = make_database(&bench, site, "x", indexes);
		CHECK(database->room->limit == SMALL_SITE);
		transaction = open_write(database);
		taken = fill(&bench, transaction, 1, length);
		CHECK(taken >= least);
		CHECK(taken <= most);
		CHECK(database->room->open + database->room->settled <= database->room->limit);
		CHECK(database->room->budget->short_by == 0);

		/* The transaction holds what it held, and commits it. */
		CHECK(commit(&bench, transaction) == WB_IDB_OK);
		CHECK(database->room->open == 0);
		CHECK(records_of(database) == taken);
		bench_restart(&bench);
		site = open_site(&bench, SITE_A);
		database = open_database(site, "x");
		CHECK(records_of(database) == taken);
		bench_stop(&bench);
	}
}

/* What a transaction counted comes back when it ends in any way. */
static void
test_open_given_back(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	uint64_t settled;
	size_t base;
	uint32_t key;
	unsigned variant;

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "x", 0);
	CHECK(add_committed(&bench, database, 1, LONG_LENGTH) == WB_IDB_OK);
	check_weight(&bench, SITE_A, database);
	key = 2;

	/* An abort. */
	settled = database->room->settled;
	transaction = open_write(database);
	CHECK(put_string(transaction, key++, LONG_LENGTH) == WB_IDB_OK);
	CHECK(put_string(transaction, key++, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(database->room->open >= LONG_LENGTH);
	wb_idb_transaction_abort(transaction);
	settle(&bench);
	CHECK(database->room->open == 0);
	CHECK(database->room->settled == settled);

	/* A commit whose log write fails, and one whose log is placed and told failed. */
	for (variant = 0; variant < 2U; variant++) {
		transaction = open_write(database);
		CHECK(put_string(transaction, key++, LONG_LENGTH) == WB_IDB_OK);
		flush(&bench);
		base = wb_crash_store_attempts(bench.disk);
		if (variant == 0)
			wb_crash_store_fail_at(bench.disk, base, 1, EIO);
		else
			wb_crash_store_fail_placed(bench.disk, base, EIO);
		CHECK(commit(&bench, transaction) != WB_IDB_OK);
		wb_crash_store_fail_at(bench.disk, 0, 0, 0);
		wb_crash_store_fail_placed(bench.disk, 0, 0);

		/*
		 * A record that may be on the disk keeps its bytes counted until
		 * the next commit takes its number and removes its values.
		 */
		CHECK(add_committed(&bench, database, key++, SHORT_LENGTH) == WB_IDB_OK);
		settle(&bench);
		CHECK(database->room->open == 0);
		check_weight(&bench, SITE_A, database);
	}

	/* Left and opened again, then a start over the same records. */
	wb_idb_site_leave(site, database);
	settle(&bench);
	database = open_database(site, "x");
	CHECK(database->room->open == 0);
	check_weight(&bench, SITE_A, database);
	bench_restart(&bench);
	site = open_site(&bench, SITE_A);
	database = open_database(site, "x");
	CHECK(database->room->open == 0);
	check_weight(&bench, SITE_A, database);
	bench_stop(&bench);
}

/* The long values only the log names are counted before, during and after a checkpoint. */
static void
test_values_of_the_log(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	uint64_t generation;
	unsigned round;
	uint32_t key;

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "x", 0);
	generation = database->manifest.generation;

	/* 64 commits make the log long enough for a checkpoint once quiet. */
	for (key = 1; key <= 64U; key++) {
		CHECK(add_committed(&bench, database, key, LONG_LENGTH) == WB_IDB_OK);
		CHECK(wb_idb_database_used(database) >= (uint64_t)key * LONG_LENGTH);
		CHECK(database->room->settled >= (uint64_t)key * LONG_LENGTH);
	}
	CHECK(database->manifest.generation == generation);
	check_weight(&bench, SITE_A, database);

	/* The checkpoint, held in the backend. */
	wb_crash_store_set_gate(bench.disk, 1);
	bench.now_ms += 5000U;
	wb_idb_store_run(bench.store);
	CHECK(database->checkpoint != NULL);
	CHECK(wb_idb_database_used(database) >= 64U * (uint64_t)LONG_LENGTH);
	CHECK(database->room->settled >= 64U * (uint64_t)LONG_LENGTH);
	wb_crash_store_set_gate(bench.disk, 0);
	for (round = 0; round < 100U && database->checkpoint != NULL; round++)
		settle(&bench);
	CHECK(database->checkpoint == NULL);
	CHECK(database->manifest.generation != generation);
	CHECK(wb_idb_database_used(database) >= 64U * (uint64_t)LONG_LENGTH);
	CHECK(database->room->settled >= 64U * (uint64_t)LONG_LENGTH);
	check_weight(&bench, SITE_A, database);
	bench_stop(&bench);
}

/* A full site over a small limit, committed: room->limit is 400,000. */
static void
build_full(
	struct bench *bench,
	struct wb_idb_database **database)
{
	struct wb_idb_site *site;
	struct wb_idb_transaction *transaction;

	bench_start(bench, 0);
	wb_crash_store_set_space(bench->disk, SMALL_FREE, 0);
	site = open_site(bench, SITE_A);
	*database = make_database(bench, site, "x", 0);
	transaction = open_write(*database);
	CHECK(fill(bench, transaction, 1, LONG_LENGTH) == 9);
	CHECK(commit(bench, transaction) == WB_IDB_OK);
}

/* A clear of a full site makes room at once, though the log is short. */
static void
test_clear_frees(void)
{
	struct bench bench;
	struct wb_idb_database *database;
	uint64_t generation;

	build_full(&bench, &database);
	generation = database->manifest.generation;
	CHECK(clear_store(&bench, database) == WB_IDB_OK);
	settle(&bench);
	CHECK(database->manifest.generation != generation);
	CHECK(database->room->settled < SMALL_SITE / 4U);
	CHECK(add_committed(&bench, database, 100, LONG_LENGTH) == WB_IDB_OK);
	bench_stop(&bench);
}

/* Puts refused over and over do not keep checkpointing. */
static void
test_one_checkpoint(void)
{
	struct bench bench;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	uint64_t generation;
	unsigned i;

	build_full(&bench, &database);
	generation = database->manifest.generation;
	for (i = 0; i < 1000U; i++) {
		transaction = open_write(database);
		CHECK(put_string(transaction, 100, LONG_LENGTH) == WB_IDB_FULL);
		wb_idb_transaction_abort(transaction);
		settle(&bench);
	}
	CHECK(database->manifest.generation <= generation + 1U);
	CHECK(database->room->open == 0);
	bench_stop(&bench);
}

/* A start with less free space than what is kept: every site opens, only growing writes are refused. */
static void
test_held_down(void)
{
	static const char *const keys[] = { SITE_A, SITE_B, SITE_C };
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	uint64_t used;
	uint64_t total;
	unsigned i;

	/* Three sites of two long values each, a little over 2,200,000 bytes. */
	bench_start(&bench, 0);
	total = 0;
	for (i = 0; i < 3U; i++) {
		site = open_site(&bench, keys[i]);
		database = make_database(&bench, site, "x", 0);
		CHECK(add_committed(&bench, database, 1, HUGE_LENGTH) == WB_IDB_OK);
		CHECK(add_committed(&bench, database, 2, HUGE_LENGTH) == WB_IDB_OK);
		CHECK(read_used(&bench, keys[i], &used) == 1);
		CHECK(used >= 2U * HUGE_LENGTH);
		total += used;
	}

	/* No free space: all sites together may take what they have, a fifth of it being less. */
	wb_crash_store_set_space(bench.disk, 0, 0);
	bench_restart(&bench);
	for (i = 0; i < 3U; i++) {
		site = open_site(&bench, keys[i]);
		database = open_database(site, "x");
		CHECK(database->room->budget->held_down == 1);
		CHECK(database->room->budget->limit == total);
		CHECK(database->room->limit >= 2U * HUGE_LENGTH);
		CHECK(records_of(database) == 2);
		transaction = open_write(database);
		CHECK(put_string(transaction, 3, SHORT_LENGTH) == WB_IDB_FULL);
		wb_idb_transaction_abort(transaction);
		CHECK(delete_record(&bench, database, 2) == WB_IDB_OK);
		CHECK(records_of(database) == 1);
	}

	/* What was removed leaves room to write again. */
	site = open_site(&bench, SITE_A);
	database = open_database(site, "x");
	CHECK(clear_store(&bench, database) == WB_IDB_OK);
	settle(&bench);
	CHECK(add_committed(&bench, database, 3, LONG_LENGTH) == WB_IDB_OK);
	bench_stop(&bench);
}

/* In memory only a site takes 64 MiB, and a clear gives it back. */
static void
test_memory(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	unsigned taken;

	bench_start(&bench, 1);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "x", 0);
	CHECK(database->room->limit == 64U * MIB);

	/* 67 strings of 1,000,000 units are more than 64 MiB; 60 are less. */
	transaction = open_write(database);
	taken = fill(&bench, transaction, 1, 1000000U);
	CHECK(taken >= 60U);
	CHECK(taken <= 67U);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(database->room->open == 0);
	CHECK(database->room->settled >= (uint64_t)taken * 1000000U);
	CHECK(database->room->settled <= 64U * MIB);
	transaction = open_write(database);
	CHECK(put_string(transaction, 1000, 4000000U) == WB_IDB_FULL);
	wb_idb_transaction_abort(transaction);
	CHECK(clear_store(&bench, database) == WB_IDB_OK);
	CHECK(database->room->settled < MIB);
	CHECK(add_committed(&bench, database, 1000, 4000000U) == WB_IDB_OK);
	bench_stop(&bench);
}

/* The ledger counts only the catalogues that read well, and writes nothing. */
static void
test_ledger(void)
{
	static const char *const keys[] = { SITE_A, SITE_B, SITE_C, SITE_D };
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_ledger ledger;
	struct wb_idb_io_calls calls;
	struct wb_idb_io *io;
	const struct wb_idb_ledger_site *row;
	char name[WB_IDB_NAME_MAX];
	uint64_t used;
	size_t base;
	unsigned i;

	bench_start(&bench, 0);
	for (i = 0; i < 4U; i++) {
		site = open_site(&bench, keys[i]);
		database = make_database(&bench, site, "x", 0);
		CHECK(add_committed(&bench, database, 1, HUGE_LENGTH) == WB_IDB_OK);
	}
	CHECK(read_used(&bench, SITE_A, &used) == 1);
	CHECK(used >= HUGE_LENGTH);
	bench_engine_stop(&bench);
	wb_crash_store_reset_controls(bench.disk);

	/* B's is damaged, C's is of a newer version, D's cannot be read. */
	site_name(SITE_B, name);
	damage_record(&bench, name);
	site_name(SITE_C, name);
	set_version(&bench, name, 2);
	site_name(SITE_D, name);
	CHECK(wb_crash_store_read_fault(bench.disk, name, EIO, 0) == 0);

	CHECK(wb_storage_queue_open(wb_crash_store_calls(), bench.disk, &bench.queue) == 0);
	memset(&calls, 0, sizeof(calls));
	calls.context = &bench;
	calls.hash = bench_hash;
	calls.random = bench_random;
	calls.now_ms = bench_now;
	calls.wall_ms = bench_wall;
	calls.wake = bench_wake;
	calls.note = bench_note;
	io = NULL;
	CHECK(wb_idb_io_open(bench.queue, &calls, &io) == WB_IDB_OK);
	base = wb_crash_store_attempts(bench.disk);
	memset(&ledger, 0, sizeof(ledger));
	CHECK(wb_idb_ledger_read(io, &ledger) == WB_IDB_OK);
	CHECK(ledger.sites.count == 1);
	CHECK(ledger.used == used);
	if (ledger.sites.count == 1) {
		row = wb_vector_at(&ledger.sites, 0);
		CHECK(row->used == used);
		CHECK(row->key.length == strlen(SITE_A));
	}
	flush(&bench);
	CHECK(wb_crash_store_attempts(bench.disk) == base);

	/* The rows of a key go with their bytes. */
	wb_idb_ledger_take(&ledger, (const unsigned char *)SITE_A, strlen(SITE_A));
	CHECK(ledger.sites.count == 0);
	CHECK(ledger.used == 0);
	wb_idb_ledger_release(&ledger);
	wb_idb_io_close(io);
	wb_storage_queue_close(bench.queue);
	bench.queue = NULL;
	wb_crash_store_destroy(bench.disk);
}

/* The bytes the catalogue of a storage key lists; 1 when it was read. */
static uint32_t
read_used(
	struct bench *bench,
	const char *key,
	uint64_t *used)
{
	const struct wb_idb_catalogue_database *listed;
	struct wb_idb_catalogue catalogue;
	char name[WB_IDB_NAME_MAX];
	unsigned char *bytes;
	size_t length;
	size_t i;
	int found;

	*used = 0;
	site_name(key, name);
	found = 0;
	flush(bench);
	CHECK(wb_crash_store_get(bench->disk, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
	if (found == 0)
		return 0;
	wb_idb_catalogue_init(&catalogue);
	CHECK(wb_idb_catalogue_read(bytes, length, &catalogue) == 0);
	free(bytes);
	for (i = 0; i < catalogue.databases.count; i++) {
		listed = wb_vector_at(&catalogue.databases, i);
		*used += listed->used;
	}
	wb_idb_catalogue_release(&catalogue);
	return 1;
}

/* The name of the C of a storage key, its first. */
static void
site_name(
	const char *key,
	char *out)
{
	snprintf(out, WB_IDB_NAME_MAX, "c-%016llx-0", (unsigned long long)wb_storage_hash((const unsigned char *)key, strlen(key)));
}

/* Changes one byte of a record in the middle. */
static void
damage_record(
	struct bench *bench,
	const char *name)
{
	unsigned char *bytes;
	size_t length;
	int found;

	found = 0;
	CHECK(wb_crash_store_get(bench->disk, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
	CHECK(found == 1);
	if (found == 0)
		return;
	bytes[length / 2U] ^= 0x55U;
	CHECK(wb_crash_store_put(bench->disk, BROWSER_STORAGE_INDEXED, name, bytes, length) == 0);
	free(bytes);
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

/* Commits the delete of one record. */
static enum wb_idb_result
delete_record(
	struct bench *bench,
	struct wb_idb_database *database,
	uint32_t key)
{
	const struct wb_idb_manifest_store *store;
	struct wb_idb_transaction *transaction;
	struct wb_idb_key_writer writer;
	struct wb_idb_range range;
	enum wb_idb_result result;

	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_number(&writer, (double)key) == 0);
	CHECK(wb_idb_key_writer_end(&writer) == 0);
	memset(&range, 0, sizeof(range));
	range.lower = writer.key.data;
	range.lower_length = writer.key.length;
	range.lower_including = 1;
	range.upper = writer.key.data;
	range.upper_length = writer.key.length;
	range.upper_including = 1;
	store = wb_vector_at(&database->manifest.stores, 0);
	transaction = open_write(database);
	result = wb_idb_transaction_delete(transaction, store->id, &range);
	wb_idb_key_writer_release(&writer);
	CHECK(result == WB_IDB_OK);
	return commit(bench, transaction);
}

/* Commits the clear of the first store. */
static enum wb_idb_result
clear_store(
	struct bench *bench,
	struct wb_idb_database *database)
{
	const struct wb_idb_manifest_store *store;
	struct wb_idb_transaction *transaction;

	store = wb_vector_at(&database->manifest.stores, 0);
	transaction = open_write(database);
	CHECK(wb_idb_transaction_clear(transaction, store->id) == WB_IDB_OK);
	return commit(bench, transaction);
}

/*
 * The settled bytes of a site of one database agree with its D, L and V
 * records within what their heads add.
 */
static void
check_weight(
	struct bench *bench,
	const char *key,
	const struct wb_idb_database *database)
{
	struct weight weight;
	uint64_t h;
	uint64_t settled;
	uint64_t margin;

	h = wb_storage_hash((const unsigned char *)key, strlen(key));
	memset(&weight, 0, sizeof(weight));
	snprintf(weight.prefix_d, sizeof(weight.prefix_d), "d-%016llx-", (unsigned long long)h);
	snprintf(weight.prefix_a, sizeof(weight.prefix_a), "a-%016llx-", (unsigned long long)h);
	snprintf(weight.prefix_e, sizeof(weight.prefix_e), "e-%016llx-", (unsigned long long)h);
	flush(bench);
	CHECK(wb_crash_store_foreach(bench->disk, BROWSER_STORAGE_INDEXED, weigh_record, &weight) == 0);
	settled = database->room->settled;
	margin = 256U * weight.count + 1024U;
	CHECK(settled + margin >= weight.bytes);
	CHECK(settled <= weight.bytes + margin);
}

/* Adds one record of the site to its weight. */
static int
weigh_record(
	void *context,
	unsigned space,
	const char *name,
	const unsigned char *bytes,
	size_t length)
{
	struct weight *weight;

	(void)bytes;
	weight = context;
	if (space != BROWSER_STORAGE_INDEXED)
		return 0;
	if (strncmp(name, weight->prefix_d, strlen(weight->prefix_d)) != 0 &&
	    strncmp(name, weight->prefix_a, strlen(weight->prefix_a)) != 0 &&
	    strncmp(name, weight->prefix_e, strlen(weight->prefix_e)) != 0)
		return 0;
	weight->bytes += length;
	weight->count++;
	return 0;
}

/* The records of the first store. */
static unsigned
records_of(
	struct wb_idb_database *database)
{
	const struct wb_idb_manifest_store *store;
	struct wb_idb_tree view;
	struct wb_idb_seen seen;
	enum wb_idb_result result;
	unsigned count;
	int present;

	store = wb_vector_at(&database->manifest.stores, 0);
	wb_idb_database_tree(database, NULL, store->id, WB_IDB_TREE_DATA, 0, &view);
	memset(&seen, 0, sizeof(seen));
	present = 0;
	count = 0;
	result = wb_idb_tree_step(&view, NULL, 0, 0, 1, &seen, &present);
	while (result == WB_IDB_OK && present != 0) {
		count++;
		result = wb_idb_tree_step(&view, seen.key.data, seen.key.length, 0, 0, &seen, &present);
	}
	CHECK(result == WB_IDB_OK);
	wb_idb_seen_release(&seen);
	return count;
}

#else

/* Allocations of the first open of a disk that fail: nothing is written. */
static void
test_alloc_first_open(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	enum wb_idb_result result;
	size_t fail_at;
	size_t calls;
	size_t base;
	unsigned given;

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "x", 0);
	CHECK(add_committed(&bench, database, 1, LONG_LENGTH) == WB_IDB_OK);
	site = open_site(&bench, SITE_B);
	database = make_database(&bench, site, "x", 0);
	CHECK(add_committed(&bench, database, 1, LONG_LENGTH) == WB_IDB_OK);
	given = 0;
	for (fail_at = 1; fail_at < 10000U && test_failures == 0; fail_at++) {
		bench_restart(&bench);
		base = wb_crash_store_attempts(bench.disk);
		site = NULL;
		alloc_arm(fail_at);
		result = wb_idb_site_open(bench.store, (const unsigned char *)SITE_A, strlen(SITE_A), &site);
		calls = alloc_disarm();
		flush(&bench);
		if (result != WB_IDB_OK) {
			given++;
			CHECK(wb_crash_store_attempts(bench.disk) == base);
		}

		/* A later open succeeds and counts both sites. */
		site = open_site(&bench, SITE_A);
		database = open_database(site, "x");
		CHECK(database->room->open == 0);
		CHECK(database->room->budget->used >= 2U * (uint64_t)LONG_LENGTH / 2U);
		if (calls < fail_at)
			break;
	}
	CHECK(given > 0);
	printf("first open: %zu allocations, %u given up\n", fail_at, given);
	bench_stop(&bench);
}

/* Allocations of a put that fail: nothing is written and nothing stays counted. */
static void
test_alloc_put(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	enum wb_idb_result result;
	size_t fail_at;
	size_t calls;
	size_t base;
	unsigned given;

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "x", 0);
	given = 0;
	for (fail_at = 1; fail_at < 10000U && test_failures == 0; fail_at++) {
		transaction = open_write(database);
		flush(&bench);
		base = wb_crash_store_attempts(bench.disk);
		alloc_arm(fail_at);
		result = put_string(transaction, (uint32_t)fail_at, LONG_LENGTH);
		calls = alloc_disarm();
		flush(&bench);
		if (result != WB_IDB_OK) {
			given++;
			CHECK(wb_crash_store_attempts(bench.disk) == base);
			CHECK(database->room->open == 0);
		}
		wb_idb_transaction_abort(transaction);
		settle(&bench);
		CHECK(database->room->open == 0);
		if (calls < fail_at)
			break;
	}
	CHECK(given > 0);
	printf("put: %zu allocations, %u given up\n", fail_at, given);
	bench_stop(&bench);
}

/* Allocations of a commit that fail: nothing stays counted as open. */
static void
test_alloc_commit(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	enum wb_idb_result result;
	size_t fail_at;
	size_t calls;
	size_t base;
	unsigned given;

	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "x", 0);
	given = 0;
	for (fail_at = 1; fail_at < 10000U && test_failures == 0; fail_at++) {
		transaction = open_write(database);
		CHECK(put_string(transaction, (uint32_t)fail_at, SHORT_LENGTH) == WB_IDB_OK);
		flush(&bench);
		base = wb_crash_store_attempts(bench.disk);
		alloc_arm(fail_at);
		result = commit(&bench, transaction);
		calls = alloc_disarm();
		advance(&bench, WB_IDB_SITE_AGAIN_MS);
		if (result != WB_IDB_OK) {
			given++;
			CHECK(wb_crash_store_attempts(bench.disk) == base);
		}
		CHECK(database->room->open == 0);
		if (calls < fail_at)
			break;
	}
	CHECK(given > 0);
	printf("commit: %zu allocations, %u given up\n", fail_at, given);
	bench_stop(&bench);
}

/*
 * A database leaving memory while the table of what it takes cannot be kept:
 * the site counts the list's figure, less than 1 MiB off.
 */
static void
test_alloc_unloaded(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_room *room;
	uint64_t exact;
	uint64_t settled;
	uint64_t off;
	size_t fail_at;
	size_t calls;
	uint32_t key;
	unsigned lagging;

	/* 43 long values: C was written once past 1 MiB and lags by the last ones. */
	bench_start(&bench, 0);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "x", 0);
	for (key = 1; key <= 43U; key++)
		CHECK(add_committed(&bench, database, key, LONG_LENGTH) == WB_IDB_OK);
	room = database->room;
	wb_idb_site_leave(site, database);
	settle(&bench);
	exact = room->settled;
	CHECK(exact >= 43U * (uint64_t)LONG_LENGTH);
	lagging = 0;
	for (fail_at = 1; fail_at < 10000U && test_failures == 0; fail_at++) {
		/* A start over the same records counts them again as before. */
		bench_restart(&bench);
		site = open_site(&bench, SITE_A);
		database = open_database(site, "x");
		room = database->room;
		CHECK(room->settled == exact);
		settle(&bench);
		alloc_arm(fail_at);
		wb_idb_site_leave(site, database);
		settle(&bench);
		calls = alloc_disarm();
		settled = room->settled;
		off = settled > exact ? settled - exact : exact - settled;
		CHECK(off < MIB);
		if (off != 0)
			lagging++;
		if (calls < fail_at)
			break;
	}
	CHECK(lagging > 0);
	printf("unloaded: %zu allocations, %u lagging\n", fail_at, lagging);
	bench_stop(&bench);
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

/* Starts counting the test thread's allocations; the fail_at-th fails. */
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
	if (alloc_take() != 0)
		return NULL;
	return __real_malloc(size);
}

void *
__wrap_calloc(
	size_t nmemb,
	size_t size)
{
	if (alloc_take() != 0)
		return NULL;
	return __real_calloc(nmemb, size);
}

void *
__wrap_realloc(
	void *ptr,
	size_t size)
{
	if (alloc_take() != 0)
		return NULL;
	return __real_realloc(ptr, size);
}

void
__wrap_free(
	void *ptr)
{
	__real_free(ptr);
}
#endif
