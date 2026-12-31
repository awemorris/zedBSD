/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The byte tools shared by the IndexedDB records on disk.
 *
 * A varint holds seven bits in each byte, lowest first, the top bit set
 * while more follow; only the shortest form is accepted.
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

/* Writes a number as a varint into out (WB_IDB_VARINT_MAX bytes); gives how many it used. */
size_t wb_idb_varint_write(unsigned char *out, uint64_t value);

/* Appends a number as a varint.  Returns 0, EINVAL or ENOMEM. */
int wb_idb_varint_append(struct wb_buffer *out, uint64_t value);

/* Reads a varint in its shortest form at *at, moving *at past it.  Returns 0 or EINVAL. */
int wb_idb_varint_read(const unsigned char *bytes, size_t length, size_t *at, uint64_t *value);

#endif
