/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VP9 picture as the GPU drivers share it (see vp9-picture.h).
 *
 * The wire is libvulkan's: every value is one 32-bit word, signed values
 * sign-extended; an array of fixed length has no count; a pointer is a
 * 64-bit presence word and, if it is not zero, what it points to.
 */

#include "../i915/vk/vk-codec.h"
#include "vp9-picture.h"

#include <uapi/errno.h>

#include <stddef.h>
#include <stdint.h>

/* The bits of the picture information's own flags word that are kept. */
#define VP9_PICTURE_FLAG_BITS		0xffU

/* The frame types of the picture information. */
#define VP9_FRAME_KEY			0U
#define VP9_FRAME_NOT_KEY		1U

/* The greatest value a probability, which is eight bits, may have; also the one that means "not split". */
#define VP9_PROBABILITY_MAX		255U

static int read_std(struct i915_wire_reader *reader, struct drv_gpu_vp9_picture *picture);
static void read_color(struct i915_wire_reader *reader, struct drv_gpu_vp9_picture *picture);
static void read_filter(struct i915_wire_reader *reader, struct drv_gpu_vp9_picture *picture);
static int read_segments(struct i915_wire_reader *reader, struct drv_gpu_vp9_picture *picture);
static void drop_unused_segments(struct drv_gpu_vp9_picture *picture);
static int read_probability(struct i915_wire_reader *reader, uint8_t *probability);

/*
 * Reads the picture information's own fields from the wire.
 */
int
drv_gpu_vp9_picture_read(
	struct i915_wire_reader *reader,
	struct drv_gpu_vp9_picture *picture)
{
	uint64_t present;
	unsigned reference;
	int error;

	/* Starts from nothing, so that what is not on the wire reads as zero. */
	kern_memset(picture, 0, sizeof(*picture));

	/* A decode without the standard picture information cannot be read. */
	present = drv_i915_wire_read_u64(reader);
	if (present == 0U)
		return EBADMSG;

	/* Reads the standard picture information. */
	error = read_std(reader, picture);
	if (error != 0)
		return error;

	/* Reads the DPB slot of each reference. */
	for (reference = 0U; reference < DRV_GPU_VP9_REFERENCES; reference++)
		picture->reference[reference].slot = (int32_t)drv_i915_wire_read_u32(reader);

	/* Reads where the two headers and the tiles start in the bitstream range. */
	picture->header_offset = drv_i915_wire_read_u32(reader);
	picture->compressed_offset = drv_i915_wire_read_u32(reader);
	picture->tiles_offset = drv_i915_wire_read_u32(reader);

	/* A wire that ran out has given zeros since; none of it is used. */
	if (reader->error != 0)
		return EBADMSG;

	/* Succeeded: every field the wire carries is in the picture. */
	return 0;
}

/* Reads the standard picture information: its words, then the three records it points to. */
static int
read_std(
	struct i915_wire_reader *reader,
	struct drv_gpu_vp9_picture *picture)
{
	uint32_t flags;
	uint32_t frame_type;
	int error;

	/* The one-bit values, in their declared order. */
	flags = drv_i915_wire_read_u32(reader);
	picture->flags = flags & VP9_PICTURE_FLAG_BITS;

	/* The profile and the type of the frame. */
	picture->profile = drv_i915_wire_read_u32(reader);
	frame_type = drv_i915_wire_read_u32(reader);
	if (frame_type != VP9_FRAME_KEY && frame_type != VP9_FRAME_NOT_KEY)
		return EBADMSG;
	if (frame_type == VP9_FRAME_KEY)
		picture->flags |= DRV_GPU_VP9_KEY;

	/* The frame context, the references the picture refreshes and the filter. */
	picture->context = drv_i915_wire_read_u32(reader);
	picture->reset_context = drv_i915_wire_read_u32(reader);
	picture->refresh = drv_i915_wire_read_u32(reader);
	picture->sign_bias = drv_i915_wire_read_u32(reader);
	picture->filter = drv_i915_wire_read_u32(reader);

	/* The quantizer and its three offsets. */
	picture->quantizer = drv_i915_wire_read_u32(reader);
	picture->delta_y_dc = (int32_t)drv_i915_wire_read_u32(reader);
	picture->delta_uv_dc = (int32_t)drv_i915_wire_read_u32(reader);
	picture->delta_uv_ac = (int32_t)drv_i915_wire_read_u32(reader);

	/* The tiles. */
	picture->tile_columns_log2 = drv_i915_wire_read_u32(reader);
	picture->tile_rows_log2 = drv_i915_wire_read_u32(reader);

	/* The colour format, the loop filter and the segments. */
	read_color(reader, picture);
	read_filter(reader, picture);
	error = read_segments(reader, picture);
	if (error != 0)
		return error;

	/* A picture without segmentation keeps nothing of a segment record. */
	if ((picture->flags & DRV_GPU_VP9_SEGMENTATION) == 0U)
		drop_unused_segments(picture);

	/* Succeeded: the standard picture information is read. */
	return 0;
}

/* Reads the colour record, if the picture carries one. */
static void
read_color(
	struct i915_wire_reader *reader,
	struct drv_gpu_vp9_picture *picture)
{
	uint64_t present;

	/* A picture without the record is left without the flag. */
	present = drv_i915_wire_read_u64(reader);
	if (present == 0U)
		return;
	picture->flags |= DRV_GPU_VP9_HAS_COLOR;

	/* The range of the samples is not the decoder's. */
	(void)drv_i915_wire_read_u32(reader);

	/* The depth and the chroma subsampling. */
	picture->bit_depth = drv_i915_wire_read_u32(reader);
	picture->subsampling_x = drv_i915_wire_read_u32(reader);
	picture->subsampling_y = drv_i915_wire_read_u32(reader);

	/* Nor is the colour space. */
	(void)drv_i915_wire_read_u32(reader);
}

/* Reads the loop filter record, if the picture carries one. */
static void
read_filter(
	struct i915_wire_reader *reader,
	struct drv_gpu_vp9_picture *picture)
{
	uint64_t present;
	uint32_t flags;
	unsigned index;

	/* A picture without the record is left without the flag. */
	present = drv_i915_wire_read_u64(reader);
	if (present == 0U)
		return;
	picture->flags |= DRV_GPU_VP9_HAS_FILTER;

	/* Whether the deltas are in use and whether this frame changes them. */
	flags = drv_i915_wire_read_u32(reader);
	if ((flags & 1U) != 0U)
		picture->flags |= DRV_GPU_VP9_FILTER_DELTA;
	if ((flags & 2U) != 0U)
		picture->flags |= DRV_GPU_VP9_FILTER_DELTA_UPDATE;

	/* The frame's level and sharpness. */
	picture->loop_level = drv_i915_wire_read_u32(reader);
	picture->loop_sharpness = drv_i915_wire_read_u32(reader);

	/* Which reference deltas changed is not needed: all the current values follow. */
	(void)drv_i915_wire_read_u32(reader);
	for (index = 0U; index < 4U; index++)
		picture->loop_reference[index] = (int32_t)drv_i915_wire_read_u32(reader);

	/* The same for the mode deltas. */
	(void)drv_i915_wire_read_u32(reader);
	for (index = 0U; index < 2U; index++)
		picture->loop_mode[index] = (int32_t)drv_i915_wire_read_u32(reader);
}

/* Reads the segment record, if the picture carries one. */
static int
read_segments(
	struct i915_wire_reader *reader,
	struct drv_gpu_vp9_picture *picture)
{
	uint64_t present;
	uint32_t flags;
	uint32_t bit;
	int32_t value;
	unsigned segment;
	unsigned feature;
	unsigned index;
	int error;

	/* A picture without the record is left without the flag. */
	present = drv_i915_wire_read_u64(reader);
	if (present == 0U)
		return 0;
	picture->flags |= DRV_GPU_VP9_HAS_SEGMENTS;

	/* What this frame updates, and whether the values replace the frame's or add to them. */
	flags = drv_i915_wire_read_u32(reader);
	if ((flags & 1U) != 0U)
		picture->flags |= DRV_GPU_VP9_SEGMENT_MAP;
	if ((flags & 2U) != 0U)
		picture->flags |= DRV_GPU_VP9_SEGMENT_TEMPORAL;
	if ((flags & 4U) != 0U)
		picture->flags |= DRV_GPU_VP9_SEGMENT_DATA;
	if ((flags & 8U) != 0U)
		picture->flags |= DRV_GPU_VP9_SEGMENT_ABSOLUTE;

	/* The probabilities that the segment map is coded with. */
	for (index = 0U; index < 7U; index++) {
		error = read_probability(reader, &picture->tree_probability[index]);
		if (error != 0)
			return error;
	}

	/* The probabilities that the map's prediction is coded with. */
	for (index = 0U; index < 3U; index++) {
		error = read_probability(reader, &picture->prediction_probability[index]);
		if (error != 0)
			return error;
	}

	/* Which features each segment has. */
	for (segment = 0U; segment < DRV_GPU_VP9_SEGMENTS; segment++)
		picture->segment_enabled[segment] = drv_i915_wire_read_u32(reader);

	/* The values of the features; a feature that is off keeps zero. */
	for (segment = 0U; segment < DRV_GPU_VP9_SEGMENTS; segment++) {
		for (feature = 0U; feature < DRV_GPU_VP9_FEATURES; feature++) {
			value = (int32_t)drv_i915_wire_read_u32(reader);
			bit = picture->segment_enabled[segment] & (1U << feature);
			if (bit != 0U)
				picture->segment_value[segment][feature] = value;
		}
	}

	/* Succeeded: the segment record is read. */
	return 0;
}

/* Removes what a segment record gave a picture that does not use segmentation. */
static void
drop_unused_segments(
	struct drv_gpu_vp9_picture *picture)
{
	/* Takes the record and its one-bit values off the flags. */
	picture->flags &= ~(DRV_GPU_VP9_HAS_SEGMENTS |
			    DRV_GPU_VP9_SEGMENT_MAP |
			    DRV_GPU_VP9_SEGMENT_TEMPORAL |
			    DRV_GPU_VP9_SEGMENT_DATA |
			    DRV_GPU_VP9_SEGMENT_ABSOLUTE);

	/* No segment has a feature. */
	kern_memset(picture->segment_enabled, 0, sizeof(picture->segment_enabled));
	kern_memset(picture->segment_value, 0, sizeof(picture->segment_value));

	/* The probabilities of a map that is not coded. */
	kern_memset(picture->tree_probability, VP9_PROBABILITY_MAX, sizeof(picture->tree_probability));
	kern_memset(picture->prediction_probability, VP9_PROBABILITY_MAX, sizeof(picture->prediction_probability));
}

/* Reads one probability, refusing a value that does not fit in eight bits. */
static int
read_probability(
	struct i915_wire_reader *reader,
	uint8_t *probability)
{
	uint32_t word;

	/* libvulkan writes these from eight-bit fields, so a larger word is a broken wire. */
	word = drv_i915_wire_read_u32(reader);
	if (word > VP9_PROBABILITY_MAX)
		return EBADMSG;
	*probability = (uint8_t)word;

	/* Succeeded: the probability is read. */
	return 0;
}
