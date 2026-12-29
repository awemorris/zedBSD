/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure progress watchdog for long-running uploads, downloads and sends.
 *
 * Tracks monotonic elapsed milliseconds without forward progress and
 * consecutive attempt failures without consulting any system clock, file or
 * thread primitive.  Distinguishes real stalls from slow transfers, offline
 * pauses, sleep jumps and a single restart of a large transfer.
 */

#ifndef LIBONLINE_STALL_H
#define LIBONLINE_STALL_H

#include <stdint.h>

/*
 * Per-transfer stall detector state.
 *
 * Callers own the structure and may persist most and failures into their
 * change record across process restarts.  still holds counted milliseconds
 * without confirmed progress.
 */
struct ol_stall {
	uint64_t most;
	uint64_t now_at;
	int64_t last;
	int64_t still;
	unsigned failures;
	unsigned restarts;
	int running;
};

void ol_stall_new(struct ol_stall *stall);					/* new content: everything to 0 */
void ol_stall_retry(struct ol_stall *stall);					/* a retry begins, the user's or the 30 minutes' own: the time and the counts to 0, most stays */
void ol_stall_run(struct ol_stall *stall, int64_t now, int running);		/* 0: a time that does not count */
void ol_stall_begin(struct ol_stall *stall, int64_t now, uint64_t at);		/* a try begins at this byte */
void ol_stall_at(struct ol_stall *stall, int64_t now, uint64_t confirmed);	/* the service has it (a download: the disk has it) */
void ol_stall_failed(struct ol_stall *stall, int64_t now);			/* the try ended without success */
const char *ol_stall_state(const struct ol_stall *stall, int64_t now);		/* NULL, "stalled" or "failing" */

#endif
