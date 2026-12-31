/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VP9 frame header of libmedia: cutting a packet into its frames,
 * reading the uncompressed header of one frame into the arguments a
 * hardware decoder is given, and keeping the eight reference slots and the
 * values a stream carries from one header to the next.
 *
 * Nothing here decodes samples or reads the compressed header (the
 * probabilities); the driver of a decoder does that.
 *
 * No function allocates or keeps global state: what a stream carries lives
 * in the caller's struct media_vp9_stream.  Reading a header never changes
 * it; only media_vp9_stream_advance does, after the frame was given to the
 * decoder.
 */

#ifndef LIBMEDIA_VP9_HEADER_H
#define LIBMEDIA_VP9_HEADER_H

#include <stddef.h>
#include <stdint.h>

/* The most frames of a packet, slots of reference pictures and tiles of a frame. */
#define MEDIA_VP9_FRAMES	8U
#define MEDIA_VP9_SLOTS		8U
#define MEDIA_VP9_TILES		256U

/* The references of an inter frame, the reference frame kinds, the segments, their features and the loop filter's modes. */
#define MEDIA_VP9_REFERENCES	3U
#define MEDIA_VP9_REFERENCE_KINDS	4U
#define MEDIA_VP9_SEGMENTS	8U
#define MEDIA_VP9_FEATURES	4U
#define MEDIA_VP9_MODES		2U
#define MEDIA_VP9_TREE_PROBS	7U
#define MEDIA_VP9_PREDICTION_PROBS	3U

/* The interpolation filters, numbered as a decoder takes them. */
#define MEDIA_VP9_FILTER_REGULAR	0U
#define MEDIA_VP9_FILTER_SMOOTH		1U
#define MEDIA_VP9_FILTER_SHARP		2U
#define MEDIA_VP9_FILTER_BILINEAR	3U
#define MEDIA_VP9_FILTER_SWITCHABLE	4U

/* One frame of a packet: where it starts in the packet and how many bytes it has. */
struct media_vp9_piece {
	size_t offset;
	size_t size;
};

/*
 * One frame's header.
 *
 * Every field the header did not carry holds the value it has in the frame:
 * a value carried over from earlier frames, the default, or zero.
 *
 * show_existing is a frame that only shows a slot's picture (show_slot);
 * every other field but profile is zero.
 *
 * reference_width, reference_height and sign_bias (indexed by reference
 * frame kind: intra, last, golden, alternate) are those of an inter frame.
 *
 * independent is a frame that needs no earlier frame's probabilities or
 * values (a key frame, an intra-only frame, or one with error_resilient).
 *
 * context is frame_context_idx as the header codes it.  In an independent
 * frame the context used to decode is 0; the coded value only names the one
 * context that reset_context 2 resets.
 *
 * segment_enabled[segment] has bit feature set for each feature of the
 * segment that is on.  When segmentation is off, both it and segment_value
 * are zero.  The probabilities that were not read are 255.
 *
 * header_size is the bytes of the uncompressed header and compressed_size
 * those of the compressed header that follows it.  tile_offset and
 * tile_size are the data of each of the 1 << (tile_columns_log2 +
 * tile_rows_log2) tiles, row by row, from the frame's first byte.
 */
struct media_vp9_frame {
	/* The format of the samples. */
	unsigned profile;
	unsigned bit_depth;
	unsigned subsampling_x;
	unsigned subsampling_y;
	unsigned color_space;
	int full_range;

	/* A frame that only shows a slot's picture. */
	int show_existing;
	unsigned show_slot;

	/* The frame's type and flags. */
	int key;
	int show;
	int error_resilient;
	int intra_only;
	unsigned reset_context;

	/* The frame's size and the size to show it at. */
	unsigned width;
	unsigned height;
	unsigned render_width;
	unsigned render_height;

	/* The slots it updates and predicts from. */
	unsigned refresh;
	unsigned reference[MEDIA_VP9_REFERENCES];
	unsigned reference_width[MEDIA_VP9_REFERENCES];
	unsigned reference_height[MEDIA_VP9_REFERENCES];
	unsigned sign_bias[MEDIA_VP9_REFERENCE_KINDS];

	/* How it predicts motion. */
	int high_precision_mv;
	unsigned filter;

	/* The probability context it uses and keeps. */
	int refresh_context;
	int parallel;
	unsigned context;

	/* Whether it depends on no earlier frame. */
	int independent;

	/* The loop filter. */
	unsigned loop_level;
	unsigned loop_sharpness;
	int loop_delta;
	int loop_update;
	int loop_reference[MEDIA_VP9_REFERENCE_KINDS];
	int loop_mode[MEDIA_VP9_MODES];
	unsigned loop_reference_update;
	unsigned loop_mode_update;

	/* The quantizers. */
	unsigned quantizer;
	int delta_y_dc;
	int delta_uv_dc;
	int delta_uv_ac;
	int lossless;

	/* The segmentation. */
	int segmentation;
	int segment_update_map;
	int segment_temporal;
	int segment_update_data;
	int segment_absolute;
	unsigned segment_tree[MEDIA_VP9_TREE_PROBS];
	unsigned segment_prediction[MEDIA_VP9_PREDICTION_PROBS];
	unsigned segment_enabled[MEDIA_VP9_SEGMENTS];
	int16_t segment_value[MEDIA_VP9_SEGMENTS][MEDIA_VP9_FEATURES];

	/* The tiles and where the data lies. */
	unsigned tile_columns_log2;
	unsigned tile_rows_log2;
	size_t header_size;
	size_t compressed_size;
	size_t tile_offset[MEDIA_VP9_TILES];
	size_t tile_size[MEDIA_VP9_TILES];

	/* Whether the earlier frame's motion vectors may be used. */
	int previous_motion;
};

/* One reference slot: the caller's number for the picture in it, and what a later frame checks against. */
struct media_vp9_slot {
	int present;
	uint32_t picture;
	unsigned width;
	unsigned height;
	unsigned bit_depth;
	unsigned subsampling_x;
	unsigned subsampling_y;
};

/*
 * What a stream keeps from one frame's header to the next: the slots, the
 * loop filter deltas, the segmentation values, the colour settings of the
 * last key or intra-only frame (an inter frame's header has none), and the
 * size and show_frame of the last frame that was not a show_existing one.
 */
struct media_vp9_stream {
	/* The pictures of the eight slots. */
	struct media_vp9_slot slots[MEDIA_VP9_SLOTS];

	/* The loop filter's deltas. */
	int loop_reference[MEDIA_VP9_REFERENCE_KINDS];
	int loop_mode[MEDIA_VP9_MODES];

	/* The segmentation's values. */
	int segment_absolute;
	unsigned segment_enabled[MEDIA_VP9_SEGMENTS];
	int16_t segment_value[MEDIA_VP9_SEGMENTS][MEDIA_VP9_FEATURES];

	/* The format of the last key or intra-only frame. */
	unsigned bit_depth;
	unsigned subsampling_x;
	unsigned subsampling_y;
	unsigned color_space;
	int full_range;

	/* The last frame shown or hidden. */
	int has_previous;
	unsigned previous_width;
	unsigned previous_height;
	int previous_show;
};

/*
 * Cuts a packet into its frames.
 *
 * pieces has room for MEDIA_VP9_FRAMES entries.  A packet without a
 * superframe index is one frame.  Frames of size 0 in an index are left out.
 * Returns 0, or EINVAL for an empty packet or an index whose sizes pass the
 * packet.
 */
int media_vp9_split(const unsigned char *data, size_t size, struct media_vp9_piece *pieces, unsigned *count);

/* Forgets everything a stream carries. */
void media_vp9_stream_reset(struct media_vp9_stream *stream);

/*
 * Reads a frame's header.
 *
 * Returns 0; EINVAL for damaged bytes; or ENOENT for references that are
 * missing or do not fit (a key frame is needed first).  The stream does not
 * change.
 */
int media_vp9_header_read(const struct media_vp9_stream *stream, const unsigned char *data, size_t size, struct media_vp9_frame *frame);

/* Reports ENOENT when an inter frame names a slot that holds no picture, else 0. */
int media_vp9_references_present(const struct media_vp9_stream *stream, const struct media_vp9_frame *frame);

/* Reports ENOENT when an inter frame's references do not fit its size and format, else 0. */
int media_vp9_references_check(const struct media_vp9_stream *stream, const struct media_vp9_frame *frame);

/*
 * Takes the frame into the stream after it was given to the decoder, as picture.
 *
 * released has room for MEDIA_VP9_SLOTS entries; it lists, once each, the
 * pictures that no slot names any longer.  A picture that goes into no slot
 * is not listed: the caller frees it after showing it.
 */
void media_vp9_stream_advance(struct media_vp9_stream *stream, const struct media_vp9_frame *frame, uint32_t picture, uint32_t *released, unsigned *released_count);

#endif
