/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Wide-character utility and stream support
 */

#include "src/libc/stdio-internal.h"
#include "src/libc/columns.h"
#include "userland/desktop/terminal/width.h"
#include "userland/desktop/terminal/ambiguous.h"
#include "src/libc/locale-collate.h"
#include "src/libc/letters.h"
#include "src/libc/locale-ctype.h"
#include <errno.h>
#include <locale.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

extern char *getenv(const char *) __attribute__((weak));

size_t
wcslen(const wchar_t *string)
{
	const wchar_t *end = string;
	while (*end != 0)
		end++;
	return (size_t)(end - string);
}

int
wcscmp(const wchar_t *left, const wchar_t *right)
{
	while (*left != 0 && *left == *right) {
		left++;
		right++;
	}
	return *left < *right ? -1 : *left > *right;
}

int
wcsncmp(const wchar_t *left, const wchar_t *right, size_t count)
{
	while (count != 0 && *left != 0 && *left == *right) {
		left++;
		right++;
		count--;
	}
	return count == 0 ? 0 : *left < *right ? -1 : *left > *right;
}

wchar_t *
wcscpy(wchar_t *destination, const wchar_t *source)
{
	wchar_t *result = destination;
	while ((*destination++ = *source++) != 0)
		;
	return result;
}

wchar_t *
wcsncpy(wchar_t *destination, const wchar_t *source, size_t count)
{
	wchar_t *result = destination;
	while (count != 0 && *source != 0) {
		*destination++ = *source++;
		count--;
	}
	while (count-- != 0)
		*destination++ = 0;
	return result;
}

wchar_t *
wcschr(const wchar_t *string, wchar_t character)
{
	for (;;) {
		if (*string == character)
			return (wchar_t *)string;
		if (*string++ == 0)
			return NULL;
	}
}

wchar_t *
wcsrchr(const wchar_t *string, wchar_t character)
{
	const wchar_t *last = NULL;
	for (;;) {
		if (*string == character)
			last = string;
		if (*string++ == 0)
			return (wchar_t *)last;
	}
}

wchar_t *wmemcpy(wchar_t *d, const wchar_t *s, size_t n)
{ return memcpy(d, s, n * sizeof(*d)); }
wchar_t *wmemmove(wchar_t *d, const wchar_t *s, size_t n)
{ return memmove(d, s, n * sizeof(*d)); }

wchar_t *
wmemset(wchar_t *destination, wchar_t character, size_t count)
{
	wchar_t *result = destination;
	while (count-- != 0)
		*destination++ = character;
	return result;
}

int
wmemcmp(const wchar_t *left, const wchar_t *right, size_t count)
{
	while (count-- != 0) {
		if (*left != *right)
			return *left < *right ? -1 : 1;
		left++;
		right++;
	}
	return 0;
}

int
wcscoll(const wchar_t *left, const wchar_t *right)
{
	int result;

	/* Orders by the collation tables of the locale in use, when it has them. */
	if (__zed_collate_wcscoll(NULL, left, right, &result))
		return result;

	/* The C locale orders by value. */
	return wcscmp(left, right);
}

size_t
wcsxfrm(wchar_t *destination, const wchar_t *source, size_t count)
{
	size_t length;
	size_t copied;

	/* Transforms by the collation tables of the locale in use, when it has them. */
	if (__zed_collate_wcsxfrm(NULL, destination, source, count, &length))
		return length;

	/* The C locale copies the string. */
	length = wcslen(source);
	if (destination != NULL && count != 0) {
		copied = length < count - 1U ? length : count - 1U;
		wmemcpy(destination, source, copied);
		destination[copied] = 0;
	}
	return length;
}

static int
unicode_scalar(wint_t value)
{
	return value <= 0x10ffffU &&
	    !(value >= 0xd800U && value <= 0xdfffU);
}

/* The marks iswalpha leaves out; the widths are decided by columns.h. */
static int
combining(wint_t value)
{
	return (value >= 0x0300U && value <= 0x036fU) ||
	    (value >= 0x1ab0U && value <= 0x1affU) ||
	    (value >= 0x1dc0U && value <= 0x1dffU) ||
	    (value >= 0x20d0U && value <= 0x20ffU) ||
	    (value >= 0xfe00U && value <= 0xfe0fU) ||
	    (value >= 0xfe20U && value <= 0xfe2fU);
}

/*
 * Tells whether a character is a no-break space: it is printed as a space, but
 * it joins the words on its two sides, so it is in no class of white space.
 */
static int
no_break_space(wint_t value)
{
	/* The no-break space, the figure space and the narrow no-break space. */
	if (value == 0xa0U || value == 0x2007U || value == 0x202fU)
		return 1;

	/* Any other space may part words. */
	return 0;
}

/* Tells whether one of the sorted ranges of a table of columns.h holds a value. */
static int
column_listed(const struct columns_range *table, size_t count, wint_t value)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Nothing below the first range is listed, ASCII included. */
	if (value < table[0].first)
		return 0;

	/* Halves the ranges still in question until one holds the value or none is left. */
	low = 0U;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (value < table[middle].first)
			high = middle;
		else if (value > table[middle].last)
			low = middle + 1U;
		else
			return 1;
	}

	/* No range holds the value. */
	return 0;
}

static int
ambiguous(wint_t value)
{
	size_t low;
	size_t high;
	size_t middle;

	if (value < 0x00a1U)
		return 0;

	low = 0U;
	high = AMBIGUOUS_RANGES;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (value < ambiguous_ranges[middle].first)
			high = middle;
		else if (value > ambiguous_ranges[middle].last)
			low = middle + 1U;
		else
			return 1;
	}
	return 0;
}

/*
 * Tell whether a value is one of the high single bytes of the POSIX locale.
 *
 * POSIX.1-2024 XBD 7.3.1: in the POSIX locale the values 0x80 to 0xff are
 * characters (XBD 6.2) but belong to no character class and have no upper
 * or lower case partner.  A UTF-8 locale (MB_CUR_MAX > 1) is not affected.
 */
static int
posix_high_byte(wint_t c)
{
	/* Only the single-byte locale has these characters. */
	if (MB_CUR_MAX != 1)
		return 0;

	/* The values above ASCII are the high single bytes. */
	return c > 0x7fU;
}

int
wcwidth(wchar_t character)
{
	wint_t value = (wint_t)character;
	const char *ambiguous_env;
	int high_byte;
	int listed;

	/* The null character takes no column. */
	if (value == 0)
		return 0;

	/* A high byte of the POSIX locale is not a printable character. */
	high_byte = posix_high_byte(value);
	if (high_byte)
		return -1;

	/* Controls, the line and paragraph separators and values that are not Unicode scalars do not print. */
	if (!unicode_scalar(value) || value < 0x20U ||
	    (value >= 0x7fU && value < 0xa0U) ||
	    value == 0x2028U || value == 0x2029U)
		return -1;

	/* Combining marks and the other characters of no column (columns.h). */
	listed = column_listed(columns_zero, COLUMNS_ZERO_RANGES, value);
	if (listed)
		return 0;

	/* East Asian wide and fullwidth characters take two (columns.h). */
	listed = column_listed(columns_wide, COLUMNS_WIDE_RANGES, value);
	if (listed)
		return 2;

	/* The Ambiguous characters take two when the environment asks for it. */
	listed = ambiguous(value);
	if (listed && getenv != NULL) {
		ambiguous_env = getenv("ZEDBSD_AMBIGUOUS_WIDE");
		if (ambiguous_env != NULL && ambiguous_env[0] == '1' &&
		    ambiguous_env[1] == '\0')
			return 2;
	}

	/* Every other printing character takes one column. */
	return 1;
}

int
wcswidth(const wchar_t *string, size_t count)
{
	int total = 0;
	while (count-- != 0 && *string != 0) {
		int width = wcwidth(*string++);
		if (width < 0)
			return -1;
		total += width;
	}
	return total;
}

/*
 * Finds the partner of a letter above ASCII in a table of letters.h.
 *
 * Returns the character itself when the table does not have it.
 */
static wint_t
letter_partner(const struct letters_run *table, size_t count, wint_t c)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Halves the runs still in question until one holds the character or none is left. */
	low = 0U;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (c < table[middle].first) {
			high = middle;
		} else if (c > table[middle].last) {
			low = middle + 1U;
		} else {
			/* A run of every second character leaves out those between. */
			if ((c - table[middle].first) % table[middle].step != 0U)
				return c;

			/* Succeeded: the partner. */
			return (wint_t)((int32_t)c + table[middle].delta);
		}
	}

	/* No run has the character. */
	return c;
}

/*
 * The class tests below answer 0 for the high single bytes of the POSIX
 * locale (see posix_high_byte); otherwise the answer is the Unicode one.
 */
static int
fixed_iswcntrl(wint_t c)
{
	int high_byte;

	/* The high single bytes of the POSIX locale are in no class. */
	high_byte = posix_high_byte(c);
	if (high_byte)
		return 0;

	/*
	 * A control is below the space, or in the DEL to C1 range; the line and
	 * paragraph separators, which end a line and do not print, count too.
	 */
	return c < 0x20U || (c >= 0x7fU && c < 0xa0U) ||
	    c == 0x2028U || c == 0x2029U;
}

static int
fixed_iswspace(wint_t c)
{
	int high_byte;

	/* The high single bytes of the POSIX locale are in no class. */
	high_byte = posix_high_byte(c);
	if (high_byte)
		return 0;

	/*
	 * White space is the ASCII spaces, and in a UTF-8 locale the characters
	 * of Unicode's White_Space property that part words.  U+0085, the next
	 * line control, ends a line as the newline does.
	 */
	return c == ' ' || (c >= '\t' && c <= '\r') ||
	    (MB_CUR_MAX > 1 && !no_break_space(c) &&
	    (c == 0x85U || c == 0x1680U || (c >= 0x2000U && c <= 0x200aU) ||
	    c == 0x2028U || c == 0x2029U || c == 0x205fU || c == 0x3000U));
}

static int
fixed_iswdigit(wint_t c)
{
	int high_byte;

	/* The high single bytes of the POSIX locale are in no class. */
	high_byte = posix_high_byte(c);
	if (high_byte)
		return 0;

	/* A digit is an ASCII decimal digit. */
	return c >= '0' && c <= '9';
}

static int
fixed_iswupper(wint_t c)
{
	wint_t partner;

	/* The upper case letters of ASCII, and nothing else in the POSIX locale. */
	if (c >= 'A' && c <= 'Z')
		return 1;
	if (c < 0x80U || MB_CUR_MAX == 1)
		return 0;

	/* An upper case letter is one that has a lower case partner. */
	partner = letter_partner(letters_to_lower, LETTERS_TO_LOWER_RUNS, c);
	if (partner != c)
		return 1;

	/* No upper case letter. */
	return 0;
}

static int
fixed_iswlower(wint_t c)
{
	wint_t partner;

	/* The lower case letters of ASCII, and nothing else in the POSIX locale. */
	if (c >= 'a' && c <= 'z')
		return 1;
	if (c < 0x80U || MB_CUR_MAX == 1)
		return 0;

	/* The sharp s is lower case, though its upper case is two letters. */
	if (c == 0xdfU)
		return 1;

	/* Any other lower case letter is one that has an upper case partner. */
	partner = letter_partner(letters_to_upper, LETTERS_TO_UPPER_RUNS, c);
	if (partner != c)
		return 1;

	/* No lower case letter. */
	return 0;
}

static int
fixed_iswalpha(wint_t c)
{
	int matches;

	/* A letter with a case; ASCII and the POSIX locale have no other. */
	matches = fixed_iswupper(c);
	if (matches)
		return 1;
	matches = fixed_iswlower(c);
	if (matches)
		return 1;
	if (c < 0xa0U || MB_CUR_MAX == 1 || !unicode_scalar(c))
		return 0;

	/* Spaces, line separators, marks and the soft hyphen are no letters. */
	matches = fixed_iswspace(c);
	if (matches)
		return 0;
	if (no_break_space(c) || combining(c) || c == 0xadU)
		return 0;

	/* Neither are punctuation, symbols and numbers. */
	matches = column_listed(letters_not, LETTERS_NOT_RANGES, c);
	if (matches)
		return 0;

	/* Any other character is a letter, a kana or a kanji among them. */
	return 1;
}

static int
fixed_iswalnum(wint_t c)
{
	int high_byte;

	/* The high single bytes of the POSIX locale are in no class. */
	high_byte = posix_high_byte(c);
	if (high_byte)
		return 0;

	/* An alphanumeric is a letter or a digit. */
	return fixed_iswalpha(c) || fixed_iswdigit(c);
}

static int
fixed_iswblank(wint_t c)
{
	int high_byte;

	/* The high single bytes of the POSIX locale are in no class. */
	high_byte = posix_high_byte(c);
	if (high_byte)
		return 0;

	/* A blank is white space that does not end a line. */
	return fixed_iswspace(c) && !(c >= '\n' && c <= '\r') &&
	    c != 0x85U && c != 0x2028U && c != 0x2029U;
}

static int
fixed_iswprint(wint_t c)
{
	int high_byte;

	/* The high single bytes of the POSIX locale are in no class. */
	high_byte = posix_high_byte(c);
	if (high_byte)
		return 0;

	/* A printing character is a scalar value that is not a control. */
	return unicode_scalar(c) && !fixed_iswcntrl(c);
}

static int
fixed_iswgraph(wint_t c)
{
	int high_byte;

	/* The high single bytes of the POSIX locale are in no class. */
	high_byte = posix_high_byte(c);
	if (high_byte)
		return 0;

	/* A graphic character prints and is not white space. */
	return fixed_iswprint(c) && !fixed_iswspace(c);
}

static int
fixed_iswxdigit(wint_t c)
{
	int high_byte;

	/* The high single bytes of the POSIX locale are in no class. */
	high_byte = posix_high_byte(c);
	if (high_byte)
		return 0;

	/* A hexadecimal digit is a digit or a letter from a to f. */
	return fixed_iswdigit(c) || (c >= 'a' && c <= 'f') ||
	    (c >= 'A' && c <= 'F');
}

static int
fixed_iswpunct(wint_t c)
{
	int high_byte;

	/* The high single bytes of the POSIX locale are in no class. */
	high_byte = posix_high_byte(c);
	if (high_byte)
		return 0;

	/* Punctuation is a graphic character that is not alphanumeric. */
	return fixed_iswgraph(c) && !fixed_iswalnum(c);
}

static wint_t
fixed_towlower(wint_t c)
{
	wint_t partner;

	/* ASCII upper case letters. */
	if (c >= 'A' && c <= 'Z')
		return c + 32U;

	/* The rest of ASCII, and the POSIX locale's high single bytes, have no partner. */
	if (c < 0x80U || MB_CUR_MAX == 1)
		return c;

	/* The letters of a UTF-8 locale. */
	partner = letter_partner(letters_to_lower, LETTERS_TO_LOWER_RUNS, c);

	/* Succeeded: the partner, or the character when it has none. */
	return partner;
}

static wint_t
fixed_towupper(wint_t c)
{
	wint_t partner;

	/* ASCII lower case letters. */
	if (c >= 'a' && c <= 'z')
		return c - 32U;

	/* The rest of ASCII, and the POSIX locale's high single bytes, have no partner. */
	if (c < 0x80U || MB_CUR_MAX == 1)
		return c;

	/* The letters of a UTF-8 locale. */
	partner = letter_partner(letters_to_upper, LETTERS_TO_UPPER_RUNS, c);

	/* Succeeded: the partner, or the character when it has none. */
	return partner;
}

/*
 * The values wctype returns for the fixed class names.  Each is the number of
 * the class (the bit of ZED_CTYPE_*) plus one, so 0 stays the invalid value; a
 * class a locale defines takes the value after the last fixed one.  alnum is
 * the union of alpha and digit, not a class of a locale, so it lies above the
 * values a locale can use.
 */
enum {
	WC_UPPER = 1, WC_LOWER, WC_ALPHA, WC_DIGIT, WC_SPACE, WC_CNTRL,
	WC_PUNCT, WC_GRAPH, WC_PRINT, WC_XDIGIT, WC_BLANK,
	WC_FIRST_LOCALE = 12, WC_LAST_LOCALE = 32, WC_ALNUM = 33
};

/*
 * Tells whether a wide character is in a set of classes of a locale.
 *
 * A locale with tables decides alone.  Any other locale answers from the fixed
 * rules above, which follow the locale in use.
 */
int
__zed_wide_class(locale_t locale, wint_t c, unsigned classes)
{
	unsigned mask;
	int has_tables;

	/* Asks the tables of the locale, if it has any. */
	has_tables = 0;
	if (__zed_ctype_tables_loaded())
		has_tables = __zed_ctype_mask(locale, c, &mask);
	if (has_tables) {
		if ((mask & classes) != 0)
			return 1;
		return 0;
	}

	/* Answers from the fixed rules, for each class that was asked for. */
	if ((classes & ZED_CTYPE_UPPER) != 0 && fixed_iswupper(c))
		return 1;
	if ((classes & ZED_CTYPE_LOWER) != 0 && fixed_iswlower(c))
		return 1;
	if ((classes & ZED_CTYPE_ALPHA) != 0 && fixed_iswalpha(c))
		return 1;
	if ((classes & ZED_CTYPE_DIGIT) != 0 && fixed_iswdigit(c))
		return 1;
	if ((classes & ZED_CTYPE_SPACE) != 0 && fixed_iswspace(c))
		return 1;
	if ((classes & ZED_CTYPE_CNTRL) != 0 && fixed_iswcntrl(c))
		return 1;
	if ((classes & ZED_CTYPE_PUNCT) != 0 && fixed_iswpunct(c))
		return 1;
	if ((classes & ZED_CTYPE_GRAPH) != 0 && fixed_iswgraph(c))
		return 1;
	if ((classes & ZED_CTYPE_PRINT) != 0 && fixed_iswprint(c))
		return 1;
	if ((classes & ZED_CTYPE_XDIGIT) != 0 && fixed_iswxdigit(c))
		return 1;
	if ((classes & ZED_CTYPE_BLANK) != 0 && fixed_iswblank(c))
		return 1;

	/* The character is in none of the classes. */
	return 0;
}

/*
 * Maps a wide character to its upper or lower case partner in a locale.
 *
 * A locale with tables maps by its tables alone, leaving a character that is
 * not in them as it is.  Any other locale maps by the fixed rules above.
 */
wint_t
__zed_wide_map(locale_t locale, wint_t c, int upper)
{
	uint32_t mapped;
	int has_tables;

	/* Asks the tables of the locale, if it has any. */
	has_tables = 0;
	if (__zed_ctype_tables_loaded())
		has_tables = __zed_ctype_map(locale, upper, c, &mapped);
	if (has_tables)
		return (wint_t)mapped;

	/* Answers from the fixed rules. */
	if (upper)
		return fixed_towupper(c);

	/* Succeeded: the lower case partner by the fixed rules. */
	return fixed_towlower(c);
}

/*
 * Finds the value of a class name in a locale.
 *
 * The fixed names have the same value in every locale; a name that a locale
 * defines with charclass has the value after the fixed ones.  Returns 0 for a
 * name that is not a class.
 */
wctype_t
__zed_wide_wctype(locale_t locale, const char *name)
{
	static const struct {
		const char *name;
		wctype_t value;
	} fixed[] = {
		{"upper", WC_UPPER}, {"lower", WC_LOWER},
		{"alpha", WC_ALPHA}, {"digit", WC_DIGIT},
		{"space", WC_SPACE}, {"cntrl", WC_CNTRL},
		{"punct", WC_PUNCT}, {"graph", WC_GRAPH},
		{"print", WC_PRINT}, {"xdigit", WC_XDIGIT},
		{"blank", WC_BLANK}, {"alnum", WC_ALNUM}
	};
	unsigned i;
	int bit;

	/* A null name is no class. */
	if (name == NULL)
		return 0;

	/* Looks for a fixed name. */
	for (i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++) {
		if (strcmp(name, fixed[i].name) == 0)
			return fixed[i].value;
	}

	/* Looks for a class the locale defines. */
	bit = -1;
	if (__zed_ctype_tables_loaded())
		bit = __zed_ctype_class(locale, name);
	if (bit >= (int)ZED_CTYPE_FIXED_COUNT)
		return (wctype_t)(bit + 1);

	/* The locale has no class of that name. */
	return 0;
}

/*
 * Tells whether a wide character is in the class a value of wctype names.
 *
 * Returns 0 for a value that no class has.
 */
int
__zed_wide_iswctype(locale_t locale, wint_t c, wctype_t type)
{
	unsigned mask;
	int has_tables;

	/* A fixed class is answered like its own test. */
	if (type >= WC_UPPER && type <= WC_BLANK)
		return __zed_wide_class(locale, c, 1U << (type - 1U));
	if (type == WC_ALNUM)
		return __zed_wide_class(locale, c,
					ZED_CTYPE_ALPHA | ZED_CTYPE_DIGIT);

	/* Any other value must be a class the locale defines. */
	if (type < WC_FIRST_LOCALE || type > WC_LAST_LOCALE)
		return 0;
	has_tables = 0;
	if (__zed_ctype_tables_loaded())
		has_tables = __zed_ctype_mask(locale, c, &mask);
	if (!has_tables)
		return 0;
	if ((mask & (1U << (type - 1U))) != 0)
		return 1;

	/* The character is not in the class. */
	return 0;
}

int
iswcntrl(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_CNTRL);
}

int
iswspace(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_SPACE);
}

int
iswdigit(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_DIGIT);
}

int
iswupper(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_UPPER);
}

int
iswlower(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_LOWER);
}

int
iswalpha(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_ALPHA);
}

int
iswalnum(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_ALPHA | ZED_CTYPE_DIGIT);
}

int
iswblank(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_BLANK);
}

int
iswprint(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_PRINT);
}

int
iswgraph(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_GRAPH);
}

int
iswxdigit(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_XDIGIT);
}

int
iswpunct(wint_t c)
{
	return __zed_wide_class(NULL, c, ZED_CTYPE_PUNCT);
}

wint_t
towlower(wint_t c)
{
	return __zed_wide_map(NULL, c, 0);
}

wint_t
towupper(wint_t c)
{
	return __zed_wide_map(NULL, c, 1);
}

wctype_t
wctype(const char *name)
{
	return __zed_wide_wctype(NULL, name);
}

int
iswctype(wint_t c, wctype_t type)
{
	return __zed_wide_iswctype(NULL, c, type);
}

wctrans_t
wctrans(const char *name)
{
	if (name != NULL && !strcmp(name, "tolower"))
		return 1;
	if (name != NULL && !strcmp(name, "toupper"))
		return 2;
	return 0;
}

wint_t
towctrans(wint_t c, wctrans_t transform)
{
	return transform == 1 ? towlower(c) :
	    transform == 2 ? towupper(c) : c;
}

int
fwide(FILE *stream, int mode)
{
	int result;
	if (stream == NULL)
		return 0;
	flockfile(stream);
	if (stream->orientation == 0 && mode != 0)
		stream->orientation = mode > 0 ? 1 : -1;
	result = stream->orientation;
	funlockfile(stream);
	return result;
}

wint_t
fputwc(wchar_t character, FILE *stream)
{
	char bytes[4];
	size_t count;
	if (stream == NULL || fwide(stream, 1) < 0)
		return WEOF;
	count = wcrtomb(bytes, character, NULL);
	if (count == (size_t)-1 || fwrite(bytes, 1, count, stream) != count)
		return WEOF;
	return (wint_t)character;
}

wint_t putwc(wchar_t c, FILE *s) { return fputwc(c, s); }
wint_t putwchar(wchar_t c) { return fputwc(c, stdout); }

/* Reads one wide character while the stream lock is held. */
static wint_t
fgetwc_locked(
	FILE *stream)
{
	mbstate_t state;
	wchar_t result;
	int initial;
	int ended;
	char byte;
	int value;
	size_t status;

	memset(&state, 0, sizeof(state));

	/* Reads bytes until a wide character completes, fails, or ends. */
	for (;;) {
		value = fgetc(stream);
		if (value == EOF) {
			/*
			 * An input that ends inside a character is a bad sequence, which
			 * is an error of the stream.  A read that failed keeps the error
			 * it gave.
			 */
			initial = mbsinit(&state);
			ended = feof(stream);
			if (initial == 0 && ended != 0) {
				stream->error = 1;
				errno = EILSEQ;
			}

			return WEOF;
		}
		byte = (char)value;

		/* A byte that belongs to no character is an error of the stream too. */
		status = mbrtowc(&result, &byte, 1, &state);
		if (status == (size_t)-1) {
			stream->error = 1;
			return WEOF;
		}
		if (status != (size_t)-2)
			return (wint_t)result;
	}
}

/*
 * Implements the fgetwc operation.
 *
 * Reads bytes under one stream lock so a concurrent reader cannot turn a
 * failed read into a truncated sequence at end of file.
 */
wint_t
fgetwc(
	FILE *stream)
{
	int cancel_state;
	int saved_errno;
	wint_t result;

	/* Refuses a missing or byte-oriented stream. */
	if (stream == NULL || fwide(stream, 1) < 0)
		return WEOF;

	/* Holds the stream lock across the byte reads and the feof check. */
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel_state);
	flockfile(stream);

	result = fgetwc_locked(stream);
	saved_errno = errno;

	funlockfile(stream);
	(void)pthread_setcancelstate(cancel_state, NULL);
	errno = saved_errno;

	/* Returns the wide character or WEOF. */
	return result;
}

wint_t getwc(FILE *stream) { return fgetwc(stream); }
wint_t getwchar(void) { return fgetwc(stdin); }
