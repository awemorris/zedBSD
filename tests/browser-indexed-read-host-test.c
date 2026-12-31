/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/indexed-read: get, getAll, count and the steps of a
 * cursor over a store and two indexes (one plain with many records of one key,
 * one multiEntry), compared with a sorted table held by the test.
 *
 * The expected answers are worked out from that table by the rules of the
 * specification (the range is of the index key, unique directions give the
 * first record of a key, a cursor goes past its position and, when told, to its
 * target or past it), by looking at every entry, not by the walk under test.
 * The records lie in three layers: the leaves of a checkpoint, the live table
 * of later commits and the changes of the reading transaction.
 *
 * Built twice by tests/browser-indexed-read-host-test.sh: with ASan and UBSan,
 * and with INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (every N-th
 * allocation of one request failing gives nothing back and leaks nothing).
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
#include "storage/indexed-message.h"
#include "storage/indexed-name.h"
#include "storage/indexed-read.h"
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

#define TEST_H		0xaaU
#define TEST_K		0xbbU
#define TEST_DB		1U
#define TEST_SITE	"https://a.example"

/* The primary keys a record may have: slot 0 is -0, then numbers, strings and arrays. */
#define SLOTS		2000U

/* The keys of the pools the two indexes draw from. */
#define POOL_A		11U
#define POOL_M		7U

/* The bounds of the pool of index 1 and 2 that no record has, after the pool's own. */
#define EXTRA_A		3U
#define EXTRA_M		2U

/* The most entries of one tree: four keys a record of the multiEntry index. */
#define ENTRIES_MAX	(SLOTS * 4U)

/* The number of random requests. */
#define REQUESTS	20000U

/* One key as the test writes it: its comparison bytes and, with a -0, the original ones. */
struct test_key {
	struct wb_buffer key;
	struct wb_buffer original;
};

/* The fields one record was made of. */
struct record {
	int present;
	int a;			/* index into pool A, -1 no field, -2 true (not a key) */
	int m_count;		/* -1 no field */
	int m[4];		/* indexes into pool M */
	uint32_t pad;
};

/* One item the test expects in a tree: its key, its primary key (NULL for a store) and its slot. */
struct entry {
	const struct test_key *key;
	const struct test_key *primary;
	unsigned slot;
};

/* What a request asks, as the test holds it. */
struct query {
	int kind;
	int index;
	int direction;
	int keys_only;
	uint32_t count;
	const struct test_key *lower;
	const struct test_key *upper;
	int lower_including;
	int upper_including;
	const struct test_key *at;
	const struct test_key *at_primary;
	const struct test_key *target;
	const struct test_key *target_primary;
};

/* The database under test and what it rests on. */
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

static struct test_key primary_keys[SLOTS];
static struct test_key pool_a[POOL_A + EXTRA_A];
static struct test_key pool_m[POOL_M + EXTRA_M];
static struct record model[SLOTS];
static struct wb_buffer values[SLOTS];
static struct entry entries[3][ENTRIES_MAX];
static size_t entry_count[3];

#define CHECK(condition) test_check((condition), #condition, __LINE__)

#ifdef INDEXED_TEST_ALLOC_HOOK
extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void __real_free(void *ptr);

#define ALLOC_LIVE_MAX	262144U

static pthread_mutex_t alloc_lock = PTHREAD_MUTEX_INITIALIZER;
static void *alloc_live[ALLOC_LIVE_MAX];
static size_t alloc_live_count;
static size_t alloc_calls;
static size_t alloc_fail_at;
static int alloc_armed;
static pthread_t alloc_engine;
#endif

static void
test_check(int ok, const char *what, unsigned line)
{
	test_checks++;
	if (!ok) {
		test_failures++;
		if (test_failures < 40U)
			printf("FAIL line %u: %s\n", line, what);
	}
}

static uint32_t
pick(uint32_t limit)
{
	test_random ^= test_random << 13;
	test_random ^= test_random >> 7;
	test_random ^= test_random << 17;
	return (uint32_t)((test_random >> 16) % limit);
}

/* --- keys --- */

static void
take_key(struct test_key *out, struct wb_idb_key_writer *writer)
{
	wb_buffer_init(&out->key);
	wb_buffer_init(&out->original);
	CHECK(wb_idb_key_writer_end(writer) == 0);
	CHECK(wb_buffer_append(&out->key, writer->key.data, writer->key.length) == 0);
	if (writer->minus_zero)
		CHECK(wb_buffer_append(&out->original, writer->original.data, writer->original.length) == 0);
	wb_idb_key_writer_release(writer);
}

static void
write_text(struct wb_idb_key_writer *writer, const char *text)
{
	uint16_t units[32];
	size_t length;
	size_t i;

	length = strlen(text);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)text[i];
	CHECK(wb_idb_key_writer_string(writer, units, length) == 0);
}

static void
number_key(struct test_key *out, double number)
{
	struct wb_idb_key_writer writer;

	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_number(&writer, number) == 0);
	take_key(out, &writer);
}

static void
text_key(struct test_key *out, const char *text)
{
	struct wb_idb_key_writer writer;

	wb_idb_key_writer_begin(&writer);
	write_text(&writer, text);
	take_key(out, &writer);
}

static void
array_key(struct test_key *out, const double *numbers, int count)
{
	struct wb_idb_key_writer writer;
	int i;

	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_array_open(&writer) == 0);
	for (i = 0; i < count; i++)
		CHECK(wb_idb_key_writer_number(&writer, numbers[i]) == 0);
	CHECK(wb_idb_key_writer_array_close(&writer) == 0);
	take_key(out, &writer);
}

/* The pool of index "a": numbers with -0, strings that begin with each other, arrays. */
static const double a_numbers[4] = { -0.0, 1.0, 2.0, 3.0 };
static const char *a_texts[4] = { "x", "xa", "xab", "y" };
static const double a_arrays[3][2] = { { 1.0, 0.0 }, { 1.0, 2.0 }, { -0.0, 2.0 } };
static const int a_array_lengths[3] = { 1, 2, 2 };

/* The pool of the multiEntry index "m". */
static const double m_numbers[5] = { -0.0, 1.0, 2.0, 3.0, 4.0 };
static const char *m_texts[2] = { "x", "xa" };

static void
make_keys(void)
{
	char text[32];
	struct wb_idb_key_writer writer;
	double numbers[2];
	unsigned i;

	for (i = 0; i < SLOTS; i++) {
		if (i == 0) {
			number_key(&primary_keys[i], -0.0);
		} else if (i < 1400U) {
			number_key(&primary_keys[i], (double)i);
		} else if (i < 1700U) {
			snprintf(text, sizeof(text), "k%u", i - 1400U);
			text_key(&primary_keys[i], text);
		} else {
			wb_idb_key_writer_begin(&writer);
			CHECK(wb_idb_key_writer_array_open(&writer) == 0);
			CHECK(wb_idb_key_writer_number(&writer, (double)(i % 7U)) == 0);
			snprintf(text, sizeof(text), "s%u", i);
			write_text(&writer, text);
			CHECK(wb_idb_key_writer_array_close(&writer) == 0);
			take_key(&primary_keys[i], &writer);
		}
	}

	for (i = 0; i < 4U; i++)
		number_key(&pool_a[i], a_numbers[i]);
	for (i = 0; i < 4U; i++)
		text_key(&pool_a[4U + i], a_texts[i]);
	for (i = 0; i < 3U; i++)
		array_key(&pool_a[8U + i], a_arrays[i], a_array_lengths[i]);
	number_key(&pool_a[POOL_A], 1.5);
	text_key(&pool_a[POOL_A + 1U], "xaa");
	numbers[0] = 2.0;
	array_key(&pool_a[POOL_A + 2U], numbers, 1);

	for (i = 0; i < 5U; i++)
		number_key(&pool_m[i], m_numbers[i]);
	for (i = 0; i < 2U; i++)
		text_key(&pool_m[5U + i], m_texts[i]);
	number_key(&pool_m[POOL_M], 2.5);
	text_key(&pool_m[POOL_M + 1U], "xb");
}

/* --- values --- */

static void
put_item(struct wb_buffer *out, const struct wb_idb_item *item)
{
	struct wb_idb_value_writer writer;

	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, item) == 0);
}

static void
put_ascii(struct wb_buffer *out, const char *text)
{
	struct wb_idb_item item;
	uint16_t units[32];
	size_t length;
	size_t i;

	length = strlen(text);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)text[i];
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	put_item(out, &item);
}

static void
put_number(struct wb_buffer *out, double number)
{
	struct wb_idb_item item;

	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_NUMBER;
	item.number = number;
	put_item(out, &item);
}

/* Writes the value of an index key of pool A: a number, a string or an array of numbers. */
static void
put_pool_a(struct wb_buffer *out, int at)
{
	int i;

	if (at < 4) {
		put_ascii(out, "d");
		put_number(out, a_numbers[at]);
	} else if (at < 8) {
		put_ascii(out, "s");
		put_ascii(out, a_texts[at - 4]);
	} else {
		put_ascii(out, "a");
		put_number(out, (double)a_array_lengths[at - 8]);
		for (i = 0; i < a_array_lengths[at - 8]; i++) {
			put_ascii(out, "d");
			put_number(out, a_arrays[at - 8][i]);
		}
	}
}

/* The serialized object { a, m, p } of a record. */
static void
make_value(const struct record *record, struct wb_buffer *out)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t *units;
	uint32_t fields;
	uint32_t i;
	int n;

	fields = 1U + (record->a != -1) + (record->m_count >= 0);
	out->length = 0;
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	put_ascii(out, "o");
	put_number(out, (double)fields);
	if (record->a != -1) {
		put_ascii(out, "a");
		if (record->a == -2)
			put_ascii(out, "t");
		else
			put_pool_a(out, record->a);
	}
	if (record->m_count >= 0) {
		put_ascii(out, "m");
		put_ascii(out, "a");
		put_number(out, (double)record->m_count);
		for (n = 0; n < record->m_count; n++) {
			if (record->m[n] < 5) {
				put_ascii(out, "d");
				put_number(out, m_numbers[record->m[n]]);
			} else {
				put_ascii(out, "s");
				put_ascii(out, m_texts[record->m[n] - 5]);
			}
		}
	}
	put_ascii(out, "p");
	put_ascii(out, "s");
	units = malloc((record->pad + 1U) * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < record->pad; i++)
		units[i] = (uint16_t)('a' + i % 26U);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = record->pad;
	put_item(out, &item);
	free(units);
}

static void
random_record(struct record *record)
{
	int n;

	record->present = 1;
	record->a = (int)pick(POOL_A);
	if (pick(12U) == 0)
		record->a = -1;
	else if (pick(20U) == 0)
		record->a = -2;
	record->m_count = (int)pick(5U);
	if (pick(10U) == 0)
		record->m_count = -1;
	for (n = 0; n < 4; n++)
		record->m[n] = (int)pick(POOL_M);
	record->pad = pick(200U);
	if (pick(150U) == 0)
		record->pad = 40U * 1024U + pick(100U);
}

/* --- the database --- */

static void
units_of(struct wb_units *units, const char *text)
{
	uint16_t unit;
	size_t i;

	wb_units_init(units);
	for (i = 0; i < strlen(text); i++) {
		unit = (uint16_t)text[i];
		CHECK(wb_units_append(units, &unit, 1) == 0);
	}
}

static void
add_index(struct wb_idb_manifest_store *store, uint32_t id, int multi, const char *path)
{
	struct wb_idb_manifest_index index;
	struct wb_units units;

	memset(&index, 0, sizeof(index));
	index.id = id;
	index.multi_entry = multi;
	units_of(&index.name, path);
	wb_vector_init(&index.path.strings, sizeof(struct wb_units));
	index.path.kind = WB_IDB_PATH_ONE;
	units_of(&units, path);
	CHECK(wb_vector_push(&index.path.strings, &units) == 0);
	wb_vector_init(&index.tree.leaves, sizeof(struct wb_idb_manifest_leaf));
	CHECK(wb_vector_push(&store->indexes, &index) == 0);
}

/* One store without a key path, and the indexes "a" (1) and "m" (2, multiEntry). */
static void
build_manifest(struct wb_idb_manifest *manifest)
{
	struct wb_idb_manifest_store store;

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
	manifest->next_store = 2;
	manifest->next_index = 3;
	memset(&store, 0, sizeof(store));
	store.id = 1;
	store.next_key = 1;
	units_of(&store.name, "r");
	wb_vector_init(&store.path.strings, sizeof(struct wb_units));
	store.path.kind = WB_IDB_PATH_NONE;
	wb_vector_init(&store.values, sizeof(struct wb_idb_manifest_value));
	wb_vector_init(&store.indexes, sizeof(struct wb_idb_manifest_index));
	wb_vector_init(&store.data.leaves, sizeof(struct wb_idb_manifest_leaf));
	wb_vector_init(&store.back.leaves, sizeof(struct wb_idb_manifest_leaf));
	add_index(&store, 1, 0, "a");
	add_index(&store, 2, 1, "m");
	CHECK(wb_vector_push(&manifest->stores, &store) == 0);
}

static void
bench_start(struct bench *bench, int disk)
{
	struct wb_idb_manifest manifest;
	struct wb_idb_database *database;
	struct wb_buffer record;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	int present;

	memset(bench, 0, sizeof(*bench));
	bench->disk = disk;
	if (disk == 0) {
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
		return;
	}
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
	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = TEST_DB;
	present = 0;
	CHECK(wb_idb_database_open(bench->rig.io, bench->cache, &name, &test_site, &test_title, &bench->database, &present) == WB_IDB_OK);
	CHECK(present == 1);
	rig_settle(&bench->rig);
}

static void
bench_stop(struct bench *bench)
{
	if (bench->disk != 0)
		rig_settle(&bench->rig);
	wb_idb_database_free(bench->database);
	wb_idb_leaf_cache_close(bench->cache);
	if (bench->disk != 0)
		rig_close(&bench->rig);
}

static void
commit_done(void *context, enum wb_idb_result result)
{
	*(int *)context = (int)result;
}

static void
commit_wait(struct bench *bench, struct wb_idb_transaction *transaction)
{
	int told;

	told = -1;
	wb_idb_transaction_commit(transaction, commit_done, &told);
	if (bench->disk != 0)
		rig_settle(&bench->rig);
	CHECK(told == (int)WB_IDB_OK);
}

/* Writes the committed changes into leaves. */
static void
checkpoint_now(struct bench *bench)
{
	uint32_t wait;
	unsigned i;

	wb_idb_checkpoint_start(bench->database);
	for (i = 0; i < 10000U; i++) {
		rig_settle(&bench->rig);
		if (bench->database->checkpoint == NULL)
			return;
		wait = wb_idb_database_wait_ms(bench->database);
		if (wait != 0 && wait != UINT32_MAX)
			rig_advance(&bench->rig, wait);
		wb_idb_database_run(bench->database);
	}
	CHECK(0);
}

static void
put_slot(struct wb_idb_transaction *transaction, unsigned slot, const struct record *record)
{
	struct wb_buffer value;
	struct wb_idb_put put;

	wb_buffer_init(&value);
	make_value(record, &value);
	memset(&put, 0, sizeof(put));
	put.store = 1;
	put.key = primary_keys[slot].key.data;
	put.key_length = primary_keys[slot].key.length;
	if (primary_keys[slot].original.length != 0) {
		put.original = primary_keys[slot].original.data;
		put.original_length = primary_keys[slot].original.length;
	}
	put.value = value.data;
	put.length = value.length;
	CHECK(wb_idb_transaction_put(transaction, &put) == WB_IDB_OK);
	model[slot] = *record;
	wb_buffer_release(&value);
}

static void
delete_slot(struct wb_idb_transaction *transaction, unsigned slot)
{
	struct wb_idb_range range;

	memset(&range, 0, sizeof(range));
	range.lower = primary_keys[slot].key.data;
	range.lower_length = primary_keys[slot].key.length;
	range.lower_including = 1;
	range.upper = range.lower;
	range.upper_length = range.lower_length;
	range.upper_including = 1;
	CHECK(wb_idb_transaction_delete(transaction, 1, &range) == WB_IDB_OK);
	model[slot].present = 0;
}

static void
random_changes(struct wb_idb_transaction *transaction, unsigned operations)
{
	struct record record;
	unsigned slot;
	unsigned i;

	for (i = 0; i < operations; i++) {
		slot = pick(SLOTS);
		if (pick(4U) == 0) {
			delete_slot(transaction, slot);
		} else {
			random_record(&record);
			put_slot(transaction, slot, &record);
		}
	}
}

/*
 * Fills a database in three layers: leaves, the live table and the changes of
 * the transaction it returns.
 */
static struct wb_idb_transaction *
build_state(struct bench *bench, int disk)
{
	struct wb_idb_transaction *transaction;
	struct record record;
	unsigned i;

	memset(model, 0, sizeof(model));
	bench_start(bench, disk);
	CHECK(wb_idb_transaction_open(bench->database, 1, &transaction) == WB_IDB_OK);
	for (i = 0; i < SLOTS; i++) {
		if (pick(10U) < 7U || i == 0) {
			random_record(&record);
			put_slot(transaction, i, &record);
		}
	}
	commit_wait(bench, transaction);
	if (disk != 0)
		checkpoint_now(bench);
	CHECK(wb_idb_transaction_open(bench->database, 1, &transaction) == WB_IDB_OK);
	random_changes(transaction, 500);
	commit_wait(bench, transaction);
	CHECK(wb_idb_transaction_open(bench->database, 1, &transaction) == WB_IDB_OK);
	random_changes(transaction, 300);
	return transaction;
}

/* --- the sorted table --- */

static int
key_order(const struct test_key *left, const struct test_key *right)
{
	return wb_idb_key_compare(left->key.data, left->key.length, right->key.data, right->key.length);
}

static int
pair_order(const struct test_key *left_key, const struct test_key *left_primary, const struct test_key *right_key, const struct test_key *right_primary)
{
	int order;

	order = key_order(left_key, right_key);
	if (order != 0 || left_primary == NULL || right_primary == NULL)
		return order;
	return key_order(left_primary, right_primary);
}

static int
entry_order(const void *left, const void *right)
{
	const struct entry *a;
	const struct entry *b;

	a = left;
	b = right;
	return pair_order(a->key, a->primary, b->key, b->primary);
}

static void
add_entry(int tree, const struct test_key *key, const struct test_key *primary, unsigned slot)
{
	struct entry *entry;

	entry = &entries[tree][entry_count[tree]++];
	entry->key = key;
	entry->primary = primary;
	entry->slot = slot;
}

/* Rebuilds the three trees and the values from the model. */
static void
build_table(void)
{
	const struct record *record;
	unsigned i;
	int n;
	int m;
	int seen;

	entry_count[0] = 0;
	entry_count[1] = 0;
	entry_count[2] = 0;
	for (i = 0; i < SLOTS; i++) {
		record = &model[i];
		wb_buffer_release(&values[i]);
		if (record->present == 0)
			continue;
		make_value(record, &values[i]);
		add_entry(0, &primary_keys[i], NULL, i);
		if (record->a >= 0)
			add_entry(1, &pool_a[record->a], &primary_keys[i], i);
		for (n = 0; n < record->m_count; n++) {
			seen = 0;
			for (m = 0; m < n; m++) {
				if (record->m[m] == record->m[n])
					seen = 1;
			}
			if (seen == 0)
				add_entry(2, &pool_m[record->m[n]], &primary_keys[i], i);
		}
	}
	for (n = 0; n < 3; n++)
		qsort(entries[n], entry_count[n], sizeof(entries[n][0]), entry_order);
}

static int
in_range(const struct query *query, const struct test_key *key)
{
	int order;

	if (query->lower != NULL) {
		order = key_order(key, query->lower);
		if (order < 0 || (order == 0 && query->lower_including == 0))
			return 0;
	}
	if (query->upper != NULL) {
		order = key_order(key, query->upper);
		if (order > 0 || (order == 0 && query->upper_including == 0))
			return 0;
	}
	return 1;
}

static int
backward_of(int direction)
{
	return direction == WB_IDB_PREV || direction == WB_IDB_PREV_UNIQUE;
}

static int
unique_of(int direction)
{
	return direction == WB_IDB_NEXT_UNIQUE || direction == WB_IDB_PREV_UNIQUE;
}

/*
 * The entry one step of a cursor comes to from the position (none when
 * at_key is NULL), heeding the target when first; -1 for none.
 */
static long
expected_step(const struct query *query, int direction, const struct test_key *at_key, const struct test_key *at_primary, int first)
{
	const struct entry *list;
	const struct entry *entry;
	long best;
	size_t i;
	int backward;
	int unique;
	int order;

	list = entries[query->index];
	backward = backward_of(direction);
	unique = unique_of(direction) && query->index != 0;
	best = -1;
	for (i = 0; i < entry_count[query->index]; i++) {
		entry = &list[i];
		if (in_range(query, entry->key) == 0)
			continue;
		if (at_key != NULL) {
			if (unique)
				order = key_order(entry->key, at_key);
			else
				order = pair_order(entry->key, entry->primary, at_key, at_primary);
			if (backward)
				order = -order;
			if (order <= 0)
				continue;
		}
		if (first && query->target != NULL) {
			if (query->target_primary != NULL && unique == 0 && query->index != 0)
				order = pair_order(entry->key, entry->primary, query->target, query->target_primary);
			else
				order = key_order(entry->key, query->target);
			if (backward)
				order = -order;
			if (order < 0)
				continue;
		}
		if (best < 0) {
			best = (long)i;
			continue;
		}

		/* The nearest along the walk; of a unique key the first record. */
		if (unique) {
			order = key_order(entry->key, list[best].key);
			if (backward)
				order = -order;
			if (order < 0 || (order == 0 && key_order(entry->primary, list[best].primary) < 0))
				best = (long)i;
		} else {
			order = pair_order(entry->key, entry->primary, list[best].key, list[best].primary);
			if (backward)
				order = -order;
			if (order < 0)
				best = (long)i;
		}
	}
	return best;
}

/* --- requests --- */

static void
fill(struct wb_buffer *out, const struct test_key *key)
{
	if (key != NULL)
		CHECK(wb_buffer_append(out, key->key.data, key->key.length) == 0);
}

static struct wb_idb_request *
make_request(const struct query *query)
{
	struct wb_idb_request *request;

	request = wb_idb_request_new(query->kind);
	CHECK(request != NULL);
	if (request == NULL)
		return NULL;
	request->store = 1;
	request->index = (uint32_t)query->index;
	request->direction = query->direction;
	request->keys_only = query->keys_only;
	request->count = query->count;
	request->lower_including = query->lower_including;
	request->upper_including = query->upper_including;
	fill(&request->lower, query->lower);
	fill(&request->upper, query->upper);
	fill(&request->at, query->at);
	fill(&request->at_primary, query->at_primary);
	fill(&request->target, query->target);
	fill(&request->target_primary, query->target_primary);
	return request;
}

static int
buffer_is(const struct wb_buffer *buffer, const struct wb_buffer *expected)
{
	if (buffer->length != expected->length)
		return 0;
	return buffer->length == 0 || memcmp(buffer->data, expected->data, buffer->length) == 0;
}

/* One record of an answer is the entry's. */
static int
record_is(const struct wb_idb_record *record, const struct entry *entry, int keys_only)
{
	static const struct wb_buffer empty;
	const struct wb_buffer *shown_key;
	const struct wb_buffer *shown_primary;
	int minus;
	int ok;

	minus = entry->key->original.length != 0 || (entry->primary != NULL && entry->primary->original.length != 0);
	shown_key = &empty;
	shown_primary = &empty;
	if (minus) {
		shown_key = entry->key->original.length != 0 ? &entry->key->original : &entry->key->key;
		if (entry->primary != NULL)
			shown_primary = entry->primary->original.length != 0 ? &entry->primary->original : &entry->primary->key;
	}
	ok = buffer_is(&record->key, &entry->key->key);
	ok = ok && buffer_is(&record->primary, entry->primary != NULL ? &entry->primary->key : &empty);
	ok = ok && buffer_is(&record->shown_key, shown_key);
	ok = ok && buffer_is(&record->shown_primary, shown_primary);
	ok = ok && buffer_is(&record->value, keys_only ? &empty : &values[entry->slot]);
	return ok && record->inject == 0;
}

static size_t
answer_bytes(const struct wb_idb_answer *answer)
{
	const struct wb_idb_record *record;
	size_t bytes;
	size_t i;

	bytes = 0;
	for (i = 0; i < answer->records.count; i++) {
		record = wb_vector_at(&answer->records, i);
		bytes += record->key.length + record->primary.length + record->shown_key.length + record->shown_primary.length + record->value.length;
	}
	return bytes;
}

/* Runs a request and gives the answer; the result goes to *result. */
static struct wb_idb_answer *
run(struct wb_idb_transaction *transaction, const struct query *query, enum wb_idb_result *result)
{
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;

	request = make_request(query);
	answer = wb_idb_answer_new(WB_IDB_ANSWER_RESULT);
	CHECK(answer != NULL);
	*result = wb_idb_request_read(transaction, request, answer);
	CHECK(answer->bytes == answer_bytes(answer));
	wb_idb_request_free(request);
	return answer;
}

/* The answer of a query is what the table says. */
static void
check_query(struct wb_idb_transaction *transaction, const struct query *query)
{
	static long chosen[ENTRIES_MAX];
	const struct entry *list;
	const struct test_key *at_key;
	const struct test_key *at_primary;
	struct wb_idb_answer *answer;
	enum wb_idb_result result;
	size_t expected;
	size_t i;
	long next;
	uint64_t count;
	int direction;
	uint32_t most;
	uint32_t step;

	list = entries[query->index];
	expected = 0;
	count = 0;
	direction = query->direction;
	if (query->kind == WB_IDB_REQUEST_COUNT) {
		for (i = 0; i < entry_count[query->index]; i++)
			count += (uint64_t)in_range(query, list[i].key);
	} else if (query->kind == WB_IDB_REQUEST_CURSOR) {
		at_key = query->at;
		at_primary = query->at_primary;
		next = -1;
		for (step = 0; step < query->count; step++) {
			next = expected_step(query, direction, at_key, at_primary, step == 0);
			if (next < 0)
				break;
			at_key = list[next].key;
			at_primary = list[next].primary;
		}
		if (next >= 0)
			chosen[expected++] = next;
	} else {
		most = query->kind == WB_IDB_REQUEST_GET ? 1U : query->count;
		if (query->kind == WB_IDB_REQUEST_GET)
			direction = WB_IDB_NEXT;
		at_key = NULL;
		at_primary = NULL;
		while (most == 0 || expected < most) {
			next = expected_step(query, direction, at_key, at_primary, 0);
			if (next < 0)
				break;
			chosen[expected++] = next;
			at_key = list[next].key;
			at_primary = list[next].primary;
		}
	}

	answer = run(transaction, query, &result);
	CHECK(result == WB_IDB_OK);
	if (query->kind == WB_IDB_REQUEST_COUNT) {
		CHECK(answer->count == count);
		CHECK(answer->records.count == 0);
	} else {
		CHECK(answer->records.count == expected);
		for (i = 0; i < expected && i < answer->records.count; i++)
			CHECK(record_is(wb_vector_at(&answer->records, i), &list[chosen[i]], query->keys_only));
	}
	wb_idb_answer_free(answer);
}

/* A key to bound or place a request with: of the tree's pool or primary keys. */
static const struct test_key *
random_key(int index)
{
	if (index == 1)
		return &pool_a[pick(POOL_A + EXTRA_A)];
	if (index == 2)
		return &pool_m[pick(POOL_M + EXTRA_M)];
	return &primary_keys[pick(SLOTS)];
}

static void
random_range(struct query *query)
{
	uint32_t shape;

	shape = pick(5U);
	if (shape == 1U || shape == 3U || shape == 4U)
		query->lower = random_key(query->index);
	if (shape == 2U || shape == 3U || shape == 4U)
		query->upper = random_key(query->index);
	query->lower_including = (int)pick(2U);
	query->upper_including = (int)pick(2U);
	if (shape == 4U)
		query->upper = query->lower;
}

static void
random_query(struct query *query)
{
	static const int kinds[4] = { WB_IDB_REQUEST_GET, WB_IDB_REQUEST_GET_ALL, WB_IDB_REQUEST_COUNT, WB_IDB_REQUEST_CURSOR };
	const struct entry *entry;
	uint32_t choice;

	memset(query, 0, sizeof(*query));
	choice = pick(100U);
	query->kind = kinds[choice < 10U ? 0 : choice < 35U ? 1 : choice < 45U ? 2 : 3];
	query->index = (int)pick(3U);
	query->direction = (int)pick(4U);
	query->keys_only = (int)pick(2U);
	random_range(query);
	if (query->kind == WB_IDB_REQUEST_GET_ALL) {
		query->count = 1U + pick(20U);
		if (pick(100U) == 0)
			query->count = 0;
		return;
	}
	if (query->kind != WB_IDB_REQUEST_CURSOR)
		return;
	query->count = pick(3U) == 0 ? 1U + pick(4U) : 1U;

	/* A position on a record, or on a key no record need have. */
	if (pick(10U) < 7U) {
		if (pick(10U) < 8U && entry_count[query->index] != 0) {
			entry = &entries[query->index][pick((uint32_t)entry_count[query->index])];
			query->at = entry->key;
			query->at_primary = entry->primary;
		} else {
			query->at = random_key(query->index);
			query->at_primary = query->index != 0 ? &primary_keys[pick(SLOTS)] : NULL;
		}
	}
	if (pick(10U) < 3U) {
		query->count = 1;
		query->target = random_key(query->index);
		if (query->index != 0 && unique_of(query->direction) == 0 && pick(2U) == 0) {
			query->target_primary = &primary_keys[pick(SLOTS)];
			if (entry_count[query->index] != 0 && pick(2U) == 0) {
				entry = &entries[query->index][pick((uint32_t)entry_count[query->index])];
				query->target = entry->key;
				query->target_primary = entry->primary;
			}
		}
	}
}

/* --- the tests --- */

/* 1: random requests over the three layers. */
static void
test_random_requests(struct wb_idb_transaction *transaction)
{
	struct query query;
	unsigned failed;
	unsigned i;

	failed = test_failures;
	for (i = 0; i < REQUESTS; i++) {
		random_query(&query);
		check_query(transaction, &query);
		if (test_failures != failed) {
			printf("random requests failed at %u: kind %d index %d direction %d count %u\n", i, query.kind, query.index, query.direction, query.count);
			return;
		}
	}
}

/* 2: a cursor stepped one at a time gives the records of getAll in the same direction. */
static void
test_cursor_and_get_all(struct wb_idb_transaction *transaction)
{
	struct wb_idb_answer *all;
	struct wb_idb_answer *step;
	const struct wb_idb_record *record;
	const struct wb_idb_record *stepped;
	struct test_key at;
	struct test_key at_primary;
	struct query query;
	struct query cursor;
	enum wb_idb_result result;
	size_t n;
	int direction;
	int index;
	int shape;

	for (direction = 0; direction < 4; direction++) {
		for (index = 0; index < 3; index++) {
			for (shape = 0; shape < 4; shape++) {
				memset(&query, 0, sizeof(query));
				query.kind = WB_IDB_REQUEST_GET_ALL;
				query.index = index;
				query.direction = direction;
				query.keys_only = 1;
				if (shape == 1 || shape == 3)
					query.lower = index == 0 ? &primary_keys[100] : index == 1 ? &pool_a[1] : &pool_m[1];
				if (shape == 2 || shape == 3)
					query.upper = index == 0 ? &primary_keys[900] : index == 1 ? &pool_a[5] : &pool_m[4];
				query.lower_including = 1;
				check_query(transaction, &query);
				all = run(transaction, &query, &result);
				CHECK(result == WB_IDB_OK);
				CHECK(all->records.count != 0);
				cursor = query;
				cursor.kind = WB_IDB_REQUEST_CURSOR;
				cursor.count = 1;
				wb_buffer_init(&at.key);
				wb_buffer_init(&at_primary.key);
				for (n = 0; ; n++) {
					step = run(transaction, &cursor, &result);
					CHECK(result == WB_IDB_OK);
					if (step->records.count == 0) {
						wb_idb_answer_free(step);
						break;
					}
					stepped = wb_vector_at(&step->records, 0);
					CHECK(n < all->records.count);
					if (n >= all->records.count) {
						wb_idb_answer_free(step);
						break;
					}
					record = wb_vector_at(&all->records, n);
					CHECK(buffer_is(&stepped->key, &record->key));
					CHECK(buffer_is(&stepped->primary, &record->primary));
					at.key.length = 0;
					at_primary.key.length = 0;
					CHECK(wb_buffer_append(&at.key, stepped->key.data, stepped->key.length) == 0);
					if (stepped->primary.length != 0)
						CHECK(wb_buffer_append(&at_primary.key, stepped->primary.data, stepped->primary.length) == 0);
					cursor.at = &at;
					cursor.at_primary = stepped->primary.length != 0 ? &at_primary : NULL;
					wb_idb_answer_free(step);
				}
				CHECK(n == all->records.count);
				wb_buffer_release(&at.key);
				wb_buffer_release(&at_primary.key);
				wb_idb_answer_free(all);
			}
		}
	}
}

/* The primary key of the record one step of a cursor comes to, as a slot; -1 for none. */
static long
step_slot(struct wb_idb_transaction *transaction, const struct query *query)
{
	struct wb_idb_answer *answer;
	const struct wb_idb_record *record;
	const struct wb_buffer *primary;
	enum wb_idb_result result;
	long slot;
	unsigned i;

	answer = run(transaction, query, &result);
	CHECK(result == WB_IDB_OK);
	slot = -1;
	if (answer->records.count != 0) {
		record = wb_vector_at(&answer->records, 0);
		primary = query->index != 0 ? &record->primary : &record->key;
		for (i = 0; i < SLOTS; i++) {
			if (buffer_is(primary, &primary_keys[i].key))
				slot = (long)i;
		}
	}
	wb_idb_answer_free(answer);
	return slot;
}

/* 3: a record gone from under the cursor and records put around it are seen as they are. */
static void
test_position(void)
{
	static const int directions[2] = { WB_IDB_NEXT, WB_IDB_PREV };
	struct wb_idb_transaction *transaction;
	struct record record;
	struct bench bench;
	struct query query;
	unsigned i;
	int back;
	int n;

	for (n = 0; n < 2; n++) {
		back = directions[n] == WB_IDB_PREV;
		memset(model, 0, sizeof(model));
		bench_start(&bench, 1);
		CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
		memset(&record, 0, sizeof(record));
		record.present = 1;
		record.a = 1;
		record.m_count = -1;
		for (i = 10; i <= 90; i += 10)
			put_slot(transaction, i, &record);
		commit_wait(&bench, transaction);
		checkpoint_now(&bench);
		CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);

		/* Index "a" holds nine records of the key 1; the cursor is on the one of slot 50. */
		memset(&query, 0, sizeof(query));
		query.kind = WB_IDB_REQUEST_CURSOR;
		query.index = 1;
		query.direction = directions[n];
		query.count = 1;
		query.at = &pool_a[1];
		query.at_primary = &primary_keys[50];
		CHECK(step_slot(transaction, &query) == (back ? 40 : 60));
		delete_slot(transaction, 50);
		CHECK(step_slot(transaction, &query) == (back ? 40 : 60));
		delete_slot(transaction, back ? 40 : 60);
		CHECK(step_slot(transaction, &query) == (back ? 30 : 70));
		put_slot(transaction, back ? 45 : 55, &record);
		CHECK(step_slot(transaction, &query) == (back ? 45 : 55));
		put_slot(transaction, back ? 55 : 45, &record);
		CHECK(step_slot(transaction, &query) == (back ? 45 : 55));
		query.count = 2;
		CHECK(step_slot(transaction, &query) == (back ? 30 : 70));
		query.count = 100;
		CHECK(step_slot(transaction, &query) == -1);

		/*
		 * The same over the store, which holds 10, 20, 30, then 40 or
		 * 60 (the other one deleted above) and the records put since.
		 */
		query.index = 0;
		query.count = 1;
		query.at = &primary_keys[30];
		query.at_primary = NULL;
		CHECK(step_slot(transaction, &query) == (back ? 20 : 40));
		delete_slot(transaction, back ? 20 : 40);
		CHECK(step_slot(transaction, &query) == (back ? 10 : 45));
		wb_idb_transaction_abort(transaction);
		bench_stop(&bench);
	}
}

/* 4: a range of one index key holds its records only, though longer keys start the same. */
static void
test_key_ranges(void)
{
	struct wb_idb_transaction *transaction;
	struct record record;
	struct bench bench;
	struct query query;
	struct wb_idb_answer *answer;
	enum wb_idb_result result;
	unsigned i;
	int direction;
	int k;
	int lower;
	int upper;

	memset(model, 0, sizeof(model));
	bench_start(&bench, 1);
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	for (i = 1; i <= 60; i++) {
		memset(&record, 0, sizeof(record));
		record.present = 1;
		record.a = (int)(i % POOL_A);
		record.m_count = -1;
		put_slot(transaction, i, &record);
		if (i == 30) {
			commit_wait(&bench, transaction);
			checkpoint_now(&bench);
			CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
		}
	}
	build_table();

	/* "x" holds the records 4, 15, 26, 37, 48 and 59, and none of "xa" or "xab". */
	memset(&query, 0, sizeof(query));
	query.kind = WB_IDB_REQUEST_COUNT;
	query.index = 1;
	query.lower = &pool_a[4];
	query.upper = &pool_a[4];
	query.lower_including = 1;
	query.upper_including = 1;
	answer = run(transaction, &query, &result);
	CHECK(result == WB_IDB_OK);
	CHECK(answer->count == 6);
	wb_idb_answer_free(answer);

	for (k = 0; k < (int)(POOL_A + EXTRA_A); k++) {
		for (lower = 0; lower < 3; lower++) {
			for (upper = 0; upper < 3; upper++) {
				for (direction = 0; direction < 4; direction++) {
					memset(&query, 0, sizeof(query));
					query.kind = WB_IDB_REQUEST_GET_ALL;
					query.index = 1;
					query.direction = direction;
					query.keys_only = 1;
					if (lower != 0)
						query.lower = &pool_a[k];
					if (upper != 0)
						query.upper = &pool_a[k];
					query.lower_including = lower == 1;
					query.upper_including = upper == 1;
					check_query(transaction, &query);
					query.kind = WB_IDB_REQUEST_COUNT;
					check_query(transaction, &query);
					query.kind = WB_IDB_REQUEST_GET;
					check_query(transaction, &query);
				}
			}
		}
	}
	wb_idb_transaction_abort(transaction);
	bench_stop(&bench);
}

/* 5: a value in V records that cannot be read or is damaged fails only its own reads. */
static void
test_value_faults(void)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_seen seen;
	struct wb_idb_tree tree;
	struct wb_idb_answer *answer;
	struct record record;
	struct bench bench;
	struct query query;
	enum wb_idb_result result;
	unsigned char *saved;
	unsigned char *garbage;
	size_t length;
	char name[WB_IDB_NAME_MAX];
	int present;
	int found;

	memset(model, 0, sizeof(model));
	bench_start(&bench, 1);
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	memset(&record, 0, sizeof(record));
	record.present = 1;
	record.a = 1;
	record.m_count = -1;
	record.pad = 100U * 1024U;
	put_slot(transaction, 1, &record);
	record.pad = 10;
	put_slot(transaction, 2, &record);
	commit_wait(&bench, transaction);
	checkpoint_now(&bench);
	build_table();

	/* The name of the V record of the large value. */
	wb_idb_database_tree(bench.database, NULL, 1, WB_IDB_TREE_DATA, 0, &tree);
	memset(&seen, 0, sizeof(seen));
	present = 0;
	CHECK(wb_idb_tree_find(&tree, primary_keys[1].key.data, primary_keys[1].key.length, &seen, &present) == WB_IDB_OK);
	CHECK(present == 1 && seen.outside == 1);
	snprintf(name, sizeof(name), "e%s%llx-0", bench.database->leaf_prefix + 1, (unsigned long long)seen.value_number);
	wb_idb_seen_release(&seen);
	saved = NULL;
	length = 0;
	found = 0;
	CHECK(wb_crash_store_get(bench.rig.store, BROWSER_STORAGE_INDEXED, name, &saved, &length, &found) == 0);
	CHECK(found == 1);

	CHECK(wb_idb_transaction_open(bench.database, 0, &transaction) == WB_IDB_OK);
	memset(&query, 0, sizeof(query));
	query.kind = WB_IDB_REQUEST_GET_ALL;
	query.index = 1;
	check_query(transaction, &query);

	/* A read error. */
	CHECK(wb_crash_store_read_fault(bench.rig.store, name, EIO, 1000) == 0);
	answer = run(transaction, &query, &result);
	CHECK(result == WB_IDB_UNREADABLE);
	CHECK(answer->records.count == 0 && answer->bytes == 0);
	wb_idb_answer_free(answer);
	query.keys_only = 1;
	check_query(transaction, &query);
	query.keys_only = 0;
	query.lower = &pool_a[1];
	query.kind = WB_IDB_REQUEST_COUNT;
	check_query(transaction, &query);
	query.lower = NULL;

	/* It reads again once the disk does. */
	wb_crash_store_read_faults_clear(bench.rig.store);
	rig_advance(&bench.rig, 3000);
	query.kind = WB_IDB_REQUEST_GET_ALL;
	check_query(transaction, &query);

	/* Damage. */
	garbage = malloc(length);
	CHECK(garbage != NULL);
	memcpy(garbage, saved, length);
	garbage[length / 2] ^= 0x55;
	CHECK(wb_crash_store_put(bench.rig.store, BROWSER_STORAGE_INDEXED, name, garbage, length) == 0);
	answer = run(transaction, &query, &result);
	CHECK(result == WB_IDB_UNREADABLE);
	CHECK(answer->records.count == 0 && answer->bytes == 0);
	wb_idb_answer_free(answer);

	/* The other value is read, and the whole value once repaired. */
	query.kind = WB_IDB_REQUEST_GET;
	query.index = 0;
	query.lower = &primary_keys[2];
	query.upper = &primary_keys[2];
	query.lower_including = 1;
	query.upper_including = 1;
	check_query(transaction, &query);
	CHECK(wb_crash_store_put(bench.rig.store, BROWSER_STORAGE_INDEXED, name, saved, length) == 0);
	rig_advance(&bench.rig, 60000);
	query.lower = &primary_keys[1];
	query.upper = &primary_keys[1];
	check_query(transaction, &query);

	free(garbage);
	free(saved);
	wb_idb_transaction_abort(transaction);
	bench_stop(&bench);
}

/* 6: an answer of 255 MiB of values is given; one of 257 MiB is refused whole. */
static void
test_answer_limit(void)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_answer *answer;
	struct record record;
	struct bench bench;
	struct query query;
	enum wb_idb_result result;
	unsigned i;

	memset(model, 0, sizeof(model));
	bench_start(&bench, 0);
	memset(&record, 0, sizeof(record));
	record.present = 1;
	record.a = -1;
	record.m_count = -1;
	record.pad = 85U * 1024U * 1024U;
	for (i = 1; i <= 3; i++) {
		CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
		put_slot(transaction, i, &record);
		commit_wait(&bench, transaction);
	}
	CHECK(wb_idb_transaction_open(bench.database, 0, &transaction) == WB_IDB_OK);
	memset(&query, 0, sizeof(query));
	query.kind = WB_IDB_REQUEST_GET_ALL;
	answer = run(transaction, &query, &result);
	CHECK(result == WB_IDB_OK);
	CHECK(answer->records.count == 3);
	CHECK(answer->bytes > 255UL * 1024UL * 1024UL && answer->bytes <= WB_IDB_READ_BYTES_MAX);
	printf("answer of three values: %zu bytes, given\n", answer->bytes);
	wb_idb_answer_free(answer);
	wb_idb_transaction_abort(transaction);

	record.pad = 2U * 1024U * 1024U;
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	put_slot(transaction, 4, &record);
	commit_wait(&bench, transaction);
	CHECK(wb_idb_transaction_open(bench.database, 0, &transaction) == WB_IDB_OK);
	answer = run(transaction, &query, &result);
	CHECK(result == WB_IDB_FAILED);
	CHECK(answer->records.count == 0 && answer->bytes == 0);
	CHECK(wb_idb_failure_of(result) == WB_IDB_FAILURE_UNKNOWN);
	printf("answer of four values, 257 MiB: refused\n");
	wb_idb_answer_free(answer);
	wb_idb_transaction_abort(transaction);
	bench_stop(&bench);
}

/* Arguments a request cannot have are refused. */
static void
test_refusals(struct wb_idb_transaction *transaction)
{
	struct wb_idb_answer *answer;
	struct query query;
	enum wb_idb_result result;

	memset(&query, 0, sizeof(query));
	query.kind = WB_IDB_REQUEST_PUT;
	answer = run(transaction, &query, &result);
	CHECK(result == WB_IDB_FAILED && answer->records.count == 0);
	wb_idb_answer_free(answer);
	query.kind = WB_IDB_REQUEST_CURSOR;
	answer = run(transaction, &query, &result);
	CHECK(result == WB_IDB_FAILED);
	wb_idb_answer_free(answer);
	query.kind = WB_IDB_REQUEST_GET_ALL;
	query.direction = 4;
	answer = run(transaction, &query, &result);
	CHECK(result == WB_IDB_FAILED);
	wb_idb_answer_free(answer);
	CHECK(wb_idb_request_read(NULL, NULL, NULL) == WB_IDB_FAILED);
}

#ifdef INDEXED_TEST_ALLOC_HOOK
static int alloc_take(void);
static void alloc_note(void *ptr);
static void alloc_forget(void *ptr);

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
alloc_arm(size_t fail_at)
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

/*
 * 6: each request with its N-th allocation failing gives no record and its
 * count of bytes back, and leaks nothing.  The leaf cache is new each time, so
 * the leaves are read again.
 */
static void
test_alloc_failures(void)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_answer *answer;
	struct wb_idb_leaf_cache *kept;
	struct record record;
	struct bench bench;
	struct query queries[4];
	struct wb_idb_request *request;
	enum wb_idb_result result;
	size_t fail_at;
	size_t live;
	size_t calls;
	unsigned q;
	unsigned i;

	memset(model, 0, sizeof(model));
	bench_start(&bench, 1);
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	for (i = 1; i <= 40; i++) {
		memset(&record, 0, sizeof(record));
		record.present = 1;
		record.a = (int)(i % POOL_A);
		record.m_count = -1;
		record.pad = i == 7 ? 40U * 1024U : 10U;
		put_slot(transaction, i, &record);
	}
	commit_wait(&bench, transaction);
	checkpoint_now(&bench);
	CHECK(wb_idb_transaction_open(bench.database, 1, &transaction) == WB_IDB_OK);
	record.pad = 20;
	put_slot(transaction, 41, &record);
	build_table();

	memset(queries, 0, sizeof(queries));
	queries[0].kind = WB_IDB_REQUEST_GET_ALL;
	queries[0].index = 1;
	queries[1].kind = WB_IDB_REQUEST_CURSOR;
	queries[1].index = 1;
	queries[1].direction = WB_IDB_PREV_UNIQUE;
	queries[1].count = 1;
	queries[1].target = &pool_a[5];
	queries[2].kind = WB_IDB_REQUEST_COUNT;
	queries[2].index = 1;
	queries[2].lower = &pool_a[1];
	queries[2].lower_including = 0;
	queries[2].upper = &pool_a[5];
	queries[2].upper_including = 1;
	queries[3].kind = WB_IDB_REQUEST_GET;
	queries[3].lower = &primary_keys[7];
	queries[3].lower_including = 1;

	kept = bench.database->cache;
	for (q = 0; q < 4U; q++) {
		for (fail_at = 1; ; fail_at++) {
			live = alloc_live_now();
			CHECK(wb_idb_leaf_cache_open(bench.rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench.database->cache) == WB_IDB_OK);
			request = make_request(&queries[q]);
			answer = wb_idb_answer_new(WB_IDB_ANSWER_RESULT);
			CHECK(answer != NULL);
			alloc_arm(fail_at);
			result = wb_idb_request_read(transaction, request, answer);
			calls = alloc_disarm();
			if (result != WB_IDB_OK) {
				CHECK(result == WB_IDB_NO_MEMORY || result == WB_IDB_UNREADABLE);
				CHECK(answer->records.count == 0 && answer->bytes == 0);
			}
			CHECK(answer->bytes == answer_bytes(answer));
			wb_idb_answer_free(answer);
			wb_idb_request_free(request);
			wb_idb_leaf_cache_close(bench.database->cache);
			bench.database->cache = kept;
			rig_advance(&bench.rig, 60000);
			CHECK(alloc_live_now() == live);
			if (calls < fail_at || test_failures != 0)
				break;
		}
		printf("request %u: %zu allocation points\n", q, fail_at - 1U);
		check_query(transaction, &queries[q]);
		if (test_failures != 0)
			break;
	}
	wb_idb_transaction_abort(transaction);
	bench_stop(&bench);
}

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
alloc_note(void *ptr)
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
alloc_forget(void *ptr)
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

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
void __wrap_free(void *ptr);

void *
__wrap_malloc(size_t size)
{
	void *ptr;

	if (alloc_take() != 0)
		return NULL;
	ptr = __real_malloc(size);
	alloc_note(ptr);
	return ptr;
}

void *
__wrap_calloc(size_t nmemb, size_t size)
{
	void *ptr;

	if (alloc_take() != 0)
		return NULL;
	ptr = __real_calloc(nmemb, size);
	alloc_note(ptr);
	return ptr;
}

void *
__wrap_realloc(void *ptr, size_t size)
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
__wrap_free(void *ptr)
{
	alloc_forget(ptr);
	__real_free(ptr);
}
#endif

int
main(void)
{
#ifndef INDEXED_TEST_ALLOC_HOOK
	struct wb_idb_transaction *transaction;
	struct bench bench;
	unsigned i;
	size_t leaves;
	const struct wb_idb_manifest_store *store;
#endif

	setvbuf(stdout, NULL, _IOLBF, 0);

	/* The queue's thread is made through the POSIX table. */
	if (browser_threads_set(browser_threads_posix()) != 0) {
		printf("FAIL setup: browser_threads_set\n");
		return 1;
	}
	wb_buffer_init(&test_site);
	CHECK(wb_buffer_append(&test_site, TEST_SITE, strlen(TEST_SITE)) == 0);
	units_of(&test_title, "db");
	make_keys();

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_alloc_failures();
#else
	transaction = build_state(&bench, 1);
	build_table();
	store = wb_idb_manifest_find_store(&bench.database->manifest, 1);
	leaves = store->data.leaves.count;
	printf("records %zu, index entries %zu and %zu, data leaves %zu\n", entry_count[0], entry_count[1], entry_count[2], leaves);
	CHECK(leaves > 1);
	test_random_requests(transaction);
	printf("random requests done, %u checks, %u failures\n", test_checks, test_failures);
	test_cursor_and_get_all(transaction);
	printf("cursor and getAll done, %u failures\n", test_failures);
	test_refusals(transaction);
	wb_idb_transaction_abort(transaction);
	bench_stop(&bench);
	test_position();
	printf("positions done, %u failures\n", test_failures);
	test_key_ranges();
	printf("key ranges done, %u failures\n", test_failures);
	test_value_faults();
	printf("value faults done, %u failures\n", test_failures);
	test_answer_limit();
	printf("answer limit done, %u failures\n", test_failures);
	for (i = 0; i < SLOTS; i++)
		wb_buffer_release(&values[i]);
#endif

	printf("%u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0)
		return 1;
	printf("PASS\n");
	return 0;
}
