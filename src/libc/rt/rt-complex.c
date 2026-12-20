/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's multiplication and division of complex numbers of the types float and double.
 *
 * The compiler calls these for the product and the quotient of two complex numbers.  A result is computed with the ordinary
 * formulas, and a result whose two parts are both NaN is repaired from the operands so that an infinity is not lost.  The
 * arithmetic is plain floating-point arithmetic, so this file is for a program, never for a kernel.
 *
 * Procedure referenced: ISO/IEC 9899:2018 Annex G.5.1 EXAMPLE 1 and 2 (the product and the quotient of complex numbers, and
 * the recovery of infinities).  Values referenced: the names and types of the routines of the GCC manual "The GCC low-level
 * runtime library", the section "Routines for complex arithmetic".
 */

#include <math.h>

/* The functions of this file as the compiler calls them. */
float _Complex __mulsc3(float a, float b, float c, float d);
float _Complex __divsc3(float a, float b, float c, float d);
double _Complex __muldc3(double a, double b, double c, double d);
double _Complex __divdc3(double a, double b, double c, double d);

/* Forward declarations. */
static float box_float(float value);
static float clear_nan_float(float value);
static float _Complex make_float(float real, float imaginary);
static double box_double(double value);
static double clear_nan_double(double value);
static double _Complex make_double(double real, double imaginary);

/*
 * Multiplies two float complex numbers, (a + bi) and (c + di).
 *
 * The product is formed with the ordinary formulas.  When both parts come out as a NaN, an infinity may have been lost, and the
 * parts are recomputed from the operands: an infinite operand is replaced by a unit of the same sign and the NaN parts of the
 * other operand become zeros, so the infinity comes back as the product.
 */
float _Complex
__mulsc3(
	float a,
	float b,
	float c,
	float d)
{
	float ac;
	float bd;
	float ad;
	float bc;
	float x;
	float y;
	float _Complex product;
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
			a = box_float(a);
			b = box_float(b);
			c = clear_nan_float(c);
			d = clear_nan_float(d);
			recalculate = 1;
		}

		/* The second factor is infinite: boxes the infinity and turns the NaN parts of the first factor into zeros. */
		if (isinf(c) || isinf(d)) {
			c = box_float(c);
			d = box_float(d);
			a = clear_nan_float(a);
			b = clear_nan_float(b);
			recalculate = 1;
		}

		/* No operand is infinite, but a partial product overflowed to infinity: the NaN parts of every operand become zeros. */
		if (recalculate == 0 &&
		    (isinf(ac) ||
		     isinf(bd) ||
		     isinf(ad) ||
		     isinf(bc))) {
			a = clear_nan_float(a);
			b = clear_nan_float(b);
			c = clear_nan_float(c);
			d = clear_nan_float(d);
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
	product = make_float(x, y);
	return product;
}

/*
 * Divides the float complex number (a + bi) by (c + di).
 *
 * The divisor is scaled by a power of two so that the sum of the squares of its parts neither overflows nor underflows, the
 * quotient is formed with the ordinary formulas and scaled back.  When both parts come out as a NaN, the cases of a division by
 * zero, of an infinite dividend over a finite divisor and of a finite dividend over an infinite divisor are recovered.
 */
float _Complex
__divsc3(
	float a,
	float b,
	float c,
	float d)
{
	float abs_c;
	float abs_d;
	float larger;
	float scale;
	float c_squared;
	float d_squared;
	float denominator;
	float ac;
	float bd;
	float bc;
	float ad;
	float numerator_real;
	float numerator_imaginary;
	float x;
	float y;
	float signed_infinity;
	float _Complex quotient;
	int exponent;

	/* Finds the binary exponent of the larger magnitude of the divisor's parts. */
	abs_c = fabsf(c);
	abs_d = fabsf(d);
	larger = fmaxf(abs_c, abs_d);
	scale = logbf(larger);

	/* Scales the divisor by a power of two when it has a finite exponent; a zero, an infinity or a NaN divisor is left alone. */
	exponent = 0;
	if (isfinite(scale)) {
		exponent = (int)scale;
		c = scalbnf(c, -exponent);
		d = scalbnf(d, -exponent);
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
	x = scalbnf(x, -exponent);
	y = scalbnf(y, -exponent);

	/* Recovers the quotient from a pair of NaN parts: the only cases are a division by zero, an infinite dividend and an infinite divisor. */
	if (isnan(x) && isnan(y)) {
		if (denominator == 0.0f &&
		    (!isnan(a) ||
		     !isnan(b))) {
			/* A dividend that is a number over a zero divisor is an infinity in the direction of the dividend. */
			signed_infinity = copysignf(INFINITY, c);
			x = signed_infinity * a;
			y = signed_infinity * b;
		} else if ((isinf(a) || isinf(b)) &&
			   isfinite(c) &&
			   isfinite(d)) {
			/* An infinite dividend over a finite divisor: boxes the infinity and divides again. */
			a = box_float(a);
			b = box_float(b);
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
			c = box_float(c);
			d = box_float(d);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = 0.0f * numerator_real;
			y = 0.0f * numerator_imaginary;
		}
	}

	/* Succeeded: the quotient, with a zero, an infinity or a recovered value where the formulas lost it. */
	quotient = make_float(x, y);
	return quotient;
}

/*
 * Multiplies two double complex numbers, (a + bi) and (c + di).
 *
 * The product is formed with the ordinary formulas.  When both parts come out as a NaN, an infinity may have been lost, and the
 * parts are recomputed from the operands: an infinite operand is replaced by a unit of the same sign and the NaN parts of the
 * other operand become zeros, so the infinity comes back as the product.
 */
double _Complex
__muldc3(
	double a,
	double b,
	double c,
	double d)
{
	double ac;
	double bd;
	double ad;
	double bc;
	double x;
	double y;
	double _Complex product;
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
			a = box_double(a);
			b = box_double(b);
			c = clear_nan_double(c);
			d = clear_nan_double(d);
			recalculate = 1;
		}

		/* The second factor is infinite: boxes the infinity and turns the NaN parts of the first factor into zeros. */
		if (isinf(c) || isinf(d)) {
			c = box_double(c);
			d = box_double(d);
			a = clear_nan_double(a);
			b = clear_nan_double(b);
			recalculate = 1;
		}

		/* No operand is infinite, but a partial product overflowed to infinity: the NaN parts of every operand become zeros. */
		if (recalculate == 0 &&
		    (isinf(ac) ||
		     isinf(bd) ||
		     isinf(ad) ||
		     isinf(bc))) {
			a = clear_nan_double(a);
			b = clear_nan_double(b);
			c = clear_nan_double(c);
			d = clear_nan_double(d);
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
	product = make_double(x, y);
	return product;
}

/*
 * Divides the double complex number (a + bi) by (c + di).
 *
 * The divisor is scaled by a power of two so that the sum of the squares of its parts neither overflows nor underflows, the
 * quotient is formed with the ordinary formulas and scaled back.  When both parts come out as a NaN, the cases of a division by
 * zero, of an infinite dividend over a finite divisor and of a finite dividend over an infinite divisor are recovered.
 */
double _Complex
__divdc3(
	double a,
	double b,
	double c,
	double d)
{
	double abs_c;
	double abs_d;
	double larger;
	double scale;
	double c_squared;
	double d_squared;
	double denominator;
	double ac;
	double bd;
	double bc;
	double ad;
	double numerator_real;
	double numerator_imaginary;
	double x;
	double y;
	double signed_infinity;
	double _Complex quotient;
	int exponent;

	/* Finds the binary exponent of the larger magnitude of the divisor's parts. */
	abs_c = fabs(c);
	abs_d = fabs(d);
	larger = fmax(abs_c, abs_d);
	scale = logb(larger);

	/* Scales the divisor by a power of two when it has a finite exponent; a zero, an infinity or a NaN divisor is left alone. */
	exponent = 0;
	if (isfinite(scale)) {
		exponent = (int)scale;
		c = scalbn(c, -exponent);
		d = scalbn(d, -exponent);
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
	x = scalbn(x, -exponent);
	y = scalbn(y, -exponent);

	/* Recovers the quotient from a pair of NaN parts: the only cases are a division by zero, an infinite dividend and an infinite divisor. */
	if (isnan(x) && isnan(y)) {
		if (denominator == 0.0 &&
		    (!isnan(a) ||
		     !isnan(b))) {
			/* A dividend that is a number over a zero divisor is an infinity in the direction of the dividend. */
			signed_infinity = copysign(INFINITY, c);
			x = signed_infinity * a;
			y = signed_infinity * b;
		} else if ((isinf(a) || isinf(b)) &&
			   isfinite(c) &&
			   isfinite(d)) {
			/* An infinite dividend over a finite divisor: boxes the infinity and divides again. */
			a = box_double(a);
			b = box_double(b);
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
			c = box_double(c);
			d = box_double(d);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = 0.0 * numerator_real;
			y = 0.0 * numerator_imaginary;
		}
	}

	/* Succeeded: the quotient, with a zero, an infinity or a recovered value where the formulas lost it. */
	quotient = make_double(x, y);
	return quotient;
}

/*
 * Reports a unit with the sign of the value when the value is infinite, and a zero with its sign otherwise.
 */
static float
box_float(
	float value)
{
	float magnitude;
	float boxed;

	/* Picks a unit for an infinity and a zero for anything else. */
	magnitude = 0.0f;
	if (isinf(value))
		magnitude = 1.0f;

	/* Gives the magnitude the sign of the value. */
	boxed = copysignf(magnitude, value);

	/* Reports the unit or the zero. */
	return boxed;
}

/*
 * Reports the value, or a zero with its sign when the value is a NaN.
 */
static float
clear_nan_float(
	float value)
{
	float cleared;

	/* Keeps a number as it is. */
	cleared = value;

	/* Replaces a NaN by a zero that has the NaN's sign. */
	if (isnan(value))
		cleared = copysignf(0.0f, value);

	/* Reports the number or the zero. */
	return cleared;
}

/*
 * Builds a complex number from its real and imaginary parts without any arithmetic, so an infinity or a NaN part survives.
 */
static float _Complex
make_float(
	float real,
	float imaginary)
{
	union {
		float _Complex number;
		float parts[2];
	} holder;

	/* Stores the parts in the order the language gives the representation of a complex number. */
	holder.parts[0] = real;
	holder.parts[1] = imaginary;

	/* Reports the complex number. */
	return holder.number;
}

/*
 * Reports a unit with the sign of the value when the value is infinite, and a zero with its sign otherwise.
 */
static double
box_double(
	double value)
{
	double magnitude;
	double boxed;

	/* Picks a unit for an infinity and a zero for anything else. */
	magnitude = 0.0;
	if (isinf(value))
		magnitude = 1.0;

	/* Gives the magnitude the sign of the value. */
	boxed = copysign(magnitude, value);

	/* Reports the unit or the zero. */
	return boxed;
}

/*
 * Reports the value, or a zero with its sign when the value is a NaN.
 */
static double
clear_nan_double(
	double value)
{
	double cleared;

	/* Keeps a number as it is. */
	cleared = value;

	/* Replaces a NaN by a zero that has the NaN's sign. */
	if (isnan(value))
		cleared = copysign(0.0, value);

	/* Reports the number or the zero. */
	return cleared;
}

/*
 * Builds a complex number from its real and imaginary parts without any arithmetic, so an infinity or a NaN part survives.
 */
static double _Complex
make_double(
	double real,
	double imaginary)
{
	union {
		double _Complex number;
		double parts[2];
	} holder;

	/* Stores the parts in the order the language gives the representation of a complex number. */
	holder.parts[0] = real;
	holder.parts[1] = imaginary;

	/* Reports the complex number. */
	return holder.number;
}
