/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a log line says of a text the user typed.
 *
 * The programs of the desktop write their lines into the session's log,
 * which every program of the same user can read, and a program cannot
 * always tell a secret from other text (a password asked by a program at
 * the far end of a connection has no sign of its own).  So by default a
 * line says a typed text only by its length in bytes, as "<6>".
 *
 * KL_LOG_TEXT=1 in the environment is the diagnostic interface that writes
 * the texts themselves.  A field known to be a secret is not logged at all,
 * and its caller sees to that before it reaches here.
 *
 * The functions are defined here, and not in a source of their own, because
 * the programs that use them share no library for what is not an interface.
 */

#ifndef KEILAND_TYPED_LOG_H
#define KEILAND_TYPED_LOG_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of what stands for a text: " bytes=18446744073709551615", the longest, and its end. */
#define TYPED_LOG_ROOM	32U

/* Tells whether the environment asks for the typed texts themselves (KL_LOG_TEXT=1). */
static __inline int
typed_log_shown(
	void)
{
	const char *asked;
	int differs;

	/* Read at each line, which is once a keystroke at most. */
	asked = getenv("KL_LOG_TEXT");
	if (asked == NULL)
		return 0;

	/* Only the exact value 1 asks for the texts. */
	differs = strcmp(asked, "1");
	if (differs != 0)
		return 0;

	/* Succeeded: the texts are written. */
	return 1;
}

/*
 * Gives what a log line says of a typed text: the text itself when the
 * environment asks for it, else its length written into room
 * (TYPED_LOG_ROOM bytes).  No text (NULL) has the length of an empty one.
 */
static __inline const char *
typed_log_text(
	char *room,
	const char *text)
{
	size_t length;
	int shown;

	/* No text is the empty one. */
	if (text == NULL)
		text = "";

	/* The text itself, when asked for. */
	shown = typed_log_shown();
	if (shown)
		return text;

	/* Its length alone. */
	length = strlen(text);
	(void)snprintf(room, TYPED_LOG_ROOM, "<%lu>", (unsigned long)length);

	/* Succeeded: the length's text. */
	return room;
}

/*
 * Gives what a log line says of the length of a copied or dragged text,
 * which may be a secret's: " bytes=N" written into room (TYPED_LOG_ROOM
 * bytes) when the environment asks for the texts, else nothing.
 */
static __inline const char *
typed_log_bytes(
	char *room,
	size_t length)
{
	int shown;

	/* Nothing, unless asked for. */
	shown = typed_log_shown();
	if (!shown)
		return "";

	/* The field, as it stands in the line. */
	(void)snprintf(room, TYPED_LOG_ROOM, " bytes=%lu", (unsigned long)length);

	/* Succeeded: the field's text. */
	return room;
}

#endif
