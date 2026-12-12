/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the postfix increment and decrement operators.
 *
 * Clauses: 6.3.2.4.
 */

#include "c90check.h"

/* A structure whose member is incremented through the selection operators. */
struct counter {
	int count;
	unsigned char byte;
};

/* Checks the value and the side effect of the postfix operators on integer and floating objects. */
static void check_arithmetic(void);

/* Checks the postfix operators on pointers. */
static void check_pointers(void);

/* Checks the postfix operators on members, elements and narrow types. */
static void check_compound_objects(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_arithmetic();
	check_pointers();
	check_compound_objects();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-2-4-postfix");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the value and the side effect of the postfix operators on integer and floating objects. */
static void
check_arithmetic(void)
{
	int i;
	int j;
	int taken;
	long wide;
	double real;
	float single;

	/* Gives the objects the values the operators change. */
	i = 5;
	j = 10;
	wide = -1L;
	real = 1.5;
	single = 2.0F;

	/* 6.3.2.4: the value of a postfix increment is the operand before the change, and the operand is then increased. */
	taken = i++;
	C90_CHECK(taken == 5);
	C90_CHECK(i == 6);

	/* 6.3.2.4: the value of a postfix decrement is the operand before the change, and the operand is then decreased. */
	taken = j--;
	C90_CHECK(taken == 10);
	C90_CHECK(j == 9);

	/* 6.3.2.4: the operators work on every arithmetic type, adding or subtracting one. */
	wide++;
	C90_CHECK(wide == 0L);
	wide--;
	C90_CHECK(wide == -1L);
	taken = (int)real++;
	C90_CHECK(taken == 1);
	C90_CHECK(real == 2.5);
	single--;
	C90_CHECK(single == 1.0F);

	/* 6.3.2.4: the side effect of a postfix operator in a statement is finished at the end of the statement. */
	i = 1;
	j = i++ + 10;
	C90_CHECK(j == 11);
	C90_CHECK(i == 2);

	/* 6.3.2.4: two different objects may be changed in one expression, each by its own operator. */
	i = 3;
	j = 4;
	taken = i++ * j--;
	C90_CHECK(taken == 12);
	C90_CHECK(i == 4);
	C90_CHECK(j == 3);

	/* 6.3.2.4: the sequence point at the logical and makes the change visible to its right operand. */
	i = 0;
	taken = (i++ == 0) && (i == 1);
	C90_CHECK(taken == 1);

	/* 6.3.2.4: an increment that stays within the range of the type is exact. */
	i = 2147483646;
	i++;
	C90_CHECK(i == 2147483647);
}

/* Checks the postfix operators on pointers. */
static void
check_pointers(void)
{
	int array[4];
	int *pointer;
	int *start;
	int taken;
	char text[] = "abc";
	char *cursor;
	int index;

	/* Fills the array and points into it. */
	for (index = 0; index < 4; index++)
		array[index] = (index + 1) * 10;
	pointer = array;
	start = array;
	cursor = text;
	index = 0;

	/* 6.3.2.4: a postfix increment of a pointer moves it by one element and gives its previous value. */
	C90_CHECK(pointer++ == start);
	C90_CHECK(pointer == start + 1);
	C90_CHECK(pointer-- == start + 1);
	C90_CHECK(pointer == start);

	/* 6.3.2.4: the indirection of a postfix increment reads the element the pointer pointed to, then advances. */
	taken = *pointer++;
	C90_CHECK(taken == 10);
	C90_CHECK(*pointer == 20);
	taken = *pointer++;
	C90_CHECK(taken == 20);
	C90_CHECK(pointer == array + 2);

	/* 6.3.2.4: an assignment through a postfix increment fills the objects in order. */
	pointer = array;
	*pointer++ = 1;
	*pointer++ = 2;
	C90_CHECK(array[0] == 1);
	C90_CHECK(array[1] == 2);
	C90_CHECK(pointer == array + 2);

	/* 6.3.2.4: incrementing the object pointed to is different from incrementing the pointer. */
	pointer = array;
	(*pointer)++;
	C90_CHECK(array[0] == 2);
	C90_CHECK(pointer == array);

	/* 6.3.2.4: the walk of a string with a postfix increment stops at the terminator. */
	taken = 0;
	while (*cursor++ != '\0')
		taken++;
	C90_CHECK(taken == 3);
	C90_CHECK(cursor == text + 4);

	/* 6.3.2.4: a subscript with a postfix increment of its index reads the elements in turn. */
	taken = array[index++];
	C90_CHECK(taken == 2);
	taken = array[index++];
	C90_CHECK(taken == 2);
	taken = array[index++];
	C90_CHECK(taken == 30);
	C90_CHECK(index == 3);
}

/* Checks the postfix operators on members, elements and narrow types. */
static void
check_compound_objects(void)
{
	struct counter counter;
	struct counter *pointer;
	int array[3];
	unsigned char byte;
	signed char negative;
	int old_value;

	/* Gives the objects the values the operators change. */
	counter.count = 7;
	counter.byte = 255;
	pointer = &counter;
	array[0] = 1;
	array[1] = 2;
	array[2] = 3;
	byte = 255;
	negative = -128;
	old_value = 0;

	/* 6.3.2.4: the operators apply to members selected with the dot and the arrow, and to elements. */
	old_value = counter.count++;
	C90_CHECK(old_value == 7);
	C90_CHECK(counter.count == 8);
	old_value = pointer->count--;
	C90_CHECK(old_value == 8);
	C90_CHECK(counter.count == 7);
	array[1]++;
	C90_CHECK(array[1] == 3);
	old_value = array[2]--;
	C90_CHECK(old_value == 3);
	C90_CHECK(array[2] == 2);

	/* 6.3.2.4: the object of an unsigned narrow type wraps around after the largest value. */
	old_value = byte++;
	C90_CHECK(old_value == 255);
	C90_CHECK(byte == 0);
	old_value = counter.byte++;
	C90_CHECK(old_value == 255);
	C90_CHECK(counter.byte == 0);
	byte--;
	C90_CHECK(byte == 255);

	/* 6.3.2.4: the object of a signed narrow type at its minimum decremented gives the implementation-defined wrapped value. */
	negative++;
	C90_CHECK(negative == -127);
	negative--;
	negative--;
	C90_CHECK(negative == 127);
}
