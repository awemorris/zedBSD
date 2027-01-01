/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shutdown preparation.
 *
 * The first caller flushes the disks, tells the security chip that the power
 * goes away, and quiesces the network, USB, and PCI layers in dependency
 * order; every later caller waits until that preparation has finished.
 *
 * system_shutdown_volumes() does the first part alone, for the end of init: it
 * writes the volumes and flushes the disks, and stops no device.
 *
 * A volume whose writes keep failing holds a preparation only for the limit
 * kern/shutdown-limit.h gives it, and no volume keeps another from being
 * written or a disk from being flushed.  Lines of a disk's cache that writing
 * it back leaves dirty, such as those behind the failed ones of a volume given
 * up, are each tried once more.
 */

#include "kern/system-device.h"
#include "kern/buf.h"
#include "kern/disk.h"
#include "kern/atomic.h"
#include "kern/sched.h"
#include "kern/readahead.h"
#include "kern/klog.h"
#include "kern/platform.h"
#include "kern/shutdown-limit.h"
#include "kern/text-display.h"
#include <uapi/errno.h>

/* The most the last tries of a disk's lines take, in milliseconds. */
#define SHUTDOWN_LINES_MS	15000ULL

/*
 * The layers a kernel may be built without.
 *
 * Each is weak so a configuration that leaves the layer out still links,
 * and every call site tests the symbol before it calls.
 */
extern int net_shutdown_for_boot(void) __attribute__((weak));
extern void drv_usb_shutdown(void) __attribute__((weak));
extern void drv_pci_shutdown(void) __attribute__((weak));
extern void drv_security_shutdown_all(void) __attribute__((weak));

extern int writeback_shutdown_begin(void) __attribute__((weak));
extern void writeback_shutdown_finish(int) __attribute__((weak));
extern int mount_sync_final(void) __attribute__((weak));

extern int readahead_boundary_begin(struct readahead_boundary *, struct mount *) __attribute__((weak));
extern void readahead_boundary_end(struct readahead_boundary *) __attribute__((weak));
extern int readahead_trim(void) __attribute__((weak));

extern void buf_write_left(struct disk *, uint64_t, struct buf_left *) __attribute__((weak));
extern uint64_t buf_dirty_lines(struct disk *) __attribute__((weak));
extern uint64_t buf_take_lost_lines(struct disk *) __attribute__((weak));

static atomic_uint_t shutdown_preparation_state;
static struct readahead_boundary shutdown_readahead;

static int shutdown_claim(void);
static int shutdown_volumes(void);
static void shutdown_readers_restore(void);
static void shutdown_disks_flush(void);
static int write_rest(struct disk *disk, int error, uint64_t *lines);
static int shutdown_disk_flushable(const struct disk *disk);

/*
 * Quiesces the device layers before a shutdown or reboot.
 *
 * A successful preparation runs once. Failed storage barriers leave device
 * layers available and permit a later retry. Callers stop userspace producers
 * before entering; this boundary joins optional filesystem syncers.
 */
int
system_shutdown_prepare(
	void)
{
	int network_stopped;
	int claimed;
	int error;

	/* Joins a successful shutdown or retries preparation after a reported failure. */
	claimed = shutdown_claim();
	if (!claimed)
		return 0;

	/* Writes the volumes out, charging those whose writes fail. */
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	error = shutdown_volumes();

	/* A failure keeps the devices alive for a retry. */
	if (error != 0) {
		shutdown_limit_end(1);
		if (writeback_shutdown_finish != NULL)
			writeback_shutdown_finish(0);
		shutdown_readers_restore();
		return error;
	}

	/* Ends the writeback; from here on the volumes are on disk. */
	if (writeback_shutdown_finish != NULL)
		writeback_shutdown_finish(1);
	kern_logf("shutdown: the volumes are written or given up; flushing the disks\n");

	/*
	 * Flushes every disk's write cache before the network stops.
	 * A network that does not stop leaves PCI and USB to the reset, and with
	 * them the drivers' own shutdown flush, so raw writes and unmounted
	 * disks would otherwise depend on the network stopping in time.
	 */
	shutdown_disks_flush();

	/* A long wait is said until here; the devices are stopped from now on. */
	shutdown_limit_end(0);
	kern_logf("shutdown: the disks were told to flush; stopping the network\n");

	/*
	 * Tells the security chip that the power goes away, which it wants to
	 * hear before it loses it.  A network that does not stop leaves the
	 * PCI devices up, so this comes before it.
	 */
	if (drv_security_shutdown_all != NULL)
		drv_security_shutdown_all();

	/*
	 * Stops the platform's device threads first, so none publishes a
	 * device while the network stops (the Raspberry Pi 4's onboard Wi-Fi).
	 */
	if (kern_platform_shutdown_prepare != NULL)
		kern_platform_shutdown_prepare();

	/*
	 * Network close joins driver RX/TX producers.  USB then disconnects
	 * class interfaces and drains HCD ownership before PCI shutdown runs.
	 * A network that does not stop in time may still have producers in
	 * USB and PCI memory, so their teardown is skipped: the data is
	 * already on disk, and the reset or halt that follows stops them.
	 */
	network_stopped = 1;
	if (net_shutdown_for_boot != NULL) {
		error = net_shutdown_for_boot();
		if (error != 0) {
			kern_logf("shutdown: the network did not stop (error %d); USB and PCI are left to the reset\n",
				  error);
			network_stopped = 0;
		}
	}

	/* Takes USB and then PCI out of service behind a stopped network. */
	if (network_stopped) {
		kern_logf("shutdown: stopping USB and PCI\n");
		if (drv_usb_shutdown != NULL)
			drv_usb_shutdown();
		if (drv_pci_shutdown != NULL)
			drv_pci_shutdown();
	}

	/* Publishes the finished preparation to the waiting callers. */
	kern_logf("shutdown: the devices are quiet\n");
	atomic_store_release(&shutdown_preparation_state, 2U);

	/* Succeeded: the machine may be reset, halted or turned off. */
	return 0;
}

/*
 * Writes every volume out and flushes the disks, and stops no device.
 *
 * The preparation is given back whatever happens, so that it can be made
 * again.  A failed try that is not the last one leaves the disks unflushed.
 */
int
system_shutdown_volumes(
	int last)
{
	int claimed;
	int error;
	int again;

	/* Waits out another preparation; a successful shutdown leaves nothing to write. */
	claimed = shutdown_claim();
	if (!claimed)
		return 0;

	/* Writes the volumes out, charging those whose writes fail. */
	shutdown_limit_begin(SHUTDOWN_LIMIT_MS);
	error = shutdown_volumes();

	/*
	 * Lets the writeback go again, after a success too: ending it would stop
	 * the kernel over the dirty pages of processes that cannot be stopped.
	 */
	if (writeback_shutdown_finish != NULL)
		writeback_shutdown_finish(0);

	/* Flushes every disk once the volumes are written, or at the last try. */
	if (error == 0 || last)
		shutdown_disks_flush();

	/* Says on the screen that another try follows only where one does. */
	again = 0;
	if (error != 0 && !last)
		again = 1;
	shutdown_limit_end(again);

	/* Gives the preparation back and lets the readers go again. */
	shutdown_readers_restore();

	/* Reports why not every volume was written. */
	if (error != 0)
		return error;

	/* Succeeded: every volume is written out or given up, and the disks were told to flush. */
	return 0;
}

/*
 * Takes the preparation for the caller, waiting while another has it.
 * Reports 1 once it is taken, or 0 when a preparation has already succeeded.
 */
static int
shutdown_claim(
	void)
{
	unsigned expected;

	/* Joins a successful shutdown or retries preparation after a reported failure. */
	for (;;) {
		expected = 0;
		if (atomic_compare_exchange(&shutdown_preparation_state, &expected, 1U))
			break;
		if (expected == 2U)
			return 0;
		sched_yield();
	}

	/* Succeeded: the caller has the preparation. */
	return 1;
}

/*
 * Stops what writes behind the shutdown's back and writes every volume out,
 * from the read-ahead boundary to the last sync of the mounts.
 *
 * The volumes are written even when a step before that failed, so that each of
 * them gets its data out and its time counted at every try; the first failure
 * is reported.  The caller ends the writeback (writeback_shutdown_finish(),
 * which is harmless when the writeback was never closed) and, after a
 * failure, lets the readers go again.
 */
static int
shutdown_volumes(
	void)
{
	int first_error;
	int error;

	/* Refuses a kernel that could close something and not open it again. */
	if (readahead_boundary_begin != NULL && readahead_boundary_end == NULL)
		return EOPNOTSUPP;
	if (writeback_shutdown_begin != NULL && writeback_shutdown_finish == NULL)
		return EOPNOTSUPP;
	first_error = 0;

	/* Joins speculative readers before VM durability barriers or device teardown. */
	if (readahead_boundary_begin != NULL) {
		first_error = readahead_boundary_begin(&shutdown_readahead, NULL);
		if (first_error != 0) {
			kern_logf("shutdown: the speculative readers could not be stopped (error %d)\n",
				  first_error);
		}
	}

	/* Drops the pages read ahead, which a shutdown has no use for. */
	if (first_error == 0 && readahead_trim != NULL) {
		first_error = readahead_trim();
		if (first_error != 0) {
			kern_logf("shutdown: the read-ahead pages could not be dropped (error %d)\n",
				  first_error);
		}
	}

	/* Closes the writeback; the volumes are written below. */
	if (first_error == 0 && writeback_shutdown_begin != NULL) {
		first_error = writeback_shutdown_begin();
		if (first_error != 0) {
			kern_logf("shutdown: the writeback could not be closed (error %d)\n",
				  first_error);
		}
	}

	/* Writes every mounted volume out. */
	if (mount_sync_final != NULL) {
		error = mount_sync_final();
		if (error != 0) {
			kern_logf("shutdown: the volumes could not be synced (error %d); the devices stay up for a retry\n",
				  error);
			if (first_error == 0)
				first_error = error;
		}
	}

	/* Reports the first failure. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every volume is written out or given up. */
	return 0;
}

/* Reopens speculative admission only when shutdown preparation remains retryable. */
static void
shutdown_readers_restore(
	void)
{
	/* The permanent global token remains installed after successful device shutdown. */
	if (readahead_boundary_end != NULL)
		readahead_boundary_end(&shutdown_readahead);
	atomic_store_release(&shutdown_preparation_state, 0);
}

/*
 * Writes back and flushes the cache of every whole physical disk.
 *
 * The disks still serve requests here, so each flush is an ordinary barrier
 * through its driver.  A disk whose lines could not all be written is flushed
 * all the same, so that what a given-up volume left dirty does not keep what
 * the disk's other volumes wrote in its cache.  A failure is logged and the
 * other disks still flush; the shutdown goes on, as the drivers' own shutdown
 * flush does.
 */
static void
shutdown_disks_flush(
	void)
{
	static struct disk *disks[DISK_MAX];
	struct disk *disk;
	uint64_t lines;
	unsigned count;
	unsigned index;
	int flushable;
	int flush_error;
	int media;
	int error;

	/*
	 * Takes a single-lock snapshot of every live disk before any I/O so
	 * that a disk detached mid-flush cannot shift later entries past the
	 * walk.  The registry holds at most DISK_MAX disks, so every live
	 * disk fits.
	 */
	count = disk_snapshot(disks, DISK_MAX);

	/* Visits the collected disks in registration order. */
	for (index = 0; index < count; index++) {
		disk = disks[index];
		/*
		 * Flushes a whole writable disk, and logs one that did not flush
		 * unless it answered ENXIO; what the cache of a disk whose medium
		 * is gone lost is said once.  A partition shares its disk's cache.
		 */
		flushable = shutdown_disk_flushable(disk);
		if (flushable) {
			/* Writes its lines back, those left behind a failed one each once more. */
			error = buf_sync(disk);
			error = write_rest(disk, error, &lines);

			/*
			 * Flushes even where some could not be.  Lines tried to the end
			 * were flushed already, but not those given up for their time.
			 */
			flush_error = bio_flush(disk);
			if (error == 0)
				error = flush_error;

			/* A quiet start hides the log, and the power may go soon: shows it. */
			if (error != 0 && error != ENXIO)
				kern_text_reveal();

			/* Says why, and what of its cache the disk does not have. */
			if (error != 0 && error != ENXIO && lines != 0) {
				kern_logf("shutdown: %s: the disk could not be flushed (error %d); blocks of its cache not written: %llu\n",
					  disk->d_name,
					  error,
					  (unsigned long long)lines);
			} else if (error != 0 && error != ENXIO) {
				kern_logf("shutdown: %s: the disk could not be flushed (error %d)\n",
					  disk->d_name,
					  error);
			}

			/*
			 * A medium that is gone takes what its cache held with it.
			 * A write under way as it went is answered ESTALE, so the
			 * disk is asked too where the flush failed.
			 */
			media = 0;
			if (error != 0)
				media = disk_media_status(disk);
			if ((error == ENXIO || media != 0) && buf_take_lost_lines != NULL) {
				lines = buf_take_lost_lines(disk);
				if (lines != 0) {
					kern_text_reveal();
					kern_logf("shutdown: %s: the medium is gone; blocks of its cache lost: %llu\n",
						  disk->d_name,
						  (unsigned long long)lines);
				}
			}
		}

		/* Drops the reference and moves to the next disk. */
		disk_release(disk);
	}
}

/*
 * Where a disk's lines could not all be written, tries each line left once
 * more by itself, those not tried first, for at most 15 s, and reports in
 * *lines those still not written.  Blocks a journal holds are left.
 *
 * Takes what writing the lines back answered, and returns what the disk's
 * flush stands with: that answer while lines are left, or the flush after the
 * last writes once none is.
 */
static int
write_rest(
	struct disk *disk,
	int error,
	uint64_t *lines)
{
	struct buf_left left;

	/* A disk that took everything, or is gone, has nothing more to try. */
	*lines = 0;
	if (error == 0 || error == ENXIO)
		return error;

	/* A kernel without these of the buffer cache tries no more. */
	if (buf_write_left == NULL || buf_dirty_lines == NULL)
		return error;

	/* With no line left there is nothing to write again. */
	*lines = buf_dirty_lines(disk);
	if (*lines == 0)
		return error;

	/* Tries each once, and counts what is still left. */
	buf_write_left(disk, SHUTDOWN_LINES_MS, &left);
	*lines = buf_dirty_lines(disk);
	if (*lines != 0)
		return error;

	/* Succeeded: every line is written, and only the flush after them may have failed. */
	return left.flush_error;
}

/* Tests whether a disk is a whole writable device whose cache shutdown flushes. */
static int
shutdown_disk_flushable(
	const struct disk *disk)
{
	/* A partition is flushed through its whole disk. */
	if (disk->d_parent != NULL)
		return 0;
	if ((disk->d_flags & DISK_PARTITION) != 0)
		return 0;

	/* A read-only disk holds nothing to write. */
	if ((disk->d_flags & DISK_READ_ONLY) != 0)
		return 0;

	/* A loop disk lives in a file on a volume that is already synced. */
	if ((disk->d_flags & DISK_FILE_BACKED) != 0)
		return 0;

	/* Flushes every other disk. */
	return 1;
}
