/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: storage class specifiers.
 *
 * Clauses: 6.5.1.
 */

#include "c90check.h"

/* Declarations that put the storage class specifier before, between and after the type specifiers. */
int static before_one = 1;
static int before_two = 2;
long static unsigned after_three = 3;
static const int const_four = 4;
const static int const_five = 5;
unsigned static long long_six = 6;

/* An integer type given a second name with the typedef specifier, which is syntactically a storage class. */
typedef int tdef_int;

/* A qualified integer type given a name by a typedef declaration. */
typedef const int tdef_const_int;

/* A function type given a name, whose pointers are used in the checks. */
typedef int tdef_function(int);

/* An object with external linkage declared with extern and defined without a specifier. */
extern int external_seven;

/* Defines the object declared with extern above. */
int external_seven = 7;

/* A function with internal linkage defined with the static specifier. */
static int local_function(int value);

/* A function declared with the extern specifier at file scope, defined below without one. */
extern int declared_extern(int value);

/* A function whose parameter has the register storage class. */
static int register_parameter(register int count);

/* Checks the register and auto classes of block scope objects. */
static void check_register_and_auto(void);

/* Checks the static class of block scope objects. */
static void check_static_blocks(void);

/* Checks the specifiers at file scope in any order. */
static void check_specifier_order(void);

/* Checks the typedef specifier used as a storage class. */
static void check_typedefs(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_register_and_auto();
	check_static_blocks();
	check_specifier_order();
	check_typedefs();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-5-1-storage-class");

	/* Ends with the status of the checks. */
	return status;
}

/* A function with internal linkage defined with the static specifier. */
static int
local_function(
	int value)
{
	/* Reports the argument tripled. */
	return value * 3;
}

/* A function declared with the extern specifier at file scope, defined here without one. */
int
declared_extern(
	int value)
{
	/* Reports the argument plus ten. */
	return value + 10;
}

/* A function whose parameter has the register storage class. */
static int
register_parameter(
	register int count)
{
	register int total;

	/* Sums the numbers from one to the count in the register object. */
	total = 0;
	while (count > 0) {
		total = total + count;
		count--;
	}

	/* Reports the sum. */
	return total;
}

/* Checks the register and auto classes of block scope objects. */
static void
check_register_and_auto(void)
{
	register int counter;
	register double real;
	register char *cursor;
	register unsigned long wide;
	auto int automatic;
	auto const int constant = 9;
	char text[4];

	/* Gives the objects values and uses them in expressions that need no address. */
	counter = 5;
	real = 1.5;
	text[0] = 'a';
	text[1] = 'b';
	text[2] = 'c';
	text[3] = '\0';
	cursor = text;
	wide = 1UL;
	automatic = 3;

	/* 6.5.1: an object of the register class is an ordinary object with the value stored in it. */
	C90_CHECK(counter == 5);
	C90_CHECK(real == 1.5);
	C90_CHECK(*cursor == 'a');
	C90_CHECK(wide == 1UL);

	/* 6.5.1: it can be changed, incremented and used in expressions. */
	counter++;
	counter += 2;
	real = real * 2;
	cursor++;
	wide <<= 10;
	C90_CHECK(counter == 8);
	C90_CHECK(real == 3.0);
	C90_CHECK(*cursor == 'b');
	C90_CHECK(wide == 1024UL);

	/* 6.5.1: a register parameter holds the argument, and its changes do not reach the caller. */
	C90_CHECK(register_parameter(4) == 10);
	C90_CHECK(register_parameter(0) == 0);

	/* 6.5.1: an object of the auto class is the ordinary local object, with or without a qualifier. */
	C90_CHECK(automatic == 3);
	C90_CHECK(constant == 9);
	C90_CHECK(sizeof(automatic) == sizeof(int));
	C90_CHECK(sizeof(counter) == sizeof(int));
}

/* Checks the static class of block scope objects. */
static void
check_static_blocks(void)
{
	static int count;
	static int initialized = 100;
	static const char *name = "kept";
	static double table[3] = { 1.5, 2.5 };
	int call;

	/* Updates the static objects in a loop that is the stand-in for repeated calls. */
	for (call = 0; call < 3; call++) {
		static int calls;

		calls = calls + 1;
		count = count + calls;
		initialized = initialized + 1;
	}

	/* 6.5.1: a static object without an initializer is zero, and with an initializer starts with it. */
	C90_CHECK(count == 1 + 2 + 3);
	C90_CHECK(initialized == 103);
	C90_CHECK(name[0] == 'k');
	C90_CHECK(table[0] == 1.5);
	C90_CHECK(table[1] == 2.5);
	C90_CHECK(table[2] == 0.0);

	/* 6.5.1: a function with the extern and static specifiers can be called by name. */
	C90_CHECK(local_function(4) == 12);
	C90_CHECK(declared_extern(4) == 14);
	C90_CHECK(external_seven == 7);
}

/* Checks the specifiers at file scope in any order. */
static void
check_specifier_order(void)
{
	/* 6.5.1: the specifiers of a declaration may come in any order, so these have the same types and classes. */
	C90_CHECK(before_one == 1);
	C90_CHECK(before_two == 2);
	C90_CHECK(after_three == 3UL);
	C90_CHECK(const_four == 4);
	C90_CHECK(const_five == 5);
	C90_CHECK(long_six == 6UL);
	C90_CHECK(sizeof(after_three) == sizeof(unsigned long));
	C90_CHECK(sizeof(long_six) == sizeof(unsigned long));
	C90_CHECK(sizeof(before_one) == sizeof(int));
}

/* Checks the typedef specifier used as a storage class. */
static void
check_typedefs(void)
{
	tdef_int number;
	tdef_const_int constant = 15;
	tdef_function *function;
	int array[2];
	int *pointer;

	/* Gives the objects values through their named types. */
	number = 5;
	function = local_function;
	array[0] = 1;
	array[1] = 2;
	pointer = array;

	/* 6.5.1: a typedef name declares an object of the type it names, interchangeable with that type. */
	C90_CHECK(sizeof(tdef_int) == sizeof(int));
	C90_CHECK(sizeof(tdef_const_int) == sizeof(int));
	C90_CHECK(number == 5);
	C90_CHECK(constant == 15);
	pointer = &number;
	C90_CHECK(*pointer == 5);

	/* 6.5.1: a typedef of a function type gives a pointer type that can be called. */
	C90_CHECK(function(3) == 9);
	C90_CHECK((*function)(2) == 6);
	C90_CHECK(function == local_function);
}
