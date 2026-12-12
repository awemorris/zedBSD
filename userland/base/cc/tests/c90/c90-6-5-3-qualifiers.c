/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: type qualifiers.
 *
 * Clauses: 6.5.3.
 *
 * The number of accesses to a volatile object cannot be observed from the
 * program itself, so only the values that the accesses read and write are
 * checked.
 */

#include "c90check.h"

/* A constant object at file scope with an initializer, readable but not assignable. */
static const int constant_table[3] = { 5, 6, 7 };

/* A constant object holding a structure value. */
static const struct {
	int first;
	char second;
} constant_pair = { 8, 'c' };

/* A volatile object at file scope, written and read by the checks. */
static volatile int volatile_counter;

/* A qualified type given a name by a typedef. */
typedef const volatile unsigned int register_value;

/* Reads the characters of a text through a pointer to constant characters and counts them. */
static int count_characters(const char *text);

/* Sums the integers of a table through a pointer to constant integers. */
static int sum_table(const int *table, int count);

/* Writes a value through a pointer to a volatile object. */
static void store_volatile(volatile int *target, int value);

/* Checks the constant objects and the values they hold. */
static void check_const_objects(void);

/* Checks the four combinations of a constant pointer and a constant pointed-to object. */
static void check_const_pointers(void);

/* Checks that the qualifiers added by a conversion do not change the values. */
static void check_conversions(void);

/* Checks the volatile objects. */
static void check_volatile(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_const_objects();
	check_const_pointers();
	check_conversions();
	check_volatile();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-5-3-qualifiers");

	/* Ends with the status of the checks. */
	return status;
}

/* Reads the characters of a text through a pointer to constant characters and counts them. */
static int
count_characters(
	const char *text)
{
	int count;

	/* Counts the characters before the terminator, reading only. */
	count = 0;
	while (text[count] != '\0')
		count++;

	/* Reports the length. */
	return count;
}

/* Sums the integers of a table through a pointer to constant integers. */
static int
sum_table(
	const int *table,
	int count)
{
	int index;
	int total;

	/* Adds the elements, reading only. */
	total = 0;
	for (index = 0; index < count; index++)
		total = total + table[index];

	/* Reports the sum. */
	return total;
}

/* Writes a value through a pointer to a volatile object. */
static void
store_volatile(
	volatile int *target,
	int value)
{
	/* Stores the value in the object the pointer designates. */
	*target = value;
}

/* Checks the constant objects and the values they hold. */
static void
check_const_objects(void)
{
	const int local_constant = 42;
	const double local_real = 2.5;
	const char local_text[] = "constant";
	int sum;

	/* Adds the elements of the table read through the const qualified objects. */
	sum = sum_table(constant_table, 3);

	/* 6.5.3: an object defined with const and an initializer holds that value for its whole life. */
	C90_CHECK(local_constant == 42);
	C90_CHECK(local_real == 2.5);
	C90_CHECK(constant_table[0] == 5);
	C90_CHECK(constant_table[2] == 7);
	C90_CHECK(constant_pair.first == 8);
	C90_CHECK(constant_pair.second == 'c');
	C90_CHECK(local_text[0] == 'c');
	C90_CHECK(sum == 18);

	/* 6.5.3: the qualifier does not change the size or the arithmetic of the type. */
	C90_CHECK(sizeof(local_constant) == sizeof(int));
	C90_CHECK(sizeof(const int) == sizeof(int));
	C90_CHECK(sizeof(constant_table) == 3 * sizeof(int));
	C90_CHECK(local_constant + 1 == 43);
	C90_CHECK(local_constant * 2 == 84);
	C90_CHECK(count_characters(local_text) == 8);

	/* 6.5.3: a qualified typedef name gives an object that is qualified too. */
	C90_CHECK(sizeof(register_value) == sizeof(unsigned int));
}

/* Checks the four combinations of a constant pointer and a constant pointed-to object. */
static void
check_const_pointers(void)
{
	int first;
	int second;
	const int *pointer_to_const;
	int *const constant_pointer = &second;
	const int *const constant_pointer_to_const = &first;
	int *plain;

	/* Gives the objects values and points the pointers at them. */
	first = 1;
	second = 2;
	pointer_to_const = &first;
	plain = &first;

	/* 6.5.3: a pointer to a const object can be changed to point elsewhere, and reads the object. */
	C90_CHECK(*pointer_to_const == 1);
	pointer_to_const = &second;
	C90_CHECK(*pointer_to_const == 2);

	/* 6.5.3: a const pointer cannot be changed, but the object it points to can, through it. */
	*plain = 10;
	C90_CHECK(first == 10);
	C90_CHECK(*pointer_to_const == 2);
	*constant_pointer = 3;
	C90_CHECK(second == 3);
	C90_CHECK(*constant_pointer == 3);

	/* 6.5.3: a const pointer to a const object can only be read through, and still designates the object. */
	C90_CHECK(*constant_pointer_to_const == 10);
	C90_CHECK(constant_pointer_to_const == &first);
	C90_CHECK(sizeof(constant_pointer) == sizeof(int *));
	C90_CHECK(sizeof(constant_pointer_to_const) == sizeof(int *));
}

/* Checks that the qualifiers added by a conversion do not change the values. */
static void
check_conversions(void)
{
	int array[3];
	int *plain;
	const int *constant;
	const char *text;
	volatile int *volatile_pointer;
	int index;

	/* Fills the array and takes pointers of different qualification to it. */
	for (index = 0; index < 3; index++)
		array[index] = index + 1;
	plain = array;
	constant = plain;
	text = "converted";
	volatile_pointer = plain;

	/* 6.5.3: a pointer to an object type converts to a pointer to the qualified type and designates the same object. */
	C90_CHECK(constant == plain);
	C90_CHECK(constant[1] == 2);
	C90_CHECK(sum_table(array, 3) == 6);
	C90_CHECK(count_characters("four") == 4);
	C90_CHECK(count_characters(text) == 9);

	/* 6.5.3: a cast removes a qualifier from the pointer, and a store through the result changes the object. */
	*(int *)constant = 20;
	C90_CHECK(array[0] == 20);
	*(int *)&constant[2] = 30;
	C90_CHECK(array[2] == 30);

	/* 6.5.3: a pointer to a volatile object designates the object, and the access through it sees the same value. */
	C90_CHECK(*volatile_pointer == 20);
	*volatile_pointer = 21;
	C90_CHECK(array[0] == 21);
	C90_CHECK((int *)volatile_pointer == plain);
}

/* Checks the volatile objects. */
static void
check_volatile(void)
{
	volatile int local;
	volatile unsigned char byte;
	volatile double real;
	volatile int array[2];
	int copy;

	/* Stores values through the volatile objects. */
	volatile_counter = 1;
	local = 5;
	byte = 250;
	real = 1.25;
	array[0] = 7;
	array[1] = 8;
	store_volatile(&local, 6);

	/* 6.5.3: a volatile object is read and written like another, and holds the values stored. */
	C90_CHECK(volatile_counter == 1);
	C90_CHECK(local == 6);
	C90_CHECK(byte == 250);
	C90_CHECK(real == 1.25);
	C90_CHECK(array[0] + array[1] == 15);

	/* 6.5.3: the arithmetic and the assignment operators work on a volatile object. */
	volatile_counter++;
	volatile_counter += 10;
	C90_CHECK(volatile_counter == 12);
	byte += 10;
	C90_CHECK(byte == 4);
	copy = local;
	local = copy + 1;
	C90_CHECK(local == 7);
	real = real * 2;
	C90_CHECK(real == 2.5);

	/* 6.5.3: the size and the type of a volatile object are those of the unqualified type. */
	C90_CHECK(sizeof(local) == sizeof(int));
	C90_CHECK(sizeof(real) == sizeof(double));
	C90_CHECK(sizeof(volatile char) == 1);
}
