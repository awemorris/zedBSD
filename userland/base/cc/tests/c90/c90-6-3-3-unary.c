/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the unary operators.
 *
 * Clauses: 6.3.3.1, 6.3.3.2, 6.3.3.3.
 */

#include <limits.h>

#include "c90check.h"

/* A structure whose member address is taken. */
struct record {
	int number;
	char letter;
};

/* Returns its argument plus one, whose address and indirection are used. */
static int add_one(int value);

/* Checks the prefix increment and decrement operators. */
static void check_prefix(void);

/* Checks the address and indirection operators. */
static void check_address_and_indirection(void);

/* Checks the unary plus and minus operators. */
static void check_plus_and_minus(void);

/* Checks the complement and the logical negation operators. */
static void check_complement_and_not(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_prefix();
	check_address_and_indirection();
	check_plus_and_minus();
	check_complement_and_not();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-3-unary");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns its argument plus one, whose address and indirection are used. */
static int
add_one(
	int value)
{
	/* Reports the argument plus one. */
	return value + 1;
}

/* Checks the prefix increment and decrement operators. */
static void
check_prefix(void)
{
	int i;
	int taken;
	double real;
	unsigned char byte;
	int array[3];
	int *pointer;

	/* Gives the objects the values the operators change. */
	i = 5;
	real = 0.5;
	byte = 254;
	array[0] = 1;
	array[1] = 2;
	array[2] = 3;
	pointer = array;

	/* 6.3.3.1: the value of a prefix increment is the operand after it has been increased. */
	taken = ++i;
	C90_CHECK(taken == 6);
	C90_CHECK(i == 6);

	/* 6.3.3.1: the value of a prefix decrement is the operand after it has been decreased. */
	taken = --i;
	C90_CHECK(taken == 5);
	C90_CHECK(i == 5);

	/* 6.3.3.1: the operators add or subtract one for any arithmetic type, floating included. */
	++real;
	C90_CHECK(real == 1.5);
	--real;
	--real;
	C90_CHECK(real == -0.5);

	/* 6.3.3.1: a prefix increment of a narrow unsigned object wraps around after the largest value. */
	++byte;
	C90_CHECK(byte == 255);
	++byte;
	C90_CHECK(byte == 0);
	--byte;
	C90_CHECK(byte == 255);

	/* 6.3.3.1: a prefix operator on a pointer moves it by one element, and the indirection reads the moved target. */
	C90_CHECK(*++pointer == 2);
	C90_CHECK(*++pointer == 3);
	C90_CHECK(*--pointer == 2);
	C90_CHECK(pointer == array + 1);

	/* 6.3.3.1: the new value can be used in the same expression with another object. */
	i = 1;
	taken = ++i + 10;
	C90_CHECK(taken == 12);
	C90_CHECK(i == 2);
}

/* Checks the address and indirection operators. */
static void
check_address_and_indirection(void)
{
	int object;
	int *pointer;
	int array[3];
	struct record record;
	struct record *record_pointer;
	int (*function)(int);
	int **pointer_to_pointer;

	/* Gives the objects the values the addresses designate. */
	object = 21;
	pointer = &object;
	array[0] = 4;
	array[1] = 5;
	array[2] = 6;
	record.number = 8;
	record.letter = 'r';
	record_pointer = &record;
	function = &add_one;
	pointer_to_pointer = &pointer;

	/* 6.3.3.2: the address operator gives a pointer to its operand, and the indirection gives the object back. */
	C90_CHECK(*&object == 21);
	C90_CHECK(*pointer == 21);
	C90_CHECK(&*pointer == pointer);
	C90_CHECK(pointer == &object);

	/* 6.3.3.2: the indirection yields an lvalue, so an assignment through it changes the object. */
	*pointer = 22;
	C90_CHECK(object == 22);
	(*pointer)++;
	C90_CHECK(object == 23);
	**pointer_to_pointer = 24;
	C90_CHECK(object == 24);
	C90_CHECK(*pointer_to_pointer == pointer);

	/* 6.3.3.2: the address of an element is the address of the array moved by the index. */
	C90_CHECK(&array[2] == array + 2);
	C90_CHECK(*&array[1] == 5);
	C90_CHECK(*array == 4);
	C90_CHECK(*(array + 1) == 5);

	/* 6.3.3.2: the address of a member is a pointer to the member's type. */
	C90_CHECK(*&record.number == 8);
	C90_CHECK(&record_pointer->letter == &record.letter);
	C90_CHECK(sizeof(&record.letter) == sizeof(char *));
	C90_CHECK(sizeof(&record) == sizeof(struct record *));

	/* 6.3.3.2: the address operator and the indirection of a function pointer are both allowed on functions. */
	C90_CHECK((*function)(1) == 2);
	C90_CHECK((**function)(1) == 2);
	C90_CHECK((*add_one)(1) == 2);
	C90_CHECK((&add_one)(1) == 2);
	C90_CHECK(function == add_one);
}

/* Checks the unary plus and minus operators. */
static void
check_plus_and_minus(void)
{
	int positive;
	int negative;
	unsigned int one_unsigned;
	unsigned int zero_unsigned;
	unsigned char byte;
	char plain;
	double real;
	float single;

	/* Gives the operands values that show the sign and the type of the result. */
	positive = 5;
	negative = -5;
	one_unsigned = 1;
	zero_unsigned = 0;
	byte = 1;
	plain = 'a';
	real = 1.5;
	single = 0.25F;

	/* 6.3.3.3: the unary plus gives the value of its promoted operand. */
	C90_CHECK(+positive == 5);
	C90_CHECK(+negative == -5);
	C90_CHECK(+real == 1.5);
	C90_CHECK(sizeof(+plain) == sizeof(int));
	C90_CHECK(sizeof(+byte) == sizeof(int));
	C90_CHECK(sizeof(+single) == sizeof(float));
	C90_CHECK(sizeof(+real) == sizeof(double));

	/* 6.3.3.3: the unary minus gives the negative of its promoted operand. */
	C90_CHECK(-positive == -5);
	C90_CHECK(-negative == 5);
	C90_CHECK(-(-positive) == 5);
	C90_CHECK(- -positive == 5);
	C90_CHECK(-real == -1.5);
	C90_CHECK(-single == -0.25F);

	/* 6.3.3.3: the minus of an operand of a narrow unsigned type is an int, since the operand is promoted first. */
	C90_CHECK(-byte == -1);
	C90_CHECK(sizeof(-byte) == sizeof(int));

	/* 6.3.3.3: the minus of an unsigned operand is computed modulo the range, so it is never negative. */
	C90_CHECK(-one_unsigned == UINT_MAX);
	C90_CHECK(-zero_unsigned == 0);
	C90_CHECK(-one_unsigned > 0);
	C90_CHECK(-2UL == ULONG_MAX - 1UL);

	/* 6.3.3.3: the minus of the largest int is representable, and of zero is zero in every type. */
	C90_CHECK(-INT_MAX == -2147483647);
	C90_CHECK(-0 == 0);
	C90_CHECK(-0.0 == 0.0);
}

/* Checks the complement and the logical negation operators. */
static void
check_complement_and_not(void)
{
	int zero;
	int five;
	unsigned int unsigned_zero;
	unsigned long long_zero;
	unsigned char byte;
	int *null_pointer;
	int *pointer;
	int object;
	double real_zero;
	double real;

	/* Gives the operands values that show the bits and the truth of the result. */
	zero = 0;
	five = 5;
	unsigned_zero = 0;
	long_zero = 0;
	byte = 0x0f;
	object = 1;
	null_pointer = 0;
	pointer = &object;
	real_zero = 0.0;
	real = 0.25;

	/* 6.3.3.3: the complement inverts every bit of the promoted operand. */
	C90_CHECK(~zero == -1);
	C90_CHECK(~five == -6);
	C90_CHECK(~~five == 5);
	C90_CHECK(~unsigned_zero == UINT_MAX);
	C90_CHECK(~long_zero == ULONG_MAX);
	C90_CHECK(~0U == 4294967295U);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(~0UL == 18446744073709551615UL);
#else
	C90_CHECK(~0UL == 4294967295UL);
#endif

	/* 6.3.3.3: the complement of a narrow operand is that of the promoted int, so the high bits are set. */
	C90_CHECK(~byte == -16);
	C90_CHECK(sizeof(~byte) == sizeof(int));
	C90_CHECK((unsigned char)~byte == 0xf0);

	/* 6.3.3.3: the logical negation gives 1 for an operand equal to zero and 0 for any other operand. */
	C90_CHECK((!zero) == 1);
	C90_CHECK((!five) == 0);
	C90_CHECK((!-1) == 0);
	C90_CHECK((!!five) == 1);
	C90_CHECK((!!zero) == 0);

	/* 6.3.3.3: the logical negation of a floating or pointer operand compares it with zero or the null pointer. */
	C90_CHECK((!real_zero) == 1);
	C90_CHECK((!real) == 0);
	C90_CHECK((!null_pointer) == 1);
	C90_CHECK((!pointer) == 0);

	/* 6.3.3.3: the result of the logical negation has type int, whatever the type of its operand. */
	C90_CHECK(sizeof(!real) == sizeof(int));
	C90_CHECK(sizeof(!long_zero) == sizeof(int));
	C90_CHECK(sizeof(!pointer) == sizeof(int));
}
