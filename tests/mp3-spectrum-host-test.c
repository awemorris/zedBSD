/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the first half of the MP3 decoder (tests/mp3-spectrum-host-test.sh):
 * the tables, then frames written here bit by bit whose lines follow from the
 * standard (the reservoir, the bits' ends, the refused fields, middle and
 * side), then thousands of damaged and cut copies of real frames.
 */

#include "userland/desktop/libmedia/mp3/mp3-frame.h"
#include "userland/desktop/libmedia/mp3/mp3-tables.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a frame written here, and of a file read. */
#define TEST_FRAME_MAX		1500U
#define TEST_FILE_MAX		(1U << 20)

/* The most frames kept of the files. */
#define TEST_FRAMES		512U

/* A run of bits being written. */
struct test_writer {
	unsigned char *data;
	size_t at;
};

/* One channel's side information to write; zeros where not said. */
struct test_granule {
	unsigned part_bits;
	unsigned big_values;
	unsigned gain;
	unsigned table;
	unsigned count1_table;
	int window_switching;
	unsigned block_type;
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

static void test_check(int ok, const char *what, long long got, long long want);
static void test_line(const char *what, float got, double want);
static uint32_t test_random(void);
static void test_put(struct test_writer *writer, unsigned value, unsigned bits);
static size_t test_frame(unsigned char *out, unsigned mode_byte, unsigned begin, const struct test_granule *granules);
static void test_tables(void);
static void test_quads(struct mp3_reader *reader, struct mp3_frame *frame);
static void test_overrun(struct mp3_reader *reader, struct mp3_frame *frame);
static void test_refused(struct mp3_reader *reader, struct mp3_frame *frame);
static void test_reservoir(struct mp3_reader *reader, struct mp3_frame *frame);
static void test_stereo(struct mp3_reader *reader, struct mp3_frame *frame);
static void test_damage(const char *folder, struct mp3_reader *reader, struct mp3_frame *frame);
static void test_result(struct mp3_frame *frame, int error);

/*
 * Runs every case.
 */
int
main(
	int argc,
	char **argv)
{
	struct mp3_reader *reader;
	struct mp3_frame *frame;
	int error;

	/* The folder of the streams. */
	if (argc != 2)
		return 2;
	error = mp3_reader_create(&reader);
	if (error != 0)
		return 2;
	frame = malloc(sizeof(*frame));
	if (frame == NULL)
		return 2;

	/* The cases. */
	test_tables();
	test_quads(reader, frame);
	test_overrun(reader, frame);
	test_refused(reader, frame);
	test_reservoir(reader, frame);
	test_stereo(reader, frame);
	test_damage(argv[1], reader, frame);
	mp3_reader_free(reader);
	free(frame);

	/* The verdict. */
	if (test_failures != 0UL) {
		printf("mp3-spectrum-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("mp3-spectrum-host-test: PASS (%lu checks)\n", test_checks);
	return 0;
}

/* Counts a check and prints a failed one. */
static void
test_check(
	int ok,
	const char *what,
	long long got,
	long long want)
{
	/* One more check. */
	test_checks++;
	if (ok)
		return;

	/* What failed, and the numbers. */
	test_failures++;
	if (test_failures <= 40UL)
		printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

/* Checks a line's value. */
static void
test_line(
	const char *what,
	float got,
	double want)
{
	double difference;

	/* Within rounding. */
	difference = fabs((double)got - want);
	test_check(difference < 1.0e-5, what, (long long)(got * 1000000.0), (long long)(want * 1000000.0));
}

/* Gives the next random number (xorshift). */
static uint32_t
test_random(void)
{
	/* The next state. */
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 17;
	test_seed ^= test_seed << 5;

	/* It. */
	return test_seed;
}

/* Writes bits, the highest first. */
static void
test_put(
	struct test_writer *writer,
	unsigned value,
	unsigned bits)
{
	unsigned n;

	/* Each bit. */
	for (n = bits; n != 0U; n--) {
		if ((value >> (n - 1U)) & 1U)
			writer->data[writer->at / 8U] |= (unsigned char)(0x80U >> (writer->at % 8U));
		writer->at++;
	}
}

/*
 * Writes an MPEG-1 frame at 44100 Hz and 128 kbit/s with no checksum (417
 * bytes): the header with the mode byte, the side information of two granules
 * (granules holds them channel after channel), and returns the offset of the
 * main data; the main data itself is left zero.
 */
static size_t
test_frame(
	unsigned char *out,
	unsigned mode_byte,
	unsigned begin,
	const struct test_granule *granules)
{
	struct test_writer writer;
	const struct test_granule *g;
	unsigned channels;
	unsigned granule;
	unsigned channel;
	unsigned side;
	unsigned i;

	/* The header. */
	memset(out, 0, TEST_FRAME_MAX);
	out[0] = 0xff;
	out[1] = 0xfb;
	out[2] = 0x90;
	out[3] = (unsigned char)mode_byte;
	channels = 2U;
	if ((mode_byte >> 6) == 3U)
		channels = 1U;
	side = 32U;
	if (channels == 1U)
		side = 17U;

	/* The side information. */
	writer.data = out + 4;
	writer.at = 0;
	test_put(&writer, begin, 9U);
	test_put(&writer, 0U, channels == 1U ? 5U : 3U);
	for (channel = 0U; channel < channels; channel++)
		test_put(&writer, 0U, 4U);
	for (granule = 0U; granule < 2U; granule++) {
		for (channel = 0U; channel < channels; channel++) {
			g = &granules[granule * channels + channel];
			test_put(&writer, g->part_bits, 12U);
			test_put(&writer, g->big_values, 9U);
			test_put(&writer, g->gain, 8U);
			test_put(&writer, 0U, 4U);
			test_put(&writer, (unsigned)g->window_switching, 1U);
			if (g->window_switching) {
				test_put(&writer, g->block_type, 2U);
				test_put(&writer, 0U, 1U);
				test_put(&writer, g->table, 5U);
				test_put(&writer, g->table, 5U);
				for (i = 0U; i < 3U; i++)
					test_put(&writer, 0U, 3U);
			} else {
				for (i = 0U; i < 3U; i++)
					test_put(&writer, g->table, 5U);
				test_put(&writer, 7U, 4U);
				test_put(&writer, 7U, 3U);
			}
			test_put(&writer, 0U, 1U);
			test_put(&writer, 0U, 1U);
			test_put(&writer, g->count1_table, 1U);
		}
	}

	/* The main data begins after it. */
	return 4U + side;
}

/* The Huffman codes are complete prefix codes, and the band edges end where the lines do. */
static void
test_tables(void)
{
	const struct mp3_codebook *book;
	const struct mp3_code *a;
	const struct mp3_code *b;
	unsigned number;
	unsigned count;
	unsigned i;
	unsigned j;
	unsigned prefix;
	double sum;
	int ok;

	/* Each Huffman table: the Kraft sum is one and no code begins another. */
	for (number = 0U; number < MP3_CODEBOOKS + 2U; number++) {
		if (number < MP3_CODEBOOKS) {
			book = &mp3_codebooks[number];
			count = book->side * book->side;
			if (count == 0U)
				continue;
			a = book->codes;
		} else {
			a = mp3_quads[number - MP3_CODEBOOKS];
			count = 16U;
		}
		sum = 0.0;
		ok = 1;
		for (i = 0U; i < count; i++) {
			sum += 1.0 / (double)(1UL << a[i].bits);
			for (j = 0U; j < count; j++) {
				b = &a[j];
				if (i == j || b->bits < a[i].bits)
					continue;
				prefix = (unsigned)b->code >> (b->bits - a[i].bits);
				if (prefix == a[i].code)
					ok = 0;
			}
		}
		test_check(ok, "prefix code", number, 0);
		test_check(sum == 1.0, "complete code", (long long)(sum * 1000000.0), 1000000);
	}

	/* Each select names a table that exists. */
	for (i = 0U; i < 32U; i++) {
		if (mp3_table_select[i].table <= 0)
			continue;
		test_check(mp3_codebooks[mp3_table_select[i].table].side != 0U, "select", i, 1);
	}

	/* The bands: rising edges to 576 and 192. */
	for (i = 0U; i < 9U; i++) {
		for (j = 0U; j < 22U; j++)
			test_check(mp3_band_long[i][j] < mp3_band_long[i][j + 1U], "long rising", i, j);
		for (j = 0U; j < 13U; j++)
			test_check(mp3_band_short[i][j] < mp3_band_short[i][j + 1U], "short rising", i, j);
		test_check(mp3_band_long[i][22] == 576U, "long end", mp3_band_long[i][22], 576);
		test_check(mp3_band_short[i][13] == 192U, "short end", mp3_band_short[i][13], 192);
	}
}

/* count1's last quadruple past the end is dropped, and the next granule starts at its fixed bit. */
static void
test_quads(
	struct mp3_reader *reader,
	struct mp3_frame *frame)
{
	unsigned char data[TEST_FRAME_MAX];
	struct test_granule granules[2];
	struct test_writer writer;
	size_t main_at;
	unsigned i;
	int error;

	/* Table B: each quadruple is a 4-bit code (0000 for 1111) and four signs. */
	memset(granules, 0, sizeof(granules));
	granules[0].part_bits = 15U;
	granules[0].gain = 210U;
	granules[0].count1_table = 1U;
	granules[1].part_bits = 8U;
	granules[1].gain = 210U;
	granules[1].count1_table = 1U;
	main_at = test_frame(data, 0xc0U, 0U, granules);
	writer.data = data + main_at;
	writer.at = 15U;
	test_put(&writer, 0U, 4U);
	test_put(&writer, 0xaU, 4U);

	/* The first quadruple is +1 everywhere, the second granule's signs alternate. */
	mp3_reader_reset(reader);
	error = mp3_reader_frame(reader, data, 417U, frame);
	test_check(error == 0, "quads", error, 0);
	for (i = 0U; i < 4U; i++)
		test_line("first quad", frame->channel[0][0].lines[i], 1.0);
	for (i = 4U; i < 576U; i++)
		test_line("first rest", frame->channel[0][0].lines[i], 0.0);
	test_line("second 0", frame->channel[1][0].lines[0], -1.0);
	test_line("second 1", frame->channel[1][0].lines[1], 1.0);
	test_line("second 2", frame->channel[1][0].lines[2], -1.0);
	test_line("second 3", frame->channel[1][0].lines[3], 1.0);
	test_check(frame->granules == 2U, "granules", frame->granules, 2);
}

/* Big values whose pairs run past part2_3_length: the rest zero, the next granule at its fixed bit. */
static void
test_overrun(
	struct mp3_reader *reader,
	struct mp3_frame *frame)
{
	unsigned char data[TEST_FRAME_MAX];
	struct test_granule granules[2];
	struct test_writer writer;
	size_t main_at;
	unsigned i;
	int error;

	/* Table 1: (1,1) is 000 then two signs; (1,0) is 01 then one sign. */
	memset(granules, 0, sizeof(granules));
	granules[0].part_bits = 5U;
	granules[0].big_values = 10U;
	granules[0].gain = 214U;
	granules[0].table = 1U;
	granules[1].part_bits = 3U;
	granules[1].big_values = 1U;
	granules[1].gain = 210U;
	granules[1].table = 1U;
	main_at = test_frame(data, 0xc0U, 0U, granules);
	writer.data = data + main_at;
	writer.at = 0;
	test_put(&writer, 0U, 5U);
	test_put(&writer, 0x3U, 3U);

	/* Gain 214 doubles the first granule's ones. */
	mp3_reader_reset(reader);
	error = mp3_reader_frame(reader, data, 417U, frame);
	test_check(error == 0, "overrun", error, 0);
	test_line("pair x", frame->channel[0][0].lines[0], 2.0);
	test_line("pair y", frame->channel[0][0].lines[1], 2.0);
	for (i = 2U; i < 576U; i++)
		test_line("overrun rest", frame->channel[0][0].lines[i], 0.0);
	test_line("next x", frame->channel[1][0].lines[0], -1.0);
	test_line("next y", frame->channel[1][0].lines[1], 0.0);
}

/* The fields that are not allowed, and frames that are too short or no frame of Layer III. */
static void
test_refused(
	struct mp3_reader *reader,
	struct mp3_frame *frame)
{
	unsigned char data[TEST_FRAME_MAX];
	struct test_granule granules[2];
	int error;

	/* Tables 4 and 14 do not exist. */
	memset(granules, 0, sizeof(granules));
	granules[0].part_bits = 40U;
	granules[0].big_values = 4U;
	granules[0].table = 4U;
	test_frame(data, 0xc0U, 0U, granules);
	mp3_reader_reset(reader);
	error = mp3_reader_frame(reader, data, 417U, frame);
	test_check(error == EBADMSG, "table 4", error, EBADMSG);
	granules[0].table = 14U;
	test_frame(data, 0xc0U, 0U, granules);
	error = mp3_reader_frame(reader, data, 417U, frame);
	test_check(error == EBADMSG, "table 14", error, EBADMSG);

	/* More than 288 pairs. */
	granules[0].table = 1U;
	granules[0].big_values = 289U;
	test_frame(data, 0xc0U, 0U, granules);
	error = mp3_reader_frame(reader, data, 417U, frame);
	test_check(error == EBADMSG, "big values", error, EBADMSG);

	/* A switched window of the normal type. */
	granules[0].big_values = 4U;
	granules[0].window_switching = 1;
	granules[0].block_type = 0U;
	test_frame(data, 0xc0U, 0U, granules);
	error = mp3_reader_frame(reader, data, 417U, frame);
	test_check(error == EBADMSG, "window type 0", error, EBADMSG);

	/* Shorter than its side information, or than the frame. */
	memset(granules, 0, sizeof(granules));
	test_frame(data, 0xc0U, 0U, granules);
	error = mp3_reader_frame(reader, data, 14U, frame);
	test_check(error == EBADMSG, "short side", error, EBADMSG);
	error = mp3_reader_frame(reader, data, 416U, frame);
	test_check(error == EBADMSG, "short frame", error, EBADMSG);
	error = mp3_reader_frame(reader, data, 2U, frame);
	test_check(error == EBADMSG, "no header", error, EBADMSG);

	/* Layer II, and bytes that are no header. */
	data[1] = 0xfd;
	error = mp3_reader_frame(reader, data, 417U, frame);
	test_check(error == ENOTSUP, "layer II", error, ENOTSUP);
	data[1] = 0x12;
	error = mp3_reader_frame(reader, data, 417U, frame);
	test_check(error == EBADMSG, "no sync", error, EBADMSG);
}

/* The main data reaching back into the frame before, and a reservoir that is too short. */
static void
test_reservoir(
	struct mp3_reader *reader,
	struct mp3_frame *frame)
{
	unsigned char first[TEST_FRAME_MAX];
	unsigned char second[TEST_FRAME_MAX];
	struct test_granule granules[2];
	struct test_writer writer;
	unsigned i;
	int error;

	/* The first frame codes nothing and ends with a quadruple of table B with one negative sign. */
	memset(granules, 0, sizeof(granules));
	test_frame(first, 0xc0U, 0U, granules);
	writer.data = first + 415;
	writer.at = 0;
	test_put(&writer, 0U, 4U);
	test_put(&writer, 0x8U, 4U);

	/* The second takes it from two bytes back. */
	granules[0].part_bits = 8U;
	granules[0].gain = 210U;
	granules[0].count1_table = 1U;
	test_frame(second, 0xc0U, 2U, granules);
	mp3_reader_reset(reader);
	error = mp3_reader_frame(reader, first, 417U, frame);
	test_check(error == 0, "first", error, 0);
	error = mp3_reader_frame(reader, second, 417U, frame);
	test_check(error == 0, "second", error, 0);
	test_line("reservoir 0", frame->channel[0][0].lines[0], -1.0);
	for (i = 1U; i < 4U; i++)
		test_line("reservoir", frame->channel[0][0].lines[i], 1.0);

	/* Without the first frame (after a seek) it waits, and then reads. */
	mp3_reader_reset(reader);
	error = mp3_reader_frame(reader, second, 417U, frame);
	test_check(error == EAGAIN, "no reservoir", error, EAGAIN);
	error = mp3_reader_frame(reader, second, 417U, frame);
	test_check(error == 0, "reservoir filled", error, 0);

	/* Reaching back past what was kept. */
	mp3_reader_reset(reader);
	test_frame(second, 0xc0U, 500U, granules);
	error = mp3_reader_frame(reader, first, 417U, frame);
	test_check(error == 0, "first again", error, 0);
	error = mp3_reader_frame(reader, second, 417U, frame);
	test_check(error == EAGAIN, "too far", error, EAGAIN);
}

/* Middle and side: the two channels are the sum and the difference over the square root of two. */
static void
test_stereo(
	struct mp3_reader *reader,
	struct mp3_frame *frame)
{
	unsigned char data[TEST_FRAME_MAX];
	struct test_granule granules[4];
	struct test_writer writer;
	size_t main_at;
	unsigned i;
	int error;

	/* Joint stereo with middle/side: the middle is +1, the side is -1 in the first four lines. */
	memset(granules, 0, sizeof(granules));
	granules[0].part_bits = 8U;
	granules[0].gain = 210U;
	granules[0].count1_table = 1U;
	granules[1] = granules[0];
	main_at = test_frame(data, 0x60U, 0U, granules);
	writer.data = data + main_at;
	writer.at = 0;
	test_put(&writer, 0U, 8U);
	test_put(&writer, 0x0fU, 8U);

	/* Left (1 - 1) / sqrt 2, right (1 + 1) / sqrt 2. */
	mp3_reader_reset(reader);
	error = mp3_reader_frame(reader, data, 417U, frame);
	test_check(error == 0, "middle side", error, 0);
	for (i = 0U; i < 4U; i++) {
		test_line("left", frame->channel[0][0].lines[i], 0.0);
		test_line("right", frame->channel[0][1].lines[i], sqrt(2.0));
	}
}

/* Checks what a damaged frame may return: one of four answers, and finite lines. */
static void
test_result(
	struct mp3_frame *frame,
	int error)
{
	unsigned granule;
	unsigned channel;
	unsigned i;
	int finite;

	/* The answers. */
	test_check(error == 0 || error == EAGAIN || error == EBADMSG || error == ENOTSUP, "answer", error, 0);
	if (error != 0)
		return;

	/* Every line finite. */
	finite = 1;
	for (granule = 0U; granule < frame->granules; granule++) {
		for (channel = 0U; channel < frame->header.channels; channel++) {
			for (i = 0U; i < MP3_LINES; i++) {
				if (!isfinite(frame->channel[granule][channel].lines[i]))
					finite = 0;
			}
		}
	}
	test_check(finite, "finite", 0, 1);
}

/* 20000 copies of real frames with one to four bytes changed, and every cut length. */
static void
test_damage(
	const char *folder,
	struct mp3_reader *reader,
	struct mp3_frame *frame)
{
	static const char *const names[4] = { "joint.mp3", "low.mp3", "mono.mp3", "wide.mp3" };
	static unsigned char files[4][TEST_FILE_MAX];
	static size_t at[TEST_FRAMES];
	static size_t length[TEST_FRAMES];
	static unsigned which[TEST_FRAMES];
	struct mp3_header header;
	unsigned char *copy;
	char path[1024];
	FILE *input;
	size_t size;
	size_t position;
	size_t cut;
	unsigned frames;
	unsigned decoded;
	unsigned f;
	unsigned i;
	unsigned n;
	unsigned changes;
	int error;

	/* The frames of each stream. */
	frames = 0;
	decoded = 0;
	for (f = 0U; f < 4U; f++) {
		snprintf(path, sizeof(path), "%s/%s", folder, names[f]);
		input = fopen(path, "rb");
		if (input == NULL)
			exit(2);
		size = fread(files[f], 1, TEST_FILE_MAX, input);
		fclose(input);
		mp3_reader_reset(reader);
		position = 0;
		while (position + 4U <= size && frames < TEST_FRAMES) {
			error = mp3_header_read(files[f] + position, &header);
			if (error != 0 || header.size > size - position) {
				position++;
				continue;
			}
			error = mp3_reader_frame(reader, files[f] + position, header.size, frame);
			test_check(error == 0 || error == EAGAIN, "stream frame", error, 0);
			decoded += (error == 0);
			at[frames] = position;
			length[frames] = header.size;
			which[frames] = f;
			frames++;
			position += header.size;
		}
	}
	test_check(decoded > 100U, "frames decoded", decoded, 100);

	/* One to four bytes changed, with a warm reservoir. */
	mp3_reader_reset(reader);
	for (i = 0U; i < 20000U; i++) {
		n = test_random() % frames;
		copy = malloc(length[n]);
		if (copy == NULL)
			exit(2);
		memcpy(copy, files[which[n]] + at[n], length[n]);
		for (changes = test_random() % 4U + 1U; changes != 0U; changes--) {
			position = test_random() % length[n];
			if (test_random() % 2U == 0U)
				position = 4U + test_random() % 32U;
			copy[position % length[n]] ^= (unsigned char)(1U + test_random() % 255U);
		}
		error = mp3_reader_frame(reader, copy, length[n], frame);
		test_result(frame, error);
		free(copy);
	}

	/* Every cut length of a frame of each stream, and of one frame in thirty-two. */
	for (n = 0U; n < frames; n += 32U) {
		for (cut = 0U; cut <= length[n]; cut++) {
			copy = malloc(cut + 1U);
			if (copy == NULL)
				exit(2);
			memcpy(copy, files[which[n]] + at[n], cut);
			error = mp3_reader_frame(reader, copy, cut, frame);
			test_result(frame, error);
			free(copy);
		}
	}
}
