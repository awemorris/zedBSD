/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The collation tables of a locale (LC_COLLATE), and the entry points the
 * string and wide string functions share to read them.
 */

#ifndef KERN_LIBC_LOCALE_COLLATE_H
#define KERN_LIBC_LOCALE_COLLATE_H

#include "src/libc/locale-db.h"

#include <limits.h>
#include <locale.h>
#include <stddef.h>
#include <stdint.h>

struct zed_locale_record;

/*
 * The weights are kept in three bytes by the transformation functions, so a
 * table with a larger weight is not used.
 */
#define ZED_COLLATE_WEIGHT_MAX 0x00f00000U

/* The most characters a collating element has. */
#define ZED_COLLATE_ELEMENT_CHARS_MAX 32U

/* The most characters __zed_collate_equiv is asked for by the pattern matchers. */
#define ZED_COLLATE_EQUIV_MAX 1024U

/*
 * Entry points that read the tables of a locale.  A locale of NULL means the
 * locale in use by the calling thread.
 *
 * __zed_collate_weights stores the weights a character or collating element
 * of a text has, one for each level, and advances the position past it.  It
 * returns 1, or 0 when the locale has no tables (nothing is stored or moved).
 *
 * __zed_collate_cmp compares two texts of code points in the order of the
 * locale, and returns a negative number, 0 or a positive number.  A locale
 * without tables orders by code point.
 *
 * __zed_collate_equiv stores the characters that are equal to a character at
 * the first level (the equivalence class a pattern writes as [=c=]), the
 * character itself first, and returns how many, never more than the room.  A
 * locale without tables, a character it does not order and a character that
 * is ignored at the first level have only themselves.
 *
 * __zed_collate_symbol reads the name inside [.name.] (bytes, in the
 * encoding of the locale) and stores the characters it stands for in seq,
 * which has room for ZED_COLLATE_ELEMENT_CHARS_MAX of them, and their number
 * in *seq_len.  A name of one character stands for that character; a name of
 * several is a collating element the locale has.  Returns 0, or -1 when the
 * name is neither.
 *
 * The string functions return 1 when the locale has tables and the answer is
 * stored, and 0 when it has none or memory ran short (the caller then answers
 * as the C locale does).
 */
int __zed_collate_weights(locale_t locale, const uint32_t *text, size_t count, size_t *position, uint32_t weights[COLL_WEIGHTS_MAX]);
int __zed_collate_cmp(locale_t locale, const uint32_t *left, size_t left_count, const uint32_t *right, size_t right_count);
int __zed_collate_equiv(locale_t locale, uint32_t character, uint32_t *out, size_t capacity);
int __zed_collate_symbol(locale_t locale, const char *name, size_t length, uint32_t *seq, size_t *seq_len);
int __zed_collate_strcoll(locale_t locale, const char *left, const char *right, int *result);
int __zed_collate_strxfrm(locale_t locale, char *destination, const char *source, size_t count, size_t *length);
int __zed_collate_wcscoll(locale_t locale, const wchar_t *left, const wchar_t *right, int *result);
int __zed_collate_wcsxfrm(locale_t locale, wchar_t *destination, const wchar_t *source, size_t count, size_t *length);

/* Reads the LC_COLLATE record of a locale; NULL for the locale in use. */
struct zed_locale_record *__zed_locale_collate_record(locale_t locale);

#endif
