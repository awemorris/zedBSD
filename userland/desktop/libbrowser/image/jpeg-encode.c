/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * JPEG encoding: a bitmap of straight-alpha pixels as a baseline JFIF file
 * (ITU-T T.81, SOF0, 8 bits, Huffman).  Three components of YCbCr; the
 * chroma is halved both ways except at quality 100.  The picture has no
 * alpha, so a pixel is taken as it looks over black.  The rows of units are
 * made straight from the pixels, without a copy of the whole picture.
 */

#include "base/base.h"
#include "image/image.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

/* The greatest width and height a frame header holds. */
#define JPEG_ENCODE_SIDE_MAX		65535

/* The number of samples of one 8 by 8 unit. */
#define JPEG_ENCODE_UNIT		64

/* The bytes of output gathered before they go to the caller's buffer. */
#define JPEG_ENCODE_BUFFER		4096

/* The number of symbols of each typical DC and AC code of T.81 K.3. */
#define JPEG_ENCODE_DC_SYMBOLS		12
#define JPEG_ENCODE_AC_SYMBOLS		162

/* The greatest magnitude of a quantized coefficient of the baseline process: the DC's difference and an AC's size. */
#define JPEG_ENCODE_DC_MINIMUM		(-1024)
#define JPEG_ENCODE_LEVEL_MAXIMUM	1023

/* The symbols of an AC code that stand for sixteen zeros and for the rest of the unit. */
#define JPEG_ENCODE_SIXTEEN_ZEROS	0xf0
#define JPEG_ENCODE_END_OF_UNIT		0x00

/* The code word and its length of each symbol of one Huffman code; a length of 0 is a symbol the code does not have. */
struct jpeg_encode_code {
	uint16_t code[256];
	unsigned char length[256];
};

/*
 * One picture being encoded: the pixels, the tables made for them, the bits
 * not yet written and the bytes not yet given to the caller's buffer.  It
 * lives on the stack of the thread that encodes.
 */
struct jpeg_encode_state {
	struct wb_buffer *out;
	int error;
	uint32_t bits;
	int count;
	size_t used;
	const uint32_t *pixels;
	int width;
	int height;
	int previous[3];
	unsigned char steps[2][JPEG_ENCODE_UNIT];
	struct jpeg_encode_code dc[2];
	struct jpeg_encode_code ac[2];
	unsigned char buffer[JPEG_ENCODE_BUFFER];
};

/* The natural index (row times 8 plus column) of each position of the zigzag order (T.81 Figure 5).  Constant. */
static const unsigned char jpeg_encode_zigzag[JPEG_ENCODE_UNIT] = {
	0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
	12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

/* The quantization tables of quality 50, luminance and chrominance, in zigzag order (T.81 Tables K.1 and K.2).  Constant. */
static const unsigned char jpeg_encode_base[2][JPEG_ENCODE_UNIT] = {
	{
		0x10, 0x0b, 0x0c, 0x0e, 0x0c, 0x0a, 0x10, 0x0e, 0x0d, 0x0e, 0x12, 0x11, 0x10, 0x13, 0x18, 0x28,
		0x1a, 0x18, 0x16, 0x16, 0x18, 0x31, 0x23, 0x25, 0x1d, 0x28, 0x3a, 0x33, 0x3d, 0x3c, 0x39, 0x33,
		0x38, 0x37, 0x40, 0x48, 0x5c, 0x4e, 0x40, 0x44, 0x57, 0x45, 0x37, 0x38, 0x50, 0x6d, 0x51, 0x57,
		0x5f, 0x62, 0x67, 0x68, 0x67, 0x3e, 0x4d, 0x71, 0x79, 0x70, 0x64, 0x78, 0x5c, 0x65, 0x67, 0x63
	},
	{
		0x11, 0x12, 0x12, 0x18, 0x15, 0x18, 0x2f, 0x1a, 0x1a, 0x2f, 0x63, 0x42, 0x38, 0x42, 0x63, 0x63,
		0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63,
		0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63,
		0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63, 0x63
	}
};

/*
 * The typical Huffman codes of T.81 K.3.3 (Tables K.3 to K.6): the count of
 * code words of each length from 1 to 16 and the symbols in the order of
 * their code words.  The first index is luminance (0) or chrominance (1).
 * Constant.
 */
static const unsigned char jpeg_encode_dc_counts[2][16] = {
	{ 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
	{ 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00 }
};
static const unsigned char jpeg_encode_ac_counts[2][16] = {
	{ 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7d },
	{ 0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77 }
};
static const unsigned char jpeg_encode_dc_symbols[JPEG_ENCODE_DC_SYMBOLS] = {
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b
};
static const unsigned char jpeg_encode_ac_symbols[2][JPEG_ENCODE_AC_SYMBOLS] = {
	{
		0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
		0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
		0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
		0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
		0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
		0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
		0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
		0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
		0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
		0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
		0xf9, 0xfa
	},
	{
		0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
		0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
		0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
		0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
		0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
		0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
		0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
		0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
		0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
		0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
		0xf9, 0xfa
	}
};

/*
 * The 8-point cosine transform of T.81 A.3.3, split in two halves: the even
 * frequencies take the sums of the samples mirrored about the middle, the odd
 * frequencies their differences.  Each number is C(u)/2 cos((2k+1)u pi/16),
 * with C(0) = 1/sqrt(2) and C(u) = 1 otherwise; row u/2, column k.  Constant.
 */
static const float jpeg_encode_even[4][4] = {
	{ 0.353553391f, 0.353553391f, 0.353553391f, 0.353553391f },
	{ 0.461939766f, 0.191341716f, -0.191341716f, -0.461939766f },
	{ 0.353553391f, -0.353553391f, -0.353553391f, 0.353553391f },
	{ 0.191341716f, -0.461939766f, 0.461939766f, -0.191341716f }
};
static const float jpeg_encode_odd[4][4] = {
	{ 0.490392640f, 0.415734806f, 0.277785117f, 0.097545161f },
	{ 0.415734806f, -0.097545161f, -0.490392640f, -0.277785117f },
	{ 0.277785117f, -0.490392640f, 0.097545161f, 0.415734806f },
	{ 0.097545161f, -0.277785117f, 0.415734806f, -0.490392640f }
};

static void jpeg_encode_spill(struct jpeg_encode_state *state);
static void jpeg_encode_put(struct jpeg_encode_state *state, unsigned char byte);
static void jpeg_encode_put_bytes(struct jpeg_encode_state *state, const unsigned char *bytes, size_t length);
static void jpeg_encode_steps(unsigned char *steps, const unsigned char *base, int quality);
static void jpeg_encode_code(struct jpeg_encode_code *code, const unsigned char *counts, const unsigned char *symbols);
static void jpeg_encode_table(struct jpeg_encode_state *state, unsigned char class_and_id, const unsigned char *counts, const unsigned char *symbols);
static void jpeg_encode_headers(struct jpeg_encode_state *state, int sampling);
static void jpeg_encode_pixel(const struct jpeg_encode_state *state, int x, int y, float *luma, float *blue, float *red);
static void jpeg_encode_dct(float *values, int stride);
static void jpeg_encode_bits(struct jpeg_encode_state *state, uint32_t value, int length);
static void jpeg_encode_flush(struct jpeg_encode_state *state);
static void jpeg_encode_coefficient(struct jpeg_encode_state *state, const struct jpeg_encode_code *code, int run, int level);
static void jpeg_encode_unit(struct jpeg_encode_state *state, float *samples, int table, int component);
static void jpeg_encode_mcu(struct jpeg_encode_state *state, int left, int top, int sampling);

/*
 * Appends the JPEG of a picture of width by height pixels (0xAARRGGBB,
 * straight alpha, rows top to bottom) to a buffer at a quality from 0 to
 * 100; NULL pixels are a transparent picture.  Returns 0, EINVAL for a size
 * or quality no JPEG holds, or ENOMEM; on an error the buffer keeps only
 * what it had.
 */
int
img_jpeg_encode(
	const uint32_t *pixels,
	int width,
	int height,
	int quality,
	struct wb_buffer *out)
{
	static const unsigned char end[2] = { 0xffU, 0xd9U };
	struct jpeg_encode_state state;
	size_t start;
	int sampling;
	int side;
	int table;
	int left;
	int top;

	/* A picture with an area, whose sides the frame header holds, and a quality on the scale. */
	if (out == NULL)
		return EINVAL;
	if (width <= 0 || width > JPEG_ENCODE_SIDE_MAX)
		return EINVAL;
	if (height <= 0 || height > JPEG_ENCODE_SIDE_MAX)
		return EINVAL;
	if (quality < 0 || quality > 100)
		return EINVAL;

	/* Starts the state. */
	memset(&state, 0, sizeof(state));
	state.out = out;
	state.pixels = pixels;
	state.width = width;
	state.height = height;
	start = out->length;

	/* The tables of the quality and the typical codes. */
	for (table = 0; table < 2; table++) {
		jpeg_encode_steps(state.steps[table], jpeg_encode_base[table], quality);
		jpeg_encode_code(&state.dc[table], jpeg_encode_dc_counts[table], jpeg_encode_dc_symbols);
		jpeg_encode_code(&state.ac[table], jpeg_encode_ac_counts[table], jpeg_encode_ac_symbols[table]);
	}

	/* The chroma is halved unless the best quality was asked for. */
	sampling = 2;
	if (quality == 100)
		sampling = 1;
	jpeg_encode_headers(&state, sampling);

	/* The minimum coded units, row by row; a failure stops at the end of its row. */
	side = 8 * sampling;
	for (top = 0; top < height && state.error == 0; top += side) {
		for (left = 0; left < width; left += side)
			jpeg_encode_mcu(&state, left, top, sampling);
	}

	/* The last bits, the end of image and the bytes still held. */
	jpeg_encode_flush(&state);
	jpeg_encode_put_bytes(&state, end, sizeof(end));
	jpeg_encode_spill(&state);
	if (state.error != 0) {
		out->length = start;
		if (out->data != NULL)
			out->data[start] = '\0';
		return state.error;
	}

	/* Succeeded: the whole file is at the end of the buffer. */
	return 0;
}

/* Gives the bytes held to the caller's buffer, remembering the first failure. */
static void
jpeg_encode_spill(
	struct jpeg_encode_state *state)
{
	int error;

	/* After a failure nothing more is appended. */
	if (state->error == 0) {
		error = wb_buffer_append(state->out, state->buffer, state->used);
		if (error != 0)
			state->error = error;
	}

	state->used = 0;
}

/* Holds one byte, giving the held bytes away first when there is no room. */
static void
jpeg_encode_put(
	struct jpeg_encode_state *state,
	unsigned char byte)
{
	/* The held bytes never pass the end of the array. */
	if (state->used == sizeof(state->buffer))
		jpeg_encode_spill(state);

	state->buffer[state->used] = byte;
	state->used++;
}

/* Holds a run of bytes. */
static void
jpeg_encode_put_bytes(
	struct jpeg_encode_state *state,
	const unsigned char *bytes,
	size_t length)
{
	size_t index;

	/* One byte at a time, so the array's end is checked in one place. */
	for (index = 0; index < length; index++)
		jpeg_encode_put(state, bytes[index]);
}

/* Makes the quantization steps of a quality from the table of quality 50 (the scale of the Independent JPEG Group's library). */
static void
jpeg_encode_steps(
	unsigned char *steps,
	const unsigned char *base,
	int quality)
{
	int asked;
	int scale;
	int step;
	int index;

	/* A quality of 0 counts as 1; below 50 the steps grow fast, above it they shrink evenly. */
	asked = quality;
	if (asked < 1)
		asked = 1;
	if (asked < 50) {
		scale = 5000 / asked;
	} else {
		scale = 200 - 2 * asked;
	}

	/* Each step is at least 1 and fits a byte. */
	for (index = 0; index < JPEG_ENCODE_UNIT; index++) {
		step = ((int)base[index] * scale + 50) / 100;
		if (step < 1)
			step = 1;
		if (step > 255)
			step = 255;
		steps[index] = (unsigned char)step;
	}
}

/* Gives each symbol its code word, counting up in the order of the symbols and doubling at each new length (T.81 C.1 to C.3). */
static void
jpeg_encode_code(
	struct jpeg_encode_code *code,
	const unsigned char *counts,
	const unsigned char *symbols)
{
	uint32_t word;
	int length;
	int index;
	int next;
	int symbol;

	/* The code words of each length, from the shortest. */
	word = 0;
	next = 0;
	for (length = 1; length <= 16; length++) {
		for (index = 0; index < counts[length - 1]; index++) {
			symbol = symbols[next];
			code->code[symbol] = (uint16_t)word;
			code->length[symbol] = (unsigned char)length;
			next++;
			word++;
		}

		word <<= 1;
	}
}

/* Writes the segment of one Huffman table. */
static void
jpeg_encode_table(
	struct jpeg_encode_state *state,
	unsigned char class_and_id,
	const unsigned char *counts,
	const unsigned char *symbols)
{
	unsigned char header[5];
	size_t total;
	size_t length;
	int index;

	/* The number of symbols gives the segment's length. */
	total = 0;
	for (index = 0; index < 16; index++)
		total += counts[index];

	/* The marker, the length, the class and number, then the counts and the symbols. */
	length = 2U + 1U + 16U + total;
	header[0] = 0xffU;
	header[1] = 0xc4U;
	header[2] = (unsigned char)(length >> 8);
	header[3] = (unsigned char)(length & 0xffU);
	header[4] = class_and_id;
	jpeg_encode_put_bytes(state, header, sizeof(header));
	jpeg_encode_put_bytes(state, counts, 16U);
	jpeg_encode_put_bytes(state, symbols, total);
}

/* Writes everything before the entropy-coded data: SOI, APP0, DQT, SOF0, DHT and SOS. */
static void
jpeg_encode_headers(
	struct jpeg_encode_state *state,
	int sampling)
{
	static const unsigned char start[20] = {
		0xffU, 0xd8U,
		0xffU, 0xe0U, 0x00U, 0x10U, 'J', 'F', 'I', 'F', 0x00U, 0x01U, 0x01U, 0x00U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x00U
	};
	static const unsigned char scan[14] = {
		0xffU, 0xdaU, 0x00U, 0x0cU, 0x03U, 0x01U, 0x00U, 0x02U, 0x11U, 0x03U, 0x11U, 0x00U, 0x3fU, 0x00U
	};
	unsigned char quantization[5];
	unsigned char frame[19];
	int table;

	/* The start of image and the JFIF segment (version 1.01, square pixels, no thumbnail). */
	jpeg_encode_put_bytes(state, start, sizeof(start));

	/* The two quantization tables, numbered 0 and 1. */
	for (table = 0; table < 2; table++) {
		quantization[0] = 0xffU;
		quantization[1] = 0xdbU;
		quantization[2] = 0x00U;
		quantization[3] = 0x43U;
		quantization[4] = (unsigned char)table;
		jpeg_encode_put_bytes(state, quantization, sizeof(quantization));
		jpeg_encode_put_bytes(state, state->steps[table], JPEG_ENCODE_UNIT);
	}

	/* The frame: 8 bits, the size, and Y with its sampling factors, Cb and Cr with one sample each. */
	frame[0] = 0xffU;
	frame[1] = 0xc0U;
	frame[2] = 0x00U;
	frame[3] = 0x11U;
	frame[4] = 0x08U;
	frame[5] = (unsigned char)(state->height >> 8);
	frame[6] = (unsigned char)(state->height & 0xff);
	frame[7] = (unsigned char)(state->width >> 8);
	frame[8] = (unsigned char)(state->width & 0xff);
	frame[9] = 0x03U;
	frame[10] = 0x01U;
	frame[11] = 0x11U;
	if (sampling == 2)
		frame[11] = 0x22U;
	frame[12] = 0x00U;
	frame[13] = 0x02U;
	frame[14] = 0x11U;
	frame[15] = 0x01U;
	frame[16] = 0x03U;
	frame[17] = 0x11U;
	frame[18] = 0x01U;
	jpeg_encode_put_bytes(state, frame, sizeof(frame));

	/* The four Huffman tables: DC and AC of luminance, then of chrominance. */
	jpeg_encode_table(state, 0x00U, jpeg_encode_dc_counts[0], jpeg_encode_dc_symbols);
	jpeg_encode_table(state, 0x10U, jpeg_encode_ac_counts[0], jpeg_encode_ac_symbols[0]);
	jpeg_encode_table(state, 0x01U, jpeg_encode_dc_counts[1], jpeg_encode_dc_symbols);
	jpeg_encode_table(state, 0x11U, jpeg_encode_ac_counts[1], jpeg_encode_ac_symbols[1]);

	/* The one scan of all three components. */
	jpeg_encode_put_bytes(state, scan, sizeof(scan));
}

/*
 * Takes the pixel at (x, y), the last column and row repeating past the
 * edges, over black, as the Y, Cb and Cr of JFIF (each 0 to 255.5).
 */
static void
jpeg_encode_pixel(
	const struct jpeg_encode_state *state,
	int x,
	int y,
	float *luma,
	float *blue,
	float *red)
{
	uint32_t pixel;
	uint32_t alpha;
	float r;
	float g;
	float b;
	int column;
	int row;

	/* Inside the picture. */
	column = x;
	if (column >= state->width)
		column = state->width - 1;
	row = y;
	if (row >= state->height)
		row = state->height - 1;

	/* A picture nobody drew on is transparent. */
	pixel = 0;
	if (state->pixels != NULL)
		pixel = state->pixels[(size_t)row * (size_t)state->width + (size_t)column];

	/* Over black, each color is its share of the alpha. */
	alpha = pixel >> 24;
	r = (float)((((pixel >> 16) & 0xffU) * alpha + 127U) / 255U);
	g = (float)((((pixel >> 8) & 0xffU) * alpha + 127U) / 255U);
	b = (float)(((pixel & 0xffU) * alpha + 127U) / 255U);

	/* The colors as luminance and the two differences. */
	*luma = 0.299f * r + 0.587f * g + 0.114f * b;
	*blue = -0.168736f * r - 0.331264f * g + 0.5f * b + 128.0f;
	*red = 0.5f * r - 0.418688f * g - 0.081312f * b + 128.0f;
}

/* Transforms eight samples a stride apart into their eight frequencies, in place. */
static void
jpeg_encode_dct(
	float *values,
	int stride)
{
	float sum[4];
	float difference[4];
	float frequency[8];
	int half;
	int index;

	/* The samples mirrored about the middle, added and subtracted. */
	for (index = 0; index < 4; index++) {
		sum[index] = values[index * stride] + values[(7 - index) * stride];
		difference[index] = values[index * stride] - values[(7 - index) * stride];
	}

	/* Each half of the frequencies from its own four numbers. */
	for (half = 0; half < 4; half++) {
		frequency[2 * half] = jpeg_encode_even[half][0] * sum[0] + jpeg_encode_even[half][1] * sum[1] +
		    jpeg_encode_even[half][2] * sum[2] + jpeg_encode_even[half][3] * sum[3];
		frequency[2 * half + 1] = jpeg_encode_odd[half][0] * difference[0] + jpeg_encode_odd[half][1] * difference[1] +
		    jpeg_encode_odd[half][2] * difference[2] + jpeg_encode_odd[half][3] * difference[3];
	}

	/* Back where the samples were. */
	for (index = 0; index < 8; index++)
		values[index * stride] = frequency[index];
}

/* Appends the low bits of a value (at most 16) to the entropy-coded data, a 0x00 following each 0xff (T.81 B.1.1.5). */
static void
jpeg_encode_bits(
	struct jpeg_encode_state *state,
	uint32_t value,
	int length)
{
	unsigned char byte;

	/* Below the bits still waiting (never more than 7 before this). */
	state->bits = (state->bits << length) | (value & ((1U << length) - 1U));
	state->count += length;

	/* Every whole byte leaves. */
	while (state->count >= 8) {
		byte = (unsigned char)((state->bits >> (state->count - 8)) & 0xffU);
		jpeg_encode_put(state, byte);
		if (byte == 0xffU)
			jpeg_encode_put(state, 0x00U);
		state->count -= 8;
	}
}

/* Fills the last byte of the entropy-coded data with ones. */
static void
jpeg_encode_flush(
	struct jpeg_encode_state *state)
{
	/* A whole byte needs no filling. */
	if (state->count > 0)
		jpeg_encode_bits(state, 0x7fU, 8 - state->count);
}

/*
 * Writes one coefficient: the code of its run of zeros and size (T.81
 * F.1.2), then the size's bits of the level, a negative one less one.
 */
static void
jpeg_encode_coefficient(
	struct jpeg_encode_state *state,
	const struct jpeg_encode_code *code,
	int run,
	int level)
{
	int magnitude;
	int amplitude;
	int size;
	int symbol;

	/* The size is the number of bits of the magnitude. */
	magnitude = level;
	if (magnitude < 0)
		magnitude = -magnitude;
	size = 0;
	while (magnitude != 0) {
		magnitude >>= 1;
		size++;
	}

	/* A negative level is sent as the level plus all ones of its size. */
	amplitude = level;
	if (level < 0)
		amplitude = level + (1 << size) - 1;

	/* The code word of the run and size, then the level's bits. */
	symbol = (run << 4) | size;
	jpeg_encode_bits(state, code->code[symbol], code->length[symbol]);
	jpeg_encode_bits(state, (uint32_t)amplitude, size);
}

/*
 * Encodes one 8 by 8 unit of samples (less 128) of a component: the
 * transform, the quantization in zigzag order, the DC as the difference from
 * the component's last one and the AC as runs of zeros and levels.
 */
static void
jpeg_encode_unit(
	struct jpeg_encode_state *state,
	float *samples,
	int table,
	int component)
{
	int levels[JPEG_ENCODE_UNIT];
	float quotient;
	int level;
	int minimum;
	int index;
	int run;

	/* The rows, then the columns. */
	for (index = 0; index < 8; index++)
		jpeg_encode_dct(samples + index * 8, 1);
	for (index = 0; index < 8; index++)
		jpeg_encode_dct(samples + index, 8);

	/* Each coefficient over its step, rounded away from zero, in the range baseline data holds. */
	for (index = 0; index < JPEG_ENCODE_UNIT; index++) {
		quotient = samples[jpeg_encode_zigzag[index]] / (float)state->steps[table][index];
		if (quotient < 0.0f) {
			level = -(int)(0.5f - quotient);
		} else {
			level = (int)(quotient + 0.5f);
		}

		/* The DC reaches one further down than an AC. */
		minimum = -JPEG_ENCODE_LEVEL_MAXIMUM;
		if (index == 0)
			minimum = JPEG_ENCODE_DC_MINIMUM;
		if (level < minimum)
			level = minimum;
		if (level > JPEG_ENCODE_LEVEL_MAXIMUM)
			level = JPEG_ENCODE_LEVEL_MAXIMUM;
		levels[index] = level;
	}

	/* The DC's difference. */
	jpeg_encode_coefficient(state, &state->dc[table], 0, levels[0] - state->previous[component]);
	state->previous[component] = levels[0];

	/* The AC levels, each after the zeros before it. */
	run = 0;
	for (index = 1; index < JPEG_ENCODE_UNIT; index++) {
		if (levels[index] == 0) {
			run++;
			continue;
		}

		/* A run longer than 15 goes out sixteen zeros at a time. */
		while (run > 15) {
			jpeg_encode_bits(state, state->ac[table].code[JPEG_ENCODE_SIXTEEN_ZEROS], state->ac[table].length[JPEG_ENCODE_SIXTEEN_ZEROS]);
			run -= 16;
		}

		jpeg_encode_coefficient(state, &state->ac[table], run, levels[index]);
		run = 0;
	}

	/* Zeros to the end are one symbol. */
	if (run > 0)
		jpeg_encode_bits(state, state->ac[table].code[JPEG_ENCODE_END_OF_UNIT], state->ac[table].length[JPEG_ENCODE_END_OF_UNIT]);
}

/*
 * Encodes the minimum coded unit at (left, top): one Y unit and one of Cb and
 * of Cr at sampling 1, or four Y units and the chroma averaged over 2 by 2 at
 * sampling 2.
 */
static void
jpeg_encode_mcu(
	struct jpeg_encode_state *state,
	int left,
	int top,
	int sampling)
{
	float luma[4][JPEG_ENCODE_UNIT];
	float blue[JPEG_ENCODE_UNIT];
	float red[JPEG_ENCODE_UNIT];
	float y;
	float cb;
	float cr;
	float weight;
	int side;
	int block;
	int at;
	int column;
	int row;

	/* Each chroma sample is the mean of the sampling by sampling pixels it covers. */
	weight = 1.0f;
	if (sampling == 2)
		weight = 0.25f;
	for (at = 0; at < JPEG_ENCODE_UNIT; at++) {
		blue[at] = 0.0f;
		red[at] = 0.0f;
	}

	/* The pixels into the units, less the 128 the transform takes off. */
	side = 8 * sampling;
	for (row = 0; row < side; row++) {
		for (column = 0; column < side; column++) {
			jpeg_encode_pixel(state, left + column, top + row, &y, &cb, &cr);
			block = (row / 8) * sampling + column / 8;
			luma[block][(row % 8) * 8 + column % 8] = y - 128.0f;
			at = (row / sampling) * 8 + column / sampling;
			blue[at] += (cb - 128.0f) * weight;
			red[at] += (cr - 128.0f) * weight;
		}
	}

	/* The units in the order of the scan: every Y unit, then Cb, then Cr. */
	for (block = 0; block < sampling * sampling; block++)
		jpeg_encode_unit(state, luma[block], 0, 0);
	jpeg_encode_unit(state, blue, 1, 1);
	jpeg_encode_unit(state, red, 1, 2);
}
