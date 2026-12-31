/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the librdp Planar (MS-RDPEGDI) and NSCodec (MS-RDPNSC)
 * bitmap decoders: specification vectors, hand-written sequences, encoder
 * round-trips across dimensions and flags, exhaustive truncation checks,
 * malformed-input fuzzing, and destination sentinel protection.
 */

#include "userland/desktop/librdp/codec-nsc.h"
#include "userland/desktop/librdp/codec-planar.h"
#include "userland/desktop/librdp/rdp.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Guard sentinel written around output pixels and right-hand stride padding. */
#define PIXEL_SENTINEL		0xDEADBEEFU
#define GUARD_PIXELS		16U
#define STRIDE_PAD		7U

/* Fuzzing iteration count per codec and fixed PRNG seed. */
#define FUZZ_ITERS		50000U
#define FUZZ_SEED		0x5EED2026U

/*
 * Growable byte buffer used by the test encoders.
 */
struct enc_buf {
	uint8_t *data;
	size_t len;
	size_t cap;
};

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

/*
 * Bitmap dimension test case.
 */
struct dim_case {
	uint32_t width;
	uint32_t height;
};

/* Count of failed checks across the test run. */
static unsigned failures;

/* Deterministic PRNG state for test patterns and fuzz mutations. */
static uint32_t prng_state = FUZZ_SEED;

static uint32_t prng_next(void);
static uint32_t prng_below(uint32_t bound);
static void enc_buf_init(struct enc_buf *buf);
static void enc_buf_free(struct enc_buf *buf);
static int enc_buf_push(struct enc_buf *buf, uint8_t value);
static int enc_buf_push_u32_le(struct enc_buf *buf, uint32_t value);
static int enc_buf_append(struct enc_buf *buf, const uint8_t *src, size_t len);
static int canvas_init(struct guarded_canvas *c, uint32_t width, uint32_t height, size_t pad);
static void canvas_free(struct guarded_canvas *c);
static int canvas_check_guards(const struct guarded_canvas *c, const char *label);
static int clamp_byte(int value);
static int arith_rshift(int value, unsigned int shift);
static int recover_chroma_ref(uint8_t value, uint32_t shift);
static uint8_t encode_planar_delta(uint8_t diff);
static int encode_planar_rle_plane(struct enc_buf *out, const uint8_t *plane, uint32_t width, uint32_t height);
static void subsample_plane_planar(const uint8_t *src, uint32_t width, uint32_t height, uint8_t *dst);
static int encode_planar_bitmap(struct enc_buf *out, const uint32_t *src, uint32_t width, uint32_t height, uint32_t cll, int cs, int rle, int na, int add_pad, uint32_t *expected_out);
static int encode_nsc_rle_plane(struct enc_buf *out, const uint8_t *plane, size_t len);
static int encode_nsc_bitmap(struct enc_buf *out, const uint32_t *src, uint32_t width, uint32_t height, uint32_t cll, int cs, int use_rle, int with_alpha, uint32_t *expected_out);
static void fill_test_image(uint32_t *img, uint32_t width, uint32_t height, int block2x2, uint32_t salt);
static void fill_solid_gradient_image(uint32_t *img, uint32_t width, uint32_t height);
static int channel_diff(uint32_t a, uint32_t b);
static void test_planar_spec_vectors(void);
static void test_planar_swap_behavior(void);
static void test_planar_roundtrips(void);
static void test_nsc_handwritten_vectors(void);
static void test_nsc_spec_example(void);
static void test_nsc_roundtrips(void);
static void test_truncations_planar(void);
static void test_truncations_nsc(void);
static void test_invalid_inputs(void);
static void test_fuzz_planar(void);
static void test_fuzz_nsc(void);

/*
 * Executes every Planar and NSCodec test group and reports the summary line.
 */
int
main(
	void)
{
	/* Runs specification vectors, round-trips, truncations, errors, and fuzzing. */
	test_planar_spec_vectors();
	test_planar_swap_behavior();
	test_planar_roundtrips();
	test_nsc_handwritten_vectors();
	test_nsc_spec_example();
	test_nsc_roundtrips();
	test_truncations_planar();
	test_truncations_nsc();
	test_invalid_inputs();
	test_fuzz_planar();
	test_fuzz_nsc();

	/* Reports a non-zero failure count and exits non-zero when any check failed. */
	if (failures != 0U) {
		printf("librdp-codec-a: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed without error. */
	printf("librdp-codec-a: PASS\n");
	return 0;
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

/* Returns a pseudo-random integer in [0, bound). */
static uint32_t
prng_below(
	uint32_t bound)
{
	uint32_t val;

	/* Samples one word from the generator and reduces it modulo bound. */
	val = prng_next();

	/* Succeeded: bounded pseudo-random integer. */
	return val % bound;
}

/* Initializes an empty encoder byte buffer. */
static void
enc_buf_init(
	struct enc_buf *buf)
{
	/* Resets pointer, length, and capacity to zero. */
	buf->data = NULL;
	buf->len = 0U;
	buf->cap = 0U;
}

/* Releases storage owned by an encoder byte buffer. */
static void
enc_buf_free(
	struct enc_buf *buf)
{
	/* Frees the backing array and clears all buffer fields. */
	free(buf->data);
	buf->data = NULL;
	buf->len = 0U;
	buf->cap = 0U;
}

/* Appends one byte to an encoder buffer. */
static int
enc_buf_push(
	struct enc_buf *buf,
	uint8_t value)
{
	size_t new_cap;
	uint8_t *new_data;

	/* Grows the backing array when length has reached capacity. */
	if (buf->len == buf->cap) {
		/* Picks an initial capacity or doubles the current capacity. */
		if (buf->cap == 0U) {
			new_cap = 256U;
		} else {
			new_cap = buf->cap * 2U;
		}

		/* Reallocates the byte array to the expanded capacity. */
		new_data = (uint8_t *)realloc(buf->data, new_cap);
		if (new_data == NULL)
			return -1;

		/* Updates buffer pointer and capacity. */
		buf->data = new_data;
		buf->cap = new_cap;
	}

	/* Appends the byte and increments length. */
	buf->data[buf->len] = value;
	buf->len++;

	/* Succeeded: byte appended. */
	return 0;
}

/* Appends one 32-bit little-endian integer to an encoder buffer. */
static int
enc_buf_push_u32_le(
	struct enc_buf *buf,
	uint32_t value)
{
	int err;

	/* Writes byte 0 (least significant). */
	err = enc_buf_push(buf, (uint8_t)(value & 0xFFU));
	if (err != 0)
		return -1;

	/* Writes byte 1. */
	err = enc_buf_push(buf, (uint8_t)((value >> 8) & 0xFFU));
	if (err != 0)
		return -1;

	/* Writes byte 2. */
	err = enc_buf_push(buf, (uint8_t)((value >> 16) & 0xFFU));
	if (err != 0)
		return -1;

	/* Writes byte 3 (most significant). */
	err = enc_buf_push(buf, (uint8_t)((value >> 24) & 0xFFU));
	if (err != 0)
		return -1;

	/* Succeeded: 32-bit word appended. */
	return 0;
}

/* Appends a slice of raw bytes to an encoder buffer. */
static int
enc_buf_append(
	struct enc_buf *buf,
	const uint8_t *src,
	size_t len)
{
	size_t i;
	int err;

	/* Pushes each byte from src in order. */
	for (i = 0U; i < len; i++) {
		err = enc_buf_push(buf, src[i]);
		if (err != 0)
			return -1;
	}

	/* Succeeded: slice appended. */
	return 0;
}

/* Allocates a pixel buffer surrounded by sentinel words before, right of each row, and after. */
static int
canvas_init(
	struct guarded_canvas *c,
	uint32_t width,
	uint32_t height,
	size_t pad)
{
	size_t i;

	/* Computes padded stride and total sentinel-guarded element count. */
	c->width = width;
	c->height = height;
	c->stride = (size_t)width + pad;
	c->total = (size_t)GUARD_PIXELS + c->stride * (size_t)height + (size_t)GUARD_PIXELS;

	/* Allocates the guarded pixel array. */
	c->raw = (uint32_t *)malloc(c->total * sizeof(uint32_t));
	if (c->raw == NULL)
		return -1;

	/* Initializes every word to the sentinel pattern. */
	for (i = 0U; i < c->total; i++)
		c->raw[i] = PIXEL_SENTINEL;

	/* Exposes the pixel region starting right after the leading guard. */
	c->pixels = c->raw + GUARD_PIXELS;

	/* Succeeded: guarded canvas allocated and initialized. */
	return 0;
}

/* Releases a guarded pixel canvas. */
static void
canvas_free(
	struct guarded_canvas *c)
{
	/* Frees the underlying pixel array and clears pointers. */
	free(c->raw);
	c->raw = NULL;
	c->pixels = NULL;
}

/* Verifies that no guard pixel before, right of, or after the active bitmap was altered. */
static int
canvas_check_guards(
	const struct guarded_canvas *c,
	const char *label)
{
	size_t i;
	size_t y;
	size_t x;
	size_t tail_off;

	/* Checks the leading guard words before pixel (0, 0). */
	for (i = 0U; i < GUARD_PIXELS; i++) {
		if (c->raw[i] != PIXEL_SENTINEL) {
			fprintf(stderr, "FAIL %s: leading guard[%lu] = 0x%08x\n",
				label, (unsigned long)i, (unsigned)c->raw[i]);
			failures++;
			return -1;
		}
	}

	/* Checks the right-hand stride margin of every scanline. */
	for (y = 0U; y < (size_t)c->height; y++) {
		for (x = (size_t)c->width; x < c->stride; x++) {
			if (c->pixels[y * c->stride + x] != PIXEL_SENTINEL) {
				fprintf(stderr, "FAIL %s: row %lu margin[%lu] = 0x%08x\n",
					label, (unsigned long)y, (unsigned long)x,
					(unsigned)c->pixels[y * c->stride + x]);
				failures++;
				return -1;
			}
		}
	}

	/* Checks the trailing guard words after the last scanline. */
	tail_off = (size_t)GUARD_PIXELS + c->stride * (size_t)c->height;
	for (i = 0U; i < GUARD_PIXELS; i++) {
		if (c->raw[tail_off + i] != PIXEL_SENTINEL) {
			fprintf(stderr, "FAIL %s: trailing guard[%lu] = 0x%08x\n",
				label, (unsigned long)i, (unsigned)c->raw[tail_off + i]);
			failures++;
			return -1;
		}
	}

	/* Succeeded: all guard sentinels remain intact. */
	return 0;
}

/* Clamps an integer sample to [0, 255]. */
static int
clamp_byte(
	int value)
{
	/* Clamps below zero. */
	if (value < 0)
		return 0;

	/* Clamps above 255. */
	if (value > 255)
		return 255;

	/* Succeeded: in-range byte value. */
	return value;
}

/* Performs a portable floor arithmetic right shift on a signed integer. */
static int
arith_rshift(
	int value,
	unsigned int shift)
{
	unsigned int divisor;
	int mag;

	/* Leaves values unchanged when the shift amount is zero. */
	if (shift == 0U)
		return value;

	/* Uses unsigned division for non-negative values and floor division for negatives. */
	divisor = 1U << shift;
	if (value >= 0)
		return (int)((unsigned int)value / divisor);

	/* Computes floor(value / 2^shift) without shifting a negative signed integer. */
	mag = -value;

	/* Succeeded: floor-shifted negative quotient. */
	return -(int)(((unsigned int)mag + divisor - 1U) / divisor);
}

/* Recovers a signed half-chroma sample for the test's reference inverse transform. */
static int
recover_chroma_ref(
	uint8_t value,
	uint32_t shift)
{
	unsigned int shifted;

	/* Shifts left and sign-extends from bit 7. */
	shifted = ((unsigned int)value << shift) & 0xFFU;
	if (shifted >= 128U)
		return (int)shifted - 256;

	/* Succeeded: non-negative half-chroma sample. */
	return (int)shifted;
}

/* Encodes an unsigned mod-256 delta into the MS-RDPEGDI 3.1.9.2.1 wire byte. */
static uint8_t
encode_planar_delta(
	uint8_t diff)
{
	unsigned int mag;

	/* Non-negative signed deltas (0..127) shift left by one bit. */
	if (diff < 128U)
		return (uint8_t)((unsigned int)diff << 1);

	/* Negative signed deltas (-128..-1) map to 2*|d| - 1. */
	mag = 256U - (unsigned int)diff;

	/* Succeeded: zig-zag encoded negative delta byte. */
	return (uint8_t)((mag << 1) - 1U);
}

/* Encodes one color plane using RDP 6.0 scanline delta and RLE segments. */
static int
encode_planar_rle_plane(
	struct enc_buf *out,
	const uint8_t *plane,
	uint32_t width,
	uint32_t height)
{
	uint8_t *row_vals;
	uint32_t y;
	uint32_t x;
	uint32_t raw_start;
	uint32_t raw_count;
	uint32_t run_count;
	uint32_t step;
	uint32_t i;
	uint8_t cur;
	uint8_t prev;
	uint8_t control;
	int err;

	/* Allocates one scanline buffer for raw or delta-encoded values. */
	row_vals = (uint8_t *)malloc((size_t)width);
	if (row_vals == NULL)
		return -1;

	/* Encodes each scanline independently. */
	for (y = 0U; y < height; y++) {
		/* Fills row_vals with absolute values on row 0 or encoded deltas afterward. */
		for (x = 0U; x < width; x++) {
			cur = plane[(size_t)y * (size_t)width + (size_t)x];
			if (y == 0U) {
				row_vals[x] = cur;
			} else {
				prev = plane[(size_t)(y - 1U) * (size_t)width + (size_t)x];
				row_vals[x] = encode_planar_delta((uint8_t)(cur - prev));
			}
		}

		/* Breaks the scanline into RAW + RUN segments and extra-long RUN continuations. */
		x = 0U;
		while (x < width) {
			/* Emits an implicit zero-base run at the start of a row when >= 3 zeros lead. */
			if (x == 0U && row_vals[0] == 0U) {
				/* Counts leading zero entries on the scanline. */
				run_count = 0U;
				while (x + run_count < width && row_vals[x + run_count] == 0U)
					run_count++;

				/* Uses raw=0 segments whenever at least three leading zeros appear. */
				if (run_count >= 3U) {
					/* Splits the zero run across valid segment lengths. */
					while (run_count >= 3U) {
						if (run_count >= 32U) {
							step = run_count;
							if (step > 47U)
								step = 47U;

							/* Codes a long run in the two-byte form. */
							control = (uint8_t)(((step - 32U) << 4) | 2U);
						} else if (run_count >= 16U) {
							step = run_count;
							if (step > 31U)
								step = 31U;

							/* Codes a middle run in the two-byte form. */
							control = (uint8_t)(((step - 16U) << 4) | 1U);
						} else {
							step = run_count;
							control = (uint8_t)step;
						}

						/* Writes the zero-base run control byte. */
						err = enc_buf_push(out, control);
						if (err != 0) {
							free(row_vals);
							return -1;
						}

						/* Advances past the emitted zero run. */
						x += step;
						run_count -= step;
					}

					continue;
				}
			}

			/* Collects up to 15 raw bytes stopping before a run of >= 3 equal bytes. */
			raw_start = x;
			raw_count = 0U;
			run_count = 0U;
			while (x < width && raw_count < 15U) {
				/* Counts how many identical bytes follow row_vals[x]. */
				step = 1U;
				while (x + step < width && row_vals[x + step] == row_vals[x])
					step++;

				/* Includes one byte in RAW and leaves the remaining repeats for RUN. */
				if (step >= 4U) {
					raw_count++;
					x++;
					run_count = step - 1U;
					x += run_count;
					break;
				}

				/* Keeps this byte as part of the RAW run. */
				raw_count++;
				x++;
			}

			/* Selects the initial run length carried in the segment control byte. */
			step = run_count;
			if (step > 15U)
				step = 15U;

			/* Avoids encoding run length 1 or 2 directly in the control byte. */
			if (step == 1U || step == 2U) {
				x -= run_count;
				run_count = 0U;
				step = 0U;
			}

			/* Emits the RAW + RUN control byte. */
			control = (uint8_t)((raw_count << 4) | step);
			err = enc_buf_push(out, control);
			if (err != 0) {
				free(row_vals);
				return -1;
			}

			/* Appends the raw bytes of the segment. */
			for (i = 0U; i < raw_count; i++) {
				err = enc_buf_push(out, row_vals[raw_start + i]);
				if (err != 0) {
					free(row_vals);
					return -1;
				}
			}

			/* Emits extra-long continuation segments for any remaining run bytes. */
			run_count -= step;
			while (run_count > 0U) {
				if (run_count >= 32U) {
					step = run_count;
					if (step > 47U)
						step = 47U;

					/* Codes a long run in the two-byte form. */
					control = (uint8_t)(((step - 32U) << 4) | 2U);
				} else if (run_count >= 16U) {
					step = run_count;
					if (step > 31U)
						step = 31U;

					/* Codes a middle run in the two-byte form. */
					control = (uint8_t)(((step - 16U) << 4) | 1U);
				} else if (run_count >= 3U) {
					step = run_count;
					control = (uint8_t)step;
				} else {
					/* Rewinds 1 or 2 trailing repeats so the next iteration sends them raw. */
					x -= run_count;
					break;
				}

				/* Writes the continuation run control byte. */
				err = enc_buf_push(out, control);
				if (err != 0) {
					free(row_vals);
					return -1;
				}

				/* Subtracts the emitted continuation length. */
				run_count -= step;
			}
		}
	}

	/* Releases the scanline scratch buffer. */
	free(row_vals);

	/* Succeeded: plane RLE-encoded. */
	return 0;
}

/* Subsamples a full-resolution chroma plane into a 2x2-averaged plane using signed averaging. */
static void
subsample_plane_planar(
	const uint8_t *src,
	uint32_t width,
	uint32_t height,
	uint8_t *dst)
{
	uint32_t cw;
	uint32_t ch;
	uint32_t cy;
	uint32_t cx;
	uint32_t sy;
	uint32_t sx;
	int sum;
	int count;
	int sample;

	/* Averages each 2x2 block (or edge 2x1 / 1x2 / 1x1 block). */
	cw = (width + 1U) / 2U;
	ch = (height + 1U) / 2U;
	for (cy = 0U; cy < ch; cy++) {
		for (cx = 0U; cx < cw; cx++) {
			sum = 0;
			count = 0;

			/* Sums all in-bounds samples belonging to this 2x2 block. */
			for (sy = cy * 2U; sy < cy * 2U + 2U && sy < height; sy++) {
				for (sx = cx * 2U; sx < cx * 2U + 2U && sx < width; sx++) {
					sample = (int)src[(size_t)sy * (size_t)width + (size_t)sx];
					if (sample >= 128)
						sample -= 256;

					/* Adds the sample to the average. */
					sum += sample;
					count++;
				}
			}

			/* Stores the block average as an unsigned low byte. */
			dst[(size_t)cy * (size_t)cw + (size_t)cx] = (uint8_t)((sum / count) & 0xFF);
		}
	}
}

/* Encodes an ARGB image into a valid MS-RDPEGDI planar stream and computes exact expected pixels. */
static int
encode_planar_bitmap(
	struct enc_buf *out,
	const uint32_t *src,
	uint32_t width,
	uint32_t height,
	uint32_t cll,
	int cs,
	int rle,
	int na,
	int add_pad,
	uint32_t *expected_out)
{
	size_t full_size;
	uint32_t chroma_w;
	uint32_t chroma_h;
	size_t chroma_size;
	uint8_t *alpha;
	uint8_t *p1;
	uint8_t *p2_full;
	uint8_t *p3_full;
	uint8_t *p2;
	uint8_t *p3;
	uint32_t y;
	uint32_t x;
	uint32_t cy;
	uint32_t cx;
	size_t idx;
	uint8_t header;
	int r_in;
	int g_in;
	int b_in;
	int y_val;
	int co_val;
	int cg_val;
	int r_out;
	int g_out;
	int b_out;
	int swap_tmp;
	int err;

	/* Computes full and chroma plane sizes. */
	full_size = (size_t)width * (size_t)height;
	if (cs != 0) {
		chroma_w = (width + 1U) / 2U;
		chroma_h = (height + 1U) / 2U;
	} else {
		chroma_w = width;
		chroma_h = height;
	}

	/* The size of a subsampled chroma plane. */
	chroma_size = (size_t)chroma_w * (size_t)chroma_h;

	/* Allocates staging planes one by one. */
	alpha = (uint8_t *)malloc(full_size);
	if (alpha == NULL)
		return -1;

	/* Allocates the first full plane. */
	p1 = (uint8_t *)malloc(full_size);
	if (p1 == NULL) {
		free(alpha);
		return -1;
	}

	/* The second. */
	p2_full = (uint8_t *)malloc(full_size);
	if (p2_full == NULL) {
		free(p1);
		free(alpha);
		return -1;
	}

	/* The third. */
	p3_full = (uint8_t *)malloc(full_size);
	if (p3_full == NULL) {
		free(p2_full);
		free(p1);
		free(alpha);
		return -1;
	}

	/* Allocates the first chroma plane. */
	p2 = (uint8_t *)malloc(chroma_size);
	if (p2 == NULL) {
		free(p3_full);
		free(p2_full);
		free(p1);
		free(alpha);
		return -1;
	}

	/* The second. */
	p3 = (uint8_t *)malloc(chroma_size);
	if (p3 == NULL) {
		free(p2);
		free(p3_full);
		free(p2_full);
		free(p1);
		free(alpha);
		return -1;
	}

	/* Converts source pixels into planar RGB or server-style swapped YCoCg channels. */
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			idx = (size_t)y * (size_t)width + (size_t)x;
			alpha[idx] = (uint8_t)((src[idx] >> 24) & 0xFFU);
			r_in = (int)((src[idx] >> 16) & 0xFFU);
			g_in = (int)((src[idx] >> 8) & 0xFFU);
			b_in = (int)(src[idx] & 0xFFU);

			/* Without color loss the planes hold the channels as they are. */
			if (cll == 0U) {
				p1[idx] = (uint8_t)r_in;
				p2_full[idx] = (uint8_t)g_in;
				p3_full[idx] = (uint8_t)b_in;
			} else {
				/* Feeds (B, G, R) into forward YCoCg to match MS-RDPEGDI server output. */
				y_val = (b_in + 2 * g_in + r_in) / 4;
				co_val = b_in - r_in;
				cg_val = (-b_in + 2 * g_in - r_in) / 2;
				p1[idx] = (uint8_t)clamp_byte(y_val);
				p2_full[idx] = (uint8_t)(arith_rshift(co_val, 1U) & 0xFF);
				p3_full[idx] = (uint8_t)(arith_rshift(cg_val, 1U) & 0xFF);
			}
		}
	}

	/* Subsamples chroma if requested, then applies color loss shift. */
	if (cll == 0U) {
		memcpy(p2, p2_full, chroma_size);
		memcpy(p3, p3_full, chroma_size);
	} else {
		if (cs != 0) {
			subsample_plane_planar(p2_full, width, height, p2);
			subsample_plane_planar(p3_full, width, height, p3);
		} else {
			memcpy(p2, p2_full, chroma_size);
			memcpy(p3, p3_full, chroma_size);
		}

		/* Applies the (CLL - 1) right shift on the 8-bit signed half-chroma planes. */
		for (idx = 0U; idx < chroma_size; idx++) {
			co_val = (int)p2[idx];
			if (co_val >= 128)
				co_val -= 256;

			/* Takes the sign of the other difference. */
			cg_val = (int)p3[idx];
			if (cg_val >= 128)
				cg_val -= 256;

			/* Drops the color loss bits. */
			p2[idx] = (uint8_t)(((unsigned int)arith_rshift(co_val, cll - 1U)) & ((1U << (9U - cll)) - 1U));
			p3[idx] = (uint8_t)(((unsigned int)arith_rshift(cg_val, cll - 1U)) & ((1U << (9U - cll)) - 1U));
		}
	}

	/* Computes the exact reference decoded output if requested. */
	if (expected_out != NULL) {
		for (y = 0U; y < height; y++) {
			for (x = 0U; x < width; x++) {
				idx = (size_t)y * (size_t)width + (size_t)x;
				if (cll == 0U) {
					r_out = (int)p1[idx];
					g_out = (int)p2[idx];
					b_out = (int)p3[idx];
				} else {
					if (cs != 0) {
						cy = y / 2U;
						cx = x / 2U;
					} else {
						cy = y;
						cx = x;
					}

					/* Recovers the pixel as the decoder will. */
					y_val = (int)p1[idx];
					co_val = recover_chroma_ref(p2[(size_t)cy * (size_t)chroma_w + (size_t)cx], cll - 1U);
					cg_val = recover_chroma_ref(p3[(size_t)cy * (size_t)chroma_w + (size_t)cx], cll - 1U);
					r_out = clamp_byte(y_val + co_val - cg_val);
					g_out = clamp_byte(y_val + cg_val);
					b_out = clamp_byte(y_val - co_val - cg_val);
					swap_tmp = r_out;
					r_out = b_out;
					b_out = swap_tmp;
				}

				/* Keeps what the decoder should give. */
				expected_out[idx] = 0xFF000000U |
					((uint32_t)r_out << 16) |
					((uint32_t)g_out << 8) |
					(uint32_t)b_out;
			}
		}
	}

	/* Emits the FormatHeader byte with varied reserved bits to verify they are ignored. */
	header = (uint8_t)(cll & 0x07U);
	if (cs != 0)
		header |= 0x08U;

	/* Says that the planes are run-length coded. */
	if (rle != 0)
		header |= 0x10U;

	/* Says that there is no alpha plane. */
	if (na != 0)
		header |= 0x20U;

	/* Says that the chroma is subsampled. */
	if ((cll & 1U) != 0U)
		header |= 0xC0U;

	/* Writes the format header. */
	err = enc_buf_push(out, header);

	/* Emits the optional alpha plane when NA is clear. */
	if (err == 0 && na == 0) {
		if (rle != 0) {
			err = encode_planar_rle_plane(out, alpha, width, height);
		} else {
			err = enc_buf_append(out, alpha, full_size);
		}
	}

	/* Emits the first color plane (luma or red). */
	if (err == 0) {
		if (rle != 0) {
			err = encode_planar_rle_plane(out, p1, width, height);
		} else {
			err = enc_buf_append(out, p1, full_size);
		}
	}

	/* Emits the second color plane (orange chroma or green). */
	if (err == 0) {
		if (rle != 0) {
			err = encode_planar_rle_plane(out, p2, chroma_w, chroma_h);
		} else {
			err = enc_buf_append(out, p2, chroma_size);
		}
	}

	/* Emits the third color plane (green chroma or blue). */
	if (err == 0) {
		if (rle != 0) {
			err = encode_planar_rle_plane(out, p3, chroma_w, chroma_h);
		} else {
			err = enc_buf_append(out, p3, chroma_size);
		}
	}

	/* Appends the optional 1-byte pad when requested for raw streams. */
	if (err == 0 &&
	    rle == 0 &&
	    add_pad != 0)
		err = enc_buf_push(out, 0x5AU);

	/* Releases staging planes. */
	free(p3);
	free(p2);
	free(p3_full);
	free(p2_full);
	free(p1);
	free(alpha);

	/* Propagates allocation failure if any append failed. */
	if (err != 0)
		return -1;

	/* Succeeded: planar bitmap encoded. */
	return 0;
}

/* Encodes one byte plane using MS-RDPNSC RLE rules. */
static int
encode_nsc_rle_plane(
	struct enc_buf *out,
	const uint8_t *plane,
	size_t len)
{
	size_t limit;
	size_t pos;
	size_t run;
	uint8_t val;
	int err;

	/* Streams of four or fewer bytes cannot be RLE-encoded. */
	if (len <= 4U) {
		err = enc_buf_append(out, plane, len);
		if (err != 0)
			return -1;

		/* Succeeded: short plane copied verbatim. */
		return 0;
	}

	/* Encodes literals and runs strictly before the final four EndData bytes. */
	limit = len - 4U;
	pos = 0U;
	while (pos < limit) {
		val = plane[pos];
		run = 1U;
		while (pos + run < limit && plane[pos + run] == val)
			run++;

		/* A single byte is written as it is. */
		if (run == 1U) {
			err = enc_buf_push(out, val);
			if (err != 0)
				return -1;

			/* Moves past it. */
			pos++;
		} else if (run < 256U) {
			err = enc_buf_push(out, val);
			if (err != 0)
				return -1;

			/* A short run repeats the byte and gives the rest of its length. */
			err = enc_buf_push(out, val);
			if (err != 0)
				return -1;

			/* Writes the remaining length. */
			err = enc_buf_push(out, (uint8_t)(run - 2U));
			if (err != 0)
				return -1;

			/* Moves past the run. */
			pos += run;
		} else {
			err = enc_buf_push(out, val);
			if (err != 0)
				return -1;

			/* A long run uses the four-byte length. */
			err = enc_buf_push(out, val);
			if (err != 0)
				return -1;

			/* Marks the long form. */
			err = enc_buf_push(out, 0xFFU);
			if (err != 0)
				return -1;

			/* Writes its length. */
			err = enc_buf_push_u32_le(out, (uint32_t)run);
			if (err != 0)
				return -1;

			/* Moves past the run. */
			pos += run;
		}
	}

	/* Appends the mandatory four raw EndData bytes. */
	err = enc_buf_append(out, plane + limit, 4U);
	if (err != 0)
		return -1;

	/* Succeeded: plane encoded with NSCodec RLE. */
	return 0;
}

/* Encodes an ARGB image into a valid MS-RDPNSC stream and computes exact expected pixels. */
static int
encode_nsc_bitmap(
	struct enc_buf *out,
	const uint32_t *src,
	uint32_t width,
	uint32_t height,
	uint32_t cll,
	int cs,
	int use_rle,
	int with_alpha,
	uint32_t *expected_out)
{
	uint32_t y_w;
	uint32_t y_h;
	uint32_t c_w;
	uint32_t c_h;
	size_t y_raw;
	size_t c_raw;
	size_t a_raw;
	uint8_t *y_plane;
	uint8_t *co_full;
	uint8_t *cg_full;
	uint8_t *co_plane;
	uint8_t *cg_plane;
	uint8_t *a_plane;
	struct enc_buf y_enc;
	struct enc_buf co_enc;
	struct enc_buf cg_enc;
	struct enc_buf a_enc;
	uint32_t y;
	uint32_t x;
	uint32_t cy;
	uint32_t cx;
	uint32_t sy;
	uint32_t sx;
	int r_in;
	int g_in;
	int b_in;
	int y_val;
	int co_val;
	int cg_val;
	int sum_co;
	int sum_cg;
	int cnt;
	int s_co;
	int s_cg;
	int r_out;
	int g_out;
	int b_out;
	size_t idx;
	int err;

	/* Computes padded NSCodec plane dimensions. */
	if (cs != 0) {
		y_w = (width + 7U) & ~7U;
		y_h = height;
		c_w = y_w / 2U;
		c_h = (height + 1U) / 2U;
	} else {
		y_w = width;
		y_h = height;
		c_w = width;
		c_h = height;
	}

	/* The sizes of the planes. */
	y_raw = (size_t)y_w * (size_t)y_h;
	c_raw = (size_t)c_w * (size_t)c_h;
	a_raw = (size_t)width * (size_t)height;

	/* Allocates uncompressed staging planes one by one. */
	y_plane = (uint8_t *)calloc(y_raw, 1U);
	if (y_plane == NULL)
		return -1;

	/* Allocates the full chroma planes, one by one. */
	co_full = (uint8_t *)calloc(y_raw, 1U);
	if (co_full == NULL) {
		free(y_plane);
		return -1;
	}

	/* The second difference. */
	cg_full = (uint8_t *)calloc(y_raw, 1U);
	if (cg_full == NULL) {
		free(co_full);
		free(y_plane);
		return -1;
	}

	/* The subsampled planes. */
	co_plane = (uint8_t *)calloc(c_raw, 1U);
	if (co_plane == NULL) {
		free(cg_full);
		free(co_full);
		free(y_plane);
		return -1;
	}

	/* The second of them. */
	cg_plane = (uint8_t *)calloc(c_raw, 1U);
	if (cg_plane == NULL) {
		free(co_plane);
		free(cg_full);
		free(co_full);
		free(y_plane);
		return -1;
	}

	/* The alpha plane. */
	a_plane = (uint8_t *)calloc(a_raw, 1U);
	if (a_plane == NULL) {
		free(cg_plane);
		free(co_plane);
		free(cg_full);
		free(co_full);
		free(y_plane);
		return -1;
	}

	/* Converts visible pixels into AYCoCg (without R/B swap) and fills right padding. */
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			idx = (size_t)y * (size_t)width + (size_t)x;
			a_plane[idx] = (uint8_t)((src[idx] >> 24) & 0xFFU);
			r_in = (int)((src[idx] >> 16) & 0xFFU);
			g_in = (int)((src[idx] >> 8) & 0xFFU);
			b_in = (int)(src[idx] & 0xFFU);

			/* Splits the pixel into luma and two differences. */
			y_val = (r_in + 2 * g_in + b_in) / 4;
			co_val = r_in - b_in;
			cg_val = (-r_in + 2 * g_in - b_in) / 2;
			y_plane[(size_t)y * (size_t)y_w + (size_t)x] = (uint8_t)clamp_byte(y_val);
			co_full[(size_t)y * (size_t)y_w + (size_t)x] = (uint8_t)(arith_rshift(co_val, 1U) & 0xFF);
			cg_full[(size_t)y * (size_t)y_w + (size_t)x] = (uint8_t)(arith_rshift(cg_val, 1U) & 0xFF);
		}

		/* Replicates the last column into any subsampling padding columns. */
		for (x = width; x < y_w; x++) {
			y_plane[(size_t)y * (size_t)y_w + (size_t)x] = y_plane[(size_t)y * (size_t)y_w + (size_t)(width - 1U)];
			co_full[(size_t)y * (size_t)y_w + (size_t)x] = co_full[(size_t)y * (size_t)y_w + (size_t)(width - 1U)];
			cg_full[(size_t)y * (size_t)y_w + (size_t)x] = cg_full[(size_t)y * (size_t)y_w + (size_t)(width - 1U)];
		}
	}

	/* Subsamples chroma when requested and applies color loss reduction. */
	if (cs != 0) {
		for (cy = 0U; cy < c_h; cy++) {
			for (cx = 0U; cx < c_w; cx++) {
				sum_co = 0;
				sum_cg = 0;
				cnt = 0;
				for (sy = cy * 2U; sy < cy * 2U + 2U && sy < y_h; sy++) {
					for (sx = cx * 2U; sx < cx * 2U + 2U && sx < y_w; sx++) {
						s_co = (int)co_full[(size_t)sy * (size_t)y_w + (size_t)sx];
						if (s_co >= 128)
							s_co -= 256;

						/* Takes the sign of the other difference. */
						s_cg = (int)cg_full[(size_t)sy * (size_t)y_w + (size_t)sx];
						if (s_cg >= 128)
							s_cg -= 256;

						/* Adds it to the average. */
						sum_co += s_co;
						sum_cg += s_cg;
						cnt++;
					}
				}

				/* Stores the average of the block. */
				co_plane[(size_t)cy * (size_t)c_w + (size_t)cx] = (uint8_t)((sum_co / cnt) & 0xFF);
				cg_plane[(size_t)cy * (size_t)c_w + (size_t)cx] = (uint8_t)((sum_cg / cnt) & 0xFF);
			}
		}
	} else {
		memcpy(co_plane, co_full, c_raw);
		memcpy(cg_plane, cg_full, c_raw);
	}

	/* Applies the (CLL - 1) right shift on signed half-chroma planes. */
	for (idx = 0U; idx < c_raw; idx++) {
		co_val = (int)co_plane[idx];
		if (co_val >= 128)
			co_val -= 256;

		/* Takes the sign of the other difference. */
		cg_val = (int)cg_plane[idx];
		if (cg_val >= 128)
			cg_val -= 256;

		/* Drops the color loss bits. */
		co_plane[idx] = (uint8_t)(((unsigned int)arith_rshift(co_val, cll - 1U)) & ((1U << (9U - cll)) - 1U));
		cg_plane[idx] = (uint8_t)(((unsigned int)arith_rshift(cg_val, cll - 1U)) & ((1U << (9U - cll)) - 1U));
	}

	/* Computes exact reference output pixels when requested. */
	if (expected_out != NULL) {
		for (y = 0U; y < height; y++) {
			for (x = 0U; x < width; x++) {
				if (cs != 0) {
					cy = y / 2U;
					cx = x / 2U;
				} else {
					cy = y;
					cx = x;
				}

				/* Recovers the pixel as the decoder will. */
				y_val = (int)y_plane[(size_t)y * (size_t)y_w + (size_t)x];
				co_val = recover_chroma_ref(co_plane[(size_t)cy * (size_t)c_w + (size_t)cx], cll - 1U);
				cg_val = recover_chroma_ref(cg_plane[(size_t)cy * (size_t)c_w + (size_t)cx], cll - 1U);
				r_out = clamp_byte(y_val + co_val - cg_val);
				g_out = clamp_byte(y_val + cg_val);
				b_out = clamp_byte(y_val - co_val - cg_val);
				expected_out[(size_t)y * (size_t)width + (size_t)x] = 0xFF000000U |
					((uint32_t)r_out << 16) |
					((uint32_t)g_out << 8) |
					(uint32_t)b_out;
			}
		}
	}

	/* Initializes per-plane encoded byte buffers. */
	enc_buf_init(&y_enc);
	enc_buf_init(&co_enc);
	enc_buf_init(&cg_enc);
	enc_buf_init(&a_enc);
	err = 0;

	/* Encodes the luma plane with RLE when requested and strictly smaller than raw. */
	if (use_rle != 0 && y_raw > 4U) {
		err = encode_nsc_rle_plane(&y_enc, y_plane, y_raw);
		if (err == 0 && y_enc.len >= y_raw) {
			y_enc.len = 0U;
			err = enc_buf_append(&y_enc, y_plane, y_raw);
		}
	} else {
		err = enc_buf_append(&y_enc, y_plane, y_raw);
	}

	/* Encodes the orange chroma plane. */
	if (err == 0) {
		if (use_rle != 0 && c_raw > 4U) {
			err = encode_nsc_rle_plane(&co_enc, co_plane, c_raw);
			if (err == 0 && co_enc.len >= c_raw) {
				co_enc.len = 0U;
				err = enc_buf_append(&co_enc, co_plane, c_raw);
			}
		} else {
			err = enc_buf_append(&co_enc, co_plane, c_raw);
		}
	}

	/* Encodes the green chroma plane. */
	if (err == 0) {
		if (use_rle != 0 && c_raw > 4U) {
			err = encode_nsc_rle_plane(&cg_enc, cg_plane, c_raw);
			if (err == 0 && cg_enc.len >= c_raw) {
				cg_enc.len = 0U;
				err = enc_buf_append(&cg_enc, cg_plane, c_raw);
			}
		} else {
			err = enc_buf_append(&cg_enc, cg_plane, c_raw);
		}
	}

	/* Encodes the optional alpha plane. */
	if (err == 0 && with_alpha != 0) {
		if (use_rle != 0 && a_raw > 4U) {
			err = encode_nsc_rle_plane(&a_enc, a_plane, a_raw);
			if (err == 0 && a_enc.len >= a_raw) {
				a_enc.len = 0U;
				err = enc_buf_append(&a_enc, a_plane, a_raw);
			}
		} else {
			err = enc_buf_append(&a_enc, a_plane, a_raw);
		}
	}

	/* Emits the 20-byte NSCodec header with non-zero reserved bytes. */
	if (err == 0)
		err = enc_buf_push_u32_le(out, (uint32_t)y_enc.len);

	/* Writes the Cb length. */
	if (err == 0)
		err = enc_buf_push_u32_le(out, (uint32_t)co_enc.len);

	/* Writes the Cr length. */
	if (err == 0)
		err = enc_buf_push_u32_le(out, (uint32_t)cg_enc.len);

	/* Writes the alpha length. */
	if (err == 0)
		err = enc_buf_push_u32_le(out, (uint32_t)a_enc.len);

	/* Writes the color loss level. */
	if (err == 0)
		err = enc_buf_push(out, (uint8_t)cll);

	/* Writes the subsampling level. */
	if (err == 0)
		err = enc_buf_push(out, (uint8_t)cs);

	/* Writes a reserved byte. */
	if (err == 0)
		err = enc_buf_push(out, 0xA5U);

	/* Writes a reserved byte. */
	if (err == 0)
		err = enc_buf_push(out, 0x5AU);

	/* Appends the four encoded plane payloads in wire order. */
	if (err == 0)
		err = enc_buf_append(out, y_enc.data, y_enc.len);

	/* Appends the Cb plane. */
	if (err == 0)
		err = enc_buf_append(out, co_enc.data, co_enc.len);

	/* Appends the Cr plane. */
	if (err == 0)
		err = enc_buf_append(out, cg_enc.data, cg_enc.len);

	/* Appends the alpha plane, if there is one. */
	if (err == 0 && a_enc.len > 0U)
		err = enc_buf_append(out, a_enc.data, a_enc.len);

	/* Releases temporary plane and encoded buffers. */
	enc_buf_free(&y_enc);
	enc_buf_free(&co_enc);
	enc_buf_free(&cg_enc);
	enc_buf_free(&a_enc);
	free(a_plane);
	free(cg_plane);
	free(co_plane);
	free(cg_full);
	free(co_full);
	free(y_plane);

	/* Propagates any allocation failure. */
	if (err != 0)
		return -1;

	/* Succeeded: NSCodec bitmap encoded. */
	return 0;
}

/* Generates a deterministic patterned test image containing both runs and transitions. */
static void
fill_test_image(
	uint32_t *img,
	uint32_t width,
	uint32_t height,
	int block2x2,
	uint32_t salt)
{
	uint32_t y;
	uint32_t x;
	uint32_t bx;
	uint32_t by;
	uint32_t r;
	uint32_t g;
	uint32_t b;
	uint32_t a;

	/* Populates bands with flat runs and varied chroma transitions. */
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			if (block2x2 != 0) {
				bx = x / 2U;
				by = y / 2U;
			} else {
				bx = x;
				by = y;
			}

			/* Colors some blocks differently from the rest. */
			if (((bx / 4U) + by + salt) % 3U == 0U) {
				r = (40U + by * 17U + salt * 13U) & 0xFFU;
				g = (120U + (bx / 4U) * 29U) & 0xFFU;
				b = (200U - by * 11U) & 0xFFU;
			} else {
				r = (bx * 37U + by * 13U + salt * 7U) & 0xFFU;
				g = (bx * 11U + by * 53U + salt * 19U) & 0xFFU;
				b = (bx * 71U + by * 7U + salt * 31U) & 0xFFU;
			}

			/* Every other pixel is transparent. */
			if (((x + y) & 1U) == 0U) {
				a = 0x00U;
			} else {
				a = 0x7FU;
			}

			/* Stores the pixel. */
			img[(size_t)y * (size_t)width + (size_t)x] =
				(a << 24) | (r << 16) | (g << 8) | b;
		}
	}
}

/* Generates a uniform-row image to trigger extra-long Planar runs and >=256 NSCodec runs. */
static void
fill_solid_gradient_image(
	uint32_t *img,
	uint32_t width,
	uint32_t height)
{
	uint32_t y;
	uint32_t x;
	uint32_t r;
	uint32_t g;
	uint32_t b;

	/* Uses constant color across each scanline with a small step between scanlines. */
	for (y = 0U; y < height; y++) {
		r = (180U - y * 3U) & 0xFFU;
		g = (90U + y * 5U) & 0xFFU;
		b = (40U + y * 2U) & 0xFFU;
		for (x = 0U; x < width; x++) {
			img[(size_t)y * (size_t)width + (size_t)x] =
				(r << 16) | (g << 8) | b;
		}
	}
}

/* Computes the maximum per-channel RGB difference between two opaque pixels. */
static int
channel_diff(
	uint32_t a,
	uint32_t b)
{
	int dr;
	int dg;
	int db;
	int max_d;

	/* Computes absolute difference for red, green, and blue channels. */
	dr = (int)((a >> 16) & 0xFFU) - (int)((b >> 16) & 0xFFU);
	if (dr < 0)
		dr = -dr;

	/* Compares the green components. */
	dg = (int)((a >> 8) & 0xFFU) - (int)((b >> 8) & 0xFFU);
	if (dg < 0)
		dg = -dg;

	/* Compares the blue components. */
	db = (int)(a & 0xFFU) - (int)(b & 0xFFU);
	if (db < 0)
		db = -db;

	/* Selects the largest channel difference. */
	max_d = dr;
	if (dg > max_d)
		max_d = dg;

	/* Keeps the largest difference. */
	if (db > max_d)
		max_d = db;

	/* Succeeded: maximum RGB channel error. */
	return max_d;
}

/* Verifies the MS-RDPEGDI 3.1.9.2 single-plane RLE specification vectors. */
static void
test_planar_spec_vectors(
	void)
{
	static const uint8_t vec1[] = {
		0x13U, 0xFFU, 0x20U, 0xFEU, 0xFDU, 0x60U, 0x01U, 0x7DU,
		0xF5U, 0xC2U, 0x9AU, 0x38U, 0x60U, 0x01U, 0x67U, 0x8BU,
		0xA3U, 0x78U, 0xAFU
	};
	static const uint8_t want1[] = {
		255U, 255U, 255U, 255U, 254U, 253U,
		254U, 192U, 132U,  96U,  75U,  25U,
		253U, 140U,  62U,  14U, 135U, 193U
	};
	static const uint8_t vec2[] = { 0x1FU, 0x41U, 0xF2U, 0x52U };
	static const uint8_t vec3[] = {
		0x60U, 10U, 20U, 30U, 40U, 50U, 60U,
		0x15U, 0x09U,
		0x06U
	};
	static const uint8_t want3[] = {
		10U, 20U, 30U, 40U, 50U, 60U,
		 5U, 15U, 25U, 35U, 45U, 55U,
		 5U, 15U, 25U, 35U, 45U, 55U
	};
	/* 63x2 plane exercising nRunLength=1 (16 + cRaw) on both row 0 and delta row 1. */
	static const uint8_t vec4[] = {
		0x1FU, 0x41U, 0x01U, 0xF1U,
		0x1FU, 0x01U, 0x01U, 0xF1U
	};
	uint8_t out1[18];
	uint8_t out2[100];
	uint8_t out3[18];
	uint8_t out4[126];
	size_t consumed;
	size_t i;
	int cmp;
	int err;

	/* Tests the 6x3 scanline delta RLE example from MS-RDPEGDI 3.1.9.2.3. */
	memset(out1, 0, sizeof(out1));
	consumed = 0U;
	err = rdp_planar_plane(vec1, sizeof(vec1), 6U, 3U, 1, out1, &consumed);
	cmp = memcmp(out1, want1, sizeof(want1));
	if (err != RDP_OK ||
	    consumed != sizeof(vec1) ||
	    cmp != 0) {
		fprintf(stderr, "FAIL planar spec vec1: err=%d consumed=%lu\n",
			err, (unsigned long)consumed);
		failures++;
	}

	/* Tests the 100x1 extra-long run example from MS-RDPEGDI 3.1.9.2.2. */
	memset(out2, 0, sizeof(out2));
	consumed = 0U;
	err = rdp_planar_plane(vec2, sizeof(vec2), 100U, 1U, 1, out2, &consumed);
	if (err != RDP_OK || consumed != sizeof(vec2)) {
		fprintf(stderr, "FAIL planar spec vec2: err=%d consumed=%lu\n",
			err, (unsigned long)consumed);
		failures++;
	} else {
		/* Verifies all 100 output bytes equal 0x41. */
		for (i = 0U; i < sizeof(out2); i++) {
			if (out2[i] != 0x41U) {
				fprintf(stderr, "FAIL planar spec vec2 byte[%lu] = 0x%02x\n",
					(unsigned long)i, (unsigned)out2[i]);
				failures++;
				break;
			}
		}
	}

	/* Tests delta run and zero-base run on subsequent scanlines (EGDI 3.1.9.2). */
	memset(out3, 0, sizeof(out3));
	consumed = 0U;
	err = rdp_planar_plane(vec3, sizeof(vec3), 6U, 3U, 1, out3, &consumed);
	cmp = memcmp(out3, want3, sizeof(want3));
	if (err != RDP_OK ||
	    consumed != sizeof(vec3) ||
	    cmp != 0) {
		fprintf(stderr, "FAIL planar spec vec3: err=%d consumed=%lu\n",
			err, (unsigned long)consumed);
		failures++;
	}

	/* Tests nRunLength=1 (16 + cRaw) on row 0 (0x41) and delta row 1 (-1 => 0x40). */
	memset(out4, 0, sizeof(out4));
	consumed = 0U;
	err = rdp_planar_plane(vec4, sizeof(vec4), 63U, 2U, 1, out4, &consumed);
	if (err != RDP_OK || consumed != sizeof(vec4)) {
		fprintf(stderr, "FAIL planar spec vec4: err=%d consumed=%lu\n",
			err, (unsigned long)consumed);
		failures++;
	} else {
		for (i = 0U; i < 63U; i++) {
			if (out4[i] != 0x41U || out4[63U + i] != 0x40U) {
				fprintf(stderr, "FAIL planar spec vec4 col=%lu: r0=0x%02x r1=0x%02x\n",
					(unsigned long)i, (unsigned)out4[i], (unsigned)out4[63U + i]);
				failures++;
				break;
			}
		}
	}
}

/* Verifies that CLL=0 keeps R/B unswapped while CLL>0 swaps R and B. */
static void
test_planar_swap_behavior(
	void)
{
	/* CLL=0, CS=0, RLE=0, NA=1 (0x20): R=0x12, G=0x34, B=0x56. */
	static const uint8_t raw_rgb[] = { 0x20U, 0x12U, 0x34U, 0x56U };
	/* CLL=1, CS=0, RLE=0, NA=1 (0x21): Y=100, Co=+20, Cg=+10 -> pre-swap (110,110,70), post-swap (70,110,110). */
	static const uint8_t raw_ycocg[] = { 0x21U, 100U, 20U, 10U };
	struct guarded_canvas c;
	int init_err;
	int err;

	/* Allocates a 1x1 guarded canvas. */
	init_err = canvas_init(&c, 1U, 1U, STRIDE_PAD);
	if (init_err != 0) {
		failures++;
		return;
	}

	/* Decodes CLL=0 direct RGB and verifies no R/B swap. */
	err = rdp_planar_decode(raw_rgb, sizeof(raw_rgb), 1U, 1U, c.pixels, c.stride);
	if (err != RDP_OK || c.pixels[0] != 0xFF123456U) {
		fprintf(stderr, "FAIL planar CLL=0 RGB: err=%d pixel=0x%08x\n",
			err, (unsigned)c.pixels[0]);
		failures++;
	}

	/* The guards must be untouched. */
	(void)canvas_check_guards(&c, "planar-swap-rgb");

	/* Decodes CLL=1 AYCoCg and verifies R and B are swapped per MS-RDPEGDI 3.1.9.1.2. */
	err = rdp_planar_decode(raw_ycocg, sizeof(raw_ycocg), 1U, 1U, c.pixels, c.stride);
	if (err != RDP_OK || c.pixels[0] != 0xFF466E6EU) {
		fprintf(stderr, "FAIL planar CLL=1 YCoCg swap: err=%d pixel=0x%08x want=0xFF466E6E\n",
			err, (unsigned)c.pixels[0]);
		failures++;
	}

	/* The guards must be untouched. */
	(void)canvas_check_guards(&c, "planar-swap-ycocg");
	canvas_free(&c);
}

/* Exercises Planar encode/decode round-trips across all required sizes, CLLs, and flags. */
static void
test_planar_roundtrips(
	void)
{
	static const struct dim_case dims[] = {
		{ 1U, 1U },
		{ 3U, 5U },
		{ 16U, 16U },
		{ 17U, 9U },
		{ 64U, 64U },
		{ 200U, 3U }
	};
	size_t di;
	uint32_t cll;
	int cs;
	int rle;
	int na;
	int add_pad;
	uint32_t w;
	uint32_t h;
	size_t count;
	uint32_t *src;
	uint32_t *expected;
	struct enc_buf enc;
	struct guarded_canvas c;
	uint32_t y;
	uint32_t x;
	uint32_t got;
	uint32_t exp_px;
	uint32_t src_px;
	int tol;
	int diff;
	int init_err;
	int enc_err;
	int err;

	/* Tests each dimension across CLL 0..7, subsampling, RLE, alpha, and pad combinations. */
	for (di = 0U; di < sizeof(dims) / sizeof(dims[0]); di++) {
		w = dims[di].width;
		h = dims[di].height;
		count = (size_t)w * (size_t)h;

		/* Allocates source and reference pixel buffers. */
		src = (uint32_t *)malloc(count * sizeof(uint32_t));
		if (src == NULL) {
			failures++;
			return;
		}

		/* Allocates the reference picture. */
		expected = (uint32_t *)malloc(count * sizeof(uint32_t));
		if (expected == NULL) {
			free(src);
			failures++;
			return;
		}

		/* Initializes the guarded output canvas. */
		init_err = canvas_init(&c, w, h, STRIDE_PAD);
		if (init_err != 0) {
			free(expected);
			free(src);
			failures++;
			return;
		}

		/* Loops over every CLL 0..7, CS, RLE, and NA combination. */
		for (cll = 0U; cll <= 7U; cll++) {
			for (cs = 0; cs <= 1; cs++) {
				/* Skips CLL=0 with CS=1, which is forbidden by specification. */
				if (cll == 0U && cs != 0)
					continue;

				/* Uses 2x2-block images when cs=1 so quantization bounds hold cleanly. */
				fill_test_image(src, w, h, cs, cll + (uint32_t)di);
				for (rle = 0; rle <= 1; rle++) {
					for (na = 0; na <= 1; na++) {
						add_pad = 0;
						if (rle == 0 && ((cll + (uint32_t)na) & 1U) != 0U)
							add_pad = 1;

						/* Encodes the picture in this form. */
						enc_buf_init(&enc);
						enc_err = encode_planar_bitmap(&enc, src, w, h, cll, cs, rle, na, add_pad, expected);
						if (enc_err != 0) {
							enc_buf_free(&enc);
							failures++;
							continue;
						}

						/* Decodes into the guarded canvas and checks return code and guards. */
						err = rdp_planar_decode(enc.data, enc.len, w, h, c.pixels, c.stride);
						if (err != RDP_OK) {
							fprintf(stderr, "FAIL planar rt %ux%u cll=%u cs=%d rle=%d na=%d pad=%d: err=%d\n",
								w, h, cll, cs, rle, na, add_pad, err);
							failures++;
							enc_buf_free(&enc);
							continue;
						}

						/* The guards must be untouched. */
						(void)canvas_check_guards(&c, "planar-rt");

						/* Sets exact zero tolerance for CLL=0 and quantization tolerance for CLL>0. */
						if (cll == 0U) {
							tol = 0;
						} else {
							tol = (1 << cll) + 4;
						}

						/* Verifies every decoded pixel against reference output and source RGB. */
						for (y = 0U; y < h; y++) {
							for (x = 0U; x < w; x++) {
								got = c.pixels[(size_t)y * c.stride + (size_t)x];
								exp_px = expected[(size_t)y * (size_t)w + (size_t)x];
								src_px = src[(size_t)y * (size_t)w + (size_t)x];
								if (got != exp_px) {
									fprintf(stderr, "FAIL planar rt exact %ux%u cll=%u cs=%d rle=%d na=%d (%u,%u): got=0x%08x want=0x%08x\n",
										w, h, cll, cs, rle, na, x, y, (unsigned)got, (unsigned)exp_px);
									failures++;
									y = h;
									break;
								}

								/* Compares the pixel with the source. */
								diff = channel_diff(got, src_px);
								if ((got >> 24) != 0xFFU || diff > tol) {
									fprintf(stderr, "FAIL planar rt tol %ux%u cll=%u cs=%d (%u,%u): diff=%d tol=%d\n",
										w, h, cll, cs, x, y, diff, tol);
									failures++;
									y = h;
									break;
								}
							}
						}

						/* Releases the stream. */
						enc_buf_free(&enc);
					}
				}
			}
		}

		/* Tests uniform-row gradient image to exercise extra-long RLE runs across rows. */
		fill_solid_gradient_image(src, w, h);
		enc_buf_init(&enc);
		enc_err = encode_planar_bitmap(&enc, src, w, h, 0U, 0, 1, 0, 0, expected);
		if (enc_err == 0) {
			err = rdp_planar_decode(enc.data, enc.len, w, h, c.pixels, c.stride);
			if (err != RDP_OK) {
				fprintf(stderr, "FAIL planar rt longrun %ux%u: err=%d\n", w, h, err);
				failures++;
			} else {
				(void)canvas_check_guards(&c, "planar-rt-longrun");
				for (y = 0U; y < h; y++) {
					for (x = 0U; x < w; x++) {
						got = c.pixels[(size_t)y * c.stride + (size_t)x];
						exp_px = expected[(size_t)y * (size_t)w + (size_t)x];
						if (got != exp_px) {
							fprintf(stderr, "FAIL planar rt longrun %ux%u (%u,%u): got=0x%08x want=0x%08x\n",
								w, h, x, y, (unsigned)got, (unsigned)exp_px);
							failures++;
							y = h;
							break;
						}
					}
				}
			}
		} else {
			failures++;
		}

		/* Releases the stream before the next case. */
		enc_buf_free(&enc);

		/* Tests non-blocky patterned image with cs=1 to verify odd-edge chroma mapping. */
		fill_test_image(src, w, h, 0, 99U + (uint32_t)di);
		enc_buf_init(&enc);
		enc_err = encode_planar_bitmap(&enc, src, w, h, 2U, 1, 1, 0, 0, expected);
		if (enc_err == 0) {
			err = rdp_planar_decode(enc.data, enc.len, w, h, c.pixels, c.stride);
			if (err != RDP_OK) {
				fprintf(stderr, "FAIL planar rt pattern cs=1 %ux%u: err=%d\n", w, h, err);
				failures++;
			} else {
				(void)canvas_check_guards(&c, "planar-rt-pattern");
				for (y = 0U; y < h; y++) {
					for (x = 0U; x < w; x++) {
						got = c.pixels[(size_t)y * c.stride + (size_t)x];
						exp_px = expected[(size_t)y * (size_t)w + (size_t)x];
						if (got != exp_px) {
							fprintf(stderr, "FAIL planar rt pattern %ux%u (%u,%u): got=0x%08x want=0x%08x\n",
								w, h, x, y, (unsigned)got, (unsigned)exp_px);
							failures++;
							y = h;
							break;
						}
					}
				}
			}
		} else {
			failures++;
		}

		/* Releases everything. */
		enc_buf_free(&enc);
		canvas_free(&c);
		free(expected);
		free(src);
	}
}

/* Verifies four hand-written NSCodec byte sequences: raw, run, 255 boundary, and EndData edge. */
static void
test_nsc_handwritten_vectors(
	void)
{
	/* Sequence 1: 2x2 raw, CLL=1, CS=0, no alpha. */
	static const uint8_t seq_raw[] = {
		4U, 0U, 0U, 0U,
		4U, 0U, 0U, 0U,
		4U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U,
		1U, 0U, 0xAAU, 0x55U,
		100U, 128U, 200U, 10U,
		20U, 0xECU, 0U, 100U,
		10U, 0xF6U, 30U, 50U
	};
	static const uint32_t want_raw[4] = {
		0xFF6E6E46U, 0xFF76769EU, 0xFFAAE6AAU, 0xFF3C3C00U
	};

	/* Sequence 2: 8x1 RLE short run + raw alpha (skipped), CLL=2, CS=0. */
	static const uint8_t seq_run[] = {
		7U, 0U, 0U, 0U,
		7U, 0U, 0U, 0U,
		7U, 0U, 0U, 0U,
		8U, 0U, 0U, 0U,
		2U, 0U, 0U, 0U,
		0x50U, 0x50U, 0x02U, 0x51U, 0x52U, 0x53U, 0x54U,
		0x04U, 0x04U, 0x02U, 0x04U, 0x04U, 0x04U, 0x04U,
		0x7CU, 0x7CU, 0x02U, 0x7CU, 0x7CU, 0x7CU, 0x7CU,
		0x12U, 0x12U, 0x12U, 0x12U, 0x12U, 0x12U, 0x12U, 0x12U
	};
	static const uint32_t want_run[8] = {
		0xFF604850U, 0xFF604850U, 0xFF604850U, 0xFF604850U,
		0xFF614951U, 0xFF624A52U, 0xFF634B53U, 0xFF644C54U
	};

	/* Sequence 3a: 259x1 RLE with RunLengthFactor1 = 253 (run length 255). */
	static const uint8_t seq_b255[] = {
		7U, 0U, 0U, 0U,
		7U, 0U, 0U, 0U,
		7U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x40U, 0x40U, 0xFDU, 0x41U, 0x42U, 0x43U, 0x44U,
		0x00U, 0x00U, 0xFDU, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0xFDU, 0x00U, 0x00U, 0x00U, 0x00U
	};

	/* Sequence 3b: 260x1 RLE with RunLengthFactor1 = 254 (run length 256). */
	static const uint8_t seq_b256_short[] = {
		7U, 0U, 0U, 0U,
		7U, 0U, 0U, 0U,
		7U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x40U, 0x40U, 0xFEU, 0x41U, 0x42U, 0x43U, 0x44U,
		0x00U, 0x00U, 0xFEU, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0xFEU, 0x00U, 0x00U, 0x00U, 0x00U
	};

	/* Sequence 3c: 260x1 RLE with RunLengthFactor1 = 255 and u32 LE = 256. */
	static const uint8_t seq_b256_long[] = {
		11U, 0U, 0U, 0U,
		11U, 0U, 0U, 0U,
		11U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x40U, 0x40U, 0xFFU, 0x00U, 0x01U, 0x00U, 0x00U, 0x41U, 0x42U, 0x43U, 0x44U,
		0x00U, 0x00U, 0xFFU, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0xFFU, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
	};

	/* Sequence 3d: 261x1 RLE with RunLengthFactor1 = 255 and u32 LE = 257. */
	static const uint8_t seq_b257_long[] = {
		11U, 0U, 0U, 0U,
		11U, 0U, 0U, 0U,
		11U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x40U, 0x40U, 0xFFU, 0x01U, 0x01U, 0x00U, 0x00U, 0x41U, 0x42U, 0x43U, 0x44U,
		0x00U, 0x00U, 0xFFU, 0x01U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0xFFU, 0x01U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
	};

	/* Sequence 4: 10x1 RLE where the final literal 0xAA equals EndData[0] 0xAA. */
	static const uint8_t seq_end4[] = {
		8U, 0U, 0U, 0U,
		7U, 0U, 0U, 0U,
		7U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x20U, 0x20U, 0x03U, 0xAAU, 0xAAU, 0xBBU, 0xCCU, 0xDDU,
		0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x00U
	};
	static const uint32_t want_end4[10] = {
		0xFF202020U, 0xFF202020U, 0xFF202020U, 0xFF202020U, 0xFF202020U,
		0xFFAAAAAAU, 0xFFAAAAAAU, 0xFFBBBBBBU, 0xFFCCCCCCU, 0xFFDDDDDDU
	};

	struct guarded_canvas c;
	uint32_t i;
	int init_err;
	int cmp;
	int err;

	/* Checks hand-written sequence 1 (raw 2x2). */
	init_err = canvas_init(&c, 2U, 2U, STRIDE_PAD);
	if (init_err == 0) {
		err = rdp_nsc_decode(seq_raw, sizeof(seq_raw), 2U, 2U, c.pixels, c.stride);
		if (err != RDP_OK ||
		    c.pixels[0] != want_raw[0] || c.pixels[1] != want_raw[1] ||
		    c.pixels[c.stride] != want_raw[2] || c.pixels[c.stride + 1U] != want_raw[3]) {
			fprintf(stderr, "FAIL nsc seq_raw: err=%d got=[%08x %08x %08x %08x]\n",
				err, (unsigned)c.pixels[0], (unsigned)c.pixels[1],
				(unsigned)c.pixels[c.stride], (unsigned)c.pixels[c.stride + 1U]);
			failures++;
		}

		/* The guards must be untouched. */
		(void)canvas_check_guards(&c, "nsc-seq-raw");
		canvas_free(&c);
	} else {
		failures++;
	}

	/* Checks hand-written sequence 2 (short run + skipped alpha). */
	init_err = canvas_init(&c, 8U, 1U, STRIDE_PAD);
	if (init_err == 0) {
		err = rdp_nsc_decode(seq_run, sizeof(seq_run), 8U, 1U, c.pixels, c.stride);
		cmp = memcmp(c.pixels, want_run, sizeof(want_run));
		if (err != RDP_OK || cmp != 0) {
			fprintf(stderr, "FAIL nsc seq_run: err=%d\n", err);
			failures++;
		}

		/* The guards must be untouched. */
		(void)canvas_check_guards(&c, "nsc-seq-run");
		canvas_free(&c);
	} else {
		failures++;
	}

	/* Checks hand-written sequence 3a (run length 255 via f=253). */
	init_err = canvas_init(&c, 259U, 1U, STRIDE_PAD);
	if (init_err == 0) {
		err = rdp_nsc_decode(seq_b255, sizeof(seq_b255), 259U, 1U, c.pixels, c.stride);
		if (err != RDP_OK) {
			fprintf(stderr, "FAIL nsc seq_b255: err=%d\n", err);
			failures++;
		} else {
			for (i = 0U; i < 255U; i++) {
				if (c.pixels[i] != 0xFF404040U) {
					fprintf(stderr, "FAIL nsc seq_b255[%u]=0x%08x\n", i, (unsigned)c.pixels[i]);
					failures++;
					break;
				}
			}

			/* Checks the pixels on both sides of the run. */
			if (c.pixels[255] != 0xFF414141U ||
			    c.pixels[256] != 0xFF424242U ||
			    c.pixels[257] != 0xFF434343U ||
			    c.pixels[258] != 0xFF444444U) {
				fprintf(stderr, "FAIL nsc seq_b255 tail\n");
				failures++;
			}
		}

		/* The guards must be untouched. */
		(void)canvas_check_guards(&c, "nsc-seq-b255");
		canvas_free(&c);
	} else {
		failures++;
	}

	/* Checks hand-written sequence 3b (f=254 -> 256) and 3c (f=255, u32=256). */
	init_err = canvas_init(&c, 260U, 1U, STRIDE_PAD);
	if (init_err == 0) {
		err = rdp_nsc_decode(seq_b256_short, sizeof(seq_b256_short), 260U, 1U, c.pixels, c.stride);
		if (err != RDP_OK ||
		    c.pixels[255] != 0xFF404040U ||
		    c.pixels[256] != 0xFF414141U ||
		    c.pixels[259] != 0xFF444444U) {
			fprintf(stderr, "FAIL nsc seq_b256_short: err=%d\n", err);
			failures++;
		}

		/* A stream one byte short is checked for the guards only. */
		(void)canvas_check_guards(&c, "nsc-seq-b256-short");

		/* The longer run decodes. */
		err = rdp_nsc_decode(seq_b256_long, sizeof(seq_b256_long), 260U, 1U, c.pixels, c.stride);
		if (err != RDP_OK ||
		    c.pixels[0] != 0xFF404040U ||
		    c.pixels[255] != 0xFF404040U ||
		    c.pixels[256] != 0xFF414141U ||
		    c.pixels[259] != 0xFF444444U) {
			fprintf(stderr, "FAIL nsc seq_b256_long: err=%d\n", err);
			failures++;
		}

		/* The guards must be untouched. */
		(void)canvas_check_guards(&c, "nsc-seq-b256-long");
		canvas_free(&c);
	} else {
		failures++;
	}

	/* Checks hand-written sequence 3d (run length 257 via f=255 + u32 LE). */
	init_err = canvas_init(&c, 261U, 1U, STRIDE_PAD);
	if (init_err == 0) {
		err = rdp_nsc_decode(seq_b257_long, sizeof(seq_b257_long), 261U, 1U, c.pixels, c.stride);
		if (err != RDP_OK ||
		    c.pixels[0] != 0xFF404040U ||
		    c.pixels[256] != 0xFF404040U ||
		    c.pixels[257] != 0xFF414141U ||
		    c.pixels[260] != 0xFF444444U) {
			fprintf(stderr, "FAIL nsc seq_b257_long: err=%d\n", err);
			failures++;
		}

		/* The guards must be untouched. */
		(void)canvas_check_guards(&c, "nsc-seq-b257");
		canvas_free(&c);
	} else {
		failures++;
	}

	/* Checks hand-written sequence 4 (literal matching EndData[0]). */
	init_err = canvas_init(&c, 10U, 1U, STRIDE_PAD);
	if (init_err == 0) {
		err = rdp_nsc_decode(seq_end4, sizeof(seq_end4), 10U, 1U, c.pixels, c.stride);
		cmp = memcmp(c.pixels, want_end4, sizeof(want_end4));
		if (err != RDP_OK || cmp != 0) {
			fprintf(stderr, "FAIL nsc seq_end4: err=%d\n", err);
			failures++;
		}

		/* The guards must be untouched. */
		(void)canvas_check_guards(&c, "nsc-seq-end4");
		canvas_free(&c);
	} else {
		failures++;
	}
}

/* Verifies the 15x10 network dump example from MS-RDPNSC section 4. */
static void
test_nsc_spec_example(
	void)
{
	static const uint8_t compressed[158] = {
		0x71U, 0x00U, 0x00U, 0x00U, 0x07U, 0x00U, 0x00U, 0x00U,
		0x0BU, 0x00U, 0x00U, 0x00U, 0x07U, 0x00U, 0x00U, 0x00U,
		0x03U, 0x01U, 0x00U, 0x00U, 0x63U, 0x63U, 0x01U, 0x64U,
		0x64U, 0x00U, 0x63U, 0x63U, 0x02U, 0x64U, 0x64U, 0x00U,
		0x63U, 0x63U, 0x00U, 0x64U, 0x64U, 0x01U, 0x63U, 0x63U,
		0x01U, 0x64U, 0x64U, 0x01U, 0x63U, 0x63U, 0x01U, 0x64U,
		0x64U, 0x00U, 0x63U, 0x63U, 0x00U, 0x64U, 0x64U, 0x01U,
		0x63U, 0x63U, 0x00U, 0x64U, 0x64U, 0x0CU, 0x63U, 0x63U,
		0x00U, 0x64U, 0x64U, 0x0CU, 0x63U, 0x63U, 0x00U, 0x64U,
		0x64U, 0x0CU, 0x63U, 0x63U, 0x00U, 0x64U, 0x64U, 0x0CU,
		0x63U, 0x64U, 0x64U, 0x04U, 0x63U, 0x64U, 0x63U, 0x63U,
		0x00U, 0x64U, 0x64U, 0x03U, 0x63U, 0x64U, 0x64U, 0x03U,
		0x63U, 0x63U, 0x00U, 0x64U, 0x63U, 0x63U, 0x00U, 0x64U,
		0x64U, 0x03U, 0x65U, 0x63U, 0x64U, 0x64U, 0x01U, 0x63U,
		0x64U, 0x64U, 0x00U, 0x65U, 0x64U, 0x64U, 0x06U, 0x63U,
		0x64U, 0x64U, 0x00U, 0x63U, 0x63U, 0x00U, 0x64U, 0x64U,
		0x04U, 0x64U, 0x65U, 0x65U, 0x65U, 0x22U, 0x22U, 0x22U,
		0x22U, 0x22U, 0x22U, 0x22U, 0x37U, 0x37U, 0x19U, 0x36U,
		0x37U, 0x37U, 0x06U, 0x37U, 0x37U, 0x37U, 0x37U, 0xFFU,
		0xFFU, 0x90U, 0xFFU, 0xFFU, 0xFFU, 0xFFU
	};
	/* Expected 0xFFRRGGBB values converted from the BGRA dump in MS-RDPNSC section 4. */
	static const uint32_t expected_bgra_pixels[150] = {
		0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU,

		0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU,

		0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,

		0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,

		0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,

		0xFF0F3FFFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,

		0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF143CFFU, 0xFF133BFFU, 0xFF1040FFU, 0xFF0F3FFFU,
		0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,

		0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF133BFFU, 0xFF133BFFU, 0xFF1040FFU, 0xFF0F3FFFU,
		0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,

		0xFF1141FFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1141FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,

		0xFF1040FFU, 0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF0F3FFFU,
		0xFF0F3FFFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU,
		0xFF1040FFU, 0xFF1040FFU, 0xFF1040FFU, 0xFF1141FFU, 0xFF1141FFU
	};
	struct guarded_canvas c;
	uint32_t y;
	uint32_t x;
	uint32_t got;
	uint32_t want;
	int init_err;
	int err;

	/* Decodes the 15x10 stream and compares every single pixel against section 4. */
	init_err = canvas_init(&c, 15U, 10U, STRIDE_PAD);
	if (init_err != 0) {
		failures++;
		return;
	}

	/* Decodes the example of the specification. */
	err = rdp_nsc_decode(compressed, sizeof(compressed), 15U, 10U, c.pixels, c.stride);
	if (err != RDP_OK) {
		fprintf(stderr, "FAIL nsc spec section 4: err=%d\n", err);
		failures++;
	} else {
		for (y = 0U; y < 10U; y++) {
			for (x = 0U; x < 15U; x++) {
				got = c.pixels[(size_t)y * c.stride + (size_t)x];
				want = expected_bgra_pixels[y * 15U + x];
				if (got != want) {
					fprintf(stderr, "FAIL nsc spec section 4 (%u,%u): got=0x%08x want=0x%08x\n",
						x, y, (unsigned)got, (unsigned)want);
					failures++;
					y = 10U;
					break;
				}
			}
		}
	}

	/* The guards must be untouched. */
	(void)canvas_check_guards(&c, "nsc-spec-sec4");
	canvas_free(&c);
}

/* Exercises NSCodec encode/decode round-trips across all required sizes, CLLs, and flags. */
static void
test_nsc_roundtrips(
	void)
{
	static const struct dim_case dims[] = {
		{ 1U, 1U },
		{ 3U, 5U },
		{ 16U, 16U },
		{ 17U, 9U },
		{ 64U, 64U },
		{ 200U, 3U }
	};
	size_t di;
	uint32_t cll;
	int cs;
	int use_rle;
	int with_alpha;
	uint32_t w;
	uint32_t h;
	size_t count;
	uint32_t *src;
	uint32_t *expected;
	struct enc_buf enc;
	struct guarded_canvas c;
	uint32_t y;
	uint32_t x;
	uint32_t got;
	uint32_t exp_px;
	uint32_t src_px;
	int tol;
	int diff;
	int init_err;
	int enc_err;
	int err;

	/* Tests each dimension across CLL 1..7, subsampling, raw/RLE, and alpha presence. */
	for (di = 0U; di < sizeof(dims) / sizeof(dims[0]); di++) {
		w = dims[di].width;
		h = dims[di].height;
		count = (size_t)w * (size_t)h;

		/* Allocates source and reference pixel buffers. */
		src = (uint32_t *)malloc(count * sizeof(uint32_t));
		if (src == NULL) {
			failures++;
			return;
		}

		/* Allocates the reference picture. */
		expected = (uint32_t *)malloc(count * sizeof(uint32_t));
		if (expected == NULL) {
			free(src);
			failures++;
			return;
		}

		/* Initializes the guarded output canvas. */
		init_err = canvas_init(&c, w, h, STRIDE_PAD);
		if (init_err != 0) {
			free(expected);
			free(src);
			failures++;
			return;
		}

		/* Runs every color loss level and subsampling. */
		for (cll = 1U; cll <= 7U; cll++) {
			for (cs = 0; cs <= 1; cs++) {
				fill_test_image(src, w, h, cs, 17U + cll + (uint32_t)di);
				for (use_rle = 0; use_rle <= 1; use_rle++) {
					for (with_alpha = 0; with_alpha <= 1; with_alpha++) {
						enc_buf_init(&enc);
						enc_err = encode_nsc_bitmap(&enc, src, w, h, cll, cs, use_rle, with_alpha, expected);
						if (enc_err != 0) {
							enc_buf_free(&enc);
							failures++;
							continue;
						}

						/* Decodes what was encoded. */
						err = rdp_nsc_decode(enc.data, enc.len, w, h, c.pixels, c.stride);
						if (err != RDP_OK) {
							fprintf(stderr, "FAIL nsc rt %ux%u cll=%u cs=%d rle=%d alpha=%d: err=%d\n",
								w, h, cll, cs, use_rle, with_alpha, err);
							failures++;
							enc_buf_free(&enc);
							continue;
						}

						/* The guards must be untouched. */
						(void)canvas_check_guards(&c, "nsc-rt");

						/* Checks exact match against reference and RGB tolerance against source. */
						tol = (1 << cll) + 4;
						for (y = 0U; y < h; y++) {
							for (x = 0U; x < w; x++) {
								got = c.pixels[(size_t)y * c.stride + (size_t)x];
								exp_px = expected[(size_t)y * (size_t)w + (size_t)x];
								src_px = src[(size_t)y * (size_t)w + (size_t)x];
								if (got != exp_px) {
									fprintf(stderr, "FAIL nsc rt exact %ux%u cll=%u cs=%d rle=%d (%u,%u): got=0x%08x want=0x%08x\n",
										w, h, cll, cs, use_rle, x, y, (unsigned)got, (unsigned)exp_px);
									failures++;
									y = h;
									break;
								}

								/* Compares the pixel with the source. */
								diff = channel_diff(got, src_px);
								if ((got >> 24) != 0xFFU || diff > tol) {
									fprintf(stderr, "FAIL nsc rt tol %ux%u cll=%u cs=%d (%u,%u): diff=%d tol=%d\n",
										w, h, cll, cs, x, y, diff, tol);
									failures++;
									y = h;
									break;
								}
							}
						}

						/* Releases the stream. */
						enc_buf_free(&enc);
					}
				}
			}
		}

		/* Tests uniform-row gradient image to exercise >=256 RLE runs in NSCodec. */
		fill_solid_gradient_image(src, w, h);
		enc_buf_init(&enc);
		enc_err = encode_nsc_bitmap(&enc, src, w, h, 2U, 0, 1, 1, expected);
		if (enc_err == 0) {
			err = rdp_nsc_decode(enc.data, enc.len, w, h, c.pixels, c.stride);
			if (err != RDP_OK) {
				fprintf(stderr, "FAIL nsc rt longrun %ux%u: err=%d\n", w, h, err);
				failures++;
			} else {
				(void)canvas_check_guards(&c, "nsc-rt-longrun");
				for (y = 0U; y < h; y++) {
					for (x = 0U; x < w; x++) {
						got = c.pixels[(size_t)y * c.stride + (size_t)x];
						exp_px = expected[(size_t)y * (size_t)w + (size_t)x];
						if (got != exp_px) {
							fprintf(stderr, "FAIL nsc rt longrun %ux%u (%u,%u): got=0x%08x want=0x%08x\n",
								w, h, x, y, (unsigned)got, (unsigned)exp_px);
							failures++;
							y = h;
							break;
						}
					}
				}
			}
		} else {
			failures++;
		}

		/* Releases the stream before the next case. */
		enc_buf_free(&enc);

		/* Tests non-blocky pattern with cs=1 to verify padded stride and odd-edge chroma. */
		fill_test_image(src, w, h, 0, 123U + (uint32_t)di);
		enc_buf_init(&enc);
		enc_err = encode_nsc_bitmap(&enc, src, w, h, 3U, 1, 1, 1, expected);
		if (enc_err == 0) {
			err = rdp_nsc_decode(enc.data, enc.len, w, h, c.pixels, c.stride);
			if (err != RDP_OK) {
				fprintf(stderr, "FAIL nsc rt pattern cs=1 %ux%u: err=%d\n", w, h, err);
				failures++;
			} else {
				(void)canvas_check_guards(&c, "nsc-rt-pattern");
				for (y = 0U; y < h; y++) {
					for (x = 0U; x < w; x++) {
						got = c.pixels[(size_t)y * c.stride + (size_t)x];
						exp_px = expected[(size_t)y * (size_t)w + (size_t)x];
						if (got != exp_px) {
							fprintf(stderr, "FAIL nsc rt pattern %ux%u (%u,%u): got=0x%08x want=0x%08x\n",
								w, h, x, y, (unsigned)got, (unsigned)exp_px);
							failures++;
							y = h;
							break;
						}
					}
				}
			}
		} else {
			failures++;
		}

		/* Releases everything. */
		enc_buf_free(&enc);
		canvas_free(&c);
		free(expected);
		free(src);
	}
}

/* Verifies that every 1-byte truncation of Planar streams fails safely (except optional raw pad). */
static void
test_truncations_planar(
	void)
{
	uint32_t src[17U * 9U];
	struct enc_buf enc;
	struct guarded_canvas c;
	uint8_t *exact;
	size_t alloc_len;
	size_t trunc_len;
	int mode;
	int rle;
	int cs;
	int na;
	int add_pad;
	uint32_t cll;
	int init_err;
	int enc_err;
	int push_err;
	int err;

	/* Builds one 17x9 image and exercises five Planar stream variants. */
	fill_test_image(src, 17U, 9U, 0, 7U);
	init_err = canvas_init(&c, 17U, 9U, STRIDE_PAD);
	if (init_err != 0) {
		failures++;
		return;
	}

	/* Cuts every form of the stream at every length. */
	for (mode = 0; mode < 5; mode++) {
		if (mode == 0) {
			cll = 0U;
		} else {
			cll = 3U;
		}

		/* The later modes subsample. */
		if (mode >= 3) {
			cs = 1;
		} else {
			cs = 0;
		}

		/* Two modes use run-length coding. */
		if (mode == 2 || mode == 4) {
			rle = 1;
		} else {
			rle = 0;
		}

		/* Two modes leave out the alpha plane. */
		if (mode == 1 || mode == 4) {
			na = 1;
		} else {
			na = 0;
		}

		/* One mode adds the padding byte. */
		if (mode == 1) {
			add_pad = 1;
		} else {
			add_pad = 0;
		}

		/* Encodes the picture in this form. */
		enc_buf_init(&enc);
		enc_err = encode_planar_bitmap(&enc, src, 17U, 9U, cll, cs, rle, na, add_pad, NULL);
		if (enc_err != 0) {
			enc_buf_free(&enc);
			failures++;
			continue;
		}

		/* Truncates by one byte at a time down to zero in exact-sized ASan buffers. */
		for (trunc_len = 0U; trunc_len < enc.len; trunc_len++) {
			alloc_len = trunc_len;
			if (alloc_len == 0U)
				alloc_len = 1U;

			/* Copies the cut stream into an allocation of its exact size. */
			exact = (uint8_t *)malloc(alloc_len);
			if (exact == NULL) {
				failures++;
				break;
			}

			/* Fills the copy. */
			if (trunc_len > 0U)
				memcpy(exact, enc.data, trunc_len);

			/* Decodes the cut stream. */
			err = rdp_planar_decode(exact, trunc_len, 17U, 9U, c.pixels, c.stride);
			if (add_pad != 0 && trunc_len == enc.len - 1U) {
				if (err != RDP_OK) {
					fprintf(stderr, "FAIL planar trunc optional pad mode=%d: err=%d\n", mode, err);
					failures++;
				}
			} else {
				if (err != RDP_ERR_PROTO) {
					fprintf(stderr, "FAIL planar trunc mode=%d len=%lu/%lu: err=%d\n",
						mode, (unsigned long)trunc_len, (unsigned long)enc.len, err);
					failures++;
					free(exact);
					break;
				}
			}

			/* The guards must be untouched. */
			(void)canvas_check_guards(&c, "planar-trunc");
			free(exact);
		}

		/* Verifies extra trailing bytes: raw allows +1 pad (not +2), RLE rejects +1. */
		if (rle == 0 && add_pad == 0) {
			push_err = enc_buf_push(&enc, 0x00U);
			if (push_err == 0) {
				err = rdp_planar_decode(enc.data, enc.len, 17U, 9U, c.pixels, c.stride);
				if (err != RDP_OK) {
					fprintf(stderr, "FAIL planar raw +1 pad mode=%d: err=%d\n", mode, err);
					failures++;
				}
			}

			/* A stream with one byte too many is also decoded. */
			push_err = enc_buf_push(&enc, 0x00U);
			if (push_err == 0) {
				err = rdp_planar_decode(enc.data, enc.len, 17U, 9U, c.pixels, c.stride);
				if (err != RDP_ERR_PROTO) {
					fprintf(stderr, "FAIL planar raw +2 pad mode=%d: err=%d\n", mode, err);
					failures++;
				}
			}
		} else if (rle != 0) {
			push_err = enc_buf_push(&enc, 0x00U);
			if (push_err == 0) {
				err = rdp_planar_decode(enc.data, enc.len, 17U, 9U, c.pixels, c.stride);
				if (err != RDP_ERR_PROTO) {
					fprintf(stderr, "FAIL planar rle +1 trailing mode=%d: err=%d\n", mode, err);
					failures++;
				}
			}
		}

		/* Releases the stream. */
		enc_buf_free(&enc);
	}

	/* Releases the canvas. */
	canvas_free(&c);
}

/* Verifies that every 1-byte truncation of NSCodec streams fails cleanly with RDP_ERR_PROTO. */
static void
test_truncations_nsc(
	void)
{
	uint32_t src[17U * 9U];
	struct enc_buf enc;
	struct guarded_canvas c;
	uint8_t *exact;
	size_t alloc_len;
	size_t trunc_len;
	int mode;
	int cs;
	int use_rle;
	int with_alpha;
	int init_err;
	int enc_err;
	int err;

	/* Builds one 17x9 image and exercises four NSCodec stream variants. */
	fill_test_image(src, 17U, 9U, 0, 11U);
	init_err = canvas_init(&c, 17U, 9U, STRIDE_PAD);
	if (init_err != 0) {
		failures++;
		return;
	}

	/* Cuts every form of the stream at every length. */
	for (mode = 0; mode < 4; mode++) {
		if (mode >= 2) {
			cs = 1;
		} else {
			cs = 0;
		}

		/* Takes the mode's run-length and alpha choices. */
		use_rle = mode & 1;
		if (mode == 1 || mode == 3) {
			with_alpha = 1;
		} else {
			with_alpha = 0;
		}

		/* Encodes the picture in this form. */
		enc_buf_init(&enc);
		enc_err = encode_nsc_bitmap(&enc, src, 17U, 9U, 2U, cs, use_rle, with_alpha, NULL);
		if (enc_err != 0) {
			enc_buf_free(&enc);
			failures++;
			continue;
		}

		/* Truncates one byte at a time down to zero in exact-sized ASan buffers. */
		for (trunc_len = 0U; trunc_len < enc.len; trunc_len++) {
			alloc_len = trunc_len;
			if (alloc_len == 0U)
				alloc_len = 1U;

			/* Copies the cut stream into an allocation of its exact size. */
			exact = (uint8_t *)malloc(alloc_len);
			if (exact == NULL) {
				failures++;
				break;
			}

			/* Fills the copy. */
			if (trunc_len > 0U)
				memcpy(exact, enc.data, trunc_len);

			/* A cut stream is refused. */
			err = rdp_nsc_decode(exact, trunc_len, 17U, 9U, c.pixels, c.stride);
			if (err != RDP_ERR_PROTO) {
				fprintf(stderr, "FAIL nsc trunc mode=%d len=%lu/%lu: err=%d\n",
					mode, (unsigned long)trunc_len, (unsigned long)enc.len, err);
				failures++;
				free(exact);
				break;
			}

			/* The guards must be untouched. */
			(void)canvas_check_guards(&c, "nsc-trunc");
			free(exact);
		}

		/* Releases the stream. */
		enc_buf_free(&enc);
	}

	/* Releases the canvas. */
	canvas_free(&c);
}

/* Verifies protocol and parameter error rejection across Planar and NSCodec. */
static void
test_invalid_inputs(
	void)
{
	/* Planar: CLL=0 with CS=1 (0x28). */
	static const uint8_t pl_bad_cs[] = { 0x28U, 0U, 0U, 0U };
	/* Planar RLE: control byte 0x00 is illegal. */
	static const uint8_t pl_ctrl0[] = { 0x30U, 0x00U, 0x10U, 0U, 0x10U, 0U };
	/* Planar RLE: segment overflows 2-pixel row width (raw=1, run=3 => 4 > 2). */
	static const uint8_t pl_row_ovf[] = { 0x30U, 0x13U, 0xAAU, 0x20U, 0U, 0U, 0x20U, 0U, 0U };
	/* Planar RLE: tiny payload claiming 8192x8192 must reject before allocating. */
	static const uint8_t pl_huge[] = { 0x30U, 0xF2U, 0xF2U, 0xF2U };

	/* NSCodec: CLL=0, CLL=8, CS=2, zero Y/Co/Cg, overflow length, bad RLE. */
	static const uint8_t nsc_cll0[] = {
		1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U, 1U, 1U, 1U
	};
	static const uint8_t nsc_cll8[] = {
		1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		8U, 0U, 0U, 0U, 1U, 1U, 1U
	};
	static const uint8_t nsc_cs2[] = {
		1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 2U, 0U, 0U, 1U, 1U, 1U
	};
	static const uint8_t nsc_y0[] = {
		0U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U, 1U, 1U
	};
	static const uint8_t nsc_co0[] = {
		1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U, 1U, 1U
	};
	static const uint8_t nsc_cg0[] = {
		1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U, 1U, 1U
	};
	static const uint8_t nsc_len_wrap[] = {
		0xFFU, 0xFFU, 0xFFU, 0xFFU, 1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U, 1U, 1U, 1U
	};
	static const uint8_t nsc_y_big[] = {
		2U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U, 1U, 1U, 1U, 1U
	};
	static const uint8_t nsc_a_big[] = {
		1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 2U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U, 1U, 1U, 1U, 0U, 0U
	};
	/* NSCodec RLE: run length 5 exceeds remaining-4 (8 - 4 = 4). */
	static const uint8_t nsc_run_ovf[] = {
		7U, 0U, 0U, 0U, 8U, 0U, 0U, 0U, 8U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x11U, 0x11U, 0x03U, 0x22U, 0x33U, 0x44U, 0x55U,
		0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U
	};
	/* NSCodec RLE: leftover segment byte after output filled (raw=9, y_len=8, seg_len=4). */
	static const uint8_t nsc_leftover[] = {
		8U, 0U, 0U, 0U, 9U, 0U, 0U, 0U, 9U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x11U, 0x11U, 0x03U, 0x99U, 0x22U, 0x33U, 0x44U, 0x55U,
		0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U
	};
	/* NSCodec RLE: f=255 with only 3 bytes of RunLengthFactor2 before EndData. */
	static const uint8_t nsc_short_u32[] = {
		10U, 0U, 0U, 0U, 16U, 0U, 0U, 0U, 16U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x11U, 0x11U, 0xFFU, 0x01U, 0x00U, 0x00U, 0x22U, 0x33U, 0x44U, 0x55U,
		0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U
	};
	/* NSCodec RLE: f=255 with zero u32 run length. */
	static const uint8_t nsc_run0[] = {
		11U, 0U, 0U, 0U, 16U, 0U, 0U, 0U, 16U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x11U, 0x11U, 0xFFU, 0x00U, 0x00U, 0x00U, 0x00U, 0x22U, 0x33U, 0x44U, 0x55U,
		0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U
	};
	/* NSCodec RLE: raw=4 with plane_len=2 (< 4 EndData). */
	static const uint8_t nsc_small_rle[] = {
		2U, 0U, 0U, 0U, 4U, 0U, 0U, 0U, 4U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
		1U, 0U, 0U, 0U,
		0x11U, 0x22U,
		0U, 0U, 0U, 0U,
		0U, 0U, 0U, 0U
	};
	uint32_t px[16];
	int err;

	/* Checks Planar argument and geometry rejections. */
	err = rdp_planar_decode(NULL, 4U, 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid planar NULL data: err=%d\n", err);
		failures++;
	}

	/* A missing destination is refused. */
	err = rdp_planar_decode(pl_bad_cs, sizeof(pl_bad_cs), 1U, 1U, NULL, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid planar NULL pixels: err=%d\n", err);
		failures++;
	}

	/* A width of zero is refused. */
	err = rdp_planar_decode(pl_bad_cs, sizeof(pl_bad_cs), 0U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid planar w=0: err=%d\n", err);
		failures++;
	}

	/* A width over the limit is refused. */
	err = rdp_planar_decode(pl_bad_cs, sizeof(pl_bad_cs), 8193U, 1U, px, 8193U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid planar w=8193: err=%d\n", err);
		failures++;
	}

	/* A stride below the width is refused. */
	err = rdp_planar_decode(pl_bad_cs, sizeof(pl_bad_cs), 4U, 1U, px, 3U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid planar stride<w: err=%d\n", err);
		failures++;
	}

	/* Subsampling without color loss is refused. */
	err = rdp_planar_decode(pl_bad_cs, sizeof(pl_bad_cs), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid planar cll=0 cs=1: err=%d\n", err);
		failures++;
	}

	/* A zero control byte is refused. */
	err = rdp_planar_decode(pl_ctrl0, sizeof(pl_ctrl0), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid planar ctrl=0: err=%d\n", err);
		failures++;
	}

	/* A run past the end of the row is refused. */
	err = rdp_planar_decode(pl_row_ovf, sizeof(pl_row_ovf), 2U, 1U, px, 2U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid planar row overflow: err=%d\n", err);
		failures++;
	}

	/* A picture too large for its data is refused. */
	err = rdp_planar_decode(pl_huge, sizeof(pl_huge), 8192U, 8192U, px, 8192U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid planar huge dims: err=%d\n", err);
		failures++;
	}

	/* Checks NSCodec argument, header, length, and RLE rejections. */
	err = rdp_nsc_decode(NULL, sizeof(nsc_cll0), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc NULL data: err=%d\n", err);
		failures++;
	}

	/* A missing destination is refused. */
	err = rdp_nsc_decode(nsc_cll0, sizeof(nsc_cll0), 1U, 1U, NULL, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc NULL pixels: err=%d\n", err);
		failures++;
	}

	/* A width of zero is refused. */
	err = rdp_nsc_decode(nsc_cll0, sizeof(nsc_cll0), 0U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc w=0: err=%d\n", err);
		failures++;
	}

	/* A height over the limit is refused. */
	err = rdp_nsc_decode(nsc_cll0, sizeof(nsc_cll0), 1U, 8193U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc h=8193: err=%d\n", err);
		failures++;
	}

	/* A stride below the width is refused. */
	err = rdp_nsc_decode(nsc_cll0, sizeof(nsc_cll0), 4U, 1U, px, 3U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc stride<w: err=%d\n", err);
		failures++;
	}

	/* A color loss level of zero is refused. */
	err = rdp_nsc_decode(nsc_cll0, sizeof(nsc_cll0), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc cll=0: err=%d\n", err);
		failures++;
	}

	/* A color loss level of eight is refused. */
	err = rdp_nsc_decode(nsc_cll8, sizeof(nsc_cll8), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc cll=8: err=%d\n", err);
		failures++;
	}

	/* A subsampling level of two is refused. */
	err = rdp_nsc_decode(nsc_cs2, sizeof(nsc_cs2), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc cs=2: err=%d\n", err);
		failures++;
	}

	/* An empty luma plane is refused. */
	err = rdp_nsc_decode(nsc_y0, sizeof(nsc_y0), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc y_len=0: err=%d\n", err);
		failures++;
	}

	/* An empty Cb plane is refused. */
	err = rdp_nsc_decode(nsc_co0, sizeof(nsc_co0), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc co_len=0: err=%d\n", err);
		failures++;
	}

	/* An empty Cr plane is refused. */
	err = rdp_nsc_decode(nsc_cg0, sizeof(nsc_cg0), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc cg_len=0: err=%d\n", err);
		failures++;
	}

	/* Plane lengths that wrap are refused. */
	err = rdp_nsc_decode(nsc_len_wrap, sizeof(nsc_len_wrap), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc len_wrap: err=%d\n", err);
		failures++;
	}

	/* A luma length past the data is refused. */
	err = rdp_nsc_decode(nsc_y_big, sizeof(nsc_y_big), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc y_big: err=%d\n", err);
		failures++;
	}

	/* An alpha length past the data is refused. */
	err = rdp_nsc_decode(nsc_a_big, sizeof(nsc_a_big), 1U, 1U, px, 1U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc a_big: err=%d\n", err);
		failures++;
	}

	/* A run past the end of the plane is refused. */
	err = rdp_nsc_decode(nsc_run_ovf, sizeof(nsc_run_ovf), 8U, 1U, px, 8U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc run_ovf: err=%d\n", err);
		failures++;
	}

	/* Bytes left over are refused. */
	err = rdp_nsc_decode(nsc_leftover, sizeof(nsc_leftover), 9U, 1U, px, 9U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc leftover: err=%d\n", err);
		failures++;
	}

	/* A cut run length is refused. */
	err = rdp_nsc_decode(nsc_short_u32, sizeof(nsc_short_u32), 16U, 1U, px, 16U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc short_u32: err=%d\n", err);
		failures++;
	}

	/* A run of length zero is refused. */
	err = rdp_nsc_decode(nsc_run0, sizeof(nsc_run0), 16U, 1U, px, 16U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc run0: err=%d\n", err);
		failures++;
	}

	/* A run-length plane that is too small is refused. */
	err = rdp_nsc_decode(nsc_small_rle, sizeof(nsc_small_rle), 4U, 1U, px, 4U);
	if (err != RDP_ERR_PROTO) {
		fprintf(stderr, "FAIL invalid nsc small_rle: err=%d\n", err);
		failures++;
	}
}

/* Fuzzes rdp_planar_decode 50,000 times with 1..8 byte mutations and guard checks. */
static void
test_fuzz_planar(
	void)
{
	static const struct dim_case dims[6] = {
		{ 1U, 1U },
		{ 3U, 5U },
		{ 8U, 4U },
		{ 17U, 9U },
		{ 32U, 8U },
		{ 64U, 3U }
	};
	struct enc_buf seeds[6];
	struct guarded_canvas canvases[6];
	uint32_t *img;
	uint8_t *mut;
	size_t i;
	size_t iter;
	size_t idx;
	size_t mut_len;
	uint32_t cll;
	uint32_t flips;
	uint32_t f;
	uint32_t pos;
	int cs;
	int rle;
	int na;
	int add_pad;
	int init_err;
	int guard_err;
	int err;

	/* Builds six valid seed streams covering raw, RLE, RGB, YCoCg, CS, and alpha. */
	for (i = 0U; i < 6U; i++) {
		enc_buf_init(&seeds[i]);
		init_err = canvas_init(&canvases[i], dims[i].width, dims[i].height, STRIDE_PAD);
		if (init_err != 0) {
			failures++;
			return;
		}

		/* Makes the picture of this seed. */
		img = (uint32_t *)malloc((size_t)dims[i].width * (size_t)dims[i].height * sizeof(uint32_t));
		if (img == NULL) {
			failures++;
			return;
		}

		/* The first seed has no color loss. */
		if (i == 0U) {
			cll = 0U;
		} else {
			cll = (uint32_t)(i + 1U);
		}

		/* The later seeds subsample. */
		if (i >= 3U) {
			cs = 1;
		} else {
			cs = 0;
		}

		/* Every other seed is run-length coded. */
		if (i % 2U == 1U) {
			rle = 1;
		} else {
			rle = 0;
		}

		/* Every third seed changes the alpha plane. */
		if (i % 3U == 0U) {
			na = 1;
		} else {
			na = 0;
		}

		/* One seed adds the padding byte. */
		if (i == 2U) {
			add_pad = 1;
		} else {
			add_pad = 0;
		}

		/* Encodes the seed. */
		fill_test_image(img, dims[i].width, dims[i].height, 0, (uint32_t)i + 50U);
		err = encode_planar_bitmap(&seeds[i], img, dims[i].width, dims[i].height,
					   cll, cs, rle, na, add_pad, NULL);
		free(img);
		if (err != 0) {
			failures++;
			return;
		}
	}

	/* Mutates 1..8 random bytes for 50,000 iterations in exact-sized ASan buffers. */
	for (iter = 0U; iter < FUZZ_ITERS; iter++) {
		idx = (size_t)prng_below(6U);
		mut_len = seeds[idx].len;
		if ((iter & 7U) == 7U && mut_len > 1U)
			mut_len = (size_t)prng_below((uint32_t)mut_len) + 1U;

		/* Allocates the changed copy. */
		mut = (uint8_t *)malloc(mut_len);
		if (mut == NULL) {
			failures++;
			break;
		}

		/* Copies the seed and flips bytes. */
		memcpy(mut, seeds[idx].data, mut_len);
		flips = prng_below(8U) + 1U;
		for (f = 0U; f < flips; f++) {
			pos = prng_below((uint32_t)mut_len);
			mut[pos] = (uint8_t)prng_below(256U);
		}

		/* Decodes the changed copy. */
		err = rdp_planar_decode(mut, mut_len, dims[idx].width, dims[idx].height,
					canvases[idx].pixels, canvases[idx].stride);
		if (err != RDP_OK && err != RDP_ERR_PROTO) {
			fprintf(stderr, "FAIL planar fuzz iter=%lu: unexpected err=%d\n",
				(unsigned long)iter, err);
			failures++;
			free(mut);
			break;
		}

		/* The guards must be untouched. */
		guard_err = canvas_check_guards(&canvases[idx], "planar-fuzz");
		if (guard_err != 0) {
			free(mut);
			break;
		}

		/* Releases the copy. */
		free(mut);
	}

	/* Releases seed buffers and guarded canvases. */
	for (i = 0U; i < 6U; i++) {
		enc_buf_free(&seeds[i]);
		canvas_free(&canvases[i]);
	}
}

/* Fuzzes rdp_nsc_decode 50,000 times with 1..8 byte mutations and guard checks. */
static void
test_fuzz_nsc(
	void)
{
	static const struct dim_case dims[6] = {
		{ 1U, 1U },
		{ 3U, 5U },
		{ 8U, 4U },
		{ 17U, 9U },
		{ 32U, 8U },
		{ 64U, 3U }
	};
	struct enc_buf seeds[6];
	struct guarded_canvas canvases[6];
	uint32_t *img;
	uint8_t *mut;
	size_t i;
	size_t iter;
	size_t idx;
	size_t mut_len;
	uint32_t flips;
	uint32_t f;
	uint32_t pos;
	int cs;
	int use_rle;
	int with_alpha;
	int init_err;
	int guard_err;
	int err;

	/* Builds six valid NSCodec seed streams covering raw, RLE, CS, and alpha. */
	for (i = 0U; i < 6U; i++) {
		enc_buf_init(&seeds[i]);
		init_err = canvas_init(&canvases[i], dims[i].width, dims[i].height, STRIDE_PAD);
		if (init_err != 0) {
			failures++;
			return;
		}

		/* Makes the picture of this seed. */
		img = (uint32_t *)malloc((size_t)dims[i].width * (size_t)dims[i].height * sizeof(uint32_t));
		if (img == NULL) {
			failures++;
			return;
		}

		/* The later seeds subsample. */
		if (i >= 3U) {
			cs = 1;
		} else {
			cs = 0;
		}

		/* Every other seed is run-length coded. */
		if (i % 2U == 1U) {
			use_rle = 1;
		} else {
			use_rle = 0;
		}

		/* Every third seed changes the alpha plane. */
		if (i % 3U == 0U) {
			with_alpha = 1;
		} else {
			with_alpha = 0;
		}

		/* Encodes the seed. */
		fill_test_image(img, dims[i].width, dims[i].height, 0, (uint32_t)i + 80U);
		err = encode_nsc_bitmap(&seeds[i], img, dims[i].width, dims[i].height,
					(uint32_t)(i + 1U), cs, use_rle, with_alpha, NULL);
		free(img);
		if (err != 0) {
			failures++;
			return;
		}
	}

	/* Mutates 1..8 random bytes for 50,000 iterations in exact-sized ASan buffers. */
	for (iter = 0U; iter < FUZZ_ITERS; iter++) {
		idx = (size_t)prng_below(6U);
		mut_len = seeds[idx].len;
		if ((iter & 7U) == 7U && mut_len > 1U)
			mut_len = (size_t)prng_below((uint32_t)mut_len) + 1U;

		/* Allocates the changed copy. */
		mut = (uint8_t *)malloc(mut_len);
		if (mut == NULL) {
			failures++;
			break;
		}

		/* Copies the seed and flips bytes. */
		memcpy(mut, seeds[idx].data, mut_len);
		flips = prng_below(8U) + 1U;
		for (f = 0U; f < flips; f++) {
			pos = prng_below((uint32_t)mut_len);
			mut[pos] = (uint8_t)prng_below(256U);
		}

		/* Decodes the changed copy. */
		err = rdp_nsc_decode(mut, mut_len, dims[idx].width, dims[idx].height,
				     canvases[idx].pixels, canvases[idx].stride);
		if (err != RDP_OK && err != RDP_ERR_PROTO) {
			fprintf(stderr, "FAIL nsc fuzz iter=%lu: unexpected err=%d\n",
				(unsigned long)iter, err);
			failures++;
			free(mut);
			break;
		}

		/* The guards must be untouched. */
		guard_err = canvas_check_guards(&canvases[idx], "nsc-fuzz");
		if (guard_err != 0) {
			free(mut);
			break;
		}

		/* Releases the copy. */
		free(mut);
	}

	/* Releases seed buffers and guarded canvases. */
	for (i = 0U; i < 6U; i++) {
		enc_buf_free(&seeds[i]);
		canvas_free(&canvases[i]);
	}
}
