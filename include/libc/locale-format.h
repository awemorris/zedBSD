/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file format of a compiled locale (locale.zloc), shared by the libc
 * that reads it, localedef that writes it and locale that lists it.
 *
 * All numbers are 32-bit and big-endian.  A file is:
 *
 *   header (28 bytes):
 *     0   magic "ZLOCALE1" (8 bytes)
 *     8   version (KERN_LOCALE_VERSION_MIN to KERN_LOCALE_VERSION)
 *     12  size of the header (KERN_LOCALE_HEADER_SIZE)
 *     16  number of entries
 *     20  offset of the entry table
 *     24  offset of the value area
 *   entry table: 16 bytes for each entry, sorted by key, without repeats:
 *     0   key (enum kern_locale_key, or enum kern_locale_blob for the
 *         binary tables of a version 2 file)
 *     4   category (LC_CTYPE, LC_NUMERIC, ...) the key belongs to
 *     8   offset of the value, from the start of the file
 *     12  length of the value in bytes
 *   value area: a string key's value is a NUL-terminated string (the
 *   length does not count the NUL); a binary table's value is a run of
 *   32-bit words with no terminator.
 *
 * The string keys are listed in KERN_LOCALE_KEYS with the value the C
 * locale and the C.UTF-8 locale have for each.
 */

#ifndef LIBC_KERN_LOCALE_FORMAT_H
#define LIBC_KERN_LOCALE_FORMAT_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#define KERN_LOCALE_MAGIC "ZLOCALE1"
#define KERN_LOCALE_MAGIC_SIZE 8U
#define KERN_LOCALE_VERSION 2U
/* The oldest version a reader accepts: version 1 records hold only strings. */
#define KERN_LOCALE_VERSION_MIN 1U
#define KERN_LOCALE_HEADER_SIZE 28U
#define KERN_LOCALE_ENTRY_SIZE 16U

/* id, category, localedef/locale keyword, C value, C.UTF-8 value */
#define KERN_LOCALE_KEYS(X)                                                  \
	X(CODESET, LC_CTYPE, "charmap", "US-ASCII", "UTF-8")                   \
	X(DECIMAL_POINT, LC_NUMERIC, "decimal_point", ".", ".")                \
	X(THOUSANDS_SEP, LC_NUMERIC, "thousands_sep", "", "")                  \
	X(GROUPING, LC_NUMERIC, "grouping", "", "")                            \
	X(INT_CURR_SYMBOL, LC_MONETARY, "int_curr_symbol", "", "")             \
	X(CURRENCY_SYMBOL, LC_MONETARY, "currency_symbol", "", "")             \
	X(MON_DECIMAL_POINT, LC_MONETARY, "mon_decimal_point", "", "")         \
	X(MON_THOUSANDS_SEP, LC_MONETARY, "mon_thousands_sep", "", "")         \
	X(MON_GROUPING, LC_MONETARY, "mon_grouping", "", "")                   \
	X(POSITIVE_SIGN, LC_MONETARY, "positive_sign", "", "")                 \
	X(NEGATIVE_SIGN, LC_MONETARY, "negative_sign", "", "")                 \
	X(INT_FRAC_DIGITS, LC_MONETARY, "int_frac_digits", "127", "127")       \
	X(FRAC_DIGITS, LC_MONETARY, "frac_digits", "127", "127")               \
	X(P_CS_PRECEDES, LC_MONETARY, "p_cs_precedes", "127", "127")           \
	X(P_SEP_BY_SPACE, LC_MONETARY, "p_sep_by_space", "127", "127")         \
	X(N_CS_PRECEDES, LC_MONETARY, "n_cs_precedes", "127", "127")           \
	X(N_SEP_BY_SPACE, LC_MONETARY, "n_sep_by_space", "127", "127")         \
	X(P_SIGN_POSN, LC_MONETARY, "p_sign_posn", "127", "127")               \
	X(N_SIGN_POSN, LC_MONETARY, "n_sign_posn", "127", "127")               \
	X(D_T_FMT, LC_TIME, "d_t_fmt", "%a %b %e %H:%M:%S %Y",                 \
	  "%a %b %e %H:%M:%S %Y")                                              \
	X(D_FMT, LC_TIME, "d_fmt", "%m/%d/%y", "%m/%d/%y")                     \
	X(T_FMT, LC_TIME, "t_fmt", "%H:%M:%S", "%H:%M:%S")                     \
	X(T_FMT_AMPM, LC_TIME, "t_fmt_ampm", "%I:%M:%S %p", "%I:%M:%S %p")     \
	X(AM_STR, LC_TIME, "am_pm[0]", "AM", "AM")                             \
	X(PM_STR, LC_TIME, "am_pm[1]", "PM", "PM")                             \
	X(ABDAY_1, LC_TIME, "abday[0]", "Sun", "Sun")                          \
	X(ABDAY_2, LC_TIME, "abday[1]", "Mon", "Mon")                          \
	X(ABDAY_3, LC_TIME, "abday[2]", "Tue", "Tue")                          \
	X(ABDAY_4, LC_TIME, "abday[3]", "Wed", "Wed")                          \
	X(ABDAY_5, LC_TIME, "abday[4]", "Thu", "Thu")                          \
	X(ABDAY_6, LC_TIME, "abday[5]", "Fri", "Fri")                          \
	X(ABDAY_7, LC_TIME, "abday[6]", "Sat", "Sat")                          \
	X(DAY_1, LC_TIME, "day[0]", "Sunday", "Sunday")                        \
	X(DAY_2, LC_TIME, "day[1]", "Monday", "Monday")                        \
	X(DAY_3, LC_TIME, "day[2]", "Tuesday", "Tuesday")                      \
	X(DAY_4, LC_TIME, "day[3]", "Wednesday", "Wednesday")                  \
	X(DAY_5, LC_TIME, "day[4]", "Thursday", "Thursday")                    \
	X(DAY_6, LC_TIME, "day[5]", "Friday", "Friday")                        \
	X(DAY_7, LC_TIME, "day[6]", "Saturday", "Saturday")                    \
	X(ABMON_1, LC_TIME, "abmon[0]", "Jan", "Jan")                          \
	X(ABMON_2, LC_TIME, "abmon[1]", "Feb", "Feb")                          \
	X(ABMON_3, LC_TIME, "abmon[2]", "Mar", "Mar")                          \
	X(ABMON_4, LC_TIME, "abmon[3]", "Apr", "Apr")                          \
	X(ABMON_5, LC_TIME, "abmon[4]", "May", "May")                          \
	X(ABMON_6, LC_TIME, "abmon[5]", "Jun", "Jun")                          \
	X(ABMON_7, LC_TIME, "abmon[6]", "Jul", "Jul")                          \
	X(ABMON_8, LC_TIME, "abmon[7]", "Aug", "Aug")                          \
	X(ABMON_9, LC_TIME, "abmon[8]", "Sep", "Sep")                          \
	X(ABMON_10, LC_TIME, "abmon[9]", "Oct", "Oct")                         \
	X(ABMON_11, LC_TIME, "abmon[10]", "Nov", "Nov")                        \
	X(ABMON_12, LC_TIME, "abmon[11]", "Dec", "Dec")                        \
	X(MON_1, LC_TIME, "mon[0]", "January", "January")                      \
	X(MON_2, LC_TIME, "mon[1]", "February", "February")                    \
	X(MON_3, LC_TIME, "mon[2]", "March", "March")                          \
	X(MON_4, LC_TIME, "mon[3]", "April", "April")                          \
	X(MON_5, LC_TIME, "mon[4]", "May", "May")                              \
	X(MON_6, LC_TIME, "mon[5]", "June", "June")                            \
	X(MON_7, LC_TIME, "mon[6]", "July", "July")                            \
	X(MON_8, LC_TIME, "mon[7]", "August", "August")                        \
	X(MON_9, LC_TIME, "mon[8]", "September", "September")                  \
	X(MON_10, LC_TIME, "mon[9]", "October", "October")                     \
	X(MON_11, LC_TIME, "mon[10]", "November", "November")                  \
	X(MON_12, LC_TIME, "mon[11]", "December", "December")                  \
	X(ERA, LC_TIME, "era", "", "")                                         \
	X(ERA_D_FMT, LC_TIME, "era_d_fmt", "", "")                             \
	X(ERA_D_T_FMT, LC_TIME, "era_d_t_fmt", "", "")                         \
	X(ERA_T_FMT, LC_TIME, "era_t_fmt", "", "")                             \
	X(ALT_DIGITS, LC_TIME, "alt_digits", "", "")                           \
	X(YESEXPR, LC_MESSAGES, "yesexpr", "^[yY]", "^[yY]")                   \
	X(NOEXPR, LC_MESSAGES, "noexpr", "^[nN]", "^[nN]")                     \
	X(YESSTR, LC_MESSAGES, "yesstr", "yes", "yes")                         \
	X(NOSTR, LC_MESSAGES, "nostr", "no", "no")                             \
	X(COLLATE, LC_COLLATE, "order_start", "forward", "forward")

enum kern_locale_key {
	KERN_LOCALE_KEY_INVALID = 0,
#define KERN_LOCALE_ENUM(name, category, keyword, c_value, utf8_value)       \
	KERN_LOCALE_KEY_##name,
	KERN_LOCALE_KEYS(KERN_LOCALE_ENUM)
#undef KERN_LOCALE_ENUM
	KERN_LOCALE_KEY_COUNT
};

/*
 * Keys of the binary tables of a version 2 record.  Their entries follow
 * the string keys (entries stay sorted by key); a value is a run of
 * big-endian 32-bit words, its length a multiple of 4, with no terminator.
 */
enum kern_locale_blob {
	KERN_LOCALE_BLOB_FIRST = 0x100,
	KERN_LOCALE_BLOB_CTYPE_CLASS_NAMES = KERN_LOCALE_BLOB_FIRST,
	KERN_LOCALE_BLOB_CTYPE_CLASSES,
	KERN_LOCALE_BLOB_CTYPE_TOUPPER,
	KERN_LOCALE_BLOB_CTYPE_TOLOWER,
	KERN_LOCALE_BLOB_COLLATE_HEADER,
	KERN_LOCALE_BLOB_COLLATE_CHARS,
	KERN_LOCALE_BLOB_COLLATE_ELEMENTS,
	KERN_LOCALE_BLOB_LIMIT
};

static __inline uint32_t
kern_locale_get32(const unsigned char *bytes)
{
	return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
	       (uint32_t)bytes[2] << 8 | (uint32_t)bytes[3];
}

static __inline void
kern_locale_put32(unsigned char *bytes, uint32_t value)
{
	bytes[0] = (unsigned char)(value >> 24);
	bytes[1] = (unsigned char)(value >> 16);
	bytes[2] = (unsigned char)(value >> 8);
	bytes[3] = (unsigned char)value;
}

#ifdef __cplusplus
}
#endif

#endif
