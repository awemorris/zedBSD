/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The preparation of the reconstruction of a macroblock in the software
 * H.264 decoder: the derivation of its motion and modes with the slice
 * context into its struct h264sw_mb entry, the checks of the frame and of
 * the references, and the record of its work (struct h264sw_mb_job) that
 * the reconstruction of its samples reads (h264sw-recon-samples.c).
 */

#include "h264sw-recon.h"
#include "h264sw-context.h"
#include "h264sw-intra.h"
#include "h264sw-mvpred.h"
#include "h264sw-recon-private.h"
#include "h264sw-tables.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* The decoded_4x4 value of a macroblock whose sixteen 4x4 blocks all have their motion. */
#define RECON_DECODED_ALL 0xffffU

/* The nonzero value of a macroblock whose sixteen luma 4x4 blocks all count as having coefficients. */
#define RECON_NONZERO_ALL 0xffffU

/* The largest value a mode keeps in a byte of the work record; a larger one stays one the predictors refuse. */
#define RECON_MODE_MAX 0xffU

/* The smallest and the largest value of an int16_t, and the number of values between them: a sum is wrapped into this range. */
#define RECON_VECTOR_MIN (-32768)
#define RECON_VECTOR_MAX 32767
#define RECON_VECTOR_SPAN 65536

/* Forward declarations of the static functions. */
static int recon_check(const struct h264sw_slice_ctx *ctx);
static int recon_wrap_vector(int value);
static int recon_qp(const struct h264sw_mb *mb);
static int recon_has_level(const int32_t *levels, unsigned count);
static int recon_uses_list(unsigned pred, unsigned list);
static void recon_store4x4(const int32_t *levels, int16_t *out);
static void recon_store8x8(const int32_t *levels, int16_t *out);
static int recon_prepare_pcm(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static int recon_prepare_intra(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static void recon_prepare_intra4x4(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static void recon_prepare_intra8x8(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static void recon_prepare_intra16x16(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static void recon_prepare_luma4x4(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static void recon_prepare_luma8x8(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static void recon_prepare_chroma(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static int recon_prepare_inter(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static int recon_prepare_refs(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job);
static int recon_prepare_quadrant(struct h264sw_slice_ctx *ctx, struct h264sw_mb_job *job, unsigned quadrant, unsigned blocks);
static int recon_check_ref(struct h264sw_slice_ctx *ctx, unsigned list, int ref_idx);
static int recon_motion(struct h264sw_slice_ctx *ctx);
static int recon_motion_pskip(struct h264sw_slice_ctx *ctx);
static int recon_motion_direct(struct h264sw_slice_ctx *ctx);
static int recon_motion_parts(struct h264sw_slice_ctx *ctx);
static int recon_motion_sub(struct h264sw_slice_ctx *ctx);
static int recon_partition(struct h264sw_slice_ctx *ctx, unsigned pred, unsigned part, unsigned sub, unsigned x, unsigned y, unsigned width, unsigned height);
static int recon_vector(struct h264sw_slice_ctx *ctx, unsigned list, int ref_idx, const int16_t *mvd, unsigned x, unsigned y, unsigned width, unsigned height);
static void recon_mark_decoded(struct h264sw_slice_ctx *ctx, unsigned x, unsigned y, unsigned width, unsigned height);
static int recon_uniform(const struct h264sw_mb *mb, unsigned x, unsigned y, unsigned size);

/*
 * Prepares the reconstruction of the current macroblock.
 *
 * The specification is the comment of the declaration in
 * h264sw-recon.h.
 */
int
h264sw_recon_prepare(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	const struct h264sw_mb *mb;
	unsigned kind;
	unsigned mode;
	unsigned concealed_before;
	int error;

	/* Refuses a context that has no picture, frame or macroblock to work on, and a missing record. */
	error = recon_check(ctx);
	if (error != 0)
		return error;
	if (job == NULL)
		return EINVAL;

	/* Remembers how many macroblocks were concealed, so that this one adds at most one however many of its steps fall back. */
	concealed_before = ctx->concealed;

	/* Starts the record with no coded block, no intra neighbour and no inter layout. */
	job->coded = 0;
	job->neighbours = 0;
	job->layout = 0;

	/* Prepares the macroblock the way its kind says. */
	kind = ctx->syntax.type.kind;
	switch (kind) {
	case H264SW_MB_I_PCM:
		error = recon_prepare_pcm(ctx, job);
		break;
	case H264SW_MB_I_4X4:
	case H264SW_MB_I_8X8:
	case H264SW_MB_I_16X16:
		error = recon_prepare_intra(ctx, job);
		break;
	case H264SW_MB_P_SKIP:
	case H264SW_MB_P:
	case H264SW_MB_P_8X8:
	case H264SW_MB_P_8X8REF0:
	case H264SW_MB_B_SKIP:
	case H264SW_MB_B_DIRECT:
	case H264SW_MB_B:
	case H264SW_MB_B_8X8:
		error = recon_prepare_inter(ctx, job);
		break;
	default:
		/* I_NxN is resolved by the parser, so any other kind is a broken context. */
		error = EINVAL;
		break;
	}

	/* Reports a macroblock that cannot be built at all. */
	if (error != 0)
		return error;

	/* Counts the macroblock once if any of its steps used a stand-in. */
	if (ctx->concealed > concealed_before)
		ctx->concealed = concealed_before + 1U;

	/* Records where the macroblock is and what its samples are made with. */
	mb = ctx->n.current;
	job->mb = mb;
	job->addr = ctx->n.addr;
	job->x = ctx->n.x;
	job->y = ctx->n.y;
	job->kind = (uint8_t)kind;
	job->qp = (uint8_t)recon_qp(mb);
	job->transform_8x8 = mb->transform_8x8;
	job->chroma_pred_mode = mb->chroma_pred_mode;

	/* Records the Intra_16x16 mode; a value too large for the byte stays one its predictor refuses. */
	mode = ctx->syntax.type.intra16x16_mode;
	if (mode > RECON_MODE_MAX)
		mode = RECON_MODE_MAX;
	job->intra16x16_mode = (uint8_t)mode;

	/* Succeeded: the work is recorded. */
	return 0;
}

/* Checks that the context holds a current macroblock inside a frame that has room for it. */
static int
recon_check(
	const struct h264sw_slice_ctx *ctx)
{
	const struct h264sw_picture_ctx *picture;
	const struct h264sw_frame *frame;
	unsigned plane;
	unsigned right;
	unsigned bottom;

	/* Refuses a missing context, picture or current macroblock entry. */
	if (ctx == NULL)
		return EINVAL;
	if (ctx->picture == NULL)
		return EINVAL;
	if (ctx->n.current == NULL)
		return EINVAL;

	/* Refuses a missing frame or a macroblock outside the picture. */
	picture = ctx->picture;
	frame = picture->frame;
	if (frame == NULL)
		return EINVAL;
	if (ctx->n.x >= picture->width_mbs)
		return EINVAL;
	if (ctx->n.y >= picture->height_mbs)
		return EINVAL;

	/* Refuses a frame that is smaller than the macroblock's last sample. */
	right = 16U * (ctx->n.x + 1U);
	bottom = 16U * (ctx->n.y + 1U);
	if (right > frame->width)
		return EINVAL;
	if (bottom > frame->height)
		return EINVAL;

	/* Refuses a frame whose planes are missing. */
	for (plane = 0; plane < 3U; plane++) {
		if (frame->plane[plane] == NULL)
			return EINVAL;
	}

	/* Refuses a frame whose rows overlap. */
	if (frame->stride[0] < frame->width)
		return EINVAL;
	if (frame->stride[1] < frame->width / 2U)
		return EINVAL;
	if (frame->stride[2] < frame->width / 2U)
		return EINVAL;

	/* Succeeded: the macroblock can be written. */
	return 0;
}

/* Wraps a sum of a prediction and a difference, which lies within one span of the range, into -32768..32767 by arithmetic. */
static int
recon_wrap_vector(
	int value)
{
	/* A sum below the range comes back up by one span. */
	if (value < RECON_VECTOR_MIN)
		value += RECON_VECTOR_SPAN;

	/* A sum above the range comes back down by one span. */
	if (value > RECON_VECTOR_MAX)
		value -= RECON_VECTOR_SPAN;

	/* The wrapped sum fits an int16_t. */
	return value;
}

/* Gives QPY of the macroblock, held within 0..51 so that the scaling and the tables are indexed safely. */
static int
recon_qp(
	const struct h264sw_mb *mb)
{
	int qp;

	/* The entry keeps QPY in a byte; a broken value is brought to the largest QPY. */
	qp = (int)mb->qp;
	if (qp > RECON_QP_MAX)
		qp = RECON_QP_MAX;

	/* The quantization parameter of the luma blocks. */
	return qp;
}

/* Tells whether any of count levels is not zero. */
static int
recon_has_level(
	const int32_t *levels,
	unsigned count)
{
	uint32_t bits;
	unsigned index;

	/* Gathers the bits of every level, without a branch per level; most blocks are all zero. */
	bits = 0;

	/* Visits each level once. */
	for (index = 0; index < count; index++)
		bits = bits | (uint32_t)levels[index];

	/* A level that is not zero left a bit. */
	if (bits != 0U)
		return 1;

	/* Every level is zero. */
	return 0;
}

/* Tells whether a partition's prediction mode uses a reference list. */
static int
recon_uses_list(
	unsigned pred,
	unsigned list)
{
	/* Bi-prediction uses both lists. */
	if (pred == H264SW_PRED_BI)
		return 1;

	/* List 0 prediction uses list 0 only. */
	if (pred == H264SW_PRED_L0 && list == 0U)
		return 1;

	/* List 1 prediction uses list 1 only. */
	if (pred == H264SW_PRED_L1 && list == 1U)
		return 1;

	/* Direct prediction and no prediction have nothing to derive here. */
	return 0;
}

/* Narrows a 4x4 block's 16 levels into the record, in scan order; the parser kept each within int16_t. */
static void
recon_store4x4(
	const int32_t *levels,
	int16_t *out)
{
	unsigned index;

	/* Copies each level into its 16 bits. */
	for (index = 0; index < 16U; index++)
		out[index] = (int16_t)levels[index];
}

/* Narrows an 8x8 block's 64 levels into the record, in scan order; the parser kept each within int16_t. */
static void
recon_store8x8(
	const int32_t *levels,
	int16_t *out)
{
	unsigned index;

	/* Copies each level into its 16 bits. */
	for (index = 0; index < 64U; index++)
		out[index] = (int16_t)levels[index];
}

/* Prepares an I_PCM macroblock: its samples go into the record (8.3.5). */
static int
recon_prepare_pcm(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	struct h264sw_mb *mb;

	/* Keeps the 384 samples the parser read: 256 luma, then 64 Cb and 64 Cr, each in raster order. */
	memcpy(job->u.pcm, ctx->syntax.pcm, sizeof(job->u.pcm));

	/* Records the motion of an intra macroblock, and that every block counts as having coefficients for the deblocking filter. */
	mb = ctx->n.current;
	mb->motion.intra = 1;
	mb->nonzero = (uint16_t)RECON_NONZERO_ALL;

	/* Succeeded: the samples are recorded. */
	return 0;
}

/* Prepares an Intra_4x4, Intra_8x8 or Intra_16x16 macroblock: its modes, its levels and the neighbours its prediction reads (8.3, 8.5). */
static int
recon_prepare_intra(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	struct h264sw_mb *mb;
	unsigned parts;
	int usable;

	/* An intra macroblock uses no reference list. */
	mb = ctx->n.current;
	mb->motion.intra = 1;

	/* Finds the neighbouring macroblocks the prediction may read. */
	job->neighbours = (uint8_t)h264sw_intra_neighbours(ctx);

	/* Derives the luma modes and records the luma levels by the macroblock's intra kind. */
	if (ctx->syntax.type.kind == H264SW_MB_I_4X4) {
		recon_prepare_intra4x4(ctx, job);
		recon_prepare_luma4x4(ctx, job);
	} else if (ctx->syntax.type.kind == H264SW_MB_I_8X8) {
		recon_prepare_intra8x8(ctx, job);
		recon_prepare_luma8x8(ctx, job);
	} else {
		recon_prepare_intra16x16(ctx, job);
		recon_prepare_luma4x4(ctx, job);
	}

	/* A chroma mode whose samples are not available gives a flat prediction; the stream is broken. */
	parts = h264sw_intra_parts(job->neighbours, 16U, 0U);
	usable = h264sw_intra_usable(H264SW_INTRA_CHROMA, mb->chroma_pred_mode, parts);
	if (usable == 0)
		ctx->concealed++;

	/* Records the chroma levels. */
	recon_prepare_chroma(ctx, job);

	/* Succeeded: the macroblock's work is recorded. */
	return 0;
}

/* Derives the modes of the sixteen 4x4 blocks of an Intra_4x4 macroblock in luma4x4BlkIdx order (8.3.1.1). */
static void
recon_prepare_intra4x4(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	struct h264sw_mb *mb;
	const struct h264sw_mb_syntax *syntax;
	unsigned blk;
	unsigned mode;
	unsigned parts;
	int usable;

	/* Takes the entry being written and the syntax. */
	mb = ctx->n.current;
	syntax = &ctx->syntax;

	/* Derives each block's mode before the next, which reads it as a neighbour. */
	for (blk = 0; blk < 16U; blk++) {
		/* Derives the block's mode and keeps it for the blocks and macroblocks after it, and for the samples. */
		mode = h264sw_intra4x4_mode(ctx, blk, syntax->prev_intra_flag[blk], syntax->rem_intra_mode[blk]);
		mb->intra4x4_mode[blk] = (uint8_t)mode;
		job->intra_mode[blk] = (uint8_t)mode;

		/* A mode whose samples are not available gives a flat prediction; the stream is broken. */
		parts = h264sw_intra_parts(job->neighbours, 4U, blk);
		usable = h264sw_intra_usable(H264SW_INTRA_NXN, mode, parts);
		if (usable == 0)
			ctx->concealed++;
	}
}

/* Derives the modes of the four 8x8 blocks of an Intra_8x8 macroblock in luma8x8BlkIdx order (8.3.2.1). */
static void
recon_prepare_intra8x8(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	struct h264sw_mb *mb;
	const struct h264sw_mb_syntax *syntax;
	unsigned blk;
	unsigned part;
	unsigned mode;
	unsigned parts;
	int usable;

	/* Takes the entry being written and the syntax. */
	mb = ctx->n.current;
	syntax = &ctx->syntax;

	/* Derives each block's mode before the next, which reads it as a neighbour. */
	for (blk = 0; blk < 4U; blk++) {
		/* Derives the block's mode and keeps it in each of the block's four 4x4 entries. */
		mode = h264sw_intra8x8_mode(ctx, blk, syntax->prev_intra_flag[blk], syntax->rem_intra_mode[blk]);

		/* Writes the mode into the four 4x4 entries of the block. */
		for (part = 0; part < 4U; part++) {
			mb->intra4x4_mode[4U * blk + part] = (uint8_t)mode;
			job->intra_mode[4U * blk + part] = (uint8_t)mode;
		}

		/* A mode whose samples are not available gives a flat prediction; the stream is broken. */
		parts = h264sw_intra_parts(job->neighbours, 8U, blk);
		usable = h264sw_intra_usable(H264SW_INTRA_NXN, mode, parts);
		if (usable == 0)
			ctx->concealed++;
	}
}

/* Checks the mode of an Intra_16x16 macroblock and records its DC levels (8.3.3, 8.5.2). */
static void
recon_prepare_intra16x16(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	struct h264sw_mb *mb;
	const struct h264sw_mb_syntax *syntax;
	unsigned parts;
	int usable;
	int has_dc;

	/* Takes the entry being written and the syntax. */
	mb = ctx->n.current;
	syntax = &ctx->syntax;

	/* A mode whose samples are not available gives a flat prediction; the stream is broken. */
	parts = h264sw_intra_parts(job->neighbours, 16U, 0U);
	usable = h264sw_intra_usable(H264SW_INTRA_16X16, syntax->type.intra16x16_mode, parts);
	if (usable == 0)
		ctx->concealed++;

	/* A DC level that is not zero counts for every block's boundary strength; the levels go into the record. */
	has_dc = recon_has_level(syntax->luma_dc, 16U);
	if (has_dc != 0) {
		mb->nonzero = (uint16_t)RECON_NONZERO_ALL;
		recon_store4x4(syntax->luma_dc, job->luma_dc);
		job->coded = job->coded | ((uint32_t)1U << H264SW_JOB_LUMA_DC);
	}
}

/* Records the levels of each luma 4x4 block that has one, and notes the block as having coefficients (8.5.1, 8.5.2, 8.7.2.1). */
static void
recon_prepare_luma4x4(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	struct h264sw_mb *mb;
	const struct h264sw_mb_syntax *syntax;
	unsigned blk;
	int has_level;

	/* Takes the entry being written and the syntax. */
	mb = ctx->n.current;
	syntax = &ctx->syntax;

	/* Visits the sixteen blocks; a block without a level adds nothing. */
	for (blk = 0; blk < 16U; blk++) {
		has_level = recon_has_level(syntax->luma[blk], 16U);
		if (has_level == 0)
			continue;
		recon_store4x4(syntax->luma[blk], &job->u.luma[16U * blk]);
		job->coded = job->coded | ((uint32_t)1U << blk);
		mb->nonzero = (uint16_t)(mb->nonzero | (1U << blk));
	}
}

/* Records the levels of each luma 8x8 block that has one, and notes its four 4x4 blocks as having coefficients (8.5.3, 8.7.2.1). */
static void
recon_prepare_luma8x8(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	struct h264sw_mb *mb;
	const struct h264sw_mb_syntax *syntax;
	unsigned blk;
	int has_level;

	/* Takes the entry being written and the syntax. */
	mb = ctx->n.current;
	syntax = &ctx->syntax;

	/* Visits the four blocks; a block without a level adds nothing. */
	for (blk = 0; blk < 4U; blk++) {
		has_level = recon_has_level(syntax->luma8x8[blk], 64U);
		if (has_level == 0)
			continue;
		recon_store8x8(syntax->luma8x8[blk], &job->u.luma[64U * blk]);
		job->coded = job->coded | ((uint32_t)1U << blk);
		mb->nonzero = (uint16_t)(mb->nonzero | (0xfU << (4U * blk)));
	}
}

/* Records the chroma levels of both components: the DC of a component with any level, and each AC block that has one (8.5.4). */
static void
recon_prepare_chroma(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	const struct h264sw_mb_syntax *syntax;
	unsigned component;
	unsigned blk;
	unsigned index;
	unsigned bit;
	int any;
	int has_level;

	/* Takes the syntax. */
	syntax = &ctx->syntax;

	/* Each component has its own DC block and four AC blocks. */
	for (component = 0; component < 2U; component++) {
		/* Records each AC block that has a level. */
		any = recon_has_level(syntax->chroma_dc[component], 4U);
		for (blk = 0; blk < 4U; blk++) {
			has_level = recon_has_level(syntax->chroma_ac[component][blk], 16U);
			if (has_level == 0)
				continue;
			any = 1;
			recon_store4x4(syntax->chroma_ac[component][blk], job->chroma_ac[component][blk]);
			bit = H264SW_JOB_CHROMA_AC + 4U * component + blk;
			job->coded = job->coded | ((uint32_t)1U << bit);
		}

		/* A component whose levels are all zero adds nothing to the prediction. */
		if (any == 0)
			continue;

		/* Records the component and its four DC levels, a 2x2 matrix in raster order (8.5.11). */
		job->coded = job->coded | ((uint32_t)1U << (H264SW_JOB_CHROMA + component));
		for (index = 0; index < 4U; index++)
			job->chroma_dc[component][index] = (int16_t)syntax->chroma_dc[component][index];
	}
}

/* Prepares an inter macroblock: its motion, the references of its predicted blocks, then its levels (8.4, 8.5). */
static int
recon_prepare_inter(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	int error;

	/* Derives the motion vectors and reference indices of every partition. */
	error = recon_motion(ctx);
	if (error != 0)
		return error;

	/* Checks and records the references and the weights of the blocks the macroblock is predicted in. */
	error = recon_prepare_refs(ctx, job);
	if (error != 0)
		return error;

	/* Records the luma levels by the transform size. */
	if (ctx->n.current->transform_8x8 != 0)
		recon_prepare_luma8x8(ctx, job);
	else
		recon_prepare_luma4x4(ctx, job);

	/* Records the chroma levels. */
	recon_prepare_chroma(ctx, job);

	/* Succeeded: the macroblock's work is recorded. */
	return 0;
}

/*
 * Cuts the macroblock into the largest squares that share one motion and prepares the references of each (8.4.2).
 *
 * The squares are visited in the order their samples are predicted:
 * the whole macroblock, or each 8x8 quadrant, or the four 4x4 blocks of
 * a quadrant whose blocks move differently.  Each square checks its
 * references and counts a stand-in, in that order.
 */
static int
recon_prepare_refs(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job)
{
	const struct h264sw_mb *mb;
	unsigned quadrant;
	unsigned blocks;
	int uniform;
	int error;

	/* Takes the entry being read. */
	mb = ctx->n.current;

	/* A macroblock that moves as one is predicted as one 16x16 block, with the references of its first quadrant. */
	uniform = recon_uniform(mb, 0U, 0U, 16U);
	if (uniform != 0) {
		job->layout = (uint8_t)H264SW_JOB_WHOLE;
		error = recon_prepare_quadrant(ctx, job, 0U, 1U);
		if (error != 0)
			return error;

		/* Succeeded: the macroblock is one block. */
		return 0;
	}

	/* Otherwise each quadrant that moves as one is one block, and the others four blocks. */
	for (quadrant = 0; quadrant < 4U; quadrant++) {
		blocks = 4U;
		uniform = recon_uniform(mb, 8U * (quadrant % 2U), 8U * (quadrant / 2U), 8U);
		if (uniform != 0) {
			job->layout = (uint8_t)(job->layout | (1U << quadrant));
			blocks = 1U;
		}
		error = recon_prepare_quadrant(ctx, job, quadrant, blocks);
		if (error != 0)
			return error;
	}

	/* Succeeded: every quadrant's references are recorded. */
	return 0;
}

/*
 * Checks and records the references and the weights of one 8x8 quadrant.
 *
 * blocks is the number of blocks the quadrant is predicted in (1 or 4):
 * each checks the references of the lists it uses and counts a stand-in
 * as concealed, as each block's prediction reads them.  Then the frame of
 * each list (NULL when unused) and the factors of luma, Cb and Cr go into
 * the record.
 */
static int
recon_prepare_quadrant(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_mb_job *job,
	unsigned quadrant,
	unsigned blocks)
{
	const struct h264sw_mb *mb;
	unsigned block;
	unsigned list;
	unsigned component;
	int ref_idx[2];
	int error;

	/* Takes the reference index of each list from the quadrant. */
	mb = ctx->n.current;
	ref_idx[0] = mb->motion.ref_idx[0][quadrant];
	ref_idx[1] = mb->motion.ref_idx[1][quadrant];

	/* Refuses a quadrant that predicts from no list. */
	if (ref_idx[0] < 0 && ref_idx[1] < 0)
		return EINVAL;

	/* Checks the references of each block, list 0 then list 1. */
	for (block = 0; block < blocks; block++) {
		/* Checks each list the quadrant uses. */
		for (list = 0; list < 2U; list++) {
			if (ref_idx[list] < 0)
				continue;
			error = recon_check_ref(ctx, list, ref_idx[list]);
			if (error != 0)
				return error;
		}
	}

	/* Records the frame of each list the quadrant uses. */
	for (list = 0; list < 2U; list++) {
		job->ref[quadrant][list] = NULL;
		if (ref_idx[list] >= 0)
			job->ref[quadrant][list] = ctx->lists.list[list][ref_idx[list]].frame;
	}

	/* Records the factors of luma, Cb and Cr (8.4.2.3). */
	for (component = 0; component < 3U; component++)
		h264sw_weights_of(&ctx->weights, ref_idx[0], ref_idx[1], component, &job->weights[quadrant][component]);

	/* Succeeded: the quadrant's references are recorded. */
	return 0;
}

/* Checks one reference of a predicted block: inside the list, a frame of the current frame's size with its planes; a stand-in counts as concealed. */
static int
recon_check_ref(
	struct h264sw_slice_ctx *ctx,
	unsigned list,
	int ref_idx)
{
	const struct h264sw_frame *frame;
	const struct h264sw_ref *ref;

	/* Refuses an index outside the list, a missing frame and a frame of another size. */
	frame = ctx->picture->frame;
	if ((unsigned)ref_idx >= ctx->lists.count[list])
		return EINVAL;
	ref = &ctx->lists.list[list][ref_idx];
	if (ref->frame == NULL)
		return EINVAL;
	if (ref->frame->plane[0] == NULL)
		return EINVAL;
	if (ref->frame->plane[1] == NULL)
		return EINVAL;
	if (ref->frame->plane[2] == NULL)
		return EINVAL;
	if (ref->frame->width != frame->width)
		return EINVAL;
	if (ref->frame->height != frame->height)
		return EINVAL;

	/* A position the lists could not fill is predicted from a stand-in, and the macroblock counts as concealed. */
	if (ref->missing != 0)
		ctx->concealed++;

	/* Succeeded: the reference can be predicted from. */
	return 0;
}

/* Derives the motion of the macroblock by its kind and marks all its 4x4 blocks as derived (8.4.1). */
static int
recon_motion(
	struct h264sw_slice_ctx *ctx)
{
	unsigned kind;
	int error;

	/* Takes the kind the derivation is picked by. */
	kind = ctx->syntax.type.kind;

	/* Picks the derivation the macroblock's kind needs. */
	if (kind == H264SW_MB_P_SKIP) {
		error = recon_motion_pskip(ctx);
	} else if (kind == H264SW_MB_B_SKIP || kind == H264SW_MB_B_DIRECT) {
		error = recon_motion_direct(ctx);
	} else if (kind == H264SW_MB_P || kind == H264SW_MB_B) {
		error = recon_motion_parts(ctx);
	} else {
		error = recon_motion_sub(ctx);
	}

	/* Reports a macroblock whose motion cannot be derived. */
	if (error != 0)
		return error;

	/* Every 4x4 block now has its motion. */
	ctx->decoded_4x4 = RECON_DECODED_ALL;

	/* Succeeded: the motion is in the macroblock's entry. */
	return 0;
}

/* Derives the motion of a P_Skip macroblock: reference index 0 of list 0 and the vector of 8.4.1.1 for all sixteen blocks. */
static int
recon_motion_pskip(
	struct h264sw_slice_ctx *ctx)
{
	struct h264sw_motion *motion;
	const struct h264sw_frame *frame;
	int16_t mv[2];
	unsigned blk;
	unsigned quadrant;

	/* Takes the motion record of the macroblock being written. */
	motion = &ctx->n.current->motion;

	/* Refuses a slice whose list 0 has no first entry to predict from. */
	if (ctx->lists.count[0] == 0U)
		return EINVAL;
	frame = ctx->lists.list[0][0].frame;
	if (frame == NULL)
		return EINVAL;

	/* Derives the vector from the neighbours A and B (8.4.1.1). */
	h264sw_mvpred_pskip(ctx, mv);

	/* Gives all sixteen blocks the vector. */
	for (blk = 0; blk < 16U; blk++) {
		motion->mv[0][blk][0] = mv[0];
		motion->mv[0][blk][1] = mv[1];
	}

	/* Gives every quadrant reference index 0 and the id of the first frame of list 0; list 1 stays unused. */
	for (quadrant = 0; quadrant < 4U; quadrant++) {
		motion->ref_idx[0][quadrant] = 0;
		motion->ref_id[0][quadrant] = frame->id;
	}

	/* Succeeded: the skipped macroblock's motion is derived. */
	return 0;
}

/* Derives the motion of a B_Skip or B_Direct_16x16 macroblock by the direct prediction of each of its four quadrants (8.4.1.2). */
static int
recon_motion_direct(
	struct h264sw_slice_ctx *ctx)
{
	unsigned quadrant;
	int error;

	/* Derives the quadrants in increasing order, as the direct prediction requires. */
	for (quadrant = 0; quadrant < 4U; quadrant++) {
		error = h264sw_direct_quadrant(ctx, quadrant);
		if (error != 0)
			return error;
	}

	/* Succeeded: all four quadrants are derived. */
	return 0;
}

/* Derives the motion of a macroblock of one or two macroblock partitions (16x16, 16x8 or 8x16) in mbPartIdx order (8.4.1). */
static int
recon_motion_parts(
	struct h264sw_slice_ctx *ctx)
{
	const struct h264sw_mb_syntax *syntax;
	unsigned part;
	unsigned x;
	unsigned y;
	unsigned width;
	unsigned height;
	int error;

	/* Takes the syntax and the size of the partitions. */
	syntax = &ctx->syntax;
	width = syntax->type.part_width;
	height = syntax->type.part_height;

	/* Refuses a type that does not describe one or two partitions inside the macroblock. */
	if (syntax->type.parts == 0U || syntax->type.parts > 2U)
		return EINVAL;
	if (width == 0U || width > 16U)
		return EINVAL;
	if (height == 0U || height > 16U)
		return EINVAL;

	/* Derives each partition; their indices place them in raster order. */
	for (part = 0; part < syntax->type.parts; part++) {
		x = (part * width) % 16U;
		y = ((part * width) / 16U) * height;
		error = recon_partition(ctx, syntax->type.pred[part], part, 0U, x, y, width, height);
		if (error != 0)
			return error;
	}

	/* Succeeded: both partitions are derived. */
	return 0;
}

/* Derives the motion of a macroblock of four sub-macroblocks, partition by partition in mbPartIdx and subMbPartIdx order (8.4.1). */
static int
recon_motion_sub(
	struct h264sw_slice_ctx *ctx)
{
	const struct h264sw_mb_syntax *syntax;
	const struct h264sw_sub_mb_type *sub;
	unsigned quadrant;
	unsigned part;
	unsigned x;
	unsigned y;
	int error;

	/* Takes the syntax. */
	syntax = &ctx->syntax;

	/* Derives each sub-macroblock in order, so that the later ones see the motion of the earlier ones. */
	for (quadrant = 0; quadrant < 4U; quadrant++) {
		sub = &syntax->sub[quadrant];

		/* A direct sub-macroblock takes its motion from the direct prediction of its quadrant (8.4.1.2). */
		if (sub->pred == H264SW_PRED_DIRECT) {
			error = h264sw_direct_quadrant(ctx, quadrant);
			if (error != 0)
				return error;

			/* Marks the quadrant's blocks as having their motion for the sub-macroblocks after it. */
			recon_mark_decoded(ctx, 8U * (quadrant % 2U), 8U * (quadrant / 2U), 8U, 8U);
			continue;
		}

		/* Refuses a sub-macroblock type that does not describe 1, 2 or 4 partitions inside the 8x8 block. */
		if (sub->parts == 0U || sub->parts > 4U)
			return EINVAL;
		if (sub->part_width != 4U && sub->part_width != 8U)
			return EINVAL;
		if (sub->part_height != 4U && sub->part_height != 8U)
			return EINVAL;

		/* Derives each sub-macroblock partition, placed in raster order inside the 8x8 block. */
		for (part = 0; part < sub->parts; part++) {
			x = 8U * (quadrant % 2U) + (part * sub->part_width) % 8U;
			y = 8U * (quadrant / 2U) + ((part * sub->part_width) / 8U) * sub->part_height;
			error = recon_partition(ctx, sub->pred, quadrant, part, x, y, sub->part_width, sub->part_height);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: all four sub-macroblocks are derived. */
	return 0;
}

/*
 * Derives the vectors of one partition for each list its prediction mode uses.
 *
 * pred is the partition's prediction mode; part is its mbPartIdx and sub
 * its subMbPartIdx (0 for a macroblock partition), which select its
 * reference indices and motion vector differences in the syntax.  (x, y)
 * is its upper-left luma sample inside the macroblock.
 */
static int
recon_partition(
	struct h264sw_slice_ctx *ctx,
	unsigned pred,
	unsigned part,
	unsigned sub,
	unsigned x,
	unsigned y,
	unsigned width,
	unsigned height)
{
	const struct h264sw_mb_syntax *syntax;
	unsigned list;
	int uses;
	int used;
	int error;

	/* Takes the syntax. */
	syntax = &ctx->syntax;

	/* Refuses a partition that is not made of whole 4x4 blocks inside the macroblock, whatever the type says. */
	if (width == 0U || height == 0U)
		return EINVAL;
	if (width % 4U != 0U || height % 4U != 0U)
		return EINVAL;
	if (x % 4U != 0U || y % 4U != 0U)
		return EINVAL;
	if (x + width > 16U || y + height > 16U)
		return EINVAL;
	if (part >= 4U || sub >= 4U)
		return EINVAL;

	/* Derives the list 0 vector, then the list 1 vector, of the lists the partition uses. */
	used = 0;
	for (list = 0; list < 2U; list++) {
		uses = recon_uses_list(pred, list);
		if (uses == 0)
			continue;
		used = 1;
		error = recon_vector(ctx, list, syntax->ref_idx[list][part], syntax->mvd[list][part][sub], x, y, width, height);
		if (error != 0)
			return error;
	}

	/* Refuses a partition that predicts from no list: it has no motion to give. */
	if (used == 0)
		return EINVAL;

	/* The partition's blocks now have their motion for the partitions after it. */
	recon_mark_decoded(ctx, x, y, width, height);

	/* Succeeded: the partition's vectors are derived. */
	return 0;
}

/* Derives the vector and records the reference of one partition for one list: mvLX = mvpLX + mvdLX (8-172, 8-173). */
static int
recon_vector(
	struct h264sw_slice_ctx *ctx,
	unsigned list,
	int ref_idx,
	const int16_t *mvd,
	unsigned x,
	unsigned y,
	unsigned width,
	unsigned height)
{
	struct h264sw_motion *motion;
	const struct h264sw_frame *frame;
	int16_t mvp[2];
	int mv_x;
	int mv_y;
	unsigned block_x;
	unsigned block_y;
	unsigned blk;
	unsigned quadrant;

	/* Takes the motion record of the macroblock being written. */
	motion = &ctx->n.current->motion;

	/* Refuses a reference index outside the list or naming no frame. */
	if (ref_idx < 0)
		return EINVAL;
	if ((unsigned)ref_idx >= ctx->lists.count[list])
		return EINVAL;
	frame = ctx->lists.list[list][ref_idx].frame;
	if (frame == NULL)
		return EINVAL;

	/* Predicts the vector from the neighbouring partitions (8.4.1.3). */
	h264sw_mvpred(ctx, list, x, y, width, height, ref_idx, mvp);

	/* Adds the difference in int and wraps the sum into the range of int16_t by arithmetic. */
	mv_x = recon_wrap_vector((int)mvp[0] + (int)mvd[0]);
	mv_y = recon_wrap_vector((int)mvp[1] + (int)mvd[1]);

	/* Gives every 4x4 block of the partition the vector, and its quadrant the reference index and the id of the frame. */
	for (block_y = y; block_y < y + height; block_y += 4U) {
		for (block_x = x; block_x < x + width; block_x += 4U) {
			blk = h264sw_blk4x4_at(block_x, block_y);
			motion->mv[list][blk][0] = (int16_t)mv_x;
			motion->mv[list][blk][1] = (int16_t)mv_y;
			quadrant = 2U * (block_y / 8U) + block_x / 8U;
			motion->ref_idx[list][quadrant] = (int8_t)ref_idx;
			motion->ref_id[list][quadrant] = frame->id;
		}
	}

	/* Succeeded: the partition's vector is stored. */
	return 0;
}

/* Marks the 4x4 blocks of a rectangle as having their motion derived, so that the partitions after it may use them as neighbours. */
static void
recon_mark_decoded(
	struct h264sw_slice_ctx *ctx,
	unsigned x,
	unsigned y,
	unsigned width,
	unsigned height)
{
	unsigned block_x;
	unsigned block_y;
	unsigned blk;

	/* Visits each 4x4 block of the rectangle. */
	for (block_y = y; block_y < y + height; block_y += 4U) {
		for (block_x = x; block_x < x + width; block_x += 4U) {
			blk = h264sw_blk4x4_at(block_x, block_y);
			ctx->decoded_4x4 |= (uint32_t)1U << blk;
		}
	}
}

/* Tells whether all 4x4 blocks of a size by size square of the macroblock have the same vectors and reference indices, so one prediction covers them. */
static int
recon_uniform(
	const struct h264sw_mb *mb,
	unsigned x,
	unsigned y,
	unsigned size)
{
	unsigned first;
	unsigned first_quadrant;
	unsigned blk;
	unsigned quadrant;
	unsigned list;
	unsigned block_x;
	unsigned block_y;

	/* Finds the first block of the square and its quadrant, which the others are compared with. */
	first = h264sw_blk4x4_at(x, y);
	first_quadrant = 2U * (y / 8U) + x / 8U;

	/* Compares each block of the square with the first. */
	for (block_y = y; block_y < y + size; block_y += 4U) {
		for (block_x = x; block_x < x + size; block_x += 4U) {
			blk = h264sw_blk4x4_at(block_x, block_y);
			quadrant = 2U * (block_y / 8U) + block_x / 8U;
			for (list = 0; list < 2U; list++) {
				if (mb->motion.mv[list][blk][0] != mb->motion.mv[list][first][0])
					return 0;
				if (mb->motion.mv[list][blk][1] != mb->motion.mv[list][first][1])
					return 0;
				if (mb->motion.ref_idx[list][quadrant] != mb->motion.ref_idx[list][first_quadrant])
					return 0;
			}
		}
	}

	/* One prediction covers the whole square. */
	return 1;
}
