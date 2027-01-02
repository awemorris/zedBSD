/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A view's diagnostic counters (view/view.c and view/front.c read and write
 * them, nobody else): the marks of the page's navigation, the time from an
 * input to the frame that shows it, the tasks of the script thread and the
 * scripts that ran longest.  browser_view_stats reports them with the
 * process's (base/stats.h).
 */

#ifndef KEILAND_BROWSER_VIEW_STATS_H
#define KEILAND_BROWSER_VIEW_STATS_H

#include <browser/browser.h>

#include "paint/paint.h"

#include <stddef.h>
#include <stdint.h>

/* The marks of a navigation (mark.<name>.us), in the order they are reported. */
enum view_mark {
	VIEW_MARK_FIRST_BYTE,
	VIEW_MARK_PARSE_END,
	VIEW_MARK_DCL,
	VIEW_MARK_LOAD,
	VIEW_MARK_COMMIT_FIRST,
	VIEW_MARK_COMMIT_TEXT,
	VIEW_MARK_COMMIT_CONTENTFUL,
	VIEW_MARK_PRESENT_FIRST,
	VIEW_MARKS
};

/* The buckets of the input-to-present histogram: 1 ms up to 99 ms, 10 ms up to 990 ms, 100 ms up to 9,900 ms, and one beyond. */
#define VIEW_STATS_BUCKETS	281

/* The most scripts kept by their first run's time. */
#define VIEW_STATS_SCRIPTS	BROWSER_STATS_SCRIPTS

/*
 * A view's diagnostic counters (browser_view_stats): written by the view's
 * threads with atomic operations and read by any thread without a lock.
 * Times are microseconds of wb_stats_now_us; a mark is the time since its
 * navigation's start, -1 when not reached.
 */
struct view_stats {
	int64_t created_us;
	int64_t nav_count;
	int64_t nav_start_us;
	int64_t marks[VIEW_MARKS];
	int64_t input_count;
	int64_t input_unpainted;
	int64_t input_present_count;
	int64_t input_present_max_us;
	uint32_t input_present_buckets[VIEW_STATS_BUCKETS];
	/* The same for a placed scroll: from the latest placement by the program a drawn frame shows to the present that shows it. */
	int64_t place_present_count;
	int64_t place_present_max_us;
	uint32_t place_present_buckets[VIEW_STATS_BUCKETS];
	int64_t input_effect_count;
	int64_t input_effect_last_us;
	int64_t task_count;
	int64_t task_max_us;
	int64_t task_long;
	int64_t mailbox_wait_us;
	int64_t mailbox_wait_max_us;
	int64_t update_count;
	int64_t update_us;
	int64_t update_max_us;
	int64_t commit_count;
	/* The drawings at a scroll the program placed before the view's thread ran it, the ones the frame's list refused (paint_list.pin_flags), and the flags of the last one refused. */
	int64_t scroll_async;
	int64_t scroll_async_refused;
	int64_t scroll_async_flags;
	/* The drawings of a list whose rolled scroller the drawing may move, the ones of a list whose it may not (paint_list.roll_flags), and the flags of the last of those. */
	int64_t scroll_inner_ready;
	int64_t scroll_inner_refused;
	int64_t scroll_inner_flags;
	/* The drawings that moved the rolled scroller ahead of the page, and the ones at a place its list does not hold the content for. */
	int64_t scroll_inner;
	int64_t scroll_inner_edge;
	/* When the gauges of the process (the style cache, the boxes, the list) were last set, and the page they were set for. */
	int64_t gauge_us;
	/* The scripts (url, time), under the script lock of view.c (written on the script thread, copied by browser_view_stats). */
	struct browser_stat_script scripts[VIEW_STATS_SCRIPTS];
	unsigned script_count;
};

/* The helpers (view/stats.c), each callable from any thread: a field they change is changed atomically. */
void view_stats_init(struct view_stats *stats);
void view_stats_navigation(struct view_stats *stats);
void view_stats_mark(struct view_stats *stats, enum view_mark mark, int64_t at_us);
void view_stats_note_list(struct view_stats *stats, const struct paint_list *list, layout_unit scroll_y, unsigned height);
void view_stats_input_presented(struct view_stats *stats, int64_t waited_us);
void view_stats_place_presented(struct view_stats *stats, int64_t waited_us);
size_t view_stats_bucket(int64_t waited_us);
int64_t view_stats_p95_us(const struct view_stats *stats);
int64_t view_stats_place_p95_us(const struct view_stats *stats);
void view_stats_raise(int64_t *slot, int64_t value);

#endif
