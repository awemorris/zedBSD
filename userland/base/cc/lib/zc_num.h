/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exact arithmetic for constant work: fixed-width two's-complement integers,
 * and floating-point values in a format-independent form with conversion,
 * the four operations and comparison in four formats (binary32, binary64,
 * x87 extended, binary128).  Everything is computed in software, so the
 * results do not depend on the host's floating-point unit.
 */

#ifndef ZCC_LIB_ZC_NUM_H
#define ZCC_LIB_ZC_NUM_H

#include <stddef.h>
#include <stdint.h>

/*
 * Integers
 */

/*
 * What an integer operation found besides its wrapped result.
 */
enum zc_int_status {
	ZC_INT_OK,
	ZC_INT_OVERFLOW,	/* signed result outside the width: undefined in C90 */
	ZC_INT_DIVIDE_BY_ZERO,
	ZC_INT_BAD_SHIFT	/* count negative or >= width: undefined in C90 */
};

/*
 * The binary integer operations of constant folding.
 */
enum zc_int_op {
	ZC_INT_ADD, ZC_INT_SUB, ZC_INT_MUL, ZC_INT_DIV, ZC_INT_REM,
	ZC_INT_AND, ZC_INT_OR, ZC_INT_XOR, ZC_INT_SHL, ZC_INT_SHR
};

/*
 * Truncates value to width bits, then sign- or zero-extends it to 64.
 *
 * width is 1 to 64 (others are an internal error).
 */
uint64_t zc_int_wrap(uint64_t value, unsigned width, int is_signed);

/*
 * Computes left op right at width bits and stores the wrapped result.
 *
 * left and right are already wrapped at width (an internal error
 * otherwise).  Unsigned addition, subtraction and multiplication wrap; a
 * signed result outside the width is ZC_INT_OVERFLOW.  Division truncates
 * toward zero and the remainder satisfies left == quotient * right +
 * remainder; dividing by 0 is ZC_INT_DIVIDE_BY_ZERO with result 0, and the
 * most negative value divided by -1 is ZC_INT_OVERFLOW.  A shift count
 * (taken as unsigned) of width or more is ZC_INT_BAD_SHIFT; a signed right
 * shift is arithmetic.  The result is stored even when the status is not
 * ZC_INT_OK, so that the caller can diagnose and continue.
 */
enum zc_int_status zc_int_binary(enum zc_int_op op, uint64_t left, uint64_t right, unsigned width, int is_signed, uint64_t *result);

/*
 * Compares two 64-bit values as signed or unsigned: -1, 0 or 1.
 */
int zc_int_compare(uint64_t left, uint64_t right, int is_signed);

/*
 * One 128-bit integer as two 64-bit halves.
 *
 * The value is the two's-complement number high * 2^64 + low, read as signed
 * or unsigned by the operation that takes it.  An operand of a width of 64
 * bits or less carries the sign or zero extension of its low half in high,
 * the same way zc_int_wrap extends a value to 64 bits.
 */
struct zc_int128 {
	uint64_t low;
	uint64_t high;
};

/*
 * Truncates value to width bits, then sign- or zero-extends it to 128.
 *
 * width is 1 to 128 (others are an internal error).  A width of 64 or less
 * gives what zc_int_wrap gives in low, with high the extension of it.
 */
void zc_int128_wrap(struct zc_int128 *value, unsigned width, int is_signed);

/*
 * Computes left op right at width bits and stores the wrapped result.
 *
 * Every rule of zc_int_binary holds at a width of 1 to 128: the operands
 * are already wrapped at width (an internal error otherwise), and the
 * status is ZC_INT_OVERFLOW, ZC_INT_DIVIDE_BY_ZERO or ZC_INT_BAD_SHIFT in
 * the same cases.  A shift count is read as an unsigned 128-bit number.  At
 * a width of 64 or less the result is what zc_int_binary gives, with high
 * its extension.
 */
enum zc_int_status zc_int128_binary(enum zc_int_op op, struct zc_int128 left, struct zc_int128 right, unsigned width, int is_signed, struct zc_int128 *result);

/*
 * Compares two 128-bit values as signed or unsigned: -1, 0 or 1.
 */
int zc_int128_compare(struct zc_int128 left, struct zc_int128 right, int is_signed);

/*
 * Converts length digits in base 8, 10 or 16 (no prefix, no suffix).
 *
 * Returns 0, ERANGE when the value passes UINT64_MAX (value is then
 * undefined), or EINVAL for an empty string or a digit outside the base.
 */
int zc_int_parse(const char *digits, size_t length, unsigned base, uint64_t *value);

/*
 * Floating point
 */

/*
 * The floating-point formats the targets use.
 */
enum zc_fp_format {
	ZC_FP_BINARY32,
	ZC_FP_BINARY64,
	ZC_FP_X87_80,		/* x86 extended precision: 64-bit significand with explicit integer bit */
	ZC_FP_BINARY128
};

/*
 * The kind of a floating-point value.
 */
enum zc_fp_class {
	ZC_FP_ZERO,
	ZC_FP_FINITE,		/* normal or subnormal, nonzero */
	ZC_FP_INFINITE,
	ZC_FP_NAN
};

/*
 * One floating-point value in a form independent of the format.
 *
 * A FINITE value is (-1)^negative * significand * 2^(exponent - 127), the
 * significand being 128 bits with its top bit set: exponent is the weight
 * of the leading bit.  ZERO and INFINITE carry only the sign.  NAN carries
 * the sign in negative, 0 (quiet) or 1 (signaling) in exponent, and the
 * payload in significand_high and significand_low, left-aligned: the bit
 * next below the quiet bit is bit 127.  A narrower format holds the upper
 * bits.
 */
struct zc_fp {
	enum zc_fp_class kind;
	int negative;
	int32_t exponent;	/* value = significand * 2^(exponent - 127) when FINITE */
	uint64_t significand_high;	/* 128-bit significand, top bit set when FINITE */
	uint64_t significand_low;
};

/*
 * Status bits of the floating-point operations (may be or'ed).
 * ZC_FP_OVERFLOW also stands for division of a finite value by zero.
 */
#define ZC_FP_EXACT	0
#define ZC_FP_INEXACT	1
#define ZC_FP_OVERFLOW	2
#define ZC_FP_UNDERFLOW	4
#define ZC_FP_INVALID	8

/* Decimal digits a decimal constant is read to exactly; later nonzero digits act as one sticky digit. */
#define ZC_FP_MAX_DIGITS 12000

/*
 * Converts a decimal floating constant to the nearest value of format.
 *
 * text is digits, '.', digits, and an optional exponent ('e' or 'E',
 * signed digits), without suffix (C90 6.1.3.1).  The result is always
 * correctly rounded to nearest, ties to even.  Returns the status bits;
 * ZC_FP_INVALID for malformed text.
 */
unsigned zc_fp_parse_decimal(const char *text, size_t length, enum zc_fp_format format, struct zc_fp *value);

/*
 * Converts a hexadecimal floating constant (C99 6.4.4.2) to format.
 *
 * text is the digits after "0x", an optional '.', and the required binary
 * exponent ('p' or 'P', signed decimal digits), without suffix.  Correctly
 * rounded; returns the status bits like zc_fp_parse_decimal.
 */
unsigned zc_fp_parse_hex(const char *text, size_t length, enum zc_fp_format format, struct zc_fp *value);

/*
 * Rounds value in place to format, to nearest, ties to even; returns the
 * status bits.  A NaN is only cut to the payload the format holds.
 */
unsigned zc_fp_round(struct zc_fp *value, enum zc_fp_format format);

/*
 * Converts value in place from format from to format to, like
 * zc_fp_round, and quiets a signaling NaN when the two formats differ.
 */
unsigned zc_fp_convert(struct zc_fp *value, enum zc_fp_format from, enum zc_fp_format to);

/*
 * Makes value a NaN of format whose payload is the low bits of the 128-bit
 * integer (payload_high, payload_low), as many as the format holds.
 */
void zc_fp_make_nan(struct zc_fp *value, enum zc_fp_format format, int negative, int signaling, uint64_t payload_high, uint64_t payload_low);

/*
 * Adds two values, rounding the exact sum to format; returns the status bits.
 */
unsigned zc_fp_add(const struct zc_fp *left, const struct zc_fp *right, enum zc_fp_format format, struct zc_fp *result);

/*
 * Subtracts right from left, rounding to format; returns the status bits.
 */
unsigned zc_fp_sub(const struct zc_fp *left, const struct zc_fp *right, enum zc_fp_format format, struct zc_fp *result);

/*
 * Multiplies two values, rounding to format; returns the status bits.
 */
unsigned zc_fp_mul(const struct zc_fp *left, const struct zc_fp *right, enum zc_fp_format format, struct zc_fp *result);

/*
 * Divides left by right, rounding to format; returns the status bits.
 *
 * A finite value divided by zero gives a signed infinity and
 * ZC_FP_OVERFLOW; 0/0 and infinity/infinity give a NaN and ZC_FP_INVALID.
 */
unsigned zc_fp_div(const struct zc_fp *left, const struct zc_fp *right, enum zc_fp_format format, struct zc_fp *result);

/*
 * Converts a 64-bit integer (signed or unsigned bits) to format; returns
 * the status bits.
 */
unsigned zc_fp_from_int(uint64_t bits, int is_signed, enum zc_fp_format format, struct zc_fp *result);

/*
 * Converts value to an integer of width bits, truncating toward zero.
 *
 * NaN, infinity and values outside the range are ZC_FP_INVALID with bits
 * 0 (C90 6.2.1.3 leaves them undefined); a dropped fraction is
 * ZC_FP_INEXACT.
 */
unsigned zc_fp_to_int(const struct zc_fp *value, unsigned width, int is_signed, uint64_t *bits);

/*
 * Converts a 128-bit integer (signed or unsigned bits) to format; returns
 * the status bits.
 */
unsigned zc_fp_from_int128(struct zc_int128 value, int is_signed, enum zc_fp_format format, struct zc_fp *result);

/*
 * Converts value to an integer of width bits (1 to 128), truncating toward
 * zero.
 *
 * The status rules are those of zc_fp_to_int.  The result is stored in
 * result, sign- or zero-extended to 128 bits.
 */
unsigned zc_fp_to_int128(const struct zc_fp *value, unsigned width, int is_signed, struct zc_int128 *result);

/*
 * Compares two values: -1, 0 or 1, or 2 when unordered (a NaN).
 *
 * +0 and -0 compare equal.
 */
int zc_fp_compare(const struct zc_fp *left, const struct zc_fp *right);

/*
 * Writes the little-endian object bytes of value in format.
 *
 * x87 uses 10 bytes and pads 6 zero bytes; the other formats zero the bytes
 * after their size.  A value not representable in format is rounded first.
 */
void zc_fp_encode(const struct zc_fp *value, enum zc_fp_format format, unsigned char bytes[16]);

/*
 * Reads the object bytes of a value in format.
 *
 * NaN sign, quiet/signaling bit, and payload are preserved; x87 forms that
 * are not normal, subnormal, zero, infinity or NaN are read as quiet NaN.
 */
void zc_fp_decode(const unsigned char bytes[16], enum zc_fp_format format, struct zc_fp *value);

/*
 * Returns the object size of format in bytes: 4, 8, 10 or 16.
 */
unsigned zc_fp_format_size(enum zc_fp_format format);

#endif
