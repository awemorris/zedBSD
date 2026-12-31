/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The two lines the kernel says first: the system's release and its
 * copyright, with an empty line before them.
 *
 * A hardware layer whose console is up before the kernel's log draws them
 * with kern_boot_banner_for_hal(), which records that it did; the kernel
 * then takes them into the log for dmesg only.  Where no hardware layer did,
 * the kernel writes them itself.  Every function here may be called before
 * there is a heap, a lock or a CPU's private state.
 */

#ifndef KERN_BOOT_BANNER_H
#define KERN_BOOT_BANNER_H

#include <stddef.h>

/* Reports the text of the banner. */
const char *
kern_boot_banner(void);

/* The most bytes of the banner's line of the system's name, with its NUL. */
#define KERN_BOOT_BANNER_LINE_MAX 128U

/* Copies the banner's line of the system's name and release; returns its length. */
size_t
kern_boot_banner_line(
	char *line,
	size_t size);

/* Reports the text for the hardware layer that is about to draw it. */
const char *
kern_boot_banner_for_hal(void);

/* Reports whether a hardware layer drew the banner. */
int
kern_boot_banner_drawn(void);

/* Writes the release a version belongs to: what comes before its second point. */
void
kern_boot_banner_release(
	const char *version,
	char *release,
	size_t size);

#endif
