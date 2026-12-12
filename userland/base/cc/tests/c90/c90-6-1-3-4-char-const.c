/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: character constants.
 *
 * Clauses: 6.1.3.4.
 *
 * The values of the characters are those of ASCII, which is the execution
 * character set of this implementation.
 */

#include <limits.h>
#include <stddef.h>

#include "c90check.h"

/* Checks the types and the values of ordinary character constants. */
static void check_ordinary(void);

/* Checks the simple escape sequences, the octal escapes and the hexadecimal escapes. */
static void check_escapes(void);

/* Checks the wide character constants. */
static void check_wide(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_ordinary();
	check_escapes();
	check_wide();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-3-4-char-const");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the types and the values of ordinary character constants. */
static void
check_ordinary(void)
{
	/* 6.1.3.4: an integer character constant has type int. */
	C90_CHECK(sizeof 'a' == sizeof(int));
	C90_CHECK(sizeof '\0' == sizeof(int));
	C90_CHECK(sizeof '\n' == sizeof(int));

	/* 6.1.3.4: a character constant is a member of the basic set, so it is positive and in the range of char. */
	C90_CHECK('a' > 0);
	C90_CHECK('z' > 'a');
	C90_CHECK('A' < 'Z');
	C90_CHECK('0' < '9');

	/* 6.1.3.4: the value of a constant that is a single character is the value of that character in ASCII. */
	C90_CHECK('a' == 97);
	C90_CHECK('A' == 65);
	C90_CHECK('0' == 48);
	C90_CHECK(' ' == 32);
	C90_CHECK('~' == 126);

	/* 6.1.3.4: a character constant and the same character in a string have the same value. */
	C90_CHECK('q' == "q"[0]);
	C90_CHECK('+' == "+"[0]);
}

/* Checks the simple escape sequences, the octal escapes and the hexadecimal escapes. */
static void
check_escapes(void)
{
	/* 6.1.3.4: the simple escape sequences for the quote, the double quote, the question mark and the backslash. */
	C90_CHECK('\'' == 39);
	C90_CHECK('\"' == 34);
	C90_CHECK('\"' == '"');
	C90_CHECK('\?' == 63);
	C90_CHECK('\\' == 92);

	/* 6.1.3.4: the simple escape sequences for the control characters have the values of ASCII. */
	C90_CHECK('\a' == 7);
	C90_CHECK('\b' == 8);
	C90_CHECK('\t' == 9);
	C90_CHECK('\n' == 10);
	C90_CHECK('\v' == 11);
	C90_CHECK('\f' == 12);
	C90_CHECK('\r' == 13);

	/* 6.1.3.4: an octal escape has one, two or three octal digits. */
	C90_CHECK('\0' == 0);
	C90_CHECK('\1' == 1);
	C90_CHECK('\12' == 10);
	C90_CHECK('\101' == 'A');
	C90_CHECK('\101' == 65);
	C90_CHECK('\177' == 127);
	C90_CHECK('\060' == '0');

	/* 6.1.3.4: a hexadecimal escape has any number of hexadecimal digits, case does not matter. */
	C90_CHECK('\x0' == 0);
	C90_CHECK('\x41' == 'A');
	C90_CHECK('\x7f' == 127);
	C90_CHECK('\x7F' == 127);
	C90_CHECK('\x0041' == 65);
	C90_CHECK('\x0a' == '\n');

	/* 6.1.3.4: the value of an escape above the range of signed char is the char value, signed or unsigned by target. */
	C90_CHECK('\377' == -1 || '\377' == 255);
	C90_CHECK('\xff' == -1 || '\xff' == 255);
	C90_CHECK(('\377' < 0) == (CHAR_MIN < 0));
	C90_CHECK('\200' == (char)128);

	/* 6.1.3.4: an escape is one character, so the sequence of digits ends at its last octal digit. */
	C90_CHECK(sizeof "\1011" == 3);
	C90_CHECK("\1011"[1] == '1');
	C90_CHECK("\x41" "1"[0] == 'A');
}

/* Checks the wide character constants. */
static void
check_wide(void)
{
	/* 6.1.3.4: a wide character constant has type wchar_t. */
	C90_CHECK(sizeof L'a' == sizeof(wchar_t));
	C90_CHECK(sizeof L'\0' == sizeof(wchar_t));

	/* 6.1.3.4: the value of a wide character constant that is a single character is that character in ASCII. */
	C90_CHECK(L'a' == 97);
	C90_CHECK(L'A' == 65);
	C90_CHECK(L'\0' == 0);
	C90_CHECK(L'\n' == 10);

	/* 6.1.3.4: the escapes of wide constants are as wide as the type, so they can name larger values. */
	C90_CHECK(L'\x41' == 65);
	C90_CHECK(L'\101' == 65);
	C90_CHECK(L'\xff' == 255);
	C90_CHECK(L'\xffff' == 65535);
	C90_CHECK(L'\x1234' == 4660);

	/* 6.1.3.4: a wide character constant for a basic character equals the ordinary constant. */
	C90_CHECK(L'a' == 'a');
	C90_CHECK(L'z' == 'z');
}
