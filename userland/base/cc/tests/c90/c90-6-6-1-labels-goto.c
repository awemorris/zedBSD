/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: labeled statements and the goto statement.
 *
 * Clauses: 6.6.1, 6.6.6.1.
 */

#include "c90check.h"

/* Checks the jumps forward to a label defined later in the function. */
static int forward_jumps(int selector);

/* Checks the jumps backward to a label defined earlier in the function. */
static int backward_jumps(int limit);

/* Checks the jump into a block, past a declaration with no initializer. */
static int jump_into_block(int enter);

/* Checks the jump out of nested loops and switches to a label outside them. */
static int jump_out_of_nests(int target);

/* Checks that a label can have the spelling of an object and be on any statement. */
static int label_kinds(int value);

/* Checks the jumps and the labels of a function. */
static void check_jumps(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_jumps();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-6-1-labels-goto");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the jumps forward to a label defined later in the function. */
static int
forward_jumps(
	int selector)
{
	int result;

	/* Starts with a value no path should leave unchanged. */
	result = 0;

	/* 6.6.6.1: a goto transfers control to the labeled statement, skipping the statements between. */
	if (selector == 1)
		goto first;
	if (selector == 2)
		goto second;
	result = 99;
	goto done;
first:
	result = 10;
	goto done;
second:
	result = 20;
done:

	/* Reports the value of the path taken. */
	return result;
}

/* Checks the jumps backward to a label defined earlier in the function. */
static int
backward_jumps(
	int limit)
{
	int count;

	/* Counts with a loop made of a label and a jump back to it. */
	count = 0;
again:
	count = count + 1;
	if (count < limit)
		goto again;

	/* Reports the count reached. */
	return count;
}

/* Checks the jump into a block, past a declaration with no initializer. */
static int
jump_into_block(
	int enter)
{
	int result;

	/* Starts with a value for the path that does not enter the block. */
	result = -1;

	/* 6.6.6.1: a jump into a block is allowed, and the declarations of the block are in effect after the label. */
	if (enter)
		goto inside;
	goto outside;
	{
		int block_value;

inside:
		block_value = 40;
		result = block_value + 2;
	}
outside:

	/* Reports the value computed in the block or the starting value. */
	return result;
}

/* Checks the jump out of nested loops and switches to a label outside them. */
static int
jump_out_of_nests(
	int target)
{
	int outer;
	int inner;
	int result;

	/* Starts with a value for the path that never finds the target. */
	result = -1;

	/* 6.6.6.1: a goto leaves any number of nested statements, which a break could not do at once. */
	for (outer = 0; outer < 5; outer++) {
		for (inner = 0; inner < 5; inner++) {
			switch (outer * 10 + inner) {
			case 0:
				break;
			default:
				if (outer * 10 + inner == target) {
					result = outer * 100 + inner;
					goto found;
				}
				break;
			}
		}
	}
found:

	/* Reports the position found or the starting value. */
	return result;
}

/* Checks that a label can have the spelling of an object and be on any statement. */
static int
label_kinds(
	int value)
{
	int label;
	int count;

	/* Gives the object whose name a label shares a value, and starts the count. */
	label = 5;
	count = 0;

	/* 6.6.1: a label is in its own name space, so an object can have the same name, and the label labels a statement. */
	if (value > 0)
		goto label;
	count = count + 1;
label:
	count = count + label;

	/* 6.6.1: a label may precede a null statement, and the next statement follows it. */
	goto end;
	count = 1000;
end:;
	count = count + 1;

	/* Reports the count from the path taken. */
	return count;
}

/* Checks the jumps and the labels of a function. */
static void
check_jumps(void)
{
	/* 6.6.6.1: a forward goto skips the statements before its label. */
	C90_CHECK(forward_jumps(1) == 10);
	C90_CHECK(forward_jumps(2) == 20);
	C90_CHECK(forward_jumps(3) == 99);

	/* 6.6.6.1: a backward goto repeats the statements after its label. */
	C90_CHECK(backward_jumps(1) == 1);
	C90_CHECK(backward_jumps(5) == 5);
	C90_CHECK(backward_jumps(100) == 100);

	/* 6.6.6.1: a goto may enter a block whose declaration has no initializer. */
	C90_CHECK(jump_into_block(1) == 42);
	C90_CHECK(jump_into_block(0) == -1);

	/* 6.6.6.1: a goto leaves nested loops and switches in one step. */
	C90_CHECK(jump_out_of_nests(23) == 203);
	C90_CHECK(jump_out_of_nests(44) == 404);
	C90_CHECK(jump_out_of_nests(1) == 1 * 0 + 1);
	C90_CHECK(jump_out_of_nests(99) == -1);

	/* 6.6.1: a label has its own name space and may label a null statement. */
	C90_CHECK(label_kinds(1) == 6);
	C90_CHECK(label_kinds(0) == 7);
}
