/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: linkage of identifiers (second unit).
 *
 * Clauses: 6.1.2.2.
 *
 * This unit has no main; the first unit calls the functions defined here.
 */

/* An object with internal linkage; the first unit has another object of the same name. */
static int shared_count = 2;

/* An object with external linkage that the first unit declares with extern. */
int linkage_in_second = 77;

/* An array with external linkage that the first unit declares without a size. */
int linkage_table[3] = { 1, 2, 3 };

/* An object with external linkage that the first unit finds from a block scope declaration. */
int linkage_defined_late = 9;

/* The object of external linkage that the first unit defines, declared here. */
extern int linkage_external;

/* A function with internal linkage; the first unit has another function of the same name. */
static int local_helper(void);

/* A function with external linkage that doubles its argument. */
int linkage_second_function(int value);

/* Reports the internal object of this unit. */
int linkage_second_shared_count(void);

/* Increments the external object defined in the first unit. */
void linkage_second_increment(void);

/* Gives the address of the internal helper of this unit. */
int (*linkage_second_helper_pointer(void))(void);

/* A function with internal linkage; the first unit has another function of the same name. */
static int
local_helper(void)
{
	/* Reports the value that identifies this unit's helper. */
	return 222;
}

/*
 * Doubles the argument.
 */
int
linkage_second_function(
	int value)
{
	/* Reports the doubled value. */
	return value * 2;
}

/*
 * Reports the internal object of this unit.
 */
int
linkage_second_shared_count(void)
{
	/* Reports the object of this unit, not the first unit's object of the same name. */
	return shared_count;
}

/*
 * Increments the external object defined in the first unit.
 */
void
linkage_second_increment(void)
{
	/* Changes the object with external linkage defined in the other unit. */
	linkage_external = linkage_external + 1;
}

/*
 * Gives the address of the internal helper of this unit.
 */
int (*linkage_second_helper_pointer(void))(void)
{
	/* Reports the address of the function with internal linkage. */
	return local_helper;
}
