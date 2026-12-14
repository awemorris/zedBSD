/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ISO C type-generic math header (C17 7.25).
 *
 * Each macro chooses the <math.h> or <complex.h> function by the types of
 * its generic arguments with a generic selection, then calls the chosen
 * function, so every argument is evaluated once.  The zedBSD C compiler
 * takes _Generic, a reserved spelling, in its C99 mode too, so the macros
 * are there whenever <complex.h> gives its names.
 */

#ifndef LIBC_TGMATH_H
#define LIBC_TGMATH_H

#include <math.h>
#include <complex.h>

#if __LIBC_C99_VISIBLE && \
    (!defined(__ZEDBSD_CC__) || \
    (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L))

/*
 * The generic selection.  Other compilers know _Generic before C11 only
 * as an extension and warn about it in a pedantic C99 mode, even where a
 * macro of this header puts it into the program; __extension__ quiets
 * that.  The zedBSD C compiler takes the spelling without a warning.
 */
#if defined(__ZEDBSD_CC__)
#define __TG_GENERIC	_Generic
#else
#define __TG_GENERIC	__extension__ _Generic
#endif

/*
 * The type one generic argument asks for (C17 7.25p3), as a zero of that
 * type: long double, float and the complex types stand for themselves,
 * and double and every integer type ask for double.  Adding the zeros of
 * several arguments gives the type the call asks for: the usual arithmetic
 * conversions pick the widest real type and keep a complex one complex.
 * The operand of a generic selection is not evaluated, so neither is the
 * argument here.
 */
#define __TG_TYPE(x) __TG_GENERIC((x), \
	float: 0.0f, \
	long double: 0.0L, \
	float _Complex: (float _Complex)0, \
	double _Complex: (double _Complex)0, \
	long double _Complex: (long double _Complex)0, \
	default: 0.0)

/*
 * The function a real-only macro calls (C17 7.25p5).  A complex argument
 * matches no association, so the use is refused instead of being given
 * undefined behavior.
 */
#define __TG_REAL(type, fn) __TG_GENERIC(type, \
	float: fn##f, \
	double: fn, \
	long double: fn##l)

/*
 * The function a macro for a <math.h> function with a c-prefixed
 * <complex.h> counterpart calls (C17 7.25p4).
 */
#define __TG_BOTH(type, fn) __TG_GENERIC(type, \
	float: fn##f, \
	double: fn, \
	long double: fn##l, \
	float _Complex: c##fn##f, \
	double _Complex: c##fn, \
	long double _Complex: c##fn##l)

/*
 * The function a macro for a <complex.h>-only function calls (C17
 * 7.25p6): a real argument calls the complex function of its real type.
 */
#define __TG_COMPLEX(type, fn) __TG_GENERIC(type, \
	float: fn##f, \
	double: fn, \
	long double: fn##l, \
	float _Complex: fn##f, \
	double _Complex: fn, \
	long double _Complex: fn##l)

/*
 * The macros that have a real and a complex function.  The complex
 * counterpart of fabs is cabs.
 */
#define acos(x)		(__TG_BOTH(__TG_TYPE(x), acos)(x))
#define asin(x)		(__TG_BOTH(__TG_TYPE(x), asin)(x))
#define atan(x)		(__TG_BOTH(__TG_TYPE(x), atan)(x))
#define acosh(x)	(__TG_BOTH(__TG_TYPE(x), acosh)(x))
#define asinh(x)	(__TG_BOTH(__TG_TYPE(x), asinh)(x))
#define atanh(x)	(__TG_BOTH(__TG_TYPE(x), atanh)(x))
#define cos(x)		(__TG_BOTH(__TG_TYPE(x), cos)(x))
#define sin(x)		(__TG_BOTH(__TG_TYPE(x), sin)(x))
#define tan(x)		(__TG_BOTH(__TG_TYPE(x), tan)(x))
#define cosh(x)		(__TG_BOTH(__TG_TYPE(x), cosh)(x))
#define sinh(x)		(__TG_BOTH(__TG_TYPE(x), sinh)(x))
#define tanh(x)		(__TG_BOTH(__TG_TYPE(x), tanh)(x))
#define exp(x)		(__TG_BOTH(__TG_TYPE(x), exp)(x))
#define log(x)		(__TG_BOTH(__TG_TYPE(x), log)(x))
#define pow(x, y)	(__TG_BOTH(__TG_TYPE(x) + __TG_TYPE(y), pow)((x), (y)))
#define sqrt(x)		(__TG_BOTH(__TG_TYPE(x), sqrt)(x))
#define fabs(x)		(__TG_GENERIC(__TG_TYPE(x), \
	float: fabsf, \
	double: fabs, \
	long double: fabsl, \
	float _Complex: cabsf, \
	double _Complex: cabs, \
	long double _Complex: cabsl)(x))

/*
 * The macros that have only a real function.  Only the parameters of type
 * double are generic: the int, long, long double and pointer parameters
 * of frexp, ldexp, nexttoward, remquo, scalbn and scalbln are not.
 */
#define atan2(y, x)	(__TG_REAL(__TG_TYPE(y) + __TG_TYPE(x), atan2)((y), (x)))
#define cbrt(x)		(__TG_REAL(__TG_TYPE(x), cbrt)(x))
#define ceil(x)		(__TG_REAL(__TG_TYPE(x), ceil)(x))
#define copysign(x, y)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y), copysign)((x), (y)))
#define erf(x)		(__TG_REAL(__TG_TYPE(x), erf)(x))
#define erfc(x)		(__TG_REAL(__TG_TYPE(x), erfc)(x))
#define exp2(x)		(__TG_REAL(__TG_TYPE(x), exp2)(x))
#define expm1(x)	(__TG_REAL(__TG_TYPE(x), expm1)(x))
#define fdim(x, y)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y), fdim)((x), (y)))
#define floor(x)	(__TG_REAL(__TG_TYPE(x), floor)(x))
#define fma(x, y, z)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y) + __TG_TYPE(z), fma)((x), (y), (z)))
#define fmax(x, y)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y), fmax)((x), (y)))
#define fmin(x, y)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y), fmin)((x), (y)))
#define fmod(x, y)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y), fmod)((x), (y)))
#define frexp(x, e)	(__TG_REAL(__TG_TYPE(x), frexp)((x), (e)))
#define hypot(x, y)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y), hypot)((x), (y)))
#define ilogb(x)	(__TG_REAL(__TG_TYPE(x), ilogb)(x))
#define ldexp(x, e)	(__TG_REAL(__TG_TYPE(x), ldexp)((x), (e)))
#define lgamma(x)	(__TG_REAL(__TG_TYPE(x), lgamma)(x))
#define llrint(x)	(__TG_REAL(__TG_TYPE(x), llrint)(x))
#define llround(x)	(__TG_REAL(__TG_TYPE(x), llround)(x))
#define log10(x)	(__TG_REAL(__TG_TYPE(x), log10)(x))
#define log1p(x)	(__TG_REAL(__TG_TYPE(x), log1p)(x))
#define log2(x)		(__TG_REAL(__TG_TYPE(x), log2)(x))
#define logb(x)		(__TG_REAL(__TG_TYPE(x), logb)(x))
#define lrint(x)	(__TG_REAL(__TG_TYPE(x), lrint)(x))
#define lround(x)	(__TG_REAL(__TG_TYPE(x), lround)(x))
#define nearbyint(x)	(__TG_REAL(__TG_TYPE(x), nearbyint)(x))
#define nextafter(x, y)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y), nextafter)((x), (y)))
#define nexttoward(x, y) (__TG_REAL(__TG_TYPE(x), nexttoward)((x), (y)))
#define remainder(x, y)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y), remainder)((x), (y)))
#define remquo(x, y, q)	(__TG_REAL(__TG_TYPE(x) + __TG_TYPE(y), remquo)((x), (y), (q)))
#define rint(x)		(__TG_REAL(__TG_TYPE(x), rint)(x))
#define round(x)	(__TG_REAL(__TG_TYPE(x), round)(x))
#define scalbn(x, n)	(__TG_REAL(__TG_TYPE(x), scalbn)((x), (n)))
#define scalbln(x, n)	(__TG_REAL(__TG_TYPE(x), scalbln)((x), (n)))
#define tgamma(x)	(__TG_REAL(__TG_TYPE(x), tgamma)(x))
#define trunc(x)	(__TG_REAL(__TG_TYPE(x), trunc)(x))

/*
 * The macros that have only a complex function.
 */
#define carg(x)		(__TG_COMPLEX(__TG_TYPE(x), carg)(x))
#define cimag(x)	(__TG_COMPLEX(__TG_TYPE(x), cimag)(x))
#define conj(x)		(__TG_COMPLEX(__TG_TYPE(x), conj)(x))
#define cproj(x)	(__TG_COMPLEX(__TG_TYPE(x), cproj)(x))
#define creal(x)	(__TG_COMPLEX(__TG_TYPE(x), creal)(x))

#endif

#endif
