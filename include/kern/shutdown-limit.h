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
 * that preparation is stopped, and the shutdown goes on without it, unless
 * files of it are still to be tried: then the preparation ends there, and the
 * next one tries them.  This holds at the first preparation too, where one
 * request that a driver retries within itself can alone take longer than the
 * limit.  It happens at most twice until the volume writes on again, and
 * after it the volume is not given up before the second of the two files its
 * walk retries.  A volume that did write on has its time counted from the
 * start again.  A request is never cut short, so a volume whose requests
 * never complete still holds the shutdown.
 *
 * The files of a volume are taken once each in one walk: those never tried
 * first, from the oldest, and from the other end after each of them that
 * fails; once the walk is to retry, or nothing is left untried, two files that
 * were tried and still have something to write come before them.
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
 *   - where they are more than 5 s apart, the screen says every 10 s that
 *     the disks are still written, how much was written, how many files a
 *     volume has left, and that turning the power off loses them;
 *   - after a preparation that failed and is to be tried again, the screen
 *     goes on saying so every 10 s until the next one, for 2 minutes at
 *     most;
 *   - the lines are said by a thread made for each preparation; where one
 *     cannot be made, the one before goes on, or the one
 *     shutdown_limit_init() made at boot.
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
 * What the walk over a volume's files says of the file whose result it
 * reports: it had a dirty page when the walk took it; it had never been tried
 * before; files the walk has not taken yet still have something to write
 * (looked at only after a failure); and it was the first of the two retried
 * files, with such files left.
 */
#define SHUTDOWN_FILE_DIRTY	1U
#define SHUTDOWN_FILE_FRESH	2U
#define SHUTDOWN_FILE_MORE	4U
#define SHUTDOWN_FILE_RETRY	8U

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
	/* The fewest pages it had left at a failure or at the start of the first preparation, those given up included. */
	uint64_t least;
	/* The fewest dirty lines its disk had since it had that few pages. */
	uint64_t least_lines;
	/* The pages it had given up before the first preparation. */
	uint64_t dropped_before;
	/* The limit, in milliseconds, its time was counted against. */
	uint64_t counted_for;
	/* The pages and lines it had left at its last count, or the pages when it was given up. */
	uint64_t dirty_left;
	/*
	 * The files it had with a page to write at its last count, less those
	 * written since, and what this preparation counted them from.
	 */
	uint64_t files_left;
	uint64_t files_begun;
	/* The last preparation it was seen in, failed in and left fewer pages in; 0 for none. */
	unsigned seen;
	unsigned failed;
	unsigned advanced;
	/*
	 * The last preparation that ended its walk for the files still to be
	 * tried, 0 since it last wrote on; whether its walks take retried files
	 * first; and whether files were left untaken at its last failed file.
	 */
	unsigned rested;
	unsigned retry_first;
	unsigned more;
	/* Whether the shutdown goes on without it, and whether the log says so. */
	unsigned gave_up;
	unsigned told;
	/* The errno of its last failed sync. */
	int error;
};

/* Makes at boot the thread that says the lines where a shutdown cannot make one. */
void shutdown_limit_init(void);

/* Starts measuring the current thread for one preparation with a limit. */
void shutdown_limit_begin(uint64_t limit_ms);

/* Ends the measurement once the preparation writes no more; again is 1 where it failed and is to be tried again. */
void shutdown_limit_end(int again);

/* Counts the time of a request waited for, submitted at a tick, if it failed. */
void shutdown_limit_request(uint64_t submitted, int error);

/* Counts the bytes of a request that was written, for the lines on the screen. */
void shutdown_limit_written(uint64_t bytes);

/* Says after a preparation that failed what it wrote, what is left, and that it is tried again. */
void shutdown_limit_retry(void);

/* Begins one volume's part of a preparation. */
void shutdown_limit_volume(struct mount *mount);

/* Numbers a walk over a volume's files for a preparation, or reports 0 for any other walk. */
unsigned shutdown_limit_pass(struct mount *mount, int *retry_first);

/* Takes a file's sync result and tells whether the pass over its volume ends there. */
int shutdown_limit_file(struct mount *mount, int error, unsigned what);

/* Tells whether a volume failed at the last preparation. */
int shutdown_limit_failed(const struct mount *mount);

/* Takes a volume's sync result and reports what of it still holds the shutdown. */
int shutdown_limit_settle(struct mount *mount, int error);

/* Tells whether the shutdown went on without a volume. */
int shutdown_limit_gave_up(const struct mount *mount);

/* Writes once in the log what giving a volume up cost. */
void shutdown_limit_tell(struct mount *mount);

#endif
