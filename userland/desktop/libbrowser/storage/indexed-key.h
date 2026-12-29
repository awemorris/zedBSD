/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Order-preserving byte encoding and decoding for IndexedDB keys.
 *
 * Every valid key encodes to a unique canonical byte sequence whose unsigned
 * byte order matches IndexedDB key ordering (number < date < string < binary
 * < array).  The encoding is self-delimiting so composite index keys can be
 * split into index key and primary key without length prefixes.
 *
 * Comparison bytes normalize -0 to +0.  When a key contains at least one -0
 * number, the writer also builds a parallel original byte sequence that
 * preserves -0 so script-visible keys retain their sign.
 *
 * Everything here is pure C over base/ and libc: no threads, no clocks, no
 * global state, and no recursion.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_KEY_H
#define KEILAND_BROWSER_STORAGE_INDEXED_KEY_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Implementation limits not imposed by the IndexedDB specification:
 * an encoded key is at most 1 MiB, and array keys nest at most 64 levels.
 */
#define WB_IDB_KEY_MAX		(1024U * 1024U)
#define WB_IDB_KEY_DEPTH_MAX	64U

/* Leading type tag bytes of encoded IndexedDB keys. */
#define WB_IDB_KEY_TAG_END	0x00U
#define WB_IDB_KEY_TAG_NUMBER	0x10U
#define WB_IDB_KEY_TAG_DATE	0x20U
#define WB_IDB_KEY_TAG_STRING	0x30U
#define WB_IDB_KEY_TAG_BINARY	0x40U
#define WB_IDB_KEY_TAG_ARRAY	0x50U

/*
 * Kinds of decoded key parts yielded by wb_idb_key_reader_next.
 */
enum wb_idb_key_kind {
	WB_IDB_KEY_DONE,
	WB_IDB_KEY_NUMBER,
	WB_IDB_KEY_DATE,
	WB_IDB_KEY_STRING,
	WB_IDB_KEY_BINARY,
	WB_IDB_KEY_ARRAY_OPEN,
	WB_IDB_KEY_ARRAY_CLOSE
};

/*
 * Incremental encoder for one IndexedDB key.
 *
 * key receives the comparison bytes (-0 normalized to +0).  original is
 * allocated only once a -0 number is written (minus_zero becomes 1) and
 * carries the same key with -0 encoded distinctly.
 */
struct wb_idb_key_writer {
	struct wb_buffer key;
	struct wb_buffer original;
	int minus_zero;
	unsigned depth;
	int has_root;
	int ended;
	int failed;
};

/*
 * One token emitted by wb_idb_key_reader_next.
 *
 * For WB_IDB_KEY_STRING and WB_IDB_KEY_BINARY, units or bytes points into
 * the reader's internal scratch buffer and stays valid until the next call
 * to wb_idb_key_reader_next or wb_idb_key_reader_release.
 */
struct wb_idb_key_token {
	int kind;
	double number;
	const uint16_t *units;
	const unsigned char *bytes;
	size_t length;
};

/*
 * Streaming decoder for one encoded IndexedDB key.
 *
 * Borrows the input byte slice and owns scratch storage for decoded string
 * code units and binary byte runs.
 */
struct wb_idb_key_reader {
	const unsigned char *bytes;
	size_t length;
	size_t at;
	unsigned depth;
	int original;
	int finished;
	struct wb_units units;
	struct wb_buffer scratch;
};

void wb_idb_key_writer_begin(struct wb_idb_key_writer *writer);
int wb_idb_key_writer_number(struct wb_idb_key_writer *writer, double value);
int wb_idb_key_writer_date(struct wb_idb_key_writer *writer, double value);
int wb_idb_key_writer_string(struct wb_idb_key_writer *writer, const uint16_t *units, size_t length);
int wb_idb_key_writer_string_raw(struct wb_idb_key_writer *writer, const unsigned char *data, size_t length, unsigned width);
int wb_idb_key_writer_binary(struct wb_idb_key_writer *writer, const unsigned char *bytes, size_t length);
int wb_idb_key_writer_array_open(struct wb_idb_key_writer *writer);
int wb_idb_key_writer_array_close(struct wb_idb_key_writer *writer);
int wb_idb_key_writer_end(struct wb_idb_key_writer *writer);
void wb_idb_key_writer_release(struct wb_idb_key_writer *writer);

void wb_idb_key_reader_init(struct wb_idb_key_reader *reader, const unsigned char *bytes, size_t length, int original);
int wb_idb_key_reader_next(struct wb_idb_key_reader *reader, struct wb_idb_key_token *token);
void wb_idb_key_reader_release(struct wb_idb_key_reader *reader);

int wb_idb_key_measure(const unsigned char *bytes, size_t length, int original, size_t *used);
int wb_idb_key_compare(const unsigned char *a, size_t a_length, const unsigned char *b, size_t b_length);
int wb_idb_key_separator(const unsigned char *before, size_t before_length, const unsigned char *at, size_t at_length, struct wb_buffer *out);

#endif
