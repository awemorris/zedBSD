/* -*- mode: c; c-file-style: "bsd"; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The records of the ownership and mode of character devices.
 *
 * The records form a singly linked list that only grows, so a lookup and an
 * update never meet a record being removed.  A record is allocated outside
 * the lock; a second search under the lock finds out whether another thread
 * recorded the same device meanwhile, and the spare allocation is then
 * freed.
 */

#include <kern/devfs-attr.h>
#include <kern/kmem.h>
#include <kern/lock.h>

#include <stddef.h>
#include <uapi/errno.h>

/* The permission bits a record keeps, without the file type. */
#define DEVFS_ATTR_MODE_MASK 07777U

/*
 * The record of one character device.
 *
 * It is created the first time chown or chmod changes the device and lives
 * until the system restarts, so a device registered again under the same
 * number keeps what was set.
 */
struct devfs_attr_record {
	struct devfs_attr_record *next;
	dev_t rdev;
	struct devfs_attr attr;
};

/*
 * The records of every device whose ownership or mode was changed.
 *
 * devfs_attr_lock protects the list head and the fields of every record.
 * Records are only added at the head and are never freed, so the list is
 * empty at boot and grows with the number of devices changed.
 */
static struct devfs_attr_record *devfs_attr_records;

/* Serializes the changes and reads of devfs_attr_records. */
static struct spinlock devfs_attr_lock = {
	{ 0 }, LOCK_RANK_DEVICE, "devfs attributes", 0, 0
};

static struct devfs_attr_record *devfs_attr_find(dev_t rdev);
static void devfs_attr_apply(struct devfs_attr_record *record, const uid_t *uid, const gid_t *gid, const mode_t *mode, struct devfs_attr *result);

/*
 * Copies the record of one device.
 */
int
devfs_attr_lookup(
	dev_t rdev,
	struct devfs_attr *attr)
{
	struct devfs_attr_record *record;
	unsigned long irq;
	int found;

	/* Reads the record, if the device has one, under the lock. */
	found = 0;
	irq = spin_lock_irqsave(&devfs_attr_lock);

	record = devfs_attr_find(rdev);
	if (record != NULL) {
		*attr = record->attr;
		found = 1;
	}

	spin_unlock_irqrestore(&devfs_attr_lock, irq);

	/* Reports whether the device has a record. */
	return found;
}

/*
 * Changes the record of one device.
 */
int
devfs_attr_update(
	dev_t rdev,
	const struct devfs_attr *initial,
	const uid_t *uid,
	const gid_t *gid,
	const mode_t *mode,
	struct devfs_attr *result)
{
	struct devfs_attr_record *record;
	struct devfs_attr_record *spare;
	unsigned long irq;

	/* Changes the record in place when the device already has one. */
	irq = spin_lock_irqsave(&devfs_attr_lock);

	record = devfs_attr_find(rdev);
	if (record != NULL) {
		devfs_attr_apply(record, uid, gid, mode, result);
		spin_unlock_irqrestore(&devfs_attr_lock, irq);

		/* Succeeded: the existing record was changed. */
		return 0;
	}

	spin_unlock_irqrestore(&devfs_attr_lock, irq);

	/* Allocates the new record outside the lock, which may not allocate. */
	spare = kern_calloc(1, sizeof(*spare));
	if (spare == NULL)
		return ENOMEM;

	/* Searches again, because another thread may have recorded the device. */
	irq = spin_lock_irqsave(&devfs_attr_lock);

	record = devfs_attr_find(rdev);
	if (record != NULL) {
		devfs_attr_apply(record, uid, gid, mode, result);
		spin_unlock_irqrestore(&devfs_attr_lock, irq);

		/* The other thread's record wins; the spare is not needed. */
		kern_free(spare);

		/* Succeeded: the record made meanwhile was changed. */
		return 0;
	}

	/* Starts the new record from what the node shows now, then links it. */
	spare->rdev = rdev;
	spare->attr = *initial;
	spare->attr.mode &= DEVFS_ATTR_MODE_MASK;
	spare->next = devfs_attr_records;
	devfs_attr_records = spare;

	devfs_attr_apply(spare, uid, gid, mode, result);

	spin_unlock_irqrestore(&devfs_attr_lock, irq);

	/* Succeeded: a new record was made and changed. */
	return 0;
}

/* Finds the record of one device; the caller holds devfs_attr_lock. */
static struct devfs_attr_record *
devfs_attr_find(
	dev_t rdev)
{
	struct devfs_attr_record *record;

	/* Walks the list for the record of the device. */
	for (record = devfs_attr_records;
	     record != NULL;
	     record = record->next) {
		if (record->rdev == rdev)
			return record;
	}

	/* Reports a device that has no record. */
	return NULL;
}

/* Changes the fields that were given and copies the result out; the caller holds devfs_attr_lock. */
static void
devfs_attr_apply(
	struct devfs_attr_record *record,
	const uid_t *uid,
	const gid_t *gid,
	const mode_t *mode,
	struct devfs_attr *result)
{
	/* Changes only the fields the caller named. */
	if (uid != NULL)
		record->attr.uid = *uid;
	if (gid != NULL)
		record->attr.gid = *gid;
	if (mode != NULL)
		record->attr.mode = *mode & DEVFS_ATTR_MODE_MASK;

	/* Reports what the record holds now. */
	if (result != NULL)
		*result = record->attr;
}
