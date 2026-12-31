/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the IndexedDB records (storage/indexed-disk).
 *
 * Built twice by tests/browser-indexed-disk-host-test.sh: with ASan and UBSan
 * (the frozen samples, damaged records, random leaves, V records), and with
 * INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (the memory ceiling while a
 * leaf is opened, and every N-th allocation failing).
 *
 * The test writes records with its own encoder, taken from the description of
 * the format and not from the code under test, and compares bytes.
 */

#include "base/base.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-key.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most items a test leaf holds, and the longest key or payload of one. */
#define TEST_ITEMS_MAX		1024U
#define TEST_PAYLOAD_MAX	48U

/* Counts of executed checks and failures. */
static unsigned test_checks;
static unsigned test_failures;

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

/* One item of a leaf as the test holds it, owning its bytes. */
struct model_item {
	struct bytes key;
	struct bytes original;
	struct bytes payload;
	int outside;
	int inject;
	uint64_t value_number;
	uint64_t value_length;
	uint64_t value_hash;
};

/* A leaf the test describes: the head and the items in order. */
struct model_leaf {
	struct wb_idb_leaf_id id;
	struct model_item items[TEST_ITEMS_MAX];
	size_t count;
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
	alloc_fail_at = 0;
	alloc_hook_active = 0;
}
#endif

/* Records one assertion. */
static void
check(
	int ok,
	const char *what)
{
	/* Counts every check and names the failed ones. */
	test_checks++;
	if (!ok) {
		test_failures++;
		if (test_failures < 40)
			printf("FAIL: %s\n", what);
	}
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Gives the next pseudo-random number. */
static uint64_t
rng_next(void)
{
	uint64_t x;

	/* Advances xorshift64*. */
	x = test_rng_state;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	test_rng_state = x;
	return x * UINT64_C(2685821657736338717);
}
#endif

/* Appends bytes to the test's own string. */
static void
put_bytes(
	struct bytes *out,
	const void *data,
	size_t length)
{
	/* Grows by doubling; the test stops if memory runs out. */
	if (out->length + length > out->capacity) {
		out->capacity = (out->length + length) * 2 + 64;
		out->data = realloc(out->data, out->capacity);
		if (out->data == NULL)
			abort();
	}

	if (length != 0)
		memcpy(out->data + out->length, data, length);
	out->length += length;
}

/* Appends one byte. */
static void
put_byte(
	struct bytes *out,
	unsigned value)
{
	unsigned char byte;

	/* Writes it as a run of one. */
	byte = (unsigned char)value;
	put_bytes(out, &byte, 1);
}

/* Appends a little-endian number of width bytes. */
static void
put_le(
	struct bytes *out,
	uint64_t value,
	unsigned width)
{
	unsigned index;

	/* Lowest byte first. */
	for (index = 0;
	     index < width;
	     index++)
		put_byte(out, (unsigned)((value >> (8U * index)) & 0xffU));
}

/* Appends a varint in its shortest form. */
static void
put_varint(
	struct bytes *out,
	uint64_t value)
{
	/* Seven bits a byte, the top bit while more follow. */
	while (value >= 0x80U) {
		put_byte(out, (unsigned)((value & 0x7fU) | 0x80U));
		value >>= 7;
	}

	put_byte(out, (unsigned)value);
}

/* The 64-bit FNV-1a of bytes. */
static uint64_t
fnv(
	const unsigned char *data,
	size_t length)
{
	uint64_t hash;
	size_t index;

	/* The offset basis and the prime of the specification. */
	hash = UINT64_C(0xcbf29ce484222325);
	for (index = 0;
	     index < length;
	     index++) {
		hash ^= data[index];
		hash *= UINT64_C(0x100000001b3);
	}

	return hash;
}

/* Writes the header of the body into record, giving a whole record. */
static void
make_record(
	struct bytes *record,
	unsigned kind,
	uint32_t version,
	const struct bytes *body)
{
	static const char magic[8] = { 'K', 'L', 'I', 'D', 'B', '\r', '\n', 0 };
	uint64_t checksum;
	unsigned index;

	/* The header with a zero checksum, then the body. */
	record->length = 0;
	put_bytes(record, magic, 8);
	put_le(record, kind, 4);
	put_le(record, version, 4);
	put_le(record, body->length, 8);
	put_le(record, 0, 8);
	put_bytes(record, body->data, body->length);

	/* Writes the checksum into its place. */
	checksum = fnv(record->data, record->length);
	for (index = 0;
	     index < 8;
	     index++)
		record->data[24 + index] = (unsigned char)((checksum >> (8U * index)) & 0xffU);
}

/* Writes the head of a leaf body. */
static void
put_leaf_head(
	struct bytes *body,
	const struct wb_idb_leaf_id *id,
	uint32_t zero,
	uint64_t count)
{
	/* Store, tree, index, zero, leaf number, item count. */
	put_le(body, id->store, 4);
	put_le(body, id->tree, 4);
	put_le(body, id->index, 4);
	put_le(body, zero, 4);
	put_le(body, id->number, 8);
	put_le(body, count, 8);
}

/* Encodes a model leaf as the description says. */
static void
encode_model(
	const struct model_leaf *leaf,
	struct bytes *record)
{
	struct bytes body;
	const struct model_item *item;
	const struct model_item *before;
	size_t shared;
	size_t at;
	unsigned flags;

	/* The head, then each item with its beginning shared with the one before. */
	memset(&body, 0, sizeof(body));
	put_leaf_head(&body, &leaf->id, 0, leaf->count);
	for (at = 0;
	     at < leaf->count;
	     at++) {
		item = &leaf->items[at];
		shared = 0;
		if (at % 16 != 0) {
			before = &leaf->items[at - 1];
			while (shared < before->key.length &&
			       shared < item->key.length &&
			       before->key.data[shared] == item->key.data[shared])
				shared++;
		}

		flags = 0;
		if (item->original.length != 0)
			flags |= 1;
		if (item->outside)
			flags |= 2;
		if (item->inject)
			flags |= 4;
		put_byte(&body, flags);
		put_varint(&body, shared);
		put_varint(&body, item->key.length - shared);
		put_bytes(&body, item->key.data + shared, item->key.length - shared);
		if (item->original.length != 0) {
			put_varint(&body, item->original.length);
			put_bytes(&body, item->original.data, item->original.length);
		}

		if (item->outside) {
			put_varint(&body, item->value_number);
			put_varint(&body, item->value_length);
			put_le(&body, item->value_hash, 8);
		} else {
			put_varint(&body, item->payload.length);
			put_bytes(&body, item->payload.data, item->payload.length);
		}
	}

	make_record(record, 'D', 1, &body);
	free(body.data);
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Appends the key bytes of a number (tag 0x10) or a date (0x20). */
static void
key_number(
	struct bytes *out,
	double value,
	unsigned tag)
{
	uint64_t bits;
	unsigned index;

	/* Flips the sign of a positive number and all bits of a negative one, high byte first. */
	memcpy(&bits, &value, sizeof(bits));
	if (bits >> 63)
		bits ^= UINT64_C(0xffffffffffffffff);
	else
		bits |= UINT64_C(1) << 63;
	put_byte(out, tag);
	for (index = 0;
	     index < 8;
	     index++)
		put_byte(out, (unsigned)((bits >> (56U - 8U * index)) & 0xffU));
}
#endif

/* Appends the key bytes of an ASCII string. */
static void
key_string(
	struct bytes *out,
	const char *text)
{
	size_t at;

	/* The tag, each character plus one, the end. */
	put_byte(out, 0x30);
	for (at = 0;
	     text[at] != '\0';
	     at++)
		put_byte(out, (unsigned)(unsigned char)text[at] + 1U);
	put_byte(out, 0);
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Reports whether two runs of bytes are equal. */
static int
same_bytes(
	const unsigned char *a,
	size_t a_length,
	const unsigned char *b,
	size_t b_length)
{
	/* Equal lengths and equal bytes. */
	if (a_length != b_length)
		return 0;
	if (a_length != 0 && memcmp(a, b, a_length) != 0)
		return 0;
	return 1;
}
#endif

/* Frees what a model leaf holds. */
static void
model_clear(
	struct model_leaf *leaf)
{
	size_t at;

	/* Frees every item's bytes. */
	for (at = 0;
	     at < leaf->count;
	     at++) {
		free(leaf->items[at].key.data);
		free(leaf->items[at].original.data);
		free(leaf->items[at].payload.data);
	}

	memset(leaf, 0, sizeof(*leaf));
}

/* The reader's item of a model item. */
static void
model_to_item(
	const struct model_item *model,
	struct wb_idb_leaf_item *item)
{
	/* Points into the model; an absent original is NULL. */
	memset(item, 0, sizeof(*item));
	item->key = model->key.data;
	item->key_length = model->key.length;
	if (model->original.length != 0) {
		item->original = model->original.data;
		item->original_length = model->original.length;
	}

	item->inject = model->inject;
	if (model->outside) {
		item->outside = 1;
		item->value_number = model->value_number;
		item->value_length = model->value_length;
		item->value_hash = model->value_hash;
	} else {
		item->payload = model->payload.data;
		item->payload_length = model->payload.length;
	}
}

/* Writes a model leaf with the code under test. */
static int
write_model(
	const struct model_leaf *leaf,
	struct wb_buffer *out)
{
	struct wb_idb_leaf_writer writer;
	struct wb_idb_leaf_item item;
	size_t at;
	int error;

	/* Begin, every item, end; the first failure stops. */
	error = wb_idb_leaf_begin(&writer, out, &leaf->id);
	for (at = 0;
	     error == 0 && at < leaf->count;
	     at++) {
		model_to_item(&leaf->items[at], &item);
		error = wb_idb_leaf_put(&writer, &item);
	}

	if (error == 0)
		error = wb_idb_leaf_end(&writer);
	wb_idb_leaf_writer_release(&writer);
	return error;
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Reports whether the reader's item is the model item. */
static int
item_matches(
	const struct wb_idb_leaf_item *item,
	const struct model_item *model)
{
	/* Key, original, then the value or where it lies. */
	if (!same_bytes(item->key, item->key_length, model->key.data, model->key.length))
		return 0;
	if (model->original.length == 0) {
		if (item->original != NULL || item->original_length != 0)
			return 0;
	} else if (!same_bytes(item->original, item->original_length, model->original.data, model->original.length)) {
		return 0;
	}

	if (item->outside != model->outside || item->inject != model->inject)
		return 0;
	if (model->outside) {
		if (item->value_number != model->value_number)
			return 0;
		if (item->value_length != model->value_length)
			return 0;
		if (item->value_hash != model->value_hash)
			return 0;
		return 1;
	}

	return same_bytes(item->payload, item->payload_length, model->payload.data, model->payload.length);
}
#endif

/* Appends a data item with a key and an inline payload. */
static struct model_item *
model_add(
	struct model_leaf *leaf,
	const struct bytes *key,
	const void *payload,
	size_t payload_length)
{
	struct model_item *item;

	/* Copies the key and the payload into the next place. */
	item = &leaf->items[leaf->count];
	leaf->count++;
	put_bytes(&item->key, key->data, key->length);
	put_bytes(&item->payload, payload, payload_length);
	return item;
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Appends the key bytes of a number and, when original is wanted, the -0 form of it. */
static void
key_zero(
	struct bytes *out,
	int minus)
{
	unsigned index;

	/* +0 as the key holds it, or -0 as an original keeps it. */
	if (!minus) {
		key_number(out, 0.0, 0x10);
		return;
	}

	put_byte(out, 0x10);
	put_byte(out, 0x7f);
	for (index = 0;
	     index < 7;
	     index++)
		put_byte(out, 0xff);
}

/* Appends the two number keys of one index item with -0 kept where asked. */
static void
add_index_original(
	struct model_leaf *leaf,
	double first,
	double second)
{
	struct model_item *item;
	struct bytes key;

	/* The key has +0; the original has -0 in each place that is zero. */
	memset(&key, 0, sizeof(key));
	key_number(&key, first, 0x10);
	key_number(&key, second, 0x10);
	item = model_add(leaf, &key, NULL, 0);
	if (first == 0.0)
		key_zero(&item->original, 1);
	else
		key_number(&item->original, first, 0x10);
	if (second == 0.0)
		key_zero(&item->original, 1);
	else
		key_number(&item->original, second, 0x10);
	free(key.data);
}

/* Appends an array key of -0 (and a string "a" when nested is 0) with its original. */
static void
add_array_zero(
	struct model_leaf *leaf,
	int nested)
{
	static const unsigned char payload[2] = { 1, 2 };
	struct model_item *item;
	struct bytes key;
	struct bytes original;
	int minus;
	struct bytes *out;

	memset(&key, 0, sizeof(key));
	memset(&original, 0, sizeof(original));
	for (minus = 0;
	     minus < 2;
	     minus++) {
		out = minus ? &original : &key;
		put_byte(out, 0x50);
		if (nested)
			put_byte(out, 0x50);
		key_zero(out, minus);
		if (!nested)
			key_string(out, "a");
		put_byte(out, 0);
		if (nested)
			put_byte(out, 0);
	}

	item = model_add(leaf, &key, payload, 2);
	put_bytes(&item->original, original.data, original.length);
	free(key.data);
	free(original.data);
}

/* The samples added later: inject, long varints, originals of index and array keys, dates. */
static int
later_model(
	const char *name,
	struct model_leaf *leaf)
{
	static unsigned char outside[40000];
	struct model_item *item;
	struct bytes key;
	unsigned char payload[200];
	static const double dates[3] = { -1000.0, 0.0, 86400000.0 };
	char text[256];
	unsigned index;

	memset(&key, 0, sizeof(key));
	for (index = 0;
	     index < sizeof(payload);
	     index++)
		payload[index] = (unsigned char)index;
	if (strcmp(name, "leaf-inject") == 0) {
		leaf->id.store = 3;
		leaf->id.number = 7;
		payload[0] = 1;
		payload[1] = 4;
		key_number(&key, 0.0, 0x10);
		item = model_add(leaf, &key, payload, 2);
		key_zero(&item->original, 1);
		item->inject = 1;
		key.length = 0;
		key_number(&key, 1.0, 0x10);
		item = model_add(leaf, &key, payload, 2);
		item->inject = 1;
		for (index = 0;
		     index < sizeof(outside);
		     index++)
			outside[index] = (unsigned char)index;
		key.length = 0;
		key_number(&key, 2.0, 0x10);
		item = model_add(leaf, &key, NULL, 0);
		item->inject = 1;
		item->outside = 1;
		item->value_number = 300;
		item->value_length = sizeof(outside);
		item->value_hash = fnv(outside, sizeof(outside));
	} else if (strcmp(name, "leaf-long") == 0) {
		leaf->id.store = 3;
		leaf->id.number = 8;
		for (index = 0;
		     index < 2;
		     index++) {
			memset(text, 'a', 200);
			text[200] = (char)('1' + index);
			text[201] = '\0';
			key.length = 0;
			key_string(&key, text);
			model_add(leaf, &key, payload, sizeof(payload));
		}
	} else if (strcmp(name, "leaf-index-original") == 0) {
		leaf->id.store = 2;
		leaf->id.tree = WB_IDB_TREE_INDEX;
		leaf->id.index = 5;
		leaf->id.number = 9;
		add_index_original(leaf, 0.0, 0.0);
		add_index_original(leaf, 0.0, 1.0);
		add_index_original(leaf, 1.0, 0.0);
	} else if (strcmp(name, "leaf-array-zero") == 0) {
		leaf->id.store = 4;
		leaf->id.number = 10;
		add_array_zero(leaf, 0);
		add_array_zero(leaf, 1);
	} else if (strcmp(name, "leaf-date") == 0) {
		leaf->id.store = 4;
		leaf->id.number = 11;
		payload[0] = 1;
		for (index = 0;
		     index < 3;
		     index++) {
			key.length = 0;
			key_number(&key, dates[index], 0x20);
			model_add(leaf, &key, payload, 1);
		}
	} else {
		free(key.data);
		return 0;
	}

	free(key.data);
	return 1;
}

/* Builds the model of a sample leaf by its name; returns 0 for a name that is none. */
static int
sample_model(
	const char *name,
	struct model_leaf *leaf)
{
	struct model_item *item;
	struct bytes key;
	struct bytes back;
	unsigned char payload[8];
	char text[16];
	unsigned char big[128];
	unsigned index;

	memset(&key, 0, sizeof(key));
	memset(&back, 0, sizeof(back));
	if (strcmp(name, "leaf-empty") == 0) {
		leaf->id.store = 1;
		leaf->id.number = 1;
	} else if (strcmp(name, "leaf-data") == 0) {
		leaf->id.store = 1;
		leaf->id.number = 2;
		for (index = 0;
		     index < 40;
		     index++) {
			key.length = 0;
			key_number(&key, (double)index, 0x10);
			payload[0] = 1;
			payload[1] = 4;
			payload[2] = (unsigned char)index;
			model_add(leaf, &key, payload, 3);
		}
	} else if (strcmp(name, "leaf-zero") == 0) {
		leaf->id.store = 1;
		leaf->id.number = 3;
		key_number(&key, 0.0, 0x10);
		payload[0] = 1;
		payload[1] = 2;
		item = model_add(leaf, &key, payload, 2);
		put_byte(&item->original, 0x10);
		put_byte(&item->original, 0x7f);
		for (index = 0;
		     index < 7;
		     index++)
			put_byte(&item->original, 0xff);

		for (index = 0;
		     index < sizeof(big);
		     index++)
			big[index] = (unsigned char)"0123456789abcdef"[index % 16];
		key.length = 0;
		key_number(&key, 1.0, 0x10);
		item = model_add(leaf, &key, NULL, 0);
		item->outside = 1;
		item->value_number = 7;
		item->value_length = sizeof(big);
		item->value_hash = fnv(big, sizeof(big));
	} else if (strcmp(name, "leaf-strings") == 0) {
		leaf->id.store = 2;
		leaf->id.number = 4;
		for (index = 0;
		     index < 20;
		     index++) {
			snprintf(text, sizeof(text), "name-%03u", index);
			key.length = 0;
			key_string(&key, text);
			payload[0] = 1;
			payload[1] = 3;
			model_add(leaf, &key, payload, 2);
		}
	} else if (strcmp(name, "leaf-index") == 0) {
		leaf->id.store = 2;
		leaf->id.tree = WB_IDB_TREE_INDEX;
		leaf->id.index = 5;
		leaf->id.number = 5;
		key_string(&key, "a");
		key_number(&key, 1.0, 0x10);
		model_add(leaf, &key, NULL, 0);
		key.length = 0;
		key_string(&key, "a");
		key_number(&key, 2.0, 0x10);
		model_add(leaf, &key, NULL, 0);
		key.length = 0;
		key_string(&key, "b");
		key_number(&key, 1.0, 0x10);
		model_add(leaf, &key, NULL, 0);
	} else if (strcmp(name, "leaf-back") == 0) {
		leaf->id.store = 2;
		leaf->id.tree = WB_IDB_TREE_BACK;
		leaf->id.number = 6;
		key_number(&key, 1.0, 0x10);
		key_string(&back, "a");
		payload[0] = 5;
		payload[1] = (unsigned char)back.length;
		memcpy(payload + 2, back.data, back.length);
		model_add(leaf, &key, payload, 2 + back.length);
	} else {
		free(key.data);
		free(back.data);
		return later_model(name, leaf);
	}

	free(key.data);
	free(back.data);
	return 1;
}
#endif

/* Reads the sample file; returns the count of lines. */
static size_t
load_samples(
	const char *path,
	struct sample *samples,
	size_t room)
{
	FILE *file;
	static char line[1U << 16];
	char *space;
	char *hex;
	size_t count;
	size_t length;
	size_t at;
	unsigned value;

	file = fopen(path, "r");
	if (file == NULL)
		return 0;

	/* One record a line: its name, a space, its bytes in hexadecimal. */
	count = 0;
	while (count < room && fgets(line, sizeof(line), file) != NULL) {
		if (line[0] == '#' || line[0] == '\n')
			continue;
		space = strchr(line, ' ');
		if (space == NULL)
			continue;
		*space = '\0';
		hex = space + 1;
		if (strlen(line) >= sizeof(samples[count].name))
			abort();
		length = strcspn(hex, "\n") / 2;
		memcpy(samples[count].name, line, strlen(line) + 1);
		samples[count].bytes = malloc(length + 1);
		if (samples[count].bytes == NULL)
			abort();
		samples[count].length = length;
		for (at = 0;
		     at < length;
		     at++) {
			if (sscanf(hex + 2 * at, "%2x", &value) != 1)
				abort();
			samples[count].bytes[at] = (unsigned char)value;
		}

		count++;
	}

	fclose(file);
	return count;
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* The BIG value of the V sample. */
static void
make_big(
	unsigned char *big,
	size_t length)
{
	size_t at;

	/* The sixteen digits repeated. */
	for (at = 0;
	     at < length;
	     at++)
		big[at] = (unsigned char)"0123456789abcdef"[at % 16];
}

/* Opens the bytes of one sample as the reader of its kind would. */
static int
read_sample(
	const char *name,
	const unsigned char *bytes,
	size_t length)
{
	struct wb_idb_leaf leaf;
	const unsigned char *data;
	size_t data_length;
	int error;

	/* A V record is read as the part its name says; all others are leaves. */
	if (strcmp(name, "value-0") == 0) {
		error = wb_idb_value_part_read(bytes, length, 7, 0, 128, &data, &data_length);
		return error;
	}

	if (strcmp(name, "value-last") == 0) {
		error = wb_idb_value_part_read(bytes, length, 300, 1, WB_IDB_VALUE_PART + 5U, &data, &data_length);
		return error;
	}

	error = wb_idb_leaf_open(bytes, length, &leaf);
	if (error == 0)
		wb_idb_leaf_close(&leaf);
	return error;
}

/* Walks an open leaf from its start against the model. */
static int
walk_matches(
	const struct wb_idb_leaf *leaf,
	const struct model_leaf *model)
{
	struct wb_idb_leaf_cursor cursor;
	struct wb_idb_leaf_item item;
	size_t at;
	int present;
	int ok;

	/* Every item in order, then the end. */
	memset(&cursor, 0, sizeof(cursor));
	ok = 1;
	for (at = 0;
	     at < model->count;
	     at++) {
		if (wb_idb_leaf_next(leaf, &cursor, &item, &present) != 0 || !present) {
			ok = 0;
			break;
		}

		if (!item_matches(&item, &model->items[at])) {
			ok = 0;
			break;
		}
	}

	if (ok && (wb_idb_leaf_next(leaf, &cursor, &item, &present) != 0 || present))
		ok = 0;
	wb_idb_leaf_cursor_release(&cursor);
	return ok;
}
#endif

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Test 2: the frozen samples are written byte for byte and read back. */
static void
test_samples(
	const struct sample *samples,
	size_t count)
{
	static struct model_leaf model;
	struct wb_buffer out;
	struct wb_idb_leaf leaf;
	unsigned char big[128];
	const unsigned char *data;
	size_t data_length;
	size_t at;
	int error;
	unsigned checked;

	checked = 0;
	for (at = 0;
	     at < count;
	     at++) {
		wb_buffer_init(&out);
		if (strcmp(samples[at].name, "leaf-version-2") == 0) {
			error = wb_idb_leaf_open(samples[at].bytes, samples[at].length, &leaf);
			check(error == ENOTSUP, "leaf-version-2 is ENOTSUP");
			checked++;
			continue;
		}

		if (strcmp(samples[at].name, "value-0") == 0) {
			make_big(big, sizeof(big));
			error = wb_idb_value_part_write(&out, 7, 0, big, sizeof(big));
			check(error == 0, "value-0 writes");
			check(same_bytes(out.data, out.length, samples[at].bytes, samples[at].length), "value-0 bytes");
			error = wb_idb_value_part_read(samples[at].bytes, samples[at].length, 7, 0, sizeof(big), &data, &data_length);
			check(error == 0 && same_bytes(data, data_length, big, sizeof(big)), "value-0 reads");
			wb_buffer_release(&out);
			checked++;
			continue;
		}

		if (strcmp(samples[at].name, "value-last") == 0) {
			unsigned char *whole;
			size_t index;

			whole = malloc(WB_IDB_VALUE_PART + 5U);
			if (whole == NULL)
				abort();
			make_big(whole, WB_IDB_VALUE_PART + 5U);
			error = wb_idb_value_part_write(&out, 300, 1, whole, WB_IDB_VALUE_PART + 5U);
			check(error == 0, "value-last writes");
			check(same_bytes(out.data, out.length, samples[at].bytes, samples[at].length), "value-last bytes");
			error = wb_idb_value_part_read(samples[at].bytes, samples[at].length, 300, 1, WB_IDB_VALUE_PART + 5U, &data, &data_length);
			index = WB_IDB_VALUE_PART;
			check(error == 0 && same_bytes(data, data_length, whole + index, 5), "value-last reads");
			free(whole);
			wb_buffer_release(&out);
			checked++;
			continue;
		}

		if (!sample_model(samples[at].name, &model)) {
			check(0, "a sample without a model");
			continue;
		}

		error = write_model(&model, &out);
		check(error == 0, samples[at].name);
		check(same_bytes(out.data, out.length, samples[at].bytes, samples[at].length), samples[at].name);
		error = wb_idb_leaf_open(samples[at].bytes, samples[at].length, &leaf);
		check(error == 0, samples[at].name);
		if (error == 0) {
			check(leaf.id.store == model.id.store && leaf.id.tree == model.id.tree, "sample head");
			check(leaf.id.index == model.id.index && leaf.id.number == model.id.number, "sample head numbers");
			check(leaf.count == model.count, "sample count");
			check(walk_matches(&leaf, &model), samples[at].name);
			wb_idb_leaf_close(&leaf);
		}

		model_clear(&model);
		wb_buffer_release(&out);
		checked++;
	}

	check(checked == 14, "all fourteen samples checked");
}

/* Test 3: every bit flip, every truncation and one more byte are all damage. */
static void
test_damage(
	const struct sample *samples,
	size_t count)
{
	unsigned char *copy;
	size_t at;
	size_t byte;
	size_t length;
	unsigned bit;
	unsigned wrong;
	unsigned notsup;
	int error;

	wrong = 0;
	notsup = 0;
	for (at = 0;
	     at < count;
	     at++) {
		/* One bit at a time, in a block of exactly the record's size. */
		copy = malloc(samples[at].length);
		if (copy == NULL)
			abort();
		for (byte = 0;
		     byte < samples[at].length;
		     byte++) {
			for (bit = 0;
			     bit < 8;
			     bit++) {
				memcpy(copy, samples[at].bytes, samples[at].length);
				copy[byte] ^= (unsigned char)(1U << bit);
				error = read_sample(samples[at].name, copy, samples[at].length);
				if (error == ENOTSUP)
					notsup++;
				if (error != EINVAL)
					wrong++;
			}
		}

		free(copy);

		/* Every shorter length. */
		for (length = 0;
		     length < samples[at].length;
		     length++) {
			copy = malloc(length + 1);
			if (copy == NULL)
				abort();
			memcpy(copy, samples[at].bytes, length);
			error = read_sample(samples[at].name, copy, length);
			if (error != EINVAL)
				wrong++;
			free(copy);
		}

		/* One byte more. */
		copy = malloc(samples[at].length + 1);
		if (copy == NULL)
			abort();
		memcpy(copy, samples[at].bytes, samples[at].length);
		copy[samples[at].length] = 0;
		error = read_sample(samples[at].name, copy, samples[at].length + 1);
		if (error != EINVAL)
			wrong++;
		free(copy);
	}

	check(wrong == 0, "every damaged sample is EINVAL");
	check(notsup == 0, "no damaged sample is ENOTSUP");
}

/* Opens a leaf record made by the test and reports the answer. */
static int
open_body(
	const struct bytes *body)
{
	struct bytes record;
	struct wb_idb_leaf leaf;
	int error;

	/* Makes the record with a right checksum. */
	memset(&record, 0, sizeof(record));
	make_record(&record, 'D', 1, body);
	error = wb_idb_leaf_open(record.data, record.length, &leaf);
	if (error == 0)
		wb_idb_leaf_close(&leaf);
	free(record.data);
	return error;
}

/*
 * One item written by hand: flags, the shared length given as its varint bytes,
 * the rest of the key and an inline payload of no bytes.
 */
static void
put_item(
	struct bytes *body,
	unsigned flags,
	const unsigned char *shared_bytes,
	size_t shared_count,
	const struct bytes *key,
	size_t from)
{
	/* Flags, shared length, rest, an empty value. */
	put_byte(body, flags);
	put_bytes(body, shared_bytes, shared_count);
	put_varint(body, key->length - from);
	put_bytes(body, key->data + from, key->length - from);
	put_byte(body, 0);
}

/* Test 4: records with a right checksum that break one rule each. */
static void
test_rules(void)
{
	static const unsigned char zero[1] = { 0 };
	static const unsigned char long_zero[2] = { 0x80, 0 };
	static const unsigned char eleven[11] = { 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01 };
	static const unsigned char tenth[10] = { 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x02 };
	struct wb_idb_leaf_id id;
	struct bytes body;
	struct bytes one;
	struct bytes two;
	struct bytes both;
	unsigned char shared[1];
	unsigned index;

	memset(&id, 0, sizeof(id));
	id.store = 1;
	id.number = 1;
	memset(&body, 0, sizeof(body));
	memset(&one, 0, sizeof(one));
	memset(&two, 0, sizeof(two));
	memset(&both, 0, sizeof(both));
	key_number(&one, 1.0, 0x10);
	key_number(&two, 2.0, 0x10);
	/* The numbers 1 and 2 share the tag and nothing else. */
	shared[0] = 1;

	/* A right record, to be sure the hand writing is right. */
	put_leaf_head(&body, &id, 0, 2);
	put_item(&body, 0, zero, 1, &one, 0);
	put_item(&body, 0, shared, 1, &two, 1);
	check(open_body(&body) == 0, "hand-written record opens");

	/* Keys out of order, and twice the same key. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 2);
	put_item(&body, 0, zero, 1, &two, 0);
	put_item(&body, 0, shared, 1, &one, 1);
	check(open_body(&body) == EINVAL, "keys out of order");

	body.length = 0;
	put_leaf_head(&body, &id, 0, 2);
	put_item(&body, 0, zero, 1, &one, 0);
	shared[0] = (unsigned char)one.length;
	put_item(&body, 0, shared, 1, &one, one.length);
	check(open_body(&body) == EINVAL, "the same key, all shared");
	shared[0] = 1;
	body.length = 0;
	put_leaf_head(&body, &id, 0, 2);
	put_item(&body, 0, zero, 1, &one, 0);
	put_item(&body, 0, shared, 1, &one, 1);
	check(open_body(&body) == EINVAL, "the same key, short shared");

	/* A shared length shorter than the common beginning. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 2);
	put_item(&body, 0, zero, 1, &one, 0);
	put_item(&body, 0, zero, 1, &two, 0);
	check(open_body(&body) == EINVAL, "shared shorter than it could be");

	/* A shared length longer than the key before. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 2);
	put_item(&body, 0, zero, 1, &one, 0);
	shared[0] = (unsigned char)(one.length + 1);
	put_item(&body, 0, shared, 1, &two, 1);
	check(open_body(&body) == EINVAL, "shared longer than the key before");
	shared[0] = 1;

	/* The 17th item must not share. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 17);
	for (index = 0;
	     index < 17;
	     index++) {
		two.length = 0;
		key_number(&two, (double)index + 1.0, 0x10);
		if (index == 0)
			put_item(&body, 0, zero, 1, &two, 0);
		else if (index == 16)
			put_item(&body, 0, shared, 1, &two, 1);
		else
			put_item(&body, 0, shared, 1, &two, 1);
	}

	check(open_body(&body) == EINVAL, "the 17th item shares");
	two.length = 0;
	key_number(&two, 2.0, 0x10);

	/* Varints longer than needed, too long, and overflowing. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 0, long_zero, 2, &one, 0);
	check(open_body(&body) == EINVAL, "a long varint");
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 0, eleven, 11, &one, 0);
	check(open_body(&body) == EINVAL, "an eleven byte varint");
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 0, tenth, 10, &one, 0);
	check(open_body(&body) == EINVAL, "a varint above 64 bits");

	/* Bytes after the last item. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 0, zero, 1, &one, 0);
	put_byte(&body, 0);
	check(open_body(&body) == EINVAL, "a byte after the items");

	/* A flag that is not known. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 8, zero, 1, &one, 0);
	check(open_body(&body) == EINVAL, "an unknown flag");

	/* The head: a count that lies, the zero, the tree and the index number. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 2);
	put_item(&body, 0, zero, 1, &one, 0);
	check(open_body(&body) == EINVAL, "one item fewer than said");
	body.length = 0;
	put_leaf_head(&body, &id, 0, 0);
	put_item(&body, 0, zero, 1, &one, 0);
	check(open_body(&body) == EINVAL, "one item more than said");
	body.length = 0;
	put_leaf_head(&body, &id, 0, UINT64_C(1) << 62);
	put_item(&body, 0, zero, 1, &one, 0);
	check(open_body(&body) == EINVAL, "a huge count");
	body.length = 0;
	put_leaf_head(&body, &id, 1, 0);
	check(open_body(&body) == EINVAL, "the zero is not");
	id.tree = 3;
	body.length = 0;
	put_leaf_head(&body, &id, 0, 0);
	check(open_body(&body) == EINVAL, "a tree that does not exist");
	id.tree = WB_IDB_TREE_DATA;
	id.index = 2;
	body.length = 0;
	put_leaf_head(&body, &id, 0, 0);
	check(open_body(&body) == EINVAL, "an index number without an index");
	id.index = 0;

	/* Keys of the wrong number for the tree. */
	put_bytes(&both, one.data, one.length);
	put_bytes(&both, two.data, two.length);
	id.tree = WB_IDB_TREE_INDEX;
	id.index = 1;
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 0, zero, 1, &both, 0);
	check(open_body(&body) == 0, "an index item of two keys opens");
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 0, zero, 1, &one, 0);
	check(open_body(&body) == EINVAL, "an index item of one key");
	id.tree = WB_IDB_TREE_DATA;
	id.index = 0;
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 0, zero, 1, &both, 0);
	check(open_body(&body) == EINVAL, "a data item of two keys");

	/* The inject mark is of data trees only; an index item holds no value. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 4, zero, 1, &one, 0);
	check(open_body(&body) == 0, "a data item with the inject mark opens");
	id.tree = WB_IDB_TREE_BACK;
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 4, zero, 1, &one, 0);
	check(open_body(&body) == EINVAL, "a back item with the inject mark");
	id.tree = WB_IDB_TREE_INDEX;
	id.index = 1;
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_item(&body, 4, zero, 1, &both, 0);
	check(open_body(&body) == EINVAL, "an index item with the inject mark");
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_byte(&body, 0);
	put_byte(&body, 0);
	put_varint(&body, both.length);
	put_bytes(&body, both.data, both.length);
	put_varint(&body, 1);
	put_byte(&body, 9);
	check(open_body(&body) == EINVAL, "an index item with a value");
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_byte(&body, 2);
	put_byte(&body, 0);
	put_varint(&body, both.length);
	put_bytes(&body, both.data, both.length);
	put_varint(&body, 3);
	put_varint(&body, 40000);
	put_le(&body, 1, 8);
	check(open_body(&body) == EINVAL, "an index item with a value outside");
	id.tree = WB_IDB_TREE_DATA;
	id.index = 0;

	/* An original that is the key, one that is another key, and one of another length. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_byte(&body, 1);
	put_byte(&body, 0);
	put_varint(&body, one.length);
	put_bytes(&body, one.data, one.length);
	put_varint(&body, one.length);
	put_bytes(&body, one.data, one.length);
	put_byte(&body, 0);
	check(open_body(&body) == EINVAL, "an original equal to the key");
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_byte(&body, 1);
	put_byte(&body, 0);
	put_varint(&body, one.length);
	put_bytes(&body, one.data, one.length);
	put_varint(&body, two.length);
	put_bytes(&body, two.data, two.length);
	put_byte(&body, 0);
	check(open_body(&body) == EINVAL, "an original of another key");
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_byte(&body, 1);
	put_byte(&body, 0);
	put_varint(&body, one.length);
	put_bytes(&body, one.data, one.length);
	put_varint(&body, one.length - 1);
	put_bytes(&body, one.data, one.length - 1);
	put_byte(&body, 0);
	check(open_body(&body) == EINVAL, "a short original");

	/* A value outside of no bytes, and a rest of no bytes. */
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_byte(&body, 2);
	put_byte(&body, 0);
	put_varint(&body, one.length);
	put_bytes(&body, one.data, one.length);
	put_varint(&body, 3);
	put_varint(&body, 0);
	put_le(&body, 0, 8);
	check(open_body(&body) == EINVAL, "a value outside of no bytes");
	body.length = 0;
	put_leaf_head(&body, &id, 0, 1);
	put_byte(&body, 0);
	put_byte(&body, 0);
	put_byte(&body, 0);
	put_byte(&body, 0);
	put_byte(&body, 0);
	check(open_body(&body) == EINVAL, "a key of no bytes");

	/* Another kind of record is not a leaf. */
	{
		struct bytes record;
		struct wb_idb_leaf leaf;

		memset(&record, 0, sizeof(record));
		body.length = 0;
		put_leaf_head(&body, &id, 0, 0);
		make_record(&record, 'V', 1, &body);
		check(wb_idb_leaf_open(record.data, record.length, &leaf) == EINVAL, "a V is not a leaf");
		make_record(&record, 'D', 0, &body);
		check(wb_idb_leaf_open(record.data, record.length, &leaf) == ENOTSUP, "a version 0 is not known");
		free(record.data);
	}

	free(body.data);
	free(one.data);
	free(two.data);
	free(both.data);
}

/* The writer refuses what breaks the rules and stays failed. */
static void
test_writer_refusals(void)
{
	struct wb_idb_leaf_writer writer;
	struct wb_idb_leaf_id id;
	struct wb_idb_leaf_item item;
	struct wb_buffer out;
	struct bytes one;
	struct bytes two;
	struct bytes both;

	memset(&id, 0, sizeof(id));
	memset(&one, 0, sizeof(one));
	memset(&two, 0, sizeof(two));
	memset(&both, 0, sizeof(both));
	key_number(&one, 1.0, 0x10);
	key_number(&two, 2.0, 0x10);
	put_bytes(&both, one.data, one.length);
	put_bytes(&both, two.data, two.length);
	wb_buffer_init(&out);

	/* Out of order, then every later call answers the same. */
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins");
	memset(&item, 0, sizeof(item));
	item.key = two.data;
	item.key_length = two.length;
	check(wb_idb_leaf_put(&writer, &item) == 0, "writer takes the first item");
	item.key = one.data;
	item.key_length = one.length;
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses a lower key");
	item.key = two.data;
	item.key_length = two.length;
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer stays failed");
	check(wb_idb_leaf_end(&writer) == EINVAL, "a failed writer does not end");
	wb_idb_leaf_writer_release(&writer);

	/* The same key twice. */
	out.length = 0;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins again");
	check(wb_idb_leaf_put(&writer, &item) == 0, "writer takes an item");
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses the same key");
	wb_idb_leaf_writer_release(&writer);

	/* The wrong number of keys, and a key that is not one. */
	out.length = 0;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins for two keys");
	item.key = both.data;
	item.key_length = both.length;
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses two keys in data");
	wb_idb_leaf_writer_release(&writer);
	out.length = 0;
	id.tree = WB_IDB_TREE_INDEX;
	id.index = 1;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins an index");
	item.key = one.data;
	item.key_length = one.length;
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses one key in an index");
	wb_idb_leaf_writer_release(&writer);
	id.tree = WB_IDB_TREE_DATA;
	id.index = 0;

	/* An original that is the key, and a value outside of no bytes. */
	out.length = 0;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins for an original");
	item.key = one.data;
	item.key_length = one.length;
	item.original = one.data;
	item.original_length = one.length;
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses a needless original");
	wb_idb_leaf_writer_release(&writer);
	out.length = 0;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins for an outside value");
	item.original = NULL;
	item.original_length = 0;
	item.outside = 1;
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses an empty outside value");
	wb_idb_leaf_writer_release(&writer);

	/* A leaf ends once, and takes nothing after its end. */
	out.length = 0;
	item.outside = 0;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins to end");
	check(wb_idb_leaf_end(&writer) == 0, "writer ends an empty leaf");
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer takes nothing after the end");
	wb_idb_leaf_writer_release(&writer);

	/* A record larger than storage keeps: one payload, then two that add up. */
	{
		static unsigned char big_payload[33U * 1024U * 1024U];
		struct bytes three;

		memset(&three, 0, sizeof(three));
		key_number(&three, 3.0, 0x10);
		out.length = 0;
		check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins for a huge payload");
		item.key = one.data;
		item.key_length = one.length;
		item.payload = big_payload;
		item.payload_length = 64U * 1024U * 1024U + 1U;
		check(wb_idb_leaf_put(&writer, &item) == EFBIG, "writer refuses a payload above a record");
		wb_idb_leaf_writer_release(&writer);
		out.length = 0;
		check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins for two payloads");
		item.payload_length = sizeof(big_payload);
		check(wb_idb_leaf_put(&writer, &item) == 0, "writer takes a payload that fits");
		item.key = three.data;
		item.key_length = three.length;
		check(wb_idb_leaf_put(&writer, &item) == EFBIG, "writer refuses what takes the record past its size");
		check(wb_idb_leaf_end(&writer) == EFBIG, "a too large leaf does not end");
		wb_idb_leaf_writer_release(&writer);
		item.payload = NULL;
		item.payload_length = 0;
		free(three.data);
	}

	/* The inject mark and values of the other trees. */
	item.original = NULL;
	item.original_length = 0;
	item.key = one.data;
	item.key_length = one.length;
	out.length = 0;
	id.tree = WB_IDB_TREE_BACK;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins back");
	item.inject = 1;
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses the mark in back");
	wb_idb_leaf_writer_release(&writer);
	id.tree = WB_IDB_TREE_INDEX;
	id.index = 1;
	item.key = both.data;
	item.key_length = both.length;
	out.length = 0;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins an index for the mark");
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses the mark in an index");
	wb_idb_leaf_writer_release(&writer);
	item.inject = 0;
	item.payload = one.data;
	item.payload_length = 1;
	out.length = 0;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins an index for a value");
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses a value in an index");
	wb_idb_leaf_writer_release(&writer);
	item.payload = NULL;
	item.payload_length = 0;
	item.outside = 1;
	item.value_length = 40000;
	out.length = 0;
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins an index for an outside value");
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses an outside value in an index");
	wb_idb_leaf_writer_release(&writer);
	item.outside = 0;
	item.value_length = 0;
	id.tree = WB_IDB_TREE_DATA;
	id.index = 0;

	/* A failed writer takes its record back; what was there before stays; a whole record stays. */
	out.length = 0;
	wb_buffer_append(&out, "keep", 4);
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins after other bytes");
	item.key = two.data;
	item.key_length = two.length;
	check(wb_idb_leaf_put(&writer, &item) == 0, "writer takes an item after other bytes");
	item.key = one.data;
	item.key_length = one.length;
	check(wb_idb_leaf_put(&writer, &item) == EINVAL, "writer refuses the order after other bytes");
	check(out.length == 4 && memcmp(out.data, "keep", 4) == 0, "the buffer is back after a failed put");
	wb_idb_leaf_writer_release(&writer);
	check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins to stay");
	check(wb_idb_leaf_end(&writer) == 0, "writer ends to stay");
	{
		size_t whole;
		uint64_t sum;

		whole = out.length;
		check(wb_idb_record_checksum(out.data + 4, whole - 4, &sum) == 0, "the checksum is given");
		check(sum == ((uint64_t)out.data[28] | ((uint64_t)out.data[29] << 8) | ((uint64_t)out.data[30] << 16) | ((uint64_t)out.data[31] << 24) | ((uint64_t)out.data[32] << 32) | ((uint64_t)out.data[33] << 40) | ((uint64_t)out.data[34] << 48) | ((uint64_t)out.data[35] << 56)), "the checksum is the header's");
		check(wb_idb_record_checksum(out.data + 4, 31, &sum) == EINVAL, "no checksum of less than a header");
		check(wb_idb_record_checksum(out.data, whole, &sum) == EINVAL, "no checksum of what is not a record");
		check(wb_idb_leaf_end(&writer) == EINVAL, "writer ends once");
		check(out.length == whole, "a whole record stays after a late failure");
		check(wb_idb_record_begin(&out, 0x5aU, &whole) == EINVAL, "a kind not known is not begun");
	}

	wb_idb_leaf_writer_release(&writer);

	/* A head that is not right. */
	out.length = 0;
	id.tree = 3;
	check(wb_idb_leaf_begin(&writer, &out, &id) == EINVAL, "writer refuses a tree");
	wb_idb_leaf_writer_release(&writer);
	id.tree = WB_IDB_TREE_BACK;
	id.index = 1;
	check(wb_idb_leaf_begin(&writer, &out, &id) == EINVAL, "writer refuses an index number");
	wb_idb_leaf_writer_release(&writer);

	wb_buffer_release(&out);
	free(one.data);
	free(two.data);
	free(both.data);
}

/* Makes one random key of the engine's writer, maybe with a -0. */
static void
random_key(
	struct bytes *key,
	struct bytes *original,
	unsigned depth)
{
	struct wb_idb_key_writer writer;
	uint16_t units[8];
	unsigned char bytes[8];
	size_t length;
	size_t at;
	unsigned kind;
	unsigned elements;
	double number;

	wb_idb_key_writer_begin(&writer);
	kind = (unsigned)(rng_next() % (depth == 0 ? 5U : 4U));
	length = (size_t)(rng_next() % 7U);
	for (at = 0;
	     at < 8;
	     at++) {
		units[at] = (uint16_t)(rng_next() % 3U == 0 ? rng_next() : 'a' + rng_next() % 4U);
		bytes[at] = (unsigned char)(rng_next() % 3U == 0 ? rng_next() : rng_next() % 4U);
	}

	number = (double)(int)(rng_next() % 41U) - 20.0;
	if (rng_next() % 7U == 0)
		number = -0.0;
	if (kind == 0) {
		wb_idb_key_writer_number(&writer, number);
	} else if (kind == 1) {
		wb_idb_key_writer_date(&writer, number * 1000.0);
	} else if (kind == 2) {
		wb_idb_key_writer_string(&writer, units, length);
	} else if (kind == 3) {
		wb_idb_key_writer_binary(&writer, bytes, length);
	} else {
		wb_idb_key_writer_array_open(&writer);
		elements = (unsigned)(rng_next() % 3U);
		while (elements-- != 0) {
			if (rng_next() % 2U == 0)
				wb_idb_key_writer_number(&writer, rng_next() % 5U == 0 ? -0.0 : (double)(rng_next() % 5U));
			else
				wb_idb_key_writer_string(&writer, units, length % 3U);
		}

		wb_idb_key_writer_array_close(&writer);
	}

	if (wb_idb_key_writer_end(&writer) != 0)
		abort();
	put_bytes(key, writer.key.data, writer.key.length);
	if (writer.minus_zero)
		put_bytes(original, writer.original.data, writer.original.length);
	wb_idb_key_writer_release(&writer);
}

/* Compares two model items by their keys, for qsort. */
static int
model_order(
	const void *a,
	const void *b)
{
	const struct model_item *first;
	const struct model_item *second;

	first = a;
	second = b;
	return wb_idb_key_compare(first->key.data, first->key.length, second->key.data, second->key.length);
}

/* Builds a random leaf of up to 500 items in the order of their keys. */
static void
random_leaf(
	struct model_leaf *leaf)
{
	struct model_item *item;
	struct bytes second_key;
	struct bytes second_original;
	struct bytes merged;
	size_t wanted;
	size_t at;
	size_t kept;
	size_t length;
	size_t index;

	leaf->id.store = (uint32_t)rng_next();
	leaf->id.tree = (uint32_t)(rng_next() % 3U);
	leaf->id.index = 0;
	if (leaf->id.tree == WB_IDB_TREE_INDEX)
		leaf->id.index = (uint32_t)rng_next();
	leaf->id.number = rng_next();
	wanted = (size_t)(rng_next() % 501U);
	for (at = 0;
	     at < wanted;
	     at++) {
		item = &leaf->items[at];
		random_key(&item->key, &item->original, 0);
		if (leaf->id.tree == WB_IDB_TREE_INDEX) {
			memset(&second_key, 0, sizeof(second_key));
			memset(&second_original, 0, sizeof(second_original));
			random_key(&second_key, &second_original, 0);
			if (item->original.length != 0 || second_original.length != 0) {
				memset(&merged, 0, sizeof(merged));
				if (item->original.length != 0)
					put_bytes(&merged, item->original.data, item->original.length);
				else
					put_bytes(&merged, item->key.data, item->key.length);
				if (second_original.length != 0)
					put_bytes(&merged, second_original.data, second_original.length);
				else
					put_bytes(&merged, second_key.data, second_key.length);
				item->original.length = 0;
				put_bytes(&item->original, merged.data, merged.length);
				free(merged.data);
			}

			put_bytes(&item->key, second_key.data, second_key.length);
			free(second_key.data);
			free(second_original.data);
		}

		if (leaf->id.tree == WB_IDB_TREE_DATA && rng_next() % 5U == 0)
			item->inject = 1;
		if (leaf->id.tree == WB_IDB_TREE_INDEX) {
			/* An index item holds no value. */
		} else if (rng_next() % 8U == 0) {
			item->outside = 1;
			item->value_number = rng_next() >> (rng_next() % 64U);
			item->value_length = (rng_next() >> (rng_next() % 64U)) + 1U;
			item->value_hash = rng_next();
		} else {
			length = (size_t)(rng_next() % TEST_PAYLOAD_MAX);
			for (index = 0;
			     index < length;
			     index++)
				put_byte(&item->payload, (unsigned)(rng_next() & 0xffU));
		}
	}

	leaf->count = wanted;

	/* Sorts by key and drops the keys seen twice. */
	qsort(leaf->items, leaf->count, sizeof(leaf->items[0]), model_order);
	kept = 0;
	for (at = 0;
	     at < leaf->count;
	     at++) {
		if (kept != 0 && model_order(&leaf->items[kept - 1], &leaf->items[at]) == 0) {
			free(leaf->items[at].key.data);
			free(leaf->items[at].original.data);
			free(leaf->items[at].payload.data);
			memset(&leaf->items[at], 0, sizeof(leaf->items[at]));
			continue;
		}

		if (kept != at) {
			leaf->items[kept] = leaf->items[at];
			memset(&leaf->items[at], 0, sizeof(leaf->items[at]));
		}

		kept++;
	}

	leaf->count = kept;
}

/* Seeks a key and compares what follows with the plain array. */
static int
seek_matches(
	const struct wb_idb_leaf *leaf,
	struct wb_idb_leaf_cursor *cursor,
	const struct model_leaf *model,
	const unsigned char *key,
	size_t length)
{
	struct wb_idb_leaf_item item;
	size_t first;
	int found;
	int expected;
	int present;

	/* The first item at or after the key, by a plain scan. */
	expected = 0;
	for (first = 0;
	     first < model->count;
	     first++) {
		int order;

		order = wb_idb_key_compare(model->items[first].key.data, model->items[first].key.length, key, length);
		if (order >= 0) {
			expected = order == 0;
			break;
		}
	}

	if (wb_idb_leaf_seek(leaf, cursor, key, length, &found) != 0)
		return 0;
	if (found != expected)
		return 0;
	if (wb_idb_leaf_next(leaf, cursor, &item, &present) != 0)
		return 0;
	if (first == model->count)
		return !present;
	if (!present)
		return 0;
	return item_matches(&item, &model->items[first]);
}

/* Test 6: random leaves answer as a plain array does. */
static void
test_random_leaves(void)
{
	static struct model_leaf model;
	struct wb_buffer out;
	struct bytes record;
	struct bytes between;
	struct wb_idb_leaf leaf;
	struct wb_idb_leaf_cursor cursor;
	struct wb_idb_leaf_item item;
	static const unsigned char high[1] = { 0xff };
	unsigned round;
	unsigned bad_bytes;
	unsigned bad_seek;
	unsigned bad_at;
	unsigned bad_walk;
	size_t items_total;
	size_t at;
	int present;
	int error;

	bad_bytes = 0;
	bad_seek = 0;
	bad_at = 0;
	bad_walk = 0;
	items_total = 0;
	memset(&record, 0, sizeof(record));
	memset(&between, 0, sizeof(between));
	for (round = 0;
	     round < 2000;
	     round++) {
		random_leaf(&model);
		items_total += model.count;
		wb_buffer_init(&out);
		error = write_model(&model, &out);
		encode_model(&model, &record);
		if (error != 0 || !same_bytes(out.data, out.length, record.data, record.length))
			bad_bytes++;
		if (wb_idb_leaf_open(record.data, record.length, &leaf) != 0) {
			bad_walk++;
			model_clear(&model);
			wb_buffer_release(&out);
			continue;
		}

		if (!walk_matches(&leaf, &model))
			bad_walk++;

		/* Every key, the keys just after each, before all and after all. */
		memset(&cursor, 0, sizeof(cursor));
		if (!seek_matches(&leaf, &cursor, &model, NULL, 0))
			bad_seek++;
		if (!seek_matches(&leaf, &cursor, &model, high, 1))
			bad_seek++;
		for (at = 0;
		     at < model.count;
		     at++) {
			if (!seek_matches(&leaf, &cursor, &model, model.items[at].key.data, model.items[at].key.length))
				bad_seek++;
			between.length = 0;
			put_bytes(&between, model.items[at].key.data, model.items[at].key.length);
			put_byte(&between, 0);
			if (!seek_matches(&leaf, &cursor, &model, between.data, between.length))
				bad_seek++;
		}

		/* Every place, in a random order, and the end. */
		for (at = 0;
		     at < model.count;
		     at++) {
			size_t pick;

			pick = (size_t)(rng_next() % model.count);
			if (wb_idb_leaf_at(&leaf, &cursor, pick) != 0 ||
			    wb_idb_leaf_next(&leaf, &cursor, &item, &present) != 0 ||
			    !present ||
			    !item_matches(&item, &model.items[pick]))
				bad_at++;
		}

		if (wb_idb_leaf_at(&leaf, &cursor, leaf.count) != 0 ||
		    wb_idb_leaf_next(&leaf, &cursor, &item, &present) != 0 ||
		    present)
			bad_at++;
		if (wb_idb_leaf_at(&leaf, &cursor, leaf.count + 1) != EINVAL)
			bad_at++;

		wb_idb_leaf_cursor_release(&cursor);
		wb_idb_leaf_close(&leaf);
		model_clear(&model);
		wb_buffer_release(&out);
	}

	free(record.data);
	free(between.data);
	printf("random leaves: 2000, %zu items\n", items_total);
	check(bad_bytes == 0, "random leaves: the writer's bytes are the description's");
	check(bad_walk == 0, "random leaves: walking");
	check(bad_seek == 0, "random leaves: seeking");
	check(bad_at == 0, "random leaves: at");
}

/* Test 5: random damage under a right checksum never breaks the reader. */
static void
test_fuzz(
	const struct sample *samples,
	size_t count)
{
	static struct model_leaf model;
	struct bytes seeds[16];
	size_t seed_count;
	unsigned char *copy;
	struct bytes body;
	struct bytes record;
	struct wb_idb_leaf leaf;
	struct wb_idb_leaf_cursor cursor;
	struct wb_idb_leaf_item item;
	unsigned char *previous;
	size_t previous_length;
	size_t at;
	size_t steps;
	size_t position;
	unsigned round;
	unsigned opened;
	unsigned changes;
	unsigned kind;
	unsigned bad;
	int present;
	int found;

	/* The leaves of the samples and some random small ones to damage. */
	seed_count = 0;
	for (at = 0;
	     at < count;
	     at++) {
		if (strncmp(samples[at].name, "leaf-", 5) != 0)
			continue;
		memset(&seeds[seed_count], 0, sizeof(seeds[seed_count]));
		put_bytes(&seeds[seed_count], samples[at].bytes + 32, samples[at].length - 32);
		seed_count++;
	}

	memset(&record, 0, sizeof(record));
	while (seed_count < 16) {
		do {
			random_leaf(&model);
			if (model.count > 60)
				model_clear(&model);
		} while (model.count == 0);
		encode_model(&model, &record);
		memset(&seeds[seed_count], 0, sizeof(seeds[seed_count]));
		put_bytes(&seeds[seed_count], record.data + 32, record.length - 32);
		seed_count++;
		model_clear(&model);
	}

	opened = 0;
	bad = 0;
	memset(&body, 0, sizeof(body));
	for (round = 0;
	     round < 100000;
	     round++) {
		at = (size_t)(rng_next() % seed_count);
		body.length = 0;
		put_bytes(&body, seeds[at].data, seeds[at].length);

		/* A few changed, inserted, removed or cut bytes. */
		changes = 1U + (unsigned)(rng_next() % 4U);
		while (changes-- != 0) {
			kind = (unsigned)(rng_next() % 5U);
			if (body.length == 0) {
				put_byte(&body, (unsigned)(rng_next() & 0xffU));
				continue;
			}

			position = (size_t)(rng_next() % body.length);
			if (kind == 0) {
				body.data[position] ^= (unsigned char)(1U << (rng_next() % 8U));
			} else if (kind == 1) {
				body.data[position] = (unsigned char)rng_next();
			} else if (kind == 2) {
				put_byte(&body, 0);
				memmove(body.data + position + 1, body.data + position, body.length - position - 1);
				body.data[position] = (unsigned char)rng_next();
			} else if (kind == 3) {
				memmove(body.data + position, body.data + position + 1, body.length - position - 1);
				body.length--;
			} else {
				body.length = position;
			}
		}

		make_record(&record, 'D', 1, &body);
		copy = malloc(record.length);
		if (copy == NULL)
			abort();
		memcpy(copy, record.data, record.length);
		if (wb_idb_leaf_open(copy, record.length, &leaf) == 0) {
			opened++;

			/* An opened leaf walks to its end with ascending keys. */
			memset(&cursor, 0, sizeof(cursor));
			previous = NULL;
			previous_length = 0;
			for (steps = 0;
			     steps <= leaf.count;
			     steps++) {
				if (wb_idb_leaf_next(&leaf, &cursor, &item, &present) != 0) {
					bad++;
					break;
				}

				if (!present)
					break;
				if (steps != 0 && wb_idb_key_compare(previous, previous_length, item.key, item.key_length) >= 0)
					bad++;
				free(previous);
				previous = malloc(item.key_length);
				if (previous == NULL)
					abort();
				memcpy(previous, item.key, item.key_length);
				previous_length = item.key_length;
			}

			if (steps != leaf.count)
				bad++;
			if (previous != NULL &&
			    wb_idb_leaf_seek(&leaf, &cursor, previous, previous_length, &found) != 0)
				bad++;
			free(previous);
			wb_idb_leaf_cursor_release(&cursor);
			wb_idb_leaf_close(&leaf);
		}

		free(copy);
	}

	printf("damaged leaves: 100000, %u opened\n", opened);
	check(bad == 0, "damaged leaves that open walk in order");
	for (at = 0;
	     at < seed_count;
	     at++)
		free(seeds[at].data);
	free(body.data);
	free(record.data);
}

/* Writes a string key of exactly length bytes, its units all the letter. */
static void
long_string_key(
	struct bytes *out,
	size_t length,
	char letter)
{
	size_t at;

	/* The tag, the units (letter plus one), the end. */
	put_byte(out, 0x30);
	for (at = 0;
	     at < length - 2U;
	     at++)
		put_byte(out, (unsigned)letter + 1U);
	put_byte(out, 0);
}

/* Puts one key into a leaf of a tree and reports the put's answer; opens what was written. */
static int
put_one_key(
	uint32_t tree,
	const struct bytes *key)
{
	struct wb_idb_leaf_writer writer;
	struct wb_idb_leaf_id id;
	struct wb_idb_leaf_item item;
	struct wb_idb_leaf leaf;
	struct wb_buffer out;
	int error;

	memset(&id, 0, sizeof(id));
	id.store = 1;
	id.tree = tree;
	id.number = 1;
	if (tree == WB_IDB_TREE_INDEX)
		id.index = 1;
	memset(&item, 0, sizeof(item));
	item.key = key->data;
	item.key_length = key->length;
	wb_buffer_init(&out);
	error = wb_idb_leaf_begin(&writer, &out, &id);
	if (error == 0)
		error = wb_idb_leaf_put(&writer, &item);
	if (error == 0)
		error = wb_idb_leaf_end(&writer);
	wb_idb_leaf_writer_release(&writer);
	if (error == 0) {
		error = wb_idb_leaf_open(out.data, out.length, &leaf);
		if (error == 0)
			wb_idb_leaf_close(&leaf);
	}

	wb_buffer_release(&out);
	return error;
}

/* The bounds: keys of 1 MiB and one more, and a record of 64 MiB and one more. */
static void
test_boundaries(void)
{
	static const size_t limit = 1024U * 1024U;
	struct wb_idb_leaf_writer writer;
	struct wb_idb_leaf_id id;
	struct wb_idb_leaf_item item;
	struct wb_idb_leaf leaf;
	struct wb_buffer out;
	struct bytes key;
	struct bytes longer;
	struct bytes body;
	struct bytes record;
	struct bytes small;
	unsigned char *payload;
	unsigned char number[9] = { 0x10, 0xbf, 0xf0, 0, 0, 0, 0, 0, 0 };
	size_t room;
	size_t length;
	int delta;
	int error;

	/* A data key, and either key of an index item, may be 1 MiB and no more. */
	memset(&key, 0, sizeof(key));
	memset(&longer, 0, sizeof(longer));
	memset(&small, 0, sizeof(small));
	memset(&body, 0, sizeof(body));
	memset(&record, 0, sizeof(record));
	key_string(&small, "b");
	for (delta = 0;
	     delta < 2;
	     delta++) {
		key.length = 0;
		long_string_key(&key, limit + (size_t)delta, 'a');
		check(put_one_key(WB_IDB_TREE_DATA, &key) == (delta == 0 ? 0 : EINVAL), "a data key at the limit");
		longer.length = 0;
		put_bytes(&longer, key.data, key.length);
		put_bytes(&longer, small.data, small.length);
		check(put_one_key(WB_IDB_TREE_INDEX, &longer) == (delta == 0 ? 0 : EINVAL), "an index key at the limit");
		longer.length = 0;
		put_bytes(&longer, small.data, small.length);
		put_bytes(&longer, key.data, key.length);
		check(put_one_key(WB_IDB_TREE_INDEX, &longer) == (delta == 0 ? 0 : EINVAL), "a primary key at the limit");

		/* The reader refuses the same, written by hand. */
		memset(&id, 0, sizeof(id));
		id.store = 1;
		id.number = 1;
		body.length = 0;
		put_leaf_head(&body, &id, 0, 1);
		put_byte(&body, 0);
		put_byte(&body, 0);
		put_varint(&body, key.length);
		put_bytes(&body, key.data, key.length);
		put_byte(&body, 0);
		make_record(&record, 'D', 1, &body);
		error = wb_idb_leaf_open(record.data, record.length, &leaf);
		check(error == (delta == 0 ? 0 : EINVAL), "a hand-written data key at the limit");
		if (error == 0)
			wb_idb_leaf_close(&leaf);
	}

	longer.length = 0;
	long_string_key(&longer, limit, 'a');
	long_string_key(&longer, limit, 'b');
	check(put_one_key(WB_IDB_TREE_INDEX, &longer) == 0, "an index item of two keys of 1 MiB");

	/* A record of exactly 64 MiB is written and read; one byte more is refused. */
	room = 64U * 1024U * 1024U - 32U - 32U - (1U + 1U + 1U + 9U + 4U);
	payload = calloc(1, room + 1U);
	if (payload == NULL)
		abort();
	for (delta = 0;
	     delta < 2;
	     delta++) {
		memset(&id, 0, sizeof(id));
		id.store = 1;
		id.number = 1;
		memset(&item, 0, sizeof(item));
		item.key = number;
		item.key_length = sizeof(number);
		item.payload = payload;
		item.payload_length = room + (size_t)delta;
		wb_buffer_init(&out);
		check(wb_idb_leaf_begin(&writer, &out, &id) == 0, "writer begins a full record");
		error = wb_idb_leaf_put(&writer, &item);
		if (delta != 0) {
			check(error == EFBIG, "a record one byte past 64 MiB is refused");
			check(out.length == 0, "and the buffer is back");
		} else {
			check(error == 0, "a record of 64 MiB takes its item");
			check(wb_idb_leaf_end(&writer) == 0, "and ends");
			check(out.length == 64U * 1024U * 1024U, "at exactly 64 MiB");
			error = wb_idb_leaf_open(out.data, out.length, &leaf);
			check(error == 0, "and opens");
			if (error == 0)
				wb_idb_leaf_close(&leaf);
		}

		wb_idb_leaf_writer_release(&writer);
		wb_buffer_release(&out);
	}

	/* A record past 64 MiB with a right checksum is damage to the reader. */
	length = 64U * 1024U * 1024U - 32U + 1U;
	free(payload);
	payload = calloc(1, length);
	if (payload == NULL)
		abort();
	body.length = 0;
	put_bytes(&body, payload, length);
	make_record(&record, 'D', 1, &body);
	check(wb_idb_leaf_open(record.data, record.length, &leaf) == EINVAL, "a record past 64 MiB is damage");

	free(payload);
	free(key.data);
	free(longer.data);
	free(small.data);
	free(body.data);
	free(record.data);
}

/* A cursor's own key may be given back to seek, in the same leaf or another. */
static void
test_own_key(void)
{
	static struct model_leaf small;
	static struct model_leaf wide;
	struct wb_idb_leaf leaf;
	struct wb_idb_leaf other;
	struct wb_idb_leaf_cursor cursor;
	struct wb_idb_leaf_item item;
	struct bytes first;
	struct bytes second;
	struct bytes key;
	char text[16];
	size_t at;
	unsigned wrong;
	int found;
	int present;

	/* A leaf of several blocks of short keys. */
	memset(&first, 0, sizeof(first));
	memset(&second, 0, sizeof(second));
	memset(&key, 0, sizeof(key));
	small.id.store = 1;
	small.id.number = 1;
	for (at = 0;
	     at < 40;
	     at++) {
		snprintf(text, sizeof(text), "m%02zu", at);
		key.length = 0;
		key_string(&key, text);
		model_add(&small, &key, NULL, 0);
	}

	encode_model(&small, &first);

	/* Another leaf whose first key is long, so that the cursor's buffer moves. */
	wide.id.store = 1;
	wide.id.number = 2;
	key.length = 0;
	long_string_key(&key, 3000, 'b');
	model_add(&wide, &key, NULL, 0);
	key.length = 0;
	key_string(&key, "m00");
	model_add(&wide, &key, NULL, 0);
	encode_model(&wide, &second);

	check(wb_idb_leaf_open(first.data, first.length, &leaf) == 0, "the short leaf opens");
	check(wb_idb_leaf_open(second.data, second.length, &other) == 0, "the wide leaf opens");
	memset(&cursor, 0, sizeof(cursor));
	wrong = 0;
	for (at = 0;
	     at < small.count;
	     at++) {
		if (wb_idb_leaf_at(&leaf, &cursor, at) != 0 ||
		    wb_idb_leaf_next(&leaf, &cursor, &item, &present) != 0 ||
		    !present ||
		    wb_idb_leaf_seek(&leaf, &cursor, item.key, item.key_length, &found) != 0 ||
		    !found ||
		    cursor.item != at)
			wrong++;
	}

	check(wrong == 0, "seeking a cursor's own key in its leaf");
	wb_idb_leaf_cursor_release(&cursor);

	/* The key from the short leaf, sought in the wide one with the same cursor. */
	check(wb_idb_leaf_next(&leaf, &cursor, &item, &present) == 0 && present, "the first short item");
	check(wb_idb_leaf_seek(&other, &cursor, item.key, item.key_length, &found) == 0, "seeking it in another leaf");
	check(found == 1 && cursor.item == 1, "and finding it there");
	wb_idb_leaf_cursor_release(&cursor);
	wb_idb_leaf_close(&leaf);
	wb_idb_leaf_close(&other);
	model_clear(&small);
	model_clear(&wide);
	free(first.data);
	free(second.data);
	free(key.data);
}

/* The V records: parts of a value, and what is not that part. */
static void
test_parts(void)
{
	struct wb_buffer out;
	unsigned char *value;
	const unsigned char *data;
	size_t data_length;
	size_t length;
	uint32_t at;
	int error;

	length = WB_IDB_VALUE_PART + 5U;
	value = malloc(length);
	if (value == NULL)
		abort();
	for (data_length = 0;
	     data_length < length;
	     data_length++)
		value[data_length] = (unsigned char)(data_length * 31U);

	/* Two parts: a full one and the rest. */
	for (at = 0;
	     at < 2;
	     at++) {
		wb_buffer_init(&out);
		error = wb_idb_value_part_write(&out, 9, at, value, length);
		check(error == 0, "a part is written");
		error = wb_idb_value_part_read(out.data, out.length, 9, at, length, &data, &data_length);
		check(error == 0, "a part is read");
		check(data_length == (at == 0 ? WB_IDB_VALUE_PART : 5U), "a part has its size");
		check(error == 0 && memcmp(data, value + (size_t)at * WB_IDB_VALUE_PART, data_length) == 0, "a part has its bytes");
		check(wb_idb_value_part_read(out.data, out.length, 8, at, length, &data, &data_length) == EINVAL, "another value");
		check(wb_idb_value_part_read(out.data, out.length, 9, at ^ 1U, length, &data, &data_length) == EINVAL, "another part");
		check(wb_idb_value_part_read(out.data, out.length, 9, at, length + 1U, &data, &data_length) == EINVAL, "another length");
		check(wb_idb_value_part_read(out.data, out.length, 9, at, 0, &data, &data_length) == EINVAL, "no length");
		wb_buffer_release(&out);
	}

	/* A part past the end and an empty value are refused; out stays as it was. */
	wb_buffer_init(&out);
	wb_buffer_append(&out, "keep", 4);
	check(wb_idb_value_part_write(&out, 9, 2, value, length) == EINVAL, "a part past the end");
	check(wb_idb_value_part_write(&out, 9, 0, value, 0) == EINVAL, "an empty value");
	check(out.length == 4, "a refused part leaves the buffer");

	/* A record is written after what the buffer holds. */
	check(wb_idb_value_part_write(&out, 9, 0, value, 8) == 0, "a part after other bytes");
	check(wb_idb_value_part_read(out.data + 4, out.length - 4, 9, 0, 8, &data, &data_length) == 0, "and it reads");
	wb_buffer_release(&out);
	free(value);
}
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/*
 * Writes a data leaf of count string keys of key_length bytes that differ from
 * one another only near their end.
 */
static void
long_key_leaf(
	struct bytes *record,
	size_t key_length,
	size_t count)
{
	struct wb_idb_leaf_id id;
	struct bytes body;
	unsigned char *key;
	size_t shared;
	size_t at;
	size_t number;
	unsigned char *before;

	memset(&id, 0, sizeof(id));
	memset(&body, 0, sizeof(body));
	key = malloc(key_length);
	before = malloc(key_length);
	if (key == NULL || before == NULL)
		abort();
	memset(key, 'x', key_length);
	key[0] = 0x30;
	key[key_length - 1] = 0;
	put_leaf_head(&body, &id, 0, count);
	for (at = 0;
	     at < count;
	     at++) {
		/* The two characters before the end count the items in base 126. */
		number = at;
		key[key_length - 2] = (unsigned char)(2U + number % 126U);
		key[key_length - 3] = (unsigned char)(2U + number / 126U);
		shared = 0;
		if (at % 16 != 0) {
			while (before[shared] == key[shared])
				shared++;
		}

		put_byte(&body, 0);
		put_varint(&body, shared);
		put_varint(&body, key_length - shared);
		put_bytes(&body, key + shared, key_length - shared);
		put_byte(&body, 0);
		memcpy(before, key, key_length);
	}

	make_record(record, 'D', 1, &body);
	free(body.data);
	free(key);
	free(before);
}

/* Test 7: a small record of long shared keys takes little memory to open. */
static void
test_memory(void)
{
	static const size_t keys[2] = { 1024U * 1024U, 64U * 1024U };
	static const size_t counts[2] = { 992, 10000 };
	struct bytes record;
	struct wb_idb_leaf leaf;
	size_t total;
	unsigned index;
	int error;

	memset(&record, 0, sizeof(record));
	for (index = 0;
	     index < 2;
	     index++) {
		long_key_leaf(&record, keys[index], counts[index]);
		alloc_reset(0);
		error = wb_idb_leaf_open(record.data, record.length, &leaf);
		total = alloc_total_bytes;
		alloc_stop();
		printf("long keys: %zu items of %zu bytes, record %zu, allocated %zu, keys %zu\n", counts[index], keys[index], record.length, total, counts[index] * keys[index]);
		check(record.length <= 64U * 1024U * 1024U, "the record fits a storage record");
		check(error == 0, "a leaf of long keys opens");
		check(total <= record.length + 4U * 1024U * 1024U, "opening takes at most the input and 4 MiB");
		if (error == 0)
			wb_idb_leaf_close(&leaf);
	}

	free(record.data);
}

/* Runs every kind of operation once, giving the first error. */
static int
exercise(
	const struct model_leaf *model,
	const struct bytes *record,
	unsigned char *value)
{
	struct wb_buffer out;
	struct wb_idb_leaf leaf;
	struct wb_idb_leaf_cursor cursor;
	struct wb_idb_leaf_item item;
	int present;
	int found;
	int error;

	/* The writer; a failed one leaves what the buffer held before. */
	wb_buffer_init(&out);
	error = wb_buffer_append(&out, "keep", 4);
	if (error == 0)
		error = write_model(model, &out);
	if (error != 0) {
		if (out.length != 4 && out.length != 0)
			error = EIO;
		wb_buffer_release(&out);
		return error;
	}

	wb_buffer_release(&out);

	/* A V record. */
	wb_buffer_init(&out);
	error = wb_idb_value_part_write(&out, 1, 0, value, 5000);
	if (error != 0 && out.length != 0)
		error = EIO;
	wb_buffer_release(&out);
	if (error != 0)
		return error;

	/* Opening, seeking, placing and walking. */
	error = wb_idb_leaf_open(record->data, record->length, &leaf);
	if (error != 0)
		return error;
	memset(&cursor, 0, sizeof(cursor));
	error = wb_idb_leaf_seek(&leaf, &cursor, model->items[model->count / 2].key.data, model->items[model->count / 2].key.length, &found);
	if (error == 0)
		error = wb_idb_leaf_next(&leaf, &cursor, &item, &present);
	if (error == 0)
		error = wb_idb_leaf_seek(&leaf, &cursor, item.key, item.key_length, &found);
	if (error == 0)
		error = wb_idb_leaf_at(&leaf, &cursor, model->count - 1);
	while (error == 0) {
		error = wb_idb_leaf_next(&leaf, &cursor, &item, &present);
		if (error == 0 && !present)
			break;
	}

	wb_idb_leaf_cursor_release(&cursor);
	wb_idb_leaf_close(&leaf);
	return error;
}

/*
 * Walks a leaf with each allocation of next failing in turn: the call after the
 * ENOMEM gives the same item, and the walk goes on whole.
 */
static void
retry_next(
	const struct model_leaf *model,
	const struct bytes *record)
{
	struct wb_idb_leaf leaf;
	struct wb_idb_leaf_cursor cursor;
	struct wb_idb_leaf_item item;
	size_t fail_at;
	size_t failed;
	size_t at;
	unsigned wrong;
	int present;
	int error;

	wrong = 0;
	failed = 0;
	check(wb_idb_leaf_open(record->data, record->length, &leaf) == 0, "the leaf to retry opens");
	for (fail_at = 1;
	     fail_at < 100;
	     fail_at++) {
		memset(&cursor, 0, sizeof(cursor));
		alloc_reset(fail_at);
		for (at = 0;
		     at < model->count;
		     at++) {
			error = wb_idb_leaf_next(&leaf, &cursor, &item, &present);
			if (error == ENOMEM) {
				failed++;
				alloc_fail_at = 0;
				error = wb_idb_leaf_next(&leaf, &cursor, &item, &present);
			}

			if (error != 0 || !present || item.key_length != model->items[at].key.length ||
			    memcmp(item.key, model->items[at].key.data, item.key_length) != 0) {
				wrong++;
				break;
			}
		}

		alloc_stop();
		wb_idb_leaf_cursor_release(&cursor);
		if (alloc_call_count < fail_at)
			break;
	}

	wb_idb_leaf_close(&leaf);
	printf("retried next: %zu failures\n", failed);
	check(failed != 0, "next failed at least once");
	check(wrong == 0, "next goes on after ENOMEM");
}

/* Test 8: every N-th allocation failing gives ENOMEM and leaks nothing. */
static void
test_oom(void)
{
	static struct model_leaf model;
	static unsigned char value[5000];
	struct bytes record;
	struct bytes key;
	unsigned char payload[TEST_PAYLOAD_MAX];
	char text[32];
	size_t live;
	size_t fail_at;
	unsigned index;
	unsigned wrong;
	unsigned leaked;
	int error;

	/* A leaf of several blocks whose keys grow, so that buffers grow too. */
	memset(&record, 0, sizeof(record));
	memset(&key, 0, sizeof(key));
	memset(payload, 7, sizeof(payload));
	model.id.store = 1;
	model.id.number = 1;
	for (index = 0;
	     index < 70;
	     index++) {
		static char longer[2048];

		memset(longer, 'a', sizeof(longer));
		snprintf(text, sizeof(text), "%04u", index);
		memcpy(longer, text, 4);
		longer[4 + index * 25] = '\0';
		key.length = 0;
		key_string(&key, longer);
		model_add(&model, &key, payload, index % TEST_PAYLOAD_MAX);
	}

	encode_model(&model, &record);

	wrong = 0;
	leaked = 0;
	for (fail_at = 1;
	     fail_at < 10000;
	     fail_at++) {
		live = alloc_live_count;
		alloc_reset(fail_at);
		error = exercise(&model, &record, value);
		alloc_stop();
		if (alloc_live_count != live)
			leaked++;

		/* Past the last allocation the run succeeds; before it, only ENOMEM. */
		if (alloc_call_count < fail_at) {
			check(error == 0, "a run without a failure succeeds");
			break;
		}

		if (error != ENOMEM)
			wrong++;
	}

	printf("allocation failures: %zu allocation calls covered\n", fail_at - 1);
	check(wrong == 0, "a failed allocation gives ENOMEM");
	check(leaked == 0, "a failed allocation leaks nothing");
	retry_next(&model, &record);
	model_clear(&model);
	free(record.data);
	free(key.data);
}
#endif

/* Runs the parts of the test this build holds. */
int
main(
	int argc,
	char **argv)
{
	static struct sample samples[16];
	size_t count;
	size_t at;

	if (argc < 2) {
		printf("usage: %s SAMPLES\nFAIL\n", argv[0]);
		return 1;
	}

	count = load_samples(argv[1], samples, 16);
	check(count == 14, "the sample file has fourteen records");

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_memory();
	test_oom();
#else
	test_samples(samples, count);
	test_damage(samples, count);
	test_rules();
	test_writer_refusals();
	test_random_leaves();
	test_fuzz(samples, count);
	test_parts();
	test_boundaries();
	test_own_key();
#endif

	for (at = 0;
	     at < count;
	     at++)
		free(samples[at].bytes);
	printf("checks %u, failures %u\n", test_checks, test_failures);
	if (test_failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	printf("PASS\n");
	return 0;
}
