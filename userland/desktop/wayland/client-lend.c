/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A connection the compositor makes itself: one end of a socket pair
 * becomes a client, as accept_client does for the listening socket's
 * (main.c), and the other end goes to a program the compositor starts or
 * hands it to (the input method, a program run as root, the mail daemon).
 * Such a client is known by the number it got here, not by what it says of
 * itself.
 */

#include "kwl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/*
 * Makes a client of the compositor's end of a socket pair, with its
 * display object; the caller marks what it is lent for.  Returns the
 * client, or NULL (the descriptor is closed then): errno is ENOMEM
 * without memory, else why the descriptor could not be made ready.
 */
struct kwl_client *
kwl_client_lend(
	struct kwl_server *server,
	int descriptor)
{
	struct kwl_client *client;
	struct kwl_object *display;
	int flags;
	int error;

	/* The connection is read without waiting, like every other. */
	flags = fcntl(descriptor, F_GETFL);
	if (flags >= 0)
		flags = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
	if (flags < 0) {
		error = errno;
		(void)close(descriptor);
		errno = error;
		return NULL;
	}

	/* The connection's state. */
	client = calloc(1, sizeof(*client));
	if (client == NULL) {
		(void)close(descriptor);
		errno = ENOMEM;
		return NULL;
	}

	/* The next number, never used again, and a place among the clients. */
	client->fd = descriptor;
	client->server = server;
	client->number = ++server->client_serial;
	client->connected_ms = kwl_milliseconds();
	client->next = server->clients;
	server->clients = client;

	/* The display, the connection's first object. */
	display = kwl_create(client, 1, KWL_DISPLAY, 1);
	if (display == NULL) {
		kwl_client_destroy(client);
		errno = ENOMEM;
		return NULL;
	}

	/* Succeeded: the connection is served from the next pass. */
	return client;
}
