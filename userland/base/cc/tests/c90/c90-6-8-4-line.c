/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: line control.
 *
 * Clauses: 6.8.4.
 */

#include "c90check.h"

/* A macro that expands to a line number written by the line directive below. */
#define NEW_LINE_NUMBER 700

/* A macro that expands to a file name written by the line directive below. */
#define NEW_FILE_NAME "renamed-by-macro.c"

/* Reports whether two NUL-terminated texts hold the same characters. */
static int same_text(const char *left, const char *right);

/* Checks that the line number counts the lines of the source. */
static void check_counting(void);

/* Checks the line directive that changes the number. */
static void check_line_number(void);

/* Checks the line directive that changes the number and the file name. */
static void check_file_name(void);

/* Checks the line directive whose operands are macros. */
static void check_macro_operands(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_counting();
	check_line_number();
	check_file_name();
	check_macro_operands();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-8-4-line");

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

/* Checks that the line number counts the lines of the source. */
static void
check_counting(void)
{
	int first;
	int second;
	int third;
	int before_span;
	int after_span;
	int total;

	/* Reads the line number on consecutive lines. */
	first = __LINE__;
	second = __LINE__;
	third = __LINE__;

	/* Reads the line number around a statement that spans three lines. */
	before_span = __LINE__;
	total = first +
		second +
		third;
	after_span = __LINE__;

	/* 6.8.4: the line number is that of the current source line, so consecutive lines count up by one. */
	C90_CHECK(second == first + 1);
	C90_CHECK(third == second + 1);
	C90_CHECK(after_span == before_span + 4);
	C90_CHECK(total > 0);
	C90_CHECK(first > 0);

	/* 6.8.4: the line number has type int, and the macro is an integer constant. */
	C90_CHECK(sizeof(__LINE__) == sizeof(int));
}

/* Checks the line directive that changes the number. */
static void
check_line_number(void)
{
	int before;
	int after;
	int following;

	/* Reads the line number before and after the directive. */
	before = __LINE__;
#line 100
	after = __LINE__;
	following = __LINE__;

	/* 6.8.4: the line directive sets the number of the next source line, and the numbers count on from it. */
	C90_CHECK(before > 0);
	C90_CHECK(after == 100);
	C90_CHECK(following == 101);
}

/* Checks the line directive that changes the number and the file name. */
static void
check_file_name(void)
{
	int line;
	const char *name;

	/* Reads the line number and the file name after a directive that sets both. */
#line 5000 "virtual-name.c"
	line = __LINE__;
	name = __FILE__;

	/* 6.8.4: the directive with a file name changes the presumed name of the source file and the line number. */
	C90_CHECK(line == 5000);
	C90_CHECK(same_text(name, "virtual-name.c"));
	C90_CHECK(sizeof(__FILE__) == sizeof("virtual-name.c"));

	/* 6.8.4: the name stays in force on the lines after, and the number keeps counting. */
	line = __LINE__;
	name = __FILE__;
	C90_CHECK(line > 5001);
	C90_CHECK(same_text(name, "virtual-name.c"));

	/* 6.8.4: a second directive with a number only changes the number and leaves the name. */
#line 77
	line = __LINE__;
	name = __FILE__;
	C90_CHECK(line == 77);
	C90_CHECK(same_text(name, "virtual-name.c"));
}

/* Checks the line directive whose operands are macros. */
static void
check_macro_operands(void)
{
	int line;
	const char *name;

	/* Reads the line number and the file name after a directive made of macros. */
#line NEW_LINE_NUMBER NEW_FILE_NAME
	line = __LINE__;
	name = __FILE__;

	/* 6.8.4: the tokens of the directive are macro-replaced before it is processed. */
	C90_CHECK(line == 700);
	C90_CHECK(same_text(name, "renamed-by-macro.c"));
}
