/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Blocking-style send of one buffer to the network display peer.
 */

#include "netdisp-send.h"

#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

int
kwl_netdisp_send_all(
	int fd,
	const int *stop,
	const void *buf,
	size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	size_t off = 0U;

	while (off < len) {
		ssize_t n;

		/* MSG_NOSIGNAL: a closed peer is reported as EPIPE, never as SIGPIPE. */
		n = send(fd, p + off, len - off, MSG_NOSIGNAL);
		if (n < 0) {
			struct pollfd pfd;
			int prc;

			if (errno == EINTR)
				continue;

			if (errno != EAGAIN && errno != EWOULDBLOCK)
				return errno;

			/* The socket is full.  Give up only when asked to stop. */
			if (__atomic_load_n(stop, __ATOMIC_ACQUIRE))
				return ECANCELED;

			pfd.fd = fd;
			pfd.events = POLLOUT;
			pfd.revents = 0;
			prc = poll(&pfd, 1, KWL_NETDISP_SEND_POLL_MS);
			if (prc < 0 && errno != EINTR)
				return errno;

			if (prc > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
				return EPIPE;

			/*
			 * A poll timeout is not a failure: only the stop flag ends
			 * the wait, so a slow peer still receives the whole buffer.
			 */
			continue;
		}

		/* A send that makes no progress would loop forever. */
		if (n == 0)
			return EIO;

		off += (size_t)n;
	}

	return 0;
}
