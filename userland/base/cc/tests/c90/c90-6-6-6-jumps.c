/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the jump statements continue, break and return.
 *
 * Clauses: 6.6.6.2, 6.6.6.3, 6.6.6.4.
 */

#include "c90check.h"

/* A structure returned by value from a function. */
struct result {
	int code;
	double ratio;
	char name[6];
};

/* A structure of three longs returned by value, large enough to need memory to return. */
struct large_result {
	long first;
	long second;
	long third;
};

/* Returns a double with the fraction, converted by the return statement to int. */
static int double_to_int(double value);

/* Returns an int converted by the return statement to double. */
static double int_to_double(int value);

/* Returns an int converted by the return statement to unsigned char. */
static unsigned char int_to_byte(int value);

/* Returns an int converted by the return statement to long. */
static long int_to_long(int value);

/* Returns a character converted by the return statement to int. */
static int char_to_int(char value);

/* Returns an expression in parentheses. */
static int parenthesized(int value);

/* Returns from the middle of nested loops. */
static int find_pair(int target);

/* Returns from a switch inside a loop. */
static int first_even(const int *values, int count);

/* A function with no value that returns early and that stores its result through a pointer. */
static void store_if_positive(int value, int *target);

/* A function with no value that ends by running off its closing brace. */
static void store_always(int value, int *target);

/* Returns a structure built in a local object. */
static struct result make_result(int code);

/* Returns a large structure built in a local object. */
static struct large_result make_large(long base);

/* Returns a pointer to a static object. */
static const char *static_name(void);

/* Returns the sum of a recursion where each level returns the sum below it. */
static int recursive_sum(int count);

/* Checks that the return statement converts its expression to the type of the function. */
static void check_return_conversion(void);

/* Checks the return statement in functions with no value, with structures and from inside statements. */
static void check_return_forms(void);

/* Checks the break and continue statements in nested statements, beside the iteration tests. */
static void check_break_continue(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_return_conversion();
	check_return_forms();
	check_break_continue();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-6-6-jumps");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns a double with the fraction, converted by the return statement to int. */
static int
double_to_int(
	double value)
{
	/* Converts the double to the int the function returns, dropping the fraction. */
	return value;
}

/* Returns an int converted by the return statement to double. */
static double
int_to_double(
	int value)
{
	/* Converts the int to the double the function returns. */
	return value;
}

/* Returns an int converted by the return statement to unsigned char. */
static unsigned char
int_to_byte(
	int value)
{
	/* Converts the int to the unsigned char the function returns, wrapping around. */
	return value;
}

/* Returns an int converted by the return statement to long. */
static long
int_to_long(
	int value)
{
	/* Converts the int to the long the function returns, keeping the sign. */
	return value;
}

/* Returns a character converted by the return statement to int. */
static int
char_to_int(
	char value)
{
	/* Converts the char to the int the function returns. */
	return value;
}

/* Returns an expression in parentheses. */
static int
parenthesized(
	int value)
{
	/* Reports the doubled value, the expression being written in parentheses. */
	return (value * 2);
}

/* Returns from the middle of nested loops. */
static int
find_pair(
	int target)
{
	int first;
	int second;

	/* Searches the pairs for the product and returns at once when it is found. */
	for (first = 1; first < 10; first++) {
		for (second = first; second < 10; second++) {
			if (first * second == target)
				return first * 100 + second;
		}
	}

	/* Reports that the target is not a product of two numbers. */
	return -1;
}

/* Returns from a switch inside a loop. */
static int
first_even(
	const int *values,
	int count)
{
	int index;

	/* Looks at each value and returns from inside the switch at the first even one. */
	for (index = 0; index < count; index++) {
		switch (values[index] % 2) {
		case 0:
			return values[index];
		default:
			break;
		}
	}

	/* Reports that none of the values is even. */
	return -1;
}

/* A function with no value that returns early and that stores its result through a pointer. */
static void
store_if_positive(
	int value,
	int *target)
{
	/* Leaves the target as it was for a value that is not positive. */
	if (value <= 0)
		return;

	/* Stores the positive value. */
	*target = value;
}

/* A function with no value that ends by running off its closing brace. */
static void
store_always(
	int value,
	int *target)
{
	/* Stores the value and then ends at the closing brace. */
	*target = value;
}

/* Returns a structure built in a local object. */
static struct result
make_result(
	int code)
{
	struct result value;

	/* Builds the structure in a local object that disappears with the call. */
	value.code = code;
	value.ratio = code / 4.0;
	value.name[0] = 'r';
	value.name[1] = 'e';
	value.name[2] = 's';
	value.name[3] = '\0';
	value.name[4] = '\0';
	value.name[5] = '\0';

	/* Reports a copy of the structure. */
	return value;
}

/* Returns a large structure built in a local object. */
static struct large_result
make_large(
	long base)
{
	struct large_result value;

	/* Builds the structure in a local object. */
	value.first = base;
	value.second = base * 2;
	value.third = base * 3;

	/* Reports a copy of the structure. */
	return value;
}

/* Returns a pointer to a static object. */
static const char *
static_name(void)
{
	static const char name[] = "static name";

	/* Reports the address of the object that lives after the call. */
	return name;
}

/* Returns the sum of a recursion where each level returns the sum below it. */
static int
recursive_sum(
	int count)
{
	/* Ends the recursion at zero. */
	if (count == 0)
		return 0;

	/* Adds this level's number to the sum of the levels below. */
	return count + recursive_sum(count - 1);
}

/* Checks that the return statement converts its expression to the type of the function. */
static void
check_return_conversion(void)
{
	/* 6.6.6.4: the value of the return expression is converted as by assignment to the type the function returns. */
	C90_CHECK(double_to_int(3.9) == 3);
	C90_CHECK(double_to_int(-3.9) == -3);
	C90_CHECK(int_to_double(5) == 5.0);
	C90_CHECK(int_to_double(-7) == -7.0);
	C90_CHECK(int_to_byte(300) == 44);
	C90_CHECK(int_to_byte(-1) == 255);
	C90_CHECK(int_to_long(-9) == -9L);
	C90_CHECK(sizeof(int_to_long(1)) == sizeof(long));
	C90_CHECK(char_to_int('A') == 65);

	/* 6.6.6.4: the expression of a return statement may be in parentheses. */
	C90_CHECK(parenthesized(21) == 42);
}

/* Checks the return statement in functions with no value, with structures and from inside statements. */
static void
check_return_forms(void)
{
	int target;
	int values[4];
	struct result result;
	struct large_result large;
	const char *name;

	/* Gives the arguments of the calls their values. */
	target = 0;
	values[0] = 3;
	values[1] = 5;
	values[2] = 8;
	values[3] = 10;

	/* 6.6.6.4: a return statement from the middle of nested loops ends the function at once. */
	C90_CHECK(find_pair(12) == 206);
	C90_CHECK(find_pair(49) == 707);
	C90_CHECK(find_pair(11) == -1);

	/* 6.6.6.4: a return statement from inside a switch inside a loop ends the function too. */
	C90_CHECK(first_even(values, 4) == 8);
	C90_CHECK(first_even(values, 2) == -1);

	/* 6.6.6.4: a function with no value ends at a return with no expression or at its closing brace. */
	store_if_positive(-4, &target);
	C90_CHECK(target == 0);
	store_if_positive(6, &target);
	C90_CHECK(target == 6);
	store_always(11, &target);
	C90_CHECK(target == 11);

	/* 6.6.6.4: a function returns a structure by value, whatever its size, and the copy outlives the local object. */
	result = make_result(3);
	C90_CHECK(result.code == 3);
	C90_CHECK(result.ratio == 0.75);
	C90_CHECK(result.name[0] == 'r');
	C90_CHECK(result.name[2] == 's');
	large = make_large(10);
	C90_CHECK(large.first == 10);
	C90_CHECK(large.second == 20);
	C90_CHECK(large.third == 30);
	C90_CHECK(make_large(7).third == 21);

	/* 6.6.6.4: a function returns a pointer to an object that outlives the call. */
	name = static_name();
	C90_CHECK(name[0] == 's');
	C90_CHECK(name[7] == 'n');
	C90_CHECK(static_name() == name);

	/* 6.6.6.4: a recursion returns through each level in turn. */
	C90_CHECK(recursive_sum(0) == 0);
	C90_CHECK(recursive_sum(4) == 10);
	C90_CHECK(recursive_sum(100) == 5050);
}

/* Checks the break and continue statements in nested statements, beside the iteration tests. */
static void
check_break_continue(void)
{
	int index;
	int total;
	int other;

	/* Starts the counters. */
	total = 0;

	/* 6.6.6.3: a break inside an if inside a loop ends the loop and not only the if. */
	for (index = 0; index < 100; index++) {
		if (index > 2) {
			if (index == 5)
				break;
		}
		total = total + 1;
	}
	C90_CHECK(index == 5);
	C90_CHECK(total == 5);

	/* 6.6.6.2: a continue inside an if inside a loop goes to the next pass. */
	total = 0;
	for (index = 0; index < 10; index++) {
		if (index > 2) {
			if (index < 8)
				continue;
		}
		total = total + 1;
	}
	C90_CHECK(total == 3 + 2);

	/* 6.6.6.3: a break in a switch leaves the switch, and the loop around it goes on. */
	total = 0;
	for (index = 0; index < 4; index++) {
		switch (index) {
		case 2:
			break;
		default:
			total = total + 1;
			break;
		}
	}
	C90_CHECK(total == 3);

	/* 6.6.6.2: a continue in an inner loop goes to the next pass of the inner loop only. */
	total = 0;
	for (index = 0; index < 3; index++) {
		for (other = 0; other < 4; other++) {
			if (other == 1)
				continue;
			total = total + 1;
		}
	}
	C90_CHECK(total == 9);
}
