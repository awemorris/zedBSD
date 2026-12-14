/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: UTF-8, UTF-16 and UTF-32 character constants.
 *
 * Clauses: 6.4.4.5, 7.30.
 *
 * The expected values are the ISO/IEC 10646 code point values written out by
 * hand; every constant that is not made by an escape sequence has the value of
 * its code point.
 */

#include <uchar.h>
#include "c23check.h"

/*
 * The value of a UTF-8 character constant in the preprocessor.
 *
 * Values referenced: [C23] 6.4.4.5p12 (the value of u8'a' is its code point).
 */
#if u8'a' != 97
#error "u8'a' is not the code point of the letter a"
#endif

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the type of each kind of character constant. */
static void check_types(void);

/* Checks the value of a UTF-8 character constant. */
static void check_utf8_values(void);

/* Checks the value of a UTF-16 character constant. */
static void check_utf16_values(void);

/* Checks the value of a UTF-32 character constant. */
static void check_utf32_values(void);

/* Checks the escape sequences in character constants. */
static void check_escapes(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_types();
	check_utf8_values();
	check_utf16_values();
	check_utf32_values();
	check_escapes();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-4-4-5-utf8-char");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the type of each kind of character constant. */
static void
check_types(void)
{
	/* 6.4.4.5p11: an integer character constant has type int. */
	C23_CHECK(_Generic('a', int: 1, default: 0) == 1);

	/* 6.4.4.5p12 and 7.30p1: a UTF-8 character constant has type char8_t, which is unsigned char. */
	C23_CHECK(_Generic(u8'a', char8_t: 1, default: 0) == 1);
	C23_CHECK(_Generic(u8'a', unsigned char: 1, default: 0) == 1);
	C23_CHECK(_Generic(u8'a', char: 1, default: 0) == 0);
	C23_CHECK(sizeof(u8'a') == 1);

	/* 6.4.4.5p13: a UTF-16 character constant has type char16_t, which is an unsigned integer type. */
	C23_CHECK(_Generic(u'a', char16_t: 1, default: 0) == 1);
	C23_CHECK(sizeof(u'a') == 2);
	C23_CHECK((char16_t)-1 > 0);

	/* 6.4.4.5p14: a UTF-32 character constant has type char32_t, which is an unsigned integer type. */
	C23_CHECK(_Generic(U'a', char32_t: 1, default: 0) == 1);
	C23_CHECK(sizeof(U'a') == 4);
	C23_CHECK((char32_t)-1 > 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the value of a UTF-8 character constant. */
static void
check_utf8_values(void)
{
	/* 6.4.4.5p12: a UTF-8 character constant of a basic character has the value of its code point. */
	C23_CHECK(u8'a' == 97);
	C23_CHECK(u8'A' == 65);
	C23_CHECK(u8'0' == 48);
	C23_CHECK(u8' ' == 32);
	C23_CHECK(u8'~' == 126);

	/* 6.4.4.5p12: a universal character name of $, @ or ` (the only ones below U+00A0) has the value of its code point. */
	C23_CHECK(u8'\u0024' == 36);
	C23_CHECK(u8'\u0040' == 64);
	C23_CHECK(u8'\u0060' == 96);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the value of a UTF-16 character constant. */
static void
check_utf16_values(void)
{
	/* 6.4.4.5p13: a UTF-16 character constant has the value of its code point when that fits one code unit. */
	C23_CHECK(u'a' == 97);
	C23_CHECK(u'é' == 0xE9);
	C23_CHECK(u'Ω' == 0x3A9);
	C23_CHECK(u'€' == 0x20AC);
	C23_CHECK(u'￿' == 0xFFFF);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the value of a UTF-32 character constant. */
static void
check_utf32_values(void)
{
	/* 6.4.4.5p14: a UTF-32 character constant has the value of its code point. */
	C23_CHECK(U'a' == 97);
	C23_CHECK(U'€' == 0x20AC);
	C23_CHECK(U'\U0001F600' == 0x1F600);
	C23_CHECK(U'\U0010FFFF' == 0x10FFFF);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the escape sequences in character constants. */
static void
check_escapes(void)
{
	/* 6.4.4.5p3: the escape sequences name the single quote and the backslash. */
	C23_CHECK(u8'\'' == 39);
	C23_CHECK(u8'\\' == 92);
	C23_CHECK(u'\'' == 39);
	C23_CHECK(U'\\' == 92);

	/* 6.4.4.5p8: the escape sequences made with a letter name the non-graphic characters. */
	C23_CHECK(u8'\n' == 10);
	C23_CHECK(u8'\t' == 9);
	C23_CHECK(u8'\a' == 7);

	/* 6.4.4.5p12: the value made by an octal or hexadecimal escape sequence is the number it specifies. */
	C23_CHECK(u8'\x41' == 65);
	C23_CHECK(u8'\101' == 65);
	C23_CHECK(u8'\xFF' == 255);
	C23_CHECK(u8'\377' == 255);
	C23_CHECK(u8'\0' == 0);

	/* 6.4.4.5p13 and p14: the same holds for char16_t and char32_t, up to the limit of the type. */
	C23_CHECK(u'\xFFFF' == 65535);
	C23_CHECK(u'\x20ac' == 0x20AC);
	C23_CHECK(U'\xFFFFFFFF' == 4294967295u);
	C23_CHECK(U'\x10FFFF' == 0x10FFFF);

	/* 6.4.4.5p12: a value made by an escape sequence is not changed by the sign of char. */
	C23_CHECK(u8'\xFF' > 0);
	C23_CHECK(u'\xFFFF' > 0);

	/* 6.4.4.5p11 and EXAMPLE 2: an integer character constant is the value of the char converted to int. */
	C23_CHECK('\xFF' == (int)(char)0xFF);
	C23_CHECK('\0' == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}
