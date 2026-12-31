/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the IndexedDB log records (storage/indexed-log).
 *
 * Built twice by tests/browser-indexed-log-host-test.sh: with ASan and UBSan
 * (the frozen samples, damaged records, random logs, the record limit), and
 * with INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (every N-th allocation
 * failing while a record is written, and no allocation while one is read).
 *
 * The test builds records with its own encoder, taken from the description of
 * the format and not from the code under test, and compares bytes.
 */

#include "base/base.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-log.h"
#include "storage/records.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The fixed values of the sample records. */
#define TEST_K			UINT64_C(0x0123456789abcdef)
#define TEST_DB			3U
#define TEST_BIG		40000U
#define TEST_BACK_VALUE		70000U

/* The most changes a sample or a random log of the test holds. */
#define TEST_CHANGES_MAX	24U

/* The most bytes of one key or payload of the test. */
#define TEST_KEY_MAX		64U

/* The next number of a generator at its largest: 2^53 + 1. */
#define TEST_GENERATOR_MAX	UINT64_C(9007199254740993)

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

/* One change as the test holds it, owning the bytes of its keys and value. */
struct model_change {
	int kind;
	uint32_t store;
	uint32_t tree;
	uint32_t index;
	unsigned char key[TEST_KEY_MAX];
	size_t key_length;
	unsigned char original[TEST_KEY_MAX];
	size_t original_length;
	const unsigned char *payload;
	size_t payload_length;
	int outside;
	int inject;
	int existed;
	uint64_t value_number;
	uint64_t value_length;
	uint64_t value_hash;
	uint64_t number;
};

/* A log the test describes: its head and its changes. */
struct model_log {
	struct wb_idb_log_id id;
	struct model_change changes[TEST_CHANGES_MAX];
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

#ifndef INDEXED_TEST_ALLOC_HOOK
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

#endif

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

#ifndef INDEXED_TEST_ALLOC_HOOK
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

#endif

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

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Builds a whole record: header, checksum and the body, with the letter and version given. */
static void
make_record(
	struct bytes *out,
	unsigned kind,
	unsigned version,
	const struct bytes *body)
{
	static const unsigned char zero[8] = { 0 };
	uint64_t hash;
	struct bytes all = { NULL, 0, 0 };
	unsigned index;

	/* The header with a zero checksum, then the checksum over the whole. */
	put_bytes(&all, "KLIDB\r\n", 8);
	put_le(&all, kind, 4);
	put_le(&all, version, 4);
	put_le(&all, body->length, 8);
	put_bytes(&all, zero, 8);
	put_bytes(&all, body->data, body->length);
	hash = fnv(all.data, all.length);
	for (index = 0;
	     index < 8;
	     index++)
		all.data[24U + index] = (unsigned char)(hash >> (8U * index));
	put_bytes(out, all.data, all.length);
	free(all.data);
}

/* Appends the head of a log body. */
static void
put_head(
	struct bytes *out,
	const struct wb_idb_log_id *id,
	uint32_t flags,
	uint32_t count)
{
	put_le(out, id->k, 8);
	put_le(out, id->database, 8);
	put_le(out, id->number, 8);
	put_le(out, id->before, 8);
	put_le(out, id->own, 8);
	put_le(out, flags, 4);
	put_le(out, count, 4);
}

/* Appends one change the way the description of the format says. */
static void
put_change(
	struct bytes *out,
	const struct model_change *change)
{
	unsigned flags;

	put_byte(out, (unsigned)change->kind);
	put_varint(out, change->store);
	switch (change->kind) {
	case WB_IDB_CHANGE_PUT:
		flags = 0;
		if (change->original_length != 0)
			flags |= 1U;
		if (change->outside)
			flags |= 2U;
		if (change->inject)
			flags |= 4U;
		if (change->existed)
			flags |= 8U;
		put_byte(out, change->tree);
		put_varint(out, change->index);
		put_byte(out, flags);
		put_run(out, change->key, change->key_length);
		if (change->original_length != 0)
			put_run(out, change->original, change->original_length);
		if (change->outside) {
			put_varint(out, change->value_number);
			put_varint(out, change->value_length);
			put_le(out, change->value_hash, 8);
		} else {
			put_run(out, change->payload, change->payload_length);
		}
		break;
	case WB_IDB_CHANGE_DELETE:
		put_byte(out, change->tree);
		put_varint(out, change->index);
		put_run(out, change->key, change->key_length);
		break;
	case WB_IDB_CHANGE_GENERATOR:
	case WB_IDB_CHANGE_DROP:
		put_varint(out, change->number);
		break;
	default:
		break;
	}
}

/* Builds the whole record of a model log. */
static void
encode_model(
	struct bytes *out,
	const struct model_log *log,
	unsigned version)
{
	struct bytes body = { NULL, 0, 0 };
	size_t index;

	put_head(&body, &log->id, log->id.last ? 1U : 0U, (uint32_t)log->count);
	for (index = 0;
	     index < log->count;
	     index++)
		put_change(&body, &log->changes[index]);
	make_record(out, 0x4cU, version, &body);
	free(body.data);
}

#endif

/* Appends the key of a number to key, giving the new length: tag 0x10 and the big-endian bits made to order. */
static size_t
key_number(
	unsigned char *key,
	size_t length,
	double value)
{
	uint64_t bits;
	unsigned index;

	memcpy(&bits, &value, sizeof(bits));
	if ((bits >> 63) != 0)
		bits = ~bits;
	else
		bits |= UINT64_C(1) << 63;
	key[length] = 0x10U;
	for (index = 0;
	     index < 8;
	     index++)
		key[length + 1U + index] = (unsigned char)(bits >> (56U - 8U * index));
	return length + 9U;
}

/* Appends the key of -0 as an original key keeps it. */
static size_t
key_minus_zero(
	unsigned char *key,
	size_t length)
{
	static const unsigned char minus[9] = { 0x10, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

	memcpy(key + length, minus, sizeof(minus));
	return length + sizeof(minus);
}

/* Appends the key of a string of plain characters: tag 0x30, each character plus one, and a zero. */
static size_t
key_string(
	unsigned char *key,
	size_t length,
	const char *text)
{
	key[length] = 0x30U;
	length++;
	while (*text != '\0') {
		key[length] = (unsigned char)(*text + 1);
		length++;
		text++;
	}
	key[length] = 0x00U;
	return length + 1U;
}

/* Gives a new change at the end of a model log, filled with zeros. */
static struct model_change *
model_add(
	struct model_log *log,
	int kind,
	uint32_t store)
{
	struct model_change *change;

	change = &log->changes[log->count];
	log->count++;
	memset(change, 0, sizeof(*change));
	change->kind = kind;
	change->store = store;
	return change;
}

/* Gives a change of a tree. */
static struct model_change *
model_tree(
	struct model_log *log,
	int kind,
	uint32_t store,
	uint32_t tree,
	uint32_t index)
{
	struct model_change *change;

	change = model_add(log, kind, store);
	change->tree = tree;
	change->index = index;
	return change;
}

/* Starts the head of a model log. */
static void
model_head(
	struct model_log *log,
	uint64_t number,
	uint64_t before,
	uint64_t own,
	int last)
{
	memset(log, 0, sizeof(*log));
	log->id.k = TEST_K;
	log->id.database = TEST_DB;
	log->id.number = number;
	log->id.before = before;
	log->id.own = own;
	log->id.last = last;
}

/* The bytes 0, 1, 2 ... that the large outside value of a sample holds. */
static unsigned char sample_big[TEST_BIG];

/* The zeros that the back value of a sample holds. */
static unsigned char sample_zeros[TEST_BACK_VALUE];

/* The two values inside of the samples. */
static unsigned char sample_value[2] = { 0x01, 0x04 };
static unsigned char sample_value_one[3] = { 0x01, 0x04, 0x03 };

/* What a back item holds in log-all, built by build_samples. */
static unsigned char sample_back[64];
static size_t sample_back_length;

/* Fills the values the samples hold, and the back item: index, how many keys, the keys. */
static void
build_samples(void)
{
	struct bytes back = { NULL, 0, 0 };
	unsigned char key[TEST_KEY_MAX];
	size_t length;
	unsigned index;

	for (index = 0;
	     index < TEST_BIG;
	     index++)
		sample_big[index] = (unsigned char)(index & 0xffU);

	/* Index 2 has one key, "t"; index 5 has two, "a" and "b". */
	put_varint(&back, 2);
	put_varint(&back, 1);
	length = key_string(key, 0, "t");
	put_bytes(&back, key, length);
	put_varint(&back, 5);
	put_varint(&back, 2);
	length = key_string(key, 0, "a");
	put_bytes(&back, key, length);
	length = key_string(key, 0, "b");
	put_bytes(&back, key, length);
	memcpy(sample_back, back.data, back.length);
	sample_back_length = back.length;
	free(back.data);
}

/* Describes log-one: one put of the number 1. */
static void
sample_one(
	struct model_log *log)
{
	struct model_change *change;

	model_head(log, 12, UINT64_C(0x99aabbccddeeff00), 0x5555, 1);
	change = model_tree(log, WB_IDB_CHANGE_PUT, 1, WB_IDB_TREE_DATA, 0);
	change->key_length = key_number(change->key, 0, 1.0);
	change->payload = sample_value_one;
	change->payload_length = sizeof(sample_value_one);
}

/* Describes log-all: every kind of change and every flag of a put. */
static void
sample_all(
	struct model_log *log)
{
	struct model_change *change;

	model_head(log, 13, 0x77, 0x6666, 1);
	model_add(log, WB_IDB_CHANGE_CLEAR, 1);
	change = model_tree(log, WB_IDB_CHANGE_DELETE, 3, WB_IDB_TREE_DATA, 0);
	change->key_length = key_number(change->key, 0, 7.0);
	change = model_tree(log, WB_IDB_CHANGE_DELETE, 3, WB_IDB_TREE_BACK, 0);
	change->key_length = key_number(change->key, 0, 7.0);
	change = model_tree(log, WB_IDB_CHANGE_DELETE, 3, WB_IDB_TREE_INDEX, 2);
	change->key_length = key_string(change->key, 0, "old");
	change->key_length = key_number(change->key, change->key_length, 7.0);
	change = model_tree(log, WB_IDB_CHANGE_PUT, 3, WB_IDB_TREE_DATA, 0);
	change->key_length = key_number(change->key, 0, 0.0);
	change->original_length = key_minus_zero(change->original, 0);
	change->payload = sample_value;
	change->payload_length = sizeof(sample_value);
	change->inject = 1;
	change = model_tree(log, WB_IDB_CHANGE_PUT, 3, WB_IDB_TREE_DATA, 0);
	change->key_length = key_number(change->key, 0, 8.0);
	change->outside = 1;
	change->value_number = 201;
	change->value_length = TEST_BIG;
	change->value_hash = fnv(sample_big, TEST_BIG);
	change->existed = 1;
	change = model_tree(log, WB_IDB_CHANGE_PUT, 3, WB_IDB_TREE_BACK, 0);
	change->key_length = key_number(change->key, 0, 8.0);
	change->payload = sample_back;
	change->payload_length = sample_back_length;
	change = model_tree(log, WB_IDB_CHANGE_PUT, 3, WB_IDB_TREE_INDEX, 2);
	change->key_length = key_string(change->key, 0, "t");
	change->key_length = key_number(change->key, change->key_length, 8.0);
	change = model_tree(log, WB_IDB_CHANGE_PUT, 3, WB_IDB_TREE_INDEX, 5);
	change->key_length = key_string(change->key, 0, "a");
	change->key_length = key_number(change->key, change->key_length, 0.0);
	change->original_length = key_string(change->original, 0, "a");
	change->original_length = key_minus_zero(change->original, change->original_length);
	change = model_add(log, WB_IDB_CHANGE_GENERATOR, 3);
	change->number = 43;
	change = model_add(log, WB_IDB_CHANGE_DROP, 3);
	change->number = 4;
}

/* Describes log-first-part: a delete in a record that does not end the commit. */
static void
sample_first(
	struct model_log *log)
{
	struct model_change *change;

	model_head(log, 14, 0x88, 0x7777, 0);
	change = model_tree(log, WB_IDB_CHANGE_DELETE, 1, WB_IDB_TREE_DATA, 0);
	change->key_length = key_number(change->key, 0, 1.0);
}

/* Describes log-outside: a value outside in the data tree with the key put into it, and one in the back tree. */
static void
sample_outside(
	struct model_log *log)
{
	struct model_change *change;

	model_head(log, 15, 0x99, 0x8888, 1);
	change = model_tree(log, WB_IDB_CHANGE_PUT, 3, WB_IDB_TREE_DATA, 0);
	change->key_length = key_number(change->key, 0, 9.0);
	change->outside = 1;
	change->inject = 1;
	change->value_number = 202;
	change->value_length = TEST_BIG;
	change->value_hash = fnv(sample_big, TEST_BIG);
	change = model_tree(log, WB_IDB_CHANGE_PUT, 3, WB_IDB_TREE_BACK, 0);
	change->key_length = key_number(change->key, 0, 9.0);
	change->outside = 1;
	change->existed = 1;
	change->value_number = 203;
	change->value_length = TEST_BACK_VALUE;
	change->value_hash = fnv(sample_zeros, TEST_BACK_VALUE);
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

#ifndef INDEXED_TEST_ALLOC_HOOK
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

#endif

/* Turns a change of the model into the change given to the writer. */
static void
model_to_change(
	const struct model_change *model,
	struct wb_idb_log_change *change)
{
	memset(change, 0, sizeof(*change));
	change->kind = model->kind;
	change->store = model->store;
	change->tree = model->tree;
	change->index = model->index;
	if (model->kind == WB_IDB_CHANGE_PUT || model->kind == WB_IDB_CHANGE_DELETE) {
		change->item.key = model->key;
		change->item.key_length = model->key_length;
	}
	if (model->kind == WB_IDB_CHANGE_PUT) {
		if (model->original_length != 0) {
			change->item.original = model->original;
			change->item.original_length = model->original_length;
		}
		change->item.payload = model->payload;
		change->item.payload_length = model->payload_length;
		change->item.outside = model->outside;
		change->item.inject = model->inject;
		change->item.value_number = model->value_number;
		change->item.value_length = model->value_length;
		change->item.value_hash = model->value_hash;
		change->existed = model->existed;
	}
	change->number = model->number;
}

/* Writes a model log with the writer under test, giving the first error. */
static int
write_model(
	struct wb_buffer *out,
	const struct model_log *log,
	uint64_t *checksum)
{
	struct wb_idb_log_writer writer;
	struct wb_idb_log_change change;
	size_t index;
	int error;

	error = wb_idb_log_begin(&writer, out, &log->id);
	for (index = 0;
	     error == 0 && index < log->count;
	     index++) {
		model_to_change(&log->changes[index], &change);
		error = wb_idb_log_put(&writer, &change);
	}
	if (error == 0)
		error = wb_idb_log_end(&writer, log->id.last, checksum);
	return error;
}

#ifndef INDEXED_TEST_ALLOC_HOOK
/* Tells whether a run of bytes lies inside a record. */
static int
inside(
	const unsigned char *bytes,
	size_t length,
	const unsigned char *run,
	size_t run_length)
{
	if (run_length == 0)
		return 1;
	return run >= bytes && run + run_length <= bytes + length;
}

/* Tells whether two runs are the same bytes. */
static int
same(
	const unsigned char *left,
	size_t left_length,
	const unsigned char *right,
	size_t right_length)
{
	if (left_length != right_length)
		return 0;
	return left_length == 0 || memcmp(left, right, left_length) == 0;
}

/* Reads an opened log against the model: every field and every pointer. */
static void
walk_matches(
	const unsigned char *bytes,
	size_t length,
	const struct wb_idb_log *log,
	const struct model_log *model,
	const char *what)
{
	struct wb_idb_log_change change;
	const struct model_change *expected;
	size_t at;
	size_t index;
	int present;
	int error;

	check(log->id.k == model->id.k && log->id.database == model->id.database && log->id.number == model->id.number, what, "names");
	check(log->id.before == model->id.before && log->id.own == model->id.own && log->id.last == model->id.last, what, "chain");
	check(log->count == model->count, what, "count");
	at = 0;
	for (index = 0;
	     index < model->count;
	     index++) {
		expected = &model->changes[index];
		error = wb_idb_log_next(log, &at, &change, &present);
		check(error == 0 && present, what, "next");
		if (error != 0 || !present)
			return;
		check(change.kind == expected->kind && change.store == expected->store, what, "kind and store");
		check(change.tree == expected->tree && change.index == expected->index, what, "tree and index");
		check(change.number == expected->number, what, "number");
		check(change.existed == expected->existed, what, "existed");
		check(same(change.item.key, change.item.key_length, expected->key, expected->key_length), what, "key");
		check(same(change.item.original, change.item.original_length, expected->original, expected->original_length), what, "original");
		check(change.item.outside == expected->outside && change.item.inject == expected->inject, what, "item flags");
		if (!expected->outside)
			check(same(change.item.payload, change.item.payload_length, expected->payload, expected->payload_length), what, "payload");
		check(change.item.value_number == expected->value_number && change.item.value_length == expected->value_length, what, "value place");
		check(change.item.value_hash == expected->value_hash, what, "value hash");
		check(inside(bytes, length, change.item.key, change.item.key_length), what, "key in bytes");
		check(inside(bytes, length, change.item.original, change.item.original_length), what, "original in bytes");
		check(inside(bytes, length, change.item.payload, change.item.payload_length), what, "payload in bytes");
	}

	/* The end, asked again, and a place past the end. */
	error = wb_idb_log_next(log, &at, &change, &present);
	check(error == 0 && !present, what, "end");
	check(at == log->length, what, "place at end");
	at = log->length + 1U;
	error = wb_idb_log_next(log, &at, &change, &present);
	check(error == EINVAL && !present, what, "past the end");
}

/* The frozen samples: the same bytes written, the same changes read. */
static void
test_samples(
	const struct sample *samples,
	size_t count)
{
	static struct model_log model;
	static const struct {
		const char *name;
		void (*describe)(struct model_log *log);
	} list[] = {
		{ "log-one", sample_one },
		{ "log-all", sample_all },
		{ "log-first-part", sample_first },
		{ "log-outside", sample_outside }
	};
	struct bytes mine = { NULL, 0, 0 };
	struct wb_buffer out;
	const struct sample *sample;
	struct wb_idb_log log;
	uint64_t checksum;
	uint64_t header;
	size_t index;
	size_t at;
	int error;

	check(count == 12, "samples", "twelve lines");
	for (index = 0;
	     index < sizeof(list) / sizeof(list[0]);
	     index++) {
		sample = find_sample(samples, count, list[index].name);
		check(sample != NULL, list[index].name, "present");
		if (sample == NULL)
			continue;
		list[index].describe(&model);

		/* The test's own encoder agrees with the frozen bytes. */
		mine.length = 0;
		encode_model(&mine, &model, 1);
		check(mine.length == sample->length && memcmp(mine.data, sample->bytes, mine.length) == 0, list[index].name, "test encoder");

		/* The writer gives the same bytes after what the buffer held, and their checksum. */
		wb_buffer_init(&out);
		error = wb_buffer_append(&out, "before", 6);
		check(error == 0, list[index].name, "prefix");
		checksum = 0;
		error = write_model(&out, &model, &checksum);
		check(error == 0, list[index].name, "write");
		check(out.length == sample->length + 6U && memcmp(out.data, "before", 6) == 0, list[index].name, "length");
		check(out.length >= 6U && memcmp(out.data + 6, sample->bytes, sample->length) == 0, list[index].name, "bytes");
		header = 0;
		for (at = 0;
		     at < 8;
		     at++)
			header |= (uint64_t)sample->bytes[24U + at] << (8U * at);
		check(checksum == header, list[index].name, "checksum");
		wb_buffer_release(&out);

		/* Reading the sample gives the model back. */
		error = wb_idb_log_open(sample->bytes, sample->length, &log);
		check(error == 0, list[index].name, "open");
		if (error != 0)
			continue;
		check(log.checksum == header, list[index].name, "open checksum");
		walk_matches(sample->bytes, sample->length, &log, &model, list[index].name);
	}

	/* A newer version is left to a newer engine; the other records are not logs. */
	for (index = 0;
	     index < count;
	     index++) {
		if (strncmp(samples[index].name, "log-", 4) == 0)
			continue;
		error = wb_idb_log_open(samples[index].bytes, samples[index].length, &log);
		check(error == EINVAL, samples[index].name, "not a log");
		check(log.changes == NULL && log.count == 0, samples[index].name, "nothing held");
	}
	sample = find_sample(samples, count, "log-version-2");
	check(sample != NULL, "log-version-2", "present");
	if (sample != NULL) {
		error = wb_idb_log_open(sample->bytes, sample->length, &log);
		check(error == ENOTSUP, "log-version-2", "newer version");
		check(log.changes == NULL && log.count == 0, "log-version-2", "nothing held");
	}
	free(mine.data);
}

/* Every bit flip, every truncation and one byte more of every log sample is damage, never a newer version. */
static void
test_damage(
	const struct sample *samples,
	size_t count)
{
	struct wb_idb_log log;
	unsigned char *copy;
	size_t index;
	size_t bit;
	size_t length;
	unsigned not_supported;
	unsigned cases;
	int error;

	not_supported = 0;
	cases = 0;
	for (index = 0;
	     index < count;
	     index++) {
		if (strncmp(samples[index].name, "log-", 4) != 0)
			continue;
		copy = malloc(samples[index].length + 1U);
		if (copy == NULL)
			exit(2);

		/* Each bit, one at a time. */
		for (bit = 0;
		     bit < samples[index].length * 8U;
		     bit++) {
			memcpy(copy, samples[index].bytes, samples[index].length);
			copy[bit / 8U] ^= (unsigned char)(1U << (bit % 8U));
			error = wb_idb_log_open(copy, samples[index].length, &log);
			check(error == EINVAL, samples[index].name, "bit flip");
			if (error == ENOTSUP)
				not_supported++;
			cases++;
		}

		/* Each shorter length, given in a block of exactly that size so that a read past it is seen. */
		for (length = 0;
		     length < samples[index].length;
		     length++) {
			unsigned char *cut;

			cut = malloc(length == 0 ? 1U : length);
			if (cut == NULL)
				exit(2);
			memcpy(cut, samples[index].bytes, length);
			error = wb_idb_log_open(cut, length, &log);
			check(error == EINVAL, samples[index].name, "truncation");
			if (error == ENOTSUP)
				not_supported++;
			cases++;
			free(cut);
		}

		/* One byte more. */
		memcpy(copy, samples[index].bytes, samples[index].length);
		copy[samples[index].length] = 0;
		error = wb_idb_log_open(copy, samples[index].length + 1U, &log);
		check(error == EINVAL, samples[index].name, "one byte more");
		cases++;
		free(copy);
	}
	check(not_supported == 0, "damage", "no newer version");
	printf("damaged samples: %u cases\n", cases);
}

/* Opens a record built from a body of the test's own, in a block of exactly its size. */
static int
open_body(
	const struct bytes *body,
	unsigned version)
{
	struct bytes record = { NULL, 0, 0 };
	struct wb_idb_log log;
	unsigned char *copy;
	int error;

	make_record(&record, 0x4cU, version, body);
	copy = malloc(record.length);
	if (copy == NULL)
		exit(2);
	memcpy(copy, record.data, record.length);
	error = wb_idb_log_open(copy, record.length, &log);
	if (error != 0)
		check(log.changes == NULL && log.count == 0, "open_body", "nothing held");
	free(copy);
	free(record.data);
	return error;
}

/* Opens a log of one change written by the test's own encoder. */
static int
open_change(
	const struct model_change *change)
{
	static const struct wb_idb_log_id id = { TEST_K, TEST_DB, 1, 2, 3, 1 };
	struct bytes body = { NULL, 0, 0 };
	int error;

	put_head(&body, &id, 1, 1);
	put_change(&body, change);
	error = open_body(&body, 1);
	free(body.data);
	return error;
}

/* Opens a log of one change whose bytes are given. */
static int
open_raw(
	const unsigned char *change,
	size_t length)
{
	static const struct wb_idb_log_id id = { TEST_K, TEST_DB, 1, 2, 3, 1 };
	struct bytes body = { NULL, 0, 0 };
	int error;

	put_head(&body, &id, 1, 1);
	put_bytes(&body, change, length);
	error = open_body(&body, 1);
	free(body.data);
	return error;
}

/* Gives a put of a number key into the data tree with a two byte value. */
static void
plain_put(
	struct model_change *change)
{
	memset(change, 0, sizeof(*change));
	change->kind = WB_IDB_CHANGE_PUT;
	change->store = 1;
	change->key_length = key_number(change->key, 0, 1.0);
	change->payload = sample_value;
	change->payload_length = sizeof(sample_value);
}

/* Gives the error the writer answers to a change, checking that the record is taken back out. */
static int
write_one(
	const struct wb_idb_log_change *change)
{
	static const struct wb_idb_log_id id = { TEST_K, TEST_DB, 1, 2, 3, 1 };
	struct wb_idb_log_writer writer;
	struct wb_idb_log_change clear;
	struct wb_buffer out;
	uint64_t checksum;
	int error;
	int again;

	wb_buffer_init(&out);
	error = wb_buffer_append(&out, "keep", 4);
	check(error == 0, "write_one", "prefix");
	error = wb_idb_log_begin(&writer, &out, &id);
	check(error == 0, "write_one", "begin");
	error = wb_idb_log_put(&writer, change);
	if (error != 0) {
		/* The writer stays failed and the buffer holds what it held. */
		check(out.length == 4 && memcmp(out.data, "keep", 4) == 0, "write_one", "buffer restored");
		check(wb_idb_log_length(&writer) == 0, "write_one", "no length");
		memset(&clear, 0, sizeof(clear));
		clear.kind = WB_IDB_CHANGE_CLEAR;
		clear.store = 1;
		again = wb_idb_log_put(&writer, &clear);
		check(again == error, "write_one", "sticky put");
		again = wb_idb_log_end(&writer, 1, &checksum);
		check(again == error, "write_one", "sticky end");
		check(out.length == 4, "write_one", "buffer still restored");
	}
	wb_buffer_release(&out);
	return error;
}

/* Expects the writer and the reader to refuse the same change of the model. */
static void
refused(
	const struct model_change *change,
	const char *what)
{
	struct wb_idb_log_change out;
	int error;

	error = open_change(change);
	check(error == EINVAL, what, "read refuses");
	model_to_change(change, &out);
	error = write_one(&out);
	check(error == EINVAL, what, "write refuses");
}

/* Expects the writer and the reader to take a change of the model. */
static void
taken(
	const struct model_change *change,
	const char *what)
{
	struct wb_idb_log_change out;
	int error;

	error = open_change(change);
	check(error == 0, what, "read takes");
	model_to_change(change, &out);
	error = write_one(&out);
	check(error == 0, what, "write takes");
}

/* Records with a right checksum and one thing wrong, and the writer refusing the same. */
static void
test_rules(void)
{
	static unsigned char large[WB_IDB_PAYLOAD_INSIDE_MAX + 1U];
	static const struct wb_idb_log_id id = { TEST_K, TEST_DB, 1, 2, 3, 1 };
	struct wb_idb_log_id bad;
	struct wb_idb_log_writer writer;
	struct wb_idb_log_change change_out;
	struct wb_buffer out;
	struct model_change change;
	struct bytes body = { NULL, 0, 0 };
	struct bytes raw = { NULL, 0, 0 };
	unsigned char key[TEST_KEY_MAX];
	uint64_t checksum;
	unsigned index;
	size_t length;
	int error;

	/* The control: a plain change is taken. */
	plain_put(&change);
	taken(&change, "plain put");

	/* The kinds. */
	for (index = 0;
	     index < 3;
	     index++) {
		static const int kinds[3] = { 0, 6, 255 };

		plain_put(&change);
		change.kind = kinds[index];
		raw.length = 0;
		put_byte(&raw, (unsigned)change.kind);
		put_varint(&raw, 1);
		error = open_raw(raw.data, raw.length);
		check(error == EINVAL, "unknown kind", "read refuses");
		model_to_change(&change, &change_out);
		error = write_one(&change_out);
		check(error == EINVAL, "unknown kind", "write refuses");
	}

	/* The store and the index are never 0, and never larger than 32 bits. */
	plain_put(&change);
	change.store = 0;
	refused(&change, "store 0");
	memset(&change, 0, sizeof(change));
	change.kind = WB_IDB_CHANGE_CLEAR;
	refused(&change, "clear store 0");
	raw.length = 0;
	put_byte(&raw, WB_IDB_CHANGE_CLEAR);
	put_varint(&raw, UINT64_C(0x100000001));
	error = open_raw(raw.data, raw.length);
	check(error == EINVAL, "store over 32 bits", "not cut");
	raw.length = 0;
	put_byte(&raw, WB_IDB_CHANGE_DELETE);
	put_varint(&raw, 1);
	put_byte(&raw, WB_IDB_TREE_INDEX);
	put_varint(&raw, UINT64_C(0x100000001));
	length = key_number(key, 0, 1.0);
	length = key_number(key, length, 2.0);
	put_run(&raw, key, length);
	error = open_raw(raw.data, raw.length);
	check(error == EINVAL, "index over 32 bits", "not cut");

	/* The trees and the index numbers. */
	plain_put(&change);
	change.tree = 3;
	refused(&change, "tree 3");
	plain_put(&change);
	change.tree = 255;
	refused(&change, "tree 255");
	plain_put(&change);
	change.index = 1;
	refused(&change, "index on data");
	plain_put(&change);
	change.tree = WB_IDB_TREE_BACK;
	change.index = 1;
	refused(&change, "index on back");
	memset(&change, 0, sizeof(change));
	change.kind = WB_IDB_CHANGE_DELETE;
	change.store = 1;
	change.tree = WB_IDB_TREE_INDEX;
	change.key_length = key_number(change.key, 0, 1.0);
	change.key_length = key_number(change.key, change.key_length, 2.0);
	refused(&change, "index tree without index");
	change.index = 1;
	taken(&change, "index delete");

	/* The number of keys follows the tree. */
	change.key_length = key_number(change.key, 0, 1.0);
	refused(&change, "one key in an index");
	memset(&change, 0, sizeof(change));
	change.kind = WB_IDB_CHANGE_DELETE;
	change.store = 1;
	change.key_length = key_number(change.key, 0, 1.0);
	change.key_length = key_number(change.key, change.key_length, 2.0);
	refused(&change, "two keys in data");
	change.key_length = 0;
	refused(&change, "no key");
	change.key_length = key_number(change.key, 0, 1.0);
	change.key[change.key_length] = 0x55;
	change.key_length++;
	refused(&change, "bytes after the key");

	/* The flags of a put. */
	for (index = 4;
	     index < 8;
	     index++) {
		plain_put(&change);
		raw.length = 0;
		put_change(&raw, &change);
		raw.data[4] |= (unsigned char)(1U << index);
		error = open_raw(raw.data, raw.length);
		check(error == EINVAL, "unknown put flag", "read refuses");
	}

	/* The original key. */
	plain_put(&change);
	change.original_length = key_number(change.original, 0, 1.0);
	refused(&change, "original without -0");
	plain_put(&change);
	change.key_length = key_number(change.key, 0, 0.0);
	change.original_length = key_minus_zero(change.original, 0);
	taken(&change, "original with -0");
	change.original[change.original_length] = 0;
	change.original_length++;
	refused(&change, "original of another length");
	plain_put(&change);
	change.original_length = key_minus_zero(change.original, 0);
	refused(&change, "original that is another key");

	/* What the trees may hold. */
	plain_put(&change);
	change.tree = WB_IDB_TREE_BACK;
	change.inject = 1;
	refused(&change, "inject on back");
	plain_put(&change);
	change.tree = WB_IDB_TREE_INDEX;
	change.index = 1;
	change.key_length = key_number(change.key, change.key_length, 2.0);
	refused(&change, "value in an index");
	change.payload_length = 0;
	taken(&change, "index put");
	change.outside = 1;
	change.value_number = 1;
	change.value_length = 1;
	refused(&change, "outside in an index");

	/* A value outside has a length and a number. */
	plain_put(&change);
	change.payload_length = 0;
	change.outside = 1;
	change.value_number = 1;
	change.value_length = 1;
	taken(&change, "outside");
	change.value_length = 0;
	refused(&change, "outside length 0");
	change.value_length = 1;
	change.value_number = 0;
	refused(&change, "value number 0");

	/* The limit of a value inside, at it and one past it, in data and back. */
	for (index = 0;
	     index < 2;
	     index++) {
		plain_put(&change);
		if (index == 1)
			change.tree = WB_IDB_TREE_BACK;
		change.payload = large;
		change.payload_length = WB_IDB_PAYLOAD_INSIDE_MAX;
		taken(&change, "value of 32 KiB");
		change.payload_length = WB_IDB_PAYLOAD_INSIDE_MAX + 1U;
		refused(&change, "value past 32 KiB");
	}

	/* The generator's next number and a value number to drop. */
	memset(&change, 0, sizeof(change));
	change.kind = WB_IDB_CHANGE_GENERATOR;
	change.store = 1;
	refused(&change, "generator 0");
	change.number = 1;
	taken(&change, "generator 1");
	change.number = TEST_GENERATOR_MAX;
	taken(&change, "generator 2^53+1");
	change.number = TEST_GENERATOR_MAX + 1U;
	refused(&change, "generator 2^53+2");
	change.kind = WB_IDB_CHANGE_DROP;
	change.number = 0;
	refused(&change, "drop 0");
	change.number = 1;
	taken(&change, "drop 1");

	/* Forms that are not the shortest, a run past the end and a change cut short. */
	raw.length = 0;
	put_byte(&raw, WB_IDB_CHANGE_CLEAR);
	put_byte(&raw, 0x81);
	put_byte(&raw, 0x00);
	error = open_raw(raw.data, raw.length);
	check(error == EINVAL, "long varint", "read refuses");
	raw.length = 0;
	put_byte(&raw, WB_IDB_CHANGE_DELETE);
	put_varint(&raw, 1);
	put_byte(&raw, WB_IDB_TREE_DATA);
	put_varint(&raw, 0);
	put_varint(&raw, UINT64_C(0xffffffffffffffff));
	error = open_raw(raw.data, raw.length);
	check(error == EINVAL, "run past the end", "read refuses");
	plain_put(&change);
	raw.length = 0;
	put_change(&raw, &change);
	for (length = 1;
	     length < raw.length;
	     length++) {
		error = open_raw(raw.data, length);
		check(error == EINVAL, "change cut short", "read refuses");
	}
	plain_put(&change);
	change.payload_length = 0;
	change.outside = 1;
	change.value_number = 1;
	change.value_length = 1;
	raw.length = 0;
	put_change(&raw, &change);
	error = open_raw(raw.data, raw.length - 1U);
	check(error == EINVAL, "hash cut short", "read refuses");

	/* The head: numbers that are never 0, flags, the count and what follows the changes. */
	plain_put(&change);
	for (index = 0;
	     index < 6;
	     index++) {
		bad = id;
		body.length = 0;
		if (index == 0)
			bad.database = 0;
		if (index == 1)
			bad.number = 0;
		put_head(&body, &bad, index == 2 ? 2U : (index == 3 ? UINT32_C(0x80000000) : 1U), index == 4 ? 0U : (index == 5 ? 2U : 1U));
		if (index != 4)
			put_change(&body, &change);
		error = open_body(&body, 1);
		check(error == EINVAL, "head", "read refuses");
	}
	body.length = 0;
	put_head(&body, &id, 1, 1);
	put_change(&body, &change);
	put_change(&body, &change);
	error = open_body(&body, 1);
	check(error == EINVAL, "count too small", "read refuses");
	body.length = 0;
	put_head(&body, &id, 1, 1);
	put_change(&body, &change);
	put_byte(&body, 0);
	error = open_body(&body, 1);
	check(error == EINVAL, "byte after the changes", "read refuses");
	body.length = 0;
	put_head(&body, &id, 1, UINT32_C(0xffffffff));
	put_change(&body, &change);
	error = open_body(&body, 1);
	check(error == EINVAL, "count huge", "read refuses");
	for (length = 0;
	     length < 48;
	     length++) {
		body.length = 0;
		put_head(&body, &id, 1, 1);
		body.length = length;
		error = open_body(&body, 1);
		check(error == EINVAL, "short head", "read refuses");
	}

	/* A whole record of a newer version. */
	body.length = 0;
	put_head(&body, &id, 1, 1);
	put_change(&body, &change);
	error = open_body(&body, 2);
	check(error == ENOTSUP, "version 2", "newer");

	/* The writer's own rules: the names, a record with no change, a change after the end. */
	wb_buffer_init(&out);
	bad = id;
	bad.database = 0;
	error = wb_idb_log_begin(&writer, &out, &bad);
	check(error == EINVAL && out.length == 0, "begin database 0", "refused");
	bad = id;
	bad.number = 0;
	error = wb_idb_log_begin(&writer, &out, &bad);
	check(error == EINVAL && out.length == 0, "begin number 0", "refused");
	error = wb_idb_log_begin(&writer, &out, &id);
	check(error == 0, "begin", "good");
	error = wb_idb_log_end(&writer, 1, &checksum);
	check(error == EINVAL && out.length == 0, "end with no change", "refused");
	error = wb_idb_log_begin(&writer, &out, &id);
	check(error == 0, "begin again", "good");
	memset(&change_out, 0, sizeof(change_out));
	change_out.kind = WB_IDB_CHANGE_CLEAR;
	change_out.store = 1;
	error = wb_idb_log_put(&writer, &change_out);
	check(error == 0, "clear", "taken");
	check(wb_idb_log_length(&writer) == 32U + 48U + 2U, "length", "header, head and a clear");
	error = wb_idb_log_end(&writer, 0, &checksum);
	check(error == 0, "end", "good");
	length = out.length;
	error = wb_idb_log_put(&writer, &change_out);
	check(error == EINVAL && out.length == length, "put after end", "the record stays");
	error = wb_idb_log_put(&writer, NULL);
	check(error == EINVAL, "put missing", "refused");
	wb_buffer_release(&out);

	free(body.data);
	free(raw.data);
}

/*
 * The limit of a record: the change that would pass it is refused without
 * harming the writer, one that fits exactly is taken.
 */
static void
test_limit(void)
{
	static const struct wb_idb_log_id id = { TEST_K, TEST_DB, 1, 2, 3, 1 };
	static unsigned char payload[WB_IDB_PAYLOAD_INSIDE_MAX];
	struct wb_idb_log_writer writer;
	struct wb_idb_log_change change;
	struct wb_idb_log_change clear;
	struct wb_idb_log log;
	struct wb_buffer out;
	unsigned char key[TEST_KEY_MAX];
	uint64_t checksum;
	size_t room;
	size_t held;
	size_t exact;
	size_t prefix;
	uint32_t count;
	int error;

	wb_buffer_init(&out);
	error = wb_idb_log_begin(&writer, &out, &id);
	check(error == 0, "limit", "begin");
	memset(&change, 0, sizeof(change));
	change.kind = WB_IDB_CHANGE_PUT;
	change.store = 1;
	change.item.key = key;
	change.item.key_length = key_number(key, 0, 1.0);
	change.item.payload = payload;
	change.item.payload_length = sizeof(payload);
	count = 0;
	for (;;) {
		error = wb_idb_log_put(&writer, &change);
		if (error != 0)
			break;
		count++;
	}
	check(error == EFBIG, "limit", "refused at the limit");
	held = wb_idb_log_length(&writer);
	check(held <= WB_STORAGE_RECORD_MAX, "limit", "record within the limit");
	check(held > WB_STORAGE_RECORD_MAX - 40000U, "limit", "record near the limit");

	/*
	 * What is left takes one change of exactly that size: 1 kind, 1 store,
	 * 1 tree, 1 index, 1 flags, 1 + 9 of key, a two byte length and the value.
	 */
	room = WB_STORAGE_RECORD_MAX - held;
	exact = 0;
	for (prefix = 1;
	     prefix <= 3;
	     prefix++) {
		struct bytes measured = { NULL, 0, 0 };
		size_t candidate;

		if (room < 15U + prefix)
			break;
		candidate = room - 15U - prefix;
		put_varint(&measured, candidate);
		if (measured.length == prefix && candidate <= sizeof(payload))
			exact = candidate;
		free(measured.data);
	}
	check(exact != 0, "limit", "a value fills the room exactly");
	change.item.payload_length = exact + 1U;
	error = wb_idb_log_put(&writer, &change);
	check(error == EFBIG, "limit", "one byte too many");
	check(wb_idb_log_length(&writer) == held, "limit", "nothing left behind");
	change.item.payload_length = exact;
	error = wb_idb_log_put(&writer, &change);
	check(error == 0, "limit", "exactly the room");
	count++;
	check(wb_idb_log_length(&writer) == WB_STORAGE_RECORD_MAX, "limit", "at the limit");
	memset(&clear, 0, sizeof(clear));
	clear.kind = WB_IDB_CHANGE_CLEAR;
	clear.store = 1;
	error = wb_idb_log_put(&writer, &clear);
	check(error == EFBIG, "limit", "not even a clear");
	error = wb_idb_log_end(&writer, 1, &checksum);
	check(error == 0, "limit", "end after EFBIG");
	check(out.length == WB_STORAGE_RECORD_MAX, "limit", "whole record");
	error = wb_idb_log_open(out.data, out.length, &log);
	check(error == 0 && log.count == count && log.checksum == checksum, "limit", "opens");
	printf("limit: %u changes in %zu bytes\n", count, out.length);
	wb_buffer_release(&out);
}

/* Gives a random key of a tree into the change: one key, or two in an index. */
static void
random_key(
	struct model_change *change)
{
	static const char *const words[5] = { "a", "b", "word", "zz", "" };
	size_t length;
	unsigned keys;
	unsigned index;
	unsigned kind;
	int minus;
	size_t at;

	keys = change->tree == WB_IDB_TREE_INDEX ? 2U : 1U;
	length = 0;
	minus = 0;
	for (index = 0;
	     index < keys;
	     index++) {
		kind = (unsigned)(random_next() % 4U);
		if (kind == 0) {
			length = key_number(change->key, length, (double)(random_next() % 100000U) - 500.0);
		} else if (kind == 1) {
			length = key_string(change->key, length, words[random_next() % 5U]);
		} else if (kind == 2) {
			length = key_number(change->key, length, 0.0);
			minus = 1;
		} else {
			/* Never -0, which only an original key may hold. */
			length = key_number(change->key, length, -0.25 * (double)(1U + random_next() % 100U));
		}
	}
	change->key_length = length;

	/* A key of the number 0 may keep a -0 as its original. */
	if (minus && change->kind == WB_IDB_CHANGE_PUT && random_next() % 2U == 0) {
		memcpy(change->original, change->key, change->key_length);
		change->original_length = change->key_length;
		for (at = 0;
		     at + 9U <= change->original_length;
		     at++) {
			if (change->original[at] == 0x10U && change->original[at + 1U] == 0x80U &&
			    memcmp(change->original + at + 2U, "\0\0\0\0\0\0\0", 7) == 0) {
				key_minus_zero(change->original, at);
				break;
			}
		}
		if (memcmp(change->original, change->key, change->key_length) == 0)
			change->original_length = 0;
	}
}

/* Fills a random log. */
static void
random_log(
	struct model_log *log)
{
	static unsigned char values[WB_IDB_PAYLOAD_INSIDE_MAX];
	struct model_change *change;
	size_t count;
	size_t index;
	unsigned kind;
	unsigned at;

	for (at = 0;
	     at < 256;
	     at++)
		values[at] = (unsigned char)random_next();
	memset(log, 0, sizeof(*log));
	log->id.k = random_next();
	log->id.database = 1 + random_next() % 1000000U;
	log->id.number = 1 + random_next() % 1000000U;
	log->id.before = random_next();
	log->id.own = random_next();
	log->id.last = (int)(random_next() % 2U);
	count = 1 + random_next() % (TEST_CHANGES_MAX - 1U);
	for (index = 0;
	     index < count;
	     index++) {
		kind = (unsigned)(random_next() % 5U) + 1U;
		if (random_next() % 2U == 0)
			kind = WB_IDB_CHANGE_PUT;
		change = model_add(log, (int)kind, (uint32_t)(1U + random_next() % 300U));
		if (kind == WB_IDB_CHANGE_GENERATOR) {
			change->number = 1 + random_next() % TEST_GENERATOR_MAX;
		} else if (kind == WB_IDB_CHANGE_DROP) {
			change->number = 1 + random_next() % UINT64_C(0xffffffffff);
		} else if (kind == WB_IDB_CHANGE_PUT || kind == WB_IDB_CHANGE_DELETE) {
			change->tree = (uint32_t)(random_next() % 3U);
			if (change->tree == WB_IDB_TREE_INDEX)
				change->index = (uint32_t)(1U + random_next() % 200U);
			random_key(change);
		}
		if (kind != WB_IDB_CHANGE_PUT)
			continue;
		change->existed = (int)(random_next() % 2U);
		if (change->tree == WB_IDB_TREE_INDEX)
			continue;
		if (change->tree == WB_IDB_TREE_DATA)
			change->inject = (int)(random_next() % 2U);
		if (random_next() % 4U == 0) {
			change->outside = 1;
			change->value_number = 1 + random_next() % 100000U;
			change->value_length = 1 + random_next() % 100000000U;
			change->value_hash = random_next();
		} else {
			change->payload = values;
			change->payload_length = random_next() % 200U;
			if (random_next() % 50U == 0)
				change->payload_length = WB_IDB_PAYLOAD_INSIDE_MAX;
		}
	}
}

/* Tells whether the changes of an opened record can be written again as the same bytes. */
static int
rewrites_same(
	const unsigned char *bytes,
	size_t length,
	const struct wb_idb_log *log)
{
	struct wb_idb_log_writer writer;
	struct wb_idb_log_change change;
	struct wb_buffer out;
	uint64_t checksum;
	size_t at;
	int present;
	int error;
	int equal;

	wb_buffer_init(&out);
	error = wb_idb_log_begin(&writer, &out, &log->id);
	at = 0;
	while (error == 0) {
		error = wb_idb_log_next(log, &at, &change, &present);
		if (error != 0 || !present)
			break;
		error = wb_idb_log_put(&writer, &change);
	}
	if (error == 0)
		error = wb_idb_log_end(&writer, log->id.last, &checksum);
	equal = error == 0 && out.length == length && memcmp(out.data, bytes, length) == 0;
	wb_buffer_release(&out);
	return equal;
}

/* Random logs written and read, and random damage with the checksum made right. */
static void
test_random(void)
{
	static struct model_log model;
	static struct bytes mine = { NULL, 0, 0 };
	struct wb_idb_log log;
	struct wb_buffer out;
	struct bytes body = { NULL, 0, 0 };
	struct bytes record = { NULL, 0, 0 };
	unsigned char *copy;
	uint64_t checksum;
	unsigned round;
	unsigned opened;
	unsigned damage;
	unsigned step;
	size_t at;
	int error;

	for (round = 0;
	     round < 2000;
	     round++) {
		random_log(&model);
		wb_buffer_init(&out);
		error = write_model(&out, &model, &checksum);
		check(error == 0, "random", "write");
		mine.length = 0;
		encode_model(&mine, &model, 1);
		check(out.length == mine.length && memcmp(out.data, mine.data, mine.length) == 0, "random", "same bytes");
		error = wb_idb_log_open(out.data, out.length, &log);
		check(error == 0, "random", "open");
		if (error == 0)
			walk_matches(out.data, out.length, &log, &model, "random walk");
		wb_buffer_release(&out);
	}
	printf("random logs: 2000\n");

	/* Damages the body of a random log and makes the header right again. */
	opened = 0;
	for (round = 0;
	     round < 100000;
	     round++) {
		if (round % 50 == 0)
			random_log(&model);
		mine.length = 0;
		encode_model(&mine, &model, 1);
		body.length = 0;
		put_bytes(&body, mine.data + 32, mine.length - 32);
		step = 1 + (unsigned)(random_next() % 4U);
		for (damage = 0;
		     damage < step;
		     damage++) {
			at = (size_t)(random_next() % body.length);
			switch (random_next() % 4U) {
			case 0:
				body.data[at] ^= (unsigned char)(1U << (random_next() % 8U));
				break;
			case 1:
				body.data[at] = (unsigned char)random_next();
				break;
			case 2:
				body.length = at + 1U;
				break;
			default:
				put_byte(&body, (unsigned)random_next() & 0xffU);
				break;
			}
		}
		record.length = 0;
		make_record(&record, 0x4cU, 1, &body);
		copy = malloc(record.length);
		if (copy == NULL)
			exit(2);
		memcpy(copy, record.data, record.length);
		error = wb_idb_log_open(copy, record.length, &log);
		check(error == 0 || error == EINVAL, "damaged log", "0 or EINVAL");
		if (error == 0) {
			opened++;
			check(rewrites_same(copy, record.length, &log), "damaged log", "one form only");
		}
		free(copy);
	}
	printf("damaged logs: 100000, %u opened\n", opened);
	free(body.data);
	free(record.data);
}
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/* Every N-th allocation failing while records are written: ENOMEM and no leak; none while one is read. */
static void
test_allocation(void)
{
	static struct model_log model;
	static unsigned char payload[2000];
	struct wb_idb_log log;
	struct wb_idb_log_writer writer;
	struct wb_idb_log_change change;
	struct wb_idb_log_change out_change;
	struct wb_buffer out;
	uint64_t checksum;
	size_t live;
	size_t fail_at;
	size_t at;
	size_t index;
	unsigned failures;
	int present;
	int error;

	failures = 0;
	sample_all(&model);
	for (fail_at = 1;
	     fail_at < 200;
	     fail_at++) {
		live = alloc_live_count;
		wb_buffer_init(&out);
		alloc_reset(fail_at);
		error = wb_idb_log_begin(&writer, &out, &model.id);
		for (index = 0;
		     error == 0 && index < model.count;
		     index++) {
			model_to_change(&model.changes[index], &out_change);
			error = wb_idb_log_put(&writer, &out_change);
		}
		/* Larger changes make the buffer grow several times. */
		memset(&change, 0, sizeof(change));
		change.kind = WB_IDB_CHANGE_PUT;
		change.store = 1;
		change.item.key = model.changes[1].key;
		change.item.key_length = model.changes[1].key_length;
		change.item.payload = payload;
		change.item.payload_length = sizeof(payload);
		for (index = 0;
		     error == 0 && index < 40;
		     index++)
			error = wb_idb_log_put(&writer, &change);
		if (error == 0)
			error = wb_idb_log_end(&writer, 1, &checksum);
		alloc_stop();
		if (error == 0) {
			wb_buffer_release(&out);
			check(alloc_live_count == live, "allocation", "no leak on success");
			break;
		}
		failures++;
		check(error == ENOMEM, "allocation", "ENOMEM");
		check(out.length == 0, "allocation", "record taken back out");
		check(wb_idb_log_length(&writer) == 0, "allocation", "no length");
		wb_buffer_release(&out);
		check(alloc_live_count == live, "allocation", "no leak");
	}
	check(failures > 0 && fail_at < 200, "allocation", "failures covered and then success");
	printf("allocation failures: %u allocation calls covered\n", failures);

	/* Opening and reading takes no memory. */
	wb_buffer_init(&out);
	error = write_model(&out, &model, &checksum);
	check(error == 0, "allocation", "write");
	alloc_reset(1);
	error = wb_idb_log_open(out.data, out.length, &log);
	check(error == 0, "allocation", "open without memory");
	at = 0;
	do {
		error = wb_idb_log_next(&log, &at, &change, &present);
		check(error == 0, "allocation", "next without memory");
	} while (error == 0 && present);
	check(alloc_call_count == 0, "allocation", "no allocation while reading");
	alloc_stop();
	wb_buffer_release(&out);
}
#endif

/* Runs the parts of this build. */
int
main(
	int argc,
	char **argv)
{
	struct sample samples[32];
	size_t count;
	size_t index;

	if (argc != 2) {
		printf("usage: %s samples.hex\n", argv[0]);
		return 2;
	}
	build_samples();
	count = load_samples(argv[1], samples, 32);
	if (count == 0) {
		printf("FAIL: no samples\n");
		return 1;
	}

#ifndef INDEXED_TEST_ALLOC_HOOK
	test_samples(samples, count);
	test_damage(samples, count);
	test_rules();
	test_limit();
	test_random();
#else
	(void)sample_one;
	(void)sample_first;
	(void)sample_outside;
	test_allocation();
#endif

	for (index = 0;
	     index < count;
	     index++)
		free(samples[index].bytes);

	printf("checks %u, failures %u\n", test_checks, test_failures);
	if (test_failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
