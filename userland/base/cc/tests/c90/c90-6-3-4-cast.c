/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: cast expressions.
 *
 * Clauses: 6.3.4.
 *
 * Converting a pointer to an integer and back is implementation-defined; on
 * every target a pointer fits in unsigned long and the round trip gives the
 * same pointer.  A value that does not fit a signed integer type
 * is wrapped to the bits of the width.
 */

#include <limits.h>

#include "c90check.h"

/* An enumerated type for the casts of integers to it. */
enum level {
	LEVEL_LOW = 1,
	LEVEL_HIGH = 5
};

/* A name for an integer type, used as the type of a cast. */
typedef unsigned short half_word;

/* Checks the casts between integer types of different widths. */
static void check_integer_casts(void);

/* Checks the casts between floating and integer types and between floating types. */
static void check_floating_casts(void);

/* Checks the casts of pointers, to integers and to other pointer types. */
static void check_pointer_casts(void);

/* Checks the properties of the cast expression itself: precedence, void and qualified types. */
static void check_cast_expression(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_integer_casts();
	check_floating_casts();
	check_pointer_casts();
	check_cast_expression();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-3-4-cast");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the casts between integer types of different widths. */
static void
check_integer_casts(void)
{
	int wide;
	unsigned int unsigned_wide;
	long very_wide;

	/* Gives the variables values that do not fit the narrower types. */
	wide = 300;
	unsigned_wide = 3000000000U;
#if ULONG_MAX > 0xffffffffUL
	very_wide = 0x100000005L;
#else
	very_wide = 0x10005L;
#endif

	/* 6.3.4: a cast to an unsigned type reduces the value modulo one more than the maximum. */
	C90_CHECK((unsigned char)wide == 44);
	C90_CHECK((unsigned char)-1 == 255);
	C90_CHECK((unsigned short)70000L == 4464);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((unsigned int)very_wide == 5U);
#else
	C90_CHECK((unsigned short)very_wide == 5U);
#endif
	C90_CHECK((half_word)65537L == 1);

	/* 6.3.4: a cast to a signed type of a value that does not fit gives the wrapped value of this implementation. */
	C90_CHECK((signed char)wide == 44);
	C90_CHECK((signed char)200 == -56);
	C90_CHECK((short)70000L == 4464);
	C90_CHECK((short)40000 == -25536);
	C90_CHECK((int)unsigned_wide == -1294967296);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((int)very_wide == 5);
#else
	C90_CHECK((short)very_wide == 5);
#endif

	/* 6.3.4: a cast to a wider type keeps the value, sign-extended or zero-extended by the type of the operand. */
	C90_CHECK((long)wide == 300L);
	C90_CHECK((long)-1 == -1L);
	C90_CHECK((unsigned long)(unsigned char)255 == 255UL);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK((long)unsigned_wide == 3000000000L);
	C90_CHECK((unsigned long)(signed char)-1 == 18446744073709551615UL);
#else
	C90_CHECK((long)unsigned_wide == -1294967296L);
	C90_CHECK((unsigned long)(signed char)-1 == 4294967295UL);
#endif

	/* 6.3.4: a cast to the type the operand already has changes nothing, and a cast to an enumerated type takes the integer. */
	C90_CHECK((int)wide == 300);
	C90_CHECK((enum level)5 == LEVEL_HIGH);
	C90_CHECK((enum level)wide - 299 == LEVEL_LOW);
	C90_CHECK((int)LEVEL_HIGH == 5);

	/* 6.3.4: a cast of a character constant to char keeps the value. */
	C90_CHECK((char)'a' == 'a');
	C90_CHECK((int)(char)'z' == 'z');
}

/* Checks the casts between floating and integer types and between floating types. */
static void
check_floating_casts(void)
{
	double real;
	float single;
	int integer;
	double tenth;

	/* Gives the variables values with a fraction. */
	tenth = 0.1;
	real = 2.75;
	single = -2.75F;
	integer = 7;

	/* 6.3.4: a cast of a floating value to an integer type truncates toward zero. */
	C90_CHECK((int)real == 2);
	C90_CHECK((int)single == -2);
	C90_CHECK((long)(real * 100) == 275L);
	C90_CHECK((unsigned char)real == 2);

	/* 6.3.4: a cast of an integer to a floating type converts the value, exactly when it fits. */
	C90_CHECK((double)integer == 7.0);
	C90_CHECK((float)integer == 7.0F);
	C90_CHECK((long double)integer == 7.0L);

	/* 6.3.4: a cast of a floating value to a floating type of another size changes the type, not the value if it fits. */
	C90_CHECK((float)real == 2.75F);
	C90_CHECK((double)single == -2.75);
	C90_CHECK((double)(float)tenth != tenth);
	C90_CHECK((float)tenth == 0.1F);

	/* 6.3.4: a cast to a type decides the type of the operation that uses it, so the division is done in floating point. */
	C90_CHECK((double)1 / 2 == 0.5);
	C90_CHECK((double)(1 / 2) == 0.0);
	C90_CHECK((int)(real * 4) / 3 == 3);
}

/* Checks the casts of pointers, to integers and to other pointer types. */
static void
check_pointer_casts(void)
{
	int object;
	int *pointer;
	char *bytes;
	void *anything;
	unsigned long as_integer;
	long as_signed;
	int array[4];

	/* Gives the pointers targets. */
	object = 99;
	pointer = &object;
	array[0] = 1;
	array[1] = 2;
	array[2] = 3;
	array[3] = 4;

	/* 6.3.4: a pointer cast to an integer type wide enough and cast back is the same pointer. */
	as_integer = (unsigned long)pointer;
	as_signed = (long)pointer;
	C90_CHECK((int *)as_integer == pointer);
	C90_CHECK((int *)as_signed == pointer);
	C90_CHECK(*(int *)as_integer == 99);
	C90_CHECK(as_integer == (unsigned long)as_signed);
	C90_CHECK(as_integer != 0);

	/* 6.3.4: a pointer of another type cast back to the original type keeps the address. */
	bytes = (char *)pointer;
	anything = (void *)pointer;
	C90_CHECK((int *)bytes == pointer);
	C90_CHECK((int *)anything == pointer);
	C90_CHECK((char *)anything == bytes);
	C90_CHECK(*(int *)(char *)pointer == 99);

	/* 6.3.4: a pointer cast to an integer is the address, so the addresses of neighbors differ by the element size. */
	C90_CHECK((unsigned long)&array[1] - (unsigned long)&array[0] == sizeof(int));
	C90_CHECK((unsigned long)(array + 3) - (unsigned long)array == 3 * sizeof(int));

	/* 6.3.4: an integer constant zero cast to a pointer is the null pointer, and an integer cast to a pointer is nonnull. */
	C90_CHECK((int *)0 == 0);
	C90_CHECK((char *)0 == (void *)0);
	C90_CHECK((unsigned long)(void *)0 == 0);
}

/* Checks the properties of the cast expression itself: precedence, void and qualified types. */
static void
check_cast_expression(void)
{
	int object;
	int negative;
	const int constant_object = 12;
	int result;

	/* Gives the variables values for the expressions below. */
	object = 5;
	negative = -3;
	result = 0;

	/* 6.3.4: a cast to void discards the value, and the operand is still evaluated for its effects. */
	(void)(object = 6);
	C90_CHECK(object == 6);
	(void)object++;
	C90_CHECK(object == 7);

	/* 6.3.4: the cast has a higher precedence than the binary operators and a lower one than the postfix operators. */
	C90_CHECK((long)negative * 2 == -6L);
	C90_CHECK((unsigned char)negative + 1 == 254);
	C90_CHECK((int)-1.5 == -1);
	C90_CHECK((char)object++ == 7);
	C90_CHECK(object == 8);
	C90_CHECK((int)sizeof(int) == 4);

	/* 6.3.4: casts can be applied one after the other, each acting on the result of the last. */
	C90_CHECK((int)(short)(char)300 == 44);
	C90_CHECK((int)(unsigned char)(signed char)-1 == 255);
	C90_CHECK((long)(unsigned int)(int)-1 == 4294967295L);

	/* 6.3.4: the type of the cast expression is the named type, whatever the operand. */
	C90_CHECK(sizeof((char)1000) == 1);
	C90_CHECK(sizeof((long)1) == sizeof(long));
	C90_CHECK(sizeof((double)object) == 8);
	C90_CHECK(sizeof((void *)0) == sizeof(void *));

	/* 6.3.4: a qualified type in a cast does not change the value. */
	result = (int)constant_object;
	C90_CHECK(result == 12);
	result = (const int)object;
	C90_CHECK(result == 8);
	result = (volatile int)object;
	C90_CHECK(result == 8);
}
