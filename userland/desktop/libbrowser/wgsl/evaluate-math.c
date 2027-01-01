/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The floating point built-in functions of WGSL: the ones of one component,
 * the ones of whole vectors and matrices, and frexp and modf.
 *
 * Numbers are held in double.  Each operation of a formula of the language is
 * rounded to the kind, so that the result is what the type's own arithmetic
 * gives; a function of the maths library is rounded once, from its double.
 * An argument outside a function's domain is refused before the library is
 * asked, and a result the type cannot hold is refused by the rounding.
 */

#include "wgsl/evaluate.h"
#include "wgsl/names.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* One radian in degrees, and one degree in radians. */
#define MATH_DEGREES		57.29577951308232
#define MATH_RADIANS		0.017453292519943295

/* From here on every double is a whole number. */
#define MATH_WHOLE		4503599627370496.0

/* The least exponent of 2 of ldexp that need be kept apart from zero. */
#define MATH_LEAST_EXPONENT	(-2200)

static int math_refuse(const char **why);
static int math_library(uint32_t function, const union wgsl_slot *arguments, double *exact, const char **why);
static int math_apply(enum wgsl_token_kind operator, uint32_t kind, union wgsl_slot left, union wgsl_slot right, union wgsl_slot *result, const char **why);
static int math_fma(uint32_t kind, const union wgsl_slot *arguments, union wgsl_slot *result, const char **why);
static int math_mix(uint32_t kind, const union wgsl_slot *arguments, union wgsl_slot *result, const char **why);
static int math_smoothstep(uint32_t kind, const union wgsl_slot *arguments, union wgsl_slot *result, const char **why);
static double math_round_even(double number);
static int math_dot(uint32_t kind, const union wgsl_slot *left, const union wgsl_slot *right, uint32_t count, union wgsl_slot *result, const char **why);
static double math_largest(const union wgsl_slot *values, uint32_t count);
static int math_length(uint32_t kind, const union wgsl_slot *values, uint32_t count, union wgsl_slot *result, const char **why);
static int math_distance(uint32_t kind, const struct wgsl_operand *operands, union wgsl_slot *result, const char **why);
static int math_normalize(uint32_t kind, const union wgsl_slot *values, uint32_t count, union wgsl_slot *result, const char **why);
static int math_face_forward(uint32_t kind, const struct wgsl_operand *operands, union wgsl_slot *result, const char **why);
static int math_reflect(uint32_t kind, const struct wgsl_operand *operands, union wgsl_slot *result, const char **why);
static int math_refract(uint32_t kind, const struct wgsl_operand *operands, union wgsl_slot *result, const char **why);
static int math_cross(uint32_t kind, const union wgsl_slot *left, const union wgsl_slot *right, union wgsl_slot *result, const char **why);
static void math_minor(const union wgsl_slot *matrix, uint32_t size, uint32_t row, union wgsl_slot *minor);
static int math_determinant2(uint32_t kind, const union wgsl_slot *matrix, union wgsl_slot *result, const char **why);
static int math_determinant3(uint32_t kind, const union wgsl_slot *matrix, union wgsl_slot *result, const char **why);
static int math_determinant4(uint32_t kind, const union wgsl_slot *matrix, union wgsl_slot *result, const char **why);
static int math_expand(uint32_t kind, const union wgsl_slot *matrix, uint32_t row, union wgsl_slot minor, union wgsl_slot *sum, const char **why);

/*
 * Gives one component of a floating point function from one component of each
 * of its arguments.
 */
int
wgsl_evaluate_real(
	uint32_t function,
	uint32_t kind,
	const union wgsl_slot *arguments,
	union wgsl_slot *result,
	const char **why)
{
	double first;
	double second;
	double exact;
	int64_t exponent;
	int status;

	/* Works out the exact result of the function, or the whole rounded one of a formula of several steps. */
	first = arguments[0].number;
	second = arguments[1].number;
	switch (function) {
	case WGSL_NAME_CEIL:
		exact = ceil(first);
		break;
	case WGSL_NAME_FLOOR:
		exact = floor(first);
		break;
	case WGSL_NAME_TRUNC:
		exact = trunc(first);
		break;
	case WGSL_NAME_ROUND:
		exact = math_round_even(first);
		break;
	case WGSL_NAME_ABS:
		exact = fabs(first);
		break;
	case WGSL_NAME_SIGN:
		exact = 0.0;
		if (first > 0.0)
			exact = 1.0;
		if (first < 0.0)
			exact = -1.0;
		break;
	case WGSL_NAME_MAX:
		/* e2 when e1 is less than it, e1 otherwise. */
		exact = first;
		if (first < second)
			exact = second;
		break;
	case WGSL_NAME_MIN:
		/* e2 when it is less than e1, e1 otherwise. */
		exact = first;
		if (second < first)
			exact = second;
		break;
	case WGSL_NAME_CLAMP:
		/* min(max(e, low), high); the bounds are already checked. */
		exact = first;
		if (exact < second)
			exact = second;
		if (arguments[2].number < exact)
			exact = arguments[2].number;
		break;
	case WGSL_NAME_SATURATE:
		exact = first;
		if (exact < 0.0)
			exact = 0.0;
		if (1.0 < exact)
			exact = 1.0;
		break;
	case WGSL_NAME_STEP:
		exact = 0.0;
		if (first <= second)
			exact = 1.0;
		break;
	case WGSL_NAME_DEGREES:
		exact = first * MATH_DEGREES;
		break;
	case WGSL_NAME_RADIANS:
		exact = first * MATH_RADIANS;
		break;
	case WGSL_NAME_FRACT:
		/* e - floor(e), rounded once, which may give 1. */
		exact = first - floor(first);
		break;
	case WGSL_NAME_LDEXP:
		/* A very small exponent is bounded before it becomes an int; it gives zero all the same. */
		exponent = arguments[1].integer;
		if (exponent < MATH_LEAST_EXPONENT)
			exponent = MATH_LEAST_EXPONENT;
		exact = ldexp(first, (int)exponent);
		break;
	case WGSL_NAME_FMA:
		status = math_fma(kind, arguments, result, why);
		if (status != 0)
			return status;
		return 0;
	case WGSL_NAME_MIX:
		status = math_mix(kind, arguments, result, why);
		if (status != 0)
			return status;
		return 0;
	case WGSL_NAME_SMOOTHSTEP:
		status = math_smoothstep(kind, arguments, result, why);
		if (status != 0)
			return status;
		return 0;
	default:
		status = math_library(function, arguments, &exact, why);
		if (status != 0)
			return status;
		break;
	}

	/* The exact result is rounded to the kind, and refused when the type cannot hold it. */
	status = wgsl_scalar_round(kind, exact, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the component. */
	return 0;
}

/*
 * Gives the result of a function that works on whole vectors or matrices.
 */
int
wgsl_evaluate_geometry(
	uint32_t function,
	const struct wgsl_operand *operands,
	union wgsl_slot *result,
	uint32_t *result_count,
	const char **why)
{
	uint32_t kind;
	uint32_t count;
	uint32_t columns;
	uint32_t column;
	uint32_t row;
	int status;

	/* The first argument gives the kind and the shape, and each function its own size of result. */
	kind = operands[0].kind;
	count = operands[0].rows;
	columns = operands[0].columns;
	*result_count = count;
	switch (function) {
	case WGSL_NAME_DOT:
		*result_count = 1;
		status = math_dot(kind, operands[0].slots, operands[1].slots, count, result, why);
		break;
	case WGSL_NAME_LENGTH:
		*result_count = 1;
		status = math_length(kind, operands[0].slots, count, result, why);
		break;
	case WGSL_NAME_DISTANCE:
		*result_count = 1;
		status = math_distance(kind, operands, result, why);
		break;
	case WGSL_NAME_NORMALIZE:
		status = math_normalize(kind, operands[0].slots, count, result, why);
		break;
	case WGSL_NAME_FACE_FORWARD:
		status = math_face_forward(kind, operands, result, why);
		break;
	case WGSL_NAME_REFLECT:
		status = math_reflect(kind, operands, result, why);
		break;
	case WGSL_NAME_REFRACT:
		status = math_refract(kind, operands, result, why);
		break;
	case WGSL_NAME_CROSS:
		status = math_cross(kind, operands[0].slots, operands[1].slots, result, why);
		break;
	case WGSL_NAME_DETERMINANT:
		/* A square matrix of 2 to 4 columns. */
		*result_count = 1;
		if (columns == 2U)
			status = math_determinant2(kind, operands[0].slots, result, why);
		else if (columns == 3U)
			status = math_determinant3(kind, operands[0].slots, result, why);
		else
			status = math_determinant4(kind, operands[0].slots, result, why);
		break;
	default:
		/* transpose: the columns of the result are the rows of the argument. */
		*result_count = columns * count;
		for (row = 0; row < count; row++) {
			for (column = 0; column < columns; column++)
				result[row * columns + column] = operands[0].slots[column * count + row];
		}
		status = 0;
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the result of the function. */
	return 0;
}

/*
 * Gives the result structure of frexp or modf: the components of fract, then
 * those of exp or whole.
 */
int
wgsl_evaluate_split(
	uint32_t function,
	const struct wgsl_operand *operand,
	union wgsl_slot *result,
	uint32_t *result_count,
	const char **why)
{
	double number;
	double fraction;
	double whole;
	uint32_t lane;
	uint32_t lanes;
	int exponent;
	int status;

	/* Splits each component. */
	lanes = operand->columns * operand->rows;
	for (lane = 0; lane < lanes; lane++) {
		number = operand->slots[lane].number;
		if (function == WGSL_NAME_FREXP) {
			/* A fraction of [0.5, 1) in size and a whole exponent; a zero gives both zero. */
			fraction = frexp(number, &exponent);
			status = wgsl_scalar_round(operand->kind, fraction, &result[lane], why);
			if (status != 0)
				return status;
			result[lanes + lane].integer = exponent;
		} else {
			/* The whole part is towards zero, and the fraction is what is left. */
			whole = trunc(number);
			status = wgsl_scalar_round(operand->kind, number - whole, &result[lane], why);
			if (status != 0)
				return status;
			status = wgsl_scalar_round(operand->kind, whole, &result[lanes + lane], why);
			if (status != 0)
				return status;
		}
	}
	*result_count = lanes * 2U;

	/* Succeeded: both halves. */
	return 0;
}

/* Refuses an argument outside a function's domain. */
static int
math_refuse(
	const char **why)
{
	/* The caller reports the text at the place of the call. */
	*why = WGSL_EVALUATE_OUTSIDE;
	return EINVAL;
}

/* A function of the maths library, refused outside its domain; its double is not yet rounded. */
static int
math_library(
	uint32_t function,
	const union wgsl_slot *arguments,
	double *exact,
	const char **why)
{
	double first;
	double second;
	double magnitude;
	int outside;
	int status;

	/* The arguments, and the size of the first one. */
	first = arguments[0].number;
	second = arguments[1].number;
	magnitude = fabs(first);

	/* Each domain is the specification's. */
	outside = 0;
	switch (function) {
	case WGSL_NAME_ACOS:
	case WGSL_NAME_ASIN:
		if (magnitude > 1.0)
			outside = 1;
		break;
	case WGSL_NAME_ATANH:
		/* -1 and 1 give infinities, so they are outside too. */
		if (magnitude >= 1.0)
			outside = 1;
		break;
	case WGSL_NAME_ACOSH:
		if (first < 1.0)
			outside = 1;
		break;
	case WGSL_NAME_INVERSE_SQRT:
	case WGSL_NAME_LOG:
	case WGSL_NAME_LOG2:
		if (first <= 0.0)
			outside = 1;
		break;
	case WGSL_NAME_SQRT:
		if (first < 0.0)
			outside = 1;
		break;
	case WGSL_NAME_POW:
		/*
		 * Zero to the power of zero has no value: it may be worked out as exp2(e2 * log2(e1)).
		 * Zero to a power below zero is infinite, which the rounding refuses.
		 */
		if (first < 0.0)
			outside = 1;
		if (first == 0.0 && second == 0.0)
			outside = 1;
		break;
	default:
		break;
	}
	if (outside != 0) {
		status = math_refuse(why);
		return status;
	}

	/* The library's function. */
	switch (function) {
	case WGSL_NAME_ACOS:
		*exact = acos(first);
		break;
	case WGSL_NAME_ACOSH:
		*exact = acosh(first);
		break;
	case WGSL_NAME_ASIN:
		*exact = asin(first);
		break;
	case WGSL_NAME_ASINH:
		*exact = asinh(first);
		break;
	case WGSL_NAME_ATAN:
		*exact = atan(first);
		break;
	case WGSL_NAME_ATANH:
		*exact = atanh(first);
		break;
	case WGSL_NAME_ATAN2:
		*exact = atan2(first, second);
		break;
	case WGSL_NAME_COS:
		*exact = cos(first);
		break;
	case WGSL_NAME_COSH:
		*exact = cosh(first);
		break;
	case WGSL_NAME_EXP:
		*exact = exp(first);
		break;
	case WGSL_NAME_EXP2:
		*exact = exp2(first);
		break;
	case WGSL_NAME_INVERSE_SQRT:
		*exact = 1.0 / sqrt(first);
		break;
	case WGSL_NAME_LOG:
		*exact = log(first);
		break;
	case WGSL_NAME_LOG2:
		*exact = log2(first);
		break;
	case WGSL_NAME_POW:
		*exact = pow(first, second);
		break;
	case WGSL_NAME_SIN:
		*exact = sin(first);
		break;
	case WGSL_NAME_SINH:
		*exact = sinh(first);
		break;
	case WGSL_NAME_SQRT:
		*exact = sqrt(first);
		break;
	case WGSL_NAME_TAN:
		*exact = tan(first);
		break;
	case WGSL_NAME_TANH:
		*exact = tanh(first);
		break;
	default:
		*why = WGSL_EVALUATE_NOT_TAKEN;
		return EINVAL;
	}

	/* Succeeded: the function's double. */
	return 0;
}

/* One operation of a formula, rounded to the kind as the language's arithmetic does. */
static int
math_apply(
	enum wgsl_token_kind operator,
	uint32_t kind,
	union wgsl_slot left,
	union wgsl_slot right,
	union wgsl_slot *result,
	const char **why)
{
	int status;

	/* The scalar arithmetic rounds, wraps or refuses as the operator does. */
	status = wgsl_scalar_binary(operator, kind, left, right, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the rounded value. */
	return 0;
}

/* fma(e1, e2, e3): the product is rounded, then the sum. */
static int
math_fma(
	uint32_t kind,
	const union wgsl_slot *arguments,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot product;
	int status;

	/* The product is rounded on its own, not fused with the sum. */
	status = math_apply(WGSL_TOKEN_STAR, kind, arguments[0], arguments[1], &product, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_PLUS, kind, product, arguments[2], result, why);
	if (status != 0)
		return status;

	/* Succeeded: the sum. */
	return 0;
}

/* mix(e1, e2, e3): e1 * (1 - e3) + e2 * e3. */
static int
math_mix(
	uint32_t kind,
	const union wgsl_slot *arguments,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot one;
	union wgsl_slot rest;
	union wgsl_slot near;
	union wgsl_slot far;
	int status;

	/* Each operation of the formula in turn. */
	one.number = 1.0;
	status = math_apply(WGSL_TOKEN_MINUS, kind, one, arguments[2], &rest, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_STAR, kind, arguments[0], rest, &near, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_STAR, kind, arguments[1], arguments[2], &far, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_PLUS, kind, near, far, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the blend. */
	return 0;
}

/* smoothstep(edge0, edge1, x): t * t * (3 - 2 * t), where t is (x - edge0) / (edge1 - edge0) in [0, 1]. */
static int
math_smoothstep(
	uint32_t kind,
	const union wgsl_slot *arguments,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot distance;
	union wgsl_slot width;
	union wgsl_slot along;
	union wgsl_slot twice;
	union wgsl_slot shape;
	union wgsl_slot square;
	union wgsl_slot two;
	union wgsl_slot three;
	int status;

	/* How far x is along the way from edge0 to edge1. */
	status = math_apply(WGSL_TOKEN_MINUS, kind, arguments[2], arguments[0], &distance, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_MINUS, kind, arguments[1], arguments[0], &width, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_SLASH, kind, distance, width, &along, why);
	if (status != 0)
		return status;

	/* Kept in [0, 1]. */
	if (along.number < 0.0)
		along.number = 0.0;
	if (1.0 < along.number)
		along.number = 1.0;

	/* The Hermite curve. */
	two.number = 2.0;
	status = math_apply(WGSL_TOKEN_STAR, kind, two, along, &twice, why);
	if (status != 0)
		return status;
	three.number = 3.0;
	status = math_apply(WGSL_TOKEN_MINUS, kind, three, twice, &shape, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_STAR, kind, along, along, &square, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_STAR, kind, square, shape, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the step. */
	return 0;
}

/* The whole number nearest to a number, the even one when two are as near, whatever the rounding mode is. */
static double
math_round_even(
	double number)
{
	double magnitude;
	double below;
	double rest;
	double half;

	/* A large number is whole already. */
	magnitude = fabs(number);
	if (magnitude >= MATH_WHOLE)
		return number;

	/* The whole number below, and how far the number is past it. */
	below = floor(number);
	rest = number - below;
	if (rest > 0.5)
		return below + 1.0;
	if (rest < 0.5)
		return below;

	/* Halfway goes to the even neighbour. */
	half = fmod(below, 2.0);
	if (half != 0.0)
		return below + 1.0;

	/* Succeeded: the even whole number below. */
	return below;
}

/* The sum of the products of the components, each operation rounded (or wrapped, for integers). */
static int
math_dot(
	uint32_t kind,
	const union wgsl_slot *left,
	const union wgsl_slot *right,
	uint32_t count,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot sum;
	union wgsl_slot product;
	uint32_t index;
	int status;

	/* Adds the products from the first one on, so that no zero is added to it. */
	memset(&sum, 0, sizeof(sum));
	for (index = 0; index < count; index++) {
		status = math_apply(WGSL_TOKEN_STAR, kind, left[index], right[index], &product, why);
		if (status != 0)
			return status;
		if (index == 0U) {
			sum = product;
			continue;
		}
		status = math_apply(WGSL_TOKEN_PLUS, kind, sum, product, &sum, why);
		if (status != 0)
			return status;
	}
	*result = sum;

	/* Succeeded: the dot product. */
	return 0;
}

/* The largest component of a vector in size. */
static double
math_largest(
	const union wgsl_slot *values,
	uint32_t count)
{
	double largest;
	double magnitude;
	uint32_t index;

	/* Keeps the greatest size seen. */
	largest = 0.0;
	for (index = 0; index < count; index++) {
		magnitude = fabs(values[index].number);
		if (magnitude > largest)
			largest = magnitude;
	}

	/* Succeeded: the largest size. */
	return largest;
}

/* length: |e| of a scalar, or the square root of the sum of the squares, rounded once. */
static int
math_length(
	uint32_t kind,
	const union wgsl_slot *values,
	uint32_t count,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot square;
	double scale;
	double part;
	double sum;
	uint32_t index;
	int status;

	/* A scalar's length is its size. */
	if (count == 1U) {
		status = wgsl_scalar_round(kind, fabs(values[0].number), result, why);
		if (status != 0)
			return status;
		return 0;
	}

	/* An abstract float must hold the sum of the squares itself, not only its root. */
	if (kind == WGSL_TYPE_ABSTRACT_FLOAT) {
		status = math_dot(kind, values, values, count, &square, why);
		if (status != 0)
			return status;
	}

	/* The squares of tiny abstract floats would lose digits, so they are taken of the parts of the largest one. */
	scale = 1.0;
	if (kind == WGSL_TYPE_ABSTRACT_FLOAT) {
		scale = math_largest(values, count);
		if (scale == 0.0)
			scale = 1.0;
	}
	sum = 0.0;
	for (index = 0; index < count; index++) {
		part = values[index].number / scale;
		sum += part * part;
	}
	status = wgsl_scalar_round(kind, sqrt(sum) * scale, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the length. */
	return 0;
}

/* distance(e1, e2): length(e1 - e2). */
static int
math_distance(
	uint32_t kind,
	const struct wgsl_operand *operands,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot difference[WGSL_MAX_LANES];
	uint32_t count;
	uint32_t index;
	int status;

	/* The differences are each rounded, as the subtraction of the vectors would be. */
	count = operands[0].rows;
	for (index = 0; index < count; index++) {
		status = math_apply(WGSL_TOKEN_MINUS, kind, operands[0].slots[index], operands[1].slots[index], &difference[index], why);
		if (status != 0)
			return status;
	}
	status = math_length(kind, difference, count, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the distance. */
	return 0;
}

/* normalize: each component divided by the length, rounded once; a vector of no length has no direction. */
static int
math_normalize(
	uint32_t kind,
	const union wgsl_slot *values,
	uint32_t count,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot square;
	double largest;
	double scale;
	double part;
	double sum;
	double length;
	uint32_t index;
	int status;

	/* The length divides the vector: the type must hold the sum of the squares, and it must not vanish in it. */
	status = math_dot(kind, values, values, count, &square, why);
	if (status != 0)
		return status;
	if (square.number == 0.0) {
		status = math_refuse(why);
		return status;
	}

	/* As length does, abstract floats are taken as parts of the largest one. */
	largest = math_largest(values, count);
	scale = 1.0;
	if (kind == WGSL_TYPE_ABSTRACT_FLOAT)
		scale = largest;
	sum = 0.0;
	for (index = 0; index < count; index++) {
		part = values[index].number / scale;
		sum += part * part;
	}
	length = sqrt(sum);
	for (index = 0; index < count; index++) {
		status = wgsl_scalar_round(kind, values[index].number / scale / length, &result[index], why);
		if (status != 0)
			return status;
	}

	/* Succeeded: the unit vector. */
	return 0;
}

/* faceForward(e1, e2, e3): e1 if dot(e2, e3) is negative, and -e1 otherwise. */
static int
math_face_forward(
	uint32_t kind,
	const struct wgsl_operand *operands,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot facing;
	uint32_t count;
	uint32_t index;
	int status;

	/* Which way the dot product faces chooses the sign. */
	count = operands[0].rows;
	status = math_dot(kind, operands[1].slots, operands[2].slots, count, &facing, why);
	if (status != 0)
		return status;
	for (index = 0; index < count; index++) {
		result[index] = operands[0].slots[index];
		if (facing.number >= 0.0)
			result[index].number = -result[index].number;
	}

	/* Succeeded: the oriented vector. */
	return 0;
}

/* reflect(e1, e2): e1 - 2 * dot(e2, e1) * e2. */
static int
math_reflect(
	uint32_t kind,
	const struct wgsl_operand *operands,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot facing;
	union wgsl_slot two;
	union wgsl_slot twice;
	union wgsl_slot scaled;
	uint32_t count;
	uint32_t index;
	int status;

	/* Twice the dot product, then e1 less that much of the normal. */
	count = operands[0].rows;
	status = math_dot(kind, operands[1].slots, operands[0].slots, count, &facing, why);
	if (status != 0)
		return status;
	two.number = 2.0;
	status = math_apply(WGSL_TOKEN_STAR, kind, two, facing, &twice, why);
	if (status != 0)
		return status;
	for (index = 0; index < count; index++) {
		status = math_apply(WGSL_TOKEN_STAR, kind, twice, operands[1].slots[index], &scaled, why);
		if (status != 0)
			return status;
		status = math_apply(WGSL_TOKEN_MINUS, kind, operands[0].slots[index], scaled, &result[index], why);
		if (status != 0)
			return status;
	}

	/* Succeeded: the reflected vector. */
	return 0;
}

/*
 * refract(e1, e2, e3): with k = 1 - e3 * e3 * (1 - dot(e2, e1) * dot(e2, e1)),
 * zero when k is negative, else e3 * e1 - (e3 * dot(e2, e1) + sqrt(k)) * e2.
 */
static int
math_refract(
	uint32_t kind,
	const struct wgsl_operand *operands,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot one;
	union wgsl_slot ratio;
	union wgsl_slot facing;
	union wgsl_slot facing_squared;
	union wgsl_slot across;
	union wgsl_slot ratio_squared;
	union wgsl_slot bent;
	union wgsl_slot remainder;
	union wgsl_slot along;
	union wgsl_slot root;
	union wgsl_slot weight;
	union wgsl_slot forward;
	union wgsl_slot backward;
	uint32_t count;
	uint32_t index;
	int status;

	/* The ratio of the indices of refraction is a scalar. */
	count = operands[0].rows;
	ratio = operands[2].slots[0];
	one.number = 1.0;

	/* k, one operation at a time. */
	status = math_dot(kind, operands[1].slots, operands[0].slots, count, &facing, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_STAR, kind, facing, facing, &facing_squared, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_MINUS, kind, one, facing_squared, &across, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_STAR, kind, ratio, ratio, &ratio_squared, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_STAR, kind, ratio_squared, across, &bent, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_MINUS, kind, one, bent, &remainder, why);
	if (status != 0)
		return status;

	/* Past the critical angle nothing is refracted. */
	if (remainder.number < 0.0) {
		for (index = 0; index < count; index++)
			result[index].number = 0.0;
		return 0;
	}

	/* The weight of the normal. */
	status = math_apply(WGSL_TOKEN_STAR, kind, ratio, facing, &along, why);
	if (status != 0)
		return status;
	status = wgsl_scalar_round(kind, sqrt(remainder.number), &root, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_PLUS, kind, along, root, &weight, why);
	if (status != 0)
		return status;

	/* e3 * e1 - weight * e2. */
	for (index = 0; index < count; index++) {
		status = math_apply(WGSL_TOKEN_STAR, kind, ratio, operands[0].slots[index], &forward, why);
		if (status != 0)
			return status;
		status = math_apply(WGSL_TOKEN_STAR, kind, weight, operands[1].slots[index], &backward, why);
		if (status != 0)
			return status;
		status = math_apply(WGSL_TOKEN_MINUS, kind, forward, backward, &result[index], why);
		if (status != 0)
			return status;
	}

	/* Succeeded: the refracted vector. */
	return 0;
}

/* cross(a, b): (a1*b2 - a2*b1, a2*b0 - a0*b2, a0*b1 - a1*b0). */
static int
math_cross(
	uint32_t kind,
	const union wgsl_slot *left,
	const union wgsl_slot *right,
	union wgsl_slot *result,
	const char **why)
{
	static const uint32_t pairs[3][2] = {{1, 2}, {2, 0}, {0, 1}};
	union wgsl_slot first;
	union wgsl_slot second;
	uint32_t index;
	uint32_t one;
	uint32_t other;
	int status;

	/* Each component comes from the two others. */
	for (index = 0; index < 3U; index++) {
		one = pairs[index][0];
		other = pairs[index][1];
		status = math_apply(WGSL_TOKEN_STAR, kind, left[one], right[other], &first, why);
		if (status != 0)
			return status;
		status = math_apply(WGSL_TOKEN_STAR, kind, left[other], right[one], &second, why);
		if (status != 0)
			return status;
		status = math_apply(WGSL_TOKEN_MINUS, kind, first, second, &result[index], why);
		if (status != 0)
			return status;
	}

	/* Succeeded: the cross product. */
	return 0;
}

/* The matrix left when the first column and one row are taken from a matrix held column by column. */
static void
math_minor(
	const union wgsl_slot *matrix,
	uint32_t size,
	uint32_t row,
	union wgsl_slot *minor)
{
	uint32_t column;
	uint32_t from;
	uint32_t at;

	/* Copies every other column without the row. */
	at = 0;
	for (column = 1; column < size; column++) {
		for (from = 0; from < size; from++) {
			if (from == row)
				continue;
			minor[at] = matrix[column * size + from];
			at++;
		}
	}
}

/* The determinant of a 2x2 matrix held column by column. */
static int
math_determinant2(
	uint32_t kind,
	const union wgsl_slot *matrix,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot first;
	union wgsl_slot second;
	int status;

	/* The product of one diagonal less that of the other. */
	status = math_apply(WGSL_TOKEN_STAR, kind, matrix[0], matrix[3], &first, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_STAR, kind, matrix[2], matrix[1], &second, why);
	if (status != 0)
		return status;
	status = math_apply(WGSL_TOKEN_MINUS, kind, first, second, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the determinant. */
	return 0;
}

/* The determinant of a 3x3 matrix, expanded along its first column. */
static int
math_determinant3(
	uint32_t kind,
	const union wgsl_slot *matrix,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot minor[4];
	union wgsl_slot smaller;
	union wgsl_slot sum;
	uint32_t row;
	int status;

	/* One term for each row of the column. */
	memset(&sum, 0, sizeof(sum));
	for (row = 0; row < 3U; row++) {
		math_minor(matrix, 3U, row, minor);
		status = math_determinant2(kind, minor, &smaller, why);
		if (status != 0)
			return status;
		status = math_expand(kind, matrix, row, smaller, &sum, why);
		if (status != 0)
			return status;
	}
	*result = sum;

	/* Succeeded: the determinant. */
	return 0;
}

/* The determinant of a 4x4 matrix, expanded along its first column. */
static int
math_determinant4(
	uint32_t kind,
	const union wgsl_slot *matrix,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot minor[9];
	union wgsl_slot smaller;
	union wgsl_slot sum;
	uint32_t row;
	int status;

	/* One term for each row of the column. */
	memset(&sum, 0, sizeof(sum));
	for (row = 0; row < 4U; row++) {
		math_minor(matrix, 4U, row, minor);
		status = math_determinant3(kind, minor, &smaller, why);
		if (status != 0)
			return status;
		status = math_expand(kind, matrix, row, smaller, &sum, why);
		if (status != 0)
			return status;
	}
	*result = sum;

	/* Succeeded: the determinant. */
	return 0;
}

/* Adds one term of an expansion: the element of the first column at a row times its minor, with alternating signs. */
static int
math_expand(
	uint32_t kind,
	const union wgsl_slot *matrix,
	uint32_t row,
	union wgsl_slot minor,
	union wgsl_slot *sum,
	const char **why)
{
	union wgsl_slot term;
	enum wgsl_token_kind operator;
	int status;

	/* The term of the row. */
	status = math_apply(WGSL_TOKEN_STAR, kind, matrix[row], minor, &term, why);
	if (status != 0)
		return status;

	/* The first term starts the sum. */
	if (row == 0U) {
		*sum = term;
		return 0;
	}

	/* The terms of the odd rows are subtracted. */
	operator = WGSL_TOKEN_PLUS;
	if ((row & 1U) != 0U)
		operator = WGSL_TOKEN_MINUS;
	status = math_apply(operator, kind, *sum, term, sum, why);
	if (status != 0)
		return status;

	/* Succeeded: the term is added. */
	return 0;
}
