/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: va_copy.
 *
 * Clauses: 7.15.1.2.
 *
 * Procedure referenced: va_copy(dest, src) makes dest a copy of src, in the
 * state src has when the macro is invoked, so the later va_arg uses of the
 * two lists are independent; each list that was made by va_start or by
 * va_copy must be ended by va_end in the function that made it.  When a
 * list is passed to another function that uses va_arg on it, the value of
 * the list in the caller is indeterminate afterward, so the checks pass a
 * copy and use the original again only to end it or to read the arguments
 * the callee did not read.
 */

#include <stdarg.h>

#include "c99check.h"

/* Checks that va_copy is a macro, and the two lists that start together. */
static void check_two_lists(void);

/* Checks the copy made after some arguments were read, and the copy of a copy. */
static void check_midway_and_nested(void);

/* Checks the lists given to other functions. */
static void check_callee_lists(void);

/* Checks the copy of the arguments of different types. */
static void check_mixed_types(void);

/* Reads count ints from the list with the first copy and then with the second one, and returns the two sums. */
static void sum_twice(int *first_sum, int *second_sum, int count, ...);

/* Reads count ints alternately from the original list and from its copy, and returns how many pairs differed. */
static int alternate(int count, ...);

/* Reads two ints from the original list, copies the list, and returns the sum of the rest read from the copy and from the original. */
static void split_sum(int *from_copy, int *from_original, int count, ...);

/* Copies a list, copies the copy, and reads the three lists in turn. */
static void copy_of_copy(int *first, int *second, int *third, int count, ...);

/* Ends the copy before it is used again, and then reads the original. */
static int end_copy_early(int count, ...);

/* Passes the copy of the list to a function that reads it, and then reads the original. */
static void pass_copy(int *callee_sum, int *own_sum, int count, ...);

/* Reads count ints from a list that the caller made. */
static int sum_list(int count, va_list list);

/* Reads the arguments that the characters of the format name, and returns the sum of their values. */
static double typed_sum(double *copy_sum, const char *format, ...);

/* Returns the number of characters in a text. */
static int text_length(const char *text);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_two_lists();
	check_midway_and_nested();
	check_callee_lists();
	check_mixed_types();

	/* Reports the checks of this program. */
	status = c99_finish("c99-7-15-1-2-va-copy");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks that va_copy is a macro, and the two lists that start together. */
static void
check_two_lists(void)
{
	int first_sum;
	int second_sum;

	/* 7.15.1.2p1: va_copy is a macro, so the preprocessor can test it. */
#ifdef va_copy
	C99_CHECK(1);
#else
	C99_CHECK(0);
#endif

	/* 7.15.1.2p2: the copy is in the state of the original, so reading the same arguments gives the same values. */
	first_sum = 0;
	second_sum = 0;
	sum_twice(&first_sum, &second_sum, 4, 10, 20, 30, 40);
	C99_CHECK(first_sum == 100);
	C99_CHECK(second_sum == 100);
	sum_twice(&first_sum, &second_sum, 1, -7);
	C99_CHECK(first_sum == -7);
	C99_CHECK(second_sum == -7);

	/* 7.15.1.2p2: reading from the copy does not move the original, so the two are read alternately without mixing. */
	C99_CHECK(alternate(5, 1, 2, 3, 4, 5) == 0);
	C99_CHECK(alternate(1, 99) == 0);
}

/* Checks the copy made after some arguments were read, and the copy of a copy. */
static void
check_midway_and_nested(void)
{
	int from_copy;
	int from_original;
	int first;
	int second;
	int third;

	/* 7.15.1.2p2: a copy made after two arguments were read starts at the third one. */
	from_copy = 0;
	from_original = 0;
	split_sum(&from_copy, &from_original, 5, 1, 2, 300, 400, 500);
	C99_CHECK(from_copy == 1200);
	C99_CHECK(from_original == 1200);

	/* 7.15.1.2p2: the copy may itself be copied, and the three lists give the same values. */
	first = 0;
	second = 0;
	third = 0;
	copy_of_copy(&first, &second, &third, 3, 7, 8, 9);
	C99_CHECK(first == 24);
	C99_CHECK(second == 24);
	C99_CHECK(third == 24);

	/* 7.15.1.2p2: ending the copy does not end the original, which can still be read. */
	C99_CHECK(end_copy_early(3, 5, 6, 7) == 18);
}

/* Checks the lists given to other functions. */
static void
check_callee_lists(void)
{
	int callee_sum;
	int own_sum;

	/* 7.15.1.2p2: a callee that reads the copy leaves the original unread, so the function can still read the same arguments. */
	callee_sum = 0;
	own_sum = 0;
	pass_copy(&callee_sum, &own_sum, 4, 1, 2, 3, 4);
	C99_CHECK(callee_sum == 10);
	C99_CHECK(own_sum == 10);
}

/* Checks the copy of the arguments of different types. */
static void
check_mixed_types(void)
{
	double copy_sum;
	double sum;

	/* 7.15.1.1: the arguments after the format are an int, a double, a long long and a string, and the float is promoted. */
	copy_sum = 0.0;
	sum = typed_sum(&copy_sum, "idls", 3, 2.5, 4000000000LL, "abcd");
	C99_CHECK(sum == 4000000009.5);
	C99_CHECK(copy_sum == 4000000009.5);

	/* 6.5.2.2p6: a float argument is promoted to double, and a char to int, so the format names double and int. */
	sum = typed_sum(&copy_sum, "dic", 1.5f, 'a', 'b');
	C99_CHECK(sum == 1.5 + 97 + 98);
	C99_CHECK(copy_sum == sum);

	/* 7.15.1.2: a format that names no arguments reads none from either list. */
	sum = typed_sum(&copy_sum, "", 0);
	C99_CHECK(sum == 0.0);
	C99_CHECK(copy_sum == 0.0);
}

/* Reads count ints from the list with the first copy and then with the second one, and returns the two sums. */
static void
sum_twice(
	int *first_sum,
	int *second_sum,
	int count,
	...)
{
	va_list original;
	va_list copy;
	int i;

	/* Starts the list and copies it before any argument is read. */
	va_start(original, count);
	va_copy(copy, original);

	/* Reads the arguments through the original. */
	*first_sum = 0;
	for (i = 0; i < count; i++)
		*first_sum += va_arg(original, int);

	/* Reads the same arguments through the copy, which did not move. */
	*second_sum = 0;
	for (i = 0; i < count; i++)
		*second_sum += va_arg(copy, int);

	/* Ends both lists, each in the function that made it. */
	va_end(copy);
	va_end(original);
}

/* Reads count ints alternately from the original list and from its copy, and returns how many pairs differed. */
static int
alternate(
	int count,
	...)
{
	va_list original;
	va_list copy;
	int i;
	int differences;
	int from_original;
	int from_copy;

	/* Starts the list and copies it. */
	va_start(original, count);
	va_copy(copy, original);

	/* Reads one argument from each list in turn, so a shared state would make them differ. */
	differences = 0;
	for (i = 0; i < count; i++) {
		from_original = va_arg(original, int);
		from_copy = va_arg(copy, int);
		if (from_original != from_copy)
			differences++;
		if (from_original != i + 1 && count > 1)
			differences++;
	}

	/* Ends both lists. */
	va_end(copy);
	va_end(original);

	/* Hands over the count of the pairs that differed. */
	return differences;
}

/* Reads two ints from the original list, copies the list, and returns the sum of the rest read from the copy and from the original. */
static void
split_sum(
	int *from_copy,
	int *from_original,
	int count,
	...)
{
	va_list original;
	va_list copy;
	int i;

	/* Reads the first two arguments from the original. */
	va_start(original, count);
	(void)va_arg(original, int);
	(void)va_arg(original, int);

	/* Copies the list in the state it has now. */
	va_copy(copy, original);

	/* Reads the rest through the copy. */
	*from_copy = 0;
	for (i = 2; i < count; i++)
		*from_copy += va_arg(copy, int);

	/* Reads the rest through the original, which is still before them. */
	*from_original = 0;
	for (i = 2; i < count; i++)
		*from_original += va_arg(original, int);

	/* Ends both lists. */
	va_end(copy);
	va_end(original);
}

/* Copies a list, copies the copy, and reads the three lists in turn. */
static void
copy_of_copy(
	int *first,
	int *second,
	int *third,
	int count,
	...)
{
	va_list original;
	va_list copy;
	va_list copy_again;
	int i;

	/* Makes the original, a copy of it, and a copy of that copy. */
	va_start(original, count);
	va_copy(copy, original);
	va_copy(copy_again, copy);

	/* Reads the three lists, one after the other. */
	*first = 0;
	*second = 0;
	*third = 0;
	for (i = 0; i < count; i++)
		*first += va_arg(original, int);
	for (i = 0; i < count; i++)
		*second += va_arg(copy, int);
	for (i = 0; i < count; i++)
		*third += va_arg(copy_again, int);

	/* Ends the three lists. */
	va_end(copy_again);
	va_end(copy);
	va_end(original);
}

/* Ends the copy before it is used again, and then reads the original. */
static int
end_copy_early(
	int count,
	...)
{
	va_list original;
	va_list copy;
	int i;
	int sum;

	/* Copies the list and reads the first argument through the copy, then ends the copy. */
	va_start(original, count);
	va_copy(copy, original);
	sum = va_arg(copy, int);
	va_end(copy);

	/* Reads the first argument and the rest through the original, which the copy did not move. */
	sum = 0;
	for (i = 0; i < count; i++)
		sum += va_arg(original, int);
	va_end(original);

	/* Hands over the sum. */
	return sum;
}

/* Passes the copy of the list to a function that reads it, and then reads the original. */
static void
pass_copy(
	int *callee_sum,
	int *own_sum,
	int count,
	...)
{
	va_list original;
	va_list copy;
	int i;

	/* Starts the list and makes the copy that the callee reads. */
	va_start(original, count);
	va_copy(copy, original);

	/* The callee reads all the arguments through the copy, and its value is not used again except to end it. */
	*callee_sum = sum_list(count, copy);
	va_end(copy);

	/* Reads all the arguments through the original, which the callee did not touch. */
	*own_sum = 0;
	for (i = 0; i < count; i++)
		*own_sum += va_arg(original, int);
	va_end(original);
}

/* Reads count ints from a list that the caller made. */
static int
sum_list(
	int count,
	va_list list)
{
	int sum;
	int i;

	/* Adds up the arguments. */
	sum = 0;
	for (i = 0; i < count; i++)
		sum += va_arg(list, int);

	/* Hands over the sum. */
	return sum;
}

/* Reads the arguments that the characters of the format name, and returns the sum of their values. */
static double
typed_sum(
	double *copy_sum,
	const char *format,
	...)
{
	va_list original;
	va_list copy;
	double sum;
	int i;

	/* Starts the list after the format and copies it. */
	va_start(original, format);
	va_copy(copy, original);

	/* Reads the arguments the format names through the original. */
	sum = 0.0;
	for (i = 0; format[i] != '\0'; i++) {
		switch (format[i]) {
		case 'i':
		case 'c':
			sum += va_arg(original, int);
			break;
		case 'd':
			sum += va_arg(original, double);
			break;
		case 'l':
			sum += (double)va_arg(original, long long);
			break;
		case 's':
			sum += text_length(va_arg(original, const char *));
			break;
		default:
			break;
		}
	}

	/* Reads the same arguments through the copy. */
	*copy_sum = 0.0;
	for (i = 0; format[i] != '\0'; i++) {
		switch (format[i]) {
		case 'i':
		case 'c':
			*copy_sum += va_arg(copy, int);
			break;
		case 'd':
			*copy_sum += va_arg(copy, double);
			break;
		case 'l':
			*copy_sum += (double)va_arg(copy, long long);
			break;
		case 's':
			*copy_sum += text_length(va_arg(copy, const char *));
			break;
		default:
			break;
		}
	}

	/* Ends both lists. */
	va_end(copy);
	va_end(original);

	/* Hands over the sum from the original. */
	return sum;
}

/* Returns the number of characters in a text. */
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
