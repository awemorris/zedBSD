/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests storage/indexed-repair.c through the sites, over the crash store behind
 * the real queue, with a clock the test moves by hand, random numbers that are
 * the same every run and a hash the test can force: the sweep of records no
 * catalogue lists and the rebuild of a lost or damaged catalogue.  Every case
 * compares the names of the records removed and kept.
 */

#include "storage/indexed-catalogue.h"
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

/* The storage keys of the tests. */
#define SITE_A		"https://a.example"
#define SITE_B		"https://b.example"

/* The strings of long values (kept in V records) and of short ones. */
#define LONG_LENGTH	40000U
#define SHORT_LENGTH	8U

/* The hash the test forces to make two storage keys collide. */
#define COLLIDE_HASH	UINT64_C(0x1234)

/* A K no engine draws, for records put straight on the disk. */
#define FAKE_K		UINT64_C(0x0123456789abcdef)

/* The longest a site is waited for before the wait is called too long, in ms. */
#define WAIT_LIMIT	100000U

/* The most failures printed. */
#define PRINT_MAX	30U

/* The ways a read of a record goes wrong. */
enum fault {
	FAULT_BAD,		/* read, with a wrong checksum */
	FAULT_EIO,
	FAULT_NEWER,		/* whole, of a version not known here */
	FAULT_MEMORY,
	FAULT_COUNT
};

/* The bench: the store of records, the queue and the sites. */
struct bench {
	struct wb_crash_store *disk;
	struct wb_storage_queue *queue;
	struct wb_idb_store *store;
	uint64_t now_ms;
	uint64_t random;
	uint64_t forced_hash;			/* 0: the real hash */
};

/* The answer of one commit. */
struct answer {
	int told;
	enum wb_idb_result result;
};

/* One record of a snapshot. */
struct shot {
	char name[WB_IDB_NAME_MAX];
	uint64_t hash;
	unsigned char *bytes;
	size_t length;
};

/* Every record of the disk at one time. */
struct snapshot {
	struct wb_vector records;		/* struct shot */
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
static void test_sweep_unreadable(void);
static void test_fault_matrix(void);
static void test_damaged_catalogue(void);
static void test_missing_catalogue(void);
static void test_recreated(void);
static void test_two_keys(void);
static void test_sweep_aside(void);
static void test_unknown_manifests(void);
static void test_repaired_disk(void);
static void test_all_unreadable(void);
static void test_damaged_only_key(void);
static void test_collision_both(void);
static void test_leftovers(void);
static void test_making(void);
static void test_write_fails(void);
static void apply_fault(struct bench *bench, const char *name, enum fault fault);
static void set_version(struct bench *bench, const char *name, uint32_t version);
static uint32_t open_waiting(struct bench *bench, const char *key, uint32_t step);
#endif

static void test_check(int ok, const char *what, unsigned line);
static void two_keys(struct bench *bench, int keep, uint64_t *older, uint64_t *newer);
static uint64_t bench_hash(void *context, const unsigned char *bytes, size_t length);
static int bench_random(void *context, void *bytes, size_t length);
static uint64_t bench_now(void *context);
static uint64_t bench_wall(void *context);
static void bench_wake(void *context);
static void bench_start(struct bench *bench);
static void bench_engine_start(struct bench *bench);
static void bench_engine_stop(struct bench *bench);
static void bench_restart(struct bench *bench);
static void bench_stop(struct bench *bench);
static void settle(struct bench *bench);
static void advance(struct bench *bench, uint64_t ms);
static void commit_done(void *context, enum wb_idb_result result);
static void units_of(struct wb_units *units, const char *text);
static enum wb_idb_result try_site(struct bench *bench, const char *key, struct wb_idb_site **site);
static struct wb_idb_site *open_site(struct bench *bench, const char *key);
static enum wb_idb_result put_string_record(struct wb_idb_transaction *transaction, uint32_t store, uint32_t key, uint32_t seed, size_t length);
static enum wb_idb_result create_begin(struct wb_idb_site *site, const char *name, uint32_t content_seed, struct wb_idb_database **database, struct wb_idb_transaction **transaction);
static enum wb_idb_result create(struct bench *bench, struct wb_idb_site *site, const char *name, uint32_t content_seed);
static void add_record(struct bench *bench, const char *key, const char *name, uint32_t record);
static void content(struct wb_idb_database *database, struct wb_buffer *out);
static void content_of(struct bench *bench, const char *key, const char *name, struct wb_buffer *out);
static void listing(struct bench *bench, const char *key, char *out, size_t size);
static void state_of(struct bench *bench, const char *key, struct wb_buffer *out);
static int same_bytes(const struct wb_buffer *first, const struct wb_buffer *second);
static size_t count_records(struct bench *bench, const char *prefix);
static int count_record(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
static uint64_t site_hash(struct bench *bench, const char *key);
static void catalogue_name(struct bench *bench, const char *key, unsigned number, char *out);
static void record_name(struct bench *bench, const char *key, char kind, uint64_t k, uint64_t database, uint64_t number, char *out);
static int read_catalogue(struct bench *bench, const char *name, struct wb_idb_catalogue *catalogue);
static uint64_t catalogue_k(struct bench *bench, const char *name);
static void aside_listing(struct bench *bench, const char *name, uint64_t own, char *out, size_t size);
static void put_bytes(struct bench *bench, const char *name, const char *bytes);
static void snapshot_take(struct bench *bench, struct snapshot *snapshot);
static int snapshot_record(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
static void snapshot_release(struct snapshot *snapshot);
static const struct shot *snapshot_find(const struct snapshot *snapshot, const char *name);
static void removed_names(const struct snapshot *before, const struct snapshot *after, char *out, size_t size);
static void kept_same(const struct snapshot *before, const struct snapshot *after, const char *containing);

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
	test_alloc_failures();
#else
	test_sweep_unreadable();
	test_fault_matrix();
	test_damaged_catalogue();
	test_missing_catalogue();
	test_recreated();
	test_two_keys();
	test_sweep_aside();
	test_unknown_manifests();
	test_repaired_disk();
	test_all_unreadable();
	test_damaged_only_key();
	test_collision_both();
	test_leftovers();
	test_making();
	test_write_fails();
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
	return UINT64_C(1790000000000) + bench->now_ms;
}

/* Nothing to wake: the test runs the store itself. */
static void
bench_wake(
	void *context)
{
	(void)context;
}

/* Starts a bench with an empty disk. */
static void
bench_start(
	struct bench *bench)
{
	memset(bench, 0, sizeof(*bench));
	bench->now_ms = 1000000;
	bench->random = UINT64_C(0x9e3779b97f4a7c15);
	ALLOC_PAUSE();
	CHECK(wb_crash_store_create(&bench->disk) == 0);
	ALLOC_RESUME();
	bench_engine_start(bench);
}

/* Starts the queue and the sites over the disk. */
static void
bench_engine_start(
	struct bench *bench)
{
	struct wb_idb_io_calls calls;

	CHECK(wb_storage_queue_open(wb_crash_store_calls(), bench->disk, &bench->queue) == 0);
	memset(&calls, 0, sizeof(calls));
	calls.context = bench;
	calls.hash = bench_hash;
	calls.random = bench_random;
	calls.now_ms = bench_now;
	calls.wall_ms = bench_wall;
	calls.wake = bench_wake;
	CHECK(wb_idb_store_open(bench->queue, &calls, &bench->store) == WB_IDB_OK);
}

/* Frees the sites and the queue. */
static void
bench_engine_stop(
	struct bench *bench)
{
	wb_idb_store_close(bench->store);
	bench->store = NULL;
	wb_storage_queue_close(bench->queue);
	bench->queue = NULL;
}

/* Starts the engine again over the same records, its faults gone. */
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
	ALLOC_PAUSE();
	wb_crash_store_destroy(bench->disk);
	ALLOC_RESUME();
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
		wb_storage_queue_flush(bench->queue);
		wb_idb_store_run(bench->store);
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

/* Opens the site of a storage key and gives how it went. */
static enum wb_idb_result
try_site(
	struct bench *bench,
	const char *key,
	struct wb_idb_site **site)
{
	enum wb_idb_result result;

	*site = NULL;
	result = wb_idb_site_open(bench->store, (const unsigned char *)key, strlen(key), site);
	return result;
}

/* The site of a storage key, which must open. */
static struct wb_idb_site *
open_site(
	struct bench *bench,
	const char *key)
{
	struct wb_idb_site *site;

	CHECK(try_site(bench, key, &site) == WB_IDB_OK);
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

/* Begins a new database with one store "s" holding records 1 to 3 (the second long). */
static enum wb_idb_result
create_begin(
	struct wb_idb_site *site,
	const char *name,
	uint32_t content_seed,
	struct wb_idb_database **database,
	struct wb_idb_transaction **transaction)
{
	struct wb_idb_store_shape shape;
	struct wb_units units;
	enum wb_idb_result result;
	uint32_t store;
	uint32_t i;

	*transaction = NULL;
	units_of(&units, name);
	*database = NULL;
	result = wb_idb_site_new(site, &units, database);
	wb_units_release(&units);
	if (result != WB_IDB_OK)
		return result;
	result = wb_idb_upgrade_open(*database, 1, transaction);
	if (result != WB_IDB_OK)
		return result;
	memset(&shape, 0, sizeof(shape));
	units_of(&shape.name, "s");
	shape.path.kind = WB_IDB_PATH_NONE;
	wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
	store = 0;
	result = wb_idb_upgrade_store_new(*transaction, &shape, &store);
	wb_units_release(&shape.name);
	for (i = 1; result == WB_IDB_OK && i <= 3U; i++)
		result = put_string_record(*transaction, store, i, content_seed + i, i == 2U ? LONG_LENGTH : SHORT_LENGTH);
	return result;
}

/* Makes a database and waits for it; answers as the site did. */
static enum wb_idb_result
create(
	struct bench *bench,
	struct wb_idb_site *site,
	const char *name,
	uint32_t content_seed)
{
	static struct answer answer;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	enum wb_idb_result result;

	result = create_begin(site, name, content_seed, &database, &transaction);
	if (database == NULL)
		return result;
	if (result == WB_IDB_OK) {
		memset(&answer, 0, sizeof(answer));
		wb_idb_transaction_commit(transaction, commit_done, &answer);
		settle(bench);
		CHECK(answer.told == 1);
		result = answer.result;
	} else if (transaction != NULL) {
		wb_idb_transaction_abort(transaction);
	}
	result = wb_idb_site_created(site, database, result);
	wb_idb_site_leave(site, database);
	settle(bench);
	return result;
}

/* Commits one more long record into a database, which leaves a log record. */
static void
add_record(
	struct bench *bench,
	const char *key,
	const char *name,
	uint32_t record)
{
	static struct answer answer;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	const struct wb_idb_manifest_store *store;
	struct wb_units units;
	int present;

	site = open_site(bench, key);
	units_of(&units, name);
	database = NULL;
	present = 0;
	CHECK(wb_idb_site_database(site, &units, &database, &present) == WB_IDB_OK);
	wb_units_release(&units);
	CHECK(database != NULL);
	if (database == NULL)
		return;
	transaction = NULL;
	CHECK(wb_idb_transaction_open(database, 1, &transaction) == WB_IDB_OK);
	store = wb_vector_at(&database->manifest.stores, 0);
	CHECK(put_string_record(transaction, store->id, record, record, LONG_LENGTH) == WB_IDB_OK);
	memset(&answer, 0, sizeof(answer));
	wb_idb_transaction_commit(transaction, commit_done, &answer);
	settle(bench);
	CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	settle(bench);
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

/* The content of a database of a site, empty when the site has none of the name. */
static void
content_of(
	struct bench *bench,
	const char *key,
	const char *name,
	struct wb_buffer *out)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_units units;
	int present;

	out->length = 0;
	site = open_site(bench, key);
	if (site == NULL)
		return;
	units_of(&units, name);
	database = NULL;
	present = 0;
	CHECK(wb_idb_site_database(site, &units, &database, &present) == WB_IDB_OK);
	wb_units_release(&units);
	if (database != NULL) {
		content(database, out);
		wb_idb_site_leave(site, database);
	}
	settle(bench);
}

/* The databases a site lists, as "1:x 2:y ". */
static void
listing(
	struct bench *bench,
	const char *key,
	char *out,
	size_t size)
{
	const struct wb_idb_catalogue_database *database;
	struct wb_idb_site *site;
	size_t i;
	size_t n;
	size_t used;

	used = 0;
	out[0] = '\0';
	site = open_site(bench, key);
	for (i = 0; i < wb_idb_site_count(site); i++) {
		database = wb_idb_site_at(site, i);
		used += (size_t)snprintf(out + used, size - used, "%llu:", (unsigned long long)database->number);
		for (n = 0; n < database->name.length && used + 2U < size; n++)
			out[used++] = (char)database->name.data[n];
		out[used++] = ' ';
		out[used] = '\0';
	}
}

/* What a page sees of a site: every database it lists, by name, with its content. */
static void
state_of(
	struct bench *bench,
	const char *key,
	struct wb_buffer *out)
{
	static const char *const names[] = { "x", "y", "z" };
	struct wb_buffer one;
	char list[256];
	size_t i;

	ALLOC_PAUSE();
	out->length = 0;
	wb_buffer_init(&one);
	ALLOC_RESUME();
	listing(bench, key, list, sizeof(list));
	ALLOC_PAUSE();
	CHECK(wb_buffer_append(out, list, strlen(list)) == 0);
	ALLOC_RESUME();
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		content_of(bench, key, names[i], &one);
		ALLOC_PAUSE();
		CHECK(wb_buffer_append(out, &one.length, sizeof(one.length)) == 0);
		CHECK(wb_buffer_append(out, one.data, one.length) == 0);
		ALLOC_RESUME();
	}
	ALLOC_PAUSE();
	wb_buffer_release(&one);
	ALLOC_RESUME();
}

/* Whether two runs of bytes are the same. */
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

/* The name of the C of a storage key's hash at a collision number. */
static void
catalogue_name(
	struct bench *bench,
	const char *key,
	unsigned number,
	char *out)
{
	struct wb_idb_name name;

	memset(&name, 0, sizeof(name));
	name.kind = 'c';
	name.h = site_hash(bench, key);
	name.number = number;
	wb_idb_name_write(&name, out);
}

/* The name of another record of a storage key's hash. */
static void
record_name(
	struct bench *bench,
	const char *key,
	char kind,
	uint64_t k,
	uint64_t database,
	uint64_t number,
	char *out)
{
	struct wb_idb_name name;

	memset(&name, 0, sizeof(name));
	name.kind = kind;
	name.h = site_hash(bench, key);
	name.k = k;
	name.database = database;
	name.number = number;
	wb_idb_name_write(&name, out);
}

/* Reads a C record of the disk; 0 when there is none or it does not read. */
static int
read_catalogue(
	struct bench *bench,
	const char *name,
	struct wb_idb_catalogue *catalogue)
{
	unsigned char *bytes;
	size_t length;
	int found;
	int error;

	ALLOC_PAUSE();
	found = 0;
	CHECK(wb_crash_store_get(bench->disk, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
	error = EINVAL;
	if (found != 0) {
		error = wb_idb_catalogue_read(bytes, length, catalogue);
		free(bytes);
	}
	ALLOC_RESUME();
	return error == 0;
}

/* The K of the C of a name. */
static uint64_t
catalogue_k(
	struct bench *bench,
	const char *name)
{
	struct wb_idb_catalogue catalogue;
	uint64_t k;

	ALLOC_PAUSE();
	wb_idb_catalogue_init(&catalogue);
	ALLOC_RESUME();
	CHECK(read_catalogue(bench, name, &catalogue) != 0);
	k = catalogue.k;
	ALLOC_PAUSE();
	wb_idb_catalogue_release(&catalogue);
	ALLOC_RESUME();
	return k;
}

/* The pairs set aside in a C record, as "K:2 O:1 ": K for its own K, O for another; K's first, then by number. */
static void
aside_listing(
	struct bench *bench,
	const char *name,
	uint64_t own,
	char *out,
	size_t size)
{
	const struct wb_idb_catalogue_aside *aside;
	struct wb_idb_catalogue catalogue;
	uint64_t number;
	size_t i;
	size_t used;
	int other;

	ALLOC_PAUSE();
	wb_idb_catalogue_init(&catalogue);
	ALLOC_RESUME();
	CHECK(read_catalogue(bench, name, &catalogue) != 0);
	used = 0;
	out[0] = '\0';
	for (other = 0; other < 2; other++) {
		for (number = 1; number < 16U; number++) {
			for (i = 0; i < catalogue.aside.count && used < size; i++) {
				aside = wb_vector_at(&catalogue.aside, i);
				if (aside->number != number || (aside->k != own) != other)
					continue;
				used += (size_t)snprintf(out + used, size - used, "%s:%llu ", other != 0 ? "O" : "K",
				    (unsigned long long)number);
			}
		}
	}
	ALLOC_PAUSE();
	wb_idb_catalogue_release(&catalogue);
	ALLOC_RESUME();
}

/* Puts a record of a few bytes, which reads as damaged, straight on the disk. */
static void
put_bytes(
	struct bench *bench,
	const char *name,
	const char *bytes)
{
	ALLOC_PAUSE();
	CHECK(wb_crash_store_put(bench->disk, BROWSER_STORAGE_INDEXED, name, bytes, strlen(bytes)) == 0);
	ALLOC_RESUME();
}

/* Keeps every record of the disk. */
static void
snapshot_take(
	struct bench *bench,
	struct snapshot *snapshot)
{
	ALLOC_PAUSE();
	wb_vector_init(&snapshot->records, sizeof(struct shot));
	CHECK(wb_crash_store_foreach(bench->disk, BROWSER_STORAGE_INDEXED, snapshot_record, snapshot) == 0);
	ALLOC_RESUME();
}

/* Keeps one record. */
static int
snapshot_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct snapshot *snapshot;
	struct shot shot;

	snapshot = context;
	if (space != BROWSER_STORAGE_INDEXED)
		return 0;
	memset(&shot, 0, sizeof(shot));
	snprintf(shot.name, sizeof(shot.name), "%s", key);
	shot.hash = wb_storage_hash(bytes, length);
	shot.length = length;
	shot.bytes = malloc(length + 1U);
	CHECK(shot.bytes != NULL);
	if (shot.bytes != NULL && length != 0)
		memcpy(shot.bytes, bytes, length);
	CHECK(wb_vector_push(&snapshot->records, &shot) == 0);
	return 0;
}

/* Frees a snapshot. */
static void
snapshot_release(
	struct snapshot *snapshot)
{
	struct shot *shot;
	size_t i;

	ALLOC_PAUSE();
	for (i = 0; i < snapshot->records.count; i++) {
		shot = wb_vector_at(&snapshot->records, i);
		free(shot->bytes);
	}
	wb_vector_release(&snapshot->records);
	ALLOC_RESUME();
}

/* The record of a name in a snapshot, NULL when there is none. */
static const struct shot *
snapshot_find(
	const struct snapshot *snapshot,
	const char *name)
{
	const struct shot *shot;
	size_t i;

	for (i = 0; i < snapshot->records.count; i++) {
		shot = wb_vector_at(&snapshot->records, i);
		if (strcmp(shot->name, name) == 0)
			return shot;
	}
	return NULL;
}

/* The names a later snapshot lost, in the order of the names, separated by spaces. */
static void
removed_names(
	const struct snapshot *before,
	const struct snapshot *after,
	char *out,
	size_t size)
{
	const struct shot *shot;
	const struct shot *next;
	const char *last;
	size_t used;
	size_t i;

	used = 0;
	out[0] = '\0';
	last = "";
	for (;;) {
		next = NULL;
		for (i = 0; i < before->records.count; i++) {
			shot = wb_vector_at(&before->records, i);
			if (strcmp(shot->name, last) <= 0 || snapshot_find(after, shot->name) != NULL)
				continue;
			if (next == NULL || strcmp(shot->name, next->name) < 0)
				next = shot;
		}
		if (next == NULL || used + WB_IDB_NAME_MAX >= size)
			return;
		used += (size_t)snprintf(out + used, size - used, "%s ", next->name);
		last = next->name;
	}
}

/* Every record whose name holds a text is there, unchanged, and at least one has it. */
static void
kept_same(
	const struct snapshot *before,
	const struct snapshot *after,
	const char *containing)
{
	const struct shot *shot;
	const struct shot *now;
	unsigned matched;
	size_t i;

	matched = 0;
	for (i = 0; i < before->records.count; i++) {
		shot = wb_vector_at(&before->records, i);
		if (strstr(shot->name, containing) == NULL)
			continue;
		matched++;
		now = snapshot_find(after, shot->name);
		CHECK(now != NULL);
		if (now != NULL)
			CHECK(now->hash == shot->hash && now->length == shot->length);
	}
	CHECK(matched != 0);
}

/*
 * Puts on the disk the databases x and z of a K made first and x and y of one
 * made later, both of SITE_A, the later one's C kept only when keep is set.
 * Gives the two K's.
 */
static void
two_keys(
	struct bench *bench,
	int keep,
	uint64_t *older,
	uint64_t *newer)
{
	struct wb_idb_site *site;
	struct snapshot old;
	const struct shot *shot;
	char c_a[WB_IDB_NAME_MAX];
	size_t i;

	bench_start(bench);
	site = open_site(bench, SITE_A);
	CHECK(create(bench, site, "x", 1) == WB_IDB_OK);
	CHECK(create(bench, site, "z", 2) == WB_IDB_OK);
	bench_restart(bench);
	catalogue_name(bench, SITE_A, 0, c_a);
	*older = catalogue_k(bench, c_a);

	/* The first K's records are kept aside while the second is made. */
	snapshot_take(bench, &old);
	ALLOC_PAUSE();
	for (i = 0; i < old.records.count; i++) {
		shot = wb_vector_at(&old.records, i);
		wb_crash_store_take(bench->disk, BROWSER_STORAGE_INDEXED, shot->name);
	}
	ALLOC_RESUME();
	bench_restart(bench);
	bench->now_ms += 10000U;
	site = open_site(bench, SITE_A);
	CHECK(create(bench, site, "x", 3) == WB_IDB_OK);
	CHECK(create(bench, site, "y", 4) == WB_IDB_OK);
	bench_restart(bench);
	*newer = catalogue_k(bench, c_a);
	CHECK(*newer != *older);
	ALLOC_PAUSE();
	for (i = 0; i < old.records.count; i++) {
		shot = wb_vector_at(&old.records, i);
		if (shot->name[0] != 'c')
			CHECK(wb_crash_store_put(bench->disk, BROWSER_STORAGE_INDEXED, shot->name, shot->bytes, shot->length) == 0);
	}
	ALLOC_RESUME();
	snapshot_release(&old);
	if (keep == 0)
		wb_crash_store_take(bench->disk, BROWSER_STORAGE_INDEXED, c_a);
}

#ifndef INDEXED_TEST_ALLOC_HOOK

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

/* Makes the reads of a record go wrong in one way. */
static void
apply_fault(
	struct bench *bench,
	const char *name,
	enum fault fault)
{
	if (fault == FAULT_BAD)
		CHECK(wb_crash_store_read_fault(bench->disk, name, EINVAL, 0) == 0);
	if (fault == FAULT_EIO)
		CHECK(wb_crash_store_read_fault(bench->disk, name, EIO, 0) == 0);
	if (fault == FAULT_NEWER)
		set_version(bench, name, 2);
	if (fault == FAULT_MEMORY)
		CHECK(wb_crash_store_read_fault(bench->disk, name, ENOMEM, 0) == 0);
}

/*
 * Opens a site again and again, the clock moving by step, until it opens;
 * gives the time waited, WAIT_LIMIT or more when it never did.
 */
static uint32_t
open_waiting(
	struct bench *bench,
	const char *key,
	uint32_t step)
{
	struct wb_idb_site *site;
	uint32_t waited;
	enum wb_idb_result result;

	waited = 0;
	result = try_site(bench, key, &site);
	while (result == WB_IDB_STOPPED && waited < WAIT_LIMIT) {
		advance(bench, step);
		waited += step;
		result = try_site(bench, key, &site);
	}
	CHECK(result == WB_IDB_OK);
	return waited;
}

/*
 * A catalogue of another site that cannot be trusted keeps every record of the
 * hash, a leftover of a K with no M among them, and the other site opens at once.
 */
static void
test_sweep_unreadable(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	struct wb_buffer seen;
	struct wb_buffer again;
	char c_a[WB_IDB_NAME_MAX];
	char orphan[WB_IDB_NAME_MAX];
	char removed[1024];
	char k_text[32];
	uint64_t k;
	int shared;
	int fault;

	wb_buffer_init(&seen);
	wb_buffer_init(&again);
	for (shared = 0; shared < 2; shared++) {
		for (fault = 0; fault < FAULT_COUNT; fault++) {
			bench_start(&bench);
			if (shared != 0)
				bench.forced_hash = COLLIDE_HASH;
			site = open_site(&bench, SITE_A);
			CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
			add_record(&bench, SITE_A, "x", 7);
			site = open_site(&bench, SITE_B);
			CHECK(create(&bench, site, "x", 2) == WB_IDB_OK);
			content_of(&bench, SITE_B, "x", &seen);
			bench_restart(&bench);
			catalogue_name(&bench, SITE_A, 0, c_a);
			k = catalogue_k(&bench, c_a);
			record_name(&bench, SITE_A, 'd', FAKE_K, 1, 1, orphan);
			put_bytes(&bench, orphan, "orphan");
			apply_fault(&bench, c_a, (enum fault)fault);
			snapshot_take(&bench, &before);

			/* B opens without waiting, and a write of it flushes what was asked. */
			content_of(&bench, SITE_B, "x", &again);
			CHECK(same_bytes(&seen, &again));
			site = open_site(&bench, SITE_B);
			CHECK(create(&bench, site, "y", 3) == WB_IDB_OK);
			advance(&bench, WB_IDB_SITE_AGAIN_MS);

			snapshot_take(&bench, &after);
			removed_names(&before, &after, removed, sizeof(removed));
			CHECK(strcmp(removed, "") == 0);
			snprintf(k_text, sizeof(k_text), "-%016llx-", (unsigned long long)k);
			kept_same(&before, &after, k_text);
			kept_same(&before, &after, c_a);
			kept_same(&before, &after, orphan);
			snapshot_release(&before);
			snapshot_release(&after);
			bench_stop(&bench);
		}
	}
	wb_buffer_release(&seen);
	wb_buffer_release(&again);
}

/*
 * Each of A's C, M and L gone wrong in each way, and B's C damaged: B keeps
 * its content and A's records are not touched.  Both with one hash and with two;
 * with two, B's C is also damaged together with each of A's faults.
 */
static void
test_fault_matrix(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	struct wb_buffer seen;
	struct wb_buffer again;
	char c_a[WB_IDB_NAME_MAX];
	char c_b[WB_IDB_NAME_MAX];
	char m_a[WB_IDB_NAME_MAX];
	char l_a[WB_IDB_NAME_MAX];
	char removed[1024];
	char k_text[32];
	uint64_t k;
	int shared;
	int record;
	int fault;
	int round;

	wb_buffer_init(&seen);
	wb_buffer_init(&again);
	for (shared = 0; shared < 2; shared++) {
		for (record = 0; record < 4; record++) {
			/* The rounds are the faults, then the faults again with B's C damaged. */
			for (round = 0; round < 2 * FAULT_COUNT; round++) {
				fault = round % FAULT_COUNT;
				if (record == 3 && round != 0)
					continue;
				if (round >= FAULT_COUNT && shared != 0)
					continue;
				bench_start(&bench);
				if (shared != 0)
					bench.forced_hash = COLLIDE_HASH;
				site = open_site(&bench, SITE_A);
				CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
				add_record(&bench, SITE_A, "x", 7);
				site = open_site(&bench, SITE_B);
				CHECK(create(&bench, site, "x", 2) == WB_IDB_OK);
				add_record(&bench, SITE_B, "x", 8);
				content_of(&bench, SITE_B, "x", &seen);
				bench_restart(&bench);
				catalogue_name(&bench, SITE_A, 0, c_a);
				catalogue_name(&bench, SITE_B, shared != 0 ? 1U : 0U, c_b);
				k = catalogue_k(&bench, c_a);
				record_name(&bench, SITE_A, 'b', k, 1, 0, m_a);
				record_name(&bench, SITE_A, 'a', k, 1, 1, l_a);
				CHECK(count_records(&bench, l_a) == 1);
				if (record == 0)
					apply_fault(&bench, c_a, (enum fault)fault);
				if (record == 1)
					apply_fault(&bench, m_a, (enum fault)fault);
				if (record == 2)
					apply_fault(&bench, l_a, (enum fault)fault);
				if (record == 3 || round >= FAULT_COUNT)
					put_bytes(&bench, c_b, "damaged");
				snapshot_take(&bench, &before);

				content_of(&bench, SITE_B, "x", &again);
				CHECK(same_bytes(&seen, &again));
				site = open_site(&bench, SITE_B);
				CHECK(create(&bench, site, "y", 3) == WB_IDB_OK);
				advance(&bench, WB_IDB_SITE_AGAIN_MS);

				snapshot_take(&bench, &after);
				removed_names(&before, &after, removed, sizeof(removed));
				CHECK(strcmp(removed, "") == 0);
				snprintf(k_text, sizeof(k_text), "-%016llx-", (unsigned long long)k);
				kept_same(&before, &after, k_text);
				kept_same(&before, &after, c_a);
				snapshot_release(&before);
				snapshot_release(&after);
				bench_stop(&bench);
			}
		}
	}
	wb_buffer_release(&seen);
	wb_buffer_release(&again);
}

/*
 * A damaged C is rebuilt at once, one given up after 42 s, both at the same
 * name and with everything of the databases; one of a newer version stops the
 * site for good and nothing is written.
 */
static void
test_damaged_catalogue(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	struct wb_buffer seen;
	struct wb_buffer again;
	char c_a[WB_IDB_NAME_MAX];
	char removed[1024];
	uint32_t waited;
	size_t base;
	unsigned step;
	int kind;

	wb_buffer_init(&seen);
	wb_buffer_init(&again);
	for (kind = 0; kind < 3; kind++) {
		bench_start(&bench);
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
		CHECK(create(&bench, site, "y", 2) == WB_IDB_OK);
		add_record(&bench, SITE_A, "x", 7);
		state_of(&bench, SITE_A, &seen);
		bench_restart(&bench);
		catalogue_name(&bench, SITE_A, 0, c_a);
		if (kind == 0)
			put_bytes(&bench, c_a, "damaged");
		if (kind == 1)
			apply_fault(&bench, c_a, FAULT_EIO);
		if (kind == 2)
			apply_fault(&bench, c_a, FAULT_NEWER);
		snapshot_take(&bench, &before);
		base = wb_crash_store_attempts(bench.disk);

		if (kind == 2) {
			CHECK(try_site(&bench, SITE_A, &site) == WB_IDB_STOPPED);
			for (step = 0; step < 60U; step++) {
				advance(&bench, 60000U);
				CHECK(try_site(&bench, SITE_A, &site) == WB_IDB_STOPPED);
			}
			CHECK(wb_crash_store_attempts(bench.disk) == base);
		} else {
			waited = open_waiting(&bench, SITE_A, 1000U);
			if (kind == 0)
				CHECK(waited == 0);
			else
				CHECK(waited >= 42000U && waited <= 45000U);
			state_of(&bench, SITE_A, &again);
			CHECK(same_bytes(&seen, &again));
			CHECK(count_records(&bench, "c-") == 1);
		}
		snapshot_take(&bench, &after);
		removed_names(&before, &after, removed, sizeof(removed));
		CHECK(strcmp(removed, "") == 0);

		/* Once the disk reads, the rebuilt C is the one there. */
		if (kind != 2) {
			bench_restart(&bench);
			state_of(&bench, SITE_A, &again);
			CHECK(same_bytes(&seen, &again));
			CHECK(count_records(&bench, "c-") == 1);
		}
		snapshot_release(&before);
		snapshot_release(&after);
		bench_stop(&bench);
	}
	wb_buffer_release(&seen);
	wb_buffer_release(&again);
}

/* A C whose file is gone, and a first database stopped after its M: everything comes back. */
static void
test_missing_catalogue(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	struct wb_buffer seen;
	struct wb_buffer again;
	char c_a[WB_IDB_NAME_MAX];
	char removed[1024];
	size_t base;

	wb_buffer_init(&seen);
	wb_buffer_init(&again);
	bench_start(&bench);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	CHECK(create(&bench, site, "y", 2) == WB_IDB_OK);
	state_of(&bench, SITE_A, &seen);
	bench_restart(&bench);
	catalogue_name(&bench, SITE_A, 0, c_a);
	wb_crash_store_take(bench.disk, BROWSER_STORAGE_INDEXED, c_a);
	snapshot_take(&bench, &before);
	state_of(&bench, SITE_A, &again);
	CHECK(same_bytes(&seen, &again));
	CHECK(count_records(&bench, c_a) == 1);
	snapshot_take(&bench, &after);
	removed_names(&before, &after, removed, sizeof(removed));
	CHECK(strcmp(removed, "") == 0);
	snapshot_release(&before);
	snapshot_release(&after);
	bench_stop(&bench);

	/* The first database: V, D and M written, the power gone before C. */
	bench_start(&bench);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	state_of(&bench, SITE_A, &seen);
	bench_stop(&bench);
	bench_start(&bench);
	site = open_site(&bench, SITE_A);
	base = wb_crash_store_attempts(bench.disk);
	wb_crash_store_stop_at(bench.disk, base + 3);
	(void)create(&bench, site, "x", 1);
	bench_restart(&bench);
	CHECK(count_records(&bench, "c-") == 0);
	CHECK(count_records(&bench, "b-") == 1);
	snapshot_take(&bench, &before);
	state_of(&bench, SITE_A, &again);
	CHECK(same_bytes(&seen, &again));
	CHECK(count_records(&bench, "c-") == 1);
	snapshot_take(&bench, &after);
	removed_names(&before, &after, removed, sizeof(removed));
	CHECK(strcmp(removed, "") == 0);
	snapshot_release(&before);
	snapshot_release(&after);
	bench_stop(&bench);
	wb_buffer_release(&seen);
	wb_buffer_release(&again);
}

/* A database set aside and its name made again: the rebuild lists the newer one and sets the older aside. */
static void
test_recreated(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct snapshot before;
	struct snapshot after;
	struct wb_units units;
	struct wb_buffer seen;
	struct wb_buffer again;
	char c_a[WB_IDB_NAME_MAX];
	char list[256];
	char removed[1024];
	uint64_t k;
	int present;

	wb_buffer_init(&seen);
	wb_buffer_init(&again);
	bench_start(&bench);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	units_of(&units, "x");
	database = NULL;
	present = 0;
	CHECK(wb_idb_site_database(site, &units, &database, &present) == WB_IDB_OK);
	wb_units_release(&units);
	CHECK(wb_idb_site_set_aside(site, database) == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	settle(&bench);
	CHECK(create(&bench, site, "x", 9) == WB_IDB_OK);
	state_of(&bench, SITE_A, &seen);
	bench_restart(&bench);
	catalogue_name(&bench, SITE_A, 0, c_a);
	k = catalogue_k(&bench, c_a);
	put_bytes(&bench, c_a, "damaged");
	snapshot_take(&bench, &before);
	state_of(&bench, SITE_A, &again);
	CHECK(same_bytes(&seen, &again));
	listing(&bench, SITE_A, list, sizeof(list));
	CHECK(strcmp(list, "2:x ") == 0);
	aside_listing(&bench, c_a, k, list, sizeof(list));
	CHECK(strcmp(list, "K:1 ") == 0);
	CHECK(count_records(&bench, "b-") == 2);
	snapshot_take(&bench, &after);
	removed_names(&before, &after, removed, sizeof(removed));
	CHECK(strcmp(removed, "") == 0);
	snapshot_release(&before);
	snapshot_release(&after);
	bench_stop(&bench);
	wb_buffer_release(&seen);
	wb_buffer_release(&again);
}

/* Two K's and no C: the newer good one is taken, the others' good databases set aside, damaged ones as the rules say. */
static void
test_two_keys(void)
{
	static const char *const listed[] = { "1:x 2:y ", "1:x ", "1:x 2:y ", "1:x 2:z " };
	static const char *const asides[] = { "O:1 O:2 ", "K:2 O:1 O:2 ", "O:1 ", "" };
	struct bench bench;
	struct snapshot before;
	struct snapshot after;
	struct wb_idb_catalogue catalogue;
	char c_a[WB_IDB_NAME_MAX];
	char name[WB_IDB_NAME_MAX];
	char list[256];
	char removed[1024];
	uint64_t older;
	uint64_t newer;
	struct wb_idb_site *site;
	int variant;

	for (variant = 0; variant < 4; variant++) {
		two_keys(&bench, 0, &older, &newer);
		if (variant == 1) {
			record_name(&bench, SITE_A, 'b', newer, 2, 0, name);
			put_bytes(&bench, name, "damaged");
		}
		if (variant == 2) {
			record_name(&bench, SITE_A, 'b', older, 2, 0, name);
			put_bytes(&bench, name, "damaged");
		}
		if (variant == 3) {
			record_name(&bench, SITE_A, 'b', newer, 1, 0, name);
			put_bytes(&bench, name, "damaged");
			record_name(&bench, SITE_A, 'b', newer, 2, 0, name);
			put_bytes(&bench, name, "damaged");
		}
		snapshot_take(&bench, &before);
		listing(&bench, SITE_A, list, sizeof(list));
		CHECK(strcmp(list, listed[variant]) == 0);
		catalogue_name(&bench, SITE_A, 0, c_a);
		wb_idb_catalogue_init(&catalogue);
		CHECK(read_catalogue(&bench, c_a, &catalogue) != 0);
		CHECK(catalogue.k == (variant == 3 ? older : newer));
		aside_listing(&bench, c_a, catalogue.k, list, sizeof(list));
		CHECK(strcmp(list, asides[variant]) == 0);
		wb_idb_catalogue_release(&catalogue);

		/* A write flushes; nothing goes, now or at the next start. */
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "w", 5) == WB_IDB_OK);
		bench_restart(&bench);
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "v", 6) == WB_IDB_OK);
		advance(&bench, WB_IDB_SITE_AGAIN_MS);
		snapshot_take(&bench, &after);
		removed_names(&before, &after, removed, sizeof(removed));
		CHECK(strcmp(removed, "") == 0);
		snapshot_release(&before);
		snapshot_release(&after);
		bench_stop(&bench);
	}
}

/* An older K whose storage key has a C is set aside there by the sweep; a C that cannot be written waits. */
static void
test_sweep_aside(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	char c_a[WB_IDB_NAME_MAX];
	char list[256];
	char removed[1024];
	uint64_t older;
	uint64_t newer;
	size_t base;
	int fail;

	for (fail = 0; fail < 2; fail++) {
		two_keys(&bench, 1, &older, &newer);
		catalogue_name(&bench, SITE_A, 0, c_a);
		snapshot_take(&bench, &before);
		if (fail != 0) {
			base = wb_crash_store_attempts(bench.disk);
			wb_crash_store_fail_at(bench.disk, base, 1, ENOSPC);
		}
		listing(&bench, SITE_A, list, sizeof(list));
		CHECK(strcmp(list, "1:x 2:y ") == 0);
		aside_listing(&bench, c_a, newer, list, sizeof(list));
		CHECK(strcmp(list, fail != 0 ? "" : "O:1 O:2 ") == 0);
		bench_restart(&bench);
		listing(&bench, SITE_A, list, sizeof(list));
		aside_listing(&bench, c_a, newer, list, sizeof(list));
		CHECK(strcmp(list, "O:1 O:2 ") == 0);
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "w", 5) == WB_IDB_OK);
		advance(&bench, WB_IDB_SITE_AGAIN_MS);
		snapshot_take(&bench, &after);
		removed_names(&before, &after, removed, sizeof(removed));
		CHECK(strcmp(removed, "") == 0);
		snapshot_release(&before);
		snapshot_release(&after);
		bench_stop(&bench);
	}
}

/* One M that cannot be read and one of a newer version: stopped with nothing written, and everything once they read. */
static void
test_unknown_manifests(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	struct wb_buffer seen;
	struct wb_buffer again;
	char c_a[WB_IDB_NAME_MAX];
	char m_x[WB_IDB_NAME_MAX];
	char m_y[WB_IDB_NAME_MAX];
	char removed[1024];
	unsigned char *bytes;
	size_t length;
	size_t base;
	unsigned step;
	uint64_t k;
	int found;

	wb_buffer_init(&seen);
	wb_buffer_init(&again);
	bench_start(&bench);
	site = open_site(&bench, SITE_B);
	CHECK(create(&bench, site, "x", 8) == WB_IDB_OK);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	CHECK(create(&bench, site, "y", 2) == WB_IDB_OK);
	state_of(&bench, SITE_A, &seen);
	bench_restart(&bench);
	catalogue_name(&bench, SITE_A, 0, c_a);
	k = catalogue_k(&bench, c_a);
	wb_crash_store_take(bench.disk, BROWSER_STORAGE_INDEXED, c_a);
	record_name(&bench, SITE_A, 'b', k, 1, 0, m_x);
	record_name(&bench, SITE_A, 'b', k, 2, 0, m_y);
	found = 0;
	CHECK(wb_crash_store_get(bench.disk, BROWSER_STORAGE_INDEXED, m_y, &bytes, &length, &found) == 0);
	CHECK(found == 1);
	apply_fault(&bench, m_x, FAULT_EIO);
	apply_fault(&bench, m_y, FAULT_NEWER);
	snapshot_take(&bench, &before);
	base = wb_crash_store_attempts(bench.disk);
	CHECK(try_site(&bench, SITE_A, &site) == WB_IDB_STOPPED);
	for (step = 0; step < 100U; step++) {
		advance(&bench, 2000U);
		CHECK(try_site(&bench, SITE_A, &site) == WB_IDB_STOPPED);
	}
	CHECK(wb_crash_store_attempts(bench.disk) == base);
	snapshot_take(&bench, &after);
	removed_names(&before, &after, removed, sizeof(removed));
	CHECK(strcmp(removed, "") == 0);
	snapshot_release(&before);
	snapshot_release(&after);

	/* The disk is mended: all of it opens. */
	CHECK(wb_crash_store_put(bench.disk, BROWSER_STORAGE_INDEXED, m_y, bytes, length) == 0);
	free(bytes);
	bench_restart(&bench);
	state_of(&bench, SITE_A, &again);
	CHECK(same_bytes(&seen, &again));
	bench_stop(&bench);
	wb_buffer_release(&seen);
	wb_buffer_release(&again);
}

/*
 * C and M's that cannot be read are given up: the site opens empty and takes a
 * new database, and once the disk reads again every record of the old K is
 * there and set aside.
 */
static void
test_repaired_disk(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	char c_a[WB_IDB_NAME_MAX];
	char m_x[WB_IDB_NAME_MAX];
	char m_y[WB_IDB_NAME_MAX];
	char list[256];
	char removed[1024];
	uint64_t older;
	uint64_t newer;
	uint32_t waited;

	bench_start(&bench);
	site = open_site(&bench, SITE_B);
	CHECK(create(&bench, site, "x", 8) == WB_IDB_OK);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	CHECK(create(&bench, site, "y", 2) == WB_IDB_OK);
	bench_restart(&bench);
	catalogue_name(&bench, SITE_A, 0, c_a);
	older = catalogue_k(&bench, c_a);
	record_name(&bench, SITE_A, 'b', older, 1, 0, m_x);
	record_name(&bench, SITE_A, 'b', older, 2, 0, m_y);
	apply_fault(&bench, c_a, FAULT_EIO);
	apply_fault(&bench, m_x, FAULT_EIO);
	apply_fault(&bench, m_y, FAULT_EIO);
	snapshot_take(&bench, &before);
	waited = open_waiting(&bench, SITE_A, 1000U);
	CHECK(waited >= 42000U && waited < WAIT_LIMIT);
	site = open_site(&bench, SITE_A);
	CHECK(wb_idb_site_count(site) == 0);
	CHECK(create(&bench, site, "x", 5) == WB_IDB_OK);
	newer = catalogue_k(&bench, c_a);
	CHECK(newer != older);

	/* Mended: the old K's databases are aside, nothing of them is gone. */
	bench_restart(&bench);
	listing(&bench, SITE_A, list, sizeof(list));
	CHECK(strcmp(list, "1:x ") == 0);
	aside_listing(&bench, c_a, newer, list, sizeof(list));
	CHECK(strcmp(list, "O:1 O:2 ") == 0);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "w", 6) == WB_IDB_OK);
	advance(&bench, WB_IDB_SITE_AGAIN_MS);
	snapshot_take(&bench, &after);
	removed_names(&before, &after, removed, sizeof(removed));
	CHECK(strcmp(removed, "") == 0);
	snapshot_release(&before);
	snapshot_release(&after);
	bench_stop(&bench);
}

/* A disk that reads nothing is never given up on, and nothing is written or removed. */
static void
test_all_unreadable(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	struct wb_buffer seen;
	struct wb_buffer again;
	char removed[1024];
	size_t base;
	unsigned step;

	wb_buffer_init(&seen);
	wb_buffer_init(&again);
	bench_start(&bench);
	site = open_site(&bench, SITE_B);
	CHECK(create(&bench, site, "x", 8) == WB_IDB_OK);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	state_of(&bench, SITE_A, &seen);
	bench_restart(&bench);
	wb_crash_store_fail_reads(bench.disk, EIO);
	snapshot_take(&bench, &before);
	base = wb_crash_store_attempts(bench.disk);
	CHECK(try_site(&bench, SITE_A, &site) == WB_IDB_STOPPED);
	for (step = 0; step < 60U; step++) {
		advance(&bench, 60000U);
		CHECK(try_site(&bench, SITE_A, &site) == WB_IDB_STOPPED);
	}
	CHECK(wb_crash_store_attempts(bench.disk) == base);
	snapshot_take(&bench, &after);
	removed_names(&before, &after, removed, sizeof(removed));
	CHECK(strcmp(removed, "") == 0);
	bench_restart(&bench);
	state_of(&bench, SITE_A, &again);
	CHECK(same_bytes(&seen, &again));
	snapshot_release(&before);
	snapshot_release(&after);
	bench_stop(&bench);
	wb_buffer_release(&seen);
	wb_buffer_release(&again);
}

/* A K whose only M is damaged stays through three starts, writes and all. */
static void
test_damaged_only_key(void)
{
	static const char *const names[] = { "p", "q", "r" };
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	char m[WB_IDB_NAME_MAX];
	char d[WB_IDB_NAME_MAX];
	char removed[1024];
	unsigned boot;

	bench_start(&bench);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	record_name(&bench, SITE_A, 'b', FAKE_K, 1, 0, m);
	record_name(&bench, SITE_A, 'd', FAKE_K, 1, 1, d);
	put_bytes(&bench, m, "damaged");
	put_bytes(&bench, d, "leaf");
	snapshot_take(&bench, &before);
	for (boot = 0; boot < 3U; boot++) {
		bench_restart(&bench);
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, names[boot], boot + 2U) == WB_IDB_OK);
		advance(&bench, WB_IDB_SITE_AGAIN_MS);
		snapshot_take(&bench, &after);
		removed_names(&before, &after, removed, sizeof(removed));
		CHECK(strcmp(removed, "") == 0);
		kept_same(&before, &after, m);
		kept_same(&before, &after, d);
		snapshot_release(&after);
	}
	snapshot_release(&before);
	bench_stop(&bench);
}

/* Two sites of one hash with both C's damaged: each gets its own back from its M's, whichever opens first. */
static void
test_collision_both(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_catalogue catalogue;
	struct snapshot before;
	struct snapshot after;
	struct wb_buffer seen_a;
	struct wb_buffer seen_b;
	struct wb_buffer again;
	char c0[WB_IDB_NAME_MAX];
	char c1[WB_IDB_NAME_MAX];
	char removed[1024];
	int order;
	int turn;
	const char *key;

	wb_buffer_init(&seen_a);
	wb_buffer_init(&seen_b);
	wb_buffer_init(&again);
	for (order = 0; order < 2; order++) {
		bench_start(&bench);
		bench.forced_hash = COLLIDE_HASH;
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
		site = open_site(&bench, SITE_B);
		CHECK(create(&bench, site, "y", 2) == WB_IDB_OK);
		state_of(&bench, SITE_A, &seen_a);
		state_of(&bench, SITE_B, &seen_b);
		bench_restart(&bench);
		catalogue_name(&bench, SITE_A, 0, c0);
		catalogue_name(&bench, SITE_A, 1, c1);
		put_bytes(&bench, c0, "damaged");
		put_bytes(&bench, c1, "damaged");
		snapshot_take(&bench, &before);
		for (turn = 0; turn < 2; turn++) {
			key = (turn == order) ? SITE_A : SITE_B;
			state_of(&bench, key, &again);
			CHECK(same_bytes(turn == order ? &seen_a : &seen_b, &again));
		}
		CHECK(count_records(&bench, "c-") == 2);
		wb_idb_catalogue_init(&catalogue);
		CHECK(read_catalogue(&bench, c0, &catalogue) != 0);
		wb_idb_catalogue_release(&catalogue);
		CHECK(read_catalogue(&bench, c1, &catalogue) != 0);
		wb_idb_catalogue_release(&catalogue);
		bench_restart(&bench);
		state_of(&bench, SITE_A, &again);
		CHECK(same_bytes(&seen_a, &again));
		state_of(&bench, SITE_B, &again);
		CHECK(same_bytes(&seen_b, &again));
		snapshot_take(&bench, &after);
		removed_names(&before, &after, removed, sizeof(removed));
		CHECK(strcmp(removed, "") == 0);
		snapshot_release(&before);
		snapshot_release(&after);
		bench_stop(&bench);
	}
	wb_buffer_release(&seen_a);
	wb_buffer_release(&seen_b);
	wb_buffer_release(&again);
}

/* What a delete that was cut left (a K with no M) goes once a write has succeeded, and nothing else. */
static void
test_leftovers(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	char d[WB_IDB_NAME_MAX];
	char e[WB_IDB_NAME_MAX];
	char a[WB_IDB_NAME_MAX];
	char removed[1024];
	char expected[1024];

	bench_start(&bench);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	bench_restart(&bench);
	record_name(&bench, SITE_A, 'a', FAKE_K, 1, 1, a);
	record_name(&bench, SITE_A, 'd', FAKE_K, 1, 1, d);
	record_name(&bench, SITE_A, 'e', FAKE_K, 1, 1, e);
	put_bytes(&bench, a, "log");
	put_bytes(&bench, d, "leaf");
	put_bytes(&bench, e, "value");
	snapshot_take(&bench, &before);
	site = open_site(&bench, SITE_A);
	settle(&bench);
	snapshot_take(&bench, &after);
	removed_names(&before, &after, removed, sizeof(removed));
	CHECK(strcmp(removed, "") == 0);
	snapshot_release(&after);
	CHECK(create(&bench, site, "y", 2) == WB_IDB_OK);
	advance(&bench, WB_IDB_SITE_AGAIN_MS);
	snapshot_take(&bench, &after);
	removed_names(&before, &after, removed, sizeof(removed));
	snprintf(expected, sizeof(expected), "%s %s %s ", a, d, e);
	CHECK(strcmp(removed, expected) == 0);
	snapshot_release(&before);
	snapshot_release(&after);
	bench_stop(&bench);
}

/* A database whose D's are written and whose M is not yet: another site of the hash opens and its D's stay. */
static void
test_making(void)
{
	struct bench bench;
	struct wb_idb_site *site_a;
	struct wb_idb_site *site_b;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct answer answer;
	struct wb_buffer seen;
	struct wb_buffer again;
	size_t leaves;
	unsigned round;

	wb_buffer_init(&seen);
	wb_buffer_init(&again);
	bench_start(&bench);
	bench.forced_hash = COLLIDE_HASH;
	site_a = open_site(&bench, SITE_A);
	CHECK(create(&bench, site_a, "x", 1) == WB_IDB_OK);
	state_of(&bench, SITE_A, &seen);
	bench_stop(&bench);

	bench_start(&bench);
	bench.forced_hash = COLLIDE_HASH;
	site_a = open_site(&bench, SITE_A);
	CHECK(create_begin(site_a, "x", 1, &database, &transaction) == WB_IDB_OK);
	memset(&answer, 0, sizeof(answer));
	wb_idb_transaction_commit(transaction, commit_done, &answer);
	/* The store runs one step of the commit at a time until the D's are on the disk. */
	leaves = 0;
	for (round = 0; round < 8U && leaves == 0; round++) {
		wb_idb_store_run(bench.store);
		wb_storage_queue_flush(bench.queue);
		leaves = count_records(&bench, "d-");
	}
	CHECK(leaves != 0);
	CHECK(count_records(&bench, "b-") == 0);
	site_b = open_site(&bench, SITE_B);
	CHECK(create(&bench, site_b, "y", 2) == WB_IDB_OK);
	settle(&bench);
	CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
	CHECK(wb_idb_site_created(site_a, database, answer.result) == WB_IDB_OK);
	wb_idb_site_leave(site_a, database);
	advance(&bench, WB_IDB_SITE_AGAIN_MS);
	bench_restart(&bench);
	bench.forced_hash = COLLIDE_HASH;
	state_of(&bench, SITE_A, &again);
	CHECK(same_bytes(&seen, &again));
	bench_stop(&bench);
	wb_buffer_release(&seen);
	wb_buffer_release(&again);
}

/* A rebuild whose C cannot be written stops, having removed nothing, and the next open rebuilds. */
static void
test_write_fails(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	struct wb_buffer seen;
	struct wb_buffer again;
	char c_a[WB_IDB_NAME_MAX];
	char removed[1024];
	size_t base;

	wb_buffer_init(&seen);
	wb_buffer_init(&again);
	bench_start(&bench);
	site = open_site(&bench, SITE_A);
	CHECK(create(&bench, site, "x", 1) == WB_IDB_OK);
	state_of(&bench, SITE_A, &seen);
	bench_restart(&bench);
	catalogue_name(&bench, SITE_A, 0, c_a);
	wb_crash_store_take(bench.disk, BROWSER_STORAGE_INDEXED, c_a);
	snapshot_take(&bench, &before);
	base = wb_crash_store_attempts(bench.disk);
	wb_crash_store_fail_at(bench.disk, base, 1, ENOSPC);
	CHECK(try_site(&bench, SITE_A, &site) == WB_IDB_STOPPED);
	CHECK(count_records(&bench, "c-") == 0);
	snapshot_take(&bench, &after);
	removed_names(&before, &after, removed, sizeof(removed));
	CHECK(strcmp(removed, "") == 0);
	state_of(&bench, SITE_A, &again);
	CHECK(same_bytes(&seen, &again));
	CHECK(count_records(&bench, "c-") == 1);
	snapshot_release(&before);
	snapshot_release(&after);
	bench_stop(&bench);
	wb_buffer_release(&seen);
	wb_buffer_release(&again);
}

#else

/* The disk each operation of the allocation test starts from. */
static void
alloc_prepare(
	struct bench *bench,
	int operation)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_units units;
	char c_a[WB_IDB_NAME_MAX];
	char name[WB_IDB_NAME_MAX];
	uint64_t k;
	uint64_t older;
	int present;

	if (operation == 0) {
		bench_start(bench);
		site = open_site(bench, SITE_A);
		CHECK(create(bench, site, "x", 1) == WB_IDB_OK);

		/* A C to rebuild: a database set aside, one made again under its name and a damaged one. */
		units_of(&units, "x");
		database = NULL;
		present = 0;
		CHECK(wb_idb_site_database(site, &units, &database, &present) == WB_IDB_OK);
		wb_units_release(&units);
		CHECK(wb_idb_site_set_aside(site, database) == WB_IDB_OK);
		wb_idb_site_leave(site, database);
		settle(bench);
		CHECK(create(bench, site, "x", 9) == WB_IDB_OK);
		CHECK(create(bench, site, "y", 2) == WB_IDB_OK);
		add_record(bench, SITE_A, "x", 7);
		bench_restart(bench);
		catalogue_name(bench, SITE_A, 0, c_a);
		k = catalogue_k(bench, c_a);
		put_bytes(bench, c_a, "damaged");
		record_name(bench, SITE_A, 'b', k, 3, 0, name);
		put_bytes(bench, name, "damaged");
		return;
	}

	/* A sweep: a leftover to remove and an older K to set aside. */
	two_keys(bench, 1, &older, &k);
	record_name(bench, SITE_A, 'd', FAKE_K, 1, 1, name);
	put_bytes(bench, name, "leftover");
}

/* Every allocation of a rebuild and of a sweep failing, one at a time: the same in the end, and nothing leaks. */
static void
test_alloc_failures(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct snapshot before;
	struct snapshot after;
	struct wb_buffer done;
	struct wb_buffer seen;
	char c_a[WB_IDB_NAME_MAX];
	char list[256];
	char expected[256];
	char removed[1024];
	char leftover[WB_IDB_NAME_MAX];
	char left[1024];
	enum wb_idb_result result;
	size_t fail_at;
	size_t calls;
	size_t live;
	uint64_t k;
	int operation;
	unsigned points;
	unsigned given;
	unsigned failed;
	unsigned i;

	wb_buffer_init(&done);
	wb_buffer_init(&seen);
	CHECK(wb_buffer_reserve(&done, 1048576U) == 0);
	CHECK(wb_buffer_reserve(&seen, 1048576U) == 0);
	points = 0;
	given = 0;
	failed = test_failures;
	for (operation = 0; operation < 2 && test_failures == failed; operation++) {
		/* The state a run without failures ends in. */
		alloc_prepare(&bench, operation);
		site = open_site(&bench, SITE_A);
		CHECK(create(&bench, site, "w", 6) == WB_IDB_OK);
		advance(&bench, WB_IDB_SITE_AGAIN_MS);
		bench_restart(&bench);
		state_of(&bench, SITE_A, &done);
		catalogue_name(&bench, SITE_A, 0, c_a);
		k = catalogue_k(&bench, c_a);
		aside_listing(&bench, c_a, k, expected, sizeof(expected));
		record_name(&bench, SITE_A, 'd', FAKE_K, 1, 1, leftover);
		bench_stop(&bench);

		for (fail_at = 1; test_failures == failed; fail_at++) {
			live = alloc_live_now();
			alloc_prepare(&bench, operation);
			snapshot_take(&bench, &before);
			alloc_arm(fail_at);
			result = try_site(&bench, SITE_A, &site);
			settle(&bench);
			for (i = 0; i < 3U; i++)
				advance(&bench, WB_IDB_SITE_AGAIN_MS);
			calls = alloc_disarm();
			if (result != WB_IDB_OK)
				given++;

			/* A later run, with no failure, ends the same. */
			bench_restart(&bench);
			site = open_site(&bench, SITE_A);
			CHECK(create(&bench, site, "w", 6) == WB_IDB_OK);
			advance(&bench, WB_IDB_SITE_AGAIN_MS);
			bench_restart(&bench);
			state_of(&bench, SITE_A, &seen);
			CHECK(same_bytes(&seen, &done));
			aside_listing(&bench, c_a, catalogue_k(&bench, c_a), list, sizeof(list));
			CHECK(strcmp(list, expected) == 0);
			snapshot_take(&bench, &after);
			removed_names(&before, &after, removed, sizeof(removed));
			left[0] = '\0';
			if (operation != 0)
				snprintf(left, sizeof(left), "%s ", leftover);
			CHECK(strcmp(removed, left) == 0);
			snapshot_release(&before);
			snapshot_release(&after);
			bench_stop(&bench);
			CHECK(alloc_live_now() == live);
			if (calls < fail_at)
				break;
			points++;
		}
	}
	printf("rebuild and sweep: %u allocation points, %u opens given up\n", points, given);
	wb_buffer_release(&done);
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
