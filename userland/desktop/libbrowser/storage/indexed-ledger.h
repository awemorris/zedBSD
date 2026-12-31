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
 * A database set aside is kept for WB_IDB_LEDGER_ASIDE_DAYS days.  Once it is
 * older, its records are removed (M first) after a later write: the C still
 * lists it until a read of the site finds no record of it left.  Only the
 * records of a C that may be trusted are removed
 * (wb_idb_repair_sole_catalogue), and C itself is not written.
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

/* The days a database set aside is kept: after them its records go. */
#define WB_IDB_LEDGER_ASIDE_DAYS	30U

/*
 * A clock that says today is this many days or more after the last day any
 * catalogue was used is not believed, and the 30 days remove nothing then.
 */
#define WB_IDB_LEDGER_CLOCK_DAYS	366U

/* What one C says of a site not read yet; the key is the ledger's. */
struct wb_idb_ledger_site {
	struct wb_buffer key;		/* the storage key */
	uint64_t h;
	uint64_t number;		/* the collision number of its C */
	uint32_t day;			/* last used */
	uint64_t used;
	size_t asides;			/* databases set aside that its C lists */
};

/* The rows of a store's sites not read yet and the sum of their bytes. */
struct wb_idb_ledger {
	struct wb_vector sites;		/* struct wb_idb_ledger_site */
	uint64_t used;
	int clock_doubted;		/* set by wb_idb_ledger_expire: the 30 days remove nothing */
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

/*
 * Gives what a row counts of a catalogue of the hash h: the bytes of the
 * databases it lists and those of wb_idb_ledger_aside_used.
 */
uint64_t wb_idb_ledger_catalogue_used(struct wb_idb_io *io, uint64_t h, const struct wb_idb_catalogue *catalogue);

/* Tells whether a database (h, k, database) still has its M, a leaf, a log record or a value. */
int wb_idb_ledger_has_record(struct wb_idb_io *io, uint64_t h, uint64_t k, uint64_t database);

/*
 * The 30 days of the sites not read: removes, after a later write, the records
 * of every database set aside longer ago than WB_IDB_LEDGER_ASIDE_DAYS before
 * day (today, in days since 1970).  Without memory some are left.  With a day
 * WB_IDB_LEDGER_CLOCK_DAYS or more after the latest one of the rows, nothing
 * is removed and clock_doubted is set.
 */
void wb_idb_ledger_expire(struct wb_idb_ledger *ledger, struct wb_idb_io *io, uint32_t day);

/* The same for one site, whose storage key is site and hash h. */
void wb_idb_ledger_expire_site(struct wb_idb_io *io, uint64_t h, const struct wb_buffer *site, uint32_t day);

/* Tells whether a database set aside on the day aside is older than WB_IDB_LEDGER_ASIDE_DAYS on the day today. */
int wb_idb_ledger_expired(uint32_t aside, uint32_t today);

#endif
