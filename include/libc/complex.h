/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ISO C complex arithmetic header (C17 7.3).
 *
 * The complex types are always there (__STDC_NO_COMPLEX__ is not
 * defined), the imaginary types of Annex G are not, so imaginary and
 * _Imaginary_I are left undefined and I is _Complex_I.  The names appear
 * where the C99 names of the C library are visible and the compiler knows
 * _Complex: the zedBSD C compiler takes it from -std=c99 on.
 */

#ifndef LIBC_COMPLEX_H
#define LIBC_COMPLEX_H

#include <features.h>

#if __LIBC_C99_VISIBLE && \
    (!defined(__ZEDBSD_CC__) || \
    (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L))

#ifdef __cplusplus
extern "C" {
#endif

#define complex		_Complex

/*
 * The imaginary unit and the CMPLX macros (C17 7.3.1p4, 7.3.9.3) are
 * constant expressions, so that they can initialize an object of static
 * storage duration.  Neither x + y * I nor a cast can give that for every
 * value (an infinite or NaN y makes a NaN real part), so each compiler's
 * builtin that makes a complex value from its two parts is used.
 */
#if defined(__ZEDBSD_CC__)
#define _Complex_I	__zcc_complex(0.0f, 1.0f)
#define CMPLX(x, y)	__zcc_complex((double)(x), (double)(y))
#define CMPLXF(x, y)	__zcc_complex((float)(x), (float)(y))
#define CMPLXL(x, y)	__zcc_complex((long double)(x), (long double)(y))
#else
#define _Complex_I	__builtin_complex(0.0f, 1.0f)
#define CMPLX(x, y)	__builtin_complex((double)(x), (double)(y))
#define CMPLXF(x, y)	__builtin_complex((float)(x), (float)(y))
#define CMPLXL(x, y)	__builtin_complex((long double)(x), (long double)(y))
#endif

#define I		_Complex_I

/*
 * The trigonometric functions (C17 7.3.5).
 */
double complex cacos(double complex z);
float complex cacosf(float complex z);
long double complex cacosl(long double complex z);
double complex casin(double complex z);
float complex casinf(float complex z);
long double complex casinl(long double complex z);
double complex catan(double complex z);
float complex catanf(float complex z);
long double complex catanl(long double complex z);
double complex ccos(double complex z);
float complex ccosf(float complex z);
long double complex ccosl(long double complex z);
double complex csin(double complex z);
float complex csinf(float complex z);
long double complex csinl(long double complex z);
double complex ctan(double complex z);
float complex ctanf(float complex z);
long double complex ctanl(long double complex z);

/*
 * The hyperbolic functions (C17 7.3.6).
 */
double complex cacosh(double complex z);
float complex cacoshf(float complex z);
long double complex cacoshl(long double complex z);
double complex casinh(double complex z);
float complex casinhf(float complex z);
long double complex casinhl(long double complex z);
double complex catanh(double complex z);
float complex catanhf(float complex z);
long double complex catanhl(long double complex z);
double complex ccosh(double complex z);
float complex ccoshf(float complex z);
long double complex ccoshl(long double complex z);
double complex csinh(double complex z);
float complex csinhf(float complex z);
long double complex csinhl(long double complex z);
double complex ctanh(double complex z);
float complex ctanhf(float complex z);
long double complex ctanhl(long double complex z);

/*
 * The exponential and logarithmic functions (C17 7.3.7).
 */
double complex cexp(double complex z);
float complex cexpf(float complex z);
long double complex cexpl(long double complex z);
double complex clog(double complex z);
float complex clogf(float complex z);
long double complex clogl(long double complex z);

/*
 * The power and absolute-value functions (C17 7.3.8).
 */
double cabs(double complex z);
float cabsf(float complex z);
long double cabsl(long double complex z);
double complex cpow(double complex x, double complex y);
float complex cpowf(float complex x, float complex y);
long double complex cpowl(long double complex x, long double complex y);
double complex csqrt(double complex z);
float complex csqrtf(float complex z);
long double complex csqrtl(long double complex z);

/*
 * The manipulation functions (C17 7.3.9).
 */
double carg(double complex z);
float cargf(float complex z);
long double cargl(long double complex z);
double cimag(double complex z);
float cimagf(float complex z);
long double cimagl(long double complex z);
double complex conj(double complex z);
float complex conjf(float complex z);
long double complex conjl(long double complex z);
double complex cproj(double complex z);
float complex cprojf(float complex z);
long double complex cprojl(long double complex z);
double creal(double complex z);
float crealf(float complex z);
long double creall(long double complex z);

#ifdef __cplusplus
}
#endif

#endif

#endif
