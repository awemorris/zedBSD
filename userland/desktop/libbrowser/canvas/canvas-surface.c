/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas surface: making and ending its pixels, getting them ready to
 * be drawn into, and copying them to and from the 8-bit RGBA bytes of an
 * ImageData.
 *
 * Where its page lets it, a surface records its drawing in place of pixels
 * (canvas_begin) and draws the record into pixels when something needs them
 * (canvas_settle); it then waits longer each time before recording again.
 */

#include "base/stats.h"
#include "base/thread.h"
#include "canvas/canvas.h"
#include "css/css.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The color a canvas starts with and an opaque canvas clears to: opaque black. */
#define CANVAS_BLACK 0xff000000U

/* The fewest pixels of a canvas worth recording its drawing for. */
#define CANVAS_RECORD_PIXELS_MIN	((int64_t)128 * 128)

/* The most drawings over the whole canvas a settled canvas waits for, and how many recorded ones forgive the waits. */
#define CANVAS_RECORD_WAIT_MAX		63U
#define CANVAS_RECORD_CALM		64U

static int canvas_create_pixels(struct canvas_surface *surface, struct img_bitmap *bitmap, int width, int height);
static void canvas_fill_black(struct canvas_surface *surface);
static void canvas_state_clear(struct canvas_surface *surface);
static int canvas_make_pixels(struct canvas_surface *surface);
static int canvas_own(struct canvas_surface *surface, int left, int top, int right, int bottom, int whole);
static int canvas_take(struct canvas_surface *surface, int whole);
static void canvas_spare_listed(struct canvas_surface *surface);
static void canvas_grow(int *rect, int left, int top, int right, int bottom);
static void canvas_spares_release(struct canvas_spares *spares);
static void canvas_spare_drop(struct canvas_surface *surface);
static void canvas_output_bitmap(struct canvas_surface *surface);
static int canvas_record_start(struct canvas_surface *surface);
static void canvas_record_changed(struct canvas_surface *surface, int left, int top, int right, int bottom, int whole);
static void canvas_settled(struct canvas_surface *surface, int refused);

/*
 * Puts a drawing state back to what a new canvas has: no transform and no
 * clip, black fills and strokes, a line one pixel wide, source-over, no
 * shadow and no filter, and the text state of ten pixel sans-serif placed
 * from the start at the alphabetic baseline.  A clip or a filter the state
 * had is not let go of (the caller does that first).
 */
void
canvas_state_reset(
	struct canvas_state *state)
{
	size_t index;

	/* Drawn as it is, whole and opaque. */
	vec_matrix_identity(&state->matrix);
	state->clip = NULL;
	state->global_alpha = 1.0;
	state->composite = CANVAS_COMPOSITE_SOURCE_OVER;

	/* A shadow of transparent black, not moved and not blurred, which casts none; and no filter. */
	state->shadow_color = 0U;
	state->shadow_blur = 0.0f;
	state->shadow_x = 0.0f;
	state->shadow_y = 0.0f;
	state->filter = NULL;

	/* The paints are opaque black, the width one pixel. */
	state->fill.color = CANVAS_BLACK;
	state->fill.source = NULL;
	state->stroke.color = CANVAS_BLACK;
	state->stroke.source = NULL;
	state->smoothing = 1;
	state->smoothing_quality = 0;
	state->line_width = 1.0f;
	state->line_cap = VEC_CAP_BUTT;
	state->line_join = VEC_JOIN_MITER;
	state->miter_limit = 10.0f;
	state->dash_count = 0;
	state->dash_offset = 0.0f;

	/* The text: 10px sans-serif, aligned at its start from its alphabetic baseline, in the direction of the canvas. */
	memset(&state->font, 0, sizeof(state->font));
	state->font.size = 10.0f;
	state->font.weight = 400;
	state->font.family_count = 1U;
	state->font.family_generics = 1U;
	state->font.family_length[0] = 10U;
	for (index = 0; index < 10U; index++)
		state->font.family[0][index] = (uint16_t)"sans-serif"[index];
	memcpy(state->font.text, "10px sans-serif", 16U);
	state->align = CANVAS_ALIGN_START;
	state->baseline = CANVAS_BASELINE_ALPHABETIC;
	state->direction = CANVAS_DIRECTION_INHERIT;
	state->text_rendering = CANVAS_TEXT_RENDERING_AUTO;
	state->font_kerning = CANVAS_FONT_KERNING_AUTO;
	state->font_caps = 0;
}

/*
 * Makes an empty surface without a size or pixels.  An opaque surface
 * keeps its alpha at 255.
 */
void
canvas_surface_init(
	struct canvas_surface *surface,
	int opaque)
{
	/* Nothing yet: no size, no pixels, the starting state. */
	memset(surface, 0, sizeof(*surface));
	surface->opaque = opaque;
	surface->origin_clean = 1;
	canvas_state_reset(&surface->state);
}

/* Frees a surface's pixels, its states and its memory for drawing (a frame that still holds the pixels keeps them until it lets go). */
void
canvas_surface_release(
	struct canvas_surface *surface)
{
	/* The states put away and the one in use, then the memory the drawing reused. */
	canvas_state_clear(surface);
	free(surface->stack);
	surface->stack = NULL;
	surface->capacity = 0;
	vec_path_release(&surface->path);
	vec_path_release(&surface->placed);
	vec_lines_release(&surface->lines);
	vec_lines_release(&surface->outline);
	vec_coverage_release(&surface->cover);
	vec_coverage_release(&surface->scratch);

	/* The record goes, the bitmap lets go of its pixels, and the spare of its. */
	canvas_log_destroy(surface->log);
	surface->log = NULL;
	img_bitmap_release(&surface->bitmap);
	canvas_spare_drop(surface);
	canvas_spares_release(surface->spares);
	surface->spares = NULL;
	surface->width = 0;
	surface->height = 0;
}

/* Gives the bytes a bitmap's pixels take, 0 for one without pixels (pixels held more than once count for each holder). */
size_t
canvas_picture_bytes(
	const struct img_bitmap *bitmap)
{
	size_t bytes;

	/* A bitmap without pixels of its own. */
	if (bitmap->pixels == NULL)
		return 0;

	/* Four bytes a pixel. */
	bytes = (size_t)bitmap->width * (size_t)bitmap->height * sizeof(uint32_t);
	return bytes;
}

/* Gives the bytes a surface's pictures take: its pixels, its spare and the record in place of pixels. */
size_t
canvas_surface_bytes(
	const struct canvas_surface *surface)
{
	size_t bytes;
	size_t spare;

	/* The picture, and the pixels kept to be drawn into again. */
	bytes = canvas_picture_bytes(&surface->bitmap);
	spare = canvas_picture_bytes(&surface->spare);
	bytes += spare;

	/* The record of the drawing. */
	if (surface->log != NULL)
		bytes += surface->log->bytes;

	/* The current path, and the room a path is placed in to be drawn: what was allocated, not only what is in use. */
	bytes += surface->path.verb_capacity * sizeof(*surface->path.verbs);
	bytes += surface->path.point_capacity * sizeof(*surface->path.points);
	bytes += surface->placed.verb_capacity * sizeof(*surface->placed.verbs);
	bytes += surface->placed.point_capacity * sizeof(*surface->placed.points);

	/* Succeeded: all of them. */
	return bytes;
}

/* Lets go of a clip a state had: the region goes with the last that holds it. */
void
canvas_clip_release(
	struct canvas_clip *clip)
{
	/* Held by others still. */
	if (clip == NULL)
		return;
	if (clip->refs > 1U) {
		clip->refs--;
		return;
	}

	/* The last. */
	vec_coverage_release(&clip->cover);
	free(clip);
}

/*
 * Makes a filter of its functions (count of them, which may be none) and
 * of the text the page wrote, both copied, held once by the caller.  A
 * drop-shadow's color is the actual color: the caller resolves currentcolor
 * before passing the functions.  Returns NULL when memory is short.
 */
struct canvas_filter *
canvas_filter_create(
	const struct css_filter *functions,
	int count,
	const uint16_t *text,
	size_t text_length)
{
	struct canvas_filter *filter;

	/* The filter itself, empty and held once. */
	filter = calloc(1, sizeof(*filter));
	if (filter == NULL)
		return NULL;
	filter->refs = 1U;

	/* Its functions. */
	if (count > 0) {
		filter->functions = malloc((size_t)count * sizeof(*filter->functions));
		if (filter->functions == NULL) {
			canvas_filter_release(filter);
			return NULL;
		}
		memcpy(filter->functions, functions, (size_t)count * sizeof(*filter->functions));
		filter->count = count;
	}

	/* The text as it was written. */
	if (text_length > 0U) {
		filter->text = malloc(text_length * sizeof(*filter->text));
		if (filter->text == NULL) {
			canvas_filter_release(filter);
			return NULL;
		}
		memcpy(filter->text, text, text_length * sizeof(*filter->text));
		filter->text_length = text_length;
	}

	/* Succeeded: the caller holds the filter. */
	return filter;
}

/* Counts one more state that has a filter (none when there is none). */
void
canvas_filter_retain(
	struct canvas_filter *filter)
{
	/* No filter has nothing to count. */
	if (filter == NULL)
		return;
	filter->refs++;
}

/* Lets go of a filter a state had: it goes with the last that holds it. */
void
canvas_filter_release(
	struct canvas_filter *filter)
{
	/* Held by others still. */
	if (filter == NULL)
		return;
	if (filter->refs > 1U) {
		filter->refs--;
		return;
	}

	/* The last. */
	free(filter->functions);
	free(filter->text);
	free(filter);
}

/*
 * Tells whether a state puts a drawing on the canvas as it is: source-over,
 * with no shadow to be seen (a shadow of a color that is not transparent,
 * blurred or moved) and no filter.
 */
int
canvas_state_is_plain(
	const struct canvas_state *state)
{
	/* A compositing other than the one a canvas starts with. */
	if (state->composite != CANVAS_COMPOSITE_SOURCE_OVER)
		return 0;

	/* A shadow that shows: its color has alpha, and it is blurred or moved. */
	if ((state->shadow_color >> 24) != 0U &&
	    (state->shadow_blur != 0.0f || state->shadow_x != 0.0f || state->shadow_y != 0.0f))
		return 0;

	/* A filter with a function. */
	if (state->filter != NULL && state->filter->count != 0)
		return 0;

	/* Succeeded: the drawing is put on as it is. */
	return 1;
}

/*
 * Puts the drawing state back to its start: the saved states, their clips
 * and filters are let go of, the current path is emptied.
 */
static void
canvas_state_clear(
	struct canvas_surface *surface)
{
	size_t index;

	/* The clips and filters of the states put away, and of the one in use. */
	for (index = 0; index < surface->depth; index++) {
		canvas_clip_release(surface->stack[index].clip);
		canvas_filter_release(surface->stack[index].filter);
	}
	surface->depth = 0;
	surface->overflow = 0;
	canvas_clip_release(surface->state.clip);
	surface->state.clip = NULL;
	canvas_filter_release(surface->state.filter);
	surface->state.filter = NULL;

	/* No path. */
	vec_path_reset(&surface->path);
}

/*
 * Puts the state of the drawing on the stack (save): a clip and a filter
 * are shared, not copied.  Past the limit the state is not kept, and the restore that
 * pairs with the save does nothing.
 */
void
canvas_save(
	struct canvas_surface *surface)
{
	struct canvas_state *grown;
	size_t capacity;

	/* Past the limit: counted, so that restores pair with the saves they belong to. */
	if (surface->depth >= CANVAS_STACK_MAX) {
		surface->overflow++;
		return;
	}

	/* Room for one more. */
	if (surface->depth == surface->capacity) {
		capacity = surface->capacity == 0U ? 8U : surface->capacity * 2U;
		if (capacity > CANVAS_STACK_MAX)
			capacity = CANVAS_STACK_MAX;
		grown = realloc(surface->stack, capacity * sizeof(*grown));
		if (grown == NULL) {
			surface->overflow++;
			return;
		}
		surface->stack = grown;
		surface->capacity = capacity;
	}

	/* The state, its clip and filter shared. */
	surface->stack[surface->depth] = surface->state;
	if (surface->state.clip != NULL)
		surface->state.clip->refs++;
	canvas_filter_retain(surface->state.filter);
	surface->depth++;
}

/* Takes the state put away last back (restore); with none put away, nothing changes. */
void
canvas_restore(
	struct canvas_surface *surface)
{
	/* A save that was not kept. */
	if (surface->overflow > 0U) {
		surface->overflow--;
		return;
	}
	if (surface->depth == 0U)
		return;

	/* The state in use goes, the one put away returns. */
	canvas_clip_release(surface->state.clip);
	canvas_filter_release(surface->state.filter);
	surface->depth--;
	surface->state = surface->stack[surface->depth];
}

/*
 * Gives a surface a size and clears it (the canvas's width or height was
 * set): the drawing state returns to its start, the pixels are
 * transparent black (opaque black for an opaque surface; an ordinary
 * surface has no pixels until it is drawn into).
 *
 * Returns what the page must be told: layout when the bitmap came, went or
 * changed size, paint when it only became blank, otherwise nothing.
 */
int
canvas_surface_reset(
	struct canvas_surface *surface,
	int width,
	int height)
{
	int had;
	int same;
	int may;
	int error;

	/* Whether there is a picture now and whether the new size is the old. */
	had = img_bitmap_drawn(&surface->bitmap);
	same = had && surface->bitmap.width == width && surface->bitmap.height == height;

	/* The state starts again, whatever the pixels do, and nothing foreign is on the new picture. */
	canvas_state_clear(surface);
	canvas_state_reset(&surface->state);
	surface->origin_clean = 1;
	surface->width = width;
	surface->height = height;

	/*
	 * Clearing pixels that have a picture draws over the whole canvas, as canvas_begin counts it: it counts
	 * down the wait after a settling, and a record starts once the waits are over.  A record that could not
	 * start leaves the pixels, cleared below.
	 */
	may = 0;
	if (same && surface->log == NULL)
		may = canvas_may_record(surface);
	if (may) {
		if (surface->wait > 0U)
			surface->wait--;
		else
			(void)canvas_record_start(surface);
	}

	/* A record of the same size is cleared, which every pixel of it changes by. */
	if (same && surface->log != NULL) {
		canvas_record_changed(surface, 0, 0, width, height, 1);
		canvas_log_clear(surface->log, surface->opaque ? CANVAS_BLACK : 0U);
		return CANVAS_NOTE_PAINT;
	}

	/* Pixels of the same size are cleared in place (the frame that holds them keeps the old). */
	if (same) {
		error = canvas_make_pixels(surface);
		if (error != 0)
			return CANVAS_NOTE_LAYOUT;
		return CANVAS_NOTE_PAINT;
	}

	/* A record of the old size goes, its numbers kept for the next one. */
	if (surface->log != NULL) {
		surface->next_run = surface->log->end;
		canvas_log_destroy(surface->log);
		surface->log = NULL;
	}

	/* Other pixels go, and the spare of the old size. */
	if (had)
		img_bitmap_release(&surface->bitmap);
	canvas_spare_drop(surface);

	/* An opaque canvas is black from the start; it has a picture at once, a record from black where it may. */
	if (surface->opaque && width > 0 && height > 0 && width <= CANVAS_SIDE_MAX && height <= CANVAS_SIDE_MAX) {
		error = EAGAIN;
		may = canvas_may_record(surface);
		if (may) {
			if (surface->wait > 0U)
				surface->wait--;
			else
				error = canvas_record_start(surface);
		}
		if (error == 0)
			return CANVAS_NOTE_LAYOUT;
		error = canvas_make_pixels(surface);
		if (error == 0)
			return CANVAS_NOTE_LAYOUT;
	}

	/* An ordinary canvas that had pixels is laid out without them; one that had none is as it was. */
	if (had)
		return CANVAS_NOTE_LAYOUT;
	return CANVAS_NOTE_NONE;
}

/*
 * Gets a surface ready to be drawn into the rectangle left..right,
 * top..bottom (cut to the canvas), which holds every pixel the drawing
 * changes; whole says that the drawing sets every pixel of the canvas,
 * whatever it was.  Pixels exist (made now when the canvas had none), the
 * canvas's own and not a committed frame's, and with a serial a GPU takes
 * them anew by.
 *
 * Returns 0 with *note CANVAS_NOTE_LAYOUT when the pixels were made now or
 * CANVAS_NOTE_PAINT when they were drawn on before, or ENOENT when the
 * canvas has no bitmap (its size is empty or too large, or memory is
 * short): the drawing is then dropped.  A record is drawn into pixels
 * first; the error of that (ENOMEM) is returned as it is, the record staying.
 */
int
canvas_touch(
	struct canvas_surface *surface,
	int left,
	int top,
	int right,
	int bottom,
	int whole,
	int *note)
{
	int error;

	/* A canvas that has no size has no picture. */
	*note = CANVAS_NOTE_NONE;
	if (surface->width <= 0 || surface->height <= 0)
		return ENOENT;
	if (surface->width > CANVAS_SIDE_MAX || surface->height > CANVAS_SIDE_MAX)
		return ENOENT;

	/* Pixels are written directly here, which a record has none of: one that cannot be drawn into them stays. */
	error = canvas_settle(surface);
	if (error != 0)
		return error;

	/* The first drawing makes the pixels, transparent (an opaque canvas has them already). */
	if (surface->bitmap.pixels == NULL) {
		error = canvas_make_pixels(surface);
		if (error != 0)
			return ENOENT;
		canvas_output_bitmap(surface);
		*note = CANVAS_NOTE_LAYOUT;
		return 0;
	}

	/* Pixels a frame holds are left to it, so the frame keeps the picture it has. */
	error = canvas_own(surface, left, top, right, bottom, whole);
	if (error != 0)
		return ENOENT;

	/* A new serial: the pixels are another picture to a GPU. */
	img_bitmap_renew(&surface->bitmap);
	canvas_output_bitmap(surface);
	*note = CANVAS_NOTE_PAINT;
	return 0;
}

/*
 * Gets a surface ready for a drawing operation over the rectangle
 * left..right, top..bottom (cut to the canvas), as canvas_touch does, for
 * the drawing to go out through canvas-emit.c.  Where the canvas may and
 * nothing under the drawing is kept (it is the first, or it sets every
 * pixel), the surface starts a record in place of its pixels; one with a
 * record goes on recording.
 *
 * Returns 0 with *note as canvas_touch gives it, or ENOENT.
 */
int
canvas_begin(
	struct canvas_surface *surface,
	int left,
	int top,
	int right,
	int bottom,
	int whole,
	int *note)
{
	int refused;
	int had;
	int may;
	int error;

	/* A drawing apart goes into its own picture. */
	if (surface->apart != NULL)
		return canvas_apart_window(surface, left, top, right, bottom, note);

	/* A canvas that has no size has no picture. */
	*note = CANVAS_NOTE_NONE;
	if (surface->width <= 0 || surface->height <= 0)
		return ENOENT;
	if (surface->width > CANVAS_SIDE_MAX || surface->height > CANVAS_SIDE_MAX)
		return ENOENT;
	may = canvas_may_record(surface);
	had = img_bitmap_drawn(&surface->bitmap);

	/* A record the canvas may keep no longer, or that the drawing side refused, is drawn into pixels. */
	if (surface->log != NULL) {
		refused = canvas_log_refused(surface->log);
		if (!may || refused) {
			error = canvas_settle(surface);
			if (error == 0 && refused)
				canvas_settled(surface, 1);
		}
	}

	/* A record starts where nothing under it is kept, once the waits of the settlings are over. */
	if (surface->log == NULL && may && (whole || !had)) {
		if (surface->wait > 0U)
			surface->wait--;
		else
			(void)canvas_record_start(surface);
	}

	/* A record takes the drawing. */
	if (surface->log != NULL) {
		canvas_record_changed(surface, left, top, right, bottom, whole);
		*note = had ? CANVAS_NOTE_PAINT : CANVAS_NOTE_LAYOUT;
		return 0;
	}

	/* Into pixels of the canvas's own. */
	error = canvas_touch(surface, left, top, right, bottom, whole, note);
	if (error != 0)
		return error;

	/* Succeeded: the drawing may go out. */
	return 0;
}

/*
 * Draws a surface's record into pixels, which it then has in its place (a
 * surface without a record needs nothing).  The pixels are another picture
 * to a GPU as a whole: its values differ a little from those it drew of the
 * record.  Returns 0, or ENOMEM (the record stays).
 */
int
canvas_settle(
	struct canvas_surface *surface)
{
	struct img_bitmap fresh;
	struct canvas_output out;
	int error;

	/* Pixels already. */
	if (surface->log == NULL)
		return 0;

	/* The record drawn into new pixels. */
	error = canvas_create_pixels(surface, &fresh, surface->bitmap.width, surface->bitmap.height);
	if (error != 0)
		return error;
	out.pixels = fresh.pixels;
	out.stride = fresh.width;
	out.left = 0;
	out.top = 0;
	out.right = fresh.width;
	out.bottom = fresh.height;
	canvas_log_paint(surface->log, &out);

	/* The record goes, its numbers kept for the next one. */
	surface->next_run = surface->log->end;
	canvas_log_destroy(surface->log);
	surface->log = NULL;

	/* The bitmap has the new pixels in place of its frame, all of them changed. */
	img_bitmap_drop_pixels(&surface->bitmap);
	surface->bitmap.pixels = fresh.pixels;
	surface->bitmap.hold = fresh.hold;
	img_bitmap_renew(&surface->bitmap);
	surface->bitmap.changed_since = 0U;
	memset(surface->bitmap.changed, 0, sizeof(surface->bitmap.changed));
	memset(surface->dirty, 0, sizeof(surface->dirty));
	canvas_output_bitmap(surface);
	canvas_settled(surface, 0);
	wb_stats_add(WB_STAT_CANVAS_SETTLES_COUNT, 1);

	/* Succeeded: the surface draws into pixels. */
	return 0;
}

/*
 * Gives a surface's picture to the caller, which releases it
 * (transferToImageBitmap), and starts the surface again with a cleared one:
 * transparent, or opaque black for an opaque surface.  The drawing state, the
 * path and the clip stay, and nothing foreign is on the new picture.  Returns
 * 0, EINVAL for a size that has no picture, or ENOMEM (the surface keeps its
 * picture).
 */
int
canvas_surface_take(
	struct canvas_surface *surface,
	struct img_bitmap *taken)
{
	struct img_bitmap picture;
	int error;

	/* A size with a picture. */
	if (surface->width <= 0 || surface->height <= 0 || surface->width > CANVAS_SIDE_MAX || surface->height > CANVAS_SIDE_MAX)
		return EINVAL;

	/* The picture as pixels, made when nothing was drawn. */
	error = canvas_settle(surface);
	if (error != 0)
		return error;
	if (surface->bitmap.pixels == NULL) {
		error = canvas_make_pixels(surface);
		if (error != 0)
			return error;
	}

	/* The picture leaves the surface, and with it the spare. */
	picture = surface->bitmap;
	memset(&surface->bitmap, 0, sizeof(surface->bitmap));
	canvas_spare_drop(surface);
	memset(surface->dirty, 0, sizeof(surface->dirty));

	/* An opaque surface is black at once; a failure gives it its picture back. */
	if (surface->opaque) {
		error = canvas_make_pixels(surface);
		if (error != 0) {
			surface->bitmap = picture;
			canvas_output_bitmap(surface);
			return error;
		}
	}
	surface->origin_clean = 1;
	canvas_output_bitmap(surface);

	/* Succeeded: the caller has the picture. */
	*taken = picture;
	return 0;
}

/*
 * Tells whether a surface may record its drawing: the program has threads
 * (a frame of a record has a lock), its page allows sides as long as its own,
 * it is large enough to be worth it, and the script did not say it reads the
 * pixels often.
 */
int
canvas_may_record(
	const struct canvas_surface *surface)
{
	unsigned edge;
	int threads;

	/* A program without threads makes no frame of a record. */
	threads = wb_threads_ready();
	if (!threads)
		return 0;

	/* A page that lets none, or a canvas read often. */
	if (surface->spares == NULL || surface->spares->record_edge == NULL || surface->will_read)
		return 0;

	/* A side too long for the drawing side, or too few pixels. */
	edge = portable_atomic_load(surface->spares->record_edge, PORTABLE_RELAXED);
	if (surface->width <= 0 || surface->height <= 0)
		return 0;
	if ((unsigned)surface->width > edge || (unsigned)surface->height > edge)
		return 0;
	if ((int64_t)surface->width * (int64_t)surface->height < CANVAS_RECORD_PIXELS_MIN)
		return 0;

	/* Succeeded: it may. */
	return 1;
}

/*
 * Starts a record in place of a surface's pixels, from the canvas's ground
 * (what it shows before any drawing).  The drawing that starts it keeps
 * nothing of the pixels.  Returns 0, or ENOMEM (the surface is as it was).
 */
static int
canvas_record_start(
	struct canvas_surface *surface)
{
	uint32_t ground;
	int shaped;
	int error;

	/* A canvas without a picture gets the size and the lineage of one. */
	shaped = 0;
	if (!img_bitmap_drawn(&surface->bitmap)) {
		error = img_bitmap_shape(&surface->bitmap, surface->width, surface->height);
		if (error != 0)
			return error;
		shaped = 1;
	}

	/* The record, numbered after what the canvas used. */
	ground = surface->opaque ? CANVAS_BLACK : 0U;
	error = canvas_log_create(&surface->log, &surface->bitmap, surface->opaque, ground, surface->next_run);
	if (error != 0) {
		if (shaped)
			img_bitmap_release(&surface->bitmap);
		return error;
	}

	/* The pixels and the spare go. */
	img_bitmap_drop_pixels(&surface->bitmap);
	canvas_spare_drop(surface);
	memset(surface->dirty, 0, sizeof(surface->dirty));
	surface->bitmap.changed_since = 0U;
	memset(surface->bitmap.changed, 0, sizeof(surface->bitmap.changed));
	wb_stats_add(WB_STAT_CANVAS_RECORDS_COUNT, 1);

	/* Succeeded: the drawing is recorded. */
	return 0;
}

/*
 * Notes that the rectangle left..right, top..bottom (whole: every pixel) of
 * a recording surface is about to be drawn: the changes of the bitmap are
 * counted from the frame a committed frame still holds, and the bitmap is
 * another picture.  Nothing is to be written to directly.
 */
static void
canvas_record_changed(
	struct canvas_surface *surface,
	int left,
	int top,
	int right,
	int bottom,
	int whole)
{
	int shared;

	/* The rectangle on the canvas. */
	if (whole) {
		left = 0;
		top = 0;
		right = surface->bitmap.width;
		bottom = surface->bitmap.height;
	}
	if (left < 0)
		left = 0;
	if (top < 0)
		top = 0;
	if (right > surface->bitmap.width)
		right = surface->bitmap.width;
	if (bottom > surface->bitmap.height)
		bottom = surface->bitmap.height;

	/*
	 * The first drawing after the frame a committed frame holds was taken counts from that frame; later ones add to
	 * what differs from it.
	 */
	shared = img_bitmap_shared(&surface->bitmap);
	if (shared && surface->log->current) {
		surface->bitmap.changed_since = surface->bitmap.serial;
		memset(surface->bitmap.changed, 0, sizeof(surface->bitmap.changed));
	}
	if (right > left && bottom > top)
		canvas_grow(surface->bitmap.changed, left, top, right, bottom);
	img_bitmap_renew(&surface->bitmap);

	/* The pixels are drawn from the record. */
	surface->out.pixels = NULL;
	surface->out.stride = surface->bitmap.width;
	surface->out.left = 0;
	surface->out.top = 0;
	surface->out.right = surface->bitmap.width;
	surface->out.bottom = surface->bitmap.height;

	/* A record that lasted through enough drawings over the whole canvas earns short waits again. */
	if (whole && surface->calm < CANVAS_RECORD_CALM) {
		surface->calm++;
		if (surface->calm == CANVAS_RECORD_CALM)
			surface->wait_step = 0;
	}
}

/*
 * Makes a surface that was settled wait for drawings over the whole canvas
 * before it records again: one, then three, seven and so on; the most after
 * the drawing side refused a record.
 */
static void
canvas_settled(
	struct canvas_surface *surface,
	int refused)
{
	/* Each settling doubles the wait, up to the most. */
	surface->wait_step = surface->wait_step * 2U + 1U;
	if (surface->wait_step > CANVAS_RECORD_WAIT_MAX || refused)
		surface->wait_step = CANVAS_RECORD_WAIT_MAX;
	surface->wait = surface->wait_step;
	surface->calm = 0;
}

/* Points the drawing's output at the whole of the bitmap, whose pixels are the canvas's own. */
static void
canvas_output_bitmap(
	struct canvas_surface *surface)
{
	/* The bitmap's pixels, from its top left. */
	surface->out.pixels = surface->bitmap.pixels;
	surface->out.stride = surface->bitmap.width;
	surface->out.left = 0;
	surface->out.top = 0;
	surface->out.right = surface->bitmap.width;
	surface->out.bottom = surface->bitmap.height;
}

/*
 * Makes the pixels of a surface that has them its own before the
 * rectangle left..right, top..bottom is drawn into (whole: every pixel of
 * the canvas is set), and counts the rectangle among those that differ
 * from the spare.  Returns 0, or ENOMEM (the pixels are as they were).
 */
static int
canvas_own(
	struct canvas_surface *surface,
	int left,
	int top,
	int right,
	int bottom,
	int whole)
{
	int error;

	/* A drawing that sets every pixel changes the whole canvas, whatever rectangle it was told. */
	if (whole) {
		left = 0;
		top = 0;
		right = surface->bitmap.width;
		bottom = surface->bitmap.height;
	}

	/* The rectangle on the canvas. */
	if (left < 0)
		left = 0;
	if (top < 0)
		top = 0;
	if (right > surface->bitmap.width)
		right = surface->bitmap.width;
	if (bottom > surface->bitmap.height)
		bottom = surface->bitmap.height;

	/*
	 * Pixels a frame holds are swapped for the spare, or for new ones; nothing differs from the spare then, nor from
	 * the picture the frame took.
	 */
	if (img_bitmap_shared(&surface->bitmap)) {
		error = canvas_take(surface, whole);
		if (error != 0)
			return error;
		memset(surface->dirty, 0, sizeof(surface->dirty));
		surface->bitmap.changed_since = surface->bitmap.serial;
		memset(surface->bitmap.changed, 0, sizeof(surface->bitmap.changed));
	}

	/* The rectangle differs from the frame's picture once drawn, and from the spare (nothing to count without one). */
	if (right <= left || bottom <= top)
		return 0;
	canvas_grow(surface->bitmap.changed, left, top, right, bottom);
	if (surface->spare.pixels != NULL)
		canvas_grow(surface->dirty, left, top, right, bottom);
	return 0;
}

/* Grows a rectangle (left, top, right, bottom; empty when nowhere) to hold another, which is not empty. */
static void
canvas_grow(
	int *rect,
	int left,
	int top,
	int right,
	int bottom)
{
	/* An empty rectangle becomes the other. */
	if (rect[2] <= rect[0] || rect[3] <= rect[1]) {
		rect[0] = left;
		rect[1] = top;
		rect[2] = right;
		rect[3] = bottom;
		return;
	}

	/* Otherwise each edge reaches out to the other's. */
	if (left < rect[0])
		rect[0] = left;
	if (top < rect[1])
		rect[1] = top;
	if (right > rect[2])
		rect[2] = right;
	if (bottom > rect[3])
		rect[3] = bottom;
}

/*
 * Gives a surface pixels of its own in place of those a frame holds: the
 * spare, once no frame holds it, made the picture by the rectangle that
 * differs; otherwise new pixels, the picture copied.  Nothing is copied
 * when the drawing sets every pixel (whole).  The frame's pixels become
 * the spare.  Returns 0, or ENOMEM (nothing changed).
 */
static int
canvas_take(
	struct canvas_surface *surface,
	int whole)
{
	struct img_bitmap fresh;
	struct img_hold *hold;
	uint32_t *pixels;
	size_t width;
	size_t row;
	int error;

	/* The spare, when no frame holds it: the rows of the rectangle that differs copied, then the two swapped. */
	width = (size_t)surface->bitmap.width;
	if (surface->spare.pixels != NULL && surface->spare.width == surface->bitmap.width && surface->spare.height == surface->bitmap.height &&
	    !img_bitmap_shared(&surface->spare)) {
		if (!whole && surface->dirty[2] > surface->dirty[0]) {
			for (row = (size_t)surface->dirty[1]; row < (size_t)surface->dirty[3]; row++)
				memcpy(surface->spare.pixels + row * width + (size_t)surface->dirty[0], surface->bitmap.pixels + row * width + (size_t)surface->dirty[0],
				    (size_t)(surface->dirty[2] - surface->dirty[0]) * sizeof(uint32_t));
		}
		pixels = surface->spare.pixels;
		hold = surface->spare.hold;
		surface->spare.pixels = surface->bitmap.pixels;
		surface->spare.hold = surface->bitmap.hold;
		surface->bitmap.pixels = pixels;
		surface->bitmap.hold = hold;
		canvas_spare_listed(surface);
		return 0;
	}

	/* New pixels, the picture copied unless the drawing sets them all. */
	error = canvas_create_pixels(surface, &fresh, surface->bitmap.width, surface->bitmap.height);
	if (error != 0)
		return error;
	if (!whole)
		memcpy(fresh.pixels, surface->bitmap.pixels, width * (size_t)surface->bitmap.height * sizeof(uint32_t));

	/* The frame's pixels become the spare (a spare a frame still holds is let go to it), the new ones the canvas's. */
	img_bitmap_release(&surface->spare);
	surface->spare = surface->bitmap;
	surface->bitmap.pixels = fresh.pixels;
	surface->bitmap.hold = fresh.hold;
	canvas_spare_listed(surface);
	return 0;
}

/*
 * Counts a take of a surface's spare, and puts the surface on its list
 * when it is on none yet (the list's next sweep sees the take).
 */
static void
canvas_spare_listed(
	struct canvas_surface *surface)
{
	struct canvas_spares *spares;

	/* One take more. */
	surface->spare_takes++;

	/* No list, one whose page is gone, or on it already. */
	spares = surface->spares;
	if (spares == NULL || spares->closed || surface->spare_previous != NULL || spares->first == surface)
		return;

	/* At the head of the list, with a count the sweep has not seen. */
	surface->spare_seen = surface->spare_takes - 1U;
	surface->spare_previous = NULL;
	surface->spare_next = spares->first;
	if (spares->first != NULL)
		spares->first->spare_previous = surface;
	spares->first = surface;
}

/* Lets go of a surface's spare (a frame that still holds the pixels keeps them), and takes the surface off its list. */
static void
canvas_spare_drop(
	struct canvas_surface *surface)
{
	/* The pixels. */
	img_bitmap_release(&surface->spare);

	/* Off the list, when on it. */
	if (surface->spares == NULL || (surface->spare_previous == NULL && surface->spares->first != surface))
		return;
	if (surface->spare_previous != NULL)
		surface->spare_previous->spare_next = surface->spare_next;
	else
		surface->spares->first = surface->spare_next;
	if (surface->spare_next != NULL)
		surface->spare_next->spare_previous = surface->spare_previous;
	surface->spare_previous = NULL;
	surface->spare_next = NULL;
}

/* Makes a page's list of the surfaces that have a spare, empty and held once by the page (canvas_spares_close). */
int
canvas_spares_create(
	struct canvas_spares **spares)
{
	struct canvas_spares *made;
	int error;

	/* An empty list, with an empty cache of glyphs. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->holds = 1;
	error = canvas_glyphs_create(&made->glyphs);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Succeeded: the page holds the list. */
	*spares = made;
	return 0;
}

/*
 * Ends a page's list (NULL: none): the surfaces on it let go of their
 * spares, and one that outlives the page is put on it no more.
 */
void
canvas_spares_close(
	struct canvas_spares *spares)
{
	/* A page that got no list has none to end. */
	if (spares == NULL)
		return;

	/* No surface records from now on. */
	spares->record_edge = NULL;

	/* Every surface on it, each taken off as its spare goes. */
	while (spares->first != NULL)
		canvas_spare_drop(spares->first);
	spares->closed = 1;

	/* The glyphs the page's canvases drew go too (one that outlives the page draws them anew). */
	canvas_glyphs_clear(spares->glyphs);

	/* The page's hold. */
	canvas_spares_release(spares);
}

/* Gives a new surface the list it is put on while it has a spare (NULL: none), which it holds until it is released. */
void
canvas_spares_join(
	struct canvas_surface *surface,
	struct canvas_spares *spares)
{
	/* A window whose page is gone has no list. */
	if (spares == NULL)
		return;

	/* The surface's hold. */
	spares->holds++;
	surface->spares = spares;
}

/* Lets go of one hold of a list (NULL: none); the last frees it. */
static void
canvas_spares_release(
	struct canvas_spares *spares)
{
	/* No list. */
	if (spares == NULL)
		return;

	/* The last hold's end is the list's. */
	spares->holds--;
	if (spares->holds == 0) {
		canvas_glyphs_close(spares->glyphs);
		free(spares);
	}
}

/*
 * Lets go of the spares of the surfaces on a list that took none for
 * CANVAS_SPARE_KEEP_MS by the page's clock (now): a canvas no longer drawn
 * keeps only its picture.  A take the sweep had not seen counts as one
 * now.  Called on the page's thread.
 */
void
canvas_spares_sweep(
	struct canvas_spares *spares,
	double now)
{
	struct canvas_surface *surface;
	struct canvas_surface *next;

	/* Each surface on the list. */
	for (surface = spares->first; surface != NULL; surface = next) {
		next = surface->spare_next;

		/* Taken since the last sweep: kept, from now. */
		if (surface->spare_seen != surface->spare_takes) {
			surface->spare_seen = surface->spare_takes;
			surface->spare_seen_at = now;
			continue;
		}

		/* Not taken for long: the spare goes. */
		if (now - surface->spare_seen_at >= CANVAS_SPARE_KEEP_MS)
			canvas_spare_drop(surface);
	}
}

/*
 * Reads a rectangle of the picture as RGBA bytes (straight alpha), four a
 * pixel, rows top to bottom.  What is outside the canvas, or all of it
 * when the canvas has no pixels, is transparent black.  rgba holds
 * width * height * 4 bytes.  Returns 0, or ENOMEM when a record cannot be
 * drawn into pixels (nothing is read; the record stays).
 */
int
canvas_read(
	struct canvas_surface *surface,
	int64_t x,
	int64_t y,
	int64_t width,
	int64_t height,
	uint8_t *rgba)
{
	const uint32_t *source;
	uint8_t *out;
	int64_t row;
	int64_t column;
	int64_t source_y;
	int64_t first;
	int64_t last;
	uint32_t pixel;
	int error;

	/* A record is drawn into pixels first. */
	error = canvas_settle(surface);
	if (error != 0)
		return error;

	/* Everything starts transparent black. */
	memset(rgba, 0, (size_t)width * (size_t)height * 4U);
	if (surface->bitmap.pixels == NULL)
		return 0;

	/* The columns of the rectangle that are on the canvas. */
	first = 0;
	if (x < 0)
		first = -x;
	last = width;
	if (x + width > (int64_t)surface->bitmap.width)
		last = (int64_t)surface->bitmap.width - x;
	if (last <= first)
		return 0;

	/* Each row on the canvas, its pixels into bytes. */
	for (row = 0; row < height; row++) {
		source_y = y + row;
		if (source_y < 0 || source_y >= (int64_t)surface->bitmap.height)
			continue;
		source = surface->bitmap.pixels + (size_t)source_y * (size_t)surface->bitmap.width;
		for (column = first; column < last; column++) {
			pixel = source[x + column];
			out = rgba + ((size_t)row * (size_t)width + (size_t)column) * 4U;
			out[0] = (uint8_t)((pixel >> 16) & 0xffU);
			out[1] = (uint8_t)((pixel >> 8) & 0xffU);
			out[2] = (uint8_t)(pixel & 0xffU);
			out[3] = (uint8_t)(pixel >> 24);
		}
	}

	/* Succeeded: the rectangle is in rgba. */
	return 0;
}

/*
 * Writes the dirty rectangle of an image of RGBA bytes (straight alpha)
 * onto the picture with its origin at (x, y), replacing the pixels (no
 * blending, whatever the drawing state is).  The dirty rectangle is cut to
 * the image and to the canvas.  A pixel of an opaque canvas takes the
 * color the byte pixel has over black.
 *
 * *note says what the page must be told (nothing when no pixel changed).
 */
void
canvas_write(
	struct canvas_surface *surface,
	const uint8_t *rgba,
	int64_t image_width,
	int64_t image_height,
	int64_t x,
	int64_t y,
	int64_t dirty_x,
	int64_t dirty_y,
	int64_t dirty_width,
	int64_t dirty_height,
	int *note)
{
	const uint8_t *in;
	uint32_t *out;
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;
	int64_t row;
	int64_t column;
	unsigned red;
	unsigned green;
	unsigned blue;
	unsigned alpha;
	int error;

	/* The dirty rectangle cut to the image. */
	*note = CANVAS_NOTE_NONE;
	left = dirty_x;
	if (left < 0)
		left = 0;
	top = dirty_y;
	if (top < 0)
		top = 0;
	right = dirty_x + dirty_width;
	if (right > image_width)
		right = image_width;
	bottom = dirty_y + dirty_height;
	if (bottom > image_height)
		bottom = image_height;

	/* Cut to the canvas, once placed at (x, y). */
	if (left + x < 0)
		left = -x;
	if (top + y < 0)
		top = -y;
	if (right + x > (int64_t)surface->width)
		right = (int64_t)surface->width - x;
	if (bottom + y > (int64_t)surface->height)
		bottom = (int64_t)surface->height - y;

	/* Nothing of it is on the canvas. */
	if (right <= left || bottom <= top)
		return;

	/* The pixels, the canvas's own (all of them set when the rectangle is the canvas). */
	error = canvas_touch(surface, (int)(left + x), (int)(top + y), (int)(right + x), (int)(bottom + y),
	    left + x == 0 && top + y == 0 && right + x == (int64_t)surface->width && bottom + y == (int64_t)surface->height, note);
	if (error != 0) {
		*note = CANVAS_NOTE_NONE;
		return;
	}

	/* Each pixel of the rectangle, bytes into a pixel (a transparent one is transparent black). */
	for (row = top; row < bottom; row++) {
		in = rgba + ((size_t)row * (size_t)image_width + (size_t)left) * 4U;
		out = surface->bitmap.pixels + (size_t)(row + y) * (size_t)surface->bitmap.width + (size_t)(left + x);
		for (column = left; column < right; column++) {
			red = in[0];
			green = in[1];
			blue = in[2];
			alpha = in[3];
			in += 4;
			if (surface->opaque) {
				/* Over black: the color scaled by its alpha, fully opaque. */
				red = (red * alpha + 127U) / 255U;
				green = (green * alpha + 127U) / 255U;
				blue = (blue * alpha + 127U) / 255U;
				alpha = 255U;
			}
			if (alpha == 0U) {
				*out++ = 0;
				continue;
			}
			*out++ = (alpha << 24) | (red << 16) | (green << 8) | blue;
		}
	}
}

/*
 * Makes new pixels for a surface as img_bitmap_create does.  When memory is
 * short the surface's reclaim, if it has one, is asked for some, and the
 * pixels are tried once more when it says so.
 */
static int
canvas_create_pixels(
	struct canvas_surface *surface,
	struct img_bitmap *bitmap,
	int width,
	int height)
{
	int again;
	int error;

	/* The first try. */
	error = img_bitmap_create(bitmap, width, height);
	if (error != ENOMEM)
		return error;

	/* Nobody to ask for memory. */
	if (surface->reclaim == NULL)
		return error;

	/* What it can give back, when it has anything to give. */
	again = surface->reclaim(surface->reclaim_context);
	if (!again)
		return error;

	/* The second try, and the maker told how it went. */
	error = img_bitmap_create(bitmap, width, height);
	surface->retried(surface->reclaim_context, error);
	if (error != 0)
		return error;

	/* Succeeded: the pixels are there. */
	return 0;
}

/* Fills every pixel of a surface with opaque black. */
static void
canvas_fill_black(
	struct canvas_surface *surface)
{
	size_t count;
	size_t index;

	/* Each pixel. */
	count = (size_t)surface->bitmap.width * (size_t)surface->bitmap.height;
	for (index = 0; index < count; index++)
		surface->bitmap.pixels[index] = CANVAS_BLACK;
}

/*
 * Makes a surface's pixels the clear ones its size gives, in place when it
 * has them (a frame holding the old keeps them): transparent, or opaque
 * black for an opaque surface.  Returns 0, or an error when there is no
 * memory or no size.
 */
static int
canvas_make_pixels(
	struct canvas_surface *surface)
{
	size_t count;
	int error;

	/* Pixels that exist are the canvas's own first (nothing of the old picture is copied), and then cleared. */
	if (surface->bitmap.pixels != NULL) {
		error = canvas_own(surface, 0, 0, surface->bitmap.width, surface->bitmap.height, 1);
		if (error != 0)
			return error;
		count = (size_t)surface->bitmap.width * (size_t)surface->bitmap.height;
		memset(surface->bitmap.pixels, 0, count * sizeof(uint32_t));
		if (surface->opaque)
			canvas_fill_black(surface);
		img_bitmap_renew(&surface->bitmap);
		return 0;
	}

	/* New pixels of the canvas's size. */
	error = canvas_create_pixels(surface, &surface->bitmap, surface->width, surface->height);
	if (error != 0)
		return error;
	if (surface->opaque)
		canvas_fill_black(surface);
	return 0;
}
