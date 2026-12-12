/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the comma operator.
 *
 * Clauses: 6.3.17.
 */

#include "c90check.h"

/* Returns the sum of its two arguments, to see how a comma expression is passed as one argument. */
static int add(int left, int right);

/* Returns its argument, to see which argument value arrives. */
static int identity(int value);

/* Checks the value and the type of a comma expression. */
static void check_value_and_type(void);

/* Checks that the left operand is evaluated first and its effects are finished before the right operand. */
static void check_sequence(void);

/* Checks the places where a comma separates instead of being an operator, and the loops that use the operator. */
static void check_separators_and_loops(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_value_and_type();
	check_sequence();
	check_separators_and_loops();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-17-comma");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns the sum of its two arguments, to see how a comma expression is passed as one argument. */
static int
add(
	int left,
	int right)
{
	/* Reports the sum. */
	return left + right;
}

/* Returns its argument, to see which argument value arrives. */
static int
identity(
	int value)
{
	/* Reports the argument. */
	return value;
}

/* Checks the value and the type of a comma expression. */
static void
check_value_and_type(void)
{
	int a;
	int b;
	int x;
	double real;

	/* Gives the objects values the comma expressions change. */
	a = 0;
	b = 0;
	x = 0;
	real = 0.0;

	/* 6.3.17: the value of a comma expression is the value of its right operand. */
	x = (1, 2, 3);
	C90_CHECK(x == 3);
	x = (a = 10, b = 20, a + b);
	C90_CHECK(x == 30);
	C90_CHECK(a == 10);
	C90_CHECK(b == 20);

	/* 6.3.17: the type of a comma expression is the type of its right operand, whatever the left one. */
	C90_CHECK(sizeof((1.0, 2)) == sizeof(int));
	C90_CHECK(sizeof((1, 2.0)) == sizeof(double));
	C90_CHECK(sizeof((1, 2L)) == sizeof(long));
	C90_CHECK(sizeof((real, 'c')) == sizeof(int));
	C90_CHECK((1, 2.5) == 2.5);

	/* 6.3.17: the comma has the lowest precedence, so in a plain assignment only the left part is assigned. */
	x = 7, a = 8;
	C90_CHECK(x == 7);
	C90_CHECK(a == 8);
	x = 1, 2, 3;
	C90_CHECK(x == 1);
	x = (1, 2, 3);
	C90_CHECK(x == 3);

	/* 6.3.17: the comma expression binds looser than the conditional operator, so the parentheses give the grouping. */
	x = (a = 1) ? (b = 5, 6) : 7;
	C90_CHECK(x == 6);
	C90_CHECK(b == 5);
}

/* Checks that the left operand is evaluated first and its effects are finished before the right operand. */
static void
check_sequence(void)
{
	int i;
	int j;
	int x;
	int *pointer;
	int array[3];

	/* Gives the objects values the comma expressions change. */
	i = 0;
	j = 0;
	x = 0;
	array[0] = 1;
	array[1] = 2;
	array[2] = 3;
	pointer = array;

	/* 6.3.17: there is a sequence point after the left operand, so the right operand sees its effects. */
	x = (i++, i);
	C90_CHECK(x == 1);
	x = (i = 5, i * 2);
	C90_CHECK(x == 10);
	x = (i++, i++, i++, i);
	C90_CHECK(x == 8);
	x = (j = 3, j++, j);
	C90_CHECK(x == 4);

	/* 6.3.17: the left operand is evaluated as a void expression, its value is discarded. */
	x = ((void)(i = 100), i);
	C90_CHECK(x == 100);
	x = (array[0] = 9, array[1] + array[0]);
	C90_CHECK(x == 11);

	/* 6.3.17: the effects of a pointer step on the left are seen on the right. */
	x = (pointer++, *pointer);
	C90_CHECK(x == 2);
	x = (pointer++, pointer--, *pointer);
	C90_CHECK(x == 2);
}

/* Checks the places where a comma separates instead of being an operator, and the loops that use the operator. */
static void
check_separators_and_loops(void)
{
	int i;
	int j;
	int result;
	int array[3] = { 1, 2, 3 };
	int count;

	/* Gives the objects start values. */
	i = 0;
	j = 0;
	result = 0;
	count = 0;

	/* 6.3.17: a comma in an argument list separates the arguments, and parentheses make a comma expression one argument. */
	result = add(1, 2);
	C90_CHECK(result == 3);
	result = identity((4, 5));
	C90_CHECK(result == 5);
	result = add((1, 2), (3, 4));
	C90_CHECK(result == 6);

	/* 6.3.17: a comma in an initializer list separates the items, and parentheses make a comma expression one item. */
	C90_CHECK(array[0] == 1);
	C90_CHECK(array[2] == 3);

	/* 6.3.17: the controlling clauses of a for statement take comma expressions, evaluated left to right. */
	for (i = 0, j = 10; i < j; i++, j--)
		count = count + 1;
	C90_CHECK(count == 5);
	C90_CHECK(i == 5);
	C90_CHECK(j == 5);

	/* 6.3.17: a comma expression as a loop condition tests only its last operand. */
	i = 0;
	count = 0;
	while (i++, i < 4)
		count = count + 1;
	C90_CHECK(count == 3);
	C90_CHECK(i == 4);

	/* 6.3.17: a comma expression as the controlling expression of an if selects by its last operand. */
	i = 0;
	if (i = 1, 0) {
		result = 111;
	} else {
		result = 222;
	}
	C90_CHECK(result == 222);
	C90_CHECK(i == 1);
}
