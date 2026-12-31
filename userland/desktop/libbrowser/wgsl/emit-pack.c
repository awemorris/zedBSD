/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of the built-in functions of bits, packed words, values in two
 * parts (frexp, modf), ldexp and derivatives.  The arguments are evaluated by
 * the caller (emit-builtin.c).
 *
 * Where SPIR-V or GLSL.std.450 gives what WGSL gives, one instruction is
 * written.  Elsewhere the function is written out: the counting of zeros from
 * the position of a bit, the fields of bits with their offset and width held
 * inside the word, and the packing of normalized numbers, whose rounding
 * GLSL.std.450 leaves open and WGSL fixes at floor(0.5 + v).
 */

#include "wgsl/emit-internal.h"

#include "wgsl/names.h"

#include <errno.h>

/* GLSL.std.450's instructions, by their numbers in its specification. */
#define PACK_FLOOR		8U
#define PACK_UMIN		38U
#define PACK_FCLAMP		43U
#define PACK_SCLAMP		45U
#define PACK_MODF_STRUCT	36U
#define PACK_FREXP_STRUCT	52U
#define PACK_LDEXP		53U
#define PACK_PACK_HALF		58U
#define PACK_UNPACK_SNORM_2X16	60U
#define PACK_UNPACK_UNORM_2X16	61U
#define PACK_UNPACK_HALF	62U
#define PACK_UNPACK_SNORM_4X8	63U
#define PACK_UNPACK_UNORM_4X8	64U
#define PACK_FIND_I_LSB		73U
#define PACK_FIND_S_MSB		74U
#define PACK_FIND_U_MSB		75U

/* The most components of a vector. */
#define PACK_COMPONENTS		4U

/* The bits of a word, and of one of its four bytes. */
#define PACK_WORD_BITS		32U
#define PACK_BYTE_BITS		8U

/* The words of the floats -1, 0, 0.5, 1, 127, 255, 32767 and 65535. */
#define PACK_BITS_MINUS_ONE	0xbf800000U
#define PACK_BITS_ZERO		0x00000000U
#define PACK_BITS_HALF		0x3f000000U
#define PACK_BITS_ONE		0x3f800000U
#define PACK_BITS_127		0x42fe0000U
#define PACK_BITS_255		0x437f0000U
#define PACK_BITS_32767		0x46fffe00U
#define PACK_BITS_65535		0x477fff00U

/* The most ldexp's exponent is held to, past what any float needs. */
#define PACK_EXPONENT_MOST	300

/* A function that is one instruction on a value of 32 bits. */
struct pack_row {
	uint16_t name;		/* enum wgsl_predeclared */
	uint16_t opcode;	/* SPIR-V's, or 0 */
	uint16_t number;	/* GLSL.std.450's, or 0 */
};

/*
 * The functions of one instruction on their one argument.  The table is
 * constant, so any thread may read it.
 */
static const struct pack_row pack_rows[] = {
	{ WGSL_NAME_COUNT_ONE_BITS, SPV_OP_BIT_COUNT, 0U },
	{ WGSL_NAME_REVERSE_BITS, SPV_OP_BIT_REVERSE, 0U },
	{ WGSL_NAME_FIRST_TRAILING_BIT, 0U, PACK_FIND_I_LSB },
	{ WGSL_NAME_PACK2X16FLOAT, 0U, PACK_PACK_HALF },
	{ WGSL_NAME_UNPACK4X8SNORM, 0U, PACK_UNPACK_SNORM_4X8 },
	{ WGSL_NAME_UNPACK4X8UNORM, 0U, PACK_UNPACK_UNORM_4X8 },
	{ WGSL_NAME_UNPACK2X16SNORM, 0U, PACK_UNPACK_SNORM_2X16 },
	{ WGSL_NAME_UNPACK2X16UNORM, 0U, PACK_UNPACK_UNORM_2X16 },
	{ WGSL_NAME_UNPACK2X16FLOAT, 0U, PACK_UNPACK_HALF },
	{ WGSL_NAME_FREXP, 0U, PACK_FREXP_STRUCT },
	{ WGSL_NAME_MODF, 0U, PACK_MODF_STRUCT },
	{ WGSL_NAME_DPDX, SPV_OP_DPDX, 0U },
	{ WGSL_NAME_DPDX_COARSE, SPV_OP_DPDX_COARSE, 0U },
	{ WGSL_NAME_DPDX_FINE, SPV_OP_DPDX_FINE, 0U },
	{ WGSL_NAME_DPDY, SPV_OP_DPDY, 0U },
	{ WGSL_NAME_DPDY_COARSE, SPV_OP_DPDY_COARSE, 0U },
	{ WGSL_NAME_DPDY_FINE, SPV_OP_DPDY_FINE, 0U },
	{ WGSL_NAME_FWIDTH, SPV_OP_FWIDTH, 0U },
	{ WGSL_NAME_FWIDTH_COARSE, SPV_OP_FWIDTH_COARSE, 0U },
	{ WGSL_NAME_FWIDTH_FINE, SPV_OP_FWIDTH_FINE, 0U }
};

/* One call: its name, its arguments already evaluated, and the types of its first argument and its result. */
struct pack_call {
	uint32_t name;
	const uint32_t *arguments;
	uint32_t type;		/* the WGSL type of the result */
	uint32_t type_id;	/* its id */
	uint32_t first;		/* the WGSL type of the first argument */
};

static uint32_t pack_table(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_leading_zeros(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_trailing_zeros(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_leading_bit(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_field(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_dot_bytes(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_normalized(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_integers(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_apart(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_quantized(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_scaled(struct wgsl_emitter *emitter, const struct pack_call *call);
static uint32_t pack_join(struct wgsl_emitter *emitter, uint32_t value, uint32_t part_type, uint32_t lanes, uint32_t width);
static uint32_t pack_two(struct wgsl_emitter *emitter, uint32_t opcode, uint32_t type_id, uint32_t left, uint32_t right);
static uint32_t pack_part(struct wgsl_emitter *emitter, uint32_t type_id, uint32_t value, uint32_t index);
static uint32_t pack_type(struct wgsl_emitter *emitter, uint32_t kind, uint32_t count);
static void pack_derivative_control(struct wgsl_emitter *emitter);

/*
 * Gives the id of the value of a call of a built-in function of bits, packed
 * words, values in two parts or derivatives, from its evaluated arguments.
 * The other functions not translated yet are refused.
 */
uint32_t
wgsl_emit_bits(
	struct wgsl_emitter *emitter,
	uint32_t node,
	uint32_t name,
	const uint32_t *arguments)
{
	struct pack_call call;
	uint32_t id;

	/* The result and the first argument, as the check takes them. */
	call.name = name;
	call.arguments = arguments;
	call.type = wgsl_emit_type_of(emitter, node);
	call.type_id = wgsl_emit_type(emitter, call.type, WGSL_FORM_VALUE);
	call.first = wgsl_emit_type_of(emitter, emitter->tree->nodes[node].b);

	/* The functions that are more than one instruction have their own writing. */
	switch (name) {
	case WGSL_NAME_COUNT_LEADING_ZEROS:
		id = pack_leading_zeros(emitter, &call);
		break;
	case WGSL_NAME_COUNT_TRAILING_ZEROS:
		id = pack_trailing_zeros(emitter, &call);
		break;
	case WGSL_NAME_FIRST_LEADING_BIT:
		id = pack_leading_bit(emitter, &call);
		break;
	case WGSL_NAME_EXTRACT_BITS:
	case WGSL_NAME_INSERT_BITS:
		id = pack_field(emitter, &call);
		break;
	case WGSL_NAME_DOT4_U8_PACKED:
	case WGSL_NAME_DOT4_I8_PACKED:
		id = pack_dot_bytes(emitter, &call);
		break;
	case WGSL_NAME_PACK4X8SNORM:
	case WGSL_NAME_PACK4X8UNORM:
	case WGSL_NAME_PACK2X16SNORM:
	case WGSL_NAME_PACK2X16UNORM:
		id = pack_normalized(emitter, &call);
		break;
	case WGSL_NAME_PACK4X_I8:
	case WGSL_NAME_PACK4X_U8:
	case WGSL_NAME_PACK4X_I8_CLAMP:
	case WGSL_NAME_PACK4X_U8_CLAMP:
		id = pack_integers(emitter, &call);
		break;
	case WGSL_NAME_UNPACK4X_I8:
	case WGSL_NAME_UNPACK4X_U8:
		id = pack_apart(emitter, &call);
		break;
	case WGSL_NAME_QUANTIZE_TO_F16:
		id = pack_quantized(emitter, &call);
		break;
	case WGSL_NAME_LDEXP:
		id = pack_scaled(emitter, &call);
		break;
	default:
		id = pack_table(emitter, &call);
		break;
	}

	/* Succeeded: the value. */
	return id;
}

/* A function that is one instruction on its argument; frexp and modf give a structure. */
static uint32_t
pack_table(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	const struct pack_row *row;
	size_t index;
	uint32_t id;

	/* The row of the function. */
	row = NULL;
	for (index = 0U; index < sizeof(pack_rows) / sizeof(pack_rows[0]); index++) {
		if (pack_rows[index].name == call->name) {
			row = &pack_rows[index];
			break;
		}
	}
	if (row == NULL)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LATER);

	/* A coarse or a fine derivative needs its capability. */
	if (row->opcode >= SPV_OP_DPDX_FINE && row->opcode <= SPV_OP_FWIDTH_COARSE)
		pack_derivative_control(emitter);

	/* The instruction of SPIR-V, or else of GLSL.std.450. */
	if (row->opcode != 0U)
		id = wgsl_emit_op(emitter, row->opcode, call->type_id, call->arguments, 1U);
	else
		id = wgsl_emit_ext(emitter, row->number, call->type_id, call->arguments, 1U);

	/* Succeeded: the result. */
	return id;
}

/*
 * countLeadingZeros(e) is 31 less the number of the highest set bit of e taken
 * as unsigned; that number is -1 for 0, which gives 32.
 */
static uint32_t
pack_leading_zeros(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t kind;
	uint32_t count;
	uint32_t unsigned_id;
	uint32_t value;
	uint32_t highest;
	uint32_t last;
	uint32_t id;

	/* The value as unsigned, so that its sign bit counts as any other. */
	kind = wgsl_emit_component_type(emitter, call->type);
	count = wgsl_emit_component_count(emitter, call->type);
	unsigned_id = pack_type(emitter, WGSL_TYPE_U32, count);
	value = call->arguments[0];
	if (kind == WGSL_TYPE_I32)
		value = wgsl_emit_op(emitter, SPV_OP_BITCAST, unsigned_id, &value, 1U);

	/* 31 less the number of the highest set bit, then as the result's kind. */
	highest = wgsl_emit_ext(emitter, PACK_FIND_U_MSB, unsigned_id, &value, 1U);
	last = wgsl_emit_filled(emitter, WGSL_TYPE_U32, count, PACK_WORD_BITS - 1U);
	id = pack_two(emitter, SPV_OP_I_SUB, unsigned_id, last, highest);
	if (kind == WGSL_TYPE_I32)
		id = wgsl_emit_op(emitter, SPV_OP_BITCAST, call->type_id, &id, 1U);

	/* Succeeded: the count. */
	return id;
}

/*
 * countTrailingZeros(e) is the number of the lowest set bit, which is -1 for 0:
 * taken as unsigned and held to at most 32.
 */
static uint32_t
pack_trailing_zeros(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t operands[2];
	uint32_t kind;
	uint32_t count;
	uint32_t id;

	/* The lowest bit's number, held by an unsigned minimum. */
	kind = wgsl_emit_component_type(emitter, call->type);
	count = wgsl_emit_component_count(emitter, call->type);
	operands[0] = wgsl_emit_ext(emitter, PACK_FIND_I_LSB, call->type_id, call->arguments, 1U);
	operands[1] = wgsl_emit_filled(emitter, kind, count, PACK_WORD_BITS);
	id = wgsl_emit_ext(emitter, PACK_UMIN, call->type_id, operands, 2U);

	/* Succeeded: the count. */
	return id;
}

/* firstLeadingBit: the highest set bit, or for an i32 the highest bit that differs from the sign. */
static uint32_t
pack_leading_bit(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t kind;
	uint32_t number;
	uint32_t id;

	/* The instruction of the kind; both give -1 where WGSL does. */
	kind = wgsl_emit_component_type(emitter, call->type);
	number = PACK_FIND_U_MSB;
	if (kind == WGSL_TYPE_I32)
		number = PACK_FIND_S_MSB;
	id = wgsl_emit_ext(emitter, number, call->type_id, call->arguments, 1U);

	/* Succeeded: the bit's number. */
	return id;
}

/*
 * extractBits and insertBits, with the offset held to at most 32 and the
 * width to what is left.  A field of no bits gives 0, or the value kept, by a
 * selection: the instruction's result at an offset of 32 need not be defined.
 */
static uint32_t
pack_field(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t operands[4];
	uint32_t parts[PACK_COMPONENTS];
	uint32_t kind;
	uint32_t count;
	uint32_t unsigned_id;
	uint32_t word;
	uint32_t offset;
	uint32_t width;
	uint32_t room;
	uint32_t empty;
	uint32_t condition;
	uint32_t fallback;
	uint32_t raw;
	uint32_t bool_id;
	uint32_t index;
	uint32_t at;
	uint32_t opcode;
	uint32_t id;

	/* The offset and the width are the last two arguments. */
	at = 1U;
	if (call->name == WGSL_NAME_INSERT_BITS)
		at = 2U;
	kind = wgsl_emit_component_type(emitter, call->type);
	count = wgsl_emit_component_count(emitter, call->type);

	/* o = min(offset, 32) and c = min(count, 32 - o). */
	unsigned_id = pack_type(emitter, WGSL_TYPE_U32, 0U);
	word = wgsl_emit_uint(emitter, PACK_WORD_BITS);
	operands[0] = call->arguments[at];
	operands[1] = word;
	offset = wgsl_emit_ext(emitter, PACK_UMIN, unsigned_id, operands, 2U);
	room = pack_two(emitter, SPV_OP_I_SUB, unsigned_id, word, offset);
	operands[0] = call->arguments[at + 1U];
	operands[1] = room;
	width = wgsl_emit_ext(emitter, PACK_UMIN, unsigned_id, operands, 2U);

	/* The instruction, whose signed extraction copies the field's top bit up. */
	operands[0] = call->arguments[0];
	if (call->name == WGSL_NAME_INSERT_BITS) {
		operands[1] = call->arguments[1];
		operands[2] = offset;
		operands[3] = width;
		raw = wgsl_emit_op(emitter, SPV_OP_BIT_FIELD_INSERT, call->type_id, operands, 4U);
		fallback = call->arguments[0];
	} else {
		operands[1] = offset;
		operands[2] = width;
		opcode = SPV_OP_BIT_FIELD_U_EXTRACT;
		if (kind == WGSL_TYPE_I32)
			opcode = SPV_OP_BIT_FIELD_S_EXTRACT;
		raw = wgsl_emit_op(emitter, opcode, call->type_id, operands, 3U);
		fallback = wgsl_emit_filled(emitter, kind, count, 0U);
	}

	/* Where no bits are taken; a vector's selection needs a bool for each component. */
	bool_id = pack_type(emitter, WGSL_TYPE_BOOL, 0U);
	condition = wgsl_emit_uint(emitter, 0U);
	empty = pack_two(emitter, SPV_OP_I_EQUAL, bool_id, width, condition);
	condition = empty;
	if (count != 0U) {
		for (index = 0U; index < count; index++)
			parts[index] = empty;
		bool_id = pack_type(emitter, WGSL_TYPE_BOOL, count);
		condition = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, bool_id, parts, count);
	}
	operands[0] = condition;
	operands[1] = fallback;
	operands[2] = raw;
	id = wgsl_emit_op(emitter, SPV_OP_SELECT, call->type_id, operands, 3U);

	/* Succeeded: the field, or the word it was put in. */
	return id;
}

/*
 * dot4U8Packed and dot4I8Packed: the four bytes of each word taken apart,
 * multiplied in pairs and added up.
 */
static uint32_t
pack_dot_bytes(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t operands[3];
	uint32_t words[2];
	uint32_t taken[2];
	uint32_t side;
	uint32_t lane;
	uint32_t opcode;
	uint32_t product;
	uint32_t sum;

	/* A signed extraction works on the words taken as signed. */
	opcode = SPV_OP_BIT_FIELD_U_EXTRACT;
	words[0] = call->arguments[0];
	words[1] = call->arguments[1];
	if (call->name == WGSL_NAME_DOT4_I8_PACKED) {
		opcode = SPV_OP_BIT_FIELD_S_EXTRACT;
		for (side = 0U; side < 2U; side++)
			words[side] = wgsl_emit_op(emitter, SPV_OP_BITCAST, call->type_id, &words[side], 1U);
	}

	/* Each byte of the two words, their product, and the sum. */
	sum = 0U;
	for (lane = 0U; lane < 4U; lane++) {
		for (side = 0U; side < 2U; side++) {
			operands[0] = words[side];
			operands[1] = wgsl_emit_uint(emitter, lane * PACK_BYTE_BITS);
			operands[2] = wgsl_emit_uint(emitter, PACK_BYTE_BITS);
			taken[side] = wgsl_emit_op(emitter, opcode, call->type_id, operands, 3U);
		}
		product = pack_two(emitter, SPV_OP_I_MUL, call->type_id, taken[0], taken[1]);
		if (lane == 0U)
			sum = product;
		else
			sum = pack_two(emitter, SPV_OP_I_ADD, call->type_id, sum, product);
	}

	/* Succeeded: the sum. */
	return sum;
}

/*
 * pack4x8snorm, pack4x8unorm, pack2x16snorm and pack2x16unorm: each component
 * held in range, scaled, rounded as floor(0.5 + v), and put in its place.
 */
static uint32_t
pack_normalized(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t operands[3];
	uint32_t lanes;
	uint32_t width;
	uint32_t scale;
	uint32_t low;
	uint32_t opcode;
	uint32_t float_id;
	uint32_t integer_id;
	uint32_t part_id;
	uint32_t value;
	uint32_t id;
	int is_signed;

	/* The width of a part, its scale, and whether it has a sign. */
	lanes = wgsl_emit_component_count(emitter, call->first);
	width = PACK_WORD_BITS / lanes;
	is_signed = 0;
	switch (call->name) {
	case WGSL_NAME_PACK4X8SNORM:
		scale = PACK_BITS_127;
		is_signed = 1;
		break;
	case WGSL_NAME_PACK4X8UNORM:
		scale = PACK_BITS_255;
		break;
	case WGSL_NAME_PACK2X16SNORM:
		scale = PACK_BITS_32767;
		is_signed = 1;
		break;
	default:
		scale = PACK_BITS_65535;
		break;
	}
	low = PACK_BITS_ZERO;
	if (is_signed != 0)
		low = PACK_BITS_MINUS_ONE;

	/* v = floor(0.5 + scale * min(1, max(low, e))). */
	float_id = wgsl_emit_type(emitter, call->first, WGSL_FORM_VALUE);
	operands[0] = call->arguments[0];
	operands[1] = wgsl_emit_filled(emitter, WGSL_TYPE_F32, lanes, low);
	operands[2] = wgsl_emit_filled(emitter, WGSL_TYPE_F32, lanes, PACK_BITS_ONE);
	value = wgsl_emit_ext(emitter, PACK_FCLAMP, float_id, operands, 3U);
	operands[0] = wgsl_emit_filled(emitter, WGSL_TYPE_F32, lanes, scale);
	value = pack_two(emitter, SPV_OP_F_MUL, float_id, value, operands[0]);
	operands[0] = wgsl_emit_filled(emitter, WGSL_TYPE_F32, lanes, PACK_BITS_HALF);
	value = pack_two(emitter, SPV_OP_F_ADD, float_id, operands[0], value);
	value = wgsl_emit_ext(emitter, PACK_FLOOR, float_id, &value, 1U);

	/* The whole numbers, in two's complement where signed. */
	opcode = SPV_OP_CONVERT_F_TO_U;
	integer_id = pack_type(emitter, WGSL_TYPE_U32, lanes);
	part_id = pack_type(emitter, WGSL_TYPE_U32, 0U);
	if (is_signed != 0) {
		opcode = SPV_OP_CONVERT_F_TO_S;
		integer_id = pack_type(emitter, WGSL_TYPE_I32, lanes);
		part_id = pack_type(emitter, WGSL_TYPE_I32, 0U);
	}
	value = wgsl_emit_op(emitter, opcode, integer_id, &value, 1U);
	id = pack_join(emitter, value, part_id, lanes, width);

	/* Succeeded: the word. */
	return id;
}

/* pack4xI8, pack4xU8 and the clamping forms: the low byte of each component. */
static uint32_t
pack_integers(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t operands[3];
	uint32_t vector_id;
	uint32_t part_id;
	uint32_t kind;
	uint32_t value;
	uint32_t id;

	/* The clamping forms hold each component to what a byte of the kind holds. */
	value = call->arguments[0];
	kind = wgsl_emit_component_type(emitter, call->first);
	vector_id = wgsl_emit_type(emitter, call->first, WGSL_FORM_VALUE);
	if (call->name == WGSL_NAME_PACK4X_I8_CLAMP) {
		operands[0] = value;
		operands[1] = wgsl_emit_filled(emitter, WGSL_TYPE_I32, 4U, (uint32_t)-128);
		operands[2] = wgsl_emit_filled(emitter, WGSL_TYPE_I32, 4U, 127U);
		value = wgsl_emit_ext(emitter, PACK_SCLAMP, vector_id, operands, 3U);
	} else if (call->name == WGSL_NAME_PACK4X_U8_CLAMP) {
		operands[0] = value;
		operands[1] = wgsl_emit_filled(emitter, WGSL_TYPE_U32, 4U, 255U);
		value = wgsl_emit_ext(emitter, PACK_UMIN, vector_id, operands, 2U);
	}

	/* The low bytes in their places. */
	part_id = pack_type(emitter, kind, 0U);
	id = pack_join(emitter, value, part_id, 4U, PACK_BYTE_BITS);

	/* Succeeded: the word. */
	return id;
}

/* unpack4xI8 and unpack4xU8: each byte of the word, a signed one with its sign copied up. */
static uint32_t
pack_apart(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t parts[PACK_COMPONENTS];
	uint32_t part_id;
	uint32_t shift;
	uint32_t mask;
	uint32_t lane;
	uint32_t kind;
	uint32_t id;

	/* A signed byte is shifted to the top and back down; an unsigned one is shifted down and masked. */
	kind = wgsl_emit_component_type(emitter, call->type);
	part_id = pack_type(emitter, kind, 0U);
	for (lane = 0U; lane < 4U; lane++) {
		if (kind == WGSL_TYPE_I32) {
			shift = wgsl_emit_uint(emitter, PACK_WORD_BITS - PACK_BYTE_BITS - lane * PACK_BYTE_BITS);
			parts[lane] = pack_two(emitter, SPV_OP_SHIFT_LEFT_LOGICAL, part_id, call->arguments[0], shift);
			shift = wgsl_emit_uint(emitter, PACK_WORD_BITS - PACK_BYTE_BITS);
			parts[lane] = pack_two(emitter, SPV_OP_SHIFT_RIGHT_ARITHMETIC, part_id, parts[lane], shift);
		} else {
			shift = wgsl_emit_uint(emitter, lane * PACK_BYTE_BITS);
			parts[lane] = pack_two(emitter, SPV_OP_SHIFT_RIGHT_LOGICAL, part_id, call->arguments[0], shift);
			mask = wgsl_emit_uint(emitter, 0xffU);
			parts[lane] = pack_two(emitter, SPV_OP_BITWISE_AND, part_id, parts[lane], mask);
		}
	}
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, call->type_id, parts, 4U);

	/* Succeeded: the vector. */
	return id;
}

/*
 * quantizeToF16: each component rounded to a binary16 and back, by packing it
 * into the halves of a word and unpacking them.  Both instructions are marked
 * NoContraction: a driver must not cancel the one with the other, which would
 * leave the value as it was.
 */
static uint32_t
pack_quantized(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t parts[PACK_COMPONENTS];
	uint32_t operands[2];
	uint32_t count;
	uint32_t lanes;
	uint32_t lane;
	uint32_t float_id;
	uint32_t pair_id;
	uint32_t word_id;
	uint32_t value;
	uint32_t pair;
	uint32_t word;
	uint32_t id;

	/* A scalar is one component. */
	count = wgsl_emit_component_count(emitter, call->type);
	lanes = count;
	if (lanes == 0U)
		lanes = 1U;
	float_id = pack_type(emitter, WGSL_TYPE_F32, 0U);
	pair_id = pack_type(emitter, WGSL_TYPE_F32, 2U);
	word_id = pack_type(emitter, WGSL_TYPE_U32, 0U);

	/* The component beside a zero, packed to halves and unpacked. */
	for (lane = 0U; lane < lanes; lane++) {
		value = call->arguments[0];
		if (count != 0U)
			value = pack_part(emitter, float_id, value, lane);
		operands[0] = value;
		operands[1] = wgsl_emit_filled(emitter, WGSL_TYPE_F32, 0U, PACK_BITS_ZERO);
		pair = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, pair_id, operands, 2U);
		word = wgsl_emit_ext(emitter, PACK_PACK_HALF, word_id, &pair, 1U);
		glsl_module_decorate(&emitter->module, word, SPV_DECORATION_NO_CONTRACTION, NULL, 0U);
		pair = wgsl_emit_ext(emitter, PACK_UNPACK_HALF, pair_id, &word, 1U);
		glsl_module_decorate(&emitter->module, pair, SPV_DECORATION_NO_CONTRACTION, NULL, 0U);
		parts[lane] = pack_part(emitter, float_id, pair, 0U);
	}
	if (count == 0U)
		return parts[0];
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_CONSTRUCT, call->type_id, parts, count);

	/* Succeeded: the rounded vector. */
	return id;
}

/*
 * ldexp(e1, e2) with the exponent held to a range no float leaves, for a
 * driver need not define a larger one.
 */
static uint32_t
pack_scaled(
	struct wgsl_emitter *emitter,
	const struct pack_call *call)
{
	uint32_t operands[3];
	uint32_t integer_id;
	uint32_t count;
	uint32_t held;
	uint32_t id;

	/* The exponent held, then the instruction. */
	count = wgsl_emit_component_count(emitter, call->type);
	integer_id = pack_type(emitter, WGSL_TYPE_I32, count);
	operands[0] = call->arguments[1];
	operands[1] = wgsl_emit_filled(emitter, WGSL_TYPE_I32, count, (uint32_t)-PACK_EXPONENT_MOST);
	operands[2] = wgsl_emit_filled(emitter, WGSL_TYPE_I32, count, (uint32_t)PACK_EXPONENT_MOST);
	held = wgsl_emit_ext(emitter, PACK_SCLAMP, integer_id, operands, 3U);
	operands[0] = call->arguments[0];
	operands[1] = held;
	id = wgsl_emit_ext(emitter, PACK_LDEXP, call->type_id, operands, 2U);

	/* Succeeded: the scaled value. */
	return id;
}

/*
 * Puts the low bits of each component of a vector at its place in one word,
 * the first component lowest.  part_type is the id of a component's type.
 */
static uint32_t
pack_join(
	struct wgsl_emitter *emitter,
	uint32_t value,
	uint32_t part_type,
	uint32_t lanes,
	uint32_t width)
{
	uint32_t word_id;
	uint32_t mask;
	uint32_t shift;
	uint32_t part;
	uint32_t lane;
	uint32_t word;

	/* Each component masked to its width, shifted to its place and joined. */
	word_id = pack_type(emitter, WGSL_TYPE_U32, 0U);
	mask = wgsl_emit_uint(emitter, 0xffffffffU >> (PACK_WORD_BITS - width));
	word = 0U;
	for (lane = 0U; lane < lanes; lane++) {
		part = pack_part(emitter, part_type, value, lane);
		part = pack_two(emitter, SPV_OP_BITWISE_AND, word_id, part, mask);
		shift = wgsl_emit_uint(emitter, lane * width);
		part = pack_two(emitter, SPV_OP_SHIFT_LEFT_LOGICAL, word_id, part, shift);
		if (lane == 0U)
			word = part;
		else
			word = pack_two(emitter, SPV_OP_BITWISE_OR, word_id, word, part);
	}

	/* Succeeded: the word. */
	return word;
}

/* An instruction of two operands. */
static uint32_t
pack_two(
	struct wgsl_emitter *emitter,
	uint32_t opcode,
	uint32_t type_id,
	uint32_t left,
	uint32_t right)
{
	uint32_t operands[2];
	uint32_t id;

	/* The two operands in order. */
	operands[0] = left;
	operands[1] = right;
	id = wgsl_emit_op(emitter, opcode, type_id, operands, 2U);

	/* Succeeded: the result. */
	return id;
}

/* One component of a vector's value. */
static uint32_t
pack_part(
	struct wgsl_emitter *emitter,
	uint32_t type_id,
	uint32_t value,
	uint32_t index)
{
	uint32_t operands[2];
	uint32_t id;

	/* OpCompositeExtract takes the number itself, not an id of it. */
	operands[0] = value;
	operands[1] = index;
	id = wgsl_emit_op(emitter, SPV_OP_COMPOSITE_EXTRACT, type_id, operands, 2U);

	/* Succeeded: the component. */
	return id;
}

/* The id of a scalar type (count 0) or of a vector of it, which need not be a type of the check's table. */
static uint32_t
pack_type(
	struct wgsl_emitter *emitter,
	uint32_t kind,
	uint32_t count)
{
	uint32_t id;

	/* A vector, or the scalar itself. */
	if (count != 0U) {
		id = wgsl_emit_vector_type(emitter, kind, count);
		return id;
	}
	id = wgsl_emit_type(emitter, kind, WGSL_FORM_VALUE);

	/* Succeeded: the scalar. */
	return id;
}

/* Declares the capability of the coarse and the fine derivatives, once. */
static void
pack_derivative_control(
	struct wgsl_emitter *emitter)
{
	const struct glsl_words *capabilities;
	uint32_t capability;
	size_t index;

	/* Each OpCapability is two words; the second names the capability. */
	capabilities = &emitter->module.capabilities;
	for (index = 1U; index < capabilities->count; index += 2U) {
		if (capabilities->data[index] == SPV_CAPABILITY_DERIVATIVE_CONTROL)
			return;
	}

	/* OpCapability DerivativeControl. */
	capability = SPV_CAPABILITY_DERIVATIVE_CONTROL;
	glsl_words_add(&emitter->module, &emitter->module.capabilities, SPV_OP_CAPABILITY, &capability, 1U);
}
