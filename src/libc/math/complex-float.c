/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The complex functions of single precision: crealf, cimagf, conjf, cprojf,
 * cabsf, cargf, cexpf, clogf, cpowf and csqrtf, ccoshf, csinhf, ctanhf,
 * ccosf, csinf and ctanf, and cacosf, casinf, catanf, cacoshf, casinhf and
 * catanhf.
 *
 * crealf, cimagf, conjf and cprojf work on the float parts directly.  The
 * others widen the parts to double, call the function of complex.c,
 * complex-hyperbolic.c or complex-inverse.c and round the parts back to float
 * once, so the float result has the precision of the double computation
 * rounded once (a result beyond the float range becomes an infinity or a zero
 * when it is narrowed).
 */

#include <complex.h>
#include <math.h>

#include "src/libc/math/math-fenv.h"

/*
 * Returns the real part of a float complex value.
 */
float
crealf(
	float complex z)
{
	float part;

	/* Takes the real part of z. */
	part = __real__ z;

	/* Succeeded: the real part of z. */
	return part;
}

/*
 * Returns the imaginary part of a float complex value.
 */
float
cimagf(
	float complex z)
{
	float part;

	/* Takes the imaginary part of z. */
	part = __imag__ z;

	/* Succeeded: the imaginary part of z. */
	return part;
}

/*
 * Returns the complex conjugate of a float complex value.
 */
float complex
conjf(
	float complex z)
{
	float complex result;
	float x;
	float y;

	/* Splits z into its parts. */
	x = __real__ z;
	y = __imag__ z;

	/* Negates the imaginary part, which also flips the sign bit of a NaN. */
	result = CMPLXF(x, -y);

	/* Succeeded: the conjugate of z. */
	return result;
}

/*
 * Returns the projection of a float complex value onto the Riemann sphere.
 *
 * An infinite part, beside a NaN part as well, makes the whole value
 * +infinity with a zero imaginary part that keeps the sign of the
 * imaginary part; every other value is unchanged.
 */
float complex
cprojf(
	float complex z)
{
	float complex result;
	float x;
	float y;
	float sign_zero;
	int x_infinite;
	int y_infinite;

	/* Splits z into its parts and finds out whether either one is infinite. */
	x = __real__ z;
	y = __imag__ z;
	x_infinite = isinf(x);
	y_infinite = isinf(y);

	/* An infinite part makes the whole value the infinity of the sphere. */
	if (x_infinite || y_infinite) {
		sign_zero = copysignf(0.0f, y);
		result = CMPLXF(INFINITY, sign_zero);
		return result;
	}

	/* Succeeded: a value with no infinite part is its own projection. */
	return z;
}

/*
 * Returns the absolute value of a float complex value.
 */
float
cabsf(
	float complex z)
{
	double x;
	double y;
	double wide_result;
	float result;
	double complex wide_z;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the absolute value in double. */
	wide_result = cabs(wide_z);

	/* Succeeded: the double result, rounded to float. */
	result = (float)wide_result;
	return result;
}

/*
 * Returns the argument (phase angle) of a float complex value.
 */
float
cargf(
	float complex z)
{
	double x;
	double y;
	double wide_result;
	float result;
	double complex wide_z;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the argument (phase angle) in double. */
	wide_result = carg(wide_z);

	/* Succeeded: the double result, rounded to float. */
	result = (float)wide_result;
	return result;
}

/*
 * Returns the exponential of a float complex value.
 */
float complex
cexpf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the exponential in double. */
	wide_result = cexp(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the exponential of z. */
	return result;
}

/*
 * Returns the natural logarithm of a float complex value.
 */
float complex
clogf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the natural logarithm in double. */
	wide_result = clog(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the natural logarithm of z. */
	return result;
}

/*
 * Returns the principal square root of a float complex value.
 */
float complex
csqrtf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the principal square root in double. */
	wide_result = csqrt(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the principal square root of z. */
	return result;
}

/*
 * Returns a float complex value raised to a float complex power.
 */
float complex
cpowf(
	float complex x,
	float complex y)
{
	float complex result;
	double complex wide_x;
	double complex wide_y;
	double complex wide_result;
	double x_real;
	double x_imaginary;
	double y_real;
	double y_imaginary;
	double real_part;
	double imaginary_part;

	/* Widens the parts of the base and of the exponent to double. */
	x_real = (double)__real__ x;
	x_imaginary = (double)__imag__ x;
	y_real = (double)__real__ y;
	y_imaginary = (double)__imag__ y;
	wide_x = CMPLX(x_real, x_imaginary);
	wide_y = CMPLX(y_real, y_imaginary);

	/* Computes the power in double. */
	wide_result = cpow(wide_x, wide_y);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the power of x. */
	return result;
}

/*
 * Returns the hyperbolic cosine of a float complex value.
 */
float complex
ccoshf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the hyperbolic cosine in double. */
	wide_result = ccosh(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the hyperbolic cosine of z. */
	return result;
}

/*
 * Returns the hyperbolic sine of a float complex value.
 */
float complex
csinhf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the hyperbolic sine in double. */
	wide_result = csinh(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the hyperbolic sine of z. */
	return result;
}

/*
 * Returns the hyperbolic tangent of a float complex value.
 */
float complex
ctanhf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the hyperbolic tangent in double. */
	wide_result = ctanh(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the hyperbolic tangent of z. */
	return result;
}

/*
 * Returns the cosine of a float complex value.
 */
float complex
ccosf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the cosine in double. */
	wide_result = ccos(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the cosine of z. */
	return result;
}

/*
 * Returns the sine of a float complex value.
 */
float complex
csinf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the sine in double. */
	wide_result = csin(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the sine of z. */
	return result;
}

/*
 * Returns the tangent of a float complex value.
 */
float complex
ctanf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the tangent in double. */
	wide_result = ctan(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the tangent of z. */
	return result;
}

/*
 * Returns the inverse cosine of a float complex value.
 */
float complex
cacosf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the inverse cosine in double. */
	wide_result = cacos(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the inverse cosine of z. */
	return result;
}

/*
 * Returns the inverse sine of a float complex value.
 */
float complex
casinf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the inverse sine in double. */
	wide_result = casin(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the inverse sine of z. */
	return result;
}

/*
 * Returns the inverse tangent of a float complex value.
 */
float complex
catanf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the inverse tangent in double. */
	wide_result = catan(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the inverse tangent of z. */
	return result;
}

/*
 * Returns the inverse hyperbolic cosine of a float complex value.
 */
float complex
cacoshf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the inverse hyperbolic cosine in double. */
	wide_result = cacosh(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the inverse hyperbolic cosine of z. */
	return result;
}

/*
 * Returns the inverse hyperbolic sine of a float complex value.
 */
float complex
casinhf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the inverse hyperbolic sine in double. */
	wide_result = casinh(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the inverse hyperbolic sine of z. */
	return result;
}

/*
 * Returns the inverse hyperbolic tangent of a float complex value.
 */
float complex
catanhf(
	float complex z)
{
	float complex result;
	double complex wide_z;
	double complex wide_result;
	double x;
	double y;
	double real_part;
	double imaginary_part;

	/* Widens the parts of z to double. */
	x = (double)__real__ z;
	y = (double)__imag__ z;
	wide_z = CMPLX(x, y);

	/* Computes the inverse hyperbolic tangent in double. */
	wide_result = catanh(wide_z);

	/* Rounds the parts of the double result to float. */
	real_part = __real__ wide_result;
	imaginary_part = __imag__ wide_result;
	result = CMPLXF((float)real_part, (float)imaginary_part);

	/* Succeeded: the inverse hyperbolic tangent of z. */
	return result;
}
