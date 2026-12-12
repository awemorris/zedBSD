/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: string literals.
 *
 * Clauses: 6.1.4.
 */

#include <stddef.h>

#include "c90check.h"

/* Ten characters, the building block of a long literal. */
#define TEN "0123456789"

/* One hundred characters made of ten adjacent literals. */
#define HUNDRED TEN TEN TEN TEN TEN TEN TEN TEN TEN TEN

/* Five hundred and nine characters, the length a conforming implementation must accept. */
#define LONG_LITERAL HUNDRED HUNDRED HUNDRED HUNDRED HUNDRED "123456789"

/* Reports whether two NUL-terminated texts hold the same characters. */
static int same_text(const char *left, const char *right);

/* Checks the type, the length and the terminator of a string literal. */
static void check_shape(void);

/* Checks the escape sequences in a string literal. */
static void check_escapes(void);

/* Checks the concatenation of adjacent string literals. */
static void check_concatenation(void);

/* Checks the wide string literals. */
static void check_wide(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_shape();
	check_escapes();
	check_concatenation();
	check_wide();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-4-strings");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports whether two NUL-terminated texts hold the same characters. */
static int
same_text(
	const char *left,
	const char *right)
{
	/* Walks both texts while the characters agree. */
	while (*left != '\0' && *left == *right) {
		left++;
		right++;
	}

	/* Reports a mismatch when one text ended before the other. */
	if (*left != *right)
		return 0;

	/* Succeeded: the texts are equal. */
	return 1;
}

/* Checks the type, the length and the terminator of a string literal. */
static void
check_shape(void)
{
	const char *pointer;
	char array[] = "abc";

	/* Takes the first character of the literal through a pointer. */
	pointer = "abc";

	/* 6.1.4: a string literal is an array of char with a null character added at the end. */
	C90_CHECK(sizeof "abc" == 4);
	C90_CHECK(sizeof "" == 1);
	C90_CHECK(sizeof "a" == 2);
	C90_CHECK("abc"[3] == '\0');
	C90_CHECK("abc"[0] == 'a');
	C90_CHECK("abc"[2] == 'c');

	/* 6.1.4: the literal decays to a pointer to its first character, and it is of the type array of char. */
	C90_CHECK(*pointer == 'a');
	C90_CHECK(pointer[1] == 'b');
	C90_CHECK(sizeof array == 4);
	C90_CHECK(sizeof *"abc" == 1);

	/* 6.1.4: a null character in the middle of a literal counts as a character of the array. */
	C90_CHECK(sizeof "a\0b" == 4);
	C90_CHECK("a\0b"[2] == 'b');

	/* 6.1.4: a literal of 509 characters is accepted, and has 510 elements with the null character. */
	C90_CHECK(sizeof LONG_LITERAL == 510);
	C90_CHECK(LONG_LITERAL[508] == '9');
	C90_CHECK(LONG_LITERAL[509] == '\0');
}

/* Checks the escape sequences in a string literal. */
static void
check_escapes(void)
{
	/* 6.1.4: the simple escapes in a string have the values of the character constants. */
	C90_CHECK("\n"[0] == '\n');
	C90_CHECK("\t"[0] == '\t');
	C90_CHECK("\\"[0] == '\\');
	C90_CHECK("\""[0] == '"');
	C90_CHECK("\'"[0] == '\'');
	C90_CHECK("'"[0] == '\'');
	C90_CHECK("\?"[0] == '?');

	/* 6.1.4: an escape counts for one character, so the length does not include the backslash. */
	C90_CHECK(sizeof "\n\t\\\"" == 5);
	C90_CHECK(sizeof "\a\b\f\r\v" == 6);

	/* 6.1.4: octal and hexadecimal escapes in a string have the values of the character constants. */
	C90_CHECK("\101"[0] == 'A');
	C90_CHECK("\x41"[0] == 'A');
	C90_CHECK("\0"[0] == 0);
	C90_CHECK(sizeof "\101\102\103" == 4);
	C90_CHECK(same_text("\101\x42\103", "ABC"));

	/* 6.1.4: an octal escape takes at most three digits, so a fourth digit is an ordinary character. */
	C90_CHECK(sizeof "\1010" == 3);
	C90_CHECK("\1010"[1] == '0');

	/* 6.1.4: a comment-like text and a quote of the other kind are plain characters in a string. */
	C90_CHECK(sizeof "/* x */" == 8);
	C90_CHECK(sizeof "a'b" == 4);
}

/* Checks the concatenation of adjacent string literals. */
static void
check_concatenation(void)
{
	/* 6.1.4: adjacent string literals are joined into one, with one null character at the end. */
	C90_CHECK(sizeof "ab" "cd" == 5);
	C90_CHECK(same_text("ab" "cd", "abcd"));
	C90_CHECK(sizeof "a" "b" "c" "d" == 5);
	C90_CHECK(sizeof "" "" == 1);
	C90_CHECK(sizeof "" "x" == 2);

	/* 6.1.4: a null character of an earlier literal stays in the joined array. */
	C90_CHECK(sizeof "a\0" "b" == 4);
	C90_CHECK("a\0" "b"[2] == 'b');

	/* 6.1.4: the literals may be on separate lines, and the join is the same. */
	C90_CHECK(same_text("one "
			    "two "
			    "three", "one two three"));
}

/* Checks the wide string literals. */
static void
check_wide(void)
{
	const wchar_t *pointer;

	/* Takes the wide literal through a pointer to wchar_t. */
	pointer = L"ab";

	/* 6.1.4: a wide string literal is an array of wchar_t with a wide null character added at the end. */
	C90_CHECK(sizeof L"ab" == 3 * sizeof(wchar_t));
	C90_CHECK(sizeof L"" == sizeof(wchar_t));
	C90_CHECK(L"ab"[0] == L'a');
	C90_CHECK(L"ab"[1] == L'b');
	C90_CHECK(L"ab"[2] == 0);
	C90_CHECK(pointer[1] == L'b');

	/* 6.1.4: the escapes in a wide string have the values of the wide character constants. */
	C90_CHECK(L"\x41"[0] == 65);
	C90_CHECK(L"\xffff"[0] == 65535);
	C90_CHECK(sizeof L"\x41\x42" == 3 * sizeof(wchar_t));

	/* 6.1.4: adjacent wide literals are joined. */
	C90_CHECK(sizeof L"ab" L"cd" == 5 * sizeof(wchar_t));
	C90_CHECK(L"ab" L"cd"[3] == L'd');
}
