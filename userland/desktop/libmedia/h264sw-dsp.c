/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables of the sample operations (h264sw-dsp.h) and the choice among
 * them.  Each table is a constant, so nothing here changes at run time.
 */

#include "h264sw-dsp.h"
#include "h264sw-dsp-neon.h"
#include "h264sw-deblock.h"
#include "h264sw-interp.h"

#include <stddef.h>

/*
 * The table of the C code.  The entries without an implementation are NULL
 * (h264sw-dsp.h).  It is constant and shared by every decoder.
 */
static const struct h264sw_dsp dsp_c = {
	h264sw_interp_luma_inside_c,	/* luma_inside */
	h264sw_interp_chroma_inside_c,	/* chroma_inside */
	h264sw_weight_average_c,	/* average */
	h264sw_weight_single_c,		/* single */
	h264sw_weight_bipred_c,		/* bipred */
	NULL,				/* residual4x4 */
	NULL,				/* residual8x8 */
	h264sw_deblock_luma_across_c,	/* luma_edge_across */
	h264sw_deblock_luma_down_c,	/* luma_edge_down */
	h264sw_deblock_chroma_across_c,	/* chroma_edge_across */
	h264sw_deblock_chroma_down_c	/* chroma_edge_down */
};

#ifdef H264SW_DSP_NEON
/*
 * The table of the AArch64 NEON code (h264sw-dsp-neon.h).  The entries
 * NEON does not have are NULL, as in the C table.  It is constant and
 * shared by every decoder.
 */
static const struct h264sw_dsp dsp_neon = {
	h264sw_neon_luma_inside,	/* luma_inside */
	h264sw_neon_chroma_inside,	/* chroma_inside */
	h264sw_neon_average,		/* average */
	h264sw_neon_single,		/* single */
	h264sw_neon_bipred,		/* bipred */
	NULL,				/* residual4x4 */
	NULL,				/* residual8x8 */
	h264sw_neon_luma_edge_across,	/* luma_edge_across */
	h264sw_neon_luma_edge_down,	/* luma_edge_down */
	h264sw_neon_chroma_edge_across,	/* chroma_edge_across */
	h264sw_neon_chroma_edge_down	/* chroma_edge_down */
};
#endif

/*
 * Gives the table of the C code.
 *
 * The specification is the comment of the declaration in h264sw-dsp.h.
 */
const struct h264sw_dsp *
h264sw_dsp_c(
	void)
{
	/* The one constant table of the C code. */
	return &dsp_c;
}

/*
 * Gives the fastest table this build has.
 *
 * It is chosen when the decoder is built: the NEON table where the build
 * has it, the C table otherwise.
 */
const struct h264sw_dsp *
h264sw_dsp_best(
	void)
{
#ifdef H264SW_DSP_NEON
	/* AArch64 with NEON. */
	return &dsp_neon;
#else
	/* The C table is the only one. */
	return &dsp_c;
#endif
}
