/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes sessiond keeps for the person at the screen (confirm.h).
 * Not written yet: no line is taken, and nothing is ever under way.
 */

#include "confirm.h"

#include <string.h>

/*
 * Starts a session's changes, with none under way.
 */
void
sessiond_confirm_init(
	struct sessiond_confirm *confirm,
	int socket,
	const struct sessiond_account *owner)
{
	/* The session's socket and user. */
	memset(confirm, 0, sizeof(*confirm));
	confirm->socket = socket;
	confirm->owner = owner;
}

/*
 * Takes one line of the session's socket; locked says that its lock screen
 * shows.  Returns 1 when it was a change's (a request, or a secret's line,
 * which is erased), 0 when it is another request (the line is left as it
 * was).
 */
int
sessiond_confirm_take(
	struct sessiond_confirm *confirm,
	char *line,
	int locked)
{
	(void)confirm;
	(void)line;
	(void)locked;

	/* Another's. */
	return 0;
}

/*
 * Moves the change on: passkey's answer, and the change's end when it took
 * too long.  Called every pass of the loop that serves the socket.
 */
void
sessiond_confirm_tick(
	struct sessiond_confirm *confirm)
{
	(void)confirm;
}

/*
 * Gives the output of the change's passkey to poll, or -1.
 */
int
sessiond_confirm_fd(
	const struct sessiond_confirm *confirm)
{
	(void)confirm;

	/* None runs. */
	return -1;
}

/*
 * Tells whether passkey runs for the change or an answer waits, so that the
 * loop looks often.
 */
int
sessiond_confirm_busy(
	const struct sessiond_confirm *confirm)
{
	(void)confirm;

	/* Nothing is under way. */
	return 0;
}

/*
 * Ends the change under way because the screen locked or the machine is
 * about to sleep: it is answered CHANGE FAIL canceled.
 */
void
sessiond_confirm_cancel(
	struct sessiond_confirm *confirm)
{
	(void)confirm;
}

/*
 * Ends the change under way without an answer: the session is over.
 */
void
sessiond_confirm_stop(
	struct sessiond_confirm *confirm)
{
	(void)confirm;
}
