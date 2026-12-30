/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The deblocking filter of the software H.264 decoder (8.7).
 */

#include "h264sw-deblock.h"
#include "h264sw-context.h"
#include "h264sw-tables.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* The last index of the tables of alpha', beta' and tC0': indexA and indexB are Clip3( 0, 51, ... ) (8-454, 8-455). */
#define DEBLOCK_INDEX_MAX 51

/* The largest 8-bit sample value, the upper bound of Clip1 for a bit depth of 8. */
#define DEBLOCK_SAMPLE_MAX 255

/* The strongest boundary strength (8.7.2.1); a larger value is treated as this one. */
#define DEBLOCK_BS_STRONG 4

/* The motion vector difference, in quarter luma samples, from which two vectors count as different (8.7.2.1). */
#define DEBLOCK_MV_LIMIT 4

/* The most bytes a row of a plane may take: far beyond the widest picture the limits allow, it keeps row arithmetic inside ptrdiff_t. */
#define DEBLOCK_STRIDE_MAX 1048576U

/* Added to a value before it is shifted right by 3 (resp. 1) and taken off after, so that a negative value rounds toward minus infinity with a shift of a non-negative number: a multiple of 8 (resp. 2) above the most negative value there is, 1271 (resp. 510). */
#define DEBLOCK_BIAS_8 1280
#define DEBLOCK_BIAS_2 512

/* The three edge groups of a macroblock whose thresholds are derived once: left border, top border and internal edges. */
#define DEBLOCK_GROUP_LEFT 0U
#define DEBLOCK_GROUP_TOP 1U
#define DEBLOCK_GROUP_INTERNAL 2U

/* The three colour planes whose thresholds are derived once: luma, Cb and Cr. */
#define DEBLOCK_PLANE_LUMA 0U
#define DEBLOCK_PLANE_CB 1U
#define DEBLOCK_PLANE_CR 2U

/*
 * The alpha' of Table 8-16 for indexA 0 to 51, four rows of 13 entries
 * (indexA 0..12, 13..25, 26..38 and 39..51).
 *
 * For 8-bit samples alpha is alpha' itself (8-456, 8-458).  The table is
 * constant and shared by every decoder.
 *
 * Values referenced: ITU-T H.264 (08/2021) Table 8-16, row alpha'
 * (indexA 0..15: 0; 16..25: 4 4 5 6 7 8 9 10 12 13; 26..51: 15 17 20 22
 * 25 28 32 36 40 45 50 56 63 71 80 90 101 113 127 144 162 182 203 226
 * 255 255).
 */
static const uint8_t deblock_alpha[52] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 4, 4, 5, 6, 7, 8, 9, 10, 12, 13,
	15, 17, 20, 22, 25, 28, 32, 36, 40, 45, 50, 56, 63,
	71, 80, 90, 101, 113, 127, 144, 162, 182, 203, 226, 255, 255
};

/*
 * The beta' of Table 8-16 for indexB 0 to 51, four rows of 13 entries
 * (indexB 0..12, 13..25, 26..38 and 39..51).
 *
 * For 8-bit samples beta is beta' itself (8-457, 8-459).  The table is
 * constant and shared by every decoder.
 *
 * Values referenced: ITU-T H.264 (08/2021) Table 8-16, row beta'
 * (indexB 0..15: 0; 16..25: 2 2 2 3 3 3 3 4 4 4; 26..51: 6 6 7 7 8 8 9
 * 9 10 10 11 11 12 12 13 13 14 14 15 15 16 16 17 17 18 18).
 */
static const uint8_t deblock_beta[52] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4,
	6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12,
	12, 13, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18
};

/*
 * The tC0' of Table 8-17 for bS 1, 2 and 3 (the first index is bS - 1)
 * and indexA 0 to 51, four rows of 13 entries each (indexA 0..12,
 * 13..25, 26..38 and 39..51).
 *
 * For 8-bit samples tC0 is tC0' itself (8-461, 8-462).  The table is
 * constant and shared by every decoder.
 *
 * Values referenced: ITU-T H.264 (08/2021) Table 8-17
 * (bS = 1, indexA 0..22: 0; 23..32: 1; 33..36: 2; 37..39: 3; 40..42: 4;
 * 43..51: 5 6 6 7 8 9 10 11 13.
 * bS = 2, indexA 0..20: 0; 21..30: 1; 31..34: 2; 35..37: 3; 38..39: 4;
 * 40..41: 5; 42..51: 6 7 8 8 10 11 12 13 15 17.
 * bS = 3, indexA 0..16: 0; 17..26: 1; 27..30: 2; 31..33: 3; 34..36: 4;
 * 37: 5; 38..39: 6; 40..51: 7 8 9 10 11 13 14 16 18 20 23 25).
 */
static const uint8_t deblock_tc0[3][52] = {
	{
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1,
		1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3,
		3, 4, 4, 4, 5, 6, 6, 7, 8, 9, 10, 11, 13
	},
	{
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1,
		1, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 4,
		4, 5, 5, 6, 7, 8, 8, 10, 11, 12, 13, 15, 17
	},
	{
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1,
		1, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 6,
		6, 7, 8, 9, 10, 11, 13, 14, 16, 18, 20, 23, 25
	}
};

/*
 * The four luma 4x4 blocks on each side of one edge of a macroblock, and
 * the shifts that align their bits in struct h264sw_mb's nonzero onto the
 * fixed positions of edge 0's q side (bits 0, 1, 4, 5 for a horizontal
 * edge; bits 0, 2, 8, 10 for a vertical edge).  Each entry lives in the
 * constant deblock_edge_table indexed by [vertical != 0][edge].
 */
struct deblock_edge_blocks {
	uint8_t q_blk[4];
	uint8_t p_blk[4];
	uint8_t q_shift;
	uint8_t p_shift;
};

/*
 * The block indices and nonzero bit shifts of each edge, indexed by
 * [0 horizontal, 1 vertical][edge 0..3], derived from equation 6-38
 * (8 * ( y / 8 ) + 4 * ( x / 8 ) + 2 * ( ( y % 8 ) / 4 ) + ( ( x % 8 ) / 4 )).
 * The table is constant and shared by every decoder.
 */
static const struct deblock_edge_blocks deblock_edge_table[2][4] = {
	{
		{ { 0, 1, 4, 5 }, { 10, 11, 14, 15 }, 0, 10 },
		{ { 2, 3, 6, 7 }, { 0, 1, 4, 5 }, 2, 0 },
		{ { 8, 9, 12, 13 }, { 2, 3, 6, 7 }, 8, 2 },
		{ { 10, 11, 14, 15 }, { 8, 9, 12, 13 }, 10, 8 }
	},
	{
		{ { 0, 2, 8, 10 }, { 5, 7, 13, 15 }, 0, 5 },
		{ { 1, 3, 9, 11 }, { 0, 2, 8, 10 }, 1, 0 },
		{ { 4, 6, 12, 14 }, { 1, 3, 9, 11 }, 4, 1 },
		{ { 5, 7, 13, 15 }, { 4, 6, 12, 14 }, 5, 4 }
	}
};

/*
 * The thresholds derived from qPav and the slice's filter offsets for one
 * edge group and colour plane (8.7.2.2).
 *
 * index_a is Clip3( 0, 51, qPav + FilterOffsetA ) (8-454), used to look up
 * tC0 (Table 8-17); alpha and beta are alpha' and beta' of Table 8-16;
 * open is 1 when both alpha and beta are non-zero.  Instances live inside
 * struct deblock_mb for one macroblock, or on the stack of an edge entry
 * point.
 */
struct deblock_thresholds {
	uint8_t index_a;
	uint8_t alpha;
	uint8_t beta;
	uint8_t open;
};

/*
 * What is known of the macroblock being filtered, for the functions that
 * filter its planes.
 *
 * q_mb holds q0; left_mb and top_mb are its neighbours across the
 * macroblock edges (NULL on the picture's border); slice is its slice's
 * parameters.  filter_left and filter_top are filterLeftMbEdgeFlag and
 * filterTopMbEdgeFlag.  qp_q, qp_left and qp_top are QPY of the macroblock
 * and of its filtered neighbours.  thresholds holds the precomputed indexA,
 * alpha, beta and open flag per edge group (left, top, internal) and plane
 * (luma, Cb, Cr); its Cb and Cr entries are valid only once chroma_ready is
 * non-zero, and only the open flag of a group that is not filtered is.
 * left_open, top_open, internal_luma_open and internal_open tell
 * which groups have non-zero thresholds on any plane that reads their bS.
 * vertical_bs and horizontal_bs are bS of each segment of each edge (index
 * edge, then segment).  dsp is the table whose edge entries filter the
 * planes.
 */
struct deblock_mb {
	const struct h264sw_picture_ctx *picture;
	const struct h264sw_dsp *dsp;
	const struct h264sw_mb *q_mb;
	const struct h264sw_mb *left_mb;
	const struct h264sw_mb *top_mb;
	const struct h264sw_slice_params *slice;
	unsigned mb_x;
	unsigned mb_y;
	int filter_left;
	int filter_top;
	int qp_q;
	int qp_left;
	int qp_top;
	int chroma_ready;
	struct deblock_thresholds thresholds[3][3];
	int left_open;
	int top_open;
	int internal_luma_open;
	int internal_open;
	uint8_t vertical_bs[4][4];
	uint8_t horizontal_bs[4][4];
};

/* Forward declarations of the static functions. */
static int16_t clip_signed(int16_t value, int16_t low, int16_t high);
static uint8_t sample_distance(uint8_t first, uint8_t second);
static int absolute(int value);
static uint8_t clip_sample(int16_t value);
static int table_index(int qp_av, int offset);
static int is_intra(const struct h264sw_mb *mb);
static int luma_qp(const struct h264sw_mb *mb);
static int chroma_qp_from_y(const struct h264sw_picture_ctx *picture, int qp_y, unsigned component);
static void thresholds_derive(struct deblock_thresholds *thresholds, int qp_av, int offset_a, int offset_b);
static int mv_differs(const int16_t *first, const int16_t *second);
static int motion_differs(const struct h264sw_motion *p_motion, unsigned p_blk, const struct h264sw_motion *q_motion, unsigned q_blk);
static int same_motion(const struct h264sw_motion *p_motion, unsigned p_blk, const struct h264sw_motion *q_motion, unsigned q_blk);
static int motion_is_uniform(const struct h264sw_motion *motion);
static int motion_strength(const struct h264sw_motion *p_motion, unsigned p_blk, const struct h264sw_motion *q_motion, unsigned q_blk);
static unsigned edge_nonzero_mask(uint16_t p_nonzero, uint16_t q_nonzero, int vertical, const struct deblock_edge_blocks *info);
static void edge_strengths(const struct h264sw_mb *p_mb, const struct h264sw_mb *q_mb, int p_intra, int q_intra, int vertical, unsigned edge, uint8_t *bs);
static void edge_prepare(struct h264sw_dsp_edge *edge, const uint8_t *bs, unsigned lines_per_segment, const struct deblock_thresholds *thresholds);
static void filter_luma_lines(uint8_t (*rows)[16], const struct h264sw_dsp_edge *edge);
static void filter_luma_block(uint8_t *q0, ptrdiff_t across, ptrdiff_t along, const struct h264sw_dsp_edge *edge);
static void chroma_pair(struct h264sw_dsp_chroma_edge *pair, const struct h264sw_dsp_edge *cb, const struct h264sw_dsp_edge *cr);
static void filter_chroma_lines(uint8_t (*rows)[16], const struct h264sw_dsp_chroma_edge *edge);
static int picture_is_usable(const struct h264sw_picture_ctx *picture);
static int neighbour_is_filtered(const struct h264sw_picture_ctx *picture, const struct h264sw_mb *q_mb, const struct h264sw_mb *neighbour, unsigned idc);
static void macroblock_prepare_chroma_thresholds(struct deblock_mb *mb);
static int macroblock_prepare_thresholds(struct deblock_mb *mb);
static void macroblock_strengths(struct deblock_mb *mb);
static int strengths_any(const struct deblock_mb *mb);
static int chroma_strengths_any(const struct deblock_mb *mb);
static void filter_luma_row(uint8_t *q0_pointer, int mode, int alpha, int beta, int tc0);
static void filter_chroma_row(uint8_t *q0_pointer, int mode, int alpha, int beta, int tc0);
static void chroma_half_prepare(struct h264sw_dsp_chroma_edge *pair, unsigned base, const uint8_t *bs, const struct deblock_thresholds *thresholds);
static int chroma_edges_prepare(const struct deblock_mb *mb, unsigned group, const uint8_t *bs, struct h264sw_dsp_chroma_edge *pair);
static void deblock_luma_vertical(const struct deblock_mb *mb);
static void deblock_luma_horizontal(const struct deblock_mb *mb);
static void deblock_chroma_vertical(const struct deblock_mb *mb);
static void deblock_chroma_horizontal(const struct deblock_mb *mb);
static void deblock_macroblock(const struct h264sw_picture_ctx *picture, const struct h264sw_dsp *dsp, unsigned mb_addr);

/*
 * Filters a decoded picture in place (8.7).
 *
 * A picture that cannot be filtered safely (no frame, planes or macroblock
 * array, a frame smaller than the macroblock grid, more slices than the
 * array holds) is left as it is.  A macroblock whose slice number is
 * outside the slices recorded is not filtered, and neither is the edge
 * shared with such a macroblock.
 */
void
h264sw_deblock_picture(
	struct h264sw_picture_ctx *picture)
{
	/* Refuses a missing picture. */
	if (picture == NULL)
		return;

	/* Filters every row of the picture. */
	h264sw_deblock_rows(picture, 0U, picture->height_mbs);
}

/*
 * Filters the macroblock rows first_row .. end_row - 1 of a decoded picture in place (8.7).
 *
 * A picture that cannot be filtered safely is left as it is, as by
 * h264sw_deblock_picture.
 */
void
h264sw_deblock_rows(
	struct h264sw_picture_ctx *picture,
	unsigned first_row,
	unsigned end_row)
{
	const struct h264sw_dsp *dsp;
	unsigned mb_addr;
	unsigned end_addr;
	int usable;

	/* Refuses a picture whose arrays cannot be trusted. */
	usable = picture_is_usable(picture);
	if (usable == 0)
		return;

	/* Keeps the rows inside the picture. */
	if (end_row > picture->height_mbs)
		end_row = picture->height_mbs;
	if (first_row >= end_row)
		return;

	/* Takes the picture's table of sample operations, or the fastest one. */
	dsp = picture->dsp;
	if (dsp == NULL)
		dsp = h264sw_dsp_best();

	/* Finds the address after the last macroblock of the rows. */
	end_addr = end_row * picture->width_mbs;

	/* Filters the macroblocks of the rows in increasing macroblock address (8.7). */
	for (mb_addr = first_row * picture->width_mbs;
	     mb_addr < end_addr;
	     mb_addr++) {
		/* Filters the edges the macroblock controls. */
		deblock_macroblock(picture, dsp, mb_addr);
	}
}

/*
 * Derives the boundary strength of the four segments of one edge of a macroblock (8.7.2.1, frames).
 *
 * An edge that does not exist (the picture's left or top border, a
 * macroblock address or an edge index out of range) gets bS 0 in every
 * segment.  Intra is read from the kind of a macroblock and from the
 * intra flag of its motion alike, so a macroblock that only one of them
 * marks as intra counts as intra.  Slices of type SP and SI are refused
 * by the decoder, so their rule is not applied.
 */
void
h264sw_deblock_bs(
	const struct h264sw_picture_ctx *picture,
	unsigned mb_addr,
	int vertical,
	unsigned edge,
	uint8_t *bs)
{
	const struct h264sw_mb *q_mb;
	const struct h264sw_mb *p_mb;
	unsigned mb_x;
	unsigned mb_y;
	unsigned segment;
	int p_intra;
	int q_intra;

	/* Refuses a missing output. */
	if (bs == NULL)
		return;

	/* Starts from bS 0 for every segment, the answer for an edge that is not there. */
	for (segment = 0;
	     segment < 4U;
	     segment++) {
		bs[segment] = 0;
	}

	/* Refuses a picture without macroblocks, a macroblock address outside it and an edge index out of range. */
	if (picture == NULL)
		return;
	if (picture->mbs == NULL)
		return;
	if (picture->width_mbs == 0U)
		return;
	if (mb_addr >= picture->size_mbs)
		return;
	if (edge > 3U)
		return;

	/* Finds the macroblock holding q0 and its position in the picture. */
	q_mb = &picture->mbs[mb_addr];
	mb_x = mb_addr % picture->width_mbs;
	mb_y = mb_addr / picture->width_mbs;

	/* Finds the macroblock holding p0: the left or upper neighbour for the macroblock edge, the macroblock itself inside. */
	p_mb = q_mb;
	if (edge == 0U) {
		if (vertical != 0) {
			/* A vertical macroblock edge on the picture's left border is not filtered. */
			if (mb_x == 0U)
				return;

			/* The p0 samples lie in the macroblock to the left. */
			p_mb = q_mb - 1;
		} else {
			/* A horizontal macroblock edge on the picture's upper border is not filtered. */
			if (mb_y == 0U)
				return;

			/* The p0 samples lie in the macroblock above. */
			p_mb = q_mb - picture->width_mbs;
		}
	}

	/*
	 * A neighbour that no slice decoded (slice -1) has no motion to
	 * read: the edge counts as one that is not there.
	 */
	if (p_mb->slice < 0)
		return;

	/* Reads whether either side is intra. */
	p_intra = is_intra(p_mb);
	q_intra = is_intra(q_mb);

	/* Derives bS of each 4-sample segment along the edge. */
	edge_strengths(p_mb, q_mb, p_intra, q_intra, vertical, edge, bs);
}

/*
 * Filters one luma edge of 16 samples (8.7.2.2 to 8.7.2.4, chromaEdgeFlag 0).
 *
 * A strength above 4 is taken as 4.  qp_av and the offsets are summed
 * without overflow before the clip, so any int values are safe.  The
 * samples p3 and q3 are read only when a line has bS 4.
 */
void
h264sw_deblock_luma_edge(
	uint8_t *q0,
	ptrdiff_t across,
	ptrdiff_t along,
	const uint8_t *bs,
	int qp_av,
	int offset_a,
	int offset_b)
{
	struct deblock_thresholds thresholds;
	struct h264sw_dsp_edge edge;

	/* Refuses a missing picture or strength array. */
	if (q0 == NULL)
		return;
	if (bs == NULL)
		return;

	/* Derives the thresholds (8-454 to 8-459) and the mode and tC0 of each line. */
	thresholds_derive(&thresholds, qp_av, offset_a, offset_b);
	edge_prepare(&edge, bs, 4U, &thresholds);

	/* Leaves an edge alone that no line can change. */
	if (edge.active == 0)
		return;

	/* Filters the 16 lines of the edge. */
	filter_luma_block(q0, across, along, &edge);
}

/*
 * Filters one chroma edge of 8 samples of 4:2:0 (8.7.2.2 to 8.7.2.4, chromaEdgeFlag 1).
 *
 * A strength above 4 is taken as 4.  Only p0 and q0 change.
 */
void
h264sw_deblock_chroma_edge(
	uint8_t *q0,
	ptrdiff_t across,
	ptrdiff_t along,
	const uint8_t *bs,
	int qp_av,
	int offset_a,
	int offset_b)
{
	struct deblock_thresholds thresholds;
	struct h264sw_dsp_edge edge;
	struct h264sw_dsp_chroma_edge pair;
	uint8_t block[4][16];
	uint8_t *target;
	unsigned row;
	unsigned line;

	/* Refuses a missing picture or strength array. */
	if (q0 == NULL)
		return;
	if (bs == NULL)
		return;

	/* Derives the thresholds (8-454 to 8-459) and the mode and tC0 of each line; the 8 lines take two to each luma segment's strength. */
	thresholds_derive(&thresholds, qp_av, offset_a, offset_b);
	edge_prepare(&edge, bs, 2U, &thresholds);

	/* Leaves an edge alone that no line can change. */
	if (edge.active == 0)
		return;

	/* Makes the 8 lines the first half of the 16 the filter loop takes; the other half is left alone. */
	chroma_pair(&pair, &edge, NULL);
	memset(block, 0, sizeof(block));

	/* Copies the lines of the edge into a block of four rows: p1, p0, q0 and q1. */
	for (row = 0;
	     row < 4U;
	     row++) {
		/* Finds the first sample of this row: p1 is two samples before q0 across the edge. */
		target = q0 + ((ptrdiff_t)row - 2) * across;

		/* A row that lies along the picture's rows is copied whole, any other is gathered. */
		if (along == 1) {
			memcpy(block[row], target, 8);
		} else {
			for (line = 0;
			     line < 8U;
			     line++) {
				block[row][line] = target[(ptrdiff_t)line * along];
			}
		}
	}

	/* Filters the lines side by side. */
	filter_chroma_lines(block, &pair);

	/* Writes the two rows the filter may change (p0 and q0) back. */
	for (row = 1;
	     row < 3U;
	     row++) {
		target = q0 + ((ptrdiff_t)row - 2) * across;
		if (along == 1) {
			memcpy(target, block[row], 8);
		} else {
			for (line = 0;
			     line < 8U;
			     line++) {
				target[(ptrdiff_t)line * along] = block[row][line];
			}
		}
	}
}

/*
 * Filters the 16 lines of a vertical luma edge, as the table's
 * luma_edge_across entry: each line of a segment with bS 1 to 4 is
 * filtered where it lies in the picture's row.
 */
void
h264sw_deblock_luma_across_c(
	uint8_t *q0,
	size_t stride,
	const struct h264sw_dsp_edge *edge)
{
	unsigned line;

	/* Filters the rows of the edge one by one. */
	for (line = 0;
	     line < 16U;
	     line++) {
		/* A line of a segment with bS 0 is left alone. */
		if (edge->mode[line] == H264SW_DSP_LINE_OFF)
			continue;

		/* Filters the line. */
		filter_luma_row(q0 + (size_t)line * stride, edge->mode[line], edge->alpha, edge->beta, edge->tc0[line]);
	}
}

/*
 * Filters the 16 columns of a horizontal luma edge, as the table's
 * luma_edge_down entry.
 */
void
h264sw_deblock_luma_down_c(
	uint8_t *q0,
	size_t stride,
	const struct h264sw_dsp_edge *edge)
{
	/* The lines lie across the picture's rows, the edge along one of them. */
	filter_luma_block(q0, (ptrdiff_t)stride, 1, edge);
}

/*
 * Filters the 8 lines of the vertical chroma edges of Cb and Cr, as the
 * table's chroma_edge_across entry: lines 0 to 7 of edge are Cb's, 8 to 15
 * Cr's.
 */
void
h264sw_deblock_chroma_across_c(
	uint8_t *cb,
	uint8_t *cr,
	size_t cb_stride,
	size_t cr_stride,
	const struct h264sw_dsp_chroma_edge *edge)
{
	unsigned line;

	/* Filters the rows of the Cb edge one by one, leaving those of bS 0 alone. */
	for (line = 0;
	     line < 8U;
	     line++) {
		if (edge->mode[line] != H264SW_DSP_LINE_OFF)
			filter_chroma_row(cb + (size_t)line * cb_stride, edge->mode[line], edge->alpha[line], edge->beta[line], edge->tc0[line]);
	}

	/* Filters the rows of the Cr edge the same way. */
	for (line = 0;
	     line < 8U;
	     line++) {
		if (edge->mode[8U + line] != H264SW_DSP_LINE_OFF)
			filter_chroma_row(cr + (size_t)line * cr_stride, edge->mode[8U + line], edge->alpha[8U + line], edge->beta[8U + line], edge->tc0[8U + line]);
	}
}

/*
 * Filters the 8 columns of the horizontal chroma edges of Cb and Cr, as the
 * table's chroma_edge_down entry: the rows p1 to q1 of the two planes are
 * copied side by side into one block of 16 lines.
 */
void
h264sw_deblock_chroma_down_c(
	uint8_t *cb,
	uint8_t *cr,
	size_t cb_stride,
	size_t cr_stride,
	const struct h264sw_dsp_chroma_edge *edge)
{
	uint8_t rows[4][16];
	unsigned row;

	/* Copies the four rows of each plane: rows[k] is the row k - 2 rows from the edge. */
	for (row = 0;
	     row < 4U;
	     row++) {
		memcpy(&rows[row][0], cb + ((ptrdiff_t)row - 2) * (ptrdiff_t)cb_stride, 8);
		memcpy(&rows[row][8], cr + ((ptrdiff_t)row - 2) * (ptrdiff_t)cr_stride, 8);
	}

	/* Filters the 16 lines side by side. */
	filter_chroma_lines(rows, edge);

	/* Writes back the two rows the filter may change (p0 and q0). */
	for (row = 1;
	     row < 3U;
	     row++) {
		memcpy(cb + ((ptrdiff_t)row - 2) * (ptrdiff_t)cb_stride, &rows[row][0], 8);
		memcpy(cr + ((ptrdiff_t)row - 2) * (ptrdiff_t)cr_stride, &rows[row][8], 8);
	}
}

/*
 * Gives the absolute value of a difference of two samples.
 *
 * It is made without a branch: for a sample line of noise whether the
 * difference is negative cannot be predicted, and a mispredicted branch
 * costs more than the few operations here.
 */
static int
absolute(
	int value)
{
	int negative;

	/* Finds whether the value is negative: 1 or 0. */
	negative = 0;
	if (value < 0)
		negative = 1;

	/* Negates a negative value (the complement plus one) and leaves another alone; its magnitude is far below INT_MAX here. */
	return (value ^ -negative) + negative;
}

/*
 * Clamps a filtered value to the 8-bit sample range (Clip1 for a bit depth of 8).
 *
 * The value is within 16 bits.  It is made without a branch, as absolute.
 */
static uint8_t
clip_sample(
	int16_t value)
{
	int clamped;
	int above;

	/* A value below the range becomes its lower bound: the value is kept when it is 0 or more. */
	clamped = value;
	if (value < 0)
		clamped = 0;

	/* A value above the range becomes its upper bound. */
	above = 0;
	if (clamped > DEBLOCK_SAMPLE_MAX)
		above = 1;
	clamped = clamped | -above;

	/* Succeeded: the clamped value fits a byte. */
	return (uint8_t)clamped;
}

/*
 * Gives indexA or indexB: Clip3( 0, 51, qPav + offset ) (8-454, 8-455).
 *
 * The sum is made in int64_t so that any int inputs are safe.
 */
static int
table_index(
	int qp_av,
	int offset)
{
	int64_t sum;

	/* Adds the average quantization parameter and the slice's filter offset. */
	sum = (int64_t)qp_av + (int64_t)offset;

	/* A sum below the table's first entry uses the first entry. */
	if (sum < 0)
		return 0;

	/* A sum above the table's last entry uses the last entry. */
	if (sum > DEBLOCK_INDEX_MAX)
		return DEBLOCK_INDEX_MAX;

	/* Succeeded: the sum is a table index. */
	return (int)sum;
}

/* Tells whether a macroblock is coded in an intra macroblock prediction mode. */
static int
is_intra(
	const struct h264sw_mb *mb)
{
	/* The decoder's concealed macroblocks carry only the kind. */
	if (mb->kind == H264SW_MB_I_NXN)
		return 1;
	if (mb->kind == H264SW_MB_I_4X4)
		return 1;
	if (mb->kind == H264SW_MB_I_8X8)
		return 1;
	if (mb->kind == H264SW_MB_I_16X16)
		return 1;
	if (mb->kind == H264SW_MB_I_PCM)
		return 1;

	/* The parser sets the intra flag of the motion for every intra macroblock. */
	if (mb->motion->intra != 0U)
		return 1;

	/* Succeeded: the macroblock is predicted from other pictures. */
	return 0;
}

/* Gives qPp or qPq for a luma edge: QPY of the macroblock, 0 for I_PCM (8.7.2). */
static int
luma_qp(
	const struct h264sw_mb *mb)
{
	/* An I_PCM macroblock counts as quantization parameter 0. */
	if (mb->kind == H264SW_MB_I_PCM)
		return 0;

	/* Succeeded: the macroblock's own QPY. */
	return (int)mb->qp;
}

/*
 * Gives qPp or qPq for a chroma edge from an already derived QPY (8.7.2, 8.5.8).
 *
 * component is 0 for Cb and 1 for Cr, whose offsets differ.
 */
static int
chroma_qp_from_y(
	const struct h264sw_picture_ctx *picture,
	int qp_y,
	unsigned component)
{
	int qp_i;

	/* Adds the component's offset and clips to the table (8-310, 8-311 with QpBdOffsetC 0). */
	qp_i = table_index(qp_y, picture->chroma_qp_offset[component]);

	/* Succeeded: QPC of Table 8-15. */
	return (int)h264sw_chroma_qp[qp_i];
}

/* Derives indexA, alpha, beta and the open flag from qPav and the slice's filter offsets (8-454 to 8-459). */
static void
thresholds_derive(
	struct deblock_thresholds *thresholds,
	int qp_av,
	int offset_a,
	int offset_b)
{
	int index_a;
	int index_b;
	uint8_t alpha;
	uint8_t beta;

	/* Derives indexA and indexB (8-454, 8-455) and looks up alpha' and beta' (Table 8-16). */
	index_a = table_index(qp_av, offset_a);
	index_b = table_index(qp_av, offset_b);
	alpha = deblock_alpha[index_a];
	beta = deblock_beta[index_b];

	/* Stores the thresholds and records whether both are non-zero. */
	thresholds->index_a = (uint8_t)index_a;
	thresholds->alpha = alpha;
	thresholds->beta = beta;
	thresholds->open = 0U;
	if (alpha != 0U && beta != 0U)
		thresholds->open = 1U;
}

/* Tells whether two motion vectors differ by 4 or more quarter samples in either component (8.7.2.1). */
static int
mv_differs(
	const int16_t *first,
	const int16_t *second)
{
	int horizontal;
	int vertical;

	/* Finds the absolute differences of the two components. */
	horizontal = absolute((int)first[0] - (int)second[0]);
	vertical = absolute((int)first[1] - (int)second[1]);

	/* A horizontal difference of the limit or more is a difference. */
	if (horizontal >= DEBLOCK_MV_LIMIT)
		return 1;

	/* A vertical difference of the limit or more is a difference. */
	if (vertical >= DEBLOCK_MV_LIMIT)
		return 1;

	/* Succeeded: both components are within the limit. */
	return 0;
}

/*
 * Tells whether the prediction of the partition holding p0 differs from
 * that of the partition holding q0 enough for bS 1 (8.7.2.1, frames).
 *
 * The 4x4 blocks p_blk and q_blk are luma4x4BlkIdx; the reference index
 * of a block is that of its 8x8 quadrant, the quarter of the macroblock
 * that blk / 4 names.  The reference pictures are compared by the frame id
 * each reference index named, and as a set, so the list and the position
 * in the list do not matter.
 */
static int
motion_differs(
	const struct h264sw_motion *p_motion,
	unsigned p_blk,
	const struct h264sw_motion *q_motion,
	unsigned q_blk)
{
	const int16_t *p_mv[2];
	const int16_t *q_mv[2];
	uint32_t p_ref[2];
	uint32_t q_ref[2];
	unsigned p_count;
	unsigned q_count;
	unsigned list;
	unsigned p_quad;
	unsigned q_quad;
	int same_set;
	int straight_p0;
	int straight_p1;
	int cross_p0;
	int cross_p1;
	int straight;
	int cross;

	/* Finds the quadrant of each block, which holds its reference indices. */
	p_quad = p_blk / 4U;
	q_quad = q_blk / 4U;

	/* Gathers the reference picture and vector of each list the p0 partition uses, list 0 first. */
	p_count = 0;
	for (list = 0;
	     list < 2U;
	     list++) {
		if (p_motion->ref_idx[list][p_quad] < 0)
			continue;

		/* Appends the reference picture and vector of this list. */
		p_ref[p_count] = p_motion->ref_id[list][p_quad];
		p_mv[p_count] = p_motion->mv[list][p_blk];
		p_count++;
	}

	/* Gathers the reference picture and vector of each list the q0 partition uses, list 0 first. */
	q_count = 0;
	for (list = 0;
	     list < 2U;
	     list++) {
		if (q_motion->ref_idx[list][q_quad] < 0)
			continue;

		/* Appends the reference picture and vector of this list. */
		q_ref[q_count] = q_motion->ref_id[list][q_quad];
		q_mv[q_count] = q_motion->mv[list][q_blk];
		q_count++;
	}

	/* A different number of motion vectors is a difference. */
	if (p_count != q_count)
		return 1;

	/* Two partitions that use no vector at all have nothing to differ in. */
	if (p_count == 0U)
		return 0;

	/* One vector each: the reference pictures must be the same and the vectors close. */
	if (p_count == 1U) {
		if (p_ref[0] != q_ref[0])
			return 1;

		/* Reports whether the one pair of vectors differs. */
		straight_p0 = mv_differs(p_mv[0], q_mv[0]);

		/* Succeeded: the vectors decide. */
		return straight_p0;
	}

	/* Two vectors each: the same two reference pictures, in either order, must be used. */
	same_set = 0;
	if (p_ref[0] == q_ref[0] && p_ref[1] == q_ref[1])
		same_set = 1;
	if (p_ref[0] == q_ref[1] && p_ref[1] == q_ref[0])
		same_set = 1;
	if (same_set == 0)
		return 1;

	/* Compares every pairing of a p0 vector with a q0 vector. */
	straight_p0 = mv_differs(p_mv[0], q_mv[0]);
	straight_p1 = mv_differs(p_mv[1], q_mv[1]);
	cross_p0 = mv_differs(p_mv[0], q_mv[1]);
	cross_p1 = mv_differs(p_mv[1], q_mv[0]);

	/* Two different reference pictures: each vector is compared with the one that names the same picture. */
	if (p_ref[0] != p_ref[1]) {
		if (p_ref[0] == q_ref[0]) {
			/* The lists agree on which picture comes first. */
			if (straight_p0 != 0)
				return 1;
			if (straight_p1 != 0)
				return 1;

			/* Both vectors are close, so bS is 0. */
			return 0;
		}

		/* The lists name the pictures in the opposite order. */
		if (cross_p0 != 0)
			return 1;
		if (cross_p1 != 0)
			return 1;

		/* Both crossed vectors are close, so bS is 0. */
		return 0;
	}

	/* The same picture twice: a pairing in which both vectors are close is enough for bS 0. */
	straight = 0;
	if (straight_p0 != 0 || straight_p1 != 0)
		straight = 1;
	cross = 0;
	if (cross_p0 != 0 || cross_p1 != 0)
		cross = 1;

	/* Both pairings differ: the partitions differ. */
	if (straight != 0 && cross != 0)
		return 1;

	/* Succeeded: one of the pairings is close, so the partitions do not differ. */
	return 0;
}

/*
 * Tells whether two blocks have exactly the same motion: the same lists in
 * use, the same reference picture and the same vector in each.
 *
 * Such blocks are one partition as far as bS is concerned, whether they
 * lie in one macroblock or in two, and motion_differs would answer 0 for
 * them; the exact comparison is much cheaper than gathering the motion.
 */
static int
same_motion(
	const struct h264sw_motion *p_motion,
	unsigned p_blk,
	const struct h264sw_motion *q_motion,
	unsigned q_blk)
{
	unsigned p_quad;
	unsigned q_quad;
	unsigned list;

	/* Finds the quadrant of each block, which holds its reference indices. */
	p_quad = p_blk / 4U;
	q_quad = q_blk / 4U;

	/* Compares each list: whether it is used, the reference picture and the vector. */
	for (list = 0;
	     list < 2U;
	     list++) {
		/* A list used by one block only is a difference. */
		if ((p_motion->ref_idx[list][p_quad] < 0) != (q_motion->ref_idx[list][q_quad] < 0))
			return 0;

		/* A list neither uses has nothing to compare. */
		if (p_motion->ref_idx[list][p_quad] < 0)
			continue;

		/* A different reference picture is a difference. */
		if (p_motion->ref_id[list][p_quad] != q_motion->ref_id[list][q_quad])
			return 0;

		/* A vector component that differs at all is a difference. */
		if (p_motion->mv[list][p_blk][0] != q_motion->mv[list][q_blk][0])
			return 0;
		if (p_motion->mv[list][p_blk][1] != q_motion->mv[list][q_blk][1])
			return 0;
	}

	/* Succeeded: the motion is the same. */
	return 1;
}

/*
 * Tells whether the sixteen 4x4 blocks of a macroblock have exactly the
 * same motion, so that same_motion would answer 1 for any two of them:
 * the same lists in use, the same reference picture and the same vector
 * in each.
 */
static int
motion_is_uniform(
	const struct h264sw_motion *motion)
{
	unsigned list;
	unsigned quad;
	int unused;
	int differs;

	/* Compares each list: its use and reference picture per quadrant, its vector per block. */
	for (list = 0;
	     list < 2U;
	     list++) {
		unused = motion->ref_idx[list][0] < 0;

		/* A list used by some quadrants only, or with two reference pictures, is not uniform. */
		for (quad = 1;
		     quad < 4U;
		     quad++) {
			/* The use of the list must be that of the first quadrant. */
			if ((motion->ref_idx[list][quad] < 0) != unused)
				return 0;

			/* A list in use must name the picture of the first quadrant. */
			if (unused == 0 && motion->ref_id[list][quad] != motion->ref_id[list][0])
				return 0;
		}

		/* A list no quadrant uses has no vectors to compare. */
		if (unused != 0)
			continue;

		/* Every vector equals the one before it exactly when all sixteen are the same. */
		differs = memcmp(motion->mv[list][1], motion->mv[list][0], 15U * sizeof(motion->mv[list][0]));
		if (differs != 0)
			return 0;
	}

	/* Succeeded: one motion covers the whole macroblock. */
	return 1;
}

/*
 * Derives bS (1 or 0) of one pair of inter blocks when neither carries a
 * non-zero transform coefficient (8.7.2.1, frames).
 */
static int
motion_strength(
	const struct h264sw_motion *p_motion,
	unsigned p_blk,
	const struct h264sw_motion *q_motion,
	unsigned q_blk)
{
	int vectors_equal;
	int differs;

	/* Two blocks with the same motion are one partition: bS 0 without gathering the motion. */
	vectors_equal = same_motion(p_motion, p_blk, q_motion, q_blk);
	if (vectors_equal != 0)
		return 0;

	/* Different reference pictures, a different number of vectors, or vectors that differ enough give bS 1; the rest 0. */
	differs = motion_differs(p_motion, p_blk, q_motion, q_blk);
	if (differs != 0)
		return 1;

	/* Succeeded: the partitions do not differ. */
	return 0;
}

/*
 * Packs the four segments' non-zero coefficient flags of one edge into
 * bits 0..3: bit s is 1 when either p0's or q0's 4x4 block in segment s
 * has a non-zero transform coefficient (8.7.2.1).
 */
static unsigned
edge_nonzero_mask(
	uint16_t p_nonzero,
	uint16_t q_nonzero,
	int vertical,
	const struct deblock_edge_blocks *info)
{
	unsigned combined;

	/* Shifts both macroblocks' masks onto the bit positions of edge 0's q side and combines them. */
	combined = ((unsigned)p_nonzero >> info->p_shift) | ((unsigned)q_nonzero >> info->q_shift);

	/* Packs a vertical edge's bit positions (0, 2, 8, 10) into bits 0..3. */
	if (vertical != 0)
		return (combined & 1U) | ((combined >> 1) & 2U) | ((combined >> 6) & 4U) | ((combined >> 7) & 8U);

	/* Packs a horizontal edge's bit positions (0, 1, 4, 5) into bits 0..3. */
	return (combined & 3U) | ((combined >> 2) & 0x0cU);
}

/*
 * Derives bS of the four segments of one edge (8.7.2.1, frames) whose p0
 * lies in p_mb and q0 in q_mb (the same macroblock for an internal edge).
 *
 * The caller has checked that the edge exists and tells whether either
 * side is intra, read from the kind of a macroblock and from the intra
 * flag of its motion alike.
 */
static void
edge_strengths(
	const struct h264sw_mb *p_mb,
	const struct h264sw_mb *q_mb,
	int p_intra,
	int q_intra,
	int vertical,
	unsigned edge,
	uint8_t *bs)
{
	const struct deblock_edge_blocks *info;
	unsigned orient;
	unsigned nz_mask;
	unsigned segment;
	int motion_bs;
	int strength;

	/* An intra macroblock on either side gives bS 4 on a macroblock edge and bS 3 on an internal one, in every segment. */
	if (p_intra != 0 || q_intra != 0) {
		/* Gives every segment the intra strength; the macroblock edge takes the stronger one. */
		for (segment = 0;
		     segment < 4U;
		     segment++) {
			bs[segment] = 3;
			if (edge == 0U)
				bs[segment] = 4;
		}

		/* Succeeded: an intra edge needs no look at the blocks. */
		return;
	}

	/* Extracts the four segments' combined non-zero coefficient bits only when either side has coefficients. */
	nz_mask = 0U;
	if ((p_mb->nonzero | q_mb->nonzero) != 0U) {
		orient = 0U;
		if (vertical != 0)
			orient = 1U;
		info = &deblock_edge_table[orient][edge];
		nz_mask = edge_nonzero_mask(p_mb->nonzero, q_mb->nonzero, vertical, info);

		/* When all four segments touch a non-zero coefficient block, every segment gets bS 2 without reading motion. */
		if (nz_mask == 0x0fU) {
			bs[0] = 2;
			bs[1] = 2;
			bs[2] = 2;
			bs[3] = 2;
			return;
		}
	}

	/* When both macroblocks move as one, one motion comparison covers every segment without coefficients. */
	if (p_mb->uniform != 0U && q_mb->uniform != 0U) {
		motion_bs = 0;
		if (p_mb != q_mb)
			motion_bs = motion_strength(p_mb->motion, 0U, q_mb->motion, 0U);

		/* With no non-zero coefficients along this edge, all four segments take that motion bS. */
		if (nz_mask == 0U) {
			bs[0] = (uint8_t)motion_bs;
			bs[1] = (uint8_t)motion_bs;
			bs[2] = (uint8_t)motion_bs;
			bs[3] = (uint8_t)motion_bs;
			return;
		}

		/* Segments with a coefficient get bS 2 and the remaining segments take the single motion result. */
		for (segment = 0U;
		     segment < 4U;
		     segment++) {
			bs[segment] = (uint8_t)motion_bs;
			if ((nz_mask & (1U << segment)) != 0U)
				bs[segment] = 2;
		}

		/* Succeeded: all four segments derived from one motion comparison. */
		return;
	}

	/* Looks up the block indices of this edge for the per-segment motion comparison. */
	orient = 0U;
	if (vertical != 0)
		orient = 1U;
	info = &deblock_edge_table[orient][edge];

	/* Derives bS of each 4-sample segment along the edge, reading motion only where no coefficient bit is set. */
	for (segment = 0U;
	     segment < 4U;
	     segment++) {
		/* A non-zero coefficient on either side gives bS 2. */
		if ((nz_mask & (1U << segment)) != 0U) {
			bs[segment] = 2;
			continue;
		}

		/* Compares the motion of the two blocks when neither has a coefficient. */
		strength = motion_strength(p_mb->motion, info->p_blk[segment], q_mb->motion, info->q_blk[segment]);
		bs[segment] = (uint8_t)strength;
	}
}

/*
 * Derives what the filter loops need of one edge (8.7.2.2): thresholds,
 * and the mode and tC0 of each line.
 *
 * bs holds the four segment strengths, lines_per_segment is how many lines
 * each segment covers (4 for luma, 2 for 4:2:0 chroma), and thresholds
 * holds the precomputed indexA, alpha, beta and open flag.  A strength
 * above 4 is taken as 4.  An edge with alpha or beta 0 is inactive: the
 * test of filterSamplesFlag needs a difference below it (8-460).
 */
static void
edge_prepare(
	struct h264sw_dsp_edge *edge,
	const uint8_t *bs,
	unsigned lines_per_segment,
	const struct deblock_thresholds *thresholds)
{
	unsigned segment;
	int index_a;
	int strength;
	int mode;
	int tc0;

	/* Starts as an edge that no line can change. */
	edge->active = 0;
	edge->normal = 0;
	edge->strong = 0;

	/* A threshold of 0 lets no line through. */
	if (thresholds->open == 0U)
		return;

	/* An edge whose segments all have bS 0 changes nothing. */
	if ((bs[0] | bs[1] | bs[2] | bs[3]) == 0U)
		return;

	/* Copies the precomputed thresholds of this edge group. */
	edge->alpha = thresholds->alpha;
	edge->beta = thresholds->beta;
	index_a = (int)thresholds->index_a;

	/* Gives each segment's lines their mode and tC0 (Table 8-17 for the strengths below 4). */
	for (segment = 0;
	     segment < 4U;
	     segment++) {
		/* Treats a strength above the strongest as the strongest. */
		strength = bs[segment];
		if (strength > DEBLOCK_BS_STRONG)
			strength = DEBLOCK_BS_STRONG;

		/* A segment with bS 0 is left alone. */
		mode = H264SW_DSP_LINE_OFF;
		tc0 = 0;
		if (strength == DEBLOCK_BS_STRONG) {
			/* The strength 4 uses the strong filter, which has no tC0. */
			mode = H264SW_DSP_LINE_STRONG;
			edge->active = 1;
			edge->strong = 1;
		} else if (strength != 0) {
			/* The strengths below 4 use the normal filter with tC0 of the table. */
			mode = H264SW_DSP_LINE_NORMAL;
			tc0 = deblock_tc0[strength - 1][index_a];
			edge->active = 1;
			edge->normal = 1;
		}

		/* Gives the segment's lines the mode and tC0: four lines of a luma segment, two of a chroma one. */
		if (lines_per_segment == 4U) {
			memset(&edge->mode[segment * 4U], mode, 4);
			memset(&edge->tc0[segment * 4U], tc0, 4);
		} else {
			memset(&edge->mode[segment * 2U], mode, 2);
			memset(&edge->tc0[segment * 2U], tc0, 2);
		}
	}
}

/* Gives the absolute difference of two samples. */
static uint8_t
sample_distance(
	uint8_t first,
	uint8_t second)
{
	/* The larger sample minus the smaller one. */
	if (first > second)
		return (uint8_t)(first - second);

	/* Succeeded: the other way round. */
	return (uint8_t)(second - first);
}

/* Clamps a value to the range low..high (Clip3), in 16 bits. */
static int16_t
clip_signed(
	int16_t value,
	int16_t low,
	int16_t high)
{
	/* A value below the range becomes its lower bound. */
	if (value < low)
		return low;

	/* A value above the range becomes its upper bound. */
	if (value > high)
		return high;

	/* Succeeded: the value is inside the range. */
	return value;
}

/*
 * Filters the 16 lines of a luma edge (8.7.2.3 and 8.7.2.4).
 *
 * rows[0..7][line] are p3 p2 p1 p0 q0 q1 q2 q3 of each line, so a loop
 * over the lines reads and writes consecutive bytes.  The work is split
 * into short loops of a fixed count over the 16 lines, each producing one
 * kind of result into an array, and loops that take each line's result
 * from the filter it uses: no line depends on another, and the loops are
 * short enough that the compiler runs them on 8-bit and 16-bit lanes
 * instead of widening every sample.  Only the passes the edge needs run.
 * A line that the thresholds do not let through (8-460) keeps its samples.
 */
static void
filter_luma_lines(
	uint8_t (*rows)[16],
	const struct h264sw_dsp_edge *edge)
{
	uint8_t use_normal[16];
	uint8_t use_strong[16];
	uint8_t flat_p[16];
	uint8_t flat_q[16];
	uint8_t wide_p[16];
	uint8_t wide_q[16];
	uint8_t normal_p0[16];
	uint8_t normal_q0[16];
	uint8_t normal_p1[16];
	uint8_t normal_q1[16];
	uint8_t narrow_p0[16];
	uint8_t narrow_q0[16];
	uint8_t wide_p0[16];
	uint8_t wide_p1[16];
	uint8_t wide_p2[16];
	uint8_t wide_q0[16];
	uint8_t wide_q1[16];
	uint8_t wide_q2[16];
	uint8_t alpha;
	uint8_t beta;
	uint8_t gap_limit;
	uint8_t p0;
	uint8_t p1;
	uint8_t p2;
	uint8_t q0;
	uint8_t q1;
	uint8_t q2;
	uint8_t mode;
	uint8_t tc0;
	uint8_t step;
	uint8_t p_slope;
	uint8_t q_slope;
	uint8_t p_flatness;
	uint8_t q_flatness;
	uint8_t on;
	uint8_t new_sample;
	unsigned sum;
	int16_t tc;
	int16_t unclipped;
	int16_t delta;
	int16_t average;
	int line;

	/* Takes the thresholds of the edge: alpha' and beta' (8-456 to 8-459), and the largest step the strong filter takes (8-476, 8-483). */
	alpha = edge->alpha;
	beta = edge->beta;
	gap_limit = (uint8_t)((alpha >> 2) + 2);

	/* Decides for each line which filter it takes and how flat each side is (8-460, 8-463, 8-464). */
	for (line = 0;
	     line < 16;
	     line++) {
		/* Reads the samples that decide and the line's mode. */
		p2 = rows[1][line];
		p1 = rows[2][line];
		p0 = rows[3][line];
		q0 = rows[4][line];
		q1 = rows[5][line];
		q2 = rows[6][line];
		mode = edge->mode[line];

		/* Lets the line through unless its strength is 0 or the step looks like a picture detail rather than a coding artifact (8-460). */
		step = sample_distance(p0, q0);
		p_slope = sample_distance(p1, p0);
		q_slope = sample_distance(q1, q0);
		on = 1;
		if (mode == H264SW_DSP_LINE_OFF)
			on = 0;
		if (step >= alpha)
			on = 0;
		if (p_slope >= beta)
			on = 0;
		if (q_slope >= beta)
			on = 0;

		/* Finds how flat each side is next to the edge (8-463, 8-464). */
		p_flatness = sample_distance(p2, p0);
		q_flatness = sample_distance(q2, q0);
		flat_p[line] = 0;
		if (p_flatness < beta)
			flat_p[line] = 1;
		flat_q[line] = 0;
		if (q_flatness < beta)
			flat_q[line] = 1;

		/* Takes the normal filter for bS 1 to 3 and the strong one for bS 4. */
		use_normal[line] = 0;
		if (on != 0 && mode == H264SW_DSP_LINE_NORMAL)
			use_normal[line] = 1;
		use_strong[line] = 0;
		if (on != 0 && mode == H264SW_DSP_LINE_STRONG)
			use_strong[line] = 1;

		/* The strong filter changes three samples of a side when that side is flat and the step is small (8-476, 8-483). */
		wide_p[line] = 0;
		if (step < gap_limit && flat_p[line] != 0)
			wide_p[line] = 1;
		wide_q[line] = 0;
		if (step < gap_limit && flat_q[line] != 0)
			wide_q[line] = 1;
	}

	/* Filters the lines with bS 1 to 3 (8.7.2.3), when there are any. */
	if (edge->normal != 0) {
		/* Moves p0 and q0 toward each other by the step's eighth, clipped to tC (8-465 to 8-469). */
		for (line = 0;
		     line < 16;
		     line++) {
			p1 = rows[2][line];
			p0 = rows[3][line];
			q0 = rows[4][line];
			q1 = rows[5][line];

			/* tC grows by one for each flat side (8-465); the bias makes the shift of a negative value round toward minus infinity. */
			tc = (int16_t)(edge->tc0[line] + flat_p[line] + flat_q[line]);
			unclipped = (int16_t)(((uint16_t)((q0 - p0) * 4 + (p1 - q1) + 4 + DEBLOCK_BIAS_8) >> 3) - DEBLOCK_BIAS_8 / 8);
			delta = clip_signed(unclipped, (int16_t)-tc, tc);
			normal_p0[line] = clip_sample((int16_t)(p0 + delta));
			normal_q0[line] = clip_sample((int16_t)(q0 - delta));
		}

		/* Moves p1 as well when the p side is flat, by at most tC0 (8-470, 8-471). */
		for (line = 0;
		     line < 16;
		     line++) {
			p2 = rows[1][line];
			p1 = rows[2][line];
			p0 = rows[3][line];
			q0 = rows[4][line];
			tc0 = edge->tc0[line];
			average = (int16_t)((p0 + q0 + 1) >> 1);
			unclipped = (int16_t)(((uint16_t)(p2 + average - p1 * 2 + DEBLOCK_BIAS_2) >> 1) - DEBLOCK_BIAS_2 / 2);
			delta = clip_signed(unclipped, (int16_t)-tc0, (int16_t)tc0);
			normal_p1[line] = clip_sample((int16_t)(p1 + delta));
		}

		/* Moves q1 as well when the q side is flat (8-472, 8-473). */
		for (line = 0;
		     line < 16;
		     line++) {
			q2 = rows[6][line];
			q1 = rows[5][line];
			p0 = rows[3][line];
			q0 = rows[4][line];
			tc0 = edge->tc0[line];
			average = (int16_t)((p0 + q0 + 1) >> 1);
			unclipped = (int16_t)(((uint16_t)(q2 + average - q1 * 2 + DEBLOCK_BIAS_2) >> 1) - DEBLOCK_BIAS_2 / 2);
			delta = clip_signed(unclipped, (int16_t)-tc0, (int16_t)tc0);
			normal_q1[line] = clip_sample((int16_t)(q1 + delta));
		}

		/* Takes the results for the lines that use the normal filter, one row at a time; p1 and q1 change only on a flat side. */
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[2][line];
			if (use_normal[line] != 0 && flat_p[line] != 0)
				new_sample = normal_p1[line];
			rows[2][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[3][line];
			if (use_normal[line] != 0)
				new_sample = normal_p0[line];
			rows[3][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[4][line];
			if (use_normal[line] != 0)
				new_sample = normal_q0[line];
			rows[4][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[5][line];
			if (use_normal[line] != 0 && flat_q[line] != 0)
				new_sample = normal_q1[line];
			rows[5][line] = new_sample;
		}
	}

	/* Filters the lines with bS 4 (8.7.2.4), when there are any; their samples are still as they were, a line using only one of the two filters. */
	if (edge->strong != 0) {
		/* The p0 and q0 of a side that is not wide: they take the neighbour on their own side and one beyond (8-482, 8-489). */
		for (line = 0;
		     line < 16;
		     line++) {
			sum = (unsigned)rows[2][line] * 2U + rows[3][line] + rows[5][line] + 2U;
			narrow_p0[line] = (uint8_t)(sum >> 2);
			sum = (unsigned)rows[5][line] * 2U + rows[4][line] + rows[2][line] + 2U;
			narrow_q0[line] = (uint8_t)(sum >> 2);
		}

		/* The three samples of a wide p side (8-477 to 8-479). */
		for (line = 0;
		     line < 16;
		     line++) {
			sum = (unsigned)rows[1][line] + rows[2][line] * 2U + rows[3][line] * 2U + rows[4][line] * 2U + rows[5][line] + 4U;
			wide_p0[line] = (uint8_t)(sum >> 3);
		}
		for (line = 0;
		     line < 16;
		     line++) {
			sum = (unsigned)rows[1][line] + rows[2][line] + rows[3][line] + rows[4][line] + 2U;
			wide_p1[line] = (uint8_t)(sum >> 2);
		}
		for (line = 0;
		     line < 16;
		     line++) {
			sum = (unsigned)rows[0][line] * 2U + rows[1][line] * 3U + rows[2][line] + rows[3][line] + rows[4][line] + 4U;
			wide_p2[line] = (uint8_t)(sum >> 3);
		}

		/* The three samples of a wide q side (8-484 to 8-486). */
		for (line = 0;
		     line < 16;
		     line++) {
			sum = (unsigned)rows[2][line] + rows[3][line] * 2U + rows[4][line] * 2U + rows[5][line] * 2U + rows[6][line] + 4U;
			wide_q0[line] = (uint8_t)(sum >> 3);
		}
		for (line = 0;
		     line < 16;
		     line++) {
			sum = (unsigned)rows[3][line] + rows[4][line] + rows[5][line] + rows[6][line] + 2U;
			wide_q1[line] = (uint8_t)(sum >> 2);
		}
		for (line = 0;
		     line < 16;
		     line++) {
			sum = (unsigned)rows[7][line] * 2U + rows[6][line] * 3U + rows[5][line] + rows[4][line] + rows[3][line] + 4U;
			wide_q2[line] = (uint8_t)(sum >> 3);
		}

		/* Takes the results for the lines that use the strong filter, one row at a time; p2 and p1 change on a wide p side only, p0 on every side in the filter of its width. */
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[1][line];
			if (use_strong[line] != 0 && wide_p[line] != 0)
				new_sample = wide_p2[line];
			rows[1][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[2][line];
			if (use_strong[line] != 0 && wide_p[line] != 0)
				new_sample = wide_p1[line];
			rows[2][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[3][line];
			if (use_strong[line] != 0)
				new_sample = narrow_p0[line];
			rows[3][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[3][line];
			if (use_strong[line] != 0 && wide_p[line] != 0)
				new_sample = wide_p0[line];
			rows[3][line] = new_sample;
		}

		/* The q side the same way. */
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[4][line];
			if (use_strong[line] != 0)
				new_sample = narrow_q0[line];
			rows[4][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[4][line];
			if (use_strong[line] != 0 && wide_q[line] != 0)
				new_sample = wide_q0[line];
			rows[4][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[5][line];
			if (use_strong[line] != 0 && wide_q[line] != 0)
				new_sample = wide_q1[line];
			rows[5][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[6][line];
			if (use_strong[line] != 0 && wide_q[line] != 0)
				new_sample = wide_q2[line];
			rows[6][line] = new_sample;
		}
	}
}

/*
 * Copies the 16 lines of an active luma edge into a block, filters them and
 * writes back the samples that may change.
 *
 * q0, across and along are as for h264sw_deblock_luma_edge.  The samples p3
 * and q3 are read only when a line has bS 4.
 */
static void
filter_luma_block(
	uint8_t *q0,
	ptrdiff_t across,
	ptrdiff_t along,
	const struct h264sw_dsp_edge *edge)
{
	uint8_t block[8][16];
	uint8_t *source;
	unsigned row;
	unsigned line;

	/* Copies the lines of the edge into a block, row 0 being p3 and row 7 being q3; p3 and q3 only matter to bS 4. */
	for (row = 0;
	     row < 8U;
	     row++) {
		/* Leaves p3 and q3 out when no line has bS 4: they are given the value of the next sample inwards. */
		if (row == 0U && edge->strong == 0)
			continue;
		if (row == 7U && edge->strong == 0)
			continue;

		/* Finds the first sample of this row: p3 is four samples before q0 across the edge. */
		source = q0 + ((ptrdiff_t)row - 4) * across;

		/* A row that lies along the picture's rows is copied whole, any other is gathered. */
		if (along == 1) {
			memcpy(block[row], source, 16);
		} else {
			for (line = 0;
			     line < 16U;
			     line++) {
				block[row][line] = source[(ptrdiff_t)line * along];
			}
		}
	}

	/* Fills p3 and q3 for an edge without bS 4, where the filter ignores them. */
	if (edge->strong == 0) {
		memcpy(block[0], block[1], 16);
		memcpy(block[7], block[6], 16);
	}

	/* Filters the 16 lines side by side. */
	filter_luma_lines(block, edge);

	/* Writes the six rows the filter may change (p2 to q2) back. */
	for (row = 1;
	     row < 7U;
	     row++) {
		source = q0 + ((ptrdiff_t)row - 4) * across;
		if (along == 1) {
			memcpy(source, block[row], 16);
		} else {
			for (line = 0;
			     line < 16U;
			     line++) {
				source[(ptrdiff_t)line * along] = block[row][line];
			}
		}
	}
}

/*
 * Puts the lines of the Cb edge and of the Cr edge side by side as the 16
 * lines of one chroma filter loop: lines 0 to 7 are Cb's, 8 to 15 Cr's.
 *
 * cr is NULL for an edge of one component, whose lines 8 to 15 are then
 * left alone.  A component whose edge is not active is left alone too.
 * Each line carries its own thresholds, which differ between the two
 * components.
 */
static void
chroma_pair(
	struct h264sw_dsp_chroma_edge *pair,
	const struct h264sw_dsp_edge *cb,
	const struct h264sw_dsp_edge *cr)
{
	unsigned line;
	unsigned half;
	const struct h264sw_dsp_edge *source;

	/* Starts without lines for either filter. */
	pair->normal = 0;
	pair->strong = 0;

	/* Fills each half from its component's edge, or with lines that are left alone. */
	for (half = 0;
	     half < 2U;
	     half++) {
		/* Finds the component's edge: Cb for the first half, Cr for the second. */
		source = cb;
		if (half == 1U)
			source = cr;

		/* A missing or inactive component leaves its lines alone. */
		if (source == NULL || source->active == 0) {
			for (line = 0;
			     line < 8U;
			     line++) {
				pair->mode[half * 8U + line] = H264SW_DSP_LINE_OFF;
				pair->tc0[half * 8U + line] = 0;
				pair->alpha[half * 8U + line] = 0;
				pair->beta[half * 8U + line] = 0;
			}
			continue;
		}

		/* Takes over which filters the component's lines use. */
		if (source->normal != 0)
			pair->normal = 1;
		if (source->strong != 0)
			pair->strong = 1;

		/* Copies the component's lines and gives each its thresholds. */
		for (line = 0;
		     line < 8U;
		     line++) {
			pair->mode[half * 8U + line] = source->mode[line];
			pair->tc0[half * 8U + line] = source->tc0[line];
			pair->alpha[half * 8U + line] = source->alpha;
			pair->beta[half * 8U + line] = source->beta;
		}
	}
}

/*
 * Filters the 16 lines of a chroma edge pair (8.7.2.3 and 8.7.2.4 with chromaStyleFilteringFlag 1).
 *
 * rows[0..3][line] are p1 p0 q0 q1 of each line.  Built as
 * filter_luma_lines is, but only p0 and q0 change and tC is tC0 + 1 (8-466).
 */
static void
filter_chroma_lines(
	uint8_t (*rows)[16],
	const struct h264sw_dsp_chroma_edge *edge)
{
	uint8_t use_normal[16];
	uint8_t use_strong[16];
	uint8_t normal_p0[16];
	uint8_t normal_q0[16];
	uint8_t strong_p0[16];
	uint8_t strong_q0[16];
	uint8_t p0;
	uint8_t p1;
	uint8_t q0;
	uint8_t q1;
	uint8_t mode;
	uint8_t step;
	uint8_t p_slope;
	uint8_t q_slope;
	uint8_t on;
	uint8_t new_sample;
	unsigned sum;
	int16_t tc;
	int16_t unclipped;
	int16_t delta;
	int line;

	/* Decides for each line which filter it takes (8-460). */
	for (line = 0;
	     line < 16;
	     line++) {
		/* Reads the four samples of the line and its mode. */
		p1 = rows[0][line];
		p0 = rows[1][line];
		q0 = rows[2][line];
		q1 = rows[3][line];
		mode = edge->mode[line];

		/* Lets the line through unless its strength is 0 or the step looks like a picture detail rather than a coding artifact (8-460). */
		step = sample_distance(p0, q0);
		p_slope = sample_distance(p1, p0);
		q_slope = sample_distance(q1, q0);
		on = 1;
		if (mode == H264SW_DSP_LINE_OFF)
			on = 0;
		if (step >= edge->alpha[line])
			on = 0;
		if (p_slope >= edge->beta[line])
			on = 0;
		if (q_slope >= edge->beta[line])
			on = 0;

		/* Takes the normal filter for bS 1 to 3 and the strong one for bS 4. */
		use_normal[line] = 0;
		if (on != 0 && mode == H264SW_DSP_LINE_NORMAL)
			use_normal[line] = 1;
		use_strong[line] = 0;
		if (on != 0 && mode == H264SW_DSP_LINE_STRONG)
			use_strong[line] = 1;
	}

	/* Filters the lines with bS 1 to 3, when there are any: p0 and q0 move toward each other, clipped to tC0 + 1 (8-466 to 8-469). */
	if (edge->normal != 0) {
		/* Works out the new p0 and q0; the bias makes the shift of a negative value round toward minus infinity. */
		for (line = 0;
		     line < 16;
		     line++) {
			p1 = rows[0][line];
			p0 = rows[1][line];
			q0 = rows[2][line];
			q1 = rows[3][line];
			tc = (int16_t)(edge->tc0[line] + 1);
			unclipped = (int16_t)(((uint16_t)((q0 - p0) * 4 + (p1 - q1) + 4 + DEBLOCK_BIAS_8) >> 3) - DEBLOCK_BIAS_8 / 8);
			delta = clip_signed(unclipped, (int16_t)-tc, tc);
			normal_p0[line] = clip_sample((int16_t)(p0 + delta));
			normal_q0[line] = clip_sample((int16_t)(q0 - delta));
		}

		/* Takes them for the lines that use the normal filter, one row at a time. */
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[1][line];
			if (use_normal[line] != 0)
				new_sample = normal_p0[line];
			rows[1][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[2][line];
			if (use_normal[line] != 0)
				new_sample = normal_q0[line];
			rows[2][line] = new_sample;
		}
	}

	/* Filters the lines with bS 4, when there are any: the 3-tap averages (8-480, 8-487); their samples are still as they were. */
	if (edge->strong != 0) {
		/* Works out the new p0 and q0. */
		for (line = 0;
		     line < 16;
		     line++) {
			sum = (unsigned)rows[0][line] * 2U + rows[1][line] + rows[3][line] + 2U;
			strong_p0[line] = (uint8_t)(sum >> 2);
			sum = (unsigned)rows[3][line] * 2U + rows[2][line] + rows[0][line] + 2U;
			strong_q0[line] = (uint8_t)(sum >> 2);
		}

		/* Takes them for the lines that use the strong filter, one row at a time. */
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[1][line];
			if (use_strong[line] != 0)
				new_sample = strong_p0[line];
			rows[1][line] = new_sample;
		}
		for (line = 0;
		     line < 16;
		     line++) {
			new_sample = rows[2][line];
			if (use_strong[line] != 0)
				new_sample = strong_q0[line];
			rows[2][line] = new_sample;
		}
	}
}

/*
 * Tells whether a picture's arrays are consistent enough to filter.
 *
 * The macroblock grid must match size_mbs, the planes must exist and
 * hold the grid, and the slice array must hold the slices counted.
 */
static int
picture_is_usable(
	const struct h264sw_picture_ctx *picture)
{
	const struct h264sw_frame *frame;
	unsigned luma_width;
	unsigned luma_height;

	/* Refuses a missing picture. */
	if (picture == NULL)
		return 0;

	/* Refuses missing arrays. */
	if (picture->mbs == NULL)
		return 0;
	if (picture->slices == NULL)
		return 0;
	if (picture->frame == NULL)
		return 0;

	/* Refuses a grid of no macroblocks or beyond the decoder's limits. */
	if (picture->width_mbs == 0U)
		return 0;
	if (picture->height_mbs == 0U)
		return 0;
	if (picture->width_mbs > H264SW_MAX_SIDE_MBS)
		return 0;
	if (picture->height_mbs > H264SW_MAX_SIDE_MBS)
		return 0;

	/* Refuses a macroblock count that is not the grid's. */
	if (picture->size_mbs != picture->width_mbs * picture->height_mbs)
		return 0;

	/* Refuses more slices than the array holds. */
	if (picture->slice_count > picture->slice_capacity)
		return 0;

	/* Finds the luma size the grid needs. */
	frame = picture->frame;
	luma_width = picture->width_mbs * 16U;
	luma_height = picture->height_mbs * 16U;

	/* Refuses a frame smaller than the grid. */
	if (frame->width < luma_width)
		return 0;
	if (frame->height < luma_height)
		return 0;

	/* Refuses planes that are missing. */
	if (frame->plane[0] == NULL)
		return 0;
	if (frame->plane[1] == NULL)
		return 0;
	if (frame->plane[2] == NULL)
		return 0;

	/* Refuses rows too short for the grid or too long for the pointer arithmetic. */
	if (frame->stride[0] < luma_width)
		return 0;
	if (frame->stride[1] < luma_width / 2U)
		return 0;
	if (frame->stride[2] < luma_width / 2U)
		return 0;
	if (frame->stride[0] > DEBLOCK_STRIDE_MAX)
		return 0;
	if (frame->stride[1] > DEBLOCK_STRIDE_MAX)
		return 0;
	if (frame->stride[2] > DEBLOCK_STRIDE_MAX)
		return 0;

	/* Succeeded: the picture can be filtered. */
	return 1;
}

/*
 * Tells whether the edge shared with a neighbouring macroblock is filtered (8.7, steps 2.c and 2.d).
 *
 * The neighbour must be a decoded macroblock of a recorded slice; with
 * disable_deblocking_filter_idc 2 it must also be in the current
 * macroblock's slice (another slice's macroblock is "not available").
 */
static int
neighbour_is_filtered(
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_mb *q_mb,
	const struct h264sw_mb *neighbour,
	unsigned idc)
{
	/* A neighbour that was never decoded cannot be filtered against. */
	if (neighbour->slice < 0)
		return 0;

	/* A neighbour whose slice is not recorded cannot be trusted. */
	if ((uint32_t)neighbour->slice >= picture->slice_count)
		return 0;

	/* With idc 2 a neighbour in another slice is not available. */
	if (idc == 2U && neighbour->slice != q_mb->slice)
		return 0;

	/* Succeeded: the edge is filtered. */
	return 1;
}

/*
 * Derives the Cb and Cr thresholds of all three edge groups from the QPY
 * values already saved in mb (8.7.2.2).
 *
 * Borders that are not filtered stay closed.  When both chroma components
 * carry the same chroma_qp_index_offset, Cr copies Cb's thresholds.
 */
static void
macroblock_prepare_chroma_thresholds(
	struct deblock_mb *mb)
{
	const struct h264sw_picture_ctx *picture;
	unsigned component;
	unsigned plane;
	int offset_a;
	int offset_b;
	int qp_av;
	int qpc_q;
	int qpc_left;
	int qpc_top;

	/* Marks unfiltered chroma borders closed before filling the filtered ones. */
	picture = mb->picture;
	offset_a = mb->slice->filter_offset_a;
	offset_b = mb->slice->filter_offset_b;
	mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_CB].open = 0U;
	mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_CB].open = 0U;
	mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_CR].open = 0U;
	mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_CR].open = 0U;

	/* Derives Cb and Cr thresholds from the saved QPY values; Cr copies Cb when both use the same chroma offset. */
	for (component = 0U;
	     component < 2U;
	     component++) {
		plane = DEBLOCK_PLANE_CB + component;
		if (component == 1U && picture->chroma_qp_offset[1] == picture->chroma_qp_offset[0]) {
			mb->thresholds[DEBLOCK_GROUP_INTERNAL][DEBLOCK_PLANE_CR] = mb->thresholds[DEBLOCK_GROUP_INTERNAL][DEBLOCK_PLANE_CB];
			if (mb->filter_left != 0)
				mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_CR] = mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_CB];
			if (mb->filter_top != 0)
				mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_CR] = mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_CB];
			break;
		}

		/* Internal chroma edges use the macroblock's own QPC. */
		qpc_q = chroma_qp_from_y(picture, mb->qp_q, component);
		thresholds_derive(&mb->thresholds[DEBLOCK_GROUP_INTERNAL][plane], qpc_q, offset_a, offset_b);

		/* Left chroma border averages with the left neighbour's QPC. */
		if (mb->filter_left != 0) {
			if (mb->qp_left == mb->qp_q) {
				mb->thresholds[DEBLOCK_GROUP_LEFT][plane] = mb->thresholds[DEBLOCK_GROUP_INTERNAL][plane];
			} else {
				qpc_left = chroma_qp_from_y(picture, mb->qp_left, component);
				if (qpc_left == qpc_q) {
					mb->thresholds[DEBLOCK_GROUP_LEFT][plane] = mb->thresholds[DEBLOCK_GROUP_INTERNAL][plane];
				} else {
					qp_av = (qpc_left + qpc_q + 1) >> 1;
					thresholds_derive(&mb->thresholds[DEBLOCK_GROUP_LEFT][plane], qp_av, offset_a, offset_b);
				}
			}
		}

		/* Top chroma border averages with the upper neighbour's QPC. */
		if (mb->filter_top != 0) {
			if (mb->qp_top == mb->qp_q) {
				mb->thresholds[DEBLOCK_GROUP_TOP][plane] = mb->thresholds[DEBLOCK_GROUP_INTERNAL][plane];
			} else {
				qpc_top = chroma_qp_from_y(picture, mb->qp_top, component);
				if (qpc_top == qpc_q) {
					mb->thresholds[DEBLOCK_GROUP_TOP][plane] = mb->thresholds[DEBLOCK_GROUP_INTERNAL][plane];
				} else {
					qp_av = (qpc_top + qpc_q + 1) >> 1;
					thresholds_derive(&mb->thresholds[DEBLOCK_GROUP_TOP][plane], qp_av, offset_a, offset_b);
				}
			}
		}
	}

	/* Records that the chroma thresholds are ready for filtering. */
	mb->chroma_ready = 1;
}

/*
 * Derives the luma thresholds of all three edge groups (left border, top
 * border and internal edges) once per macroblock (8.7.2.2).
 *
 * When every filtered group is already open on luma, chroma thresholds are
 * deferred until a chroma edge has a non-zero bS; otherwise chroma
 * thresholds are derived immediately so each group's open flag and the
 * macroblock's quiet check reflect all three planes.  Returns 1 when at
 * least one edge group is open, or 0 when every edge is closed.
 */
static int
macroblock_prepare_thresholds(
	struct deblock_mb *mb)
{
	int offset_a;
	int offset_b;
	int qp_av;
	int luma_all_open;

	/* Derives luma thresholds: internal edges use the macroblock's own QPY. */
	mb->chroma_ready = 0;
	offset_a = mb->slice->filter_offset_a;
	offset_b = mb->slice->filter_offset_b;
	mb->qp_q = luma_qp(mb->q_mb);
	mb->qp_left = mb->qp_q;
	mb->qp_top = mb->qp_q;
	thresholds_derive(&mb->thresholds[DEBLOCK_GROUP_INTERNAL][DEBLOCK_PLANE_LUMA], mb->qp_q, offset_a, offset_b);

	/* Derives the left border's luma thresholds, reusing the internal ones when both macroblocks share QPY. */
	mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_LUMA].open = 0U;
	if (mb->filter_left != 0) {
		mb->qp_left = luma_qp(mb->left_mb);
		if (mb->qp_left == mb->qp_q) {
			mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_LUMA] = mb->thresholds[DEBLOCK_GROUP_INTERNAL][DEBLOCK_PLANE_LUMA];
		} else {
			qp_av = (mb->qp_left + mb->qp_q + 1) >> 1;
			thresholds_derive(&mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_LUMA], qp_av, offset_a, offset_b);
		}
	}

	/* Derives the top border's luma thresholds the same way. */
	mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_LUMA].open = 0U;
	if (mb->filter_top != 0) {
		mb->qp_top = luma_qp(mb->top_mb);
		if (mb->qp_top == mb->qp_q) {
			mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_LUMA] = mb->thresholds[DEBLOCK_GROUP_INTERNAL][DEBLOCK_PLANE_LUMA];
		} else {
			qp_av = (mb->qp_top + mb->qp_q + 1) >> 1;
			thresholds_derive(&mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_LUMA], qp_av, offset_a, offset_b);
		}
	}

	/* Checks whether luma alone already opens every filtered edge group of the macroblock. */
	mb->internal_luma_open = (int)mb->thresholds[DEBLOCK_GROUP_INTERNAL][DEBLOCK_PLANE_LUMA].open;
	luma_all_open = 1;
	if (mb->internal_luma_open == 0)
		luma_all_open = 0;
	if (mb->filter_left != 0 && mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_LUMA].open == 0U)
		luma_all_open = 0;
	if (mb->filter_top != 0 && mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_LUMA].open == 0U)
		luma_all_open = 0;

	/* When luma opens every filtered group, chroma thresholds can wait until chroma edges need them. */
	if (luma_all_open != 0) {
		mb->left_open = mb->filter_left;
		mb->top_open = mb->filter_top;
		mb->internal_open = 1;
		return 1;
	}

	/* Some group is closed on luma: derives chroma thresholds now to see whether Cb or Cr opens it. */
	macroblock_prepare_chroma_thresholds(mb);

	/* Summarises whether any plane opens the left border, top border or internal edges. */
	mb->left_open = 0;
	if ((mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_LUMA].open |
	     mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_CB].open |
	     mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_CR].open) != 0U)
		mb->left_open = 1;

	mb->top_open = 0;
	if ((mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_LUMA].open |
	     mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_CB].open |
	     mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_CR].open) != 0U)
		mb->top_open = 1;

	mb->internal_open = 0;
	if ((mb->thresholds[DEBLOCK_GROUP_INTERNAL][DEBLOCK_PLANE_LUMA].open |
	     mb->thresholds[DEBLOCK_GROUP_INTERNAL][DEBLOCK_PLANE_CB].open |
	     mb->thresholds[DEBLOCK_GROUP_INTERNAL][DEBLOCK_PLANE_CR].open) != 0U)
		mb->internal_open = 1;

	/* Leaves the macroblock alone when every edge group is closed on every plane. */
	if (mb->left_open == 0 && mb->top_open == 0 && mb->internal_open == 0)
		return 0;

	/* Succeeded: at least one edge group has non-zero thresholds. */
	return 1;
}

/*
 * Derives bS of every edge of the macroblock once (8.7.2.1).
 *
 * They depend only on the macroblocks, not on the samples the filter
 * changes, and the chroma edges take the luma edges' strengths.  An edge
 * group whose thresholds are closed on every plane that uses its strengths
 * keeps bS 0, and so do the internal edges at 4 and 12 samples of a
 * macroblock with 8x8 transform blocks.  Whether each macroblock is intra
 * is read once, not once per edge.
 */
static void
macroblock_strengths(
	struct deblock_mb *mb)
{
	const struct h264sw_mb *q_mb;
	unsigned edge;
	int q_intra;
	int p_intra;
	int uniform;

	/* Starts from bS 0 everywhere. */
	memset(mb->vertical_bs, 0, sizeof(mb->vertical_bs));
	memset(mb->horizontal_bs, 0, sizeof(mb->horizontal_bs));

	/* Reads whether the macroblock itself is intra. */
	q_mb = mb->q_mb;
	q_intra = is_intra(q_mb);

	/* Derives the left macroblock edge against the left neighbour when any plane opens it. */
	if (mb->left_open != 0) {
		p_intra = is_intra(mb->left_mb);
		edge_strengths(mb->left_mb, q_mb, p_intra, q_intra, 1, 0U, mb->vertical_bs[0]);
	}

	/* Derives the top macroblock edge against the upper neighbour when any plane opens it. */
	if (mb->top_open != 0) {
		p_intra = is_intra(mb->top_mb);
		edge_strengths(mb->top_mb, q_mb, p_intra, q_intra, 0, 0U, mb->horizontal_bs[0]);
	}

	/* Leaves internal edges at bS 0 when every plane closes them. */
	if (mb->internal_open == 0)
		return;

	/* An inter macroblock with one motion and no coefficient has bS 0 on every internal edge. */
	if (q_intra == 0 && q_mb->nonzero == 0U) {
		/* Uses the flag set during reconstruction when available, without scanning the motion. */
		if (q_mb->uniform != 0U)
			return;

		/* Falls back to scanning the motion when the flag was not set. */
		uniform = motion_is_uniform(q_mb->motion);
		if (uniform != 0)
			return;
	}

	/* Derives the internal edges; those at 4 and 12 samples exist only for luma 4x4 transform blocks. */
	for (edge = 1;
	     edge < 4U;
	     edge++) {
		/* Skips the luma-only edges at 4 and 12 samples when 8x8 transform is used or luma is closed. */
		if ((edge & 1U) != 0U && (q_mb->transform_8x8 != 0U || mb->internal_luma_open == 0))
			continue;

		/* Derives the vertical and the horizontal internal edge at this offset. */
		edge_strengths(q_mb, q_mb, q_intra, q_intra, 1, edge, mb->vertical_bs[edge]);
		edge_strengths(q_mb, q_mb, q_intra, q_intra, 0, edge, mb->horizontal_bs[edge]);
	}
}

/* Tells whether any edge of the macroblock has a non-zero boundary strength. */
static int
strengths_any(
	const struct deblock_mb *mb)
{
	unsigned edge;
	unsigned any;

	/* Combines all thirty-two segment strengths into one mask. */
	any = 0U;
	for (edge = 0U;
	     edge < 4U;
	     edge++) {
		any |= mb->vertical_bs[edge][0] | mb->vertical_bs[edge][1] |
		       mb->vertical_bs[edge][2] | mb->vertical_bs[edge][3];
		any |= mb->horizontal_bs[edge][0] | mb->horizontal_bs[edge][1] |
		       mb->horizontal_bs[edge][2] | mb->horizontal_bs[edge][3];
	}

	/* At least one segment needs filtering. */
	if (any != 0U)
		return 1;

	/* Succeeded: every segment strength is 0. */
	return 0;
}

/* Tells whether any of the four edges used by chroma (vertical and horizontal 0 and 2) has a non-zero strength. */
static int
chroma_strengths_any(
	const struct deblock_mb *mb)
{
	unsigned any;

	/* Combines the sixteen segments of the four edges that 4:2:0 chroma filters read. */
	any = mb->vertical_bs[0][0] | mb->vertical_bs[0][1] | mb->vertical_bs[0][2] | mb->vertical_bs[0][3];
	any |= mb->vertical_bs[2][0] | mb->vertical_bs[2][1] | mb->vertical_bs[2][2] | mb->vertical_bs[2][3];
	any |= mb->horizontal_bs[0][0] | mb->horizontal_bs[0][1] | mb->horizontal_bs[0][2] | mb->horizontal_bs[0][3];
	any |= mb->horizontal_bs[2][0] | mb->horizontal_bs[2][1] | mb->horizontal_bs[2][2] | mb->horizontal_bs[2][3];

	/* At least one chroma edge has a non-zero strength. */
	if (any != 0U)
		return 1;

	/* Succeeded: every chroma edge strength is 0. */
	return 0;
}

/*
 * Filters one line of a luma vertical edge (8.7.2.3 and 8.7.2.4), a line
 * being a row of the picture and the edge a column.
 *
 * q0_pointer points to the sample q0, the samples p3 to q3 being the eight
 * bytes from q0_pointer - 4.  mode is H264SW_DSP_LINE_NORMAL (bS 1 to 3) or
 * _STRONG (bS 4), alpha and beta the thresholds, tc0 the tC0 of the normal
 * filter.  A vertical edge's samples lie next to each other in the row, so
 * the line is filtered where it lies instead of being turned a quarter
 * into a block for the loops that filter 16 lines side by side.  The
 * choices inside a line are made by selecting among values worked out
 * anyway, so that the line has one hard-to-predict branch, the one that
 * leaves it alone.
 */
static void
filter_luma_row(
	uint8_t *q0_pointer,
	int mode,
	int alpha,
	int beta,
	int tc0)
{
	int p0;
	int p1;
	int p2;
	int p3;
	int q0;
	int q1;
	int q2;
	int q3;
	int step;
	int p_slope;
	int q_slope;
	int ap;
	int aq;
	int tc;
	int delta;
	int unclipped;
	int average;
	int small_gap;
	int new_p0;
	int new_p1;
	int new_p2;
	int new_q0;
	int new_q1;
	int new_q2;

	/* Reads the samples that decide whether the line is filtered. */
	p0 = q0_pointer[-1];
	p1 = q0_pointer[-2];
	q0 = q0_pointer[0];
	q1 = q0_pointer[1];
	step = absolute(p0 - q0);
	p_slope = absolute(p1 - p0);
	q_slope = absolute(q1 - q0);

	/* Leaves the line alone unless the step across the edge and the slopes beside it are small enough (8-460): a negative difference from a threshold, in any of the three, ends it. */
	if (((alpha - 1 - step) | (beta - 1 - p_slope) | (beta - 1 - q_slope)) < 0)
		return;

	/* Reads the rest of the samples and finds how flat each side is next to the edge (8-463, 8-464). */
	p2 = q0_pointer[-3];
	q2 = q0_pointer[2];
	p3 = q0_pointer[-4];
	q3 = q0_pointer[3];
	ap = absolute(p2 - p0);
	aq = absolute(q2 - q0);

	/* Filters a line with bS 1 to 3 (8.7.2.3). */
	if (mode == H264SW_DSP_LINE_NORMAL) {
		/* Widens the clip of the change by one for each flat side (8-465). */
		tc = tc0;
		if (ap < beta)
			tc++;
		if (aq < beta)
			tc++;

		/* Moves p0 and q0 toward each other (8-467 to 8-469); the bias makes the shift of a negative value round toward minus infinity. */
		unclipped = ((((q0 - p0) * 4 + (p1 - q1) + 4) + DEBLOCK_BIAS_8) >> 3) - DEBLOCK_BIAS_8 / 8;
		delta = clip_signed((int16_t)unclipped, (int16_t)-tc, (int16_t)tc);
		new_p0 = clip_sample((int16_t)(p0 + delta));
		new_q0 = clip_sample((int16_t)(q0 - delta));

		/* Moves p1 as well when the p side is flat (8-470): by 0 when it is not. */
		average = (p0 + q0 + 1) >> 1;
		unclipped = ((p2 + average - p1 * 2 + DEBLOCK_BIAS_2) >> 1) - DEBLOCK_BIAS_2 / 2;
		delta = clip_signed((int16_t)unclipped, (int16_t)-tc0, (int16_t)tc0);
		if (ap >= beta)
			delta = 0;
		new_p1 = clip_sample((int16_t)(p1 + delta));

		/* Moves q1 as well when the q side is flat (8-472). */
		unclipped = ((q2 + average - q1 * 2 + DEBLOCK_BIAS_2) >> 1) - DEBLOCK_BIAS_2 / 2;
		delta = clip_signed((int16_t)unclipped, (int16_t)-tc0, (int16_t)tc0);
		if (aq >= beta)
			delta = 0;
		new_q1 = clip_sample((int16_t)(q1 + delta));

		/* Writes the four samples that may have changed. */
		q0_pointer[-2] = (uint8_t)new_p1;
		q0_pointer[-1] = (uint8_t)new_p0;
		q0_pointer[0] = (uint8_t)new_q0;
		q0_pointer[1] = (uint8_t)new_q1;

		/* Succeeded: the line is filtered. */
		return;
	}

	/* Filters a line with bS 4 (8.7.2.4): finds whether the step is small enough for the strong filter (8-476, 8-483). */
	small_gap = 0;
	if (step < (alpha >> 2) + 2)
		small_gap = 1;

	/* The p side: p0 from its neighbours (8-482), and three samples when it is flat and the step small (8-477 to 8-479). */
	new_p0 = (2 * p1 + p0 + q1 + 2) >> 2;
	new_p1 = p1;
	new_p2 = p2;
	if (ap < beta && small_gap != 0) {
		new_p0 = (p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3;
		new_p1 = (p2 + p1 + p0 + q0 + 2) >> 2;
		new_p2 = (2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3;
	}

	/* The q side the same way (8-484 to 8-489). */
	new_q0 = (2 * q1 + q0 + p1 + 2) >> 2;
	new_q1 = q1;
	new_q2 = q2;
	if (aq < beta && small_gap != 0) {
		new_q0 = (p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3;
		new_q1 = (p0 + q0 + q1 + q2 + 2) >> 2;
		new_q2 = (2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3;
	}

	/* Writes the six samples that may have changed. */
	q0_pointer[-3] = (uint8_t)new_p2;
	q0_pointer[-2] = (uint8_t)new_p1;
	q0_pointer[-1] = (uint8_t)new_p0;
	q0_pointer[0] = (uint8_t)new_q0;
	q0_pointer[1] = (uint8_t)new_q1;
	q0_pointer[2] = (uint8_t)new_q2;
}

/*
 * Filters the four luma vertical edges of a macroblock (8.7, step 3.a).
 *
 * The edges at 0, 4, 8 and 12 samples go left to right, each reading what
 * the one before changed, through the table's luma_edge_across entry.
 */
static void
deblock_luma_vertical(
	const struct deblock_mb *mb)
{
	struct h264sw_dsp_edge edge;
	const struct h264sw_frame *frame;
	const struct deblock_thresholds *thresholds;
	uint8_t *edge_start;
	size_t stride;
	unsigned edge_index;
	unsigned group;

	/* Leaves all vertical luma edges alone when both the left border and internal luma thresholds are closed. */
	if (mb->thresholds[DEBLOCK_GROUP_LEFT][DEBLOCK_PLANE_LUMA].open == 0U && mb->internal_luma_open == 0)
		return;

	/* Finds the plane and its row distance. */
	frame = mb->picture->frame;
	stride = frame->stride[0];

	/* Filters the edges left to right. */
	for (edge_index = 0;
	     edge_index < 4U;
	     edge_index++) {
		/* The edges at 4 and 12 samples belong to 4x4 transform blocks only. */
		if ((edge_index & 1U) != 0U && mb->q_mb->transform_8x8 != 0U)
			continue;

		/* Picks the precomputed thresholds for the left border or the internal edges. */
		group = DEBLOCK_GROUP_INTERNAL;
		if (edge_index == 0U)
			group = DEBLOCK_GROUP_LEFT;
		thresholds = &mb->thresholds[group][DEBLOCK_PLANE_LUMA];

		/* Derives the edge from the precomputed thresholds, and leaves it alone when no line can change. */
		edge_prepare(&edge, mb->vertical_bs[edge_index], 4U, thresholds);
		if (edge.active == 0)
			continue;

		/* Filters the 16 rows of the edge. */
		edge_start = frame->plane[0] + (size_t)mb->mb_y * 16U * stride + (size_t)mb->mb_x * 16U + 4U * edge_index;
		mb->dsp->luma_edge_across(edge_start, stride, &edge);
	}
}

/*
 * Filters the four luma horizontal edges of a macroblock (8.7, step 3.b).
 *
 * The edges at 0, 4, 8 and 12 samples go top to bottom, each reading what
 * the one before changed, through the table's luma_edge_down entry.
 */
static void
deblock_luma_horizontal(
	const struct deblock_mb *mb)
{
	struct h264sw_dsp_edge edge;
	const struct h264sw_frame *frame;
	const struct deblock_thresholds *thresholds;
	uint8_t *edge_start;
	size_t stride;
	unsigned edge_index;
	unsigned group;

	/* Leaves all horizontal luma edges alone when both the top border and internal luma thresholds are closed. */
	if (mb->thresholds[DEBLOCK_GROUP_TOP][DEBLOCK_PLANE_LUMA].open == 0U && mb->internal_luma_open == 0)
		return;

	/* Finds the plane and its row distance. */
	frame = mb->picture->frame;
	stride = frame->stride[0];

	/* Filters the edges top to bottom. */
	for (edge_index = 0;
	     edge_index < 4U;
	     edge_index++) {
		/* The edges at 4 and 12 samples belong to 4x4 transform blocks only. */
		if ((edge_index & 1U) != 0U && mb->q_mb->transform_8x8 != 0U)
			continue;

		/* Picks the precomputed thresholds for the top border or the internal edges. */
		group = DEBLOCK_GROUP_INTERNAL;
		if (edge_index == 0U)
			group = DEBLOCK_GROUP_TOP;
		thresholds = &mb->thresholds[group][DEBLOCK_PLANE_LUMA];

		/* Derives the edge from the precomputed thresholds, and leaves it alone when no line can change. */
		edge_prepare(&edge, mb->horizontal_bs[edge_index], 4U, thresholds);
		if (edge.active == 0)
			continue;

		/* Filters the 16 columns of the edge. */
		edge_start = frame->plane[0] + ((size_t)mb->mb_y * 16U + 4U * edge_index) * stride + (size_t)mb->mb_x * 16U;
		mb->dsp->luma_edge_down(edge_start, stride, &edge);
	}
}

/*
 * Filters one line of a chroma vertical edge (8.7.2.3 and 8.7.2.4 with
 * chromaStyleFilteringFlag 1): only p0 and q0 change.
 *
 * q0_pointer, mode, alpha, beta and tc0 are as for filter_luma_row.
 */
static void
filter_chroma_row(
	uint8_t *q0_pointer,
	int mode,
	int alpha,
	int beta,
	int tc0)
{
	int p0;
	int p1;
	int q0;
	int q1;
	int step;
	int p_slope;
	int q_slope;
	int tc;
	int delta;
	int unclipped;
	int new_p0;
	int new_q0;

	/* Reads the four samples of the line and measures the step and the slopes. */
	p0 = q0_pointer[-1];
	p1 = q0_pointer[-2];
	q0 = q0_pointer[0];
	q1 = q0_pointer[1];

	step = absolute(p0 - q0);
	p_slope = absolute(p1 - p0);
	q_slope = absolute(q1 - q0);

	/* Leaves the line alone unless the step across the edge and the slopes beside it are small enough (8-460): a negative difference from a threshold, in any of the three, ends it. */
	if (((alpha - 1 - step) | (beta - 1 - p_slope) | (beta - 1 - q_slope)) < 0)
		return;

	/* Works out the filter of bS 1 to 3: tC is tC0 + 1 (8-466) and p0 and q0 move toward each other (8-467 to 8-469); the bias makes the shift of a negative value round toward minus infinity. */
	tc = tc0 + 1;
	unclipped = ((((q0 - p0) * 4 + (p1 - q1) + 4) + DEBLOCK_BIAS_8) >> 3) - DEBLOCK_BIAS_8 / 8;
	delta = clip_signed((int16_t)unclipped, (int16_t)-tc, (int16_t)tc);
	new_p0 = clip_sample((int16_t)(p0 + delta));
	new_q0 = clip_sample((int16_t)(q0 - delta));

	/* Works out the filter of bS 4 instead: the 3-tap averages (8-480, 8-487). */
	if (mode != H264SW_DSP_LINE_NORMAL) {
		new_p0 = (2 * p1 + p0 + q1 + 2) >> 2;
		new_q0 = (2 * q1 + q0 + p1 + 2) >> 2;
	}

	/* Writes the two samples that may have changed. */
	q0_pointer[-1] = (uint8_t)new_p0;
	q0_pointer[0] = (uint8_t)new_q0;
}

/* Fills one 8-line half of a chroma edge pair from a component's precomputed thresholds. */
static void
chroma_half_prepare(
	struct h264sw_dsp_chroma_edge *pair,
	unsigned base,
	const uint8_t *bs,
	const struct deblock_thresholds *thresholds)
{
	unsigned segment;
	int index_a;
	int strength;
	int mode;
	int tc0;

	/* A closed component leaves its eight lines alone. */
	if (thresholds->open == 0U) {
		memset(&pair->mode[base], H264SW_DSP_LINE_OFF, 8);
		memset(&pair->tc0[base], 0, 8);
		memset(&pair->alpha[base], 0, 8);
		memset(&pair->beta[base], 0, 8);
		return;
	}

	/* Every line of the component shares the group's alpha and beta. */
	memset(&pair->alpha[base], thresholds->alpha, 8);
	memset(&pair->beta[base], thresholds->beta, 8);
	index_a = (int)thresholds->index_a;

	/* Gives each two-line pair its mode and tC0 from the corresponding luma segment's bS. */
	for (segment = 0U;
	     segment < 4U;
	     segment++) {
		/* Treats a strength above the strongest as the strongest. */
		strength = bs[segment];
		if (strength > DEBLOCK_BS_STRONG)
			strength = DEBLOCK_BS_STRONG;

		/* A segment with bS 0 is left alone. */
		mode = H264SW_DSP_LINE_OFF;
		tc0 = 0;
		if (strength == DEBLOCK_BS_STRONG) {
			mode = H264SW_DSP_LINE_STRONG;
			pair->strong = 1;
		} else if (strength != 0) {
			mode = H264SW_DSP_LINE_NORMAL;
			tc0 = deblock_tc0[strength - 1][index_a];
			pair->normal = 1;
		}

		/* Writes the two lines of this segment. */
		pair->mode[base + segment * 2U] = (uint8_t)mode;
		pair->mode[base + segment * 2U + 1U] = (uint8_t)mode;
		pair->tc0[base + segment * 2U] = (uint8_t)tc0;
		pair->tc0[base + segment * 2U + 1U] = (uint8_t)tc0;
	}
}

/*
 * Derives the edges of Cb and Cr for one edge group and puts their lines
 * side by side.
 *
 * group selects the precomputed thresholds (left, top or internal) and bs
 * are the strengths of the luma edge the chroma edges correspond to.
 * Returns 1 when a line of either component can change.
 */
static int
chroma_edges_prepare(
	const struct deblock_mb *mb,
	unsigned group,
	const uint8_t *bs,
	struct h264sw_dsp_chroma_edge *pair)
{
	const struct deblock_thresholds *cb_thresholds;
	const struct deblock_thresholds *cr_thresholds;

	/* An edge whose four segments all have bS 0 changes neither chroma plane. */
	if ((bs[0] | bs[1] | bs[2] | bs[3]) == 0U)
		return 0;

	/* Leaves both planes alone when both components have closed thresholds. */
	cb_thresholds = &mb->thresholds[group][DEBLOCK_PLANE_CB];
	cr_thresholds = &mb->thresholds[group][DEBLOCK_PLANE_CR];
	if (cb_thresholds->open == 0U && cr_thresholds->open == 0U)
		return 0;

	/* Starts without lines for either filter and fills Cb into lines 0..7. */
	pair->normal = 0;
	pair->strong = 0;
	chroma_half_prepare(pair, 0U, bs, cb_thresholds);

	/* Reuses Cb's eight lines for Cr when both components carry identical thresholds. */
	if (cb_thresholds->open == cr_thresholds->open &&
	    cb_thresholds->index_a == cr_thresholds->index_a &&
	    cb_thresholds->alpha == cr_thresholds->alpha &&
	    cb_thresholds->beta == cr_thresholds->beta) {
		memcpy(&pair->mode[8], &pair->mode[0], 8);
		memcpy(&pair->tc0[8], &pair->tc0[0], 8);
		memcpy(&pair->alpha[8], &pair->alpha[0], 8);
		memcpy(&pair->beta[8], &pair->beta[0], 8);
	} else {
		chroma_half_prepare(pair, 8U, bs, cr_thresholds);
	}

	/* Succeeded: at least one component has a line to filter. */
	return 1;
}

/*
 * Filters the two vertical edges of Cb and Cr of a macroblock (8.7, step 3.e, 4:2:0).
 *
 * The chroma edges are at 0 and 4 samples; the one at 4 corresponds to the
 * luma edge at 8 samples and takes its strengths, and it is filtered
 * whatever transform_size_8x8_flag is.  Cb and Cr never read each other's
 * samples, so the two go through the table's chroma_edge_across entry
 * together.
 */
static void
deblock_chroma_vertical(
	const struct deblock_mb *mb)
{
	struct h264sw_dsp_chroma_edge pair;
	const struct h264sw_frame *frame;
	uint8_t *cb;
	uint8_t *cr;
	size_t cb_stride;
	size_t cr_stride;
	unsigned chroma_edge;
	unsigned group;
	int active;

	/* Finds the planes and their row distances. */
	frame = mb->picture->frame;
	cb_stride = frame->stride[1];
	cr_stride = frame->stride[2];

	/* Filters the edges left to right. */
	for (chroma_edge = 0;
	     chroma_edge < 2U;
	     chroma_edge++) {
		/* Picks the threshold group for the left border or the internal edge. */
		group = DEBLOCK_GROUP_INTERNAL;
		if (chroma_edge == 0U)
			group = DEBLOCK_GROUP_LEFT;

		/* Derives the edges from the strengths of the luma edge they correspond to; leaves them alone when no line can change. */
		active = chroma_edges_prepare(mb, group, mb->vertical_bs[2U * chroma_edge], &pair);
		if (active == 0)
			continue;

		/* Filters the 8 rows of both edges. */
		cb = frame->plane[1] + (size_t)mb->mb_y * 8U * cb_stride + (size_t)mb->mb_x * 8U + 4U * chroma_edge;
		cr = frame->plane[2] + (size_t)mb->mb_y * 8U * cr_stride + (size_t)mb->mb_x * 8U + 4U * chroma_edge;
		mb->dsp->chroma_edge_across(cb, cr, cb_stride, cr_stride, &pair);
	}
}

/*
 * Filters the two horizontal edges of Cb and Cr of a macroblock (8.7, step 3.e, 4:2:0).
 *
 * As deblock_chroma_vertical with rows, through the table's
 * chroma_edge_down entry.
 */
static void
deblock_chroma_horizontal(
	const struct deblock_mb *mb)
{
	struct h264sw_dsp_chroma_edge pair;
	const struct h264sw_frame *frame;
	uint8_t *cb;
	uint8_t *cr;
	size_t cb_stride;
	size_t cr_stride;
	unsigned chroma_edge;
	unsigned group;
	int active;

	/* Finds the planes and their row distances. */
	frame = mb->picture->frame;
	cb_stride = frame->stride[1];
	cr_stride = frame->stride[2];

	/* Filters the edges top to bottom. */
	for (chroma_edge = 0;
	     chroma_edge < 2U;
	     chroma_edge++) {
		/* Picks the threshold group for the top border or the internal edge. */
		group = DEBLOCK_GROUP_INTERNAL;
		if (chroma_edge == 0U)
			group = DEBLOCK_GROUP_TOP;

		/* Derives the edges from the strengths of the luma edge they correspond to; leaves them alone when no line can change. */
		active = chroma_edges_prepare(mb, group, mb->horizontal_bs[2U * chroma_edge], &pair);
		if (active == 0)
			continue;

		/* Filters the 8 columns of both edges. */
		cb = frame->plane[1] + ((size_t)mb->mb_y * 8U + 4U * chroma_edge) * cb_stride + (size_t)mb->mb_x * 8U;
		cr = frame->plane[2] + ((size_t)mb->mb_y * 8U + 4U * chroma_edge) * cr_stride + (size_t)mb->mb_x * 8U;
		mb->dsp->chroma_edge_down(cb, cr, cb_stride, cr_stride, &pair);
	}
}

/*
 * Filters the edges one macroblock controls (8.7).
 *
 * Derives filterLeftMbEdgeFlag, filterTopMbEdgeFlag and
 * filterInternalEdgesFlag from the slice's disable_deblocking_filter_idc,
 * prepares the thresholds once, then filters the luma vertical edges, the
 * luma horizontal edges, and for Cb and then Cr the vertical and horizontal
 * chroma edges.
 */
static void
deblock_macroblock(
	const struct h264sw_picture_ctx *picture,
	const struct h264sw_dsp *dsp,
	unsigned mb_addr)
{
	struct deblock_mb mb;
	unsigned idc;
	int open;
	int active;

	/* Finds the macroblock and its position. */
	mb.picture = picture;
	mb.dsp = dsp;
	mb.q_mb = &picture->mbs[mb_addr];
	mb.mb_x = mb_addr % picture->width_mbs;
	mb.mb_y = mb_addr / picture->width_mbs;
	mb.left_mb = NULL;
	mb.top_mb = NULL;

	/* Leaves a macroblock whose slice is unknown alone. */
	if (mb.q_mb->slice < 0)
		return;
	if ((uint32_t)mb.q_mb->slice >= picture->slice_count)
		return;

	/* Reads the slice's parameters, among them disable_deblocking_filter_idc. */
	mb.slice = &picture->slices[mb.q_mb->slice];
	idc = mb.slice->disable_deblocking;

	/* Idc 1 switches the filter off for the macroblock's edges altogether. */
	if (idc == 1U)
		return;

	/* Decides on the left macroblock edge (8.7, step 2.c): the picture's border switches it off, and so does an unavailable neighbour. */
	mb.filter_left = 0;
	if (mb.mb_x != 0U) {
		mb.left_mb = mb.q_mb - 1;
		mb.filter_left = neighbour_is_filtered(picture, mb.q_mb, mb.left_mb, idc);
	}

	/* Decides on the top macroblock edge (8.7, step 2.d) the same way. */
	mb.filter_top = 0;
	if (mb.mb_y != 0U) {
		mb.top_mb = mb.q_mb - picture->width_mbs;
		mb.filter_top = neighbour_is_filtered(picture, mb.q_mb, mb.top_mb, idc);
	}

	/* Prepares luma's thresholds, and chroma's when luma leaves an edge group closed; leaves the macroblock alone when every edge is closed (8-460). */
	open = macroblock_prepare_thresholds(&mb);
	if (open == 0)
		return;

	/* Derives bS of every edge whose group is open. */
	macroblock_strengths(&mb);

	/* Leaves the macroblock alone when all thirty-two edge strengths are 0. */
	active = strengths_any(&mb);
	if (active == 0)
		return;

	/* Filters the luma vertical edges, then the luma horizontal edges (8.7, steps 3.a to 3.d). */
	deblock_luma_vertical(&mb);
	deblock_luma_horizontal(&mb);

	/* Leaves both chroma planes alone when none of their four corresponding edges has a non-zero strength. */
	active = chroma_strengths_any(&mb);
	if (active == 0)
		return;

	/* Derives the deferred chroma thresholds once before filtering Cb and Cr. */
	if (mb.chroma_ready == 0)
		macroblock_prepare_chroma_thresholds(&mb);

	/* Filters Cb and Cr together, the vertical edges first (8.7, step 3.e): each component's edges keep their order and the two never read each other. */
	deblock_chroma_vertical(&mb);
	deblock_chroma_horizontal(&mb);
}
