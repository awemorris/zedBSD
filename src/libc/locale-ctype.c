/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the LC_CTYPE tables of a locale record: the character classes, the
 * names of the classes, and the upper and lower case mappings.
 */

#include "src/libc/locale-ctype.h"
#include "src/libc/locale-db.h"

#include <string.h>

/* The state of the tables of a record before and after they are checked. */
#define CTYPE_STATE_UNKNOWN 0U
#define CTYPE_STATE_TABLES 1U
#define CTYPE_STATE_NONE 2U

/*
 * The names of the classes every locale has, in the order of their bits.  A
 * record lists them first, so a record that lists other names is refused.
 */
static const char *const fixed_class_names[ZED_CTYPE_FIXED_COUNT] = {
	"upper", "lower", "alpha", "digit", "space", "cntrl", "punct",
	"graph", "print", "xdigit", "blank"
};

/* Forward declarations. */
static int names_valid(const unsigned char *data, uint32_t size, uint32_t *count);
static int classes_valid(const unsigned char *data, uint32_t size, uint32_t name_count);
static int pairs_valid(const unsigned char *data, uint32_t size);
static int tables_valid(const struct zed_locale_record *record);
static int tables_ready(locale_t locale, struct zed_locale_record **record);
static int pair_find(const unsigned char *data, uint32_t character, uint32_t *mapped);

/*
 * Stores the classes a character of a locale is in.
 *
 * Returns 1 and the classes (0 when the character is in none) when the
 * locale's record has tables, and 0 when it has none.
 */
int
__zed_ctype_mask(locale_t locale, uint32_t character, unsigned *mask)
{
	struct zed_locale_record *record;
	const unsigned char *classes;
	uint32_t size;
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	const unsigned char *entry;
	int ready;

	*mask = 0;

	/* Finds the tables of the locale, checking them the first time. */
	ready = tables_ready(locale, &record);
	if (!ready)
		return 0;

	/* Reads the table of classes: a count, then {first, last, mask}. */
	classes = zed_locale_record_blob(record,
					 KERN_LOCALE_BLOB_CTYPE_CLASSES,
					 &size);
	low = 0;
	high = kern_locale_get32(classes);

	/* Searches the ranges for the one that holds the character. */
	while (low < high) {
		middle = low + (high - low) / 2U;
		entry = classes + 4U + middle * 12U;
		if (character < kern_locale_get32(entry)) {
			high = middle;
		} else if (character > kern_locale_get32(entry + 4U)) {
			low = middle + 1U;
		} else {
			*mask = kern_locale_get32(entry + 8U);
			break;
		}
	}

	/* Succeeded: the locale has tables, and the character is classified. */
	return 1;
}

/*
 * Stores the upper or lower case partner of a character of a locale.
 *
 * Returns 1 when the locale's record has tables, with the partner (the
 * character itself when the mapping has none), and 0 when it has none.
 */
int
__zed_ctype_map(locale_t locale, int upper, uint32_t character,
		uint32_t *mapped)
{
	struct zed_locale_record *record;
	const unsigned char *pairs;
	uint32_t size;
	int ready;
	int found;

	*mapped = character;

	/* Finds the tables of the locale, checking them the first time. */
	ready = tables_ready(locale, &record);
	if (!ready)
		return 0;

	/* Reads the mapping that was asked for: a count, then {from, to}. */
	if (upper) {
		pairs = zed_locale_record_blob(record,
					       KERN_LOCALE_BLOB_CTYPE_TOUPPER,
					       &size);
	} else {
		pairs = zed_locale_record_blob(record,
					       KERN_LOCALE_BLOB_CTYPE_TOLOWER,
					       &size);
	}

	/* A locale that has classes and no mapping leaves characters as they are. */
	if (pairs == NULL)
		return 1;

	/* Looks the character up in the mapping. */
	found = pair_find(pairs, character, mapped);
	if (!found)
		*mapped = character;

	/* Succeeded: the locale has tables, and the partner is stored. */
	return 1;
}

/*
 * Finds the number of the class a locale defines under a name.
 *
 * Returns the bit number (0 to 31) of the class, or -1 when the locale has no
 * tables or no class of that name.
 */
int
__zed_ctype_class(locale_t locale, const char *name)
{
	struct zed_locale_record *record;
	const unsigned char *names;
	const unsigned char *cursor;
	uint32_t size;
	uint32_t count;
	uint32_t index;
	size_t length;
	int ready;

	/* Finds the tables of the locale, checking them the first time. */
	ready = tables_ready(locale, &record);
	if (!ready)
		return -1;

	/* Reads the table of names: a count, then each name and its NUL. */
	names = zed_locale_record_blob(record,
				       KERN_LOCALE_BLOB_CTYPE_CLASS_NAMES,
				       &size);
	count = kern_locale_get32(names);
	cursor = names + 4U;

	/* Compares the name with each name of the table. */
	for (index = 0; index < count; index++) {
		length = strlen((const char *)cursor);
		if (strcmp((const char *)cursor, name) == 0)
			return (int)index;
		cursor += length + 1U;
	}

	/* The locale has no class of that name. */
	return -1;
}

/*
 * Finds the tables of a locale, and checks them the first time.
 *
 * The result of the check is kept in the record, so a record is read through
 * its shape once.  Returns 1 and the record when its tables are well formed,
 * and 0 otherwise (the locale then behaves as the C locale does).
 */
static int
tables_ready(locale_t locale, struct zed_locale_record **record)
{
	unsigned state;
	int valid;

	/* Finds the LC_CTYPE record of the locale. */
	*record = __zed_locale_ctype_record(locale);
	if (*record == NULL)
		return 0;

	/* A record that was checked answers at once. */
	state = zed_locale_record_ctype_state(*record);
	if (state == CTYPE_STATE_TABLES)
		return 1;
	if (state == CTYPE_STATE_NONE)
		return 0;

	/* Checks the shape of the tables and keeps the verdict. */
	valid = tables_valid(*record);
	if (valid) {
		zed_locale_record_set_ctype_state(*record, CTYPE_STATE_TABLES);
		return 1;
	}
	zed_locale_record_set_ctype_state(*record, CTYPE_STATE_NONE);

	/* The tables are absent or malformed, so the fixed rules apply. */
	return 0;
}

/*
 * Checks that a record has well formed tables.
 *
 * The names and the classes must both exist.  The case mappings may be
 * absent, but when one exists its shape must be right.  A single malformed
 * table makes all of them unusable, so the locale is not half read.
 */
static int
tables_valid(const struct zed_locale_record *record)
{
	const unsigned char *names;
	const unsigned char *classes;
	const unsigned char *upper;
	const unsigned char *lower;
	uint32_t names_size;
	uint32_t classes_size;
	uint32_t upper_size;
	uint32_t lower_size;
	uint32_t name_count;
	int valid;

	/* Reads the four tables the record may have. */
	names = zed_locale_record_blob(record,
				       KERN_LOCALE_BLOB_CTYPE_CLASS_NAMES,
				       &names_size);
	classes = zed_locale_record_blob(record,
					 KERN_LOCALE_BLOB_CTYPE_CLASSES,
					 &classes_size);
	upper = zed_locale_record_blob(record,
				       KERN_LOCALE_BLOB_CTYPE_TOUPPER,
				       &upper_size);
	lower = zed_locale_record_blob(record,
				       KERN_LOCALE_BLOB_CTYPE_TOLOWER,
				       &lower_size);

	/* A record without classes has no tables. */
	if (names == NULL || classes == NULL)
		return 0;

	/* Checks the names, then the classes against the number of names. */
	valid = names_valid(names, names_size, &name_count);
	if (!valid)
		return 0;
	valid = classes_valid(classes, classes_size, name_count);
	if (!valid)
		return 0;

	/* Checks the mappings that are present. */
	if (upper != NULL) {
		valid = pairs_valid(upper, upper_size);
		if (!valid)
			return 0;
	}
	if (lower != NULL) {
		valid = pairs_valid(lower, lower_size);
		if (!valid)
			return 0;
	}

	/* Succeeded: every table is well formed. */
	return 1;
}

/*
 * Checks the table of class names: a count of 11 to 32, then that many names,
 * each ended by a NUL, the whole padded with NULs to a multiple of 4.  The
 * first 11 are the fixed names in their order.
 */
static int
names_valid(const unsigned char *data, uint32_t size, uint32_t *count)
{
	uint32_t index;
	uint32_t position;
	uint32_t padded;
	size_t length;

	*count = 0;

	/* The table holds at least its count. */
	if (size < 4U)
		return 0;
	*count = kern_locale_get32(data);
	if (*count < ZED_CTYPE_FIXED_COUNT || *count > ZED_CTYPE_CLASS_MAX)
		return 0;

	/* Walks the names, each of which must end inside the table. */
	position = 4U;
	for (index = 0; index < *count; index++) {
		if (position >= size)
			return 0;
		length = 0;
		while (position + length < size && data[position + length] != 0)
			length++;
		if (position + length >= size)
			return 0;
		if (index < ZED_CTYPE_FIXED_COUNT &&
		    strcmp((const char *)data + position,
			   fixed_class_names[index]) != 0)
			return 0;
		position += (uint32_t)length + 1U;
	}

	/* The table ends where the names do, padded to a whole word. */
	padded = (position + 3U) & ~3U;
	if (padded != size)
		return 0;
	while (position < size) {
		if (data[position] != 0)
			return 0;
		position++;
	}

	/* Succeeded: the names are well formed. */
	return 1;
}

/*
 * Checks the table of classes: a count, then that many {first, last, mask}
 * ranges, ascending and not overlapping, whose masks use only the bits of
 * classes that have a name.
 */
static int
classes_valid(const unsigned char *data, uint32_t size, uint32_t name_count)
{
	uint32_t count;
	uint32_t index;
	uint32_t previous_last;
	uint32_t first;
	uint32_t last;
	uint32_t mask;
	uint32_t allowed;
	const unsigned char *entry;

	/* The table holds at least its count, and exactly the entries it counts. */
	if (size < 4U)
		return 0;
	count = kern_locale_get32(data);
	if (count > (size - 4U) / 12U)
		return 0;
	if (size != 4U + count * 12U)
		return 0;

	/* The bits that a named class may use. */
	allowed = 0xffffffffU;
	if (name_count < 32U)
		allowed = (1U << name_count) - 1U;

	/* Checks each range against the one before it. */
	previous_last = 0;
	for (index = 0; index < count; index++) {
		entry = data + 4U + index * 12U;
		first = kern_locale_get32(entry);
		last = kern_locale_get32(entry + 4U);
		mask = kern_locale_get32(entry + 8U);
		if (first > last)
			return 0;
		if (index > 0 && first <= previous_last)
			return 0;
		if ((mask & ~allowed) != 0)
			return 0;
		previous_last = last;
	}

	/* Succeeded: the classes are well formed. */
	return 1;
}

/*
 * Checks a case mapping: a count, then that many {from, to} pairs in
 * ascending order of from, with no from twice.
 */
static int
pairs_valid(const unsigned char *data, uint32_t size)
{
	uint32_t count;
	uint32_t index;
	uint32_t previous;
	uint32_t from;

	/* The table holds at least its count, and exactly the pairs it counts. */
	if (size < 4U)
		return 0;
	count = kern_locale_get32(data);
	if (count > (size - 4U) / 8U)
		return 0;
	if (size != 4U + count * 8U)
		return 0;

	/* Checks that the characters ascend. */
	previous = 0;
	for (index = 0; index < count; index++) {
		from = kern_locale_get32(data + 4U + index * 8U);
		if (index > 0 && from <= previous)
			return 0;
		previous = from;
	}

	/* Succeeded: the mapping is well formed. */
	return 1;
}

/*
 * Looks a character up in a case mapping.
 *
 * Returns 1 and its partner when the mapping has the character, else 0.
 */
static int
pair_find(const unsigned char *data, uint32_t character, uint32_t *mapped)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t from;
	const unsigned char *entry;

	low = 0;
	high = kern_locale_get32(data);

	/* Searches the pairs for the character. */
	while (low < high) {
		middle = low + (high - low) / 2U;
		entry = data + 4U + middle * 8U;
		from = kern_locale_get32(entry);
		if (character < from) {
			high = middle;
		} else if (character > from) {
			low = middle + 1U;
		} else {
			*mapped = kern_locale_get32(entry + 4U);
			return 1;
		}
	}

	/* The mapping has no pair for the character. */
	return 0;
}
