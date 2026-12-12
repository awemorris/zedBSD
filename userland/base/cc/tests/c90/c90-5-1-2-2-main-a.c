/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the hosted environment: main's arguments and status (first unit).
 *
 * Clauses: 5.1.2.2, 6.7.
 *
 * The program is run with the two arguments "one" and "two".  The second
 * unit checks the same arguments from another translation unit.
 */

#include "c90check.h"

/* Checks the arguments of main from the second translation unit; defined there, returns the failures. */
int c90_main_check_arguments(int count, char **vector);

/* Gives a value that only the second translation unit knows. */
int c90_main_second_value(void);

/* Reports whether two NUL-terminated texts hold the same characters. */
static int same_text(const char *left, const char *right);

/*
 * Runs the checks of this program.
 */
int
main(
	int argc,
	char *argv[])
{
	int status;
	int failures;
	int value;
	int count;
	char *first;

	/* Remembers the argument count before the program changes its parameters. */
	count = argc;

	/* 5.1.2.2.1: the program is started with two arguments after the program name. */
	C90_CHECK(argc == 3);

	/* 5.1.2.2.1: the argument count is not negative. */
	C90_CHECK(argc >= 0);

	/* 5.1.2.2.1: argv[argc] is a null pointer. */
	C90_CHECK(argv[argc] == 0);

	/* 5.1.2.2.1: argv[0] is the program name, which the zedBSD host always supplies (the null character is allowed only when the host has none). */
	C90_CHECK(argv[0] != 0);
	C90_CHECK(argv[0][0] != '\0');

	/* 5.1.2.2.1: the following elements are the arguments in the order given. */
	C90_CHECK(same_text(argv[1], "one"));
	C90_CHECK(same_text(argv[2], "two"));

	/* 5.1.2.2.1: the strings of the argument vector are modifiable. */
	argv[1][0] = 'O';
	C90_CHECK(same_text(argv[1], "One"));
	argv[1][0] = 'o';

	/* 5.1.2.2.1: the parameters argc and argv are modifiable, and the vector's elements too. */
	argc = argc - 1;
	argv = argv + 1;
	C90_CHECK(argc == 2);
	C90_CHECK(same_text(argv[0], "one"));
	C90_CHECK(argv[argc] == 0);
	first = argv[0];
	argv[0] = argv[1];
	C90_CHECK(same_text(argv[0], "two"));
	argv[0] = first;

	/* 6.7: the other translation unit sees the same arguments and reports no failure. */
	failures = c90_main_check_arguments(count, argv - 1);
	C90_CHECK(failures == 0);

	/* 6.7: a function with external linkage defined in the other unit is called from here. */
	value = c90_main_second_value();
	C90_CHECK(value == 4321);

	/* Reports the checks of this program. */
	status = c90_finish("c90-5-1-2-2-main");

	/* 5.1.2.2.3: the value returned from main is the exit status the host sees. */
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
