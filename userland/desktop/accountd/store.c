/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's store (store.h).
 *
 * The daemon does not yet answer any request: each well-formed request ends
 * with ACP_OP_END and the result "failed", a request for a named secret also
 * with the protocol's error number of an input or output failure.  A client
 * that sends a malformed frame, or does not take its answers, is closed.
 *
 * One frame at a time is read from each connection, and every socket is
 * non-blocking, so that no client can make the others wait.
 */

#include "store.h"
#include "protocol.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <syslog.h>
#include <unistd.h>

#include <keiland/keiland_online_account.h>

/* The most clients served at once. */
#define AC_CONNECTIONS_MAX	64U

/* The room of an END frame: the header and two numbers. */
#define AC_END_ROOM		(ACP_HEADER_SIZE + 2U * (ACP_ITEM_HEADER_SIZE + 4U))

/*
 * One client: its socket and the frame being received.  have counts the bytes
 * of the frame in input; the slot is free while descriptor is -1.  input
 * holds what clients send, secrets too, and is wiped after each frame.
 */
struct ac_connection {
	int descriptor;
	size_t have;
	unsigned char *input;
};

/* The daemon's side of the store: the descriptors it keeps and its clients. */
struct ac_store {
	int listener;
	int channel;
	int users;
	const unsigned char *key;
	struct ac_connection connections[AC_CONNECTIONS_MAX];
};

static void accept_client(struct ac_store *store);
static void close_client(struct ac_connection *connection);
static void read_client(struct ac_connection *connection);
static int answer(struct ac_connection *connection, const struct acp_header *header);

/*
 * Serves the clients of the listening socket until the process ends.
 */
void
ac_store_run(
	int listener,
	int channel,
	int users,
	const unsigned char *key)
{
	static struct ac_store store;
	struct pollfd watched[AC_CONNECTIONS_MAX + 1U];
	size_t owner[AC_CONNECTIONS_MAX + 1U];
	size_t count;
	size_t i;
	int status;

	/* The store's state: no client yet. */
	store.listener = listener;
	store.channel = channel;
	store.users = users;
	store.key = key;
	for (i = 0; i < AC_CONNECTIONS_MAX; i++)
		store.connections[i].descriptor = -1;
	(void)fcntl(listener, F_SETFL, O_NONBLOCK);

	/* One round for each event. */
	for (;;) {
		/* The listener and every client. */
		watched[0].fd = store.listener;
		watched[0].events = POLLIN;
		watched[0].revents = 0;
		count = 1;
		for (i = 0; i < AC_CONNECTIONS_MAX; i++) {
			if (store.connections[i].descriptor < 0)
				continue;
			watched[count].fd = store.connections[i].descriptor;
			watched[count].events = POLLIN;
			watched[count].revents = 0;
			owner[count] = i;
			count++;
		}

		status = poll(watched, (nfds_t)count, -1);
		if (status < 0) {
			if (errno == EINTR)
				continue;
			syslog(LOG_ERR, "the store could not wait: %m");
			return;
		}

		/* The clients first, then a new one, which may take a slot just freed. */
		for (i = 1; i < count; i++) {
			if (watched[i].revents != 0)
				read_client(&store.connections[owner[i]]);
		}
		if (watched[0].revents != 0)
			accept_client(&store);
	}
}

/* Takes one new client into a free slot. */
static void
accept_client(
	struct ac_store *store)
{
	struct ac_connection *connection;
	int descriptor;
	int status;
	size_t i;

	/* The client that waits. */
	descriptor = accept(store->listener, NULL, NULL);
	if (descriptor < 0)
		return;

	/* A free slot, and a full table turns the client away. */
	connection = NULL;
	for (i = 0; i < AC_CONNECTIONS_MAX; i++) {
		if (store->connections[i].descriptor < 0) {
			connection = &store->connections[i];
			break;
		}
	}
	if (connection == NULL) {
		(void)close(descriptor);
		return;
	}

	/* The room of its frames. */
	connection->input = malloc(ACP_FRAME_MAX);
	if (connection->input == NULL) {
		(void)close(descriptor);
		return;
	}

	/* No client makes the store wait, and no child inherits it. */
	status = fcntl(descriptor, F_SETFL, O_NONBLOCK);
	if (status == 0)
		status = fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	if (status != 0) {
		free(connection->input);
		(void)close(descriptor);
		return;
	}
	connection->descriptor = descriptor;
	connection->have = 0;
}

/* Closes a client and wipes what it sent. */
static void
close_client(
	struct ac_connection *connection)
{
	pk_crypto_wipe(connection->input, ACP_FRAME_MAX);
	free(connection->input);
	connection->input = NULL;
	(void)close(connection->descriptor);
	connection->descriptor = -1;
	connection->have = 0;
}

/* Receives from a client up to the end of its current frame, and answers a whole one. */
static void
read_client(
	struct ac_connection *connection)
{
	struct acp_header header;
	size_t wanted;
	ssize_t got;
	int error;

	/* The header first, then the rest of the frame it announces. */
	wanted = ACP_HEADER_SIZE;
	if (connection->have >= ACP_HEADER_SIZE) {
		error = acp_header_read(connection->input, &header);
		if (error != 0) {
			close_client(connection);
			return;
		}
		wanted = header.length;
	}
	got = read(connection->descriptor, connection->input + connection->have, wanted - connection->have);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
		return;
	if (got <= 0) {
		close_client(connection);
		return;
	}
	connection->have += (size_t)got;
	if (connection->have < ACP_HEADER_SIZE)
		return;

	/* A header that breaks the protocol closes the client. */
	error = acp_header_read(connection->input, &header);
	if (error != 0) {
		close_client(connection);
		return;
	}
	if (connection->have < header.length)
		return;

	/* A whole frame: answered, wiped, and the next one starts. */
	error = answer(connection, &header);
	pk_crypto_wipe(connection->input, header.length);
	connection->have = 0;
	if (error != 0)
		close_client(connection);
}

/* Answers one whole frame; a nonzero result closes the client. */
static int
answer(
	struct ac_connection *connection,
	const struct acp_header *header)
{
	struct acp_writer writer;
	unsigned char frame[AC_END_ROOM];
	size_t length;
	ssize_t sent;
	int error;

	/* A frame that breaks the protocol is not answered. */
	error = acp_check(header->op, connection->input + ACP_HEADER_SIZE, header->length - ACP_HEADER_SIZE);
	if (error != 0)
		return error;

	/* The end of the request, failed; a request for a named secret says why in the protocol's numbers. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_END, header->request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_FAILED);
	if (header->op == ACP_OP_SECRET_SAVE ||
	    header->op == ACP_OP_SECRET_LOAD ||
	    header->op == ACP_OP_SECRET_ERASE)
		acp_put_u32(&writer, ACP_TAG_ERRNO, ACP_ERR_EIO);
	length = acp_end(&writer);
	if (length == 0)
		return EIO;

	/* A client that does not take its answers is closed. */
	sent = send(connection->descriptor, frame, length, MSG_DONTWAIT | MSG_NOSIGNAL);
	if (sent != (ssize_t)length)
		return EPIPE;

	/* Succeeded: the request is answered. */
	return 0;
}
