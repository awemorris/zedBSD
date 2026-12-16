/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Blocking-style send of one buffer to the network display peer.  The
 * peer's socket is non-blocking and is written from the encode thread.
 */

#ifndef KWL_NETDISP_SEND_H
#define KWL_NETDISP_SEND_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How often a waiting send looks at the stop flag again (ms). */
#define KWL_NETDISP_SEND_POLL_MS	200

/*
 * Send all len bytes of buf to fd.  Returns 0 when everything was sent.
 * Otherwise returns an errno value: ECANCELED when *stop became nonzero,
 * EPIPE when the socket reports an error or a hang-up, EIO when the send
 * made no progress, or the errno of the failed send or poll.  A send
 * never raises SIGPIPE.
 */
int kwl_netdisp_send_all(int fd, const int *stop, const void *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* KWL_NETDISP_SEND_H */
