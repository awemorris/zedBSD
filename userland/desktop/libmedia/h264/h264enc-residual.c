/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The residual blocks of the software H.264 encoder (h264enc-residual.h).
 *
 * A block is coded from the list of its nonzero values and their places in
 * scan order, gathered in one pass.  The coeff_token codes of Table 9-5,
 * which the decoder's tables keep in the order its search needs, are laid out
 * once by TotalCoeff and TrailingOnes, so a code is found by two indices.
 */

#include "h264enc-residual.h"
#include "h264sw-cavlc.h"
#include "userland/desktop/libmedia/media-os.h"

/* The values of TotalCoeff (0 to 16) and of TrailingOnes (0 to 3), and those of TotalCoeff in the chroma DC block (0 to 4). */
#define H264ENC_TOTALS		17U
#define H264ENC_CHROMA_TOTALS	5U
#define H264ENC_ONES		4U

/* One code to write: its bits, right aligned, and their number (0 for a pair the column does not define). */
struct h264enc_code {
	uint16_t code;
	uint8_t length;
};

static void residual_make_codes(void);
static void residual_coeff_token(struct h264enc_bits *bits, int context, unsigned total, unsigned ones);
static void residual_level(struct h264enc_bits *bits, uint32_t level_code, unsigned suffix_length);
static void residual_escape(struct h264enc_bits *bits, uint32_t rest);

/* The coeff_token codes by column, TotalCoeff and TrailingOnes, and those of the chroma DC; made by residual_make_codes. */
static struct h264enc_code token_codes[H264SW_COEFF_TOKEN_COLUMNS][H264ENC_TOTALS][H264ENC_ONES];
static struct h264enc_code chroma_token_codes[H264ENC_CHROMA_TOTALS][H264ENC_ONES];
static struct media_os_once token_once = MEDIA_OS_ONCE_INIT;

/*
 * Zigzag scan order for 4x4 blocks.
 *
 * Values referenced: ITU-T H.264 (08/2021) 8.5.6, the zig-zag scan.
 */
static const uint8_t zigzag4[16] = {
	0U, 1U, 4U, 8U,
	5U, 2U, 3U, 6U,
	9U, 12U, 13U, 10U,
	7U, 11U, 14U, 15U
};

/*
 * Forward quantization scaling factors (mod 6) for H.264 4x4, by qp % 6 and
 * the position class of pos_class.
 *
 * The standard gives only the decoder's side, so these are computed from it:
 * a coefficient that is quantized with factor / 2^(15 + qp / 6) and scaled
 * back with dequant_v * 2^(qp / 6) must come out of the inverse transform,
 * which divides by 2^6, as it went into the forward transform.  A forward
 * basis row times its inverse row is 4 for the rows 0 and 2 and 5 for the
 * rows 1 and 3, so a position's gain is g = 16 (class 0), 25 (class 1) or
 * 20 (class 2), and the factor is 2^21 / (g * dequant_v), rounded to the
 * nearest integer.
 *
 * Procedure referenced: ITU-T H.264 (08/2021) 8.5.12, the scaling and the
 * inverse transform of residual 4x4 blocks.
 */
static const uint16_t quant_mf[6][3] = {
	{ 13107U, 5243U, 8066U },
	{ 11916U, 4660U, 7490U },
	{ 10082U, 4194U, 6554U },
	{  9362U, 3647U, 5825U },
	{  8192U, 3355U, 5243U },
	{  7282U, 2893U, 4559U }
};

/*
 * Inverse quantization scaling factors (mod 6) for H.264 4x4.
 *
 * Values referenced: ITU-T H.264 (08/2021) 8.5.9, the matrix of the
 * normAdjust4x4 function.
 */
static const uint16_t dequant_v[6][3] = {
	{ 10U, 16U, 13U },
	{ 11U, 18U, 14U },
	{ 13U, 20U, 16U },
	{ 14U, 23U, 18U },
	{ 16U, 25U, 20U },
	{ 18U, 29U, 23U }
};

/*
 * Position class (0: even row and column, 1: odd row and column, 2: other) in
 * a 4x4 block, which picks the column of the two tables above.
 *
 * Values referenced: ITU-T H.264 (08/2021) 8.5.9, normAdjust4x4.
 */
static const uint8_t pos_class[16] = {
	0U, 2U, 0U, 2U,
	2U, 1U, 2U, 1U,
	0U, 2U, 0U, 2U,
	2U, 1U, 2U, 1U
};

/*
 * Makes the coeff_token tables the first time it is called in the process.
 */
void
h264enc_residual_init(
	void)
{
	/* A once that fails leaves every code empty, which the system's once does not. */
	(void)media_os_once(&token_once, residual_make_codes);
}

/*
 * Writes one residual block: coeff_token, the trailing ones' signs, the other
 * levels from the last, total_zeros and the runs before each level.
 */
void
h264enc_block(
	struct h264enc_bits *bits,
	const int16_t *coefficients,
	unsigned count,
	int context,
	uint8_t *nonzero)
{
	const struct h264sw_vlc_code *code;
	int32_t levels[16];
	unsigned places[16];
	unsigned total;
	unsigned ones;
	unsigned place;
	unsigned first;
	unsigned zeros_left;
	unsigned run;
	unsigned row;
	unsigned index;
	uint32_t signs;
	uint32_t level_code;
	unsigned suffix_length;
	int32_t value;
	int32_t magnitude;

	/* The nonzero values in scan order: the chroma DC as it is, an AC block from the second place of the zigzag. */
	first = 0U;
	if (count == 15U)
		first = 1U;

	/* The values that are not zero, in order, with their places. */
	total = 0U;
	for (index = 0U; index < count; index++) {
		if (count == 4U)
			value = coefficients[index];
		else
			value = coefficients[zigzag4[index + first]];

		/* Kept with its place. */
		if (value != 0) {
			levels[total] = value;
			places[total] = index;
			total++;
		}
	}

	/* How many, for the neighbours' context. */
	*nonzero = (uint8_t)total;

	/* The trailing ones: up to three values of 1 or -1 at the end, their signs from the last. */
	ones = 0U;
	signs = 0U;
	while (ones < 3U && ones < total) {
		value = levels[total - 1U - ones];
		if (value != 1 && value != -1)
			break;

		/* Its sign, a bit of 1 for minus. */
		signs <<= 1;
		if (value < 0)
			signs |= 1U;

		/* Another trailing one. */
		ones++;
	}

	/* coeff_token, which is all of an empty block. */
	residual_coeff_token(bits, context, total, ones);
	if (total == 0U)
		return;

	/* The trailing ones' signs. */
	h264enc_bits_put(bits, signs, ones);

	/* The other levels from the last, the suffix growing with their size (9.2.2). */
	suffix_length = 0U;
	if (total > 10U && ones < 3U)
		suffix_length = 1U;

	/* From the last level down. */
	for (index = total - ones; index > 0U; index--) {
		value = levels[index - 1U];
		magnitude = value;
		if (value < 0)
			magnitude = -value;

		/* The code of the sign and the size. */
		if (value > 0)
			level_code = (uint32_t)(value * 2 - 2);
		else
			level_code = (uint32_t)(-value * 2 - 1);

		/* The first level after fewer than three ones cannot be 1 or -1, so two codes are spared. */
		if (index == total - ones && ones < 3U)
			level_code -= 2U;

		/* The level. */
		residual_level(bits, level_code, suffix_length);
		if (suffix_length == 0U)
			suffix_length = 1U;

		/* A longer suffix for larger levels. */
		if (magnitude > (3 << (suffix_length - 1U)) && suffix_length < 6U)
			suffix_length++;
	}

	/* total_zeros, unless the block is full (Tables 9-7 to 9-9). */
	if (total >= count)
		return;

	/* The zeros before the last value. */
	zeros_left = places[total - 1U] + 1U - total;
	if (context < 0)
		code = &h264sw_cavlc_total_zeros_chroma_dc[total - 1U][zeros_left];
	else
		code = &h264sw_cavlc_total_zeros[total - 1U][zeros_left];

	/* Their number. */
	h264enc_bits_put(bits, code->code, code->length);

	/* run_before of each level from the last, while zeros are left and more than one level (Table 9-10). */
	for (place = total - 1U; place > 0U && zeros_left > 0U; place--) {
		run = places[place] - places[place - 1U] - 1U;
		row = zeros_left - 1U;
		if (zeros_left >= 7U)
			row = 6U;

		/* The run before each value. */
		code = &h264sw_cavlc_run_before[row][run];
		h264enc_bits_put(bits, code->code, code->length);
		zeros_left -= run;
	}
}

/*
 * The forward 4x4 integer transform: the rows, then the columns.
 */
void
h264enc_forward(
	const int16_t *samples,
	int16_t *coefficients)
{
	int32_t middle[16];
	int32_t s0;
	int32_t s1;
	int32_t d0;
	int32_t d1;
	int index;

	/* Each row. */
	for (index = 0; index < 4; index++) {
		s0 = (int32_t)samples[index * 4 + 0] + (int32_t)samples[index * 4 + 3];
		s1 = (int32_t)samples[index * 4 + 1] + (int32_t)samples[index * 4 + 2];
		d0 = (int32_t)samples[index * 4 + 0] - (int32_t)samples[index * 4 + 3];
		d1 = (int32_t)samples[index * 4 + 1] - (int32_t)samples[index * 4 + 2];
		middle[index * 4 + 0] = s0 + s1;
		middle[index * 4 + 1] = (d0 * 2) + d1;
		middle[index * 4 + 2] = s0 - s1;
		middle[index * 4 + 3] = d0 - (d1 * 2);
	}

	/* Each column. */
	for (index = 0; index < 4; index++) {
		s0 = middle[0 * 4 + index] + middle[3 * 4 + index];
		s1 = middle[1 * 4 + index] + middle[2 * 4 + index];
		d0 = middle[0 * 4 + index] - middle[3 * 4 + index];
		d1 = middle[1 * 4 + index] - middle[2 * 4 + index];
		coefficients[0 * 4 + index] = (int16_t)(s0 + s1);
		coefficients[1 * 4 + index] = (int16_t)((d0 * 2) + d1);
		coefficients[2 * 4 + index] = (int16_t)(s0 - s1);
		coefficients[3 * 4 + index] = (int16_t)(d0 - (d1 * 2));
	}
}

/*
 * The inverse 4x4 integer transform of 8.5.12.2: the rows, then the columns,
 * rounded by 2^6.
 */
void
h264enc_inverse(
	const int16_t *coefficients,
	int16_t *samples)
{
	int32_t middle[16];
	int32_t e0;
	int32_t e1;
	int32_t e2;
	int32_t e3;
	int index;

	/* Each row. */
	for (index = 0; index < 4; index++) {
		e0 = (int32_t)coefficients[index * 4 + 0] + (int32_t)coefficients[index * 4 + 2];
		e1 = (int32_t)coefficients[index * 4 + 0] - (int32_t)coefficients[index * 4 + 2];
		e2 = ((int32_t)coefficients[index * 4 + 1] >> 1) - (int32_t)coefficients[index * 4 + 3];
		e3 = (int32_t)coefficients[index * 4 + 1] + ((int32_t)coefficients[index * 4 + 3] >> 1);
		middle[index * 4 + 0] = e0 + e3;
		middle[index * 4 + 1] = e1 + e2;
		middle[index * 4 + 2] = e1 - e2;
		middle[index * 4 + 3] = e0 - e3;
	}

	/* Each column. */
	for (index = 0; index < 4; index++) {
		e0 = middle[0 * 4 + index] + middle[2 * 4 + index];
		e1 = middle[0 * 4 + index] - middle[2 * 4 + index];
		e2 = (middle[1 * 4 + index] >> 1) - middle[3 * 4 + index];
		e3 = middle[1 * 4 + index] + (middle[3 * 4 + index] >> 1);
		samples[0 * 4 + index] = (int16_t)((e0 + e3 + 32) >> 6);
		samples[1 * 4 + index] = (int16_t)((e1 + e2 + 32) >> 6);
		samples[2 * 4 + index] = (int16_t)((e1 - e2 + 32) >> 6);
		samples[3 * 4 + index] = (int16_t)((e0 - e3 + 32) >> 6);
	}
}

/*
 * Quantizes a transformed block in place, rounding a third (intra) or a sixth
 * (inter) up.
 */
unsigned
h264enc_quantize(
	int16_t *block,
	uint32_t qp,
	int intra,
	int skip_dc)
{
	const uint16_t *factors;
	uint32_t shift;
	uint32_t round;
	uint32_t magnitude;
	unsigned nonzero;
	int32_t value;
	int first;
	int index;

	/* The factors of the quantizer's row, the shift and the rounding. */
	shift = 15U + qp / 6U;
	factors = quant_mf[qp % 6U];
	round = (1U << shift) / 6U;
	if (intra != 0)
		round = (1U << shift) / 3U;

	/* Each value, but the DC that is coded elsewhere. */
	first = 0;
	if (skip_dc != 0)
		first = 1;

	/* What is left after quantizing, OR-ed together. */
	nonzero = 0U;
	for (index = first; index < 16; index++) {
		value = block[index];
		if (value < 0)
			magnitude = (uint32_t)-value;
		else
			magnitude = (uint32_t)value;

		/* Quantized, with the rounding. */
		magnitude = (magnitude * factors[pos_class[index]] + round) >> shift;
		nonzero |= magnitude;
		if (value < 0)
			block[index] = (int16_t)-(int32_t)magnitude;
		else
			block[index] = (int16_t)magnitude;
	}

	/* Succeeded: whether a value is left. */
	if (nonzero != 0U)
		return 1U;

	/* Succeeded: nothing is left. */
	return 0U;
}

/*
 * Scales a quantized block back in place.
 */
void
h264enc_dequantize(
	int16_t *block,
	uint32_t qp,
	int skip_dc)
{
	const uint16_t *factors;
	int32_t scale;
	int first;
	int index;

	/* The factors of the quantizer's row and the power of two of its period. */
	factors = dequant_v[qp % 6U];
	scale = (int32_t)(1U << (qp / 6U));

	/* Each value, but the DC that is coded elsewhere. */
	first = 0;
	if (skip_dc != 0)
		first = 1;

	/* Each scaled by its place's factor. */
	for (index = first; index < 16; index++)
		block[index] = (int16_t)(((int32_t)block[index] * (int32_t)factors[pos_class[index]]) * scale);
}

/*
 * The 4x4 Hadamard transform of the luma DC values, the result halved.
 */
void
h264enc_hadamard(
	const int16_t *samples,
	int16_t *coefficients)
{
	int32_t middle[16];
	int32_t s0;
	int32_t s1;
	int32_t d0;
	int32_t d1;
	int index;

	/* Each row. */
	for (index = 0; index < 4; index++) {
		s0 = (int32_t)samples[index * 4 + 0] + (int32_t)samples[index * 4 + 3];
		s1 = (int32_t)samples[index * 4 + 1] + (int32_t)samples[index * 4 + 2];
		d0 = (int32_t)samples[index * 4 + 0] - (int32_t)samples[index * 4 + 3];
		d1 = (int32_t)samples[index * 4 + 1] - (int32_t)samples[index * 4 + 2];
		middle[index * 4 + 0] = s0 + s1;
		middle[index * 4 + 1] = d0 + d1;
		middle[index * 4 + 2] = s0 - s1;
		middle[index * 4 + 3] = d0 - d1;
	}

	/* Each column. */
	for (index = 0; index < 4; index++) {
		s0 = middle[0 * 4 + index] + middle[3 * 4 + index];
		s1 = middle[1 * 4 + index] + middle[2 * 4 + index];
		d0 = middle[0 * 4 + index] - middle[3 * 4 + index];
		d1 = middle[1 * 4 + index] - middle[2 * 4 + index];
		coefficients[0 * 4 + index] = (int16_t)((s0 + s1) >> 1);
		coefficients[1 * 4 + index] = (int16_t)((d0 + d1) >> 1);
		coefficients[2 * 4 + index] = (int16_t)((s0 - s1) >> 1);
		coefficients[3 * 4 + index] = (int16_t)((d0 - d1) >> 1);
	}
}

/*
 * The inverse 4x4 Hadamard transform of 8.5.10.
 */
void
h264enc_hadamard_inverse(
	const int16_t *coefficients,
	int16_t *samples)
{
	int32_t middle[16];
	int32_t s0;
	int32_t s1;
	int32_t d0;
	int32_t d1;
	int index;

	/* Each row. */
	for (index = 0; index < 4; index++) {
		s0 = (int32_t)coefficients[index * 4 + 0] + (int32_t)coefficients[index * 4 + 2];
		s1 = (int32_t)coefficients[index * 4 + 0] - (int32_t)coefficients[index * 4 + 2];
		d0 = (int32_t)coefficients[index * 4 + 1] + (int32_t)coefficients[index * 4 + 3];
		d1 = (int32_t)coefficients[index * 4 + 1] - (int32_t)coefficients[index * 4 + 3];
		middle[index * 4 + 0] = s0 + d0;
		middle[index * 4 + 1] = s1 + d1;
		middle[index * 4 + 2] = s1 - d1;
		middle[index * 4 + 3] = s0 - d0;
	}

	/* Each column. */
	for (index = 0; index < 4; index++) {
		s0 = middle[0 * 4 + index] + middle[2 * 4 + index];
		s1 = middle[0 * 4 + index] - middle[2 * 4 + index];
		d0 = middle[1 * 4 + index] + middle[3 * 4 + index];
		d1 = middle[1 * 4 + index] - middle[3 * 4 + index];
		samples[0 * 4 + index] = (int16_t)(s0 + d0);
		samples[1 * 4 + index] = (int16_t)(s1 + d1);
		samples[2 * 4 + index] = (int16_t)(s1 - d1);
		samples[3 * 4 + index] = (int16_t)(s0 - d0);
	}
}

/*
 * Quantizes DC values in place, one more bit down than an AC value and a third
 * rounded up.
 */
void
h264enc_quantize_dc(
	int16_t *block,
	unsigned count,
	uint32_t qp)
{
	uint32_t shift;
	uint32_t round;
	uint32_t factor;
	uint32_t magnitude;
	int32_t value;
	unsigned index;

	/* The shift, the factor of the DC and the rounding. */
	shift = 16U + qp / 6U;
	factor = quant_mf[qp % 6U][0];
	round = (1U << shift) / 3U;

	/* Each value. */
	for (index = 0U; index < count; index++) {
		value = block[index];
		if (value < 0)
			magnitude = (uint32_t)-value;
		else
			magnitude = (uint32_t)value;

		/* Quantized, a bit further. */
		magnitude = (magnitude * factor + round) >> shift;
		if (value < 0)
			block[index] = (int16_t)-(int32_t)magnitude;
		else
			block[index] = (int16_t)magnitude;
	}
}

/*
 * Scales DC values back in place, rounded where the shift goes down (8.5.10,
 * 8.5.11).
 */
void
h264enc_dequantize_dc(
	int16_t *block,
	unsigned count,
	uint32_t qp,
	int chroma)
{
	uint32_t shift;
	uint32_t base;
	int32_t factor;
	int32_t value;
	unsigned index;

	/* The factor of the DC and how far down the standard shifts it. */
	shift = qp / 6U;
	factor = dequant_v[qp % 6U][0];
	base = 2U;
	if (chroma != 0)
		base = 1U;

	/* Each value, up or down by the difference of the shifts. */
	for (index = 0U; index < count; index++) {
		value = (int32_t)block[index] * factor;
		if (shift >= base)
			value = value * (int32_t)(1U << (shift - base));
		else
			value = (value + (int32_t)(1U << (base - shift - 1U))) >> (base - shift);

		/* Scaled back. */
		block[index] = (int16_t)value;
	}
}

/* Lays the decoder's coeff_token codes out by TotalCoeff and TrailingOnes; run once. */
static void
residual_make_codes(
	void)
{
	const struct h264sw_vlc_code *entry;
	struct h264enc_code *slot;
	unsigned column;
	unsigned index;

	/* The four columns of 0 <= nC. */
	for (column = 0U; column < H264SW_COEFF_TOKEN_COLUMNS; column++) {
		for (index = 0U; index < H264SW_COEFF_TOKEN_CODES; index++) {
			entry = &h264sw_cavlc_coeff_token[column][index];
			slot = &token_codes[column][entry->value >> 2][entry->value & 3U];
			slot->code = entry->code;
			slot->length = entry->length;
		}
	}

	/* The column of the chroma DC. */
	for (index = 0U; index < H264SW_COEFF_TOKEN_CHROMA_DC_CODES; index++) {
		entry = &h264sw_cavlc_coeff_token_chroma_dc[index];
		slot = &chroma_token_codes[entry->value >> 2][entry->value & 3U];
		slot->code = entry->code;
		slot->length = entry->length;
	}
}

/* Writes coeff_token from the column context selects (Table 9-5). */
static void
residual_coeff_token(
	struct h264enc_bits *bits,
	int context,
	unsigned total,
	unsigned ones)
{
	const struct h264enc_code *code;
	unsigned column;

	/* The chroma DC has a column of its own. */
	if (context < 0) {
		code = &chroma_token_codes[total][ones];
		h264enc_bits_put(bits, code->code, code->length);
		return;
	}

	/* The columns of 0 <= nC < 2, 2 <= nC < 4, 4 <= nC < 8 and 8 <= nC. */
	if (context < 2)
		column = 0U;
	else if (context < 4)
		column = 1U;
	else if (context < 8)
		column = 2U;
	else
		column = 3U;

	/* The table of the neighbours' context. */
	code = &token_codes[column][total][ones];
	h264enc_bits_put(bits, code->code, code->length);
}

/* Writes one level: level_prefix as zeros and a one, then level_suffix (9.2.2.1). */
static void
residual_level(
	struct h264enc_bits *bits,
	uint32_t level_code,
	unsigned suffix_length)
{
	uint32_t prefix;
	uint32_t limit;

	/* Without a suffix: a prefix alone, the 14 with four bits, or the escape from 30. */
	if (suffix_length == 0U) {
		if (level_code < 14U)
			h264enc_bits_put(bits, 1U, level_code + 1U);
		else if (level_code < 30U)
			h264enc_bits_put(bits, (1U << 4) | (level_code - 14U), 19U);
		else
			residual_escape(bits, level_code - 30U);

		/* Succeeded: the long code is written. */
		return;
	}

	/* With one: the prefix is the code's high part, the suffix its low bits, or the escape from 15 << suffixLength. */
	limit = 15U << suffix_length;
	if (level_code < limit) {
		prefix = level_code >> suffix_length;
		h264enc_bits_put(bits, (1U << suffix_length) | (level_code & ((1U << suffix_length) - 1U)), prefix + 1U + suffix_length);
		return;
	}

	/* Larger than the codes reach. */
	residual_escape(bits, level_code - limit);
}

/* Writes an escaped level: level_prefix 15 or more, with a suffix of prefix - 3 bits. */
static void
residual_escape(
	struct h264enc_bits *bits,
	uint32_t rest)
{
	unsigned prefix;

	/* Each longer prefix covers the next 2^(prefix - 3) values. */
	prefix = 15U;
	while (rest >= (1U << (prefix - 3U))) {
		rest -= (1U << (prefix - 3U));
		prefix++;
	}

	/* The prefix and its end. */
	h264enc_bits_put(bits, 0U, prefix);
	h264enc_bits_put(bits, 1U, 1U);
	h264enc_bits_put(bits, rest, prefix - 3U);
}
