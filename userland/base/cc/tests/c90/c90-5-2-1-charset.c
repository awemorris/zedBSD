/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the character sets and the escape sequence meanings.
 *
 * Clauses: 5.2.1, 5.2.2.
 */

#include "c90check.h"

/* The basic characters other than the digits and the null character, as one string. */
static const char basic_characters[] =
	"abcdefghijklmnopqrstuvwxyz"
	"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
	"!\"#%&'()*+,-./:;<=>?[\\]^_{|}~ ";

/* The ten decimal digits in the order of their values. */
static const char decimal_digits[] = "0123456789";

/* Checks that every digit after the zero has a value one greater than the digit before. */
static void check_digits(void);

/* Checks that every basic character is stored as a positive value in a char. */
static void check_basic_positive(void);

/* Checks the values of the null character and the escape sequences of 5.2.2. */
static void check_escapes(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_digits();
	check_basic_positive();
	check_escapes();

	/* Reports the checks of this program. */
	status = c90_finish("c90-5-2-1-charset");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks that every digit after the zero has a value one greater than the digit before. */
static void
check_digits(void)
{
	int index;
	int difference;

	/* 5.2.1: the value of each digit is one greater than the digit before it. */
	for (index = 0; index < 10; index++) {
		difference = decimal_digits[index] - '0';
		C90_CHECK(difference == index);
	}

	/* 5.2.1: the digits are consecutive without a gap in the character constants. */
	C90_CHECK('1' == '0' + 1);
	C90_CHECK('9' - '0' == 9);
}

/* Checks that every basic character is stored as a positive value in a char. */
static void
check_basic_positive(void)
{
	int index;
	char stored;

	/* 5.2.1: a member of the basic character set stored in a char has a positive value. */
	for (index = 0; basic_characters[index] != '\0'; index++) {
		stored = basic_characters[index];
		C90_CHECK(stored > 0);
	}

	/* 5.2.1: the digits are basic characters too, so they are positive in a char. */
	for (index = 0; index < 10; index++) {
		stored = decimal_digits[index];
		C90_CHECK(stored > 0);
	}

	/* 5.2.1: the string holds all of the 52 letters, 29 graphic characters and the space. */
	C90_CHECK(sizeof basic_characters == 52 + 29 + 1 + 1);
}

/* Checks the values of the null character and the escape sequences of 5.2.2. */
static void
check_escapes(void)
{
	int escapes[7];
	int first;
	int second;

	/* Collects the values of the seven alphabetic escape sequences. */
	escapes[0] = '\a';
	escapes[1] = '\b';
	escapes[2] = '\f';
	escapes[3] = '\n';
	escapes[4] = '\r';
	escapes[5] = '\t';
	escapes[6] = '\v';

	/* 5.2.1: the null character has the value zero. */
	C90_CHECK('\0' == 0);
	C90_CHECK(sizeof "" == 1);

	/* 5.2.2: the escape sequences for the punctuation are the characters themselves. */
	C90_CHECK('\'' == "'"[0]);
	C90_CHECK('\"' == '"');
	C90_CHECK('\?' == '?');
	C90_CHECK('\\' == "\\"[0]);
	C90_CHECK('\\' != '/');

	/* 5.2.2: the seven alphabetic escape sequences denote different characters. */
	for (first = 0; first < 7; first++) {
		for (second = first + 1; second < 7; second++)
			C90_CHECK(escapes[first] != escapes[second]);
	}

	/* 5.2.2: none of the alphabetic escape sequences is the null character. */
	for (first = 0; first < 7; first++)
		C90_CHECK(escapes[first] != 0);

	/* 5.2.2: none of the alphabetic escape sequences is a graphic character of the basic set. */
	for (first = 0; first < 7; first++) {
		for (second = 0; basic_characters[second] != '\0'; second++)
			C90_CHECK(escapes[first] != basic_characters[second]);
	}

	/* 5.2.2: each alphabetic escape sequence fits in a char and is not negative. */
	for (first = 0; first < 7; first++) {
		C90_CHECK(escapes[first] > 0);
		C90_CHECK(escapes[first] <= 127);
	}
}
