/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Installed version tag and install-medium detection for zedBSD: reads
 * /var/db/sysinst/version for tag= and checks whether the root file system
 * is on a removable disk or an image overlay.
 */

#include "userland/desktop/wayland/backend/backend-private.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <uapi/mountinfo.h>
#include <uapi/sysctl.h>
#include <unistd.h>

/* The sysinst version file and its read limits. */
#define INSTALL_VERSION_PATH	"/var/db/sysinst/version"
#define INSTALL_FILE_MAX	4096U
#define INSTALL_LINE_MAX	127U

/* The type the kernel names the overlay root of the loopback image. */
#define MEDIA_OVERLAY_TYPE	"overlay"

static void install_read_tag(const char *path, char *release, size_t size);
static int media_from_removable(void);
static int media_root(char *source, size_t size, int *image);
static int media_disk_removable(const char *source);
static int media_partition_of(const char *source, const char *disk);

/*
 * Reads the installed release tag and whether the system runs from
 * install media.  Returns 0, or EINVAL.
 */
int
kl_backend_install_read(
	struct kl_backend_install *install)
{
	int removable;

	/* Requires an output structure. */
	if (install == NULL)
		return EINVAL;

	/* Starts empty and reads both the tag and the medium flag. */
	memset(install, 0, sizeof(*install));
	install_read_tag(INSTALL_VERSION_PATH, install->release, sizeof(install->release));
	removable = media_from_removable();
	if (removable != 0)
		install->flags |= KL_BACKEND_INSTALL_MEDIUM;

	/* Succeeded. */
	return 0;
}

/* Reads the tag= line from a regular sysinst version file into release. */
static void
install_read_tag(
	const char *path,
	char *release,
	size_t size)
{
	char buffer[INSTALL_FILE_MAX];
	struct stat file_status;
	size_t total;
	size_t pos;
	size_t end;
	size_t len;
	size_t idx;
	ssize_t got;
	unsigned char byte;
	int descriptor;
	int status;
	int bad_line;

	/* Opens nonblocking and accepts only a regular file. */
	release[0] = '\0';
	descriptor = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return;
	status = fstat(descriptor, &file_status);
	if (status != 0 || !S_ISREG(file_status.st_mode)) {
		(void)close(descriptor);
		return;
	}

	/* Reads at most INSTALL_FILE_MAX bytes. */
	total = 0U;
	while (total < INSTALL_FILE_MAX) {
		got = read(descriptor, buffer + total, INSTALL_FILE_MAX - total);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			(void)close(descriptor);
			return;
		}
		if (got == 0)
			break;
		total += (size_t)got;
	}
	(void)close(descriptor);

	/* Scans line by line for a valid tag= entry. */
	pos = 0U;
	while (pos < total) {
		end = pos;
		while (end < total && buffer[end] != '\n')
			end++;
		if (end == total && total == INSTALL_FILE_MAX)
			break;

		/* Strips a trailing carriage return and bounds the line length. */
		len = end - pos;
		if (len > 0U && buffer[pos + len - 1U] == '\r')
			len--;
		if (len <= INSTALL_LINE_MAX && len > 4U && memcmp(buffer + pos, "tag=", 4U) == 0) {
			bad_line = 0;
			for (idx = 4U; idx < len; idx++) {
				byte = (unsigned char)buffer[pos + idx];
				if (byte < 0x20U || byte == 0x7fU) {
					bad_line = 1;
					break;
				}
			}
			if (!bad_line && (len - 4U) < size) {
				memcpy(release, buffer + pos + 4U, len - 4U);
				release[len - 4U] = '\0';
				break;
			}
		}

		/* Advances past the line feed. */
		pos = end < total ? end + 1U : total;
	}
}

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
