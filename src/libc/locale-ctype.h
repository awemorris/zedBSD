/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The character class and case mapping tables of a locale (LC_CTYPE), and the
 * entry points the ctype and wide character functions share to read them.
 */

#ifndef KERN_LIBC_LOCALE_CTYPE_H
#define KERN_LIBC_LOCALE_CTYPE_H

#include "src/libc/locale-db.h"

#include <locale.h>
#include <stdint.h>
#include <wchar.h>
#include <wctype.h>

struct zed_locale_record;

/*
 * The classes every locale has, one bit each, in the order the table of class
 * names of a locale record lists them.  A class a locale defines with charclass
 * takes the next bit.
 */
#define ZED_CTYPE_UPPER 0x00000001U
#define ZED_CTYPE_LOWER 0x00000002U
#define ZED_CTYPE_ALPHA 0x00000004U
#define ZED_CTYPE_DIGIT 0x00000008U
#define ZED_CTYPE_SPACE 0x00000010U
#define ZED_CTYPE_CNTRL 0x00000020U
#define ZED_CTYPE_PUNCT 0x00000040U
#define ZED_CTYPE_GRAPH 0x00000080U
#define ZED_CTYPE_PRINT 0x00000100U
#define ZED_CTYPE_XDIGIT 0x00000200U
#define ZED_CTYPE_BLANK 0x00000400U

/* How many classes are fixed, and the most classes a locale may have. */
#define ZED_CTYPE_FIXED_COUNT 11U
#define ZED_CTYPE_CLASS_MAX 32U

/*
 * Entry points that read the tables of a locale.  A locale of NULL means the
 * locale in use by the calling thread.
 *
 * __zed_ctype_mask stores the classes a character is in and returns 1 when the
 * locale has tables; it returns 0 when it has none (the C locales, a record of
 * version 1, a record whose tables are not well formed), and the caller then
 * answers from the fixed rules of the C library.  __zed_ctype_map does the same
 * for the case mappings, storing the partner of the character (the character
 * itself when it has none).  __zed_ctype_class returns the number of the class
 * a locale defines under a name, or -1.
 */
int __zed_ctype_mask(locale_t locale, uint32_t character, unsigned *mask);
int __zed_ctype_map(locale_t locale, int upper, uint32_t character,
		    uint32_t *mapped);
int __zed_ctype_class(locale_t locale, const char *name);

/*
 * Tells whether any locale with class tables has been loaded.
 *
 * When none has, a classification is answered from the fixed rules at the
 * cost of one comparison, without finding the locale in use.
 */
static __inline int
__zed_ctype_tables_loaded(void)
{
	unsigned loaded;

	/* Reads the flag the reader of locale records sets. */
	loaded = __atomic_load_n(&zed_locale_ctype_tables, __ATOMIC_ACQUIRE);
	if (loaded != 0)
		return 1;

	/* No locale has tables. */
	return 0;
}

/* Reads the LC_CTYPE record of a locale; NULL for the locale in use. */
struct zed_locale_record *__zed_locale_ctype_record(locale_t locale);

/* The class tests and case mappings of single bytes (ctype.c). */
int __zed_byte_class(locale_t locale, int character, unsigned classes);
int __zed_byte_map(locale_t locale, int character, int upper);

/* The class tests and case mappings of wide characters (wide.c). */
int __zed_wide_class(locale_t locale, wint_t character, unsigned classes);
wint_t __zed_wide_map(locale_t locale, wint_t character, int upper);
wctype_t __zed_wide_wctype(locale_t locale, const char *name);
int __zed_wide_iswctype(locale_t locale, wint_t character, wctype_t type);

#endif
