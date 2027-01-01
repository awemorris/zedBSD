/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sites of the IndexedDB engine: which databases each storage key has,
 * and their making, deleting and setting aside.  One store holds every site
 * of an instance, with the layer over the storage queue and the leaf cache.
 *
 * The catalogue C of a storage key lists its databases.  A database is made
 * by writing its M first and then C; it is deleted by removing its M first,
 * then writing C, then removing the rest.  Every change of C and every remove
 * of an M is waited for.  A creation or a deletion that could not remove an M
 * leaves it to be removed again, and nothing of the site is opened, made or
 * deleted before it is.  A database that is set aside leaves the list but
 * keeps every record; until C says so, nothing of the site is opened.
 *
 * Each site keeps to its own limit of bytes and every site of a store on disk
 * to one limit together (storage/indexed-room.h).  A store on disk decides
 * them when it opens its first site, from the free space and what every C
 * says is kept: the whole limit is the smaller of 4 GiB and a fifth of the
 * free space and the kept bytes together (4 GiB when the free space is not
 * known), and a site's the smaller of 1 GiB and a quarter of the whole;
 * neither is ever below what is kept already.  A store in memory only gives
 * each site 64 MiB.
 *
 * A database deleted while a checkpoint or a change of version of it still
 * runs is marked removed (struct wb_idb_database): no M of it is written
 * after its remove was queued, and the queue carries out what it is given in
 * order, so an M that was already on its way lands before the remove.
 *
 * A store opened without a queue keeps everything in memory only, with no C.
 *
 * Room is made only by wb_idb_store_make_room, which removes what a page
 * cannot see (databases set aside, records no one owns) and, when asked, whole
 * sites no page has a database of open.  Everything it removes it decides from
 * what was read right; a catalogue of a site is emptied on the disk before the
 * first record of the site goes, so that a cut leaves the site whole or empty.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_SITE_H
#define KEILAND_BROWSER_STORAGE_INDEXED_SITE_H

#include "base/base.h"
#include "storage/indexed-catalogue.h"
#include "storage/indexed-database.h"
#include "storage/indexed-io.h"
#include "storage/queue.h"

#include <stddef.h>
#include <stdint.h>

/* The collision numbers a catalogue may take: storage keys with the same hash. */
#define WB_IDB_SITE_CATALOGUES		16U

/* How long after a failed write of C, or a failed remove of an M, the next one is tried, in ms. */
#define WB_IDB_SITE_AGAIN_MS		2000U

/* What wb_idb_store_make_room takes for bytes when the disk itself is full. */
#define WB_IDB_SITE_ALL_ROOM		UINT64_MAX

struct wb_idb_store;
struct wb_idb_site;

/*
 * Makes the sites of an instance over a queue, which must outlive them; with
 * queue NULL they live in memory only and calls is not used.  Returns
 * WB_IDB_OK, WB_IDB_NO_MEMORY or WB_IDB_FAILED (a missing argument).
 */
int wb_idb_store_open(struct wb_storage_queue *queue, const struct wb_idb_io_calls *calls, struct wb_idb_store **store);

/*
 * Goes on with everything that waits: the writes that finished, the
 * checkpoints and changes of version of the databases, the M to remove again
 * and the catalogues to write again; a database no connection uses and that
 * holds nothing back leaves memory.
 */
void wb_idb_store_run(struct wb_idb_store *store);

/* How long until wb_idb_store_run has something to do by itself, in ms; 0 for now, UINT32_MAX for never. */
uint32_t wb_idb_store_wait_ms(struct wb_idb_store *store);

/*
 * Frees every site and database and the layer under them; what still waits to
 * be written is dropped and no done runs.  NULL does nothing.
 */
void wb_idb_store_close(struct wb_idb_store *store);

/*
 * Gives the site of a storage key, reading it the first time.  A store on
 * disk takes only keys of the form of a stored one (an origin of http, https
 * or file, and for a frame of another site '^' and the top site).  The site
 * lives while it holds a database (a use keeps one), and otherwise until the
 * next call of a function of the store: making room may take it out of
 * memory.  Returns WB_IDB_OK, WB_IDB_NO_MEMORY,
 * WB_IDB_STOPPED (its records cannot be known now, or a database set aside is
 * not written yet) or WB_IDB_FAILED (a key of another form).
 */
enum wb_idb_result wb_idb_site_open(struct wb_idb_store *store, const unsigned char *key, size_t length, struct wb_idb_site **site);

/*
 * Opens the database of a name and keeps one use of it, given back with
 * wb_idb_site_leave; *present is 0 and *database NULL when the site has none
 * of that name (also when it was found damaged and was set aside).  Returns
 * WB_IDB_OK, WB_IDB_NO_MEMORY, WB_IDB_STOPPED or WB_IDB_FAILED.
 */
enum wb_idb_result wb_idb_site_database(struct wb_idb_site *site, const struct wb_units *name, struct wb_idb_database **database, int *present);

/* Gives back a use of a database wb_idb_site_database or wb_idb_site_new gave. */
void wb_idb_site_leave(struct wb_idb_site *site, struct wb_idb_database *database);

/*
 * Makes a new database at version 0, keeping one use of it; it is not listed
 * until wb_idb_site_created says its first change of version wrote it.
 * Returns WB_IDB_OK, WB_IDB_EXISTS (the name is taken), WB_IDB_NO_MEMORY,
 * WB_IDB_STOPPED or WB_IDB_FAILED.
 */
enum wb_idb_result wb_idb_site_new(struct wb_idb_site *site, const struct wb_units *name, struct wb_idb_database **database);

/*
 * Takes how the first change of version of a new database went: on WB_IDB_OK
 * it is listed in C; otherwise, or when C cannot be written, it is taken away
 * (its M first).  The use of wb_idb_site_new is still the caller's to leave.
 * Returns result, WB_IDB_OK once it is listed, WB_IDB_FAILED (C was not
 * written) or WB_IDB_NO_MEMORY.
 */
enum wb_idb_result wb_idb_site_created(struct wb_idb_site *site, struct wb_idb_database *database, enum wb_idb_result result);

/*
 * Deletes the database of a name; its connections are to be closed first.  A
 * name the site does not have is deleted already.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY, WB_IDB_STOPPED (nothing was changed) or WB_IDB_FAILED
 * (the database is gone from the site, but the disk does not say so yet).
 */
enum wb_idb_result wb_idb_site_remove(struct wb_idb_site *site, const struct wb_units *name);

/*
 * Sets a damaged database aside: out of the page's sight, its records kept.
 * Returns WB_IDB_OK, WB_IDB_NO_MEMORY (nothing was changed), WB_IDB_STOPPED
 * (C is not written yet; it is tried again) or WB_IDB_FAILED.
 */
enum wb_idb_result wb_idb_site_set_aside(struct wb_idb_site *site, struct wb_idb_database *database);

/*
 * Removes what may go from a store on disk until bytes of its limit are free,
 * and gives the bytes freed, of those the limit counts.  In this order:
 *
 *  1. With bytes UINT64_MAX (the disk is full), first all that no count holds:
 *     databases set aside whose bytes are not known, and the records of a K no
 *     catalogue lists whose M reads damaged (never one whose M cannot be
 *     read).
 *  2. Databases set aside whose bytes are known, the oldest day first.
 *  3. With sites set and the whole limit not held down, whole sites that are
 *     not in memory (sites with no database open leave memory first), the
 *     one used longest ago first; keep is never taken.
 *
 * It stops once bytes are free.  Without memory it gives what was freed so
 * far.  A store in memory only, or one that has opened no site, frees nothing.
 * wb_idb_store_short_by counts again from 0 after it.
 */
uint64_t wb_idb_store_make_room(struct wb_idb_store *store, const struct wb_idb_site *keep, uint64_t bytes, int sites);

/*
 * Gives what the last refusal for the whole limit lacked since the last
 * wb_idb_store_make_room, 0 when the refusal was for a site's own limit.
 */
uint64_t wb_idb_store_short_by(const struct wb_idb_store *store);

/* Forgets what the last refusal lacked, so that wb_idb_store_short_by tells only of what comes after. */
void wb_idb_store_short_reset(struct wb_idb_store *store);

/*
 * Gives what a storage key uses (usage) and may use (quota), as
 * navigator.storage.estimate() tells a page.  It makes and reads no site: a
 * site not in memory is told by the ledger's count.  The first call on a store
 * on disk decides the limits, as opening a first site does.  Returns
 * WB_IDB_OK, WB_IDB_NO_MEMORY, WB_IDB_STOPPED (the disk cannot be read yet)
 * or WB_IDB_FAILED (the key is not of a stored form).
 */
enum wb_idb_result wb_idb_store_estimate(struct wb_idb_store *store, const unsigned char *key, size_t length, uint64_t *usage, uint64_t *quota);

/* Gives the number of databases a site lists. */
size_t wb_idb_site_count(const struct wb_idb_site *site);

/* Gives one of the databases a site lists, NULL past the end; it holds until the next call. */
const struct wb_idb_catalogue_database *wb_idb_site_at(const struct wb_idb_site *site, size_t index);

#endif
