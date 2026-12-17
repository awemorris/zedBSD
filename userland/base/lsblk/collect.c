/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The collection of lsblk's records: the /dev walk, the kernel's answers,
 * hw.diskstats, the mount table and the file systems' usage, and the order
 * they are shown in (collect.h is the specification).
 */

#include "userland/base/lsblk/collect.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/* Marks an argument the unimplemented body does not read yet. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Runs every step of the collection on an empty list.
 */
int
lsblk_collect(
	struct lsblk_list *list,
	unsigned int wanted)
{
	UNUSED_PARAMETER(list);
	UNUSED_PARAMETER(wanted);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Adds a record for every block device node of a directory.
 */
int
lsblk_scan_directory(
	struct lsblk_list *list,
	const char *directory)
{
	UNUSED_PARAMETER(list);
	UNUSED_PARAMETER(directory);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Asks a node what the kernel knows of its device.
 */
int
lsblk_query_node(
	struct lsblk_device *device,
	const char *path,
	unsigned int wanted)
{
	UNUSED_PARAMETER(device);
	UNUSED_PARAMETER(path);
	UNUSED_PARAMETER(wanted);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Gives the transport name lsblk shows for a hw.diskstats kind.
 */
const char *
lsblk_transport_name(
	uint32_t kind)
{
	UNUSED_PARAMETER(kind);

	/* Not implemented yet. */
	return "";
}

/*
 * Attaches what hw.diskstats tells of the whole disks.
 */
int
lsblk_attach_transport(
	struct lsblk_list *list,
	const struct disk_stats_entry *entries,
	size_t count)
{
	UNUSED_PARAMETER(list);
	UNUSED_PARAMETER(entries);
	UNUSED_PARAMETER(count);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Links each record to its whole disk.
 */
int
lsblk_link(
	struct lsblk_list *list)
{
	UNUSED_PARAMETER(list);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Attaches the mount points of the mount table.
 */
int
lsblk_attach_mounts(
	struct lsblk_list *list,
	const struct kern_mount_info *mounts,
	size_t count)
{
	UNUSED_PARAMETER(list);
	UNUSED_PARAMETER(mounts);
	UNUSED_PARAMETER(count);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reads the usage of the file system of each mounted record.
 */
int
lsblk_attach_usage(
	struct lsblk_list *list)
{
	UNUSED_PARAMETER(list);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Compares two device names in the order lsblk shows them.
 */
int
lsblk_name_compare(
	const char *a,
	const char *b)
{
	UNUSED_PARAMETER(a);
	UNUSED_PARAMETER(b);

	/* Not implemented yet. */
	return 0;
}

/*
 * Gives the order in which the records are shown, as a tree.
 */
int
lsblk_order(
	const struct lsblk_list *list,
	size_t *order,
	unsigned int *depth)
{
	UNUSED_PARAMETER(list);
	UNUSED_PARAMETER(order);
	UNUSED_PARAMETER(depth);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Frees the records of a list and leaves it empty.
 */
void
lsblk_list_free(
	struct lsblk_list *list)
{
	UNUSED_PARAMETER(list);
}
