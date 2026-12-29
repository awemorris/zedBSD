/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hyperbolic and trigonometric functions of a double complex value:
 * ccosh, csinh, ctanh, ccos, csin and ctan (C17 7.3.5 and 7.3.6).
 *
 * The functions follow the special values of C17 Annex G.6.2.4 to G.6.2.6 but
 * the library does not define __STDC_IEC_559_COMPLEX__.  The accuracy of the
 * finite results is that of the real functions they call (cosh, sinh, tanh,
 * cos, sin, tan, exp and sqrt), a few units in the last place.  The
 * floating-point exception flags are those that the natural computation
 * raises.
 *
 * ccos, csin and ctan are defined by the hyperbolic functions (G.6):
 * ccos(z) = ccosh(iz), csin(z) = -i csinh(iz) and ctan(z) = -i ctanh(iz), so
 * their special values come from those of the hyperbolic functions.
 *
 * A complex value is always made with CMPLX, never with x + y * I, because the
 * second form turns an infinite or NaN part into a NaN in both parts and
 * loses the sign of a zero.  Neither the multiplication nor the division of
 * the compiler is used for complex operands.
 */

#include <complex.h>
#include <math.h>

#include "src/libc/math/math-internal.h"

/*
 * The compiler may fuse a product and a sum into one instruction, which would
 * change the rounding the formulas below were chosen for.
 */
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

/*
 * The real part above which cosh and sinh overflow the range of double (a
 * little below the logarithm of the largest double, 709.78).
 */
#define LIBC_COMPLEX_EXP_LIMIT 709.0

/*
 * The real part above which tanh is 1 in double (tanh(22) rounds to 1) and
 * above which the imaginary part of ctanh is 4 sin(y) cos(y) exp(-2 |x|)
 * with enough accuracy (exp(-44) is about 2^-63.5).
 */
#define LIBC_COMPLEX_TANH_LIMIT 22.0

static LIBM_NOINLINE double complex libm_ccosh_core(double complex z);
static LIBM_NOINLINE double complex libm_csinh_core(double complex z);
static LIBM_NOINLINE double complex libm_ctanh_core(double complex z);

/*
 * Returns the hyperbolic cosine of a complex value.
 *
 * C17 G.6.2.4.  The rules run from the most special to the general case.
 */
double complex
ccosh(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_ccosh_core, z);
}

/*
 * Returns the hyperbolic sine of a complex value.
 *
 * C17 G.6.2.5.  The rules run from the most special to the general case.
 */
double complex
csinh(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_csinh_core, z);
}

/*
 * Returns the hyperbolic tangent of a complex value.
 *
 * C17 G.6.2.6 and C23 (N2310) G.6.2.6.  The rules run from the most special
 * to the general case.
 */
double complex
ctanh(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_ctanh_core, z);
}

/*
 * Returns the cosine of a complex value.
 *
 * C17 G.6: ccos(z) = ccosh(iz), so the special values are those of ccosh.
 */
double complex
ccos(
	double complex z)
{
	double complex result;
	double complex rotated;
	double x;
	double y;

	/* Splits z into its parts. */
	x = __real__ z;
	y = __imag__ z;

	/* Multiplies z by i: i(x + iy) = -y + ix. */
	rotated = CMPLX(-y, x);

	/* Takes the hyperbolic cosine of the rotated value. */
	result = ccosh(rotated);

	/* Succeeded: the cosine of z. */
	return result;
}

/*
 * Returns the sine of a complex value.
 *
 * C17 G.6: csin(z) = -i csinh(iz), so the special values come from csinh.
 */
double complex
csin(
	double complex z)
{
	double complex result;
	double complex rotated;
	double complex hyperbolic;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Splits z into its parts. */
	x = __real__ z;
	y = __imag__ z;

	/* Multiplies z by i: i(x + iy) = -y + ix. */
	rotated = CMPLX(-y, x);

	/* Takes the hyperbolic sine of the rotated value. */
	hyperbolic = csinh(rotated);

	/* Multiplies the result by -i: -i(a + ib) = b - ia. */
	real_part = __imag__ hyperbolic;
	imaginary_part = -(__real__ hyperbolic);
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the sine of z. */
	return result;
}

/*
 * Returns the tangent of a complex value.
 *
 * C17 G.6: ctan(z) = -i ctanh(iz), so the special values come from ctanh.
 */
double complex
ctan(
	double complex z)
{
	double complex result;
	double complex rotated;
	double complex hyperbolic;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Splits z into its parts. */
	x = __real__ z;
	y = __imag__ z;

	/* Multiplies z by i: i(x + iy) = -y + ix. */
	rotated = CMPLX(-y, x);

	/* Takes the hyperbolic tangent of the rotated value. */
	hyperbolic = ctanh(rotated);

	/* Multiplies the result by -i: -i(a + ib) = b - ia. */
	real_part = __imag__ hyperbolic;
	imaginary_part = -(__real__ hyperbolic);
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the tangent of z. */
	return result;
}

/*
 * Computes ccosh(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_ccosh_core(
	double complex z)
{
	double complex result;
	double x;
	double y;
	double real_part;
	double imaginary_part;
	double nothing;
	double root;
	double half;
	double magnitude;
	int x_nan;
	int x_infinite;
	int y_finite;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	magnitude = fabs(x);
	x_nan = isnan(x);
	x_infinite = isinf(x);
	y_finite = isfinite(y);

	/*
	 * G.6.2.4: ccosh(x +- i0) = cosh(x) +- i0 for every x, so the imaginary
	 * zero takes the sign of x times the sign of y (ccosh is even and
	 * ccosh(conj(z)) = conj(ccosh(z))).
	 */
	if (y == 0.0) {
		real_part = cosh(x);
		imaginary_part = copysign(0.0, x) * y;
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/*
	 * G.6.2.4: ccosh(+0 + i infinity) and ccosh(+0 + iNaN) are NaN +- i0;
	 * the sign of the imaginary zero is not specified.  The subtraction
	 * raises invalid for an infinite y.
	 */
	if (x == 0.0) {
		/* A y that is not finite gives NaN + i0. */
		if (!y_finite) {
			nothing = y - y;
			result = CMPLX(nothing, 0.0);
			return result;
		}
	}

	/*
	 * G.6.2.4: ccosh(x + i infinity) and ccosh(x + iNaN) for a finite
	 * nonzero x are NaN + iNaN.  The subtraction raises invalid for an
	 * infinite y.
	 */
	if (!x_nan) {
		/* A finite x that is not zero and a y that is not finite. */
		if (!x_infinite) {
			if (!y_finite) {
				nothing = y - y;
				result = CMPLX(nothing, nothing);
				return result;
			}
		}
	}

	/*
	 * G.6.2.4: ccosh(+infinity + iy) is +infinity cis(y) for a finite
	 * nonzero y, and ccosh(-infinity + iy) is its conjugate-signed form
	 * (the real part is the same and the imaginary part changes sign).
	 * For an infinite or NaN y it is +infinity + iNaN, or +-infinity +
	 * iNaN when y is infinite (the sign of the real part is not
	 * specified).
	 */
	if (x_infinite) {
		/* A finite y gives an infinite part with the sign of cos(y) and sin(y). */
		if (y_finite) {
			real_part = magnitude * cos(y);
			imaginary_part = x * sin(y);
			result = CMPLX(real_part, imaginary_part);
			return result;
		}

		/* Any other y gives +infinity + iNaN. */
		nothing = y - y;
		real_part = magnitude;
		result = CMPLX(real_part, nothing);
		return result;
	}

	/* G.6.2.4: ccosh(NaN + iy) is NaN + iNaN for every nonzero y. */
	if (x_nan) {
		result = CMPLX(x, x);
		return result;
	}

	/*
	 * Past the limit cosh and sinh overflow although cos(y) and sin(y) may
	 * bring the result back into range, so cosh(x) is written as
	 * exp(|x| / 2) / 2 times exp(|x| / 2) and the product with the cosine
	 * or the sine is taken between the two factors.
	 */
	if (magnitude > LIBC_COMPLEX_EXP_LIMIT) {
		root = exp(magnitude * 0.5);
		half = 0.5 * root;
		real_part = (half * cos(y)) * root;
		imaginary_part = (copysign(half, x) * sin(y)) * root;
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/* A finite value: cosh(x + iy) = cosh(x) cos(y) + i sinh(x) sin(y). */
	real_part = cosh(x) * cos(y);
	imaginary_part = sinh(x) * sin(y);
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the hyperbolic cosine of z. */
	return result;
}

/*
 * Computes csinh(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_csinh_core(
	double complex z)
{
	double complex result;
	double x;
	double y;
	double real_part;
	double imaginary_part;
	double nothing;
	double root;
	double half;
	double magnitude;
	int x_nan;
	int x_infinite;
	int y_finite;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	magnitude = fabs(x);
	x_nan = isnan(x);
	x_infinite = isinf(x);
	y_finite = isfinite(y);

	/*
	 * G.6.2.5: csinh(x +- i0) = sinh(x) +- i0 for every x (csinh is odd
	 * and csinh(conj(z)) = conj(csinh(z))), so the imaginary zero is y.
	 */
	if (y == 0.0) {
		real_part = sinh(x);
		result = CMPLX(real_part, y);
		return result;
	}

	/*
	 * G.6.2.5: csinh(+0 + i infinity) and csinh(+0 + iNaN) are +-0 + iNaN;
	 * the sign of the real zero is not specified.  The subtraction raises
	 * invalid for an infinite y.
	 */
	if (x == 0.0) {
		/* A y that is not finite gives a zero with the sign of x. */
		if (!y_finite) {
			nothing = y - y;
			result = CMPLX(x, nothing);
			return result;
		}
	}

	/*
	 * G.6.2.5: csinh(x + i infinity) and csinh(x + iNaN) for a finite
	 * nonzero x are NaN + iNaN.  The subtraction raises invalid for an
	 * infinite y.
	 */
	if (!x_nan) {
		/* A finite x that is not zero and a y that is not finite. */
		if (!x_infinite) {
			if (!y_finite) {
				nothing = y - y;
				result = CMPLX(nothing, nothing);
				return result;
			}
		}
	}

	/*
	 * G.6.2.5: csinh(+infinity + iy) is +infinity cis(y) for a finite
	 * nonzero y, and csinh is odd, so for -infinity the real part is x
	 * times cos(y) and the imaginary part is +infinity times sin(y).  For
	 * an infinite or NaN y it is +-infinity + iNaN.
	 */
	if (x_infinite) {
		/* A finite y gives an infinite part with the sign of cos(y) and sin(y). */
		if (y_finite) {
			real_part = x * cos(y);
			imaginary_part = INFINITY * sin(y);
			result = CMPLX(real_part, imaginary_part);
			return result;
		}

		/* Any other y gives +-infinity + iNaN. */
		nothing = y - y;
		result = CMPLX(x, nothing);
		return result;
	}

	/* G.6.2.5: csinh(NaN + iy) is NaN + iNaN for every nonzero y. */
	if (x_nan) {
		result = CMPLX(x, x);
		return result;
	}

	/*
	 * Past the limit cosh and sinh overflow although cos(y) and sin(y) may
	 * bring the result back into range; the same split into two factors as
	 * in ccosh keeps the product in range.
	 */
	if (magnitude > LIBC_COMPLEX_EXP_LIMIT) {
		root = exp(magnitude * 0.5);
		half = 0.5 * root;
		real_part = (copysign(half, x) * cos(y)) * root;
		imaginary_part = (half * sin(y)) * root;
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/* A finite value: sinh(x + iy) = sinh(x) cos(y) + i cosh(x) sin(y). */
	real_part = sinh(x) * cos(y);
	imaginary_part = cosh(x) * sin(y);
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the hyperbolic sine of z. */
	return result;
}

/*
 * Computes ctanh(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_ctanh_core(
	double complex z)
{
	double complex result;
	double x;
	double y;
	double real_part;
	double imaginary_part;
	double nothing;
	double tangent;
	double secant_square;
	double sine_h;
	double root;
	double denominator;
	double magnitude;
	int x_nan;
	int x_infinite;
	int y_finite;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	magnitude = fabs(x);
	x_nan = isnan(x);
	x_infinite = isinf(x);
	y_finite = isfinite(y);

	/*
	 * G.6.2.6: ctanh(NaN + i0) is NaN + i0, and ctanh(NaN + iy) is
	 * NaN + iNaN for every nonzero y, a NaN and an infinity included.
	 */
	if (x_nan) {
		/* A zero y keeps its sign. */
		if (y == 0.0) {
			result = CMPLX(x, y);
			return result;
		}

		/* Any other y gives NaN + iNaN. */
		result = CMPLX(x, x);
		return result;
	}

	/*
	 * G.6.2.6: ctanh(+infinity + iy) is 1 + i0 sin(2y) for a finite y, so
	 * the zero has the sign of sin(2y) = 2 sin(y) cos(y), and ctanh is odd,
	 * so the real part has the sign of x.  For an infinite or NaN y it is
	 * 1 +- i0 (the sign of the zero is not specified; the sign of y is
	 * used).
	 */
	if (x_infinite) {
		/* A finite y gives a zero with the sign of sin(2y). */
		if (y_finite) {
			real_part = copysign(1.0, x);
			imaginary_part = 0.0 * (sin(y) * cos(y));
			result = CMPLX(real_part, imaginary_part);
			return result;
		}

		/* Any other y gives 1 +- i0. */
		real_part = copysign(1.0, x);
		imaginary_part = copysign(0.0, y);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/*
	 * A finite x and a y that is not finite.  N2310 G.6.2.6: ctanh(0 + i
	 * infinity) and ctanh(0 + iNaN) are 0 + iNaN, and ctanh(x + i infinity)
	 * and ctanh(x + iNaN) for a finite nonzero x are NaN + iNaN.  The
	 * subtraction raises invalid for an infinite y.
	 */
	if (!y_finite) {
		nothing = y - y;

		/* A zero x keeps its sign. */
		if (x == 0.0) {
			result = CMPLX(x, nothing);
			return result;
		}

		/* Any other x gives NaN + iNaN. */
		result = CMPLX(nothing, nothing);
		return result;
	}

	/* G.6.2.6: ctanh(x +- i0) = tanh(x) +- i0 for every finite x. */
	if (y == 0.0) {
		real_part = tanh(x);
		result = CMPLX(real_part, y);
		return result;
	}

	/*
	 * Past the limit tanh(x) is +-1 in double and the imaginary part is
	 * 4 sin(y) cos(y) exp(-2 |x|), which may fall to zero but keeps the
	 * sign of sin(2y).
	 */
	if (magnitude > LIBC_COMPLEX_TANH_LIMIT) {
		real_part = copysign(1.0, x);
		imaginary_part = (4.0 * sin(y) * cos(y)) * exp(-2.0 * magnitude);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/*
	 * A finite value, with the formula of Kahan that does not lose
	 * accuracy near the poles at y = pi / 2:
	 * with t = tan(y), b = 1 + t^2, s = sinh(x), r = sqrt(1 + s^2) = cosh(x)
	 * and d = 1 + b s^2, tanh(x + iy) = (b r s + i t) / d.
	 */
	tangent = tan(y);
	secant_square = 1.0 + tangent * tangent;
	sine_h = sinh(x);
	root = sqrt(1.0 + sine_h * sine_h);
	denominator = 1.0 + secant_square * sine_h * sine_h;
	real_part = (secant_square * root * sine_h) / denominator;
	imaginary_part = tangent / denominator;
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the hyperbolic tangent of z. */
	return result;
}
