/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Sorted disjoint range tracking for 64 KiB file units present locally.
 */

#ifndef CLOUDSYNC_RANGES_H
#define CLOUDSYNC_RANGES_H

#include <stdint.h>

struct mj_value;

/*
 * Set of half-open [first, last) 64 KiB unit intervals held in a local file.
 */
struct cl_ranges {
	uint32_t count;
	uint32_t whole;
	struct {
		uint64_t first;
		uint64_t last;
	} *list;
};	/* units; last is not in it */

int cl_ranges_add(struct cl_ranges *ranges, uint64_t first, uint64_t last);		/* ENOMEM; joins what touches */
int cl_ranges_missing(const struct cl_ranges *ranges, uint64_t from, uint64_t units, uint64_t *first, uint64_t *last);	/* 0: one hole at or after from; ENOENT: none */
uint64_t cl_ranges_units(const struct cl_ranges *ranges);
int cl_ranges_store(const struct cl_ranges *ranges, struct mj_value **json);		/* the 256 longest; whole: null */
int cl_ranges_read(struct mj_value *json, uint64_t units, struct cl_ranges *ranges);	/* EINVAL: out of order, overlapping, past units */
void cl_ranges_clear(struct cl_ranges *ranges);

#endif
