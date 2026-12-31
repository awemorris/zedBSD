/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The byte tools shared by the IndexedDB records on disk.
 *
 * Integers of a fixed size are little-endian.  A varint holds seven bits in
 * each byte, lowest first, the top bit set while more follow; only the
 * shortest form is accepted.  A run is a varint length and that many bytes.
 * A text is a varint number of UTF-16 units and two bytes for each.
 *
 * Everything here is pure C over base/ and libc: no threads, no clocks, no
 * global state.  Readers trust nothing: every length is checked against the
 * bytes that remain.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_BYTES_H
#define KEILAND_BROWSER_STORAGE_INDEXED_BYTES_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/* The most bytes of a varint. */
#define WB_IDB_VARINT_MAX	10U

/* Stores and reads a 32-bit or a 64-bit number, little-endian, at any address. */
void wb_idb_put_u32(unsigned char *out, uint32_t value);
void wb_idb_put_u64(unsigned char *out, uint64_t value);
uint32_t wb_idb_get_u32(const unsigned char *in);
uint64_t wb_idb_get_u64(const unsigned char *in);

/* Writes a number as a varint into out (WB_IDB_VARINT_MAX bytes); gives how many it used. */
size_t wb_idb_varint_write(unsigned char *out, uint64_t value);

/* Appends a number as a varint.  Returns 0, EINVAL or ENOMEM. */
int wb_idb_varint_append(struct wb_buffer *out, uint64_t value);

/* Appends a run: its length as a varint, then its bytes.  Returns 0, EINVAL or ENOMEM; on failure out's length is unchanged. */
int wb_idb_run_append(struct wb_buffer *out, const unsigned char *bytes, size_t length);

/* Reads a varint in its shortest form at *at, moving *at past it.  Returns 0 or EINVAL. */
int wb_idb_varint_read(const unsigned char *bytes, size_t length, size_t *at, uint64_t *value);

/* Reads a run at *at, moving *at past it; *run points into bytes.  Returns 0 or EINVAL. */
int wb_idb_run_read(const unsigned char *bytes, size_t length, size_t *at, const unsigned char **run, size_t *run_length);

/*
 * Appends a text, whatever its units (a surrogate without its pair stays).
 * Returns 0, EINVAL or ENOMEM; on failure out's length is unchanged.
 */
int wb_idb_text_append(struct wb_buffer *out, const struct wb_units *text);

/*
 * Reads a text at *at, moving *at past it, and appends its units to text.
 * The number of units is compared with the bytes that remain before memory is
 * taken.  Returns 0, EINVAL or ENOMEM.
 */
int wb_idb_text_read(const unsigned char *bytes, size_t length, size_t *at, struct wb_units *text);

#endif
