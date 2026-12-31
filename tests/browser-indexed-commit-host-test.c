/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/indexed-commit: commits of transactions written to the
 * log over the crash store behind the real queue.  What the database holds
 * after a commit, and after the engine started again, is compared with what the
 * answers of the commits say it must hold: a commit told OK is whole, one told
 * failed is not seen, and no record ever names a value that cannot be read.
 *
 * The database has one store with a multiEntry index on "m".  A record is made
 * of its key and a version number: { m: [key, VERSION_BASE + version], p: a string }
 * whose string is long (the value goes to V records) unless the version is a
 * multiple of three.
 *
 * Built twice by tests/browser-indexed-commit-host-test.sh: with ASan and
 * UBSan, and with INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (no
 * allocation between the last log record's done and the commits' answers, and
 * every N-th allocation of a commit failing).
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

/* The H and K of the databases of the tests. */
#define TEST_H		0xaaU
#define TEST_K		0xbbU

/* The storage key of the databases. */
#define TEST_SITE	"https://a.example"

/* The keys of the small scenarios are 1 to STATE_KEYS - 1. */
#define STATE_KEYS	16U

/* The records of the split commit, and the length of their strings (kept inside). */
#define SPLIT_RECORDS	1600U
#define SPLIT_LENGTH	32000U

/* A version's key in the index, so that it meets no record's key. */
#define VERSION_BASE	100000.0

/* The records of a commit of two log records whose allocations fail one by one. */
#define ALLOC_RECORDS	600U

/* The records with the longest keys, and the units of the strings their keys hold. */
#define LARGEST_RECORDS	8U
#define LARGEST_UNITS	1000000U

/* The length of a string that goes to V records. */
#define LONG_LENGTH	40000U

/* The commits of a failure scenario and the failures it can have. */
#define COMMITS		5U

enum failure {
	FAIL_STOP,		/* the power goes at the N-th change */
	FAIL_ONCE,		/* the N-th change fails */
	FAIL_MANY,		/* four changes from the N-th on fail */
	FAIL_LASTING,		/* every change from the N-th on fails until the commits are over */
	FAIL_PLACED		/* the N-th change happens and is told failed */
};

/* What a database holds: the version of each key, 0 for absent. */
struct state {
	uint32_t version[STATE_KEYS];
};

/* One change of a scenario's commit: a put of a version, or a delete for version 0. */
struct change {
	uint32_t key;
	uint32_t version;
};

/* One commit of a scenario. */
struct step {
	struct change changes[3];
	size_t count;
};

/* The bench: the rig, the cache and up to two databases. */
struct bench {
	struct rig rig;
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_database *database[2];
};

/* The answer of one commit. */
struct answer {
	int told;
	enum wb_idb_result result;
};

static const struct step test_steps[COMMITS] = {
	{ { { 1, 1 }, { 2, 2 } }, 2 },
	{ { { 1, 4 }, { 3, 3 } }, 2 },
	{ { { 2, 0 }, { 4, 5 } }, 2 },
	{ { { 3, 7 }, { 5, 6 } }, 2 },
	{ { { 1, 8 }, { 4, 0 } }, 2 }
};

/* The commit after the failures. */
static const struct step test_after = { { { 6, 10 } }, 1 };

#ifndef INDEXED_TEST_ALLOC_HOOK
/* The commit onto a full disk: three value records and one log record. */
static const struct step test_large = { { { 7, 1 }, { 8, 2 }, { 9, 4 } }, 3 };
#endif

static unsigned test_checks;
static unsigned test_failures;
static struct wb_buffer test_site;
static struct wb_units test_title;

#define CHECK(condition) test_check((condition), #condition, __LINE__)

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
static void test_no_allocation_after_log(void);
static void test_commit_alloc_failures(void);
static void test_split_alloc_failures(void);
#else
static void test_group(void);
static void test_largest_changes(void);
static void largest_key(struct wb_buffer *out, uint32_t number);
static void largest_value(struct wb_buffer *out, uint32_t number);
static void make_room(struct bench *bench);
static void test_split_cut(void);
static void test_failure_scenarios(void);
static void test_split_failures(void);
static void test_placed_and_kept(void);
static void test_full_disk(void);
static int state_matches(struct bench *bench, const struct state *state);
static void scenario(int kind, size_t at, size_t *attempts);
static size_t count_values(struct bench *bench);
static int count_value(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
#endif

static void split_put(struct wb_idb_transaction *transaction, uint32_t count, uint32_t version);
static void check_split(struct bench *bench, uint32_t count, uint32_t version);

static void test_check(int ok, const char *what, unsigned line);
static void number_key(struct wb_buffer *out, double number);
static void put_ascii(struct wb_buffer *out, const char *text);
static void put_number(struct wb_buffer *out, double number);
static void make_value(uint32_t key, uint32_t version, size_t length, struct wb_buffer *out);
static size_t length_of(uint32_t version);
static void build_manifest(struct wb_idb_manifest *manifest, uint64_t database);
static void units_of(struct wb_units *units, const char *text);
static void bench_start(struct bench *bench, size_t databases);
static void bench_open_database(struct bench *bench, size_t at);
static void bench_stop(struct bench *bench);
static void bench_restart(struct bench *bench, size_t databases, int cut);
static void commit_done(void *context, enum wb_idb_result result);
static struct wb_idb_transaction *make_step(struct bench *bench, size_t database, const struct step *step);
static enum wb_idb_result commit_step(struct bench *bench, size_t database, const struct step *step);
static void apply_step(struct state *state, const struct step *step);
static void check_state(struct bench *bench, size_t database, const struct state *state);
static void put_record(struct wb_idb_transaction *transaction, uint32_t key, uint32_t version, size_t length);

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
	wb_buffer_init(&test_site);
	CHECK(wb_buffer_append(&test_site, TEST_SITE, strlen(TEST_SITE)) == 0);
	wb_units_init(&test_title);
	CHECK(wb_units_append(&test_title, title, 2) == 0);

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_no_allocation_after_log();
	test_commit_alloc_failures();
	test_split_alloc_failures();
#else
	test_group();
	test_failure_scenarios();
	test_placed_and_kept();
	test_full_disk();
	test_largest_changes();
	test_split_cut();
	test_split_failures();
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

/* Makes the key of a number into out. */
static void
number_key(
	struct wb_buffer *out,
	double number)
{
	struct wb_idb_key_writer writer;

	wb_buffer_init(out);
	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_number(&writer, number) == 0);
	CHECK(wb_idb_key_writer_end(&writer) == 0);
	CHECK(wb_buffer_append(out, writer.key.data, writer.key.length) == 0);
	wb_idb_key_writer_release(&writer);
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

/* The serialized record { m: [key, VERSION_BASE + version], p: a string of length }. */
static void
make_value(
	uint32_t key,
	uint32_t version,
	size_t length,
	struct wb_buffer *out)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t *units;
	size_t i;

	out->length = 0;
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	put_ascii(out, "o");
	put_number(out, 2.0);
	put_ascii(out, "m");
	put_ascii(out, "a");
	put_number(out, 2.0);
	put_ascii(out, "d");
	put_number(out, (double)key);
	put_ascii(out, "d");
	put_number(out, VERSION_BASE + (double)version);
	put_ascii(out, "p");
	put_ascii(out, "s");
	units = malloc(length * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)('a' + (i + version) % 26U);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	free(units);
}

/* The length of the string of a version. */
static size_t
length_of(
	uint32_t version)
{
	if (version % 3U == 0)
		return 10U;
	return LONG_LENGTH;
}

/* UTF-16 units of an ASCII text. */
static void
units_of(
	struct wb_units *units,
	const char *text)
{
	uint16_t unit;
	size_t i;

	wb_units_init(units);
	for (i = 0; i < strlen(text); i++) {
		unit = (uint16_t)text[i];
		CHECK(wb_units_append(units, &unit, 1) == 0);
	}
}

/* The manifest of a test database: a store and its multiEntry index on "m". */
static void
build_manifest(
	struct wb_idb_manifest *manifest,
	uint64_t database)
{
	struct wb_idb_manifest_store store;
	struct wb_idb_manifest_index index;
	struct wb_units path;

	CHECK(wb_buffer_append(&manifest->site, TEST_SITE, strlen(TEST_SITE)) == 0);
	CHECK(wb_units_append(&manifest->name, test_title.data, test_title.length) == 0);
	manifest->k = TEST_K;
	manifest->made = 5;
	manifest->number = database;
	manifest->generation = 1;
	manifest->version = 1;
	manifest->log_start = 1;
	manifest->log_before = 0x1234;
	manifest->next_leaf = 1;
	manifest->next_value = 1;
	manifest->next_store = 2;
	manifest->next_index = 2;

	memset(&store, 0, sizeof(store));
	store.id = 1;
	store.next_key = 1;
	units_of(&store.name, "s");
	wb_vector_init(&store.path.strings, sizeof(struct wb_units));
	wb_vector_init(&store.values, sizeof(struct wb_idb_manifest_value));
	wb_vector_init(&store.indexes, sizeof(struct wb_idb_manifest_index));
	wb_vector_init(&store.data.leaves, sizeof(struct wb_idb_manifest_leaf));
	wb_vector_init(&store.back.leaves, sizeof(struct wb_idb_manifest_leaf));

	memset(&index, 0, sizeof(index));
	index.id = 1;
	index.multi_entry = 1;
	units_of(&index.name, "i");
	index.path.kind = WB_IDB_PATH_ONE;
	wb_vector_init(&index.path.strings, sizeof(struct wb_units));
	units_of(&path, "m");
	CHECK(wb_vector_push(&index.path.strings, &path) == 0);
	wb_vector_init(&index.tree.leaves, sizeof(struct wb_idb_manifest_leaf));
	CHECK(wb_vector_push(&store.indexes, &index) == 0);
	CHECK(wb_vector_push(&manifest->stores, &store) == 0);
}

/* A rig with the manifests of the databases, opened. */
static void
bench_start(
	struct bench *bench,
	size_t databases)
{
	struct wb_idb_manifest manifest;
	struct wb_buffer record;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	size_t i;

	memset(bench, 0, sizeof(*bench));
	CHECK(rig_open(&bench->rig) == 0);
	for (i = 0; i < databases; i++) {
		wb_idb_manifest_init(&manifest);
		build_manifest(&manifest, i + 1U);
		wb_buffer_init(&record);
		CHECK(wb_idb_manifest_write(&manifest, &record) == 0);
		memset(&name, 0, sizeof(name));
		name.kind = 'b';
		name.h = TEST_H;
		name.k = TEST_K;
		name.database = i + 1U;
		wb_idb_name_write(&name, text);
		CHECK(wb_crash_store_put(bench->rig.store, BROWSER_STORAGE_INDEXED, text, record.data, record.length) == 0);
		wb_buffer_release(&record);
		wb_idb_manifest_release(&manifest);
	}
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench->cache) == WB_IDB_OK);
	for (i = 0; i < databases; i++)
		bench_open_database(bench, i);
}

/* Opens one database of the bench. */
static void
bench_open_database(
	struct bench *bench,
	size_t at)
{
	struct wb_idb_name name;
	int present;

	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = at + 1U;
	present = 0;
	CHECK(wb_idb_database_open(bench->rig.io, bench->cache, &name, &test_site, &test_title, &bench->database[at], &present) == WB_IDB_OK);
	CHECK(present == 1);
	rig_settle(&bench->rig);
}

/* Frees the bench. */
static void
bench_stop(
	struct bench *bench)
{
	rig_settle(&bench->rig);
	wb_idb_database_free(bench->database[0]);
	wb_idb_database_free(bench->database[1]);
	wb_idb_leaf_cache_close(bench->cache);
	rig_close(&bench->rig);
}

/* Starts the engine again over the same records, the power cut first with cut. */
static void
bench_restart(
	struct bench *bench,
	size_t databases,
	int cut)
{
	size_t i;

	rig_settle(&bench->rig);
	for (i = 0; i < 2U; i++) {
		wb_idb_database_free(bench->database[i]);
		bench->database[i] = NULL;
	}
	wb_idb_leaf_cache_close(bench->cache);
	bench->cache = NULL;
	CHECK(rig_restart(&bench->rig, cut) == 0);
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench->cache) == WB_IDB_OK);
	for (i = 0; i < databases; i++)
		bench_open_database(bench, i);
}

/* Records the answer of a commit. */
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

/* Puts one record of a version with a string of length. */
static void
put_record(
	struct wb_idb_transaction *transaction,
	uint32_t key,
	uint32_t version,
	size_t length)
{
	struct wb_idb_put put;
	struct wb_buffer primary;
	struct wb_buffer value;

	number_key(&primary, (double)key);
	wb_buffer_init(&value);
	make_value(key, version, length, &value);
	memset(&put, 0, sizeof(put));
	put.store = 1;
	put.key = primary.data;
	put.key_length = primary.length;
	put.value = value.data;
	put.length = value.length;
	CHECK(wb_idb_transaction_put(transaction, &put) == WB_IDB_OK);
	wb_buffer_release(&value);
	wb_buffer_release(&primary);
}

/* A transaction holding the changes of a step. */
static struct wb_idb_transaction *
make_step(
	struct bench *bench,
	size_t database,
	const struct step *step)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_range range;
	struct wb_buffer key;
	size_t i;

	transaction = NULL;
	CHECK(wb_idb_transaction_open(bench->database[database], 1, &transaction) == WB_IDB_OK);
	if (transaction == NULL)
		return NULL;
	for (i = 0; i < step->count; i++) {
		if (step->changes[i].version != 0) {
			put_record(transaction, step->changes[i].key, step->changes[i].version, length_of(step->changes[i].version));
			continue;
		}
		number_key(&key, (double)step->changes[i].key);
		memset(&range, 0, sizeof(range));
		range.lower = key.data;
		range.lower_length = key.length;
		range.lower_including = 1;
		range.upper = key.data;
		range.upper_length = key.length;
		range.upper_including = 1;
		CHECK(wb_idb_transaction_delete(transaction, 1, &range) == WB_IDB_OK);
		wb_buffer_release(&key);
	}
	return transaction;
}

/* Commits a step and waits for its answer. */
static enum wb_idb_result
commit_step(
	struct bench *bench,
	size_t database,
	const struct step *step)
{
	struct wb_idb_transaction *transaction;
	struct answer answer;

	transaction = make_step(bench, database, step);
	if (transaction == NULL)
		return WB_IDB_FAILED;
	memset(&answer, 0, sizeof(answer));
	wb_idb_transaction_commit(transaction, commit_done, &answer);
	rig_settle(&bench->rig);
	CHECK(answer.told == 1);
	return answer.result;
}

/* What a step changes. */
static void
apply_step(
	struct state *state,
	const struct step *step)
{
	size_t i;

	for (i = 0; i < step->count; i++)
		state->version[step->changes[i].key] = step->changes[i].version;
}

/*
 * The database holds exactly the records of the state: their values read back,
 * the back items and the two index items of each.
 */
static void
check_state(
	struct bench *bench,
	size_t database,
	const struct state *state)
{
	struct wb_idb_tree data;
	struct wb_idb_tree back;
	struct wb_idb_tree index;
	struct wb_idb_seen seen;
	struct wb_buffer key;
	struct wb_buffer number;
	struct wb_buffer expected;
	struct wb_buffer bytes;
	uint32_t at;
	uint32_t count;
	uint32_t i;
	int present;

	wb_idb_database_tree(bench->database[database], NULL, 1, WB_IDB_TREE_DATA, 0, &data);
	wb_idb_database_tree(bench->database[database], NULL, 1, WB_IDB_TREE_BACK, 0, &back);
	wb_idb_database_tree(bench->database[database], NULL, 1, WB_IDB_TREE_INDEX, 1, &index);
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&expected);
	wb_buffer_init(&bytes);
	count = 0;
	for (at = 0; at < STATE_KEYS; at++) {
		number_key(&key, (double)at);
		present = 0;
		CHECK(wb_idb_tree_find(&data, key.data, key.length, &seen, &present) == WB_IDB_OK);
		CHECK(present == (state->version[at] != 0));
		if (present != 0 && state->version[at] != 0) {
			count++;
			make_value(at, state->version[at], length_of(state->version[at]), &expected);
			if (seen.outside != 0) {
				bytes.length = 0;
				CHECK(wb_idb_tree_value(&data, &seen, &bytes) == WB_IDB_OK);
				CHECK(bytes.length == expected.length && memcmp(bytes.data, expected.data, bytes.length) == 0);
			} else {
				CHECK(seen.payload.length == expected.length && memcmp(seen.payload.data, expected.data, expected.length) == 0);
			}

			/* The index items of the key and of the version. */
			for (i = 0; i < 2U; i++) {
				number_key(&number, i == 0 ? (double)at : VERSION_BASE + (double)state->version[at]);
				CHECK(wb_buffer_append(&number, key.data, key.length) == 0);
				present = 0;
				CHECK(wb_idb_tree_find(&index, number.data, number.length, &seen, &present) == WB_IDB_OK);
				CHECK(present == 1);
				wb_buffer_release(&number);
			}
		}
		wb_buffer_release(&key);
	}
	CHECK(wb_idb_tree_count(&data) == count);
	CHECK(wb_idb_tree_count(&back) == count);
	CHECK(wb_idb_tree_count(&index) == (uint64_t)count * 2U);
	wb_idb_seen_release(&seen);
	wb_buffer_release(&expected);
	wb_buffer_release(&bytes);
}

/* Puts the records 1 to count of a version, each kept inside the log. */
static void
split_put(
	struct wb_idb_transaction *transaction,
	uint32_t count,
	uint32_t version)
{
	uint32_t key;

	for (key = 1; key <= count; key++)
		put_record(transaction, key, version, SPLIT_LENGTH);
}

/* The records 1 to count are all of the version. */
static void
check_split(
	struct bench *bench,
	uint32_t count,
	uint32_t version)
{
	struct wb_idb_tree data;
	struct wb_idb_tree index;
	struct wb_idb_seen seen;
	struct wb_buffer key;
	struct wb_buffer expected;
	uint32_t at;
	int present;
	unsigned failed;

	wb_idb_database_tree(bench->database[0], NULL, 1, WB_IDB_TREE_DATA, 0, &data);
	wb_idb_database_tree(bench->database[0], NULL, 1, WB_IDB_TREE_INDEX, 1, &index);
	CHECK(wb_idb_tree_count(&data) == count);
	CHECK(wb_idb_tree_count(&index) == (uint64_t)count * 2U);
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&expected);
	failed = test_failures;
	for (at = 1; at <= count && test_failures == failed; at++) {
		number_key(&key, (double)at);
		present = 0;
		CHECK(wb_idb_tree_find(&data, key.data, key.length, &seen, &present) == WB_IDB_OK);
		make_value(at, version, SPLIT_LENGTH, &expected);
		CHECK(present == 1 && seen.payload.length == expected.length && memcmp(seen.payload.data, expected.data, expected.length) == 0);
		wb_buffer_release(&key);
	}
	wb_idb_seen_release(&seen);
	wb_buffer_release(&expected);
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Tells, without counting failures, whether the database holds the state. */
static int
state_matches(
	struct bench *bench,
	const struct state *state)
{
	struct wb_idb_tree data;
	struct wb_idb_seen seen;
	struct wb_buffer key;
	struct wb_buffer expected;
	struct wb_buffer bytes;
	uint32_t at;
	int present;
	int same;

	wb_idb_database_tree(bench->database[0], NULL, 1, WB_IDB_TREE_DATA, 0, &data);
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&expected);
	wb_buffer_init(&bytes);
	same = 1;
	for (at = 0; at < STATE_KEYS && same != 0; at++) {
		number_key(&key, (double)at);
		present = 0;
		if (wb_idb_tree_find(&data, key.data, key.length, &seen, &present) != WB_IDB_OK)
			same = 0;
		if (present != (state->version[at] != 0))
			same = 0;
		if (same != 0 && present != 0) {
			make_value(at, state->version[at], length_of(state->version[at]), &expected);
			bytes.length = 0;
			if (seen.outside != 0) {
				if (wb_idb_tree_value(&data, &seen, &bytes) != WB_IDB_OK)
					same = 0;
			} else {
				CHECK(wb_buffer_append(&bytes, seen.payload.data, seen.payload.length) == 0);
			}
			if (bytes.length != expected.length || memcmp(bytes.data, expected.data, bytes.length) != 0)
				same = 0;
		}
		wb_buffer_release(&key);
	}
	wb_idb_seen_release(&seen);
	wb_buffer_release(&expected);
	wb_buffer_release(&bytes);
	return same;
}

/*
 * Ten commits made one after another without waiting go into at most two log
 * records, each answers once and all are there after a restart.
 */
static void
test_group(void)
{
	struct wb_idb_transaction *transaction;
	struct answer answers[10];
	struct state state;
	struct bench bench;
	uint64_t before;
	uint32_t i;

	bench_start(&bench, 1);
	memset(&state, 0, sizeof(state));
	memset(answers, 0, sizeof(answers));
	before = bench.database[0]->log_number;
	for (i = 0; i < 10U; i++) {
		transaction = NULL;
		CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
		put_record(transaction, i + 1U, i + 1U, length_of(i + 1U));
		wb_idb_transaction_commit(transaction, commit_done, &answers[i]);
		state.version[i + 1U] = i + 1U;
	}
	CHECK(wb_idb_database_busy(bench.database[0]) == 1);
	rig_settle(&bench.rig);
	for (i = 0; i < 10U; i++)
		CHECK(answers[i].told == 1 && answers[i].result == WB_IDB_OK);
	CHECK(bench.database[0]->log_number - before <= 2U);
	CHECK(wb_idb_database_busy(bench.database[0]) == 0);
	check_state(&bench, 0, &state);
	bench_restart(&bench, 1, 0);
	check_state(&bench, 0, &state);

	/* A commit with nothing to write answers at once; an abort leaves nothing. */
	CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
	memset(answers, 0, sizeof(answers));
	wb_idb_transaction_commit(transaction, commit_done, &answers[0]);
	CHECK(answers[0].told == 1 && answers[0].result == WB_IDB_OK);
	CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
	put_record(transaction, 12, 1, LONG_LENGTH);
	wb_idb_transaction_abort(transaction);
	rig_settle(&bench.rig);
	CHECK(wb_idb_database_busy(bench.database[0]) == 0);
	check_state(&bench, 0, &state);
	bench_restart(&bench, 1, 0);
	check_state(&bench, 0, &state);
	bench_stop(&bench);
}

/*
 * Five commits with values in V records with one failure at the N-th change of
 * the disk, then a commit that must succeed, then a restart.  Gives the number
 * of changes of the five when attempts is not NULL (and fails nothing).
 */
static void
scenario(
	int kind,
	size_t at,
	size_t *attempts)
{
	struct state state;
	struct state prefix[COMMITS + 1U];
	struct bench bench;
	enum wb_idb_result result;
	size_t base;
	size_t i;
	size_t confirmed;
	size_t j;
	int matched;

	bench_start(&bench, 1);
	wb_crash_store_cut_any(bench.rig.store, 1U << BROWSER_STORAGE_INDEXED, 7U + at);
	base = wb_crash_store_attempts(bench.rig.store);
	if (attempts == NULL && kind == FAIL_STOP)
		wb_crash_store_stop_at(bench.rig.store, base + at);
	if (attempts == NULL && kind == FAIL_ONCE)
		wb_crash_store_fail_at(bench.rig.store, base + at, 1, EIO);
	if (attempts == NULL && kind == FAIL_MANY)
		wb_crash_store_fail_at(bench.rig.store, base + at, 4, EIO);
	if (attempts == NULL && kind == FAIL_LASTING)
		wb_crash_store_fail_at(bench.rig.store, base + at, 100000, EIO);
	if (attempts == NULL && kind == FAIL_PLACED)
		wb_crash_store_fail_placed(bench.rig.store, base + at, EIO);

	/* The five commits; what each one adds when it is told OK. */
	memset(&state, 0, sizeof(state));
	memset(prefix, 0, sizeof(prefix));
	confirmed = 0;
	for (i = 0; i < COMMITS; i++) {
		prefix[i + 1U] = prefix[i];
		apply_step(&prefix[i + 1U], &test_steps[i]);
		result = commit_step(&bench, 0, &test_steps[i]);
		if (kind == FAIL_STOP && attempts == NULL) {
			if (result == WB_IDB_OK && wb_crash_store_stopped(bench.rig.store) == 0)
				confirmed = i + 1U;
			continue;
		}
		CHECK(result == WB_IDB_OK || result == WB_IDB_FAILED);
		if (result == WB_IDB_OK)
			apply_step(&state, &test_steps[i]);
	}
	if (attempts != NULL) {
		*attempts = wb_crash_store_attempts(bench.rig.store) - base;
		check_state(&bench, 0, &state);
		bench_stop(&bench);
		return;
	}

	/* A power cut: the state after some of the commits, never fewer than were confirmed. */
	if (kind == FAIL_STOP) {
		bench_restart(&bench, 1, 1);
		matched = 0;
		for (j = confirmed; j <= COMMITS; j++) {
			if (state_matches(&bench, &prefix[j]) != 0) {
				matched = 1;
				check_state(&bench, 0, &prefix[j]);
				break;
			}
		}
		CHECK(matched == 1);
		bench_stop(&bench);
		return;
	}

	/* What was told is what is seen; with the disk well again the next commit goes through. */
	check_state(&bench, 0, &state);
	wb_crash_store_fail_at(bench.rig.store, 0, 0, 0);
	wb_crash_store_fail_placed(bench.rig.store, 0, 0);
	CHECK(commit_step(&bench, 0, &test_after) == WB_IDB_OK);
	apply_step(&state, &test_after);
	CHECK(wb_idb_database_busy(bench.database[0]) == 0);
	check_state(&bench, 0, &state);
	bench_restart(&bench, 1, 1);
	check_state(&bench, 0, &state);
	bench_stop(&bench);
}

/* Each kind of failure at every change the five commits make. */
static void
test_failure_scenarios(void)
{
	size_t attempts;
	size_t at;
	unsigned failed;
	int kind;

	scenario(FAIL_ONCE, 0, &attempts);
	CHECK(attempts >= COMMITS * 2U);
	for (kind = FAIL_STOP; kind <= FAIL_PLACED; kind++) {
		failed = test_failures;
		for (at = 0; at < attempts + 2U; at++) {
			scenario(kind, at, NULL);
			if (test_failures != failed) {
				printf("scenario %d failed at %zu\n", kind, at);
				break;
			}
		}
	}
	printf("failure scenarios: %zu changes\n", attempts);
}

/*
 * A log record that happened but was told failed, whose removal fails too:
 * another database's commit flushes the disk, the power is cut, and whatever
 * comes back still reads its values.
 */
static void
test_placed_and_kept(void)
{
	static const struct step first = { { { 1, 1 } }, 1 };
	static const struct step second = { { { 1, 2 } }, 1 };
	static const struct step other = { { { 2, 4 } }, 1 };
	struct state before;
	struct state after;
	struct bench bench;
	size_t base;
	int seen;

	bench_start(&bench, 2);
	wb_crash_store_cut_any(bench.rig.store, 1U << BROWSER_STORAGE_INDEXED, 99);
	CHECK(commit_step(&bench, 0, &first) == WB_IDB_OK);

	/* The V record, then the log record (placed, told failed), then its removal (fails). */
	base = wb_crash_store_attempts(bench.rig.store);
	wb_crash_store_fail_placed(bench.rig.store, base + 1U, EIO);
	wb_crash_store_fail_at(bench.rig.store, base + 2U, 1, EIO);
	CHECK(commit_step(&bench, 0, &second) == WB_IDB_FAILED);
	CHECK(wb_idb_database_busy(bench.database[0]) == 1);
	memset(&before, 0, sizeof(before));
	apply_step(&before, &first);
	check_state(&bench, 0, &before);

	/* Another database writes, then the power goes. */
	CHECK(commit_step(&bench, 1, &other) == WB_IDB_OK);
	bench_restart(&bench, 2, 1);
	after = before;
	apply_step(&after, &second);
	seen = state_matches(&bench, &before);
	if (seen != 0)
		check_state(&bench, 0, &before);
	else
		check_state(&bench, 0, &after);
	bench_stop(&bench);
}

/* A full disk: the commit answers FULL and every value record it made is gone. */
static void
test_full_disk(void)
{
	struct state state;
	struct bench bench;
	size_t values;
	size_t base;
	size_t at;

	for (at = 0; at < 4U; at++) {
		bench_start(&bench, 1);
		memset(&state, 0, sizeof(state));
		CHECK(commit_step(&bench, 0, &test_steps[0]) == WB_IDB_OK);
		apply_step(&state, &test_steps[0]);
		values = count_values(&bench);
		base = wb_crash_store_attempts(bench.rig.store);
		wb_crash_store_fail_at(bench.rig.store, base + at, 1, ENOSPC);
		CHECK(commit_step(&bench, 0, &test_large) == WB_IDB_FULL);
		CHECK(count_values(&bench) == values);
		check_state(&bench, 0, &state);
		wb_crash_store_fail_at(bench.rig.store, 0, 0, 0);
		bench_stop(&bench);
	}
}

/* Counts the V records on the disk. */
static size_t
count_values(
	struct bench *bench)
{
	size_t count;

	count = 0;
	CHECK(wb_crash_store_foreach(bench->rig.store, BROWSER_STORAGE_INDEXED, count_value, &count) == 0);
	return count;
}

/* One record of the store. */
static int
count_value(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	size_t *count;

	(void)space;
	(void)bytes;
	(void)length;
	count = context;
	if (key[0] == 'e')
		(*count)++;
	return 0;
}

/* Moves the changes into leaves, so that the next commit finds empty tables. */
static void
make_room(
	struct bench *bench)
{
	unsigned round;

	wb_idb_checkpoint_start(bench->database[0]);
	for (round = 0; round < 10000U && bench->database[0]->checkpoint != NULL; round++) {
		rig_settle(&bench->rig);
		wb_idb_database_run(bench->database[0]);
	}
	CHECK(bench->database[0]->checkpoint == NULL);
	rig_settle(&bench->rig);
}

/*
 * A commit of 50 MiB of changes takes three log records or more, and with the
 * power cut at any of them it is wholly there or not at all.
 */
static void
test_split_cut(void)
{
	struct wb_idb_transaction *transaction;
	struct answer answer;
	struct bench bench;
	size_t base;
	size_t records;
	size_t at;
	unsigned old;
	unsigned new;
	unsigned failed;
	struct wb_idb_tree data;
	struct wb_idb_seen seen;
	struct wb_buffer key;
	struct wb_buffer expected;
	int present;

	records = 0;
	old = 0;
	new = 0;
	failed = test_failures;
	for (at = 0; records == 0 || at <= records; at++) {
		bench_start(&bench, 1);
		CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
		split_put(transaction, SPLIT_RECORDS, 1);
		memset(&answer, 0, sizeof(answer));
		wb_idb_transaction_commit(transaction, commit_done, &answer);
		rig_settle(&bench.rig);
		CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
		if (records == 0) {
			records = bench.database[0]->log_count;
			CHECK(records >= 3U);
			printf("split commit: %zu log records\n", records);
		}

		/* The first version into leaves, then the second, the power cut at one of its records. */
		make_room(&bench);
		wb_crash_store_cut_any(bench.rig.store, 1U << BROWSER_STORAGE_INDEXED, at + 3U);
		base = wb_crash_store_attempts(bench.rig.store);
		wb_crash_store_stop_at(bench.rig.store, base + at);
		CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
		split_put(transaction, SPLIT_RECORDS, 2);
		memset(&answer, 0, sizeof(answer));
		wb_idb_transaction_commit(transaction, commit_done, &answer);
		rig_settle(&bench.rig);
		bench_restart(&bench, 1, 1);

		/* Record 1 tells which version came back; all must be of it. */
		wb_idb_database_tree(bench.database[0], NULL, 1, WB_IDB_TREE_DATA, 0, &data);
		memset(&seen, 0, sizeof(seen));
		number_key(&key, 1.0);
		present = 0;
		CHECK(wb_idb_tree_find(&data, key.data, key.length, &seen, &present) == WB_IDB_OK);
		wb_buffer_init(&expected);
		make_value(1, 2, SPLIT_LENGTH, &expected);
		if (present != 0 && seen.payload.length == expected.length && memcmp(seen.payload.data, expected.data, expected.length) == 0) {
			new++;
			check_split(&bench, SPLIT_RECORDS, 2);
		} else {
			old++;
			check_split(&bench, SPLIT_RECORDS, 1);
		}
		wb_buffer_release(&key);
		wb_buffer_release(&expected);
		wb_idb_seen_release(&seen);
		bench_stop(&bench);
		if (test_failures != failed)
			break;
	}
	printf("split cut: %u times the first version, %u times the second\n", old, new);
	CHECK(old > 0 && new > 0);
}

/* An array of -0 and a string of LARGEST_UNITS units that starts with the number. */
static void
largest_key(
	struct wb_buffer *out,
	uint32_t number)
{
	struct wb_idb_key_writer writer;
	uint16_t *units;
	size_t i;

	units = malloc(LARGEST_UNITS * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < LARGEST_UNITS; i++)
		units[i] = 'a';
	units[0] = (uint16_t)('a' + number);
	wb_buffer_init(out);
	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_array_open(&writer) == 0);
	CHECK(wb_idb_key_writer_number(&writer, -0.0) == 0);
	CHECK(wb_idb_key_writer_string(&writer, units, LARGEST_UNITS) == 0);
	CHECK(wb_idb_key_writer_array_close(&writer) == 0);
	CHECK(wb_idb_key_writer_end(&writer) == 0);
	CHECK(wb_buffer_append(out, writer.key.data, writer.key.length) == 0);
	wb_idb_key_writer_release(&writer);
	free(units);
}

/* The record { m: [the same array as a key] } of a number. */
static void
largest_value(
	struct wb_buffer *out,
	uint32_t number)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t *units;
	size_t i;

	units = malloc(LARGEST_UNITS * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < LARGEST_UNITS; i++)
		units[i] = 'b';
	units[0] = (uint16_t)('a' + number);
	wb_buffer_init(out);
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	put_ascii(out, "o");
	put_number(out, 1.0);
	put_ascii(out, "m");
	put_ascii(out, "a");
	put_number(out, 1.0);
	put_ascii(out, "a");
	put_number(out, 2.0);
	put_ascii(out, "d");
	put_number(out, -0.0);
	put_ascii(out, "s");
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = LARGEST_UNITS;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	free(units);
}

/*
 * The largest changes the interface can make (keys near their limit, all with a
 * -0 to keep) go into several log records and come back after a restart.
 */
static void
test_largest_changes(void)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_tree data;
	struct wb_idb_tree index;
	struct wb_idb_put put;
	struct wb_idb_seen seen;
	struct answer answer;
	struct bench bench;
	struct wb_buffer key;
	struct wb_buffer value;
	uint32_t i;
	int present;

	bench_start(&bench, 1);
	CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
	for (i = 0; i < LARGEST_RECORDS; i++) {
		largest_key(&key, i);
		largest_value(&value, i);
		memset(&put, 0, sizeof(put));
		put.store = 1;
		put.key = key.data;
		put.key_length = key.length;
		put.value = value.data;
		put.length = value.length;
		CHECK(wb_idb_transaction_put(transaction, &put) == WB_IDB_OK);
		wb_buffer_release(&value);
		wb_buffer_release(&key);
	}
	memset(&answer, 0, sizeof(answer));
	wb_idb_transaction_commit(transaction, commit_done, &answer);
	rig_settle(&bench.rig);
	CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
	CHECK(bench.database[0]->log_count >= 3U);
	printf("largest changes: %zu log records, %llu bytes\n", (size_t)bench.database[0]->log_count, (unsigned long long)bench.database[0]->log_bytes);

	bench_restart(&bench, 1, 1);
	wb_idb_database_tree(bench.database[0], NULL, 1, WB_IDB_TREE_DATA, 0, &data);
	wb_idb_database_tree(bench.database[0], NULL, 1, WB_IDB_TREE_INDEX, 1, &index);
	CHECK(wb_idb_tree_count(&data) == LARGEST_RECORDS);
	CHECK(wb_idb_tree_count(&index) == LARGEST_RECORDS);
	memset(&seen, 0, sizeof(seen));
	for (i = 0; i < LARGEST_RECORDS; i++) {
		largest_key(&key, i);
		present = 0;
		CHECK(wb_idb_tree_find(&data, key.data, key.length, &seen, &present) == WB_IDB_OK);
		CHECK(present == 1);
		wb_buffer_release(&key);
	}
	wb_idb_seen_release(&seen);
	bench_stop(&bench);
}

/* A split commit with one of its changes failing, then one that succeeds. */
static void
test_split_failures(void)
{
	struct wb_idb_transaction *transaction;
	struct answer answer;
	struct bench bench;
	size_t base;
	size_t at;
	unsigned failed;
	int kind;

	failed = test_failures;
	for (kind = FAIL_ONCE; kind <= FAIL_PLACED; kind++) {
		for (at = 0; at < 4U; at++) {
			bench_start(&bench, 1);
			CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
			split_put(transaction, SPLIT_RECORDS, 1);
			memset(&answer, 0, sizeof(answer));
			wb_idb_transaction_commit(transaction, commit_done, &answer);
			rig_settle(&bench.rig);
			CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
			make_room(&bench);

			wb_crash_store_cut_any(bench.rig.store, 1U << BROWSER_STORAGE_INDEXED, at + 5U);
			base = wb_crash_store_attempts(bench.rig.store);
			if (kind == FAIL_ONCE)
				wb_crash_store_fail_at(bench.rig.store, base + at, 1, EIO);
			if (kind == FAIL_MANY)
				wb_crash_store_fail_at(bench.rig.store, base + at, 4, EIO);
			if (kind == FAIL_LASTING)
				wb_crash_store_fail_at(bench.rig.store, base + at, 100000, EIO);
			if (kind == FAIL_PLACED)
				wb_crash_store_fail_placed(bench.rig.store, base + at, EIO);
			CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
			split_put(transaction, SPLIT_RECORDS, 2);
			memset(&answer, 0, sizeof(answer));
			wb_idb_transaction_commit(transaction, commit_done, &answer);
			rig_settle(&bench.rig);
			CHECK(answer.told == 1 && answer.result == WB_IDB_FAILED);
			check_split(&bench, SPLIT_RECORDS, 1);

			/* The next commit takes the same numbers; after a restart it is what is there. */
			wb_crash_store_fail_at(bench.rig.store, 0, 0, 0);
			wb_crash_store_fail_placed(bench.rig.store, 0, 0);
			CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
			split_put(transaction, SPLIT_RECORDS, 4);
			memset(&answer, 0, sizeof(answer));
			wb_idb_transaction_commit(transaction, commit_done, &answer);
			rig_settle(&bench.rig);
			CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
			bench_restart(&bench, 1, 1);
			check_split(&bench, SPLIT_RECORDS, 4);
			bench_stop(&bench);
			if (test_failures != failed) {
				printf("split failure %d at %zu\n", kind, at);
				return;
			}
		}
	}
}
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/* The allocations counted when the done of a commit ran. */
static size_t test_allocations_at_done;

/* Records the answer and the allocations since the counter was armed. */
static void
counting_done(
	void *context,
	enum wb_idb_result result)
{
	pthread_mutex_lock(&alloc_lock);
	test_allocations_at_done = alloc_calls;
	pthread_mutex_unlock(&alloc_lock);
	commit_done(context, result);
}

/* Between the last log record's done and the answer nothing is allocated. */
static void
test_no_allocation_after_log(void)
{
	struct wb_idb_transaction *transaction;
	struct answer answers[2];
	struct bench bench;
	uint32_t version;

	for (version = 1; version <= 3U; version += 2U) {
		bench_start(&bench, 1);
		memset(answers, 0, sizeof(answers));
		CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
		put_record(transaction, 1, version, length_of(version));
		wb_idb_transaction_commit(transaction, counting_done, &answers[0]);

		/* The V records, then the log record is built and given to the queue. */
		wb_storage_queue_flush(bench.rig.queue);
		wb_idb_io_pump(bench.rig.io);
		wb_storage_queue_flush(bench.rig.queue);
		CHECK(answers[0].told == 0);

		/* The pump that takes the record's done answers the commit. */
		test_allocations_at_done = 999;
		alloc_arm(0);
		wb_idb_io_pump(bench.rig.io);
		(void)alloc_disarm();
		CHECK(answers[0].told == 1 && answers[0].result == WB_IDB_OK);
		CHECK(test_allocations_at_done == 0);
		bench_stop(&bench);
	}
}

/*
 * A commit with its N-th allocation failing: OK or failed, never half, and
 * the next commit goes through; nothing is left behind.
 */
static void
test_commit_alloc_failures(void)
{
	struct wb_idb_transaction *transaction;
	struct answer answer;
	struct state state;
	struct bench bench;
	size_t fail_at;
	size_t calls;
	size_t live;

	for (fail_at = 1; ; fail_at++) {
		live = alloc_live_now();
		bench_start(&bench, 1);
		memset(&state, 0, sizeof(state));
		CHECK(commit_step(&bench, 0, &test_steps[0]) == WB_IDB_OK);
		apply_step(&state, &test_steps[0]);
		transaction = make_step(&bench, 0, &test_steps[1]);
		memset(&answer, 0, sizeof(answer));
		alloc_arm(fail_at);
		wb_idb_transaction_commit(transaction, commit_done, &answer);
		rig_settle(&bench.rig);
		calls = alloc_disarm();
		CHECK(answer.told == 1);
		if (answer.result == WB_IDB_OK) {
			apply_step(&state, &test_steps[1]);
		} else {
			CHECK(calls >= fail_at);
			CHECK(answer.result == WB_IDB_NO_MEMORY || answer.result == WB_IDB_FAILED);
		}
		check_state(&bench, 0, &state);
		CHECK(commit_step(&bench, 0, &test_after) == WB_IDB_OK);
		apply_step(&state, &test_after);
		check_state(&bench, 0, &state);
		bench_restart(&bench, 1, 0);
		check_state(&bench, 0, &state);
		bench_stop(&bench);
		CHECK(alloc_live_now() == live);
		if (calls < fail_at || test_failures != 0)
			break;
	}
	printf("commit: %zu allocation points\n", fail_at - 1U);
}

/*
 * A commit of two log records with its N-th allocation failing: all of the new
 * version or all of the old, and the next commit goes through.
 */
static void
test_split_alloc_failures(void)
{
	struct wb_idb_transaction *transaction;
	struct answer answer;
	struct bench bench;
	size_t fail_at;
	size_t calls;
	size_t live;
	unsigned failed;

	failed = test_failures;
	for (fail_at = 1; ; fail_at++) {
		live = alloc_live_now();
		bench_start(&bench, 1);
		CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
		split_put(transaction, ALLOC_RECORDS, 1);
		memset(&answer, 0, sizeof(answer));
		wb_idb_transaction_commit(transaction, commit_done, &answer);
		rig_settle(&bench.rig);
		CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
		CHECK(bench.database[0]->log_count == 2U);

		CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
		split_put(transaction, ALLOC_RECORDS, 2);
		memset(&answer, 0, sizeof(answer));
		alloc_arm(fail_at);
		wb_idb_transaction_commit(transaction, commit_done, &answer);
		rig_settle(&bench.rig);
		calls = alloc_disarm();
		CHECK(answer.told == 1);
		if (answer.result == WB_IDB_OK) {
			check_split(&bench, ALLOC_RECORDS, 2);
		} else {
			CHECK(calls >= fail_at);
			CHECK(answer.result == WB_IDB_NO_MEMORY || answer.result == WB_IDB_FAILED);
			check_split(&bench, ALLOC_RECORDS, 1);
		}
		CHECK(wb_idb_transaction_open(bench.database[0], 1, &transaction) == WB_IDB_OK);
		split_put(transaction, ALLOC_RECORDS, 4);
		memset(&answer, 0, sizeof(answer));
		wb_idb_transaction_commit(transaction, commit_done, &answer);
		rig_settle(&bench.rig);
		CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
		bench_restart(&bench, 1, 0);
		check_split(&bench, ALLOC_RECORDS, 4);
		bench_stop(&bench);
		CHECK(alloc_live_now() == live);
		if (calls < fail_at || test_failures != failed)
			break;
	}
	printf("split commit: %zu allocation points\n", fail_at - 1U);
}

/* Allocation hooks: counting and failing only the test's thread while armed. */
static int
alloc_take(void)
{
	int fail;

	fail = 0;
	pthread_mutex_lock(&alloc_lock);
	if (alloc_armed != 0 && pthread_equal(pthread_self(), alloc_engine)) {
		alloc_calls++;
		if (alloc_calls == alloc_fail_at)
			fail = 1;
	}
	pthread_mutex_unlock(&alloc_lock);
	return fail;
}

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

static size_t
alloc_live_now(void)
{
	size_t count;

	pthread_mutex_lock(&alloc_lock);
	count = alloc_live_count;
	pthread_mutex_unlock(&alloc_lock);
	return count;
}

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
