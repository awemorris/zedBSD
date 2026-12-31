/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the librdp ClearCodec (MS-RDPEGFX 2.2.4.1) decoder: the
 * specification examples, a sequence of made streams, hand-written streams for
 * every rule that draws or refuses, storage wrap-around, truncations, and
 * seeded random mutations.
 */

#include "userland/desktop/librdp/codec-clear.h"
#include "userland/desktop/librdp/codec-nsc.h"
#include "userland/desktop/librdp/rdp.h"

#include "librdp-codec-clear-data.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Guard sentinel written around output pixels and right-hand stride padding. */
#define PIXEL_SENTINEL		0xDEADBEEFU
#define GUARD_PIXELS		16U
#define STRIDE_PAD		3U

/* The pixel value every made bitmap starts from. */
#define MADE_BACKGROUND		0xff332211U

/* Fuzzing iteration count and fixed PRNG seed. */
#define FUZZ_ITERS		50000U
#define FUZZ_SEED		0x5EED2026U

/*
 * Growable byte buffer the test builds streams in.
 */
struct stream {
	uint8_t *data;
	size_t len;
	size_t cap;
};

/*
 * Pixel canvas surrounded by leading, right-margin, and trailing sentinels.
 */
struct canvas {
	uint32_t *raw;
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	size_t stride;
	size_t total;
};

/* Count of failed checks across the test run. */
static unsigned failures;

/* Deterministic PRNG state for fuzz mutations. */
static uint32_t prng_state = FUZZ_SEED;

static uint32_t prng_below(uint32_t bound);
static void put_u8(struct stream *stream, uint32_t value);
static void put_u16(struct stream *stream, uint32_t value);
static void put_u32(struct stream *stream, uint32_t value);
static void put_color(struct stream *stream, uint32_t color);
static void put_run(struct stream *stream, uint32_t color, uint32_t run);
static void put_bytes(struct stream *stream, const uint8_t *data, size_t len);
static void put_band(struct stream *stream, uint32_t x_start, uint32_t x_end, uint32_t y_start, uint32_t y_end, uint32_t background);
static void put_subcodec(struct stream *stream, uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t id, const uint8_t *data, size_t len);
static void stream_release(struct stream *stream);
static void stream_build(struct stream *out, uint32_t flags, const struct stream *residual, const struct stream *bands, const struct stream *subcodecs);
static void canvas_make(struct canvas *canvas, uint32_t width, uint32_t height, uint32_t fill);
static void canvas_release(struct canvas *canvas);
static void expect_guards(const struct canvas *canvas, const char *label);
static void expect_true(int condition, const char *label);
static void expect_int(int got, int want, const char *label);
static void expect_pixel(const struct canvas *canvas, uint32_t x, uint32_t y, uint32_t want, const char *label);
static void expect_image(const struct canvas *canvas, const uint32_t *want, const char *label);
static int decode_stream(struct rdp_clear *clear, const struct stream *stream, struct canvas *canvas);
static void expect_refused(const struct stream *stream, uint32_t width, uint32_t height, const char *label);
static void test_made_sequence(void);
static void test_spec_examples(void);
static void test_header_rules(void);
static void test_glyph_rules(void);
static void test_residual_rules(void);
static void test_band_rules(void);
static void test_subcodec_rules(void);
static void test_nsc_subcodec(void);
static void test_rlex_rules(void);
static void test_budget(void);
static void test_vbar_wrap(void);
static void test_short_wrap(void);
static void test_truncations(void);
static void test_fuzz(void);

/*
 * Executes every ClearCodec test group and reports the summary line.
 */
int
main(
	void)
{
	/* Runs the pictures first, then the rules, the limits, and the abuse. */
	test_made_sequence();
	test_spec_examples();
	test_header_rules();
	test_glyph_rules();
	test_residual_rules();
	test_band_rules();
	test_subcodec_rules();
	test_nsc_subcodec();
	test_rlex_rules();
	test_budget();
	test_vbar_wrap();
	test_short_wrap();
	test_truncations();
	test_fuzz();

	/* Reports a non-zero failure count and exits non-zero when any check failed. */
	if (failures != 0U) {
		printf("librdp-codec-clear-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("librdp-codec-clear-host-test: PASS\n");
	return 0;
}

/* Returns a pseudo-random integer in [0, bound) from a fixed-seed xorshift32. */
static uint32_t
prng_below(
	uint32_t bound)
{
	uint32_t x;

	/* Applies one xorshift32 transition to the generator state. */
	x = prng_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	prng_state = x;

	/* Succeeded: bounded pseudo-random integer. */
	return x % bound;
}

/* Appends one byte to a stream. */
static void
put_u8(
	struct stream *stream,
	uint32_t value)
{
	uint8_t *grown;
	size_t cap;

	/* Grows the storage when it is full. */
	if (stream->len == stream->cap) {
		cap = stream->cap * 2U + 64U;
		grown = (uint8_t *)realloc(stream->data, cap);
		if (grown == NULL) {
			printf("librdp-codec-clear-host-test: out of memory\n");
			exit(1);
		}

		/* Keeps the grown buffer. */
		stream->data = grown;
		stream->cap = cap;
	}

	/* Stores the byte. */
	stream->data[stream->len] = (uint8_t)value;
	stream->len++;
}

/* Appends one little-endian 16-bit value. */
static void
put_u16(
	struct stream *stream,
	uint32_t value)
{
	/* Writes the low byte first. */
	put_u8(stream, value & 0xFFU);
	put_u8(stream, (value >> 8) & 0xFFU);
}

/* Appends one little-endian 32-bit value. */
static void
put_u32(
	struct stream *stream,
	uint32_t value)
{
	/* Writes the low half first. */
	put_u16(stream, value & 0xFFFFU);
	put_u16(stream, value >> 16);
}

/* Appends one color as blue, green, red. */
static void
put_color(
	struct stream *stream,
	uint32_t color)
{
	/* Writes the blue channel first. */
	put_u8(stream, color & 0xFFU);
	put_u8(stream, (color >> 8) & 0xFFU);
	put_u8(stream, (color >> 16) & 0xFFU);
}

/* Appends one color run with the shortest run length form. */
static void
put_run(
	struct stream *stream,
	uint32_t color,
	uint32_t run)
{
	/* Writes the color, then the length in one, three, or seven bytes. */
	put_color(stream, color);
	if (run < 255U) {
		put_u8(stream, run);
	} else if (run < 65535U) {
		put_u8(stream, 255U);
		put_u16(stream, run);
	} else {
		put_u8(stream, 255U);
		put_u16(stream, 65535U);
		put_u32(stream, run);
	}
}

/* Appends a block of bytes. */
static void
put_bytes(
	struct stream *stream,
	const uint8_t *data,
	size_t len)
{
	size_t at;

	/* Appends byte by byte. */
	for (at = 0U; at < len; at++)
		put_u8(stream, data[at]);
}

/* Appends a band header with inclusive ends. */
static void
put_band(
	struct stream *stream,
	uint32_t x_start,
	uint32_t x_end,
	uint32_t y_start,
	uint32_t y_end,
	uint32_t background)
{
	/* Writes the four edges and the background color. */
	put_u16(stream, x_start);
	put_u16(stream, x_end);
	put_u16(stream, y_start);
	put_u16(stream, y_end);
	put_color(stream, background);
}

/* Appends one subcodec with its header. */
static void
put_subcodec(
	struct stream *stream,
	uint32_t x,
	uint32_t y,
	uint32_t width,
	uint32_t height,
	uint32_t id,
	const uint8_t *data,
	size_t len)
{
	/* Writes the rectangle, the data length, the codec, and the data. */
	put_u16(stream, x);
	put_u16(stream, y);
	put_u16(stream, width);
	put_u16(stream, height);
	put_u32(stream, (uint32_t)len);
	put_u8(stream, id);
	put_bytes(stream, data, len);
}

/* Releases the storage of a stream and empties it. */
static void
stream_release(
	struct stream *stream)
{
	/* Frees the bytes and clears every field. */
	free(stream->data);
	stream->data = NULL;
	stream->len = 0U;
	stream->cap = 0U;
}

/* Builds a whole ClearCodec stream without a glyph index from its layers. */
static void
stream_build(
	struct stream *out,
	uint32_t flags,
	const struct stream *residual,
	const struct stream *bands,
	const struct stream *subcodecs)
{
	uint32_t residual_len;
	uint32_t bands_len;
	uint32_t subcodecs_len;

	/* Reads the layer lengths, a missing layer being empty. */
	residual_len = 0U;
	bands_len = 0U;
	subcodecs_len = 0U;
	if (residual != NULL)
		residual_len = (uint32_t)residual->len;

	/* Takes the bands' length. */
	if (bands != NULL)
		bands_len = (uint32_t)bands->len;

	/* Takes the subcodecs' length. */
	if (subcodecs != NULL)
		subcodecs_len = (uint32_t)subcodecs->len;

	/* Writes the header, the three lengths, and the layers in order. */
	out->len = 0U;
	put_u8(out, flags);
	put_u8(out, 0U);
	put_u32(out, residual_len);
	put_u32(out, bands_len);
	put_u32(out, subcodecs_len);
	if (residual != NULL)
		put_bytes(out, residual->data, residual->len);

	/* Writes the bands. */
	if (bands != NULL)
		put_bytes(out, bands->data, bands->len);

	/* Writes the subcodecs. */
	if (subcodecs != NULL)
		put_bytes(out, subcodecs->data, subcodecs->len);
}

/* Allocates a guarded canvas whose pixels all hold the fill value. */
static void
canvas_make(
	struct canvas *canvas,
	uint32_t width,
	uint32_t height,
	uint32_t fill)
{
	size_t at;
	size_t x;
	size_t y;

	/* Sizes the padded pixel array between two guard runs. */
	canvas->width = width;
	canvas->height = height;
	canvas->stride = (size_t)width + STRIDE_PAD;
	canvas->total = canvas->stride * (size_t)height + 2U * GUARD_PIXELS;

	/* Allocates exactly the guarded array. */
	canvas->raw = (uint32_t *)malloc(canvas->total * sizeof(uint32_t));
	if (canvas->raw == NULL) {
		printf("librdp-codec-clear-host-test: out of memory\n");
		exit(1);
	}

	/* Paints the sentinel everywhere, then the fill over the bitmap. */
	for (at = 0U; at < canvas->total; at++)
		canvas->raw[at] = PIXEL_SENTINEL;

	/* Points the picture past the leading guards and fills it. */
	canvas->pixels = canvas->raw + GUARD_PIXELS;
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++)
			canvas->pixels[y * canvas->stride + x] = fill;
	}
}

/* Releases a guarded canvas. */
static void
canvas_release(
	struct canvas *canvas)
{
	/* Frees the pixel array. */
	free(canvas->raw);
	canvas->raw = NULL;
	canvas->pixels = NULL;
}

/* Checks that nothing outside the bitmap was written. */
static void
expect_guards(
	const struct canvas *canvas,
	const char *label)
{
	size_t at;
	size_t x;
	size_t y;
	size_t tail;
	int broken;

	/* Looks at the guard runs before and after the bitmap. */
	broken = 0;
	tail = GUARD_PIXELS + canvas->stride * (size_t)canvas->height;
	for (at = 0U; at < GUARD_PIXELS; at++) {
		if (canvas->raw[at] != PIXEL_SENTINEL)
			broken = 1;

		/* Checks the trailing guard. */
		if (canvas->raw[tail + at] != PIXEL_SENTINEL)
			broken = 1;
	}

	/* Looks at the margin right of every row. */
	for (y = 0U; y < canvas->height; y++) {
		for (x = canvas->width; x < canvas->stride; x++) {
			if (canvas->pixels[y * canvas->stride + x] != PIXEL_SENTINEL)
				broken = 1;
		}
	}

	/* Reports the guards. */
	expect_true(broken == 0, label);
}

/* Counts and reports a condition that does not hold. */
static void
expect_true(
	int condition,
	const char *label)
{
	/* Reports only the failures. */
	if (condition == 0) {
		fprintf(stderr, "FAIL %s\n", label);
		failures++;
	}
}

/* Counts and reports a result code that differs. */
static void
expect_int(
	int got,
	int want,
	const char *label)
{
	/* Reports only the failures. */
	if (got != want) {
		fprintf(stderr, "FAIL %s: got %d, want %d\n", label, got, want);
		failures++;
	}
}

/* Checks one pixel of a canvas. */
static void
expect_pixel(
	const struct canvas *canvas,
	uint32_t x,
	uint32_t y,
	uint32_t want,
	const char *label)
{
	uint32_t got;

	/* Reads the pixel at the padded stride. */
	got = canvas->pixels[(size_t)y * canvas->stride + x];
	if (got != want) {
		fprintf(stderr, "FAIL %s: pixel (%u,%u) = 0x%08x, want 0x%08x\n",
			label, (unsigned)x, (unsigned)y, (unsigned)got, (unsigned)want);
		failures++;
	}
}

/* Checks a whole bitmap against an array in row order, stopping at the first difference. */
static void
expect_image(
	const struct canvas *canvas,
	const uint32_t *want,
	const char *label)
{
	uint32_t x;
	uint32_t y;
	uint32_t got;

	/* Compares row by row. */
	for (y = 0U; y < canvas->height; y++) {
		for (x = 0U; x < canvas->width; x++) {
			got = canvas->pixels[(size_t)y * canvas->stride + x];
			if (got != want[(size_t)y * canvas->width + x]) {
				expect_pixel(canvas, x, y, want[(size_t)y * canvas->width + x], label);
				return;
			}
		}
	}
}

/* Decodes a stream from an exact-sized copy, so an overread is caught. */
static int
decode_stream(
	struct rdp_clear *clear,
	const struct stream *stream,
	struct canvas *canvas)
{
	uint8_t *copy;
	int error;

	/* Copies the bytes into a block of their own length. */
	copy = (uint8_t *)malloc(stream->len + 1U);
	if (copy == NULL) {
		printf("librdp-codec-clear-host-test: out of memory\n");
		exit(1);
	}

	/* Fills the copy. */
	if (stream->len != 0U)
		memcpy(copy, stream->data, stream->len);

	/* Decodes the copy and releases it. */
	error = rdp_clear_decode(clear, copy, stream->len, canvas->width, canvas->height,
				 canvas->pixels, canvas->stride);
	free(copy);

	/* Succeeded: the decoder's answer. */
	return error;
}

/* Checks that a stream is refused by a new context and writes nothing outside. */
static void
expect_refused(
	const struct stream *stream,
	uint32_t width,
	uint32_t height,
	const char *label)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	int error;

	/* Decodes over a fresh context. */
	clear = rdp_clear_new();
	expect_true(clear != NULL, label);
	canvas_make(&canvas, width, height, MADE_BACKGROUND);
	error = decode_stream(clear, stream, &canvas);

	/* The stream is invalid, and the margins stay as they were. */
	expect_int(error, RDP_ERR_PROTO, label);
	expect_guards(&canvas, label);
	canvas_release(&canvas);
	rdp_clear_free(clear);
}

/* Rows 1 to 9: the made streams decoded in order by one context. */
static void
test_made_sequence(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	size_t i;
	int error;

	/* Runs the eight streams over one context. */
	clear = rdp_clear_new();
	expect_true(clear != NULL, "made: context");
	memset(&stream, 0, sizeof(stream));
	for (i = 0U; i < sizeof(clear_made) / sizeof(clear_made[0]); i++) {
		stream.len = 0U;
		put_bytes(&stream, clear_made[i].data, clear_made[i].len);
		canvas_make(&canvas, clear_made[i].width, clear_made[i].height, MADE_BACKGROUND);
		error = decode_stream(clear, &stream, &canvas);
		if (error != RDP_OK) {
			fprintf(stderr, "FAIL made[%lu]: error %d\n", (unsigned long)i, error);
			failures++;
		} else {
			expect_image(&canvas, clear_made[i].pixels, "made: pixels");
		}

		/* Requires the surroundings untouched. */
		expect_guards(&canvas, "made: outside untouched");
		canvas_release(&canvas);
	}

	/* Releases what the loop used. */
	stream_release(&stream);
	rdp_clear_free(clear);
}

/* The four worked examples of the specification. */
static void
test_spec_examples(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct canvas first;
	struct stream stream;
	struct stream residual;
	struct stream glyph;
	uint32_t x;
	uint32_t y;
	uint32_t want;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&residual, 0, sizeof(residual));
	memset(&glyph, 0, sizeof(glyph));
	clear = rdp_clear_new();
	expect_true(clear != NULL, "spec: context");

	/* Example 2: an RLEX subcodec over the whole bitmap. */
	put_bytes(&stream, clear_spec_2, sizeof(clear_spec_2));
	canvas_make(&canvas, 78U, 17U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "spec 2: decodes");
	expect_image(&canvas, clear_spec_2_pixels, "spec 2: pixels");
	expect_guards(&canvas, "spec 2: outside untouched");
	canvas_release(&canvas);

	/* Example 4: a band of one short V-bar miss and six hits; it becomes glyph 120. */
	stream.len = 0U;
	put_bytes(&stream, clear_spec_4, sizeof(clear_spec_4));
	canvas_make(&first, 7U, 15U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &first);
	expect_int(error, RDP_OK, "spec 4: decodes");
	for (y = 0U; y < 15U; y++)
		expect_pixel(&first, 0U, y, clear_spec_4_column[y], "spec 4: first column");

	/* Requires the surroundings untouched. */
	expect_guards(&first, "spec 4: outside untouched");

	/* A hit of glyph 120 gives the same picture. */
	stream.len = 0U;
	put_u8(&stream, 0x03U);
	put_u8(&stream, 0x0cU);
	put_u16(&stream, 120U);
	canvas_make(&canvas, 7U, 15U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "spec 4: glyph hit");
	for (y = 0U; y < 15U; y++) {
		for (x = 0U; x < 7U; x++) {
			want = first.pixels[(size_t)y * first.stride + x];
			expect_pixel(&canvas, x, y, want, "spec 4: glyph hit pixels");
		}
	}

	/* Releases the pictures. */
	canvas_release(&canvas);
	canvas_release(&first);

	/* Example 1: a hit of glyph 17, which is first stored as an 8x9 picture. */
	residual.len = 0U;
	put_run(&residual, 0x102030U, 30U);
	put_run(&residual, 0x405060U, 42U);
	glyph.len = 0U;
	put_u8(&glyph, 0x01U);
	put_u8(&glyph, 0x00U);
	put_u16(&glyph, 17U);
	put_u32(&glyph, (uint32_t)residual.len);
	put_u32(&glyph, 0U);
	put_u32(&glyph, 0U);
	put_bytes(&glyph, residual.data, residual.len);
	canvas_make(&first, 8U, 9U, MADE_BACKGROUND);
	error = decode_stream(clear, &glyph, &first);
	expect_int(error, RDP_OK, "spec 1: glyph stored");
	canvas_release(&first);
	stream.len = 0U;
	put_bytes(&stream, clear_spec_1, sizeof(clear_spec_1));
	canvas_make(&canvas, 8U, 9U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "spec 1: glyph hit");
	for (y = 0U; y < 9U; y++) {
		for (x = 0U; x < 8U; x++) {
			if (y * 8U + x < 30U)
				want = 0xff102030U;
			else
				want = 0xff405060U;

			/* Compares the pixel. */
			expect_pixel(&canvas, x, y, want, "spec 1: glyph pixels");
		}
	}

	/* Releases the picture. */
	canvas_release(&canvas);

	/* Example 3: residual runs, then a band of hits of empty V-bars. */
	stream.len = 0U;
	put_bytes(&stream, clear_spec_3, sizeof(clear_spec_3));
	canvas_make(&canvas, 64U, 24U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "spec 3: decodes");
	for (y = 0U; y < 24U; y++) {
		/* The band covers rows 3 to 11 and is not part of this check. */
		if (y >= 3U && y <= 11U)
			continue;

		/* The second run of 64 pixels is row 22. */
		if (y == 22U)
			want = 0xffffffffU;
		else
			want = 0xfffefefeU;

		/* Compares the row outside the band. */
		for (x = 0U; x < 64U; x++)
			expect_pixel(&canvas, x, y, want, "spec 3: outside the band");
	}

	/* Requires the surroundings untouched. */
	expect_guards(&canvas, "spec 3: outside untouched");
	canvas_release(&canvas);
	stream_release(&stream);
	stream_release(&residual);
	stream_release(&glyph);
	rdp_clear_free(clear);
}

/* Rows 1, 2, 6, 7 and 8: the header, the layer lengths, and the bitmap size. */
static void
test_header_rules(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream residual;
	uint8_t one;
	uint32_t pixel;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&residual, 0, sizeof(residual));
	clear = rdp_clear_new();
	expect_true(clear != NULL, "header: context");

	/* Row 1: unknown flag bits, and a stream too short for the two header bytes. */
	put_u8(&stream, 0x08U);
	put_u8(&stream, 0U);
	expect_refused(&stream, 4U, 4U, "row 1: flag 0x08");
	stream.len = 0U;
	put_u8(&stream, 0x80U);
	put_u8(&stream, 0U);
	expect_refused(&stream, 4U, 4U, "row 1: flag 0x80");
	stream.len = 0U;
	put_u8(&stream, 0U);
	expect_refused(&stream, 4U, 4U, "row 1: one byte");

	/* Row 6: the header alone changes nothing, with or without a reset. */
	stream.len = 0U;
	put_u8(&stream, 0x04U);
	put_u8(&stream, 0x7fU);
	canvas_make(&canvas, 4U, 4U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "row 6: reset only");
	expect_pixel(&canvas, 3U, 3U, MADE_BACKGROUND, "row 6: nothing written");
	canvas_release(&canvas);

	/* Row 7: the three lengths must add up to the remaining bytes. */
	put_run(&residual, 0U, 16U);
	stream_build(&stream, 0U, &residual, NULL, NULL);
	put_u8(&stream, 0U);
	expect_refused(&stream, 4U, 4U, "row 7: one byte too many");
	stream_build(&stream, 0U, &residual, NULL, NULL);
	stream.len--;
	expect_refused(&stream, 4U, 4U, "row 7: one byte short");
	stream_build(&stream, 0U, &residual, NULL, NULL);
	stream.len = 9U;
	expect_refused(&stream, 4U, 4U, "row 7: lengths cut off");

	/* A sum that only wraps around 32 bits is not accepted. */
	stream.len = 0U;
	put_u8(&stream, 0U);
	put_u8(&stream, 0U);
	put_u32(&stream, 0xffffffffU);
	put_u32(&stream, 1U);
	put_u32(&stream, 0U);
	expect_refused(&stream, 4U, 4U, "row 7: lengths wrap");

	/* The size of the bitmap is limited, and the stride covers the width. */
	one = 0U;
	pixel = 0U;
	error = rdp_clear_decode(clear, &one, 1U, 0U, 1U, &pixel, 1U);
	expect_int(error, RDP_ERR_PROTO, "size: width 0");
	error = rdp_clear_decode(clear, &one, 1U, 1U, 0U, &pixel, 1U);
	expect_int(error, RDP_ERR_PROTO, "size: height 0");
	error = rdp_clear_decode(clear, &one, 1U, 8193U, 1U, &pixel, 8193U);
	expect_int(error, RDP_ERR_PROTO, "size: width 8193");
	error = rdp_clear_decode(clear, &one, 1U, 1U, 8193U, &pixel, 1U);
	expect_int(error, RDP_ERR_PROTO, "size: height 8193");
	stream.len = 0U;
	put_u8(&stream, 0U);
	put_u8(&stream, 0U);
	error = rdp_clear_decode(clear, stream.data, stream.len, 2U, 1U, &pixel, 1U);
	expect_int(error, RDP_ERR_PROTO, "size: stride below width");

	/* Releases everything. */
	stream_release(&stream);
	stream_release(&residual);
	rdp_clear_free(clear);
}

/* Rows 3, 4, 5 and 9: the glyph index, storing, and hits. */
static void
test_glyph_rules(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream residual;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&residual, 0, sizeof(residual));

	/* Row 3: a glyph index out of range, and a glyph bitmap over 1024 pixels. */
	put_u8(&stream, 0x01U);
	put_u8(&stream, 0U);
	put_u16(&stream, 4000U);
	expect_refused(&stream, 4U, 4U, "row 3: index 4000");
	stream.len = 0U;
	put_u8(&stream, 0x01U);
	put_u8(&stream, 0U);
	put_u16(&stream, 0U);
	expect_refused(&stream, 41U, 25U, "row 3: 1025 pixels");
	stream.len = 3U;
	expect_refused(&stream, 4U, 4U, "row 3: index cut off");

	/* Row 4: a hit without an index. */
	stream.len = 0U;
	put_u8(&stream, 0x02U);
	put_u8(&stream, 0U);
	expect_refused(&stream, 4U, 4U, "row 4: hit without index");

	/* Row 5: a hit of an empty slot. */
	stream.len = 0U;
	put_u8(&stream, 0x03U);
	put_u8(&stream, 0U);
	put_u16(&stream, 3999U);
	expect_refused(&stream, 4U, 4U, "row 5: empty slot");

	/* Row 9: the last slot takes a 1024 pixel glyph. */
	clear = rdp_clear_new();
	expect_true(clear != NULL, "glyph: context");
	put_run(&residual, 0x112233U, 1024U);
	stream.len = 0U;
	put_u8(&stream, 0x01U);
	put_u8(&stream, 0U);
	put_u16(&stream, 3999U);
	put_u32(&stream, (uint32_t)residual.len);
	put_u32(&stream, 0U);
	put_u32(&stream, 0U);
	put_bytes(&stream, residual.data, residual.len);
	canvas_make(&canvas, 32U, 32U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "row 9: 1024 pixel glyph");
	canvas_release(&canvas);

	/* Row 5: a hit of fewer pixels takes the first ones, of more is refused. */
	stream.len = 4U;
	stream.data[0] = 0x03U;
	canvas_make(&canvas, 5U, 3U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "row 5: smaller hit");
	expect_pixel(&canvas, 4U, 2U, 0xff112233U, "row 5: smaller hit pixels");
	expect_guards(&canvas, "row 5: smaller hit outside untouched");
	canvas_release(&canvas);
	canvas_make(&canvas, 33U, 32U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_ERR_PROTO, "row 5: stored fewer pixels");
	canvas_release(&canvas);

	/* Row 5: data after a hit. */
	put_u8(&stream, 0U);
	canvas_make(&canvas, 4U, 4U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_ERR_PROTO, "row 5: data after hit");
	canvas_release(&canvas);

	/* Row 9: a new picture replaces the slot with one of another size. */
	residual.len = 0U;
	put_run(&residual, 0x445566U, 4U);
	stream.len = 0U;
	put_u8(&stream, 0x01U);
	put_u8(&stream, 0U);
	put_u16(&stream, 3999U);
	put_u32(&stream, (uint32_t)residual.len);
	put_u32(&stream, 0U);
	put_u32(&stream, 0U);
	put_bytes(&stream, residual.data, residual.len);
	canvas_make(&canvas, 2U, 2U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "row 9: replaced");
	canvas_release(&canvas);
	stream.len = 4U;
	stream.data[0] = 0x03U;
	canvas_make(&canvas, 5U, 1U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_ERR_PROTO, "row 9: old pixels are gone");
	canvas_release(&canvas);
	canvas_make(&canvas, 4U, 1U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "row 9: new picture");
	expect_pixel(&canvas, 3U, 0U, 0xff445566U, "row 9: new pixels");
	canvas_release(&canvas);

	/* Releases everything. */
	rdp_clear_free(clear);
	stream_release(&stream);
	stream_release(&residual);
}

/* The residual layer: run lengths and the exact pixel total. */
static void
test_residual_rules(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream residual;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&residual, 0, sizeof(residual));

	/* Too many and too few pixels. */
	put_run(&residual, 1U, 17U);
	stream_build(&stream, 0U, &residual, NULL, NULL);
	expect_refused(&stream, 4U, 4U, "residual: too many");
	residual.len = 0U;
	put_run(&residual, 1U, 15U);
	stream_build(&stream, 0U, &residual, NULL, NULL);
	expect_refused(&stream, 4U, 4U, "residual: too few");

	/* A long run of the largest length form, and a run of zero. */
	residual.len = 0U;
	put_run(&residual, 2U, 0U);
	put_color(&residual, 0x0000ffU);
	put_u8(&residual, 255U);
	put_u16(&residual, 65535U);
	put_u32(&residual, 16U);
	clear = rdp_clear_new();
	expect_true(clear != NULL, "residual: context");
	stream_build(&stream, 0U, &residual, NULL, NULL);
	canvas_make(&canvas, 4U, 4U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "residual: zero run and long form");
	expect_pixel(&canvas, 3U, 3U, 0xff0000ffU, "residual: long form pixels");
	expect_guards(&canvas, "residual: outside untouched");
	canvas_release(&canvas);
	rdp_clear_free(clear);

	/* A length that would wrap the pixel count is refused. */
	residual.len = 0U;
	put_run(&residual, 1U, 8U);
	put_color(&residual, 1U);
	put_u8(&residual, 255U);
	put_u16(&residual, 65535U);
	put_u32(&residual, 0xffffffffU);
	stream_build(&stream, 0U, &residual, NULL, NULL);
	expect_refused(&stream, 4U, 4U, "residual: huge run");

	/* A run cut off inside its color or its length. */
	residual.len = 0U;
	put_u8(&residual, 1U);
	put_u8(&residual, 2U);
	stream_build(&stream, 0U, &residual, NULL, NULL);
	expect_refused(&stream, 4U, 4U, "residual: color cut off");
	put_u8(&residual, 3U);
	put_u8(&residual, 255U);
	put_u8(&residual, 1U);
	stream_build(&stream, 0U, &residual, NULL, NULL);
	expect_refused(&stream, 4U, 4U, "residual: length cut off");

	/* Releases everything. */
	stream_release(&stream);
	stream_release(&residual);
}

/* The bands layer: the band geometry and the V-bar headers. */
static void
test_band_rules(
	void)
{
	static const uint32_t bad[][4] = {
		{ 0U, 4U, 0U, 3U },
		{ 3U, 2U, 0U, 3U },
		{ 0U, 3U, 0U, 4U },
		{ 0U, 3U, 2U, 1U }
	};
	static const char *bad_name[] = {
		"band: xEnd outside",
		"band: xStart after xEnd",
		"band: yEnd outside",
		"band: yStart after yEnd"
	};
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream bands;
	size_t i;
	uint32_t y;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&bands, 0, sizeof(bands));

	/* Each edge outside its range. */
	for (i = 0U; i < sizeof(bad) / sizeof(bad[0]); i++) {
		bands.len = 0U;
		put_band(&bands, bad[i][0], bad[i][1], bad[i][2], bad[i][3], 0U);
		stream_build(&stream, 0U, NULL, &bands, NULL);
		expect_refused(&stream, 4U, 4U, bad_name[i]);
	}

	/* A band of 53 rows. */
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 52U, 0U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	expect_refused(&stream, 4U, 60U, "band: height 53");

	/* A short miss whose ends are out of order or below the band. */
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 3U, 0U);
	put_u16(&bands, 2U | (1U << 8));
	stream_build(&stream, 0U, NULL, &bands, NULL);
	expect_refused(&stream, 4U, 4U, "band: yOn above yOff");
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 3U, 0U);
	put_u16(&bands, 5U << 8);
	for (i = 0U; i < 5U; i++)
		put_color(&bands, 0U);

	/* Refuses an offset below the band. */
	stream_build(&stream, 0U, NULL, &bands, NULL);
	expect_refused(&stream, 4U, 4U, "band: yOff below the band");

	/* A short hit of an empty slot whose yOn is below the band. */
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 3U, 0U);
	put_u16(&bands, 0x4000U);
	put_u8(&bands, 5U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	expect_refused(&stream, 4U, 4U, "band: yOn of an empty short below the band");

	/* Fewer V-bars than columns, and pixels cut off. */
	bands.len = 0U;
	put_band(&bands, 0U, 1U, 0U, 3U, 0U);
	put_u16(&bands, 0U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	expect_refused(&stream, 4U, 4U, "band: a column is missing");
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 3U, 0U);
	put_u16(&bands, 2U << 8);
	put_color(&bands, 0U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	expect_refused(&stream, 4U, 4U, "band: pixels cut off");

	/* A short of two pixels stored once, then used too low by a hit. */
	clear = rdp_clear_new();
	expect_true(clear != NULL, "band: context");
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 3U, 0x000009U);
	put_u16(&bands, 1U | (3U << 8));
	put_color(&bands, 0x000001U);
	put_color(&bands, 0x000002U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 4U, 4U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "band: miss");
	expect_pixel(&canvas, 0U, 0U, 0xff000009U, "band: miss background above");
	expect_pixel(&canvas, 0U, 1U, 0xff000001U, "band: miss first pixel");
	expect_pixel(&canvas, 0U, 2U, 0xff000002U, "band: miss second pixel");
	expect_pixel(&canvas, 0U, 3U, 0xff000009U, "band: miss background below");
	expect_pixel(&canvas, 1U, 0U, MADE_BACKGROUND, "row 8: outside the band stays");
	canvas_release(&canvas);
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 3U, 0x000009U);
	put_u16(&bands, 0x4000U);
	put_u8(&bands, 3U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 4U, 4U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_ERR_PROTO, "band: short hit does not fit");
	canvas_release(&canvas);

	/* A V-bar hit of another height copies the shorter part over the background. */
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 5U, 0x000007U);
	put_u16(&bands, 0x8000U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 4U, 6U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "band: taller hit");
	expect_pixel(&canvas, 0U, 1U, 0xff000001U, "band: taller hit keeps the stored pixels");
	for (y = 4U; y < 6U; y++)
		expect_pixel(&canvas, 0U, y, 0xff000007U, "band: taller hit fills the rest");

	/* Releases the picture and builds the next band. */
	canvas_release(&canvas);
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 1U, 0x000007U);
	put_u16(&bands, 0x8000U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 4U, 4U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "band: lower hit");
	expect_pixel(&canvas, 0U, 1U, 0xff000001U, "band: lower hit pixels");
	expect_pixel(&canvas, 0U, 2U, MADE_BACKGROUND, "band: lower hit stops at the band");
	canvas_release(&canvas);

	/* Releases everything. */
	rdp_clear_free(clear);
	stream_release(&stream);
	stream_release(&bands);
}

/* The subcodec layer: the rectangle, the data length, and the raw codec. */
static void
test_subcodec_rules(
	void)
{
	static const uint32_t bad[][4] = {
		{ 2U, 0U, 3U, 1U },
		{ 0U, 3U, 1U, 2U },
		{ 0U, 0U, 0U, 1U },
		{ 0U, 0U, 1U, 0U },
		{ 4U, 0U, 1U, 1U },
		{ 65535U, 0U, 65535U, 1U }
	};
	static const char *bad_name[] = {
		"subcodec: right of the bitmap",
		"subcodec: below the bitmap",
		"subcodec: width 0",
		"subcodec: height 0",
		"subcodec: x at the edge",
		"subcodec: x and width large"
	};
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream subcodecs;
	uint8_t pixels[64];
	size_t i;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&subcodecs, 0, sizeof(subcodecs));
	for (i = 0U; i < sizeof(pixels); i++)
		pixels[i] = (uint8_t)(i + 1U);

	/* Each rectangle outside the bitmap, or empty. */
	for (i = 0U; i < sizeof(bad) / sizeof(bad[0]); i++) {
		subcodecs.len = 0U;
		put_subcodec(&subcodecs, bad[i][0], bad[i][1], bad[i][2], bad[i][3], 0U, pixels, 9U);
		stream_build(&stream, 0U, NULL, NULL, &subcodecs);
		expect_refused(&stream, 4U, 4U, bad_name[i]);
	}

	/* A raw length other than three bytes a pixel, and an unknown codec. */
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 2U, 2U, 0U, pixels, 11U);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "subcodec: raw too short");
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 2U, 2U, 0U, pixels, 13U);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "subcodec: raw too long");
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 1U, 1U, 3U, pixels, 3U);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "subcodec: id 3");

	/* A data length beyond the layer. */
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 1U, 1U, 0U, pixels, 3U);
	subcodecs.data[8] = 4U;
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "subcodec: length beyond the data");
	subcodecs.data[11] = 0xffU;
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "subcodec: length huge");
	subcodecs.len = 12U;
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "subcodec: header cut off");

	/* Raw pixels land at their rectangle. */
	clear = rdp_clear_new();
	expect_true(clear != NULL, "subcodec: context");
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 2U, 1U, 2U, 2U, 0U, pixels, 12U);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	canvas_make(&canvas, 4U, 4U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "subcodec: raw");
	expect_pixel(&canvas, 2U, 1U, 0xff030201U, "subcodec: raw first");
	expect_pixel(&canvas, 3U, 2U, 0xff0c0b0aU, "subcodec: raw last");
	expect_pixel(&canvas, 1U, 1U, MADE_BACKGROUND, "subcodec: raw keeps the outside");
	expect_guards(&canvas, "subcodec: outside untouched");
	canvas_release(&canvas);
	rdp_clear_free(clear);

	/* Releases the streams. */
	stream_release(&stream);
	stream_release(&subcodecs);
}

/* The NSCodec subcodec gives what the NSCodec decoder gives. */
static void
test_nsc_subcodec(
	void)
{
	static const uint8_t nsc[] = {
		4U, 0U, 0U, 0U,
		4U, 0U, 0U, 0U,
		4U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U,
		1U, 0U, 0xAAU, 0x55U,
		100U, 128U, 200U, 10U,
		20U, 0xECU, 0U, 100U,
		10U, 0xF6U, 30U, 50U
	};
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream subcodecs;
	uint32_t want[4];
	uint32_t x;
	uint32_t y;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&subcodecs, 0, sizeof(subcodecs));

	/* The expected pixels come from the NSCodec decoder itself. */
	error = rdp_nsc_decode(nsc, sizeof(nsc), 2U, 2U, want, 2U);
	expect_int(error, RDP_OK, "nsc: direct decode");

	/* The same stream placed at (1,1) of a 4x4 bitmap. */
	put_subcodec(&subcodecs, 1U, 1U, 2U, 2U, 1U, nsc, sizeof(nsc));
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	clear = rdp_clear_new();
	expect_true(clear != NULL, "nsc: context");
	canvas_make(&canvas, 4U, 4U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "nsc: decodes");
	for (y = 0U; y < 2U; y++) {
		for (x = 0U; x < 2U; x++)
			expect_pixel(&canvas, x + 1U, y + 1U, want[y * 2U + x], "nsc: pixels");
	}

	/* Requires the surroundings untouched. */
	expect_pixel(&canvas, 0U, 0U, MADE_BACKGROUND, "nsc: outside stays");
	expect_guards(&canvas, "nsc: outside untouched");
	canvas_release(&canvas);

	/* A broken NSCodec stream is the NSCodec decoder's error. */
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 2U, 2U, 1U, nsc, sizeof(nsc) - 1U);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "nsc: broken stream");

	/* Releases everything. */
	rdp_clear_free(clear);
	stream_release(&stream);
	stream_release(&subcodecs);
}

/* The RLEX subcodec: the palette and the segments. */
static void
test_rlex_rules(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream subcodecs;
	struct stream rlex;
	uint32_t i;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&subcodecs, 0, sizeof(subcodecs));
	memset(&rlex, 0, sizeof(rlex));

	/* An empty and an oversized palette. */
	put_u8(&rlex, 0U);
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: no colors");
	rlex.len = 0U;
	put_u8(&rlex, 128U);
	for (i = 0U; i < 128U; i++)
		put_color(&rlex, i);

	/* Builds the run-length subcodec. */
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: 128 colors");

	/* A palette cut off. */
	rlex.len = 0U;
	put_u8(&rlex, 2U);
	put_color(&rlex, 1U);
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: palette cut off");

	/* Two colors: one bit of stop, the rest is depth; a depth of 1 at stop 0 starts below 0. */
	rlex.len = 0U;
	put_u8(&rlex, 2U);
	put_color(&rlex, 1U);
	put_color(&rlex, 2U);
	put_u8(&rlex, 0x02U);
	put_u8(&rlex, 3U);
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: start below 0");

	/* One color: the whole byte is depth, so only 0 is valid. */
	rlex.len = 0U;
	put_u8(&rlex, 1U);
	put_color(&rlex, 1U);
	put_u8(&rlex, 0x01U);
	put_u8(&rlex, 3U);
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: depth with one color");

	/* A stop index at the palette size. */
	rlex.len = 0U;
	put_u8(&rlex, 3U);
	put_color(&rlex, 1U);
	put_color(&rlex, 2U);
	put_color(&rlex, 3U);
	put_u8(&rlex, 0x03U);
	put_u8(&rlex, 3U);
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: stop outside the palette");

	/* Too many and too few pixels. */
	rlex.len = 0U;
	put_u8(&rlex, 1U);
	put_color(&rlex, 1U);
	put_u8(&rlex, 0x00U);
	put_u8(&rlex, 4U);
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: too many");
	rlex.len = 0U;
	put_u8(&rlex, 1U);
	put_color(&rlex, 1U);
	put_u8(&rlex, 0x00U);
	put_u8(&rlex, 2U);
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: too few");
	rlex.len = 0U;
	put_u8(&rlex, 1U);
	put_color(&rlex, 1U);
	put_u8(&rlex, 0x00U);
	put_u8(&rlex, 255U);
	put_u16(&rlex, 65535U);
	put_u32(&rlex, 0xffffffffU);
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: huge run");

	/* A segment without its length. */
	rlex.len = 0U;
	put_u8(&rlex, 1U);
	put_color(&rlex, 1U);
	put_u8(&rlex, 0x00U);
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 0U, 0U, 4U, 1U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	expect_refused(&stream, 4U, 4U, "rlex: run cut off");

	/* A run of zero with a suite across two rows of a 2x2 rectangle. */
	rlex.len = 0U;
	put_u8(&rlex, 4U);
	put_color(&rlex, 0x000001U);
	put_color(&rlex, 0x000002U);
	put_color(&rlex, 0x000003U);
	put_color(&rlex, 0x000004U);
	put_u8(&rlex, 3U | (3U << 2));
	put_u8(&rlex, 0U);
	subcodecs.len = 0U;
	put_subcodec(&subcodecs, 1U, 1U, 2U, 2U, 2U, rlex.data, rlex.len);
	stream_build(&stream, 0U, NULL, NULL, &subcodecs);
	clear = rdp_clear_new();
	expect_true(clear != NULL, "rlex: context");
	canvas_make(&canvas, 4U, 4U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "rlex: suite");
	expect_pixel(&canvas, 1U, 1U, 0xff000001U, "rlex: suite first");
	expect_pixel(&canvas, 2U, 1U, 0xff000002U, "rlex: suite second");
	expect_pixel(&canvas, 1U, 2U, 0xff000003U, "rlex: suite third");
	expect_pixel(&canvas, 2U, 2U, 0xff000004U, "rlex: suite last");
	expect_pixel(&canvas, 3U, 1U, MADE_BACKGROUND, "rlex: stays in the rectangle");
	expect_guards(&canvas, "rlex: outside untouched");
	canvas_release(&canvas);
	rdp_clear_free(clear);

	/* Releases the streams. */
	stream_release(&stream);
	stream_release(&subcodecs);
	stream_release(&rlex);
}

/* The limit of pixels one call writes: width*height*4 + 2^20. */
static void
test_budget(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream bands;
	uint32_t i;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&bands, 0, sizeof(bands));
	clear = rdp_clear_new();
	expect_true(clear != NULL, "budget: context");

	/* A 1x52 bitmap may take 1048784 pixels: 20168 bands of 52 fit. */
	for (i = 0U; i < 20168U; i++) {
		put_band(&bands, 0U, 0U, 0U, 51U, 0x000005U);
		put_u16(&bands, 0x8000U);
	}

	/* Builds the stream over the band. */
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 1U, 52U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "budget: inside the limit");
	expect_guards(&canvas, "budget: outside untouched");
	canvas_release(&canvas);

	/* One band more passes the limit. */
	put_band(&bands, 0U, 0U, 0U, 51U, 0x000005U);
	put_u16(&bands, 0x8000U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	expect_refused(&stream, 1U, 52U, "budget: over the limit");

	/* Releases everything. */
	rdp_clear_free(clear);
	stream_release(&stream);
	stream_release(&bands);
}

/* The V-bar storage wraps at 32768, and a reset moves only the write positions. */
static void
test_vbar_wrap(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream bands;
	uint32_t n;
	uint32_t x;
	uint32_t count;
	uint32_t index;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&bands, 0, sizeof(bands));
	clear = rdp_clear_new();
	expect_true(clear != NULL, "wrap: context");

	/* Stores 32769 V-bars of one pixel whose color is their ordinal number. */
	n = 0U;
	while (n < 32769U) {
		count = 32769U - n;
		if (count > 8192U)
			count = 8192U;

		/* Adds a band of that many columns. */
		put_band(&bands, 0U, count - 1U, 0U, 0U, 0U);
		for (x = 0U; x < count; x++) {
			put_u16(&bands, 1U << 8);
			put_color(&bands, n);
			n++;
		}
	}

	/* Builds the stream over the bands. */
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 8192U, 1U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "wrap: stored");
	canvas_release(&canvas);

	/* Slot 0 took the newest V-bar, slot 1 and the last keep theirs. */
	bands.len = 0U;
	put_band(&bands, 0U, 2U, 0U, 0U, 0x123456U);
	put_u16(&bands, 0x8000U | 0U);
	put_u16(&bands, 0x8000U | 1U);
	put_u16(&bands, 0x8000U | 32767U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 3U, 1U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "wrap: hits");
	expect_pixel(&canvas, 0U, 0U, 0xff000000U | 32768U, "wrap: V-bar 0 is new");
	expect_pixel(&canvas, 1U, 0U, 0xff000001U, "wrap: V-bar 1 is old");
	expect_pixel(&canvas, 2U, 0U, 0xff000000U | 32767U, "wrap: last V-bar");
	canvas_release(&canvas);

	/* A reset moves the write position back to 0 and keeps the stored pixels. */
	bands.len = 0U;
	put_band(&bands, 0U, 0U, 0U, 0U, 0U);
	put_u16(&bands, 1U << 8);
	put_color(&bands, 0xabcdefU);
	stream_build(&stream, 0x04U, NULL, &bands, NULL);
	canvas_make(&canvas, 3U, 1U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "wrap: miss after reset");
	canvas_release(&canvas);
	bands.len = 0U;
	put_band(&bands, 0U, 1U, 0U, 0U, 0U);
	put_u16(&bands, 0x8000U | 0U);
	put_u16(&bands, 0x8000U | 1U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 3U, 1U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "reset: hits");
	expect_pixel(&canvas, 0U, 0U, 0xffabcdefU, "reset: V-bar 0 written again");
	expect_pixel(&canvas, 1U, 0U, 0xff000001U, "reset: V-bar 1 kept");
	canvas_release(&canvas);

	/* The short storage wrapped twice and was reset too. */
	for (index = 0U; index < 2U; index++) {
		bands.len = 0U;
		put_band(&bands, 0U, 0U, 0U, 0U, 0U);
		put_u16(&bands, 0x4000U | index);
		put_u8(&bands, 0U);
		stream_build(&stream, 0U, NULL, &bands, NULL);
		canvas_make(&canvas, 1U, 1U, MADE_BACKGROUND);
		error = decode_stream(clear, &stream, &canvas);
		expect_int(error, RDP_OK, "reset: short hit");
		if (index == 0U)
			expect_pixel(&canvas, 0U, 0U, 0xffabcdefU, "reset: short 0 written again");
		else
			expect_pixel(&canvas, 0U, 0U, 0xff000000U | 16385U, "reset: short 1 kept");

		/* Releases the picture. */
		canvas_release(&canvas);
	}

	/* Releases everything. */
	rdp_clear_free(clear);
	stream_release(&stream);
	stream_release(&bands);
}

/* The short V-bar storage wraps at 16384. */
static void
test_short_wrap(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	struct stream bands;
	uint32_t n;
	uint32_t x;
	uint32_t count;
	int error;

	/* Starts with empty streams and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	memset(&bands, 0, sizeof(bands));
	clear = rdp_clear_new();
	expect_true(clear != NULL, "short wrap: context");

	/* Stores 16385 short V-bars of one pixel whose color is their ordinal number. */
	n = 0U;
	while (n < 16385U) {
		count = 16385U - n;
		if (count > 8192U)
			count = 8192U;

		/* Adds a band of that many columns. */
		put_band(&bands, 0U, count - 1U, 0U, 0U, 0U);
		for (x = 0U; x < count; x++) {
			put_u16(&bands, 1U << 8);
			put_color(&bands, n);
			n++;
		}
	}

	/* Builds the stream over the bands. */
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 8192U, 1U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "short wrap: stored");
	canvas_release(&canvas);

	/* Slot 0 took the newest short V-bar; slot 1 keeps the second one. */
	bands.len = 0U;
	put_band(&bands, 0U, 1U, 0U, 0U, 0U);
	put_u16(&bands, 0x4000U | 0U);
	put_u8(&bands, 0U);
	put_u16(&bands, 0x4000U | 1U);
	put_u8(&bands, 0U);
	stream_build(&stream, 0U, NULL, &bands, NULL);
	canvas_make(&canvas, 2U, 1U, MADE_BACKGROUND);
	error = decode_stream(clear, &stream, &canvas);
	expect_int(error, RDP_OK, "short wrap: hits");
	expect_pixel(&canvas, 0U, 0U, 0xff000000U | 16384U, "short wrap: slot 0 is new");
	expect_pixel(&canvas, 1U, 0U, 0xff000001U, "short wrap: slot 1 is old");
	canvas_release(&canvas);

	/* Releases everything. */
	rdp_clear_free(clear);
	stream_release(&stream);
	stream_release(&bands);
}

/* Every made stream cut at every length. */
static void
test_truncations(
	void)
{
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	size_t i;
	size_t len;
	uint32_t x;
	uint32_t y;
	int changed;
	int error;

	/* Starts with an empty stream and a new decoder. */
	memset(&stream, 0, sizeof(stream));
	clear = rdp_clear_new();
	expect_true(clear != NULL, "truncation: context");

	/* Cuts each stream, then decodes it whole for the streams that follow. */
	for (i = 0U; i < sizeof(clear_made) / sizeof(clear_made[0]); i++) {
		for (len = 0U; len < clear_made[i].len; len++) {
			stream.len = 0U;
			put_bytes(&stream, clear_made[i].data, len);
			canvas_make(&canvas, clear_made[i].width, clear_made[i].height, MADE_BACKGROUND);
			error = decode_stream(clear, &stream, &canvas);

			/* A cut stream is refused, or has nothing left to draw. */
			changed = 0;
			for (y = 0U; y < canvas.height; y++) {
				for (x = 0U; x < canvas.width; x++) {
					if (canvas.pixels[y * canvas.stride + x] != MADE_BACKGROUND)
						changed = 1;
				}
			}

			/* A cut stream that is accepted must have drawn nothing. */
			if (error == RDP_OK)
				expect_true(changed == 0, "truncation: accepted but drew");

			/* Requires the surroundings untouched. */
			expect_guards(&canvas, "truncation: outside untouched");
			canvas_release(&canvas);
		}

		/* Decodes the whole stream as well. */
		stream.len = 0U;
		put_bytes(&stream, clear_made[i].data, clear_made[i].len);
		canvas_make(&canvas, clear_made[i].width, clear_made[i].height, MADE_BACKGROUND);
		(void)decode_stream(clear, &stream, &canvas);
		canvas_release(&canvas);
	}

	/* Releases everything. */
	rdp_clear_free(clear);
	stream_release(&stream);
}

/* Mutations of one to four bytes of the made streams and the examples. */
static void
test_fuzz(
	void)
{
	struct rdp_clear *kept;
	struct rdp_clear *clear;
	struct canvas canvas;
	struct stream stream;
	const uint8_t *seed;
	size_t seed_len;
	uint32_t width;
	uint32_t height;
	uint32_t pick;
	uint32_t round;
	uint32_t changes;
	uint32_t k;

	/* Starts with one decoder that lives through every round. */
	memset(&stream, 0, sizeof(stream));
	kept = rdp_clear_new();
	clear = NULL;
	expect_true(kept != NULL, "fuzz: context");

	/* Runs the rounds of random changes. */
	for (round = 0U; round < FUZZ_ITERS; round++) {
		/* A new context every hundred rounds, next to one that lives on. */
		if (round % 100U == 0U) {
			rdp_clear_free(clear);
			clear = rdp_clear_new();
			expect_true(clear != NULL, "fuzz: context");
		}

		/* Picks a made stream or a specification example. */
		pick = prng_below(12U);
		if (pick < 8U) {
			seed = clear_made[pick].data;
			seed_len = clear_made[pick].len;
			width = clear_made[pick].width;
			height = clear_made[pick].height;
		} else if (pick == 8U) {
			seed = clear_spec_1;
			seed_len = sizeof(clear_spec_1);
			width = 8U;
			height = 9U;
		} else if (pick == 9U) {
			seed = clear_spec_2;
			seed_len = sizeof(clear_spec_2);
			width = 78U;
			height = 17U;
		} else if (pick == 10U) {
			seed = clear_spec_3;
			seed_len = sizeof(clear_spec_3);
			width = 64U;
			height = 24U;
		} else {
			seed = clear_spec_4;
			seed_len = sizeof(clear_spec_4);
			width = 7U;
			height = 15U;
		}

		/* Changes one to four of its bytes. */
		stream.len = 0U;
		put_bytes(&stream, seed, seed_len);
		changes = 1U + prng_below(4U);
		for (k = 0U; k < changes; k++)
			stream.data[prng_below((uint32_t)stream.len)] = (uint8_t)prng_below(256U);

		/* Decodes over the long-lived context or the recent one. */
		canvas_make(&canvas, width, height, MADE_BACKGROUND);
		if ((round & 1U) != 0U)
			(void)decode_stream(kept, &stream, &canvas);
		else
			(void)decode_stream(clear, &stream, &canvas);

		/* Requires the surroundings untouched. */
		expect_guards(&canvas, "fuzz: outside untouched");
		canvas_release(&canvas);
	}

	/* Releases everything. */
	rdp_clear_free(kept);
	rdp_clear_free(clear);
	stream_release(&stream);
}
