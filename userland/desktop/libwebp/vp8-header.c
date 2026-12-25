/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frame header of a lossy key frame.
 */

#include "vp8-header.h"

#include <errno.h>
#include <string.h>

/* The start code that follows the frame tag of a key frame (RFC 6386 9.1). */
#define HEADER_START_CODE_0		0x9dU
#define HEADER_START_CODE_1		0x01U
#define HEADER_START_CODE_2		0x2aU

/* The highest version number a key frame may carry (RFC 6386 9.1). */
#define HEADER_VERSION_MAX		3U

/* The bytes of one token partition size in the partition table (RFC 6386 9.5). */
#define HEADER_PARTITION_ENTRY		3U

/* The quantizer index range that the lookup tables cover (RFC 6386 14.1). */
#define HEADER_QINDEX_MAX		127

/*
 * The range a quantizer index is first limited to before a delta of at most
 * 15 is added: any index above 142 or below -15 ends clamped at 127 or 0
 * whatever the delta is, so limiting it early changes no result and keeps
 * the sum from overflowing.
 */
#define HEADER_QINDEX_GUARD		256

/* Forward declarations of the static functions. */
static int32_t header_table_index(int32_t q);
static int32_t header_read_optional_signed(struct webpc_bool *first, unsigned bits);
static void header_read_segmentation(struct webpc_bool *first, struct webpc_vp8_segmentation *segmentation);
static void header_read_filter(struct webpc_bool *first, struct webpc_vp8_smoothing *filter);
static void header_read_quant(struct webpc_bool *first, struct webpc_vp8_header *header);
static void header_read_coeff_probs(struct webpc_bool *first, struct webpc_vp8_header *header);
static int header_read_partitions(struct webpc_vp8_header *header, const uint8_t *rest, size_t rest_size);
static void header_build_dequant(struct webpc_vp8_header *header);

/*
 * Reads the uncompressed data chunk of a key frame (RFC 6386 9.1, 19.1) from
 * data (size bytes, the frame from its tag): the tag (key frame bit 0 must
 * be 0, version at most 3, show_frame 1, first partition size), the start
 * code 9d 01 2a, width and height (low 14 bits, not 0) with their scale
 * bits.
 *
 * Procedure referenced: RFC 6386 (November 2011) sections 9.1 and 19.1 (the
 * frame tag and the key frame start code, width and height).
 */
int
webpc_vp8_read_tag(
	const uint8_t *data,
	size_t size,
	struct webpc_vp8_header *header)
{
	uint32_t tag;
	uint32_t width_field;
	uint32_t height_field;
	unsigned version;

	/* Starts from a header with nothing read. */
	memset(header, 0, sizeof(*header));

	/* A frame shorter than its tag, start code and size is cut short. */
	if (size < WEBPC_VP8_TAG_SIZE)
		return ENOBUFS;

	/* Reads the 3 byte tag: bit 0 is 0 for a key frame, then version, show_frame and the size. */
	tag = webpc_le24(data);

	/* Refuses an interframe: only key frames are decoded. */
	if ((tag & 1U) != 0U)
		return EINVAL;

	/* Refuses a version that the format does not define. */
	version = (unsigned)((tag >> 1) & 7U);
	if (version > HEADER_VERSION_MAX)
		return EINVAL;

	/* Refuses a frame that is not meant to be shown. */
	if (((tag >> 4) & 1U) == 0U)
		return EINVAL;

	/* Refuses a key frame without its start code. */
	if (data[3] != HEADER_START_CODE_0 ||
	    data[4] != HEADER_START_CODE_1 ||
	    data[5] != HEADER_START_CODE_2)
		return EINVAL;

	/* Reads the two 16 bit fields that hold 14 bits of size and 2 bits of scale each. */
	width_field = webpc_le16(data + 6);
	height_field = webpc_le16(data + 8);

	/* Keeps the fields of the tag and the size. */
	header->version = version;
	header->first_size = (size_t)(tag >> 5);
	header->width = (unsigned)(width_field & 0x3fffU);
	header->horizontal_scale = (unsigned)(width_field >> 14);
	header->height = (unsigned)(height_field & 0x3fffU);
	header->vertical_scale = (unsigned)(height_field >> 14);

	/* Refuses an image without area. */
	if (header->width == 0U)
		return EINVAL;
	if (header->height == 0U)
		return EINVAL;

	/* Succeeded: the tag and size are in header. */
	return 0;
}

/*
 * Reads the rest of the key frame's header (RFC 6386 19.2, in its order,
 * with 9.2 to 9.11): starts first on the first partition (data +
 * WEBPC_VP8_TAG_SIZE, header->first_size bytes, which must fit in size, else
 * ENOBUFS), reads color_space, clamping_type, the segmentation, the filter
 * controls, log2_nbr_of_dct_partitions, the quantizer indices,
 * refresh_entropy_probs (read and dropped), the token probability updates
 * from the defaults, and the skip flag and probability.
 *
 * Procedure referenced: RFC 6386 (November 2011) sections 9.2 to 9.6, 9.9,
 * 9.11 and 19.2 (the order of the key frame header), and section 20.4
 * (the order of the partitions and the dequantization).
 */
int
webpc_vp8_read_header(
	const uint8_t *data,
	size_t size,
	struct webpc_vp8_header *header,
	struct webpc_bool *first)
{
	size_t after_tag;
	size_t after_first;
	uint32_t literal;
	int ended;
	int error;

	/* The first partition must lie inside the data after the tag. */
	if (size < WEBPC_VP8_TAG_SIZE)
		return ENOBUFS;
	after_tag = size - WEBPC_VP8_TAG_SIZE;
	if (header->first_size > after_tag)
		return ENOBUFS;
	after_first = after_tag - header->first_size;

	/* Starts the boolean decoder at the first partition. */
	webpc_bool_init(first, data + WEBPC_VP8_TAG_SIZE, header->first_size);

	/* Reads color_space and clamping_type; neither changes the decoding. */
	literal = webpc_bool_literal(first, 1U);
	header->color_space = (int)literal;
	literal = webpc_bool_literal(first, 1U);
	header->clamping_type = (int)literal;

	/* Reads the segmentation, the loop filter controls and the partition count. */
	header_read_segmentation(first, &header->segmentation);
	header_read_filter(first, &header->filter);
	literal = webpc_bool_literal(first, 2U);
	header->partition_count = 1U << literal;

	/* Reads the quantizer indices. */
	header_read_quant(first, header);

	/* Reads refresh_entropy_probs and drops it: a still image has no next frame. */
	literal = webpc_bool_literal(first, 1U);
	UNUSED_PARAMETER(literal);

	/* Reads the token probability updates, starting from the defaults. */
	header_read_coeff_probs(first, header);

	/* Reads mb_no_coeff_skip and, when it is set, prob_skip_false. */
	literal = webpc_bool_literal(first, 1U);
	header->sends_absence_flag = (int)literal;
	header->coefficient_chance = 0U;
	if (header->sends_absence_flag != 0) {
		literal = webpc_bool_literal(first, 8U);
		header->coefficient_chance = (unsigned)literal;
	}

	/* A header that read past the first partition's end was cut short. */
	ended = webpc_bool_ended(first);
	if (ended != 0)
		return ENOBUFS;

	/* Splits what follows the first partition into the token partitions. */
	error = header_read_partitions(header, data + WEBPC_VP8_TAG_SIZE + header->first_size, after_first);
	if (error != 0)
		return error;

	/* Builds the dequantization factors of each segment. */
	header_build_dequant(header);

	/* Succeeded: the header is complete and first stands at the first macroblock header. */
	return 0;
}

/*
 * Builds one segment's dequantization factors from its quantizer index q
 * (any value, not clamped by itself) and the five deltas of header (RFC 6386
 * 14.1 and 20.4): y1 DC from q + luma_dc_offset, y1 AC from q, y2 from q +
 * second_order_dc_offset and q + second_order_ac_offset, uv from q +
 * chroma_dc_offset and q + chroma_ac_offset; each index is clamped to 0..127
 * and looked up (webpc_vp8_dc_q for DC, webpc_vp8_ac_q for AC); then y2[0]
 * is doubled, y2[1] is multiplied by 155 and divided by 100 and raised to 8
 * when below, and uv[0] is lowered to 132 when above.
 *
 * Procedure referenced: RFC 6386 (November 2011) section 14.1 (the
 * dequantization indices and the adjusted Y2 and chroma factors) and
 * section 20.4.
 */
void
webpc_vp8_dequant_build(
	int32_t q,
	const struct webpc_vp8_header *header,
	struct webpc_vp8_dequant *out)
{
	int32_t y1_dc_index;
	int32_t y2_dc_index;
	int32_t y2_ac_index;
	int32_t uv_dc_index;
	int32_t uv_ac_index;
	int32_t y1_ac_index;
	int32_t y2_ac;

	/* Limits q early so that adding a delta cannot overflow; no result changes. */
	if (q > HEADER_QINDEX_GUARD)
		q = HEADER_QINDEX_GUARD;
	if (q < -HEADER_QINDEX_GUARD)
		q = -HEADER_QINDEX_GUARD;

	/* Clamps each index to the range of the lookup tables. */
	y1_dc_index = header_table_index(q + header->luma_dc_offset);
	y2_dc_index = header_table_index(q + header->second_order_dc_offset);
	y2_ac_index = header_table_index(q + header->second_order_ac_offset);
	uv_dc_index = header_table_index(q + header->chroma_dc_offset);
	uv_ac_index = header_table_index(q + header->chroma_ac_offset);

	/* Looks up the factors of the Y plane; its AC index is q itself. */
	out->y1[0] = (int32_t)webpc_vp8_dc_q[y1_dc_index];
	y1_ac_index = header_table_index(q);
	out->y1[1] = (int32_t)webpc_vp8_ac_q[y1_ac_index];

	/* Looks up the Y2 factors: the DC one is doubled, the AC one scaled by 155/100 with a floor of 8. */
	out->y2[0] = (int32_t)webpc_vp8_dc_q[y2_dc_index] * 2;
	y2_ac = (int32_t)webpc_vp8_ac_q[y2_ac_index] * 155 / 100;
	if (y2_ac < 8)
		y2_ac = 8;
	out->y2[1] = y2_ac;

	/* Looks up the chroma factors: the DC one is capped at 132. */
	out->uv[0] = (int32_t)webpc_vp8_dc_q[uv_dc_index];
	if (out->uv[0] > 132)
		out->uv[0] = 132;
	out->uv[1] = (int32_t)webpc_vp8_ac_q[uv_ac_index];
}

/* Clamps a quantizer index to 0..127 (RFC 6386 14.1). */
static int32_t
header_table_index(
	int32_t q)
{
	/* Limits the index to the lookup tables' first and last entries. */
	if (q < 0)
		return 0;
	if (q > HEADER_QINDEX_MAX)
		return HEADER_QINDEX_MAX;

	/* The index is already inside the tables. */
	return q;
}

/*
 * Reads a value that may be absent: a flag bit, and when it is set a
 * magnitude of bits bits and a sign; an absent value is 0 (RFC 6386 9.3,
 * 9.4, 9.6).
 */
static int32_t
header_read_optional_signed(
	struct webpc_bool *first,
	unsigned bits)
{
	uint32_t flag;
	int32_t value;

	/* Reads the flag that says whether the value is sent. */
	flag = webpc_bool_literal(first, 1U);
	if (flag == 0U)
		return 0;

	/* Reads the magnitude and the sign. */
	value = webpc_bool_signed(first, bits);

	/* The value that was sent. */
	return value;
}

/*
 * Reads segmentation_enabled and update_segmentation() (RFC 6386 9.3,
 * 19.2); the values start as a key frame's do (vp8-header.h).
 */
static void
header_read_segmentation(
	struct webpc_bool *first,
	struct webpc_vp8_segmentation *segmentation)
{
	uint32_t literal;
	unsigned index;

	/* A key frame starts from no segmentation, no values and unsent probabilities. */
	memset(segmentation, 0, sizeof(*segmentation));
	segmentation->id_probabilities[0] = 255U;
	segmentation->id_probabilities[1] = 255U;
	segmentation->id_probabilities[2] = 255U;

	/* Reads segmentation_enabled; the rest is only sent when it is set. */
	literal = webpc_bool_literal(first, 1U);
	segmentation->enabled = (int)literal;
	if (segmentation->enabled == 0)
		return;

	/* Reads whether the segment map and the segment values are updated. */
	literal = webpc_bool_literal(first, 1U);
	segmentation->sends_region_index = (int)literal;
	literal = webpc_bool_literal(first, 1U);
	segmentation->features_sent = (int)literal;

	/* Reads the segment values: the mode, then four quantizers and four filter levels. */
	if (segmentation->features_sent != 0) {
		literal = webpc_bool_literal(first, 1U);
		segmentation->absolute = (int)literal;

		/* Reads the quantizer of each segment: 7 bits and a sign. */
		for (index = 0U; index < WEBPC_VP8_SEGMENTS; index++)
			segmentation->quantizer[index] = header_read_optional_signed(first, 7U);

		/* Reads the filter level of each segment: 6 bits and a sign. */
		for (index = 0U; index < WEBPC_VP8_SEGMENTS; index++)
			segmentation->filter_level[index] = header_read_optional_signed(first, 6U);
	}

	/* Reads the probabilities of the segment id tree: a flag and 8 bits each, 255 when unsent. */
	if (segmentation->sends_region_index != 0) {
		for (index = 0U; index < 3U; index++) {
			literal = webpc_bool_literal(first, 1U);

			/* A set flag is followed by the probability itself. */
			if (literal != 0U) {
				literal = webpc_bool_literal(first, 8U);
				segmentation->id_probabilities[index] = (uint8_t)literal;
			}
		}
	}
}

/*
 * Reads filter_type, loop_filter_level, sharpness_level and
 * mb_lf_adjustments() (RFC 6386 9.4, 19.2).
 */
static void
header_read_filter(
	struct webpc_bool *first,
	struct webpc_vp8_smoothing *filter)
{
	uint32_t literal;
	unsigned index;

	/* A key frame starts from no deltas. */
	memset(filter, 0, sizeof(*filter));

	/* Reads the filter type, level and sharpness. */
	literal = webpc_bool_literal(first, 1U);
	filter->uses_lightweight_kernel = (int)literal;
	literal = webpc_bool_literal(first, 6U);
	filter->base_strength = (int)literal;
	literal = webpc_bool_literal(first, 3U);
	filter->detail_preservation = (int)literal;

	/* Reads loop_filter_adj_enable; the deltas only follow when it is set. */
	literal = webpc_bool_literal(first, 1U);
	filter->adjusts_by_block_kind = (int)literal;
	if (filter->adjusts_by_block_kind == 0)
		return;

	/* Reads mode_ref_lf_delta_update; the values only follow when it is set. */
	literal = webpc_bool_literal(first, 1U);
	if (literal == 0U)
		return;

	/* Reads the four reference frame deltas, then the four mode deltas: 6 bits and a sign each. */
	for (index = 0U; index < 4U; index++)
		filter->reference_adjustment[index] = header_read_optional_signed(first, 6U);
	for (index = 0U; index < 4U; index++)
		filter->mode_adjustment[index] = header_read_optional_signed(first, 6U);
}

/* Reads quant_indices(): y_ac_qi and the five optional deltas (RFC 6386 9.6, 19.2). */
static void
header_read_quant(
	struct webpc_bool *first,
	struct webpc_vp8_header *header)
{
	uint32_t literal;

	/* Reads the base index, which is also the Y AC index. */
	literal = webpc_bool_literal(first, 7U);
	header->primary_step_index = (int32_t)literal;

	/* Reads the deltas in the order of the format: 4 bits and a sign each, 0 when absent. */
	header->luma_dc_offset = header_read_optional_signed(first, 4U);
	header->second_order_dc_offset = header_read_optional_signed(first, 4U);
	header->second_order_ac_offset = header_read_optional_signed(first, 4U);
	header->chroma_dc_offset = header_read_optional_signed(first, 4U);
	header->chroma_ac_offset = header_read_optional_signed(first, 4U);
}

/*
 * Reads token_prob_update() starting from the default probabilities: for
 * each probability a bool with the probability of updating it, and when it
 * is 1 the new value in 8 bits (RFC 6386 13.4, 19.2).
 *
 * Procedure referenced: RFC 6386 (November 2011) section 13.4.
 */
static void
header_read_coeff_probs(
	struct webpc_bool *first,
	struct webpc_vp8_header *header)
{
	uint32_t literal;
	int update;
	unsigned type;
	unsigned band;
	unsigned context;
	unsigned node;

	/* Starts from the default probabilities. */
	memcpy(header->coeff_probs, webpc_vp8_coeff_default, sizeof(header->coeff_probs));

	/* Visits every probability in the order of the format. */
	for (type = 0U; type < WEBPC_VP8_COEFF_TYPES; type++) {
		for (band = 0U; band < WEBPC_VP8_COEFF_BANDS; band++) {
			for (context = 0U; context < WEBPC_VP8_COEFF_CONTEXTS; context++) {
				for (node = 0U; node < WEBPC_VP8_COEFF_NODES; node++) {
					/* Reads whether this probability is updated, with its own probability. */
					update = webpc_bool_read(first, webpc_vp8_coeff_update[type][band][context][node]);
					if (update != 0) {
						/* Takes the new probability. */
						literal = webpc_bool_literal(first, 8U);
						header->coeff_probs[type][band][context][node] = (uint8_t)literal;
					}
				}
			}
		}
	}
}

/*
 * Splits what follows the first partition (rest, rest_size bytes) into the
 * token partitions: a table of partition_count - 1 sizes of 3 bytes, then
 * the partitions.  Where each partition starts is worked out first, from
 * the sizes added up and held at the end of the data; the last partition
 * takes what remains and must not be empty.  ENOBUFS when the table does
 * not fit or the last partition is empty.
 *
 * Procedure referenced: RFC 6386 (November 2011) section 9.5.
 */
static int
header_read_partitions(
	struct webpc_vp8_header *header,
	const uint8_t *rest,
	size_t rest_size)
{
	size_t bounds[WEBPC_VP8_TOKEN_STREAMS_LIMIT + 1U];
	size_t table_size;
	size_t length;
	size_t left;
	unsigned count;
	unsigned index;

	/* The size table comes first and must lie inside the data. */
	count = header->partition_count;
	table_size = (size_t)(count - 1U) * HEADER_PARTITION_ENTRY;
	if (table_size > rest_size)
		return ENOBUFS;

	/* The first partition starts after the table, the others each where the one before ends. */
	bounds[0] = table_size;
	for (index = 0U; index + 1U < count; index++) {
		length = webpc_le24(rest + (size_t)index * HEADER_PARTITION_ENTRY);
		left = rest_size - bounds[index];
		if (length > left)
			length = left;
		bounds[index + 1U] = bounds[index] + length;
	}

	/* The last partition ends where the data does. */
	bounds[count] = rest_size;
	if (bounds[count - 1U] == rest_size)
		return ENOBUFS;

	/* Gives each partition its place and size. */
	for (index = 0U; index < count; index++) {
		header->partitions[index] = rest + bounds[index];
		header->partition_sizes[index] = bounds[index + 1U] - bounds[index];
	}

	/* Succeeded: the partitions are in header. */
	return 0;
}

/*
 * Builds the dequantization factors of the four segments: from
 * primary_step_index when segmentation is off, otherwise from each segment's
 * quantizer, as it is (absolute) or added to primary_step_index (delta); the
 * index is not clamped here (RFC 6386 20.4).
 */
static void
header_build_dequant(
	struct webpc_vp8_header *header)
{
	int32_t q;
	unsigned index;

	/* Builds the factors of each segment. */
	for (index = 0U; index < WEBPC_VP8_SEGMENTS; index++) {
		q = header->primary_step_index;
		if (header->segmentation.enabled != 0) {
			/* The segment's quantizer replaces the base index or is added to it. */
			if (header->segmentation.absolute != 0)
				q = header->segmentation.quantizer[index];
			else
				q = header->primary_step_index + header->segmentation.quantizer[index];
		}

		/* Builds this segment's factors. */
		webpc_vp8_dequant_build(q, header, &header->dequant[index]);
	}
}
