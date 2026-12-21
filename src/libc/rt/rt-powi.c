/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's raising of a float or a double to an integer power.
 *
 * The compiler calls these for a power with an exponent it cannot expand in line.  The magnitude of the exponent is
 * taken bit by bit from the lowest bit: the base is multiplied into the result when the bit is set and then squared
 * for the next bit, so every step is one rounded multiplication.  A negative exponent gives the reciprocal of the power
 * of its magnitude.  An exponent of zero gives 1, even for a NaN base.  The magnitude of the most negative exponent is
 * formed as an unsigned value, so it needs no negation of a signed value.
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

/* The functions of this file as the compiler calls them. */
float __powisf2(float a, int b);
double __powidf2(double a, int b);

/*
 * Raises a float to an integer power.
 */
float
__powisf2(
	float a,
	int b)
{
	float base;
	float result;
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
	result = 1.0f;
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
		result = 1.0f / result;

	/* Succeeded: the base raised to the power. */
	return result;
}

/*
 * Raises a double to an integer power.
 */
double
__powidf2(
	double a,
	int b)
{
	double base;
	double result;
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
	result = 1.0;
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
		result = 1.0 / result;

	/* Succeeded: the base raised to the power. */
	return result;
}
