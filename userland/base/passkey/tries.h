/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wrong PINs in a row of each account, in one file per user ID under
 * PASSKEY_TRIES_DIRECTORY (root's alone): a digit and a line end.  A try is
 * counted before the PIN is looked at, so one cut short counts as wrong.
 */

#ifndef USERLAND_BASE_PASSKEY_TRIES_H
#define USERLAND_BASE_PASSKEY_TRIES_H

#include <sys/types.h>

/* Where the counts are. */
#ifndef PASSKEY_TRIES_DIRECTORY
#define PASSKEY_TRIES_DIRECTORY	"/var/db/passkey"
#endif

/* The wrong PINs in a row that turn the PIN off. */
#define PASSKEY_TRIES_MAX	5

/*
 * Counts a try of an account's PIN and holds its count until
 * passkey_tries_end.  Returns 0 with the descriptor to give there, EPERM
 * when the PIN is off (also when the count's file is damaged), or an errno
 * value when the count cannot be kept; the PIN is then not looked at.
 */
int passkey_tries_begin(uid_t uid, int *descriptor);

/* Ends a try: a good one starts the count again. */
void passkey_tries_end(int descriptor, int good);

/* Ends a try that nobody judged: the count goes back to what it was before the try. */
void passkey_tries_undo(int descriptor);

/* Starts an account's count again, after its password or a key proved it. */
void passkey_tries_clear(uid_t uid);

#endif
