/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lines of the times of a page's loading (base/watch.h).
 */

#include "base/watch.h"
#include "base/base.h"
#include "base/thread.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest line written, with its NUL (a longer one is cut). */
#define WATCH_LINE_MAX	512U

/* The one reading of the environment. */
static struct wb_once watch_once = WB_ONCE_INIT;

/* Whether the lines are asked for: written by the reading of the environment, never changed after. */
static int watch_asked;

static void watch_read(void *argument);

/*
 * Tells whether the lines are asked for.
 */
int
wb_watch_on(void)
{
	/* The environment, read by the first caller. */
	wb_once_run(&watch_once, watch_read, NULL);
	return watch_asked;
}

/*
 * Writes one line to standard error.
 */
void
wb_watch_line(
	const char *format,
	...)
{
	char line[WATCH_LINE_MAX];
	va_list arguments;
	size_t length;
	int asked;

	/* Nothing is written unless asked for. */
	asked = wb_watch_on();
	if (!asked)
		return;

	/* The line: its head, its own text (cut where it is too long) and its end. */
	(void)snprintf(line, sizeof(line), "ZBROWSER WATCH ");
	length = strlen(line);
	va_start(arguments, format);
	(void)vsnprintf(line + length, sizeof(line) - length - 1U, format, arguments);
	va_end(arguments);
	length = strlen(line);
	line[length] = '\n';

	/* One call writes it, so that the lines of several threads do not mix. */
	(void)fwrite(line, 1, length + 1U, stderr);
}

/* Reads the environment (wb_once_run of wb_watch_on's). */
static void
watch_read(
	void *argument)
{
	const char *value;

	UNUSED_PARAMETER(argument);

	/* Set and not empty asks for the lines. */
	value = getenv("BROWSER_WATCH");
	if (value != NULL && value[0] != '\0')
		watch_asked = 1;
}
