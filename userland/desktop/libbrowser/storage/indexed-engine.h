/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread of the IndexedDB engine and the door a window uses it by.
 *
 * One engine serves one instance of the program.  Its thread (named
 * WB_IDB_ENGINE_THREAD, started by the first request sent) owns every store,
 * database and transaction.  A window (or a worker) is a client of it: it
 * sends requests without waiting for the disk, and takes the answers when it
 * is told there are some.
 *
 * What a client may rely on:
 *
 *  - The requests of one client are handled in the order they were sent.  The
 *    opens and deletes of one database, from any client, are answered in the
 *    order the engine took them; their answers, and those of DATABASES, may
 *    come after those of requests sent later.
 *  - A client names a connection (in CLOSE or BEGIN) only after the open that
 *    made it was answered.
 *  - The answers wait in a list of the client.  When the list gets its first
 *    answer the ring of the client is called; after a ring, take until NULL
 *    (the next ring comes only after a take found nothing), or ring oneself.
 *    A ring that fails is tried again 50 ms later, while answers wait.
 *  - wb_idb_client_leave does not wait.  What the client sent before it is
 *    handled; after it returns no ring comes and no answer arrives.
 *
 * The ring is called from the engine's thread while the engine's lock is
 * held: it must not call any function of the engine, and no holder of a lock
 * it takes may call the engine.
 *
 * The functions of one client are called from one thread at a time; different
 * clients may be used from different threads.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_ENGINE_H
#define KEILAND_BROWSER_STORAGE_INDEXED_ENGINE_H

#include "base/base.h"
#include "storage/indexed-io.h"
#include "storage/indexed-message.h"
#include "storage/queue.h"

#include <stddef.h>

/* The name of the engine's thread (base/thread.h). */
#define WB_IDB_ENGINE_THREAD		"browser-indexed"

/*
 * The most bytes of requests of one client that are not done yet; a request
 * that would pass it is refused.  COMMIT, ABORT, CLOSE and TOLD are never
 * refused for it.
 */
#define WB_IDB_ENGINE_REQUEST_LIMIT	(256UL * 1024UL * 1024UL)

/*
 * The most bytes of answers a client may leave untaken before the engine
 * stops handling the requests of its transactions.
 */
#define WB_IDB_ENGINE_ANSWER_LIMIT	(256UL * 1024UL * 1024UL)

struct wb_idb_engine;
struct wb_idb_client;

/*
 * Makes an engine.  No thread is started yet.
 *
 * queue: the storage queue the databases are kept through, or NULL to keep
 *        everything in memory only.  Closed only after the engine.
 * calls: NULL for the real hash, random numbers and clocks; otherwise those
 *        given (NULL members are the real ones).  Its wake is not used: the
 *        engine has its own.
 * Returns 0, EINVAL (engine NULL), ENOTSUP (the program gave no threads) or
 * ENOMEM; on failure *engine is NULL.
 */
int wb_idb_engine_open(struct wb_storage_queue *queue, const struct wb_idb_io_calls *calls, struct wb_idb_engine **engine);

/*
 * Ends an engine: the requests already sent are handled, the transactions
 * that were asked to commit are written, the others are aborted, and the
 * thread is stopped.  Every client should have left; one that did not is
 * freed here and must not be used again.  NULL does nothing.
 */
void wb_idb_engine_close(struct wb_idb_engine *engine);

/*
 * Makes a client of an engine for one storage key.
 *
 * key:    length bytes (not 0), copied.
 * memory: not 0 for a client whose databases are never written to the disk
 *         (a frame whose top is opaque); they are deleted when the last
 *         memory client of the key leaves.
 * ring:   tells that answers wait; returns 0, or another number when it could
 *         not tell (it is tried again).  Not NULL.
 * Returns 0, EINVAL, ENOMEM or ECANCELED (the engine is closing); on failure
 * *client is NULL.
 */
int wb_idb_client_open(struct wb_idb_engine *engine, const unsigned char *key, size_t length, int memory, int (*ring)(void *context), void *context, struct wb_idb_client **client);

/*
 * Sends a request (made by wb_idb_request_new).  Returns 0 when the engine
 * took it, and owns it from then on; otherwise it stays the caller's: EINVAL
 * (a missing argument), ENOBUFS (the requests of this client waiting are too
 * many bytes), ECANCELED (the engine is closing), ENOMEM, or EAGAIN (the
 * engine's thread could not be started; a later send tries again).
 */
int wb_idb_client_send(struct wb_idb_client *client, struct wb_idb_request *request);

/*
 * Gives the next answer of a client, NULL when none waits.  The caller frees
 * it (wb_idb_answer_free).
 */
struct wb_idb_answer *wb_idb_client_take(struct wb_idb_client *client);

/*
 * Ends a client: the transactions asked to commit are still written, the
 * others are aborted, its connections are closed and the answers are thrown
 * away.  The pointer must not be used after the call.  NULL does nothing.
 */
void wb_idb_client_leave(struct wb_idb_client *client);

#endif
