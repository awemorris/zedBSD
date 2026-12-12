/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: operators and punctuators, and how tokens are split.
 *
 * Clauses: 6.1.5, 6.1.6.
 */

#include "c90check.h"

/* A structure for the member selection operators. */
struct point {
	int x;
	int y;
};

/* Gives the sum of its first argument and as many further integers as the first argument says. */
static int count_arguments(int count, ...);

/* Checks that the longest sequence of characters that forms a token is taken. */
static void check_longest_match(void);

/* Checks every operator in a small expression of its own. */
static void check_operators(void);

/* Checks the punctuators that separate and group. */
static void check_punctuators(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_longest_match();
	check_operators();
	check_punctuators();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-5-6-punct");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports how many arguments followed the first one, using only the ellipsis in its declaration. */
static int
count_arguments(
	int count,
	...)
{
	/* The ellipsis only has to parse; the function reports the count it was given. */
	return count;
}

/* Checks that the longest sequence of characters that forms a token is taken. */
static void
check_longest_match(void)
{
	int x;
	int y;
	int a;
	int b;
	int sum;
	int difference;
	int shifted;
	int logical;
	int plus_after;

	/* Starts with small values whose arithmetic tells how the tokens were split. */
	x = 1;
	y = 2;
	a = 5;
	b = 3;
	shifted = 1;

	/* 6.1.5: the characters x+++y are the tokens x, ++, +, y, so x is incremented after the sum. */
	sum = x+++y;
	C90_CHECK(sum == 3);
	C90_CHECK(x == 2);

	/* 6.1.5: the characters a---b are the tokens a, --, -, b, so a is decremented after the difference. */
	difference = a---b;
	C90_CHECK(difference == 2);
	C90_CHECK(a == 4);

	/* 6.1.5: with a space the plus signs are two unary operators, - -b is minus of minus b. */
	difference = a - -b;
	C90_CHECK(difference == 7);
	sum = x + +y;
	C90_CHECK(sum == 4);

	/* 6.1.5: a plus and an increment written apart stay apart. */
	plus_after = x++ + ++y;
	C90_CHECK(plus_after == 5);
	C90_CHECK(x == 3);
	C90_CHECK(y == 3);

	/* 6.1.5: the characters <<= are one assignment operator and >>= is another. */
	shifted <<= 4;
	C90_CHECK(shifted == 16);
	shifted >>= 2;
	C90_CHECK(shifted == 4);

	/* 6.1.5: the characters && are one logical operator, and a single ampersand between two operands is a bitwise and. */
	logical = x && y;
	C90_CHECK(logical == 1);
	logical = (x & 3) && y;
	C90_CHECK(logical == 1);

	/* 6.1.5: the characters a=-1 are an assignment and a unary minus, since C90 has no operator =-. */
	a=-1;
	C90_CHECK(a == -1);
	a =+ 3;
	C90_CHECK(a == 3);

	/* 6.1.5: a number with a dot is one floating constant, not a member selection. */
	C90_CHECK(1.5e0 == 1.5);
	C90_CHECK(0x1e + 1 == 31);
}

/* Checks every operator in a small expression of its own. */
static void
check_operators(void)
{
	struct point point;
	struct point *pointer;
	int array[3];
	int a;
	int b;

	/* Starts with values that the operators below combine. */
	point.x = 3;
	point.y = 4;
	pointer = &point;
	array[0] = 10;
	array[1] = 20;
	array[2] = 30;
	a = 12;
	b = 5;

	/* 6.1.5: the member selection operators . and -> and the subscript operator. */
	C90_CHECK(point.x == 3);
	C90_CHECK(pointer->y == 4);
	C90_CHECK(array[1] == 20);

	/* 6.1.5: the arithmetic operators + - * / %. */
	C90_CHECK(a + b == 17);
	C90_CHECK(a - b == 7);
	C90_CHECK(a * b == 60);
	C90_CHECK(a / b == 2);
	C90_CHECK(a % b == 2);

	/* 6.1.5: the bitwise operators & | ^ ~ and the shifts << >>. */
	C90_CHECK((a & b) == 4);
	C90_CHECK((a | b) == 13);
	C90_CHECK((a ^ b) == 9);
	C90_CHECK(~a == -13);
	C90_CHECK((a << 2) == 48);
	C90_CHECK((a >> 2) == 3);

	/* 6.1.5: the relational operators < > <= >= and the equality operators == !=. */
	C90_CHECK((b < a) == 1);
	C90_CHECK((b > a) == 0);
	C90_CHECK((b <= 5) == 1);
	C90_CHECK((b >= 6) == 0);
	C90_CHECK((a == 12) == 1);
	C90_CHECK((a != 12) == 0);

	/* 6.1.5: the logical operators && || ! and the conditional operator ?: . */
	C90_CHECK((a && b) == 1);
	C90_CHECK((a || 0) == 1);
	C90_CHECK((!a) == 0);
	C90_CHECK((a > b ? a : b) == 12);

	/* 6.1.5: the assignment operators = *= /= %= += -= <<= >>= &= ^= |=. */
	a = 7;
	C90_CHECK(a == 7);
	a *= 2;
	C90_CHECK(a == 14);
	a /= 3;
	C90_CHECK(a == 4);
	a %= 3;
	C90_CHECK(a == 1);
	a += 8;
	C90_CHECK(a == 9);
	a -= 4;
	C90_CHECK(a == 5);
	a <<= 3;
	C90_CHECK(a == 40);
	a >>= 1;
	C90_CHECK(a == 20);
	a &= 12;
	C90_CHECK(a == 4);
	a ^= 5;
	C90_CHECK(a == 1);
	a |= 6;
	C90_CHECK(a == 7);

	/* 6.1.5: the increment and decrement operators in prefix and postfix form, and the address and indirection operators. */
	b = 5;
	C90_CHECK(b++ == 5);
	C90_CHECK(++b == 7);
	C90_CHECK(b-- == 7);
	C90_CHECK(--b == 5);
	C90_CHECK(*&b == 5);
	C90_CHECK(*array == 10);

	/* 6.1.5: the sizeof operator and the cast operator. */
	C90_CHECK(sizeof(int) == 4);
	C90_CHECK((char)65 == 'A');

	/* 6.1.5: the comma operator gives the value of its right operand. */
	b = (a = 1, a + 2);
	C90_CHECK(b == 3);
}

/* Checks the punctuators that separate and group. */
static void
check_punctuators(void)
{
	int count;
	int array[2][2] = { { 1, 2 }, { 3, 4 } };

	/* 6.1.6: the brackets index, the braces group initializers, the parentheses group and call. */
	C90_CHECK(array[1][0] == 3);
	C90_CHECK((1 + 2) * 3 == 9);

	/* 6.1.6: the ellipsis ends a parameter list, and the semicolon and comma separate. */
	count = count_arguments(2, 7, 8);
	C90_CHECK(count == 2);

	/* 6.1.6: the colon is used in the conditional operator, and the equal sign in the declarator initializer. */
	count = 1 ? 11 : 22;
	C90_CHECK(count == 11);
}
