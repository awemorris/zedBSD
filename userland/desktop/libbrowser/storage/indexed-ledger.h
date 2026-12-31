/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ledger of the sites on disk that are not in memory: how many bytes each
 * catalogue C says its storage key keeps, so that the limit of every site
 * together counts the sites no page has opened.
 *
 * It is read once, from every C of the table of names that reads well: a
 * damaged one or one that cannot be known gives no row, since what it keeps
 * cannot be told.  A row counts the bytes of the databases its C lists and of
 * the databases set aside whose bytes are known and that still have a record.
 * A site read into memory takes its rows out, and counts itself from then on.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_LEDGER_H
#define KEILAND_BROWSER_STORAGE_INDEXED_LEDGER_H

#include "base/base.h"
#include "storage/indexed-catalogue.h"
#include "storage/indexed-io.h"

#include <stddef.h>
#include <stdint.h>

/* What one C says of a site not read yet; the key is the ledger's. */
struct wb_idb_ledger_site {
	struct wb_buffer key;		/* the storage key */
	uint64_t h;
	uint64_t number;		/* the collision number of its C */
	uint32_t day;			/* last used */
	uint64_t used;
};

/* The rows of a store's sites not read yet and the sum of their bytes. */
struct wb_idb_ledger {
	struct wb_vector sites;		/* struct wb_idb_ledger_site */
	uint64_t used;
};

/*
 * Reads every catalogue into a ledger, which it first makes empty.  Returns
 * WB_IDB_OK, WB_IDB_NO_MEMORY or WB_IDB_STOPPED (the names are not known); on
 * failure the ledger holds nothing.  Nothing is written or removed.
 */
enum wb_idb_result wb_idb_ledger_read(struct wb_idb_io *io, struct wb_idb_ledger *ledger);

/* Takes out every row of a storage key, and its bytes out of the sum. */
void wb_idb_ledger_take(struct wb_idb_ledger *ledger, const unsigned char *key, size_t length);

/* Frees the rows of a ledger and leaves it empty. */
void wb_idb_ledger_release(struct wb_idb_ledger *ledger);

/*
 * Gives the bytes of the databases a catalogue of the hash h sets aside, those
 * whose bytes are known and that still have a record.  The names have to be
 * listed already.
 */
uint64_t wb_idb_ledger_aside_used(struct wb_idb_io *io, uint64_t h, const struct wb_idb_catalogue *catalogue);

#endif
