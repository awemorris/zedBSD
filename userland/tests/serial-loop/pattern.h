/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of serial-loop: the byte pattern that is sent, the
 * comparison with what came back, the window printed around a mismatch, the
 * search for the mark a received break leaves and the time limit of a run.
 * It makes no system call; the host test builds it.
 */

#ifndef SERIAL_LOOP_PATTERN_H
#define SERIAL_LOOP_PATTERN_H

#include <stddef.h>
#include <stdint.h>

/* The bytes shown on each side of the first mismatch. */
#define PATTERN_WINDOW_BYTES	8U

/* The room a window needs: 17 bytes of 3 characters, and the end of the string. */
#define PATTERN_WINDOW_TEXT	64U

/* The bits one byte takes on the wire: the start bit, 8 data bits and the stop bit. */
#define PATTERN_BITS_PER_BYTE	10U

/*
 * The generator of the pattern.
 *
 * One instance is the state of one stream; the sender and the checker of a
 * run each start their own from the same seed and so see the same bytes.
 */
struct pattern {
	uint32_t state;
};

void pattern_start(struct pattern *pattern, uint32_t seed);
uint8_t pattern_next(struct pattern *pattern);
void pattern_fill(uint32_t seed, uint8_t *buffer, size_t length);
long pattern_compare(const uint8_t *expected, const uint8_t *actual, size_t length);
long pattern_find_break(const uint8_t *buffer, size_t length);
unsigned pattern_time_limit(size_t bytes, uint32_t baud, unsigned requested);
size_t pattern_format_window(char *text, size_t size, const uint8_t *buffer, size_t length, size_t position);

#endif
