/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Time ranges (seconds): disjoint, ascending, each [start, end) with
 * start < end; HTMLMediaElement's buffered, seekable and played and a
 * SourceBuffer's buffered.  One owner, one thread.
 */

#ifndef KEILAND_BROWSER_BASE_RANGES_H
#define KEILAND_BROWSER_BASE_RANGES_H

#include <stddef.h>

#define WB_RANGES_MAX	4096U	/* the most ranges kept */

/*
 * A set of time ranges, owned by one caller.
 *
 * The array grows as ranges are added and is freed by wb_ranges_release;
 * wb_ranges_clear empties the set and keeps the array for reuse.
 */
struct wb_ranges {
	double *items;		/* 2 * count values: start0, end0, start1, end1, ...; NULL while count and capacity are 0 */
	size_t count;
	size_t capacity;	/* ranges the array has room for */
};

void wb_ranges_init(struct wb_ranges *ranges);
void wb_ranges_release(struct wb_ranges *ranges);	/* frees; the ranges are then as after init */
void wb_ranges_clear(struct wb_ranges *ranges);		/* count 0, the array kept */
/*
 * Adds [start, end) and joins every range it overlaps or comes within
 * slack (>= 0) of.  Returns 0; EINVAL for start or end not finite (end
 * may be +inf), end <= start or slack < 0 or NaN; ENOMEM; ENOBUFS when it
 * would make more than WB_RANGES_MAX ranges.  On an error nothing changes.
 */
int wb_ranges_add(struct wb_ranges *ranges, double start, double end, double slack);
/* Writes the intersection of a and b into out (cleared first; out is neither a nor b).  0 or ENOMEM. */
int wb_ranges_intersect(const struct wb_ranges *a, const struct wb_ranges *b, struct wb_ranges *out);
int wb_ranges_copy(const struct wb_ranges *from, struct wb_ranges *to);	/* 0 or ENOMEM */
/* Finds the range with start <= time < end: 1 with *index, or 0. */
int wb_ranges_find(const struct wb_ranges *ranges, double time, size_t *index);

#endif
