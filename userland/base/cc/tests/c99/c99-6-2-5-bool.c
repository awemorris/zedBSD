/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: _Bool and <stdbool.h>.
 *
 * Clauses: 6.2.5, 6.3.1.2, 7.16.
 */

#include <stdbool.h>

#include "c99check.h"

/*
 * A structure with a one-bit field of type _Bool.
 *
 * It shows that the conversion to _Bool happens before the value is
 * stored, so the field never sees a value other than 0 and 1.
 */
struct flags {
	_Bool single : 1;
	_Bool plain;
};

/* Holds a _Bool object with static storage duration, initialized by a non-boolean constant. */
static _Bool static_truthy = 3.5;

/* Holds a _Bool object with static storage duration that has no initializer. */
static _Bool static_zero;

/* Holds an array of _Bool objects, initialized with values other than 0 and 1. */
static _Bool static_array[3] = { 2, 0, -1 };

/* Checks the conversion of the arithmetic values to _Bool. */
static void check_arithmetic_conversion(void);

/* Checks the conversion of the pointer values to _Bool. */
static void check_pointer_conversion(void);

/* Checks the operators applied to _Bool objects, which is promoted to int. */
static void check_operators(void);

/* Checks the places where a value is converted by the declared type: assignment, parameters, return, fields. */
static void check_declared_conversions(void);

/* Checks the macros of <stdbool.h>. */
static void check_stdbool(void);

/* Returns the _Bool parameter after the conversion of the argument as an int. */
static int through_parameter(_Bool value);

/* Returns an int as a _Bool. */
static _Bool through_return(int value);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_arithmetic_conversion();
	check_pointer_conversion();
	check_operators();
	check_declared_conversions();
	check_stdbool();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-2-5-bool");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the conversion of the arithmetic values to _Bool. */
static void
check_arithmetic_conversion(void)
{
	double half;
	double negative_zero;
	float float_zero;
	long long wide;

	/* Gives the operands values that the compiler cannot fold. */
	half = 0.5;
	negative_zero = -0.0;
	float_zero = 0.0f;
	wide = 4294967296LL;

	/* 6.3.1.2: the result is 0 if the value compares equal to 0, and 1 otherwise. */
	C99_CHECK((_Bool)0 == 0);
	C99_CHECK((_Bool)1 == 1);
	C99_CHECK((_Bool)2 == 1);
	C99_CHECK((_Bool)-1 == 1);
	C99_CHECK((_Bool)'a' == 1);

	/* 6.3.1.2: a nonzero value is not reduced modulo the width, so a value with only high bits set is still 1. */
	C99_CHECK((_Bool)256 == 1);
	C99_CHECK((_Bool)wide == 1);
	C99_CHECK((_Bool)4294967296LL == 1);
	C99_CHECK((_Bool)0x80000000u == 1);

	/* 6.3.1.2: a floating value that is not zero gives 1, even when it is smaller than 1. */
	C99_CHECK((_Bool)0.5 == 1);
	C99_CHECK((_Bool)half == 1);
	C99_CHECK((_Bool)1e-300 == 1);
	C99_CHECK((_Bool)-0.25 == 1);

	/* 6.3.1.2: zero in any floating format, and negative zero, compares equal to 0, so it gives 0. */
	C99_CHECK((_Bool)0.0 == 0);
	C99_CHECK((_Bool)negative_zero == 0);
	C99_CHECK((_Bool)float_zero == 0);
	C99_CHECK((_Bool)0.0L == 0);

	/* 6.3.1.2 and 6.3.1.1: the conversion to _Bool differs from a conversion to a small integer type. */
	C99_CHECK((_Bool)256 != (unsigned char)256);

	/* 6.2.5: the type is large enough to hold 0 and 1, and it is an unsigned integer type. */
	C99_CHECK(sizeof(_Bool) >= 1);
}

/* Checks the conversion of the pointer values to _Bool. */
static void
check_pointer_conversion(void)
{
	int object;
	int *null_pointer;
	int *object_pointer;
	const char *text;

	/* Gives the operands values that the compiler cannot fold. */
	null_pointer = 0;
	object_pointer = &object;
	text = "";

	/* 6.3.1.2: a null pointer compares equal to 0, so it converts to 0. */
	C99_CHECK((_Bool)null_pointer == 0);
	C99_CHECK((_Bool)(void *)0 == 0);

	/* 6.3.1.2: a pointer to an object converts to 1. */
	C99_CHECK((_Bool)object_pointer == 1);
	C99_CHECK((_Bool)&object == 1);
	C99_CHECK((_Bool)text == 1);
	C99_CHECK((_Bool)"abc" == 1);
}

/* Checks the operators applied to _Bool objects, which is promoted to int. */
static void
check_operators(void)
{
	_Bool flag;

	/* 6.3.1.1: a _Bool takes part in an expression as an int, so the sum of two true values is 2. */
	flag = 1;
	C99_CHECK(flag + flag == 2);
	C99_CHECK(-flag == -1);
	C99_CHECK(~flag == -2);
	C99_CHECK(flag - 2 < 0);

	/* 6.5.8, 6.5.9 and 6.5.13: the relational, equality and logical operators give an int. */
	C99_CHECK(sizeof(1 == 1) == sizeof(int));
	C99_CHECK(sizeof(flag && flag) == sizeof(int));
	C99_CHECK(sizeof(!flag) == sizeof(int));

	/* 6.5.2.4: the increment of a _Bool is the addition of 1 converted back, so it stays 1 once it is 1. */
	flag = 0;
	flag++;
	C99_CHECK(flag == 1);
	flag++;
	C99_CHECK(flag == 1);
	++flag;
	C99_CHECK(flag == 1);

	/* 6.5.2.4: the decrement of 1 gives 0, and the decrement of 0 gives -1, which converts to 1. */
	flag = 1;
	flag--;
	C99_CHECK(flag == 0);
	flag--;
	C99_CHECK(flag == 1);

	/* 6.5.16.2: a compound assignment converts the result back to _Bool. */
	flag = 0;
	flag += 5;
	C99_CHECK(flag == 1);
	flag = 1;
	flag |= 2;
	C99_CHECK(flag == 1);
	flag = 1;
	flag &= 2;
	C99_CHECK(flag == 0);
	flag = 1;
	flag *= 7;
	C99_CHECK(flag == 1);

	/* 6.5.15: a _Bool is a valid condition, and the conditional operator tests it as a scalar. */
	flag = 1;
	C99_CHECK((flag ? 10 : 20) == 10);
	flag = 0;
	C99_CHECK((flag ? 10 : 20) == 20);

	/* 6.3.1.2: the logical negation of a _Bool is 1 for 0 and 0 for 1. */
	C99_CHECK((!flag) == 1);
	C99_CHECK((!!(_Bool)5) == 1);
}

/* Checks the places where a value is converted by the declared type: assignment, parameters, return, fields. */
static void
check_declared_conversions(void)
{
	_Bool assigned;
	_Bool initialized = 7;
	_Bool float_initialized = 0.25;
	struct flags fields;

	/* 6.5.16.1: an assignment converts the value to _Bool, so 5 gives 1 and 0.5 gives 1. */
	assigned = 5;
	C99_CHECK(assigned == 1);
	assigned = 0.5;
	C99_CHECK(assigned == 1);
	assigned = 0;
	C99_CHECK(assigned == 0);
	assigned = 256;
	C99_CHECK(assigned == 1);

	/* 6.7.8: an initializer converts the value as an assignment does. */
	C99_CHECK(initialized == 1);
	C99_CHECK(float_initialized == 1);
	C99_CHECK(static_truthy == 1);
	C99_CHECK(static_zero == 0);
	C99_CHECK(static_array[0] == 1);
	C99_CHECK(static_array[1] == 0);
	C99_CHECK(static_array[2] == 1);

	/* 6.5.2.2: an argument is converted to the type of the parameter, so the parameter is 0 or 1. */
	C99_CHECK(through_parameter(5) == 1);
	C99_CHECK(through_parameter(256) == 1);
	C99_CHECK(through_parameter(0) == 0);
	C99_CHECK(through_parameter(0.5) == 1);

	/* 6.8.6.4: the operand of return is converted to the return type. */
	C99_CHECK(through_return(5) == 1);
	C99_CHECK(through_return(256) == 1);
	C99_CHECK(through_return(0) == 0);

	/* 6.7.2.1: a bit-field of type _Bool is one bit wide and holds 0 and 1 after the conversion. */
	fields.single = 2;
	fields.plain = 2;
	C99_CHECK(fields.single == 1);
	C99_CHECK(fields.plain == 1);
	fields.single = 0;
	C99_CHECK(fields.single == 0);
	fields.single = 256;
	C99_CHECK(fields.single == 1);
}

/* Checks the macros of <stdbool.h>. */
static void
check_stdbool(void)
{
	bool value;

	/* 7.16: the macro bool expands to _Bool. */
	C99_CHECK(sizeof(bool) == sizeof(_Bool));
	value = 9;
	C99_CHECK(value == 1);

	/* 7.16: the macros true and false expand to the integer constants 1 and 0. */
	C99_CHECK(true == 1);
	C99_CHECK(false == 0);
	C99_CHECK(sizeof(true) == sizeof(int));
	value = false;
	C99_CHECK(value == false);
	value = true;
	C99_CHECK(value == true);

	/* 7.16: the macros are usable in a conditional inclusion, where they are the integer constants. */
#if true != 1 || false != 0
	C99_CHECK(0);
#else
	C99_CHECK(1);
#endif

	/* 7.16: the macro __bool_true_false_are_defined is 1. */
#ifdef __bool_true_false_are_defined
	C99_CHECK(__bool_true_false_are_defined == 1);
#else
	C99_CHECK(0);
#endif
}

/* Returns the _Bool parameter after the conversion of the argument as an int. */
static int
through_parameter(
	_Bool value)
{
	/* Hands over the parameter widened to int. */
	return value;
}

/* Returns an int as a _Bool. */
static _Bool
through_return(
	int value)
{
	/* The conversion to _Bool happens at the return. */
	return value;
}
