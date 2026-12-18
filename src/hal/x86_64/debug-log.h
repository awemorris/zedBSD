/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The HAL's diagnostic lines.
 *
 * A line that tells how the HAL went about its work (a table it read, a
 * window it measured, one of many per-CPU results) is logged with
 * amd64_hal_debugf().  It is kept in the log and written to the debug port as
 * every line is, and is drawn on the screen only when the boot parameter
 * kmsg.debug= names the class hal (or all, or kmsg=console).  What a person
 * at the machine needs without asking for it -- the start and the end of the
 * HAL, a summary, a failure, a feature given up -- is printed with
 * hal_printf(), which always draws.
 */

#ifndef KERN_HAL_AMD64_DEBUG_LOG_H
#define KERN_HAL_AMD64_DEBUG_LOG_H

/*
 * Logs one diagnostic line (hal_printf() conversions, at most 255 bytes).
 * Usable wherever hal_printf() is, except in an NMI or a fatal stop.
 */
void
amd64_hal_debugf(
	const char *format,
	...)
__attribute__((format(printf, 1, 2)));

#endif
