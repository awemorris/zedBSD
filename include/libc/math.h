/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_MATH_H
#define LIBC_MATH_H

#include <features.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The names of C90 are always visible.  Those C99 added are visible where
 * __LIBC_C99_VISIBLE is set, so a strict C90 program may use them itself.
 * The float and long double versions (acosf, acosl) of the C90 functions are
 * reserved by C90 as future library directions and stay with them.
 */
#define HUGE_VAL ((double)__builtin_inff())

#define __LIBC_MATH_UNARY(name) \
	double name(double); float name##f(float); long double name##l(long double)
#define __LIBC_MATH_BINARY(name) \
	double name(double, double); float name##f(float, float); \
	long double name##l(long double, long double)

__LIBC_MATH_UNARY(acos);
__LIBC_MATH_UNARY(asin);
__LIBC_MATH_UNARY(atan);
__LIBC_MATH_UNARY(ceil);
__LIBC_MATH_UNARY(cos);
__LIBC_MATH_UNARY(cosh);
__LIBC_MATH_UNARY(exp);
__LIBC_MATH_UNARY(fabs);
__LIBC_MATH_UNARY(floor);
__LIBC_MATH_UNARY(log);
__LIBC_MATH_UNARY(log10);
__LIBC_MATH_UNARY(sin);
__LIBC_MATH_UNARY(sinh);
__LIBC_MATH_UNARY(sqrt);
__LIBC_MATH_UNARY(tan);
__LIBC_MATH_UNARY(tanh);

__LIBC_MATH_BINARY(atan2);
__LIBC_MATH_BINARY(fmod);
__LIBC_MATH_BINARY(pow);

double frexp(double, int *);
float frexpf(float, int *);
long double frexpl(long double, int *);
double ldexp(double, int);
float ldexpf(float, int);
long double ldexpl(long double, int);
double modf(double, double *);
float modff(float, float *);
long double modfl(long double, long double *);

#if __LIBC_C99_VISIBLE

typedef float float_t;
typedef double double_t;

#define INFINITY (__builtin_inff())
#define NAN (__builtin_nanf(""))
#define HUGE_VALF INFINITY
#define HUGE_VALL ((long double)INFINITY)

#define MATH_ERRNO 1
#define MATH_ERREXCEPT 2
#define math_errhandling (MATH_ERRNO | MATH_ERREXCEPT)

#define FP_ILOGBNAN (-1 - 0x7fffffff)
#define FP_ILOGB0 FP_ILOGBNAN
#define FP_NAN 0
#define FP_INFINITE 1
#define FP_ZERO 2
#define FP_SUBNORMAL 3
#define FP_NORMAL 4

int __fpclassify(double);
int __fpclassifyf(float);
int __fpclassifyl(long double);
int __signbit(double);
int __signbitf(float);
int __signbitl(long double);

/*
 * long long is C99.  These names are also shown to the modes that ask for
 * C99's names without C99's language (gnu89, POSIX with -std=c89, C++98),
 * where the diagnostic pragmas keep -pedantic from refusing the type.
 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wlong-long"
#ifdef __clang__
#pragma GCC diagnostic ignored "-Wc++11-long-long"
#endif
typedef long long __libc_llong;
typedef unsigned long long __libc_ullong;
#pragma GCC diagnostic pop

static __inline unsigned int
__kern_float_bits(float value)
{
	union { float value; unsigned int bits; } shape;

	shape.value = value;
	return shape.bits;
}

static __inline __libc_ullong
__kern_double_bits(double value)
{
	union { double value; __libc_ullong bits; } shape;

	shape.value = value;
	return shape.bits;
}

#define fpclassify(x) (sizeof(x) == sizeof(float) ? __fpclassifyf(x) : \
	(sizeof(x) == sizeof(double) ? __fpclassify(x) : __fpclassifyl(x)))
#define isinf(x) (sizeof(x) == sizeof(float) ? \
	((__kern_float_bits(x) & 0x7fffffffU) == 0x7f800000U) : \
	(sizeof(x) == sizeof(double) ? \
	((__kern_double_bits(x) & 0x7fffffffffffffffULL) == \
	0x7ff0000000000000ULL) : __fpclassifyl(x) == FP_INFINITE))
#define isnan(x) (sizeof(x) == sizeof(float) ? \
	((__kern_float_bits(x) & 0x7fffffffU) > 0x7f800000U) : \
	(sizeof(x) == sizeof(double) ? \
	((__kern_double_bits(x) & 0x7fffffffffffffffULL) > \
	0x7ff0000000000000ULL) : __fpclassifyl(x) == FP_NAN))
#define isfinite(x) (sizeof(x) == sizeof(float) ? \
	((__kern_float_bits(x) & 0x7fffffffU) < 0x7f800000U) : \
	(sizeof(x) == sizeof(double) ? \
	((__kern_double_bits(x) & 0x7fffffffffffffffULL) < \
	0x7ff0000000000000ULL) : __fpclassifyl(x) > FP_INFINITE))
#define isnormal(x) (fpclassify(x) == FP_NORMAL)
#define signbit(x) (sizeof(x) == sizeof(float) ? \
	(int)(__kern_float_bits(x) >> 31) : (sizeof(x) == sizeof(double) ? \
	(int)(__kern_double_bits(x) >> 63) : __signbitl(x)))
#define isunordered(x, y) (isnan(x) || isnan(y))
#define isgreater(x, y) (!isunordered((x), (y)) && (x) > (y))
#define isgreaterequal(x, y) (!isunordered((x), (y)) && (x) >= (y))
#define isless(x, y) (!isunordered((x), (y)) && (x) < (y))
#define islessequal(x, y) (!isunordered((x), (y)) && (x) <= (y))
#define islessgreater(x, y) (!isunordered((x), (y)) && (x) != (y))

__LIBC_MATH_UNARY(acosh);
__LIBC_MATH_UNARY(asinh);
__LIBC_MATH_UNARY(atanh);
__LIBC_MATH_UNARY(cbrt);
__LIBC_MATH_UNARY(erf);
__LIBC_MATH_UNARY(erfc);
__LIBC_MATH_UNARY(exp2);
__LIBC_MATH_UNARY(expm1);
__LIBC_MATH_UNARY(lgamma);
__LIBC_MATH_UNARY(log1p);
__LIBC_MATH_UNARY(log2);
__LIBC_MATH_UNARY(logb);
__LIBC_MATH_UNARY(nearbyint);
__LIBC_MATH_UNARY(rint);
__LIBC_MATH_UNARY(round);
__LIBC_MATH_UNARY(tgamma);
__LIBC_MATH_UNARY(trunc);

__LIBC_MATH_BINARY(copysign);
__LIBC_MATH_BINARY(fdim);
__LIBC_MATH_BINARY(fmax);
__LIBC_MATH_BINARY(fmin);
__LIBC_MATH_BINARY(hypot);
__LIBC_MATH_BINARY(nextafter);
__LIBC_MATH_BINARY(remainder);

double fma(double, double, double);
float fmaf(float, float, float);
long double fmal(long double, long double, long double);
int ilogb(double);
int ilogbf(float);
int ilogbl(long double);
__libc_llong llrint(double);
__libc_llong llrintf(float);
__libc_llong llrintl(long double);
__libc_llong llround(double);
__libc_llong llroundf(float);
__libc_llong llroundl(long double);
long lrint(double);
long lrintf(float);
long lrintl(long double);
long lround(double);
long lroundf(float);
long lroundl(long double);
double nan(const char *);
float nanf(const char *);
long double nanl(const char *);
double nexttoward(double, long double);
float nexttowardf(float, long double);
long double nexttowardl(long double, long double);
double remquo(double, double, int *);
float remquof(float, float, int *);
long double remquol(long double, long double, int *);
double scalbln(double, long);
float scalblnf(float, long);
long double scalblnl(long double, long);
double scalbn(double, int);
float scalbnf(float, int);
long double scalbnl(long double, int);

#endif

extern int signgam;

#define M_E        2.71828182845904523536
#define M_LOG2E    1.44269504088896340736
#define M_LOG10E   0.43429448190325182765
#define M_LN2      0.69314718055994530942
#define M_LN10     2.30258509299404568402
#define M_PI       3.14159265358979323846
#define M_PI_2     1.57079632679489661923
#define M_PI_4     0.78539816339744830962
#define M_1_PI     0.31830988618379067154
#define M_2_PI     0.63661977236758134308
#define M_2_SQRTPI 1.12837916709551257390
#define M_SQRT2    1.41421356237309504880
#define M_SQRT1_2  0.70710678118654752440

/* The constants POSIX.1-2024 added to the XSI set. */
#define M_1_SQRTPI 0.56418958354775628695
#define M_EGAMMA   0.57721566490153286061
#define M_PHI      1.61803398874989484820
#define M_SQRT1_3  0.57735026918962576451
#define M_SQRT3    1.73205080756887729353

double j0(double);
double j1(double);
double jn(int, double);
double y0(double);
double y1(double);
double yn(int, double);
float j0f(float);
float j1f(float);
float jnf(int, float);
float y0f(float);
float y1f(float);
float ynf(int, float);

#undef __LIBC_MATH_UNARY
#undef __LIBC_MATH_BINARY

#ifdef __cplusplus
}
#endif

#endif
