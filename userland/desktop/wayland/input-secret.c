/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * When the log keeps quiet about the input.  While a secret is being typed
 * -- the login screen, the lock screen, a system dialog, a password or PIN
 * field of an application, the network's passphrase field -- no line is
 * written for a press or a release: the places, the keys, their number and
 * the times between them would all tell what is typed.  What was pressed
 * meanwhile stays out until it is let go, also after the secret ended.
 *
 * The screens' opening and closing and the outcome of an authentication are
 * still logged, and so is a screen's layout once when it shows.
 */

#include "ime.h"
#include "kwl.h"

/* Tells whether a secret is being typed now. */
int
kwl_input_secret(
	struct kwl_server *server)
{
	int showing;

	/* The login screen and the lock screen take a password or a PIN. */
	if (server->greeter || server->locked)
		return 1;

	/* So may a system dialog (system-dialog.c). */
	showing = kwl_system_dialog_showing();
	if (showing)
		return 1;

	/* A password field of the focused application (text-input.c). */
	showing = kwl_text_input_secret(server);
	if (showing)
		return 1;

	/* The network's passphrase field of the compositor's own menu (network.c). */
	showing = kwl_network_secret();
	if (showing)
		return 1;

	/* Succeeded: no secret is typed. */
	return 0;
}

/*
 * Tells whether the per-frame lines may be written now: they were asked for
 * (--log-frames) and no secret is being typed, whose presses their times and
 * the parts drawn again would tell.
 */
int
kwl_log_frames(
	struct kwl_server *server)
{
	int secret;

	/* Not asked for. */
	if (!server->log_frames)
		return 0;

	/* Held back while a secret is typed. */
	secret = kwl_input_secret(server);
	if (secret)
		return 0;

	/* Succeeded: they are written. */
	return 1;
}

/*
 * Tells whether a key's lines stay out of the log: a secret is being typed,
 * or was when the key was pressed.
 */
int
kwl_input_key_hidden(
	struct kwl_server *server,
	uint32_t key)
{
	int secret;
	int marked;

	/* A secret is typed now. */
	secret = kwl_input_secret(server);
	if (secret)
		return 1;

	/* It was when the key was pressed. */
	marked = kwl_secret_key_hidden(&server->secret_keys, key);
	if (marked)
		return 1;

	/* Succeeded: the key may be named. */
	return 0;
}

/*
 * Tells whether the pointer's place stays out of the log: a secret is being
 * typed, or the place was set while one was and has not moved since.
 */
int
kwl_pointer_hidden(
	struct kwl_server *server)
{
	int secret;

	/* A secret is typed now. */
	secret = kwl_input_secret(server);
	if (secret)
		return 1;

	/* The place is from while one was. */
	if (server->pointer_secret)
		return 1;

	/* Succeeded: the place may be said. */
	return 0;
}
