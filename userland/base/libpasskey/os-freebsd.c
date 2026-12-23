/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libpasskey's operating system layer on FreeBSD (os.h): the security keys
 * u2f(4) makes, /dev/u2f/N.
 *
 * u2f(4) attaches only to a security key, so a node there is a key's.  It
 * has no raw HID requests, so a key's name and vendor are not known.  A
 * node is open by one program at a time, so the keys are listed by their
 * names without opening them, and a key in use is still listed (opening it
 * gives EBUSY).  Input reports are read as os-posix.c reads them; an output
 * report is written without the report ID's byte, which u2f(4) refuses.
 * The smart card functions are os-no-card.c's (none is read on FreeBSD).
 */

#include "os.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Where the nodes are, and the name a key is given. */
#define OS_DIRECTORY	"/dev/u2f"
#define OS_KEY_NAME	"Security key"

static int os_is_unit(const char *name);
static int os_write(void *context, const uint8_t *report, size_t size);

/*
 * Lists the security keys: at most capacity of them in devices, their
 * number in *count.  A system with no /dev/u2f has none.  Returns 0, or an
 * errno value when the nodes cannot be looked at.
 */
int
pk_os_list(
	struct pk_os_device *devices,
	size_t capacity,
	size_t *count)
{
	struct pk_os_device *device;
	struct dirent *entry;
	DIR *directory;
	int written;
	int unit;

	/* None yet; the nodes' directory, made with the first key. */
	*count = 0U;
	directory = opendir(OS_DIRECTORY);
	if (directory == NULL) {
		if (errno == ENOENT)
			return 0;

		return errno;
	}

	/* Each node, by its name alone, while there is room. */
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL || *count == capacity)
			break;
		unit = os_is_unit(entry->d_name);
		if (!unit)
			continue;
		device = &devices[*count];
		memset(device, 0, sizeof(*device));
		written = snprintf(device->path, sizeof(device->path), "%s/%s", OS_DIRECTORY, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(device->path))
			continue;
		(void)snprintf(device->name, sizeof(device->name), "%s", OS_KEY_NAME);
		(*count)++;
	}

	/* Succeeded: the directory closed. */
	(void)closedir(directory);
	return 0;
}

/*
 * Opens a key's node and gives its report functions in *io (grab is not
 * needed: u2f(4) lets one program open a key, and ignores it).  Returns 0,
 * or an errno value (EBUSY while another program holds the key).
 */
int
pk_os_open(
	struct pk_os_hid *handle,
	const char *path,
	int grab,
	struct pk_hid_io *io)
{
	int descriptor;
	int compared;
	int unit;

	/* A key's node is one of u2f(4)'s; anything else is not written to. */
	(void)grab;
	handle->descriptor = -1;
	compared = strncmp(path, OS_DIRECTORY "/", sizeof(OS_DIRECTORY));
	if (compared != 0)
		return ENODEV;
	unit = os_is_unit(path + sizeof(OS_DIRECTORY));
	if (!unit)
		return ENODEV;

	/* The node, read and written without waiting (poll() waits). */
	descriptor = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	/* Succeeded: the report functions on the node, with this system's write. */
	handle->descriptor = descriptor;
	pk_os_posix_io(handle, io);
	io->write = os_write;
	return 0;
}

/*
 * Counts the keys' nodes the caller has no permission to read and write, in
 * *count.  Returns 0, or an errno value when the nodes cannot be looked at.
 */
int
pk_os_blocked(
	size_t *count)
{
	struct dirent *entry;
	DIR *directory;
	char path[PK_OS_PATH_MAX];
	int written;
	int allowed;
	int unit;

	/* None yet; the nodes' directory, made with the first key. */
	*count = 0U;
	directory = opendir(OS_DIRECTORY);
	if (directory == NULL) {
		if (errno == ENOENT)
			return 0;

		return errno;
	}

	/* Each node, asked of without opening it (an open would take the key). */
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		unit = os_is_unit(entry->d_name);
		if (!unit)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", OS_DIRECTORY, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		allowed = access(path, R_OK | W_OK);
		if (allowed != 0 && errno == EACCES)
			(*count)++;
	}

	/* Succeeded: the directory closed. */
	(void)closedir(directory);
	return 0;
}

/* Tells whether a name is a unit number's, as u2f(4) names its nodes: 1 or 0. */
static int
os_is_unit(
	const char *name)
{
	size_t index;

	/* A name of nothing is no number. */
	if (name[0] == '\0')
		return 0;

	/* Every byte a digit. */
	for (index = 0U; name[index] != '\0'; index++) {
		/* Anything else ends the question. */
		if (name[index] < '0' || name[index] > '9')
			return 0;
	}

	/* Succeeded: a unit number. */
	return 1;
}

/* Sends one output report, without the report ID's byte that leads it. */
static int
os_write(
	void *context,
	const uint8_t *report,
	size_t size)
{
	struct pk_os_hid *handle;
	ssize_t written;

	/* The report ID's byte comes first; there is a report after it. */
	if (size < 2U)
		return EINVAL;

	/* The report alone, in one write of its size. */
	handle = context;
	written = write(handle->descriptor, report + 1, size - 1U);
	if (written < 0)
		return errno;
	if ((size_t)written != size - 1U)
		return EIO;

	/* Succeeded. */
	return 0;
}
