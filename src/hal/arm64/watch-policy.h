/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arm64 stall watch's rule for when it may draw a report.
 *
 * Pure, with no hardware in it, so a host test can run it.
 */

#ifndef KERN_HAL_ARM64_WATCH_POLICY_H
#define KERN_HAL_ARM64_WATCH_POLICY_H

/* The kinds of report the stall watch draws. */
enum arm64_watch_report {
	ARM64_WATCH_REPORT_FATAL,	/* the calling CPU's own fatal stop */
	ARM64_WATCH_REPORT_SELF,	/* the calling CPU spins with interrupts off */
	ARM64_WATCH_REPORT_OTHERS	/* another CPU has not taken its tick */
};

/*
 * Tells whether the watch may draw a report of a kind now.
 *
 * Once the stop is handed to the kernel's fatal handler the kernel owns
 * the screen, so the self check and the look at the other CPUs must not
 * draw over it.  The calling CPU's own fatal stop is drawn before the
 * hand-over and always may be.
 */
static __inline int
arm64_watch_report_allowed(
	enum arm64_watch_report kind,
	unsigned handed)
{
	/* The fatal stop's own text is drawn whatever the state. */
	if (kind == ARM64_WATCH_REPORT_FATAL)
		return 1;

	/* After the hand-over the kernel draws, and the watch does not. */
	if (handed != 0U)
		return 0;

	/* Succeeded: the watch still owns the screen. */
	return 1;
}

#endif
