/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: _Static_assert.
 *
 * Clauses: 6.7.10, 6.7.2.1, 7.2.
 *
 * A failed static assertion is a constraint violation, so the program can only
 * hold assertions that hold; the translation itself is the check that each of
 * them was accepted and had no effect.  The runtime checks here confirm that
 * the declarations left the surrounding objects and layouts untouched.
 */

#include <assert.h>
#include <limits.h>
#include <stddef.h>

#include "c17check.h"

/* The integer constants an enumeration contributes to the static assertions. */
enum assert_constants {
	ASSERT_THREE = 3,
	ASSERT_FOUR
};

/* A structure used to build constant expressions in the static assertions. */
struct assert_pair {
	int first;
	int second;
};

/* A structure that holds a static assertion between its members. */
struct assert_member {
	int before;
	_Static_assert(sizeof(int) >= 2, "an int holds at least two bytes");
	int after;
};

/* A union that holds a static assertion beside its members. */
union assert_union {
	int whole;
	_Static_assert(CHAR_BIT >= 8, "a byte holds at least eight bits");
	char bytes[sizeof(int)];
};

/*
 * The static assertions of the file scope.
 *
 * Values referenced: [C17] 6.7.10p2 and p3 (a constant expression that compares
 * unequal to 0 makes the declaration have no effect), 5.2.4.2.1 (the minimum
 * limits), 6.5.3.4p4 (the size of a character type is 1).
 */
_Static_assert(1, "one compares unequal to zero");
_Static_assert(sizeof(char) == 1, "a character type has the size one");
_Static_assert(CHAR_BIT >= 8, "a byte holds at least eight bits");
_Static_assert(INT_MAX >= 32767, "int covers at least sixteen bits");
_Static_assert(LONG_MAX >= 2147483647L, "long covers at least thirty-two bits");
_Static_assert(LLONG_MAX >= 9223372036854775807LL, "long long covers at least sixty-four bits");
_Static_assert(ASSERT_THREE == 3, "an enumeration constant is a constant expression");
_Static_assert(ASSERT_FOUR == ASSERT_THREE + 1, "enumeration constants are consecutive");
_Static_assert((1 << 4) == 16, "a shift of constants is a constant expression");
_Static_assert((2 > 1 ? 10 : 20) == 10, "a conditional of constants is a constant expression");
_Static_assert('\0' == 0, "the null character constant is zero");
_Static_assert(sizeof(struct assert_pair) >= 2 * sizeof(int), "a structure holds all of its members");
_Static_assert(offsetof(struct assert_pair, second) >= sizeof(int), "a later member follows an earlier one");
_Static_assert(sizeof(struct assert_member) >= 2 * sizeof(int), "a static assertion declares no member");
_Static_assert(sizeof(union assert_union) >= sizeof(int), "a union holds its largest member");

/*
 * The adjacent string literals of one message.
 *
 * Values referenced: [C17] 6.7.10p1 (the message is a string literal), 5.1.1.2
 * (adjacent string literals are concatenated before the syntax is analyzed).
 */
_Static_assert(1, "the message " "is made of " "adjacent literals");

/*
 * The static_assert macro of the header assert.h.
 *
 * Values referenced: [C17] 7.2p3 (the macro static_assert expands to _Static_assert).
 */
static_assert(1, "the macro of the header expands to the keyword");
static_assert(sizeof(short) >= 2, "short holds at least two bytes");

/* A table whose element count a static assertion computes. */
static const int assert_table[4] = { 10, 20, 30, 40 };

_Static_assert(sizeof(assert_table) / sizeof(assert_table[0]) == 4, "the table has four elements");

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the assertions of the file scope against the objects they describe. */
static void check_file_scope(void);

/* Checks the assertions declared between the members of a structure and a union. */
static void check_member_scope(void);

/* Checks the assertions of a block, at its start, between statements and in a nested block. */
static void check_block_scope(void);

/* Returns how many times the function that holds a static assertion was called. */
static int count_calls(void);

/* Checks a function body that holds a static assertion beside a static counter. */
static void check_function_body(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_file_scope();
	check_member_scope();
	check_block_scope();
	check_function_body();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-7-10-static-assert");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the assertions of the file scope against the objects they describe. */
static void
check_file_scope(void)
{
	/* 6.7.10p3: an enumeration constant keeps the value the assertion used. */
	C17_CHECK(ASSERT_THREE == 3);
	C17_CHECK(ASSERT_FOUR == 4);

	/* 6.7.10p3: the declarations have no effect on the objects they name. */
	C17_CHECK(assert_table[0] == 10);
	C17_CHECK(assert_table[3] == 40);
	C17_CHECK(sizeof(assert_table) == 4 * sizeof(int));

	/* 6.7.10p3: the declarations have no effect on the layout of a structure. */
	C17_CHECK(sizeof(struct assert_pair) >= 2 * sizeof(int));
	C17_CHECK(offsetof(struct assert_pair, first) == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the assertions declared between the members of a structure and a union. */
static void
check_member_scope(void)
{
	struct assert_member member;
	union assert_union overlay;

	/* Stores through the members around the assertion of the structure. */
	member.before = 7;
	member.after = 9;

	/* 6.7.2.1p1: a static assertion in a structure declares no member, so only the named ones exist. */
	C17_CHECK(member.before == 7);
	C17_CHECK(member.after == 9);
	C17_CHECK(offsetof(struct assert_member, before) == 0);
	C17_CHECK(offsetof(struct assert_member, after) >= sizeof(int));
	C17_CHECK(sizeof(struct assert_member) >= 2 * sizeof(int));

	/* 6.7.2.1p1: the same holds in a union, whose members all start at the same address. */
	overlay.whole = 0;
	C17_CHECK(overlay.bytes[0] == 0);
	C17_CHECK(offsetof(union assert_union, bytes) == 0);
	C17_CHECK(sizeof(union assert_union) >= sizeof(int));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the assertions of a block, at its start, between statements and in a nested block. */
static void
check_block_scope(void)
{
	int local[5];
	int index;
	int total;

	/* 6.7.10p1: a static assertion is a declaration, so it may start a block. */
	_Static_assert(sizeof(int) >= 2, "an int holds at least two bytes");

	/* 6.7.10p3: the size of a fixed array is a constant expression of the block scope. */
	_Static_assert(sizeof(local) == 5 * sizeof(int), "the array has five elements");

	/* Fills the array with the squares of the indexes 0 to 4. */
	for (index = 0; index < 5; index++) {
		local[index] = index * index;
	}

	/* 6.7.10p1: a declaration may follow statements, so the assertion may sit between them. */
	_Static_assert(sizeof(local[0]) == sizeof(int), "an element is an int");

	/* Adds up the squares. */
	total = 0;
	for (index = 0; index < 5; index++) {
		total += local[index];
	}

	/* 6.7.10p3: the assertions left the array and the sum as they were: 0 + 1 + 4 + 9 + 16 = 30. */
	C17_CHECK(local[4] == 16);
	C17_CHECK(total == 30);

	/* A body of a selection statement is a block of its own that holds a typedef and assertions that use it. */
	if (total == 30) {
		typedef int triple[3];

		_Static_assert(sizeof(triple) == 3 * sizeof(int), "the typedef names an array of three ints");
		_Static_assert(ASSERT_FOUR == 4, "an enumeration constant is visible in the nested block");

		/* 6.7.10p3: the assertions had no effect on the value a nested object takes. */
		triple nested = { 1, 2, 3 };

		C17_CHECK(nested[0] + nested[1] + nested[2] == 6);
	}

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Returns how many times the function that holds a static assertion was called. */
static int
count_calls(void)
{
	static int calls;

	/* 6.7.10p1: a static assertion beside a static object in the same block. */
	_Static_assert(sizeof(calls) >= 2, "the counter holds at least sixteen bits");

	/* Counts this call. */
	calls++;

	/* Returns the number of calls so far. */
	return calls;
}

/* Checks a function body that holds a static assertion beside a static counter. */
static void
check_function_body(void)
{
	int first;
	int second;

	/* Calls the function twice, in order. */
	first = count_calls();
	second = count_calls();

	/* 6.7.10p3: the declaration had no effect, so the counter counts 1 then 2. */
	C17_CHECK(first == 1);
	C17_CHECK(second == 2);

	/* Records that this group of checks ran. */
	groups_run++;
}
