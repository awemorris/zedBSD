/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/indexed-database: the changes of a database and its
 * opening, over M, L, D and V records made by hand and put into the crash
 * store behind the real queue (tests/browser-indexed-rig.h).  What an open
 * writes and removes is read from the store's log and compared name by name.
 *
 * Built twice by tests/browser-indexed-database-host-test.sh: with ASan and
 * UBSan, and with INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (no
 * allocation in a merge, and every N-th allocation of the engine's thread
 * failing).
 *
 * The expected answers are written out here by hand from the changes each
 * record holds, not taken from the code under test.
 */

#define _GNU_SOURCE

#include "tests/browser-indexed-rig.h"
#include "tests/browser-storage-crash.h"

#include "base/base.h"
#include "storage/indexed-database.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-io.h"
#include "storage/indexed-key.h"
#include "storage/indexed-log.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-name.h"
#include "storage/indexed-tree.h"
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

/* The first log number of the manifest and the value before the first record. */
#define LOG_START	3U
#define LOG_BEFORE	UINT64_C(0x1234)

/* The most removals a test collects. */
#define NAMES_MAX	64U

#ifdef INDEXED_TEST_ALLOC_HOOK
extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void __real_free(void *ptr);

/* The most allocations alive at once. */
#define ALLOC_LIVE_MAX	65536U

/*
 * The wrapped allocator: the live pointers (to count leaks), the number of
 * allocations of the engine's thread since it was armed, and which one of
 * them fails.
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
#endif

/* The bench of one test: the rig, the cache and the open database. */
struct bench {
	struct rig rig;
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_database *database;
	int present;
	size_t log_mark;
};

/* The names a test saw removed or written. */
struct names {
	char list[NAMES_MAX][WB_IDB_NAME_MAX];
	size_t count;
};

/* One put of a data tree a log record makes; value_number not 0 puts the value outside. */
struct put {
	uint32_t key;
	const char *value;
	int existed;
	uint64_t value_number;
};

static unsigned test_checks;
static unsigned test_failures;
static struct wb_buffer test_keys[64];
static struct wb_buffer test_site;
static struct wb_units test_title;

#define CHECK(condition) test_check((condition), #condition, __LINE__)

static void test_check(int ok, const char *what, unsigned line);
static void make_key(struct wb_buffer *out, double number);
static uint64_t test_fnv(const unsigned char *bytes, size_t length);
static void make_name(char *out, char kind, uint64_t number, uint64_t part);
static void store_record(struct rig *rig, const char *name, const struct wb_buffer *record);
static void leaf_item(struct wb_idb_leaf_item *item, uint32_t key, const char *value, uint64_t value_number);
static void make_leaf(struct rig *rig, uint64_t number, uint32_t tree, uint32_t index, const uint32_t *keys, const char *const *values, const uint64_t *outside, size_t count, struct wb_idb_manifest_leaf *listed);
static void make_value(struct rig *rig, uint64_t number, const char *value);
static uint64_t make_manifest(struct rig *rig, uint64_t next_leaf, uint64_t next_value);
static uint64_t make_log(struct rig *rig, uint64_t number, uint64_t before, uint64_t own, int last, const struct wb_idb_log_change *changes, size_t count);
static void write_other_log(struct rig *rig, const char *name, uint64_t k, uint64_t database, uint64_t number, uint64_t before);
static void write_unknown_log(struct rig *rig, uint32_t store, uint32_t index, uint64_t before);
static uint64_t make_put_log(struct rig *rig, uint64_t number, uint64_t before, uint64_t own, int last, const struct put *puts, size_t count);
static void make_chain(struct rig *rig, uint64_t *sums);
static void bench_start(struct bench *bench);
static void bench_stop(struct bench *bench);
static enum wb_idb_result bench_open_database(struct bench *bench);
static void bench_close_database(struct bench *bench);
static void bench_reopen(struct bench *bench);
static void bench_flush(struct bench *bench);
static void seen_names(struct bench *bench, char kind, struct names *names);
static void expect_names(const struct names *names, const char *const *expected, size_t count, unsigned line);
static int data_count(struct bench *bench);
static void check_data(struct bench *bench, const char *const *values, size_t values_count);
static void flip_record(struct rig *rig, const char *name);
static void make_newer(struct rig *rig, const char *name, uint32_t kind);
static void add_value_mark(struct wb_idb_values *values, uint64_t number, uint64_t length);
static struct wb_idb_value_mark *first_value_mark(struct wb_idb_values *values);
static void take_record(struct rig *rig, const char *name);
static void test_open_table(void);
static void test_log_table(void);
static void test_commit_split(void);
static void test_overwritten_log(void);
static void test_orphans(void);
static void test_missing_value(void);
static void test_counts(void);
static void test_tree_layers(void);
#ifdef INDEXED_TEST_ALLOC_HOOK
static int alloc_take(void);
static void alloc_note(void *ptr);
static void alloc_forget(void *ptr);
static size_t alloc_live_now(void);
static void alloc_arm(size_t fail_at);
static size_t alloc_disarm(void);
static void test_merge_allocations(void);
static void alloc_scenario(size_t fail_at, int *fired);
static void test_alloc_failures(void);
#endif

/*
 * Runs the tests of the build.
 */
int
main(void)
{
	static const uint16_t title[] = { 'd', 'b' };
	double number;
	uint32_t i;
	int error;

	/* The queue's thread is made through the POSIX table. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}

	/* The keys 0, 1, 2 ... and the storage key and name of the database. */
	for (i = 0; i < 64U; i++) {
		number = (double)i;
		make_key(&test_keys[i], number);
	}
	wb_buffer_init(&test_site);
	CHECK(wb_buffer_append(&test_site, TEST_SITE, strlen(TEST_SITE)) == 0);
	wb_units_init(&test_title);
	CHECK(wb_units_append(&test_title, title, 2) == 0);

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_merge_allocations();
	test_alloc_failures();
#else
	test_open_table();
	test_log_table();
	test_commit_split();
	test_overwritten_log();
	test_orphans();
	test_missing_value();
	test_counts();
	test_tree_layers();
#endif

	/* Frees what the tests share. */
	for (i = 0; i < 64U; i++)
		wb_buffer_release(&test_keys[i]);
	wb_buffer_release(&test_site);
	wb_units_release(&test_title);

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

/* Counts a check and reports the first failures. */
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
make_key(
	struct wb_buffer *out,
	double number)
{
	struct wb_idb_key_writer writer;

	/* One number key. */
	wb_buffer_init(out);
	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_number(&writer, number) == 0);
	CHECK(wb_idb_key_writer_end(&writer) == 0);
	CHECK(wb_buffer_append(out, writer.key.data, writer.key.length) == 0);
	wb_idb_key_writer_release(&writer);
}

/* The 64-bit FNV-1a, written here as the format says it. */
static uint64_t
test_fnv(
	const unsigned char *bytes,
	size_t length)
{
	uint64_t hash;
	size_t i;

	hash = UINT64_C(14695981039346656037);
	for (i = 0; i < length; i++) {
		hash ^= bytes[i];
		hash *= UINT64_C(1099511628211);
	}

	/* The hash of all of them. */
	return hash;
}

/* The name of a record of the test database. */
static void
make_name(
	char *out,
	char kind,
	uint64_t number,
	uint64_t part)
{
	struct wb_idb_name name;

	/* The fields the kind does not use are not written. */
	memset(&name, 0, sizeof(name));
	name.kind = kind;
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = TEST_DB;
	name.number = number;
	name.part = part;
	wb_idb_name_write(&name, out);
}

/* Puts a record on the disk, flushed. */
static void
store_record(
	struct rig *rig,
	const char *name,
	const struct wb_buffer *record)
{
	CHECK(wb_crash_store_put(rig->store, BROWSER_STORAGE_INDEXED, name, record->data, record->length) == 0);
}

/* The item of one key of a data tree: a value inside, or outside in V. */
static void
leaf_item(
	struct wb_idb_leaf_item *item,
	uint32_t key,
	const char *value,
	uint64_t value_number)
{
	memset(item, 0, sizeof(*item));
	item->key = test_keys[key].data;
	item->key_length = test_keys[key].length;
	if (value_number != 0) {
		item->outside = 1;
		item->value_number = value_number;
		item->value_length = strlen(value);
		item->value_hash = test_fnv((const unsigned char *)value, strlen(value));
		return;
	}
	item->payload = (const unsigned char *)value;
	item->payload_length = strlen(value);
}

/* Writes one leaf of the keys and values and fills what the manifest says of it. */
static void
make_leaf(
	struct rig *rig,
	uint64_t number,
	uint32_t tree,
	uint32_t index,
	const uint32_t *keys,
	const char *const *values,
	const uint64_t *outside,
	size_t count,
	struct wb_idb_manifest_leaf *listed)
{
	struct wb_idb_leaf_writer writer;
	struct wb_idb_leaf_item item;
	struct wb_idb_leaf_id id;
	struct wb_buffer record;
	struct wb_buffer whole;
	char name[WB_IDB_NAME_MAX];
	size_t i;

	wb_buffer_init(&record);
	wb_buffer_init(&whole);
	id.store = 1;
	id.tree = tree;
	id.index = index;
	id.number = number;
	CHECK(wb_idb_leaf_begin(&writer, &record, &id) == 0);
	for (i = 0; i < count; i++) {
		if (tree == WB_IDB_TREE_INDEX) {
			/* The key of an index is the value key, then the primary key. */
			whole.length = 0;
			CHECK(wb_buffer_append(&whole, test_keys[40U + keys[i]].data, test_keys[40U + keys[i]].length) == 0);
			CHECK(wb_buffer_append(&whole, test_keys[keys[i]].data, test_keys[keys[i]].length) == 0);
			memset(&item, 0, sizeof(item));
			item.key = whole.data;
			item.key_length = whole.length;
		} else {
			leaf_item(&item, keys[i], values[i], outside != NULL ? outside[i] : 0);
		}
		CHECK(wb_idb_leaf_put(&writer, &item) == 0);
	}
	CHECK(wb_idb_leaf_end(&writer) == 0);
	wb_idb_leaf_writer_release(&writer);

	memset(listed, 0, sizeof(*listed));
	listed->number = number;
	listed->length = record.length;
	listed->items = count;
	wb_buffer_init(&listed->from);
	CHECK(wb_idb_record_checksum(record.data, record.length, &listed->checksum) == 0);
	make_name(name, 'd', number, 0);
	store_record(rig, name, &record);
	wb_buffer_release(&record);
	wb_buffer_release(&whole);
}

/* Writes the V records of a value of one part. */
static void
make_value(
	struct rig *rig,
	uint64_t number,
	const char *value)
{
	struct wb_buffer record;
	char name[WB_IDB_NAME_MAX];

	wb_buffer_init(&record);
	CHECK(wb_idb_value_part_write(&record, number, 0, (const unsigned char *)value, strlen(value)) == 0);
	make_name(name, 'e', number, 0);
	store_record(rig, name, &record);
	wb_buffer_release(&record);
}

/*
 * Writes the manifest of the test database, its leaves and its value: store 1
 * holds keys 1, 2 and 3 (3 outside in value 1) and index 1 holds keys 1 and
 * 2.  A catalogue of the site lies next to it, so that a read given up has
 * another record to tell it by.  Gives the checksum of M.
 */
static uint64_t
make_manifest(
	struct rig *rig,
	uint64_t next_leaf,
	uint64_t next_value)
{
	static const uint32_t data_keys[] = { 1, 2, 3 };
	static const uint32_t index_keys[] = { 1, 2 };
	static const char *const data_values[] = { "a", "b", "c-value" };
	static const uint64_t data_outside[] = { 0, 0, 1 };
	static const uint16_t store_name[] = { 's' };
	static const uint16_t index_name[] = { 'i' };
	struct wb_idb_manifest manifest;
	struct wb_idb_manifest_store store;
	struct wb_idb_manifest_index index;
	struct wb_idb_manifest_leaf leaf;
	struct wb_idb_manifest_value value;
	struct wb_buffer record;
	struct wb_buffer catalogue;
	struct wb_units path;
	char name[WB_IDB_NAME_MAX];
	uint64_t checksum;
	size_t start;

	wb_idb_manifest_init(&manifest);
	CHECK(wb_buffer_append(&manifest.site, TEST_SITE, strlen(TEST_SITE)) == 0);
	CHECK(wb_units_append(&manifest.name, test_title.data, test_title.length) == 0);
	manifest.k = TEST_K;
	manifest.made = 5;
	manifest.number = TEST_DB;
	manifest.generation = 2;
	manifest.version = 1;
	manifest.log_start = LOG_START;
	manifest.log_before = LOG_BEFORE;
	manifest.next_leaf = next_leaf;
	manifest.next_value = next_value;
	manifest.next_store = 2;
	manifest.next_index = 2;

	/* The store, its index, its two leaves and its value. */
	memset(&store, 0, sizeof(store));
	store.id = 1;
	store.auto_increment = 1;
	store.next_key = 4;
	wb_units_init(&store.name);
	CHECK(wb_units_append(&store.name, store_name, 1) == 0);
	wb_vector_init(&store.path.strings, sizeof(struct wb_units));
	wb_vector_init(&store.values, sizeof(struct wb_idb_manifest_value));
	wb_vector_init(&store.indexes, sizeof(struct wb_idb_manifest_index));
	wb_vector_init(&store.data.leaves, sizeof(struct wb_idb_manifest_leaf));
	wb_vector_init(&store.back.leaves, sizeof(struct wb_idb_manifest_leaf));
	value.number = 1;
	value.length = strlen("c-value");
	CHECK(wb_vector_push(&store.values, &value) == 0);
	make_value(rig, 1, "c-value");
	make_leaf(rig, 1, WB_IDB_TREE_DATA, 0, data_keys, data_values, data_outside, 3, &leaf);
	CHECK(wb_vector_push(&store.data.leaves, &leaf) == 0);

	memset(&index, 0, sizeof(index));
	index.id = 1;
	wb_units_init(&index.name);
	CHECK(wb_units_append(&index.name, index_name, 1) == 0);
	index.path.kind = WB_IDB_PATH_ONE;
	wb_vector_init(&index.path.strings, sizeof(struct wb_units));
	wb_units_init(&path);
	CHECK(wb_units_append(&path, index_name, 1) == 0);
	CHECK(wb_vector_push(&index.path.strings, &path) == 0);
	wb_vector_init(&index.tree.leaves, sizeof(struct wb_idb_manifest_leaf));
	make_leaf(rig, 2, WB_IDB_TREE_INDEX, 1, index_keys, NULL, NULL, 2, &leaf);
	CHECK(wb_vector_push(&index.tree.leaves, &leaf) == 0);
	CHECK(wb_vector_push(&store.indexes, &index) == 0);
	CHECK(wb_vector_push(&manifest.stores, &store) == 0);

	wb_buffer_init(&record);
	CHECK(wb_idb_manifest_write(&manifest, &record) == 0);
	CHECK(wb_idb_record_checksum(record.data, record.length, &checksum) == 0);
	make_name(name, 'b', 0, 0);
	store_record(rig, name, &record);
	wb_buffer_release(&record);
	wb_idb_manifest_release(&manifest);

	/* A catalogue record is another good record under the same H. */
	wb_buffer_init(&catalogue);
	CHECK(wb_idb_record_begin(&catalogue, WB_IDB_RECORD_CATALOGUE, &start) == 0);
	CHECK(wb_buffer_append(&catalogue, "x", 1) == 0);
	CHECK(wb_idb_record_end(&catalogue, start) == 0);
	CHECK(wb_crash_store_put(rig->store, BROWSER_STORAGE_INDEXED, "c-00000000000000aa-0", catalogue.data, catalogue.length) == 0);
	wb_buffer_release(&catalogue);
	return checksum;
}

/* Writes one log record of the changes and gives its checksum. */
static uint64_t
make_log(
	struct rig *rig,
	uint64_t number,
	uint64_t before,
	uint64_t own,
	int last,
	const struct wb_idb_log_change *changes,
	size_t count)
{
	struct wb_idb_log_writer writer;
	struct wb_idb_log_id id;
	struct wb_buffer record;
	char name[WB_IDB_NAME_MAX];
	uint64_t checksum;
	size_t i;

	wb_buffer_init(&record);
	memset(&id, 0, sizeof(id));
	id.k = TEST_K;
	id.database = TEST_DB;
	id.number = number;
	id.before = before;
	id.own = own;
	CHECK(wb_idb_log_begin(&writer, &record, &id) == 0);
	for (i = 0; i < count; i++)
		CHECK(wb_idb_log_put(&writer, &changes[i]) == 0);
	CHECK(wb_idb_log_end(&writer, last, &checksum) == 0);
	make_name(name, 'a', number, 0);
	store_record(rig, name, &record);
	wb_buffer_release(&record);
	return checksum;
}

/* Puts under name a whole log record whose head says another K, database or number. */
static void
write_other_log(
	struct rig *rig,
	const char *name,
	uint64_t k,
	uint64_t database,
	uint64_t number,
	uint64_t before)
{
	struct wb_idb_log_writer writer;
	struct wb_idb_log_change change;
	struct wb_idb_log_id id;
	struct wb_buffer record;
	uint64_t checksum;

	memset(&change, 0, sizeof(change));
	change.kind = WB_IDB_CHANGE_GENERATOR;
	change.store = 1;
	change.number = 9;
	memset(&id, 0, sizeof(id));
	id.k = k;
	id.database = database;
	id.number = number;
	id.before = before;
	id.own = 3;
	wb_buffer_init(&record);
	CHECK(wb_idb_log_begin(&writer, &record, &id) == 0);
	CHECK(wb_idb_log_put(&writer, &change) == 0);
	CHECK(wb_idb_log_end(&writer, 1, &checksum) == 0);
	store_record(rig, name, &record);
	wb_buffer_release(&record);
}

/* Writes log record 5 with a put into a store or an index the manifest does not have. */
static void
write_unknown_log(
	struct rig *rig,
	uint32_t store,
	uint32_t index,
	uint64_t before)
{
	struct wb_idb_log_change change;
	struct wb_buffer whole;

	memset(&change, 0, sizeof(change));
	change.kind = WB_IDB_CHANGE_PUT;
	change.store = store;
	change.tree = WB_IDB_TREE_DATA;
	change.index = index;
	wb_buffer_init(&whole);
	if (index == 0) {
		leaf_item(&change.item, 5, "x", 0);
	} else {
		change.tree = WB_IDB_TREE_INDEX;
		CHECK(wb_buffer_append(&whole, test_keys[45].data, test_keys[45].length) == 0);
		CHECK(wb_buffer_append(&whole, test_keys[5].data, test_keys[5].length) == 0);
		change.item.key = whole.data;
		change.item.key_length = whole.length;
	}
	make_log(rig, 5, before, 3, 1, &change, 1);
	wb_buffer_release(&whole);
}

/* Writes a log record of puts into the data tree of store 1. */
static uint64_t
make_put_log(
	struct rig *rig,
	uint64_t number,
	uint64_t before,
	uint64_t own,
	int last,
	const struct put *puts,
	size_t count)
{
	struct wb_idb_log_change changes[8];
	size_t i;

	for (i = 0; i < count; i++) {
		memset(&changes[i], 0, sizeof(changes[i]));
		changes[i].kind = WB_IDB_CHANGE_PUT;
		changes[i].store = 1;
		changes[i].tree = WB_IDB_TREE_DATA;
		changes[i].existed = puts[i].existed;
		leaf_item(&changes[i].item, puts[i].key, puts[i].value, puts[i].value_number);
	}
	return make_log(rig, number, before, own, last, changes, count);
}

/*
 * Writes five commits, log records 3 to 7:
 *	3: put 4 "d"
 *	4: delete 2
 *	5: put 5 (value 10, outside) and generator 6
 *	6: drop value 1, put 3 "c2"
 *	7: put 6 "f"
 * sums[n] gets the checksum of record n.
 */
static void
make_chain(
	struct rig *rig,
	uint64_t *sums)
{
	static const struct put fourth[] = { { 4, "d", 0, 0 } };
	static const struct put seventh[] = { { 6, "f", 0, 0 } };
	struct wb_idb_log_change changes[2];

	sums[3] = make_put_log(rig, 3, LOG_BEFORE, 1, 1, fourth, 1);

	memset(changes, 0, sizeof(changes));
	changes[0].kind = WB_IDB_CHANGE_DELETE;
	changes[0].store = 1;
	changes[0].tree = WB_IDB_TREE_DATA;
	changes[0].item.key = test_keys[2].data;
	changes[0].item.key_length = test_keys[2].length;
	sums[4] = make_log(rig, 4, sums[3], 2, 1, changes, 1);

	memset(changes, 0, sizeof(changes));
	changes[0].kind = WB_IDB_CHANGE_PUT;
	changes[0].store = 1;
	changes[0].tree = WB_IDB_TREE_DATA;
	leaf_item(&changes[0].item, 5, "eleven-value", 10);
	changes[1].kind = WB_IDB_CHANGE_GENERATOR;
	changes[1].store = 1;
	changes[1].number = 6;
	make_value(rig, 10, "eleven-value");
	sums[5] = make_log(rig, 5, sums[4], 3, 1, changes, 2);

	memset(changes, 0, sizeof(changes));
	changes[0].kind = WB_IDB_CHANGE_DROP;
	changes[0].store = 1;
	changes[0].number = 1;
	changes[1].kind = WB_IDB_CHANGE_PUT;
	changes[1].store = 1;
	changes[1].tree = WB_IDB_TREE_DATA;
	changes[1].existed = 1;
	leaf_item(&changes[1].item, 3, "c2", 0);
	sums[6] = make_log(rig, 6, sums[5], 4, 1, changes, 2);

	sums[7] = make_put_log(rig, 7, sums[6], 5, 1, seventh, 1);
}

/* Opens a rig and a cache. */
static void
bench_start(
	struct bench *bench)
{
	memset(bench, 0, sizeof(*bench));
	CHECK(rig_open(&bench->rig) == 0);
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench->cache) == WB_IDB_OK);
}

/* Frees the database, the cache and the rig. */
static void
bench_stop(
	struct bench *bench)
{
	bench_close_database(bench);
	wb_idb_leaf_cache_close(bench->cache);
	rig_close(&bench->rig);
}

/* Opens the test database; marks the store's log first. */
static enum wb_idb_result
bench_open_database(
	struct bench *bench)
{
	struct wb_idb_name name;
	enum wb_idb_result result;

	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = TEST_DB;
	wb_crash_store_enable_log(bench->rig.store, 1);
	bench->log_mark = wb_crash_store_log_count(bench->rig.store);
	result = wb_idb_database_open(bench->rig.io, bench->cache, &name, &test_site, &test_title, &bench->database, &bench->present);
	bench_flush(bench);
	return result;
}

/* Frees the open database. */
static void
bench_close_database(
	struct bench *bench)
{
	wb_idb_database_free(bench->database);
	bench->database = NULL;
	bench->present = 0;
}

/* Starts the engine again over the same records, with a new cache. */
static void
bench_reopen(
	struct bench *bench)
{
	bench_close_database(bench);
	wb_idb_leaf_cache_close(bench->cache);
	bench->cache = NULL;
	CHECK(rig_restart(&bench->rig, 0) == 0);
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench->cache) == WB_IDB_OK);
}

/* Lets everything that was asked for reach the disk. */
static void
bench_flush(
	struct bench *bench)
{
	rig_settle(&bench->rig);
}

/* Collects the names of the store's log entries of kind since the open, sorted. */
static void
seen_names(
	struct bench *bench,
	char kind,
	struct names *names)
{
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	char found;
	size_t total;
	size_t i;
	size_t j;

	names->count = 0;
	total = wb_crash_store_log_count(bench->rig.store);
	for (i = bench->log_mark; i < total; i++) {
		if (wb_crash_store_log_entry(bench->rig.store, i, &found, NULL, key, sizeof(key)) == 0)
			continue;
		if (found != kind)
			continue;
		CHECK(names->count < NAMES_MAX);
		for (j = names->count; j > 0 && strcmp(names->list[j - 1U], key) > 0; j--)
			memcpy(names->list[j], names->list[j - 1U], WB_IDB_NAME_MAX);
		CHECK(strlen(key) < WB_IDB_NAME_MAX);
		snprintf(names->list[j], WB_IDB_NAME_MAX, "%.*s", (int)WB_IDB_NAME_MAX - 1, key);
		names->count++;
	}
}

/* Compares the sorted names seen with the expected ones, given in any order. */
static void
expect_names(
	const struct names *names,
	const char *const *expected,
	size_t count,
	unsigned line)
{
	size_t i;
	size_t j;
	int found;

	test_check(names->count == count, "the number of names", line);
	for (i = 0; i < count; i++) {
		found = 0;
		for (j = 0; j < names->count; j++) {
			if (strcmp(names->list[j], expected[i]) == 0)
				found = 1;
		}
		test_check(found, expected[i], line);
	}
}

/* The number of items of the data tree of the open database. */
static int
data_count(
	struct bench *bench)
{
	struct wb_idb_tree tree;

	wb_idb_database_tree(bench->database, NULL, 1, WB_IDB_TREE_DATA, 0, &tree);
	return (int)wb_idb_tree_count(&tree);
}

/* Compares the data tree with values[k] for key k (NULL: the key is not there). */
static void
check_data(
	struct bench *bench,
	const char *const *values,
	size_t values_count)
{
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct wb_buffer out;
	enum wb_idb_result result;
	size_t i;
	int present;
	int expected_count;

	CHECK(bench->database != NULL);
	if (bench->database == NULL)
		return;
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&out);
	wb_idb_database_tree(bench->database, NULL, 1, WB_IDB_TREE_DATA, 0, &tree);
	expected_count = 0;
	for (i = 1; i < values_count; i++) {
		result = wb_idb_tree_find(&tree, test_keys[i].data, test_keys[i].length, &seen, &present);
		CHECK(result == WB_IDB_OK);
		CHECK(present == (values[i] != NULL));
		if (values[i] == NULL || present == 0)
			continue;
		expected_count++;
		if (seen.outside != 0) {
			out.length = 0;
			CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_OK);
			CHECK(out.length == strlen(values[i]) && memcmp(out.data, values[i], out.length) == 0);
		} else {
			CHECK(seen.payload.length == strlen(values[i]) && memcmp(seen.payload.data, values[i], seen.payload.length) == 0);
		}
	}
	CHECK(data_count(bench) == expected_count);
	wb_idb_seen_release(&seen);
	wb_buffer_release(&out);
}

/* Changes one bit of a record on the disk. */
static void
flip_record(
	struct rig *rig,
	const char *name)
{
	unsigned char *bytes;
	size_t length;
	int found;

	CHECK(wb_crash_store_get(rig->store, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
	CHECK(found != 0);
	if (found == 0)
		return;
	bytes[length - 1U] ^= 1U;
	CHECK(wb_crash_store_put(rig->store, BROWSER_STORAGE_INDEXED, name, bytes, length) == 0);
	free(bytes);
}

/* Writes a record again as one of version 2, with its checksum right. */
static void
make_newer(
	struct rig *rig,
	const char *name,
	uint32_t kind)
{
	struct wb_buffer record;
	unsigned char *bytes;
	size_t length;
	size_t start;
	int found;

	wb_buffer_init(&record);
	CHECK(wb_crash_store_get(rig->store, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
	CHECK(wb_idb_record_begin(&record, kind, &start) == 0);
	CHECK(wb_buffer_append(&record, bytes + WB_IDB_RECORD_HEADER, length - WB_IDB_RECORD_HEADER) == 0);
	record.data[start + 12] = 2;
	CHECK(wb_idb_record_end(&record, start) == 0);
	store_record(rig, name, &record);
	wb_buffer_release(&record);
	free(bytes);
}

/* Marks a value as added with a length. */
static void
add_value_mark(
	struct wb_idb_values *values,
	uint64_t number,
	uint64_t length)
{
	struct wb_idb_value_mark *mark;
	struct wb_idb_entry *entry;
	unsigned char key[8] = { 0 };

	key[7] = (unsigned char)number;
	CHECK(wb_idb_entry_new(&values->table, key, sizeof(key), sizeof(*mark), &entry) == 0);
	CHECK(wb_idb_table_insert(&values->table, entry) == 0);
	mark = entry->extra;
	mark->added = 1;
	mark->length = length;
}

/* The mark of the first value of a set, an empty one when there is none. */
static struct wb_idb_value_mark *
first_value_mark(
	struct wb_idb_values *values)
{
	static struct wb_idb_value_mark none;
	struct wb_idb_entry *entry;

	entry = wb_idb_table_first(&values->table);
	CHECK(entry != NULL);
	if (entry == NULL)
		return &none;
	return entry->extra;
}

/* Takes a record off the disk. */
static void
take_record(
	struct rig *rig,
	const char *name)
{
	wb_crash_store_take(rig->store, BROWSER_STORAGE_INDEXED, name);
}

/* The content before and after each commit of make_chain, by key 0 to 6. */
static const char *const content_base[] = { NULL, "a", "b", "c-value", NULL, NULL, NULL };
static const char *const content_3[] = { NULL, "a", "b", "c-value", "d", NULL, NULL };
static const char *const content_4[] = { NULL, "a", NULL, "c-value", "d", NULL, NULL };
static const char *const content_5[] = { NULL, "a", NULL, "c-value", "d", "eleven-value", NULL };
static const char *const content_7[] = { NULL, "a", NULL, "c2", "d", "eleven-value", "f" };

/* The rows of the table of the open: M. */
static void
test_open_table(void)
{
	struct bench bench;
	struct names names;
	struct wb_idb_manifest manifest;
	struct wb_buffer record;
	char name[WB_IDB_NAME_MAX];
	unsigned char *bytes;
	size_t length;
	int found;
	int row;

	/* No M: there is no database. */
	bench_start(&bench);
	CHECK(bench_open_database(&bench) == WB_IDB_OK);
	CHECK(bench.present == 0 && bench.database == NULL);
	seen_names(&bench, 'W', &names);
	CHECK(names.count == 0);
	seen_names(&bench, 'X', &names);
	CHECK(names.count == 0);
	bench_stop(&bench);

	/* A whole M and nothing else: the base content. */
	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	CHECK(bench_open_database(&bench) == WB_IDB_OK);
	CHECK(bench.present == 1);
	if (bench.database != NULL) {
		CHECK(bench.database->log_number == LOG_START - 1U);
		CHECK(bench.database->log_checksum == LOG_BEFORE);
		CHECK(bench.database->log_count == 0 && bench.database->log_bytes == 0);
		CHECK(bench.database->next_leaf == 10 && bench.database->next_value == 10);
		CHECK(bench.database->logs_dropped == 0);
	}
	check_data(&bench, content_base, 7);
	seen_names(&bench, 'X', &names);
	CHECK(names.count == 0);
	bench_stop(&bench);

	/*
	 * M cannot be read, is newer, is damaged, or says another database:
	 * 0 EIO, 1 version 2, 2 one bit, 3 K, 4 number, 5 site, 6 title.
	 */
	for (row = 0; row < 7; row++) {
		bench_start(&bench);
		make_manifest(&bench.rig, 10, 10);
		make_name(name, 'b', 0, 0);
		if (row == 0) {
			CHECK(wb_crash_store_read_fault(bench.rig.store, name, EIO, 0) == 0);
		} else if (row == 1) {
			make_newer(&bench.rig, name, WB_IDB_RECORD_MANIFEST);
		} else if (row == 2) {
			flip_record(&bench.rig, name);
		} else {
			wb_idb_manifest_init(&manifest);
			CHECK(wb_crash_store_get(bench.rig.store, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
			CHECK(wb_idb_manifest_read(bytes, length, &manifest) == 0);
			free(bytes);
			if (row == 3)
				manifest.k = TEST_K + 1U;
			if (row == 4)
				manifest.number = TEST_DB + 1U;
			if (row == 5)
				manifest.site.data[manifest.site.length - 1U] ^= 1U;
			if (row == 6)
				manifest.name.data[0] ^= 1U;
			wb_buffer_init(&record);
			CHECK(wb_idb_manifest_write(&manifest, &record) == 0);
			store_record(&bench.rig, name, &record);
			wb_buffer_release(&record);
			wb_idb_manifest_release(&manifest);
		}
		CHECK(bench_open_database(&bench) == (row < 2 ? WB_IDB_STOPPED : WB_IDB_LOST));
		CHECK(bench.present == 0 && bench.database == NULL);
		seen_names(&bench, 'W', &names);
		CHECK(names.count == 0);
		seen_names(&bench, 'X', &names);
		CHECK(names.count == 0);
		bench_stop(&bench);
	}

	/* M given up after 42 seconds of EIO: lost, and nothing removed. */
	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	make_name(name, 'b', 0, 0);
	CHECK(wb_crash_store_read_fault(bench.rig.store, name, EIO, 0) == 0);
	CHECK(bench_open_database(&bench) == WB_IDB_STOPPED);
	rig_advance(&bench.rig, 2000);
	rig_advance(&bench.rig, 10000);
	rig_advance(&bench.rig, 30000);
	CHECK(bench_open_database(&bench) == WB_IDB_LOST);
	seen_names(&bench, 'X', &names);
	CHECK(names.count == 0);
	bench_stop(&bench);

	/* A leaf M lists that is not on the disk. */
	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	make_name(name, 'd', 2, 0);
	take_record(&bench.rig, name);
	CHECK(bench_open_database(&bench) == WB_IDB_LOST);
	seen_names(&bench, 'X', &names);
	CHECK(names.count == 0);
	bench_stop(&bench);
}

/* The rows of the table of the log, five commits, the third spoilt. */
static void
test_log_table(void)
{
	struct bench bench;
	struct names names;
	uint64_t sums[8];
	char name[WB_IDB_NAME_MAX];
	char third[WB_IDB_NAME_MAX];
	char fourth[WB_IDB_NAME_MAX];
	char fifth[WB_IDB_NAME_MAX];
	const char *expected[3];
	struct put put;
	unsigned char *bytes;
	size_t length;
	int found;
	int row;

	make_name(third, 'a', 5, 0);
	make_name(fourth, 'a', 6, 0);
	make_name(fifth, 'a', 7, 0);
	expected[0] = third;
	expected[1] = fourth;
	expected[2] = fifth;

	/* All five commits apply. */
	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	make_chain(&bench.rig, sums);
	CHECK(bench_open_database(&bench) == WB_IDB_OK);
	check_data(&bench, content_7, 7);
	if (bench.database != NULL) {
		CHECK(bench.database->log_number == 7);
		CHECK(bench.database->log_checksum == sums[7]);
		CHECK(bench.database->log_count == 5 && bench.database->logs_dropped == 0);
		CHECK(bench.database->next_value == 11);
		CHECK(wb_idb_changes_find(&bench.database->live, 1)->next_key == 6);
		CHECK(wb_idb_changes_bytes(&bench.database->live) > 0);
		CHECK(wb_idb_changes_find(&bench.database->live, 2) == NULL);
	}
	seen_names(&bench, 'X', &names);
	CHECK(names.count == 0);
	bench_stop(&bench);

	/*
	 * The third record (number 5): 0 one bit changed, 1 absent, 2 hangs on
	 * something else, 3 of another database, 4 of another K, 5 of another
	 * number inside, 6 a change of a store M does not have, 7 of an index M
	 * does not have.  The first two commits stay, 5 to 7 are removed.
	 */
	for (row = 0; row < 8; row++) {
		bench_start(&bench);
		make_manifest(&bench.rig, 10, 10);
		make_chain(&bench.rig, sums);
		put.key = 5;
		put.value = "x";
		put.existed = 0;
		put.value_number = 0;
		if (row == 0) {
			flip_record(&bench.rig, third);
		} else if (row == 1) {
			take_record(&bench.rig, third);
		} else if (row == 2) {
			make_put_log(&bench.rig, 5, sums[4] + 1U, 3, 1, &put, 1);
		} else if (row <= 5) {
			write_other_log(&bench.rig, third, TEST_K + (row == 4), TEST_DB + (row == 3), row == 5 ? 9 : 5, sums[4]);
		} else {
			write_unknown_log(&bench.rig, row == 6 ? 2U : 1U, row == 6 ? 0U : 2U, sums[4]);
		}
		CHECK(bench_open_database(&bench) == WB_IDB_OK);
		check_data(&bench, content_4, 7);
		if (bench.database != NULL) {
			CHECK(bench.database->log_number == 4);
			CHECK(bench.database->log_checksum == sums[4]);
			CHECK(bench.database->logs_dropped == (row == 1 ? 2U : 3U));
		}
		seen_names(&bench, 'X', &names);
		if (row == 1)
			expect_names(&names, expected + 1, 2, __LINE__);
		else
			expect_names(&names, expected, 3, __LINE__);
		seen_names(&bench, 'W', &names);
		CHECK(names.count == 0);
		bench_stop(&bench);
	}

	/* Without the fourth or the sixth record, the commits before it stay. */
	for (row = 0; row < 2; row++) {
		bench_start(&bench);
		make_manifest(&bench.rig, 10, 10);
		make_chain(&bench.rig, sums);
		make_name(name, 'a', row == 0 ? 4U : 6U, 0);
		take_record(&bench.rig, name);
		CHECK(bench_open_database(&bench) == WB_IDB_OK);
		check_data(&bench, row == 0 ? content_3 : content_5, 7);
		if (bench.database != NULL)
			CHECK(bench.database->log_number == (row == 0 ? 3U : 5U));
		bench_stop(&bench);
	}

	/* A newer version of L stops the open, with nothing removed. */
	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	make_chain(&bench.rig, sums);
	make_newer(&bench.rig, third, WB_IDB_RECORD_LOG);
	CHECK(bench_open_database(&bench) == WB_IDB_STOPPED);
	CHECK(bench.database == NULL);
	seen_names(&bench, 'X', &names);
	CHECK(names.count == 0);
	seen_names(&bench, 'W', &names);
	CHECK(names.count == 0);
	bench_stop(&bench);

	/* EIO stops until 42 seconds, then the database is lost; nothing removed. */
	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	make_chain(&bench.rig, sums);
	CHECK(wb_crash_store_read_fault(bench.rig.store, third, EIO, 0) == 0);
	CHECK(bench_open_database(&bench) == WB_IDB_STOPPED);
	rig_advance(&bench.rig, 2000);
	CHECK(bench_open_database(&bench) == WB_IDB_STOPPED);
	rig_advance(&bench.rig, 10000);
	CHECK(bench_open_database(&bench) == WB_IDB_STOPPED);
	rig_advance(&bench.rig, 29000);
	CHECK(bench_open_database(&bench) == WB_IDB_STOPPED);
	rig_advance(&bench.rig, 1000);
	CHECK(bench_open_database(&bench) == WB_IDB_LOST);
	seen_names(&bench, 'X', &names);
	CHECK(names.count == 0);
	make_name(name, 'a', 3, 0);
	CHECK(wb_crash_store_get(bench.rig.store, BROWSER_STORAGE_INDEXED, fourth, &bytes, &length, &found) == 0);
	CHECK(found != 0);
	free(bytes);
	bench_stop(&bench);
}

/* A commit of three records with the second or third missing is no commit. */
static void
test_commit_split(void)
{
	static const struct put first[] = { { 4, "d", 0, 0 } };
	static const struct put second[] = { { 5, "e", 0, 0 } };
	static const struct put third[] = { { 6, "f", 0, 0 } };
	static const char *const whole[] = { NULL, "a", "b", "c-value", "d", "e", "f" };
	struct bench bench;
	struct names names;
	char name[3][WB_IDB_NAME_MAX];
	const char *expected[3];
	uint64_t sum;
	int missing;
	int i;

	for (i = 0; i < 3; i++)
		make_name(name[i], 'a', LOG_START + (uint64_t)i, 0);

	/* All three: the commit is there.  Missing the second or third: it is not. */
	for (missing = 0; missing < 3; missing++) {
		bench_start(&bench);
		make_manifest(&bench.rig, 10, 10);
		sum = make_put_log(&bench.rig, 3, LOG_BEFORE, 1, 0, first, 1);
		sum = make_put_log(&bench.rig, 4, sum, 2, 0, second, 1);
		make_put_log(&bench.rig, 5, sum, 3, 1, third, 1);
		if (missing != 0)
			take_record(&bench.rig, name[missing]);
		CHECK(bench_open_database(&bench) == WB_IDB_OK);
		check_data(&bench, missing == 0 ? whole : content_base, 7);
		if (bench.database != NULL) {
			CHECK(bench.database->log_number == (missing == 0 ? 5U : 2U));
			CHECK(bench.database->log_count == (missing == 0 ? 3U : 0U));
		}
		seen_names(&bench, 'X', &names);
		if (missing == 0) {
			CHECK(names.count == 0);
		} else if (missing == 1) {
			expected[0] = name[0];
			expected[1] = name[2];
			expect_names(&names, expected, 2, __LINE__);
		} else {
			expected[0] = name[0];
			expected[1] = name[1];
			expect_names(&names, expected, 2, __LINE__);
		}
		bench_stop(&bench);
	}
}

/*
 * A record that was dropped and written again with the same content: a later
 * record of the old chain that stayed on the disk does not follow it.
 */
static void
test_overwritten_log(void)
{
	static const struct put first[] = { { 4, "d", 0, 0 } };
	static const struct put second[] = { { 5, "e", 0, 0 } };
	static const char *const only_first[] = { NULL, "a", "b", "c-value", "d", NULL, NULL };
	struct bench bench;
	unsigned char *bytes;
	size_t length;
	char later[WB_IDB_NAME_MAX];
	char wanted[WB_IDB_NAME_MAX];
	struct names names;
	const char *expected[1];
	uint64_t sum;
	int found;

	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	sum = make_put_log(&bench.rig, 3, LOG_BEFORE, 1, 1, first, 1);
	make_put_log(&bench.rig, 4, sum, 2, 1, second, 1);
	make_name(later, 'a', 4, 0);
	CHECK(wb_crash_store_get(bench.rig.store, BROWSER_STORAGE_INDEXED, later, &bytes, &length, &found) == 0);
	CHECK(found != 0);

	/* The first is written again with a new number of its own. */
	make_put_log(&bench.rig, 3, LOG_BEFORE, 7, 1, first, 1);
	CHECK(wb_crash_store_put(bench.rig.store, BROWSER_STORAGE_INDEXED, later, bytes, length) == 0);
	free(bytes);
	CHECK(bench_open_database(&bench) == WB_IDB_OK);
	check_data(&bench, only_first, 7);
	make_name(wanted, 'a', 4, 0);
	expected[0] = wanted;
	seen_names(&bench, 'X', &names);
	expect_names(&names, expected, 1, __LINE__);
	bench_stop(&bench);
}

/*
 * Orphan leaves, values and old log records stay until a write has succeeded,
 * what M or the log applied names stays for good, and the next numbers are past
 * every number there is.
 */
static void
test_orphans(void)
{
	static const uint32_t keys[] = { 1 };
	static const char *const values[] = { "o" };
	static const struct put old[] = { { 9, "z", 0, 0 } };
	static const struct put added[] = { { 4, "added", 0, 20 } };
	static const char *const after_orphans[] = { NULL, "a", "b", "c-value", "added", NULL, NULL };
	struct bench bench;
	struct names names;
	struct wb_idb_manifest_leaf leaf;
	char orphan_leaf[WB_IDB_NAME_MAX];
	char orphan_value[WB_IDB_NAME_MAX];
	char orphan_log[WB_IDB_NAME_MAX];
	const char *expected[3];
	struct wb_idb_log_change change;
	uint64_t sum;

	bench_start(&bench);
	make_manifest(&bench.rig, 50, 10);

	/* A leaf 57 M does not list, a value 30 nobody names, a log before the start. */
	make_leaf(&bench.rig, 57, WB_IDB_TREE_DATA, 0, keys, values, NULL, 1, &leaf);
	make_value(&bench.rig, 30, "orphan");
	make_put_log(&bench.rig, 2, UINT64_C(77), 1, 1, old, 1);

	/* A value the log adds, and value 1 it drops: both stay. */
	make_value(&bench.rig, 20, "added");
	sum = make_put_log(&bench.rig, 3, LOG_BEFORE, 2, 1, added, 1);
	memset(&change, 0, sizeof(change));
	change.kind = WB_IDB_CHANGE_DROP;
	change.store = 1;
	change.number = 1;
	make_log(&bench.rig, 4, sum, 3, 1, &change, 1);

	CHECK(bench_open_database(&bench) == WB_IDB_OK);
	CHECK(bench.present == 1);
	if (bench.database != NULL) {
		CHECK(bench.database->next_leaf == 58);
		CHECK(bench.database->next_value == 31);
	}

	/* Only the open: no removal yet. */
	seen_names(&bench, 'X', &names);
	CHECK(names.count == 0);

	/* After one write that succeeds, the orphans go. */
	CHECK(wb_idb_io_write_now(bench.rig.io, "c-00000000000000aa-1", "w", 1) == WB_IDB_OK);
	bench_flush(&bench);
	make_name(orphan_leaf, 'd', 57, 0);
	make_name(orphan_value, 'e', 30, 0);
	make_name(orphan_log, 'a', 2, 0);
	expected[0] = orphan_leaf;
	expected[1] = orphan_value;
	expected[2] = orphan_log;
	seen_names(&bench, 'X', &names);
	expect_names(&names, expected, 3, __LINE__);

	/* What stayed is whole: the values the log added and dropped among it. */
	bench_reopen(&bench);
	CHECK(bench_open_database(&bench) == WB_IDB_OK);
	check_data(&bench, after_orphans, 7);
	bench_stop(&bench);
}

/* A value M lists, or the log added, that is not on the disk: the database opens. */
static void
test_missing_value(void)
{
	struct bench bench;
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct wb_buffer out;
	enum wb_idb_result result;
	uint64_t sums[8];
	char name[WB_IDB_NAME_MAX];
	int present;

	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	make_chain(&bench.rig, sums);
	make_name(name, 'e', 10, 0);
	take_record(&bench.rig, name);
	CHECK(bench_open_database(&bench) == WB_IDB_OK);
	CHECK(bench.present == 1);
	if (bench.database == NULL) {
		bench_stop(&bench);
		return;
	}

	/* The value 10 alone cannot be read: the reader of data takes LOST as unreadable. */
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&out);
	wb_idb_database_tree(bench.database, NULL, 1, WB_IDB_TREE_DATA, 0, &tree);
	result = wb_idb_tree_find(&tree, test_keys[5].data, test_keys[5].length, &seen, &present);
	CHECK(result == WB_IDB_OK && present == 1 && seen.outside == 1);
	result = wb_idb_tree_value(&tree, &seen, &out);
	CHECK(result == WB_IDB_LOST && out.length == 0);
	result = wb_idb_tree_find(&tree, test_keys[1].data, test_keys[1].length, &seen, &present);
	CHECK(result == WB_IDB_OK && present == 1);
	wb_idb_seen_release(&seen);
	wb_buffer_release(&out);
	bench_stop(&bench);
}

/* A log that takes away more items than a tree has makes the database lost. */
static void
test_counts(void)
{
	struct bench bench;
	struct wb_idb_log_change changes[4];
	struct names names;
	size_t i;

	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);

	/* Four removals from a tree of three items. */
	memset(changes, 0, sizeof(changes));
	for (i = 0; i < 4; i++) {
		changes[i].kind = WB_IDB_CHANGE_DELETE;
		changes[i].store = 1;
		changes[i].tree = WB_IDB_TREE_DATA;
		changes[i].item.key = test_keys[20U + i].data;
		changes[i].item.key_length = test_keys[20U + i].length;
	}
	make_log(&bench.rig, 3, LOG_BEFORE, 1, 1, changes, 4);
	CHECK(bench_open_database(&bench) == WB_IDB_LOST);
	CHECK(bench.database == NULL);
	seen_names(&bench, 'X', &names);
	CHECK(names.count == 0);
	bench_stop(&bench);
}

/* A change set of one's own lies over the frozen one and the live one. */
static void
test_tree_layers(void)
{
	static const struct put put[] = { { 4, "live", 0, 0 } };
	struct bench bench;
	struct wb_idb_changes own;
	struct wb_idb_changes upper;
	struct wb_idb_store_changes *store;
	struct wb_idb_store_changes *lower;
	struct wb_idb_leaf_item item;
	struct wb_idb_entry *entry;
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct wb_idb_value_mark *mark;
	int present;

	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	make_put_log(&bench.rig, 3, LOG_BEFORE, 1, 1, put, 1);
	CHECK(bench_open_database(&bench) == WB_IDB_OK);
	if (bench.database == NULL) {
		bench_stop(&bench);
		return;
	}

	/* A change of one's own, over the frozen, over the live, over the leaves. */
	CHECK(wb_idb_changes_init(&own, &bench.database->manifest, 7) == WB_IDB_OK);
	CHECK(wb_idb_changes_init(&upper, &bench.database->manifest, 8) == WB_IDB_OK);
	store = wb_idb_changes_find(&own, 1);
	leaf_item(&item, 5, "own", 0);
	CHECK(wb_idb_layer_new_change(&store->data, &item, 1, 0, &entry) == WB_IDB_OK);
	wb_idb_layer_set(&store->data, entry);
	bench.database->is_frozen = 1;
	store = wb_idb_changes_find(&bench.database->frozen, 1);
	leaf_item(&item, 6, "frozen", 0);
	CHECK(wb_idb_layer_new_change(&store->data, &item, 1, 0, &entry) == WB_IDB_OK);
	wb_idb_layer_set(&store->data, entry);
	memset(&seen, 0, sizeof(seen));
	wb_idb_database_tree(bench.database, &own, 1, WB_IDB_TREE_DATA, 0, &tree);
	CHECK(wb_idb_tree_count(&tree) == 6);
	CHECK(wb_idb_tree_find(&tree, test_keys[5].data, test_keys[5].length, &seen, &present) == WB_IDB_OK && present == 1);
	CHECK(wb_idb_tree_find(&tree, test_keys[6].data, test_keys[6].length, &seen, &present) == WB_IDB_OK && present == 1);
	CHECK(wb_idb_tree_find(&tree, test_keys[4].data, test_keys[4].length, &seen, &present) == WB_IDB_OK && present == 1);
	wb_idb_database_tree(bench.database, NULL, 1, WB_IDB_TREE_INDEX, 1, &tree);
	CHECK(wb_idb_tree_count(&tree) == 2);
	wb_idb_database_tree(bench.database, NULL, 1, WB_IDB_TREE_INDEX, 9, &tree);
	CHECK(wb_idb_tree_count(&tree) == 0);
	wb_idb_database_tree(bench.database, NULL, 9, WB_IDB_TREE_DATA, 0, &tree);
	CHECK(wb_idb_tree_count(&tree) == 0);
	bench.database->is_frozen = 0;

	/* Merging: an emptied store drops its values and keeps them listed; generator and marks join. */
	lower = wb_idb_changes_find(&own, 1);
	store = wb_idb_changes_find(&upper, 1);
	lower->next_key = 3;
	add_value_mark(&lower->values, 4, 11);
	store->values.cleared = 1;
	wb_idb_layer_clear(&store->data);
	wb_idb_changes_merge(&own, &upper);
	CHECK(lower->next_key == 3);
	CHECK(lower->data.cleared == 1 && lower->data.table.count == 0);
	CHECK(lower->values.cleared == 1);
	mark = first_value_mark(&lower->values);
	CHECK(mark->added == 1 && mark->dropped == 1 && mark->length == 11);
	store->next_key = 12;
	add_value_mark(&store->values, 4, 22);
	wb_idb_changes_merge(&own, &upper);
	CHECK(lower->next_key == 12 && store->next_key == 0);
	CHECK(lower->values.table.count == 1 && store->values.table.count == 0);
	mark = first_value_mark(&lower->values);
	CHECK(mark->added == 1 && mark->dropped == 1 && mark->length == 22);

	wb_idb_changes_release(&own);
	wb_idb_changes_release(&upper);
	wb_idb_seen_release(&seen);
	bench_stop(&bench);
}

#ifdef INDEXED_TEST_ALLOC_HOOK
/* Merging two sets of changes takes no memory. */
static void
test_merge_allocations(void)
{
	static const struct put puts[] = { { 4, "d", 0, 0 }, { 5, "e-value", 0, 9 } };
	struct bench bench;
	struct wb_idb_changes upper;
	struct wb_idb_store_changes *store;
	struct wb_idb_leaf_item item;
	struct wb_idb_entry *entry;
	size_t calls;
	size_t i;

	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	make_put_log(&bench.rig, 3, LOG_BEFORE, 1, 1, puts, 2);
	CHECK(bench_open_database(&bench) == WB_IDB_OK);
	if (bench.database == NULL) {
		bench_stop(&bench);
		return;
	}
	CHECK(wb_idb_changes_init(&upper, &bench.database->manifest, 9) == WB_IDB_OK);
	store = wb_idb_changes_find(&upper, 1);
	for (i = 1; i < 8; i++) {
		leaf_item(&item, (uint32_t)i, "n", 0);
		CHECK(wb_idb_layer_new_change(&store->data, &item, 1, 0, &entry) == WB_IDB_OK);
		wb_idb_layer_set(&store->data, entry);
	}
	add_value_mark(&store->values, 9, 7);
	alloc_arm(0);
	wb_idb_changes_merge(&bench.database->live, &upper);
	calls = alloc_disarm();
	CHECK(calls == 0);
	wb_idb_changes_release(&upper);
	bench_stop(&bench);
}

/* One open of the chain with every N-th allocation failing. */
static void
alloc_scenario(
	size_t fail_at,
	int *fired)
{
	struct bench bench;
	struct names names;
	struct wb_idb_name name;
	enum wb_idb_result result;
	uint64_t sums[8];
	char spoilt[WB_IDB_NAME_MAX];

	/* The chain with a gap, an orphan and a log before the start, so that removals are asked for. */
	bench_start(&bench);
	make_manifest(&bench.rig, 10, 10);
	make_chain(&bench.rig, sums);
	make_name(spoilt, 'a', 5, 0);
	take_record(&bench.rig, spoilt);
	make_value(&bench.rig, 30, "orphan");
	wb_crash_store_enable_log(bench.rig.store, 1);
	bench.log_mark = wb_crash_store_log_count(bench.rig.store);
	CHECK(wb_idb_io_ready(bench.rig.io) == WB_IDB_OK);

	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = TEST_DB;
	alloc_arm(fail_at);
	result = wb_idb_database_open(bench.rig.io, bench.cache, &name, &test_site, &test_title, &bench.database, &bench.present);
	*fired = alloc_disarm() >= fail_at;
	bench_flush(&bench);

	/* A failure of a read is STOPPED, of anything else NO_MEMORY; neither writes or removes. */
	if (result != WB_IDB_OK) {
		CHECK(result == WB_IDB_NO_MEMORY || result == WB_IDB_STOPPED);
		CHECK(bench.database == NULL && bench.present == 0);
		seen_names(&bench, 'W', &names);
		CHECK(names.count == 0);
		seen_names(&bench, 'X', &names);
		CHECK(names.count == 0);
	} else {
		CHECK(bench.present == 1);
		check_data(&bench, content_4, 7);
	}

	bench_stop(&bench);
}

/* Every allocation of the engine's thread fails once, and nothing leaks. */
static void
test_alloc_failures(void)
{
	size_t fail_at;
	size_t live;
	int fired;

	/* A first run with none failing, so what is allocated once for good does not count. */
	alloc_scenario(0, &fired);

	for (fail_at = 1; fail_at < 1000; fail_at++) {
		live = alloc_live_now();
		alloc_scenario(fail_at, &fired);
		CHECK(alloc_live_now() == live);
		if (fired == 0)
			break;
	}

	printf("allocation failures tried: %lu\n", (unsigned long)(fail_at - 1U));
	CHECK(fail_at > 10 && fail_at < 1000);
}

/* Counts an allocation of the engine's thread and says whether it fails. */
static int
alloc_take(void)
{
	int fail;
	int same;

	pthread_mutex_lock(&alloc_lock);

	fail = 0;
	same = 0;
	if (alloc_armed != 0)
		same = pthread_equal(pthread_self(), alloc_engine);
	if (same != 0) {
		alloc_calls++;
		if (alloc_calls == alloc_fail_at)
			fail = 1;
	}

	pthread_mutex_unlock(&alloc_lock);

	return fail;
}

/* Remembers a live pointer. */
static void
alloc_note(
	void *ptr)
{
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

/* The number of allocations alive. */
static size_t
alloc_live_now(void)
{
	size_t count;

	pthread_mutex_lock(&alloc_lock);
	count = alloc_live_count;
	pthread_mutex_unlock(&alloc_lock);

	return count;
}

/* Starts counting the calling thread's allocations; the fail_at-th fails. */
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

/* Stops counting and gives how many there were. */
static size_t
alloc_disarm(void)
{
	size_t calls;

	pthread_mutex_lock(&alloc_lock);
	calls = alloc_calls;
	alloc_armed = 0;
	pthread_mutex_unlock(&alloc_lock);

	return calls;
}

/* malloc through the wrapper. */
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

/* calloc through the wrapper. */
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

/* realloc through the wrapper; a failed one leaves the old block. */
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
	if (ptr == NULL) {
		alloc_note(old);
		return NULL;
	}

	alloc_note(ptr);
	return ptr;
}

/* free through the wrapper. */
void
__wrap_free(
	void *ptr)
{
	alloc_forget(ptr);
	__real_free(ptr);
}
#endif
