/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lines of the times of a page's loading, a diagnostic interface of the
 * environment: when BROWSER_WATCH is set and not empty, the engine writes to
 * standard error, as it happens, one line for each thing a reader needs to
 * tell when the visible part of a page was complete and what it waited for:
 *
 *   ZBROWSER WATCH <what> name=value ...
 *
 * Every time (at, from, to and the steps of a request) is microseconds of
 * wb_stats_now_us, the clock of the item clock.now.us of the counters.  The
 * lines name hosts, media types and the paths of scripts, never a query, a
 * header or a body.
 *
 * With the variable not set the only cost is a test of an int at each place.
 */

#ifndef KEILAND_BROWSER_BASE_WATCH_H
#define KEILAND_BROWSER_BASE_WATCH_H

#include "userland/desktop/portable.h"

/* Whether the lines are asked for (the environment is read once in the process). */
int wb_watch_on(void);

/* Writes one line: "ZBROWSER WATCH ", what the format makes, and the end of the line.  Nothing when the lines are not asked for. */
void wb_watch_line(const char *format, ...) PORTABLE_PRINTF(1, 2);

#endif
