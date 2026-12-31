/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of the loader's first screen: the banner that says what the
 * machine is, the notices, what is about to be started and the hint of the
 * keys.  The rows are plain text; the caller draws them.
 */

#ifndef ZBL_START_SCREEN_H
#define ZBL_START_SCREEN_H

#include <stddef.h>
#include <stdint.h>

#include "text-screen.h"

/* The most rows of the first screen, and the banner's first row. */
#define ZBL_START_ROWS		18U
#define ZBL_START_BANNER	2U

/* What the first screen says; a NULL or empty text, a memory of 0 and a NULL ethernet are not known. */
struct zbl_start_facts {
	const char *maker;
	const char *product;
	const char *cpu;
	const char *version;
	uint64_t memory_megabytes;
	const uint8_t *ethernet;
	const char *notices[2];
	const char *device;
	const char *file;
	const char *args;
};

/* The rows of the first screen; the last one is where the dots go. */
struct zbl_start_screen {
	unsigned count;
	char lines[ZBL_START_ROWS][ZBL_TEXT_COLUMNS + 1U];
};

void zbl_start_screen_make(struct zbl_start_screen *screen, const struct zbl_start_facts *facts, unsigned columns);

/* Words what is started, as "Boot device: DEVICE  File and args: FILE ARGS"; cut to size. */
void zbl_start_boot_line(char *line, size_t size, const char *device, const char *file, const char *args);

/* Shortens a processor's name in place: no marks of trade, no clock, no spaces in a row. */
void zbl_start_cpu_shorten(char *name);

#endif
