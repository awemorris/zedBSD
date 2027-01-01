/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The one line that tells what a whole disk is, which the start of the system
 * writes for each disk it scans.  Used by the VFS bring-up only.
 */

#ifndef KERN_VFS_DISK_SUMMARY_H
#define KERN_VFS_DISK_SUMMARY_H

#include <stddef.h>

#include "kern/disk.h"
#include "kern/partition.h"

/* The longest summary of a disk, with its NUL. */
#define VFS_DISK_SUMMARY_MAX 320U

/* The partitions a summary names before it only counts them. */
#define VFS_DISK_SUMMARY_PARTITIONS 8U

/*
 * Writes the one line that tells what a whole disk is: its name, its size,
 * its model and its partitions, without a newline at its end.  More than a
 * row of the console holds goes on in indented lines, each after a newline
 * and each beginning with a whole item.
 *
 * table is the kind of partition table the scan recorded ("" for none);
 * count is what partition_scan() returned, and entries the entries it filled
 * in.  An entry without blocks or without a published disk (p_disk NULL) is
 * left out.  A text that does not fit is cut.
 */
void
vfs_disk_summary(
	char *text,
	size_t capacity,
	const struct disk *disk,
	const char *table,
	const struct partition *entries,
	int count);

#endif
