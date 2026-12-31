/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reconstruction of the samples of one macroblock in the software
 * H.264 decoder, from the work its preparation recorded (struct
 * h264sw_mb_job, h264sw-recon-prepare.c): the intra prediction, the inter
 * prediction and the residual, written into the current frame before the
 * deblocking.  It reads only that record, the macroblock's entry and the
 * picture, and cannot fail.
 */

#include "h264sw-recon.h"
#include "h264sw-context.h"
#include "h264sw-dsp.h"
#include "h264sw-interp.h"
#include "h264sw-intra.h"
#include "h264sw-recon-private.h"
#include "h264sw-tables.h"
#include "h264sw-transform.h"

#include <stddef.h>
#include <string.h>

/* The index in struct h264sw_levelscale's scale4x4 of the Intra Y, Intra Cb, Inter Y and Inter Cb lists (Table 7-2); the Cr list follows the Cb one. */
#define RECON_SCALE4_INTRA_Y 0U
#define RECON_SCALE4_INTRA_CB 1U
#define RECON_SCALE4_INTER_Y 3U
#define RECON_SCALE4_INTER_CB 4U

/* The index in struct h264sw_levelscale's scale8x8 of the Intra Y and Inter Y lists (Table 7-2). */
#define RECON_SCALE8_INTRA_Y 0U
#define RECON_SCALE8_INTER_Y 1U

/* The coded bits of the sixteen luma blocks and of the two chroma components. */
#define RECON_CODED_LUMA 0xffffU
#define RECON_CODED_CHROMA ((uint32_t)3U << H264SW_JOB_CHROMA)

/* Forward declarations of the static functions. */
static int recon_floor_div(int value, int divisor);
static int recon_chroma_qp(const struct h264sw_picture_ctx *picture, int qp, unsigned component);
static uint8_t *recon_sample_at(const struct h264sw_frame *frame, unsigned plane, unsigned x, unsigned y);
static void recon_put_block(uint8_t *dst, size_t dst_stride, const uint8_t *src, unsigned size);
static void recon_residual4x4(const struct h264sw_dsp *dsp, int narrow, const int16_t *coeffs, int dc_present, int32_t dc, const int32_t *scale, int qp, uint8_t *dst, size_t stride);
static void recon_residual8x8(const struct h264sw_dsp *dsp, int narrow, const int16_t *coeffs, const int32_t *scale, int qp, uint8_t *dst, size_t stride);
static void recon_samples_pcm(const struct h264sw_picture_ctx *picture, const struct h264sw_mb_job *job);
static void recon_samples_intra4x4(const struct h264sw_dsp *dsp, const struct h264sw_picture_ctx *picture, const struct h264sw_mb_job *job);
static void recon_samples_intra8x8(const struct h264sw_dsp *dsp, const struct h264sw_picture_ctx *picture, const struct h264sw_mb_job *job);
static void recon_samples_intra16x16(const struct h264sw_dsp *dsp, const struct h264sw_picture_ctx *picture, const struct h264sw_mb_job *job);
static void recon_samples_intra_chroma(const struct h264sw_dsp *dsp, const struct h264sw_picture_ctx *picture, const struct h264sw_mb_job *job);
static void recon_samples_chroma_residual(const struct h264sw_dsp *dsp, const struct h264sw_picture_ctx *picture, const struct h264sw_mb_job *job, int intra);
static void recon_samples_luma_residual(const struct h264sw_dsp *dsp, const struct h264sw_picture_ctx *picture, const struct h264sw_mb_job *job);
static void recon_samples_inter(const struct h264sw_dsp *dsp, const struct h264sw_picture_ctx *picture, const struct h264sw_mb_job *job);
static void recon_samples_block(const struct h264sw_dsp *dsp, const struct h264sw_picture_ctx *picture, const struct h264sw_mb_job *job, const struct h264sw_mb *mb, unsigned x, unsigned y, unsigned size);

/*
 * Reconstructs the samples of a prepared macroblock.
 *
 * The specification is the comment of the declaration in
 * h264sw-recon.h.
 */
void
h264sw_recon_samples(
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job)
{
	const struct h264sw_dsp *dsp;

	/* Takes the table of sample operations the decoder was made with, or the fastest one. */
	dsp = picture->dsp;
	if (dsp == NULL)
		dsp = h264sw_dsp_best();

	/* Writes the samples the way the macroblock's kind says. */
	switch (job->kind) {
	case H264SW_MB_I_PCM:
		recon_samples_pcm(picture, job);
		break;
	case H264SW_MB_I_4X4:
		recon_samples_intra4x4(dsp, picture, job);
		recon_samples_intra_chroma(dsp, picture, job);
		break;
	case H264SW_MB_I_8X8:
		recon_samples_intra8x8(dsp, picture, job);
		recon_samples_intra_chroma(dsp, picture, job);
		break;
	case H264SW_MB_I_16X16:
		recon_samples_intra16x16(dsp, picture, job);
		recon_samples_intra_chroma(dsp, picture, job);
		break;
	default:
		/* Every other kind the preparation accepts is an inter kind. */
		recon_samples_inter(dsp, picture, job);
		break;
	}
}

/* Divides rounding toward minus infinity, as a right shift of a negative value would in the clauses; the divisor is positive. */
static int
recon_floor_div(
	int value,
	int divisor)
{
	/* A non-negative value divides exactly as the language does. */
	if (value >= 0)
		return value / divisor;

	/* A negative value rounds down: negate, round up, negate again. */
	return -((-value + divisor - 1) / divisor);
}

/* Gives QP'C of a chroma component from QPY, by qPI of 8-309 to 8-312 and Table 8-15; component is 0 for Cb and 1 for Cr. */
static int
recon_chroma_qp(
	const struct h264sw_picture_ctx *picture,
	int qp,
	unsigned component)
{
	int qpi;

	/* qPI is QPY plus the component's offset, clipped to 0..51 (QpBdOffsetC is 0 for 8 bits). */
	qpi = qp + picture->chroma_qp_offset[component];
	if (qpi < 0)
		qpi = 0;
	if (qpi > RECON_QP_MAX)
		qpi = RECON_QP_MAX;

	/* The table gives QPC for qPI. */
	return (int)h264sw_chroma_qp[qpi];
}

/* Gives the address of the sample (x, y) of a plane of a frame. */
static uint8_t *
recon_sample_at(
	const struct h264sw_frame *frame,
	unsigned plane,
	unsigned x,
	unsigned y)
{
	/* The row starts stride bytes after the one above. */
	return frame->plane[plane] + (size_t)y * frame->stride[plane] + x;
}

/* Copies a size by size block of samples into a plane. */
static void
recon_put_block(
	uint8_t *dst,
	size_t dst_stride,
	const uint8_t *src,
	unsigned size)
{
	unsigned row;

	/* Copies the block row by row; the source rows are size bytes apart. */
	for (row = 0; row < size; row++)
		memcpy(dst + (size_t)row * dst_stride, src + (size_t)row * size, size);
}

/*
 * Adds the residual of one 4x4 block to the samples already in the frame,
 * through the table's entry, or through the C code when the scaling holds
 * a value the table does not take (h264sw-dsp.h).  The arguments are those
 * of the table's residual4x4.
 */
static void
recon_residual4x4(
	const struct h264sw_dsp *dsp,
	int narrow,
	const int16_t *coeffs,
	int dc_present,
	int32_t dc,
	const int32_t *scale,
	int qp,
	uint8_t *dst,
	size_t stride)
{
	/* Takes the table's entry for scale values within the range it takes. */
	if (narrow != 0) {
		dsp->residual4x4(coeffs, dc_present, dc, scale, qp, dst, stride);
		return;
	}

	/* The C code has the wide path for any other value. */
	h264sw_residual4x4_c(coeffs, dc_present, dc, scale, qp, dst, stride);
}

/* Adds the residual of one 8x8 block of 64 levels in scan order, as recon_residual4x4 does for a 4x4 block. */
static void
recon_residual8x8(
	const struct h264sw_dsp *dsp,
	int narrow,
	const int16_t *coeffs,
	const int32_t *scale,
	int qp,
	uint8_t *dst,
	size_t stride)
{
	/* Takes the table's entry for scale values within the range it takes. */
	if (narrow != 0) {
		dsp->residual8x8(coeffs, scale, qp, dst, stride);
		return;
	}

	/* The C code has the wide path for any other value. */
	h264sw_residual8x8_c(coeffs, scale, qp, dst, stride);
}

/* Writes the samples of an I_PCM macroblock from the record (8.3.5). */
static void
recon_samples_pcm(
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job)
{
	const struct h264sw_frame *frame;
	uint8_t *dst;
	unsigned row;
	unsigned plane;
	unsigned size;
	unsigned offset;

	/* Takes the frame; the samples start at the record's first byte. */
	frame = picture->frame;
	offset = 0;

	/* Copies the 256 luma samples, then the 64 samples of Cb and of Cr, each in raster order. */
	for (plane = 0; plane < 3U; plane++) {
		/* The block's side in this plane. */
		size = 16U;
		if (plane != 0U)
			size = 8U;

		/* Copies the rows of the block to the macroblock's place. */
		dst = recon_sample_at(frame, plane, size * job->x, size * job->y);
		for (row = 0; row < size; row++)
			memcpy(dst + (size_t)row * frame->stride[plane], job->u.pcm + offset + (size_t)row * size, size);
		offset += size * size;
	}
}

/* Predicts and reconstructs the sixteen 4x4 blocks of an Intra_4x4 macroblock in luma4x4BlkIdx order (8.3.1.2, 8.5.1). */
static void
recon_samples_intra4x4(
	const struct h264sw_dsp *dsp,
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job)
{
	const struct h264sw_frame *frame;
	struct h264sw_intra_edge edge;
	const int32_t *scale;
	uint8_t pred[16];
	uint8_t *dst;
	unsigned blk;
	unsigned x;
	unsigned y;
	unsigned parts;
	int qp;

	/* Takes the frame, QPY and the scaling of the Intra Y list. */
	frame = picture->frame;
	qp = job->qp;
	scale = picture->levelscale.scale4x4[RECON_SCALE4_INTRA_Y][qp % 6];

	/* Reconstructs each block before the next, because a later block reads the samples of an earlier one as its edge. */
	for (blk = 0; blk < 16U; blk++) {
		/* Gathers the block's edge from the frame and predicts the block; a mode that cannot be used gives 128, counted when the work was prepared. */
		x = 16U * job->x + h264sw_blk4x4_x[blk];
		y = 16U * job->y + h264sw_blk4x4_y[blk];
		parts = h264sw_intra_parts(job->neighbours, 4U, blk);
		h264sw_intra_edge_from(frame, 0U, x, y, 4U, parts, &edge);
		(void)h264sw_intra_pred4x4(job->intra_mode[blk], &edge, pred);

		/* Puts the prediction into the frame. */
		dst = recon_sample_at(frame, 0, x, y);
		recon_put_block(dst, frame->stride[0], pred, 4U);

		/* Adds the residual of a block that has levels. */
		if ((job->coded & ((uint32_t)1U << blk)) != 0U)
			recon_residual4x4(dsp, picture->levelscale.narrow, &job->u.luma[16U * blk], 0, 0, scale, qp, dst, frame->stride[0]);
	}
}

/* Predicts and reconstructs the four 8x8 blocks of an Intra_8x8 macroblock in luma8x8BlkIdx order (8.3.2.2, 8.5.3). */
static void
recon_samples_intra8x8(
	const struct h264sw_dsp *dsp,
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job)
{
	const struct h264sw_frame *frame;
	struct h264sw_intra_edge edge;
	const int32_t *scale;
	uint8_t pred[64];
	uint8_t *dst;
	unsigned blk;
	unsigned x;
	unsigned y;
	unsigned parts;
	int qp;

	/* Takes the frame, QPY and the scaling of the Intra Y 8x8 list. */
	frame = picture->frame;
	qp = job->qp;
	scale = picture->levelscale.scale8x8[RECON_SCALE8_INTRA_Y][qp % 6];

	/* Reconstructs each block before the next, because a later block reads the samples of an earlier one as its edge. */
	for (blk = 0; blk < 4U; blk++) {
		/* Gathers the block's edge from the frame and predicts the block; a mode that cannot be used gives 128, counted when the work was prepared. */
		x = 16U * job->x + 8U * (blk % 2U);
		y = 16U * job->y + 8U * (blk / 2U);
		parts = h264sw_intra_parts(job->neighbours, 8U, blk);
		h264sw_intra_edge_from(frame, 0U, x, y, 8U, parts, &edge);
		(void)h264sw_intra_pred8x8(job->intra_mode[4U * blk], &edge, pred);

		/* Puts the prediction into the frame. */
		dst = recon_sample_at(frame, 0, x, y);
		recon_put_block(dst, frame->stride[0], pred, 8U);

		/* Adds the residual of a block that has levels. */
		if ((job->coded & ((uint32_t)1U << blk)) != 0U)
			recon_residual8x8(dsp, picture->levelscale.narrow, &job->u.luma[64U * blk], scale, qp, dst, frame->stride[0]);
	}
}

/* Predicts the whole luma block of an Intra_16x16 macroblock and adds its DC and AC residual (8.3.3, 8.5.2). */
static void
recon_samples_intra16x16(
	const struct h264sw_dsp *dsp,
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job)
{
	const struct h264sw_frame *frame;
	struct h264sw_intra_edge edge;
	const int32_t *scale;
	const int16_t *ac;
	int32_t dc[16];
	uint8_t pred[256];
	uint8_t *origin;
	uint8_t *dst;
	unsigned blk;
	unsigned block_x;
	unsigned block_y;
	unsigned index;
	unsigned parts;
	int32_t block_dc;
	int qp;

	/* Gathers the macroblock's edge from the frame and predicts the whole block; a mode that cannot be used gives 128, counted when the work was prepared. */
	frame = picture->frame;
	parts = h264sw_intra_parts(job->neighbours, 16U, 0U);
	h264sw_intra_edge_from(frame, 0U, 16U * job->x, 16U * job->y, 16U, parts, &edge);
	(void)h264sw_intra_pred16x16(job->intra16x16_mode, &edge, pred);

	/* Puts the prediction into the frame. */
	origin = recon_sample_at(frame, 0, 16U * job->x, 16U * job->y);
	recon_put_block(origin, frame->stride[0], pred, 16U);

	/* A macroblock without a DC or an AC level has no residual. */
	if ((job->coded & (RECON_CODED_LUMA | ((uint32_t)1U << H264SW_JOB_LUMA_DC))) == 0U)
		return;

	/* Takes QPY and the scaling of the Intra Y list. */
	qp = job->qp;
	scale = picture->levelscale.scale4x4[RECON_SCALE4_INTRA_Y][qp % 6];

	/* Places the DC levels in a 4x4 matrix (8.5.6) and transforms and scales them (8.5.10); without levels the DC is zero. */
	for (index = 0; index < 16U; index++)
		dc[index] = 0;
	if ((job->coded & ((uint32_t)1U << H264SW_JOB_LUMA_DC)) != 0U) {
		/* Puts the level at each scan position at the raster position of that position. */
		for (index = 0; index < 16U; index++)
			dc[h264sw_zigzag4x4[index]] = job->luma_dc[index];
		h264sw_luma_dc(dc, scale[0], qp);
	}

	/* Adds each block's residual: the DC from the matrix at the block's row and column, and the AC levels the block carries (8.5.2). */
	for (blk = 0; blk < 16U; blk++) {
		block_x = h264sw_blk4x4_x[blk];
		block_y = h264sw_blk4x4_y[blk];
		block_dc = dc[4U * (block_y / 4U) + block_x / 4U];
		ac = NULL;
		if ((job->coded & ((uint32_t)1U << blk)) != 0U)
			ac = &job->u.luma[16U * blk];

		/* A block with neither AC levels nor a DC has a residual of zero. */
		if (ac == NULL) {
			if (block_dc == 0)
				continue;
		}
		dst = origin + (size_t)block_y * frame->stride[0] + block_x;
		recon_residual4x4(dsp, picture->levelscale.narrow, ac, 1, block_dc, scale, qp, dst, frame->stride[0]);
	}
}

/* Predicts the Cb and Cr blocks of an intra macroblock with intra_chroma_pred_mode (8.3.4) and adds their residual (8.5.4). */
static void
recon_samples_intra_chroma(
	const struct h264sw_dsp *dsp,
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job)
{
	const struct h264sw_frame *frame;
	struct h264sw_intra_edge edge;
	uint8_t pred[64];
	uint8_t *dst;
	unsigned plane;
	unsigned parts;

	/* Takes the frame and the parts of the edge, which are those of the whole macroblock. */
	frame = picture->frame;
	parts = h264sw_intra_parts(job->neighbours, 16U, 0U);

	/* Predicts each chroma component from its own edge. */
	for (plane = 1; plane < 3U; plane++) {
		/* Gathers the component's edge and predicts the 8x8 block; a mode that cannot be used gives 128, counted when the work was prepared. */
		h264sw_intra_edge_from(frame, plane, 8U * job->x, 8U * job->y, 8U, parts, &edge);
		(void)h264sw_intra_pred_chroma(job->chroma_pred_mode, &edge, pred);

		/* Puts the prediction into the frame. */
		dst = recon_sample_at(frame, plane, 8U * job->x, 8U * job->y);
		recon_put_block(dst, frame->stride[plane], pred, 8U);
	}

	/* Adds the DC and AC residual of both components when either has levels. */
	if ((job->coded & RECON_CODED_CHROMA) != 0U)
		recon_samples_chroma_residual(dsp, picture, job, 1);
}

/* Adds the chroma residual of both components to the prediction already in the frame (8.5.4, 8.5.8, 8.5.11). */
static void
recon_samples_chroma_residual(
	const struct h264sw_dsp *dsp,
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job,
	int intra)
{
	const struct h264sw_frame *frame;
	const int32_t *scale;
	const int16_t *ac;
	int32_t dc[4];
	uint8_t *origin;
	uint8_t *dst;
	size_t stride;
	unsigned component;
	unsigned blk;
	unsigned list;
	unsigned index;
	unsigned bit;
	int qp;

	/* Takes the frame. */
	frame = picture->frame;

	/* Each component has its own quantization parameter, scaling list and DC block. */
	for (component = 0; component < 2U; component++) {
		/* A component whose levels are all zero adds nothing to the prediction. */
		if ((job->coded & ((uint32_t)1U << (H264SW_JOB_CHROMA + component))) == 0U)
			continue;

		/* Finds QP'C (8.5.8) and the scaling of the component's list: Intra or Inter, Cb then Cr. */
		qp = recon_chroma_qp(picture, job->qp, component);
		list = RECON_SCALE4_INTER_CB + component;
		if (intra != 0)
			list = RECON_SCALE4_INTRA_CB + component;
		scale = picture->levelscale.scale4x4[list][qp % 6];

		/* Transforms and scales the four DC levels, a 2x2 matrix in raster order (8.5.11). */
		for (index = 0; index < 4U; index++)
			dc[index] = job->chroma_dc[component][index];
		h264sw_chroma_dc(dc, scale[0], qp);

		/* Adds each 4x4 block's residual: the DC of the same index and the AC levels the block carries (8.5.4). */
		stride = frame->stride[1U + component];
		origin = recon_sample_at(frame, 1U + component, 8U * job->x, 8U * job->y);

		/* Visits the four 4x4 blocks of the component. */
		for (blk = 0; blk < 4U; blk++) {
			ac = NULL;
			bit = H264SW_JOB_CHROMA_AC + 4U * component + blk;
			if ((job->coded & ((uint32_t)1U << bit)) != 0U)
				ac = job->chroma_ac[component][blk];

			/* A block with neither AC levels nor a DC has a residual of zero. */
			if (ac == NULL) {
				if (dc[blk] == 0)
					continue;
			}
			dst = origin + (size_t)(4U * (blk / 2U)) * stride + 4U * (blk % 2U);
			recon_residual4x4(dsp, picture->levelscale.narrow, ac, 1, dc[blk], scale, qp, dst, stride);
		}
	}
}

/* Adds the luma residual of an inter macroblock to its prediction, with 4x4 or 8x8 transform blocks (8.5.1, 8.5.3). */
static void
recon_samples_luma_residual(
	const struct h264sw_dsp *dsp,
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job)
{
	const struct h264sw_frame *frame;
	const int32_t *scale;
	uint8_t *dst;
	unsigned blk;
	int qp;

	/* Takes the frame and QPY. */
	frame = picture->frame;
	qp = job->qp;

	/* An 8x8 transform has one block of 64 levels per quadrant. */
	if (job->transform_8x8 != 0) {
		scale = picture->levelscale.scale8x8[RECON_SCALE8_INTER_Y][qp % 6];

		/* Adds the residual of each quadrant that has levels. */
		for (blk = 0; blk < 4U; blk++) {
			if ((job->coded & ((uint32_t)1U << blk)) == 0U)
				continue;
			dst = recon_sample_at(frame, 0, 16U * job->x + 8U * (blk % 2U), 16U * job->y + 8U * (blk / 2U));
			recon_residual8x8(dsp, picture->levelscale.narrow, &job->u.luma[64U * blk], scale, qp, dst, frame->stride[0]);
		}

		/* Succeeded: the 8x8 blocks are added. */
		return;
	}

	/* A 4x4 transform has one block of 16 levels per 4x4 block. */
	scale = picture->levelscale.scale4x4[RECON_SCALE4_INTER_Y][qp % 6];

	/* Adds the residual of each block that has levels. */
	for (blk = 0; blk < 16U; blk++) {
		if ((job->coded & ((uint32_t)1U << blk)) == 0U)
			continue;
		dst = recon_sample_at(frame, 0, 16U * job->x + h264sw_blk4x4_x[blk], 16U * job->y + h264sw_blk4x4_y[blk]);
		recon_residual4x4(dsp, picture->levelscale.narrow, &job->u.luma[16U * blk], 0, 0, scale, qp, dst, frame->stride[0]);
	}
}

/* Reconstructs an inter macroblock: the prediction of each block the work was cut in, then the residual (8.4.2, 8.5). */
static void
recon_samples_inter(
	const struct h264sw_dsp *dsp,
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job)
{
	const struct h264sw_mb *mb;
	unsigned quadrant;
	unsigned part;
	unsigned x;
	unsigned y;

	/* Takes the entry whose motion vectors the prediction reads. */
	mb = job->mb;

	/* A macroblock that moves as one is predicted as one 16x16 block. */
	if ((job->layout & H264SW_JOB_WHOLE) != 0U) {
		recon_samples_block(dsp, picture, job, mb, 0U, 0U, 16U);
	} else {
		/* Otherwise each quadrant that moves as one is predicted as one block, and the others block by block. */
		for (quadrant = 0; quadrant < 4U; quadrant++) {
			x = 8U * (quadrant % 2U);
			y = 8U * (quadrant / 2U);
			if ((job->layout & (1U << quadrant)) != 0U) {
				recon_samples_block(dsp, picture, job, mb, x, y, 8U);
				continue;
			}

			/* Predicts the quadrant block by block when its blocks move differently. */
			for (part = 0; part < 4U; part++)
				recon_samples_block(dsp, picture, job, mb, x + 4U * (part % 2U), y + 4U * (part / 2U), 4U);
		}
	}

	/* Skips both residual stages when no block has a non-zero coefficient. */
	if (job->coded == 0U)
		return;

	/* Adds the luma residual when any luma block has levels. */
	if ((job->coded & RECON_CODED_LUMA) != 0U)
		recon_samples_luma_residual(dsp, picture, job);

	/* Adds the chroma residual when either chroma component has levels. */
	if ((job->coded & RECON_CODED_CHROMA) != 0U)
		recon_samples_chroma_residual(dsp, picture, job, 0);
}

/*
 * Predicts one square block of an inter macroblock from its reference frames (8.4.2.1 to 8.4.2.3).
 *
 * (x, y) is the block's upper-left luma sample inside the macroblock
 * and size its width and height (16, 8 or 4).  The block's frames and
 * weight factors come from the quadrant it lies in and its vectors from
 * its first 4x4 block.  A block predicted from one list without weights
 * is interpolated straight into the frame (the default prediction of one
 * list is the list's samples, 8-271 and 8-272); otherwise each list's
 * samples are interpolated apart and weighted into the frame.
 */
static void
recon_samples_block(
	const struct h264sw_dsp *dsp,
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb_job *job,
	const struct h264sw_mb *mb,
	unsigned x,
	unsigned y,
	unsigned size)
{
	const struct h264sw_motion *motion;
	const struct h264sw_frame *frame;
	const struct h264sw_frame *ref;
	const struct h264sw_weight_factors *factors;
	uint8_t luma[2][256];
	uint8_t chroma[2][2][64];
	const uint8_t *prediction[2];
	uint8_t *dst[3];
	uint8_t *out;
	size_t out_stride;
	unsigned quadrant;
	unsigned blk;
	unsigned list;
	unsigned component;
	unsigned chroma_size;
	int direct[3];
	int single;
	int mv_x;
	int mv_y;
	int whole_x;
	int whole_y;
	int plane_x;
	int plane_y;

	/* Takes the frame, the macroblock's motion, the block's quadrant and first 4x4 block, and the chroma block size. */
	frame = picture->frame;
	motion = mb->motion;
	quadrant = 2U * (y / 8U) + x / 8U;
	blk = h264sw_blk4x4_at(x, y);
	chroma_size = size / 2U;

	/* Finds where the block's samples go in each plane. */
	dst[0] = recon_sample_at(frame, 0, 16U * job->x + x, 16U * job->y + y);
	dst[1] = recon_sample_at(frame, 1, 8U * job->x + x / 2U, 8U * job->y + y / 2U);
	dst[2] = recon_sample_at(frame, 2, 8U * job->x + x / 2U, 8U * job->y + y / 2U);

	/* Finds out whether the block is predicted from one list only. */
	single = 0;
	if (job->ref[quadrant][0] == NULL)
		single = 1;
	if (job->ref[quadrant][1] == NULL)
		single = 1;

	/* A block predicted from one list goes straight into the frame in each plane whose factors are the default ones. */
	for (component = 0; component < 3U; component++) {
		direct[component] = 0;
		if (single == 0)
			continue;
		if (job->weights[quadrant][component].weighted == 0)
			direct[component] = 1;
	}

	/* Predicts the block from each list it uses: luma at quarter samples, Cb and Cr at eighth samples. */
	prediction[0] = NULL;
	prediction[1] = NULL;
	for (list = 0; list < 2U; list++) {
		ref = job->ref[quadrant][list];
		if (ref == NULL)
			continue;

		/* Splits the luma vector into its whole-sample part and its quarter-sample fraction, rounding down (8-223 to 8-226). */
		mv_x = motion->mv[list][blk][0];
		mv_y = motion->mv[list][blk][1];
		whole_x = recon_floor_div(mv_x, 4);
		whole_y = recon_floor_div(mv_y, 4);
		plane_x = (int)(16U * job->x + x) + whole_x;
		plane_y = (int)(16U * job->y + y) + whole_y;

		/* Interpolates the luma into the frame or into the list's buffer. */
		out = luma[list];
		out_stride = size;
		if (direct[0] != 0) {
			out = dst[0];
			out_stride = frame->stride[0];
		}
		h264sw_interp_luma_with(dsp, ref->plane[0], ref->stride[0], ref->width, ref->height, plane_x, plane_y, (unsigned)(mv_x - 4 * whole_x), (unsigned)(mv_y - 4 * whole_y), size, size, out, out_stride);
		prediction[list] = luma[list];

		/* The chroma vector of a frame is the luma vector in eighth chroma samples (8.4.1.4); splits it likewise (8-227 to 8-230). */
		whole_x = recon_floor_div(mv_x, 8);
		whole_y = recon_floor_div(mv_y, 8);
		plane_x = (int)(8U * job->x + x / 2U) + whole_x;
		plane_y = (int)(8U * job->y + y / 2U) + whole_y;

		/* Interpolates Cb, then Cr. */
		for (component = 0; component < 2U; component++) {
			/* Interpolates the component into the frame or into the list's buffer. */
			out = chroma[list][component];
			out_stride = chroma_size;
			if (direct[1U + component] != 0) {
				out = dst[1U + component];
				out_stride = frame->stride[1U + component];
			}
			h264sw_interp_chroma_with(dsp, ref->plane[1U + component], ref->stride[1U + component], ref->width / 2U, ref->height / 2U, plane_x, plane_y, (unsigned)(mv_x - 8 * whole_x), (unsigned)(mv_y - 8 * whole_y), chroma_size, chroma_size, out, out_stride);
		}
	}

	/* Weights the luma predictions into the frame (8.4.2.3), unless they went there already. */
	if (direct[0] == 0) {
		factors = &job->weights[quadrant][0];
		h264sw_weights_apply_with(dsp, factors, prediction[0], prediction[1], size, size, size, dst[0], frame->stride[0]);
	}

	/* Weights the Cb and Cr predictions likewise with the chroma factors. */
	for (component = 0; component < 2U; component++) {
		if (direct[1U + component] != 0)
			continue;
		factors = &job->weights[quadrant][1U + component];
		prediction[0] = NULL;
		prediction[1] = NULL;
		if (job->ref[quadrant][0] != NULL)
			prediction[0] = chroma[0][component];
		if (job->ref[quadrant][1] != NULL)
			prediction[1] = chroma[1][component];
		h264sw_weights_apply_with(dsp, factors, prediction[0], prediction[1], chroma_size, chroma_size, chroma_size, dst[1U + component], frame->stride[1U + component]);
	}
}
