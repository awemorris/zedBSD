/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inverse trigonometric and inverse hyperbolic functions of a double
 * complex value: cacos, casin, catan, cacosh, casinh and catanh (C17 7.3.5
 * and 7.3.6).
 *
 * The functions follow the special values of C17 Annex G.6.1.1 and G.6.2.1 to
 * G.6.2.3 but the library does not define __STDC_IEC_559_COMPLEX__.  The
 * accuracy of the finite results is that of the functions they call (clog,
 * csqrt, asinh, atan, atan2, log, log1p and hypot), a few units in the last
 * place.  The floating-point exception flags are those that the natural
 * computation raises.
 *
 * The finite results of casinh, cacos and cacosh are computed with the
 * formulas of Kahan ("Branch cuts for complex elementary functions"), which
 * keep their accuracy near the branch cuts and for small arguments; the sign
 * of a zero part that the formulas rely on comes from csqrt.  casin and catan
 * are defined by the hyperbolic functions (G.6): casin(z) = -i casinh(iz) and
 * catan(z) = -i catanh(iz), so their special values come from those of
 * casinh and catanh.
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

/* pi. */
#define LIBC_CINV_PI 3.1415926535897931

/* pi / 2. */
#define LIBC_CINV_PI_2 1.5707963267948966

/* pi / 4. */
#define LIBC_CINV_PI_4 0.78539816339744828

/* 3 pi / 4. */
#define LIBC_CINV_3PI_4 2.3561944901923448

/* The natural logarithm of 2. */
#define LIBC_CINV_LN2 0.69314718055994529

/*
 * 2^28.  A part beyond it makes z^2 + 1 and 1 - z^2 equal to z^2 and -z^2 in
 * double, so the asymptotic form of the function is used.
 */
#define LIBC_CINV_LARGE 268435456.0

/*
 * 2^-28.  When both parts are below it the function is z to double precision
 * (casinh, catanh) or a first-order expansion (cacos, cacosh).
 */
#define LIBC_CINV_SMALL 3.7252902984619141e-09

/*
 * 2^-500.  A catanh denominator below it is too small for the quotient
 * 4 x / d to be taken (it may be zero or overflow), so the difference of two
 * logarithms is used.
 */
#define LIBC_CINV_TINY_DENOMINATOR 3.0549363634996047e-151

/* Forward declarations of the static helpers. */
static LIBM_NOINLINE double complex libm_casinh_core(double complex z);
static LIBM_NOINLINE double complex libm_cacos_core(double complex z);
static LIBM_NOINLINE double complex libm_cacosh_core(double complex z);
static LIBM_NOINLINE double complex libm_catanh_core(double complex z);
static int libc_cinv_is_large(double x, double y);
static int libc_cinv_is_small(double x, double y);

/*
 * Returns the inverse hyperbolic sine of a complex value.
 *
 * C17 G.6.2.2.  The rules run from the most special to the general case.
 */
double complex
casinh(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_casinh_core, z);
}

/*
 * Returns the inverse sine of a complex value.
 *
 * C17 G.6: casin(z) = -i casinh(iz), so the special values come from casinh.
 */
double complex
casin(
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

	/* Takes the inverse hyperbolic sine of the rotated value. */
	hyperbolic = casinh(rotated);

	/* Multiplies the result by -i: -i(a + ib) = b - ia. */
	real_part = __imag__ hyperbolic;
	imaginary_part = -(__real__ hyperbolic);
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the inverse sine of z. */
	return result;
}

/*
 * Returns the inverse tangent of a complex value.
 *
 * C17 G.6: catan(z) = -i catanh(iz), so the special values come from catanh.
 */
double complex
catan(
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

	/* Takes the inverse hyperbolic tangent of the rotated value. */
	hyperbolic = catanh(rotated);

	/* Multiplies the result by -i: -i(a + ib) = b - ia. */
	real_part = __imag__ hyperbolic;
	imaginary_part = -(__real__ hyperbolic);
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the inverse tangent of z. */
	return result;
}

/*
 * Returns the inverse cosine of a complex value.
 *
 * C17 G.6.1.1.  The rules run from the most special to the general case.
 */
double complex
cacos(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_cacos_core, z);
}

/*
 * Returns the inverse hyperbolic cosine of a complex value.
 *
 * C17 G.6.2.1.  The rules run from the most special to the general case.
 */
double complex
cacosh(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_cacosh_core, z);
}

/*
 * Returns the inverse hyperbolic tangent of a complex value.
 *
 * C17 G.6.2.3.  The rules run from the most special to the general case.
 */
double complex
catanh(
	double complex z)
{
	/* Evaluates the core in round-to-nearest and restores the caller's mode. */
	return __libm_guard_unary_complex(libm_catanh_core, z);
}

/*
 * Computes casinh(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_casinh_core(
	double complex z)
{
	double complex result;
	double complex logarithm;
	double complex root_u;
	double complex root_v;
	double x;
	double y;
	double real_part;
	double imaginary_part;
	double magnitude;
	double denominator;
	int x_nan;
	int y_nan;
	int x_infinite;
	int y_infinite;
	int large;
	int small;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	x_nan = isnan(x);
	y_nan = isnan(y);
	x_infinite = isinf(x);
	y_infinite = isinf(y);
	large = libc_cinv_is_large(x, y);
	small = libc_cinv_is_small(x, y);

	/*
	 * G.6.2.2: casinh(NaN + i0) is NaN + i0, casinh(NaN + i infinity) is
	 * +-infinity + iNaN and casinh(NaN + iy) is NaN + iNaN for any other y.
	 */
	if (x_nan) {
		/* A zero imaginary part is kept. */
		if (y == 0.0) {
			result = CMPLX(x, y);
			return result;
		}

		/* An infinite imaginary part gives an infinite real part (the sign is not specified). */
		if (y_infinite) {
			magnitude = fabs(y);
			result = CMPLX(magnitude, x);
			return result;
		}

		/* Any other imaginary part leaves nothing to say. */
		result = CMPLX(x, x);
		return result;
	}

	/*
	 * G.6.2.2: casinh(+-infinity + iNaN) is +-infinity + iNaN and
	 * casinh(x + iNaN) is NaN + iNaN for a finite x.
	 */
	if (y_nan) {
		/* An infinite real part stays. */
		if (x_infinite) {
			result = CMPLX(x, y);
			return result;
		}

		/* A finite real part leaves nothing to say. */
		result = CMPLX(y, y);
		return result;
	}

	/*
	 * G.6.2.2: casinh(+-infinity + i infinity) is +-infinity + i pi / 4 with
	 * the sign of the imaginary part.
	 */
	if (x_infinite) {
		if (y_infinite) {
			imaginary_part = copysign(LIBC_CINV_PI_4, y);
			result = CMPLX(x, imaginary_part);
			return result;
		}
	}

	/* G.6.2.2: casinh(+-infinity + iy) is +-infinity + i0 for a finite y. */
	if (x_infinite) {
		imaginary_part = copysign(0.0, y);
		result = CMPLX(x, imaginary_part);
		return result;
	}

	/* G.6.2.2: casinh(x + i infinity) is +-infinity + i pi / 2 for a finite x. */
	if (y_infinite) {
		real_part = copysign(INFINITY, x);
		imaginary_part = copysign(LIBC_CINV_PI_2, y);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/*
	 * A part too large to square: casinh(z) = log(2 z) for |z| large, with
	 * the sign of the real part restored (casinh is odd) and the argument
	 * taken in the right half plane.
	 */
	if (large) {
		magnitude = fabs(x);
		logarithm = clog(CMPLX(magnitude, y));
		real_part = copysign(__real__ logarithm + LIBC_CINV_LN2, x);
		imaginary_part = atan2(y, magnitude);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/* Parts too small to matter: casinh(z) is z. */
	if (small)
		return z;

	/*
	 * A finite value, with the formula of Kahan:
	 * with u = sqrt(1 + iz) and v = sqrt(1 - iz) (that is the square roots
	 * of 1 + y - ix and 1 - y + ix), the real part is
	 * asinh(Re(u) Im(v) - Im(u) Re(v)) and the imaginary part is
	 * atan(y / (Re(u) Re(v) - Im(u) Im(v))).  A zero denominator makes the
	 * quotient infinite and atan gives +-pi / 2 with the sign of y.
	 */
	root_u = csqrt(CMPLX(1.0 + y, -x));
	root_v = csqrt(CMPLX(1.0 - y, x));
	real_part = asinh(__real__ root_u * __imag__ root_v - __imag__ root_u * __real__ root_v);
	denominator = __real__ root_u * __real__ root_v - __imag__ root_u * __imag__ root_v;
	imaginary_part = atan(y / denominator);
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the inverse hyperbolic sine of z. */
	return result;
}

/*
 * Computes cacos(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_cacos_core(
	double complex z)
{
	double complex result;
	double complex logarithm;
	double complex root_one;
	double complex root_two;
	double x;
	double y;
	double real_part;
	double imaginary_part;
	double magnitude;
	double ratio;
	int x_nan;
	int y_nan;
	int x_infinite;
	int y_infinite;
	int large;
	int small;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	x_nan = isnan(x);
	y_nan = isnan(y);
	x_infinite = isinf(x);
	y_infinite = isinf(y);
	large = libc_cinv_is_large(x, y);
	small = libc_cinv_is_small(x, y);

	/*
	 * G.6.1.1: cacos(NaN + i infinity) is NaN - i infinity and cacos(NaN +
	 * iy) is NaN + iNaN for any other y.
	 */
	if (x_nan) {
		/* An infinite imaginary part gives the opposite infinity. */
		if (y_infinite) {
			result = CMPLX(x, -y);
			return result;
		}

		/* Any other imaginary part leaves nothing to say. */
		result = CMPLX(x, x);
		return result;
	}

	/*
	 * G.6.1.1: cacos(+-infinity + iNaN) is NaN +- i infinity (the sign of
	 * the imaginary part is not specified), cacos(+-0 + iNaN) is pi / 2 +
	 * iNaN and cacos(x + iNaN) is NaN + iNaN for any other finite x.
	 */
	if (y_nan) {
		/* An infinite real part gives an infinite imaginary part. */
		if (x_infinite) {
			magnitude = fabs(x);
			result = CMPLX(y, -magnitude);
			return result;
		}

		/* A zero real part gives pi / 2. */
		if (x == 0.0) {
			result = CMPLX(LIBC_CINV_PI_2, y);
			return result;
		}

		/* Any other real part leaves nothing to say. */
		result = CMPLX(y, y);
		return result;
	}

	/*
	 * G.6.1.1: cacos(x + i infinity) is pi / 2 - i infinity for a finite x,
	 * cacos(-infinity + i infinity) is 3 pi / 4 - i infinity and
	 * cacos(+infinity + i infinity) is pi / 4 - i infinity.
	 */
	if (y_infinite) {
		/* A finite real part gives pi / 2. */
		if (!x_infinite) {
			result = CMPLX(LIBC_CINV_PI_2, -y);
			return result;
		}

		/* A real part of minus infinity gives 3 pi / 4. */
		if (x < 0.0) {
			result = CMPLX(LIBC_CINV_3PI_4, -y);
			return result;
		}

		/* A real part of plus infinity gives pi / 4. */
		result = CMPLX(LIBC_CINV_PI_4, -y);
		return result;
	}

	/*
	 * G.6.1.1: cacos(-infinity + iy) is pi - i infinity and cacos(+infinity
	 * + iy) is +0 - i infinity for a finite positive y; the sign of the
	 * infinite imaginary part is the opposite of the sign of y.
	 */
	if (x_infinite) {
		imaginary_part = -copysign(INFINITY, y);

		/* A real part of minus infinity gives pi. */
		if (x < 0.0) {
			result = CMPLX(LIBC_CINV_PI, imaginary_part);
			return result;
		}

		/* A real part of plus infinity gives zero. */
		result = CMPLX(0.0, imaginary_part);
		return result;
	}

	/*
	 * A part too large to square: cacos(z) = -i log(2 z) up to the branch,
	 * so the real part is the argument of z folded onto the upper half and
	 * the imaginary part is minus the logarithm of 2 |z| with the sign of y.
	 */
	if (large) {
		magnitude = fabs(y);
		logarithm = clog(z);
		real_part = atan2(magnitude, x);
		imaginary_part = -copysign(__real__ logarithm + LIBC_CINV_LN2, y);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/* Parts too small to matter: cacos(z) is pi / 2 - z. */
	if (small) {
		real_part = LIBC_CINV_PI_2 - x;
		result = CMPLX(real_part, -y);
		return result;
	}

	/*
	 * A finite value, with the formula of Kahan: with s1 = sqrt(1 - z) and
	 * s2 = sqrt(1 + z), the real part is 2 atan(Re(s1) / Re(s2)) and the
	 * imaginary part is asinh(Re(s2) Im(s1) - Im(s2) Re(s1)).  A zero
	 * Re(s2) puts z on the real axis beyond -1, where the real part is pi.
	 */
	root_one = csqrt(CMPLX(1.0 - x, -y));
	root_two = csqrt(CMPLX(1.0 + x, y));
	imaginary_part = asinh(__real__ root_two * __imag__ root_one - __imag__ root_two * __real__ root_one);
	real_part = LIBC_CINV_PI;
	if (__real__ root_two != 0.0) {
		ratio = __real__ root_one / __real__ root_two;
		real_part = 2.0 * atan(ratio);
	}

	/* Builds the value from its two parts. */
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the inverse cosine of z. */
	return result;
}

/*
 * Computes cacosh(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_cacosh_core(
	double complex z)
{
	double complex result;
	double complex logarithm;
	double complex root_one;
	double complex root_two;
	double x;
	double y;
	double real_part;
	double imaginary_part;
	double ratio;
	int x_nan;
	int y_nan;
	int x_infinite;
	int y_infinite;
	int large;
	int small;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	x_nan = isnan(x);
	y_nan = isnan(y);
	x_infinite = isinf(x);
	y_infinite = isinf(y);
	large = libc_cinv_is_large(x, y);
	small = libc_cinv_is_small(x, y);

	/*
	 * G.6.2.1: cacosh(NaN + i infinity) is +infinity + iNaN and
	 * cacosh(NaN + iy) is NaN + iNaN for any other y.
	 */
	if (x_nan) {
		/* An infinite imaginary part gives an infinite real part. */
		if (y_infinite) {
			result = CMPLX(INFINITY, x);
			return result;
		}

		/* Any other imaginary part leaves nothing to say. */
		result = CMPLX(x, x);
		return result;
	}

	/*
	 * G.6.2.1: cacosh(+-infinity + iNaN) is +infinity + iNaN, cacosh(+-0 +
	 * iNaN) is NaN +- i pi / 2 (the sign of the imaginary part is not
	 * specified) and cacosh(x + iNaN) is NaN + iNaN for any other finite x.
	 */
	if (y_nan) {
		/* An infinite real part gives an infinite real part. */
		if (x_infinite) {
			result = CMPLX(INFINITY, y);
			return result;
		}

		/* A zero real part gives pi / 2. */
		if (x == 0.0) {
			result = CMPLX(y, LIBC_CINV_PI_2);
			return result;
		}

		/* Any other real part leaves nothing to say. */
		result = CMPLX(y, y);
		return result;
	}

	/*
	 * G.6.2.1: cacosh(x + i infinity) is +infinity + i pi / 2 for a finite
	 * x, cacosh(-infinity + i infinity) is +infinity + i 3 pi / 4 and
	 * cacosh(+infinity + i infinity) is +infinity + i pi / 4; the imaginary
	 * part takes the sign of y.
	 */
	if (y_infinite) {
		/* A finite real part gives pi / 2. */
		if (!x_infinite) {
			imaginary_part = copysign(LIBC_CINV_PI_2, y);
			result = CMPLX(INFINITY, imaginary_part);
			return result;
		}

		/* A real part of minus infinity gives 3 pi / 4. */
		if (x < 0.0) {
			imaginary_part = copysign(LIBC_CINV_3PI_4, y);
			result = CMPLX(INFINITY, imaginary_part);
			return result;
		}

		/* A real part of plus infinity gives pi / 4. */
		imaginary_part = copysign(LIBC_CINV_PI_4, y);
		result = CMPLX(INFINITY, imaginary_part);
		return result;
	}

	/*
	 * G.6.2.1: cacosh(-infinity + iy) is +infinity + i pi and
	 * cacosh(+infinity + iy) is +infinity + i0 for a finite positive y; the
	 * imaginary part takes the sign of y.
	 */
	if (x_infinite) {
		/* A real part of minus infinity gives pi. */
		if (x < 0.0) {
			imaginary_part = copysign(LIBC_CINV_PI, y);
			result = CMPLX(INFINITY, imaginary_part);
			return result;
		}

		/* A real part of plus infinity gives zero. */
		imaginary_part = copysign(0.0, y);
		result = CMPLX(INFINITY, imaginary_part);
		return result;
	}

	/*
	 * A part too large to square: cacosh(z) = log(2 z), with the argument
	 * taken from atan2 so that a negative real part gives an angle beyond
	 * pi / 2.
	 */
	if (large) {
		logarithm = clog(z);
		real_part = __real__ logarithm + LIBC_CINV_LN2;
		imaginary_part = atan2(y, x);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/*
	 * Parts too small to matter: cacosh(z) is |y| + i (pi / 2 - x) with the
	 * sign of y, so that cacosh(+-0 + i0) is +0 + i pi / 2.
	 */
	if (small) {
		real_part = fabs(y);
		imaginary_part = copysign(LIBC_CINV_PI_2 - x, y);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/*
	 * A finite value, with the formula of Kahan: with s1 = sqrt(z - 1) and
	 * s2 = sqrt(z + 1), the real part is
	 * asinh(Re(s1) Re(s2) + Im(s1) Im(s2)) and the imaginary part is
	 * 2 atan(Im(s1) / Re(s2)).  A zero Re(s2) puts z on the real axis
	 * beyond -1, where the imaginary part is +-pi with the sign of Im(s1).
	 */
	root_one = csqrt(CMPLX(x - 1.0, y));
	root_two = csqrt(CMPLX(x + 1.0, y));
	real_part = asinh(__real__ root_one * __real__ root_two + __imag__ root_one * __imag__ root_two);
	imaginary_part = copysign(LIBC_CINV_PI, __imag__ root_one);
	if (__real__ root_two != 0.0) {
		ratio = __imag__ root_one / __real__ root_two;
		imaginary_part = 2.0 * atan(ratio);
	}

	/* Builds the value from its two parts. */
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the inverse hyperbolic cosine of z. */
	return result;
}

/*
 * Computes catanh(z) in round-to-nearest.
 */
static LIBM_NOINLINE double complex
libm_catanh_core(
	double complex z)
{
	double complex result;
	double x;
	double y;
	double real_part;
	double imaginary_part;
	double magnitude_x;
	double magnitude_y;
	double ratio;
	double denominator;
	double reciprocal_real;
	double reciprocal_imaginary;
	double plus_one;
	double minus_one;
	double plus_distance;
	double minus_distance;
	int x_nan;
	int y_nan;
	int x_infinite;
	int y_infinite;
	int large;
	int small;

	/* Splits z into its parts and classifies them. */
	x = __real__ z;
	y = __imag__ z;
	magnitude_x = fabs(x);
	magnitude_y = fabs(y);
	x_nan = isnan(x);
	y_nan = isnan(y);
	x_infinite = isinf(x);
	y_infinite = isinf(y);
	large = libc_cinv_is_large(x, y);
	small = libc_cinv_is_small(x, y);

	/*
	 * G.6.2.3: catanh(NaN + i infinity) is +-0 + i pi / 2 and catanh(NaN +
	 * iy) is NaN + iNaN for any other y.
	 */
	if (x_nan) {
		/* An infinite imaginary part gives pi / 2 with its sign. */
		if (y_infinite) {
			real_part = copysign(0.0, x);
			imaginary_part = copysign(LIBC_CINV_PI_2, y);
			result = CMPLX(real_part, imaginary_part);
			return result;
		}

		/* Any other imaginary part leaves nothing to say. */
		result = CMPLX(x, x);
		return result;
	}

	/*
	 * G.6.2.3: catanh(+-infinity + iNaN) is +-0 + iNaN, catanh(+-0 + iNaN)
	 * is +-0 + iNaN and catanh(x + iNaN) is NaN + iNaN for any other finite
	 * x.
	 */
	if (y_nan) {
		/* An infinite real part gives a zero real part. */
		if (x_infinite) {
			real_part = copysign(0.0, x);
			result = CMPLX(real_part, y);
			return result;
		}

		/* A zero real part is kept. */
		if (x == 0.0) {
			result = CMPLX(x, y);
			return result;
		}

		/* Any other real part leaves nothing to say. */
		result = CMPLX(y, y);
		return result;
	}

	/*
	 * G.6.2.3: catanh(x + i infinity) and catanh(+-infinity + iy) are +-0 +
	 * i pi / 2; the real zero takes the sign of x and the imaginary part
	 * takes the sign of y.
	 */
	if (x_infinite || y_infinite) {
		real_part = copysign(0.0, x);
		imaginary_part = copysign(LIBC_CINV_PI_2, y);
		result = CMPLX(real_part, imaginary_part);
		return result;
	}

	/*
	 * G.6.2.3: catanh(+-1 + i0) is +-infinity + i0, raising divide-by-zero.
	 * The division is written out so that the exception is raised by it.
	 */
	if (magnitude_x == 1.0) {
		if (y == 0.0) {
			real_part = x / magnitude_y;
			result = CMPLX(real_part, y);
			return result;
		}
	}

	/*
	 * A part too large to square: catanh(z) = 1 / z + i pi / 2 with the
	 * sign of y.  The reciprocal is formed by the method of Smith, which
	 * does not overflow, and its imaginary part is added to the +-i pi / 2
	 * (leaving it out is wrong by about 10^7 units in the last place for
	 * 3e8 + 4e8i).
	 */
	if (large) {
		if (magnitude_x >= magnitude_y) {
			ratio = y / x;
			denominator = x + y * ratio;
			reciprocal_real = 1.0 / denominator;
			reciprocal_imaginary = -ratio / denominator;
		} else {
			ratio = x / y;
			denominator = y + x * ratio;
			reciprocal_real = ratio / denominator;
			reciprocal_imaginary = -1.0 / denominator;
		}

		/* Adds the imaginary part of 1 / z to +-i pi / 2. */
		imaginary_part = copysign(LIBC_CINV_PI_2, y) + reciprocal_imaginary;
		result = CMPLX(reciprocal_real, imaginary_part);
		return result;
	}

	/* Parts too small to matter: catanh(z) is z. */
	if (small)
		return z;

	/*
	 * A finite value.  With d = (1 - x)^2 + y^2 the real part is
	 * log1p(4 x / d) / 4 and the imaginary part is
	 * atan2(2 y, (1 - x)(1 + x) - y^2) / 2.  When d is so small that the
	 * quotient may overflow (z is close to 1) the real part is half the
	 * difference of the logarithms of |1 + z| and |1 - z|.
	 */
	plus_one = 1.0 + x;
	minus_one = 1.0 - x;
	denominator = minus_one * minus_one + y * y;
	if (denominator < LIBC_CINV_TINY_DENOMINATOR) {
		plus_distance = hypot(plus_one, y);
		minus_distance = hypot(minus_one, y);
		real_part = 0.5 * (log(plus_distance) - log(minus_distance));
	} else {
		ratio = 4.0 * x / denominator;
		real_part = 0.25 * log1p(ratio);
	}

	/* The imaginary part is half the argument of (1 + z) / (1 - z). */
	imaginary_part = 0.5 * atan2(2.0 * y, minus_one * plus_one - y * y);
	result = CMPLX(real_part, imaginary_part);

	/* Succeeded: the inverse hyperbolic tangent of z. */
	return result;
}

/*
 * Returns whether a part of z is too large to square in double.
 */
static int
libc_cinv_is_large(
	double x,
	double y)
{
	double magnitude_x;
	double magnitude_y;

	/* Takes the magnitudes of the parts. */
	magnitude_x = fabs(x);
	magnitude_y = fabs(y);

	/* A real part beyond the limit makes the value large. */
	if (magnitude_x > LIBC_CINV_LARGE)
		return 1;

	/* An imaginary part beyond the limit makes the value large. */
	if (magnitude_y > LIBC_CINV_LARGE)
		return 1;

	/* Both parts are within the limit. */
	return 0;
}

/*
 * Returns whether both parts of z are too small to matter in double.
 */
static int
libc_cinv_is_small(
	double x,
	double y)
{
	double magnitude_x;
	double magnitude_y;

	/* Takes the magnitudes of the parts. */
	magnitude_x = fabs(x);
	magnitude_y = fabs(y);

	/* A real part at or beyond the limit makes the value not small. */
	if (magnitude_x >= LIBC_CINV_SMALL)
		return 0;

	/* An imaginary part at or beyond the limit makes the value not small. */
	if (magnitude_y >= LIBC_CINV_SMALL)
		return 0;

	/* Both parts are below the limit. */
	return 1;
}
