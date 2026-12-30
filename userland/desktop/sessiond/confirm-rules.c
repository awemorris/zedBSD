/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the changes sessiond keeps for the person at the screen
 * (confirm-rules.h).  Not written yet: every line is another's, and every
 * change has to be confirmed, with no way to.
 */

#include "confirm-rules.h"

#include <string.h>

/*
 * Reads one of the session's lines (without its newline).
 */
void
sessiond_confirm_line_read(
	const char *text,
	struct sessiond_confirm_line *line)
{
	(void)text;

	/* A line about something else. */
	memset(line, 0, sizeof(*line));
}

/*
 * Tells whether the person signed in or unlocked the screen less than
 * SESSIOND_RECENT_MS ago: recent_ms is when, on the clock of now_ms; 0 and
 * a time to come are never.
 */
int
sessiond_confirm_recent(
	long long now_ms,
	long long recent_ms)
{
	(void)now_ms;
	(void)recent_ms;

	/* Never. */
	return 0;
}

/*
 * Tells whether a change from origin has to be confirmed: not one the
 * person asked for just after signing in or unlocking the screen.
 */
int
sessiond_confirm_wanted(
	enum sessiond_change_origin origin,
	long long now_ms,
	long long recent_ms)
{
	(void)origin;
	(void)now_ms;
	(void)recent_ms;

	/* It has. */
	return 1;
}

/*
 * Gives the ways to confirm (SESSIOND_CONFIRM_* bits) from the styles the
 * account can use now ("pin password", as STYLES tells them): a security
 * key is not one, and an account left with none has its password, or its
 * recovery code when it has no password.
 */
unsigned
sessiond_confirm_styles(
	const char *listed,
	int has_password)
{
	(void)listed;
	(void)has_password;

	/* None. */
	return 0U;
}

/*
 * Writes the ways as an ASK lists them, the one to show first first (the
 * PIN, the password, the recovery code).  Returns the text's length.
 */
size_t
sessiond_confirm_styles_text(
	unsigned styles,
	char *text,
	size_t size)
{
	(void)styles;

	/* None. */
	if (size > 0U)
		text[0] = '\0';
	return 0U;
}
