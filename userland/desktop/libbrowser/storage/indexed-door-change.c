/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The change of version of the IndexedDB engine
 * (storage/indexed-engine-internal.h), and the wait before it, or before a
 * delete, for the connections of the database to close.
 *
 * The wait.  The head of a door that needs it asks every connection that is not
 * closing to close (VERSION_CHANGE, numbered with the door's serial), and
 * waits until each answered: a TOLD of that serial (its events were given
 * out), a CLOSE or a leave.  When one is then still open, the asker is told
 * once that it is blocked; one that is only finishing its transactions is
 * waited for without that.  Once no connection is left the head is carried out
 * as if it had just arrived.  An asker that leaves meanwhile is dropped, and
 * what was asked of the connections is not taken back.
 *
 * The change.  A connection and a transaction of it are made, started at once,
 * and the client is told UPGRADE.  Its requests, commit and abort go as those of
 * any transaction (storage/indexed-session.c); when it ends, ENDED is told and
 * then the result of the open.  A database made for it is listed only when the
 * commit succeeded and C was written.  No other open or delete of the door
 * runs until then.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#include "storage/indexed-engine-internal.h"
#include "storage/indexed-database.h"
#include "storage/indexed-upgrade.h"

#include <stdlib.h>
#include <string.h>

static int door_answered(const struct idb_door *door);
static int door_has_open_connection(const struct idb_door *door);
static void door_blocked(struct idb_door *door);
static void door_link(struct idb_door *door, struct idb_connection *connection, struct idb_session *session);
static void door_tell_upgrade(struct idb_session *session, struct wb_idb_manifest *shape, uint64_t from, uint64_t to);

/*
 * Asks every connection of a door that is not closing to close, for the change
 * from the version from to the version to (0: the database is deleted).  The
 * head of the door waits for their answers.
 */
void
idb_door_ask(
	struct idb_door *door,
	uint64_t from,
	uint64_t to)
{
	struct idb_connection *connection;
	struct wb_idb_answer *answer;

	/* A new serial, so that an answer of an earlier question does not count. */
	door->serial++;
	door->from = from;
	door->to = to;

	/* Every connection that is still in use. */
	for (connection = door->connections; connection != NULL; connection = connection->next) {
		if (connection->closing != 0)
			continue;
		connection->told = 0;

		/* The answer made with its open serves the first time; later ones are made now. */
		answer = connection->version_change;
		connection->version_change = NULL;
		if (answer == NULL)
			answer = wb_idb_answer_new(WB_IDB_ANSWER_VERSION_CHANGE);

		/* Without memory the question cannot be sent: it counts as answered. */
		if (answer == NULL) {
			connection->told = 1;
			continue;
		}

		/* The question. */
		answer->connection = connection->number;
		answer->serial = door->serial;
		answer->from = from;
		answer->to = to;
		idb_engine_post(connection->client, answer);
	}

	/* The head waits for the answers. */
	door->state = IDB_DOOR_TELLING;
}

/*
 * Tells whether the head of a door can go on (1) or has to wait (0).
 */
int
idb_door_ready(
	const struct idb_door *door)
{
	int answered;

	/* Nothing waits at it. */
	if (door->waiting_head == NULL)
		return 0;

	/* What it waits for. */
	switch (door->state) {
	case IDB_DOOR_TELLING:
		answered = door_answered(door);
		return answered;
	case IDB_DOOR_CLOSING:
		return door->connections == NULL;
	case IDB_DOOR_CHANGING:
		return 0;
	default:
		break;
	}

	/* A head not looked at yet. */
	return 1;
}

/*
 * Moves a head that waited on: after the answers the asker is told when a
 * connection is still open, and after the connections are gone the head is
 * looked at again.
 */
void
idb_door_advance(
	struct idb_door *door)
{
	int still;

	/* Every connection answered. */
	if (door->state == IDB_DOOR_TELLING) {
		still = door_has_open_connection(door);
		if (still != 0)
			door_blocked(door);
		door->state = IDB_DOOR_CLOSING;
		return;
	}

	/* No connection is left: the head is carried out as if new. */
	door->state = IDB_DOOR_IDLE;
}

/*
 * Begins the change of version of the open in mail to version: takes the mail
 * and the one use of database that the door holds (NULL: the database is made
 * here), makes the connection and its transaction and tells the client
 * UPGRADE.  A step that fails answers the open and leaves nothing behind.
 */
void
idb_door_upgrade(
	struct idb_door *door,
	struct idb_mail *mail,
	struct wb_idb_site *site,
	struct wb_idb_database *database,
	uint64_t version)
{
	const struct wb_idb_manifest *draft;
	struct wb_idb_transaction *transaction;
	struct idb_connection *connection;
	struct idb_session *session;
	struct wb_idb_manifest *shape;
	enum wb_idb_result result;
	uint64_t from;
	int fresh;

	fresh = database == NULL;
	transaction = NULL;
	shape = NULL;

	/* The connection and the transaction first, so that a database is not made for nothing. */
	connection = calloc(1, sizeof(*connection));
	session = calloc(1, sizeof(*session));
	result = WB_IDB_NO_MEMORY;
	if (connection == NULL || session == NULL)
		goto fail;

	/* A new database is at version 0 and not listed yet. */
	if (fresh != 0) {
		result = wb_idb_site_new(site, &door->name, &database);
		if (result != WB_IDB_OK)
			goto fail;
	}

	/* The transaction of the store that changes the version. */
	result = wb_idb_upgrade_open(database, version, &transaction);
	if (result != WB_IDB_OK)
		goto fail;

	/* The shape the client works from. */
	draft = wb_idb_transaction_shape(transaction);
	shape = idb_door_shape(draft);
	result = WB_IDB_NO_MEMORY;
	if (shape == NULL)
		goto fail;

	/* The connection holds the use until it closes. */
	from = database->manifest.version;
	connection->client = mail->client;
	connection->door = door;
	connection->number = mail->request->connection;
	connection->site = site;
	connection->database = database;
	connection->version_change = wb_idb_request_answer(mail->request, WB_IDB_ANSWER_VERSION_CHANGE);
	connection->closed = wb_idb_request_answer(mail->request, WB_IDB_ANSWER_CLOSED);

	/*
	 * The transaction has started already: its scope is every store of the
	 * draft, which storage/indexed-session.c looks up as it goes.
	 */
	session->connection = connection;
	session->number = mail->request->transaction;
	session->write = 1;
	session->started = 1;
	session->transaction = transaction;
	session->open = mail;
	session->fresh = fresh;
	wb_vector_init(&session->scope, sizeof(uint32_t));
	session->ended = wb_idb_request_answer(mail->request, WB_IDB_ANSWER_ENDED);
	door_link(door, connection, session);

	/* The door waits for its end. */
	door->state = IDB_DOOR_CHANGING;
	door_tell_upgrade(session, shape, from, version);
	return;

fail:
	/* A database made here is taken away again; the use is given back. */
	if (transaction != NULL)
		wb_idb_transaction_abort(transaction);
	if (database != NULL) {
		if (fresh != 0)
			(void)wb_idb_site_created(site, database, WB_IDB_FAILED);
		wb_idb_site_leave(site, database);
	}
	free(connection);
	free(session);
	idb_engine_fail(mail, wb_idb_failure_of(result));
}

/*
 * Ends a change of version whose transaction ended with failure (NONE: it
 * committed): a database it made is listed or taken away, the ENDED and the
 * result of its open are told, and a failed or closed connection is closed by
 * the caller, which is ending the session.  The door goes on.
 */
void
idb_door_upgraded(
	struct idb_door *door,
	struct idb_session *session,
	int failure)
{
	struct idb_connection *connection;
	struct wb_idb_manifest *shape;
	struct wb_idb_answer *answer;
	struct idb_mail *mail;
	enum wb_idb_result result;
	enum wb_idb_result written;

	/* A database made for it is listed only if it committed; C has to be written too. */
	mail = session->open;
	session->open = NULL;
	connection = session->connection;
	if (session->fresh != 0) {
		result = WB_IDB_OK;
		if (failure != WB_IDB_FAILURE_NONE)
			result = WB_IDB_FAILED;
		written = wb_idb_site_created(connection->site, connection->database, result);
		if (failure == WB_IDB_FAILURE_NONE && written != WB_IDB_OK)
			failure = wb_idb_failure_of(written);
	}

	/* The end of the transaction, before the result of the open. */
	session->ended->failure = failure;
	idb_engine_post(connection->client, session->ended);

	/*
	 * The open succeeds only if the version changed and the connection was not
	 * closed meanwhile; otherwise it is an abort and the connection closes.
	 */
	answer = wb_idb_request_answer(mail->request, WB_IDB_ANSWER_RESULT);
	if (failure != WB_IDB_FAILURE_NONE || connection->closing != 0) {
		answer->failure = WB_IDB_FAILURE_ABORTED;
		connection->closing = 1;
	} else {
		shape = idb_door_shape(&connection->database->manifest);
		if (shape != NULL) {
			answer->shape = shape;
			answer->to = connection->database->manifest.version;
			answer->bytes = idb_door_shape_bytes(shape);
		} else {
			/* Without the shape the client cannot use it. */
			answer->failure = WB_IDB_FAILURE_UNKNOWN;
			connection->closing = 1;
		}
	}
	idb_engine_post(mail->client, answer);
	idb_engine_done(mail);

	/* The next request of the door may go on. */
	door->state = IDB_DOOR_IDLE;
}

/* Tells whether every connection of a door answered the question (1) or not (0). */
static int
door_answered(
	const struct idb_door *door)
{
	const struct idb_connection *connection;

	/* One that is neither closing nor told has yet to answer. */
	for (connection = door->connections; connection != NULL; connection = connection->next) {
		if (connection->closing == 0 && connection->told == 0)
			return 0;
	}

	/* Every one did. */
	return 1;
}

/* Tells whether a connection of a door is still open (1) or all are closing (0). */
static int
door_has_open_connection(
	const struct idb_door *door)
{
	const struct idb_connection *connection;

	/* One that was not asked to close or did not. */
	for (connection = door->connections; connection != NULL; connection = connection->next) {
		if (connection->closing == 0)
			return 1;
	}

	/* None. */
	return 0;
}

/* Tells the asker at the head of a door that open connections hold it up. */
static void
door_blocked(
	struct idb_door *door)
{
	struct wb_idb_answer *answer;
	struct idb_mail *mail;

	/* The answer made with its request. */
	mail = door->waiting_head;
	answer = wb_idb_request_answer(mail->request, WB_IDB_ANSWER_BLOCKED);
	if (answer == NULL)
		return;
	answer->from = door->from;
	answer->to = door->to;
	idb_engine_post(mail->client, answer);
}

/* Puts the connection and the session of a change of version into the door and the client. */
static void
door_link(
	struct idb_door *door,
	struct idb_connection *connection,
	struct idb_session *session)
{
	struct wb_idb_client *client;

	/* The connection, in the door and in the client. */
	client = connection->client;
	connection->next = door->connections;
	door->connections = connection;
	connection->client_next = client->connections;
	client->connections = connection;

	/* Its one transaction, the only one of the door while it changes. */
	session->next = NULL;
	if (door->sessions_tail != NULL) {
		door->sessions_tail->next = session;
	} else {
		door->sessions_head = session;
	}

	/* The new end. */
	door->sessions_tail = session;
	connection->sessions++;
}

/* Tells the client of a change of version that its transaction runs; takes shape. */
static void
door_tell_upgrade(
	struct idb_session *session,
	struct wb_idb_manifest *shape,
	uint64_t from,
	uint64_t to)
{
	struct wb_idb_answer *answer;
	struct idb_mail *mail;

	/* The answer made with the open. */
	mail = session->open;
	answer = wb_idb_request_answer(mail->request, WB_IDB_ANSWER_UPGRADE);
	answer->from = from;
	answer->to = to;
	answer->shape = shape;
	answer->bytes = idb_door_shape_bytes(shape);
	idb_engine_post(mail->client, answer);
}
