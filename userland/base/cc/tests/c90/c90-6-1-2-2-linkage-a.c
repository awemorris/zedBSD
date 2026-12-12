/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: linkage of identifiers (first unit).
 *
 * Clauses: 6.1.2.2.
 *
 * External names are used in full: the implementation treats every
 * character and the case of an external name as significant.
 */

#include "c90check.h"

/* An object with internal linkage; the second unit has another object of the same name. */
static int shared_count = 1;

/* An object with external linkage, defined here and used by the second unit. */
int linkage_external = 10;

/* An object with internal linkage that a block scope extern declaration must find. */
static int hidden_static = 5;

/* An array with external linkage defined in the second unit; its size is not known here. */
extern int linkage_table[];

/* An object with external linkage defined in the second unit only. */
extern int linkage_in_second;

/* A function with internal linkage; the second unit has another function of the same name. */
static int local_helper(void);

/* A function with external linkage defined in the second unit. */
int linkage_second_function(int value);

/* Reads the internal object of the second unit through an external function of that unit. */
int linkage_second_shared_count(void);

/* Calls the function of the second unit that changes the external object defined here. */
void linkage_second_increment(void);

/* Gives the address of the internal helper of the second unit through an external function. */
int (*linkage_second_helper_pointer(void))(void);

/* A function declared static first and then extern: the second declaration keeps the internal linkage. */
static int declared_twice(void);
extern int declared_twice(void);

/* Checks the identifiers of internal linkage. */
static void check_internal(void);

/* Checks the identifiers of external linkage. */
static void check_external(void);

/* Checks the identifiers declared again with extern in a block. */
static void check_block_extern(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_internal();
	check_external();
	check_block_extern();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-2-2-linkage");

	/* Ends with the status of the checks. */
	return status;
}

/* A function with internal linkage; the second unit has another function of the same name. */
static int
local_helper(void)
{
	/* Reports the value that identifies this unit's helper. */
	return 111;
}

/* A function declared static first and then extern: the second declaration keeps the internal linkage. */
static int
declared_twice(void)
{
	/* Reports a value only this unit's definition gives. */
	return 6;
}

/* Checks the identifiers of internal linkage. */
static void
check_internal(void)
{
	int second_value;
	int second_helper_value;
	int (*second_helper)(void);

	/* Reads the objects and functions of the second unit that share a name with ones here. */
	second_value = linkage_second_shared_count();
	second_helper = linkage_second_helper_pointer();
	second_helper_value = second_helper();

	/* 6.1.2.2: an object declared static has internal linkage, so the two units' objects are separate. */
	C90_CHECK(shared_count == 1);
	C90_CHECK(second_value == 2);

	/* 6.1.2.2: a function declared static has internal linkage, so the two helpers are separate. */
	C90_CHECK(local_helper() == 111);
	C90_CHECK(second_helper_value == 222);

	/* 6.1.2.2: a function declared static and then extern has the linkage of the visible declaration. */
	C90_CHECK(declared_twice() == 6);
}

/* Checks the identifiers of external linkage. */
static void
check_external(void)
{
	int returned;

	/* Starts with the value the second unit sees when it increments the object. */
	linkage_external = 10;

	/* 6.1.2.2: an object defined here with no storage class has external linkage, the other unit changes it. */
	linkage_second_increment();
	C90_CHECK(linkage_external == 11);

	/* 6.1.2.2: a function defined in the other unit is called through its external linkage. */
	returned = linkage_second_function(20);
	C90_CHECK(returned == 40);

	/* 6.1.2.2: an object defined in the other unit is declared here with extern and read. */
	C90_CHECK(linkage_in_second == 77);
	C90_CHECK(linkage_table[0] == 1);
	C90_CHECK(linkage_table[1] == 2);
	C90_CHECK(linkage_table[2] == 3);
}

/* Checks the identifiers declared again with extern in a block. */
static void
check_block_extern(void)
{
	int inner_read;

	/* Reads objects through declarations in the block that name the file scope identifiers. */
	{
		extern int hidden_static;
		extern int linkage_external;
		extern int linkage_defined_late;

		inner_read = hidden_static + linkage_external * 100 + linkage_defined_late * 10000;
	}

	/* 6.1.2.2: a block scope extern has the linkage of the visible file scope declaration, so it finds the static. */
	C90_CHECK(inner_read % 100 == 5);

	/* 6.1.2.2: a block scope extern for an external object finds the object defined at file scope. */
	C90_CHECK((inner_read / 100) % 100 == 11);

	/* 6.1.2.2: a block scope extern without a visible file scope declaration has external linkage. */
	C90_CHECK(inner_read / 10000 == 9);
}
