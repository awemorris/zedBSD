/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: u8, u and U literals and <uchar.h>.
 *
 * Clauses: 6.4.5, 6.4.4.4, 6.4.3, 7.28.
 *
 * The source of this file holds only basic characters.  Every other character
 * is written as a universal character name, so the expected values do not
 * depend on the encoding the source file was saved in.  A universal character
 * name that names a character below 00A0 is not allowed (6.4.3p2), so the
 * ASCII characters appear as themselves.
 */

#include <stddef.h>
#include <stdint.h>
#include <uchar.h>
#include <wchar.h>

#include "c17check.h"

/*
 * The UTF-8 encodings of the characters the checks write as universal character names.
 *
 * Procedure referenced: [C17] 6.4.5p6 (the elements of a UTF-8 string literal are
 * the characters of the sequence as encoded in UTF-8), with the encoding form
 * UTF-8 of ISO/IEC 10646 (a code point up to U+007F is one byte, up to U+07FF two
 * bytes 110xxxxx 10xxxxxx, up to U+FFFF three bytes 1110xxxx 10xxxxxx 10xxxxxx,
 * up to U+10FFFF four bytes 11110xxx 10xxxxxx 10xxxxxx 10xxxxxx).
 */
static const unsigned char utf8_a_greek[] = { 0x41, 0xCE, 0x94, 0x00 };
static const unsigned char utf8_e_acute[] = { 0xC3, 0xA9, 0x00 };
static const unsigned char utf8_nbsp[] = { 0xC2, 0xA0, 0x00 };
static const unsigned char utf8_two_byte_last[] = { 0xDF, 0xBF, 0x00 };
static const unsigned char utf8_three_byte_first[] = { 0xE0, 0xA0, 0x80, 0x00 };
static const unsigned char utf8_euro[] = { 0xE2, 0x82, 0xAC, 0x00 };
static const unsigned char utf8_three_byte_last[] = { 0xEF, 0xBF, 0xBF, 0x00 };
static const unsigned char utf8_four_byte_first[] = { 0xF0, 0x90, 0x80, 0x80, 0x00 };
static const unsigned char utf8_grinning_face[] = { 0xF0, 0x9F, 0x98, 0x80, 0x00 };
static const unsigned char utf8_last_code_point[] = { 0xF4, 0x8F, 0xBF, 0xBF, 0x00 };

/*
 * The UTF-16 code units of the characters outside the Basic Multilingual Plane.
 *
 * Procedure referenced: [C17] 6.4.5p6 and 7.28 (the elements of a u literal are
 * the UTF-16 code units, `__STDC_UTF_16__`), with the encoding form UTF-16 of
 * ISO/IEC 10646: a code point C of U+10000 or more becomes the high surrogate
 * 0xD800 + ((C - 0x10000) >> 10) and the low surrogate 0xDC00 + ((C - 0x10000) & 0x3FF).
 */
static const unsigned int utf16_first_supplementary[] = { 0xD800, 0xDC00, 0 };
static const unsigned int utf16_grinning_face[] = { 0xD83D, 0xDE00, 0 };
static const unsigned int utf16_musical_clef[] = { 0xD834, 0xDD1E, 0 };
static const unsigned int utf16_last_code_point[] = { 0xDBFF, 0xDFFF, 0 };

/* Reports whether the bytes of a UTF-8 literal are the expected ones. */
static int same_bytes(const char *actual, const unsigned char *expected, size_t count);

/* Reports whether the elements of a u literal are the expected code units. */
static int same_units16(const char16_t *actual, const unsigned int *expected, size_t count);

/* Reports whether the elements of a U literal are the expected code points. */
static int same_units32(const char32_t *actual, const unsigned long *expected, size_t count);

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the types and the sizes of the types of the header uchar.h. */
static void check_types(void);

/* Checks the UTF-8 string literals. */
static void check_utf8_literals(void);

/* Checks the UTF-16 string literals. */
static void check_utf16_literals(void);

/* Checks the UTF-32 string literals. */
static void check_utf32_literals(void);

/* Checks the concatenation of adjacent string literals. */
static void check_concatenation(void);

/* Checks the character constants with the prefixes u, U and L. */
static void check_character_constants(void);

/* Checks arrays initialized by the literals. */
static void check_initialization(void);

/* Checks the conversion functions of the header uchar.h on basic characters. */
static void check_conversion_functions(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_types();
	check_utf8_literals();
	check_utf16_literals();
	check_utf32_literals();
	check_concatenation();
	check_character_constants();
	check_initialization();
	check_conversion_functions();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 8);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-4-5-utf-strings");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports whether the bytes of a UTF-8 literal are the expected ones. */
static int
same_bytes(
	const char *actual,
	const unsigned char *expected,
	size_t count)
{
	size_t index;

	/* Compares each byte, as an unsigned value so that a plain char of either signedness gives the same answer. */
	for (index = 0; index < count; index++) {
		if ((unsigned char)actual[index] != expected[index]) {
			return 0;
		}
	}

	/* Every byte matched. */
	return 1;
}

/* Reports whether the elements of a u literal are the expected code units. */
static int
same_units16(
	const char16_t *actual,
	const unsigned int *expected,
	size_t count)
{
	size_t index;

	/* Compares each element with the expected code unit. */
	for (index = 0; index < count; index++) {
		if ((unsigned int)actual[index] != expected[index]) {
			return 0;
		}
	}

	/* Every element matched. */
	return 1;
}

/* Reports whether the elements of a U literal are the expected code points. */
static int
same_units32(
	const char32_t *actual,
	const unsigned long *expected,
	size_t count)
{
	size_t index;

	/* Compares each element with the expected code point. */
	for (index = 0; index < count; index++) {
		if ((unsigned long)actual[index] != expected[index]) {
			return 0;
		}
	}

	/* Every element matched. */
	return 1;
}

/* Checks the types and the sizes of the types of the header uchar.h. */
static void
check_types(void)
{
	/* 7.28p2: char16_t and char32_t are unsigned integer types, the same types as uint_least16_t and uint_least32_t. */
	C17_CHECK(_Generic((char16_t)0, uint_least16_t: 1, default: 0) == 1);
	C17_CHECK(_Generic((char32_t)0, uint_least32_t: 1, default: 0) == 1);
	C17_CHECK((char16_t)-1 > 0);
	C17_CHECK((char32_t)-1 > 0);

	/* 7.20.1.2p2: the least types have at least 16 and 32 bits. */
	C17_CHECK(sizeof(char16_t) * 8 >= 16);
	C17_CHECK(sizeof(char32_t) * 8 >= 32);
	C17_CHECK((char16_t)-1 >= 0xFFFF);
	C17_CHECK((char32_t)-1 >= 0xFFFFFFFFUL);

	/* 6.4.5p6 (implementation-defined sizes): the 64-bit targets use a 16-bit and a 32-bit type. */
	C17_CHECK(sizeof(char16_t) == 2);
	C17_CHECK(sizeof(char32_t) == 4);

	/* 6.4.5p6: the elements of the literals have the types char, char16_t, char32_t and wchar_t. */
	C17_CHECK(_Generic(u8"a"[0], char: 1, default: 0) == 1);
	C17_CHECK(_Generic(u"a"[0], char16_t: 1, default: 0) == 1);
	C17_CHECK(_Generic(U"a"[0], char32_t: 1, default: 0) == 1);
	C17_CHECK(_Generic(L"a"[0], wchar_t: 1, default: 0) == 1);

	/* 6.3.2.1p3: the array of a literal becomes a pointer to its element type. */
	C17_CHECK(_Generic(u8"a", char *: 1, default: 0) == 1);
	C17_CHECK(_Generic(u"a", char16_t *: 1, default: 0) == 1);
	C17_CHECK(_Generic(U"a", char32_t *: 1, default: 0) == 1);
	C17_CHECK(_Generic(L"a", wchar_t *: 1, default: 0) == 1);

	/* 6.5.3.4p4: the size of a literal is its number of elements, the null character included, times the size of an element. */
	C17_CHECK(sizeof(u8"") == 1);
	C17_CHECK(sizeof(u"") == sizeof(char16_t));
	C17_CHECK(sizeof(U"") == sizeof(char32_t));
	C17_CHECK(sizeof(L"") == sizeof(wchar_t));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the UTF-8 string literals. */
static void
check_utf8_literals(void)
{
	/* 6.4.5p6: each element of a u8 literal is a byte of the UTF-8 encoding, and a null byte ends the array. */
	C17_CHECK(sizeof(u8"abc") == 4);
	C17_CHECK(u8"abc"[0] == 'a');
	C17_CHECK(u8"abc"[1] == 'b');
	C17_CHECK(u8"abc"[2] == 'c');
	C17_CHECK(u8"abc"[3] == '\0');

	/* A basic character followed by U+0394 GREEK CAPITAL LETTER DELTA: 41, then 0394 = 110 01110 10 010100 = CE 94. */
	C17_CHECK(sizeof(u8"A\u0394") == sizeof(utf8_a_greek));
	C17_CHECK(same_bytes(u8"A\u0394", utf8_a_greek, sizeof(utf8_a_greek)));

	/* U+00E9 is two bytes: 00E9 = 00011 101001 = 110 00011, 10 101001 = C3 A9. */
	C17_CHECK(sizeof(u8"\u00E9") == sizeof(utf8_e_acute));
	C17_CHECK(same_bytes(u8"\u00E9", utf8_e_acute, sizeof(utf8_e_acute)));

	/* The first and the last code point of the two-byte range: U+00A0 is C2 A0, U+07FF is DF BF. */
	C17_CHECK(same_bytes(u8"\u00A0", utf8_nbsp, sizeof(utf8_nbsp)));
	C17_CHECK(same_bytes(u8"\u07FF", utf8_two_byte_last, sizeof(utf8_two_byte_last)));

	/* The first, a middle and the last code point of the three-byte range: U+0800 is E0 A0 80, U+20AC is E2 82 AC, U+FFFF is EF BF BF. */
	C17_CHECK(sizeof(u8"\u0800") == sizeof(utf8_three_byte_first));
	C17_CHECK(same_bytes(u8"\u0800", utf8_three_byte_first, sizeof(utf8_three_byte_first)));
	C17_CHECK(sizeof(u8"\u20AC") == sizeof(utf8_euro));
	C17_CHECK(same_bytes(u8"\u20AC", utf8_euro, sizeof(utf8_euro)));
	C17_CHECK(same_bytes(u8"\uFFFF", utf8_three_byte_last, sizeof(utf8_three_byte_last)));

	/* The first, a middle and the last code point of the four-byte range: U+10000 is F0 90 80 80, U+1F600 is F0 9F 98 80, U+10FFFF is F4 8F BF BF. */
	C17_CHECK(sizeof(u8"\U00010000") == sizeof(utf8_four_byte_first));
	C17_CHECK(same_bytes(u8"\U00010000", utf8_four_byte_first, sizeof(utf8_four_byte_first)));
	C17_CHECK(sizeof(u8"\U0001F600") == sizeof(utf8_grinning_face));
	C17_CHECK(same_bytes(u8"\U0001F600", utf8_grinning_face, sizeof(utf8_grinning_face)));
	C17_CHECK(same_bytes(u8"\U0010FFFF", utf8_last_code_point, sizeof(utf8_last_code_point)));

	/* 6.4.4.4p5 and p6: an octal or hexadecimal escape sequence gives one byte of the value, here 0101 = 0x41 = 65. */
	C17_CHECK(sizeof(u8"\101") == 2);
	C17_CHECK(u8"\101"[0] == 65);
	C17_CHECK(sizeof(u8"\x41") == 2);
	C17_CHECK((unsigned char)u8"\x41"[0] == 0x41);

	/* 6.4.5 footnote 80: a null character can be embedded by an escape sequence, and it counts in the size. */
	C17_CHECK(sizeof(u8"a\0b") == 4);
	C17_CHECK(u8"a\0b"[1] == '\0');
	C17_CHECK(u8"a\0b"[2] == 'b');

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the UTF-16 string literals. */
static void
check_utf16_literals(void)
{
	static const unsigned int plain_text[] = { 0x61, 0x62, 0x63, 0 };
	static const unsigned int e_acute[] = { 0xE9, 0 };
	static const unsigned int three_byte_last[] = { 0xFFFF, 0 };
	static const unsigned int escapes[] = { 0x41, 0x1234, 0x56, 0 };
	static const unsigned int embedded_null[] = { 0x61, 0, 0x62, 0 };

	/* 6.4.5p6: each element of a u literal is a UTF-16 code unit, and a null code unit ends the array. */
	C17_CHECK(sizeof(u"abc") == 4 * sizeof(char16_t));
	C17_CHECK(same_units16(u"abc", plain_text, 4));

	/* A code point below 0x10000 is one code unit, with the value of the code point. */
	C17_CHECK(sizeof(u"\u00E9") == 2 * sizeof(char16_t));
	C17_CHECK(same_units16(u"\u00E9", e_acute, 2));
	C17_CHECK(same_units16(u"\uFFFF", three_byte_last, 2));

	/* A code point from 0x10000 is a surrogate pair: U+10000 is D800 DC00 (0x10000 - 0x10000 = 0), as is the pair of every other one below. */
	C17_CHECK(sizeof(u"\U00010000") == 3 * sizeof(char16_t));
	C17_CHECK(same_units16(u"\U00010000", utf16_first_supplementary, 3));

	/* U+1F600: 0x1F600 - 0x10000 = 0xF600, high 0xD800 + 0x3D = 0xD83D, low 0xDC00 + 0x200 = 0xDE00. */
	C17_CHECK(same_units16(u"\U0001F600", utf16_grinning_face, 3));

	/* U+1D11E: 0x1D11E - 0x10000 = 0xD11E, high 0xD800 + 0x34 = 0xD834, low 0xDC00 + 0x11E = 0xDD1E. */
	C17_CHECK(same_units16(u"\U0001D11E", utf16_musical_clef, 3));

	/* U+10FFFF: 0x10FFFF - 0x10000 = 0xFFFFF, high 0xD800 + 0x3FF = 0xDBFF, low 0xDC00 + 0x3FF = 0xDFFF. */
	C17_CHECK(same_units16(u"\U0010FFFF", utf16_last_code_point, 3));

	/* 6.4.4.4p6: a hexadecimal escape takes all the digits it can, and an octal one at most three: \x1234 is one unit. */
	C17_CHECK(sizeof(u"\101\x1234\x56") == 4 * sizeof(char16_t));
	C17_CHECK(same_units16(u"\101\x1234\x56", escapes, 4));

	/* 6.4.5 footnote 80: an embedded null code unit counts in the size. */
	C17_CHECK(sizeof(u"a\0b") == 4 * sizeof(char16_t));
	C17_CHECK(same_units16(u"a\0b", embedded_null, 4));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the UTF-32 string literals. */
static void
check_utf32_literals(void)
{
	static const unsigned long plain_text[] = { 0x61, 0x62, 0x63, 0 };
	static const unsigned long e_acute[] = { 0xE9, 0 };
	static const unsigned long face_then_a[] = { 0x1F600, 0x61, 0 };
	static const unsigned long clef[] = { 0x1D11E, 0 };
	static const unsigned long first_supplementary[] = { 0x10000, 0 };
	static const unsigned long last_code_point[] = { 0x10FFFF, 0 };
	static const unsigned long escapes[] = { 0x41, 0x10FFFF, 0 };
	static const unsigned long embedded_null[] = { 0x61, 0, 0x62, 0 };

	/* 6.4.5p6: each element of a U literal is one code point, and a null element ends the array. */
	C17_CHECK(sizeof(U"abc") == 4 * sizeof(char32_t));
	C17_CHECK(same_units32(U"abc", plain_text, 4));

	/* A code point is one element whatever its size: U+00E9, U+1D11E, U+10000 and U+10FFFF. */
	C17_CHECK(sizeof(U"\u00E9") == 2 * sizeof(char32_t));
	C17_CHECK(same_units32(U"\u00E9", e_acute, 2));
	C17_CHECK(same_units32(U"\U0001D11E", clef, 2));
	C17_CHECK(same_units32(U"\U00010000", first_supplementary, 2));
	C17_CHECK(same_units32(U"\U0010FFFF", last_code_point, 2));

	/* A supplementary character followed by a basic one is two elements and the null: 0x1F600, 0x61, 0. */
	C17_CHECK(sizeof(U"\U0001F600a") == 3 * sizeof(char32_t));
	C17_CHECK(same_units32(U"\U0001F600a", face_then_a, 3));

	/* 6.4.4.4p6: a hexadecimal escape takes the value 0x10FFFF in one element, and an octal escape 0101 = 0x41. */
	C17_CHECK(sizeof(U"\101\x10FFFF") == 3 * sizeof(char32_t));
	C17_CHECK(same_units32(U"\101\x10FFFF", escapes, 3));

	/* 6.4.5 footnote 80: an embedded null element counts in the size. */
	C17_CHECK(sizeof(U"a\0b") == 4 * sizeof(char32_t));
	C17_CHECK(same_units32(U"a\0b", embedded_null, 4));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the concatenation of adjacent string literals. */
static void
check_concatenation(void)
{
	static const unsigned int units16_abc[] = { 0x61, 0x62, 0x63, 0 };
	static const unsigned int units16_hex_then_digit[] = { 0x12, 0x33, 0 };
	static const unsigned long units32_ab[] = { 0x61, 0x62, 0 };
	static const unsigned char bytes_ab[] = { 0x61, 0x62, 0 };
	static const unsigned char bytes_abc[] = { 0x61, 0x62, 0x63, 0 };

	/* 6.4.5p9 EXAMPLE 2: adjacent character and u literals make one u literal, wherever the prefix is. */
	C17_CHECK(sizeof("a" "b" u"c") == 4 * sizeof(char16_t));
	C17_CHECK(same_units16("a" "b" u"c", units16_abc, 4) == 1);
	C17_CHECK(same_units16("a" u"b" "c", units16_abc, 4) == 1);
	C17_CHECK(same_units16(u"a" "b" u"c", units16_abc, 4) == 1);
	C17_CHECK(same_units16(u"a" u"b" u"c", units16_abc, 4) == 1);

	/* 6.4.5p5: the same holds for the U prefix: the result is a U literal, with an element for each character. */
	C17_CHECK(sizeof("a" U"b") == 3 * sizeof(char32_t));
	C17_CHECK(same_units32("a" U"b", units32_ab, 3) == 1);
	C17_CHECK(same_units32(U"a" "b", units32_ab, 3) == 1);
	C17_CHECK(same_units32(U"a" U"b", units32_ab, 3) == 1);

	/* 6.4.5p5: a character literal with a u8 literal makes a u8 literal, of char elements. */
	C17_CHECK(sizeof(u8"a" "b") == 3);
	C17_CHECK(same_bytes(u8"a" "b", bytes_ab, 3) == 1);
	C17_CHECK(same_bytes("a" u8"b", bytes_ab, 3) == 1);
	C17_CHECK(same_bytes(u8"a" u8"b" u8"c", bytes_abc, 4) == 1);

	/* 6.4.5p5: a character literal with an L literal makes a wide literal. */
	C17_CHECK(sizeof("a" L"b") == 3 * sizeof(wchar_t));
	C17_CHECK(_Generic(("a" L"b")[0], wchar_t: 1, default: 0) == 1);

	/* 6.4.5p8 EXAMPLE 1: the escape sequence is converted before the concatenation, so \x12 then 3 are two elements. */
	C17_CHECK(sizeof("\x12" "3") == 3);
	C17_CHECK(("\x12" "3")[0] == 0x12);
	C17_CHECK(("\x12" "3")[1] == '3');
	C17_CHECK(sizeof(u"\x12" "3") == 3 * sizeof(char16_t));
	C17_CHECK(same_units16(u"\x12" "3", units16_hex_then_digit, 3) == 1);

	/* 6.4.5p5: a code point of a supplementary character in one of the literals keeps its form in the result. */
	C17_CHECK(sizeof(u"a" "\U0001F600") == 4 * sizeof(char16_t));
	C17_CHECK(sizeof("a" U"\U0001F600") == 3 * sizeof(char32_t));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the character constants with the prefixes u, U and L. */
static void
check_character_constants(void)
{
	/* 6.4.4.4p10 and p11: an integer character constant has the type int; u, U and L constants have char16_t, char32_t and wchar_t. */
	C17_CHECK(_Generic('a', int: 1, default: 0) == 1);
	C17_CHECK(_Generic(u'a', char16_t: 1, default: 0) == 1);
	C17_CHECK(_Generic(U'a', char32_t: 1, default: 0) == 1);
	C17_CHECK(_Generic(L'a', wchar_t: 1, default: 0) == 1);
	C17_CHECK(sizeof(u'a') == sizeof(char16_t));
	C17_CHECK(sizeof(U'a') == sizeof(char32_t));
	C17_CHECK(sizeof(L'a') == sizeof(wchar_t));

	/* 6.4.4.4p11: the value of a constant of a single character is the wide character mbrtoc16 or mbrtoc32 gives, here the Unicode value. */
	C17_CHECK(u'a' == 0x61);
	C17_CHECK(U'a' == 0x61);
	C17_CHECK(u'Z' == 0x5A);
	C17_CHECK(U'Z' == 0x5A);

	/* A universal character name gives the code point: U+00E9, U+20AC and U+FFFF for u, and U+1F600 and U+10FFFF for U. */
	C17_CHECK(u'\u00E9' == 0xE9);
	C17_CHECK(u'\u20AC' == 0x20AC);
	C17_CHECK(u'\uFFFF' == 0xFFFF);
	C17_CHECK(U'\u00E9' == 0xE9);
	C17_CHECK(U'\U0001F600' == 0x1F600);
	C17_CHECK(U'\U0010FFFF' == 0x10FFFF);

	/* 6.4.4.4p5 and p6: octal and hexadecimal escapes give their numerical value: 0101 = 0x41, and the largest value of the type. */
	C17_CHECK(u'\101' == 0x41);
	C17_CHECK(u'\x1234' == 0x1234);
	C17_CHECK(u'\xFFFF' == 0xFFFF);
	C17_CHECK(U'\x10FFFF' == 0x10FFFF);
	C17_CHECK(U'\xFFFFFFFF' == 0xFFFFFFFFUL);

	/* 7.28p2: the types are unsigned, so a constant with the top bit set is positive. */
	C17_CHECK(u'\xFFFF' > 0);
	C17_CHECK(U'\xFFFFFFFF' > 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks arrays initialized by the literals. */
static void
check_initialization(void)
{
	char bytes[] = u8"h\u00E9";
	char16_t units16[] = u"hi";
	char32_t units32[] = U"hi";
	char16_t padded16[5] = u"hi";
	char32_t padded32[4] = U"h";
	char16_t unsized_surrogate[] = u"\U0001F600";
	static const unsigned char expected_bytes[] = { 0x68, 0xC3, 0xA9, 0x00 };

	/* 6.7.9p14: an array of character type is initialized by a UTF-8 literal, whose null byte counts when the size is left out. */
	C17_CHECK(sizeof(bytes) == 4);
	C17_CHECK(same_bytes(bytes, expected_bytes, 4));

	/* 6.7.9p15: an array of char16_t or char32_t is initialized by a literal of the matching prefix, and its size is that of the literal. */
	C17_CHECK(sizeof(units16) == 3 * sizeof(char16_t));
	C17_CHECK(units16[0] == 0x68);
	C17_CHECK(units16[1] == 0x69);
	C17_CHECK(units16[2] == 0);
	C17_CHECK(sizeof(units32) == 3 * sizeof(char32_t));
	C17_CHECK(units32[0] == 0x68);
	C17_CHECK(units32[1] == 0x69);
	C17_CHECK(units32[2] == 0);

	/* 6.7.9p21: the elements of an array of known size that the literal does not reach are zero. */
	C17_CHECK(padded16[2] == 0);
	C17_CHECK(padded16[3] == 0);
	C17_CHECK(padded16[4] == 0);
	C17_CHECK(padded32[1] == 0);
	C17_CHECK(padded32[2] == 0);
	C17_CHECK(padded32[3] == 0);

	/* 6.7.9p22: the size of an array left open is made by the literal, which here is a surrogate pair and the null: three units. */
	C17_CHECK(sizeof(unsized_surrogate) == 3 * sizeof(char16_t));
	C17_CHECK(unsized_surrogate[0] == 0xD83D);
	C17_CHECK(unsized_surrogate[1] == 0xDE00);

	/* The arrays are objects that can be modified: 6.7.9 EXAMPLE 8, the contents of such an array are modifiable. */
	units16[0] = 0x6A;
	units32[1] = 0x6B;
	bytes[0] = 'j';
	C17_CHECK(units16[0] == 0x6A);
	C17_CHECK(units32[1] == 0x6B);
	C17_CHECK(bytes[0] == 'j');

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the conversion functions of the header uchar.h on basic characters. */
static void
check_conversion_functions(void)
{
	static mbstate_t state;
	char16_t unit16;
	char32_t code_point;
	char buffer[8];
	size_t length;

	/*
	 * 7.29.6p3: the state object is of static storage duration, so it is zero, which describes
	 * the initial conversion state.  7.28.1.1p4: mbrtoc32 returns the number of bytes that
	 * complete a character, and stores its wide character.
	 */
	code_point = 0;
	length = mbrtoc32(&code_point, "A", 1, &state);
	C17_CHECK(length == 1);
	C17_CHECK(code_point == 0x41);

	/* 7.28.1.1p4: a null byte completes the null wide character, and the result is 0. */
	length = mbrtoc32(&code_point, "", 1, &state);
	C17_CHECK(length == 0);
	C17_CHECK(code_point == 0);

	/* 7.28.1.1p3: only the bytes of the first character are used, even when more are offered. */
	length = mbrtoc16(&unit16, "xy", 2, &state);
	C17_CHECK(length == 1);
	C17_CHECK(unit16 == 0x78);

	/* 7.28.1.1p4: the same for the null byte with mbrtoc16. */
	length = mbrtoc16(&unit16, "", 1, &state);
	C17_CHECK(length == 0);
	C17_CHECK(unit16 == 0);

	/* 7.28.1.4p4 and 7.28.1.2p4: the functions that convert the other way return the number of bytes stored. */
	buffer[0] = 0;
	buffer[1] = 0;
	length = c32rtomb(buffer, U'Z', &state);
	C17_CHECK(length == 1);
	C17_CHECK(buffer[0] == 'Z');
	length = c16rtomb(buffer, u'q', &state);
	C17_CHECK(length == 1);
	C17_CHECK(buffer[0] == 'q');

	/* Records that this group of checks ran. */
	groups_run++;
}
