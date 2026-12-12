/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: predefined macro names.
 *
 * Clauses: 6.8.8.
 *
 * The date and the time of the translation vary, so only their form is
 * checked: the layout, the characters of each field and the ranges of the
 * numbers.  The file name is the name the translator was given, so only the
 * end of it is checked.
 */

#include "c90check.h"

/* The name of the source file as the translator was told it, which this program checks the end of. */
static const char *file_name = __FILE__;

/* The date of the translation, copied at the start of the program. */
static const char *date_text = __DATE__;

/* The time of the translation, copied at the start of the program. */
static const char *time_text = __TIME__;

/* The three-letter month names the date may begin with. */
static const char *const month_names[12] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/* Reports whether two NUL-terminated texts hold the same characters. */
static int same_text(const char *left, const char *right);

/* Reports the length of a NUL-terminated text. */
static int text_length(const char *text);

/* Reports whether a character is a decimal digit, using only the comparison of the values the standard guarantees. */
static int is_digit(char character);

/* Checks the macro that says the translator is a standard one. */
static void check_standard_macro(void);

/* Checks the form of the date. */
static void check_date(void);

/* Checks the form of the time. */
static void check_time(void);

/* Checks the line and the file name macros. */
static void check_line_and_file(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_standard_macro();
	check_date();
	check_time();
	check_line_and_file();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-8-8-predefined");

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

/* Reports the length of a NUL-terminated text. */
static int
text_length(
	const char *text)
{
	int length;

	/* Counts the characters before the terminator. */
	length = 0;
	while (text[length] != '\0')
		length++;

	/* Reports the length. */
	return length;
}

/* Reports whether a character is a decimal digit, using only the comparison of the values the standard guarantees. */
static int
is_digit(
	char character)
{
	/* Reports a digit when the character is between the characters for zero and nine. */
	if (character >= '0' && character <= '9')
		return 1;

	/* Reports that it is no digit. */
	return 0;
}

/* Checks the macro that says the translator is a standard one. */
static void
check_standard_macro(void)
{
	/* 6.8.8: the macro __STDC__ is the decimal constant 1 when the translator conforms to the standard. */
	C90_CHECK(__STDC__ == 1);
	C90_CHECK(sizeof(__STDC__) == sizeof(int));

	/* 6.8.8: the macro is usable in a conditional directive. */
#if __STDC__ == 1
	C90_CHECK(1);
#else
	C90_CHECK(0);
#endif
#ifdef __STDC__
	C90_CHECK(1);
#else
	C90_CHECK(0);
#endif
}

/* Checks the form of the date. */
static void
check_date(void)
{
	int index;
	int month;
	int found;
	int day;
	int year;

	/* Looks for the month name among the twelve and reads the day and the year. */
	found = 0;
	for (month = 0; month < 12; month++) {
		if (date_text[0] == month_names[month][0] &&
		    date_text[1] == month_names[month][1] &&
		    date_text[2] == month_names[month][2])
			found = 1;
	}
	day = (date_text[4] == ' ' ? 0 : date_text[4] - '0') * 10 + (date_text[5] - '0');
	year = (date_text[7] - '0') * 1000 + (date_text[8] - '0') * 100 +
	       (date_text[9] - '0') * 10 + (date_text[10] - '0');

	/* 6.8.8: the date is a string literal of the form Mmm dd yyyy, eleven characters long. */
	C90_CHECK(text_length(date_text) == 11);
	C90_CHECK(sizeof(__DATE__) == 12);
	C90_CHECK(same_text(date_text, __DATE__));

	/* 6.8.8: the month is one of the abbreviated names, with a capital letter and two small letters. */
	C90_CHECK(found == 1);

	/* 6.8.8: the day takes two columns and is padded with a space when it has one digit, and is from 1 to 31. */
	C90_CHECK(date_text[3] == ' ');
	C90_CHECK(date_text[4] == ' ' || is_digit(date_text[4]));
	C90_CHECK(is_digit(date_text[5]));
	C90_CHECK(day >= 1);
	C90_CHECK(day <= 31);

	/* 6.8.8: a space follows the day and the year has four digits. */
	C90_CHECK(date_text[6] == ' ');
	for (index = 7; index < 11; index++)
		C90_CHECK(is_digit(date_text[index]));
	C90_CHECK(year >= 1970);
	C90_CHECK(year <= 9999);
}

/* Checks the form of the time. */
static void
check_time(void)
{
	int hour;
	int minute;
	int second;
	int index;

	/* Reads the three numbers of the time. */
	hour = (time_text[0] - '0') * 10 + (time_text[1] - '0');
	minute = (time_text[3] - '0') * 10 + (time_text[4] - '0');
	second = (time_text[6] - '0') * 10 + (time_text[7] - '0');

	/* 6.8.8: the time is a string literal of the form hh:mm:ss, eight characters long. */
	C90_CHECK(text_length(time_text) == 8);
	C90_CHECK(sizeof(__TIME__) == 9);
	C90_CHECK(same_text(time_text, __TIME__));

	/* 6.8.8: the fields are two decimal digits each, separated by colons. */
	C90_CHECK(time_text[2] == ':');
	C90_CHECK(time_text[5] == ':');
	for (index = 0; index < 8; index++) {
		if (index == 2 || index == 5)
			continue;
		C90_CHECK(is_digit(time_text[index]));
	}

	/* 6.8.8: the numbers are in the ranges of a clock. */
	C90_CHECK(hour >= 0);
	C90_CHECK(hour <= 23);
	C90_CHECK(minute >= 0);
	C90_CHECK(minute <= 59);
	C90_CHECK(second >= 0);
	C90_CHECK(second <= 60);
}

/* Checks the line and the file name macros. */
static void
check_line_and_file(void)
{
	int line_here;
	int line_next;
	int length;
	const char *suffix;
	const char *expected;

	/* Reads the line number on two consecutive lines and the name of the file. */
	line_here = __LINE__;
	line_next = __LINE__;
	length = text_length(file_name);
	expected = "c90-6-8-8-predefined.c";
	suffix = file_name + length - text_length(expected);

	/* 6.8.8: the line number is an integer constant that is one more on the next line. */
	C90_CHECK(line_next == line_here + 1);
	C90_CHECK(line_here > 0);

	/* 6.8.8: the file name is a string literal that names the source file, so its end is the file's own name. */
	C90_CHECK(length >= text_length(expected));
	C90_CHECK(same_text(suffix, expected));
	C90_CHECK(sizeof(__FILE__) == length + 1);
}
