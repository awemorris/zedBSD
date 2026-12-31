/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The send buffer of one encoded frame on the headless wayland to rdpd socket.
 */

#include "rdp-headless-out.h"
#include "rdp-headless.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>

static void out_erase(uint8_t *bytes, size_t length);

/* Makes an empty buffer. */
void
kwl_rdp_out_init(
	struct kwl_rdp_out *out)
{
	out->buf = NULL;
	out->cap = 0U;
	out->len = 0U;
	out->off = 0U;
}

/* Tells whether a frame is only partly sent (1), or the buffer is free (0). */
int
kwl_rdp_out_busy(
	const struct kwl_rdp_out *out)
{
	if (out->off < out->len)
		return 1;
	return 0;
}

/* Stores a frame (the header and the payload) to send; EBUSY while one is in flight. */
int
kwl_rdp_out_put(
	struct kwl_rdp_out *out,
	uint32_t flags,
	uint64_t pts_us,
	const uint8_t *data,
	size_t size)
{
	uint8_t *grown;
	size_t need;

	/* A frame still being sent is never overwritten. */
	if (kwl_rdp_out_busy(out))
		return EBUSY;

	/* An empty frame, or one larger than rdpd takes. */
	if (size == 0U || data == NULL)
		return EMSGSIZE;
	if (size > KWL_RDP_OUT_MAX)
		return EMSGSIZE;

	/* Grows the buffer to hold the header and the payload. */
	need = (size_t)KWL_RDP_FRAME_HDR_SIZE + size;
	if (need > out->cap) {
		grown = (uint8_t *)realloc(out->buf, need);
		if (grown == NULL)
			return ENOMEM;
		out->buf = grown;
		out->cap = need;
	}

	/* The header first, then the payload, as rdpd reads them. */
	kwl_rdp_pack_frame_hdr(out->buf, flags, pts_us, (uint32_t)size);
	memcpy(out->buf + KWL_RDP_FRAME_HDR_SIZE, data, size);
	out->len = need;
	out->off = 0U;
	return 0;
}

/* Sends as much of the frame as the socket accepts without waiting; EAGAIN when some remains. */
int
kwl_rdp_out_flush(
	struct kwl_rdp_out *out,
	int fd)
{
	ssize_t n;
	int err;
	uint32_t flags;
	uint64_t pts_us;
	uint32_t size;

	/* Nothing is in flight. */
	if (!kwl_rdp_out_busy(out))
		return 0;
	while (out->off < out->len) {
		n = send(fd, out->buf + out->off, out->len - out->off, MSG_NOSIGNAL);
		if (n < 0) {
			if (errno == EINTR)
				continue;

			/* The socket is full: the rest stays for the next time. */
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return EAGAIN;
			err = errno;
			if (err == 0)
				err = EIO;
			return err;
		}

		/* A send that moved nothing is a broken socket, not a wait. */
		if (n == 0)
			return EIO;
		out->off += (size_t)n;
	}

	/* A clipboard's text does not stay in the buffer once it has gone. */
	kwl_rdp_unpack_frame_hdr(out->buf, &flags, &pts_us, &size);
	if ((flags & KWL_RDP_FRAME_CLIP) != 0U)
		out_erase(out->buf, out->len);

	/* The whole frame went out and the buffer is free. */
	out->len = 0U;
	out->off = 0U;
	return 0;
}

/* Releases the buffer. */
void
kwl_rdp_out_free(
	struct kwl_rdp_out *out)
{
	/* What is left may be a clipboard's text, which does not stay in freed memory. */
	if (out->buf != NULL)
		out_erase(out->buf, out->cap);
	free(out->buf);
	out->buf = NULL;
	out->cap = 0U;
	out->len = 0U;
	out->off = 0U;
}

/* Writes zeros through a volatile pointer, so that the compiler keeps them. */
static void
out_erase(
	uint8_t *bytes,
	size_t length)
{
	volatile uint8_t *byte;
	size_t index;

	byte = bytes;
	for (index = 0U; index < length; index++)
		byte[index] = 0U;
}
