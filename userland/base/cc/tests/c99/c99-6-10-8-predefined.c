/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: predefined macro names.
 *
 * Clauses: 6.10.8.
 *
 * Values referenced: __STDC_VERSION__ is 199901L for the 1999 standard, as
 * the checks of the version say.  This implementation is hosted, so
 * __STDC_HOSTED__ is 1.  The date is "Mmm dd yyyy" with a space in place of
 * a leading zero of the day, and the time is "hh:mm:ss".  The checks of
 * __DATE__ and __TIME__ look at the form, because the value is the time of
 * the translation.
 *
 * The #line directives sit at the end of the program, because they change
 * the line number and the name of the file that follow.
 */

#include "c99check.h"

/* The date of translation seen at the top of the file, which must be the date seen everywhere else. */
static const char top_date[] = __DATE__;

/* The time of translation seen at the top of the file. */
static const char top_time[] = __TIME__;

/* Checks the macros that give the version of the standard and the kind of implementation. */
static void check_standard_macros(void);

/* Checks the form of the date and of the time of translation. */
static void check_date_and_time(void);

/* Checks the macros that follow the source: the line and the file name. */
static void check_line_and_file(void);

/* Checks the macros that an implementation may or may not define. */
static void check_optional_macros(void);

/* Checks the effect of the line directive on the line number and the file name. */
static void check_line_directive(void);

/* Compares two texts and returns 1 when they are the same. */
static int same_text(const char *left, const char *right);

/* Returns 1 when the text ends with the suffix. */
static int ends_with(const char *text, const char *suffix);

/* Returns the length of a text. */
static int text_length(const char *text);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_standard_macros();
	check_date_and_time();
	check_line_and_file();
	check_optional_macros();
	check_line_directive();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-10-8-predefined");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the macros that give the version of the standard and the kind of implementation. */
static void
check_standard_macros(void)
{
	/* 6.10.8p1: __STDC__ is the integer constant 1 when the implementation conforms to the standard. */
	C99_CHECK(__STDC__ == 1);

	/* 6.10.8p1: __STDC_VERSION__ is the integer constant 199901L for the standard of 1999. */
	C99_CHECK(__STDC_VERSION__ == 199901L);
	C99_CHECK(sizeof(__STDC_VERSION__) == sizeof(long));

	/* 6.10.8p1: __STDC_HOSTED__ is 1 for a hosted implementation, which has the library. */
	C99_CHECK(__STDC_HOSTED__ == 1);

	/* 6.10.1 and 6.10.8: the macros can be tested by the preprocessor as integer constants, and they are defined. */
#if !defined(__STDC__) || !defined(__STDC_VERSION__) || !defined(__STDC_HOSTED__)
	C99_CHECK(0);
#else
	C99_CHECK(1);
#endif
#if __STDC_VERSION__ >= 199901L && __STDC_VERSION__ < 200000L
	C99_CHECK(1);
#else
	C99_CHECK(0);
#endif
#if __STDC__ && __STDC_HOSTED__
	C99_CHECK(1);
#else
	C99_CHECK(0);
#endif
}

/* Checks the form of the date and of the time of translation. */
static void
check_date_and_time(void)
{
	static const char *const months[12] = {
		"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
	};
	const char *date;
	const char *time_text;
	int month_known;
	int i;
	int day;
	int hours;
	int minutes;
	int seconds;

	/* Takes the texts, which are string literals. */
	date = __DATE__;
	time_text = __TIME__;

	/* 6.10.8p1: the date is a string literal of the form "Mmm dd yyyy", eleven characters. */
	C99_CHECK(sizeof(__DATE__) == 12);
	C99_CHECK(date[3] == ' ');
	C99_CHECK(date[6] == ' ');
	C99_CHECK(date[7] >= '0' && date[7] <= '9');
	C99_CHECK(date[8] >= '0' && date[8] <= '9');
	C99_CHECK(date[9] >= '0' && date[9] <= '9');
	C99_CHECK(date[10] >= '0' && date[10] <= '9');
	C99_CHECK(date[11] == '\0');

	/* 6.10.8p1: the month is one of the abbreviations of the names of the months of asctime. */
	month_known = 0;
	for (i = 0; i < 12; i++) {
		if (date[0] == months[i][0] && date[1] == months[i][1] && date[2] == months[i][2])
			month_known = 1;
	}
	C99_CHECK(month_known == 1);

	/* 6.10.8p1: the first character of the day is a space if the day is less than 10. */
	C99_CHECK(date[4] == ' ' || (date[4] >= '1' && date[4] <= '3'));
	C99_CHECK(date[5] >= '0' && date[5] <= '9');
	day = (date[4] == ' ' ? 0 : date[4] - '0') * 10 + (date[5] - '0');
	C99_CHECK(day >= 1 && day <= 31);

	/* 6.10.8p1: the time is a string literal of the form "hh:mm:ss", eight characters. */
	C99_CHECK(sizeof(__TIME__) == 9);
	C99_CHECK(time_text[2] == ':');
	C99_CHECK(time_text[5] == ':');
	C99_CHECK(time_text[8] == '\0');
	hours = (time_text[0] - '0') * 10 + (time_text[1] - '0');
	minutes = (time_text[3] - '0') * 10 + (time_text[4] - '0');
	seconds = (time_text[6] - '0') * 10 + (time_text[7] - '0');
	C99_CHECK(hours >= 0 && hours <= 23);
	C99_CHECK(minutes >= 0 && minutes <= 59);
	C99_CHECK(seconds >= 0 && seconds <= 60);

	/* 6.10.8p1: the date and the time are those of the translation of the unit, so every use gives the same text. */
	C99_CHECK(same_text(date, top_date));
	C99_CHECK(!same_text(date, "Xxx  1 1900"));
	C99_CHECK(!same_text(time_text, "99:99:99"));
	C99_CHECK(same_text(time_text, top_time));
	C99_CHECK(text_length(top_date) == 11);
	C99_CHECK(text_length(top_time) == 8);
}

/* Checks the macros that follow the source: the line and the file name. */
static void
check_line_and_file(void)
{
	int first;
	int second;
	const char *name;

	/* 6.10.8p1: __LINE__ is an integer constant, the presumed line number of the current source line. */
	first = __LINE__;
	second = __LINE__;
	C99_CHECK(second == first + 1);
	C99_CHECK(sizeof(__LINE__) == sizeof(int));
	C99_CHECK(__LINE__ > 100);

	/* 6.10.8p1: __FILE__ is a string literal, the presumed name of the source file. */
	name = __FILE__;
	C99_CHECK(name[0] != '\0');
	C99_CHECK(sizeof(__FILE__) >= sizeof("c99-6-10-8-predefined.c"));

	/* Implementation: the name is the path given to the compiler, which ends with the name of this file. */
	C99_CHECK(ends_with(name, "c99-6-10-8-predefined.c"));
	C99_CHECK(!ends_with(name, "c99-6-10-8-other.c"));
	C99_CHECK(!ends_with("c", "c99-6-10-8-predefined.c"));
}

/* Checks the macros that an implementation may or may not define. */
static void
check_optional_macros(void)
{
	/* Each check below is compiled only when the macro is defined. */

	/* 6.10.8p2: __STDC_IEC_559__ is 1 when the floating types follow Annex F. */
#ifdef __STDC_IEC_559__
	C99_CHECK(__STDC_IEC_559__ == 1);
#endif

	/* 6.10.8p2: __STDC_IEC_559_COMPLEX__ is 1 when the complex arithmetic follows Annex G. */
#ifdef __STDC_IEC_559_COMPLEX__
	C99_CHECK(__STDC_IEC_559_COMPLEX__ == 1);
#endif

	/* 6.10.8p2: __STDC_ISO_10646__ has the form yyyymmL, a year and a month. */
#ifdef __STDC_ISO_10646__
	C99_CHECK(__STDC_ISO_10646__ % 100 >= 1);
	C99_CHECK(__STDC_ISO_10646__ % 100 <= 12);
	C99_CHECK(__STDC_ISO_10646__ / 100 >= 1993);
#endif
}

/* Checks the effect of the line directive on the line number and the file name. */
static void
check_line_directive(void)
{
	int first;
	int second;
	const char *name;

	/* 6.10.4p3: the line after the directive has the number the directive gives, and the next line the following one. */
#line 1000
	first = __LINE__;
	second = __LINE__;
	C99_CHECK(first == 1000);
	C99_CHECK(second == 1001);

	/* 6.10.4p4: the directive with a string literal changes the presumed name of the file as well. */
#line 2000 "renamed-file.c"
	name = __FILE__;
	C99_CHECK(same_text(name, "renamed-file.c"));
	C99_CHECK(__LINE__ == 2002);
}

/* Compares two texts and returns 1 when they are the same. */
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

	/* The texts are the same when both ended at the same place. */
	if (*left == *right)
		return 1;

	/* The texts differ. */
	return 0;
}

/* Returns 1 when the text ends with the suffix. */
static int
ends_with(
	const char *text,
	const char *suffix)
{
	int text_size;
	int suffix_size;

	/* Measures both texts. */
	text_size = text_length(text);
	suffix_size = text_length(suffix);

	/* A shorter text cannot end with a longer suffix. */
	if (text_size < suffix_size)
		return 0;

	/* Compares the last characters of the text with the suffix. */
	return same_text(text + (text_size - suffix_size), suffix);
}

/* Returns the length of a text. */
static int
text_length(
	const char *text)
{
	int length;

	/* Counts the characters before the terminating null character. */
	length = 0;
	while (text[length] != '\0')
		length++;

	/* Hands over the length. */
	return length;
}
