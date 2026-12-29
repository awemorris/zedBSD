/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPEGDI RDP 6.0 planar bitmap codec decoder.
 */

#include "codec-planar.h"
#include "rdp.h"

#include <stdlib.h>
#include <string.h>

/* Maximum total pixels accepted in a single planar bitmap (2^26). */
#define PLANAR_MAX_PIXELS		67108864UL

/* Maximum pixels produced by one RDP 6.0 RLE segment (32 + 15). */
#define PLANAR_RLE_MAX_SEG_PIXELS	47U

/* FormatHeader field bitmasks and shifts from MS-RDPEGDI 2.2.2.5.1. */
#define PLANAR_HDR_CLL_MASK		0x07U
#define PLANAR_HDR_CS_BIT		0x08U
#define PLANAR_HDR_RLE_BIT		0x10U
#define PLANAR_HDR_NA_BIT		0x20U

/*
 * Controls whether red and blue are swapped after the inverse YCoCg transform.
 *
 * MS-RDPEGDI 3.1.9.1.2 requires swapping red and blue when color loss
 * reduction is active because RDP servers emit negated orange chroma on
 * color-loss-reduced planar bitmaps.  Keeping this in one constant lets
 * interoperability testing toggle the swap in a single line.
 */
static const int planar_swaps_chroma = 1;

static int planar_dims_valid(uint32_t width, uint32_t height);
static uint8_t planar_decode_delta(uint8_t encoded);
static int planar_decode_rle_plane(const uint8_t *data, size_t len, uint32_t width, uint32_t height, uint8_t *out, size_t *consumed);
static int planar_decode_raw(const uint8_t *data, size_t len, uint32_t width, uint32_t height, uint32_t chroma_w, uint32_t chroma_h, uint32_t cll, uint32_t cs, uint32_t na, uint32_t *pixels, size_t stride);
static int planar_decode_rle(const uint8_t *data, size_t len, uint32_t width, uint32_t height, uint32_t chroma_w, uint32_t chroma_h, uint32_t cll, uint32_t cs, uint32_t na, uint32_t *pixels, size_t stride);
static int planar_recover_chroma(uint8_t value, uint32_t shift);
static int planar_clamp_byte(int value);
static void planar_combine_rgb(const uint8_t *r_plane, const uint8_t *g_plane, const uint8_t *b_plane, uint32_t width, uint32_t height, uint32_t *pixels, size_t stride);
static void planar_combine_ycocg(const uint8_t *y_plane, const uint8_t *co_plane, const uint8_t *cg_plane, uint32_t width, uint32_t height, uint32_t chroma_w, uint32_t cll, uint32_t cs, uint32_t *pixels, size_t stride);

/*
 * Decodes an MS-RDPEGDI RDP6_BITMAP_STREAM into opaque 0xFFRRGGBB pixels.
 *
 * Supports raw and RLE-compressed planes, optional discarded alpha, direct
 * RGB when CLL is zero, and AYCoCg with optional 2x2 chroma subsampling when
 * CLL is in 1..7.
 */
int
rdp_planar_decode(
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	uint8_t header;
	uint32_t cll;
	uint32_t cs;
	uint32_t rle;
	uint32_t na;
	uint32_t chroma_w;
	uint32_t chroma_h;
	int valid;
	int error;

	/* Rejects missing buffers, empty streams, and out-of-range geometry. */
	if (data == NULL ||
	    pixels == NULL ||
	    len < 1U)
		return RDP_ERR_PROTO;

	/* Validates bitmap width, height, total pixel limit, and row stride. */
	valid = planar_dims_valid(width, height);
	if (valid == 0)
		return RDP_ERR_PROTO;

	/* Refuses a destination stride narrower than the bitmap width. */
	if (stride < (size_t)width)
		return RDP_ERR_PROTO;

	/* Unpacks the 1-byte FormatHeader fields and ignores reserved bits 6..7. */
	header = data[0];
	cll = (uint32_t)(header & PLANAR_HDR_CLL_MASK);

	/* Records whether chroma subsampling is enabled. */
	cs = 0U;
	if ((header & PLANAR_HDR_CS_BIT) != 0U)
		cs = 1U;

	/* Records whether scanline RLE compression is enabled. */
	rle = 0U;
	if ((header & PLANAR_HDR_RLE_BIT) != 0U)
		rle = 1U;

	/* Records whether the alpha plane is omitted. */
	na = 0U;
	if ((header & PLANAR_HDR_NA_BIT) != 0U)
		na = 1U;

	/* Chroma subsampling is only permitted in the AYCoCg color space. */
	if (cll == 0U && cs != 0U)
		return RDP_ERR_PROTO;

	/* Computes the chroma plane geometry for subsampled or full resolution. */
	if (cs != 0U) {
		chroma_w = (width + 1U) / 2U;
		chroma_h = (height + 1U) / 2U;
	} else {
		chroma_w = width;
		chroma_h = height;
	}

	/* Dispatches to the raw zero-copy path or the RLE plane decoder. */
	if (rle == 0U) {
		error = planar_decode_raw(data + 1U,
					  len - 1U,
					  width,
					  height,
					  chroma_w,
					  chroma_h,
					  cll,
					  cs,
					  na,
					  pixels,
					  stride);
	} else {
		error = planar_decode_rle(data + 1U,
					  len - 1U,
					  width,
					  height,
					  chroma_w,
					  chroma_h,
					  cll,
					  cs,
					  na,
					  pixels,
					  stride);
	}

	/* Propagates decode or allocation errors to the caller. */
	if (error != RDP_OK)
		return error;

	/* Succeeded: all requested bitmap pixels were written. */
	return RDP_OK;
}

/*
 * Decodes one planar color channel, either raw or RDP 6.0 RLE-compressed.
 *
 * When out is NULL, the plane structure and input length are still validated
 * and its consumed byte count is reported without writing output bytes.
 */
int
rdp_planar_plane(
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	int rle,
	uint8_t *out,
	size_t *consumed)
{
	size_t plane_bytes;
	int valid;
	int error;

	/* Rejects a null input pointer before examining any bytes. */
	if (data == NULL)
		return RDP_ERR_PROTO;

	/* Validates plane dimensions against the codec bounds. */
	valid = planar_dims_valid(width, height);
	if (valid == 0)
		return RDP_ERR_PROTO;

	/* Handles uncompressed planes by verifying length and copying if requested. */
	if (rle == 0) {
		plane_bytes = (size_t)width * (size_t)height;
		if (len < plane_bytes)
			return RDP_ERR_PROTO;

		/* Copies raw channel samples unless the caller is discarding the plane. */
		if (out != NULL)
			memcpy(out, data, plane_bytes);

		/* Reports how many bytes the raw plane consumed. */
		if (consumed != NULL)
			*consumed = plane_bytes;

		/* Succeeded: uncompressed plane parsed. */
		return RDP_OK;
	}

	/* Decodes scanline RLE segments for the plane. */
	error = planar_decode_rle_plane(data,
					len,
					width,
					height,
					out,
					consumed);
	if (error != RDP_OK)
		return error;

	/* Succeeded: RLE-compressed plane parsed. */
	return RDP_OK;
}

/* Reports whether width and height satisfy planar codec geometry limits. */
static int
planar_dims_valid(
	uint32_t width,
	uint32_t height)
{
	uint64_t total;

	/* Rejects zero or oversized sides before multiplying. */
	if (width < RDP_MIN_DIMENSION || width > RDP_MAX_DIMENSION)
		return 0;

	/* Rejects zero or oversized heights before multiplying. */
	if (height < RDP_MIN_DIMENSION || height > RDP_MAX_DIMENSION)
		return 0;

	/* Enforces the 2^26 total pixel cap. */
	total = (uint64_t)width * (uint64_t)height;
	if (total > (uint64_t)PLANAR_MAX_PIXELS)
		return 0;

	/* Succeeded: geometry is within the permitted bounds. */
	return 1;
}

/* Decodes one zig-zag encoded RDP 6.0 scanline delta into an unsigned mod-256 offset. */
static uint8_t
planar_decode_delta(
	uint8_t encoded)
{
	unsigned int half;

	/* Odd values encode negative deltas -((v + 1) >> 1) mod 256. */
	half = (unsigned int)encoded >> 1;
	if ((encoded & 1U) != 0U)
		return (uint8_t)(255U - half);

	/* Succeeded: even values encode non-negative deltas v >> 1. */
	return (uint8_t)half;
}

/* Decodes one RDP 6.0 RLE-compressed color plane scanline by scanline. */
static int
planar_decode_rle_plane(
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint8_t *out,
	size_t *consumed)
{
	size_t pos;
	size_t row_off;
	size_t prev_off;
	uint32_t y;
	uint32_t x;
	uint32_t raw_len;
	uint32_t run_len;
	uint32_t i;
	uint8_t control;
	uint8_t n_run;
	uint8_t c_raw;
	uint8_t last_val;
	uint8_t raw_byte;
	uint8_t prev_byte;

	/* Walks every scanline in order, resetting the last raw value per row. */
	pos = 0U;
	for (y = 0U; y < height; y++) {
		/* Computes the current row offset and the preceding row offset for deltas. */
		row_off = (size_t)y * (size_t)width;
		prev_off = 0U;
		if (y > 0U)
			prev_off = (size_t)(y - 1U) * (size_t)width;

		/* Decodes segments until the current scanline is exactly filled. */
		x = 0U;
		last_val = 0U;
		while (x < width) {
			/* Ensures one control byte is present before reading it. */
			if (len - pos < 1U)
				return RDP_ERR_PROTO;

			/* Reads the segment control byte; zero is invalid. */
			control = data[pos];
			pos++;
			if (control == 0U)
				return RDP_ERR_PROTO;

			/* Extracts the raw and run counts, handling extra-long runs. */
			n_run = (uint8_t)(control & 0x0FU);
			c_raw = (uint8_t)((control >> 4) & 0x0FU);
			if (n_run == 1U) {
				run_len = 16U + (uint32_t)c_raw;
				raw_len = 0U;
			} else if (n_run == 2U) {
				run_len = 32U + (uint32_t)c_raw;
				raw_len = 0U;
			} else {
				run_len = (uint32_t)n_run;
				raw_len = (uint32_t)c_raw;
			}

			/* Verifies that all raw input bytes and output columns fit. */
			if (len - pos < (size_t)raw_len)
				return RDP_ERR_PROTO;

			/* Rejects segments that would run past the end of the scanline. */
			if (width - x < raw_len + run_len)
				return RDP_ERR_PROTO;

			/* Advances past discarded planes without storing decoded bytes. */
			if (out == NULL) {
				pos += (size_t)raw_len;
				x += raw_len + run_len;
			} else if (y == 0U) {
				/* Writes absolute raw samples on the first scanline. */
				for (i = 0U; i < raw_len; i++) {
					last_val = data[pos];
					pos++;
					out[row_off + (size_t)x] = last_val;
					x++;
				}

				/* Repeats the last raw sample for the run length. */
				for (i = 0U; i < run_len; i++) {
					out[row_off + (size_t)x] = last_val;
					x++;
				}
			} else {
				/* Decodes raw delta values and adds them mod 256 to the row above. */
				for (i = 0U; i < raw_len; i++) {
					raw_byte = data[pos];
					pos++;
					last_val = planar_decode_delta(raw_byte);
					prev_byte = out[prev_off + (size_t)x];
					out[row_off + (size_t)x] = (uint8_t)((unsigned int)prev_byte + (unsigned int)last_val);
					x++;
				}

				/* Repeats the last decoded delta value across the run. */
				for (i = 0U; i < run_len; i++) {
					prev_byte = out[prev_off + (size_t)x];
					out[row_off + (size_t)x] = (uint8_t)((unsigned int)prev_byte + (unsigned int)last_val);
					x++;
				}
			}
		}
	}

	/* Reports the total number of compressed bytes consumed by this plane. */
	if (consumed != NULL)
		*consumed = pos;

	/* Succeeded: every scanline in the plane was decoded. */
	return RDP_OK;
}

/* Decodes an uncompressed planar payload directly from the input buffer. */
static int
planar_decode_raw(
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t chroma_w,
	uint32_t chroma_h,
	uint32_t cll,
	uint32_t cs,
	uint32_t na,
	uint32_t *pixels,
	size_t stride)
{
	size_t full_size;
	size_t chroma_size;
	size_t pos;
	const uint8_t *plane1;
	const uint8_t *plane2;
	const uint8_t *plane3;

	/* Computes the byte length of full-resolution and chroma planes. */
	full_size = (size_t)width * (size_t)height;
	chroma_size = (size_t)chroma_w * (size_t)chroma_h;
	pos = 0U;

	/* Skips the optional raw alpha plane when NA is clear. */
	if (na == 0U) {
		/* Rejects a payload shorter than the raw alpha plane. */
		if (len - pos < full_size)
			return RDP_ERR_PROTO;

		/* Advances past the discarded raw alpha bytes. */
		pos += full_size;
	}

	/* Ensures the first color plane fits in the remaining payload. */
	if (len - pos < full_size)
		return RDP_ERR_PROTO;

	/* Records the luma or red plane slice and advances the cursor. */
	plane1 = data + pos;
	pos += full_size;

	/* Ensures the second color plane fits in the remaining payload. */
	if (len - pos < chroma_size)
		return RDP_ERR_PROTO;

	/* Records the orange chroma or green plane slice and advances the cursor. */
	plane2 = data + pos;
	pos += chroma_size;

	/* Ensures the third color plane fits in the remaining payload. */
	if (len - pos < chroma_size)
		return RDP_ERR_PROTO;

	/* Records the green chroma or blue plane slice and advances the cursor. */
	plane3 = data + pos;
	pos += chroma_size;

	/* Permits at most one optional trailing pad byte on uncompressed payloads. */
	if (len - pos > 1U)
		return RDP_ERR_PROTO;

	/* Combines the raw planes into the caller's pixel buffer. */
	if (cll == 0U) {
		planar_combine_rgb(plane1,
				   plane2,
				   plane3,
				   width,
				   height,
				   pixels,
				   stride);
	} else {
		planar_combine_ycocg(plane1,
				     plane2,
				     plane3,
				     width,
				     height,
				     chroma_w,
				     cll,
				     cs,
				     pixels,
				     stride);
	}

	/* Succeeded: raw planar image decoded. */
	return RDP_OK;
}

/* Decodes an RLE-compressed planar payload into temporary planes and combines them. */
static int
planar_decode_rle(
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t chroma_w,
	uint32_t chroma_h,
	uint32_t cll,
	uint32_t cs,
	uint32_t na,
	uint32_t *pixels,
	size_t stride)
{
	size_t full_size;
	size_t chroma_size;
	size_t min_full;
	size_t min_chroma;
	size_t pos;
	size_t rem;
	size_t used;
	uint8_t *plane1;
	uint8_t *plane2;
	uint8_t *plane3;
	int error;

	/* Validates and discards the RLE alpha plane first when NA is clear. */
	pos = 0U;
	if (na == 0U) {
		/* Decodes the alpha plane structure without retaining its bytes. */
		error = planar_decode_rle_plane(data + pos,
						len - pos,
						width,
						height,
						NULL,
						&used);
		if (error != RDP_OK)
			return error;

		/* Advances past the consumed alpha plane bytes. */
		pos += used;
	}

	/* Computes the minimum valid RLE byte counts for the remaining planes. */
	min_full = (((size_t)width + (size_t)PLANAR_RLE_MAX_SEG_PIXELS - 1U) / (size_t)PLANAR_RLE_MAX_SEG_PIXELS) * (size_t)height;
	min_chroma = (((size_t)chroma_w + (size_t)PLANAR_RLE_MAX_SEG_PIXELS - 1U) / (size_t)PLANAR_RLE_MAX_SEG_PIXELS) * (size_t)chroma_h;
	rem = len - pos;

	/* Rejects payloads too short to encode the first color plane. */
	if (rem < min_full)
		return RDP_ERR_PROTO;

	/* Subtracts the first plane's lower bound and checks the second plane. */
	rem -= min_full;
	if (rem < min_chroma)
		return RDP_ERR_PROTO;

	/* Subtracts the second plane's lower bound and checks the third plane. */
	rem -= min_chroma;
	if (rem < min_chroma)
		return RDP_ERR_PROTO;

	/* Computes decoded byte sizes for the three color planes. */
	full_size = (size_t)width * (size_t)height;
	chroma_size = (size_t)chroma_w * (size_t)chroma_h;

	/* Allocates storage for the luma or red plane. */
	plane1 = (uint8_t *)malloc(full_size);
	if (plane1 == NULL)
		return RDP_ERR_NOMEM;

	/* Decodes the luma or red plane from the RLE stream. */
	error = planar_decode_rle_plane(data + pos,
					len - pos,
					width,
					height,
					plane1,
					&used);
	if (error != RDP_OK) {
		free(plane1);
		return error;
	}

	/* Advances past the first decoded plane. */
	pos += used;

	/* Allocates storage for the orange chroma or green plane. */
	plane2 = (uint8_t *)malloc(chroma_size);
	if (plane2 == NULL) {
		free(plane1);
		return RDP_ERR_NOMEM;
	}

	/* Decodes the orange chroma or green plane from the RLE stream. */
	error = planar_decode_rle_plane(data + pos,
					len - pos,
					chroma_w,
					chroma_h,
					plane2,
					&used);
	if (error != RDP_OK) {
		free(plane2);
		free(plane1);
		return error;
	}

	/* Advances past the second decoded plane. */
	pos += used;

	/* Allocates storage for the green chroma or blue plane. */
	plane3 = (uint8_t *)malloc(chroma_size);
	if (plane3 == NULL) {
		free(plane2);
		free(plane1);
		return RDP_ERR_NOMEM;
	}

	/* Decodes the green chroma or blue plane from the RLE stream. */
	error = planar_decode_rle_plane(data + pos,
					len - pos,
					chroma_w,
					chroma_h,
					plane3,
					&used);
	if (error != RDP_OK) {
		free(plane3);
		free(plane2);
		free(plane1);
		return error;
	}

	/* Advances past the third decoded plane. */
	pos += used;

	/* Rejects trailing bytes because padding is only valid when RLE is zero. */
	if (pos != len) {
		free(plane3);
		free(plane2);
		free(plane1);
		return RDP_ERR_PROTO;
	}

	/* Combines the decoded color planes into the output image. */
	if (cll == 0U) {
		planar_combine_rgb(plane1,
				   plane2,
				   plane3,
				   width,
				   height,
				   pixels,
				   stride);
	} else {
		planar_combine_ycocg(plane1,
				     plane2,
				     plane3,
				     width,
				     height,
				     chroma_w,
				     cll,
				     cs,
				     pixels,
				     stride);
	}

	/* Releases the temporary color plane buffers. */
	free(plane3);
	free(plane2);
	free(plane1);

	/* Succeeded: RLE planar image decoded. */
	return RDP_OK;
}

/* Recovers a signed half-chroma sample from a color-loss-reduced byte. */
static int
planar_recover_chroma(
	uint8_t value,
	uint32_t shift)
{
	unsigned int shifted;

	/* Restores the low 8 bits of the shifted chroma sample. */
	shifted = ((unsigned int)value << shift) & 0xFFU;

	/* Sign-extends bit 7 without relying on signed narrowing conversion. */
	if (shifted >= 128U)
		return (int)shifted - 256;

	/* Succeeded: non-negative half-chroma sample. */
	return (int)shifted;
}

/* Clamps a computed RGB channel sample to the 0..255 byte range. */
static int
planar_clamp_byte(
	int value)
{
	/* Clamps negative values to zero. */
	if (value < 0)
		return 0;

	/* Clamps values above 255 to 255. */
	if (value > 255)
		return 255;

	/* Succeeded: sample already fits in one unsigned byte. */
	return value;
}

/* Combines direct R, G, and B planes into opaque 0xFFRRGGBB pixels. */
static void
planar_combine_rgb(
	const uint8_t *r_plane,
	const uint8_t *g_plane,
	const uint8_t *b_plane,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	uint32_t y;
	uint32_t x;
	size_t src_row;
	size_t dst_row;
	size_t idx;
	uint32_t r_val;
	uint32_t g_val;
	uint32_t b_val;

	/* Packs every scanline directly without color-space conversion or swapping. */
	for (y = 0U; y < height; y++) {
		src_row = (size_t)y * (size_t)width;
		dst_row = (size_t)y * stride;

		/* Packs each pixel along the current scanline. */
		for (x = 0U; x < width; x++) {
			idx = src_row + (size_t)x;
			r_val = (uint32_t)r_plane[idx];
			g_val = (uint32_t)g_plane[idx];
			b_val = (uint32_t)b_plane[idx];
			pixels[dst_row + (size_t)x] = 0xFF000000U |
				(r_val << 16) |
				(g_val << 8) |
				b_val;
		}
	}
}

/* Converts Y, Co, and Cg planes into opaque 0xFFRRGGBB pixels. */
static void
planar_combine_ycocg(
	const uint8_t *y_plane,
	const uint8_t *co_plane,
	const uint8_t *cg_plane,
	uint32_t width,
	uint32_t height,
	uint32_t chroma_w,
	uint32_t cll,
	uint32_t cs,
	uint32_t *pixels,
	size_t stride)
{
	uint32_t y;
	uint32_t x;
	uint32_t cy;
	uint32_t cx;
	uint32_t shift;
	size_t y_row;
	size_t c_row;
	size_t dst_row;
	int y_val;
	int co_val;
	int cg_val;
	int r_val;
	int g_val;
	int b_val;
	int swap_tmp;

	/* Converts every scanline using chroma recovery and inverse YCoCg. */
	shift = cll - 1U;
	for (y = 0U; y < height; y++) {
		y_row = (size_t)y * (size_t)width;
		dst_row = (size_t)y * stride;

		/* Maps the scanline index into the chroma plane when subsampled. */
		if (cs != 0U) {
			cy = y / 2U;
		} else {
			cy = y;
		}

		/* Computes the source chroma row offset for the current scanline. */
		c_row = (size_t)cy * (size_t)chroma_w;

		/* Converts each pixel on the current scanline. */
		for (x = 0U; x < width; x++) {
			/* Maps the column index into the chroma plane when subsampled. */
			if (cs != 0U) {
				cx = x / 2U;
			} else {
				cx = x;
			}

			/* Loads luma and recovers signed half-chroma components. */
			y_val = (int)y_plane[y_row + (size_t)x];
			co_val = planar_recover_chroma(co_plane[c_row + (size_t)cx], shift);
			cg_val = planar_recover_chroma(cg_plane[c_row + (size_t)cx], shift);

			/* Applies the inverse AYCoCg matrix and clamps to 8-bit channels. */
			r_val = planar_clamp_byte(y_val + co_val - cg_val);
			g_val = planar_clamp_byte(y_val + cg_val);
			b_val = planar_clamp_byte(y_val - co_val - cg_val);

			/* Swaps red and blue to compensate for the server's chroma sign. */
			if (planar_swaps_chroma != 0) {
				swap_tmp = r_val;
				r_val = b_val;
				b_val = swap_tmp;
			}

			/* Stores the opaque 0xFFRRGGBB pixel at the destination stride. */
			pixels[dst_row + (size_t)x] = 0xFF000000U |
				((uint32_t)r_val << 16) |
				((uint32_t)g_val << 8) |
				(uint32_t)b_val;
		}
	}
}
