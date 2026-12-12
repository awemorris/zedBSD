/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the conditional operator.
 *
 * Clauses: 6.3.15.
 */

#include <limits.h>
#include <stddef.h>

#include "c90check.h"

/* A structure that is the operand of a conditional expression. */
struct pair {
	int first;
	int second;
};

/* How many times the counting function was called. */
static int call_count;

/* Counts its call and returns the argument, to show which operand was evaluated. */
static int counted(int value);

/* Checks that only one of the two result operands is evaluated. */
static void check_evaluation(void);

/* Checks the type of the result for arithmetic operands. */
static void check_arithmetic_types(void);

/* Checks the type of the result for pointer, structure and void operands. */
static void check_other_types(void);

/* Checks the kinds of controlling operand, the sequence point and the grouping. */
static void check_condition_and_grouping(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_evaluation();
	check_arithmetic_types();
	check_other_types();
	check_condition_and_grouping();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-15-conditional");

	/* Ends with the status of the checks. */
	return status;
}

/* Counts its call and returns the argument, to show which operand was evaluated. */
static int
counted(
	int value)
{
	/* Records the call. */
	call_count++;

	/* Reports the argument. */
	return value;
}

/* Checks that only one of the two result operands is evaluated. */
static void
check_evaluation(void)
{
	int condition;
	int result;
	int a;
	int b;

	/* Starts the counters and the operands' objects. */
	condition = 1;
	call_count = 0;
	a = 0;
	b = 0;

	/* 6.3.15: when the first operand is nonzero only the second operand is evaluated. */
	result = condition ? counted(10) : counted(20);
	C90_CHECK(result == 10);
	C90_CHECK(call_count == 1);

	/* 6.3.15: when the first operand is zero only the third operand is evaluated. */
	condition = 0;
	result = condition ? counted(10) : counted(20);
	C90_CHECK(result == 20);
	C90_CHECK(call_count == 2);

	/* 6.3.15: the side effects of the operand that is not chosen do not happen. */
	condition = 1;
	result = condition ? (a = 1) : (b = 2);
	C90_CHECK(a == 1);
	C90_CHECK(b == 0);
	condition = 0;
	result = condition ? (a = 3) : (b = 4);
	C90_CHECK(a == 1);
	C90_CHECK(b == 4);
	C90_CHECK(result == 4);

	/* 6.3.15: the middle operand may be any expression, including an assignment and a comma expression. */
	condition = 1;
	result = condition ? (a = 7, a + 1) : 0;
	C90_CHECK(result == 8);
	result = condition ? a = 9 : 0;
	C90_CHECK(a == 9);
}

/* Checks the type of the result for arithmetic operands. */
static void
check_arithmetic_types(void)
{
	int one;
	int zero;
	char character;

	/* Gives the controlling operands nonzero and zero values. */
	one = 1;
	zero = 0;
	character = 'c';

	/* 6.3.15: when both operands are arithmetic the usual arithmetic conversions give the type of the result. */
	C90_CHECK(sizeof(one ? 1 : 2) == sizeof(int));
	C90_CHECK(sizeof(one ? 1 : 2L) == sizeof(long));
	C90_CHECK(sizeof(zero ? 1 : 2L) == sizeof(long));
	C90_CHECK(sizeof(one ? 1 : 2.0) == sizeof(double));
	C90_CHECK(sizeof(zero ? 1.0F : 2) == sizeof(float));
	C90_CHECK(sizeof(one ? character : character) == sizeof(int));
	C90_CHECK(sizeof(one ? 1 : 2U) == sizeof(unsigned int));
	C90_CHECK(sizeof(one ? 1.0F : 2.0) == sizeof(double));
	C90_CHECK(sizeof(one ? 1L : 2.0L) == sizeof(long double));

	/* 6.3.15: the value of the chosen operand is converted to the type of the result, so an int becomes a double. */
	C90_CHECK((one ? 1 : 2.0) == 1.0);
	C90_CHECK((zero ? 1 : 2.5) == 2.5);
	C90_CHECK((one ? 3 : 2.5) == 3.0);

	/* 6.3.15: a negative int and an unsigned operand give an unsigned result, so the negative one becomes large. */
	C90_CHECK((one ? -1 : 0U) == UINT_MAX);
	C90_CHECK((one ? -1 : 0U) > 0);
	C90_CHECK((zero ? 0U : -1) == UINT_MAX);
	C90_CHECK((one ? -1 : 0) < 0);
	C90_CHECK((one ? -1 : 0L) < 0);
	C90_CHECK((one ? -1L : 0UL) == ULONG_MAX);
}

/* Checks the type of the result for pointer, structure and void operands. */
static void
check_other_types(void)
{
	int first;
	int second;
	int *pointer;
	int *other;
	const int *constant_pointer;
	void *anything;
	struct pair left;
	struct pair right;
	int one;
	int zero;

	/* Gives the objects and the pointers values. */
	first = 11;
	second = 22;
	pointer = &first;
	other = &second;
	constant_pointer = &first;
	anything = &second;
	left.first = 1;
	left.second = 2;
	right.first = 3;
	right.second = 4;
	one = 1;
	zero = 0;

	/* 6.3.15: two pointers to the same type give a pointer of that type, to the chosen object. */
	C90_CHECK((one ? pointer : other) == pointer);
	C90_CHECK((zero ? pointer : other) == other);
	C90_CHECK(*(one ? pointer : other) == 11);
	C90_CHECK(*(zero ? pointer : other) == 22);

	/* 6.3.15: a pointer and a null pointer constant give the pointer type, null when the null operand is chosen. */
	C90_CHECK((one ? pointer : 0) == pointer);
	C90_CHECK((zero ? pointer : 0) == 0);
	C90_CHECK((zero ? pointer : (void *)0) == 0);
	C90_CHECK((one ? 0 : pointer) == 0);

	/* 6.3.15: a pointer to void and a pointer to an object type give a pointer to void. */
	C90_CHECK((one ? anything : pointer) == anything);
	C90_CHECK((zero ? anything : pointer) == pointer);
	C90_CHECK(sizeof(one ? anything : pointer) == sizeof(void *));

	/* 6.3.15: pointers to a qualified and an unqualified type give a pointer to the type with all the qualifiers. */
	C90_CHECK((one ? constant_pointer : pointer) == constant_pointer);
	C90_CHECK(*(zero ? constant_pointer : pointer) == 11);

	/* 6.3.15: two structures of the same type give a structure, which can be assigned and selected. */
	C90_CHECK((one ? left : right).first == 1);
	C90_CHECK((zero ? left : right).second == 4);
	left = zero ? left : right;
	C90_CHECK(left.first == 3);
	C90_CHECK(left.second == 4);

	/* 6.3.15: two void operands give a void result, evaluated for its effect only. */
	one ? (void)(first = 100) : (void)(second = 200);
	C90_CHECK(first == 100);
	C90_CHECK(second == 22);
	zero ? (void)(first = 300) : (void)(second = 400);
	C90_CHECK(first == 100);
	C90_CHECK(second == 400);
}

/* Checks the kinds of controlling operand, the sequence point and the grouping. */
static void
check_condition_and_grouping(void)
{
	int i;
	int object;
	int *pointer;
	int *null_pointer;
	double real;
	double real_zero;
	int result;

	/* Gives the controlling operands values of several scalar types. */
	i = 0;
	object = 0;
	pointer = &object;
	null_pointer = 0;
	real = 0.25;
	real_zero = 0.0;
	result = 0;

	/* 6.3.15: the first operand may be of any scalar type and is compared with zero. */
	C90_CHECK((real ? 1 : 2) == 1);
	C90_CHECK((real_zero ? 1 : 2) == 2);
	C90_CHECK((pointer ? 1 : 2) == 1);
	C90_CHECK((null_pointer ? 1 : 2) == 2);
	C90_CHECK(('a' ? 1 : 2) == 1);
	C90_CHECK((-1 ? 1 : 2) == 1);

	/* 6.3.15: there is a sequence point after the first operand, so its side effects are visible to the chosen operand. */
	i = 0;
	result = (i++ == 0) ? i : -1;
	C90_CHECK(result == 1);
	i = 5;
	result = (--i > 3) ? i : -1;
	C90_CHECK(result == 4);

	/* 6.3.15: the operator groups from right to left, so a chain picks the first true condition. */
	i = 2;
	result = i == 1 ? 10 : i == 2 ? 20 : i == 3 ? 30 : 40;
	C90_CHECK(result == 20);
	i = 9;
	result = i == 1 ? 10 : i == 2 ? 20 : i == 3 ? 30 : 40;
	C90_CHECK(result == 40);
	result = 1 ? 2 ? 3 : 4 : 5;
	C90_CHECK(result == 3);
	result = 0 ? 1 : 0 ? 2 : 3;
	C90_CHECK(result == 3);

	/* 6.3.15: the operator binds looser than the logical or, so the whole disjunction is the condition. */
	result = 0 || 1 ? 7 : 8;
	C90_CHECK(result == 7);
	result = 1 && 0 ? 7 : 8;
	C90_CHECK(result == 8);
}
