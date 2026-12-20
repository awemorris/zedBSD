/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: integer constants.
 *
 * Clauses: 6.1.3.2.
 *
 * The types follow the lists of the standard.  int has 32 bits; long has
 * 64 bits on the LP64 targets and 32 bits on the ILP32 targets (i386, ppc32,
 * m68k), so the checks that depend on the width of long are chosen by
 * ULONG_MAX.
 */

#include <limits.h>

#include "c90check.h"

/* Checks the values of decimal, octal and hexadecimal constants. */
static void check_values(void);

/* Checks the types of constants with no suffix. */
static void check_unsuffixed_types(void);

/* Checks the types and the values of constants with the suffixes u and l. */
static void check_suffixed_types(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_values();
	check_unsuffixed_types();
	check_suffixed_types();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-1-3-2-int-const");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the values of decimal, octal and hexadecimal constants. */
static void
check_values(void)
{
	/* 6.1.3.2: a decimal constant has its decimal value and a leading zero makes the constant octal. */
	C90_CHECK(10 == 10);
	C90_CHECK(010 == 8);
	C90_CHECK(0 == 0);
	C90_CHECK(0777 == 511);
	C90_CHECK(00 == 0);

	/* 6.1.3.2: a hexadecimal constant begins with 0x or 0X, and its letters are digits in either case. */
	C90_CHECK(0xff == 255);
	C90_CHECK(0XFF == 255);
	C90_CHECK(0xAbC == 2748);
	C90_CHECK(0x0 == 0);
	C90_CHECK(0x10 == 16);

	/* 6.1.3.2: the extreme values of int and long are written the three ways. */
	C90_CHECK(2147483647 == 0x7fffffff);
	C90_CHECK(2147483647 == 017777777777);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(9223372036854775807L == 0x7fffffffffffffffL);
	C90_CHECK(9223372036854775807L == LONG_MAX);
	C90_CHECK(0xffffffffffffffffUL == ULONG_MAX);
#else
	C90_CHECK(2147483647L == 0x7fffffffL);
	C90_CHECK(2147483647L == LONG_MAX);
	C90_CHECK(0xffffffffUL == ULONG_MAX);
#endif
	C90_CHECK(037777777777U == 0xffffffffU);
}

/* Checks the types of constants with no suffix. */
static void
check_unsuffixed_types(void)
{
	/* 6.1.3.2: a decimal constant with no suffix is the first of int and long that holds the value. */
	C90_CHECK(sizeof 0 == sizeof(int));
	C90_CHECK(sizeof 2147483647 == sizeof(int));
	C90_CHECK(sizeof 2147483648 == sizeof(long));
	C90_CHECK(sizeof 4294967295 == sizeof(long));
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(sizeof 9223372036854775807 == sizeof(long));

	/* 6.1.3.2: a decimal constant too big for int is long, which is signed, so its negation is negative. */
	C90_CHECK(2147483648 > 0);
	C90_CHECK(-2147483648 < 0);
	C90_CHECK(-4294967295 < 0);
	C90_CHECK(-1 < 2147483648);

	/* 6.1.3.2: a decimal constant too big for long is unsigned long, the last type of its list. */
	C90_CHECK(sizeof 9223372036854775808 == sizeof(unsigned long));
	C90_CHECK(9223372036854775808 > 0);
	C90_CHECK(-1 > 9223372036854775808);
#else
	/* 6.1.3.2: a decimal constant too big for int is too big for long of the same width, so it is unsigned long, the last type of its list, and its negation is not negative. */
	C90_CHECK(2147483648 > 0);
	C90_CHECK(-2147483648 > 0);
	C90_CHECK(-2147483648 == 2147483648UL);
	C90_CHECK(-4294967295 == 1UL);
	C90_CHECK(-1 > 2147483648);
#endif

	/* 6.1.3.2: an octal or hexadecimal constant is the first of int, unsigned int, long and unsigned long that holds it. */
	C90_CHECK(sizeof 0x7fffffff == sizeof(int));
	C90_CHECK(sizeof 0x80000000 == sizeof(unsigned int));
	C90_CHECK(sizeof 0xffffffff == sizeof(unsigned int));
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(sizeof 0x100000000 == sizeof(long));
	C90_CHECK(sizeof 0x7fffffffffffffff == sizeof(long));
	C90_CHECK(sizeof 0xffffffffffffffff == sizeof(unsigned long));
#endif
	C90_CHECK(sizeof 017777777777 == sizeof(int));
	C90_CHECK(sizeof 020000000000 == sizeof(unsigned int));
	C90_CHECK(sizeof 037777777777 == sizeof(unsigned int));
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(sizeof 040000000000 == sizeof(long));
#endif

	/* 6.1.3.2: a hexadecimal constant that needs unsigned int is unsigned, so it compares as a large value. */
	C90_CHECK(0x80000000 > 0);
	C90_CHECK(-0x7fffffff < 0);
	C90_CHECK(-1 > 0x80000000);
	C90_CHECK(-0x80000000 > 0);

#if ULONG_MAX > 0xffffffffUL
	/* 6.1.3.2: a hexadecimal constant that fits long is signed, so the same comparison goes the other way. */
	C90_CHECK(-1 < 0x100000000);
	C90_CHECK(0x7fffffffffffffff > 0);
	C90_CHECK(-1L < 0x7fffffffffffffff);

	/* 6.1.3.2: a hexadecimal constant that needs unsigned long is unsigned. */
	C90_CHECK(0x8000000000000000 > 0);
	C90_CHECK(-1L > 0x8000000000000000);
	C90_CHECK(0x8000000000000000 == 9223372036854775807UL + 1UL);
#endif
}

/* Checks the types and the values of constants with the suffixes u and l. */
static void
check_suffixed_types(void)
{
	/* 6.1.3.2: the suffix u gives unsigned int, or unsigned long when the value does not fit. */
	C90_CHECK(sizeof 1u == sizeof(unsigned int));
	C90_CHECK(sizeof 1U == sizeof(unsigned int));
	C90_CHECK(sizeof 2147483648u == sizeof(unsigned int));
	C90_CHECK(sizeof 4294967295u == sizeof(unsigned int));
	C90_CHECK(sizeof 0xffffffffu == sizeof(unsigned int));
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(sizeof 4294967296u == sizeof(unsigned long));
	C90_CHECK(sizeof 0x100000000u == sizeof(unsigned long));
#endif

	/* 6.1.3.2: the suffix l gives long, or unsigned long when the value does not fit. */
	C90_CHECK(sizeof 1l == sizeof(long));
	C90_CHECK(sizeof 1L == sizeof(long));
	C90_CHECK(sizeof 2147483648l == sizeof(long));
	C90_CHECK(sizeof 0x7fffffffl == sizeof(long));
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(sizeof 0xffffffffffffffffl == sizeof(unsigned long));
#else
	/* 6.1.3.2: a constant with the suffix l that does not fit long is unsigned long, so minus one converts to it. */
	C90_CHECK(sizeof 0xffffffffl == sizeof(unsigned long));
	C90_CHECK(-1L == 0xffffffffl);
	C90_CHECK(-1L > 2147483648l);
#endif

	/* 6.1.3.2: the suffixes u and l together, in either order and case, give unsigned long. */
	C90_CHECK(sizeof 1ul == sizeof(unsigned long));
	C90_CHECK(sizeof 1UL == sizeof(unsigned long));
	C90_CHECK(sizeof 1lu == sizeof(unsigned long));
	C90_CHECK(sizeof 1LU == sizeof(unsigned long));
	C90_CHECK(sizeof 1Ul == sizeof(unsigned long));
	C90_CHECK(sizeof 1uL == sizeof(unsigned long));

	/* 6.1.3.2: an unsigned constant takes part in arithmetic as unsigned, so minus one is large; a long wider than unsigned int holds it, so -1L stays negative there (6.2.1.5). */
	C90_CHECK(-1 > 1u);
	C90_CHECK(-1 > 1ul);
	C90_CHECK(0u - 1u == 4294967295u);
#if ULONG_MAX > 0xffffffffUL
	C90_CHECK(-1L < 1u);
	C90_CHECK(0ul - 1ul == 18446744073709551615ul);
#else
	C90_CHECK(-1L > 1u);
	C90_CHECK(0ul - 1ul == 4294967295ul);
#endif

	/* 6.1.3.2: a value of the suffixed constants is the value written. */
	C90_CHECK(10u == 10);
	C90_CHECK(10l == 10);
	C90_CHECK(0x10ul == 16);
	C90_CHECK(010L == 8);
}
