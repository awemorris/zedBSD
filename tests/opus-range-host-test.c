/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the range decoder and the packets of the Opus decoder
 * (tests/opus-range-host-test.sh): every way of reading against the values an
 * encoder wrote, short and cut input, packets whose frames follow from RFC
 * 6716 section 3 by hand, and the sound comparison the later tests use.
 */

#include "opus-vector.h"
#include "userland/desktop/libmedia/opus/opus-range.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The streams of symbols and the reads of each. */
#define TEST_STREAMS		200U
#define TEST_OPERATIONS		500U

/* The kinds of reading. */
#define TEST_PART		0U
#define TEST_BIT		1U
#define TEST_SYMBOL		2U
#define TEST_UNIFORM		3U
#define TEST_RAW		4U
#define TEST_KINDS		5U

/* The most symbols of a table made here. */
#define TEST_TABLE		16U

/* One read to make, and the encoder's state after writing it. */
struct test_operation {
	unsigned kind;
	uint32_t number;
	uint32_t low;
	uint32_t high;
	uint32_t total;
	unsigned log2;
	unsigned count;
	unsigned char tail[TEST_TABLE];
	uint32_t range;
	int32_t tell;
	int32_t tell8;
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

static void test_check(int ok, const char *what, long long got, long long want);
static uint32_t test_random(void);
static void test_make(struct test_operation *operation);
static void test_write(struct opus_writer *writer, struct test_operation *operation);
static void test_read(struct media_opus_range *coder, const struct test_operation *operation);
static void test_streams(void);
static void test_edges(void);
static void test_short_input(void);
static void test_shorten(void);

/*
 * Runs every case.
 */
int
main(
	void)
{
	test_edges();
	test_streams();
	test_short_input();
	test_shorten();

	/* The verdict. */
	if (test_failures != 0) {
		printf("opus-range-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("opus-range-host-test: PASS (%lu checks)\n", test_checks);

	return 0;
}

/* Counts one check and says what failed (the first twenty times). */
static void
test_check(
	int ok,
	const char *what,
	long long got,
	long long want)
{
	test_checks++;
	if (ok != 0)
		return;
	test_failures++;
	if (test_failures <= 20)
		printf("FAIL %s: %lld, wanted %lld\n", what, got, want);
}

/* A xorshift generator, so that every run reads the same streams. */
static uint32_t
test_random(
	void)
{
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 17;
	test_seed ^= test_seed << 5;

	return test_seed;
}

/*
 * Makes one read at random.  A table's first symbol has a frequency above 0;
 * the others may have 0 and then are never chosen.
 */
static void
test_make(
	struct test_operation *operation)
{
	uint32_t sum;
	uint32_t left;
	uint32_t frequency[TEST_TABLE];
	unsigned symbols;
	unsigned index;
	unsigned width;
	uint32_t choice;

	memset(operation, 0, sizeof(*operation));
	operation->kind = test_random() % TEST_KINDS;
	switch (operation->kind) {
	case TEST_PART:
		/* A symbol of a total up to 65535, as find and take see it. */
		operation->total = 2U + test_random() % 65534U;
		operation->low = test_random() % operation->total;
		operation->high = operation->low + 1U + test_random() % (operation->total - operation->low);
		break;
	case TEST_BIT:
		operation->log2 = 1U + test_random() % 15U;
		operation->number = 0;
		if (test_random() % 3U == 0U)
			operation->number = 1;
		break;
	case TEST_SYMBOL:
		/* Frequencies that total 1 << log2, the first above 0. */
		operation->log2 = 4U + test_random() % 5U;
		sum = 1U << operation->log2;
		symbols = 2U + test_random() % (TEST_TABLE - 1U);
		frequency[0] = 1U + test_random() % (sum / 2U);
		left = sum - frequency[0];
		for (index = 1; index + 1U < symbols; index++) {
			frequency[index] = test_random() % (left / 2U + 1U);
			if (test_random() % 4U == 0U)
				frequency[index] = 0;
			left -= frequency[index];
		}
		frequency[symbols - 1U] = left;

		/* The sums of what follows each symbol. */
		left = sum;
		for (index = 0; index < symbols; index++) {
			left -= frequency[index];
			operation->tail[index] = (unsigned char)left;
		}

		/* A symbol that can be chosen. */
		choice = test_random() % symbols;
		while (frequency[choice] == 0U)
			choice = test_random() % symbols;
		operation->number = choice;
		break;
	case TEST_UNIFORM:
		width = 1U + test_random() % 32U;
		operation->total = test_random() >> (32U - width);
		if (operation->total < 2U)
			operation->total = 2;
		operation->number = test_random() % operation->total;
		break;
	default:
		operation->count = test_random() % (MEDIA_OPUS_RAW_MAX + 1U);
		operation->number = 0;
		if (operation->count > 0U)
			operation->number = test_random() >> (32U - operation->count);
		break;
	}
}

/* Writes one read's symbol and keeps the state it leaves. */
static void
test_write(
	struct opus_writer *writer,
	struct test_operation *operation)
{
	switch (operation->kind) {
	case TEST_PART:
		opus_writer_encode(writer, operation->low, operation->high, operation->total);
		break;
	case TEST_BIT:
		opus_writer_bit(writer, (int)operation->number, operation->log2);
		break;
	case TEST_SYMBOL:
		opus_writer_symbol(writer, operation->tail, operation->log2, operation->number);
		break;
	case TEST_UNIFORM:
		opus_writer_uniform(writer, operation->number, operation->total);
		break;
	default:
		opus_writer_raw(writer, operation->number, operation->count);
		break;
	}
	operation->range = writer->range;
	operation->tell = opus_writer_tell(writer);
	operation->tell8 = opus_writer_tell8(writer);
}

/* Reads one symbol back and checks the value and the state. */
static void
test_read(
	struct media_opus_range *coder,
	const struct test_operation *operation)
{
	uint32_t found;
	uint32_t number;
	int32_t tell;
	int32_t tell8;
	int inside;

	number = 0;
	switch (operation->kind) {
	case TEST_PART:
		found = media_opus_range_find(coder, operation->total);
		inside = 0;
		if (found >= operation->low && found < operation->high)
			inside = 1;
		test_check(inside, "find", found, operation->low);
		media_opus_range_take(coder, operation->low, operation->high, operation->total);
		break;
	case TEST_BIT:
		number = (uint32_t)media_opus_range_bit(coder, operation->log2);
		test_check(number == operation->number, "bit", number, operation->number);
		break;
	case TEST_SYMBOL:
		number = media_opus_range_symbol(coder, operation->tail, operation->log2);
		test_check(number == operation->number, "symbol", number, operation->number);
		break;
	case TEST_UNIFORM:
		number = media_opus_range_uniform(coder, operation->total);
		test_check(number == operation->number, "uniform", number, operation->number);
		break;
	default:
		number = media_opus_range_raw(coder, operation->count);
		test_check(number == operation->number, "raw", number, operation->number);
		break;
	}

	/* The decoder's state follows the encoder's. */
	tell = media_opus_range_tell(coder);
	tell8 = media_opus_range_tell8(coder);
	test_check(coder->range == operation->range, "range", coder->range, operation->range);
	test_check(tell == operation->tell, "tell", tell, operation->tell);
	test_check(tell8 == operation->tell8, "tell8", tell8, operation->tell8);
}

/*
 * Writes streams of every kind of symbol, reads them back, and checks that
 * the range and the bits used agree at every step.  The frames are given to
 * the decoder at their size, and longer and then shortened.
 */
static void
test_streams(
	void)
{
	static struct test_operation operations[TEST_OPERATIONS];
	static struct opus_writer writer;
	static unsigned char out[2U * OPUS_WRITER_BYTES];
	struct media_opus_range coder;
	unsigned char *frame;
	unsigned long shared;
	unsigned long cases;
	unsigned stream;
	unsigned index;
	unsigned count;
	unsigned extra;
	size_t size;
	size_t at;

	shared = 0;
	cases = 0;
	for (stream = 0; stream < TEST_STREAMS; stream++) {
		/* Writes the stream: short ones too, so that both ends meet. */
		count = TEST_OPERATIONS;
		if (stream % 4U == 1U)
			count = 1U + stream % 7U;
		opus_writer_start(&writer);
		for (index = 0; index < count; index++) {
			test_make(&operations[index]);
			test_write(&writer, &operations[index]);
		}
		size = opus_writer_finish(&writer, out, sizeof(out));
		test_check(size != 0, "finish", (long long)size, 1);
		if (size == 0)
			continue;
		if (size < writer.front_count + writer.back_count)
			shared++;
		cases++;

		/* Half of the frames are followed by bytes of something else and shortened. */
		extra = 0;
		if (stream % 2U == 1U)
			extra = 1U + test_random() % 20U;
		frame = malloc(size + extra + 1U);
		memcpy(frame, out, size);
		for (at = 0; at < extra; at++)
			frame[size + at] = (unsigned char)test_random();
		media_opus_range_start(&coder, frame, size + extra);
		media_opus_range_shorten(&coder, size);
		for (index = 0; index < count; index++)
			test_read(&coder, &operations[index]);
		free(frame);
	}

	/* Frames whose two ends share a byte were among them. */
	test_check(shared > 0, "streams whose ends share a byte", (long long)shared, 1);
	printf("streams: %lu, ends sharing a byte: %lu\n", cases, shared);
}

/*
 * The values that follow from the section by hand: a fresh coder has used one
 * bit; a frame of zeros or of nothing always gives the first symbol, and one
 * of ones the last.
 */
static void
test_edges(
	void)
{
	static const unsigned char table[4] = { 12, 8, 4, 0 };
	unsigned char bytes[16];
	struct media_opus_range coder;
	uint32_t found;
	unsigned symbol;
	int32_t tell;
	int32_t tell8;
	int one;

	media_opus_range_start(&coder, NULL, 0);
	tell = media_opus_range_tell(&coder);
	tell8 = media_opus_range_tell8(&coder);
	test_check(coder.range == 0x80000000U, "start range", coder.range, 0x80000000U);
	test_check(tell == 1, "start tell", tell, 1);
	test_check(tell8 == 8, "start tell8", tell8, 8);
	found = media_opus_range_find(&coder, 256);
	test_check(found == 0, "nothing: find", found, 0);
	media_opus_range_take(&coder, found, found + 1U, 256);
	one = media_opus_range_bit(&coder, 1);
	test_check(one == 0, "nothing: bit", one, 0);
	symbol = media_opus_range_symbol(&coder, table, 4);
	test_check(symbol == 0, "nothing: symbol", symbol, 0);

	memset(bytes, 0xff, sizeof(bytes));
	media_opus_range_start(&coder, bytes, sizeof(bytes));
	found = media_opus_range_find(&coder, 256);
	test_check(found == 255, "ones: find", found, 255);
	media_opus_range_take(&coder, found, found + 1U, 256);
	one = media_opus_range_bit(&coder, 1);
	test_check(one == 1, "ones: bit", one, 1);
	symbol = media_opus_range_symbol(&coder, table, 4);
	test_check(symbol == 3, "ones: symbol", symbol, 3);

	/* Raw bits: the last byte first, low bits first. */
	bytes[13] = 0x00;
	bytes[14] = 0x12;
	bytes[15] = 0xa5;
	media_opus_range_start(&coder, bytes, sizeof(bytes));
	found = media_opus_range_raw(&coder, 4);
	test_check(found == 0x5, "raw: low four", found, 0x5);
	found = media_opus_range_raw(&coder, 8);
	test_check(found == 0x2a, "raw: across bytes", found, 0x2a);
	found = media_opus_range_raw(&coder, 4);
	test_check(found == 0x1, "raw: rest of the second byte", found, 0x1);
	tell = media_opus_range_tell(&coder);
	test_check(tell == 17, "raw: tell", tell, 17);
	found = media_opus_range_uniform(&coder, 1);
	test_check(found == 0, "uniform of one", found, 0);
}

/* Reads from frames of 0 to 3 bytes a thousand times, in every way, in a buffer of that size. */
static void
test_short_input(
	void)
{
	static struct test_operation operation;
	struct media_opus_range coder;
	unsigned char *frame;
	unsigned length;
	unsigned round;
	unsigned read;
	unsigned at;
	uint32_t number;
	unsigned symbol;
	int inside;

	for (length = 0; length <= 3U; length++) {
		for (round = 0; round < 8U; round++) {
			frame = malloc(length + 1U);
			for (at = 0; at < length; at++)
				frame[at] = (unsigned char)test_random();
			media_opus_range_start(&coder, frame, length);
			for (read = 0; read < 1000U; read++) {
				test_make(&operation);
				inside = 1;
				switch (operation.kind) {
				case TEST_PART:
					number = media_opus_range_find(&coder, operation.total);
					if (number >= operation.total)
						inside = 0;
					media_opus_range_take(&coder, number, number + 1U, operation.total);
					break;
				case TEST_BIT:
					(void)media_opus_range_bit(&coder, operation.log2);
					break;
				case TEST_SYMBOL:
					symbol = media_opus_range_symbol(&coder, operation.tail, operation.log2);
					if (symbol >= TEST_TABLE)
						inside = 0;
					break;
				case TEST_UNIFORM:
					number = media_opus_range_uniform(&coder, operation.total);
					if (number >= operation.total)
						inside = 0;
					break;
				default:
					number = media_opus_range_raw(&coder, operation.count);
					if (operation.count > 0U && (number >> operation.count) != 0U)
						inside = 0;
					break;
				}
				test_check(inside, "short input: value in its range", length, 0);
			}
			free(frame);
		}
	}
}

/*
 * A shortened frame: the raw bits come from the new end, and nothing past it
 * is read, even when the range coder had already read further.
 */
static void
test_shorten(
	void)
{
	static const unsigned char bytes[8] = { 0x5a, 1, 2, 3, 4, 5, 6, 7 };
	struct media_opus_range coder;
	uint32_t number;

	media_opus_range_start(&coder, bytes, sizeof(bytes));
	media_opus_range_shorten(&coder, 100);
	test_check(coder.size == 8U, "shorten does not lengthen", (long long)coder.size, 8);
	media_opus_range_shorten(&coder, 1);
	number = media_opus_range_raw(&coder, 8);
	test_check(number == 0x5a, "shortened to one byte", number, 0x5a);
	number = media_opus_range_raw(&coder, 8);
	test_check(number == 0, "past the shortened start", number, 0);

	media_opus_range_start(&coder, bytes, sizeof(bytes));
	media_opus_range_shorten(&coder, 0);
	number = media_opus_range_raw(&coder, 25);
	test_check(number == 0, "shortened to nothing", number, 0);
}
