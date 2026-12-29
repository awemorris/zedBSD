/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The functions of long double whose result the standards fix exactly, on
 * encodings instead of long double values.
 *
 * src/libc/math/long-double.c defines the functions a program calls.  Each
 * one turns its arguments into encodings, reads the rounding direction when
 * its result depends on it, calls one function of this file, and turns the
 * result back.  The format and the direction are arguments, so one host can
 * run the code for both formats and all directions.
 *
 * Rules every function here follows, unless its comment says otherwise:
 * - format is &zfp_x87_extended or &zfp_binary128, and an encoding belongs to
 *   it; mode is one of the first four ZFP_ROUND_ values;
 * - a NaN operand is handled first, by __libm_ld_propagate: a signaling NaN
 *   or an INVALID encoding raises FE_INVALID and leaves errno alone;
 * - a domain error sets errno to EDOM and raises FE_INVALID, and a pole sets
 *   ERANGE and raises FE_DIVBYZERO (C17 7.12.1);
 * - a rounded result that overflows, or that is tiny and inexact, sets errno
 *   to ERANGE; errno is never set to 0, and never changed on success;
 * - only the exceptions the comment names are raised.
 *
 * A NaN result that no operand gave is zfp_quiet_nan with sign 0.
 */

#ifndef LIBC_MATH_LONG_DOUBLE_CORE_H
#define LIBC_MATH_LONG_DOUBLE_CORE_H

#include <stdint.h>

#include "src/libc/math/math-fenv.h"
#include "src/libc/fpformat.h"

/*
 * What the files share: long-double-support.c.
 */

/* Reports a domain error (EDOM, FE_INVALID) and returns the NaN that stands for it. */
ZFP_HIDDEN struct zfp_bits __libm_ld_invalid(const struct zfp_format *format);

/* Reports a pole (ERANGE, FE_DIVBYZERO) and returns the infinity of the sign. */
ZFP_HIDDEN struct zfp_bits __libm_ld_pole(const struct zfp_format *format, unsigned int sign);

/*
 * Handles the NaN operands of a function.
 *
 * operands holds count encodings (1 to 3) in the order of the arguments.
 * Returns 0, without touching *result, when none is a NaN or INVALID.
 * Otherwise returns 1 and stores the result of the function: the first such
 * operand, made quiet with its sign and payload kept, or the default NaN when
 * that operand is INVALID.  FE_INVALID is raised, once, when any operand is a
 * signaling NaN or INVALID.  errno is not changed.
 */
ZFP_HIDDEN int __libm_ld_propagate(const struct zfp_format *format, const struct zfp_bits *operands, unsigned int count, struct zfp_bits *result);

/*
 * Rounds an exact value with zfp_round_pack, whose arguments it takes, and
 * sets errno to ERANGE when the status has ZFP_OVERFLOW or ZFP_UNDERFLOW.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_finish(const struct zfp_format *format, int mode, unsigned int sign, int64_t scale, const struct zfp_wide *wide, int sticky);

/*
 * Classification, signs, exponents and neighbours: long-double-classify.c.
 */

/*
 * Classifies an encoding as FP_NAN, FP_INFINITE, FP_ZERO, FP_SUBNORMAL or
 * FP_NORMAL.  INVALID is FP_NAN and a pseudo-denormal is FP_NORMAL.  Raises
 * nothing, for a signaling NaN either.  (C17 7.12.3.1, F.3.)
 */
ZFP_HIDDEN int __libm_ld_fpclassify(const struct zfp_format *format, struct zfp_bits x);

/*
 * The sign bit of any encoding as 0 or 1; x with sign bit 0; x with the sign
 * bit of y.  They only move that one bit, for NaN and INVALID operands too,
 * and raise nothing.  (IEEE 754-2019 5.5.1.)
 */
ZFP_HIDDEN unsigned int __libm_ld_signbit(const struct zfp_format *format, struct zfp_bits x);
ZFP_HIDDEN struct zfp_bits __libm_ld_fabs(const struct zfp_format *format, struct zfp_bits x);
ZFP_HIDDEN struct zfp_bits __libm_ld_copysign(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y);

/*
 * frexp (C17 7.12.6.4): returns f with 1/2 <= |f| < 1 and x = f * 2^*exponent,
 * exactly.  A zero, an infinity and a NaN operand give *exponent 0; a zero and
 * an infinity are returned as they are.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_frexp(const struct zfp_format *format, struct zfp_bits x, int *exponent);

/*
 * logb (C17 7.12.6.11, F.10.3.11): the exponent of x as a value of the format,
 * the true one for a subnormal x.  An infinity gives +infinity, and a zero is
 * a pole with the result -infinity.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_logb(const struct zfp_format *format, struct zfp_bits x);

/*
 * ilogb (C17 7.12.6.5): the same exponent as an int.  A zero gives FP_ILOGB0,
 * an infinity INT_MAX, and a NaN or INVALID FP_ILOGBNAN; all of them are
 * domain errors (EDOM and FE_INVALID), a quiet NaN included.
 */
ZFP_HIDDEN int __libm_ld_ilogb(const struct zfp_format *format, struct zfp_bits x);

/*
 * ldexp, scalbn and scalbln (C17 7.12.6.6, 7.12.6.13): x * 2^n rounded once
 * in the direction mode.  n may be any value.  A zero and an infinity are
 * returned as they are.  Overflow and underflow as __libm_ld_finish.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_scale(const struct zfp_format *format, int mode, struct zfp_bits x, int64_t n);

/*
 * modf (C17 7.12.6.12): stores x truncated to an integral value in *integral
 * and returns the rest.  Both are exact and both have the sign of x, when they
 * are zeros too.  An infinity gives itself and a zero of its sign; a NaN
 * operand gives the NaN result in both.  Raises nothing else.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_modf(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits *integral);

/*
 * fmax and fmin (C17 7.12.12.2, 7.12.12.3, F.10.9.2): the larger or the
 * smaller value.  When exactly one operand is a NaN or INVALID the other one
 * is the result; when both are, __libm_ld_propagate decides.  FE_INVALID is
 * raised when an operand is a signaling NaN or INVALID.  Of two zeros the
 * larger is +0 and the smaller -0 when one of each is given.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_maximum(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y);
ZFP_HIDDEN struct zfp_bits __libm_ld_minimum(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y);

/*
 * nextafter and nexttoward (C17 7.12.11.3, 7.12.11.4, F.10.8.3): the
 * neighbour of x in the direction of y, and y itself when they are equal.
 *
 * The rounding direction has no part in it: past the largest finite value the
 * result is the infinity itself.  That case raises FE_OVERFLOW | FE_INEXACT
 * and sets ERANGE; a subnormal or zero result of a step raises FE_UNDERFLOW |
 * FE_INEXACT and sets ERANGE.  An x87 result never is a pseudo-denormal.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_next(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y);

/*
 * Rounding to integers: long-double-round.c.
 */

/*
 * Rounds x to an integral value of the format, in the direction mode, which
 * may be ZFP_ROUND_NEAREST_AWAY here (C17 7.12.9, F.10.6).
 *
 * The sign of x is kept, in a zero result too.  FE_INEXACT is raised only when
 * raise_inexact is not 0 and the result differs from x.  A value with no
 * fraction and an infinity are returned as they are.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_round_integral(const struct zfp_format *format, int mode, struct zfp_bits x, int raise_inexact);

/*
 * Rounds x to an int64_t in the direction mode, which may be
 * ZFP_ROUND_NEAREST_AWAY (lrint, llrint, lround, llround).
 *
 * The rounded value decides whether it fits.  One that does not, an infinity,
 * a NaN and an INVALID operand are domain errors (EDOM and FE_INVALID only)
 * and give INT64_MIN.  FE_INEXACT is raised only when raise_inexact is not 0,
 * the value fits, and it differs from x.  (C17 7.12.9.5, 7.12.9.7, F.10.6.5.)
 */
ZFP_HIDDEN int64_t __libm_ld_to_int64(const struct zfp_format *format, int mode, struct zfp_bits x, int raise_inexact);

/*
 * Remainders, all exact: long-double-remainder.c.
 */

/*
 * fmod (C17 7.12.10.1, F.10.7.1): x - n * y with n = x / y cut to an integer.
 * The result has the sign of x, when it is a zero too.  An infinite x or a zero
 * y is a domain error; a finite x with an infinite y is returned as it is.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_fmod(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y);

/*
 * remainder and remquo (C17 7.12.10.2, 7.12.10.3, F.10.7.2): x - n * y with n
 * the integer nearest to x / y, the even one of two.  The rounding direction
 * has no part in it.  A zero result has the sign of x.
 *
 * *quotient receives the low 31 bits of |n| with the sign of x / y, and 0 for
 * a NaN operand and a domain error.  Special operands are as for fmod.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_remquo(const struct zfp_format *format, struct zfp_bits x, struct zfp_bits y, int *quotient);

/*
 * Arithmetic rounded once: long-double-arith.c.
 */

/*
 * fma (C17 7.12.13.1, F.10.10.1): x * y + z rounded once in the direction mode.
 *
 * An infinity times a zero, and an infinite product with an infinite z of the
 * other sign, are domain errors.  (A NaN z with an infinity times a zero is
 * only the NaN: __libm_ld_propagate has handled it.)  A sum that is exactly 0
 * is -0 when both terms are negative (or zeros with a sign bit), +0 when both
 * are positive, and otherwise -0 in the direction DOWNWARD and +0 in the
 * others (IEEE 754-2019 6.3).  A product that is not 0 but rounds to 0 keeps
 * its sign.  Overflow and underflow as __libm_ld_finish.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_fma(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits y, struct zfp_bits z);

/*
 * sqrt (C17 7.12.7.5, F.10.4.5): the square root rounded once in the direction
 * mode, which is the correctly rounded one.  -0 is -0, +infinity is +infinity,
 * and any other negative x is a domain error.  FE_INEXACT when it is inexact.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_sqrt(const struct zfp_format *format, int mode, struct zfp_bits x);

/*
 * fdim (C17 7.12.12.1): x - y rounded once in the direction mode when x > y,
 * and +0 otherwise, for two equal infinities as well.  Overflow and underflow
 * as __libm_ld_finish.
 */
ZFP_HIDDEN struct zfp_bits __libm_ld_fdim(const struct zfp_format *format, int mode, struct zfp_bits x, struct zfp_bits y);

#endif
