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
 *
 * The uapi headers build their ioctl request numbers with the macros of
 * <sys/ioctl.h> when a host C library is in use, so it comes first.
 */

#include <sys/ioctl.h>

#include "userland/base/lsblk/collect.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#if !KERN_UAPI_HOST_LIBC
#include <sys/sysctl.h>
#endif

/* How many records the list's array holds when the first record is added. */
#define LSBLK_CAPACITY_FIRST	8U

/* Maximum entries read from KERN_SYSTEM_GET_BLOCK in one collection pass. */
#define LSBLK_TABLE_MAX		1024U

/* Maximum transient ENXIO gaps tolerated while walking the block table. */
#define LSBLK_TABLE_GAP_MAX	32U

/* How many disks hw.diskstats may gain between asking its length and reading it. */
#define LSBLK_DISKSTATS_SPARE	8U

/* The directory whose block nodes are listed. */
#define LSBLK_DEVICE_DIRECTORY	"/dev"

/* The node that answers the mount table. */
#define LSBLK_SYSTEM_NODE	"/dev/system"

/* The size of a hw.diskstats entry's name, which need not end with a NUL. */
#define LSBLK_STATS_NAME_MAX	32U

static struct lsblk_device *lsblk_list_append(struct lsblk_list *list);
static int lsblk_partition_suffix(const char *name, const char *disk_name);
static size_t lsblk_find_disk_of(const struct lsblk_list *list, size_t index);
static size_t lsblk_find_by_registration(const struct lsblk_list *list, uint32_t registration);
static size_t lsblk_find_by_name(const struct lsblk_list *list, const char *name, size_t name_size);
static void lsblk_copy_string(char *destination, size_t destination_size, const char *source, size_t source_size);
static uint64_t lsblk_multiply_saturating(uint64_t left, uint64_t right);
static int lsblk_read_block_table(struct system_block_info **entries, size_t *count);
static int lsblk_read_diskstats(struct disk_stats_entry **entries, size_t *count);
static int lsblk_read_mounts(struct kern_mount_query **query);
static int lsblk_compare_children(const struct lsblk_list *list, size_t left, size_t right);
static void lsblk_insert_sorted(const struct lsblk_list *list, size_t *indexes, size_t count, size_t index, int children);

/*
 * Runs every step of the collection on an empty list.
 */
int
lsblk_collect(
	struct lsblk_list *list,
	unsigned int wanted)
{
	struct disk_stats_entry *entries;
	struct system_block_info *table_entries;
	struct kern_mount_query *query;
	const struct kern_mount_info *mounts;
	size_t entry_count;
	size_t table_count;
	size_t mount_count;
	size_t i;
	int need_table;
	char path[LSBLK_NAME_MAX + 8U];
	int length;
	int error;

	/* Refuses a list that is missing or already holds records. */
	if (list == NULL)
		return EINVAL;
	if (list->count != 0 || list->devices != NULL)
		return EINVAL;

	/* Step 1: finds the block nodes of /dev. */
	error = lsblk_scan_directory(list, LSBLK_DEVICE_DIRECTORY);
	if (error != 0) {
		lsblk_list_free(list);
		return error;
	}

	/* Step 2: asks each node what the kernel knows of its device. */
	need_table = 0;
	for (i = 0; i < list->count; i++) {
		length = snprintf(path, sizeof(path), "%s/%s", LSBLK_DEVICE_DIRECTORY, list->devices[i].name);
		if (length < 0 || (size_t)length >= sizeof(path))
			continue;

		error = lsblk_query_node(&list->devices[i], path, wanted);
		if (error != 0) {
			lsblk_list_free(list);
			return error;
		}
		if (list->devices[i].refused == EACCES)
			need_table = 1;
	}

	/* The names of the hardware come only from the public block table. */
	if ((wanted & LSBLK_WANT_HARDWARE) != 0U)
		need_table = 1;

	/* Step 3: fills EACCES records and the hardware names from the public block table when available. */
	if (need_table != 0) {
		table_entries = NULL;
		table_count = 0U;
		error = lsblk_read_block_table(&table_entries, &table_count);
		if (error != 0) {
			lsblk_list_free(list);
			return error;
		}

		error = lsblk_attach_table(list, table_entries, table_count, wanted);
		if (error == 0)
			error = lsblk_attach_hardware(list, table_entries, table_count);
		free(table_entries);
		if (error != 0) {
			lsblk_list_free(list);
			return error;
		}
	}

	/* Step 4: reads hw.diskstats, which anyone may. */
	entries = NULL;
	entry_count = 0;
	error = lsblk_read_diskstats(&entries, &entry_count);
	if (error != 0) {
		lsblk_list_free(list);
		return error;
	}

	/* Step 4: attaches the transport and the flags it gives. */
	error = lsblk_attach_transport(list, entries, entry_count);
	free(entries);
	if (error != 0) {
		lsblk_list_free(list);
		return error;
	}

	/* Step 5: finds each record's whole disk. */
	error = lsblk_link(list);
	if (error != 0) {
		lsblk_list_free(list);
		return error;
	}

	/* Step 6: reads the mount table, which anyone may. */
	query = NULL;
	error = lsblk_read_mounts(&query);
	if (error != 0) {
		lsblk_list_free(list);
		return error;
	}

	/* Step 6: attaches the mount points of the table, when it was read. */
	mounts = NULL;
	mount_count = 0;
	if (query != NULL) {
		mounts = query->entries;
		mount_count = query->count;
	}

	error = lsblk_attach_mounts(list, mounts, mount_count);
	free(query);
	if (error != 0) {
		lsblk_list_free(list);
		return error;
	}

	/* Step 7: reads the usage of the file systems, when a column shows it. */
	if ((wanted & LSBLK_WANT_FS_USAGE) != 0) {
		error = lsblk_attach_usage(list);
		if (error != 0) {
			lsblk_list_free(list);
			return error;
		}
	}

	/* Succeeded: the list holds what the system could tell. */
	return 0;
}

/*
 * Adds a record for every block device node of a directory.
 */
int
lsblk_scan_directory(
	struct lsblk_list *list,
	const char *directory)
{
	DIR *handle;
	struct dirent *entry;
	struct lsblk_device *device;
	struct stat status;
	char path[PATH_MAX];
	size_t name_length;
	int length;
	int result;
	int error;

	/* Refuses a list or a directory that is missing. */
	if (list == NULL || directory == NULL)
		return EINVAL;

	/* Opens the directory. */
	handle = opendir(directory);
	if (handle == NULL)
		return errno;

	/* Walks the entries and keeps the block nodes. */
	error = 0;
	for (;;) {
		/* An end of the directory leaves errno as 0; an error sets it. */
		errno = 0;
		entry = readdir(handle);
		if (entry == NULL) {
			error = errno;
			break;
		}

		/* Skips the directory itself and its parent. */
		if (strcmp(entry->d_name, ".") == 0)
			continue;
		if (strcmp(entry->d_name, "..") == 0)
			continue;

		/* Skips a name no node of the kernel can have. */
		name_length = strlen(entry->d_name);
		if (name_length >= LSBLK_NAME_MAX)
			continue;

		/* Skips a path that does not fit. */
		length = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		if (length < 0 || (size_t)length >= sizeof(path))
			continue;

		/* Skips an entry that is gone or is not a block node. */
		result = stat(path, &status);
		if (result != 0)
			continue;
		if (!S_ISBLK(status.st_mode))
			continue;

		/* Adds the record with the node's name and device number. */
		device = lsblk_list_append(list);
		if (device == NULL) {
			error = ENOMEM;
			break;
		}

		memcpy(device->name, entry->d_name, name_length);
		device->name[name_length] = '\0';
		device->rdev = status.st_rdev;
		device->known |= LSBLK_KNOWN_NODE;
	}

	/* Closes the directory. */
	closedir(handle);

	/* Reports why the walk ended early. */
	if (error != 0)
		return error;

	/* Succeeded: the list holds a record for each block node. */
	return 0;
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
	struct kern_block_info info;
	struct block_identity identity;
	int descriptor;
	int result;

	/* Refuses a record or a path that is missing. */
	if (device == NULL || path == NULL)
		return EINVAL;

	/* Opens the node without waiting for the device. */
	descriptor = open(path, O_RDONLY | O_NONBLOCK);
	if (descriptor < 0) {
		device->refused = errno;
		return 0;
	}

	/* Asks for the device's geometry and flags. */
	memset(&info, 0, sizeof(info));
	info.version = KERN_BLOCK_VERSION;
	info.struct_size = sizeof(info);
	result = ioctl(descriptor, BLKGETINFO, &info);
	if (result < 0) {
		device->refused = errno;
		close(descriptor);
		return 0;
	}

	/* Takes what the kernel answered. */
	device->refused = 0;
	if ((info.flags & KERN_BLOCK_FILE_BACKED) != 0)
		device->type = LSBLK_TYPE_LOOP;
	else if ((info.flags & KERN_BLOCK_PARTITION) != 0)
		device->type = LSBLK_TYPE_PART;
	else
		device->type = LSBLK_TYPE_DISK;

	device->registration = info.device;
	device->parent_registration = info.parent_device;
	device->read_only = 0;
	if ((info.flags & KERN_BLOCK_READ_ONLY) != 0)
		device->read_only = 1;
	device->removable = 0;
	if ((info.flags & KERN_BLOCK_REMOVABLE) != 0)
		device->removable = 1;
	device->sector_size = info.sector_size;
	device->sector_count = info.sector_count;
	device->start = info.parent_offset;
	device->known |= LSBLK_KNOWN_GEOMETRY;

	/* Asks for the identity of the contents, when a column shows it. */
	if ((wanted & LSBLK_WANT_IDENTITY) != 0) {
		memset(&identity, 0, sizeof(identity));
		result = ioctl(descriptor, BLKGETIDENTITY, &identity);
		if (result == 0) {
			/* The strings are terminated whatever the kernel wrote. */
			identity.type[sizeof(identity.type) - 1U] = '\0';
			identity.uuid[sizeof(identity.uuid) - 1U] = '\0';
			identity.label[sizeof(identity.label) - 1U] = '\0';
			identity.partuuid[sizeof(identity.partuuid) - 1U] = '\0';
			identity.partlabel[sizeof(identity.partlabel) - 1U] = '\0';
			device->identity = identity;
			device->known |= LSBLK_KNOWN_IDENTITY;
		}
	}

	/* Closes the node. */
	close(descriptor);

	/* Succeeded: the record holds what the node told. */
	return 0;
}

/*
 * Fills records whose step 2 was refused with EACCES from the block table.
 */
int
lsblk_attach_table(
	struct lsblk_list *list,
	const struct system_block_info *entries,
	size_t count,
	unsigned int wanted)
{
	struct lsblk_device *device;
	const struct system_block_info *entry;
	const char *transport;
	size_t name_length;
	size_t i;
	size_t j;

	/* Refuses a missing list, or missing entries for a nonzero count. */
	if (list == NULL)
		return EINVAL;
	if (entries == NULL && count != 0U)
		return EINVAL;

	/* Matches each EACCES record against the table by device name. */
	for (i = 0U; i < list->count; i++) {
		device = &list->devices[i];
		if (device->refused != EACCES)
			continue;

		for (j = 0U; j < count; j++) {
			entry = &entries[j];
			if (entry->version != KERN_SYSTEM_BLOCK_VERSION ||
			    entry->info.version != KERN_BLOCK_VERSION)
				continue;

			name_length = strnlen(entry->info.name, KERN_BLOCK_NAME_MAX);
			if (name_length == 0U || name_length >= KERN_BLOCK_NAME_MAX)
				continue;
			if (strcmp(device->name, entry->info.name) != 0)
				continue;

			/* Copies geometry and clears the EACCES refusal. */
			device->refused = 0;
			if ((entry->info.flags & KERN_BLOCK_FILE_BACKED) != 0U)
				device->type = LSBLK_TYPE_LOOP;
			else if ((entry->info.flags & KERN_BLOCK_PARTITION) != 0U)
				device->type = LSBLK_TYPE_PART;
			else
				device->type = LSBLK_TYPE_DISK;

			device->registration = entry->info.device;
			device->parent_registration = entry->info.parent_device;
			device->read_only = 0;
			if ((entry->info.flags & KERN_BLOCK_READ_ONLY) != 0U)
				device->read_only = 1;
			device->removable = 0;
			if ((entry->info.flags & KERN_BLOCK_REMOVABLE) != 0U)
				device->removable = 1;
			device->sector_size = entry->info.sector_size;
			device->sector_count = entry->info.sector_count;
			device->start = entry->info.parent_offset;
			device->known |= LSBLK_KNOWN_GEOMETRY;

			/* Copies transport when the table carries one (including parent's for partitions). */
			if (entry->transport != 0U) {
				transport = lsblk_transport_name(entry->transport);
				if (transport[0] != '\0') {
					lsblk_copy_string(device->transport,
							  sizeof(device->transport),
							  transport,
							  strlen(transport));
					device->known |= LSBLK_KNOWN_TRANSPORT;
				}
			}

			/* Copies cached identity when requested and available. */
			if ((wanted & LSBLK_WANT_IDENTITY) != 0U &&
			    entry->identity_known != 0U) {
				device->identity = entry->identity;
				device->identity.type[sizeof(device->identity.type) - 1U] = '\0';
				device->identity.uuid[sizeof(device->identity.uuid) - 1U] = '\0';
				device->identity.label[sizeof(device->identity.label) - 1U] = '\0';
				device->identity.partuuid[sizeof(device->identity.partuuid) - 1U] = '\0';
				device->identity.partlabel[sizeof(device->identity.partlabel) - 1U] = '\0';
				device->known |= LSBLK_KNOWN_IDENTITY;
			}

			break;
		}
	}

	/* Succeeded: matching EACCES records were updated. */
	return 0;
}

/*
 * Gives each record the names of its hardware and its partition table's kind.
 */
int
lsblk_attach_hardware(
	struct lsblk_list *list,
	const struct system_block_info *entries,
	size_t count)
{
	struct lsblk_device *device;
	const struct system_block_info *entry;
	size_t name_length;
	size_t i;
	size_t j;

	/* Refuses a missing list, or missing entries for a nonzero count. */
	if (list == NULL)
		return EINVAL;
	if (entries == NULL && count != 0U)
		return EINVAL;

	/* Matches every record against the table by device name. */
	for (i = 0U; i < list->count; i++) {
		device = &list->devices[i];
		for (j = 0U; j < count; j++) {
			entry = &entries[j];
			if (entry->version != KERN_SYSTEM_BLOCK_VERSION ||
			    entry->info.version != KERN_BLOCK_VERSION)
				continue;

			name_length = strnlen(entry->info.name, KERN_BLOCK_NAME_MAX);
			if (name_length == 0U || name_length >= KERN_BLOCK_NAME_MAX)
				continue;
			if (strcmp(device->name, entry->info.name) != 0)
				continue;

			/* The strings are terminated whatever the kernel wrote. */
			lsblk_copy_string(device->vendor, sizeof(device->vendor), entry->vendor, sizeof(entry->vendor));
			lsblk_copy_string(device->model, sizeof(device->model), entry->model, sizeof(entry->model));
			lsblk_copy_string(device->serial, sizeof(device->serial), entry->serial, sizeof(entry->serial));
			lsblk_copy_string(device->table, sizeof(device->table), entry->table, sizeof(entry->table));
			device->known |= LSBLK_KNOWN_HARDWARE;
			break;
		}
	}

	/* Succeeded: matching records hold their names. */
	return 0;
}

/*
 * Gives the transport name lsblk shows for a hw.diskstats kind.
 */
const char *
lsblk_transport_name(
	uint32_t kind)
{
	/* Names the kinds that have a name. */
	switch (kind) {
	case DISK_STATS_KIND_NVME:
		return "nvme";
	case DISK_STATS_KIND_USB:
	case DISK_STATS_KIND_UAS:
		return "usb";
	case DISK_STATS_KIND_IDE:
		return "ata";
	case DISK_STATS_KIND_SDMMC:
		return "mmc";
	case DISK_STATS_KIND_SCSI:
		return "scsi";
	default:
		break;
	}

	/* Reports no name for the other kinds and for kinds not known yet. */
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
	unsigned char *matched;
	struct lsblk_device *device;
	const struct lsblk_device *disk;
	const char *transport;
	size_t i;
	size_t j;
	size_t best;
	size_t best_length;
	size_t disk_length;
	int fits;

	/* Refuses a list that is missing, and entries missing for a count. */
	if (list == NULL)
		return EINVAL;
	if (entries == NULL && count != 0)
		return EINVAL;

	/* An empty list has no record to attach to. */
	if (list->count == 0)
		return 0;

	/* Allocates the marks of the records an entry named. */
	matched = calloc(list->count, 1);
	if (matched == NULL)
		return ENOMEM;

	/* Gives the records the entries name their transport and flags. */
	for (i = 0; i < list->count; i++) {
		device = &list->devices[i];
		for (j = 0; j < count; j++) {
			if (strncmp(device->name, entries[j].name, LSBLK_STATS_NAME_MAX) != 0)
				continue;

			transport = lsblk_transport_name(entries[j].kind);
			lsblk_copy_string(device->transport, sizeof(device->transport), transport, strlen(transport));
			device->known |= LSBLK_KNOWN_TRANSPORT;
			matched[i] = 1;

			/* A record the kernel did not describe takes the disk's flags. */
			if ((device->known & LSBLK_KNOWN_GEOMETRY) == 0) {
				device->read_only = 0;
				if ((entries[j].flags & DISK_STATS_READ_ONLY) != 0)
					device->read_only = 1;
				device->removable = 0;
				if ((entries[j].flags & DISK_STATS_REMOVABLE) != 0)
					device->removable = 1;
				device->type = LSBLK_TYPE_DISK;
				device->known |= LSBLK_KNOWN_FLAGS;
			}
			break;
		}
	}

	/* Gives a partition of such a disk the disk's transport. */
	for (i = 0; i < list->count; i++) {
		if (matched[i] != 0)
			continue;
		device = &list->devices[i];

		/* Looks for the longest-named disk the partition is on. */
		best = LSBLK_NO_PARENT;
		best_length = 0;
		for (j = 0; j < list->count; j++) {
			if (matched[j] == 0)
				continue;
			disk = &list->devices[j];

			/* The kernel's registrations when both have them, else the names. */
			fits = 0;
			if ((device->known & LSBLK_KNOWN_GEOMETRY) != 0) {
				if ((disk->known & LSBLK_KNOWN_GEOMETRY) != 0 &&
				    device->parent_registration != 0 &&
				    device->parent_registration == disk->registration)
					fits = 1;
			} else {
				fits = lsblk_partition_suffix(device->name, disk->name);
			}
			if (fits == 0)
				continue;

			disk_length = strlen(disk->name);
			if (best == LSBLK_NO_PARENT || disk_length > best_length) {
				best = j;
				best_length = disk_length;
			}
		}
		if (best == LSBLK_NO_PARENT)
			continue;

		/* Takes the disk's transport. */
		memcpy(device->transport, list->devices[best].transport, sizeof(device->transport));
		device->known |= LSBLK_KNOWN_TRANSPORT;
	}

	/* Frees the marks. */
	free(matched);

	/* Succeeded: the disks and their partitions have their transport. */
	return 0;
}

/*
 * Links each record to its whole disk.
 */
int
lsblk_link(
	struct lsblk_list *list)
{
	struct lsblk_device *device;
	size_t i;
	size_t parent;

	/* Refuses a list that is missing. */
	if (list == NULL)
		return EINVAL;

	/* Finds the parent of each record. */
	for (i = 0; i < list->count; i++) {
		device = &list->devices[i];
		parent = LSBLK_NO_PARENT;

		if ((device->known & LSBLK_KNOWN_GEOMETRY) != 0) {
			/* The kernel named the whole disk by its registration. */
			if (device->parent_registration != 0) {
				parent = lsblk_find_by_registration(list, device->parent_registration);
				if (parent == i)
					parent = LSBLK_NO_PARENT;
			}
		} else if (device->type != LSBLK_TYPE_DISK) {
			/* No answer from the kernel: the name tells the disk. */
			parent = lsblk_find_disk_of(list, i);
			if (parent != LSBLK_NO_PARENT)
				device->type = LSBLK_TYPE_PART;
		}

		/* Sets the parent and its name. */
		device->parent = parent;
		device->parent_name[0] = '\0';
		if (parent != LSBLK_NO_PARENT)
			lsblk_copy_string(device->parent_name, sizeof(device->parent_name), list->devices[parent].name, sizeof(list->devices[parent].name));
	}

	/* Succeeded: every record has its parent or none. */
	return 0;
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
	struct lsblk_device *device;
	const struct kern_mount_info *mount;
	size_t i;
	size_t index;

	/* Refuses a list that is missing, and mounts missing for a count. */
	if (list == NULL)
		return EINVAL;
	if (mounts == NULL && count != 0)
		return EINVAL;

	/* Starts every record with no mount point, known to have none. */
	for (i = 0; i < list->count; i++) {
		list->devices[i].mountpoint_count = 0;
		list->devices[i].known |= LSBLK_KNOWN_MOUNTS;
	}

	/* Gives each mount to the device it is on. */
	for (i = 0; i < count; i++) {
		mount = &mounts[i];

		/* A bind mount shows another mount's device again. */
		if ((mount->kind & KERN_MOUNT_INFO_BIND) != 0)
			continue;

		/* Finds the record by the kernel's number, else by name. */
		index = LSBLK_NO_PARENT;
		if (mount->device != 0)
			index = lsblk_find_by_registration(list, mount->device);
		if (index == LSBLK_NO_PARENT)
			index = lsblk_find_by_name(list, mount->source, sizeof(mount->source));
		if (index == LSBLK_NO_PARENT)
			continue;

		/* Keeps only as many mount points as a record holds. */
		device = &list->devices[index];
		if (device->mountpoint_count >= LSBLK_MOUNTPOINT_MAX)
			continue;

		lsblk_copy_string(device->mountpoints[device->mountpoint_count], LSBLK_PATH_MAX, mount->target, sizeof(mount->target));
		device->mountpoint_count++;
	}

	/* Succeeded: each record lists the places it is mounted. */
	return 0;
}

/*
 * Reads the usage of the file system of each mounted record.
 */
int
lsblk_attach_usage(
	struct lsblk_list *list)
{
	struct lsblk_device *device;
	struct statvfs usage;
	uint64_t unit;
	uint64_t free_blocks;
	size_t i;
	int result;

	/* Refuses a list that is missing. */
	if (list == NULL)
		return EINVAL;

	/* Asks for the usage of the first mount point of each record. */
	for (i = 0; i < list->count; i++) {
		device = &list->devices[i];
		if (device->mountpoint_count == 0)
			continue;

		result = statvfs(device->mountpoints[0], &usage);
		if (result != 0)
			continue;

		/* The unit is the fragment size, or the block size without one. */
		unit = (uint64_t)usage.f_frsize;
		if (unit == 0)
			unit = (uint64_t)usage.f_bsize;

		/* A file system that frees more than it has is shown as unused. */
		free_blocks = (uint64_t)usage.f_bfree;
		if (free_blocks > (uint64_t)usage.f_blocks)
			free_blocks = (uint64_t)usage.f_blocks;

		device->fs_size = lsblk_multiply_saturating((uint64_t)usage.f_blocks, unit);
		device->fs_avail = lsblk_multiply_saturating((uint64_t)usage.f_bavail, unit);
		device->fs_used = lsblk_multiply_saturating((uint64_t)usage.f_blocks - free_blocks, unit);
		device->known |= LSBLK_KNOWN_FS_USAGE;
	}

	/* Succeeded: the mounted records have their usage. */
	return 0;
}

/*
 * Compares two device names in the order lsblk shows them.
 */
int
lsblk_name_compare(
	const char *a,
	const char *b)
{
	const unsigned char *left;
	const unsigned char *right;
	size_t left_zeros;
	size_t right_zeros;
	size_t left_length;
	size_t right_length;
	int difference;

	/* Walks both names together. */
	left = (const unsigned char *)a;
	right = (const unsigned char *)b;
	for (;;) {
		/* Compares two runs of digits as numbers. */
		if (*left >= '0' && *left <= '9' && *right >= '0' && *right <= '9') {
			/* Counts the leading zeros of each run. */
			left_zeros = 0;
			while (*left == '0') {
				left++;
				left_zeros++;
			}

			right_zeros = 0;
			while (*right == '0') {
				right++;
				right_zeros++;
			}

			/* Measures the rest of each run. */
			left_length = 0;
			while (left[left_length] >= '0' && left[left_length] <= '9')
				left_length++;

			right_length = 0;
			while (right[right_length] >= '0' && right[right_length] <= '9')
				right_length++;

			/* The longer number is the larger. */
			if (left_length != right_length) {
				if (left_length < right_length)
					return -1;
				return 1;
			}

			/* The same length: the first differing digit decides. */
			difference = memcmp(left, right, left_length);
			if (difference != 0)
				return difference;

			/* The same number: fewer leading zeros comes first. */
			if (left_zeros != right_zeros) {
				if (left_zeros < right_zeros)
					return -1;
				return 1;
			}

			/* Goes on after both runs. */
			left += left_length;
			right += right_length;
			continue;
		}

		/* Compares the bytes that are not both digits. */
		if (*left != *right) {
			if (*left < *right)
				return -1;
			return 1;
		}

		/* Ends when both names end together. */
		if (*left == '\0')
			break;
		left++;
		right++;
	}

	/* The names are the same. */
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
	size_t *roots;
	size_t *children;
	unsigned char *placed;
	size_t root_count;
	size_t child_count;
	size_t placed_count;
	size_t i;
	size_t j;

	/* Refuses a list that is missing. */
	if (list == NULL)
		return EINVAL;

	/* An empty list has nothing to order. */
	if (list->count == 0)
		return 0;

	/* Refuses arrays that are missing. */
	if (order == NULL || depth == NULL)
		return EINVAL;

	/* Allocates the work arrays one at a time. */
	roots = malloc(list->count * sizeof(*roots));
	if (roots == NULL)
		return ENOMEM;

	children = malloc(list->count * sizeof(*children));
	if (children == NULL) {
		free(roots);
		return ENOMEM;
	}

	placed = calloc(list->count, 1);
	if (placed == NULL) {
		free(children);
		free(roots);
		return ENOMEM;
	}

	/* Collects the records without a parent in the list, in name order. */
	root_count = 0;
	for (i = 0; i < list->count; i++) {
		if (list->devices[i].parent < list->count && list->devices[i].parent != i)
			continue;
		lsblk_insert_sorted(list, roots, root_count, i, 0);
		root_count++;
	}

	/* Places each of them, each followed by its children. */
	placed_count = 0;
	for (i = 0; i < root_count; i++) {
		order[placed_count] = roots[i];
		depth[placed_count] = 0;
		placed[roots[i]] = 1;
		placed_count++;

		child_count = 0;
		for (j = 0; j < list->count; j++) {
			if (list->devices[j].parent != roots[i])
				continue;
			if (j == roots[i])
				continue;
			lsblk_insert_sorted(list, children, child_count, j, 1);
			child_count++;
		}

		for (j = 0; j < child_count; j++) {
			order[placed_count] = children[j];
			depth[placed_count] = 1;
			placed[children[j]] = 1;
			placed_count++;
		}
	}

	/* Shows at the top a record whose parent is itself a child, or loops back. */
	root_count = 0;
	for (i = 0; i < list->count; i++) {
		if (placed[i] != 0)
			continue;
		lsblk_insert_sorted(list, roots, root_count, i, 0);
		root_count++;
	}

	for (i = 0; i < root_count; i++) {
		order[placed_count] = roots[i];
		depth[placed_count] = 0;
		placed_count++;
	}

	/* Frees the work arrays. */
	free(placed);
	free(children);
	free(roots);

	/* Succeeded: order and depth hold every record. */
	return 0;
}

/*
 * Frees the records of a list and leaves it empty.
 */
void
lsblk_list_free(
	struct lsblk_list *list)
{
	/* Accepts NULL, as free does. */
	if (list == NULL)
		return;

	/* Frees the array and leaves the list empty and valid. */
	free(list->devices);
	list->devices = NULL;
	list->count = 0;
	list->capacity = 0;
}

/*
 * Adds an all-zero record to a list and gives it, or NULL when memory runs out.
 */
static struct lsblk_device *
lsblk_list_append(
	struct lsblk_list *list)
{
	struct lsblk_device *devices;
	struct lsblk_device *device;
	size_t capacity;

	/* Doubles the array when it is full. */
	if (list->count >= list->capacity) {
		capacity = list->capacity * 2U;
		if (capacity < LSBLK_CAPACITY_FIRST)
			capacity = LSBLK_CAPACITY_FIRST;

		devices = realloc(list->devices, capacity * sizeof(*devices));
		if (devices == NULL)
			return NULL;

		list->devices = devices;
		list->capacity = capacity;
	}

	/* Starts the record with nothing known and no parent. */
	device = &list->devices[list->count];
	memset(device, 0, sizeof(*device));
	device->parent = LSBLK_NO_PARENT;
	list->count++;

	/* Succeeded: the new record. */
	return device;
}

/*
 * Tells whether a name is a disk's name followed by digits, or by "p" and digits.
 */
static int
lsblk_partition_suffix(
	const char *name,
	const char *disk_name)
{
	size_t length;
	size_t i;

	/* The name begins with the disk's name and goes on. */
	length = strlen(disk_name);
	if (length == 0)
		return 0;
	if (strncmp(name, disk_name, length) != 0)
		return 0;
	name += length;

	/* An optional "p" separates the number of a partition. */
	if (*name == 'p')
		name++;

	/* At least one digit, and nothing but digits. */
	if (*name == '\0')
		return 0;
	for (i = 0; name[i] != '\0'; i++) {
		if (name[i] < '0' || name[i] > '9')
			return 0;
	}

	/* Succeeded: the name is a partition's name of that disk. */
	return 1;
}

/*
 * Finds the whole disk whose name the record's name extends, or LSBLK_NO_PARENT.
 */
static size_t
lsblk_find_disk_of(
	const struct lsblk_list *list,
	size_t index)
{
	const struct lsblk_device *candidate;
	size_t i;
	size_t best;
	size_t best_length;
	size_t length;
	int fits;

	/* Looks through the records known to be whole disks. */
	best = LSBLK_NO_PARENT;
	best_length = 0;
	for (i = 0; i < list->count; i++) {
		if (i == index)
			continue;
		candidate = &list->devices[i];
		if (candidate->type != LSBLK_TYPE_DISK)
			continue;
		if ((candidate->known & (LSBLK_KNOWN_GEOMETRY | LSBLK_KNOWN_FLAGS)) == 0)
			continue;

		fits = lsblk_partition_suffix(list->devices[index].name, candidate->name);
		if (fits == 0)
			continue;

		/* The longest name is the closest disk. */
		length = strlen(candidate->name);
		if (best == LSBLK_NO_PARENT || length > best_length) {
			best = i;
			best_length = length;
		}
	}

	/* Succeeded: the disk, or none. */
	return best;
}

/*
 * Finds the record the kernel described with a registration, or LSBLK_NO_PARENT.
 */
static size_t
lsblk_find_by_registration(
	const struct lsblk_list *list,
	uint32_t registration)
{
	size_t i;

	/* Looks through the records the kernel described. */
	for (i = 0; i < list->count; i++) {
		if ((list->devices[i].known & LSBLK_KNOWN_GEOMETRY) == 0)
			continue;
		if (list->devices[i].registration == registration)
			return i;
	}

	/* No record has it. */
	return LSBLK_NO_PARENT;
}

/*
 * Finds the record whose name is a field of name_size bytes that may lack a NUL, or LSBLK_NO_PARENT.
 */
static size_t
lsblk_find_by_name(
	const struct lsblk_list *list,
	const char *name,
	size_t name_size)
{
	size_t i;

	/* Looks for the same name, cut at the end of the field. */
	for (i = 0; i < list->count; i++) {
		if (strncmp(list->devices[i].name, name, name_size) == 0)
			return i;
	}

	/* No record has it. */
	return LSBLK_NO_PARENT;
}

/*
 * Copies at most source_size bytes of a string and always terminates the copy.
 */
static void
lsblk_copy_string(
	char *destination,
	size_t destination_size,
	const char *source,
	size_t source_size)
{
	size_t length;

	/* Takes the string up to its NUL or the end of the field. */
	length = strnlen(source, source_size);
	if (length >= destination_size)
		length = destination_size - 1U;

	/* Copies and terminates. */
	memcpy(destination, source, length);
	destination[length] = '\0';
}

/*
 * Multiplies two numbers; a product that does not fit in 64 bits is the largest 64-bit number.
 */
static uint64_t
lsblk_multiply_saturating(
	uint64_t left,
	uint64_t right)
{
	/* Compares against the quotient so that no overflow happens. */
	if (left != 0 && right > UINT64_MAX / left)
		return UINT64_MAX;

	/* Succeeded: the product fits. */
	return left * right;
}

/*
 * Reads the kernel's public block table into a new array of entries, or
 * leaves it empty when the node or request is unavailable.
 */
static int
lsblk_read_block_table(
	struct system_block_info **entries,
	size_t *count)
{
	struct system_block_info query;
	struct system_block_info *array;
	struct system_block_info *grown;
	size_t used;
	size_t capacity;
	size_t next_capacity;
	uint32_t index;
	unsigned int gaps;
	int descriptor;
	int status;

	/* Starts empty for every early exit. */
	*entries = NULL;
	*count = 0U;

	/* Opens the system control device. */
	descriptor = open(LSBLK_SYSTEM_NODE, O_RDONLY);
	if (descriptor < 0)
		return 0;

	/* Walks indices 0, 1, 2, ... until ENOENT or an older kernel's ENOTTY. */
	array = NULL;
	used = 0U;
	capacity = 0U;
	gaps = 0U;
	for (index = 0U; index < LSBLK_TABLE_MAX; index++) {
		memset(&query, 0, sizeof(query));
		query.index = index;
		query.version = KERN_SYSTEM_BLOCK_VERSION;
		query.struct_size = sizeof(query);

		status = ioctl(descriptor, KERN_SYSTEM_GET_BLOCK, &query);
		if (status < 0) {
			if (errno == ENXIO && gaps < LSBLK_TABLE_GAP_MAX) {
				gaps++;
				continue;
			}
			break;
		}

		/* Grows the array on demand. */
		if (used == capacity) {
			next_capacity = (capacity == 0U) ? LSBLK_CAPACITY_FIRST : capacity * 2U;
			grown = realloc(array, next_capacity * sizeof(*array));
			if (grown == NULL) {
				free(array);
				close(descriptor);
				return ENOMEM;
			}
			array = grown;
			capacity = next_capacity;
		}

		array[used++] = query;
	}

	/* Closes the system control device. */
	close(descriptor);

	*entries = array;
	*count = used;

	/* Succeeded: returns any entries collected. */
	return 0;
}

#if KERN_UAPI_HOST_LIBC

/*
 * Gives no entries: a host C library has no hw.diskstats to read.
 */
static int
lsblk_read_diskstats(
	struct disk_stats_entry **entries,
	size_t *count)
{
	/* Reports an empty list. */
	*entries = NULL;
	*count = 0;

	/* Succeeded: nothing to read. */
	return 0;
}

#else

/*
 * Reads hw.diskstats into a new array of entries, or no entries when it cannot be read.
 */
static int
lsblk_read_diskstats(
	struct disk_stats_entry **entries,
	size_t *count)
{
	static const int name[2] = { CTL_HW, HW_DISKSTATS };
	const struct disk_stats_header *header;
	unsigned char *bytes;
	struct disk_stats_entry *copy;
	size_t length;
	size_t available;
	size_t index;
	int status;

	/* Starts with an empty list for every way out. */
	*entries = NULL;
	*count = 0;

	/* Asks for the length of the list. */
	length = 0;
	status = sysctl(name, 2, NULL, &length, NULL, 0);
	if (status != 0 && length == 0)
		return 0;

	/* Leaves room for disks that appear before the list is read. */
	length += LSBLK_DISKSTATS_SPARE * sizeof(struct disk_stats_entry);
	bytes = calloc(1, length);
	if (bytes == NULL)
		return ENOMEM;

	/* Reads the list. */
	status = sysctl(name, 2, bytes, &length, NULL, 0);
	if (status != 0 || length < sizeof(*header)) {
		free(bytes);
		return 0;
	}

	/* Accepts only the layout this program knows. */
	header = (const struct disk_stats_header *)bytes;
	if (header->version != DISK_STATS_VERSION ||
	    header->element_size != sizeof(struct disk_stats_entry) ||
	    header->struct_size < sizeof(*header) ||
	    header->struct_size > length) {
		free(bytes);
		return 0;
	}

	/* Counts the entries that lie within what was read. */
	available = (length - header->struct_size) / sizeof(struct disk_stats_entry);
	if (header->count < available)
		available = header->count;
	if (available == 0) {
		free(bytes);
		return 0;
	}

	/* Copies the entries to an array aligned for them. */
	copy = malloc(available * sizeof(*copy));
	if (copy == NULL) {
		free(bytes);
		return ENOMEM;
	}

	for (index = 0; index < available; index++)
		memcpy(&copy[index], bytes + header->struct_size + index * sizeof(*copy), sizeof(*copy));

	/* Hands the copy over and frees the raw bytes. */
	free(bytes);
	*entries = copy;
	*count = available;

	/* Succeeded: the entries of the disks. */
	return 0;
}

#endif

/*
 * Reads the kernel's mount table into a new query, or leaves it NULL when it cannot be read.
 */
static int
lsblk_read_mounts(
	struct kern_mount_query **query)
{
	struct kern_mount_query *result;
	int descriptor;
	int status;

	/* Starts without a table for every way out. */
	*query = NULL;

	/* Allocates room for the most mounts the kernel keeps. */
	result = calloc(1, sizeof(*result) + KERN_MOUNT_INFO_MAX * sizeof(result->entries[0]));
	if (result == NULL)
		return ENOMEM;

	result->version = KERN_MOUNT_INFO_VERSION;
	result->struct_size = sizeof(*result);
	result->capacity = KERN_MOUNT_INFO_MAX;

	/* Opens the system node. */
	descriptor = open(LSBLK_SYSTEM_NODE, O_RDONLY);
	if (descriptor < 0) {
		free(result);
		return 0;
	}

	/* Asks it for the table. */
	status = ioctl(descriptor, KERN_SYSTEM_GET_MOUNTS, result);
	close(descriptor);
	if (status < 0) {
		free(result);
		return 0;
	}

	/* Never trusts a count larger than the room given. */
	if (result->count > result->capacity)
		result->count = result->capacity;
	*query = result;

	/* Succeeded: the table. */
	return 0;
}

/*
 * Compares two children by where they start, or by name when they do not both have a start.
 */
static int
lsblk_compare_children(
	const struct lsblk_list *list,
	size_t left,
	size_t right)
{
	const struct lsblk_device *left_device;
	const struct lsblk_device *right_device;
	int difference;

	/* Orders by the first sector when the kernel gave both. */
	left_device = &list->devices[left];
	right_device = &list->devices[right];
	if ((left_device->known & LSBLK_KNOWN_GEOMETRY) != 0 &&
	    (right_device->known & LSBLK_KNOWN_GEOMETRY) != 0) {
		if (left_device->start < right_device->start)
			return -1;
		if (left_device->start > right_device->start)
			return 1;
	}

	/* Orders by name otherwise, and when the starts are the same. */
	difference = lsblk_name_compare(left_device->name, right_device->name);

	/* Succeeded: the order of the two. */
	return difference;
}

/*
 * Inserts an index into an array of count indexes that is sorted by name, or by start for children.
 */
static void
lsblk_insert_sorted(
	const struct lsblk_list *list,
	size_t *indexes,
	size_t count,
	size_t index,
	int children)
{
	size_t position;
	int difference;

	/* Moves later entries up until the place of the new index is found. */
	position = count;
	while (position > 0) {
		if (children != 0)
			difference = lsblk_compare_children(list, index, indexes[position - 1U]);
		else
			difference = lsblk_name_compare(list->devices[index].name, list->devices[indexes[position - 1U]].name);
		if (difference >= 0)
			break;

		indexes[position] = indexes[position - 1U];
		position--;
	}

	/* Puts the index in its place. */
	indexes[position] = index;
}
