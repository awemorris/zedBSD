/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the librdp RemoteFX (MS-RDPRFX) decoder: the example of
 * MS-RDPRFX 4.2.4, two made streams with their pictures, the clipping at the
 * picture's edge, every refusal, every truncation, and random changes, with
 * guards around the destination pixels.
 *
 * The decoder's source is included, so that its static entropy decoder can be
 * called on the tiles of a stream.
 */

#include "userland/desktop/librdp/codec-rfx.c"

#include "tests/librdp-codec-rfx-data.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Guard sentinel written around output pixels and right-hand stride padding. */
#define PIXEL_SENTINEL		0xDEADBEEFU
#define GUARD_PIXELS		16U
#define STRIDE_PAD		5U

/* The size of the made streams' picture. */
#define MADE_WIDTH		150U
#define MADE_HEIGHT		70U

/* The size of the specification example's picture. */
#define SPEC_SIZE		64U

/* Fuzzing iteration count and fixed PRNG seed. */
#define FUZZ_ITERS		50000U
#define FUZZ_SEED		0x5EED2026U

/* The fuzzed picture cuts two tiles at its right and bottom edges, to keep the run short. */
#define FUZZ_WIDTH		100U
#define FUZZ_HEIGHT		40U

/* Offsets in the made streams of the blocks and fields the error cases change. */
#define AT_SYNC_MAGIC		6U
#define AT_SYNC_VERSION		10U
#define AT_SYNC_LEN		2U
#define AT_CONTEXT_CODEC	40U
#define AT_REGION		61U
#define AT_REGION_RECTS		70U
#define AT_TILESET		100U
#define AT_TILESET_LEN		102U
#define AT_SUBTYPE		108U
#define AT_PROPERTIES		112U
#define AT_TILE_SIZE		115U
#define AT_NUM_TILES		116U
#define AT_DATA_SIZE		118U
#define AT_QUANTS		122U
#define AT_TILE			132U
#define AT_TILE_LEN		134U
#define AT_TILE_QUANT		138U
#define AT_TILE_YLEN		145U

/*
 * Pixel canvas surrounded by leading, right-margin, and trailing sentinels.
 */
struct guarded_canvas {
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

static void check(int condition, const char *label);
static uint32_t prng_next(void);
static int canvas_init(struct guarded_canvas *c, uint32_t width, uint32_t height, size_t pad);
static void canvas_free(struct guarded_canvas *c);
static int canvas_check_guards(const struct guarded_canvas *c, const char *label);
static void canvas_fill_made(struct guarded_canvas *c);
static void canvas_fill_value(struct guarded_canvas *c, uint32_t value);
static int decode_exact(struct rdp_rfx *rfx, const uint8_t *data, size_t len, struct guarded_canvas *c);
static uint32_t channel_diff(uint32_t a, uint32_t b, unsigned *count);
static void test_entropy_variants(void);
static void test_spec_example(struct rdp_rfx *rfx);
static void test_made_streams(struct rdp_rfx *rfx);
static void compare_made(struct rdp_rfx *rfx, const uint8_t *data, size_t len, uint32_t width, uint32_t height, const char *label);
static void test_without_region(struct rdp_rfx *rfx);
static void test_pixel_budget(struct rdp_rfx *rfx);
static int decode_rects(struct rdp_rfx *rfx, unsigned count, const uint16_t (*rects)[4], unsigned repeat);
static void test_refusals(struct rdp_rfx *rfx);
static void expect_change(struct rdp_rfx *rfx, size_t at, const uint8_t *bytes, size_t count, uint32_t width, uint32_t height, const char *label);
static void test_truncations(struct rdp_rfx *rfx, const uint8_t *data, size_t len, const char *label);
static void test_fuzz(struct rdp_rfx *rfx);

/*
 * Executes every RemoteFX test group and reports the summary line.
 */
int
main(
	void)
{
	struct rdp_rfx *rfx;

	/* Allocates the one decoder that every test group reuses. */
	rfx = rdp_rfx_new();
	if (rfx == NULL) {
		printf("librdp-codec-rfx: FAIL (no memory)\n");
		return 1;
	}

	/* Runs the coefficients, pictures, refusals, truncations, and random changes. */
	test_entropy_variants();
	test_spec_example(rfx);
	test_made_streams(rfx);
	test_without_region(rfx);
	test_pixel_budget(rfx);
	test_refusals(rfx);
	test_truncations(rfx, rfx_made_rlgr1, sizeof(rfx_made_rlgr1), "rlgr1");
	test_truncations(rfx, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), "rlgr3");
	test_fuzz(rfx);

	/* Releases the decoder; releasing a null pointer is also allowed. */
	rdp_rfx_free(rfx);
	rdp_rfx_free(NULL);

	/* Reports a non-zero failure count and exits non-zero when any check failed. */
	if (failures != 0U) {
		printf("librdp-codec-rfx-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed without error. */
	printf("librdp-codec-rfx-host-test: PASS\n");
	return 0;
}

/* Records and prints one failed check. */
static void
check(
	int condition,
	const char *label)
{
	/* Counts a failed check and names it. */
	if (condition == 0) {
		printf("FAIL: %s\n", label);
		failures++;
	}
}

/* Advances the fixed-seed xorshift32 generator. */
static uint32_t
prng_next(
	void)
{
	uint32_t x;

	/* Applies one xorshift32 transition to the generator state. */
	x = prng_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	prng_state = x;

	/* Succeeded: next pseudo-random 32-bit value. */
	return x;
}

/* Allocates a canvas whose every word starts as the guard sentinel. */
static int
canvas_init(
	struct guarded_canvas *c,
	uint32_t width,
	uint32_t height,
	size_t pad)
{
	size_t i;

	/* Lays out leading guards, rows with padding, and trailing guards. */
	c->width = width;
	c->height = height;
	c->stride = (size_t)width + pad;
	c->total = c->stride * (size_t)height + 2U * GUARD_PIXELS;
	c->raw = (uint32_t *)malloc(c->total * sizeof(*c->raw));
	if (c->raw == NULL)
		return -1;

	/* Fills the whole allocation with the sentinel. */
	for (i = 0U; i < c->total; i++)
		c->raw[i] = PIXEL_SENTINEL;

	/* Points the picture past the leading guards. */
	c->pixels = c->raw + GUARD_PIXELS;

	/* Succeeded: the canvas is ready. */
	return 0;
}

/* Releases a canvas. */
static void
canvas_free(
	struct guarded_canvas *c)
{
	/* Frees the backing array. */
	free(c->raw);
	c->raw = NULL;
}

/* Reports whether the guards and the row padding are unchanged. */
static int
canvas_check_guards(
	const struct guarded_canvas *c,
	const char *label)
{
	size_t i;
	size_t x;
	uint32_t y;

	/* Verifies the guard words before and after the rows. */
	for (i = 0U; i < GUARD_PIXELS; i++) {
		if (c->raw[i] != PIXEL_SENTINEL || c->raw[c->total - 1U - i] != PIXEL_SENTINEL) {
			printf("FAIL: %s: guard changed\n", label);
			failures++;
			return -1;
		}
	}

	/* Verifies the padding to the right of every row. */
	for (y = 0U; y < c->height; y++) {
		for (x = c->width; x < c->stride; x++) {
			if (c->pixels[(size_t)y * c->stride + x] != PIXEL_SENTINEL) {
				printf("FAIL: %s: padding changed\n", label);
				failures++;
				return -1;
			}
		}
	}

	/* Succeeded: nothing outside the picture was written. */
	return 0;
}

/* Fills the picture as the made pictures were started: 0xff000000 plus the index in the 150-wide picture. */
static void
canvas_fill_made(
	struct guarded_canvas *c)
{
	uint32_t x;
	uint32_t y;

	/* Writes the starting value of every visible pixel. */
	for (y = 0U; y < c->height; y++) {
		for (x = 0U; x < c->width; x++)
			c->pixels[(size_t)y * c->stride + x] = 0xFF000000U + y * MADE_WIDTH + x;
	}
}

/* Fills the picture with one value. */
static void
canvas_fill_value(
	struct guarded_canvas *c,
	uint32_t value)
{
	uint32_t x;
	uint32_t y;

	/* Writes the value into every visible pixel. */
	for (y = 0U; y < c->height; y++) {
		for (x = 0U; x < c->width; x++)
			c->pixels[(size_t)y * c->stride + x] = value;
	}
}

/* Decodes a copy of exactly len bytes, so that a read past the end is caught. */
static int
decode_exact(
	struct rdp_rfx *rfx,
	const uint8_t *data,
	size_t len,
	struct guarded_canvas *c)
{
	uint8_t *copy;
	int result;

	/* Copies the message into an allocation of its exact size. */
	copy = (uint8_t *)malloc(len == 0U ? 1U : len);
	if (copy == NULL) {
		printf("FAIL: no memory\n");
		failures++;
		return RDP_ERR_NOMEM;
	}

	/* Fills the copy. */
	memcpy(copy, data, len);

	/* Decodes the copy and releases it. */
	result = rdp_rfx_decode(rfx, copy, len, c->width, c->height, c->pixels, c->stride);
	free(copy);

	/* Succeeded: reports the decoder's answer. */
	return result;
}

/* Returns the largest difference of one color component, counting differing components. */
static uint32_t
channel_diff(
	uint32_t a,
	uint32_t b,
	unsigned *count)
{
	uint32_t shift;
	uint32_t ca;
	uint32_t cb;
	uint32_t diff;
	uint32_t largest;

	/* Compares red, green, and blue one at a time. */
	largest = 0U;
	for (shift = 0U; shift <= 16U; shift += 8U) {
		ca = (a >> shift) & 0xFFU;
		cb = (b >> shift) & 0xFFU;
		if (ca > cb) {
			diff = ca - cb;
		} else {
			diff = cb - ca;
		}

		/* Counts a differing component and keeps the largest difference. */
		if (diff != 0U)
			(*count)++;

		/* Keeps the largest difference. */
		if (diff > largest)
			largest = diff;
	}

	/* Succeeded: the largest component difference. */
	return largest;
}

/* The made streams carry the same coefficients, coded in RLGR1 and in RLGR3. */
static void
test_entropy_variants(
	void)
{
	static int32_t one[RFX_VALUES];
	static int32_t three[RFX_VALUES];
	const uint8_t *tile_one;
	const uint8_t *tile_three;
	size_t at_one;
	size_t at_three;
	size_t len_one;
	size_t len_three;
	unsigned component;
	int same;

	/* Decodes Y, Cb, and Cr of each stream's first tile and compares them. */
	tile_one = rfx_made_rlgr1 + AT_TILE;
	tile_three = rfx_made_rlgr3 + AT_TILE;
	at_one = RFX_TILE_HEAD;
	at_three = RFX_TILE_HEAD;
	for (component = 0U; component < 3U; component++) {
		len_one = rfx_u16(tile_one + 13U + 2U * component);
		len_three = rfx_u16(tile_three + 13U + 2U * component);
		rfx_rlgr(tile_one + at_one, len_one, RFX_ENTROPY_RLGR1, one);
		rfx_rlgr(tile_three + at_three, len_three, RFX_ENTROPY_RLGR3, three);
		same = memcmp(one, three, sizeof(one));
		check(same == 0, "rlgr1 and rlgr3 coefficients differ");
		at_one += len_one;
		at_three += len_three;
	}
}

/* Decodes the specification's example and compares within one step per component. */
static void
test_spec_example(
	struct rdp_rfx *rfx)
{
	struct guarded_canvas c;
	uint32_t largest;
	uint32_t diff;
	unsigned count;
	size_t x;
	size_t y;
	int error;
	int result;

	/* Decodes the example tileset into a 64 by 64 picture. */
	error = canvas_init(&c, SPEC_SIZE, SPEC_SIZE, STRIDE_PAD);
	if (error != 0) {
		check(0, "spec: no memory");
		return;
	}

	/* Starts from a black picture. */
	canvas_fill_value(&c, 0U);
	result = decode_exact(rfx, rfx_spec_tileset, sizeof(rfx_spec_tileset), &c);
	check(result == RDP_OK, "spec: decode");

	/* Compares every component with the example picture. */
	largest = 0U;
	count = 0U;
	for (y = 0U; y < SPEC_SIZE; y++) {
		for (x = 0U; x < SPEC_SIZE; x++) {
			diff = channel_diff(c.pixels[y * c.stride + x], rfx_spec_pixels[y * SPEC_SIZE + x], &count);
			if (diff > largest)
				largest = diff;

			/* Every pixel is opaque. */
			check((c.pixels[y * c.stride + x] >> 24) == 0xFFU, "spec: alpha");
		}
	}

	/* Reports the differences and requires none above one. */
	printf("spec example: %u of 12288 components differ, largest %u\n", count, (unsigned)largest);
	check(largest <= 1U, "spec: difference above one");
	canvas_check_guards(&c, "spec");
	canvas_free(&c);
}

/* Decodes a made stream and requires every pixel inside width and height to match. */
static void
compare_made(
	struct rdp_rfx *rfx,
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	const char *label)
{
	struct guarded_canvas c;
	unsigned count;
	uint32_t x;
	uint32_t y;
	int error;
	int result;

	/* Starts the picture as the model did and decodes the stream. */
	error = canvas_init(&c, width, height, STRIDE_PAD);
	if (error != 0) {
		check(0, "made: no memory");
		return;
	}

	/* Starts from the made pattern. */
	canvas_fill_made(&c);
	result = decode_exact(rfx, data, len, &c);
	check(result == RDP_OK, label);

	/* Counts the pixels that differ from the made picture. */
	count = 0U;
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			if (c.pixels[(size_t)y * c.stride + x] != rfx_made_pixels[(size_t)y * MADE_WIDTH + x])
				count++;
		}
	}

	/* Requires an exact match and untouched surroundings. */
	if (count != 0U)
		printf("%s: %u pixels differ\n", label, count);

	/* Requires the surroundings untouched. */
	check(count == 0U, label);
	canvas_check_guards(&c, label);
	canvas_free(&c);
}

/* Decodes both made streams with one decoder, whole and cut at the right. */
static void
test_made_streams(
	struct rdp_rfx *rfx)
{
	/* Decodes the two entropy variants one after the other into the full picture. */
	compare_made(rfx, rfx_made_rlgr1, sizeof(rfx_made_rlgr1), MADE_WIDTH, MADE_HEIGHT, "made rlgr1");
	compare_made(rfx, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), MADE_WIDTH, MADE_HEIGHT, "made rlgr3");

	/* A narrower picture only cuts the right side off. */
	compare_made(rfx, rfx_made_rlgr1, sizeof(rfx_made_rlgr1), 100U, MADE_HEIGHT, "made rlgr1 narrow");
	compare_made(rfx, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), 100U, MADE_HEIGHT, "made rlgr3 narrow");
}

/* Decodes the made stream without its region: the whole picture is the region. */
static void
test_without_region(
	struct rdp_rfx *rfx)
{
	struct guarded_canvas c;
	uint8_t *data;
	size_t len;
	uint32_t x;
	uint32_t y;
	unsigned unwritten;
	unsigned wrong;
	int inside;
	int error;
	int result;

	/* Removes the region block, which lies before the tileset. */
	len = sizeof(rfx_made_rlgr3) - (AT_TILESET - AT_REGION);
	data = (uint8_t *)malloc(len);
	if (data == NULL) {
		check(0, "no region: no memory");
		return;
	}

	/* Takes the blocks before the region and the tileset after it. */
	memcpy(data, rfx_made_rlgr3, AT_REGION);
	memcpy(data + AT_REGION, rfx_made_rlgr3 + AT_TILESET, sizeof(rfx_made_rlgr3) - AT_TILESET);

	/* A 128 by 64 picture is covered by the stream's tiles, so every pixel is written. */
	error = canvas_init(&c, 128U, 64U, STRIDE_PAD);
	if (error == 0) {
		canvas_fill_value(&c, 0U);
		result = decode_exact(rfx, data, len, &c);
		check(result == RDP_OK, "no region: decode");
		unwritten = 0U;
		for (y = 0U; y < c.height; y++) {
			for (x = 0U; x < c.width; x++) {
				if (c.pixels[(size_t)y * c.stride + x] == 0U)
					unwritten++;
			}
		}

		/* No pixel may be left as it started. */
		check(unwritten == 0U, "no region: a pixel was left unwritten");
		canvas_check_guards(&c, "no region");
		canvas_free(&c);
	}

	/* At the made size, exactly the pixels under the three tiles are written. */
	error = canvas_init(&c, MADE_WIDTH, MADE_HEIGHT, STRIDE_PAD);
	if (error == 0) {
		canvas_fill_value(&c, 0U);
		result = decode_exact(rfx, data, len, &c);
		check(result == RDP_OK, "no region: decode at made size");
		wrong = 0U;
		for (y = 0U; y < c.height; y++) {
			for (x = 0U; x < c.width; x++) {
				inside = 0;
				if (x < 128U && y < 64U)
					inside = 1;

				/* The third tile's place. */
				if (x >= 128U && x < 192U && y >= 64U)
					inside = 1;

				/* A pixel is written exactly when a tile covers it. */
				if (inside != (c.pixels[(size_t)y * c.stride + x] != 0U))
					wrong++;
			}
		}

		/* Reports any pixel that differs. */
		check(wrong == 0U, "no region: written pixels differ from the tiles");
		canvas_check_guards(&c, "no region at made size");
		canvas_free(&c);
	}

	/* Frees the cut stream. */
	free(data);
}

/*
 * Decodes the made stream over a made picture with its region replaced by the
 * rectangles (left, top, width, height), the whole list repeated; returns the
 * decoder's answer.
 */
static int
decode_rects(
	struct rdp_rfx *rfx,
	unsigned count,
	const uint16_t (*rects)[4],
	unsigned repeat)
{
	struct guarded_canvas c;
	uint8_t *data;
	uint8_t *at;
	size_t region;
	size_t len;
	unsigned total;
	unsigned i;
	unsigned j;
	int error;
	int result;

	/* Lays out the blocks before the region, the new region, and the tiles. */
	total = count * repeat;
	region = 15U + (size_t)total * 8U;
	len = AT_REGION + region + sizeof(rfx_made_rlgr3) - AT_TILESET;
	data = (uint8_t *)malloc(len);
	if (data == NULL)
		return -100;

	/* The region keeps its type, codec and flags, with its own length. */
	memcpy(data, rfx_made_rlgr3, AT_REGION + 9U);
	at = data + AT_REGION;
	at[2] = (uint8_t)(region & 0xFFU);
	at[3] = (uint8_t)((region >> 8) & 0xFFU);
	at[4] = (uint8_t)((region >> 16) & 0xFFU);
	at[5] = 0U;
	at[9] = (uint8_t)(total & 0xFFU);
	at[10] = (uint8_t)((total >> 8) & 0xFFU);
	at += 11U;
	for (i = 0U; i < total; i++) {
		for (j = 0U; j < 4U; j++) {
			at[j * 2U] = (uint8_t)(rects[i % count][j] & 0xFFU);
			at[j * 2U + 1U] = (uint8_t)(rects[i % count][j] >> 8);
		}

		/* Moves past the rectangle. */
		at += 8U;
	}

	/* The region's type and count of tile sets, then everything after it. */
	memcpy(at, rfx_made_rlgr3 + AT_TILESET - 4U, 4U);
	memcpy(at + 4U, rfx_made_rlgr3 + AT_TILESET, sizeof(rfx_made_rlgr3) - AT_TILESET);

	/* Decodes over a made picture and requires its surroundings untouched. */
	result = -100;
	error = canvas_init(&c, MADE_WIDTH, MADE_HEIGHT, STRIDE_PAD);
	if (error == 0) {
		canvas_fill_made(&c);
		result = decode_exact(rfx, data, len, &c);
		canvas_check_guards(&c, "budget");
		canvas_free(&c);
	}

	/* Frees the stream. */
	free(data);
	return result;
}

/*
 * The pixel budget of one message: four times 150x70 plus 1048576 is 1090576.
 * Each full-picture rectangle writes the made stream's three tiles, 4096 +
 * 4096 + 22 * 6 = 8324 pixels, so 131 of them fit and 132 do not.
 */
static void
test_pixel_budget(
	struct rdp_rfx *rfx)
{
	static const uint16_t full[1][4] = { { 0U, 0U, 150U, 70U } };
	static const uint16_t overlapping[2][4] = { { 0U, 0U, 100U, 50U }, { 50U, 20U, 100U, 50U } };
	int result;

	/* Many full-picture rectangles are refused. */
	result = decode_rects(rfx, 1U, full, 4096U);
	check(result == RDP_ERR_PROTO, "budget: 4096 rectangles");

	/* The limit falls between 131 and 132, and the next call starts over. */
	result = decode_rects(rfx, 1U, full, 131U);
	check(result == RDP_OK, "budget: 131 rectangles");
	result = decode_rects(rfx, 1U, full, 132U);
	check(result == RDP_ERR_PROTO, "budget: 132 rectangles");

	/* Ordinary overlapping rectangles decode. */
	result = decode_rects(rfx, 2U, overlapping, 1U);
	check(result == RDP_OK, "budget: two overlapping rectangles");
}

/* Changes bytes of the made RLGR3 stream and requires a protocol error. */
static void
expect_change(
	struct rdp_rfx *rfx,
	size_t at,
	const uint8_t *bytes,
	size_t count,
	uint32_t width,
	uint32_t height,
	const char *label)
{
	struct guarded_canvas c;
	uint8_t *data;
	int error;
	int result;

	/* Copies the stream and writes the bad bytes over it. */
	data = (uint8_t *)malloc(sizeof(rfx_made_rlgr3));
	if (data == NULL) {
		check(0, "refusal: no memory");
		return;
	}

	/* Takes the made stream and spoils it. */
	memcpy(data, rfx_made_rlgr3, sizeof(rfx_made_rlgr3));
	memcpy(data + at, bytes, count);

	/* Decodes the changed stream and expects a refusal. */
	error = canvas_init(&c, width, height, STRIDE_PAD);
	if (error == 0) {
		result = decode_exact(rfx, data, sizeof(rfx_made_rlgr3), &c);
		if (result != RDP_ERR_PROTO)
			printf("refusal %s: result %d\n", label, result);

		/* Requires the surroundings untouched. */
		check(result == RDP_ERR_PROTO, label);
		canvas_check_guards(&c, label);
		canvas_free(&c);
	}

	/* Frees the spoiled copy. */
	free(data);
}

/* Checks every refusal the decoder has, one at a time. */
static void
test_refusals(
	struct rdp_rfx *rfx)
{
	static const uint8_t zero[2] = { 0x00, 0x00 };
	static const uint8_t version[2] = { 0x01, 0x01 };
	static const uint8_t sync_len[4] = { 0x0D, 0x00, 0x00, 0x00 };
	static const uint8_t unknown_type[2] = { 0xC8, 0xCC };
	static const uint8_t codec[1] = { 0x02 };
	static const uint8_t rects_over[2] = { 0x01, 0x10 };
	static const uint8_t rects_short[2] = { 0x04, 0x00 };
	static const uint8_t subtype[2] = { 0xC1, 0xCA };
	static const uint8_t entropy[2] = { 0x51, 0x48 };
	static const uint8_t tile_size[1] = { 0x20 };
	static const uint8_t tiles_over[2] = { 0x09, 0x00 };
	static const uint8_t data_size[1] = { 0x53 };
	static const uint8_t quant_five[1] = { 0x65 };
	static const uint8_t quant_index[1] = { 0x02 };
	static const uint8_t tile_type[2] = { 0xC2, 0xCA };
	static const uint8_t tile_len_over[4] = { 0xFF, 0xFF, 0x00, 0x00 };
	static const uint8_t ylen[2] = { 0xB0, 0x00 };
	static const uint8_t block_len_five[4] = { 0x05, 0x00, 0x00, 0x00 };
	static const uint8_t block_len_over[4] = { 0x00, 0x00, 0x01, 0x00 };
	uint32_t pixel[4];
	struct guarded_canvas c;
	int result;
	int error;

	/* Refuses the SYNC block's bad magic, version, and length. */
	expect_change(rfx, AT_SYNC_MAGIC, zero, 2U, MADE_WIDTH, MADE_HEIGHT, "sync magic");
	expect_change(rfx, AT_SYNC_VERSION, version, 2U, MADE_WIDTH, MADE_HEIGHT, "sync version");
	expect_change(rfx, AT_SYNC_LEN, sync_len, 4U, MADE_WIDTH, MADE_HEIGHT, "sync length");

	/* Refuses an unknown block and a context of another codec. */
	expect_change(rfx, AT_TILESET, unknown_type, 2U, MADE_WIDTH, MADE_HEIGHT, "unknown block");
	expect_change(rfx, AT_CONTEXT_CODEC, codec, 1U, MADE_WIDTH, MADE_HEIGHT, "context codec");

	/* Refuses too many rectangles and rectangles past the region's end. */
	expect_change(rfx, AT_REGION_RECTS, rects_over, 2U, MADE_WIDTH, MADE_HEIGHT, "too many rects");
	expect_change(rfx, AT_REGION_RECTS, rects_short, 2U, MADE_WIDTH, MADE_HEIGHT, "rects past end");

	/* Refuses the tileset's bad fields. */
	expect_change(rfx, AT_SUBTYPE, subtype, 2U, MADE_WIDTH, MADE_HEIGHT, "subtype");
	expect_change(rfx, AT_PROPERTIES, entropy, 2U, MADE_WIDTH, MADE_HEIGHT, "entropy");
	expect_change(rfx, AT_TILE_SIZE, tile_size, 1U, MADE_WIDTH, MADE_HEIGHT, "tile size");
	expect_change(rfx, AT_NUM_TILES, tiles_over, 2U, MADE_WIDTH, MADE_HEIGHT, "more tiles than data");
	expect_change(rfx, AT_DATA_SIZE, data_size, 1U, MADE_WIDTH, MADE_HEIGHT, "tiles data size");
	expect_change(rfx, AT_QUANTS, quant_five, 1U, MADE_WIDTH, MADE_HEIGHT, "quant of five");

	/* Refuses the tile's bad fields. */
	expect_change(rfx, AT_TILE, tile_type, 2U, MADE_WIDTH, MADE_HEIGHT, "tile type");
	expect_change(rfx, AT_TILE_LEN, tile_len_over, 4U, MADE_WIDTH, MADE_HEIGHT, "tile length past end");
	expect_change(rfx, AT_TILE_QUANT, quant_index, 1U, MADE_WIDTH, MADE_HEIGHT, "quant index");
	expect_change(rfx, AT_TILE_YLEN, ylen, 2U, MADE_WIDTH, MADE_HEIGHT, "tile length sum");

	/* A 64 by 64 picture allows two tiles; the unchanged stream carries four. */
	expect_change(rfx, 0U, rfx_made_rlgr3, 1U, SPEC_SIZE, SPEC_SIZE, "tile count limit");

	/* Refuses block lengths below the header and past the end. */
	expect_change(rfx, AT_SYNC_LEN, block_len_five, 4U, MADE_WIDTH, MADE_HEIGHT, "block length five");
	expect_change(rfx, AT_TILESET_LEN, block_len_over, 4U, MADE_WIDTH, MADE_HEIGHT, "block length past end");

	/* Refuses missing arguments, bad sizes, and a narrow stride. */
	error = canvas_init(&c, 4U, 1U, 0U);
	if (error != 0) {
		check(0, "arguments: no memory");
		return;
	}

	/* Each call passes one bad argument. */
	memset(pixel, 0, sizeof(pixel));
	result = rdp_rfx_decode(NULL, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), 4U, 1U, pixel, 4U);
	check(result == RDP_ERR_PROTO, "null decoder");
	result = rdp_rfx_decode(rfx, NULL, sizeof(rfx_made_rlgr3), 4U, 1U, pixel, 4U);
	check(result == RDP_ERR_PROTO, "null data");
	result = rdp_rfx_decode(rfx, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), 4U, 1U, NULL, 4U);
	check(result == RDP_ERR_PROTO, "null pixels");
	result = rdp_rfx_decode(rfx, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), 0U, 1U, pixel, 4U);
	check(result == RDP_ERR_PROTO, "zero width");
	result = rdp_rfx_decode(rfx, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), 4U, 0U, pixel, 4U);
	check(result == RDP_ERR_PROTO, "zero height");
	result = rdp_rfx_decode(rfx, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), 8193U, 1U, pixel, 8193U);
	check(result == RDP_ERR_PROTO, "wide picture");
	result = rdp_rfx_decode(rfx, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), 4U, 8193U, pixel, 4U);
	check(result == RDP_ERR_PROTO, "tall picture");
	result = rdp_rfx_decode(rfx, rfx_made_rlgr3, sizeof(rfx_made_rlgr3), 4U, 1U, pixel, 3U);
	check(result == RDP_ERR_PROTO, "narrow stride");
	canvas_free(&c);
}

/* Cuts a stream at every length: only a cut between blocks is accepted. */
static void
test_truncations(
	struct rdp_rfx *rfx,
	const uint8_t *data,
	size_t len,
	const char *label)
{
	static const size_t boundaries[7] = { 0U, 12U, 22U, 34U, 47U, 61U, 100U };
	struct guarded_canvas c;
	size_t cut;
	size_t i;
	size_t tileset_end;
	int expected;
	int error;
	int result;

	/* The tileset ends eight bytes (the frame end) before the stream's end. */
	tileset_end = len - 8U;
	error = canvas_init(&c, MADE_WIDTH, MADE_HEIGHT, STRIDE_PAD);
	if (error != 0) {
		check(0, "truncation: no memory");
		return;
	}

	/* Decodes every prefix of the stream. */
	for (cut = 0U; cut <= len; cut++) {
		expected = RDP_ERR_PROTO;
		for (i = 0U; i < 7U; i++) {
			if (cut == boundaries[i])
				expected = RDP_OK;
		}

		/* A cut between blocks, or no cut, is a whole stream. */
		if (cut == tileset_end || cut == len)
			expected = RDP_OK;

		/* Decodes the prefix and compares the answer. */
		result = decode_exact(rfx, data, cut, &c);
		if (result != expected) {
			printf("FAIL: %s: cut at %zu gives %d\n", label, cut, result);
			failures++;
			break;
		}
	}

	/* Requires the surroundings untouched. */
	canvas_check_guards(&c, label);
	canvas_free(&c);
}

/* Decodes the made streams with one to eight random bytes changed. */
static void
test_fuzz(
	struct rdp_rfx *rfx)
{
	struct guarded_canvas c;
	const uint8_t *source;
	uint8_t *data;
	uint32_t iteration;
	uint32_t changes;
	uint32_t i;
	uint32_t at;
	size_t len;
	int error;
	int result;

	/* Keeps one canvas for every iteration; the guards are checked at the end. */
	error = canvas_init(&c, FUZZ_WIDTH, FUZZ_HEIGHT, STRIDE_PAD);
	if (error != 0) {
		check(0, "fuzz: no memory");
		return;
	}

	/* Allocates the copy that each round changes. */
	data = (uint8_t *)malloc(sizeof(rfx_made_rlgr3));
	if (data == NULL) {
		check(0, "fuzz: no memory");
		canvas_free(&c);
		return;
	}

	/* Alternates the two streams and changes random bytes of a fresh copy. */
	for (iteration = 0U; iteration < FUZZ_ITERS; iteration++) {
		if ((iteration & 1U) != 0U) {
			source = rfx_made_rlgr3;
			len = sizeof(rfx_made_rlgr3);
		} else {
			source = rfx_made_rlgr1;
			len = sizeof(rfx_made_rlgr1);
		}

		/* Writes the changes into the copy. */
		memcpy(data, source, len);
		changes = 1U + prng_next() % 8U;
		for (i = 0U; i < changes; i++) {
			at = prng_next() % (uint32_t)len;
			data[at] = (uint8_t)prng_next();
		}

		/* Any answer is fine as long as it is one of the decoder's. */
		result = rdp_rfx_decode(rfx, data, len, c.width, c.height, c.pixels, c.stride);
		if (result != RDP_OK && result != RDP_ERR_PROTO) {
			check(0, "fuzz: unexpected result");
			break;
		}
	}

	/* Requires the surroundings untouched. */
	canvas_check_guards(&c, "fuzz");
	canvas_free(&c);
	free(data);
}
