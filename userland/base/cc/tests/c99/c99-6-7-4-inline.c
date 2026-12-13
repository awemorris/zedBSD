/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: inline functions (first unit).
 *
 * Clauses: 6.7.4.
 *
 * Procedure referenced: if every file scope declaration of a function in a
 * translation unit has the inline specifier without extern, the definition
 * there is an inline definition, which provides no external definition and
 * is an alternative the translator may use for a call in the same unit;
 * any other definition of the function with inline, such as one after a
 * declaration without inline or one with extern, is an external definition.
 * Which of the two a call uses is unspecified, so every function called
 * here has the same body in both units and an external definition in one of
 * them.  A function with internal linkage is a separate function in each
 * unit.
 */

#include "c99check.h"

/* A pointer to a function that takes nothing and returns an int. */
typedef int (*unit_function)(void);

/* A pointer to a function that takes one int and returns an int. */
typedef int (*unary_function)(int);

/* A pointer to a function that takes two ints and returns an int. */
typedef int (*binary_function)(int, int);

/*
 * Inline definition in this unit only: the external definition of the
 * function is in the second unit, which defines it with extern.
 */
inline int
plus_one(
	int value)
{
	return value + 1;
}

/* External definition in this unit: the definition has the specifier extern. */
extern inline int
times_three(
	int value)
{
	return value * 3;
}

/* The first declaration has no inline specifier, so the definition below is an external definition. */
int declared_first(int value);

/* The definition with the specifier inline, after a declaration that has none. */
inline int
declared_first(
	int value)
{
	return value + 7;
}

/* An inline definition, followed by a declaration with extern, which makes the definition an external one. */
inline int
shared_add(
	int left,
	int right)
{
	return left + right;
}

/* The declaration that makes the definition above an external definition. */
extern int shared_add(int left, int right);

/* A recursive function with an external definition in this unit and the same body in the second unit. */
extern inline int
factorial(
	int n)
{
	if (n <= 1)
		return 1;
	return n * factorial(n - 1);
}

/* A function with internal linkage that is a different function from the one of the same name in the second unit. */
static inline int
unit_id(void)
{
	return 1;
}

/*
 * A function with internal linkage may have a modifiable static object,
 * and each unit has an object of its own.
 */
static inline int
next_count(void)
{
	static int count;

	count++;
	return count;
}

/* The specifiers of a declaration may come in any order, and inline may follow the type. */
static int inline
order_swapped(
	int value)
{
	return value + 4;
}

/* Functions of the second unit. */
int b_plus_one(int value);
int b_times_three(int value);
int b_declared_first(int value);
int b_shared_add(int left, int right);
int b_factorial(int n);
int b_unit_id(void);
int b_next_count(void);
unit_function b_unit_function(void);
unary_function b_times_three_pointer(void);
binary_function b_shared_add_pointer(void);

/* Checks the calls of the functions that have an external definition in only one unit. */
static void check_external_definitions(void);

/* Checks the functions with internal linkage, which are separate in each unit. */
static void check_internal_linkage(void);

/* Checks that the address of a function with external linkage is the same in both units. */
static void check_addresses(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_external_definitions();
	check_internal_linkage();
	check_addresses();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-7-4-inline");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the calls of the functions that have an external definition in only one unit. */
static void
check_external_definitions(void)
{
	/* 6.7.4p6: the inline definition here may be used or the external definition of the other unit, with the same result. */
	C99_CHECK(plus_one(1) == 2);
	C99_CHECK(plus_one(-1) == 0);
	C99_CHECK(b_plus_one(41) == 42);

	/* 6.7.4p7: the definition with extern is the external definition, which the other unit may call. */
	C99_CHECK(times_three(5) == 15);
	C99_CHECK(b_times_three(5) == 15);

	/* 6.7.4p6: a declaration without inline before the definition makes the definition external, for the other unit too. */
	C99_CHECK(declared_first(1) == 8);
	C99_CHECK(b_declared_first(2) == 9);

	/* 6.7.4p6: a declaration with extern after an inline definition makes it external. */
	C99_CHECK(shared_add(3, 4) == 7);
	C99_CHECK(b_shared_add(30, 40) == 70);

	/* 6.7.4p6: a recursive function calls itself through the same rules. */
	C99_CHECK(factorial(5) == 120);
	C99_CHECK(b_factorial(5) == 120);
	C99_CHECK(factorial(1) == 1);

	/* 6.7.1: the order of the specifiers is free. */
	C99_CHECK(order_swapped(1) == 5);
}

/* Checks the functions with internal linkage, which are separate in each unit. */
static void
check_internal_linkage(void)
{
	int first_here;
	int first_there;
	int second_here;
	int second_there;
	unit_function here;
	unit_function there;

	/* 6.2.2p3: a function with internal linkage is not the function of the same name in another unit. */
	C99_CHECK(unit_id() == 1);
	C99_CHECK(b_unit_id() == 2);

	/* 6.7.4p3 and 6.2.4: the static object of such a function belongs to the function of that unit, so the counts do not mix. */
	first_here = next_count();
	first_there = b_next_count();
	second_here = next_count();
	second_there = b_next_count();
	C99_CHECK(first_here == 1);
	C99_CHECK(first_there == 1);
	C99_CHECK(second_here == 2);
	C99_CHECK(second_there == 2);
	C99_CHECK(next_count() == 3);

	/* 6.5.9: two functions with internal linkage have different addresses, and each works when called through its address. */
	here = unit_id;
	there = b_unit_function();
	C99_CHECK(here != there);
	C99_CHECK(here() == 1);
	C99_CHECK(there() == 2);
}

/* Checks that the address of a function with external linkage is the same in both units. */
static void
check_addresses(void)
{
	unary_function times;
	binary_function add;

	/* 6.2.2p2: the identifier of a function with external linkage denotes the same function in every unit. */
	times = times_three;
	C99_CHECK(times == b_times_three_pointer());
	C99_CHECK(times(4) == 12);

	/* 6.2.2p2: the same holds for a function that was first defined inline in the second unit. */
	add = shared_add;
	C99_CHECK(add == b_shared_add_pointer());
	C99_CHECK(add(5, 6) == 11);
}
