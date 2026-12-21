/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's multiplication and division of complex numbers of the x87 extended precision type (long double on x86).
 *
 * The result is computed with the ordinary formulas, and a result whose two parts are both NaN is repaired from the operands so
 * that an infinity is not lost.  The classification, the exponent and the scaling by a power of two that the procedure needs
 * are written here on the bits of the values with their full 64-bit significand, so the file depends on no library function and
 * sets no errno.  The compiler must give the type the extended precision, not the precision of double, and must not fuse a
 * multiplication with the addition that follows it.
 *
 * Procedure referenced: ISO/IEC 9899:2018 Annex G.5.1 EXAMPLE 1 and 2 (the product and the quotient of complex numbers, and
 * the recovery of infinities).  Values referenced: the names and types of the routines of the GCC manual "The GCC low-level
 * runtime library", the section "Routines for complex arithmetic"; Intel 64 and IA-32 Architectures Software Developer's
 * Manual, Volume 1, 4.2.2 and 8.2 (the double extended-precision format).
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

/* A compiler that implements the standard pragma must not fuse a multiplication with the addition after it; GCC does not know it. */
#if defined(__clang__) || !defined(__GNUC__)
#pragma STDC FP_CONTRACT OFF
#endif

/* Using the double precision for long double on x86_64 is a mistake in the build flags. */
#if defined(__x86_64__) && defined(__LDBL_MANT_DIG__) && __LDBL_MANT_DIG__ != 64
#error "long double must have the x87 extended precision (64-bit significand)"
#endif

#if (defined(__x86_64__) || defined(__i386__)) && (!defined(__LDBL_MANT_DIG__) || __LDBL_MANT_DIG__ == 64)

/*
 * What a floating-point value is, so that it can be classified, scaled and put together again without a library function.
 */
enum value_kind {
	KIND_ZERO,	/* a zero of either sign */
	KIND_FINITE,	/* a number that is not zero, the subnormal ones included */
	KIND_INFINITY,	/* an infinity of either sign */
	KIND_NAN	/* not a number */
};

/*
 * A floating-point value taken apart.
 *
 * For a finite value the number is the significand times two to the exponent, and the significand has its top bit set:
 * a subnormal value is shifted up until it does.  The sign is kept for every kind, a NaN included.  An instance lives on
 * the stack of the function that makes it.
 */
struct parts {
	int negative;
	enum value_kind kind;
	uint64_t significand;
	long exponent;
};

/* The functions of this file as the compiler calls them. */
long double _Complex __mulxc3(long double a, long double b, long double c, long double d);
long double _Complex __divxc3(long double a, long double b, long double c, long double d);

/* Forward declarations. */
static uint64_t shift_right_rounded(uint64_t significand, long count);
static struct parts decode_long_double(long double value);
static long double encode_long_double(struct parts parts);
static int is_nan_long_double(long double value);
static int is_inf_long_double(long double value);
static int is_finite_long_double(long double value);
static long double infinity_long_double(void);
static long double copy_sign_long_double(long double value, long double sign_source);
static long double absolute_long_double(long double value);
static long double maximum_long_double(long double left, long double right);
static long double exponent_of_long_double(long double value);
static long double scale_long_double(long double value, int count);
static long double box_long_double(long double value);
static long double clear_nan_long_double(long double value);
static long double _Complex make_long_double(long double real, long double imaginary);

/*
 * Multiplies two long double complex numbers, (a + bi) and (c + di).
 *
 * The product is formed with the ordinary formulas.  When both parts come out as a NaN, an infinity may have been lost, and the
 * parts are recomputed from the operands: an infinite operand is replaced by a unit of the same sign and the NaN parts of the
 * other operand become zeros, so the infinity comes back as the product.
 */
long double _Complex
__mulxc3(
	long double a,
	long double b,
	long double c,
	long double d)
{
	long double ac;
	long double bd;
	long double ad;
	long double bc;
	long double x;
	long double y;
	long double infinity;
	long double _Complex product;
	int recalculate;

	/* Makes the infinity the recovery scales by. */
	infinity = infinity_long_double();

	/* Forms the four partial products, each rounded on its own. */
	ac = a * c;
	bd = b * d;
	ad = a * d;
	bc = b * c;

	/* Combines them into the real and the imaginary part. */
	x = ac - bd;
	y = ad + bc;

	/* Recovers an infinity from a product whose two parts are both NaN. */
	if (is_nan_long_double(x) && is_nan_long_double(y)) {
		recalculate = 0;

		/* The first factor is infinite: boxes the infinity and turns the NaN parts of the second factor into zeros. */
		if (is_inf_long_double(a) || is_inf_long_double(b)) {
			a = box_long_double(a);
			b = box_long_double(b);
			c = clear_nan_long_double(c);
			d = clear_nan_long_double(d);
			recalculate = 1;
		}

		/* The second factor is infinite: boxes the infinity and turns the NaN parts of the first factor into zeros. */
		if (is_inf_long_double(c) || is_inf_long_double(d)) {
			c = box_long_double(c);
			d = box_long_double(d);
			a = clear_nan_long_double(a);
			b = clear_nan_long_double(b);
			recalculate = 1;
		}

		/* No operand is infinite, but a partial product overflowed to infinity: the NaN parts of every operand become zeros. */
		if (recalculate == 0 &&
		    (is_inf_long_double(ac) ||
		     is_inf_long_double(bd) ||
		     is_inf_long_double(ad) ||
		     is_inf_long_double(bc))) {
			a = clear_nan_long_double(a);
			b = clear_nan_long_double(b);
			c = clear_nan_long_double(c);
			d = clear_nan_long_double(d);
			recalculate = 1;
		}

		/* Computes the product again from the repaired operands and scales it by infinity. */
		if (recalculate != 0) {
			ac = a * c;
			bd = b * d;
			ad = a * d;
			bc = b * c;
			x = ac - bd;
			y = ad + bc;
			x = infinity * x;
			y = infinity * y;
		}
	}

	/* Succeeded: the product, with a recovered infinity where one was lost. */
	product = make_long_double(x, y);
	return product;
}

/*
 * Divides the long double complex number (a + bi) by (c + di).
 *
 * The divisor is scaled by a power of two so that the sum of the squares of its parts neither overflows nor underflows, the
 * quotient is formed with the ordinary formulas and scaled back.  When both parts come out as a NaN, the cases of a division by
 * zero, of an infinite dividend over a finite divisor and of a finite dividend over an infinite divisor are recovered.
 */
long double _Complex
__divxc3(
	long double a,
	long double b,
	long double c,
	long double d)
{
	long double abs_c;
	long double abs_d;
	long double larger;
	long double scale;
	long double c_squared;
	long double d_squared;
	long double denominator;
	long double ac;
	long double bd;
	long double bc;
	long double ad;
	long double numerator_real;
	long double numerator_imaginary;
	long double x;
	long double y;
	long double infinity;
	long double signed_infinity;
	long double _Complex quotient;
	int exponent;

	/* Makes the infinity the recovery scales by. */
	infinity = infinity_long_double();

	/* Finds the binary exponent of the larger magnitude of the divisor's parts. */
	abs_c = absolute_long_double(c);
	abs_d = absolute_long_double(d);
	larger = maximum_long_double(abs_c, abs_d);
	scale = exponent_of_long_double(larger);

	/* Scales the divisor by a power of two when it has a finite exponent; a zero, an infinity or a NaN divisor is left alone. */
	exponent = 0;
	if (is_finite_long_double(scale)) {
		exponent = (int)scale;
		c = scale_long_double(c, -exponent);
		d = scale_long_double(d, -exponent);
	}

	/* Forms the squared magnitude of the scaled divisor. */
	c_squared = c * c;
	d_squared = d * d;
	denominator = c_squared + d_squared;

	/* Forms the numerator of the quotient: the dividend times the conjugate of the divisor. */
	ac = a * c;
	bd = b * d;
	bc = b * c;
	ad = a * d;
	numerator_real = ac + bd;
	numerator_imaginary = bc - ad;

	/* Divides and undoes the scaling of the divisor. */
	x = numerator_real / denominator;
	y = numerator_imaginary / denominator;
	x = scale_long_double(x, -exponent);
	y = scale_long_double(y, -exponent);

	/* Recovers the quotient from a pair of NaN parts: the only cases are a division by zero, an infinite dividend and an infinite divisor. */
	if (is_nan_long_double(x) && is_nan_long_double(y)) {
		if (denominator == 0.0L &&
		    (!is_nan_long_double(a) ||
		     !is_nan_long_double(b))) {
			/* A dividend that is a number over a zero divisor is an infinity in the direction of the dividend. */
			signed_infinity = copy_sign_long_double(infinity, c);
			x = signed_infinity * a;
			y = signed_infinity * b;
		} else if ((is_inf_long_double(a) || is_inf_long_double(b)) &&
			   is_finite_long_double(c) &&
			   is_finite_long_double(d)) {
			/* An infinite dividend over a finite divisor: boxes the infinity and divides again. */
			a = box_long_double(a);
			b = box_long_double(b);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = infinity * numerator_real;
			y = infinity * numerator_imaginary;
		} else if (is_inf_long_double(scale) &&
			   scale > 0 &&
			   is_finite_long_double(a) &&
			   is_finite_long_double(b)) {
			/* A finite dividend over an infinite divisor: boxes the infinity and the quotient is a zero. */
			c = box_long_double(c);
			d = box_long_double(d);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = 0.0L * numerator_real;
			y = 0.0L * numerator_imaginary;
		}
	}

	/* Succeeded: the quotient, with a zero, an infinity or a recovered value where the formulas lost it. */
	quotient = make_long_double(x, y);
	return quotient;
}

/*
 * Shifts a significand right by a count and rounds to nearest, a tie going to the even result.
 *
 * It is the one rounding that scaling into the subnormal range needs.  A count of 65 or more leaves less than half of
 * the last place, so the result is zero.
 */
static uint64_t
shift_right_rounded(
	uint64_t significand,
	long count)
{
	uint64_t kept;
	uint64_t dropped;
	uint64_t half;

	/* Nothing is dropped. */
	if (count <= 0)
		return significand;

	/* Everything is dropped, and what is left is below half of the last place. */
	if (count > 64)
		return 0;

	/* All 64 bits are dropped: the result is one only when the value is above half, since a tie goes to the even zero. */
	if (count == 64) {
		if (significand > UINT64_C(0x8000000000000000))
			return 1;

		return 0;
	}

	/* Splits the significand into the kept bits and the dropped bits, and the half of the last kept place. */
	kept = significand >> count;
	dropped = significand & ((UINT64_C(1) << count) - 1);
	half = UINT64_C(1) << (count - 1);

	/* Rounds up above half, and on a tie when the kept bits are odd. */
	if (dropped > half)
		kept = kept + 1;
	else if (dropped == half && (kept & 1) != 0)
		kept = kept + 1;

	/* Succeeded: the rounded result. */
	return kept;
}

/*
 * Takes an x87 extended precision value apart.
 *
 * The value is a sign bit and a 15-bit exponent in the two bytes after the eight bytes of the significand, which stores
 * its leading bit.  A pattern with an all-ones exponent is an infinity when the fraction below the leading bit is zero and a
 * NaN otherwise.
 */
static struct parts
decode_long_double(
	long double value)
{
	union {
		long double number;
		unsigned char bytes[sizeof(long double)];
	} holder;
	struct parts parts;
	uint64_t significand;
	unsigned int sign_exponent;
	unsigned int stored;
	int index;

	/* Reads the ten bytes of the format; the bytes after them mean nothing. */
	for (index = 0;
	     index < (int)sizeof(holder.bytes);
	     index++)
		holder.bytes[index] = 0;
	holder.number = value;
	significand = 0;
	for (index = 7;
	     index >= 0;
	     index--)
		significand = (significand << 8) | holder.bytes[index];
	sign_exponent = (unsigned int)holder.bytes[8] | ((unsigned int)holder.bytes[9] << 8);

	/* Splits the last two bytes into the sign and the exponent. */
	parts.negative = (int)((sign_exponent >> 15) & 1);
	stored = sign_exponent & 0x7FFF;
	parts.significand = 0;
	parts.exponent = 0;

	/* An all-ones exponent is an infinity or a NaN. */
	if (stored == 0x7FFF) {
		parts.kind = KIND_NAN;
		if ((significand & UINT64_C(0x7FFFFFFFFFFFFFFF)) == 0)
			parts.kind = KIND_INFINITY;

		return parts;
	}

	/* A zero significand is a zero whatever the exponent says. */
	if (significand == 0) {
		parts.kind = KIND_ZERO;

		return parts;
	}

	/* The rest are finite, with the exponent of the smallest normal number for a zero exponent field. */
	parts.kind = KIND_FINITE;
	parts.significand = significand;
	parts.exponent = (long)stored - 16383 - 63;
	if (stored == 0)
		parts.exponent = 1 - 16383 - 63;

	/* Shifts the significand up until its top bit is set, lowering the exponent for each place. */
	while ((parts.significand >> 63) == 0) {
		parts.significand = parts.significand << 1;
		parts.exponent = parts.exponent - 1;
	}

	/* Succeeded: a finite value. */
	return parts;
}

/*
 * Puts the parts together as an x87 extended precision value, rounding when the result is subnormal.
 *
 * A result whose exponent is too large becomes an infinity.  A NaN becomes a quiet NaN.
 */
static long double
encode_long_double(
	struct parts parts)
{
	union {
		long double number;
		unsigned char bytes[sizeof(long double)];
	} holder;
	uint64_t significand;
	unsigned int stored;
	unsigned int sign_exponent;
	long exponent_field;
	int index;

	/* Starts from a zero significand and exponent. */
	significand = 0;
	stored = 0;

	/* An infinity has an all-ones exponent and only the leading bit. */
	if (parts.kind == KIND_INFINITY) {
		stored = 0x7FFF;
		significand = UINT64_C(0x8000000000000000);
	}

	/* A NaN has an all-ones exponent, the leading bit and the top fraction bit, which makes it quiet. */
	if (parts.kind == KIND_NAN) {
		stored = 0x7FFF;
		significand = UINT64_C(0xC000000000000000);
	}

	/* A finite value puts its significand under an exponent field, or rounds it down into the subnormal range. */
	if (parts.kind == KIND_FINITE) {
		exponent_field = parts.exponent + 63 + 16383;
		if (exponent_field >= 0x7FFF) {
			/* Too large: an infinity. */
			stored = 0x7FFF;
			significand = UINT64_C(0x8000000000000000);
		} else if (exponent_field >= 1) {
			/* Normal: the significand keeps its leading bit. */
			stored = (unsigned int)exponent_field;
			significand = parts.significand;
		} else {
			/* Subnormal: shifts down with rounding; a result that reaches the leading bit is the smallest normal number. */
			significand = shift_right_rounded(parts.significand, 1 - exponent_field);
			if ((significand >> 63) != 0)
				stored = 1;
		}
	}

	/* Writes the ten bytes of the format and clears the rest. */
	sign_exponent = stored | ((unsigned int)(parts.negative != 0) << 15);
	for (index = 0;
	     index < (int)sizeof(holder.bytes);
	     index++)
		holder.bytes[index] = 0;
	for (index = 0;
	     index < 8;
	     index++)
		holder.bytes[index] = (unsigned char)((significand >> (8 * index)) & 0xFF);
	holder.bytes[8] = (unsigned char)(sign_exponent & 0xFF);
	holder.bytes[9] = (unsigned char)((sign_exponent >> 8) & 0xFF);

	/* Reports the number. */
	return holder.number;
}

/*
 * Reports 1 when the value is a NaN.
 */
static int
is_nan_long_double(
	long double value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_long_double(value);

	/* Reports a NaN. */
	if (parts.kind == KIND_NAN)
		return 1;

	/* Succeeded: anything else is not a NaN. */
	return 0;
}

/*
 * Reports 1 when the value is an infinity of either sign.
 */
static int
is_inf_long_double(
	long double value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_long_double(value);

	/* Reports an infinity. */
	if (parts.kind == KIND_INFINITY)
		return 1;

	/* Succeeded: anything else is not an infinity. */
	return 0;
}

/*
 * Reports 1 when the value is a number: a zero or a finite value, not an infinity and not a NaN.
 */
static int
is_finite_long_double(
	long double value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_long_double(value);

	/* An infinity and a NaN are not numbers. */
	if (parts.kind == KIND_INFINITY)
		return 0;
	if (parts.kind == KIND_NAN)
		return 0;

	/* Succeeded: a zero or a finite value. */
	return 1;
}

/*
 * Reports the positive infinity.
 */
static long double
infinity_long_double(void)
{
	struct parts parts;
	long double infinity;

	/* Describes an infinity without a sign. */
	parts.negative = 0;
	parts.kind = KIND_INFINITY;
	parts.significand = 0;
	parts.exponent = 0;

	/* Builds the infinity. */
	infinity = encode_long_double(parts);

	/* Reports the infinity. */
	return infinity;
}

/*
 * Reports the value with the sign of the other value, whatever the other value is, a NaN and a zero included.
 */
static long double
copy_sign_long_double(
	long double value,
	long double sign_source)
{
	struct parts parts;
	struct parts source;
	long double result;

	/* Takes both values apart. */
	parts = decode_long_double(value);
	source = decode_long_double(sign_source);

	/* Gives the value the sign of the source and builds it again. */
	parts.negative = source.negative;
	result = encode_long_double(parts);

	/* Reports the value with the new sign. */
	return result;
}

/*
 * Reports the magnitude of the value.
 */
static long double
absolute_long_double(
	long double value)
{
	struct parts parts;
	long double result;

	/* Takes the value apart, drops its sign and builds it again. */
	parts = decode_long_double(value);
	parts.negative = 0;
	result = encode_long_double(parts);

	/* Reports the magnitude. */
	return result;
}

/*
 * Reports the larger of two values; a NaN gives way to the other value.
 */
static long double
maximum_long_double(
	long double left,
	long double right)
{
	/* A NaN is ignored when the other value is a number. */
	if (is_nan_long_double(left) != 0)
		return right;
	if (is_nan_long_double(right) != 0)
		return left;

	/* The right value wins only when it is greater. */
	if (right > left)
		return right;

	/* Succeeded: the left value is at least as large. */
	return left;
}

/*
 * Reports the binary exponent of the value as a value: the power of two at or below its magnitude.
 *
 * A zero gives the negative infinity, an infinity the positive infinity, and a NaN itself.  A value below the smallest
 * normal one gives the exponent it would have with an unbounded exponent range.
 */
static long double
exponent_of_long_double(
	long double value)
{
	struct parts parts;
	long double result;
	long exponent;

	/* Takes the value apart. */
	parts = decode_long_double(value);

	/* A NaN is its own answer. */
	if (parts.kind == KIND_NAN)
		return value;

	/* An infinity has the positive infinity as its exponent. */
	if (parts.kind == KIND_INFINITY) {
		parts.negative = 0;
		result = encode_long_double(parts);

		return result;
	}

	/* A zero has the negative infinity as its exponent. */
	if (parts.kind == KIND_ZERO) {
		parts.negative = 1;
		parts.kind = KIND_INFINITY;
		result = encode_long_double(parts);

		return result;
	}

	/* The significand has its top bit set, so its value is that bit's weight: the exponent plus the width below the top bit. */
	exponent = parts.exponent + 63;
	result = (long double)exponent;

	/* Succeeded: the exponent as a value. */
	return result;
}

/*
 * Reports the value times two to the power count, rounded once when the result is not exact.
 *
 * A zero, an infinity and a NaN are unchanged.  A result too large gives an infinity of the sign of the value.
 */
static long double
scale_long_double(
	long double value,
	int count)
{
	struct parts parts;
	long double result;

	/* Takes the value apart. */
	parts = decode_long_double(value);

	/* Only a finite value has an exponent to move. */
	if (parts.kind == KIND_FINITE)
		parts.exponent = parts.exponent + count;

	/* Builds the result, which rounds when it falls below the normal range. */
	result = encode_long_double(parts);

	/* Reports the scaled value. */
	return result;
}

/*
 * Reports a unit with the sign of the value when the value is infinite, and a zero with its sign otherwise.
 */
static long double
box_long_double(
	long double value)
{
	long double magnitude;
	long double boxed;

	/* Picks a unit for an infinity and a zero for anything else. */
	magnitude = 0.0L;
	if (is_inf_long_double(value) != 0)
		magnitude = 1.0L;

	/* Gives the magnitude the sign of the value. */
	boxed = copy_sign_long_double(magnitude, value);

	/* Reports the unit or the zero. */
	return boxed;
}

/*
 * Reports the value, or a zero with its sign when the value is a NaN.
 */
static long double
clear_nan_long_double(
	long double value)
{
	long double cleared;

	/* Keeps a number as it is. */
	cleared = value;

	/* Replaces a NaN by a zero that has the NaN's sign. */
	if (is_nan_long_double(value) != 0)
		cleared = copy_sign_long_double(0.0L, value);

	/* Reports the number or the zero. */
	return cleared;
}

/*
 * Builds a complex number from its real and imaginary parts without any arithmetic, so an infinity or a NaN part survives.
 */
static long double _Complex
make_long_double(
	long double real,
	long double imaginary)
{
	union {
		long double _Complex number;
		long double parts[2];
	} holder;

	/* Stores the parts in the order the language gives the representation of a complex number. */
	holder.parts[0] = real;
	holder.parts[1] = imaginary;

	/* Reports the complex number. */
	return holder.number;
}

#endif
