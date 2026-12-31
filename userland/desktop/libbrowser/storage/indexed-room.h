/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The limits of what IndexedDB keeps, and the counting against them: one
 * budget of all sites and one room for each.  It only counts; it has no
 * records and no clock.
 *
 * A site's bytes are those that are there for sure (settled) and those of
 * writes no commit has finished yet (open).  The budget's used is the sum of
 * both over every site, and of the sites not read yet (the ledger of
 * storage/indexed-ledger.h).  Every count stops at the largest number rather
 * than wrap, and none goes below zero.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_ROOM_H
#define KEILAND_BROWSER_STORAGE_INDEXED_ROOM_H

#include <stdint.h>

/* The most bytes every site of a store on disk takes together. */
#define WB_IDB_ROOM_ALL_MAX		(UINT64_C(4) * 1024U * 1024U * 1024U)

/* The most bytes one site of a store on disk takes, unless it has more already. */
#define WB_IDB_ROOM_SITE_MAX		(UINT64_C(1) * 1024U * 1024U * 1024U)

/* The most bytes one site of a store in memory only takes. */
#define WB_IDB_ROOM_MEMORY_SITE_MAX	(UINT64_C(64) * 1024U * 1024U)

/*
 * What every site of a store takes together and may take.  short_by is what
 * the last refusal that was for this limit alone lacked, 0 when it was for a
 * site's own limit.  held_down tells that the limit was raised to what the
 * sites already had at the start.
 */
struct wb_idb_budget {
	uint64_t used;
	uint64_t limit;
	uint64_t short_by;
	int held_down;
};

/* What one site takes and may take, counted into the budget of its store. */
struct wb_idb_room {
	struct wb_idb_budget *budget;
	uint64_t settled;
	uint64_t open;
	uint64_t limit;
};

/*
 * Counts bytes of a write that is about to be made as open.  Returns
 * WB_IDB_OK, or WB_IDB_FULL when the site's or the budget's limit would be
 * passed, with nothing changed but the budget's short_by.
 */
int wb_idb_room_take(struct wb_idb_room *room, uint64_t bytes);

/* Takes open bytes back: the write they were for did not happen or was removed. */
void wb_idb_room_give(struct wb_idb_room *room, uint64_t bytes);

/* Moves open bytes to settled: the commit they were for is on the disk. */
void wb_idb_room_land(struct wb_idb_room *room, uint64_t bytes);

/* Replaces the settled bytes of a site with a new count. */
void wb_idb_room_settle(struct wb_idb_room *room, uint64_t settled);

/* Adds two counts, stopping at the largest number. */
uint64_t wb_idb_room_add(uint64_t left, uint64_t right);

/* Takes a count from another, stopping at zero. */
uint64_t wb_idb_room_less(uint64_t from, uint64_t bytes);

#endif
