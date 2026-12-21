/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's multiplication and division of complex numbers of the types float and double.
 *
 * The compiler calls these for the product and the quotient of two complex numbers.  A result is computed with the ordinary
 * formulas, and a result whose two parts are both NaN is repaired from the operands so that an infinity is not lost.  The
 * arithmetic is plain floating-point arithmetic, so this file is for a program, never for a kernel.
 *
 * The classification, the exponent and the scaling by a power of two that the procedure needs are written here on the bits of
 * the values, so the file depends on no library function and sets no errno.  A value is taken apart, changed and put
 * together again, which is exact except for the one rounding of a result that falls into the subnormal range.
 *
 * The compiler must not fuse a multiplication with the addition that follows it.
 *
 * Procedure referenced: ISO/IEC 9899:2018 Annex G.5.1 EXAMPLE 1 and 2 (the product and the quotient of complex numbers, and
 * the recovery of infinities).  Values referenced: the names and types of the routines of the GCC manual "The GCC low-level
 * runtime library", the section "Routines for complex arithmetic"; IEEE 754-2019 3.4 (the layouts of binary32 and binary64).
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>

/* A compiler that implements the standard pragma must not fuse a multiplication with the addition after it; GCC does not know it. */
#if defined(__clang__) || !defined(__GNUC__)
#pragma STDC FP_CONTRACT OFF
#endif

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
float _Complex __mulsc3(float a, float b, float c, float d);
float _Complex __divsc3(float a, float b, float c, float d);
double _Complex __muldc3(double a, double b, double c, double d);
double _Complex __divdc3(double a, double b, double c, double d);

/* Forward declarations. */
static uint64_t shift_right_rounded(uint64_t significand, long count);
static struct parts decode_binary(uint64_t bits, int fraction_bits, int exponent_bits);
static uint64_t encode_binary(struct parts parts, int fraction_bits, int exponent_bits);
static struct parts decode_float(float value);
static float encode_float(struct parts parts);
static struct parts decode_double(double value);
static double encode_double(struct parts parts);
static int is_nan_float(float value);
static int is_inf_float(float value);
static int is_finite_float(float value);
static float infinity_float(void);
static float copy_sign_float(float value, float sign_source);
static float absolute_float(float value);
static float maximum_float(float left, float right);
static float exponent_of_float(float value);
static float scale_float(float value, int count);
static float box_float(float value);
static float clear_nan_float(float value);
static float _Complex make_float(float real, float imaginary);
static int is_nan_double(double value);
static int is_inf_double(double value);
static int is_finite_double(double value);
static double infinity_double(void);
static double copy_sign_double(double value, double sign_source);
static double absolute_double(double value);
static double maximum_double(double left, double right);
static double exponent_of_double(double value);
static double scale_double(double value, int count);
static double box_double(double value);
static double clear_nan_double(double value);
static double _Complex make_double(double real, double imaginary);

/*
 * Multiplies two float complex numbers, (a + bi) and (c + di).
 *
 * The product is formed with the ordinary formulas.  When both parts come out as a NaN, an infinity may have been lost, and the
 * parts are recomputed from the operands: an infinite operand is replaced by a unit of the same sign and the NaN parts of the
 * other operand become zeros, so the infinity comes back as the product.
 */
float _Complex
__mulsc3(
	float a,
	float b,
	float c,
	float d)
{
	float ac;
	float bd;
	float ad;
	float bc;
	float x;
	float y;
	float infinity;
	float _Complex product;
	int recalculate;

	/* Makes the infinity the recovery scales by. */
	infinity = infinity_float();

	/* Forms the four partial products, each rounded on its own. */
	ac = a * c;
	bd = b * d;
	ad = a * d;
	bc = b * c;

	/* Combines them into the real and the imaginary part. */
	x = ac - bd;
	y = ad + bc;

	/* Recovers an infinity from a product whose two parts are both NaN. */
	if (is_nan_float(x) && is_nan_float(y)) {
		recalculate = 0;

		/* The first factor is infinite: boxes the infinity and turns the NaN parts of the second factor into zeros. */
		if (is_inf_float(a) || is_inf_float(b)) {
			a = box_float(a);
			b = box_float(b);
			c = clear_nan_float(c);
			d = clear_nan_float(d);
			recalculate = 1;
		}

		/* The second factor is infinite: boxes the infinity and turns the NaN parts of the first factor into zeros. */
		if (is_inf_float(c) || is_inf_float(d)) {
			c = box_float(c);
			d = box_float(d);
			a = clear_nan_float(a);
			b = clear_nan_float(b);
			recalculate = 1;
		}

		/* No operand is infinite, but a partial product overflowed to infinity: the NaN parts of every operand become zeros. */
		if (recalculate == 0 &&
		    (is_inf_float(ac) ||
		     is_inf_float(bd) ||
		     is_inf_float(ad) ||
		     is_inf_float(bc))) {
			a = clear_nan_float(a);
			b = clear_nan_float(b);
			c = clear_nan_float(c);
			d = clear_nan_float(d);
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
	product = make_float(x, y);
	return product;
}

/*
 * Divides the float complex number (a + bi) by (c + di).
 *
 * The divisor is scaled by a power of two so that the sum of the squares of its parts neither overflows nor underflows, the
 * quotient is formed with the ordinary formulas and scaled back.  When both parts come out as a NaN, the cases of a division by
 * zero, of an infinite dividend over a finite divisor and of a finite dividend over an infinite divisor are recovered.
 */
float _Complex
__divsc3(
	float a,
	float b,
	float c,
	float d)
{
	float abs_c;
	float abs_d;
	float larger;
	float scale;
	float c_squared;
	float d_squared;
	float denominator;
	float ac;
	float bd;
	float bc;
	float ad;
	float numerator_real;
	float numerator_imaginary;
	float x;
	float y;
	float infinity;
	float signed_infinity;
	float _Complex quotient;
	int exponent;

	/* Makes the infinity the recovery scales by. */
	infinity = infinity_float();

	/* Finds the binary exponent of the larger magnitude of the divisor's parts. */
	abs_c = absolute_float(c);
	abs_d = absolute_float(d);
	larger = maximum_float(abs_c, abs_d);
	scale = exponent_of_float(larger);

	/* Scales the divisor by a power of two when it has a finite exponent; a zero, an infinity or a NaN divisor is left alone. */
	exponent = 0;
	if (is_finite_float(scale)) {
		exponent = (int)scale;
		c = scale_float(c, -exponent);
		d = scale_float(d, -exponent);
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
	x = scale_float(x, -exponent);
	y = scale_float(y, -exponent);

	/* Recovers the quotient from a pair of NaN parts: the only cases are a division by zero, an infinite dividend and an infinite divisor. */
	if (is_nan_float(x) && is_nan_float(y)) {
		if (denominator == 0.0f &&
		    (!is_nan_float(a) ||
		     !is_nan_float(b))) {
			/* A dividend that is a number over a zero divisor is an infinity in the direction of the dividend. */
			signed_infinity = copy_sign_float(infinity, c);
			x = signed_infinity * a;
			y = signed_infinity * b;
		} else if ((is_inf_float(a) || is_inf_float(b)) &&
			   is_finite_float(c) &&
			   is_finite_float(d)) {
			/* An infinite dividend over a finite divisor: boxes the infinity and divides again. */
			a = box_float(a);
			b = box_float(b);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = infinity * numerator_real;
			y = infinity * numerator_imaginary;
		} else if (is_inf_float(scale) &&
			   scale > 0 &&
			   is_finite_float(a) &&
			   is_finite_float(b)) {
			/* A finite dividend over an infinite divisor: boxes the infinity and the quotient is a zero. */
			c = box_float(c);
			d = box_float(d);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = 0.0f * numerator_real;
			y = 0.0f * numerator_imaginary;
		}
	}

	/* Succeeded: the quotient, with a zero, an infinity or a recovered value where the formulas lost it. */
	quotient = make_float(x, y);
	return quotient;
}

/*
 * Multiplies two double complex numbers, (a + bi) and (c + di).
 *
 * The product is formed with the ordinary formulas.  When both parts come out as a NaN, an infinity may have been lost, and the
 * parts are recomputed from the operands: an infinite operand is replaced by a unit of the same sign and the NaN parts of the
 * other operand become zeros, so the infinity comes back as the product.
 */
double _Complex
__muldc3(
	double a,
	double b,
	double c,
	double d)
{
	double ac;
	double bd;
	double ad;
	double bc;
	double x;
	double y;
	double infinity;
	double _Complex product;
	int recalculate;

	/* Makes the infinity the recovery scales by. */
	infinity = infinity_double();

	/* Forms the four partial products, each rounded on its own. */
	ac = a * c;
	bd = b * d;
	ad = a * d;
	bc = b * c;

	/* Combines them into the real and the imaginary part. */
	x = ac - bd;
	y = ad + bc;

	/* Recovers an infinity from a product whose two parts are both NaN. */
	if (is_nan_double(x) && is_nan_double(y)) {
		recalculate = 0;

		/* The first factor is infinite: boxes the infinity and turns the NaN parts of the second factor into zeros. */
		if (is_inf_double(a) || is_inf_double(b)) {
			a = box_double(a);
			b = box_double(b);
			c = clear_nan_double(c);
			d = clear_nan_double(d);
			recalculate = 1;
		}

		/* The second factor is infinite: boxes the infinity and turns the NaN parts of the first factor into zeros. */
		if (is_inf_double(c) || is_inf_double(d)) {
			c = box_double(c);
			d = box_double(d);
			a = clear_nan_double(a);
			b = clear_nan_double(b);
			recalculate = 1;
		}

		/* No operand is infinite, but a partial product overflowed to infinity: the NaN parts of every operand become zeros. */
		if (recalculate == 0 &&
		    (is_inf_double(ac) ||
		     is_inf_double(bd) ||
		     is_inf_double(ad) ||
		     is_inf_double(bc))) {
			a = clear_nan_double(a);
			b = clear_nan_double(b);
			c = clear_nan_double(c);
			d = clear_nan_double(d);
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
	product = make_double(x, y);
	return product;
}

/*
 * Divides the double complex number (a + bi) by (c + di).
 *
 * The divisor is scaled by a power of two so that the sum of the squares of its parts neither overflows nor underflows, the
 * quotient is formed with the ordinary formulas and scaled back.  When both parts come out as a NaN, the cases of a division by
 * zero, of an infinite dividend over a finite divisor and of a finite dividend over an infinite divisor are recovered.
 */
double _Complex
__divdc3(
	double a,
	double b,
	double c,
	double d)
{
	double abs_c;
	double abs_d;
	double larger;
	double scale;
	double c_squared;
	double d_squared;
	double denominator;
	double ac;
	double bd;
	double bc;
	double ad;
	double numerator_real;
	double numerator_imaginary;
	double x;
	double y;
	double infinity;
	double signed_infinity;
	double _Complex quotient;
	int exponent;

	/* Makes the infinity the recovery scales by. */
	infinity = infinity_double();

	/* Finds the binary exponent of the larger magnitude of the divisor's parts. */
	abs_c = absolute_double(c);
	abs_d = absolute_double(d);
	larger = maximum_double(abs_c, abs_d);
	scale = exponent_of_double(larger);

	/* Scales the divisor by a power of two when it has a finite exponent; a zero, an infinity or a NaN divisor is left alone. */
	exponent = 0;
	if (is_finite_double(scale)) {
		exponent = (int)scale;
		c = scale_double(c, -exponent);
		d = scale_double(d, -exponent);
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
	x = scale_double(x, -exponent);
	y = scale_double(y, -exponent);

	/* Recovers the quotient from a pair of NaN parts: the only cases are a division by zero, an infinite dividend and an infinite divisor. */
	if (is_nan_double(x) && is_nan_double(y)) {
		if (denominator == 0.0 &&
		    (!is_nan_double(a) ||
		     !is_nan_double(b))) {
			/* A dividend that is a number over a zero divisor is an infinity in the direction of the dividend. */
			signed_infinity = copy_sign_double(infinity, c);
			x = signed_infinity * a;
			y = signed_infinity * b;
		} else if ((is_inf_double(a) || is_inf_double(b)) &&
			   is_finite_double(c) &&
			   is_finite_double(d)) {
			/* An infinite dividend over a finite divisor: boxes the infinity and divides again. */
			a = box_double(a);
			b = box_double(b);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = infinity * numerator_real;
			y = infinity * numerator_imaginary;
		} else if (is_inf_double(scale) &&
			   scale > 0 &&
			   is_finite_double(a) &&
			   is_finite_double(b)) {
			/* A finite dividend over an infinite divisor: boxes the infinity and the quotient is a zero. */
			c = box_double(c);
			d = box_double(d);
			ac = a * c;
			bd = b * d;
			bc = b * c;
			ad = a * d;
			numerator_real = ac + bd;
			numerator_imaginary = bc - ad;
			x = 0.0 * numerator_real;
			y = 0.0 * numerator_imaginary;
		}
	}

	/* Succeeded: the quotient, with a zero, an infinity or a recovered value where the formulas lost it. */
	quotient = make_double(x, y);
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
 * Takes a binary floating-point format of up to 64 bits apart.
 *
 * The format has a sign bit, an exponent field of the given width and a fraction field of the given width, with the
 * leading bit of a normal number implied.
 */
static struct parts
decode_binary(
	uint64_t bits,
	int fraction_bits,
	int exponent_bits)
{
	struct parts parts;
	uint64_t fraction;
	uint64_t stored;
	uint64_t stored_max;
	long bias;

	/* Splits the bits into the three fields. */
	parts.negative = (int)((bits >> (fraction_bits + exponent_bits)) & 1);
	stored_max = (UINT64_C(1) << exponent_bits) - 1;
	stored = (bits >> fraction_bits) & stored_max;
	fraction = bits & ((UINT64_C(1) << fraction_bits) - 1);
	bias = (long)(stored_max >> 1);
	parts.significand = 0;
	parts.exponent = 0;

	/* An all-ones exponent is an infinity or a NaN. */
	if (stored == stored_max) {
		parts.kind = KIND_NAN;
		if (fraction == 0)
			parts.kind = KIND_INFINITY;

		return parts;
	}

	/* A zero exponent is a zero or a subnormal number, which is shifted up to have its top bit set. */
	if (stored == 0) {
		if (fraction == 0) {
			parts.kind = KIND_ZERO;

			return parts;
		}
		parts.kind = KIND_FINITE;
		parts.significand = fraction;
		parts.exponent = 1 - bias - fraction_bits;

		/* Shifts the significand up until its top bit is set, lowering the exponent for each place. */
		while ((parts.significand >> fraction_bits) == 0) {
			parts.significand = parts.significand << 1;
			parts.exponent = parts.exponent - 1;
		}

		return parts;
	}

	/* Anything else is a normal number with the leading bit implied. */
	parts.kind = KIND_FINITE;
	parts.significand = fraction | (UINT64_C(1) << fraction_bits);
	parts.exponent = (long)stored - bias - fraction_bits;

	/* Succeeded: the normal number. */
	return parts;
}

/*
 * Puts a value taken apart together as the bits of a binary floating-point format, rounding when the result is subnormal.
 *
 * A result whose exponent is too large becomes an infinity.  A NaN becomes a quiet NaN.
 */
static uint64_t
encode_binary(
	struct parts parts,
	int fraction_bits,
	int exponent_bits)
{
	uint64_t sign;
	uint64_t stored_max;
	uint64_t fraction;
	long bias;
	long stored;

	/* Finds the sign bit and the largest exponent field. */
	sign = (uint64_t)(parts.negative != 0) << (fraction_bits + exponent_bits);
	stored_max = (UINT64_C(1) << exponent_bits) - 1;
	bias = (long)(stored_max >> 1);

	/* A zero is the sign alone. */
	if (parts.kind == KIND_ZERO)
		return sign;

	/* An infinity is an all-ones exponent with no fraction. */
	if (parts.kind == KIND_INFINITY)
		return sign | (stored_max << fraction_bits);

	/* A NaN is an all-ones exponent with the top fraction bit set, which makes it quiet. */
	if (parts.kind == KIND_NAN)
		return sign | (stored_max << fraction_bits) | (UINT64_C(1) << (fraction_bits - 1));

	/* The exponent field of a number whose significand has its top bit at the leading place. */
	stored = parts.exponent + fraction_bits + bias;

	/* A result too large is an infinity. */
	if (stored >= (long)stored_max)
		return sign | (stored_max << fraction_bits);

	/* A normal result drops the leading bit, which the format implies. */
	if (stored >= 1) {
		fraction = parts.significand - (UINT64_C(1) << fraction_bits);

		return sign | ((uint64_t)stored << fraction_bits) | fraction;
	}

	/* A subnormal result shifts the significand down with rounding; a carry into the exponent field makes the smallest normal number. */
	fraction = shift_right_rounded(parts.significand, 1 - stored);

	/* Succeeded: the subnormal number or a zero. */
	return sign | fraction;
}

/*
 * Takes a float apart.
 */
static struct parts
decode_float(
	float value)
{
	union {
		float number;
		uint32_t bits;
	} holder;
	struct parts parts;

	/* Reads the bits of the float and takes them apart. */
	holder.number = value;
	parts = decode_binary(holder.bits, 23, 8);

	/* Reports the parts. */
	return parts;
}

/*
 * Puts the parts together as a float.
 */
static float
encode_float(
	struct parts parts)
{
	union {
		float number;
		uint32_t bits;
	} holder;

	/* Builds the bits and reads them as a float. */
	holder.bits = (uint32_t)encode_binary(parts, 23, 8);

	/* Reports the float. */
	return holder.number;
}

/*
 * Takes a double apart.
 */
static struct parts
decode_double(
	double value)
{
	union {
		double number;
		uint64_t bits;
	} holder;
	struct parts parts;

	/* Reads the bits of the double and takes them apart. */
	holder.number = value;
	parts = decode_binary(holder.bits, 52, 11);

	/* Reports the parts. */
	return parts;
}

/*
 * Puts the parts together as a double.
 */
static double
encode_double(
	struct parts parts)
{
	union {
		double number;
		uint64_t bits;
	} holder;

	/* Builds the bits and reads them as a double. */
	holder.bits = encode_binary(parts, 52, 11);

	/* Reports the double. */
	return holder.number;
}

/*
 * Reports 1 when the value is a NaN.
 */
static int
is_nan_float(
	float value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_float(value);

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
is_inf_float(
	float value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_float(value);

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
is_finite_float(
	float value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_float(value);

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
static float
infinity_float(void)
{
	struct parts parts;
	float infinity;

	/* Describes an infinity without a sign. */
	parts.negative = 0;
	parts.kind = KIND_INFINITY;
	parts.significand = 0;
	parts.exponent = 0;

	/* Builds the infinity. */
	infinity = encode_float(parts);

	/* Reports the infinity. */
	return infinity;
}

/*
 * Reports the value with the sign of the other value, whatever the other value is, a NaN and a zero included.
 */
static float
copy_sign_float(
	float value,
	float sign_source)
{
	struct parts parts;
	struct parts source;
	float result;

	/* Takes both values apart. */
	parts = decode_float(value);
	source = decode_float(sign_source);

	/* Gives the value the sign of the source and builds it again. */
	parts.negative = source.negative;
	result = encode_float(parts);

	/* Reports the value with the new sign. */
	return result;
}

/*
 * Reports the magnitude of the value.
 */
static float
absolute_float(
	float value)
{
	struct parts parts;
	float result;

	/* Takes the value apart, drops its sign and builds it again. */
	parts = decode_float(value);
	parts.negative = 0;
	result = encode_float(parts);

	/* Reports the magnitude. */
	return result;
}

/*
 * Reports the larger of two values; a NaN gives way to the other value.
 */
static float
maximum_float(
	float left,
	float right)
{
	/* A NaN is ignored when the other value is a number. */
	if (is_nan_float(left) != 0)
		return right;
	if (is_nan_float(right) != 0)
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
static float
exponent_of_float(
	float value)
{
	struct parts parts;
	float result;
	long exponent;

	/* Takes the value apart. */
	parts = decode_float(value);

	/* A NaN is its own answer. */
	if (parts.kind == KIND_NAN)
		return value;

	/* An infinity has the positive infinity as its exponent. */
	if (parts.kind == KIND_INFINITY) {
		parts.negative = 0;
		result = encode_float(parts);

		return result;
	}

	/* A zero has the negative infinity as its exponent. */
	if (parts.kind == KIND_ZERO) {
		parts.negative = 1;
		parts.kind = KIND_INFINITY;
		result = encode_float(parts);

		return result;
	}

	/* The significand has its top bit set, so its value is that bit's weight: the exponent plus the width below the top bit. */
	exponent = parts.exponent + 23;
	result = (float)exponent;

	/* Succeeded: the exponent as a value. */
	return result;
}

/*
 * Reports the value times two to the power count, rounded once when the result is not exact.
 *
 * A zero, an infinity and a NaN are unchanged.  A result too large gives an infinity of the sign of the value.
 */
static float
scale_float(
	float value,
	int count)
{
	struct parts parts;
	float result;

	/* Takes the value apart. */
	parts = decode_float(value);

	/* Only a finite value has an exponent to move. */
	if (parts.kind == KIND_FINITE)
		parts.exponent = parts.exponent + count;

	/* Builds the result, which rounds when it falls below the normal range. */
	result = encode_float(parts);

	/* Reports the scaled value. */
	return result;
}

/*
 * Reports a unit with the sign of the value when the value is infinite, and a zero with its sign otherwise.
 */
static float
box_float(
	float value)
{
	float magnitude;
	float boxed;

	/* Picks a unit for an infinity and a zero for anything else. */
	magnitude = 0.0f;
	if (is_inf_float(value) != 0)
		magnitude = 1.0f;

	/* Gives the magnitude the sign of the value. */
	boxed = copy_sign_float(magnitude, value);

	/* Reports the unit or the zero. */
	return boxed;
}

/*
 * Reports the value, or a zero with its sign when the value is a NaN.
 */
static float
clear_nan_float(
	float value)
{
	float cleared;

	/* Keeps a number as it is. */
	cleared = value;

	/* Replaces a NaN by a zero that has the NaN's sign. */
	if (is_nan_float(value) != 0)
		cleared = copy_sign_float(0.0f, value);

	/* Reports the number or the zero. */
	return cleared;
}

/*
 * Builds a complex number from its real and imaginary parts without any arithmetic, so an infinity or a NaN part survives.
 */
static float _Complex
make_float(
	float real,
	float imaginary)
{
	union {
		float _Complex number;
		float parts[2];
	} holder;

	/* Stores the parts in the order the language gives the representation of a complex number. */
	holder.parts[0] = real;
	holder.parts[1] = imaginary;

	/* Reports the complex number. */
	return holder.number;
}

/*
 * Reports 1 when the value is a NaN.
 */
static int
is_nan_double(
	double value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_double(value);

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
is_inf_double(
	double value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_double(value);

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
is_finite_double(
	double value)
{
	struct parts parts;

	/* Takes the value apart. */
	parts = decode_double(value);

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
static double
infinity_double(void)
{
	struct parts parts;
	double infinity;

	/* Describes an infinity without a sign. */
	parts.negative = 0;
	parts.kind = KIND_INFINITY;
	parts.significand = 0;
	parts.exponent = 0;

	/* Builds the infinity. */
	infinity = encode_double(parts);

	/* Reports the infinity. */
	return infinity;
}

/*
 * Reports the value with the sign of the other value, whatever the other value is, a NaN and a zero included.
 */
static double
copy_sign_double(
	double value,
	double sign_source)
{
	struct parts parts;
	struct parts source;
	double result;

	/* Takes both values apart. */
	parts = decode_double(value);
	source = decode_double(sign_source);

	/* Gives the value the sign of the source and builds it again. */
	parts.negative = source.negative;
	result = encode_double(parts);

	/* Reports the value with the new sign. */
	return result;
}

/*
 * Reports the magnitude of the value.
 */
static double
absolute_double(
	double value)
{
	struct parts parts;
	double result;

	/* Takes the value apart, drops its sign and builds it again. */
	parts = decode_double(value);
	parts.negative = 0;
	result = encode_double(parts);

	/* Reports the magnitude. */
	return result;
}

/*
 * Reports the larger of two values; a NaN gives way to the other value.
 */
static double
maximum_double(
	double left,
	double right)
{
	/* A NaN is ignored when the other value is a number. */
	if (is_nan_double(left) != 0)
		return right;
	if (is_nan_double(right) != 0)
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
static double
exponent_of_double(
	double value)
{
	struct parts parts;
	double result;
	long exponent;

	/* Takes the value apart. */
	parts = decode_double(value);

	/* A NaN is its own answer. */
	if (parts.kind == KIND_NAN)
		return value;

	/* An infinity has the positive infinity as its exponent. */
	if (parts.kind == KIND_INFINITY) {
		parts.negative = 0;
		result = encode_double(parts);

		return result;
	}

	/* A zero has the negative infinity as its exponent. */
	if (parts.kind == KIND_ZERO) {
		parts.negative = 1;
		parts.kind = KIND_INFINITY;
		result = encode_double(parts);

		return result;
	}

	/* The significand has its top bit set, so its value is that bit's weight: the exponent plus the width below the top bit. */
	exponent = parts.exponent + 52;
	result = (double)exponent;

	/* Succeeded: the exponent as a value. */
	return result;
}

/*
 * Reports the value times two to the power count, rounded once when the result is not exact.
 *
 * A zero, an infinity and a NaN are unchanged.  A result too large gives an infinity of the sign of the value.
 */
static double
scale_double(
	double value,
	int count)
{
	struct parts parts;
	double result;

	/* Takes the value apart. */
	parts = decode_double(value);

	/* Only a finite value has an exponent to move. */
	if (parts.kind == KIND_FINITE)
		parts.exponent = parts.exponent + count;

	/* Builds the result, which rounds when it falls below the normal range. */
	result = encode_double(parts);

	/* Reports the scaled value. */
	return result;
}

/*
 * Reports a unit with the sign of the value when the value is infinite, and a zero with its sign otherwise.
 */
static double
box_double(
	double value)
{
	double magnitude;
	double boxed;

	/* Picks a unit for an infinity and a zero for anything else. */
	magnitude = 0.0;
	if (is_inf_double(value) != 0)
		magnitude = 1.0;

	/* Gives the magnitude the sign of the value. */
	boxed = copy_sign_double(magnitude, value);

	/* Reports the unit or the zero. */
	return boxed;
}

/*
 * Reports the value, or a zero with its sign when the value is a NaN.
 */
static double
clear_nan_double(
	double value)
{
	double cleared;

	/* Keeps a number as it is. */
	cleared = value;

	/* Replaces a NaN by a zero that has the NaN's sign. */
	if (is_nan_double(value) != 0)
		cleared = copy_sign_double(0.0, value);

	/* Reports the number or the zero. */
	return cleared;
}

/*
 * Builds a complex number from its real and imaginary parts without any arithmetic, so an infinity or a NaN part survives.
 */
static double _Complex
make_double(
	double real,
	double imaginary)
{
	union {
		double _Complex number;
		double parts[2];
	} holder;

	/* Stores the parts in the order the language gives the representation of a complex number. */
	holder.parts[0] = real;
	holder.parts[1] = imaginary;

	/* Reports the complex number. */
	return holder.number;
}
