/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The four Unicode normalization forms (UAX #15), from the tables that
 * tools/gen-unicode-normalize.py makes of the Unicode Character Database.
 * The Hangul syllables are computed, not looked up.
 */

#ifndef KEILAND_BROWSER_BASE_UNICODE_NORMALIZE_H
#define KEILAND_BROWSER_BASE_UNICODE_NORMALIZE_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/* The four normalization forms of UAX #15. */
enum wb_normal_form {
	WB_NFC = 0,
	WB_NFD,
	WB_NFKC,
	WB_NFKD
};

/* The most code points a single code point decomposes into. */
#define WB_NORMAL_MAX		18U

/* A decomposition: count code points at offset in wb_normal_points. */
struct wb_normal_entry {
	uint32_t code_point;
	uint16_t offset;
	uint8_t count;
	uint8_t compatibility;	/* 1: only NFKC and NFKD use it */
};

/* A pair that composes, sorted by first and then second. */
struct wb_normal_pair {
	uint32_t first;
	uint32_t second;
	uint32_t composed;
};

/* A range of code points of one combining class other than 0. */
struct wb_normal_class {
	uint32_t first;
	uint32_t last;
	uint32_t value;
};

/* The generated tables (each sorted by code point, constant for the life of the program). */
extern const struct wb_normal_entry wb_normal_entries[];
extern const size_t wb_normal_entries_count;
extern const uint32_t wb_normal_points[];
extern const size_t wb_normal_points_count;
extern const struct wb_normal_pair wb_normal_pairs[];
extern const size_t wb_normal_pairs_count;
extern const struct wb_normal_class wb_normal_classes[];
extern const size_t wb_normal_classes_count;

/*
 * Appends the normalization of length UTF-16 units to out.
 *
 * units: the text; a surrogate without its pair is kept as it is and takes
 *        no part in composing.  Not NULL unless length is 0.
 * out:   an initialized list; what it held before the call stays and is not
 *        read.  On failure its contents after the old length are unspecified.
 * Returns 0 or ENOMEM.  Keeps no state: any thread may call it.
 */
int wb_normalize(const uint16_t *units, size_t length, enum wb_normal_form form, struct wb_units *out);

/*
 * Tells whether length UTF-16 units are surely in a form already, by the
 * characters' values alone (1), or have to be looked at (0).
 */
int wb_normal_quick(const uint16_t *units, size_t length, enum wb_normal_form form);

/* The canonical combining class of a code point (0 for a starter). */
unsigned wb_combining_class(uint32_t code_point);

#endif
