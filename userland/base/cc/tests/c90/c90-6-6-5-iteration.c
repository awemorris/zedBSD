/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the iteration statements.
 *
 * Clauses: 6.6.5.
 */

#include "c90check.h"

/* How many times the counting function was called. */
static int call_count;

/* Counts its call and returns the argument, to count how often a loop evaluates a controlling expression. */
static int counted(int value);

/* Checks the while statement. */
static void check_while(void);

/* Checks the do statement. */
static void check_do(void);

/* Checks the for statement and its omitted clauses. */
static void check_for(void);

/* Checks the break and continue statements in the loops. */
static void check_break_and_continue(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_while();
	check_do();
	check_for();
	check_break_and_continue();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-6-5-iteration");

	/* Ends with the status of the checks. */
	return status;
}

/* Counts its call and returns the argument, to count how often a loop evaluates a controlling expression. */
static int
counted(
	int value)
{
	/* Records the call. */
	call_count++;

	/* Reports the argument. */
	return value;
}

/* Checks the while statement. */
static void
check_while(void)
{
	int index;
	int total;
	char text[] = "abc";
	char *cursor;
	int steps;

	/* Starts the counters. */
	index = 0;
	total = 0;
	steps = 0;
	call_count = 0;

	/* 6.6.5.1: the body is executed repeatedly until the controlling expression is zero. */
	while (index < 5) {
		total = total + index;
		index++;
	}
	C90_CHECK(index == 5);
	C90_CHECK(total == 0 + 1 + 2 + 3 + 4);

	/* 6.6.5.1: the test is made before each pass, so a false first test gives no pass at all. */
	index = 10;
	steps = 0;
	while (index < 5)
		steps++;
	C90_CHECK(steps == 0);

	/* 6.6.5.1: the controlling expression is evaluated once more than the body runs. */
	index = 0;
	while (counted(index) < 3)
		index++;
	C90_CHECK(index == 3);
	C90_CHECK(call_count == 4);

	/* 6.6.5.1: the controlling expression may have side effects, and any scalar type is allowed. */
	cursor = text;
	steps = 0;
	while (*cursor++)
		steps++;
	C90_CHECK(steps == 3);
	C90_CHECK(cursor == text + 4);
	index = 5;
	while (index--)
		steps++;
	C90_CHECK(steps == 8);
	C90_CHECK(index == -1);
}

/* Checks the do statement. */
static void
check_do(void)
{
	int index;
	int passes;
	int total;

	/* Starts the counters. */
	index = 0;
	passes = 0;
	total = 0;
	call_count = 0;

	/* 6.6.5.2: the body is executed before the first test, so it runs once even when the test is false. */
	do {
		passes++;
	} while (0);
	C90_CHECK(passes == 1);
	do {
		passes++;
	} while (index > 100);
	C90_CHECK(passes == 2);

	/* 6.6.5.2: the test is made after each pass, and the body repeats while it is not zero. */
	index = 0;
	do {
		total = total + index;
		index++;
	} while (index < 5);
	C90_CHECK(total == 10);
	C90_CHECK(index == 5);

	/* 6.6.5.2: the controlling expression is evaluated as many times as the body runs. */
	index = 0;
	do {
		index++;
	} while (counted(index) < 4);
	C90_CHECK(index == 4);
	C90_CHECK(call_count == 4);

	/* 6.6.5.2: a do statement can have a single statement as its body. */
	index = 0;
	do
		index = index + 3;
	while (index < 10);
	C90_CHECK(index == 12);
}

/* Checks the for statement and its omitted clauses. */
static void
check_for(void)
{
	int index;
	int total;
	int array[5];
	int count;
	int other;

	/* Starts the counters. */
	total = 0;
	count = 0;
	call_count = 0;

	/* 6.6.5.3: the first expression is evaluated once, the second before each pass, the third after each pass. */
	for (index = 0; index < 5; index++)
		total = total + index;
	C90_CHECK(total == 10);
	C90_CHECK(index == 5);

	/* 6.6.5.3: all three expressions are evaluated in the right counts, so the test is evaluated once more than the body. */
	for (index = counted(0); counted(index) < 3; index = index + counted(1))
		count = count + 1;
	C90_CHECK(count == 3);
	C90_CHECK(index == 3);
	C90_CHECK(call_count == 1 + 4 + 3);

	/* 6.6.5.3: a for with a false first test never runs its body. */
	count = 0;
	for (index = 10; index < 5; index++)
		count++;
	C90_CHECK(count == 0);
	C90_CHECK(index == 10);

	/* 6.6.5.3: the first expression may be omitted when the control object is prepared before the loop. */
	index = 2;
	total = 0;
	for (; index < 5; index++)
		total = total + index;
	C90_CHECK(total == 2 + 3 + 4);

	/* 6.6.5.3: the third expression may be omitted when the body changes the control object. */
	index = 0;
	total = 0;
	for (; index < 4;) {
		total = total + 1;
		index = index + 2;
	}
	C90_CHECK(total == 2);
	C90_CHECK(index == 4);

	/* 6.6.5.3: an omitted second expression is the constant nonzero, so only a jump ends the loop. */
	index = 0;
	for (;;) {
		index++;
		if (index == 7)
			break;
	}
	C90_CHECK(index == 7);

	/* 6.6.5.3: a for loop over an array visits each element, and loops can be nested. */
	for (index = 0; index < 5; index++)
		array[index] = index * index;
	total = 0;
	for (index = 0; index < 5; index++)
		total = total + array[index];
	C90_CHECK(total == 0 + 1 + 4 + 9 + 16);
	count = 0;
	for (index = 0; index < 3; index++) {
		for (other = 0; other < 4; other++)
			count = count + 1;
	}
	C90_CHECK(count == 12);
}

/* Checks the break and continue statements in the loops. */
static void
check_break_and_continue(void)
{
	int index;
	int other;
	int total;
	int count;

	/* Starts the counters. */
	total = 0;
	count = 0;

	/* 6.6.6.3: a break ends the nearest enclosing loop, and the statement after the loop runs next. */
	for (index = 0; index < 10; index++) {
		if (index == 4)
			break;
		total = total + index;
	}
	C90_CHECK(total == 0 + 1 + 2 + 3);
	C90_CHECK(index == 4);

	/* 6.6.6.3: a break in an inner loop ends only the inner loop. */
	count = 0;
	for (index = 0; index < 3; index++) {
		for (other = 0; other < 10; other++) {
			if (other == 2)
				break;
			count = count + 1;
		}
	}
	C90_CHECK(count == 6);
	C90_CHECK(index == 3);
	C90_CHECK(other == 2);

	/* 6.6.6.2: a continue in a for loop skips the rest of the body and goes to the third expression. */
	total = 0;
	for (index = 0; index < 6; index++) {
		if (index % 2 == 1)
			continue;
		total = total + index;
	}
	C90_CHECK(total == 0 + 2 + 4);
	C90_CHECK(index == 6);

	/* 6.6.6.2: a continue in a while loop goes to the test of the controlling expression. */
	index = 0;
	total = 0;
	while (index < 6) {
		index++;
		if (index == 3)
			continue;
		total = total + index;
	}
	C90_CHECK(total == 1 + 2 + 4 + 5 + 6);

	/* 6.6.6.2: a continue in a do loop goes to the test, so a false test ends the loop. */
	index = 0;
	count = 0;
	do {
		index++;
		if (index < 5)
			continue;
		count = count + 1;
	} while (index < 5);
	C90_CHECK(index == 5);
	C90_CHECK(count == 1);
	index = 0;
	do {
		index++;
		continue;
	} while (index < 3);
	C90_CHECK(index == 3);

	/* 6.6.6.2: a continue inside a switch in a loop continues the loop, and a break in the switch only leaves the switch. */
	total = 0;
	for (index = 0; index < 6; index++) {
		switch (index) {
		case 1:
			continue;
		case 3:
			break;
		default:
			total = total + 10;
			break;
		}
		total = total + 1;
	}
	C90_CHECK(total == 4 * 10 + 5);
}
