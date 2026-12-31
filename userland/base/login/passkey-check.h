/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Secure PIN and recovery code of an account without a password, for the
 * programs that ask for them on a text terminal: login and passwd.
 */

#ifndef LOGIN_PASSKEY_CHECK_H
#define LOGIN_PASSKEY_CHECK_H

#include <sys/types.h>

/* Whether an account signs in with its Secure PIN or recovery code instead of a password: 1 or 0. */
int login_without_password(const char *name);

/*
 * Checks a Secure PIN (four to six digits) or a recovery code (anything
 * else) of such an account with /usr/sbin/passkey, and wipes it.  Returns 0
 * when it is right, 1 when it is wrong or could not be checked; *said is
 * then a line to tell the person, or NULL when it is just wrong.
 */
int login_passkey_check(const char *name, uid_t uid, char *secret, const char **said);

#endif
