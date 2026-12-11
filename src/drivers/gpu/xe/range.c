/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The used ranges of an address space (see memory.h).
 *
 * The ranges are kept in an array sorted by their first byte, with no two
 * overlapping, so a hole is whatever lies between two neighbours.  The
 * array is small and the GGTT changes rarely, so a linear walk is enough.
 */

#include "memory.h"

#include <uapi/errno.h>

static unsigned xe_range_insert_index(const struct xe_range_set *set, uint64_t first);
static int xe_range_insert(struct xe_range_set *set, unsigned index, uint64_t first, uint64_t end, enum xe_range_kind kind);

/*
 * Starts a range set over [first, end) with nothing used.
 */
void
drv_xe_range_set_init(
	struct xe_range_set *set,
	uint64_t first,
	uint64_t end)
{
	/* The space and its emptiness. */
	set->first = first;
	set->end = end;
	set->count = 0U;
}

/*
 * Records a range at a given place.
 */
int
drv_xe_range_reserve(
	struct xe_range_set *set,
	uint64_t first,
	uint64_t bytes,
	enum xe_range_kind kind)
{
	uint64_t end;
	unsigned index;
	int error;

	/* An empty range, one that wraps, and one outside the space are refused. */
	end = first + bytes;
	if (bytes == 0U || end < first)
		return EINVAL;
	if (first < set->first || end > set->end)
		return EINVAL;

	/* The range goes before the first recorded range that starts after it. */
	index = xe_range_insert_index(set, first);

	/* It must end before that neighbour starts. */
	if (index < set->count && set->ranges[index].first < end)
		return EEXIST;

	/* And start after the neighbour below it ends. */
	if (index > 0U && set->ranges[index - 1U].end > first)
		return EEXIST;

	/* Records the range in its place; a full set refuses it. */
	error = xe_range_insert(set, index, first, end, kind);
	if (error != 0)
		return error;

	/* Succeeded: the range is recorded. */
	return 0;
}

/*
 * Finds and records the lowest free range of the size and alignment.
 */
int
drv_xe_range_allocate(
	struct xe_range_set *set,
	uint64_t bytes,
	uint64_t alignment,
	enum xe_range_kind kind,
	uint64_t *first)
{
	uint64_t hole_first;
	uint64_t hole_end;
	uint64_t candidate;
	unsigned index;
	int error;

	/* An empty range and an alignment that is not a power of two are refused. */
	if (bytes == 0U || alignment == 0U)
		return EINVAL;
	if ((alignment & (alignment - 1U)) != 0U)
		return EINVAL;

	/* Tries each hole from the bottom: the one below each range, then the one above the last. */
	hole_first = set->first;
	for (index = 0U; index <= set->count; index++) {
		/* The hole ends where the next range starts, or at the end of the space. */
		hole_end = set->end;
		if (index < set->count)
			hole_end = set->ranges[index].first;

		/* The candidate is the hole's first aligned byte. */
		candidate = (hole_first + alignment - 1U) & ~(alignment - 1U);

		/* A candidate that fits the hole is taken. */
		if (candidate >= hole_first &&
		    candidate < hole_end &&
		    hole_end - candidate >= bytes) {
			/* Records the range; a full set refuses it. */
			error = xe_range_insert(set, index, candidate, candidate + bytes, kind);
			if (error != 0)
				return error;

			/* Succeeded: the range starts at the candidate. */
			*first = candidate;
			return 0;
		}

		/* The next hole starts where this range ends. */
		if (index < set->count)
			hole_first = set->ranges[index].end;
	}

	/* No hole is large enough. */
	return ENOSPC;
}

/*
 * Forgets the range that starts at first.
 */
int
drv_xe_range_release(
	struct xe_range_set *set,
	uint64_t first)
{
	unsigned index;

	/* Finds the range that starts at first. */
	for (index = 0U; index < set->count; index++) {
		if (set->ranges[index].first == first)
			break;
	}

	/* No range starts there. */
	if (index == set->count)
		return ENOENT;

	/* Closes the gap the range leaves. */
	for (; index + 1U < set->count; index++)
		set->ranges[index] = set->ranges[index + 1U];
	set->count--;

	/* Succeeded: the range is a hole again. */
	return 0;
}

/*
 * Reports the first hole at or after from.
 */
int
drv_xe_range_next_hole(
	const struct xe_range_set *set,
	uint64_t from,
	uint64_t *first,
	uint64_t *end)
{
	uint64_t hole_first;
	uint64_t hole_end;
	unsigned index;

	/* A start below the space starts at its bottom. */
	if (from < set->first)
		from = set->first;

	/* Walks the holes from the bottom and stops at the first that ends after from. */
	hole_first = set->first;
	for (index = 0U; index <= set->count; index++) {
		/* The hole ends where the next range starts, or at the end of the space. */
		hole_end = set->end;
		if (index < set->count)
			hole_end = set->ranges[index].first;

		/* A hole that reaches past from is reported from whichever is later. */
		if (hole_end > hole_first && hole_end > from) {
			*first = hole_first;
			if (from > hole_first)
				*first = from;
			*end = hole_end;
			return 0;
		}

		/* The next hole starts where this range ends. */
		if (index < set->count)
			hole_first = set->ranges[index].end;
	}

	/* Nothing is free at or after from. */
	return ENOENT;
}

/* Reports where a range starting at first goes: before the first recorded range that starts after it. */
static unsigned
xe_range_insert_index(
	const struct xe_range_set *set,
	uint64_t first)
{
	unsigned index;

	/* Skips the ranges that start at or before first. */
	for (index = 0U; index < set->count; index++) {
		if (set->ranges[index].first > first)
			break;
	}

	/* The place after them. */
	return index;
}

/* Records a range at a place of the sorted array, moving the later ones up. */
static int
xe_range_insert(
	struct xe_range_set *set,
	unsigned index,
	uint64_t first,
	uint64_t end,
	enum xe_range_kind kind)
{
	unsigned move;

	/* A full set records nothing more. */
	if (set->count == XE_RANGE_SET_MAX)
		return ENOSPC;

	/* Moves the later ranges up by one, from the top down. */
	for (move = set->count; move > index; move--)
		set->ranges[move] = set->ranges[move - 1U];

	/* Fills the place. */
	set->ranges[index].first = first;
	set->ranges[index].end = end;
	set->ranges[index].kind = kind;
	set->count++;

	/* Succeeded: the range is recorded. */
	return 0;
}
