/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of serial-loop; see pattern.h.
 */

#include "pattern.h"

/* The state the generator starts from when the seed is 0, which the generator could never leave. */
#define PATTERN_ZERO_SEED	1U

/*
 * What a received break looks like when INPCK and PARMRK are set and
 * IGNBRK and BRKINT are not: a 0377 byte and two 0 bytes.
 */
#define PATTERN_BREAK_LENGTH	3U

/* The digits of the hexadecimal text of a byte. */
static const char pattern_hex_digits[] = "0123456789abcdef";

/*
 * Starts a stream of the pattern.
 *
 * The seed is the line's speed, so that a byte that arrives from a run at
 * another speed does not look right.  A seed of 0 is replaced.
 */
void
pattern_start(
	struct pattern *pattern,
	uint32_t seed)
{
	/* Takes the seed as the state, keeping the state away from the one value the generator cannot leave. */
	pattern->state = seed;
	if (seed == 0U)
		pattern->state = PATTERN_ZERO_SEED;
}

/*
 * Produces the next byte of the stream.
 *
 * Procedure referenced: Marsaglia, "Xorshift RNGs" (Journal of Statistical
 * Software 8(14), 2003), the 32-bit generator with the shifts 13, 17 and
 * 5.  The byte is the low 8 bits of the new state.
 */
uint8_t
pattern_next(
	struct pattern *pattern)
{
	uint32_t state;

	/* Moves the state one step. */
	state = pattern->state;
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	pattern->state = state;

	/* Succeeded: the low byte of the new state. */
	return (uint8_t)(state & 0xffU);
}

/*
 * Fills a buffer with the pattern of a seed.
 */
void
pattern_fill(
	uint32_t seed,
	uint8_t *buffer,
	size_t length)
{
	struct pattern pattern;
	size_t index;

	/* Walks the buffer, taking the stream's bytes in order. */
	pattern_start(&pattern, seed);
	for (index = 0; index < length; index++)
		buffer[index] = pattern_next(&pattern);
}

/*
 * Compares what came back with what was sent.
 *
 * Reports -1 when the first length bytes are the same, otherwise the
 * position of the first byte that differs.
 */
long
pattern_compare(
	const uint8_t *expected,
	const uint8_t *actual,
	size_t length)
{
	size_t index;

	/* Looks for the first position where the two differ. */
	for (index = 0; index < length; index++) {
		if (expected[index] != actual[index])
			return (long)index;
	}

	/* Succeeded: no difference in the whole length. */
	return -1L;
}

/*
 * Finds the mark of a received break.
 *
 * Reports the position of the first 0377 0 0 in the buffer, or -1 when
 * there is none.
 */
long
pattern_find_break(
	const uint8_t *buffer,
	size_t length)
{
	size_t index;

	/* A buffer shorter than the mark cannot hold it. */
	if (length < PATTERN_BREAK_LENGTH)
		return -1L;

	/* Looks at every position where the whole mark would still fit. */
	for (index = 0; index + PATTERN_BREAK_LENGTH <= length; index++) {
		if (buffer[index] != 0xffU)
			continue;
		if (buffer[index + 1] != 0U)
			continue;
		if (buffer[index + 2] != 0U)
			continue;

		return (long)index;
	}

	/* Succeeded: the buffer holds no mark. */
	return -1L;
}

/*
 * Works out how many seconds a run may take.
 *
 * The line needs ceil(bytes * 10 / baud) seconds to carry the bytes one way.
 * A limit the caller asked for that is not longer than that could never
 * be met, so it becomes twice the need; a limit that is longer is kept.
 */
unsigned
pattern_time_limit(
	size_t bytes,
	uint32_t baud,
	unsigned requested)
{
	uint64_t bits;
	uint64_t needed;

	/* A line of no speed has no need to compare against. */
	if (baud == 0U)
		return requested;

	/* Counts the seconds the bytes take on the wire, rounded up. */
	bits = (uint64_t)bytes * PATTERN_BITS_PER_BYTE;
	needed = (bits + baud - 1U) / baud;

	/* Keeps a limit that leaves room beyond the need. */
	if ((uint64_t)requested > needed)
		return requested;

	/* Succeeded: twice the need. */
	return (unsigned)(needed * 2U);
}

/*
 * Writes the bytes around a position as text.
 *
 * The text holds up to 8 bytes before the position, the byte at the
 * position in square brackets and up to 8 after it, each as two hexadecimal
 * digits and separated by a space.  Nothing is written for a position
 * outside the buffer.  Reports the length of the text, not counting the
 * end of the string.
 */
size_t
pattern_format_window(
	char *text,
	size_t size,
	const uint8_t *buffer,
	size_t length,
	size_t position)
{
	size_t first;
	size_t last;
	size_t index;
	size_t used;
	uint8_t byte;

	/* A buffer with no room for even the end of the string takes nothing. */
	if (size == 0U)
		return 0U;

	/* Starts with an empty text. */
	text[0] = '\0';
	used = 0U;

	/* A position outside the buffer has no window. */
	if (position >= length)
		return 0U;

	/* Finds the first and the last byte of the window. */
	first = 0U;
	if (position > PATTERN_WINDOW_BYTES)
		first = position - PATTERN_WINDOW_BYTES;
	last = position + PATTERN_WINDOW_BYTES;
	if (last >= length)
		last = length - 1U;

	/* Writes each byte, marking the one at the position. */
	for (index = first; index <= last; index++) {
		byte = buffer[index];

		/* Stops when the text could not take the byte whole: a space, a bracket, 2 digits, a bracket and the end of the string. */
		if (used + 6U > size)
			break;

		if (index != first) {
			text[used] = ' ';
			used++;
		}
		if (index == position) {
			text[used] = '[';
			used++;
		}
		text[used] = pattern_hex_digits[(byte >> 4) & 0xfU];
		used++;
		text[used] = pattern_hex_digits[byte & 0xfU];
		used++;
		if (index == position) {
			text[used] = ']';
			used++;
		}
		text[used] = '\0';
	}

	/* Succeeded: the length of the text. */
	return used;
}
