/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: universal character names.
 *
 * Clauses: 6.4.3.
 *
 * Every non-ASCII character below is written as a universal character
 * name, so the source file is plain ASCII.  A name \uXXXX designates the
 * character whose short identifier is XXXX, and \UXXXXXXXX the one of the
 * eight digits; the hexadecimal digits are the same in either case.  The
 * name may be part of an identifier, where the characters allowed are those
 * of Annex D, and of a character constant or a string literal.
 *
 * Values referenced: the character U+00E9 (e with an acute accent) is in
 * the range 00D8-00F6 of Annex D, so it may start or continue an
 * identifier.  This implementation uses UTF-8 as the execution character
 * set and the code points of ISO 10646 as the values of wide characters, so
 * U+00E9 is the two bytes C3 A9 in a string and 0xE9 as a wide character,
 * and U+1F600 is the four bytes F0 9F 98 80 and 0x1F600; the checks of that
 * kind say so.  The names of U+0024, U+0040 and U+0060 are allowed although
 * they designate characters of the basic character set.
 */

#include <stddef.h>

#include "c99check.h"

/* A macro whose name starts with a universal character name. */
#define \u00e9clair 5

/* The token pasting operator applied to an identifier and a universal character name. */
#define JOIN(left, right) left ## right

/* A structure with a member whose name holds a universal character name. */
struct named {
	int caf\u00e9;
};

/* An object whose name holds a universal character name, with static storage duration. */
static int d\u00e9j\u00e0 = 12;

/* Checks the identifiers that hold universal character names. */
static void check_identifiers(void);

/* Checks the universal character names in string literals, in the execution character set. */
static void check_strings(void);

/* Checks the universal character names in wide characters and wide strings. */
static void check_wide(void);

/* Returns the value of a function whose name holds a universal character name. */
static int r\u00e9sum\u00e9(int value);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_identifiers();
	check_strings();
	check_wide();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-4-3-ucn");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the identifiers that hold universal character names. */
static void
check_identifiers(void)
{
	int caf\u00e9;
	int caf\u00e8;
	int \u00e9t\u00e9;
	int JOIN(caf, \u00e9_joined);
	struct named record;

	/* 6.4.2.1 and 6.4.3: a universal character name allowed by Annex D may be inside an identifier. */
	caf\u00e9 = 3;
	C99_CHECK(caf\u00e9 == 3);

	/* 6.4.3p2: the hexadecimal digits of the name may be written in either case. */
	C99_CHECK(caf\u00E9 == 3);

	/* 6.4.3p2: the name of eight digits designates the same character as the one of four digits. */
	C99_CHECK(caf\U000000e9 == 3);
	C99_CHECK(caf\U000000E9 == 3);

	/* 6.4.2.1p2: identifiers that differ in a character are different, and the character is the one the name designates. */
	caf\u00e8 = 4;
	C99_CHECK(caf\u00e8 == 4);
	C99_CHECK(caf\u00e9 == 3);

	/* 6.4.2.1p1: the name may be the first character of an identifier. */
	\u00e9t\u00e9 = 7;
	C99_CHECK(\u00e9t\u00e9 == 7);
	C99_CHECK(\U000000e9t\U000000e9 == 7);

	/* 6.10.3.3: the pasting of an identifier and a name makes an identifier with that character. */
	JOIN(caf, \u00e9_joined) = 9;
	C99_CHECK(caf\u00e9_joined == 9);

	/* 6.4.2.1: an identifier with names is usable for a member, a function, an object with static storage and a macro. */
	record.caf\u00e9 = 21;
	C99_CHECK(record.caf\u00e9 == 21);
	C99_CHECK(r\u00e9sum\u00e9(4) == 8);
	C99_CHECK(d\u00e9j\u00e0 == 12);
	C99_CHECK(\u00e9clair == 5);
	C99_CHECK(\U000000e9clair == 5);
}

/* Checks the universal character names in string literals, in the execution character set. */
static void
check_strings(void)
{
	const char *accent;
	const char *around;
	const char *beyond;

	/* Gives the pointers the string literals. */
	accent = "\u00e9";
	around = "a\u00e9b";
	beyond = "\U0001F600";

	/* Implementation: U+00E9 is the two bytes C3 A9 of UTF-8, followed by the terminating null character. */
	C99_CHECK(sizeof("\u00e9") == 3);
	C99_CHECK((unsigned char)accent[0] == 0xC3);
	C99_CHECK((unsigned char)accent[1] == 0xA9);
	C99_CHECK(accent[2] == '\0');

	/* Implementation: the name of eight digits gives the same bytes as the name of four digits. */
	C99_CHECK((unsigned char)"\U000000e9"[0] == 0xC3);
	C99_CHECK((unsigned char)"\U000000E9"[1] == 0xA9);

	/* 6.4.5: the characters around the name are kept in order. */
	C99_CHECK(sizeof("a\u00e9b") == 5);
	C99_CHECK(around[0] == 'a');
	C99_CHECK((unsigned char)around[1] == 0xC3);
	C99_CHECK((unsigned char)around[2] == 0xA9);
	C99_CHECK(around[3] == 'b');
	C99_CHECK(around[4] == '\0');

	/* Implementation: U+1F600 is the four bytes F0 9F 98 80 of UTF-8. */
	C99_CHECK(sizeof("\U0001F600") == 5);
	C99_CHECK((unsigned char)beyond[0] == 0xF0);
	C99_CHECK((unsigned char)beyond[1] == 0x9F);
	C99_CHECK((unsigned char)beyond[2] == 0x98);
	C99_CHECK((unsigned char)beyond[3] == 0x80);

	/* 6.4.5: adjacent string literals are joined, and the names are in the joined string. */
	C99_CHECK(sizeof("\u00e9" "x") == 4);
	C99_CHECK(sizeof("x" "\u00e9" "y") == 5);

	/* 6.4.3p2: the names of the characters U+0024, U+0040 and U+0060 are allowed, and designate the basic characters. */
	C99_CHECK(sizeof("\u0024") == 2);
	C99_CHECK("\u0024"[0] == '$');
	C99_CHECK("\u0040"[0] == '@');
	C99_CHECK("\u0060"[0] == '`');
}

/* Checks the universal character names in wide characters and wide strings. */
static void
check_wide(void)
{
	const wchar_t *wide_text;

	/* Gives the pointer the wide string literal. */
	wide_text = L"a\u00e9\u00e0";

	/* Implementation: the value of a wide character is the code point of ISO 10646. */
	C99_CHECK(L'\u00e9' == 0xE9);
	C99_CHECK(L'\U000000e9' == 0xE9);
	C99_CHECK(L'\u00e0' == 0xE0);
	C99_CHECK(L'\u0024' == L'$');
	C99_CHECK(L'\u0040' == L'@');

	/* 6.4.5: a wide string literal has one element for each character and one for the terminating null. */
	C99_CHECK(sizeof(L"a\u00e9\u00e0") == 4 * sizeof(wchar_t));
	C99_CHECK(wide_text[0] == L'a');
	C99_CHECK(wide_text[1] == 0xE9);
	C99_CHECK(wide_text[2] == 0xE0);
	C99_CHECK(wide_text[3] == 0);

	/* Implementation: a character above U+FFFF fits one element when wchar_t has 32 bits. */
	if (sizeof(wchar_t) >= 4) {
		C99_CHECK(L'\U0001F600' == 0x1F600);
		C99_CHECK(sizeof(L"\U0001F600") == 2 * sizeof(wchar_t));
	}
}

/* Returns the value of a function whose name holds a universal character name. */
static int
r\u00e9sum\u00e9(
	int value)
{
	/* Doubles the value. */
	return value * 2;
}
