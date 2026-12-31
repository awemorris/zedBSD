/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the IndexedDB catalogue and manifest records
 * (storage/indexed-catalogue and storage/indexed-manifest).
 *
 * Built twice by tests/browser-indexed-manifest-host-test.sh: with ASan and
 * UBSan (the frozen samples, damaged records, the rules of both records on the
 * reading and the writing side, random records, the sizes), and with
 * INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (the memory a record with a
 * lying count may take, and every N-th allocation failing).
 *
 * The test encodes records with its own encoder, taken from the description of
 * the format and not from the code under test, and compares bytes.  The
 * encoder writes whatever the structures say, wrong values included.
 */

#include "base/base.h"
#include "storage/indexed-catalogue.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-key.h"
#include "storage/indexed-manifest.h"
#include "storage/records.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The fixed values of the sample records. */
#define TEST_K			UINT64_C(0x0123456789abcdef)
#define TEST_K2			UINT64_C(0xfedcba9876543210)
#define TEST_MADE		UINT64_C(1798675200000)
#define TEST_DAY		20818U
#define TEST_SITE		"https://example.org"
#define TEST_OTHER		"https://a.example^https://b.example"

/* The next generated key at its largest: 2^53 + 1. */
#define TEST_NEXT_KEY_MAX	UINT64_C(9007199254740993)

/* The counts of a manifest the encoder may be told to write wrong. */
#define LIE_NONE		0
#define LIE_STORES		1
#define LIE_VALUES		2
#define LIE_INDEXES		3
#define LIE_LEAVES		4
#define LIE_STRINGS		5
#define LIE_DATABASES		6
#define LIE_ASIDE		7
#define LIE_UNITS		8

/* Counts of executed checks and failures. */
static unsigned test_checks;
static unsigned test_failures;

/* The count the encoder writes wrong, and the number it writes instead. */
static int test_lie;
static uint64_t test_lie_value;

#ifndef INDEXED_TEST_ALLOC_HOOK
/* The state of the xorshift64* generator; the test is single-threaded. */
static uint64_t test_rng_state = UINT64_C(0x9e3779b97f4a7c15);
#endif

/* A growing byte string of the test's own encoder. */
struct bytes {
	unsigned char *data;
	size_t length;
	size_t capacity;
};

/* One line of the sample file. */
struct sample {
	char name[32];
	unsigned char *bytes;
	size_t length;
};

#ifdef INDEXED_TEST_ALLOC_HOOK
/*
 * The header ahead of every wrapped allocation, so that realloc and free keep
 * the counts of live allocations right.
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
static size_t alloc_total_bytes;
static size_t alloc_call_count;
static size_t alloc_fail_at;

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
void __wrap_free(void *ptr);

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
	alloc_total_bytes += size;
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
	alloc_total_bytes += size;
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
	alloc_total_bytes = 0;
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
	alloc_fail_at = 0;
}
#endif

/* Records one check. */
static void
check(
	int condition,
	const char *what,
	const char *detail)
{
	/* Counts it, and says what failed. */
	test_checks++;
	if (!condition) {
		test_failures++;
		if (test_failures <= 40)
			printf("FAIL: %s (%s)\n", what, detail);
	}
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Gives the next random number. */
static uint64_t
random_next(void)
{
	uint64_t state;

	/* The xorshift64* step. */
	state = test_rng_state;
	state ^= state >> 12;
	state ^= state << 25;
	state ^= state >> 27;
	test_rng_state = state;
	return state * UINT64_C(0x2545f4914f6cdd1d);
}
#endif

/* Appends bytes to a test string, giving up on a failure. */
static void
put_bytes(
	struct bytes *out,
	const void *bytes,
	size_t length)
{
	/* Grows to fit. */
	if (out->length + length > out->capacity) {
		out->capacity = (out->length + length) * 2U + 64U;
		out->data = realloc(out->data, out->capacity);
		if (out->data == NULL)
			exit(2);
	}
	if (length != 0)
		memcpy(out->data + out->length, bytes, length);
	out->length += length;
}

/* Appends one byte. */
static void
put_byte(
	struct bytes *out,
	unsigned byte)
{
	unsigned char value;

	value = (unsigned char)byte;
	put_bytes(out, &value, 1);
}

/* Appends a number of count bytes, little-endian. */
static void
put_le(
	struct bytes *out,
	uint64_t value,
	unsigned count)
{
	unsigned index;

	for (index = 0;
	     index < count;
	     index++)
		put_byte(out, (unsigned)(value >> (8U * index)) & 0xffU);
}

/* Appends a varint. */
static void
put_varint(
	struct bytes *out,
	uint64_t value)
{
	/* Seven bits a byte, the top bit while more follow. */
	while (value >= 0x80U) {
		put_byte(out, (unsigned)(value & 0x7fU) | 0x80U);
		value >>= 7;
	}
	put_byte(out, (unsigned)value);
}

/* Appends a count, or the lie told in its place. */
static void
put_count(
	struct bytes *out,
	int which,
	uint64_t count)
{
	if (test_lie == which)
		count = test_lie_value;
	put_varint(out, count);
}

/* Appends a varint length and the bytes. */
static void
put_run(
	struct bytes *out,
	const void *bytes,
	size_t length)
{
	put_varint(out, length);
	put_bytes(out, bytes, length);
}

/* Appends a text: the number of units, then two bytes each, low first. */
static void
put_text(
	struct bytes *out,
	const struct wb_units *text)
{
	size_t index;

	put_count(out, LIE_UNITS, text->length);
	for (index = 0;
	     index < text->length;
	     index++)
		put_le(out, text->data[index], 2);
}

/* Gives the 64-bit FNV-1a of bytes. */
static uint64_t
fnv(
	const void *bytes,
	size_t length)
{
	const unsigned char *at;
	uint64_t hash;
	size_t index;

	at = (const unsigned char *)bytes;
	hash = UINT64_C(0xcbf29ce484222325);
	for (index = 0;
	     index < length;
	     index++)
		hash = (hash ^ at[index]) * UINT64_C(0x100000001b3);
	return hash;
}

/* Builds a whole record: header, checksum and the body. */
static void
make_record(
	struct bytes *out,
	unsigned kind,
	unsigned version,
	const struct bytes *body)
{
	static const unsigned char zero[8] = { 0 };
	uint64_t hash;
	size_t start;
	unsigned index;

	/* The header with a zero checksum, then the checksum over the whole. */
	start = out->length;
	put_bytes(out, "KLIDB\r\n", 8);
	put_le(out, kind, 4);
	put_le(out, version, 4);
	put_le(out, body->length, 8);
	put_bytes(out, zero, 8);
	put_bytes(out, body->data, body->length);
	hash = fnv(out->data + start, out->length - start);
	for (index = 0;
	     index < 8;
	     index++)
		out->data[start + 24U + index] = (unsigned char)(hash >> (8U * index));
}

/* Appends the body of a catalogue. */
static void
encode_catalogue(
	struct bytes *out,
	const struct wb_idb_catalogue *catalogue)
{
	const struct wb_idb_catalogue_database *database;
	const struct wb_idb_catalogue_aside *aside;
	uint64_t count;
	size_t index;

	put_le(out, catalogue->k, 8);
	put_le(out, catalogue->made, 8);
	put_le(out, catalogue->next, 8);
	put_le(out, catalogue->day, 4);
	count = catalogue->databases.count;
	if (test_lie == LIE_DATABASES)
		count = test_lie_value;
	put_le(out, count, 4);
	count = catalogue->aside.count;
	if (test_lie == LIE_ASIDE)
		count = test_lie_value;
	put_le(out, count, 4);
	put_le(out, 0, 4);
	put_run(out, catalogue->site.data, catalogue->site.length);
	for (index = 0;
	     index < catalogue->databases.count;
	     index++) {
		database = wb_vector_at(&catalogue->databases, index);
		put_varint(out, database->number);
		put_varint(out, database->used);
		put_text(out, &database->name);
	}
	for (index = 0;
	     index < catalogue->aside.count;
	     index++) {
		aside = wb_vector_at(&catalogue->aside, index);
		put_le(out, aside->k, 8);
		put_varint(out, aside->number);
		put_varint(out, aside->day);
		put_byte(out, aside->used_known ? 1U : 0U);
		if (aside->used_known)
			put_varint(out, aside->used);
	}
}

/* Appends a key path. */
static void
encode_path(
	struct bytes *out,
	const struct wb_idb_manifest_path *path)
{
	size_t index;

	put_byte(out, (unsigned)path->kind);
	if (path->kind == 2)
		put_count(out, LIE_STRINGS, path->strings.count);
	for (index = 0;
	     index < path->strings.count;
	     index++)
		put_text(out, wb_vector_at(&path->strings, index));
}

/* Appends a tree. */
static void
encode_tree(
	struct bytes *out,
	const struct wb_idb_manifest_tree *tree)
{
	const struct wb_idb_manifest_leaf *leaf;
	size_t index;

	put_count(out, LIE_LEAVES, tree->leaves.count);
	for (index = 0;
	     index < tree->leaves.count;
	     index++) {
		leaf = wb_vector_at(&tree->leaves, index);
		put_varint(out, leaf->number);
		put_varint(out, leaf->length);
		put_le(out, leaf->checksum, 8);
		put_varint(out, leaf->items);
		put_run(out, leaf->from.data, leaf->from.length);
	}
}

/* Appends one store. */
static void
encode_store(
	struct bytes *out,
	const struct wb_idb_manifest_store *store)
{
	const struct wb_idb_manifest_value *value;
	const struct wb_idb_manifest_index *index_entry;
	uint64_t previous;
	size_t index;

	put_varint(out, store->id);
	put_byte(out, store->auto_increment ? 1U : 0U);
	put_varint(out, store->next_key);
	put_text(out, &store->name);
	encode_path(out, &store->path);
	put_count(out, LIE_VALUES, store->values.count);
	previous = 0;
	for (index = 0;
	     index < store->values.count;
	     index++) {
		value = wb_vector_at(&store->values, index);
		put_varint(out, value->number - previous);
		put_varint(out, value->length);
		previous = value->number;
	}
	put_count(out, LIE_INDEXES, store->indexes.count);
	encode_tree(out, &store->data);
	encode_tree(out, &store->back);
	for (index = 0;
	     index < store->indexes.count;
	     index++) {
		index_entry = wb_vector_at(&store->indexes, index);
		put_varint(out, index_entry->id);
		put_byte(out, (index_entry->unique ? 1U : 0U) | (index_entry->multi_entry ? 2U : 0U));
		put_text(out, &index_entry->name);
		encode_path(out, &index_entry->path);
		encode_tree(out, &index_entry->tree);
	}
}

/* Appends the body of a manifest. */
static void
encode_manifest(
	struct bytes *out,
	const struct wb_idb_manifest *manifest)
{
	uint64_t count;
	size_t index;

	put_le(out, manifest->k, 8);
	put_le(out, manifest->made, 8);
	put_le(out, manifest->number, 8);
	put_le(out, manifest->generation, 8);
	put_le(out, manifest->version, 8);
	put_le(out, manifest->log_start, 8);
	put_le(out, manifest->log_before, 8);
	put_le(out, manifest->next_leaf, 8);
	put_le(out, manifest->next_value, 8);
	put_le(out, manifest->next_store, 4);
	put_le(out, manifest->next_index, 4);
	count = manifest->stores.count;
	if (test_lie == LIE_STORES)
		count = test_lie_value;
	put_le(out, count, 4);
	put_le(out, 0, 4);
	put_run(out, manifest->site.data, manifest->site.length);
	put_text(out, &manifest->name);
	for (index = 0;
	     index < manifest->stores.count;
	     index++)
		encode_store(out, wb_vector_at(&manifest->stores, index));
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Gives the whole record of a catalogue by the test's encoder. */
static void
record_catalogue(
	struct bytes *out,
	const struct wb_idb_catalogue *catalogue,
	unsigned version)
{
	struct bytes body = { NULL, 0, 0 };

	encode_catalogue(&body, catalogue);
	out->length = 0;
	make_record(out, 0x43U, version, &body);
	free(body.data);
}

/* Gives the whole record of a manifest by the test's encoder. */
static void
record_manifest(
	struct bytes *out,
	const struct wb_idb_manifest *manifest,
	unsigned version)
{
	struct bytes body = { NULL, 0, 0 };

	encode_manifest(&body, manifest);
	out->length = 0;
	make_record(out, 0x4dU, version, &body);
	free(body.data);
}

#endif

/* Makes a text of ASCII characters. */
static void
units_of(
	struct wb_units *units,
	const char *text)
{
	uint16_t unit;

	wb_units_init(units);
	while (*text != '\0') {
		unit = (uint16_t)(unsigned char)*text;
		if (wb_units_append(units, &unit, 1) != 0)
			exit(2);
		text++;
	}
}

/* Starts a catalogue with its head. */
static void
catalogue_head(
	struct wb_idb_catalogue *catalogue,
	const char *site,
	uint64_t k,
	uint64_t next)
{
	wb_idb_catalogue_init(catalogue);
	if (wb_buffer_append_string(&catalogue->site, site) != 0)
		exit(2);
	catalogue->k = k;
	catalogue->made = TEST_MADE;
	catalogue->next = next;
	catalogue->day = TEST_DAY;
}

/* Adds a database of ASCII name through the module. */
static int
add_named(
	struct wb_idb_catalogue *catalogue,
	uint64_t number,
	const char *name,
	uint64_t used)
{
	struct wb_units units;
	int error;

	units_of(&units, name);
	error = wb_idb_catalogue_add(catalogue, number, units.data, units.length, used);
	wb_units_release(&units);
	return error;
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Appends a database entry as it stands, order and rules unchecked. */
static struct wb_idb_catalogue_database *
raw_database(
	struct wb_idb_catalogue *catalogue,
	uint64_t number,
	const char *name)
{
	struct wb_idb_catalogue_database entry;

	memset(&entry, 0, sizeof(entry));
	entry.number = number;
	units_of(&entry.name, name);
	if (wb_vector_push(&catalogue->databases, &entry) != 0)
		exit(2);
	return wb_vector_at(&catalogue->databases, catalogue->databases.count - 1U);
}

/* Appends an entry set aside as it stands. */
static struct wb_idb_catalogue_aside *
raw_aside(
	struct wb_idb_catalogue *catalogue,
	uint64_t k,
	uint64_t number)
{
	struct wb_idb_catalogue_aside entry;

	memset(&entry, 0, sizeof(entry));
	entry.k = k;
	entry.number = number;
	entry.day = TEST_DAY;
	if (wb_vector_push(&catalogue->aside, &entry) != 0)
		exit(2);
	return wb_vector_at(&catalogue->aside, catalogue->aside.count - 1U);
}

#endif

/* The catalogues of the samples. */
#ifndef INDEXED_TEST_ALLOC_HOOK
/* The sample catalogue-empty. */
static void
sample_catalogue_empty(
	struct wb_idb_catalogue *catalogue)
{
	catalogue_head(catalogue, TEST_SITE, TEST_K, 1);
}

#endif

/* The sample catalogue. */
static void
sample_catalogue(
	struct wb_idb_catalogue *catalogue)
{
	catalogue_head(catalogue, TEST_SITE, TEST_K, 9);

	/* Added out of order; the module keeps the order. */
	check(add_named(catalogue, 3, "notes", 4096) == 0, "catalogue", "add 3");
	check(add_named(catalogue, 1, "", 0) == 0, "catalogue", "add 1");
	check(wb_idb_catalogue_set_aside(catalogue, TEST_K2, 1, TEST_DAY, 0, 12345) == 0, "catalogue", "aside other");
	check(wb_idb_catalogue_set_aside(catalogue, TEST_K, 2, TEST_DAY - 3U, 1, 70000) == 0, "catalogue", "aside own");
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* The sample catalogue-names: an opaque-origin key and an unpaired surrogate in a name. */
static void
sample_catalogue_names(
	struct wb_idb_catalogue *catalogue)
{
	static const uint16_t japanese[3] = { 0x65e5, 0x672c, 0xd800 };

	catalogue_head(catalogue, TEST_OTHER, TEST_K2, 301);
	check(add_named(catalogue, 1, "", 0) == 0, "catalogue-names", "add 1");
	check(wb_idb_catalogue_add(catalogue, 300, japanese, 3, UINT64_C(1) << 33) == 0, "catalogue-names", "add 300");
}

#endif

/* Adds a store to a manifest. */
static struct wb_idb_manifest_store *
add_store(
	struct wb_idb_manifest *manifest,
	uint32_t id,
	const char *name)
{
	struct wb_idb_manifest_store store;

	memset(&store, 0, sizeof(store));
	store.id = id;
	store.next_key = 1;
	units_of(&store.name, name);
	wb_vector_init(&store.path.strings, sizeof(struct wb_units));
	wb_vector_init(&store.values, sizeof(struct wb_idb_manifest_value));
	wb_vector_init(&store.indexes, sizeof(struct wb_idb_manifest_index));
	wb_vector_init(&store.data.leaves, sizeof(struct wb_idb_manifest_leaf));
	wb_vector_init(&store.back.leaves, sizeof(struct wb_idb_manifest_leaf));
	if (wb_vector_push(&manifest->stores, &store) != 0)
		exit(2);
	return wb_vector_at(&manifest->stores, manifest->stores.count - 1U);
}

/* Adds an index to a store. */
static struct wb_idb_manifest_index *
add_index(
	struct wb_idb_manifest_store *store,
	uint32_t id,
	const char *name)
{
	struct wb_idb_manifest_index index;

	memset(&index, 0, sizeof(index));
	index.id = id;
	units_of(&index.name, name);
	wb_vector_init(&index.path.strings, sizeof(struct wb_units));
	wb_vector_init(&index.tree.leaves, sizeof(struct wb_idb_manifest_leaf));
	if (wb_vector_push(&store->indexes, &index) != 0)
		exit(2);
	return wb_vector_at(&store->indexes, store->indexes.count - 1U);
}

/* Adds a string to a key path, setting its kind. */
static void
add_string(
	struct wb_idb_manifest_path *path,
	int kind,
	const char *text)
{
	struct wb_units units;

	path->kind = kind;
	units_of(&units, text);
	if (wb_vector_push(&path->strings, &units) != 0)
		exit(2);
}

/* Adds a value alive. */
static void
add_value(
	struct wb_idb_manifest_store *store,
	uint64_t number,
	uint64_t length)
{
	struct wb_idb_manifest_value value;

	value.number = number;
	value.length = length;
	if (wb_vector_push(&store->values, &value) != 0)
		exit(2);
}

/* Adds a leaf with a separating key of the bytes given. */
static struct wb_idb_manifest_leaf *
add_leaf(
	struct wb_idb_manifest_tree *tree,
	uint64_t number,
	uint64_t length,
	uint64_t checksum,
	uint64_t items,
	const void *from,
	size_t from_length)
{
	struct wb_idb_manifest_leaf leaf;

	memset(&leaf, 0, sizeof(leaf));
	leaf.number = number;
	leaf.length = length;
	leaf.checksum = checksum;
	leaf.items = items;
	wb_buffer_init(&leaf.from);
	if (wb_buffer_append(&leaf.from, from, from_length) != 0)
		exit(2);
	if (wb_vector_push(&tree->leaves, &leaf) != 0)
		exit(2);
	return wb_vector_at(&tree->leaves, tree->leaves.count - 1U);
}

/* Starts a manifest with its head. */
static void
manifest_head(
	struct wb_idb_manifest *manifest,
	uint64_t number,
	uint64_t generation,
	uint64_t version,
	uint64_t log_start,
	uint64_t log_before,
	uint64_t next_leaf,
	uint64_t next_value,
	uint32_t next_store,
	uint32_t next_index)
{
	wb_idb_manifest_init(manifest);
	if (wb_buffer_append_string(&manifest->site, TEST_SITE) != 0)
		exit(2);
	units_of(&manifest->name, "notes");
	manifest->k = TEST_K;
	manifest->made = TEST_MADE;
	manifest->number = number;
	manifest->generation = generation;
	manifest->version = version;
	manifest->log_start = log_start;
	manifest->log_before = log_before;
	manifest->next_leaf = next_leaf;
	manifest->next_value = next_value;
	manifest->next_store = next_store;
	manifest->next_index = next_index;
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* The sample manifest-empty. */
static void
sample_manifest_empty(
	struct wb_idb_manifest *manifest)
{
	manifest_head(manifest, 1, 1, 1, 1, UINT64_C(0x1122334455667788), 1, 1, 1, 1);
}

#endif

/* The sample manifest: every shape a store, an index and a tree can take. */
static void
sample_manifest(
	struct wb_idb_manifest *manifest)
{
	/* The first four bytes of the key of the number 500, which separates the second data leaf. */
	static const unsigned char separator[4] = { 0x10, 0xc0, 0x7f, 0x40 };
	struct wb_idb_manifest_store *store;
	struct wb_idb_manifest_index *index;

	manifest_head(manifest, 3, 7, 2, 12, UINT64_C(0x99aabbccddeeff00), 9, 201, 4, 7);
	add_store(manifest, 1, "plain");
	store = add_store(manifest, 3, "docs");
	store->auto_increment = 1;
	store->next_key = 42;
	add_string(&store->path, 1, "id");
	add_value(store, 4, 40000);
	add_value(store, 6, 50000);
	add_value(store, 200, 16U * 1024U * 1024U + 5U);
	add_leaf(&store->data, 2, 131072, UINT64_C(0x0102030405060708), 500, "", 0);
	add_leaf(&store->data, 7, 200, UINT64_C(0x1112131415161718), 3, separator, sizeof(separator));
	add_leaf(&store->back, 3, 90, UINT64_C(0x2122232425262728), 2, "", 0);
	index = add_index(store, 2, "by title");
	index->unique = 1;
	add_string(&index->path, 1, "title");
	add_leaf(&index->tree, 8, 88, 9, 2, "", 0);
	index = add_index(store, 5, "");
	index->multi_entry = 1;
	add_string(&index->path, 1, "tags");
	index = add_index(store, 6, "pair");
	add_string(&index->path, 2, "a");
	add_string(&index->path, 2, "");
	add_string(&index->path, 2, "b.c");
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Tells whether two texts are the same units. */
static int
same_units(
	const struct wb_units *left,
	const struct wb_units *right)
{
	if (left->length != right->length)
		return 0;
	return left->length == 0 || memcmp(left->data, right->data, left->length * sizeof(uint16_t)) == 0;
}

/* Tells whether two buffers hold the same bytes. */
static int
same_buffer(
	const struct wb_buffer *left,
	const struct wb_buffer *right)
{
	if (left->length != right->length)
		return 0;
	return left->length == 0 || memcmp(left->data, right->data, left->length) == 0;
}

/* Tells whether two catalogues say the same. */
static int
same_catalogue(
	const struct wb_idb_catalogue *left,
	const struct wb_idb_catalogue *right)
{
	const struct wb_idb_catalogue_database *first;
	const struct wb_idb_catalogue_database *second;
	const struct wb_idb_catalogue_aside *one;
	const struct wb_idb_catalogue_aside *two;
	size_t index;

	if (!same_buffer(&left->site, &right->site))
		return 0;
	if (left->k != right->k || left->made != right->made || left->next != right->next || left->day != right->day)
		return 0;
	if (left->databases.count != right->databases.count || left->aside.count != right->aside.count)
		return 0;
	for (index = 0;
	     index < left->databases.count;
	     index++) {
		first = wb_vector_at(&left->databases, index);
		second = wb_vector_at(&right->databases, index);
		if (first->number != second->number || first->used != second->used || !same_units(&first->name, &second->name))
			return 0;
	}
	for (index = 0;
	     index < left->aside.count;
	     index++) {
		one = wb_vector_at(&left->aside, index);
		two = wb_vector_at(&right->aside, index);
		if (one->k != two->k || one->number != two->number || one->day != two->day)
			return 0;
		if (one->used_known != two->used_known || (one->used_known && one->used != two->used))
			return 0;
	}
	return 1;
}

/* Tells whether two key paths say the same. */
static int
same_path(
	const struct wb_idb_manifest_path *left,
	const struct wb_idb_manifest_path *right)
{
	size_t index;

	if (left->kind != right->kind || left->strings.count != right->strings.count)
		return 0;
	for (index = 0;
	     index < left->strings.count;
	     index++) {
		if (!same_units(wb_vector_at(&left->strings, index), wb_vector_at(&right->strings, index)))
			return 0;
	}
	return 1;
}

/* Tells whether two trees list the same leaves. */
static int
same_tree(
	const struct wb_idb_manifest_tree *left,
	const struct wb_idb_manifest_tree *right)
{
	const struct wb_idb_manifest_leaf *first;
	const struct wb_idb_manifest_leaf *second;
	size_t index;

	if (left->leaves.count != right->leaves.count)
		return 0;
	for (index = 0;
	     index < left->leaves.count;
	     index++) {
		first = wb_vector_at(&left->leaves, index);
		second = wb_vector_at(&right->leaves, index);
		if (first->number != second->number || first->length != second->length)
			return 0;
		if (first->checksum != second->checksum || first->items != second->items)
			return 0;
		if (!same_buffer(&first->from, &second->from))
			return 0;
	}
	return 1;
}

/* Tells whether two manifests say the same; with_leaves 0 expects the right one to have none. */
static int
same_manifest(
	const struct wb_idb_manifest *left,
	const struct wb_idb_manifest *right,
	int with_leaves)
{
	const struct wb_idb_manifest_store *first;
	const struct wb_idb_manifest_store *second;
	const struct wb_idb_manifest_index *one;
	const struct wb_idb_manifest_index *two;
	const struct wb_idb_manifest_value *value;
	const struct wb_idb_manifest_value *other;
	size_t index;
	size_t at;

	if (!same_buffer(&left->site, &right->site) || !same_units(&left->name, &right->name))
		return 0;
	if (left->k != right->k || left->made != right->made || left->number != right->number)
		return 0;
	if (left->generation != right->generation || left->version != right->version)
		return 0;
	if (left->log_start != right->log_start || left->log_before != right->log_before)
		return 0;
	if (left->next_leaf != right->next_leaf || left->next_value != right->next_value)
		return 0;
	if (left->next_store != right->next_store || left->next_index != right->next_index)
		return 0;
	if (left->stores.count != right->stores.count)
		return 0;
	for (index = 0;
	     index < left->stores.count;
	     index++) {
		first = wb_vector_at(&left->stores, index);
		second = wb_vector_at(&right->stores, index);
		if (first->id != second->id || first->auto_increment != second->auto_increment || first->next_key != second->next_key)
			return 0;
		if (!same_units(&first->name, &second->name) || !same_path(&first->path, &second->path))
			return 0;
		if (first->values.count != second->values.count || first->indexes.count != second->indexes.count)
			return 0;
		for (at = 0;
		     at < first->values.count;
		     at++) {
			value = wb_vector_at(&first->values, at);
			other = wb_vector_at(&second->values, at);
			if (value->number != other->number || value->length != other->length)
				return 0;
		}
		if (with_leaves) {
			if (!same_tree(&first->data, &second->data) || !same_tree(&first->back, &second->back))
				return 0;
		} else {
			if (second->data.leaves.count != 0 || second->back.leaves.count != 0)
				return 0;
		}
		for (at = 0;
		     at < first->indexes.count;
		     at++) {
			one = wb_vector_at(&first->indexes, at);
			two = wb_vector_at(&second->indexes, at);
			if (one->id != two->id || one->unique != two->unique || one->multi_entry != two->multi_entry)
				return 0;
			if (!same_units(&one->name, &two->name) || !same_path(&one->path, &two->path))
				return 0;
			if (with_leaves) {
				if (!same_tree(&one->tree, &two->tree))
					return 0;
			} else {
				if (two->tree.leaves.count != 0)
					return 0;
			}
		}
	}
	return 1;
}

/* Reads the sample file into samples, giving how many it holds. */
static size_t
load_samples(
	const char *path,
	struct sample *samples,
	size_t limit)
{
	static char line[1048576];
	FILE *file;
	char *space;
	char *at;
	size_t count;
	size_t length;
	unsigned value;

	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	count = 0;
	while (count < limit && fgets(line, sizeof(line), file) != NULL) {
		if (line[0] == '#' || line[0] == '\n')
			continue;
		space = strchr(line, ' ');
		if (space == NULL)
			continue;
		*space = '\0';
		if (strlen(line) >= sizeof(samples[count].name))
			continue;
		memcpy(samples[count].name, line, strlen(line) + 1U);
		at = space + 1;
		length = 0;
		samples[count].bytes = malloc(strlen(at) / 2U + 1U);
		if (samples[count].bytes == NULL)
			exit(2);
		while (sscanf(at, "%2x", &value) == 1) {
			samples[count].bytes[length] = (unsigned char)value;
			length++;
			at += 2;
		}
		samples[count].length = length;
		count++;
	}
	fclose(file);
	return count;
}

/* Gives the sample of a name. */
static const struct sample *
find_sample(
	const struct sample *samples,
	size_t count,
	const char *name)
{
	size_t index;

	for (index = 0;
	     index < count;
	     index++) {
		if (strcmp(samples[index].name, name) == 0)
			return &samples[index];
	}
	return NULL;
}

/* One catalogue sample: the writer gives its bytes and the reader its contents. */
static void
check_catalogue_sample(
	const struct sample *samples,
	size_t count,
	const char *name,
	void (*describe)(struct wb_idb_catalogue *catalogue))
{
	const struct sample *sample;
	struct wb_idb_catalogue expected;
	struct wb_idb_catalogue read;
	struct bytes mine = { NULL, 0, 0 };
	struct wb_buffer out;
	int error;

	sample = find_sample(samples, count, name);
	check(sample != NULL, name, "present");
	if (sample == NULL)
		return;
	describe(&expected);
	record_catalogue(&mine, &expected, 1);
	check(mine.length == sample->length && memcmp(mine.data, sample->bytes, mine.length) == 0, name, "test encoder");
	wb_buffer_init(&out);
	check(wb_buffer_append(&out, "before", 6) == 0, name, "prefix");
	error = wb_idb_catalogue_write(&expected, &out);
	check(error == 0, name, "write");
	check(out.length == sample->length + 6U && memcmp(out.data + 6, sample->bytes, sample->length) == 0, name, "bytes");
	wb_buffer_release(&out);
	wb_idb_catalogue_init(&read);
	error = wb_idb_catalogue_read(sample->bytes, sample->length, &read);
	check(error == 0, name, "read");
	check(same_catalogue(&expected, &read), name, "contents");
	wb_idb_catalogue_release(&read);
	wb_idb_catalogue_release(&expected);
	free(mine.data);
}

/* One manifest sample. */
static void
check_manifest_sample(
	const struct sample *samples,
	size_t count,
	const char *name,
	void (*describe)(struct wb_idb_manifest *manifest))
{
	const struct sample *sample;
	struct wb_idb_manifest expected;
	struct wb_idb_manifest read;
	struct bytes mine = { NULL, 0, 0 };
	struct wb_buffer out;
	int error;

	sample = find_sample(samples, count, name);
	check(sample != NULL, name, "present");
	if (sample == NULL)
		return;
	describe(&expected);
	record_manifest(&mine, &expected, 1);
	check(mine.length == sample->length && memcmp(mine.data, sample->bytes, mine.length) == 0, name, "test encoder");
	wb_buffer_init(&out);
	check(wb_buffer_append(&out, "before", 6) == 0, name, "prefix");
	error = wb_idb_manifest_write(&expected, &out);
	check(error == 0, name, "write");
	check(out.length == sample->length + 6U && memcmp(out.data + 6, sample->bytes, sample->length) == 0, name, "bytes");
	wb_buffer_release(&out);
	wb_idb_manifest_init(&read);
	error = wb_idb_manifest_read(sample->bytes, sample->length, &read);
	check(error == 0, name, "read");
	check(same_manifest(&expected, &read, 1), name, "contents");
	wb_idb_manifest_release(&read);
	wb_idb_manifest_release(&expected);
	free(mine.data);
}

/* Reads a record of either kind, giving the answer and checking that nothing is left on failure. */
static int
read_either(
	unsigned kind,
	const unsigned char *bytes,
	size_t length)
{
	struct wb_idb_catalogue catalogue;
	struct wb_idb_manifest manifest;
	int error;

	if (kind == 0x43U) {
		wb_idb_catalogue_init(&catalogue);
		error = wb_idb_catalogue_read(bytes, length, &catalogue);
		if (error != 0)
			check(catalogue.site.length == 0 && catalogue.databases.count == 0 && catalogue.aside.count == 0, "read", "left empty");
		wb_idb_catalogue_release(&catalogue);
		return error;
	}
	wb_idb_manifest_init(&manifest);
	error = wb_idb_manifest_read(bytes, length, &manifest);
	if (error != 0)
		check(manifest.site.length == 0 && manifest.name.length == 0 && manifest.stores.count == 0, "read", "left empty");
	wb_idb_manifest_release(&manifest);
	return error;
}

/* Reads a body of the test's own inside a record, from a block of exactly its size. */
static int
read_body(
	unsigned kind,
	unsigned version,
	const struct bytes *body)
{
	struct bytes record = { NULL, 0, 0 };
	unsigned char *copy;
	int error;

	make_record(&record, kind, version, body);
	copy = malloc(record.length);
	if (copy == NULL)
		exit(2);
	memcpy(copy, record.data, record.length);
	error = read_either(kind, copy, record.length);
	free(copy);
	free(record.data);
	return error;
}

/* The samples: written byte for byte, read back, and a newer version left alone. */
static void
test_samples(
	const struct sample *samples,
	size_t count)
{
	static const char *const newer[2] = { "catalogue-version-2", "manifest-version-2" };
	const struct sample *sample;
	unsigned index;

	check_catalogue_sample(samples, count, "catalogue-empty", sample_catalogue_empty);
	check_catalogue_sample(samples, count, "catalogue", sample_catalogue);
	check_catalogue_sample(samples, count, "catalogue-names", sample_catalogue_names);
	check_manifest_sample(samples, count, "manifest-empty", sample_manifest_empty);
	check_manifest_sample(samples, count, "manifest", sample_manifest);
	for (index = 0;
	     index < 2;
	     index++) {
		sample = find_sample(samples, count, newer[index]);
		check(sample != NULL, newer[index], "present");
		if (sample == NULL)
			continue;
		check(read_either(index == 0 ? 0x43U : 0x4dU, sample->bytes, sample->length) == ENOTSUP, newer[index], "newer version");
	}
}

/* Every bit flip, truncation and one byte more of every sample of C and M is damage. */
static void
test_damage(
	const struct sample *samples,
	size_t count)
{
	unsigned char *copy;
	unsigned char *cut;
	size_t index;
	size_t bit;
	size_t length;
	unsigned kind;
	unsigned cases;
	unsigned newer;
	int error;

	cases = 0;
	newer = 0;
	for (index = 0;
	     index < count;
	     index++) {
		if (strncmp(samples[index].name, "catalogue", 9) == 0)
			kind = 0x43U;
		else if (strncmp(samples[index].name, "manifest", 8) == 0)
			kind = 0x4dU;
		else
			continue;
		copy = malloc(samples[index].length + 1U);
		if (copy == NULL)
			exit(2);
		for (bit = 0;
		     bit < samples[index].length * 8U;
		     bit++) {
			memcpy(copy, samples[index].bytes, samples[index].length);
			copy[bit / 8U] ^= (unsigned char)(1U << (bit % 8U));
			error = read_either(kind, copy, samples[index].length);
			check(error == EINVAL, samples[index].name, "bit flip");
			if (error == ENOTSUP)
				newer++;
			cases++;
		}
		for (length = 0;
		     length < samples[index].length;
		     length++) {
			cut = malloc(length == 0 ? 1U : length);
			if (cut == NULL)
				exit(2);
			memcpy(cut, samples[index].bytes, length);
			error = read_either(kind, cut, length);
			check(error == EINVAL, samples[index].name, "truncation");
			if (error == ENOTSUP)
				newer++;
			cases++;
			free(cut);
		}
		memcpy(copy, samples[index].bytes, samples[index].length);
		copy[samples[index].length] = 0;
		check(read_either(kind, copy, samples[index].length + 1U) == EINVAL, samples[index].name, "one byte more");
		cases++;
		free(copy);
	}
	check(newer == 0, "damage", "no newer version");
	printf("damaged samples: %u cases\n", cases);
}

/* Expects a catalogue of wrong values to be refused when read and when written. */
static void
refused_catalogue(
	struct wb_idb_catalogue *catalogue,
	const char *what)
{
	struct bytes body = { NULL, 0, 0 };
	struct wb_buffer out;
	int error;

	encode_catalogue(&body, catalogue);
	check(read_body(0x43U, 1, &body) == EINVAL, what, "read refuses");
	wb_buffer_init(&out);
	check(wb_buffer_append(&out, "keep", 4) == 0, what, "prefix");
	error = wb_idb_catalogue_write(catalogue, &out);
	check(error == EINVAL, what, "write refuses");
	check(out.length == 4, what, "buffer unchanged");
	wb_buffer_release(&out);
	free(body.data);
	wb_idb_catalogue_release(catalogue);
}

/* Expects a manifest of wrong values to be refused when read and when written. */
static void
refused_manifest(
	struct wb_idb_manifest *manifest,
	const char *what)
{
	struct bytes body = { NULL, 0, 0 };
	struct wb_buffer out;
	int error;

	encode_manifest(&body, manifest);
	check(read_body(0x4dU, 1, &body) == EINVAL, what, "read refuses");
	wb_buffer_init(&out);
	check(wb_buffer_append(&out, "keep", 4) == 0, what, "prefix");
	error = wb_idb_manifest_write(manifest, &out);
	check(error == EINVAL, what, "write refuses");
	check(out.length == 4, what, "buffer unchanged");
	wb_buffer_release(&out);
	free(body.data);
	wb_idb_manifest_release(manifest);
}

/* Expects a manifest to be taken both ways. */
static void
taken_manifest(
	struct wb_idb_manifest *manifest,
	const char *what)
{
	struct bytes body = { NULL, 0, 0 };
	struct wb_buffer out;

	encode_manifest(&body, manifest);
	check(read_body(0x4dU, 1, &body) == 0, what, "read takes");
	wb_buffer_init(&out);
	check(wb_idb_manifest_write(manifest, &out) == 0, what, "write takes");
	wb_buffer_release(&out);
	free(body.data);
	wb_idb_manifest_release(manifest);
}

/* Gives the store "docs" of the sample manifest. */
static struct wb_idb_manifest_store *
docs(
	struct wb_idb_manifest *manifest)
{
	return wb_vector_at(&manifest->stores, 1);
}

/* Gives an index of the docs store of the sample manifest. */
static struct wb_idb_manifest_index *
docs_index(
	struct wb_idb_manifest *manifest,
	size_t at)
{
	return wb_vector_at(&docs(manifest)->indexes, at);
}

/* The rules of the catalogue. */
static void
test_catalogue_rules(void)
{
	static const int which[6] = { LIE_DATABASES, LIE_DATABASES, LIE_ASIDE, LIE_ASIDE, LIE_UNITS, LIE_UNITS };
	static const uint64_t lies[6] = { 1, 3, 1, UINT32_MAX, UINT64_C(1) << 63, 1000 };
	struct wb_idb_catalogue catalogue;
	struct wb_idb_catalogue_database *database;
	struct bytes body = { NULL, 0, 0 };
	unsigned index;

	sample_catalogue(&catalogue);
	catalogue.site.length = 0;
	refused_catalogue(&catalogue, "empty site");
	sample_catalogue(&catalogue);
	catalogue.next = 0;
	refused_catalogue(&catalogue, "next 0");
	sample_catalogue(&catalogue);
	catalogue.next = 3;
	refused_catalogue(&catalogue, "number at next");
	sample_catalogue(&catalogue);
	database = wb_vector_at(&catalogue.databases, 0);
	database->number = 0;
	refused_catalogue(&catalogue, "number 0");
	sample_catalogue(&catalogue);
	raw_database(&catalogue, 2, "late");
	refused_catalogue(&catalogue, "not ascending");
	sample_catalogue(&catalogue);
	raw_database(&catalogue, 3, "twice");
	refused_catalogue(&catalogue, "number twice");
	sample_catalogue(&catalogue);
	raw_database(&catalogue, 5, "notes");
	refused_catalogue(&catalogue, "name twice");
	sample_catalogue(&catalogue);
	raw_database(&catalogue, 5, "");
	refused_catalogue(&catalogue, "empty name twice");
	sample_catalogue(&catalogue);
	raw_aside(&catalogue, TEST_K2, 1);
	refused_catalogue(&catalogue, "pair twice");
	sample_catalogue(&catalogue);
	raw_aside(&catalogue, TEST_K, 5);
	refused_catalogue(&catalogue, "aside not ascending by k");
	sample_catalogue(&catalogue);
	raw_aside(&catalogue, TEST_K2, 0);
	refused_catalogue(&catalogue, "aside number 0");
	sample_catalogue(&catalogue);
	raw_aside(&catalogue, UINT64_C(0xffffffffffffffff), 3);
	raw_aside(&catalogue, UINT64_C(0xffffffffffffffff), 2);
	refused_catalogue(&catalogue, "aside not ascending by number");
	catalogue_head(&catalogue, TEST_SITE, TEST_K, 9);
	raw_aside(&catalogue, TEST_K, 9);
	refused_catalogue(&catalogue, "own aside at next");
	catalogue_head(&catalogue, TEST_SITE, TEST_K, 9);
	raw_database(&catalogue, 4, "a");
	raw_aside(&catalogue, TEST_K, 4);
	refused_catalogue(&catalogue, "own aside is a database");

	/* One of another K may have any number, above next too. */
	catalogue_head(&catalogue, TEST_SITE, TEST_K, 2);
	raw_database(&catalogue, 1, "a");
	raw_aside(&catalogue, TEST_K2, 1000);
	encode_catalogue(&body, &catalogue);
	check(read_body(0x43U, 1, &body) == 0, "other k above next", "read takes");
	wb_idb_catalogue_release(&catalogue);

	/* The zero field, a mark, a day too large, a byte more. */
	sample_catalogue(&catalogue);
	body.length = 0;
	encode_catalogue(&body, &catalogue);
	body.data[36] = 1;
	check(read_body(0x43U, 1, &body) == EINVAL, "zero field", "read refuses");
	body.length = 0;
	encode_catalogue(&body, &catalogue);
	put_byte(&body, 0);
	check(read_body(0x43U, 1, &body) == EINVAL, "byte after", "read refuses");
	body.length = 0;
	encode_catalogue(&body, &catalogue);
	check(read_body(0x43U, 2, &body) == ENOTSUP, "version 2", "newer");
	body.data[body.length - 1U] = 0x02;
	check(read_body(0x43U, 1, &body) == EINVAL, "unknown aside mark", "read refuses");
	wb_idb_catalogue_release(&catalogue);

	catalogue_head(&catalogue, TEST_SITE, TEST_K, 2);
	body.length = 0;
	encode_catalogue(&body, &catalogue);
	body.data[28 + 4] = 1;
	put_le(&body, TEST_K2, 8);
	put_varint(&body, 1);
	put_varint(&body, UINT64_C(0x100000000));
	put_byte(&body, 0);
	check(read_body(0x43U, 1, &body) == EINVAL, "day over 32 bits", "read refuses");
	wb_idb_catalogue_release(&catalogue);

	/* Counts and units that lie. */
	for (index = 0;
	     index < 6;
	     index++) {
		sample_catalogue(&catalogue);
		test_lie = which[index];
		test_lie_value = lies[index];
		body.length = 0;
		encode_catalogue(&body, &catalogue);
		test_lie = LIE_NONE;
		check(read_body(0x43U, 1, &body) == EINVAL, "catalogue lie", "read refuses");
		wb_idb_catalogue_release(&catalogue);
	}
	free(body.data);
}

/* The rules of the manifest. */
static void
test_manifest_rules(void)
{
	static const int which[12] = {
		LIE_STORES, LIE_STORES, LIE_VALUES, LIE_VALUES, LIE_INDEXES, LIE_INDEXES,
		LIE_LEAVES, LIE_LEAVES, LIE_STRINGS, LIE_STRINGS, LIE_UNITS, LIE_UNITS
	};
	static const uint64_t lies[12] = {
		1, UINT32_MAX, 0, UINT64_C(1) << 63, 0, UINT64_C(1) << 63,
		3, UINT64_C(1) << 63, 2, UINT64_C(1) << 63, UINT64_C(1) << 63, 100000
	};
	static unsigned char long_from[2U * WB_IDB_KEY_MAX + 1U];
	struct wb_idb_manifest manifest;
	struct wb_idb_manifest_store *store;
	struct wb_idb_manifest_index *index;
	struct wb_idb_manifest_leaf *leaf;
	struct wb_idb_manifest_value *value;
	struct bytes body = { NULL, 0, 0 };
	struct bytes raw = { NULL, 0, 0 };
	unsigned round;
	unsigned at;

	sample_manifest(&manifest);
	manifest.site.length = 0;
	refused_manifest(&manifest, "empty site");

	/* The numbers that are never 0. */
	for (round = 0;
	     round < 7;
	     round++) {
		sample_manifest_empty(&manifest);
		if (round == 0)
			manifest.number = 0;
		if (round == 1)
			manifest.version = 0;
		if (round == 2)
			manifest.log_start = 0;
		if (round == 3)
			manifest.next_leaf = 0;
		if (round == 4)
			manifest.next_value = 0;
		if (round == 5)
			manifest.next_store = 0;
		if (round == 6)
			manifest.next_index = 0;
		refused_manifest(&manifest, "number 0");
	}

	/* Store ids and names. */
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	store->id = 0;
	refused_manifest(&manifest, "store id 0");
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	store->id = 3;
	refused_manifest(&manifest, "store id twice");
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	store->id = 4;
	refused_manifest(&manifest, "store ids not ascending");
	sample_manifest(&manifest);
	manifest.next_store = 3;
	refused_manifest(&manifest, "store id at next");
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	wb_units_release(&store->name);
	units_of(&store->name, "docs");
	refused_manifest(&manifest, "store name twice");

	/* The generator. */
	sample_manifest(&manifest);
	docs(&manifest)->next_key = 0;
	refused_manifest(&manifest, "next key 0");
	sample_manifest(&manifest);
	docs(&manifest)->next_key = TEST_NEXT_KEY_MAX + 1U;
	refused_manifest(&manifest, "next key 2^53+2");
	sample_manifest(&manifest);
	docs(&manifest)->next_key = TEST_NEXT_KEY_MAX;
	taken_manifest(&manifest, "next key 2^53+1");
	sample_manifest(&manifest);
	docs(&manifest)->next_key = 1;
	taken_manifest(&manifest, "next key 1");
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	store->next_key = 2;
	refused_manifest(&manifest, "next key without generator");

	/* Key paths. */
	sample_manifest(&manifest);
	docs(&manifest)->path.kind = 3;
	refused_manifest(&manifest, "path kind 3");
	sample_manifest(&manifest);
	docs_index(&manifest, 0)->path.kind = 0;
	wb_units_release(wb_vector_at(&docs_index(&manifest, 0)->path.strings, 0));
	docs_index(&manifest, 0)->path.strings.count = 0;
	refused_manifest(&manifest, "index without path");
	sample_manifest(&manifest);
	docs_index(&manifest, 2)->multi_entry = 1;
	refused_manifest(&manifest, "list with multiEntry");
	sample_manifest(&manifest);
	index = docs_index(&manifest, 2);
	for (at = 0;
	     at < index->path.strings.count;
	     at++)
		wb_units_release(wb_vector_at(&index->path.strings, at));
	index->path.strings.count = 0;
	refused_manifest(&manifest, "list of nothing");
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	add_string(&store->path, 2, "x");
	taken_manifest(&manifest, "store path list of one");

	/* Indexes. */
	sample_manifest(&manifest);
	docs_index(&manifest, 0)->id = 0;
	refused_manifest(&manifest, "index id 0");
	sample_manifest(&manifest);
	docs_index(&manifest, 1)->id = 2;
	refused_manifest(&manifest, "index id twice");
	sample_manifest(&manifest);
	docs_index(&manifest, 0)->id = 5;
	docs_index(&manifest, 1)->id = 2;
	refused_manifest(&manifest, "index ids not ascending");
	sample_manifest(&manifest);
	manifest.next_index = 6;
	refused_manifest(&manifest, "index id at next");
	sample_manifest(&manifest);
	wb_units_release(&docs_index(&manifest, 1)->name);
	units_of(&docs_index(&manifest, 1)->name, "pair");
	refused_manifest(&manifest, "index name twice");
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	index = add_index(store, 2, "other");
	add_string(&index->path, 1, "a");
	refused_manifest(&manifest, "index id in two stores");
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	index = add_index(store, 1, "by title");
	add_string(&index->path, 1, "a");
	taken_manifest(&manifest, "same index name in two stores");

	/* Leaves. */
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs(&manifest)->data.leaves, 0);
	leaf->number = 0;
	refused_manifest(&manifest, "leaf number 0");
	sample_manifest(&manifest);
	manifest.next_leaf = 8;
	refused_manifest(&manifest, "leaf number at next");
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs(&manifest)->back.leaves, 0);
	leaf->number = 2;
	refused_manifest(&manifest, "same D in two trees");
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs_index(&manifest, 0)->tree.leaves, 0);
	leaf->number = 7;
	refused_manifest(&manifest, "same D in data and index");
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	add_leaf(&store->data, 7, 100, 1, 1, "", 0);
	refused_manifest(&manifest, "same D in two stores");
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs(&manifest)->data.leaves, 0);
	leaf->length = 32;
	refused_manifest(&manifest, "leaf length 32");
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs(&manifest)->data.leaves, 0);
	leaf->length = 33;
	taken_manifest(&manifest, "leaf length 33");
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs(&manifest)->data.leaves, 0);
	leaf->length = WB_STORAGE_RECORD_MAX;
	taken_manifest(&manifest, "leaf length 64 MiB");
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs(&manifest)->data.leaves, 0);
	leaf->length = WB_STORAGE_RECORD_MAX + 1U;
	refused_manifest(&manifest, "leaf length past 64 MiB");
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs(&manifest)->data.leaves, 0);
	leaf->items = 0;
	refused_manifest(&manifest, "leaf of no items");
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs(&manifest)->data.leaves, 0);
	check(wb_buffer_append(&leaf->from, "a", 1) == 0, "first from", "append");
	refused_manifest(&manifest, "first leaf with a key");
	sample_manifest(&manifest);
	leaf = wb_vector_at(&docs(&manifest)->data.leaves, 1);
	leaf->from.length = 0;
	refused_manifest(&manifest, "later leaf without a key");
	sample_manifest(&manifest);
	store = docs(&manifest);
	add_leaf(&store->data, 4, 100, 1, 1, "\x10\xc0\x7f\x40", 4);
	refused_manifest(&manifest, "keys equal");
	sample_manifest(&manifest);
	store = docs(&manifest);
	add_leaf(&store->data, 4, 100, 1, 1, "\x10\xc0", 2);
	refused_manifest(&manifest, "keys descending");
	sample_manifest(&manifest);
	store = docs(&manifest);
	add_leaf(&store->data, 4, 100, 1, 1, "\x10\xc0\x7f\x40\x00", 5);
	taken_manifest(&manifest, "longer key after its beginning");
	memset(long_from, 0x20, sizeof(long_from));
	sample_manifest(&manifest);
	store = docs(&manifest);
	add_leaf(&store->data, 4, 100, 1, 1, long_from, 2U * WB_IDB_KEY_MAX);
	taken_manifest(&manifest, "key of 2 MiB");
	sample_manifest(&manifest);
	store = docs(&manifest);
	add_leaf(&store->data, 4, 100, 1, 1, long_from, 2U * WB_IDB_KEY_MAX + 1U);
	refused_manifest(&manifest, "key past 2 MiB");

	/* Values. */
	sample_manifest(&manifest);
	value = wb_vector_at(&docs(&manifest)->values, 0);
	value->number = 0;
	refused_manifest(&manifest, "V 0");
	sample_manifest(&manifest);
	manifest.next_value = 200;
	refused_manifest(&manifest, "V at next");
	sample_manifest(&manifest);
	value = wb_vector_at(&docs(&manifest)->values, 1);
	value->number = 4;
	refused_manifest(&manifest, "V twice in a store");
	sample_manifest(&manifest);
	store = wb_vector_at(&manifest.stores, 0);
	add_value(store, 6, 1);
	refused_manifest(&manifest, "same V in two stores");
	sample_manifest(&manifest);
	value = wb_vector_at(&docs(&manifest)->values, 0);
	value->length = 0;
	refused_manifest(&manifest, "V of no length");

	/* A difference that would wrap around past the number before: 5, then 2^64-3. */
	sample_manifest(&manifest);
	store = docs(&manifest);
	store->values.count = 0;
	add_value(store, 5, 1);
	add_value(store, 2, 1);
	refused_manifest(&manifest, "V difference 2^64-3");

	/* The zero field, the marks, the trailing byte, the version. */
	sample_manifest(&manifest);
	body.length = 0;
	encode_manifest(&body, &manifest);
	body.data[84] = 1;
	check(read_body(0x4dU, 1, &body) == EINVAL, "zero field", "read refuses");
	body.length = 0;
	encode_manifest(&body, &manifest);
	put_byte(&body, 0);
	check(read_body(0x4dU, 1, &body) == EINVAL, "byte after", "read refuses");
	body.length = 0;
	encode_manifest(&body, &manifest);
	check(read_body(0x4dU, 2, &body) == ENOTSUP, "version 2", "newer");
	wb_idb_manifest_release(&manifest);

	/* Marks: the store's and the index's marks of one store. */
	for (round = 0;
	     round < 2;
	     round++) {
		sample_manifest_empty(&manifest);
		manifest.next_store = 2;
		manifest.next_index = 2;
		store = add_store(&manifest, 1, "");
		if (round == 1) {
			index = add_index(store, 1, "");
			add_string(&index->path, 1, "p");
		}
		body.length = 0;
		encode_manifest(&body, &manifest);
		check(read_body(0x4dU, 1, &body) == 0, "marks control", "read takes");

		/* The store's mark follows the head, the site, the name and its id. */
		raw.length = 0;
		put_varint(&raw, manifest.site.length);
		at = 88U + (unsigned)raw.length + (unsigned)manifest.site.length;
		at += 1U + 2U * (unsigned)manifest.name.length + 1U;
		if (round == 0) {
			body.data[at] |= 0x02;
			check(read_body(0x4dU, 1, &body) == EINVAL, "unknown store mark", "read refuses");
		} else {
			/* Then the store's mark, next key, name, path, value count, index count, two trees and the index's id. */
			at += 1U + 1U + 1U + 1U + 1U + 1U + 1U + 1U + 1U;
			body.data[at] |= 0x04;
			check(read_body(0x4dU, 1, &body) == EINVAL, "unknown index mark", "read refuses");
		}
		wb_idb_manifest_release(&manifest);
	}

	/* Counts and units that lie. */
	for (round = 0;
	     round < 12;
	     round++) {
		sample_manifest(&manifest);
		test_lie = which[round];
		test_lie_value = lies[round];
		body.length = 0;
		encode_manifest(&body, &manifest);
		test_lie = LIE_NONE;
		check(read_body(0x4dU, 1, &body) == EINVAL, "manifest lie", "read refuses");
		wb_idb_manifest_release(&manifest);
	}
	free(body.data);
	free(raw.data);
}

/* The 48 MiB limit of a manifest for the writer, and the reader's larger limit. */
static void
test_sizes(void)
{
	struct wb_idb_manifest manifest;
	struct wb_idb_manifest read;
	struct wb_idb_manifest_store *store;
	struct wb_idb_manifest_leaf *leaf;
	struct wb_buffer out;
	struct wb_buffer before;
	struct wb_buffer at;
	struct wb_buffer separator;
	struct bytes record = { NULL, 0, 0 };
	unsigned char *key;
	unsigned char *from;
	size_t length;
	size_t size;
	unsigned index;
	int error;

	/* 200 keys of 1 MiB that share only their first 1,000 bytes make short separators. */
	key = malloc(WB_IDB_KEY_MAX);
	if (key == NULL)
		exit(2);
	memset(key, 'B', WB_IDB_KEY_MAX);
	memset(key, 'A', 1000);
	wb_buffer_init(&before);
	wb_buffer_init(&at);
	wb_buffer_init(&separator);
	sample_manifest_empty(&manifest);
	manifest.next_store = 2;
	manifest.next_leaf = 1000;
	store = add_store(&manifest, 1, "s");
	for (index = 0;
	     index < 200;
	     index++) {
		key[1000] = (unsigned char)(index + 1U);
		wb_buffer_clear(&at);
		check(wb_buffer_append(&at, key, WB_IDB_KEY_MAX) == 0, "separators", "key");
		check(wb_idb_key_separator(before.data, before.length, at.data, at.length, &separator) == 0, "separators", "make");
		add_leaf(&store->data, index + 1U, 100, index, 1, separator.data, separator.length);
		wb_buffer_clear(&before);
		check(wb_buffer_append(&before, at.data, at.length) == 0, "separators", "keep");
	}
	wb_buffer_init(&out);
	error = wb_idb_manifest_write(&manifest, &out);
	check(error == 0 && out.length < 1024U * 1024U, "separators", "M within 1 MiB");
	printf("manifest of 200 separators: %zu bytes\n", out.length);
	wb_idb_manifest_init(&read);
	check(wb_idb_manifest_read(out.data, out.length, &read) == 0 && same_manifest(&manifest, &read, 1), "separators", "read back");
	wb_idb_manifest_release(&read);
	wb_buffer_release(&out);
	wb_idb_manifest_release(&manifest);
	wb_buffer_release(&before);
	wb_buffer_release(&at);
	wb_buffer_release(&separator);
	free(key);

	/*
	 * Exactly 48 MiB is written, one byte more is EFBIG; a longer record of
	 * the test's own is still read.  Separators of 2 MiB fill it, the last
	 * one set to reach the size.
	 */
	from = malloc(2U * WB_IDB_KEY_MAX);
	if (from == NULL)
		exit(2);
	sample_manifest_empty(&manifest);
	manifest.next_store = 2;
	manifest.next_leaf = 1000;
	store = add_store(&manifest, 1, "s");
	add_leaf(&store->data, 1, 100, 0, 1, "", 0);
	for (index = 2;
	     index <= 25;
	     index++) {
		memset(from, 0, 2U * WB_IDB_KEY_MAX);
		from[0] = (unsigned char)index;
		add_leaf(&store->data, index, 100, 0, 1, from, 2U * WB_IDB_KEY_MAX);
	}
	leaf = wb_vector_at(&store->data.leaves, 24);
	leaf->from.length = 100000;
	record_manifest(&record, &manifest, 1);
	check(record.length < WB_IDB_MANIFEST_FULL, "full", "starts below");
	length = 100000U + (WB_IDB_MANIFEST_FULL - record.length);

	/* The length of the run itself grows by one byte when it passes 2^21. */
	leaf->from.length = length;
	record_manifest(&record, &manifest, 1);
	if (record.length != WB_IDB_MANIFEST_FULL)
		leaf->from.length -= record.length - WB_IDB_MANIFEST_FULL;
	record_manifest(&record, &manifest, 1);
	size = record.length;
	check(size == WB_IDB_MANIFEST_FULL && leaf->from.length <= 2U * WB_IDB_KEY_MAX, "full", "exactly 48 MiB");
	wb_buffer_init(&out);
	error = wb_idb_manifest_write(&manifest, &out);
	check(error == 0 && out.length == size, "full", "48 MiB written");
	wb_buffer_release(&out);
	leaf->from.length++;
	wb_buffer_init(&out);
	check(wb_buffer_append(&out, "keep", 4) == 0, "full", "prefix");
	error = wb_idb_manifest_write(&manifest, &out);
	check(error == EFBIG && out.length == 4, "full", "one byte more is EFBIG");
	wb_buffer_release(&out);
	record_manifest(&record, &manifest, 1);
	wb_idb_manifest_init(&read);
	error = wb_idb_manifest_read(record.data, record.length, &read);
	check(error == 0, "full", "a longer record is read");
	wb_idb_manifest_release(&read);
	wb_idb_manifest_release(&manifest);
	free(from);
	free(record.data);
}

/* The functions on a manifest and catalogue in memory. */
static void
test_functions(void)
{
	struct wb_idb_catalogue catalogue;
	struct wb_idb_catalogue other;
	struct wb_idb_manifest manifest;
	struct wb_idb_manifest copy;
	struct wb_idb_manifest_store *store;
	const struct wb_idb_catalogue_database *database;
	struct wb_buffer out;

	sample_catalogue_empty(&catalogue);
	catalogue.next = 100;
	check(add_named(&catalogue, 7, "seven", 1) == 0, "add", "7");
	check(add_named(&catalogue, 2, "two", 1) == 0, "add", "2");
	check(add_named(&catalogue, 9, "nine", 1) == 0, "add", "9");
	check(add_named(&catalogue, 2, "again", 1) == EINVAL, "add", "number twice");
	check(add_named(&catalogue, 3, "two", 1) == EINVAL, "add", "name twice");
	check(add_named(&catalogue, 0, "zero", 1) == EINVAL, "add", "number 0");
	check(catalogue.databases.count == 3, "add", "count");
	database = wb_vector_at(&catalogue.databases, 1);
	check(database->number == 7, "add", "order");
	wb_idb_catalogue_remove(&catalogue, 100);
	check(catalogue.databases.count == 3, "remove", "missing is nothing");
	wb_idb_catalogue_remove(&catalogue, 7);
	check(catalogue.databases.count == 2, "remove", "gone");
	check(wb_idb_catalogue_set_aside(&catalogue, TEST_K2, 2, 5, 1, 9) == 0, "aside", "other k");
	check(catalogue.databases.count == 2 && catalogue.aside.count == 1, "aside", "other k keeps the database");
	check(wb_idb_catalogue_set_aside(&catalogue, TEST_K, 2, 6, 1, 10) == 0, "aside", "own k");
	check(catalogue.databases.count == 1 && catalogue.aside.count == 2, "aside", "own k takes the database");
	check(wb_idb_catalogue_set_aside(&catalogue, TEST_K, 2, 99, 0, 0) == 0, "aside", "again");
	check(catalogue.aside.count == 2, "aside", "a pair once");
	check(wb_idb_catalogue_set_aside(&catalogue, TEST_K, 0, 1, 0, 0) == EINVAL, "aside", "number 0");

	/* Reading into a catalogue that holds something replaces it. */
	sample_catalogue(&other);
	wb_buffer_init(&out);
	check(wb_idb_catalogue_write(&catalogue, &out) == 0, "reuse", "write");
	check(wb_idb_catalogue_read(out.data, out.length, &other) == 0, "reuse", "read");
	check(same_catalogue(&catalogue, &other), "reuse", "replaced");
	wb_buffer_release(&out);
	wb_idb_catalogue_release(&other);
	wb_idb_catalogue_release(&catalogue);

	sample_manifest(&manifest);
	wb_idb_manifest_init(&copy);
	check(wb_idb_manifest_copy(&manifest, &copy, 1) == 0 && same_manifest(&manifest, &copy, 1), "copy", "with leaves");
	check(wb_idb_manifest_copy(&manifest, &copy, 0) == 0 && same_manifest(&manifest, &copy, 0), "copy", "without leaves");
	check(wb_idb_manifest_copy(&manifest, &manifest, 1) == EINVAL, "copy", "onto itself");
	store = wb_idb_manifest_find_store(&manifest, 3);
	check(store == wb_vector_at(&manifest.stores, 1), "find", "3");
	check(wb_idb_manifest_find_store(&manifest, 1) == wb_vector_at(&manifest.stores, 0), "find", "1");
	check(wb_idb_manifest_find_store(&manifest, 2) == NULL, "find", "none");
	check(wb_idb_manifest_find_store(&manifest, 4) == NULL, "find", "past the end");
	wb_idb_manifest_release(&copy);
	wb_idb_manifest_release(&manifest);
}

/* Gives a random name; the i-th of a list so that two never match. */
static void
random_name(
	struct wb_units *name,
	unsigned index)
{
	uint16_t unit;
	unsigned length;
	unsigned at;

	wb_units_init(name);
	unit = (uint16_t)(0x100U + index);
	if (wb_units_append(name, &unit, 1) != 0)
		exit(2);
	length = (unsigned)(random_next() % 4U);
	for (at = 0;
	     at < length;
	     at++) {
		unit = (uint16_t)random_next();
		if (wb_units_append(name, &unit, 1) != 0)
			exit(2);
	}
}

/* Fills a random catalogue that follows the rules. */
static void
random_catalogue(
	struct wb_idb_catalogue *catalogue)
{
	struct wb_units name;
	uint64_t number;
	uint64_t k;
	unsigned count;
	unsigned index;

	catalogue_head(catalogue, random_next() % 2U == 0 ? TEST_SITE : TEST_OTHER, random_next(), 1);
	catalogue->made = random_next();
	catalogue->day = (uint32_t)random_next();
	number = 0;
	count = (unsigned)(random_next() % 8U);
	for (index = 0;
	     index < count;
	     index++) {
		number += 1U + random_next() % 1000U;
		random_name(&name, index);
		if (wb_idb_catalogue_add(catalogue, number, name.data, name.length, random_next() >> (random_next() % 64U)) != 0)
			exit(2);
		wb_units_release(&name);
	}
	catalogue->next = number + 1U + random_next() % 100U;
	count = (unsigned)(random_next() % 8U);
	for (index = 0;
	     index < count;
	     index++) {
		k = random_next();
		if (wb_idb_catalogue_set_aside(catalogue, k, 1U + random_next() % 100000U, (uint32_t)random_next(), (int)(random_next() % 2U), random_next() >> 20) != 0)
			exit(2);
	}
}

/* Fills the leaves of a random tree. */
static void
random_tree(
	struct wb_idb_manifest_tree *tree,
	uint64_t *next_leaf)
{
	unsigned char from[4];
	unsigned count;
	unsigned index;

	count = (unsigned)(random_next() % 4U);
	for (index = 0;
	     index < count;
	     index++) {
		from[0] = (unsigned char)index;
		from[1] = (unsigned char)random_next();
		add_leaf(tree, *next_leaf, 33U + random_next() % 100000U, random_next(), 1U + random_next() % 1000U, from, index == 0 ? 0U : 2U);
		(*next_leaf) += 1U + random_next() % 5U;
	}
}

/* Fills a random manifest that follows the rules. */
static void
random_manifest(
	struct wb_idb_manifest *manifest)
{
	struct wb_idb_manifest_store *store;
	struct wb_idb_manifest_index *entry;
	uint64_t next_leaf;
	uint64_t next_value;
	uint32_t store_id;
	uint32_t index_id;
	unsigned stores;
	unsigned indexes;
	unsigned at;
	unsigned other;
	unsigned index;
	unsigned count;

	manifest_head(manifest, 1U + random_next() % 100U, random_next(), 1U + random_next() % 100U, 1U + random_next() % 100U, random_next(), 1, 1, 1, 1);
	manifest->k = random_next();
	manifest->made = random_next();
	next_leaf = 1;
	next_value = 1;
	store_id = 0;
	index_id = 0;
	stores = (unsigned)(random_next() % 4U);
	for (at = 0;
	     at < stores;
	     at++) {
		store_id += 1U + (uint32_t)(random_next() % 3U);
		store = add_store(manifest, store_id, "");
		wb_units_release(&store->name);
		random_name(&store->name, at);
		if (random_next() % 2U == 0) {
			store->auto_increment = 1;
			store->next_key = 1U + random_next() % TEST_NEXT_KEY_MAX;
		}
		if (random_next() % 3U == 0)
			add_string(&store->path, 1, "key");
		count = (unsigned)(random_next() % 4U);
		for (index = 0;
		     index < count;
		     index++) {
			next_value += 1U + random_next() % 10U;
			add_value(store, next_value - 1U, 1U + random_next() % 100000U);
		}
		random_tree(&store->data, &next_leaf);
		random_tree(&store->back, &next_leaf);
		indexes = (unsigned)(random_next() % 3U);
		for (other = 0;
		     other < indexes;
		     other++) {
			index_id += 1U + (uint32_t)(random_next() % 3U);
			entry = add_index(store, index_id, "");
			wb_units_release(&entry->name);
			random_name(&entry->name, other);
			entry->unique = (int)(random_next() % 2U);
			if (random_next() % 3U == 0) {
				add_string(&entry->path, 2, "a");
				add_string(&entry->path, 2, "b");
			} else {
				add_string(&entry->path, 1, "p");
				entry->multi_entry = (int)(random_next() % 2U);
			}
			random_tree(&entry->tree, &next_leaf);
		}
	}
	manifest->next_leaf = next_leaf + random_next() % 5U;
	manifest->next_value = next_value + random_next() % 5U;
	manifest->next_store = store_id + 1U + (uint32_t)(random_next() % 5U);
	manifest->next_index = index_id + 1U + (uint32_t)(random_next() % 5U);
}

/* Damages the body of a record, then makes its header right again. */
static void
damage_body(
	struct bytes *body)
{
	unsigned steps;
	unsigned step;
	size_t at;

	steps = 1U + (unsigned)(random_next() % 4U);
	for (step = 0;
	     step < steps;
	     step++) {
		at = (size_t)(random_next() % body->length);
		switch (random_next() % 4U) {
		case 0:
			body->data[at] ^= (unsigned char)(1U << (random_next() % 8U));
			break;
		case 1:
			body->data[at] = (unsigned char)random_next();
			break;
		case 2:
			body->length = at + 1U;
			break;
		default:
			put_byte(body, (unsigned)random_next() & 0xffU);
			break;
		}
	}
}

/* Tells whether a record read can be written again as the same bytes. */
static int
rewrites_same(
	unsigned kind,
	const unsigned char *bytes,
	size_t length)
{
	struct wb_idb_catalogue catalogue;
	struct wb_idb_manifest manifest;
	struct wb_buffer out;
	int error;
	int equal;

	wb_buffer_init(&out);
	if (kind == 0x43U) {
		wb_idb_catalogue_init(&catalogue);
		error = wb_idb_catalogue_read(bytes, length, &catalogue);
		if (error == 0)
			error = wb_idb_catalogue_write(&catalogue, &out);
		wb_idb_catalogue_release(&catalogue);
	} else {
		wb_idb_manifest_init(&manifest);
		error = wb_idb_manifest_read(bytes, length, &manifest);
		if (error == 0)
			error = wb_idb_manifest_write(&manifest, &out);
		wb_idb_manifest_release(&manifest);
	}
	equal = error == 0 && out.length == length && memcmp(out.data, bytes, length) == 0;
	wb_buffer_release(&out);
	return equal;
}

/* 2,000 random records of each kind there and back, then random damages of them. */
static void
test_random(void)
{
	struct wb_idb_catalogue catalogue;
	struct wb_idb_catalogue read_catalogue;
	struct wb_idb_manifest manifest;
	struct wb_idb_manifest read_manifest;
	struct bytes mine = { NULL, 0, 0 };
	struct bytes body = { NULL, 0, 0 };
	struct bytes record = { NULL, 0, 0 };
	struct bytes base[2] = { { NULL, 0, 0 }, { NULL, 0, 0 } };
	struct wb_buffer out;
	unsigned char *copy;
	unsigned which;
	unsigned kind;
	unsigned round;
	unsigned opened;
	int error;

	for (round = 0;
	     round < 2000;
	     round++) {
		random_catalogue(&catalogue);
		record_catalogue(&mine, &catalogue, 1);
		wb_buffer_init(&out);
		check(wb_idb_catalogue_write(&catalogue, &out) == 0, "random C", "write");
		check(out.length == mine.length && memcmp(out.data, mine.data, mine.length) == 0, "random C", "same bytes");
		wb_idb_catalogue_init(&read_catalogue);
		error = wb_idb_catalogue_read(out.data, out.length, &read_catalogue);
		check(error == 0 && same_catalogue(&catalogue, &read_catalogue), "random C", "read");
		check(rewrites_same(0x43U, out.data, out.length), "random C", "written again");
		wb_idb_catalogue_release(&read_catalogue);
		wb_buffer_release(&out);
		wb_idb_catalogue_release(&catalogue);

		random_manifest(&manifest);
		record_manifest(&mine, &manifest, 1);
		wb_buffer_init(&out);
		check(wb_idb_manifest_write(&manifest, &out) == 0, "random M", "write");
		check(out.length == mine.length && memcmp(out.data, mine.data, mine.length) == 0, "random M", "same bytes");
		wb_idb_manifest_init(&read_manifest);
		error = wb_idb_manifest_read(out.data, out.length, &read_manifest);
		check(error == 0 && same_manifest(&manifest, &read_manifest, 1), "random M", "read");
		check(rewrites_same(0x4dU, out.data, out.length), "random M", "written again");
		wb_idb_manifest_release(&read_manifest);
		wb_buffer_release(&out);
		wb_idb_manifest_release(&manifest);
	}
	printf("random records: 2000 of each kind\n");

	/* Damages of the body under a right header; the bases of both kinds change as it goes. */
	opened = 0;
	for (round = 0;
	     round < 100000;
	     round++) {
		which = round % 2U;
		kind = which == 0 ? 0x43U : 0x4dU;

		/* Every 200 rounds a new base, the samples first and then random ones. */
		if (round == 0 || round == 1) {
			if (which == 0) {
				sample_catalogue(&catalogue);
				record_catalogue(&base[0], &catalogue, 1);
				wb_idb_catalogue_release(&catalogue);
			} else {
				sample_manifest(&manifest);
				record_manifest(&base[1], &manifest, 1);
				wb_idb_manifest_release(&manifest);
			}
		} else if (round >= 10000U && round % 200U < 2U) {
			if (which == 0) {
				random_catalogue(&catalogue);
				record_catalogue(&base[0], &catalogue, 1);
				wb_idb_catalogue_release(&catalogue);
			} else {
				random_manifest(&manifest);
				record_manifest(&base[1], &manifest, 1);
				wb_idb_manifest_release(&manifest);
			}
		}
		body.length = 0;
		put_bytes(&body, base[which].data + 32, base[which].length - 32);
		damage_body(&body);
		record.length = 0;
		make_record(&record, kind, 1, &body);
		copy = malloc(record.length);
		if (copy == NULL)
			exit(2);
		memcpy(copy, record.data, record.length);
		error = read_either(kind, copy, record.length);
		check(error == 0 || error == EINVAL, "damaged record", "0 or EINVAL");
		if (error == 0) {
			opened++;
			check(rewrites_same(kind, copy, record.length), "damaged record", "one form only");
		}
		free(copy);
	}
	printf("damaged records: 100000, %u read\n", opened);
	free(base[0].data);
	free(base[1].data);
	free(mine.data);
	free(body.data);
	free(record.data);
}
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/* A record whose count lies takes little memory before it is refused. */
static void
check_lying(
	unsigned kind,
	const struct bytes *body,
	const char *what)
{
	struct wb_idb_catalogue catalogue;
	struct wb_idb_manifest manifest;
	struct bytes record = { NULL, 0, 0 };
	size_t live;
	int error;

	make_record(&record, kind, 1, body);
	live = alloc_live_count;
	alloc_reset(0);
	if (kind == 0x43U) {
		wb_idb_catalogue_init(&catalogue);
		error = wb_idb_catalogue_read(record.data, record.length, &catalogue);
		wb_idb_catalogue_release(&catalogue);
	} else {
		wb_idb_manifest_init(&manifest);
		error = wb_idb_manifest_read(record.data, record.length, &manifest);
		wb_idb_manifest_release(&manifest);
	}
	alloc_stop();
	check(error == EINVAL, what, "refused");
	check(alloc_total_bytes <= record.length * 64U + 65536U, what, "memory within the limit");
	check(alloc_live_count == live, what, "no leak");
	free(record.data);
}

/* Huge counts in small records. */
static void
test_lies(void)
{
	static const int which[8] = { LIE_STORES, LIE_VALUES, LIE_INDEXES, LIE_LEAVES, LIE_STRINGS, LIE_UNITS, LIE_DATABASES, LIE_ASIDE };
	struct wb_idb_catalogue catalogue;
	struct wb_idb_manifest manifest;
	struct bytes body = { NULL, 0, 0 };
	unsigned round;

	for (round = 0;
	     round < 8;
	     round++) {
		test_lie = which[round];
		test_lie_value = which[round] == LIE_STORES || which[round] == LIE_DATABASES || which[round] == LIE_ASIDE ? UINT32_MAX : UINT64_C(1) << 62;
		body.length = 0;
		if (round < 6) {
			sample_manifest(&manifest);
			encode_manifest(&body, &manifest);
			test_lie = LIE_NONE;
			check_lying(0x4dU, &body, "manifest lie");
			wb_idb_manifest_release(&manifest);
		} else {
			sample_catalogue(&catalogue);
			encode_catalogue(&body, &catalogue);
			test_lie = LIE_NONE;
			check_lying(0x43U, &body, "catalogue lie");
			wb_idb_catalogue_release(&catalogue);
		}
	}
	free(body.data);
}

/* The work each round of the failing allocations does; gives the first error. */
static int
work(
	const struct wb_idb_manifest *manifest,
	const struct wb_idb_catalogue *catalogue)
{
	struct wb_idb_manifest read_manifest;
	struct wb_idb_manifest copy;
	struct wb_idb_catalogue read_catalogue;
	struct wb_buffer out;
	static const uint16_t name[2] = { 'a', 'b' };
	int error;

	wb_idb_manifest_init(&read_manifest);
	wb_idb_manifest_init(&copy);
	wb_idb_catalogue_init(&read_catalogue);
	wb_buffer_init(&out);
	error = wb_idb_manifest_write(manifest, &out);
	if (error == 0)
		error = wb_idb_manifest_read(out.data, out.length, &read_manifest);
	if (error == 0)
		error = wb_idb_manifest_copy(&read_manifest, &copy, 1);
	wb_buffer_release(&out);
	wb_buffer_init(&out);
	if (error == 0)
		error = wb_idb_catalogue_write(catalogue, &out);
	if (error == 0)
		error = wb_idb_catalogue_read(out.data, out.length, &read_catalogue);
	if (error == 0)
		error = wb_idb_catalogue_add(&read_catalogue, 5, name, 2, 1);
	if (error == 0)
		error = wb_idb_catalogue_set_aside(&read_catalogue, TEST_K, 3, 1, 0, 0);
	wb_buffer_release(&out);
	wb_idb_catalogue_release(&read_catalogue);
	wb_idb_manifest_release(&copy);
	wb_idb_manifest_release(&read_manifest);
	return error;
}

/* Every N-th allocation failing: ENOMEM and never EINVAL, and no leak. */
static void
test_allocation(void)
{
	struct wb_idb_manifest manifest;
	struct wb_idb_catalogue catalogue;
	size_t live;
	size_t fail_at;
	unsigned failures;
	int error;

	sample_manifest(&manifest);
	sample_catalogue(&catalogue);
	catalogue.next = 9;
	failures = 0;
	for (fail_at = 1;
	     fail_at < 2000;
	     fail_at++) {
		live = alloc_live_count;
		alloc_reset(fail_at);
		error = work(&manifest, &catalogue);
		alloc_stop();
		check(alloc_live_count == live, "allocation", "no leak");
		if (error == 0)
			break;
		failures++;
		check(error == ENOMEM, "allocation", "ENOMEM");
	}
	check(failures > 0 && fail_at < 2000, "allocation", "failures covered and then success");
	printf("allocation failures: %u allocation calls covered\n", failures);
	wb_idb_manifest_release(&manifest);
	wb_idb_catalogue_release(&catalogue);
}
#endif

/* Runs the parts of this build. */
int
main(
	int argc,
	char **argv)
{
#ifndef INDEXED_TEST_ALLOC_HOOK
	struct sample samples[32];
	size_t count;
	size_t index;
#endif

	if (argc != 2) {
		printf("usage: %s samples.hex\n", argv[0]);
		return 2;
	}
#ifndef INDEXED_TEST_ALLOC_HOOK
	count = load_samples(argv[1], samples, 32);
	if (count == 0) {
		printf("FAIL: no samples\n");
		return 1;
	}
	test_samples(samples, count);
	test_damage(samples, count);
	test_functions();
	test_catalogue_rules();
	test_manifest_rules();
	test_sizes();
	test_random();
	for (index = 0;
	     index < count;
	     index++)
		free(samples[index].bytes);
#else
	(void)argv;
	test_lies();
	test_allocation();
#endif

	printf("checks %u, failures %u\n", test_checks, test_failures);
	if (test_failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
