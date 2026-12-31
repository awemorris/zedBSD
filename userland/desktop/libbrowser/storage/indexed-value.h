/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Serialized IndexedDB values: canonical encoding and decoding of structured
 * clone tape items, iterative grammar validation, key-path evaluation
 * (including multiEntry and virtual key injection), and key injectability
 * checks.
 *
 * Everything here is pure C over base/ and libc: no script engine headers,
 * no threads, no clocks, no global state, and no recursion.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_VALUE_H
#define KEILAND_BROWSER_STORAGE_INDEXED_VALUE_H

#include "base/base.h"
#include "storage/indexed-key.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Serialized value format version, the value's first byte.
 *
 * A letter or an item added to the format raises the version.  The writer
 * writes the smallest version that has every letter the value uses; every
 * letter there is now is in version 1.  A version a reader does not know is
 * refused with ENOTSUP, which tells it from the EINVAL of broken bytes.
 */
#define WB_IDB_VALUE_VERSION		1U

/* Upper bounds on one serialized value's items, encoded bytes, and BigInt digits. */
#define WB_IDB_VALUE_ITEMS_MAX		(1U << 22)
#define WB_IDB_VALUE_BYTES_MAX		(1UL << 30)
#define WB_IDB_VALUE_BIGINT_MAX		1048576U

/*
 * The most containers one value may nest: arrays, objects, Maps, Sets, causes
 * and FileLists, each holding the next.  Checking a value takes no recursion,
 * but the script that reads it back does, and its stack is limited, the more
 * so in a 32-bit process.  A later version may raise these and must never
 * lower them: a value stored at the old depth would no longer open.
 */
#if SIZE_MAX <= 0xffffffffU
#define WB_IDB_VALUE_DEPTH_MAX		800U
#else
#define WB_IDB_VALUE_DEPTH_MAX		3700U
#endif

/* Wire tags for canonical tape items. */
#define WB_IDB_VAL_TAG_UNDEFINED	0x00U
#define WB_IDB_VAL_TAG_NULL		0x01U
#define WB_IDB_VAL_TAG_FALSE		0x02U
#define WB_IDB_VAL_TAG_TRUE		0x03U
#define WB_IDB_VAL_TAG_NUMBER		0x04U
#define WB_IDB_VAL_TAG_STRING_1		0x05U
#define WB_IDB_VAL_TAG_STRING_2		0x06U
#define WB_IDB_VAL_TAG_BYTES		0x07U
#define WB_IDB_VAL_TAG_ASCII_MIN	0x20U
#define WB_IDB_VAL_TAG_ASCII_MAX	0x7eU
#define WB_IDB_VAL_TAG_INT_BASE		0x80U

/*
 * Tape item kinds written by wb_idb_value_put and decoded by
 * wb_idb_value_reader_next.
 */
enum wb_idb_item_type {
	WB_IDB_ITEM_DONE,
	WB_IDB_ITEM_UNDEFINED,
	WB_IDB_ITEM_NULL,
	WB_IDB_ITEM_FALSE,
	WB_IDB_ITEM_TRUE,
	WB_IDB_ITEM_NUMBER,
	WB_IDB_ITEM_STRING,
	/* The bytes of an ArrayBuffer, a Blob, a File or an ImageData. */
	WB_IDB_ITEM_BYTES
};

/*
 * Outcome of evaluating a key path against a validated value.
 */
enum wb_idb_key_result {
	WB_IDB_KEY_ABSENT,
	WB_IDB_KEY_INVALID,
	WB_IDB_KEY_FOUND
};

/*
 * One tape item passed to wb_idb_value_put.
 *
 * For WB_IDB_ITEM_STRING, units points to length UTF-16 code units.  For
 * WB_IDB_ITEM_BYTES, bytes points to length bytes.
 */
struct wb_idb_item {
	int type;
	double number;
	const uint16_t *units;
	const unsigned char *bytes;
	size_t length;
};

/*
 * Encoder of one serialized value.
 *
 * out holds that value and nothing else: the 1 GiB ceiling is checked against
 * the whole length of out.  items counts what was written, so that no value is
 * made that wb_idb_value_open would refuse for having too many.
 */
struct wb_idb_value_writer {
	struct wb_buffer *out;
	size_t items;
};

/*
 * One tape item read in place by wb_idb_value_reader_next.
 *
 * For WB_IDB_ITEM_STRING, bytes borrows memory inside the serialized value
 * slice without copying: width is 1 for one-byte Latin-1 units or 2 for
 * two-byte little-endian UTF-16 units, and length is the code-unit count.
 * For WB_IDB_ITEM_BYTES, bytes borrows the same way, width is 1 and length is
 * the byte count.
 */
struct wb_idb_value_item {
	int type;
	double number;
	const unsigned char *bytes;
	size_t length;
	unsigned width;
};

/*
 * Streaming decoder over a version-1 serialized value byte slice.
 */
struct wb_idb_value_reader {
	const unsigned char *bytes;
	size_t length;
	size_t at;
	size_t items;
};

/*
 * Byte span of one numbered object inside an opened value.
 *
 * Spans are stored in strict tape pre-order so start increases strictly with
 * object number and end points immediately after the object's last byte.
 */
struct wb_idb_object_span {
	uint32_t start;
	uint32_t end;
};

/*
 * Opened and grammar-validated serialized value.
 *
 * Borrows bytes for its lifetime and owns the object span table built by
 * wb_idb_value_open.
 */
struct wb_idb_value {
	const unsigned char *bytes;
	size_t length;
	struct wb_idb_object_span *objects;
	size_t object_count;
};

/*
 * One UTF-16 key path string (dot-separated names, or empty for the value
 * itself).
 */
struct wb_idb_path_string {
	const uint16_t *units;
	size_t length;
};

/*
 * Key path specification for wb_idb_value_keys.
 *
 * Single path: is_sequence == 0, count == 1, multi_entry 0 or 1.
 * Path sequence: is_sequence != 0, count >= 1, multi_entry == 0.
 */
struct wb_idb_key_path {
	const struct wb_idb_path_string *items;
	size_t count;
	int is_sequence;
	int multi_entry;
};

/*
 * Virtual key overlaid at path while evaluating key paths without rewriting
 * the serialized value bytes.
 *
 * key holds comparison bytes; original is optional (NULL when there is no -0)
 * and holds the matching original-key bytes.
 */
struct wb_idb_injected {
	const uint16_t *path;
	size_t path_length;
	const unsigned char *key;
	size_t key_length;
	const unsigned char *original;
	size_t original_length;
};

/*
 * Dynamic list of encoded keys produced by wb_idb_value_keys.
 */
struct wb_idb_key_list {
	struct wb_idb_key_writer *items;
	size_t count;
	size_t capacity;
};

int wb_idb_value_begin(struct wb_idb_value_writer *writer, struct wb_buffer *out);
int wb_idb_value_put(struct wb_idb_value_writer *writer, const struct wb_idb_item *item);

int wb_idb_value_reader_init(struct wb_idb_value_reader *reader, const unsigned char *bytes, size_t length);
int wb_idb_value_reader_next(struct wb_idb_value_reader *reader, struct wb_idb_value_item *item);
uint16_t wb_idb_value_item_unit(const struct wb_idb_value_item *item, size_t index);

int wb_idb_value_open(const unsigned char *bytes, size_t length, struct wb_idb_value *value);
void wb_idb_value_close(struct wb_idb_value *value);

void wb_idb_key_list_init(struct wb_idb_key_list *list);
void wb_idb_key_list_clear(struct wb_idb_key_list *list);
void wb_idb_key_list_release(struct wb_idb_key_list *list);

int wb_idb_value_injectable(const struct wb_idb_value *value, const uint16_t *path, size_t path_length);
int wb_idb_value_keys(const struct wb_idb_value *value, const struct wb_idb_key_path *path, const struct wb_idb_injected *injected, struct wb_idb_key_list *out, int *result);

#endif
