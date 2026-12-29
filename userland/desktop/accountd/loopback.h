/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The port of this machine that a service's page sends the browser back to
 * after a sign-in (RFC 8252 section 7.3).
 *
 * Anyone on the machine can reach that port, so only the one request that
 * carries the sign-in's state is taken; every other is answered 404 and waited
 * past, and the wait ends only by that request, its time or a cancel.
 */

#ifndef ACCOUNTD_LOOPBACK_H
#define ACCOUNTD_LOOPBACK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The most bytes of a code and of an error's description that are taken. */
#define AC_CODE_MAX		4096U
#define AC_DESCRIPTION_MAX	4096U

/* The port on this machine that a service's page sends the browser back to. */
struct ac_loopback;

/*
 * What came back: a code, or the service's error.  The other one is empty.
 * Wiped by the caller.
 */
struct ac_redirect {
	char code[AC_CODE_MAX + 1U];
	char error[65];
	char description[AC_DESCRIPTION_MAX + 1U];
};

/* Listens at one free port of 127.0.0.1, and of ::1 when it can: 0 or errno. */
int ac_loopback_open(const char *path, struct ac_loopback **loopback);

/* The port, between 1 and 65535. */
unsigned ac_loopback_port(const struct ac_loopback *loopback);

/*
 * Waits for the one request that carries state, answers it with page and
 * stops listening.  Every other request is answered 404 and waited past.
 * cancel is a descriptor whose data or end gives the wait up.
 */
int ac_loopback_wait(struct ac_loopback *loopback, const char *state, const char *page, int cancel, int64_t until_ms, struct ac_redirect *redirect);	/* 0, ETIMEDOUT, ECANCELED or errno */

/* Closes what is still open and frees it; NULL is fine. */
void ac_loopback_close(struct ac_loopback *loopback);

#ifdef __cplusplus
}
#endif

#endif
