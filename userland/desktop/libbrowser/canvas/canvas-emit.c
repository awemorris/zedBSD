/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ways a drawing reaches its canvas: quads of whole pixels, a shape's
 * coverage in one color, and a picture drawn apart (what a gradient, a
 * pattern or a drawn image paints).  Each is taken after canvas_begin has
 * made the canvas ready, and paints into the canvas's pixels
 * (surface->out).
 */

#include "canvas/canvas.h"

#include <stdint.h>
#include <string.h>

/*
 * Draws quads of one kind, whose masks are named by their place plus one in
 * masks (mask_count of them).  The quads are cut to the canvas.
 */
void
canvas_emit_quads(
	struct canvas_surface *surface,
	int kind,
	const struct canvas_quad *quads,
	size_t count,
	struct canvas_mask *const *masks,
	size_t mask_count)
{
	UNUSED_PARAMETER(mask_count);

	/* Into the pixels. */
	canvas_quads_paint(&surface->out, (enum canvas_run_kind)kind, quads, count, masks);
}

/*
 * Draws a shape's coverage in one color (the global alpha in it), or takes
 * it away from the pixels (kind CANVAS_RUN_CLEAR), cut by a clip that is a
 * box of pixels (another clip has cut the shape already).
 */
void
canvas_emit_coverage(
	struct canvas_surface *surface,
	int kind,
	uint32_t color,
	const struct vec_coverage *shape)
{
	enum canvas_operation operation;

	/* Into the pixels, the output held in the clip's box. */
	operation = kind == CANVAS_RUN_CLEAR ? CANVAS_OPERATION_CLEAR : CANVAS_OPERATION_PAINT;
	canvas_output_clip(surface);
	canvas_composite_tiles(surface, operation, color, NULL, NULL, shape);
}

/*
 * Starts a drawing over left..right, top..bottom (which the clip may cut)
 * whose colors are not one: into the pixels it goes as it is.  Returns 0,
 * or an error when it cannot be drawn (the drawing is then dropped).
 */
int
canvas_layer_begin(
	struct canvas_surface *surface,
	int left,
	int top,
	int right,
	int bottom,
	struct canvas_layer *layer)
{
	UNUSED_PARAMETER(surface);
	UNUSED_PARAMETER(left);
	UNUSED_PARAMETER(top);
	UNUSED_PARAMETER(right);
	UNUSED_PARAMETER(bottom);

	/* Succeeded: nothing drawn apart. */
	memset(layer, 0, sizeof(*layer));
	return 0;
}

/* Ends a drawing canvas_layer_begin started. */
void
canvas_layer_end(
	struct canvas_surface *surface,
	struct canvas_layer *layer)
{
	UNUSED_PARAMETER(surface);
	UNUSED_PARAMETER(layer);
}
