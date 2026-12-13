/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: generic selection.
 *
 * Clauses: 6.5.1.1, 6.4.4.1, 6.4.4.4, 6.3.2.1.
 *
 * Every selection names a type of the controlling expression and the number the
 * association for that type holds, so the expected number of each check is the
 * type the standard gives the expression, worked out by hand.
 */

#include "c17check.h"

/*
 * The number each basic type is given by the type-code selection.
 *
 * Values referenced: [C17] 6.5.1.1p2 and p3 (the association whose type name is
 * compatible with the type of the controlling expression is selected, and the
 * default association is the fallback).
 */
#define TYPE_CODE(expression) _Generic((expression), \
	_Bool: 1, \
	char: 2, \
	signed char: 3, \
	unsigned char: 4, \
	short: 5, \
	unsigned short: 6, \
	int: 7, \
	unsigned int: 8, \
	long: 9, \
	unsigned long: 10, \
	long long: 11, \
	unsigned long long: 12, \
	float: 13, \
	double: 14, \
	long double: 15, \
	char *: 16, \
	const char *: 17, \
	void *: 18, \
	default: 99)

/*
 * The type-generic selection of the standard's example: the default association
 * is written between the others, and a type that matches none of the named ones
 * takes the default.
 *
 * Procedure referenced: [C17] 6.5.1.1p5 (EXAMPLE, the cbrt type-generic macro).
 */
#define KIND_OF(x) _Generic((x), \
	long double: kind_long_double, \
	default: kind_double, \
	float: kind_float)(x)

/* Two tagged types that have the same shape and are not compatible with each other. */
struct generic_left {
	int member;
};

/* The second tagged type. */
struct generic_right {
	int member;
};

/* An enumeration whose enumeration constants have the type int. */
enum generic_color {
	GENERIC_RED = 1,
	GENERIC_GREEN
};

/* A typedef name, which names the type it was defined as. */
typedef int generic_int_alias;

/* The object the selected result expression of an lvalue selection designates. */
static int generic_target;

/* The object the unselected result expression of an lvalue selection would designate. */
static int generic_other;

/* Counts how many times the side-effect expressions of the selections ran. */
static int generic_side_effects;

/* Returns 1: the kind of a float operand. */
static int kind_float(float value);

/* Returns 2: the kind of a double operand. */
static int kind_double(double value);

/* Returns 3: the kind of a long double operand. */
static int kind_long_double(long double value);

/* Adds one to the side-effect counter and returns the new count. */
static int generic_bump(void);

/* Returns twice its argument. */
static int generic_twice(int value);

/* Returns three times its argument. */
static int generic_thrice(int value);

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the type each kind of constant and cast expression is given. */
static void check_basic_types(void);

/* Checks the types of expressions made with the usual arithmetic conversions. */
static void check_converted_types(void);

/* Checks that the controlling expression undergoes the lvalue, array and function conversions. */
static void check_conversions(void);

/* Checks that only the selected expression is evaluated. */
static void check_evaluation(void);

/* Checks that the generic selection has the type, the value and the lvalue-ness of its result expression. */
static void check_result(void);

/* Checks the position of the default association and a selection that holds only the default. */
static void check_default(void);

/* Checks pointer, structure, enumeration and typedef types as controlling expressions. */
static void check_derived_types(void);

/* Checks the type-generic macro of the standard's example. */
static void check_type_generic_macro(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_basic_types();
	check_converted_types();
	check_conversions();
	check_evaluation();
	check_result();
	check_default();
	check_derived_types();
	check_type_generic_macro();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 8);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-5-1-1-generic");

	/* Ends with the status of the checks. */
	return status;
}

/* Returns 1: the kind of a float operand. */
static int
kind_float(float value)
{
	/* The value only has to be taken; the kind is the result. */
	(void)value;
	return 1;
}

/* Returns 2: the kind of a double operand. */
static int
kind_double(double value)
{
	/* The value only has to be taken; the kind is the result. */
	(void)value;
	return 2;
}

/* Returns 3: the kind of a long double operand. */
static int
kind_long_double(long double value)
{
	/* The value only has to be taken; the kind is the result. */
	(void)value;
	return 3;
}

/* Adds one to the side-effect counter and returns the new count. */
static int
generic_bump(void)
{
	/* Counts this call. */
	generic_side_effects++;

	/* Returns the count so far. */
	return generic_side_effects;
}

/* Returns twice its argument. */
static int
generic_twice(int value)
{
	/* Doubles the argument. */
	return value * 2;
}

/* Returns three times its argument. */
static int
generic_thrice(int value)
{
	/* Triples the argument. */
	return value * 3;
}

/* Checks the type each kind of constant and cast expression is given. */
static void
check_basic_types(void)
{
	/* 6.4.4.1p5: an unsuffixed decimal constant that fits has the type int. */
	C17_CHECK(TYPE_CODE(1) == 7);

	/* 6.4.4.1p5: the suffix u gives unsigned int, l gives long, ul gives unsigned long. */
	C17_CHECK(TYPE_CODE(1u) == 8);
	C17_CHECK(TYPE_CODE(1L) == 9);
	C17_CHECK(TYPE_CODE(1UL) == 10);

	/* 6.4.4.1p5: the suffix ll gives long long, ull gives unsigned long long. */
	C17_CHECK(TYPE_CODE(1LL) == 11);
	C17_CHECK(TYPE_CODE(1ULL) == 12);

	/* 6.4.4.2p4: an unsuffixed floating constant has the type double, f gives float, l gives long double. */
	C17_CHECK(TYPE_CODE(1.0) == 14);
	C17_CHECK(TYPE_CODE(1.0f) == 13);
	C17_CHECK(TYPE_CODE(1.0L) == 15);

	/* 6.4.4.4p10: an integer character constant has the type int. */
	C17_CHECK(TYPE_CODE('a') == 7);

	/* 6.5.4p5: a cast gives the unqualified version of the named type. */
	C17_CHECK(TYPE_CODE((_Bool)1) == 1);
	C17_CHECK(TYPE_CODE((char)1) == 2);
	C17_CHECK(TYPE_CODE((signed char)1) == 3);
	C17_CHECK(TYPE_CODE((unsigned char)1) == 4);
	C17_CHECK(TYPE_CODE((short)1) == 5);
	C17_CHECK(TYPE_CODE((unsigned short)1) == 6);

	/* 6.2.5p15: char is a type of its own, distinct from signed char and unsigned char. */
	C17_CHECK(_Generic((char)0, signed char: 1, unsigned char: 2, char: 3) == 3);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the types of expressions made with the usual arithmetic conversions. */
static void
check_converted_types(void)
{
	/* 6.3.1.1p2: operands narrower than int are promoted to int before the operation. */
	C17_CHECK(TYPE_CODE((char)1 + (char)1) == 7);
	C17_CHECK(TYPE_CODE((short)1 * 2) == 7);
	C17_CHECK(TYPE_CODE((unsigned char)1 + (unsigned char)1) == 7);

	/* 6.3.1.8p1: the usual arithmetic conversions pick the wider or the unsigned type. */
	C17_CHECK(TYPE_CODE(1 + 1L) == 9);
	C17_CHECK(TYPE_CODE(1u + 1) == 8);
	C17_CHECK(TYPE_CODE(1UL + 1L) == 10);
	C17_CHECK(TYPE_CODE(1.0f + 1) == 13);
	C17_CHECK(TYPE_CODE(1.0f + 1.0) == 14);
	C17_CHECK(TYPE_CODE(1.0 + 1.0L) == 15);

	/* 6.5.15p5: the conditional operator converts its second and third operands to a common type. */
	C17_CHECK(TYPE_CODE(1 ? 1 : 1.0) == 14);

	/* 6.5.3.3p3: the operand of unary minus is promoted, so the result of a short is an int. */
	C17_CHECK(TYPE_CODE(-(short)1) == 7);

	/* 6.5.3.4p5: the value of sizeof is of the type size_t, an unsigned integer type. */
	C17_CHECK(TYPE_CODE(sizeof(int)) == TYPE_CODE(sizeof(char)));
	C17_CHECK(TYPE_CODE(sizeof(int)) != 99);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the controlling expression undergoes the lvalue, array and function conversions. */
static void
check_conversions(void)
{
	const int constant_value = 4;
	volatile int volatile_value = 5;
	const volatile unsigned long both_value = 6UL;
	char text[3] = "ab";
	int numbers[3] = { 1, 2, 3 };
	const char *pointer_to_constant = text;

	/* 6.5.1.1p2 footnote 95: the lvalue conversion drops the type qualifiers of the controlling expression. */
	C17_CHECK(TYPE_CODE(constant_value) == 7);
	C17_CHECK(TYPE_CODE(volatile_value) == 7);
	C17_CHECK(TYPE_CODE(both_value) == 10);
	C17_CHECK(_Generic(constant_value, int: 1, default: 2) == 1);

	/* 6.5.1.1p2: an array type is converted to a pointer to its element type. */
	C17_CHECK(TYPE_CODE(text) == 16);
	C17_CHECK(_Generic(numbers, int *: 1, default: 2) == 1);
	C17_CHECK(TYPE_CODE("literal") == 16);

	/* 6.3.2.1p3: the address of an array is a pointer to the whole array, not to its element. */
	C17_CHECK(_Generic(&numbers, int (*)[3]: 1, int *: 2, default: 3) == 1);

	/* 6.5.1.1p2: only the top level qualifiers go, so a pointer to a constant keeps its type. */
	C17_CHECK(TYPE_CODE(pointer_to_constant) == 17);
	C17_CHECK(_Generic(pointer_to_constant, const char *: 1, char *: 2, default: 3) == 1);

	/* 6.5.1.1p2: a function designator is converted to a pointer to the function. */
	C17_CHECK(_Generic(generic_twice, int (*)(int): 1, default: 2) == 1);
	C17_CHECK(_Generic(&generic_twice, int (*)(int): 1, default: 2) == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that only the selected expression is evaluated. */
static void
check_evaluation(void)
{
	int controlled;
	int selected;

	/* Confirms the counter works: a call that is evaluated adds one. */
	generic_side_effects = 0;
	selected = generic_bump();
	C17_CHECK(selected == 1);
	C17_CHECK(generic_side_effects == 1);

	/* 6.5.1.1p3: the controlling expression is not evaluated, so the call in it does not happen. */
	generic_side_effects = 0;
	controlled = _Generic(generic_bump(), int: 5, default: 6);
	C17_CHECK(controlled == 5);
	C17_CHECK(generic_side_effects == 0);

	/* 6.5.1.1p3: none of the expressions of the other associations is evaluated. */
	selected = _Generic(1, int: 7, long: generic_side_effects++, default: generic_side_effects += 10);
	C17_CHECK(selected == 7);
	C17_CHECK(generic_side_effects == 0);

	/* 6.5.1.1p3: the expression of the selected association is evaluated, once. */
	selected = _Generic(1L, int: 0, long: generic_side_effects++, default: 0);
	C17_CHECK(selected == 0);
	C17_CHECK(generic_side_effects == 1);

	/* 6.5.1.1p3: the default association is evaluated when it is the one selected. */
	selected = _Generic(1.0, int: 0, default: generic_side_effects += 10);
	C17_CHECK(selected == 11);
	C17_CHECK(generic_side_effects == 11);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that the generic selection has the type, the value and the lvalue-ness of its result expression. */
static void
check_result(void)
{
	int call_result;
	int *address;

	/* 6.5.1.1p4: the type of the selection is the type of its result expression alone. */
	C17_CHECK(sizeof(_Generic(1, int: 1.5, default: 0)) == sizeof(double));
	C17_CHECK(sizeof(_Generic(1L, int: 1.5, long: (char)1)) == 1);
	C17_CHECK(sizeof(_Generic(1, int: 'a', long: 1L)) == sizeof(int));

	/* 6.5.1.1p4: the value of the selection is the value of its result expression. */
	C17_CHECK(_Generic(1, int: 40 + 2, default: 0) == 42);

	/* 6.5.1.1p4: the selection is an lvalue when its result expression is one, so it can be assigned to. */
	generic_target = 1;
	generic_other = 2;
	_Generic(1, int: generic_target, default: generic_other) = 9;
	C17_CHECK(generic_target == 9);
	C17_CHECK(generic_other == 2);

	/* 6.5.1.1p4: an lvalue selection also has an address, the address of the object its result expression designates. */
	address = &_Generic(1, int: generic_target, default: generic_other);
	C17_CHECK(address == &generic_target);

	/* 6.5.1.1p4: the selection is a function designator when its result expression is one, so it can be called. */
	call_result = _Generic(1, int: generic_twice, default: generic_thrice)(4);
	C17_CHECK(call_result == 8);
	call_result = _Generic(1.0, int: generic_twice, default: generic_thrice)(4);
	C17_CHECK(call_result == 12);

	/* 6.5.1.1p4: the selection is a void expression when its result expression is one. */
	_Generic(1, int: (void)0, default: (void)1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the position of the default association and a selection that holds only the default. */
static void
check_default(void)
{
	/* 6.5.1.1p3: the default association is chosen only when no named type matches. */
	C17_CHECK(_Generic(1, long: 1, default: 2) == 2);
	C17_CHECK(_Generic(1, int: 1, default: 2) == 1);

	/* 6.5.1.1p2: the default association may come first, in the middle or last. */
	C17_CHECK(_Generic(1.0f, default: 0, float: 5) == 5);
	C17_CHECK(_Generic(1.0f, int: 3, default: 0, float: 5) == 5);
	C17_CHECK(_Generic(1.0f, int: 3, float: 5, default: 0) == 5);
	C17_CHECK(_Generic(1.0f, int: 3, long: 4, default: 6) == 6);

	/* 6.5.1.1p2: a selection that holds only the default association selects it. */
	C17_CHECK(_Generic(1, default: 3) == 3);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks pointer, structure, enumeration and typedef types as controlling expressions. */
static void
check_derived_types(void)
{
	struct generic_left left_value;
	struct generic_right right_value;
	enum generic_color color_value;
	generic_int_alias alias_value;
	int *int_pointer;
	void *void_pointer;

	/* Gives the objects values; the selections below do not evaluate them. */
	left_value.member = 1;
	right_value.member = 2;
	color_value = GENERIC_GREEN;
	alias_value = 3;
	int_pointer = &alias_value;
	void_pointer = int_pointer;

	/* 6.2.7p1: two structure types with different tags are not compatible, so each selects its own association. */
	C17_CHECK(_Generic(left_value, struct generic_left: 1, struct generic_right: 2) == 1);
	C17_CHECK(_Generic(right_value, struct generic_left: 1, struct generic_right: 2) == 2);

	/* 6.4.4.3p2: an enumeration constant has the type int. */
	C17_CHECK(_Generic(GENERIC_RED, int: 1, default: 0) == 1);

	/* 6.7.2.2p4: an object of the enumerated type is compatible with the type it is declared as. */
	C17_CHECK(_Generic(color_value, enum generic_color: 1, default: 0) == 1);

	/* 6.7.8p3: a typedef name is a synonym, so the aliased type is the type of the expression. */
	C17_CHECK(_Generic(alias_value, int: 1, default: 0) == 1);
	C17_CHECK(_Generic((generic_int_alias)0, int: 1, default: 0) == 1);

	/* 6.7.6.1p2: pointers to different types are different types. */
	C17_CHECK(_Generic(int_pointer, int *: 1, void *: 2, default: 3) == 1);
	C17_CHECK(_Generic(void_pointer, int *: 1, void *: 2, default: 3) == 2);
	C17_CHECK(_Generic(&alias_value, int *: 1, default: 2) == 1);
	C17_CHECK(_Generic(&int_pointer, int **: 1, int *: 2, default: 3) == 1);

	/* 6.5.1.1p2: a type that matches no association and has a default takes the default. */
	C17_CHECK(TYPE_CODE(&left_value) == 99);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the type-generic macro of the standard's example. */
static void
check_type_generic_macro(void)
{
	/* 6.5.1.1p5: the macro picks the function of the type of its argument. */
	C17_CHECK(KIND_OF(1.0f) == 1);
	C17_CHECK(KIND_OF(1.0) == 2);
	C17_CHECK(KIND_OF(1.0L) == 3);

	/* 6.5.1.1p5: an integer argument matches none of the named types and takes the default. */
	C17_CHECK(KIND_OF(1) == 2);
	C17_CHECK(KIND_OF('a') == 2);

	/* Records that this group of checks ran. */
	groups_run++;
}
