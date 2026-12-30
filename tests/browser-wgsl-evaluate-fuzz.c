/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the built-in functions of WGSL (libbrowser/wgsl/evaluate.c and its
 * files) with random functions, kinds, shapes and scalars, always of types
 * that go together, and checks what comes out: the result has as many
 * scalars as the function gives, each in the range of its kind and no NaN,
 * a refusal has one of the known texts, and the check of a call that gives a
 * refusal does so again from the arguments it needs.  It serves libFuzzer
 * and the random runs of the host test.
 */

#include "wgsl/evaluate.h"
#include "wgsl/names.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most arguments a built-in function has. */
#define FUZZ_ARGUMENTS	4U

/* How a function takes its arguments, which says how the run makes them. */
enum fuzz_form {
	FORM_LOGIC,		/* bool scalar or vector */
	FORM_SELECT,
	FORM_NUMBER_1,		/* component-wise, one numeric argument */
	FORM_SIGN,		/* the same, without u32 */
	FORM_NUMBER_2,
	FORM_NUMBER_3,
	FORM_REAL_1,		/* component-wise, floating point */
	FORM_REAL_2,
	FORM_REAL_3,
	FORM_MIX,		/* also two vectors and a scalar */
	FORM_INTEGER_1,
	FORM_EXTRACT,
	FORM_INSERT,
	FORM_LDEXP,
	FORM_CROSS,
	FORM_DOT,
	FORM_DISTANCE,
	FORM_LENGTH,
	FORM_NORMALIZE,
	FORM_REAL_VECTOR_2,	/* reflect */
	FORM_REAL_VECTOR_3,	/* faceForward */
	FORM_REFRACT,
	FORM_DETERMINANT,
	FORM_TRANSPOSE,
	FORM_SPLIT,		/* frexp and modf */
	FORM_QUANTIZE,
	FORM_DOT4,
	FORM_PACK_F4,
	FORM_PACK_I4,
	FORM_PACK_U4,
	FORM_PACK_F2,
	FORM_UNPACK_4,
	FORM_UNPACK_I4,
	FORM_UNPACK_U4,
	FORM_UNPACK_2
};

/* One function and how it takes its arguments. */
struct fuzz_function {
	uint32_t function;
	enum fuzz_form form;
};

/* Every built-in function that has a value, in the order of the language's sections. */
static const struct fuzz_function fuzz_functions[] = {
	{WGSL_NAME_ALL, FORM_LOGIC}, {WGSL_NAME_ANY, FORM_LOGIC}, {WGSL_NAME_SELECT, FORM_SELECT},
	{WGSL_NAME_ABS, FORM_NUMBER_1}, {WGSL_NAME_ACOS, FORM_REAL_1}, {WGSL_NAME_ACOSH, FORM_REAL_1},
	{WGSL_NAME_ASIN, FORM_REAL_1}, {WGSL_NAME_ASINH, FORM_REAL_1}, {WGSL_NAME_ATAN, FORM_REAL_1},
	{WGSL_NAME_ATANH, FORM_REAL_1}, {WGSL_NAME_ATAN2, FORM_REAL_2}, {WGSL_NAME_CEIL, FORM_REAL_1},
	{WGSL_NAME_CLAMP, FORM_NUMBER_3}, {WGSL_NAME_COS, FORM_REAL_1}, {WGSL_NAME_COSH, FORM_REAL_1},
	{WGSL_NAME_COUNT_LEADING_ZEROS, FORM_INTEGER_1}, {WGSL_NAME_COUNT_ONE_BITS, FORM_INTEGER_1},
	{WGSL_NAME_COUNT_TRAILING_ZEROS, FORM_INTEGER_1}, {WGSL_NAME_CROSS, FORM_CROSS},
	{WGSL_NAME_DEGREES, FORM_REAL_1}, {WGSL_NAME_DETERMINANT, FORM_DETERMINANT},
	{WGSL_NAME_DISTANCE, FORM_DISTANCE}, {WGSL_NAME_DOT, FORM_DOT}, {WGSL_NAME_DOT4_U8_PACKED, FORM_DOT4},
	{WGSL_NAME_DOT4_I8_PACKED, FORM_DOT4}, {WGSL_NAME_EXP, FORM_REAL_1}, {WGSL_NAME_EXP2, FORM_REAL_1},
	{WGSL_NAME_EXTRACT_BITS, FORM_EXTRACT}, {WGSL_NAME_FACE_FORWARD, FORM_REAL_VECTOR_3},
	{WGSL_NAME_FIRST_LEADING_BIT, FORM_INTEGER_1}, {WGSL_NAME_FIRST_TRAILING_BIT, FORM_INTEGER_1},
	{WGSL_NAME_FLOOR, FORM_REAL_1}, {WGSL_NAME_FMA, FORM_REAL_3}, {WGSL_NAME_FRACT, FORM_REAL_1},
	{WGSL_NAME_FREXP, FORM_SPLIT}, {WGSL_NAME_INSERT_BITS, FORM_INSERT}, {WGSL_NAME_INVERSE_SQRT, FORM_REAL_1},
	{WGSL_NAME_LDEXP, FORM_LDEXP}, {WGSL_NAME_LENGTH, FORM_LENGTH}, {WGSL_NAME_LOG, FORM_REAL_1},
	{WGSL_NAME_LOG2, FORM_REAL_1}, {WGSL_NAME_MAX, FORM_NUMBER_2}, {WGSL_NAME_MIN, FORM_NUMBER_2},
	{WGSL_NAME_MIX, FORM_MIX}, {WGSL_NAME_MODF, FORM_SPLIT}, {WGSL_NAME_NORMALIZE, FORM_NORMALIZE},
	{WGSL_NAME_POW, FORM_REAL_2}, {WGSL_NAME_QUANTIZE_TO_F16, FORM_QUANTIZE}, {WGSL_NAME_RADIANS, FORM_REAL_1},
	{WGSL_NAME_REFLECT, FORM_REAL_VECTOR_2}, {WGSL_NAME_REFRACT, FORM_REFRACT},
	{WGSL_NAME_REVERSE_BITS, FORM_INTEGER_1}, {WGSL_NAME_ROUND, FORM_REAL_1}, {WGSL_NAME_SATURATE, FORM_REAL_1},
	{WGSL_NAME_SIGN, FORM_SIGN}, {WGSL_NAME_SIN, FORM_REAL_1}, {WGSL_NAME_SINH, FORM_REAL_1},
	{WGSL_NAME_SMOOTHSTEP, FORM_REAL_3}, {WGSL_NAME_SQRT, FORM_REAL_1}, {WGSL_NAME_STEP, FORM_REAL_2},
	{WGSL_NAME_TAN, FORM_REAL_1}, {WGSL_NAME_TANH, FORM_REAL_1}, {WGSL_NAME_TRANSPOSE, FORM_TRANSPOSE},
	{WGSL_NAME_TRUNC, FORM_REAL_1}, {WGSL_NAME_PACK4X8SNORM, FORM_PACK_F4}, {WGSL_NAME_PACK4X8UNORM, FORM_PACK_F4},
	{WGSL_NAME_PACK4X_I8, FORM_PACK_I4}, {WGSL_NAME_PACK4X_U8, FORM_PACK_U4},
	{WGSL_NAME_PACK4X_I8_CLAMP, FORM_PACK_I4}, {WGSL_NAME_PACK4X_U8_CLAMP, FORM_PACK_U4},
	{WGSL_NAME_PACK2X16SNORM, FORM_PACK_F2}, {WGSL_NAME_PACK2X16UNORM, FORM_PACK_F2},
	{WGSL_NAME_PACK2X16FLOAT, FORM_PACK_F2}, {WGSL_NAME_UNPACK4X8SNORM, FORM_UNPACK_4},
	{WGSL_NAME_UNPACK4X8UNORM, FORM_UNPACK_4}, {WGSL_NAME_UNPACK4X_I8, FORM_UNPACK_I4},
	{WGSL_NAME_UNPACK4X_U8, FORM_UNPACK_U4}, {WGSL_NAME_UNPACK2X16SNORM, FORM_UNPACK_2},
	{WGSL_NAME_UNPACK2X16UNORM, FORM_UNPACK_2}, {WGSL_NAME_UNPACK2X16FLOAT, FORM_UNPACK_2}
};

/* The bytes the run reads, one by one. */
struct fuzz_input {
	const uint8_t *data;
	size_t size;
	size_t at;
};

/* One call: its arguments and their scalars. */
struct fuzz_call {
	struct wgsl_operand operands[FUZZ_ARGUMENTS];
	union wgsl_slot slots[FUZZ_ARGUMENTS][WGSL_MAX_LANES];
	uint32_t count;
	uint32_t expected;	/* how many scalars the result has */
	uint32_t kind;		/* of the result's scalars, the first half of frexp and modf */
	uint32_t tail_kind;	/* of the second half of frexp and modf */
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
static void fuzz_require(int condition, const char *what);
static uint32_t fuzz_byte(struct fuzz_input *input);
static uint64_t fuzz_word(struct fuzz_input *input, int bytes);
static union wgsl_slot fuzz_slot(struct fuzz_input *input, uint32_t kind);
static void fuzz_range(uint32_t kind, union wgsl_slot slot);
static void fuzz_argument(struct fuzz_call *call, struct fuzz_input *input, uint32_t kind, uint32_t columns, uint32_t rows);
static uint32_t fuzz_real_kind(struct fuzz_input *input);
static uint32_t fuzz_number_kind(struct fuzz_input *input, int with_u32);
static void fuzz_build(struct fuzz_call *call, struct fuzz_input *input, const struct fuzz_function *picked);
static void fuzz_call_checked(struct fuzz_call *call, const struct fuzz_function *picked);

int
LLVMFuzzerTestOneInput(
	const uint8_t *data,
	size_t size)
{
	static struct fuzz_call call;
	const struct fuzz_function *picked;
	struct fuzz_input input;
	uint32_t count;
	uint32_t choice;

	input.data = data;
	input.size = size;
	input.at = 0;
	count = (uint32_t)(sizeof(fuzz_functions) / sizeof(fuzz_functions[0]));
	while (input.at < input.size) {
		memset(&call, 0, sizeof(call));
		choice = fuzz_byte(&input);
		picked = &fuzz_functions[choice % count];
		fuzz_build(&call, &input, picked);
		fuzz_call_checked(&call, picked);
	}
	return 0;
}

/* Stops the run at a property that does not hold. */
static void
fuzz_require(
	int condition,
	const char *what)
{
	if (condition != 0)
		return;

	fprintf(stderr, "a property does not hold: %s\n", what);
	abort();
}

/* The next byte, 0 after the last. */
static uint32_t
fuzz_byte(
	struct fuzz_input *input)
{
	uint32_t byte;

	if (input->at >= input->size)
		return 0;
	byte = input->data[input->at];
	input->at++;
	return byte;
}

/* A word of so many bytes. */
static uint64_t
fuzz_word(
	struct fuzz_input *input,
	int bytes)
{
	uint64_t word;
	int index;

	word = 0;
	for (index = 0; index < bytes; index++)
		word |= (uint64_t)fuzz_byte(input) << (index * 8);
	return word;
}

/* A scalar of a kind, in the kind's range: often one of the telling values, otherwise any. */
static union wgsl_slot
fuzz_slot(
	struct fuzz_input *input,
	uint32_t kind)
{
	static const double reals[] = {0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 2.0, 3.0, 4.0, 65504.0, 65505.0, 1e-40, -1e-40, FLT_MAX, -FLT_MAX, 1e30, 127.0, 129.0};
	static const int64_t integers[] = {0, 1, -1, 2, 3, 4, 31, 32, 33, 127, 128, 129, 1023, 1025, 4096, INT32_MIN, INT32_MAX, UINT32_MAX};
	union wgsl_slot slot;
	uint32_t choice;
	uint32_t bits;
	uint64_t word;
	float narrow;
	double wide;
	int finite;

	slot.integer = 0;
	choice = fuzz_byte(input);
	switch (kind) {
	case WGSL_TYPE_BOOL:
		slot.integer = choice & 1U;
		break;
	case WGSL_TYPE_I32:
		bits = (uint32_t)fuzz_word(input, 4);
		if (choice < 128U)
			bits = (uint32_t)integers[choice % 18U];
		slot.integer = bits;
		if (bits > (uint32_t)INT32_MAX)
			slot.integer = (int64_t)bits - 4294967296LL;
		break;
	case WGSL_TYPE_U32:
		slot.integer = (uint32_t)fuzz_word(input, 4);
		if (choice < 128U)
			slot.integer = (uint32_t)integers[choice % 18U];
		break;
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		if (choice < 128U) {
			wide = reals[choice % 18U];
		} else if (kind == WGSL_TYPE_F32) {
			bits = (uint32_t)fuzz_word(input, 4);
			memcpy(&narrow, &bits, sizeof(narrow));
			wide = narrow;
		} else if (kind == WGSL_TYPE_F16) {
			wide = wgsl_half_number((uint32_t)fuzz_word(input, 2));
		} else {
			word = fuzz_word(input, 8);
			memcpy(&wide, &word, sizeof(wide));
		}

		/* The value is put in the range of its kind. */
		finite = isfinite(wide);
		if (finite == 0)
			wide = 1.5;
		if (kind == WGSL_TYPE_F32) {
			if (fabs(wide) > FLT_MAX)
				wide = -2.5;
			wide = (float)wide;
		}
		if (kind == WGSL_TYPE_F16) {
			finite = wgsl_half_round(wide, &wide);
			if (finite != 0)
				wide = 0.25;
		}
		slot.number = wide;
		break;
	default:
		word = fuzz_word(input, 8);
		memcpy(&slot.integer, &word, sizeof(word));
		if (choice < 128U)
			slot.integer = integers[choice % 18U];
		break;
	}
	return slot;
}

/* A scalar of a kind lies in the kind's range. */
static void
fuzz_range(
	uint32_t kind,
	union wgsl_slot slot)
{
	double rounded;
	int status;

	switch (kind) {
	case WGSL_TYPE_BOOL:
		fuzz_require(slot.integer == 0 || slot.integer == 1, "a bool is 0 or 1");
		break;
	case WGSL_TYPE_I32:
		fuzz_require(slot.integer >= INT32_MIN && slot.integer <= INT32_MAX, "an i32 is in range");
		break;
	case WGSL_TYPE_U32:
		fuzz_require(slot.integer >= 0 && slot.integer <= (int64_t)UINT32_MAX, "a u32 is in range");
		break;
	case WGSL_TYPE_F32:
		fuzz_require(isfinite(slot.number) && (double)(float)slot.number == slot.number, "an f32 is a float");
		break;
	case WGSL_TYPE_F16:
		status = wgsl_half_round(slot.number, &rounded);
		fuzz_require(status == 0 && rounded == slot.number, "an f16 is a half");
		break;
	case WGSL_TYPE_ABSTRACT_FLOAT:
		fuzz_require(isfinite(slot.number), "an abstract float is finite");
		break;
	default:
		break;
	}
}

/* Adds one argument with random scalars to a call. */
static void
fuzz_argument(
	struct fuzz_call *call,
	struct fuzz_input *input,
	uint32_t kind,
	uint32_t columns,
	uint32_t rows)
{
	struct wgsl_operand *operand;
	uint32_t lane;

	operand = &call->operands[call->count];
	operand->kind = kind;
	operand->columns = columns;
	operand->rows = rows;
	operand->slots = call->slots[call->count];
	for (lane = 0; lane < columns * rows; lane++)
		call->slots[call->count][lane] = fuzz_slot(input, kind);
	call->count++;
}

/* A floating point kind. */
static uint32_t
fuzz_real_kind(
	struct fuzz_input *input)
{
	static const uint32_t kinds[] = {WGSL_TYPE_F32, WGSL_TYPE_ABSTRACT_FLOAT, WGSL_TYPE_F16};

	return kinds[fuzz_byte(input) % 3U];
}

/* A numeric kind. */
static uint32_t
fuzz_number_kind(
	struct fuzz_input *input,
	int with_u32)
{
	static const uint32_t kinds[] = {WGSL_TYPE_I32, WGSL_TYPE_F32, WGSL_TYPE_ABSTRACT_INT, WGSL_TYPE_ABSTRACT_FLOAT, WGSL_TYPE_F16, WGSL_TYPE_U32};
	uint32_t count;

	count = 5U;
	if (with_u32 != 0)
		count = 6U;
	return kinds[fuzz_byte(input) % count];
}

/* Makes the arguments of a function and says what result it must give. */
static void
fuzz_build(
	struct fuzz_call *call,
	struct fuzz_input *input,
	const struct fuzz_function *picked)
{
	uint32_t function;
	uint32_t shape;
	uint32_t vector;
	uint32_t kind;
	uint32_t columns;
	uint32_t integer;
	uint32_t arguments;
	uint32_t index;

	function = picked->function;
	shape = 1U + fuzz_byte(input) % 4U;
	vector = 2U + fuzz_byte(input) % 3U;
	columns = 2U + fuzz_byte(input) % 3U;
	switch (picked->form) {
	case FORM_LOGIC:
		fuzz_argument(call, input, WGSL_TYPE_BOOL, 1U, shape);
		call->kind = WGSL_TYPE_BOOL;
		call->expected = 1U;
		break;
	case FORM_SELECT:
		kind = fuzz_number_kind(input, 1);
		if (fuzz_byte(input) % 4U == 0U)
			kind = WGSL_TYPE_BOOL;
		fuzz_argument(call, input, kind, 1U, shape);
		fuzz_argument(call, input, kind, 1U, shape);
		index = 1U;
		if (fuzz_byte(input) % 2U == 0U)
			index = shape;
		fuzz_argument(call, input, WGSL_TYPE_BOOL, 1U, index);
		call->kind = kind;
		call->expected = shape;
		break;
	case FORM_NUMBER_1:
	case FORM_SIGN:
	case FORM_NUMBER_2:
	case FORM_NUMBER_3:
		kind = fuzz_number_kind(input, picked->form != FORM_SIGN);
		arguments = 1U;
		if (picked->form == FORM_NUMBER_2)
			arguments = 2U;
		if (picked->form == FORM_NUMBER_3)
			arguments = 3U;
		for (index = 0; index < arguments; index++)
			fuzz_argument(call, input, kind, 1U, shape);
		call->kind = kind;
		call->expected = shape;
		break;
	case FORM_REAL_1:
	case FORM_REAL_2:
	case FORM_REAL_3:
		kind = fuzz_real_kind(input);
		arguments = 1U;
		if (picked->form == FORM_REAL_2)
			arguments = 2U;
		if (picked->form == FORM_REAL_3)
			arguments = 3U;
		for (index = 0; index < arguments; index++)
			fuzz_argument(call, input, kind, 1U, shape);
		call->kind = kind;
		call->expected = shape;
		break;
	case FORM_MIX:
		kind = fuzz_real_kind(input);
		fuzz_argument(call, input, kind, 1U, vector);
		fuzz_argument(call, input, kind, 1U, vector);
		index = 1U;
		if (fuzz_byte(input) % 2U == 0U)
			index = vector;
		fuzz_argument(call, input, kind, 1U, index);
		call->kind = kind;
		call->expected = vector;
		break;
	case FORM_INTEGER_1:
		kind = WGSL_TYPE_I32;
		if (fuzz_byte(input) % 2U == 0U)
			kind = WGSL_TYPE_U32;
		fuzz_argument(call, input, kind, 1U, shape);
		call->kind = kind;
		call->expected = shape;
		break;
	case FORM_EXTRACT:
	case FORM_INSERT:
		kind = WGSL_TYPE_I32;
		if (fuzz_byte(input) % 2U == 0U)
			kind = WGSL_TYPE_U32;
		fuzz_argument(call, input, kind, 1U, shape);
		if (picked->form == FORM_INSERT)
			fuzz_argument(call, input, kind, 1U, shape);
		fuzz_argument(call, input, WGSL_TYPE_U32, 1U, 1U);
		fuzz_argument(call, input, WGSL_TYPE_U32, 1U, 1U);
		call->kind = kind;
		call->expected = shape;
		break;
	case FORM_LDEXP:
		kind = fuzz_real_kind(input);
		integer = WGSL_TYPE_I32;
		if (kind == WGSL_TYPE_ABSTRACT_FLOAT)
			integer = WGSL_TYPE_ABSTRACT_INT;
		fuzz_argument(call, input, kind, 1U, shape);
		fuzz_argument(call, input, integer, 1U, shape);
		call->kind = kind;
		call->expected = shape;
		break;
	case FORM_CROSS:
		kind = fuzz_real_kind(input);
		fuzz_argument(call, input, kind, 1U, 3U);
		fuzz_argument(call, input, kind, 1U, 3U);
		call->kind = kind;
		call->expected = 3U;
		break;
	case FORM_DOT:
		kind = fuzz_number_kind(input, 1);
		fuzz_argument(call, input, kind, 1U, vector);
		fuzz_argument(call, input, kind, 1U, vector);
		call->kind = kind;
		call->expected = 1U;
		break;
	case FORM_DISTANCE:
	case FORM_LENGTH:
		kind = fuzz_real_kind(input);
		fuzz_argument(call, input, kind, 1U, shape);
		if (picked->form == FORM_DISTANCE)
			fuzz_argument(call, input, kind, 1U, shape);
		call->kind = kind;
		call->expected = 1U;
		break;
	case FORM_NORMALIZE:
	case FORM_REAL_VECTOR_2:
	case FORM_REAL_VECTOR_3:
		kind = fuzz_real_kind(input);
		arguments = 1U;
		if (picked->form == FORM_REAL_VECTOR_2)
			arguments = 2U;
		if (picked->form == FORM_REAL_VECTOR_3)
			arguments = 3U;
		for (index = 0; index < arguments; index++)
			fuzz_argument(call, input, kind, 1U, vector);
		call->kind = kind;
		call->expected = vector;
		break;
	case FORM_REFRACT:
		kind = fuzz_real_kind(input);
		fuzz_argument(call, input, kind, 1U, vector);
		fuzz_argument(call, input, kind, 1U, vector);
		fuzz_argument(call, input, kind, 1U, 1U);
		call->kind = kind;
		call->expected = vector;
		break;
	case FORM_DETERMINANT:
		kind = fuzz_real_kind(input);
		fuzz_argument(call, input, kind, columns, columns);
		call->kind = kind;
		call->expected = 1U;
		break;
	case FORM_TRANSPOSE:
		kind = fuzz_real_kind(input);
		fuzz_argument(call, input, kind, columns, vector);
		call->kind = kind;
		call->expected = columns * vector;
		break;
	case FORM_SPLIT:
		kind = fuzz_real_kind(input);
		fuzz_argument(call, input, kind, 1U, shape);
		call->kind = kind;
		call->tail_kind = kind;
		if (function == WGSL_NAME_FREXP) {
			call->tail_kind = WGSL_TYPE_I32;
			if (kind == WGSL_TYPE_ABSTRACT_FLOAT)
				call->tail_kind = WGSL_TYPE_ABSTRACT_INT;
		}
		call->expected = shape * 2U;
		break;
	case FORM_QUANTIZE:
		fuzz_argument(call, input, WGSL_TYPE_F32, 1U, shape);
		call->kind = WGSL_TYPE_F32;
		call->expected = shape;
		break;
	case FORM_DOT4:
		fuzz_argument(call, input, WGSL_TYPE_U32, 1U, 1U);
		fuzz_argument(call, input, WGSL_TYPE_U32, 1U, 1U);
		call->kind = WGSL_TYPE_U32;
		if (function == WGSL_NAME_DOT4_I8_PACKED)
			call->kind = WGSL_TYPE_I32;
		call->expected = 1U;
		break;
	case FORM_PACK_F4:
	case FORM_PACK_I4:
	case FORM_PACK_U4:
	case FORM_PACK_F2:
		kind = WGSL_TYPE_F32;
		if (picked->form == FORM_PACK_I4)
			kind = WGSL_TYPE_I32;
		if (picked->form == FORM_PACK_U4)
			kind = WGSL_TYPE_U32;
		index = 4U;
		if (picked->form == FORM_PACK_F2)
			index = 2U;
		fuzz_argument(call, input, kind, 1U, index);
		call->kind = WGSL_TYPE_U32;
		call->expected = 1U;
		break;
	default:
		fuzz_argument(call, input, WGSL_TYPE_U32, 1U, 1U);
		call->kind = WGSL_TYPE_F32;
		call->expected = 4U;
		if (picked->form == FORM_UNPACK_I4)
			call->kind = WGSL_TYPE_I32;
		if (picked->form == FORM_UNPACK_U4)
			call->kind = WGSL_TYPE_U32;
		if (picked->form == FORM_UNPACK_2)
			call->expected = 2U;
		break;
	}
}

/* Runs a call and checks what it gives, and that the check of the arguments it needs agrees. */
static void
fuzz_call_checked(
	struct fuzz_call *call,
	const struct fuzz_function *picked)
{
	union wgsl_slot result[WGSL_MAX_LANES];
	struct wgsl_operand partial[FUZZ_ARGUMENTS];
	const char *why;
	const char *checked_why;
	uint32_t count;
	uint32_t index;
	uint32_t kind;
	int status;
	int checked;

	why = NULL;
	count = 0;
	status = wgsl_evaluate(picked->function, call->operands, call->count, result, &count, &why);
	if (status != 0) {
		fuzz_require(status == EINVAL, "a refusal is EINVAL");
		fuzz_require(why != NULL && why[0] != '\0', "a refusal has a text");
	} else {
		fuzz_require(count == call->expected, "a result has as many scalars as the function gives");
		for (index = 0; index < count; index++) {
			kind = call->kind;
			if ((picked->function == WGSL_NAME_FREXP || picked->function == WGSL_NAME_MODF) && index >= count / 2U)
				kind = call->tail_kind;
			fuzz_range(kind, result[index]);
		}
	}

	/* The check with every argument known agrees with the refusals it is for; with none it refuses nothing. */
	checked_why = NULL;
	checked = wgsl_evaluate_check(picked->function, call->operands, call->count, &checked_why);
	if (checked != 0) {
		fuzz_require(checked == EINVAL && checked_why != NULL, "a check refuses with EINVAL and a text");
		fuzz_require(status == EINVAL && why == checked_why, "a call the check refuses is refused with its text");
	}
	memcpy(partial, call->operands, sizeof(partial));
	for (index = 0; index < FUZZ_ARGUMENTS; index++)
		partial[index].slots = NULL;
	checked = wgsl_evaluate_check(picked->function, partial, call->count, &checked_why);
	fuzz_require(checked == 0, "a check of nothing known refuses nothing");
}
