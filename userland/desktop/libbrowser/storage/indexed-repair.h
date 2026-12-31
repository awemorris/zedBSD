/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the IndexedDB engine does when a catalogue C is lost or damaged, and
 * with the records no catalogue names, and the reads of C and M both this and
 * the sites (storage/indexed-site.h) use.
 *
 * One rule covers every record taken away: only what was read right may say
 * that something is not wanted.  What is damaged and not certainly unwanted is
 * set aside or left, and while something cannot be known nothing is removed or
 * written.
 *
 * The sweep runs once for a hash H, before the first site of that hash is
 * opened: with every catalogue of H read right, a K (a catalogue's mark) no
 * catalogue lists has its records removed only when it has no M at all; when
 * every M of it reads right and its storage key has a catalogue, its databases
 * are set aside there; otherwise it is left.
 *
 * The rebuild makes a catalogue from the manifests when a storage key has none
 * of its own and every catalogue of its hash can be known.  It never removes
 * anything.
 *
 * Every function is called from the one thread of the engine; there is no
 * lock here.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_REPAIR_H
#define KEILAND_BROWSER_STORAGE_INDEXED_REPAIR_H

#include "base/base.h"
#include "storage/indexed-catalogue.h"
#include "storage/indexed-io.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-name.h"

#include <stdint.h>

/* A name of a record, gathered before the table of names changes. */
struct wb_idb_repair_name {
	char text[WB_IDB_NAME_MAX];
};

/* What reading a C or an M came to; a record given up after it could not be read counts as damaged. */
enum wb_idb_repair_read {
	WB_IDB_REPAIR_GOOD,
	WB_IDB_REPAIR_ABSENT,
	WB_IDB_REPAIR_DAMAGED,
	WB_IDB_REPAIR_UNKNOWN,
	WB_IDB_REPAIR_NO_MEMORY
};

/* Appends to names (of struct wb_idb_repair_name) the names that start with prefix.  Returns 0 or ENOMEM. */
int wb_idb_repair_names(struct wb_idb_io *io, const char *prefix, struct wb_vector *names);

/*
 * Appends the names of the records of a database (h, k, database), or with
 * database 0 of every database under (h, k), of the kinds of kinds ('b', 'd',
 * 'a', 'e') in that order.  Returns 0 or ENOMEM.
 */
int wb_idb_repair_record_names(struct wb_idb_io *io, uint64_t h, uint64_t k, uint64_t database, const char *kinds, struct wb_vector *names);

/*
 * Gives the one catalogue of the storage key site that records may be removed
 * by: every C of the hash h reads right and exactly one of them is of the key.
 * *found is 0 when that is not so, and catalogue is then left as it was.
 * number is the collision number of its C and checksum that of its record.
 * Returns WB_IDB_OK, WB_IDB_NO_MEMORY or WB_IDB_STOPPED (the names are not
 * known).
 */
enum wb_idb_result wb_idb_repair_sole_catalogue(struct wb_idb_io *io, uint64_t h, const struct wb_buffer *site, struct wb_idb_catalogue *catalogue, uint64_t *number, uint64_t *checksum, int *found);

/* Reads a C record into an initialized catalogue and gives the checksum of the record. */
enum wb_idb_repair_read wb_idb_repair_read_catalogue(struct wb_idb_io *io, const char *name, struct wb_idb_catalogue *catalogue, uint64_t *checksum);

/* Reads an M record into an initialized manifest. */
enum wb_idb_repair_read wb_idb_repair_read_manifest(struct wb_idb_io *io, const char *name, struct wb_idb_manifest *manifest);

/* Gives the lowest collision number no catalogue of the hash uses, -1 when all are taken. */
int wb_idb_repair_free_number(struct wb_idb_io *io, uint64_t h);

/* Gives the bytes the leaves and values of a manifest take. */
uint64_t wb_idb_repair_manifest_used(const struct wb_idb_manifest *manifest);

/* The same, with the log records of the database (h, k, database) that can be read. */
uint64_t wb_idb_repair_database_used(struct wb_idb_io *io, uint64_t h, uint64_t k, uint64_t database, const struct wb_idb_manifest *manifest);

/*
 * Gives in ks (of uint64_t) the K's of the hash h no one owns and nothing can
 * bring back: every catalogue of h reads right, none lists the K as its own
 * or as set aside, one of its M records reads but is damaged, and none of them
 * cannot be read or known.  With a catalogue of h that does not read right
 * there are none.  The caller leaves out the K's of sites in memory, whose
 * catalogue may not be on the disk yet.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY or WB_IDB_STOPPED (the names are not known).
 */
enum wb_idb_result wb_idb_repair_ownerless(struct wb_idb_io *io, uint64_t h, struct wb_vector *ks);

/*
 * Takes care of the records of the hash h no catalogue lists; day is today.
 * Nothing is removed, and nothing written, unless every catalogue of h reads
 * right.  A catalogue that cannot be written is left as it is, and the removes
 * wait for a later write.  Returns WB_IDB_OK, WB_IDB_NO_MEMORY or
 * WB_IDB_STOPPED (the names are not known).
 */
enum wb_idb_result wb_idb_repair_sweep(struct wb_idb_io *io, uint64_t h, uint32_t day);

/*
 * Makes the catalogue of the storage key site, which has none of its own,
 * from the manifests of the hash h that no catalogue lists, and writes it
 * when it finds a good one of the key.  catalogue is an initialized one, filled
 * with the storage key and what was found.
 *
 * With *found 1 the catalogue is written, at the collision number *number.
 * With *found 0 nothing was written: catalogue has K 0 and in made the least
 * time a new K may be made at (at least now_ms), and *number is the collision
 * number of a damaged C to write over, or WB_IDB_SITE_CATALOGUES when there
 * is none.
 *
 * Returns WB_IDB_OK, WB_IDB_NO_MEMORY, WB_IDB_STOPPED (something cannot be
 * known now, or C was not written; nothing is removed) or WB_IDB_FAILED (no
 * collision number is free).
 */
enum wb_idb_result wb_idb_repair_catalogue(struct wb_idb_io *io, uint64_t h, const struct wb_buffer *site, uint64_t now_ms, uint32_t day, struct wb_idb_catalogue *catalogue, uint64_t *number, int *found);

#endif
