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

/*
 * Where the probabilities lie in the table the decoder reads: byte offsets.
 * A list of the nine probabilities of a mode tree is split, its first eight
 * in one place and its ninth in another; a list of three takes four bytes,
 * the fourth zero.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/video/nvdec_drv.h
 * (nvdec_vp9EntropyProbs_t, laid out by a host compiler).
 */
#define VP9_PROB_KEY_Y_AT		0U
#define VP9_PROB_KEY_Y_LAST_AT		800U
#define VP9_PROB_TREE_AT		903U
#define VP9_PROB_PREDICTION_AT		910U
#define VP9_PROB_KEY_UV_AT		928U
#define VP9_PROB_KEY_UV_LAST_AT		1008U
#define VP9_PROB_INTER_MODE_AT		1024U
#define VP9_PROB_INTER_AT		1052U
#define VP9_PROB_UV_AT			1056U
#define VP9_PROB_TRANSFORM8_AT		1136U
#define VP9_PROB_TRANSFORM16_AT		1138U
#define VP9_PROB_TRANSFORM32_AT		1142U
#define VP9_PROB_Y_LAST_AT		1148U
#define VP9_PROB_Y_AT			1152U
#define VP9_PROB_KEY_PARTITION_AT	1184U
#define VP9_PROB_PARTITION_AT		1248U
#define VP9_PROB_UV_LAST_AT		1312U
#define VP9_PROB_FILTER_AT		1322U
#define VP9_PROB_COMPOUND_AT		1330U
#define VP9_PROB_SKIP_AT		1335U
#define VP9_PROB_MOTION_JOINT_AT	1339U
#define VP9_PROB_MOTION_SIGN_AT		1342U
#define VP9_PROB_MOTION_CLASS0_AT	1344U
#define VP9_PROB_MOTION_FRACTION_AT	1346U
#define VP9_PROB_CLASS0_HIGH_AT		1352U
#define VP9_PROB_MOTION_HIGH_AT		1354U
#define VP9_PROB_MOTION_CLASS_AT	1356U
#define VP9_PROB_CLASS0_FRACTION_AT	1376U
#define VP9_PROB_MOTION_BITS_AT		1388U
#define VP9_PROB_SINGLE_REFERENCE_AT	1408U
#define VP9_PROB_COMPOUND_REFERENCE_AT	1418U
#define VP9_PROB_COEFFICIENT_AT		1440U

/* The bytes of a list of three with its zero, of the key y modes of one mode above, and the probability that says nothing was predicted. */
#define VP9_PROB_LIST_BYTES		4U
#define VP9_PROB_KEY_Y_ROW_BYTES	80U
#define VP9_PROB_KEY_Y_LAST_BYTES	10U
#define VP9_PROB_UNUSED			255U

/*
 * The tile table: each tile's width and height in superblocks from the
 * first row on, and two fixed values near its end whose meaning is not
 * known.
 *
 * Procedure referenced: averne's FFmpeg nvtegra libavcodec/nvtegra_vp9.c
 * (nvtegra_vp9_set_tile_sizes, nvtegra_vp9_decode_init).
 */
#define VP9_TILE_BYTES			4U
#define VP9_TILE_FIRST_FIXED_AT		0x6f4U
#define VP9_TILE_SECOND_FIXED_AT	0x6f6U
#define VP9_TILE_FIRST_FIXED		9U
#define VP9_TILE_SECOND_FIXED		1U

/*
 * Where the counts lie in the table the decoder returns: byte offsets, the
 * bytes of one transform size's coefficients, and the words of one context
 * of the coefficients and of one of the inter modes (a pair for each node
 * of their tree).
 *
 * Values referenced: NVIDIA open-gpu-doc classes/video/nvdec_drv.h
 * (nvdec_vp9EntropyCounts_t, laid out by a host compiler) and averne's
 * FFmpeg nvtegra libavcodec/nvtegra_vp9.c (nvtegra_vp9_update_counts: which
 * count is which value).
 */
#define VP9_COUNT_INTER_MODE_AT		0U
#define VP9_COUNT_Y_AT			168U
#define VP9_COUNT_UV_AT			328U
#define VP9_COUNT_PARTITION_AT		728U
#define VP9_COUNT_FILTER_AT		984U
#define VP9_COUNT_INTER_AT		1032U
#define VP9_COUNT_COMPOUND_AT		1064U
#define VP9_COUNT_SINGLE_REFERENCE_AT	1104U
#define VP9_COUNT_COMPOUND_REFERENCE_AT	1184U
#define VP9_COUNT_TRANSFORM32_AT	1224U
#define VP9_COUNT_TRANSFORM16_AT	1256U
#define VP9_COUNT_TRANSFORM8_AT		1280U
#define VP9_COUNT_SKIP_AT		1296U
#define VP9_COUNT_MOTION_JOINT_AT	1320U
#define VP9_COUNT_MOTION_SIGN_AT	1336U
#define VP9_COUNT_MOTION_CLASS_AT	1352U
#define VP9_COUNT_MOTION_CLASS0_AT	1440U
#define VP9_COUNT_MOTION_BITS_AT	1456U
#define VP9_COUNT_CLASS0_FRACTION_AT	1616U
#define VP9_COUNT_MOTION_FRACTION_AT	1680U
#define VP9_COUNT_CLASS0_HIGH_AT	1712U
#define VP9_COUNT_MOTION_HIGH_AT	1728U
#define VP9_COUNT_TOKEN_AT		1744U
#define VP9_COUNT_DECISIONS_AT		10960U

#define VP9_COUNT_TOKEN_SIZE_BYTES	2304U
#define VP9_COUNT_DECISION_SIZE_BYTES	576U
#define VP9_COUNT_CONTEXTS		144U	/* [luma, chroma][intra, inter][band][context] */
#define VP9_COUNT_TOKEN_BYTES		16U
#define VP9_COUNT_INTER_MODE_BYTES	24U

static uint32_t vp9_intra(const struct drv_gpu_vp9_picture *picture);
static uint32_t vp9_round_up(uint32_t value, uint32_t boundary);
static uint8_t vp9_filter_type(uint32_t filter);
static void vp9_pic_references(uint8_t *pic, const struct nvrtx_nvdec_vp9_decode *decode);
static void vp9_pic_flags(uint8_t *pic, const struct drv_gpu_vp9_picture *picture, const struct nvrtx_nvdec_vp9_plan *plan);
static void vp9_pic_quantizer(uint8_t *pic, const struct drv_gpu_vp9_picture *picture);
static void vp9_pic_tools(uint8_t *pic, const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_entropy_frame *entropy);
static void vp9_pic_segments(uint8_t *pic, const struct drv_gpu_vp9_picture *picture);
static void vp9_pic_loop_deltas(uint8_t *pic, const struct drv_gpu_vp9_picture *picture);
static void vp9_put_modes(uint8_t *table, size_t at, size_t last_at, const uint8_t (*modes)[9], uint32_t count);
static void vp9_put_lists(uint8_t *table, size_t at, const uint8_t (*lists)[3], uint32_t count);
static void vp9_put_coefficients(uint8_t *table, const struct drv_gpu_vp9_probabilities *probabilities);
static void vp9_counts_inter_modes(const uint8_t *table, struct drv_gpu_vp9_counts *counts);
static void vp9_counts_coefficients(const uint8_t *table, struct drv_gpu_vp9_counts *counts);
static void vp9_get_words(uint32_t *words, const uint8_t *table, size_t at, size_t count);
static void vp9_copy(uint8_t *bytes, const uint8_t *from, size_t length);
static void vp9_fill(uint8_t *bytes, size_t length, uint8_t value);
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

/*
 * Fills the probability table of one picture: the fixed probabilities of a
 * key frame's modes, the segment map's, and probabilities, which hold the
 * compressed header's changes.
 *
 * table holds NVRTX_NVDEC_VP9_PROBABILITY_BYTES; what the table does not
 * place is zero.
 */
void
nvrtx_nvdec_vp9_probabilities(
	uint8_t *table,
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_probabilities *probabilities)
{
	const struct drv_gpu_vp9_key_probabilities *key;
	uint32_t map;
	uint32_t above;

	key = &drv_gpu_vp9_key_probabilities;

	/* Starts empty. */
	vp9_clear(table, NVRTX_NVDEC_VP9_PROBABILITY_BYTES);

	/* The key frame's y modes, one row of modes to the left for each mode above, its uv modes and its partitions. */
	for (above = 0U; above < 10U; above++) {
		vp9_put_modes(table,
			      VP9_PROB_KEY_Y_AT + (size_t)above * VP9_PROB_KEY_Y_ROW_BYTES,
			      VP9_PROB_KEY_Y_LAST_AT + (size_t)above * VP9_PROB_KEY_Y_LAST_BYTES,
			      key->y_mode[above],
			      10U);
	}
	vp9_put_modes(table, VP9_PROB_KEY_UV_AT, VP9_PROB_KEY_UV_LAST_AT, key->uv_mode, 10U);
	vp9_put_lists(table, VP9_PROB_KEY_PARTITION_AT, key->partition, 16U);

	/* The segment map's probabilities, which count only when a map is written; the prediction's only when it is predicted. */
	map = 0U;
	if ((picture->flags & DRV_GPU_VP9_SEGMENTATION) != 0U &&
	    (picture->flags & DRV_GPU_VP9_SEGMENT_MAP) != 0U)
		map = 1U;
	vp9_fill(table + VP9_PROB_TREE_AT, sizeof(picture->tree_probability), VP9_PROB_UNUSED);
	vp9_fill(table + VP9_PROB_PREDICTION_AT, sizeof(picture->prediction_probability), VP9_PROB_UNUSED);
	if (map != 0U) {
		vp9_copy(table + VP9_PROB_TREE_AT, picture->tree_probability, sizeof(picture->tree_probability));
		if ((picture->flags & DRV_GPU_VP9_SEGMENT_TEMPORAL) != 0U)
			vp9_copy(table + VP9_PROB_PREDICTION_AT, picture->prediction_probability, sizeof(picture->prediction_probability));
	}

	/* The modes of an inter frame's blocks. */
	vp9_put_lists(table, VP9_PROB_INTER_MODE_AT, probabilities->inter_mode, 7U);
	vp9_copy(table + VP9_PROB_INTER_AT, probabilities->inter, sizeof(probabilities->inter));
	vp9_put_modes(table, VP9_PROB_UV_AT, VP9_PROB_UV_LAST_AT, probabilities->uv_mode, 10U);
	vp9_put_modes(table, VP9_PROB_Y_AT, VP9_PROB_Y_LAST_AT, probabilities->y_mode, 4U);
	vp9_put_lists(table, VP9_PROB_PARTITION_AT, probabilities->partition, 16U);

	/* The transform sizes, the filter, the references and the skip. */
	vp9_copy(table + VP9_PROB_TRANSFORM8_AT, (const uint8_t *)probabilities->transform8, sizeof(probabilities->transform8));
	vp9_copy(table + VP9_PROB_TRANSFORM16_AT, (const uint8_t *)probabilities->transform16, sizeof(probabilities->transform16));
	vp9_copy(table + VP9_PROB_TRANSFORM32_AT, (const uint8_t *)probabilities->transform32, sizeof(probabilities->transform32));
	vp9_copy(table + VP9_PROB_FILTER_AT, (const uint8_t *)probabilities->filter, sizeof(probabilities->filter));
	vp9_copy(table + VP9_PROB_COMPOUND_AT, probabilities->compound, sizeof(probabilities->compound));
	vp9_copy(table + VP9_PROB_SKIP_AT, probabilities->skip, sizeof(probabilities->skip));
	vp9_copy(table + VP9_PROB_SINGLE_REFERENCE_AT, (const uint8_t *)probabilities->single_reference, sizeof(probabilities->single_reference));
	vp9_copy(table + VP9_PROB_COMPOUND_REFERENCE_AT, probabilities->compound_reference, sizeof(probabilities->compound_reference));

	/* The motion vectors. */
	vp9_copy(table + VP9_PROB_MOTION_JOINT_AT, probabilities->motion_joint, sizeof(probabilities->motion_joint));
	vp9_copy(table + VP9_PROB_MOTION_SIGN_AT, probabilities->motion_sign, sizeof(probabilities->motion_sign));
	vp9_copy(table + VP9_PROB_MOTION_CLASS0_AT, probabilities->motion_class0, sizeof(probabilities->motion_class0));
	vp9_copy(table + VP9_PROB_MOTION_FRACTION_AT, (const uint8_t *)probabilities->motion_fraction, sizeof(probabilities->motion_fraction));
	vp9_copy(table + VP9_PROB_CLASS0_HIGH_AT, probabilities->motion_class0_high, sizeof(probabilities->motion_class0_high));
	vp9_copy(table + VP9_PROB_MOTION_HIGH_AT, probabilities->motion_high, sizeof(probabilities->motion_high));
	vp9_copy(table + VP9_PROB_MOTION_CLASS_AT, (const uint8_t *)probabilities->motion_class, sizeof(probabilities->motion_class));
	vp9_copy(table + VP9_PROB_CLASS0_FRACTION_AT, (const uint8_t *)probabilities->motion_class0_fraction, sizeof(probabilities->motion_class0_fraction));
	vp9_copy(table + VP9_PROB_MOTION_BITS_AT, (const uint8_t *)probabilities->motion_bits, sizeof(probabilities->motion_bits));

	/* The coefficients. */
	vp9_put_coefficients(table, probabilities);
}

/*
 * Fills the tile table of one picture: each tile's extent in superblocks.
 *
 * table holds NVRTX_NVDEC_VP9_TILE_BYTES.  The checked picture has at most
 * 64 columns and four rows of tiles, which end well before the fixed values.
 */
void
nvrtx_nvdec_vp9_tiles(
	uint8_t *table,
	const struct drv_gpu_vp9_picture *picture)
{
	uint32_t columns;
	uint32_t rows;
	uint32_t superblock_columns;
	uint32_t superblock_rows;
	uint32_t column;
	uint32_t row;
	uint32_t left;
	uint32_t right;
	uint32_t top;
	uint32_t bottom;
	size_t at;

	/* Starts empty. */
	vp9_clear(table, NVRTX_NVDEC_VP9_TILE_BYTES);

	/* How many tiles, and the picture in superblocks. */
	columns = 1U << picture->tile_columns_log2;
	rows = 1U << picture->tile_rows_log2;
	superblock_columns = (picture->width + VP9_SUPERBLOCK - 1U) / VP9_SUPERBLOCK;
	superblock_rows = (picture->height + VP9_SUPERBLOCK - 1U) / VP9_SUPERBLOCK;

	/* Each tile from the first row on, between its boundaries; a tile may have no row. */
	at = 0U;
	for (row = 0U; row < rows; row++) {
		top = (superblock_rows * row) >> picture->tile_rows_log2;
		bottom = (superblock_rows * (row + 1U)) >> picture->tile_rows_log2;
		for (column = 0U; column < columns; column++) {
			left = (superblock_columns * column) >> picture->tile_columns_log2;
			right = (superblock_columns * (column + 1U)) >> picture->tile_columns_log2;
			vp9_put16(table, at, (uint16_t)(right - left));
			vp9_put16(table, at + 2U, (uint16_t)(bottom - top));
			at += VP9_TILE_BYTES;
		}
	}

	/* The two fixed values the decoder is given with every stream. */
	vp9_put16(table, VP9_TILE_FIRST_FIXED_AT, VP9_TILE_FIRST_FIXED);
	vp9_put16(table, VP9_TILE_SECOND_FIXED_AT, VP9_TILE_SECOND_FIXED);
}

/*
 * Reads the counts the decoder returned into the specification's order.
 *
 * table holds NVRTX_NVDEC_VP9_COUNT_BYTES the hardware wrote; each word of
 * it is read once.
 */
void
nvrtx_nvdec_vp9_counts(
	const uint8_t *table,
	struct drv_gpu_vp9_counts *counts)
{
	/* The inter modes, whose counts the decoder keeps by the nodes of their tree. */
	vp9_counts_inter_modes(table, counts);

	/* The modes of blocks, the filter and the references. */
	vp9_get_words(&counts->y_mode[0][0], table, VP9_COUNT_Y_AT, sizeof(counts->y_mode) / 4U);
	vp9_get_words(&counts->uv_mode[0][0], table, VP9_COUNT_UV_AT, sizeof(counts->uv_mode) / 4U);
	vp9_get_words(&counts->partition[0][0], table, VP9_COUNT_PARTITION_AT, sizeof(counts->partition) / 4U);
	vp9_get_words(&counts->filter[0][0], table, VP9_COUNT_FILTER_AT, sizeof(counts->filter) / 4U);
	vp9_get_words(&counts->inter[0][0], table, VP9_COUNT_INTER_AT, sizeof(counts->inter) / 4U);
	vp9_get_words(&counts->compound[0][0], table, VP9_COUNT_COMPOUND_AT, sizeof(counts->compound) / 4U);
	vp9_get_words(&counts->single_reference[0][0][0], table, VP9_COUNT_SINGLE_REFERENCE_AT, sizeof(counts->single_reference) / 4U);
	vp9_get_words(&counts->compound_reference[0][0], table, VP9_COUNT_COMPOUND_REFERENCE_AT, sizeof(counts->compound_reference) / 4U);

	/* The transform sizes and the skip. */
	vp9_get_words(&counts->transform32[0][0], table, VP9_COUNT_TRANSFORM32_AT, sizeof(counts->transform32) / 4U);
	vp9_get_words(&counts->transform16[0][0], table, VP9_COUNT_TRANSFORM16_AT, sizeof(counts->transform16) / 4U);
	vp9_get_words(&counts->transform8[0][0], table, VP9_COUNT_TRANSFORM8_AT, sizeof(counts->transform8) / 4U);
	vp9_get_words(&counts->skip[0][0], table, VP9_COUNT_SKIP_AT, sizeof(counts->skip) / 4U);

	/* The motion vectors. */
	vp9_get_words(&counts->motion_joint[0], table, VP9_COUNT_MOTION_JOINT_AT, sizeof(counts->motion_joint) / 4U);
	vp9_get_words(&counts->motion_sign[0][0], table, VP9_COUNT_MOTION_SIGN_AT, sizeof(counts->motion_sign) / 4U);
	vp9_get_words(&counts->motion_class[0][0], table, VP9_COUNT_MOTION_CLASS_AT, sizeof(counts->motion_class) / 4U);
	vp9_get_words(&counts->motion_class0[0][0], table, VP9_COUNT_MOTION_CLASS0_AT, sizeof(counts->motion_class0) / 4U);
	vp9_get_words(&counts->motion_bits[0][0][0], table, VP9_COUNT_MOTION_BITS_AT, sizeof(counts->motion_bits) / 4U);
	vp9_get_words(&counts->motion_class0_fraction[0][0][0], table, VP9_COUNT_CLASS0_FRACTION_AT, sizeof(counts->motion_class0_fraction) / 4U);
	vp9_get_words(&counts->motion_fraction[0][0], table, VP9_COUNT_MOTION_FRACTION_AT, sizeof(counts->motion_fraction) / 4U);
	vp9_get_words(&counts->motion_class0_high[0][0], table, VP9_COUNT_CLASS0_HIGH_AT, sizeof(counts->motion_class0_high) / 4U);
	vp9_get_words(&counts->motion_high[0][0], table, VP9_COUNT_MOTION_HIGH_AT, sizeof(counts->motion_high) / 4U);

	/* The coefficients. */
	vp9_counts_coefficients(table, counts);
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

/* Writes lists of nine mode probabilities: the first eight of each at at, its ninth at last_at. */
static void
vp9_put_modes(
	uint8_t *table,
	size_t at,
	size_t last_at,
	const uint8_t (*modes)[9],
	uint32_t count)
{
	uint32_t index;

	/* Each list in its two places. */
	for (index = 0U; index < count; index++) {
		vp9_copy(table + at + (size_t)index * 8U, modes[index], 8U);
		table[last_at + index] = modes[index][8];
	}
}

/* Writes lists of three probabilities, four bytes each with the fourth left zero. */
static void
vp9_put_lists(
	uint8_t *table,
	size_t at,
	const uint8_t (*lists)[3],
	uint32_t count)
{
	uint32_t index;

	/* Each list in its four bytes. */
	for (index = 0U; index < count; index++)
		vp9_copy(table + at + (size_t)index * VP9_PROB_LIST_BYTES, lists[index], 3U);
}

/* Writes the coefficient probabilities of the four transform sizes in the order of their indices. */
static void
vp9_put_coefficients(
	uint8_t *table,
	const struct drv_gpu_vp9_probabilities *probabilities)
{
	uint32_t size;
	uint32_t block;
	uint32_t inter;
	uint32_t band;
	size_t at;

	/* The contexts of each band are a run of lists. */
	at = VP9_PROB_COEFFICIENT_AT;
	for (size = 0U; size < 4U; size++) {
		for (block = 0U; block < 2U; block++) {
			for (inter = 0U; inter < 2U; inter++) {
				for (band = 0U; band < 6U; band++) {
					vp9_put_lists(table, at, probabilities->coefficient[size][block][inter][band], 6U);
					at += 6U * VP9_PROB_LIST_BYTES;
				}
			}
		}
	}
}

/*
 * Reads the inter modes' counts.  The decoder counts the two ways at each
 * node of the tree: whether a mode is zero, then nearest, then near or new.
 */
static void
vp9_counts_inter_modes(
	const uint8_t *table,
	struct drv_gpu_vp9_counts *counts)
{
	uint32_t index;
	size_t at;

	/* Each context's nodes into the specification's nearest, near, zero and new. */
	for (index = 0U; index < 7U; index++) {
		at = VP9_COUNT_INTER_MODE_AT + (size_t)index * VP9_COUNT_INTER_MODE_BYTES;
		counts->inter_mode[index][0] = nvrtx_get32(table, at + 8U);
		counts->inter_mode[index][1] = nvrtx_get32(table, at + 16U);
		counts->inter_mode[index][2] = nvrtx_get32(table, at + 0U);
		counts->inter_mode[index][3] = nvrtx_get32(table, at + 20U);
	}
}

/*
 * Reads the coefficients' counts.  The decoder counts for each context zero,
 * one, more than one and the end of the block, and apart from them how often
 * it decided whether the block ended; the blocks that went on are the
 * decisions that were not the end.
 */
static void
vp9_counts_coefficients(
	const uint8_t *table,
	struct drv_gpu_vp9_counts *counts)
{
	uint32_t *token;
	uint32_t *more;
	uint32_t size;
	uint32_t context;
	uint32_t ended;
	uint32_t decisions;
	uint32_t went_on;
	size_t at;
	size_t decision_at;

	/* Each size's contexts lie in the same order in both, after one another. */
	for (size = 0U; size < 4U; size++) {
		token = &counts->token[size][0][0][0][0][0];
		more = &counts->more_coefficients[size][0][0][0][0][0];
		for (context = 0U; context < VP9_COUNT_CONTEXTS; context++) {
			/* The counts of zero, one and more than one. */
			at = VP9_COUNT_TOKEN_AT + (size_t)size * VP9_COUNT_TOKEN_SIZE_BYTES + (size_t)context * VP9_COUNT_TOKEN_BYTES;
			vp9_get_words(token + (size_t)context * 3U, table, at, 3U);

			/* The ends of blocks and the decisions, which hardware could make disagree. */
			ended = nvrtx_get32(table, at + 12U);
			decision_at = VP9_COUNT_DECISIONS_AT + (size_t)size * VP9_COUNT_DECISION_SIZE_BYTES + (size_t)context * 4U;
			decisions = nvrtx_get32(table, decision_at);
			went_on = 0U;
			if (decisions > ended)
				went_on = decisions - ended;

			more[context * 2U] = ended;
			more[context * 2U + 1U] = went_on;
		}
	}
}

/* Reads count little-endian words of the table. */
static void
vp9_get_words(
	uint32_t *words,
	const uint8_t *table,
	size_t at,
	size_t count)
{
	size_t index;

	/* Every word. */
	for (index = 0U; index < count; index++)
		words[index] = nvrtx_get32(table, at + index * 4U);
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

/* Copies a run of bytes. */
static void
vp9_copy(
	uint8_t *bytes,
	const uint8_t *from,
	size_t length)
{
	size_t index;

	/* Every byte. */
	for (index = 0U; index < length; index++)
		bytes[index] = from[index];
}

/* Sets a run of bytes to one value. */
static void
vp9_fill(
	uint8_t *bytes,
	size_t length,
	uint8_t value)
{
	size_t index;

	/* Every byte. */
	for (index = 0U; index < length; index++)
		bytes[index] = value;
}
