/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the if and switch statements.
 *
 * Clauses: 6.6.4.1, 6.6.4.2.
 */

#include <limits.h>

#include "c90check.h"

/*
 * The labels of the switch on a long: values past the range of int where
 * long is wider than int (the LP64 targets), and the extremes of long where
 * it is as wide as int (the ILP32 targets).  LONG_LABEL_OTHER has no label.
 */
#if ULONG_MAX > 0xffffffffUL
#define LONG_LABEL_HIGH 0x100000001L
#define LONG_LABEL_LOW (-0x100000000L)
#define LONG_LABEL_OTHER 0x100000005L
#else
#define LONG_LABEL_HIGH 0x7fffffffL
#define LONG_LABEL_LOW (-0x7fffffffL - 1L)
#define LONG_LABEL_OTHER 0x7ffffffdL
#endif

/* An enumerated type whose constants are the labels of a switch. */
enum direction {
	DIRECTION_NORTH,
	DIRECTION_EAST,
	DIRECTION_SOUTH,
	DIRECTION_WEST
};

/* Reports which branch of an if statement without braces is taken, to show the dangling else. */
static int dangling(int first, int second);

/* Reports the branch an else-if chain takes. */
static int chain(int value);

/* Reports how the switch falls through from the matching label to the following ones. */
static int fall_through(int value);

/* Reports the arm of a switch whose default label is first. */
static int default_first(int value);

/* Reports the arm of a switch whose default label is in the middle. */
static int default_middle(int value);

/* Reports the arm of a switch whose default label is last. */
static int default_last(int value);

/* Reports the result of a switch with no default label. */
static int no_default(int value);

/* Reports the arm of a switch whose controlling expression is an unsigned char. */
static int on_unsigned_char(unsigned char value);

/* Reports the arm of a switch whose controlling expression is a signed char. */
static int on_signed_char(signed char value);

/* Reports the arm of a switch whose controlling expression is an unsigned int and whose label is negative. */
static int on_unsigned_int(unsigned int value);

/* Reports the arm of a switch whose controlling expression is a long and whose labels need a long. */
static int on_long(long value);

/* Reports the arm of a switch on an enumerated type. */
static int on_enum(enum direction value);

/* Reports the arm of a switch with sixty-four consecutive labels. */
static int dense_table(int value);

/* Reports the arm of a switch with widely spread labels. */
static int sparse_table(long value);

/* Reports the arms of a switch inside a switch. */
static int nested(int outer, int inner);

/* Copies bytes with a switch whose labels are inside a loop, a form known as a device that jumps into the loop. */
static int duff(int count);

/* Checks the if statement. */
static void check_if(void);

/* Checks the switch statement. */
static void check_switch(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_if();
	check_switch();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-6-4-selection");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports which branch of an if statement without braces is taken, to show the dangling else. */
static int
dangling(
	int first,
	int second)
{
	int result;

	/* Starts with a value no branch gives. */
	result = 0;

	/* 6.6.4.1: an else is associated with the nearest preceding if that has none, so it belongs to the inner if. */
	if (first)
		if (second)
			result = 1;
		else
			result = 2;

	/* Reports the branch taken, zero when the outer condition failed. */
	return result;
}

/* Reports the branch an else-if chain takes. */
static int
chain(
	int value)
{
	int result;

	/* Picks the first branch whose condition holds, or the last one. */
	if (value < 0) {
		result = -1;
	} else if (value == 0) {
		result = 0;
	} else if (value < 10) {
		result = 1;
	} else {
		result = 2;
	}

	/* Reports the branch. */
	return result;
}

/* Reports how the switch falls through from the matching label to the following ones. */
static int
fall_through(
	int value)
{
	int result;

	/* Starts the sum that the arms add to. */
	result = 0;

	/* 6.6.4.2: without a break control passes from a label to the next, so the arms add up. */
	switch (value) {
	case 1:
		result = result + 1;
	case 2:
		result = result + 10;
	case 3:
		result = result + 100;
		break;
	case 4:
		result = result + 1000;
	default:
		result = result + 10000;
	}

	/* Reports the sum of the arms entered. */
	return result;
}

/* Reports the arm of a switch whose default label is first. */
static int
default_first(
	int value)
{
	int result;

	/* Starts with a value for the arms to replace. */
	result = 0;

	/* 6.6.4.2: the default label may come before the case labels and takes the values no case matches. */
	switch (value) {
	default:
		result = 99;
		break;
	case 1:
		result = 1;
		break;
	case 2:
		result = 2;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the arm of a switch whose default label is in the middle. */
static int
default_middle(
	int value)
{
	int result;

	/* Starts with a value for the arms to replace. */
	result = 0;

	/* 6.6.4.2: the default label may be between the case labels, and a fall-through goes through it in source order. */
	switch (value) {
	case 1:
		result = 1;
		break;
	default:
		result = 99;
	case 2:
		result = result + 2;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the arm of a switch whose default label is last. */
static int
default_last(
	int value)
{
	int result;

	/* Starts with a value for the arms to replace. */
	result = 0;

	/* 6.6.4.2: the default label last takes the values no case matches. */
	switch (value) {
	case 1:
		result = 1;
		break;
	case 2:
		result = 2;
		break;
	default:
		result = 99;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the result of a switch with no default label. */
static int
no_default(
	int value)
{
	int result;

	/* Starts with the value that stays when no case matches. */
	result = -5;

	/* 6.6.4.2: when no case matches and there is no default label, the switch does nothing. */
	switch (value) {
	case 1:
		result = 1;
		break;
	case 2:
		result = 2;
		break;
	}

	/* Reports the arm or the starting value. */
	return result;
}

/* Reports the arm of a switch whose controlling expression is an unsigned char. */
static int
on_unsigned_char(
	unsigned char value)
{
	int result;

	/* Starts with a value for no arm. */
	result = 0;

	/* 6.6.4.2: the controlling expression is promoted to int, and the labels are converted to the promoted type. */
	switch (value) {
	case 200:
		result = 1;
		break;
	case 255:
		result = 2;
		break;
	case 0:
		result = 3;
		break;
	case -56:
		result = 4;
		break;
	default:
		result = 5;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the arm of a switch whose controlling expression is a signed char. */
static int
on_signed_char(
	signed char value)
{
	int result;

	/* Starts with a value for no arm. */
	result = 0;

	/* 6.6.4.2: the controlling expression keeps its negative value when promoted, so negative labels match. */
	switch (value) {
	case -1:
		result = 1;
		break;
	case -128:
		result = 2;
		break;
	case 127:
		result = 3;
		break;
	default:
		result = 4;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the arm of a switch whose controlling expression is an unsigned int and whose label is negative. */
static int
on_unsigned_int(
	unsigned int value)
{
	int result;

	/* Starts with a value for no arm. */
	result = 0;

	/* 6.6.4.2: each label is converted to the type of the controlling expression, so minus one is the largest value. */
	switch (value) {
	case -1:
		result = 1;
		break;
	case 0:
		result = 2;
		break;
	case 3000000000U:
		result = 3;
		break;
	default:
		result = 4;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the arm of a switch whose controlling expression is a long and whose labels need a long. */
static int
on_long(
	long value)
{
	int result;

	/* Starts with a value for no arm. */
	result = 0;

	/* 6.6.4.2: a controlling expression of type long compares with labels of type long, which do not fit in an int where long is wider. */
	switch (value) {
	case LONG_LABEL_HIGH:
		result = 1;
		break;
	case LONG_LABEL_LOW:
		result = 2;
		break;
	case 5:
		result = 3;
		break;
	default:
		result = 4;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the arm of a switch on an enumerated type. */
static int
on_enum(
	enum direction value)
{
	int result;

	/* Starts with a value for no arm. */
	result = 0;

	/* 6.6.4.2: enumeration constants are constant expressions of type int and can be the labels. */
	switch (value) {
	case DIRECTION_NORTH:
		result = 10;
		break;
	case DIRECTION_EAST:
		result = 20;
		break;
	case DIRECTION_SOUTH:
		result = 30;
		break;
	case DIRECTION_WEST:
		result = 40;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the arm of a switch with sixty-four consecutive labels. */
static int
dense_table(
	int value)
{
	int result;

	/* Starts with a value for no arm. */
	result = -1;

	/* 6.6.4.2: a switch with many consecutive labels picks the right one for each value. */
	switch (value) {
	case 0:
		result = 1;
		break;
	case 1:
		result = 4;
		break;
	case 2:
		result = 7;
		break;
	case 3:
		result = 10;
		break;
	case 4:
		result = 13;
		break;
	case 5:
		result = 16;
		break;
	case 6:
		result = 19;
		break;
	case 7:
		result = 22;
		break;
	case 8:
		result = 25;
		break;
	case 9:
		result = 28;
		break;
	case 10:
		result = 31;
		break;
	case 11:
		result = 34;
		break;
	case 12:
		result = 37;
		break;
	case 13:
		result = 40;
		break;
	case 14:
		result = 43;
		break;
	case 15:
		result = 46;
		break;
	case 16:
		result = 49;
		break;
	case 17:
		result = 52;
		break;
	case 18:
		result = 55;
		break;
	case 19:
		result = 58;
		break;
	case 20:
		result = 61;
		break;
	case 21:
		result = 64;
		break;
	case 22:
		result = 67;
		break;
	case 23:
		result = 70;
		break;
	case 24:
		result = 73;
		break;
	case 25:
		result = 76;
		break;
	case 26:
		result = 79;
		break;
	case 27:
		result = 82;
		break;
	case 28:
		result = 85;
		break;
	case 29:
		result = 88;
		break;
	case 30:
		result = 91;
		break;
	case 31:
		result = 94;
		break;
	case 32:
		result = 97;
		break;
	case 33:
		result = 100;
		break;
	case 34:
		result = 103;
		break;
	case 35:
		result = 106;
		break;
	case 36:
		result = 109;
		break;
	case 37:
		result = 112;
		break;
	case 38:
		result = 115;
		break;
	case 39:
		result = 118;
		break;
	case 40:
		result = 121;
		break;
	case 41:
		result = 124;
		break;
	case 42:
		result = 127;
		break;
	case 43:
		result = 130;
		break;
	case 44:
		result = 133;
		break;
	case 45:
		result = 136;
		break;
	case 46:
		result = 139;
		break;
	case 47:
		result = 142;
		break;
	case 48:
		result = 145;
		break;
	case 49:
		result = 148;
		break;
	case 50:
		result = 151;
		break;
	case 51:
		result = 154;
		break;
	case 52:
		result = 157;
		break;
	case 53:
		result = 160;
		break;
	case 54:
		result = 163;
		break;
	case 55:
		result = 166;
		break;
	case 56:
		result = 169;
		break;
	case 57:
		result = 172;
		break;
	case 58:
		result = 175;
		break;
	case 59:
		result = 178;
		break;
	case 60:
		result = 181;
		break;
	case 61:
		result = 184;
		break;
	case 62:
		result = 187;
		break;
	case 63:
		result = 190;
		break;
	default:
		result = -2;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the arm of a switch with widely spread labels. */
static int
sparse_table(
	long value)
{
	int result;

	/* Starts with a value for no arm. */
	result = 0;

	/* 6.6.4.2: a switch with sparse labels, far apart in value, picks the right one for each value. */
	switch (value) {
	case 1:
		result = 1;
		break;
	case 1000:
		result = 2;
		break;
	case 1000000:
		result = 3;
		break;
	case 1073741824:
		result = 4;
		break;
	case LONG_MAX:
		result = 5;
		break;
	case -1000:
		result = 6;
		break;
	case LONG_MIN:
		result = 7;
		break;
	default:
		result = -1;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Reports the arms of a switch inside a switch. */
static int
nested(
	int outer,
	int inner)
{
	int result;

	/* Starts with a value for no arm. */
	result = 0;

	/* 6.6.4.2: a case label belongs to the nearest enclosing switch, and a break leaves only that switch. */
	switch (outer) {
	case 1:
		switch (inner) {
		case 1:
			result = 11;
			break;
		case 2:
			result = 12;
			break;
		default:
			result = 10;
			break;
		}
		result = result + 1000;
		break;
	case 2:
		switch (inner) {
		case 1:
			result = 21;
			break;
		default:
			result = 20;
			break;
		}
		result = result + 2000;
		break;
	default:
		result = -1;
		break;
	}

	/* Reports the arm. */
	return result;
}

/* Copies bytes with a switch whose labels are inside a loop, a form known as a device that jumps into the loop. */
static int
duff(
	int count)
{
	int total;
	int remaining;

	/* Starts the number of steps counted and the number left to do. */
	total = 0;
	remaining = (count + 3) / 4;

	/* 6.6.4.2: the labels of a switch may be inside a loop in its body, so the switch enters the loop in the middle. */
	if (count > 0) {
		switch (count % 4) {
		case 0:
			do {
				total = total + 1;
		case 3:
				total = total + 1;
		case 2:
				total = total + 1;
		case 1:
				total = total + 1;
			} while (--remaining > 0);
		}
	}

	/* Reports the number of steps done, which is the count. */
	return total;
}

/* Checks the if statement. */
static void
check_if(void)
{
	int zero;
	int *null_pointer;
	int object;
	double real;
	int result;

	/* Gives the controlling operands zero and nonzero values of several types. */
	zero = 0;
	object = 1;
	null_pointer = 0;
	real = 0.5;
	result = 0;

	/* 6.6.4.1: the first substatement is executed when the expression is not zero, and the else one when it is zero. */
	if (object)
		result = 1;
	C90_CHECK(result == 1);
	if (zero)
		result = 2;
	C90_CHECK(result == 1);
	if (zero) {
		result = 3;
	} else {
		result = 4;
	}
	C90_CHECK(result == 4);

	/* 6.6.4.1: the controlling expression may be a pointer or a floating value, which compare with zero. */
	if (&object) {
		result = 5;
	} else {
		result = 6;
	}
	C90_CHECK(result == 5);
	if (null_pointer) {
		result = 7;
	} else {
		result = 8;
	}
	C90_CHECK(result == 8);
	if (real) {
		result = 9;
	} else {
		result = 10;
	}
	C90_CHECK(result == 9);

	/* 6.6.4.1: an else belongs to the nearest if, which the unbraced forms show. */
	C90_CHECK(dangling(1, 1) == 1);
	C90_CHECK(dangling(1, 0) == 2);
	C90_CHECK(dangling(0, 1) == 0);
	C90_CHECK(dangling(0, 0) == 0);

	/* 6.6.4.1: a chain of else-if picks the first true condition. */
	C90_CHECK(chain(-5) == -1);
	C90_CHECK(chain(0) == 0);
	C90_CHECK(chain(5) == 1);
	C90_CHECK(chain(10) == 2);
	C90_CHECK(chain(500) == 2);
}

/* Checks the switch statement. */
static void
check_switch(void)
{
	int index;
	int matched;

	/* Starts the counts. */
	matched = 0;

	/* 6.6.4.2: control passes from the matching label through the following ones until a break. */
	C90_CHECK(fall_through(1) == 111);
	C90_CHECK(fall_through(2) == 110);
	C90_CHECK(fall_through(3) == 100);
	C90_CHECK(fall_through(4) == 11000);
	C90_CHECK(fall_through(5) == 10000);

	/* 6.6.4.2: the default label takes the other values wherever it stands, and falls through like a case. */
	C90_CHECK(default_first(1) == 1);
	C90_CHECK(default_first(2) == 2);
	C90_CHECK(default_first(3) == 99);
	C90_CHECK(default_middle(1) == 1);
	C90_CHECK(default_middle(2) == 2);
	C90_CHECK(default_middle(7) == 101);
	C90_CHECK(default_last(1) == 1);
	C90_CHECK(default_last(2) == 2);
	C90_CHECK(default_last(-8) == 99);

	/* 6.6.4.2: with no default label and no match the switch does nothing. */
	C90_CHECK(no_default(1) == 1);
	C90_CHECK(no_default(2) == 2);
	C90_CHECK(no_default(3) == -5);
	C90_CHECK(no_default(0) == -5);

	/* 6.6.4.2: the promotions and the conversions of the labels follow the type of the controlling expression. */
	C90_CHECK(on_unsigned_char(200) == 1);
	C90_CHECK(on_unsigned_char(255) == 2);
	C90_CHECK(on_unsigned_char(0) == 3);
	C90_CHECK(on_unsigned_char(1) == 5);
	C90_CHECK(on_signed_char(-1) == 1);
	C90_CHECK(on_signed_char(-128) == 2);
	C90_CHECK(on_signed_char(127) == 3);
	C90_CHECK(on_signed_char(0) == 4);
	C90_CHECK(on_unsigned_int(4294967295U) == 1);
	C90_CHECK(on_unsigned_int(0) == 2);
	C90_CHECK(on_unsigned_int(3000000000U) == 3);
	C90_CHECK(on_unsigned_int(7) == 4);
	C90_CHECK(on_long(LONG_LABEL_HIGH) == 1);
	C90_CHECK(on_long(LONG_LABEL_LOW) == 2);
	C90_CHECK(on_long(5) == 3);
	C90_CHECK(on_long(1) == 4);
	C90_CHECK(on_long(LONG_LABEL_OTHER) == 4);

	/* 6.6.4.2: the labels can be the constants of an enumeration. */
	C90_CHECK(on_enum(DIRECTION_NORTH) == 10);
	C90_CHECK(on_enum(DIRECTION_EAST) == 20);
	C90_CHECK(on_enum(DIRECTION_SOUTH) == 30);
	C90_CHECK(on_enum(DIRECTION_WEST) == 40);

	/* 6.6.4.2: a switch with sixty-four consecutive labels picks the label for every value, and the default for others. */
	for (index = 0; index < 64; index++) {
		if (dense_table(index) == index * 3 + 1)
			matched = matched + 1;
	}
	C90_CHECK(matched == 64);
	C90_CHECK(dense_table(-1) == -2);
	C90_CHECK(dense_table(64) == -2);
	C90_CHECK(dense_table(1000) == -2);

	/* 6.6.4.2: a switch with sparse labels picks the right one over the range of a long. */
	C90_CHECK(sparse_table(1) == 1);
	C90_CHECK(sparse_table(1000) == 2);
	C90_CHECK(sparse_table(1000000) == 3);
	C90_CHECK(sparse_table(1073741824L) == 4);
	C90_CHECK(sparse_table(LONG_MAX) == 5);
	C90_CHECK(sparse_table(-1000) == 6);
	C90_CHECK(sparse_table(LONG_MIN) == 7);
	C90_CHECK(sparse_table(2) == -1);
	C90_CHECK(sparse_table(1073741825L) == -1);

	/* 6.6.4.2: switches nested in each other keep their labels and their breaks apart. */
	C90_CHECK(nested(1, 1) == 1011);
	C90_CHECK(nested(1, 2) == 1012);
	C90_CHECK(nested(1, 9) == 1010);
	C90_CHECK(nested(2, 1) == 2021);
	C90_CHECK(nested(2, 5) == 2020);
	C90_CHECK(nested(3, 1) == -1);

	/* 6.6.4.2: the labels of a switch may be inside a loop in its body. */
	C90_CHECK(duff(1) == 1);
	C90_CHECK(duff(2) == 2);
	C90_CHECK(duff(3) == 3);
	C90_CHECK(duff(4) == 4);
	C90_CHECK(duff(7) == 7);
	C90_CHECK(duff(8) == 8);
	C90_CHECK(duff(13) == 13);
	C90_CHECK(duff(0) == 0);
}
