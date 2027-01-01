/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the IndexedDB engine (storage/indexed-engine.h), shared by the
 * files that make it up.
 *
 * There is one lock, engine->lock.  It guards only the members that are marked
 * "under the lock"; everything else belongs to the engine's thread (and, once
 * that thread has been joined or before it started, to the thread that closes
 * the engine or sends the first request).  No function of a store, a
 * transaction or the queue is called while it is held; the ring of a client is
 * the one call made under it.
 *
 * The objects and their lives:
 *
 *  - A client is made by the thread of a window and freed by the engine's
 *    thread, once it has left and has no connection and no request left at a
 *    door.
 *  - A door (a store, a storage key and a name) orders the opens and deletes
 *    of one database (storage/indexed-door.c).  It is made by the first of
 *    them and freed, at the end of a round, when it holds no request, no
 *    connection and no transaction.  An open that needs a change of version,
 *    or a delete, waits at the head of it until the connections of the
 *    database are told and gone, and no other request of the door goes on
 *    while a change of version runs (storage/indexed-door-change.c).
 *  - A listing is one DATABASES request being answered, a database a round.
 *  - A connection is made by an open that succeeds (or begins a change of
 *    version); it holds one use of its database and goes once it is closed
 *    and has no transaction.
 *  - A session is one transaction as the client sees it, from BEGIN (or the
 *    change of version) to the ENDED answer (storage/indexed-session.c).
 *
 * A database that turns out damaged is forced shut (idb_door_lose): its
 * transactions not asked to commit are aborted, it is set aside, and each
 * connection is told CLOSED once its last transaction has ended.
 *
 * A put refused for the limit of every site together is tried once more after
 * room was made (storage/indexed-session.c); a commit or a batch of values that
 * finds the disk full aborts its transaction, and the first time in the life of
 * the engine removes what no page can see.  A closing engine does neither.
 *
 * What a store tells of by its note goes as a NOTE answer to the client whose
 * request is carried out, otherwise to a client of the storage key it names; a
 * client of another storage key is told neither that key nor the database.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_ENGINE_INTERNAL_H
#define KEILAND_BROWSER_STORAGE_INDEXED_ENGINE_INTERNAL_H

#include "base/base.h"
#include "base/thread.h"
#include "storage/indexed-engine.h"
#include "storage/indexed-io.h"
#include "storage/indexed-message.h"
#include "storage/indexed-request.h"
#include "storage/indexed-site.h"
#include "storage/indexed-transaction.h"

#include <stddef.h>
#include <stdint.h>

/* One request on its way, with who sent it.  A mail with no request says that its client left. */
struct idb_mail {
	struct idb_mail *next;		/* in the arrived list (under the lock), the backlog, a door or a session */
	struct wb_idb_client *client;
	struct wb_idb_request *request;	/* owned by the mail; NULL: the client left */
	size_t bytes;			/* counted against the client until the request is done */
};

/* What the head of a door waits for. */
enum idb_door_state {
	IDB_DOOR_IDLE,		/* nothing: the head has not been looked at */
	IDB_DOOR_TELLING,	/* each connection was asked to close and has not answered yet */
	IDB_DOOR_CLOSING,	/* the connections are all to go */
	IDB_DOOR_CHANGING	/* the change of version runs; its open is held by its session */
};

/* One connection of a client to a database (the engine's thread only). */
struct idb_connection {
	struct idb_connection *next;		/* in its door */
	struct idb_connection *client_next;	/* in its client */
	struct wb_idb_client *client;
	struct idb_door *door;
	uint64_t number;			/* given by the client */
	struct wb_idb_site *site;
	struct wb_idb_database *database;	/* one use of it */
	size_t sessions;			/* its transactions not yet ended */
	int closing;				/* goes when sessions is 0 */
	int forced;				/* the engine shut it: it is told CLOSED when it goes */
	int told;				/* it answered the change of version that waits */
	struct wb_idb_answer *closed;		/* made with its open, for CLOSED; NULL once sent */
	struct wb_idb_answer *version_change;	/* made with its open, for the first time it is asked; NULL once used */
};

/* One transaction of a connection (the engine's thread only). */
struct idb_session {
	struct idb_session *next;		/* in its door, in the order of BEGIN */
	struct idb_connection *connection;
	uint64_t number;			/* given by the client */
	int write;
	struct wb_vector scope;			/* uint32_t, the ids of the stores */
	struct idb_mail *waiting_head;		/* the requests not yet carried out */
	struct idb_mail *waiting_tail;
	struct wb_idb_answer *answer;		/* of the first of them while it is done in steps */
	struct wb_idb_request_run run;		/* how far that one got */
	uint64_t turn;				/* the engine's turn it last had */
	int started;				/* its transaction was opened */
	int commit;				/* COMMIT was received: nothing more is taken for it */
	struct wb_idb_transaction *transaction;	/* NULL until it starts, and once committed or aborted */
	struct wb_idb_answer *ended;		/* the ENDED answer, made before it was needed */
	int finished;				/* the commit is done: result says how */
	enum wb_idb_result result;
	struct idb_mail *open;			/* a change of version: the OPEN that asked for it; NULL otherwise */
	int fresh;				/* a change of version of a database it made */
};

/* The door of one database (the engine's thread only). */
struct idb_door {
	struct idb_door *next;			/* in the engine */
	struct wb_idb_store *store;		/* the engine's kept or memory store */
	struct wb_buffer key;			/* the storage key */
	struct wb_units name;			/* of the database */
	struct idb_mail *waiting_head;		/* the opens and deletes, in order */
	struct idb_mail *waiting_tail;
	struct idb_connection *connections;
	struct idb_session *sessions_head;	/* in the order of BEGIN */
	struct idb_session *sessions_tail;
	int state;				/* enum idb_door_state, of the head of the queue */
	uint64_t serial;			/* of the last question to the connections */
	uint64_t from;				/* the versions of that question; to 0: a delete */
	uint64_t to;
};

/* One DATABASES request being answered (the engine's thread only). */
struct idb_listing {
	struct idb_listing *next;		/* in the engine, first come first */
	struct idb_mail *mail;			/* owned until the answer is posted */
	struct wb_idb_answer *answer;		/* its databases hold the names; version 0 until read */
	size_t read;				/* the databases whose version was looked for */
};

/* One client of the engine. */
struct wb_idb_client {
	struct wb_idb_engine *engine;		/* never changes */
	struct wb_buffer key;			/* the storage key; never changes */
	int memory;				/* never written to the disk; never changes */

	/* Under the lock. */
	struct wb_idb_client *next;		/* in the engine */
	int (*ring)(void *context);		/* NULL once it left */
	void *context;
	struct wb_idb_answer *answers_head;	/* not yet taken */
	struct wb_idb_answer *answers_tail;
	size_t answer_bytes;			/* of those */
	size_t request_bytes;			/* of the requests sent and not yet done */
	struct idb_mail *leave;			/* the mail that says it left, made with the client; NULL once sent */
	int ended;				/* it left: nothing more is told */
	int rung;				/* a ring told of the answers, and no take found none since */
	int ring_again;				/* a ring failed: try again at ring_at */
	uint64_t ring_at;

	/* The engine's thread only. */
	int left;				/* the leave was read */
	struct idb_connection *connections;
	size_t waiting;				/* requests the doors and listings still hold */
};

/* One engine. */
struct wb_idb_engine {
	struct wb_idb_io_calls given;		/* what the program or the test gave; NULL members: the real ones */
	struct wb_idb_io_calls calls;		/* what the kept store is given; its context is the engine */
	struct wb_mutex lock;
	struct wb_cond work;			/* the engine's thread sleeps on it */

	/* Under the lock. */
	struct wb_thread thread;		/* started by the first send */
	struct idb_mail *arrived_head;		/* sent and not yet read by the thread */
	struct idb_mail *arrived_tail;
	struct wb_idb_client *clients;
	int woken;				/* something happened that no list shows */
	int closing;

	/* The engine's thread only. */
	struct wb_idb_store *kept;		/* the ordinary clients': on disk, or in memory without a queue */
	struct wb_idb_store *memory;		/* the memory clients'; NULL until the first of them */
	struct idb_mail *backlog_head;		/* read and not yet handled */
	struct idb_mail *backlog_tail;
	struct idb_door *doors;
	uint64_t turns;				/* the requests of transactions given a turn so far */
	struct idb_listing *listings_head;
	struct idb_listing *listings_tail;
	int finishing;				/* closing: only the commits are finished */
	int disk_swept;				/* room was made once for a full disk */
	struct wb_idb_client *serving;		/* whose request is carried out now, NULL for none; told the notes */
};

/* The engine's monotonic clock, in ms. */
uint64_t idb_engine_now_ms(const struct wb_idb_engine *engine);

/*
 * The store a client's databases are kept in; NULL when the memory store could
 * not be made.  The engine's thread only.
 */
struct wb_idb_store *idb_engine_store(struct wb_idb_client *client);

/*
 * Gives a client an answer and rings when it is the first one.  Takes the
 * answer; NULL does nothing.  An answer for a client that left is freed.
 * Nothing is allocated.
 */
void idb_engine_post(struct wb_idb_client *client, struct wb_idb_answer *answer);

/*
 * Answers a mail with a failure, when its request has an answer left (ENDED
 * for BEGIN, RESULT for the others), and finishes it as idb_engine_done does.
 */
void idb_engine_fail(struct idb_mail *mail, int failure);

/* Finishes a mail: its bytes no longer count against the client, and the request and the mail are freed. */
void idb_engine_done(struct idb_mail *mail);

/* Tells whether a client left too many bytes of answers untaken (1) or not (0). */
int idb_engine_client_full(struct wb_idb_client *client);

/*
 * The doors (storage/indexed-door.c).  Accept takes over a mail about the
 * databases (OPEN, DELETE_DATABASE, DATABASES, CLOSE, TOLD).  Work goes on
 * until the deadline and returns 1 when more can be done at once.
 */
void idb_door_accept(struct wb_idb_engine *engine, struct idb_mail *mail);
int idb_doors_work(struct wb_idb_engine *engine, uint64_t deadline_ms);

/* Gives a client's connection of a number, NULL when it has none. */
struct idb_connection *idb_connection_find(struct wb_idb_client *client, uint64_t number);

/* Closes a connection, at once or when its last transaction ends; then it is freed. */
void idb_connection_close(struct idb_connection *connection);

/*
 * Forces shut every connection of a door, whose database is damaged: the
 * transactions not asked to commit are aborted, the database is set aside and
 * each connection is closed, to be told CLOSED when it goes.  Does nothing on
 * a door with no connection or in a closing engine; calling it again goes on
 * with what could not be done for lack of memory.
 */
void idb_door_lose(struct idb_door *door);

/* Drops the waiting requests of a client that left and closes its connections. */
void idb_door_client_left(struct wb_idb_client *client);

/* Gives a copy of a shape without leaves and values, NULL without memory, and what it counts against a client's limit. */
struct wb_idb_manifest *idb_door_shape(const struct wb_idb_manifest *manifest);
size_t idb_door_shape_bytes(const struct wb_idb_manifest *shape);

/*
 * The change of version (storage/indexed-door-change.c).  Ask tells every
 * connection of a door that is not closing to close; the head then waits.
 * Ready tells whether the head of a door can go on (1) or has to wait (0), and
 * advance moves a waiting one on.  Upgrade begins the change of version of
 * the open in mail, taking the one use of database (NULL: the database is made)
 * and the mail.  Upgraded ends it when its transaction ended with failure: it
 * tells the ENDED and the result and lets the door go on.
 */
void idb_door_ask(struct idb_door *door, uint64_t from, uint64_t to);
int idb_door_ready(const struct idb_door *door);
void idb_door_advance(struct idb_door *door);
void idb_door_upgrade(struct idb_door *door, struct idb_mail *mail, struct wb_idb_site *site, struct wb_idb_database *database, uint64_t version);
void idb_door_upgraded(struct idb_door *door, struct idb_session *session, int failure);

/*
 * The transactions (storage/indexed-session.c).  Accept takes over a mail of
 * a transaction (BEGIN, COMMIT, ABORT and every request in one).  Work goes
 * on until the deadline and returns 1 when more can be done at once.
 */
void idb_session_accept(struct wb_idb_engine *engine, struct idb_mail *mail);
int idb_sessions_work(struct wb_idb_engine *engine, uint64_t deadline_ms);

/* Ends a transaction that was not handed to the store to commit; its ENDED tells the failure. */
void idb_session_abort(struct idb_session *session, int failure);

/* Aborts the transactions of a client that left, but those it asked to commit. */
void idb_sessions_client_left(struct wb_idb_client *client);

/* Gives the number of transactions asked to commit that have not ended: what a close waits for. */
size_t idb_sessions_committing(const struct wb_idb_engine *engine);

#endif
