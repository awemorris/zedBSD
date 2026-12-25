/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The macroblock header of a key frame (RFC 6386 sections 10, 11 and
 * 19.3): the segment, the skip flag and the prediction modes, read from
 * the first partition.
 */

#ifndef LIBWEBP_VP8_MODES_H
#define LIBWEBP_VP8_MODES_H

#include "common.h"
#include "bool.h"
#include "vp8-header.h"

/*
 * One macroblock's header.  region_index 0..3 (0 when the map is not
 * updated); lacks_coefficients mb_skip_coeff (0 when the header has no skip
 * flag); brightness_predictor WEBPC_VP8_DC_PRED..B_PRED; bmodes the 16
 * subblock modes in raster order (for a macroblock that is not B_PRED, the
 * mode its brightness_predictor implies, 11.3); colour_predictor
 * WEBPC_VP8_DC_PRED..TM_PRED.
 */
struct webpc_vp8_modes {
	unsigned region_index;
	int lacks_coefficients;
	unsigned brightness_predictor;
	uint8_t bmodes[16];
	unsigned colour_predictor;
};

/*
 * Reads one macroblock's header from the first partition (RFC 6386 19.3
 * for a key frame, 10, 11.1 to 11.5):
 *
 *   - segment_id with the segment id tree and the header's
 *     id_probabilities when segmentation's sends_region_index is set;
 *   - mb_skip_coeff with coefficient_chance when sends_absence_flag;
 *   - the luma mode with the key frame luma mode tree and probabilities;
 *   - for B_PRED, the 16 subblock modes in raster order, each with
 *     the subblock mode tree and probabilities [A][L], A the mode of the
 *     subblock above and L of the one on the left; otherwise every subblock
 *     mode is the one the luma mode implies (DC_PRED B_DC_PRED,
 *     V_PRED B_VE_PRED, H_PRED B_HE_PRED, TM_PRED B_TM_PRED), for the
 *     contexts of the macroblocks that follow (11.3);
 *   - the chroma mode with the chroma mode tree and probabilities.
 *
 * above holds the 4 subblock modes of the bottom row of the macroblock
 * above (B_DC_PRED above the frame), left the 4 of the right column of
 * the one on the left (B_DC_PRED left of the frame); both are replaced by
 * this macroblock's.  Returns nothing; reading past the partition's end
 * shows in webpc_bool_ended, which the caller checks.
 */
void webpc_vp8_read_modes(struct webpc_bool *first, const struct webpc_vp8_header *header, uint8_t above[4],
	uint8_t left[4], struct webpc_vp8_modes *modes);

#endif
