/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's sign-in job: the whole of one OAuth sign-in in one short-lived
 * network worker, from the page to open to the tokens and the user's identity.
 */

#ifndef ACCOUNTD_SIGNIN_H
#define ACCOUNTD_SIGNIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How long the user has to finish in the browser.  Tests build with a shorter one. */
#ifndef AC_SIGN_IN_WAIT_MS
#define AC_SIGN_IN_WAIT_MS	900000
#endif

/*
 * Carries out one ACP_OP_JOB_SIGN_IN: sends ACP_OP_JOB_OPEN with the page to
 * open, waits for the browser, and sends ACP_OP_JOB_RESULT.  Returns 0 when
 * the result was sent, or an errno value; ECANCELED when the store closed the
 * job, which has no result.
 */
int ac_sign_in_run(int job, uint32_t request, const void *body, size_t length);

#ifdef __cplusplus
}
#endif

#endif
