/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests of the IndexedDB engine that change a database: put, delete and
 * clear, and the shape of a change of version, done one at a time on an open
 * transaction (storage/indexed-transaction.h) with the answer filled in.
 *
 * The key generator of a store moves only when a put succeeds: a put that
 * fails, for whatever reason, leaves the next number as it was, so that the
 * same request done again takes the same number.
 *
 * A change of the shape that fails aborts its transaction; a put, delete or
 * clear that fails leaves the transaction to the page.  A new index is built a
 * step at a time: while more is told, the caller calls again with the same
 * request, run and answer, and may do other work in between.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_REQUEST_H
#define KEILAND_BROWSER_STORAGE_INDEXED_REQUEST_H

#include "base/base.h"
#include "storage/indexed-io.h"
#include "storage/indexed-message.h"
#include "storage/indexed-transaction.h"

#include <stdint.h>

/*
 * How far a request that is done in steps got: all zeros before the first
 * call.  The caller keeps it with the request and releases after when the
 * request is done.
 */
struct wb_idb_request_run {
	struct wb_buffer after;		/* INDEX_NEW: the key of the last record in the index */
	int started;			/* INDEX_NEW: the index is made */
	uint32_t id;			/* INDEX_NEW: its id */
};

/* How a request went. */
struct wb_idb_request_outcome {
	enum wb_idb_result result;
	int more;		/* call again with the same request */
	int fatal;		/* the transaction is to be aborted */
	int lost;		/* the database is damaged */
};

/*
 * Does a PUT, DELETE, CLEAR or shape request on a transaction and fills the
 * answer: its failure, and for a PUT that succeeds one record with the key it
 * used.  A request of another kind or a transaction that only reads fails.
 */
void wb_idb_request_write(struct wb_idb_transaction *transaction, const struct wb_idb_request *request, struct wb_idb_request_run *run, struct wb_idb_answer *answer, struct wb_idb_request_outcome *outcome);

#endif
