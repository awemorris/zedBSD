/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * When syslogd makes the log files durable.
 *
 * The daemon writes its files as lines arrive (the kernel log every few
 * seconds) but flushes them to the disk (fsync) only when the lines just
 * written must survive a sudden stop: a message of priority critical or more
 * urgent, a kernel panic line, and the last write before the daemon exits.  Every other line may wait for the file
 * system's own commit, so a log that is only appended to does not make the
 * file system commit its journal every interval; on a slow or small-cache
 * device (a USB memory) that commit costs seconds and starves reads.  The
 * price is that, on a power cut, ordinary lines newer than the file system's
 * commit interval can be lost.
 *
 * The functions here only decide; they touch no file.
 */

#ifndef USERLAND_BASE_SYSLOGD_SYSLOGD_POLICY_H
#define USERLAND_BASE_SYSLOGD_SYSLOGD_POLICY_H

#include <stddef.h>
#include <string.h>
#include <syslog.h>

/* The priority given for a line that carries none. */
#define SYSLOGD_PRIORITY_NONE (-1)

/*
 * Tells whether the lines just written must be flushed to the disk.
 *
 * priority is the syslog priority of the line (facility bits are ignored), or
 * SYSLOGD_PRIORITY_NONE when it has none; panic_line is nonzero for a kernel
 * panic line; shutting_down is nonzero for the final write before the daemon
 * exits.  Returns 1 to flush and 0 to leave it to the file system.
 */
static inline int
syslogd_fsync_needed(
	int priority,
	int panic_line,
	int shutting_down)
{
	/* The last write before the exit is always made durable. */
	if (shutting_down)
		return 1;

	/* A kernel panic line is the last thing a stopped machine may say. */
	if (panic_line)
		return 1;

	/* A line without a priority is an ordinary one. */
	if (priority < 0)
		return 0;

	/* Critical, alert and emergency have severities up to LOG_CRIT. */
	if ((priority & LOG_PRIMASK) <= LOG_CRIT)
		return 1;

	/* Everything else waits for the file system's commit. */
	return 0;
}

/*
 * Reads the priority of a received message.
 *
 * A message from syslog() begins with "<number>" (facility and severity).
 * Returns the number, or SYSLOGD_PRIORITY_NONE when the text has no such
 * prefix, the number has no digits, or it does not fit.
 */
static inline int
syslogd_message_priority(
	const char *text,
	size_t length)
{
	size_t index;
	int value;

	/* Needs "<", at least one digit and ">". */
	if (length < 3U || text[0] != '<')
		return SYSLOGD_PRIORITY_NONE;

	/* Reads the digits; a number past the facility range is not a priority. */
	value = 0;
	for (index = 1U; index < length && text[index] >= '0' && text[index] <= '9'; index++) {
		value = value * 10 + (text[index] - '0');
		if (value > 1023)
			return SYSLOGD_PRIORITY_NONE;
	}
	if (index == 1U || index >= length || text[index] != '>')
		return SYSLOGD_PRIORITY_NONE;

	/* Succeeded: the number between the brackets. */
	return value;
}

/*
 * Tells whether a line of kernel log text is a panic line.
 *
 * The kernel records its fatal stops as "kernel panic: <reason>" and
 * "fatal: <site>: <reason>" at the start of a line.
 */
static inline int
syslogd_panic_line(
	const char *line,
	size_t length)
{
	static const char panic_prefix[] = "kernel panic: ";
	static const char fatal_prefix[] = "fatal: ";

	if (length >= sizeof(panic_prefix) - 1U &&
	    memcmp(line, panic_prefix, sizeof(panic_prefix) - 1U) == 0)
		return 1;
	if (length >= sizeof(fatal_prefix) - 1U &&
	    memcmp(line, fatal_prefix, sizeof(fatal_prefix) - 1U) == 0)
		return 1;

	/* Not a panic line. */
	return 0;
}

/*
 * Tells whether any line of a block of kernel log text is a panic line.
 *
 * The block is a sequence of lines ended by newlines; the last may lack one.
 */
static inline int
syslogd_kernel_text_has_panic(
	const char *text,
	size_t length)
{
	size_t start;
	size_t end;

	/* Looks at each line from its first byte to its newline. */
	start = 0U;
	while (start < length) {
		end = start;
		while (end < length && text[end] != '\n')
			end++;
		if (syslogd_panic_line(text + start, end - start))
			return 1;
		start = end + 1U;
	}

	/* No line is a panic line. */
	return 0;
}

#endif
