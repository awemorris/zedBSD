/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Watches SD card slots.
 *
 * One kernel thread serves every registered slot, and does nothing until the
 * root is mounted, so that the boot's scan of the disks and the pointers the
 * boot keeps to them are never raced.  A slot is in one of three states:
 *
 * A disk that is good: the card detect line, when the slot has one that can
 * be believed, is read every second, and an empty reading asks the card at
 * once; a slot without such a line asks the card every five seconds.  Only
 * the card's own answer revokes the disk, never the line.  A new disk has its
 * partition table read once.
 *
 * A disk that is revoked, by the watcher or by the driver's failed transfer:
 * it is retired, which waits while a file system is mounted from it, and then
 * destroyed.  A card never comes back into its old disk.
 *
 * No disk: every five seconds the card in the slot is brought up as a new
 * disk, unless a believed line says the slot is empty.
 */

#include <drivers/mmc/mmc-slot.h>

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/disk.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/partition.h>
#include <drivers/kapi/sched-priority.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/vfs.h>
#include <uapi/errno.h>

/* How soon the next look is due: with a line to read, and without one. */
#define SLOT_LINE_MS		1000U
#define SLOT_SLOW_MS		5000U

/* How long the card is left alone between two questions, and between two bring-ups. */
#define SLOT_CHECK_MS		5000U
#define SLOT_ATTACH_MS		5000U

/* How long a disk that is still in use is left before it is retired again. */
#define SLOT_RETIRE_MS		5000U

/* How many times a partition table that cannot be read is tried. */
#define SLOT_TABLE_TRIES	3U

/*
 * One watched slot.  Only the watcher's thread touches it once it is
 * registered.
 */
struct mmc_slot {
	/* The glue's description of the slot. */
	struct mmc_slot_config config;

	/* The disk of the card, or NULL while the slot has none. */
	struct disk *disk;

	/* Whether the detect line said present for a card that works. */
	int detect_trusted;

	/* Whether the revoked disk's media has been retired. */
	int retired;

	/* How many more times the reading of the new disk's partition table may fail; 0 when it is done. */
	unsigned partitions_pending;

	/* Whether the card's going has been written to the log. */
	int gone_reported;

	/* The ticks before which the card is not asked, brought up or retired again. */
	uint64_t next_check;
	uint64_t next_attach;
	uint64_t next_retire;
};

/*
 * The watched slots.  A slot is filled before the count that names it is
 * published, so the watcher never sees a half-written one.
 */
static struct mmc_slot mmc_slots[MMC_SLOT_MAX];
static unsigned mmc_slot_count;

/* Whether the watcher's thread runs; only the boot thread sets it. */
static int mmc_slot_worker_started;

static uint64_t step_slot(struct mmc_slot *slot, uint64_t now);
static void watch_disk(struct mmc_slot *slot, uint64_t now);
static void publish_partitions(struct mmc_slot *slot);
static int partitions_published(const struct disk *disk);
static uint64_t retire_disk(struct mmc_slot *slot, uint64_t now);
static void attach_card(struct mmc_slot *slot, uint64_t now);
static int line_trusted(const struct mmc_slot *slot);
static uint64_t slot_interval(const struct mmc_slot *slot);
static uint64_t deadline_after(uint64_t now, uint64_t milliseconds);
static void start_worker(void);
static void worker_run(void *argument);

/*
 * Watches a slot, with the disk of its card or with none yet.
 */
int
mmc_slot_register(
	const struct mmc_slot_config *config,
	struct disk *disk)
{
	struct mmc_slot *slot;
	unsigned count;
	uint64_t now;

	/* Refuses a slot that could not be asked or brought up again. */
	if (config == NULL || config->check == NULL || config->attach == NULL)
		return EINVAL;

	/* Takes the next slot of the table. */
	count = atomic_raw_load_acquire(&mmc_slot_count);
	if (count >= MMC_SLOT_MAX)
		return ENOSPC;
	slot = &mmc_slots[count];

	/* Fills the slot with the glue's description and the disk, if there is one. */
	now = clock_ticks();
	slot->config = *config;
	slot->disk = disk;
	slot->retired = 0;
	slot->partitions_pending = 0;
	slot->gone_reported = 0;
	slot->next_check = deadline_after(now, SLOT_CHECK_MS);
	slot->next_attach = 0;
	slot->next_retire = 0;

	/* A line is believed only after a card has worked, which a slot without a disk has not shown. */
	slot->detect_trusted = 0;
	if (disk != NULL)
		slot->detect_trusted = line_trusted(slot);

	/* Shows the slot to the watcher, and starts the watcher for the first one. */
	atomic_raw_store_release(&mmc_slot_count, count + 1U);
	start_worker();

	/* Succeeded: the slot is watched. */
	return 0;
}

/*
 * Looks at every watched slot once.
 */
uint64_t
mmc_slot_step(
	void)
{
	uint64_t now;
	uint64_t wake;
	uint64_t interval;
	unsigned count;
	unsigned index;
	int mounted;

	/* Waits for the root, until when the boot may still use the disks. */
	mounted = kern_root_mounted();
	if (!mounted)
		return SLOT_LINE_MS;

	/* Looks at each slot and keeps the soonest time one is due again. */
	count = atomic_raw_load_acquire(&mmc_slot_count);
	now = clock_ticks();
	wake = SLOT_SLOW_MS;
	for (index = 0; index < count; index++) {
		interval = step_slot(&mmc_slots[index], now);
		if (interval < wake)
			wake = interval;
	}

	/* Succeeded: the next look is due in wake milliseconds. */
	return wake;
}

/* Looks at one slot and returns how soon it is due again. */
static uint64_t
step_slot(
	struct mmc_slot *slot,
	uint64_t now)
{
	uint64_t interval;
	int status;

	/* A slot without a disk waits for a card. */
	if (slot->disk == NULL) {
		attach_card(slot, now);

		/* A card just brought up has its partitions read before anyone takes it for an unpartitioned disk. */
		if (slot->disk != NULL)
			publish_partitions(slot);
		interval = slot_interval(slot);
		return interval;
	}

	/* A good disk is watched for its card being taken out, and is read for its partitions. */
	status = disk_media_status(slot->disk);
	if (status == 0) {
		watch_disk(slot, now);
		status = disk_media_status(slot->disk);
		if (status == 0 && slot->partitions_pending)
			publish_partitions(slot);
	}

	/* A revoked disk goes away. */
	if (status != 0) {
		interval = retire_disk(slot, now);
		return interval;
	}

	/* Succeeded: the disk is good. */
	interval = slot_interval(slot);
	return interval;
}

/* Asks the card of a good disk when the line or the time says to, and revokes the disk of a card that is gone. */
static void
watch_disk(
	struct mmc_slot *slot,
	uint64_t now)
{
	int present;
	int error;
	int ask;

	/* A believed line that reads empty asks the card at once; it never revokes by itself. */
	present = 1;
	error = 0;
	if (slot->detect_trusted)
		error = slot->config.card_present(slot->config.context, &present);

	/* Without a line that can be read and believed, the card is asked from time to time. */
	ask = 0;
	if (!slot->detect_trusted || error != 0) {
		if (now >= slot->next_check)
			ask = 1;
	} else if (!present) {
		ask = 1;
	}
	if (!ask)
		return;

	/* Only the card's own answer that it is gone revokes the disk. */
	slot->next_check = deadline_after(now, SLOT_CHECK_MS);
	error = slot->config.check(slot->config.unit);
	if (error == ENXIO)
		disk_media_gone(slot->disk);
}

/*
 * Reads the partition table of a new disk.  A table that could not be read
 * now, such as while another holds the disk, is read on a later look; one
 * the card gives an error for is given up after a few looks.
 */
static void
publish_partitions(
	struct mmc_slot *slot)
{
	int published;
	int error;

	/* A table already read needs nothing more. */
	published = partitions_published(slot->disk);
	if (published) {
		slot->partitions_pending = 0;
		return;
	}

	/* Reading the table needs the one administrative open. */
	error = disk_open(slot->disk);
	if (error != 0)
		return;
	error = partition_reload(slot->disk);
	disk_close(slot->disk);

	/* A card without a partition table is used whole. */
	if (error == 0 || error == EINVAL || error == EOPNOTSUPP) {
		slot->partitions_pending = 0;
		return;
	}

	/* A disk in use or a lack of memory passes; another failure is the card's. */
	if (error == EBUSY || error == ENOMEM)
		return;
	slot->partitions_pending--;
	if (slot->partitions_pending == 0) {
		kern_logf("mmc-slot: %s: the partition table could not be read (%d)\n", slot->disk->d_name, error);
	}
}

/* Tells whether the disk has partitions published. */
static int
partitions_published(
	const struct disk *disk)
{
	const struct partition *partition;
	unsigned index;

	/* Looks for one partition of this disk. */
	for (index = 0;; index++) {
		partition = partition_at(index);
		if (partition == NULL)
			return 0;
		if (partition->p_parent == disk)
			break;
	}

	/* Succeeded: the disk has a partition. */
	return 1;
}

/*
 * Retires and destroys a revoked disk.  Both wait while the disk is in use,
 * above all while a file system is mounted from it.
 */
static uint64_t
retire_disk(
	struct mmc_slot *slot,
	uint64_t now)
{
	uint64_t interval;
	int error;

	/* Says the card is gone once. */
	if (!slot->gone_reported) {
		kern_logf_debug(KERN_LOG_CLASS_STORAGE, "mmc-slot: %s: the card is gone\n", slot->disk->d_name);
		slot->gone_reported = 1;
		slot->next_retire = 0;
	}

	/* A disk found busy is not tried again at once. */
	if (now < slot->next_retire)
		return SLOT_RETIRE_MS;

	/* Takes the partitions away, once they are idle. */
	if (!slot->retired) {
		error = partition_retire_media(slot->disk);
		if (error != 0) {
			slot->next_retire = deadline_after(now, SLOT_RETIRE_MS);
			return SLOT_RETIRE_MS;
		}
		slot->retired = 1;
	}

	/* Frees the disk, once nobody holds it, which frees its name. */
	error = disk_destroy(slot->disk);
	if (error != 0) {
		slot->next_retire = deadline_after(now, SLOT_RETIRE_MS);
		return SLOT_RETIRE_MS;
	}

	/* The slot is empty, and a card in it may be brought up at once. */
	slot->disk = NULL;
	slot->retired = 0;
	slot->partitions_pending = 0;
	slot->next_attach = now;

	/* Succeeded: the disk is gone. */
	interval = slot_interval(slot);
	return interval;
}

/* Brings up the card in an empty slot, unless a believed line says there is none. */
static void
attach_card(
	struct mmc_slot *slot,
	uint64_t now)
{
	struct disk *disk;
	int present;
	int error;

	/* A believed line that reads empty spares the attempt. */
	if (slot->detect_trusted) {
		present = 1;
		error = slot->config.card_present(slot->config.context, &present);
		if (error == 0 && !present)
			return;
	}

	/* A slot that did not answer is left alone for a while. */
	if (now < slot->next_attach)
		return;
	slot->next_attach = deadline_after(now, SLOT_ATTACH_MS);

	/* Brings up whatever is in the slot; an empty slot fails silently. */
	disk = NULL;
	error = slot->config.attach(slot->config.unit, &disk);
	if (error != 0)
		return;

	/* The card is a new disk, whose partitions are still to be read. */
	slot->disk = disk;
	slot->partitions_pending = SLOT_TABLE_TRIES;
	slot->gone_reported = 0;
	slot->retired = 0;
	slot->detect_trusted = line_trusted(slot);
	slot->next_check = deadline_after(now, SLOT_CHECK_MS);
	kern_logf_debug(KERN_LOG_CLASS_STORAGE, "mmc-slot: a card is in, published as %s\n", disk->d_name);
}

/* Tells whether the slot's line says present now, while a card is known to work. */
static int
line_trusted(
	const struct mmc_slot *slot)
{
	int present;
	int error;

	/* A slot without a line has nothing to believe. */
	if (slot->config.card_present == NULL)
		return 0;

	/* A line that cannot be read, or reads empty, is not believed. */
	present = 0;
	error = slot->config.card_present(slot->config.context, &present);
	if (error != 0 || !present)
		return 0;

	/* Succeeded: the line is believed. */
	return 1;
}

/* Returns how soon a slot that is not waiting on a busy disk is due. */
static uint64_t
slot_interval(
	const struct mmc_slot *slot)
{
	/* A line is read often; asking the card or an empty slot is left longer. */
	if (slot->detect_trusted)
		return SLOT_LINE_MS;

	/* Succeeded: the slow interval. */
	return SLOT_SLOW_MS;
}

/* Returns the tick count some milliseconds after now. */
static uint64_t
deadline_after(
	uint64_t now,
	uint64_t milliseconds)
{
	uint64_t ticks;

	/* Converts and adds. */
	ticks = kern_ms_to_ticks(milliseconds);
	return now + ticks;
}

/* Starts the watcher's thread, once; a later registration tries again after a failure. */
static void
start_worker(
	void)
{
	struct thread *thread;
	int error;

	/* One thread watches every slot. */
	if (mmc_slot_worker_started)
		return;

	/* Makes the thread; without it the disks work, but are not watched. */
	error = kthread_create(worker_run, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		kern_logf("mmc-slot: the slots are not watched (%d)\n", error);
		return;
	}

	/* Runs it for the life of the system. */
	kern_thread_start_detached(thread);
	mmc_slot_worker_started = 1;
}

/* The watcher's thread: looks at the slots and sleeps until the next look is due. */
static void
worker_run(
	void *argument)
{
	uint64_t interval;
	uint64_t now;
	uint64_t deadline;

	/* The thread has no argument. */
	(void)argument;

	/* Looks and sleeps for the life of the system; no lock is held across the sleep. */
	for (;;) {
		interval = mmc_slot_step();
		now = clock_ticks();
		deadline = deadline_after(now, interval);
		kern_thread_sleep_until(deadline);
	}
}
