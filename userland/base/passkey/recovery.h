/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recovery code of an account without a password: twenty characters of
 * 32 (the digits, and the letters without I, L, O and U), 100 random bits.
 * It is shown once, when it is made; the account's "recovery" line of
 * /etc/passkey keeps only its hash.  It is not used up: a PIN set for the
 * account by set-pin takes the line away, and the line signs in nobody once
 * the account has a password.
 */

#ifndef USERLAND_BASE_PASSKEY_RECOVERY_H
#define USERLAND_BASE_PASSKEY_RECOVERY_H

#include <stddef.h>
#include <sys/types.h>

/* The characters of a code, and its room with its NUL. */
#define PASSKEY_RECOVERY_LENGTH	20U
#define PASSKEY_RECOVERY_SIZE	(PASSKEY_RECOVERY_LENGTH + 1U)

/*
 * Makes a new code in code, PASSKEY_RECOVERY_SIZE bytes, without the spaces
 * it is shown with.  Returns 0, or an errno value when there are no random
 * bytes; code is then empty.
 */
int passkey_recovery_make(char *code);

/*
 * Reads a code as it was typed: spaces and hyphens are left out, small
 * letters are large ones, O is 0, I and L are 1.  Returns 0 with the code in
 * code, PASSKEY_RECOVERY_SIZE bytes, or EINVAL with code empty when text
 * cannot be one.
 */
int passkey_recovery_normalize(const char *text, char *code);

/*
 * Makes the account's line for a code as passkey_recovery_make or
 * passkey_recovery_normalize gave it.  Returns 0, EINVAL for another code,
 * ENAMETOOLONG when it does not fit, or an errno value of the hash.
 */
int passkey_recovery_line(const char *name, uid_t uid, const char *code, char *line, size_t size);

#endif
