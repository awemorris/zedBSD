/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's raising of an x87 extended precision number (long double on x86) to an integer power.
 *
 * The magnitude of the exponent is taken bit by bit from the lowest bit: the base is multiplied into the result when the
 * bit is set and then squared for the next bit.  A negative exponent gives the reciprocal of the power of its magnitude.
 * An exponent of zero gives 1, even for a NaN base.  The compiler must give the type the extended precision, not the
 * precision of double.
 *
 * Values referenced: the names and types of the routines of the GCC manual "The GCC low-level runtime library", the
 * section "Soft float library routines".
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

/* A compiler that implements the standard pragma must not fuse a multiplication with an operation after it; GCC does not know it. */
#if defined(__clang__) || !defined(__GNUC__)
#pragma STDC FP_CONTRACT OFF
#endif

/*
 * An ISO C translation unit holds at least one declaration, and on a target without the x87 type the rest of this file is
 * left out.
 */
typedef int rt_powi_xf_unit;

/* Using the double precision for long double on x86_64 is a mistake in the build flags. */
#if defined(__x86_64__) && defined(__LDBL_MANT_DIG__) && __LDBL_MANT_DIG__ != 64
#error "long double must have the x87 extended precision (64-bit significand)"
#endif

#if (defined(__x86_64__) || defined(__i386__)) && (!defined(__LDBL_MANT_DIG__) || __LDBL_MANT_DIG__ == 64)

/* The function of this file as the compiler calls it. */
long double __powixf2(long double a, int b);

/*
 * Raises a long double to an integer power.
 */
long double
__powixf2(
	long double a,
	int b)
{
	long double base;
	long double result;
	unsigned int count;
	int negative;

	/* Takes the magnitude of the exponent as an unsigned value, which is exact for the most negative exponent. */
	negative = 0;
	count = (unsigned int)b;
	if (b < 0) {
		negative = 1;
		count = 0u - count;
	}

	/* Starts the product at one and the repeated square at the base. */
	result = 1.0L;
	base = a;

	/* Multiplies in the square of the base for every set bit of the exponent, lowest bit first. */
	while (count != 0u) {
		if ((count & 1u) != 0u)
			result = result * base;

		count = count >> 1;

		/* The last square would never be used, and squaring it could only overflow without need. */
		if (count != 0u)
			base = base * base;
	}

	/* A negative exponent turns the power into its reciprocal. */
	if (negative != 0)
		result = 1.0L / result;

	/* Succeeded: the base raised to the power. */
	return result;
}

#endif
