/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The messages between a client of the IndexedDB engine (the thread of a
 * window) and the thread of the engine: requests go to the engine, answers
 * come back.  Both are plain memory of the C library, so that either thread
 * may free what it is given.
 *
 * A request is made by the client, who fills its members and gives it to the
 * engine; from then on the engine owns it and frees it.  Every answer a
 * request is sure to need is made together with the request, so that the end
 * of a transaction, a close or a failure reaches the client even when no
 * memory is left.  An answer taken from a request belongs to whoever took it,
 * and is freed by the thread that reads it.
 *
 * The client gives the numbers of its requests, connections and transactions,
 * from 1 up and never twice, so that it may send a transaction, its requests
 * and its commit without waiting for an answer.  The ids of new object stores
 * and indexes are counted by the client too (from next_store and next_index
 * of the shape it was told) and sent along.
 *
 * Everything here is pure C over base/ and libc: no threads, no clocks, no
 * global state.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_MESSAGE_H
#define KEILAND_BROWSER_STORAGE_INDEXED_MESSAGE_H

#include "base/base.h"
#include "storage/indexed-io.h"
#include "storage/indexed-manifest.h"

#include <stddef.h>
#include <stdint.h>

/* Why something did not happen; the caller names the exception. */
enum wb_idb_failure {
	WB_IDB_FAILURE_NONE,
	WB_IDB_FAILURE_CONSTRAINT,	/* ConstraintError */
	WB_IDB_FAILURE_QUOTA,		/* QuotaExceededError */
	WB_IDB_FAILURE_UNREADABLE,	/* NotReadableError */
	WB_IDB_FAILURE_VERSION,		/* VersionError */
	WB_IDB_FAILURE_ABORTED,		/* AbortError */
	WB_IDB_FAILURE_UNKNOWN		/* UnknownError */
};

/* What a request asks for. */
enum wb_idb_request_kind {
	/* the names of a storage key */
	WB_IDB_REQUEST_OPEN,
	WB_IDB_REQUEST_DELETE_DATABASE,
	WB_IDB_REQUEST_DATABASES,
	WB_IDB_REQUEST_ESTIMATE,
	/* a connection */
	WB_IDB_REQUEST_CLOSE,
	WB_IDB_REQUEST_TOLD,
	/* a transaction */
	WB_IDB_REQUEST_BEGIN,
	WB_IDB_REQUEST_COMMIT,
	WB_IDB_REQUEST_ABORT,
	/* in a transaction: records */
	WB_IDB_REQUEST_PUT,
	WB_IDB_REQUEST_DELETE,
	WB_IDB_REQUEST_CLEAR,
	WB_IDB_REQUEST_GET,
	WB_IDB_REQUEST_GET_ALL,
	WB_IDB_REQUEST_COUNT,
	WB_IDB_REQUEST_CURSOR,
	/* in a change of version: the shape */
	WB_IDB_REQUEST_STORE_NEW,
	WB_IDB_REQUEST_STORE_REMOVE,
	WB_IDB_REQUEST_STORE_RENAME,
	WB_IDB_REQUEST_INDEX_NEW,
	WB_IDB_REQUEST_INDEX_REMOVE,
	WB_IDB_REQUEST_INDEX_RENAME
};

/* The direction of a read. */
enum wb_idb_direction {
	WB_IDB_NEXT,
	WB_IDB_NEXT_UNIQUE,
	WB_IDB_PREV,
	WB_IDB_PREV_UNIQUE
};

/* What an answer tells. */
enum wb_idb_answer_kind {
	WB_IDB_ANSWER_RESULT,		/* a request (number) is done, or failed */
	WB_IDB_ANSWER_UPGRADE,		/* the change of version of an OPEN runs: transaction, version from, shape */
	WB_IDB_ANSWER_BLOCKED,		/* an OPEN or a DELETE_DATABASE waits for open connections */
	WB_IDB_ANSWER_ENDED,		/* a transaction completed (NONE) or was aborted */
	WB_IDB_ANSWER_VERSION_CHANGE,	/* a connection is asked to close: from, to (to 0: deleted), serial */
	WB_IDB_ANSWER_CLOSED,		/* a connection was closed by the engine */
	WB_IDB_ANSWER_NOTE		/* one line for the console */
};

/*
 * One thing asked of the engine.  Each kind uses the members that its comment
 * names; the others stay zero.  The buffers, the names, the scope and the key
 * path are owned by the request.
 */
struct wb_idb_request {
	struct wb_idb_request *next;	/* in the list of the requests that wait */
	int kind;			/* enum wb_idb_request_kind */
	uint64_t number;		/* of the request, connection and transaction: given by the client, */
	uint64_t connection;		/* 1 and up, never used twice by one client */
	uint64_t transaction;
	struct wb_units name;		/* a database, a store or an index */
	uint64_t version;		/* OPEN: 0 for none asked; TOLD: the serial of the VERSION_CHANGE */
	int write;			/* BEGIN */
	struct wb_vector scope;		/* BEGIN: uint32_t, the ids of the stores */
	uint32_t store;
	uint32_t index;			/* 0: the store itself */
	uint32_t id;			/* STORE_NEW, INDEX_NEW: the id the client expects */
	struct wb_idb_manifest_path path;	/* STORE_NEW, INDEX_NEW: the key path */
	int auto_increment;		/* STORE_NEW */
	int unique;			/* INDEX_NEW */
	int multi_entry;		/* INDEX_NEW */
	struct wb_buffer key;		/* PUT: comparison bytes */
	struct wb_buffer original;	/* PUT: the key with -0 kept, or empty */
	struct wb_buffer value;		/* PUT: the value */
	int add;			/* PUT: refuse a key that is there */
	int generate;			/* PUT: make the key */
	int inject;			/* PUT: the key goes into the value */
	struct wb_buffer lower;		/* DELETE, GET, GET_ALL, COUNT, CURSOR: comparison bytes; empty: no bound */
	struct wb_buffer upper;
	int lower_including;
	int upper_including;
	int direction;			/* enum wb_idb_direction */
	int keys_only;
	uint32_t count;			/* GET_ALL: the most records, 0 for all; CURSOR: how many steps, 1 and up */
	struct wb_buffer at;		/* CURSOR: the record it is on; empty: not on any yet */
	struct wb_buffer at_primary;
	struct wb_buffer target;	/* CURSOR: continue(key), continuePrimaryKey(key, primary); or empty */
	struct wb_buffer target_primary;
	struct wb_idb_answer *spare;	/* the empty answers made with it, linked by next */
};

/* One record of an answer; its buffers are owned by the answer. */
struct wb_idb_record {
	struct wb_buffer key;		/* comparison bytes; for a store primary is empty */
	struct wb_buffer primary;
	struct wb_buffer shown_key;	/* with -0 kept; empty when the same */
	struct wb_buffer shown_primary;
	struct wb_buffer value;
	int inject;			/* the primary key goes into the value at the store's key path */
};

/* One database DATABASES tells of. */
struct wb_idb_database_info {
	struct wb_units name;
	uint64_t version;
};

/*
 * One thing told to a client.  The answer owns its records, its shape, its
 * list of databases, its name and its site.  Whoever fills the answer adds to
 * bytes the lengths of what it puts in, for the limit of the answers a client
 * has not taken.
 */
struct wb_idb_answer {
	struct wb_idb_answer *next;	/* in the list of spare answers or of answers not taken */
	int kind;			/* enum wb_idb_answer_kind */
	int failure;			/* enum wb_idb_failure */
	uint64_t number;
	uint64_t connection;
	uint64_t transaction;
	uint64_t serial;
	uint64_t from;
	uint64_t to;
	uint64_t count;			/* COUNT; ESTIMATE: from the usage, to the quota */
	struct wb_vector records;	/* struct wb_idb_record: GET, GET_ALL, CURSOR (0 or 1); PUT: the key */
	struct wb_idb_manifest *shape;	/* OPEN's result, UPGRADE: without leaves and values */
	struct wb_vector databases;	/* struct wb_idb_database_info: DATABASES */
	int note;
	struct wb_units name;		/* NOTE: empty when about another storage key */
	struct wb_buffer site;		/* NOTE: empty when about another storage key */
	size_t bytes;			/* what it holds, for the limit of answers not taken */
};

/*
 * Makes a request of a kind, with the empty answers it is sure to need: 6 for
 * OPEN (BLOCKED, UPGRADE, ENDED, RESULT, VERSION_CHANGE and CLOSED), 2 for
 * DELETE_DATABASE, 1 for BEGIN (its ENDED), none for CLOSE, TOLD, COMMIT and
 * ABORT, and 1 for every other kind.  Returns NULL without memory.
 */
struct wb_idb_request *wb_idb_request_new(int kind);

/* Frees a request with what it holds and its spare answers not taken; NULL does nothing. */
void wb_idb_request_free(struct wb_idb_request *request);

/* Gives what a waiting request counts against the limit of a client: its buffers, names and scope, and a fixed 256. */
size_t wb_idb_request_bytes(const struct wb_idb_request *request);

/* Makes an empty answer of a kind; NULL without memory. */
struct wb_idb_answer *wb_idb_answer_new(int kind);

/*
 * Takes one of the spare answers of a request and gives it the kind and the
 * request's number, connection and transaction; NULL when none is left.
 */
struct wb_idb_answer *wb_idb_request_answer(struct wb_idb_request *request, int kind);

/* Frees an answer with what it holds, not the answers after it; NULL does nothing. */
void wb_idb_answer_free(struct wb_idb_answer *answer);

/* Adds an empty record to an answer; NULL without memory.  The pointer holds until the next one is added. */
struct wb_idb_record *wb_idb_answer_record(struct wb_idb_answer *answer);

/* Gives the failure a result of the store is told as. */
int wb_idb_failure_of(enum wb_idb_result result);

#endif
