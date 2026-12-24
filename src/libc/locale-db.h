/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_LIBC_LOCALE_DB_H
#define KERN_LIBC_LOCALE_DB_H

#include <locale-format.h>

struct zed_locale_record;

struct zed_locale_record *zed_locale_record_load(const char *);
const char *zed_locale_record_name(const struct zed_locale_record *);
const char *zed_locale_record_value(const struct zed_locale_record *,
				    enum kern_locale_key);
unsigned zed_locale_record_utf8(const struct zed_locale_record *);
const unsigned char *zed_locale_record_blob(const struct zed_locale_record *,
					    enum kern_locale_blob, uint32_t *);
int zed_locale_key_category(enum kern_locale_key);

/*
 * Nonzero when a name spells the built-in C.UTF-8 locale: "C." and then UTF-8
 * in any case, with or without the hyphen.
 */
int zed_locale_name_is_c_utf8(const char *);

/*
 * Nonzero once a record with character class tables has been loaded.
 *
 * It stays 0 in a program that never loads one, so the ctype functions can
 * answer from their fixed rules without looking at the locale.
 */
extern unsigned zed_locale_ctype_tables;

/*
 * What the reader of the character class tables learned about a record:
 * 0 before it looked, 1 when the tables are well formed, 2 when the record
 * has none or they are not well formed.
 */
unsigned zed_locale_record_ctype_state(const struct zed_locale_record *);
void zed_locale_record_set_ctype_state(struct zed_locale_record *, unsigned);

/*
 * What the reader of the collation tables learned about a record: 0 before
 * it looked, 1 when the tables are well formed, 2 when the record has none or
 * they are not well formed.  The largest weight of well formed tables is kept
 * with the verdict.
 */
unsigned zed_locale_record_collate_state(const struct zed_locale_record *, uint32_t *);
void zed_locale_record_set_collate_state(struct zed_locale_record *, unsigned, uint32_t);

#endif
