/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bit rate control of the software H.264 encoder (h264enc-rate.h).
 *
 * A macroblock's bits halve for each 6 steps the quantizer goes up (the
 * quantizer's step doubles, ITU-T H.264 (08/2021) 8.6.1), which is how the
 * guess made at quantizer 26 is carried to the others.
 */

#include "h264enc-rate.h"

/* A picture's budget is this part of a second of bitrate, less the debt. */
#define H264ENC_RATE_WINDOW		10U

/* The least budget: this part of a second of bitrate. */
#define H264ENC_RATE_FLOOR		200U

/* The most budget: this part of a second of max_bitrate, and of a key picture's. */
#define H264ENC_RATE_PEAK		4U
#define H264ENC_RATE_KEY_PEAK		2U

/* The guess of a changed macroblock's bits at quantizer 26, before a picture told. */
#define H264ENC_RATE_SCALE_START	400.0

/* How much of the guess the last picture makes. */
#define H264ENC_RATE_SCALE_NEW		0.3

/* The fewest written macroblocks a picture's bits are learnt from. */
#define H264ENC_RATE_LEARN_MIN		16U

/* The most steps a picture's quantizer goes down from the one before. */
#define H264ENC_RATE_STEP_DOWN		2U

/* The quantizer the guess is made at. */
#define H264ENC_RATE_QP_SCALE		26

/* The longest time between two pictures that is accounted, in microseconds. */
#define H264ENC_RATE_ELAPSED_MAX	10000000

/* The microseconds of a second. */
#define H264ENC_RATE_SECOND		1000000U

static uint64_t rate_credit(const struct h264enc_rate *rate);
static double rate_power(int32_t steps);

/*
 * Starts the control of a stream, with nothing accounted and the first
 * guess of a macroblock's bits.
 */
void
h264enc_rate_init(
	struct h264enc_rate *rate,
	uint32_t bitrate,
	uint32_t max_bitrate)
{
	/* The rates. */
	h264enc_rate_set(rate, bitrate, max_bitrate);

	/* No picture yet: no debt and no quantizer. */
	rate->last_us = 0;
	rate->debt = 0;
	rate->scale = H264ENC_RATE_SCALE_START;
	rate->qp = 0U;
}

/*
 * Changes the rates from the next picture on; the debt stays, and is bound
 * by the new rates at that picture.
 */
void
h264enc_rate_set(
	struct h264enc_rate *rate,
	uint32_t bitrate,
	uint32_t max_bitrate)
{
	/* The average, and the peak, which is never below it. */
	rate->bitrate = bitrate;
	rate->max_bitrate = max_bitrate;
	if (max_bitrate < bitrate)
		rate->max_bitrate = bitrate;
}

/*
 * Gives back what bitrate allows since the last picture, and chooses the
 * picture's budget and the finest quantizer its changed macroblocks fit it at.
 */
uint32_t
h264enc_rate_picture(
	struct h264enc_rate *rate,
	int64_t time_us,
	uint32_t changed,
	uint32_t macroblocks,
	int key,
	uint64_t *budget)
{
	int64_t elapsed;
	int64_t least;
	int64_t room;
	int64_t most;
	double needed;
	double expected;
	double factor;
	uint32_t qp;

	/* The bits the time since the last picture allowed. */
	if (rate->qp != 0U) {
		elapsed = time_us - rate->last_us;
		if (elapsed > H264ENC_RATE_ELAPSED_MAX)
			elapsed = H264ENC_RATE_ELAPSED_MAX;

		/* A clock that went back counts as none. */
		if (elapsed < 0)
			elapsed = 0;

		/* The budget of the time passed is paid off. */
		rate->debt -= (int64_t)((uint64_t)rate->bitrate * (uint64_t)elapsed / H264ENC_RATE_SECOND);
	}

	/* From this picture on. */
	rate->last_us = time_us;

	/* What a quiet time saved is kept only so far. */
	least = -(int64_t)rate_credit(rate);
	if (rate->debt < least)
		rate->debt = least;

	/* What is owed is kept only up to one second of the average. */
	most = (int64_t)rate->bitrate;
	if (rate->debt > most)
		rate->debt = most;

	/* The budget: the window less the debt, within the floor and the peak. */
	room = (int64_t)(rate->bitrate / H264ENC_RATE_WINDOW) - rate->debt;
	least = (int64_t)(rate->bitrate / H264ENC_RATE_FLOOR);
	if (room < least)
		room = least;

	/* A picture takes no more than the peak, a key picture a larger one. */
	most = (int64_t)(rate->max_bitrate / H264ENC_RATE_PEAK);
	if (key != 0)
		most = (int64_t)(rate->max_bitrate / H264ENC_RATE_KEY_PEAK);

	/* Held under it. */
	if (room > most)
		room = most;

	/* Succeeded: the bytes this picture may take. */
	*budget = (uint64_t)room;

	/* A key picture codes every macroblock. */
	if (key != 0)
		changed = macroblocks;

	/* The finest quantizer the changed macroblocks are expected to fit at. */
	needed = (double)changed * rate->scale;
	for (qp = H264ENC_RATE_QP_MIN; qp < H264ENC_RATE_QP_MAX; qp++) {
		factor = rate_power(H264ENC_RATE_QP_SCALE - (int32_t)qp);
		expected = needed * factor;
		if (expected <= (double)*budget)
			break;
	}

	/* The quantizer comes down slowly, so that the picture does not overshoot when the guess is low. */
	if (rate->qp != 0U && qp + H264ENC_RATE_STEP_DOWN < rate->qp)
		qp = rate->qp - H264ENC_RATE_STEP_DOWN;

	/* Kept for the next picture. */
	rate->qp = qp;

	/* Succeeded: the picture's quantizer. */
	return qp;
}

/*
 * Returns the macroblocks the budget has room for beside the changed ones.
 */
uint64_t
h264enc_rate_spare(
	const struct h264enc_rate *rate,
	uint32_t changed,
	uint64_t budget)
{
	double expected;
	double factor;
	double spare;

	/* What the changed macroblocks are expected to take. */
	factor = rate_power(H264ENC_RATE_QP_SCALE - (int32_t)rate->qp);
	expected = (double)changed * rate->scale * factor;
	if (expected >= (double)budget)
		return 0U;

	/* The rest, in macroblocks of the guess at quantizer 26. */
	spare = ((double)budget - expected) / rate->scale;

	/* Succeeded: the macroblocks there is room for. */
	return (uint64_t)spare;
}

/*
 * Accounts a coded picture: its bits are owed, and what its written
 * macroblocks took makes a part of the guess.
 */
void
h264enc_rate_done(
	struct h264enc_rate *rate,
	uint64_t bits,
	uint32_t written,
	uint64_t qp_sum)
{
	uint64_t mean;
	double factor;
	double took;

	/* The picture's bits. */
	rate->debt += (int64_t)bits;

	/* A picture that wrote hardly anything, mostly its headers, tells nothing of a macroblock. */
	if (written < H264ENC_RATE_LEARN_MIN)
		return;

	/* A macroblock's bits, carried from the mean quantizer to 26. */
	mean = (qp_sum + written / 2U) / written;
	factor = rate_power((int32_t)mean - H264ENC_RATE_QP_SCALE);
	took = (double)bits / (double)written * factor;
	rate->scale = rate->scale * (1.0 - H264ENC_RATE_SCALE_NEW) + took * H264ENC_RATE_SCALE_NEW;
}

/*
 * The bits a quiet time may save for the pictures after it: half a second of
 * bitrate, but no more than the peak leaves room for in one second, a tenth
 * of a second of bitrate and what max_bitrate is above bitrate.
 */
static uint64_t
rate_credit(
	const struct h264enc_rate *rate)
{
	uint64_t half;
	uint64_t above;

	/* Half a second of the average. */
	half = rate->bitrate / 2U;

	/* What one second at the peak has beside one at the average, and the window. */
	above = (uint64_t)rate->bitrate / H264ENC_RATE_WINDOW + (rate->max_bitrate - rate->bitrate);
	if (above < half)
		return above;

	/* Succeeded: half a second. */
	return half;
}

/* 2 to the power steps / 6, from the six sixths and the halvings and doublings of the whole part. */
static double
rate_power(
	int32_t steps)
{
	/* 2^(0/6) to 2^(5/6). */
	static const double sixths[6] = {
		1.0, 1.122462048309373, 1.2599210498948732, 1.4142135623730951, 1.5874010519681994, 1.7817974362806785
	};
	int32_t whole;
	int32_t part;
	double value;

	/* The whole part, rounded down, and the sixths left. */
	whole = steps / 6;
	part = steps % 6;
	if (part < 0) {
		part += 6;
		whole--;
	}

	/* The sixths' power, then doubled or halved for each whole step. */
	value = sixths[part];
	for (; whole > 0; whole--)
		value *= 2.0;

	/* The halves below the base. */
	for (; whole < 0; whole++)
		value *= 0.5;

	/* Succeeded: the power. */
	return value;
}
