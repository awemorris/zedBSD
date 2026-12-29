/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The complex functions of double precision: creal, cimag, conj, cproj, cabs,
 * carg, cexp, clog, cpow and csqrt (C17 7.3.7 to 7.3.9).
 *
 * The functions follow the special values of Annex G (G.6) but the library
 * does not define __STDC_IEC_559_COMPLEX__.  The accuracy of the finite
 * results is that of the real functions they call (exp, log, log1p, cos, sin,
 * hypot, atan2 and sqrt), a few units in the last place.  The floating-point
 * exception flags are those that the natural computation raises.
 *
 * A complex value is always made with CMPLX, never with x + y * I, because the
 * second form turns an infinite or NaN part into a NaN in both parts and
 * loses the sign of a zero.  Neither the multiplication nor the division of
 * the compiler is used for complex operands (they call a runtime helper that
 * the library does not rely on); cpow multiplies in real arithmetic.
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
 * The magnitude above which the parts of a complex value are scaled down
 * before they are squared or added (2^1020).
 */
#define LIBC_COMPLEX_LARGE 1.1235582092889474e307

/*
 * The magnitude below which the parts of a complex value are scaled up
 * before the square root is taken (2^-1020).
 */
#define LIBC_COMPLEX_SMALL 8.9002954340288055e-308

/* The factor that lifts a tiny value into the normal range exactly (2^108). */
#define LIBC_COMPLEX_LIFT 324518553658426726783156020576256.0

/* The factor that undoes the square root of the lift exactly (2^-54). */
#define LIBC_COMPLEX_LOWER 5.5511151231257827e-17

/*
 * The real part above which exp overflows the range of double (a little
 * below the logarithm of the largest double, 709.78).
 */
#define LIBC_COMPLEX_EXP_LIMIT 709.0

static LIBM_NOINLINE double complex libm_cexp_core(double complex z);
static LIBM_NOINLINE double complex libm_clog_core(double complex z);
static LIBM_NOINLINE double complex libm_csqrt_core(double complex z);
static LIBM_NOINLINE double complex libm_cpow_core(double complex x, double complex y);

/*
 * Returns the real part of a complex value.
 */
double
creal(
	double complex z)
{
	double part;

	/* Takes the real part of z. */
	part = __real__ z;

	/* Succeeded: the real part of z. */
	return part;
}

/*
 * Returns the imaginary part of a complex value.
 */
double
cimag(
	double complex z)
{
	double part;

	/* Takes the imaginary part of z. */
	part = __imag__ z;

	/* Succeeded: the imaginary part of z. */
	return part;
}

/*
 * Returns the complex conjugate of a value.
 */
double complex
conj(
	double complex z)
{
	double complex result;
	double x;
	double y;

	/* Splits z into its parts. */
	x = __real__ z;
	y = __imag__ z;

	/* Negates the imaginary part, which also flips the sign bit of a NaN. */
	result = CMPLX(x, -y);

	/* Succeeded: the conjugate of z. */
	return result;
}

/*
 * Returns the absolute value of a complex value.
 *
 * hypot already follows G.6: an infinite part gives +infinity even when the
 * other part is a NaN, and a NaN with a finite part gives a NaN.
 */
double
cabs(
	double complex z)
{
	double x;
	double y;
	double magnitude;

	/* Splits z into its parts. */
	x = __real__ z;
	y = __imag__ z;

	/* Takes the distance from the origin without an intermediate overflow. */
	magnitude = hypot(x, y);

	/* Succeeded: the absolute value of z. */
	return magnitude;
}

/*
 * Returns the argument (phase angle) of a complex value, in (-pi, pi].
 *
 * atan2 already follows the signed zeros and the infinities of G.6.
 */
double
carg(
	double complex z)
{
	double x;
	double y;
	double angle;

	/* Splits z into its parts. */
	x = __real__ z;
	y = __imag__ z;

	/* Takes the angle of the point (x, y) from the positive real axis. */
	angle = atan2(y, x);

	/* Succeeded: the argument of z. */
	return angle;
}

/*
 * Returns the projection of a value onto the Riemann sphere.
 *
 * C17 7.3.9.5: a value with an infinite part becomes the one infinity of the
 * sphere, +infinity with a zero imaginary part that keeps the sign of the
 * imaginary part; every other value is unchanged.
 */
double complex
cproj(
	double complex z)
{
	double complex result;
	double x;
	double y;
	double sign_zero;
	int x_infinite;
	int y_infinite;

	/* Splits z into its parts and finds out whether either one is infinite. */
	x = __real__ z;
	y = __imag__ z;
	x_infinite = isinf(x);
	y_infinite = isinf(y);

	/*
	 * An infinite part, beside a NaN part as well, makes the whole value
	 * the infinity of the sphere.
	 */
	if (x_infinite || y_infinite) {
		sign_zero = copysign(0.0, y);
		result = CMPLX(INFINITY, sign_zero);
		return result;
	}

	/* Succeeded: a value with no infinite part is its own projection. */
	return z;
}

/*
 * Returns e raised to a complex power.
 *
 * C17 G.6.3.1.  The rules run from the most special to the general case.
 */
double complex
cexp(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_cexp_core, z);
}

/*
 * Returns the natural logarithm of a complex value.
 *
 * C17 G.6.3.2.  The imaginary part is the argument.  The real part is
 * log(|z|), found without an intermediate overflow or underflow, and
 * without cancellation when |z| is close to 1.
 */
double complex
clog(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_clog_core, z);
}

/*
 * Returns the principal square root of a complex value.
 *
 * C17 G.6.4.2.  The real part of the result is never negative, and the sign
 * of the imaginary part is the sign of the imaginary part of the argument,
 * a zero included (so csqrt(-4 - i0) is 0 - 2i).
 */
double complex
csqrt(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_csqrt_core, z);
}

/*
 * Returns a complex value raised to a complex power.
 *
 * C17 7.3.8.2 and G.6.4.1: cpow(x, y) is cexp(y clog(x)), the form that
 * G.6.4.1 allows.  A zero exponent gives 1 + i0 for every base, as pow does
 * (a zedBSD decision, since the standard does not say).
 */
double complex
cpow(
	double complex x,
	double complex y)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_binary_complex(libm_cpow_core, x, y);
}

/*
 * Computes cexp(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_cexp_core(
	double complex z)
{
	double complex result;
	double x;
	double y;
	double scale;
	double real_part;
	double imaginary_part;
	double cosine;
	double sine;
	double nothing;
	int x_nan;
	int x_infinite;
	int y_finite;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	x_nan = isnan(x);
	x_infinite = isinf(x);
	y_finite = isfinite(y);

	/*
	 * G.6.3.1: cexp(x +- i0) = exp(x) +- i0 for every x, a NaN and an
	 * infinity included, so the imaginary zero keeps its sign.
	 */
	if (y == 0.0) {
		real_part = exp(x);
		result = CMPLX(real_part, y);
		return result;
	}

	/* G.6.3.1: cexp(NaN + iy) is NaN + iNaN when y is not zero. */
	if (x_nan) {
		result = CMPLX(x, x);
		return result;
	}

	/*
	 * G.6.3.1: cexp(-infinity + iy) is +0 cis(y) for a finite y, so each
	 * part is a zero with the sign of cos(y) or sin(y).  For an infinite or
	 * NaN y the signs are not specified; this library gives +0 + i0.
	 */
	if (x_infinite && x < 0.0) {
		/* A finite y gives a zero part with the sign of cos(y) and sin(y). */
		if (y_finite) {
			cosine = cos(y);
			sine = sin(y);
			real_part = 0.0 * cosine;
			imaginary_part = 0.0 * sine;
			result = CMPLX(real_part, imaginary_part);
			return result;
		}

		/* Any other y gives +0 + i0. */
		result = CMPLX(0.0, 0.0);
		return result;
	}

	/*
	 * G.6.3.1: cexp(+infinity + iy) is +infinity cis(y) for a finite y, so
	 * each part is an infinity with the sign of cos(y) or sin(y).  For an
	 * infinite or NaN y it is +infinity + iNaN (the sign of the real part
	 * is not specified); the subtraction raises invalid for an infinite y.
	 */
	if (x_infinite) {
		/* A finite y gives an infinite part with the sign of cos(y) and sin(y). */
		if (y_finite) {
			cosine = cos(y);
			sine = sin(y);
			real_part = x * cosine;
			imaginary_part = x * sine;
			result = CMPLX(real_part, imaginary_part);
			return result;
		}

		/* Any other y gives +infinity + iNaN. */
		nothing = y - y;
		result = CMPLX(x, nothing);
		return result;
	}

	/*
	 * G.6.3.1: cexp(x + i infinity) and cexp(x + iNaN) for a finite x are
	 * NaN + iNaN.  The subtraction raises invalid for an infinite y.
	 */
	if (!y_finite) {
		nothing = y - y;
		result = CMPLX(nothing, nothing);
		return result;
	}

	/*
	 * A large x overflows exp(x) although the product with cis(y) may still
	 * be finite, so the factor is split in two halves and each part is
	 * multiplied by one half before the other.
	 */
	cosine = cos(y);
	sine = sin(y);
	if (x > LIBC_COMPLEX_EXP_LIMIT) {
		scale = exp(x * 0.5);
		real_part = (scale * cosine) * scale;
		imaginary_part = (scale * sine) * scale;
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/* Succeeded: exp(x) cis(y) for a finite z. */
	scale = exp(x);
	real_part = scale * cosine;
	imaginary_part = scale * sine;
	result = CMPLX(real_part, imaginary_part);
	return result;
}

/*
 * Computes clog(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_clog_core(
	double complex z)
{
	double complex result;
	double x;
	double y;
	double abs_x;
	double abs_y;
	double larger;
	double smaller;
	double real_part;
	double imaginary_part;
	double magnitude;
	int x_nan;
	int y_nan;
	int x_infinite;
	int y_infinite;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	x_nan = isnan(x);
	y_nan = isnan(y);
	x_infinite = isinf(x);
	y_infinite = isinf(y);

	/*
	 * G.6.3.2: clog(+-infinity + iNaN) and clog(NaN +- i infinity) are
	 * +infinity + iNaN; every other value with a NaN part is NaN + iNaN.
	 */
	if (x_nan || y_nan) {
		if (x_infinite || y_infinite) {
			result = CMPLX(INFINITY, NAN);
			return result;
		}

		/* A NaN part with no infinite part leaves nothing to say about the logarithm. */
		result = CMPLX(NAN, NAN);
		return result;
	}

	/*
	 * The argument.  The rules of G.6.3.2 for the zeros (clog(-0 + i0) has
	 * the imaginary part pi) and the infinities (3 pi / 4, pi / 4, pi / 2,
	 * pi and +0) are the rules of atan2.
	 */
	imaginary_part = atan2(y, x);

	/* G.6.3.2: an infinite part makes the real part +infinity. */
	if (x_infinite || y_infinite) {
		result = CMPLX(INFINITY, imaginary_part);
		return result;
	}

	/* Takes the magnitudes of the parts and orders them. */
	abs_x = fabs(x);
	abs_y = fabs(y);
	larger = abs_x;
	smaller = abs_y;
	if (abs_y > abs_x) {
		larger = abs_y;
		smaller = abs_x;
	}

	/*
	 * G.6.3.2: clog(+-0 + i0) is -infinity, raising divide-by-zero.  The
	 * division is written out so that the exception is raised by it.
	 */
	if (larger == 0.0) {
		real_part = -1.0 / abs_x;
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/*
	 * A value too large to square is halved before hypot, and log(2) is
	 * added back, so that the sum does not overflow.
	 */
	if (larger > LIBC_COMPLEX_LARGE) {
		magnitude = hypot(x * 0.5, y * 0.5);
		real_part = log(magnitude) + M_LN2;
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/*
	 * Near |z| = 1 the logarithm of the distance loses its digits, so
	 * log(|z|) = log1p(|z|^2 - 1) / 2 is used, with |z|^2 - 1 formed as
	 * (a - 1)(a + 1) + b^2 from the larger part a and the smaller part b.
	 */
	if (larger >= 0.5 && larger <= 2.0) {
		magnitude = (larger - 1.0) * (larger + 1.0) + smaller * smaller;
		real_part = 0.5 * log1p(magnitude);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/* Succeeded: log of the distance from the origin and the argument. */
	magnitude = hypot(x, y);
	real_part = log(magnitude);
	result = CMPLX(real_part, imaginary_part);
	return result;
}

/*
 * Computes csqrt(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_csqrt_core(
	double complex z)
{
	double complex result;
	double x;
	double y;
	double abs_x;
	double abs_y;
	double larger;
	double root;
	double distance;
	double factor;
	double real_part;
	double imaginary_part;
	int x_nan;
	int y_nan;
	int x_infinite;
	int y_infinite;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	x_nan = isnan(x);
	y_nan = isnan(y);
	x_infinite = isinf(x);
	y_infinite = isinf(y);

	/* G.6.4.2: csqrt(x + i infinity) is +infinity + i infinity, even for a NaN x. */
	if (y_infinite) {
		result = CMPLX(INFINITY, y);
		return result;
	}

	/* G.6.4.2: csqrt(NaN + iy) is NaN + iNaN for a finite y. */
	if (x_nan) {
		result = CMPLX(x, x);
		return result;
	}

	/*
	 * G.6.4.2: csqrt(+infinity + iy) is +infinity + i0 with the sign of y
	 * (a NaN y stays a NaN), and csqrt(-infinity + iy) is +0 + i infinity
	 * with the sign of y (NaN + i infinity for a NaN y, whose sign is not
	 * specified).
	 */
	if (x_infinite) {
		/* +infinity gives +infinity with a zero that has the sign of y. */
		if (x > 0.0) {
			imaginary_part = y;
			if (!y_nan) {
				imaginary_part = copysign(0.0, y);
			}

			/* Builds +infinity with that imaginary part. */
			result = CMPLX(x, imaginary_part);
			return result;
		}

		/* -infinity gives +0 and an infinity that has the sign of y. */
		real_part = y;
		if (!y_nan) {
			real_part = 0.0;
		}

		/* Builds the imaginary infinity with the sign of y. */
		imaginary_part = copysign(INFINITY, y);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/* G.6.4.2: csqrt(x + iNaN) is NaN + iNaN for a finite x. */
	if (y_nan) {
		result = CMPLX(y, y);
		return result;
	}

	/* G.6.4.2: csqrt(+-0 + i0) is +0 + i0 with the sign of the imaginary zero. */
	if (x == 0.0 && y == 0.0) {
		result = CMPLX(0.0, y);
		return result;
	}

	/*
	 * Brings a value that is near the end of the range back to the middle,
	 * by a power of two so that nothing is rounded.  The root of the
	 * scaled value is scaled back with the factor that matches.
	 */
	factor = 1.0;
	abs_x = fabs(x);
	abs_y = fabs(y);
	larger = abs_x;
	if (abs_y > abs_x) {
		larger = abs_y;
	}

	/* Scales the parts down or up by a power of two when they are extreme. */
	if (larger > LIBC_COMPLEX_LARGE) {
		x = x * 0.25;
		y = y * 0.25;
		factor = 2.0;
	} else if (larger < LIBC_COMPLEX_SMALL) {
		x = x * LIBC_COMPLEX_LIFT;
		y = y * LIBC_COMPLEX_LIFT;
		factor = LIBC_COMPLEX_LOWER;
	}

	/*
	 * The root of the larger of the two parts of the result: with
	 * |z| = hypot(x, y), sqrt((|x| + |z|) / 2).  Adding |x| instead of x
	 * avoids the cancellation of the other sign.
	 */
	distance = hypot(x, y);
	root = sqrt((fabs(x) + distance) * 0.5);

	/*
	 * A value with a non-negative real part has the root as the real part
	 * of the result and y / (2 root) as the imaginary part; any other value
	 * has the root as the magnitude of the imaginary part, with the sign of
	 * y, and |y| / (2 root) as the real part.
	 */
	if (x >= 0.0) {
		real_part = root;
		imaginary_part = y / (2.0 * root);
	} else {
		real_part = fabs(y) / (2.0 * root);
		imaginary_part = copysign(root, y);
	}

	/* Succeeded: the root, scaled back to the size of the argument. */
	result = CMPLX(real_part * factor, imaginary_part * factor);
	return result;
}

/*
 * Computes cpow(x, y) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_cpow_core(
	double complex x,
	double complex y)
{
	double complex result;
	double complex logarithm;
	double complex product;
	double exponent_real;
	double exponent_imaginary;
	double log_real;
	double log_imaginary;
	double product_real;
	double product_imaginary;

	/* Splits the exponent into its parts. */
	exponent_real = __real__ y;
	exponent_imaginary = __imag__ y;

	/* Gives 1 + i0 for the exponent 0 + i0 of either sign. */
	if (exponent_real == 0.0 && exponent_imaginary == 0.0) {
		result = CMPLX(1.0, 0.0);
		return result;
	}

	/* Takes the logarithm of the base and splits it into its parts. */
	logarithm = clog(x);
	log_real = __real__ logarithm;
	log_imaginary = __imag__ logarithm;

	/*
	 * Multiplies the logarithm by the exponent in real arithmetic.  A real
	 * exponent skips the cross terms, which would turn an infinite
	 * logarithm times a zero imaginary part into a NaN.
	 */
	if (exponent_imaginary == 0.0) {
		product_real = exponent_real * log_real;
		product_imaginary = exponent_real * log_imaginary;
	} else {
		product_real = exponent_real * log_real - exponent_imaginary * log_imaginary;
		product_imaginary = exponent_real * log_imaginary + exponent_imaginary * log_real;
	}

	/* Puts the product back together as a complex value. */
	product = CMPLX(product_real, product_imaginary);

	/* Succeeded: the exponential of the product. */
	result = cexp(product);
	return result;
}
