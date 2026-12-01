/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The three functions the files shared with mikuterm's RDP tab ask of the program
 * that links them.  DisplaySink has no terminal, no stored passwords and no log
 * file, so each is the smallest thing that satisfies the caller.
 */

#include "userland/desktop/terminal/terminal.h"

#include "apps/mikuterm-common/mikuterm.h"

#include <android/log.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

/* The tag the program's lines carry in the system's log. */
#define GLUE_LOG_TAG	"displaysink"

/*
 * Writes one diagnostic line of the shared files to the system's log.
 */
void
mikuterm_log(
	const char *format,
	...)
{
	va_list arguments;

	/* A line to write. */
	if (format == NULL)
		return;

	/* Hands the line to the system's log. */
	va_start(arguments, format);
	__android_log_vprint(ANDROID_LOG_INFO, GLUE_LOG_TAG, format, arguments);
	va_end(arguments);
}

/*
 * Does nothing: the picture is the whole screen and Android draws no mouse cursor.
 */
void
terminal_window_set_cursor_hidden(
	struct terminal_window *window,
	int hidden)
{
	/* Nothing to hide. */
	(void)window;
	(void)hidden;
}

/*
 * Does nothing: the program keeps no password for the connection to forget.
 */
void
mikuterm_rdp_password_forget(
	const char *host,
	uint16_t port,
	const char *user)
{
	/* Nothing was kept. */
	(void)host;
	(void)port;
	(void)user;
}
