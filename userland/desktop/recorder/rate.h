/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The quantizer of a hardware encoder, which keeps no bit rate of its own:
 * once a second the bytes that came out move it.  A pure account of times and
 * sizes; the caller gives both.
 */

#ifndef RECORDER_RATE_H
#define RECORDER_RATE_H

#include <stddef.h>
#include <stdint.h>

/* The first quantizer and the range it moves in. */
#define RECORD_QUANTIZER_START	26U
#define RECORD_QUANTIZER_MIN	22U
#define RECORD_QUANTIZER_MAX	34U

/* The seconds the average looks back over. */
#define RECORD_RATE_SECONDS	4U

/*
 * The bytes of the second under way and of the last seconds, and the
 * quantizer they chose.  It lasts as long as one recording.
 */
struct record_rate {
	unsigned quantizer;
	int64_t since_us;
	uint64_t bytes;
	uint64_t past_bytes[RECORD_RATE_SECONDS];
	uint64_t past_us[RECORD_RATE_SECONDS];
	unsigned past;
	unsigned next;
};

/* Starts the account at now_us with the first quantizer. */
void record_rate_start(struct record_rate *rate, int64_t now_us);

/* Counts an encoded picture of size bytes. */
void record_rate_add(struct record_rate *rate, size_t size);

/* Moves the quantizer once a second has passed since the last move, and answers it. */
unsigned record_rate_step(struct record_rate *rate, int64_t now_us);

#endif
