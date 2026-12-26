/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window's lines of counters (a diagnostic interface, on when the
 * environment has BROWSER_STATS and not empty).  The window's thread reads
 * the view's counters (browser_view_stats) in its loop and writes, to
 * standard output:
 *
 *   ZBROWSER MARK nav=N name=NAME t_ms=MS       each mark of a navigation, once, when reached
 *   ZBROWSER STATS t_ms=MS name=value ...       every counter, once a second (or every BROWSER_STATS_MS milliseconds)
 *   ZBROWSER STATS final t_ms=MS name=value ... every counter, when the window closes
 *
 * The STATS line has the drawing thread's counters after the view's, as
 * shell.* items (shell.presents.count, shell.present.late.count,
 * shell.present.wait.max.us, shell.fence.wait.us, shell.copy.shm.bytes,
 * shell.fence.wait.scroll.us, shell.fence.wait.scroll.count,
 * shell.fence.wait.still.us, shell.fence.wait.still.count,
 * shell.present.copy.bytes, shell.acquire.wait.us,
 * shell.acquire.wait.max.us).
 * The same lines are written by the headless modes of the program
 * (stats-line.h).
 */

#include "shell/internal.h"
#include "../stats-line.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long after a STATS line the next one is written, in milliseconds, and the least and the most the environment may ask for. */
#define STATS_PERIOD_MS		1000
#define STATS_PERIOD_MS_MIN	100
#define STATS_PERIOD_MS_MAX	10000

/* How many items of the window's own the STATS line carries. */
#define STATS_OWN_ITEMS		12U

static void stats_emit(struct shell_stats *stats, struct shell_render *render, const char *word, uint64_t now_us);

/*
 * Starts the window's counters: they work when the environment asks for
 * them (BROWSER_STATS set and not empty).  Reports 0 (also when not asked
 * for).
 */
int
shell_stats_open(
	struct shell_stats *stats)
{
	const char *asked;
	int period;

	/* Nothing is written unless asked for. */
	memset(stats, 0, sizeof(*stats));
	asked = getenv("BROWSER_STATS");
	if (asked != NULL && asked[0] != '\0')
		stats->on = 1;

	/* How often the lines come: what the environment asks for, within the bounds. */
	period = STATS_PERIOD_MS;
	asked = getenv("BROWSER_STATS_MS");
	if (asked != NULL && asked[0] != '\0') {
		period = atoi(asked);
		if (period < STATS_PERIOD_MS_MIN)
			period = STATS_PERIOD_MS_MIN;
		if (period > STATS_PERIOD_MS_MAX)
			period = STATS_PERIOD_MS_MAX;
	}
	stats->period_us = (uint64_t)period * 1000U;

	/* The time the STATS lines count from. */
	stats->started_us = kl_clock_us();
	stats->last_line_us = stats->started_us;

	/* Succeeded: the counters are ready. */
	return 0;
}

/*
 * Writes what the view reached since the last round: the MARK lines of the
 * marks reached, and a STATS line when a second passed since the last one.
 * Returns the milliseconds to the next STATS line, or -1 when the counters
 * are off.
 */
int
shell_stats_round(
	struct shell_stats *stats,
	struct shell_marks *marks,
	struct browser_view *view,
	struct shell_render *render,
	uint64_t now_us)
{
	uint64_t since;
	uint64_t left;
	int error;

	/* Nothing to write, and nothing to wait for. */
	if (!stats->on)
		return -1;

	/* The view's counters now. */
	stats->read.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &stats->read);
	if (error != 0)
		return (int)(stats->period_us / 1000U);

	/* The marks the navigation reached since the last round. */
	stats_marks_write(stdout, &stats->read, &marks->nav, marks->written);

	/* The STATS line, once a period. */
	since = now_us - stats->last_line_us;
	if (since >= stats->period_us) {
		stats_emit(stats, render, "", now_us);
		since = 0U;
	}

	/* How long until the next line is due. */
	left = stats->period_us - since;

	/* The time to wait, in milliseconds (rounded up, so the line is due when the wait ends). */
	return (int)((left + 999U) / 1000U);
}

/*
 * Writes a STATS line now, with the word "final" when the window closes
 * and "" otherwise (also when the counters are off: a script asked for
 * it).
 */
void
shell_stats_line(
	struct shell_stats *stats,
	struct browser_view *view,
	struct shell_render *render,
	const char *word)
{
	int error;

	/* The view's counters now. */
	stats->read.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &stats->read);
	if (error != 0)
		return;

	/* The line. */
	stats_emit(stats, render, word, kl_clock_us());
}

/* Writes the STATS line of the counters read last, with the drawing thread's counters after them. */
static void
stats_emit(
	struct shell_stats *stats,
	struct shell_render *render,
	const char *word,
	uint64_t now_us)
{
	struct browser_stat own[STATS_OWN_ITEMS];

	/* The drawing thread's counters, read under the lock it writes them with. */
	kl_mutex_lock(&render->lock);

	own[0].name = "shell.presents.count";
	own[0].value = (int64_t)render->presents;
	own[1].name = "shell.present.late.count";
	own[1].value = (int64_t)render->late;
	own[2].name = "shell.present.wait.max.us";
	own[2].value = (int64_t)render->wait_max_us;
	own[3].name = "shell.fence.wait.us";
	own[3].value = (int64_t)render->fence_wait_us;
	own[4].name = "shell.copy.shm.bytes";
	own[4].value = (int64_t)render->copy_shm_bytes;
	own[5].name = "shell.fence.wait.scroll.us";
	own[5].value = (int64_t)render->fence_scroll_us;
	own[6].name = "shell.fence.wait.scroll.count";
	own[6].value = (int64_t)render->fence_scroll_count;
	own[7].name = "shell.fence.wait.still.us";
	own[7].value = (int64_t)render->fence_still_us;
	own[8].name = "shell.fence.wait.still.count";
	own[8].value = (int64_t)render->fence_still_count;
	own[9].name = "shell.present.copy.bytes";
	own[9].value = (int64_t)render->present_copy_bytes;
	own[10].name = "shell.acquire.wait.us";
	own[10].value = (int64_t)render->acquire_wait_us;
	own[11].name = "shell.acquire.wait.max.us";
	own[11].value = (int64_t)render->acquire_wait_max_us;

	kl_mutex_unlock(&render->lock);

	/* The line, and the time it was written. */
	stats_line_write(stdout, &stats->read, word, now_us - stats->started_us, own, STATS_OWN_ITEMS);
	stats->last_line_us = now_us;
}
