/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the pure parts under the IndexedDB engine: the ordered table
 * (storage/indexed-table), the names of the records (storage/indexed-name),
 * the lists of index keys (storage/indexed-back) and the varints
 * (storage/indexed-bytes).
 *
 * Built twice by tests/browser-indexed-table-host-test.sh: with ASan and UBSan
 * (random operations against a plain sorted array), and with
 * INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (time, moves without
 * allocation, every N-th allocation failing).
 *
 * The expected order, names and bytes are written here from the description
 * of the format, not taken from the code under test.
 */

#define _POSIX_C_SOURCE 200809L

#include "base/base.h"
#include "storage/indexed-back.h"
#include "storage/indexed-bytes.h"
#include "storage/indexed-key.h"
#include "storage/indexed-name.h"
#include "storage/indexed-table.h"
#include "storage/indexed-value.h"
#include "storage/records.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest key of a random table operation. */
#define TEST_KEY_MAX		40U

/* The most keys the plain array holds. */
#define TEST_MODEL_MAX		4096U

/* The random operations on a table and the entries of a timed run. */
#define TEST_OPERATIONS		200000U
#define TEST_TIMED_ENTRIES	200000U

/* The most indexes and keys of one index of a random list. */
#define TEST_RUNS_MAX		6U
#define TEST_RUN_KEYS_MAX	20U

/* Counts of executed checks and failures. */
static unsigned test_checks;
static unsigned test_failures;

#ifndef INDEXED_TEST_ALLOC_HOOK
/* The state of the xorshift64* generator; the test is single-threaded. */
static uint64_t test_rng_state = UINT64_C(0x9e3779b97f4a7c15);
#endif

#ifndef INDEXED_TEST_ALLOC_HOOK
/* One key of the plain sorted array, with the entry the table holds for it. */
struct model_key {
	unsigned char bytes[TEST_KEY_MAX];
	size_t length;
	struct wb_idb_entry *entry;
};

/* The plain sorted array the table is compared with. */
struct model {
	struct model_key keys[TEST_MODEL_MAX];
	size_t count;
	size_t bytes;
};

/* The keys a record put into one index, in ascending order, owned here. */
struct test_run {
	uint32_t index;
	struct wb_idb_key_writer keys[TEST_RUN_KEYS_MAX];
	size_t count;
};
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/*
 * The header ahead of every wrapped allocation, so that realloc and free keep
 * the count of live allocations right.
 */
struct alloc_hdr {
	size_t size;
	size_t pad;
};

extern void *__real_malloc(size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void __real_free(void *ptr);

/* The counters of the wrapped allocator. */
static int alloc_hook_active;
static size_t alloc_live_count;
static size_t alloc_call_count;
static size_t alloc_fail_at;

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
void __wrap_free(void *ptr);

static void alloc_reset(size_t fail_at);
static void alloc_stop(void);
#endif

static void test_check(int ok, const char *what, unsigned line);
#ifndef INDEXED_TEST_ALLOC_HOOK
static uint64_t test_random(void);
static int model_compare(const unsigned char *a, size_t a_length, const unsigned char *b, size_t b_length);
static size_t model_place(const struct model *model, const unsigned char *key, size_t length, int *found);
static size_t random_key(unsigned char *out);
static void check_around(const struct wb_idb_table *table, const struct model *model, const unsigned char *key, size_t length);
static void test_table_random(void);
static void test_table_rules(void);
static void expected_name(const struct wb_idb_name *name, char *out);
static uint64_t random_wide(void);
static void random_name(struct wb_idb_name *name);
static void test_names(void);
static void test_names_refused(void);
static void test_names_walk(void);
static size_t expected_varint(unsigned char *out, uint64_t value);
static void test_varints(void);
static void random_index_key(struct wb_idb_key_writer *writer);
static void random_run(struct test_run *run, uint32_t index);
static void release_run(struct test_run *run);
static int bytes_refused(const unsigned char *bytes, size_t length);
static void test_back_random(void);
static void test_back_sample(void);
static void test_back_refused(void);
#else
static double seconds_now(void);
static void timed_key(unsigned char *out, size_t *length, unsigned kind, unsigned index);
static void test_table_time(void);
static void test_table_moves(void);
static void test_table_memory(void);
static void test_back_memory(void);
#endif

/* Records one check and names the failing line. */
#define CHECK(ok) test_check((ok), #ok, __LINE__)

int
main(void)
{
#ifndef INDEXED_TEST_ALLOC_HOOK
	/* The table against the plain array, and its rules. */
	test_table_rules();
	test_table_random();

	/* The names of the records. */
	test_names();
	test_names_refused();
	test_names_walk();

	/* The varints and the lists of index keys. */
	test_varints();
	test_back_sample();
	test_back_random();
	test_back_refused();
#else
	/* What needs the allocator counted. */
	test_table_time();
	test_table_moves();
	test_table_memory();
	test_back_memory();
#endif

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

/* Counts a check and prints it when it failed. */
static void
test_check(
	int ok,
	const char *what,
	unsigned line)
{
	/* Only failures are printed, and only the first ones. */
	test_checks++;
	if (ok)
		return;
	test_failures++;
	if (test_failures <= 20)
		printf("failed: line %u: %s\n", line, what);
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Gives the next number of the xorshift64* generator. */
static uint64_t
test_random(void)
{
	/* Steps the generator. */
	test_rng_state ^= test_rng_state >> 12;
	test_rng_state ^= test_rng_state << 25;
	test_rng_state ^= test_rng_state >> 27;

	/* Succeeded: a number. */
	return test_rng_state * UINT64_C(2685821657736338717);
}

/* Compares two keys as the description says: memcmp, then the shorter first. */
static int
model_compare(
	const unsigned char *a,
	size_t a_length,
	const unsigned char *b,
	size_t b_length)
{
	size_t shared;
	int order;

	/* The bytes both have. */
	shared = a_length;
	if (b_length < shared)
		shared = b_length;
	order = 0;
	if (shared != 0)
		order = memcmp(a, b, shared);
	if (order != 0) {
		if (order < 0)
			return -1;
		return 1;
	}

	/* The shorter one comes first. */
	if (a_length < b_length)
		return -1;
	if (a_length > b_length)
		return 1;

	/* Succeeded: the same key. */
	return 0;
}

/* Gives the place of the first key at key or past it in the array. */
static size_t
model_place(
	const struct model *model,
	const unsigned char *key,
	size_t length,
	int *found)
{
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* Halves the range until it is empty. */
	low = 0;
	high = model->count;
	*found = 0;
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = model_compare(model->keys[middle].bytes, model->keys[middle].length, key, length);
		if (order < 0) {
			low = middle + 1U;
		} else {
			if (order == 0)
				*found = 1;
			high = middle;
		}
	}

	/* Succeeded: the place. */
	return low;
}

/* Makes a key of 1 to 40 bytes, most of them sharing beginnings. */
static size_t
random_key(
	unsigned char *out)
{
	static const unsigned char alphabet[] = { 0x00, 0x01, 'a', 'b', 0xff };
	size_t length;
	size_t prefix;
	size_t index;

	/* A length, and a run of the same byte at the start of most keys. */
	length = 1U + (size_t)(test_random() % TEST_KEY_MAX);
	prefix = 0;
	if (test_random() % 4U != 0)
		prefix = (size_t)(test_random() % length);
	for (index = 0; index < prefix; index++)
		out[index] = 'a';

	/* The rest from a small alphabet. */
	for (index = prefix; index < length; index++)
		out[index] = alphabet[test_random() % sizeof(alphabet)];

	/* Succeeded: the length. */
	return length;
}

/* Compares find, from and until at one key with the array. */
static void
check_around(
	const struct wb_idb_table *table,
	const struct model *model,
	const unsigned char *key,
	size_t length)
{
	struct wb_idb_entry *expected;
	size_t place;
	size_t past;
	int found;

	place = model_place(model, key, length, &found);
	past = place;
	if (found)
		past++;

	/* The entry of the key. */
	expected = NULL;
	if (found)
		expected = model->keys[place].entry;
	CHECK(wb_idb_table_find(table, key, length) == expected);

	/* The first at the key and the first past it. */
	expected = NULL;
	if (place < model->count)
		expected = model->keys[place].entry;
	CHECK(wb_idb_table_from(table, key, length, 0) == expected);
	expected = NULL;
	if (past < model->count)
		expected = model->keys[past].entry;
	CHECK(wb_idb_table_from(table, key, length, 1) == expected);

	/* The last at the key and the last before it. */
	expected = NULL;
	if (past > 0)
		expected = model->keys[past - 1U].entry;
	CHECK(wb_idb_table_until(table, key, length, 0) == expected);
	expected = NULL;
	if (place > 0)
		expected = model->keys[place - 1U].entry;
	CHECK(wb_idb_table_until(table, key, length, 1) == expected);
}

/* Random additions, removals and searches, forward and back. */
static void
test_table_random(void)
{
	static struct model model;
	struct wb_idb_table table;
	struct wb_idb_entry *entry;
	struct wb_idb_entry *expected;
	unsigned char key[TEST_KEY_MAX];
	size_t length;
	size_t place;
	size_t walk;
	unsigned operation;
	unsigned choice;
	int found;
	int error;

	wb_idb_table_init(&table, 1);
	for (operation = 0; operation < TEST_OPERATIONS; operation++) {
		/* A new key, or one that is there already. */
		choice = (unsigned)(test_random() % 16U);
		length = random_key(key);
		if (model.count != 0 && choice % 2U != 0) {
			place = (size_t)(test_random() % model.count);
			length = model.keys[place].length;
			memcpy(key, model.keys[place].bytes, length);
		}

		place = model_place(&model, key, length, &found);

		/* Removes more once the array is nearly full. */
		if (choice < 6U && model.count < TEST_MODEL_MAX) {
			error = wb_idb_entry_new(&table, key, length, 8, &entry);
			CHECK(error == 0);
			if (error != 0)
				break;
			CHECK(((uintptr_t)entry->extra & 7U) == 0);
			CHECK(*(uint64_t *)entry->extra == 0);
			*(uint64_t *)entry->extra = operation;
			error = wb_idb_table_insert(&table, entry);
			if (found) {
				CHECK(error == EEXIST);
				wb_idb_entry_free(entry);
			} else {
				CHECK(error == 0);
				memmove(&model.keys[place + 1U], &model.keys[place], (model.count - place) * sizeof(model.keys[0]));
				memcpy(model.keys[place].bytes, key, length);
				model.keys[place].length = length;
				model.keys[place].entry = entry;
				model.count++;
				model.bytes += entry->size;
			}
		} else if (choice < 10U) {
			if (found) {
				entry = model.keys[place].entry;
				wb_idb_table_remove(&table, entry);
				model.bytes -= entry->size;
				wb_idb_entry_free(entry);
				memmove(&model.keys[place], &model.keys[place + 1U], (model.count - place - 1U) * sizeof(model.keys[0]));
				model.count--;
			}
		} else if (choice == 10U) {
			/* Steps forward and back from here a few entries. */
			entry = wb_idb_table_from(&table, key, length, 0);
			for (walk = place; walk < model.count && walk < place + 5U; walk++) {
				CHECK(entry == model.keys[walk].entry);
				if (entry == NULL)
					break;
				entry = wb_idb_table_next(entry);
			}

			entry = wb_idb_table_until(&table, key, length, 1);
			for (walk = place; walk > 0 && walk + 5U > place; walk--) {
				CHECK(entry == model.keys[walk - 1U].entry);
				if (entry == NULL)
					break;
				entry = wb_idb_table_until(&table, entry->key, entry->key_length, 1);
			}
		} else {
			check_around(&table, &model, key, length);
		}

		/* The counts and the ends now and then. */
		if (operation % 97U == 0) {
			CHECK(table.count == model.count);
			CHECK(table.bytes == model.bytes);
			expected = NULL;
			if (model.count != 0)
				expected = model.keys[0].entry;
			CHECK(wb_idb_table_first(&table) == expected);
			expected = NULL;
			if (model.count != 0)
				expected = model.keys[model.count - 1U].entry;
			CHECK(wb_idb_table_last(&table) == expected);
		}
	}

	/* The whole table in order, then everything freed. */
	entry = wb_idb_table_first(&table);
	for (walk = 0; walk < model.count; walk++) {
		CHECK(entry == model.keys[walk].entry);
		if (entry == NULL)
			break;
		CHECK(entry->key_length == model.keys[walk].length);
		CHECK(memcmp(entry->key, model.keys[walk].bytes, entry->key_length) == 0);
		entry = wb_idb_table_next(entry);
	}

	CHECK(entry == NULL);
	printf("table: %u operations, %zu entries left\n", operation, model.count);
	wb_idb_table_release(&table);
	CHECK(table.count == 0);
	CHECK(table.bytes == 0);
	CHECK(wb_idb_table_first(&table) == NULL);
	CHECK(wb_idb_table_last(&table) == NULL);
}

/* The small rules: levels do not come from the key, empty key, foreign entry. */
static void
test_table_rules(void)
{
	struct wb_idb_table first;
	struct wb_idb_table second;
	struct wb_idb_entry *one;
	struct wb_idb_entry *other;
	unsigned char key[8];
	unsigned index;
	unsigned raised;
	unsigned same;

	/* Two tables of the same seed draw the same levels whatever the keys. */
	wb_idb_table_init(&first, 12345);
	wb_idb_table_init(&second, 12345);
	raised = 0;
	same = 0;
	for (index = 0; index < 4000U; index++) {
		memset(key, 0, sizeof(key));
		key[0] = (unsigned char)(index >> 8);
		key[1] = (unsigned char)index;
		CHECK(wb_idb_entry_new(&first, key, 2, 0, &one) == 0);
		key[0] = (unsigned char)(0xffU - (index >> 8));
		key[1] = (unsigned char)(index * 7U);
		CHECK(wb_idb_entry_new(&second, key, 5, 16, &other) == 0);
		if (one->levels == other->levels)
			same++;
		if (one->levels >= 2U)
			raised++;
		CHECK(one->levels >= 1U && one->levels <= WB_IDB_TABLE_LEVELS);
		wb_idb_entry_free(one);
		wb_idb_entry_free(other);
	}

	CHECK(same == 4000U);
	/* About a quarter go up a level. */
	CHECK(raised > 800U && raised < 1200U);

	/* A seed of zero still draws levels. */
	wb_idb_table_init(&first, 0);
	CHECK(first.random != 0);

	/* An empty key is the first of all. */
	wb_idb_table_init(&first, 7);
	CHECK(wb_idb_entry_new(&first, (const unsigned char *)"b", 1, 0, &one) == 0);
	CHECK(wb_idb_table_insert(&first, one) == 0);
	CHECK(wb_idb_entry_new(&first, NULL, 0, 0, &other) == 0);
	CHECK(wb_idb_table_insert(&first, other) == 0);
	CHECK(wb_idb_table_first(&first) == other);
	CHECK(wb_idb_table_next(other) == one);
	CHECK(wb_idb_entry_new(&first, NULL, 1, 0, &other) == EINVAL);
	CHECK(other == NULL);

	/* Taking out an entry the table does not hold changes nothing. */
	CHECK(wb_idb_entry_new(&first, (const unsigned char *)"b", 1, 0, &other) == 0);
	CHECK(wb_idb_table_insert(&first, other) == EEXIST);
	wb_idb_table_remove(&first, other);
	CHECK(first.count == 2);
	CHECK(wb_idb_table_find(&first, (const unsigned char *)"b", 1) == one);
	wb_idb_entry_free(other);
	wb_idb_table_release(&first);
}

/* Writes a name with printf, as the description of the names says. */
static void
expected_name(
	const struct wb_idb_name *name,
	char *out)
{
	unsigned long long h;
	unsigned long long k;
	unsigned long long database;
	unsigned long long number;
	unsigned long long part;

	h = name->h;
	k = name->k;
	database = name->database;
	number = name->number;
	part = name->part;

	/* One form for each kind. */
	switch (name->kind) {
	case 'c':
		snprintf(out, WB_IDB_NAME_MAX, "c-%016llx-%llx", h, number);
		break;
	case 'b':
		snprintf(out, WB_IDB_NAME_MAX, "b-%016llx-%016llx-%llx", h, k, database);
		break;
	case 'e':
		snprintf(out, WB_IDB_NAME_MAX, "e-%016llx-%016llx-%llx-%llx-%llx", h, k, database, number, part);
		break;
	default:
		snprintf(out, WB_IDB_NAME_MAX, "%c-%016llx-%016llx-%llx-%llx", name->kind, h, k, database, number);
		break;
	}
}

/* Gives a number of a random width, often a small or an extreme one. */
static uint64_t
random_wide(void)
{
	unsigned width;

	/* The extremes now and then, else a number of 0 to 64 bits. */
	if (test_random() % 16U == 0)
		return UINT64_MAX;
	width = (unsigned)(test_random() % 65U);
	if (width == 0)
		return 0;

	/* Succeeded: the number. */
	return test_random() >> (64U - width);
}

/* Makes the name of a random record, with the fields its kind has. */
static void
random_name(
	struct wb_idb_name *name)
{
	static const char kinds[] = "cbdae";

	/* The kind and H. */
	memset(name, 0, sizeof(*name));
	name->kind = kinds[test_random() % 5U];
	name->h = random_wide();

	/* The other fields of the kind. */
	if (name->kind != 'c') {
		name->k = random_wide();
		name->database = random_wide();
	}

	if (name->kind != 'b')
		name->number = random_wide();
	if (name->kind == 'e')
		name->part = random_wide();
}

/* Writes and reads 10,000 names, and their prefixes. */
static void
test_names(void)
{
	struct wb_idb_name name;
	struct wb_idb_name back;
	char text[WB_IDB_NAME_MAX];
	char wanted[WB_IDB_NAME_MAX];
	char prefix[WB_IDB_NAME_MAX];
	unsigned index;
	int fields;

	for (index = 0; index < 10000U; index++) {
		random_name(&name);
		wb_idb_name_write(&name, text);
		expected_name(&name, wanted);
		CHECK(strcmp(text, wanted) == 0);
		CHECK(wb_storage_key_valid(text));
		CHECK(strlen(text) < WB_IDB_NAME_MAX);
		CHECK(wb_idb_name_read(text, &back) == 0);
		CHECK(back.kind == name.kind && back.h == name.h && back.k == name.k);
		CHECK(back.database == name.database && back.number == name.number && back.part == name.part);

		/* A prefix ends in '-' and begins the name. */
		for (fields = 1; fields <= 3; fields++) {
			wb_idb_name_prefix(&name, fields, prefix);
			if (name.kind == 'c' && fields > 1) {
				CHECK(strchr(prefix, '?') != NULL);
				continue;
			}

			if (name.kind == 'b' && fields == 3) {
				CHECK(prefix[strlen(prefix) - 1U] == '-');
				continue;
			}

			CHECK(prefix[strlen(prefix) - 1U] == '-');
			CHECK(strncmp(text, prefix, strlen(prefix)) == 0);
			CHECK(wb_storage_key_valid(prefix));
		}

		/* Fields there are not match nothing. */
		wb_idb_name_prefix(&name, 0, prefix);
		CHECK(!wb_storage_key_valid(prefix));
		wb_idb_name_prefix(&name, 4, prefix);
		CHECK(!wb_storage_key_valid(prefix));
	}

	/* The longest name. */
	memset(&name, 0xff, sizeof(name));
	name.kind = 'e';
	wb_idb_name_write(&name, text);
	CHECK(strlen(text) == 86U);

	/* An unknown kind has no name. */
	name.kind = 'z';
	wb_idb_name_write(&name, text);
	CHECK(text[0] == '\0');
}

/* The texts that are not names. */
static void
test_names_refused(void)
{
	static const char *const refused[] = {
		"",
		"c",
		"c-",
		"x-0123456789abcdef-1",
		"C-0123456789abcdef-1",
		"c-0123456789abcde-1",
		"c-0123456789abcdef0-1",
		"c-0123456789ABCDEF-1",
		"c-0123456789abcdef",
		"c-0123456789abcdef-",
		"c-0123456789abcdef-01",
		"c-0123456789abcdef-00",
		"c-0123456789abcdef-A",
		"c-0123456789abcdef-1-",
		"c-0123456789abcdef-1-2",
		"c-0123456789abcdef--1",
		"c0123456789abcdef-1",
		"c-0123456789abcdef-10000000000000000",
		"b-0123456789abcdef-0123456789abcdef",
		"b-0123456789abcdef-0123456789abcde-1",
		"b-0123456789abcdef-1",
		"b-0123456789abcdef-0123456789abcdef-1-2",
		"d-0123456789abcdef-0123456789abcdef-1",
		"a-0123456789abcdef-0123456789abcdef-1-2-3",
		"e-0123456789abcdef-0123456789abcdef-1-2",
		"e-0123456789abcdef-0123456789abcdef-1-2-3-4",
		"e-0123456789abcdef-0123456789abcdef-1-2-03",
		"e-0123456789abcdef-0123456789abcdef-1-2- "
	};
	static const char *const accepted[] = {
		"c-0123456789abcdef-0",
		"c-0123456789abcdef-ffffffffffffffff",
		"b-0000000000000000-0000000000000000-0",
		"d-0123456789abcdef-fedcba9876543210-1-10",
		"e-0123456789abcdef-fedcba9876543210-1-a-0"
	};
	struct wb_idb_name name;
	size_t index;

	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		name.kind = 'q';
		CHECK(wb_idb_name_read(refused[index], &name) == EINVAL);
		CHECK(name.kind == 'q');
	}

	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++)
		CHECK(wb_idb_name_read(accepted[index], &name) == 0);
}

/* Walking the names of database 1 finds none of databases 10, 16 ("10") and 26 ("1a"). */
static void
test_names_walk(void)
{
	static const uint64_t databases[4] = { 1, 10, 0x10, 0x1a };
	struct wb_idb_table table;
	struct wb_idb_entry *entry;
	struct wb_idb_name name;
	struct wb_idb_name seen;
	char text[WB_IDB_NAME_MAX];
	char prefix[WB_IDB_NAME_MAX];
	size_t length;
	unsigned which;
	unsigned number;
	unsigned found;

	/* Ten leaves and a manifest for each database. */
	wb_idb_table_init(&table, 11);
	for (which = 0; which < 4U; which++) {
		for (number = 0; number <= 10U; number++) {
			memset(&name, 0, sizeof(name));
			name.kind = 'd';
			name.h = 5;
			name.k = 7;
			name.database = databases[which];
			name.number = number * 3U;
			if (number == 10U)
				name.kind = 'b';
			if (number == 10U)
				name.number = 0;
			wb_idb_name_write(&name, text);
			CHECK(wb_idb_entry_new(&table, (const unsigned char *)text, strlen(text), 0, &entry) == 0);
			CHECK(wb_idb_table_insert(&table, entry) == 0);
		}
	}

	/* The leaves of database 1 and no others. */
	memset(&name, 0, sizeof(name));
	name.kind = 'd';
	name.h = 5;
	name.k = 7;
	name.database = 1;
	wb_idb_name_prefix(&name, 3, prefix);
	length = strlen(prefix);
	found = 0;
	entry = wb_idb_table_from(&table, (const unsigned char *)prefix, length, 0);
	while (entry != NULL) {
		if (entry->key_length < length || memcmp(entry->key, prefix, length) != 0)
			break;
		memcpy(text, entry->key, entry->key_length);
		text[entry->key_length] = '\0';
		CHECK(wb_idb_name_read(text, &seen) == 0);
		CHECK(seen.database == 1);
		found++;
		entry = wb_idb_table_next(entry);
	}

	CHECK(found == 10U);
	wb_idb_table_release(&table);
}

/* Writes a varint as the description says: seven bits a byte, lowest first. */
static size_t
expected_varint(
	unsigned char *out,
	uint64_t value)
{
	size_t size;

	/* A byte with its top bit set while more follow. */
	size = 0;
	for (;;) {
		out[size] = (unsigned char)(value % 128U);
		value /= 128U;
		if (value == 0)
			break;
		out[size] = (unsigned char)(out[size] + 128U);
		size++;
	}

	/* Succeeded: the number of bytes. */
	return size + 1U;
}

/* Writes and reads varints at their edges, and refuses cut and long ones. */
static void
test_varints(void)
{
	static const uint64_t values[] = {
		0, 1, 127, 128, 255, 16383, 16384, 2097151, 2097152,
		UINT32_MAX, UINT64_C(0x7fffffffffffffff), UINT64_C(0x8000000000000000), UINT64_MAX
	};
	static const unsigned char long_zero[] = { 0x80, 0x00 };
	static const unsigned char long_one[] = { 0x81, 0x80, 0x00 };
	static const unsigned char tenth_two[] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02 };
	static const unsigned char tenth_more[] = { 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x81, 0x00 };
	static const unsigned char eleven[] = { 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01 };
	static const struct {
		const unsigned char *bytes;
		size_t length;
	} refused[] = {
		{ long_zero, sizeof(long_zero) },
		{ long_one, sizeof(long_one) },
		{ tenth_two, sizeof(tenth_two) },
		{ tenth_more, sizeof(tenth_more) },
		{ eleven, sizeof(eleven) }
	};
	unsigned char wanted[16];
	unsigned char written[WB_IDB_VARINT_MAX];
	unsigned char *copy;
	struct wb_buffer out;
	uint64_t value;
	size_t wanted_length;
	size_t length;
	size_t cut;
	size_t at;
	size_t index;

	wb_buffer_init(&out);
	for (index = 0; index < sizeof(values) / sizeof(values[0]); index++) {
		wanted_length = expected_varint(wanted, values[index]);
		length = wb_idb_varint_write(written, values[index]);
		CHECK(length == wanted_length && length <= WB_IDB_VARINT_MAX);
		CHECK(memcmp(written, wanted, length) == 0);

		/* Appended after what is there. */
		wb_buffer_clear(&out);
		CHECK(wb_buffer_append_byte(&out, 0x5a) == 0);
		CHECK(wb_idb_varint_append(&out, values[index]) == 0);
		CHECK(out.length == 1U + wanted_length);
		CHECK(memcmp(out.data + 1, wanted, wanted_length) == 0);

		/* Read back from a block of its exact size. */
		copy = malloc(wanted_length);
		if (copy == NULL)
			break;
		memcpy(copy, wanted, wanted_length);
		at = 0;
		value = 0;
		CHECK(wb_idb_varint_read(copy, wanted_length, &at, &value) == 0);
		CHECK(at == wanted_length && value == values[index]);

		/* Every cut is refused. */
		for (cut = 0; cut < wanted_length; cut++) {
			at = 0;
			CHECK(wb_idb_varint_read(copy, cut, &at, &value) == EINVAL);
		}

		free(copy);
	}

	/* Longer forms than needed and numbers past 64 bits. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		at = 0;
		CHECK(wb_idb_varint_read(refused[index].bytes, refused[index].length, &at, &value) == EINVAL);
	}

	wb_buffer_release(&out);
}

/* Makes a random index key: a number, a string, bytes or an array of them. */
static void
random_index_key(
	struct wb_idb_key_writer *writer)
{
	uint16_t units[4];
	unsigned char bytes[4];
	unsigned kind;
	unsigned length;
	unsigned index;

	/* A small alphabet, so that equal keys come up often enough. */
	length = (unsigned)(test_random() % 4U);
	for (index = 0; index < 4U; index++) {
		units[index] = (uint16_t)(test_random() % 3U == 0 ? 0x4000U : 'a' + test_random() % 3U);
		bytes[index] = (unsigned char)(test_random() % 3U * 100U);
	}

	wb_idb_key_writer_begin(writer);
	kind = (unsigned)(test_random() % 4U);
	if (kind == 0) {
		CHECK(wb_idb_key_writer_number(writer, (double)(test_random() % 1000U) - 500.0) == 0);
	} else if (kind == 1U) {
		CHECK(wb_idb_key_writer_string(writer, units, length) == 0);
	} else if (kind == 2U) {
		CHECK(wb_idb_key_writer_binary(writer, bytes, length) == 0);
	} else {
		CHECK(wb_idb_key_writer_array_open(writer) == 0);
		CHECK(wb_idb_key_writer_string(writer, units, length) == 0);
		CHECK(wb_idb_key_writer_number(writer, (double)length) == 0);
		CHECK(wb_idb_key_writer_array_close(writer) == 0);
	}

	CHECK(wb_idb_key_writer_end(writer) == 0);
}

/* Makes the keys of one index, ascending and each once. */
static void
random_run(
	struct test_run *run,
	uint32_t index)
{
	struct wb_idb_key_writer made;
	unsigned wanted;
	unsigned count;
	size_t place;
	int order;

	run->index = index;
	run->count = 0;
	wanted = 1U + (unsigned)(test_random() % TEST_RUN_KEYS_MAX);
	for (count = 0; count < wanted; count++) {
		random_index_key(&made);

		/* Its place among the keys gathered; an equal one is left out. */
		order = 1;
		for (place = 0; place < run->count; place++) {
			order = model_compare(run->keys[place].key.data, run->keys[place].key.length, made.key.data, made.key.length);
			if (order >= 0)
				break;
		}

		if (place < run->count && order == 0) {
			wb_idb_key_writer_release(&made);
			continue;
		}

		memmove(&run->keys[place + 1U], &run->keys[place], (run->count - place) * sizeof(run->keys[0]));
		run->keys[place] = made;
		run->count++;
	}
}

/* Frees the keys of a run. */
static void
release_run(
	struct test_run *run)
{
	size_t index;

	for (index = 0; index < run->count; index++)
		wb_idb_key_writer_release(&run->keys[index]);
	run->count = 0;
}

/* Reports whether a list is refused, checked from a block of its exact size. */
static int
bytes_refused(
	const unsigned char *bytes,
	size_t length)
{
	unsigned char *copy;
	int error;

	copy = malloc(length + 1U);
	if (copy == NULL)
		return 0;
	if (length != 0)
		memcpy(copy + 1, bytes, length);
	error = wb_idb_back_check(copy + 1, length);
	free(copy);

	/* Succeeded: whether it was refused. */
	return error == EINVAL;
}

/* The bytes of the sample record: index 2 with "t", index 5 with "a" and "b". */
static void
test_back_sample(void)
{
	static const unsigned char wanted[] = {
		0x02, 0x01, 0x30, 0x75, 0x00,
		0x05, 0x02, 0x30, 0x62, 0x00, 0x30, 0x63, 0x00
	};
	static const uint16_t texts[3] = { 't', 'a', 'b' };
	struct wb_idb_key_writer keys[3];
	struct wb_idb_key_writer twice[2];
	struct wb_idb_key_list list;
	struct wb_buffer out;
	size_t index;

	for (index = 0; index < 3U; index++) {
		wb_idb_key_writer_begin(&keys[index]);
		CHECK(wb_idb_key_writer_string(&keys[index], &texts[index], 1) == 0);
		CHECK(wb_idb_key_writer_end(&keys[index]) == 0);
	}

	/* The bytes, one run after another. */
	wb_buffer_init(&out);
	list.items = &keys[0];
	list.count = 1;
	list.capacity = 1;
	CHECK(wb_idb_back_append(&out, 2, &list) == 0);
	list.items = &keys[1];
	list.count = 2;
	CHECK(wb_idb_back_append(&out, 5, &list) == 0);
	CHECK(out.length == sizeof(wanted));
	CHECK(memcmp(out.data, wanted, sizeof(wanted)) == 0);
	CHECK(wb_idb_back_check(out.data, out.length) == 0);

	/* An empty list adds nothing; index 0 is none. */
	list.count = 0;
	CHECK(wb_idb_back_append(&out, 9, &list) == 0);
	CHECK(out.length == sizeof(wanted));
	list.count = 1;
	CHECK(wb_idb_back_append(&out, 0, &list) == EINVAL);

	/* Keys out of order, the same key twice, and a key not ended. */
	list.items = &keys[0];
	list.count = 2;
	CHECK(wb_idb_back_append(&out, 9, &list) == EINVAL);
	list.items = &keys[2];
	list.count = 1;
	CHECK(wb_idb_back_append(&out, 9, &list) == 0);
	CHECK(wb_idb_back_check(out.data, out.length) == 0);
	out.length = sizeof(wanted);
	twice[0] = keys[1];
	twice[1] = keys[1];
	list.items = twice;
	list.count = 2;
	CHECK(wb_idb_back_append(&out, 9, &list) == EINVAL);
	CHECK(out.length == sizeof(wanted));

	for (index = 0; index < 3U; index++)
		wb_idb_key_writer_release(&keys[index]);
	wb_buffer_release(&out);
}

/* Random lists written, read, compared with the test's own bytes and damaged. */
static void
test_back_random(void)
{
	static struct test_run runs[TEST_RUNS_MAX];
	static unsigned char wanted[64U * 1024U];
	struct wb_idb_key_list list;
	struct wb_idb_back_run run;
	struct wb_buffer out;
	const unsigned char *key;
	unsigned char *copy;
	size_t boundaries[TEST_RUNS_MAX];
	size_t key_length;
	size_t wanted_length;
	size_t run_count;
	size_t at;
	size_t key_at;
	size_t cut;
	size_t bit;
	size_t which;
	size_t number;
	uint32_t index;
	unsigned turn;
	int present;
	int allowed;
	int error;

	wb_buffer_init(&out);
	for (turn = 0; turn < 300U; turn++) {
		/* Runs of ascending index numbers, the last sometimes the largest. */
		run_count = 1U + (size_t)(test_random() % TEST_RUNS_MAX);
		index = 0;
		wanted_length = 0;
		wb_buffer_clear(&out);
		for (which = 0; which < run_count; which++) {
			index += 1U + (uint32_t)(test_random() % 300U);
			if (which + 1U == run_count && turn % 5U == 0)
				index = UINT32_MAX;
			random_run(&runs[which], index);
			list.items = runs[which].keys;
			list.count = runs[which].count;
			list.capacity = runs[which].count;
			CHECK(wb_idb_back_append(&out, index, &list) == 0);

			wanted_length += expected_varint(wanted + wanted_length, index);
			wanted_length += expected_varint(wanted + wanted_length, runs[which].count);
			for (number = 0; number < runs[which].count; number++) {
				memcpy(wanted + wanted_length, runs[which].keys[number].key.data, runs[which].keys[number].key.length);
				wanted_length += runs[which].keys[number].key.length;
			}

			boundaries[which] = wanted_length;
		}

		CHECK(out.length == wanted_length);
		CHECK(memcmp(out.data, wanted, wanted_length) == 0);
		CHECK(wb_idb_back_check(out.data, out.length) == 0);

		/* Walking gives the same indexes and keys. */
		at = 0;
		for (which = 0; which < run_count; which++) {
			CHECK(wb_idb_back_next(out.data, out.length, &at, &run, &present) == 0);
			CHECK(present && run.index == runs[which].index && run.count == runs[which].count);
			key_at = 0;
			for (number = 0; number < runs[which].count; number++) {
				CHECK(wb_idb_back_key(&run, &key_at, &key, &key_length, &present) == 0);
				CHECK(present && key_length == runs[which].keys[number].key.length);
				CHECK(memcmp(key, runs[which].keys[number].key.data, key_length) == 0);
			}

			CHECK(wb_idb_back_key(&run, &key_at, &key, &key_length, &present) == 0);
			CHECK(!present);
		}

		CHECK(wb_idb_back_next(out.data, out.length, &at, &run, &present) == 0);
		CHECK(!present);

		/* Cut anywhere but after a run, it is refused. */
		for (cut = 0; cut < wanted_length; cut++) {
			allowed = 0;
			for (which = 0; which + 1U < run_count; which++) {
				if (cut == boundaries[which])
					allowed = 1;
			}

			CHECK(bytes_refused(wanted, cut) == !allowed);
		}

		/* A byte after the end is refused. */
		for (number = 0; number < 4U; number++) {
			wanted[wanted_length] = (unsigned char)(number * 0x55U);
			CHECK(bytes_refused(wanted, wanted_length + 1U));
		}

		/* Every changed bit is read without going outside; only some are refused. */
		copy = malloc(wanted_length);
		for (bit = 0; copy != NULL && bit < wanted_length * 8U; bit++) {
			memcpy(copy, wanted, wanted_length);
			copy[bit / 8U] ^= (unsigned char)(1U << (bit % 8U));
			error = wb_idb_back_check(copy, wanted_length);
			CHECK(error == 0 || error == EINVAL);
		}

		free(copy);
		for (which = 0; which < run_count; which++)
			release_run(&runs[which]);
	}

	wb_buffer_release(&out);
}

/* Lists put together by hand that break one rule each. */
static void
test_back_refused(void)
{
	static const unsigned char descending_keys[] = { 0x01, 0x02, 0x30, 0x63, 0x00, 0x30, 0x62, 0x00 };
	static const unsigned char same_key[] = { 0x01, 0x02, 0x30, 0x62, 0x00, 0x30, 0x62, 0x00 };
	static const unsigned char same_index[] = { 0x01, 0x01, 0x30, 0x62, 0x00, 0x01, 0x01, 0x30, 0x63, 0x00 };
	static const unsigned char index_down[] = { 0x02, 0x01, 0x30, 0x62, 0x00, 0x01, 0x01, 0x30, 0x63, 0x00 };
	static const unsigned char no_keys[] = { 0x01, 0x00 };
	static const unsigned char index_zero[] = { 0x00, 0x01, 0x30, 0x62, 0x00 };
	static const unsigned char index_too_large[] = { 0x80, 0x80, 0x80, 0x80, 0x10, 0x01, 0x30, 0x62, 0x00 };
	static const unsigned char count_past[] = { 0x01, 0x7f, 0x30, 0x62, 0x00 };
	static const unsigned char minus_zero[] = { 0x01, 0x01, 0x10, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	static const unsigned char good[] = { 0x01, 0x01, 0x30, 0x62, 0x00, 0x02, 0x01, 0x30, 0x62, 0x00 };
	struct wb_idb_back_run run;
	size_t at;
	int present;

	CHECK(bytes_refused(descending_keys, sizeof(descending_keys)));
	CHECK(bytes_refused(same_key, sizeof(same_key)));
	CHECK(bytes_refused(same_index, sizeof(same_index)));
	CHECK(bytes_refused(index_down, sizeof(index_down)));
	CHECK(bytes_refused(no_keys, sizeof(no_keys)));
	CHECK(bytes_refused(index_zero, sizeof(index_zero)));
	CHECK(bytes_refused(index_too_large, sizeof(index_too_large)));
	CHECK(bytes_refused(count_past, sizeof(count_past)));
	CHECK(bytes_refused(minus_zero, sizeof(minus_zero)));
	CHECK(wb_idb_back_check(good, sizeof(good)) == 0);
	CHECK(bytes_refused(good, 0));
	CHECK(wb_idb_back_check(NULL, 0) == EINVAL);

	/* A place past the end is refused. */
	at = sizeof(good) + 1U;
	CHECK(wb_idb_back_next(good, sizeof(good), &at, &run, &present) == EINVAL);
	CHECK(!present);
}
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/* Gives the time of the monotonic clock in seconds. */
static double
seconds_now(void)
{
	struct timespec now;

	/* The monotonic clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: seconds with their fraction. */
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* Makes the key of a timed run: ascending, descending or a long shared beginning. */
static void
timed_key(
	unsigned char *out,
	size_t *length,
	unsigned kind,
	unsigned index)
{
	unsigned value;
	size_t at;

	/* Descending counts down, the others count up. */
	value = index;
	if (kind == 1U)
		value = TEST_TIMED_ENTRIES - index;

	/* A long shared beginning for the third kind. */
	at = 0;
	if (kind == 2U) {
		memset(out, 'a', 32);
		at = 32;
	}

	/* The number, high bytes first. */
	out[at] = (unsigned char)(value >> 24);
	out[at + 1U] = (unsigned char)(value >> 16);
	out[at + 2U] = (unsigned char)(value >> 8);
	out[at + 3U] = (unsigned char)value;
	*length = at + 4U;
}

/* Adds 200,000 entries in each order and reports the time of one. */
static void
test_table_time(void)
{
	static const char *const names[3] = { "ascending", "descending", "shared beginning" };
	struct wb_idb_table table;
	struct wb_idb_entry *entry;
	unsigned char key[TEST_KEY_MAX];
	size_t length;
	unsigned kind;
	unsigned index;
	double start;
	double each;
	int error;

	for (kind = 0; kind < 3U; kind++) {
		wb_idb_table_init(&table, 99);
		start = seconds_now();
		for (index = 0; index < TEST_TIMED_ENTRIES; index++) {
			timed_key(key, &length, kind, index);
			error = wb_idb_entry_new(&table, key, length, 8, &entry);
			if (error == 0)
				error = wb_idb_table_insert(&table, entry);
			if (error != 0)
				break;
		}

		each = (seconds_now() - start) / (double)TEST_TIMED_ENTRIES * 1e6;
		printf("table: %s: %.3f us an entry\n", names[kind], each);
		CHECK(error == 0);
		CHECK(table.count == TEST_TIMED_ENTRIES);
		CHECK(each <= 5.0);
		wb_idb_table_release(&table);
	}
}

/* Moves every entry from one table to another and counts the allocations. */
static void
test_table_moves(void)
{
	struct wb_idb_table from;
	struct wb_idb_table to;
	struct wb_idb_entry *entry;
	unsigned char key[TEST_KEY_MAX];
	size_t length;
	unsigned index;
	size_t moved;

	/* Two tables with the same keys mixed. */
	wb_idb_table_init(&from, 3);
	wb_idb_table_init(&to, 4);
	for (index = 0; index < 20000U; index++) {
		timed_key(key, &length, 2U, index);
		CHECK(wb_idb_entry_new(&from, key, length, 4, &entry) == 0);
		CHECK(wb_idb_table_insert(&from, entry) == 0);
	}

	for (index = 0; index < 20000U; index += 3U) {
		timed_key(key, &length, 0U, index);
		CHECK(wb_idb_entry_new(&to, key, length, 4, &entry) == 0);
		CHECK(wb_idb_table_insert(&to, entry) == 0);
	}

	/* Moving allocates nothing. */
	alloc_reset(0);
	moved = 0;
	for (;;) {
		entry = wb_idb_table_first(&from);
		if (entry == NULL)
			break;
		wb_idb_table_remove(&from, entry);
		CHECK(wb_idb_table_insert(&to, entry) == 0);
		moved++;
	}

	alloc_stop();
	CHECK(moved == 20000U);
	CHECK(alloc_call_count == 0);
	CHECK(from.count == 0 && from.bytes == 0);
	CHECK(to.count == 20000U + 6667U);
	wb_idb_table_release(&from);
	wb_idb_table_release(&to);
}

/* Fails each allocation of an entry in turn; nothing is left behind. */
static void
test_table_memory(void)
{
	struct wb_idb_table table;
	struct wb_idb_entry *entry;
	size_t live;
	int error;

	wb_idb_table_init(&table, 5);
	live = alloc_live_count;
	alloc_reset(1);
	error = wb_idb_entry_new(&table, (const unsigned char *)"key", 3, 8, &entry);
	alloc_stop();
	CHECK(error == ENOMEM);
	CHECK(entry == NULL);
	CHECK(alloc_live_count == live);
}

/* Fails each allocation of an append in turn; the list is left as it was. */
static void
test_back_memory(void)
{
	static struct wb_idb_key_writer keys[64];
	struct wb_idb_key_list list;
	struct wb_buffer out;
	uint16_t units[8];
	size_t live;
	size_t index;
	unsigned fail;
	int error;

	for (index = 0; index < 64U; index++) {
		for (fail = 0; fail < 8U; fail++)
			units[fail] = (uint16_t)('a' + index / (1U << fail) % 2U);
		units[0] = (uint16_t)index;
		wb_idb_key_writer_begin(&keys[index]);
		CHECK(wb_idb_key_writer_string(&keys[index], units, 8) == 0);
		CHECK(wb_idb_key_writer_end(&keys[index]) == 0);
	}

	list.items = keys;
	list.count = 64;
	list.capacity = 64;
	live = alloc_live_count;
	for (fail = 1; fail < 32U; fail++) {
		wb_buffer_init(&out);
		CHECK(wb_buffer_append_byte(&out, 0x5a) == 0);
		alloc_reset(fail);
		error = wb_idb_back_append(&out, 3, &list);
		alloc_stop();
		if (error == 0) {
			CHECK(wb_idb_back_check(out.data + 1, out.length - 1U) == 0);
			wb_buffer_release(&out);
			break;
		}

		CHECK(error == ENOMEM);
		CHECK(out.length == 1U && out.data[0] == 0x5a && out.data[1] == '\0');
		wb_buffer_release(&out);
	}

	CHECK(fail > 1U && fail < 32U);
	CHECK(alloc_live_count == live);
	for (index = 0; index < 64U; index++)
		wb_idb_key_writer_release(&keys[index]);
}

/* Allocates, or fails at the chosen call. */
void *
__wrap_malloc(
	size_t size)
{
	struct alloc_hdr *hdr;

	/* Fails at the call asked for. */
	if (alloc_hook_active) {
		alloc_call_count++;
		if (alloc_fail_at != 0 && alloc_call_count == alloc_fail_at)
			return NULL;
	}

	/* Puts the size ahead of the block. */
	hdr = (struct alloc_hdr *)__real_malloc(sizeof(*hdr) + size);
	if (hdr == NULL)
		return NULL;
	hdr->size = size;
	alloc_live_count++;

	/* Succeeded: the block after the header. */
	return (void *)(hdr + 1);
}

/* Allocates zeroed memory through the wrapped malloc. */
void *
__wrap_calloc(
	size_t nmemb,
	size_t size)
{
	void *ptr;

	/* Refuses an overflow, then clears. */
	if (nmemb != 0 && size > ((size_t)-1) / nmemb)
		return NULL;
	ptr = __wrap_malloc(nmemb * size);
	if (ptr != NULL)
		memset(ptr, 0, nmemb * size);

	/* Succeeded: the block, or NULL. */
	return ptr;
}

/* Grows a block, or fails at the chosen call. */
void *
__wrap_realloc(
	void *ptr,
	size_t size)
{
	struct alloc_hdr *hdr;

	/* A missing block is a plain allocation. */
	if (ptr == NULL)
		return __wrap_malloc(size);

	/* Fails at the call asked for. */
	if (alloc_hook_active) {
		alloc_call_count++;
		if (alloc_fail_at != 0 && alloc_call_count == alloc_fail_at)
			return NULL;
	}

	/* Keeps the size ahead of the block. */
	hdr = (struct alloc_hdr *)__real_realloc(((struct alloc_hdr *)ptr) - 1, sizeof(*hdr) + size);
	if (hdr == NULL)
		return NULL;
	hdr->size = size;

	/* Succeeded: the grown block. */
	return (void *)(hdr + 1);
}

/* Frees a block of the wrapped allocator. */
void
__wrap_free(
	void *ptr)
{
	/* A missing block is nothing. */
	if (ptr == NULL)
		return;
	alloc_live_count--;
	__real_free(((struct alloc_hdr *)ptr) - 1);
}

/* Starts counting anew, failing at call fail_at (0 for none). */
static void
alloc_reset(
	size_t fail_at)
{
	/* The live count goes on; only the counts of this run start over. */
	alloc_call_count = 0;
	alloc_fail_at = fail_at;
	alloc_hook_active = 1;
}

/* Stops failing and counting. */
static void
alloc_stop(void)
{
	/* The test's own allocations always succeed again. */
	alloc_hook_active = 0;
}
#endif
