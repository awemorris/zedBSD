/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ownership and mode that chown and chmod gave character devices.
 *
 * A character device node is made afresh by every lookup, so the change is
 * kept here, keyed by the device number, and every later node of that
 * device starts from it.  A record is never removed: a device registered
 * again under the same number keeps what was set until the system restarts.
 * The number of records is bounded only by memory.
 */

#ifndef KERN_KERN_DEVFS_ATTR_H
#define KERN_KERN_DEVFS_ATTR_H

#include <uapi/types.h>

/* The ownership and the permission bits (07777) one device has been given. */
struct devfs_attr {
	uid_t uid;
	gid_t gid;
	mode_t mode;
};

/*
 * Copies the record of one device into attr.
 *
 * Returns 1 when the device has a record and 0 when it has none, in which
 * case attr is left as it was.
 */
int
devfs_attr_lookup(
	dev_t rdev,
	struct devfs_attr *attr);

/*
 * Changes the record of one device and reports what it holds afterward.
 *
 * A device that has no record yet starts from initial.  A NULL uid, gid or
 * mode leaves that field as it is; a mode keeps only its permission bits
 * (07777).  result may be NULL.  Returns 0, or ENOMEM when a new record
 * could not be allocated, in which case nothing has changed.
 */
int
devfs_attr_update(
	dev_t rdev,
	const struct devfs_attr *initial,
	const uid_t *uid,
	const gid_t *gid,
	const mode_t *mode,
	struct devfs_attr *result);

#endif
