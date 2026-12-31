/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The quantizer rule of a hardware recording (rate.h): a last second above 24
 * Mbit/s raises it by 4; otherwise an average over the last four seconds above
 * 12 Mbit/s raises it by 2, and one below 6 Mbit/s lowers it by 1.
 */

#include "userland/desktop/recorder/rate.h"

#include <string.h>

/* A second in microseconds, and the bit rates the rule compares with. */
#define RATE_SECOND_US		1000000
#define RATE_PEAK		24000000ULL
#define RATE_HIGH		12000000ULL
#define RATE_LOW		6000000ULL

/* The steps of the rule. */
#define RATE_PEAK_STEP		4U
#define RATE_HIGH_STEP		2U

static uint64_t rate_bits(uint64_t bytes, uint64_t us);

/*
 * Starts the account at now_us with the first quantizer.
 */
void
record_rate_start(
	struct record_rate *rate,
	int64_t now_us)
{
	/* No second has passed yet. */
	memset(rate, 0, sizeof(*rate));
	rate->quantizer = RECORD_QUANTIZER_START;
	rate->since_us = now_us;
}

/*
 * Counts an encoded picture.
 */
void
record_rate_add(
	struct record_rate *rate,
	size_t size)
{
	/* The picture belongs to the second under way. */
	rate->bytes += size;
}

/*
 * Moves the quantizer once a second has passed since the last move.
 */
unsigned
record_rate_step(
	struct record_rate *rate,
	int64_t now_us)
{
	uint64_t elapsed;
	uint64_t total_bytes;
	uint64_t total_us;
	uint64_t last;
	uint64_t average;
	unsigned index;

	/* Nothing moves until a second has passed. */
	if (now_us - rate->since_us < RATE_SECOND_US)
		return rate->quantizer;

	/* The second under way becomes the newest of the past ones, the oldest leaving. */
	elapsed = (uint64_t)(now_us - rate->since_us);
	rate->past_bytes[rate->next] = rate->bytes;
	rate->past_us[rate->next] = elapsed;
	rate->next = (rate->next + 1U) % RECORD_RATE_SECONDS;
	if (rate->past < RECORD_RATE_SECONDS)
		rate->past++;

	/* The bit rate of the last second alone, and on average. */
	last = rate_bits(rate->bytes, elapsed);
	total_bytes = 0U;
	total_us = 0U;
	for (index = 0U; index < rate->past; index++) {
		total_bytes += rate->past_bytes[index];
		total_us += rate->past_us[index];
	}

	/* The average over the seconds held. */
	average = rate_bits(total_bytes, total_us);

	/* A burst raises it fastest, a high average raises it, a low one lowers it. */
	if (last > RATE_PEAK) {
		rate->quantizer += RATE_PEAK_STEP;
	} else if (average > RATE_HIGH) {
		rate->quantizer += RATE_HIGH_STEP;
	} else if (average < RATE_LOW) {
		rate->quantizer--;
	}

	/* Kept inside the range. */
	if (rate->quantizer > RECORD_QUANTIZER_MAX)
		rate->quantizer = RECORD_QUANTIZER_MAX;

	/* The range has a floor too. */
	if (rate->quantizer < RECORD_QUANTIZER_MIN)
		rate->quantizer = RECORD_QUANTIZER_MIN;

	/* The next second starts empty. */
	rate->since_us = now_us;
	rate->bytes = 0U;

	/* Succeeded: the quantizer of the next second. */
	return rate->quantizer;
}

/* The bit rate of bytes over us microseconds. */
static uint64_t
rate_bits(
	uint64_t bytes,
	uint64_t us)
{
	/* The caller never divides by nothing: a second at least has passed. */
	return bytes * 8U * RATE_SECOND_US / us;
}
