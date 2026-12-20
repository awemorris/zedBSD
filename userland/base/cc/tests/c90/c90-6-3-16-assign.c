/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: assignment operators.
 *
 * Clauses: 6.3.16.
 */

#include <limits.h>

#include "c90check.h"

/* A structure copied by assignment. */
struct record {
	int number;
	char name[4];
	double real;
};

/* A union copied by assignment. */
union cell {
	int integer;
	unsigned char bytes[4];
};

/* How many times the counting function was called. */
static int call_count;

/* Counts its call and returns zero, to show how many times a left operand was evaluated. */
static int counted_index(void);

/* The array whose element the counted index selects. */
static int selected[3];

/* Checks the simple assignment: value, type, conversion and grouping. */
static void check_simple(void);

/* Checks the compound assignments of arithmetic and bitwise operators. */
static void check_compound(void);

/* Checks that the left operand of a compound assignment is evaluated once. */
static void check_single_evaluation(void);

/* Checks the assignment of pointers, structures and unions. */
static void check_aggregates_and_pointers(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_simple();
	check_compound();
	check_single_evaluation();
	check_aggregates_and_pointers();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-16-assign");

	/* Ends with the status of the checks. */
	return status;
}

/* Counts its call and returns zero, to show how many times a left operand was evaluated. */
static int
counted_index(void)
{
	/* Records the call. */
	call_count++;

	/* Reports the index of the element used. */
	return 0;
}

/* Checks the simple assignment: value, type, conversion and grouping. */
static void
check_simple(void)
{
	int i;
	int j;
	int k;
	unsigned char byte;
	signed char negative;
	double real;
	float single;
	long wide;

	/* Starts every object at zero. */
	i = 0;
	j = 0;
	k = 0;
	byte = 0;
	negative = 0;
	real = 0.0;
	single = 0.0F;
	wide = 0;

	/* 6.3.16.1: the value of the assignment expression is the value the left operand has after the assignment. */
	C90_CHECK((i = 5) == 5);
	C90_CHECK(i == 5);
	C90_CHECK((j = i + 1) == 6);
	C90_CHECK(j == 6);

	/* 6.3.16.1: the right operand is converted to the type of the left operand, and the value is the converted one. */
	C90_CHECK((byte = 300) == 44);
	C90_CHECK(byte == 44);
	C90_CHECK((negative = 200) == -56);
	C90_CHECK((i = 3.7) == 3);
	C90_CHECK((i = -3.7) == -3);
	C90_CHECK((real = 5) == 5.0);
	C90_CHECK((single = 0.5) == 0.5F);
	C90_CHECK((wide = -1) == -1L);

	/* 6.3.16.1: the type of the expression is the type of the left operand. */
	C90_CHECK(sizeof(byte = 1) == sizeof(unsigned char));
	C90_CHECK(sizeof(i = 1.5) == sizeof(int));
	C90_CHECK(sizeof(real = 1) == sizeof(double));
	C90_CHECK(sizeof(wide = 1) == sizeof(long));

	/* 6.3.16: the assignment operators group from right to left, so a chain gives each object the same value. */
	i = j = k = 9;
	C90_CHECK(i == 9);
	C90_CHECK(j == 9);
	C90_CHECK(k == 9);
	i = real = 2.5;
	C90_CHECK(real == 2.5);
	C90_CHECK(i == 2);
	byte = i = 261;
	C90_CHECK(i == 261);
	C90_CHECK(byte == 5);

	/* 6.3.16: the assigned value can be used inside a larger expression. */
	k = (i = 4) + (j = 5);
	C90_CHECK(k == 9);
	C90_CHECK(i == 4);
	C90_CHECK(j == 5);
}

/* Checks the compound assignments of arithmetic and bitwise operators. */
static void
check_compound(void)
{
	int x;
	unsigned char byte;
	unsigned int word;
	double real;
	long wide;

	/* Starts the operands at values whose results are known. */
	x = 7;
	byte = 250;
	word = 0;
	real = 10.0;
	wide = 100;

	/* 6.3.16.2: a compound assignment is the same as the operation applied to the old value and the right operand. */
	x += 3;
	C90_CHECK(x == 10);
	x -= 4;
	C90_CHECK(x == 6);
	x *= 5;
	C90_CHECK(x == 30);
	x /= 4;
	C90_CHECK(x == 7);
	x %= 4;
	C90_CHECK(x == 3);

	/* 6.3.16.2: the right operand is a whole expression, so the multiplication is applied to its total. */
	x = 2;
	x *= 2 + 3;
	C90_CHECK(x == 10);
	x = 20;
	x -= 3 * 2;
	C90_CHECK(x == 14);
	x = 2;
	x <<= 1 + 1;
	C90_CHECK(x == 8);

	/* 6.3.16.2: the bitwise and shift forms combine the old value with the right operand. */
	x = 0xf0;
	x &= 0x3c;
	C90_CHECK(x == 0x30);
	x |= 0x03;
	C90_CHECK(x == 0x33);
	x ^= 0xff;
	C90_CHECK(x == 0xcc);
	x >>= 2;
	C90_CHECK(x == 0x33);
	x <<= 1;
	C90_CHECK(x == 0x66);

	/* 6.3.16.2: the operation is done in the converted type and the result is converted back to the left type. */
	byte += 10;
	C90_CHECK(byte == 4);
	byte -= 10;
	C90_CHECK(byte == 250);
	byte *= 2;
	C90_CHECK(byte == 244);
	word -= 1;
	C90_CHECK(word == 4294967295U);
	x = 5;
	x /= 2.0;
	C90_CHECK(x == 2);
	x = 1;
	x += 0.75;
	C90_CHECK(x == 1);
	x = 10;
	x *= 0.5;
	C90_CHECK(x == 5);
	real /= 4;
	C90_CHECK(real == 2.5);
	real += 1;
	C90_CHECK(real == 3.5);
#if ULONG_MAX > 0xffffffffUL
	wide *= 1000000000L;
	C90_CHECK(wide == 100000000000L);
#else
	wide *= 10000000L;
	C90_CHECK(wide == 1000000000L);
#endif

	/* 6.3.16.2: the value of a compound assignment is the new value of the left operand. */
	x = 1;
	C90_CHECK((x += 4) == 5);
	C90_CHECK((x *= 3) == 15);
	C90_CHECK(x == 15);
}

/* Checks that the left operand of a compound assignment is evaluated once. */
static void
check_single_evaluation(void)
{
	int index;
	int array[3];
	int *pointer;

	/* Starts the array and the counters. */
	array[0] = 10;
	array[1] = 20;
	array[2] = 30;
	selected[0] = 1;
	selected[1] = 2;
	selected[2] = 3;
	index = 0;
	call_count = 0;
	pointer = array;

	/* 6.3.16.2: the left operand of a compound assignment is evaluated only once, so its side effect happens once. */
	array[index++] += 1;
	C90_CHECK(array[0] == 11);
	C90_CHECK(index == 1);
	array[index++] *= 2;
	C90_CHECK(array[1] == 40);
	C90_CHECK(index == 2);

	/* 6.3.16.2: a function call in the left operand is made once. */
	selected[counted_index()] += 100;
	C90_CHECK(selected[0] == 101);
	C90_CHECK(call_count == 1);
	selected[counted_index()] <<= 1;
	C90_CHECK(selected[0] == 202);
	C90_CHECK(call_count == 2);

	/* 6.3.16.2: the same holds for an increment in a pointer expression. */
	*pointer++ += 5;
	C90_CHECK(array[0] == 16);
	C90_CHECK(pointer == array + 1);
	*pointer++ -= 5;
	C90_CHECK(array[1] == 35);
	C90_CHECK(pointer == array + 2);
}

/* Checks the assignment of pointers, structures and unions. */
static void
check_aggregates_and_pointers(void)
{
	int array[5];
	int *pointer;
	int *other;
	void *anything;
	struct record first;
	struct record second;
	union cell cell;
	union cell copy;
	int index;

	/* Builds the objects the assignments copy. */
	for (index = 0; index < 5; index++)
		array[index] = index;
	first.number = 7;
	first.name[0] = 'a';
	first.name[1] = 'b';
	first.name[2] = 'c';
	first.name[3] = '\0';
	first.real = 1.25;
	cell.integer = 0x01020304;

	/* 6.3.16.1: a pointer is assigned a pointer of its type, a void pointer or a null pointer constant. */
	pointer = array;
	other = pointer;
	C90_CHECK(other == array);
	anything = pointer;
	other = anything;
	C90_CHECK(other == array);
	pointer = 0;
	C90_CHECK(pointer == 0);

	/* 6.3.16.2: a compound assignment with the addition and the subtraction applies to a pointer and an integer. */
	pointer = array;
	pointer += 3;
	C90_CHECK(*pointer == 3);
	pointer -= 2;
	C90_CHECK(*pointer == 1);
	pointer += 4 - 3;
	C90_CHECK(*pointer == 2);

	/* 6.3.16.1: a structure is assigned as a whole, so every member is copied, the array member included. */
	second = first;
	C90_CHECK(second.number == 7);
	C90_CHECK(second.name[0] == 'a');
	C90_CHECK(second.name[2] == 'c');
	C90_CHECK(second.name[3] == '\0');
	C90_CHECK(second.real == 1.25);

	/* 6.3.16.1: the copy is independent of the original, so a change to one does not appear in the other. */
	second.number = 8;
	second.name[1] = 'X';
	C90_CHECK(first.number == 7);
	C90_CHECK(first.name[1] == 'b');
	C90_CHECK(second.name[1] == 'X');

	/* 6.3.16.1: an assignment of a structure has the value of the structure assigned, which can be selected from. */
	C90_CHECK((first = second).number == 8);
	C90_CHECK(first.name[1] == 'X');

	/* 6.3.16.1: a union is assigned as a whole, so all of its bytes are copied, in the byte order of the target. */
	copy = cell;
	C90_CHECK(copy.integer == 0x01020304);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	C90_CHECK(copy.bytes[0] == 1);
	C90_CHECK(copy.bytes[3] == 4);
#else
	C90_CHECK(copy.bytes[0] == 4);
	C90_CHECK(copy.bytes[3] == 1);
#endif
	copy.integer = 0;
	C90_CHECK(cell.integer == 0x01020304);
}
