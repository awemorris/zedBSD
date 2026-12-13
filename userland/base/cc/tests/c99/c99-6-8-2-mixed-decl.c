/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: mixed declarations and code, for declarations.
 *
 * Clauses: 6.8.2, 6.8.5.
 *
 * This program declares objects after statements and in the first clause
 * of a for statement on purpose, because that is what it tests.
 */

#include "c99check.h"

/* Checks declarations that follow statements in a block. */
static void check_after_statements(void);

/* Checks the scope of a variable declared in the first clause of a for statement. */
static void check_for_scope(void);

/* Checks the loop body as a block of its own, and the storage classes allowed in the first clause. */
static void check_for_body_and_classes(void);

/* Checks where the scope of an identifier begins, and the declarations in the other statements. */
static void check_scope_rules(void);

/* Checks the jump over a declaration and the declaration before a case label. */
static void check_jumps(void);

/* Returns what the switch statement with a declaration before its first label does for a case. */
static int switch_with_declaration(int selector);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_after_statements();
	check_for_scope();
	check_for_body_and_classes();
	check_scope_rules();
	check_jumps();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-8-2-mixed-decl");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks declarations that follow statements in a block. */
static void
check_after_statements(void)
{
	int first;

	/* 6.8.2: a block item is a declaration or a statement, so the code comes first. */
	first = 5;
	C99_CHECK(first == 5);

	/* 6.8.2: a declaration after a statement may use the value that the statement stored. */
	int doubled = first * 2;
	C99_CHECK(doubled == 10);

	/* 6.8.2: a declaration may follow a declaration that follows a statement. */
	first++;
	int third = doubled + first;
	int fourth = third + 1;
	C99_CHECK(third == 16);
	C99_CHECK(fourth == 17);

	/* 6.8.2: a constant object and a static object may be declared after statements too. */
	const int fixed = first + 100;
	static int counter;
	counter++;
	C99_CHECK(fixed == 106);
	C99_CHECK(counter >= 1);

	/* 6.8.2: a typedef and a structure declared after statements are usable below. */
	typedef struct {
		int x;
		int y;
	} pair_type;
	pair_type pair = { first, doubled };
	C99_CHECK(pair.x == 6);
	C99_CHECK(pair.y == 10);

	/* 6.8.2: an array whose size is a constant, declared after statements. */
	int table[3] = { 1, 2, 3 };
	int sum = table[0] + table[1] + table[2];
	C99_CHECK(sum == 6);

	/* 6.8.2: a declaration may follow a call, and the object is initialized when the declaration is reached. */
	first = 40;
	int reached = first + 2;
	C99_CHECK(reached == 42);
}

/* Checks the scope of a variable declared in the first clause of a for statement. */
static void
check_for_scope(void)
{
	int sum;
	int count;
	int i;

	/* 6.8.5: the variable of the first clause is visible in the controlling expression, the step and the body. */
	sum = 0;
	for (int k = 0; k < 4; k++)
		sum += k;
	C99_CHECK(sum == 6);

	/* 6.8.5: the declaration is made once, before the first test, and the loop runs until the test fails. */
	count = 0;
	for (int k = 10; k < 13; k++)
		count++;
	C99_CHECK(count == 3);

	/* 6.8.5: the scope of the variable ends with the loop, so the same name can be declared again after it. */
	for (int k = 0; k < 2; k++)
		sum += 100;
	for (int k = 0; k < 2; k++)
		sum += 1000;
	C99_CHECK(sum == 2206);

	/* 6.8.5: a variable of the enclosing block with the same name is hidden in the loop and not changed by it. */
	i = 50;
	for (int i = 0; i < 3; i++)
		count += i;
	C99_CHECK(i == 50);
	C99_CHECK(count == 6);

	/* 6.8.5: after the loop the name means the variable of the enclosing block again. */
	int j = i + 1;
	C99_CHECK(j == 51);

	/* 6.8.5: more than one variable may be declared in the first clause. */
	sum = 0;
	for (int low = 0, high = 10; low < high; low++, high--)
		sum += high - low;
	C99_CHECK(sum == 10 + 8 + 6 + 4 + 2);

	/* 6.8.5: loops may be nested and the inner one may use the variable of the outer one. */
	sum = 0;
	for (int row = 0; row < 3; row++)
		for (int column = row; column < 3; column++)
			sum += 1;
	C99_CHECK(sum == 6);

	/* 6.8.5: the first clause is an initializer, so it may use a variable declared before the loop. */
	sum = 0;
	int start = 7;
	for (int k = start; k < start + 3; k++)
		sum += k;
	C99_CHECK(sum == 7 + 8 + 9);
}

/* Checks the loop body as a block of its own, and the storage classes allowed in the first clause. */
static void
check_for_body_and_classes(void)
{
	int total;
	int inner_seen;
	int tally;
	int step;

	/* 6.8.5: the body of the loop is a block, so a name declared in it hides the variable of the first clause. */
	total = 0;
	inner_seen = 0;
	for (int i = 0; i < 3; i++) {
		int i = 7;

		inner_seen += i;
		total++;
	}
	C99_CHECK(total == 3);
	C99_CHECK(inner_seen == 21);

	/* 6.8.5: a declaration in the body is made again on every iteration, so it starts from its initializer. */
	tally = 0;
	for (int n = 0; n < 5; n++) {
		int fresh = 0;

		fresh++;
		tally += fresh;
	}
	C99_CHECK(tally == 5);

	/* 6.8.5: the first clause may declare objects with the storage class auto. */
	step = 0;
	for (auto int a = 0, b = 10; a < b; a++, b--)
		step++;
	C99_CHECK(step == 5);

	/* 6.8.5: the first clause may declare objects with the storage class register. */
	step = 0;
	for (register int r = 0; r < 4; r++)
		step += 2;
	C99_CHECK(step == 8);

	/* 6.8.5: the loops of the while form and the do form have a block body, so they may declare too. */
	step = 0;
	while (step < 3) {
		int local = step * 10;

		step++;
		total += local;
	}
	C99_CHECK(total == 3 + 0 + 10 + 20);

	/* 6.8.5: the do form too. */
	step = 0;
	do {
		int local = step + 1;

		step = local;
	} while (step < 4);
	C99_CHECK(step == 4);
}

/* Checks where the scope of an identifier begins, and the declarations in the other statements. */
static void
check_scope_rules(void)
{
	char outer_name;
	int selector;

	/* 6.2.1: the scope of an identifier begins just after its declarator, so the initializer sees the new name. */
	outer_name = 'x';
	{
		int outer_name = sizeof(outer_name);

		C99_CHECK(outer_name == sizeof(int));
	}
	C99_CHECK(outer_name == 'x');

	/* 6.8.4: the substatements of a selection statement are blocks, so each may declare its own names. */
	selector = 1;
	if (selector) {
		int inside = 5;

		selector += inside;
	} else {
		int inside = 9;

		selector += inside;
	}
	C99_CHECK(selector == 6);

	/* 6.8.4: the declaration of a block after a statement of the selection is a block item too. */
	switch (selector) {
	case 6: {
		int six = selector;
		selector = six + 1;
		int seven = selector;
		selector = seven * 2;
		break;
	}
	default:
		break;
	}
	C99_CHECK(selector == 14);
}

/* Checks the jump over a declaration and the declaration before a case label. */
static void
check_jumps(void)
{
	/* 6.8.6.1: a jump may bypass the declaration of an object that is not a variable length array. */
	goto after;
	int skipped = 5;
	after:
	skipped = 9;
	C99_CHECK(skipped == 9);

	/* 6.8.4.2: the declaration before the first case label is not executed, but the object exists in the block. */
	C99_CHECK(switch_with_declaration(0) == 17);
	C99_CHECK(switch_with_declaration(1) == 5);
}

/* Returns what the switch statement with a declaration before its first label does for a case. */
static int
switch_with_declaration(
	int selector)
{
	int result;

	/*
	 * The initializer of the object is never executed, so the case 0 stores into the object before
	 * the default arm reads it, and the other selectors do not read it.
	 */
	result = -1;
	switch (selector) {
		int slot = 4;
	case 0:
		slot = 17;
		/* falls through */
	default:
		if (selector == 0)
			result = slot;
		else
			result = 5;
		break;
	}

	/* Hands over what the arm computed. */
	return result;
}
