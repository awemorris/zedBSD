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

/* The one profile and sample depth decoded: 8-bit 4:2:0. */
#define VP9_PROFILE			0U
#define VP9_BIT_DEPTH			8U

/* The greatest values of the header's numbers. */
#define VP9_CONTEXT_MAX			3U
#define VP9_REFRESH_ALL			0xffU
#define VP9_FILTER_MAX			4U
#define VP9_QUANTIZER_MAX		255
#define VP9_DELTA_MAX			15
#define VP9_LEVEL_MAX			63
#define VP9_SHARPNESS_MAX		7U
#define VP9_LOOP_DELTA_MAX		63
#define VP9_SIGN_BIAS_BITS		0xfU
#define VP9_REFERENCE_NAME_MAX		3

/* A tile is at most this many superblocks of 64 samples wide, and at least this many. */
#define VP9_TILE_WIDTH_MAX		64U
#define VP9_TILE_WIDTH_MIN		4U

/* The samples of a superblock's side, and the greatest log2 of the tile rows. */
#define VP9_SUPERBLOCK			64U
#define VP9_TILE_ROWS_LOG2_MAX		2U

/* The most bytes the decoders' fields hold for the two headers. */
#define VP9_HEADER_BYTES_MAX		255U
#define VP9_COMPRESSED_BYTES_MAX	65535U

/* A reference is at most this many times the frame's side, and at least one of this many of it. */
#define VP9_SCALE_DOWN_MAX		2U
#define VP9_SCALE_UP_MAX		16U

/* The fraction bits of a scale factor. */
#define VP9_SCALE_SHIFT			14U

static int read_std(struct i915_wire_reader *reader, struct drv_gpu_vp9_picture *picture);
static void read_color(struct i915_wire_reader *reader, struct drv_gpu_vp9_picture *picture);
static void read_filter(struct i915_wire_reader *reader, struct drv_gpu_vp9_picture *picture);
static int read_segments(struct i915_wire_reader *reader, struct drv_gpu_vp9_picture *picture);
static void drop_unused_segments(struct drv_gpu_vp9_picture *picture);
static int read_probability(struct i915_wire_reader *reader, uint8_t *probability);
static const char *check_records(const struct drv_gpu_vp9_picture *picture);
static const char *check_size(const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_limits *limits);
static const char *check_tiles(const struct drv_gpu_vp9_picture *picture);
static const char *check_values(const struct drv_gpu_vp9_picture *picture);
static const char *check_segments(const struct drv_gpu_vp9_picture *picture);
static const char *check_frame(const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_limits *limits);
static const char *check_references(const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_limits *limits, const struct drv_gpu_vp9_slot *slots, uint32_t *usable);
static const char *check_offsets(const struct drv_gpu_vp9_picture *picture);
static void replace_references(struct drv_gpu_vp9_picture *picture, uint32_t usable);
static void clear_intra_references(struct drv_gpu_vp9_picture *picture);
static int32_t clamp(int32_t value, int32_t high);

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

/*
 * Checks a filled picture against the session and its DPB slots, and
 * corrects the two values a correct stream may leave unfit for a decoder.
 */
const char *
drv_gpu_vp9_picture_check(
	struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_limits *limits,
	const struct drv_gpu_vp9_slot *slots)
{
	const char *reason;
	uint32_t usable;
	uint32_t intra;

	/* The slot count comes first: everything below indexes the slots by it. */
	if (limits->slots == 0U || limits->slots > DRV_GPU_VP9_SLOTS)
		return "VP9 session slot count out of range";

	/* The format, and the records the picture must carry. */
	reason = check_records(picture);
	if (reason != NULL)
		return reason;

	/* The frame's size. */
	reason = check_size(picture, limits);
	if (reason != NULL)
		return reason;

	/* The tiles. */
	reason = check_tiles(picture);
	if (reason != NULL)
		return reason;

	/* The header's numbers. */
	reason = check_values(picture);
	if (reason != NULL)
		return reason;

	/* The segment features. */
	reason = check_segments(picture);
	if (reason != NULL)
		return reason;

	/* The output slot and the frame type. */
	reason = check_frame(picture, limits);
	if (reason != NULL)
		return reason;

	/* The references of an inter picture; an intra picture names none. */
	usable = 0U;
	intra = picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY);
	if (intra == 0U) {
		reason = check_references(picture, limits, slots, &usable);
		if (reason != NULL)
			return reason;
	}

	/* The bitstream range. */
	reason = check_offsets(picture);
	if (reason != NULL)
		return reason;

	/* Only an accepted picture is changed: its unscalable references, or an intra picture's segment references. */
	if (intra == 0U) {
		replace_references(picture, usable);
	} else {
		clear_intra_references(picture);
	}

	/* Succeeded: the decoder may run this picture. */
	return NULL;
}

/*
 * Records the decoded picture in its slot.
 */
void
drv_gpu_vp9_slots_done(
	struct drv_gpu_vp9_slot *slots,
	const struct drv_gpu_vp9_picture *picture)
{
	struct drv_gpu_vp9_slot *slot;

	slot = &slots[picture->setup];

	/* A picture that refreshes no reference name leaves nothing to predict from. */
	if (picture->refresh == 0U) {
		slot->valid = 0U;
		slot->width = 0U;
		slot->height = 0U;
		return;
	}

	/* Publishes the picture, with the size it was decoded at. */
	slot->valid = 1U;
	slot->width = picture->width;
	slot->height = picture->height;
}

/*
 * Computes the quantizer index of one segment.
 */
uint32_t
drv_gpu_vp9_segment_quantizer(
	const struct drv_gpu_vp9_picture *picture,
	unsigned segment)
{
	uint32_t enabled;
	int32_t index;

	/* A segment without the feature takes the frame's quantizer. */
	enabled = picture->segment_enabled[segment] & (1U << DRV_GPU_VP9_FEATURE_QUANTIZER);
	if (enabled == 0U)
		return picture->quantizer;

	/* The segment's value replaces the frame's quantizer or is added to it. */
	index = picture->segment_value[segment][DRV_GPU_VP9_FEATURE_QUANTIZER];
	if ((picture->flags & DRV_GPU_VP9_SEGMENT_ABSOLUTE) == 0U)
		index += (int32_t)picture->quantizer;

	/* Reports the index kept inside the tables. */
	index = clamp(index, VP9_QUANTIZER_MAX);
	return (uint32_t)index;
}

/*
 * Computes the loop filter level of a segment, a reference and a mode.
 */
uint32_t
drv_gpu_vp9_loop_level(
	const struct drv_gpu_vp9_picture *picture,
	unsigned segment,
	unsigned reference,
	unsigned mode)
{
	uint32_t enabled;
	int32_t level;
	int32_t value;
	int32_t multiplier;

	/*
	 * Procedure referenced: VP9 Bitstream & Decoding Process Specification
	 * v0.6, section 8.8.1 (loop filter frame initialisation).  The steps
	 * below are the level of one segment, reference and mode.
	 */

	/* A frame level of zero turns the filter off whatever the segment says. */
	if (picture->loop_level == 0U)
		return 0U;

	level = (int32_t)picture->loop_level;

	/* The segment's value replaces the level or is added to it. */
	enabled = picture->segment_enabled[segment] & (1U << DRV_GPU_VP9_FEATURE_FILTER);
	if (enabled != 0U) {
		value = picture->segment_value[segment][DRV_GPU_VP9_FEATURE_FILTER];
		if ((picture->flags & DRV_GPU_VP9_SEGMENT_ABSOLUTE) != 0U) {
			level = value;
		} else {
			level += value;
		}

		level = clamp(level, VP9_LEVEL_MAX);
	}

	/* Without deltas every reference and mode has the segment's level. */
	if ((picture->flags & DRV_GPU_VP9_FILTER_DELTA) == 0U)
		return (uint32_t)level;

	/* The deltas are scaled by the frame's level, not by the segment's. */
	multiplier = 1 << (picture->loop_level >> 5);
	level += picture->loop_reference[reference] * multiplier;

	/* An inter block also takes its mode's delta. */
	if (reference != 0U)
		level += picture->loop_mode[mode] * multiplier;

	/* Reports the level kept inside the filter's range. */
	level = clamp(level, VP9_LEVEL_MAX);
	return (uint32_t)level;
}

/*
 * Computes the scale factor from a frame's side to its reference's.
 */
uint32_t
drv_gpu_vp9_scale(
	uint32_t reference_side,
	uint32_t side)
{
	/* A side of zero is refused by the check; it is given no factor. */
	if (side == 0U)
		return 0U;

	/* Reports the factor; a checked reference is small enough for the shift. */
	return (reference_side << VP9_SCALE_SHIFT) / side;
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

/* Refuses a format or a picture without the records it needs. */
static const char *
check_records(
	const struct drv_gpu_vp9_picture *picture)
{
	/* The format is in the colour record. */
	if ((picture->flags & DRV_GPU_VP9_HAS_COLOR) == 0U)
		return "VP9 picture without colour information";

	/* Only 8-bit 4:2:0 is decoded. */
	if (picture->profile != VP9_PROFILE)
		return "VP9 profile not 0";
	if (picture->bit_depth != VP9_BIT_DEPTH)
		return "VP9 bit depth not 8";
	if (picture->subsampling_x != 1U || picture->subsampling_y != 1U)
		return "VP9 chroma format not 4:2:0";

	/* The loop filter is in every frame's header. */
	if ((picture->flags & DRV_GPU_VP9_HAS_FILTER) == 0U)
		return "VP9 picture without loop filter information";

	/* A frame that segments needs the segments. */
	if ((picture->flags & DRV_GPU_VP9_SEGMENTATION) != 0U && (picture->flags & DRV_GPU_VP9_HAS_SEGMENTS) == 0U)
		return "VP9 segmentation without segment information";

	/* Succeeded: the format is one that is decoded. */
	return NULL;
}

/* Refuses a frame that is too small, or larger than the session or the output image. */
static const char *
check_size(
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_limits *limits)
{
	/* The smallest frame the decoder takes. */
	if (picture->width < limits->min_width || picture->height < limits->min_height)
		return "VP9 picture smaller than the decoder takes";

	/* The session's memory was made for its own greatest extent. */
	if (picture->width > limits->session_width || picture->height > limits->session_height)
		return "VP9 picture larger than the session";

	/* The output image is written up to the frame's size. */
	if (picture->width > picture->image_width || picture->height > picture->image_height)
		return "VP9 picture larger than the output image";

	/* Succeeded: the frame fits. */
	return NULL;
}

/* Refuses a tile count outside what the frame's width allows. */
static const char *
check_tiles(
	const struct drv_gpu_vp9_picture *picture)
{
	uint32_t superblocks;
	uint32_t least;
	uint32_t most;

	/*
	 * Procedure referenced: VP9 Bitstream & Decoding Process Specification
	 * v0.6, section 6.2.14 (tile info).  The bounds of the tile columns'
	 * log2 follow from the frame's width in superblocks.
	 */

	/* The frame's width in superblocks, rounded up. */
	superblocks = picture->width / VP9_SUPERBLOCK;
	if (picture->width % VP9_SUPERBLOCK != 0U)
		superblocks++;

	/* The fewest columns keep every tile within the greatest tile width. */
	least = 0U;
	while ((VP9_TILE_WIDTH_MAX << least) < superblocks)
		least++;

	/* The most columns keep every tile at least the smallest tile width. */
	most = 0U;
	while ((superblocks >> (most + 1U)) >= VP9_TILE_WIDTH_MIN)
		most++;

	/* The columns and the rows the header names. */
	if (picture->tile_columns_log2 < least || picture->tile_columns_log2 > most)
		return "VP9 tile columns out of range";
	if (picture->tile_rows_log2 > VP9_TILE_ROWS_LOG2_MAX)
		return "VP9 tile rows out of range";

	/* Succeeded: the tiles are within the frame. */
	return NULL;
}

/* Refuses a header number outside its range. */
static const char *
check_values(
	const struct drv_gpu_vp9_picture *picture)
{
	unsigned index;

	/* The frame context numbers. */
	if (picture->context > VP9_CONTEXT_MAX || picture->reset_context > VP9_CONTEXT_MAX)
		return "VP9 frame context out of range";

	/* A bit for each of the eight reference names, and the sign bias of four names. */
	if (picture->refresh > VP9_REFRESH_ALL)
		return "VP9 refresh flags out of range";
	if ((picture->sign_bias & ~VP9_SIGN_BIAS_BITS) != 0U)
		return "VP9 sign bias out of range";

	/* The interpolation filter and the quantizer. */
	if (picture->filter > VP9_FILTER_MAX)
		return "VP9 interpolation filter out of range";
	if (picture->quantizer > (uint32_t)VP9_QUANTIZER_MAX)
		return "VP9 quantizer out of range";

	/* The three quantizer offsets. */
	if (picture->delta_y_dc < -VP9_DELTA_MAX || picture->delta_y_dc > VP9_DELTA_MAX)
		return "VP9 quantizer offset out of range";
	if (picture->delta_uv_dc < -VP9_DELTA_MAX || picture->delta_uv_dc > VP9_DELTA_MAX)
		return "VP9 quantizer offset out of range";
	if (picture->delta_uv_ac < -VP9_DELTA_MAX || picture->delta_uv_ac > VP9_DELTA_MAX)
		return "VP9 quantizer offset out of range";

	/* The loop filter. */
	if (picture->loop_level > (uint32_t)VP9_LEVEL_MAX)
		return "VP9 loop filter level out of range";
	if (picture->loop_sharpness > VP9_SHARPNESS_MAX)
		return "VP9 loop filter sharpness out of range";

	/* The deltas of the four references. */
	for (index = 0U; index < 4U; index++) {
		if (picture->loop_reference[index] < -VP9_LOOP_DELTA_MAX || picture->loop_reference[index] > VP9_LOOP_DELTA_MAX)
			return "VP9 loop filter delta out of range";
	}

	/* The deltas of the two modes. */
	for (index = 0U; index < 2U; index++) {
		if (picture->loop_mode[index] < -VP9_LOOP_DELTA_MAX || picture->loop_mode[index] > VP9_LOOP_DELTA_MAX)
			return "VP9 loop filter delta out of range";
	}

	/* Succeeded: every number is one the header can hold. */
	return NULL;
}

/* Refuses a segment feature outside the four, or a value outside its range. */
static const char *
check_segments(
	const struct drv_gpu_vp9_picture *picture)
{
	uint32_t enabled;
	uint32_t absolute;
	int32_t value;
	unsigned segment;

	absolute = picture->flags & DRV_GPU_VP9_SEGMENT_ABSOLUTE;

	/* Looks at the features each segment has on. */
	for (segment = 0U; segment < DRV_GPU_VP9_SEGMENTS; segment++) {
		enabled = picture->segment_enabled[segment];
		if ((enabled >> DRV_GPU_VP9_FEATURES) != 0U)
			return "VP9 segment feature out of range";

		/* A quantizer value: a replacement must not be negative. */
		if ((enabled & (1U << DRV_GPU_VP9_FEATURE_QUANTIZER)) != 0U) {
			value = picture->segment_value[segment][DRV_GPU_VP9_FEATURE_QUANTIZER];
			if (value < -VP9_QUANTIZER_MAX || value > VP9_QUANTIZER_MAX)
				return "VP9 segment quantizer out of range";
			if (absolute != 0U && value < 0)
				return "VP9 segment quantizer out of range";
		}

		/* A filter level value: likewise. */
		if ((enabled & (1U << DRV_GPU_VP9_FEATURE_FILTER)) != 0U) {
			value = picture->segment_value[segment][DRV_GPU_VP9_FEATURE_FILTER];
			if (value < -VP9_LEVEL_MAX || value > VP9_LEVEL_MAX)
				return "VP9 segment loop filter out of range";
			if (absolute != 0U && value < 0)
				return "VP9 segment loop filter out of range";
		}

		/* A reference name. */
		if ((enabled & (1U << DRV_GPU_VP9_FEATURE_REFERENCE)) != 0U) {
			value = picture->segment_value[segment][DRV_GPU_VP9_FEATURE_REFERENCE];
			if (value < 0 || value > VP9_REFERENCE_NAME_MAX)
				return "VP9 segment reference out of range";
		}
	}

	/* Succeeded: the features are ones the decoder has. */
	return NULL;
}

/* Refuses an output slot outside the session, or a frame type that contradicts the header. */
static const char *
check_frame(
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_limits *limits)
{
	/* The slot the picture is written into. */
	if (picture->setup < 0 || (uint32_t)picture->setup >= limits->slots)
		return "VP9 output slot out of range";

	/* A key frame has no intra-only form. */
	if ((picture->flags & DRV_GPU_VP9_KEY) != 0U && (picture->flags & DRV_GPU_VP9_INTRA_ONLY) != 0U)
		return "VP9 picture both key and intra only";

	/* A key frame replaces every reference. */
	if ((picture->flags & DRV_GPU_VP9_KEY) != 0U && picture->refresh != VP9_REFRESH_ALL)
		return "VP9 key frame not refreshing every reference";

	/* Succeeded: the picture has a slot and a consistent type. */
	return NULL;
}

/*
 * Refuses an inter picture's references that lie outside the session's
 * slots, hold nothing, disagree with what was decoded into them, or of
 * which none can be scaled.  Reports the usable ones, a bit each.
 */
static const char *
check_references(
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_limits *limits,
	const struct drv_gpu_vp9_slot *slots,
	uint32_t *usable)
{
	const struct drv_gpu_vp9_reference *reference;
	const struct drv_gpu_vp9_slot *slot;
	unsigned index;
	uint64_t side;

	*usable = 0U;

	/* Checks each reference's slot and size before any of them is scaled. */
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
		reference = &picture->reference[index];

		/* The number is checked before it indexes the slots. */
		if (reference->slot < 0 || (uint32_t)reference->slot >= limits->slots)
			return "VP9 reference slot out of range";
		if (slots[reference->slot].valid == 0U)
			return "VP9 reference slot holds no picture";
		if (reference->slot == picture->setup)
			return "VP9 reference slot is the output slot";

		/* The command must name the size that was decoded into the slot. */
		slot = &slots[reference->slot];
		if (reference->width == 0U || reference->height == 0U)
			return "VP9 reference without a size";
		if (reference->width != slot->width || reference->height != slot->height)
			return "VP9 reference size differs from its slot";

		/* The decoder reads the reference up to that size. */
		if (reference->width > limits->session_width || reference->height > limits->session_height)
			return "VP9 reference larger than the session";
		if (reference->width > reference->image_width || reference->height > reference->image_height)
			return "VP9 reference larger than its image";
	}

	/*
	 * Procedure referenced: VP9 Bitstream & Decoding Process Specification
	 * v0.6, section 7.2.5 (reference scaling limits): a reference may be at
	 * most twice the frame's side and at least a sixteenth of it.
	 */

	/* Marks the references the frame can scale; the products are of 64 bits so they cannot wrap. */
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
		reference = &picture->reference[index];

		side = (uint64_t)picture->width * VP9_SCALE_DOWN_MAX;
		if (side < reference->width)
			continue;
		side = (uint64_t)picture->height * VP9_SCALE_DOWN_MAX;
		if (side < reference->height)
			continue;
		side = (uint64_t)reference->width * VP9_SCALE_UP_MAX;
		if (side < picture->width)
			continue;
		side = (uint64_t)reference->height * VP9_SCALE_UP_MAX;
		if (side < picture->height)
			continue;

		*usable |= 1U << index;
	}

	/* A correct stream predicts from at least one of them. */
	if (*usable == 0U)
		return "VP9 no reference of a size that can be scaled";

	/* Succeeded: at least one reference can be scaled. */
	return NULL;
}

/* Refuses a bitstream range whose parts are out of order or too long for the decoder. */
static const char *
check_offsets(
	const struct drv_gpu_vp9_picture *picture)
{
	/* The uncompressed header, the compressed header, then the tiles. */
	if (picture->header_offset >= picture->compressed_offset)
		return "VP9 header offsets out of order";
	if (picture->compressed_offset >= picture->tiles_offset)
		return "VP9 header offsets out of order";
	if (picture->tiles_offset >= picture->range_bytes)
		return "VP9 tiles outside the bitstream range";

	/* The order above keeps both differences from wrapping. */
	if (picture->compressed_offset - picture->header_offset > VP9_HEADER_BYTES_MAX)
		return "VP9 uncompressed header too long";
	if (picture->tiles_offset - picture->compressed_offset > VP9_COMPRESSED_BYTES_MAX)
		return "VP9 compressed header too long";

	/* Succeeded: the three parts are inside the range. */
	return NULL;
}

/* Puts the first usable reference in the place of each that cannot be scaled. */
static void
replace_references(
	struct drv_gpu_vp9_picture *picture,
	uint32_t usable)
{
	unsigned first;
	unsigned index;

	/* Finds the first usable one; the check has made sure there is one. */
	for (first = 0U; first < DRV_GPU_VP9_REFERENCES - 1U; first++) {
		if ((usable & (1U << first)) != 0U)
			break;
	}

	/* A correct stream does not use an unscalable reference, and the hardware must not be given its ratio. */
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
		if ((usable & (1U << index)) == 0U)
			picture->reference[index] = picture->reference[first];
	}
}

/* Makes an intra picture's segment reference values name the intra frame. */
static void
clear_intra_references(
	struct drv_gpu_vp9_picture *picture)
{
	unsigned segment;

	/* An intra picture has no reference for a segment to name. */
	for (segment = 0U; segment < DRV_GPU_VP9_SEGMENTS; segment++) {
		if ((picture->segment_enabled[segment] & (1U << DRV_GPU_VP9_FEATURE_REFERENCE)) != 0U)
			picture->segment_value[segment][DRV_GPU_VP9_FEATURE_REFERENCE] = 0;
	}
}

/* Keeps a value between zero and a greatest one. */
static int32_t
clamp(
	int32_t value,
	int32_t high)
{
	/* Below the range. */
	if (value < 0)
		return 0;

	/* Above the range. */
	if (value > high)
		return high;

	/* Succeeded: the value is in the range. */
	return value;
}
