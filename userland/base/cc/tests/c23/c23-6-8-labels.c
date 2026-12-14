/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: a label before a declaration, a label at the end of a
 * compound statement, and a case or default label followed by a declaration.
 *
 * Clauses: 6.8.2, 6.8.3, 6.8.4.2, 6.8.5.3.
 *
 * In the fifth edition a label is a part of a block item or of a statement
 * sequence, so it may precede a declaration and may end a compound statement
 * without a statement after it.
 */

#include "c23check.h"

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Jumps forward to a label that precedes a declaration and returns the declared value. */
static int label_before_declaration(int start);

/* Jumps to a label that ends the compound statement and returns the counter. */
static int label_at_end(int limit);

/* Selects a case whose first block item is a declaration and returns what it declares. */
static int case_with_declaration(int selector);

/* Returns the value declared after the default label. */
static int default_with_declaration(int selector);

/* Counts with a loop that is left by a jump to a label at the end of its body. */
static int loop_with_end_label(int count);

/* Checks the labels before a declaration. */
static void check_label_declaration(void);

/* Checks the labels at the end of a compound statement. */
static void check_end_labels(void);

/* Checks the declaration after a case label and a default label. */
static void check_case_declarations(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_label_declaration();
	check_end_labels();
	check_case_declarations();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 3);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-8-labels");

	/* Ends with the status of the checks. */
	return status;
}

/* Jumps forward to a label that precedes a declaration and returns the declared value. */
static int
label_before_declaration(int start)
{
	int result;

	/* 6.8.2p1: a label may be followed by a declaration, which is a block item. */
	result = start;
	if (start > 0) {
		goto declared;
	}
	result = -1;
declared:
	int doubled = result * 2;
	return doubled;
}

/* Jumps to a label that ends the compound statement and returns the counter. */
static int
label_at_end(int limit)
{
	int counter;

	/* 6.8.3p1: a label may end a compound statement, without a statement after it. */
	counter = 0;
	while (counter < limit) {
		counter++;
		if (counter == 3) {
			goto done;
		}
	}
	counter += 100;
done:
	return counter;
}

/* Selects a case whose first block item is a declaration and returns what it declares. */
static int
case_with_declaration(int selector)
{
	/* 6.8.5.3p1: a case label may be followed by a declaration. */
	switch (selector) {
	case 1:
		int one_value = 10;
		return one_value;
	case 2:
		int two_value = 20;
		return two_value + 1;
	case 3: {
		int braced_value = 30;
		return braced_value;
	}
	default:
		int default_value = 99;
		return default_value;
	}
}

/* Returns the value declared after the default label. */
static int
default_with_declaration(int selector)
{
	int result;

	/* 6.8.5.3p1: a default label may be followed by a declaration, with a statement before the end. */
	result = 0;
	switch (selector) {
	case 5:
		result = 5;
		break;
	default:
		const int fallback = 77;
		result = fallback;
		break;
	}

	/* The value selected by the switch. */
	return result;
}

/* Counts with a loop that is left by a jump to a label at the end of its body. */
static int
loop_with_end_label(int count)
{
	int total;
	int i;

	/* 6.8.3p1: a label at the end of a loop body is reached by a jump from the middle of the body. */
	total = 0;
	for (i = 0; i < count; i++) {
		if (i % 2 == 0) {
			goto skip;
		}
		total += i;
skip:
	}

	/* The sum of the odd values of the counter. */
	return total;
}

/* Checks the labels before a declaration. */
static void
check_label_declaration(void)
{
	/* 6.8.2p1: the declaration after the label is made when the label is reached by the jump. */
	C23_CHECK(label_before_declaration(4) == 8);
	C23_CHECK(label_before_declaration(1) == 2);

	/* 6.8.2p1: when the jump is not made, the declaration after the label is made in the order of the text. */
	C23_CHECK(label_before_declaration(0) == -2);
	C23_CHECK(label_before_declaration(-5) == -2);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the labels at the end of a compound statement. */
static void
check_end_labels(void)
{
	/* 6.8.3p1: the jump to the label at the end of the block leaves the loop early. */
	C23_CHECK(label_at_end(10) == 3);
	C23_CHECK(label_at_end(2) == 102);

	/* 6.8.3p1: a label at the end of a loop body does not stop the loop. */
	C23_CHECK(loop_with_end_label(6) == 1 + 3 + 5);
	C23_CHECK(loop_with_end_label(1) == 0);
	C23_CHECK(loop_with_end_label(0) == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the declaration after a case label and a default label. */
static void
check_case_declarations(void)
{
	/* 6.8.5.3p1: each case selects its own declaration. */
	C23_CHECK(case_with_declaration(1) == 10);
	C23_CHECK(case_with_declaration(2) == 21);
	C23_CHECK(case_with_declaration(3) == 30);
	C23_CHECK(case_with_declaration(4) == 99);
	C23_CHECK(case_with_declaration(0) == 99);

	/* 6.8.5.3p1: the default label may be followed by a declaration too. */
	C23_CHECK(default_with_declaration(5) == 5);
	C23_CHECK(default_with_declaration(6) == 77);

	/* Records that this group of checks ran. */
	groups_run++;
}
