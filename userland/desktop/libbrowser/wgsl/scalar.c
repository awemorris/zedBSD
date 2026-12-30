/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of the scalars of WGSL's constant expressions: rounding to a
 * floating point type, the automatic and the explicit conversions, the unary
 * and binary operators and the bits of a 32-bit scalar.
 *
 * A bool and an integer are held in an int64 (a u32 as its value from 0), a
 * floating point number in a double.  Every floating point operation is
 * computed in double and rounded to its type once, which gives the value the
 * type's own arithmetic gives.  i32 and u32 wrap around where the language
 * says they do; what the language makes a shader-creation error is refused.
 * No operation relies on undefined behaviour of C: an integer is worked out as
 * an unsigned one where it could overflow, and a number is compared with the
 * range of its target before it is converted.
 */

#include "wgsl/value.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* The texts of the refusals. */
#define SCALAR_NOT_I32		"the value does not fit an i32"
#define SCALAR_NOT_U32		"the value does not fit a u32"
#define SCALAR_NOT_F32		"the value does not fit an f32"
#define SCALAR_NOT_F16		"the value does not fit an f16"
#define SCALAR_NOT_64		"the value does not fit in 64 bits"
#define SCALAR_NOT_FINITE	"the value is not finite"
#define SCALAR_ZERO_DIVIDE	"the value is divided by zero"
#define SCALAR_SHIFT_WIDE	"the shift is as wide as the type or wider"
#define SCALAR_SHIFT_LOSES	"the shift loses bits of the value"
#define SCALAR_NOT_TYPE		"the value does not have the type needed here"
#define SCALAR_NOT_OPERATOR	"these types cannot be used with this operator"

/* The first number too large for f32: halfway past the largest, which rounds to infinity. */
#define SCALAR_F32_LIMIT	0x1.ffffffp127

/* The largest i32 and u32 an f32 holds, and the number of values of a u32. */
#define SCALAR_I32_HIGHEST_FLOAT	2147483520.0
#define SCALAR_U32_HIGHEST_FLOAT	4294967040.0
#define SCALAR_U32_SPAN			4294967296LL

/* The bits of the 32-bit and the 64-bit integers. */
#define SCALAR_BITS_32		32U
#define SCALAR_BITS_64		64U

static int scalar_refuse(const char **why, const char *text);
static int scalar_is_float(uint32_t kind);
static int scalar_is_comparison(enum wgsl_token_kind operator);
static int64_t scalar_wrap(uint32_t kind, uint64_t bits);
static int64_t scalar_signed(uint64_t bits);
static int scalar_integer_check(uint32_t kind, int64_t value, const char **why);
static int scalar_cast_integer(uint32_t from, uint32_t to, union wgsl_slot value, union wgsl_slot *result, const char **why);
static int scalar_cast_float(uint32_t from, uint32_t to, union wgsl_slot value, union wgsl_slot *result, const char **why);
static int scalar_compare(enum wgsl_token_kind operator, int order, union wgsl_slot *result, const char **why);
static int scalar_binary_bool(enum wgsl_token_kind operator, int64_t left, int64_t right, union wgsl_slot *result, const char **why);
static int scalar_binary_concrete(enum wgsl_token_kind operator, uint32_t kind, int64_t left, int64_t right, union wgsl_slot *result, const char **why);
static int scalar_binary_abstract(enum wgsl_token_kind operator, int64_t left, int64_t right, union wgsl_slot *result, const char **why);
static int scalar_abstract_overflows(enum wgsl_token_kind operator, int64_t left, int64_t right);
static int scalar_binary_float(enum wgsl_token_kind operator, uint32_t kind, double left, double right, union wgsl_slot *result, const char **why);
static int scalar_shift_concrete(enum wgsl_token_kind operator, uint32_t kind, int64_t left, uint64_t count, union wgsl_slot *result, const char **why);
static int scalar_shift_abstract(enum wgsl_token_kind operator, int64_t left, uint64_t count, union wgsl_slot *result, const char **why);
static int64_t scalar_shift_down(int64_t value, uint32_t count);

/*
 * Rounds the exact result of an operation to a floating point kind: f32, f16
 * or the abstract float.
 *
 * Refuses a number that is not one of the type's: one that rounds to an
 * infinity, or a NaN.
 */
int
wgsl_scalar_round(
	uint32_t kind,
	double exact,
	union wgsl_slot *result,
	const char **why)
{
	double rounded;
	double magnitude;
	float narrow;
	int not_a_number;
	int finite;
	int status;

	/* A NaN is no value of any type. */
	not_a_number = isnan(exact);
	if (not_a_number != 0) {
		status = scalar_refuse(why, SCALAR_NOT_FINITE);
		return status;
	}

	/* Each floating point kind has its own range and rounding. */
	switch (kind) {
	case WGSL_TYPE_ABSTRACT_FLOAT:
		/* An abstract float is the double itself, which must be finite. */
		finite = isfinite(exact);
		if (finite == 0) {
			status = scalar_refuse(why, SCALAR_NOT_FINITE);
			return status;
		}
		result->number = exact;
		break;
	case WGSL_TYPE_F32:
		/* The range is checked before the conversion, which C leaves undefined outside it. */
		magnitude = fabs(exact);
		if (magnitude >= SCALAR_F32_LIMIT) {
			status = scalar_refuse(why, SCALAR_NOT_F32);
			return status;
		}
		narrow = (float)exact;
		result->number = narrow;
		break;
	case WGSL_TYPE_F16:
		/* binary16 rounds itself, and refuses what is past its largest number. */
		status = wgsl_half_round(exact, &rounded);
		if (status != 0) {
			status = scalar_refuse(why, SCALAR_NOT_F16);
			return status;
		}
		result->number = rounded;
		break;
	default:
		status = scalar_refuse(why, SCALAR_NOT_TYPE);
		return status;
	}

	/* Succeeded: a number of the type. */
	return 0;
}

/*
 * Converts a scalar as the automatic conversion does: an abstract integer to
 * a number, an abstract float to a floating point type.
 */
int
wgsl_scalar_convert(
	uint32_t from,
	uint32_t to,
	union wgsl_slot value,
	union wgsl_slot *result,
	const char **why)
{
	float narrow;
	int status;

	/* A scalar of the kind already is what is asked. */
	if (from == to) {
		*result = value;
		return 0;
	}

	/* An abstract float converts to the floating point types only. */
	if (from == WGSL_TYPE_ABSTRACT_FLOAT && (to == WGSL_TYPE_F32 || to == WGSL_TYPE_F16)) {
		status = wgsl_scalar_round(to, value.number, result, why);
		if (status != 0)
			return status;
		return 0;
	}

	/* Every other conversion starts from an abstract integer. */
	if (from != WGSL_TYPE_ABSTRACT_INT) {
		status = scalar_refuse(why, SCALAR_NOT_TYPE);
		return status;
	}

	/* The integer types take a value in their range, the floating ones round it. */
	switch (to) {
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
		status = scalar_integer_check(to, value.integer, why);
		if (status != 0)
			return status;
		result->integer = value.integer;
		break;
	case WGSL_TYPE_F32:
		/* An integer is rounded to f32 in one step, not by way of double. */
		narrow = (float)value.integer;
		result->number = narrow;
		break;
	case WGSL_TYPE_F16:
		/* A number past the largest of f16 stays past it in double, which the rounding refuses. */
		status = wgsl_scalar_round(to, (double)value.integer, result, why);
		if (status != 0)
			return status;
		break;
	case WGSL_TYPE_ABSTRACT_FLOAT:
		result->number = (double)value.integer;
		break;
	default:
		status = scalar_refuse(why, SCALAR_NOT_TYPE);
		return status;
	}

	/* Succeeded: the converted scalar. */
	return 0;
}

/*
 * Converts a scalar as a value constructor such as i32(e) or f32(e) does.
 */
int
wgsl_scalar_cast(
	uint32_t from,
	uint32_t to,
	union wgsl_slot value,
	union wgsl_slot *result,
	const char **why)
{
	int floating;
	int status;

	/* The source is a scalar kind. */
	if (from < WGSL_TYPE_BOOL || from > WGSL_TYPE_ABSTRACT_FLOAT) {
		status = scalar_refuse(why, SCALAR_NOT_TYPE);
		return status;
	}

	/* A constructor makes a bool, a 32-bit integer or a floating point number. */
	switch (to) {
	case WGSL_TYPE_BOOL:
		/* Any value but zero is true, an abstract one of any size included. */
		floating = scalar_is_float(from);
		result->integer = 0;
		if (floating && value.number != 0.0)
			result->integer = 1;
		if (!floating && value.integer != 0)
			result->integer = 1;
		break;
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
		status = scalar_cast_integer(from, to, value, result, why);
		if (status != 0)
			return status;
		break;
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
		status = scalar_cast_float(from, to, value, result, why);
		if (status != 0)
			return status;
		break;
	default:
		status = scalar_refuse(why, SCALAR_NOT_TYPE);
		return status;
	}

	/* Succeeded: the constructed scalar. */
	return 0;
}

/*
 * Applies a unary operator (-, ~ or !) to a scalar of a kind.
 */
int
wgsl_scalar_unary(
	enum wgsl_token_kind operator,
	uint32_t kind,
	union wgsl_slot value,
	union wgsl_slot *result,
	const char **why)
{
	int floating;
	int status;

	/* Negation: of the floating point numbers and of the signed integers. */
	floating = scalar_is_float(kind);
	if (operator == WGSL_TOKEN_MINUS) {
		if (floating) {
			result->number = -value.number;
			return 0;
		}

		/* The smallest i32 is its own negation, as the wrapping leaves it. */
		if (kind == WGSL_TYPE_I32) {
			result->integer = scalar_wrap(kind, 0U - (uint64_t)value.integer);
			return 0;
		}

		/* The smallest abstract integer has no negation in 64 bits. */
		if (kind == WGSL_TYPE_ABSTRACT_INT) {
			if (value.integer == INT64_MIN) {
				status = scalar_refuse(why, SCALAR_NOT_64);
				return status;
			}
			result->integer = -value.integer;
			return 0;
		}
	}

	/* The complement of the bits of an integer. */
	if (operator == WGSL_TOKEN_TILDE) {
		if (kind == WGSL_TYPE_I32 || kind == WGSL_TYPE_U32) {
			result->integer = scalar_wrap(kind, ~(uint64_t)value.integer);
			return 0;
		}
		if (kind == WGSL_TYPE_ABSTRACT_INT) {
			result->integer = ~value.integer;
			return 0;
		}
	}

	/* The negation of a bool. */
	if (operator == WGSL_TOKEN_BANG && kind == WGSL_TYPE_BOOL) {
		result->integer = 0;
		if (value.integer == 0)
			result->integer = 1;
		return 0;
	}

	/* No other operator takes the kind. */
	status = scalar_refuse(why, SCALAR_NOT_OPERATOR);
	return status;
}

/*
 * Applies a binary operator to two scalars of a kind; the right side of a
 * shift is a u32, whatever the kind of the left.
 *
 * A comparison gives a bool, and every other operator a scalar of the kind.
 */
int
wgsl_scalar_binary(
	enum wgsl_token_kind operator,
	uint32_t kind,
	union wgsl_slot left,
	union wgsl_slot right,
	union wgsl_slot *result,
	const char **why)
{
	int status;

	/* A shift has a right side of its own type. */
	if (operator == WGSL_TOKEN_SHIFT_LEFT || operator == WGSL_TOKEN_SHIFT_RIGHT) {
		if (kind == WGSL_TYPE_I32 || kind == WGSL_TYPE_U32)
			status = scalar_shift_concrete(operator, kind, left.integer, (uint64_t)right.integer, result, why);
		else if (kind == WGSL_TYPE_ABSTRACT_INT)
			status = scalar_shift_abstract(operator, left.integer, (uint64_t)right.integer, result, why);
		else
			status = scalar_refuse(why, SCALAR_NOT_OPERATOR);
		if (status != 0)
			return status;
		return 0;
	}

	/* Each kind has its own operators. */
	switch (kind) {
	case WGSL_TYPE_BOOL:
		status = scalar_binary_bool(operator, left.integer, right.integer, result, why);
		break;
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
		status = scalar_binary_concrete(operator, kind, left.integer, right.integer, result, why);
		break;
	case WGSL_TYPE_ABSTRACT_INT:
		status = scalar_binary_abstract(operator, left.integer, right.integer, result, why);
		break;
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		status = scalar_binary_float(operator, kind, left.number, right.number, result, why);
		break;
	default:
		status = scalar_refuse(why, SCALAR_NOT_OPERATOR);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the result of the operator. */
	return 0;
}

/*
 * Gives the 32 bits of an i32, a u32 or an f32.
 */
uint32_t
wgsl_scalar_bits(
	uint32_t kind,
	union wgsl_slot value)
{
	float narrow;
	uint32_t bits;

	/* An f32 is read as the float it is held as. */
	if (kind == WGSL_TYPE_F32) {
		narrow = (float)value.number;
		memcpy(&bits, &narrow, sizeof(bits));
		return bits;
	}

	/* Succeeded: the low 32 bits of an integer. */
	return (uint32_t)value.integer;
}

/*
 * Gives the i32, u32 or f32 that has 32 bits; an f32 that is an infinity or a
 * NaN is refused.
 */
int
wgsl_scalar_from_bits(
	uint32_t kind,
	uint32_t bits,
	union wgsl_slot *result,
	const char **why)
{
	float narrow;
	int finite;
	int status;

	/* The integers take the bits as they are. */
	if (kind == WGSL_TYPE_I32 || kind == WGSL_TYPE_U32) {
		result->integer = scalar_wrap(kind, bits);
		return 0;
	}

	/* Only the f32 is left. */
	if (kind != WGSL_TYPE_F32) {
		status = scalar_refuse(why, SCALAR_NOT_TYPE);
		return status;
	}

	/* A float that is not finite is no value of the language. */
	memcpy(&narrow, &bits, sizeof(narrow));
	finite = isfinite(narrow);
	if (finite == 0) {
		status = scalar_refuse(why, SCALAR_NOT_FINITE);
		return status;
	}
	result->number = narrow;

	/* Succeeded: the scalar of the bits. */
	return 0;
}

/* Gives the text of a refusal and EINVAL. */
static int
scalar_refuse(
	const char **why,
	const char *text)
{
	/* The caller reports the text at the place of the expression. */
	*why = text;
	return EINVAL;
}

/* Whether a kind is held as a floating point number. */
static int
scalar_is_float(
	uint32_t kind)
{
	/* f32, f16 and the abstract float. */
	switch (kind) {
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		return 1;
	default:
		return 0;
	}
}

/* Whether an operator compares its sides. */
static int
scalar_is_comparison(
	enum wgsl_token_kind operator)
{
	/* The equalities and the orders. */
	switch (operator) {
	case WGSL_TOKEN_EQUAL:
	case WGSL_TOKEN_NOT_EQUAL:
	case WGSL_TOKEN_LESS:
	case WGSL_TOKEN_LESS_EQUAL:
	case WGSL_TOKEN_GREATER:
	case WGSL_TOKEN_GREATER_EQUAL:
		return 1;
	default:
		return 0;
	}
}

/* Gives the value of an i32 or a u32 that has the low 32 bits of a word. */
static int64_t
scalar_wrap(
	uint32_t kind,
	uint64_t bits)
{
	uint32_t low;

	/* A u32 is its bits; an i32 with the top bit set is below zero. */
	low = (uint32_t)bits;
	if (kind == WGSL_TYPE_I32 && low > (uint32_t)INT32_MAX)
		return (int64_t)low - SCALAR_U32_SPAN;

	/* Succeeded: the value of the bits. */
	return (int64_t)low;
}

/* Gives the int64 that has the bits of a word. */
static int64_t
scalar_signed(
	uint64_t bits)
{
	/* A word with the top bit set is below zero. */
	if (bits > (uint64_t)INT64_MAX)
		return -(int64_t)~bits - 1;

	/* Succeeded: the word as it is. */
	return (int64_t)bits;
}

/* Refuses an integer outside the range of an i32 or a u32. */
static int
scalar_integer_check(
	uint32_t kind,
	int64_t value,
	const char **why)
{
	int status;

	/* The range of an i32. */
	if (kind == WGSL_TYPE_I32 && (value < INT32_MIN || value > INT32_MAX)) {
		status = scalar_refuse(why, SCALAR_NOT_I32);
		return status;
	}

	/* The range of a u32. */
	if (kind == WGSL_TYPE_U32 && (value < 0 || value > (int64_t)UINT32_MAX)) {
		status = scalar_refuse(why, SCALAR_NOT_U32);
		return status;
	}

	/* Succeeded: the type holds the value. */
	return 0;
}

/* Constructs an i32 or a u32 from a scalar. */
static int
scalar_cast_integer(
	uint32_t from,
	uint32_t to,
	union wgsl_slot value,
	union wgsl_slot *result,
	const char **why)
{
	double truncated;
	double lowest;
	double highest;
	int not_a_number;
	int status;

	/* An abstract integer must be held by the type. */
	if (from == WGSL_TYPE_ABSTRACT_INT) {
		status = scalar_integer_check(to, value.integer, why);
		if (status != 0)
			return status;
		result->integer = value.integer;
		return 0;
	}

	/* A bool and the 32-bit integers keep their bits. */
	if (from == WGSL_TYPE_BOOL || from == WGSL_TYPE_I32 || from == WGSL_TYPE_U32) {
		result->integer = scalar_wrap(to, (uint64_t)value.integer);
		return 0;
	}

	/* A floating point number is truncated and clamped; constants are never NaN. */
	not_a_number = isnan(value.number);
	if (not_a_number != 0) {
		status = scalar_refuse(why, SCALAR_NOT_FINITE);
		return status;
	}
	lowest = (double)INT32_MIN;
	highest = (double)INT32_MAX;
	if (to == WGSL_TYPE_U32) {
		lowest = 0.0;
		highest = (double)UINT32_MAX;
	}

	/* A concrete number is clamped to the range that its own type holds. */
	if (from != WGSL_TYPE_ABSTRACT_FLOAT) {
		highest = SCALAR_I32_HIGHEST_FLOAT;
		if (to == WGSL_TYPE_U32)
			highest = SCALAR_U32_HIGHEST_FLOAT;
	}

	/* The conversion to int64 is made only inside the range. */
	truncated = trunc(value.number);
	if (truncated < lowest)
		truncated = lowest;
	if (truncated > highest)
		truncated = highest;
	result->integer = (int64_t)truncated;

	/* Succeeded: the integer. */
	return 0;
}

/* Constructs an f32 or an f16 from a scalar. */
static int
scalar_cast_float(
	uint32_t from,
	uint32_t to,
	union wgsl_slot value,
	union wgsl_slot *result,
	const char **why)
{
	double number;
	int floating;
	int status;

	/* f32(e) takes a concrete scalar, so an abstract integer becomes an i32 first. */
	if (from == WGSL_TYPE_ABSTRACT_INT && to == WGSL_TYPE_F32) {
		status = scalar_integer_check(WGSL_TYPE_I32, value.integer, why);
		if (status != 0)
			return status;
	}

	/* A bool and an i32 or u32 are exact in double; a larger integer stays too large for any type it does not fit. */
	floating = scalar_is_float(from);
	number = value.number;
	if (!floating)
		number = (double)value.integer;

	/* Rounds to the type once. */
	status = wgsl_scalar_round(to, number, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the floating point number. */
	return 0;
}

/* Gives the bool of a comparison, from which side is less (-1), equal (0) or greater (1). */
static int
scalar_compare(
	enum wgsl_token_kind operator,
	int order,
	union wgsl_slot *result,
	const char **why)
{
	int holds;
	int status;

	/* Each comparison holds for some of the three orders. */
	holds = 0;
	switch (operator) {
	case WGSL_TOKEN_EQUAL:
		if (order == 0)
			holds = 1;
		break;
	case WGSL_TOKEN_NOT_EQUAL:
		if (order != 0)
			holds = 1;
		break;
	case WGSL_TOKEN_LESS:
		if (order < 0)
			holds = 1;
		break;
	case WGSL_TOKEN_LESS_EQUAL:
		if (order <= 0)
			holds = 1;
		break;
	case WGSL_TOKEN_GREATER:
		if (order > 0)
			holds = 1;
		break;
	case WGSL_TOKEN_GREATER_EQUAL:
		if (order >= 0)
			holds = 1;
		break;
	default:
		status = scalar_refuse(why, SCALAR_NOT_OPERATOR);
		return status;
	}
	result->integer = holds;

	/* Succeeded: the bool of the comparison. */
	return 0;
}

/* Applies an operator to two bools: the equalities and the logical operators. */
static int
scalar_binary_bool(
	enum wgsl_token_kind operator,
	int64_t left,
	int64_t right,
	union wgsl_slot *result,
	const char **why)
{
	int status;

	/* The bit operators and the short-circuit ones give the same value on two known sides. */
	switch (operator) {
	case WGSL_TOKEN_AND:
	case WGSL_TOKEN_AND_AND:
		result->integer = left & right;
		break;
	case WGSL_TOKEN_OR:
	case WGSL_TOKEN_OR_OR:
		result->integer = left | right;
		break;
	case WGSL_TOKEN_CARET:
		result->integer = left ^ right;
		break;
	case WGSL_TOKEN_EQUAL:
		result->integer = 0;
		if (left == right)
			result->integer = 1;
		break;
	case WGSL_TOKEN_NOT_EQUAL:
		result->integer = 0;
		if (left != right)
			result->integer = 1;
		break;
	default:
		status = scalar_refuse(why, SCALAR_NOT_OPERATOR);
		return status;
	}

	/* Succeeded: the bool. */
	return 0;
}

/* Applies an operator to two i32 or u32, which wrap around. */
static int
scalar_binary_concrete(
	enum wgsl_token_kind operator,
	uint32_t kind,
	int64_t left,
	int64_t right,
	union wgsl_slot *result,
	const char **why)
{
	int comparison;
	int divides;
	int order;
	int status;

	/* A comparison is of the values, which an int64 holds for both types. */
	comparison = scalar_is_comparison(operator);
	if (comparison) {
		order = 0;
		if (left < right)
			order = -1;
		if (left > right)
			order = 1;
		status = scalar_compare(operator, order, result, why);
		if (status != 0)
			return status;
		return 0;
	}

	/* A division by zero, and the one division an i32 cannot hold, are errors. */
	divides = 0;
	if (operator == WGSL_TOKEN_SLASH || operator == WGSL_TOKEN_PERCENT)
		divides = 1;
	if (divides && right == 0) {
		status = scalar_refuse(why, SCALAR_ZERO_DIVIDE);
		return status;
	}
	if (divides && kind == WGSL_TYPE_I32 && left == INT32_MIN && right == -1) {
		status = scalar_refuse(why, SCALAR_NOT_I32);
		return status;
	}

	/* The other operators work on the bits, which gives the wrapped result. */
	switch (operator) {
	case WGSL_TOKEN_PLUS:
		result->integer = scalar_wrap(kind, (uint64_t)left + (uint64_t)right);
		break;
	case WGSL_TOKEN_MINUS:
		result->integer = scalar_wrap(kind, (uint64_t)left - (uint64_t)right);
		break;
	case WGSL_TOKEN_STAR:
		result->integer = scalar_wrap(kind, (uint64_t)left * (uint64_t)right);
		break;
	case WGSL_TOKEN_SLASH:
		result->integer = left / right;
		break;
	case WGSL_TOKEN_PERCENT:
		result->integer = left % right;
		break;
	case WGSL_TOKEN_AND:
		result->integer = scalar_wrap(kind, (uint64_t)left & (uint64_t)right);
		break;
	case WGSL_TOKEN_OR:
		result->integer = scalar_wrap(kind, (uint64_t)left | (uint64_t)right);
		break;
	case WGSL_TOKEN_CARET:
		result->integer = scalar_wrap(kind, (uint64_t)left ^ (uint64_t)right);
		break;
	default:
		status = scalar_refuse(why, SCALAR_NOT_OPERATOR);
		return status;
	}

	/* Succeeded: the integer. */
	return 0;
}

/* Applies an operator to two abstract integers, which must not overflow 64 bits. */
static int
scalar_binary_abstract(
	enum wgsl_token_kind operator,
	int64_t left,
	int64_t right,
	union wgsl_slot *result,
	const char **why)
{
	int comparison;
	int overflows;
	int order;
	int status;

	/* A comparison never overflows. */
	comparison = scalar_is_comparison(operator);
	if (comparison) {
		order = 0;
		if (left < right)
			order = -1;
		if (left > right)
			order = 1;
		status = scalar_compare(operator, order, result, why);
		if (status != 0)
			return status;
		return 0;
	}

	/* A division by zero is an error before anything else. */
	if ((operator == WGSL_TOKEN_SLASH || operator == WGSL_TOKEN_PERCENT) && right == 0) {
		status = scalar_refuse(why, SCALAR_ZERO_DIVIDE);
		return status;
	}

	/* The result must be an int64. */
	overflows = scalar_abstract_overflows(operator, left, right);
	if (overflows) {
		status = scalar_refuse(why, SCALAR_NOT_64);
		return status;
	}

	/* The operators on integers that are now known to be safe in C. */
	switch (operator) {
	case WGSL_TOKEN_PLUS:
		result->integer = left + right;
		break;
	case WGSL_TOKEN_MINUS:
		result->integer = left - right;
		break;
	case WGSL_TOKEN_STAR:
		result->integer = left * right;
		break;
	case WGSL_TOKEN_SLASH:
		result->integer = left / right;
		break;
	case WGSL_TOKEN_PERCENT:
		result->integer = left % right;
		break;
	case WGSL_TOKEN_AND:
		result->integer = left & right;
		break;
	case WGSL_TOKEN_OR:
		result->integer = left | right;
		break;
	case WGSL_TOKEN_CARET:
		result->integer = left ^ right;
		break;
	default:
		status = scalar_refuse(why, SCALAR_NOT_OPERATOR);
		return status;
	}

	/* Succeeded: the integer. */
	return 0;
}

/* Whether an arithmetic operator on two int64 overflows them; a division by zero has been refused. */
static int
scalar_abstract_overflows(
	enum wgsl_token_kind operator,
	int64_t left,
	int64_t right)
{
	/* Each operator can pass an end of the range in its own way. */
	switch (operator) {
	case WGSL_TOKEN_PLUS:
		/* A sum passes an end only when both sides point to it. */
		if (right > 0 && left > INT64_MAX - right)
			return 1;
		if (right < 0 && left < INT64_MIN - right)
			return 1;
		break;
	case WGSL_TOKEN_MINUS:
		/* A difference passes an end only when the sides point apart. */
		if (right < 0 && left > INT64_MAX + right)
			return 1;
		if (right > 0 && left < INT64_MIN + right)
			return 1;
		break;
	case WGSL_TOKEN_STAR:
		/* A product is compared by dividing the end it would pass by one side. */
		if (left > 0 && right > 0 && left > INT64_MAX / right)
			return 1;
		if (left > 0 && right < 0 && right < INT64_MIN / left)
			return 1;
		if (left < 0 && right > 0 && left < INT64_MIN / right)
			return 1;
		if (left < 0 && right < 0 && right < INT64_MAX / left)
			return 1;
		break;
	case WGSL_TOKEN_SLASH:
	case WGSL_TOKEN_PERCENT:
		/* The smallest integer divided by -1 has no quotient in 64 bits. */
		if (left == INT64_MIN && right == -1)
			return 1;
		break;
	default:
		break;
	}

	/* The result is an int64. */
	return 0;
}

/* Applies an operator to two floating point numbers, rounding the exact result to the kind. */
static int
scalar_binary_float(
	enum wgsl_token_kind operator,
	uint32_t kind,
	double left,
	double right,
	union wgsl_slot *result,
	const char **why)
{
	double exact;
	int comparison;
	int order;
	int status;

	/* A comparison is of the numbers; a -0 equals a 0. */
	comparison = scalar_is_comparison(operator);
	if (comparison) {
		order = 0;
		if (left < right)
			order = -1;
		if (left > right)
			order = 1;
		status = scalar_compare(operator, order, result, why);
		if (status != 0)
			return status;
		return 0;
	}

	/* A division by zero is an error of its own. */
	if ((operator == WGSL_TOKEN_SLASH || operator == WGSL_TOKEN_PERCENT) && right == 0.0) {
		status = scalar_refuse(why, SCALAR_ZERO_DIVIDE);
		return status;
	}

	/* The remainder is exact, and the others are rounded once from double. */
	switch (operator) {
	case WGSL_TOKEN_PLUS:
		exact = left + right;
		break;
	case WGSL_TOKEN_MINUS:
		exact = left - right;
		break;
	case WGSL_TOKEN_STAR:
		exact = left * right;
		break;
	case WGSL_TOKEN_SLASH:
		exact = left / right;
		break;
	case WGSL_TOKEN_PERCENT:
		exact = fmod(left, right);
		break;
	default:
		status = scalar_refuse(why, SCALAR_NOT_OPERATOR);
		return status;
	}
	status = wgsl_scalar_round(kind, exact, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the rounded number. */
	return 0;
}

/* Shifts an i32 or a u32. */
static int
scalar_shift_concrete(
	enum wgsl_token_kind operator,
	uint32_t kind,
	int64_t left,
	uint64_t count,
	union wgsl_slot *result,
	const char **why)
{
	uint32_t bits;
	uint32_t top;
	uint32_t mask;
	uint32_t shift;
	int status;

	/* A shift as wide as the type or wider is an error. */
	if (count >= SCALAR_BITS_32) {
		status = scalar_refuse(why, SCALAR_SHIFT_WIDE);
		return status;
	}
	shift = (uint32_t)count;

	/* A right shift brings in copies of the sign, which a u32 has none of. */
	if (operator == WGSL_TOKEN_SHIFT_RIGHT) {
		result->integer = scalar_shift_down(left, shift);
		return 0;
	}

	/* A left shift must not change the sign of an i32, or lose a set bit of a u32. */
	bits = (uint32_t)left;
	if (kind == WGSL_TYPE_I32) {
		top = bits >> (SCALAR_BITS_32 - 1U - shift);
		mask = UINT32_MAX >> (SCALAR_BITS_32 - 1U - shift);
		if (top != 0 && top != mask) {
			status = scalar_refuse(why, SCALAR_SHIFT_LOSES);
			return status;
		}
	} else if (shift > 0) {
		top = bits >> (SCALAR_BITS_32 - shift);
		if (top != 0) {
			status = scalar_refuse(why, SCALAR_SHIFT_LOSES);
			return status;
		}
	}
	result->integer = scalar_wrap(kind, (uint64_t)bits << shift);

	/* Succeeded: the shifted value. */
	return 0;
}

/* Shifts an abstract integer, whose width is 64 bits to the left and unbounded to the right. */
static int
scalar_shift_abstract(
	enum wgsl_token_kind operator,
	int64_t left,
	uint64_t count,
	union wgsl_slot *result,
	const char **why)
{
	uint64_t bits;
	uint64_t top;
	uint64_t mask;
	uint32_t shift;
	int status;

	/* A right shift by 64 or more leaves only the sign. */
	if (operator == WGSL_TOKEN_SHIFT_RIGHT) {
		if (count >= SCALAR_BITS_64) {
			result->integer = 0;
			if (left < 0)
				result->integer = -1;
			return 0;
		}
		result->integer = scalar_shift_down(left, (uint32_t)count);
		return 0;
	}

	/* A left shift by 64 or more keeps only a zero. */
	if (count >= SCALAR_BITS_64) {
		if (left != 0) {
			status = scalar_refuse(why, SCALAR_SHIFT_LOSES);
			return status;
		}
		result->integer = 0;
		return 0;
	}

	/* The bits that leave, and the new sign bit, must all be the old sign. */
	shift = (uint32_t)count;
	bits = (uint64_t)left;
	top = bits >> (SCALAR_BITS_64 - 1U - shift);
	mask = UINT64_MAX >> (SCALAR_BITS_64 - 1U - shift);
	if (top != 0 && top != mask) {
		status = scalar_refuse(why, SCALAR_SHIFT_LOSES);
		return status;
	}
	result->integer = scalar_signed(bits << shift);

	/* Succeeded: the shifted value. */
	return 0;
}

/* Shifts a value right by less than 64 bits, bringing in its sign. */
static int64_t
scalar_shift_down(
	int64_t value,
	uint32_t count)
{
	/* A negative value is complemented, shifted as a positive one and complemented back. */
	if (value < 0)
		return ~(~value >> count);

	/* Succeeded: a positive value shifts in zeros. */
	return value >> count;
}
