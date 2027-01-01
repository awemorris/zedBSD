/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frames of a moving picture and the picture at each (image/anim.h).
 * Only the canvas, the table of the frames and, where a disposal asks for
 * it, one copy of a frame's rectangle are kept: no frame's picture is held,
 * so that a long file costs no more than a short one of its size.
 */

#include "image/anim.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* A frame that asks for this long or less, in milliseconds, is shown for IMG_ANIM_DELAY_SLOWED. */
#define IMG_ANIM_DELAY_SHORT	10
#define IMG_ANIM_DELAY_SLOWED	100

/* The room of a table's first frames. */
#define IMG_ANIM_ROOM_FIRST	16

/*
 * One opened moving picture.  bytes are the caller's, borrowed for its life.
 * canvas holds the frames laid up to position, whose disposal is not done
 * yet; nothing is laid when it has no pixels, and position is then -1.
 * saved holds the saved_count pixels that frame position's rectangle had
 * before it, when that frame puts them back (NULL otherwise).
 */
struct img_anim {
	const unsigned char *bytes;
	size_t length;
	enum img_kind kind;
	struct img_anim_table table;
	struct img_bitmap canvas;
	uint32_t *saved;
	size_t saved_count;
	int position;
};

static int anim_key(const struct img_anim *anim, int index);
static int anim_stands_alone(const struct img_anim *anim, int index);
static int anim_clear(struct img_anim *anim);
static int anim_step(struct img_anim *anim, int index, int *changed);
static void anim_dispose(struct img_anim *anim, int *changed);
static int anim_save(struct img_anim *anim, const int *box);
static int anim_piece(const struct img_anim *anim, const struct img_anim_frame *frame, struct img_bitmap *piece);
static void anim_draw(struct img_anim *anim, const struct img_anim_frame *frame, const struct img_bitmap *piece, const int *box);
static uint32_t anim_over(uint32_t source, uint32_t under);
static void anim_clip(const struct img_anim *anim, const struct img_anim_frame *frame, int *box);
static void anim_union(int *changed, const int *box);

/*
 * Opens a file's bytes as a moving picture.  Reports 0, ENOTSUP for a file
 * that is not one (another kind, or fewer than two whole frames), or ENOMEM.
 * *anim is NULL unless it reports 0.
 */
int
img_anim_open(
	const unsigned char *bytes,
	size_t length,
	struct img_anim **anim)
{
	struct img_anim *opened;
	int error;

	/* The record, with nothing laid on its canvas. */
	*anim = NULL;
	opened = calloc(1, sizeof(*opened));
	if (opened == NULL)
		return ENOMEM;
	opened->bytes = bytes;
	opened->length = length;
	opened->position = -1;

	/* The frames, read by the reader of the file's kind. */
	opened->kind = img_sniff(bytes, length);
	switch (opened->kind) {
	case IMG_GIF:
		error = img_anim_scan_gif(bytes, length, &opened->table);
		break;
	case IMG_PNG:
		error = img_anim_scan_png(bytes, length, &opened->table);
		break;
	case IMG_WEBP:
		error = img_anim_scan_webp(bytes, length, &opened->table);
		break;
	default:
		error = ENOTSUP;
		break;
	}
	if (error != 0) {
		img_anim_close(opened);
		return error;
	}

	/* One frame or none moves nothing. */
	if (opened->table.count < 2) {
		img_anim_close(opened);
		return ENOTSUP;
	}

	/* Before the first frame there is nothing to put back: its rectangle is cleared instead. */
	if (opened->table.frames[0].dispose == IMG_ANIM_RESTORE)
		opened->table.frames[0].dispose = IMG_ANIM_CLEAR;

	/* Succeeded: the caller owns the moving picture. */
	*anim = opened;
	return 0;
}

/* Frees a moving picture (NULL is nothing); the file's bytes stay the caller's. */
void
img_anim_close(
	struct img_anim *anim)
{
	/* Nothing opened. */
	if (anim == NULL)
		return;

	/* The canvas and its copy, the table and the record. */
	img_anim_rest(anim);
	free(anim->table.frames);
	free(anim);
}

/* Tells how many frames a moving picture has. */
int
img_anim_frames(
	const struct img_anim *anim)
{
	/* The frames of the table. */
	return anim->table.count;
}

/* Tells how many times a moving picture is played (0: for ever). */
int
img_anim_plays(
	const struct img_anim *anim)
{
	/* What the file says. */
	return anim->table.plays;
}

/*
 * Tells how long a frame is shown, in milliseconds; a time too short to be
 * meant, and an index with no frame, give IMG_ANIM_DELAY_SLOWED.
 */
int
img_anim_delay(
	const struct img_anim *anim,
	int index)
{
	int delay;

	/* A frame of the table. */
	if (index < 0 || index >= anim->table.count)
		return IMG_ANIM_DELAY_SLOWED;

	/* Its time, slowed when it is too short. */
	delay = anim->table.frames[index].delay;
	if (delay <= IMG_ANIM_DELAY_SHORT)
		return IMG_ANIM_DELAY_SLOWED;

	/* The frame's own time. */
	return delay;
}

/*
 * Gives the picture shown at a frame as a new bitmap of the canvas's size,
 * which the caller releases.  changed is the rectangle (left, top, right,
 * bottom) around where it differs from the picture the last call that
 * succeeded gave, and the whole canvas for the first one and after the canvas
 * was made again.
 *
 * Reports 0, EINVAL for an index with no frame, ENOMEM, or the error of a
 * frame that cannot be decoded; the frames are then those before it.  out is
 * empty unless it reports 0.
 */
int
img_anim_compose(
	struct img_anim *anim,
	int index,
	struct img_bitmap *out,
	int changed[4])
{
	int box[4];
	int key;
	int from;
	int at;
	int error;

	/* A frame of the table. */
	memset(out, 0, sizeof(*out));
	if (index < 0 || index >= anim->table.count)
		return EINVAL;

	/* Goes on from the canvas when it is between the start the frame needs and the frame itself; otherwise starts again there. */
	key = anim_key(anim, index);
	memset(box, 0, sizeof(box));
	from = anim->position + 1;
	if (anim->canvas.pixels == NULL ||
	    anim->position < key ||
	    anim->position > index) {
		error = anim_clear(anim);
		if (error != 0) {
			img_anim_rest(anim);
			return error;
		}
		from = key;
		box[2] = anim->canvas.width;
		box[3] = anim->canvas.height;
	}

	/* Lays each frame up to the one asked for; a frame that cannot be decoded ends the frames before it. */
	for (at = from; at <= index; at++) {
		error = anim_step(anim, at, box);
		if (error != 0) {
			img_anim_rest(anim);
			if (error != ENOMEM)
				anim->table.count = at;
			return error;
		}
	}

	/* The picture as a bitmap of its own; without it the caller has not seen the canvas, which is made again next time. */
	error = img_bitmap_create(out, anim->canvas.width, anim->canvas.height);
	if (error != 0) {
		img_anim_rest(anim);
		return error;
	}
	memcpy(out->pixels, anim->canvas.pixels, (size_t)out->width * (size_t)out->height * sizeof(uint32_t));
	memcpy(changed, box, sizeof(box));

	/* Succeeded: the caller has the picture at the frame. */
	return 0;
}

/* Lets go of the canvas and the copy; the next picture is laid from the start again. */
void
img_anim_rest(
	struct img_anim *anim)
{
	/* The canvas. */
	img_bitmap_release(&anim->canvas);

	/* The copy of a rectangle. */
	free(anim->saved);
	anim->saved = NULL;
	anim->saved_count = 0;

	/* Nothing is laid. */
	anim->position = -1;
}

/* Tells how many bytes of pixels the canvas and the copy hold now. */
size_t
img_anim_held(
	const struct img_anim *anim)
{
	size_t count;

	/* The copy's pixels. */
	count = anim->saved_count;

	/* The canvas's pixels, when there is one. */
	if (anim->canvas.pixels != NULL)
		count += (size_t)anim->canvas.width * (size_t)anim->canvas.height;

	/* The bytes of both. */
	return count * sizeof(uint32_t);
}

/*
 * Adds a frame to a table (a format's reader does this).  Reports 0, ENOSPC
 * when the table has IMG_ANIM_FRAMES_MAX frames, or ENOMEM.
 */
int
img_anim_table_add(
	struct img_anim_table *table,
	const struct img_anim_frame *frame)
{
	struct img_anim_frame *frames;
	int room;

	/* The most frames read. */
	if (table->count >= IMG_ANIM_FRAMES_MAX)
		return ENOSPC;

	/* More room, doubled each time. */
	if (table->count == table->room) {
		room = table->room * 2;
		if (room == 0)
			room = IMG_ANIM_ROOM_FIRST;
		frames = realloc(table->frames, (size_t)room * sizeof(*frames));
		if (frames == NULL)
			return ENOMEM;
		table->frames = frames;
		table->room = room;
	}

	/* The frame after the others. */
	table->frames[table->count] = *frame;
	table->count++;

	/* Succeeded: the table has the frame. */
	return 0;
}

/* The frame to lay the picture of frame index from: the nearest one at or before it that needs nothing below it. */
static int
anim_key(
	const struct img_anim *anim,
	int index)
{
	int at;
	int alone;

	/* Looks back from the frame; the first frame always starts. */
	for (at = index; at > 0; at--) {
		alone = anim_stands_alone(anim, at);
		if (alone)
			break;
	}

	/* The start found. */
	return at;
}

/*
 * Tells whether laying from a frame on a clear canvas gives what laying every
 * frame gives: the frame covers the canvas, every pixel of it replaces what
 * was there, and it does not put back what was there afterwards.
 */
static int
anim_stands_alone(
	const struct img_anim *anim,
	int index)
{
	const struct img_anim_frame *frame;

	/* A frame that leaves part of the canvas shows what was below. */
	frame = &anim->table.frames[index];
	if (frame->x > 0 || frame->y > 0)
		return 0;
	if (frame->width < anim->table.width - frame->x)
		return 0;
	if (frame->height < anim->table.height - frame->y)
		return 0;

	/* A frame that puts back the picture before it needs that picture. */
	if (frame->dispose == IMG_ANIM_RESTORE)
		return 0;

	/* A frame that replaces, or a GIF's with no transparent colour. */
	if (frame->blend == 0)
		return 1;
	if (anim->kind == IMG_GIF && frame->transparent < 0)
		return 1;

	/* A blended frame shows what was below through it. */
	return 0;
}

/* Makes the canvas clear, with nothing laid on it; reports 0, EINVAL for a size no bitmap takes, or ENOMEM. */
static int
anim_clear(
	struct img_anim *anim)
{
	int error;

	/* The copy belongs to the frame laid last, which goes. */
	free(anim->saved);
	anim->saved = NULL;
	anim->saved_count = 0;
	anim->position = -1;

	/* A new canvas is clear already. */
	if (anim->canvas.pixels == NULL) {
		error = img_bitmap_create(&anim->canvas, anim->table.width, anim->table.height);
		if (error != 0)
			return error;
		return 0;
	}

	/* The old one cleared. */
	memset(anim->canvas.pixels, 0, (size_t)anim->canvas.width * (size_t)anim->canvas.height * sizeof(uint32_t));

	/* Succeeded: the canvas is transparent. */
	return 0;
}

/* Lays frame index on the canvas, which holds the frames before it, and grows changed by what it touches. */
static int
anim_step(
	struct img_anim *anim,
	int index,
	int *changed)
{
	const struct img_anim_frame *frame;
	struct img_bitmap piece;
	int box[4];
	int error;

	/* The frame before is disposed of first. */
	if (anim->position >= 0)
		anim_dispose(anim, changed);

	/* What the frame covers is kept when the frame asks for it back. */
	frame = &anim->table.frames[index];
	anim_clip(anim, frame, box);
	if (frame->dispose == IMG_ANIM_RESTORE) {
		error = anim_save(anim, box);
		if (error != 0)
			return error;
	}

	/* The frame's own pixels. */
	error = anim_piece(anim, frame, &piece);
	if (error != 0)
		return error;

	/* Laid on the canvas. */
	anim_draw(anim, frame, &piece, box);
	img_bitmap_release(&piece);
	anim_union(changed, box);
	anim->position = index;

	/* Succeeded: the canvas holds the frames up to this one. */
	return 0;
}

/* Does what the frame laid last says becomes of its rectangle, and grows changed by it. */
static void
anim_dispose(
	struct img_anim *anim,
	int *changed)
{
	const struct img_anim_frame *frame;
	uint32_t *row;
	size_t wide;
	int box[4];
	int y;

	/* A frame that stays needs nothing. */
	frame = &anim->table.frames[anim->position];
	if (frame->dispose == IMG_ANIM_KEEP)
		return;

	/* The frame's rectangle on the canvas; one wholly off it has nothing to change. */
	anim_clip(anim, frame, box);
	if (box[2] <= box[0] || box[3] <= box[1])
		return;
	wide = (size_t)(box[2] - box[0]);

	/* Each row of the rectangle cleared, or given its old pixels back. */
	for (y = box[1]; y < box[3]; y++) {
		row = anim->canvas.pixels + (size_t)y * (size_t)anim->canvas.width + (size_t)box[0];
		if (frame->dispose == IMG_ANIM_CLEAR) {
			memset(row, 0, wide * sizeof(uint32_t));
		} else {
			memcpy(row, anim->saved + (size_t)(y - box[1]) * wide, wide * sizeof(uint32_t));
		}
	}
	anim_union(changed, box);

	/* The copy is used. */
	free(anim->saved);
	anim->saved = NULL;
	anim->saved_count = 0;
}

/* Keeps the canvas's pixels of a rectangle; reports 0 or ENOMEM. */
static int
anim_save(
	struct img_anim *anim,
	const int *box)
{
	const uint32_t *row;
	uint32_t *saved;
	size_t count;
	size_t wide;
	int y;

	/* A rectangle wholly off the canvas keeps nothing. */
	if (box[2] <= box[0] || box[3] <= box[1])
		return 0;

	/* Room for the rectangle. */
	wide = (size_t)(box[2] - box[0]);
	count = wide * (size_t)(box[3] - box[1]);
	saved = malloc(count * sizeof(uint32_t));
	if (saved == NULL)
		return ENOMEM;

	/* Each row of it. */
	for (y = box[1]; y < box[3]; y++) {
		row = anim->canvas.pixels + (size_t)y * (size_t)anim->canvas.width + (size_t)box[0];
		memcpy(saved + (size_t)(y - box[1]) * wide, row, wide * sizeof(uint32_t));
	}
	anim->saved = saved;
	anim->saved_count = count;

	/* Succeeded: the pixels are kept. */
	return 0;
}

/* Decodes a frame's own pixels from a still file of it; reports 0, ENOMEM, or EINVAL for a frame that gives no whole picture of its size. */
static int
anim_piece(
	const struct img_anim *anim,
	const struct img_anim_frame *frame,
	struct img_bitmap *piece)
{
	unsigned char *still;
	size_t still_length;
	int error;

	/* The frame as a still file, made by its format. */
	still = NULL;
	still_length = 0;
	switch (anim->kind) {
	case IMG_GIF:
		error = img_anim_still_gif(anim->bytes, anim->length, frame, &still, &still_length);
		break;
	case IMG_PNG:
		error = img_anim_still_png(anim->bytes, anim->length, frame, &still, &still_length);
		break;
	case IMG_WEBP:
		error = img_anim_still_webp(anim->bytes, anim->length, frame, &still, &still_length);
		break;
	default:
		error = EINVAL;
		break;
	}
	if (error != 0)
		return error;

	/* Decoded as any still picture is. */
	error = img_decode(still, still_length, piece);
	free(still);
	if (error != 0)
		return error;

	/* A picture of another size, or only part of one, is not the frame. */
	if (piece->width != frame->width ||
	    piece->height != frame->height ||
	    piece->partial != 0) {
		img_bitmap_release(piece);
		return EINVAL;
	}

	/* Succeeded: the caller releases the frame's pixels. */
	return 0;
}

/* Puts a frame's pixels on the canvas within its clipped rectangle, replacing or blended over what is there. */
static void
anim_draw(
	struct img_anim *anim,
	const struct img_anim_frame *frame,
	const struct img_bitmap *piece,
	const int *box)
{
	const uint32_t *source;
	uint32_t *target;
	uint32_t alpha;
	int x;
	int y;

	/* Each pixel of the rectangle on the canvas. */
	for (y = box[1]; y < box[3]; y++) {
		source = piece->pixels + (size_t)(y - frame->y) * (size_t)piece->width;
		target = anim->canvas.pixels + (size_t)y * (size_t)anim->canvas.width;
		for (x = box[0]; x < box[2]; x++) {
			alpha = source[x - frame->x] >> 24;
			if (frame->blend == 0 || alpha == 255U) {
				target[x] = source[x - frame->x];
			} else if (alpha != 0U) {
				target[x] = anim_over(source[x - frame->x], target[x]);
			}
		}
	}
}

/* A partly transparent pixel over another, both with straight alpha. */
static uint32_t
anim_over(
	uint32_t source,
	uint32_t under)
{
	uint32_t source_alpha;
	uint32_t under_alpha;
	uint32_t alpha;
	uint32_t divisor;
	uint32_t source_part;
	uint32_t under_part;
	uint32_t channel;
	uint32_t result;
	int shift;

	/* The alpha of both together; none is a clear pixel. */
	source_alpha = source >> 24;
	under_alpha = under >> 24;
	alpha = source_alpha + (under_alpha * (255U - source_alpha) + 127U) / 255U;
	if (alpha == 0U)
		return 0;

	/* Each colour weighted by how much of it shows; the rounded alpha can put one just past 255. */
	divisor = alpha * 255U;
	result = alpha << 24;
	for (shift = 0; shift <= 16; shift += 8) {
		source_part = ((source >> shift) & 0xffU) * source_alpha * 255U;
		under_part = ((under >> shift) & 0xffU) * under_alpha * (255U - source_alpha);
		channel = (source_part + under_part + divisor / 2U) / divisor;
		if (channel > 255U)
			channel = 255U;
		result |= channel << shift;
	}

	/* The pixel shown. */
	return result;
}

/* The part of a frame's rectangle on the canvas, as left, top, right and bottom (right <= left or bottom <= top: none). */
static void
anim_clip(
	const struct img_anim *anim,
	const struct img_anim_frame *frame,
	int *box)
{
	/* The frame's place and reach. */
	box[0] = frame->x;
	box[1] = frame->y;
	box[2] = frame->x + frame->width;
	box[3] = frame->y + frame->height;

	/* Cut at the canvas's right and bottom edges (a place is never negative). */
	if (box[2] > anim->canvas.width)
		box[2] = anim->canvas.width;
	if (box[3] > anim->canvas.height)
		box[3] = anim->canvas.height;
}

/* Grows a rectangle to hold another; an empty one adds nothing. */
static void
anim_union(
	int *changed,
	const int *box)
{
	/* Nothing to add. */
	if (box[2] <= box[0] || box[3] <= box[1])
		return;

	/* The first rectangle is taken as it is. */
	if (changed[2] <= changed[0] || changed[3] <= changed[1]) {
		memcpy(changed, box, 4U * sizeof(int));
		return;
	}

	/* The rectangle around both. */
	if (box[0] < changed[0])
		changed[0] = box[0];
	if (box[1] < changed[1])
		changed[1] = box[1];
	if (box[2] > changed[2])
		changed[2] = box[2];
	if (box[3] > changed[3])
		changed[3] = box[3];
}
