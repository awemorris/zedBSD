/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: primary expressions.
 *
 * Clauses: 6.3.1.
 */

#include "c90check.h"

/* A constant of an enumerated type used as a primary expression. */
enum { PRIMARY_CONSTANT = 17 };

/* Returns its argument doubled; named in parentheses by the checks. */
static int twice(int value);

/* Checks identifiers, constants and string literals as primary expressions. */
static void check_simple_forms(void);

/* Checks parenthesized expressions, their value, their type and their lvalue-ness. */
static void check_parentheses(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_simple_forms();
	check_parentheses();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-1-primary");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns its argument doubled; named in parentheses by the checks. */
static int
twice(
	int value)
{
	/* Reports the doubled value. */
	return value * 2;
}

/* Checks identifiers, constants and string literals as primary expressions. */
static void
check_simple_forms(void)
{
	int object;
	double real;
	int array[2];

	/* Gives the objects values the identifiers name. */
	object = 4;
	real = 2.5;
	array[0] = 8;
	array[1] = 9;

	/* 6.3.1: an identifier that names an object is an lvalue whose value is the object's value. */
	C90_CHECK(object == 4);
	C90_CHECK(real == 2.5);
	C90_CHECK(array[1] == 9);

	/* 6.3.1: an identifier that names a function is a function designator, and one that names an enumeration constant is an int. */
	C90_CHECK(twice(21) == 42);
	C90_CHECK(PRIMARY_CONSTANT == 17);
	C90_CHECK(sizeof PRIMARY_CONSTANT == sizeof(int));

	/* 6.3.1: a constant has the value and the type its form gives it. */
	C90_CHECK(5 == 5);
	C90_CHECK(sizeof 5 == sizeof(int));
	C90_CHECK(sizeof 5L == sizeof(long));
	C90_CHECK(sizeof 5.0 == sizeof(double));
	C90_CHECK(sizeof 'x' == sizeof(int));

	/* 6.3.1: a string literal is an lvalue of type array of char whose elements can be read. */
	C90_CHECK(sizeof "five" == 5);
	C90_CHECK("five"[0] == 'f');
	C90_CHECK(*"five" == 'f');
}

/* Checks parenthesized expressions, their value, their type and their lvalue-ness. */
static void
check_parentheses(void)
{
	int object;
	int *pointer;
	double real;
	int result;

	/* Gives the objects values the parenthesized forms use. */
	object = 3;
	pointer = &object;
	real = 1.5;
	result = 0;

	/* 6.3.1: a parenthesized expression has the type and the value of the expression inside. */
	C90_CHECK((5) == 5);
	C90_CHECK(((5)) == 5);
	C90_CHECK((object + 1) == 4);
	C90_CHECK((1 + 2) * 3 == 9);
	C90_CHECK(1 + 2 * 3 == 7);
	C90_CHECK(sizeof (real) == sizeof(double));
	C90_CHECK(sizeof (object + 0L) == sizeof(long));

	/* 6.3.1: a parenthesized lvalue is an lvalue, so it can be assigned, incremented and addressed. */
	(object) = 5;
	C90_CHECK(object == 5);
	((object)) = 6;
	C90_CHECK(object == 6);
	(object)++;
	C90_CHECK(object == 7);
	C90_CHECK(&(object) == pointer);
	(*pointer) = 8;
	C90_CHECK(object == 8);

	/* 6.3.1: a parenthesized function designator can be called, and a parenthesized string literal subscripted. */
	result = (twice)(4);
	C90_CHECK(result == 8);
	result = (*twice)(5);
	C90_CHECK(result == 10);
	C90_CHECK(("abc")[1] == 'b');

	/* 6.3.1: the parentheses change the grouping and so the result of the operators. */
	C90_CHECK(8 - 3 - 2 == 3);
	C90_CHECK(8 - (3 - 2) == 7);
	C90_CHECK(2 * 3 + 4 == 10);
	C90_CHECK(2 * (3 + 4) == 14);
}
