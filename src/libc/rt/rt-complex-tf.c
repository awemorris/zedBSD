/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's multiplication and division of complex numbers of the IEEE 754 binary128 type (long double on arm64
 * and riscv64).
 *
 * The result is computed with the ordinary formulas, and a result whose two parts are both NaN is repaired from the operands so
 * that an infinity is not lost.  The classification, the exponent and the scaling by a power of two that the procedure needs
 * are written here on the bits of the values with their full 113-bit significand, so the file depends on no library function
 * and sets no errno; only the arithmetic and the comparisons of the type itself are the compiler's.  The compiler must not fuse
 * a multiplication with the addition that follows it.
 *
 * Procedure referenced: ISO/IEC 9899:2018 Annex G.5.1 EXAMPLE 1 and 2 (the product and the quotient of complex numbers, and
 * the recovery of infinities).  Values referenced: the names and types of the routines of the GCC manual "The GCC low-level
 * runtime library", the section "Routines for complex arithmetic"; IEEE 754-2019 3.4 (the binary128 interchange format).
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

#include "rt.h"

/* A compiler that implements the standard pragma must not fuse a multiplication with the addition after it; GCC does not know it. */
#if defined(__clang__) || !defined(__GNUC__)
#pragma STDC FP_CONTRACT OFF
#endif

/*
 * An ISO C translation unit holds at least one declaration, and on a target without the binary128 type the rest of this file
 * is left out.
 */
typedef int rt_complex_tf_unit;

#if RT_HAS_TF

/* The exponent bias of binary128, and the stored exponent that means infinity or NaN. */
#define TF_BIAS 16383
#define TF_MAX_EXPONENT 0x7FFF

/* The weight of the leading bit of the 113-bit significand, as a power of two, and the place of the stored exponent in the high half. */
#define TF_LEADING_WEIGHT 112
#define TF_EXPONENT_SHIFT 48

/* The leading bit of the significand, which is bit 48 of its high half, and the bits of the high half that belong to the fraction. */
#define TF_LEADING_BIT_HIGH UINT64_C(0x0001000000000000)
#define TF_FRACTION_MASK_HIGH UINT64_C(0x0000FFFFFFFFFFFF)

/* The top bit of the fraction, which makes a NaN quiet. */
#define TF_QUIET_BIT_HIGH UINT64_C(0x0000800000000000)

/* The sign bit of the high half. */
#define SIGN_BIT_64 UINT64_C(0x8000000000000000)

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
 * For a finite value the number is the significand times two to the exponent, and the significand has its top bit (bit 112) set:
 * a subnormal value is shifted up until it does.  The sign is kept for every kind, a NaN included.  An instance lives on
 * the stack of the function that makes it.
 */
struct parts {
	int negative;
	enum value_kind kind;
	struct rt_u128 significand;
	long exponent;
};

/* The functions of this file as the compiler calls them. */
RT_TF_COMPLEX __multc3(rt_tf a, rt_tf b, rt_tf c, rt_tf d);
RT_TF_COMPLEX __divtc3(rt_tf a, rt_tf b, rt_tf c, rt_tf d);

/* Forward declarations. */
static struct rt_u128 shift_right_rounded(struct rt_u128 significand, long count);
static struct parts decode_tf(rt_tf value);
static rt_tf encode_tf(struct parts parts);
static int is_nan_tf(rt_tf value);
static int is_inf_tf(rt_tf value);
static int is_finite_tf(rt_tf value);
static rt_tf infinity_tf(void);
static rt_tf copy_sign_tf(rt_tf value, rt_tf sign_source);
static rt_tf absolute_tf(rt_tf value);
static rt_tf maximum_tf(rt_tf left, rt_tf right);
static rt_tf exponent_of_tf(rt_tf value);
static rt_tf scale_tf(rt_tf value, int count);
static rt_tf box_tf(rt_tf value);
static rt_tf clear_nan_tf(rt_tf value);
static RT_TF_COMPLEX make_tf(rt_tf real, rt_tf imaginary);

/*
 * Multiplies two binary128 complex numbers, (a + bi) and (c + di).
 *
 * The product is formed with the ordinary formulas.  When both parts come out as a NaN, an infinity may have been lost, and the
 * parts are recomputed from the operands: an infinite operand is replaced by a unit of the same sign and the NaN parts of the
 * other operand become zeros, so the infinity comes back as the product.
 */
RT_TF_COMPLEX
__multc3(
	rt_tf a,
	rt_tf b,
	rt_tf c,
	rt_tf d)
{
	rt_tf ac;
	rt_tf bd;
	rt_tf ad;
	rt_tf bc;
	rt_tf x;
	rt_tf y;
	rt_tf infinity;
	RT_TF_COMPLEX product;
	int recalculate;

	/* Makes the infinity the recovery scales by. */
	infinity = infinity_tf();

	/* Forms the four partial products, each rounded on its own. */
	ac = a * c;
	bd = b * d;
	ad = a * d;
	bc = b * c;

	/* Combines them into the real and the imaginary part. */
	x = ac - bd;
	y = ad + bc;

	/* Recovers an infinity from a product whose two parts are both NaN. */
	if (is_nan_tf(x) && is_nan_tf(y)) {
		recalculate = 0;

		/* The first factor is infinite: boxes the infinity and turns the NaN parts of the second factor into zeros. */
		if (is_inf_tf(a) || is_inf_tf(b)) {
			a = box_tf(a);
			b = box_tf(b);
			c = clear_nan_tf(c);
			d = clear_nan_tf(d);
			recalculate = 1;
		}

		/* The second factor is infinite: boxes the infinity and turns the NaN parts of the first factor into zeros. */
		if (is_inf_tf(c) || is_inf_tf(d)) {
			c = box_tf(c);
			d = box_tf(d);
			a = clear_nan_tf(a);
			b = clear_nan_tf(b);
			recalculate = 1;
		}

		/* No operand is infinite, but a partial product overflowed to infinity: the NaN parts of every operand become zeros. */
		if (recalculate == 0 &&
		    (is_inf_tf(ac) ||
		     is_inf_tf(bd) ||
		     is_inf_tf(ad) ||
		     is_inf_tf(bc))) {
			a = clear_nan_tf(a);
			b = clear_nan_tf(b);
			c = clear_nan_tf(c);
			d = clear_nan_tf(d);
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
	product = make_tf(x, y);
	return product;
}

/*
 * Divides the binary128 complex number (a + bi) by (c + di).
 *
 * The divisor is scaled by a power of two so that the sum of the squares of its parts neither overflows nor underflows, the
 * quotient is formed with the ordinary formulas and scaled back.  When both parts come out as a NaN, the cases of a division by
 * zero, of an infinite dividend over a finite divisor and of a finite dividend over an infinite divisor are recovered.
 */
RT_TF_COMPLEX
__divtc3(
	rt_tf a,
	rt_tf b,
	rt_tf c,
	rt_tf d)
{
	rt_tf abs_c;
	rt_tf abs_d;
	rt_tf larger;
	rt_tf scale;
	rt_tf c_squared;
	rt_tf d_squared;
	rt_tf denominator;
	rt_tf ac;
	rt_tf bd;
	rt_tf bc;
	rt_tf ad;
	rt_tf numerator_real;
	rt_tf numerator_imaginary;
	rt_tf x;
	rt_tf y;
	rt_tf infinity;
	rt_tf signed_infinity;
	rt_tf zero;
	RT_TF_COMPLEX quotient;
	int exponent;

	/* Makes the infinity the recovery scales by, and the zero the comparison needs. */
	infinity = infinity_tf();
	zero = 0;

	/* Finds the binary exponent of the larger magnitude of the divisor's parts. */
	abs_c = absolute_tf(c);
	abs_d = absolute_tf(d);
	larger = maximum_tf(abs_c, abs_d);
	scale = exponent_of_tf(larger);

	/* Scales the divisor by a power of two when it has a finite exponent; a zero, an infinity or a NaN divisor is left alone. */
	exponent = 0;
	if (is_finite_tf(scale)) {
		exponent = (int)scale;
		c = scale_tf(c, -exponent);
		d = scale_tf(d, -exponent);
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
	x = scale_tf(x, -exponent);
	y = scale_tf(y, -exponent);

	/* Recovers the quotient from a pair of NaN parts: the only cases are a division by zero, an infinite dividend and an infinite divisor. */
	if (is_nan_tf(x) && is_nan_tf(y)) {
		if (denominator == zero &&
		    (!is_nan_tf(a) ||
		     !is_nan_tf(b))) {
			/* A dividend that is a number over a zero divisor is an infinity in the direction of the dividend. */
			signed_infinity = copy_sign_tf(infinity, c);
			x = signed_infinity * a;
			y = signed_infinity * b;
		} else if ((is_inf_tf(a) || is_inf_tf(b)) &&
			   is_finite_tf(c) &&
			   is_finite_tf(d)) {
			/* An infinite dividend over a finite divisor: boxes the infinity and divides again. */
			a = box_tf(a);
			b = box_tf(b);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = infinity * numerator_real;
			y = infinity * numerator_imaginary;
		} else if (is_inf_tf(scale) &&
			   scale > 0 &&
			   is_finite_tf(a) &&
			   is_finite_tf(b)) {
			/* A finite dividend over an infinite divisor: boxes the infinity and the quotient is a zero. */
			c = box_tf(c);
			d = box_tf(d);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = zero * numerator_real;
			y = zero * numerator_imaginary;
		}
	}

	/* Succeeded: the quotient, with a zero, an infinity or a recovered value where the formulas lost it. */
	quotient = make_tf(x, y);
	return quotient;
}


/*
 * Shifts a significand right by a count and rounds to nearest, a tie going to the even result.
 *
 * It is the one rounding that scaling into the subnormal range needs.  The significand has its top bit at bit 112, so a count
 * of 114 or more leaves less than half of the last place and the result is zero.
 */
static struct rt_u128
shift_right_rounded(
	struct rt_u128 significand,
	long count)
{
	struct rt_u128 kept;
	struct rt_u128 dropped;
	struct rt_u128 half;
	struct rt_u128 one;
	int order;

	/* Nothing is dropped. */
	if (count <= 0)
		return significand;

	/* Everything is dropped, and what is left is below half of the last place. */
	one.low = 1;
	one.high = 0;
	if (count > 113) {
		kept.low = 0;
		kept.high = 0;

		return kept;
	}

	/* Splits the significand into the kept bits and the dropped bits, and the half of the last kept place. */
	kept = rt_u128_lshr(significand, (unsigned int)count);
	dropped = rt_u128_sub(significand, rt_u128_shl(kept, (unsigned int)count));
	half = rt_u128_shl(one, (unsigned int)(count - 1));

	/* Rounds up above half, and on a tie when the kept bits are odd. */
	order = rt_u128_cmp(dropped, half);
	if (order > 0)
		kept = rt_u128_add(kept, one);
	else if (order == 0 && (kept.low & 1) != 0)
		kept = rt_u128_add(kept, one);

	/* Succeeded: the rounded result. */
	return kept;
}

/*
 * Takes a binary128 value apart.
 *
 * The value is a sign bit, a 15-bit exponent and a 112-bit fraction, in sixteen bytes stored least significant first.  A
 * pattern with an all-ones exponent is an infinity when the fraction is zero and a NaN otherwise.
 */
static struct parts
decode_tf(
	rt_tf value)
{
	union {
		rt_tf number;
		unsigned char bytes[sizeof(rt_tf)];
	} holder;
	struct parts parts;
	struct rt_u128 fraction;
	uint64_t high;
	uint64_t stored;
	int index;

	/* Copies the value out and reads the low half and the high half. */
	holder.number = value;
	fraction.low = 0;
	for (index = 7;
	     index >= 0;
	     index--)
		fraction.low = (fraction.low << 8) | holder.bytes[index];
	high = 0;
	for (index = 7;
	     index >= 0;
	     index--)
		high = (high << 8) | holder.bytes[8 + index];

	/* Splits the high half into the sign, the stored exponent and the top of the fraction. */
	parts.negative = (int)(high >> 63);
	stored = (high >> TF_EXPONENT_SHIFT) & TF_MAX_EXPONENT;
	fraction.high = high & TF_FRACTION_MASK_HIGH;
	parts.significand.low = 0;
	parts.significand.high = 0;
	parts.exponent = 0;

	/* An all-ones exponent is an infinity or a NaN. */
	if (stored == TF_MAX_EXPONENT) {
		parts.kind = KIND_NAN;
		if (fraction.low == 0 && fraction.high == 0)
			parts.kind = KIND_INFINITY;

		return parts;
	}

	/* A zero exponent is a zero or a subnormal number, which is shifted up to have its top bit set. */
	if (stored == 0) {
		if (fraction.low == 0 && fraction.high == 0) {
			parts.kind = KIND_ZERO;

			return parts;
		}
		parts.kind = KIND_FINITE;
		parts.significand = fraction;
		parts.exponent = 1 - TF_BIAS - TF_LEADING_WEIGHT;

		/* Shifts the significand up until its top bit is set, lowering the exponent for each place. */
		while ((parts.significand.high & TF_LEADING_BIT_HIGH) == 0) {
			parts.significand = rt_u128_shl(parts.significand, 1);
			parts.exponent = parts.exponent - 1;
		}

		return parts;
	}

	/* Anything else is a normal number with the leading bit implied. */
	parts.kind = KIND_FINITE;
	parts.significand = fraction;
	parts.significand.high = parts.significand.high | TF_LEADING_BIT_HIGH;
	parts.exponent = (long)stored - TF_BIAS - TF_LEADING_WEIGHT;

	/* Succeeded: the normal number. */
	return parts;
}

/*
 * Puts the parts together as a binary128 value, rounding when the result is subnormal.
 *
 * A result whose exponent is too large becomes an infinity.  A NaN becomes a quiet NaN.
 */
static rt_tf
encode_tf(
	struct parts parts)
{
	union {
		rt_tf number;
		unsigned char bytes[sizeof(rt_tf)];
	} holder;
	struct rt_u128 fraction;
	uint64_t stored;
	uint64_t high;
	long exponent_field;
	int index;

	/* Starts from a zero fraction and exponent. */
	fraction.low = 0;
	fraction.high = 0;
	stored = 0;

	/* An infinity has an all-ones exponent and no fraction. */
	if (parts.kind == KIND_INFINITY)
		stored = TF_MAX_EXPONENT;

	/* A NaN has an all-ones exponent and the top fraction bit, which makes it quiet. */
	if (parts.kind == KIND_NAN) {
		stored = TF_MAX_EXPONENT;
		fraction.high = TF_QUIET_BIT_HIGH;
	}

	/* A finite value puts its significand under an exponent field, or rounds it down into the subnormal range. */
	if (parts.kind == KIND_FINITE) {
		exponent_field = parts.exponent + TF_LEADING_WEIGHT + TF_BIAS;
		if (exponent_field >= TF_MAX_EXPONENT) {
			/* Too large: an infinity. */
			stored = TF_MAX_EXPONENT;
		} else if (exponent_field >= 1) {
			/* Normal: drops the leading bit, which the format implies. */
			stored = (uint64_t)exponent_field;
			fraction = parts.significand;
			fraction.high = fraction.high & TF_FRACTION_MASK_HIGH;
		} else {
			/* Subnormal: shifts down with rounding; a carry into the leading place makes the smallest normal number. */
			fraction = shift_right_rounded(parts.significand, 1 - exponent_field);
		}
	}

	/* Writes the sixteen bytes of the format: the exponent field adds to the high half, so a carry from the fraction lands in it. */
	high = fraction.high + (stored << TF_EXPONENT_SHIFT);
	if (parts.negative != 0)
		high = high | SIGN_BIT_64;
	for (index = 0;
	     index < (int)sizeof(holder.bytes);
	     index++)
		holder.bytes[index] = 0;
	for (index = 0;
	     index < 8;
	     index++)
		holder.bytes[index] = (unsigned char)((fraction.low >> (8 * index)) & 0xFF);
	for (index = 0;
	     index < 8;
	     index++)
		holder.bytes[8 + index] = (unsigned char)((high >> (8 * index)) & 0xFF);

	/* Reports the number. */
	return holder.number;
}

/*
 * Reports 1 when the value is a NaN.
 */
static int
is_nan_tf(
	rt_tf value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_tf(value);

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
is_inf_tf(
	rt_tf value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_tf(value);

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
is_finite_tf(
	rt_tf value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_tf(value);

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
static rt_tf
infinity_tf(void)
{
	struct parts parts;
	rt_tf infinity;

	/* Describes an infinity without a sign. */
	parts.negative = 0;
	parts.kind = KIND_INFINITY;
	parts.significand.low = 0;
	parts.significand.high = 0;
	parts.exponent = 0;

	/* Builds the infinity. */
	infinity = encode_tf(parts);

	/* Reports the infinity. */
	return infinity;
}

/*
 * Reports the value with the sign of the other value, whatever the other value is, a NaN and a zero included.
 */
static rt_tf
copy_sign_tf(
	rt_tf value,
	rt_tf sign_source)
{
	struct parts parts;
	struct parts source;
	rt_tf result;

	/* Takes both values apart. */
	parts = decode_tf(value);
	source = decode_tf(sign_source);

	/* Gives the value the sign of the source and builds it again. */
	parts.negative = source.negative;
	result = encode_tf(parts);

	/* Reports the value with the new sign. */
	return result;
}

/*
 * Reports the magnitude of the value.
 */
static rt_tf
absolute_tf(
	rt_tf value)
{
	struct parts parts;
	rt_tf result;

	/* Takes the value apart, drops its sign and builds it again. */
	parts = decode_tf(value);
	parts.negative = 0;
	result = encode_tf(parts);

	/* Reports the magnitude. */
	return result;
}

/*
 * Reports the larger of two values; a NaN gives way to the other value.
 */
static rt_tf
maximum_tf(
	rt_tf left,
	rt_tf right)
{
	/* A NaN is ignored when the other value is a number. */
	if (is_nan_tf(left) != 0)
		return right;
	if (is_nan_tf(right) != 0)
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
static rt_tf
exponent_of_tf(
	rt_tf value)
{
	struct parts parts;
	rt_tf result;
	long exponent;

	/* Takes the value apart. */
	parts = decode_tf(value);

	/* A NaN is its own answer. */
	if (parts.kind == KIND_NAN)
		return value;

	/* An infinity has the positive infinity as its exponent. */
	if (parts.kind == KIND_INFINITY) {
		parts.negative = 0;
		result = encode_tf(parts);

		return result;
	}

	/* A zero has the negative infinity as its exponent. */
	if (parts.kind == KIND_ZERO) {
		parts.negative = 1;
		parts.kind = KIND_INFINITY;
		result = encode_tf(parts);

		return result;
	}

	/* The significand has its top bit set, so its value is that bit's weight: the exponent plus the width below the top bit. */
	exponent = parts.exponent + TF_LEADING_WEIGHT;
	result = (rt_tf)exponent;

	/* Succeeded: the exponent as a value. */
	return result;
}

/*
 * Reports the value times two to the power count, rounded once when the result is not exact.
 *
 * A zero, an infinity and a NaN are unchanged.  A result too large gives an infinity of the sign of the value.
 */
static rt_tf
scale_tf(
	rt_tf value,
	int count)
{
	struct parts parts;
	rt_tf result;

	/* Takes the value apart. */
	parts = decode_tf(value);

	/* Only a finite value has an exponent to move. */
	if (parts.kind == KIND_FINITE)
		parts.exponent = parts.exponent + count;

	/* Builds the result, which rounds when it falls below the normal range. */
	result = encode_tf(parts);

	/* Reports the scaled value. */
	return result;
}

/*
 * Reports a unit with the sign of the value when the value is infinite, and a zero with its sign otherwise.
 */
static rt_tf
box_tf(
	rt_tf value)
{
	rt_tf magnitude;
	rt_tf boxed;

	/* Picks a unit for an infinity and a zero for anything else. */
	magnitude = 0;
	if (is_inf_tf(value) != 0)
		magnitude = 1;

	/* Gives the magnitude the sign of the value. */
	boxed = copy_sign_tf(magnitude, value);

	/* Reports the unit or the zero. */
	return boxed;
}

/*
 * Reports the value, or a zero with its sign when the value is a NaN.
 */
static rt_tf
clear_nan_tf(
	rt_tf value)
{
	rt_tf cleared;
	rt_tf zero;

	/* Keeps a number as it is. */
	cleared = value;

	/* Replaces a NaN by a zero that has the NaN's sign. */
	if (is_nan_tf(value) != 0) {
		zero = 0;
		cleared = copy_sign_tf(zero, value);
	}

	/* Reports the number or the zero. */
	return cleared;
}

/*
 * Builds a complex number from its real and imaginary parts without any arithmetic, so an infinity or a NaN part survives.
 */
static RT_TF_COMPLEX
make_tf(
	rt_tf real,
	rt_tf imaginary)
{
	union {
		RT_TF_COMPLEX number;
		rt_tf parts[2];
	} holder;

	/* Stores the parts in the order the language gives the representation of a complex number. */
	holder.parts[0] = real;
	holder.parts[1] = imaginary;

	/* Reports the complex number. */
	return holder.number;
}

#endif
