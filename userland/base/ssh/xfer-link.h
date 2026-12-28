/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One connection of scp and sftp to an SFTP server: a child process (ssh
 * asking for the sftp subsystem, or a server program run here) on two
 * pipes, and the SFTP client (sftp-client.h) that speaks through them.
 *
 * The pipes are non-blocking and are always served together, so neither
 * direction can stall the other.  The signals that end the program
 * (SIGINT, SIGTERM, SIGHUP, unless they were ignored at the start) are
 * only counted; the waits return EINTR when one arrives, and the caller
 * finishes the requests in flight before it closes anything.  The child
 * ignores SIGINT, so a ^C on the terminal reaches this program alone.
 */

#ifndef SSH_XFER_LINK_H
#define SSH_XFER_LINK_H

#include "sftp-client.h"
#include "xfer-text.h"

/*
 * How a connection is made.  ssh is the client program (-S); server, when
 * not NULL, is a server program run directly instead (-D).
 * ssh_arguments are the options of the user, in the order written, and
 * subsystem is "sftp" unless -s of sftp named another; one with a "/" is a
 * program the host runs.
 */
struct xfer_link_options {
	const char *ssh;
	const char *server;
	const char *const *ssh_arguments;
	unsigned ssh_argument_count;
	const char *subsystem;
};

/* One open connection; made by xfer_link_open and freed by xfer_link_close. */
struct xfer_link;

/*
 * Starts the child for place and waits for the server's VERSION.  Returns
 * 0, EINVAL (no host, or one that starts with "-"), EINTR (a signal ended
 * the wait; the child was stopped), EPIPE (the connection did not come
 * up; the child said why) or another errno value.
 */
int xfer_link_open(const struct xfer_link_options *options, const struct xfer_place *place, struct xfer_link **link);

/* Returns the SFTP client of the connection. */
struct sftp_client *xfer_link_client(struct xfer_link *link);

/*
 * Takes a reply already received, without waiting.  Returns 0, EAGAIN
 * (none yet) or EPIPE (the connection ended).
 */
int xfer_link_next(struct xfer_link *link, struct sftp_client_reply *reply);

/*
 * Waits for one reply.  Returns 0, EINTR (a signal asked to stop while it
 * waited; calling again waits on) or EPIPE (the connection ended).
 */
int xfer_link_step(struct xfer_link *link, struct sftp_client_reply *reply);

/*
 * Moves the bytes of one or two connections together, waiting at most
 * timeout_ms for something to move.  Returns 0 or an errno value of
 * poll; a connection that ends is reported by xfer_link_next.
 */
int xfer_link_poll(struct xfer_link *const *links, unsigned count, int timeout_ms);

/*
 * Closes the child's input and waits for it, sending SIGTERM after two
 * seconds and SIGKILL two seconds later, then frees the connection.
 * Returns the child's exit status, or 255 when a signal ended it.
 */
int xfer_link_close(struct xfer_link *link);

/* Keeps the status of a reply, for the message about the operation that failed. */
void xfer_link_keep_status(struct xfer_link *link, uint32_t code, const uint8_t *text, size_t size);

/* Returns the text kept by xfer_link_keep_status and its size. */
const uint8_t *xfer_link_status_text(const struct xfer_link *link, size_t *size);

/* Returns how many times a signal has asked the program to stop. */
unsigned xfer_link_stop_requests(void);

/* Returns the last signal that asked to stop, or 0. */
int xfer_link_stop_signal(void);

#endif
