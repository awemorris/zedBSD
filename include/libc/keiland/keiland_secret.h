/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Per-user named secret storage, part of <keiland/keiland.h>.
 */

#ifndef KEILAND_SECRET_H
#define KEILAND_SECRET_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Stores, loads and erases small per-user secrets held by the account daemon.
 *
 * Every call is synchronous: it connects to the daemon, performs one request
 * and waits up to 5 seconds before giving up.  Calls require no window or
 * display and may be made from any thread.
 *
 * Each function returns 0 on success or an errno value:
 *
 * - ENOENT: no secret exists under that label.
 * - EINVAL: a NULL pointer, an empty or overly long label, a label that is
 *   not valid UTF-8 or contains a control character, or a secret size of 0
 *   or greater than KL_SECRET_SIZE_MAX.
 * - ERANGE: the caller's buffer is smaller than the stored secret
 *   (kl_secret_load sets *size to the secret's actual size).
 * - ENOSPC: the user's secret count or storage size limit has been reached.
 * - ETIMEDOUT: the daemon did not answer within 5 seconds.
 * - EIO: the daemon could not read or write the store, or the exchange failed.
 * - ENOTSUP: this system has no account daemon, or runs another operating
 *   system.
 *
 * An application may fall back to another storage mechanism only when a call
 * returns ENOTSUP.  It must never fall back to plaintext storage on EIO,
 * ETIMEDOUT or any other error.
 *
 * Every program running as the same user can read and replace any secret
 * belonging to that user.  Choose a label beginning with the program's name
 * and a space, such as "mail user@example.com".
 */

#define KL_SECRET_SIZE_MAX	8192U
#define KL_SECRET_LABEL_MAX	640U	/* with the terminating zero */

/*
 * Keeps a secret of the user under a label, in place of the one there.
 * Every program of the user can ask for it: a label starts with the
 * program's name and a space ("mail user@example.com").
 */
int kl_secret_save(const char *label, const void *secret, size_t size);

/*
 * Copies the secret under label into secret.  *size is the buffer's capacity
 * on entry and is set to the secret's size on return (including on ERANGE,
 * when the buffer is too small).
 */
int kl_secret_load(const char *label, void *secret, size_t *size);

/* Removes the secret stored under label. */
int kl_secret_erase(const char *label);

#ifdef __cplusplus
}
#endif

#endif
