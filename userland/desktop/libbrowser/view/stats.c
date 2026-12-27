/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The helpers of a view's diagnostic counters (view/stats.h): the marks of
 * a navigation, the display list's look for the first text and image in
 * the viewport, and the histogram of the time from an input to the frame
 * that shows it.  Every counter is changed with atomic operations, so the
 * view's threads write them and any thread reads them without a lock.
 */

#include "view/stats.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <string.h>

#if defined(__clang__) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes the counters under a lock.  Clang notes that such an operation
 * is slower than a lock-free one, which that target accepts for a
 * diagnostic.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/* The histogram's first bucket of the 10 ms steps, and the milliseconds from which they begin. */
#define STATS_TENS_FIRST	100U
#define STATS_TENS_FROM_MS	100U

/* The histogram's first bucket of the 100 ms steps, and the milliseconds from which they begin. */
#define STATS_HUNDREDS_FIRST	190U
#define STATS_HUNDREDS_FROM_MS	1000U

/* The histogram's last bucket, which takes ten seconds and more, and the milliseconds from which it begins. */
#define STATS_LAST_BUCKET	280U
#define STATS_LAST_FROM_MS	10000U

static int view_stats_in_viewport(const struct paint_item *item, int64_t top, int64_t bottom);

/*
 * Starts a view's counters: every mark not reached, the clock of its making
 * stamped, the rest zero.
 */
void
view_stats_init(
	struct view_stats *stats)
{
	size_t mark;

	/* Everything starts at zero. */
	memset(stats, 0, sizeof(*stats));

	/* No mark is reached before the first navigation. */
	for (mark = 0; mark < (size_t)VIEW_MARKS; mark++)
		stats->marks[mark] = -1;

	/* The view's age is counted from now. */
	stats->created_us = wb_stats_now_us();
}

/*
 * Starts a navigation: its start is now, no mark is reached, and it is
 * counted.
 */
void
view_stats_navigation(
	struct view_stats *stats)
{
	int64_t now;
	size_t mark;

	/* The start, which the marks of this navigation are counted from. */
	now = wb_stats_now_us();
	wb_gc_mark("load-start");
	portable_atomic_store(&stats->nav_start_us, now, PORTABLE_RELAXED);

	/* The marks of the navigation before are no longer reached. */
	for (mark = 0; mark < (size_t)VIEW_MARKS; mark++)
		portable_atomic_store(&stats->marks[mark], -1, PORTABLE_RELAXED);

	/* A reader that sees the new count sees the marks cleared. */
	portable_atomic_fetch_add(&stats->nav_count, 1, PORTABLE_RELEASE);
}

/*
 * Records a mark at a time, the first time it is reached in the navigation.
 */
void
view_stats_mark(
	struct view_stats *stats,
	enum view_mark mark,
	int64_t at_us)
{
	int64_t start;
	int64_t expected;

	/* A mark out of range is ignored. */
	if ((unsigned)mark >= (unsigned)VIEW_MARKS)
		return;

	/* A time before the navigation began is a leftover of the one before. */
	start = portable_atomic_load(&stats->nav_start_us, PORTABLE_RELAXED);
	if (at_us < start)
		return;

	/* Only the first time counts: the mark stays when it is already reached. */
	expected = -1;
	portable_atomic_compare_exchange(&stats->marks[mark], &expected, at_us - start, 0, PORTABLE_RELAXED, PORTABLE_RELAXED);
}

/*
 * Notes a display list that is committed or drawn: the navigation's first
 * frame, and the first frame whose viewport has text and an image.
 */
void
view_stats_note_list(
	struct view_stats *stats,
	const struct paint_list *list,
	layout_unit scroll_y,
	unsigned height)
{
	const struct paint_item *item;
	const struct paint_span *run;
	int64_t now;
	int64_t top;
	int64_t bottom;
	size_t index;
	size_t span;
	int text_reached;
	int contentful_reached;
	int has_text;
	int has_image;
	int inside;

	/* No list is no frame. */
	if (list == NULL)
		return;

	/* The first frame of the navigation. */
	now = wb_stats_now_us();
	view_stats_mark(stats, VIEW_MARK_COMMIT_FIRST, now);

	/* Both content marks reached: there is nothing more to look for. */
	text_reached = portable_atomic_load(&stats->marks[VIEW_MARK_COMMIT_TEXT], PORTABLE_RELAXED) >= 0;
	contentful_reached = portable_atomic_load(&stats->marks[VIEW_MARK_COMMIT_CONTENTFUL], PORTABLE_RELAXED) >= 0;
	if (text_reached && contentful_reached)
		return;

	/* The viewport, in the list's units. */
	top = (int64_t)scroll_y;
	bottom = top + (int64_t)height * (int64_t)LAYOUT_UNIT;

	/* Looks for a text with glyphs and an image with pixels that the viewport shows (a frame's own list is not looked into). */
	has_text = 0;
	has_image = 0;
	span = 0;
	for (index = 0; index < list->items.count; index++) {
		/* A run of items that draws only above or below the viewport has neither in it. */
		while (span < list->span_count && list->spans[span].end <= index)
			span++;
		if (span < list->span_count && list->spans[span].first == index) {
			run = &list->spans[span];
			if (run->reach && (run->bottom <= top || run->top >= bottom)) {
				index = run->end - 1U;
				continue;
			}
		}
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_TEXT && item->glyph_count > 0) {
			inside = view_stats_in_viewport(item, top, bottom);
			if (inside)
				has_text = 1;
		}
		if ((item->kind == PAINT_IMAGE && item->image != NULL && (img_bitmap_drawn(item->image) || item->image->layer != 0)) || item->kind == PAINT_VIDEO) {
			inside = view_stats_in_viewport(item, top, bottom);
			if (inside)
				has_image = 1;
		}

		/* Both found: the rest of the list cannot add to the marks. */
		if (has_text && has_image)
			break;
	}

	/* The text alone makes the text mark; text and image together make the contentful one. */
	if (has_text)
		view_stats_mark(stats, VIEW_MARK_COMMIT_TEXT, now);
	if (has_text && has_image)
		view_stats_mark(stats, VIEW_MARK_COMMIT_CONTENTFUL, now);
}

/*
 * Records the time an input waited for the frame that shows it.
 */
void
view_stats_input_presented(
	struct view_stats *stats,
	int64_t waited_us)
{
	size_t bucket;

	/* A clock that went back is no wait. */
	if (waited_us < 0)
		waited_us = 0;

	/* The sample, counted in its bucket and against the longest. */
	bucket = view_stats_bucket(waited_us);
	portable_atomic_fetch_add(&stats->input_present_buckets[bucket], 1U, PORTABLE_RELAXED);
	view_stats_raise(&stats->input_present_max_us, waited_us);

	/* The count comes last, so a reader that sees a sample counted finds its bucket. */
	portable_atomic_fetch_add(&stats->input_present_count, 1, PORTABLE_RELEASE);
}

/*
 * Records the time a placed scroll waited for the present that shows it.
 */
void
view_stats_place_presented(
	struct view_stats *stats,
	int64_t waited_us)
{
	size_t bucket;

	/* A clock that went back is no wait. */
	if (waited_us < 0)
		waited_us = 0;

	/* The sample, counted in its bucket and against the longest. */
	bucket = view_stats_bucket(waited_us);
	portable_atomic_fetch_add(&stats->place_present_buckets[bucket], 1U, PORTABLE_RELAXED);
	view_stats_raise(&stats->place_present_max_us, waited_us);

	/* The count comes last, so a reader that sees a sample counted finds its bucket. */
	portable_atomic_fetch_add(&stats->place_present_count, 1, PORTABLE_RELEASE);
}

/*
 * Finds the histogram's bucket of a wait: 1 ms steps below 100 ms, 10 ms
 * steps below a second, 100 ms steps below ten seconds, and one beyond.
 */
size_t
view_stats_bucket(
	int64_t waited_us)
{
	int64_t milliseconds;
	size_t bucket;

	/* Whole milliseconds, a wait below zero counted as none. */
	if (waited_us < 0)
		waited_us = 0;
	milliseconds = waited_us / 1000;

	/* The bucket of the range the wait falls in. */
	if (milliseconds < (int64_t)STATS_TENS_FROM_MS) {
		bucket = (size_t)milliseconds;
	} else if (milliseconds < (int64_t)STATS_HUNDREDS_FROM_MS) {
		bucket = STATS_TENS_FIRST + (size_t)((milliseconds - (int64_t)STATS_TENS_FROM_MS) / 10);
	} else if (milliseconds < (int64_t)STATS_LAST_FROM_MS) {
		bucket = STATS_HUNDREDS_FIRST + (size_t)((milliseconds - (int64_t)STATS_HUNDREDS_FROM_MS) / 100);
	} else {
		bucket = STATS_LAST_BUCKET;
	}

	/* Succeeded: the bucket. */
	return bucket;
}

/*
 * Reports the 95th percentile of the waits as the upper edge of the bucket
 * that holds it (microseconds), the longest wait for the last bucket, or -1
 * when there is no sample.
 */
static int64_t
stats_p95_us(
	const uint32_t *buckets,
	const int64_t *count,
	const int64_t *longest)
{
	int64_t samples;
	int64_t target;
	int64_t seen;
	int64_t edge_ms;
	size_t bucket;

	/* No sample has no percentile. */
	samples = portable_atomic_load(count, PORTABLE_ACQUIRE);
	if (samples <= 0)
		return -1;

	/* The sample the percentile is: the 95th percent of the samples, rounded up. */
	target = (95 * samples + 99) / 100;

	/* Counts the buckets from the shortest wait until the target is reached. */
	seen = 0;
	for (bucket = 0; bucket <= (size_t)STATS_LAST_BUCKET; bucket++) {
		seen += (int64_t)portable_atomic_load(&buckets[bucket], PORTABLE_RELAXED);
		if (seen >= target)
			break;
	}

	/* Samples are still being counted: the longest bucket holds the rest. */
	if (bucket > (size_t)STATS_LAST_BUCKET)
		bucket = STATS_LAST_BUCKET;

	/* The last bucket has no upper edge; the longest wait stands for it. */
	if (bucket == (size_t)STATS_LAST_BUCKET)
		return portable_atomic_load(longest, PORTABLE_RELAXED);

	/* The bucket's upper edge, by the step of its range. */
	if (bucket < (size_t)STATS_TENS_FIRST) {
		edge_ms = (int64_t)bucket + 1;
	} else if (bucket < (size_t)STATS_HUNDREDS_FIRST) {
		edge_ms = (int64_t)STATS_TENS_FROM_MS + ((int64_t)bucket - (int64_t)STATS_TENS_FIRST + 1) * 10;
	} else {
		edge_ms = (int64_t)STATS_HUNDREDS_FROM_MS + ((int64_t)bucket - (int64_t)STATS_HUNDREDS_FIRST + 1) * 100;
	}

	/* Succeeded: the edge in microseconds. */
	return edge_ms * 1000;
}

/* Reports the 95th percentile of the inputs' waits for their frames (see stats_p95_us). */
int64_t
view_stats_p95_us(
	const struct view_stats *stats)
{
	return stats_p95_us(stats->input_present_buckets, &stats->input_present_count, &stats->input_present_max_us);
}

/* Reports the 95th percentile of the placed scrolls' waits for their presents (see stats_p95_us). */
int64_t
view_stats_place_p95_us(
	const struct view_stats *stats)
{
	return stats_p95_us(stats->place_present_buckets, &stats->place_present_count, &stats->place_present_max_us);
}

/*
 * Raises a field to a value when the value is larger (a longest time).
 */
void
view_stats_raise(
	int64_t *slot,
	int64_t value)
{
	int64_t old_value;
	int swapped;

	/* Retries until the field holds a value at least as large, or this thread's swap won. */
	old_value = portable_atomic_load(slot, PORTABLE_RELAXED);
	while (old_value < value) {
		swapped = portable_atomic_compare_exchange(slot, &old_value, value, 1, PORTABLE_RELAXED, PORTABLE_RELAXED);
		if (swapped)
			break;
	}
}

/*
 * Tells whether an item's vertical extent meets the viewport: a text item
 * stands on its baseline (its glyphs rise by the font's size above it), an
 * image item hangs from its top.
 */
static int
view_stats_in_viewport(
	const struct paint_item *item,
	int64_t top,
	int64_t bottom)
{
	int64_t item_top;
	int64_t item_bottom;

	/* The extent the item covers, in the list's units. */
	item_top = (int64_t)item->y;
	item_bottom = (int64_t)item->y + (int64_t)item->height;
	if (item->kind == PAINT_TEXT && !item->vertical) {
		item_top = (int64_t)item->y - (int64_t)(item->font.size * (float)LAYOUT_UNIT);
		item_bottom = (int64_t)item->y;
	}

	/* An item that ends before the viewport or begins after it is not shown. */
	if (item_bottom <= top)
		return 0;
	if (item_top >= bottom)
		return 0;

	/* Succeeded: the item meets the viewport. */
	return 1;
}
