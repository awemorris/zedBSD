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
 * Where it cannot be told whether a secret is typed -- the focused surface
 * has no enabled text input, as a password field of many toolkits turns its
 * off -- the keys and the places on the on-screen keyboard are kept out too.
 *
 * The timing report's windows and the counts that other lines carry leave
 * out what happens while a secret is typed, so that no number tells how much
 * was typed.
 *
 * The screens' opening and closing and the outcome of an authentication are
 * still logged, and so is a screen's layout once when it shows.
 */

#include "ime.h"
#include "kwl.h"
#include "key-ask.h"
#include "userland/desktop/typed-log.h"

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

	/* The rest of a security key's PIN, kept from the window after its dialog went (key-ask-view.c). */
	showing = kwl_key_view_draining(server);
	if (showing)
		return 1;

	/* A password field of the focused application (text-input.c). */
	showing = kwl_text_input_secret(server);
	if (showing)
		return 1;

	/* The network's passphrase field of the compositor's own Wi-Fi page (network.c). */
	showing = kwl_network_secret();
	if (showing)
		return 1;

	/* Succeeded: no secret is typed. */
	return 0;
}

/*
 * Tells whether the per-frame lines are held back now: a secret is being
 * typed, whose presses their times and the parts drawn again would tell, or
 * the on-screen keyboard shows while nothing tells that its keys are not a
 * secret's (kwl_input_unknown), whose lit keys the drawn parts would tell.
 */
int
kwl_log_quiet(
	struct kwl_server *server)
{
	int secret;
	int showing;
	int unknown;

	/* A secret is typed. */
	secret = kwl_input_secret(server);
	if (secret)
		return 1;

	/* No keys to light up. */
	showing = kwl_keyboard_showing();
	if (!showing)
		return 0;

	/* Succeeded: held back unless an ordinary field takes the keys. */
	unknown = kwl_input_unknown(server);
	return unknown;
}

/*
 * Tells whether the per-frame lines may be written now: they were asked for
 * (--log-frames) and are not held back (kwl_log_quiet).
 */
int
kwl_log_frames(
	struct kwl_server *server)
{
	int quiet;

	/* Not asked for. */
	if (!server->log_frames)
		return 0;

	/* Held back. */
	quiet = kwl_log_quiet(server);
	if (quiet)
		return 0;

	/* Succeeded: they are written. */
	return 1;
}

/*
 * Tells whether what is typed now may be a secret: one is being typed, or
 * the focused surface has no enabled text input that could tell that it is
 * not (a password field of many applications turns its text input off).
 */
int
kwl_input_unknown(
	struct kwl_server *server)
{
	int secret;
	int told;

	/* A secret is typed. */
	secret = kwl_input_secret(server);
	if (secret)
		return 1;

	/* Nothing tells what the keys are typed into. */
	told = kwl_text_input_enabled(server);
	if (!told)
		return 1;

	/* Succeeded: an ordinary field takes them. */
	return 0;
}

/*
 * Tells whether a place's lines stay out of the log because of what is under
 * it: a place on the on-screen keyboard tells a key, which may be of a
 * secret (kwl_input_unknown).
 */
int
kwl_place_unknown(
	struct kwl_server *server,
	int32_t x,
	int32_t y)
{
	int on_keys;
	int unknown;

	/* Only the keyboard's keys are told by a place. */
	on_keys = kwl_keyboard_at(x, y);
	if (!on_keys)
		return 0;

	/* Succeeded: as the key itself would be. */
	unknown = kwl_input_unknown(server);
	return unknown;
}

/*
 * Counts a frame given; those given while a secret is typed are counted
 * apart, to be left out of the numbers the log says (kwl_log_count).
 */
void
kwl_count_frame(
	struct kwl_server *server)
{
	int secret;

	server->frame++;

	/* A frame a press may have drawn. */
	secret = kwl_input_secret(server);
	if (secret)
		server->secret_frames++;
}

/*
 * Gives a count as the log says it: less what was counted while a secret was
 * typed.
 */
uint64_t
kwl_log_count(
	uint64_t count,
	uint64_t secret)
{
	/* A count from before the secret, said after it. */
	if (count < secret)
		return 0U;

	/* Succeeded: the rest. */
	return count - secret;
}

/*
 * Tells whether a key's lines stay out of the log: it may be of a secret
 * (kwl_input_unknown), or may have been when it was pressed.
 */
int
kwl_input_key_hidden(
	struct kwl_server *server,
	uint32_t key)
{
	int unknown;
	int marked;

	/* It may be of a secret now. */
	unknown = kwl_input_unknown(server);
	if (unknown)
		return 1;

	/* It may have been when the key was pressed. */
	marked = kwl_secret_key_hidden(&server->secret_keys, key);
	if (marked)
		return 1;

	/* Succeeded: the key may be named. */
	return 0;
}

/*
 * Tells whether the pointer's place stays out of the log: a secret is being
 * typed, the place was set while one was and has not moved since, or it is on
 * a key of the on-screen keyboard, which may be of a secret, or tells what is
 * typed and the typed texts are not asked for (KL_LOG_TEXT=1).
 */
int
kwl_pointer_hidden(
	struct kwl_server *server)
{
	int secret;
	int unknown;
	int on_keys;
	int shown;

	/* A secret is typed now. */
	secret = kwl_input_secret(server);
	if (secret)
		return 1;

	/* The place is from while one was. */
	if (server->pointer_secret)
		return 1;

	/* A key of the on-screen keyboard. */
	unknown = kwl_place_unknown(server, server->pointer_x, server->pointer_y);
	if (unknown)
		return 1;

	/* A key's place tells what is typed, said only when the typed texts are asked for. */
	on_keys = kwl_keyboard_at(server->pointer_x, server->pointer_y);
	shown = typed_log_shown();
	if (on_keys && !shown)
		return 1;

	/* Succeeded: the place may be said. */
	return 0;
}
