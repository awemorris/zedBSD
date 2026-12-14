/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The batched journal's pace: how long the flusher's interval waits between
 * commits.
 *
 * Every commit writes a few blocks in several places far apart (the slot's
 * two ends, the inode and group blocks, the superblock) with a flush between.
 * A flash device with few open write units, such as a cheap USB stick, takes
 * seconds over such a commit, and a commit every second then keeps the device
 * busy all the time, so that reads queue behind it.  The interval therefore
 * waits four times as long as the last commit took, so that the device is
 * given back at least four parts in five.  A device that commits in a few
 * milliseconds stays at the flusher's own period of one second, and a very
 * slow one is still committed every thirty seconds, which bounds how much
 * metadata a power cut can lose.  A sync, an fsync, a begin short of room and
 * an allocation short of blocks do not wait: only the interval does.
 *
 * Only the arithmetic is here, without locks or I/O; the journal keeps the
 * time of the last commit's end and its length.
 */

#ifndef DRIVERS_FS_UFS_J3_PACE_H
#define DRIVERS_FS_UFS_J3_PACE_H

#include <stdint.h>

/* The flusher's own period and the least interval, in microseconds. */
#define J3_PACE_FLOOR_US	1000000U

/* The longest interval, in microseconds. */
#define J3_PACE_CAP_US		30000000U

/* How many times the last commit's length the interval waits. */
#define J3_PACE_FACTOR		4U

/* Works out the wait the interval commit owes after a commit that took last_us. */
static inline uint64_t
j3_pace_interval_us(
	uint64_t last_us)
{
	uint64_t interval;

	/* A commit so long that the factor would pass the cap, or wrap, is capped. */
	if (last_us >= J3_PACE_CAP_US / J3_PACE_FACTOR)
		return J3_PACE_CAP_US;

	/* Waits the factor times the commit, and never less than the floor. */
	interval = last_us * J3_PACE_FACTOR;
	if (interval < J3_PACE_FLOOR_US)
		interval = J3_PACE_FLOOR_US;

	/* Reports the wait. */
	return interval;
}

/*
 * Reports whether the interval commit is due, elapsed_us after the end of the
 * last commit, which took last_us.  At the floor the flusher's own period is
 * the pace, as it always was: such a commit is always due.
 */
static inline int
j3_pace_due(
	uint64_t elapsed_us,
	uint64_t last_us)
{
	uint64_t interval;

	/* Fast storage: the flusher's period is the pace. */
	interval = j3_pace_interval_us(last_us);
	if (interval <= J3_PACE_FLOOR_US)
		return 1;

	/* Slow storage: waits out the interval. */
	return elapsed_us >= interval;
}

#endif /* DRIVERS_FS_UFS_J3_PACE_H */
