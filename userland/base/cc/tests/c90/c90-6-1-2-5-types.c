/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: types and compatible types.
 *
 * Clauses: 6.1.2.5, 6.1.2.6.
 */

#include <limits.h>

#include "c90check.h"

/* The same type spelled in different ways: each pair is declared twice, which only compatible types may do. */
extern short short_a;
extern short int short_a;
extern int short short_a;
extern signed short short_a;
extern short signed int short_a;
extern unsigned unsigned_a;
extern unsigned int unsigned_a;
extern int unsigned unsigned_a;
extern long long_a;
extern long int long_a;
extern signed long long_a;
extern int long signed long_a;
extern unsigned long ulong_a;
extern long unsigned int ulong_a;
extern int unsigned long ulong_a;
extern signed int int_a;
extern signed int_a;
extern int int_a;
extern signed char schar_a;
extern char signed schar_a;

/* The objects the declarations above name, defined once. */
short short_a = 1;
unsigned unsigned_a = 2;
long long_a = 3;
unsigned long ulong_a = 4;
int int_a = 5;
signed char schar_a = 6;

/* An array declared first without a size and then with one, which are compatible and make one type. */
extern int composite_table[];
extern int composite_table[4];
int composite_table[4] = { 1, 2, 3, 4 };

/* A function declared twice with prototypes that spell the same type in different ways. */
static int old_style(int value);
static int old_style(signed int);

/* An enumeration type, which is compatible with an integer type chosen by the implementation. */
enum bounded {
	BOUNDED_LOW = -1,
	BOUNDED_HIGH = 100
};

/* Checks the sizes of the types. */
static void check_sizes(void);

/* Checks the arithmetic of the unsigned types, which is modulo a power of two. */
static void check_unsigned_arithmetic(void);

/* Checks the type specifier spellings and the plain, signed and unsigned character types. */
static void check_character_types(void);

/* Checks compatible types and composite types. */
static void check_compatible_types(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_sizes();
	check_unsigned_arithmetic();
	check_character_types();
	check_compatible_types();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-2-5-types");

	/* Ends with the status of the checks. */
	return status;
}

/* A function declared twice with prototypes that spell the same type in different ways. */
static int
old_style(
	int value)
{
	/* Reports the argument plus one. */
	return value + 1;
}

/* Checks the sizes of the types. */
static void
check_sizes(void)
{
	/* 6.1.2.5: the character types occupy one byte each. */
	C90_CHECK(sizeof(char) == 1);
	C90_CHECK(sizeof(signed char) == 1);
	C90_CHECK(sizeof(unsigned char) == 1);

	/* 6.1.2.5: the integer types are ordered by size without shrinking. */
	C90_CHECK(sizeof(short) <= sizeof(int));
	C90_CHECK(sizeof(int) <= sizeof(long));

	/* 6.1.2.5: a signed integer type and its unsigned type occupy the same storage. */
	C90_CHECK(sizeof(short) == sizeof(unsigned short));
	C90_CHECK(sizeof(int) == sizeof(unsigned int));
	C90_CHECK(sizeof(long) == sizeof(unsigned long));

	/* 6.1.2.5: the floating types are ordered by size without shrinking. */
	C90_CHECK(sizeof(float) <= sizeof(double));
	C90_CHECK(sizeof(double) <= sizeof(long double));

	/* 6.1.2.5: the sizes of the implementation: long and pointers are 64 bits on the LP64 targets and 32 bits on the ILP32 targets. */
	C90_CHECK(sizeof(short) == 2);
	C90_CHECK(sizeof(int) == 4);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(sizeof(long) == 8);
	C90_CHECK(sizeof(void *) == 8);
#else
	C90_CHECK(sizeof(long) == 4);
	C90_CHECK(sizeof(void *) == 4);
#endif
	C90_CHECK(sizeof(float) == 4);
	C90_CHECK(sizeof(double) == 8);

	/* 6.1.2.5: long double is binary64, as wide as double, on some targets, and the x87 or binary128 format in 16 bytes on the others. */
#if defined(__x86_64__) || defined(__aarch64__) || defined(__riscv)
	C90_CHECK(sizeof(long double) == 16);
#else
	C90_CHECK(sizeof(long double) == 8);
#endif

	/* 6.1.2.5: the range of the nonnegative values of a signed type fits the unsigned type of the same size. */
	C90_CHECK((unsigned int)INT_MAX <= UINT_MAX);
	C90_CHECK((unsigned long)LONG_MAX <= ULONG_MAX);
	C90_CHECK((unsigned int)INT_MAX == (unsigned int)INT_MAX + 0u);

	/* 6.1.2.5: an enumerated type is compatible with an integer type, which this implementation makes int. */
	C90_CHECK(sizeof(enum bounded) == sizeof(int));
	C90_CHECK(BOUNDED_HIGH == 100);
	C90_CHECK(BOUNDED_LOW == -1);
}

/* Checks the arithmetic of the unsigned types, which is modulo a power of two. */
static void
check_unsigned_arithmetic(void)
{
	unsigned char byte;
	unsigned short half;
	unsigned int word;
	unsigned long wide;

	/* Starts each variable at the top of its range. */
	byte = 255;
	half = 65535;
	word = UINT_MAX;
	wide = ULONG_MAX;

	/* 6.1.2.5: an unsigned type wraps around modulo two to the power of its width, one past the top is zero. */
	byte++;
	half++;
	word++;
	wide++;
	C90_CHECK(byte == 0);
	C90_CHECK(half == 0);
	C90_CHECK(word == 0);
	C90_CHECK(wide == 0);

	/* 6.1.2.5: below zero wraps to the top of the range. */
	byte--;
	word--;
	wide--;
	C90_CHECK(byte == 255);
	C90_CHECK(word == UINT_MAX);
	C90_CHECK(wide == ULONG_MAX);

	/* 6.1.2.5: the product of two large unsigned values is the product modulo two to the power of the width. */
	word = UINT_MAX;
	wide = ULONG_MAX;
	C90_CHECK(word * word == 1u);
	C90_CHECK(wide * wide == 1ul);
	C90_CHECK(wide * 2ul == ULONG_MAX - 1ul);
	C90_CHECK(0u - 1u == UINT_MAX);
	C90_CHECK(0ul - 1ul == ULONG_MAX);

	/* 6.1.2.5: a value that does not fit an unsigned type is reduced modulo one more than its maximum. */
	byte = (unsigned char)300;
	half = (unsigned short)70000L;
	C90_CHECK(byte == 44);
	C90_CHECK(half == 4464);
}

/* Checks the type specifier spellings and the plain, signed and unsigned character types. */
static void
check_character_types(void)
{
	char plain;
	signed char as_signed;
	unsigned char as_unsigned;
	int plain_value;

	/* Stores the same value that does not fit signed char in the three types. */
	as_signed = -1;
	as_unsigned = (unsigned char)-1;
	plain = (char)200;
	plain_value = plain;

	/* 6.1.2.5: the declarations above spell each type in several ways and compile, so those are one type. */
	C90_CHECK(sizeof short_a == sizeof(short));
	C90_CHECK(sizeof unsigned_a == sizeof(unsigned int));
	C90_CHECK(sizeof long_a == sizeof(long));
	C90_CHECK(sizeof ulong_a == sizeof(unsigned long));
	C90_CHECK(sizeof int_a == sizeof(int));
	C90_CHECK(sizeof schar_a == sizeof(signed char));
	C90_CHECK(short_a + unsigned_a + long_a + ulong_a + int_a + schar_a == 21);

	/* 6.1.2.5: signed char holds negative values and unsigned char holds the same bit pattern as a large value. */
	C90_CHECK(as_signed < 0);
	C90_CHECK(as_unsigned == UCHAR_MAX);
	C90_CHECK(as_unsigned > 0);

	/* 6.1.2.5: plain char acts as signed char or as unsigned char, so one of these two holds. */
	C90_CHECK(plain_value == -56 || plain_value == 200);
	C90_CHECK((CHAR_MIN < 0) == (plain_value < 0));
}

/* Checks compatible types and composite types. */
static void
check_compatible_types(void)
{
	int result;

	/* Calls the function that was declared twice with equivalent prototypes. */
	result = old_style(4);

	/* 6.1.2.6: two array types are compatible when the element types are, and the composite type has the size. */
	C90_CHECK(sizeof composite_table == 4 * sizeof(int));
	C90_CHECK(composite_table[3] == 4);

	/* 6.1.2.6: two prototypes that differ in the names and the spelling of the parameter types are compatible. */
	C90_CHECK(result == 5);
}
