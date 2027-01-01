/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests making room in IndexedDB (storage/indexed-site.c): what is removed and
 * in which order, that a site removed is whole or empty through every cut,
 * failure and placed-and-failed change, the 30 days of a database set aside,
 * and what estimate tells, over the crash store behind the real queue.  Each
 * removal is checked by the whole set of record names before and after.
 */

#include "storage/indexed-catalogue.h"
#include "storage/indexed-database.h"
#include "storage/indexed-io.h"
#include "storage/indexed-key.h"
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
#define SITE_E		"https://e.example"
#define SITE_P		"https://p.example"
#define SITE_Q		"https://q.example"
#define SITE_R		"https://r.example"
#define SITE_S		"https://s.example"

/* Long strings are kept in V records, short ones inside their leaf. */
#define LONG_LENGTH	40000U
#define SHORT_LENGTH	10U
#define MEDIUM_LENGTH	100000U
#define HUGE_LENGTH	1100000U

#define GIB		(UINT64_C(1024) * 1024U * 1024U)
#define MIB		(UINT64_C(1024) * 1024U)
#define DAY		UINT64_C(86400000)

/* The bytes that make everything that may go, go. */
#define EVERYTHING	(UINT64_C(1) << 40)

/* The most failures printed. */
#define PRINT_MAX	30U

/* The most records of the disk of a test, and catalogues of one hash. */
#define NAMES_MAX	1024U
#define NUMBERS_MAX	4U

/* The bench: the store of records, the queue and the sites. */
struct bench {
	struct wb_crash_store *disk;
	struct wb_storage_queue *queue;		/* NULL in memory only */
	struct wb_idb_store *store;
	uint64_t now_ms;
	uint64_t random;
	int memory;
	int collide;				/* SITE_C has the hash of SITE_B */
	unsigned evicted;			/* notes of a site removed */
};

/* The answer of one commit. */
struct answer {
	int told;
	enum wb_idb_result result;
};

/* The names of the records of the disk at one time. */
struct names {
	char items[NAMES_MAX][WB_IDB_NAME_MAX];
	size_t count;
};

/* One database of a site as its C names it: the records under (h, k, database). */
struct ident {
	uint64_t h;
	uint64_t k;
	uint64_t database;		/* 0: every one of k */
};

/* The sites of the scenario of the every-change test. */
struct pair {
	struct ident victim;		/* x of A */
	struct ident old;		/* the database A set aside */
	struct ident keep;		/* x of E */
	struct names full;		/* before anything was removed */
};

static unsigned test_checks;
static unsigned test_failures;
#ifndef INDEXED_TEST_ALLOC_HOOK
static struct names names_before;
static struct names names_after;
static struct pair pair;
#endif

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
static void test_alloc_make_room(void);
static void test_alloc_estimate(void);
#else
static void test_order(void);
static void test_every_change(void);
static void test_aside_cut(void);
static void test_same_hash(void);
static void test_held_down(void);
static void test_disk_full(void);
static void test_unread_after_write(void);
static void test_thirty_days(void);
static void test_clock_doubted(void);
static void clock_round(uint64_t day, int removed);
static void test_idle_site(void);
static void test_estimate(void);
static void run_change(unsigned mode, size_t at, size_t *changes);
static void check_victim(struct bench *bench);
static void build_expiry(struct bench *bench, struct ident *old_a, struct ident *old_b, struct ident *old_c);
static uint64_t used_of(struct bench *bench, const char *key);
static void damage_record(struct bench *bench, const char *name);
static void set_version(struct bench *bench, const char *name, uint32_t version);
static void m_name(const struct ident *ident, char *out);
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
static struct wb_idb_database *make_database(struct bench *bench, struct wb_idb_site *site, const char *name);
static struct wb_idb_database *open_database(struct wb_idb_site *site, const char *name);
static struct wb_idb_database *find_database(struct wb_idb_site *site, const char *name, int *present);
static struct wb_idb_transaction *open_write(struct wb_idb_database *database);
static enum wb_idb_result put_string(struct wb_idb_transaction *transaction, uint32_t key, size_t length);
static enum wb_idb_result add_committed(struct bench *bench, struct wb_idb_database *database, uint32_t key, size_t length);
static unsigned records_of(struct wb_idb_database *database);
static int c_read(struct bench *bench, const char *key, struct wb_idb_catalogue *catalogue, char *name);
static struct ident ident_of(struct bench *bench, const char *key, const char *database);
static void build_site(struct bench *bench, const char *key, int aside, struct ident *main_ident, struct ident *old_ident);
static void snapshot(struct bench *bench, struct names *names);
static int snapshot_add(void *context, unsigned space, const char *name, const unsigned char *bytes, size_t length);
static int names_has(const struct names *names, const char *name);
static int ident_of_name(const struct ident *ident, const char *name);
static void check_names(const struct names *before, const struct names *after, const struct ident *gone, size_t count, unsigned line);
static unsigned count_of(const struct names *names, const struct ident *ident);

#define CHECK_NAMES(before, after, gone, count) check_names((before), (after), (gone), (count), __LINE__)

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
	test_alloc_make_room();
	test_alloc_estimate();
#else
	test_order();
	test_every_change();
	test_aside_cut();
	test_same_hash();
	test_held_down();
	test_disk_full();
	test_unread_after_write();
	test_thirty_days();
	test_clock_doubted();
	test_idle_site();
	test_estimate();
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

/* The hash of the engine; with collide, SITE_C's is SITE_B's. */
static uint64_t
bench_hash(
	void *context,
	const unsigned char *bytes,
	size_t length)
{
	struct bench *bench;

	bench = context;
	if (bench->collide != 0 && length == strlen(SITE_C) && memcmp(bytes, SITE_C, length) == 0)
		return wb_storage_hash((const unsigned char *)SITE_B, strlen(SITE_B));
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

/* Counts the notes of a site removed. */
static void
bench_note(
	void *context,
	int what,
	const struct wb_buffer *site,
	const struct wb_units *name)
{
	struct bench *bench;

	bench = context;
	if (what != WB_IDB_NOTE_EVICTED)
		return;
	CHECK(site != NULL);
	CHECK(name == NULL);
	bench->evicted++;
}

/* Starts a bench with an empty disk, or one in memory only. */
static void
bench_start(
	struct bench *bench,
	int memory)
{
	int collide;

	collide = 0;
	memset(bench, 0, sizeof(*bench));
	bench->collide = collide;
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

/* Starts the engine again over the same records, with no fault left. */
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

/* Makes a database of a name with one store "s"; it is left open. */
static struct wb_idb_database *
make_database(
	struct bench *bench,
	struct wb_idb_site *site,
	const char *name)
{
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct wb_idb_store_shape shape;
	struct wb_units units;
	enum wb_idb_result result;
	uint32_t store;

	units_of(&units, name);
	database = NULL;
	CHECK(wb_idb_site_new(site, &units, &database) == WB_IDB_OK);
	wb_units_release(&units);
	if (database == NULL)
		return NULL;
	transaction = NULL;
	CHECK(wb_idb_upgrade_open(database, 1, &transaction) == WB_IDB_OK);
	memset(&shape, 0, sizeof(shape));
	units_of(&shape.name, "s");
	shape.path.kind = WB_IDB_PATH_NONE;
	wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
	store = 0;
	CHECK(wb_idb_upgrade_store_new(transaction, &shape, &store) == WB_IDB_OK);
	wb_units_release(&shape.name);
	result = commit(bench, transaction);
	CHECK(result == WB_IDB_OK);
	CHECK(wb_idb_site_created(site, database, result) == WB_IDB_OK);
	if (bench->memory == 0)
		settle(bench);
	return database;
}

/* The database of a name, which must be there. */
static struct wb_idb_database *
open_database(
	struct wb_idb_site *site,
	const char *name)
{
	struct wb_idb_database *database;
	int present;

	database = find_database(site, name, &present);
	CHECK(present == 1);
	CHECK(database != NULL);
	return database;
}

/* The database of a name when the site has one. */
static struct wb_idb_database *
find_database(
	struct wb_idb_site *site,
	const char *name,
	int *present)
{
	struct wb_idb_database *database;
	struct wb_units units;

	units_of(&units, name);
	database = NULL;
	*present = 0;
	CHECK(wb_idb_site_database(site, &units, &database, present) == WB_IDB_OK);
	wb_units_release(&units);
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

/* Reads the C of a storage key from the disk into an initialized catalogue; 0 when there is none. */
static int
c_read(
	struct bench *bench,
	const char *key,
	struct wb_idb_catalogue *catalogue,
	char *name)
{
	unsigned char *bytes;
	size_t length;
	uint64_t h;
	unsigned number;
	int found;

	h = bench_hash(bench, (const unsigned char *)key, strlen(key));
	flush(bench);
	for (number = 0; number < NUMBERS_MAX; number++) {
		snprintf(name, WB_IDB_NAME_MAX, "c-%016llx-%x", (unsigned long long)h, number);
		found = 0;
		ALLOC_PAUSE();
		CHECK(wb_crash_store_get(bench->disk, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
		if (found == 0) {
			ALLOC_RESUME();
			continue;
		}
		CHECK(wb_idb_catalogue_read(bytes, length, catalogue) == 0);
		free(bytes);
		ALLOC_RESUME();
		if (catalogue->site.length == strlen(key) && memcmp(catalogue->site.data, key, strlen(key)) == 0)
			return 1;
	}
	return 0;
}

/* The records of the database of a name of a storage key, as its C lists it. */
static struct ident
ident_of(
	struct bench *bench,
	const char *key,
	const char *database)
{
	const struct wb_idb_catalogue_database *listed;
	struct wb_idb_catalogue catalogue;
	struct wb_units units;
	struct ident ident;
	char name[WB_IDB_NAME_MAX];
	size_t i;

	memset(&ident, 0, sizeof(ident));
	wb_idb_catalogue_init(&catalogue);
	CHECK(c_read(bench, key, &catalogue, name) == 1);
	ident.h = bench_hash(bench, (const unsigned char *)key, strlen(key));
	ident.k = catalogue.k;
	units_of(&units, database);
	for (i = 0; i < catalogue.databases.count; i++) {
		listed = wb_vector_at(&catalogue.databases, i);
		if (listed->name.length == units.length && memcmp(listed->name.data, units.data, units.length * sizeof(uint16_t)) == 0)
			ident.database = listed->number;
	}
	CHECK(ident.database != 0);
	wb_units_release(&units);
	ALLOC_PAUSE();
	wb_idb_catalogue_release(&catalogue);
	ALLOC_RESUME();
	return ident;
}

/*
 * Makes a site with a database "x" of a huge and a short value, and with aside
 * a database "old" of a long value set aside; both are left.  C says what x
 * takes: a change of 1 MiB or more is written there.
 */
static void
build_site(
	struct bench *bench,
	const char *key,
	int aside,
	struct ident *main_ident,
	struct ident *old_ident)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;

	site = open_site(bench, key);
	database = make_database(bench, site, "x");
	CHECK(add_committed(bench, database, 1, HUGE_LENGTH) == WB_IDB_OK);
	CHECK(add_committed(bench, database, 2, SHORT_LENGTH) == WB_IDB_OK);
	*main_ident = ident_of(bench, key, "x");
	wb_idb_site_leave(site, database);
	if (aside != 0) {
		database = make_database(bench, site, "old");
		CHECK(add_committed(bench, database, 1, LONG_LENGTH) == WB_IDB_OK);
		*old_ident = ident_of(bench, key, "old");
		CHECK(wb_idb_site_set_aside(site, database) == WB_IDB_OK);
		wb_idb_site_leave(site, database);
	}
	advance(bench, 10000);
}

/* Takes the names of every record of the disk. */
static void
snapshot(
	struct bench *bench,
	struct names *names)
{
	flush(bench);
	names->count = 0;
	ALLOC_PAUSE();
	CHECK(wb_crash_store_foreach(bench->disk, BROWSER_STORAGE_INDEXED, snapshot_add, names) == 0);
	ALLOC_RESUME();
}

/* Adds one name. */
static int
snapshot_add(
	void *context,
	unsigned space,
	const char *name,
	const unsigned char *bytes,
	size_t length)
{
	struct names *names;

	(void)space;
	(void)bytes;
	(void)length;
	names = context;
	if (names->count >= NAMES_MAX) {
		CHECK(0);
		return 0;
	}
	snprintf(names->items[names->count], WB_IDB_NAME_MAX, "%s", name);
	names->count++;
	return 0;
}

/* Tells whether a name is there. */
static int
names_has(
	const struct names *names,
	const char *name)
{
	size_t i;

	for (i = 0; i < names->count; i++) {
		if (strcmp(names->items[i], name) == 0)
			return 1;
	}
	return 0;
}

/* Tells whether a name is of a record of an ident; a C never is. */
static int
ident_of_name(
	const struct ident *ident,
	const char *name)
{
	struct wb_idb_name read;

	if (wb_idb_name_read(name, &read) != 0 || read.kind == 'c')
		return 0;
	if (read.h != ident->h || read.k != ident->k)
		return 0;
	return ident->database == 0 || read.database == ident->database;
}

/*
 * Checks that exactly the records of the idents of gone left, every other name
 * stayed and none came, and that each ident had a record.
 */
static void
check_names(
	const struct names *before,
	const struct names *after,
	const struct ident *gone,
	size_t count,
	unsigned line)
{
	size_t matched;
	size_t i;
	size_t j;
	int expected;
	int present;

	for (j = 0; j < count; j++) {
		matched = count_of(before, &gone[j]);
		test_check(matched > 0, "an ident expected gone has a record", line);
	}
	for (i = 0; i < before->count; i++) {
		expected = 0;
		for (j = 0; j < count; j++) {
			if (ident_of_name(&gone[j], before->items[i]) != 0)
				expected = 1;
		}
		present = names_has(after, before->items[i]);
		if (present == expected) {
			printf("name %s %s\n", before->items[i], expected != 0 ? "stayed" : "left");
			test_check(0, "names as expected", line);
		}
		test_checks++;
	}
	for (i = 0; i < after->count; i++) {
		present = names_has(before, after->items[i]);
		if (present == 0) {
			printf("name %s came\n", after->items[i]);
			test_check(0, "no new name", line);
		}
	}
}

/* The number of names of an ident. */
static unsigned
count_of(
	const struct names *names,
	const struct ident *ident)
{
	unsigned count;
	size_t i;

	count = 0;
	for (i = 0; i < names->count; i++) {
		if (ident_of_name(ident, names->items[i]) != 0)
			count++;
	}
	return count;
}

#ifndef INDEXED_TEST_ALLOC_HOOK

/* The bytes the C of a storage key lists, its set-asides included. */
static uint64_t
used_of(
	struct bench *bench,
	const char *key)
{
	const struct wb_idb_catalogue_database *listed;
	const struct wb_idb_catalogue_aside *aside;
	struct wb_idb_catalogue catalogue;
	char name[WB_IDB_NAME_MAX];
	uint64_t used;
	size_t i;

	used = 0;
	wb_idb_catalogue_init(&catalogue);
	CHECK(c_read(bench, key, &catalogue, name) == 1);
	for (i = 0; i < catalogue.databases.count; i++) {
		listed = wb_vector_at(&catalogue.databases, i);
		used += listed->used;
	}
	for (i = 0; i < catalogue.aside.count; i++) {
		aside = wb_vector_at(&catalogue.aside, i);
		if (aside->used_known != 0)
			used += aside->used;
	}
	wb_idb_catalogue_release(&catalogue);
	return used;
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

/* The name of the M of an ident. */
static void
m_name(
	const struct ident *ident,
	char *out)
{
	struct wb_idb_name name;

	memset(&name, 0, sizeof(name));
	name.kind = 'b';
	name.h = ident->h;
	name.k = ident->k;
	name.database = ident->database;
	wb_idb_name_write(&name, out);
}

/*
 * A full limit: the set-asides go first, the oldest first and only while more
 * is needed, then the sites used longest ago; a site open and the calling one
 * stay.
 */
static void
test_order(void)
{
	static const char *const keys[] = { SITE_D, SITE_A, SITE_B, SITE_C };
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *held;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct ident main_ident[4];
	struct ident old_ident[4];
	struct ident keep_ident;
	struct ident gone[2];
	uint64_t used;
	uint64_t freed;
	uint64_t aside_a;
	uint64_t short_by;
	size_t i;

	/* D is the oldest, then A, B and C; A and B set a database aside. */
	bench_start(&bench, 0);
	for (i = 0; i < 4U; i++) {
		site = open_site(&bench, keys[i]);
		database = make_database(&bench, site, "x");
		CHECK(add_committed(&bench, database, 1, HUGE_LENGTH) == WB_IDB_OK);
		main_ident[i] = ident_of(&bench, keys[i], "x");
		wb_idb_site_leave(site, database);
		if (i == 1U || i == 2U) {
			database = make_database(&bench, site, "old");
			CHECK(add_committed(&bench, database, 1, LONG_LENGTH) == WB_IDB_OK);
			old_ident[i] = ident_of(&bench, keys[i], "old");
			CHECK(wb_idb_site_set_aside(site, database) == WB_IDB_OK);
			wb_idb_site_leave(site, database);
		}
		advance(&bench, DAY);
	}
	site = open_site(&bench, SITE_E);
	database = make_database(&bench, site, "x");
	CHECK(add_committed(&bench, database, 1, SHORT_LENGTH) == WB_IDB_OK);
	keep_ident = ident_of(&bench, SITE_E, "x");
	advance(&bench, 10000);

	/* A free space that leaves 10,000 bytes past what is kept. */
	used = used_of(&bench, SITE_E);
	for (i = 0; i < 4U; i++)
		used += used_of(&bench, keys[i]);
	aside_a = used_of(&bench, SITE_A);
	wb_crash_store_set_space(bench.disk, 4U * used + 5U * 10000U, 0);
	bench_restart(&bench);
	site = open_site(&bench, SITE_D);
	held = open_database(site, "x");
	site = open_site(&bench, SITE_E);
	database = open_database(site, "x");
	settle(&bench);
	CHECK(database->room->budget->held_down == 0);

	/* A long value is refused for the whole limit: A's set-aside is enough. */
	transaction = open_write(database);
	CHECK(put_string(transaction, 10, LONG_LENGTH) == WB_IDB_FULL);
	short_by = wb_idb_store_short_by(bench.store);
	CHECK(short_by > 0);
	CHECK(short_by <= LONG_LENGTH);
	wb_idb_transaction_abort(transaction);
	settle(&bench);
	snapshot(&bench, &names_before);
	freed = wb_idb_store_make_room(bench.store, site, short_by, 1);
	snapshot(&bench, &names_after);
	CHECK(freed >= short_by);
	CHECK(freed < 2U * (uint64_t)LONG_LENGTH);
	CHECK(wb_idb_store_short_by(bench.store) == 0);
	gone[0] = old_ident[1];
	CHECK_NAMES(&names_before, &names_after, gone, 1);
	CHECK(bench.evicted == 0);
	CHECK(add_committed(&bench, database, 10, LONG_LENGTH) == WB_IDB_OK);

	/* A larger one needs B's set-aside and then A, the oldest site not open. */
	transaction = open_write(database);
	CHECK(put_string(transaction, 11, 4U * MEDIUM_LENGTH) == WB_IDB_FULL);
	short_by = wb_idb_store_short_by(bench.store);
	CHECK(short_by > 2U * (uint64_t)LONG_LENGTH);
	CHECK(short_by < HUGE_LENGTH);
	wb_idb_transaction_abort(transaction);
	settle(&bench);
	snapshot(&bench, &names_before);
	freed = wb_idb_store_make_room(bench.store, site, short_by, 1);
	snapshot(&bench, &names_after);
	CHECK(freed >= short_by);
	CHECK(freed >= HUGE_LENGTH);
	gone[0] = old_ident[2];
	gone[1] = main_ident[1];
	gone[1].database = 0;
	CHECK_NAMES(&names_before, &names_after, gone, 2);
	CHECK(bench.evicted == 1);
	CHECK(records_of(held) == 1);
	CHECK(add_committed(&bench, database, 11, 4U * MEDIUM_LENGTH) == WB_IDB_OK);
	CHECK(aside_a > 0);
	CHECK(count_of(&names_after, &keep_ident) > 0);

	/* Everything: B and C go, D is open and E calls. */
	snapshot(&bench, &names_before);
	freed = wb_idb_store_make_room(bench.store, site, EVERYTHING, 1);
	snapshot(&bench, &names_after);
	CHECK(freed >= 2U * (uint64_t)HUGE_LENGTH);
	gone[0] = main_ident[2];
	gone[0].database = 0;
	gone[1] = main_ident[3];
	gone[1].database = 0;
	CHECK_NAMES(&names_before, &names_after, gone, 2);
	CHECK(bench.evicted == 3);

	/* What was removed opens empty; what was not holds. */
	bench_restart(&bench);
	for (i = 1; i < 4U; i++) {
		site = open_site(&bench, keys[i]);
		(void)find_database(site, "x", &(int){ 0 });
		CHECK(wb_idb_site_count(site) == 0);
	}
	site = open_site(&bench, SITE_D);
	database = open_database(site, "x");
	CHECK(records_of(database) == 1);
	bench_stop(&bench);
}

/* The sites of one scenario of the every-change test: A with a set-aside, E that calls. */
static void
build_pair(
	struct bench *bench)
{
	struct ident unused;

	bench_start(bench, 0);
	build_site(bench, SITE_A, 1, &pair.victim, &pair.old);
	build_site(bench, SITE_E, 0, &pair.keep, &unused);
	bench_restart(bench);
	advance(bench, DAY);
}

/*
 * One make_room with a fault at its at-th change: 0 a cut, 1 a cut that loses
 * part of what no flush covered, 2 a failure, 3 a change placed and told
 * failed; changes counts those of a run with no fault.
 */
static void
run_change(
	unsigned mode,
	size_t at,
	size_t *changes)
{
	struct bench bench;
	struct wb_idb_site *site;
	size_t base;

	build_pair(&bench);
	site = open_site(&bench, SITE_E);
	settle(&bench);
	snapshot(&bench, &pair.full);
	base = wb_crash_store_attempts(bench.disk);
	if (changes == NULL) {
		if (mode == 1U)
			wb_crash_store_cut_any(bench.disk, 1U << BROWSER_STORAGE_INDEXED, (uint64_t)at * 977U + 1U);
		if (mode <= 1U)
			wb_crash_store_stop_at(bench.disk, base + at);
		if (mode == 2U)
			wb_crash_store_fail_at(bench.disk, base + at, 1, EIO);
		if (mode == 3U)
			wb_crash_store_fail_placed(bench.disk, base + at, EIO);
	}
	(void)wb_idb_store_make_room(bench.store, site, EVERYTHING, 1);
	flush(&bench);
	if (changes != NULL) {
		*changes = wb_crash_store_attempts(bench.disk) - base;
		CHECK(bench.evicted == 1);
	} else {
		/* What follows the fault runs, then the power goes (a later write sends removes). */
		if (mode >= 2U)
			settle(&bench);
		if (mode == 1U)
			wb_crash_store_cut_now(bench.disk);
	}
	check_victim(&bench);
	bench_stop(&bench);
}

/* After a start: A is whole or empty, never half, and writes and holds again. */
static void
check_victim(
	struct bench *bench)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_catalogue catalogue;
	struct ident none;
	char name[WB_IDB_NAME_MAX];
	unsigned whole;
	unsigned records;
	size_t i;
	int present;

	bench_restart(bench);

	/* What the disk says before the site is read. */
	wb_idb_catalogue_init(&catalogue);
	CHECK(c_read(bench, SITE_A, &catalogue, name) == 1);
	whole = catalogue.databases.count > 0;
	wb_idb_catalogue_release(&catalogue);
	snapshot(bench, &names_after);
	for (i = 0; whole != 0 && i < pair.full.count; i++) {
		if (ident_of_name(&pair.victim, pair.full.items[i]) != 0)
			CHECK(names_has(&names_after, pair.full.items[i]) == 1);
	}

	/* What it opens. */
	site = open_site(bench, SITE_A);
	database = find_database(site, "x", &present);
	CHECK(present == (int)whole);
	records = 0;
	if (present != 0) {
		records = records_of(database);
		CHECK(records == 2);
		CHECK(add_committed(bench, database, 3, SHORT_LENGTH) == WB_IDB_OK);
	} else {
		database = make_database(bench, site, "x");
		CHECK(add_committed(bench, database, 3, SHORT_LENGTH) == WB_IDB_OK);
	}
	advance(bench, 10000);

	/* Written, closed and opened again, it is the same; no record of the old one is left when empty. */
	bench_restart(bench);
	site = open_site(bench, SITE_A);
	database = open_database(site, "x");
	CHECK(records_of(database) == records + 1U);
	advance(bench, 10000);
	if (whole == 0) {
		none = pair.victim;
		snapshot(bench, &names_after);
		CHECK(count_of(&names_after, &none) == 0);
	}

	/* E was not touched. */
	site = open_site(bench, SITE_E);
	database = open_database(site, "x");
	CHECK(records_of(database) == 2);
}

/* A cut, a failure and a placed failure at every change of a removal leave A whole or empty. */
static void
test_every_change(void)
{
	size_t changes;
	size_t at;
	unsigned mode;

	changes = 0;
	run_change(0, 0, &changes);
	CHECK(changes >= 6U);
	for (mode = 0; mode < 4U; mode++) {
		for (at = 0; at < changes && test_failures == 0; at++)
			run_change(mode, at, NULL);
		if (test_failures != 0)
			printf("every change: mode %u at %zu\n", mode, at - 1U);
	}
	printf("every change: %zu changes, 4 modes\n", changes);
}

/*
 * A cut at every change of a set-aside's removal and of a site's, then C lost:
 * what is rebuilt from the M records has each database whole or not at all.
 */
static void
test_aside_cut(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_catalogue catalogue;
	char c_name[WB_IDB_NAME_MAX];
	uint64_t bytes;
	size_t base;
	size_t changes;
	size_t at;
	unsigned sites;
	int present;

	for (sites = 0; sites < 2U; sites++) {
		bytes = sites != 0 ? EVERYTHING : 1U;
		changes = 0;
		for (at = 0; at <= changes && test_failures == 0; at++) {
			build_pair(&bench);
			site = open_site(&bench, SITE_E);
			settle(&bench);
			base = wb_crash_store_attempts(bench.disk);
			if (at > 0)
				wb_crash_store_stop_at(bench.disk, base + at - 1U);
			(void)wb_idb_store_make_room(bench.store, site, bytes, (int)sites);
			flush(&bench);
			if (at == 0) {
				changes = wb_crash_store_attempts(bench.disk) - base;
				bench_stop(&bench);
				continue;
			}
			wb_idb_catalogue_init(&catalogue);
			CHECK(c_read(&bench, SITE_A, &catalogue, c_name) == 1);
			wb_idb_catalogue_release(&catalogue);
			wb_crash_store_take(bench.disk, BROWSER_STORAGE_INDEXED, c_name);
			bench_restart(&bench);
			site = open_site(&bench, SITE_A);
			database = find_database(site, "x", &present);
			if (present != 0)
				CHECK(records_of(database) == 2);
			CHECK(present != 0 || sites != 0);
			database = find_database(site, "old", &present);
			if (present != 0)
				CHECK(records_of(database) == 1);
			bench_stop(&bench);
		}
		printf("C lost: %zu changes cut\n", changes);
	}
}

/* A site of the same hash: a site goes only while every C of the hash reads right. */
static void
test_same_hash(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct ident main_b;
	struct ident main_c;
	struct ident keep;
	struct ident unused;
	struct wb_idb_catalogue catalogue;
	char c_name[WB_IDB_NAME_MAX];
	uint64_t used_b;
	uint64_t freed;
	unsigned variant;

	for (variant = 0; variant < 4U; variant++) {
		bench_start(&bench, 0);
		bench.collide = 1;
		bench_restart(&bench);
		build_site(&bench, SITE_B, 0, &main_b, &unused);
		advance(&bench, DAY);
		build_site(&bench, SITE_C, 0, &main_c, &unused);
		advance(&bench, DAY);
		build_site(&bench, SITE_E, 0, &keep, &unused);
		CHECK(main_b.h == main_c.h);
		used_b = used_of(&bench, SITE_B);
		wb_idb_catalogue_init(&catalogue);
		CHECK(c_read(&bench, SITE_C, &catalogue, c_name) == 1);
		wb_idb_catalogue_release(&catalogue);
		bench_restart(&bench);
		site = open_site(&bench, SITE_E);
		settle(&bench);
		if (variant == 1U)
			damage_record(&bench, c_name);
		if (variant == 2U)
			CHECK(wb_crash_store_read_fault(bench.disk, c_name, EIO, 0) == 0);
		if (variant == 3U)
			set_version(&bench, c_name, 2);
		snapshot(&bench, &names_before);
		freed = wb_idb_store_make_room(bench.store, site, variant == 0 ? 1U : EVERYTHING, 1);
		snapshot(&bench, &names_after);
		if (variant == 0) {
			CHECK(freed == used_b);
			CHECK_NAMES(&names_before, &names_after, &main_b, 1);
		} else {
			CHECK(freed == 0);
			CHECK_NAMES(&names_before, &names_after, NULL, 0);
		}
		bench_stop(&bench);
	}
}

/* A limit held down to what is kept loses its set-asides but no site. */
static void
test_held_down(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct ident main_a;
	struct ident main_b;
	struct ident keep;
	struct ident gone[2];
	struct ident unused;
	uint64_t asides;
	uint64_t used;
	uint64_t freed;

	bench_start(&bench, 0);
	build_site(&bench, SITE_A, 1, &main_a, &gone[0]);
	build_site(&bench, SITE_B, 1, &main_b, &gone[1]);
	build_site(&bench, SITE_E, 0, &keep, &unused);
	used = used_of(&bench, SITE_A) + used_of(&bench, SITE_B);
	wb_crash_store_set_space(bench.disk, 0, 0);
	bench_restart(&bench);
	site = open_site(&bench, SITE_E);
	settle(&bench);
	snapshot(&bench, &names_before);
	freed = wb_idb_store_make_room(bench.store, site, EVERYTHING, 1);
	snapshot(&bench, &names_after);
	CHECK_NAMES(&names_before, &names_after, gone, 2);
	asides = used - used_of(&bench, SITE_A) - used_of(&bench, SITE_B);
	CHECK(freed >= 2U * (uint64_t)LONG_LENGTH);
	CHECK(asides == 0);
	CHECK(bench.evicted == 0);
	bench_stop(&bench);
}

/*
 * A full disk: the set-asides of unknown bytes and the damaged K's no one owns
 * go; a good K with no C, a newer one and an unreadable one stay.
 */
static void
test_disk_full(void)
{
	static const char *const lost[] = { SITE_P, SITE_Q, SITE_R, SITE_S };
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_catalogue catalogue;
	struct ident main_a;
	struct ident bad;
	struct ident keep;
	struct ident unused;
	struct ident orphan[4];
	struct ident gone[2];
	char name[WB_IDB_NAME_MAX];
	uint64_t freed;
	size_t i;
	int present;

	bench_start(&bench, 0);
	build_site(&bench, SITE_A, 0, &main_a, &unused);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "bad");
	CHECK(add_committed(&bench, database, 1, LONG_LENGTH) == WB_IDB_OK);
	bad = ident_of(&bench, SITE_A, "bad");
	wb_idb_site_leave(site, database);
	for (i = 0; i < 4U; i++)
		build_site(&bench, lost[i], 0, &orphan[i], &unused);
	build_site(&bench, SITE_E, 0, &keep, &unused);

	/* A's bad is set aside with unknown bytes. */
	bench_restart(&bench);
	m_name(&bad, name);
	damage_record(&bench, name);
	site = open_site(&bench, SITE_A);
	(void)find_database(site, "bad", &present);
	CHECK(present == 0);
	advance(&bench, 10000);

	/* P, Q, R and S lose their C; P's M is damaged, R's newer, S's cannot be read. */
	for (i = 0; i < 4U; i++) {
		wb_idb_catalogue_init(&catalogue);
		CHECK(c_read(&bench, lost[i], &catalogue, name) == 1);
		wb_idb_catalogue_release(&catalogue);
		wb_crash_store_take(bench.disk, BROWSER_STORAGE_INDEXED, name);
	}
	m_name(&orphan[0], name);
	damage_record(&bench, name);
	m_name(&orphan[2], name);
	set_version(&bench, name, 2);
	bench_restart(&bench);
	m_name(&orphan[3], name);
	CHECK(wb_crash_store_read_fault(bench.disk, name, EIO, 0) == 0);
	site = open_site(&bench, SITE_E);
	settle(&bench);
	wb_crash_store_fail_writes(bench.disk, ENOSPC);
	snapshot(&bench, &names_before);
	freed = wb_idb_store_make_room(bench.store, site, UINT64_MAX, 0);
	snapshot(&bench, &names_after);
	(void)freed;
	gone[0] = bad;
	gone[1] = orphan[0];
	gone[1].database = 0;
	CHECK_NAMES(&names_before, &names_after, gone, 2);

	/* Once S's M is given up, it still stays. */
	for (i = 0; i < 10U; i++)
		advance(&bench, 10000);
	snapshot(&bench, &names_before);
	(void)wb_idb_store_make_room(bench.store, site, UINT64_MAX, 0);
	snapshot(&bench, &names_after);
	CHECK_NAMES(&names_before, &names_after, NULL, 0);

	/* Q's content comes back when it is opened. */
	bench_restart(&bench);
	site = open_site(&bench, SITE_Q);
	database = open_database(site, "x");
	CHECK(records_of(database) == 2);
	bench_stop(&bench);
}

/*
 * A catalogue write that fails and cannot be read back removes nothing: not
 * when it was placed, nor when it was not.
 */
static void
test_unread_after_write(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_catalogue catalogue;
	struct ident main_a;
	struct ident keep;
	struct ident unused;
	char c_name[WB_IDB_NAME_MAX];
	size_t base;
	uint64_t freed;
	unsigned placed;
	int present;

	for (placed = 0; placed < 2U; placed++) {
		bench_start(&bench, 0);
		build_site(&bench, SITE_A, 0, &main_a, &unused);
		build_site(&bench, SITE_E, 0, &keep, &unused);
		wb_idb_catalogue_init(&catalogue);
		CHECK(c_read(&bench, SITE_A, &catalogue, c_name) == 1);
		wb_idb_catalogue_release(&catalogue);
		bench_restart(&bench);
		site = open_site(&bench, SITE_E);
		settle(&bench);
		base = wb_crash_store_attempts(bench.disk);
		if (placed != 0)
			wb_crash_store_fail_placed(bench.disk, base, EIO);
		else
			wb_crash_store_fail_at(bench.disk, base, 1, EIO);
		wb_crash_store_unread_after_failure(bench.disk, c_name, EIO);
		snapshot(&bench, &names_before);
		freed = wb_idb_store_make_room(bench.store, site, EVERYTHING, 1);
		settle(&bench);
		snapshot(&bench, &names_after);
		CHECK(freed == 0);
		CHECK(bench.evicted == 0);
		CHECK_NAMES(&names_before, &names_after, NULL, 0);
		CHECK(wb_crash_store_attempts(bench.disk) == base + 1U);

		/* The placed empty C opens an empty site; else all is there. */
		bench_restart(&bench);
		site = open_site(&bench, SITE_A);
		database = find_database(site, "x", &present);
		CHECK(present == (placed == 0));
		if (present != 0)
			CHECK(records_of(database) == 2);
		bench_stop(&bench);
	}
}

/*
 * The sites of the 30 days: A sets aside on day 100, B on day 102, C on day
 * 140 (after the day the test starts again on).
 */
static void
build_expiry(
	struct bench *bench,
	struct ident *old_a,
	struct ident *old_b,
	struct ident *old_c)
{
	struct ident main_ident;
	struct ident keep;
	struct ident unused;
	uint64_t start;

	bench_start(bench, 0);
	start = bench->now_ms;
	bench->now_ms = start + 100U * DAY;
	build_site(bench, SITE_A, 1, &main_ident, old_a);
	bench->now_ms = start + 102U * DAY;
	build_site(bench, SITE_B, 1, &main_ident, old_b);
	bench->now_ms = start + 140U * DAY;
	build_site(bench, SITE_C, 1, &main_ident, old_c);
	build_site(bench, SITE_E, 0, &keep, &unused);
	bench_engine_stop(bench);
	bench->now_ms = start + 131U * DAY;
	wb_crash_store_reset_controls(bench->disk);
	bench_engine_start(bench);
}

/*
 * A clock 366 days or more past the last day any site was used is not believed:
 * the 30 days remove nothing in that run.  A day less is believed, and so is
 * the same far day on the next run, once a site was used on it.
 */
static void
test_clock_doubted(void)
{
	/* The last day of the sites build_expiry makes is 140. */
	clock_round(140U + 365U, 1);
	clock_round(140U + 366U, 0);
}

/* One start on a day, with A's set-aside old; removed tells whether it is to go. */
static void
clock_round(
	uint64_t day,
	int removed)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct ident old_a;
	struct ident old_b;
	struct ident old_c;
	uint64_t usage;
	uint64_t quota;
	uint64_t start;

	/* build_expiry leaves the clock at day 131. */
	build_expiry(&bench, &old_a, &old_b, &old_c);
	start = bench.now_ms - 131U * DAY;
	bench_engine_stop(&bench);
	bench.now_ms = start + day * DAY;
	wb_crash_store_reset_controls(bench.disk);
	bench_engine_start(&bench);
	snapshot(&bench, &names_before);

	/* The ledger's sweep, then A read (its own sweep), then writes. */
	CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_E, strlen(SITE_E), &usage, &quota) == WB_IDB_OK);
	site = open_site(&bench, SITE_A);
	(void)make_database(&bench, site, "y");
	advance(&bench, 10000);
	snapshot(&bench, &names_after);
	CHECK(count_of(&names_before, &old_a) > 0);
	CHECK(count_of(&names_after, &old_a) == (removed != 0 ? 0U : count_of(&names_before, &old_a)));

	/* A site was used on that day: the next start believes the clock. */
	bench_restart(&bench);
	CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_E, strlen(SITE_E), &usage, &quota) == WB_IDB_OK);
	site = open_site(&bench, SITE_E);
	(void)make_database(&bench, site, "z");
	advance(&bench, 10000);
	snapshot(&bench, &names_after);
	CHECK(count_of(&names_after, &old_a) == 0);
	CHECK(count_of(&names_after, &old_b) == 0);
	bench_stop(&bench);
}

/*
 * A set-aside of 31 days goes after a write, one of 29 days and one of a day to
 * come stay; nothing is removed before a write; a cut is finished next time.
 */
static void
test_thirty_days(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_catalogue catalogue;
	struct wb_units units;
	struct ident old_a;
	struct ident old_b;
	struct ident old_c;
	char name[WB_IDB_NAME_MAX];
	uint64_t usage;
	uint64_t quota;
	size_t base;
	size_t changes;
	size_t at;
	int present;

	/* Nothing before a write; then A's alone. */
	build_expiry(&bench, &old_a, &old_b, &old_c);
	snapshot(&bench, &names_before);
	base = wb_crash_store_attempts(bench.disk);
	CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_E, strlen(SITE_E), &usage, &quota) == WB_IDB_OK);
	advance(&bench, 10000);
	CHECK(wb_crash_store_attempts(bench.disk) == base);
	site = open_site(&bench, SITE_E);
	database = make_database(&bench, site, "y");
	advance(&bench, 10000);
	changes = wb_crash_store_attempts(bench.disk) - base;
	snapshot(&bench, &names_after);
	CHECK(count_of(&names_after, &old_a) == 0);
	CHECK(count_of(&names_before, &old_a) > 0);
	CHECK(count_of(&names_after, &old_b) == count_of(&names_before, &old_b));
	CHECK(count_of(&names_after, &old_c) == count_of(&names_before, &old_c));

	/* A's C loses the pair when A is read. */
	site = open_site(&bench, SITE_A);
	advance(&bench, 10000);
	wb_idb_catalogue_init(&catalogue);
	CHECK(c_read(&bench, SITE_A, &catalogue, name) == 1);
	CHECK(catalogue.aside.count == 0);
	CHECK(catalogue.databases.count == 1);
	wb_idb_catalogue_release(&catalogue);
	bench_stop(&bench);

	/* A cut at every change finishes on the next start. */
	for (at = 0; at < changes && test_failures == 0; at++) {
		build_expiry(&bench, &old_a, &old_b, &old_c);
		base = wb_crash_store_attempts(bench.disk);
		wb_crash_store_stop_at(bench.disk, base + at);
		CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_E, strlen(SITE_E), &usage, &quota) == WB_IDB_OK);
		site = NULL;
		if (wb_idb_site_open(bench.store, (const unsigned char *)SITE_E, strlen(SITE_E), &site) == WB_IDB_OK) {
			units_of(&units, "y");
			database = NULL;
			(void)wb_idb_site_new(site, &units, &database);
			wb_units_release(&units);
		}
		bench_restart(&bench);
		CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_E, strlen(SITE_E), &usage, &quota) == WB_IDB_OK);
		site = open_site(&bench, SITE_E);
		database = make_database(&bench, site, "z");
		advance(&bench, 10000);
		snapshot(&bench, &names_after);
		CHECK(count_of(&names_after, &old_a) == 0);
		CHECK(count_of(&names_after, &old_b) > 0);
		CHECK(count_of(&names_after, &old_c) > 0);
		bench_restart(&bench);
		site = open_site(&bench, SITE_A);
		advance(&bench, 10000);
		wb_idb_catalogue_init(&catalogue);
		CHECK(c_read(&bench, SITE_A, &catalogue, name) == 1);
		CHECK(catalogue.aside.count == 0);
		wb_idb_catalogue_release(&catalogue);
		bench_stop(&bench);
	}
	printf("thirty days: %zu changes cut\n", changes);

	/* A cut removal, then C lost: what is rebuilt has "old" whole or not at all. */
	for (at = 0; at < changes && test_failures == 0; at++) {
		build_expiry(&bench, &old_a, &old_b, &old_c);
		wb_idb_catalogue_init(&catalogue);
		CHECK(c_read(&bench, SITE_A, &catalogue, name) == 1);
		wb_idb_catalogue_release(&catalogue);
		base = wb_crash_store_attempts(bench.disk);
		wb_crash_store_stop_at(bench.disk, base + at);
		CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_E, strlen(SITE_E), &usage, &quota) == WB_IDB_OK);
		site = open_site(&bench, SITE_E);
		database = NULL;
		units_of(&units, "y");
		(void)wb_idb_site_new(site, &units, &database);
		wb_units_release(&units);
		advance(&bench, 10000);
		wb_crash_store_take(bench.disk, BROWSER_STORAGE_INDEXED, name);
		bench_restart(&bench);
		site = open_site(&bench, SITE_A);
		database = open_database(site, "x");
		CHECK(records_of(database) == 2);
		database = find_database(site, "old", &present);
		if (present != 0)
			CHECK(records_of(database) == 1);
		bench_stop(&bench);
	}

	/* A day that passes while the browser runs is seen when the site is read. */
	build_expiry(&bench, &old_a, &old_b, &old_c);
	CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_E, strlen(SITE_E), &usage, &quota) == WB_IDB_OK);
	bench.now_ms += 2U * DAY;
	site = open_site(&bench, SITE_B);
	database = make_database(&bench, site, "y");
	advance(&bench, 10000);
	snapshot(&bench, &names_after);
	CHECK(count_of(&names_after, &old_b) == 0);
	CHECK(count_of(&names_after, &old_c) > 0);
	bench_stop(&bench);
}

/* A site used and closed returns to the ledger and may go; after it opens empty. */
static void
test_idle_site(void)
{
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_site *keep_site;
	struct wb_idb_database *database;
	struct ident main_a;
	struct ident keep;
	struct ident unused;
	uint64_t used;
	uint64_t freed;
	int present;

	bench_start(&bench, 0);
	build_site(&bench, SITE_A, 0, &main_a, &unused);
	build_site(&bench, SITE_E, 0, &keep, &unused);
	bench_restart(&bench);
	keep_site = open_site(&bench, SITE_E);
	site = open_site(&bench, SITE_A);
	database = open_database(site, "x");
	CHECK(records_of(database) == 2);
	wb_idb_site_leave(site, database);
	advance(&bench, 10000);
	used = used_of(&bench, SITE_A);
	snapshot(&bench, &names_before);
	freed = wb_idb_store_make_room(bench.store, keep_site, EVERYTHING, 1);
	snapshot(&bench, &names_after);
	CHECK(freed == used);
	main_a.database = 0;
	CHECK_NAMES(&names_before, &names_after, &main_a, 1);
	CHECK(bench.evicted == 1);
	site = open_site(&bench, SITE_A);
	(void)find_database(site, "x", &present);
	CHECK(present == 0);
	database = make_database(&bench, site, "x");
	CHECK(add_committed(&bench, database, 5, SHORT_LENGTH) == WB_IDB_OK);
	bench_restart(&bench);
	site = open_site(&bench, SITE_A);
	database = open_database(site, "x");
	CHECK(records_of(database) == 1);
	bench_stop(&bench);
}

/* estimate tells a site in memory, one not read and one unknown, reading and writing nothing. */
static void
test_estimate(void)
{
	static const char *const keys[] = { SITE_B, "https://z.example" };
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct ident main_a;
	struct ident main_b;
	struct ident unused;
	uint64_t used_b;
	uint64_t usage;
	uint64_t quota;
	size_t base;
	size_t logged;
	size_t i;

	bench_start(&bench, 0);
	build_site(&bench, SITE_A, 0, &main_a, &unused);
	build_site(&bench, SITE_B, 1, &main_b, &unused);
	used_b = used_of(&bench, SITE_B);
	bench_restart(&bench);
	wb_crash_store_enable_log(bench.disk, 1);
	CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_A, strlen(SITE_A), &usage, &quota) == WB_IDB_OK);
	CHECK(quota == GIB);
	flush(&bench);
	for (i = 0; i < 2U; i++) {
		base = wb_crash_store_attempts(bench.disk);
		logged = wb_crash_store_log_count(bench.disk);
		CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)keys[i], strlen(keys[i]), &usage, &quota) == WB_IDB_OK);
		flush(&bench);
		CHECK(wb_crash_store_attempts(bench.disk) == base);
		CHECK(wb_crash_store_log_count(bench.disk) == logged);
		CHECK(usage == (i == 0 ? used_b : 0U));
		CHECK(quota == GIB);
	}
	CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)"nothing", 7, &usage, &quota) == WB_IDB_FAILED);

	/* In memory: what is committed and what is open. */
	site = open_site(&bench, SITE_A);
	database = open_database(site, "x");
	transaction = open_write(database);
	CHECK(put_string(transaction, 9, LONG_LENGTH) == WB_IDB_OK);
	CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_A, strlen(SITE_A), &usage, &quota) == WB_IDB_OK);
	CHECK(usage == database->room->settled + database->room->open);
	CHECK(usage >= 2U * (uint64_t)LONG_LENGTH);
	CHECK(quota == GIB);
	wb_idb_transaction_abort(transaction);
	bench_stop(&bench);

	/* In memory only: 64 MiB, and no site made. */
	bench_start(&bench, 1);
	CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_A, strlen(SITE_A), &usage, &quota) == WB_IDB_OK);
	CHECK(usage == 0);
	CHECK(quota == 64U * MIB);
	CHECK(wb_idb_store_make_room(bench.store, NULL, EVERYTHING, 1) == 0);
	site = open_site(&bench, SITE_A);
	database = make_database(&bench, site, "x");
	CHECK(add_committed(&bench, database, 1, LONG_LENGTH) == WB_IDB_OK);
	CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_A, strlen(SITE_A), &usage, &quota) == WB_IDB_OK);
	CHECK(usage >= LONG_LENGTH);
	CHECK(quota == 64U * MIB);
	bench_stop(&bench);
}

#else

/*
 * Every allocation of a removal failing: each of A and B is whole or empty, E
 * stays, and the store goes on.
 */
static void
test_alloc_make_room(void)
{
	static const char *const keys[] = { SITE_A, SITE_B };
	struct bench bench;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_catalogue catalogue;
	struct ident main_ident[2];
	struct ident keep;
	struct ident old;
	struct ident unused;
	char name[WB_IDB_NAME_MAX];
	size_t fail_at;
	size_t calls;
	unsigned whole;
	unsigned kept;
	size_t i;
	int present;

	kept = 0;
	for (fail_at = 1; fail_at < 10000U && test_failures == 0; fail_at++) {
		bench_start(&bench, 0);
		build_site(&bench, SITE_A, 1, &main_ident[0], &old);
		build_site(&bench, SITE_B, 0, &main_ident[1], &unused);
		build_site(&bench, SITE_E, 0, &keep, &unused);
		bench_restart(&bench);
		site = open_site(&bench, SITE_E);
		settle(&bench);
		alloc_arm(fail_at);
		(void)wb_idb_store_make_room(bench.store, site, EVERYTHING, 1);
		calls = alloc_disarm();
		advance(&bench, 10000);
		bench_restart(&bench);
		for (i = 0; i < 2U; i++) {
			wb_idb_catalogue_init(&catalogue);
			CHECK(c_read(&bench, keys[i], &catalogue, name) == 1);
			whole = catalogue.databases.count > 0;
			ALLOC_PAUSE();
			wb_idb_catalogue_release(&catalogue);
			ALLOC_RESUME();
			site = open_site(&bench, keys[i]);
			database = find_database(site, "x", &present);
			CHECK(present == (int)whole);
			if (present != 0) {
				CHECK(records_of(database) == 2);
				kept++;
			}
		}
		site = open_site(&bench, SITE_E);
		database = open_database(site, "x");
		CHECK(records_of(database) == 2);
		bench_stop(&bench);
		if (calls < fail_at)
			break;
	}
	CHECK(kept > 0);
	printf("make room: %zu allocations, %u sites kept\n", fail_at, kept);
}

/* Every allocation of a first estimate failing: nothing is written and a later one answers. */
static void
test_alloc_estimate(void)
{
	struct bench bench;
	struct ident main_ident;
	struct ident old;
	enum wb_idb_result result;
	uint64_t usage;
	uint64_t quota;
	size_t fail_at;
	size_t calls;
	size_t base;
	unsigned given;

	bench_start(&bench, 0);
	build_site(&bench, SITE_A, 1, &main_ident, &old);
	given = 0;
	for (fail_at = 1; fail_at < 10000U && test_failures == 0; fail_at++) {
		bench_restart(&bench);
		base = wb_crash_store_attempts(bench.disk);
		alloc_arm(fail_at);
		result = wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_A, strlen(SITE_A), &usage, &quota);
		calls = alloc_disarm();
		flush(&bench);
		CHECK(wb_crash_store_attempts(bench.disk) == base);
		if (result != WB_IDB_OK) {
			given++;
			CHECK(result == WB_IDB_NO_MEMORY || result == WB_IDB_STOPPED);
		}
		CHECK(wb_idb_store_estimate(bench.store, (const unsigned char *)SITE_A, strlen(SITE_A), &usage, &quota) == WB_IDB_OK);
		CHECK(usage >= 2U * (uint64_t)LONG_LENGTH);
		if (calls < fail_at)
			break;
	}
	CHECK(given > 0);
	printf("estimate: %zu allocations, %u given up\n", fail_at, given);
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
