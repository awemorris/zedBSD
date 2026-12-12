/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the integral promotions.
 *
 * Clauses: 6.2.1.1.
 */

#include "c90check.h"

/* A structure of bit-fields whose types promote when they are used in an expression. */
struct fields {
	unsigned int narrow : 3;
	signed int signed_narrow : 4;
	unsigned int wide : 32;
};

/* Reports the argument as it arrives, to show that a narrow argument of a prototype is converted. */
static int widen(int value);

/* Checks that the narrow integer types become int in an expression. */
static void check_narrow_types(void);

/* Checks that the operators apply the promotions to their operands. */
static void check_operators(void);

/* Checks the bit-fields, which promote like the types they are declared with. */
static void check_bit_fields(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_narrow_types();
	check_operators();
	check_bit_fields();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-2-1-1-promotion");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports the argument as it arrives, to show that a narrow argument of a prototype is converted. */
static int
widen(
	int value)
{
	/* Reports the converted value. */
	return value;
}

/* Checks that the narrow integer types become int in an expression. */
static void
check_narrow_types(void)
{
	char plain;
	signed char as_signed;
	unsigned char as_unsigned;
	short as_short;
	unsigned short as_unsigned_short;

	/* Gives each variable the largest or most telling value of its type. */
	plain = 'A';
	as_signed = -5;
	as_unsigned = 255;
	as_short = -7;
	as_unsigned_short = 65535;

	/* 6.2.1.1: a char, a short and their unsigned forms are used as int, because int holds all their values. */
	C90_CHECK(sizeof(+plain) == sizeof(int));
	C90_CHECK(sizeof(+as_signed) == sizeof(int));
	C90_CHECK(sizeof(+as_unsigned) == sizeof(int));
	C90_CHECK(sizeof(+as_short) == sizeof(int));
	C90_CHECK(sizeof(+as_unsigned_short) == sizeof(int));

	/* 6.2.1.1: the operand of sizeof is not promoted, so the object keeps its own size. */
	C90_CHECK(sizeof plain == 1);
	C90_CHECK(sizeof as_unsigned_short == 2);

	/* 6.2.1.1: the promotion keeps the value, so unsigned values stay large and do not wrap. */
	C90_CHECK(as_unsigned + 1 == 256);
	C90_CHECK(as_unsigned_short + 1 == 65536);
	C90_CHECK(as_unsigned + as_unsigned == 510);
	C90_CHECK(as_unsigned_short + as_unsigned_short == 131070);

	/* 6.2.1.1: the promotion keeps negative values negative. */
	C90_CHECK(as_signed + 0 == -5);
	C90_CHECK(as_short * 3 == -21);
	C90_CHECK(as_signed < 0);

	/* 6.2.1.1: an argument of a function with a prototype is converted to the parameter type. */
	C90_CHECK(widen(as_unsigned) == 255);
	C90_CHECK(widen(as_signed) == -5);
	C90_CHECK(widen(as_unsigned_short) == 65535);
}

/* Checks that the operators apply the promotions to their operands. */
static void
check_operators(void)
{
	unsigned char as_unsigned;
	unsigned short as_unsigned_short;
	signed char as_signed;

	/* Gives the variables values at the ends of their ranges. */
	as_unsigned = 0;
	as_unsigned_short = 1;
	as_signed = 100;

	/* 6.2.1.1: the unary operators promote the operand, so the complement of zero is the int minus one. */
	C90_CHECK(~as_unsigned == -1);
	C90_CHECK(sizeof(~as_unsigned) == sizeof(int));
	C90_CHECK(-as_unsigned_short == -1);
	C90_CHECK(sizeof(-as_unsigned_short) == sizeof(int));
	C90_CHECK(sizeof(!as_unsigned) == sizeof(int));

	/* 6.2.1.1: the result of a shift has the promoted type of the left operand, so no bit is lost at the top of the narrow type. */
	as_unsigned = 0xff;
	C90_CHECK((as_unsigned << 8) == 0xff00);
	C90_CHECK(sizeof(as_unsigned << 1) == sizeof(int));
	C90_CHECK(sizeof(as_unsigned_short >> 1) == sizeof(int));

	/* 6.2.1.1: the binary operators on narrow operands are computed in int, so the sum may exceed the narrow range. */
	C90_CHECK(as_signed * 2 == 200);
	C90_CHECK(as_signed + as_signed == 200);
	C90_CHECK(sizeof(as_signed + as_signed) == sizeof(int));

	/* 6.2.1.1: the result stored back in the narrow type is converted and wraps. */
	as_signed = (signed char)(as_signed + as_signed);
	C90_CHECK(as_signed == -56);
	as_unsigned = (unsigned char)(as_unsigned + 2);
	C90_CHECK(as_unsigned == 1);

	/* 6.2.1.1: a comparison of promoted operands compares the values. */
	as_unsigned = 200;
	as_signed = -1;
	C90_CHECK(as_unsigned > as_signed);
}

/* Checks the bit-fields, which promote like the types they are declared with. */
static void
check_bit_fields(void)
{
	struct fields fields;

	/* Gives the bit-fields values at the top of their ranges. */
	fields.narrow = 7;
	fields.signed_narrow = -3;
	fields.wide = 4000000000U;

	/* 6.2.1.1: a bit-field that int can hold in full is used as int, so arithmetic is on int. */
	C90_CHECK(sizeof(+fields.narrow) == sizeof(int));
	C90_CHECK(sizeof(+fields.signed_narrow) == sizeof(int));

	/* 6.2.1.1: the value of the promoted bit-field is preserved, and the complement is that of an int. */
	C90_CHECK(fields.narrow + 1 == 8);
	C90_CHECK(~(fields.narrow) < 0);
	C90_CHECK(fields.signed_narrow * 2 == -6);

	/* 6.2.1.1: a bit-field as wide as unsigned int does not fit int, so it is used as unsigned int. */
	C90_CHECK(sizeof(+fields.wide) == sizeof(unsigned int));
	C90_CHECK(fields.wide + 1U == 4000000001U);
	C90_CHECK(fields.wide > 0);
}
