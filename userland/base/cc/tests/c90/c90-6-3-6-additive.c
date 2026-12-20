/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: additive operators.
 *
 * Clauses: 6.3.6.
 */

#include <limits.h>
#include <stddef.h>

#include "c90check.h"

/* A structure whose size is not a power of two, so that pointer scaling is visible. */
struct triple {
	char first;
	char second;
	char third;
};

/* A structure of ints used for the scaling by a larger size. */
struct wide {
	int numbers[5];
};

/* Checks the addition and the subtraction of arithmetic operands. */
static void check_arithmetic(void);

/* Checks the addition and the subtraction of an integer and a pointer. */
static void check_pointer_and_integer(void);

/* Checks the subtraction of two pointers into one array. */
static void check_pointer_difference(void);

/* Checks pointers that point one past the last element of an array. */
static void check_one_past_the_end(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_arithmetic();
	check_pointer_and_integer();
	check_pointer_difference();
	check_one_past_the_end();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-6-additive");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the addition and the subtraction of arithmetic operands. */
static void
check_arithmetic(void)
{
	int five;
	unsigned int zero_unsigned;
	long big;
	double real;

	/* Gives the operands values that show the result type and the wrap. */
	five = 5;
	zero_unsigned = 0;
#if ULONG_MAX > 0xffffffffUL
	big = 4000000000L;
#else
	big = 1000000000L;
#endif
	real = 2.5;

	/* 6.3.6: the sum and the difference of integers are the mathematical ones when they fit. */
	C90_CHECK(five + 7 == 12);
	C90_CHECK(five - 7 == -2);
	C90_CHECK(-five - five == -10);
	C90_CHECK(five - -five == 10);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(big + big == 8000000000L);
	C90_CHECK(big - 4000000001L == -1L);
#else
	C90_CHECK(big + big == 2000000000L);
	C90_CHECK(big - 1000000001L == -1L);
#endif

	/* 6.3.6: the sum of unsigned operands is reduced modulo one more than the maximum. */
	C90_CHECK(zero_unsigned - 1U == UINT_MAX);
	C90_CHECK(UINT_MAX + 1U == 0U);
	C90_CHECK(UINT_MAX + 2U == 1U);
	C90_CHECK(0UL - 1UL == ULONG_MAX);

	/* 6.3.6: the operands are converted to a common type, so an int and a double give a double. */
	C90_CHECK(five + real == 7.5);
	C90_CHECK(real - five == -2.5);
	C90_CHECK(sizeof(five + real) == sizeof(double));
	C90_CHECK(sizeof(five - big) == sizeof(long));
	C90_CHECK(0.1 + 0.2 > 0.29999999 && 0.1 + 0.2 < 0.30000001);

	/* 6.3.6: the operators group from left to right. */
	C90_CHECK(10 - 3 - 2 == 5);
	C90_CHECK(10 - (3 - 2) == 9);
	C90_CHECK(1 + 2 - 3 + 4 == 4);
}

/* Checks the addition and the subtraction of an integer and a pointer. */
static void
check_pointer_and_integer(void)
{
	int numbers[6];
	char letters[6];
	struct triple triples[4];
	struct wide wides[3];
	int *number_pointer;
	char *letter_pointer;
	struct triple *triple_pointer;
	struct wide *wide_pointer;
	int index;
	long step;

	/* Fills the arrays with values that tell the elements apart and points at their starts. */
	for (index = 0; index < 6; index++) {
		numbers[index] = index * 11;
		letters[index] = (char)('a' + index);
	}
	for (index = 0; index < 4; index++) {
		triples[index].first = 'x';
		triples[index].second = 'y';
		triples[index].third = 'z';
	}
	number_pointer = numbers;
	letter_pointer = letters;
	triple_pointer = triples;
	wide_pointer = wides;
	step = 2;

	/* 6.3.6: a pointer plus an integer points that many elements further, in either order of the operands. */
	C90_CHECK(*(number_pointer + 3) == 33);
	C90_CHECK(*(3 + number_pointer) == 33);
	C90_CHECK(*(letter_pointer + 4) == 'e');
	C90_CHECK(number_pointer + step == &numbers[2]);
	C90_CHECK(*(number_pointer + step) == 22);

	/* 6.3.6: a pointer minus an integer points that many elements back. */
	number_pointer = &numbers[5];
	C90_CHECK(*(number_pointer - 1) == 44);
	C90_CHECK(number_pointer - 5 == numbers);
	C90_CHECK(*(number_pointer - step) == 33);
	letter_pointer = &letters[3];
	C90_CHECK(*(letter_pointer - 3) == 'a');

	/* 6.3.6: adding zero gives the same pointer. */
	C90_CHECK(number_pointer + 0 == number_pointer);
	C90_CHECK(number_pointer - 0 == number_pointer);

	/* 6.3.6: the integer is scaled by the size of the pointed-to type, so the byte distance is that size per step. */
	number_pointer = numbers;
	C90_CHECK((char *)(number_pointer + 1) - (char *)number_pointer == (long)sizeof(int));
	C90_CHECK((char *)(number_pointer + 3) - (char *)number_pointer == 3 * (long)sizeof(int));
	C90_CHECK((char *)(triple_pointer + 2) - (char *)triple_pointer == 6);
	C90_CHECK((char *)(wide_pointer + 2) - (char *)wide_pointer == 2 * (long)sizeof(struct wide));
	C90_CHECK(sizeof(struct wide) == 5 * sizeof(int));

	/* 6.3.6: the sum is a pointer to the same type, so it can be dereferenced and assigned through. */
	*(number_pointer + 1) = 1000;
	C90_CHECK(numbers[1] == 1000);
	*(triple_pointer + 1) = triples[0];
	C90_CHECK((char *)(triple_pointer + 1) == (char *)&triples[1]);

	/* 6.3.6: an increment of a pointer in a loop visits each element in turn. */
	index = 0;
	for (number_pointer = numbers; number_pointer < numbers + 6; number_pointer++)
		index = index + 1;
	C90_CHECK(index == 6);
}

/* Checks the subtraction of two pointers into one array. */
static void
check_pointer_difference(void)
{
	int numbers[8];
	char letters[8];
	struct triple triples[5];
	int *first;
	int *second;
	ptrdiff_t difference;
	long as_long;

	/* Points at two elements of the arrays. */
	first = &numbers[1];
	second = &numbers[6];

	/* 6.3.6: the difference of two pointers into one array is the number of elements between them. */
	difference = second - first;
	C90_CHECK(difference == 5);
	difference = first - second;
	C90_CHECK(difference == -5);
	C90_CHECK(&numbers[7] - &numbers[0] == 7);
	C90_CHECK(&letters[5] - &letters[2] == 3);
	C90_CHECK(&triples[4] - &triples[1] == 3);
	C90_CHECK(first - first == 0);

	/* 6.3.6: the difference does not depend on the element size, unlike the difference in bytes. */
	C90_CHECK((char *)&numbers[6] - (char *)&numbers[1] == 5 * (long)sizeof(int));
	C90_CHECK((char *)&triples[4] - (char *)&triples[1] == 9);

	/* 6.3.6: the type of the difference is ptrdiff_t, a signed integer type that holds it. */
	C90_CHECK(sizeof(second - first) == sizeof(ptrdiff_t));
	C90_CHECK(sizeof(ptrdiff_t) == sizeof(long));
	as_long = second - first;
	C90_CHECK(as_long == 5L);
	C90_CHECK(first - second < 0);

	/* 6.3.6: the sum of a pointer and the difference of two pointers into the same array lands on the second pointer. */
	C90_CHECK(first + (second - first) == second);
	C90_CHECK(second - (second - first) == first);
}

/* Checks pointers that point one past the last element of an array. */
static void
check_one_past_the_end(void)
{
	int numbers[4];
	char text[] = "abc";
	int *cursor;
	int *end;
	char *letter;
	int count;
	int index;

	/* Fills the array and takes the pointer one past its last element. */
	for (index = 0; index < 4; index++)
		numbers[index] = index + 1;
	end = &numbers[4];
	count = 0;

	/* 6.3.6: a pointer one past the last element can be computed and compared, but is not dereferenced. */
	C90_CHECK(end == numbers + 4);
	C90_CHECK(end - numbers == 4);
	C90_CHECK(end > &numbers[3]);
	C90_CHECK(end - 1 == &numbers[3]);
	C90_CHECK(*(end - 1) == 4);

	/* 6.3.6: a loop that stops at the one-past pointer visits every element exactly once. */
	for (cursor = numbers; cursor != end; cursor++)
		count = count + *cursor;
	C90_CHECK(count == 10);

	/* 6.3.6: the one-past pointer of a string stops a walk at its terminator. */
	count = 0;
	for (letter = text; letter != text + sizeof text - 1; letter++)
		count = count + 1;
	C90_CHECK(count == 3);
	C90_CHECK(*(text + sizeof text - 1) == '\0');
}
