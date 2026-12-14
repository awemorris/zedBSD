/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: function declarators with an empty parameter list, a
 * parameter list that is only an ellipsis, a one-argument va_start, and
 * parameters without a name in a definition.
 *
 * Clauses: 6.7.7.4, 6.9.2, 7.16.1.4.
 *
 * Every function that the examples of 6.7.7.4 name is defined and called, so
 * that the call and the type are both checked.
 */

#include <stdarg.h>
#include "c23check.h"

/* EXAMPLE 1: f has no parameters, fip has no parameters and returns a pointer to int, pfi points to a function with no parameters. */
int f(void), *fip(), (*pfi)();

/* An integer returned through the pointer of fip. */
static int pointed_integer = 21;

/* EXAMPLE 3: a function returning a pointer to a function that takes an int and more arguments. */
int (*fpfi(int (*)(long), int))(int, ...);

/* EXAMPLE 2: an array of three pointers to functions that take two pointers to int. */
int (*apfi[3])(int *x, int *y);

/* A function declared with an empty parameter list, which is the same as (void). */
static int empty_list();

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Returns the sum of the integers of its variable arguments, which end with the first 0. */
static int sum_until_zero(...);

/* Returns the sum of the first two integers after the named one, to use the two-argument va_start. */
static int sum_two_after(int count, ...);

/* Returns the sum of the integers of its variable arguments in a function with the two-argument va_start whose second argument is not a parameter. */
static int sum_with_extra_argument(...);

/* Returns the first and the third parameter added, the second one has no name. */
static int skip_middle(int first, int, int third);

/* A function whose every parameter has no name. */
static int constant_seven(int, double, const char *);

/* A function for the first parameter of fpfi that takes a long. */
static int take_long(long value);

/* A function that takes an int and more arguments, returned by fpfi. */
static int take_int_and_more(int first, ...);

/* A function for the first element of apfi. */
static int add_pointers(int *x, int *y);

/* A function for the second element of apfi. */
static int subtract_pointers(int *x, int *y);

/* EXAMPLE 4: adds a scalar to every element of a two-dimensional array with a variably modified parameter. */
static void addscalar(int n, int m, double a[n][n * m + 300], double x);

/* EXAMPLE 5: functions with the compatible declarations of maximum. */
static double maximum(int n, int m, double a[n][m]);
static double maximum(int n, int m, double a[*][*]);
static double maximum(int n, int m, double a[][*]);
static double maximum(int n, int m, double a[][m]);

/* EXAMPLE 5: the compatible declarations of a function with a restrict parameter. */
static double first_of_rows(double (*restrict a)[5]);
static double first_of_rows(double a[restrict][5]);
static double first_of_rows(double a[restrict 3][5]);
static double first_of_rows(double a[restrict static 3][5]);

/* Checks the empty parameter list. */
static void check_empty_list(void);

/* Checks the ellipsis without a named parameter and the va_start with one argument. */
static void check_ellipsis(void);

/* Checks the parameters without a name. */
static void check_unnamed_parameters(void);

/* Checks the examples of the declarators. */
static void check_examples(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_empty_list();
	check_ellipsis();
	check_unnamed_parameters();
	check_examples();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-7-4-function-declarators");

	/* Ends with the status of the checks. */
	return status;
}

/* EXAMPLE 1: the function with no parameters. */
int
f(void)
{
	/* The value that identifies this function. */
	return 5;
}

/* EXAMPLE 1: the function with no parameters that returns a pointer to int. */
int *
fip()
{
	/* The address of the integer. */
	return &pointed_integer;
}

/* A function declared with an empty parameter list, which is the same as (void). */
static int
empty_list()
{
	/* The value that identifies this function. */
	return 11;
}

/* Returns the sum of the integers of its variable arguments, which end with the first 0. */
static int
sum_until_zero(...)
{
	va_list arguments;
	int total;
	int value;

	/* 7.16.1.4p1: va_start with only the list is valid when the function has no named parameter. */
	va_start(arguments);

	/* Adds the integers until the terminating 0. */
	total = 0;
	value = va_arg(arguments, int);
	while (value != 0) {
		total += value;
		value = va_arg(arguments, int);
	}
	va_end(arguments);

	/* The sum of the integers before the 0. */
	return total;
}

/* Returns the sum of the first two integers after the named one, to use the two-argument va_start. */
static int
sum_two_after(int count, ...)
{
	va_list arguments;
	int first;
	int second;

	/* 7.16.1.4p4: va_start with the last named parameter is valid as before. */
	va_start(arguments, count);
	first = va_arg(arguments, int);
	second = va_arg(arguments, int);
	va_end(arguments);

	/* The count is added to show the named parameter. */
	return count + first + second;
}

/* Returns the sum of the integers of its variable arguments in a function with the two-argument va_start whose second argument is not a parameter. */
static int
sum_with_extra_argument(...)
{
	va_list arguments;
	int total;
	int value;

	/* 7.16.1.4p4: the second and later arguments of va_start are not used, so any tokens are valid. */
	va_start(arguments, 0);

	/* Adds the integers until the terminating 0. */
	total = 0;
	value = va_arg(arguments, int);
	while (value != 0) {
		total += value;
		value = va_arg(arguments, int);
	}
	va_end(arguments);

	/* The sum of the integers before the 0. */
	return total;
}

/* Returns the first and the third parameter added, the second one has no name. */
static int
skip_middle(int first, int, int third)
{
	/* The unnamed middle parameter is not used. */
	return first + third;
}

/* A function whose every parameter has no name. */
static int
constant_seven(int, double, const char *)
{
	/* The value that identifies this function. */
	return 7;
}

/* A function for the first parameter of fpfi that takes a long. */
static int
take_long(long value)
{
	/* The value is returned as an int. */
	return (int)value;
}

/* A function that takes an int and more arguments, returned by fpfi. */
static int
take_int_and_more(int first, ...)
{
	va_list arguments;
	int second;

	/* Reads the one more argument. */
	va_start(arguments, first);
	second = va_arg(arguments, int);
	va_end(arguments);

	/* The two integers added. */
	return first + second;
}

/* The function fpfi of EXAMPLE 3: returns take_int_and_more, after calling the first argument. */
int (*fpfi(int (*callback)(long), int value))(int, ...)
{
	/* The callback is called to show that the pointer to a function parameter works. */
	if (callback(value) != value) {
		return nullptr;
	}

	/* The function that takes an int and more arguments. */
	return take_int_and_more;
}

/* A function for the first element of apfi. */
static int
add_pointers(int *x, int *y)
{
	/* The sum of the two integers. */
	return *x + *y;
}

/* A function for the second element of apfi. */
static int
subtract_pointers(int *x, int *y)
{
	/* The difference of the two integers. */
	return *x - *y;
}

/* EXAMPLE 4: adds a scalar to every element of a two-dimensional array with a variably modified parameter. */
static void
addscalar(int n, int m, double a[n][n * m + 300], double x)
{
	int i;
	int j;
	int k;

	/* Adds x to every element of the n rows. */
	for (i = 0; i < n; i++) {
		k = n * m + 300;
		for (j = 0; j < k; j++) {
			a[i][j] += x;
		}
	}
}

/* EXAMPLE 5: returns the largest element of the n rows of m elements. */
static double
maximum(int n, int m, double a[n][m])
{
	int i;
	int j;
	double largest;

	/* Starts from the first element and compares every element. */
	largest = a[0][0];
	for (i = 0; i < n; i++) {
		for (j = 0; j < m; j++) {
			if (a[i][j] > largest) {
				largest = a[i][j];
			}
		}
	}

	/* The largest element. */
	return largest;
}

/* EXAMPLE 5: returns the first element of the first row. */
static double
first_of_rows(double a[restrict static 3][5])
{
	/* The first element. */
	return a[0][0];
}

/* Checks the empty parameter list. */
static void
check_empty_list(void)
{
	int local_value;
	int *(*fip_pointer)(void);

	/* 6.7.7.4p13: a declarator without a parameter type list is as if declared with (void). */
	C23_CHECK(_Generic(empty_list, int (*)(void): 1, default: 0) == 1);
	C23_CHECK(_Generic(fip, int *(*)(void): 1, default: 0) == 1);

	/* 6.7.7.4 EXAMPLE 1: f returns an int, fip returns a pointer to an int, and pfi points to a function returning an int. */
	pfi = f;
	C23_CHECK(f() == 5);
	C23_CHECK(pfi() == 5);
	C23_CHECK(*fip() == 21);
	local_value = *fip();
	C23_CHECK(local_value == 21);

	/* 6.7.7.4p13: a function with an empty list is a prototype, so the pointer converts to the (void) type without a cast. */
	fip_pointer = fip;
	C23_CHECK(*fip_pointer() == 21);
	C23_CHECK(empty_list() == 11);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the ellipsis without a named parameter and the va_start with one argument. */
static void
check_ellipsis(void)
{
	/* 6.7.7.4p8 and 7.16.1.4p1: a function whose parameter list is only an ellipsis reads its arguments with va_start(ap). */
	C23_CHECK(sum_until_zero(0) == 0);
	C23_CHECK(sum_until_zero(7, 0) == 7);
	C23_CHECK(sum_until_zero(1, 2, 3, 0) == 6);
	C23_CHECK(sum_until_zero(10, 20, 30, 40, 0) == 100);

	/* 7.16.1.4p4: va_start with the named parameter is valid, and reads the arguments after it. */
	C23_CHECK(sum_two_after(100, 20, 3) == 123);
	C23_CHECK(sum_two_after(0, 1, 2) == 3);

	/* 7.16.1.4p4: the second and later arguments of va_start are not used. */
	C23_CHECK(sum_with_extra_argument(4, 5, 0) == 9);
	C23_CHECK(sum_with_extra_argument(0) == 0);

	/* 6.7.7.4p8: the function with only an ellipsis has the type with the final ellipsis and no parameter. */
	C23_CHECK(_Generic(sum_until_zero, int (*)(...): 1, default: 0) == 1);
	C23_CHECK(_Generic(sum_two_after, int (*)(int, ...): 1, default: 0) == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the parameters without a name. */
static void
check_unnamed_parameters(void)
{
	/* 6.9.2: a parameter of a function definition may have no name, and then is not used. */
	C23_CHECK(skip_middle(1, 100, 3) == 4);
	C23_CHECK(skip_middle(10, 0, 20) == 30);
	C23_CHECK(constant_seven(0, 0.0, nullptr) == 7);
	C23_CHECK(constant_seven(1, 2.5, "text") == 7);

	/* 6.7.7.4p14: the type of the function with the unnamed parameters is the type with those parameters. */
	C23_CHECK(_Generic(skip_middle, int (*)(int, int, int): 1, default: 0) == 1);
	C23_CHECK(_Generic(constant_seven, int (*)(int, double, const char *): 1, default: 0) == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the examples of the declarators. */
static void
check_examples(void)
{
	int (*variadic)(int, ...);
	int left;
	int right;
	double b[4][308];
	double table[2][3];
	double rows[3][5];
	int i;
	int j;

	/* 6.7.7.4 EXAMPLE 3: fpfi returns a pointer to a function that takes an int and more arguments. */
	variadic = fpfi(take_long, 8);
	C23_CHECK(variadic != nullptr);
	C23_CHECK(variadic(30, 12) == 42);

	/* 6.7.7.4 EXAMPLE 2: an array of three pointers to functions with two pointer parameters. */
	left = 9;
	right = 4;
	apfi[0] = add_pointers;
	apfi[1] = subtract_pointers;
	apfi[2] = add_pointers;
	C23_CHECK(apfi[0](&left, &right) == 13);
	C23_CHECK(apfi[1](&left, &right) == 5);
	C23_CHECK(apfi[2](&right, &right) == 8);
	C23_CHECK(sizeof(apfi) == 3 * sizeof(apfi[0]));

	/* 6.7.7.4 EXAMPLE 4: the call addscalar(4, 2, b, 2.17) adds 2.17 to every element. */
	for (i = 0; i < 4; i++) {
		for (j = 0; j < 308; j++) {
			b[i][j] = 1.0;
		}
	}
	addscalar(4, 2, b, 2.5);
	C23_CHECK(b[0][0] == 3.5);
	C23_CHECK(b[3][307] == 3.5);
	C23_CHECK(b[2][100] == 3.5);

	/* 6.7.7.4 EXAMPLE 5: the four compatible declarations of maximum are one function. */
	table[0][0] = 1.5;
	table[0][1] = 7.25;
	table[0][2] = 3.0;
	table[1][0] = 2.0;
	table[1][1] = 6.0;
	table[1][2] = 0.5;
	C23_CHECK(maximum(2, 3, table) == 7.25);

	/* 6.7.7.4 EXAMPLE 5: the four compatible declarations with restrict are one function. */
	for (i = 0; i < 3; i++) {
		for (j = 0; j < 5; j++) {
			rows[i][j] = 100.0 + i;
		}
	}
	C23_CHECK(first_of_rows(rows) == 100.0);

	/* Records that this group of checks ran. */
	groups_run++;
}
