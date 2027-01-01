/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The source positions of a code unit, packed.
 *
 * The compiler lists where the instructions came from (struct vm_position),
 * in the order of their word offsets.  Only the place of an exception reads
 * them, and there are about as many as half the instructions, so a unit keeps
 * them in few bytes: each as its difference from the one before, in numbers of
 * 7 bits a byte, the lowest first, with the high bit set in all but the last
 * byte.  The first number of a position is twice the difference of the offset,
 * and one more when the line changes.  Then comes, without a change of line,
 * the difference of the column; with one, the difference of the line and then
 * the column itself.  A difference that may be below 0 is written as twice
 * itself, or as twice its distance below 0 less one.
 *
 * Every POSITION_RUN positions a mark has the position itself and where the
 * bytes of the ones after it begin, so that a search reads few of them.
 */

#include "vm/bytecode.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>

/* How many positions there are from one mark to the next. */
#define POSITION_RUN		32U

/* The most bytes one position takes: three numbers of 33 bits. */
#define POSITION_BYTES_MOST	15U

/* A mark: a position, and where the bytes of the positions after it begin. */
struct position_mark {
	struct vm_position position;
	uint32_t begin;
};

/* Packed positions: the marks, and after them the bytes of the others. */
struct vm_positions {
	uint32_t count;
	uint32_t mark_count;
	uint32_t byte_count;
	struct position_mark marks[];
};

static uint8_t *position_put(uint8_t *at, uint64_t number);
static const uint8_t *position_get(const uint8_t *at, uint64_t *number);
static uint64_t position_fold(uint32_t from, uint32_t to);
static uint32_t position_unfold(uint32_t from, uint64_t folded);
static const uint8_t *position_next(const uint8_t *at, struct vm_position *position);

/*
 * Packs count positions, whose offsets rise, into one allocation that the
 * caller frees; *packed is NULL for none.  ENOMEM leaves it NULL.
 */
int
vm_positions_pack(
	const struct vm_position *list,
	uint32_t count,
	struct vm_positions **packed)
{
	const struct vm_position *before;
	const struct vm_position *now;
	struct vm_positions *made;
	struct vm_positions *fitted;
	struct position_mark *mark;
	uint8_t *bytes;
	uint8_t *at;
	size_t size;
	uint32_t marks;
	uint32_t index;

	/* None. */
	*packed = NULL;
	if (count == 0U)
		return 0;

	/* Room for the most there may be; the sizes must not overflow. */
	if (count > UINT32_MAX / POSITION_BYTES_MOST)
		return ENOMEM;
	marks = (count + POSITION_RUN - 1U) / POSITION_RUN;
	size = sizeof(*made) + (size_t)marks * sizeof(made->marks[0]);
	made = malloc(size + (size_t)count * POSITION_BYTES_MOST);
	if (made == NULL)
		return ENOMEM;
	made->count = count;
	made->mark_count = marks;

	/* Each position, as itself at a mark and else after the one before. */
	bytes = (uint8_t *)(made->marks + marks);
	at = bytes;
	for (index = 0; index < count; index++) {
		now = &list[index];
		if (index % POSITION_RUN == 0U) {
			mark = &made->marks[index / POSITION_RUN];
			mark->position = *now;
			mark->begin = (uint32_t)(at - bytes);
			continue;
		}

		/* The offset, and whether the line changes. */
		before = &list[index - 1U];
		assert(now->offset > before->offset);
		if (now->line == before->line) {
			at = position_put(at, (uint64_t)(now->offset - before->offset) * 2U);
			at = position_put(at, position_fold(before->column, now->column));
			continue;
		}

		/* The line, and the column on it. */
		at = position_put(at, (uint64_t)(now->offset - before->offset) * 2U + 1U);
		at = position_put(at, position_fold(before->line, now->line));
		at = position_put(at, now->column);
	}
	made->byte_count = (uint32_t)(at - bytes);

	/* The room that is left goes back; where it cannot, it stays. */
	fitted = realloc(made, size + made->byte_count);
	if (fitted == NULL)
		fitted = made;

	/* Succeeded: the packed positions. */
	*packed = fitted;
	return 0;
}

/*
 * Reports the bytes of the allocation of packed positions; 0 for NULL.
 */
size_t
vm_positions_bytes(
	const struct vm_positions *packed)
{
	size_t bytes;

	/* None. */
	if (packed == NULL)
		return 0;

	/* The counts, the marks and the others. */
	bytes = sizeof(*packed);
	bytes += (size_t)packed->mark_count * sizeof(packed->marks[0]);
	bytes += packed->byte_count;
	return bytes;
}

/*
 * Reports a position by its number, from 0, in the order of their offsets.
 * Returns 0 when there are no more than number of them, and 1 otherwise.
 */
int
vm_positions_at(
	const struct vm_positions *packed,
	uint32_t number,
	struct vm_position *position)
{
	const struct position_mark *mark;
	const uint8_t *at;
	uint32_t step;

	/* There is none. */
	if (packed == NULL || number >= packed->count)
		return 0;

	/* From the mark before it, one after the other. */
	mark = &packed->marks[number / POSITION_RUN];
	*position = mark->position;
	at = (const uint8_t *)(packed->marks + packed->mark_count) + mark->begin;
	for (step = number % POSITION_RUN; step != 0U; step--)
		at = position_next(at, position);

	/* Succeeded: the position. */
	return 1;
}

/*
 * Finds the last position at or before a word offset.  Returns 0 when there is
 * none, and 1 with *position otherwise.
 */
int
vm_positions_find(
	const struct vm_positions *packed,
	uint32_t offset,
	struct vm_position *position)
{
	struct vm_position next;
	const uint8_t *at;
	uint32_t middle;
	uint32_t index;
	uint32_t high;
	uint32_t low;
	uint32_t end;

	/* An instruction before the first position has none. */
	if (packed == NULL || packed->marks[0].position.offset > offset)
		return 0;

	/* The last mark at or before the offset: low is always one. */
	low = 0;
	high = packed->mark_count;
	while (high - low > 1U) {
		middle = low + (high - low) / 2U;
		if (packed->marks[middle].position.offset <= offset)
			low = middle;
		else
			high = middle;
	}

	/* The positions after it, up to the next mark or the end. */
	next = packed->marks[low].position;
	*position = next;
	at = (const uint8_t *)(packed->marks + packed->mark_count) + packed->marks[low].begin;
	end = (low + 1U) * POSITION_RUN;
	if (end > packed->count)
		end = packed->count;
	for (index = low * POSITION_RUN + 1U; index < end; index++) {
		at = position_next(at, &next);
		if (next.offset > offset)
			break;
		*position = next;
	}

	/* Succeeded: the position that covers the offset. */
	return 1;
}

/* Writes a number, and reports where the next one goes. */
static uint8_t *
position_put(
	uint8_t *at,
	uint64_t number)
{
	/* All but the last byte say that another follows. */
	while (number >= 0x80U) {
		*at = (uint8_t)(number | 0x80U);
		at++;
		number >>= 7;
	}

	/* The last. */
	*at = (uint8_t)number;
	return at + 1;
}

/* Reads a number, and reports where the next one is. */
static const uint8_t *
position_get(
	const uint8_t *at,
	uint64_t *number)
{
	unsigned shift;

	/* The bytes that say another follows, and the last. */
	*number = 0;
	shift = 0;
	while ((*at & 0x80U) != 0U) {
		*number |= (uint64_t)(*at & 0x7fU) << shift;
		shift += 7U;
		at++;
	}

	/* Its bits are the highest. */
	*number |= (uint64_t)*at << shift;
	return at + 1;
}

/* Reports the difference between two numbers as one that is not below 0. */
static uint64_t
position_fold(
	uint32_t from,
	uint32_t to)
{
	/* Up, or down by at least one. */
	if (to >= from)
		return (uint64_t)(to - from) * 2U;
	return (uint64_t)(from - to) * 2U - 1U;
}

/* Reports the number that position_fold's difference leads to. */
static uint32_t
position_unfold(
	uint32_t from,
	uint64_t folded)
{
	/* Down, or up. */
	if ((folded & 1U) != 0U)
		return from - (uint32_t)((folded + 1U) / 2U);
	return from + (uint32_t)(folded / 2U);
}

/* Turns a position into the one after it, and reports where the next one's bytes are. */
static const uint8_t *
position_next(
	const uint8_t *at,
	struct vm_position *position)
{
	uint64_t number;
	int changes;

	/* The offset, and whether the line changes. */
	at = position_get(at, &number);
	changes = (number & 1U) != 0U;
	position->offset += (uint32_t)(number / 2U);

	/* The column on the same line. */
	if (!changes) {
		at = position_get(at, &number);
		position->column = position_unfold(position->column, number);
		return at;
	}

	/* The line, and the column itself. */
	at = position_get(at, &number);
	position->line = position_unfold(position->line, number);
	at = position_get(at, &number);
	position->column = (uint32_t)number;
	return at;
}
