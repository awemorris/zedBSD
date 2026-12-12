/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the hosted environment (second unit).
 *
 * Clauses: 5.1.2.2, 6.7.
 *
 * This unit has no main; the first unit calls the functions defined here.
 */

/* Checks the arguments of main from this translation unit; returns the failures. */
int c90_main_check_arguments(int count, char **vector);

/* Gives a value that only this translation unit knows. */
int c90_main_second_value(void);

/*
 * Counts the failures of the argument vector as seen from this unit.
 */
int
c90_main_check_arguments(
	int count,
	char **vector)
{
	int failures;

	/* Starts with no failure found. */
	failures = 0;

	/* 5.1.2.2.1: the argument count matches the two arguments the program was given. */
	if (count != 3)
		failures++;

	/* 5.1.2.2.1: the vector ends with a null pointer. */
	if (vector[count] != 0)
		failures++;

	/* 5.1.2.2.1: the first argument is the letter o, which the first unit restored. */
	if (vector[1][0] != 'o')
		failures++;

	/* Reports how many conditions failed. */
	return failures;
}

/*
 * Gives a value that only this translation unit knows.
 */
int
c90_main_second_value(void)
{
	/* Reports the value the first unit expects. */
	return 4321;
}
