/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The state of a VP9 decode on Intel's decoder (see vp9-hcp.h).
 *
 * The decoder adapts the probabilities of a frame context itself and writes
 * them back.  The driver writes the defaults, replaces the part an intra
 * picture reads with the fixed probabilities and puts it back after, picks
 * which motion vector buffer is written, and says when the segment map must
 * be zeroed.  A mistake here does not fail: the picture is simply wrong.
 *
 * Procedure referenced: VP9 Bitstream & Decoding Process Specification
 * v0.6, sections 6.1.2, 6.2 and 7.2 (the contexts a frame resets, loads and
 * saves, the previous segment map and the previous motion vectors).
 */

#include "vp9-hcp.h"

#include <stdint.h>

/* The side of the largest block, in samples, and the bytes the sizes are counted in. */
#define VP9_HCP_SUPERBLOCK		64U
#define VP9_HCP_UNIT			64U

/* The sizes are made whole pages. */
#define VP9_HCP_PAGE			4096U

/* The bytes of the binding that holds the four contexts. */
#define VP9_HCP_CONTEXTS_BYTES		16384U

/*
 * Where each table of the probabilities lies in a context.  The positions
 * not listed stay zero.
 *
 * Values referenced: Intel Tiger Lake PRM Volume 2a, HCP_PIPE_BUF_ADDR_STATE
 * and the VP9 probability buffer, and Intel media-driver intel-media-25.4.4
 * codechal_decode_vp9.cpp (ContextBufferInit, CtxBufDiffInit: the order of
 * the tables).
 */
#define VP9_HCP_TRANSFORM8		0U
#define VP9_HCP_TRANSFORM16		2U
#define VP9_HCP_TRANSFORM32		6U
#define VP9_HCP_COEFFICIENT		64U
#define VP9_HCP_SKIP			1664U
#define VP9_HCP_INTER_MODE		1667U
#define VP9_HCP_FILTER			1688U
#define VP9_HCP_INTER			1696U
#define VP9_HCP_COMPOUND		1700U
#define VP9_HCP_SINGLE_REFERENCE	1705U
#define VP9_HCP_COMPOUND_REFERENCE	1715U
#define VP9_HCP_Y_MODE			1720U
#define VP9_HCP_PARTITION		1756U
#define VP9_HCP_MOTION_JOINT		1804U
#define VP9_HCP_MOTION_CLASSES		1807U
#define VP9_HCP_MOTION_FRACTIONS	1851U
#define VP9_HCP_MOTION_HIGH		1869U
#define VP9_HCP_UV_MODE			1920U
#define VP9_HCP_TREE			2010U
#define VP9_HCP_PREDICTION		2017U

/* The bytes of the two motion vector components' parts, one component after the other. */
#define VP9_HCP_MOTION_CLASS_BYTES	22U
#define VP9_HCP_MOTION_FRACTION_BYTES	9U
#define VP9_HCP_MOTION_HIGH_BYTES	2U

/* The segment map probabilities a picture has, and the value that codes nothing. */
#define VP9_HCP_TREE_PROBABILITIES	7U
#define VP9_HCP_PREDICTION_PROBABILITIES	3U
#define VP9_HCP_PROBABILITY_MAX		255U

/* The transform sizes, the bands of a coefficient table and the contexts of band 0 and of the others. */
#define VP9_HCP_TRANSFORM_SIZES		4U
#define VP9_HCP_PLANES			2U
#define VP9_HCP_PREDICTIONS		2U
#define VP9_HCP_BANDS			6U
#define VP9_HCP_BAND0_CONTEXTS		3U
#define VP9_HCP_CONTEXTS_PER_BAND	6U
#define VP9_HCP_NODES			3U

/* The values of reset_context that reset one context or all of them. */
#define VP9_HCP_RESET_ONE		2U
#define VP9_HCP_RESET_ALL		3U

/* The contexts a session keeps, and the context an intra picture uses. */
#define VP9_HCP_FRAME_CONTEXTS		4U
#define VP9_HCP_INTRA_CONTEXT		0U

/* The slot numbers a lost picture may name. */
#define VP9_HCP_SLOT_END		((int32_t)DRV_GPU_VP9_SLOTS)

/*
 * The fields of the two commands' dwords.
 *
 * Values referenced: Intel Tiger Lake PRM Volume 2a (HCP_VP9_PIC_STATE,
 * HCP_VP9_SEGMENT_STATE).
 */
#define VP9_HCP_PIC_HEIGHT_SHIFT	16U
#define VP9_HCP_PIC_NOT_KEY		(1U << 0)
#define VP9_HCP_PIC_ADAPT		(1U << 1)
#define VP9_HCP_PIC_INTRA_ONLY		(1U << 2)
#define VP9_HCP_PIC_HIGH_PRECISION	(1U << 3)
#define VP9_HCP_PIC_FILTER_SHIFT	4U
#define VP9_HCP_PIC_SIGN_BIAS_SHIFT	7U
#define VP9_HCP_PIC_USE_MOTION		(1U << 10)
#define VP9_HCP_PIC_LAST_NOT_KEY	(1U << 13)
#define VP9_HCP_PIC_REFRESH_CONTEXT	(1U << 14)
#define VP9_HCP_PIC_ERROR_RESILIENT	(1U << 15)
#define VP9_HCP_PIC_PARALLEL		(1U << 16)
#define VP9_HCP_PIC_LEVEL_SHIFT		17U
#define VP9_HCP_PIC_SHARPNESS_SHIFT	23U
#define VP9_HCP_PIC_SEGMENTATION	(1U << 26)
#define VP9_HCP_PIC_SEGMENT_WRITE	(1U << 27)
#define VP9_HCP_PIC_SEGMENT_TEMPORAL	(1U << 28)
#define VP9_HCP_PIC_LOSSLESS		(1U << 29)
#define VP9_HCP_PIC_MAP_UPDATE		(1U << 30)
#define VP9_HCP_PIC_MAP_READ		(1U << 31)
#define VP9_HCP_PIC_TILE_ROWS_SHIFT	8U
#define VP9_HCP_PIC_DEPTH_SHIFT		24U
#define VP9_HCP_PIC_PROFILE_SHIFT	28U
#define VP9_HCP_PIC_COMPRESSED_SHIFT	16U
#define VP9_HCP_PIC_SCALE_SHIFT		16U
#define VP9_HCP_PIC_LAST_DWORD		(1U << 1)
#define VP9_HCP_SEGMENT_NUMBER_MASK	7U
#define VP9_HCP_SEGMENT_SKIP		(1U << 0)
#define VP9_HCP_SEGMENT_REFERENCE_SHIFT	1U
#define VP9_HCP_SEGMENT_REFERENCE_MASK	3U
#define VP9_HCP_SEGMENT_REFERENCE_ON	(1U << 3)
#define VP9_HCP_LEVEL_MASK		0x3fU
#define VP9_HCP_AC_SHIFT		16U
#define VP9_HCP_QUANTIZER_MAX		255

static uint32_t vp9_hcp_superblocks(uint32_t side);
static void vp9_hcp_zero(uint8_t *bytes, unsigned count);
static void vp9_hcp_copy(uint8_t *to, const uint8_t *from, unsigned count);
static void vp9_hcp_default_context(uint8_t *context);
static void vp9_hcp_default_coefficients(uint8_t *context);
static void vp9_hcp_default_modes(uint8_t *context);
static void vp9_hcp_default_motion(uint8_t *context);
static void vp9_hcp_intra_modes(uint8_t *context);
static void vp9_hcp_segment_probabilities(const struct drv_gpu_vp9_picture *picture, uint8_t *context);
static void vp9_hcp_reset_contexts(const struct drv_gpu_vp9_picture *picture, uint32_t needs_reset, uint8_t *contexts);
static uint32_t vp9_hcp_flags(const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_hcp_frame *frame);
static uint32_t vp9_hcp_levels(const struct drv_gpu_vp9_picture *picture, unsigned segment, unsigned first);
static uint32_t vp9_hcp_quantizers(int32_t dc, int32_t ac);
static int32_t vp9_hcp_index(int32_t value);

/*
 * Puts the state of a session before its first picture: no slot holds a
 * picture and the contexts must be written.
 */
void
drv_gpu_vp9_hcp_reset(
	struct drv_gpu_vp9_hcp *state)
{
	/* Nothing is known, so the first picture writes the contexts and zeroes the map. */
	vp9_hcp_zero((uint8_t *)state, sizeof(*state));
	state->needs_reset = 1U;
}

/*
 * Reports the bytes of one binding's memory for the session's largest
 * picture.
 *
 * Values referenced: Intel media-driver intel-media-25.4.4
 * media_softlet/agnostic/common/hw/vdbox/mhw_vdbox_hcp_impl.h
 * (GetVP9BufSize: the 4:2:0 sizes above eight bits).  The deblocking
 * buffers take those sizes, which are twice the eight-bit ones.
 */
uint64_t
drv_gpu_vp9_hcp_bytes(
	unsigned binding,
	uint32_t width,
	uint32_t height)
{
	uint64_t width_blocks;
	uint64_t height_blocks;
	uint64_t units;
	uint64_t bytes;

	/* The contexts do not depend on the picture's size. */
	if (binding == DRV_GPU_VP9_HCP_CONTEXTS)
		return VP9_HCP_CONTEXTS_BYTES;

	/* The picture in superblocks. */
	width_blocks = vp9_hcp_superblocks(width);
	height_blocks = vp9_hcp_superblocks(height);

	/* Each binding's size in 64-byte units. */
	switch (binding) {
	case DRV_GPU_VP9_HCP_DEBLOCK_LINE:
	case DRV_GPU_VP9_HCP_DEBLOCK_TILE:
		units = width_blocks * 36U;
		break;
	case DRV_GPU_VP9_HCP_DEBLOCK_COLUMN:
		units = height_blocks * 34U;
		break;
	case DRV_GPU_VP9_HCP_METADATA_LINE:
	case DRV_GPU_VP9_HCP_METADATA_TILE:
		units = width_blocks * 5U;
		break;
	case DRV_GPU_VP9_HCP_METADATA_COLUMN:
		units = height_blocks * 5U;
		break;
	case DRV_GPU_VP9_HCP_HVD_LINE:
	case DRV_GPU_VP9_HCP_HVD_TILE:
		units = width_blocks;
		break;
	case DRV_GPU_VP9_HCP_MOTION:
	case DRV_GPU_VP9_HCP_MOTION + 1U:
		units = width_blocks * height_blocks * 9U;
		break;
	case DRV_GPU_VP9_HCP_SEGMENT_MAP:
		units = width_blocks * height_blocks;
		break;
	default:
		return 0U;
	}

	/* The units in bytes, made whole pages. */
	bytes = units * VP9_HCP_UNIT;
	return (bytes + VP9_HCP_PAGE - 1U) & ~((uint64_t)VP9_HCP_PAGE - 1U);
}

/*
 * Prepares the contexts for a picture and decides what it does.
 */
void
drv_gpu_vp9_hcp_begin(
	struct drv_gpu_vp9_hcp *state,
	const struct drv_gpu_vp9_picture *picture,
	uint8_t *contexts,
	struct drv_gpu_vp9_hcp_frame *frame)
{
	uint32_t intra;
	uint32_t error;
	uint32_t sized;
	uint32_t segmentation;
	uint32_t map;
	uint32_t temporal;
	uint32_t previous;
	uint8_t *context;

	/* What kind of picture it is. */
	intra = 0U;
	if ((picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY)) != 0U)
		intra = 1U;
	error = 0U;
	if ((picture->flags & DRV_GPU_VP9_ERROR_RESILIENT) != 0U)
		error = 1U;

	/* An intra or error resilient picture uses the first context, any other the one its header names. */
	frame->intra = intra;
	frame->context = picture->context;
	if (intra != 0U || error != 0U)
		frame->context = VP9_HCP_INTRA_CONTEXT;
	frame->last_key = state->last_key;

	/* The maps and vectors of the last picture fit only a picture of its size. */
	sized = 0U;
	if (state->last_width == picture->width && state->last_height == picture->height)
		sized = 1U;

	/* The segment map starts at zero when nothing before it may be used. */
	frame->clear_map = 0U;
	if (state->needs_reset != 0U || intra != 0U || error != 0U || sized == 0U)
		frame->clear_map = 1U;

	/* The contexts the picture resets to the defaults. */
	vp9_hcp_reset_contexts(picture, state->needs_reset, contexts);

	/*
	 * An intra picture reads fixed probabilities where the first context
	 * holds the adapted inter ones, so they are kept aside until it is done.
	 *
	 * Procedure referenced: Intel media-driver intel-media-25.4.4
	 * codechal_decode_vp9.cpp (DetermineInternalBufferUpdate: the decoder
	 * reads an intra picture's fixed probabilities from the same buffer).
	 */
	if (intra != 0U) {
		context = contexts + VP9_HCP_INTRA_CONTEXT * DRV_GPU_VP9_HCP_CONTEXT_STRIDE;
		vp9_hcp_copy(state->saved, context + DRV_GPU_VP9_HCP_INTER_OFFSET, DRV_GPU_VP9_HCP_INTER_BYTES);
		vp9_hcp_intra_modes(context);
	}

	/* The segment map's probabilities of the picture, in the context it reads. */
	context = contexts + frame->context * DRV_GPU_VP9_HCP_CONTEXT_STRIDE;
	vp9_hcp_segment_probabilities(picture, context);

	/* What the picture does with the segment map. */
	segmentation = picture->flags & DRV_GPU_VP9_SEGMENTATION;
	map = picture->flags & DRV_GPU_VP9_SEGMENT_MAP;
	temporal = picture->flags & DRV_GPU_VP9_SEGMENT_TEMPORAL;
	frame->write_map = 0U;
	if (segmentation != 0U && map != 0U)
		frame->write_map = 1U;
	frame->read_map = 0U;
	if (frame->clear_map != 0U) {
		frame->read_map = 1U;
	} else if (segmentation != 0U && (map == 0U || temporal != 0U)) {
		frame->read_map = 1U;
	}

	/* The motion vectors of the last picture are used only when it left ones of this size and kind. */
	previous = picture->flags & DRV_GPU_VP9_PREVIOUS_MOTION;
	frame->use_motion = 0U;
	if (previous != 0U &&
	    intra == 0U &&
	    error == 0U &&
	    state->needs_reset == 0U &&
	    sized != 0U &&
	    state->last_intra == 0U)
		frame->use_motion = 1U;

	/* One binding is written, the other holds the last inter picture's. */
	frame->motion_write = DRV_GPU_VP9_HCP_MOTION + state->motion;
	frame->motion_read = DRV_GPU_VP9_HCP_MOTION + (state->motion ^ 1U);
}

/*
 * Restores what an intra picture replaced and records the picture that was
 * decoded.
 */
void
drv_gpu_vp9_hcp_end(
	struct drv_gpu_vp9_hcp *state,
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_hcp_frame *frame,
	uint8_t *contexts)
{
	uint8_t *context;

	/* The inter probabilities of the first context come back. */
	if (frame->intra != 0U) {
		context = contexts + VP9_HCP_INTRA_CONTEXT * DRV_GPU_VP9_HCP_CONTEXT_STRIDE;
		vp9_hcp_copy(context + DRV_GPU_VP9_HCP_INTER_OFFSET, state->saved, DRV_GPU_VP9_HCP_INTER_BYTES);
	}

	/* The output slot holds the picture. */
	drv_gpu_vp9_slots_done(state->slots, picture);

	/* The picture the next one follows. */
	state->last_width = picture->width;
	state->last_height = picture->height;
	state->last_key = 0U;
	if ((picture->flags & DRV_GPU_VP9_KEY) != 0U)
		state->last_key = 1U;
	state->last_intra = frame->intra;

	/* An intra picture writes no vectors the next one reads. */
	if (frame->intra == 0U)
		state->motion ^= 1U;

	/* The contexts and the map are usable from here. */
	state->needs_reset = 0U;
}

/*
 * Records that a picture was not decoded: the contexts are not trusted and
 * its slot holds nothing.
 */
void
drv_gpu_vp9_hcp_lost(
	struct drv_gpu_vp9_hcp *state,
	int32_t setup)
{
	/* The next picture writes the contexts anew, so they are not put back. */
	state->needs_reset = 1U;

	/* A slot the command named no longer holds a picture. */
	if (setup >= 0 && setup < VP9_HCP_SLOT_END)
		state->slots[setup].valid = 0U;
}

/*
 * Writes the dwords of the picture state.
 */
void
drv_gpu_vp9_hcp_picture_state(
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_hcp_frame *frame,
	uint32_t *dwords)
{
	const struct drv_gpu_vp9_reference *reference;
	uint32_t width;
	uint32_t height;
	uint32_t horizontal;
	uint32_t vertical;
	unsigned index;

	/* Every field not written is zero, the header's place among them. */
	for (index = 0U; index < DRV_GPU_VP9_HCP_PICTURE_DWORDS; index++)
		dwords[index] = 0U;

	/* The frame in whole 8 sample blocks, less one each way. */
	width = (picture->width + 7U) & ~7U;
	height = (picture->height + 7U) & ~7U;
	dwords[1] = (width - 1U) | ((height - 1U) << VP9_HCP_PIC_HEIGHT_SHIFT);

	/* The flags of the frame. */
	dwords[2] = vp9_hcp_flags(picture, frame);

	/* The tiles, the depth and the profile. */
	dwords[3] = picture->tile_columns_log2 |
	    (picture->tile_rows_log2 << VP9_HCP_PIC_TILE_ROWS_SHIFT) |
	    ((picture->bit_depth - 8U) << VP9_HCP_PIC_DEPTH_SHIFT) |
	    (picture->profile << VP9_HCP_PIC_PROFILE_SHIFT);

	/* An intra picture names no reference; the others give each one's scale and size, not rounded. */
	if (frame->intra == 0U) {
		for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
			reference = &picture->reference[index];

			/* The scales from the frame to the reference, horizontal in the high half. */
			horizontal = drv_gpu_vp9_scale(reference->width, picture->width);
			vertical = drv_gpu_vp9_scale(reference->height, picture->height);
			dwords[4U + index] = (horizontal << VP9_HCP_PIC_SCALE_SHIFT) | vertical;

			/* The reference's size, less one each way. */
			dwords[7U + index] = (reference->width - 1U) | ((reference->height - 1U) << VP9_HCP_PIC_HEIGHT_SHIFT);
		}
	}

	/* The lengths of the two headers. */
	dwords[10] = (picture->compressed_offset - picture->header_offset) |
	    ((picture->tiles_offset - picture->compressed_offset) << VP9_HCP_PIC_COMPRESSED_SHIFT);
	dwords[11] = VP9_HCP_PIC_LAST_DWORD;
}

/*
 * Writes the dwords of one segment's state.
 */
void
drv_gpu_vp9_hcp_segment_state(
	const struct drv_gpu_vp9_picture *picture,
	unsigned segment,
	uint32_t *dwords)
{
	uint32_t skip;
	uint32_t referenced;
	uint32_t value;
	uint32_t quantizer;
	int32_t index;
	unsigned dword;

	/* Every field not written is zero, the header's place among them. */
	for (dword = 0U; dword < DRV_GPU_VP9_HCP_SEGMENT_DWORDS; dword++)
		dwords[dword] = 0U;

	/* The segment's number. */
	dwords[1] = (uint32_t)segment & VP9_HCP_SEGMENT_NUMBER_MASK;

	/* The segment's skip and reference features, only of a frame that uses segments. */
	if ((picture->flags & DRV_GPU_VP9_SEGMENTATION) != 0U) {
		skip = picture->segment_enabled[segment] & (1U << DRV_GPU_VP9_FEATURE_SKIP);
		if (skip != 0U)
			dwords[2] |= VP9_HCP_SEGMENT_SKIP;
		referenced = picture->segment_enabled[segment] & (1U << DRV_GPU_VP9_FEATURE_REFERENCE);
		if (referenced != 0U) {
			value = (uint32_t)picture->segment_value[segment][DRV_GPU_VP9_FEATURE_REFERENCE] & VP9_HCP_SEGMENT_REFERENCE_MASK;
			dwords[2] |= (value << VP9_HCP_SEGMENT_REFERENCE_SHIFT) | VP9_HCP_SEGMENT_REFERENCE_ON;
		}
	}

	/* The loop filter levels of the intra and last references, then of golden and altref. */
	dwords[3] = vp9_hcp_levels(picture, segment, 0U);
	dwords[4] = vp9_hcp_levels(picture, segment, 2U);

	/* The luma quantizers, then the chroma ones, of the segment's index with the frame's offsets. */
	quantizer = drv_gpu_vp9_segment_quantizer(picture, segment);
	index = (int32_t)quantizer;
	dwords[5] = vp9_hcp_quantizers(index + picture->delta_y_dc, index);
	dwords[6] = vp9_hcp_quantizers(index + picture->delta_uv_dc, index + picture->delta_uv_ac);
}

/* The superblocks a side of a picture takes, rounded up. */
static uint32_t
vp9_hcp_superblocks(
	uint32_t side)
{
	/* Up to the next whole block. */
	return (side + VP9_HCP_SUPERBLOCK - 1U) / VP9_HCP_SUPERBLOCK;
}

/* Sets count bytes to zero. */
static void
vp9_hcp_zero(
	uint8_t *bytes,
	unsigned count)
{
	unsigned index;

	/* One byte at a time. */
	for (index = 0U; index < count; index++)
		bytes[index] = 0U;
}

/* Copies count bytes between buffers that do not overlap. */
static void
vp9_hcp_copy(
	uint8_t *to,
	const uint8_t *from,
	unsigned count)
{
	unsigned index;

	/* One byte at a time. */
	for (index = 0U; index < count; index++)
		to[index] = from[index];
}

/* Writes a context as the defaults have it, in the inter form; its segment map probabilities are zero. */
static void
vp9_hcp_default_context(
	uint8_t *context)
{
	const struct drv_gpu_vp9_probabilities *table;

	table = &drv_gpu_vp9_default_probabilities;

	/* What is not written below stays zero. */
	vp9_hcp_zero(context, DRV_GPU_VP9_HCP_CONTEXT_BYTES);

	/* The transform sizes. */
	vp9_hcp_copy(context + VP9_HCP_TRANSFORM8, (const uint8_t *)table->transform8, sizeof(table->transform8));
	vp9_hcp_copy(context + VP9_HCP_TRANSFORM16, (const uint8_t *)table->transform16, sizeof(table->transform16));
	vp9_hcp_copy(context + VP9_HCP_TRANSFORM32, (const uint8_t *)table->transform32, sizeof(table->transform32));

	/* The coefficients, the block's modes and the motion vectors. */
	vp9_hcp_default_coefficients(context);
	vp9_hcp_default_modes(context);
	vp9_hcp_default_motion(context);
}

/*
 * Writes the coefficient tables of the four transform sizes, one after the
 * other, each packed: band 0 has three contexts, the others six.
 */
static void
vp9_hcp_default_coefficients(
	uint8_t *context)
{
	const struct drv_gpu_vp9_probabilities *table;
	uint32_t size;
	uint32_t plane;
	uint32_t prediction;
	uint32_t band;
	uint32_t contexts;
	uint32_t row;
	uint32_t position;

	table = &drv_gpu_vp9_default_probabilities;
	position = VP9_HCP_COEFFICIENT;

	/* Each size, plane, prediction, band and context, in that order. */
	for (size = 0U; size < VP9_HCP_TRANSFORM_SIZES; size++) {
		for (plane = 0U; plane < VP9_HCP_PLANES; plane++) {
			for (prediction = 0U; prediction < VP9_HCP_PREDICTIONS; prediction++) {
				for (band = 0U; band < VP9_HCP_BANDS; band++) {
					contexts = VP9_HCP_CONTEXTS_PER_BAND;
					if (band == 0U)
						contexts = VP9_HCP_BAND0_CONTEXTS;
					for (row = 0U; row < contexts; row++) {
						vp9_hcp_copy(context + position, table->coefficient[size][plane][prediction][band][row], VP9_HCP_NODES);
						position += VP9_HCP_NODES;
					}
				}
			}
		}
	}
}

/* Writes the block modes of the inter form, the skip probabilities before them among them. */
static void
vp9_hcp_default_modes(
	uint8_t *context)
{
	const struct drv_gpu_vp9_probabilities *table;

	table = &drv_gpu_vp9_default_probabilities;

	/* The skip and inter mode probabilities, the filter and the reference choices. */
	vp9_hcp_copy(context + VP9_HCP_SKIP, table->skip, sizeof(table->skip));
	vp9_hcp_copy(context + VP9_HCP_INTER_MODE, (const uint8_t *)table->inter_mode, sizeof(table->inter_mode));
	vp9_hcp_copy(context + VP9_HCP_FILTER, (const uint8_t *)table->filter, sizeof(table->filter));
	vp9_hcp_copy(context + VP9_HCP_INTER, table->inter, sizeof(table->inter));
	vp9_hcp_copy(context + VP9_HCP_COMPOUND, table->compound, sizeof(table->compound));
	vp9_hcp_copy(context + VP9_HCP_SINGLE_REFERENCE, (const uint8_t *)table->single_reference, sizeof(table->single_reference));
	vp9_hcp_copy(context + VP9_HCP_COMPOUND_REFERENCE, table->compound_reference, sizeof(table->compound_reference));

	/* The intra modes of inter frames and the partitions. */
	vp9_hcp_copy(context + VP9_HCP_Y_MODE, (const uint8_t *)table->y_mode, sizeof(table->y_mode));
	vp9_hcp_copy(context + VP9_HCP_PARTITION, (const uint8_t *)table->partition, sizeof(table->partition));
	vp9_hcp_copy(context + VP9_HCP_UV_MODE, (const uint8_t *)table->uv_mode, sizeof(table->uv_mode));
}

/* Writes the motion vector probabilities: the joint, then each component's parts, the vertical first. */
static void
vp9_hcp_default_motion(
	uint8_t *context)
{
	const struct drv_gpu_vp9_probabilities *table;
	uint8_t *part;
	unsigned component;

	table = &drv_gpu_vp9_default_probabilities;
	vp9_hcp_copy(context + VP9_HCP_MOTION_JOINT, table->motion_joint, sizeof(table->motion_joint));

	/* The sign, class, class 0 and offset bits; the fractions; the high precision bits. */
	for (component = 0U; component < 2U; component++) {
		part = context + VP9_HCP_MOTION_CLASSES + component * VP9_HCP_MOTION_CLASS_BYTES;
		part[0] = table->motion_sign[component];
		vp9_hcp_copy(part + 1, table->motion_class[component], sizeof(table->motion_class[component]));
		part[11] = table->motion_class0[component];
		vp9_hcp_copy(part + 12, table->motion_bits[component], sizeof(table->motion_bits[component]));

		part = context + VP9_HCP_MOTION_FRACTIONS + component * VP9_HCP_MOTION_FRACTION_BYTES;
		vp9_hcp_copy(part, (const uint8_t *)table->motion_class0_fraction[component], sizeof(table->motion_class0_fraction[component]));
		vp9_hcp_copy(part + 6, table->motion_fraction[component], sizeof(table->motion_fraction[component]));

		part = context + VP9_HCP_MOTION_HIGH + component * VP9_HCP_MOTION_HIGH_BYTES;
		part[0] = table->motion_class0_high[component];
		part[1] = table->motion_high[component];
	}
}

/*
 * Writes the inter part of a context in the form of an intra picture: the
 * key frame's partitions and chroma modes, and zero everywhere else.
 */
static void
vp9_hcp_intra_modes(
	uint8_t *context)
{
	const struct drv_gpu_vp9_key_probabilities *table;

	table = &drv_gpu_vp9_key_probabilities;

	/* The other tables of the part are not read by an intra picture. */
	vp9_hcp_zero(context + DRV_GPU_VP9_HCP_INTER_OFFSET, DRV_GPU_VP9_HCP_INTER_BYTES);
	vp9_hcp_copy(context + VP9_HCP_PARTITION, (const uint8_t *)table->partition, sizeof(table->partition));
	vp9_hcp_copy(context + VP9_HCP_UV_MODE, (const uint8_t *)table->uv_mode, sizeof(table->uv_mode));
}

/* Writes the picture's ten segment map probabilities into a context, all 255 when no map is coded. */
static void
vp9_hcp_segment_probabilities(
	const struct drv_gpu_vp9_picture *picture,
	uint8_t *context)
{
	uint32_t segmentation;
	uint32_t map;
	unsigned index;

	/* A frame without a coded map has no probabilities of its own. */
	segmentation = picture->flags & DRV_GPU_VP9_SEGMENTATION;
	map = picture->flags & DRV_GPU_VP9_SEGMENT_MAP;
	if (segmentation == 0U || map == 0U) {
		for (index = 0U; index < VP9_HCP_TREE_PROBABILITIES; index++)
			context[VP9_HCP_TREE + index] = VP9_HCP_PROBABILITY_MAX;
		for (index = 0U; index < VP9_HCP_PREDICTION_PROBABILITIES; index++)
			context[VP9_HCP_PREDICTION + index] = VP9_HCP_PROBABILITY_MAX;
		return;
	}

	/* The tree's probabilities, then the prediction's. */
	vp9_hcp_copy(context + VP9_HCP_TREE, picture->tree_probability, VP9_HCP_TREE_PROBABILITIES);
	vp9_hcp_copy(context + VP9_HCP_PREDICTION, picture->prediction_probability, VP9_HCP_PREDICTION_PROBABILITIES);
}

/*
 * Resets the contexts a picture asks to reset: all of them after a loss, on
 * a key or error resilient picture or an intra-only picture that resets all,
 * one of them on an intra-only picture that resets its own.
 */
static void
vp9_hcp_reset_contexts(
	const struct drv_gpu_vp9_picture *picture,
	uint32_t needs_reset,
	uint8_t *contexts)
{
	uint32_t all;
	uint32_t intra_only;
	uint32_t index;

	/* Whether every context is written. */
	intra_only = picture->flags & DRV_GPU_VP9_INTRA_ONLY;
	all = 0U;
	if (needs_reset != 0U) {
		all = 1U;
	} else if ((picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_ERROR_RESILIENT)) != 0U) {
		all = 1U;
	} else if (intra_only != 0U && picture->reset_context == VP9_HCP_RESET_ALL) {
		all = 1U;
	}

	/* The four contexts. */
	if (all != 0U) {
		for (index = 0U; index < VP9_HCP_FRAME_CONTEXTS; index++)
			vp9_hcp_default_context(contexts + index * DRV_GPU_VP9_HCP_CONTEXT_STRIDE);
		return;
	}

	/* The one context the header names. */
	if (intra_only != 0U && picture->reset_context == VP9_HCP_RESET_ONE)
		vp9_hcp_default_context(contexts + picture->context * DRV_GPU_VP9_HCP_CONTEXT_STRIDE);
}

/* The second dword of the picture state: the frame's flags and filter settings. */
static uint32_t
vp9_hcp_flags(
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_hcp_frame *frame)
{
	uint32_t flags;
	uint32_t word;
	uint32_t lossless;

	flags = picture->flags;
	word = 0U;

	/* The frame type and whether the context adapts from this frame's counts. */
	if ((flags & DRV_GPU_VP9_KEY) == 0U)
		word |= VP9_HCP_PIC_NOT_KEY;
	if ((flags & (DRV_GPU_VP9_ERROR_RESILIENT | DRV_GPU_VP9_PARALLEL)) == 0U)
		word |= VP9_HCP_PIC_ADAPT;
	if ((flags & DRV_GPU_VP9_INTRA_ONLY) != 0U)
		word |= VP9_HCP_PIC_INTRA_ONLY;

	/* What only an inter picture reads. */
	if (frame->intra == 0U) {
		if ((flags & DRV_GPU_VP9_HIGH_PRECISION) != 0U)
			word |= VP9_HCP_PIC_HIGH_PRECISION;
		word |= picture->filter << VP9_HCP_PIC_FILTER_SHIFT;
		word |= (picture->sign_bias >> 1) << VP9_HCP_PIC_SIGN_BIAS_SHIFT;
		if (frame->use_motion != 0U)
			word |= VP9_HCP_PIC_USE_MOTION;
		if (frame->last_key == 0U)
			word |= VP9_HCP_PIC_LAST_NOT_KEY;
		if (frame->write_map != 0U && (flags & DRV_GPU_VP9_SEGMENT_TEMPORAL) != 0U)
			word |= VP9_HCP_PIC_SEGMENT_TEMPORAL;
	}

	/* The context's use and the loop filter. */
	if ((flags & DRV_GPU_VP9_REFRESH_CONTEXT) != 0U)
		word |= VP9_HCP_PIC_REFRESH_CONTEXT;
	if ((flags & DRV_GPU_VP9_ERROR_RESILIENT) != 0U)
		word |= VP9_HCP_PIC_ERROR_RESILIENT;
	if ((flags & DRV_GPU_VP9_PARALLEL) != 0U)
		word |= VP9_HCP_PIC_PARALLEL;
	word |= picture->loop_level << VP9_HCP_PIC_LEVEL_SHIFT;
	word |= picture->loop_sharpness << VP9_HCP_PIC_SHARPNESS_SHIFT;

	/* The segments, lossless coding and the map. */
	if ((flags & DRV_GPU_VP9_SEGMENTATION) != 0U)
		word |= VP9_HCP_PIC_SEGMENTATION;
	if (frame->write_map != 0U)
		word |= VP9_HCP_PIC_SEGMENT_WRITE | VP9_HCP_PIC_MAP_UPDATE;
	lossless = 0U;
	if (picture->quantizer == 0U &&
	    picture->delta_y_dc == 0 &&
	    picture->delta_uv_dc == 0 &&
	    picture->delta_uv_ac == 0)
		lossless = 1U;
	if (lossless != 0U)
		word |= VP9_HCP_PIC_LOSSLESS;
	if (frame->read_map != 0U)
		word |= VP9_HCP_PIC_MAP_READ;

	/* The flags are complete. */
	return word;
}

/* Packs the loop filter levels of two references (first and the next) and their two modes, one byte each. */
static uint32_t
vp9_hcp_levels(
	const struct drv_gpu_vp9_picture *picture,
	unsigned segment,
	unsigned first)
{
	uint32_t word;
	uint32_t level;
	unsigned place;

	/* Bytes 0 to 3: (first, 0), (first, 1), (first + 1, 0), (first + 1, 1). */
	word = 0U;
	for (place = 0U; place < 4U; place++) {
		level = drv_gpu_vp9_loop_level(picture, segment, first + place / 2U, place % 2U);
		word |= (level & VP9_HCP_LEVEL_MASK) << (8U * place);
	}

	/* The four levels. */
	return word;
}

/* Packs a plane's DC and AC quantizers from their indices, each kept inside the tables. */
static uint32_t
vp9_hcp_quantizers(
	int32_t dc,
	int32_t ac)
{
	int32_t dc_index;
	int32_t ac_index;

	/* The indices inside the tables. */
	dc_index = vp9_hcp_index(dc);
	ac_index = vp9_hcp_index(ac);

	/* The DC in the low half, the AC in the high half. */
	return (uint32_t)drv_gpu_vp9_dc_quantizer8[dc_index] | ((uint32_t)drv_gpu_vp9_ac_quantizer8[ac_index] << VP9_HCP_AC_SHIFT);
}

/* Keeps a quantizer index between 0 and 255. */
static int32_t
vp9_hcp_index(
	int32_t value)
{
	/* Below the first entry, above the last, or itself. */
	if (value < 0)
		return 0;
	if (value > VP9_HCP_QUANTIZER_MAX)
		return VP9_HCP_QUANTIZER_MAX;

	/* The index is inside the tables. */
	return value;
}
