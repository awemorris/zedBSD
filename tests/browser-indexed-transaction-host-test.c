/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/indexed-transaction: random puts, adds, deletes,
 * clears and generator moves of one transaction after another, compared with a
 * plain table of the records held by the test.  The trees the index keys make
 * are worked out here from the fields each record was made of, by the rules of
 * the specification (a unique index, a multiEntry index, a key path of two
 * strings, -0 kept as the original key), not taken from the code under test.
 *
 * Built twice by tests/browser-indexed-transaction-host-test.sh: with ASan and
 * UBSan, and with INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (every N-th
 * allocation of one request failing changes nothing and leaks nothing).
 */

#define _GNU_SOURCE

#include "tests/browser-indexed-rig.h"
#include "tests/browser-storage-crash.h"

#include "base/base.h"
#include "storage/indexed-back.h"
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

/* The H, K and number of the database of the tests. */
#define TEST_H		0xaaU
#define TEST_K		0xbbU
#define TEST_DB		1U

/* The storage key and the name of the database. */
#define TEST_SITE	"https://a.example"

/* The primary keys a record may have, the numbers 0 to MODEL_KEYS - 1. */
#define MODEL_KEYS	160U

/* The indexes: 1 unique "a", 2 multiEntry "m", 3 ["s1", "s2"] of store 1; 4 "id" of store 2. */
#define INDEXES		4U

/* The most items of one index tree: four keys a record of the multiEntry one. */
#define ITEMS_MAX	(MODEL_KEYS * 4U)

/* How the field m of a record is written. */
enum m_kind {
	M_NONE,
	M_ONE,
	M_ARRAY
};

/* The fields one record of the test was made of. */
struct record {
	int present;
	int minus_key;		/* the primary key 0 written as -0 */
	int a_kind;		/* 0 none, 1 a number, 2 true (not a key) */
	int a;			/* the number of a; -1 is -0 */
	int m_kind;
	int m_count;
	int m[4];
	int s1;			/* 0 none, else a letter */
	int has_s2;
	int s2;			/* -1 is -0 */
	uint32_t pad;		/* the length of the string p */
};

/* What a transaction or the database holds: two stores and the generator of the second. */
struct model {
	struct record store[2][MODEL_KEYS];
	uint64_t next_key;
};

/* One key as the test writes it: its bytes and, with a -0, the original ones. */
struct test_key {
	struct wb_buffer key;
	struct wb_buffer original;
};

/* One item of an index tree the test expects. */
struct item {
	struct test_key joined;
};

/* The database under test and what it rests on: a bench on a disk, or memory only. */
struct bench {
	struct rig rig;
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_database *database;
	int disk;
};

static unsigned test_checks;
static unsigned test_failures;
static uint64_t test_random = UINT64_C(0x853c49e6748fea9b);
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
static void test_alloc_failures(int disk);
#endif

static void test_check(int ok, const char *what, unsigned line);
static uint32_t pick(uint32_t limit);
static void number_key(struct test_key *out, double number);
static void string_key(struct wb_idb_key_writer *writer, int letter);
static void take_key(struct test_key *out, struct wb_idb_key_writer *writer);
static void key_release(struct test_key *key);
static double number_of(int value);
static void primary_key(struct test_key *out, uint32_t at, int minus);
static void make_value(const struct record *record, int store, struct wb_buffer *out);
static void put_ascii(struct wb_buffer *out, const char *text);
static void put_number(struct wb_buffer *out, double number);
static void random_record(struct record *record, int store);
static size_t record_keys(const struct record *record, uint32_t at, uint32_t index, struct test_key *keys);
static int key_order(const struct test_key *left, const struct test_key *right);
static int item_order(const void *left, const void *right);
static void build_manifest(struct wb_idb_manifest *manifest);
static void add_store(struct wb_idb_manifest *manifest, uint32_t id, int generates, const char *path);
static void add_index(struct wb_idb_manifest *manifest, uint32_t id, int unique, int multi, const char *first, const char *second);
static void add_path(struct wb_idb_manifest_path *path, const char *first, const char *second);
static void units_of(struct wb_units *units, const char *text);
static void bench_start(struct bench *bench, int disk);
static void bench_stop(struct bench *bench);
static void bench_reopen(struct bench *bench);
static void bench_open_database(struct bench *bench);
static void commit_done(void *context, enum wb_idb_result result);
static enum wb_idb_result commit_wait(struct bench *bench, struct wb_idb_transaction *transaction);
static void check_content(struct bench *bench, struct wb_idb_transaction *transaction, const struct model *model);
static void check_data(struct bench *bench, const struct wb_idb_tree *tree, const struct model *model, int store);
static void check_back(struct bench *bench, const struct wb_idb_tree *tree, const struct model *model, int store);
static void check_index(struct bench *bench, const struct wb_idb_tree *tree, const struct model *model, uint32_t index);
static void check_bytes(const struct wb_idb_tree *tree, const struct wb_idb_seen *seen, const struct wb_buffer *expected);
static enum wb_idb_result expected_put(const struct model *model, int store, uint32_t at, const struct record *record, int add);
static void one_operation(struct wb_idb_transaction *transaction, struct model *model);
static void do_put(struct wb_idb_transaction *transaction, struct model *model, int store, uint32_t at, const struct record *record, int add);
static void do_delete(struct wb_idb_transaction *transaction, struct model *model, int store);
static void test_random_operations(int disk, unsigned operations);
static void test_full(void);
static void test_long_index_keys(void);
static void make_keys_value(uint32_t count, struct wb_buffer *out);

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
	test_alloc_failures(0);
	test_alloc_failures(1);
#else
	test_random_operations(0, 50000U);
	test_full();
	test_random_operations(1, 50000U);
	test_long_index_keys();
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

/* A number below limit, the same every run. */
static uint32_t
pick(
	uint32_t limit)
{
	test_random ^= test_random << 13;
	test_random ^= test_random >> 7;
	test_random ^= test_random << 17;
	return (uint32_t)((test_random >> 8) % limit);
}

/* A number key. */
static void
number_key(
	struct test_key *out,
	double number)
{
	struct wb_idb_key_writer writer;

	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_number(&writer, number) == 0);
	take_key(out, &writer);
}

/* A string of one letter into a writer of an array key. */
static void
string_key(
	struct wb_idb_key_writer *writer,
	int letter)
{
	uint16_t unit;

	unit = (uint16_t)letter;
	CHECK(wb_idb_key_writer_string(writer, &unit, 1) == 0);
}

/* Ends a writer and copies its bytes out. */
static void
take_key(
	struct test_key *out,
	struct wb_idb_key_writer *writer)
{
	wb_buffer_init(&out->key);
	wb_buffer_init(&out->original);
	CHECK(wb_idb_key_writer_end(writer) == 0);
	CHECK(wb_buffer_append(&out->key, writer->key.data, writer->key.length) == 0);
	if (writer->minus_zero)
		CHECK(wb_buffer_append(&out->original, writer->original.data, writer->original.length) == 0);
	wb_idb_key_writer_release(writer);
}

/* Frees the bytes of a key. */
static void
key_release(
	struct test_key *key)
{
	wb_buffer_release(&key->key);
	wb_buffer_release(&key->original);
}

/* The number a field means; -1 is -0. */
static double
number_of(
	int value)
{
	if (value < 0)
		return -0.0;
	return (double)value;
}

/* The primary key of a record. */
static void
primary_key(
	struct test_key *out,
	uint32_t at,
	int minus)
{
	double number;

	number = (double)at;
	if (at == 0 && minus != 0)
		number = -0.0;
	number_key(out, number);
}

/* Appends an ASCII string item. */
static void
put_ascii(
	struct wb_buffer *out,
	const char *text)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t units[16];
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

/*
 * The serialized object of a record: { a, m, s1, s2, p } with the fields it
 * has; store 2 has p only, its key is put into "id".
 */
static void
make_value(
	const struct record *record,
	int store,
	struct wb_buffer *out)
{
	uint16_t *pad_units;
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	char letter[2];
	uint32_t fields;
	size_t i;
	int n;

	fields = 1;
	if (store == 0)
		fields += (record->a_kind != 0) + (record->m_kind != M_NONE) + (record->s1 != 0) + (record->has_s2 != 0);
	out->length = 0;
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	put_ascii(out, "o");
	put_number(out, (double)fields);
	if (store == 0 && record->a_kind != 0) {
		put_ascii(out, "a");
		if (record->a_kind == 2) {
			put_ascii(out, "t");
		} else {
			put_ascii(out, "d");
			put_number(out, number_of(record->a));
		}
	}
	if (store == 0 && record->m_kind == M_ONE) {
		put_ascii(out, "m");
		put_ascii(out, "d");
		put_number(out, (double)record->m[0]);
	}
	if (store == 0 && record->m_kind == M_ARRAY) {
		put_ascii(out, "m");
		put_ascii(out, "a");
		put_number(out, (double)record->m_count);
		for (n = 0; n < record->m_count; n++) {
			put_ascii(out, "d");
			put_number(out, (double)record->m[n]);
		}
	}
	if (store == 0 && record->s1 != 0) {
		letter[0] = (char)record->s1;
		letter[1] = '\0';
		put_ascii(out, "s1");
		put_ascii(out, "s");
		put_ascii(out, letter);
	}
	if (store == 0 && record->has_s2 != 0) {
		put_ascii(out, "s2");
		put_ascii(out, "d");
		put_number(out, number_of(record->s2));
	}

	/* The padding string. */
	put_ascii(out, "p");
	put_ascii(out, "s");
	pad_units = malloc((record->pad + 1U) * sizeof(*pad_units));
	CHECK(pad_units != NULL);
	for (i = 0; i < record->pad; i++)
		pad_units[i] = (uint16_t)('a' + i % 26U);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = pad_units;
	item.length = record->pad;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	free(pad_units);
}

/* Makes a record with random fields. */
static void
random_record(
	struct record *record,
	int store)
{
	int n;

	memset(record, 0, sizeof(*record));
	record->present = 1;
	record->pad = pick(40U);
	if (pick(20U) == 0)
		record->pad = pick(100U * 1024U);
	if (store != 0)
		return;
	record->a_kind = pick(8U) == 0 ? 0 : (pick(10U) == 0 ? 2 : 1);
	record->a = (int)pick(MODEL_KEYS * 3U) - 1;
	record->m_kind = (int)pick(3U);
	record->m_count = (int)pick(5U);
	if (record->m_kind == M_ONE)
		record->m_count = 1;
	for (n = 0; n < 4; n++)
		record->m[n] = (int)pick(12U);
	record->s1 = pick(5U) == 0 ? 0 : 'x' + (int)pick(3U);
	record->has_s2 = pick(6U) != 0;
	record->s2 = (int)pick(5U) - 1;
}

/*
 * The index keys of a record, ascending and each once, as the key path of the
 * index says; keys has room for four.
 */
static size_t
record_keys(
	const struct record *record,
	uint32_t at,
	uint32_t index,
	struct test_key *keys)
{
	struct wb_idb_key_writer writer;
	int values[4];
	size_t count;
	size_t i;
	size_t j;
	int n;
	int held;

	if (index == 1U) {
		if (record->a_kind != 1)
			return 0;
		number_key(&keys[0], number_of(record->a));
		return 1;
	}
	if (index == 4U) {
		primary_key(&keys[0], at, record->minus_key);
		return 1;
	}
	if (index == 3U) {
		if (record->s1 == 0 || record->has_s2 == 0)
			return 0;
		wb_idb_key_writer_begin(&writer);
		CHECK(wb_idb_key_writer_array_open(&writer) == 0);
		string_key(&writer, record->s1);
		CHECK(wb_idb_key_writer_number(&writer, number_of(record->s2)) == 0);
		CHECK(wb_idb_key_writer_array_close(&writer) == 0);
		take_key(&keys[0], &writer);
		return 1;
	}

	/* multiEntry: each element once, in ascending order; a single number is one key. */
	if (record->m_kind == M_NONE)
		return 0;
	count = 0;
	for (n = 0; n < record->m_count; n++) {
		held = 0;
		for (i = 0; i < count; i++) {
			if (values[i] == record->m[n])
				held = 1;
		}
		if (held == 0) {
			for (j = count; j > 0 && values[j - 1U] > record->m[n]; j--)
				values[j] = values[j - 1U];
			values[j] = record->m[n];
			count++;
		}
	}
	for (i = 0; i < count; i++)
		number_key(&keys[i], (double)values[i]);
	return count;
}

/* The order of two keys by their comparison bytes. */
static int
key_order(
	const struct test_key *left,
	const struct test_key *right)
{
	return wb_idb_key_compare(left->key.data, left->key.length, right->key.data, right->key.length);
}

/* The order of two items of an index tree. */
static int
item_order(
	const void *left,
	const void *right)
{
	const struct item *a;
	const struct item *b;

	a = left;
	b = right;
	return key_order(&a->joined, &b->joined);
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

/* A key path of one string, two, or none. */
static void
add_path(
	struct wb_idb_manifest_path *path,
	const char *first,
	const char *second)
{
	struct wb_units units;

	wb_vector_init(&path->strings, sizeof(struct wb_units));
	path->kind = WB_IDB_PATH_NONE;
	if (first == NULL)
		return;
	path->kind = WB_IDB_PATH_ONE;
	units_of(&units, first);
	CHECK(wb_vector_push(&path->strings, &units) == 0);
	if (second == NULL)
		return;
	path->kind = WB_IDB_PATH_SEQUENCE;
	units_of(&units, second);
	CHECK(wb_vector_push(&path->strings, &units) == 0);
}

/* One object store of the manifest. */
static void
add_store(
	struct wb_idb_manifest *manifest,
	uint32_t id,
	int generates,
	const char *path)
{
	struct wb_idb_manifest_store store;
	char name[2];

	memset(&store, 0, sizeof(store));
	store.id = id;
	store.auto_increment = generates;
	store.next_key = 1;
	name[0] = (char)('r' + id);
	name[1] = '\0';
	units_of(&store.name, name);
	add_path(&store.path, path, NULL);
	wb_vector_init(&store.values, sizeof(struct wb_idb_manifest_value));
	wb_vector_init(&store.indexes, sizeof(struct wb_idb_manifest_index));
	wb_vector_init(&store.data.leaves, sizeof(struct wb_idb_manifest_leaf));
	wb_vector_init(&store.back.leaves, sizeof(struct wb_idb_manifest_leaf));
	CHECK(wb_vector_push(&manifest->stores, &store) == 0);
}

/* One index of the last store. */
static void
add_index(
	struct wb_idb_manifest *manifest,
	uint32_t id,
	int unique,
	int multi,
	const char *first,
	const char *second)
{
	struct wb_idb_manifest_store *store;
	struct wb_idb_manifest_index index;
	char name[3];

	store = wb_vector_at(&manifest->stores, manifest->stores.count - 1U);
	memset(&index, 0, sizeof(index));
	index.id = id;
	index.unique = unique;
	index.multi_entry = multi;
	name[0] = 'i';
	name[1] = (char)('0' + id);
	name[2] = '\0';
	units_of(&index.name, name);
	add_path(&index.path, first, second);
	wb_vector_init(&index.tree.leaves, sizeof(struct wb_idb_manifest_leaf));
	CHECK(wb_vector_push(&store->indexes, &index) == 0);
}

/* The manifest of the test database: two stores and four indexes, no leaves. */
static void
build_manifest(
	struct wb_idb_manifest *manifest)
{
	CHECK(wb_buffer_append(&manifest->site, TEST_SITE, strlen(TEST_SITE)) == 0);
	CHECK(wb_units_append(&manifest->name, test_title.data, test_title.length) == 0);
	manifest->k = TEST_K;
	manifest->made = 5;
	manifest->number = TEST_DB;
	manifest->generation = 1;
	manifest->version = 1;
	manifest->log_start = 1;
	manifest->log_before = 0x1234;
	manifest->next_leaf = 1;
	manifest->next_value = 1;
	manifest->next_store = 3;
	manifest->next_index = 5;
	add_store(manifest, 1, 0, NULL);
	add_index(manifest, 1, 1, 0, "a", NULL);
	add_index(manifest, 2, 0, 1, "m", NULL);
	add_index(manifest, 3, 0, 0, "s1", "s2");
	add_store(manifest, 2, 1, "id");
	add_index(manifest, 4, 0, 0, "id", NULL);
}

/* Starts a database of the manifest: on a disk, or in memory only. */
static void
bench_start(
	struct bench *bench,
	int disk)
{
	struct wb_idb_manifest manifest;
	struct wb_idb_database *database;
	struct wb_buffer record;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];

	memset(bench, 0, sizeof(*bench));
	bench->disk = disk;
	if (disk != 0) {
		CHECK(rig_open(&bench->rig) == 0);
		wb_idb_manifest_init(&manifest);
		build_manifest(&manifest);
		wb_buffer_init(&record);
		CHECK(wb_idb_manifest_write(&manifest, &record) == 0);
		memset(&name, 0, sizeof(name));
		name.kind = 'b';
		name.h = TEST_H;
		name.k = TEST_K;
		name.database = TEST_DB;
		wb_idb_name_write(&name, text);
		CHECK(wb_crash_store_put(bench->rig.store, BROWSER_STORAGE_INDEXED, text, record.data, record.length) == 0);
		wb_buffer_release(&record);
		wb_idb_manifest_release(&manifest);
		CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench->cache) == WB_IDB_OK);
		bench_open_database(bench);
		return;
	}

	/* In memory only: no layer of writes, every value inside. */
	database = calloc(1, sizeof(*database));
	CHECK(database != NULL);
	database->name.h = TEST_H;
	database->name.k = TEST_K;
	database->name.database = TEST_DB;
	wb_idb_manifest_init(&database->manifest);
	build_manifest(&database->manifest);
	CHECK(wb_idb_changes_init(&database->live, &database->manifest, 11) == WB_IDB_OK);
	CHECK(wb_idb_changes_init(&database->frozen, &database->manifest, 13) == WB_IDB_OK);
	database->next_value = 1;
	bench->database = database;
}

/* Opens the database of a bench on a disk. */
static void
bench_open_database(
	struct bench *bench)
{
	struct wb_idb_name name;
	int present;

	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = TEST_DB;
	present = 0;
	CHECK(wb_idb_database_open(bench->rig.io, bench->cache, &name, &test_site, &test_title, &bench->database, &present) == WB_IDB_OK);
	CHECK(present == 1);
	rig_settle(&bench->rig);
}

/* Frees the database and the bench. */
static void
bench_stop(
	struct bench *bench)
{
	if (bench->disk != 0)
		rig_settle(&bench->rig);
	wb_idb_database_free(bench->database);
	wb_idb_leaf_cache_close(bench->cache);
	if (bench->disk != 0)
		rig_close(&bench->rig);
}

/* Starts the engine again over the same records and opens the database. */
static void
bench_reopen(
	struct bench *bench)
{
	rig_settle(&bench->rig);
	CHECK(wb_idb_database_busy(bench->database) == 0);
	wb_idb_database_free(bench->database);
	bench->database = NULL;
	wb_idb_leaf_cache_close(bench->cache);
	CHECK(rig_restart(&bench->rig, 0) == 0);
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench->cache) == WB_IDB_OK);
	bench_open_database(bench);
}

/* The answer of a commit. */
struct answer {
	int told;
	enum wb_idb_result result;
};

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

/* Commits and waits for the answer. */
static enum wb_idb_result
commit_wait(
	struct bench *bench,
	struct wb_idb_transaction *transaction)
{
	struct answer answer;

	memset(&answer, 0, sizeof(answer));
	wb_idb_transaction_commit(transaction, commit_done, &answer);
	if (bench->disk != 0)
		rig_settle(&bench->rig);
	CHECK(answer.told == 1);
	return answer.result;
}

/* Compares the bytes of a value, inside or in V records, with those expected. */
static void
check_bytes(
	const struct wb_idb_tree *tree,
	const struct wb_idb_seen *seen,
	const struct wb_buffer *expected)
{
	struct wb_buffer bytes;

	if (seen->outside == 0) {
		CHECK(seen->payload.length == expected->length && memcmp(seen->payload.data, expected->data, expected->length) == 0);
		return;
	}
	wb_buffer_init(&bytes);
	CHECK(wb_idb_tree_value(tree, seen, &bytes) == WB_IDB_OK);
	CHECK(bytes.length == expected->length && memcmp(bytes.data, expected->data, expected->length) == 0);
	wb_buffer_release(&bytes);
}

/* The data tree holds exactly the records of the store, in the order of their keys. */
static void
check_data(
	struct bench *bench,
	const struct wb_idb_tree *tree,
	const struct model *model,
	int store)
{
	struct wb_idb_seen seen;
	struct wb_buffer value;
	struct test_key key;
	const struct record *record;
	uint64_t count;
	uint32_t at;
	int present;

	(void)bench;
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&value);
	present = 0;
	CHECK(wb_idb_tree_step(tree, NULL, 0, 0, 1, &seen, &present) == WB_IDB_OK);
	count = 0;
	for (at = 0; at < MODEL_KEYS; at++) {
		record = &model->store[store][at];
		if (record->present == 0)
			continue;
		count++;
		CHECK(present == 1);
		if (present == 0)
			break;
		primary_key(&key, at, record->minus_key);
		CHECK(seen.key.length == key.key.length && memcmp(seen.key.data, key.key.data, key.key.length) == 0);
		CHECK(seen.has_original == (key.original.length != 0));
		CHECK(seen.inject == (store == 1));
		make_value(record, store, &value);
		check_bytes(tree, &seen, &value);
		key_release(&key);
		CHECK(wb_idb_tree_step(tree, seen.key.data, seen.key.length, 0, 0, &seen, &present) == WB_IDB_OK);
	}
	CHECK(present == 0);
	CHECK(wb_idb_tree_count(tree) == count);
	wb_idb_seen_release(&seen);
	wb_buffer_release(&value);
}

/* The back tree names the index keys of every record that has some. */
static void
check_back(
	struct bench *bench,
	const struct wb_idb_tree *tree,
	const struct model *model,
	int store)
{
	struct wb_idb_key_writer writers[4];
	struct wb_idb_key_list list;
	struct test_key keys[4];
	struct test_key key;
	struct wb_idb_seen seen;
	struct wb_buffer back;
	const struct record *record;
	uint64_t count;
	uint32_t at;
	uint32_t index;
	size_t n;
	size_t i;
	int present;

	(void)bench;
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&back);
	count = 0;
	for (at = 0; at < MODEL_KEYS; at++) {
		record = &model->store[store][at];
		back.length = 0;
		for (index = 1; record->present != 0 && index <= INDEXES; index++) {
			if ((index == 4U) != (store == 1))
				continue;
			n = record_keys(record, at, index, keys);
			if (n == 0)
				continue;
			memset(writers, 0, sizeof(writers));
			for (i = 0; i < n; i++)
				writers[i].key = keys[i].key;
			list.items = writers;
			list.count = n;
			list.capacity = 4;
			CHECK(wb_idb_back_append(&back, index, &list) == 0);
			for (i = 0; i < n; i++)
				key_release(&keys[i]);
		}
		primary_key(&key, at, 0);
		present = 0;
		CHECK(wb_idb_tree_find(tree, key.key.data, key.key.length, &seen, &present) == WB_IDB_OK);
		key_release(&key);
		CHECK(present == (back.length != 0));
		if (present != 0 && back.length != 0) {
			count++;
			check_bytes(tree, &seen, &back);
		}
	}
	CHECK(wb_idb_tree_count(tree) == count);
	wb_idb_seen_release(&seen);
	wb_buffer_release(&back);
}

/* An index tree holds exactly the items its records give, in the order of the keys. */
static void
check_index(
	struct bench *bench,
	const struct wb_idb_tree *tree,
	const struct model *model,
	uint32_t index)
{
	static struct item items[ITEMS_MAX];
	struct test_key keys[4];
	struct test_key primary;
	struct wb_idb_seen seen;
	const struct record *record;
	const struct wb_buffer *part;
	size_t count;
	size_t n;
	size_t i;
	uint32_t at;
	int store;
	int present;

	(void)bench;
	store = index == 4U;
	count = 0;
	for (at = 0; at < MODEL_KEYS; at++) {
		record = &model->store[store][at];
		if (record->present == 0)
			continue;
		n = record_keys(record, at, index, keys);
		primary_key(&primary, at, record->minus_key);
		for (i = 0; i < n; i++) {
			wb_buffer_init(&items[count].joined.key);
			wb_buffer_init(&items[count].joined.original);
			CHECK(wb_buffer_append(&items[count].joined.key, keys[i].key.data, keys[i].key.length) == 0);
			CHECK(wb_buffer_append(&items[count].joined.key, primary.key.data, primary.key.length) == 0);
			if (keys[i].original.length != 0 || primary.original.length != 0) {
				part = keys[i].original.length != 0 ? &keys[i].original : &keys[i].key;
				CHECK(wb_buffer_append(&items[count].joined.original, part->data, part->length) == 0);
				part = primary.original.length != 0 ? &primary.original : &primary.key;
				CHECK(wb_buffer_append(&items[count].joined.original, part->data, part->length) == 0);
			}
			count++;
			key_release(&keys[i]);
		}
		key_release(&primary);
	}
	qsort(items, count, sizeof(items[0]), item_order);

	memset(&seen, 0, sizeof(seen));
	present = 0;
	CHECK(wb_idb_tree_step(tree, NULL, 0, 0, 1, &seen, &present) == WB_IDB_OK);
	for (i = 0; i < count; i++) {
		CHECK(present == 1);
		if (present == 0)
			break;
		CHECK(seen.key.length == items[i].joined.key.length && memcmp(seen.key.data, items[i].joined.key.data, seen.key.length) == 0);
		CHECK(seen.has_original == (items[i].joined.original.length != 0));
		if (seen.has_original != 0 && items[i].joined.original.length != 0)
			CHECK(seen.original.length == items[i].joined.original.length && memcmp(seen.original.data, items[i].joined.original.data, seen.original.length) == 0);
		CHECK(wb_idb_tree_step(tree, seen.key.data, seen.key.length, 0, 0, &seen, &present) == WB_IDB_OK);
	}
	CHECK(present == 0);
	CHECK(wb_idb_tree_count(tree) == count);
	for (i = 0; i < count; i++)
		key_release(&items[i].joined);
	wb_idb_seen_release(&seen);
}

/* Every tree of the database, as a transaction (or, with NULL, the database) sees it. */
static void
check_content(
	struct bench *bench,
	struct wb_idb_transaction *transaction,
	const struct model *model)
{
	struct wb_idb_tree tree;
	uint32_t store;
	uint32_t index;
	uint32_t kind;
	uint32_t id;

	for (store = 0; store < 2U; store++) {
		id = store + 1U;
		for (kind = WB_IDB_TREE_DATA; kind <= WB_IDB_TREE_BACK; kind++) {
			if (transaction != NULL)
				wb_idb_transaction_tree(transaction, id, kind, 0, &tree);
			else
				wb_idb_database_tree(bench->database, NULL, id, kind, 0, &tree);
			if (kind == WB_IDB_TREE_DATA)
				check_data(bench, &tree, model, (int)store);
			else
				check_back(bench, &tree, model, (int)store);
		}
		for (index = 1; index <= INDEXES; index++) {
			if ((index == 4U) != (store == 1U))
				continue;
			if (transaction != NULL)
				wb_idb_transaction_tree(transaction, id, WB_IDB_TREE_INDEX, index, &tree);
			else
				wb_idb_database_tree(bench->database, NULL, id, WB_IDB_TREE_INDEX, index, &tree);
			check_index(bench, &tree, model, index);
		}
	}
}

/* What a put of record at the key must answer. */
static enum wb_idb_result
expected_put(
	const struct model *model,
	int store,
	uint32_t at,
	const struct record *record,
	int add)
{
	uint32_t other;

	if (add != 0 && model->store[store][at].present != 0)
		return WB_IDB_EXISTS;

	/* The unique index "a": numbers compare by value, so -0 is 0. */
	if (store != 0 || record->a_kind != 1)
		return WB_IDB_OK;
	for (other = 0; other < MODEL_KEYS; other++) {
		if (other == at || model->store[0][other].present == 0 || model->store[0][other].a_kind != 1)
			continue;
		if (number_of(model->store[0][other].a) == number_of(record->a))
			return WB_IDB_EXISTS;
	}
	return WB_IDB_OK;
}

/* Puts one record and checks the answer. */
static void
do_put(
	struct wb_idb_transaction *transaction,
	struct model *model,
	int store,
	uint32_t at,
	const struct record *record,
	int add)
{
	struct wb_buffer value;
	struct wb_idb_put put;
	struct test_key key;
	enum wb_idb_result expected;
	enum wb_idb_result result;

	wb_buffer_init(&value);
	make_value(record, store, &value);
	primary_key(&key, at, record->minus_key);
	memset(&put, 0, sizeof(put));
	put.store = (uint32_t)store + 1U;
	put.key = key.key.data;
	put.key_length = key.key.length;
	if (key.original.length != 0) {
		put.original = key.original.data;
		put.original_length = key.original.length;
	}
	put.value = value.data;
	put.length = value.length;
	put.inject = store == 1;
	put.add = add;
	expected = expected_put(model, store, at, record, add);
	result = wb_idb_transaction_put(transaction, &put);
	CHECK(result == expected);
	if (result == WB_IDB_OK)
		model->store[store][at] = *record;
	key_release(&key);
	wb_buffer_release(&value);
}

/* Deletes a random range of a store. */
static void
do_delete(
	struct wb_idb_transaction *transaction,
	struct model *model,
	int store)
{
	struct wb_idb_range range;
	struct test_key lower;
	struct test_key upper;
	uint32_t from;
	uint32_t to;
	uint32_t at;
	int inside;

	memset(&range, 0, sizeof(range));
	from = pick(MODEL_KEYS);
	to = from + pick(8U);
	number_key(&lower, (double)from);
	number_key(&upper, (double)to);
	range.lower = lower.key.data;
	range.lower_length = lower.key.length;
	range.upper = upper.key.data;
	range.upper_length = upper.key.length;
	range.lower_including = (int)pick(2U);
	range.upper_including = (int)pick(2U);
	if (pick(50U) == 0)
		range.lower = NULL;
	else if (pick(50U) == 0)
		range.upper = NULL;
	CHECK(wb_idb_transaction_delete(transaction, (uint32_t)store + 1U, &range) == WB_IDB_OK);
	for (at = 0; at < MODEL_KEYS; at++) {
		inside = 1;
		if (range.lower != NULL && (at < from || (at == from && range.lower_including == 0)))
			inside = 0;
		if (range.upper != NULL && (at > to || (at == to && range.upper_including == 0)))
			inside = 0;
		if (inside != 0)
			model->store[store][at].present = 0;
	}
	key_release(&lower);
	key_release(&upper);
}

/* One random request. */
static void
one_operation(
	struct wb_idb_transaction *transaction,
	struct model *model)
{
	struct record record;
	uint32_t choice;
	uint32_t at;
	uint64_t next;
	int store;

	store = pick(4U) == 0;
	choice = pick(100U);
	if (choice < 70U) {
		at = pick(MODEL_KEYS);
		random_record(&record, store);
		if (at == 0)
			record.minus_key = (int)pick(2U);

		/* A generated key: the next number, which the put then moves past. */
		if (store == 1 && pick(2U) == 0) {
			next = wb_idb_transaction_next_key(transaction, 2);
			CHECK(next == model->next_key);
			if (next >= MODEL_KEYS)
				next = 1;
			at = (uint32_t)next;
			record.minus_key = 0;
			wb_idb_transaction_set_next_key(transaction, 2, next + 1U);
			model->next_key = next + 1U;
		}
		do_put(transaction, model, store, at, &record, pick(4U) == 0);
		return;
	}
	if (choice < 98U) {
		do_delete(transaction, model, store);
		return;
	}

	/* A clear, by itself or as a delete of no bounds. */
	if (pick(2U) == 0)
		CHECK(wb_idb_transaction_clear(transaction, (uint32_t)store + 1U) == WB_IDB_OK);
	else
		CHECK(wb_idb_transaction_delete(transaction, (uint32_t)store + 1U, NULL) == WB_IDB_OK);
	for (at = 0; at < MODEL_KEYS; at++)
		model->store[store][at].present = 0;
}

/*
 * Random requests; every hundred the transaction is committed, aborted or (on
 * a disk) committed and the database opened again, and the whole content is
 * compared.
 */
static void
test_random_operations(
	int disk,
	unsigned operations)
{
	static struct model committed;
	static struct model working;
	struct wb_idb_transaction *transaction;
	struct bench bench;
	unsigned i;
	unsigned failed;
	uint32_t what;

	bench_start(&bench, disk);
	memset(&committed, 0, sizeof(committed));
	committed.next_key = 1;
	working = committed;
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	failed = test_failures;
	for (i = 0; i < operations; i++) {
		one_operation(transaction, &working);
		if (i % 29U == 28U)
			check_content(&bench, transaction, &working);
		if (i % 100U != 99U) {
			if (test_failures != failed)
				break;
			continue;
		}
		what = pick(disk != 0 ? 3U : 2U);
		if (what == 0) {
			wb_idb_transaction_abort(transaction);
			working = committed;
		} else {
			CHECK(commit_wait(&bench, transaction) == WB_IDB_OK);
			committed = working;
			if (what == 2U)
				bench_reopen(&bench);
		}
		check_content(&bench, NULL, &committed);
		if (test_failures != failed)
			break;
		CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	}
	if (test_failures != failed)
		printf("random operations (disk=%d) failed at operation %u\n", disk, i);
	wb_idb_transaction_abort(transaction);
	bench_stop(&bench);
}

/* A put past 256 MiB of changes is refused and changes nothing. */
static void
test_full(void)
{
	static struct model model;
	struct wb_idb_transaction *transaction;
	struct record record;
	struct bench bench;
	struct wb_buffer value;
	struct wb_idb_put put;
	struct test_key key;
	uint32_t at;

	bench_start(&bench, 0);
	memset(&model, 0, sizeof(model));
	model.next_key = 1;
	wb_buffer_init(&value);
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);

	/* Two values of about 100 MiB fit, the third passes 256 MiB. */
	for (at = 1; at <= 3U; at++) {
		memset(&record, 0, sizeof(record));
		record.present = 1;
		record.a_kind = 1;
		record.a = (int)at;
		record.pad = 100U * 1024U * 1024U;
		make_value(&record, 0, &value);
		primary_key(&key, at, 0);
		memset(&put, 0, sizeof(put));
		put.store = 1;
		put.key = key.key.data;
		put.key_length = key.key.length;
		put.value = value.data;
		put.length = value.length;
		CHECK(wb_idb_transaction_put(transaction, &put) == (at < 3U ? WB_IDB_OK : WB_IDB_FULL));
		if (at < 3U)
			model.store[0][at] = record;
		key_release(&key);
	}
	wb_buffer_release(&value);
	check_content(&bench, transaction, &model);
	CHECK(commit_wait(&bench, transaction) == WB_IDB_OK);
	check_content(&bench, NULL, &model);
	bench_stop(&bench);
}

/* The serialized object { m: [0, 1, ..., count - 1] }. */
static void
make_keys_value(
	uint32_t count,
	struct wb_buffer *out)
{
	struct wb_idb_value_writer writer;
	uint32_t i;

	out->length = 0;
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	put_ascii(out, "o");
	put_number(out, 1.0);
	put_ascii(out, "m");
	put_ascii(out, "a");
	put_number(out, (double)count);
	for (i = 0; i < count; i++) {
		put_ascii(out, "d");
		put_number(out, (double)i);
	}
}

/*
 * A record whose index keys take over 1 MiB: its back item goes to V records,
 * and after a reopen deleting it takes every index item with it.
 */
static void
test_long_index_keys(void)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_range range;
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct wb_idb_put put;
	struct wb_buffer value;
	struct test_key key;
	struct bench bench;
	uint32_t count;
	int present;

	count = 120000U;
	bench_start(&bench, 1);
	wb_buffer_init(&value);
	make_keys_value(count, &value);
	primary_key(&key, 1, 0);
	memset(&put, 0, sizeof(put));
	put.store = 1;
	put.key = key.key.data;
	put.key_length = key.key.length;
	put.value = value.data;
	put.length = value.length;
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	CHECK(wb_idb_transaction_put(transaction, &put) == WB_IDB_OK);
	CHECK(commit_wait(&bench, transaction) == WB_IDB_OK);
	bench_reopen(&bench);

	/* The back item lies in V records and is over 1 MiB; the index holds every key. */
	wb_idb_database_tree(bench.database, NULL, 1, WB_IDB_TREE_BACK, 0, &tree);
	memset(&seen, 0, sizeof(seen));
	present = 0;
	CHECK(wb_idb_tree_find(&tree, key.key.data, key.key.length, &seen, &present) == WB_IDB_OK);
	CHECK(present == 1 && seen.outside == 1 && seen.value_length > 1024U * 1024U);
	wb_idb_database_tree(bench.database, NULL, 1, WB_IDB_TREE_INDEX, 2, &tree);
	CHECK(wb_idb_tree_count(&tree) == count);

	/* Deleting the record takes all of it away, also after another reopen. */
	memset(&range, 0, sizeof(range));
	range.lower = key.key.data;
	range.lower_length = key.key.length;
	range.lower_including = 1;
	range.upper = key.key.data;
	range.upper_length = key.key.length;
	range.upper_including = 1;
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	CHECK(wb_idb_transaction_delete(transaction, 1, &range) == WB_IDB_OK);
	CHECK(commit_wait(&bench, transaction) == WB_IDB_OK);
	bench_reopen(&bench);
	for (present = 0; present <= 2; present++) {
		wb_idb_database_tree(bench.database, NULL, 1, present, present == 2 ? 2U : 0U, &tree);
		CHECK(wb_idb_tree_count(&tree) == 0);
	}
	wb_idb_seen_release(&seen);
	key_release(&key);
	wb_buffer_release(&value);
	bench_stop(&bench);
}

#ifdef INDEXED_TEST_ALLOC_HOOK
/*
 * One request after a committed start, with its N-th allocation failing: the
 * content is what it was before the request, the transaction goes on to
 * commit, and nothing is left behind.
 */
static void
test_alloc_failures(
	int disk)
{
	static struct model before;
	struct wb_idb_transaction *transaction;
	struct bench bench;
	struct record record;
	struct record other;
	struct wb_buffer value;
	struct wb_idb_range range;
	struct wb_idb_put put;
	struct test_key key;
	struct test_key bound;
	enum wb_idb_result result;
	size_t fail_at;
	size_t live;
	size_t calls;
	unsigned kind;
	uint32_t at;

	for (kind = 0; kind < 2U; kind++) {
		for (fail_at = 1; ; fail_at++) {
			live = alloc_live_now();
			bench_start(&bench, disk);
			memset(&before, 0, sizeof(before));
			before.next_key = 1;
			CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
			for (at = 1; at <= 6U; at++) {
				memset(&record, 0, sizeof(record));
				record.present = 1;
				record.a_kind = 1;
				record.a = (int)at;
				record.m_kind = M_ARRAY;
				record.m_count = 3;
				record.m[0] = (int)at;
				record.m[1] = 2;
				record.m[2] = 7;
				record.s1 = 'x';
				record.has_s2 = 1;
				record.s2 = -1;
				record.pad = at == 2U ? 40000U : 10U;
				do_put(transaction, &before, 0, at, &record, 1);
			}
			CHECK(commit_wait(&bench, transaction) == WB_IDB_OK);
			CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);

			/* The request: replace record 2 with other index keys, or delete records 2 to 4. */
			memset(&other, 0, sizeof(other));
			other.present = 1;
			other.a_kind = 1;
			other.a = 20;
			other.m_kind = M_ONE;
			other.m_count = 1;
			other.m[0] = 9;
			other.pad = 50000U;
			wb_buffer_init(&value);
			make_value(&other, 0, &value);
			primary_key(&key, 2, 0);
			primary_key(&bound, 4, 0);
			memset(&put, 0, sizeof(put));
			put.store = 1;
			put.key = key.key.data;
			put.key_length = key.key.length;
			put.value = value.data;
			put.length = value.length;
			memset(&range, 0, sizeof(range));
			range.lower = key.key.data;
			range.lower_length = key.key.length;
			range.lower_including = 1;
			range.upper = bound.key.data;
			range.upper_length = bound.key.length;
			range.upper_including = 1;
			alloc_arm(fail_at);
			if (kind == 0)
				result = wb_idb_transaction_put(transaction, &put);
			else
				result = wb_idb_transaction_delete(transaction, 1, &range);
			calls = alloc_disarm();
			key_release(&key);
			key_release(&bound);
			wb_buffer_release(&value);

			/*
			 * Either the request happened (the failure never came, or
			 * what failed is tried again) or nothing changed.
			 */
			if (result != WB_IDB_OK) {
				CHECK(calls >= fail_at);
				CHECK(result == WB_IDB_NO_MEMORY || result == WB_IDB_FAILED);
				check_content(&bench, transaction, &before);
			} else {
				if (kind == 0) {
					before.store[0][2] = other;
				} else {
					for (at = 2; at <= 4U; at++)
						before.store[0][at].present = 0;
				}
				check_content(&bench, transaction, &before);
			}
			CHECK(commit_wait(&bench, transaction) == WB_IDB_OK);
			check_content(&bench, NULL, &before);
			bench_stop(&bench);
			CHECK(alloc_live_now() == live);
			if (calls < fail_at || test_failures != 0)
				break;
		}
		printf("request %u (disk=%d): %zu allocation points\n", kind, disk, fail_at - 1U);
		if (test_failures != 0)
			break;
	}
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
