/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Cutting a VP9 packet into its frames and reading the uncompressed header
 * of one frame (see vp9-header.h).
 *
 * The bytes are untrusted.  The bit reader refuses to read past the frame
 * and its error stays, so a field read past the end is 0 and the error is
 * tested before the value of any field decides anything that could matter:
 * a slot number is three bits wide and a tile count is checked against the
 * array it indexes.
 */

#include "vp9-header.h"

#include <errno.h>
#include <string.h>

#include "userland/desktop/libmedia/video/vcodec-bitreader.h"

/* The first two bits of every frame and the three bytes of a key or intra-only frame's sync code. */
#define VP9_FRAME_MARKER	2U
#define VP9_SYNC_BYTE_0		0x49U
#define VP9_SYNC_BYTE_1		0x83U
#define VP9_SYNC_BYTE_2		0x42U

/* The color spaces the header names that need their own handling. */
#define VP9_COLOR_BT601		1U
#define VP9_COLOR_RGB		7U

/* The value of a probability that was not coded. */
#define VP9_PROB_UNCODED	255U

/* A tile is 4 to 64 superblocks of 64 samples wide, so at most 2^6 columns. */
#define VP9_SUPERBLOCK_SIZE	64U
#define VP9_TILE_WIDTH_MIN	4U
#define VP9_TILE_WIDTH_MAX	64U
#define VP9_TILE_COLUMNS_LOG2_MAX	6U

/* The bytes that give the size of every tile but the last. */
#define VP9_TILE_SIZE_BYTES	4U

/* The superframe marker's three bits and the mask that picks them from a byte. */
#define VP9_SUPERFRAME_MARKER	0xc0U
#define VP9_SUPERFRAME_MASK	0xe0U

/*
 * The reference frame kinds' loop filter deltas a frame that depends on no
 * earlier one starts from, and the bits and signs of the segmentation
 * features (the alternate quantizer, loop filter, reference and skip).
 *
 * Values referenced: VP9 Bitstream & Decoding Process Specification v0.6,
 * section 6.2.11 (segmentation_feature_bits, segmentation_feature_signed)
 * and section 7.2 (setup_past_independence).
 */
static const int vp9_default_loop_reference[MEDIA_VP9_REFERENCE_KINDS] = { 1, 0, -1, -1 };
static const unsigned vp9_feature_bits[MEDIA_VP9_FEATURES] = { 8U, 6U, 2U, 0U };
static const int vp9_feature_signed[MEDIA_VP9_FEATURES] = { 1, 1, 0, 0 };

/*
 * The filter a two-bit value of the header names, in the numbering a decoder
 * takes.
 *
 * Values referenced: VP9 Bitstream & Decoding Process Specification v0.6,
 * section 6.2.7 (literal_to_type).
 */
static const unsigned vp9_literal_to_filter[4] = { MEDIA_VP9_FILTER_SMOOTH, MEDIA_VP9_FILTER_REGULAR, MEDIA_VP9_FILTER_SHARP, MEDIA_VP9_FILTER_BILINEAR };

/* Static function declarations. */
static int vp9_read_uncompressed(const struct media_vp9_stream *stream, struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static int vp9_read_frame_type(const struct media_vp9_stream *stream, struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static int vp9_read_inter(const struct media_vp9_stream *stream, struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static int vp9_read_sync_code(struct vcodec_bitreader *bits);
static int vp9_read_color_config(struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static void vp9_read_frame_size(struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static void vp9_read_render_size(struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static void vp9_read_frame_size_with_refs(struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static void vp9_read_interpolation_filter(struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static void vp9_setup_values(const struct media_vp9_stream *stream, struct media_vp9_frame *frame);
static void vp9_read_loop_filter(struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static void vp9_read_quantization(struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static int vp9_read_delta_q(struct vcodec_bitreader *bits);
static void vp9_read_segmentation(struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static unsigned vp9_read_prob(struct vcodec_bitreader *bits);
static int vp9_read_signed(struct vcodec_bitreader *bits, unsigned count);
static int vp9_read_tile_info(struct vcodec_bitreader *bits, struct media_vp9_frame *frame);
static int vp9_find_tiles(const unsigned char *data, size_t size, struct media_vp9_frame *frame);
static void vp9_previous_motion(const struct media_vp9_stream *stream, struct media_vp9_frame *frame);

/*
 * Cuts a packet into its frames, by the superframe index at its end if it
 * has one.
 *
 * Procedure referenced: VP9 Bitstream & Decoding Process Specification
 * v0.6, Annex B.
 */
int
media_vp9_split(
	const unsigned char *data,
	size_t size,
	struct media_vp9_piece *pieces,
	unsigned *count)
{
	unsigned char marker;
	size_t frames;
	size_t bytes;
	size_t index;
	size_t payload;
	size_t offset;
	size_t position;
	size_t length;
	size_t i;
	size_t j;

	/* No frame is listed yet. */
	*count = 0U;

	/* An empty packet has no frame. */
	if (data == NULL || size == 0U)
		return EINVAL;

	/* Reads the last byte, which starts and ends an index. */
	marker = data[size - 1U];
	frames = (size_t)(marker & 7U) + 1U;
	bytes = (size_t)((marker >> 3) & 3U) + 1U;
	index = 2U + frames * bytes;

	/* The index is there only when the packet holds it and its first byte matches its last. */
	if ((marker & VP9_SUPERFRAME_MASK) != VP9_SUPERFRAME_MARKER ||
	    size < index ||
	    data[size - index] != marker) {
		pieces[0].offset = 0U;
		pieces[0].size = size;
		*count = 1U;

		/* Succeeded: the packet is one frame. */
		return 0;
	}

	/* Walks the frame sizes, which are little-endian, one after another. */
	payload = size - index;
	position = size - index + 1U;
	offset = 0U;
	for (i = 0U; i < frames; i++) {
		length = 0U;
		for (j = 0U; j < bytes; j++) {
			length |= (size_t)data[position] << (8U * j);
			position++;
		}

		/* Refuses sizes that pass the frames of the packet. */
		if (length > payload - offset)
			return EINVAL;

		/* A size of 0 is no frame. */
		if (length != 0U) {
			pieces[*count].offset = offset;
			pieces[*count].size = length;
			(*count)++;
		}

		/* The next frame follows this one. */
		offset += length;
	}

	/* Succeeded: the index's frames are listed. */
	return 0;
}

/*
 * Reads a frame's header into the arguments a decoder takes, against what the
 * stream carries.
 *
 * Procedure referenced: VP9 Bitstream & Decoding Process Specification
 * v0.6, sections 6.2 and 7.2.
 */
int
media_vp9_header_read(
	const struct media_vp9_stream *stream,
	const unsigned char *data,
	size_t size,
	struct media_vp9_frame *frame)
{
	struct vcodec_bitreader bits;
	size_t header_bytes;
	int error;

	/* A field the header does not carry stays 0. */
	memset(frame, 0, sizeof(*frame));

	/* An empty frame has no header. */
	if (data == NULL || size == 0U)
		return EINVAL;

	/* Reads the fields up to the size of the compressed header. */
	vcodec_bitreader_init(&bits, data, size);
	error = vp9_read_uncompressed(stream, &bits, frame);
	if (error != 0)
		return error;

	/* A frame that only shows a slot has nothing more to read. */
	if (frame->show_existing != 0)
		return 0;

	/* The compressed header starts at the byte after the trailing bits, and is never empty. */
	header_bytes = (bits.position + 7U) / 8U;
	frame->header_size = header_bytes;
	if (frame->compressed_size == 0U || frame->compressed_size > size - header_bytes)
		return EINVAL;

	/* Finds the tiles after the compressed header. */
	error = vp9_find_tiles(data, size, frame);
	if (error != 0)
		return error;

	/* Decides whether the earlier frame's motion vectors may be used. */
	vp9_previous_motion(stream, frame);

	/* Succeeded: the frame's arguments are complete. */
	return 0;
}

/* Reads the uncompressed header's fields, without the tiles that follow it. */
static int
vp9_read_uncompressed(
	const struct media_vp9_stream *stream,
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	uint32_t marker;
	uint32_t low;
	uint32_t high;
	uint32_t reserved;
	uint32_t shown;
	int error;

	/* Reads the frame marker and the profile, whose low bit comes first. */
	marker = vcodec_bitreader_u(bits, 2U);
	low = vcodec_bitreader_u1(bits);
	high = vcodec_bitreader_u1(bits);
	frame->profile = (high << 1) | low;
	if (marker != VP9_FRAME_MARKER)
		return EINVAL;

	/* Profile 3 has a bit that must be 0. */
	if (frame->profile == 3U) {
		reserved = vcodec_bitreader_u1(bits);
		if (reserved != 0U)
			return EINVAL;
	}

	/* A frame that only shows a slot ends with the slot's number. */
	shown = vcodec_bitreader_u1(bits);
	if (shown != 0U) {
		frame->show_existing = 1;
		frame->show_slot = vcodec_bitreader_u(bits, 3U);
		if (bits->error != 0)
			return EINVAL;

		/* There is nothing to show in an empty slot. */
		if (stream->slots[frame->show_slot].present == 0)
			return ENOENT;

		/* Succeeded: the frame shows that slot's picture. */
		return 0;
	}

	/* Reads the frame's type, references, size and format. */
	error = vp9_read_frame_type(stream, bits, frame);
	if (error != 0)
		return error;

	/* Error resilient frames keep no context for later ones. */
	if (frame->error_resilient == 0) {
		frame->refresh_context = (int)vcodec_bitreader_u1(bits);
		frame->parallel = (int)vcodec_bitreader_u1(bits);
	} else {
		frame->refresh_context = 0;
		frame->parallel = 1;
	}

	/* Reads which context of probabilities the frame uses. */
	frame->context = vcodec_bitreader_u(bits, 2U);

	/* A frame that depends on no earlier one starts from the default values. */
	if (frame->key != 0 ||
	    frame->intra_only != 0 ||
	    frame->error_resilient != 0)
		frame->independent = 1;

	/* Sets what the frame's updates change. */
	vp9_setup_values(stream, frame);

	/* Reads the loop filter, the quantizers, the segmentation and the tile layout. */
	vp9_read_loop_filter(bits, frame);
	vp9_read_quantization(bits, frame);
	vp9_read_segmentation(bits, frame);
	error = vp9_read_tile_info(bits, frame);
	if (error != 0)
		return error;

	/* Reads the compressed header's size. */
	frame->compressed_size = vcodec_bitreader_u(bits, 16U);

	/* Refuses a header the frame's bytes cannot hold. */
	if (bits->error != 0)
		return EINVAL;

	/* Succeeded: the header is read. */
	return 0;
}

/* Reads the fields that differ between a key, an intra-only and an inter frame. */
static int
vp9_read_frame_type(
	const struct media_vp9_stream *stream,
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	uint32_t non_key;
	int error;

	/* Reads the flags every frame has. */
	non_key = vcodec_bitreader_u1(bits);
	frame->show = (int)vcodec_bitreader_u1(bits);
	frame->error_resilient = (int)vcodec_bitreader_u1(bits);
	if (non_key == 0U)
		frame->key = 1;

	/* A key frame gives its format and size and refreshes every slot. */
	if (frame->key != 0) {
		error = vp9_read_sync_code(bits);
		if (error != 0)
			return error;

		/* Reads the format of the stream. */
		error = vp9_read_color_config(bits, frame);
		if (error != 0)
			return error;

		/* Reads the frame's size and the size to show it at. */
		vp9_read_frame_size(bits, frame);
		vp9_read_render_size(bits, frame);
		frame->refresh = (1U << MEDIA_VP9_SLOTS) - 1U;

		/* Succeeded. */
		return 0;
	}

	/* Only a hidden frame may be intra-only, and an error resilient one resets no context. */
	if (frame->show == 0)
		frame->intra_only = (int)vcodec_bitreader_u1(bits);

	/* Reads which contexts to reset, unless the frame is error resilient. */
	if (frame->error_resilient == 0)
		frame->reset_context = vcodec_bitreader_u(bits, 2U);

	/* An inter frame takes its references and format from the stream. */
	if (frame->intra_only == 0) {
		error = vp9_read_inter(stream, bits, frame);
		if (error != 0)
			return error;

		/* Succeeded. */
		return 0;
	}

	/* An intra-only frame gives its format, except that profile 0 is always 8 bits, 4:2:0, BT.601. */
	error = vp9_read_sync_code(bits);
	if (error != 0)
		return error;

	/* Profile 0 codes no format here. */
	if (frame->profile > 0U) {
		error = vp9_read_color_config(bits, frame);
		if (error != 0)
			return error;
	} else {
		frame->color_space = VP9_COLOR_BT601;
		frame->subsampling_x = 1U;
		frame->subsampling_y = 1U;
		frame->bit_depth = 8U;
	}

	/* Reads which slots take the frame, and its size. */
	frame->refresh = vcodec_bitreader_u(bits, 8U);
	vp9_read_frame_size(bits, frame);
	vp9_read_render_size(bits, frame);

	/* Succeeded. */
	return 0;
}

/* Reads an inter frame's slots, size and motion settings. */
static int
vp9_read_inter(
	const struct media_vp9_stream *stream,
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	unsigned i;
	unsigned slot;
	int error;

	/* Reads the slots it updates and the three it predicts from, with their direction. */
	frame->refresh = vcodec_bitreader_u(bits, 8U);
	for (i = 0U; i < MEDIA_VP9_REFERENCES; i++) {
		frame->reference[i] = vcodec_bitreader_u(bits, 3U);
		frame->sign_bias[i + 1U] = vcodec_bitreader_u1(bits);
	}

	/* The slot numbers must have been read from the frame. */
	if (bits->error != 0)
		return EINVAL;

	/* Every slot it names must hold a picture. */
	error = media_vp9_references_present(stream, frame);
	if (error != 0)
		return error;

	/* Takes the references' sizes, and the format of the last key or intra-only frame. */
	for (i = 0U; i < MEDIA_VP9_REFERENCES; i++) {
		slot = frame->reference[i];
		frame->reference_width[i] = stream->slots[slot].width;
		frame->reference_height[i] = stream->slots[slot].height;
	}

	/* The format is that of the last key or intra-only frame. */
	frame->bit_depth = stream->bit_depth;
	frame->subsampling_x = stream->subsampling_x;
	frame->subsampling_y = stream->subsampling_y;
	frame->color_space = stream->color_space;
	frame->full_range = stream->full_range;

	/* Reads the size, which the references must fit. */
	vp9_read_frame_size_with_refs(bits, frame);
	if (bits->error != 0)
		return EINVAL;

	/* Checks the size and format against the references. */
	error = media_vp9_references_check(stream, frame);
	if (error != 0)
		return error;

	/* Reads the motion precision and the interpolation filter. */
	frame->high_precision_mv = (int)vcodec_bitreader_u1(bits);
	vp9_read_interpolation_filter(bits, frame);

	/* Succeeded. */
	return 0;
}

/* Reads and checks the sync code of a key or intra-only frame. */
static int
vp9_read_sync_code(
	struct vcodec_bitreader *bits)
{
	uint32_t first;
	uint32_t second;
	uint32_t third;

	/* Reads the three bytes. */
	first = vcodec_bitreader_u(bits, 8U);
	second = vcodec_bitreader_u(bits, 8U);
	third = vcodec_bitreader_u(bits, 8U);
	if (first != VP9_SYNC_BYTE_0 ||
	    second != VP9_SYNC_BYTE_1 ||
	    third != VP9_SYNC_BYTE_2)
		return EINVAL;

	/* Succeeded: the code is there. */
	return 0;
}

/* Reads the bit depth, color space, range and subsampling. */
static int
vp9_read_color_config(
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	uint32_t twelve;
	uint32_t reserved;
	int odd_profile;

	/* Profiles 2 and 3 are 10 or 12 bits. */
	frame->bit_depth = 8U;
	if (frame->profile >= 2U) {
		twelve = vcodec_bitreader_u1(bits);
		frame->bit_depth = 10U;
		if (twelve != 0U)
			frame->bit_depth = 12U;
	}

	/* Profiles 1 and 3 choose a subsampling; 0 and 2 are 4:2:0. */
	odd_profile = 0;
	if ((frame->profile & 1U) != 0U)
		odd_profile = 1;

	/* Reads the color space. */
	frame->color_space = vcodec_bitreader_u(bits, 3U);

	/* RGB is full range and 4:4:4, which only profiles 1 and 3 have. */
	if (frame->color_space == VP9_COLOR_RGB) {
		if (odd_profile == 0)
			return EINVAL;

		/* RGB takes the whole range, and a reserved bit that must be 0. */
		frame->full_range = 1;
		reserved = vcodec_bitreader_u1(bits);
		if (reserved != 0U)
			return EINVAL;

		/* Succeeded. */
		return 0;
	}

	/* Every other color space codes its range. */
	frame->full_range = (int)vcodec_bitreader_u1(bits);
	if (odd_profile == 0) {
		frame->subsampling_x = 1U;
		frame->subsampling_y = 1U;

		/* Succeeded. */
		return 0;
	}

	/* Reads the subsampling and a reserved bit that must be 0. */
	frame->subsampling_x = vcodec_bitreader_u1(bits);
	frame->subsampling_y = vcodec_bitreader_u1(bits);
	reserved = vcodec_bitreader_u1(bits);
	if (reserved != 0U)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Reads the frame's size. */
static void
vp9_read_frame_size(
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	uint32_t width;
	uint32_t height;

	/* Reads the width and height, each coded as one less. */
	width = vcodec_bitreader_u(bits, 16U);
	height = vcodec_bitreader_u(bits, 16U);
	frame->width = width + 1U;
	frame->height = height + 1U;
}

/* Reads the size to show the frame at, which is its own size unless coded. */
static void
vp9_read_render_size(
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	uint32_t differs;
	uint32_t width;
	uint32_t height;

	/* Takes the frame's own size unless another one is coded. */
	differs = vcodec_bitreader_u1(bits);
	frame->render_width = frame->width;
	frame->render_height = frame->height;

	/* A different size is coded in full. */
	if (differs != 0U) {
		width = vcodec_bitreader_u(bits, 16U);
		height = vcodec_bitreader_u(bits, 16U);
		frame->render_width = width + 1U;
		frame->render_height = height + 1U;
	}
}

/* Reads the size of an inter frame, which may be that of one of its references. */
static void
vp9_read_frame_size_with_refs(
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	uint32_t found;
	unsigned i;

	/* Takes the first reference the header says has this size. */
	found = 0U;
	for (i = 0U; i < MEDIA_VP9_REFERENCES; i++) {
		found = vcodec_bitreader_u1(bits);
		if (found != 0U) {
			frame->width = frame->reference_width[i];
			frame->height = frame->reference_height[i];
			break;
		}
	}

	/* Without one the size is coded. */
	if (found == 0U)
		vp9_read_frame_size(bits, frame);

	/* Reads the size to show the frame at. */
	vp9_read_render_size(bits, frame);
}

/* Reads the interpolation filter of an inter frame. */
static void
vp9_read_interpolation_filter(
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	uint32_t switchable;
	uint32_t literal;

	/* Reads whether the filter is chosen block by block. */
	switchable = vcodec_bitreader_u1(bits);

	/* Switchable is chosen block by block; otherwise the frame names one. */
	if (switchable != 0U) {
		frame->filter = MEDIA_VP9_FILTER_SWITCHABLE;
	} else {
		literal = vcodec_bitreader_u(bits, 2U);
		frame->filter = vp9_literal_to_filter[literal];
	}
}

/*
 * Sets the values the frame starts from before it reads its updates: the
 * defaults for a frame that depends on none, else what the stream carries.
 */
static void
vp9_setup_values(
	const struct media_vp9_stream *stream,
	struct media_vp9_frame *frame)
{
	/* An independent frame starts with no segmentation values and the default deltas. */
	if (frame->independent != 0) {
		memcpy(frame->loop_reference, vp9_default_loop_reference, sizeof(frame->loop_reference));

		/* The rest of the frame's values are already zero. */
		return;
	}

	/* Carries the loop filter deltas and the segmentation from the earlier frames. */
	memcpy(frame->loop_reference, stream->loop_reference, sizeof(frame->loop_reference));
	memcpy(frame->loop_mode, stream->loop_mode, sizeof(frame->loop_mode));
	frame->segment_absolute = stream->segment_absolute;
	memcpy(frame->segment_enabled, stream->segment_enabled, sizeof(frame->segment_enabled));
	memcpy(frame->segment_value, stream->segment_value, sizeof(frame->segment_value));
}

/* Reads the loop filter's strength and its updates of the deltas. */
static void
vp9_read_loop_filter(
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	uint32_t present;
	unsigned i;

	/* Reads the level, the sharpness and whether deltas apply. */
	frame->loop_level = vcodec_bitreader_u(bits, 6U);
	frame->loop_sharpness = vcodec_bitreader_u(bits, 3U);
	frame->loop_delta = (int)vcodec_bitreader_u1(bits);
	if (frame->loop_delta == 0)
		return;

	/* Reads whether any delta changes in this frame. */
	frame->loop_update = (int)vcodec_bitreader_u1(bits);
	if (frame->loop_update == 0)
		return;

	/* Reads the updates of the reference frame deltas. */
	for (i = 0U; i < MEDIA_VP9_REFERENCE_KINDS; i++) {
		present = vcodec_bitreader_u1(bits);
		if (present != 0U) {
			frame->loop_reference[i] = vp9_read_signed(bits, 6U);
			frame->loop_reference_update |= 1U << i;
		}
	}

	/* Reads the updates of the mode deltas. */
	for (i = 0U; i < MEDIA_VP9_MODES; i++) {
		present = vcodec_bitreader_u1(bits);
		if (present != 0U) {
			frame->loop_mode[i] = vp9_read_signed(bits, 6U);
			frame->loop_mode_update |= 1U << i;
		}
	}
}

/* Reads the quantizer index and its deltas. */
static void
vp9_read_quantization(
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	frame->quantizer = vcodec_bitreader_u(bits, 8U);
	frame->delta_y_dc = vp9_read_delta_q(bits);
	frame->delta_uv_dc = vp9_read_delta_q(bits);
	frame->delta_uv_ac = vp9_read_delta_q(bits);

	/* A frame with no quantization at all is coded losslessly. */
	if (frame->quantizer == 0U &&
	    frame->delta_y_dc == 0 &&
	    frame->delta_uv_dc == 0 &&
	    frame->delta_uv_ac == 0)
		frame->lossless = 1;
}

/* Reads one quantizer delta, 0 when not coded. */
static int
vp9_read_delta_q(
	struct vcodec_bitreader *bits)
{
	uint32_t coded;
	int delta;

	/* Reads the delta when the bit says it is coded. */
	coded = vcodec_bitreader_u1(bits);
	delta = 0;
	if (coded != 0U)
		delta = vp9_read_signed(bits, 4U);

	/* Reports the delta. */
	return delta;
}

/* Reads the segmentation: its probabilities and the features of each segment. */
static void
vp9_read_segmentation(
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	uint32_t present;
	uint32_t magnitude;
	uint32_t negative;
	unsigned i;
	unsigned j;
	int value;

	/* The probabilities that are not coded are 255. */
	for (i = 0U; i < MEDIA_VP9_TREE_PROBS; i++)
		frame->segment_tree[i] = VP9_PROB_UNCODED;

	/* The prediction probabilities too. */
	for (i = 0U; i < MEDIA_VP9_PREDICTION_PROBS; i++)
		frame->segment_prediction[i] = VP9_PROB_UNCODED;

	/* A frame without segmentation gives no values; the stream keeps its own. */
	frame->segmentation = (int)vcodec_bitreader_u1(bits);
	if (frame->segmentation == 0) {
		frame->segment_absolute = 0;
		memset(frame->segment_enabled, 0, sizeof(frame->segment_enabled));
		memset(frame->segment_value, 0, sizeof(frame->segment_value));
		return;
	}

	/* Reads the probabilities that code the map of segments. */
	frame->segment_update_map = (int)vcodec_bitreader_u1(bits);
	if (frame->segment_update_map != 0) {
		for (i = 0U; i < MEDIA_VP9_TREE_PROBS; i++)
			frame->segment_tree[i] = vp9_read_prob(bits);

		/* Reads whether the map is coded against the earlier one's. */
		frame->segment_temporal = (int)vcodec_bitreader_u1(bits);
		if (frame->segment_temporal != 0) {
			for (i = 0U; i < MEDIA_VP9_PREDICTION_PROBS; i++)
				frame->segment_prediction[i] = vp9_read_prob(bits);
		}
	}

	/* Without new values the carried ones stay. */
	frame->segment_update_data = (int)vcodec_bitreader_u1(bits);
	if (frame->segment_update_data == 0)
		return;

	/* Reads every feature of every segment; one that is off is 0. */
	frame->segment_absolute = (int)vcodec_bitreader_u1(bits);
	for (i = 0U; i < MEDIA_VP9_SEGMENTS; i++) {
		frame->segment_enabled[i] = 0U;
		for (j = 0U; j < MEDIA_VP9_FEATURES; j++) {
			value = 0;
			present = vcodec_bitreader_u1(bits);
			if (present != 0U) {
				frame->segment_enabled[i] |= 1U << j;
				magnitude = vcodec_bitreader_u(bits, vp9_feature_bits[j]);
				value = (int)magnitude;
				if (vp9_feature_signed[j] != 0) {
					negative = vcodec_bitreader_u1(bits);
					if (negative != 0U)
						value = -value;
				}
			}

			/* Keeps the feature's value. */
			frame->segment_value[i][j] = (int16_t)value;
		}
	}
}

/* Reads one probability, 255 when not coded. */
static unsigned
vp9_read_prob(
	struct vcodec_bitreader *bits)
{
	uint32_t coded;
	unsigned probability;

	/* Reads the probability when the bit says it is coded. */
	coded = vcodec_bitreader_u1(bits);
	probability = VP9_PROB_UNCODED;
	if (coded != 0U)
		probability = vcodec_bitreader_u(bits, 8U);

	/* Reports the probability. */
	return probability;
}

/* Reads a magnitude of count bits and then its sign. */
static int
vp9_read_signed(
	struct vcodec_bitreader *bits,
	unsigned count)
{
	uint32_t magnitude;
	uint32_t negative;
	int value;

	/* Reads the magnitude, then the sign bit that negates it. */
	magnitude = vcodec_bitreader_u(bits, count);
	negative = vcodec_bitreader_u1(bits);
	value = (int)magnitude;
	if (negative != 0U)
		value = -value;

	/* Reports the number. */
	return value;
}

/* Reads how many columns and rows of tiles the frame has. */
static int
vp9_read_tile_info(
	struct vcodec_bitreader *bits,
	struct media_vp9_frame *frame)
{
	unsigned superblocks;
	unsigned minimum;
	unsigned maximum;
	uint32_t more;

	/* The frame's width in superblocks sets the range of the column count. */
	superblocks = (frame->width + VP9_SUPERBLOCK_SIZE - 1U) / VP9_SUPERBLOCK_SIZE;
	minimum = 0U;
	while ((VP9_TILE_WIDTH_MAX << minimum) < superblocks)
		minimum++;

	/* Finds the most columns that leave each tile wide enough. */
	maximum = 1U;
	while ((superblocks >> maximum) >= VP9_TILE_WIDTH_MIN)
		maximum++;

	/* The loop went one past the most. */
	maximum--;

	/* Each 1 bit doubles the number of columns, up to the maximum. */
	frame->tile_columns_log2 = minimum;
	while (frame->tile_columns_log2 < maximum) {
		more = vcodec_bitreader_u1(bits);
		if (more == 0U)
			break;

		/* One more doubling. */
		frame->tile_columns_log2++;
	}

	/* The stream format allows no more than 64 columns. */
	if (frame->tile_columns_log2 > VP9_TILE_COLUMNS_LOG2_MAX)
		return EINVAL;

	/* Reads one, two or four rows. */
	frame->tile_rows_log2 = vcodec_bitreader_u1(bits);
	if (frame->tile_rows_log2 != 0U) {
		more = vcodec_bitreader_u1(bits);
		frame->tile_rows_log2 += more;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Finds each tile's data after the compressed header: every tile but the last
 * has its size before it in four big-endian bytes, the last takes the rest.
 */
static int
vp9_find_tiles(
	const unsigned char *data,
	size_t size,
	struct media_vp9_frame *frame)
{
	size_t offset;
	size_t length;
	size_t count;
	size_t i;

	/* At most 64 columns of 4 rows, which the arrays hold. */
	count = (size_t)1 << (frame->tile_columns_log2 + frame->tile_rows_log2);
	offset = frame->header_size + frame->compressed_size;

	/* Walks the tiles in order. */
	for (i = 0U; i < count; i++) {
		if (i + 1U < count) {
			if (size - offset < VP9_TILE_SIZE_BYTES)
				return EINVAL;

			/* Reads the tile's size before its data. */
			length = ((size_t)data[offset] << 24) | ((size_t)data[offset + 1U] << 16) | ((size_t)data[offset + 2U] << 8) | (size_t)data[offset + 3U];
			offset += VP9_TILE_SIZE_BYTES;
		} else {
			length = size - offset;
		}

		/* A tile has at least one byte and ends inside the frame. */
		if (length == 0U || length > size - offset)
			return EINVAL;

		/* Keeps where the tile's data lies. */
		frame->tile_offset[i] = offset;
		frame->tile_size[i] = length;
		offset += length;
	}

	/* Succeeded: every tile is listed. */
	return 0;
}

/*
 * Sets whether motion vectors may be predicted from the earlier frame's.
 *
 * Procedure referenced: VP9 Bitstream & Decoding Process Specification
 * v0.6, section 7.2.6.
 */
static void
vp9_previous_motion(
	const struct media_vp9_stream *stream,
	struct media_vp9_frame *frame)
{
	/* It takes an inter frame, not error resilient, after a shown frame of the same size. */
	frame->previous_motion = 0;
	if (frame->key == 0 &&
	    frame->intra_only == 0 &&
	    frame->error_resilient == 0 &&
	    stream->has_previous != 0 &&
	    stream->previous_show != 0 &&
	    stream->previous_width == frame->width &&
	    stream->previous_height == frame->height)
		frame->previous_motion = 1;
}
