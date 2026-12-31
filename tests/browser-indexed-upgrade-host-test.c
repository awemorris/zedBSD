/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/indexed-upgrade: the change of version of a database
 * over the crash store behind the real queue (tests/browser-indexed-rig.[ch]),
 * and in memory only.  What the database holds is compared with what the
 * operations say it must hold (counts and keys worked out by hand), and the
 * whole logical content before and after a change that fails: it is the old
 * one or the new one, never a mix, and every value that is named can be read.
 *
 * Built three times by tests/browser-indexed-upgrade-host-test.sh: with ASan
 * and UBSan, with INDEXED_TEST_LARGE (no sanitizer, a store of 100000
 * records, the time of a step of an index build), and with
 * INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (every N-th allocation of a
 * change of version failing).
 */

#define _GNU_SOURCE

#include "tests/browser-indexed-rig.h"
#include "tests/browser-storage-crash.h"

#include "base/base.h"
#include "storage/indexed-checkpoint.h"
#include "storage/indexed-database.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-io.h"
#include "storage/indexed-key.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-name.h"
#include "storage/indexed-transaction.h"
#include "storage/indexed-tree.h"
#include "storage/indexed-upgrade.h"
#include "storage/indexed-value.h"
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

/* The H and K of the database of the tests. */
#define TEST_H		0xaaU
#define TEST_K		0xbbU

/* The storage key of the database. */
#define TEST_SITE	"https://a.example"

/* The strings of long values (kept in V records) and of short ones. */
#define LONG_LENGTH	40000U
#define SHORT_LENGTH	8U

/* The second key of a multiEntry value is this far from the first. */
#define MULTI_OFFSET	1000000U

/* The records of the large store. */
#define LARGE_RECORDS	100000U

/* The stores and indexes of the random test, their keys, and its operations. */
#define R_STORES	6U
#define R_INDEXES	3U
#define R_KEYS		24U
#define R_OPERATIONS	2000U

/* The seeds of the power cuts while an M may not be on the disk. */
#define CUT_SEEDS	64U

/* The failures of a change of version. */
enum failure {
	FAIL_STOP,		/* the power goes at the N-th change */
	FAIL_ONCE,		/* the N-th change fails */
	FAIL_LASTING,		/* every change from the N-th on fails for a while */
	FAIL_PLACED,		/* the N-th change happens and is told failed */
	FAIL_PLACED_STOPPED	/* the same, and the engine stops before anything more is done */
};

/* The bench: the rig, the cache and the database (no rig in memory only). */
struct bench {
	struct rig rig;
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_database *database;
	int memory;
};

/* The answer of one commit. */
struct answer {
	int told;
	enum wb_idb_result result;
};

/* One index of the random test. */
struct rindex {
	int present;
	int field;		/* 0: "n" (unique when unique), 1: "m" (multiEntry) */
	int unique;
};

/* One store of the random test; keys is a mask of the keys it holds. */
struct rstore {
	int present;
	int auto_increment;
	uint32_t keys;
	struct rindex indexes[R_INDEXES];
};

/* The stores of the random test, by name "s0" to "s5". */
struct rmodel {
	uint64_t version;
	struct rstore stores[R_STORES];
};

/* A record of the disk, as it is saved and put back. */
struct saved {
	char key[WB_IDB_NAME_MAX];
	unsigned char *bytes;
	size_t length;
};

/* Every record of the disk. */
struct image {
	struct saved *records;
	size_t count;
	size_t capacity;
};

static unsigned test_checks;
static unsigned test_failures;
static struct wb_buffer test_site;
static struct wb_units test_title;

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

/*
 * The wrapped allocator: the live pointers (to count leaks), the number of
 * allocations of the test's thread since it was armed, and which one fails.
 */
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
#elif defined(INDEXED_TEST_LARGE)
static void test_large_index_build(void);
static double now_seconds(void);
#else
static void test_memory_database(void);
static void test_new_database(void);
static void test_upgrade_existing(void);
static void test_index_build(void);
static void test_unreadable_value(void);
static void test_new_database_fails(void);
static void test_random_shapes(void);
static void random_operation(struct bench *bench, struct rmodel *committed, struct rmodel *working, struct wb_idb_transaction **transaction);
static uint32_t random_below(uint32_t limit);
static int random_store(const struct rmodel *model, int present);
static int random_index(const struct rstore *store, int present);
static void engine_matches(struct bench *bench, const struct rmodel *model);
static void shape_matches(const struct wb_idb_transaction *transaction, const struct rmodel *model);
static void test_checkpoint_during(void);
static void test_placed_manifest(void);
static void test_failed_log(void);
static void test_reverted_manifest(void);
static void test_new_log_on_old_manifest(void);
static void test_rewriting_checkpoint(void);
static void test_failures_of_change(void);
static void test_replaced_back(void);
static size_t manifest_offset(struct bench *bench);
static void image_save(struct bench *bench, struct image *image);
static void image_restore(struct bench *bench, const struct image *image);
static int image_record(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
static void image_release(struct image *image);
#endif

static void test_check(int ok, const char *what, unsigned line);
static void bench_start(struct bench *bench);
static void bench_start_memory(struct bench *bench);
static void bench_open_database(struct bench *bench, int expect);
static void bench_restart(struct bench *bench, int cut);
static void bench_stop(struct bench *bench);
static void settle(struct bench *bench);
static void advance(struct bench *bench, uint64_t ms);
static void commit_done(void *context, enum wb_idb_result result);
static enum wb_idb_result commit(struct bench *bench, struct wb_idb_transaction *transaction);
static struct wb_idb_transaction *upgrade_open(struct bench *bench, uint64_t version);
static void units_of(struct wb_units *units, const char *text);
static void path_of(struct wb_idb_manifest_path *path, const char *text);
static void path_release(struct wb_idb_manifest_path *path);
static enum wb_idb_result store_new(struct wb_idb_transaction *transaction, const char *name, const char *path, int auto_increment, uint32_t *id);
static enum wb_idb_result store_rename(struct wb_idb_transaction *transaction, uint32_t store, const char *name);
static enum wb_idb_result index_new(struct wb_idb_transaction *transaction, uint32_t store, const char *name, const char *path, int unique, int multi_entry, uint32_t *id);
static enum wb_idb_result index_rename(struct wb_idb_transaction *transaction, uint32_t store, uint32_t index, const char *name);
static enum wb_idb_result build(struct wb_idb_transaction *transaction, uint32_t store, uint32_t index, unsigned *steps);
static uint32_t store_named(const struct wb_idb_manifest *shape, const char *name);
static uint32_t index_named(const struct wb_idb_manifest *shape, uint32_t store, const char *name);
static void number_key(struct wb_buffer *out, double number);
static void put_ascii(struct wb_buffer *out, const char *text);
static void put_number(struct wb_buffer *out, double number);
static void put_string(struct wb_buffer *out, uint32_t seed, size_t length);
static void make_value(struct wb_buffer *out, uint32_t n, size_t length);
static void make_keyless_value(struct wb_buffer *out, size_t length);
static enum wb_idb_result put_record(struct wb_idb_transaction *transaction, uint32_t store, uint32_t key, uint32_t n, size_t length);
static enum wb_idb_result put_generated(struct wb_idb_transaction *transaction, uint32_t store, uint32_t key, size_t length);
static uint64_t count_tree(struct wb_idb_database *database, uint32_t store, uint32_t tree, uint32_t index);
static int has_record(struct wb_idb_database *database, uint32_t store, uint32_t key);
static void snapshot(struct wb_idb_database *database, struct wb_buffer *out);
static void snapshot_tree(struct wb_idb_database *database, uint32_t store, uint32_t tree_kind, uint32_t index, struct wb_buffer *out);
static void snapshot_append(struct wb_buffer *out, const void *bytes, size_t length);
static int same_bytes(const struct wb_buffer *first, const struct wb_buffer *second);
static void check_disk(struct bench *bench);
static size_t count_records(struct bench *bench, char kind);
static void prepare_values(struct bench *bench);
static enum wb_idb_result rebuild_values(struct bench *bench, struct answer *answer);
static void check_new_values(struct bench *bench);

/*
 * Runs the tests of the build.
 */
int
main(void)
{
	static const uint16_t title[] = { 'd', 'b' };
	int error;

	/* The queue's thread is made through the POSIX table. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	wb_buffer_init(&test_site);
	CHECK(wb_buffer_append(&test_site, TEST_SITE, strlen(TEST_SITE)) == 0);
	wb_units_init(&test_title);
	CHECK(wb_units_append(&test_title, title, 2) == 0);

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_alloc_failures();
#elif defined(INDEXED_TEST_LARGE)
	test_large_index_build();
#else
	test_memory_database();
	test_new_database();
	test_upgrade_existing();
	test_index_build();
	test_unreadable_value();
	test_new_database_fails();
	test_random_shapes();
	test_checkpoint_during();
	test_placed_manifest();
	test_failed_log();
	test_reverted_manifest();
	test_new_log_on_old_manifest();
	test_rewriting_checkpoint();
	test_failures_of_change();
	test_replaced_back();
#endif

	wb_buffer_release(&test_site);
	wb_units_release(&test_title);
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
	if (test_failures <= 30)
		printf("FAIL line %u: %s\n", line, what);
}

/* A rig and a new database on its disk, which is not written yet. */
static void
bench_start(
	struct bench *bench)
{
	struct wb_idb_name name;

	memset(bench, 0, sizeof(*bench));
	CHECK(rig_open(&bench->rig) == 0);
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench->cache) == WB_IDB_OK);
	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = 1;
	CHECK(wb_idb_database_new(bench->rig.io, bench->cache, &name, 5, &test_site, &test_title, &bench->database) == WB_IDB_OK);
}

/* A new database in memory only. */
static void
bench_start_memory(
	struct bench *bench)
{
	struct wb_idb_name name;

	memset(bench, 0, sizeof(*bench));
	bench->memory = 1;
	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = 1;
	CHECK(wb_idb_database_new(NULL, NULL, &name, 5, &test_site, &test_title, &bench->database) == WB_IDB_OK);
}

/* Opens the database of the bench from the disk; expect says it is there. */
static void
bench_open_database(
	struct bench *bench,
	int expect)
{
	struct wb_idb_name name;
	int present;

	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = 1;
	present = 0;
	CHECK(wb_idb_database_open(bench->rig.io, bench->cache, &name, &test_site, &test_title, &bench->database, &present) == WB_IDB_OK);
	CHECK(present == expect);
	rig_settle(&bench->rig);
}

/* Starts the engine again over the same records, the power cut first with cut. */
static void
bench_restart(
	struct bench *bench,
	int cut)
{
	rig_settle(&bench->rig);
	wb_idb_database_free(bench->database);
	bench->database = NULL;
	wb_idb_leaf_cache_close(bench->cache);
	bench->cache = NULL;
	CHECK(rig_restart(&bench->rig, cut) == 0);
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench->cache) == WB_IDB_OK);
	bench_open_database(bench, 1);
}

/* Frees the bench. */
static void
bench_stop(
	struct bench *bench)
{
	if (bench->memory == 0)
		rig_settle(&bench->rig);
	wb_idb_database_free(bench->database);
	bench->database = NULL;
	if (bench->memory == 0) {
		wb_idb_leaf_cache_close(bench->cache);
		rig_close(&bench->rig);
	}
}

/*
 * Runs what the database and the queue do by themselves, until nothing is
 * left but what waits for a longer time (a manifest to write again) or a
 * request of the test.
 */
static void
settle(
	struct bench *bench)
{
	uint32_t wait;
	unsigned round;

	if (bench->memory != 0)
		return;
	for (round = 0; round < 100000U; round++) {
		rig_settle(&bench->rig);
		if (bench->database->checkpoint == NULL && bench->database->upgrade == NULL)
			return;
		wait = wb_idb_database_wait_ms(bench->database);
		if (wait > 50U)
			return;
		bench->rig.now_ms += wait;
		wb_idb_database_run(bench->database);
	}
	CHECK(0);
}

/* Moves the clock by ms and settles. */
static void
advance(
	struct bench *bench,
	uint64_t ms)
{
	bench->rig.now_ms += ms;
	wb_idb_database_run(bench->database);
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

	memset(&answer, 0, sizeof(answer));
	wb_idb_transaction_commit(transaction, commit_done, &answer);
	settle(bench);
	CHECK(answer.told == 1);
	return answer.result;
}

/* Opens a change of version that must open. */
static struct wb_idb_transaction *
upgrade_open(
	struct bench *bench,
	uint64_t version)
{
	struct wb_idb_transaction *transaction;

	transaction = NULL;
	CHECK(wb_idb_upgrade_open(bench->database, version, &transaction) == WB_IDB_OK);
	return transaction;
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

/* A key path of one string, or none for NULL. */
static void
path_of(
	struct wb_idb_manifest_path *path,
	const char *text)
{
	struct wb_units units;

	path->kind = WB_IDB_PATH_NONE;
	wb_vector_init(&path->strings, sizeof(struct wb_units));
	if (text == NULL)
		return;
	path->kind = WB_IDB_PATH_ONE;
	units_of(&units, text);
	ALLOC_PAUSE();
	CHECK(wb_vector_push(&path->strings, &units) == 0);
	ALLOC_RESUME();
}

/* Frees a key path of path_of. */
static void
path_release(
	struct wb_idb_manifest_path *path)
{
	size_t i;

	for (i = 0; i < path->strings.count; i++)
		wb_units_release(wb_vector_at(&path->strings, i));
	wb_vector_release(&path->strings);
}

/* Makes a store of an ASCII name. */
static enum wb_idb_result
store_new(
	struct wb_idb_transaction *transaction,
	const char *name,
	const char *path,
	int auto_increment,
	uint32_t *id)
{
	struct wb_idb_store_shape shape;
	enum wb_idb_result result;

	memset(&shape, 0, sizeof(shape));
	units_of(&shape.name, name);
	path_of(&shape.path, path);
	shape.auto_increment = auto_increment;
	result = wb_idb_upgrade_store_new(transaction, &shape, id);
	wb_units_release(&shape.name);
	path_release(&shape.path);
	return result;
}

/* Renames a store to an ASCII name. */
static enum wb_idb_result
store_rename(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	const char *name)
{
	struct wb_units units;
	enum wb_idb_result result;

	units_of(&units, name);
	result = wb_idb_upgrade_store_rename(transaction, store, &units);
	wb_units_release(&units);
	return result;
}

/* Makes an index of an ASCII name over an ASCII path. */
static enum wb_idb_result
index_new(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	const char *name,
	const char *path,
	int unique,
	int multi_entry,
	uint32_t *id)
{
	struct wb_idb_index_shape shape;
	enum wb_idb_result result;

	memset(&shape, 0, sizeof(shape));
	units_of(&shape.name, name);
	path_of(&shape.path, path);
	shape.unique = unique;
	shape.multi_entry = multi_entry;
	result = wb_idb_upgrade_index_new(transaction, store, &shape, id);
	wb_units_release(&shape.name);
	path_release(&shape.path);
	return result;
}

/* Renames an index to an ASCII name. */
static enum wb_idb_result
index_rename(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t index,
	const char *name)
{
	struct wb_units units;
	enum wb_idb_result result;

	units_of(&units, name);
	result = wb_idb_upgrade_index_rename(transaction, store, index, &units);
	wb_units_release(&units);
	return result;
}

/* Builds an index, step after step, and counts the steps. */
static enum wb_idb_result
build(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t index,
	unsigned *steps)
{
	struct wb_buffer after;
	enum wb_idb_result result;
	int finished;
	unsigned count;

	wb_buffer_init(&after);
	count = 0;
	finished = 0;
	result = WB_IDB_OK;
	while (result == WB_IDB_OK && finished == 0 && count < 100000U) {
		result = wb_idb_upgrade_index_step(transaction, store, index, &after, &finished);
		count++;
	}
	wb_buffer_release(&after);
	if (steps != NULL)
		*steps = count;
	return result;
}

/* The id of the store of an ASCII name, 0 when there is none. */
static uint32_t
store_named(
	const struct wb_idb_manifest *shape,
	const char *name)
{
	const struct wb_idb_manifest_store *store;
	size_t i;
	size_t n;

	for (i = 0; i < shape->stores.count; i++) {
		store = wb_vector_at(&shape->stores, i);
		if (store->name.length != strlen(name))
			continue;
		for (n = 0; n < store->name.length && store->name.data[n] == (uint16_t)name[n]; n++)
			;
		if (n == store->name.length)
			return store->id;
	}
	return 0;
}

/* The id of the index of an ASCII name of a store, 0 when there is none. */
static uint32_t
index_named(
	const struct wb_idb_manifest *shape,
	uint32_t store,
	const char *name)
{
	const struct wb_idb_manifest_store *listed;
	const struct wb_idb_manifest_index *index;
	size_t i;
	size_t n;

	listed = wb_idb_manifest_find_store(shape, store);
	if (listed == NULL)
		return 0;
	for (i = 0; i < listed->indexes.count; i++) {
		index = wb_vector_at(&listed->indexes, i);
		if (index->name.length != strlen(name))
			continue;
		for (n = 0; n < index->name.length && index->name.data[n] == (uint16_t)name[n]; n++)
			;
		if (n == index->name.length)
			return index->id;
	}
	return 0;
}

/* Makes the key of a number into out. */
static void
number_key(
	struct wb_buffer *out,
	double number)
{
	struct wb_idb_key_writer writer;

	ALLOC_PAUSE();
	wb_buffer_init(out);
	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_number(&writer, number) == 0);
	CHECK(wb_idb_key_writer_end(&writer) == 0);
	CHECK(wb_buffer_append(out, writer.key.data, writer.key.length) == 0);
	wb_idb_key_writer_release(&writer);
	ALLOC_RESUME();
}

/* Appends an ASCII string item. */
static void
put_ascii(
	struct wb_buffer *out,
	const char *text)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t units[8];
	size_t length;
	size_t i;

	length = strlen(text);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)text[i];
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
}

/* Appends a number item. */
static void
put_number(
	struct wb_buffer *out,
	double number)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;

	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_NUMBER;
	item.number = number;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
}

/* Appends a string value of length units made from seed. */
static void
put_string(
	struct wb_buffer *out,
	uint32_t seed,
	size_t length)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t *units;
	size_t i;

	units = malloc((length + 1U) * sizeof(*units));
	CHECK(units != NULL);
	if (units == NULL)
		return;
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)('a' + (i + seed) % 26U);
	put_ascii(out, "s");
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	free(units);
}

/* The serialized record { n: n, m: [n, n + MULTI_OFFSET], s: a string of length }. */
static void
make_value(
	struct wb_buffer *out,
	uint32_t n,
	size_t length)
{
	struct wb_idb_value_writer writer;

	out->length = 0;
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	put_ascii(out, "o");
	put_number(out, 3.0);
	put_ascii(out, "n");
	put_ascii(out, "d");
	put_number(out, (double)n);
	put_ascii(out, "m");
	put_ascii(out, "a");
	put_number(out, 2.0);
	put_ascii(out, "d");
	put_number(out, (double)n);
	put_ascii(out, "d");
	put_number(out, (double)(n + MULTI_OFFSET));
	put_ascii(out, "s");
	put_string(out, n, length);
}

/* The serialized record { s: a string of length }, whose key the engine puts at "id". */
static void
make_keyless_value(
	struct wb_buffer *out,
	size_t length)
{
	struct wb_idb_value_writer writer;

	out->length = 0;
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	put_ascii(out, "o");
	put_number(out, 1.0);
	put_ascii(out, "s");
	put_string(out, 1, length);
}

/* Puts the record of a number key with field n. */
static enum wb_idb_result
put_record(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t key,
	uint32_t n,
	size_t length)
{
	struct wb_idb_put put;
	struct wb_buffer bytes;
	struct wb_buffer value;
	enum wb_idb_result result;

	number_key(&bytes, (double)key);
	wb_buffer_init(&value);
	ALLOC_PAUSE();
	make_value(&value, n, length);
	ALLOC_RESUME();
	memset(&put, 0, sizeof(put));
	put.store = store;
	put.key = bytes.data;
	put.key_length = bytes.length;
	put.value = value.data;
	put.length = value.length;
	result = wb_idb_transaction_put(transaction, &put);
	wb_buffer_release(&bytes);
	wb_buffer_release(&value);
	return result;
}

/* Puts a record whose generated key goes into the value at the store's key path. */
static enum wb_idb_result
put_generated(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t key,
	size_t length)
{
	struct wb_idb_put put;
	struct wb_buffer bytes;
	struct wb_buffer value;
	enum wb_idb_result result;

	number_key(&bytes, (double)key);
	wb_buffer_init(&value);
	ALLOC_PAUSE();
	make_keyless_value(&value, length);
	ALLOC_RESUME();
	memset(&put, 0, sizeof(put));
	put.store = store;
	put.key = bytes.data;
	put.key_length = bytes.length;
	put.value = value.data;
	put.length = value.length;
	put.inject = 1;
	result = wb_idb_transaction_put(transaction, &put);
	wb_buffer_release(&bytes);
	wb_buffer_release(&value);
	return result;
}

/* The items of a tree as the database sees it. */
static uint64_t
count_tree(
	struct wb_idb_database *database,
	uint32_t store,
	uint32_t tree,
	uint32_t index)
{
	struct wb_idb_tree view;

	wb_idb_database_tree(database, NULL, store, tree, index, &view);
	return wb_idb_tree_count(&view);
}

/* Whether a store holds the record of a number key. */
static int
has_record(
	struct wb_idb_database *database,
	uint32_t store,
	uint32_t key)
{
	struct wb_idb_tree view;
	struct wb_idb_seen seen;
	struct wb_buffer bytes;
	int present;

	number_key(&bytes, (double)key);
	memset(&seen, 0, sizeof(seen));
	present = 0;
	wb_idb_database_tree(database, NULL, store, WB_IDB_TREE_DATA, 0, &view);
	CHECK(wb_idb_tree_find(&view, bytes.data, bytes.length, &seen, &present) == WB_IDB_OK);
	wb_idb_seen_release(&seen);
	wb_buffer_release(&bytes);
	return present;
}

/* Appends the length and the bytes. */
static void
snapshot_append(
	struct wb_buffer *out,
	const void *bytes,
	size_t length)
{
	uint64_t count;

	count = length;
	CHECK(wb_buffer_append(out, &count, sizeof(count)) == 0);
	if (length != 0)
		CHECK(wb_buffer_append(out, bytes, length) == 0);
}

/* Appends every item of a tree, its key and its value (read from V records). */
static void
snapshot_tree(
	struct wb_idb_database *database,
	uint32_t store,
	uint32_t tree_kind,
	uint32_t index,
	struct wb_buffer *out)
{
	struct wb_idb_tree view;
	struct wb_idb_seen seen;
	struct wb_buffer value;
	enum wb_idb_result result;
	uint64_t items;
	int present;

	wb_idb_database_tree(database, NULL, store, tree_kind, index, &view);
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&value);
	items = 0;
	present = 0;
	result = wb_idb_tree_step(&view, NULL, 0, 0, 1, &seen, &present);
	while (result == WB_IDB_OK && present != 0) {
		items++;
		snapshot_append(out, seen.key.data, seen.key.length);
		if (seen.outside != 0) {
			value.length = 0;
			CHECK(wb_idb_tree_value(&view, &seen, &value) == WB_IDB_OK);
			snapshot_append(out, value.data, value.length);
		} else {
			snapshot_append(out, seen.payload.data, seen.payload.length);
		}
		result = wb_idb_tree_step(&view, seen.key.data, seen.key.length, 0, 0, &seen, &present);
	}
	CHECK(result == WB_IDB_OK);
	CHECK(items == wb_idb_tree_count(&view));
	wb_idb_seen_release(&seen);
	wb_buffer_release(&value);
}

/* The whole logical content of a database: its version, shape, records and index items. */
static void
snapshot(
	struct wb_idb_database *database,
	struct wb_buffer *out)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_units *path;
	struct wb_idb_transaction *reading;
	uint64_t next;
	size_t i;
	size_t n;

	out->length = 0;
	snapshot_append(out, &database->manifest.version, sizeof(database->manifest.version));
	reading = NULL;
	CHECK(wb_idb_transaction_open(database, 0, &reading) == WB_IDB_OK);
	for (i = 0; i < database->manifest.stores.count && reading != NULL; i++) {
		store = wb_vector_at(&database->manifest.stores, i);
		snapshot_append(out, &store->id, sizeof(store->id));
		snapshot_append(out, store->name.data, store->name.length * 2U);
		if (store->path.strings.count != 0) {
			path = wb_vector_at(&store->path.strings, 0);
			snapshot_append(out, path->data, path->length * 2U);
		}
		snapshot_append(out, &store->auto_increment, sizeof(store->auto_increment));
		next = wb_idb_transaction_next_key(reading, store->id);
		snapshot_append(out, &next, sizeof(next));
		snapshot_tree(database, store->id, WB_IDB_TREE_DATA, 0, out);
		for (n = 0; n < store->indexes.count; n++) {
			index = wb_vector_at(&store->indexes, n);
			snapshot_append(out, &index->id, sizeof(index->id));
			snapshot_append(out, index->name.data, index->name.length * 2U);
			snapshot_append(out, &index->unique, sizeof(index->unique));
			snapshot_append(out, &index->multi_entry, sizeof(index->multi_entry));
			snapshot_tree(database, store->id, WB_IDB_TREE_INDEX, index->id, out);
		}
	}
	if (reading != NULL)
		wb_idb_transaction_abort(reading);
}

/* Whether two snapshots are the same. */
static int
same_bytes(
	const struct wb_buffer *first,
	const struct wb_buffer *second)
{
	if (first->length != second->length)
		return 0;
	return memcmp(first->data, second->data, first->length) == 0;
}

/* What a check of the disk counts. */
struct disk {
	const struct wb_idb_manifest *manifest;
	size_t leaves;
	size_t orphans;
	size_t values;
	size_t extra;
	size_t logs;
	size_t old_logs;
};

/* Sorts one record of the disk into the counts. */
static int
disk_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_tree *tree;
	const struct wb_idb_manifest_leaf *leaf;
	const struct wb_idb_manifest_value *value;
	struct wb_idb_name name;
	struct disk *disk;
	size_t i;
	size_t n;
	size_t t;
	int named;

	(void)space;
	(void)bytes;
	(void)length;
	disk = context;
	if (wb_idb_name_read(key, &name) != 0 || name.database != 1U)
		return 0;
	if (name.kind == 'a') {
		if (name.number < disk->manifest->log_start)
			disk->old_logs++;
		else
			disk->logs++;
		return 0;
	}
	if (name.kind != 'd' && name.kind != 'e')
		return 0;
	named = 0;
	for (i = 0; i < disk->manifest->stores.count && named == 0; i++) {
		store = wb_vector_at(&disk->manifest->stores, i);
		for (t = 0; t < 2U + store->indexes.count && name.kind == 'd'; t++) {
			tree = t == 0 ? &store->data : &store->back;
			if (t >= 2U) {
				index = wb_vector_at(&store->indexes, t - 2U);
				tree = &index->tree;
			}
			for (n = 0; n < tree->leaves.count; n++) {
				leaf = wb_vector_at(&tree->leaves, n);
				if (leaf->number == name.number)
					named = 1;
			}
		}
		for (n = 0; n < store->values.count && name.kind == 'e'; n++) {
			value = wb_vector_at(&store->values, n);
			if (value->number == name.number)
				named = 1;
		}
	}
	if (name.kind == 'd') {
		if (named != 0)
			disk->leaves++;
		else
			disk->orphans++;
	} else {
		if (named != 0)
			disk->values++;
		else
			disk->extra++;
	}
	return 0;
}

/*
 * The disk right after a change of version that took effect: M is the one in
 * memory, every leaf and value it names is there, and nothing else of the
 * database is.
 */
static void
check_disk(
	struct bench *bench)
{
	struct wb_idb_manifest manifest;
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_value *value;
	struct wb_idb_name name;
	struct disk disk;
	char text[WB_IDB_NAME_MAX];
	unsigned char *bytes;
	size_t length;
	size_t leaves;
	size_t parts;
	size_t i;
	size_t n;
	int found;

	settle(bench);
	memset(&name, 0, sizeof(name));
	name.kind = 'b';
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = 1;
	wb_idb_name_write(&name, text);
	bytes = NULL;
	length = 0;
	found = 0;
	CHECK(wb_crash_store_get(bench->rig.store, BROWSER_STORAGE_INDEXED, text, &bytes, &length, &found) == 0);
	CHECK(found == 1);
	wb_idb_manifest_init(&manifest);
	CHECK(wb_idb_manifest_read(bytes, length, &manifest) == 0);
	free(bytes);
	CHECK(manifest.generation == bench->database->manifest.generation);
	CHECK(manifest.version == bench->database->manifest.version);
	leaves = 0;
	parts = 0;
	for (i = 0; i < manifest.stores.count; i++) {
		store = wb_vector_at(&manifest.stores, i);
		leaves += store->data.leaves.count + store->back.leaves.count;
		for (n = 0; n < store->indexes.count; n++) {
			index = wb_vector_at(&store->indexes, n);
			leaves += index->tree.leaves.count;
		}
		for (n = 0; n < store->values.count; n++) {
			value = wb_vector_at(&store->values, n);
			parts += (size_t)((value->length + WB_IDB_VALUE_PART - 1U) / WB_IDB_VALUE_PART);
		}
	}
	memset(&disk, 0, sizeof(disk));
	disk.manifest = &manifest;
	CHECK(wb_crash_store_foreach(bench->rig.store, BROWSER_STORAGE_INDEXED, disk_record, &disk) == 0);
	CHECK(disk.leaves == leaves);
	CHECK(disk.orphans == 0);
	CHECK(disk.values == parts);
	CHECK(disk.extra == 0);
	CHECK(disk.old_logs == 0);
	CHECK(disk.logs == 0);
	wb_idb_manifest_release(&manifest);
}

/* What one count of records looks for. */
struct count {
	char kind;
	size_t count;
};

/* Counts one record of a kind. */
static int
count_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct wb_idb_name name;
	struct count *count;

	(void)space;
	(void)bytes;
	(void)length;
	count = context;
	if (wb_idb_name_read(key, &name) == 0 && name.kind == count->kind)
		count->count++;
	return 0;
}

/* The records of one kind on the disk. */
static size_t
count_records(
	struct bench *bench,
	char kind)
{
	struct count count;

	count.kind = kind;
	count.count = 0;
	CHECK(wb_crash_store_foreach(bench->rig.store, BROWSER_STORAGE_INDEXED, count_record, &count) == 0);
	return count.count;
}

/*
 * A database at version 1 with a store "v" of six long values (five in the
 * leaves, one in the log) and an index "n" on them.
 */
static void
prepare_values(
	struct bench *bench)
{
	struct wb_idb_transaction *transaction;
	uint32_t store;
	uint32_t index;
	uint32_t i;

	bench_start(bench);
	transaction = upgrade_open(bench, 1);
	if (transaction == NULL)
		return;
	CHECK(store_new(transaction, "v", NULL, 0, &store) == WB_IDB_OK);
	CHECK(index_new(transaction, store, "n", "n", 0, 0, &index) == WB_IDB_OK);
	for (i = 1; i <= 5U; i++)
		CHECK(put_record(transaction, store, i, i, LONG_LENGTH) == WB_IDB_OK);
	CHECK(commit(bench, transaction) == WB_IDB_OK);
	transaction = NULL;
	CHECK(wb_idb_transaction_open(bench->database, 1, &transaction) == WB_IDB_OK);
	CHECK(put_record(transaction, store, 6, 6, LONG_LENGTH) == WB_IDB_OK);
	CHECK(commit(bench, transaction) == WB_IDB_OK);
}

/*
 * The change to version 2 of prepare_values: "v" goes, a store "w" of five
 * long values with an index "x" comes.  The first failure aborts it and is
 * returned, with answer not told; a commit tells answer (which the caller
 * settles).
 */
static enum wb_idb_result
rebuild_values(
	struct bench *bench,
	struct answer *answer)
{
	struct wb_idb_transaction *transaction;
	enum wb_idb_result result;
	uint32_t store;
	uint32_t made;
	uint32_t index;
	uint32_t i;

	memset(answer, 0, sizeof(*answer));
	transaction = NULL;
	result = wb_idb_upgrade_open(bench->database, 2, &transaction);
	if (result != WB_IDB_OK)
		return result;
	store = store_named(wb_idb_transaction_shape(transaction), "v");
	result = wb_idb_upgrade_store_remove(transaction, store);
	if (result == WB_IDB_OK)
		result = store_new(transaction, "w", NULL, 0, &made);
	if (result == WB_IDB_OK)
		result = index_new(transaction, made, "x", "n", 0, 0, &index);
	for (i = 1; i <= 5U && result == WB_IDB_OK; i++)
		result = put_record(transaction, made, 10U + i, 10U + i, LONG_LENGTH);
	if (result == WB_IDB_OK)
		result = build(transaction, made, index, NULL);
	if (result != WB_IDB_OK) {
		wb_idb_transaction_abort(transaction);
		return result;
	}
	wb_idb_transaction_commit(transaction, commit_done, answer);
	return WB_IDB_OK;
}

/* The content of version 2: "w" alone, five records and five index items. */
static void
check_new_values(
	struct bench *bench)
{
	struct wb_buffer now;
	uint32_t store;
	uint32_t index;

	CHECK(bench->database->manifest.version == 2);
	CHECK(bench->database->manifest.stores.count == 1);
	store = store_named(&bench->database->manifest, "w");
	CHECK(store != 0);
	CHECK(store_named(&bench->database->manifest, "v") == 0);
	index = index_named(&bench->database->manifest, store, "x");
	CHECK(count_tree(bench->database, store, WB_IDB_TREE_DATA, 0) == 5);
	CHECK(count_tree(bench->database, store, WB_IDB_TREE_INDEX, index) == 5);
	CHECK(has_record(bench->database, store, 11) == 1);
	CHECK(has_record(bench->database, store, 15) == 1);
	wb_buffer_init(&now);
	snapshot(bench->database, &now);
	wb_buffer_release(&now);
}

#if !defined(INDEXED_TEST_ALLOC_HOOK) && !defined(INDEXED_TEST_LARGE)
/* The shape operations in memory: made, renamed, removed, and an abort takes them back. */
static void
test_memory_database(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct wb_buffer before;
	struct wb_buffer after;
	uint32_t a;
	uint32_t b;
	uint32_t n;
	uint32_t m;
	uint32_t i;

	bench_start_memory(&bench);
	transaction = upgrade_open(&bench, 1);
	CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
	CHECK(store_new(transaction, "b", "id", 1, &b) == WB_IDB_OK);
	CHECK(store_new(transaction, "a", NULL, 0, &i) == WB_IDB_EXISTS);
	CHECK(store_rename(transaction, b, "a") == WB_IDB_EXISTS);
	CHECK(store_rename(transaction, b, "b") == WB_IDB_OK);
	CHECK(index_new(transaction, a, "k", "n", 1, 0, &n) == WB_IDB_OK);
	CHECK(index_new(transaction, a, "k", "m", 0, 1, &m) == WB_IDB_EXISTS);
	for (i = 1; i <= 10U; i++)
		CHECK(put_record(transaction, a, i, i, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(bench.database->manifest.version == 1);
	CHECK(bench.database->manifest.stores.count == 2);
	CHECK(bench.database->upgrade == NULL);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_DATA, 0) == 10);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, n) == 10);

	/* A version that is not larger opens nothing. */
	transaction = NULL;
	CHECK(wb_idb_upgrade_open(bench.database, 1, &transaction) == WB_IDB_FAILED);
	CHECK(transaction == NULL);

	/* Version 2: "a" becomes "z", "b" goes, a multiEntry index on "m" holds two keys a record. */
	transaction = upgrade_open(&bench, 2);
	CHECK(store_rename(transaction, a, "z") == WB_IDB_OK);
	CHECK(wb_idb_upgrade_store_remove(transaction, b) == WB_IDB_OK);
	CHECK(wb_idb_upgrade_store_remove(transaction, b) == WB_IDB_FAILED);
	CHECK(index_new(transaction, a, "m", "m", 0, 1, &m) == WB_IDB_OK);
	CHECK(build(transaction, a, m, NULL) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(bench.database->manifest.stores.count == 1);
	CHECK(store_named(&bench.database->manifest, "z") == a);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, m) == 20);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, n) == 10);

	/* An abort: the store removed comes back with its records and indexes. */
	wb_buffer_init(&before);
	wb_buffer_init(&after);
	snapshot(bench.database, &before);
	transaction = upgrade_open(&bench, 3);
	CHECK(wb_idb_upgrade_store_remove(transaction, a) == WB_IDB_OK);
	CHECK(store_new(transaction, "y", NULL, 0, &i) == WB_IDB_OK);
	wb_idb_transaction_abort(transaction);
	CHECK(bench.database->upgrade == NULL);
	snapshot(bench.database, &after);
	CHECK(same_bytes(&before, &after));
	CHECK(bench.database->manifest.version == 2);

	/* Removing and renaming an index. */
	transaction = upgrade_open(&bench, 3);
	CHECK(wb_idb_upgrade_index_remove(transaction, a, n) == WB_IDB_OK);
	CHECK(wb_idb_upgrade_index_remove(transaction, a, n) == WB_IDB_FAILED);
	CHECK(index_rename(transaction, a, m, "multi") == WB_IDB_OK);
	CHECK(put_record(transaction, a, 11, 1, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(index_named(&bench.database->manifest, a, "multi") == m);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_DATA, 0) == 11);

	/* Key 11 holds n = 1, whose two "m" keys are those of record 1 again. */
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, m) == 22);
	wb_buffer_release(&before);
	wb_buffer_release(&after);
	bench_stop(&bench);
}

/* A new database on disk: M names what the transaction made, and it reopens. */
static void
test_new_database(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct wb_buffer before;
	struct wb_buffer after;
	uint32_t a;
	uint32_t b;
	uint32_t n;
	uint32_t id;
	uint32_t i;

	bench_start(&bench);
	transaction = upgrade_open(&bench, 5);
	CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
	CHECK(store_new(transaction, "b", "id", 1, &b) == WB_IDB_OK);

	/* Records put first, long ones among them, then an index over them. */
	for (i = 1; i <= 20U; i++)
		CHECK(put_record(transaction, a, i, i, i % 4U == 0 ? LONG_LENGTH : SHORT_LENGTH) == WB_IDB_OK);
	for (i = 1; i <= 3U; i++) {
		CHECK(put_generated(transaction, b, i, SHORT_LENGTH) == WB_IDB_OK);
		wb_idb_transaction_set_next_key(transaction, b, i + 1U);
	}
	CHECK(index_new(transaction, a, "n", "n", 1, 0, &n) == WB_IDB_OK);
	CHECK(build(transaction, a, n, NULL) == WB_IDB_OK);
	CHECK(index_new(transaction, b, "id", "id", 1, 0, &id) == WB_IDB_OK);
	CHECK(build(transaction, b, id, NULL) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(bench.database->manifest.version == 5);
	CHECK(bench.database->manifest.generation == 1);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_DATA, 0) == 20);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, n) == 20);
	CHECK(count_tree(bench.database, b, WB_IDB_TREE_INDEX, id) == 3);
	CHECK(count_records(&bench, 'e') == 5);
	CHECK(count_records(&bench, 'a') == 0);
	check_disk(&bench);

	/* The same after a restart, then a commit goes onto the log chain the new M starts. */
	wb_buffer_init(&before);
	wb_buffer_init(&after);
	snapshot(bench.database, &before);
	bench_restart(&bench, 0);
	snapshot(bench.database, &after);
	CHECK(same_bytes(&before, &after));
	transaction = NULL;
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 21, 21, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	bench_restart(&bench, 0);
	CHECK(has_record(bench.database, a, 21) == 1);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_DATA, 0) == 21);
	CHECK(wb_idb_transaction_open(bench.database, 0, &transaction) == WB_IDB_OK);
	CHECK(wb_idb_transaction_next_key(transaction, b) == 4);
	wb_idb_transaction_abort(transaction);
	wb_buffer_release(&before);
	wb_buffer_release(&after);
	bench_stop(&bench);
}

/* A database with leaves and log records changes its version. */
static void
test_upgrade_existing(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct wb_idb_range range;
	struct wb_buffer lower;
	struct wb_buffer upper;
	struct wb_buffer before;
	struct wb_buffer after;
	uint32_t a;
	uint32_t c;
	uint32_t n;
	uint32_t i;

	bench_start(&bench);
	transaction = upgrade_open(&bench, 1);
	CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
	for (i = 1; i <= 100U; i++)
		CHECK(put_record(transaction, a, i, i, i % 10U == 0 ? LONG_LENGTH : SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);

	/* Commits in the log: 101 to 110 added, 10 (long) replaced by a short value. */
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	for (i = 101; i <= 110U; i++)
		CHECK(put_record(transaction, a, i, i, LONG_LENGTH) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 10, 10, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);

	/* Version 2: an index over all of them, keys 1 to 30 deleted, a new store. */
	transaction = upgrade_open(&bench, 2);
	CHECK(index_new(transaction, a, "n", "n", 1, 0, &n) == WB_IDB_OK);
	CHECK(build(transaction, a, n, NULL) == WB_IDB_OK);
	number_key(&lower, 1.0);
	number_key(&upper, 30.0);
	memset(&range, 0, sizeof(range));
	range.lower = lower.data;
	range.lower_length = lower.length;
	range.upper = upper.data;
	range.upper_length = upper.length;
	range.lower_including = 1;
	range.upper_including = 1;
	CHECK(wb_idb_transaction_delete(transaction, a, &range) == WB_IDB_OK);
	CHECK(store_new(transaction, "c", NULL, 0, &c) == WB_IDB_OK);
	CHECK(put_record(transaction, c, 1, 1, LONG_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_DATA, 0) == 80);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, n) == 80);
	CHECK(has_record(bench.database, a, 31) == 1);
	CHECK(has_record(bench.database, a, 30) == 0);

	/* The values left: 40, 50 ... 100 (seven), 101 to 110 (ten) and the one of "c". */
	CHECK(count_records(&bench, 'e') == 18);
	check_disk(&bench);
	wb_buffer_init(&before);
	wb_buffer_init(&after);
	snapshot(bench.database, &before);
	bench_restart(&bench, 0);
	snapshot(bench.database, &after);
	CHECK(same_bytes(&before, &after));
	check_disk(&bench);
	wb_buffer_release(&lower);
	wb_buffer_release(&upper);
	wb_buffer_release(&before);
	wb_buffer_release(&after);
	bench_stop(&bench);
}

/* An index build in steps; a unique index over two records of one key is refused. */
static void
test_index_build(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct wb_buffer before;
	struct wb_buffer after;
	uint32_t a;
	uint32_t m;
	uint32_t n;
	uint32_t i;
	unsigned steps;

	bench_start(&bench);
	transaction = upgrade_open(&bench, 1);
	CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
	for (i = 1; i <= 2500U; i++)
		CHECK(put_record(transaction, a, i, i % 1000U, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);

	/* 2500 records are three steps of 1000; the multiEntry index holds two items a record. */
	transaction = upgrade_open(&bench, 2);
	CHECK(index_new(transaction, a, "m", "m", 0, 1, &m) == WB_IDB_OK);
	CHECK(build(transaction, a, m, &steps) == WB_IDB_OK);
	CHECK(steps == 3U);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, m) == 5000);

	/* n is i % 1000, so a unique index over it is refused and the abort leaves everything. */
	wb_buffer_init(&before);
	wb_buffer_init(&after);
	snapshot(bench.database, &before);
	transaction = upgrade_open(&bench, 3);
	CHECK(index_new(transaction, a, "n", "n", 1, 0, &n) == WB_IDB_OK);
	CHECK(build(transaction, a, n, &steps) == WB_IDB_EXISTS);
	CHECK(steps == 2U);
	wb_idb_transaction_abort(transaction);
	settle(&bench);
	snapshot(bench.database, &after);
	CHECK(same_bytes(&before, &after));
	bench_restart(&bench, 0);
	snapshot(bench.database, &after);
	CHECK(same_bytes(&before, &after));
	wb_buffer_release(&before);
	wb_buffer_release(&after);
	bench_stop(&bench);
}

/* A value the index build cannot read now stops it, and nothing changes. */
static void
test_unreadable_value(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	uint32_t a;
	uint32_t n;

	bench_start(&bench);
	transaction = upgrade_open(&bench, 1);
	CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 1, 1, LONG_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	bench_restart(&bench, 0);

	/* The first value of the database is number 1. */
	memset(&name, 0, sizeof(name));
	name.kind = 'e';
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = 1;
	name.number = 1;
	wb_idb_name_write(&name, text);
	CHECK(wb_crash_store_read_fault(bench.rig.store, text, EIO, 0) == 0);
	transaction = upgrade_open(&bench, 2);
	CHECK(index_new(transaction, a, "n", "n", 0, 0, &n) == WB_IDB_OK);
	CHECK(build(transaction, a, n, NULL) == WB_IDB_UNREADABLE);
	wb_idb_transaction_abort(transaction);
	settle(&bench);
	wb_crash_store_read_faults_clear(bench.rig.store);
	CHECK(bench.database->manifest.version == 1);
	bench_stop(&bench);
}

/* A new database whose M fails: the answer says so and nothing is removed. */
static void
test_new_database_fails(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	size_t offset;
	uint32_t a;
	int attempt;

	/* The first run finds where M is written, the second fails it. */
	offset = 0;
	for (attempt = 0; attempt < 2; attempt++) {
		bench_start(&bench);
		if (attempt == 1)
			wb_crash_store_fail_at(bench.rig.store, offset, 1, EIO);
		else
			wb_crash_store_enable_log(bench.rig.store, 1);
		transaction = upgrade_open(&bench, 1);
		CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
		CHECK(put_record(transaction, a, 1, 1, LONG_LENGTH) == WB_IDB_OK);
		if (attempt == 0) {
			CHECK(commit(&bench, transaction) == WB_IDB_OK);
			offset = manifest_offset(&bench);
		} else {
			CHECK(commit(&bench, transaction) != WB_IDB_OK);
			CHECK(bench.database->upgrade == NULL);
			CHECK(bench.database->manifest.version == 0);
			CHECK(count_records(&bench, 'd') != 0);
			CHECK(count_records(&bench, 'e') != 0);
			CHECK(count_records(&bench, 'b') == 0);
		}
		bench_stop(&bench);
	}
}

/* The mutations before the first write of M in the log the store keeps. */
static size_t
manifest_offset(
	struct bench *bench)
{
	char key[WB_IDB_NAME_MAX];
	size_t count;
	size_t before;
	size_t i;
	unsigned space;
	char kind;

	count = wb_crash_store_log_count(bench->rig.store);
	before = 0;
	for (i = 0; i < count; i++) {
		if (wb_crash_store_log_entry(bench->rig.store, i, &kind, &space, key, sizeof(key)) == 0)
			break;
		if (kind != 'W' && kind != 'X' && kind != 'C')
			continue;
		if (kind == 'W' && key[0] == 'b')
			return before;
		before++;
	}
	CHECK(0);
	return 0;
}

/* The numbers of the random test, the same every run. */
static uint64_t test_seed = UINT64_C(0x2545f4914f6cdd1d);

static uint32_t
random_below(
	uint32_t limit)
{
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 7;
	test_seed ^= test_seed << 17;
	return (uint32_t)((test_seed >> 16) % limit);
}

/* A store of the model that is there (present 1) or not (0), or -1. */
static int
random_store(
	const struct rmodel *model,
	int present)
{
	uint32_t start;
	uint32_t i;
	uint32_t at;

	start = random_below(R_STORES);
	for (i = 0; i < R_STORES; i++) {
		at = (start + i) % R_STORES;
		if (model->stores[at].present == present)
			return (int)at;
	}
	return -1;
}

/* An index of a store of the model that is there or not, or -1. */
static int
random_index(
	const struct rstore *store,
	int present)
{
	uint32_t start;
	uint32_t i;
	uint32_t at;

	start = random_below(R_INDEXES);
	for (i = 0; i < R_INDEXES; i++) {
		at = (start + i) % R_INDEXES;
		if (store->indexes[at].present == present)
			return (int)at;
	}
	return -1;
}

/* The draft of an open change of version names the stores and indexes the model does. */
static void
shape_matches(
	const struct wb_idb_transaction *transaction,
	const struct rmodel *model)
{
	const struct wb_idb_manifest *shape;
	char name[8];
	uint32_t store;
	uint32_t present;
	uint32_t i;
	uint32_t n;

	shape = wb_idb_transaction_shape(transaction);
	present = 0;
	for (i = 0; i < R_STORES; i++) {
		snprintf(name, sizeof(name), "s%u", (unsigned)i);
		store = store_named(shape, name);
		CHECK((store != 0) == (model->stores[i].present != 0));
		if (model->stores[i].present == 0)
			continue;
		present++;
		for (n = 0; n < R_INDEXES; n++) {
			snprintf(name, sizeof(name), "i%u", (unsigned)n);
			CHECK((index_named(shape, store, name) != 0) == (model->stores[i].indexes[n].present != 0));
		}
	}
	CHECK(shape->stores.count == present);
}

/* The database holds what the model says: names, records and index items. */
static void
engine_matches(
	struct bench *bench,
	const struct rmodel *model)
{
	const struct rstore *store;
	const struct wb_idb_manifest_store *listed;
	struct wb_buffer now;
	char name[8];
	uint64_t records;
	uint32_t id;
	uint32_t index;
	uint32_t i;
	uint32_t n;
	uint32_t key;
	uint32_t present;
	uint32_t indexes;

	CHECK(bench->database->manifest.version == model->version);
	present = 0;
	for (i = 0; i < R_STORES; i++) {
		store = &model->stores[i];
		snprintf(name, sizeof(name), "s%u", (unsigned)i);
		id = store_named(&bench->database->manifest, name);
		CHECK((id != 0) == (store->present != 0));
		if (store->present == 0 || id == 0)
			continue;
		present++;
		listed = wb_idb_manifest_find_store(&bench->database->manifest, id);
		CHECK(listed->auto_increment == store->auto_increment);
		records = 0;
		for (key = 0; key < R_KEYS; key++) {
			if ((store->keys & (1U << key)) != 0)
				records++;
			CHECK(has_record(bench->database, id, key + 1U) == ((store->keys & (1U << key)) != 0));
		}
		CHECK(count_tree(bench->database, id, WB_IDB_TREE_DATA, 0) == records);
		indexes = 0;
		for (n = 0; n < R_INDEXES; n++) {
			snprintf(name, sizeof(name), "i%u", (unsigned)n);
			index = index_named(&bench->database->manifest, id, name);
			CHECK((index != 0) == (store->indexes[n].present != 0));
			if (store->indexes[n].present == 0 || index == 0)
				continue;
			indexes++;
			CHECK(count_tree(bench->database, id, WB_IDB_TREE_INDEX, index) == (store->indexes[n].field == 1 ? records * 2U : records));
		}
		CHECK(listed->indexes.count == indexes);
	}
	CHECK(bench->database->manifest.stores.count == present);
	wb_buffer_init(&now);
	snapshot(bench->database, &now);
	wb_buffer_release(&now);
}

/* One random operation on the change of version, its commit, abort, or a restart. */
static void
random_operation(
	struct bench *bench,
	struct rmodel *committed,
	struct rmodel *working,
	struct wb_idb_transaction **transaction)
{
	struct wb_idb_transaction *now;
	struct rstore *store;
	struct rindex *index;
	const struct wb_idb_manifest *shape;
	char name[8];
	enum wb_idb_result result;
	uint32_t id;
	uint32_t made;
	uint32_t key;
	int at;
	int to;
	int i;
	int n;

	now = *transaction;
	if (now == NULL) {
		if (random_below(8) == 0 && committed->version != 0) {
			bench_restart(bench, 0);
			engine_matches(bench, committed);
			return;
		}
		*transaction = upgrade_open(bench, committed->version + 1U);
		*working = *committed;
		working->version++;
		return;
	}
	switch (random_below(16)) {
	case 0:
		at = random_store(working, 0);
		if (at < 0)
			return;
		store = &working->stores[at];
		memset(store, 0, sizeof(*store));
		store->present = 1;
		store->auto_increment = (int)random_below(2);
		snprintf(name, sizeof(name), "s%d", at);
		CHECK(store_new(now, name, NULL, store->auto_increment, &made) == WB_IDB_OK);
		break;
	case 1:
		at = random_store(working, 1);
		if (at < 0)
			return;
		snprintf(name, sizeof(name), "s%d", at);
		shape = wb_idb_transaction_shape(now);
		CHECK(wb_idb_upgrade_store_remove(now, store_named(shape, name)) == WB_IDB_OK);
		working->stores[at].present = 0;
		break;
	case 2:
		at = random_store(working, 1);
		to = random_store(working, 0);
		if (at < 0 || to < 0)
			return;
		snprintf(name, sizeof(name), "s%d", at);
		id = store_named(wb_idb_transaction_shape(now), name);
		snprintf(name, sizeof(name), "s%d", to);
		CHECK(store_rename(now, id, name) == WB_IDB_OK);
		working->stores[to] = working->stores[at];
		working->stores[at].present = 0;
		break;
	case 3:
	case 4:
	case 5:
	case 6:
	case 7:
		at = random_store(working, 1);
		if (at < 0)
			return;
		store = &working->stores[at];
		snprintf(name, sizeof(name), "s%d", at);
		id = store_named(wb_idb_transaction_shape(now), name);
		key = random_below(R_KEYS);
		result = put_record(now, id, key + 1U, key + 1U, random_below(12) == 0 ? LONG_LENGTH : SHORT_LENGTH);
		CHECK(result == WB_IDB_OK);
		store->keys |= 1U << key;
		break;
	case 8:
		at = random_store(working, 1);
		if (at < 0)
			return;
		store = &working->stores[at];
		n = random_index(store, 0);
		if (n < 0)
			return;
		index = &store->indexes[n];
		index->present = 1;
		index->field = (int)random_below(2);
		index->unique = index->field == 0 ? (int)random_below(2) : 0;
		snprintf(name, sizeof(name), "s%d", at);
		id = store_named(wb_idb_transaction_shape(now), name);
		snprintf(name, sizeof(name), "i%d", n);
		CHECK(index_new(now, id, name, index->field == 1 ? "m" : "n", index->unique, index->field == 1, &made) == WB_IDB_OK);
		CHECK(build(now, id, made, NULL) == WB_IDB_OK);
		break;
	case 9:
		at = random_store(working, 1);
		if (at < 0)
			return;
		store = &working->stores[at];
		n = random_index(store, 1);
		if (n < 0)
			return;
		snprintf(name, sizeof(name), "s%d", at);
		id = store_named(wb_idb_transaction_shape(now), name);
		snprintf(name, sizeof(name), "i%d", n);
		CHECK(wb_idb_upgrade_index_remove(now, id, index_named(wb_idb_transaction_shape(now), id, name)) == WB_IDB_OK);
		store->indexes[n].present = 0;
		break;
	case 10:
		at = random_store(working, 1);
		if (at < 0)
			return;
		store = &working->stores[at];
		n = random_index(store, 1);
		i = random_index(store, 0);
		if (n < 0 || i < 0)
			return;
		snprintf(name, sizeof(name), "s%d", at);
		id = store_named(wb_idb_transaction_shape(now), name);
		snprintf(name, sizeof(name), "i%d", n);
		made = index_named(wb_idb_transaction_shape(now), id, name);
		snprintf(name, sizeof(name), "i%d", i);
		CHECK(index_rename(now, id, made, name) == WB_IDB_OK);
		store->indexes[i] = store->indexes[n];
		store->indexes[n].present = 0;
		break;
	case 11:
		at = random_store(working, 1);
		if (at < 0)
			return;
		snprintf(name, sizeof(name), "s%d", at);
		id = store_named(wb_idb_transaction_shape(now), name);
		CHECK(wb_idb_transaction_clear(now, id) == WB_IDB_OK);
		working->stores[at].keys = 0;
		break;
	case 12:
	case 13:
		CHECK(commit(bench, now) == WB_IDB_OK);
		*transaction = NULL;
		*committed = *working;
		engine_matches(bench, committed);
		check_disk(bench);
		break;
	case 14:
		wb_idb_transaction_abort(now);
		*transaction = NULL;
		settle(bench);
		if (committed->version != 0)
			engine_matches(bench, committed);
		break;
	default:
		shape_matches(now, working);
		break;
	}
}

/* Random changes of shape against a plain table of what each must make. */
static void
test_random_shapes(void)
{
	static struct rmodel committed;
	static struct rmodel working;
	struct bench bench;
	struct wb_idb_transaction *transaction;
	unsigned i;
	unsigned failed;

	bench_start(&bench);
	memset(&committed, 0, sizeof(committed));
	transaction = NULL;
	failed = test_failures;
	for (i = 0; i < R_OPERATIONS && test_failures == failed; i++)
		random_operation(&bench, &committed, &working, &transaction);
	if (transaction != NULL)
		wb_idb_transaction_abort(transaction);
	bench_stop(&bench);
}

/* A checkpoint that ends while a change of version is open: taken, given up, or losing the database. */
static void
test_checkpoint_during(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct wb_idb_name name;
	const struct wb_idb_manifest_store *listed;
	const struct wb_idb_manifest_leaf *leaf;
	struct answer answer;
	char text[WB_IDB_NAME_MAX];
	uint64_t generation;
	uint32_t a;
	uint32_t n;
	uint32_t i;
	int kind;

	/* kind 0: taken, 1: given up, 2: a damaged leaf, 3: committed while the checkpoint runs. */
	for (kind = 0; kind < 4; kind++) {
		bench_start(&bench);
		transaction = upgrade_open(&bench, 1);
		CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
		for (i = 1; i <= 50U; i++)
			CHECK(put_record(transaction, a, i, i, SHORT_LENGTH) == WB_IDB_OK);
		CHECK(commit(&bench, transaction) == WB_IDB_OK);
		bench_restart(&bench, 0);
		CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
		for (i = 51; i <= 60U; i++)
			CHECK(put_record(transaction, a, i, i, i == 55U ? LONG_LENGTH : SHORT_LENGTH) == WB_IDB_OK);
		CHECK(commit(&bench, transaction) == WB_IDB_OK);
		generation = bench.database->manifest.generation;

		/*
		 * The damaged leaf is the data leaf the checkpoint merges into;
		 * a restart takes it out of the cache first.
		 */
		if (kind == 2) {
			bench_restart(&bench, 0);
			listed = wb_idb_manifest_find_store(&bench.database->manifest, a);
			leaf = wb_vector_at(&listed->data.leaves, 0);
			memset(&name, 0, sizeof(name));
			name.kind = 'd';
			name.h = TEST_H;
			name.k = TEST_K;
			name.database = 1;
			name.number = leaf->number;
			wb_idb_name_write(&name, text);
			CHECK(wb_crash_store_read_fault(bench.rig.store, text, EINVAL, 0) == 0);
		}
		if (kind == 1)
			wb_crash_store_fail_at(bench.rig.store, wb_crash_store_attempts(bench.rig.store), 1, EIO);
		wb_idb_checkpoint_start(bench.database);
		CHECK(bench.database->checkpoint != NULL);

		/* Opened and changed while it runs; with the damaged leaf, nothing reads it. */
		transaction = upgrade_open(&bench, 2);
		if (kind != 2)
			CHECK(put_record(transaction, a, 61, 61, SHORT_LENGTH) == WB_IDB_OK);
		if (kind != 3) {
			settle(&bench);
			CHECK(bench.database->checkpoint == NULL);
		}
		if (kind == 0 || kind == 3)
			CHECK(kind == 3 || bench.database->manifest.generation == generation + 1U);
		if (kind == 1)
			CHECK(bench.database->manifest.generation == generation && bench.database->is_frozen == 0);
		if (kind == 2)
			CHECK(bench.database->lost == 1);
		CHECK(wb_idb_checkpoint_due(bench.database, bench.rig.now_ms + 100000000U, 1) == 0);

		/* The rest of the change. */
		if (kind != 2) {
			CHECK(index_new(transaction, a, "n", "n", 1, 0, &n) == WB_IDB_OK);
			CHECK(build(transaction, a, n, NULL) == WB_IDB_OK);
		}
		memset(&answer, 0, sizeof(answer));
		wb_idb_transaction_commit(transaction, commit_done, &answer);
		settle(&bench);
		CHECK(answer.told == 1);
		if (kind == 2) {
			CHECK(answer.result == WB_IDB_LOST);
			CHECK(bench.database->manifest.version == 1);
			wb_crash_store_read_faults_clear(bench.rig.store);
			bench_restart(&bench, 0);
			CHECK(bench.database->manifest.version == 1);
			CHECK(count_tree(bench.database, a, WB_IDB_TREE_DATA, 0) == 60);
		} else {
			CHECK(answer.result == WB_IDB_OK);
			CHECK(count_tree(bench.database, a, WB_IDB_TREE_DATA, 0) == 61);
			CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, n) == 61);
			check_disk(&bench);
			bench_restart(&bench, 0);
			CHECK(bench.database->manifest.version == 2);
			CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, n) == 61);
		}
		bench_stop(&bench);
	}
}

/*
 * A store removed, and M placed but told failed: the database keeps version 1,
 * takes no commit until the old M is written again, and then does.
 */
static void
test_placed_manifest(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct wb_buffer before;
	struct wb_buffer after;
	uint32_t a;
	uint32_t b;
	uint32_t i;
	size_t offset;
	size_t base;
	size_t leaves;
	int variant;

	/*
	 * variant 0: the old M written again after 2 s; 1: written at the next
	 * change of version; 2: stopped before; 3: failing for a while first;
	 * -1 finds where M is.
	 */
	offset = 0;
	wb_buffer_init(&before);
	wb_buffer_init(&after);
	for (variant = -1; variant < 4; variant++) {
		bench_start(&bench);
		transaction = upgrade_open(&bench, 1);
		CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
		CHECK(store_new(transaction, "b", NULL, 0, &b) == WB_IDB_OK);
		for (i = 1; i <= 5U; i++)
			CHECK(put_record(transaction, b, i, i, i == 2U ? LONG_LENGTH : SHORT_LENGTH) == WB_IDB_OK);
		CHECK(commit(&bench, transaction) == WB_IDB_OK);
		snapshot(bench.database, &before);
		base = wb_crash_store_attempts(bench.rig.store);
		if (variant < 0)
			wb_crash_store_enable_log(bench.rig.store, 1);
		else
			wb_crash_store_fail_placed(bench.rig.store, base + offset, EIO);
		transaction = upgrade_open(&bench, 2);
		CHECK(wb_idb_upgrade_store_remove(transaction, b) == WB_IDB_OK);
		if (variant < 0) {
			CHECK(commit(&bench, transaction) == WB_IDB_OK);
			offset = manifest_offset(&bench);
			bench_stop(&bench);
			continue;
		}
		CHECK(commit(&bench, transaction) != WB_IDB_OK);
		wb_crash_store_fail_placed(bench.rig.store, 0, 0);

		/* The old version, and nothing written for it. */
		CHECK(bench.database->manifest.version == 1);
		CHECK(wb_idb_database_busy(bench.database) == 1);
		snapshot(bench.database, &after);
		CHECK(same_bytes(&before, &after));
		leaves = count_records(&bench, 'd');
		CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
		CHECK(put_record(transaction, a, 9, 9, LONG_LENGTH) == WB_IDB_OK);
		CHECK(commit(&bench, transaction) == WB_IDB_FAILED);
		CHECK(has_record(bench.database, a, 9) == 0);
		CHECK(wb_idb_checkpoint_due(bench.database, bench.rig.now_ms + 100000000U, 1) == 0);
		CHECK(wb_idb_database_wait_ms(bench.database) <= WB_IDB_UPGRADE_AGAIN_MS);

		if (variant == 3) {
			wb_crash_store_fail_always(bench.rig.store, EIO);
			for (i = 0; i < 3U; i++)
				advance(&bench, WB_IDB_UPGRADE_AGAIN_MS);
			CHECK(bench.database->upgrade != NULL);
			transaction = NULL;
			CHECK(wb_idb_upgrade_open(bench.database, 3, &transaction) == WB_IDB_FAILED);
			CHECK(count_records(&bench, 'd') == leaves);
			wb_crash_store_fail_always(bench.rig.store, 0);
		}
		if (variant == 0 || variant == 3) {
			advance(&bench, WB_IDB_UPGRADE_AGAIN_MS);
			CHECK(bench.database->upgrade == NULL);
			CHECK(wb_idb_database_busy(bench.database) == 0);
		}
		if (variant == 1) {
			/* A change of version writes the old M first. */
			transaction = upgrade_open(&bench, 3);
			CHECK(store_new(transaction, "c", NULL, 0, &i) == WB_IDB_OK);
			CHECK(commit(&bench, transaction) == WB_IDB_OK);
			CHECK(bench.database->manifest.version == 3);
			CHECK(store_named(&bench.database->manifest, "b") == b);
			CHECK(count_tree(bench.database, b, WB_IDB_TREE_DATA, 0) == 5);
			check_disk(&bench);
			bench_stop(&bench);
			continue;
		}
		if (variant == 2) {
			/* Stopped before the old M is written: the disk holds the new one, and nothing mixed. */
			bench_restart(&bench, 1);
			CHECK(bench.database->manifest.version == 2);
			CHECK(store_named(&bench.database->manifest, "b") == 0);
			CHECK(has_record(bench.database, a, 9) == 0);
			snapshot(bench.database, &after);
			bench_stop(&bench);
			continue;
		}

		/* The old version on the disk again, and a commit passes. */
		snapshot(bench.database, &after);
		CHECK(same_bytes(&before, &after));
		CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
		CHECK(put_record(transaction, a, 9, 9, LONG_LENGTH) == WB_IDB_OK);
		CHECK(commit(&bench, transaction) == WB_IDB_OK);
		bench_restart(&bench, 1);
		CHECK(bench.database->manifest.version == 1);
		CHECK(store_named(&bench.database->manifest, "b") == b);
		CHECK(count_tree(bench.database, b, WB_IDB_TREE_DATA, 0) == 5);
		CHECK(has_record(bench.database, a, 9) == 1);
		bench_stop(&bench);
	}
	wb_buffer_release(&before);
	wb_buffer_release(&after);
}

/* A log record told failed that stays, then a change of version: it is never applied. */
static void
test_failed_log(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	uint32_t a;
	uint32_t i;
	size_t base;

	bench_start(&bench);
	transaction = upgrade_open(&bench, 1);
	CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 1, 1, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);

	/* The record of the commit is placed and told failed, and its removal fails. */
	base = wb_crash_store_attempts(bench.rig.store);
	wb_crash_store_fail_placed(bench.rig.store, base, EIO);
	wb_crash_store_fail_at(bench.rig.store, base + 1U, 1, EIO);
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 100, 100, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) != WB_IDB_OK);
	CHECK(count_records(&bench, 'a') == 1);
	wb_crash_store_fail_placed(bench.rig.store, 0, 0);

	transaction = upgrade_open(&bench, 2);
	CHECK(store_new(transaction, "b", NULL, 0, &i) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	bench_restart(&bench, 1);
	CHECK(bench.database->manifest.version == 2);
	CHECK(has_record(bench.database, a, 100) == 0);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_DATA, 0) == 1);
	bench_stop(&bench);
}

/*
 * The new M renamed but its directory not flushed, the next write failing and
 * the power cut: whichever M the disk keeps, the content is that version's.
 */
static void
test_reverted_manifest(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct wb_buffer before;
	struct wb_buffer made;
	struct wb_buffer after;
	uint32_t a;
	uint32_t b;
	uint32_t i;
	size_t offset;
	size_t base;
	uint64_t seed;
	unsigned old_kept;
	unsigned new_kept;

	offset = 0;
	old_kept = 0;
	new_kept = 0;
	wb_buffer_init(&before);
	wb_buffer_init(&made);
	wb_buffer_init(&after);
	for (seed = 0; seed <= CUT_SEEDS; seed++) {
		bench_start(&bench);
		transaction = upgrade_open(&bench, 1);
		CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
		CHECK(store_new(transaction, "b", NULL, 0, &b) == WB_IDB_OK);
		for (i = 1; i <= 3U; i++)
			CHECK(put_record(transaction, b, i, i, LONG_LENGTH) == WB_IDB_OK);
		CHECK(commit(&bench, transaction) == WB_IDB_OK);
		snapshot(bench.database, &before);
		base = wb_crash_store_attempts(bench.rig.store);
		if (seed == 0) {
			wb_crash_store_enable_log(bench.rig.store, 1);
		} else {
			wb_crash_store_cut_any(bench.rig.store, 1U << BROWSER_STORAGE_INDEXED, seed);
			wb_crash_store_fail_placed(bench.rig.store, base + offset, EIO);
			wb_crash_store_stop_at(bench.rig.store, base + offset + 1U);
		}
		transaction = upgrade_open(&bench, 2);
		CHECK(wb_idb_upgrade_store_remove(transaction, b) == WB_IDB_OK);
		CHECK(put_record(transaction, a, 7, 7, LONG_LENGTH) == WB_IDB_OK);
		if (seed == 0) {
			CHECK(commit(&bench, transaction) == WB_IDB_OK);
			offset = manifest_offset(&bench);
			snapshot(bench.database, &made);
			bench_stop(&bench);
			continue;
		}
		CHECK(commit(&bench, transaction) != WB_IDB_OK);
		advance(&bench, WB_IDB_UPGRADE_AGAIN_MS);
		bench_restart(&bench, 1);
		snapshot(bench.database, &after);
		if (bench.database->manifest.version == 1) {
			CHECK(same_bytes(&before, &after));
			old_kept++;
		} else {
			CHECK(same_bytes(&made, &after));
			new_kept++;
		}
		bench_stop(&bench);
	}
	CHECK(old_kept != 0);
	CHECK(new_kept != 0);
	wb_buffer_release(&before);
	wb_buffer_release(&made);
	wb_buffer_release(&after);
}

/* Saves every record of the disk. */
static int
image_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct image *image;
	struct saved *record;
	struct saved *grown;
	size_t capacity;

	(void)space;
	image = context;
	if (image->count == image->capacity) {
		capacity = image->capacity * 2U + 16U;
		grown = realloc(image->records, capacity * sizeof(*grown));
		CHECK(grown != NULL);
		if (grown == NULL)
			return ENOMEM;
		image->records = grown;
		image->capacity = capacity;
	}
	record = &image->records[image->count];
	snprintf(record->key, sizeof(record->key), "%s", key);
	record->bytes = malloc(length + 1U);
	CHECK(record->bytes != NULL);
	if (record->bytes == NULL)
		return ENOMEM;
	memcpy(record->bytes, bytes, length);
	record->length = length;
	image->count++;
	return 0;
}

/* Saves the records of the database. */
static void
image_save(
	struct bench *bench,
	struct image *image)
{
	memset(image, 0, sizeof(*image));
	CHECK(wb_crash_store_foreach(bench->rig.store, BROWSER_STORAGE_INDEXED, image_record, image) == 0);
}

/* Puts the saved records over what the disk holds now, leaving the others. */
static void
image_restore(
	struct bench *bench,
	const struct image *image)
{
	size_t i;

	for (i = 0; i < image->count; i++)
		CHECK(wb_crash_store_put(bench->rig.store, BROWSER_STORAGE_INDEXED, image->records[i].key, image->records[i].bytes, image->records[i].length) == 0);
}

/* Frees saved records. */
static void
image_release(
	struct image *image)
{
	size_t i;

	for (i = 0; i < image->count; i++)
		free(image->records[i].bytes);
	free(image->records);
}

/*
 * A disk where the old M came back but a log record written after the new one
 * stayed: the log chain of the new M starts elsewhere, so the old version is
 * what it was.
 */
static void
test_new_log_on_old_manifest(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct image image;
	struct wb_buffer before;
	struct wb_buffer after;
	uint32_t a;
	uint32_t i;

	bench_start(&bench);
	transaction = upgrade_open(&bench, 1);
	CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 1, 1, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 2, 2, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	wb_buffer_init(&before);
	wb_buffer_init(&after);
	snapshot(bench.database, &before);
	image_save(&bench, &image);

	/* Version 2 and a commit of it. */
	transaction = upgrade_open(&bench, 2);
	CHECK(store_new(transaction, "b", NULL, 0, &i) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 3, 3, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);

	/* The old M and what it named are back; the log record of version 2 stays. */
	image_restore(&bench, &image);
	bench_restart(&bench, 0);
	CHECK(bench.database->manifest.version == 1);
	snapshot(bench.database, &after);
	CHECK(same_bytes(&before, &after));
	image_release(&image);
	wb_buffer_release(&before);
	wb_buffer_release(&after);
	bench_stop(&bench);
}

/* A checkpoint that waits to write its M again, before and during a change of version. */
static void
test_rewriting_checkpoint(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct answer answer;
	struct wb_buffer before;
	struct wb_buffer after;
	uint32_t a;
	uint32_t i;
	size_t base;
	int when;
	int writable;

	wb_buffer_init(&before);
	wb_buffer_init(&after);
	for (when = 0; when < 2; when++) {
		for (writable = 0; writable < 2; writable++) {
			bench_start(&bench);
			transaction = upgrade_open(&bench, 1);
			CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
			CHECK(commit(&bench, transaction) == WB_IDB_OK);
			CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
			CHECK(put_record(transaction, a, 1, 1, SHORT_LENGTH) == WB_IDB_OK);
			CHECK(commit(&bench, transaction) == WB_IDB_OK);
			snapshot(bench.database, &before);
			wb_idb_checkpoint_start(bench.database);
			wb_storage_queue_flush(bench.rig.queue);
			base = wb_crash_store_attempts(bench.rig.store);

			/* The checkpoint's M is placed and told failed. */
			transaction = NULL;
			if (when == 1)
				transaction = upgrade_open(&bench, 2);
			wb_crash_store_fail_placed(bench.rig.store, base, EIO);
			if (writable == 0)
				wb_crash_store_fail_at(bench.rig.store, base + 1U, 1000000U, EIO);
			memset(&answer, 0, sizeof(answer));
			if (when == 1) {
				CHECK(put_record(transaction, a, 2, 2, SHORT_LENGTH) == WB_IDB_OK);
				wb_idb_transaction_commit(transaction, commit_done, &answer);
				settle(&bench);
				CHECK(answer.told == 1);
			} else {
				settle(&bench);
				CHECK(wb_idb_checkpoint_rewriting(bench.database) == 1);
				transaction = NULL;
				if (wb_idb_upgrade_open(bench.database, 2, &transaction) == WB_IDB_OK) {
					CHECK(put_record(transaction, a, 2, 2, SHORT_LENGTH) == WB_IDB_OK);
					wb_idb_transaction_commit(transaction, commit_done, &answer);
					settle(&bench);
					CHECK(answer.told == 1);
				} else {
					answer.result = WB_IDB_FAILED;
				}
			}
			wb_crash_store_fail_placed(bench.rig.store, 0, 0);
			wb_crash_store_fail_at(bench.rig.store, 0, 0, 0);
			if (writable != 0) {
				CHECK(answer.result == WB_IDB_OK);
				CHECK(bench.database->manifest.version == 2);
				CHECK(count_tree(bench.database, a, WB_IDB_TREE_DATA, 0) == 2);
				check_disk(&bench);
			} else {
				CHECK(answer.result == WB_IDB_FAILED);
				CHECK(bench.database->manifest.version == 1);
				CHECK(bench.database->upgrade == NULL);
				snapshot(bench.database, &after);
				CHECK(same_bytes(&before, &after));
				CHECK(wb_idb_checkpoint_rewriting(bench.database) == 1);
				for (i = 0; i < 4U && bench.database->checkpoint != NULL; i++)
					advance(&bench, 600000U);
				CHECK(bench.database->checkpoint == NULL);
				snapshot(bench.database, &after);
				CHECK(same_bytes(&before, &after));
			}
			bench_stop(&bench);
		}
	}
	wb_buffer_release(&before);
	wb_buffer_release(&after);
}

/*
 * A change of version that removes a store with V records and makes another,
 * with every kind of failure at every change it makes.
 */
static void
test_failures_of_change(void)
{
	struct bench bench;
	struct answer answer;
	struct wb_idb_transaction *transaction;
	struct wb_buffer before;
	struct wb_buffer made;
	struct wb_buffer after;
	enum wb_idb_result result;
	size_t base;
	size_t attempts;
	size_t at;
	uint32_t i;
	int kind;
	unsigned runs;
	unsigned failed;

	wb_buffer_init(&before);
	wb_buffer_init(&made);
	wb_buffer_init(&after);
	prepare_values(&bench);
	snapshot(bench.database, &before);
	CHECK(rebuild_values(&bench, &answer) == WB_IDB_OK);
	settle(&bench);
	CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
	check_new_values(&bench);
	check_disk(&bench);
	snapshot(bench.database, &made);
	bench_stop(&bench);

	runs = 0;
	failed = test_failures;
	for (kind = FAIL_STOP; kind <= FAIL_PLACED_STOPPED; kind++) {
		for (at = 0; test_failures == failed; at++) {
			prepare_values(&bench);
			base = wb_crash_store_attempts(bench.rig.store);
			if (kind == FAIL_STOP)
				wb_crash_store_stop_at(bench.rig.store, base + at);
			if (kind == FAIL_ONCE)
				wb_crash_store_fail_at(bench.rig.store, base + at, 1, EIO);
			if (kind == FAIL_LASTING)
				wb_crash_store_fail_at(bench.rig.store, base + at, 1000000U, EIO);
			if (kind == FAIL_PLACED || kind == FAIL_PLACED_STOPPED)
				wb_crash_store_fail_placed(bench.rig.store, base + at, EIO);
			result = rebuild_values(&bench, &answer);
			settle(&bench);
			attempts = wb_crash_store_attempts(bench.rig.store);
			runs++;
			if (result == WB_IDB_OK)
				CHECK(answer.told == 1);
			if (kind == FAIL_STOP || kind == FAIL_PLACED_STOPPED) {
				/*
				 * A new M placed and not written over is what
				 * opens: it must still have what it names.
				 */
				bench_restart(&bench, 0);
			} else {
				wb_crash_store_fail_at(bench.rig.store, 0, 0, 0);
				wb_crash_store_fail_placed(bench.rig.store, 0, 0);
				for (i = 0; i < 3U; i++)
					advance(&bench, WB_IDB_UPGRADE_AGAIN_MS);
				CHECK(bench.database->upgrade == NULL);
				snapshot(bench.database, &after);
				if (result == WB_IDB_OK && answer.result == WB_IDB_OK)
					CHECK(same_bytes(&made, &after));
				else
					CHECK(same_bytes(&before, &after));
				bench_restart(&bench, 0);
			}
			snapshot(bench.database, &after);
			if (bench.database->manifest.version == 1)
				CHECK(same_bytes(&before, &after));
			else
				CHECK(same_bytes(&made, &after));

			/* A change that succeeds leaves nothing else on the disk. */
			transaction = upgrade_open(&bench, bench.database->manifest.version + 1U);
			CHECK(commit(&bench, transaction) == WB_IDB_OK);
			check_disk(&bench);
			bench_stop(&bench);
			if (attempts <= base + at)
				break;
		}
	}
	printf("failures of a change of version: %u runs\n", runs);
	wb_buffer_release(&before);
	wb_buffer_release(&made);
	wb_buffer_release(&after);
}
/*
 * A record with a long indexed string keeps its keys in V records too.  When
 * it is replaced, the old ones go with the next checkpoint: with a long one
 * the new value's two stay (data and keys), with a short one none does.
 */
static void
test_replaced_back(void)
{
	struct bench bench;
	struct wb_idb_transaction *transaction;
	uint32_t a;
	uint32_t n;
	uint32_t i;

	bench_start(&bench);
	transaction = upgrade_open(&bench, 1);
	CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
	CHECK(index_new(transaction, a, "s", "s", 0, 0, &n) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 1, 1, LONG_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(count_records(&bench, 'e') == 2);

	/* Replaced twice, each time with its keys outside or not. */
	for (i = 0; i < 2U; i++) {
		CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
		CHECK(put_record(transaction, a, 1, 2U + i, i == 0 ? LONG_LENGTH : SHORT_LENGTH) == WB_IDB_OK);
		CHECK(commit(&bench, transaction) == WB_IDB_OK);
		wb_idb_checkpoint_start(bench.database);
		settle(&bench);
		CHECK(count_records(&bench, 'e') == (i == 0 ? 2U : 0U));
		CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, n) == 1);
		check_disk(&bench);
	}

	/* The same when one transaction replaces its own record. */
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 1, 4, LONG_LENGTH) == WB_IDB_OK);
	CHECK(put_record(transaction, a, 1, 5, LONG_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	wb_idb_checkpoint_start(bench.database);
	settle(&bench);
	CHECK(count_records(&bench, 'e') == 2);
	check_disk(&bench);
	bench_stop(&bench);
}
#endif

#ifdef INDEXED_TEST_LARGE
/* Seconds of the monotonic clock. */
static double
now_seconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* Three indexes over 100000 records: each step is short, and every record is in each. */
static void
test_large_index_build(void)
{
	static const char *const names[3] = { "n", "m", "s" };
	struct bench bench;
	struct wb_idb_transaction *transaction;
	struct wb_buffer after;
	double start;
	double longest;
	double spent;
	uint32_t a;
	uint32_t index[3];
	uint32_t i;
	unsigned steps;
	int finished;

	bench_start(&bench);
	transaction = upgrade_open(&bench, 1);
	CHECK(store_new(transaction, "a", NULL, 0, &a) == WB_IDB_OK);
	for (i = 1; i <= LARGE_RECORDS; i++)
		CHECK(put_record(transaction, a, i, i, SHORT_LENGTH) == WB_IDB_OK);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);

	transaction = upgrade_open(&bench, 2);
	CHECK(index_new(transaction, a, "n", "n", 1, 0, &index[0]) == WB_IDB_OK);
	CHECK(index_new(transaction, a, "m", "m", 0, 1, &index[1]) == WB_IDB_OK);
	CHECK(index_new(transaction, a, "s", "s", 0, 0, &index[2]) == WB_IDB_OK);
	longest = 0;
	steps = 0;
	wb_buffer_init(&after);
	for (i = 0; i < 3U; i++) {
		after.length = 0;
		finished = 0;
		while (finished == 0 && steps < 100000U) {
			start = now_seconds();
			CHECK(wb_idb_upgrade_index_step(transaction, a, index[i], &after, &finished) == WB_IDB_OK);
			spent = now_seconds() - start;
			if (spent > longest)
				longest = spent;
			steps++;
		}
		printf("index %s built\n", names[i]);
	}
	wb_buffer_release(&after);
	printf("steps %u, the longest %.1f ms\n", steps, longest * 1000.0);
	CHECK(longest <= 0.020);
	CHECK(commit(&bench, transaction) == WB_IDB_OK);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, index[0]) == LARGE_RECORDS);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, index[1]) == LARGE_RECORDS * 2U);
	CHECK(count_tree(bench.database, a, WB_IDB_TREE_INDEX, index[2]) == LARGE_RECORDS);
	bench_stop(&bench);
}
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/*
 * The change of version of the failure test with its N-th allocation failing:
 * it takes effect or changes nothing, and after a restart and a change that
 * succeeds nothing is left that M does not name.
 */
static void
test_alloc_failures(void)
{
	struct bench bench;
	struct answer answer;
	struct wb_idb_transaction *transaction;
	struct wb_buffer before;
	struct wb_buffer made;
	struct wb_buffer after;
	enum wb_idb_result result;
	size_t fail_at;
	size_t calls;
	size_t live;
	unsigned succeeded;
	unsigned given;
	unsigned failed;
	uint32_t i;

	wb_buffer_init(&before);
	wb_buffer_init(&made);
	wb_buffer_init(&after);
	CHECK(wb_buffer_reserve(&before, 1048576U) == 0);
	CHECK(wb_buffer_reserve(&made, 1048576U) == 0);
	CHECK(wb_buffer_reserve(&after, 1048576U) == 0);
	prepare_values(&bench);
	snapshot(bench.database, &before);
	CHECK(rebuild_values(&bench, &answer) == WB_IDB_OK);
	settle(&bench);
	snapshot(bench.database, &made);
	bench_stop(&bench);

	succeeded = 0;
	given = 0;
	failed = test_failures;
	for (fail_at = 1; ; fail_at++) {
		live = alloc_live_now();
		prepare_values(&bench);
		alloc_arm(fail_at);
		result = rebuild_values(&bench, &answer);
		settle(&bench);
		for (i = 0; i < 3U && bench.database->upgrade != NULL; i++)
			advance(&bench, WB_IDB_UPGRADE_AGAIN_MS);
		calls = alloc_disarm();
		CHECK(bench.database->upgrade == NULL);
		snapshot(bench.database, &after);
		if (result == WB_IDB_OK && answer.result == WB_IDB_OK) {
			CHECK(answer.told == 1);
			CHECK(same_bytes(&made, &after));
			succeeded++;
		} else {
			CHECK(calls >= fail_at);
			CHECK(same_bytes(&before, &after));
			given++;
		}
		bench_restart(&bench, 0);
		transaction = upgrade_open(&bench, bench.database->manifest.version + 1U);
		CHECK(commit(&bench, transaction) == WB_IDB_OK);
		check_disk(&bench);
		bench_stop(&bench);
		CHECK(alloc_live_now() == live);
		if (calls < fail_at || test_failures != failed)
			break;
	}
	printf("change of version: %zu allocation points, %u given up, %u done\n", fail_at - 1U, given, succeeded);
	wb_buffer_release(&before);
	wb_buffer_release(&made);
	wb_buffer_release(&after);
}

/* Allocation hooks: counting and failing only the test's thread while armed. */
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
