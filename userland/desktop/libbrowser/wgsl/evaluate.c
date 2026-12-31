/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The values of the built-in functions of WGSL: the entry points, the split
 * into the files that work each function out, the logical and integer
 * functions, and the refusals that only some of a call's arguments make.
 *
 * A function that works component by component is called once for each
 * component of the result, with one scalar of each argument; a scalar
 * argument beside vectors gives its one value to every component.  The bits
 * of i32 and u32 are worked on as uint32_t.
 */

#include "wgsl/evaluate.h"
#include "wgsl/names.h"

#include <errno.h>
#include <string.h>

/* The texts of the refusals that the arguments alone make. */
#define EVALUATE_BOUNDS		"the low bound is above the high bound"
#define EVALUATE_EDGES		"the edges are the same"
#define EVALUATE_OUTSIDE_BITS	"the bits asked for are outside the value"
#define EVALUATE_EXPONENT	"the exponent is too large"

/* The most arguments a component-wise function has. */
#define EVALUATE_ARGUMENTS	4U

/* The bits of the integers. */
#define EVALUATE_BITS		32U

/* The exponent bias of each floating point format. */
#define EVALUATE_BIAS_F16	15
#define EVALUATE_BIAS_F32	127
#define EVALUATE_BIAS_ABSTRACT	1023

static int evaluate_refuse(const char **why, const char *text);
static int evaluate_integer_kind(uint32_t kind);
static int evaluate_boolean(uint32_t function, const struct wgsl_operand *operand, union wgsl_slot *result, uint32_t *result_count);
static int evaluate_select(const struct wgsl_operand *operands, union wgsl_slot *result, uint32_t *result_count);
static int evaluate_lanes(uint32_t function, const struct wgsl_operand *operands, uint32_t count, union wgsl_slot *result, uint32_t *result_count, const char **why);
static int evaluate_integer(uint32_t function, uint32_t kind, const union wgsl_slot *arguments, union wgsl_slot *result, const char **why);
static int evaluate_integer_order(uint32_t function, uint32_t kind, const union wgsl_slot *arguments, union wgsl_slot *result, const char **why);
static int evaluate_integer_bits(uint32_t function, uint32_t kind, const union wgsl_slot *arguments, union wgsl_slot *result, const char **why);
static uint32_t evaluate_extract(uint32_t kind, uint32_t bits, uint32_t offset, uint32_t count);
static uint32_t evaluate_insert(uint32_t bits, uint32_t inserted, uint32_t offset, uint32_t count);
static uint32_t evaluate_leading_zeros(uint32_t bits);
static uint32_t evaluate_trailing_zeros(uint32_t bits);
static uint32_t evaluate_one_bits(uint32_t bits);
static uint32_t evaluate_reversed(uint32_t bits);
static int evaluate_check_bounds(const struct wgsl_operand *low, const struct wgsl_operand *high, const char **why);
static int evaluate_check_edges(const struct wgsl_operand *first, const struct wgsl_operand *second, const char **why);
static int evaluate_check_range(const struct wgsl_operand *offset, const struct wgsl_operand *count, const char **why);
static int evaluate_check_exponent(uint32_t kind, const struct wgsl_operand *exponent, const char **why);

/*
 * Gives the result of a built-in function of the scalars of its arguments.
 *
 * Every argument's slots are present.  The result has room for
 * WGSL_MAX_LANES scalars; *result_count says how many it holds.  A refusal is
 * EINVAL with a static text in *why.
 */
int
wgsl_evaluate(
	uint32_t function,
	const struct wgsl_operand *operands,
	uint32_t count,
	union wgsl_slot *result,
	uint32_t *result_count,
	const char **why)
{
	int status;

	/* No built-in function with a value takes nothing. */
	*result_count = 0;
	if (count == 0U) {
		status = evaluate_refuse(why, WGSL_EVALUATE_NOT_TAKEN);
		return status;
	}

	/* What the arguments alone make wrong is refused first, in one place. */
	status = wgsl_evaluate_check(function, operands, count, why);
	if (status != 0)
		return status;

	/* The functions of whole vectors and matrices, and the packing ones, have their own files. */
	switch (function) {
	case WGSL_NAME_ALL:
	case WGSL_NAME_ANY:
		status = evaluate_boolean(function, &operands[0], result, result_count);
		break;
	case WGSL_NAME_SELECT:
		status = evaluate_select(operands, result, result_count);
		break;
	case WGSL_NAME_FREXP:
	case WGSL_NAME_MODF:
		status = wgsl_evaluate_split(function, &operands[0], result, result_count, why);
		break;
	case WGSL_NAME_CROSS:
	case WGSL_NAME_DETERMINANT:
	case WGSL_NAME_DISTANCE:
	case WGSL_NAME_DOT:
	case WGSL_NAME_FACE_FORWARD:
	case WGSL_NAME_LENGTH:
	case WGSL_NAME_NORMALIZE:
	case WGSL_NAME_REFLECT:
	case WGSL_NAME_REFRACT:
	case WGSL_NAME_TRANSPOSE:
		status = wgsl_evaluate_geometry(function, operands, result, result_count, why);
		break;
	case WGSL_NAME_DOT4_U8_PACKED:
	case WGSL_NAME_DOT4_I8_PACKED:
	case WGSL_NAME_QUANTIZE_TO_F16:
	case WGSL_NAME_PACK4X8SNORM:
	case WGSL_NAME_PACK4X8UNORM:
	case WGSL_NAME_PACK4X_I8:
	case WGSL_NAME_PACK4X_U8:
	case WGSL_NAME_PACK4X_I8_CLAMP:
	case WGSL_NAME_PACK4X_U8_CLAMP:
	case WGSL_NAME_PACK2X16SNORM:
	case WGSL_NAME_PACK2X16UNORM:
	case WGSL_NAME_PACK2X16FLOAT:
	case WGSL_NAME_UNPACK4X8SNORM:
	case WGSL_NAME_UNPACK4X8UNORM:
	case WGSL_NAME_UNPACK4X_I8:
	case WGSL_NAME_UNPACK4X_U8:
	case WGSL_NAME_UNPACK2X16SNORM:
	case WGSL_NAME_UNPACK2X16UNORM:
	case WGSL_NAME_UNPACK2X16FLOAT:
		status = wgsl_evaluate_packed(function, operands, result, result_count, why);
		break;
	default:
		status = evaluate_lanes(function, operands, count, result, result_count, why);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the scalars of the result. */
	return 0;
}

/*
 * Refuses a call whose known arguments already make it wrong, whatever the
 * others are: bounds or edges, the bits of extractBits and insertBits, and the
 * exponent of ldexp.
 */
int
wgsl_evaluate_check(
	uint32_t function,
	const struct wgsl_operand *operands,
	uint32_t count,
	const char **why)
{
	int status;

	/* Each of these needs only some of its arguments. */
	status = 0;
	switch (function) {
	case WGSL_NAME_CLAMP:
		if (count >= 3U && operands[1].slots != NULL && operands[2].slots != NULL)
			status = evaluate_check_bounds(&operands[1], &operands[2], why);
		break;
	case WGSL_NAME_SMOOTHSTEP:
		if (count >= 2U && operands[0].slots != NULL && operands[1].slots != NULL)
			status = evaluate_check_edges(&operands[0], &operands[1], why);
		break;
	case WGSL_NAME_EXTRACT_BITS:
		if (count >= 3U && operands[1].slots != NULL && operands[2].slots != NULL)
			status = evaluate_check_range(&operands[1], &operands[2], why);
		break;
	case WGSL_NAME_INSERT_BITS:
		if (count >= 4U && operands[2].slots != NULL && operands[3].slots != NULL)
			status = evaluate_check_range(&operands[2], &operands[3], why);
		break;
	case WGSL_NAME_LDEXP:
		if (count >= 2U && operands[1].slots != NULL)
			status = evaluate_check_exponent(operands[0].kind, &operands[1], why);
		break;
	default:
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: nothing known is wrong. */
	return 0;
}

/*
 * Gives the scalar of an argument for one component of the result.
 */
union wgsl_slot
wgsl_evaluate_lane(
	const struct wgsl_operand *operand,
	uint32_t lane)
{
	/* A scalar beside vectors gives its one value to every component. */
	if (operand->columns * operand->rows == 1U)
		return operand->slots[0];

	/* Succeeded: the component of the argument. */
	return operand->slots[lane];
}

/* Gives the text of a refusal and EINVAL. */
static int
evaluate_refuse(
	const char **why,
	const char *text)
{
	/* The caller reports the text at the place of the call. */
	*why = text;
	return EINVAL;
}

/* Whether a kind is held as an integer (a bool is not one). */
static int
evaluate_integer_kind(
	uint32_t kind)
{
	/* i32, u32 and the abstract integer. */
	switch (kind) {
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_ABSTRACT_INT:
		return 1;
	default:
		return 0;
	}
}

/* all and any of a bool or a vector of bools. */
static int
evaluate_boolean(
	uint32_t function,
	const struct wgsl_operand *operand,
	union wgsl_slot *result,
	uint32_t *result_count)
{
	uint32_t lane;
	uint32_t trues;
	uint32_t lanes;
	int64_t value;

	/* Counts the components that are true. */
	trues = 0;
	lanes = operand->columns * operand->rows;
	for (lane = 0; lane < lanes; lane++) {
		if (operand->slots[lane].integer != 0)
			trues++;
	}

	/* all wants every one, any at least one. */
	value = 0;
	if (function == WGSL_NAME_ALL && trues == lanes)
		value = 1;
	if (function == WGSL_NAME_ANY && trues != 0U)
		value = 1;
	result[0].integer = value;
	*result_count = 1;

	/* Succeeded: the bool. */
	return 0;
}

/* select(f, t, cond): t where cond is true, f where it is not. */
static int
evaluate_select(
	const struct wgsl_operand *operands,
	union wgsl_slot *result,
	uint32_t *result_count)
{
	union wgsl_slot condition;
	uint32_t lane;
	uint32_t lanes;

	/* A scalar condition chooses every component at once. */
	lanes = operands[0].columns * operands[0].rows;
	for (lane = 0; lane < lanes; lane++) {
		condition = wgsl_evaluate_lane(&operands[2], lane);
		result[lane] = wgsl_evaluate_lane(&operands[0], lane);
		if (condition.integer != 0)
			result[lane] = wgsl_evaluate_lane(&operands[1], lane);
	}
	*result_count = lanes;

	/* Succeeded: the chosen components. */
	return 0;
}

/* Calls a component-wise function once for each component of the result. */
static int
evaluate_lanes(
	uint32_t function,
	const struct wgsl_operand *operands,
	uint32_t count,
	union wgsl_slot *result,
	uint32_t *result_count,
	const char **why)
{
	union wgsl_slot arguments[EVALUATE_ARGUMENTS];
	uint32_t lane;
	uint32_t lanes;
	uint32_t index;
	uint32_t kind;
	int integer;
	int status;

	/* The first argument gives the shape and the kind of the result. */
	lanes = operands[0].columns * operands[0].rows;
	kind = operands[0].kind;
	integer = evaluate_integer_kind(kind);
	for (lane = 0; lane < lanes; lane++) {
		/* Gathers the component of each argument. */
		memset(arguments, 0, sizeof(arguments));
		for (index = 0; index < count && index < EVALUATE_ARGUMENTS; index++)
			arguments[index] = wgsl_evaluate_lane(&operands[index], lane);

		/* Integers and floating point numbers are worked out by different code. */
		if (integer != 0)
			status = evaluate_integer(function, kind, arguments, &result[lane], why);
		else
			status = wgsl_evaluate_real(function, kind, arguments, &result[lane], why);
		if (status != 0)
			return status;
	}
	*result_count = lanes;

	/* Succeeded: every component. */
	return 0;
}

/* One component of a function of integers. */
static int
evaluate_integer(
	uint32_t function,
	uint32_t kind,
	const union wgsl_slot *arguments,
	union wgsl_slot *result,
	const char **why)
{
	int status;

	/* The order functions take every integer kind, the bit functions i32 and u32. */
	switch (function) {
	case WGSL_NAME_ABS:
	case WGSL_NAME_SIGN:
	case WGSL_NAME_MAX:
	case WGSL_NAME_MIN:
	case WGSL_NAME_CLAMP:
		status = evaluate_integer_order(function, kind, arguments, result, why);
		break;
	default:
		status = evaluate_integer_bits(function, kind, arguments, result, why);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the integer. */
	return 0;
}

/* abs, sign, max, min and clamp of integers. */
static int
evaluate_integer_order(
	uint32_t function,
	uint32_t kind,
	const union wgsl_slot *arguments,
	union wgsl_slot *result,
	const char **why)
{
	int64_t first;
	int64_t second;
	int64_t third;
	int status;

	/* Each operation works on the integers of its arguments. */
	first = arguments[0].integer;
	second = arguments[1].integer;
	third = arguments[2].integer;
	switch (function) {
	case WGSL_NAME_ABS:
		/* The smallest i32 wraps to itself; the smallest abstract integer has no value. */
		*result = arguments[0];
		if (first < 0 && kind != WGSL_TYPE_U32) {
			status = wgsl_scalar_unary(WGSL_TOKEN_MINUS, kind, arguments[0], result, why);
			if (status != 0)
				return status;
		}
		break;
	case WGSL_NAME_SIGN:
		result->integer = 0;
		if (first > 0)
			result->integer = 1;
		if (first < 0)
			result->integer = -1;
		break;
	case WGSL_NAME_MAX:
		/* e2 when e1 is less than it, e1 otherwise. */
		result->integer = first;
		if (first < second)
			result->integer = second;
		break;
	case WGSL_NAME_MIN:
		/* e2 when it is less than e1, e1 otherwise. */
		result->integer = first;
		if (second < first)
			result->integer = second;
		break;
	default:
		/* clamp is min(max(e, low), high); the bounds are already checked. */
		result->integer = first;
		if (result->integer < second)
			result->integer = second;
		if (third < result->integer)
			result->integer = third;
		break;
	}

	/* Succeeded: the integer. */
	return 0;
}

/* The functions of the bits of an i32 or a u32. */
static int
evaluate_integer_bits(
	uint32_t function,
	uint32_t kind,
	const union wgsl_slot *arguments,
	union wgsl_slot *result,
	const char **why)
{
	uint32_t bits;
	uint32_t made;
	uint32_t searched;
	int status;

	/* The bit functions take only the 32-bit integers. */
	if (kind != WGSL_TYPE_I32 && kind != WGSL_TYPE_U32) {
		status = evaluate_refuse(why, WGSL_EVALUATE_NOT_TAKEN);
		return status;
	}

	/* Each function works on the bits of its first argument. */
	bits = wgsl_scalar_bits(kind, arguments[0]);
	switch (function) {
	case WGSL_NAME_COUNT_LEADING_ZEROS:
		made = evaluate_leading_zeros(bits);
		break;
	case WGSL_NAME_COUNT_TRAILING_ZEROS:
		made = evaluate_trailing_zeros(bits);
		break;
	case WGSL_NAME_COUNT_ONE_BITS:
		made = evaluate_one_bits(bits);
		break;
	case WGSL_NAME_REVERSE_BITS:
		made = evaluate_reversed(bits);
		break;
	case WGSL_NAME_FIRST_LEADING_BIT:
		/* A signed number is searched for the first bit that differs from its sign. */
		searched = bits;
		if (kind == WGSL_TYPE_I32 && arguments[0].integer < 0)
			searched = ~bits;

		/* Nothing to find gives -1, which is all ones. */
		made = UINT32_MAX;
		if (searched != 0U)
			made = EVALUATE_BITS - 1U - evaluate_leading_zeros(searched);
		break;
	case WGSL_NAME_FIRST_TRAILING_BIT:
		/* Zero gives -1, which is all ones. */
		made = UINT32_MAX;
		if (bits != 0U)
			made = evaluate_trailing_zeros(bits);
		break;
	case WGSL_NAME_EXTRACT_BITS:
		made = evaluate_extract(kind, bits, (uint32_t)arguments[1].integer, (uint32_t)arguments[2].integer);
		break;
	case WGSL_NAME_INSERT_BITS:
		made = evaluate_insert(bits, wgsl_scalar_bits(kind, arguments[1]), (uint32_t)arguments[2].integer, (uint32_t)arguments[3].integer);
		break;
	default:
		status = evaluate_refuse(why, WGSL_EVALUATE_NOT_TAKEN);
		return status;
	}

	/* The bits become a value of the kind again. */
	status = wgsl_scalar_from_bits(kind, made, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the integer. */
	return 0;
}

/* Reads count bits from offset, copying the top one upwards for an i32; offset + count is at most 32. */
static uint32_t
evaluate_extract(
	uint32_t kind,
	uint32_t bits,
	uint32_t offset,
	uint32_t count)
{
	uint32_t mask;
	uint32_t field;

	/* No bits give 0, all of them the value itself; neither may be shifted by 32. */
	if (count == 0U)
		return 0;
	if (count >= EVALUATE_BITS)
		return bits;

	/* Takes the field down to the bottom, and copies its top bit upwards for an i32. */
	mask = (1U << count) - 1U;
	field = (bits >> offset) & mask;
	if (kind == WGSL_TYPE_I32 && (field >> (count - 1U)) != 0U)
		field |= ~mask;

	/* Succeeded: the bits read. */
	return field;
}

/* Puts the low count bits of inserted into bits at offset; offset + count is at most 32. */
static uint32_t
evaluate_insert(
	uint32_t bits,
	uint32_t inserted,
	uint32_t offset,
	uint32_t count)
{
	uint32_t mask;

	/* No bits leave the value, all of them replace it; neither may be shifted by 32. */
	if (count == 0U)
		return bits;
	if (count >= EVALUATE_BITS)
		return inserted;

	/* The bits of the field in the result. */
	mask = ((1U << count) - 1U) << offset;

	/* Succeeded: the value with the bits put in. */
	return (bits & ~mask) | ((inserted << offset) & mask);
}

/* How many zero bits are above the highest one; 32 for 0. */
static uint32_t
evaluate_leading_zeros(
	uint32_t bits)
{
	uint32_t count;

	/* Looks from the top for the first set bit. */
	for (count = 0; count < EVALUATE_BITS; count++) {
		if ((bits & (0x80000000U >> count)) != 0U)
			return count;
	}

	/* Succeeded: no bit is set. */
	return EVALUATE_BITS;
}

/* How many zero bits are below the lowest one; 32 for 0. */
static uint32_t
evaluate_trailing_zeros(
	uint32_t bits)
{
	uint32_t count;

	/* Looks from the bottom for the first set bit. */
	for (count = 0; count < EVALUATE_BITS; count++) {
		if ((bits & (1U << count)) != 0U)
			return count;
	}

	/* Succeeded: no bit is set. */
	return EVALUATE_BITS;
}

/* How many bits are set. */
static uint32_t
evaluate_one_bits(
	uint32_t bits)
{
	uint32_t count;

	/* Each turn drops the lowest set bit. */
	for (count = 0; bits != 0U; count++)
		bits &= bits - 1U;

	/* Succeeded: the number of bits set. */
	return count;
}

/* The bits in the opposite order. */
static uint32_t
evaluate_reversed(
	uint32_t bits)
{
	uint32_t made;
	uint32_t index;

	/* Moves bit index of the value to bit 31 - index. */
	made = 0;
	for (index = 0; index < EVALUATE_BITS; index++) {
		if ((bits & (1U << index)) != 0U)
			made |= 0x80000000U >> index;
	}

	/* Succeeded: the reversed bits. */
	return made;
}

/* Refuses a clamp of which a component's low bound is above its high one. */
static int
evaluate_check_bounds(
	const struct wgsl_operand *low,
	const struct wgsl_operand *high,
	const char **why)
{
	union wgsl_slot bottom;
	union wgsl_slot top;
	uint32_t lane;
	uint32_t lanes;
	int integer;
	int above;
	int status;

	/* Compares each component of the two bounds. */
	integer = evaluate_integer_kind(low->kind);
	lanes = low->columns * low->rows;
	for (lane = 0; lane < lanes; lane++) {
		bottom = wgsl_evaluate_lane(low, lane);
		top = wgsl_evaluate_lane(high, lane);
		above = 0;
		if (integer != 0 && bottom.integer > top.integer)
			above = 1;
		if (integer == 0 && bottom.number > top.number)
			above = 1;
		if (above != 0) {
			status = evaluate_refuse(why, EVALUATE_BOUNDS);
			return status;
		}
	}

	/* Succeeded: every low bound is at most its high one. */
	return 0;
}

/* Refuses a smoothstep of which a component's two edges are the same. */
static int
evaluate_check_edges(
	const struct wgsl_operand *first,
	const struct wgsl_operand *second,
	const char **why)
{
	union wgsl_slot start;
	union wgsl_slot end;
	uint32_t lane;
	uint32_t lanes;
	int status;

	/* Compares each component of the two edges; a -0 is the same as a 0. */
	lanes = first->columns * first->rows;
	for (lane = 0; lane < lanes; lane++) {
		start = wgsl_evaluate_lane(first, lane);
		end = wgsl_evaluate_lane(second, lane);
		if (start.number == end.number) {
			status = evaluate_refuse(why, EVALUATE_EDGES);
			return status;
		}
	}

	/* Succeeded: every pair of edges differs. */
	return 0;
}

/* Refuses an offset and a count that reach past the 32 bits of an integer. */
static int
evaluate_check_range(
	const struct wgsl_operand *offset,
	const struct wgsl_operand *count,
	const char **why)
{
	uint64_t end;
	int status;

	/* Both are u32, so their sum fits 64 bits. */
	end = (uint64_t)offset->slots[0].integer + (uint64_t)count->slots[0].integer;
	if (end > EVALUATE_BITS) {
		status = evaluate_refuse(why, EVALUATE_OUTSIDE_BITS);
		return status;
	}

	/* Succeeded: the bits are inside the value. */
	return 0;
}

/* Refuses an exponent of ldexp above the bias of the result's format plus 1. */
static int
evaluate_check_exponent(
	uint32_t kind,
	const struct wgsl_operand *exponent,
	const char **why)
{
	int64_t bias;
	uint32_t lane;
	uint32_t lanes;
	int status;

	/* The bias is that of the format of e1. */
	bias = EVALUATE_BIAS_ABSTRACT;
	if (kind == WGSL_TYPE_F32)
		bias = EVALUATE_BIAS_F32;
	if (kind == WGSL_TYPE_F16)
		bias = EVALUATE_BIAS_F16;

	/* Any one component too large is an error. */
	lanes = exponent->columns * exponent->rows;
	for (lane = 0; lane < lanes; lane++) {
		if (exponent->slots[lane].integer > bias + 1) {
			status = evaluate_refuse(why, EVALUATE_EXPONENT);
			return status;
		}
	}

	/* Succeeded: every exponent is in range. */
	return 0;
}
