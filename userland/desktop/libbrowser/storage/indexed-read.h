/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reads of an IndexedDB transaction: get, getAll, count and the steps of a
 * cursor, over an object store or an index.
 *
 * All of them are one walk over one tree as the transaction sees it.  The
 * engine keeps nothing between requests: a cursor's place is held by the page
 * and comes with each request, so puts and deletes made between two steps are
 * seen as the specification says.
 *
 * The keys of an index tree are the index key followed by the primary key.
 * The bounds of a request are bounds of the index key only; an index key ends
 * by itself and no key starts with the byte 0xff, so the whole keys of one
 * index key lie between that key and that key followed by 0xff.
 *
 * Everything is called from the one thread of the engine; there is no lock
 * here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_READ_H
#define KEILAND_BROWSER_STORAGE_INDEXED_READ_H

#include "storage/indexed-io.h"
#include "storage/indexed-message.h"
#include "storage/indexed-transaction.h"

/* The most bytes of keys and values one answer holds; more fails the request. */
#define WB_IDB_READ_BYTES_MAX	(256UL * 1024UL * 1024UL)

/*
 * Carries out a GET, GET_ALL, COUNT or CURSOR request and fills the answer
 * with its records (or its count), adding the lengths of what it puts in to
 * the answer's bytes.  The failure of the answer is the caller's to set.
 * Returns WB_IDB_OK (also when nothing is found), WB_IDB_NO_MEMORY,
 * WB_IDB_FAILED (a missing argument, another kind of request, or an answer
 * past WB_IDB_READ_BYTES_MAX), WB_IDB_UNREADABLE (something cannot be read
 * now) or WB_IDB_LOST (the database is damaged).  On failure the answer has
 * no record.
 */
enum wb_idb_result wb_idb_request_read(struct wb_idb_transaction *transaction, const struct wb_idb_request *request, struct wb_idb_answer *answer);

#endif
