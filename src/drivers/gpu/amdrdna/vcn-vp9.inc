/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VP9 part of the video engine's decode messages (included by
 * vcn-format.c, whose writers it uses): the decode message of a VP9
 * picture, the table of one picture, the probabilities a session's
 * context starts with, and the sizes of a VP9 session's hidden DPB and
 * decoder context.
 *
 * The firmware knows the pictures of its hidden DPB by the numbers 0 to
 * 8, which the driver gives them: the number the picture is decoded into
 * and the numbers of its three references.  It reads the compressed
 * header itself and keeps the four frame contexts in the decoder context,
 * so the message carries only what the uncompressed header says, and the
 * table of one picture only what its segmentation says.
 */

/*
 * A VP9 decode message: the header with three index entries (the decode
 * body, the VP9 body and the body of the dynamic DPB), then the decode
 * body at byte 72, the dynamic DPB's body at byte 260 and the VP9 body at
 * byte 376; 496 bytes in all.  The decode body says that the DPB is
 * dynamic and that the PAL flag is set, and holds the pitch of the hidden
 * DPB's chroma plane, which the other codecs leave clear.
 *
 * Values referenced: Mesa 26.3.1 src/amd/common/ac_vcn_dec.h
 * (rvcn_dec_message_decode_t, rvcn_dec_message_dynamic_dpb_t,
 * rvcn_dec_message_vp9_t, RDECODE_MESSAGE_VP9,
 * RDECODE_MESSAGE_DYNAMIC_DPB, RDECODE_FLAGS_USE_DYNAMIC_DPB_MASK,
 * RDECODE_FLAGS_USE_PAL_MASK) and src/amd/common/ac_vcn_dec.c (the order
 * of the bodies, the dynamic DPB of the tier the engine of version 2
 * uses).
 * derived: the offsets of the fields in their declared order with their
 * natural alignment.
 */
#define VP9_BODIES			3U
#define VP9_DECODE_AT			72U
#define VP9_DYNAMIC_AT			(VP9_DECODE_AT + FORMAT_DECODE_BYTES)
#define VP9_DYNAMIC_BYTES		116U
#define VP9_BODY_AT			(VP9_DYNAMIC_AT + VP9_DYNAMIC_BYTES)
#define VP9_BODY_BYTES			120U
#define VP9_MESSAGE_BYTES		(VP9_BODY_AT + VP9_BODY_BYTES)
#define VP9_INDEX_BODY			0x0000000eU
#define VP9_INDEX_DYNAMIC		0x00000010U
#define VP9_DECODE_FLAGS		0x00000009U
#define VP9_DECODE_CHROMA_PITCH_AT	164U

/*
 * The pitch of the hidden DPB's chroma plane: in the two-byte pairs of
 * its samples, as the pitch of the target's chroma plane is given.
 */
#define VP9_DPB_CHROMA_PITCH(pitch)	((pitch) / 2U)

/*
 * The body of the dynamic DPB, in bytes from its start: its flags (none),
 * the luma plane's pitch, rows and bytes, the chroma plane's, the
 * pictures the DPB has (a byte), and the alignment of its rows (a byte).
 * The fields of the numbers and places of the current and the reference
 * pictures stay zero: the firmware takes the numbers of the VP9 body.
 */
#define VP9_DYNAMIC_PITCH_AT		4U
#define VP9_DYNAMIC_ROWS_AT		8U
#define VP9_DYNAMIC_LUMA_BYTES_AT	12U
#define VP9_DYNAMIC_CHROMA_PITCH_AT	16U
#define VP9_DYNAMIC_CHROMA_ROWS_AT	20U
#define VP9_DYNAMIC_CHROMA_BYTES_AT	24U
#define VP9_DYNAMIC_PICTURES_AT		28U
#define VP9_DYNAMIC_ALIGNMENT_AT	46U

/*
 * The VP9 body, in bytes from its start: the flags of the picture's
 * header, the frame context and its reset, the number the picture is
 * decoded into, the interpolation filter (numbered as Vulkan's standard
 * header numbers it), the loop filter's level and sharpness, its level for
 * each segment, reference and mode, the quantizer and its deltas (the
 * chroma AC delta before the DC delta), the tiles, the transform and
 * reference modes (the firmware reads them from the compressed header),
 * the chroma format, the eight numbers of the reference map, the numbers
 * of the three references, their sign biases, the bit depths, the place
 * of the uncompressed header and the bytes of the two headers.
 *
 * Bits 0 and 14 of the flags stay clear.  Bit 14 would have the firmware
 * read the uncompressed header itself, and every field is given.
 *
 * Values referenced: Mesa 26.3.1 src/amd/common/ac_vcn_dec.c
 * (build_vp9_msg: the header flags and the fields) and
 * src/amd/vulkan/radv_video.c (the reference map: the picture's references
 * first, then the numbers neither they nor the picture use).
 */
#define VP9_FLAGS_AT			0U
#define VP9_CONTEXT_AT			4U
#define VP9_RESET_CONTEXT_AT		5U
#define VP9_CURRENT_AT			6U
#define VP9_FILTER_AT			7U
#define VP9_LEVEL_AT			8U
#define VP9_SHARPNESS_AT		9U
#define VP9_LEVELS_AT			10U
#define VP9_LEVELS_PER_REFERENCE	2U
#define VP9_LEVEL_REFERENCES		4U
#define VP9_QUANTIZER_AT		74U
#define VP9_Y_DC_AT			75U
#define VP9_UV_AC_AT			76U
#define VP9_UV_DC_AT			77U
#define VP9_TILE_COLUMNS_AT		78U
#define VP9_TILE_ROWS_AT		79U
#define VP9_CHROMA_FORMAT_AT		82U
#define VP9_MAP_AT			83U
#define VP9_MAP_ENTRIES			8U
#define VP9_REFERENCES_AT		91U
#define VP9_SIGN_BIAS_AT		94U
#define VP9_LUMA_DEPTH_AT		98U
#define VP9_CHROMA_DEPTH_AT		99U
#define VP9_HEADER_OFFSET_AT		104U
#define VP9_COMPRESSED_BYTES_AT		108U
#define VP9_UNCOMPRESSED_BYTES_AT	112U
#define VP9_CHROMA_420			1U
#define VP9_DEPTH_BASE			8U

#define VP9_FLAG_NOT_KEY		(1U << 1)
#define VP9_FLAG_ERROR_RESILIENT	(1U << 2)
#define VP9_FLAG_INTRA_ONLY		(1U << 3)
#define VP9_FLAG_HIGH_PRECISION		(1U << 4)
#define VP9_FLAG_REFRESH_CONTEXT	(1U << 5)
#define VP9_FLAG_PARALLEL		(1U << 6)
#define VP9_FLAG_SEGMENTATION		(1U << 7)
#define VP9_FLAG_SEGMENT_MAP		(1U << 8)
#define VP9_FLAG_SEGMENT_TEMPORAL	(1U << 9)
#define VP9_FLAG_SEGMENT_DATA		(1U << 10)
#define VP9_FLAG_FILTER_DELTA		(1U << 11)
#define VP9_FLAG_FILTER_DELTA_UPDATE	(1U << 12)
#define VP9_FLAG_PREVIOUS_MOTION	(1U << 13)
#define VP9_FLAG_HEADER_OFFSET		(1U << 15)

/*
 * The table of one picture: after the room of the context's
 * probabilities, which stays zero, a word for each segment (the
 * quantizer's value in bits 15:0, the loop filter's in bits 23:16, the
 * reference in bits 27:24, and in bits 31:28 the skip's, which holds no
 * value), the probabilities of the segment's tree and of its prediction,
 * the byte that says the values are absolute, and each segment's features.
 *
 * Values referenced: Mesa 26.3.1 src/amd/common/ac_vcn_dec.h
 * (rvcn_dec_vp9_probs_segment_t) and src/amd/common/ac_vcn_dec.c
 * (build_vp9_msg).
 * derived: the offsets of the fields in their declared order with their
 * natural alignment, after the 2304 bytes of the context's probabilities.
 */
#define VP9_TABLE_SEGMENTS_AT		2304U
#define VP9_TABLE_TREE_AT		2336U
#define VP9_TABLE_PREDICTION_AT		2343U
#define VP9_TABLE_ABSOLUTE_AT		2346U
#define VP9_TABLE_ENABLED_AT		2347U
#define VP9_SEGMENT_WORD_BYTES		4U
#define VP9_SEGMENT_QUANTIZER_MASK	0x0000ffffU
#define VP9_SEGMENT_FILTER_MASK		0x000000ffU
#define VP9_SEGMENT_FILTER_SHIFT	16U
#define VP9_SEGMENT_REFERENCE_MASK	0x0000000fU
#define VP9_SEGMENT_REFERENCE_SHIFT	24U

/*
 * Where the probabilities of a context start in its 2304 bytes; the
 * others follow one another in the order of the writer below, and the
 * bytes left are zero.
 *
 * Values referenced: Mesa 26.3.1 src/amd/common/ac_vcn_vp9_default.h (the
 * places of the probabilities).
 */
#define VP9_DEFAULT_COEFFICIENT_AT	32U

/*
 * The hidden DPB of a VP9 session: a pitch of at least 64 samples on a
 * boundary of 256 (a linear surface of the engine of version 2 has a
 * pitch on 256 bytes), and rows on a boundary of 64; each picture its
 * luma plane and its chroma plane.
 */
#define VP9_DPB_PITCH_LEAST		64U
#define VP9_DPB_PITCH_ALIGN		256U
#define VP9_DPB_ROWS_ALIGN		64U

/*
 * The decoder context of a VP9 session, of one size for any picture: the
 * room of five probability tables, a term taken once, a term taken for
 * each picture the session holds, and the last term; in whole pages.
 *
 * Values referenced: Mesa 26.3.1 src/amd/common/ac_vcn_dec.c
 * (calc_ctx_size_vp9).
 */
#define VP9_CONTEXT_TABLE_BYTES		(2304U * 5U)
#define VP9_CONTEXT_ONCE_BYTES		(32U * 2U * 128U * 68U)
#define VP9_CONTEXT_PICTURE_BYTES	(64U * 2U * 128U * 68U)
#define VP9_CONTEXT_LAST_BYTES		(8U * 2U * 2U * 8192U)
#define VP9_CONTEXT_PAGE		4096U

static void vp9_dynamic_body(uint8_t *body, uint32_t pitch, uint32_t rows);
static void vp9_body(uint8_t *body, const struct amdrdna_vcn_vp9_decode *vp9);
static uint32_t vp9_flags(const struct drv_gpu_vp9_picture *picture);
static void vp9_levels(uint8_t *body, const struct drv_gpu_vp9_picture *picture);
static void vp9_reference_map(uint8_t *map, const struct amdrdna_vcn_vp9_decode *vp9);
static uint32_t vp9_listed(const uint8_t *map, uint32_t count, uint32_t number);
static size_t vp9_append(uint8_t *bytes, size_t at, const void *from, size_t count);
static size_t vp9_append_component(uint8_t *bytes, size_t at, uint32_t component);
static int vp9_decode_check(const struct amdrdna_vcn_vp9_decode *vp9);
static void vp9_table(uint8_t *table, size_t table_bytes, const struct drv_gpu_vp9_picture *picture);
static uint32_t vp9_segment_word(const struct drv_gpu_vp9_picture *picture, unsigned segment);
static uint32_t vp9_align(uint32_t value, uint32_t boundary);
static uint32_t vp9_dpb_pitch(uint32_t width);

/*
 * Writes a VP9 decode message from frame and vp9, and the table of the
 * picture (table, table_bytes long); both buffers are zeroed past what
 * is written.  The picture must have passed drv_gpu_vp9_picture_check().
 *
 * Returns 0, or EINVAL, without writing anything, for a buffer too small,
 * a number that names no picture of the hidden DPB, or an inter picture
 * with a reference that is absent or is the picture it is decoded into.
 */
int
amdrdna_vcn_message_decode_vp9(
	uint8_t *message,
	size_t bytes,
	const struct amdrdna_vcn_frame *frame,
	const struct amdrdna_vcn_vp9_decode *vp9,
	uint8_t *table,
	size_t table_bytes)
{
	uint32_t pitch;
	uint32_t rows;
	int error;

	/* Refuses a message buffer or a table buffer too small. */
	if (bytes < VP9_MESSAGE_BYTES)
		return EINVAL;
	if (table_bytes < AMDRDNA_VCN_VP9_TABLE_BYTES)
		return EINVAL;

	/* Refuses numbers the engine cannot be given. */
	error = vp9_decode_check(vp9);
	if (error != 0)
		return error;

	/* The header of three bodies, then their entries in the order the drivers give them. */
	format_message_head(message, bytes, VP9_MESSAGE_BYTES, VP9_BODIES, frame);
	format_message_index(message, 0U, FORMAT_INDEX_DECODE, VP9_DECODE_AT, FORMAT_DECODE_BYTES);
	format_message_index(message, 1U, VP9_INDEX_BODY, VP9_BODY_AT, VP9_BODY_BYTES);
	format_message_index(message, 2U, VP9_INDEX_DYNAMIC, VP9_DYNAMIC_AT, VP9_DYNAMIC_BYTES);

	/* The hidden DPB laid out for the session's largest picture. */
	pitch = vp9_dpb_pitch(frame->max_width);
	rows = vp9_align(frame->max_height, VP9_DPB_ROWS_ALIGN);

	/* The decode body, with the dynamic DPB's flags and its chroma pitch. */
	format_message_body(message + VP9_DECODE_AT, frame, AMDRDNA_VCN_STREAM_VP9, VP9_DECODE_FLAGS, pitch, rows);
	format_put32(message, VP9_DECODE_AT + VP9_DECODE_CHROMA_PITCH_AT, VP9_DPB_CHROMA_PITCH(pitch));

	/* The hidden DPB's body and the picture's. */
	vp9_dynamic_body(message + VP9_DYNAMIC_AT, pitch, rows);
	vp9_body(message + VP9_BODY_AT, vp9);

	/* The table of the picture's segmentation. */
	vp9_table(table, table_bytes, vp9->picture);

	/* Succeeded: the message and the table are written. */
	return 0;
}

/*
 * Writes the AMDRDNA_VCN_VP9_DEFAULT_BYTES bytes of default
 * probabilities a VP9 session's context starts with, as the engine reads
 * them.
 */
void
amdrdna_vcn_vp9_default_probabilities(
	uint8_t *bytes)
{
	const struct drv_gpu_vp9_probabilities *source;
	size_t at;

	/* The whole table zeroed: the head, the tail and the unused rows. */
	for (at = 0U; at < AMDRDNA_VCN_VP9_DEFAULT_BYTES; at++)
		bytes[at] = 0U;

	/* The probabilities of the specification, which the drivers share. */
	source = &drv_gpu_vp9_default_probabilities;

	/* The coefficients, then the block's modes. */
	at = VP9_DEFAULT_COEFFICIENT_AT;
	at = vp9_append(bytes, at, source->coefficient, sizeof(source->coefficient));
	at = vp9_append(bytes, at, source->y_mode, sizeof(source->y_mode));
	at = vp9_append(bytes, at, source->uv_mode, sizeof(source->uv_mode));
	at = vp9_append(bytes, at, source->single_reference, sizeof(source->single_reference));
	at = vp9_append(bytes, at, source->filter, sizeof(source->filter));
	at = vp9_append(bytes, at, source->partition, sizeof(source->partition));
	at = vp9_append(bytes, at, source->inter_mode, sizeof(source->inter_mode));
	at = vp9_append(bytes, at, source->skip, sizeof(source->skip));
	at = vp9_append(bytes, at, source->inter, sizeof(source->inter));
	at = vp9_append(bytes, at, source->compound, sizeof(source->compound));
	at = vp9_append(bytes, at, source->compound_reference, sizeof(source->compound_reference));

	/* The transform sizes, the largest blocks first. */
	at = vp9_append(bytes, at, source->transform32, sizeof(source->transform32));
	at = vp9_append(bytes, at, source->transform16, sizeof(source->transform16));
	at = vp9_append(bytes, at, source->transform8, sizeof(source->transform8));

	/* The motion vectors: the joint, then each component whole. */
	at = vp9_append(bytes, at, source->motion_joint, sizeof(source->motion_joint));
	at = vp9_append_component(bytes, at, 0U);
	(void)vp9_append_component(bytes, at, 1U);
}

/* Reports the bytes of the hidden DPB of a VP9 session whose largest picture is width by height. */
uint64_t
amdrdna_vcn_vp9_dpb_bytes(
	uint32_t width,
	uint32_t height)
{
	uint32_t pitch;
	uint32_t rows;
	uint64_t picture;

	/* The pitch and the rows of the largest picture. */
	pitch = vp9_dpb_pitch(width);
	rows = vp9_align(height, VP9_DPB_ROWS_ALIGN);

	/* A picture's luma plane and its chroma plane of half the samples. */
	picture = (uint64_t)pitch * rows * 3U / 2U;

	/* Succeeded: as many pictures as the session holds. */
	return picture * AMDRDNA_VCN_VP9_PICTURES;
}

/* Reports the bytes of the decoder context of a VP9 session. */
uint64_t
amdrdna_vcn_vp9_context_bytes(void)
{
	uint64_t bytes;
	uint64_t pages;

	/* The tables, the term taken once, each picture's and the last one. */
	bytes = VP9_CONTEXT_TABLE_BYTES;
	bytes += VP9_CONTEXT_ONCE_BYTES;
	bytes += (uint64_t)AMDRDNA_VCN_VP9_PICTURES * VP9_CONTEXT_PICTURE_BYTES;
	bytes += VP9_CONTEXT_LAST_BYTES;

	/* In whole pages. */
	pages = (bytes + VP9_CONTEXT_PAGE - 1U) / VP9_CONTEXT_PAGE;

	/* Succeeded: the bytes. */
	return pages * VP9_CONTEXT_PAGE;
}

/* Writes the body of the dynamic DPB (already zero) for pictures of pitch by rows samples. */
static void
vp9_dynamic_body(
	uint8_t *body,
	uint32_t pitch,
	uint32_t rows)
{
	/* The luma plane. */
	format_put32(body, VP9_DYNAMIC_PITCH_AT, pitch);
	format_put32(body, VP9_DYNAMIC_ROWS_AT, rows);
	format_put32(body, VP9_DYNAMIC_LUMA_BYTES_AT, pitch * rows);

	/* The chroma plane, half as many rows of pairs of samples. */
	format_put32(body, VP9_DYNAMIC_CHROMA_PITCH_AT, VP9_DPB_CHROMA_PITCH(pitch));
	format_put32(body, VP9_DYNAMIC_CHROMA_ROWS_AT, rows / 2U);
	format_put32(body, VP9_DYNAMIC_CHROMA_BYTES_AT, pitch * rows / 2U);

	/* The pictures the DPB holds and the alignment of their rows. */
	body[VP9_DYNAMIC_PICTURES_AT] = AMDRDNA_VCN_VP9_PICTURES;
	body[VP9_DYNAMIC_ALIGNMENT_AT] = VP9_DPB_ROWS_ALIGN;
}

/* Writes the VP9 body (already zero) of a picture that passed the checks. */
static void
vp9_body(
	uint8_t *body,
	const struct amdrdna_vcn_vp9_decode *vp9)
{
	const struct drv_gpu_vp9_picture *picture;
	uint32_t flags;
	uint32_t intra;
	uint32_t reference;
	uint32_t index;
	uint32_t bias;

	/* The picture as the application gave it. */
	picture = vp9->picture;

	/* The flags of the header. */
	flags = vp9_flags(picture);
	format_put32(body, VP9_FLAGS_AT, flags);

	/* The frame context, the number the picture goes into and the interpolation filter. */
	body[VP9_CONTEXT_AT] = (uint8_t)picture->context;
	body[VP9_RESET_CONTEXT_AT] = (uint8_t)picture->reset_context;
	body[VP9_CURRENT_AT] = (uint8_t)vp9->current;
	body[VP9_FILTER_AT] = (uint8_t)picture->filter;

	/* The loop filter, and its level for every segment, reference and mode. */
	body[VP9_LEVEL_AT] = (uint8_t)picture->loop_level;
	body[VP9_SHARPNESS_AT] = (uint8_t)picture->loop_sharpness;
	vp9_levels(body, picture);

	/* The quantizer and the signed deltas, the chroma AC delta first. */
	body[VP9_QUANTIZER_AT] = (uint8_t)picture->quantizer;
	body[VP9_Y_DC_AT] = (uint8_t)picture->delta_y_dc;
	body[VP9_UV_AC_AT] = (uint8_t)picture->delta_uv_ac;
	body[VP9_UV_DC_AT] = (uint8_t)picture->delta_uv_dc;

	/* The tiles and the samples' format. */
	body[VP9_TILE_COLUMNS_AT] = (uint8_t)picture->tile_columns_log2;
	body[VP9_TILE_ROWS_AT] = (uint8_t)picture->tile_rows_log2;
	body[VP9_CHROMA_FORMAT_AT] = VP9_CHROMA_420;
	body[VP9_LUMA_DEPTH_AT] = (uint8_t)(picture->bit_depth - VP9_DEPTH_BASE);
	body[VP9_CHROMA_DEPTH_AT] = (uint8_t)(picture->bit_depth - VP9_DEPTH_BASE);

	/* The map of the reference numbers. */
	vp9_reference_map(body + VP9_MAP_AT, vp9);

	/* The references' numbers, or none for a picture without references. */
	intra = picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY);
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
		reference = vp9->references[index];
		if (intra != 0U)
			reference = AMDRDNA_VCN_VP9_NO_PICTURE;
		body[VP9_REFERENCES_AT + index] = (uint8_t)reference;
	}

	/* The sign biases of the last, golden and alternate references (bits 1 to 3). */
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
		bias = (picture->sign_bias >> (1U + index)) & 1U;
		body[VP9_SIGN_BIAS_AT + index] = (uint8_t)bias;
	}

	/* The uncompressed header's place, then the bytes of the two headers. */
	format_put32(body, VP9_HEADER_OFFSET_AT, picture->header_offset);
	format_put32(body, VP9_COMPRESSED_BYTES_AT, picture->tiles_offset - picture->compressed_offset);
	format_put32(body, VP9_UNCOMPRESSED_BYTES_AT, picture->compressed_offset - picture->header_offset);
}

/* Reports the flags of a picture's header. */
static uint32_t
vp9_flags(
	const struct drv_gpu_vp9_picture *picture)
{
	uint32_t given;
	uint32_t flags;

	/* The picture's own flags, turned into the engine's bits one by one. */
	given = picture->flags;
	flags = 0U;

	/* The frame's kind and what the header says of the probabilities and motion. */
	if ((given & DRV_GPU_VP9_KEY) == 0U)
		flags |= VP9_FLAG_NOT_KEY;
	if ((given & DRV_GPU_VP9_ERROR_RESILIENT) != 0U)
		flags |= VP9_FLAG_ERROR_RESILIENT;
	if ((given & DRV_GPU_VP9_INTRA_ONLY) != 0U)
		flags |= VP9_FLAG_INTRA_ONLY;
	if ((given & DRV_GPU_VP9_HIGH_PRECISION) != 0U)
		flags |= VP9_FLAG_HIGH_PRECISION;
	if ((given & DRV_GPU_VP9_REFRESH_CONTEXT) != 0U)
		flags |= VP9_FLAG_REFRESH_CONTEXT;
	if ((given & DRV_GPU_VP9_PARALLEL) != 0U)
		flags |= VP9_FLAG_PARALLEL;

	/* The segmentation's flags, which count only when it is in use. */
	if ((given & DRV_GPU_VP9_SEGMENTATION) != 0U) {
		flags |= VP9_FLAG_SEGMENTATION;
		if ((given & DRV_GPU_VP9_SEGMENT_MAP) != 0U)
			flags |= VP9_FLAG_SEGMENT_MAP;
		if ((given & DRV_GPU_VP9_SEGMENT_TEMPORAL) != 0U)
			flags |= VP9_FLAG_SEGMENT_TEMPORAL;
		if ((given & DRV_GPU_VP9_SEGMENT_DATA) != 0U)
			flags |= VP9_FLAG_SEGMENT_DATA;
	}

	/* The loop filter's deltas, the previous motion vectors and a header not at the range's start. */
	if ((given & DRV_GPU_VP9_FILTER_DELTA) != 0U)
		flags |= VP9_FLAG_FILTER_DELTA;
	if ((given & DRV_GPU_VP9_FILTER_DELTA_UPDATE) != 0U)
		flags |= VP9_FLAG_FILTER_DELTA_UPDATE;
	if ((given & DRV_GPU_VP9_PREVIOUS_MOTION) != 0U)
		flags |= VP9_FLAG_PREVIOUS_MOTION;
	if (picture->header_offset != 0U)
		flags |= VP9_FLAG_HEADER_OFFSET;

	/* Succeeded: the flags. */
	return flags;
}

/*
 * Writes the loop filter's level of each segment, reference (0 intra to 3
 * alternate) and mode.  An intra block has no mode's delta, so only its
 * first mode is written.
 */
static void
vp9_levels(
	uint8_t *body,
	const struct drv_gpu_vp9_picture *picture)
{
	unsigned segment;
	unsigned reference;
	unsigned mode;
	uint32_t level;
	size_t at;

	/* The levels in the order of segment, reference and mode. */
	for (segment = 0U; segment < DRV_GPU_VP9_SEGMENTS; segment++) {
		for (reference = 0U; reference < VP9_LEVEL_REFERENCES; reference++) {
			for (mode = 0U; mode < VP9_LEVELS_PER_REFERENCE; mode++) {
				if (reference == 0U && mode != 0U)
					continue;

				/* The level the filter takes for such a block. */
				level = drv_gpu_vp9_loop_level(picture, segment, reference, mode);
				at = VP9_LEVELS_AT + (segment * VP9_LEVEL_REFERENCES + reference) * VP9_LEVELS_PER_REFERENCE + mode;
				body[at] = (uint8_t)level;
			}
		}
	}
}

/*
 * Writes the eight numbers of the reference map: the picture's references
 * first, each once, then the numbers in order that neither they nor the
 * picture it is decoded into use.
 */
static void
vp9_reference_map(
	uint8_t *map,
	const struct amdrdna_vcn_vp9_decode *vp9)
{
	uint32_t intra;
	uint32_t count;
	uint32_t number;
	uint32_t index;
	uint32_t listed;

	/* The references of an inter picture, a repeated one once. */
	count = 0U;
	intra = vp9->picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY);
	if (intra == 0U) {
		for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
			listed = vp9_listed(map, count, vp9->references[index]);
			if (listed != 0U)
				continue;

			map[count] = (uint8_t)vp9->references[index];
			count++;
		}
	}

	/* The rest of the numbers; nine of them without the current one fill the eight. */
	for (number = 0U; number < AMDRDNA_VCN_VP9_PICTURES && count < VP9_MAP_ENTRIES; number++) {
		if (number == vp9->current)
			continue;
		listed = vp9_listed(map, count, number);
		if (listed != 0U)
			continue;

		map[count] = (uint8_t)number;
		count++;
	}
}

/* Reports whether a number is among the first count of the map. */
static uint32_t
vp9_listed(
	const uint8_t *map,
	uint32_t count,
	uint32_t number)
{
	uint32_t index;

	/* Looks at each number placed so far. */
	for (index = 0U; index < count; index++) {
		if (map[index] == number)
			return 1U;
	}

	/* Succeeded: the number is not placed. */
	return 0U;
}

/* Copies count bytes to the place at, and reports the place after them. */
static size_t
vp9_append(
	uint8_t *bytes,
	size_t at,
	const void *from,
	size_t count)
{
	const uint8_t *source;
	size_t index;

	/* The bytes in the order of the source. */
	source = from;
	for (index = 0U; index < count; index++)
		bytes[at + index] = source[index];

	/* Succeeded: the place of what follows. */
	return at + count;
}

/* Appends the probabilities of one component of the motion vectors (0 vertical, 1 horizontal). */
static size_t
vp9_append_component(
	uint8_t *bytes,
	size_t at,
	uint32_t component)
{
	const struct drv_gpu_vp9_probabilities *source;

	/* The probabilities of the specification. */
	source = &drv_gpu_vp9_default_probabilities;

	/* The sign, the class, the class 0 bit and the offset's bits. */
	at = vp9_append(bytes, at, &source->motion_sign[component], sizeof(source->motion_sign[component]));
	at = vp9_append(bytes, at, source->motion_class[component], sizeof(source->motion_class[component]));
	at = vp9_append(bytes, at, &source->motion_class0[component], sizeof(source->motion_class0[component]));
	at = vp9_append(bytes, at, source->motion_bits[component], sizeof(source->motion_bits[component]));

	/* The fractions of class 0 and of the others. */
	at = vp9_append(bytes, at, source->motion_class0_fraction[component], sizeof(source->motion_class0_fraction[component]));
	at = vp9_append(bytes, at, source->motion_fraction[component], sizeof(source->motion_fraction[component]));

	/* The high precision bit of class 0 and of the others. */
	at = vp9_append(bytes, at, &source->motion_class0_high[component], sizeof(source->motion_class0_high[component]));
	at = vp9_append(bytes, at, &source->motion_high[component], sizeof(source->motion_high[component]));

	/* Succeeded: the place of what follows. */
	return at;
}

/*
 * Checks the numbers a picture is decoded with: the engine would reach
 * outside its hidden DPB with a number past its pictures, and would
 * overwrite a reference the picture reads.  A key or intra-only picture
 * reads no reference, so its reference numbers are not looked at.
 */
static int
vp9_decode_check(
	const struct amdrdna_vcn_vp9_decode *vp9)
{
	uint32_t intra;
	uint32_t index;

	/* Refuses a number past the pictures the session holds. */
	if (vp9->current >= AMDRDNA_VCN_VP9_PICTURES)
		return EINVAL;

	/* A picture without references. */
	intra = vp9->picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY);
	if (intra != 0U)
		return 0;

	/* Refuses a reference that is absent, past the pictures, or the current one. */
	for (index = 0U; index < DRV_GPU_VP9_REFERENCES; index++) {
		if (vp9->references[index] >= AMDRDNA_VCN_VP9_PICTURES)
			return EINVAL;
		if (vp9->references[index] == vp9->current)
			return EINVAL;
	}

	/* Succeeded: every number names a picture the engine may use. */
	return 0;
}

/* Writes the table of one picture; it is all zero for a picture without segmentation. */
static void
vp9_table(
	uint8_t *table,
	size_t table_bytes,
	const struct drv_gpu_vp9_picture *picture)
{
	uint32_t segmentation;
	uint32_t absolute;
	uint32_t word;
	unsigned segment;
	unsigned index;
	size_t at;

	/* The whole buffer zeroed. */
	for (at = 0U; at < table_bytes; at++)
		table[at] = 0U;

	/* Without segmentation the engine takes nothing from the table. */
	segmentation = picture->flags & DRV_GPU_VP9_SEGMENTATION;
	if (segmentation == 0U)
		return;

	/* Each segment's values and the features it has. */
	for (segment = 0U; segment < DRV_GPU_VP9_SEGMENTS; segment++) {
		word = vp9_segment_word(picture, segment);
		format_put32(table, VP9_TABLE_SEGMENTS_AT + segment * VP9_SEGMENT_WORD_BYTES, word);
		table[VP9_TABLE_ENABLED_AT + segment] = (uint8_t)picture->segment_enabled[segment];
	}

	/* The probabilities of the segment map's tree and of its prediction. */
	for (index = 0U; index < sizeof(picture->tree_probability); index++)
		table[VP9_TABLE_TREE_AT + index] = picture->tree_probability[index];
	for (index = 0U; index < sizeof(picture->prediction_probability); index++)
		table[VP9_TABLE_PREDICTION_AT + index] = picture->prediction_probability[index];

	/* Whether the values replace the frame's or are added to them. */
	absolute = picture->flags & DRV_GPU_VP9_SEGMENT_ABSOLUTE;
	if (absolute != 0U)
		table[VP9_TABLE_ABSOLUTE_AT] = 1U;
}

/* Reports the word of one segment's values; a feature the segment has not holds 0. */
static uint32_t
vp9_segment_word(
	const struct drv_gpu_vp9_picture *picture,
	unsigned segment)
{
	uint32_t enabled;
	uint32_t value;
	uint32_t word;

	/* The features the segment has decide which values it keeps. */
	enabled = picture->segment_enabled[segment];
	word = 0U;

	/* The quantizer's value in the low half. */
	if ((enabled & (1U << DRV_GPU_VP9_FEATURE_QUANTIZER)) != 0U) {
		value = (uint32_t)picture->segment_value[segment][DRV_GPU_VP9_FEATURE_QUANTIZER];
		word |= value & VP9_SEGMENT_QUANTIZER_MASK;
	}

	/* The loop filter's value in the third byte. */
	if ((enabled & (1U << DRV_GPU_VP9_FEATURE_FILTER)) != 0U) {
		value = (uint32_t)picture->segment_value[segment][DRV_GPU_VP9_FEATURE_FILTER];
		word |= (value & VP9_SEGMENT_FILTER_MASK) << VP9_SEGMENT_FILTER_SHIFT;
	}

	/* The reference in the low half of the fourth byte. */
	if ((enabled & (1U << DRV_GPU_VP9_FEATURE_REFERENCE)) != 0U) {
		value = (uint32_t)picture->segment_value[segment][DRV_GPU_VP9_FEATURE_REFERENCE];
		word |= (value & VP9_SEGMENT_REFERENCE_MASK) << VP9_SEGMENT_REFERENCE_SHIFT;
	}

	/* Succeeded: the word. */
	return word;
}

/* Rounds a value up to a boundary that is a power of two. */
static uint32_t
vp9_align(
	uint32_t value,
	uint32_t boundary)
{
	/* Succeeded: the rounded value. */
	return (value + boundary - 1U) & ~(boundary - 1U);
}

/* Reports the pitch in samples of the hidden DPB for a largest width. */
static uint32_t
vp9_dpb_pitch(
	uint32_t width)
{
	uint32_t pitch;

	/* A narrow picture takes the least width before the alignment. */
	pitch = width;
	if (pitch < VP9_DPB_PITCH_LEAST)
		pitch = VP9_DPB_PITCH_LEAST;

	/* Puts it on the pitch's boundary. */
	pitch = vp9_align(pitch, VP9_DPB_PITCH_ALIGN);

	/* Succeeded: the pitch. */
	return pitch;
}
