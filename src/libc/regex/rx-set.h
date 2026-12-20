/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The characters of a bracket expression that match one character: ranges of
 * codes and character classes, possibly negated.
 */

#ifndef SRC_LIBC_REGEX_RX_SET_H
#define SRC_LIBC_REGEX_RX_SET_H

#include "src/libc/regex/rx-base.h"

#include <wctype.h>

/* The set matches what its ranges and classes do not. */
#define ZED_RX_SET_NEGATED 0x01U

/* Case is ignored: a character matches if it or its lower or upper form is in the ranges or classes. */
#define ZED_RX_SET_ICASE 0x02U

/* A newline never matches (REG_NEWLINE with a negated set). */
#define ZED_RX_SET_NO_NEWLINE 0x04U

/* One range of codes, both ends included. */
struct zed_rx_range {
	zed_rx_code low;
	zed_rx_code high;
};

struct zed_rx_set {
	/* The ranges; owned.  After __zed_rx_set_finish sorted by low, apart and not adjacent. */
	struct zed_rx_range *range;
	size_t range_count;
	size_t range_room;

	/* The character classes (wctype values); owned. */
	wctype_t *klass;
	size_t class_count;
	size_t class_room;

	/* ZED_RX_SET_* */
	unsigned flags;
};

/* Makes an empty set with flags (ZED_RX_SET_*). */
void __zed_rx_set_init(struct zed_rx_set *set, unsigned flags);

/* Adds the range low .. high (low <= high).  Returns REG_OK or REG_ESPACE (the set is unchanged). */
int __zed_rx_set_add_range(struct zed_rx_set *set, zed_rx_code low, zed_rx_code high);

/* Adds a character class (a value wctype gave, not 0).  Returns REG_OK or REG_ESPACE. */
int __zed_rx_set_add_class(struct zed_rx_set *set, wctype_t klass);

/* Sorts and merges the ranges (overlapping and adjacent ones become one).  Called once, after the last add. */
void __zed_rx_set_finish(struct zed_rx_set *set);

/*
 * Returns 1 if the character matches the set: not above ZED_RX_CHAR_MAX; not
 * a newline when ZED_RX_SET_NO_NEWLINE; in a range or a class (with
 * ZED_RX_SET_ICASE also through its lower or upper form); the answer inverted
 * when ZED_RX_SET_NEGATED.  The set must be finished.
 */
int __zed_rx_set_has(const struct zed_rx_set *set, zed_rx_code code);

/* Frees the ranges and classes; the set is then empty. */
void __zed_rx_set_free(struct zed_rx_set *set);

#endif
