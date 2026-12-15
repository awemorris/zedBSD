/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: relational and equality operators.
 *
 * Clauses: 6.3.8, 6.3.9.
 */

#include <limits.h>
#include <stddef.h>

#include "c90check.h"

/* A structure whose members are compared by their addresses. */
struct ordered {
	int first;
	int second;
	int third;
};

/* Returns zero; its address is compared with other function addresses. */
static int zero_function(void);

/* Returns one; its address is compared with other function addresses. */
static int one_function(void);

/* Checks the result type and the values of the relational operators on arithmetic operands. */
static void check_relational(void);

/* Checks the equality operators on arithmetic operands. */
static void check_equality(void);

/* Checks the comparisons of pointers. */
static void check_pointers(void);

/* Checks the precedence and the grouping of the comparison operators. */
static void check_grouping(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_relational();
	check_equality();
	check_pointers();
	check_grouping();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-8-9-compare");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns zero; its address is compared with other function addresses. */
static int
zero_function(void)
{
	/* Reports zero. */
	return 0;
}

/* Returns one; its address is compared with other function addresses. */
static int
one_function(void)
{
	/* Reports one. */
	return 1;
}

/* Checks the result type and the values of the relational operators on arithmetic operands. */
static void
check_relational(void)
{
	int three;
	int five;
	unsigned int big;
	long negative;
	double real;

	/* Gives the operands values around each other. */
	three = 3;
	five = 5;
	big = 4000000000U;
	negative = -1L;
	real = 2.5;

	/* 6.3.8: each relational operator gives the int 1 when the relation holds and the int 0 when it does not. */
	C90_CHECK((three < five) == 1);
	C90_CHECK((five < three) == 0);
	C90_CHECK((three > five) == 0);
	C90_CHECK((five > three) == 1);
	C90_CHECK((three <= three) == 1);
	C90_CHECK((three <= 2) == 0);
	C90_CHECK((three >= three) == 1);
	C90_CHECK((three >= 4) == 0);

	/* 6.3.8: the result has type int. */
	C90_CHECK(sizeof(three < five) == sizeof(int));
	C90_CHECK(sizeof(real >= three) == sizeof(int));
	C90_CHECK(sizeof(big > negative) == sizeof(int));

	/* 6.3.8: the usual arithmetic conversions apply, so signed and unsigned operands compare by the converted type. */
	C90_CHECK((-1 < 0) == 1);
	C90_CHECK((-1 < 0U) == 0);
	C90_CHECK((negative < 1U) == (sizeof(long) > sizeof(int)));
	C90_CHECK((negative < 1UL) == 0);
	C90_CHECK((big > 0) == 1);
	C90_CHECK((big > negative) == (sizeof(long) > sizeof(int)));

	/* 6.3.8: floating and mixed operands compare by value. */
	C90_CHECK((real < 3) == 1);
	C90_CHECK((real > 2) == 1);
	C90_CHECK((real >= 2.5) == 1);
	C90_CHECK((real <= 2.4) == 0);
	C90_CHECK((-real < -2.4) == 1);
	C90_CHECK(('a' < 'b') == 1);
	C90_CHECK((INT_MIN < INT_MAX) == 1);
}

/* Checks the equality operators on arithmetic operands. */
static void
check_equality(void)
{
	int three;
	double real;
	unsigned char byte;
	signed char negative;

	/* Gives the operands values that are equal after the conversions. */
	three = 3;
	real = 3.0;
	byte = 255;
	negative = -1;

	/* 6.3.9: each equality operator gives the int 1 when the relation holds and the int 0 when it does not. */
	C90_CHECK((three == 3) == 1);
	C90_CHECK((three == 4) == 0);
	C90_CHECK((three != 3) == 0);
	C90_CHECK((three != 4) == 1);
	C90_CHECK(sizeof(three == 3) == sizeof(int));
	C90_CHECK(sizeof(real != three) == sizeof(int));

	/* 6.3.9: operands of different types are converted first, so an int equals the same double. */
	C90_CHECK((three == real) == 1);
	C90_CHECK((three == 3.0F) == 1);
	C90_CHECK((three == 3L) == 1);
	C90_CHECK((three == 3U) == 1);
	C90_CHECK((byte == 255) == 1);
	C90_CHECK((negative == -1) == 1);
	C90_CHECK((byte == negative) == 0);

	/* 6.3.9: a signed negative value is not equal to the unsigned value with the same bits when the widths differ; where long is as wide as int, the operands convert to unsigned long and are equal. */
	C90_CHECK((-1 == 4294967295U) == 1);
	C90_CHECK((-1 == 4294967295L) == (sizeof(long) == sizeof(int)));
	C90_CHECK((-1L == 4294967295U) == (sizeof(long) == sizeof(int)));

	/* 6.3.9: zero equals zero in every arithmetic type. */
	C90_CHECK((0 == 0.0) == 1);
	C90_CHECK((0 == 0U) == 1);
	C90_CHECK((0.0 == -0.0) == 1);
}

/* Checks the comparisons of pointers. */
static void
check_pointers(void)
{
	int array[5];
	struct ordered ordered;
	int *first;
	int *third;
	int *end;
	int *null_pointer;
	void *anything;
	char *bytes;
	int (*zero)(void);
	int (*one)(void);
	int other;

	/* Points at elements of one array, at members of one structure and at functions. */
	first = &array[0];
	third = &array[2];
	end = &array[5];
	null_pointer = 0;
	anything = &array[2];
	bytes = (char *)&array[2];
	zero = zero_function;
	one = one_function;
	other = 0;

	/* 6.3.8: pointers into the same array compare by the order of the elements. */
	C90_CHECK((first < third) == 1);
	C90_CHECK((third < first) == 0);
	C90_CHECK((third > first) == 1);
	C90_CHECK((first <= first) == 1);
	C90_CHECK((third >= third) == 1);
	C90_CHECK((third >= end) == 0);

	/* 6.3.8: the pointer one past the last element compares greater than every element pointer. */
	C90_CHECK((end > third) == 1);
	C90_CHECK((end > &array[4]) == 1);
	C90_CHECK((end - 1 == &array[4]) == 1);

	/* 6.3.8: pointers to the members of one structure compare in the order the members were declared. */
	C90_CHECK((&ordered.first < &ordered.second) == 1);
	C90_CHECK((&ordered.second < &ordered.third) == 1);
	C90_CHECK((&ordered.third > &ordered.first) == 1);

	/* 6.3.9: two pointers are equal when both are null or both point to the same object or function. */
	C90_CHECK((first == &array[0]) == 1);
	C90_CHECK((first == third) == 0);
	C90_CHECK((first != third) == 1);
	C90_CHECK((null_pointer == 0) == 1);
	C90_CHECK((null_pointer == (int *)0) == 1);
	C90_CHECK((null_pointer == NULL) == 1);
	C90_CHECK((first != 0) == 1);
	C90_CHECK((first != null_pointer) == 1);

	/* 6.3.9: pointers to different objects are unequal, and a pointer is equal to a void pointer to the same address. */
	C90_CHECK((&array[0] == &other) == 0);
	C90_CHECK((&other == &other) == 1);
	C90_CHECK((anything == third) == 1);
	C90_CHECK((third == anything) == 1);
	C90_CHECK((anything == (void *)bytes) == 1);
	C90_CHECK(((void *)first == (void *)&array) == 1);

	/* 6.3.9: function pointers compare equal when they point to the same function. */
	C90_CHECK((zero == zero_function) == 1);
	C90_CHECK((zero == one) == 0);
	C90_CHECK((zero != one) == 1);
	C90_CHECK((one == &one_function) == 1);
}

/* Checks the precedence and the grouping of the comparison operators. */
static void
check_grouping(void)
{
	int result;

	/* Gives the variable a value other than the results. */
	result = 5;

	/* 6.3.8: the relational operators bind tighter than the equality ones, so each side is compared first. */
	C90_CHECK((1 < 2 == 3 > 2) == 1);
	C90_CHECK((1 < 2 == 3 < 2) == 0);
	C90_CHECK((1 < 2 != 2 < 1) == 1);

	/* 6.3.8: the operators group from left to right, so a chain compares the result of the first comparison. */
	C90_CHECK((3 > 2 > 1) == 0);
	C90_CHECK((1 < 2 < 3) == 1);
	C90_CHECK((5 == 5 == 1) == 1);
	C90_CHECK((5 == 5 == 5) == 0);
	C90_CHECK((2 < 1 == 0) == 1);

	/* 6.3.8: the arithmetic operators bind tighter than the relational ones. */
	C90_CHECK((1 + 2 < 2 * 2) == 1);
	C90_CHECK((10 - 4 > 2 * 3) == 0);

	/* 6.3.8: a comparison used as a value takes part in arithmetic as the int 0 or 1. */
	result = (3 < 4) + (4 < 3) + (5 == 5);
	C90_CHECK(result == 2);
}
