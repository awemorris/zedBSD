/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The send buffer of one encoded frame on the headless wayland to rdpd socket.
 *
 * A frame is written to a non blocking socket whose buffer is smaller than
 * the frame, so the part that did not fit is kept here and sent when the
 * socket accepts more.  The frame is never abandoned half way, which would
 * leave the reader waiting in the middle of it.
 */

#ifndef KWL_RDP_HEADLESS_OUT_H
#define KWL_RDP_HEADLESS_OUT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The largest encoded frame rdpd accepts, the same bound as its size check. */
#define KWL_RDP_OUT_MAX		4194304U

/*
 * One frame (its header and payload) on its way to the socket.
 *
 * buf holds len bytes of which the first off have been sent.  The frame is in
 * flight while off is less than len, and the buffer is free when they are equal.
 */
struct kwl_rdp_out {
	uint8_t *buf;
	size_t cap;
	size_t len;
	size_t off;
};

/* Makes an empty buffer. */
void kwl_rdp_out_init(struct kwl_rdp_out *out);

/* Tells whether a frame is only partly sent (1), or the buffer is free (0). */
int kwl_rdp_out_busy(const struct kwl_rdp_out *out);

/* Stores a frame (the header and the payload) to send; EBUSY while one is in flight. */
int kwl_rdp_out_put(struct kwl_rdp_out *out, uint32_t flags, uint64_t pts_us, const uint8_t *data, size_t size);

/* Sends as much of the frame as the socket accepts without waiting; EAGAIN when some remains. */
int kwl_rdp_out_flush(struct kwl_rdp_out *out, int fd);

/* Releases the buffer. */
void kwl_rdp_out_free(struct kwl_rdp_out *out);

#ifdef __cplusplus
}
#endif

#endif
