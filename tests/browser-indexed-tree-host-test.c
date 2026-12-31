/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/indexed-tree: the layers of changes, the leaf cache and
 * the reads, over leaves written to the crash store through the real queue
 * (tests/browser-indexed-rig.h).
 *
 * Built three times by tests/browser-indexed-tree-host-test.sh: with ASan and
 * UBSan; with INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (no allocation
 * in a merge, and every N-th allocation of the engine's thread failing); and
 * plain with INDEXED_TEST_TIMING (a walk of 100,000 items each way).
 *
 * The expected answers come from arrays the test keeps itself, one for what
 * each layer sees, not from the code under test.
 */

#define _GNU_SOURCE

#include "tests/browser-indexed-rig.h"
#include "tests/browser-storage-crash.h"

#include "base/base.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-io.h"
#include "storage/indexed-key.h"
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
#include <time.h>

/* One mebibyte. */
#define MIB		(1024UL * 1024UL)

/* The prefix of the leaves of one database (H aa, K bb, database 1). */
#define PREFIX		"d-00000000000000aa-00000000000000bb-1-"

/* The keys a random bench uses are the numbers 2k, k below UNIVERSE; odd numbers are never there. */
#define UNIVERSE	200U
#define PROBES		(2U * UNIVERSE + 1U)

/* The most leaves a random bench writes. */
#define LEAVES_MAX	30U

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

/* The bench: a rig, the leaves of one tree and a cache over them. */
struct bench {
	struct rig rig;
	struct wb_idb_manifest_tree leaves;
	struct wb_idb_leaf_cache *cache;
	uint64_t next_number;
	size_t largest;
};

/* What one view of the random bench holds of the universe. */
struct view {
	unsigned char present[UNIVERSE];
	uint32_t value[UNIVERSE];
};

static unsigned test_checks;
static unsigned test_failures;
static uint64_t test_random;
static struct wb_buffer test_keys[PROBES];

#define CHECK(condition) test_check((condition), #condition, __LINE__)

static void test_check(int ok, const char *what, unsigned line);
static uint32_t test_rand(uint32_t below);
static void make_key(struct wb_buffer *out, double number);
static uint64_t test_fnv(const unsigned char *bytes, size_t length);
static size_t fill_payload(unsigned char *out, uint32_t value, size_t pad);
static void bench_open(struct bench *bench, size_t limit);
static void bench_close(struct bench *bench);
static void bench_leaf_name(char *name, size_t size, uint64_t number);
static int bench_add_record(struct bench *bench, const struct wb_buffer *record, uint64_t number, uint64_t items, const struct wb_buffer *from, int write);
static void bench_add_leaf(struct bench *bench, const struct wb_idb_leaf_item *items, size_t count, uint32_t store);
static void bench_tree(struct bench *bench, struct wb_idb_tree *tree);
#ifndef INDEXED_TEST_TIMING
static void write_value(struct bench *bench, uint64_t number, const unsigned char *value, size_t length);
static void random_bench(struct bench *bench, struct view *base, size_t pad);
static void check_find(const struct wb_idb_tree *tree, const struct view *view, uint32_t probe, size_t pad);
static void check_step(const struct wb_idb_tree *tree, const struct view *view, size_t pad);
static void check_count(const struct wb_idb_tree *tree, const struct view *view);
static void check_range(const struct wb_idb_tree *tree, const struct view *view);
static void check_layers_from(struct wb_idb_layer *const *layers, size_t count);
static void check_seen(const struct wb_idb_seen *seen, uint32_t k, uint32_t value, size_t pad);
static void random_change(struct wb_idb_layer *layer, struct view *top, const struct view *below, int put, size_t pad);
static void random_scenario(unsigned operations, size_t limit, size_t pad);
#endif
#if !defined(INDEXED_TEST_ALLOC_HOOK) && !defined(INDEXED_TEST_TIMING)
static void test_random_reads(void);
static void test_small_cache(void);
static void test_fields(void);
static void one_leaf(struct bench *bench, uint32_t store);
static enum wb_idb_result find_one(struct bench *bench, uint32_t store, int *present);
static void test_leaf_answers(void);
static void test_values(void);
#endif
#ifdef INDEXED_TEST_TIMING
static double elapsed(const struct timespec *from);
static void test_walk_time(void);
#endif
#ifdef INDEXED_TEST_ALLOC_HOOK
static int alloc_take(void);
static void alloc_note(void *ptr);
static void alloc_forget(void *ptr);
static size_t alloc_live_now(void);
static void alloc_arm(size_t fail_at);
static size_t alloc_disarm(void);
static void test_merge_allocations(void);
static int scenario_result(enum wb_idb_result result);
static void alloc_scenario(size_t fail_at, int *fired);
static void test_alloc_failures(void);
#endif

/*
 * Runs the tests of the build.
 */
int
main(void)
{
	double number;
	uint32_t i;
	int error;

	/* The queue's thread is made through the POSIX table. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}

	/* The keys of every probe, the numbers 0, 1, 2 ... */
	test_random = UINT64_C(0x123456789abcdef1);
	for (i = 0; i < PROBES; i++) {
		number = (double)i;
		make_key(&test_keys[i], number);
	}

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_merge_allocations();
	test_alloc_failures();
#elif defined(INDEXED_TEST_TIMING)
	test_walk_time();
#else
	/* The random comparison, the small cache and the rows of the tables. */
	test_random_reads();
	test_small_cache();
	test_fields();
	test_leaf_answers();
	test_values();
#endif

	/* Frees the keys. */
	for (i = 0; i < PROBES; i++)
		wb_buffer_release(&test_keys[i]);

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
	if (test_failures <= 20)
		printf("FAIL line %u: %s\n", line, what);
}

/* Gives a number below below, the same sequence every run. */
static uint32_t
test_rand(
	uint32_t below)
{
	/* xorshift64. */
	test_random ^= test_random << 13;
	test_random ^= test_random >> 7;
	test_random ^= test_random << 17;
	return (uint32_t)(test_random % below);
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

/* Fills the payload of a value: its number, then pad bytes and a few more that vary. */
static size_t
fill_payload(
	unsigned char *out,
	uint32_t value,
	size_t pad)
{
	size_t length;

	length = 4U + pad + value % 7U;
	out[0] = (unsigned char)value;
	out[1] = (unsigned char)(value >> 8);
	out[2] = (unsigned char)(value >> 16);
	out[3] = (unsigned char)(value >> 24);
	memset(out + 4, (int)(value & 0xffU), length - 4U);
	return length;
}

/* Makes a rig, an empty tree and a cache of the limit. */
static void
bench_open(
	struct bench *bench,
	size_t limit)
{
	memset(bench, 0, sizeof(*bench));
	CHECK(rig_open(&bench->rig) == 0);
	CHECK(wb_idb_io_ready(bench->rig.io) == WB_IDB_OK);
	wb_vector_init(&bench->leaves.leaves, sizeof(struct wb_idb_manifest_leaf));
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, limit, &bench->cache) == WB_IDB_OK);
	bench->next_number = 1;
}

/* Frees the bench. */
static void
bench_close(
	struct bench *bench)
{
	struct wb_idb_manifest_leaf *leaf;
	size_t i;

	wb_idb_leaf_cache_close(bench->cache);
	for (i = 0; i < bench->leaves.leaves.count; i++) {
		leaf = wb_vector_at(&bench->leaves.leaves, i);
		wb_buffer_release(&leaf->from);
	}

	wb_vector_release(&bench->leaves.leaves);
	rig_close(&bench->rig);
}

/* The name of the leaf of a number. */
static void
bench_leaf_name(
	char *name,
	size_t size,
	uint64_t number)
{
	snprintf(name, size, "%s%llx", PREFIX, (unsigned long long)number);
}

/* Lists a leaf record in the tree and, with write, puts it on the disk. */
static int
bench_add_record(
	struct bench *bench,
	const struct wb_buffer *record,
	uint64_t number,
	uint64_t items,
	const struct wb_buffer *from,
	int write)
{
	struct wb_idb_manifest_leaf leaf;
	char name[WB_IDB_NAME_MAX];
	int error;

	/* What the manifest says of it. */
	memset(&leaf, 0, sizeof(leaf));
	leaf.number = number;
	leaf.length = record->length;
	leaf.items = items;
	CHECK(wb_idb_record_checksum(record->data, record->length, &leaf.checksum) == 0);
	wb_buffer_init(&leaf.from);
	if (from != NULL && from->length != 0)
		CHECK(wb_buffer_append(&leaf.from, from->data, from->length) == 0);
	error = wb_vector_push(&bench->leaves.leaves, &leaf);
	CHECK(error == 0);

	/* The record itself. */
	if (write != 0) {
		bench_leaf_name(name, sizeof(name), number);
		CHECK(wb_idb_io_write_now(bench->rig.io, name, record->data, record->length) == WB_IDB_OK);
	}

	if (record->length > bench->largest)
		bench->largest = record->length;
	return error;
}

/* Writes a leaf of the items of store (tree data) after the ones there, with its separator. */
static void
bench_add_leaf(
	struct bench *bench,
	const struct wb_idb_leaf_item *items,
	size_t count,
	uint32_t store)
{
	struct wb_idb_leaf_writer writer;
	struct wb_idb_leaf_id id;
	struct wb_buffer record;
	struct wb_buffer from;
	static struct wb_buffer last;
	size_t i;

	/* The record. */
	wb_buffer_init(&record);
	wb_buffer_init(&from);
	id.store = store;
	id.tree = WB_IDB_TREE_DATA;
	id.index = 0;
	id.number = bench->next_number++;
	CHECK(wb_idb_leaf_begin(&writer, &record, &id) == 0);
	for (i = 0; i < count; i++)
		CHECK(wb_idb_leaf_put(&writer, &items[i]) == 0);
	CHECK(wb_idb_leaf_end(&writer) == 0);
	wb_idb_leaf_writer_release(&writer);

	/* Its separator: empty for the first leaf. */
	if (bench->leaves.leaves.count != 0)
		CHECK(wb_idb_key_separator(last.data, last.length, items[0].key, items[0].key_length, &from) == 0);
	bench_add_record(bench, &record, id.number, count, &from, 1);
	wb_buffer_release(&last);
	CHECK(wb_buffer_append(&last, items[count - 1U].key, items[count - 1U].key_length) == 0);

	wb_buffer_release(&from);
	wb_buffer_release(&record);
}

/* The tree of the bench with no layers. */
static void
bench_tree(
	struct bench *bench,
	struct wb_idb_tree *tree)
{
	memset(tree, 0, sizeof(*tree));
	tree->cache = bench->cache;
	tree->prefix = PREFIX;
	tree->id.store = 1;
	tree->id.tree = WB_IDB_TREE_DATA;
	tree->leaves = &bench->leaves;
}

#ifndef INDEXED_TEST_TIMING
/* Writes the V records of a value. */
static void
write_value(
	struct bench *bench,
	uint64_t number,
	const unsigned char *value,
	size_t length)
{
	struct wb_buffer record;
	char name[WB_IDB_NAME_MAX];
	uint32_t at;

	wb_buffer_init(&record);
	for (at = 0; (size_t)at * WB_IDB_VALUE_PART < length; at++) {
		record.length = 0;
		CHECK(wb_idb_value_part_write(&record, number, at, value, length) == 0);
		snprintf(name, sizeof(name), "e-00000000000000aa-00000000000000bb-1-%llx-%x", (unsigned long long)number, (unsigned)at);
		CHECK(wb_idb_io_write_now(bench->rig.io, name, record.data, record.length) == WB_IDB_OK);
	}

	wb_buffer_release(&record);
}

/* Writes 0 to LEAVES_MAX leaves of random keys of the universe, and gives what they hold. */
static void
random_bench(
	struct bench *bench,
	struct view *base,
	size_t pad)
{
	struct wb_idb_leaf_item items[UNIVERSE];
	static unsigned char payloads[UNIVERSE][4096];
	uint32_t keys[UNIVERSE];
	uint32_t leaves;
	uint32_t count;
	uint32_t at;
	uint32_t take;
	uint32_t k;
	uint32_t i;
	uint32_t leaf;

	/* Which keys the disk holds. */
	memset(base, 0, sizeof(*base));
	count = 0;
	leaves = test_rand(LEAVES_MAX + 1U);
	for (k = 0; k < UNIVERSE; k++) {
		if (leaves == 0 || test_rand(2) == 0)
			continue;
		base->present[k] = 1;
		base->value[k] = test_rand(1000000);
		keys[count++] = k;
	}

	if (leaves > count)
		leaves = count;

	/* Splits them into the leaves, each of one key or more. */
	at = 0;
	for (leaf = 0; leaf < leaves; leaf++) {
		take = 1 + test_rand(2U * (count - at) / (leaves - leaf));
		if (leaf + 1U == leaves)
			take = count - at;
		if (take > count - at - (leaves - leaf - 1U))
			take = count - at - (leaves - leaf - 1U);
		for (i = 0; i < take; i++) {
			k = keys[at + i];
			memset(&items[i], 0, sizeof(items[i]));
			items[i].key = test_keys[2U * k].data;
			items[i].key_length = test_keys[2U * k].length;
			items[i].payload = payloads[i];
			items[i].payload_length = fill_payload(payloads[i], base->value[k], pad);
		}

		bench_add_leaf(bench, items, take, 1);
		at += take;
	}
}

/* Compares an item with the key of k and its value. */
static void
check_seen(
	const struct wb_idb_seen *seen,
	uint32_t k,
	uint32_t value,
	size_t pad)
{
	static unsigned char expected[4096];
	size_t length;

	length = fill_payload(expected, value, pad);
	CHECK(seen->key.length == test_keys[2U * k].length);
	CHECK(memcmp(seen->key.data, test_keys[2U * k].data, seen->key.length) == 0);
	CHECK(seen->payload.length == length);
	CHECK(seen->payload.length == length && memcmp(seen->payload.data, expected, length) == 0);
	CHECK(seen->outside == 0 && seen->has_original == 0 && seen->inject == 0);
}

/* A find of a probe answers as the view says. */
static void
check_find(
	const struct wb_idb_tree *tree,
	const struct view *view,
	uint32_t probe,
	size_t pad)
{
	struct wb_idb_seen seen;
	int present;
	int there;

	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_tree_find(tree, test_keys[probe].data, test_keys[probe].length, &seen, &present) == WB_IDB_OK);
	there = probe % 2U == 0 && probe / 2U < UNIVERSE && view->present[probe / 2U] != 0;
	CHECK(present == there);
	if (there != 0 && present != 0)
		check_seen(&seen, probe / 2U, view->value[probe / 2U], pad);
	wb_idb_seen_release(&seen);
}

/* A step from a random key or an end answers as the view says. */
static void
check_step(
	const struct wb_idb_tree *tree,
	const struct view *view,
	size_t pad)
{
	struct wb_idb_seen seen;
	const unsigned char *key;
	size_t length;
	uint32_t probe;
	int backward;
	int including;
	int present;
	int expected;
	int k;

	/* A key, or an end. */
	probe = test_rand(PROBES + 1U);
	backward = (int)test_rand(2);
	including = (int)test_rand(2);
	key = NULL;
	length = 0;
	if (probe < PROBES) {
		key = test_keys[probe].data;
		length = test_keys[probe].length;
	}

	/* The nearest key of the view in the direction asked for. */
	expected = -1;
	if (backward == 0) {
		for (k = 0; k < (int)UNIVERSE; k++) {
			if (view->present[k] == 0)
				continue;
			if (probe < PROBES && (2U * (uint32_t)k < probe || (2U * (uint32_t)k == probe && including == 0)))
				continue;
			expected = k;
			break;
		}
	} else {
		for (k = (int)UNIVERSE - 1; k >= 0; k--) {
			if (view->present[k] == 0)
				continue;
			if (probe < PROBES && (2U * (uint32_t)k > probe || (2U * (uint32_t)k == probe && including == 0)))
				continue;
			expected = k;
			break;
		}
	}

	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_tree_step(tree, key, length, backward, including, &seen, &present) == WB_IDB_OK);
	CHECK(present == (expected >= 0));
	if (expected >= 0 && present != 0)
		check_seen(&seen, (uint32_t)expected, view->value[expected], pad);
	wb_idb_seen_release(&seen);
}

/* The count is the number of keys of the view. */
static void
check_count(
	const struct wb_idb_tree *tree,
	const struct view *view)
{
	uint64_t count;
	uint32_t k;

	count = 0;
	for (k = 0; k < UNIVERSE; k++)
		count += view->present[k];
	CHECK(wb_idb_tree_count(tree) == count);
}

/* A random range counts the keys of the view in it. */
static void
check_range(
	const struct wb_idb_tree *tree,
	const struct view *view)
{
	struct wb_idb_range range;
	uint32_t low;
	uint32_t high;
	uint32_t at;
	uint64_t expected;
	uint64_t count;
	uint32_t k;

	/* Bounds, each absent, open or closed. */
	memset(&range, 0, sizeof(range));
	low = test_rand(PROBES + 20U);
	high = test_rand(PROBES + 20U);
	range.lower_including = (int)test_rand(2);
	range.upper_including = (int)test_rand(2);
	if (low < PROBES) {
		range.lower = test_keys[low].data;
		range.lower_length = test_keys[low].length;
	}

	if (high < PROBES) {
		range.upper = test_keys[high].data;
		range.upper_length = test_keys[high].length;
	}

	/* The keys inside. */
	expected = 0;
	for (k = 0; k < UNIVERSE; k++) {
		at = 2U * k;
		if (view->present[k] == 0)
			continue;
		if (low < PROBES && (at < low || (at == low && range.lower_including == 0)))
			continue;
		if (high < PROBES && (at > high || (at == high && range.upper_including == 0)))
			continue;
		expected++;
	}

	count = 0;
	CHECK(wb_idb_tree_count_range(tree, &range, &count) == WB_IDB_OK);
	CHECK(count == expected);
}

/* The walk of the changes gives each key of the layers once, the upper one's change. */
static void
check_layers_from(
	struct wb_idb_layer *const *layers,
	size_t count)
{
	struct wb_idb_entry *entry;
	struct wb_idb_entry *expected;
	const unsigned char *key;
	size_t length;
	uint32_t k;
	size_t i;
	int past;

	/* Walks the changes and, beside them, every key of the universe. */
	key = NULL;
	length = 0;
	past = 0;
	k = 0;
	for (;;) {
		entry = wb_idb_layers_from(layers, count, key, length, past);

		/* The next key any seen layer holds. */
		expected = NULL;
		for (; k < UNIVERSE && expected == NULL; k++) {
			for (i = 0; i < count; i++) {
				if (layers[i] == NULL)
					continue;
				expected = wb_idb_table_find(&layers[i]->table, test_keys[2U * k].data, test_keys[2U * k].length);
				if (expected != NULL || layers[i]->cleared != 0)
					break;
			}
		}

		CHECK(entry == expected);
		if (entry == NULL || entry != expected)
			break;
		key = entry->key;
		length = entry->key_length;
		past = 1;
	}
}

/* Puts or removes a random key in the top layer, as the engine does. */
static void
random_change(
	struct wb_idb_layer *layer,
	struct view *top,
	const struct view *below,
	int put,
	size_t pad)
{
	static unsigned char payload[4096];
	struct wb_idb_leaf_item item;
	struct wb_idb_entry *entry;
	uint32_t value;
	uint32_t k;
	int existed;

	/* The change, told whether the key is there below the layer (nothing is below an emptied one). */
	k = test_rand(UNIVERSE);
	value = test_rand(1000000);
	memset(&item, 0, sizeof(item));
	item.key = test_keys[2U * k].data;
	item.key_length = test_keys[2U * k].length;
	item.payload = payload;
	item.payload_length = fill_payload(payload, value, pad);
	existed = below->present[k];
	if (layer->cleared != 0)
		existed = 0;
	CHECK(wb_idb_layer_new_change(layer, &item, put, existed, &entry) == WB_IDB_OK);
	wb_idb_layer_set(layer, entry);

	/* The same in the view. */
	top->present[k] = (unsigned char)put;
	top->value[k] = value;
}

/*
 * One random bench: leaves, 0 to 3 layers, operations on them, and a read
 * after each one compared with the views.
 */
static void
random_scenario(
	unsigned operations,
	size_t limit,
	size_t pad)
{
	struct bench bench;
	struct wb_idb_tree tree;
	struct wb_idb_tree under;
	struct wb_idb_layer layers[WB_IDB_TREE_LAYERS];
	static struct view views[WB_IDB_TREE_LAYERS + 1U];
	uint32_t count;
	uint32_t i;
	uint32_t j;
	uint32_t choice;
	unsigned operation;
	unsigned read;

	/* The disk, the layers and what each layer sees. */
	bench_open(&bench, limit);
	count = test_rand(WB_IDB_TREE_LAYERS + 1U);
	random_bench(&bench, &views[count], pad);
	for (i = 0; i < count; i++)
		views[i] = views[count];
	bench_tree(&bench, &tree);
	for (i = 0; i < WB_IDB_TREE_LAYERS; i++) {
		memset(&layers[i], 0, sizeof(layers[i]));
		wb_idb_table_init(&layers[i].table, i + 1U);
		if (i < count)
			tree.layers[i] = &layers[i];
	}

	for (operation = 0; operation < operations; operation++) {
		/* A change, an emptying or a merge. */
		choice = test_rand(100);
		if (count != 0 && choice < 40) {
			random_change(&layers[0], &views[0], &views[1], 1, pad);
		} else if (count != 0 && choice < 70) {
			random_change(&layers[0], &views[0], &views[1], 0, pad);
		} else if (count != 0 && choice < 72) {
			wb_idb_layer_clear(&layers[0]);
			memset(views[0].present, 0, sizeof(views[0].present));
		} else if (count >= 2 && choice < 80) {
			i = test_rand(count - 1U);
			wb_idb_layer_merge(&layers[i + 1U], &layers[i]);
			CHECK(layers[i].table.count == 0 && layers[i].cleared == 0 && layers[i].difference == 0);
			views[i + 1U] = views[i];
		}

		/* One read of the whole, compared. */
		read = test_rand(5);
		if (read == 0)
			check_find(&tree, &views[0], test_rand(PROBES), pad);
		else if (read == 1 || read == 2)
			check_step(&tree, &views[0], pad);
		else if (read == 3)
			check_range(&tree, &views[0]);
		else
			check_count(&tree, &views[0]);

		/* The cache stays within its limit and one leaf. */
		CHECK(bench.cache->bytes <= limit + 2U * bench.largest + 4096U);

		/* Now and then what a reader below the top layers sees, and the changes themselves. */
		if (operation % 31U == 0 && count != 0) {
			j = test_rand(count);
			under = tree;
			for (i = 0; i < WB_IDB_TREE_LAYERS; i++) {
				under.layers[i] = NULL;
				if (i + j < count)
					under.layers[i] = &layers[i + j];
			}

			check_count(&under, &views[j]);
			check_range(&under, &views[j]);
			check_step(&under, &views[j], pad);
			check_find(&under, &views[j], test_rand(PROBES), pad);
			check_layers_from(tree.layers, WB_IDB_TREE_LAYERS);
		}
	}

	for (i = 0; i < WB_IDB_TREE_LAYERS; i++)
		wb_idb_table_release(&layers[i].table);
	bench_close(&bench);
}
#endif

#if !defined(INDEXED_TEST_ALLOC_HOOK) && !defined(INDEXED_TEST_TIMING)
/* 100,000 random operations over random benches, all reads as the views say. */
static void
test_random_reads(void)
{
	unsigned i;

	for (i = 0; i < 400; i++)
		random_scenario(250, WB_IDB_LEAF_CACHE_BYTES, 0);
}

/* The same with a cache of 256 KiB and leaves that pass it together, and with a cache of one leaf. */
static void
test_small_cache(void)
{
	unsigned i;

	for (i = 0; i < 20; i++)
		random_scenario(500, 256UL * 1024UL, 4000);
	for (i = 0; i < 20; i++)
		random_scenario(250, 0, 0);
}

/* The -0 of an original key, the inject mark and an outside value come through a leaf and a layer. */
static void
test_fields(void)
{
	struct bench bench;
	struct wb_idb_tree tree;
	struct wb_idb_layer layer;
	struct wb_idb_leaf_item item;
	struct wb_idb_entry *entry;
	struct wb_idb_seen seen;
	struct wb_idb_key_writer writer;
	struct wb_buffer key;
	int present;

	/* The key of -0 and its original. */
	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_number(&writer, -0.0) == 0);
	CHECK(wb_idb_key_writer_end(&writer) == 0);
	wb_buffer_init(&key);
	CHECK(wb_buffer_append(&key, writer.key.data, writer.key.length) == 0);
	memset(&item, 0, sizeof(item));
	item.key = key.data;
	item.key_length = key.length;
	item.original = writer.original.data;
	item.original_length = writer.original.length;
	CHECK(item.original_length != 0);
	item.outside = 1;
	item.inject = 1;
	item.value_number = 7;
	item.value_length = 100000;
	item.value_hash = 42;

	/* In a leaf. */
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	bench_add_leaf(&bench, &item, 1, 1);
	bench_tree(&bench, &tree);
	memset(&seen, 0, sizeof(seen));
	CHECK(wb_idb_tree_find(&tree, key.data, key.length, &seen, &present) == WB_IDB_OK);
	CHECK(present == 1 && seen.has_original == 1 && seen.inject == 1 && seen.outside == 1);
	CHECK(seen.original.length == item.original_length && memcmp(seen.original.data, item.original, item.original_length) == 0);
	CHECK(seen.value_number == 7 && seen.value_length == 100000 && seen.value_hash == 42 && seen.payload.length == 0);

	/* In a layer over it, with another value. */
	memset(&layer, 0, sizeof(layer));
	wb_idb_table_init(&layer.table, 3);
	item.value_number = 8;
	CHECK(wb_idb_layer_new_change(&layer, &item, 1, 1, &entry) == WB_IDB_OK);
	wb_idb_layer_set(&layer, entry);
	tree.layers[0] = &layer;
	CHECK(wb_idb_tree_step(&tree, NULL, 0, 0, 1, &seen, &present) == WB_IDB_OK);
	CHECK(present == 1 && seen.has_original == 1 && seen.inject == 1 && seen.outside == 1);
	CHECK(seen.value_number == 8 && seen.value_length == 100000);
	CHECK(layer.difference == 0 && wb_idb_tree_count(&tree) == 1);

	/* A remove of it, then of a key that is nowhere, which leaves no change. */
	CHECK(wb_idb_layer_new_change(&layer, &item, 0, 1, &entry) == WB_IDB_OK);
	wb_idb_layer_set(&layer, entry);
	CHECK(layer.difference == -1 && wb_idb_tree_count(&tree) == 0);
	item.key = test_keys[6].data;
	item.key_length = test_keys[6].length;
	item.original = NULL;
	CHECK(wb_idb_layer_new_change(&layer, &item, 0, 0, &entry) == WB_IDB_OK);
	wb_idb_layer_set(&layer, entry);
	CHECK(layer.table.count == 1 && layer.difference == -1);

	wb_idb_seen_release(&seen);
	wb_idb_table_release(&layer.table);
	wb_idb_key_writer_release(&writer);
	wb_buffer_release(&key);
	bench_close(&bench);
}

/* One leaf of one item (key 2, value 5) of store. */
static void
one_leaf(
	struct bench *bench,
	uint32_t store)
{
	static unsigned char payload[64];
	struct wb_idb_leaf_item item;

	memset(&item, 0, sizeof(item));
	item.key = test_keys[2].data;
	item.key_length = test_keys[2].length;
	item.payload = payload;
	item.payload_length = fill_payload(payload, 5, 0);
	bench_add_leaf(bench, &item, 1, store);
}

/* A find of key 2 in the bench's tree of store, with a new cache. */
static enum wb_idb_result
find_one(
	struct bench *bench,
	uint32_t store,
	int *present)
{
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct wb_idb_leaf_cache *cache;
	enum wb_idb_result result;

	bench_tree(bench, &tree);
	tree.id.store = store;
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &cache) == WB_IDB_OK);
	tree.cache = cache;
	memset(&seen, 0, sizeof(seen));
	*present = 0;
	result = wb_idb_tree_find(&tree, test_keys[2].data, test_keys[2].length, &seen, present);
	wb_idb_seen_release(&seen);
	wb_idb_leaf_cache_close(cache);
	return result;
}

/* Each way a leaf can fail answers as the table says. */
static void
test_leaf_answers(void)
{
	struct bench bench;
	struct wb_idb_manifest_leaf *listed;
	struct wb_idb_range range;
	struct wb_idb_tree tree;
	struct wb_buffer record;
	struct wb_buffer from;
	struct wb_idb_leaf_writer writer;
	struct wb_idb_leaf_id id;
	struct wb_idb_leaf_item item;
	char name[WB_IDB_NAME_MAX];
	uint64_t count;
	uint64_t hash;
	size_t start;
	unsigned byte;
	int present;

	bench_leaf_name(name, sizeof(name), 1);

	/* Found and right. */
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	one_leaf(&bench, 1);
	CHECK(find_one(&bench, 1, &present) == WB_IDB_OK && present == 1);

	/* An EIO is UNKNOWN, which fails the request only. */
	wb_crash_store_read_fault(bench.rig.store, name, EIO, 0);
	CHECK(find_one(&bench, 1, &present) == WB_IDB_UNREADABLE && present == 0);

	/* Given up after the retries while another record reads: the database is lost. */
	wb_buffer_init(&record);
	CHECK(wb_idb_record_begin(&record, WB_IDB_RECORD_CATALOGUE, &start) == 0);
	CHECK(wb_idb_record_end(&record, start) == 0);
	CHECK(wb_idb_io_write_now(bench.rig.io, "c-00000000000000aa-0", record.data, record.length) == WB_IDB_OK);
	wb_buffer_release(&record);
	rig_advance(&bench.rig, 2000);
	rig_advance(&bench.rig, 10000);
	rig_advance(&bench.rig, 30000);
	CHECK(find_one(&bench, 1, &present) == WB_IDB_LOST);
	bench_close(&bench);

	/* Damaged bytes twice. */
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	one_leaf(&bench, 1);
	wb_crash_store_read_fault(bench.rig.store, name, EINVAL, 0);
	CHECK(find_one(&bench, 1, &present) == WB_IDB_LOST);
	bench_close(&bench);

	/* Not there: listed but never written. */
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	one_leaf(&bench, 1);
	CHECK(wb_idb_io_remove_now(bench.rig.io, name) == WB_IDB_OK);
	CHECK(find_one(&bench, 1, &present) == WB_IDB_LOST);
	bench_close(&bench);

	/* A whole record whose body is not a leaf. */
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	wb_buffer_init(&record);
	wb_buffer_init(&from);
	CHECK(wb_idb_record_begin(&record, WB_IDB_RECORD_LEAF, &start) == 0);
	CHECK(wb_buffer_append(&record, "not a leaf at all, but whole bytes of one", 40) == 0);
	CHECK(wb_idb_record_end(&record, start) == 0);
	bench_add_record(&bench, &record, 1, 1, &from, 1);
	CHECK(find_one(&bench, 1, &present) == WB_IDB_LOST);
	bench_close(&bench);

	/* A newer version of a leaf is not damage: the version field 2, the checksum made again. */
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	record.length = 0;
	CHECK(wb_idb_record_begin(&record, WB_IDB_RECORD_LEAF, &start) == 0);
	CHECK(wb_buffer_append(&record, "a newer leaf", 12) == 0);
	CHECK(wb_idb_record_end(&record, start) == 0);
	record.data[12] = 2;
	memset(record.data + 24, 0, 8);
	hash = test_fnv(record.data, record.length);
	for (byte = 0; byte < 8; byte++)
		record.data[24 + byte] = (unsigned char)(hash >> (8U * byte));

	bench_add_record(&bench, &record, 1, 1, &from, 1);
	CHECK(find_one(&bench, 1, &present) == WB_IDB_UNREADABLE);
	bench_close(&bench);

	/* The manifest's count, length or checksum not those of the record. */
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	one_leaf(&bench, 1);
	listed = wb_vector_at(&bench.leaves.leaves, 0);
	listed->items = 2;
	CHECK(find_one(&bench, 1, &present) == WB_IDB_LOST);
	listed->items = 1;
	listed->length++;
	CHECK(find_one(&bench, 1, &present) == WB_IDB_LOST);
	listed->length--;
	listed->checksum ^= 1;
	CHECK(find_one(&bench, 1, &present) == WB_IDB_LOST);
	listed->checksum ^= 1;
	CHECK(find_one(&bench, 1, &present) == WB_IDB_OK && present == 1);

	/* A leaf of another tree under the same name, its checksum right. */
	CHECK(find_one(&bench, 2, &present) == WB_IDB_LOST);
	bench_close(&bench);

	/* Another tree's record written over the name. */
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	one_leaf(&bench, 1);
	bench_close(&bench);
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	one_leaf(&bench, 1);
	record.length = 0;
	memset(&item, 0, sizeof(item));
	item.key = test_keys[4].data;
	item.key_length = test_keys[4].length;
	id.store = 2;
	id.tree = WB_IDB_TREE_DATA;
	id.index = 0;
	id.number = 1;
	CHECK(wb_idb_leaf_begin(&writer, &record, &id) == 0);
	CHECK(wb_idb_leaf_put(&writer, &item) == 0);
	CHECK(wb_idb_leaf_end(&writer) == 0);
	wb_idb_leaf_writer_release(&writer);

	CHECK(wb_idb_io_write_now(bench.rig.io, name, record.data, record.length) == WB_IDB_OK);
	CHECK(find_one(&bench, 1, &present) == WB_IDB_LOST);

	/* A range's end leaf answers the same way. */
	bench_tree(&bench, &tree);
	memset(&range, 0, sizeof(range));
	range.lower = test_keys[1].data;
	range.lower_length = test_keys[1].length;
	CHECK(wb_idb_tree_count_range(&tree, &range, &count) == WB_IDB_LOST);
	bench_close(&bench);

	wb_buffer_release(&record);
	wb_buffer_release(&from);
}

/*
 * A value of V records is read whole.  A value that is certainly gone or
 * damaged is LOST; one that cannot be read now is UNREADABLE and never LOST
 * until it is given up on.
 */
static void
test_values(void)
{
	struct bench bench;
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct wb_buffer out;
	struct wb_buffer record;
	unsigned char *value;
	uint64_t hash;
	size_t length;
	size_t start;
	size_t i;
	unsigned byte;

	/* A value of two parts. */
	length = 20 * MIB;
	value = malloc(length);
	CHECK(value != NULL);
	if (value == NULL)
		return;
	for (i = 0; i < length; i++)
		value[i] = (unsigned char)(i * 7U + i / 4093U);
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	write_value(&bench, 9, value, length);
	bench_tree(&bench, &tree);
	memset(&seen, 0, sizeof(seen));
	seen.outside = 1;
	seen.value_number = 9;
	seen.value_length = length;
	seen.value_hash = test_fnv(value, length);
	wb_buffer_init(&out);
	CHECK(wb_buffer_append(&out, "xy", 2) == 0);
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_OK);
	CHECK(out.length == length + 2 && memcmp(out.data, "xy", 2) == 0 && memcmp(out.data + 2, value, length) == 0);

	/* A hash that is not the value's. */
	out.length = 2;
	seen.value_hash ^= 1;
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_LOST);
	CHECK(out.length == 2);
	seen.value_hash ^= 1;

	/* A length the parts do not have. */
	seen.value_length = length - 1;
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_LOST);
	CHECK(out.length == 2);

	/* A part that is not there, and one that is damaged. */
	seen.value_length = length;
	seen.value_number = 10;
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_LOST);
	seen.value_number = 9;
	wb_crash_store_read_fault(bench.rig.store, "e-00000000000000aa-00000000000000bb-1-9-1", EINVAL, 0);
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_LOST);
	CHECK(out.length == 2);

	/* A read the backend fails for lack of memory is only unreadable. */
	wb_crash_store_read_faults_clear(bench.rig.store);
	wb_crash_store_read_fault(bench.rig.store, "e-00000000000000aa-00000000000000bb-1-9-1", ENOMEM, 1);
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_UNREADABLE);
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_OK);
	out.length = 2;

	/* A part that cannot be read is not lost, also while it waits to be read again. */
	wb_crash_store_read_fault(bench.rig.store, "e-00000000000000aa-00000000000000bb-1-9-0", EIO, 0);
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_UNREADABLE);
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_UNREADABLE);
	CHECK(out.length == 2);

	/* Given up on after the retries while another record reads: lost. */
	wb_buffer_init(&record);
	CHECK(wb_idb_record_begin(&record, WB_IDB_RECORD_CATALOGUE, &start) == 0);
	CHECK(wb_idb_record_end(&record, start) == 0);
	CHECK(wb_idb_io_write_now(bench.rig.io, "c-00000000000000aa-0", record.data, record.length) == WB_IDB_OK);
	rig_advance(&bench.rig, 2000);
	rig_advance(&bench.rig, 10000);
	rig_advance(&bench.rig, 30000);
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_LOST);
	wb_crash_store_read_faults_clear(bench.rig.store);

	/* A part of a newer version is not damage: its version field 2, the checksum made again. */
	record.length = 0;
	CHECK(wb_idb_value_part_write(&record, 11, 0, value, 100) == 0);
	record.data[12] = 2;
	memset(record.data + 24, 0, 8);
	hash = test_fnv(record.data, record.length);
	for (byte = 0; byte < 8; byte++)
		record.data[24 + byte] = (unsigned char)(hash >> (8U * byte));
	CHECK(wb_idb_io_write_now(bench.rig.io, "e-00000000000000aa-00000000000000bb-1-b-0", record.data, record.length) == WB_IDB_OK);
	seen.value_number = 11;
	seen.value_length = 100;
	seen.value_hash = test_fnv(value, 100);
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_UNREADABLE);
	CHECK(out.length == 2);
	wb_buffer_release(&record);
	wb_buffer_release(&out);

	/* Lengths past 1 GiB take no memory, and zero is no value. */
	wb_buffer_init(&out);
	seen.value_length = (UINT64_C(1) << 30) + 1U;
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_UNREADABLE);
	seen.value_length = UINT64_MAX;
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_UNREADABLE);
	seen.value_length = 0;
	CHECK(wb_idb_tree_value(&tree, &seen, &out) == WB_IDB_UNREADABLE);
	CHECK(out.capacity == 0);

	wb_buffer_release(&out);
	bench_close(&bench);
	free(value);
}
#endif

#ifdef INDEXED_TEST_TIMING
/* The seconds since from. */
static double
elapsed(
	const struct timespec *from)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)(now.tv_sec - from->tv_sec) + (double)(now.tv_nsec - from->tv_nsec) / 1e9;
}

/* 100,000 items walked one at a time, forward and backward, each within a second. */
static void
test_walk_time(void)
{
	static struct wb_idb_leaf_item items[1000];
	static unsigned char payload[64];
	static struct wb_buffer keys[1000];
	struct bench bench;
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct timespec from;
	double seconds;
	uint32_t leaf;
	uint32_t i;
	uint32_t count;
	int backward;
	int present;

	/* 100 leaves of 1000 items. */
	bench_open(&bench, WB_IDB_LEAF_CACHE_BYTES);
	for (leaf = 0; leaf < 100; leaf++) {
		for (i = 0; i < 1000; i++) {
			wb_buffer_release(&keys[i]);
			make_key(&keys[i], (double)(leaf * 1000U + i));
			memset(&items[i], 0, sizeof(items[i]));
			items[i].key = keys[i].data;
			items[i].key_length = keys[i].length;
			items[i].payload = payload;
			items[i].payload_length = 32;
		}

		bench_add_leaf(&bench, items, 1000, 1);
	}

	bench_tree(&bench, &tree);
	memset(&seen, 0, sizeof(seen));
	for (backward = 0; backward < 2; backward++) {
		clock_gettime(CLOCK_MONOTONIC, &from);
		count = 0;
		CHECK(wb_idb_tree_step(&tree, NULL, 0, backward, 1, &seen, &present) == WB_IDB_OK);
		while (present != 0 && count <= 100000) {
			count++;
			CHECK(wb_idb_tree_step(&tree, seen.key.data, seen.key.length, backward, 0, &seen, &present) == WB_IDB_OK);
		}

		seconds = elapsed(&from);
		printf("walk %s: %u items in %.3f s\n", backward != 0 ? "backward" : "forward", count, seconds);
		CHECK(count == 100000);
		CHECK(seconds < 1.0);
	}

	wb_idb_seen_release(&seen);
	for (i = 0; i < 1000; i++)
		wb_buffer_release(&keys[i]);
	bench_close(&bench);
}
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/* Merging layers takes no memory at all. */
static void
test_merge_allocations(void)
{
	struct wb_idb_layer layers[2];
	static struct view views[2];
	size_t calls;
	unsigned round;
	uint32_t i;
	uint32_t changes;

	for (round = 0; round < 200; round++) {
		memset(layers, 0, sizeof(layers));
		wb_idb_table_init(&layers[0].table, 1);
		wb_idb_table_init(&layers[1].table, 2);
		memset(views, 0, sizeof(views));
		changes = test_rand(100);
		for (i = 0; i < changes; i++)
			random_change(&layers[1], &views[1], &views[0], (int)test_rand(2), 0);
		for (i = 0; i < changes; i++)
			random_change(&layers[0], &views[0], &views[1], (int)test_rand(2), 0);
		if (test_rand(4) == 0)
			wb_idb_layer_clear(&layers[0]);
		alloc_arm((size_t)-1);
		wb_idb_layer_merge(&layers[1], &layers[0]);
		calls = alloc_disarm();
		CHECK(calls == 0);
		wb_idb_table_release(&layers[0].table);
		wb_idb_table_release(&layers[1].table);
	}
}

/* Whether a result of the failing run is one that may be. */
static int
scenario_result(
	enum wb_idb_result result)
{
	CHECK(result == WB_IDB_OK || result == WB_IDB_NO_MEMORY);
	return result == WB_IDB_OK;
}

/*
 * A run of the layers, the cache and every read with the fail_at-th allocation
 * of the engine's thread failing.
 */
static void
alloc_scenario(
	size_t fail_at,
	int *fired)
{
	static unsigned char value[100000];
	static unsigned char payload[64];
	struct bench bench;
	struct wb_idb_tree tree;
	struct wb_idb_layer layers[2];
	struct wb_idb_leaf_item items[10];
	struct wb_idb_leaf_item item;
	struct wb_idb_entry *entry;
	struct wb_idb_seen seen;
	struct wb_idb_range range;
	struct wb_idb_leaf_cache *cache;
	struct wb_buffer out;
	enum wb_idb_result result;
	uint64_t count;
	uint32_t i;
	uint32_t leaf;
	int present;
	int opened;
	int ok;

	/* Three leaves of ten keys and a value, before the failures are armed. */
	bench_open(&bench, 0);
	for (leaf = 0; leaf < 3; leaf++) {
		for (i = 0; i < 10; i++) {
			memset(&items[i], 0, sizeof(items[i]));
			items[i].key = test_keys[2U * (leaf * 10U + i)].data;
			items[i].key_length = test_keys[2U * (leaf * 10U + i)].length;
			items[i].payload = payload;
			items[i].payload_length = 16;
		}

		bench_add_leaf(&bench, items, 10, 1);
	}

	memset(value, 3, sizeof(value));
	write_value(&bench, 9, value, sizeof(value));
	wb_idb_leaf_cache_close(bench.cache);
	bench.cache = NULL;
	memset(layers, 0, sizeof(layers));
	wb_idb_table_init(&layers[0].table, 1);
	wb_idb_table_init(&layers[1].table, 2);
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&out);

	alloc_arm(fail_at);

	/* The cache and the changes. */
	result = (enum wb_idb_result)wb_idb_leaf_cache_open(bench.rig.io, 0, &cache);
	opened = scenario_result(result);
	for (i = 0; i < 6 && opened != 0; i++) {
		memset(&item, 0, sizeof(item));
		item.key = test_keys[2U * (i * 5U) + (i % 2U)].data;
		item.key_length = test_keys[2U * (i * 5U) + (i % 2U)].length;
		item.payload = payload;
		item.payload_length = 16;
		result = (enum wb_idb_result)wb_idb_layer_new_change(&layers[i % 2U], &item, i != 3, i % 2U == 0, &entry);
		ok = scenario_result(result);
		if (ok != 0)
			wb_idb_layer_set(&layers[i % 2U], entry);
	}

	if (opened != 0) {
		wb_idb_layer_merge(&layers[1], &layers[0]);
		bench_tree(&bench, &tree);
		tree.cache = cache;
		tree.layers[0] = &layers[0];
		tree.layers[1] = &layers[1];

		/* Every read, each either right or short of memory. */
		scenario_result(wb_idb_tree_find(&tree, test_keys[24].data, test_keys[24].length, &seen, &present));
		result = wb_idb_tree_step(&tree, NULL, 0, 0, 1, &seen, &present);
		ok = scenario_result(result);
		for (i = 0; i < 40 && ok != 0 && present != 0; i++) {
			result = wb_idb_tree_step(&tree, seen.key.data, seen.key.length, 0, 0, &seen, &present);
			ok = scenario_result(result);
		}

		result = wb_idb_tree_step(&tree, test_keys[41].data, test_keys[41].length, 1, 0, &seen, &present);
		scenario_result(result);
		memset(&range, 0, sizeof(range));
		range.lower = test_keys[3].data;
		range.lower_length = test_keys[3].length;
		range.upper = test_keys[45].data;
		range.upper_length = test_keys[45].length;
		scenario_result(wb_idb_tree_count_range(&tree, &range, &count));
		seen.outside = 1;
		seen.value_number = 9;
		seen.value_length = sizeof(value);
		seen.value_hash = test_fnv(value, sizeof(value));
		result = wb_idb_tree_value(&tree, &seen, &out);
		ok = scenario_result(result);
		CHECK(ok != 0 ? out.length == sizeof(value) : out.length == 0);
	}

	*fired = alloc_disarm() >= fail_at;

	/* Everything goes. */
	wb_idb_leaf_cache_close(cache);
	wb_idb_seen_release(&seen);
	wb_buffer_release(&out);
	wb_idb_table_release(&layers[0].table);
	wb_idb_table_release(&layers[1].table);
	bench_close(&bench);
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
