/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Verification of Apple Account app-specific passwords over IMAP/TLS
 * (RFC 3501) for accountd's network workers.
 *
 * Each attempt opens a fresh verified TLS 1.2+ connection through
 * ac_tls_connect, expects a "* OK" server greeting, sends a quoted LOGIN
 * command with '"' and '\' escaped, and ends with LOGOUT.  Passwords with
 * control characters or non-ASCII bytes are rejected locally as
 * KL_ONLINE_BAD_PASSWORD without connecting.
 */

#ifndef ACCOUNTD_APPLE_H
#define ACCOUNTD_APPLE_H

#include "oauth.h"
#include "provider.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Wire limits for one IMAP verification session: 8 KiB per line, 100 lines, 30 seconds total. */
#define AC_APPLE_LINE_MAX	8192U
#define AC_APPLE_LINES_MAX	100U
#define AC_APPLE_TOTAL_MS	30000

/*
 * Verifies an Apple app-specific password over IMAP TLS, writing the accepted
 * IMAP login name into user on success (0) or populating failure on error.
 */
int ac_apple_check(const struct ac_endpoint *imap, const char *address, const char *password, char *user, size_t size, struct ac_failure *failure);

/*
 * Verifies an Apple app-specific password like ac_apple_check and, when
 * accepted_password is non-NULL, also copies the exact password variant
 * (original or with spaces removed) that the server accepted.
 */
int ac_apple_check_ex(const struct ac_endpoint *imap, const char *address, const char *password, char *user, size_t user_size, char *accepted_password, size_t password_size, struct ac_failure *failure);

#ifdef __cplusplus
}
#endif

#endif
