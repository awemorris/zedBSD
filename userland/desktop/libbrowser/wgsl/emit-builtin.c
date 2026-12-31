/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of the built-in functions of truth values, numbers, vectors and
 * matrices.  The arguments are evaluated left to right, and then the
 * instructions of the function are written: one of GLSL.std.450 where it gives
 * what WGSL gives, and otherwise several.
 *
 * GLSL.std.450 leaves some results undefined for arguments WGSL takes (a clamp
 * or a smoothstep with its low bound above its high one), so those are written
 * out; a fused multiply and add may be either rounding in WGSL, so it is a
 * multiplication and an addition.  The functions of bits, packed words,
 * values in two parts and derivatives are written by emit-pack.c, those of
 * atomics, barriers and arrayLength by emit-sync.c, those that take a sampler
 * by emit-sample.c and the other functions of textures by emit-texel.c.
 */

#include "wgsl/emit-internal.h"

#include "wgsl/builtin.h"
#include "wgsl/names.h"

#include <errno.h>
#include <string.h>

/* The instructions of SPIR-V that module.h does not name. */
#define BUILTIN_OP_ANY		154U
#define BUILTIN_OP_ALL		155U

/* The most components of a vector. */
#define BUILTIN_COMPONENTS	4U

/* The words of the floats 0, 1, 2 and 3. */
#define BUILTIN_BITS_ZERO	0x00000000U
#define BUILTIN_BITS_ONE	0x3f800000U
#define BUILTIN_BITS_TWO	0x40000000U
#define BUILTIN_BITS_THREE	0x40400000U

/* GLSL.std.450's instructions, by their numbers in its specification; 0 is none. */
enum builtin_instruction {
	BUILTIN_NONE = 0,
	BUILTIN_ROUND_EVEN = 2,
	BUILTIN_TRUNC = 3,
	BUILTIN_FABS = 4,
	BUILTIN_SABS = 5,
	BUILTIN_FSIGN = 6,
	BUILTIN_SSIGN = 7,
	BUILTIN_FLOOR = 8,
	BUILTIN_CEIL = 9,
	BUILTIN_FRACT = 10,
	BUILTIN_RADIANS = 11,
	BUILTIN_DEGREES = 12,
	BUILTIN_SIN = 13,
	BUILTIN_COS = 14,
	BUILTIN_TAN = 15,
	BUILTIN_ASIN = 16,
	BUILTIN_ACOS = 17,
	BUILTIN_ATAN = 18,
	BUILTIN_SINH = 19,
	BUILTIN_COSH = 20,
	BUILTIN_TANH = 21,
	BUILTIN_ASINH = 22,
	BUILTIN_ACOSH = 23,
	BUILTIN_ATANH = 24,
	BUILTIN_ATAN2 = 25,
	BUILTIN_POW = 26,
	BUILTIN_EXP = 27,
	BUILTIN_LOG = 28,
	BUILTIN_EXP2 = 29,
	BUILTIN_LOG2 = 30,
	BUILTIN_SQRT = 31,
	BUILTIN_INVERSE_SQRT = 32,
	BUILTIN_DETERMINANT = 33,
	BUILTIN_FMIN = 37,
	BUILTIN_UMIN = 38,
	BUILTIN_SMIN = 39,
	BUILTIN_FMAX = 40,
	BUILTIN_UMAX = 41,
	BUILTIN_SMAX = 42,
	BUILTIN_FCLAMP = 43,
	BUILTIN_FMIX = 46,
	BUILTIN_STEP = 48,
	BUILTIN_LENGTH = 66,
	BUILTIN_DISTANCE = 67,
	BUILTIN_CROSS = 68,
	BUILTIN_NORMALIZE = 69,
	BUILTIN_FACE_FORWARD = 70,
	BUILTIN_REFLECT = 71,
	BUILTIN_REFRACT = 72
};

/* A function that is one instruction on its arguments in order, by the kind of its components. */
struct builtin_row {
	uint16_t name;		/* enum wgsl_predeclared */
	uint16_t f32;
	uint16_t i32;
	uint16_t u32;
};

/* One call: its arguments in order, their types, and the type it gives. */
struct builtin_call {
	uint32_t count;
	uint32_t arguments[WGSL_BUILTIN_MOST];
	uint32_t types[WGSL_BUILTIN_MOST];
	uint32_t type;		/* the WGSL type of the result */
	uint32_t type_id;	/* its id */
};

/*
 * The functions of one instruction.  min, max, abs and sign have an instruction
 * of their own for each integer kind they take; abs of a u32 is its argument
 * and has none.  The table is constant, so any thread may read it.
 */
static const struct builtin_row builtin_rows[] = {
	{ WGSL_NAME_ABS, BUILTIN_FABS, BUILTIN_SABS, BUILTIN_NONE },
	{ WGSL_NAME_ACOS, BUILTIN_ACOS, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_ACOSH, BUILTIN_ACOSH, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_ASIN, BUILTIN_ASIN, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_ASINH, BUILTIN_ASINH, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_ATAN, BUILTIN_ATAN, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_ATANH, BUILTIN_ATANH, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_ATAN2, BUILTIN_ATAN2, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_CEIL, BUILTIN_CEIL, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_COS, BUILTIN_COS, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_COSH, BUILTIN_COSH, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_CROSS, BUILTIN_CROSS, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_DEGREES, BUILTIN_DEGREES, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_DETERMINANT, BUILTIN_DETERMINANT, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_EXP, BUILTIN_EXP, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_EXP2, BUILTIN_EXP2, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_FACE_FORWARD, BUILTIN_FACE_FORWARD, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_FLOOR, BUILTIN_FLOOR, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_FRACT, BUILTIN_FRACT, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_INVERSE_SQRT, BUILTIN_INVERSE_SQRT, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_LOG, BUILTIN_LOG, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_LOG2, BUILTIN_LOG2, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_MAX, BUILTIN_FMAX, BUILTIN_SMAX, BUILTIN_UMAX },
	{ WGSL_NAME_MIN, BUILTIN_FMIN, BUILTIN_SMIN, BUILTIN_UMIN },
	{ WGSL_NAME_NORMALIZE, BUILTIN_NORMALIZE, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_POW, BUILTIN_POW, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_RADIANS, BUILTIN_RADIANS, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_REFLECT, BUILTIN_REFLECT, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_REFRACT, BUILTIN_REFRACT, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_ROUND, BUILTIN_ROUND_EVEN, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_SIGN, BUILTIN_FSIGN, BUILTIN_SSIGN, BUILTIN_NONE },
	{ WGSL_NAME_SIN, BUILTIN_SIN, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_SINH, BUILTIN_SINH, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_SQRT, BUILTIN_SQRT, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_STEP, BUILTIN_STEP, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_TAN, BUILTIN_TAN, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_TANH, BUILTIN_TANH, BUILTIN_NONE, BUILTIN_NONE },
	{ WGSL_NAME_TRUNC, BUILTIN_TRUNC, BUILTIN_NONE, BUILTIN_NONE }
};

static uint32_t builtin_instruction_call(struct wgsl_emitter *emitter, uint32_t node, uint32_t name);
static uint32_t builtin_bits(struct wgsl_emitter *emitter, uint32_t node, uint32_t name);
static const struct builtin_row *builtin_find(uint32_t name);
static uint32_t builtin_absolute(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t builtin_truth(struct wgsl_emitter *emitter, uint32_t node, uint32_t name);
static uint32_t builtin_select(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t builtin_clamp(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t builtin_saturate(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t builtin_smoothstep(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t builtin_mix(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t builtin_fused(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t builtin_measure(struct wgsl_emitter *emitter, uint32_t node, uint32_t name);
static uint32_t builtin_dot(struct wgsl_emitter *emitter, uint32_t node);
static uint32_t builtin_transpose(struct wgsl_emitter *emitter, uint32_t node);
static void builtin_gather(struct wgsl_emitter *emitter, uint32_t node, struct builtin_call *call);
static uint32_t builtin_kind(struct wgsl_emitter *emitter, uint32_t type);
static uint32_t builtin_number(struct wgsl_emitter *emitter, uint32_t name, uint32_t kind);
static uint32_t builtin_held(struct wgsl_emitter *emitter, const struct builtin_call *call, uint32_t value);

/*
 * Gives the id of the value of a call of a built-in function, 0 for a function
 * that gives none.  A function it does not know is refused.
 */
uint32_t
wgsl_emit_builtin(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name)
{
	const struct builtin_row *row;
	uint32_t id;

	/* The functions of memory take a pointer, so they write their own arguments. */
	if (name == WGSL_NAME_ARRAY_LENGTH ||
	    (name >= WGSL_NAME_ATOMIC_LOAD && name <= WGSL_NAME_ATOMIC_COMPARE_EXCHANGE_WEAK) ||
	    (name >= WGSL_NAME_STORAGE_BARRIER && name <= WGSL_NAME_WORKGROUP_UNIFORM_LOAD)) {
		id = wgsl_emit_synchronize(emitter, node, name);
		return id;
	}

	/* The loads, the stores and the questions about a texture take its handle, so they write their own arguments. */
	if (name == WGSL_NAME_TEXTURE_DIMENSIONS || name == WGSL_NAME_TEXTURE_STORE ||
	    (name >= WGSL_NAME_TEXTURE_LOAD && name <= WGSL_NAME_TEXTURE_NUM_SAMPLES)) {
		id = wgsl_emit_texel(emitter, node, name);
		return id;
	}

	/* The functions that take a sampler find their picture, so they write their own arguments. */
	if (name == WGSL_NAME_TEXTURE_GATHER || name == WGSL_NAME_TEXTURE_GATHER_COMPARE ||
	    (name >= WGSL_NAME_TEXTURE_SAMPLE && name <= WGSL_NAME_TEXTURE_SAMPLE_BASE_CLAMP_TO_EDGE)) {
		id = wgsl_emit_sample(emitter, node, name);
		return id;
	}

	/* The functions that are more than one instruction have their own writing. */
	switch (name) {
	case WGSL_NAME_ALL:
	case WGSL_NAME_ANY:
		id = builtin_truth(emitter, node, name);
		break;
	case WGSL_NAME_SELECT:
		id = builtin_select(emitter, node);
		break;
	case WGSL_NAME_ABS:
		id = builtin_absolute(emitter, node);
		break;
	case WGSL_NAME_CLAMP:
		id = builtin_clamp(emitter, node);
		break;
	case WGSL_NAME_SATURATE:
		id = builtin_saturate(emitter, node);
		break;
	case WGSL_NAME_SMOOTHSTEP:
		id = builtin_smoothstep(emitter, node);
		break;
	case WGSL_NAME_MIX:
		id = builtin_mix(emitter, node);
		break;
	case WGSL_NAME_FMA:
		id = builtin_fused(emitter, node);
		break;
	case WGSL_NAME_LENGTH:
	case WGSL_NAME_DISTANCE:
		id = builtin_measure(emitter, node, name);
		break;
	case WGSL_NAME_DOT:
		id = builtin_dot(emitter, node);
		break;
	case WGSL_NAME_TRANSPOSE:
		id = builtin_transpose(emitter, node);
		break;
	default:
		/* A function of the table is one instruction; the others are emit-pack.c's. */
		row = builtin_find(name);
		if (row != NULL)
			id = builtin_instruction_call(emitter, node, name);
		else
			id = builtin_bits(emitter, node, name);
		break;
	}

	/* Succeeded: the value. */
	return id;
}

/* A function that is one instruction of GLSL.std.450 on its arguments. */
static uint32_t
builtin_instruction_call(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name)
{
	struct builtin_call call;
	uint32_t kind;
	uint32_t number;
	uint32_t id;

	/* The arguments, then the instruction of their kind. */
	builtin_gather(emitter, node, &call);
	kind = builtin_kind(emitter, call.types[0]);
	number = builtin_number(emitter, name, kind);
	id = wgsl_emit_ext(emitter, number, call.type_id, call.arguments, call.count);

	/* Succeeded: the result. */
	return id;
}

/* A function of bits, packed words, values in two parts or derivatives: the arguments, then emit-pack.c. */
static uint32_t
builtin_bits(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name)
{
	struct builtin_call call;
	uint32_t id;

	/* The arguments left to right, as for every function. */
	builtin_gather(emitter, node, &call);
	id = wgsl_emit_bits(emitter, node, name, call.arguments);

	/* Succeeded: the value. */
	return id;
}

/* abs: a u32 is itself. */
static uint32_t
builtin_absolute(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct builtin_call call;
	uint32_t kind;
	uint32_t number;
	uint32_t id;

	/* The argument, which an unsigned integer is already. */
	builtin_gather(emitter, node, &call);
	kind = builtin_kind(emitter, call.types[0]);
	if (kind == WGSL_TYPE_U32)
		return call.arguments[0];

	/* The instruction of the other kinds. */
	number = builtin_number(emitter, WGSL_NAME_ABS, kind);
	id = wgsl_emit_ext(emitter, number, call.type_id, call.arguments, call.count);

	/* Succeeded: the magnitude. */
	return id;
}

/* all and any: a fold of a vector of bools; a bool alone is itself. */
static uint32_t
builtin_truth(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name)
{
	struct builtin_call call;
	uint32_t count;
	uint32_t opcode;
	uint32_t id;

	/* A scalar has nothing to fold. */
	builtin_gather(emitter, node, &call);
	count = wgsl_emit_component_count(emitter, call.types[0]);
	if (count == 0U)
		return call.arguments[0];

	/* OpAll or OpAny of the vector. */
	opcode = BUILTIN_OP_ANY;
	if (name == WGSL_NAME_ALL)
		opcode = BUILTIN_OP_ALL;
	id = wgsl_emit_op(emitter, opcode, call.type_id, call.arguments, 1U);

	/* Succeeded: the bool. */
	return id;
}

/* select(f, t, cond): the true value where the condition holds. */
static uint32_t
builtin_select(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct builtin_call call;
	uint32_t parts[BUILTIN_COMPONENTS];
	uint32_t operands[3];
	uint32_t condition;
	uint32_t count;
	uint32_t width;
	uint32_t type_id;
	uint32_t index;
	uint32_t id;

	/* The false value, the true value and the condition, in that order. */
	builtin_gather(emitter, node, &call);
	condition = call.arguments[2];

	/* One bool for a vector is spread over it, as OpSelect of a vector needs. */
	count = wgsl_emit_component_count(emitter, call.type);
	width = wgsl_emit_component_count(emitter, call.types[2]);
	if (count != 0U && width == 0U) {
		for (index = 0U; index < count; index++)
			parts[index] = condition;
		type_id = wgsl_emit_vector_type(emitter, WGSL_TYPE_BOOL, count);
		condition = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, type_id, parts, count);
	}

	/* OpSelect takes the true value first. */
	operands[0] = condition;
	operands[1] = call.arguments[1];
	operands[2] = call.arguments[0];
	id = wgsl_emit_op(emitter, SPV_OP_SELECT, call.type_id, operands, 3U);

	/* Succeeded: the chosen value. */
	return id;
}

/*
 * clamp(e, low, high) is min(max(e, low), high): FClamp leaves the result of a
 * low bound above the high one undefined.
 */
static uint32_t
builtin_clamp(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct builtin_call call;
	uint32_t operands[2];
	uint32_t kind;
	uint32_t number;
	uint32_t raised;
	uint32_t id;

	/* The value and its bounds. */
	builtin_gather(emitter, node, &call);
	kind = builtin_kind(emitter, call.types[0]);

	/* The value raised to the low bound, then lowered to the high one. */
	number = builtin_number(emitter, WGSL_NAME_MAX, kind);
	operands[0] = call.arguments[0];
	operands[1] = call.arguments[1];
	raised = wgsl_emit_ext(emitter, number, call.type_id, operands, 2U);
	number = builtin_number(emitter, WGSL_NAME_MIN, kind);
	operands[0] = raised;
	operands[1] = call.arguments[2];
	id = wgsl_emit_ext(emitter, number, call.type_id, operands, 2U);

	/* Succeeded: the held value. */
	return id;
}

/* saturate(e): e held between 0 and 1. */
static uint32_t
builtin_saturate(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct builtin_call call;
	uint32_t id;

	/* The value, then held. */
	builtin_gather(emitter, node, &call);
	id = builtin_held(emitter, &call, call.arguments[0]);

	/* Succeeded: the held value. */
	return id;
}

/*
 * smoothstep(low, high, x) is t * t * (3 - 2t) with t the place of x between
 * low and high held in 0 to 1: SmoothStep leaves a low bound above the high one
 * undefined.
 */
static uint32_t
builtin_smoothstep(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct builtin_call call;
	uint32_t count;
	uint32_t shifted;
	uint32_t width;
	uint32_t ratio;
	uint32_t place;
	uint32_t squared;
	uint32_t twice;
	uint32_t two;
	uint32_t three;
	uint32_t rest;
	uint32_t id;

	/* The two bounds and the value. */
	builtin_gather(emitter, node, &call);

	/* t = (x - low) / (high - low), held in 0 to 1. */
	shifted = wgsl_emit_binary(emitter, WGSL_TOKEN_MINUS, call.type, call.arguments[2], call.arguments[0], 0);
	width = wgsl_emit_binary(emitter, WGSL_TOKEN_MINUS, call.type, call.arguments[1], call.arguments[0], 0);
	ratio = wgsl_emit_binary(emitter, WGSL_TOKEN_SLASH, call.type, shifted, width, 0);
	place = builtin_held(emitter, &call, ratio);

	/* t * t * (3 - 2t). */
	count = wgsl_emit_component_count(emitter, call.type);
	two = wgsl_emit_filled(emitter, WGSL_TYPE_F32, count, BUILTIN_BITS_TWO);
	three = wgsl_emit_filled(emitter, WGSL_TYPE_F32, count, BUILTIN_BITS_THREE);
	squared = wgsl_emit_binary(emitter, WGSL_TOKEN_STAR, call.type, place, place, 0);
	twice = wgsl_emit_binary(emitter, WGSL_TOKEN_STAR, call.type, two, place, 0);
	rest = wgsl_emit_binary(emitter, WGSL_TOKEN_MINUS, call.type, three, twice, 0);
	id = wgsl_emit_binary(emitter, WGSL_TOKEN_STAR, call.type, squared, rest, 0);

	/* Succeeded: the interpolation. */
	return id;
}

/* mix(a, b, t), a scalar t spread over the vector with it. */
static uint32_t
builtin_mix(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct builtin_call call;
	uint32_t count;
	uint32_t width;
	uint32_t id;

	/* The two ends and the weight. */
	builtin_gather(emitter, node, &call);
	count = wgsl_emit_component_count(emitter, call.type);
	width = wgsl_emit_component_count(emitter, call.types[2]);
	if (count != 0U && width == 0U)
		call.arguments[2] = wgsl_emit_splat(emitter, call.arguments[2], call.type);

	/* FMix takes the same shape for all three. */
	id = wgsl_emit_ext(emitter, BUILTIN_FMIX, call.type_id, call.arguments, 3U);

	/* Succeeded: the mixture. */
	return id;
}

/* fma(a, b, c) as a * b + c, either rounding of which WGSL takes. */
static uint32_t
builtin_fused(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct builtin_call call;
	uint32_t product;
	uint32_t id;

	/* The product, then the sum. */
	builtin_gather(emitter, node, &call);
	product = wgsl_emit_binary(emitter, WGSL_TOKEN_STAR, call.type, call.arguments[0], call.arguments[1], 0);
	id = wgsl_emit_binary(emitter, WGSL_TOKEN_PLUS, call.type, product, call.arguments[2], 0);

	/* Succeeded: the sum. */
	return id;
}

/*
 * length and distance: of a vector the instruction of the same name; of a
 * scalar the magnitude of the value or of the difference.
 */
static uint32_t
builtin_measure(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name)
{
	struct builtin_call call;
	uint32_t count;
	uint32_t number;
	uint32_t difference;
	uint32_t id;

	/* The points; a vector has an instruction. */
	builtin_gather(emitter, node, &call);
	count = wgsl_emit_component_count(emitter, call.types[0]);
	if (count != 0U) {
		number = BUILTIN_LENGTH;
		if (name == WGSL_NAME_DISTANCE)
			number = BUILTIN_DISTANCE;
		id = wgsl_emit_ext(emitter, number, call.type_id, call.arguments, call.count);
		return id;
	}

	/* A scalar's length is its magnitude, and its distance that of the difference. */
	difference = call.arguments[0];
	if (name == WGSL_NAME_DISTANCE)
		difference = wgsl_emit_binary(emitter, WGSL_TOKEN_MINUS, call.types[0], call.arguments[0], call.arguments[1], 0);
	id = wgsl_emit_ext(emitter, BUILTIN_FABS, call.type_id, &difference, 1U);

	/* Succeeded: the measure. */
	return id;
}

/*
 * dot: OpDot for f32; for the integers the sum of the products of the
 * components, which wraps as the specification says.
 */
static uint32_t
builtin_dot(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct builtin_call call;
	uint32_t operands[2];
	uint32_t kind;
	uint32_t count;
	uint32_t component_id;
	uint32_t lane;
	uint32_t left;
	uint32_t right;
	uint32_t product;
	uint32_t sum;
	uint32_t id;

	/* The two vectors. */
	builtin_gather(emitter, node, &call);
	kind = builtin_kind(emitter, call.types[0]);
	if (kind == WGSL_TYPE_F32) {
		id = wgsl_emit_op(emitter, SPV_OP_DOT, call.type_id, call.arguments, 2U);
		return id;
	}

	/* Each pair of components multiplied, and the products added up. */
	count = wgsl_emit_component_count(emitter, call.types[0]);
	component_id = wgsl_emit_type(emitter, kind, WGSL_FORM_VALUE);
	sum = 0U;
	for (lane = 0U; lane < count; lane++) {
		operands[0] = call.arguments[0];
		operands[1] = lane;
		left = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, component_id, operands, 2U);
		operands[0] = call.arguments[1];
		right = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, component_id, operands, 2U);
		product = wgsl_emit_binary(emitter, WGSL_TOKEN_STAR, kind, left, right, 0);
		if (lane == 0U)
			sum = product;
		else
			sum = wgsl_emit_binary(emitter, WGSL_TOKEN_PLUS, kind, sum, product, 0);
	}

	/* Succeeded: the sum. */
	return sum;
}

/* transpose: OpTranspose into the type of the result. */
static uint32_t
builtin_transpose(
	struct wgsl_emitter *emitter,
	uint32_t node)
{
	struct builtin_call call;
	uint32_t id;

	/* The matrix, then its transpose. */
	builtin_gather(emitter, node, &call);
	id = wgsl_emit_op(emitter, SPV_OP_TRANSPOSE, call.type_id, call.arguments, 1U);

	/* Succeeded: the transpose. */
	return id;
}

/* Evaluates the arguments of a call left to right, and finds the type it gives. */
static void
builtin_gather(
	struct wgsl_emitter *emitter,
	uint32_t node,
	struct builtin_call *call)
{
	uint32_t argument;
	uint32_t count;

	/* The result's type first, which the check has worked out. */
	memset(call, 0, sizeof(*call));
	call->type = wgsl_emit_type_of(emitter, node);

	/* Each argument as the type the check takes it as. */
	count = 0U;
	for (argument = emitter->tree->nodes[node].b; argument != 0U; argument = emitter->tree->nodes[argument].next) {
		if (count >= WGSL_BUILTIN_MOST)
			wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);
		call->types[count] = wgsl_emit_type_of(emitter, argument);
		call->arguments[count] = wgsl_emit_value(emitter, argument);
		count++;
	}
	call->count = count;
	call->type_id = wgsl_emit_type(emitter, call->type, WGSL_FORM_VALUE);
}

/* The scalar kind of a scalar, a vector or a matrix. */
static uint32_t
builtin_kind(
	struct wgsl_emitter *emitter,
	uint32_t type)
{
	const struct wgsl_type *found;

	/* A vector's and a matrix's components are scalars of one kind. */
	found = wgsl_type_at(&emitter->checked->types, type);
	if (found->kind == WGSL_TYPE_VECTOR || found->kind == WGSL_TYPE_MATRIX)
		return found->element;

	/* Succeeded: the scalar. */
	return found->kind;
}

/* The instruction of a function on a kind of component, from the table. */
static uint32_t
builtin_number(
	struct wgsl_emitter *emitter,
	uint32_t name,
	uint32_t kind)
{
	const struct builtin_row *row;
	uint32_t number;

	/* The row of the function. */
	row = builtin_find(name);
	if (row == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* The column of the kind. */
	number = BUILTIN_NONE;
	if (kind == WGSL_TYPE_F32)
		number = row->f32;
	else if (kind == WGSL_TYPE_I32)
		number = row->i32;
	else if (kind == WGSL_TYPE_U32)
		number = row->u32;
	if (number == BUILTIN_NONE)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_UNAVAILABLE);

	/* Succeeded: the instruction. */
	return number;
}

/* The row of a function in the table, or NULL. */
static const struct builtin_row *
builtin_find(
	uint32_t name)
{
	size_t index;

	/* The row of the name. */
	for (index = 0U; index < sizeof(builtin_rows) / sizeof(builtin_rows[0]); index++) {
		if (builtin_rows[index].name == name)
			return &builtin_rows[index];
	}

	/* No row: the function is not one instruction of the table. */
	return NULL;
}

/* A float value of the call's shape held between 0 and 1. */
static uint32_t
builtin_held(
	struct wgsl_emitter *emitter,
	const struct builtin_call *call,
	uint32_t value)
{
	uint32_t operands[3];
	uint32_t count;
	uint32_t id;

	/* FClamp with bounds in order has a defined result. */
	count = wgsl_emit_component_count(emitter, call->type);
	operands[0] = value;
	operands[1] = wgsl_emit_filled(emitter, WGSL_TYPE_F32, count, BUILTIN_BITS_ZERO);
	operands[2] = wgsl_emit_filled(emitter, WGSL_TYPE_F32, count, BUILTIN_BITS_ONE);
	id = wgsl_emit_ext(emitter, BUILTIN_FCLAMP, call->type_id, operands, 3U);

	/* Succeeded: the held value. */
	return id;
}
