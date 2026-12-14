/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The order in which a USB mass storage device is given its commands.
 *
 * A bulk-only device runs one command at a time, and a command can stop
 * for seconds: a flash drive that is written in several places far apart
 * spends about a second and a half of the write erasing and merging
 * blocks inside itself.  A read that arrives behind such writes waits for
 * all of them, though a person is waiting for the read (a program or a
 * font being loaded) and nobody is waiting for the writes (they are
 * flushed in the background).  The command that is already running cannot
 * be stopped, so a read waits for at most that one command; the rest of
 * the waiting writes are held back while any read waits.
 *
 * Holding writes back for ever would let a steady stream of reads starve
 * them, so a write that has waited too long, or that has watched too many
 * reads go past, goes ahead.  The decision is a pure function of its
 * arguments, so a host test can check it.
 */

#ifndef KERN_DRIVERS_USB_STORAGE_SCHED_H
#define KERN_DRIVERS_USB_STORAGE_SCHED_H

#include <stdint.h>

/* How long a write waits for the reads before it goes ahead anyway. */
#define DRV_USB_STORAGE_WRITE_WAIT_MS	500U

/* How many reads in a row may go past a waiting write. */
#define DRV_USB_STORAGE_READS_IN_ROW	32U

/*
 * Says whether a command may be given to the device now.
 *
 * is_read: nonzero for a read; a write or a flush is zero.
 * reads_waiting: how many reads are waiting for the device.
 * write_wait_ms: how long this write has been waiting.
 * reads_in_row: how many reads have gone since the last write went,
 * counted while a write was waiting.
 *
 * A read always goes.  A write or a flush goes when no read is waiting,
 * when it has waited for the limit, or when the reads in a row reached
 * the limit.
 */
static inline int
drv_usb_storage_may_dispatch(
	int is_read,
	unsigned reads_waiting,
	uint64_t write_wait_ms,
	unsigned reads_in_row)
{
	/* A read never waits for anything but the device. */
	if (is_read != 0)
		return 1;

	/* Nobody is waiting for a read, so the write goes. */
	if (reads_waiting == 0U)
		return 1;

	/* The write has waited long enough; it must not starve. */
	if (write_wait_ms >= DRV_USB_STORAGE_WRITE_WAIT_MS)
		return 1;

	/* Enough reads have gone first; it is the write's turn. */
	if (reads_in_row >= DRV_USB_STORAGE_READS_IN_ROW)
		return 1;

	return 0;
}

#endif
