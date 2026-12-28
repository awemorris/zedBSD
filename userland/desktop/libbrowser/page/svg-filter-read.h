/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A <filter> element applied to a picture (Filter Effects 1): its primitives
 * are read one after another into a program (svg-filter-program.h) that is
 * run with the pixel operations of svg-filter.c.  The drawing of the svg gives what only it knows (the
 * element's box, the matrix to the picture, the primitives' computed flood).
 */

#ifndef KEILAND_BROWSER_PAGE_SVG_FILTER_READ_H
#define KEILAND_BROWSER_PAGE_SVG_FILTER_READ_H

#include "dom/dom.h"
#include "svg/svg-filter-program.h"
#include "svg/svg-filter.h"

#include <stdint.h>

/* What applying a <filter> needs from the drawing around it. */
struct svg_filter_request {
	/* The <filter> element. */
	const struct dom_element *filter;

	/* The matrix (a, b, c, d, e, f) from the element's user space to the picture's pixels. */
	float matrix[6];

	/* The filter region in user space (x, y, width, height). */
	float region[4];

	/* The element's bounding box (x, y, width, height); all 0 when it has none. */
	float box[4];

	/* The viewport percentage lengths are of. */
	float view_width;
	float view_height;

	/* Gives a primitive's computed flood color (0xAARRGGBB) and opacity (opaque black when it has none). */
	void (*flood)(void *context, const struct dom_element *primitive, uint32_t *color, float *opacity);
	void *context;

	/* The pixels of the pictures made so far for the whole drawing, and the most there may be. */
	unsigned long *pixels;
	unsigned long pixels_max;
};

/*
 * Applies a <filter>'s primitives to picture (the filter region's pixels, the
 * SourceGraphic drawn into it, sRGB), which becomes the result: transparent
 * for a filter with no primitive, and left as it is when the filter asks for
 * more pictures than a drawing may make.  Returns 0 or ENOMEM.
 */
int page_svg_filter_apply(const struct svg_filter_request *request, struct svg_filter_image *picture);

/*
 * Makes the program of a <filter>'s primitives, their lengths in pixels as
 * the request's matrix maps them, free of the document; the request's pixel
 * counts are not looked at.  The caller gives it back with free().  Returns
 * 0 or ENOMEM.
 */
int page_svg_filter_compile(const struct svg_filter_request *request, struct svg_filter_program **program);

#endif
