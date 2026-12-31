/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The macroblocks of the software H.264 encoder (h264enc-mb.h).
 *
 * The luma's 4x4 blocks are numbered in coding order (luma4x4BlkIdx, 6.4.3):
 * four 8x8 quarters in raster order, four blocks in raster order in each.  The
 * chroma's are in raster order.
 *
 * The chroma is quantized and scaled with its own quantizer, QPC of the
 * luma's (Table 8-15, h264sw_chroma_qp): the picture parameter set's
 * chroma_qp_index_offset is 0.
 */

#include "h264enc-mb.h"
#include "h264enc-residual.h"
#include "h264sw-cavlc.h"
#include "h264sw-tables.h"

#include <string.h>

/* A P picture skips a macroblock whose samples differ from the reconstruction by less than this in all. */
#define H264ENC_SKIP_SAD	128U

/* The values of the chroma field of the coded_block_pattern. */
#define H264ENC_CHROMA_NONE	0U
#define H264ENC_CHROMA_DC	1U
#define H264ENC_CHROMA_AC	2U

static int mb_load_block(uint8_t *kept, size_t kept_stride, const uint8_t *plane, size_t plane_stride, uint32_t width, uint32_t height, uint32_t x, uint32_t y, unsigned side, unsigned bytes);
static void mb_pad(uint8_t *padded, const uint8_t *plane, size_t plane_stride, uint32_t width, uint32_t height, uint32_t x, uint32_t y, unsigned side, unsigned bytes);
static void mb_split_chroma(struct h264sw_enc *enc, uint32_t mbx, uint32_t mby);
static unsigned mb_transform_intra_luma(const struct h264sw_enc *enc, const struct h264enc_band *band, uint32_t mbx, uint32_t mby, struct h264enc_mb *mb);
static unsigned mb_transform_inter_luma(const struct h264sw_enc *enc, uint32_t mbx, uint32_t mby, struct h264enc_mb *mb);
static unsigned mb_transform_chroma(const struct h264sw_enc *enc, const struct h264enc_band *band, uint32_t mbx, uint32_t mby, int is_idr, struct h264enc_mb *mb);
static void mb_write_luma(struct h264sw_enc *enc, struct h264enc_band *band, uint32_t mbx, uint32_t mby, int is_idr, const struct h264enc_mb *mb);
static void mb_write_chroma(struct h264sw_enc *enc, struct h264enc_band *band, uint32_t mbx, uint32_t mby, const struct h264enc_mb *mb);
static void mb_rebuild_luma(struct h264sw_enc *enc, uint32_t mbx, uint32_t mby, int is_idr, struct h264enc_mb *mb);
static void mb_rebuild_chroma(struct h264sw_enc *enc, uint32_t mbx, uint32_t mby, int is_idr, struct h264enc_mb *mb);
static uint32_t mb_sad(const uint8_t *cur, const uint8_t *ref, size_t stride, unsigned side, uint32_t sum);
static uint8_t mb_dc_luma(const struct h264sw_enc *enc, const struct h264enc_band *band, uint32_t mbx, uint32_t mby);
static uint8_t mb_dc_chroma(const struct h264sw_enc *enc, const struct h264enc_band *band, const uint8_t *plane, uint32_t mbx, uint32_t mby, unsigned block);
static int mb_luma_context(const struct h264sw_enc *enc, const struct h264enc_band *band, uint32_t mbx, uint32_t mby, uint32_t bx, uint32_t by);
static int mb_chroma_context(const struct h264sw_enc *enc, const struct h264enc_band *band, const uint8_t *counts, uint32_t mbx, uint32_t mby, uint32_t bx, uint32_t by);
static int mb_context(int left, int above);
static uint32_t mb_luma_block(uint32_t bx, uint32_t by);
static size_t mb_luma_offset(const struct h264sw_enc *enc, uint32_t mbx, uint32_t mby, unsigned block, unsigned *raster);
static size_t mb_chroma_offset(const struct h264sw_enc *enc, uint32_t mbx, uint32_t mby, unsigned block);
static void mb_residual(const uint8_t *cur, const uint8_t *ref, size_t stride, int16_t *samples);
static void mb_residual_flat(const uint8_t *cur, size_t stride, uint8_t value, int16_t *samples);
static void mb_add(uint8_t *ref, size_t stride, const int16_t *samples);
static void mb_add_flat(uint8_t *ref, size_t stride, uint8_t value, const int16_t *samples);
static void mb_fill(uint8_t *ref, size_t stride, uint8_t value);
static void mb_hadamard_chroma(const int16_t *values, int16_t *transformed);
static uint8_t mb_clip(int32_t value);

/*
 * Makes the codeNum of each coded_block_pattern from the decoder's table of
 * the pattern of each codeNum (Table 9-4 (a)).
 */
void
h264enc_mb_tables(
	struct h264sw_enc *enc)
{
	unsigned inter;
	unsigned code;

	/* Each codeNum of the intra and the inter columns. */
	for (inter = 0U; inter < 2U; inter++) {
		for (code = 0U; code < H264SW_CBP_CODES; code++)
			enc->code_of_cbp[inter][h264sw_cavlc_cbp_values[inter][code]] = (uint8_t)code;
	}
}

/*
 * Takes a macroblock of the picture into the planes kept of it, and tells
 * whether it differs from the one of the picture before.
 */
int
h264enc_mb_load(
	struct h264sw_enc *enc,
	const struct media_encoder_picture *picture,
	uint32_t mbx,
	uint32_t mby)
{
	size_t luma;
	size_t chroma;
	size_t pairs;
	uint32_t width;
	uint32_t height;
	int changed_y;
	int changed_u;
	int changed_v;

	/* The luma. */
	luma = (size_t)mby * 16U * enc->stride_y + (size_t)mbx * 16U;
	changed_y = mb_load_block(enc->cur_y + luma, enc->stride_y, picture->plane[0], picture->stride[0],
				  enc->width, enc->height, mbx * 16U, mby * 16U, 16U, 1U);

	/* The chroma: I420's two planes, or NV12's pairs, which are split only when they changed. */
	width = (enc->width + 1U) / 2U;
	height = (enc->height + 1U) / 2U;
	chroma = (size_t)mby * 8U * enc->stride_c + (size_t)mbx * 8U;
	changed_v = 0;
	if (enc->input == MEDIA_ENCODER_INPUT_I420) {
		changed_u = mb_load_block(enc->cur_u + chroma, enc->stride_c, picture->plane[1], picture->stride[1],
					  width, height, mbx * 8U, mby * 8U, 8U, 1U);
		changed_v = mb_load_block(enc->cur_v + chroma, enc->stride_c, picture->plane[2], picture->stride[2],
					  width, height, mbx * 8U, mby * 8U, 8U, 1U);
	} else {
		pairs = (size_t)mby * 8U * enc->stride_y + (size_t)mbx * 16U;
		changed_u = mb_load_block(enc->cur_uv + pairs, enc->stride_y, picture->plane[1], picture->stride[1],
					  width, height, mbx * 8U, mby * 8U, 8U, 2U);
		if (changed_u != 0)
			mb_split_chroma(enc, mbx, mby);
	}

	/* A change in any plane. */
	if (changed_y != 0 ||
	    changed_u != 0 ||
	    changed_v != 0)
		return 1;

	/* Succeeded: the macroblock is the one of the picture before. */
	return 0;
}

/*
 * Tells whether a P picture can skip a macroblock: by its source, unchanged
 * since it was written well enough, or by the sum of the differences of its
 * samples from the reconstruction.
 */
int
h264enc_mb_can_skip(
	const struct h264sw_enc *enc,
	uint32_t mbx,
	uint32_t mby,
	int changed)
{
	size_t luma;
	size_t chroma;
	uint32_t sum;

	/* The same source as when it was written, at a quantizer no coarser than now: nothing new to say. */
	if (changed == 0 && enc->coded_qp[mby * enc->mb_w + mbx] <= enc->qp)
		return 1;

	/* The luma, then the two chroma planes while the sum is below the limit. */
	luma = (size_t)mby * 16U * enc->stride_y + (size_t)mbx * 16U;
	chroma = (size_t)mby * 8U * enc->stride_c + (size_t)mbx * 8U;
	sum = mb_sad(enc->cur_y + luma, enc->ref_y + luma, enc->stride_y, 16U, 0U);
	if (sum >= H264ENC_SKIP_SAD)
		return 0;

	/* And the two chroma planes, added on. */
	sum = mb_sad(enc->cur_u + chroma, enc->ref_u + chroma, enc->stride_c, 8U, sum);
	if (sum >= H264ENC_SKIP_SAD)
		return 0;

	/* The other chroma plane. */
	sum = mb_sad(enc->cur_v + chroma, enc->ref_v + chroma, enc->stride_c, 8U, sum);
	if (sum >= H264ENC_SKIP_SAD)
		return 0;

	/* Succeeded: the reconstruction is close enough. */
	return 1;
}

/*
 * Skips a macroblock of a P picture: its blocks count no coded values, and
 * the reconstruction, its prediction, stays.
 */
void
h264enc_mb_skip(
	struct h264sw_enc *enc,
	uint32_t mbx,
	uint32_t mby)
{
	uint32_t index;

	/* The counts of the macroblock's blocks. */
	index = mby * enc->mb_w + mbx;
	memset(&enc->nz_y[index * 16U], 0, 16U);
	memset(&enc->nz_u[index * 4U], 0, 4U);
	memset(&enc->nz_v[index * 4U], 0, 4U);
}

/*
 * Predicts a macroblock, takes the difference from the picture, and
 * transforms and quantizes it.
 */
void
h264enc_mb_transform(
	const struct h264sw_enc *enc,
	const struct h264enc_band *band,
	uint32_t mbx,
	uint32_t mby,
	int is_idr,
	struct h264enc_mb *mb)
{
	unsigned luma;
	unsigned chroma;

	/* The luma, by the prediction of the picture's kind. */
	if (is_idr != 0)
		luma = mb_transform_intra_luma(enc, band, mbx, mby, mb);
	else
		luma = mb_transform_inter_luma(enc, mbx, mby, mb);

	/* The chroma. */
	chroma = mb_transform_chroma(enc, band, mbx, mby, is_idr, mb);

	/* The coded_block_pattern of the parts that have something. */
	mb->cbp = luma | (chroma << 4);
}

/*
 * Writes a macroblock: the run of skips before it in a P picture, mb_type,
 * the prediction's syntax, coded_block_pattern, mb_qp_delta and the residual
 * blocks (7.3.5).
 */
void
h264enc_mb_write(
	struct h264sw_enc *enc,
	struct h264enc_band *band,
	uint32_t mbx,
	uint32_t mby,
	int is_idr,
	const struct h264enc_mb *mb,
	uint32_t skip_run)
{
	struct h264enc_bits *bits;
	uint32_t type;
	int32_t delta;

	/* The syntax goes into the band's slice. */
	bits = &band->bits;

	/* The counts of the blocks that are not written stay 0; the macroblock is written at its quantizer. */
	h264enc_mb_skip(enc, mbx, mby);
	enc->coded_qp[mby * enc->mb_w + mbx] = (uint8_t)mb->qp;

	/* mb_qp_delta, from the quantizer of the macroblock written before in the slice, within -26 to 25 (7.4.5). */
	delta = (int32_t)mb->qp - (int32_t)band->last_qp;
	if (delta > 25)
		delta -= 52;

	/* And from below. */
	if (delta < -26)
		delta += 52;

	/*
	 * An I_16x16 macroblock's type says its prediction (DC, 2) and its
	 * coded_block_pattern (Table 7-11), followed by the chroma's DC
	 * prediction and mb_qp_delta.  A P_L0_16x16 one (type 0) has its motion
	 * vector difference of zero, its coded_block_pattern and mb_qp_delta when
	 * something is coded.
	 */
	if (is_idr != 0) {
		type = 1U + 2U + 4U * (mb->cbp >> 4);
		if ((mb->cbp & 15U) != 0U)
			type += 12U;

		/* The slice's type of macroblock, with its coded pattern. */
		h264enc_bits_ue(bits, type);
		h264enc_bits_ue(bits, 0U);
		h264enc_bits_se(bits, delta);
		band->last_qp = mb->qp;
	} else {
		h264enc_bits_ue(bits, skip_run);
		h264enc_bits_ue(bits, 0U);
		h264enc_bits_se(bits, 0);
		h264enc_bits_se(bits, 0);
		h264enc_bits_ue(bits, enc->code_of_cbp[1][mb->cbp]);
		if (mb->cbp != 0U) {
			h264enc_bits_se(bits, delta);
			band->last_qp = mb->qp;
		}
	}

	/* The residual blocks, luma first. */
	mb_write_luma(enc, band, mbx, mby, is_idr, mb);
	mb_write_chroma(enc, band, mbx, mby, mb);
}

/*
 * Makes the decoder's reconstruction of a written macroblock in the reference
 * planes: the prediction plus the scaled and inverse transformed levels.
 */
void
h264enc_mb_rebuild(
	struct h264sw_enc *enc,
	uint32_t mbx,
	uint32_t mby,
	int is_idr,
	struct h264enc_mb *mb)
{
	/* The luma and the chroma. */
	mb_rebuild_luma(enc, mbx, mby, is_idr, mb);
	mb_rebuild_chroma(enc, mbx, mby, is_idr, mb);
}

/* Takes a square block of a plane into the kept one, the rows from the first that differs; 1 when one differed. */
static int
mb_load_block(
	uint8_t *kept,
	size_t kept_stride,
	const uint8_t *plane,
	size_t plane_stride,
	uint32_t width,
	uint32_t height,
	uint32_t x,
	uint32_t y,
	unsigned side,
	unsigned bytes)
{
	uint8_t padded[256];
	const uint8_t *source;
	size_t source_stride;
	size_t row_bytes;
	unsigned row;
	int order;

	/* The block in the plane, or a copy of it with the plane's edge repeated where it goes past it. */
	row_bytes = (size_t)side * bytes;
	if (x + side <= width && y + side <= height) {
		source = plane + (size_t)y * plane_stride + (size_t)x * bytes;
		source_stride = plane_stride;
	} else {
		mb_pad(padded, plane, plane_stride, width, height, x, y, side, bytes);
		source = padded;
		source_stride = row_bytes;
	}

	/* The rows that are as they were. */
	for (row = 0U; row < side; row++) {
		order = memcmp(kept + row * kept_stride, source + row * source_stride, row_bytes);
		if (order != 0)
			break;
	}

	/* Every row the same: nothing changed. */
	if (row == side)
		return 0;

	/* The first row that differs and the ones after it are copied. */
	for (; row < side; row++)
		memcpy(kept + row * kept_stride, source + row * source_stride, row_bytes);

	/* Succeeded: the block changed. */
	return 1;
}

/* Copies a block that goes past a plane's right or bottom edge, the last sample and row repeated. */
static void
mb_pad(
	uint8_t *padded,
	const uint8_t *plane,
	size_t plane_stride,
	uint32_t width,
	uint32_t height,
	uint32_t x,
	uint32_t y,
	unsigned side,
	unsigned bytes)
{
	uint32_t from_x;
	uint32_t from_y;
	unsigned column;
	unsigned row;

	/* Each sample from the nearest one in the plane. */
	for (row = 0U; row < side; row++) {
		from_y = y + row;
		if (from_y >= height)
			from_y = height - 1U;

		/* Each sample of the row. */
		for (column = 0U; column < side; column++) {
			from_x = x + column;
			if (from_x >= width)
				from_x = width - 1U;

			/* The sample, or the edge's beside it. */
			memcpy(padded + (size_t)(row * side + column) * bytes,
			       plane + (size_t)from_y * plane_stride + (size_t)from_x * bytes, bytes);
		}
	}
}

/* Splits a macroblock of NV12's kept chroma pairs into the Cb and Cr planes. */
static void
mb_split_chroma(
	struct h264sw_enc *enc,
	uint32_t mbx,
	uint32_t mby)
{
	const uint8_t *pairs;
	size_t chroma;
	unsigned x;
	unsigned y;

	/* Each pair of the 8 by 8 block: Cb, then Cr. */
	pairs = enc->cur_uv + (size_t)mby * 8U * enc->stride_y + (size_t)mbx * 16U;
	chroma = (size_t)mby * 8U * enc->stride_c + (size_t)mbx * 8U;
	for (y = 0U; y < 8U; y++) {
		for (x = 0U; x < 8U; x++) {
			enc->cur_u[chroma + y * enc->stride_c + x] = pairs[y * enc->stride_y + x * 2U];
			enc->cur_v[chroma + y * enc->stride_c + x] = pairs[y * enc->stride_y + x * 2U + 1U];
		}
	}
}

/*
 * Transforms an intra macroblock's luma: the AC of each block, and the DC values
 * through their Hadamard transform.  Returns the luma's coded_block_pattern,
 * which for an Intra 16x16 macroblock is all of the AC or none.
 */
static unsigned
mb_transform_intra_luma(
	const struct h264sw_enc *enc,
	const struct h264enc_band *band,
	uint32_t mbx,
	uint32_t mby,
	struct h264enc_mb *mb)
{
	int16_t samples[16];
	int16_t dc[16];
	size_t offset;
	unsigned block;
	unsigned raster;
	unsigned coded;

	/* One DC value predicts the whole macroblock. */
	mb->pred_luma = mb_dc_luma(enc, band, mbx, mby);

	/* Each block: its AC values are quantized, its DC value is gathered by its place in the macroblock. */
	coded = 0U;
	for (block = 0U; block < 16U; block++) {
		offset = mb_luma_offset(enc, mbx, mby, block, &raster);
		mb_residual_flat(enc->cur_y + offset, enc->stride_y, mb->pred_luma, samples);
		h264enc_forward(samples, mb->luma[block]);
		dc[raster] = mb->luma[block][0];
		coded |= h264enc_quantize(mb->luma[block], mb->qp, 1, 1);
	}

	/* The sixteen DC values. */
	h264enc_hadamard(dc, mb->luma_dc);
	h264enc_quantize_dc(mb->luma_dc, 16U, mb->qp);

	/* Succeeded: the AC values are coded when one is left. */
	if (coded != 0U)
		return 15U;

	/* Succeeded: no AC value is left. */
	return 0U;
}

/* Transforms an inter macroblock's luma against the reference at the same place; returns its coded_block_pattern. */
static unsigned
mb_transform_inter_luma(
	const struct h264sw_enc *enc,
	uint32_t mbx,
	uint32_t mby,
	struct h264enc_mb *mb)
{
	int16_t samples[16];
	size_t offset;
	unsigned block;
	unsigned raster;
	unsigned coded;
	unsigned pattern;

	/* Each block; a quarter is coded when one of its blocks has a value. */
	pattern = 0U;
	for (block = 0U; block < 16U; block++) {
		offset = mb_luma_offset(enc, mbx, mby, block, &raster);
		mb_residual(enc->cur_y + offset, enc->ref_y + offset, enc->stride_y, samples);
		h264enc_forward(samples, mb->luma[block]);
		coded = h264enc_quantize(mb->luma[block], mb->qp, 0, 0);
		pattern |= coded << (block / 4U);
	}

	/* Succeeded: the quarters that are coded. */
	return pattern;
}

/*
 * Transforms both chroma planes: the AC of each block, and the four DC values
 * through a 2x2 transform.  Returns the chroma field of the
 * coded_block_pattern.
 */
static unsigned
mb_transform_chroma(
	const struct h264sw_enc *enc,
	const struct h264enc_band *band,
	uint32_t mbx,
	uint32_t mby,
	int is_idr,
	struct h264enc_mb *mb)
{
	const uint8_t *cur;
	const uint8_t *ref;
	int16_t samples[16];
	int16_t dc[4];
	size_t offset;
	unsigned plane;
	unsigned block;
	unsigned at;
	unsigned coded_ac;
	uint32_t qp;
	int coded_dc;

	/* The chroma's quantizer for the macroblock's. */
	qp = h264sw_chroma_qp[mb->qp];

	/* Each plane. */
	coded_ac = 0U;
	coded_dc = 0;
	for (plane = 0U; plane < 2U; plane++) {
		cur = enc->cur_u;
		ref = enc->ref_u;
		if (plane == 1U) {
			cur = enc->cur_v;
			ref = enc->ref_v;
		}

		/* Each block, against the intra prediction or the reference. */
		for (block = 0U; block < 4U; block++) {
			offset = mb_chroma_offset(enc, mbx, mby, block);
			if (is_idr != 0) {
				mb->pred_chroma[plane][block] = mb_dc_chroma(enc, band, ref, mbx, mby, block);
				mb_residual_flat(cur + offset, enc->stride_c, mb->pred_chroma[plane][block], samples);
			} else {
				mb_residual(cur + offset, ref + offset, enc->stride_c, samples);
			}

			/* Its transform; the DC is coded with the others'. */
			h264enc_forward(samples, mb->chroma[plane][block]);
			dc[block] = mb->chroma[plane][block][0];
			coded_ac |= h264enc_quantize(mb->chroma[plane][block], qp, is_idr, 1);
		}

		/* The four DC values. */
		mb_hadamard_chroma(dc, mb->chroma_dc[plane]);
		h264enc_quantize_dc(mb->chroma_dc[plane], 4U, qp);
		for (at = 0U; at < 4U; at++) {
			if (mb->chroma_dc[plane][at] != 0)
				coded_dc = 1;
		}
	}

	/* Succeeded: the AC values too, the DC values alone, or nothing. */
	if (coded_ac != 0U)
		return H264ENC_CHROMA_AC;

	/* The DC values alone. */
	if (coded_dc != 0)
		return H264ENC_CHROMA_DC;

	/* Succeeded: nothing of the chroma is coded. */
	return H264ENC_CHROMA_NONE;
}

/* Writes the luma's residual: an intra macroblock's DC block and then the AC blocks, or an inter one's coded quarters. */
static void
mb_write_luma(
	struct h264sw_enc *enc,
	struct h264enc_band *band,
	uint32_t mbx,
	uint32_t mby,
	int is_idr,
	const struct h264enc_mb *mb)
{
	uint32_t index;
	uint32_t bx;
	uint32_t by;
	unsigned block;
	unsigned count;
	uint8_t nonzero;
	int context;

	/* An intra macroblock's DC values, with the nC of its first block. */
	index = mby * enc->mb_w + mbx;
	count = 16U;
	if (is_idr != 0) {
		context = mb_luma_context(enc, band, mbx, mby, 0U, 0U);
		h264enc_block(&band->bits, mb->luma_dc, 16U, context, &nonzero);
		count = 15U;
	}

	/* The blocks of the quarters the pattern codes. */
	for (block = 0U; block < 16U; block++) {
		if ((mb->cbp & (1U << (block / 4U))) == 0U)
			continue;

		/* The block's place in the macroblock. */
		bx = ((block >> 2) & 1U) * 2U + (block & 1U);
		by = (block >> 3) * 2U + ((block >> 1) & 1U);
		context = mb_luma_context(enc, band, mbx, mby, bx, by);
		h264enc_block(&band->bits, mb->luma[block], count, context, &nonzero);
		enc->nz_y[index * 16U + block] = nonzero;
	}
}

/* Writes the chroma's residual: both DC blocks, then both planes' AC blocks, as the pattern says. */
static void
mb_write_chroma(
	struct h264sw_enc *enc,
	struct h264enc_band *band,
	uint32_t mbx,
	uint32_t mby,
	const struct h264enc_mb *mb)
{
	uint8_t *counts;
	uint32_t index;
	unsigned plane;
	unsigned block;
	uint8_t nonzero;
	int context;

	/* Nothing of the chroma. */
	if ((mb->cbp >> 4) == H264ENC_CHROMA_NONE)
		return;

	/* The DC blocks. */
	for (plane = 0U; plane < 2U; plane++)
		h264enc_block(&band->bits, mb->chroma_dc[plane], 4U, H264SW_NC_CHROMA_DC, &nonzero);

	/* The AC blocks. */
	if ((mb->cbp >> 4) != H264ENC_CHROMA_AC)
		return;

	/* Where the macroblock's counts lie. */
	index = mby * enc->mb_w + mbx;
	for (plane = 0U; plane < 2U; plane++) {
		counts = enc->nz_u;
		if (plane == 1U)
			counts = enc->nz_v;

		/* Each block's AC values, in their context. */
		for (block = 0U; block < 4U; block++) {
			context = mb_chroma_context(enc, band, counts, mbx, mby, block & 1U, block >> 1);
			h264enc_block(&band->bits, mb->chroma[plane][block], 15U, context, &nonzero);
			counts[index * 4U + block] = nonzero;
		}
	}
}

/* Reconstructs the luma; a block without values stays its prediction. */
static void
mb_rebuild_luma(
	struct h264sw_enc *enc,
	uint32_t mbx,
	uint32_t mby,
	int is_idr,
	struct h264enc_mb *mb)
{
	int16_t dc[16];
	int16_t samples[16];
	const uint8_t *counts;
	size_t offset;
	unsigned block;
	unsigned raster;

	/* An intra macroblock's DC values come back from their own block (8.5.10); an inter one has none of its own. */
	memset(dc, 0, sizeof(dc));
	if (is_idr != 0) {
		h264enc_hadamard_inverse(mb->luma_dc, dc);
		h264enc_dequantize_dc(dc, 16U, mb->qp, 0);
	}

	/* Each block over its prediction. */
	counts = &enc->nz_y[(size_t)(mby * enc->mb_w + mbx) * 16U];
	for (block = 0U; block < 16U; block++) {
		offset = mb_luma_offset(enc, mbx, mby, block, &raster);

		/* An inter block without values is the reference as it is, an intra one without them or a DC value is flat. */
		if (counts[block] == 0U && is_idr == 0)
			continue;

		/* A flat block of intra prediction. */
		if (counts[block] == 0U && dc[raster] == 0) {
			mb_fill(enc->ref_y + offset, enc->stride_y, mb->pred_luma);
			continue;
		}

		/* The levels scaled back, with the DC value of an intra block, and transformed over the prediction. */
		h264enc_dequantize(mb->luma[block], mb->qp, is_idr);
		if (is_idr != 0)
			mb->luma[block][0] = dc[raster];

		/* Back over the prediction. */
		h264enc_inverse(mb->luma[block], samples);
		if (is_idr != 0)
			mb_add_flat(enc->ref_y + offset, enc->stride_y, mb->pred_luma, samples);
		else
			mb_add(enc->ref_y + offset, enc->stride_y, samples);
	}
}

/* Reconstructs both chroma planes. */
static void
mb_rebuild_chroma(
	struct h264sw_enc *enc,
	uint32_t mbx,
	uint32_t mby,
	int is_idr,
	struct h264enc_mb *mb)
{
	uint8_t *ref;
	const uint8_t *counts;
	int16_t dc[4];
	int16_t samples[16];
	size_t offset;
	size_t index;
	unsigned plane;
	unsigned block;
	uint32_t qp;

	/* The chroma's quantizer for the macroblock's, and each plane. */
	qp = h264sw_chroma_qp[mb->qp];
	index = (size_t)mby * enc->mb_w + mbx;
	for (plane = 0U; plane < 2U; plane++) {
		ref = enc->ref_u;
		counts = &enc->nz_u[index * 4U];
		if (plane == 1U) {
			ref = enc->ref_v;
			counts = &enc->nz_v[index * 4U];
		}

		/* The DC values come back from their own block (8.5.11). */
		mb_hadamard_chroma(mb->chroma_dc[plane], dc);
		h264enc_dequantize_dc(dc, 4U, qp, 1);

		/* Each block over its prediction. */
		for (block = 0U; block < 4U; block++) {
			offset = mb_chroma_offset(enc, mbx, mby, block);

			/* A block without AC values or a DC value stays its prediction. */
			if (counts[block] == 0U && dc[block] == 0) {
				if (is_idr != 0)
					mb_fill(ref + offset, enc->stride_c, mb->pred_chroma[plane][block]);

				continue;
			}

			/* The AC levels scaled back, with the DC value, and transformed over the prediction. */
			h264enc_dequantize(mb->chroma[plane][block], qp, 1);
			mb->chroma[plane][block][0] = dc[block];
			h264enc_inverse(mb->chroma[plane][block], samples);
			if (is_idr != 0)
				mb_add_flat(ref + offset, enc->stride_c, mb->pred_chroma[plane][block], samples);
			else
				mb_add(ref + offset, enc->stride_c, samples);
		}
	}
}

/* Adds the sum of the absolute differences of two square blocks to sum. */
static uint32_t
mb_sad(
	const uint8_t *cur,
	const uint8_t *ref,
	size_t stride,
	unsigned side,
	uint32_t sum)
{
	unsigned x;
	unsigned y;
	int32_t difference;

	/* Each row, until the sum is past the limit. */
	for (y = 0U; y < side && sum < H264ENC_SKIP_SAD; y++) {
		for (x = 0U; x < side; x++) {
			difference = (int32_t)cur[y * stride + x] - (int32_t)ref[y * stride + x];
			if (difference < 0)
				difference = -difference;

			/* Added to the sum. */
			sum += (uint32_t)difference;
		}
	}

	/* Succeeded: the sum, or one past the limit. */
	return sum;
}

/* The DC prediction of an Intra 16x16 macroblock from the column to its left and the row above (8.3.3.3). */
static uint8_t
mb_dc_luma(
	const struct h264sw_enc *enc,
	const struct h264enc_band *band,
	uint32_t mbx,
	uint32_t mby)
{
	size_t base;
	uint32_t sum;
	unsigned at;
	int have_left;
	int have_above;

	/* The neighbours there are: in the picture, and above in the slice too. */
	have_left = 0;
	if (mbx > 0U)
		have_left = 1;

	/* The one above, inside the slice. */
	have_above = 0;
	if (mby > band->first_row)
		have_above = 1;

	/* Their samples. */
	base = (size_t)mby * 16U * enc->stride_y + (size_t)mbx * 16U;
	sum = 0U;
	if (have_left != 0) {
		for (at = 0U; at < 16U; at++)
			sum += enc->ref_y[base + at * enc->stride_y - 1U];
	}

	/* And the edge above. */
	if (have_above != 0) {
		for (at = 0U; at < 16U; at++)
			sum += enc->ref_y[base - enc->stride_y + at];
	}

	/* The mean of the two edges, or of the one there is. */
	if (have_left != 0 && have_above != 0)
		return (uint8_t)((sum + 16U) >> 5);

	/* One edge alone. */
	if (have_left != 0 || have_above != 0)
		return (uint8_t)((sum + 8U) >> 4);

	/* Succeeded: the middle value with no neighbour. */
	return 128U;
}

/*
 * The DC prediction of one chroma 4x4 block (8.3.4.1 to 8.3.4.3): the blocks
 * on the diagonal take both neighbours, the other two prefer the one above
 * (block 1) or to the left (block 2).
 */
static uint8_t
mb_dc_chroma(
	const struct h264sw_enc *enc,
	const struct h264enc_band *band,
	const uint8_t *plane,
	uint32_t mbx,
	uint32_t mby,
	unsigned block)
{
	size_t offset;
	uint32_t left;
	uint32_t above;
	unsigned at;
	int have_left;
	int have_above;

	/* The samples at the macroblock's left edge and above it, at the block's rows and columns. */
	offset = mb_chroma_offset(enc, mbx, mby, block);
	have_left = 0;
	if (mbx > 0U)
		have_left = 1;

	/* The one above, inside the slice. */
	have_above = 0;
	if (mby > band->first_row)
		have_above = 1;

	/* The sums of the edges there are. */
	left = 0U;
	if (have_left != 0) {
		for (at = 0U; at < 4U; at++)
			left += plane[offset + at * enc->stride_c - (block & 1U) * 4U - 1U];
	}

	/* And the edge above. */
	above = 0U;
	if (have_above != 0) {
		for (at = 0U; at < 4U; at++)
			above += plane[offset - ((block >> 1) * 4U + 1U) * enc->stride_c + at];
	}

	/* The blocks on the diagonal, and those with one neighbour alone. */
	if ((block == 0U ||
	     block == 3U) &&
	    have_left != 0 &&
	    have_above != 0)
		return (uint8_t)((left + above + 4U) >> 3);
	if (block == 1U && have_above != 0)
		return (uint8_t)((above + 2U) >> 2);

	/* The left edge, for the blocks that prefer it. */
	if (have_left != 0)
		return (uint8_t)((left + 2U) >> 2);

	/* Else the one above. */
	if (have_above != 0)
		return (uint8_t)((above + 2U) >> 2);

	/* Succeeded: the middle value with no neighbour. */
	return 128U;
}

/* nC of a luma block (9.2.1), from the blocks to its left and above, in this macroblock or the neighbouring one. */
static int
mb_luma_context(
	const struct h264sw_enc *enc,
	const struct h264enc_band *band,
	uint32_t mbx,
	uint32_t mby,
	uint32_t bx,
	uint32_t by)
{
	uint32_t index;
	int left;
	int above;

	/* The block to the left. */
	index = mby * enc->mb_w + mbx;
	left = -1;
	if (bx > 0U)
		left = enc->nz_y[index * 16U + mb_luma_block(bx - 1U, by)];
	else if (mbx > 0U)
		left = enc->nz_y[(index - 1U) * 16U + mb_luma_block(3U, by)];

	/* The block above. */
	above = -1;
	if (by > 0U)
		above = enc->nz_y[index * 16U + mb_luma_block(bx, by - 1U)];
	else if (mby > band->first_row)
		above = enc->nz_y[(index - enc->mb_w) * 16U + mb_luma_block(bx, 3U)];

	/* Succeeded: the nC of the two. */
	return mb_context(left, above);
}

/* nC of a chroma AC block (9.2.1), as for the luma, in a plane of two blocks by two. */
static int
mb_chroma_context(
	const struct h264sw_enc *enc,
	const struct h264enc_band *band,
	const uint8_t *counts,
	uint32_t mbx,
	uint32_t mby,
	uint32_t bx,
	uint32_t by)
{
	uint32_t index;
	int left;
	int above;

	/* The block to the left. */
	index = mby * enc->mb_w + mbx;
	left = -1;
	if (bx > 0U)
		left = counts[index * 4U + by * 2U];
	else if (mbx > 0U)
		left = counts[(index - 1U) * 4U + by * 2U + 1U];

	/* The block above. */
	above = -1;
	if (by > 0U)
		above = counts[index * 4U + bx];
	else if (mby > band->first_row)
		above = counts[(index - enc->mb_w) * 4U + 2U + bx];

	/* Succeeded: the nC of the two. */
	return mb_context(left, above);
}

/* Combines the counts of the blocks to the left and above, -1 for one outside the picture (9.2.1). */
static int
mb_context(
	int left,
	int above)
{
	/* The mean of both, rounded up. */
	if (left >= 0 && above >= 0)
		return (left + above + 1) >> 1;

	/* The one there is, or nothing. */
	if (left >= 0)
		return left;

	/* The one above alone. */
	if (above >= 0)
		return above;

	/* Succeeded: no neighbour in the picture. */
	return 0;
}

/* The coding order number of the luma block at column bx and row by. */
static uint32_t
mb_luma_block(
	uint32_t bx,
	uint32_t by)
{
	/* Succeeded: the quarter's number, then the block's in it, each row first. */
	return ((by & 2U) << 2) | ((bx & 2U) << 1) | ((by & 1U) << 1) | (bx & 1U);
}

/* The place of a luma block in the plane, and its raster number in its macroblock. */
static size_t
mb_luma_offset(
	const struct h264sw_enc *enc,
	uint32_t mbx,
	uint32_t mby,
	unsigned block,
	unsigned *raster)
{
	uint32_t bx;
	uint32_t by;

	/* The block's column and row in the macroblock. */
	bx = ((block >> 2) & 1U) * 2U + (block & 1U);
	by = (block >> 3) * 2U + ((block >> 1) & 1U);
	*raster = by * 4U + bx;

	/* Succeeded: its first sample. */
	return (size_t)(mby * 16U + by * 4U) * enc->stride_y + mbx * 16U + bx * 4U;
}

/* The place of a chroma block in its plane. */
static size_t
mb_chroma_offset(
	const struct h264sw_enc *enc,
	uint32_t mbx,
	uint32_t mby,
	unsigned block)
{
	/* Succeeded: its first sample, two blocks in a row. */
	return (size_t)(mby * 8U + (block >> 1) * 4U) * enc->stride_c + mbx * 8U + (block & 1U) * 4U;
}

/* The differences of a 4x4 block of the picture from the reference at the same place. */
static void
mb_residual(
	const uint8_t *cur,
	const uint8_t *ref,
	size_t stride,
	int16_t *samples)
{
	unsigned x;
	unsigned y;

	/* Each sample. */
	for (y = 0U; y < 4U; y++) {
		for (x = 0U; x < 4U; x++)
			samples[y * 4U + x] = (int16_t)(cur[y * stride + x] - ref[y * stride + x]);
	}
}

/* The differences of a 4x4 block of the picture from one predicted value. */
static void
mb_residual_flat(
	const uint8_t *cur,
	size_t stride,
	uint8_t value,
	int16_t *samples)
{
	unsigned x;
	unsigned y;

	/* Each sample. */
	for (y = 0U; y < 4U; y++) {
		for (x = 0U; x < 4U; x++)
			samples[y * 4U + x] = (int16_t)(cur[y * stride + x] - value);
	}
}

/* Adds a residual block to the prediction that is in the reference. */
static void
mb_add(
	uint8_t *ref,
	size_t stride,
	const int16_t *samples)
{
	unsigned x;
	unsigned y;

	/* Each sample, clipped. */
	for (y = 0U; y < 4U; y++) {
		for (x = 0U; x < 4U; x++)
			ref[y * stride + x] = mb_clip((int32_t)ref[y * stride + x] + samples[y * 4U + x]);
	}
}

/* Writes a residual block added to one predicted value. */
static void
mb_add_flat(
	uint8_t *ref,
	size_t stride,
	uint8_t value,
	const int16_t *samples)
{
	unsigned x;
	unsigned y;

	/* Each sample, clipped. */
	for (y = 0U; y < 4U; y++) {
		for (x = 0U; x < 4U; x++)
			ref[y * stride + x] = mb_clip((int32_t)value + samples[y * 4U + x]);
	}
}

/* Writes a 4x4 block of one predicted value. */
static void
mb_fill(
	uint8_t *ref,
	size_t stride,
	uint8_t value)
{
	unsigned y;

	/* Each row. */
	for (y = 0U; y < 4U; y++)
		memset(ref + y * stride, value, 4U);
}

/* The 2x2 transform of the four chroma DC values, which is its own inverse but for scale (8.5.11.1). */
static void
mb_hadamard_chroma(
	const int16_t *values,
	int16_t *transformed)
{
	transformed[0] = (int16_t)(values[0] + values[1] + values[2] + values[3]);
	transformed[1] = (int16_t)(values[0] - values[1] + values[2] - values[3]);
	transformed[2] = (int16_t)(values[0] + values[1] - values[2] - values[3]);
	transformed[3] = (int16_t)(values[0] - values[1] - values[2] + values[3]);
}

/* Clips an integer sample to 0 to 255. */
static uint8_t
mb_clip(
	int32_t value)
{
	/* Below and above the range. */
	if (value < 0)
		return 0U;

	/* Above the range. */
	if (value > 255)
		return 255U;

	/* Succeeded: the value is a sample. */
	return (uint8_t)value;
}
