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
	NULL,				/* luma_edge_across */
	NULL,				/* luma_edge_down */
	NULL,				/* chroma_edge_across */
	NULL				/* chroma_edge_down */
};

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
 * No build has a faster table than the C one yet.
 */
const struct h264sw_dsp *
h264sw_dsp_best(
	void)
{
	/* The C table is the only one. */
	return &dsp_c;
}
