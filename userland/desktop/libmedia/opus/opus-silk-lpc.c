/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The numbers of a SILK frame made from its indices: the gain of a gain index,
 * the LSFs of the two stages, their spacing and interpolation, and the LPC
 * filter of the LSFs, kept within 16 bits and stable (RFC 6716 4.2.7.4 and
 * 4.2.7.5).  All of it is integer arithmetic that every decoder does to the
 * bit, so shifts of negative values go through opus_silk_shift.
 */

#include "opus-silk-private.h"
#include "opus-silk-tables.h"

#include <string.h>

/*
 * The quantization step of the second-stage residual, Q16, of NB and MB, and
 * of WB.
 *
 * Values referenced: RFC 6716 section 4.2.7.5.2
 */
#define OPUS_SILK_STEP_NARROW	11796
#define OPUS_SILK_STEP_WIDE	9830

/* The longest filter whose coefficients are made as polynomials of half its order. */
#define OPUS_SILK_HALF_ROOM	10U

/*
 * The largest magnitude of the second-stage LPC coefficient (Q24, about
 * 0.99975), and the smallest inverse prediction gain (Q30, about 1/10000),
 * that a stable filter has.
 *
 * Values referenced: RFC 6716 section 4.2.7.5.8
 */
#define OPUS_SILK_REFLECTION_MOST	16773022
#define OPUS_SILK_INVERSE_GAIN_LEAST	107374

static int64_t opus_silk_shift(int64_t value, unsigned shift);
static int32_t opus_silk_saturate(int64_t value);
static unsigned opus_silk_log(uint32_t number);
static void opus_silk_weights(unsigned order, const unsigned char *codebook, int32_t *weights);
static void opus_silk_residual(unsigned order, unsigned first, const int *second, int32_t *residual);
static void opus_silk_polynomial(unsigned half, const int32_t *cosines, int32_t *row);
static void opus_silk_expand(unsigned order, uint32_t chirp, int32_t *filter);
static void opus_silk_limit_range(unsigned order, int32_t *filter);
static int opus_silk_stable(unsigned order, const int32_t *filter);

/*
 * Gives the Q16 gain of a gain index: about 2 to the index times a fraction.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.4
 */
int32_t
media_opus_silk_gain(
	unsigned index)
{
	uint32_t scaled;
	uint32_t exponent;
	int32_t fraction;
	int64_t correction;
	int64_t gain;

	/* The index on a Q7 logarithmic scale. */
	scaled = ((0x1D1C71U * index) >> 16) + 2090U;
	exponent = scaled >> 7;
	fraction = (int32_t)(scaled & 127U);

	/* The exponential, with the fraction's curve. */
	correction = opus_silk_shift((int64_t)-174 * fraction * (128 - fraction), 16) + fraction;
	gain = ((int64_t)1 << exponent) + correction * (((int64_t)1 << exponent) >> 7);

	/* Reports the Q16 gain. */
	return (int32_t)gain;
}

/*
 * Makes the LSFs from the first-stage index and the second-stage indices:
 * the first-stage codebook plus the weighted residual, then spaced apart.
 *
 * Procedure referenced: RFC 6716 sections 4.2.7.5.2 and 4.2.7.5.3
 */
void
media_opus_silk_lsf(
	unsigned order,
	unsigned first,
	const int *second,
	int16_t *lsf)
{
	const unsigned char *codebook;
	int32_t weights[MEDIA_OPUS_SILK_ORDER_WIDE];
	int32_t residual[MEDIA_OPUS_SILK_ORDER_WIDE];
	int32_t values[MEDIA_OPUS_SILK_ORDER_WIDE];
	int32_t step;
	int32_t value;
	unsigned k;

	/* The first-stage codebook vector of this width. */
	codebook = media_opus_silk_lsf_codebook_nb[first];
	if (order == MEDIA_OPUS_SILK_ORDER_WIDE)
		codebook = media_opus_silk_lsf_codebook_wb[first];

	/* The residual of the second stage, and the weights it is divided by. */
	opus_silk_weights(order, codebook, weights);
	opus_silk_residual(order, first, second, residual);

	/* Divides each coefficient's residual by its weight and adds the codebook's value. */
	for (k = 0; k < order; k++) {
		/* The quotient rounds toward zero for either sign. */
		step = residual[k] * 16384;
		if (step >= 0) {
			step = step / weights[k];
		} else {
			step = -(-step / weights[k]);
		}

		/* The sum stays in the range of an LSF. */
		value = (int32_t)codebook[k] * 128 + step;
		if (value < 0)
			value = 0;

		/* Limits the value from above. */
		if (value > 32767)
			value = 32767;

		/* Keeps the coefficient. */
		values[k] = value;
	}

	/* The LSFs are kept apart so that the filter is stable. */
	media_opus_silk_stabilize(order, values);
	for (k = 0; k < order; k++)
		lsf[k] = (int16_t)values[k];
}

/*
 * Spaces the LSFs: up to 20 times the closest pair is moved apart, and then
 * all of them are sorted and pushed to their least distances.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.5.4 and RFC 8251 section 7
 */
void
media_opus_silk_stabilize(
	unsigned order,
	int32_t *lsf)
{
	const int16_t *spacing;
	int32_t below;
	int32_t above;
	int32_t distance;
	int32_t smallest;
	int32_t center;
	int32_t lowest;
	int32_t highest;
	int32_t moved;
	int32_t least;
	unsigned at;
	unsigned round;
	unsigned k;
	unsigned place;

	/* The least distances of this width; the one past the end is to 32768. */
	spacing = media_opus_silk_lsf_spacing_nb;
	if (order == MEDIA_OPUS_SILK_ORDER_WIDE)
		spacing = media_opus_silk_lsf_spacing_wb;

	/* The small moves. */
	for (round = 0; round < 20U; round++) {
		/* The pair that misses its distance by the most, the first of equals. */
		smallest = INT32_MAX;
		at = 0;
		for (k = 0; k <= order; k++) {
			below = 0;
			if (k > 0U)
				below = lsf[k - 1U];

			/* Takes the value above the gap, 32768 past the last one. */
			above = 32768;
			if (k < order)
				above = lsf[k];

			/* Measures how far the gap is below its distance. */
			distance = above - below - spacing[k];
			if (distance < smallest) {
				smallest = distance;
				at = k;
			}
		}

		/* Every gap keeps its distance. */
		if (smallest >= 0)
			return;

		/* An end is moved to its distance from 0 or 32768. */
		if (at == 0U) {
			lsf[0] = spacing[0];
			continue;
		}

		/* The last one is moved down from 32768. */
		if (at == order) {
			lsf[order - 1U] = 32768 - spacing[order];
			continue;
		}

		/* A pair is put around its middle, kept where the others still fit. */
		lowest = spacing[at] >> 1;
		for (k = 0; k < at; k++)
			lowest += spacing[k];

		/* The highest middle leaves room for the pairs above. */
		highest = 32768 - (spacing[at] >> 1);
		for (k = at + 1U; k <= order; k++)
			highest -= spacing[k];

		/* Takes the middle of the pair. */
		center = (lsf[at - 1U] + lsf[at] + 1) >> 1;
		if (center > highest)
			center = highest;

		/* Keeps the middle above the lowest one. */
		if (center < lowest)
			center = lowest;

		/* Puts the two around the middle, their distance apart. */
		lsf[at - 1U] = center - (spacing[at] >> 1);
		lsf[at] = lsf[at - 1U] + spacing[at];
	}

	/* The direct way: sort the values. */
	for (k = 1; k < order; k++) {
		moved = lsf[k];
		place = k;
		while (place > 0U && lsf[place - 1U] > moved) {
			lsf[place] = lsf[place - 1U];
			place--;
		}

		/* Places the value after the smaller ones. */
		lsf[place] = moved;
	}

	/* Upward, each at least its distance from the one below. */
	below = 0;
	for (k = 0; k < order; k++) {
		least = below + spacing[k];
		if (least > 32767)
			least = 32767;

		/* Raises the value to its least one. */
		if (lsf[k] < least)
			lsf[k] = least;

		/* The next one is measured from this one. */
		below = lsf[k];
	}

	/* Downward, each at least its distance from the one above. */
	above = 32768;
	for (k = order; k > 0U; k--) {
		if (lsf[k - 1U] > above - spacing[k])
			lsf[k - 1U] = above - spacing[k];

		/* The next one down is measured from this one. */
		above = lsf[k - 1U];
	}
}

/*
 * Mixes the LSFs of the previous frame and of this one for the first half of
 * a 20 ms frame.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.5.5
 */
void
media_opus_silk_interpolate(
	unsigned order,
	unsigned weight,
	const int16_t *previous,
	const int16_t *current,
	int16_t *mixed)
{
	int64_t change;
	unsigned k;

	/* The previous value plus weight quarters of the change. */
	for (k = 0; k < order; k++) {
		change = (int64_t)weight * ((int32_t)current[k] - previous[k]);
		mixed[k] = (int16_t)(previous[k] + opus_silk_shift(change, 2));
	}
}

/*
 * Turns LSFs into the coefficients of the LPC filter: the two polynomials of
 * the cosines, their sum and difference, then bandwidth expansion until the
 * coefficients fit and the filter is stable.
 *
 * Procedure referenced: RFC 6716 sections 4.2.7.5.6, 4.2.7.5.7 and 4.2.7.5.8
 */
void
media_opus_silk_lpc(
	unsigned order,
	const int16_t *lsf,
	int16_t *lpc)
{
	const unsigned char *ordering;
	int32_t cosines[MEDIA_OPUS_SILK_ORDER_WIDE];
	int32_t even[OPUS_SILK_HALF_ROOM];
	int32_t odd[OPUS_SILK_HALF_ROOM];
	int32_t filter[MEDIA_OPUS_SILK_ORDER_WIDE];
	int32_t index;
	int32_t fraction;
	int32_t first;
	int32_t step;
	int64_t sum;
	int64_t difference;
	unsigned half;
	unsigned round;
	unsigned k;
	int stable;

	/* Where each cosine goes, for this width. */
	ordering = media_opus_silk_lsf_order_nb;
	if (order == MEDIA_OPUS_SILK_ORDER_WIDE)
		ordering = media_opus_silk_lsf_order_wb;

	/* Each polynomial has half of the roots. */
	half = order / 2U;

	/* The cosines, Q17, by linear interpolation in the table. */
	memset(cosines, 0, sizeof(cosines));
	for (k = 0; k < order; k++) {
		index = lsf[k] >> 8;
		fraction = lsf[k] & 255;
		first = media_opus_silk_cosine[index];
		step = media_opus_silk_cosine[index + 1] - first;
		cosines[ordering[k]] = (int32_t)opus_silk_shift((int64_t)first * 256 + (int64_t)step * fraction + 4, 3);
	}

	/* P of the even ones, Q of the odd ones. */
	opus_silk_polynomial(half, cosines, even);
	opus_silk_polynomial(half, cosines + 1, odd);

	/* The filter is half their sum, Q17. */
	for (k = 0; k < half; k++) {
		sum = (int64_t)even[k + 1U] + even[k];
		difference = (int64_t)odd[k + 1U] - odd[k];
		filter[k] = opus_silk_saturate(-difference - sum);
		filter[order - k - 1U] = opus_silk_saturate(difference - sum);
	}

	/* The coefficients are brought within 16 bits of Q12. */
	opus_silk_limit_range(order, filter);

	/* Expansion until the filter is stable; the last round makes it 0. */
	for (round = 0; round < 16U; round++) {
		/* A stable filter needs no more expansion. */
		stable = opus_silk_stable(order, filter);
		if (stable != 0)
			break;

		/* Expands once more, harder each round. */
		opus_silk_expand(order, 65536U - (2U << round), filter);
	}

	/* Q17 to Q12. */
	for (k = 0; k < order; k++)
		lpc[k] = (int16_t)opus_silk_shift((int64_t)filter[k] + 16, 5);
}

/* Shifts right, rounding toward minus infinity for negative values. */
static int64_t
opus_silk_shift(
	int64_t value,
	unsigned shift)
{
	/* A value of 0 or more shifts as it is. */
	if (value >= 0)
		return value >> shift;

	/* A negative value is shifted as a positive one, which rounds it down. */
	return -((-(value + 1)) >> shift) - 1;
}

/* Keeps a value within 32 bits. */
static int32_t
opus_silk_saturate(
	int64_t value)
{
	/* The two ends of the range. */
	if (value > INT32_MAX)
		return INT32_MAX;

	/* The other end. */
	if (value < INT32_MIN)
		return INT32_MIN;

	/* Reports the value, which fits. */
	return (int32_t)value;
}

/* Gives the number of bits of a number: the place of its highest bit, 0 for 0. */
static unsigned
opus_silk_log(
	uint32_t number)
{
	unsigned width;

	/* Counts the shifts that empty the number. */
	width = 0;
	while (number != 0U) {
		number >>= 1;
		width++;
	}

	/* Reports how many bits the number takes. */
	return width;
}

/*
 * Gives the Q9 weight of each coefficient from the distances of the codebook
 * vector to its neighbors: a square root of the inverse distances.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.5.3
 */
static void
opus_silk_weights(
	unsigned order,
	const unsigned char *codebook,
	int32_t *weights)
{
	int32_t below;
	int32_t above;
	uint32_t square;
	uint32_t root;
	uint32_t fraction;
	unsigned width;
	unsigned k;

	/* Weighs each coefficient by its distances to its neighbors. */
	for (k = 0; k < order; k++) {
		/* The neighbors, with 0 and 256 past the ends. */
		below = 0;
		if (k > 0U)
			below = codebook[k - 1U];

		/* Takes the neighbor above, 256 past the last one. */
		above = 256;
		if (k + 1U < order)
			above = codebook[k + 1U];

		/* The square of the weight, Q18. */
		square = (uint32_t)(1024 / (codebook[k] - below) + 1024 / (above - codebook[k])) << 16;

		/* Its square root, Q9, from the highest bit and the seven below. */
		width = opus_silk_log(square);
		fraction = (square >> (width - 8U)) & 127U;
		root = 46214U;
		if ((width & 1U) != 0U)
			root = 32768U;

		/* Scales the root down by half of the width. */
		root >>= (32U - width) >> 1;
		root += (213U * fraction * root) >> 16;
		weights[k] = (int32_t)root;
	}
}

/*
 * Makes the Q10 residual of the second stage, from the last coefficient down:
 * each takes the dequantized index plus the next one's prediction.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.5.2
 */
static void
opus_silk_residual(
	unsigned order,
	unsigned first,
	const int *second,
	int32_t *residual)
{
	int32_t index;
	int32_t dequantized;
	int32_t predicted;
	int32_t step;
	int32_t weight;
	unsigned k;

	/* The step of this width. */
	step = OPUS_SILK_STEP_NARROW;
	if (order == MEDIA_OPUS_SILK_ORDER_WIDE)
		step = OPUS_SILK_STEP_WIDE;

	/* Makes each residual, the last coefficient first. */
	for (k = order; k > 0U; k--) {
		/* The index, moved a tenth of a step toward 0. */
		index = second[k - 1U];
		dequantized = index * 1024;
		if (index > 0)
			dequantized -= 102;

		/* A negative index moves up instead. */
		if (index < 0)
			dequantized += 102;

		/* Takes the index at the width's step. */
		dequantized = (int32_t)opus_silk_shift((int64_t)dequantized * step, 16);

		/* The prediction from the coefficient above, by its list. */
		predicted = 0;
		if (k < order) {
			if (order == MEDIA_OPUS_SILK_ORDER_WIDE) {
				weight = media_opus_silk_lsf_predictors_wb[media_opus_silk_lsf_select_wb[first][k - 1U]][k - 1U];
			} else {
				weight = media_opus_silk_lsf_predictors_nb[media_opus_silk_lsf_select_nb[first][k - 1U]][k - 1U];
			}

			/* Scales the coefficient above by its weight. */
			predicted = (int32_t)opus_silk_shift((int64_t)residual[k] * weight, 8);
		}

		/* Keeps the coefficient's residual. */
		residual[k - 1U] = predicted + dequantized;
	}
}

/*
 * Multiplies out the root pairs of one of the two polynomials, Q16, keeping
 * the first half + 1 coefficients; cosines holds every other cosine from the
 * first of this polynomial.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.5.6
 */
static void
opus_silk_polynomial(
	unsigned half,
	const int32_t *cosines,
	int32_t *row)
{
	int64_t cosine;
	int64_t product;
	unsigned k;
	unsigned j;

	/* The first root pair. */
	row[0] = 65536;
	row[1] = -cosines[0];

	/* Multiplies in one more root pair at a time. */
	for (k = 1; k < half; k++) {
		/* The product is symmetric, so the new end mirrors the old one. */
		cosine = cosines[2U * k];
		row[k + 1U] = row[k - 1U];

		/* From the top down, so that each step reads the old row. */
		for (j = k + 1U; j >= 2U; j--) {
			product = opus_silk_shift(cosine * row[j - 1U] + 32768, 16);
			row[j] = (int32_t)((int64_t)row[j] + row[j - 2U] - product);
		}

		/* The second coefficient has only the first one below it. */
		product = opus_silk_shift(cosine * row[0] + 32768, 16);
		row[1] = (int32_t)((int64_t)row[1] - product);
	}
}

/*
 * Widens the bandwidth of a filter: each coefficient is scaled by the chirp
 * factor (Q16, below 65536) to the power of its place.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.5.7
 */
static void
opus_silk_expand(
	unsigned order,
	uint32_t chirp,
	int32_t *filter)
{
	uint32_t factor;
	unsigned k;

	/* The first coefficient takes the chirp itself. */
	factor = chirp;
	for (k = 0; k < order; k++) {
		filter[k] = (int32_t)opus_silk_shift((int64_t)filter[k] * factor, 16);
		factor = (chirp * factor + 32768U) >> 16;
	}
}

/*
 * Brings the coefficients within the 16 bits of Q12: up to ten expansions
 * aimed at the largest one, and after the tenth a clamp.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.5.7
 */
static void
opus_silk_limit_range(
	unsigned order,
	int32_t *filter)
{
	int64_t magnitude;
	int64_t largest;
	int64_t clamped;
	int32_t peak;
	int32_t chirp;
	unsigned at;
	unsigned round;
	unsigned k;

	/* Expands up to ten times, until the largest coefficient fits. */
	for (round = 0; round < 10U; round++) {
		/* The largest coefficient, the first of equals. */
		largest = 0;
		at = 0;
		for (k = 0; k < order; k++) {
			magnitude = filter[k];
			if (magnitude < 0)
				magnitude = -magnitude;

			/* Keeps the larger magnitude and its place. */
			if (magnitude > largest) {
				largest = magnitude;
				at = k;
			}
		}

		/* Its Q12 value, bounded so that the factor's arithmetic fits. */
		largest = (largest + 16) >> 5;
		if (largest > 163838)
			largest = 163838;

		/* Stops once the largest fits in 16 bits. */
		peak = (int32_t)largest;
		if (peak <= 32767)
			return;

		/* The factor that would bring the largest to about 32767. */
		chirp = 65470 - ((peak - 32767) * 16384) / ((peak * (int32_t)(at + 1U)) >> 2);
		opus_silk_expand(order, (uint32_t)chirp, filter);
	}

	/* After ten expansions the Q12 values are clamped. */
	for (k = 0; k < order; k++) {
		clamped = opus_silk_shift((int64_t)filter[k] + 16, 5);
		if (clamped > 32767)
			clamped = 32767;

		/* Clamps from below. */
		if (clamped < -32768)
			clamped = -32768;

		/* Keeps the clamped value in Q17. */
		filter[k] = (int32_t)clamped * 32;
	}
}

/*
 * Says whether the Q17 filter, as its Q12 values are used, is stable: its DC
 * response and the reflection coefficients of a Levinson recursion run
 * backwards, with the inverse of the prediction gain kept above its least.
 *
 * Procedure referenced: RFC 6716 section 4.2.7.5.8 and RFC 8251 section 6
 */
static int
opus_silk_stable(
	unsigned order,
	const int32_t *filter)
{
	int32_t row[MEDIA_OPUS_SILK_ORDER_WIDE];
	int32_t next[MEDIA_OPUS_SILK_ORDER_WIDE];
	int32_t coefficient;
	int32_t reflection;
	int32_t numerator;
	int64_t response;
	int64_t inverse_gain;
	int64_t divisor;
	int64_t value;
	int64_t inverse;
	int64_t error;
	int64_t gain;
	unsigned width;
	unsigned low;
	unsigned k;
	unsigned n;

	/* The DC response of the Q12 coefficients, and the coefficients in Q24. */
	response = 0;
	for (n = 0; n < order; n++) {
		coefficient = (int32_t)opus_silk_shift((int64_t)filter[n] + 16, 5);
		response += coefficient;
		row[n] = coefficient * 4096;
	}

	/* A DC response above 1 is not stable. */
	if (response > 4096)
		return 0;

	/* Starts the inverse prediction gain at 1. */
	inverse_gain = (int64_t)1 << 30;
	for (k = order; k > 0U; k--) {
		/* The reflection coefficient of this order must be below 1. */
		coefficient = row[k - 1U];
		if (coefficient > OPUS_SILK_REFLECTION_MOST || coefficient < -OPUS_SILK_REFLECTION_MOST)
			return 0;

		/* The reflection coefficient is the negated coefficient, Q31. */
		reflection = -coefficient * 128;

		/* The prediction gain so far must stay bounded. */
		divisor = ((int64_t)1 << 30) - opus_silk_shift((int64_t)reflection * reflection, 32);
		inverse_gain = opus_silk_shift(inverse_gain * divisor, 32) * 4;
		if (inverse_gain < OPUS_SILK_INVERSE_GAIN_LEAST)
			return 0;

		/* The first order has no row below it. */
		if (k == 1U)
			break;

		/* The inverse of the divisor, refined once. */
		width = opus_silk_log((uint32_t)divisor);
		low = width - 16U;
		inverse = (((int64_t)1 << 29) - 1) / (divisor >> (low + 1U));
		error = ((int64_t)1 << 29) - opus_silk_shift((divisor << (15U - low)) * inverse, 16);
		gain = inverse * 65536 + opus_silk_shift(error * inverse, 13);

		/* The row of one order less. */
		for (n = 0; n + 1U < k; n++) {
			value = opus_silk_shift((int64_t)row[k - n - 2U] * reflection + ((int64_t)1 << 30), 31);
			numerator = opus_silk_saturate((int64_t)row[n] - value);
			value = opus_silk_shift((int64_t)numerator * gain + ((int64_t)1 << (width - 1U)), width);
			if (value > INT32_MAX || value < INT32_MIN)
				return 0;

			/* Keeps the coefficient of the row below. */
			next[n] = (int32_t)value;
		}

		/* The row below becomes the current one. */
		for (n = 0; n + 1U < k; n++)
			row[n] = next[n];
	}

	/* Succeeded: the filter is stable. */
	return 1;
}
