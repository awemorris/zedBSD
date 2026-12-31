/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MS-RDPRFX RemoteFX bitmap codec decoder.
 *
 * A message is a row of blocks.  The region block names the rectangles of the
 * picture that change, and the tileset block carries 64 by 64 tiles.  Each tile
 * has three components (Y, Cb and Cr), and each component goes through the
 * entropy decoder (RLGR1 or RLGR3), the dequantization, three levels of the
 * inverse 5/3 wavelet transform, and the color conversion.
 */

#include "codec-rfx.h"
#include "rdp.h"

#include <stdlib.h>
#include <string.h>

/* The side of a tile, and the number of samples of one component of it. */
#define RFX_TILE		64U
#define RFX_VALUES		4096U

/* The most rectangles of a region, quantization sets, and sub-bands. */
#define RFX_RECTS_MAX		4096U
#define RFX_QUANT_MAX		256U
#define RFX_BANDS		10U

/* Maximum total pixels accepted in a single bitmap (2^26). */
#define RFX_MAX_PIXELS		67108864UL

/*
 * Pixel writes one message may spend beyond four times its picture.  The
 * rectangles may overlap, so their writes are not bounded by the picture.
 */
#define RFX_BUDGET_EXTRA	1048576UL

/* The block types. */
#define RFX_BLOCK_SYNC		0xCCC0U
#define RFX_BLOCK_VERSIONS	0xCCC1U
#define RFX_BLOCK_CHANNELS	0xCCC2U
#define RFX_BLOCK_CONTEXT	0xCCC3U
#define RFX_BLOCK_FRAME_BEGIN	0xCCC4U
#define RFX_BLOCK_FRAME_END	0xCCC5U
#define RFX_BLOCK_REGION	0xCCC6U
#define RFX_BLOCK_TILESET	0xCCC7U
#define RFX_TILE_TYPE		0xCAC3U
#define RFX_TILESET_SUBTYPE	0xCAC2U

/* The SYNC block's constants. */
#define RFX_SYNC_MAGIC		0xCACCACCAUL
#define RFX_SYNC_VERSION	0x0100U

/* The one codec identifier, the tile size, and the two entropy algorithms. */
#define RFX_CODEC_ID		1U
#define RFX_TILE_SIZE_FIELD	0x40U
#define RFX_ENTROPY_RLGR1	1U
#define RFX_ENTROPY_RLGR3	4U

/* The fixed lengths of the block parts. */
#define RFX_BLOCK_HEAD		6U
#define RFX_CONTEXT_HEAD	7U
#define RFX_SYNC_LEN		12U
#define RFX_REGION_HEAD		11U
#define RFX_RECT_LEN		8U
#define RFX_TILESET_HEAD	22U
#define RFX_QUANT_LEN		5U
#define RFX_TILE_HEAD		19U

/* The range of a quantization value. */
#define RFX_QUANT_MIN		6U
#define RFX_QUANT_LIMIT		15U

/* The adaptation constants of the run-length and Golomb-Rice coder. */
#define RFX_KP_MAX		80
#define RFX_LS_GR		3
#define RFX_UP_GR		4
#define RFX_DN_GR		6
#define RFX_UQ_GR		3
#define RFX_DQ_GR		3

/* The last sub-band, whose coefficients are stored as differences. */
#define RFX_LL3_FIRST		4032U

/*
 * The quantization values of one set, as left shifts in the order of the
 * coefficients' sub-bands (HL1 LH1 HH1 HL2 LH2 HH2 HL3 LH3 HH3 LL3).
 */
struct rfx_quant {
	uint8_t shift[RFX_BANDS];
};

/*
 * A bit reader over one component.  Bits are taken from the top of each byte,
 * and bits past the end of the data read as zero.
 */
struct rfx_bits {
	const uint8_t *data;
	size_t len;
	size_t at;
	uint64_t held;		/* the bits not yet taken, left aligned */
	unsigned held_bits;
};

/*
 * The state of the entropy decoder while it fills one component's coefficients.
 */
struct rfx_rlgr_state {
	struct rfx_bits bits;
	int32_t *values;
	unsigned at;		/* the coefficients written */
	int kp;
	int krp;
	unsigned k;		/* 0 is the Golomb-Rice mode, else the run mode */
	unsigned kr;
};

/*
 * A rectangle of the picture; left and top are inside, right and bottom are not.
 */
struct rfx_rect {
	uint32_t left;
	uint32_t top;
	uint32_t right;
	uint32_t bottom;
};

/*
 * The destination of one message.
 */
struct rfx_picture {
	uint32_t width;
	uint32_t height;
	uint32_t *pixels;
	size_t stride;
};

/*
 * The work memory of one RemoteFX decoder.
 *
 * The planes and the work array belong to the tile being decoded; the
 * quantization sets, the rectangles, the tile budget and the pixel budget
 * belong to the message being decoded and are reset at its start.
 */
struct rdp_rfx {
	int32_t planes[3][RFX_VALUES];	/* Y, Cb and Cr: coefficients, then samples */
	int32_t work[RFX_VALUES];
	struct rfx_quant quants[RFX_QUANT_MAX];
	unsigned quant_count;
	struct rfx_rect rects[RFX_RECTS_MAX];
	unsigned rect_count;		/* 0 is the whole picture */
	uint32_t tiles_left;		/* the tiles the message may still carry */
	uint64_t budget;		/* the pixels the message may still write */
};

/*
 * The nibble of a quantization set for each sub-band in coefficient order.  The
 * nibbles come as LL3 LH3 HL3 HH3 LH2 HL2 HH2 LH1 HL1 HH1.
 */
static const uint8_t rfx_band_nibble[RFX_BANDS] = { 8, 7, 9, 5, 4, 6, 2, 1, 3, 0 };

/* The first coefficient of each sub-band. */
static const uint16_t rfx_band_first[RFX_BANDS] = {
	0, 1024, 2048, 3072, 3328, 3584, 3840, 3904, 3968, 4032
};

/* The number of coefficients of each sub-band. */
static const uint16_t rfx_band_count[RFX_BANDS] = {
	1024, 1024, 1024, 256, 256, 256, 64, 64, 64, 64
};

static uint32_t rfx_u16(const uint8_t *src);
static uint32_t rfx_u32(const uint8_t *src);
static int rfx_blocks(struct rdp_rfx *rfx, const uint8_t *data, size_t len, const struct rfx_picture *picture);
static int rfx_sync(const uint8_t *block, size_t len);
static int rfx_context(const uint8_t *block, size_t len);
static int rfx_region(struct rdp_rfx *rfx, const uint8_t *block, size_t len);
static int rfx_tileset(struct rdp_rfx *rfx, const uint8_t *block, size_t len, const struct rfx_picture *picture);
static int rfx_quants(struct rdp_rfx *rfx, const uint8_t *data, unsigned count);
static int rfx_tile(struct rdp_rfx *rfx, const uint8_t *tile, size_t avail, unsigned mode, const struct rfx_picture *picture, size_t *used);
static void rfx_component(struct rdp_rfx *rfx, const uint8_t *data, size_t len, unsigned mode, const struct rfx_quant *quant, int32_t *plane);
static void rfx_rlgr(const uint8_t *data, size_t len, unsigned mode, int32_t *values);
static void rfx_run_step(struct rfx_rlgr_state *state);
static void rfx_value_step(struct rfx_rlgr_state *state, unsigned mode);
static uint32_t rfx_golomb(struct rfx_rlgr_state *state);
static void rfx_zeros(struct rfx_rlgr_state *state, uint32_t count);
static void rfx_write(struct rfx_rlgr_state *state, int32_t value);
static unsigned rfx_adapt(int *parameter, int delta);
static int32_t rfx_magnitude_sign(uint32_t coded);
static unsigned rfx_bits_needed(uint32_t value);
static uint32_t rfx_bits_take(struct rfx_bits *bits, unsigned count);
static int32_t rfx_clamp16(int64_t value);
static void rfx_undifference(int32_t *values);
static void rfx_dequantize(int32_t *values, const struct rfx_quant *quant);
static void rfx_inverse_level(int32_t *block, int32_t *work, unsigned n);
static void rfx_row(const int32_t *low, const int32_t *high, int32_t *out, unsigned n);
static void rfx_columns(const int32_t *work, int32_t *out, unsigned n);
static int rfx_put(struct rdp_rfx *rfx, const struct rfx_picture *picture, uint32_t tile_left, uint32_t tile_top);
static int rfx_put_area(struct rdp_rfx *rfx, const struct rfx_picture *picture, uint32_t tile_left, uint32_t tile_top, const struct rfx_rect *area);
static uint32_t rfx_color_byte(int32_t value);

/*
 * Allocates the work memory of a RemoteFX decoder.
 *
 * Returns NULL when there is no memory.
 */
struct rdp_rfx *
rdp_rfx_new(
	void)
{
	struct rdp_rfx *rfx;

	/* Allocates the context. */
	rfx = (struct rdp_rfx *)calloc(1, sizeof(*rfx));
	if (rfx == NULL)
		return NULL;

	/* Succeeded: the caller owns the context. */
	return rfx;
}

/*
 * Releases the work memory of a RemoteFX decoder.
 */
void
rdp_rfx_free(
	struct rdp_rfx *rfx)
{
	/* Releases the context; a null pointer is allowed. */
	free(rfx);
}

/*
 * Decodes one RemoteFX message over the given pixels.
 *
 * Only the pixels of the message's tiles that lie inside both the region's
 * rectangles and the picture are written.  A message that would write more
 * than four times the picture plus 1048576 pixels is refused.  On an error the
 * pixels written so far stay.
 */
int
rdp_rfx_decode(
	struct rdp_rfx *rfx,
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	struct rfx_picture picture;
	uint64_t total;
	uint32_t tiles_wide;
	uint32_t tiles_high;
	int error;

	/* Rejects missing arguments. */
	if (rfx == NULL ||
	    data == NULL ||
	    pixels == NULL)
		return RDP_ERR_PROTO;

	/* Rejects a zero or oversized picture. */
	if (width < RDP_MIN_DIMENSION || width > RDP_MAX_DIMENSION)
		return RDP_ERR_PROTO;

	/* Rejects a zero or oversized height. */
	if (height < RDP_MIN_DIMENSION || height > RDP_MAX_DIMENSION)
		return RDP_ERR_PROTO;

	/* Rejects a picture of more than the pixel cap. */
	total = (uint64_t)width * (uint64_t)height;
	if (total > (uint64_t)RFX_MAX_PIXELS)
		return RDP_ERR_PROTO;

	/* Refuses a destination stride narrower than the bitmap width. */
	if (stride < (size_t)width)
		return RDP_ERR_PROTO;

	/* Forgets the last message and allows two tilesets' worth of tiles. */
	tiles_wide = (width + RFX_TILE - 1U) / RFX_TILE;
	tiles_high = (height + RFX_TILE - 1U) / RFX_TILE;
	rfx->quant_count = 0U;
	rfx->rect_count = 0U;
	rfx->tiles_left = tiles_wide * tiles_high * 2U;
	rfx->budget = total * 4U + RFX_BUDGET_EXTRA;

	/* Decodes the message's blocks into the picture. */
	picture.width = width;
	picture.height = height;
	picture.pixels = pixels;
	picture.stride = stride;
	error = rfx_blocks(rfx, data, len, &picture);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the whole message was decoded. */
	return RDP_OK;
}

/* Reads one 16-bit little-endian integer. */
static uint32_t
rfx_u16(
	const uint8_t *src)
{
	/* Succeeded: the two bytes, the low one first. */
	return (uint32_t)src[0] | ((uint32_t)src[1] << 8);
}

/* Reads one 32-bit little-endian integer. */
static uint32_t
rfx_u32(
	const uint8_t *src)
{
	/* Succeeded: the four bytes, the low one first. */
	return (uint32_t)src[0] |
	       ((uint32_t)src[1] << 8) |
	       ((uint32_t)src[2] << 16) |
	       ((uint32_t)src[3] << 24);
}

/* Walks the blocks of one message and applies each. */
static int
rfx_blocks(
	struct rdp_rfx *rfx,
	const uint8_t *data,
	size_t len,
	const struct rfx_picture *picture)
{
	const uint8_t *block;
	size_t at;
	size_t block_len;
	uint32_t type;
	int error;

	/* Takes one block after another until the data is used up. */
	at = 0U;
	while (at < len) {
		/* Rejects a block header cut off by the end. */
		if (len - at < RFX_BLOCK_HEAD)
			return RDP_ERR_PROTO;

		/* Reads the block's type and length. */
		block = data + at;
		type = rfx_u16(block);
		block_len = (size_t)rfx_u32(block + 2U);

		/* Rejects a length that does not hold the header or passes the end. */
		if (block_len < RFX_BLOCK_HEAD || block_len > len - at)
			return RDP_ERR_PROTO;

		/* Applies the block; the headers that carry nothing needed are skipped. */
		switch (type) {
		case RFX_BLOCK_SYNC:
			error = rfx_sync(block, block_len);
			break;
		case RFX_BLOCK_VERSIONS:
		case RFX_BLOCK_CHANNELS:
		case RFX_BLOCK_FRAME_BEGIN:
		case RFX_BLOCK_FRAME_END:
			error = RDP_OK;
			break;
		case RFX_BLOCK_CONTEXT:
			error = rfx_context(block, block_len);
			break;
		case RFX_BLOCK_REGION:
			error = rfx_region(rfx, block, block_len);
			break;
		case RFX_BLOCK_TILESET:
			error = rfx_tileset(rfx, block, block_len, picture);
			break;
		default:
			error = RDP_ERR_PROTO;
			break;
		}

		/* Ends the message at the first bad block. */
		if (error != RDP_OK)
			return error;

		/* Moves to the block after this one. */
		at += block_len;
	}

	/* Succeeded: every block was applied. */
	return RDP_OK;
}

/* Checks the SYNC block's length, magic number, and version. */
static int
rfx_sync(
	const uint8_t *block,
	size_t len)
{
	uint32_t magic;
	uint32_t version;

	/* The block has exactly the header, the magic number, and the version. */
	if (len != RFX_SYNC_LEN)
		return RDP_ERR_PROTO;

	/* Refuses another magic number or another version of the codec. */
	magic = rfx_u32(block + 6U);
	version = rfx_u16(block + 10U);
	if (magic != RFX_SYNC_MAGIC || version != RFX_SYNC_VERSION)
		return RDP_ERR_PROTO;

	/* Succeeded: the stream is a RemoteFX stream this decoder knows. */
	return RDP_OK;
}

/* Checks that the context block names the one codec. */
static int
rfx_context(
	const uint8_t *block,
	size_t len)
{
	/* The codec identifier follows the header. */
	if (len < RFX_CONTEXT_HEAD)
		return RDP_ERR_PROTO;

	/* Refuses another codec; the context's values come again with every tileset. */
	if (block[6] != RFX_CODEC_ID)
		return RDP_ERR_PROTO;

	/* Succeeded: the context needs nothing more. */
	return RDP_OK;
}

/* Takes the rectangles of a region block; they hold until the next region. */
static int
rfx_region(
	struct rdp_rfx *rfx,
	const uint8_t *block,
	size_t len)
{
	const uint8_t *entry;
	struct rfx_rect *rect;
	uint32_t count;
	uint32_t i;

	/* The header carries the flags and the number of rectangles. */
	if (len < RFX_REGION_HEAD)
		return RDP_ERR_PROTO;

	/* Rejects more rectangles than the block holds or than the decoder keeps. */
	count = rfx_u16(block + 9U);
	if (count > RFX_RECTS_MAX || (size_t)count * RFX_RECT_LEN > len - RFX_REGION_HEAD)
		return RDP_ERR_PROTO;

	/* Keeps every rectangle; no rectangle at all means the whole picture. */
	for (i = 0U; i < count; i++) {
		entry = block + RFX_REGION_HEAD + (size_t)i * RFX_RECT_LEN;
		rect = &rfx->rects[i];
		rect->left = rfx_u16(entry);
		rect->top = rfx_u16(entry + 2U);
		rect->right = rect->left + rfx_u16(entry + 4U);
		rect->bottom = rect->top + rfx_u16(entry + 6U);
	}

	/* Publishes the number of rectangles the tiles are cut by. */
	rfx->rect_count = count;

	/* Succeeded: the region is set. */
	return RDP_OK;
}

/* Decodes the tiles of a tileset block. */
static int
rfx_tileset(
	struct rdp_rfx *rfx,
	const uint8_t *block,
	size_t len,
	const struct rfx_picture *picture)
{
	uint32_t subtype;
	uint32_t mode;
	uint32_t quant_count;
	uint32_t tile_count;
	uint32_t data_size;
	uint32_t i;
	size_t quant_len;
	size_t at;
	size_t used;
	int error;

	/* The header is followed by the quantization sets and the tiles. */
	if (len < RFX_TILESET_HEAD)
		return RDP_ERR_PROTO;

	/* Refuses another subtype, entropy algorithm, or tile size. */
	subtype = rfx_u16(block + 8U);
	mode = (rfx_u16(block + 12U) >> 10) & 0x0FU;
	if (subtype != RFX_TILESET_SUBTYPE || block[15] != RFX_TILE_SIZE_FIELD)
		return RDP_ERR_PROTO;

	/* Refuses another entropy algorithm. */
	if (mode != RFX_ENTROPY_RLGR1 && mode != RFX_ENTROPY_RLGR3)
		return RDP_ERR_PROTO;

	/* Checks that the quantization sets and the tiles fill the block exactly. */
	quant_count = block[14];
	tile_count = rfx_u16(block + 16U);
	data_size = rfx_u32(block + 18U);
	quant_len = (size_t)quant_count * RFX_QUANT_LEN;
	if (quant_len > len - RFX_TILESET_HEAD)
		return RDP_ERR_PROTO;

	/* Refuses tiles that do not fill the rest of the block. */
	if ((size_t)data_size != len - RFX_TILESET_HEAD - quant_len)
		return RDP_ERR_PROTO;

	/* Bounds the work one message may ask for. */
	if (tile_count > rfx->tiles_left)
		return RDP_ERR_PROTO;

	/* Takes the tiles from the message's allowance. */
	rfx->tiles_left -= tile_count;

	/* Takes the quantization sets. */
	error = rfx_quants(rfx, block + RFX_TILESET_HEAD, quant_count);
	if (error != RDP_OK)
		return error;

	/* Decodes one tile after another. */
	at = RFX_TILESET_HEAD + quant_len;
	for (i = 0U; i < tile_count; i++) {
		error = rfx_tile(rfx, block + at, len - at, mode, picture, &used);
		if (error != RDP_OK)
			return error;

		/* Moves to the tile after this one. */
		at += used;
	}

	/* Rejects bytes left over after the last tile. */
	if (at != len)
		return RDP_ERR_PROTO;

	/* Succeeded: every tile was decoded. */
	return RDP_OK;
}

/* Reads the quantization sets of a tileset as shifts in sub-band order. */
static int
rfx_quants(
	struct rdp_rfx *rfx,
	const uint8_t *data,
	unsigned count)
{
	uint8_t nibbles[RFX_BANDS];
	unsigned i;
	unsigned n;

	/* Reads ten nibbles of each set, the low nibble of a byte first. */
	for (i = 0U; i < count; i++) {
		for (n = 0U; n < RFX_BANDS; n++) {
			nibbles[n] = (uint8_t)((data[i * RFX_QUANT_LEN + n / 2U] >> ((n & 1U) * 4U)) & 0x0FU);

			/* Refuses a value outside the range the codec defines. */
			if (nibbles[n] < RFX_QUANT_MIN || nibbles[n] > RFX_QUANT_LIMIT)
				return RDP_ERR_PROTO;
		}

		/* Puts them into coefficient order; a value q shifts by q - 1. */
		for (n = 0U; n < RFX_BANDS; n++)
			rfx->quants[i].shift[n] = (uint8_t)(nibbles[rfx_band_nibble[n]] - 1U);
	}

	/* Publishes the number of sets the tiles may name. */
	rfx->quant_count = count;

	/* Succeeded: the sets are ready for the tiles. */
	return RDP_OK;
}

/* Decodes one tile and writes what lies inside the region and the picture. */
static int
rfx_tile(
	struct rdp_rfx *rfx,
	const uint8_t *tile,
	size_t avail,
	unsigned mode,
	const struct rfx_picture *picture,
	size_t *used)
{
	uint32_t type;
	uint32_t block_len;
	uint32_t y_len;
	uint32_t cb_len;
	uint32_t cr_len;
	uint32_t left;
	uint32_t top;
	const uint8_t *data;
	int error;

	/* The header is followed by the three components' data. */
	if (avail < RFX_TILE_HEAD)
		return RDP_ERR_PROTO;

	/* Refuses another block or a length past the tileset's end. */
	type = rfx_u16(tile);
	block_len = rfx_u32(tile + 2U);
	if (type != RFX_TILE_TYPE || block_len < RFX_TILE_HEAD || (size_t)block_len > avail)
		return RDP_ERR_PROTO;

	/* Refuses a quantization set the tileset did not carry. */
	if (tile[6] >= rfx->quant_count || tile[7] >= rfx->quant_count || tile[8] >= rfx->quant_count)
		return RDP_ERR_PROTO;

	/* The three lengths fill the block exactly. */
	y_len = rfx_u16(tile + 13U);
	cb_len = rfx_u16(tile + 15U);
	cr_len = rfx_u16(tile + 17U);
	if (RFX_TILE_HEAD + y_len + cb_len + cr_len != block_len)
		return RDP_ERR_PROTO;

	/* Reports the tile's length, also for a tile that is not decoded. */
	*used = block_len;

	/* A tile wholly outside the picture changes nothing and is not decoded. */
	left = rfx_u16(tile + 9U) * RFX_TILE;
	top = rfx_u16(tile + 11U) * RFX_TILE;
	if (left >= picture->width || top >= picture->height)
		return RDP_OK;

	/* Decodes the three components into their planes. */
	data = tile + RFX_TILE_HEAD;
	rfx_component(rfx, data, y_len, mode, &rfx->quants[tile[6]], rfx->planes[0]);
	rfx_component(rfx, data + y_len, cb_len, mode, &rfx->quants[tile[7]], rfx->planes[1]);
	rfx_component(rfx, data + y_len + cb_len, cr_len, mode, &rfx->quants[tile[8]], rfx->planes[2]);

	/* Converts the planes to pixels of the picture. */
	error = rfx_put(rfx, picture, left, top);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the tile is in the picture. */
	return RDP_OK;
}

/* Turns one component's data into 64 by 64 samples with five fraction bits. */
static void
rfx_component(
	struct rdp_rfx *rfx,
	const uint8_t *data,
	size_t len,
	unsigned mode,
	const struct rfx_quant *quant,
	int32_t *plane)
{
	/* Decodes the coefficients and undoes the differences of the last sub-band. */
	rfx_rlgr(data, len, mode, plane);
	rfx_undifference(plane);

	/* Scales each sub-band by its quantization value. */
	rfx_dequantize(plane, quant);

	/* Inverts the wavelet transform from level 3 (8 by 8 sub-bands) down to level 1. */
	rfx_inverse_level(plane + 3840U, rfx->work, 8U);
	rfx_inverse_level(plane + 3072U, rfx->work, 16U);
	rfx_inverse_level(plane, rfx->work, 32U);
}

/* Decodes exactly 4096 coefficients; data that runs out yields zero bits. */
static void
rfx_rlgr(
	const uint8_t *data,
	size_t len,
	unsigned mode,
	int32_t *values)
{
	struct rfx_rlgr_state state;

	/* Starts in the run mode with the initial parameters. */
	state.bits.data = data;
	state.bits.len = len;
	state.bits.at = 0U;
	state.bits.held = 0U;
	state.bits.held_bits = 0U;
	state.values = values;
	state.at = 0U;
	state.k = 1U;
	state.kp = 1 << RFX_LS_GR;
	state.kr = 1U;
	state.krp = 1 << RFX_LS_GR;

	/* Runs one step of the current mode until every coefficient is written. */
	while (state.at < RFX_VALUES) {
		if (state.k != 0U) {
			rfx_run_step(&state);
		} else {
			rfx_value_step(&state, mode);
		}
	}
}

/* Decodes one step of the run mode: a run of zeros and the value that ends it. */
static void
rfx_run_step(
	struct rfx_rlgr_state *state)
{
	uint32_t bit;
	uint32_t run;
	uint32_t sign;
	int32_t magnitude;

	/* Each zero bit stands for a run of 2^k zeros; the data may end inside them. */
	bit = rfx_bits_take(&state->bits, 1U);
	while (bit == 0U) {
		rfx_zeros(state, (uint32_t)1U << state->k);
		state->k = rfx_adapt(&state->kp, RFX_UP_GR);
		if (state->at >= RFX_VALUES)
			return;

		/* Takes the next bit of the unary part. */
		bit = rfx_bits_take(&state->bits, 1U);
	}

	/* The next k bits give the rest of the run. */
	run = rfx_bits_take(&state->bits, state->k);
	rfx_zeros(state, run);
	if (state->at >= RFX_VALUES)
		return;

	/* The value that ends the run is not zero: a sign bit, then magnitude - 1. */
	sign = rfx_bits_take(&state->bits, 1U);
	magnitude = (int32_t)rfx_golomb(state) + 1;
	if (sign != 0U)
		magnitude = -magnitude;

	/* Writes the value and lowers the run parameter. */
	rfx_write(state, magnitude);
	state->k = rfx_adapt(&state->kp, -RFX_DN_GR);
}

/* Decodes one step of the Golomb-Rice mode: one value (RLGR1) or two (RLGR3). */
static void
rfx_value_step(
	struct rfx_rlgr_state *state,
	unsigned mode)
{
	uint32_t coded;
	uint32_t first;
	uint32_t second;
	int32_t value;
	unsigned needed;

	/* Reads the code, which holds one value or the sum of two. */
	coded = rfx_golomb(state);
	if (mode == RFX_ENTROPY_RLGR1) {
		/* A zero moves toward the run mode, another value away from it. */
		if (coded == 0U) {
			rfx_write(state, 0);
			state->k = rfx_adapt(&state->kp, RFX_UQ_GR);
		} else {
			value = rfx_magnitude_sign(coded);
			rfx_write(state, value);
			state->k = rfx_adapt(&state->kp, -RFX_DQ_GR);
		}

		/* Succeeded: one value is written. */
		return;
	}

	/* Splits the sum: the first value takes as many bits as the sum needs. */
	needed = rfx_bits_needed(coded);
	first = rfx_bits_take(&state->bits, needed);
	second = coded - first;
	if (first != 0U && second != 0U) {
		state->k = rfx_adapt(&state->kp, -2 * RFX_DQ_GR);
	} else if (first == 0U && second == 0U) {
		state->k = rfx_adapt(&state->kp, 2 * RFX_UQ_GR);
	}

	/* Writes both; the last one is dropped when only one coefficient is left. */
	value = rfx_magnitude_sign(first);
	rfx_write(state, value);
	value = rfx_magnitude_sign(second);
	rfx_write(state, value);
}

/* Reads one adaptive Golomb-Rice code and adapts its parameter. */
static uint32_t
rfx_golomb(
	struct rfx_rlgr_state *state)
{
	uint32_t bit;
	uint32_t ones;
	uint32_t coded;

	/* Counts the leading one bits; the data's end reads as zero and stops them. */
	ones = 0U;
	bit = rfx_bits_take(&state->bits, 1U);
	while (bit != 0U) {
		ones++;
		bit = rfx_bits_take(&state->bits, 1U);
	}

	/* Joins them with the next kr bits; a component is short enough not to overflow. */
	coded = (ones << state->kr) | rfx_bits_take(&state->bits, state->kr);

	/* One leading one keeps the parameter as it is. */
	if (ones == 0U) {
		state->kr = rfx_adapt(&state->krp, -2);
	} else if (ones != 1U) {
		state->kr = rfx_adapt(&state->krp, (int)ones);
	}

	/* Succeeded: the decoded code. */
	return coded;
}

/* Writes a run of zeros, cut at the last coefficient. */
static void
rfx_zeros(
	struct rfx_rlgr_state *state,
	uint32_t count)
{
	/* Cuts the run at the end of the component. */
	if (count > RFX_VALUES - state->at)
		count = RFX_VALUES - state->at;

	/* Fills the run. */
	memset(state->values + state->at, 0, (size_t)count * sizeof(*state->values));
	state->at += count;
}

/* Writes one coefficient unless the component is full. */
static void
rfx_write(
	struct rfx_rlgr_state *state,
	int32_t value)
{
	/* Drops a value past the last coefficient. */
	if (state->at >= RFX_VALUES)
		return;

	/* Appends the value. */
	state->values[state->at] = value;
	state->at++;
}

/* Moves an adaptation parameter within its range and returns the shift it gives. */
static unsigned
rfx_adapt(
	int *parameter,
	int delta)
{
	int moved;

	/* Keeps the parameter between 0 and the maximum. */
	moved = *parameter + delta;
	if (moved > RFX_KP_MAX)
		moved = RFX_KP_MAX;

	/* Keeps it from going below 0. */
	if (moved < 0)
		moved = 0;

	/* Keeps the new parameter. */
	*parameter = moved;

	/* Succeeded: the parameter's shift count. */
	return (unsigned)(moved >> RFX_LS_GR);
}

/* Turns a code of 2 * magnitude - sign into the signed value. */
static int32_t
rfx_magnitude_sign(
	uint32_t coded)
{
	/* An odd code is negative. */
	if ((coded & 1U) != 0U)
		return -(int32_t)(coded >> 1) - 1;

	/* Succeeded: an even code is half of itself. */
	return (int32_t)(coded >> 1);
}

/* Returns the number of bits needed to hold the value, 0 for zero. */
static unsigned
rfx_bits_needed(
	uint32_t value)
{
	unsigned count;

	/* Counts the bits up to the highest one. */
	count = 0U;
	while (value != 0U) {
		count++;
		value >>= 1;
	}

	/* Succeeded: the bit length. */
	return count;
}

/* Takes up to 32 bits, top bit of each byte first; past the end they are zero. */
static uint32_t
rfx_bits_take(
	struct rfx_bits *bits,
	unsigned count)
{
	uint32_t taken;

	/* Taking nothing gives zero. */
	if (count == 0U)
		return 0U;

	/* Fills the held bits from the data while a whole byte fits. */
	while (bits->held_bits <= 56U && bits->at < bits->len) {
		bits->held |= (uint64_t)bits->data[bits->at] << (56U - bits->held_bits);
		bits->held_bits += 8U;
		bits->at++;
	}

	/* Takes the top bits; the positions past the data are zero already. */
	taken = (uint32_t)(bits->held >> (64U - count));
	bits->held <<= count;
	if (bits->held_bits > count) {
		bits->held_bits -= count;
	} else {
		bits->held_bits = 0U;
	}

	/* Succeeded: the taken bits, right aligned. */
	return taken;
}

/* Limits a value to the signed 16-bit range. */
static int32_t
rfx_clamp16(
	int64_t value)
{
	/* Clamps below the range. */
	if (value < -32768)
		return -32768;

	/* Clamps above the range. */
	if (value > 32767)
		return 32767;

	/* Succeeded: the value already fits. */
	return (int32_t)value;
}

/* Adds up the last sub-band's differences and limits every coefficient. */
static void
rfx_undifference(
	int32_t *values)
{
	int64_t sum;
	unsigned i;

	/* Each coefficient of the last sub-band adds to the one before it. */
	sum = 0;
	for (i = RFX_LL3_FIRST; i < RFX_VALUES; i++) {
		sum += values[i];
		values[i] = rfx_clamp16(sum);
	}

	/* Limits the other coefficients, so that the transform cannot overflow. */
	for (i = 0U; i < RFX_LL3_FIRST; i++)
		values[i] = rfx_clamp16(values[i]);
}

/* Scales every sub-band by 2^(q - 1) and limits the result again. */
static void
rfx_dequantize(
	int32_t *values,
	const struct rfx_quant *quant)
{
	int32_t *first;
	int32_t factor;
	unsigned band;
	unsigned i;

	/* Each sub-band has its own quantization value. */
	for (band = 0U; band < RFX_BANDS; band++) {
		first = values + rfx_band_first[band];
		factor = (int32_t)1 << quant->shift[band];
		for (i = 0U; i < rfx_band_count[band]; i++)
			first[i] = rfx_clamp16((int64_t)first[i] * factor);
	}
}

/*
 * Inverts one wavelet level in place.  The block holds the HL, LH, HH and LL
 * sub-bands of n by n each, and receives 2n by 2n samples.
 */
static void
rfx_inverse_level(
	int32_t *block,
	int32_t *work,
	unsigned n)
{
	const int32_t *hl;
	const int32_t *lh;
	const int32_t *hh;
	const int32_t *ll;
	unsigned row;

	/* Finds the four sub-bands of the block. */
	hl = block;
	lh = block + (size_t)n * n;
	hh = block + (size_t)n * n * 2U;
	ll = block + (size_t)n * n * 3U;

	/* Transforms horizontally: LL with HL gives L, LH with HH gives H. */
	for (row = 0U; row < n; row++) {
		rfx_row(ll + (size_t)row * n, hl + (size_t)row * n, work + (size_t)row * 2U * n, n);
		rfx_row(lh + (size_t)row * n, hh + (size_t)row * n, work + (size_t)(n + row) * 2U * n, n);
	}

	/* Transforms vertically: L and H give the samples. */
	rfx_columns(work, block, n);
}

/* Inverts the 5/3 lifting of one row of n low and n high coefficients. */
static void
rfx_row(
	const int32_t *low,
	const int32_t *high,
	int32_t *out,
	unsigned n)
{
	unsigned i;

	/* Recovers the even samples; the first high has no left neighbor and repeats. */
	out[0] = low[0] - ((high[0] + high[0] + 1) >> 1);
	for (i = 1U; i < n; i++)
		out[2U * i] = low[i] - ((high[i - 1U] + high[i] + 1) >> 1);

	/* Recovers the odd samples from their neighbors; the last one repeats the left. */
	for (i = 0U; i + 1U < n; i++)
		out[2U * i + 1U] = 2 * high[i] + ((out[2U * i] + out[2U * i + 2U]) >> 1);

	/* The last odd sample repeats its left neighbor. */
	out[2U * n - 1U] = 2 * high[n - 1U] + ((out[2U * n - 2U] + out[2U * n - 2U]) >> 1);
}

/* Inverts the 5/3 lifting of all 2n columns, a whole row at a time. */
static void
rfx_columns(
	const int32_t *work,
	int32_t *out,
	unsigned n)
{
	const int32_t *low;
	const int32_t *high;
	const int32_t *before;
	const int32_t *above;
	const int32_t *below;
	int32_t *row;
	unsigned width;
	unsigned m;
	unsigned previous;
	unsigned next;
	unsigned c;

	/* Recovers the even rows; the first high row repeats above the block. */
	width = 2U * n;
	for (m = 0U; m < n; m++) {
		previous = 0U;
		if (m != 0U)
			previous = m - 1U;

		/* Takes the low row, the high rows around it and the output row. */
		low = work + (size_t)m * width;
		before = work + (size_t)(n + previous) * width;
		high = work + (size_t)(n + m) * width;
		row = out + (size_t)m * 2U * width;
		for (c = 0U; c < width; c++)
			row[c] = low[c] - ((before[c] + high[c] + 1) >> 1);
	}

	/* Recovers the odd rows; the last even row repeats below the block. */
	for (m = 0U; m < n; m++) {
		next = m;
		if (m + 1U < n)
			next = m + 1U;

		/* Takes the high row and the even rows around the output row. */
		high = work + (size_t)(n + m) * width;
		above = out + (size_t)m * 2U * width;
		below = out + (size_t)next * 2U * width;
		row = out + ((size_t)m * 2U + 1U) * width;
		for (c = 0U; c < width; c++)
			row[c] = 2 * high[c] + ((above[c] + below[c]) >> 1);
	}
}

/* Writes the decoded tile wherever it meets the region and the picture. */
static int
rfx_put(
	struct rdp_rfx *rfx,
	const struct rfx_picture *picture,
	uint32_t tile_left,
	uint32_t tile_top)
{
	struct rfx_rect whole;
	struct rfx_rect area;
	const struct rfx_rect *rect;
	unsigned i;
	int error;

	/* Cuts the tile at the picture's right and bottom edges. */
	whole.left = tile_left;
	whole.top = tile_top;
	whole.right = tile_left + RFX_TILE;
	if (whole.right > picture->width)
		whole.right = picture->width;

	/* Cuts the tile at the bottom edge. */
	whole.bottom = tile_top + RFX_TILE;
	if (whole.bottom > picture->height)
		whole.bottom = picture->height;

	/* Without rectangles the region is the whole picture. */
	if (rfx->rect_count == 0U) {
		error = rfx_put_area(rfx, picture, tile_left, tile_top, &whole);
		if (error != RDP_OK)
			return error;

		/* Succeeded: the whole tile is in the picture. */
		return RDP_OK;
	}

	/* Writes the overlap with every rectangle; overlapping ones write the same. */
	for (i = 0U; i < rfx->rect_count; i++) {
		rect = &rfx->rects[i];
		area = whole;
		if (rect->left > area.left)
			area.left = rect->left;

		/* Cuts at the rectangle's top edge. */
		if (rect->top > area.top)
			area.top = rect->top;

		/* Cuts at the rectangle's right edge. */
		if (rect->right < area.right)
			area.right = rect->right;

		/* Cuts at the rectangle's bottom edge. */
		if (rect->bottom < area.bottom)
			area.bottom = rect->bottom;

		/* Skips a rectangle that does not meet the tile. */
		if (area.left >= area.right || area.top >= area.bottom)
			continue;

		/* Writes the part of the tile inside the rectangle. */
		error = rfx_put_area(rfx, picture, tile_left, tile_top, &area);
		if (error != RDP_OK)
			return error;
	}

	/* Succeeded: every rectangle's part of the tile is written. */
	return RDP_OK;
}

/* Converts one area of the decoded tile to 0xFFRRGGBB pixels of the picture. */
static int
rfx_put_area(
	struct rdp_rfx *rfx,
	const struct rfx_picture *picture,
	uint32_t tile_left,
	uint32_t tile_top,
	const struct rfx_rect *area)
{
	const int32_t *ys;
	const int32_t *cbs;
	const int32_t *crs;
	uint32_t *line;
	uint32_t x;
	uint32_t y;
	uint32_t in_tile;
	int32_t shifted;
	int32_t luma;
	int32_t cb;
	int32_t cr;
	int32_t clamped;
	uint32_t red;
	uint32_t green;
	uint32_t blue;
	uint64_t count;

	/* Takes the area's pixels from the message's budget before writing them. */
	count = (uint64_t)(area->right - area->left) * (uint64_t)(area->bottom - area->top);
	if (count > rfx->budget)
		return RDP_ERR_PROTO;

	/* Spends the pixels. */
	rfx->budget -= count;

	/* Takes the three components of the decoded tile. */
	ys = rfx->planes[0];
	cbs = rfx->planes[1];
	crs = rfx->planes[2];

	/* Converts every pixel of the area row by row. */
	for (y = area->top; y < area->bottom; y++) {
		line = picture->pixels + (size_t)y * picture->stride;
		for (x = area->left; x < area->right; x++) {
			in_tile = (y - tile_top) * RFX_TILE + (x - tile_left);

			/* Limits the components to 16 bits, then the lifted luma again. */
			clamped = rfx_clamp16(ys[in_tile]);
			shifted = rfx_clamp16((int64_t)clamped + 4096);
			cb = rfx_clamp16(cbs[in_tile]);
			cr = rfx_clamp16(crs[in_tile]);

			/* Applies the color matrix with the rounding and 5 + 14 fraction bits. */
			luma = shifted * 16384 + 262144;
			red = rfx_color_byte((luma + 22979 * cr) >> 19);
			green = rfx_color_byte((luma - 5632 * cb - 11705 * cr) >> 19);
			blue = rfx_color_byte((luma + 28998 * cb) >> 19);

			/* Stores the opaque pixel. */
			line[x] = 0xFF000000U | (red << 16) | (green << 8) | blue;
		}
	}

	/* Succeeded: the area is in the picture. */
	return RDP_OK;
}

/* Limits a color value to one byte. */
static uint32_t
rfx_color_byte(
	int32_t value)
{
	/* Clamps negative values to zero. */
	if (value < 0)
		return 0U;

	/* Clamps values above 255 to 255. */
	if (value > 255)
		return 255U;

	/* Succeeded: the value already fits. */
	return (uint32_t)value;
}
