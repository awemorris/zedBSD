/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compositor's system dialogs: the dialogs it draws itself over
 * everything and that take every input, so that nothing a client draws can
 * cover them or pass for them (the admin action's, admin-ask.c, the security
 * key's, key-ask-view.c, and the one that confirms the person for a new PIN,
 * confirm-ask.c).
 *
 * The places that only need to know whether one shows ask here, so that a
 * dialog added later is named once for all of them; what draws a dialog
 * and takes its input is still called by name.  The pairing's window
 * (bluetooth-ask.c) and the power dialog (power-dialog.c) are not system
 * dialogs in this sense: they hold back less, and are asked by name.
 */

#include "kwl.h"
#include "confirm-ask.h"

/* Tells whether a system dialog shows. */
int
kwl_system_dialog_showing(
	void)
{
	int showing;

	/* The admin action's dialog. */
	showing = kwl_admin_ask_showing();
	if (showing)
		return 1;

	/* The security key's dialog. */
	showing = kwl_key_ask_showing();
	if (showing)
		return 1;

	/* The dialog that confirms the person. */
	showing = kwl_confirm_ask_showing();
	if (showing)
		return 1;

	/* Succeeded: none shows. */
	return 0;
}

/*
 * Tells whether a system dialog holds the input: one shows and the screen
 * is not locked (the lock screen has the input then).  An input that only a
 * client would hear (a wheel, a touch pad's scroll and gestures, a pen's
 * tablet events, a virtual keyboard's keys, a finger) goes to no client
 * meanwhile.
 */
int
kwl_system_dialog_holds(
	struct kwl_server *server)
{
	int held;

	/* The admin action's dialog. */
	held = kwl_admin_ask_holds(server);
	if (held)
		return 1;

	/* The security key's dialog. */
	held = kwl_key_ask_holds(server);
	if (held)
		return 1;

	/* The dialog that confirms the person. */
	held = kwl_confirm_ask_holds(server);
	if (held)
		return 1;

	/* Succeeded: none holds it. */
	return 0;
}
