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
 *
 * An account without a password has none to turn its PIN back on with, so
 * after PASSKEY_TRIES_MAX wrong ones it gets one more look every
 * PASSKEY_TRIES_WAIT_S seconds.  The time of its last look is in a second
 * file, "UID.wait": the monotonic clock's seconds and a line end, read and
 * written only under the count's lock.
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

/* How long an account without a password waits, after its last PIN was looked at, for one more try (seconds). */
#ifndef PASSKEY_TRIES_WAIT_S
#define PASSKEY_TRIES_WAIT_S	300
#endif

/*
 * Counts a try of an account's PIN and holds its count until
 * passkey_tries_end or passkey_tries_undo.  waits is 1 for an account
 * without a password: after PASSKEY_TRIES_MAX wrong PINs it may try again
 * once the wait is over, and a damaged count is read as PASSKEY_TRIES_MAX.
 * Returns 0 with the descriptor to give there and, in *before, the count
 * passkey_tries_undo puts back; EPERM when the PIN may not be looked at now
 * (for an account with a password also when the count's file is damaged);
 * or an errno value when the count cannot be kept.  The PIN is looked at
 * only on 0.
 */
int passkey_tries_begin(uid_t uid, int waits, int *descriptor, unsigned *before);

/* Ends a try: a good one starts the count again. */
void passkey_tries_end(int descriptor, int good);

/* Ends a try that nobody judged: the count goes back to before, what it was before the try. */
void passkey_tries_undo(int descriptor, unsigned before);

/* Starts an account's count again, after its password or a key proved it. */
void passkey_tries_clear(uid_t uid);

#endif
