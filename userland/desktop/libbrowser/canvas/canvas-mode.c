/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's compositing (globalCompositeOperation) other than
 * source-over.
 *
 * Such a drawing is made source-over into a transparent picture of its own,
 * without the clip, the global alpha or the compositing, and that picture is
 * then laid on the canvas by the mode's formula (Compositing and Blending
 * Level 1), cut by the clip.  The drawing functions know nothing of the
 * modes: each is begun by canvas_apart_begin and ended by canvas_apart_end,
 * and canvas_begin (canvas-surface.c) gives them the picture to draw into.
 * A drawing is one shape: the paint's alpha and the global alpha are applied
 * to the picture as a whole, so what overlaps within a drawing is not
 * darkened twice.
 *
 * The modes source-in, source-out, destination-in, destination-atop and
 * copy change every pixel of the clip, also where the shape is not; the
 * others only where it is.  The clip's coverage mixes the result with what
 * was there.  An opaque canvas is worked on with a backdrop of alpha 1 and
 * stays opaque.
 *
 * A record keeps a drawing under source-over with a shadow or a filter, and
 * one under source-atop, destination-over, destination-out, lighter or xor,
 * as the picture drawn apart, with the clip's coverage in its alpha, laid by
 * a run of that kind: each of those takes the backdrop by a factor of 1 or
 * of 1 less the source's alpha, so scaling the source by the coverage mixes
 * as the clip does.  Not so lighter where a color saturates, nor a shadow and
 * its shape laid over one another first, so under a clip of another shape
 * than a box lighter draws into pixels and the two are put one by one.
 * Another mode draws the record into pixels first.
 */

#include "canvas/canvas.h"

#include "paint/blend.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The parts of the source and the backdrop a mode that does not blend adds up. */
struct canvas_factors {
	float source;
	float backdrop;
};

static int canvas_apart_kind(const struct canvas_surface *surface);
static int canvas_apart_clip_empty(const struct canvas_clip *clip);
static int canvas_apart_whole(int mode);
static void canvas_apart_seen(const struct canvas_surface *surface, int area[4]);
static void canvas_apart_open(struct canvas_surface *surface, struct canvas_apart *apart);
static int canvas_apart_join(const struct canvas_surface *surface, const struct canvas_apart *shadow, struct canvas_apart *apart);
static void canvas_apart_add(struct img_bitmap *picture, const int area[4], const struct canvas_apart *apart);
static void canvas_apart_put(struct canvas_surface *surface, const struct canvas_apart *apart, int *note);
static void canvas_apart_record(struct canvas_surface *surface, const struct canvas_apart *apart, const int area[4], const unsigned char *cover, int *note);
static int canvas_apart_picture(const struct canvas_apart *apart, const int area[4], const unsigned char *cover, struct img_bitmap *picture);
static void canvas_apart_restore(struct canvas_surface *surface, const struct canvas_apart *apart);
static unsigned char *canvas_apart_cover(const struct canvas_clip *clip, const int area[4]);
static void canvas_apart_tile(unsigned char *cover, const int area[4], int left, int top, int right, int bottom, const unsigned char *alpha, int stride);
static void canvas_apart_lay(struct canvas_surface *surface, const struct canvas_apart *apart, const int area[4], const unsigned char *cover);
static uint32_t canvas_apart_pixel(uint32_t backdrop, uint32_t source, float alpha, int mode, int opaque, float cover);
static struct canvas_factors canvas_apart_factors(int mode, float source_alpha, float backdrop_alpha);
static float canvas_apart_unit(float value);

/*
 * Begins a drawing with the surface's compositing: paint is the fill or the
 * stroke the drawing uses (NULL for a picture).  Returns 0 when nothing is
 * to be drawn, 1 when the drawing is to be made, followed by
 * canvas_apart_end: under source-over apart does nothing, and under another
 * mode the drawing goes into a picture apart.
 */
int
canvas_apart_begin(
	struct canvas_surface *surface,
	struct canvas_apart *apart,
	struct canvas_paint *paint)
{
	struct canvas_inverse inverse;
	struct canvas_state *state;
	unsigned alpha;
	int plain;
	int empty;
	int error;

	/* Source-over without a shadow draws on the canvas as it is. */
	memset(apart, 0, sizeof(*apart));
	state = &surface->state;
	plain = canvas_state_is_plain(state);
	if (plain)
		return 1;

	/* A canvas without a size, a transform that flattens it or a clip of nothing takes no drawing of any mode. */
	if (surface->width <= 0 || surface->height <= 0 || surface->width > CANVAS_SIDE_MAX || surface->height > CANVAS_SIDE_MAX)
		return 0;
	error = canvas_matrix_invert(&inverse, &state->matrix);
	if (error != 0)
		return 0;
	empty = canvas_apart_clip_empty(state->clip);
	if (empty)
		return 0;

	/* A record keeps the drawing as a picture laid by its mode, or else the mode reads the canvas's pixels. */
	apart->kind = canvas_apart_kind(surface);
	if (apart->kind < 0) {
		error = canvas_settle(surface);
		if (error != 0)
			return 0;
	}

	/* While the drawing goes apart nothing is written into a record: one kept is put away. */
	apart->log = surface->log;
	surface->log = NULL;

	/* What the drawing is made with is put away, and set to draw the shape itself. */
	apart->active = 1;
	apart->composite = state->composite;
	apart->clip = state->clip;
	apart->global_alpha = state->global_alpha;
	apart->opaque = surface->opaque;
	apart->alpha = state->global_alpha;
	apart->paint = paint;
	if (paint != NULL) {
		apart->saved = *paint;

		/* A color is drawn opaque, its alpha given to the whole picture; clear takes where the shape is, whatever its paint. */
		if (state->composite == CANVAS_COMPOSITE_CLEAR) {
			paint->color = 0xff000000U;
			paint->source = NULL;
		} else if (paint->source == NULL) {
			alpha = (paint->color >> 24) & 0xffU;
			apart->alpha = (double)alpha / 255.0 * state->global_alpha;
			paint->color |= 0xff000000U;
		}
	}
	if (state->composite == CANVAS_COMPOSITE_CLEAR)
		apart->alpha = 1.0;
	state->clip = NULL;
	state->composite = CANVAS_COMPOSITE_SOURCE_OVER;
	state->global_alpha = 1.0;
	surface->opaque = 0;
	surface->apart = apart;

	/* A shadow or a filter needs a larger window than the canvas. */
	apart->width = surface->width;
	apart->height = surface->height;
	apart->matrix = state->matrix;
	if (apart->composite != CANVAS_COMPOSITE_CLEAR)
		canvas_apart_open(surface, apart);

	/* What the drawing draws has no shadow or filter of its own (a text draws its emoji as pictures). */
	apart->shadow_color = state->shadow_color;
	apart->filter = state->filter;
	state->shadow_color = 0U;
	state->filter = NULL;

	/* Succeeded: the drawing goes apart. */
	return 1;
}

/*
 * Gives a drawing apart the picture to draw into, over the rectangle
 * left..right, top..bottom (cut to the canvas) and what was asked before, as
 * canvas_begin does for a drawing on the canvas.  Returns 0 with *note
 * CANVAS_NOTE_NONE, or ENOENT when there is nothing to draw on.
 */
int
canvas_apart_window(
	struct canvas_surface *surface,
	int left,
	int top,
	int right,
	int bottom,
	int *note)
{
	struct canvas_apart *apart;
	struct img_bitmap grown;
	int width;
	int height;
	int row;
	int error;

	/* The part of the rectangle on the canvas. */
	apart = surface->apart;
	*note = CANVAS_NOTE_NONE;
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

	/* With what was asked before, when there is a picture already. */
	if (apart->picture.pixels != NULL) {
		if (left > apart->left)
			left = apart->left;
		if (top > apart->top)
			top = apart->top;
		if (right < apart->left + apart->picture.width)
			right = apart->left + apart->picture.width;
		if (bottom < apart->top + apart->picture.height)
			bottom = apart->top + apart->picture.height;
	}
	width = right - left;
	height = bottom - top;

	/* A picture that large, with what was drawn before in its place. */
	if (apart->picture.pixels == NULL || width != apart->picture.width || height != apart->picture.height) {
		error = img_bitmap_create(&grown, width, height);
		if (error != 0)
			return ENOENT;
		if (apart->picture.pixels != NULL) {
			for (row = 0; row < apart->picture.height; row++)
				memcpy(grown.pixels + (size_t)(apart->top - top + row) * (size_t)width + (size_t)(apart->left - left), apart->picture.pixels + (size_t)row * (size_t)apart->picture.width, (size_t)apart->picture.width * sizeof(*grown.pixels));
			img_bitmap_release(&apart->picture);
		}
		apart->picture = grown;
		apart->left = left;
		apart->top = top;
	}

	/* The drawing goes into it. */
	surface->out.pixels = apart->picture.pixels;
	surface->out.stride = apart->picture.width;
	surface->out.left = apart->left;
	surface->out.top = apart->top;
	surface->out.right = apart->left + apart->picture.width;
	surface->out.bottom = apart->top + apart->picture.height;
	return 0;
}

/*
 * Gives the path a drawing apart draws: the path itself, or a copy moved
 * into the drawing's window, which canvas_apart_end lets go of.
 */
const struct vec_path *
canvas_apart_path(
	struct canvas_apart *apart,
	const struct vec_path *path)
{
	struct vec_matrix shift;

	/* A window that starts where the canvas does. */
	if (apart->origin_x == 0 && apart->origin_y == 0)
		return path;

	/* Each point moved: its place on the canvas less the window's corner. */
	vec_matrix_identity(&shift);
	shift.e = -(float)apart->origin_x;
	shift.f = -(float)apart->origin_y;
	canvas_path_add(&apart->moved, path, &shift);

	/* Succeeded: the moved path. */
	return &apart->moved;
}

/*
 * Ends a drawing canvas_apart_begin started: the state is given back, and the
 * picture drawn apart is laid on the canvas by the mode, within the clip,
 * after its shadow.  *note says what the page must be told.
 */
void
canvas_apart_end(
	struct canvas_surface *surface,
	struct canvas_apart *apart,
	int *note)
{
	struct canvas_apart shadow;
	int seen[4];
	int first;
	int joined;
	int error;
	double scale;

	/* Source-over drew on the canvas already. */
	if (!apart->active)
		return;

	/* The state back, the picture placed on the canvas, and the moved path let go of. */
	canvas_apart_restore(surface, apart);
	apart->left += apart->origin_x;
	apart->top += apart->origin_y;
	vec_path_release(&apart->moved);

	/* The filter, over the drawing with its paint's alpha but not the global one; one there is no memory for is left out. */
	if (apart->filter != NULL && apart->filter->count != 0 && apart->composite != CANVAS_COMPOSITE_CLEAR && apart->picture.pixels != NULL) {
		scale = apart->global_alpha > 0.0 ? apart->alpha / apart->global_alpha : 0.0;
		error = canvas_filter_apply(apart->filter, scale, &apart->picture, &apart->left, &apart->top);
		if (error == 0)
			apart->alpha = apart->global_alpha;
	}

	/* The shadow, as a drawing of its own; one there is no memory for is left out. */
	first = CANVAS_NOTE_NONE;
	if (apart->shadow) {
		shadow = *apart;
		memset(&shadow.picture, 0, sizeof(shadow.picture));
		error = ENOENT;
		canvas_apart_seen(surface, seen);
		if (apart->picture.pixels != NULL)
			error = canvas_shadow_make(&surface->state, &apart->picture, apart->left, apart->top, seen, &shadow.picture, &shadow.left, &shadow.top);
		/*
		 * A record takes the shadow and the shape laid over one another as one
		 * picture under source-over, where the clip covers pixels wholly, else
		 * each by itself, so the clip mixes each as drawing directly does.
		 */
		if (error == 0) {
			joined = 0;
			if (surface->log != NULL && apart->kind == CANVAS_RUN_OVER && (apart->clip == NULL || apart->clip->plain))
				joined = canvas_apart_join(surface, &shadow, apart);
			if (!joined)
				canvas_apart_put(surface, &shadow, &first);
		}
		img_bitmap_release(&shadow.picture);
	}

	/* The drawing over it. */
	canvas_apart_put(surface, apart, note);
	if (first > *note)
		*note = first;
	img_bitmap_release(&apart->picture);
}

/* Moves a drawing with a shadow or a filter into a window that also holds what is brought onto the canvas from outside it. */
static void
canvas_apart_open(
	struct canvas_surface *surface,
	struct canvas_apart *apart)
{
	struct canvas_state *state;
	int seen[4];
	int window[4];
	int filtering;
	int width;
	int height;

	/* The window for the pixels the clip leaves, when there is a shadow. */
	state = &surface->state;
	state->clip = apart->clip;
	canvas_apart_seen(surface, seen);
	state->clip = NULL;
	apart->shadow = canvas_shadow_window(state, seen, window);
	if (!apart->shadow)
		memcpy(window, seen, sizeof(window));

	/* A drawing with neither a shadow nor a filter with a function keeps the canvas as its window. */
	filtering = 0;
	if (state->filter != NULL && state->filter->count != 0)
		filtering = 1;
	if (!apart->shadow && !filtering)
		return;

	/* The pixels the filter brings into it; a window longer than a canvas may be is not opened, and casts no shadow. */
	if (filtering)
		canvas_filter_window(state->filter, window);
	width = window[2] - window[0];
	height = window[3] - window[1];
	if (width > CANVAS_SIDE_MAX || height > CANVAS_SIDE_MAX) {
		apart->shadow = 0;
		return;
	}

	/* The drawing sees a canvas of the window's size, its transform moved by the window's corner. */
	apart->origin_x = window[0];
	apart->origin_y = window[1];
	surface->width = width;
	surface->height = height;
	state->matrix.e -= (float)window[0];
	state->matrix.f -= (float)window[1];
}

/* Gives the box of the canvas's pixels the clip leaves. */
static void
canvas_apart_seen(
	const struct canvas_surface *surface,
	int area[4])
{
	const struct canvas_clip *clip;

	/* The clip's box, or the canvas's. */
	area[0] = 0;
	area[1] = 0;
	area[2] = surface->width;
	area[3] = surface->height;
	clip = surface->state.clip;
	if (clip != NULL) {
		if (clip->plain) {
			area[0] = clip->box[0];
			area[1] = clip->box[1];
			area[2] = clip->box[2];
			area[3] = clip->box[3];
		} else {
			area[0] = clip->cover.bounds.left;
			area[1] = clip->cover.bounds.top;
			area[2] = clip->cover.bounds.right;
			area[3] = clip->cover.bounds.bottom;
		}
	}

	/* Held on the canvas. */
	if (area[0] < 0)
		area[0] = 0;
	if (area[1] < 0)
		area[1] = 0;
	if (area[2] > surface->width)
		area[2] = surface->width;
	if (area[3] > surface->height)
		area[3] = surface->height;
}

/* Lays the picture of a drawing apart on the canvas by its mode, within the clip.  *note says what the page must be told. */
static void
canvas_apart_put(
	struct canvas_surface *surface,
	const struct canvas_apart *apart,
	int *note)
{
	const struct canvas_clip *clip;
	unsigned char *cover;
	int area[4];
	int whole;
	int error;

	/* The pixels the mode may change: the clip's, or those of the shape within it. */
	*note = CANVAS_NOTE_NONE;
	clip = surface->state.clip;
	canvas_apart_seen(surface, area);
	whole = canvas_apart_whole(apart->composite);
	if (!whole && apart->picture.pixels == NULL)
		return;
	if (!whole) {
		if (area[0] < apart->left)
			area[0] = apart->left;
		if (area[1] < apart->top)
			area[1] = apart->top;
		if (area[2] > apart->left + apart->picture.width)
			area[2] = apart->left + apart->picture.width;
		if (area[3] > apart->top + apart->picture.height)
			area[3] = apart->top + apart->picture.height;
	}

	/* A clip of another shape mixes by its coverage; without the memory for it the drawing is dropped. */
	cover = NULL;
	if (area[2] > area[0] && area[3] > area[1] && clip != NULL && !clip->plain) {
		cover = canvas_apart_cover(clip, area);
		if (cover == NULL)
			area[2] = area[0];
	}

	/* Into the record where it keeps the drawing, else laid on the canvas's pixels. */
	if (area[2] > area[0] && area[3] > area[1]) {
		if (surface->log != NULL && apart->kind >= 0) {
			canvas_apart_record(surface, apart, area, cover, note);
		} else {
			error = canvas_touch(surface, area[0], area[1], area[2], area[3], 0, note);
			if (error == 0)
				canvas_apart_lay(surface, apart, area, cover);
			else
				*note = CANVAS_NOTE_NONE;
		}
	}
	free(cover);
}

/*
 * Puts the picture of a drawing apart into the record over an area, with the
 * clip's coverage (NULL for all of it) in its alpha, or lays it on the
 * pixels where the canvas keeps no record any more.
 */
static void
canvas_apart_record(
	struct canvas_surface *surface,
	const struct canvas_apart *apart,
	const int area[4],
	const unsigned char *cover,
	int *note)
{
	struct img_bitmap picture;
	int made;
	int error;

	/* The picture the record keeps; without its memory the record is drawn into pixels. */
	made = canvas_apart_picture(apart, area, cover, &picture);
	if (!made) {
		error = canvas_touch(surface, area[0], area[1], area[2], area[3], 0, note);
		if (error == 0)
			canvas_apart_lay(surface, apart, area, cover);
		else
			*note = CANVAS_NOTE_NONE;
		return;
	}

	/* The canvas ready: with its record still, or with pixels. */
	error = canvas_begin(surface, area[0], area[1], area[2], area[3], 0, note);
	if (error != 0) {
		*note = CANVAS_NOTE_NONE;
		img_bitmap_release(&picture);
		return;
	}

	/* The record takes the picture, or (drawn into pixels) they take the drawing. */
	if (surface->log != NULL)
		(void)canvas_emit_picture(surface, apart->kind, &picture, area[0], area[1]);
	else
		canvas_apart_lay(surface, apart, area, cover);
	img_bitmap_release(&picture);
}

/*
 * Makes the picture a record keeps of a drawing apart over an area: its
 * colors, their alpha scaled by the drawing's and by the clip's coverage.
 * Returns 1, or 0 without the memory.
 */
static int
canvas_apart_picture(
	const struct canvas_apart *apart,
	const int area[4],
	const unsigned char *cover,
	struct img_bitmap *picture)
{
	uint32_t *pixels;
	uint32_t source;
	float alpha;
	float part;
	unsigned level;
	int width;
	int row;
	int column;
	int error;

	/* Transparent to start with. */
	width = area[2] - area[0];
	error = img_bitmap_create(picture, width, area[3] - area[1]);
	if (error != 0)
		return 0;

	/* Each pixel of the drawing in the area. */
	alpha = canvas_apart_unit((float)apart->alpha);
	for (row = area[1]; row < area[3]; row++) {
		pixels = picture->pixels + (size_t)(row - area[1]) * (size_t)picture->width;
		for (column = area[0]; column < area[2]; column++) {
			if (column < apart->left || row < apart->top || column >= apart->left + apart->picture.width || row >= apart->top + apart->picture.height)
				continue;
			source = apart->picture.pixels[(size_t)(row - apart->top) * (size_t)apart->picture.width + (size_t)(column - apart->left)];
			part = 1.0f;
			if (cover != NULL)
				part = (float)cover[(size_t)(row - area[1]) * (size_t)width + (size_t)(column - area[0])] / 255.0f;
			level = (unsigned)((float)(source >> 24) * alpha * part + 0.5f);
			if (level != 0U)
				pixels[column - area[0]] = (level << 24) | (source & 0x00ffffffU);
		}
	}

	/* Succeeded: the picture. */
	return 1;
}

/*
 * Lays the shape over its shadow into one picture, which the drawing then
 * is, its alpha taken in: the two extents cut to what the clip leaves.
 * Returns 1, or 0 when there is nothing to lay them into (each is put by
 * itself then).
 */
static int
canvas_apart_join(
	const struct canvas_surface *surface,
	const struct canvas_apart *shadow,
	struct canvas_apart *apart)
{
	struct img_bitmap joined;
	int seen[4];
	int area[4];
	int error;

	/* Both pictures, or nothing to join. */
	if (apart->picture.pixels == NULL || shadow->picture.pixels == NULL)
		return 0;

	/* The box of the two, cut to what the clip leaves. */
	area[0] = shadow->left;
	if (apart->left < area[0])
		area[0] = apart->left;
	area[1] = shadow->top;
	if (apart->top < area[1])
		area[1] = apart->top;
	area[2] = shadow->left + shadow->picture.width;
	if (apart->left + apart->picture.width > area[2])
		area[2] = apart->left + apart->picture.width;
	area[3] = shadow->top + shadow->picture.height;
	if (apart->top + apart->picture.height > area[3])
		area[3] = apart->top + apart->picture.height;
	canvas_apart_seen(surface, seen);
	if (area[0] < seen[0])
		area[0] = seen[0];
	if (area[1] < seen[1])
		area[1] = seen[1];
	if (area[2] > seen[2])
		area[2] = seen[2];
	if (area[3] > seen[3])
		area[3] = seen[3];
	if (area[2] <= area[0] || area[3] <= area[1])
		return 0;

	/* The shadow first, the shape over it. */
	error = img_bitmap_create(&joined, area[2] - area[0], area[3] - area[1]);
	if (error != 0)
		return 0;
	canvas_apart_add(&joined, area, shadow);
	canvas_apart_add(&joined, area, apart);

	/* Succeeded: the drawing is the joined picture. */
	img_bitmap_release(&apart->picture);
	apart->picture = joined;
	apart->left = area[0];
	apart->top = area[1];
	apart->alpha = 1.0;
	return 1;
}

/* Lays a drawing's picture, scaled by its alpha, source-over on a transparent picture over an area. */
static void
canvas_apart_add(
	struct img_bitmap *picture,
	const int area[4],
	const struct canvas_apart *apart)
{
	uint32_t *pixels;
	uint32_t source;
	int row;
	int column;

	/* Each pixel of the drawing that lies in the area. */
	for (row = area[1]; row < area[3]; row++) {
		pixels = picture->pixels + (size_t)(row - area[1]) * (size_t)picture->width;
		for (column = area[0]; column < area[2]; column++) {
			if (column < apart->left || row < apart->top || column >= apart->left + apart->picture.width || row >= apart->top + apart->picture.height)
				continue;
			source = apart->picture.pixels[(size_t)(row - apart->top) * (size_t)apart->picture.width + (size_t)(column - apart->left)];
			pixels[column - area[0]] = canvas_apart_pixel(pixels[column - area[0]], source, (float)apart->alpha, CANVAS_COMPOSITE_SOURCE_OVER, 0, 1.0f);
		}
	}
}

/*
 * Draws nothing: what a drawing of nothing is to the surface's compositing
 * (drawImage of a canvas never drawn on), which under the modes that change
 * every pixel of the clip clears it.
 */
void
canvas_draw_nothing(
	struct canvas_surface *surface,
	int *note)
{
	struct canvas_apart apart;
	int drawn;

	/* Begun and ended with nothing between. */
	*note = CANVAS_NOTE_NONE;
	drawn = canvas_apart_begin(surface, &apart, NULL);
	if (drawn)
		canvas_apart_end(surface, &apart, note);
}

/* Tells whether a clip holds no pixel. */
static int
canvas_apart_clip_empty(
	const struct canvas_clip *clip)
{
	/* No clip holds every pixel. */
	if (clip == NULL)
		return 0;

	/* A box of no area, or a coverage of no extent. */
	if (clip->plain)
		return clip->box[2] <= clip->box[0] || clip->box[3] <= clip->box[1];
	return clip->cover.bounds.right <= clip->cover.bounds.left || clip->cover.bounds.bottom <= clip->cover.bounds.top;
}

/*
 * Gives the kind of run a record keeps a drawing under the surface's
 * compositing as, or -1 when the drawing draws the record into pixels: a
 * surface without a record whose fills the page keeps, a mode that changes
 * pixels where the shape is not or mixes colors, one that takes alpha from
 * an opaque canvas, or lighter under a clip that covers pixels in part.
 */
static int
canvas_apart_kind(
	const struct canvas_surface *surface)
{
	/* Only a record the drawing side paints from what it keeps. */
	if (surface->log == NULL || surface->spares == NULL || !surface->spares->fills)
		return -1;

	/*
	 * The modes that change only where the shape is; an opaque canvas's alpha
	 * does not stay 1 where one takes it away, and lighter's sum saturates, so
	 * a picture scaled by a partial coverage is not the clip's mix.
	 */
	switch (surface->state.composite) {
	case CANVAS_COMPOSITE_SOURCE_OVER:
		return CANVAS_RUN_OVER;
	case CANVAS_COMPOSITE_SOURCE_ATOP:
		return CANVAS_RUN_ATOP;
	case CANVAS_COMPOSITE_DESTINATION_OVER:
		return CANVAS_RUN_UNDER;
	case CANVAS_COMPOSITE_LIGHTER:
		if (surface->state.clip != NULL && !surface->state.clip->plain)
			return -1;
		return CANVAS_RUN_LIGHTER;
	case CANVAS_COMPOSITE_DESTINATION_OUT:
		if (surface->opaque)
			return -1;
		return CANVAS_RUN_OUT;
	case CANVAS_COMPOSITE_XOR:
		if (surface->opaque)
			return -1;
		return CANVAS_RUN_XOR;
	default:
		break;
	}

	/* Succeeded: the record is drawn into pixels. */
	return -1;
}

/*
 * Lays one pixel of a picture's run (straight alpha) on the backdrop by the
 * mode of its kind.  An opaque canvas's backdrop has an alpha of 1, and the
 * modes a record keeps on one leave it so.
 */
uint32_t
canvas_mode_pixel(
	uint32_t backdrop,
	uint32_t source,
	int kind)
{
	uint32_t pixel;
	int mode;

	/* The mode the kind stands for. */
	mode = CANVAS_COMPOSITE_SOURCE_OVER;
	switch (kind) {
	case CANVAS_RUN_ATOP:
		mode = CANVAS_COMPOSITE_SOURCE_ATOP;
		break;
	case CANVAS_RUN_UNDER:
		mode = CANVAS_COMPOSITE_DESTINATION_OVER;
		break;
	case CANVAS_RUN_OUT:
		mode = CANVAS_COMPOSITE_DESTINATION_OUT;
		break;
	case CANVAS_RUN_LIGHTER:
		mode = CANVAS_COMPOSITE_LIGHTER;
		break;
	case CANVAS_RUN_XOR:
		mode = CANVAS_COMPOSITE_XOR;
		break;
	default:
		break;
	}

	/* Succeeded: the pixel by that mode, the whole of it covered. */
	pixel = canvas_apart_pixel(backdrop, source, 1.0f, mode, 0, 1.0f);
	return pixel;
}

/* Tells whether a mode changes pixels where the shape is not. */
static int
canvas_apart_whole(
	int mode)
{
	return mode == CANVAS_COMPOSITE_SOURCE_IN || mode == CANVAS_COMPOSITE_SOURCE_OUT || mode == CANVAS_COMPOSITE_DESTINATION_IN ||
	    mode == CANVAS_COMPOSITE_DESTINATION_ATOP || mode == CANVAS_COMPOSITE_COPY;
}

/* Gives the state and the surface back what canvas_apart_begin put away. */
static void
canvas_apart_restore(
	struct canvas_surface *surface,
	const struct canvas_apart *apart)
{
	/* The state, the paint, and the canvas's size and opacity. */
	surface->state.clip = apart->clip;
	surface->state.composite = apart->composite;
	surface->state.global_alpha = apart->global_alpha;
	surface->state.matrix = apart->matrix;
	surface->state.shadow_color = apart->shadow_color;
	surface->state.filter = apart->filter;
	surface->width = apart->width;
	surface->height = apart->height;
	if (apart->paint != NULL)
		*apart->paint = apart->saved;
	surface->opaque = apart->opaque;
	surface->apart = NULL;
	surface->log = apart->log;
}

/* Makes the coverage of a clip over an area, a byte to a pixel; NULL without the memory. */
static unsigned char *
canvas_apart_cover(
	const struct canvas_clip *clip,
	const int area[4])
{
	const struct vec_coverage *shape;
	unsigned char *cover;
	size_t index;
	int width;
	int height;
	int left;
	int top;

	/* Nothing covered to start with. */
	width = area[2] - area[0];
	height = area[3] - area[1];
	cover = calloc((size_t)width * (size_t)height, 1);
	if (cover == NULL)
		return NULL;

	/* The full tiles, then those partly covered. */
	shape = &clip->cover;
	for (index = 0; index < shape->run_count; index++) {
		left = shape->runs[index].tx * VEC_TILE_SIZE;
		top = shape->runs[index].ty * VEC_TILE_SIZE;
		canvas_apart_tile(cover, area, left, top, (shape->runs[index].tx + shape->runs[index].count) * VEC_TILE_SIZE, top + VEC_TILE_SIZE, NULL, 0);
	}
	for (index = 0; index < shape->tile_count; index++) {
		left = shape->tiles[index].tx * VEC_TILE_SIZE;
		top = shape->tiles[index].ty * VEC_TILE_SIZE;
		canvas_apart_tile(cover, area, left, top, left + VEC_TILE_SIZE, top + VEC_TILE_SIZE, shape->tiles[index].alpha, VEC_TILE_SIZE);
	}

	/* Succeeded: the coverage. */
	return cover;
}

/* Writes a tile's coverage (all of it when alpha is NULL) into the part of it in the area. */
static void
canvas_apart_tile(
	unsigned char *cover,
	const int area[4],
	int left,
	int top,
	int right,
	int bottom,
	const unsigned char *alpha,
	int stride)
{
	int origin_left;
	int origin_top;
	int width;
	int row;
	int column;

	/* The tile cut to the area; its alphas are indexed from its own corner. */
	origin_left = left;
	origin_top = top;
	if (left < area[0])
		left = area[0];
	if (top < area[1])
		top = area[1];
	if (right > area[2])
		right = area[2];
	if (bottom > area[3])
		bottom = area[3];

	/* Each pixel of what is left. */
	width = area[2] - area[0];
	for (row = top; row < bottom; row++) {
		for (column = left; column < right; column++) {
			cover[(size_t)(row - area[1]) * (size_t)width + (size_t)(column - area[0])] =
			    alpha == NULL ? 255U : alpha[(row - origin_top) * stride + (column - origin_left)];
		}
	}
}

/* Lays the picture drawn apart on the canvas's pixels over an area, by the mode and the clip's coverage (NULL for all of it). */
static void
canvas_apart_lay(
	struct canvas_surface *surface,
	const struct canvas_apart *apart,
	const int area[4],
	const unsigned char *cover)
{
	const struct canvas_output *out;
	uint32_t *pixels;
	uint32_t source;
	float part;
	int width;
	int row;
	int column;

	/* Each pixel of the area: the picture's, or nothing outside it. */
	out = &surface->out;
	width = area[2] - area[0];
	for (row = area[1]; row < area[3]; row++) {
		pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		for (column = area[0]; column < area[2]; column++) {
			source = 0;
			if (apart->picture.pixels != NULL && column >= apart->left && row >= apart->top &&
			    column < apart->left + apart->picture.width && row < apart->top + apart->picture.height)
				source = apart->picture.pixels[(size_t)(row - apart->top) * (size_t)apart->picture.width + (size_t)(column - apart->left)];
			part = 1.0f;
			if (cover != NULL)
				part = (float)cover[(size_t)(row - area[1]) * (size_t)width + (size_t)(column - area[0])] / 255.0f;
			if (part <= 0.0f)
				continue;
			pixels[column - out->left] = canvas_apart_pixel(pixels[column - out->left], source, (float)apart->alpha, apart->composite, surface->opaque, part);
		}
	}
}

/*
 * Lays one pixel of the source (straight alpha, scaled by alpha) on one of
 * the backdrop by a mode, and mixes the result with the backdrop by the
 * clip's coverage, in premultiplied colors.  An opaque canvas's backdrop has
 * an alpha of 1, and so has its result.
 */
static uint32_t
canvas_apart_pixel(
	uint32_t backdrop,
	uint32_t source,
	float alpha,
	int mode,
	int opaque,
	float cover)
{
	struct canvas_factors factors;
	float cb[3];
	float cs[3];
	float mixed[3];
	float result[3];
	float before[3];
	float source_alpha;
	float backdrop_alpha;
	float result_alpha;
	float scale;
	unsigned index;
	unsigned level[4];

	/* The colors, straight, from 0 to 1; a shape that is not there changes nothing under the modes that only change where it is. */
	source_alpha = (float)((source >> 24) & 0xffU) / 255.0f * canvas_apart_unit(alpha);
	if (source_alpha <= 0.0f && !canvas_apart_whole(mode))
		return backdrop;
	backdrop_alpha = opaque ? 1.0f : (float)((backdrop >> 24) & 0xffU) / 255.0f;
	for (index = 0; index < 3U; index++) {
		cs[index] = (float)((source >> (16U - index * 8U)) & 0xffU) / 255.0f;
		cb[index] = (float)((backdrop >> (16U - index * 8U)) & 0xffU) / 255.0f;
		before[index] = cb[index] * backdrop_alpha;
	}

	/* The result, premultiplied: a blend of the two colors, or the parts of each the mode adds. */
	if (mode >= CANVAS_COMPOSITE_MULTIPLY && mode <= CANVAS_COMPOSITE_LUMINOSITY) {
		paint_mix_color(mode - CANVAS_COMPOSITE_MULTIPLY + PAINT_BLEND_MULTIPLY, cb, cs, mixed);
		result_alpha = source_alpha + backdrop_alpha - source_alpha * backdrop_alpha;
		for (index = 0; index < 3U; index++)
			result[index] = source_alpha * (1.0f - backdrop_alpha) * cs[index] + source_alpha * backdrop_alpha * mixed[index] +
			    (1.0f - source_alpha) * backdrop_alpha * cb[index];
	} else {
		factors = canvas_apart_factors(mode, source_alpha, backdrop_alpha);
		result_alpha = source_alpha * factors.source + backdrop_alpha * factors.backdrop;
		for (index = 0; index < 3U; index++)
			result[index] = source_alpha * factors.source * cs[index] + before[index] * factors.backdrop;
	}
	result_alpha = canvas_apart_unit(result_alpha);

	/* Mixed with what was there by the clip. */
	if (cover < 1.0f) {
		result_alpha = backdrop_alpha + (result_alpha - backdrop_alpha) * cover;
		for (index = 0; index < 3U; index++)
			result[index] = before[index] + (result[index] - before[index]) * cover;
	}
	if (opaque)
		result_alpha = 1.0f;

	/* Straight again, in 8 bits. */
	level[3] = (unsigned)(result_alpha * 255.0f + 0.5f);
	if (level[3] == 0U)
		return 0;
	scale = 1.0f / result_alpha;
	for (index = 0; index < 3U; index++)
		level[index] = (unsigned)(canvas_apart_unit(result[index] * scale) * 255.0f + 0.5f);
	return (level[3] << 24) | (level[0] << 16) | (level[1] << 8) | level[2];
}

/* Gives the parts of the source and the backdrop a mode that does not blend adds up (Porter and Duff's, and lighter). */
static struct canvas_factors
canvas_apart_factors(
	int mode,
	float source_alpha,
	float backdrop_alpha)
{
	struct canvas_factors factors;

	/* Source-over's, unless the mode names others. */
	factors.source = 1.0f;
	factors.backdrop = 1.0f - source_alpha;
	switch (mode) {
	case CANVAS_COMPOSITE_SOURCE_IN:
		factors.source = backdrop_alpha;
		factors.backdrop = 0.0f;
		break;
	case CANVAS_COMPOSITE_SOURCE_OUT:
		factors.source = 1.0f - backdrop_alpha;
		factors.backdrop = 0.0f;
		break;
	case CANVAS_COMPOSITE_SOURCE_ATOP:
		factors.source = backdrop_alpha;
		break;
	case CANVAS_COMPOSITE_DESTINATION_OVER:
		factors.source = 1.0f - backdrop_alpha;
		factors.backdrop = 1.0f;
		break;
	case CANVAS_COMPOSITE_DESTINATION_IN:
		factors.source = 0.0f;
		factors.backdrop = source_alpha;
		break;
	case CANVAS_COMPOSITE_DESTINATION_OUT:
	case CANVAS_COMPOSITE_CLEAR:
		factors.source = 0.0f;
		break;
	case CANVAS_COMPOSITE_DESTINATION_ATOP:
		factors.source = 1.0f - backdrop_alpha;
		factors.backdrop = source_alpha;
		break;
	case CANVAS_COMPOSITE_LIGHTER:
		factors.backdrop = 1.0f;
		break;
	case CANVAS_COMPOSITE_COPY:
		factors.backdrop = 0.0f;
		break;
	case CANVAS_COMPOSITE_XOR:
		factors.source = 1.0f - backdrop_alpha;
		break;
	default:
		break;
	}

	/* Succeeded: the parts. */
	return factors;
}

/* Holds a value between 0 and 1 (a number that is none becomes 0). */
static float
canvas_apart_unit(
	float value)
{
	if (!(value > 0.0f))
		return 0.0f;
	if (value > 1.0f)
		return 1.0f;
	return value;
}
