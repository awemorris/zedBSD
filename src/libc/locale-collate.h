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
 * The string functions return 1 when the locale has tables and the answer is
 * stored, and 0 when it has none or memory ran short (the caller then answers
 * as the C locale does).
 */
int __zed_collate_weights(locale_t locale, const uint32_t *text, size_t count, size_t *position, uint32_t weights[COLL_WEIGHTS_MAX]);
int __zed_collate_cmp(locale_t locale, const uint32_t *left, size_t left_count, const uint32_t *right, size_t right_count);
int __zed_collate_strcoll(locale_t locale, const char *left, const char *right, int *result);
int __zed_collate_strxfrm(locale_t locale, char *destination, const char *source, size_t count, size_t *length);
int __zed_collate_wcscoll(locale_t locale, const wchar_t *left, const wchar_t *right, int *result);
int __zed_collate_wcsxfrm(locale_t locale, wchar_t *destination, const wchar_t *source, size_t count, size_t *length);

/* Reads the LC_COLLATE record of a locale; NULL for the locale in use. */
struct zed_locale_record *__zed_locale_collate_record(locale_t locale);

#endif
