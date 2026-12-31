/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VP9 frame contexts kept in software (see vp9-entropy.h): before a
 * picture the contexts its header resets are reset and its compressed header
 * is read into a copy of the one it uses; after a successful decode that
 * context is left as it was, takes the header's changes, or is adapted from
 * the counts.
 *
 * Rules and values referenced: VP9 Bitstream & Decoding Process
 * Specification v0.6, sections 6.1.2 (refreshing the probabilities), 6.2
 * (the contexts a frame's start resets), 6.3 (the compressed header), 7.2
 * (its semantics), 8.4.2 to 8.4.4 (adaptation), 9.2 (the boolean decoder)
 * and 9.3.1 (the trees).
 *
 * It touches no hardware, so a host test runs it.
 */

#include "vp9-entropy.h"

#include <uapi/errno.h>

#include <stdbool.h>
#include <stdint.h>

/* The probability of a bit as likely 0 as 1, and of the bit that says a probability changes. */
#define VP9_EVEN_PROBABILITY		128U
#define VP9_UPDATE_PROBABILITY		252U

/* The bits a new motion vector probability is sent in. */
#define VP9_MOTION_BITS			7U

/* The reset_context values that reset the one context the header names, and all four. */
#define VP9_RESET_ONE			2U
#define VP9_RESET_ALL			3U

/* The picture's filter when each block chooses its own. */
#define VP9_FILTER_SWITCHABLE		4U

/* The reference names, which also number the bits of sign_bias. */
#define VP9_REFERENCE_LAST		1U
#define VP9_REFERENCE_GOLDEN		2U
#define VP9_REFERENCE_ALTREF		3U

/* The dimensions of the coefficient probabilities; band 0 has fewer contexts than the others. */
#define VP9_TRANSFORM_SIZES		4U
#define VP9_PLANES			2U
#define VP9_BLOCK_KINDS			2U
#define VP9_BANDS			6U
#define VP9_FIRST_BAND_CONTEXTS		3U
#define VP9_BAND_CONTEXTS		6U
#define VP9_COEFFICIENT_NODES		3U

/* How far the counts move a probability (specification 8.4.2 to 8.4.4). */
#define VP9_COEFFICIENT_SATURATION	24U
#define VP9_COEFFICIENT_FACTOR		112U
#define VP9_COEFFICIENT_FACTOR_AFTER_KEY 128U
#define VP9_MODE_SATURATION		20U
#define VP9_MODE_FACTOR			128U

/* The most inner nodes a tree has: the one of the motion classes. */
#define VP9_TREE_NODES_MAX		10U

/*
 * The arithmetic decoder of a compressed header; failed is set when a bit
 * past its end was needed.
 */
struct vp9_bits {
	const uint8_t *bytes;
	uint32_t length;
	uint32_t at;		/* the next bit, from the most significant of the first byte */
	uint32_t value;
	uint32_t range;
	bool failed;
};

/*
 * The value each index of a probability's change stands for (the inverse map
 * of specification 6.3.5): 7 to 254 in steps of 13, then the rest of 1 to
 * 253 in order, then 253.
 */
static const uint8_t vp9_delta_values[] = {
	  7,  20,  33,  46,  59,  72,  85,  98, 111, 124, 137, 150, 163, 176, 189,
	202, 215, 228, 241, 254,   1,   2,   3,   4,   5,   6,   8,   9,  10,  11,
	 12,  13,  14,  15,  16,  17,  18,  19,  21,  22,  23,  24,  25,  26,  27,
	 28,  29,  30,  31,  32,  34,  35,  36,  37,  38,  39,  40,  41,  42,  43,
	 44,  45,  47,  48,  49,  50,  51,  52,  53,  54,  55,  56,  57,  58,  60,
	 61,  62,  63,  64,  65,  66,  67,  68,  69,  70,  71,  73,  74,  75,  76,
	 77,  78,  79,  80,  81,  82,  83,  84,  86,  87,  88,  89,  90,  91,  92,
	 93,  94,  95,  96,  97,  99, 100, 101, 102, 103, 104, 105, 106, 107, 108,
	109, 110, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 125,
	126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136, 138, 139, 140, 141,
	142, 143, 144, 145, 146, 147, 148, 149, 151, 152, 153, 154, 155, 156, 157,
	158, 159, 160, 161, 162, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173,
	174, 175, 177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 190,
	191, 192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 203, 204, 205, 206,
	207, 208, 209, 210, 211, 212, 213, 214, 216, 217, 218, 219, 220, 221, 222,
	223, 224, 225, 226, 227, 229, 230, 231, 232, 233, 234, 235, 236, 237, 238,
	239, 240, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251, 252, 253, 253,
};

/* An index of a change is at most 254, so it always stays within the table. */
_Static_assert(sizeof(vp9_delta_values) / sizeof(vp9_delta_values[0]) == 255U, "one value for each index of a change");

/*
 * The trees of specification 9.3.1 that the probabilities of a syntax element
 * of more than two values belong to.  Node i has probability i and the two
 * entries at 2 * i; a positive entry x is node x / 2, another is the value
 * -x.  A child's node is always after its parent's.
 */
static const int8_t vp9_tree_three[] = { 0, 2, -1, -2 };		/* filter, 16x16 transform */
static const int8_t vp9_tree_four[] = { 0, 2, -1, 4, -2, -3 };		/* partition, motion joint and fraction, 32x32 transform */
static const int8_t vp9_tree_inter_mode[] = { -2, 2, 0, 4, -1, -3 };
static const int8_t vp9_tree_intra_mode[] = { 0, 2, -9, 4, -1, 6, 8, 12, -2, 10, -4, -5, -3, 14, -8, 16, -6, -7 };
static const int8_t vp9_tree_motion_class[] = { 0, 2, -1, 4, 6, 8, -2, -3, 10, 12, -4, -5, -6, 14, 16, 18, -7, -8, -9, -10 };

static void vp9_prepare_contexts(struct drv_gpu_vp9_entropy *entropy, const struct drv_gpu_vp9_picture *picture, struct drv_gpu_vp9_entropy_frame *frame);
static int vp9_bits_open(struct vp9_bits *bits, const uint8_t *header, uint32_t bytes);
static uint32_t vp9_bits_next(struct vp9_bits *bits);
static uint32_t vp9_bits_bool(struct vp9_bits *bits, uint32_t probability);
static uint32_t vp9_bits_literal(struct vp9_bits *bits, uint32_t count);
static void vp9_read_header(struct vp9_bits *bits, const struct drv_gpu_vp9_picture *picture, struct drv_gpu_vp9_entropy_frame *frame);
static uint32_t vp9_read_transform_mode(struct vp9_bits *bits, const struct drv_gpu_vp9_picture *picture);
static void vp9_read_transforms(struct vp9_bits *bits, struct drv_gpu_vp9_probabilities *probabilities);
static void vp9_read_coefficients(struct vp9_bits *bits, uint32_t transform_mode, struct drv_gpu_vp9_probabilities *probabilities);
static void vp9_read_inter(struct vp9_bits *bits, const struct drv_gpu_vp9_picture *picture, struct drv_gpu_vp9_entropy_frame *frame);
static void vp9_read_reference_mode(struct vp9_bits *bits, const struct drv_gpu_vp9_picture *picture, struct drv_gpu_vp9_entropy_frame *frame);
static void vp9_read_motion(struct vp9_bits *bits, const struct drv_gpu_vp9_picture *picture, struct drv_gpu_vp9_probabilities *probabilities);
static void vp9_read_deltas(struct vp9_bits *bits, uint8_t *probabilities, uint32_t count);
static uint32_t vp9_read_delta_index(struct vp9_bits *bits);
static uint8_t vp9_remap(uint32_t delta, uint32_t probability);
static uint32_t vp9_recenter(uint32_t value, uint32_t middle);
static void vp9_read_motion_values(struct vp9_bits *bits, uint8_t *probabilities, uint32_t count);
static void vp9_adapt(struct drv_gpu_vp9_probabilities *context, const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_entropy_frame *frame, const struct drv_gpu_vp9_counts *counts, uint32_t last_key);
static void vp9_keep_intra(struct drv_gpu_vp9_probabilities *context, const struct drv_gpu_vp9_probabilities *header);
static void vp9_adapt_coefficients(struct drv_gpu_vp9_probabilities *context, const struct drv_gpu_vp9_counts *counts, uint32_t factor);
static void vp9_adapt_modes(struct drv_gpu_vp9_probabilities *context, const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_entropy_frame *frame, const struct drv_gpu_vp9_counts *counts);
static void vp9_adapt_motion(struct drv_gpu_vp9_probabilities *context, const struct drv_gpu_vp9_picture *picture, const struct drv_gpu_vp9_counts *counts);
static uint8_t vp9_merge(uint32_t probability, uint64_t count0, uint64_t count1, uint32_t saturation, uint32_t factor);
static void vp9_merge_binary(uint8_t *probability, const uint32_t *counts);
static void vp9_merge_tree(uint8_t *probabilities, const uint32_t *counts, const int8_t *tree, uint32_t nodes);
static uint64_t vp9_tree_count(const uint32_t *counts, const uint64_t *sums, int8_t entry);

/*
 * Puts a session's contexts before its first picture.
 *
 * Nothing is written here: the first picture's start writes all four.
 */
void
drv_gpu_vp9_entropy_reset(
	struct drv_gpu_vp9_entropy *entropy)
{
	/* The contexts hold nothing and no key frame came before. */
	entropy->needs_reset = 1U;
	entropy->last_key = 0U;
}

/*
 * Prepares the contexts for a picture and reads its compressed header.
 *
 * The context itself is not changed by the header; only frame's copy is.
 */
int
drv_gpu_vp9_entropy_begin(
	struct drv_gpu_vp9_entropy *entropy,
	const struct drv_gpu_vp9_picture *picture,
	const uint8_t *header,
	uint32_t bytes,
	struct drv_gpu_vp9_entropy_frame *frame)
{
	struct vp9_bits bits;
	int error;

	/* Resets what the frame's start resets and copies the context it uses. */
	vp9_prepare_contexts(entropy, picture, frame);

	/* Starts the decoder on the header. */
	error = vp9_bits_open(&bits, header, bytes);
	if (error != 0)
		return error;

	/* Reads the header's changes into the copy. */
	vp9_read_header(&bits, picture, frame);

	/* A header that ended before its syntax did is not one. */
	if (bits.failed)
		return EBADMSG;

	return 0;
}

/*
 * Reports whether the end of the picture reads the counts.
 *
 * Only a picture that is kept in its context and is neither error resilient
 * nor parallel adapts.
 */
bool
drv_gpu_vp9_entropy_adapts(
	const struct drv_gpu_vp9_picture *picture)
{
	/* These two take the header's probabilities as they are. */
	if ((picture->flags & (DRV_GPU_VP9_ERROR_RESILIENT | DRV_GPU_VP9_PARALLEL)) != 0U)
		return false;

	/* A picture that does not refresh its context adapts nothing. */
	if ((picture->flags & DRV_GPU_VP9_REFRESH_CONTEXT) == 0U)
		return false;

	return true;
}

/*
 * Leaves the contexts for the next picture after a successful decode.
 */
void
drv_gpu_vp9_entropy_end(
	struct drv_gpu_vp9_entropy *entropy,
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_entropy_frame *frame,
	const struct drv_gpu_vp9_counts *counts)
{
	struct drv_gpu_vp9_probabilities *context;
	bool adapts;

	/* Refreshes the context: adapted, or with the header's changes only. */
	context = &entropy->contexts[frame->context];
	adapts = drv_gpu_vp9_entropy_adapts(picture);
	if (adapts) {
		vp9_adapt(context, picture, frame, counts, entropy->last_key);
	} else if ((picture->flags & DRV_GPU_VP9_REFRESH_CONTEXT) != 0U) {
		*context = frame->probabilities;
	}

	/* What the next picture's adaptation depends on. */
	entropy->last_key = 0U;
	if ((picture->flags & DRV_GPU_VP9_KEY) != 0U)
		entropy->last_key = 1U;

	entropy->needs_reset = 0U;
}

/*
 * Records that a picture was skipped or failed.
 *
 * The contexts no longer follow the stream, so the next picture starts from
 * the defaults.
 */
void
drv_gpu_vp9_entropy_lost(
	struct drv_gpu_vp9_entropy *entropy)
{
	/* The same state as before the first picture. */
	drv_gpu_vp9_entropy_reset(entropy);
}

/* Resets the contexts the picture's start resets and copies the one it uses into frame. */
static void
vp9_prepare_contexts(
	struct drv_gpu_vp9_entropy *entropy,
	const struct drv_gpu_vp9_picture *picture,
	struct drv_gpu_vp9_entropy_frame *frame)
{
	uint32_t intra;
	uint32_t intra_only;
	uint32_t error_resilient;
	uint32_t key;
	uint32_t all;
	uint32_t index;

	/* What decides which contexts are reset and which is used. */
	key = picture->flags & DRV_GPU_VP9_KEY;
	intra_only = picture->flags & DRV_GPU_VP9_INTRA_ONLY;
	intra = picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY);
	error_resilient = picture->flags & DRV_GPU_VP9_ERROR_RESILIENT;

	/* Whether all four contexts go back to the defaults. */
	all = 0U;
	if (entropy->needs_reset != 0U) {
		all = 1U;
	} else if (key != 0U || error_resilient != 0U) {
		all = 1U;
	} else if (intra_only != 0U && picture->reset_context == VP9_RESET_ALL) {
		all = 1U;
	}

	/* Resets all four, or the one an intra-only frame names. */
	if (all != 0U) {
		for (index = 0U; index < DRV_GPU_VP9_CONTEXTS; index++)
			entropy->contexts[index] = drv_gpu_vp9_default_probabilities;
	} else if (intra_only != 0U && picture->reset_context == VP9_RESET_ONE) {
		entropy->contexts[picture->context] = drv_gpu_vp9_default_probabilities;
	}

	/* Intra and error resilient frames use the first context, others the one the header names. */
	frame->context = picture->context;
	if (intra != 0U || error_resilient != 0U)
		frame->context = 0U;

	/* The header's changes are applied to a copy. */
	frame->probabilities = entropy->contexts[frame->context];
}

/* Starts the decoder on a header and reads its marker bit (specification 9.2.1). */
static int
vp9_bits_open(
	struct vp9_bits *bits,
	const uint8_t *header,
	uint32_t bytes)
{
	uint32_t marker;

	/* An empty header has not even the first byte. */
	if (bytes == 0U)
		return EBADMSG;

	/* The first byte is the value the range starts with. */
	bits->bytes = header;
	bits->length = bytes;
	bits->at = 8U;
	bits->value = header[0];
	bits->range = 255U;
	bits->failed = false;

	/* The first bit must be 0. */
	marker = vp9_bits_bool(bits, VP9_EVEN_PROBABILITY);
	if (marker != 0U)
		return EBADMSG;

	return 0;
}

/* Reads the next bit of the header's bytes, or 0 and fails past their end. */
static uint32_t
vp9_bits_next(
	struct vp9_bits *bits)
{
	uint32_t index;
	uint32_t shift;

	/* Nothing past the header is read. */
	index = bits->at >> 3;
	if (index >= bits->length) {
		bits->failed = true;
		return 0U;
	}

	/* Takes the bit, the most significant of a byte first. */
	shift = 7U - (bits->at & 7U);
	bits->at++;

	return ((uint32_t)bits->bytes[index] >> shift) & 1U;
}

/* Reads one bit that is 0 with the probability out of 256 (specification 9.2.2). */
static uint32_t
vp9_bits_bool(
	struct vp9_bits *bits,
	uint32_t probability)
{
	uint32_t split;
	uint32_t bit;
	uint32_t next;

	/* The part of the range that stands for 0. */
	split = 1U + (((bits->range - 1U) * probability) >> 8);

	/* The value's part of the range is the bit. */
	if (bits->value < split) {
		bits->range = split;
		bit = 0U;
	} else {
		bits->range -= split;
		bits->value -= split;
		bit = 1U;
	}

	/* Doubles the range back to at least half of its full size. */
	while (bits->range < 128U) {
		next = vp9_bits_next(bits);
		bits->range <<= 1;
		bits->value = (bits->value << 1) | next;
	}

	return bit;
}

/* Reads a number of count bits, the most significant first. */
static uint32_t
vp9_bits_literal(
	struct vp9_bits *bits,
	uint32_t count)
{
	uint32_t number;
	uint32_t index;
	uint32_t bit;

	/* Each bit is as likely either way. */
	number = 0U;
	for (index = 0U; index < count; index++) {
		bit = vp9_bits_bool(bits, VP9_EVEN_PROBABILITY);
		number = (number << 1) | bit;
	}

	return number;
}

/* Reads the compressed header into frame (specification 6.3), in the order of its syntax. */
static void
vp9_read_header(
	struct vp9_bits *bits,
	const struct drv_gpu_vp9_picture *picture,
	struct drv_gpu_vp9_entropy_frame *frame)
{
	struct drv_gpu_vp9_probabilities *probabilities;

	probabilities = &frame->probabilities;

	/* Intra frames predict from no reference. */
	frame->reference_mode = DRV_GPU_VP9_REFERENCE_SINGLE;
	frame->fixed_reference = 0U;
	frame->variable_reference[0] = 0U;
	frame->variable_reference[1] = 0U;

	/* The transform mode, and the probabilities of its choice when blocks choose. */
	frame->transform_mode = vp9_read_transform_mode(bits, picture);
	if (frame->transform_mode == DRV_GPU_VP9_TRANSFORM_SELECT)
		vp9_read_transforms(bits, probabilities);

	/* The coefficients and the skip flag. */
	vp9_read_coefficients(bits, frame->transform_mode, probabilities);
	vp9_read_deltas(bits, probabilities->skip, 3U);

	/* The rest is sent for inter frames only. */
	if ((picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY)) != 0U)
		return;

	vp9_read_inter(bits, picture, frame);
	vp9_read_motion(bits, picture, probabilities);
}

/* Reads how the transform sizes are chosen (specification 6.3.1). */
static uint32_t
vp9_read_transform_mode(
	struct vp9_bits *bits,
	const struct drv_gpu_vp9_picture *picture)
{
	uint32_t mode;
	uint32_t more;

	/* A lossless frame has only 4x4 transforms and sends nothing. */
	if (picture->quantizer == 0U &&
	    picture->delta_y_dc == 0 &&
	    picture->delta_uv_dc == 0 &&
	    picture->delta_uv_ac == 0)
		return 0U;

	mode = vp9_bits_literal(bits, 2U);

	/* The two greatest modes need one more bit. */
	if (mode == 3U) {
		more = vp9_bits_literal(bits, 1U);
		mode += more;
	}

	return mode;
}

/* Reads the changes of the transform size probabilities (specification 6.3.2). */
static void
vp9_read_transforms(
	struct vp9_bits *bits,
	struct drv_gpu_vp9_probabilities *probabilities)
{
	uint32_t index;

	/* The blocks whose largest is 8x8, then 16x16, then 32x32. */
	for (index = 0U; index < 2U; index++)
		vp9_read_deltas(bits, probabilities->transform8[index], 1U);
	for (index = 0U; index < 2U; index++)
		vp9_read_deltas(bits, probabilities->transform16[index], 2U);
	for (index = 0U; index < 2U; index++)
		vp9_read_deltas(bits, probabilities->transform32[index], 3U);
}

/* Reads the changes of the coefficient probabilities (specification 6.3.7). */
static void
vp9_read_coefficients(
	struct vp9_bits *bits,
	uint32_t transform_mode,
	struct drv_gpu_vp9_probabilities *probabilities)
{
	uint32_t sizes;
	uint32_t size;
	uint32_t plane;
	uint32_t kind;
	uint32_t band;
	uint32_t contexts;
	uint32_t context;
	uint32_t update;

	/* The sizes the mode can use; choosing each block's can use them all. */
	sizes = transform_mode + 1U;
	if (sizes > VP9_TRANSFORM_SIZES)
		sizes = VP9_TRANSFORM_SIZES;

	/* Each size has one bit that says whether any of its probabilities change. */
	for (size = 0U; size < sizes; size++) {
		update = vp9_bits_literal(bits, 1U);
		if (update == 0U)
			continue;

		/* Every context of every band of this size. */
		for (plane = 0U; plane < VP9_PLANES; plane++) {
			for (kind = 0U; kind < VP9_BLOCK_KINDS; kind++) {
				for (band = 0U; band < VP9_BANDS; band++) {
					contexts = VP9_BAND_CONTEXTS;
					if (band == 0U)
						contexts = VP9_FIRST_BAND_CONTEXTS;

					for (context = 0U; context < contexts; context++)
						vp9_read_deltas(bits, probabilities->coefficient[size][plane][kind][band][context], VP9_COEFFICIENT_NODES);
				}
			}
		}
	}
}

/* Reads the changes of the block modes an inter frame sends (specification 6.3, after the skip flag). */
static void
vp9_read_inter(
	struct vp9_bits *bits,
	const struct drv_gpu_vp9_picture *picture,
	struct drv_gpu_vp9_entropy_frame *frame)
{
	struct drv_gpu_vp9_probabilities *probabilities;
	uint32_t index;

	/* The inter modes. */
	probabilities = &frame->probabilities;
	for (index = 0U; index < 7U; index++)
		vp9_read_deltas(bits, probabilities->inter_mode[index], 3U);

	/* The interpolation filter, when blocks choose it. */
	if (picture->filter == VP9_FILTER_SWITCHABLE) {
		for (index = 0U; index < 4U; index++)
			vp9_read_deltas(bits, probabilities->filter[index], 2U);
	}

	/* Whether a block is inter. */
	vp9_read_deltas(bits, probabilities->inter, 4U);

	/* One or two references, and the probabilities of choosing among them. */
	vp9_read_reference_mode(bits, picture, frame);
	if (frame->reference_mode == DRV_GPU_VP9_REFERENCE_SELECT)
		vp9_read_deltas(bits, probabilities->compound, 5U);
	if (frame->reference_mode != DRV_GPU_VP9_REFERENCE_COMPOUND) {
		for (index = 0U; index < 5U; index++)
			vp9_read_deltas(bits, probabilities->single_reference[index], 2U);
	}

	/* The second reference's choice, when a block may have two. */
	if (frame->reference_mode != DRV_GPU_VP9_REFERENCE_SINGLE)
		vp9_read_deltas(bits, probabilities->compound_reference, 5U);

	/* The intra modes of luma and the partitions; chroma's modes send no change. */
	for (index = 0U; index < 4U; index++)
		vp9_read_deltas(bits, probabilities->y_mode[index], 9U);
	for (index = 0U; index < 16U; index++)
		vp9_read_deltas(bits, probabilities->partition[index], 3U);
}

/* Reads whether blocks predict from one or two references (specification 6.3.12 and 7.3). */
static void
vp9_read_reference_mode(
	struct vp9_bits *bits,
	const struct drv_gpu_vp9_picture *picture,
	struct drv_gpu_vp9_entropy_frame *frame)
{
	uint32_t last;
	uint32_t golden;
	uint32_t altref;
	uint32_t compound;
	uint32_t select;

	/* The sign of each reference. */
	last = (picture->sign_bias >> VP9_REFERENCE_LAST) & 1U;
	golden = (picture->sign_bias >> VP9_REFERENCE_GOLDEN) & 1U;
	altref = (picture->sign_bias >> VP9_REFERENCE_ALTREF) & 1U;

	/* Two references are possible only when their signs differ. */
	if (golden == last && altref == last)
		return;

	compound = vp9_bits_literal(bits, 1U);
	if (compound == 0U)
		return;

	/* Every block takes two, or each chooses. */
	select = vp9_bits_literal(bits, 1U);
	frame->reference_mode = DRV_GPU_VP9_REFERENCE_COMPOUND;
	if (select != 0U)
		frame->reference_mode = DRV_GPU_VP9_REFERENCE_SELECT;

	/* The reference whose sign differs is the fixed one; the other two vary. */
	if (last == golden) {
		frame->fixed_reference = VP9_REFERENCE_ALTREF;
		frame->variable_reference[0] = VP9_REFERENCE_LAST;
		frame->variable_reference[1] = VP9_REFERENCE_GOLDEN;
	} else if (last == altref) {
		frame->fixed_reference = VP9_REFERENCE_GOLDEN;
		frame->variable_reference[0] = VP9_REFERENCE_LAST;
		frame->variable_reference[1] = VP9_REFERENCE_ALTREF;
	} else {
		frame->fixed_reference = VP9_REFERENCE_LAST;
		frame->variable_reference[0] = VP9_REFERENCE_GOLDEN;
		frame->variable_reference[1] = VP9_REFERENCE_ALTREF;
	}
}

/* Reads the changes of the motion vector probabilities (specification 6.3.16 to 6.3.18). */
static void
vp9_read_motion(
	struct vp9_bits *bits,
	const struct drv_gpu_vp9_picture *picture,
	struct drv_gpu_vp9_probabilities *probabilities)
{
	uint32_t component;
	uint32_t index;

	/* Which parts of a vector are not zero. */
	vp9_read_motion_values(bits, probabilities->motion_joint, 3U);

	/* The sign, class and integer bits of the vertical then the horizontal part. */
	for (component = 0U; component < 2U; component++) {
		vp9_read_motion_values(bits, &probabilities->motion_sign[component], 1U);
		vp9_read_motion_values(bits, probabilities->motion_class[component], 10U);
		vp9_read_motion_values(bits, &probabilities->motion_class0[component], 1U);
		vp9_read_motion_values(bits, probabilities->motion_bits[component], 10U);
	}

	/* The fractions of both parts. */
	for (component = 0U; component < 2U; component++) {
		for (index = 0U; index < 2U; index++)
			vp9_read_motion_values(bits, probabilities->motion_class0_fraction[component][index], 3U);

		vp9_read_motion_values(bits, probabilities->motion_fraction[component], 3U);
	}

	/* The eighth-pixel bits are sent only when the frame uses them. */
	if ((picture->flags & DRV_GPU_VP9_HIGH_PRECISION) == 0U)
		return;

	for (component = 0U; component < 2U; component++) {
		vp9_read_motion_values(bits, &probabilities->motion_class0_high[component], 1U);
		vp9_read_motion_values(bits, &probabilities->motion_high[component], 1U);
	}
}

/* Reads a possible change of each of count probabilities (specification 6.3.3 to 6.3.6). */
static void
vp9_read_deltas(
	struct vp9_bits *bits,
	uint8_t *probabilities,
	uint32_t count)
{
	uint32_t index;
	uint32_t update;
	uint32_t delta;

	/* A bit says whether the probability changes, and an index says how. */
	for (index = 0U; index < count; index++) {
		update = vp9_bits_bool(bits, VP9_UPDATE_PROBABILITY);
		if (update == 0U)
			continue;

		delta = vp9_read_delta_index(bits);
		probabilities[index] = vp9_remap(delta, probabilities[index]);
	}
}

/* Reads the index of a change, 0 to 254: shorter codes for the smaller ones. */
static uint32_t
vp9_read_delta_index(
	struct vp9_bits *bits)
{
	uint32_t longer;
	uint32_t number;
	uint32_t low;

	/* 0 to 15. */
	longer = vp9_bits_literal(bits, 1U);
	if (longer == 0U)
		return vp9_bits_literal(bits, 4U);

	/* 16 to 31. */
	longer = vp9_bits_literal(bits, 1U);
	if (longer == 0U)
		return vp9_bits_literal(bits, 4U) + 16U;

	/* 32 to 63. */
	longer = vp9_bits_literal(bits, 1U);
	if (longer == 0U)
		return vp9_bits_literal(bits, 5U) + 32U;

	/* 64 to 128 take seven bits, the rest one more. */
	number = vp9_bits_literal(bits, 7U);
	if (number < 65U)
		return number + 64U;

	low = vp9_bits_literal(bits, 1U);

	return (number << 1) - 1U + low;
}

/* Gives the new probability, 1 to 255, that a change's index makes of one of 1 to 255. */
static uint8_t
vp9_remap(
	uint32_t delta,
	uint32_t probability)
{
	uint32_t value;
	uint32_t middle;

	/* The change's value, and the old probability counted from 0. */
	value = vp9_delta_values[delta];
	middle = probability - 1U;

	/* Counts from the nearer end of the range. */
	if ((middle << 1) <= 255U)
		return (uint8_t)(1U + vp9_recenter(value, middle));

	return (uint8_t)(255U - vp9_recenter(value, 254U - middle));
}

/* Alternates the values around the middle: below it for odd ones, above for even ones. */
static uint32_t
vp9_recenter(
	uint32_t value,
	uint32_t middle)
{
	/* Values too far out to alternate stand for themselves. */
	if (value > 2U * middle)
		return value;

	/* An odd value counts down from the middle. */
	if ((value & 1U) != 0U)
		return middle - ((value + 1U) >> 1);

	return middle + (value >> 1);
}

/* Reads a possible replacement of each of count motion vector probabilities (specification 6.3.17). */
static void
vp9_read_motion_values(
	struct vp9_bits *bits,
	uint8_t *probabilities,
	uint32_t count)
{
	uint32_t index;
	uint32_t update;
	uint32_t number;

	/* A new value is sent whole, as an odd number. */
	for (index = 0U; index < count; index++) {
		update = vp9_bits_bool(bits, VP9_UPDATE_PROBABILITY);
		if (update == 0U)
			continue;

		number = vp9_bits_literal(bits, VP9_MOTION_BITS);
		probabilities[index] = (uint8_t)((number << 1) | 1U);
	}
}

/*
 * Adapts a context from the picture's counts (specification 6.1.2 and 8.4).
 * The context still holds the probabilities from before the header's changes,
 * and each is read once, so it is rewritten in place.
 */
static void
vp9_adapt(
	struct drv_gpu_vp9_probabilities *context,
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_entropy_frame *frame,
	const struct drv_gpu_vp9_counts *counts,
	uint32_t last_key)
{
	uint32_t intra;
	uint32_t factor;

	/* Whether the frame is predicted from itself only. */
	intra = picture->flags & (DRV_GPU_VP9_KEY | DRV_GPU_VP9_INTRA_ONLY);

	/* An intra frame keeps the header's changes of the transform and skip probabilities. */
	if (intra != 0U)
		vp9_keep_intra(context, &frame->probabilities);

	/* The coefficients follow the counts faster in the frame after a key frame. */
	factor = VP9_COEFFICIENT_FACTOR;
	if (intra == 0U && last_key != 0U)
		factor = VP9_COEFFICIENT_FACTOR_AFTER_KEY;

	vp9_adapt_coefficients(context, counts, factor);

	/* Intra frames adapt nothing else. */
	if (intra != 0U)
		return;

	vp9_adapt_modes(context, picture, frame, counts);
	vp9_adapt_motion(context, picture, counts);
}

/* Takes the transform size and skip probabilities the header left. */
static void
vp9_keep_intra(
	struct drv_gpu_vp9_probabilities *context,
	const struct drv_gpu_vp9_probabilities *header)
{
	uint32_t index;
	uint32_t node;

	/* The transform sizes, of each of their two contexts. */
	for (index = 0U; index < 2U; index++) {
		context->transform8[index][0] = header->transform8[index][0];
		for (node = 0U; node < 2U; node++)
			context->transform16[index][node] = header->transform16[index][node];
		for (node = 0U; node < 3U; node++)
			context->transform32[index][node] = header->transform32[index][node];
	}

	/* The skip flag. */
	for (index = 0U; index < 3U; index++)
		context->skip[index] = header->skip[index];
}

/* Adapts the coefficient probabilities of every size (specification 8.4.3). */
static void
vp9_adapt_coefficients(
	struct drv_gpu_vp9_probabilities *context,
	const struct drv_gpu_vp9_counts *counts,
	uint32_t factor)
{
	const uint32_t *token;
	const uint32_t *more;
	uint8_t *node;
	uint32_t size;
	uint32_t plane;
	uint32_t kind;
	uint32_t band;
	uint32_t contexts;
	uint32_t position;

	/* Every context of every band; a size the frame did not use has no counts. */
	for (size = 0U; size < VP9_TRANSFORM_SIZES; size++) {
		for (plane = 0U; plane < VP9_PLANES; plane++) {
			for (kind = 0U; kind < VP9_BLOCK_KINDS; kind++) {
				for (band = 0U; band < VP9_BANDS; band++) {
					contexts = VP9_BAND_CONTEXTS;
					if (band == 0U)
						contexts = VP9_FIRST_BAND_CONTEXTS;

					for (position = 0U; position < contexts; position++) {
						node = context->coefficient[size][plane][kind][band][position];
						token = counts->token[size][plane][kind][band][position];
						more = counts->more_coefficients[size][plane][kind][band][position];

						/* More coefficients, then zero, then one. */
						node[0] = vp9_merge(node[0], more[0], more[1], VP9_COEFFICIENT_SATURATION, factor);
						node[1] = vp9_merge(node[1], token[0], (uint64_t)token[1] + token[2], VP9_COEFFICIENT_SATURATION, factor);
						node[2] = vp9_merge(node[2], token[1], token[2], VP9_COEFFICIENT_SATURATION, factor);
					}
				}
			}
		}
	}
}

/* Adapts the block mode probabilities of an inter frame (specification 8.4.4). */
static void
vp9_adapt_modes(
	struct drv_gpu_vp9_probabilities *context,
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_entropy_frame *frame,
	const struct drv_gpu_vp9_counts *counts)
{
	uint32_t index;

	/* Whether a block is inter and whether it is skipped. */
	for (index = 0U; index < 4U; index++)
		vp9_merge_binary(&context->inter[index], counts->inter[index]);
	for (index = 0U; index < 3U; index++)
		vp9_merge_binary(&context->skip[index], counts->skip[index]);

	/* The choice of references. */
	for (index = 0U; index < 5U; index++) {
		vp9_merge_binary(&context->compound[index], counts->compound[index]);
		vp9_merge_binary(&context->compound_reference[index], counts->compound_reference[index]);
		vp9_merge_binary(&context->single_reference[index][0], counts->single_reference[index][0]);
		vp9_merge_binary(&context->single_reference[index][1], counts->single_reference[index][1]);
	}

	/* The modes and the partitions. */
	for (index = 0U; index < 7U; index++)
		vp9_merge_tree(context->inter_mode[index], counts->inter_mode[index], vp9_tree_inter_mode, 3U);
	for (index = 0U; index < 4U; index++)
		vp9_merge_tree(context->y_mode[index], counts->y_mode[index], vp9_tree_intra_mode, 9U);
	for (index = 0U; index < 10U; index++)
		vp9_merge_tree(context->uv_mode[index], counts->uv_mode[index], vp9_tree_intra_mode, 9U);
	for (index = 0U; index < 16U; index++)
		vp9_merge_tree(context->partition[index], counts->partition[index], vp9_tree_four, 3U);

	/* The filter's counts mean something only when blocks chose it. */
	if (picture->filter == VP9_FILTER_SWITCHABLE) {
		for (index = 0U; index < 4U; index++)
			vp9_merge_tree(context->filter[index], counts->filter[index], vp9_tree_three, 2U);
	}

	/* So do the transform sizes'. */
	if (frame->transform_mode != DRV_GPU_VP9_TRANSFORM_SELECT)
		return;

	for (index = 0U; index < 2U; index++) {
		vp9_merge_binary(context->transform8[index], counts->transform8[index]);
		vp9_merge_tree(context->transform16[index], counts->transform16[index], vp9_tree_three, 2U);
		vp9_merge_tree(context->transform32[index], counts->transform32[index], vp9_tree_four, 3U);
	}
}

/* Adapts the motion vector probabilities (specification 8.4.4). */
static void
vp9_adapt_motion(
	struct drv_gpu_vp9_probabilities *context,
	const struct drv_gpu_vp9_picture *picture,
	const struct drv_gpu_vp9_counts *counts)
{
	uint32_t component;
	uint32_t index;

	/* Which parts of a vector are not zero. */
	vp9_merge_tree(context->motion_joint, counts->motion_joint, vp9_tree_four, 3U);

	/* The two parts of a vector. */
	for (component = 0U; component < 2U; component++) {
		vp9_merge_binary(&context->motion_sign[component], counts->motion_sign[component]);
		vp9_merge_tree(context->motion_class[component], counts->motion_class[component], vp9_tree_motion_class, 10U);
		vp9_merge_binary(&context->motion_class0[component], counts->motion_class0[component]);

		for (index = 0U; index < 10U; index++)
			vp9_merge_binary(&context->motion_bits[component][index], counts->motion_bits[component][index]);
		for (index = 0U; index < 2U; index++)
			vp9_merge_tree(context->motion_class0_fraction[component][index], counts->motion_class0_fraction[component][index], vp9_tree_four, 3U);

		vp9_merge_tree(context->motion_fraction[component], counts->motion_fraction[component], vp9_tree_four, 3U);
	}

	/* The eighth-pixel bits are counted only when the frame uses them. */
	if ((picture->flags & DRV_GPU_VP9_HIGH_PRECISION) == 0U)
		return;

	for (component = 0U; component < 2U; component++) {
		vp9_merge_binary(&context->motion_class0_high[component], counts->motion_class0_high[component]);
		vp9_merge_binary(&context->motion_high[component], counts->motion_high[component]);
	}
}

/*
 * Moves a probability towards the share of the first of two counts
 * (specification 8.4.2); the more was counted, up to the saturation, the
 * further.  The sums are 64-bit because the counts are whatever the decoder
 * wrote.
 */
static uint8_t
vp9_merge(
	uint32_t probability,
	uint64_t count0,
	uint64_t count1,
	uint32_t saturation,
	uint32_t factor)
{
	uint64_t total;
	uint64_t share;
	uint32_t counted;
	uint32_t weight;

	/* The share of count0 as a probability of 1 to 255; even when nothing was counted. */
	total = count0 + count1;
	share = VP9_EVEN_PROBABILITY;
	if (total != 0U)
		share = (count0 * 256U + (total >> 1)) / total;
	if (share < 1U)
		share = 1U;
	if (share > 255U)
		share = 255U;

	/* How much the share weighs against the old probability, out of 256. */
	counted = saturation;
	if (total < saturation)
		counted = (uint32_t)total;
	weight = factor * counted / saturation;

	return (uint8_t)((probability * (256U - weight) + (uint32_t)share * weight + 128U) >> 8);
}

/* Adapts the probability of a value of two from the counts of 0 and of 1. */
static void
vp9_merge_binary(
	uint8_t *probability,
	const uint32_t *counts)
{
	*probability = vp9_merge(*probability, counts[0], counts[1], VP9_MODE_SATURATION, VP9_MODE_FACTOR);
}

/*
 * Adapts the probabilities of a tree's nodes: each from the counts of the
 * values below its two sides.  Children come after their parents, so walking
 * the nodes backwards has each side's sum ready.
 */
static void
vp9_merge_tree(
	uint8_t *probabilities,
	const uint32_t *counts,
	const int8_t *tree,
	uint32_t nodes)
{
	uint64_t sums[VP9_TREE_NODES_MAX];
	uint64_t left;
	uint64_t right;
	uint32_t node;
	uint32_t at;

	/* From the last node to the root. */
	for (node = nodes; node > 0U; node--) {
		at = node - 1U;
		left = vp9_tree_count(counts, sums, tree[2U * at]);
		right = vp9_tree_count(counts, sums, tree[2U * at + 1U]);

		probabilities[at] = vp9_merge(probabilities[at], left, right, VP9_MODE_SATURATION, VP9_MODE_FACTOR);
		sums[at] = left + right;
	}
}

/* Reports the count of one side of a tree's node: a value's, or a later node's sum. */
static uint64_t
vp9_tree_count(
	const uint32_t *counts,
	const uint64_t *sums,
	int8_t entry)
{
	/* A positive entry is a node; the others are values. */
	if (entry > 0)
		return sums[entry / 2];

	return counts[-entry];
}
