/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Time ranges (HTMLMediaElement's buffered, seekable and played).
 *
 * Not written yet beyond the set's life: adding and the operations over
 * two sets answer ENOSYS, finding finds nothing.
 */

#include "base/base.h"
#include "base/ranges.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>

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
 * Not written yet: nothing changes.
 */
int
wb_ranges_add(
	struct wb_ranges *ranges,
	double start,
	double end,
	double slack)
{
	UNUSED_PARAMETER(ranges);
	UNUSED_PARAMETER(start);
	UNUSED_PARAMETER(end);
	UNUSED_PARAMETER(slack);
	return ENOSYS;
}

/*
 * Writes the intersection of two sets.
 *
 * Not written yet: out is left as it was.
 */
int
wb_ranges_intersect(
	const struct wb_ranges *a,
	const struct wb_ranges *b,
	struct wb_ranges *out)
{
	UNUSED_PARAMETER(a);
	UNUSED_PARAMETER(b);
	UNUSED_PARAMETER(out);
	return ENOSYS;
}

/*
 * Copies a set into another.
 *
 * Not written yet: to is left as it was.
 */
int
wb_ranges_copy(
	const struct wb_ranges *from,
	struct wb_ranges *to)
{
	UNUSED_PARAMETER(from);
	UNUSED_PARAMETER(to);
	return ENOSYS;
}

/*
 * Finds the range holding a time.
 *
 * Not written yet: no range is found.
 */
int
wb_ranges_find(
	const struct wb_ranges *ranges,
	double time,
	size_t *index)
{
	UNUSED_PARAMETER(ranges);
	UNUSED_PARAMETER(time);
	UNUSED_PARAMETER(index);
	return 0;
}
