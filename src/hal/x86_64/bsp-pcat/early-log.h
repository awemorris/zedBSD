/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copy of what the PC/AT early console printed.
 *
 * The early console draws on a screen the kernel's console takes over, and
 * the kernel's log does not see what it drew.  The console keeps a copy of
 * the characters in this form until the kernel publishes its own console; the
 * kernel reads the copy once, through the architecture handoff, and puts it
 * in its log.  The copy holds the first characters and counts the ones that
 * did not fit.  Pure code, shared with the host test.
 */

#ifndef KERN_HAL_AMD64_EARLY_LOG_H
#define KERN_HAL_AMD64_EARLY_LOG_H

#include <hal/types.h>

/* How many characters the copy keeps. */
#define PCAT_EARLY_LOG_BYTES 16384U

/*
 * The copy: the characters kept, always ending in a NUL, and the number of
 * the characters that did not fit.
 */
struct pcat_early_log {
	uint32_t used;
	uint32_t lost;
	char text[PCAT_EARLY_LOG_BYTES + 1U];
};

/*
 * Adds one character to the copy.  A NUL is not kept, because it would end
 * the text; a character that does not fit is counted.
 */
void
pcat_early_log_put(
	struct pcat_early_log *log,
	int character);

#endif
