/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The motion vector prediction of the software H.264 decoder: the
 * neighbouring partitions (6.4.11.7), the prediction of a partition's
 * vector from them (8.4.1.3 with the median of 8.4.1.3.1 and the
 * neighbours' motion of 8.4.1.3.2), and the motion of P_Skip (8.4.1.1).
 */

#ifndef LIBMEDIA_H264SW_MVPRED_H
#define LIBMEDIA_H264SW_MVPRED_H

#include "h264sw.h"

struct h264sw_slice_ctx;
struct h264sw_neighbours;
struct h264sw_mb;

/*
 * The partitions A, B and C (D where C is not available) next to the
 * current macroblock taken as one 16x16 partition (6.4.11.7): entry 0, 1
 * and 2 are A, B and C.  mb is the macroblock holding the partition, NULL
 * when it is not available, and blk the luma4x4BlkIdx of its block next
 * to the current macroblock.  They do not depend on the list, so one set
 * serves both lists of a macroblock.
 */
struct h264sw_mvpred_abc {
	const struct h264sw_mb *mb[3];
	uint8_t blk[3];
};

/*
 * Predicts the motion vector of a partition (8.4.1.3).
 *
 * The partition is the rectangle of the current macroblock at (x, y),
 * width by height luma samples (a macroblock partition or a
 * sub-macroblock partition); list is 0 or 1 and ref_idx its refIdxLX.
 *
 * The neighbours A, B, C and D are the partitions holding the luma
 * locations ( x - 1, y ), ( x, y - 1 ), ( x + width, y - 1 ) and
 * ( x - 1, y - 1 ) (6.4.11.7 with h264sw_mb_locate): a location in the
 * current macroblock is available only when its 4x4 block's motion is
 * already derived in this macroblock (ctx->decoded_4x4 has its bit; a
 * partition later in decoding order is "not available"), and C is
 * replaced by D when C is not available.  For each neighbour,
 * 8.4.1.3.2 gives refIdxLXN and mvLXN: -1 and 0 when it is not
 * available, intra, or does not use list X (predFlagLX 0).
 *
 * Then: for a 16x8 partition, the upper one (y 0) takes mvLXB when
 * refIdxLXB equals ref_idx and the lower one mvLXA when refIdxLXA equals
 * it; for an 8x16 partition, the left one takes mvLXA and the right one
 * mvLXC under the same condition (8.4.1.3, 8-203 to 8-206); otherwise
 * the median of 8.4.1.3.1: when B and C are both not available and A is,
 * A's values stand for B's and C's; when exactly one of refIdxLXA,
 * refIdxLXB, refIdxLXC equals ref_idx that one's vector; else the
 * component-wise median of the three.
 *
 * mvp receives the prediction, in quarter luma samples.
 *
 * A 16x16 partition takes its neighbours from
 * h264sw_mvpred_abc_16x16, and a location inside the current macroblock
 * is looked up in the table of its 4x4 blocks; the result is that of
 * h264sw_mvpred_general.
 */
void h264sw_mvpred(const struct h264sw_slice_ctx *ctx, unsigned list, unsigned x, unsigned y, unsigned width, unsigned height, int ref_idx, int16_t *mvp);

/*
 * As h264sw_mvpred, with every neighbour found by h264sw_mb_locate (6.4.12.1).
 *
 * The derivation the faster forms must agree with: the unit test compares
 * them on random neighbours.
 */
void h264sw_mvpred_general(const struct h264sw_slice_ctx *ctx, unsigned list, unsigned x, unsigned y, unsigned width, unsigned height, int ref_idx, int16_t *mvp);

/*
 * Takes the neighbours A, B and C (D in place of an unavailable C) of the
 * current macroblock as one 16x16 partition.  A missing argument gives a
 * set with nothing available.
 */
void h264sw_mvpred_abc_16x16(const struct h264sw_neighbours *n, struct h264sw_mvpred_abc *abc);

/*
 * As h264sw_mvpred for the 16x16 partition of the current macroblock, from
 * the neighbours h264sw_mvpred_abc_16x16 took.  A missing argument, a list
 * above 1 or a negative ref_idx gives 0 and 0.
 */
void h264sw_mvpred_from_abc(const struct h264sw_mvpred_abc *abc, unsigned list, int ref_idx, int16_t *mvp);

/*
 * Derives the motion vector of a P_Skip macroblock (8.4.1.1).
 *
 * refIdxL0 is 0.  mv receives 0 when mbAddrA or mbAddrB is not available,
 * or refIdxL0A is 0 with mvL0A 0, or refIdxL0B is 0 with mvL0B 0 (A and
 * B the neighbours of the macroblock as a 16x16 partition, 8.4.1.3.2);
 * otherwise the 16x16 prediction of h264sw_mvpred with ref_idx 0.
 */
void h264sw_mvpred_pskip(const struct h264sw_slice_ctx *ctx, int16_t *mv);

#endif
