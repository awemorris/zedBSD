/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Character classification and case mapping of single bytes.
 *
 * The locale in use may carry class and case tables (locale-ctype.c).  Until
 * a locale with tables is loaded, and in a locale without them, the fixed
 * rules of the C locale below answer.
 */

#include "src/libc/locale-ctype.h"
#include <ctype.h>

/* Forward declarations. */
static int fixed_isdigit(int c);
static int fixed_islower(int c);
static int fixed_isupper(int c);
static int fixed_isalpha(int c);
static int fixed_isalnum(int c);
static int fixed_isblank(int c);
static int fixed_iscntrl(int c);
static int fixed_isgraph(int c);
static int fixed_isprint(int c);
static int fixed_isspace(int c);
static int fixed_isxdigit(int c);
static int fixed_ispunct(int c);
static int fixed_tolower(int c);
static int fixed_toupper(int c);

/*
 * Tells whether a byte is in a set of classes of a locale.
 *
 * A locale with tables decides alone: only the values 0 to 127 can be in a
 * class, because one byte above them is not a character of its own in
 * US-ASCII or in UTF-8.  Any other locale answers from the fixed rules.
 */
int
__zed_byte_class(locale_t locale, int character, unsigned classes)
{
	unsigned mask;
	int has_tables;
	uint32_t value;

	/* Only the values 0 to 127 can be looked up. */
	value = 0;
	if (character >= 0 && character <= 0x7f)
		value = (uint32_t)character;

	/* Asks the tables of the locale, if it has any. */
	has_tables = 0;
	if (__zed_ctype_tables_loaded())
		has_tables = __zed_ctype_mask(locale, value, &mask);
	if (has_tables) {
		/* A value outside 0 to 127 is in no class. */
		if (character < 0 || character > 0x7f)
			return 0;
		if ((mask & classes) != 0)
			return 1;
		return 0;
	}

	/* Answers from the fixed rules, for each class that was asked for. */
	if ((classes & ZED_CTYPE_UPPER) != 0 && fixed_isupper(character))
		return 1;
	if ((classes & ZED_CTYPE_LOWER) != 0 && fixed_islower(character))
		return 1;
	if ((classes & ZED_CTYPE_ALPHA) != 0 && fixed_isalpha(character))
		return 1;
	if ((classes & ZED_CTYPE_DIGIT) != 0 && fixed_isdigit(character))
		return 1;
	if ((classes & ZED_CTYPE_SPACE) != 0 && fixed_isspace(character))
		return 1;
	if ((classes & ZED_CTYPE_CNTRL) != 0 && fixed_iscntrl(character))
		return 1;
	if ((classes & ZED_CTYPE_PUNCT) != 0 && fixed_ispunct(character))
		return 1;
	if ((classes & ZED_CTYPE_GRAPH) != 0 && fixed_isgraph(character))
		return 1;
	if ((classes & ZED_CTYPE_PRINT) != 0 && fixed_isprint(character))
		return 1;
	if ((classes & ZED_CTYPE_XDIGIT) != 0 && fixed_isxdigit(character))
		return 1;
	if ((classes & ZED_CTYPE_BLANK) != 0 && fixed_isblank(character))
		return 1;

	/* The byte is in none of the classes. */
	return 0;
}

/*
 * Maps a byte to its upper or lower case partner in a locale.
 *
 * A locale with tables maps only the values 0 to 127, and only to another
 * value of that range, because the partner of a byte is a byte.
 */
int
__zed_byte_map(locale_t locale, int character, int upper)
{
	uint32_t mapped;
	uint32_t value;
	int has_tables;

	/* Only the values 0 to 127 can be looked up. */
	value = 0;
	if (character >= 0 && character <= 0x7f)
		value = (uint32_t)character;

	/* Asks the tables of the locale, if it has any. */
	has_tables = 0;
	if (__zed_ctype_tables_loaded())
		has_tables = __zed_ctype_map(locale, upper, value, &mapped);
	if (has_tables) {
		/* A value outside 0 to 127 has no partner. */
		if (character < 0 || character > 0x7f)
			return character;

		/* A partner that is not a byte is not a partner of a byte. */
		if (mapped > 0x7fU)
			return character;
		return (int)mapped;
	}

	/* Answers from the fixed rules. */
	if (upper)
		return fixed_toupper(character);

	/* Succeeded: the lower case partner by the fixed rules. */
	return fixed_tolower(character);
}

int isascii(int c) { return (unsigned int)c <= 0x7fU; }

int
isdigit(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_DIGIT);
	return fixed_isdigit(c);
}

int
islower(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_LOWER);
	return fixed_islower(c);
}

int
isupper(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_UPPER);
	return fixed_isupper(c);
}

int
isalpha(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_ALPHA);
	return fixed_isalpha(c);
}

int
isalnum(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c,
					ZED_CTYPE_ALPHA | ZED_CTYPE_DIGIT);
	return fixed_isalnum(c);
}

int
isblank(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_BLANK);
	return fixed_isblank(c);
}

int
iscntrl(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_CNTRL);
	return fixed_iscntrl(c);
}

int
isgraph(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_GRAPH);
	return fixed_isgraph(c);
}

int
isprint(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_PRINT);
	return fixed_isprint(c);
}

int
isspace(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_SPACE);
	return fixed_isspace(c);
}

int
isxdigit(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_XDIGIT);
	return fixed_isxdigit(c);
}

int
ispunct(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_class(NULL, c, ZED_CTYPE_PUNCT);
	return fixed_ispunct(c);
}

int
tolower(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_map(NULL, c, 0);
	return fixed_tolower(c);
}

int
toupper(int c)
{
	/* Answers from the tables of the locale once one has been loaded. */
	if (__zed_ctype_tables_loaded())
		return __zed_byte_map(NULL, c, 1);
	return fixed_toupper(c);
}

int _tolower(int c) { return c - 'A' + 'a'; }
int _toupper(int c) { return c - 'a' + 'A'; }
int toascii(int c) { return c & 0x7f; }

/* The rules of the C locale. */
static int fixed_isdigit(int c) { return c >= '0' && c <= '9'; }
static int fixed_islower(int c) { return c >= 'a' && c <= 'z'; }
static int fixed_isupper(int c) { return c >= 'A' && c <= 'Z'; }
static int fixed_isalpha(int c) { return fixed_islower(c) || fixed_isupper(c); }
static int fixed_isalnum(int c) { return fixed_isalpha(c) || fixed_isdigit(c); }
static int fixed_isblank(int c) { return c == ' ' || c == '\t'; }
static int fixed_iscntrl(int c) { return (c >= 0 && c < 0x20) || c == 0x7f; }
static int fixed_isgraph(int c) { return c >= 0x21 && c <= 0x7e; }
static int fixed_isprint(int c) { return c >= 0x20 && c <= 0x7e; }
static int fixed_isspace(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static int fixed_isxdigit(int c) { return fixed_isdigit(c) || (c >= 'a' && c <= 'f') ||
	(c >= 'A' && c <= 'F'); }
static int fixed_ispunct(int c) { return fixed_isgraph(c) && !fixed_isalnum(c); }
static int fixed_tolower(int c) { return fixed_isupper(c) ? c + ('a' - 'A') : c; }
static int fixed_toupper(int c) { return fixed_islower(c) ? c - ('a' - 'A') : c; }
