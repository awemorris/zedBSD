/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A table of entries kept in the order of their keys, a skip list.
 *
 * A key is a string of bytes, compared by memcmp with the shorter one first
 * when one is the beginning of the other (the order of wb_idb_key_compare).
 * Finding, adding and taking out an entry, and stepping forward or back from
 * a key, take time of the logarithm of the count.  Each entry is one block
 * of memory: the entry, its pointers, a copy of the key and a region of the
 * caller, aligned to 8 bytes.  An entry can be moved from one table to
 * another without any allocation.
 *
 * The number of levels of an entry comes from the state of the table it is
 * made for, never from its key, so that the keys a page chooses cannot make
 * the table slow.
 *
 * Everything here is pure C over libc: no threads, no clocks, no global
 * state.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_TABLE_H
#define KEILAND_BROWSER_STORAGE_INDEXED_TABLE_H

#include <stddef.h>
#include <stdint.h>

/* The most levels an entry has; an upper level is taken with a chance of 1/4. */
#define WB_IDB_TABLE_LEVELS	16U

/*
 * One entry of a table, holding its key and the caller's region.  It is
 * owned by whoever made it until it is put into a table, and by the table
 * until it is taken out again.
 */
struct wb_idb_entry {
	struct wb_idb_entry **next;	/* levels pointers to the entries after */
	unsigned levels;
	const unsigned char *key;
	size_t key_length;
	void *extra;			/* the caller's region, zeroed when made */
	size_t size;			/* the bytes of the whole block */
};

/*
 * A table: the first entry of each level, how many entries it holds and how
 * many bytes their blocks take, and the state the levels come from.
 */
struct wb_idb_table {
	struct wb_idb_entry *heads[WB_IDB_TABLE_LEVELS];
	size_t count;
	size_t bytes;
	uint64_t random;
};

/* Starts an empty table; seed is the state the levels come from. */
void wb_idb_table_init(struct wb_idb_table *table, uint64_t seed);

/* Frees every entry of the table and leaves it empty. */
void wb_idb_table_release(struct wb_idb_table *table);

/*
 * Makes an entry holding a copy of the key and a zeroed region of extra
 * bytes, with a number of levels drawn from table.  It is not put into the
 * table.  Returns 0, EINVAL or ENOMEM.
 */
int wb_idb_entry_new(struct wb_idb_table *table, const unsigned char *key, size_t key_length, size_t extra, struct wb_idb_entry **entry);

/* Frees an entry that is in no table. */
void wb_idb_entry_free(struct wb_idb_entry *entry);

/* Puts an entry into the table.  Returns 0 or EEXIST when the key is there; never allocates. */
int wb_idb_table_insert(struct wb_idb_table *table, struct wb_idb_entry *entry);

/* Takes an entry out of the table without freeing it. */
void wb_idb_table_remove(struct wb_idb_table *table, struct wb_idb_entry *entry);

/* Gives the entry of the key, NULL when there is none. */
struct wb_idb_entry *wb_idb_table_find(const struct wb_idb_table *table, const unsigned char *key, size_t key_length);

/* Gives the first entry at key (past 0) or past it, NULL when there is none. */
struct wb_idb_entry *wb_idb_table_from(const struct wb_idb_table *table, const unsigned char *key, size_t key_length, int past);

/* Gives the last entry at key (before 0) or before it, NULL when there is none. */
struct wb_idb_entry *wb_idb_table_until(const struct wb_idb_table *table, const unsigned char *key, size_t key_length, int before);

/* Gives the entry of the smallest key, of the largest key, and the one after entry. */
struct wb_idb_entry *wb_idb_table_first(const struct wb_idb_table *table);
struct wb_idb_entry *wb_idb_table_last(const struct wb_idb_table *table);
struct wb_idb_entry *wb_idb_table_next(const struct wb_idb_entry *entry);

#endif
