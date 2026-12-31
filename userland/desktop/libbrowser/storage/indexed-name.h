/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names (storage keys) of the IndexedDB records:
 *
 *	c-<H>-<number>				C, the catalogue
 *	b-<H>-<K>-<database>			M, the manifest of a database
 *	d-<H>-<K>-<database>-<number>		D, a leaf
 *	a-<H>-<K>-<database>-<number>		L, a log record
 *	e-<H>-<K>-<database>-<number>-<part>	V, a part of a large value
 *
 * H and K are 16 lowercase hexadecimal digits; the other numbers are
 * lowercase hexadecimal with no leading zero (zero is "0").  Every name is
 * made of the characters a storage key may hold, and there is one name for
 * what it says and one only.
 *
 * Everything here is pure C: no threads, no clocks, no global state.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_NAME_H
#define KEILAND_BROWSER_STORAGE_INDEXED_NAME_H

#include <stdint.h>

/* The bytes a name or a prefix needs at most, its end included. */
#define WB_IDB_NAME_MAX		128U

/*
 * What a name says.  kind is 'c', 'b', 'd', 'a' or 'e'; the fields a kind
 * does not have are zero.  The collision number of a catalogue is in number.
 */
struct wb_idb_name {
	char kind;
	uint64_t h;
	uint64_t k;
	uint64_t database;
	uint64_t number;
	uint64_t part;
};

/* Writes the name into out (WB_IDB_NAME_MAX bytes); an unknown kind gives an empty text. */
void wb_idb_name_write(const struct wb_idb_name *name, char *out);

/* Reads a name.  Returns 0, or EINVAL for anything wb_idb_name_write would not have made. */
int wb_idb_name_read(const char *text, struct wb_idb_name *name);

/*
 * Writes into out (WB_IDB_NAME_MAX bytes) the beginning every name under
 * the fields has, always ending in '-': fields 1 is the kind and H, 2 also
 * K, 3 also the database.  Fields the kind does not have (or an unknown kind)
 * give a text no name begins with.
 */
void wb_idb_name_prefix(const struct wb_idb_name *name, int fields, char *out);

#endif
