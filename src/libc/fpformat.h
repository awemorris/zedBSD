/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The binary floating-point formats of the C library, and the one place that
 * rounds a value into one of them.
 *
 * The conversions between text and numbers and the exact functions of long
 * double work on integers only.  They take a value apart with zfp_unpack,
 * compute with the limb arithmetic below, and give the exact result to
 * zfp_round_pack, which rounds once in the requested direction.  No
 * floating-point arithmetic is done here, so the code is the same for every
 * target, and the format is an argument: a host whose long double is the x87
 * format can run the binary128 code as well.
 *
 * The rounding direction is an argument everywhere.  Only the functions a
 * program calls read the direction of the floating-point environment, once
 * per call, with zfp_current_round.
 *
 * Conventions:
 * - a limb array holds an unsigned integer, least significant limb first;
 * - an exponent is the weight of a bit: exponent e means 2^e, unbiased;
 * - P is the precision of a format, emin and emax its exponent range, and
 *   ulp the weight of the last bit a result keeps;
 * - no shift by the width of its operand and no signed overflow is done, for
 *   any input, and every function ends for any input.
 */

#ifndef LIBC_FPFORMAT_H
#define LIBC_FPFORMAT_H

#include <float.h>
#include <stdint.h>

/*
 * The functions are external because several files share them, so their
 * object symbols are put into the reserved namespace: a program may define a
 * function with one of the plain names.
 */
#define zfp_binary32 __zedbsd_zfp_binary32
#define zfp_binary64 __zedbsd_zfp_binary64
#define zfp_x87_extended __zedbsd_zfp_x87_extended
#define zfp_binary128 __zedbsd_zfp_binary128
#define zfp_round_increment __zedbsd_zfp_round_increment
#define zfp_current_round __zedbsd_zfp_current_round
#define zfp_unpack __zedbsd_zfp_unpack
#define zfp_round_pack __zedbsd_zfp_round_pack
#define zfp_zero __zedbsd_zfp_zero
#define zfp_infinity __zedbsd_zfp_infinity
#define zfp_maximum __zedbsd_zfp_maximum
#define zfp_smallest __zedbsd_zfp_smallest
#define zfp_quiet_nan __zedbsd_zfp_quiet_nan
#define zfp_limbs_clear __zedbsd_zfp_limbs_clear
#define zfp_limbs_bit_length __zedbsd_zfp_limbs_bit_length
#define zfp_limbs_compare __zedbsd_zfp_limbs_compare
#define zfp_limbs_add __zedbsd_zfp_limbs_add
#define zfp_limbs_subtract __zedbsd_zfp_limbs_subtract
#define zfp_limbs_shift_left __zedbsd_zfp_limbs_shift_left
#define zfp_limbs_shift_right __zedbsd_zfp_limbs_shift_right
#define zfp_limbs_multiply __zedbsd_zfp_limbs_multiply

/* Keeps the shared functions out of the dynamic symbol table of the C library. */
#define ZFP_HIDDEN __attribute__((visibility("hidden")))

/*
 * The rounding directions.
 *
 * The first four are those of IEEE 754-2019 4.3 that the environment can
 * select; the values are fixed because the tests and the environment share
 * them.  ZFP_ROUND_NEAREST_AWAY (roundTiesToAway) is only for rounding to an
 * integral value (round and lround); zfp_round_pack does not take it and the
 * environment never selects it.
 */
#define ZFP_ROUND_NEAREST 0
#define ZFP_ROUND_TOWARDZERO 1
#define ZFP_ROUND_DOWNWARD 2
#define ZFP_ROUND_UPWARD 3
#define ZFP_ROUND_NEAREST_AWAY 4

/*
 * What the bits dropped by a rounding are worth, compared with one half of
 * the last bit kept.
 */
#define ZFP_REST_ZERO 0
#define ZFP_REST_BELOW_HALF 1
#define ZFP_REST_HALF 2
#define ZFP_REST_ABOVE_HALF 3

/* What zfp_round_pack reports: a set of these bits, 0 for an exact result. */
#define ZFP_INEXACT 1U
#define ZFP_OVERFLOW 2U
#define ZFP_UNDERFLOW 4U

/* The limbs of a significand of any format, and of the widest exact value. */
#define ZFP_SIGNIFICAND_LIMBS 2U
#define ZFP_WIDE_LIMBS 4U

/*
 * The parameters of one floating-point format.
 *
 * The four instances are constants of the library; a format is always passed
 * as a pointer to one of them.
 */
struct zfp_format {
	/* P: the bits of a normal significand, the leading 1 included. */
	unsigned int precision;

	/* The bits of the exponent field. */
	unsigned int exponent_bits;

	/* The exponent of the leading bit of the smallest normal value. */
	int min_exponent;

	/* The exponent of the leading bit of the largest finite value. */
	int max_exponent;

	/* Nonzero when the leading bit is stored, as only the x87 format does. */
	int explicit_integer_bit;
};

/*
 * The encoding of one value.
 *
 * binary32 and binary64 are the low bits of low, with high 0.  The x87
 * format has its 64-bit significand in low and the sign and the exponent
 * field in bits 15 to 0 of high, with the other bits of high 0.  binary128 is
 * split in halves, the sign at bit 63 of high.  An instance is a plain value.
 */
struct zfp_bits {
	uint64_t high;
	uint64_t low;
};

/* What kind of value an encoding is. */
enum zfp_kind {
	ZFP_KIND_ZERO,
	ZFP_KIND_SUBNORMAL,
	ZFP_KIND_NORMAL,
	ZFP_KIND_INFINITE,
	ZFP_KIND_NAN,

	/* An x87 encoding the processor refuses: see zfp_unpack. */
	ZFP_KIND_INVALID
};

/*
 * One value taken apart.
 *
 * For SUBNORMAL and NORMAL the magnitude is
 * significand * 2^(exponent - (P - 1)) with bit P - 1 of significand set, so
 * a subnormal value has been shifted up and every caller sees one shape.
 * For the other kinds exponent and significand are 0.
 */
struct zfp_unpacked {
	enum zfp_kind kind;

	/* 1 for a negative value; a zero, an infinity and a NaN have a sign too. */
	unsigned int sign;

	/* For NAN only: 1 when it is quiet, 0 when it is signaling. */
	int quiet;

	/* The weight of the leading bit of the significand. */
	int exponent;

	/* The significand, least significant limb first. */
	uint64_t significand[ZFP_SIGNIFICAND_LIMBS];
};

/*
 * The integer part of an exact value on its way to zfp_round_pack, least
 * significant limb first.
 */
struct zfp_wide {
	uint64_t limb[ZFP_WIDE_LIMBS];
};

/*
 * The formats: P, exponent bits, emin, emax, stored leading bit.
 *
 * Values referenced: IEEE 754-2019 table 3.5 (binary32, binary64, binary128);
 * Intel SDM volume 1, 4.2.2 (double extended precision).
 */
ZFP_HIDDEN extern const struct zfp_format zfp_binary32;
ZFP_HIDDEN extern const struct zfp_format zfp_binary64;
ZFP_HIDDEN extern const struct zfp_format zfp_x87_extended;
ZFP_HIDDEN extern const struct zfp_format zfp_binary128;

/* The format of the target's long double. */
#if LDBL_MANT_DIG == 64
#define ZFP_LONG_DOUBLE (&zfp_x87_extended)
#elif LDBL_MANT_DIG == 113
#define ZFP_LONG_DOUBLE (&zfp_binary128)
#elif LDBL_MANT_DIG == 53
#define ZFP_LONG_DOUBLE (&zfp_binary64)
#else
#error "fpformat.h: unknown long double form"
#endif

/*
 * Reports whether a rounding adds one to the magnitude it keeps.
 *
 * mode is a ZFP_ROUND_ value, sign is 1 for a negative value, rest is a
 * ZFP_REST_ value, and last_odd is nonzero when the last bit (or digit) kept
 * is odd.  Returns 1 to add one and 0 to drop the rest:
 *   NEAREST       rest is ABOVE_HALF, or HALF with last_odd
 *   NEAREST_AWAY  rest is HALF or ABOVE_HALF
 *   TOWARDZERO    never
 *   DOWNWARD      rest is not ZERO and sign is 1
 *   UPWARD        rest is not ZERO and sign is 0
 * Any other mode is taken as NEAREST.  (IEEE 754-2019 4.3.1, 4.3.2.)
 */
ZFP_HIDDEN int zfp_round_increment(int mode, unsigned int sign, int rest, int last_odd);

/*
 * Reads the rounding direction of the floating-point environment.
 *
 * Calls fegetround once and returns one of the first four ZFP_ROUND_ values.
 * A direction <fenv.h> does not define on this target, or any value that is
 * not known, is ZFP_ROUND_NEAREST.
 */
ZFP_HIDDEN int zfp_current_round(void);

/*
 * Takes an encoding apart.  It raises no exception and does not change errno.
 *
 * The x87 format has encodings with a wrong leading bit J (Intel SDM volume
 * 1, table 8-3); the kinds of all of them are:
 *   field 0x7fff, J 1, fraction 0      INFINITE
 *   field 0x7fff, J 1, fraction not 0  NAN, quiet when bit 62 is set
 *   field 0x7fff, J 0                  INVALID (pseudo-infinity, pseudo-NaN)
 *   field 1 to 0x7ffe, J 1             NORMAL
 *   field 1 to 0x7ffe, J 0             INVALID (unnormal, a zero one too)
 *   field 0, J 1                       NORMAL with exponent emin
 *                                      (pseudo-denormal, read as its value)
 *   field 0, J 0, fraction not 0       SUBNORMAL
 *   field 0, significand 0             ZERO
 * In the other formats a NaN is quiet when the top bit of its fraction is
 * set, and INVALID does not occur.
 */
ZFP_HIDDEN void zfp_unpack(const struct zfp_format *format, struct zfp_bits bits, struct zfp_unpacked *unpacked);

/*
 * Rounds an exact value once into a format.
 *
 * The magnitude is (wide + d) * 2^scale, where d is 0 when sticky is 0 and
 * some number in (0, 1) when it is not; sign is 1 for a negative value.
 * scale may be anything within 2^60 of 0.  A wide of 0 needs sticky 0 and
 * gives the zero of the sign.
 *
 * With sticky nonzero the caller promises that the rounding does not depend
 * on more of d than that it is not 0: either wide has at least P + 2
 * significant bits, or its leading bit weighs less than 2^(emin - 1) and
 * scale is at most emin - P.
 *
 * mode is one of the first four ZFP_ROUND_ values.  The result when the range
 * is left (IEEE 754-2019 7.4, 7.5), with MAX the largest finite value and
 * MIN the smallest subnormal one:
 *                       NEAREST     TOWARDZERO  UPWARD    DOWNWARD
 *   overflow, positive  +infinity   +MAX        +infinity +MAX
 *   overflow, negative  -infinity   -MAX        -MAX      -infinity
 *   between 0 and MIN   +0 or +MIN  +0          +MIN      +0
 *   between -MIN and 0  -0 or -MIN  -0          -0        -MIN
 * (NEAREST gives MIN above one half of MIN, and 0 at one half and below.)
 *
 * *status receives:
 *   ZFP_OVERFLOW | ZFP_INEXACT when the value rounded to P bits with an
 *     unlimited exponent range is 2^(emax + 1) or more;
 *   ZFP_UNDERFLOW | ZFP_INEXACT when the result is inexact and that same
 *     value, rounded in the direction mode, is below 2^emin (tininess after
 *     rounding, for every target);
 *   ZFP_INEXACT when the result only differs from the exact value;
 *   0 when it is exact, an exact subnormal value included.
 * The same exceptions are raised with one feraiseexcept call, which is not
 * made for 0.  errno is not changed: the callers set it.
 *
 * The x87 result has J 1 for a normal value and J 0 for a subnormal one; a
 * subnormal value that rounds up to 2^emin has field 1.
 */
ZFP_HIDDEN struct zfp_bits zfp_round_pack(const struct zfp_format *format, int mode, unsigned int sign, int64_t scale, const struct zfp_wide *wide, int sticky, unsigned int *status);

/*
 * The special values of a format with a sign (0 or 1).  None raises an
 * exception.  zfp_smallest is the smallest subnormal value; zfp_quiet_nan has
 * only the quiet bit of the fraction set (and J in the x87 format).
 */
ZFP_HIDDEN struct zfp_bits zfp_zero(const struct zfp_format *format, unsigned int sign);
ZFP_HIDDEN struct zfp_bits zfp_infinity(const struct zfp_format *format, unsigned int sign);
ZFP_HIDDEN struct zfp_bits zfp_maximum(const struct zfp_format *format, unsigned int sign);
ZFP_HIDDEN struct zfp_bits zfp_smallest(const struct zfp_format *format, unsigned int sign);
ZFP_HIDDEN struct zfp_bits zfp_quiet_nan(const struct zfp_format *format, unsigned int sign);

/*
 * Unsigned integers of count limbs, least significant limb first.
 *
 * count is 1 to 8.  Two operands of one call have the same count and may be
 * the same array, except in zfp_limbs_multiply.
 */

/* Sets every limb to 0. */
ZFP_HIDDEN void zfp_limbs_clear(uint64_t *limbs, unsigned int count);

/* Returns the number of bits up to the highest one that is set, 0 for the value 0. */
ZFP_HIDDEN unsigned int zfp_limbs_bit_length(const uint64_t *limbs, unsigned int count);

/* Returns -1, 0 or 1 as left is less than, equal to or greater than right. */
ZFP_HIDDEN int zfp_limbs_compare(const uint64_t *left, const uint64_t *right, unsigned int count);

/* Adds addend to sum and returns the carry out of the top limb, 0 or 1. */
ZFP_HIDDEN unsigned int zfp_limbs_add(uint64_t *sum, const uint64_t *addend, unsigned int count);

/* Takes subtrahend away from difference and returns the borrow, 0 or 1. */
ZFP_HIDDEN unsigned int zfp_limbs_subtract(uint64_t *difference, const uint64_t *subtrahend, unsigned int count);

/*
 * Shifts left by any distance, 0 and the whole width or more included.  Bits
 * past the top are lost: the callers know that there are none.
 */
ZFP_HIDDEN void zfp_limbs_shift_left(uint64_t *limbs, unsigned int count, unsigned int distance);

/*
 * Shifts right by any distance, 0 and the whole width or more included.
 * Returns 1 when a bit that was set has been shifted out, and 0 otherwise.
 */
ZFP_HIDDEN int zfp_limbs_shift_right(uint64_t *limbs, unsigned int count, unsigned int distance);

/*
 * Multiplies two integers of count limbs (1 to 4) into a product of 2 * count
 * limbs, exactly.  product overlaps neither factor.
 */
ZFP_HIDDEN void zfp_limbs_multiply(uint64_t *product, const uint64_t *left, const uint64_t *right, unsigned int count);

#if LDBL_MANT_DIG != 53
/*
 * One long double value seen both as a number and as two 64-bit words.
 *
 * Reading the member that was not written is how the library reaches the
 * bits, as it does for double; the compilers of every target define that
 * access.  The x87 format is only used by a little-endian target.
 */
union zfp_long_double_shape {
	long double value;
	uint64_t word[2];
};

/* Which word of the storage is the high half of the encoding. */
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define ZFP_HIGH_WORD 1
#define ZFP_LOW_WORD 0
#else
#if LDBL_MANT_DIG == 64
#error "fpformat.h: the x87 format is read little-endian"
#endif
#define ZFP_HIGH_WORD 0
#define ZFP_LOW_WORD 1
#endif

/*
 * Returns the encoding of a long double.
 *
 * It only copies bits: no exception is raised, for a signaling NaN either.
 */
static __inline struct zfp_bits
zfp_from_long_double(
	long double value)
{
	union zfp_long_double_shape shape;
	struct zfp_bits bits;

	/* Stores the value into the shared storage. */
	shape.value = value;
	bits.high = shape.word[ZFP_HIGH_WORD];
	bits.low = shape.word[ZFP_LOW_WORD];

	/* The x87 value fills ten bytes, and what the other six hold is unknown. */
#if LDBL_MANT_DIG == 64
	bits.high &= 0xffffU;
#endif

	/* Succeeded: the encoding. */
	return bits;
}

/*
 * Returns the long double of an encoding, whose padding bytes are 0.
 */
static __inline long double
zfp_to_long_double(
	struct zfp_bits bits)
{
	union zfp_long_double_shape shape;

	/* Stores the encoding into the shared storage. */
	shape.word[ZFP_HIGH_WORD] = bits.high;
	shape.word[ZFP_LOW_WORD] = bits.low;

	/* The value is the other view of the same storage. */
	return shape.value;
}
#endif

#endif
