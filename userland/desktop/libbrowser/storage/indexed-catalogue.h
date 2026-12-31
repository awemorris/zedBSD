/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The catalogue record C of IndexedDB: which databases a storage key has, and
 * which were set aside.  There is one for a storage key.
 *
 * A C record is the header of storage/indexed-disk.h (kind 'C', version 1) and
 * this body, all integers little-endian; a varint, a run and a text are those
 * of storage/indexed-bytes.h:
 *
 *	0	K, a random mark of this catalogue, 8 bytes
 *	8	when K was made, 8 bytes, milliseconds since 1970
 *	16	number of the next database, 8 bytes, 1 or more
 *	24	day last used, 4 bytes, days since 1970
 *	28	number of databases, 4 bytes
 *	32	number of databases set aside, 4 bytes
 *	36	zero, 4 bytes
 *	40	the storage key (run, not empty)
 *
 * then the databases in ascending order of their numbers, each a number
 * (varint, 1 or more and below the next one), the bytes it uses (varint) and
 * its name (text); then the databases set aside in ascending order of K and
 * number, no pair twice, each the K it was made under (8 bytes), its number
 * (varint, 1 or more), the day it was set aside (varint, at most 32 bits), a
 * mark (1 byte: bit 0, the bytes are known; no other bit) and, with bit 0, the
 * bytes (varint).  Two databases never have the same name.  A database set
 * aside under this catalogue's own K has a number below the next one that no
 * database has.  Nothing follows the last entry.
 *
 * The version of C goes up with any change to what it holds or how it is read:
 * a mark, a rule, a range, a field.  A forgotten version would make an older
 * engine read the record as damaged, and not as written by a newer one.  A
 * writer writes the smallest version that holds what it uses, so that a site
 * which uses nothing new still opens with an older engine.  Version 1 stays
 * readable.
 *
 * Everything here is pure C over base/ and libc: no threads, no clocks, no
 * global state.  Readers trust nothing: every length and count is checked
 * against the bytes that remain before memory is taken.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_CATALOGUE_H
#define KEILAND_BROWSER_STORAGE_INDEXED_CATALOGUE_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/* One database a storage key has: its number, the bytes it uses and its name. */
struct wb_idb_catalogue_database {
	uint64_t number;
	uint64_t used;
	struct wb_units name;
};

/*
 * One database set aside: kept on the disk but out of the page's sight.  k and
 * number name its records; used holds the bytes it takes when used_known is
 * set.
 */
struct wb_idb_catalogue_aside {
	uint64_t k;
	uint64_t number;
	uint32_t day;
	int used_known;
	uint64_t used;
};

/* The catalogue of one storage key, as held in memory; it owns all it holds. */
struct wb_idb_catalogue {
	struct wb_buffer site;		/* the storage key */
	uint64_t k;
	uint64_t made;
	uint64_t next;
	uint32_t day;
	struct wb_vector databases;	/* struct wb_idb_catalogue_database, by number */
	struct wb_vector aside;		/* struct wb_idb_catalogue_aside, by k, then number */
};

/* Makes an empty catalogue; release frees what it holds and leaves it empty. */
void wb_idb_catalogue_init(struct wb_idb_catalogue *catalogue);
void wb_idb_catalogue_release(struct wb_idb_catalogue *catalogue);

/*
 * Appends the C record of a catalogue.  Returns 0, EINVAL (a catalogue the
 * reader would refuse), EFBIG (larger than a storage record may be) or ENOMEM;
 * on failure out's length is unchanged.
 */
int wb_idb_catalogue_write(const struct wb_idb_catalogue *catalogue, struct wb_buffer *out);

/*
 * Reads a C record into an initialized catalogue, whose contents it frees
 * first.  Returns 0, EINVAL (damaged), ENOTSUP (a version not known here) or
 * ENOMEM; on failure the catalogue is left empty.
 */
int wb_idb_catalogue_read(const unsigned char *bytes, size_t length, struct wb_idb_catalogue *catalogue);

/*
 * Adds a database, keeping the order of the numbers; next is not changed.
 * Returns 0, EINVAL (number 0, a number or a name already there) or ENOMEM.
 */
int wb_idb_catalogue_add(struct wb_idb_catalogue *catalogue, uint64_t number, const uint16_t *name, size_t length, uint64_t used);

/*
 * Sets a database aside: notes it under its K and number (a pair already noted
 * stays as it is) and, when k is the catalogue's own, takes the database of
 * that number out.  Returns 0, EINVAL (number 0) or ENOMEM; on failure the
 * catalogue is unchanged.
 */
int wb_idb_catalogue_set_aside(struct wb_idb_catalogue *catalogue, uint64_t k, uint64_t number, uint32_t day, int used_known, uint64_t used);

/* Takes the database of a number out of the catalogue, when it is there. */
void wb_idb_catalogue_remove(struct wb_idb_catalogue *catalogue, uint64_t number);

/* Takes the database set aside at a place out of the list of those; past the end nothing. */
void wb_idb_catalogue_remove_aside(struct wb_idb_catalogue *catalogue, size_t place);

#endif
