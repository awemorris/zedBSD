/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: inline functions (second unit).
 *
 * Clauses: 6.7.4.
 *
 * This unit holds the external definition of the function that the first
 * unit defines only inline, inline definitions of the functions that the
 * first unit defines externally, and functions with internal linkage that
 * have the names of the ones in the first unit.  It has no main function
 * and includes no header of the checks.
 */

/* A pointer to a function that takes nothing and returns an int. */
typedef int (*unit_function)(void);

/* A pointer to a function that takes one int and returns an int. */
typedef int (*unary_function)(int);

/* A pointer to a function that takes two ints and returns an int. */
typedef int (*binary_function)(int, int);

/* The external definition of the function that the first unit defines inline only. */
extern inline int
plus_one(
	int value)
{
	return value + 1;
}

/* An inline definition only, because the external definition is in the first unit. */
inline int
times_three(
	int value)
{
	return value * 3;
}

/* A declaration without inline, so the first unit's external definition is the one that is used. */
int declared_first(int value);

/* An inline definition only, because the external definition is in the first unit. */
inline int
shared_add(
	int left,
	int right)
{
	return left + right;
}

/* An inline definition only, because the external definition is in the first unit. */
inline int
factorial(
	int n)
{
	if (n <= 1)
		return 1;
	return n * factorial(n - 1);
}

/* A function with internal linkage with the name of the one in the first unit, but another body. */
static inline int
unit_id(void)
{
	return 2;
}

/* The counter of this unit, which is not the counter of the first unit. */
static inline int
next_count(void)
{
	static int count;

	count++;
	return count;
}

/* Calls the function that this unit defines with extern. */
int
b_plus_one(
	int value)
{
	return plus_one(value);
}

/* Calls the function that the first unit defines with extern. */
int
b_times_three(
	int value)
{
	return times_three(value);
}

/* Calls the function whose only definition is the external one of the first unit. */
int
b_declared_first(
	int value)
{
	return declared_first(value);
}

/* Calls the function that this unit defines inline and the first unit defines externally. */
int
b_shared_add(
	int left,
	int right)
{
	return shared_add(left, right);
}

/* Calls the recursive function. */
int
b_factorial(
	int n)
{
	return factorial(n);
}

/* Returns the identity of this unit. */
int
b_unit_id(void)
{
	return unit_id();
}

/* Returns the count of this unit, which counts calls of this unit only. */
int
b_next_count(void)
{
	return next_count();
}

/* Returns the address of the function of this unit that has internal linkage. */
unit_function
b_unit_function(void)
{
	return unit_id;
}

/* Returns the address of the function with external linkage that this unit defines inline. */
unary_function
b_times_three_pointer(void)
{
	return times_three;
}

/* Returns the address of the function with external linkage that this unit defines inline. */
binary_function
b_shared_add_pointer(void)
{
	return shared_add;
}
