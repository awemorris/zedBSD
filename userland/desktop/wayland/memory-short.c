/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the log says of the work the compositor put off for want of memory
 * (enum kwl_memory_short, kwl.h).  A kind is said when it first happens and
 * then each time its number has doubled, and all of them once more when the
 * compositor ends; nothing is said while none happened.  The lines carry no
 * time, and follow the rule of a secret's typing (input-secret.c): none is
 * written while one is typed, and what was counted meanwhile, up to the
 * first look after it, is left out of the numbers.
 */

#include "kwl.h"
#include "userland/desktop/portable.h"

#include <stdarg.h>
#include <stdio.h>
#include <syslog.h>

/* The kinds as the lines name them, in enum kwl_memory_short's order. */
static const char *const memory_short_names[KWL_SHORT_KINDS] = {
	"reset",
	"send",
	"receive",
	"poll",
	"accept",
	"input",
	"session"
};

static void memory_short_take(struct kwl_server *server, int secret);
static void memory_short_line(const char *format, ...) PORTABLE_PRINTF(1, 2);

/*
 * Says each kind of put-off work that is due for its line.  The event loop
 * calls it each pass; while nothing was ever put off it does nothing.
 */
void
kwl_memory_short_report(
	struct kwl_server *server)
{
	uint32_t count;
	uint32_t said;
	unsigned kind;
	unsigned any;
	unsigned held;
	int secret;

	/* Whether a secret is typed now, and was at the last look: kept each pass, for what is counted between two. */
	secret = kwl_input_secret(server);
	held = server->short_was_secret;
	server->short_was_secret = (unsigned)secret;

	/* Whether anything was ever counted. */
	any = 0U;
	for (kind = 0U; kind < KWL_SHORT_KINDS; kind++) {
		count = portable_atomic_load(&server->short_count[kind], PORTABLE_RELAXED);
		if (count != 0U)
			any = 1U;
	}

	/* The ordinary run: nothing to say. */
	if (!any)
		return;

	/*
	 * What was counted while a secret is typed is set apart, with what was
	 * counted since a look that saw one (part of it was still typed then),
	 * and nothing is said until it is over.
	 */
	memory_short_take(server, secret || held);
	if (secret)
		return;

	/* Each kind whose number has reached the next line's. */
	for (kind = 0U; kind < KWL_SHORT_KINDS; kind++) {
		said = server->short_taken[kind] - server->short_secret[kind];
		if (said == 0U || said < server->short_next[kind])
			continue;

		/* The line, and the next one at twice the number. */
		memory_short_line("KWL MEMORY short step=%s count=%u", memory_short_names[kind], (unsigned)said);
		server->short_next[kind] = said * 2U;
	}
}

/*
 * Says every kind's number as the compositor ends, in one line, and nothing
 * when all are zero.
 */
void
kwl_memory_short_total(
	struct kwl_server *server)
{
	uint32_t said[KWL_SHORT_KINDS];
	unsigned kind;
	unsigned any;
	int secret;

	/*
	 * What was counted since the last pass belongs to the secret of the
	 * login screen's or the lock screen's end; the other askers of one are
	 * gone by now.
	 */
	secret = 0;
	if (server->greeter || server->locked || server->short_was_secret)
		secret = 1;
	memory_short_take(server, secret);

	/* The numbers the log may say. */
	any = 0U;
	for (kind = 0U; kind < KWL_SHORT_KINDS; kind++) {
		said[kind] = server->short_taken[kind] - server->short_secret[kind];
		if (said[kind] != 0U)
			any = 1U;
	}

	/* A run that never went round anything says nothing. */
	if (!any)
		return;

	memory_short_line("KWL MEMORY total reset=%u send=%u receive=%u poll=%u accept=%u input=%u session=%u",
			  (unsigned)said[KWL_SHORT_RESET], (unsigned)said[KWL_SHORT_SEND], (unsigned)said[KWL_SHORT_RECEIVE],
			  (unsigned)said[KWL_SHORT_POLL], (unsigned)said[KWL_SHORT_ACCEPT], (unsigned)said[KWL_SHORT_INPUT],
			  (unsigned)said[KWL_SHORT_SESSION]);
}

/* Takes what was counted since the last look; a secret's part is set apart. */
static void
memory_short_take(
	struct kwl_server *server,
	int secret)
{
	uint32_t count;
	unsigned kind;

	/* Each kind's new part. */
	for (kind = 0U; kind < KWL_SHORT_KINDS; kind++) {
		count = portable_atomic_load(&server->short_count[kind], PORTABLE_RELAXED);
		if (secret)
			server->short_secret[kind] += count - server->short_taken[kind];
		server->short_taken[kind] = count;
	}
}

/* Writes one line to the session's output and to the system log, which the next session does not truncate. */
static void
memory_short_line(
	const char *format,
	...)
{
	va_list arguments;
	char line[256];

	/* The line, cut to what one system log record takes. */
	va_start(arguments, format);
	(void)vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);

	/* The session's output. */
	printf("%s\n", line);
	fflush(stdout);

	/* The system log, under the compositor's name. */
	openlog("wayland", LOG_PID, LOG_USER);
	syslog(LOG_WARNING, "%s", line);
}
