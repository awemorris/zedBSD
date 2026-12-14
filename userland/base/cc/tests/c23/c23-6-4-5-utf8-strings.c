/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the element type and the contents of UTF-8 string
 * literals, and the concatenation of string literals with prefixes.
 *
 * Clauses: 6.4.5, 6.7.11, 7.30.
 *
 * The expected bytes are the UTF-8 encodings of the code points, written out
 * by hand: U+00E9 is C3 A9, U+20AC is E2 82 AC and U+1F600 is F0 9F 98 80.
 */

#include <uchar.h>
#include "c23check.h"

/* A UTF-8 string literal used to initialize an array of char8_t. */
static const char8_t utf8_array[] = u8"abc";

/* A UTF-8 string literal that names a character through a universal character name. */
static const char8_t utf8_euro[] = u8"€";

/* A pointer to the elements of a UTF-8 string literal. */
static const char8_t *utf8_pointer = u8"xy";

/* An array of unsigned char initialized by a UTF-8 string literal. */
static unsigned char utf8_unsigned[4] = u8"abc";

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the element type of each kind of string literal. */
static void check_element_types(void);

/* Checks the bytes of UTF-8 string literals. */
static void check_utf8_bytes(void);

/* Checks the size and the bytes of the other prefixed string literals. */
static void check_wide_forms(void);

/* Checks the concatenation of adjacent string literals. */
static void check_concatenation(void);

/* Checks that objects are initialized by UTF-8 string literals. */
static void check_initialization(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_element_types();
	check_utf8_bytes();
	check_wide_forms();
	check_concatenation();
	check_initialization();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-4-5-utf8-strings");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the element type of each kind of string literal. */
static void
check_element_types(void)
{
	/* 6.4.5p6: the elements of a character string literal have type char. */
	C23_CHECK(_Generic("a"[0], char: 1, default: 0) == 1);

	/* 6.4.5p6 and 7.30p1: the elements of a UTF-8 string literal have type char8_t, which is unsigned char. */
	C23_CHECK(_Generic(u8"a"[0], char8_t: 1, default: 0) == 1);
	C23_CHECK(_Generic(u8"a"[0], unsigned char: 1, default: 0) == 1);
	C23_CHECK(_Generic(u8"a"[0], char: 1, default: 0) == 0);
	C23_CHECK(sizeof(u8"a"[0]) == 1);

	/* 6.3.2.1p3: a UTF-8 string literal used as a value decays to a pointer to char8_t. */
	C23_CHECK(_Generic(u8"a" + 0, char8_t *: 1, default: 0) == 1);

	/* 6.4.5p6: the elements of the UTF-16 and UTF-32 string literals have types char16_t and char32_t. */
	C23_CHECK(_Generic(u"a"[0], char16_t: 1, default: 0) == 1);
	C23_CHECK(_Generic(U"a"[0], char32_t: 1, default: 0) == 1);

	/* 6.4.5p6: the elements of a UTF-8 string literal are unsigned, so a high byte is positive. */
	C23_CHECK(u8"\xFF"[0] > 0);
	C23_CHECK(u8"\xFF"[0] == 255);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the bytes of UTF-8 string literals. */
static void
check_utf8_bytes(void)
{
	/* 6.4.5p6: the array is just long enough for the bytes and the terminating zero. */
	C23_CHECK(sizeof(u8"") == 1);
	C23_CHECK(sizeof(u8"a") == 2);
	C23_CHECK(sizeof(u8"abc") == 4);

	/* 6.4.5p6: the elements of a string of basic characters are their code points. */
	C23_CHECK(u8"abc"[0] == 97);
	C23_CHECK(u8"abc"[1] == 98);
	C23_CHECK(u8"abc"[2] == 99);
	C23_CHECK(u8"abc"[3] == 0);

	/* 6.4.5p6: a code point above 127 is encoded in two bytes: U+00E9 is C3 A9. */
	C23_CHECK(sizeof(u8"é") == 3);
	C23_CHECK(u8"é"[0] == 0xC3);
	C23_CHECK(u8"é"[1] == 0xA9);
	C23_CHECK(u8"é"[2] == 0);

	/* 6.4.5p6: a code point in the range U+0800 to U+FFFF is encoded in three bytes: U+20AC is E2 82 AC. */
	C23_CHECK(sizeof(u8"€") == 4);
	C23_CHECK(u8"€"[0] == 0xE2);
	C23_CHECK(u8"€"[1] == 0x82);
	C23_CHECK(u8"€"[2] == 0xAC);

	/* 6.4.5p6: a code point above U+FFFF is encoded in four bytes: U+1F600 is F0 9F 98 80. */
	C23_CHECK(sizeof(u8"\U0001F600") == 5);
	C23_CHECK(u8"\U0001F600"[0] == 0xF0);
	C23_CHECK(u8"\U0001F600"[1] == 0x9F);
	C23_CHECK(u8"\U0001F600"[2] == 0x98);
	C23_CHECK(u8"\U0001F600"[3] == 0x80);

	/* 6.4.5p6: an escape sequence in a UTF-8 string literal specifies one char8_t value. */
	C23_CHECK(sizeof(u8"\xC3\xA9") == 3);
	C23_CHECK(u8"\xC3\xA9"[0] == 0xC3);
	C23_CHECK(u8"\xC3\xA9"[1] == 0xA9);
	C23_CHECK(u8"\101\102"[1] == 66);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the size and the bytes of the other prefixed string literals. */
static void
check_wide_forms(void)
{
	/* 6.4.5p6: a UTF-16 string literal has one char16_t per code unit and a surrogate pair above U+FFFF. */
	C23_CHECK(sizeof(u"ab") == 3 * sizeof(char16_t));
	C23_CHECK(sizeof(u"€") == 2 * sizeof(char16_t));
	C23_CHECK(sizeof(u"\U0001F600") == 3 * sizeof(char16_t));
	C23_CHECK(u"\U0001F600"[0] == 0xD83D);
	C23_CHECK(u"\U0001F600"[1] == 0xDE00);

	/* 6.4.5p6: a UTF-32 string literal has one char32_t per code point. */
	C23_CHECK(sizeof(U"ab") == 3 * sizeof(char32_t));
	C23_CHECK(sizeof(U"\U0001F600") == 2 * sizeof(char32_t));
	C23_CHECK(U"\U0001F600"[0] == 0x1F600);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the concatenation of adjacent string literals. */
static void
check_concatenation(void)
{
	/* 6.4.5p5: adjacent UTF-8 string literals are concatenated into one. */
	C23_CHECK(sizeof(u8"ab" u8"cd") == 5);
	C23_CHECK(u8"ab" u8"cd"[2] == 99);

	/* 6.4.5p5: when only some of the tokens have a prefix, the result has that prefix. */
	C23_CHECK(sizeof("ab" u8"cd") == 5);
	C23_CHECK(_Generic(("ab" u8"cd")[0], char8_t: 1, default: 0) == 1);
	C23_CHECK(_Generic((u8"ab" "cd")[0], char8_t: 1, default: 0) == 1);
	C23_CHECK(_Generic(("ab" u"cd")[0], char16_t: 1, default: 0) == 1);
	C23_CHECK(_Generic(("ab" U"cd")[0], char32_t: 1, default: 0) == 1);

	/* 6.4.5p6: a terminating zero is appended once, to the concatenated sequence. */
	C23_CHECK(sizeof(u8"" u8"") == 1);
	C23_CHECK(sizeof("" u8"a" "") == 2);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that objects are initialized by UTF-8 string literals. */
static void
check_initialization(void)
{
	char8_t local_array[] = u8"xyz";
	unsigned char fixed_array[8] = u8"ab";
	char character_array[4] = u8"abc";

	/* 6.7.11p14: an array of char8_t takes its length and its elements from a UTF-8 string literal. */
	C23_CHECK(sizeof(utf8_array) == 4);
	C23_CHECK(utf8_array[0] == 'a');
	C23_CHECK(utf8_array[2] == 'c');
	C23_CHECK(sizeof(local_array) == 4);
	C23_CHECK(local_array[1] == 'y');

	/* 6.7.11p14: a UTF-8 string literal initializes an array of unsigned char, and the rest is zero. */
	C23_CHECK(utf8_unsigned[0] == 'a');
	C23_CHECK(utf8_unsigned[3] == 0);
	C23_CHECK(fixed_array[1] == 'b');
	C23_CHECK(fixed_array[2] == 0);
	C23_CHECK(fixed_array[7] == 0);

	/* 6.7.11p14: a UTF-8 string literal initializes an array of char, as an array of character type. */
	C23_CHECK(character_array[0] == 'a');
	C23_CHECK(character_array[2] == 'c');
	C23_CHECK(character_array[3] == 0);

	/* 6.4.5p6: the elements made by a universal character name are the bytes of its encoding. */
	C23_CHECK(sizeof(utf8_euro) == 4);
	C23_CHECK(utf8_euro[0] == 0xE2);
	C23_CHECK(utf8_euro[2] == 0xAC);

	/* 6.4.5p6: a pointer to the elements reads the same bytes. */
	C23_CHECK(utf8_pointer[0] == 'x');
	C23_CHECK(utf8_pointer[1] == 'y');
	C23_CHECK(utf8_pointer[2] == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}
