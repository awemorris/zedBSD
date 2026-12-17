/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Time ranges (HTMLMediaElement's buffered, seekable and played).
 *
 * A set is an array of [start, end) pairs, ascending and apart from each
 * other, so every search is a binary search and adding a range replaces the
 * run of ranges it reaches with one.
 */

#include "base/base.h"
#include "base/ranges.h"

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The number of ranges an array first has room for. */
#define RANGES_MIN_CAPACITY	8U

static size_t ranges_first_end_at_least(const struct wb_ranges *ranges, double limit);
static size_t ranges_first_start_above(const struct wb_ranges *ranges, double limit);

/*
 * Prepares an empty set that owns no memory.
 */
void
wb_ranges_init(
	struct wb_ranges *ranges)
{
	ranges->items = NULL;
	ranges->count = 0U;
	ranges->capacity = 0U;
}

/*
 * Frees a set's array; the set is then as after wb_ranges_init.
 */
void
wb_ranges_release(
	struct wb_ranges *ranges)
{
	free(ranges->items);
	wb_ranges_init(ranges);
}

/*
 * Empties a set and keeps its array.
 */
void
wb_ranges_clear(
	struct wb_ranges *ranges)
{
	ranges->count = 0U;
}

/*
 * Adds a range to a set.
 *
 * The ranges the new one overlaps or comes within slack of become one with
 * it.  An error changes nothing: the room is made before any range moves.
 */
int
wb_ranges_add(
	struct wb_ranges *ranges,
	double start,
	double end,
	double slack)
{
	double low;
	double high;
	double joined_start;
	double joined_end;
	double *items;
	size_t first;
	size_t after;
	size_t capacity;
	int finite;
	int not_a_number;

	/* Refuses a start that is not finite. */
	finite = isfinite(start);
	if (finite == 0)
		return EINVAL;

	/* Refuses an end that is NaN (an end of +inf is a range that never ends). */
	not_a_number = isnan(end);
	if (not_a_number != 0)
		return EINVAL;

	/* Refuses an empty or backward range; this also refuses an end of -inf. */
	if (end <= start)
		return EINVAL;

	/* Refuses a slack that is negative or NaN. */
	not_a_number = isnan(slack);
	if (not_a_number != 0)
		return EINVAL;
	if (slack < 0.0)
		return EINVAL;

	/* Finds the run of ranges [first, after) that the new range reaches. */
	low = start - slack;
	high = end + slack;
	first = ranges_first_end_at_least(ranges, low);
	after = ranges_first_start_above(ranges, high);

	/* Joins the run into one range when it reaches any. */
	if (after > first) {
		/* Takes the widest extent of the new range and the run. */
		joined_start = start;
		if (ranges->items[2U * first] < joined_start)
			joined_start = ranges->items[2U * first];
		joined_end = end;
		if (ranges->items[2U * (after - 1U) + 1U] > joined_end)
			joined_end = ranges->items[2U * (after - 1U) + 1U];

		/* Puts the joined range where the run began. */
		ranges->items[2U * first] = joined_start;
		ranges->items[2U * first + 1U] = joined_end;

		/* Closes the gap the rest of the run leaves. */
		if (after > first + 1U) {
			memmove(&ranges->items[2U * (first + 1U)],
				&ranges->items[2U * after],
				(ranges->count - after) * 2U * sizeof(double));
			ranges->count -= after - first - 1U;
		}

		/* Succeeded: the new range was joined to the ones it reaches. */
		return 0;
	}

	/* Refuses a range that would make more ranges than are kept. */
	if (ranges->count >= WB_RANGES_MAX)
		return ENOBUFS;

	/* Makes room for one more range, doubling the array when it is full. */
	if (ranges->count == ranges->capacity) {
		capacity = ranges->capacity * 2U;
		if (capacity < RANGES_MIN_CAPACITY)
			capacity = RANGES_MIN_CAPACITY;
		if (capacity > WB_RANGES_MAX)
			capacity = WB_RANGES_MAX;
		items = realloc(ranges->items, capacity * 2U * sizeof(double));
		if (items == NULL)
			return ENOMEM;
		ranges->items = items;
		ranges->capacity = capacity;
	}

	/* Opens a place at the index the range sorts to. */
	memmove(&ranges->items[2U * (first + 1U)],
		&ranges->items[2U * first],
		(ranges->count - first) * 2U * sizeof(double));

	/* Stores the range there. */
	ranges->items[2U * first] = start;
	ranges->items[2U * first + 1U] = end;
	ranges->count++;

	/* Succeeded: the range stands alone. */
	return 0;
}

/*
 * Writes the intersection of two sets.
 *
 * out is emptied first and gets the pieces both sets hold, in order.  On an
 * error out holds the pieces made so far and the caller drops it.
 */
int
wb_ranges_intersect(
	const struct wb_ranges *a,
	const struct wb_ranges *b,
	struct wb_ranges *out)
{
	double start;
	double end;
	double a_end;
	double b_end;
	size_t i;
	size_t j;
	int error;

	/* Empties the result. */
	wb_ranges_clear(out);

	/* Walks both sets with a finger each, always moving past the range that ends first. */
	i = 0U;
	j = 0U;
	while (i < a->count && j < b->count) {
		/* Takes the part the two current ranges share. */
		start = a->items[2U * i];
		if (b->items[2U * j] > start)
			start = b->items[2U * j];
		a_end = a->items[2U * i + 1U];
		b_end = b->items[2U * j + 1U];
		end = a_end;
		if (b_end < end)
			end = b_end;

		/* Adds the shared part when there is one. */
		if (start < end) {
			error = wb_ranges_add(out, start, end, 0.0);
			if (error != 0)
				return error;
		}

		/* Moves past the range that ends first, or past both when they end together. */
		if (a_end < b_end) {
			i++;
		} else if (b_end < a_end) {
			j++;
		} else {
			i++;
			j++;
		}
	}

	/* Succeeded: out holds the intersection. */
	return 0;
}

/*
 * Copies a set into another.
 *
 * On ENOMEM the destination is as it was.
 */
int
wb_ranges_copy(
	const struct wb_ranges *from,
	struct wb_ranges *to)
{
	double *items;
	size_t capacity;

	/* A set copied onto itself is already the copy. */
	if (from == to)
		return 0;

	/* Grows the destination when it has not room for the ranges. */
	if (from->count > to->capacity) {
		capacity = from->count;
		if (capacity < RANGES_MIN_CAPACITY)
			capacity = RANGES_MIN_CAPACITY;
		items = malloc(capacity * 2U * sizeof(double));
		if (items == NULL)
			return ENOMEM;

		/* Replaces the destination's array with the larger one. */
		free(to->items);
		to->items = items;
		to->capacity = capacity;
	}

	/* Copies the pairs. */
	if (from->count > 0U)
		memcpy(to->items, from->items, from->count * 2U * sizeof(double));
	to->count = from->count;

	/* Succeeded: the destination holds the same ranges. */
	return 0;
}

/*
 * Finds the range holding a time.
 *
 * A range holds its start and not its end.  A time that is NaN is in none.
 */
int
wb_ranges_find(
	const struct wb_ranges *ranges,
	double time,
	size_t *index)
{
	size_t candidate;
	size_t low;
	size_t high;
	size_t middle;
	int not_a_number;

	/* No range holds a time that is not a number. */
	not_a_number = isnan(time);
	if (not_a_number != 0)
		return 0;

	/* Finds the first range that ends after the time. */
	low = 0U;
	high = ranges->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (ranges->items[2U * middle + 1U] > time)
			high = middle;
		else
			low = middle + 1U;
	}
	candidate = low;

	/* No range ends after the time. */
	if (candidate >= ranges->count)
		return 0;

	/* That range holds the time only if it has begun. */
	if (ranges->items[2U * candidate] > time)
		return 0;

	/* Reports the range. */
	if (index != NULL)
		*index = candidate;

	/* Succeeded: a range holds the time. */
	return 1;
}

/*
 * Finds the first range whose end is at least a limit; the count when none is.
 */
static size_t
ranges_first_end_at_least(
	const struct wb_ranges *ranges,
	double limit)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Searches the ends, which ascend. */
	low = 0U;
	high = ranges->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (ranges->items[2U * middle + 1U] >= limit)
			high = middle;
		else
			low = middle + 1U;
	}

	/* Reports the index found. */
	return low;
}

/*
 * Finds the first range whose start is above a limit; the count when none is.
 */
static size_t
ranges_first_start_above(
	const struct wb_ranges *ranges,
	double limit)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Searches the starts, which ascend. */
	low = 0U;
	high = ranges->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (ranges->items[2U * middle] > limit)
			high = middle;
		else
			low = middle + 1U;
	}

	/* Reports the index found. */
	return low;
}
