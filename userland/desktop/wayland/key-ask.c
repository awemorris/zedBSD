/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The progress of the compositor's security key requests: the records of the
 * request objects and what becomes of a started one.  Everything here runs
 * on the event loop's thread.
 */

#include "key-ask.h"

#include "userland/desktop/libkeiland/security-key/kl-security-key-protocol.h"

#include <stdlib.h>

/*
 * The requests' state, the event loop's: the compositor and the record of
 * every request object, newest first, from the object's making to its
 * going.
 */
static struct {
	struct kwl_server *server;
	struct key_ask_request *requests;
} key_ask_state;

/* Keeps the record of a new request object. */
void
kwl_key_ask_add(
	struct key_ask_request *request)
{
	/* The newest first; the compositor is remembered for the calls that bring none. */
	key_ask_state.server = request->server;
	request->next = key_ask_state.requests;
	key_ask_state.requests = request;
}

/* The record of a request object; NULL for one without. */
struct key_ask_request *
kwl_key_ask_find(
	const struct kwl_object *object)
{
	struct key_ask_request *request;

	/* The record that names the object. */
	for (request = key_ask_state.requests; request != NULL; request = request->next) {
		if (request->object == object)
			break;
	}

	/* Succeeded: the record, or NULL. */
	return request;
}

/* How many request objects a client has, ended ones included. */
unsigned
kwl_key_ask_count(
	const struct kwl_client *client)
{
	const struct key_ask_request *request;
	unsigned count;

	/* The records of the client's objects. */
	count = 0U;
	for (request = key_ask_state.requests; request != NULL; request = request->next) {
		if (request->object->client == client)
			count++;
	}

	/* Succeeded: the count. */
	return count;
}

/* Tells whether the dialog can show here: in a session with the glass look, on a display, with its settings. */
int
kwl_key_ask_available(
	struct kwl_server *server)
{
	/* The plain look draws no text, the login screen and a headless session have nobody to ask here. */
	if (server->settings == NULL || server->greeter || server->headless || !server->glass)
		return 0;

	/* Succeeded: it can. */
	return 1;
}

/* Starts a described request. */
void
kwl_key_ask_start(
	struct key_ask_request *request)
{
	/* Nothing carries it out yet: it fails. */
	kwl_key_ask_emit_failed(request, KL_SECURITY_KEY_WIRE_FAILED);
}

/* Looks after what an object's going takes with it: a request object takes its record. */
void
kwl_key_ask_gone(
	struct kwl_object *object)
{
	struct key_ask_request **link;
	struct key_ask_request *request;

	/* The record of the object, unlinked and freed. */
	for (link = &key_ask_state.requests; *link != NULL; link = &(*link)->next) {
		request = *link;
		if (request->object != object)
			continue;
		*link = request->next;
		kwl_key_ask_free(request);
		return;
	}
}
