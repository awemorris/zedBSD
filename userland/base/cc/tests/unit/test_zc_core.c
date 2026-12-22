/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of memory, buffers, vectors, hash tables, interning, diagnostics and files.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

/*
 * The state of the tests' pseudo-random generator: xorshift64, with a fixed
 * seed so a run gives the same values on every host.
 */
static uint64_t test_random_state;

/* A key table entry's text; the keys must outlive the table they are put in. */
struct test_item {
	unsigned long first;
	unsigned long second;
	char name[8];
};

/* Starts the generator from its fixed seed. */
static void
random_seed(void)
{
	/* The seed 0x9e3779b97f4a7c15, built from halves for ISO C90. */
	test_random_state = ((uint64_t)0x9e3779b9UL << 32) | (uint64_t)0x7f4a7c15UL;
}

/* Returns the next pseudo-random 64-bit value. */
static uint64_t
random_next(void)
{
	uint64_t value;

	/* One xorshift64 step with the shifts 13, 7 and 17. */
	value = test_random_state;
	value = value ^ (value << 13);
	value = value ^ (value >> 7);
	value = value ^ (value << 17);
	test_random_state = value;

	/* The new state is the value. */
	return value;
}

/* Reads a whole stream into a buffer, from its start. */
static void
slurp(FILE *stream, struct zc_buf *buf)
{
	unsigned char block[256];
	size_t count;

	/* Rewinds, then appends everything up to the end. */
	rewind(stream);
	for (;;) {
		count = fread(block, 1, sizeof(block), stream);
		zc_buf_append(buf, block, count);
		if (count < sizeof(block))
			break;
	}
}

/* Checks the checked allocators and the integer helpers. */
static void
check_memory_basics(void)
{
	unsigned char *bytes;
	char *copy;
	size_t index;
	int all_zero;

	/* A request for nothing still gives a usable block. */
	bytes = zc_xmalloc(0);
	CHECK(bytes != NULL);
	free(bytes);

	/* The zero-filling allocator fills every byte with 0. */
	bytes = zc_xcalloc(10, 10);
	all_zero = 1;
	for (index = 0; index < 100; index++) {
		if (bytes[index] != 0)
			all_zero = 0;
	}
	CHECK(all_zero == 1);
	free(bytes);

	/* Growing keeps the old bytes. */
	bytes = zc_xrealloc(NULL, 4, 1);
	memcpy(bytes, "abcd", 4);
	bytes = zc_xrealloc(bytes, 4000, 1);
	CHECK_MEM(bytes, "abcd", 4);
	free(bytes);

	/* A copy of text ends in NUL; a length-limited copy keeps embedded NUL bytes. */
	copy = zc_xstrdup("hello");
	CHECK_STR(copy, "hello");
	free(copy);
	copy = zc_xstrndup("a\0bc", 4);
	CHECK_MEM(copy, "a\0bc", 5);
	free(copy);
	copy = zc_xstrndup("abcdef", 3);
	CHECK_STR(copy, "abc");
	free(copy);

	/* Rounding up to a power of two, and overflow reported as 0. */
	CHECK_U64(zc_align_up(0, 8), 0);
	CHECK_U64(zc_align_up(1, 8), 8);
	CHECK_U64(zc_align_up(8, 8), 8);
	CHECK_U64(zc_align_up(9, 8), 16);
	CHECK_U64(zc_align_up(17, 1), 17);
	CHECK_U64(zc_align_up(UINT64_MAX, 16), 0);
	CHECK_U64(zc_align_up(UINT64_MAX - 14, 16), 0);
	CHECK_U64(zc_align_up(UINT64_MAX - 15, 16), UINT64_MAX - 15);

	/* Power-of-two detection. */
	CHECK(zc_is_power_of_two(0) == 0);
	CHECK(zc_is_power_of_two(1) == 1);
	CHECK(zc_is_power_of_two(2) == 1);
	CHECK(zc_is_power_of_two(3) == 0);
	CHECK(zc_is_power_of_two(1024) == 1);
	CHECK(zc_is_power_of_two(1023) == 0);
	CHECK(zc_is_power_of_two((uint64_t)1 << 63) == 1);
	CHECK(zc_is_power_of_two(((uint64_t)1 << 63) + 1) == 0);
}

/* Checks arena alignment. */
static void
test_arena_alignment(void)
{
	static const size_t aligns[5] = { 1, 2, 4, 8, 16 };
	struct zc_arena arena;
	unsigned char *pointers[1000];
	size_t sizes[1000];
	size_t round;
	size_t index;
	size_t offset;
	int zeroed;
	int marked;

	/* The allocators and the integer helpers first. */
	check_memory_basics();

	/* Allocates 1000 blocks at each alignment from one arena. */
	random_seed();
	zc_arena_init(&arena, 4096);
	for (round = 0; round < 5; round++) {
		for (index = 0; index < 1000; index++) {
			sizes[index] = 1 + (size_t)(random_next() % 40);
			pointers[index] = zc_arena_alloc(&arena, sizes[index], aligns[round]);
			CHECK(pointers[index] != NULL);

			/* The address is a multiple of the alignment. */
			CHECK_U64((uintptr_t)pointers[index] % aligns[round], 0);

			/* The block starts out zero-filled. */
			zeroed = 1;
			for (offset = 0; offset < sizes[index]; offset++) {
				if (pointers[index][offset] != 0)
					zeroed = 0;
			}
			CHECK(zeroed == 1);

			/* Marks the block; a later block that overlapped it would clobber the mark. */
			memset(pointers[index], (int)(index % 250) + 1, sizes[index]);
		}

		/* Every block still holds its own mark: no two blocks overlap. */
		marked = 1;
		for (index = 0; index < 1000; index++) {
			for (offset = 0; offset < sizes[index]; offset++) {
				if (pointers[index][offset] != (unsigned char)((index % 250) + 1))
					marked = 0;
			}
		}
		CHECK(marked == 1);
	}
	zc_arena_free(&arena);

	/* A freed arena can be allocated from again. */
	zc_arena_init(&arena, 0);
	pointers[0] = zc_arena_alloc(&arena, 10, 8);
	CHECK(pointers[0] != NULL);
	zc_arena_free(&arena);
	CHECK(arena.chunks == NULL);
	pointers[0] = zc_arena_alloc(&arena, 10, 8);
	CHECK(pointers[0] != NULL);
	zc_arena_free(&arena);
}

/* Checks arena large. */
static void
test_arena_large(void)
{
	struct zc_arena arena;
	unsigned char *big;
	unsigned char *small;
	size_t index;
	int zeroed;

	/* A chunk size of 64 still holds a block of 1000 bytes. */
	zc_arena_init(&arena, 64);
	big = zc_arena_alloc(&arena, 1000, 16);
	CHECK(big != NULL);
	CHECK_U64((uintptr_t)big % 16, 0);

	/* The whole block is usable and was zero-filled. */
	zeroed = 1;
	for (index = 0; index < 1000; index++) {
		if (big[index] != 0)
			zeroed = 0;
	}
	CHECK(zeroed == 1);
	memset(big, 0xa5, 1000);

	/* Small blocks after it do not disturb it. */
	small = zc_arena_alloc(&arena, 10, 1);
	CHECK(small != NULL);
	memset(small, 0x5a, 10);
	CHECK(big[0] == 0xa5);
	CHECK(big[999] == 0xa5);
	zc_arena_free(&arena);
}

/* Checks arena zero size. */
static void
test_arena_zero_size(void)
{
	struct zc_arena arena;
	void *first;
	void *second;
	char *text;

	/* Two zero-size requests give two different non-NULL pointers. */
	zc_arena_init(&arena, 0);
	first = zc_arena_alloc(&arena, 0, 1);
	second = zc_arena_alloc(&arena, 0, 1);
	CHECK(first != NULL);
	CHECK(second != NULL);
	CHECK(first != second);

	/* A copy of text in the arena ends in NUL and keeps embedded NUL bytes. */
	text = zc_arena_strndup(&arena, "ab\0cd", 5);
	CHECK_MEM(text, "ab\0cd", 6);
	text = zc_arena_strndup(&arena, "", 0);
	CHECK_STR(text, "");
	zc_arena_free(&arena);
}

/* Checks buf append growth. */
static void
test_buf_append_growth(void)
{
	struct zc_buf buf;
	size_t index;
	int matches;
	size_t capacity;

	/* A fresh buffer is empty. */
	zc_buf_init(&buf);
	CHECK(buf.data == NULL);
	CHECK_U64(buf.length, 0);

	/* Appends 100000 bytes one at a time. */
	for (index = 0; index < 100000; index++)
		zc_buf_putc(&buf, (int)(index * 7 + 3));
	CHECK_U64(buf.length, 100000);

	/* Every byte is the one that was put there. */
	matches = 1;
	for (index = 0; index < 100000; index++) {
		if (buf.data[index] != (unsigned char)(index * 7 + 3))
			matches = 0;
	}
	CHECK(matches == 1);

	/* Reset empties the buffer but keeps the storage. */
	capacity = buf.capacity;
	zc_buf_reset(&buf);
	CHECK_U64(buf.length, 0);
	CHECK_U64(buf.capacity, capacity);

	/* An append of nothing accepts a NULL pointer; puts and equal work on text. */
	zc_buf_append(&buf, NULL, 0);
	CHECK_U64(buf.length, 0);
	zc_buf_puts(&buf, "abc");
	zc_buf_append(&buf, "de", 2);
	CHECK(zc_buf_equal(&buf, "abcde", 5) == 1);
	CHECK(zc_buf_equal(&buf, "abcdf", 5) == 0);
	CHECK(zc_buf_equal(&buf, "abcd", 4) == 0);
	zc_buf_zero(&buf, 3);
	CHECK_MEM(buf.data, "abcde\0\0\0", 8);
	zc_buf_free(&buf);
	CHECK(buf.data == NULL);
	CHECK_U64(buf.length, 0);
	CHECK_U64(buf.capacity, 0);
	CHECK(zc_buf_equal(&buf, NULL, 0) == 1);
}

/* Checks buf printf. */
static void
test_buf_printf(void)
{
	struct zc_buf buf;
	char *large;
	char *expected;
	size_t index;

	/* A short mixed format, from a hand-written expectation. */
	zc_buf_init(&buf);
	zc_buf_printf(&buf, "%d-%s-%lx", -5, "ab", 0x1fUL);
	CHECK_U64(buf.length, 8);
	CHECK_MEM(buf.data, "-5-ab-1f", 8);
	CHECK(buf.data[8] == '\0');

	/* A second call appends after the first. */
	zc_buf_printf(&buf, "[%c]", 'z');
	CHECK_U64(buf.length, 11);
	CHECK_MEM(buf.data, "-5-ab-1f[z]", 11);
	zc_buf_free(&buf);

	/* A text beyond a few thousand bytes goes through the second formatting pass. */
	large = zc_xmalloc(5001);
	for (index = 0; index < 5000; index++)
		large[index] = (char)('a' + (index % 26));
	large[5000] = '\0';
	expected = zc_xmalloc(5006);
	memcpy(expected, large, 5000);
	memcpy(expected + 5000, "|42", 4);
	zc_buf_init(&buf);
	zc_buf_printf(&buf, "%s|%d", large, 42);
	CHECK_U64(buf.length, 5003);
	CHECK_MEM(buf.data, expected, 5003);
	zc_buf_free(&buf);
	free(large);
	free(expected);

	/* An empty format adds nothing. */
	zc_buf_init(&buf);
	zc_buf_printf(&buf, "%s", "");
	CHECK_U64(buf.length, 0);
	zc_buf_free(&buf);
}

/* Checks buf le. */
static void
test_buf_le(void)
{
	static const unsigned char eight[8] = { 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01 };
	struct zc_buf buf;
	unsigned char bytes[8];
	uint64_t value;

	/* Eight bytes of 0x0102030405060708, least significant first. */
	value = ((uint64_t)0x01020304UL << 32) | (uint64_t)0x05060708UL;
	zc_buf_init(&buf);
	zc_buf_put_le(&buf, value, 8);
	CHECK_U64(buf.length, 8);
	CHECK_MEM(buf.data, eight, 8);

	/* The narrower widths keep the low bytes. */
	zc_buf_put_le(&buf, value, 2);
	CHECK_U64(buf.length, 10);
	CHECK_MEM(buf.data + 8, eight, 2);
	zc_buf_put_le(&buf, value, 4);
	CHECK_MEM(buf.data + 10, eight, 4);
	zc_buf_put_le(&buf, 0x1ff, 1);
	CHECK(buf.data[14] == 0xff);

	/* Reading goes the other way. */
	CHECK_U64(zc_get_le(eight, 8), value);
	CHECK_U64(zc_get_le(eight, 4), 0x05060708UL);
	CHECK_U64(zc_get_le(eight, 2), 0x0708);
	CHECK_U64(zc_get_le(eight, 1), 0x08);

	/* Writing straight into memory. */
	memset(bytes, 0xee, sizeof(bytes));
	zc_put_le(bytes, 0x0a0b0c0dUL, 4);
	CHECK(bytes[0] == 0x0d);
	CHECK(bytes[1] == 0x0c);
	CHECK(bytes[2] == 0x0b);
	CHECK(bytes[3] == 0x0a);
	CHECK(bytes[4] == 0xee);

	/* A patch rewrites bytes that are already there and nothing else. */
	zc_buf_patch_le(&buf, 8, 0xbeef, 2);
	CHECK(buf.data[8] == 0xef);
	CHECK(buf.data[9] == 0xbe);
	CHECK(buf.data[10] == 0x08);
	CHECK_U64(buf.length, 15);
	zc_buf_patch_le(&buf, 7, value, 8);
	CHECK_MEM(buf.data + 7, eight, 8);
	CHECK_U64(buf.length, 15);
	zc_buf_free(&buf);
}

/* Checks the byte-order-selected readers and writers against bytes written out by hand. */
static void
test_endian(void)
{
	static const unsigned char bytes8[8] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 };
	static const unsigned char big8[8] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 };
	static const unsigned char little8[8] = { 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01 };
	static const unsigned sizes[4] = { 1, 2, 4, 8 };
	struct zc_buf buf;
	unsigned char out[8];
	unsigned char guard[16];
	uint64_t value;
	uint64_t expected_big;
	unsigned index;
	unsigned size;
	unsigned byte;
	unsigned long round;

	/* The bytes 01..08 read as the numbers written beside them, in big endian. */
	CHECK_U64(zc_get_endian(bytes8, 1, 1), 0x01);
	CHECK_U64(zc_get_endian(bytes8, 2, 1), 0x0102);
	CHECK_U64(zc_get_endian(bytes8, 4, 1), 0x01020304UL);
	value = ((uint64_t)0x01020304UL << 32) | (uint64_t)0x05060708UL;
	CHECK_U64(zc_get_endian(bytes8, 8, 1), value);

	/* The same bytes in little endian are the existing reader's. */
	CHECK_U64(zc_get_endian(bytes8, 1, 0), 0x01);
	CHECK_U64(zc_get_endian(bytes8, 2, 0), 0x0201);
	CHECK_U64(zc_get_endian(bytes8, 4, 0), 0x04030201UL);
	value = ((uint64_t)0x08070605UL << 32) | (uint64_t)0x04030201UL;
	CHECK_U64(zc_get_endian(bytes8, 8, 0), value);

	/* Writing 0x0102030405060708 big endian gives the bytes 01..08, narrower widths keep the low bytes. */
	value = ((uint64_t)0x01020304UL << 32) | (uint64_t)0x05060708UL;
	memset(out, 0xee, sizeof(out));
	zc_put_endian(out, value, 8, 1);
	CHECK_MEM(out, big8, 8);
	memset(out, 0xee, sizeof(out));
	zc_put_endian(out, value, 4, 1);
	CHECK(out[0] == 0x05);
	CHECK(out[1] == 0x06);
	CHECK(out[2] == 0x07);
	CHECK(out[3] == 0x08);
	CHECK(out[4] == 0xee);
	memset(out, 0xee, sizeof(out));
	zc_put_endian(out, value, 2, 1);
	CHECK(out[0] == 0x07);
	CHECK(out[1] == 0x08);
	CHECK(out[2] == 0xee);
	memset(out, 0xee, sizeof(out));
	zc_put_endian(out, value, 1, 1);
	CHECK(out[0] == 0x08);
	CHECK(out[1] == 0xee);

	/* Little endian gives 08..01. */
	memset(out, 0xee, sizeof(out));
	zc_put_endian(out, value, 8, 0);
	CHECK_MEM(out, little8, 8);

	/* A buffer append and patch in each order. */
	zc_buf_init(&buf);
	zc_buf_put_endian(&buf, 0xa1b2c3d4UL, 4, 1);
	zc_buf_put_endian(&buf, 0xa1b2c3d4UL, 4, 0);
	CHECK_U64(buf.length, 8);
	CHECK(buf.data[0] == 0xa1);
	CHECK(buf.data[1] == 0xb2);
	CHECK(buf.data[2] == 0xc3);
	CHECK(buf.data[3] == 0xd4);
	CHECK(buf.data[4] == 0xd4);
	CHECK(buf.data[5] == 0xc3);
	CHECK(buf.data[6] == 0xb2);
	CHECK(buf.data[7] == 0xa1);
	zc_buf_patch_endian(&buf, 2, 0xbeef, 2, 1);
	CHECK(buf.data[1] == 0xb2);
	CHECK(buf.data[2] == 0xbe);
	CHECK(buf.data[3] == 0xef);
	CHECK(buf.data[4] == 0xd4);
	zc_buf_patch_endian(&buf, 4, 0xbeef, 2, 0);
	CHECK(buf.data[3] == 0xef);
	CHECK(buf.data[4] == 0xef);
	CHECK(buf.data[5] == 0xbe);
	CHECK(buf.data[6] == 0xb2);
	CHECK_U64(buf.length, 8);
	zc_buf_free(&buf);

	/* Reversing: an even count, an odd count, one byte, none. */
	memcpy(guard, bytes8, 8);
	zc_bytes_reverse(guard, 8);
	CHECK_MEM(guard, little8, 8);
	memcpy(guard, bytes8, 8);
	zc_bytes_reverse(guard, 5);
	CHECK(guard[0] == 0x05);
	CHECK(guard[1] == 0x04);
	CHECK(guard[2] == 0x03);
	CHECK(guard[3] == 0x02);
	CHECK(guard[4] == 0x01);
	CHECK(guard[5] == 0x06);
	zc_bytes_reverse(guard, 1);
	CHECK(guard[0] == 0x05);
	zc_bytes_reverse(guard, 0);
	CHECK(guard[0] == 0x05);
	CHECK(guard[1] == 0x04);

	/* A round trip of random values at each width in each order; the big-endian bytes are the little-endian bytes reversed. */
	random_seed();
	for (round = 0; round < 1000; round++) {
		value = random_next();
		for (index = 0; index < 4; index++) {
			size = sizes[index];

			/* The value kept to size bytes. */
			expected_big = value;
			if (size < 8)
				expected_big = value & (((uint64_t)1 << (8 * size)) - 1);

			zc_put_endian(out, value, size, 1);
			CHECK_U64(zc_get_endian(out, size, 1), expected_big);
			zc_put_endian(guard, value, size, 0);
			CHECK_U64(zc_get_endian(guard, size, 0), expected_big);
			zc_bytes_reverse(guard, size);
			for (byte = 0; byte < size; byte++)
				CHECK(out[byte] == guard[byte]);
		}
	}
}

/* Checks buf align. */
static void
test_buf_align(void)
{
	static const unsigned char expected[8] = { 1, 2, 3, 4, 5, 0x90, 0x90, 0x90 };
	struct zc_buf buf;

	/* Five bytes padded to a multiple of 8 with 0x90. */
	zc_buf_init(&buf);
	zc_buf_append(&buf, "\001\002\003\004\005", 5);
	zc_buf_align(&buf, 8, 0x90);
	CHECK_U64(buf.length, 8);
	CHECK_MEM(buf.data, expected, 8);

	/* A length that is already a multiple gets nothing. */
	zc_buf_align(&buf, 8, 0x90);
	CHECK_U64(buf.length, 8);
	zc_buf_align(&buf, 1, 0x00);
	CHECK_U64(buf.length, 8);

	/* A larger alignment pads further. */
	zc_buf_align(&buf, 16, 0);
	CHECK_U64(buf.length, 16);
	CHECK(buf.data[15] == 0);
	zc_buf_free(&buf);
}

/* Checks vec push at. */
static void
test_vec_push_at(void)
{
	struct zc_vec vec;
	struct test_item *item;
	size_t index;
	int matches;

	/* An empty vector has no items. */
	zc_vec_init(&vec, sizeof(struct test_item));
	CHECK_U64(vec.count, 0);
	CHECK(vec.items == NULL);

	/* A pushed item starts zero-filled; 1000 of them are filled in by index. */
	for (index = 0; index < 1000; index++) {
		item = zc_vec_push(&vec);
		CHECK_U64(item->first, 0);
		CHECK_U64(item->second, 0);
		CHECK(item->name[7] == 0);
		item->first = (unsigned long)index;
		item->second = (unsigned long)(index * 3);
		item->name[0] = (char)('a' + (index % 26));
	}
	CHECK_U64(vec.count, 1000);

	/* Every item reads back as written. */
	matches = 1;
	for (index = 0; index < 1000; index++) {
		item = zc_vec_at(&vec, index);
		if (item->first != (unsigned long)index)
			matches = 0;
		if (item->second != (unsigned long)(index * 3))
			matches = 0;
		if (item->name[0] != (char)('a' + (index % 26)))
			matches = 0;
	}
	CHECK(matches == 1);

	/* Truncation drops the tail, keeps the capacity, and a push starts zeroed again. */
	zc_vec_truncate(&vec, 10);
	CHECK_U64(vec.count, 10);
	CHECK(vec.capacity >= 1000);
	item = zc_vec_push(&vec);
	CHECK_U64(vec.count, 11);
	CHECK_U64(item->first, 0);
	item = zc_vec_at(&vec, 9);
	CHECK_U64(item->first, 9);
	zc_vec_truncate(&vec, 11);
	CHECK_U64(vec.count, 11);

	/* Freeing keeps the item size, so the vector can be used again. */
	zc_vec_free(&vec);
	CHECK_U64(vec.count, 0);
	CHECK_U64(vec.capacity, 0);
	CHECK_U64(vec.item_size, sizeof(struct test_item));
	item = zc_vec_push(&vec);
	CHECK(item != NULL);
	zc_vec_free(&vec);
}

/* Checks hash insert order. */
static void
test_hash_insert_order(void)
{
	static char names[1000][8];
	static int values[1000];
	struct zc_hash hash;
	const struct zc_hash_entry *entry;
	size_t index;
	int matches;
	int replacement;
	int other;
	char binary_a[3];
	char binary_b[3];

	/* Puts 1000 distinct keys in. */
	zc_hash_init(&hash);
	CHECK(zc_hash_get(&hash, "x", 1) == NULL);
	CHECK_U64(zc_hash_count(&hash), 0);
	for (index = 0; index < 1000; index++) {
		sprintf(names[index], "k%lu", (unsigned long)index);
		values[index] = (int)index;
		zc_hash_put(&hash, names[index], strlen(names[index]), &values[index]);
	}
	CHECK_U64(zc_hash_count(&hash), 1000);

	/* Entry i is the i-th key put, and every key finds its value. */
	matches = 1;
	for (index = 0; index < 1000; index++) {
		entry = zc_hash_entry_at(&hash, index);
		if (entry->key != names[index])
			matches = 0;
		if (entry->key_length != strlen(names[index]))
			matches = 0;
		if (entry->value != &values[index])
			matches = 0;
		if (zc_hash_get(&hash, names[index], strlen(names[index])) != &values[index])
			matches = 0;
	}
	CHECK(matches == 1);

	/* Putting a key again replaces its value in place and adds nothing. */
	replacement = 77;
	zc_hash_put(&hash, "k5", 2, &replacement);
	CHECK_U64(zc_hash_count(&hash), 1000);
	CHECK(zc_hash_get(&hash, "k5", 2) == &replacement);
	entry = zc_hash_entry_at(&hash, 5);
	CHECK(entry->value == &replacement);

	/* A key that was never put is absent, also when only its prefix or extension exists. */
	CHECK(zc_hash_get(&hash, "absent", 6) == NULL);
	CHECK(zc_hash_get(&hash, "k", 1) == NULL);
	CHECK(zc_hash_get(&hash, "k5x", 3) == NULL);

	/* Keys that share a prefix but differ in length are different keys. */
	zc_hash_free(&hash);
	zc_hash_init(&hash);
	other = 2;
	zc_hash_put(&hash, "ab", 2, &replacement);
	zc_hash_put(&hash, "abc", 3, &other);
	CHECK(zc_hash_get(&hash, "ab", 2) == &replacement);
	CHECK(zc_hash_get(&hash, "abc", 3) == &other);
	CHECK(zc_hash_get(&hash, "abcd", 4) == NULL);

	/* Keys are byte strings: NUL bytes count, and the empty key works. */
	binary_a[0] = 'a';
	binary_a[1] = '\0';
	binary_a[2] = 'b';
	binary_b[0] = 'a';
	binary_b[1] = '\0';
	binary_b[2] = 'c';
	zc_hash_put(&hash, binary_a, 3, &replacement);
	zc_hash_put(&hash, binary_b, 3, &other);
	CHECK(zc_hash_get(&hash, binary_a, 3) == &replacement);
	CHECK(zc_hash_get(&hash, binary_b, 3) == &other);
	CHECK(zc_hash_get(&hash, "a", 1) == NULL);
	CHECK(zc_hash_get(&hash, "", 0) == NULL);
	zc_hash_put(&hash, "", 0, &other);
	CHECK(zc_hash_get(&hash, "", 0) == &other);
	zc_hash_free(&hash);
	CHECK_U64(zc_hash_count(&hash), 0);
}

/* Checks hash collisions. */
static void
test_hash_collisions(void)
{
	struct zc_hash hash;
	struct zc_arena arena;
	char text[32];
	char *key;
	size_t index;
	size_t length;
	int matches;
	int *values;

	/* Puts 100000 keys in, so the slot array is rebuilt many times from 16 slots. */
	zc_arena_init(&arena, 0);
	zc_hash_init(&hash);
	values = zc_xmalloc(100000 * sizeof(int));
	for (index = 0; index < 100000; index++) {
		length = (size_t)sprintf(text, "key-%lu", (unsigned long)(index * 2654435761UL % 1000003UL));
		sprintf(text + length, "-%lu", (unsigned long)index);
		length = strlen(text);
		key = zc_arena_strndup(&arena, text, length);
		values[index] = (int)index;
		zc_hash_put(&hash, key, length, &values[index]);
	}
	CHECK_U64(zc_hash_count(&hash), 100000);

	/* Every key reads back its own value. */
	matches = 1;
	for (index = 0; index < 100000; index++) {
		length = (size_t)sprintf(text, "key-%lu", (unsigned long)(index * 2654435761UL % 1000003UL));
		sprintf(text + length, "-%lu", (unsigned long)index);
		length = strlen(text);
		if (zc_hash_get(&hash, text, length) != &values[index])
			matches = 0;
	}
	CHECK(matches == 1);

	/* Insertion order is still intact after all the rebuilds. */
	CHECK(zc_hash_entry_at(&hash, 0)->value == &values[0]);
	CHECK(zc_hash_entry_at(&hash, 99999)->value == &values[99999]);
	CHECK(zc_hash_get(&hash, "key-0", 5) == NULL);
	zc_hash_free(&hash);
	zc_arena_free(&arena);
	free(values);
}

/* Checks intern identity. */
static void
test_intern_identity(void)
{
	struct zc_intern intern;
	char scratch[8];
	const char *first;
	const char *second;
	const char *third;
	const char *binary;
	const char *empty;

	/* The same spelling in two different memory places gives one pointer. */
	zc_intern_init(&intern);
	strcpy(scratch, "name");
	first = zc_intern_text(&intern, scratch, 4);
	strcpy(scratch, "xxxx");
	second = zc_intern_text(&intern, "name", 4);
	CHECK(first == second);
	CHECK_STR(first, "name");

	/* The copy is its own memory, not the caller's. */
	CHECK(first != scratch);

	/* A different spelling, or a different length, gives a different pointer. */
	third = zc_intern_text(&intern, "names", 5);
	CHECK(third != first);
	CHECK_STR(third, "names");
	third = zc_intern_text(&intern, "names", 4);
	CHECK(third == first);

	/* A spelling with a NUL inside is kept whole and ends in NUL. */
	binary = zc_intern_text(&intern, "a\0b", 3);
	CHECK_MEM(binary, "a\0b", 4);
	CHECK(binary != zc_intern_text(&intern, "a", 1));

	/* The empty spelling is one string too. */
	empty = zc_intern_text(&intern, "", 0);
	CHECK_STR(empty, "");
	CHECK(empty == zc_intern_text(&intern, "anything", 0));
	zc_intern_free(&intern);
}

/* Reads the whole content of a stream into a string kept in buf. */
static void
read_output(
	FILE *stream,
	struct zc_buf *buf)
{
	/* Reads from the start; a NUL is added so CHECK_STR can compare it. */
	slurp(stream, buf);
	zc_buf_putc(buf, 0);
}

/* Checks diag format. */
static void
test_diag_format(void)
{
	struct zc_diag diag;
	struct zc_loc loc;
	struct zc_buf out;
	FILE *stream;
	char *long_text;
	size_t index;

	/* Writes to a temporary stream so the output can be compared. */
	stream = tmpfile();
	CHECK(stream != NULL);
	if (stream == NULL)
		return;
	zc_diag_init(&diag, "tcc", stream);
	CHECK(diag.stream == stream);
	CHECK_U64(diag.error_count, 0);
	CHECK_U64(diag.warning_count, 0);
	CHECK_STR(zc_diag_program(), "tcc");

	/* No location: the program name stands in. */
	zc_error(&diag, NULL, "bad %s %d", "thing", 7);
	loc.file = NULL;
	loc.line = 3;
	loc.column = 4;
	zc_error(&diag, &loc, "no file");

	/* A file with no line, then a line with no column, then the full position. */
	loc.file = "a.c";
	loc.line = 0;
	loc.column = 0;
	zc_error(&diag, &loc, "file only");
	loc.line = 12;
	zc_error(&diag, &loc, "line only");
	loc.column = 5;
	zc_error(&diag, &loc, "full");
	CHECK_U64(diag.error_count, 5);

	/* A warning counts as a warning; a note is not counted. */
	zc_warning(&diag, &loc, "careful");
	zc_note(&diag, &loc, "see %s", "here");
	CHECK_U64(diag.warning_count, 1);
	CHECK_U64(diag.error_count, 5);

	/* The output is exactly the expected lines. */
	zc_buf_init(&out);
	read_output(stream, &out);
	CHECK_STR((const char *)out.data,
	    "tcc: error: bad thing 7\n"
	    "tcc: error: no file\n"
	    "a.c: error: file only\n"
	    "a.c:12: error: line only\n"
	    "a.c:12:5: error: full\n"
	    "a.c:12:5: warning: careful\n"
	    "a.c:12:5: note: see here\n");
	zc_buf_free(&out);
	fclose(stream);

	/* With -w a warning is neither written nor counted. */
	stream = tmpfile();
	CHECK(stream != NULL);
	if (stream == NULL)
		return;
	zc_diag_init(&diag, "tcc", stream);
	diag.warnings_suppressed = 1;
	zc_warning(&diag, &loc, "hidden");
	CHECK_U64(diag.warning_count, 0);
	CHECK_U64(diag.error_count, 0);
	zc_buf_init(&out);
	read_output(stream, &out);
	CHECK_STR((const char *)out.data, "");
	zc_buf_free(&out);
	fclose(stream);

	/* With -Werror a warning is written as an error and counted as one. */
	stream = tmpfile();
	CHECK(stream != NULL);
	if (stream == NULL)
		return;
	zc_diag_init(&diag, "tcc", stream);
	diag.warnings_are_errors = 1;
	zc_warning(&diag, &loc, "promoted");
	CHECK_U64(diag.warning_count, 0);
	CHECK_U64(diag.error_count, 1);
	zc_buf_init(&out);
	read_output(stream, &out);
	CHECK_STR((const char *)out.data, "a.c:12:5: error: promoted\n");
	zc_buf_free(&out);
	fclose(stream);

	/* A muted sink counts errors and warnings, and writes nothing, not even a note. */
	stream = tmpfile();
	CHECK(stream != NULL);
	if (stream == NULL)
		return;
	zc_diag_init(&diag, "tcc", stream);
	CHECK_I64(diag.muted, 0);
	diag.muted = 1;
	zc_error(&diag, &loc, "quiet");
	zc_warning(&diag, &loc, "quiet");
	zc_note(&diag, &loc, "quiet");
	CHECK_U64(diag.error_count, 1);
	CHECK_U64(diag.warning_count, 1);
	zc_buf_init(&out);
	read_output(stream, &out);
	CHECK_STR((const char *)out.data, "");
	zc_buf_free(&out);
	fclose(stream);

	/* A very long message is written whole. */
	stream = tmpfile();
	CHECK(stream != NULL);
	if (stream == NULL)
		return;
	zc_diag_init(&diag, "tcc", stream);
	long_text = zc_xmalloc(9001);
	for (index = 0; index < 9000; index++)
		long_text[index] = 'q';
	long_text[9000] = '\0';
	zc_error(&diag, NULL, "%s", long_text);
	zc_buf_init(&out);
	read_output(stream, &out);
	CHECK_U64(out.length, strlen("tcc: error: ") + 9000 + 1 + 1);
	free(long_text);
	zc_buf_free(&out);
	fclose(stream);
}

/* Checks file roundtrip. */
static void
test_file_roundtrip(void)
{
	struct zc_buf contents;
	struct zc_buf big;
	struct stat info;
	const char *directory;
	char name[64];
	char link_name[64];
	char *path;
	char *link_path;
	char *temporary;
	char *missing;
	size_t index;
	int error;
	int status;

	/* Picks a file name in the temporary directory that no other run shares. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(name, "zcc-core-test-%lu", (unsigned long)getpid());
	sprintf(link_name, "zcc-core-link-%lu", (unsigned long)getpid());
	path = zc_path_join(directory, name);

	/* Writes 5 bytes with mode 0644. */
	error = zc_file_write(path, "hello", 5, 0644);
	CHECK_U64(error, 0);
	CHECK(zc_file_exists(path) == 1);

	/* The file has the requested mode and no temporary file is left behind. */
	status = stat(path, &info);
	CHECK(status == 0);
	CHECK_U64(info.st_mode & 0777, 0644);
	CHECK_U64(info.st_size, 5);
	temporary = zc_xmalloc(strlen(path) + 40);
	sprintf(temporary, "%s.tmp%lu", path, (unsigned long)getpid());
	CHECK(zc_file_exists(temporary) == 0);
	free(temporary);

	/* Reads it back, appending to what was already in the buffer. */
	zc_buf_init(&contents);
	zc_buf_puts(&contents, ">");
	error = zc_file_read(path, &contents);
	CHECK_U64(error, 0);
	CHECK_U64(contents.length, 6);
	CHECK_MEM(contents.data, ">hello", 6);

	/* Overwrites it with a different mode and a size that needs several reads. */
	zc_buf_init(&big);
	for (index = 0; index < 200000; index++)
		zc_buf_putc(&big, (int)(index % 251));
	error = zc_file_write(path, big.data, big.length, 0600);
	CHECK_U64(error, 0);
	status = stat(path, &info);
	CHECK(status == 0);
	CHECK_U64(info.st_mode & 0777, 0600);
	zc_buf_reset(&contents);
	error = zc_file_read(path, &contents);
	CHECK_U64(error, 0);
	CHECK_U64(contents.length, 200000);
	CHECK_MEM(contents.data, big.data, 200000);

	/* An empty file reads as nothing. */
	error = zc_file_write(path, NULL, 0, 0644);
	CHECK_U64(error, 0);
	zc_buf_reset(&contents);
	error = zc_file_read(path, &contents);
	CHECK_U64(error, 0);
	CHECK_U64(contents.length, 0);

	/* Exactly 65536 bytes (one full block) reads whole too. */
	error = zc_file_write(path, big.data, 65536, 0644);
	CHECK_U64(error, 0);
	error = zc_file_read(path, &contents);
	CHECK_U64(error, 0);
	CHECK_U64(contents.length, 65536);
	CHECK_MEM(contents.data, big.data, 65536);

	/* A file that does not exist reports ENOENT and leaves the buffer as it was. */
	missing = zc_path_join(directory, "zcc-no-such-directory/no-such-file");
	zc_buf_puts(&contents, "keep");
	error = zc_file_read(missing, &contents);
	CHECK_U64(error, ENOENT);
	CHECK_U64(contents.length, 65536 + 4);

	/* A write into a directory that does not exist fails, and leaves no file. */
	error = zc_file_write(missing, "x", 1, 0644);
	CHECK(error != 0);
	CHECK(zc_file_exists(missing) == 0);

	/* A device is written in place: it stays a device and no temporary file appears. */
	error = zc_file_write("/dev/null", "discard", 7, 0644);
	CHECK_U64(error, 0);
	status = stat("/dev/null", &info);
	CHECK(status == 0);
	CHECK(S_ISCHR(info.st_mode));
	temporary = zc_xmalloc(strlen("/dev/null") + 40);
	sprintf(temporary, "/dev/null.tmp%lu", (unsigned long)getpid());
	CHECK(zc_file_exists(temporary) == 0);
	free(temporary);
	error = zc_file_write("/dev/null", NULL, 0, 0644);
	CHECK_U64(error, 0);

	/* A symbolic link to a device is followed and stays a link. */
	link_path = zc_path_join(directory, link_name);
	status = symlink("/dev/null", link_path);
	CHECK(status == 0);
	if (status == 0) {
		error = zc_file_write(link_path, "discard", 7, 0644);
		CHECK_U64(error, 0);
		status = lstat(link_path, &info);
		CHECK(status == 0);
		CHECK(S_ISLNK(info.st_mode));
		status = remove(link_path);
		CHECK(status == 0);
	}
	free(link_path);

	/* A directory cannot be read as a file; the buffer is restored. */
	error = zc_file_read(directory, &contents);
	CHECK(error != 0);
	CHECK_U64(contents.length, 65536 + 4);
	CHECK(zc_file_exists("/no/such/path/at/all") == 0);

	/* Removes the file this test made. */
	status = remove(path);
	CHECK(status == 0);
	CHECK(zc_file_exists(path) == 0);
	free(missing);
	free(path);
	zc_buf_free(&big);
	zc_buf_free(&contents);
}

/* Takes a malloc'd string, checks it against the expected text, and frees it. */
static void
check_owned(
	char *actual,
	const char *expected)
{
	CHECK_STR(actual, expected);
	free(actual);
}

/* Checks path ops. */
static void
test_path_ops(void)
{
	/* Replacing the suffix of the last component. */
	check_owned(zc_path_with_suffix("dir/a.c", ".o"), "a.o");
	check_owned(zc_path_with_suffix("x", ".o"), "x.o");
	check_owned(zc_path_with_suffix(".profile", ".o"), ".profile.o");
	check_owned(zc_path_with_suffix("a.tar.gz", ".o"), "a.tar.o");
	check_owned(zc_path_with_suffix("d.e/a", ".s"), "a.s");
	check_owned(zc_path_with_suffix("a.c", ""), "a");

	/* The suffix is the part from the last '.', unless that '.' starts the name. */
	CHECK_STR(zc_path_suffix("a.tar.gz"), ".gz");
	CHECK_STR(zc_path_suffix("dir.d/a"), "");
	CHECK_STR(zc_path_suffix(".profile"), "");
	CHECK_STR(zc_path_suffix("x/.profile"), "");
	CHECK_STR(zc_path_suffix("x/y.c"), ".c");
	CHECK_STR(zc_path_suffix("plain"), "");

	/* The basename is what follows the last '/'. */
	CHECK_STR(zc_path_basename("a/b/c.c"), "c.c");
	CHECK_STR(zc_path_basename("c.c"), "c.c");
	CHECK_STR(zc_path_basename("a/"), "");

	/* The directory is what precedes the last '/'. */
	check_owned(zc_path_dirname("a.c"), ".");
	check_owned(zc_path_dirname("/a.c"), "/");
	check_owned(zc_path_dirname("d/e/a.c"), "d/e");
	check_owned(zc_path_dirname("d/a.c"), "d");

	/* Joining a directory and a name. */
	check_owned(zc_path_join("d/", "x"), "d/x");
	check_owned(zc_path_join("d", "x"), "d/x");
	check_owned(zc_path_join("d", "/abs"), "/abs");
	check_owned(zc_path_join(".", "a.h"), "a.h");
	check_owned(zc_path_join("", "a.h"), "a.h");
	check_owned(zc_path_join("/", "a.h"), "/a.h");
	check_owned(zc_path_join("a/b", "c/d.h"), "a/b/c/d.h");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_arena_alignment();
	test_arena_large();
	test_arena_zero_size();
	test_buf_append_growth();
	test_buf_printf();
	test_buf_le();
	test_endian();
	test_buf_align();
	test_vec_push_at();
	test_hash_insert_order();
	test_hash_collisions();
	test_intern_identity();
	test_diag_format();
	test_file_roundtrip();
	test_path_ops();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_core");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
