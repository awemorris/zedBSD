/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decisions behind the log lines that name a slow step: how long a
 * step took, whether that is long enough to report, and whether a report
 * of the same kind may be written again yet.
 *
 * They are kept here, free of the clock and the log, so a host test can
 * run them.  The callers read the clock, pass the readings in, and write
 * the line.
 */

#ifndef KERN_KERN_SLOW_REPORT_H
#define KERN_KERN_SLOW_REPORT_H

#include <stdint.h>

/* The units a counter difference is turned into: how many make a second. */
#define SLOW_REPORT_PER_SECOND_MS	1000ULL
#define SLOW_REPORT_PER_SECOND_US	1000000ULL

/*
 * Remembers when a report of one kind was last written, so that a step
 * that stays slow does not fill the log.  The zero value has written
 * nothing yet.  The caller serializes the use of one gate.
 */
struct slow_report_gate {
	/* The time of the last admitted report, in the caller's milliseconds. */
	uint64_t last_ms;

	/* Whether a report was admitted, or the gate was started, at last_ms. */
	int armed;
};

/*
 * Turns the distance between two counter readings into a time in the
 * given unit (SLOW_REPORT_PER_SECOND_MS or _US) at the counter's
 * frequency.
 *
 * A reading that went backwards, or a counter without a frequency, is no
 * time at all; a time too large for the result saturates at UINT64_MAX.
 */
static inline uint64_t
slow_report_elapsed(
	uint64_t start,
	uint64_t now,
	uint64_t frequency,
	uint64_t per_second)
{
	uint64_t distance;
	uint64_t whole;
	uint64_t rest;

	/* A counter that stood still or went backwards has no time to report. */
	if (frequency == 0 || per_second == 0 || now < start)
		return 0;
	distance = now - start;

	/* The whole seconds, saturating when they do not fit in the unit. */
	whole = distance / frequency;
	if (whole > UINT64_MAX / per_second)
		return UINT64_MAX;

	/* The part of a second left over, scaled without overflowing. */
	rest = distance % frequency;
	rest = rest * per_second / frequency;
	if (whole * per_second > UINT64_MAX - rest)
		return UINT64_MAX;
	return whole * per_second + rest;
}

/*
 * Gives the length of a step in ticks from two readings of the clock, for
 * a caller that turns ticks into time with the clock's own conversion.  A
 * reading that went backwards is no time at all.
 */
static inline uint64_t
slow_report_ticks(
	uint64_t start,
	uint64_t now)
{
	if (now < start)
		return 0;
	return now - start;
}

/* Reports whether a step that took elapsed is as long as the threshold, or longer. */
static inline int
slow_report_reached(
	uint64_t elapsed,
	uint64_t threshold)
{
	if (elapsed >= threshold)
		return 1;
	return 0;
}

/*
 * Starts a gate at the given time, so that its first report waits out
 * the interval; used by a report that repeats while one step goes on.
 */
static inline void
slow_report_gate_start(
	struct slow_report_gate *gate,
	uint64_t now_ms)
{
	gate->last_ms = now_ms;
	gate->armed = 1;
}

/*
 * Decides whether a report may be written now: the first one of a gate
 * that was not started always may, and a later one only once the interval
 * has passed since the last.  Writing one is recorded.
 *
 * A time that went backwards admits nothing until it catches up.
 */
static inline int
slow_report_gate_admit(
	struct slow_report_gate *gate,
	uint64_t now_ms,
	uint64_t interval_ms)
{
	if (!gate->armed) {
		gate->last_ms = now_ms;
		gate->armed = 1;
		return 1;
	}
	if (now_ms < gate->last_ms)
		return 0;
	if (now_ms - gate->last_ms < interval_ms)
		return 0;
	gate->last_ms = now_ms;
	return 1;
}

#endif
