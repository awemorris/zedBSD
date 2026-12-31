/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The eight reference slots of a VP9 stream and the values it carries from
 * one frame to the next (see vp9-header.h).
 */

#include "vp9-header.h"

#include <errno.h>
#include <string.h>

/* A reference may be at most twice as large as the frame and at most 16 times smaller. */
#define VP9_SCALE_DOWN_MAX	2U
#define VP9_SCALE_UP_MAX	16U

/* Static function declarations. */
static void vp9_replace_slots(struct media_vp9_stream *stream, const struct media_vp9_frame *frame, uint32_t picture, uint32_t *released, unsigned *released_count);
static void vp9_keep_values(struct media_vp9_stream *stream, const struct media_vp9_frame *frame);

/*
 * Forgets the slots and every value carried between frames.
 */
void
media_vp9_stream_reset(
	struct media_vp9_stream *stream)
{
	/* Every slot and carried value starts at 0. */
	memset(stream, 0, sizeof(*stream));
}

/*
 * Reports whether every slot an inter frame names holds a picture.
 */
int
media_vp9_references_present(
	const struct media_vp9_stream *stream,
	const struct media_vp9_frame *frame)
{
	unsigned i;

	/* Looks at each of the three slots. */
	for (i = 0U; i < MEDIA_VP9_REFERENCES; i++) {
		if (stream->slots[frame->reference[i]].present == 0)
			return ENOENT;
	}

	/* Succeeded: every reference is there. */
	return 0;
}

/*
 * Checks an inter frame's references against its size and format.
 *
 * Procedure referenced: VP9 Bitstream & Decoding Process Specification
 * v0.6, sections 7.2 (ref_frame_idx) and 7.2.5.
 */
int
media_vp9_references_check(
	const struct media_vp9_stream *stream,
	const struct media_vp9_frame *frame)
{
	const struct media_vp9_slot *slot;
	unsigned scaled;
	unsigned i;

	/* Every reference has the frame's format, and at least one a size it can scale from. */
	scaled = 0U;
	for (i = 0U; i < MEDIA_VP9_REFERENCES; i++) {
		slot = &stream->slots[frame->reference[i]];
		if (slot->bit_depth != frame->bit_depth ||
		    slot->subsampling_x != frame->subsampling_x ||
		    slot->subsampling_y != frame->subsampling_y)
			return ENOENT;

		/* Counts a reference within the scaling range. */
		if (VP9_SCALE_DOWN_MAX * frame->width >= slot->width &&
		    VP9_SCALE_DOWN_MAX * frame->height >= slot->height &&
		    frame->width <= VP9_SCALE_UP_MAX * slot->width &&
		    frame->height <= VP9_SCALE_UP_MAX * slot->height)
			scaled++;
	}

	/* No reference can be scaled from. */
	if (scaled == 0U)
		return ENOENT;

	/* Succeeded: the references fit. */
	return 0;
}

/*
 * Takes a decoded frame into the stream: its picture goes into the slots it
 * refreshes, and its values are those the next frame starts from.
 */
void
media_vp9_stream_advance(
	struct media_vp9_stream *stream,
	const struct media_vp9_frame *frame,
	uint32_t picture,
	uint32_t *released,
	unsigned *released_count)
{
	*released_count = 0U;

	/* A frame that only shows a slot changes nothing. */
	if (frame->show_existing != 0)
		return;

	/* Puts the picture in its slots, then keeps the frame's values. */
	vp9_replace_slots(stream, frame, picture, released, released_count);
	vp9_keep_values(stream, frame);
}

/*
 * Puts the picture in the slots the frame refreshes and lists the pictures
 * that lost their last slot.
 *
 * Procedure referenced: VP9 Bitstream & Decoding Process Specification
 * v0.6, section 8.10.
 */
static void
vp9_replace_slots(
	struct media_vp9_stream *stream,
	const struct media_vp9_frame *frame,
	uint32_t picture,
	uint32_t *released,
	unsigned *released_count)
{
	struct media_vp9_slot *slot;
	uint32_t replaced[MEDIA_VP9_SLOTS];
	unsigned replaced_count;
	unsigned i;
	unsigned j;
	int named;

	/* Puts the picture in, remembering what each slot held. */
	replaced_count = 0U;
	for (i = 0U; i < MEDIA_VP9_SLOTS; i++) {
		if ((frame->refresh & (1U << i)) == 0U)
			continue;

		/* Lists the picture the slot held. */
		slot = &stream->slots[i];
		if (slot->present != 0) {
			replaced[replaced_count] = slot->picture;
			replaced_count++;
		}

		/* The slot now holds the frame's picture, size and format. */
		slot->present = 1;
		slot->picture = picture;
		slot->width = frame->width;
		slot->height = frame->height;
		slot->bit_depth = frame->bit_depth;
		slot->subsampling_x = frame->subsampling_x;
		slot->subsampling_y = frame->subsampling_y;
	}

	/* A replaced picture that no slot names, and was not listed yet, is released. */
	for (i = 0U; i < replaced_count; i++) {
		named = 0;
		for (j = 0U; j < MEDIA_VP9_SLOTS; j++) {
			if (stream->slots[j].present != 0 && stream->slots[j].picture == replaced[i])
				named = 1;
		}

		/* A picture listed already is not listed again. */
		for (j = 0U; j < *released_count; j++) {
			if (released[j] == replaced[i])
				named = 1;
		}

		/* Releases a picture that no slot names. */
		if (named == 0) {
			released[*released_count] = replaced[i];
			(*released_count)++;
		}
	}
}

/* Keeps the loop filter deltas, the segmentation, the format and the size for the next frame. */
static void
vp9_keep_values(
	struct media_vp9_stream *stream,
	const struct media_vp9_frame *frame)
{
	/* Keeps the loop filter deltas as the frame leaves them. */
	memcpy(stream->loop_reference, frame->loop_reference, sizeof(stream->loop_reference));
	memcpy(stream->loop_mode, frame->loop_mode, sizeof(stream->loop_mode));

	/* An independent frame drops the earlier segmentation values. */
	if (frame->independent != 0) {
		stream->segment_absolute = 0;
		memset(stream->segment_enabled, 0, sizeof(stream->segment_enabled));
		memset(stream->segment_value, 0, sizeof(stream->segment_value));
	}

	/* A frame with segmentation has the values as they now stand. */
	if (frame->segmentation != 0) {
		stream->segment_absolute = frame->segment_absolute;
		memcpy(stream->segment_enabled, frame->segment_enabled, sizeof(stream->segment_enabled));
		memcpy(stream->segment_value, frame->segment_value, sizeof(stream->segment_value));
	}

	/* A key or intra-only frame sets the format of the inter frames after it. */
	if (frame->key != 0 || frame->intra_only != 0) {
		stream->bit_depth = frame->bit_depth;
		stream->subsampling_x = frame->subsampling_x;
		stream->subsampling_y = frame->subsampling_y;
		stream->color_space = frame->color_space;
		stream->full_range = frame->full_range;
	}

	/* The next frame may look at this one's size and whether it was shown. */
	stream->has_previous = 1;
	stream->previous_width = frame->width;
	stream->previous_height = frame->height;
	stream->previous_show = frame->show;
}
