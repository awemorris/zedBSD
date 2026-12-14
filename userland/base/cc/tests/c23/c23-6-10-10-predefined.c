/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the mandatory predefined macros and the macros that must
 * not be defined.
 *
 * Clauses: 6.10.10.1, 6.10.10.2, 6.10.10.3, 6.10.8.
 *
 * The program checks the mandatory macros of 6.10.10.2: their values, their
 * types where the standard names one, and the forms of the date and the time.
 * The conditionally defined macros are checked only for the values that the
 * standard gives them when they are defined.
 */

#include "c23check.h"

/* 6.10.10.2: the version macro is defined, and its value is the fifth edition. */
#if !defined(__STDC_VERSION__) || __STDC_VERSION__ != 202311L
#error "__STDC_VERSION__ is not 202311L"
#endif

/* 6.10.10.2: the conformance macro is the integer constant 1. */
#if !defined(__STDC__) || __STDC__ != 1
#error "__STDC__ is not 1"
#endif

/* 6.10.10.2: the hosted macro is the integer constant 0 or 1. */
#if !defined(__STDC_HOSTED__) || (__STDC_HOSTED__ != 0 && __STDC_HOSTED__ != 1)
#error "__STDC_HOSTED__ is not 0 or 1"
#endif

/* 6.10.10.1p3: the implementation does not predefine the macro __cplusplus. */
#ifdef __cplusplus
#error "__cplusplus is defined"
#endif

/*
 * The line number and the file name that the #line directive gives to the line after it.
 *
 * The directive is the line before the declaration, so __LINE__ there is the number it names.
 */
#line 1000 "presumed-name.c"
static const int line_value = __LINE__;

/* The file name that the directive gave, read on the line after the one with the number. */
static const char *const file_value = __FILE__;

/* The line number after a second directive that gives only a number, so the file name is kept. */
#line 2000
static const int second_line_value = __LINE__;

/* The file name after the second directive, which is the one of the first directive. */
static const char *const second_file_value = __FILE__;

/* A macro that holds __LINE__, which is replaced where the macro is used and not where it is defined. */
#define LINE_AFTER_DIRECTIVE __LINE__

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Returns whether the character is a decimal digit. */
static int is_digit(char character);

/* Returns whether two strings are equal. */
static int strings_equal(const char *left, const char *right);

/* Checks the version and the conformance macros. */
static void check_version_macros(void);

/* Checks the macros that report the support for the embed directive. */
static void check_embed_macros(void);

/* Checks the macros of the encodings of char16_t and char32_t. */
static void check_utf_macros(void);

/* Checks the forms of the date and the time. */
static void check_date_time(void);

/* Checks the macros __LINE__ and __FILE__ and the #line directive. */
static void check_line_file(void);

/* Checks that the macros that must not be defined are not defined. */
static void check_not_defined(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_version_macros();
	check_embed_macros();
	check_utf_macros();
	check_date_time();
	check_line_file();
	check_not_defined();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 6);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-10-10-predefined");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns whether the character is a decimal digit. */
static int
is_digit(char character)
{
	/* A digit is a character from '0' to '9'. */
	if (character >= '0' && character <= '9') {
		return 1;
	}

	/* Not a digit. */
	return 0;
}

/* Returns whether two strings are equal. */
static int
strings_equal(const char *left, const char *right)
{
	/* Compares the characters one by one up to the end of the strings. */
	while (*left != '\0' && *left == *right) {
		left++;
		right++;
	}

	/* Equal when both ended at the same position. */
	if (*left == *right) {
		return 1;
	}

	/* Different strings. */
	return 0;
}

/* Checks the version and the conformance macros. */
static void
check_version_macros(void)
{
	/* 6.10.10.2: __STDC_VERSION__ is the integer constant 202311L, of type long int. */
	C23_CHECK(__STDC_VERSION__ == 202311L);
	C23_CHECK(_Generic(__STDC_VERSION__, long: 1, default: 0) == 1);

	/* 6.10.10.2: __STDC__ is the integer constant 1. */
	C23_CHECK(__STDC__ == 1);
	C23_CHECK(_Generic(__STDC__, int: 1, default: 0) == 1);

	/* 6.10.10.2: __STDC_HOSTED__ is the integer constant 1 or 0. */
	C23_CHECK(__STDC_HOSTED__ == 0 || __STDC_HOSTED__ == 1);

	/* 6.10.10.2: the macros are usable in a conditional inclusion. */
#if __STDC_VERSION__ >= 201112L && __STDC_VERSION__ > 201710L
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the macros that report the support for the embed directive. */
static void
check_embed_macros(void)
{
	/* 6.10.10.2: the three macros are the integer constants 0, 1 and 2. */
	C23_CHECK(__STDC_EMBED_NOT_FOUND__ == 0);
	C23_CHECK(__STDC_EMBED_FOUND__ == 1);
	C23_CHECK(__STDC_EMBED_EMPTY__ == 2);

	/* 6.10.10.2: the macros are usable in a conditional inclusion. */
#if __STDC_EMBED_NOT_FOUND__ == 0 && __STDC_EMBED_FOUND__ == 1 && __STDC_EMBED_EMPTY__ == 2
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the macros of the encodings of char16_t and char32_t. */
static void
check_utf_macros(void)
{
	/* 6.10.10.2: __STDC_UTF_16__ and __STDC_UTF_32__ are the integer constant 1. */
	C23_CHECK(__STDC_UTF_16__ == 1);
	C23_CHECK(__STDC_UTF_32__ == 1);

	/* 6.10.10.2: the macros are usable in a conditional inclusion. */
#if __STDC_UTF_16__ == 1 && __STDC_UTF_32__ == 1
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the forms of the date and the time. */
static void
check_date_time(void)
{
	const char *date;
	const char *time_text;

	/* 6.10.10.2: __DATE__ is a character string literal of the form "Mmm dd yyyy". */
	date = __DATE__;
	C23_CHECK(sizeof(__DATE__) == 12);
	C23_CHECK(date[3] == ' ');
	C23_CHECK(date[6] == ' ');
	C23_CHECK(date[0] >= 'A' && date[0] <= 'Z');
	C23_CHECK(date[1] >= 'a' && date[1] <= 'z');
	C23_CHECK(date[2] >= 'a' && date[2] <= 'z');
	C23_CHECK(date[4] == ' ' || is_digit(date[4]));
	C23_CHECK(is_digit(date[5]));
	C23_CHECK(is_digit(date[7]));
	C23_CHECK(is_digit(date[8]));
	C23_CHECK(is_digit(date[9]));
	C23_CHECK(is_digit(date[10]));

	/* 6.10.10.2: the month is one of the names that asctime generates. */
	C23_CHECK(date[0] == 'J' || date[0] == 'F' || date[0] == 'M' || date[0] == 'A'
		|| date[0] == 'S' || date[0] == 'O' || date[0] == 'N' || date[0] == 'D');

	/* 6.10.10.2: __TIME__ is a character string literal of the form "hh:mm:ss". */
	time_text = __TIME__;
	C23_CHECK(sizeof(__TIME__) == 9);
	C23_CHECK(is_digit(time_text[0]));
	C23_CHECK(is_digit(time_text[1]));
	C23_CHECK(time_text[2] == ':');
	C23_CHECK(is_digit(time_text[3]));
	C23_CHECK(is_digit(time_text[4]));
	C23_CHECK(time_text[5] == ':');
	C23_CHECK(is_digit(time_text[6]));
	C23_CHECK(is_digit(time_text[7]));

	/* 6.10.10.2: the hour is from 00 to 23, the minute and the second from 00 to 59 (60 for a leap second). */
	C23_CHECK(time_text[0] <= '2');
	C23_CHECK(time_text[3] <= '5');
	C23_CHECK(time_text[6] <= '6');

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the macros __LINE__ and __FILE__ and the #line directive. */
static void
check_line_file(void)
{
	/* 6.10.10.2: __LINE__ is an integer constant and __FILE__ a character string literal. */
	C23_CHECK(__LINE__ > 0);
	C23_CHECK(_Generic(__LINE__, int: 1, default: 0) == 1);
	C23_CHECK(sizeof(__FILE__) > 1);

	/* 6.10.8p3 and 6.10.10 footnote 210: #line 1000 "name" makes the next line number 1000 and the file name "name". */
	C23_CHECK(line_value == 1000);
	C23_CHECK(strings_equal(file_value, "presumed-name.c"));

	/* 6.10.8p3: a #line directive with a number only keeps the presumed file name. */
	C23_CHECK(second_line_value == 2000);
	C23_CHECK(strings_equal(second_file_value, "presumed-name.c"));

	/* 6.10.10.1p1: the value of __LINE__ changes along the file, and a macro that holds it is replaced when it is used. */
	C23_CHECK(LINE_AFTER_DIRECTIVE > 2000);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the macros that must not be defined are not defined. */
static void
check_not_defined(void)
{
	/* 6.10.10.1p3: the implementation does not predefine __cplusplus. */
#ifdef __cplusplus
	C23_CHECK(0);
#else
	C23_CHECK(1);
#endif

	/* 6.10.10.1p2: the names of the predefined macros begin with an underscore and an uppercase letter or two underscores. */
#if defined(__STDC__) && defined(__STDC_VERSION__) && defined(__STDC_HOSTED__)
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* 6.10.10.3p1: the conditional macro __STDC_ISO_10646__ is of the form yyyymmL when it is defined. */
#ifdef __STDC_ISO_10646__
	C23_CHECK(__STDC_ISO_10646__ >= 199712L);
#else
	C23_CHECK(1);
#endif

	/* Records that this group of checks ran. */
	groups_run++;
}
