/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: external definitions (first unit).
 *
 * Clauses: 6.7.1, 6.7.2.
 *
 * Function definitions in the old style, tentative definitions and the
 * definitions shared with the second unit.
 */

#include "c90check.h"

/* A structure defined in both units with the same members, so that objects of it are compatible across units. */
struct sample {
	int number;
	double real;
};

/* A tentative definition that is never given an initializer, so it is zero. */
int tentative_zero;

/* A tentative definition followed by a definition with an initializer, which is the definition. */
int tentative_then_defined;
int tentative_then_defined = 3;

/* Two tentative definitions in a row, followed by a use, with no initializer anywhere. */
int tentative_twice;
int tentative_twice;

/* A tentative definition of an internal object followed by its definition with an initializer. */
static int internal_tentative;
static int internal_tentative = 40;

/* An array defined by a tentative definition, which is zero in all of its elements. */
int tentative_array[3];

/* An object with an initializer in this unit, read by the second unit. */
int defined_here = 100;

/* Declarations of objects defined in the second unit. */
extern int defined_in_second;
extern int second_array[3];
extern struct sample second_sample;
extern double second_real;

/* Prototypes of functions the second unit defines in the old style, with parameters that are promoted. */
extern int old_add(int first, int second);
extern double old_scale(double factor);
extern int old_character(int letter);
extern long old_long(long first, int second);
extern int old_pointer(int *pointer, int index);

/* A prototype of a function the second unit defines with a void parameter list. */
extern int second_no_arguments(void);

/* A prototype of a function the second unit defines that returns a pointer. */
extern int *second_pointer_to_table(void);

/* A prototype of a function the second unit defines that reads an object defined in this unit. */
extern int second_reads_defined_here(void);

/* An old-style function definition in this unit, with its parameter declarations. */
static int old_style_local(first, second)
int first;
int second;
{
	/* Reports the sum of the two parameters. */
	return first + second;
}

/* An old-style function definition with parameters that are promoted when called without a prototype. */
static double old_style_promoted(single, small, letter)
float single;
short small;
char letter;
{
	/* Reports the sum of the three parameters, which came through the promotions. */
	return single + small + letter;
}

/* An old-style function definition whose parameters are declared in a different order than listed. */
static int old_style_reordered(first, second)
long second;
int first;
{
	/* Reports the first parameter minus the second one. */
	return (int)(first - second);
}

/* A function defined with a prototype and a void parameter list. */
static int prototype_void(void);

/* Checks the tentative definitions and the initializers. */
static void check_definitions(void);

/* Checks the functions defined in the old style in this unit. */
static void check_old_style_local(void);

/* Checks the definitions shared with the second unit. */
static void check_shared(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_definitions();
	check_old_style_local();
	check_shared();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-7-external");

	/* Ends with the status of the checks. */
	return status;
}

/* A function defined with a prototype and a void parameter list. */
static int
prototype_void(void)
{
	/* Reports a fixed value. */
	return 66;
}

/* Checks the tentative definitions and the initializers. */
static void
check_definitions(void)
{
	/* 6.7.2: a tentative definition with no initializer in the unit makes an object that is zero. */
	C90_CHECK(tentative_zero == 0);
	C90_CHECK(tentative_twice == 0);
	C90_CHECK(tentative_array[0] == 0);
	C90_CHECK(tentative_array[1] == 0);
	C90_CHECK(tentative_array[2] == 0);
	C90_CHECK(sizeof tentative_array == 3 * sizeof(int));

	/* 6.7.2: a tentative definition followed by a definition with an initializer is the definition with that value. */
	C90_CHECK(tentative_then_defined == 3);
	C90_CHECK(internal_tentative == 40);

	/* 6.7.2: an object defined with an initializer holds it, and can be changed like another object. */
	C90_CHECK(defined_here == 100);
	tentative_zero = 9;
	C90_CHECK(tentative_zero == 9);
	tentative_zero = 0;
}

/* Checks the functions defined in the old style in this unit. */
static void
check_old_style_local(void)
{
	float single;
	short small;
	char letter;
	long wide;

	/* Gives the arguments narrow types that the old-style definitions promote. */
	single = 1.5F;
	small = 3;
	letter = 'a';
	wide = 10;

	/* 6.7.1: a function defined with an identifier list and declarations of its parameters works like any function. */
	C90_CHECK(old_style_local(3, 4) == 7);
	C90_CHECK(old_style_local(-1, 1) == 0);

	/* 6.7.1: the parameters of an old-style function are promoted in the call, a float to a double, narrow ones to int. */
	C90_CHECK(old_style_promoted(single, small, letter) == 1.5 + 3 + 97);
	C90_CHECK(old_style_promoted(0.25F, -2, 'b') == 0.25 - 2 + 98);

	/* 6.7.1: the declarations of the parameters may come in an order other than the list of identifiers. */
	C90_CHECK(old_style_reordered(7, wide) == -3);

	/* 6.7.1: a function defined with a prototype and a void parameter list is called with no arguments. */
	C90_CHECK(prototype_void() == 66);
}

/* Checks the definitions shared with the second unit. */
static void
check_shared(void)
{
	int *table;
	int local[3];

	/* Gives the array the second unit reads through a pointer. */
	local[0] = 5;
	local[1] = 6;
	local[2] = 7;
	table = second_pointer_to_table();

	/* 6.7.2: an object defined with an initializer in the other unit is read here through its declaration. */
	C90_CHECK(defined_in_second == 200);
	C90_CHECK(second_array[0] == 11);
	C90_CHECK(second_array[2] == 33);
	C90_CHECK(second_sample.number == 9);
	C90_CHECK(second_sample.real == 2.5);
	C90_CHECK(second_real == 0.5);
	C90_CHECK(table == second_array);

	/* 6.7.1: functions defined in the old style in the other unit are called through prototypes with promoted types. */
	C90_CHECK(old_add(3, 4) == 7);
	C90_CHECK(old_scale(2.0) == 6.0);
	C90_CHECK(old_scale(0.5) == 1.5);
	C90_CHECK(old_character('a') == 97);
	C90_CHECK(old_long(10L, 5) == 15L);
	C90_CHECK(old_pointer(local, 2) == 7);

	/* 6.7.1: a function with a void parameter list defined in the other unit is called with no arguments. */
	C90_CHECK(second_no_arguments() == 77);

	/* 6.7.2: the other unit reads and changes an object defined here, since it has external linkage. */
	C90_CHECK(second_reads_defined_here() == 100);
	defined_here = 120;
	C90_CHECK(second_reads_defined_here() == 120);
	defined_here = 100;
}
