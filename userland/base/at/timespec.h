/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The times the at command accepts: the timespec operands of POSIX at and
 * the time_arg of its -t option, which has the form of touch -t.
 *
 * Both functions read the time zone from the TZ variable, as localtime does,
 * and use only POSIX interfaces, so a host program can run them.
 */

#ifndef USERLAND_BASE_AT_TIMESPEC_H
#define USERLAND_BASE_AT_TIMESPEC_H

#include <time.h>

/* Parses the timespec operands joined by spaces; 0 and *when, or -1. */
int at_timespec_parse(const char *text, time_t now, time_t *when);

/* Parses a touch -t time_arg ([[CC]YY]MMDDhhmm[.SS]) in local time; 0 and *when, or -1. */
int at_touch_time_parse(const char *text, time_t now, time_t *when);

#endif
