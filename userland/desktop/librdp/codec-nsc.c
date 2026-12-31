/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPNSC NSCodec bitmap codec decoder.
 */

#include "codec-nsc.h"
#include "rdp.h"

#include <stdlib.h>
#include <string.h>

/* Fixed size of the NSCODEC_BITMAP_STREAM header in bytes. */
#define NSC_HDR_LEN		20U

/* Trailing raw EndData bytes present in every NSCodec RLE plane. */
#define NSC_RLE_END_LEN		4U

/* Maximum total pixels accepted in a single NSCodec bitmap (2^26). */
#define NSC_MAX_PIXELS		67108864UL

static int nsc_dims_valid(uint32_t width, uint32_t height);
static uint32_t nsc_read_u32_le(const uint8_t *src);
static int nsc_decode_rle(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len);
static int nsc_obtain_plane(const uint8_t *src, size_t src_len, size_t raw_size, const uint8_t **plane_out, uint8_t **owned_out);
static int nsc_recover_chroma(uint8_t value, uint32_t shift);
static int nsc_clamp_byte(int value);
static void nsc_combine_ycocg(const uint8_t *y_plane, const uint8_t *co_plane, const uint8_t *cg_plane, uint32_t width, uint32_t height, uint32_t y_w, uint32_t c_w, uint32_t cll, uint32_t cs, uint32_t *pixels, size_t stride);

/*
 * Decodes an MS-RDPNSC NSCODEC_BITMAP_STREAM into opaque 0xFFRRGGBB pixels.
 *
 * Validates plane lengths and optional chroma subsampling padding, expands
 * RLE planes where needed, ignores the alpha plane after checking its length,
 * and applies the inverse AYCoCg transform without swapping red and blue.
 */
int
rdp_nsc_decode(
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	uint32_t y_len;
	uint32_t co_len;
	uint32_t cg_len;
	uint32_t a_len;
	uint32_t cll;
	uint32_t cs;
	uint32_t y_w;
	uint32_t y_h;
	uint32_t c_w;
	uint32_t c_h;
	size_t y_raw;
	size_t c_raw;
	size_t a_raw;
	size_t rem;
	size_t y_off;
	size_t co_off;
	size_t cg_off;
	const uint8_t *y_plane;
	const uint8_t *co_plane;
	const uint8_t *cg_plane;
	uint8_t *y_owned;
	uint8_t *co_owned;
	uint8_t *cg_owned;
	int valid;
	int error;

	/* Rejects missing buffers or streams shorter than the 20-byte header. */
	if (data == NULL ||
	    pixels == NULL ||
	    len < NSC_HDR_LEN)
		return RDP_ERR_PROTO;

	/* Validates bitmap width, height, total pixel cap, and output stride. */
	valid = nsc_dims_valid(width, height);
	if (valid == 0)
		return RDP_ERR_PROTO;

	/* Refuses a destination stride narrower than the bitmap width. */
	if (stride < (size_t)width)
		return RDP_ERR_PROTO;

	/* Reads the four plane lengths and codec parameters from the header. */
	y_len = nsc_read_u32_le(data);
	co_len = nsc_read_u32_le(data + 4U);
	cg_len = nsc_read_u32_le(data + 8U);
	a_len = nsc_read_u32_le(data + 12U);
	cll = (uint32_t)data[16];
	cs = (uint32_t)data[17];

	/* Validates ColorLossLevel (1..7) and ChromaSubsamplingLevel (0..1). */
	if (cll < 1U || cll > 7U)
		return RDP_ERR_PROTO;

	/* Rejects unsupported chroma subsampling flag values. */
	if (cs != 0U && cs != 1U)
		return RDP_ERR_PROTO;

	/* Luma and chroma planes must be non-empty; alpha may be zero. */
	if (y_len == 0U ||
	    co_len == 0U ||
	    cg_len == 0U)
		return RDP_ERR_PROTO;

	/* Verifies that all four plane payloads fit within the stream by subtraction. */
	rem = len - NSC_HDR_LEN;
	if (rem < (size_t)y_len)
		return RDP_ERR_PROTO;

	/* Subtracts luma length and checks orange chroma length. */
	rem -= (size_t)y_len;
	if (rem < (size_t)co_len)
		return RDP_ERR_PROTO;

	/* Subtracts orange chroma length and checks green chroma length. */
	rem -= (size_t)co_len;
	if (rem < (size_t)cg_len)
		return RDP_ERR_PROTO;

	/* Subtracts green chroma length and checks alpha length. */
	rem -= (size_t)cg_len;
	if (rem < (size_t)a_len)
		return RDP_ERR_PROTO;

	/* Computes expected uncompressed dimensions for each plane. */
	if (cs != 0U) {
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

	/* Computes uncompressed byte counts for luma, chroma, and alpha planes. */
	y_raw = (size_t)y_w * (size_t)y_h;
	c_raw = (size_t)c_w * (size_t)c_h;
	a_raw = (size_t)width * (size_t)height;

	/* Rejects any plane whose encoded byte count exceeds its uncompressed size. */
	if ((size_t)y_len > y_raw)
		return RDP_ERR_PROTO;

	/* Rejects an oversized orange chroma plane. */
	if ((size_t)co_len > c_raw)
		return RDP_ERR_PROTO;

	/* Rejects an oversized green chroma plane. */
	if ((size_t)cg_len > c_raw)
		return RDP_ERR_PROTO;

	/* Rejects an oversized alpha plane; valid alpha bytes are skipped. */
	if ((size_t)a_len > a_raw)
		return RDP_ERR_PROTO;

	/* Computes byte offsets for the three color planes within data. */
	y_off = NSC_HDR_LEN;
	co_off = y_off + (size_t)y_len;
	cg_off = co_off + (size_t)co_len;

	/* Obtains the decoded luma plane directly or via RLE expansion. */
	y_plane = NULL;
	y_owned = NULL;
	error = nsc_obtain_plane(data + y_off,
				 (size_t)y_len,
				 y_raw,
				 &y_plane,
				 &y_owned);
	if (error != RDP_OK)
		return error;

	/* Obtains the decoded orange chroma plane directly or via RLE expansion. */
	co_plane = NULL;
	co_owned = NULL;
	error = nsc_obtain_plane(data + co_off,
				 (size_t)co_len,
				 c_raw,
				 &co_plane,
				 &co_owned);
	if (error != RDP_OK) {
		free(y_owned);
		return error;
	}

	/* Obtains the decoded green chroma plane directly or via RLE expansion. */
	cg_plane = NULL;
	cg_owned = NULL;
	error = nsc_obtain_plane(data + cg_off,
				 (size_t)cg_len,
				 c_raw,
				 &cg_plane,
				 &cg_owned);
	if (error != RDP_OK) {
		free(co_owned);
		free(y_owned);
		return error;
	}

	/* Converts the three AYCoCg planes into opaque 0xFFRRGGBB pixels. */
	nsc_combine_ycocg(y_plane,
			  co_plane,
			  cg_plane,
			  width,
			  height,
			  y_w,
			  c_w,
			  cll,
			  cs,
			  pixels,
			  stride);

	/* Releases any heap buffers allocated for RLE-compressed planes. */
	free(cg_owned);
	free(co_owned);
	free(y_owned);

	/* Succeeded: all requested bitmap pixels were written. */
	return RDP_OK;
}

/* Reports whether width and height satisfy NSCodec geometry limits. */
static int
nsc_dims_valid(
	uint32_t width,
	uint32_t height)
{
	uint64_t total;

	/* Rejects zero or oversized widths before multiplying. */
	if (width < RDP_MIN_DIMENSION || width > RDP_MAX_DIMENSION)
		return 0;

	/* Rejects zero or oversized heights before multiplying. */
	if (height < RDP_MIN_DIMENSION || height > RDP_MAX_DIMENSION)
		return 0;

	/* Enforces the 2^26 total pixel cap. */
	total = (uint64_t)width * (uint64_t)height;
	if (total > (uint64_t)NSC_MAX_PIXELS)
		return 0;

	/* Succeeded: geometry is within the permitted bounds. */
	return 1;
}

/* Reads one 32-bit unsigned little-endian integer from four bytes. */
static uint32_t
nsc_read_u32_le(
	const uint8_t *src)
{
	uint32_t b0;
	uint32_t b1;
	uint32_t b2;
	uint32_t b3;

	/* Assembles the 32-bit word without assuming host alignment or endianness. */
	b0 = (uint32_t)src[0];
	b1 = (uint32_t)src[1];
	b2 = (uint32_t)src[2];
	b3 = (uint32_t)src[3];

	/* Succeeded: decoded 32-bit little-endian integer. */
	return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

/* Expands one NSCodec RLE-compressed plane into dst of exact size dst_len. */
static int
nsc_decode_rle(
	const uint8_t *src,
	size_t src_len,
	uint8_t *dst,
	size_t dst_len)
{
	size_t seg_len;
	size_t out_limit;
	size_t in_pos;
	size_t out_pos;
	uint8_t val;
	uint8_t factor;
	uint32_t run_len;

	/* Every RLE plane ends with four raw EndData bytes and must exceed four bytes. */
	if (dst_len <= NSC_RLE_END_LEN || src_len < NSC_RLE_END_LEN)
		return RDP_ERR_PROTO;

	/* Decodes run and literal segments up to the trailing four EndData bytes. */
	seg_len = src_len - NSC_RLE_END_LEN;
	out_limit = dst_len - NSC_RLE_END_LEN;
	in_pos = 0U;
	out_pos = 0U;
	while (out_pos < out_limit) {
		/* Rejects a stream whose segments end before the output is filled. */
		if (in_pos >= seg_len)
			return RDP_ERR_PROTO;

		/* Reads the leading byte of the next run or literal segment. */
		val = src[in_pos];
		in_pos++;

		/* A matching following byte inside the segment region starts a run. */
		if (in_pos < seg_len && src[in_pos] == val) {
			/* Consumes the RunConfirm byte and ensures RunLengthFactor1 is present. */
			in_pos++;
			if (in_pos >= seg_len)
				return RDP_ERR_PROTO;

			/* Reads RunLengthFactor1 to distinguish short and long runs. */
			factor = src[in_pos];
			in_pos++;
			if (factor < 255U) {
				run_len = (uint32_t)factor + 2U;
			} else {
				/* Ensures four bytes remain in the segment area for RunLengthFactor2. */
				if (seg_len - in_pos < 4U)
					return RDP_ERR_PROTO;

				/* Decodes the 32-bit little-endian run length and advances the cursor. */
				run_len = nsc_read_u32_le(src + in_pos);
				in_pos += 4U;

				/* Rejects a zero-length run segment. */
				if (run_len == 0U)
					return RDP_ERR_PROTO;
			}

			/* Rejects a run that extends into or past the final four raw bytes. */
			if (out_limit - out_pos < (size_t)run_len)
				return RDP_ERR_PROTO;

			/* Fills the output slice with the repeated sample value. */
			memset(dst + out_pos, (int)val, (size_t)run_len);
			out_pos += (size_t)run_len;
		} else {
			/* Emits a single literal sample. */
			dst[out_pos] = val;
			out_pos++;
		}
	}

	/* Rejects unconsumed segment bytes remaining before EndData. */
	if (in_pos != seg_len)
		return RDP_ERR_PROTO;

	/* Copies the final four raw EndData bytes into the end of the plane. */
	memcpy(dst + out_limit, src + seg_len, NSC_RLE_END_LEN);

	/* Succeeded: RLE plane fully expanded. */
	return RDP_OK;
}

/* Returns a pointer to a decoded plane, allocating only when RLE expansion is required. */
static int
nsc_obtain_plane(
	const uint8_t *src,
	size_t src_len,
	size_t raw_size,
	const uint8_t **plane_out,
	uint8_t **owned_out)
{
	uint8_t *buf;
	int error;

	/* Uses the input slice directly when the plane is stored uncompressed. */
	if (src_len == raw_size) {
		*plane_out = src;
		*owned_out = NULL;

		/* Succeeded: the input is the plane. */
		return RDP_OK;
	}

	/* Rejects RLE planes that cannot carry the mandatory four EndData bytes. */
	if (raw_size <= NSC_RLE_END_LEN || src_len < NSC_RLE_END_LEN)
		return RDP_ERR_PROTO;

	/* Allocates a scratch buffer for the expanded plane. */
	buf = (uint8_t *)malloc(raw_size);
	if (buf == NULL)
		return RDP_ERR_NOMEM;

	/* Expands the RLE segments into the allocated plane buffer. */
	error = nsc_decode_rle(src, src_len, buf, raw_size);
	if (error != RDP_OK) {
		free(buf);
		return error;
	}

	/* Publishes the allocated plane for the caller to combine and free. */
	*plane_out = buf;
	*owned_out = buf;

	/* Succeeded: RLE plane decoded into newly allocated storage. */
	return RDP_OK;
}

/* Recovers a signed half-chroma sample from a color-loss-reduced byte. */
static int
nsc_recover_chroma(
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
nsc_clamp_byte(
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

/* Converts AYCoCg planes into opaque 0xFFRRGGBB pixels without swapping R and B. */
static void
nsc_combine_ycocg(
	const uint8_t *y_plane,
	const uint8_t *co_plane,
	const uint8_t *cg_plane,
	uint32_t width,
	uint32_t height,
	uint32_t y_w,
	uint32_t c_w,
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

	/* Converts every visible scanline while skipping any right-edge padding. */
	shift = cll - 1U;
	for (y = 0U; y < height; y++) {
		y_row = (size_t)y * (size_t)y_w;
		dst_row = (size_t)y * stride;

		/* Maps the scanline index into the chroma plane when subsampled. */
		if (cs != 0U) {
			cy = y / 2U;
		} else {
			cy = y;
		}

		/* Computes the chroma row offset for the current scanline. */
		c_row = (size_t)cy * (size_t)c_w;

		/* Converts every visible pixel on the current scanline. */
		for (x = 0U; x < width; x++) {
			/* Maps the column index into the chroma plane when subsampled. */
			if (cs != 0U) {
				cx = x / 2U;
			} else {
				cx = x;
			}

			/* Loads luma and recovers signed half-chroma components. */
			y_val = (int)y_plane[y_row + (size_t)x];
			co_val = nsc_recover_chroma(co_plane[c_row + (size_t)cx], shift);
			cg_val = nsc_recover_chroma(cg_plane[c_row + (size_t)cx], shift);

			/* Applies the inverse AYCoCg matrix and clamps to 8-bit channels. */
			r_val = nsc_clamp_byte(y_val + co_val - cg_val);
			g_val = nsc_clamp_byte(y_val + cg_val);
			b_val = nsc_clamp_byte(y_val - co_val - cg_val);

			/* Packs the opaque 0xFFRRGGBB pixel at the destination stride. */
			pixels[dst_row + (size_t)x] = 0xFF000000U |
				((uint32_t)r_val << 16) |
				((uint32_t)g_val << 8) |
				(uint32_t)b_val;
		}
	}
}
