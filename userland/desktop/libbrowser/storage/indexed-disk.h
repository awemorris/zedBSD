/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bytes of the IndexedDB records on disk: the header every record has,
 * the leaf D (items in the order of their keys) and the value V (the bytes
 * of a large value, in parts).  All integers are little-endian.  The other
 * records use the header described here; their bodies are those of
 * storage/indexed-log.h (L), storage/indexed-catalogue.h (C) and
 * storage/indexed-manifest.h (M).
 *
 * The header, 32 bytes, the same in every version:
 *
 *	0	"KLIDB\r\n" and a zero, 8 bytes
 *	8	kind, 4 bytes: 'D', 'V', 'L', 'C' or 'M'
 *	12	version, 4 bytes: each kind has its own, all 1
 *	16	length of the body, 8 bytes, the header not counted
 *	24	checksum, 8 bytes: the 64-bit FNV-1a of the whole record with this field zero
 *
 * A reader checks the length, then the checksum, then the kind, then the
 * version, so that a changed bit is always damage and an unknown version
 * only ever means a whole record written by a newer engine.
 *
 * The version of a kind goes up with any change to what it holds or to how it
 * is read: the flags of an item, the numbers of the trees, the kinds of key,
 * the limits on keys and values, the whole key every 16 items, or the 16 MiB
 * of a V part.  Two things never change, not even with a new version: the
 * letters of the kinds and the 64 MiB limit on a record.
 *
 * The body of a leaf D: store number (4), tree (4: 0 data, 1 back, 2 index),
 * index number (4, 0 unless the tree is an index), zero (4), leaf number (8),
 * item count (8), then the items.  One item:
 *
 *	flags, 1 byte: bit 0 an original key follows (one that keeps -0),
 *		bit 1 the value lies in V records, bit 2 the primary key is to be
 *		put into the value (only in a data tree); no other bit
 *	shared, varint: bytes the key has in common with the key before,
 *		0 for every 16th item (number 0, 16, 32 ...), otherwise the longest
 *	rest length, varint, and the rest of the key
 *	with bit 0: varint length and the original key
 *	without bit 1: varint length and the value
 *	with bit 1: value number (varint), value length (varint), the hash of all
 *		the value's bytes (8)
 *
 * A varint holds seven bits in each byte, lowest first, the top bit set
 * while more follow; only the shortest form is accepted.  The keys of a leaf
 * are those of storage/indexed-key.h: one per item in the data and back
 * trees, two (the index key and the primary key) in an index tree.  An item of
 * an index tree holds no value: its value is empty and nothing lies outside.
 *
 * Bit 2 marks a record of an object store that makes its own keys and has a
 * key path: the key it made is not written into the value's bytes, and whoever
 * reads the value puts the item's key into it at that path.
 *
 * The body of a value V: value number (8), which part from 0 (4), how many
 * parts (4), length of the whole value (8), the bytes.  A part is 16 MiB,
 * the last one what is left.
 *
 * Everything here is pure C over base/ and libc: no threads, no clocks, no
 * global state.  Readers trust nothing: every length is checked against the
 * bytes that remain.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_DISK_H
#define KEILAND_BROWSER_STORAGE_INDEXED_DISK_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/* The bytes of the header. */
#define WB_IDB_RECORD_HEADER	32U

/* The kinds of record written by the engine, the values of their letters. */
#define WB_IDB_RECORD_CATALOGUE	0x43U	/* 'C' */
#define WB_IDB_RECORD_LEAF	0x44U	/* 'D' */
#define WB_IDB_RECORD_LOG	0x4cU	/* 'L' */
#define WB_IDB_RECORD_MANIFEST	0x4dU	/* 'M' */
#define WB_IDB_RECORD_VALUE	0x56U	/* 'V' */

/* The version of each kind that this engine writes and reads. */
#define WB_IDB_RECORD_CATALOGUE_VERSION	1U
#define WB_IDB_RECORD_LEAF_VERSION	1U
#define WB_IDB_RECORD_LOG_VERSION	1U
#define WB_IDB_RECORD_MANIFEST_VERSION	1U
#define WB_IDB_RECORD_VALUE_VERSION	1U

/* A key is written whole every this many items of a leaf. */
#define WB_IDB_LEAF_RESTART	16U

/* The most bytes one V record holds of its value. */
#define WB_IDB_VALUE_PART	(16UL * 1024UL * 1024UL)

/* The most bytes of a value that lie inside a change of the log; a longer one goes to V records. */
#define WB_IDB_PAYLOAD_INSIDE_MAX	(32U * 1024U)

/* The trees a leaf can belong to. */
enum wb_idb_tree_kind {
	WB_IDB_TREE_DATA,
	WB_IDB_TREE_BACK,
	WB_IDB_TREE_INDEX
};

/* Which leaf of which tree a record is; index is 0 unless tree is WB_IDB_TREE_INDEX. */
struct wb_idb_leaf_id {
	uint32_t store;
	uint32_t tree;
	uint32_t index;
	uint64_t number;
};

/*
 * One item of a leaf, as given to the writer and as the reader hands it out.
 *
 * original is NULL when the key has no -0.  outside tells that the value is
 * in the records of value_number; then value_length and value_hash describe
 * it and payload is not used, and otherwise payload is the value.  inject, in
 * a data tree only, tells that the key is to be put into the value when it is
 * read.  An item of an index tree has an empty payload and nothing outside.
 */
struct wb_idb_leaf_item {
	const unsigned char *key;
	size_t key_length;
	const unsigned char *original;
	size_t original_length;
	const unsigned char *payload;
	size_t payload_length;
	int outside;
	int inject;
	uint64_t value_number;
	uint64_t value_length;
	uint64_t value_hash;
};

/*
 * The writer of one leaf record into a caller's buffer.
 *
 * It keeps the key put last (to share its beginning with the next one) and
 * the first error, which every later call answers with.  A writer that fails
 * takes its unfinished record back out of the buffer.
 */
struct wb_idb_leaf_writer {
	struct wb_buffer *out;
	struct wb_buffer previous;
	size_t start;
	uint64_t count;
	uint32_t tree;
	int error;
	int begun;
	int ended;
};

/*
 * A leaf record that was checked whole.  It borrows the record's bytes,
 * which must outlive it, and owns the places of the items that write their
 * key whole.
 */
struct wb_idb_leaf {
	const unsigned char *items;
	size_t items_length;
	struct wb_idb_leaf_id id;
	uint64_t count;
	size_t *restarts;
	size_t restart_count;
};

/*
 * A place in an open leaf: the number and the offset of the item that next
 * gives, and the buffer the keys are rebuilt in.  A cursor of all zeros is at
 * the first item; release frees its buffer.
 */
struct wb_idb_leaf_cursor {
	struct wb_buffer key;
	uint64_t item;
	size_t at;
};

/*
 * Starts a record in out, after what out already holds, and gives where it
 * starts; the body is appended after it.  Returns 0, EINVAL (a kind not known
 * here) or ENOMEM.
 */
int wb_idb_record_begin(struct wb_buffer *out, uint32_t kind, size_t *start);

/*
 * Ends the record that starts at start: writes the length and the checksum.
 * Returns 0, EINVAL, or EFBIG when the record is larger than a storage record
 * may be.
 */
int wb_idb_record_end(struct wb_buffer *out, size_t start);

/*
 * Checks a whole record of the given kind and gives its body, pointing into
 * bytes.  Returns 0, EINVAL when it is damaged or of another kind, ENOTSUP
 * when it is whole and of a version not known here.
 */
int wb_idb_record_check(const unsigned char *bytes, size_t length, uint32_t kind, const unsigned char **body, size_t *body_length);

/*
 * Gives the checksum a record holds in its header.  The record must be one that
 * was written or checked: this does not check it again.  Returns 0 or EINVAL
 * (shorter than a header, or not starting as a record does).
 */
int wb_idb_record_checksum(const unsigned char *bytes, size_t length, uint64_t *checksum);

/*
 * Checks one item against the rules of its tree, whatever comes before it: the
 * shape of its keys, an original key, what a value may be.  Returns 0 or
 * EINVAL.
 */
int wb_idb_item_check(uint32_t tree, const struct wb_idb_leaf_item *item);

/*
 * The writer of a leaf; items come in ascending order of their keys.  Every
 * function returns 0, EINVAL (an argument or an item out of the rules), EFBIG
 * (a record too large) or ENOMEM, and after a failure the writer answers
 * every call with the same error, with out back at the length it had before
 * the leaf began.
 */
int wb_idb_leaf_begin(struct wb_idb_leaf_writer *writer, struct wb_buffer *out, const struct wb_idb_leaf_id *id);
int wb_idb_leaf_put(struct wb_idb_leaf_writer *writer, const struct wb_idb_leaf_item *item);
int wb_idb_leaf_end(struct wb_idb_leaf_writer *writer);
void wb_idb_leaf_writer_release(struct wb_idb_leaf_writer *writer);

/*
 * Opens a leaf record and checks all of it once.  Returns 0, EINVAL (damaged),
 * ENOTSUP (a version not known here) or ENOMEM; on failure *leaf holds
 * nothing.
 */
int wb_idb_leaf_open(const unsigned char *bytes, size_t length, struct wb_idb_leaf *leaf);
void wb_idb_leaf_close(struct wb_idb_leaf *leaf);

/*
 * Places a cursor before the first item whose key is key or later; *found
 * tells whether that key is exactly key.  at places it before the item of
 * number item (the count of items being the end).  next gives the item at the
 * cursor and moves on; *present is 0 at the end.  The key of the item points
 * into the cursor and holds until the next call; it may be given to seek on
 * the same cursor.  Each returns 0, EINVAL or ENOMEM.  After next's ENOMEM
 * the same call can be made again.  After ENOMEM of seek or at the cursor may
 * be at the end and the key it gave is no longer valid: place it again with
 * a key the caller keeps.
 */
int wb_idb_leaf_seek(const struct wb_idb_leaf *leaf, struct wb_idb_leaf_cursor *cursor, const unsigned char *key, size_t key_length, int *found);
int wb_idb_leaf_at(const struct wb_idb_leaf *leaf, struct wb_idb_leaf_cursor *cursor, uint64_t item);
int wb_idb_leaf_next(const struct wb_idb_leaf *leaf, struct wb_idb_leaf_cursor *cursor, struct wb_idb_leaf_item *item, int *present);
void wb_idb_leaf_cursor_release(struct wb_idb_leaf_cursor *cursor);

/*
 * Appends the V record of part at of the value of number, whose whole bytes
 * are value.  Returns 0, EINVAL (an empty value, a part past the end) or
 * ENOMEM; on failure out's length is unchanged.
 */
int wb_idb_value_part_write(struct wb_buffer *out, uint64_t number, uint32_t at, const unsigned char *value, size_t length);

/*
 * Reads a V record that must be part at of the value of number whose whole
 * length is value_length, and gives its bytes, pointing into bytes.  Returns
 * 0, EINVAL (damaged or not that part) or ENOTSUP.
 */
int wb_idb_value_part_read(const unsigned char *bytes, size_t length, uint64_t number, uint32_t at, uint64_t value_length, const unsigned char **data, size_t *data_length);

#endif
