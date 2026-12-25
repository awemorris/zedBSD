/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The time a shutdown spends on a volume whose writes fail.
 *
 * Only the thread that prepares the shutdown is measured.  A volume is
 * charged the time its failing requests took, and the time that passed
 * between two preparations it failed in without writing anything more.
 * Past the preparation's limit the volume is stopped, and the shutdown goes
 * on without it.  A request is never cut short, so a volume whose requests
 * never complete still holds the shutdown.
 *
 * What a caller of the preparation may rely on:
 *
 *   - shutdown_limit_begin() takes the limit, in milliseconds, and each
 *     caller gives its own; system_shutdown_prepare() gives
 *     SHUTDOWN_LIMIT_MS;
 *   - the thread that called it is the one measured, whether it serves a
 *     user's process or is a kernel thread;
 *   - a volume given up has its later writes refused at once where its file
 *     system can stop it, and its pages are dropped; where it cannot, the
 *     pass over its files ends with ETIMEDOUT and the next volume is written;
 *   - shutdown_limit_begin() and shutdown_limit_end() may be paired any
 *     number of times, with limits that differ.
 */

#ifndef KERN_KERN_SHUTDOWN_LIMIT_H
#define KERN_KERN_SHUTDOWN_LIMIT_H

#include <stdint.h>

struct mount;

/* How long a volume may hold a shutdown with failures, in milliseconds. */
#define SHUTDOWN_LIMIT_MS	300000ULL

/* The most one gap between two preparations counts, in milliseconds. */
#define SHUTDOWN_LIMIT_GAP_MS	60000ULL

/*
 * What a volume was charged, over every preparation that saw it.
 *
 * It lives in the mount, and only the thread that prepares the shutdown reads
 * or writes it, so it needs no lock.  A new mount starts with it all zero.
 */
struct shutdown_limit {
	/* The ticks its failing requests took, and those between tries while it only failed. */
	uint64_t failing;
	uint64_t waiting;
	/* The fewest pages it had left at a failure, those given up included. */
	uint64_t least;
	/* The pages it had given up before the first preparation. */
	uint64_t dropped_before;
	/* The limit, in milliseconds, its time was counted against. */
	uint64_t counted_for;
	/* The pages still to be written when it was given up. */
	uint64_t dirty_left;
	/* The last preparation it was seen in, failed in and left fewer pages in; 0 for none. */
	unsigned seen;
	unsigned failed;
	unsigned advanced;
	/* Whether the shutdown goes on without it, and whether the log says so. */
	unsigned gave_up;
	unsigned told;
	/* The errno of its last failed sync. */
	int error;
};

/* Starts measuring the current thread for one preparation with a limit. */
void shutdown_limit_begin(uint64_t limit_ms);

/* Ends the measurement when the preparation returns. */
void shutdown_limit_end(void);

/* Counts the time of a request waited for, submitted at a tick, if it failed. */
void shutdown_limit_request(uint64_t submitted, int error);

/* Begins one volume's part of a preparation. */
void shutdown_limit_volume(struct mount *mount);

/* Tells whether a volume has had its time, and stops it once it has. */
int shutdown_limit_over(struct mount *mount);

/* Takes a volume's sync result and reports what of it still holds the shutdown. */
int shutdown_limit_settle(struct mount *mount, int error);

/* Tells whether the shutdown went on without a volume. */
int shutdown_limit_gave_up(const struct mount *mount);

/* Writes once in the log what giving a volume up cost. */
void shutdown_limit_tell(struct mount *mount);

#endif
