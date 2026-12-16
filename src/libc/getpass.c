/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the old call that asks at the terminal for a password.
 *
 * It is readpassphrase with echo off and a buffer of the length that the BSD
 * systems give it, kept inside the library so that the caller gets back a
 * pointer it does not own.
 */

#include <readpassphrase.h>
#include <unistd.h>

/* The longest password that is kept; longer input is cut here. */
#define GETPASS_LENGTH_MAX 128

/* The answer of the latest call; the next call overwrites it. */
static char getpass_buffer[GETPASS_LENGTH_MAX + 1];

char *
getpass(const char *prompt)
{
	return readpassphrase(prompt, getpass_buffer, sizeof(getpass_buffer), RPP_ECHO_OFF);
}
