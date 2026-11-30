/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whether the Welcome offers "Install to this PC".
 *
 * The ordinary image (the one written to a USB drive or an SD card) boots
 * with a UFS partition labelled zedBSD-root as its root, as an installed
 * system does, so the root's type cannot tell the two apart; the disk the
 * root is on can: the image's medium is a removable disk (the kernel flags
 * USB mass storage, UAS and SD/MMC disks removable), an installed system's
 * disk is an internal one (NVMe, SATA).  The installer's helper reads that
 * flag from the block device as root and calls the disk the running system
 * uses "live" (a refusal of a target, not a test of what the system runs
 * from).  Settings is not root and the block devices are, so it reads what
 * anyone may: the mount table (the root's device) and sysctl hw.diskstats
 * (each whole disk and its removable flag).  A root with no disk of its
 * own, the file-backed overlay of the loopback image, runs from an image
 * file and counts as the install image.  A system installed on a USB
 * drive still offers it; installing from there to the PC's disk is a thing
 * a person may mean (SATA and NVMe are internal; an SD card or eMMC the
 * kernel flags removable offers it too).
 *
 * The offer needs the installer too: its program and klsudo, which starts
 * it as App Home's Installer entry does.  Only zedBSD has the mount table
 * and the installer; Settings built for another system never offers it.
 */

#include "settings.h"

#include "userland/desktop/paths.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if !defined(__linux__) && !defined(__FreeBSD__)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <uapi/mountinfo.h>
#include <uapi/sysctl.h>
#endif

/* The program klsudo starts for the installer's admin action, and klsudo itself. */
#define MEDIA_INSTALLER		KEILAND_BINDIR "/installer"
#define MEDIA_KLSUDO		KEILAND_BINDIR "/klsudo"

/* The type the kernel names the overlay root of the loopback image. */
#define MEDIA_OVERLAY_TYPE	"overlay"

static int media_from_removable(void);

/*
 * Tells whether the Welcome offers the installer: it and klsudo are
 * installed, and the system runs from install media (a removable disk or
 * an image file).  Returns 1 when it does, else 0 (a system that cannot be
 * read counts as installed).
 */
int
se_install_offered(void)
{
	int status;

	/* The program the button starts, and klsudo that asks the person to allow it. */
	status = access(MEDIA_INSTALLER, X_OK);
	if (status != 0)
		return 0;
	status = access(MEDIA_KLSUDO, X_OK);
	if (status != 0)
		return 0;

	/* Only a system running from install media. */
	return media_from_removable();
}

#if defined(__linux__) || defined(__FreeBSD__)

/* Settings of another system has no install media. */
static int
media_from_removable(void)
{
	/* No mount table of zedBSD's. */
	return 0;
}

#else

static int media_root(char *source, size_t size, int *image);
static int media_disk_removable(const char *source);
static int media_partition_of(const char *source, const char *disk);

/*
 * Tells whether the root is on a removable disk, or is an image file's
 * overlay.  Returns 0 when it is on another disk or cannot be read.
 */
static int
media_from_removable(void)
{
	char source[KERN_MOUNT_INFO_PATH_MAX + 1U];
	int image;
	int found;

	/* The root's device (or that it has none). */
	found = media_root(source, sizeof(source), &image);
	if (!found)
		return 0;

	/* An image file's overlay: install media. */
	if (image)
		return 1;

	/* The disk the root's partition is on, removable or not. */
	return media_disk_removable(source);
}

/*
 * Finds the root in the kernel's mount table.  Returns 1 when it is
 * there: with its device's name in source, or with image set for an
 * overlay with no device; 0 when the table cannot be read.
 */
static int
media_root(
	char *source,
	size_t size,
	int *image)
{
	struct kern_mount_query *query;
	const struct kern_mount_info *entry;
	unsigned index;
	int descriptor;
	int found;
	int status;

	/* Room for the whole table. */
	*image = 0;
	source[0] = '\0';
	query = calloc(1, sizeof(*query) + KERN_MOUNT_INFO_MAX * sizeof(query->entries[0]));
	if (query == NULL)
		return 0;
	query->version = KERN_MOUNT_INFO_VERSION;
	query->struct_size = sizeof(*query);
	query->capacity = KERN_MOUNT_INFO_MAX;

	/* The table, read once (anyone may read it, as df does). */
	descriptor = open("/dev/system", O_RDONLY | O_CLOEXEC);
	if (descriptor < 0) {
		free(query);
		return 0;
	}
	status = ioctl(descriptor, KERN_SYSTEM_GET_MOUNTS, query);
	(void)close(descriptor);
	if (status != 0) {
		free(query);
		return 0;
	}

	/* The entry mounted at "/". */
	found = 0;
	for (index = 0U; index < query->count && index < KERN_MOUNT_INFO_MAX; index++) {
		entry = &query->entries[index];
		if (strcmp(entry->target, "/") != 0)
			continue;
		found = 1;
		if (entry->device != 0U && entry->source[0] != '\0')
			(void)snprintf(source, size, "%.*s", (int)sizeof(entry->source), entry->source);
		else if (strncmp(entry->type, MEDIA_OVERLAY_TYPE, sizeof(entry->type)) == 0)
			*image = 1;
		else
			found = 0;
		break;
	}

	/* The table is not needed again. */
	free(query);

	/* Succeeded: whether the root was found. */
	return found;
}

/*
 * Tells whether a partition's whole disk is flagged removable in
 * hw.diskstats (the disk whose name is the longest the partition's starts
 * with).  Returns 0 when it is not, or the disks cannot be read.
 */
static int
media_disk_removable(
	const char *source)
{
	static const int name[2] = { CTL_HW, HW_DISKSTATS };
	const struct disk_stats_header *header;
	const struct disk_stats_entry *entry;
	const unsigned char *bytes;
	size_t length;
	size_t longest;
	unsigned index;
	int removable;
	int status;

	/* The length of the list, then the list. */
	length = 0U;
	status = sysctl(name, 2, NULL, &length, NULL, 0);
	if (status != 0 && length == 0U)
		return 0;
	length += 8U * sizeof(*entry);
	bytes = calloc(1, length);
	if (bytes == NULL)
		return 0;
	status = sysctl(name, 2, (void *)bytes, &length, NULL, 0);
	header = (const struct disk_stats_header *)bytes;
	if (status != 0 || length < sizeof(*header) || header->version != DISK_STATS_VERSION || header->element_size != sizeof(*entry)) {
		free((void *)bytes);
		return 0;
	}

	/* The whole disk the partition is on: the longest name that fits. */
	removable = 0;
	longest = 0U;
	for (index = 0U; index < header->count; index++) {
		if (header->struct_size + (size_t)(index + 1U) * sizeof(*entry) > length)
			break;
		entry = (const struct disk_stats_entry *)(bytes + header->struct_size + (size_t)index * sizeof(*entry));
		if (!media_partition_of(source, entry->name))
			continue;
		if (strlen(entry->name) <= longest)
			continue;
		longest = strlen(entry->name);
		removable = (entry->flags & DISK_STATS_REMOVABLE) != 0U;
	}

	/* The list is not needed again. */
	free((void *)bytes);

	/* Succeeded: whether that disk is removable. */
	return removable;
}

/* Tells whether a device is a disk or a partition of it: the disk's name, then nothing, or digits, or "p" and digits. */
static int
media_partition_of(
	const char *source,
	const char *disk)
{
	size_t length;

	/* The disk's name first. */
	length = strlen(disk);
	if (length == 0U || strncmp(source, disk, length) != 0)
		return 0;
	source += length;

	/* The disk itself. */
	if (source[0] == '\0')
		return 1;

	/* A partition's number, after the "p" of a name that ends in a digit (nvme0n1p3), else bare (sda2). */
	if (source[0] == 'p')
		source++;
	if (source[0] == '\0')
		return 0;
	while (source[0] >= '0' && source[0] <= '9')
		source++;
	return source[0] == '\0';
}

#endif
