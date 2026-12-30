/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing of the dialog that confirms who the person is and takes their
 * new PIN (confirm-ask.h): the card in the lock screen's look, with the
 * title, what is changed, the person's picture and name, the field and its
 * arrow, the message, the keypad, the ways to confirm and Cancel, at the
 * places confirm-ask.c laid out.  Not written yet: nothing is drawn.
 */

#include "kwl.h"
#include "confirm-ask.h"

/*
 * Draws the card.
 */
void
kwl_confirm_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view)
{
	(void)server;
	(void)command;
	(void)view;
}
