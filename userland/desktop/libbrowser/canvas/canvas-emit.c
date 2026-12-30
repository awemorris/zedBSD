/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ways a drawing reaches its canvas: quads of whole pixels, a shape's
 * coverage in one color or painted by a gradient a record keeps, and a
 * picture drawn apart (what a gradient, a pattern or a drawn image paints).  Each is taken after canvas_begin has
 * made the canvas ready: a surface that keeps a record adds them to it, one
 * without paints them into its pixels (surface->out).
 *
 * A record that cannot take a drawing for want of memory, or that has grown
 * past what a record may hold, is drawn into pixels (canvas_settle).
 */

#include "base/stats.h"
#include "canvas/canvas.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The widest and tallest a shape's bounds may be for one mask to hold its whole coverage, and the tiles a larger one packs into one mask. */
#define CANVAS_COVERAGE_SIDE		64
#define CANVAS_COVERAGE_TILES_ACROSS	16U
#define CANVAS_COVERAGE_TILES_MASK	(CANVAS_COVERAGE_TILES_ACROSS * CANVAS_COVERAGE_TILES_ACROSS)

static void canvas_emit_full(struct canvas_surface *surface);
static int canvas_record_coverage(struct canvas_surface *surface, int kind, uint32_t color, struct canvas_fill *fill, const struct vec_coverage *shape);
static int canvas_record_small(struct canvas_surface *surface, int kind, uint32_t color, struct canvas_fill *fill, const struct vec_coverage *shape, const int box[4]);
static int canvas_record_tiles(struct canvas_surface *surface, int kind, uint32_t color, struct canvas_fill *fill, const struct vec_coverage *shape, const int box[4]);
static int canvas_record_quads(struct canvas_surface *surface, int kind, struct canvas_fill *fill, const struct canvas_quad *quads, size_t count, struct canvas_mask *const *masks, size_t mask_count);
static int canvas_cut_quad(struct canvas_quad *quad, const int box[4]);
static int canvas_tile_solid(const unsigned char *alpha, int solid[4]);
static void canvas_layer_paint(struct canvas_surface *surface, const struct canvas_layer *layer);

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
	int error;

	/* Into the record, or (out of memory) into the pixels it is drawn into. */
	if (surface->log != NULL) {
		error = canvas_log_quads(surface->log, kind, quads, count, masks, mask_count);
		if (error == 0) {
			wb_stats_add(WB_STAT_CANVAS_QUADS_COUNT, (int64_t)count);
			canvas_emit_full(surface);
			return;
		}
		error = canvas_settle(surface);
		if (error != 0)
			return;
	}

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
	int error;

	/* Into the record, or (out of memory) into the pixels it is drawn into. */
	if (surface->log != NULL) {
		error = canvas_record_coverage(surface, kind, color, NULL, shape);
		if (error == 0) {
			canvas_emit_full(surface);
			return;
		}
		error = canvas_settle(surface);
		if (error != 0)
			return;
	}

	/* Into the pixels, the output held in the clip's box. */
	operation = kind == CANVAS_RUN_CLEAR ? CANVAS_OPERATION_CLEAR : CANVAS_OPERATION_PAINT;
	canvas_output_clip(surface);
	canvas_composite_tiles(surface, operation, color, NULL, NULL, shape);
}

/*
 * Records a shape painted by a gradient's fill, cut by a clip as
 * canvas_emit_coverage takes it.  The surface keeps a record.  Returns 0, or
 * an error when the record cannot take it (nothing is drawn then; the caller
 * draws it into pixels).
 */
int
canvas_emit_fill(
	struct canvas_surface *surface,
	struct canvas_fill *fill,
	const struct vec_coverage *shape)
{
	int error;

	/* Into the record, its color left to the fill. */
	error = canvas_record_coverage(surface, CANVAS_RUN_OVER, 0U, fill, shape);
	if (error != 0)
		return error;
	canvas_emit_full(surface);

	/* Succeeded: the record holds the shape. */
	return 0;
}

/*
 * Records a picture drawImage placed, by its pixels and placement (the
 * surface keeps a record).  Returns 0, or an error when the record cannot
 * take it (nothing is drawn then; the caller draws it).
 */
int
canvas_emit_placed(
	struct canvas_surface *surface,
	const struct img_bitmap *source,
	const struct img_bitmap *picture,
	const struct canvas_placement *place)
{
	int error;

	/* Into the record, or (out of memory) into the pixels it is drawn into. */
	error = canvas_log_placed(surface->log, source, picture, place);
	if (error != 0) {
		(void)canvas_settle(surface);
		return error;
	}
	wb_stats_add(WB_STAT_CANVAS_QUADS_COUNT, 1);
	canvas_emit_full(surface);

	/* Succeeded: the record holds the placement. */
	return 0;
}

/*
 * Starts a drawing over left..right, top..bottom (which the clip may cut)
 * whose colors are not one: into the pixels it goes as it is, and for a
 * record it is drawn into a transparent picture that large.  Returns 0, or
 * an error when it cannot be drawn (the drawing is then dropped).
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
	int error;

	/* Into the pixels: nothing drawn apart. */
	memset(layer, 0, sizeof(*layer));
	if (surface->log == NULL)
		return 0;

	/* The part of the rectangle on the canvas. */
	if (left < 0)
		left = 0;
	if (top < 0)
		top = 0;
	if (right > surface->width)
		right = surface->width;
	if (bottom > surface->height)
		bottom = surface->height;
	if (right <= left || bottom <= top)
		return ENOENT;

	/* A picture that large, or (out of memory) the pixels the record is drawn into. */
	error = img_bitmap_create(&layer->picture, right - left, bottom - top);
	if (error != 0) {
		error = canvas_settle(surface);
		return error;
	}

	/* Succeeded: the drawing goes into the picture. */
	layer->saved = surface->out;
	layer->left = left;
	layer->top = top;
	layer->active = 1;
	surface->out.pixels = layer->picture.pixels;
	surface->out.stride = layer->picture.width;
	surface->out.left = left;
	surface->out.top = top;
	surface->out.right = right;
	surface->out.bottom = bottom;
	return 0;
}

/*
 * Records a picture laid with its top left at (left, top) by a kind (the
 * surface keeps a record).  Returns 0, or ENOMEM when the record cannot take
 * it, which is drawn into pixels then, for the caller to lay the picture on.
 */
int
canvas_emit_picture(
	struct canvas_surface *surface,
	int kind,
	const struct img_bitmap *picture,
	int left,
	int top)
{
	int error;

	/* Into the record, or (out of memory) the record into pixels. */
	error = canvas_log_picture(surface->log, kind, picture, left, top);
	if (error != 0) {
		(void)canvas_settle(surface);
		return ENOMEM;
	}
	wb_stats_add(WB_STAT_CANVAS_QUADS_COUNT, 1);
	canvas_emit_full(surface);

	/* Succeeded: the record holds the picture. */
	return 0;
}

/* Ends a drawing canvas_layer_begin started: the picture drawn apart is recorded. */
void
canvas_layer_end(
	struct canvas_surface *surface,
	struct canvas_layer *layer)
{
	int error;

	/* Drawn into the pixels as it went. */
	if (!layer->active)
		return;
	surface->out = layer->saved;

	/* The picture into the record, or (out of memory) over the pixels the record is drawn into. */
	error = canvas_emit_picture(surface, CANVAS_RUN_OVER, &layer->picture, layer->left, layer->top);
	if (error != 0 && surface->log == NULL)
		canvas_layer_paint(surface, layer);

	/* The record holds the picture itself. */
	img_bitmap_release(&layer->picture);
}

/* Draws a record that has grown past what it may hold into pixels (one that cannot stays). */
static void
canvas_emit_full(
	struct canvas_surface *surface)
{
	int full;

	/* Within the limits it goes on. */
	full = canvas_log_full(surface->log);
	if (!full)
		return;
	(void)canvas_settle(surface);
}

/*
 * Records a shape's coverage in one color, or painted by a fill (not NULL):
 * a small one as one mask of its bounds, a larger one as the quads of its
 * full tiles and masks of the others.  Returns 0, or ENOMEM (the record is as it was).
 */
static int
canvas_record_coverage(
	struct canvas_surface *surface,
	int kind,
	uint32_t color,
	struct canvas_fill *fill,
	const struct vec_coverage *shape)
{
	const struct canvas_clip *clip;
	int box[4];
	int error;

	/* The pixels the shape may change: its bounds on the canvas, inside a box clip. */
	box[0] = shape->bounds.left > 0 ? shape->bounds.left : 0;
	box[1] = shape->bounds.top > 0 ? shape->bounds.top : 0;
	box[2] = shape->bounds.right < surface->width ? shape->bounds.right : surface->width;
	box[3] = shape->bounds.bottom < surface->height ? shape->bounds.bottom : surface->height;
	clip = surface->state.clip;
	if (clip != NULL && clip->plain) {
		if (box[0] < clip->box[0])
			box[0] = clip->box[0];
		if (box[1] < clip->box[1])
			box[1] = clip->box[1];
		if (box[2] > clip->box[2])
			box[2] = clip->box[2];
		if (box[3] > clip->box[3])
			box[3] = clip->box[3];
	}
	if (box[2] <= box[0] || box[3] <= box[1])
		return 0;

	/* One mask, or tiles. */
	if (box[2] - box[0] <= CANVAS_COVERAGE_SIDE && box[3] - box[1] <= CANVAS_COVERAGE_SIDE)
		error = canvas_record_small(surface, kind, color, fill, shape, box);
	else
		error = canvas_record_tiles(surface, kind, color, fill, shape, box);
	if (error != 0)
		return error;

	/* Succeeded: the shape is recorded. */
	return 0;
}

/* Records a small shape's coverage as one quad with one mask of its box.  Returns 0, or ENOMEM. */
static int
canvas_record_small(
	struct canvas_surface *surface,
	int kind,
	uint32_t color,
	struct canvas_fill *fill,
	const struct vec_coverage *shape,
	const int box[4])
{
	struct canvas_mask *mask;
	struct canvas_quad quad;
	struct canvas_quad part;
	size_t index;
	int width;
	int row;
	int covered;
	int error;

	/* A mask of the box, clear where the shape is not. */
	width = box[2] - box[0];
	mask = canvas_mask_create(width, box[3] - box[1]);
	if (mask == NULL)
		return ENOMEM;

	/* The full tiles of each run. */
	for (index = 0; index < shape->run_count; index++) {
		memset(&part, 0, sizeof(part));
		part.left = shape->runs[index].tx * VEC_TILE_SIZE;
		part.top = shape->runs[index].ty * VEC_TILE_SIZE;
		part.right = (shape->runs[index].tx + shape->runs[index].count) * VEC_TILE_SIZE;
		part.bottom = part.top + VEC_TILE_SIZE;
		if (!canvas_cut_quad(&part, box))
			continue;
		for (row = part.top; row < part.bottom; row++)
			memset(mask->alpha + (size_t)(row - box[1]) * (size_t)width + (size_t)(part.left - box[0]), 255, (size_t)(part.right - part.left));
	}

	/* The partly covered tiles, their rows from where the box starts in them. */
	for (index = 0; index < shape->tile_count; index++) {
		memset(&part, 0, sizeof(part));
		part.left = shape->tiles[index].tx * VEC_TILE_SIZE;
		part.top = shape->tiles[index].ty * VEC_TILE_SIZE;
		part.right = part.left + VEC_TILE_SIZE;
		part.bottom = part.top + VEC_TILE_SIZE;
		if (!canvas_cut_quad(&part, box))
			continue;
		for (row = part.top; row < part.bottom; row++)
			memcpy(mask->alpha + (size_t)(row - box[1]) * (size_t)width + (size_t)(part.left - box[0]),
			    shape->tiles[index].alpha + (size_t)(part.mask_y + row - part.top) * VEC_TILE_SIZE + (size_t)part.mask_x,
			    (size_t)(part.right - part.left));
	}

	/* A gradient's box the shape covers wholly needs no mask. */
	covered = fill != NULL;
	for (index = 0; covered && index < (size_t)width * (size_t)(box[3] - box[1]); index++) {
		if (mask->alpha[index] != 255U)
			covered = 0;
	}

	/* One quad over the box, cut by the mask. */
	memset(&quad, 0, sizeof(quad));
	quad.left = box[0];
	quad.top = box[1];
	quad.right = box[2];
	quad.bottom = box[3];
	quad.color = color;
	quad.coverage = 255U;
	quad.mask = covered ? 0U : 1U;
	error = canvas_record_quads(surface, kind, fill, &quad, 1U, &mask, covered ? 0U : 1U);
	canvas_mask_release(mask);
	if (error != 0)
		return error;
	wb_stats_add(WB_STAT_CANVAS_QUADS_COUNT, 1);

	/* Succeeded: the shape is recorded. */
	return 0;
}

/*
 * Records a shape's coverage as a quad for each run of full tiles and one
 * for each partly covered tile, whose alphas are packed into masks of
 * CANVAS_COVERAGE_TILES_MASK tiles at most.  A gradient's partly covered tile
 * that is a rectangle of whole pixels needs no mask.  Returns 0, or ENOMEM.
 */
static int
canvas_record_tiles(
	struct canvas_surface *surface,
	int kind,
	uint32_t color,
	struct canvas_fill *fill,
	const struct vec_coverage *shape,
	const int box[4])
{
	struct canvas_quad *quads;
	struct canvas_quad *quad;
	struct canvas_mask **masks;
	struct canvas_mask *mask;
	unsigned char *alpha;
	size_t mask_count;
	size_t made;
	size_t count;
	size_t index;
	size_t slot;
	size_t tiles;
	size_t across;
	size_t masked;
	size_t packed;
	int solid[4];
	int cut;
	int column;
	int line;
	int row;
	int error;

	/* Room for a quad of each run and tile, and the masks of the tiles that need one. */
	if (shape->run_count + shape->tile_count == 0U)
		return 0;
	masked = shape->tile_count;
	for (index = 0; fill != NULL && index < shape->tile_count; index++) {
		cut = canvas_tile_solid(shape->tiles[index].alpha, solid);
		if (cut)
			masked--;
	}
	mask_count = (masked + CANVAS_COVERAGE_TILES_MASK - 1U) / CANVAS_COVERAGE_TILES_MASK;
	quads = calloc(shape->run_count + shape->tile_count, sizeof(*quads));
	if (quads == NULL)
		return ENOMEM;
	masks = calloc(mask_count == 0U ? 1U : mask_count, sizeof(*masks));
	if (masks == NULL) {
		free(quads);
		return ENOMEM;
	}

	/* The runs of full tiles. */
	count = 0;
	for (index = 0; index < shape->run_count; index++) {
		quad = &quads[count];
		quad->left = shape->runs[index].tx * VEC_TILE_SIZE;
		quad->top = shape->runs[index].ty * VEC_TILE_SIZE;
		quad->right = (shape->runs[index].tx + shape->runs[index].count) * VEC_TILE_SIZE;
		quad->bottom = quad->top + VEC_TILE_SIZE;
		quad->color = color;
		quad->coverage = 255U;
		if (canvas_cut_quad(quad, box))
			count++;
	}

	/* The partly covered tiles, each in its place of its group's mask. */
	error = 0;
	made = 0;
	mask = NULL;
	across = 0;
	packed = 0;
	for (index = 0; index < shape->tile_count; index++) {
		/* A gradient's tile that is a rectangle of whole pixels is that rectangle's quad. */
		if (fill != NULL) {
			cut = canvas_tile_solid(shape->tiles[index].alpha, solid);
			if (cut) {
				quad = &quads[count];
				memset(quad, 0, sizeof(*quad));
				quad->left = shape->tiles[index].tx * VEC_TILE_SIZE + solid[0];
				quad->top = shape->tiles[index].ty * VEC_TILE_SIZE + solid[1];
				quad->right = shape->tiles[index].tx * VEC_TILE_SIZE + solid[2];
				quad->bottom = shape->tiles[index].ty * VEC_TILE_SIZE + solid[3];
				quad->color = color;
				quad->coverage = 255U;
				if (canvas_cut_quad(quad, box))
					count++;
				continue;
			}
		}

		slot = packed % CANVAS_COVERAGE_TILES_MASK;
		if (slot == 0U) {
			tiles = masked - packed;
			if (tiles > CANVAS_COVERAGE_TILES_MASK)
				tiles = CANVAS_COVERAGE_TILES_MASK;
			across = tiles < CANVAS_COVERAGE_TILES_ACROSS ? tiles : CANVAS_COVERAGE_TILES_ACROSS;
			mask = canvas_mask_create((int)(across * VEC_TILE_SIZE), (int)((tiles + across - 1U) / across) * VEC_TILE_SIZE);
			if (mask == NULL) {
				error = ENOMEM;
				break;
			}
			masks[made++] = mask;
		}

		/* The tile's alphas at its place. */
		packed++;
		column = (int)(slot % across) * VEC_TILE_SIZE;
		line = (int)(slot / across) * VEC_TILE_SIZE;
		for (row = 0; row < VEC_TILE_SIZE; row++) {
			alpha = mask->alpha + (size_t)(line + row) * (size_t)mask->width + (size_t)column;
			memcpy(alpha, shape->tiles[index].alpha + (size_t)row * VEC_TILE_SIZE, VEC_TILE_SIZE);
		}

		/* The tile's quad, its mask's texels from where the box starts in it. */
		quad = &quads[count];
		memset(quad, 0, sizeof(*quad));
		quad->left = shape->tiles[index].tx * VEC_TILE_SIZE;
		quad->top = shape->tiles[index].ty * VEC_TILE_SIZE;
		quad->right = quad->left + VEC_TILE_SIZE;
		quad->bottom = quad->top + VEC_TILE_SIZE;
		quad->color = color;
		quad->coverage = 255U;
		quad->mask = (uint32_t)made;
		quad->mask_x = column;
		quad->mask_y = line;
		if (canvas_cut_quad(quad, box))
			count++;
	}

	/* All the quads at once. */
	if (error == 0)
		error = canvas_record_quads(surface, kind, fill, quads, count, masks, made);
	if (error == 0)
		wb_stats_add(WB_STAT_CANVAS_QUADS_COUNT, (int64_t)count);

	/* The record holds the masks it took. */
	for (index = 0; index < made; index++)
		canvas_mask_release(masks[index]);
	free(masks);
	free(quads);
	if (error != 0)
		return error;

	/* Succeeded: the shape is recorded. */
	return 0;
}

/* Adds a shape's quads to the record, in their colors or (fill not NULL) painted by a gradient.  Returns 0, or ENOMEM. */
static int
canvas_record_quads(
	struct canvas_surface *surface,
	int kind,
	struct canvas_fill *fill,
	const struct canvas_quad *quads,
	size_t count,
	struct canvas_mask *const *masks,
	size_t mask_count)
{
	int error;

	/* The colors are the quads' own, or the fill's. */
	if (fill != NULL)
		error = canvas_log_fill(surface->log, fill, quads, count, masks, mask_count);
	else
		error = canvas_log_quads(surface->log, kind, quads, count, masks, mask_count);
	return error;
}

/* Cuts a quad to a box, its mask's place moving with its corner; 0 when nothing is left. */
static int
canvas_cut_quad(
	struct canvas_quad *quad,
	const int box[4])
{
	/* Each side into the box. */
	if (quad->left < box[0]) {
		quad->mask_x += box[0] - quad->left;
		quad->left = box[0];
	}
	if (quad->top < box[1]) {
		quad->mask_y += box[1] - quad->top;
		quad->top = box[1];
	}
	if (quad->right > box[2])
		quad->right = box[2];
	if (quad->bottom > box[3])
		quad->bottom = box[3];

	/* Succeeded: whether anything is left. */
	return quad->right > quad->left && quad->bottom > quad->top;
}

/*
 * Tells whether a tile's alphas are 255 in one rectangle of it and 0 around
 * it; the rectangle's left, top, right and bottom in the tile are then in
 * solid.
 */
static int
canvas_tile_solid(
	const unsigned char *alpha,
	int solid[4])
{
	int left;
	int top;
	int right;
	int bottom;
	int row;
	int column;
	int inside;

	/* The bounds of the pixels that are not empty. */
	left = VEC_TILE_SIZE;
	top = VEC_TILE_SIZE;
	right = 0;
	bottom = 0;
	for (row = 0; row < VEC_TILE_SIZE; row++) {
		for (column = 0; column < VEC_TILE_SIZE; column++) {
			if (alpha[row * VEC_TILE_SIZE + column] == 0U)
				continue;
			if (column < left)
				left = column;
			if (row < top)
				top = row;
			if (column >= right)
				right = column + 1;
			if (row >= bottom)
				bottom = row + 1;
		}
	}
	if (right <= left || bottom <= top)
		return 0;

	/* Every one of them full. */
	for (row = top; row < bottom; row++) {
		for (column = left; column < right; column++) {
			inside = alpha[row * VEC_TILE_SIZE + column] == 255U;
			if (!inside)
				return 0;
		}
	}

	/* Succeeded: the rectangle. */
	solid[0] = left;
	solid[1] = top;
	solid[2] = right;
	solid[3] = bottom;
	return 1;
}

/* Paints a picture drawn apart over the canvas's pixels, each pixel over the one there. */
static void
canvas_layer_paint(
	struct canvas_surface *surface,
	const struct canvas_layer *layer)
{
	const uint32_t *source;
	uint32_t *pixels;
	int row;
	int column;

	/* Each row of the picture, which is on the canvas. */
	for (row = 0; row < layer->picture.height; row++) {
		source = layer->picture.pixels + (size_t)row * (size_t)layer->picture.width;
		pixels = surface->out.pixels + (size_t)(layer->top + row) * (size_t)surface->out.stride + (size_t)layer->left;
		for (column = 0; column < layer->picture.width; column++) {
			if ((source[column] >> 24) == 0U)
				continue;
			pixels[column] = canvas_composite_pixel(pixels[column], source[column], 255U);
		}
	}
}
