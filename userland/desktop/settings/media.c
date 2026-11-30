/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whether the Welcome offers "Install to this PC".
 *
 * The ordinary image (the one written to a USB drive) boots with a
 * file-backed overlay as its root: the kernel stacks the image's own
 * read-only root and its data file and mounts the result at "/" (the
 * kernel's mount table names its type "overlay").  A system the installer
 * installed has a UFS volume on a disk as its root instead.  The mount
 * table is readable by anyone (df reads it), so the type of the root is
 * a signal that needs no privilege, unlike the block devices' flags that
 * the installer's helper reads as root.  The installer's own probe marks a
 * disk "live" for the disk the running system uses; that is a refusal of a
 * target, not a test of what the system runs from, so it is not used here.
 *
 * The offer needs the installer too: its program and klsudo, which starts
 * it as App Home's Installer entry does.  Only zedBSD has the mount table
 * and the installer; Settings built for another system never offers it.
 */

#include "settings.h"

#include "userland/desktop/paths.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if !defined(__linux__) && !defined(__FreeBSD__)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <uapi/mountinfo.h>
#endif

/* The program klsudo starts for the installer's admin action, and klsudo itself. */
#define MEDIA_INSTALLER		KEILAND_BINDIR "/installer"
#define MEDIA_KLSUDO		KEILAND_BINDIR "/klsudo"

/* The type the kernel names the overlay root of the install image. */
#define MEDIA_OVERLAY_TYPE	"overlay"

static int media_root_is_overlay(void);

/*
 * Tells whether the Welcome offers the installer: it and klsudo are
 * installed, and the system runs from its install image (an overlay root).
 * Returns 1 when it does, else 0 (a system that cannot be read counts as
 * installed).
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

	/* Only a system running from the install image. */
	return media_root_is_overlay();
}

#if defined(__linux__) || defined(__FreeBSD__)

/* Settings of another system has no install image. */
static int
media_root_is_overlay(void)
{
	/* No mount table of zedBSD's. */
	return 0;
}

#else

/*
 * Reads the kernel's mount table and tells whether the root's file system
 * is the overlay of the install image.  Returns 0 when the table cannot be
 * read or the root is anything else.
 */
static int
media_root_is_overlay(void)
{
	struct kern_mount_query *query;
	const struct kern_mount_info *entry;
	unsigned index;
	int descriptor;
	int found;
	int status;

	/* Room for the whole table. */
	query = calloc(1, sizeof(*query) + KERN_MOUNT_INFO_MAX * sizeof(query->entries[0]));
	if (query == NULL)
		return 0;
	query->version = KERN_MOUNT_INFO_VERSION;
	query->struct_size = sizeof(*query);
	query->capacity = KERN_MOUNT_INFO_MAX;

	/* The table, read once. */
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

	/* The entry mounted at "/": an overlay is the install image's. */
	found = 0;
	for (index = 0U; index < query->count && index < KERN_MOUNT_INFO_MAX; index++) {
		entry = &query->entries[index];
		if (strcmp(entry->target, "/") != 0)
			continue;
		if (strncmp(entry->type, MEDIA_OVERLAY_TYPE, sizeof(entry->type)) == 0)
			found = 1;
		break;
	}

	/* The table is not needed again. */
	free(query);

	/* Succeeded: whether the root is the overlay. */
	return found;
}

#endif
