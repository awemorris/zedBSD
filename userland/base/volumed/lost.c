/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The part of volumed without system calls that deals with the mount of a
 * volume that was pulled out: what the errno of a forced unmount means, and
 * the mounts still in use, whose unmount is tried again until the program
 * holding them lets go.
 *
 * The first tries come a few seconds apart, so that a program that is
 * closed soon after the pull leaves the folder gone at once; the later ones
 * come a minute apart, so that a file left open does not keep waking the
 * machine.
 */

#include "userland/base/volumed/volumed.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The time between two tries while they are young, and later, in milliseconds. */
#define VOLUMED_LOST_QUICK_MS	5000U
#define VOLUMED_LOST_SLOW_MS	60000U

/* How many tries are made at the short time before the long one is used. */
#define VOLUMED_LOST_QUICK_TRIES	12U

/*
 * The folders still mounted over a pulled-out volume, the first lost_count
 * entries in use; only the daemon's one thread touches them.
 */
static char lost_paths[VOLUMED_VOLUMES_MAX][VOLUMED_PATH_MAX];
static unsigned lost_count;

/* When the next try comes, meaningful while lost_count is not 0. */
static uint64_t lost_due;

/* The tries made since a folder was last added, counted up to the quick ones. */
static unsigned lost_tries;

/*
 * Decides what becomes of a volume's mount from what its forced unmount
 * answered, and from whether the volume is still mounted there.
 */
enum volumed_tidy_step
volumed_tidy_decide(
	int error,
	int mounted)
{
	/* Sorts the errnos that end it from those that pass. */
	switch (error) {
	case 0:
	case ENOENT:
	case ENOTDIR:
	case EOPNOTSUPP:
		/* The mount is gone, or cannot be forced at all. */
		return VOLUMED_TIDY_DONE;
	case EINVAL:
		/*
		 * The kernel refuses a mount whose medium it has not closed
		 * yet with the same errno as a path that is no mount.
		 */
		if (mounted != 0)
			return VOLUMED_TIDY_KEEP;

		/* Nothing of the volume is mounted there. */
		return VOLUMED_TIDY_DONE;
	default:
		break;
	}

	/* In use, or a failure that passes. */
	return VOLUMED_TIDY_RETRY;
}

/*
 * Keeps a mount's folder, whose forced unmount is to be tried again.
 * Returns 0 (also when it is kept already) or ENOSPC when the table is full.
 */
int
volumed_lost_keep(
	const char *path,
	uint64_t now)
{
	uint64_t due;
	unsigned index;
	int same;

	/* A folder is kept once. */
	for (index = 0U; index < lost_count; index++) {
		same = strcmp(lost_paths[index], path);
		if (same == 0)
			return 0;
	}

	/* No place left. */
	if (lost_count >= VOLUMED_VOLUMES_MAX)
		return ENOSPC;

	/* A new one starts the short tries over; it brings the next try forward and never puts it off. */
	due = now + VOLUMED_LOST_QUICK_MS;
	if (lost_count == 0U || due < lost_due)
		lost_due = due;
	lost_tries = 0U;

	/* Kept. */
	(void)snprintf(lost_paths[lost_count], sizeof(lost_paths[lost_count]), "%s", path);
	lost_count++;

	/* Succeeded. */
	return 0;
}

/*
 * Reports when the next try comes, or 0 when no folder is kept.
 */
uint64_t
volumed_lost_due(
	void)
{
	/* Nothing kept, nothing to wake for. */
	if (lost_count == 0U)
		return 0U;

	/* Succeeded: the time of the next try. */
	return lost_due;
}

/*
 * Tries every kept folder again once its time has come.  release() does the
 * forced unmount and answers 0 or an errno; a folder whose answer ends the
 * matter leaves the table.
 */
void
volumed_lost_retry(
	uint64_t now,
	int (*release)(const char *path))
{
	enum volumed_tidy_step step;
	unsigned index;
	int error;

	/* Nothing kept, or not time yet. */
	if (lost_count == 0U || now < lost_due)
		return;

	/* Each folder; the last one takes the place of one that leaves. */
	index = 0U;
	while (index < lost_count) {
		/* Asks for the unmount; one still held stays. */
		error = release(lost_paths[index]);
		step = volumed_tidy_decide(error, 0);
		if (step != VOLUMED_TIDY_DONE) {
			index++;
			continue;
		}

		/* It leaves the table. */
		lost_count--;

		/* The last entry fills the gap, unless it was the one that left. */
		if (index != lost_count)
			memcpy(lost_paths[index], lost_paths[lost_count], sizeof(lost_paths[index]));
	}

	/* Counts the quick tries, no further than their number. */
	if (lost_tries < VOLUMED_LOST_QUICK_TRIES)
		lost_tries++;

	/* The next round, at the long time once the quick tries are used up. */
	if (lost_tries < VOLUMED_LOST_QUICK_TRIES) {
		lost_due = now + VOLUMED_LOST_QUICK_MS;
	} else {
		lost_due = now + VOLUMED_LOST_SLOW_MS;
	}
}
