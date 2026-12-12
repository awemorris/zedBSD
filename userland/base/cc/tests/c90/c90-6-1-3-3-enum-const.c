/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: enumeration constants and enumerated types.
 *
 * Clauses: 6.1.3.3, 6.5.2.2.
 */

#include "c90check.h"

/* An enumeration whose constants take the default values, counting from zero. */
enum defaults {
	DEFAULT_A,
	DEFAULT_B,
	DEFAULT_C
};

/* An enumeration with explicit values, a continuation after each explicit value and a negative start. */
enum explicit_values {
	EXPLICIT_THREE = 3,
	EXPLICIT_FOUR,
	EXPLICIT_TEN = 10,
	EXPLICIT_ELEVEN,
	EXPLICIT_MINUS_TWO = -2,
	EXPLICIT_MINUS_ONE,
	EXPLICIT_ZERO,
	EXPLICIT_ONE
};

/* An enumeration with equal values and with values made from earlier constants of the same list. */
enum computed {
	COMPUTED_BASE = 5,
	COMPUTED_SAME = COMPUTED_BASE,
	COMPUTED_SUM = COMPUTED_BASE + 2,
	COMPUTED_SIZE = sizeof(int) * 2,
	COMPUTED_AFTER
};

/* An enumeration with no tag, which only introduces constants. */
enum {
	ANONYMOUS_FIRST = 7,
	ANONYMOUS_SECOND
};

/* An object of an enumerated type declared together with the type. */
static enum defaults global_value = DEFAULT_C;

/* Reports the name index of an enumeration constant through a switch with enumeration case labels. */
static int classify(enum defaults value);

/* Checks the values of the constants. */
static void check_values(void);

/* Checks the use of the constants in constant expressions. */
static void check_constant_uses(void);

/* Checks the enumerated type and its objects. */
static void check_enumerated_type(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_values();
	check_constant_uses();
	check_enumerated_type();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-3-3-enum-const");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports the name index of an enumeration constant through a switch with enumeration case labels. */
static int
classify(
	enum defaults value)
{
	int index;

	/* Starts with a value for the case where no label matches. */
	index = -1;

	/* 6.1.3.3: enumeration constants are constant expressions and so may be case labels. */
	switch (value) {
	case DEFAULT_A:
		index = 100;
		break;
	case DEFAULT_B:
		index = 200;
		break;
	case DEFAULT_C:
		index = 300;
		break;
	default:
		index = -1;
		break;
	}

	/* Reports the index selected by the switch. */
	return index;
}

/* Checks the values of the constants. */
static void
check_values(void)
{
	/* 6.1.3.3: the first constant has the value zero and each following one is one more. */
	C90_CHECK(DEFAULT_A == 0);
	C90_CHECK(DEFAULT_B == 1);
	C90_CHECK(DEFAULT_C == 2);

	/* 6.1.3.3: a constant with an explicit value sets the next default one more than itself. */
	C90_CHECK(EXPLICIT_THREE == 3);
	C90_CHECK(EXPLICIT_FOUR == 4);
	C90_CHECK(EXPLICIT_TEN == 10);
	C90_CHECK(EXPLICIT_ELEVEN == 11);

	/* 6.1.3.3: an explicit value may be negative and the following constants count up through zero. */
	C90_CHECK(EXPLICIT_MINUS_TWO == -2);
	C90_CHECK(EXPLICIT_MINUS_ONE == -1);
	C90_CHECK(EXPLICIT_ZERO == 0);
	C90_CHECK(EXPLICIT_ONE == 1);

	/* 6.1.3.3: different constants may have equal values, and a value may use an earlier constant. */
	C90_CHECK(COMPUTED_SAME == COMPUTED_BASE);
	C90_CHECK(COMPUTED_SUM == 7);
	C90_CHECK(COMPUTED_SIZE == 2 * sizeof(int));
	C90_CHECK(COMPUTED_AFTER == COMPUTED_SIZE + 1);

	/* 6.1.3.3: an enumeration with no tag introduces its constants as well. */
	C90_CHECK(ANONYMOUS_FIRST == 7);
	C90_CHECK(ANONYMOUS_SECOND == 8);
}

/* Checks the use of the constants in constant expressions. */
static void
check_constant_uses(void)
{
	int table[EXPLICIT_TEN];
	int total;
	int index;

	/* Fills the table whose size comes from an enumeration constant. */
	total = 0;
	for (index = 0; index < EXPLICIT_TEN; index++) {
		table[index] = index;
		total = total + table[index];
	}

	/* 6.1.3.3: the constants have type int, so they take part in integer arithmetic. */
	C90_CHECK(sizeof DEFAULT_A == sizeof(int));
	C90_CHECK(sizeof EXPLICIT_MINUS_ONE == sizeof(int));
	C90_CHECK(EXPLICIT_MINUS_ONE < 0);
	C90_CHECK(DEFAULT_B + DEFAULT_C == 3);

	/* 6.4: the constant is a constant expression, here the size of an array. */
	C90_CHECK(sizeof table == EXPLICIT_TEN * sizeof(int));
	C90_CHECK(total == 45);

	/* 6.6.4.2: the constants are case labels, and each selects its own arm. */
	C90_CHECK(classify(DEFAULT_A) == 100);
	C90_CHECK(classify(DEFAULT_B) == 200);
	C90_CHECK(classify(DEFAULT_C) == 300);
}

/* Checks the enumerated type and its objects. */
static void
check_enumerated_type(void)
{
	enum explicit_values local;
	int as_integer;
	enum defaults from_integer;

	/* Stores constants in the enumerated objects, and an integer in an object of an enumerated type. */
	local = EXPLICIT_ELEVEN;
	as_integer = local;
	from_integer = DEFAULT_B;
	from_integer = (enum defaults)2;

	/* 6.5.2.2: an enumerated type is compatible with an integer type, so a value converts both ways. */
	C90_CHECK(as_integer == 11);
	C90_CHECK(from_integer == DEFAULT_C);
	C90_CHECK(global_value == DEFAULT_C);

	/* 6.5.2.2: the type is int in this implementation, so objects of it have the size of int. */
	C90_CHECK(sizeof(enum defaults) == sizeof(int));
	C90_CHECK(sizeof local == sizeof(int));

	/* 6.5.2.2: an object of an enumerated type compares and counts like an integer. */
	local = EXPLICIT_MINUS_TWO;
	C90_CHECK(local < 0);
	local = (enum explicit_values)(local + 1);
	C90_CHECK(local == EXPLICIT_MINUS_ONE);
}
