/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's raising of an IEEE 754 binary128 number (long double on arm64 and riscv64) to an integer power.
 *
 * The magnitude of the exponent is taken bit by bit from the lowest bit: the base is multiplied into the result when the
 * bit is set and then squared for the next bit.  A negative exponent gives the reciprocal of the power of its magnitude.
 * An exponent of zero gives 1, even for a NaN base.
 *
 * Values referenced: the names and types of the routines of the GCC manual "The GCC low-level runtime library", the
 * section "Soft float library routines".
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include "rt.h"

/* A compiler that implements the standard pragma must not fuse a multiplication with an operation after it; GCC does not know it. */
#if defined(__clang__) || !defined(__GNUC__)
#pragma STDC FP_CONTRACT OFF
#endif

/*
 * An ISO C translation unit holds at least one declaration, and on a target without the binary128 type the rest of this file
 * is left out.
 */
typedef int rt_powi_tf_unit;

#if RT_HAS_TF

/* The function of this file as the compiler calls it. */
rt_tf __powitf2(rt_tf a, int b);

/*
 * Raises a binary128 number to an integer power.
 */
rt_tf
__powitf2(
	rt_tf a,
	int b)
{
	rt_tf base;
	rt_tf result;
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
	result = 1;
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
		result = 1 / result;

	/* Succeeded: the base raised to the power. */
	return result;
}

#endif
