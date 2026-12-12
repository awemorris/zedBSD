/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the keywords and the identifiers.
 *
 * Clauses: 6.1.1, 6.1.2.
 */

#include "c90check.h"

/* An object defined at file scope that a block scope declares with extern. */
int keyword_external = 4;

/* A type made with typedef that the keyword checks use. */
typedef long keyword_long;

/* Checks the keywords of the type specifiers and of the type qualifiers. */
static void check_type_keywords(void);

/* Checks the keywords of the storage class specifiers. */
static void check_storage_keywords(void);

/* Checks the keywords that make selections and iterations. */
static void check_control_keywords(void);

/* Checks the keywords that make aggregate and enumeration types. */
static void check_aggregate_keywords(void);

/* Checks the identifiers: their letters, their case and their significant length. */
static void check_identifiers(void);

/* Returns its argument; the keyword return and a void function are exercised through it. */
static int identity(int value);

/* A function that returns nothing, to use the keyword void. */
static void store_nothing(int *target);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_type_keywords();
	check_storage_keywords();
	check_control_keywords();
	check_aggregate_keywords();
	check_identifiers();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-1-keywords");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns its argument; the keyword return and a void function are exercised through it. */
static int
identity(
	int value)
{
	/* 6.1.1: the keyword return ends the function with the value. */
	return value;
}

/* A function that returns nothing, to use the keyword void. */
static void
store_nothing(
	int *target)
{
	/* 6.1.1: the keyword void declares a function without a value, and return ends it. */
	*target = 1;
	return;
}

/* Checks the keywords of the type specifiers and of the type qualifiers. */
static void
check_type_keywords(void)
{
	char character_value;
	signed char signed_char_value;
	unsigned char unsigned_char_value;
	short short_value;
	unsigned short unsigned_short_value;
	int int_value;
	signed int signed_int_value;
	unsigned int unsigned_int_value;
	long long_value;
	unsigned long unsigned_long_value;
	float float_value;
	double double_value;
	long double long_double_value;
	const int constant_value = 9;
	volatile int volatile_value;
	int stored;

	/* Gives every object a value that uses its own type. */
	character_value = 'a';
	signed_char_value = -3;
	unsigned_char_value = 200;
	short_value = -300;
	unsigned_short_value = 60000;
	int_value = -70000;
	signed_int_value = -1;
	unsigned_int_value = 4000000000U;
	long_value = -5L;
	unsigned_long_value = 7UL;
	float_value = 1.5F;
	double_value = 2.5;
	long_double_value = 3.5L;
	volatile_value = 6;
	stored = 0;

	/* 6.1.1: char, signed char and unsigned char hold their own ranges. */
	C90_CHECK(character_value == 'a');
	C90_CHECK(signed_char_value == -3);
	C90_CHECK(unsigned_char_value == 200);

	/* 6.1.1: short, unsigned short, int, signed and unsigned hold their own ranges. */
	C90_CHECK(short_value == -300);
	C90_CHECK(unsigned_short_value == 60000);
	C90_CHECK(int_value == -70000);
	C90_CHECK(signed_int_value == -1);
	C90_CHECK(unsigned_int_value == 4000000000U);

	/* 6.1.1: long and unsigned long hold their own ranges. */
	C90_CHECK(long_value == -5L);
	C90_CHECK(unsigned_long_value == 7UL);

	/* 6.1.1: float, double and long double hold values with a binary fraction exactly. */
	C90_CHECK(float_value == 1.5F);
	C90_CHECK(double_value == 2.5);
	C90_CHECK(long_double_value == 3.5L);

	/* 6.1.1: const and volatile qualify an object without changing its value. */
	C90_CHECK(constant_value == 9);
	C90_CHECK(volatile_value == 6);

	/* 6.1.1: the keyword void declares a function without a value. */
	store_nothing(&stored);
	C90_CHECK(stored == 1);

	/* 6.1.1: the keyword sizeof gives the size of a type or an expression. */
	C90_CHECK(sizeof(char) == 1);
	C90_CHECK(sizeof int_value == sizeof(int));

	/* 6.1.1: a typedef name made with the keyword long keeps the type. */
	C90_CHECK(sizeof(keyword_long) == sizeof(long));
}

/* Checks the keywords of the storage class specifiers. */
static void
check_storage_keywords(void)
{
	auto int automatic_value = 3;
	register int register_value = 4;
	static int static_value = 5;
	extern int keyword_external;
	int external_read;

	/* Reads the external object through the block scope declaration. */
	external_read = keyword_external;

	/* 6.1.1: auto, register, static and extern each name a storage class. */
	C90_CHECK(automatic_value == 3);
	C90_CHECK(register_value == 4);
	C90_CHECK(static_value == 5);
	C90_CHECK(external_read == 4);

	/* 6.1.1: the keyword return passes a value out of a function. */
	C90_CHECK(identity(8) == 8);
}

/* Checks the keywords that make selections and iterations. */
static void
check_control_keywords(void)
{
	int index;
	int total;
	int arm;

	/* Counts the values the iterations visit. */
	total = 0;
	arm = 0;

	/* 6.1.1: the keywords for, if, continue and break control an iteration. */
	for (index = 0; index < 10; index++) {
		if (index == 2)
			continue;
		if (index == 5)
			break;
		total = total + index;
	}
	C90_CHECK(total == 0 + 1 + 3 + 4);

	/* 6.1.1: the keywords while and do repeat a statement. */
	index = 0;
	while (index < 3)
		index++;
	C90_CHECK(index == 3);
	do {
		index--;
	} while (index > 0);
	C90_CHECK(index == 0);

	/* 6.1.1: the keywords switch, case and default select an arm; else selects the other branch. */
	switch (index + 1) {
	case 0:
		arm = 10;
		break;
	case 1:
		arm = 11;
		break;
	default:
		arm = 12;
		break;
	}
	C90_CHECK(arm == 11);
	if (arm == 0) {
		arm = 1;
	} else {
		arm = 2;
	}
	C90_CHECK(arm == 2);

	/* 6.1.1: the keyword goto jumps to a label. */
	goto skip;
	arm = 99;
skip:
	C90_CHECK(arm == 2);
}

/* Checks the keywords that make aggregate and enumeration types. */
static void
check_aggregate_keywords(void)
{
	struct keyword_pair {
		int first;
		int second;
	} pair;
	union keyword_union {
		int integer;
		char text[8];
	} either;
	enum keyword_color {
		KEYWORD_RED,
		KEYWORD_GREEN = 5,
		KEYWORD_BLUE
	} color;

	/* Gives the aggregates values through each keyword. */
	pair.first = 3;
	pair.second = 4;
	either.integer = 12;
	color = KEYWORD_BLUE;

	/* 6.1.1: struct, union and enum make the types the declarations use. */
	C90_CHECK(pair.first + pair.second == 7);
	C90_CHECK(either.integer == 12);
	C90_CHECK(sizeof either >= sizeof(int));
	C90_CHECK(color == 6);
	C90_CHECK(KEYWORD_RED == 0);
}

/* Checks the identifiers: their letters, their case and their significant length. */
static void
check_identifiers(void)
{
	int abcdefghijklmnopqrstuvwxyz1234a;
	int abcdefghijklmnopqrstuvwxyz1234b;
	int Value;
	int value;
	int _under_score_9;
	int a1;

	/* Gives the look-alike names different values. */
	abcdefghijklmnopqrstuvwxyz1234a = 1;
	abcdefghijklmnopqrstuvwxyz1234b = 2;
	Value = 3;
	value = 4;
	_under_score_9 = 5;
	a1 = 6;

	/* 6.1.2: the first 31 characters of an internal name are significant, so these two differ. */
	C90_CHECK(abcdefghijklmnopqrstuvwxyz1234a == 1);
	C90_CHECK(abcdefghijklmnopqrstuvwxyz1234b == 2);

	/* 6.1.2: lower and upper case letters are different in an identifier. */
	C90_CHECK(Value == 3);
	C90_CHECK(value == 4);

	/* 6.1.2: an identifier may contain digits and underscores, and begin with an underscore. */
	C90_CHECK(_under_score_9 == 5);
	C90_CHECK(a1 == 6);
}
