/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared pieces of the regular expression matcher: the character type,
 * the limits, sets of positions, and the handling of one character.
 */

#ifndef SRC_LIBC_REGEX_RX_BASE_H
#define SRC_LIBC_REGEX_RX_BASE_H

#include <regex.h>
#include <stddef.h>
#include <stdint.h>

/*
 * A character of a pattern or a subject: the value mbrtowc gives, or
 * ZED_RX_CODE_BAD with the byte in the low 8 bits for a byte that does not
 * begin a character, or ZED_RX_CODE_NONE where there is no character (before
 * the start or after the end of a subject).
 */
typedef uint32_t zed_rx_code;

/* The largest value a character can have; larger codes match no atom. */
#define ZED_RX_CHAR_MAX 0x7fffffffU

/* A byte that does not begin a character (OR'ed with the byte). */
#define ZED_RX_CODE_BAD 0x80000000U

/* No character. */
#define ZED_RX_CODE_NONE 0xffffffffU

/* The deepest nesting of subexpressions; deeper is REG_ESPACE. */
#define ZED_RX_NEST_MAX 255U

/* The most nodes of a tree after the repetitions are expanded; more is REG_ESPACE. */
#define ZED_RX_NODES_MAX 262144U

/* The most instructions of all programs of one expression; more is REG_ESPACE. */
#define ZED_RX_PROGRAM_MAX 1048576U

/* The longest name of a character class in [:name:] (the POSIX minimum of CHARCLASS_NAME_MAX). */
#define ZED_RX_CLASS_NAME_MAX 14U

/* How many entries longer than one character a [...] can list; one more is REG_ESPACE. */
#define ZED_RX_ELEMENTS_MAX 64U

/*
 * The most bytes the search for back references keeps of the sets of
 * positions it has worked out.  Past it the older sets are forgotten and
 * worked out again when asked for; the result is the same.  The states it has
 * been in are not under this limit.  A test may give another value on the
 * command line.
 */
#ifndef ZED_RX_MEMO_BYTES_MAX
#define ZED_RX_MEMO_BYTES_MAX 8388608UL
#endif

/*
 * A search whose answer may depend on text far away looks at a short part of
 * it first: how many characters that part has, how many times longer the next
 * one is, and the longest part that is tried for an expression without back
 * references, which has a quicker way for the whole text.
 */
#ifndef ZED_RX_PART_FIRST
#define ZED_RX_PART_FIRST 64
#endif
#ifndef ZED_RX_PART_GROWTH
#define ZED_RX_PART_GROWTH 4
#endif
#ifndef ZED_RX_PART_MAX
#define ZED_RX_PART_MAX 1024
#endif

/* The steps and the characters swept, for each character of a part, after which the search of the part is given up. */
#ifndef ZED_RX_PART_STEPS
#define ZED_RX_PART_STEPS 32
#endif
#ifndef ZED_RX_PART_SWEPT
#define ZED_RX_PART_SWEPT 256
#endif

/* A set of positions 0 .. count - 1. */
struct zed_rx_bits {
	/* How many positions the set can hold. */
	size_t count;

	/* The bits, (count + bits per word - 1) / bits per word words; owned. */
	unsigned long *word;
};

/*
 * Makes an empty set of count positions (count may be 0).  Returns REG_OK,
 * or REG_ESPACE when memory runs out (bits is then empty and safe to free).
 */
int __zed_rx_bits_init(struct zed_rx_bits *bits, size_t count);

/* Frees the words of a set; the set is then empty.  bits may be empty. */
void __zed_rx_bits_free(struct zed_rx_bits *bits);

/* Removes every position. */
void __zed_rx_bits_clear(struct zed_rx_bits *bits);

/* Adds a position; index < count. */
void __zed_rx_bits_set(struct zed_rx_bits *bits, size_t index);

/* Returns 1 if the position is in the set, 0 if not or if index >= count. */
int __zed_rx_bits_test(const struct zed_rx_bits *bits, size_t index);

/* Keeps in out only the positions that are also in other; the counts are equal. */
void __zed_rx_bits_and(struct zed_rx_bits *out, const struct zed_rx_bits *other);

/* Makes out hold the positions of in; the counts are equal. */
void __zed_rx_bits_copy(struct zed_rx_bits *out, const struct zed_rx_bits *in);

/* Removes the positions low .. high (low <= high < count). */
void __zed_rx_bits_clear_range(struct zed_rx_bits *bits, size_t low, size_t high);

/*
 * Finds the highest position in low .. high that is in both sets (the counts
 * are equal, low <= high < count).  Returns 1 and stores it, or 0 when there is
 * none.  Looks at the words of low .. high only.
 */
int __zed_rx_bits_highest_both(const struct zed_rx_bits *left, const struct zed_rx_bits *right, size_t low, size_t high, size_t *index);

/* As __zed_rx_bits_highest_both, the lowest position. */
int __zed_rx_bits_lowest_both(const struct zed_rx_bits *left, const struct zed_rx_bits *right, size_t low, size_t high, size_t *index);

/*
 * Finds the highest position in low .. high (both included, high < count,
 * low <= high).  Returns 1 and stores it, or 0 when there is none.
 */
int __zed_rx_bits_highest(const struct zed_rx_bits *bits, size_t low, size_t high, size_t *index);

/* As __zed_rx_bits_highest, the lowest position. */
int __zed_rx_bits_lowest(const struct zed_rx_bits *bits, size_t low, size_t high, size_t *index);

/*
 * towlower and towupper of a character; a code above ZED_RX_CHAR_MAX, or
 * above what wint_t holds, is returned as it is.
 */
zed_rx_code __zed_rx_fold_lower(zed_rx_code code);
zed_rx_code __zed_rx_fold_upper(zed_rx_code code);

/*
 * Returns 1 if two characters are the same: equal, or with icase also when
 * their lower or their upper forms are equal.
 */
int __zed_rx_same(zed_rx_code left, zed_rx_code right, int icase);

/* Returns 1 for '_' and for what iswalnum accepts; 0 for NONE and BAD codes. */
int __zed_rx_is_word(zed_rx_code code);

/*
 * Reads one character at bytes, of which available (at least 1) may be read,
 * with mbrtowc and a conversion state of its own, so that threads do not
 * share one.  Stores its code and returns its length in bytes: a byte below
 * 0x80 is its own code of length 1 (a NUL byte is code 0); a byte that does
 * not begin a character within available bytes is ZED_RX_CODE_BAD | byte of
 * length 1.  Never reads past available bytes.
 */
size_t __zed_rx_decode(const char *bytes, size_t available, zed_rx_code *code);

#endif
