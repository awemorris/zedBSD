/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bytes a record keeps of what it put into its indexes (the value of an
 * item of a back tree): for each index with keys, in ascending order of the
 * index numbers,
 *
 *	index number, varint (1 or more)
 *	count of keys, varint (1 or more)
 *	the keys one after another, ascending and each once; no lengths, since a
 *	key of storage/indexed-key.h ends by itself
 *
 * There is no empty list: a record with no index keys has no back item.  The
 * keys are comparison keys (no -0).
 *
 * Everything here is pure C over base/ and libc: no threads, no clocks, no
 * global state.  Readers trust nothing: every length is checked against the
 * bytes that remain.
 */

#ifndef KEILAND_BROWSER_STORAGE_INDEXED_BACK_H
#define KEILAND_BROWSER_STORAGE_INDEXED_BACK_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

struct wb_idb_key_list;

/* The keys a record put into one index, pointing into the bytes of the list. */
struct wb_idb_back_run {
	uint32_t index;
	uint64_t count;
	const unsigned char *keys;
	size_t length;
};

/*
 * Appends the run of one index; the keys must be ascending and each once.
 * Nothing is appended for an empty list.  The caller appends the runs in
 * ascending order of their index numbers.  Returns 0, EINVAL or ENOMEM; on
 * failure out's length is unchanged.
 */
int wb_idb_back_append(struct wb_buffer *out, uint32_t index, const struct wb_idb_key_list *keys);

/* Checks a whole list once.  Returns 0 or EINVAL. */
int wb_idb_back_check(const unsigned char *bytes, size_t length);

/*
 * Gives the run at *at of a list and moves past it; *present is 0 at the end.
 * *at starts at 0.  Returns 0 or EINVAL.
 */
int wb_idb_back_next(const unsigned char *bytes, size_t length, size_t *at, struct wb_idb_back_run *run, int *present);

/*
 * Gives the key at *at of a run and moves past it; *present is 0 at the end.
 * *at starts at 0.  Returns 0 or EINVAL.
 */
int wb_idb_back_key(const struct wb_idb_back_run *run, size_t *at, const unsigned char **key, size_t *key_length, int *present);

#endif
