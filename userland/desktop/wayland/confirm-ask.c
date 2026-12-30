/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The dialog that confirms who the person is and takes their new PIN
 * (confirm-ask.h).  Not written yet: it never shows, and it is not
 * available, so no change is asked for.
 */

#include "kwl.h"
#include "confirm-ask.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>

/*
 * Tells whether the dialog can be shown here: a session of a session
 * manager, with a look that draws text.
 */
int
kwl_confirm_ask_available(
	struct kwl_server *server)
{
	(void)server;

	/* Not yet. */
	return 0;
}

/*
 * Prepares the dialog for a change asked for from surface; it opens with
 * the manager's first word.  Returns 0, or EBUSY while another dialog shows,
 * or ENOTSUP.
 */
int
kwl_confirm_ask_begin(
	struct kwl_server *server,
	struct kwl_object *surface,
	enum kwl_confirm_change change,
	enum kwl_confirm_have have)
{
	(void)server;
	(void)surface;
	(void)change;
	(void)have;

	/* Not here. */
	return ENOTSUP;
}

/*
 * Takes the manager's answer to the change: the dialog opens, goes on or
 * closes.
 */
void
kwl_confirm_ask_take(
	struct kwl_server *server,
	const struct kl_backend_change_answer *answer)
{
	(void)server;
	(void)answer;
}

/*
 * Gives the change up, and closes the dialog; why is for the log.
 */
void
kwl_confirm_ask_close(
	struct kwl_server *server,
	const char *why)
{
	(void)server;
	(void)why;
}

/*
 * Tells whether the dialog shows.
 */
int
kwl_confirm_ask_showing(
	void)
{
	/* It never does. */
	return 0;
}

/*
 * Tells whether the dialog holds the input: it shows and the screen is not
 * locked.
 */
int
kwl_confirm_ask_holds(
	struct kwl_server *server)
{
	(void)server;

	/* It never shows. */
	return 0;
}

/*
 * Takes a press or a release of the pointer.  Returns 1 when it was the
 * dialog's.
 */
int
kwl_confirm_ask_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	(void)server;
	(void)button;
	(void)state;

	/* Another's. */
	return 0;
}

/*
 * Takes the pointer's motion.  Returns 1 when it was the dialog's.
 */
int
kwl_confirm_ask_motion(
	struct kwl_server *server)
{
	(void)server;

	/* Another's. */
	return 0;
}

/*
 * Takes a key.  Returns 1 when it was the dialog's.
 */
int
kwl_confirm_ask_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	(void)server;
	(void)key;
	(void)state;

	/* Another's. */
	return 0;
}

/*
 * Moves the dialog on: its opening, and its minute.
 */
void
kwl_confirm_ask_tick(
	struct kwl_server *server)
{
	(void)server;
}

/*
 * The screen's size or turning changes: what is held is let go.
 */
void
kwl_confirm_ask_refit(
	void)
{
}

/*
 * A surface goes: a change asked for from it is given up.
 */
void
kwl_confirm_ask_gone(
	struct kwl_object *surface)
{
	(void)surface;
}

/*
 * Draws the dialog over everything on the output.
 */
void
kwl_confirm_ask_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	(void)server;
	(void)command;
}

/*
 * Darkens a head of the extended desktop while the dialog shows.
 */
void
kwl_confirm_ask_draw_head(
	struct kwl_server *server,
	struct kwl_list *command)
{
	(void)server;
	(void)command;
}
