/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The time a shutdown spends on a volume whose writes fail.
 *
 * Only the thread that prepares the shutdown is measured.  A preparation
 * syncs every volume once, those with no record of a failure first; a volume
 * that fails for the first time leaves its other files to the next one.  A
 * volume is charged the time the failing requests of a file, or of the file
 * system's sync, took where it ended in an error, and the time that passed
 * between two preparations it failed in without writing anything more; what
 * passed when written again within the same sync is not charged.  A volume
 * that reaches the preparation's limit without having written anything more in
 * that preparation is stopped, and the shutdown goes on without it; one that
 * did write on has its time counted from the start again.  A request is never
 * cut short, so a volume whose requests never complete still holds the
 * shutdown.
 *
 * What a caller of the preparation may rely on:
 *
 *   - shutdown_limit_begin() takes the limit, in milliseconds, and each
 *     caller gives its own; system_shutdown_prepare() gives
 *     SHUTDOWN_LIMIT_MS;
 *   - the thread that called it is the one measured, whether it serves a
 *     user's process or is a kernel thread;
 *   - a volume given up has its later writes refused at once where its file
 *     system can stop it, and its pages are dropped; where it cannot, it
 *     keeps them.  Later preparations leave it alone;
 *   - shutdown_limit_begin() and shutdown_limit_end() may be paired any
 *     number of times, with limits that differ;
 *   - where they are more than 5 s apart, the screen says in the meantime
 *     that the disks are still written, how much was written and what is
 *     left.
 */

#ifndef KERN_KERN_SHUTDOWN_LIMIT_H
#define KERN_KERN_SHUTDOWN_LIMIT_H

#include <stdint.h>

struct mount;

/* How long a volume may hold a shutdown with failures, in milliseconds. */
#define SHUTDOWN_LIMIT_MS	60000ULL

/* The most one gap between two preparations counts, in milliseconds. */
#define SHUTDOWN_LIMIT_GAP_MS	10000ULL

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
	/* The fewest dirty lines its disk had since it had that few pages. */
	uint64_t least_lines;
	/* The pages it had given up before the first preparation. */
	uint64_t dropped_before;
	/* The limit, in milliseconds, its time was counted against. */
	uint64_t counted_for;
	/* The pages and lines it had left at its last count, or the pages when it was given up. */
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

/* Ends the measurement once the preparation writes no more. */
void shutdown_limit_end(void);

/* Counts the time of a request waited for, submitted at a tick, if it failed. */
void shutdown_limit_request(uint64_t submitted, int error);

/* Counts the bytes of a request that was written, for the lines on the screen. */
void shutdown_limit_written(uint64_t bytes);

/* Says after a preparation that failed what it wrote, what is left, and that it is tried again. */
void shutdown_limit_retry(void);

/* Begins one volume's part of a preparation. */
void shutdown_limit_volume(struct mount *mount);

/* Takes a file's sync result and tells whether the pass over its volume ends there. */
int shutdown_limit_file(struct mount *mount, int error);

/* Tells whether a volume failed at the last preparation. */
int shutdown_limit_failed(const struct mount *mount);

/* Takes a volume's sync result and reports what of it still holds the shutdown. */
int shutdown_limit_settle(struct mount *mount, int error);

/* Tells whether the shutdown went on without a volume. */
int shutdown_limit_gave_up(const struct mount *mount);

/* Writes once in the log what giving a volume up cost. */
void shutdown_limit_tell(struct mount *mount);

#endif
