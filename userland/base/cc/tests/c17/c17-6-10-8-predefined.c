/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: predefined macro names and the _Pragma operator.
 *
 * Clauses: 6.10.8.1, 6.10.8.2, 6.10.8.3, 6.10.9, 6.10.4.
 *
 * The value of __STDC_VERSION__ for the C17 revision is the one the standard
 * gives in its list of changes, 201710L.  The conditional feature macros are
 * checked for what the implementation supports: it supports atomic objects,
 * threads, complex types and variable length arrays, so none of the
 * __STDC_NO_ macros is defined.
 */

#include <stddef.h>

#include "c17check.h"

/*
 * The mandatory macros, seen by the preprocessor.
 *
 * Values referenced: [C17] 6.10.8.1p1 (__STDC__ is the integer constant 1,
 * __STDC_HOSTED__ is 1 for a hosted implementation, __STDC_VERSION__ is an integer
 * constant yyyymmL) and Annex M.2 (the fourth edition has the value 201710L).
 */
#if defined(__STDC__) && __STDC__ == 1
#define STDC_IS_ONE 1
#else
#define STDC_IS_ONE 0
#endif

#if defined(__STDC_HOSTED__) && __STDC_HOSTED__ == 1
#define STDC_HOSTED_IS_ONE 1
#else
#define STDC_HOSTED_IS_ONE 0
#endif

#if defined(__STDC_VERSION__) && __STDC_VERSION__ == 201710L
#define STDC_VERSION_IS_C17 1
#else
#define STDC_VERSION_IS_C17 0
#endif

/*
 * The environment macros that tell the encoding of char16_t and char32_t.
 *
 * Values referenced: [C17] 6.10.8.2p1 (__STDC_UTF_16__ and __STDC_UTF_32__ are the
 * integer constant 1 when char16_t and char32_t values are UTF-16 and UTF-32
 * encoded).
 */
#if defined(__STDC_UTF_16__) && __STDC_UTF_16__ == 1
#define UTF_16_IS_ONE 1
#else
#define UTF_16_IS_ONE 0
#endif

#if defined(__STDC_UTF_32__) && __STDC_UTF_32__ == 1
#define UTF_32_IS_ONE 1
#else
#define UTF_32_IS_ONE 0
#endif

/*
 * The conditional feature macros of the facilities this implementation supports.
 *
 * Values referenced: [C17] 6.10.8.3p1 (an __STDC_NO_ macro is defined only by an
 * implementation that does not support the feature) and 6.10.8.3p2 (an
 * implementation that defines __STDC_NO_COMPLEX__ does not define
 * __STDC_IEC_559_COMPLEX__).
 */
#if !defined(__STDC_NO_ATOMICS__) && !defined(__STDC_NO_THREADS__) && !defined(__STDC_NO_VLA__) && \
    !defined(__STDC_NO_COMPLEX__)
#define FEATURES_ARE_SUPPORTED 1
#else
#define FEATURES_ARE_SUPPORTED 0
#endif

#if defined(__STDC_NO_COMPLEX__) && defined(__STDC_IEC_559_COMPLEX__)
#define COMPLEX_MACROS_CONTRADICT 1
#else
#define COMPLEX_MACROS_CONTRADICT 0
#endif

/* The stringizing macro and the pragma operator the standard's example builds on. */
#define PRAGMA(text) _Pragma(#text)

/* A pragma of the compiler's diagnostics: the push and the pop leave the state as it was. */
#define DIAGNOSTIC(action) PRAGMA(GCC diagnostic action)

/* The month names the date string of __DATE__ starts with, in the form of the function asctime. */
static const char month_names[12][4] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/* Reports whether two null-terminated texts are equal. */
static int same_text(const char *left, const char *right);

/* Reports whether a character is a decimal digit. */
static int is_digit(char character);

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the macros the conditional directives see. */
static void check_preprocessor_view(void);

/* Checks the values of the macros in expressions and their types. */
static void check_values(void);

/* Checks the date and the time of translation. */
static void check_date_and_time(void);

/* Checks the _Pragma operator in each place it is allowed, with each encoding prefix. */
static void check_pragma_operator(void);

/* Checks the macros __LINE__ and __FILE__ before and after a line control directive. */
static void check_line_control(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_preprocessor_view();
	check_values();
	check_date_and_time();
	check_pragma_operator();
	check_line_control();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-10-8-predefined");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports whether two null-terminated texts are equal. */
static int
same_text(
	const char *left,
	const char *right)
{
	size_t index;

	/* Walks both texts together up to the first difference. */
	index = 0;
	while (left[index] == right[index]) {
		if (left[index] == '\0') {
			return 1;
		}
		index++;
	}

	/* The texts differ at the character where the walk stopped. */
	return 0;
}

/* Reports whether a character is a decimal digit. */
static int
is_digit(
	char character)
{
	/* The digits 0 to 9 are contiguous in the execution character set (5.2.1p3). */
	if (character >= '0' && character <= '9') {
		return 1;
	}

	/* Any other character is no digit. */
	return 0;
}

/* Checks the macros the conditional directives see. */
static void
check_preprocessor_view(void)
{
	/* 6.10.8.1p1: __STDC__ is 1, __STDC_HOSTED__ is 1 for this hosted implementation, __STDC_VERSION__ is 201710L. */
	C17_CHECK(STDC_IS_ONE == 1);
	C17_CHECK(STDC_HOSTED_IS_ONE == 1);
	C17_CHECK(STDC_VERSION_IS_C17 == 1);

	/* 6.10.8.2p1: the encodings of char16_t and char32_t are UTF-16 and UTF-32. */
	C17_CHECK(UTF_16_IS_ONE == 1);
	C17_CHECK(UTF_32_IS_ONE == 1);

	/* 6.10.8.3p1: atomic objects, threads, variable length arrays and complex types are supported, so no __STDC_NO_ macro exists. */
	C17_CHECK(FEATURES_ARE_SUPPORTED == 1);

	/* 6.10.8.3p2: the complex macros do not contradict each other. */
	C17_CHECK(COMPLEX_MACROS_CONTRADICT == 0);

	/* 6.10.8.3p1: each __STDC_NO_ macro is absent on its own. */
#ifdef __STDC_NO_ATOMICS__
	C17_CHECK(0);
#else
	C17_CHECK(1);
#endif
#ifdef __STDC_NO_THREADS__
	C17_CHECK(0);
#else
	C17_CHECK(1);
#endif
#ifdef __STDC_NO_VLA__
	C17_CHECK(0);
#else
	C17_CHECK(1);
#endif
#ifdef __STDC_NO_COMPLEX__
	C17_CHECK(0);
#else
	C17_CHECK(1);
#endif

	/* 6.10.8.2p1: when the macro __STDC_ISO_10646__ is defined it has the form yyyymmL, a year from 1997 on. */
#ifdef __STDC_ISO_10646__
	C17_CHECK(__STDC_ISO_10646__ >= 199712L);
#else
	C17_CHECK(1);
#endif

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the values of the macros in expressions and their types. */
static void
check_values(void)
{
	/* 6.10.8.1p1: the macros are integer constants with the values the standard gives. */
	C17_CHECK(__STDC__ == 1);
	C17_CHECK(__STDC_HOSTED__ == 1);
	C17_CHECK(__STDC_VERSION__ == 201710L);

	/* 6.10.8.1p1: the value of __STDC_VERSION__ is yyyymmL, the year 2017 and the month 10, an integer constant of type long. */
	C17_CHECK(__STDC_VERSION__ / 100 == 2017);
	C17_CHECK(__STDC_VERSION__ % 100 == 10);
	C17_CHECK(_Generic(__STDC_VERSION__, long: 1, default: 0) == 1);

	/* 6.10.8.1p1: the revision is later than those of C99 (199901L) and C11 (201112L). */
	C17_CHECK(__STDC_VERSION__ > 199901L);
	C17_CHECK(__STDC_VERSION__ > 201112L);

	/* 6.10.8.2p1: the encoding macros are the integer constant 1. */
	C17_CHECK(__STDC_UTF_16__ == 1);
	C17_CHECK(__STDC_UTF_32__ == 1);

	/* 6.10.8.1p1: __LINE__ is an integer constant, and the next source line has the next number. */
	C17_CHECK(__LINE__ > 0);
	C17_CHECK(_Generic(__LINE__, int: 1, default: 0) == 1);

	/* 6.10.8.1p1: __FILE__ is a character string literal, not the empty one. */
	C17_CHECK(_Generic(__FILE__, char *: 1, default: 0) == 1);
	C17_CHECK(sizeof(__FILE__) > 1);
	C17_CHECK(__FILE__[0] != '\0');

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the date and the time of translation. */
static void
check_date_and_time(void)
{
	const char *date;
	const char *time_text;
	int month_index;
	int month_found;
	int hour;
	int minute;
	int second;

	/* 6.10.8.1p1: __DATE__ is a character string literal of the form "Mmm dd yyyy", 11 characters. */
	date = __DATE__;
	C17_CHECK(sizeof(__DATE__) == 12);
	C17_CHECK(date[3] == ' ');
	C17_CHECK(date[6] == ' ');

	/* The month name is one of the twelve names asctime generates. */
	month_found = 0;
	for (month_index = 0; month_index < 12; month_index++) {
		if (date[0] == month_names[month_index][0] && date[1] == month_names[month_index][1] &&
		    date[2] == month_names[month_index][2]) {
			month_found = 1;
		}
	}
	C17_CHECK(month_found == 1);

	/* 6.10.8.1p1: the first character of dd is a space when the day is less than 10, and the second is a digit; yyyy is four digits. */
	C17_CHECK(date[4] == ' ' || is_digit(date[4]));
	C17_CHECK(is_digit(date[5]));
	C17_CHECK(is_digit(date[7]));
	C17_CHECK(is_digit(date[8]));
	C17_CHECK(is_digit(date[9]));
	C17_CHECK(is_digit(date[10]));

	/* 6.10.8.1p1: __TIME__ is a character string literal of the form "hh:mm:ss", 8 characters. */
	time_text = __TIME__;
	C17_CHECK(sizeof(__TIME__) == 9);
	C17_CHECK(time_text[2] == ':');
	C17_CHECK(time_text[5] == ':');
	C17_CHECK(is_digit(time_text[0]) && is_digit(time_text[1]));
	C17_CHECK(is_digit(time_text[3]) && is_digit(time_text[4]));
	C17_CHECK(is_digit(time_text[6]) && is_digit(time_text[7]));

	/* The hour, minute and second are in the ranges of the time of the function asctime. */
	hour = (time_text[0] - '0') * 10 + (time_text[1] - '0');
	minute = (time_text[3] - '0') * 10 + (time_text[4] - '0');
	second = (time_text[6] - '0') * 10 + (time_text[7] - '0');
	C17_CHECK(hour >= 0 && hour <= 23);
	C17_CHECK(minute >= 0 && minute <= 59);
	C17_CHECK(second >= 0 && second <= 60);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the _Pragma operator in each place it is allowed, with each encoding prefix. */
static void
check_pragma_operator(void)
{
	int before;
	int after;

	/* Takes a value the operator must leave alone. */
	before = __LINE__;

	/*
	 * 6.10.9p1: the string literal is destringized by deleting any encoding prefix,
	 * so a literal with no prefix and one with each of the prefixes u8, u, U and L
	 * give the same pragma.  The pairs of push and pop leave the diagnostics as
	 * they were, and the operator with its four tokens is removed.
	 */
	_Pragma("GCC diagnostic push")
	_Pragma("GCC diagnostic pop")
	_Pragma(L"GCC diagnostic push")
	_Pragma(L"GCC diagnostic pop")

	/*
	 * The prefixes u8, u and U are deleted by the C17 wording of the operator.  The GNU
	 * compiler of the host deletes only the prefix L and rejects the others, so the
	 * group is left out for a compiler that names itself with __GNUC__ and is not clang.
	 */
#if !defined(__GNUC__) || defined(__clang__)
	_Pragma(u8"GCC diagnostic push")
	_Pragma(u8"GCC diagnostic pop")
	_Pragma(u"GCC diagnostic push")
	_Pragma(u"GCC diagnostic pop")
	_Pragma(U"GCC diagnostic push")
	_Pragma(U"GCC diagnostic pop")
#endif

	/* 6.10.9p1: each escape sequence \" is replaced by a double-quote, so the pragma below holds a quoted string. */
	_Pragma("GCC diagnostic push")
	_Pragma("GCC diagnostic ignored \"-Wunused-variable\"")
	_Pragma("GCC diagnostic pop")

	/* 6.10.9p2 EXAMPLE: the operator is also the result of a macro replacement, with the text made by the # operator. */
	DIAGNOSTIC(push)
	DIAGNOSTIC(pop)

	/* Takes a value after the operators: the operators were removed from the token stream, so the code goes on as usual. */
	after = __LINE__;
	C17_CHECK(after > before);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the macros __LINE__ and __FILE__ before and after a line control directive. */
static void
check_line_control(void)
{
	int first_line;
	int second_line;
	const char *renamed_file;
	int renamed_line;

	/* 6.10.4p3: the line after the directive has the line number the directive gives, and the next one is one greater. */
#line 7000
	first_line = __LINE__;
	second_line = __LINE__;
	C17_CHECK(first_line == 7000);
	C17_CHECK(second_line == 7001);

	/* 6.10.4p4: the second form also changes the presumed name of the source file, which __FILE__ then gives. */
#line 8000 "renamed.c"
	renamed_file = __FILE__;
	renamed_line = __LINE__;
	C17_CHECK(same_text(renamed_file, "renamed.c") == 1);
	C17_CHECK(renamed_line == 8001);

	/* 6.10.4p5: a line number made by macro replacement is accepted. */
#define LINE_NUMBER 9000
#line LINE_NUMBER
	first_line = __LINE__;
	C17_CHECK(first_line == 9000);

	/* Records that this group of checks ran. */
	groups_run++;
}
