/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The log records L of IndexedDB: the changes a commit made, in the order they
 * were made.  A commit is written once its last record is on disk; after a
 * start the records are read in order and applied to the state before them.
 *
 * An L record is the header of storage/indexed-disk.h (kind 'L', version 1)
 * and this body, all integers little-endian:
 *
 *	0	K, the mark of the catalogue the database belongs to, 8 bytes
 *	8	database number, 8 bytes, 1 or more
 *	16	number of this log record, 8 bytes, 1 or more
 *	24	the value before: the first record holds what the manifest says, each
 *		later one the checksum of the record before, 8 bytes
 *	32	a random number of this record alone, 8 bytes
 *	40	flags, 4 bytes: bit 0, the commit ends here; no other bit
 *	44	number of changes, 4 bytes, 1 or more
 *	48	the changes, one after another
 *
 * One change starts with its kind, 1 byte, and the number of its object store
 * (varint, 1 or more):
 *
 *	1 put		tree (1 byte: 0 data, 1 back, 2 index), index number
 *			(varint: 1 or more in an index tree, else 0), flags (1 byte),
 *			key (run), with bit 0 the original key (run), with bit 1 the
 *			value number (varint, 1 or more), its length (varint, 1 or
 *			more) and the hash of its bytes (8), without it the value (run)
 *	2 delete	tree, index number, key (run); that key was there
 *	3 clear		nothing: all of the store's trees and values go; its generator
 *			stays
 *	4 generator	the next number (varint, 1 to 2^53+1)
 *	5 drop		a value number (varint, 1 or more) that is no longer used
 *
 * The flags of a put are those of a leaf item (bit 0 an original key, bit 1 the
 * value in V records, bit 2 the key is to be put into the value) and bit 3, the
 * key was there before this change; no other bit.  The key, the original key,
 * what a value may be and bit 2 follow the rules of a leaf item of that tree
 * (wb_idb_item_check).  A value that lies inside is at most 32 KiB.
 *
 * A varint holds seven bits in each byte, lowest first, the top bit set while
 * more follow; only the shortest form is accepted.  A run is a varint length
 * and that many bytes.  Nothing follows the last change.
 *
 * The version of L goes up with any change to what it holds or how it is read:
 * the flags, the kinds of change, the kinds of key, the limit of a value
 * inside, the range of a change, a field.  A forgotten version would make an
 * older engine read the record as damaged, which drops the log after it, and
 * not as written by a newer one.  A writer writes the smallest version that
 * holds what it uses, so that a site which uses nothing new still opens with an
 * older engine.  Version 1 stays readable.
 *
 * A commit too large for one record is split between changes into several,
 * of about WB_IDB_LOG_PART bytes; only the last one says that the commit ends.
 * Where to split is the writer's choice: a reader takes any record up to the
 * 64 MiB that storage keeps.
 *
 * Everything here is pure C over base/ and libc: no threads, no clocks, no
 * global state.  Readers trust nothing: every length is checked against the
 * bytes that remain, and reading takes no memory.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_LOG_H
#define KEILAND_BROWSER_STORAGE_INDEXED_LOG_H

#include "base/base.h"
#include "storage/indexed-disk.h"

#include <stddef.h>
#include <stdint.h>

/* The size a log record is split at, between changes. */
#define WB_IDB_LOG_PART		(16UL * 1024UL * 1024UL)

/* The kinds of change, the values of their first byte. */
enum wb_idb_change_kind {
	WB_IDB_CHANGE_PUT = 1,
	WB_IDB_CHANGE_DELETE,
	WB_IDB_CHANGE_CLEAR,
	WB_IDB_CHANGE_GENERATOR,
	WB_IDB_CHANGE_DROP
};

/*
 * Which database's record a log record is and where it lies in the chain;
 * last says that the commit ends with it.
 */
struct wb_idb_log_id {
	uint64_t k;
	uint64_t database;
	uint64_t number;
	uint64_t before;
	uint64_t own;
	int last;
};

/*
 * One change.  A put holds item and existed; a delete holds item.key and
 * item.key_length only; a generator and a drop hold number.  tree and index
 * belong to put and delete.  A reader sets what a change does not hold to zero.
 */
struct wb_idb_log_change {
	int kind;
	uint32_t store;
	uint32_t tree;
	uint32_t index;
	struct wb_idb_leaf_item item;
	int existed;
	uint64_t number;
};

/*
 * The writer of one log record into a caller's buffer.  It keeps the first
 * error, which every later call answers with; a writer that fails takes its
 * unfinished record back out of the buffer.
 */
struct wb_idb_log_writer {
	struct wb_buffer *out;
	size_t start;
	uint32_t count;
	int error;
	int begun;
	int ended;
};

/*
 * A log record that was checked whole.  It borrows the record's bytes, which
 * must outlive it, and owns nothing.
 */
struct wb_idb_log {
	struct wb_idb_log_id id;
	const unsigned char *changes;
	size_t length;
	uint32_t count;
	uint64_t checksum;
};

/*
 * Starts a log record of id in out, after what out already holds (id->last is
 * not used here).  Returns 0, EINVAL (a database or record number of 0) or
 * ENOMEM.
 */
int wb_idb_log_begin(struct wb_idb_log_writer *writer, struct wb_buffer *out, const struct wb_idb_log_id *id);

/*
 * Appends one change.  Returns 0, EINVAL (a change out of the rules), ENOMEM
 * or EFBIG (the record would pass what storage keeps).  EFBIG leaves the writer
 * and the record as they were, so that the record can be ended and the change
 * put into the next one; after any other failure the writer answers every call
 * with the same error, with out back at the length it had before the record.
 */
int wb_idb_log_put(struct wb_idb_log_writer *writer, const struct wb_idb_log_change *change);

/* Gives the bytes the record holds so far, its header included; 0 when there is none. */
size_t wb_idb_log_length(const struct wb_idb_log_writer *writer);

/*
 * Ends the record, saying whether the commit ends with it, and gives its
 * checksum, which the next record holds as the value before.  Returns 0,
 * EINVAL (no change was put) or an error of the writer.
 */
int wb_idb_log_end(struct wb_idb_log_writer *writer, int last, uint64_t *checksum);

/*
 * Opens a log record and checks every change of it once.  Returns 0, EINVAL
 * (damaged) or ENOTSUP (a version not known here); on failure *log holds
 * nothing.
 */
int wb_idb_log_open(const unsigned char *bytes, size_t length, struct wb_idb_log *log);

/*
 * Gives the change at *at of an open log (start with 0) and moves *at past it;
 * *present is 0 at the end.  The pointers of the change point into the record's
 * bytes.  Returns 0 or EINVAL.
 */
int wb_idb_log_next(const struct wb_idb_log *log, size_t *at, struct wb_idb_log_change *change, int *present);

#endif
