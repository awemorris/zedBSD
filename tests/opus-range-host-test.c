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
#include "userland/desktop/libmedia/opus/opus-packet.h"
#include "userland/desktop/libmedia/opus/opus-range.h"

#include <errno.h>
#include <math.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

/* The room of a packet built here, and the damaged copies tried. */
#define TEST_PACKET		4000U
#define TEST_DAMAGED		2000U

/* The samples of one channel of the sound compared here: a second. */
#define TEST_SOUND		48000U

/* The most packets kept to damage. */
#define TEST_KEPT		64U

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

/* What a configuration number means. */
struct test_configuration {
	unsigned mode;
	unsigned bandwidth;
	unsigned samples;
};

/* The configurations of RFC 6716 Table 2, at 48 kHz: 10, 20, 40, 60 ms, or 10, 20, or 2.5, 5, 10, 20 ms. */
static const struct test_configuration test_configurations[32] = {
	{ MEDIA_OPUS_SILK, MEDIA_OPUS_NARROW, 480 }, { MEDIA_OPUS_SILK, MEDIA_OPUS_NARROW, 960 },
	{ MEDIA_OPUS_SILK, MEDIA_OPUS_NARROW, 1920 }, { MEDIA_OPUS_SILK, MEDIA_OPUS_NARROW, 2880 },
	{ MEDIA_OPUS_SILK, MEDIA_OPUS_MEDIUM, 480 }, { MEDIA_OPUS_SILK, MEDIA_OPUS_MEDIUM, 960 },
	{ MEDIA_OPUS_SILK, MEDIA_OPUS_MEDIUM, 1920 }, { MEDIA_OPUS_SILK, MEDIA_OPUS_MEDIUM, 2880 },
	{ MEDIA_OPUS_SILK, MEDIA_OPUS_WIDE, 480 }, { MEDIA_OPUS_SILK, MEDIA_OPUS_WIDE, 960 },
	{ MEDIA_OPUS_SILK, MEDIA_OPUS_WIDE, 1920 }, { MEDIA_OPUS_SILK, MEDIA_OPUS_WIDE, 2880 },
	{ MEDIA_OPUS_HYBRID, MEDIA_OPUS_SUPERWIDE, 480 }, { MEDIA_OPUS_HYBRID, MEDIA_OPUS_SUPERWIDE, 960 },
	{ MEDIA_OPUS_HYBRID, MEDIA_OPUS_FULL, 480 }, { MEDIA_OPUS_HYBRID, MEDIA_OPUS_FULL, 960 },
	{ MEDIA_OPUS_CELT, MEDIA_OPUS_NARROW, 120 }, { MEDIA_OPUS_CELT, MEDIA_OPUS_NARROW, 240 },
	{ MEDIA_OPUS_CELT, MEDIA_OPUS_NARROW, 480 }, { MEDIA_OPUS_CELT, MEDIA_OPUS_NARROW, 960 },
	{ MEDIA_OPUS_CELT, MEDIA_OPUS_WIDE, 120 }, { MEDIA_OPUS_CELT, MEDIA_OPUS_WIDE, 240 },
	{ MEDIA_OPUS_CELT, MEDIA_OPUS_WIDE, 480 }, { MEDIA_OPUS_CELT, MEDIA_OPUS_WIDE, 960 },
	{ MEDIA_OPUS_CELT, MEDIA_OPUS_SUPERWIDE, 120 }, { MEDIA_OPUS_CELT, MEDIA_OPUS_SUPERWIDE, 240 },
	{ MEDIA_OPUS_CELT, MEDIA_OPUS_SUPERWIDE, 480 }, { MEDIA_OPUS_CELT, MEDIA_OPUS_SUPERWIDE, 960 },
	{ MEDIA_OPUS_CELT, MEDIA_OPUS_FULL, 120 }, { MEDIA_OPUS_CELT, MEDIA_OPUS_FULL, 240 },
	{ MEDIA_OPUS_CELT, MEDIA_OPUS_FULL, 480 }, { MEDIA_OPUS_CELT, MEDIA_OPUS_FULL, 960 }
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

/* Good packets kept as the originals of the damaged copies. */
static unsigned char test_kept[TEST_KEPT][TEST_PACKET];
static size_t test_kept_size[TEST_KEPT];
static unsigned test_kept_count;

static void test_check(int ok, const char *what, long long got, long long want);
static uint32_t test_random(void);
static void test_make(struct test_operation *operation);
static void test_write(struct opus_writer *writer, struct test_operation *operation);
static void test_read(struct media_opus_range *coder, const struct test_operation *operation);
static void test_streams(void);
static void test_edges(void);
static void test_short_input(void);
static void test_shorten(void);
static void test_keep(const unsigned char *data, size_t size);
static void test_split(const char *what, const unsigned char *data, size_t size, unsigned count, const size_t *offsets, const size_t *lengths, unsigned samples);
static void test_broken(const char *what, const unsigned char *data, size_t size, unsigned samples_total);
static void test_packets(void);
static void test_refused(void);
static void test_delimited(const char *what, const unsigned char *data, size_t size, unsigned count, const size_t *offsets, const size_t *lengths, size_t used, unsigned samples);
static void test_delimited_broken(const char *what, const unsigned char *data, size_t size, unsigned samples_total);
static void test_self_delimited(void);
static void test_damage(void);
static void test_vector_packets(const char *directory);
static void test_noise(const short *clean, short *noisy, size_t frames, double snr);
static void test_quality(void);
static void test_vector_quality(const char *directory);

/*
 * Runs every case.
 */
int
main(
	void)
{
	const char *directory;

	/* The cases made by hand. */
	test_edges();
	test_streams();
	test_short_input();
	test_shorten();
	test_packets();
	test_refused();
	test_self_delimited();
	test_quality();

	/* The vectors, when they are given. */
	directory = getenv("OPUS_VECTORS");
	if (directory == NULL) {
		printf("vectors: skipped\n");
	} else {
		test_vector_packets(directory);
		test_vector_quality(directory);
	}

	/* Damaged copies of the packets kept on the way. */
	test_damage();

	/* The verdict. */
	if (test_failures != 0) {
		printf("opus-range-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Every check held. */
	printf("opus-range-host-test: PASS (%lu checks)\n", test_checks);

	/* Succeeded: the test passed. */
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

	/* Counts it and shows the first ones. */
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

	/* The next of the sequence. */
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
	uint32_t draw;

	/* A random operation of a random kind. */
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

		/* A third of the bits are ones. */
		draw = test_random();
		if (draw % 3U == 0U)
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

			/* A quarter of them are 0. */
			draw = test_random();
			if (draw % 4U == 0U)
				frequency[index] = 0;

			/* The others share what is left. */
			left -= frequency[index];
		}

		/* The last one takes the rest. */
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

		/* It is the one to write. */
		operation->number = choice;
		break;
	case TEST_UNIFORM:
		width = 1U + test_random() % 32U;
		operation->total = test_random() >> (32U - width);
		if (operation->total < 2U)
			operation->total = 2;

		/* A number below the total. */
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

	/* The encoder's state after it. */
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

	/* Reads it back the same way. */
	number = 0;
	switch (operation->kind) {
	case TEST_PART:
		found = media_opus_range_find(coder, operation->total);
		inside = 0;
		if (found >= operation->low && found < operation->high)
			inside = 1;

		/* The symbol has to lie in its range. */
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

	/* No stream is written yet. */
	shared = 0;
	cases = 0;
	for (stream = 0; stream < TEST_STREAMS; stream++) {
		/* Writes the stream: short ones too, so that both ends meet. */
		count = TEST_OPERATIONS;
		if (stream % 4U == 1U)
			count = 1U + stream % 7U;

		/* Writes the operations. */
		opus_writer_start(&writer);
		for (index = 0; index < count; index++) {
			test_make(&operations[index]);
			test_write(&writer, &operations[index]);
		}

		/* Ends the stream. */
		size = opus_writer_finish(&writer, out, sizeof(out));
		test_check(size != 0, "finish", (long long)size, 1);
		if (size == 0)
			continue;

		/* Counts the frames whose two ends share a byte. */
		if (size < writer.front_count + writer.back_count)
			shared++;

		/* One more frame. */
		cases++;

		/* Half of the frames are followed by bytes of something else and shortened. */
		extra = 0;
		if (stream % 2U == 1U)
			extra = 1U + test_random() % 20U;

		/* A copy of its own size, so that a read past it shows. */
		frame = malloc(size + extra + 1U);
		if (frame == NULL)
			abort();

		/* The frame, then the other bytes. */
		memcpy(frame, out, size);
		for (at = 0; at < extra; at++)
			frame[size + at] = (unsigned char)test_random();

		/* Reads it back. */
		media_opus_range_start(&coder, frame, size + extra);
		media_opus_range_shorten(&coder, size);
		for (index = 0; index < count; index++)
			test_read(&coder, &operations[index]);

		/* Done with it. */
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

	/* A decoder of no bytes reads zeros. */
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

	/* A decoder of all ones. */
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

	/* Each length, several times. */
	for (length = 0; length <= 3U; length++) {
		for (round = 0; round < 8U; round++) {
			frame = malloc(length + 1U);
			if (frame == NULL)
				abort();

			/* Random bytes of that length. */
			for (at = 0; at < length; at++)
				frame[at] = (unsigned char)test_random();

			/* Reads them in every way. */
			media_opus_range_start(&coder, frame, length);
			for (read = 0; read < 1000U; read++) {
				test_make(&operation);
				inside = 1;
				switch (operation.kind) {
				case TEST_PART:
					number = media_opus_range_find(&coder, operation.total);
					if (number >= operation.total)
						inside = 0;

					/* And takes it. */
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

				/* Every value has to be in its range. */
				test_check(inside, "short input: value in its range", length, 0);
			}

			/* Done with the frame. */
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

	/* Shortening never lengthens, and raw bits stop at the new end. */
	media_opus_range_start(&coder, bytes, sizeof(bytes));
	media_opus_range_shorten(&coder, 100);
	test_check(coder.size == 8U, "shorten does not lengthen", (long long)coder.size, 8);
	media_opus_range_shorten(&coder, 1);
	number = media_opus_range_raw(&coder, 8);
	test_check(number == 0x5a, "shortened to one byte", number, 0x5a);
	number = media_opus_range_raw(&coder, 8);
	test_check(number == 0, "past the shortened start", number, 0);

	/* Shortened to nothing, every raw bit is 0. */
	media_opus_range_start(&coder, bytes, sizeof(bytes));
	media_opus_range_shorten(&coder, 0);
	number = media_opus_range_raw(&coder, 25);
	test_check(number == 0, "shortened to nothing", number, 0);
}

/* Keeps a packet as an original of the damaged copies, while there is room. */
static void
test_keep(
	const unsigned char *data,
	size_t size)
{
	if (test_kept_count >= TEST_KEPT ||
	    size > TEST_PACKET ||
	    size == 0U)
		return;

	/* Copies it. */
	memcpy(test_kept[test_kept_count], data, size);
	test_kept_size[test_kept_count] = size;
	test_kept_count++;
}

/* Checks that a packet splits into the frames that section 3 gives. */
static void
test_split(
	const char *what,
	const unsigned char *data,
	size_t size,
	unsigned count,
	const size_t *offsets,
	const size_t *lengths,
	unsigned samples)
{
	struct media_opus_packet packet;
	unsigned index;
	int error;

	/* Reads the packet. */
	error = media_opus_packet_read(data, size, &packet);
	test_check(error == 0, what, error, 0);
	test_check(packet.count == count, what, packet.count, count);
	test_check(packet.samples == samples, what, packet.samples, samples);
	test_check(packet.samples_total == samples * count, what, packet.samples_total, samples * count);
	if (error != 0 || packet.count != count)
		return;

	/* Each frame's place and length. */
	for (index = 0; index < count; index++) {
		test_check(packet.offset[index] == offsets[index], what, (long long)packet.offset[index], (long long)offsets[index]);
		test_check(packet.length[index] == lengths[index], what, (long long)packet.length[index], (long long)lengths[index]);
	}

	/* Keeps it to damage. */
	test_keep(data, size);
}

/* Checks that a packet is refused, and how long its sound was to be. */
static void
test_broken(
	const char *what,
	const unsigned char *data,
	size_t size,
	unsigned samples_total)
{
	struct media_opus_packet packet;
	int error;

	/* A refused packet holds no frame. */
	error = media_opus_packet_read(data, size, &packet);
	test_check(error == EINVAL, what, error, EINVAL);
	test_check(packet.count == 0, what, packet.count, 0);
	test_check(packet.samples_total == samples_total, what, packet.samples_total, samples_total);
}

/* The packings of section 3.2, each with the frames worked out by hand. */
static void
test_packets(
	void)
{
	static unsigned char data[TEST_PACKET];
	struct media_opus_packet packet;
	size_t offsets[MEDIA_OPUS_FRAMES];
	size_t lengths[MEDIA_OPUS_FRAMES];
	unsigned configuration;
	unsigned index;
	int error;

	/* Every configuration's mode, bandwidth and frame length, mono and stereo. */
	for (configuration = 0; configuration < 32U; configuration++) {
		memset(data, 0, 8);
		data[0] = (unsigned char)((configuration << 3) | ((configuration & 1U) << 2));
		error = media_opus_packet_read(data, 8, &packet);
		test_check(error == 0, "configuration", error, 0);
		test_check(packet.mode == test_configurations[configuration].mode, "mode", packet.mode, test_configurations[configuration].mode);
		test_check(packet.bandwidth == test_configurations[configuration].bandwidth, "bandwidth", packet.bandwidth, test_configurations[configuration].bandwidth);
		test_check(packet.samples == test_configurations[configuration].samples, "samples", packet.samples, test_configurations[configuration].samples);
		test_check(packet.channels == 1U + (configuration & 1U), "channels", packet.channels, 1U + (configuration & 1U));
	}

	/* Bytes of a known value for the packets made by hand. */
	memset(data, 0x55, sizeof(data));

	/* Code 0: the rest is the frame, which may be empty. */
	data[0] = 9 << 3;
	offsets[0] = 1;
	lengths[0] = 4;
	test_split("code 0", data, 5, 1, offsets, lengths, 960);
	lengths[0] = 0;
	test_split("code 0 empty", data, 1, 1, offsets, lengths, 960);
	lengths[0] = 1275;
	test_split("code 0 largest", data, 1276, 1, offsets, lengths, 960);

	/* Code 1: two halves (Figure 9's configuration, FB 5 ms). */
	data[0] = (29 << 3) | 1;
	offsets[0] = 1;
	offsets[1] = 5;
	lengths[0] = 4;
	lengths[1] = 4;
	test_split("code 1", data, 9, 2, offsets, lengths, 240);

	/* Code 2: one length, the rest the second frame (FB hybrid 20 ms stereo). */
	data[0] = (15 << 3) | 4 | 2;
	data[1] = 3;
	offsets[0] = 2;
	offsets[1] = 5;
	lengths[0] = 3;
	lengths[1] = 2;
	test_split("code 2", data, 7, 2, offsets, lengths, 960);

	/* A two-byte length: 252 and 1 are 1 * 4 + 252 = 256. */
	data[1] = 252;
	data[2] = 1;
	offsets[0] = 3;
	offsets[1] = 259;
	lengths[0] = 256;
	lengths[1] = 10;
	test_split("code 2 two bytes", data, 269, 2, offsets, lengths, 960);

	/* The longest length: 255 * 4 + 255 = 1275. */
	data[1] = 255;
	data[2] = 255;
	offsets[0] = 3;
	offsets[1] = 1278;
	lengths[0] = 1275;
	lengths[1] = 0;
	test_split("code 2 longest", data, 1278, 2, offsets, lengths, 960);

	/* The only valid packet of two bytes: two empty frames. */
	data[1] = 0;
	offsets[0] = 2;
	offsets[1] = 2;
	lengths[0] = 0;
	lengths[1] = 0;
	test_split("code 2 of two empty", data, 2, 2, offsets, lengths, 960);

	/* Code 3, one length for all: four FB stereo 20 ms frames. */
	data[0] = (31 << 3) | 4 | 3;
	data[1] = 4;
	for (index = 0; index < 4U; index++) {
		offsets[index] = 2 + 5 * index;
		lengths[index] = 5;
	}

	/* Each frame has its place. */
	test_split("code 3 one length", data, 22, 4, offsets, lengths, 960);

	/* Code 3, different lengths and 254 + 2 = 256 bytes of padding; 2 frames of 60 ms are 120 ms. */
	data[0] = (3 << 3) | 3;
	data[1] = 0x80 | 0x40 | 2;
	data[2] = 255;
	data[3] = 2;
	data[4] = 3;
	offsets[0] = 5;
	offsets[1] = 8;
	lengths[0] = 3;
	lengths[1] = 4;
	test_split("code 3 padding", data, 268, 2, offsets, lengths, 2880);

	/* Padding of no bytes, and padding that takes all that is left. */
	data[0] = (9 << 3) | 3;
	data[1] = 0x40 | 1;
	data[2] = 0;
	offsets[0] = 3;
	lengths[0] = 3;
	test_split("code 3 padding of 0", data, 6, 1, offsets, lengths, 960);
	data[2] = 2;
	lengths[0] = 0;
	test_split("code 3 all padding", data, 5, 1, offsets, lengths, 960);

	/* The most frames: 48 of 2.5 ms. */
	data[0] = (16 << 3) | 3;
	data[1] = 48;
	for (index = 0; index < 48U; index++) {
		offsets[index] = 2 + index;
		lengths[index] = 1;
	}

	/* Each frame has its place. */
	test_split("code 3 of 48", data, 50, 48, offsets, lengths, 120);
}

/* The packets section 3.4 and the decoder refuse. */
static void
test_refused(
	void)
{
	static unsigned char data[TEST_PACKET];

	/* Starts from zeros. */
	memset(data, 0, sizeof(data));

	/* No first byte. */
	test_broken("empty", data, 0, 0);

	/* A frame longer than 1275, and code 1 with an odd remainder or long halves. */
	data[0] = 9 << 3;
	test_broken("code 0 long", data, 1277, 960);
	data[0] = (9 << 3) | 1;
	test_broken("code 1 odd", data, 4, 1920);
	test_broken("code 1 long", data, 1 + 2 * 1276, 1920);

	/* Code 2 without a length, with a cut one, or with one longer than what is left. */
	data[0] = (9 << 3) | 2;
	test_broken("code 2 of one byte", data, 1, 1920);
	data[1] = 252;
	test_broken("code 2 cut length", data, 2, 1920);
	data[1] = 1;
	test_broken("code 2 past the end", data, 2, 1920);
	data[1] = 3;
	test_broken("code 2 past the end by one", data, 4, 1920);
	data[1] = 0;
	test_broken("code 2 long second", data, 2 + 1276, 1920);

	/* Code 3 without its count byte, with no frames or more than 120 ms. */
	data[0] = (9 << 3) | 3;
	test_broken("code 3 of one byte", data, 1, 0);
	data[1] = 0;
	test_broken("code 3 of no frames", data, 2, 0);
	data[1] = 7;
	test_broken("code 3 of 140 ms", data, 9, 0);
	data[0] = (3 << 3) | 3;
	data[1] = 3;
	test_broken("code 3 of 180 ms", data, 5, 0);
	data[0] = (16 << 3) | 3;
	data[1] = 49;
	test_broken("code 3 of 49", data, 51, 0);

	/* One length that does not divide, or that is too long. */
	data[0] = (9 << 3) | 3;
	data[1] = 2;
	test_broken("code 3 undivided", data, 5, 1920);
	data[1] = 1;
	test_broken("code 3 long", data, 2 + 1276, 960);

	/* Padding past the end, cut in its 255 chain, or with too few bytes after 255. */
	data[1] = 0x41;
	data[2] = 10;
	test_broken("padding past the end", data, 5, 960);
	test_broken("no padding byte", data, 2, 960);
	data[2] = 255;
	test_broken("padding of 255 cut", data, 3, 960);
	data[3] = 0;
	test_broken("padding of 254 too long", data, 4 + 253, 960);

	/* Padding that leaves no room for the first length, and lengths past what is left. */
	data[1] = 0xc2;
	data[2] = 2;
	data[3] = 5;
	test_broken("padding over the lengths", data, 5, 1920);
	data[1] = 0x82;
	data[2] = 5;
	test_broken("length past the end", data, 5, 1920);
	data[2] = 1;
	test_broken("last frame long", data, 3 + 1 + 1276, 1920);
}

/* Checks that a self-delimited packet splits into its frames and takes used bytes; three more bytes follow. */
static void
test_delimited(
	const char *what,
	const unsigned char *data,
	size_t size,
	unsigned count,
	const size_t *offsets,
	const size_t *lengths,
	size_t used,
	unsigned samples)
{
	struct media_opus_packet packet;
	size_t taken;
	unsigned index;
	int error;

	/* Reads the packet. */
	error = media_opus_packet_delimited(data, size, &packet, &taken);
	test_check(error == 0, what, error, 0);
	test_check(packet.count == count, what, packet.count, count);
	test_check(packet.samples == samples, what, packet.samples, samples);
	test_check(packet.samples_total == samples * count, what, packet.samples_total, samples * count);
	test_check(taken == used, what, (long long)taken, (long long)used);
	if (error != 0 || packet.count != count)
		return;

	/* Each frame's place and length. */
	for (index = 0; index < count; index++) {
		test_check(packet.offset[index] == offsets[index], what, (long long)packet.offset[index], (long long)offsets[index]);
		test_check(packet.length[index] == lengths[index], what, (long long)packet.length[index], (long long)lengths[index]);
	}

	/* Keeps it to damage. */
	test_keep(data, size);
}

/* Checks that a self-delimited packet is refused, takes no byte, and how long its sound was to be. */
static void
test_delimited_broken(
	const char *what,
	const unsigned char *data,
	size_t size,
	unsigned samples_total)
{
	struct media_opus_packet packet;
	size_t taken;
	int error;

	/* A refused packet holds no frame and takes nothing. */
	error = media_opus_packet_delimited(data, size, &packet, &taken);
	test_check(error == EINVAL, what, error, EINVAL);
	test_check(packet.count == 0, what, packet.count, 0);
	test_check(taken == 0, what, (long long)taken, 0);
	test_check(packet.samples_total == samples_total, what, packet.samples_total, samples_total);
}

/*
 * The self-delimited packings, each worked out by hand; three bytes after the
 * packet belong to what follows it.
 */
static void
test_self_delimited(
	void)
{
	static unsigned char data[TEST_PACKET];
	size_t offsets[MEDIA_OPUS_FRAMES];
	size_t lengths[MEDIA_OPUS_FRAMES];
	unsigned index;

	/* Bytes of a known value for the packets made by hand. */
	memset(data, 0x55, sizeof(data));

	/* Code 0: one length, which may be nothing or two bytes (252, 1 is 256). */
	data[0] = 9 << 3;
	data[1] = 4;
	offsets[0] = 2;
	lengths[0] = 4;
	test_delimited("delimited code 0", data, 9, 1, offsets, lengths, 6, 960);
	data[1] = 0;
	lengths[0] = 0;
	test_delimited("delimited code 0 empty", data, 5, 1, offsets, lengths, 2, 960);
	data[1] = 252;
	data[2] = 1;
	offsets[0] = 3;
	lengths[0] = 256;
	test_delimited("delimited code 0 two bytes", data, 262, 1, offsets, lengths, 259, 960);

	/* Code 1: one length for both frames. */
	data[0] = (29 << 3) | 1;
	data[1] = 4;
	offsets[0] = 2;
	offsets[1] = 6;
	lengths[0] = 4;
	lengths[1] = 4;
	test_delimited("delimited code 1", data, 13, 2, offsets, lengths, 10, 240);

	/* Code 2: both lengths. */
	data[0] = (15 << 3) | 4 | 2;
	data[1] = 3;
	data[2] = 2;
	offsets[0] = 3;
	offsets[1] = 6;
	lengths[0] = 3;
	lengths[1] = 2;
	test_delimited("delimited code 2", data, 11, 2, offsets, lengths, 8, 960);

	/* Code 3, one length for all four. */
	data[0] = (31 << 3) | 4 | 3;
	data[1] = 4;
	data[2] = 5;
	for (index = 0; index < 4U; index++) {
		offsets[index] = 3 + 5 * index;
		lengths[index] = 5;
	}

	/* Each frame has its place. */
	test_delimited("delimited code 3 one length", data, 26, 4, offsets, lengths, 23, 960);

	/* Code 3 with 2 bytes of padding, which the packet takes too. */
	data[0] = (9 << 3) | 3;
	data[1] = 0x41;
	data[2] = 2;
	data[3] = 3;
	offsets[0] = 4;
	lengths[0] = 3;
	test_delimited("delimited code 3 padding of 2", data, 12, 1, offsets, lengths, 9, 960);

	/* Code 3, different lengths and 254 + 2 = 256 bytes of padding. */
	data[0] = (3 << 3) | 3;
	data[1] = 0xc2;
	data[2] = 255;
	data[3] = 2;
	data[4] = 3;
	data[5] = 4;
	offsets[0] = 6;
	offsets[1] = 9;
	lengths[0] = 3;
	lengths[1] = 4;
	test_delimited("delimited code 3 padding of 256", data, 272, 2, offsets, lengths, 269, 2880);

	/* Refused: nothing, no length, a cut length, a length past the end. */
	test_delimited_broken("delimited empty", data, 0, 0);
	data[0] = 9 << 3;
	test_delimited_broken("delimited no length", data, 1, 960);
	data[1] = 252;
	test_delimited_broken("delimited cut length", data, 2, 960);
	data[1] = 5;
	test_delimited_broken("delimited past the end", data, 6, 960);

	/* No frames, and a length that the padding leaves no room for. */
	data[0] = (9 << 3) | 3;
	data[1] = 0;
	test_delimited_broken("delimited no frames", data, 2, 0);
	data[1] = 0x41;
	data[2] = 2;
	data[3] = 3;
	test_delimited_broken("delimited length into the padding", data, 8, 960);
}

/*
 * Changes one byte of a good packet, or cuts it, TEST_DAMAGED times, in a
 * buffer of the packet's size; whatever is read, the frames stay inside it.
 */
static void
test_damage(
	void)
{
	struct media_opus_packet packet;
	unsigned char *copy;
	unsigned round;
	unsigned original;
	unsigned index;
	unsigned reach;
	size_t size;
	size_t taken;
	int error;
	int inside;

	/* Needs packets to damage. */
	test_check(test_kept_count > 0, "packets to damage", test_kept_count, 1);
	if (test_kept_count == 0)
		return;

	/* Each damaged copy. */
	for (round = 0; round < TEST_DAMAGED; round++) {
		original = test_random() % test_kept_count;
		size = test_kept_size[original];
		if (round % 2U == 1U)
			size = test_random() % (size + 1U);

		/* A copy of its own size, so that a read past it shows. */
		copy = malloc(size + 1U);
		if (copy == NULL)
			abort();

		/* The packet's bytes. */
		memcpy(copy, test_kept[original], size);
		if (round % 2U == 0U && size > 0U) {
			reach = 8;
			if (size < reach)
				reach = (unsigned)size;

			/* One byte near its start is changed. */
			index = test_random() % reach;
			copy[index] = (unsigned char)test_random();
		}

		/* The frames are inside the packet, or the packet is refused. */
		error = media_opus_packet_read(copy, size, &packet);
		inside = 1;
		if (error != 0 && packet.count != 0U)
			inside = 0;

		/* A good packet has at least one frame and no more than the most. */
		if (error == 0 &&
		    (packet.count == 0U || packet.count > MEDIA_OPUS_FRAMES))
			inside = 0;

		/* Its samples add up, within 120 ms. */
		if (error == 0 &&
		    (packet.samples_total != packet.count * packet.samples || packet.samples_total > 5760U))
			inside = 0;

		/* Every frame is within the packet. */
		for (index = 0; error == 0 && inside != 0 && index < packet.count; index++) {
			if (packet.offset[index] > size ||
			    packet.length[index] > size - packet.offset[index] ||
			    packet.length[index] > 1275U)
				inside = 0;
		}

		/* The result. */
		test_check(inside, "damaged packet", round, 0);

		/* The same bytes as a self-delimited packet: it and its frames stay inside. */
		error = media_opus_packet_delimited(copy, size, &packet, &taken);
		inside = 1;
		if (error != 0 && (packet.count != 0U || taken != 0U))
			inside = 0;
		if (error == 0 &&
		    (packet.count == 0U || packet.count > MEDIA_OPUS_FRAMES || taken > size))
			inside = 0;

		/* Every frame ends within what the packet takes. */
		for (index = 0; error == 0 && inside != 0 && index < packet.count; index++) {
			if (packet.offset[index] > taken ||
			    packet.length[index] > taken - packet.offset[index] ||
			    packet.length[index] > 1275U)
				inside = 0;
		}

		/* The result. */
		test_check(inside, "damaged self-delimited packet", round, 0);
		free(copy);
	}
}

/* Reads every packet of the vectors; their lengths add up to the reference's. */
static void
test_vector_packets(
	const char *directory)
{
	struct opus_vector vector;
	struct media_opus_packet packet;
	const unsigned char *data;
	size_t size;
	uint32_t range;
	unsigned long long samples;
	unsigned long packets;
	unsigned number;
	int error;
	int more;

	/* Each of the public vectors. */
	for (number = 1; number <= 12U; number++) {
		error = opus_vector_open(&vector, directory, number);
		test_check(error == 0, "vector opens", number, 0);
		if (error != 0)
			continue;

		/* Nothing is counted yet. */
		samples = 0;
		packets = 0;
		for (;;) {
			more = opus_vector_next(&vector, &data, &size, &range);
			if (more == 0)
				break;

			/* Reads and counts it. */
			error = media_opus_packet_read(data, size, &packet);
			test_check(error == 0, "vector packet", number, 0);
			samples += packet.samples_total;
			packets++;
			if (packets % 512U == 1U)
				test_keep(data, size);
		}

		/* The whole file is read, with as many samples as the reference has. */
		test_check(vector.at == vector.stream_size, "vector read whole", number, 0);
		test_check(samples == vector.frames, "vector length", (long long)samples, (long long)vector.frames);
		printf("vector %02u: %lu packets, %llu samples\n", number, packets, samples);
		opus_vector_close(&vector);
	}
}

/* Adds white noise snr decibels below the sound's power. */
static void
test_noise(
	const short *clean,
	short *noisy,
	size_t frames,
	double snr)
{
	double power;
	double deviation;
	double first;
	double second;
	double sample;
	size_t index;

	/* The noise's deviation from the sound's mean power. */
	power = 0.0;
	for (index = 0; index < frames * 2U; index++)
		power += (double)clean[index] * clean[index];

	/* The mean power. */
	power /= (double)(frames * 2U);
	deviation = sqrt(power) * pow(10.0, -snr / 20.0);

	/* Normal noise by the Box-Muller transform, clipped to 16 bits. */
	for (index = 0; index < frames * 2U; index++) {
		first = ((double)test_random() + 1.0) / 4294967296.0;
		second = (double)test_random() / 4294967296.0;
		sample = clean[index] + deviation * sqrt(-2.0 * log(first)) * cos(2.0 * 3.14159265358979323846 * second);
		if (sample > 32767.0)
			sample = 32767.0;

		/* And above the least. */
		if (sample < -32768.0)
			sample = -32768.0;

		/* The noisy sample. */
		noisy[index] = (short)lrint(sample);
	}
}

/*
 * The comparison gives 100 for the same sound and less the more noise is
 * added.
 */
static void
test_quality(
	void)
{
	static short clean[TEST_SOUND * 2U];
	static short noisy[TEST_SOUND * 2U];
	double value;
	double last;
	double snr;
	size_t index;

	/* Two tones a channel. */
	for (index = 0; index < TEST_SOUND; index++) {
		clean[2U * index] = (short)lrint(8000.0 * sin(index * 0.0576) + 3000.0 * sin(index * 0.41));
		clean[2U * index + 1U] = (short)lrint(8000.0 * sin(index * 0.0864) + 2000.0 * sin(index * 0.73));
	}

	/* A sound against itself is 100. */
	value = opus_vector_quality(clean, clean, TEST_SOUND);
	test_check(value == 100.0, "quality of the same sound", (long long)(value * 1000.0), 100000);

	/* 20 dB steps of noise only lower it. */
	last = 100.0;
	for (snr = 90.0; snr >= 10.0; snr -= 20.0) {
		test_noise(clean, noisy, TEST_SOUND, snr);
		value = opus_vector_quality(clean, noisy, TEST_SOUND);
		printf("quality at %.0f dB of noise: %.2f\n", snr, value);
		test_check(value < last, "noise lowers the quality", (long long)(value * 1000.0), (long long)(last * 1000.0));
		last = value;
	}

	/* Too short to compare. */
	value = opus_vector_quality(clean, clean, 479);
	test_check(value < 0.0, "shorter than a window", (long long)value, -1000);
}

/*
 * The longest reference compared with itself and with a little noise added,
 * and how long the two comparisons take.
 */
static void
test_vector_quality(
	const char *directory)
{
	struct opus_vector vector;
	short *noisy;
	double value;
	clock_t start;
	int error;

	/* The longest vector. */
	error = opus_vector_open(&vector, directory, 10);
	test_check(error == 0, "vector opens", 10, 0);
	if (error != 0)
		return;

	/* Room for the noisy copy. */
	noisy = malloc(vector.frames * 4U + 1U);
	if (noisy == NULL)
		abort();

	/* Times the two comparisons. */
	start = clock();
	value = opus_vector_quality(vector.reference, vector.reference, vector.frames);
	test_check(value == 100.0, "vector against itself", (long long)(value * 1000.0), 100000);
	test_noise(vector.reference, noisy, vector.frames, 48.0);
	value = opus_vector_quality(vector.reference, noisy, vector.frames);
	printf("vector 10 with noise 48 dB down: %.2f (two comparisons in %.1f s)\n", value, (double)(clock() - start) / CLOCKS_PER_SEC);
	test_check(value < 100.0, "noisy vector", (long long)(value * 1000.0), 100000);
	free(noisy);
	opus_vector_close(&vector);
}
