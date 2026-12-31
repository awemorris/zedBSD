/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The symbols of a CELT frame around its band shapes (RFC 6716 4.3): the
 * flags, the energy of each band, the time-frequency changes and the bit
 * allocation.  The allocation is not sent.  It is computed from the frame's
 * size with integers, and every step has to give the numbers of the encoder
 * to the bit, or every symbol after it reads wrong.  All amounts of bits in
 * the allocation are in eighths of a bit.
 *
 * Damaged input ends in wrong numbers, never in a read outside the frame: the
 * range decoder reads zeros past the frame, every loop ends on the frame's
 * size or a fixed count, and no share is divided by zero.
 */

#include "opus-celt-tables.h"

#include <string.h>

/* One bit, and the eighths of a bit of a byte of the frame. */
#define OPUS_CELT_ONE		8
#define OPUS_CELT_BYTE		64

/* The total of the frequencies of the Laplace model, and the most it leaves to the values other than zero. */
#define OPUS_CELT_LAPLACE_TOTAL	32768U
#define OPUS_CELT_LAPLACE_SPARE	32736U

/* The first cost of a boost bit in whole bits, and the least it falls to. */
#define OPUS_CELT_BOOST_COST	6U
#define OPUS_CELT_BOOST_LEAST	2U

/* The most fine energy bits of a band. */
#define OPUS_CELT_FINE_MOST	8

/* The steps between two qualities of the static allocation. */
#define OPUS_CELT_STEPS		63

/* The quality row above the table: the most bits of each band. */
#define OPUS_CELT_CAP_ROW	11

/*
 * The working numbers of the allocation of one frame, of each band: the most
 * it can use, the boost read for it, the least it codes shapes with, its
 * tilt, its value in the static allocation, what it keeps and pays when it is
 * skipped, and its share at the end.  boosted is the sum of the boosts, total
 * the bits to give, and the three reserves are held back for the flags read
 * during the allocation.
 */
struct opus_celt_allocation {
	int32_t cap[MEDIA_OPUS_BANDS];
	int32_t boost[MEDIA_OPUS_BANDS];
	int32_t threshold[MEDIA_OPUS_BANDS];
	int32_t tilt[MEDIA_OPUS_BANDS];
	int32_t value[MEDIA_OPUS_BANDS];
	int32_t kept[MEDIA_OPUS_BANDS];
	int32_t flag[MEDIA_OPUS_BANDS];
	int32_t share[MEDIA_OPUS_BANDS];
	int32_t boosted;
	int32_t total;
	int32_t skip_reserve;
	int32_t intensity_reserve;
	int32_t dual_reserve;
	int trim;
};

/*
 * The sums of the frequencies after each symbol of a {2, 1, 1}/4 context: the
 * post-filter's tapset, and the coarse energy when few bits are left.
 *
 * Values referenced: RFC 6716 Table 56.
 */
static const unsigned char opus_celt_quarters[3] = { 2, 1, 0 };

/*
 * The same sums of the spread's {7, 2, 21, 2}/32.
 *
 * Values referenced: RFC 6716 Table 56.
 */
static const unsigned char opus_celt_spreads[4] = { 25, 23, 2, 0 };

/*
 * The same sums of the trim's {2, 2, 5, 10, 22, 46, 22, 10, 5, 2, 2}/128.
 *
 * Values referenced: RFC 6716 Table 58.
 */
static const unsigned char opus_celt_trims[11] = { 126, 124, 119, 109, 87, 41, 19, 9, 4, 2, 0 };

static int32_t opus_celt_floor_divide(int32_t number, int32_t divisor);
static int32_t opus_celt_divide(int32_t number, int32_t divisor);
static void opus_celt_clear(struct media_opus_celt_frame *frame);
static int opus_celt_read_silence(struct media_opus_range *coder, size_t size);
static void opus_celt_read_post_filter(struct media_opus_range *coder, struct media_opus_celt_frame *frame);
static int opus_celt_read_rare(struct media_opus_range *coder, size_t size);
static void opus_celt_read_coarse(struct media_opus_range *coder, const struct media_opus_celt_frame *frame, int intra, float energy[2][MEDIA_OPUS_BANDS]);
static int opus_celt_read_step(struct media_opus_range *coder, size_t size, const unsigned char *model);
static int opus_celt_read_laplace(struct media_opus_range *coder, uint32_t zero, uint32_t decay);
static void opus_celt_read_changes(struct media_opus_range *coder, struct media_opus_celt_frame *frame);
static void opus_celt_read_spread(struct media_opus_range *coder, struct media_opus_celt_frame *frame);
static void opus_celt_allocate(struct media_opus_range *coder, struct media_opus_celt_frame *frame);
static int32_t opus_celt_read_boost(struct media_opus_range *coder, const struct media_opus_celt_frame *frame, struct opus_celt_allocation *allocation, int32_t bins, unsigned band, unsigned first_cost);
static void opus_celt_read_boosts(struct media_opus_range *coder, const struct media_opus_celt_frame *frame, struct opus_celt_allocation *allocation);
static void opus_celt_read_trim(struct media_opus_range *coder, const struct media_opus_celt_frame *frame, struct opus_celt_allocation *allocation);
static void opus_celt_reserve(struct media_opus_range *coder, struct media_opus_celt_frame *frame, struct opus_celt_allocation *allocation);
static void opus_celt_set_limits(const struct media_opus_celt_frame *frame, struct opus_celt_allocation *allocation);
static int32_t opus_celt_row(const struct media_opus_celt_frame *frame, const struct opus_celt_allocation *allocation, int row, unsigned band);
static int32_t opus_celt_level(const struct media_opus_celt_frame *frame, const struct opus_celt_allocation *allocation, int32_t *values);
static int opus_celt_find_row(const struct media_opus_celt_frame *frame, const struct opus_celt_allocation *allocation);
static int opus_celt_find_step(const struct media_opus_celt_frame *frame, const struct opus_celt_allocation *allocation, const int32_t *base, const int32_t *gap);
static void opus_celt_find_values(const struct media_opus_celt_frame *frame, struct opus_celt_allocation *allocation);
static int32_t opus_celt_left(const struct media_opus_celt_frame *frame, const struct opus_celt_allocation *allocation, unsigned top);
static int32_t opus_celt_would_get(const struct media_opus_celt_frame *frame, const struct opus_celt_allocation *allocation, unsigned band);
static unsigned opus_celt_highest_boost(const struct media_opus_celt_frame *frame, const struct opus_celt_allocation *allocation);
static void opus_celt_read_skips(struct media_opus_range *coder, struct media_opus_celt_frame *frame, struct opus_celt_allocation *allocation);
static void opus_celt_read_stereo(struct media_opus_range *coder, struct media_opus_celt_frame *frame, struct opus_celt_allocation *allocation);
static void opus_celt_share(const struct media_opus_celt_frame *frame, struct opus_celt_allocation *allocation);
static int32_t opus_celt_fine_bits(const struct media_opus_celt_frame *frame, unsigned band, int32_t bins, int32_t spent, int *priority);
static int32_t opus_celt_split_band(struct media_opus_celt_frame *frame, const struct opus_celt_allocation *allocation, unsigned band, int32_t carry);
static void opus_celt_split(struct media_opus_celt_frame *frame, const struct opus_celt_allocation *allocation);
static void opus_celt_read_fine(struct media_opus_range *coder, const struct media_opus_celt_frame *frame, float energy[2][MEDIA_OPUS_BANDS]);

/*
 * Reads a frame's symbols up to its band shapes.
 *
 * The caller has set size, shift, channels, start and end; everything else of
 * the frame is filled here, and energy moves to this frame's envelope.  A
 * silent frame reads only its flag and leaves energy as it was (but for the
 * folding of a mono frame).
 *
 * Procedure referenced: RFC 6716 section 4.3 and Appendix A
 */
void
media_opus_celt_read_head(
	struct media_opus_range *coder,
	struct media_opus_celt_frame *frame,
	float energy[2][MEDIA_OPUS_BANDS])
{
	unsigned band;
	int intra;

	/* A mono frame predicts from the louder of the two channels' last energies. */
	if (frame->channels == 1U) {
		for (band = 0; band < MEDIA_OPUS_BANDS; band++) {
			if (energy[1][band] > energy[0][band])
				energy[0][band] = energy[1][band];
		}
	}

	/* A silent frame has nothing after its flag. */
	opus_celt_clear(frame);
	frame->silence = opus_celt_read_silence(coder, frame->size);
	if (frame->silence != 0)
		return;

	/* The post-filter's parameters, the transient flag and the intra flag. */
	opus_celt_read_post_filter(coder, frame);
	if (frame->shift > 0U)
		frame->transient = opus_celt_read_rare(coder, frame->size);

	/* The intra flag turns off the prediction from the last frame. */
	intra = opus_celt_read_rare(coder, frame->size);

	/* The coarse energy, the time-frequency changes and the spreading. */
	opus_celt_read_coarse(coder, frame, intra, energy);
	opus_celt_read_changes(coder, frame);
	opus_celt_read_spread(coder, frame);

	/* The boosts, the trim and the bit allocation. */
	opus_celt_allocate(coder, frame);

	/* The fine energy follows the allocation. */
	opus_celt_read_fine(coder, frame, energy);
}

/*
 * Spends the bits left at the end of a frame on one more bit of energy for
 * each band and channel, the bands of priority 0 first.
 *
 * Procedure referenced: RFC 6716 section 4.3.2.2 and Appendix A
 */
void
media_opus_celt_read_tail(
	struct media_opus_range *coder,
	const struct media_opus_celt_frame *frame,
	float energy[2][MEDIA_OPUS_BANDS])
{
	int32_t left;
	uint32_t taken;
	float offset;
	unsigned band;
	unsigned channel;
	int priority;

	/* A silent frame has no energy to refine. */
	if (frame->silence != 0)
		return;

	/* The whole bits the frame has not used. */
	left = (int32_t)(8U * frame->size) - media_opus_range_tell(coder);

	/* Priority 0 first, then priority 1, each from the lowest band. */
	for (priority = 0; priority < 2; priority++) {
		for (band = frame->start; band < frame->end; band++) {
			/* A band needs a bit for each channel. */
			if (left < (int32_t)frame->channels)
				return;

			/* The other priority has its own turn. */
			if (frame->priority[band] != priority)
				continue;

			/* Nor does a band that has all its fine bits. */
			if (frame->fine[band] >= OPUS_CELT_FINE_MOST)
				continue;

			/* One bit moves each channel's energy half a step up or down. */
			for (channel = 0; channel < frame->channels; channel++) {
				taken = media_opus_range_raw(coder, 1);
				offset = ((float)taken - 0.5f) / (float)(1 << (frame->fine[band] + 1));
				energy[channel][band] += offset;
				left--;
			}
		}
	}
}

/* Divides rounding toward minus infinity, by a divisor above zero. */
static int32_t
opus_celt_floor_divide(
	int32_t number,
	int32_t divisor)
{
	int32_t magnitude;

	/* A negative number is divided as its magnitude, rounded up. */
	if (number < 0) {
		magnitude = (-number + divisor - 1) / divisor;
		return -magnitude;
	}

	/* Reports the quotient of a number that is not negative. */
	return number / divisor;
}

/* Divides rounding toward zero, by a divisor above zero. */
static int32_t
opus_celt_divide(
	int32_t number,
	int32_t divisor)
{
	int32_t magnitude;

	/* A negative number is divided as its magnitude. */
	if (number < 0) {
		magnitude = -number / divisor;
		return -magnitude;
	}

	/* Reports the quotient of a number that is not negative. */
	return number / divisor;
}

/* Gives a frame's fields the values they have when nothing was read for them. */
static void
opus_celt_clear(
	struct media_opus_celt_frame *frame)
{
	unsigned band;

	/* No post-filter has its shortest period and no gain. */
	frame->silence = 0;
	frame->period = 15U;
	frame->tapset = 0;
	frame->gain = 0.0f;
	frame->transient = 0;
	frame->spread = 2U;
	frame->reserve = 0;
	frame->coded = 0;
	frame->intensity = 0;
	frame->dual = 0;
	frame->balance = 0;

	/* No band has bits, fine energy or a time-frequency change. */
	for (band = 0; band < MEDIA_OPUS_BANDS; band++) {
		frame->tf[band] = 0;
		frame->bits[band] = 0;
		frame->fine[band] = 0;
		frame->priority[band] = 0;
	}
}

/*
 * Reads whether the frame is silent: it is when its bytes are already spent,
 * and its flag is coded only as the very first symbol.
 *
 * Procedure referenced: RFC 6716 section 4.3 and Appendix A
 */
static int
opus_celt_read_silence(
	struct media_opus_range *coder,
	size_t size)
{
	int32_t used;
	int silent;

	/* Nothing left of the frame. */
	used = media_opus_range_tell(coder);
	if (used >= (int32_t)(8U * size))
		return 1;

	/* A frame whose SILK part was read has no flag. */
	if (used != 1)
		return 0;

	/* A 1 in 32768 flag. */
	silent = media_opus_range_bit(coder, 15);

	/* Reports whether the flag was set. */
	return silent;
}

/*
 * Reads the post-filter's period, gain and tapset, which only a frame that
 * starts at band 0 can have.
 *
 * Procedure referenced: RFC 6716 section 4.3.7.1 and Appendix A
 */
static void
opus_celt_read_post_filter(
	struct media_opus_range *coder,
	struct media_opus_celt_frame *frame)
{
	int32_t room;
	int32_t used;
	uint32_t octave;
	uint32_t low;
	uint32_t quarter;
	int coded;

	/* A hybrid frame has none, and neither has a frame without the room for it. */
	if (frame->start != 0U)
		return;

	/* The room the flag and the parameters need. */
	room = (int32_t)(8U * frame->size);
	used = media_opus_range_tell(coder);
	if (used + 16 > room)
		return;

	/* The flag that says it is there. */
	coded = media_opus_range_bit(coder, 1);
	if (coded == 0)
		return;

	/* The period: an octave, then the place in it as raw bits. */
	octave = media_opus_range_uniform(coder, 6U);
	low = media_opus_range_raw(coder, 4U + octave);
	frame->period = (16U << octave) + low - 1U;

	/* The gain, in steps of 3/32. */
	quarter = media_opus_range_raw(coder, 3U);
	frame->gain = (float)(3U * (quarter + 1U)) / 32.0f;

	/* The tapset, when there is room for it. */
	used = media_opus_range_tell(coder);
	if (used + 2 <= room)
		frame->tapset = media_opus_range_symbol(coder, opus_celt_quarters, 2U);
}

/* Reads a flag that is 1 with probability 1/8, when the frame has the room for it. */
static int
opus_celt_read_rare(
	struct media_opus_range *coder,
	size_t size)
{
	int32_t used;
	int flag;

	/* A frame without the room has the flag clear. */
	used = media_opus_range_tell(coder);
	if (used + 3 > (int32_t)(8U * size))
		return 0;

	/* Reads the flag. */
	flag = media_opus_range_bit(coder, 3);

	/* Reports the flag. */
	return flag;
}

/*
 * Reads the coarse energy: for each band and channel a step of 6 dB away from
 * a prediction out of the last frame (not in an intra frame) and out of the
 * steps of the lower bands.
 *
 * Procedure referenced: RFC 6716 section 4.3.2.1 and Appendix A
 */
static void
opus_celt_read_coarse(
	struct media_opus_range *coder,
	const struct media_opus_celt_frame *frame,
	int intra,
	float energy[2][MEDIA_OPUS_BANDS])
{
	const unsigned char *model;
	float previous[2];
	float alpha;
	float beta;
	float floored;
	unsigned band;
	unsigned channel;
	int step;

	/* The prediction of the frame's length, or an intra frame's. */
	alpha = (float)media_opus_celt_alpha[frame->shift] / 32768.0f;
	beta = (float)media_opus_celt_beta[frame->shift] / 32768.0f;
	if (intra != 0) {
		alpha = 0.0f;
		beta = 4915.0f / 32768.0f;
	}

	/* Takes the Laplace model of the frame's length, and no prediction from before the first band. */
	model = media_opus_celt_laplace[frame->shift][intra];
	previous[0] = 0.0f;
	previous[1] = 0.0f;

	/* The channels of each band take turns. */
	for (band = frame->start; band < frame->end; band++) {
		for (channel = 0; channel < frame->channels; channel++) {
			step = opus_celt_read_step(coder, frame->size, model + 2U * band);

			/* The last energy is not taken below -9. */
			floored = energy[channel][band];
			if (floored < -9.0f)
				floored = -9.0f;

			/* Adds the step to the prediction, and carries part of it to the bands above. */
			energy[channel][band] = alpha * floored + previous[channel] + (float)step;
			previous[channel] += (float)step - beta * (float)step;
		}
	}
}

/*
 * Reads one coarse energy step with the richest code the frame has room for.
 *
 * Procedure referenced: RFC 6716 section 4.3.2.1 and Appendix A
 */
static int
opus_celt_read_step(
	struct media_opus_range *coder,
	size_t size,
	const unsigned char *model)
{
	int32_t left;
	unsigned symbol;
	int step;
	int bit;

	/* Counts the bits the frame has left. */
	left = (int32_t)(8U * size) - media_opus_range_tell(coder);

	/* The Laplace model of the band. */
	if (left >= 15) {
		step = opus_celt_read_laplace(coder, (uint32_t)model[0] * 128U, (uint32_t)model[1] * 64U);
		return step;
	}

	/* 0, -1 or 1. */
	if (left >= 2) {
		symbol = media_opus_range_symbol(coder, opus_celt_quarters, 2U);
		step = 0;
		if (symbol == 1U) {
			step = -1;
		} else if (symbol == 2U) {
			step = 1;
		}

		/* Reports the step. */
		return step;
	}

	/* 0 or -1. */
	if (left >= 1) {
		bit = media_opus_range_bit(coder, 1);
		return -bit;
	}

	/* Reports the step, no room being left for one. */
	return -1;
}

/*
 * Reads a value of the Laplace model: zero takes the share at the bottom of
 * 32768, and each larger magnitude two intervals of one width, the negative
 * one first, the width decaying until it is 1.
 *
 * Procedure referenced: RFC 6716 section 4.3.2.1 and Appendix A
 */
static int
opus_celt_read_laplace(
	struct media_opus_range *coder,
	uint32_t zero,
	uint32_t decay)
{
	uint32_t place;
	uint32_t low;
	uint32_t width;
	uint32_t high;
	uint32_t extra;
	int magnitude;
	int value;

	/* Finds where the next symbol lies; the bottom share is the value 0. */
	place = media_opus_range_find(coder, OPUS_CELT_LAPLACE_TOTAL);
	if (place < zero) {
		media_opus_range_take(coder, 0, zero, OPUS_CELT_LAPLACE_TOTAL);
		return 0;
	}

	/* Magnitude 1's intervals. */
	low = zero;
	width = 1U + (((OPUS_CELT_LAPLACE_SPARE - zero) * (16384U - decay)) >> 15);
	magnitude = 1;

	/* Walks the pairs while they are wider than one and the place lies above them. */
	while (width > 1U && place >= low + 2U * width) {
		low += 2U * width;
		width = 1U + ((2U * (width - 1U) * decay) >> 15);
		magnitude++;
	}

	/* All later pairs are two wide: the rest is a division. */
	if (width <= 1U) {
		extra = (place - low) >> 1;
		magnitude += (int)extra;
		low += 2U * extra;
	}

	/* The negative interval is the lower of the pair. */
	value = -magnitude;
	if (place >= low + width) {
		low += width;
		value = magnitude;
	}

	/* The interval's top does not pass the total. */
	high = low + width;
	if (high > OPUS_CELT_LAPLACE_TOTAL)
		high = OPUS_CELT_LAPLACE_TOTAL;

	/* Takes the interval the place lies in. */
	media_opus_range_take(coder, low, high, OPUS_CELT_LAPLACE_TOTAL);

	/* Reports the value. */
	return value;
}

/*
 * Reads each band's time-frequency change: a flag that toggles the choice of
 * the band before, then, when it matters, which of the two tables.
 *
 * Procedure referenced: RFC 6716 section 4.3.4.5 and Appendix A
 */
static void
opus_celt_read_changes(
	struct media_opus_range *coder,
	struct media_opus_celt_frame *frame)
{
	const signed char (*table)[2];
	int32_t room;
	int32_t limit;
	int32_t used;
	unsigned cost;
	unsigned band;
	unsigned select;
	int reserved;
	int choice;
	int any;
	int bit;

	/* The first band's flag is cheaper than the others', and a bit is held for the table. */
	room = (int32_t)(8U * frame->size);
	cost = 4U;
	if (frame->transient != 0)
		cost = 2U;

	/* The bit for the table is held when there is room for it, and the flags have to fit beside it. */
	used = media_opus_range_tell(coder);
	reserved = 0;
	if (frame->shift > 0U && used + (int32_t)cost + 1 <= room)
		reserved = 1;

	/* The flags get what the held bit leaves. */
	limit = room - reserved;

	/* Each band's flag, while the frame has the room. */
	choice = 0;
	any = 0;
	for (band = frame->start; band < frame->end; band++) {
		used = media_opus_range_tell(coder);
		if (used + (int32_t)cost <= limit) {
			bit = media_opus_range_bit(coder, cost);
			choice ^= bit;
			any |= choice;
		}

		/* The band keeps its choice until the table is known. */
		frame->tf[band] = choice;

		/* The later flags of the band are dearer than the first. */
		cost = 5U;
		if (frame->transient != 0)
			cost = 4U;
	}

	/* The table is coded only when the two give different changes. */
	table = media_opus_celt_changes[frame->transient][frame->shift];
	select = 0;
	if (reserved != 0 && table[0][any] != table[1][any])
		select = (unsigned)media_opus_range_bit(coder, 1);

	/* The choices become changes. */
	for (band = frame->start; band < frame->end; band++)
		frame->tf[band] = table[select][frame->tf[band]];
}

/* Reads the spreading of the shapes, 2 when the frame has no room for it. */
static void
opus_celt_read_spread(
	struct media_opus_range *coder,
	struct media_opus_celt_frame *frame)
{
	int32_t used;

	/* Reads the spreading when the frame has the room. */
	used = media_opus_range_tell(coder);
	if (used + 4 <= (int32_t)(8U * frame->size))
		frame->spread = media_opus_range_symbol(coder, opus_celt_spreads, 5U);
}

/*
 * Reads the boosts and the trim and computes each band's shape bits, fine
 * energy bits and priority from the bits the frame has left, with the skip,
 * intensity and dual stereo flags that the allocation reads on the way.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_allocate(
	struct media_opus_range *coder,
	struct media_opus_celt_frame *frame)
{
	struct opus_celt_allocation allocation;

	/* The boosts and the trim, then what is left of the frame's bits. */
	memset(&allocation, 0, sizeof(allocation));
	opus_celt_read_boosts(coder, frame, &allocation);
	opus_celt_read_trim(coder, frame, &allocation);
	opus_celt_reserve(coder, frame, &allocation);

	/* The static allocation that fits the bits left. */
	opus_celt_set_limits(frame, &allocation);
	opus_celt_find_values(frame, &allocation);

	/* The upper bands that are skipped, the stereo flags, and the split into shape and fine bits. */
	opus_celt_read_skips(coder, frame, &allocation);
	opus_celt_read_stereo(coder, frame, &allocation);
	opus_celt_share(frame, &allocation);
	opus_celt_split(frame, &allocation);
}

/*
 * Reads one band's boost flags: each adds one quantum to the band, the first
 * costing first_cost whole bits and the others one, while the frame has the
 * room and the band can use more.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static int32_t
opus_celt_read_boost(
	struct media_opus_range *coder,
	const struct media_opus_celt_frame *frame,
	struct opus_celt_allocation *allocation,
	int32_t bins,
	unsigned band,
	unsigned first_cost)
{
	int32_t budget;
	int32_t used;
	int32_t quantum;
	int32_t boost;
	unsigned cost;
	int bit;

	/* A quantum: a bit per bin, but not less than 6 bits nor more than 8 per bin. */
	quantum = 48;
	if (bins > quantum)
		quantum = bins;

	/* Never more than 8 bits a bin. */
	if (quantum > OPUS_CELT_ONE * bins)
		quantum = OPUS_CELT_ONE * bins;

	/* Flags while there is room for one more and the band can use it. */
	budget = (int32_t)(OPUS_CELT_BYTE * frame->size);
	cost = first_cost;
	boost = 0;
	used = media_opus_range_tell8(coder);
	while (used + OPUS_CELT_ONE * (int32_t)cost < budget - allocation->boosted && boost < allocation->cap[band]) {
		bit = media_opus_range_bit(coder, cost);
		used = media_opus_range_tell8(coder);
		if (bit == 0)
			break;

		/* Each one adds a quantum, and the next costs one bit. */
		boost += quantum;
		allocation->boosted += quantum;
		cost = 1U;
	}

	/* Reports the boost of the band, in eighths of a bit. */
	return boost;
}

/*
 * Gives each band its most bits and reads its boost.  A boosted band makes
 * the first flag of the next one cheaper.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_read_boosts(
	struct media_opus_range *coder,
	const struct media_opus_celt_frame *frame,
	struct opus_celt_allocation *allocation)
{
	int32_t bins;
	unsigned first_cost;
	unsigned band;
	unsigned width;

	/* The first flag starts at its full cost. */
	first_cost = OPUS_CELT_BOOST_COST;

	/* Gives each band its most and reads its boost. */
	for (band = frame->start; band < frame->end; band++) {
		/* The most bits of the band. */
		width = (unsigned)(media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band]) << frame->shift;
		bins = (int32_t)(frame->channels * width);
		allocation->cap[band] = (int32_t)(media_opus_celt_caps[2U * frame->shift + frame->channels - 1U][band] + 64U) * bins / 4;

		/* Its boost. */
		allocation->boost[band] = opus_celt_read_boost(coder, frame, allocation, bins, band, first_cost);
		if (allocation->boost[band] > 0 && first_cost > OPUS_CELT_BOOST_LEAST)
			first_cost--;
	}
}

/*
 * Reads the trim, which tilts the allocation to the low or the high bands.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_read_trim(
	struct media_opus_range *coder,
	const struct media_opus_celt_frame *frame,
	struct opus_celt_allocation *allocation)
{
	int32_t used;
	int32_t room;

	/* A trim of 5 tilts nothing; the symbol is read when there is room. */
	allocation->trim = 5;
	room = (int32_t)(OPUS_CELT_BYTE * frame->size) - allocation->boosted;
	used = media_opus_range_tell8(coder);
	if (used + 48 <= room)
		allocation->trim = (int)media_opus_range_symbol(coder, opus_celt_trims, 7U);
}

/*
 * Takes what the frame has left, holding back the anti-collapse bit of a
 * transient frame and the flags the allocation itself reads.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_reserve(
	struct media_opus_range *coder,
	struct media_opus_celt_frame *frame,
	struct opus_celt_allocation *allocation)
{
	int32_t left;
	int32_t bands;

	/* One eighth of a bit is kept back to be safe. */
	left = (int32_t)(OPUS_CELT_BYTE * frame->size) - media_opus_range_tell8(coder) - 1;

	/* The anti-collapse flag of a transient frame of 10 or 20 ms. */
	frame->reserve = 0;
	if (frame->transient != 0 &&
	    frame->shift >= 2U &&
	    left >= OPUS_CELT_ONE * (int32_t)(frame->shift + 2U)) {
		frame->reserve = OPUS_CELT_ONE;
		left -= OPUS_CELT_ONE;
	}

	/* A spent frame has nothing to give. */
	if (left < 0)
		left = 0;

	/* The flag of the last skipped band. */
	if (left >= OPUS_CELT_ONE) {
		allocation->skip_reserve = OPUS_CELT_ONE;
		left -= OPUS_CELT_ONE;
	}

	/* The first intensity band and the dual stereo flag of a stereo frame. */
	bands = media_opus_celt_intensity_bits[frame->end - frame->start];
	if (frame->channels == 2U && bands <= left) {
		allocation->intensity_reserve = bands;
		left -= bands;
		if (left >= OPUS_CELT_ONE) {
			allocation->dual_reserve = OPUS_CELT_ONE;
			left -= OPUS_CELT_ONE;
		}
	}

	/* Gives the allocation what is left after the reserves. */
	allocation->total = left;
}

/*
 * Gives each band the least it codes shapes with and its share of the trim's
 * tilt.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_set_limits(
	const struct media_opus_celt_frame *frame,
	struct opus_celt_allocation *allocation)
{
	int32_t channels;
	int32_t width;
	int32_t bins;
	int32_t tilt;
	int32_t least;
	int32_t slope;
	unsigned band;

	/* Takes the tilt's slope from the trim and the frame's length. */
	channels = (int32_t)frame->channels;
	slope = allocation->trim - 5 - (int32_t)frame->shift;

	/* Gives each band its least and its tilt. */
	for (band = frame->start; band < frame->end; band++) {
		width = media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band];
		bins = width << frame->shift;

		/* One bit a channel, or 3/2 bit for each 1/8 of a bin. */
		least = 3 * bins / 2;
		if (least < OPUS_CELT_ONE * channels)
			least = OPUS_CELT_ONE * channels;

		/* The least of the band. */
		allocation->threshold[band] = least;

		/* The tilt grows with the distance to the end of the bands. */
		tilt = channels * width * slope * (int32_t)(frame->end - 1U - band) * (int32_t)(OPUS_CELT_ONE << frame->shift);
		tilt = opus_celt_floor_divide(tilt, 64);

		/* A band of one bin needs less, as its coarse energy says most of it. */
		if (bins == 1)
			tilt -= OPUS_CELT_ONE * channels;

		/* The tilt of the band. */
		allocation->tilt[band] = tilt;
	}
}

/*
 * Gives a band's amount at a quality of the static table, or at the row above
 * it, the most bits of the band, with its tilt.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static int32_t
opus_celt_row(
	const struct media_opus_celt_frame *frame,
	const struct opus_celt_allocation *allocation,
	int row,
	unsigned band)
{
	int32_t width;
	int32_t amount;

	/* A band the row gives nothing stays at nothing. */
	if (row >= OPUS_CELT_CAP_ROW) {
		amount = allocation->cap[band];
	} else {
		width = media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band];
		amount = (int32_t)frame->channels * width * media_opus_celt_allocation[band][row];
		amount = (amount << frame->shift) / 4;
	}

	/* Nothing from the row means nothing, without tilt. */
	if (amount <= 0)
		return 0;

	/* The tilt cannot take a band below nothing. */
	amount += allocation->tilt[band];
	if (amount < 0)
		amount = 0;

	/* Reports the amount of the band. */
	return amount;
}

/*
 * Turns the amounts wanted into the amounts given, and gives their sum: up to
 * the highest band that reaches its least, each keeps its amount up to its
 * most; above it, a band gets one bit a channel or nothing.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static int32_t
opus_celt_level(
	const struct media_opus_celt_frame *frame,
	const struct opus_celt_allocation *allocation,
	int32_t *values)
{
	int32_t one_bit;
	int32_t sum;
	unsigned band;
	unsigned top;

	/* The band after the highest that reaches its least; start when none does. */
	top = frame->end;
	while (top > frame->start && values[top - 1U] < allocation->threshold[top - 1U])
		top--;

	/* Counts one bit a channel, what a band above the top gets. */
	one_bit = OPUS_CELT_ONE * (int32_t)frame->channels;
	sum = 0;

	/* Gives each band its amount within the limits. */
	for (band = frame->start; band < frame->end; band++) {
		if (band < top) {
			if (values[band] > allocation->cap[band])
				values[band] = allocation->cap[band];
		} else if (values[band] >= one_bit) {
			values[band] = one_bit;
		} else {
			values[band] = 0;
		}

		/* The sum of what is given. */
		sum += values[band];
	}

	/* Reports what the amounts given cost. */
	return sum;
}

/*
 * Gives the highest quality of the static table, 1 to 10, whose amounts with
 * the boosts fit, or 0.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static int
opus_celt_find_row(
	const struct media_opus_celt_frame *frame,
	const struct opus_celt_allocation *allocation)
{
	int32_t values[MEDIA_OPUS_BANDS];
	int32_t sum;
	unsigned band;
	int low;
	int high;
	int middle;
	int best;

	/* The sum only grows with the quality, so it is found by halving. */
	low = 1;
	high = OPUS_CELT_CAP_ROW - 1;
	best = 0;
	while (low <= high) {
		middle = (low + high) / 2;
		for (band = frame->start; band < frame->end; band++)
			values[band] = opus_celt_row(frame, allocation, middle, band) + allocation->boost[band];

		/* The sum those amounts would cost. */
		sum = opus_celt_level(frame, allocation, values);

		/* Keeps the step's half that fits. */
		if (sum <= allocation->total) {
			best = middle;
			low = middle + 1;
		} else {
			high = middle - 1;
		}
	}

	/* Reports the quality found. */
	return best;
}

/*
 * Gives the highest of the 64 steps from a quality to the next whose amounts
 * fit, base and gap being each band's amount and step.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static int
opus_celt_find_step(
	const struct media_opus_celt_frame *frame,
	const struct opus_celt_allocation *allocation,
	const int32_t *base,
	const int32_t *gap)
{
	int32_t values[MEDIA_OPUS_BANDS];
	int32_t sum;
	unsigned band;
	int low;
	int high;
	int middle;
	int best;

	/* The sum only grows with the step, so it is found by halving. */
	low = 1;
	high = OPUS_CELT_STEPS;
	best = 0;
	while (low <= high) {
		middle = (low + high) / 2;
		for (band = frame->start; band < frame->end; band++)
			values[band] = base[band] + middle * gap[band] / 64;

		/* The sum this step would cost. */
		sum = opus_celt_level(frame, allocation, values);

		/* Keeps the half that fits. */
		if (sum <= allocation->total) {
			best = middle;
			low = middle + 1;
		} else {
			high = middle - 1;
		}
	}

	/* Reports the step found. */
	return best;
}

/*
 * Gives each band its value: between the quality found and the next, the
 * highest of 64 steps whose amounts fit.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_find_values(
	const struct media_opus_celt_frame *frame,
	struct opus_celt_allocation *allocation)
{
	int32_t base[MEDIA_OPUS_BANDS];
	int32_t gap[MEDIA_OPUS_BANDS];
	int32_t next;
	unsigned band;
	int row;
	int best;

	/* The row found and the step up to the next one. */
	row = opus_celt_find_row(frame, allocation);
	for (band = frame->start; band < frame->end; band++) {
		base[band] = opus_celt_row(frame, allocation, row, band);
		if (row > 0)
			base[band] += allocation->boost[band];

		/* The step from this row to the next. */
		next = opus_celt_row(frame, allocation, row + 1, band) + allocation->boost[band];
		gap[band] = 0;
		if (next > base[band])
			gap[band] = next - base[band];
	}

	/* Finds the highest step from this row whose amounts fit. */
	best = opus_celt_find_step(frame, allocation, base, gap);

	/* The values of that step, none above its band's most. */
	for (band = frame->start; band < frame->end; band++)
		allocation->value[band] = base[band] + best * gap[band] / 64;

	/* Each band keeps what the levelling leaves it. */
	opus_celt_level(frame, allocation, allocation->value);
	for (band = frame->start; band < frame->end; band++) {
		if (allocation->value[band] > allocation->cap[band])
			allocation->value[band] = allocation->cap[band];
	}
}

/*
 * Gives the bits not handed out when the bands up to top are kept: the values
 * of those bands are spent, the bands above them keep their little, and the
 * intensity reserve shrinks with the bands left to name.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static int32_t
opus_celt_left(
	const struct media_opus_celt_frame *frame,
	const struct opus_celt_allocation *allocation,
	unsigned top)
{
	int32_t left;
	unsigned band;

	/* Takes off what the kept bands take. */
	left = allocation->total;
	for (band = frame->start; band <= top; band++)
		left -= allocation->value[band];

	/* The skipped bands cost what they keep and their flags. */
	for (band = top + 1U; band < frame->end; band++)
		left -= allocation->kept[band] + allocation->flag[band];

	/* A smaller number of bands takes fewer bits to name the intensity band. */
	if (allocation->intensity_reserve > 0) {
		left += media_opus_celt_intensity_bits[frame->end - frame->start];
		left -= media_opus_celt_intensity_bits[top + 1U - frame->start];
	}

	/* Reports the bits not handed out. */
	return left;
}

/*
 * Gives what the band would get if it and every band below it were kept: its
 * value, its width's part of the bits left and the rest that reaches it.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static int32_t
opus_celt_would_get(
	const struct media_opus_celt_frame *frame,
	const struct opus_celt_allocation *allocation,
	unsigned band)
{
	int32_t left;
	int32_t width;
	int32_t each;
	int32_t rest;
	int32_t share;

	/* Takes the bits left over the bands up to this one, a whole share for each bin. */
	left = opus_celt_left(frame, allocation, band);
	width = media_opus_celt_edges[band + 1U] - media_opus_celt_edges[frame->start];
	each = opus_celt_divide(left, width);

	/* The rest that reaches past the lower bands. */
	rest = left - each * width;
	rest -= media_opus_celt_edges[band] - media_opus_celt_edges[frame->start];
	if (rest < 0)
		rest = 0;

	/* Adds the band's value, its width's share and the rest that reaches it. */
	share = allocation->value[band] + each * (media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band]) + rest;

	/* Reports what the band would get. */
	return share;
}

/* Gives the highest band with a boost, or the first band when none has one. */
static unsigned
opus_celt_highest_boost(
	const struct media_opus_celt_frame *frame,
	const struct opus_celt_allocation *allocation)
{
	unsigned highest;
	unsigned band;

	/* Remembers the last band with a boost. */
	highest = frame->start;
	for (band = frame->start; band < frame->end; band++) {
		if (allocation->boost[band] > 0)
			highest = band;
	}

	/* Reports the band found. */
	return highest;
}

/*
 * Skips upper bands, from the highest down, until one that is boosted or that
 * the encoder's flag keeps.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_read_skips(
	struct media_opus_range *coder,
	struct media_opus_celt_frame *frame,
	struct opus_celt_allocation *allocation)
{
	int32_t share;
	int32_t least;
	int32_t one_bit;
	int32_t flag;
	unsigned band;
	unsigned boosted;
	int bit;

	/* The highest boosted band is never skipped. */
	boosted = opus_celt_highest_boost(frame, allocation);
	one_bit = OPUS_CELT_ONE * (int32_t)frame->channels;
	band = frame->end - 1U;

	/* The loop ends at the boosted band at the latest. */
	for (;;) {
		/* What this band would get if the bands below it were kept. */
		share = opus_celt_would_get(frame, allocation, band);

		/* The boosted band stays, and the flag held for it is not needed. */
		if (band <= boosted) {
			allocation->total += allocation->skip_reserve;
			break;
		}

		/* A band with enough bits has a flag that keeps it and every lower one. */
		flag = 0;
		least = allocation->threshold[band];
		if (least < one_bit + OPUS_CELT_ONE)
			least = one_bit + OPUS_CELT_ONE;

		/* The flag is read only for such a band. */
		if (share >= least) {
			bit = media_opus_range_bit(coder, 1);
			if (bit != 0)
				break;

			/* Its bit was spent, and the band goes. */
			flag = OPUS_CELT_ONE;
		}

		/* A skipped band keeps one bit a channel for its fine energy, when it can. */
		allocation->flag[band] = flag;
		allocation->kept[band] = 0;
		if (share - flag >= one_bit)
			allocation->kept[band] = one_bit;

		/* On to the next band down. */
		band--;
	}

	/* The bands above the last one kept are not coded. */
	frame->coded = band + 1U;
}

/*
 * Reads the first intensity stereo band and the dual stereo flag.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_read_stereo(
	struct media_opus_range *coder,
	struct media_opus_celt_frame *frame,
	struct opus_celt_allocation *allocation)
{
	uint32_t place;

	/* A frame without the reserve names no band. */
	frame->intensity = 0;
	if (allocation->intensity_reserve > 0) {
		place = media_opus_range_uniform(coder, frame->coded + 1U - frame->start);
		frame->intensity = frame->start + place;
	}

	/* Intensity stereo from the first band leaves no dual stereo, and its flag's bit is free. */
	frame->dual = 0;
	if (frame->intensity > frame->start) {
		if (allocation->dual_reserve > 0)
			frame->dual = media_opus_range_bit(coder, 1);
	} else {
		allocation->total += allocation->dual_reserve;
	}
}

/*
 * Hands the bits left to the coded bands, the same for each bin, and the rest
 * to the lowest bands.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_share(
	const struct media_opus_celt_frame *frame,
	struct opus_celt_allocation *allocation)
{
	int32_t left;
	int32_t width;
	int32_t each;
	int32_t rest;
	int32_t extra;
	int32_t own;
	unsigned band;

	/* Takes the bits left for the coded bands, the same for each bin. */
	left = opus_celt_left(frame, allocation, frame->coded - 1U);
	width = media_opus_celt_edges[frame->coded] - media_opus_celt_edges[frame->start];
	each = opus_celt_divide(left, width);
	rest = left - each * width;

	/* Gives each coded band its value and its part of what is left. */
	for (band = frame->start; band < frame->coded; band++) {
		own = media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band];

		/* This band's part of the rest: what reaches past the lower bands, up to its width. */
		extra = rest - (media_opus_celt_edges[band] - media_opus_celt_edges[frame->start]);
		if (extra > own)
			extra = own;

		/* Nothing of the rest reaches a band above it. */
		if (extra < 0)
			extra = 0;

		/* Gives the band its share. */
		allocation->share[band] = allocation->value[band] + each * own + extra;
	}
}

/*
 * Gives the fine energy bits of a band of more than one bin that takes spent
 * eighths, and in priority whether it is served first at the end of the frame.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static int32_t
opus_celt_fine_bits(
	const struct media_opus_celt_frame *frame,
	unsigned band,
	int32_t bins,
	int32_t spent,
	int *priority)
{
	int32_t channels;
	int32_t one_bit;
	int32_t freedom;
	int32_t log_bins;
	int32_t balance;
	int32_t fine;

	/* Takes the bits of one fine bit a channel. */
	channels = (int32_t)frame->channels;
	one_bit = OPUS_CELT_ONE * channels;

	/* The degrees of freedom: a mid-side band also has the angle between them. */
	freedom = channels * bins;
	if (channels == 2 &&
	    bins > 2 &&
	    frame->dual == 0 &&
	    band < frame->intensity)
		freedom++;

	/* The logarithm of the band's size, over its degrees of freedom. */
	log_bins = freedom * (media_opus_celt_log_widths[band] + OPUS_CELT_ONE * (int32_t)frame->shift);

	/* The share the fine bits get, biased for small bands. */
	balance = spent + log_bins / 2 - 21 * freedom;
	if (bins == 2)
		balance += 2 * freedom;

	/* The first bits are cheaper still. */
	if (balance < 16 * freedom) {
		balance += log_bins / 4;
	} else if (balance < 24 * freedom) {
		balance += log_bins / 8;
	}

	/* Whole fine bits, rounded to the nearest. */
	fine = opus_celt_divide(balance + 4 * freedom, OPUS_CELT_ONE * freedom);
	if (fine < 0)
		fine = 0;

	/* No more than the most a band may have. */
	if (fine > OPUS_CELT_FINE_MOST)
		fine = OPUS_CELT_FINE_MOST;

	/* No more than the band's bits pay for. */
	if (fine > spent / one_bit)
		fine = spent / one_bit;

	/* A band rounded down is served first at the end of the frame. */
	*priority = 0;
	if (OPUS_CELT_ONE * fine * freedom >= balance)
		*priority = 1;

	/* Reports the fine bits. */
	return fine;
}

/*
 * Splits one coded band's share, with what the band below could not use, into
 * shape bits and fine energy bits, and gives what this band cannot use.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static int32_t
opus_celt_split_band(
	struct media_opus_celt_frame *frame,
	const struct opus_celt_allocation *allocation,
	unsigned band,
	int32_t carry)
{
	int32_t one_bit;
	int32_t bins;
	int32_t amount;
	int32_t most;
	int32_t spent;
	int32_t excess;
	int32_t fine;
	int32_t extra;

	/* Takes the band's size in bins and the cost of one bit a channel. */
	one_bit = OPUS_CELT_ONE * (int32_t)frame->channels;
	bins = (media_opus_celt_edges[band + 1U] - media_opus_celt_edges[band]) << frame->shift;

	/* What the band takes: a band of one bin only takes sign bits. */
	amount = allocation->share[band] + carry;
	most = allocation->cap[band];
	if (bins == 1)
		most = one_bit;

	/* It takes no more than its most; the excess is what is over. */
	spent = amount;
	if (spent > most)
		spent = most;

	/* Keeps what is over the most. */
	excess = amount - spent;

	/* A band of one bin has no fine bits of its own. */
	fine = 0;
	if (bins == 1) {
		frame->priority[band] = 1;
	} else {
		fine = opus_celt_fine_bits(frame, band, bins, spent, &frame->priority[band]);
	}

	/* The rest of what it takes is for the shape. */
	frame->bits[band] = spent - one_bit * fine;

	/* Bits past the band's most become fine bits, and what is still over is carried. */
	if (excess <= 0) {
		frame->fine[band] = (int)fine;
		return 0;
	}

	/* The bits past the most go to the fine energy, which decides the priority again. */
	extra = excess / one_bit;
	if (extra > OPUS_CELT_FINE_MOST - fine)
		extra = OPUS_CELT_FINE_MOST - fine;

	/* Keeps the fine bits with the extra ones, at priority 0 for now. */
	frame->fine[band] = (int)(fine + extra);
	frame->priority[band] = 0;
	if (one_bit * extra >= excess - carry)
		frame->priority[band] = 1;

	/* What could not be used moves on to the next band. */
	return excess - one_bit * extra;
}

/*
 * Splits each coded band's share into shape bits and fine energy bits, and
 * gives the skipped bands their fine bits.
 *
 * Procedure referenced: RFC 6716 section 4.3.3 and Appendix A
 */
static void
opus_celt_split(
	struct media_opus_celt_frame *frame,
	const struct opus_celt_allocation *allocation)
{
	int32_t one_bit;
	int32_t carry;
	unsigned band;

	/* Takes the cost of one fine bit for each channel. */
	one_bit = OPUS_CELT_ONE * (int32_t)frame->channels;

	/* What a band cannot use moves on to the next. */
	carry = 0;
	for (band = frame->start; band < frame->coded; band++)
		carry = opus_celt_split_band(frame, allocation, band, carry);

	/* Keeps what the last coded band could not use. */
	frame->balance = carry;

	/* A skipped band has no shape, and the bit it kept is its fine energy. */
	for (band = frame->coded; band < frame->end; band++) {
		frame->bits[band] = 0;
		frame->fine[band] = (int)(allocation->kept[band] / one_bit);
		frame->priority[band] = 0;
		if (frame->fine[band] == 0)
			frame->priority[band] = 1;
	}
}

/*
 * Reads each band's fine energy, the place inside its coarse step.
 *
 * Procedure referenced: RFC 6716 section 4.3.2.2 and Appendix A
 */
static void
opus_celt_read_fine(
	struct media_opus_range *coder,
	const struct media_opus_celt_frame *frame,
	float energy[2][MEDIA_OPUS_BANDS])
{
	uint32_t taken;
	float offset;
	unsigned band;
	unsigned channel;

	/* Reads the fine bits of each band. */
	for (band = frame->start; band < frame->end; band++) {
		/* A band without fine bits keeps its coarse energy. */
		if (frame->fine[band] <= 0)
			continue;

		/* The middle of the step the raw bits name. */
		for (channel = 0; channel < frame->channels; channel++) {
			taken = media_opus_range_raw(coder, (unsigned)frame->fine[band]);
			offset = ((float)taken + 0.5f) / (float)(1 << frame->fine[band]) - 0.5f;
			energy[channel][band] += offset;
		}
	}
}
