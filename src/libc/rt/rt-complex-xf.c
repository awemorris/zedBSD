/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's multiplication and division of complex numbers of the x87 extended precision type (long double on x86).
 *
 * The result is computed with the ordinary formulas, and a result whose two parts are both NaN is repaired from the operands so
 * that an infinity is not lost.  The compiler must give the type the extended precision, not the precision of double.
 *
 * Procedure referenced: ISO/IEC 9899:2018 Annex G.5.1 EXAMPLE 1 and 2 (the product and the quotient of complex numbers, and
 * the recovery of infinities).  Values referenced: the names and types of the routines of the GCC manual "The GCC low-level
 * runtime library", the section "Routines for complex arithmetic".
 */

#include <math.h>

/* Using the double precision for long double on x86_64 is a mistake in the build flags. */
#if defined(__x86_64__) && defined(__LDBL_MANT_DIG__) && __LDBL_MANT_DIG__ != 64
#error "long double must have the x87 extended precision (64-bit significand)"
#endif

#if (defined(__x86_64__) || defined(__i386__)) && (!defined(__LDBL_MANT_DIG__) || __LDBL_MANT_DIG__ == 64)

/* The functions of this file as the compiler calls them. */
long double _Complex __mulxc3(long double a, long double b, long double c, long double d);
long double _Complex __divxc3(long double a, long double b, long double c, long double d);

/* Forward declarations. */
static long double box_long_double(long double value);
static long double clear_nan_long_double(long double value);
static long double _Complex make_long_double(long double real, long double imaginary);

/*
 * Multiplies two long double complex numbers, (a + bi) and (c + di).
 *
 * The product is formed with the ordinary formulas.  When both parts come out as a NaN, an infinity may have been lost, and the
 * parts are recomputed from the operands: an infinite operand is replaced by a unit of the same sign and the NaN parts of the
 * other operand become zeros, so the infinity comes back as the product.
 */
long double _Complex
__mulxc3(
	long double a,
	long double b,
	long double c,
	long double d)
{
	long double ac;
	long double bd;
	long double ad;
	long double bc;
	long double x;
	long double y;
	long double _Complex product;
	int recalculate;

	/* Forms the four partial products, each rounded on its own. */
	ac = a * c;
	bd = b * d;
	ad = a * d;
	bc = b * c;

	/* Combines them into the real and the imaginary part. */
	x = ac - bd;
	y = ad + bc;

	/* Recovers an infinity from a product whose two parts are both NaN. */
	if (isnan(x) && isnan(y)) {
		recalculate = 0;

		/* The first factor is infinite: boxes the infinity and turns the NaN parts of the second factor into zeros. */
		if (isinf(a) || isinf(b)) {
			a = box_long_double(a);
			b = box_long_double(b);
			c = clear_nan_long_double(c);
			d = clear_nan_long_double(d);
			recalculate = 1;
		}

		/* The second factor is infinite: boxes the infinity and turns the NaN parts of the first factor into zeros. */
		if (isinf(c) || isinf(d)) {
			c = box_long_double(c);
			d = box_long_double(d);
			a = clear_nan_long_double(a);
			b = clear_nan_long_double(b);
			recalculate = 1;
		}

		/* No operand is infinite, but a partial product overflowed to infinity: the NaN parts of every operand become zeros. */
		if (recalculate == 0 &&
		    (isinf(ac) ||
		     isinf(bd) ||
		     isinf(ad) ||
		     isinf(bc))) {
			a = clear_nan_long_double(a);
			b = clear_nan_long_double(b);
			c = clear_nan_long_double(c);
			d = clear_nan_long_double(d);
			recalculate = 1;
		}

		/* Computes the product again from the repaired operands and scales it by infinity. */
		if (recalculate != 0) {
			ac = a * c;
			bd = b * d;
			ad = a * d;
			bc = b * c;
			x = ac - bd;
			y = ad + bc;
			x = INFINITY * x;
			y = INFINITY * y;
		}
	}

	/* Succeeded: the product, with a recovered infinity where one was lost. */
	product = make_long_double(x, y);
	return product;
}

/*
 * Divides the long double complex number (a + bi) by (c + di).
 *
 * The divisor is scaled by a power of two so that the sum of the squares of its parts neither overflows nor underflows, the
 * quotient is formed with the ordinary formulas and scaled back.  When both parts come out as a NaN, the cases of a division by
 * zero, of an infinite dividend over a finite divisor and of a finite dividend over an infinite divisor are recovered.
 */
long double _Complex
__divxc3(
	long double a,
	long double b,
	long double c,
	long double d)
{
	long double abs_c;
	long double abs_d;
	long double larger;
	long double scale;
	long double c_squared;
	long double d_squared;
	long double denominator;
	long double ac;
	long double bd;
	long double bc;
	long double ad;
	long double numerator_real;
	long double numerator_imaginary;
	long double x;
	long double y;
	long double signed_infinity;
	long double _Complex quotient;
	int exponent;

	/* Finds the binary exponent of the larger magnitude of the divisor's parts. */
	abs_c = fabsl(c);
	abs_d = fabsl(d);
	larger = fmaxl(abs_c, abs_d);
	scale = logbl(larger);

	/* Scales the divisor by a power of two when it has a finite exponent; a zero, an infinity or a NaN divisor is left alone. */
	exponent = 0;
	if (isfinite(scale)) {
		exponent = (int)scale;
		c = scalbnl(c, -exponent);
		d = scalbnl(d, -exponent);
	}

	/* Forms the squared magnitude of the scaled divisor. */
	c_squared = c * c;
	d_squared = d * d;
	denominator = c_squared + d_squared;

	/* Forms the numerator of the quotient: the dividend times the conjugate of the divisor. */
	ac = a * c;
	bd = b * d;
	bc = b * c;
	ad = a * d;
	numerator_real = ac + bd;
	numerator_imaginary = bc - ad;

	/* Divides and undoes the scaling of the divisor. */
	x = numerator_real / denominator;
	y = numerator_imaginary / denominator;
	x = scalbnl(x, -exponent);
	y = scalbnl(y, -exponent);

	/* Recovers the quotient from a pair of NaN parts: the only cases are a division by zero, an infinite dividend and an infinite divisor. */
	if (isnan(x) && isnan(y)) {
		if (denominator == 0.0L &&
		    (!isnan(a) ||
		     !isnan(b))) {
			/* A dividend that is a number over a zero divisor is an infinity in the direction of the dividend. */
			signed_infinity = copysignl(INFINITY, c);
			x = signed_infinity * a;
			y = signed_infinity * b;
		} else if ((isinf(a) || isinf(b)) &&
			   isfinite(c) &&
			   isfinite(d)) {
			/* An infinite dividend over a finite divisor: boxes the infinity and divides again. */
			a = box_long_double(a);
			b = box_long_double(b);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = INFINITY * numerator_real;
			y = INFINITY * numerator_imaginary;
		} else if (scale == INFINITY &&
			   isfinite(a) &&
			   isfinite(b)) {
			/* A finite dividend over an infinite divisor: boxes the infinity and the quotient is a zero. */
			c = box_long_double(c);
			d = box_long_double(d);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = 0.0L * numerator_real;
			y = 0.0L * numerator_imaginary;
		}
	}

	/* Succeeded: the quotient, with a zero, an infinity or a recovered value where the formulas lost it. */
	quotient = make_long_double(x, y);
	return quotient;
}

/*
 * Reports a unit with the sign of the value when the value is infinite, and a zero with its sign otherwise.
 */
static long double
box_long_double(
	long double value)
{
	long double magnitude;
	long double boxed;

	/* Picks a unit for an infinity and a zero for anything else. */
	magnitude = 0.0L;
	if (isinf(value))
		magnitude = 1.0L;

	/* Gives the magnitude the sign of the value. */
	boxed = copysignl(magnitude, value);

	/* Reports the unit or the zero. */
	return boxed;
}

/*
 * Reports the value, or a zero with its sign when the value is a NaN.
 */
static long double
clear_nan_long_double(
	long double value)
{
	long double cleared;

	/* Keeps a number as it is. */
	cleared = value;

	/* Replaces a NaN by a zero that has the NaN's sign. */
	if (isnan(value))
		cleared = copysignl(0.0L, value);

	/* Reports the number or the zero. */
	return cleared;
}

/*
 * Builds a complex number from its real and imaginary parts without any arithmetic, so an infinity or a NaN part survives.
 */
static long double _Complex
make_long_double(
	long double real,
	long double imaginary)
{
	union {
		long double _Complex number;
		long double parts[2];
	} holder;

	/* Stores the parts in the order the language gives the representation of a complex number. */
	holder.parts[0] = real;
	holder.parts[1] = imaginary;

	/* Reports the complex number. */
	return holder.number;
}

#endif
