/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: variable argument lists.
 *
 * Clauses: 7.8.
 */

#include <stdarg.h>
#include <stddef.h>
#include <limits.h>

#include "c90check.h"

/* A structure passed by value as a variable argument. */
struct pair {
	int first;
	int second;
};

/* A structure larger than any register passing, passed by value as a variable argument. */
struct large {
	long first;
	long second;
	long third;
	long fourth;
};

/* A structure that holds a double and an integer, passed by value as a variable argument. */
struct mixed {
	double real;
	long integer;
};

/* Sums the int arguments after the count. */
static int sum_ints(int count, ...);

/* Sums the long arguments after the count. */
static long sum_longs(int count, ...);

/* Sums the double arguments after the count. */
static double sum_doubles(int count, ...);

/* Sums with weights every kind of argument named by the characters of a format. */
static double sum_mixed(const char *format, ...);

/* Adds the integers of a list that a caller already started, to show a list passed to another function. */
static int sum_list(int count, va_list list);

/* Starts a list and passes it to the function above. */
static int forward_sum(int count, ...);

/* Counts the pointer arguments up to the null pointer that ends the list. */
static int count_until_null(const char *first, ...);

/* Reads the structures passed by value. */
static long sum_structures(int count, ...);

/* Reads a list twice by starting it again after ending it. */
static int sum_twice(int count, ...);

/* Reads the arguments after a named parameter of a type other than int. */
static double scaled_sum(double scale, int count, ...);

/* Reads the narrow arguments, which are passed as int and double after the default promotions. */
static int sum_promoted(int count, ...);

/* Checks the integer arguments. */
static void check_integers(void);

/* Checks the floating and the mixed arguments. */
static void check_floating_and_mixed(void);

/* Checks the lists passed on to other functions and started again. */
static void check_lists(void);

/* Checks the pointers, the strings and the structures. */
static void check_pointers_and_structures(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_integers();
	check_floating_and_mixed();
	check_lists();
	check_pointers_and_structures();

	/* Reports the checks of this program. */
	status = c90_finish("c90-7-8-stdarg");

	/* Ends with the status of the checks. */
	return status;
}

/* Sums the int arguments after the count. */
static int
sum_ints(
	int count,
	...)
{
	va_list list;
	int index;
	int total;

	/* Starts the list after the last named parameter. */
	va_start(list, count);

	/* Adds the arguments in order. */
	total = 0;
	for (index = 0; index < count; index++)
		total = total + va_arg(list, int);

	/* Ends the list. */
	va_end(list);

	/* Reports the sum. */
	return total;
}

/* Sums the long arguments after the count. */
static long
sum_longs(
	int count,
	...)
{
	va_list list;
	int index;
	long total;

	/* Starts the list after the last named parameter. */
	va_start(list, count);

	/* Adds the arguments in order. */
	total = 0;
	for (index = 0; index < count; index++)
		total = total + va_arg(list, long);

	/* Ends the list. */
	va_end(list);

	/* Reports the sum. */
	return total;
}

/* Sums the double arguments after the count. */
static double
sum_doubles(
	int count,
	...)
{
	va_list list;
	int index;
	double total;

	/* Starts the list after the last named parameter. */
	va_start(list, count);

	/* Adds the arguments in order. */
	total = 0.0;
	for (index = 0; index < count; index++)
		total = total + va_arg(list, double);

	/* Ends the list. */
	va_end(list);

	/* Reports the sum. */
	return total;
}

/* Sums with weights every kind of argument named by the characters of a format. */
static double
sum_mixed(
	const char *format,
	...)
{
	va_list list;
	double total;
	double weight;
	int index;

	/* Starts the list after the last named parameter. */
	va_start(list, format);

	/* Reads one argument for each character of the format, adding it to the total with its position as the weight. */
	total = 0.0;
	weight = 1.0;
	for (index = 0; format[index] != '\0'; index++) {
		switch (format[index]) {
		case 'i':
			total = total + weight * va_arg(list, int);
			break;
		case 'l':
			total = total + weight * va_arg(list, long);
			break;
		case 'u':
			total = total + weight * va_arg(list, unsigned int);
			break;
		case 'd':
			total = total + weight * va_arg(list, double);
			break;
		case 'p':
			total = total + weight * (*va_arg(list, int *));
			break;
		default:
			break;
		}
		weight = weight + 1.0;
	}

	/* Ends the list. */
	va_end(list);

	/* Reports the weighted sum. */
	return total;
}

/* Adds the integers of a list that a caller already started, to show a list passed to another function. */
static int
sum_list(
	int count,
	va_list list)
{
	int index;
	int total;

	/* Adds the arguments in order from the list of the caller. */
	total = 0;
	for (index = 0; index < count; index++)
		total = total + va_arg(list, int);

	/* Reports the sum. */
	return total;
}

/* Starts a list and passes it to the function above. */
static int
forward_sum(
	int count,
	...)
{
	va_list list;
	int total;

	/* Starts the list after the last named parameter. */
	va_start(list, count);

	/* Hands the list to the function that reads it. */
	total = sum_list(count, list);

	/* Ends the list, which the callee used and so left indeterminate. */
	va_end(list);

	/* Reports the sum. */
	return total;
}

/* Counts the pointer arguments up to the null pointer that ends the list. */
static int
count_until_null(
	const char *first,
	...)
{
	va_list list;
	const char *argument;
	int count;

	/* Starts the list after the last named parameter and counts the first argument. */
	va_start(list, first);
	count = 0;
	argument = first;

	/* Reads the pointers until the null pointer. */
	while (argument != NULL) {
		count = count + 1;
		argument = va_arg(list, const char *);
	}

	/* Ends the list. */
	va_end(list);

	/* Reports the count. */
	return count;
}

/* Reads the structures passed by value. */
static long
sum_structures(
	int count,
	...)
{
	va_list list;
	struct pair pair;
	struct large large;
	struct mixed mixed;
	long total;
	int index;

	/* Starts the list after the last named parameter. */
	va_start(list, count);

	/* Reads one pair, one large structure and one mixed structure for each round of the count. */
	total = 0;
	for (index = 0; index < count; index++) {
		pair = va_arg(list, struct pair);
		large = va_arg(list, struct large);
		mixed = va_arg(list, struct mixed);
		total = total + pair.first + pair.second;
		total = total + large.first + large.second + large.third + large.fourth;
		total = total + (long)mixed.real + mixed.integer;
	}

	/* Ends the list. */
	va_end(list);

	/* Reports the sum. */
	return total;
}

/* Reads a list twice by starting it again after ending it. */
static int
sum_twice(
	int count,
	...)
{
	va_list list;
	int index;
	int first_pass;
	int second_pass;

	/* Reads the arguments the first time and ends the list. */
	va_start(list, count);
	first_pass = 0;
	for (index = 0; index < count; index++)
		first_pass = first_pass + va_arg(list, int);
	va_end(list);

	/* Starts the list again and reads the same arguments, doubling each. */
	va_start(list, count);
	second_pass = 0;
	for (index = 0; index < count; index++)
		second_pass = second_pass + 2 * va_arg(list, int);
	va_end(list);

	/* Reports the two sums, so the second is twice the first. */
	return first_pass * 1000 + second_pass;
}

/* Reads the arguments after a named parameter of a type other than int. */
static double
scaled_sum(
	double scale,
	int count,
	...)
{
	va_list list;
	int index;
	double total;

	/* Starts the list after the last named parameter, which is an int after a double. */
	va_start(list, count);
	total = 0.0;
	for (index = 0; index < count; index++)
		total = total + va_arg(list, int) * scale;
	va_end(list);

	/* Reports the scaled sum. */
	return total;
}

/* Reads the narrow arguments, which are passed as int and double after the default promotions. */
static int
sum_promoted(
	int count,
	...)
{
	va_list list;
	int index;
	int total;
	double real;

	/* Starts the list after the last named parameter. */
	va_start(list, count);

	/* Reads the char as an int, the short as an int, the float as a double and a pointer-sized long. */
	total = va_arg(list, int);
	total = total + va_arg(list, int);
	real = va_arg(list, double);
	total = total + (int)real;
	for (index = 3; index < count; index++)
		total = total + va_arg(list, int);

	/* Ends the list. */
	va_end(list);

	/* Reports the sum. */
	return total;
}

/* Checks the integer arguments. */
static void
check_integers(void)
{
	/* 7.8.1: the macros va_start, va_arg and va_end read the arguments that follow the last named parameter. */
	C90_CHECK(sum_ints(0) == 0);
	C90_CHECK(sum_ints(1, 5) == 5);
	C90_CHECK(sum_ints(3, 1, 2, 3) == 6);
	C90_CHECK(sum_ints(5, 10, 20, 30, 40, 50) == 150);

	/* 7.8.1: an argument that is a negative integer is read with its sign. */
	C90_CHECK(sum_ints(3, -1, -2, 10) == 7);

	/* 7.8.1: more arguments than registers hold are still read in order, so ten, twelve and twenty arguments work. */
	C90_CHECK(sum_ints(10, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10) == 55);
	C90_CHECK(sum_ints(12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12) == 78);
	C90_CHECK(sum_ints(20, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20) == 210);

	/* 7.8.1: an argument read as a long must have been passed as a long, which is wider than an int on the LP64 targets. */
	C90_CHECK(sum_longs(3, 1L, 2L, 3L) == 6L);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(sum_longs(2, 4000000000L, 4000000000L) == 8000000000L);
	C90_CHECK(sum_longs(2, -1L, 0x100000000L) == 0xffffffffL);
#else
	C90_CHECK(sum_longs(2, 1000000000L, 1000000000L) == 2000000000L);
	C90_CHECK(sum_longs(2, -1L, 0x7fffffffL) == 0x7ffffffeL);
#endif
	C90_CHECK(sum_longs(8, 1L, 2L, 3L, 4L, 5L, 6L, 7L, 8L) == 36L);

	/* 7.8.1: the narrow arguments are passed as int, and the float as double, after the default promotions. */
	C90_CHECK(sum_promoted(3, (char)5, (short)6, 2.5F) == 13);
	C90_CHECK(sum_promoted(4, 'a', (unsigned char)200, 1.0F, (short)-3) == 97 + 200 + 1 - 3);
}

/* Checks the floating and the mixed arguments. */
static void
check_floating_and_mixed(void)
{
	int target;
	int other;

	/* Gives the pointers the format reads something to point at. */
	target = 30;
	other = 4;

	/* 7.8.1: a double argument is read as a double, and a float passed as an argument arrives as one. */
	C90_CHECK(sum_doubles(0) == 0.0);
	C90_CHECK(sum_doubles(2, 1.5, 2.5) == 4.0);
	C90_CHECK(sum_doubles(3, 0.5, 0.25F, 1.0) == 1.75);
	C90_CHECK(sum_doubles(10, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0) == 55.0);
	C90_CHECK(sum_doubles(12, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 12.0) == 78.0);

	/* 7.8.1: arguments of different types are read in the order passed, each by its own type. */
	C90_CHECK(sum_mixed("i", 7) == 7.0);
	C90_CHECK(sum_mixed("id", 7, 0.5) == 7.0 + 2 * 0.5);
	C90_CHECK(sum_mixed("ldu", 10L, 2.5, 3U) == 10.0 + 2 * 2.5 + 3 * 3.0);
	C90_CHECK(sum_mixed("pi", &target, 5) == 30.0 + 2 * 5.0);
	C90_CHECK(sum_mixed("dpdp", 1.5, &target, 2.5, &other) == 1.5 + 2 * 30.0 + 3 * 2.5 + 4 * 4.0);
	C90_CHECK(sum_mixed("iiiiiiiiii", 1, 2, 3, 4, 5, 6, 7, 8, 9, 10) == 385.0);
	C90_CHECK(sum_mixed("dddddddddd", 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0) == 385.0);
	C90_CHECK(sum_mixed("ididididid", 1, 2.0, 3, 4.0, 5, 6.0, 7, 8.0, 9, 10.0) == 385.0);

	/* 7.8.1: a named parameter of another type before the count does not disturb the list that follows. */
	C90_CHECK(scaled_sum(0.5, 3, 2, 4, 6) == 6.0);
	C90_CHECK(scaled_sum(2.0, 0) == 0.0);
}

/* Checks the lists passed on to other functions and started again. */
static void
check_lists(void)
{
	/* 7.8.1: a list may be passed to another function, which reads the arguments from it, and the caller then ends it. */
	C90_CHECK(forward_sum(0) == 0);
	C90_CHECK(forward_sum(3, 10, 20, 30) == 60);
	C90_CHECK(forward_sum(12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12) == 78);

	/* 7.8.1: the list may be ended and started again, to read the arguments from the beginning a second time. */
	C90_CHECK(sum_twice(3, 1, 2, 3) == 6 * 1000 + 12);
	C90_CHECK(sum_twice(0) == 0);
	C90_CHECK(sum_twice(11, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11) == 66 * 1000 + 132);
}

/* Checks the pointers, the strings and the structures. */
static void
check_pointers_and_structures(void)
{
	struct pair pair_a;
	struct pair pair_b;
	struct large large_a;
	struct large large_b;
	struct mixed mixed_a;
	struct mixed mixed_b;

	/* Gives the structures the values the function adds. */
	pair_a.first = 1;
	pair_a.second = 2;
	pair_b.first = 100;
	pair_b.second = 200;
	large_a.first = 10;
	large_a.second = 20;
	large_a.third = 30;
	large_a.fourth = 40;
	large_b.first = 1000;
	large_b.second = 2000;
	large_b.third = 3000;
	large_b.fourth = 4000;
	mixed_a.real = 5.5;
	mixed_a.integer = 6;
	mixed_b.real = 50.5;
	mixed_b.integer = 60;

	/* 7.8.1: a pointer argument is read as a pointer, and a null pointer can end a list of pointers. */
	C90_CHECK(count_until_null(0) == 0);
	C90_CHECK(count_until_null("a", (const char *)0) == 1);
	C90_CHECK(count_until_null("a", "b", "c", (const char *)0) == 3);
	C90_CHECK(count_until_null("one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven", (const char *)0) == 11);

	/* 7.8.1: a structure passed by value is read as the structure, whatever its size and the classes of its members. */
	C90_CHECK(sum_structures(1, pair_a, large_a, mixed_a) == 3 + 100 + 5 + 6);
	C90_CHECK(sum_structures(2, pair_a, large_a, mixed_a, pair_b, large_b, mixed_b) ==
		  (3 + 100 + 5 + 6) + (300 + 10000 + 50 + 60));
	C90_CHECK(sum_structures(0) == 0);
}
