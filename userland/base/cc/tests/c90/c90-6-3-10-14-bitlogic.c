/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: bitwise operators and logical operators.
 *
 * Clauses: 6.3.10, 6.3.11, 6.3.12, 6.3.13, 6.3.14.
 */

#include <limits.h>

#include "c90check.h"

/* How many times the counting function was called. */
static int call_count;

/* Counts its call and returns the argument, to show whether an operand was evaluated. */
static int counted(int value);

/* Checks the bitwise and, exclusive or and inclusive or. */
static void check_bitwise(void);

/* Checks the logical and operator, its result and its short-circuit. */
static void check_logical_and(void);

/* Checks the logical or operator, its result and its short-circuit. */
static void check_logical_or(void);

/* Checks the sequence points the logical operators have and the precedence of the group. */
static void check_sequence_and_precedence(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_bitwise();
	check_logical_and();
	check_logical_or();
	check_sequence_and_precedence();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-10-14-bitlogic");

	/* Ends with the status of the checks. */
	return status;
}

/* Counts its call and returns the argument, to show whether an operand was evaluated. */
static int
counted(
	int value)
{
	/* Records the call. */
	call_count++;

	/* Reports the argument. */
	return value;
}

/* Checks the bitwise and, exclusive or and inclusive or. */
static void
check_bitwise(void)
{
	int left;
	int right;
	unsigned int unsigned_left;
	unsigned long wide;
	unsigned char byte;

	/* Gives the operands bit patterns that overlap in some positions. */
	left = 0xf0;
	right = 0x3c;
	unsigned_left = 0xff00ff0fU;
#if ULONG_MAX > 0xffffffffUL
	wide = 0x1ffffffffUL;
#else
	wide = 0x1ffffUL;
#endif
	byte = 0xaa;

	/* 6.3.10: the bitwise and has a bit set where both operands have it set. */
	C90_CHECK((left & right) == 0x30);
	C90_CHECK((left & 0) == 0);
	C90_CHECK((left & left) == left);
	C90_CHECK((unsigned_left & 0x0ff00ff0U) == 0x0f000f00U);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((wide & 0xffffffffUL) == 0xffffffffUL);
#else
	C90_CHECK((wide & 0xffffUL) == 0xffffUL);
#endif
	C90_CHECK((byte & 0x0f) == 0x0a);

	/* 6.3.11: the exclusive or has a bit set where the operands differ. */
	C90_CHECK((left ^ right) == 0xcc);
	C90_CHECK((left ^ left) == 0);
	C90_CHECK((left ^ 0) == left);
	C90_CHECK((unsigned_left ^ 0xffffffffU) == 0x00ff00f0U);
	C90_CHECK(((left ^ right) ^ right) == left);

	/* 6.3.12: the inclusive or has a bit set where either operand has it set. */
	C90_CHECK((left | right) == 0xfc);
	C90_CHECK((left | 0) == left);
	C90_CHECK((left | left) == left);
	C90_CHECK((unsigned_left | 0x00ff00ffU) == 0xffffffffU);
	C90_CHECK((byte | 0x55) == 0xff);

	/* 6.3.10: the operands are converted by the usual conversions, so the result has the common type. */
	C90_CHECK(sizeof(byte & byte) == sizeof(int));
	C90_CHECK(sizeof(left & 1L) == sizeof(long));
	C90_CHECK(sizeof(left | 1U) == sizeof(unsigned int));
	C90_CHECK(sizeof(wide ^ 1) == sizeof(unsigned long));

	/* 6.3.10: a negative value has its high bits set, which shows through the operators. */
	C90_CHECK((-1 & 0xff) == 255);
	C90_CHECK((-1 ^ -1) == 0);
	C90_CHECK((5 | -8) == -3);
	C90_CHECK((-1 & 5) == 5);
	C90_CHECK(((-1L) & 0xffffffffL) == 0xffffffffL);

	/* 6.3.10: the operators combine with assignment. */
	left &= 0x30;
	C90_CHECK(left == 0x30);
	left |= 0x0c;
	C90_CHECK(left == 0x3c);
	left ^= 0xff;
	C90_CHECK(left == 0xc3);
}

/* Checks the logical and operator, its result and its short-circuit. */
static void
check_logical_and(void)
{
	int zero;
	int five;
	double real_zero;
	double real;
	int *null_pointer;
	int *pointer;
	int object;
	int result;

	/* Gives the operands zero and nonzero values of different types. */
	zero = 0;
	five = 5;
	real_zero = 0.0;
	real = 0.5;
	null_pointer = 0;
	pointer = &object;
	object = 1;
	call_count = 0;

	/* 6.3.13: the logical and gives the int 1 when both operands are nonzero and the int 0 otherwise. */
	C90_CHECK((five && five) == 1);
	C90_CHECK((five && zero) == 0);
	C90_CHECK((zero && five) == 0);
	C90_CHECK((zero && zero) == 0);
	C90_CHECK((-3 && 7) == 1);
	C90_CHECK(sizeof(five && five) == sizeof(int));

	/* 6.3.13: the operands may be of any scalar type, compared with zero or the null pointer. */
	C90_CHECK((real && five) == 1);
	C90_CHECK((real_zero && five) == 0);
	C90_CHECK((pointer && real) == 1);
	C90_CHECK((null_pointer && real) == 0);
	C90_CHECK((pointer && five) == 1);

	/* 6.3.13: when the left operand is zero the right operand is not evaluated. */
	result = zero && counted(1);
	C90_CHECK(result == 0);
	C90_CHECK(call_count == 0);
	result = null_pointer && counted(1);
	C90_CHECK(call_count == 0);

	/* 6.3.13: when the left operand is nonzero the right operand is evaluated, and its value decides. */
	result = five && counted(1);
	C90_CHECK(result == 1);
	C90_CHECK(call_count == 1);
	result = five && counted(0);
	C90_CHECK(result == 0);
	C90_CHECK(call_count == 2);
}

/* Checks the logical or operator, its result and its short-circuit. */
static void
check_logical_or(void)
{
	int zero;
	int five;
	double real_zero;
	double real;
	int *null_pointer;
	int *pointer;
	int object;
	int result;

	/* Gives the operands zero and nonzero values of different types. */
	zero = 0;
	five = 5;
	real_zero = 0.0;
	real = 0.5;
	null_pointer = 0;
	pointer = &object;
	object = 1;
	call_count = 0;

	/* 6.3.14: the logical or gives the int 1 when either operand is nonzero and the int 0 otherwise. */
	C90_CHECK((five || five) == 1);
	C90_CHECK((five || zero) == 1);
	C90_CHECK((zero || five) == 1);
	C90_CHECK((zero || zero) == 0);
	C90_CHECK((-3 || 0) == 1);
	C90_CHECK(sizeof(five || zero) == sizeof(int));

	/* 6.3.14: the operands may be of any scalar type, compared with zero or the null pointer. */
	C90_CHECK((real_zero || real) == 1);
	C90_CHECK((real_zero || zero) == 0);
	C90_CHECK((null_pointer || pointer) == 1);
	C90_CHECK((null_pointer || real_zero) == 0);

	/* 6.3.14: when the left operand is nonzero the right operand is not evaluated. */
	result = five || counted(0);
	C90_CHECK(result == 1);
	C90_CHECK(call_count == 0);
	result = pointer || counted(0);
	C90_CHECK(call_count == 0);

	/* 6.3.14: when the left operand is zero the right operand is evaluated, and its value decides. */
	result = zero || counted(0);
	C90_CHECK(result == 0);
	C90_CHECK(call_count == 1);
	result = zero || counted(7);
	C90_CHECK(result == 1);
	C90_CHECK(call_count == 2);
}

/* Checks the sequence points the logical operators have and the precedence of the group. */
static void
check_sequence_and_precedence(void)
{
	int i;
	int j;
	int result;

	/* Gives the counters a start. */
	i = 0;
	j = 0;
	result = 0;

	/* 6.3.13: there is a sequence point after the left operand, so its side effects are done before the right operand. */
	result = (i++ == 0) && (i == 1);
	C90_CHECK(result == 1);
	i = 0;
	result = (++i == 1) && (i++ == 1) && (i == 2);
	C90_CHECK(result == 1);

	/* 6.3.14: the same holds for the logical or, which evaluates the right operand when the left is zero. */
	i = 0;
	result = (i++ != 0) || (i == 1);
	C90_CHECK(result == 1);
	j = 0;
	result = (j++ != 0) || (j++ != 0) || (j == 2);
	C90_CHECK(result == 1);

	/* 6.3.13: a chain of logical operators stops at the first operand that decides the result. */
	i = 0;
	j = 0;
	result = (j++ == 0 && i++ == 5 && j++ == 1);
	C90_CHECK(result == 0);
	C90_CHECK(i == 1);
	C90_CHECK(j == 1);

	/* 6.3.10: the equality operators bind tighter than the bitwise and, so this is 6 and (3 == 2), which is zero, and not (6 and 3) == 2, which is one. */
	C90_CHECK((6 & 3 == 2) == 0);
	C90_CHECK(((6 & 3) == 2) == 1);

	/* 6.3.10: the bitwise and binds tighter than the exclusive or, which binds tighter than the inclusive or. */
	C90_CHECK((1 | 2 ^ 3 & 4) == 3);
	C90_CHECK(((1 | 2) ^ 3 & 4) == 3);
	C90_CHECK((1 | (2 ^ 3) & 4) == 1);
	C90_CHECK((1 ^ 1 | 1) == 1);
	C90_CHECK((1 ^ (1 | 1)) == 0);

	/* 6.3.13: the logical and binds tighter than the logical or. */
	C90_CHECK((1 || 0 && 0) == 1);
	C90_CHECK(((1 || 0) && 0) == 0);
	C90_CHECK((0 && 1 || 1) == 1);

	/* 6.3.13: the bitwise operators bind tighter than the logical ones, so a mask and a test combine. */
	C90_CHECK((4 & 6 && 1 | 0) == 1);
	C90_CHECK((4 & 3 && 1) == 0);
}
