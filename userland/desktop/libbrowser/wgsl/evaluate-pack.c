/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The built-in functions of WGSL that pack numbers into a u32 and unpack
 * them, the dot products of packed bytes, and quantizeToF16.
 *
 * A packed component i takes the bits from 8 * i (or 16 * i) upwards.  A
 * normalized component is scaled and rounded as the language writes it, in
 * double, which holds the product of an f32 and the scale exactly.
 */

#include "wgsl/evaluate.h"
#include "wgsl/names.h"

#include <errno.h>
#include <math.h>

/* The masks of a packed byte and half word. */
#define PACK_BYTE		0xffU
#define PACK_HALF		0xffffU

static uint32_t pack_dot(uint32_t function, uint32_t left, uint32_t right);
static int pack_byte_signed(uint32_t bits);
static uint32_t pack_normalized(double number, double lowest, double scale, uint32_t mask);
static uint32_t pack_integer(uint32_t function, union wgsl_slot value);
static int pack_quantize(const struct wgsl_operand *operand, union wgsl_slot *result, uint32_t *result_count, const char **why);
static int pack_components(uint32_t function, const struct wgsl_operand *operand, union wgsl_slot *result, const char **why);
static int unpack_components(uint32_t function, uint32_t packed, union wgsl_slot *result, uint32_t *result_count, const char **why);
static int unpack_component(uint32_t function, uint32_t bits, union wgsl_slot *result, const char **why);

/*
 * Gives the result of a packing, unpacking or packed dot product function, or
 * of quantizeToF16.
 */
int
wgsl_evaluate_packed(
	uint32_t function,
	const struct wgsl_operand *operands,
	union wgsl_slot *result,
	uint32_t *result_count,
	const char **why)
{
	uint32_t made;
	uint32_t kind;
	int status;

	/* Each function gives one scalar but for the ones that give a vector. */
	*result_count = 1;
	switch (function) {
	case WGSL_NAME_DOT4_U8_PACKED:
	case WGSL_NAME_DOT4_I8_PACKED:
		/* The unsigned product is a u32, the signed one an i32. */
		kind = WGSL_TYPE_U32;
		if (function == WGSL_NAME_DOT4_I8_PACKED)
			kind = WGSL_TYPE_I32;
		made = pack_dot(function, (uint32_t)operands[0].slots[0].integer, (uint32_t)operands[1].slots[0].integer);
		status = wgsl_scalar_from_bits(kind, made, result, why);
		break;
	case WGSL_NAME_QUANTIZE_TO_F16:
		status = pack_quantize(&operands[0], result, result_count, why);
		break;
	case WGSL_NAME_UNPACK4X8SNORM:
	case WGSL_NAME_UNPACK4X8UNORM:
	case WGSL_NAME_UNPACK4X_I8:
	case WGSL_NAME_UNPACK4X_U8:
	case WGSL_NAME_UNPACK2X16SNORM:
	case WGSL_NAME_UNPACK2X16UNORM:
	case WGSL_NAME_UNPACK2X16FLOAT:
		status = unpack_components(function, (uint32_t)operands[0].slots[0].integer, result, result_count, why);
		break;
	default:
		status = pack_components(function, &operands[0], result, why);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the result of the function. */
	return 0;
}

/* The bits of the sum of the products of the four bytes of two words, as signed or unsigned numbers. */
static uint32_t
pack_dot(
	uint32_t function,
	uint32_t left,
	uint32_t right)
{
	uint32_t index;
	uint32_t first;
	uint32_t second;
	int32_t sum;

	/* The sum of four such products fits an int32 either way. */
	sum = 0;
	for (index = 0; index < 4U; index++) {
		first = (left >> (8U * index)) & PACK_BYTE;
		second = (right >> (8U * index)) & PACK_BYTE;
		if (function == WGSL_NAME_DOT4_I8_PACKED)
			sum += pack_byte_signed(first) * pack_byte_signed(second);
		else
			sum += (int32_t)(first * second);
	}

	/* Succeeded: the bits of the sum. */
	return (uint32_t)sum;
}

/* The value of a byte read as a twos-complement number. */
static int
pack_byte_signed(
	uint32_t bits)
{
	/* The top bit of the byte counts 256 down. */
	if (bits >= 128U)
		return (int)bits - 256;

	/* Succeeded: a byte that is not negative. */
	return (int)bits;
}

/* floor(0.5 + scale * min(1, max(lowest, e))), in the bits of the component. */
static uint32_t
pack_normalized(
	double number,
	double lowest,
	double scale,
	uint32_t mask)
{
	int64_t whole;

	/* The component is held within the range of the format. */
	if (number < lowest)
		number = lowest;
	if (number > 1.0)
		number = 1.0;
	whole = (int64_t)floor(0.5 + scale * number);

	/* Succeeded: its twos-complement bits. */
	return (uint32_t)whole & mask;
}

/* The low byte of a component of pack4xI8 and its relatives, after the clamp some of them ask for. */
static uint32_t
pack_integer(
	uint32_t function,
	union wgsl_slot value)
{
	int64_t number;

	/* The clamping forms hold the number in the range of a byte. */
	number = value.integer;
	if (function == WGSL_NAME_PACK4X_I8_CLAMP) {
		if (number < -128)
			number = -128;
		if (number > 127)
			number = 127;
	}
	if (function == WGSL_NAME_PACK4X_U8_CLAMP) {
		if (number < 0)
			number = 0;
		if (number > 255)
			number = 255;
	}

	/* Succeeded: the low eight bits. */
	return (uint32_t)number & PACK_BYTE;
}

/* quantizeToF16: each component becomes the nearest binary16 number, and is an f32 again. */
static int
pack_quantize(
	const struct wgsl_operand *operand,
	union wgsl_slot *result,
	uint32_t *result_count,
	const char **why)
{
	union wgsl_slot narrowed;
	uint32_t lane;
	uint32_t lanes;
	int status;

	/* A number past the largest of binary16 is an error. */
	lanes = operand->columns * operand->rows;
	for (lane = 0; lane < lanes; lane++) {
		status = wgsl_scalar_round(WGSL_TYPE_F16, operand->slots[lane].number, &narrowed, why);
		if (status != 0)
			return status;
		status = wgsl_scalar_round(WGSL_TYPE_F32, narrowed.number, &result[lane], why);
		if (status != 0)
			return status;
	}
	*result_count = lanes;

	/* Succeeded: the quantized components. */
	return 0;
}

/* Packs the components of a vector into a u32. */
static int
pack_components(
	uint32_t function,
	const struct wgsl_operand *operand,
	union wgsl_slot *result,
	const char **why)
{
	union wgsl_slot narrowed;
	uint32_t made;
	uint32_t component;
	uint32_t index;
	uint32_t width;
	uint32_t lanes;
	int status;

	/* Each component takes an equal share of the 32 bits, the first one lowest. */
	lanes = operand->columns * operand->rows;
	width = 32U / lanes;
	made = 0;
	for (index = 0; index < lanes; index++) {
		switch (function) {
		case WGSL_NAME_PACK4X8SNORM:
			component = pack_normalized(operand->slots[index].number, -1.0, 127.0, PACK_BYTE);
			break;
		case WGSL_NAME_PACK4X8UNORM:
			component = pack_normalized(operand->slots[index].number, 0.0, 255.0, PACK_BYTE);
			break;
		case WGSL_NAME_PACK2X16SNORM:
			component = pack_normalized(operand->slots[index].number, -1.0, 32767.0, PACK_HALF);
			break;
		case WGSL_NAME_PACK2X16UNORM:
			component = pack_normalized(operand->slots[index].number, 0.0, 65535.0, PACK_HALF);
			break;
		case WGSL_NAME_PACK2X16FLOAT:
			/* A number past the largest of binary16 is an error. */
			status = wgsl_scalar_round(WGSL_TYPE_F16, operand->slots[index].number, &narrowed, why);
			if (status != 0)
				return status;
			component = wgsl_half_bits(narrowed.number);
			break;
		case WGSL_NAME_PACK4X_I8:
		case WGSL_NAME_PACK4X_U8:
		case WGSL_NAME_PACK4X_I8_CLAMP:
		case WGSL_NAME_PACK4X_U8_CLAMP:
			component = pack_integer(function, operand->slots[index]);
			break;
		default:
			*why = WGSL_EVALUATE_NOT_TAKEN;
			return EINVAL;
		}
		made |= component << (width * index);
	}
	status = wgsl_scalar_from_bits(WGSL_TYPE_U32, made, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the packed word. */
	return 0;
}

/* Unpacks a u32 into the components of a vector. */
static int
unpack_components(
	uint32_t function,
	uint32_t packed,
	union wgsl_slot *result,
	uint32_t *result_count,
	const char **why)
{
	uint32_t index;
	uint32_t count;
	uint32_t width;
	uint32_t mask;
	int status;

	/* The 2x16 functions give two components of 16 bits, the others four of 8. */
	count = 4U;
	width = 8U;
	mask = PACK_BYTE;
	if (function == WGSL_NAME_UNPACK2X16SNORM || function == WGSL_NAME_UNPACK2X16UNORM || function == WGSL_NAME_UNPACK2X16FLOAT) {
		count = 2U;
		width = 16U;
		mask = PACK_HALF;
	}
	for (index = 0; index < count; index++) {
		status = unpack_component(function, (packed >> (width * index)) & mask, &result[index], why);
		if (status != 0)
			return status;
	}
	*result_count = count;

	/* Succeeded: the components. */
	return 0;
}

/* One component of an unpacking function from its bits. */
static int
unpack_component(
	uint32_t function,
	uint32_t bits,
	union wgsl_slot *result,
	const char **why)
{
	double number;
	int finite;
	int status;

	/* The integers are the bits read, the others a number scaled or decoded from them. */
	switch (function) {
	case WGSL_NAME_UNPACK4X_I8:
		result->integer = pack_byte_signed(bits);
		return 0;
	case WGSL_NAME_UNPACK4X_U8:
		result->integer = bits;
		return 0;
	case WGSL_NAME_UNPACK4X8SNORM:
		/* max(v / 127, -1). */
		number = (double)pack_byte_signed(bits) / 127.0;
		if (number < -1.0)
			number = -1.0;
		break;
	case WGSL_NAME_UNPACK4X8UNORM:
		number = (double)bits / 255.0;
		break;
	case WGSL_NAME_UNPACK2X16SNORM:
		/* max(v / 32767, -1), where the top bit of the half word counts 65536 down. */
		number = (double)bits;
		if (bits >= 0x8000U)
			number -= 65536.0;
		number /= 32767.0;
		if (number < -1.0)
			number = -1.0;
		break;
	case WGSL_NAME_UNPACK2X16UNORM:
		number = (double)bits / 65535.0;
		break;
	default:
		/* unpack2x16float: the infinities and NaN are no f32 of the language. */
		number = wgsl_half_number(bits);
		finite = isfinite(number);
		if (finite == 0) {
			*why = WGSL_EVALUATE_NOT_FINITE;
			return EINVAL;
		}
		break;
	}
	status = wgsl_scalar_round(WGSL_TYPE_F32, number, result, why);
	if (status != 0)
		return status;

	/* Succeeded: the f32 component. */
	return 0;
}
