/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VP9 work of the video decoder (NVDEC) that touches no hardware: the
 * sizes of a session's work buffers, the state carried from one picture to
 * the next, the picture, probability and tile tables the decoder reads and
 * the count table it returns.
 */

#include <stddef.h>
#include <stdint.h>

#include "drivers/gpu/nvrtx/nvrtx-gsp.h"
#include "drivers/gpu/nvrtx/nvrtx-nvdec-vp9.h"

/*
 * The sizes of the work buffers: the pixels of a superblock and of a
 * block, the bytes of a pixel row of the left column and of the BSD
 * control, the bytes of the above part for each superblock of a row and
 * two more, the bytes the above part takes for each 16x16 block of the
 * frame, the bytes of a superblock of motion vectors and of the segment
 * map, and the rounding of the parts.
 *
 * The bytes for each block are a margin over the documented size of the
 * above part: on H.265 the decoder of these generations wrote past the
 * documented size.
 *
 * Values referenced: averne's FFmpeg nvtegra libavcodec/nvtegra_vp9.c
 * (nvtegra_vp9_decode_init: the filter and BSD bytes of a row, the motion
 * and segment bytes of a superblock) and NVIDIA open-gpu-doc
 * classes/video/nvdec_drv.h (the filter above part).
 */
#define VP9_SUPERBLOCK			64U
#define VP9_BLOCK			16U
#define VP9_LEFT_ROW_BYTES		912U
#define VP9_CONTROL_ROW_BYTES		76U
#define VP9_ABOVE_SUPERBLOCK_BYTES	2048U
#define VP9_ABOVE_SUPERBLOCKS_MORE	2U
#define VP9_ABOVE_BLOCK_BYTES		320U
#define VP9_MOTION_SUPERBLOCK_BYTES	1024U
#define VP9_MAP_SUPERBLOCK_BYTES	32U
#define VP9_BUFFER_ALIGN		256U

/*
 * Where the fields of the VP9 picture structure lie: byte offsets, and the
 * bits of the byte of flags at 104.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/video/nvdec_drv.h
 * (nvdec_vp9_pic_s and nvdec_vp9_pic_v1_s, laid out by a host compiler)
 * and averne's FFmpeg nvtegra libavcodec/nvtegra_vp9.c
 * (nvtegra_vp9_prepare_frame_setup: the meaning of transform_mode,
 * comp_pred_mode and the references).
 */
#define VP9_PIC_STREAM_BYTES_AT		48U
#define VP9_PIC_TILE_FORMAT_AT		64U
#define VP9_PIC_CONTROL_UNITS_AT	68U
#define VP9_PIC_REFERENCES_AT		72U
#define VP9_PIC_REFERENCE_BYTES		8U
#define VP9_PIC_REFERENCE_WIDTH_AT	0U
#define VP9_PIC_REFERENCE_HEIGHT_AT	2U
#define VP9_PIC_REFERENCE_LUMA_AT	4U
#define VP9_PIC_REFERENCE_CHROMA_AT	6U
#define VP9_PIC_WIDTH_AT		96U
#define VP9_PIC_HEIGHT_AT		98U
#define VP9_PIC_PITCH_LUMA_AT		100U
#define VP9_PIC_PITCH_CHROMA_AT		102U
#define VP9_PIC_FLAGS_AT		104U
#define VP9_PIC_SIGN_BIAS_AT		108U
#define VP9_PIC_LOOP_LEVEL_AT		112U
#define VP9_PIC_LOOP_SHARPNESS_AT	113U
#define VP9_PIC_QUANTIZER_AT		114U
#define VP9_PIC_DELTA_Y_DC_AT		115U
#define VP9_PIC_DELTA_UV_AC_AT		116U
#define VP9_PIC_DELTA_UV_DC_AT		117U
#define VP9_PIC_LOSSLESS_AT		118U
#define VP9_PIC_TRANSFORM_MODE_AT	119U
#define VP9_PIC_HIGH_PRECISION_AT	120U
#define VP9_PIC_FILTER_TYPE_AT		121U
#define VP9_PIC_REFERENCE_MODE_AT	122U
#define VP9_PIC_FIXED_REFERENCE_AT	123U
#define VP9_PIC_VARIABLE_REFERENCE_AT	124U
#define VP9_PIC_TILE_COLUMNS_AT		126U
#define VP9_PIC_TILE_ROWS_AT		127U
#define VP9_PIC_SEGMENTATION_AT		128U
#define VP9_PIC_SEGMENT_MAP_AT		129U
#define VP9_PIC_SEGMENT_TEMPORAL_AT	130U
#define VP9_PIC_SEGMENT_ABSOLUTE_AT	131U
#define VP9_PIC_SEGMENT_ENABLED_AT	132U
#define VP9_PIC_SEGMENT_VALUE_AT	164U
#define VP9_PIC_FILTER_DELTA_AT		228U
#define VP9_PIC_LOOP_REFERENCE_AT	229U
#define VP9_PIC_LOOP_MODE_AT		233U
#define VP9_PIC_ABOVE_UNITS_AT		236U
#define VP9_PIC_BIT_DEPTH_AT		240U

#define VP9_PIC_FLAG_KEY		(1U << 0)
#define VP9_PIC_FLAG_PREVIOUS_KEY	(1U << 1)
#define VP9_PIC_FLAG_RESIZED		(1U << 2)
#define VP9_PIC_FLAG_ERROR_RESILIENT	(1U << 3)
#define VP9_PIC_FLAG_PREVIOUS_MOTION	(1U << 4)
#define VP9_PIC_FLAG_INTRA_ONLY		(1U << 5)

/*
 * The values of the picture structure that no document states: the surfaces
 * are block linear with two GOBs, the bit depth field starts at its bit 1,
 * and the decoder numbers the first two interpolation filters the other way
 * round from the specification.
 */
#define VP9_PIC_TILE_FORMAT_KBL		1U
#define VP9_PIC_BIT_DEPTH_LOW		1U
#define VP9_FILTER_REGULAR		0U
#define VP9_FILTER_SMOOTH		1U

/* A segment feature whose value the decoder takes none of: skip is only enabled or not. */
#define VP9_SEGMENT_SKIP_VALUE		0

static uint32_t vp9_intra(const struct drv_gpu_vp9_picture *picture);
static uint32_t vp9_round_up(uint32_t value, uint32_t boundary);
static uint8_t vp9_filter_type(uint32_t filter);
static void vp9_pic_references(uint8_t *pic, const struct nvrtx_nvdec_vp9_decode *decode);
static void vp9_pic_flags(uint8_t *pic, const struct drv_gpu_vp9_picture *picture, const struct nvrtx_nvdec_vp9_plan *plan);
static void vp9_pic_quantizer(uint8_t *pic, const struct drv_gpu_vp9_picture *picture);
static void vp9_pic_tools(uint8_t *pic, const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_entropy_frame *entropy);
static void vp9_pic_segments(uint8_t *pic, const struct drv_gpu_vp9_picture *picture);
static void vp9_pic_loop_deltas(uint8_t *pic, const struct drv_gpu_vp9_picture *picture);
static void vp9_put16(uint8_t *bytes, size_t at, uint16_t value);
static void vp9_clear(uint8_t *bytes, size_t length);

/*
 * Reports the sizes of a session's work buffers for pictures at most width
 * by height.
 *
 * The filter buffer holds the left column at its start, the BSD control
 * after it and the above part last.  Its height is a multiple of a
 * superblock, so the places of the parts are multiples of 256.
 */
void
nvrtx_nvdec_vp9_buffer_sizes(
	uint32_t width,
	uint32_t height,
	struct nvrtx_nvdec_vp9_buffers *buffers)
{
	uint32_t wide;
	uint32_t tall;
	uint32_t superblocks;
	uint32_t above;
	uint32_t above_blocks;

	/* The extent in whole superblocks. */
	wide = vp9_round_up(width, VP9_SUPERBLOCK);
	tall = vp9_round_up(height, VP9_SUPERBLOCK);
	superblocks = (wide / VP9_SUPERBLOCK) * (tall / VP9_SUPERBLOCK);

	/* The places of the BSD control and of the above part in the filter buffer. */
	buffers->control_at = VP9_LEFT_ROW_BYTES * tall;
	buffers->above_at = buffers->control_at + VP9_CONTROL_ROW_BYTES * tall;

	/* The above part takes the larger of the documented size and the margin for each block. */
	above = (wide / VP9_SUPERBLOCK + VP9_ABOVE_SUPERBLOCKS_MORE) * VP9_ABOVE_SUPERBLOCK_BYTES;
	above_blocks = (wide / VP9_BLOCK) * (tall / VP9_BLOCK) * VP9_ABOVE_BLOCK_BYTES;
	if (above_blocks > above)
		above = above_blocks;
	above = vp9_round_up(above, VP9_BUFFER_ALIGN);
	buffers->filter = buffers->above_at + above;

	/* One motion buffer and one segment map. */
	buffers->motion = superblocks * VP9_MOTION_SUPERBLOCK_BYTES;
	buffers->map = vp9_round_up(superblocks * VP9_MAP_SUPERBLOCK_BYTES, VP9_BUFFER_ALIGN);
}

/*
 * Puts a session's state before its first picture: nothing in the slots,
 * contexts that hold nothing usable, no last picture, the first buffers.
 */
void
nvrtx_nvdec_vp9_reset(
	struct nvrtx_nvdec_vp9 *state)
{
	uint32_t index;

	/* No slot holds a picture. */
	for (index = 0U; index < DRV_GPU_VP9_SLOTS; index++) {
		state->slots[index].valid = 0U;
		state->slots[index].width = 0U;
		state->slots[index].height = 0U;
	}

	/* The contexts hold nothing usable yet. */
	drv_gpu_vp9_entropy_reset(&state->entropy);

	/* No picture came before, and the first picture writes the first buffers. */
	state->last_width = 0U;
	state->last_height = 0U;
	state->motion = 0U;
	state->map = 0U;
}

/*
 * Reports what one picture makes of the state, changing nothing.
 *
 * Call it before drv_gpu_vp9_entropy_begin() for the picture: the plan is
 * read from what the last picture left, before anything of this picture
 * touches the contexts.
 */
void
nvrtx_nvdec_vp9_plan(
	const struct nvrtx_nvdec_vp9 *state,
	const struct drv_gpu_vp9_picture *picture,
	struct nvrtx_nvdec_vp9_plan *plan)
{
	uint32_t intra;
	uint32_t error;
	uint32_t same;

	/* The buffers this picture writes; it reads the other ones. */
	plan->motion_write = state->motion;
	plan->map_write = state->map;

	/* What the picture is, and whether it has the last picture's extent. */
	intra = vp9_intra(picture);
	error = 0U;
	if ((picture->flags & DRV_GPU_VP9_ERROR_RESILIENT) != 0U)
		error = 1U;
	same = 0U;
	if (state->last_width == picture->width &&
	    state->last_height == picture->height)
		same = 1U;

	/* The map that is read is cleared whenever the previous map is not this picture's, whether or not this one uses a map. */
	plan->clear_map = 0U;
	if (state->entropy.needs_reset != 0U) {
		plan->clear_map = 1U;
	} else if (intra != 0U) {
		plan->clear_map = 1U;
	} else if (error != 0U) {
		plan->clear_map = 1U;
	} else if (same == 0U) {
		plan->clear_map = 1U;
	}

	/* What came before: a key frame, and a picture of another extent. */
	plan->previous_key = state->entropy.last_key;
	plan->resized = 0U;
	if (state->last_width != 0U && same == 0U)
		plan->resized = 1U;

	/* The last picture's motion vectors serve only an inter picture of the same extent that asks for them. */
	plan->previous_motion = 0U;
	if ((picture->flags & DRV_GPU_VP9_PREVIOUS_MOTION) != 0U &&
	    intra == 0U &&
	    error == 0U &&
	    state->entropy.needs_reset == 0U &&
	    same != 0U)
		plan->previous_motion = 1U;
}

/*
 * Records a picture that decoded: its slot, its extent, and which buffers
 * the next picture writes.
 *
 * The caller ends the contexts (drv_gpu_vp9_entropy_end()) itself.
 */
void
nvrtx_nvdec_vp9_done(
	struct nvrtx_nvdec_vp9 *state,
	const struct drv_gpu_vp9_picture *picture)
{
	/* The slot the picture went into. */
	drv_gpu_vp9_slots_done(state->slots, picture);

	/* The extent the next picture's motion vectors and map depend on. */
	state->last_width = picture->width;
	state->last_height = picture->height;

	/* The motion vectors this picture wrote are the next one's to read. */
	state->motion ^= 1U;

	/* The segment map is read on until a picture writes a new one. */
	if ((picture->flags & DRV_GPU_VP9_SEGMENTATION) != 0U &&
	    (picture->flags & DRV_GPU_VP9_SEGMENT_MAP) != 0U)
		state->map ^= 1U;
}

/*
 * Records a picture that was skipped or failed: the contexts start again,
 * no extent is remembered, and the slot it was to fill holds nothing.
 *
 * A setup that is not a slot is ignored, so that a failure before the
 * checks may be recorded too.
 */
void
nvrtx_nvdec_vp9_lost(
	struct nvrtx_nvdec_vp9 *state,
	int32_t setup)
{
	/* The contexts are reset before the next picture. */
	drv_gpu_vp9_entropy_lost(&state->entropy);

	/* The next picture reads no motion vectors of the last one. */
	state->last_width = 0U;
	state->last_height = 0U;

	/* A picture written part way cannot be a reference. */
	if (setup >= 0 && setup < (int32_t)DRV_GPU_VP9_SLOTS)
		state->slots[setup].valid = 0U;
}

/*
 * Fills the VP9 picture structure of one picture.
 *
 * pic holds NVRTX_NVDEC_VP9_PIC_BYTES; every field the description does not
 * set is zero (no encryption, the default time limit).  A key or
 * intra-only picture names no reference.
 */
void
nvrtx_nvdec_vp9_pic(
	uint8_t *pic,
	const struct nvrtx_nvdec_vp9_decode *decode)
{
	const struct drv_gpu_vp9_picture *picture;
	uint32_t intra;

	picture = decode->picture;

	/* Starts empty. */
	vp9_clear(pic, NVRTX_NVDEC_VP9_PIC_BYTES);

	/* The tiles' bytes, the surfaces' format and where the filter buffer's parts lie. */
	nvrtx_put32(pic, VP9_PIC_STREAM_BYTES_AT, decode->stream_bytes);
	nvrtx_put8(pic, VP9_PIC_TILE_FORMAT_AT, VP9_PIC_TILE_FORMAT_KBL);
	nvrtx_put32(pic, VP9_PIC_CONTROL_UNITS_AT, decode->buffers->control_at >> 8);
	nvrtx_put32(pic, VP9_PIC_ABOVE_UNITS_AT, decode->buffers->above_at >> 8);

	/* The references' extents and rows, which only an inter picture has. */
	intra = vp9_intra(picture);
	if (intra == 0U)
		vp9_pic_references(pic, decode);

	/* The picture's extent and the rows of its planes. */
	vp9_put16(pic, VP9_PIC_WIDTH_AT, (uint16_t)picture->width);
	vp9_put16(pic, VP9_PIC_HEIGHT_AT, (uint16_t)picture->height);
	vp9_put16(pic, VP9_PIC_PITCH_LUMA_AT, (uint16_t)decode->pitch);
	vp9_put16(pic, VP9_PIC_PITCH_CHROMA_AT, (uint16_t)decode->pitch);

	/* What the picture is and what came before it, then the sign biases of last, golden and altref. */
	vp9_pic_flags(pic, picture, decode->plan);
	nvrtx_put8(pic, VP9_PIC_SIGN_BIAS_AT + 1U, (uint8_t)((picture->sign_bias >> 1) & 1U));
	nvrtx_put8(pic, VP9_PIC_SIGN_BIAS_AT + 2U, (uint8_t)((picture->sign_bias >> 2) & 1U));
	nvrtx_put8(pic, VP9_PIC_SIGN_BIAS_AT + 3U, (uint8_t)((picture->sign_bias >> 3) & 1U));

	/* The loop filter and the quantizer. */
	vp9_pic_quantizer(pic, picture);

	/* The transform and reference modes, the filter and the tiles. */
	vp9_pic_tools(pic, picture, decode->entropy);

	/* The segments and the loop filter's deltas. */
	vp9_pic_segments(pic, picture);
	vp9_pic_loop_deltas(pic, picture);

	/* The bit depth of the samples. */
	nvrtx_put32(pic, VP9_PIC_BIT_DEPTH_AT, picture->bit_depth << VP9_PIC_BIT_DEPTH_LOW);
}

/* Reports whether the picture predicts from no reference: a key or an intra-only one. */
static uint32_t
vp9_intra(
	const struct drv_gpu_vp9_picture *picture)
{
	/* Either flag makes it intra. */
	if ((picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY)) != 0U)
		return 1U;

	/* Succeeded: an inter picture. */
	return 0U;
}

/* Rounds a value up to a boundary that is a power of two. */
static uint32_t
vp9_round_up(
	uint32_t value,
	uint32_t boundary)
{
	/* Succeeded: the rounded value. */
	return (value + boundary - 1U) & ~(boundary - 1U);
}

/* Reports the decoder's number of an interpolation filter: the specification's regular and smooth change places. */
static uint8_t
vp9_filter_type(
	uint32_t filter)
{
	/* Regular is the decoder's smooth number. */
	if (filter == VP9_FILTER_REGULAR)
		return VP9_FILTER_SMOOTH;

	/* Smooth is the decoder's regular number. */
	if (filter == VP9_FILTER_SMOOTH)
		return VP9_FILTER_REGULAR;

	/* Succeeded: the others keep their numbers. */
	return (uint8_t)filter;
}

/* Writes the extent and the row bytes of last, golden and altref. */
static void
vp9_pic_references(
	uint8_t *pic,
	const struct nvrtx_nvdec_vp9_decode *decode)
{
	const struct drv_gpu_vp9_reference *reference;
	uint32_t index;
	uint16_t pitch;
	size_t at;

	/* One entry for each reference, both planes with the same rows. */
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
		reference = &decode->picture->reference[index];
		at = VP9_PIC_REFERENCES_AT + (size_t)index * VP9_PIC_REFERENCE_BYTES;
		pitch = (uint16_t)decode->reference_pitch[index];
		vp9_put16(pic, at + VP9_PIC_REFERENCE_WIDTH_AT, (uint16_t)reference->width);
		vp9_put16(pic, at + VP9_PIC_REFERENCE_HEIGHT_AT, (uint16_t)reference->height);
		vp9_put16(pic, at + VP9_PIC_REFERENCE_LUMA_AT, pitch);
		vp9_put16(pic, at + VP9_PIC_REFERENCE_CHROMA_AT, pitch);
	}
}

/* Writes the byte of flags: what the picture is and what came before it. */
static void
vp9_pic_flags(
	uint8_t *pic,
	const struct drv_gpu_vp9_picture *picture,
	const struct nvrtx_nvdec_vp9_plan *plan)
{
	uint32_t flags;

	/* Each flag from the picture or the plan. */
	flags = 0U;
	if ((picture->flags & DRV_GPU_VP9_KEY) != 0U)
		flags |= VP9_PIC_FLAG_KEY;
	if (plan->previous_key != 0U)
		flags |= VP9_PIC_FLAG_PREVIOUS_KEY;
	if (plan->resized != 0U)
		flags |= VP9_PIC_FLAG_RESIZED;
	if ((picture->flags & DRV_GPU_VP9_ERROR_RESILIENT) != 0U)
		flags |= VP9_PIC_FLAG_ERROR_RESILIENT;
	if (plan->previous_motion != 0U)
		flags |= VP9_PIC_FLAG_PREVIOUS_MOTION;
	if ((picture->flags & DRV_GPU_VP9_INTRA_ONLY) != 0U)
		flags |= VP9_PIC_FLAG_INTRA_ONLY;

	nvrtx_put8(pic, VP9_PIC_FLAGS_AT, (uint8_t)flags);
}

/* Writes the loop filter's level and sharpness, the quantizer, its deltas and whether it is lossless. */
static void
vp9_pic_quantizer(
	uint8_t *pic,
	const struct drv_gpu_vp9_picture *picture)
{
	uint8_t lossless;

	/* The loop filter. */
	nvrtx_put8(pic, VP9_PIC_LOOP_LEVEL_AT, (uint8_t)picture->loop_level);
	nvrtx_put8(pic, VP9_PIC_LOOP_SHARPNESS_AT, (uint8_t)picture->loop_sharpness);

	/* The quantizer and its deltas, the chroma AC before the chroma DC. */
	nvrtx_put8(pic, VP9_PIC_QUANTIZER_AT, (uint8_t)picture->quantizer);
	nvrtx_put8(pic, VP9_PIC_DELTA_Y_DC_AT, (uint8_t)picture->delta_y_dc);
	nvrtx_put8(pic, VP9_PIC_DELTA_UV_AC_AT, (uint8_t)picture->delta_uv_ac);
	nvrtx_put8(pic, VP9_PIC_DELTA_UV_DC_AT, (uint8_t)picture->delta_uv_dc);

	/* The picture is lossless when the quantizer and every delta are zero. */
	lossless = 0U;
	if (picture->quantizer == 0U &&
	    picture->delta_y_dc == 0 &&
	    picture->delta_uv_dc == 0 &&
	    picture->delta_uv_ac == 0)
		lossless = 1U;
	nvrtx_put8(pic, VP9_PIC_LOSSLESS_AT, lossless);
}

/* Writes the transform and reference modes, the motion precision, the filter and the tiles. */
static void
vp9_pic_tools(
	uint8_t *pic,
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_entropy_frame *entropy)
{
	uint32_t intra;
	uint8_t high_precision;
	uint8_t filter;

	/* The compressed header's transform mode. */
	nvrtx_put8(pic, VP9_PIC_TRANSFORM_MODE_AT, (uint8_t)entropy->transform_mode);

	/* Only an inter picture has motion vectors of the higher precision. */
	intra = vp9_intra(picture);
	high_precision = 0U;
	if (intra == 0U && (picture->flags & DRV_GPU_VP9_HIGH_PRECISION) != 0U)
		high_precision = 1U;
	nvrtx_put8(pic, VP9_PIC_HIGH_PRECISION_AT, high_precision);

	/* The interpolation filter by the decoder's number. */
	filter = vp9_filter_type(picture->filter);
	nvrtx_put8(pic, VP9_PIC_FILTER_TYPE_AT, filter);

	/* How the picture predicts from two references. */
	nvrtx_put8(pic, VP9_PIC_REFERENCE_MODE_AT, (uint8_t)entropy->reference_mode);
	nvrtx_put8(pic, VP9_PIC_FIXED_REFERENCE_AT, (uint8_t)entropy->fixed_reference);
	nvrtx_put8(pic, VP9_PIC_VARIABLE_REFERENCE_AT, (uint8_t)entropy->variable_reference[0]);
	nvrtx_put8(pic, VP9_PIC_VARIABLE_REFERENCE_AT + 1U, (uint8_t)entropy->variable_reference[1]);

	/* The tiles. */
	nvrtx_put8(pic, VP9_PIC_TILE_COLUMNS_AT, (uint8_t)picture->tile_columns_log2);
	nvrtx_put8(pic, VP9_PIC_TILE_ROWS_AT, (uint8_t)picture->tile_rows_log2);
}

/* Writes the segmentation's flags, features and values; all of it stays zero without segmentation. */
static void
vp9_pic_segments(
	uint8_t *pic,
	const struct drv_gpu_vp9_picture *picture)
{
	uint32_t segment;
	uint32_t feature;
	uint32_t enabled;
	int32_t value;
	size_t at;

	/* A picture without segmentation has none of it. */
	if ((picture->flags & DRV_GPU_VP9_SEGMENTATION) == 0U)
		return;
	nvrtx_put8(pic, VP9_PIC_SEGMENTATION_AT, 1U);

	/* Whether the map is written, and whether it is predicted from the last one. */
	if ((picture->flags & DRV_GPU_VP9_SEGMENT_MAP) != 0U) {
		nvrtx_put8(pic, VP9_PIC_SEGMENT_MAP_AT, 1U);
		if ((picture->flags & DRV_GPU_VP9_SEGMENT_TEMPORAL) != 0U)
			nvrtx_put8(pic, VP9_PIC_SEGMENT_TEMPORAL_AT, 1U);
	}

	/* Whether the values replace the picture's or add to them. */
	if ((picture->flags & DRV_GPU_VP9_SEGMENT_ABSOLUTE) != 0U)
		nvrtx_put8(pic, VP9_PIC_SEGMENT_ABSOLUTE_AT, 1U);

	/* Each feature of each segment: whether it is on, and its value when it is. */
	for (segment = 0U; segment < DRV_GPU_VP9_SEGMENTS; segment++) {
		for (feature = 0U; feature < DRV_GPU_VP9_FEATURES; feature++) {
			enabled = (picture->segment_enabled[segment] >> feature) & 1U;
			value = 0;
			if (enabled != 0U)
				value = picture->segment_value[segment][feature];
			if (feature == DRV_GPU_VP9_FEATURE_SKIP)
				value = VP9_SEGMENT_SKIP_VALUE;

			at = (size_t)segment * DRV_GPU_VP9_FEATURES + feature;
			nvrtx_put8(pic, VP9_PIC_SEGMENT_ENABLED_AT + at, (uint8_t)enabled);
			vp9_put16(pic, VP9_PIC_SEGMENT_VALUE_AT + at * 2U, (uint16_t)value);
		}
	}
}

/* Writes whether the loop filter has deltas, then the deltas of the references and of the modes. */
static void
vp9_pic_loop_deltas(
	uint8_t *pic,
	const struct drv_gpu_vp9_picture *picture)
{
	uint32_t index;

	/* Whether the deltas apply. */
	if ((picture->flags & DRV_GPU_VP9_FILTER_DELTA) != 0U)
		nvrtx_put8(pic, VP9_PIC_FILTER_DELTA_AT, 1U);

	/* The deltas of intra, last, golden and altref. */
	for (index = 0U; index < 4U; index++)
		nvrtx_put8(pic, VP9_PIC_LOOP_REFERENCE_AT + index, (uint8_t)picture->loop_reference[index]);

	/* The deltas of the two modes. */
	for (index = 0U; index < 2U; index++)
		nvrtx_put8(pic, VP9_PIC_LOOP_MODE_AT + index, (uint8_t)picture->loop_mode[index]);
}

/* Stores a 16-bit value little-endian. */
static void
vp9_put16(
	uint8_t *bytes,
	size_t at,
	uint16_t value)
{
	/* The low byte first. */
	bytes[at] = (uint8_t)(value & 0xffU);
	bytes[at + 1U] = (uint8_t)(value >> 8);
}

/* Clears a run of bytes. */
static void
vp9_clear(
	uint8_t *bytes,
	size_t length)
{
	size_t index;

	/* Every byte. */
	for (index = 0U; index < length; index++)
		bytes[index] = 0U;
}
