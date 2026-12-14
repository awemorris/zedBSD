/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the static assertion with the message left out.
 *
 * Clauses: 6.7.12, 6.6.
 *
 * A static assertion has no effect when its condition is not zero, so each
 * check here is that the declaration is accepted in a place where a
 * declaration or a member declaration may appear, and that the conditions the
 * standard allows in an integer constant expression evaluate as expected.
 */

#include <limits.h>
#include "c23check.h"

/* A named constant used in the conditions. */
constexpr int limit = 16;

/* An enumeration whose constants are used in the conditions. */
enum levels { LEVEL_LOW = 1, LEVEL_HIGH = 5 };

/* A structure type used in the conditions. */
struct pair {
	int first;
	int second;
};

/* 6.7.12p1: a static assertion with a message at file scope. */
static_assert(1, "the condition is true");

/* 6.7.12p1: a static assertion without a message at file scope. */
static_assert(1);

/* 6.7.12p1: the condition is an integer constant expression of sizes, and compares unequal to zero. */
static_assert(sizeof(char) == 1);
static_assert(sizeof(int) >= 2);
static_assert(CHAR_BIT >= 8);
static_assert(sizeof(struct pair) >= 2 * sizeof(int));

/* 6.7.12p3: the condition may be of a named constant and of an enumeration constant. */
static_assert(limit == 16);
static_assert(LEVEL_HIGH - LEVEL_LOW == 4);

/* 6.7.12p3: the condition may be the predefined constants true and a conditional expression. */
static_assert(true);
static_assert(!false);
static_assert(1 ? 2 : 0);

/* 6.7.12p3: the condition may use a generic selection, a cast and the logical operators. */
static_assert(_Generic(1, int: 1, default: 0));
static_assert((int)3.9 == 3);
static_assert(1 && 2 || 0);

/* 6.7.12p3: the condition may use an alignment and a type of the types of this program. */
static_assert(alignof(int) >= 1);
static_assert(sizeof(typeof(limit)) == sizeof(int));

/* A structure whose member declarations contain static assertions. */
struct checked {
	int number;
	static_assert(sizeof(int) >= 2);
	static_assert(sizeof(int) >= 2, "a message in a member declaration");
	int other;
};

/* A union whose member declarations contain a static assertion. */
union checked_union {
	static_assert(sizeof(long) >= sizeof(int));
	int number;
	long wide;
};

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the static assertions in a block. */
static void check_block_scope(void);

/* Checks that the assertions of a structure and a union leave the layout as it was. */
static void check_members(void);

/* Checks a static assertion that follows a statement and one inside a nested block. */
static void check_placement(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_block_scope();
	check_members();
	check_placement();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 3);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-12-static-assert");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the static assertions in a block. */
static void
check_block_scope(void)
{
	int local_value;

	/* 6.7.12p1: a static assertion with one argument is a declaration at the start of a block. */
	static_assert(sizeof(int) >= 2);
	static_assert(limit > 0);

	/* 6.7.12p1: a static assertion with a message is also valid in a block. */
	static_assert(limit == 16, "the limit is 16");

	/* 6.7.12p3: a declaration that has no effect does not change the program. */
	local_value = 5;
	static_assert(1);
	C23_CHECK(local_value == 5);

	/* 6.7.12p1: the same declaration is valid with the old spelling and one argument. */
	_Static_assert(1);
	_Static_assert(1, "the old spelling");
	C23_CHECK(local_value == 5);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the assertions of a structure and a union leave the layout as it was. */
static void
check_members(void)
{
	struct checked value;
	union checked_union choice;

	/* 6.7.12p3: the declaration in a structure declares no member, so the structure has the two members. */
	value.number = 3;
	value.other = 4;
	C23_CHECK(value.number == 3);
	C23_CHECK(value.other == 4);
	C23_CHECK(sizeof(struct checked) == 2 * sizeof(int));
	C23_CHECK((char *)&value.other - (char *)&value == (long)sizeof(int));

	/* 6.7.12p3: the declaration in a union declares no member, so the union has the two members. */
	choice.wide = 7;
	C23_CHECK(choice.wide == 7);
	C23_CHECK(sizeof(union checked_union) == sizeof(long));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks a static assertion that follows a statement and one inside a nested block. */
static void
check_placement(void)
{
	int total;
	int i;

	/* 6.7.12p1: a static assertion may follow a statement of the block. */
	total = 0;
	static_assert(sizeof(total) == sizeof(int));
	for (i = 0; i < 3; i++) {
		static_assert(sizeof(i) == sizeof(int));
		total += i;
	}
	C23_CHECK(total == 3);

	/* 6.7.12p3: a condition may use the size of an expression, which is not evaluated. */
	static_assert(sizeof(total++) == sizeof(int));
	C23_CHECK(total == 3);

	/* Records that this group of checks ran. */
	groups_run++;
}
