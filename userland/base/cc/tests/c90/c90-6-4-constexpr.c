/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: constant expressions.
 *
 * Clauses: 6.4.
 */

#include <limits.h>
#include <stddef.h>

#include "c90check.h"

/* A structure that has members with addresses taken in constant expressions. */
struct member_table {
	int first;
	char second[4];
	double third;
};

/* An enumeration whose values are given by constant expressions of several forms. */
enum computed {
	COMPUTED_SUM = 3 + 4 * 2,
	COMPUTED_SHIFT = 1 << 4,
	COMPUTED_CONDITION = (sizeof(int) == 4) ? 40 : 80,
	COMPUTED_CAST = (int)7.9,
	COMPUTED_CHARACTER = 'A' + 1,
	COMPUTED_NEGATIVE = -(2 * 3),
	COMPUTED_SIZE = sizeof(struct member_table) / sizeof(int)
};

/* A structure with bit-fields whose widths are constant expressions. */
struct bits {
	unsigned int small : 1 + 2;
	unsigned int middle : sizeof(char) * 4;
	unsigned int rest : 8 - 3 - 3;
};

/* An array whose size is a constant expression of several operators. */
static char sized[sizeof(int) * 2 + 1];

/* An array whose size comes from a conditional constant expression. */
static char chosen[sizeof(int) == 4 ? 8 : 16];

/* An array whose size comes from an enumeration constant. */
static int from_enum[COMPUTED_SHIFT];

/* The objects whose addresses static initializers take. */
static int object_one = 11;

/* An array whose element addresses static initializers take. */
static int table[6] = { 10, 20, 30, 40, 50, 60 };

/* A structure whose member addresses static initializers take. */
static struct member_table members = { 7, "abc", 2.5 };

/* Returns its argument plus one; its address is a constant in a static initializer. */
static int increment(int value);

/* A pointer initialized with the address of an object. */
static int *to_object = &object_one;

/* A pointer initialized with the address of an array element. */
static int *to_element = &table[2];

/* A pointer initialized with the address of an array element plus an integer constant expression. */
static int *to_later_element = &table[1] + 2;

/* A pointer initialized with the array name and an integer constant, which is an address plus an offset. */
static int *to_array_offset = table + 3;

/* A pointer initialized with the address of a member of a structure. */
static char *to_member = members.second;

/* A pointer initialized with the address of a structure member by the address operator. */
static double *to_third = &members.third;

/* A pointer initialized with a string literal plus an offset. */
static const char *to_text = "abcdef" + 2;

/* A pointer initialized with a string literal. */
static const char *whole_text = "abcdef";

/* A pointer initialized with the null pointer constant in two forms. */
static int *null_one = 0;

/* A pointer initialized with a cast null pointer. */
static char *null_two = (char *)0;

/* A pointer to void initialized with the address of an object. */
static void *to_void = &object_one;

/* A pointer to a function initialized with the function designator. */
static int (*to_function)(int) = increment;

/* An array of pointers to elements, whose elements are address constants. */
static int *pointer_array[3] = { &table[0], &table[5], &object_one };

/* A floating object initialized with an arithmetic constant expression of floating operands. */
static double quarter = 1.0 / 4;

/* A float initialized with a constant expression mixing integer and floating operands. */
static float scaled = 2 * 1.5;

/* An integer initialized with a cast of a floating constant, which an arithmetic constant expression allows. */
static int truncated = (int)3.9;

/* An unsigned initialized with a constant expression that wraps. */
static unsigned int wrapped = UINT_MAX + 2;

/* A long initialized with a constant expression of several operators and a sizeof. */
static long mixed = (long)sizeof(long) * 10 + (3 > 2) + ('b' - 'a');

/* Returns its argument plus one; its address is a constant in a static initializer. */
static int
increment(
	int value)
{
	/* Reports the argument plus one. */
	return value + 1;
}

/* Reports the arm a switch with constant expression labels picks. */
static int pick(int value);

/* Checks the integer constant expressions in the contexts that require them. */
static void check_integer_contexts(void);

/* Checks the arithmetic constant expressions in static initializers. */
static void check_arithmetic_initializers(void);

/* Checks the address constants in static initializers. */
static void check_address_initializers(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_integer_contexts();
	check_arithmetic_initializers();
	check_address_initializers();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-4-constexpr");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports the arm a switch with constant expression labels picks. */
static int
pick(
	int value)
{
	int arm;

	/* Starts with a value for no arm. */
	arm = 0;

	/* 6.4: the labels of a switch are integer constant expressions of several forms. */
	switch (value) {
	case 1 + 2:
		arm = 1;
		break;
	case 'a':
		arm = 2;
		break;
	case sizeof(int) * 4:
		arm = 3;
		break;
	case 1 << 5:
		arm = 4;
		break;
	case COMPUTED_SUM + 100:
		arm = 5;
		break;
	case -1:
		arm = 6;
		break;
	case (int)2.9 + 50:
		arm = 7;
		break;
	case 3 > 2 ? 200 : 300:
		arm = 8;
		break;
	default:
		arm = -1;
		break;
	}

	/* Reports the arm. */
	return arm;
}

/* Checks the integer constant expressions in the contexts that require them. */
static void
check_integer_contexts(void)
{
	int local[2 * 3 + 1];
	struct bits bits;

	/* Fills the bit-fields with their largest values. */
	bits.small = 7;
	bits.middle = 15;
	bits.rest = 3;

	/* 6.4: an array size is an integer constant expression, of any operators. */
	sized[8] = 'x';
	C90_CHECK(sized[8] == 'x');
	C90_CHECK(sizeof local == 7 * sizeof(int));
	C90_CHECK(sizeof sized == 9);
	C90_CHECK(sizeof chosen == 8);
	C90_CHECK(sizeof from_enum == 16 * sizeof(int));

	/* 6.4: the values of the enumeration constants are the values of their constant expressions. */
	C90_CHECK(COMPUTED_SUM == 11);
	C90_CHECK(COMPUTED_SHIFT == 16);
	C90_CHECK(COMPUTED_CONDITION == 40);
	C90_CHECK(COMPUTED_CAST == 7);
	C90_CHECK(COMPUTED_CHARACTER == 66);
	C90_CHECK(COMPUTED_NEGATIVE == -6);
	C90_CHECK(COMPUTED_SIZE == sizeof(struct member_table) / sizeof(int));

	/* 6.4: the widths of bit-fields are integer constant expressions, and the fields hold the values that fit. */
	C90_CHECK(bits.small == 7);
	C90_CHECK(bits.middle == 15);
	C90_CHECK(bits.rest == 3);
	bits.small = 8;
	C90_CHECK(bits.small == 0);
	bits.rest = 5;
	C90_CHECK(bits.rest == 1);

	/* 6.4: the labels of a switch are integer constant expressions, and a value picks the matching one. */
	C90_CHECK(pick(3) == 1);
	C90_CHECK(pick('a') == 2);
	C90_CHECK(pick(16) == 3);
	C90_CHECK(pick(32) == 4);
	C90_CHECK(pick(111) == 5);
	C90_CHECK(pick(-1) == 6);
	C90_CHECK(pick(52) == 7);
	C90_CHECK(pick(200) == 8);
	C90_CHECK(pick(4) == -1);

	/* 6.4: the constant expressions follow the usual arithmetic rules for types and conversions. */
	C90_CHECK(COMPUTED_SUM / 2 == 5);
	C90_CHECK(-7 / 2 == -3);
	C90_CHECK(UINT_MAX + 1 == 0);
	C90_CHECK((sizeof(int) > 2) == 1);
	C90_CHECK(('a' < 'b' && 1) == 1);
}

/* Checks the arithmetic constant expressions in static initializers. */
static void
check_arithmetic_initializers(void)
{
	/* 6.4: an arithmetic constant expression may have floating operands in an initializer. */
	C90_CHECK(quarter == 0.25);
	C90_CHECK(scaled == 3.0F);

	/* 6.4: a cast of arithmetic type to arithmetic type may appear in an arithmetic constant expression. */
	C90_CHECK(truncated == 3);

	/* 6.4: the unsigned arithmetic of the constant expression is reduced modulo the range. */
	C90_CHECK(wrapped == 1U);

	/* 6.4: the sizeof operator, comparisons and character constants take part. */
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(mixed == 8 * 10 + 1 + 1);
#else
	C90_CHECK(mixed == 4 * 10 + 1 + 1);
#endif
}

/* Checks the address constants in static initializers. */
static void
check_address_initializers(void)
{
	/* 6.4: the address of an object of static storage duration is an address constant. */
	C90_CHECK(to_object == &object_one);
	C90_CHECK(*to_object == 11);
	C90_CHECK(to_void == &object_one);

	/* 6.4: the address of an element, with or without an integer constant added, is an address constant. */
	C90_CHECK(to_element == &table[2]);
	C90_CHECK(*to_element == 30);
	C90_CHECK(to_later_element == &table[3]);
	C90_CHECK(*to_later_element == 40);
	C90_CHECK(to_array_offset == &table[3]);
	C90_CHECK(*to_array_offset == 40);

	/* 6.4: the address of a member of a static structure is an address constant. */
	C90_CHECK(to_member == members.second);
	C90_CHECK(to_member[1] == 'b');
	C90_CHECK(to_third == &members.third);
	C90_CHECK(*to_third == 2.5);

	/* 6.4: a string literal is an address constant, and so is the literal plus an integer constant. */
	C90_CHECK(whole_text[0] == 'a');
	C90_CHECK(whole_text[5] == 'f');
	C90_CHECK(*to_text == 'c');
	C90_CHECK(to_text[3] == 'f');

	/* 6.4: a null pointer constant and a cast null pointer constant initialize pointers to null. */
	C90_CHECK(null_one == 0);
	C90_CHECK(null_two == 0);

	/* 6.4: a function designator is an address constant, and the pointer can call it. */
	C90_CHECK(to_function == increment);
	C90_CHECK(to_function(4) == 5);

	/* 6.4: an array of address constants is initialized with the addresses of different objects. */
	C90_CHECK(*pointer_array[0] == 10);
	C90_CHECK(*pointer_array[1] == 60);
	C90_CHECK(pointer_array[2] == &object_one);
}
