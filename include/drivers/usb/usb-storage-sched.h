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
 * be stopped, so a read waits for at most that one command.  To keep it so,
 * only one write or flush at a time is given to the device's queue (a
 * second one waits for the first), and no write is given to it while a
 * read is waiting or running.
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
 * What the order needs to know about one device's queue.  The driver keeps
 * one under a lock of its own, and changes it only with the functions
 * below, which a host test can follow step by step.
 *
 * reads_pending: reads that have arrived and not finished; a read that is
 * running still counts, so a write cannot go in the moment between one read
 * ending and the next beginning of a burst that has already queued.
 * writes_waiting: writes and flushes held back.
 * write_admitted: nonzero from the moment a write or flush was let through
 * until its command ends; only one is let through at a time, so a read that
 * arrives later waits behind that one command and not behind several.
 * reads_in_row: reads that finished while a write waited, since the last
 * write was let through.
 */
struct drv_usb_storage_sched {
	unsigned reads_pending;
	unsigned writes_waiting;
	unsigned write_admitted;
	unsigned reads_in_row;
};

/* A read has arrived; it counts until its command ends. */
static inline void
drv_usb_storage_sched_read_arrive(
	struct drv_usb_storage_sched *sched)
{
	sched->reads_pending++;
}

/* A read has the device; it counts as having gone past a waiting write. */
static inline void
drv_usb_storage_sched_read_granted(
	struct drv_usb_storage_sched *sched)
{
	if (sched->writes_waiting != 0U)
		sched->reads_in_row++;
}

/* A read's command has ended. */
static inline void
drv_usb_storage_sched_read_finish(
	struct drv_usb_storage_sched *sched)
{
	sched->reads_pending--;
}

/* A write or flush has arrived and is held back until it may go. */
static inline void
drv_usb_storage_sched_write_wait(
	struct drv_usb_storage_sched *sched)
{
	sched->writes_waiting++;
}

/* A waiting write or flush is let through; it is the one admitted. */
static inline void
drv_usb_storage_sched_write_admit(
	struct drv_usb_storage_sched *sched)
{
	sched->writes_waiting--;
	sched->write_admitted = 1U;
	sched->reads_in_row = 0U;
}

/* The admitted write's or flush's command has ended. */
static inline void
drv_usb_storage_sched_write_finish(
	struct drv_usb_storage_sched *sched)
{
	sched->write_admitted = 0U;
}

/*
 * Says whether a command may be given to the device now.
 *
 * is_read: nonzero for a read; a write or a flush is zero.
 * reads_pending: how many reads have arrived and not finished.
 * write_admitted: nonzero when another write or flush is let through and
 * has not finished.
 * write_wait_ms: how long this write has been waiting for the reads.
 * reads_in_row: how many reads have finished since the last write was let
 * through, counted while a write was waiting.
 *
 * A read always goes.  A write or a flush waits while another is admitted,
 * however long it has waited: the admitted one ends by itself, and the
 * driver starts the waiting time again when that happens.  Otherwise it
 * goes when no read is pending, when it has waited for the limit, or when
 * the reads in a row reached the limit.
 */
static inline int
drv_usb_storage_may_dispatch(
	int is_read,
	unsigned reads_pending,
	unsigned write_admitted,
	uint64_t write_wait_ms,
	unsigned reads_in_row)
{
	/* A read never waits for anything but the device. */
	if (is_read != 0)
		return 1;

	/* One write at a time is let through; this one waits its turn. */
	if (write_admitted != 0U)
		return 0;

	/* Nobody is waiting for a read, so the write goes. */
	if (reads_pending == 0U)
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
