/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record of a canvas's drawing and the frames of it.
 *
 * The drawing is recorded as runs of quads of whole pixels, each run drawn
 * in one way (over the pixels, or taking from them), painted by a gradient,
 * showing a picture, or sampling a picture drawImage placed.
 * Runs have numbers from the canvas's beginning, which a full clear also
 * takes one of, so that whoever has drawn up to a number draws only the runs
 * after it.  A full clear, or an opaque rectangle over the whole canvas,
 * drops the record and keeps only the ground color.
 *
 * The runs sit in batches.  One batch is open and takes new runs; a frame
 * closes it, and the closed batches are joined so that their number stays
 * small.  A joined batch is a new one: frames may hold the old ones.  Masks,
 * pictures and batches are counted and freed by whoever lets go last, on
 * any thread.
 *
 * The record itself belongs to the page's thread.  A frame never changes but
 * for the pixels it makes under its own lock when first asked for, so any
 * thread may draw from it.
 */

#include "canvas/canvas.h"
#include "base/stats.h"
#include "paint/shared-image.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(__clang__) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes the count marks under a lock.  Clang notes that such an
 * operation is slower than a lock-free one, which that target accepts.  The
 * marks stay within this process.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/*
 * The mark the next record (or a cleared one) counts its kept masks by.  It
 * only increases from 1, so that a mask nobody counted (counted 0) matches
 * none; changed atomically, as pages may record on their own threads.
 */
static uint64_t canvas_log_next_mark = 1;

/* The smallest capacity of a table of keys. */
#define CANVAS_KEYS_MIN		64U

static uint64_t canvas_log_mark(void);
static int canvas_log_count_key(struct canvas_log *log, uint64_t serial, int source_width, int source_height, int width, int height, const int part[4]);
static size_t canvas_key_hash(const struct canvas_key *key);
static int canvas_key_same(const struct canvas_key *first, const struct canvas_key *second);
static void canvas_keys_insert(struct canvas_key_slot *slots, size_t capacity, const struct canvas_key_slot *slot);
static int canvas_keys_rebuild(struct canvas_keys *keys, size_t capacity, size_t keep);
static void canvas_log_forget(struct canvas_log *log);
static struct canvas_batch *canvas_log_open_batch(struct canvas_log *log, int *opened);
static int canvas_log_covers(const struct canvas_log *log, int kind, const struct canvas_quad *quads, size_t count);
static int canvas_log_add(struct canvas_log *log, int kind, struct canvas_fill *fill, const struct canvas_quad *quads, size_t count, struct canvas_mask *const *masks, size_t mask_count);
static struct canvas_ramp *canvas_log_find_ramp(const struct canvas_log *log, const struct canvas_ramp *ramp);
static void canvas_log_drop_ramps(struct canvas_log *log);
static void canvas_log_count_mask(struct canvas_log *log, struct canvas_mask *mask);
static void canvas_log_give_up(struct canvas_log *log, struct canvas_batch *batch, int opened, size_t quads_before, size_t masks_before);
static void canvas_log_join(struct canvas_log *log);
static struct canvas_batch *canvas_batch_create(uint64_t first);
static void canvas_batch_account(struct canvas_batch *batch, size_t bytes);
static void canvas_batch_retain(struct canvas_batch *batch);
static void canvas_batch_release(struct canvas_batch *batch);
static int canvas_batch_append(struct canvas_batch *batch, const struct canvas_batch *from);
static void canvas_batch_paint(const struct canvas_batch *batch, struct canvas_output *out);
static void canvas_ground_paint(struct canvas_output *out, uint32_t ground);
static void canvas_picture_paint(const struct canvas_run *run, const struct canvas_quad *quad, struct canvas_output *out);
static void canvas_answer_release(struct canvas_answer *answer);
static int canvas_frame_create(const struct canvas_log *log, struct canvas_frame **frame);
static void canvas_frame_release(void *owner);
static int canvas_frame_raster(struct canvas_frame *frame);

/*
 * Makes a record of a canvas's drawing for a bitmap that has its size,
 * serial and lineage (the caller lets go of pixels it still holds).  The
 * record starts empty from the ground color, its numbers after the number
 * after.  Returns 0, or ENOMEM.
 */
int
canvas_log_create(
	struct canvas_log **log,
	struct img_bitmap *bitmap,
	int opaque,
	uint32_t ground,
	uint64_t after)
{
	struct canvas_log *made;
	struct canvas_answer *answer;

	/* The record and the answer the drawing side gives it. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	answer = calloc(1, sizeof(*answer));
	if (answer == NULL) {
		free(made);
		return ENOMEM;
	}
	answer->refs = 1U;

	/* An empty record from the ground, numbered after what the canvas already used. */
	made->bitmap = bitmap;
	made->opaque = opaque;
	made->ground = ground;
	made->cleared = after + 1U;
	made->end = after + 1U;
	wb_vector_init(&made->batches, sizeof(struct canvas_batch *));
	made->answer = answer;
	made->count_mark = canvas_log_mark();

	/* Succeeded: the bitmap shows the record, which the caller owns. */
	bitmap->record = made;
	*log = made;
	return 0;
}

/*
 * Frees a record (NULL: none).  The bitmap no longer has a record; the hold
 * and the frame it has are the caller's to let go of
 * (img_bitmap_drop_pixels).
 */
void
canvas_log_destroy(
	struct canvas_log *log)
{
	/* No record to end. */
	if (log == NULL)
		return;

	/* The batches and the answer go with their last holder. */
	wb_stats_add(WB_STAT_CANVAS_RECORD_BYTES, -(int64_t)log->bytes);
	canvas_log_forget(log);
	canvas_log_drop_ramps(log);
	canvas_keys_release(&log->keys);
	wb_vector_release(&log->batches);
	canvas_answer_release(log->answer);
	log->bitmap->record = NULL;
	free(log);
}

/*
 * Drops everything recorded and starts again from a ground color: the clear
 * takes a number, and the frames of the record that are drawn up to an older
 * number are drawn anew.
 */
void
canvas_log_clear(
	struct canvas_log *log,
	uint32_t ground)
{
	/* The batches that the frames do not hold go. */
	canvas_log_forget(log);

	/* The clear's own number, and the ground after it. */
	log->end++;
	log->cleared = log->end;
	log->ground = ground;

	/* Nothing is counted any more, and no frame shows the new ground. */
	wb_stats_add(WB_STAT_CANVAS_RECORD_BYTES, -(int64_t)log->bytes);
	log->bytes = 0;
	log->fresh_bytes = 0;
	log->glyph_bytes = 0;
	log->tile_bytes = 0;
	log->picture_bytes = 0;
	log->oversized = 0;
	canvas_log_drop_ramps(log);
	canvas_keys_empty(&log->keys);
	log->placed_bytes = 0;
	log->placed_count = 0;
	log->source_bytes = 0;
	log->count_mark = canvas_log_mark();
	log->current = 0;
}

/*
 * Records quads of one kind, cut to the canvas and not empty, whose masks
 * are named by their place plus one in masks.  A single opaque rectangle (or
 * clear) over the whole canvas replaces the record.  The record holds the
 * masks once more.  Returns 0, or ENOMEM (the record is as it was).
 */
int
canvas_log_quads(
	struct canvas_log *log,
	int kind,
	const struct canvas_quad *quads,
	size_t count,
	struct canvas_mask *const *masks,
	size_t mask_count)
{
	uint32_t ground;
	int covers;
	int error;

	/* No quads make no run. */
	if (count == 0U)
		return 0;

	/* A rectangle that replaces the whole canvas needs no run: only its color is kept. */
	covers = canvas_log_covers(log, kind, quads, count);
	if (covers) {
		ground = quads[0].color;
		if (kind == CANVAS_RUN_CLEAR)
			ground = 0U;
		canvas_log_clear(log, ground);
		return 0;
	}

	/* The quads in the open batch, in their colors. */
	error = canvas_log_add(log, kind, NULL, quads, count, masks, mask_count);
	if (error != 0)
		return error;

	/* Succeeded: the quads are recorded. */
	return 0;
}

/*
 * Records quads painted by a gradient's or a pattern's fill, in a run of their
 * own, their masks as canvas_log_quads takes them.  A ramp of the same content
 * as one the record holds is that one again; one past what the record takes
 * makes it full, as too much of the pictures sampled does.  The record holds the fill and the masks once more.  Returns 0, or
 * ENOMEM (the record is as it was).
 */
int
canvas_log_fill(
	struct canvas_log *log,
	struct canvas_fill *fill,
	const struct canvas_quad *quads,
	size_t count,
	struct canvas_mask *const *masks,
	size_t mask_count)
{
	struct canvas_ramp *held;
	struct canvas_fill *recorded;
	size_t bytes;
	int error;

	/* No quads make no run. */
	if (count == 0U)
		return 0;

	/* A sampled picture's quads are a run of the fill's own too, its part counted as a placed one's. */
	if (fill->ramp == NULL) {
		error = canvas_log_count_key(log, fill->picture.serial, fill->source_width, fill->source_height, fill->picture.width, fill->picture.height, fill->sampling.part);
		if (error != 0)
			return error;
		error = canvas_log_add(log, CANVAS_RUN_OVER, fill, quads, count, masks, mask_count);
		return error;
	}

	/* The fill with the record's ramp of that content, when it has one. */
	held = canvas_log_find_ramp(log, fill->ramp);
	recorded = fill;
	if (held != NULL && held != fill->ramp) {
		recorded = canvas_fill_create(&fill->gradient, fill->alpha, held);
		if (recorded == NULL)
			return ENOMEM;
	} else {
		canvas_fill_retain(recorded);
	}

	/* The quads in a run of the fill's own. */
	error = canvas_log_add(log, CANVAS_RUN_OVER, recorded, quads, count, masks, mask_count);
	canvas_fill_release(recorded);
	if (error != 0)
		return error;

	/* A ramp the record did not have is held and counted once. */
	if (held == NULL) {
		bytes = (size_t)fill->ramp->width * sizeof(*fill->ramp->texels);
		log->bytes += bytes;
		log->fresh_bytes += bytes;
		wb_stats_add(WB_STAT_CANVAS_RECORD_BYTES, (int64_t)bytes);
		if (log->ramp_count < CANVAS_LOG_RAMPS_MAX) {
			canvas_ramp_retain(fill->ramp);
			log->ramps[log->ramp_count] = fill->ramp;
			log->ramp_count++;
		} else {
			log->ramps_over = 1;
		}
	}

	/* Succeeded: the quads are recorded. */
	return 0;
}

/*
 * Adds quads of one kind to the open batch, in their colors or (fill not
 * NULL) painted by a gradient.  Returns 0, or ENOMEM (the record is as it
 * was).
 */
static int
canvas_log_add(
	struct canvas_log *log,
	int kind,
	struct canvas_fill *fill,
	const struct canvas_quad *quads,
	size_t count,
	struct canvas_mask *const *masks,
	size_t mask_count)
{
	struct canvas_batch *batch;
	struct canvas_run run;
	struct canvas_run *last;
	struct canvas_quad quad;
	size_t quads_before;
	size_t masks_before;
	size_t counted_before;
	size_t bytes;
	size_t index;
	int bounds[4];
	int opened;
	int extends;
	int error;

	/* The batch that takes the new quads. */
	batch = canvas_log_open_batch(log, &opened);
	if (batch == NULL)
		return ENOMEM;
	quads_before = batch->quads.count;
	masks_before = batch->masks.count;

	/* The masks, each held once more. */
	for (index = 0; index < mask_count; index++) {
		error = wb_vector_push(&batch->masks, &masks[index]);
		if (error != 0) {
			canvas_log_give_up(log, batch, opened, quads_before, masks_before);
			return ENOMEM;
		}
		canvas_mask_retain(masks[index]);
	}

	/* The quads, their masks numbered in the batch's, and the pixels they touch. */
	bounds[0] = quads[0].left;
	bounds[1] = quads[0].top;
	bounds[2] = quads[0].right;
	bounds[3] = quads[0].bottom;
	for (index = 0; index < count; index++) {
		quad = quads[index];
		if (quad.mask != 0U)
			quad.mask += (uint32_t)masks_before;
		error = wb_vector_push(&batch->quads, &quad);
		if (error != 0) {
			canvas_log_give_up(log, batch, opened, quads_before, masks_before);
			return ENOMEM;
		}

		/* The bounds grow to take the quad in. */
		if (quad.left < bounds[0])
			bounds[0] = quad.left;
		if (quad.top < bounds[1])
			bounds[1] = quad.top;
		if (quad.right > bounds[2])
			bounds[2] = quad.right;
		if (quad.bottom > bounds[3])
			bounds[3] = quad.bottom;
	}

	/* The open batch's last run goes on when it draws the same way; a picture's run and a gradient's never do. */
	extends = 0;
	last = NULL;
	if (batch->runs.count > 0U) {
		last = wb_vector_at(&batch->runs, batch->runs.count - 1U);
		if (last->kind == kind && last->picture.hold == NULL && last->fill == NULL && fill == NULL)
			extends = 1;
	}

	/* A new run for another way. */
	if (!extends) {
		memset(&run, 0, sizeof(run));
		run.kind = kind;
		run.first = quads_before;
		run.count = count;
		memcpy(run.bounds, bounds, sizeof(run.bounds));
		run.fill = fill;
		error = wb_vector_push(&batch->runs, &run);
		if (error != 0) {
			canvas_log_give_up(log, batch, opened, quads_before, masks_before);
			return ENOMEM;
		}
		canvas_fill_retain(fill);
		log->end++;
	} else {
		last->count += count;
		if (bounds[0] < last->bounds[0])
			last->bounds[0] = bounds[0];
		if (bounds[1] < last->bounds[1])
			last->bounds[1] = bounds[1];
		if (bounds[2] > last->bounds[2])
			last->bounds[2] = bounds[2];
		if (bounds[3] > last->bounds[3])
			last->bounds[3] = bounds[3];
	}

	/* The record grew by the arrays it keeps. */
	bytes = count * sizeof(struct canvas_quad) + mask_count * sizeof(struct canvas_mask *);
	if (!extends)
		bytes += sizeof(struct canvas_run);
	if (fill != NULL)
		bytes += sizeof(struct canvas_fill);
	canvas_batch_account(batch, bytes);
	counted_before = log->bytes;
	log->bytes += bytes;

	/* The masks' alphas and what the quads cost to send. */
	for (index = 0; index < mask_count; index++)
		canvas_log_count_mask(log, masks[index]);
	wb_stats_add(WB_STAT_CANVAS_RECORD_BYTES, (int64_t)(log->bytes - counted_before));
	log->fresh_bytes += count * CANVAS_LOG_INSTANCE_BYTES;
	log->current = 0;

	/* Succeeded: the quads are recorded. */
	return 0;
}

/*
 * Records a picture laid with its top left at (x, y) by a kind, as a run of
 * its own.
 * The picture is one whose pixels are held, cut to the canvas by the caller;
 * the record holds its pixels once more.  Returns 0, or ENOMEM (the record
 * is as it was).
 */
int
canvas_log_picture(
	struct canvas_log *log,
	int kind,
	const struct img_bitmap *picture,
	int x,
	int y)
{
	struct canvas_batch *batch;
	struct canvas_run run;
	struct canvas_quad quad;
	size_t quads_before;
	size_t pixels;
	size_t bytes;
	int opened;
	int error;

	/* A picture that keeps its pixels itself: a frame's or an arena's bitmap would be read as nothing later. */
	assert(picture->pixels != NULL && picture->hold != NULL);

	/* The batch that takes the new run. */
	batch = canvas_log_open_batch(log, &opened);
	if (batch == NULL)
		return ENOMEM;
	quads_before = batch->quads.count;

	/* One quad the size of the picture, whose color only scales the texels. */
	memset(&quad, 0, sizeof(quad));
	quad.left = x;
	quad.top = y;
	quad.right = x + picture->width;
	quad.bottom = y + picture->height;
	quad.color = 0xffffffffU;
	quad.coverage = 255U;
	error = wb_vector_push(&batch->quads, &quad);
	if (error != 0) {
		canvas_log_give_up(log, batch, opened, quads_before, batch->masks.count);
		return ENOMEM;
	}

	/* The run that shows the picture's pixels. */
	memset(&run, 0, sizeof(run));
	run.kind = kind;
	run.first = quads_before;
	run.count = 1U;
	run.bounds[0] = quad.left;
	run.bounds[1] = quad.top;
	run.bounds[2] = quad.right;
	run.bounds[3] = quad.bottom;
	run.picture = *picture;
	run.picture.record = NULL;
	run.picture.drawn = NULL;
	run.picture_x = x;
	run.picture_y = y;
	error = wb_vector_push(&batch->runs, &run);
	if (error != 0) {
		canvas_log_give_up(log, batch, opened, quads_before, batch->masks.count);
		return ENOMEM;
	}
	img_hold_retain(&run.picture);
	log->end++;

	/* The record grew by the arrays and the picture. */
	pixels = (size_t)picture->width * (size_t)picture->height * sizeof(uint32_t);
	bytes = sizeof(struct canvas_quad) + sizeof(struct canvas_run);
	canvas_batch_account(batch, bytes);
	log->bytes += bytes + pixels;
	wb_stats_add(WB_STAT_CANVAS_RECORD_BYTES, (int64_t)(bytes + pixels));
	log->picture_bytes += pixels;
	log->fresh_bytes += pixels + CANVAS_LOG_INSTANCE_BYTES;
	log->current = 0;
	if (picture->width > CANVAS_LOG_PICTURE_SIDE_MAX || picture->height > CANVAS_LOG_PICTURE_SIDE_MAX)
		log->oversized = 1;

	/* Succeeded: the picture is recorded. */
	return 0;
}

/*
 * Records a picture drawImage placed, as a run of its own that holds the
 * picture's pixels (picture is the source's own bitmap, or a smaller copy of
 * it that its hold keeps) and its placement.  Returns 0, or ENOMEM (the
 * record is as it was).
 */
int
canvas_log_placed(
	struct canvas_log *log,
	const struct img_bitmap *source,
	const struct img_bitmap *picture,
	const struct canvas_placement *placement)
{
	struct canvas_batch *batch;
	struct canvas_run run;
	struct canvas_quad quad;
	size_t quads_before;
	size_t bytes;
	int opened;
	int error;

	/* Pixels the record keeps by their hold. */
	assert(picture->pixels != NULL && picture->hold != NULL);

	/* The part of the picture, and the picture, counted once each. */
	error = canvas_log_count_key(log, source->serial, source->width, source->height, picture->width, picture->height, placement->source);
	if (error != 0)
		return error;

	/* The batch that takes the new run. */
	batch = canvas_log_open_batch(log, &opened);
	if (batch == NULL)
		return ENOMEM;
	quads_before = batch->quads.count;

	/* One quad of the pixels drawn. */
	memset(&quad, 0, sizeof(quad));
	quad.left = placement->area[0];
	quad.top = placement->area[1];
	quad.right = placement->area[2];
	quad.bottom = placement->area[3];
	quad.color = 0xffffffffU;
	quad.coverage = 255U;
	error = wb_vector_push(&batch->quads, &quad);
	if (error != 0) {
		canvas_log_give_up(log, batch, opened, quads_before, batch->masks.count);
		return ENOMEM;
	}

	/* The run that samples the picture. */
	memset(&run, 0, sizeof(run));
	run.kind = CANVAS_RUN_OVER;
	run.first = quads_before;
	run.count = 1U;
	memcpy(run.bounds, placement->area, sizeof(run.bounds));
	run.picture = *picture;
	run.placed = 1;
	run.placement = *placement;
	error = wb_vector_push(&batch->runs, &run);
	if (error != 0) {
		canvas_log_give_up(log, batch, opened, quads_before, batch->masks.count);
		return ENOMEM;
	}
	img_hold_retain(picture);
	log->end++;

	/* The record grew by the arrays it keeps, and by the quad to send (the pixels stay with the GPU once sent). */
	bytes = sizeof(struct canvas_quad) + sizeof(struct canvas_run);
	canvas_batch_account(batch, bytes);
	log->bytes += bytes;
	wb_stats_add(WB_STAT_CANVAS_RECORD_BYTES, (int64_t)bytes);
	log->fresh_bytes += CANVAS_LOG_INSTANCE_BYTES;
	log->current = 0;

	/* Succeeded: the placement is recorded. */
	return 0;
}

/* Finds the slot of a key; NULL when the table does not hold it. */
struct canvas_key_slot *
canvas_keys_find(
	const struct canvas_keys *keys,
	const struct canvas_key *key)
{
	size_t at;
	int same;

	/* No table yet. */
	if (keys->capacity == 0U)
		return NULL;

	/* The slots from the key's, up to an empty one. */
	for (at = canvas_key_hash(key) & (keys->capacity - 1U); keys->slots[at].key.serial != 0U; at = (at + 1U) & (keys->capacity - 1U)) {
		same = canvas_key_same(&keys->slots[at].key, key);
		if (same)
			return &keys->slots[at];
	}
	return NULL;
}

/* Adds a key the table does not hold, with what is kept with it.  Returns 0, or ENOMEM (the table is as it was). */
int
canvas_keys_add(
	struct canvas_keys *keys,
	const struct canvas_key *key,
	uint32_t x,
	uint32_t y)
{
	struct canvas_key_slot slot;
	size_t capacity;
	int error;

	/* A table at most half full. */
	if (2U * (keys->count + 1U) > keys->capacity) {
		capacity = keys->capacity == 0U ? CANVAS_KEYS_MIN : 2U * keys->capacity;
		error = canvas_keys_rebuild(keys, capacity, keys->count);
		if (error != 0)
			return error;
	}

	/* The key. */
	slot.key = *key;
	slot.x = x;
	slot.y = y;
	slot.order = keys->count;
	canvas_keys_insert(keys->slots, keys->capacity, &slot);
	keys->count++;

	/* Succeeded: the table holds the key. */
	return 0;
}

/*
 * Forgets the keys added after the first keep.  Returns 0, or ENOMEM (the
 * table is then empty).
 */
int
canvas_keys_forget(
	struct canvas_keys *keys,
	size_t keep)
{
	int error;

	/* Nothing to forget. */
	if (keep >= keys->count)
		return 0;

	/* A table with the keys kept, or none. */
	error = canvas_keys_rebuild(keys, keys->capacity, keep);
	if (error != 0) {
		canvas_keys_empty(keys);
		return error;
	}

	/* Succeeded: the later keys are gone. */
	return 0;
}

/* Forgets every key; the table keeps its size. */
void
canvas_keys_empty(
	struct canvas_keys *keys)
{
	if (keys->slots != NULL)
		memset(keys->slots, 0, keys->capacity * sizeof(*keys->slots));
	keys->count = 0U;
}

/* Frees a table of keys and leaves it empty. */
void
canvas_keys_release(
	struct canvas_keys *keys)
{
	free(keys->slots);
	memset(keys, 0, sizeof(*keys));
}

/*
 * Makes the bitmap show a frame of everything recorded: the open batch is
 * closed, the closed ones are joined, and the bitmap holds the new frame in
 * place of the one before.  Nothing is done when the bitmap already shows
 * it all.  Returns 0, ENOMEM, or the threads' error for the frame's lock
 * (the bitmap is as it was).
 */
int
canvas_log_present(
	struct canvas_log *log)
{
	struct canvas_frame *frame;
	struct img_hold *hold;
	int error;

	/* The frame the bitmap has shows everything. */
	if (log->current)
		return 0;

	/* The open batch is closed: from now on it does not change. */
	if (log->open != NULL) {
		error = wb_vector_push(&log->batches, &log->open);
		if (error != 0)
			return ENOMEM;
		log->open = NULL;
		canvas_log_join(log);
	}

	/* A frame of the closed batches, and the hold that keeps it. */
	error = canvas_frame_create(log, &frame);
	if (error != 0)
		return error;
	hold = img_hold_owned(frame, canvas_frame_release);
	if (hold == NULL) {
		canvas_frame_release(frame);
		return ENOMEM;
	}

	/* The bitmap shows the new frame in place of the old one. */
	img_hold_release(log->bitmap->hold);
	log->bitmap->hold = hold;
	log->bitmap->drawn = frame;
	log->fresh_bytes = 0;
	log->current = 1;

	/* Succeeded: the bitmap shows the record. */
	return 0;
}

/*
 * Brings a bitmap's frame up to date with its record before a hold is taken
 * on it (the page's thread only); a bitmap without a record needs nothing.
 * Returns 0, or canvas_log_present's error.
 */
int
canvas_present(
	const struct img_bitmap *bitmap)
{
	int error;

	/* Pixels are shown as they are. */
	if (bitmap->record == NULL)
		return 0;

	/* The record takes a frame of itself. */
	error = canvas_log_present(bitmap->record);
	if (error != 0)
		return error;

	/* Succeeded: the bitmap shows its record. */
	return 0;
}

/*
 * Gives what a bitmap shows with pixels, for one that draws them on the CPU
 * or copies them: a canvas's record takes a frame of itself first (the page's
 * thread only) and *shown is the bitmap with the frame's pixels, which the
 * frame keeps; a bitmap with neither record nor frame is shown as it is.
 * *shown holds nothing and lives while the bitmap's picture does.  Returns 0,
 * or the error of the frame or of its pixels.
 */
int
canvas_shown(
	const struct img_bitmap *bitmap,
	struct img_bitmap *shown)
{
	const struct img_bitmap *pixels;
	uint32_t *blank;
	int error;

	/* The frame up to date. */
	error = canvas_present(bitmap);
	if (error != 0)
		return error;
	*shown = *bitmap;

	/* A shared image is read by the GPU renderer only: pixels of its size that show nothing stand for it here. */
	if (bitmap->shared != NULL) {
		blank = paint_shared_image_blank(bitmap->shared);
		if (blank == NULL)
			return ENOMEM;
		shown->pixels = blank;
		shown->shared = NULL;
		return 0;
	}
	if (bitmap->drawn == NULL)
		return 0;

	/* The frame's pixels, drawn on the CPU the first time they are asked for. */
	error = canvas_frame_pixels(bitmap->drawn, &pixels);
	if (error != 0)
		return error;
	shown->pixels = pixels->pixels;
	shown->record = NULL;

	/* Succeeded: the picture has pixels. */
	return 0;
}

/*
 * Tells whether a record holds more than it may: more than the canvas's own
 * pixels (at least 1 MiB), more to send than one picture of the canvas, too
 * many masks, pictures, gradient ramps or placed pictures, or a picture too
 * large.
 */
int
canvas_log_full(
	const struct canvas_log *log)
{
	size_t canvas_bytes;
	size_t limit;

	/* What the canvas's own pixels would take. */
	canvas_bytes = (size_t)log->bitmap->width * (size_t)log->bitmap->height * sizeof(uint32_t);
	limit = canvas_bytes;
	if (limit < CANVAS_LOG_BYTES_MIN)
		limit = CANVAS_LOG_BYTES_MIN;

	/* Each of the limits. */
	if (log->oversized)
		return 1;
	if (log->bytes > limit)
		return 1;
	if (log->fresh_bytes > canvas_bytes)
		return 1;
	if (log->glyph_bytes > CANVAS_LOG_GLYPH_BYTES_MAX)
		return 1;
	if (log->tile_bytes > CANVAS_LOG_TILE_BYTES_MAX)
		return 1;
	if (log->picture_bytes > CANVAS_LOG_PICTURE_BYTES_MAX)
		return 1;
	if (log->ramps_over)
		return 1;
	if (log->placed_bytes > CANVAS_LOG_PLACED_BYTES_MAX || log->placed_count > CANVAS_LOG_PLACED_COUNT_MAX)
		return 1;
	if (log->source_bytes > CANVAS_LOG_SOURCES_BYTES_MAX)
		return 1;

	/* Succeeded: the record may go on. */
	return 0;
}

/* Tells whether the drawing side refused a frame of the record. */
int
canvas_log_refused(
	const struct canvas_log *log)
{
	unsigned refused;

	/* The answer may be set on another thread. */
	refused = portable_atomic_load(&log->answer->refused, PORTABLE_ACQUIRE);
	if (refused != 0U)
		return 1;
	return 0;
}

/*
 * Draws everything recorded into an output: the ground, then every run of
 * the closed batches and of the open one, in order.
 */
void
canvas_log_paint(
	const struct canvas_log *log,
	struct canvas_output *out)
{
	struct canvas_batch *const *batches;
	size_t index;

	/* The ground under everything. */
	canvas_ground_paint(out, log->ground);

	/* The closed batches, then the open one. */
	batches = log->batches.items;
	for (index = 0; index < log->batches.count; index++)
		canvas_batch_paint(batches[index], out);
	if (log->open != NULL)
		canvas_batch_paint(log->open, out);
}

/*
 * Gives the pixels of a frame, drawn on the CPU the first time they are asked
 * for and kept by the frame.  Any thread may ask.  Returns 0, or ENOMEM.
 */
int
canvas_frame_pixels(
	const struct canvas_frame *frame,
	const struct img_bitmap **bitmap)
{
	struct canvas_frame *made;
	int error;

	/* The raster and its lock are the only parts of a frame that change. */
	made = (struct canvas_frame *)frame;
	wb_mutex_lock(&made->lock);

	error = 0;
	if (made->raster.pixels == NULL)
		error = canvas_frame_raster(made);

	wb_mutex_unlock(&made->lock);

	/* Reports why the pixels could not be drawn. */
	if (error != 0)
		return error;

	/* Succeeded: the frame's own pixels. */
	*bitmap = &made->raster;
	return 0;
}

/*
 * Finds the run of a number in a frame, and its batch; NULL for a number the
 * frame does not have.
 */
const struct canvas_run *
canvas_frame_run(
	const struct canvas_frame *frame,
	uint64_t number,
	const struct canvas_batch **batch)
{
	const struct canvas_batch *found;
	const struct canvas_run *runs;
	size_t low;
	size_t high;
	size_t middle;

	/* The frame has the runs from the last clear up to its end. */
	if (number < frame->cleared || number >= frame->end)
		return NULL;

	/* The last batch that starts at or before the number. */
	low = 0;
	high = frame->batch_count;
	while (high - low > 1U) {
		middle = low + (high - low) / 2U;
		if (frame->batches[middle]->first <= number) {
			low = middle;
		} else {
			high = middle;
		}
	}
	found = frame->batches[low];

	/* Succeeded: the run and its batch. */
	*batch = found;
	runs = found->runs.items;
	return runs + (size_t)(number - found->first);
}

/* Answers the record that a frame of it could not be drawn from its runs; any thread may. */
void
canvas_frame_refuse(
	const struct canvas_frame *frame)
{
	/* The record reads it when it draws next. */
	portable_atomic_store(&frame->answer->refused, 1U, PORTABLE_RELEASE);
}

/* Tells whether a frame of the record was refused. */
int
canvas_frame_refused(
	const struct canvas_frame *frame)
{
	unsigned refused;

	/* The answer may be set on another thread. */
	refused = portable_atomic_load(&frame->answer->refused, PORTABLE_ACQUIRE);
	if (refused != 0U)
		return 1;
	return 0;
}

/* Takes a new mark for a record to count its kept masks by. */
static uint64_t
canvas_log_mark(void)
{
	uint64_t mark;

	/* A mark no other record had. */
	mark = portable_atomic_fetch_add(&canvas_log_next_mark, 1U, PORTABLE_RELAXED);
	return mark;
}

/*
 * Counts a part (left, top, right, bottom) of a picture of a serial that the
 * record points at, width by height (its own size, or a smaller copy's), and
 * the whole picture it is of, when the record does not hold them yet.
 * Returns 0, or ENOMEM.
 */
static int
canvas_log_count_key(
	struct canvas_log *log,
	uint64_t serial,
	int source_width,
	int source_height,
	int width,
	int height,
	const int part[4])
{
	struct canvas_key key;
	struct canvas_key whole;
	struct canvas_key_slot *slot;
	int error;

	/* The whole picture, by its serial and size. */
	memset(&whole, 0, sizeof(whole));
	whole.serial = serial;
	whole.width = source_width;
	whole.height = source_height;
	slot = canvas_keys_find(&log->keys, &whole);
	if (slot == NULL) {
		error = canvas_keys_add(&log->keys, &whole, 0U, 0U);
		if (error != 0)
			return error;
		log->source_bytes += (size_t)source_width * (size_t)source_height * sizeof(uint32_t);
	}

	/* The part sampled. */
	memset(&key, 0, sizeof(key));
	key.serial = serial;
	key.width = width;
	key.height = height;
	memcpy(key.part, part, sizeof(key.part));
	slot = canvas_keys_find(&log->keys, &key);
	if (slot == NULL) {
		error = canvas_keys_add(&log->keys, &key, 0U, 0U);
		if (error != 0)
			return error;
		log->placed_bytes += (size_t)(key.part[2] - key.part[0]) * (size_t)(key.part[3] - key.part[1]) * sizeof(uint32_t);
		log->placed_count++;
	}

	/* Succeeded: both are counted. */
	return 0;
}

/* The number a key starts looking at. */
static size_t
canvas_key_hash(
	const struct canvas_key *key)
{
	uint64_t mixed;
	int index;

	/* Each number of it, mixed by a multiplication. */
	mixed = key->serial * 0x9e3779b97f4a7c15ULL;
	mixed = (mixed ^ (uint64_t)(uint32_t)key->width) * 0x9e3779b97f4a7c15ULL;
	mixed = (mixed ^ (uint64_t)(uint32_t)key->height) * 0x9e3779b97f4a7c15ULL;
	for (index = 0; index < 4; index++)
		mixed = (mixed ^ (uint64_t)(uint32_t)key->part[index]) * 0x9e3779b97f4a7c15ULL;
	return (size_t)(mixed >> 32);
}

/* Tells whether two keys are one. */
static int
canvas_key_same(
	const struct canvas_key *first,
	const struct canvas_key *second)
{
	int same;

	if (first->serial != second->serial || first->width != second->width || first->height != second->height)
		return 0;
	same = memcmp(first->part, second->part, sizeof(first->part));
	return same == 0;
}

/* Puts a slot into the first empty one from its key's. */
static void
canvas_keys_insert(
	struct canvas_key_slot *slots,
	size_t capacity,
	const struct canvas_key_slot *slot)
{
	size_t at;

	/* The table is never full. */
	at = canvas_key_hash(&slot->key) & (capacity - 1U);
	while (slots[at].key.serial != 0U)
		at = (at + 1U) & (capacity - 1U);
	slots[at] = *slot;
}

/* Makes a table anew with a capacity, keeping the first keep keys added.  Returns 0, or ENOMEM (the table is as it was). */
static int
canvas_keys_rebuild(
	struct canvas_keys *keys,
	size_t capacity,
	size_t keep)
{
	struct canvas_key_slot *slots;
	size_t at;

	/* A new table with the keys kept. */
	slots = calloc(capacity, sizeof(*slots));
	if (slots == NULL)
		return ENOMEM;
	for (at = 0; at < keys->capacity; at++) {
		if (keys->slots[at].key.serial != 0U && keys->slots[at].order < keep)
			canvas_keys_insert(slots, capacity, &keys->slots[at]);
	}
	free(keys->slots);
	keys->slots = slots;
	keys->capacity = capacity;
	keys->count = keep;

	/* Succeeded: the table holds them. */
	return 0;
}

/* Finds a ramp of the record with the same content (the ramp itself included); NULL when it holds none. */
static struct canvas_ramp *
canvas_log_find_ramp(
	const struct canvas_log *log,
	const struct canvas_ramp *ramp)
{
	struct canvas_ramp *held;
	size_t index;
	int same;

	/* The hash first, then every texel. */
	for (index = 0; index < log->ramp_count; index++) {
		held = log->ramps[index];
		if (held == ramp)
			return held;
		if (held->hash != ramp->hash || held->width != ramp->width ||
		    held->first_color != ramp->first_color || held->last_color != ramp->last_color)
			continue;
		same = memcmp(held->texels, ramp->texels, (size_t)ramp->width * sizeof(*ramp->texels));
		if (same == 0)
			return held;
	}
	return NULL;
}

/* Lets go of the ramps a record holds. */
static void
canvas_log_drop_ramps(
	struct canvas_log *log)
{
	size_t index;

	/* Each held once. */
	for (index = 0; index < log->ramp_count; index++)
		canvas_ramp_release(log->ramps[index]);
	log->ramp_count = 0U;
	log->ramps_over = 0;
}

/* Lets go of every batch of a record, open and closed. */
static void
canvas_log_forget(
	struct canvas_log *log)
{
	struct canvas_batch **batches;
	size_t index;

	/* The closed batches; frames that hold them keep them. */
	batches = log->batches.items;
	for (index = 0; index < log->batches.count; index++)
		canvas_batch_release(batches[index]);
	wb_vector_clear(&log->batches);

	/* The open one, which only the record holds. */
	if (log->open != NULL)
		canvas_batch_release(log->open);
	log->open = NULL;
}

/* Gives the record's open batch, made when there is none (*opened is then set); NULL when memory is short. */
static struct canvas_batch *
canvas_log_open_batch(
	struct canvas_log *log,
	int *opened)
{
	/* The one already open. */
	*opened = 0;
	if (log->open != NULL)
		return log->open;

	/* A new one, whose first run takes the next number. */
	log->open = canvas_batch_create(log->end);
	if (log->open == NULL)
		return NULL;

	/* Succeeded: the record holds the new batch. */
	*opened = 1;
	return log->open;
}

/* Tells whether the quads are one rectangle that replaces every pixel of the canvas. */
static int
canvas_log_covers(
	const struct canvas_log *log,
	int kind,
	const struct canvas_quad *quads,
	size_t count)
{
	/* Only one rectangle with no mask, covering fully. */
	if (count != 1U)
		return 0;
	if (quads[0].mask != 0U)
		return 0;
	if (quads[0].coverage != 255U)
		return 0;

	/* Over the whole canvas. */
	if (quads[0].left > 0 || quads[0].top > 0)
		return 0;
	if (quads[0].right < log->bitmap->width || quads[0].bottom < log->bitmap->height)
		return 0;

	/* A clear replaces whatever its color; a paint only with an opaque one. */
	if (kind == CANVAS_RUN_CLEAR)
		return 1;
	if ((quads[0].color >> 24) != 0xffU)
		return 0;
	return 1;
}

/* Counts the alphas of a mask recorded; one the glyph cache keeps counts once for the record's mark. */
static void
canvas_log_count_mask(
	struct canvas_log *log,
	struct canvas_mask *mask)
{
	size_t bytes;

	/* The alphas. */
	bytes = (size_t)mask->width * (size_t)mask->height;

	/* A kept glyph is one mask however often it is drawn. */
	if (mask->kept) {
		if (mask->counted == log->count_mark)
			return;
		mask->counted = log->count_mark;
		log->glyph_bytes += bytes;
	} else {
		log->tile_bytes += bytes;
	}

	/* The record and what is new to send. */
	log->bytes += bytes;
	log->fresh_bytes += bytes;
}

/* Takes back what a recording pushed to the open batch before memory ran short. */
static void
canvas_log_give_up(
	struct canvas_log *log,
	struct canvas_batch *batch,
	int opened,
	size_t quads_before,
	size_t masks_before)
{
	struct canvas_mask **masks;
	size_t index;

	/* A batch made for this recording goes whole. */
	if (opened) {
		canvas_batch_release(batch);
		log->open = NULL;
		return;
	}

	/* The masks held for it, then the arrays cut back. */
	masks = batch->masks.items;
	for (index = masks_before; index < batch->masks.count; index++)
		canvas_mask_release(masks[index]);
	batch->masks.count = masks_before;
	batch->quads.count = quads_before;
}

/*
 * Joins the last two closed batches into a new one while the earlier is no
 * larger than the later, so that their number grows with the logarithm of the
 * record.  Memory short leaves them apart.
 */
static void
canvas_log_join(
	struct canvas_log *log)
{
	struct canvas_batch **batches;
	struct canvas_batch *earlier;
	struct canvas_batch *later;
	struct canvas_batch *joined;
	int error;

	/* While there are two to join. */
	while (log->batches.count >= 2U) {
		batches = log->batches.items;
		earlier = batches[log->batches.count - 2U];
		later = batches[log->batches.count - 1U];
		if (earlier->bytes / 2U > later->bytes)
			return;

		/* A new batch with both, as frames may hold the two. */
		joined = canvas_batch_create(earlier->first);
		if (joined == NULL)
			return;
		error = canvas_batch_append(joined, earlier);
		if (error == 0)
			error = canvas_batch_append(joined, later);
		if (error != 0) {
			canvas_batch_release(joined);
			return;
		}

		/* The new one stands for the two. */
		canvas_batch_release(earlier);
		canvas_batch_release(later);
		batches[log->batches.count - 2U] = joined;
		wb_vector_pop(&log->batches);
	}
}

/* Makes an empty batch whose first run will take the number first, held once; NULL when memory is short. */
static struct canvas_batch *
canvas_batch_create(
	uint64_t first)
{
	struct canvas_batch *batch;

	/* An empty batch. */
	batch = calloc(1, sizeof(*batch));
	if (batch == NULL)
		return NULL;
	batch->refs = 1U;
	batch->first = first;
	wb_vector_init(&batch->runs, sizeof(struct canvas_run));
	wb_vector_init(&batch->quads, sizeof(struct canvas_quad));
	wb_vector_init(&batch->masks, sizeof(struct canvas_mask *));
	canvas_batch_account(batch, sizeof(*batch));

	/* Succeeded: the caller holds the batch. */
	return batch;
}

/* Counts bytes a batch grew by. */
static void
canvas_batch_account(
	struct canvas_batch *batch,
	size_t bytes)
{
	/* The batch remembers them to give them back when it goes. */
	batch->bytes += bytes;
	wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)bytes);
}

/* Counts one more holder of a batch. */
static void
canvas_batch_retain(
	struct canvas_batch *batch)
{
	portable_atomic_fetch_add(&batch->refs, 1U, PORTABLE_RELAXED);
}

/* Lets go of a batch: it goes with its last holder, and lets go of its masks and pictures. */
static void
canvas_batch_release(
	struct canvas_batch *batch)
{
	struct canvas_run *runs;
	struct canvas_mask **masks;
	unsigned refs;
	size_t index;

	/* One holder less; others still hold it. */
	refs = portable_atomic_sub_fetch(&batch->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The pictures the runs show and the fills that paint them. */
	runs = batch->runs.items;
	for (index = 0; index < batch->runs.count; index++) {
		if (runs[index].picture.hold != NULL)
			img_hold_release(runs[index].picture.hold);
		canvas_fill_release(runs[index].fill);
	}

	/* The masks the quads name. */
	masks = batch->masks.items;
	for (index = 0; index < batch->masks.count; index++)
		canvas_mask_release(masks[index]);

	/* The arrays and the batch. */
	wb_stats_memory_add(WB_MEMORY_IMAGE, -(int64_t)batch->bytes);
	wb_vector_release(&batch->runs);
	wb_vector_release(&batch->quads);
	wb_vector_release(&batch->masks);
	free(batch);
}

/*
 * Appends the runs, quads and masks of a batch to another, which holds the
 * masks, pictures and fills once more.  The runs keep their number and their order.
 * Returns 0, or ENOMEM (the batch is then only fit to be released).
 */
static int
canvas_batch_append(
	struct canvas_batch *batch,
	const struct canvas_batch *from)
{
	const struct canvas_run *runs;
	const struct canvas_quad *quads;
	struct canvas_mask *const *masks;
	struct canvas_run run;
	struct canvas_quad quad;
	size_t quads_before;
	size_t masks_before;
	size_t index;
	int error;

	/* Where the appended quads and masks start. */
	quads_before = batch->quads.count;
	masks_before = batch->masks.count;

	/* The runs, their quads found after the ones already there. */
	runs = from->runs.items;
	for (index = 0; index < from->runs.count; index++) {
		run = runs[index];
		run.first += quads_before;
		error = wb_vector_push(&batch->runs, &run);
		if (error != 0)
			return ENOMEM;
		if (run.picture.hold != NULL)
			img_hold_retain(&run.picture);
		canvas_fill_retain(run.fill);
	}

	/* The quads, their masks numbered in this batch's. */
	quads = from->quads.items;
	for (index = 0; index < from->quads.count; index++) {
		quad = quads[index];
		if (quad.mask != 0U)
			quad.mask += (uint32_t)masks_before;
		error = wb_vector_push(&batch->quads, &quad);
		if (error != 0)
			return ENOMEM;
	}

	/* The masks, each held once more. */
	masks = from->masks.items;
	for (index = 0; index < from->masks.count; index++) {
		error = wb_vector_push(&batch->masks, &masks[index]);
		if (error != 0)
			return ENOMEM;
		canvas_mask_retain(masks[index]);
	}

	/* The bytes of what was appended (the other's record itself is not). */
	canvas_batch_account(batch, from->bytes - sizeof(*from));

	/* Succeeded: the batch has both. */
	return 0;
}

/* Draws the runs of a batch into an output, in order. */
static void
canvas_batch_paint(
	const struct canvas_batch *batch,
	struct canvas_output *out)
{
	const struct canvas_run *runs;
	const struct canvas_quad *quads;
	struct canvas_mask *const *masks;
	const struct img_bitmap *picture;
	size_t index;
	size_t at;

	/* The arrays the runs point into. */
	runs = batch->runs.items;
	quads = batch->quads.items;
	masks = batch->masks.items;

	/* Each run: its quads with their colors, by their gradient, or the picture they show or sample. */
	for (index = 0; index < batch->runs.count; index++) {
		if (runs[index].placed) {
			picture = &runs[index].picture;
			canvas_placed_paint(out, picture->pixels + (size_t)runs[index].placement.source[1] * (size_t)picture->width + (size_t)runs[index].placement.source[0], (size_t)picture->width, &runs[index].placement);
		} else if (runs[index].picture.hold != NULL) {
			for (at = 0; at < runs[index].count; at++)
				canvas_picture_paint(&runs[index], &quads[runs[index].first + at], out);
		} else if (runs[index].fill != NULL) {
			canvas_fill_paint(out, runs[index].fill, quads + runs[index].first, runs[index].count, masks);
		} else {
			canvas_quads_paint(out, (enum canvas_run_kind)runs[index].kind, quads + runs[index].first, runs[index].count, masks);
		}
	}
}

/* Sets every pixel of an output to the ground color. */
static void
canvas_ground_paint(
	struct canvas_output *out,
	uint32_t ground)
{
	uint32_t *pixels;
	int row;
	int column;

	/* Row by row. */
	for (row = out->top; row < out->bottom; row++) {
		pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		for (column = out->left; column < out->right; column++)
			pixels[column - out->left] = ground;
	}
}

/* Draws one quad of a picture's run: its texels over the pixels, by the quad's coverage. */
static void
canvas_picture_paint(
	const struct canvas_run *run,
	const struct canvas_quad *quad,
	struct canvas_output *out)
{
	const uint32_t *texels;
	uint32_t *pixels;
	uint32_t texel;
	int left;
	int top;
	int right;
	int bottom;
	int row;
	int column;

	/* The quad, cut to the output. */
	left = quad->left;
	if (left < out->left)
		left = out->left;
	top = quad->top;
	if (top < out->top)
		top = out->top;
	right = quad->right;
	if (right > out->right)
		right = out->right;
	bottom = quad->bottom;
	if (bottom > out->bottom)
		bottom = out->bottom;
	if (right <= left || bottom <= top)
		return;

	/* Each pixel with the picture's texel there; a transparent one changes nothing. */
	for (row = top; row < bottom; row++) {
		pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		texels = run->picture.pixels + (size_t)(row - run->picture_y) * (size_t)run->picture.width;
		for (column = left; column < right; column++) {
			texel = texels[column - run->picture_x];
			if ((texel >> 24) == 0U)
				continue;

			/* A mode's picture carries its coverage in its alpha; its quad covers every pixel. */
			if (run->kind != CANVAS_RUN_OVER) {
				pixels[column - out->left] = canvas_mode_pixel(pixels[column - out->left], texel, run->kind);
				continue;
			}

			pixels[column - out->left] = canvas_composite_pixel(pixels[column - out->left], texel, quad->coverage);
		}
	}
}

/* Lets go of an answer: it goes with its last holder. */
static void
canvas_answer_release(
	struct canvas_answer *answer)
{
	unsigned refs;

	/* One holder less; others still hold it. */
	refs = portable_atomic_sub_fetch(&answer->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;
	free(answer);
}

/* Makes a frame of a record's closed batches (the open one is empty then).  Returns 0, ENOMEM, or the threads' error for its lock. */
static int
canvas_frame_create(
	const struct canvas_log *log,
	struct canvas_frame **frame)
{
	struct canvas_frame *made;
	struct canvas_batch *const *batches;
	size_t index;
	int error;

	/* The frame and its list of batches. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->batch_count = log->batches.count;
	if (made->batch_count > 0U) {
		made->batches = calloc(made->batch_count, sizeof(*made->batches));
		if (made->batches == NULL) {
			free(made);
			return ENOMEM;
		}
	}
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made->batches);
		free(made);
		return error;
	}

	/* What it shows: the batches held once more, and the numbers. */
	batches = log->batches.items;
	for (index = 0; index < made->batch_count; index++) {
		made->batches[index] = batches[index];
		canvas_batch_retain(made->batches[index]);
	}
	made->width = log->bitmap->width;
	made->height = log->bitmap->height;
	made->opaque = log->opaque;
	made->ground = log->ground;
	made->cleared = log->cleared;
	made->end = log->end;
	made->answer = log->answer;
	portable_atomic_fetch_add(&made->answer->refs, 1U, PORTABLE_RELAXED);
	wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)(sizeof(*made) + made->batch_count * sizeof(*made->batches)));

	/* Succeeded: the caller owns the frame. */
	*frame = made;
	return 0;
}

/* Frees a frame when the last hold on it goes (on any thread). */
static void
canvas_frame_release(
	void *owner)
{
	struct canvas_frame *frame;
	size_t index;

	/* The batches and the answer go with their last holder. */
	frame = owner;
	for (index = 0; index < frame->batch_count; index++)
		canvas_batch_release(frame->batches[index]);
	canvas_answer_release(frame->answer);

	/* The pixels made of it, its lock and the frame itself. */
	img_bitmap_release(&frame->raster);
	wb_mutex_destroy(&frame->lock);
	wb_stats_memory_add(WB_MEMORY_IMAGE, -(int64_t)(sizeof(*frame) + frame->batch_count * sizeof(*frame->batches)));
	free(frame->batches);
	free(frame);
}

/* Draws the frame's runs into pixels of its own (under its lock).  Returns 0, or ENOMEM. */
static int
canvas_frame_raster(
	struct canvas_frame *frame)
{
	struct canvas_output out;
	size_t index;
	int error;

	/* Pixels of the canvas's size. */
	error = img_bitmap_create(&frame->raster, frame->width, frame->height);
	if (error != 0)
		return ENOMEM;

	/* The ground, then every batch in order. */
	out.pixels = frame->raster.pixels;
	out.stride = frame->width;
	out.left = 0;
	out.top = 0;
	out.right = frame->width;
	out.bottom = frame->height;
	canvas_ground_paint(&out, frame->ground);
	for (index = 0; index < frame->batch_count; index++)
		canvas_batch_paint(frame->batches[index], &out);

	/* Succeeded: the frame has its pixels. */
	return 0;
}
