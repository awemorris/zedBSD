/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libpasskey's operating system layer on Linux (ws161-p004; os.h): the raw
 * HID nodes /dev/hidrawN.
 *
 * A node is a security key's when its report descriptor's first
 * application collection is FIDO's CTAPHID (descriptor.c).  Linux has no
 * grab: the key is shared with the other programs that opened it, which
 * CTAPHID's channels keep apart.  The reports go through os-posix.c.  The
 * smart card functions are os-no-card.c's (none is read on Linux).
 */

#include "os.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/hidraw.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* Where the nodes are, and the start of their names. */
#define OS_DIRECTORY	"/dev"
#define OS_PREFIX	"hidraw"

/* Where sysfs tells of the same nodes, and the longest report descriptor. */
#define OS_SYSFS_DIRECTORY	"/sys/class/hidraw"
#define OS_SYSFS_DESCRIPTOR_MAX	4096U

static int os_probe(const char *path, struct pk_os_device *device);
static int os_is_key(int descriptor);
static int os_sysfs_is_key(const char *name);

/*
 * Lists the security keys: at most capacity of them in devices, their
 * number in *count.  Returns 0, or an errno value when the nodes cannot
 * be looked at.
 */
int
pk_os_list(
	struct pk_os_device *devices,
	size_t capacity,
	size_t *count)
{
	struct dirent *entry;
	DIR *directory;
	char path[PK_OS_PATH_MAX];
	int compared;
	int written;
	int error;

	/* None yet; the nodes' directory. */
	*count = 0U;
	directory = opendir(OS_DIRECTORY);
	if (directory == NULL)
		return errno;

	/* Each raw node that is a key's, while there is room. */
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL || *count == capacity)
			break;
		compared = strncmp(entry->d_name, OS_PREFIX, sizeof(OS_PREFIX) - 1U);
		if (compared != 0)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", OS_DIRECTORY, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		error = os_probe(path, &devices[*count]);
		if (error == 0)
			(*count)++;
	}

	/* Succeeded: the directory closed. */
	(void)closedir(directory);
	return 0;
}

/*
 * Opens a key's node and gives its report functions in *io (grab is not
 * possible on Linux and is ignored).  Returns 0, or an errno value.
 */
int
pk_os_open(
	struct pk_os_hid *handle,
	const char *path,
	int grab,
	struct pk_hid_io *io)
{
	int descriptor;
	int key;

	/* The node, read and written without waiting (poll() waits). */
	(void)grab;
	handle->descriptor = -1;
	descriptor = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	/* A key's. */
	key = os_is_key(descriptor);
	if (!key) {
		(void)close(descriptor);
		return ENODEV;
	}

	/* Succeeded: the report functions on the node. */
	handle->descriptor = descriptor;
	pk_os_posix_io(handle, io);
	return 0;
}

/*
 * Counts the keys' nodes the caller has no permission to open, in *count.
 * A node that cannot be opened is a key's when the report descriptor sysfs
 * shows for it is FIDO's; one that cannot be told is not counted.  Returns
 * 0, or an errno value when the nodes cannot be looked at.
 */
int
pk_os_blocked(
	size_t *count)
{
	struct dirent *entry;
	DIR *directory;
	char path[PK_OS_PATH_MAX];
	int descriptor;
	int compared;
	int written;
	int key;

	/* None yet; the nodes' directory. */
	*count = 0U;
	directory = opendir(OS_DIRECTORY);
	if (directory == NULL)
		return errno;

	/* Each raw node, opened as the listing opens it. */
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		compared = strncmp(entry->d_name, OS_PREFIX, sizeof(OS_PREFIX) - 1U);
		if (compared != 0)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", OS_DIRECTORY, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;

		/* One that opens is not held back from the caller. */
		descriptor = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (descriptor >= 0) {
			(void)close(descriptor);
			continue;
		}

		/* A refusal for want of permission counts when the node is a key's. */
		if (errno != EACCES)
			continue;
		key = os_sysfs_is_key(entry->d_name);
		if (key)
			(*count)++;
	}

	/* Succeeded: the directory closed. */
	(void)closedir(directory);
	return 0;
}

/*
 * Tells whether a node is a key's, filling device when it is.  Returns 0,
 * ENODEV for another device's node, or an errno value.
 */
static int
os_probe(
	const char *path,
	struct pk_os_device *device)
{
	struct hidraw_devinfo info;
	char name[PK_OS_NAME_MAX];
	int descriptor;
	int result;
	int key;
	int error;

	/* The node, only to ask it. */
	descriptor = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	/* A key's. */
	key = os_is_key(descriptor);
	if (!key) {
		(void)close(descriptor);
		return ENODEV;
	}

	/* Its vendor and product. */
	result = ioctl(descriptor, HIDIOCGRAWINFO, &info);
	if (result < 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* Its name (none when the device gave none). */
	memset(name, 0, sizeof(name));
	result = ioctl(descriptor, HIDIOCGRAWNAME(sizeof(name) - 1U), name);
	if (result < 0)
		name[0] = '\0';
	(void)close(descriptor);

	/* Succeeded: the key. */
	(void)snprintf(device->path, sizeof(device->path), "%s", path);
	(void)snprintf(device->name, sizeof(device->name), "%s", name);
	device->vendor = (uint16_t)info.vendor;
	device->product = (uint16_t)info.product;
	return 0;
}

/* Tells whether an open node's report descriptor is a key's: 1 or 0. */
static int
os_is_key(
	int descriptor)
{
	struct hidraw_report_descriptor report;
	int size;
	int result;
	int key;

	/* The descriptor's size, then the descriptor. */
	result = ioctl(descriptor, HIDIOCGRDESCSIZE, &size);
	if (result < 0 || size <= 0 || size > HID_MAX_DESCRIPTOR_SIZE)
		return 0;
	memset(&report, 0, sizeof(report));
	report.size = (uint32_t)size;
	result = ioctl(descriptor, HIDIOCGRDESC, &report);
	if (result < 0)
		return 0;

	/* FIDO's first application collection. */
	key = pk_os_descriptor_is_fido(report.value, report.size);
	return key;
}

/*
 * Tells whether the report descriptor sysfs shows for a node, which anyone
 * may read, is a key's: 1, or 0 when it is not or cannot be read.
 */
static int
os_sysfs_is_key(
	const char *name)
{
	uint8_t report[OS_SYSFS_DESCRIPTOR_MAX];
	char path[PK_OS_PATH_MAX * 2U];
	size_t size;
	ssize_t got;
	int descriptor;
	int written;
	int key;

	/* The node's report descriptor in sysfs. */
	written = snprintf(path, sizeof(path), "%s/%s/device/report_descriptor", OS_SYSFS_DIRECTORY, name);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;
	descriptor = open(path, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return 0;

	/* All of it, or as much as a descriptor can be. */
	size = 0U;
	while (size < sizeof(report)) {
		got = read(descriptor, report + size, sizeof(report) - size);

		/* A signal reads again; any other failure leaves the node untold. */
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			(void)close(descriptor);
			return 0;
		}

		/* The end. */
		if (got == 0)
			break;
		size += (size_t)got;
	}
	(void)close(descriptor);

	/* FIDO's first application collection. */
	key = pk_os_descriptor_is_fido(report, size);
	return key;
}
