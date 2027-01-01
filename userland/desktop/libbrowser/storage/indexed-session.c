/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The transactions of the IndexedDB engine (storage/indexed-engine-internal.h):
 * a session is one transaction of a connection, from its BEGIN to its ENDED.
 *
 * The order.  The sessions of a database stand in its door in the order of
 * BEGIN.  One starts when no session before it that is still there shares a
 * store with it while one of the two writes; one whose scope does not meet
 * theirs passes them.  A session is there until its ENDED is sent: a commit
 * that was asked for is not yet a commit that is done, and the store cannot
 * show a second writer what the first is still writing.
 *
 * The started sessions carry out their requests one at a time, in turns, and
 * a commit is handed to the store once the requests before it are done.  Every
 * end of a session goes through session_end, which sends its one ENDED.
 *
 * A request or a commit that finds the database damaged marks it lost, and the
 * connections are forced shut (idb_door_lose) after the request's result.
 *
 * Room is made in two ways, each by its own function so that the whole sites
 * are never removed for a full disk: a put refused for the limit of every site
 * together may remove whole sites not open, and is tried once more; a disk
 * found full removes only what no page can see, once in the life of the engine.
 *
 * A change of version is a session too, made started by
 * storage/indexed-door-change.c: it takes the same requests, commit and abort,
 * may use the stores it makes, and its end goes through the door, which tells
 * the result of the open after the ENDED.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#include "storage/indexed-engine-internal.h"
#include "storage/indexed-read.h"
#include "storage/indexed-upgrade.h"

#include <stdlib.h>
#include <string.h>

static void session_begin(struct idb_mail *mail);
static struct idb_session *session_find(struct wb_idb_client *client, uint64_t number);
static int sessions_end_finished(struct wb_idb_engine *engine);
static int sessions_start(struct wb_idb_engine *engine);
static int sessions_commit(struct wb_idb_engine *engine);
static struct idb_session *sessions_next(struct wb_idb_engine *engine);
static int session_blocked(const struct idb_session *session);
static int session_meets(const struct idb_session *one, const struct idb_session *other);
static int session_in_scope(const struct idb_session *session, uint32_t store);
static int session_has_store(const struct idb_session *session, uint32_t store);
static void session_start(struct idb_session *session);
static void session_step(struct idb_session *session);
static void session_write(struct idb_session *session, const struct wb_idb_request *request, struct wb_idb_answer *answer, struct wb_idb_request_outcome *outcome);
static uint64_t session_room_for_put(struct idb_session *session);
static void session_room_for_full_disk(struct idb_session *session);
static struct idb_mail *session_shift(struct idb_session *session);
static void session_end(struct idb_session *session, int failure);
static void session_done(void *context, enum wb_idb_result result);
static int request_changes(int kind);
static int request_shapes(int kind);

/*
 * Takes a mail of a transaction: BEGIN makes a session, COMMIT and ABORT
 * decide it, every other request waits its turn in it.
 */
void
idb_session_accept(
	struct wb_idb_engine *engine,
	struct idb_mail *mail)
{
	struct idb_session *session;
	int kind;

	UNUSED_PARAMETER(engine);

	/* A new transaction. */
	kind = mail->request->kind;
	if (kind == WB_IDB_REQUEST_BEGIN) {
		session_begin(mail);
		return;
	}

	/*
	 * The request of a transaction that is over is dropped: the page hears
	 * of the end and settles its own requests.  After a COMMIT the
	 * transaction is decided, and nothing more is taken for it.
	 */
	session = session_find(mail->client, mail->request->transaction);
	if (session == NULL || session->commit != 0) {
		idb_engine_done(mail);
		return;
	}

	/* The commit is carried out once the requests before it are done. */
	if (kind == WB_IDB_REQUEST_COMMIT) {
		session->commit = 1;
		idb_engine_done(mail);
		return;
	}

	/* An abort is at once, whether the transaction started or not. */
	if (kind == WB_IDB_REQUEST_ABORT) {
		idb_engine_done(mail);
		idb_session_abort(session, WB_IDB_FAILURE_ABORTED);
		return;
	}

	/* A request joins the end of the queue. */
	mail->next = NULL;
	if (session->waiting_tail != NULL) {
		session->waiting_tail->next = mail;
	} else {
		session->waiting_head = mail;
	}

	/* The new end. */
	session->waiting_tail = mail;
}

/*
 * Moves the transactions on until the deadline, at least one step; returns 1
 * when more can be done at once.
 */
int
idb_sessions_work(
	struct wb_idb_engine *engine,
	uint64_t deadline_ms)
{
	struct idb_session *session;
	uint64_t now;
	int moved;

	/* One pass after another, until nothing moves or the time is up. */
	for (;;) {
		/* The ends first, as they let others start. */
		moved = sessions_end_finished(engine);
		moved |= sessions_start(engine);
		moved |= sessions_commit(engine);

		/* One request of the transaction whose turn it is. */
		session = sessions_next(engine);
		if (session != NULL) {
			engine->turns++;
			session->turn = engine->turns;
			engine->serving = session->connection->client;
			session_step(session);
			engine->serving = NULL;
			moved = 1;
		}

		/* Nothing can go on until something comes. */
		if (moved == 0)
			return 0;

		/* The rest waits for the next round. */
		now = idb_engine_now_ms(engine);
		if (now >= deadline_ms)
			return 1;
	}
}

/*
 * Ends a transaction that was not handed to the store: its changes and its
 * waiting requests are dropped and its ENDED tells the failure.
 */
void
idb_session_abort(
	struct idb_session *session,
	int failure)
{
	/* The store frees the transaction; one that never started has none. */
	if (session->transaction != NULL) {
		wb_idb_transaction_abort(session->transaction);
		session->transaction = NULL;
	}

	/* The one end. */
	session_end(session, failure);
}

/*
 * Aborts the transactions of a client that left, but those it asked to commit,
 * which are carried out to the end.
 */
void
idb_sessions_client_left(
	struct wb_idb_client *client)
{
	struct idb_door *door;
	struct idb_session *session;
	struct idb_session *next;

	/* Every door, as the client's connections may be gone once their last session ends. */
	for (door = client->engine->doors; door != NULL; door = door->next) {
		for (session = door->sessions_head; session != NULL; session = next) {
			next = session->next;

			/* Another client's stays, and so does one that is to commit. */
			if (session->connection->client != client || session->commit != 0)
				continue;
			idb_session_abort(session, WB_IDB_FAILURE_ABORTED);
		}
	}
}

/*
 * Gives the number of transactions asked to commit that have not ended: what a
 * closing engine waits for.
 */
size_t
idb_sessions_committing(
	const struct wb_idb_engine *engine)
{
	const struct idb_door *door;
	const struct idb_session *session;
	size_t count;

	/* Every session that was asked to commit, started or not. */
	count = 0;
	for (door = engine->doors; door != NULL; door = door->next) {
		for (session = door->sessions_head; session != NULL; session = session->next) {
			if (session->commit != 0)
				count++;
		}
	}

	/* Succeeded: the count. */
	return count;
}

/* Makes the session of a BEGIN and puts it at the end of its door. */
static void
session_begin(
	struct idb_mail *mail)
{
	struct idb_connection *connection;
	struct idb_session *session;
	struct wb_idb_request *request;
	struct idb_door *door;

	/*
	 * A transaction of a connection that is closed, closing or changing its
	 * version is over at once.
	 */
	request = mail->request;
	connection = idb_connection_find(mail->client, request->connection);
	if (connection == NULL || connection->closing != 0 || connection->door->state == IDB_DOOR_CHANGING) {
		idb_engine_fail(mail, WB_IDB_FAILURE_ABORTED);
		return;
	}

	/* The session. */
	session = calloc(1, sizeof(*session));
	if (session == NULL) {
		idb_engine_fail(mail, WB_IDB_FAILURE_UNKNOWN);
		return;
	}
	session->connection = connection;
	session->number = request->transaction;
	if (request->write != 0)
		session->write = 1;

	/* The scope moves from the request to the session. */
	session->scope = request->scope;
	wb_vector_init(&request->scope, sizeof(uint32_t));

	/* The ENDED is taken now, so that it is there however the transaction ends. */
	session->ended = wb_idb_request_answer(request, WB_IDB_ANSWER_ENDED);

	/* It stands behind the others of the database, and keeps the connection open. */
	door = connection->door;
	if (door->sessions_tail != NULL) {
		door->sessions_tail->next = session;
	} else {
		door->sessions_head = session;
	}

	/* The new end. */
	door->sessions_tail = session;
	connection->sessions++;

	/* The BEGIN itself is done. */
	idb_engine_done(mail);
}

/* Gives a client's session of a transaction number, NULL when it has none. */
static struct idb_session *
session_find(
	struct wb_idb_client *client,
	uint64_t number)
{
	struct idb_connection *connection;
	struct idb_session *session;

	/* The client gives each number once, so any of its connections may have it. */
	for (connection = client->connections; connection != NULL; connection = connection->client_next) {
		for (session = connection->door->sessions_head; session != NULL; session = session->next) {
			if (session->connection == connection && session->number == number)
				return session;
		}
	}

	/* Over, or never begun. */
	return NULL;
}

/* Ends the sessions whose commit is done; returns 1 when there was one. */
static int
sessions_end_finished(
	struct wb_idb_engine *engine)
{
	struct idb_door *door;
	struct idb_session *session;
	struct idb_session *next;
	int moved;

	/* In the order of each door, which is the order the commits were handed over. */
	moved = 0;
	for (door = engine->doors; door != NULL; door = door->next) {
		for (session = door->sessions_head; session != NULL; session = next) {
			next = session->next;

			/* Its commit is not done, or was not asked. */
			if (session->finished == 0)
				continue;

			/*
			 * A damaged database is forced shut before this transaction ends,
			 * while its connection is there; that ends only transactions not
			 * asked to commit.  A commit that found the disk full makes room
			 * before the page hears.
			 */
			engine->serving = session->connection->client;
			if (session->result == WB_IDB_LOST) {
				session->connection->database->lost = 1;
				idb_door_lose(door);
				next = session->next;
			}
			if (session->result == WB_IDB_FULL)
				session_room_for_full_disk(session);
			session_end(session, wb_idb_failure_of(session->result));
			engine->serving = NULL;
			moved = 1;
		}
	}

	/* Succeeded: whether one ended. */
	return moved;
}

/* Starts every session whose turn has come; returns 1 when there was one. */
static int
sessions_start(
	struct wb_idb_engine *engine)
{
	struct idb_door *door;
	struct idb_session *session;
	struct idb_session *next;
	int blocked;
	int moved;

	/* A session that cannot start ends here, which the ones behind it then see. */
	moved = 0;
	for (door = engine->doors; door != NULL; door = door->next) {
		for (session = door->sessions_head; session != NULL; session = next) {
			next = session->next;

			/* One that runs already, or one that still waits. */
			if (session->started != 0)
				continue;
			blocked = session_blocked(session);
			if (blocked != 0)
				continue;
			engine->serving = session->connection->client;
			session_start(session);
			engine->serving = NULL;
			moved = 1;
		}
	}

	/* Succeeded: whether one started or ended. */
	return moved;
}

/* Hands the commits that are ready to the store; returns 1 when there was one. */
static int
sessions_commit(
	struct wb_idb_engine *engine)
{
	struct wb_idb_transaction *transaction;
	struct idb_door *door;
	struct idb_session *session;
	int moved;

	/*
	 * All of them at once, so that the store may write them together.  The
	 * done of a commit may come from the call itself; it only marks the
	 * session, which the next pass ends.
	 */
	moved = 0;
	for (door = engine->doors; door != NULL; door = door->next) {
		for (session = door->sessions_head; session != NULL; session = session->next) {
			/* Not asked, not started, already handed over, or with requests left. */
			if (session->commit == 0 || session->transaction == NULL || session->waiting_head != NULL)
				continue;

			/* The transaction is the store's from here on. */
			transaction = session->transaction;
			session->transaction = NULL;
			engine->serving = session->connection->client;
			wb_idb_transaction_commit(transaction, session_done, session);
			engine->serving = NULL;
			moved = 1;
		}
	}

	/* Succeeded: whether one was handed over. */
	return moved;
}

/*
 * Gives the session whose request is next: of those that can go on, the one
 * that had its turn longest ago; NULL when none can.
 */
static struct idb_session *
sessions_next(
	struct wb_idb_engine *engine)
{
	struct idb_door *door;
	struct idb_session *session;
	struct idb_session *chosen;
	int full;

	/* Looks at every session that has a request and a transaction. */
	chosen = NULL;
	for (door = engine->doors; door != NULL; door = door->next) {
		for (session = door->sessions_head; session != NULL; session = session->next) {
			/* Nothing to carry out. */
			if (session->transaction == NULL || session->waiting_head == NULL)
				continue;

			/* One found before had its turn longer ago. */
			if (chosen != NULL && session->turn >= chosen->turn)
				continue;

			/* A client that does not take its answers waits. */
			full = idb_engine_client_full(session->connection->client);
			if (full != 0)
				continue;
			chosen = session;
		}
	}

	/* Succeeded: it, or none. */
	return chosen;
}

/* Tells whether a session has to wait for one before it (1) or not (0). */
static int
session_blocked(
	const struct idb_session *session)
{
	const struct idb_session *before;
	int meets;

	/* Every session that was begun earlier and has not ended, whether it started or not. */
	for (before = session->connection->door->sessions_head; before != session; before = before->next) {
		/* Two that only read never wait for each other. */
		if (before->write == 0 && session->write == 0)
			continue;
		meets = session_meets(before, session);
		if (meets != 0)
			return 1;
	}

	/* Nothing is in its way. */
	return 0;
}

/* Tells whether the scopes of two sessions share a store (1) or not (0). */
static int
session_meets(
	const struct idb_session *one,
	const struct idb_session *other)
{
	const uint32_t *stores;
	size_t i;
	int found;

	/* Each store of the one is looked for in the other. */
	stores = one->scope.items;
	for (i = 0; i < one->scope.count; i++) {
		found = session_in_scope(other, stores[i]);
		if (found != 0)
			return 1;
	}

	/* They are apart. */
	return 0;
}

/* Tells whether a store is in the scope of a session (1) or not (0). */
static int
session_in_scope(
	const struct idb_session *session,
	uint32_t store)
{
	const uint32_t *stores;
	size_t i;

	/* Each store of the scope. */
	stores = session->scope.items;
	for (i = 0; i < session->scope.count; i++) {
		if (stores[i] == store)
			return 1;
	}

	/* It is not one of them. */
	return 0;
}

/*
 * Tells whether a session may use a store (1) or not (0): one of its scope, or,
 * for a change of version, any store of the shape it works on.
 */
static int
session_has_store(
	const struct idb_session *session,
	uint32_t store)
{
	const struct wb_idb_manifest_store *found;
	const struct wb_idb_manifest *shape;
	int inside;

	/* The stores of a change of version are made and removed as it goes. */
	if (session->open != NULL && session->transaction != NULL) {
		shape = wb_idb_transaction_shape(session->transaction);
		found = wb_idb_manifest_find_store(shape, store);
		return found != NULL;
	}

	/* Any other one has the scope it was begun with. */
	inside = session_in_scope(session, store);
	return inside;
}

/* Opens the transaction of a session whose turn has come, or ends the session. */
static void
session_start(
	struct idb_session *session)
{
	const struct wb_idb_manifest_store *store;
	struct wb_idb_database *database;
	const uint32_t *stores;
	enum wb_idb_result result;
	size_t i;

	/* A scope of no store, or of a store the database has not, is the page's mistake. */
	database = session->connection->database;
	stores = session->scope.items;
	if (session->scope.count == 0) {
		session_end(session, WB_IDB_FAILURE_UNKNOWN);
		return;
	}

	/* Each store of the scope. */
	for (i = 0; i < session->scope.count; i++) {
		store = wb_idb_manifest_find_store(&database->manifest, stores[i]);
		if (store == NULL) {
			session_end(session, WB_IDB_FAILURE_UNKNOWN);
			return;
		}
	}

	/* The transaction of the store. */
	result = wb_idb_transaction_open(database, session->write, &session->transaction);
	if (result != WB_IDB_OK) {
		session_end(session, wb_idb_failure_of(result));
		return;
	}

	/* From now on its requests are carried out. */
	session->started = 1;
}

/*
 * Carries out the first waiting request of a session, or a step of it, and
 * sends its result; a request the transaction cannot bear aborts it.
 */
static void
session_step(
	struct idb_session *session)
{
	struct wb_idb_request_outcome outcome;
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;
	struct wb_idb_client *client;
	struct idb_mail *mail;
	struct idb_door *door;
	enum wb_idb_result result;
	int changes;
	int shapes;
	int inside;
	int failure;
	int fatal;
	int lost;
	int full;
	int aborted;

	/* The answer, made with the request; one done in steps kept it. */
	request = session->waiting_head->request;
	answer = session->answer;
	session->answer = NULL;
	if (answer == NULL)
		answer = wb_idb_request_answer(request, WB_IDB_ANSWER_RESULT);

	/* A change of the shape names a store that may not be in the scope yet. */
	changes = request_changes(request->kind);
	shapes = request_shapes(request->kind);
	inside = 1;
	if (shapes == 0)
		inside = session_has_store(session, request->store);

	/*
	 * A store outside the scope, or a change in a transaction that only
	 * reads, would break the order of the transactions: the page's side is
	 * wrong, and the transaction goes.
	 */
	fatal = 0;
	lost = 0;
	full = 0;
	if (inside == 0 || (changes != 0 && session->write == 0)) {
		answer->failure = WB_IDB_FAILURE_UNKNOWN;
		fatal = 1;
	} else if (changes != 0) {
		/* A change; the answer and the request stay while there is more of it. */
		session_write(session, request, answer, &outcome);
		if (outcome.more != 0) {
			session->answer = answer;
			return;
		}
		fatal = outcome.fatal;
		lost = outcome.lost;

		/* Values the disk has no room for fail the commit: the transaction goes now. */
		if (outcome.result == WB_IDB_FULL && wb_idb_transaction_values_result(session->transaction) == WB_IDB_FULL)
			full = 1;
	} else {
		/* A read. */
		result = wb_idb_request_read(session->transaction, request, answer);
		answer->failure = wb_idb_failure_of(result);
		if (result == WB_IDB_LOST)
			lost = 1;
	}

	/* A damaged database is not to be used again. */
	door = session->connection->door;
	if (lost != 0)
		session->connection->database->lost = 1;

	/* The request is done: its result goes, and what it held. */
	failure = answer->failure;
	mail = session_shift(session);
	client = mail->client;
	idb_engine_post(client, answer);
	idb_engine_done(mail);

	/*
	 * A damaged database forces its connections shut, after the result and
	 * before a failure ends this transaction, so that the connection of a
	 * change of version is told too.  That ends this transaction as well,
	 * unless its commit was asked or the engine only finishes.
	 */
	if (lost != 0) {
		aborted = session->commit == 0 && client->engine->finishing == 0;
		idb_door_lose(door);
		if (aborted != 0)
			return;
	}

	/*
	 * The end of the transaction tells the same failure; a full disk is made
	 * room on before it, for what comes after.
	 */
	if (full != 0) {
		session_room_for_full_disk(session);
		idb_session_abort(session, WB_IDB_FAILURE_QUOTA);
	} else if (fatal != 0) {
		idb_session_abort(session, failure);
	}
}

/*
 * Does a request that changes the database; a put refused for the limit of
 * every site together is done once more when room could be made.
 */
static void
session_write(
	struct idb_session *session,
	const struct wb_idb_request *request,
	struct wb_idb_answer *answer,
	struct wb_idb_request_outcome *outcome)
{
	uint64_t freed;

	/* What an earlier refusal lacked says nothing of this request. */
	wb_idb_store_short_reset(session->connection->door->store);
	wb_idb_request_write(session->transaction, request, &session->run, answer, outcome);
	if (outcome->result != WB_IDB_FULL || request->kind != WB_IDB_REQUEST_PUT)
		return;

	/* Room is made, and when some was, the same put is done once more. */
	freed = session_room_for_put(session);
	if (freed == 0)
		return;
	wb_idb_request_write(session->transaction, request, &session->run, answer, outcome);
}

/*
 * Makes the room a put refused for the limit of every site together lacked,
 * removing whole sites not open when it has to; gives the bytes freed, 0 also
 * when the site's own limit refused.
 */
static uint64_t
session_room_for_put(
	struct idb_session *session)
{
	struct wb_idb_engine *engine;
	struct wb_idb_store *store;
	uint64_t lacking;
	uint64_t freed;

	/* A closing engine only finishes its commits. */
	engine = session->connection->client->engine;
	if (engine->finishing != 0)
		return 0;

	/*
	 * Nothing lacking of the whole limit: room would not help.  A count that
	 * stopped at the largest number asks for what cannot be had, and would read
	 * as a full disk.
	 */
	store = session->connection->door->store;
	lacking = wb_idb_store_short_by(store);
	if (lacking == 0 || lacking == WB_IDB_SITE_ALL_ROOM)
		return 0;
	freed = wb_idb_store_make_room(store, session->connection->site, lacking, 1);

	/* Succeeded: what was freed. */
	return freed;
}

/*
 * Removes, the first time a disk is found full, all that no page can see; no
 * whole site is removed for it.
 */
static void
session_room_for_full_disk(
	struct idb_session *session)
{
	struct wb_idb_engine *engine;
	struct wb_idb_store *store;

	/* Once in the life of the engine; the memory store is not on the disk. */
	engine = session->connection->client->engine;
	store = session->connection->door->store;
	if (engine->finishing != 0 || engine->disk_swept != 0 || store == engine->memory)
		return;
	engine->disk_swept = 1;
	(void)wb_idb_store_make_room(store, session->connection->site, WB_IDB_SITE_ALL_ROOM, 0);
}

/* Takes the first waiting request out of a session, with how far it got. */
static struct idb_mail *
session_shift(
	struct idb_session *session)
{
	struct idb_mail *mail;

	/* It leaves the queue. */
	mail = session->waiting_head;
	session->waiting_head = mail->next;
	if (session->waiting_head == NULL)
		session->waiting_tail = NULL;
	mail->next = NULL;

	/* The next request starts from nothing. */
	wb_buffer_release(&session->run.after);
	memset(&session->run, 0, sizeof(session->run));

	/* Succeeded: the caller finishes the mail. */
	return mail;
}

/*
 * Sends the ENDED of a session and frees it, with its requests not carried
 * out, which get no answer of their own; a closing connection goes with its
 * last session.
 */
static void
session_end(
	struct idb_session *session,
	int failure)
{
	struct idb_connection *connection;
	struct idb_session **link;
	struct idb_session *before;
	struct idb_door *door;
	struct idb_mail *mail;

	/* The requests that waited, and the answer of one half done. */
	while (session->waiting_head != NULL) {
		mail = session_shift(session);
		idb_engine_done(mail);
	}
	wb_idb_answer_free(session->answer);

	/* Out of its door. */
	connection = session->connection;
	door = connection->door;
	before = NULL;
	for (link = &door->sessions_head; *link != session; link = &(*link)->next)
		before = *link;
	*link = session->next;
	if (door->sessions_tail == session)
		door->sessions_tail = before;

	/* The one ENDED of the transaction; a change of version also answers its open. */
	if (session->open != NULL) {
		idb_door_upgraded(door, session, failure);
	} else {
		session->ended->failure = failure;
		idb_engine_post(connection->client, session->ended);
	}

	/* The session itself. */
	wb_vector_release(&session->scope);
	free(session);

	/* A connection that was asked to close waited for this. */
	connection->sessions--;
	if (connection->closing != 0 && connection->sessions == 0)
		idb_connection_close(connection);
}

/* Keeps how a commit went; the session is ended by the next pass, not here. */
static void
session_done(
	void *context,
	enum wb_idb_result result)
{
	struct idb_session *session;

	/* Only marks: this may come in the middle of the store's work or of a loop over the sessions. */
	session = context;
	session->result = result;
	session->finished = 1;
}

/* Tells whether a kind of request changes the database (1) or only reads it (0). */
static int
request_changes(
	int kind)
{
	int shapes;

	/* The records. */
	switch (kind) {
	case WB_IDB_REQUEST_PUT:
	case WB_IDB_REQUEST_DELETE:
	case WB_IDB_REQUEST_CLEAR:
		return 1;
	default:
		break;
	}

	/* The shape. */
	shapes = request_shapes(kind);
	return shapes;
}

/* Tells whether a kind of request changes the shape (1) or not (0). */
static int
request_shapes(
	int kind)
{
	/* The six kinds of a change of version. */
	switch (kind) {
	case WB_IDB_REQUEST_STORE_NEW:
	case WB_IDB_REQUEST_STORE_REMOVE:
	case WB_IDB_REQUEST_STORE_RENAME:
	case WB_IDB_REQUEST_INDEX_NEW:
	case WB_IDB_REQUEST_INDEX_REMOVE:
	case WB_IDB_REQUEST_INDEX_RENAME:
		return 1;
	default:
		break;
	}

	/* Everything else leaves it. */
	return 0;
}
