/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of the loader's first screen: the banner that says what the
 * machine is, the notices and what is about to be started.  The rows are plain
 * text; the caller draws them, and adds under them what happens next.
 */

#ifndef ZBL_START_SCREEN_H
#define ZBL_START_SCREEN_H

#include <stddef.h>
#include <stdint.h>

#include "text-screen.h"

/* The most rows of the first screen, the one added under them included, and the banner's first row. */
#define ZBL_START_ROWS		15U
#define ZBL_START_BANNER	2U

/*
 * What the first screen says; a NULL or empty text, a memory of 0 and a NULL
 * ethernet are not known.  A usual start has neither a file nor arguments to
 * name.
 */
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

/* The rows of the first screen; before one is added, the last one says what is started. */
struct zbl_start_screen {
	unsigned count;
	char lines[ZBL_START_ROWS][ZBL_TEXT_COLUMNS + 1U];
};

void zbl_start_screen_make(struct zbl_start_screen *screen, const struct zbl_start_facts *facts, unsigned columns);

/* Adds one row under the others, cut at the columns; a screen that is full stays as it is. */
void zbl_start_screen_add(struct zbl_start_screen *screen, const char *text, unsigned columns);

/* Words what is started, as "Boot device: DEVICE  File and args: FILE ARGS"; cut to size. */
void zbl_start_boot_line(char *line, size_t size, const char *device, const char *file, const char *args);

/*
 * Words the command line's boot that starts file with args, where a plain boot
 * starts usual_file with usual_args, as "Evaluating: boot [FILE] [console]
 * [NAME=VALUE ...]"; cut to size.  The files are kernel paths from the top of
 * their volume.
 */
void zbl_start_evaluating_line(char *line, size_t size, const char *file, const char *args, const char *usual_file, const char *usual_args);

/* Shortens a processor's name in place: no marks of trade, no clock, no spaces in a row. */
void zbl_start_cpu_shorten(char *name);

#endif
