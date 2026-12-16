/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The identity values and the combiners of reductions.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * How a reduction treats a type.
 */
enum reduce_class {
	REDUCE_INTEGER,		/* I8 to I64, not a boolean */
	REDUCE_BOOL,		/* a boolean in I8 to I64: results are 0 or 1 */
	REDUCE_FLOAT,		/* F32 to F128 */
	REDUCE_COMPLEX		/* two floating parts in memory */
};

/*
 * A type as the reduction code needs it.
 */
struct reduce_type {
	enum reduce_class cls;
	enum ir_type type;		/* the value's type; the type of each part of a complex number */
	int is_signed;			/* an integer compared as signed */
	uint64_t imag_offset;		/* a complex number: where the imaginary part is */
	unsigned align;			/* the size of type, used as the alignment of loads and stores */
};

/*
 * The floating values a reduction needs.
 */
enum reduce_float {
	REDUCE_ZERO,		/* +0.0 */
	REDUCE_ONE,		/* 1.0 */
	REDUCE_NEG_INF,		/* minus infinity */
	REDUCE_POS_INF		/* plus infinity */
};

/* Static functions. */
static void reduce_type_of(const struct om_type *t, struct reduce_type *rt);
static void reduce_check(enum om_op op, const struct reduce_type *rt, int combine);
static uint64_t make_bits(uint32_t high, uint32_t low);
static uint64_t width_mask(enum ir_type type);
static uint64_t identity_bits(enum om_op op, const struct reduce_type *rt);
static enum reduce_float float_kind(enum om_op op);
static ir_vreg float_const(struct ir_builder *b, enum ir_type type, enum reduce_float kind);
static ir_vreg from_i32(struct ir_builder *b, enum ir_type type, ir_vreg value);
static ir_vreg normalize_bool(struct ir_builder *b, const struct reduce_type *rt, ir_vreg value);
static ir_vreg logical_value(struct ir_builder *b, const struct reduce_type *rt, ir_vreg value);
static ir_vreg logical_combine(struct ir_builder *b, enum om_op op, const struct reduce_type *rt, ir_vreg o, ir_vreg p);
static ir_vreg integer_combine(struct ir_builder *b, enum om_op op, const struct reduce_type *rt, ir_vreg o, ir_vreg p);
static void combine_extreme(struct ir_builder *b, enum om_op op, const struct reduce_type *rt, struct ir_operand orig, ir_vreg o, ir_vreg p);
static void combine_complex(struct ir_builder *b, const struct reduce_type *rt, struct ir_operand orig, struct ir_operand priv);

/*
 * Fills rt from the builder's description of a type.
 *
 * A type a reduction cannot take is an internal error.
 */
static void
reduce_type_of(
	const struct om_type *t,
	struct reduce_type *rt)
{
	const struct ir_agg *agg;

	rt->is_signed = 0;
	rt->imag_offset = 0;

	/* A complex number: two leaves of one floating type, the first at offset 0. */
	if ((t->flags & OM_T_COMPLEX) != 0) {
		agg = t->agg;
		if (t->ir != IR_BLK || agg == NULL || agg->leaf_count != 2)
			zc_internal_error(__FILE__, __LINE__, "OpenMP reduction on a type the builder does not take");

		if (agg->leaves[0].type != agg->leaves[1].type || !ir_type_is_float(agg->leaves[0].type) || agg->leaves[0].offset != 0)
			zc_internal_error(__FILE__, __LINE__, "OpenMP reduction on a type the builder does not take");

		rt->cls = REDUCE_COMPLEX;
		rt->type = agg->leaves[0].type;
		rt->imag_offset = agg->leaves[1].offset;
		rt->align = ir_type_size(rt->type);
		return;
	}

	/* The operand of a reduction is an arithmetic value, never a pointer. */
	if ((t->flags & OM_T_POINTER) != 0)
		zc_internal_error(__FILE__, __LINE__, "OpenMP reduction on a type the builder does not take");

	/* An integer or a boolean. */
	if (ir_type_is_int(t->ir)) {
		rt->cls = ((t->flags & OM_T_BOOL) != 0) ? REDUCE_BOOL : REDUCE_INTEGER;
		rt->type = t->ir;
		rt->is_signed = ((t->flags & OM_T_SIGNED) != 0);
		rt->align = ir_type_size(t->ir);
		return;
	}

	/* A floating value. */
	if (ir_type_is_float(t->ir)) {
		rt->cls = REDUCE_FLOAT;
		rt->type = t->ir;
		rt->align = ir_type_size(t->ir);
		return;
	}

	/* Void, or an aggregate that is not a complex number. */
	zc_internal_error(__FILE__, __LINE__, "OpenMP reduction on a type the builder does not take");
}

/*
 * Checks that op can be used with the type.
 *
 * combine is 1 for om_reduce_combine and 0 for om_reduce_init; the
 * combiner of a complex number is only + and -.  Any other pair is an
 * internal error.
 *
 * Values referenced: [OMP52] 5.5.3 (Table 5.1: the reduction identifiers
 * + - * & | ^ && ||; C does not allow & | ^ on a floating type, and
 * .eqv. and .neqv. are Fortran's logical operators; Table 5.2: max and
 * min).
 */
static void
reduce_check(
	enum om_op op,
	const struct reduce_type *rt,
	int combine)
{
	int suits;

	if (rt->cls == REDUCE_INTEGER || rt->cls == REDUCE_BOOL) {
		/* Integers and booleans take every reduction identifier. */
		suits = ((int)op >= (int)OM_OP_ADD && (int)op <= (int)OM_OP_MIN);
	} else if (rt->cls == REDUCE_FLOAT) {
		/* Floating values take the arithmetic, logical and ordering ones. */
		suits = (op == OM_OP_ADD || op == OM_OP_SUB || op == OM_OP_MUL || op == OM_OP_LAND || op == OM_OP_LOR || op == OM_OP_MAX || op == OM_OP_MIN);
	} else if (combine) {
		/* A complex number is combined by + and - only. */
		suits = (op == OM_OP_ADD || op == OM_OP_SUB);
	} else {
		/* A complex number starts from the identity of the operations C allows on it. */
		suits = (op == OM_OP_ADD || op == OM_OP_SUB || op == OM_OP_MUL || op == OM_OP_LAND || op == OM_OP_LOR);
	}

	if (!suits)
		zc_internal_error(__FILE__, __LINE__, "OpenMP reduction operation does not suit its type");
}

/*
 * Returns a 64-bit value from its two halves.
 */
static uint64_t
make_bits(
	uint32_t high,
	uint32_t low)
{
	return ((uint64_t)high << 32) | (uint64_t)low;
}

/*
 * Returns the mask of the bits of an integer type.
 */
static uint64_t
width_mask(
	enum ir_type type)
{
	unsigned size;

	/* All 64 bits cannot be made by a shift of 64. */
	size = ir_type_size(type);
	if (size >= 8)
		return make_bits(0xffffffffU, 0xffffffffU);

	return ((uint64_t)1 << (8 * size)) - 1;
}

/*
 * Returns the bits of the identity of op for an integer or boolean type.
 *
 * Procedure referenced: [OMP52] 5.5.3 (Table 5.1: 0 for + - | ^ || and
 * .neqv., 1 for * && and .eqv., all bits one for &; Table 5.2: the least
 * value of the type for max and the greatest for min).
 */
static uint64_t
identity_bits(
	enum om_op op,
	const struct reduce_type *rt)
{
	uint64_t mask;
	uint64_t sign;

	/* A boolean is 0 or 1: the identities that are 1 for any type, and the greatest value for min. */
	if (rt->cls == REDUCE_BOOL) {
		if (op == OM_OP_AND || op == OM_OP_MUL || op == OM_OP_LAND || op == OM_OP_MIN || op == OM_OP_EQV)
			return 1;

		return 0;
	}

	/* The identities that do not depend on the width. */
	if (op == OM_OP_MUL || op == OM_OP_LAND || op == OM_OP_EQV)
		return 1;

	if (op == OM_OP_AND)
		return width_mask(rt->type);

	/* max and min: the least and the greatest value of the integer type. */
	mask = width_mask(rt->type);
	sign = (mask >> 1) + 1;
	if (op == OM_OP_MAX) {
		if (rt->is_signed)
			return sign;

		return 0;
	}

	if (op == OM_OP_MIN) {
		if (rt->is_signed)
			return sign - 1;

		return mask;
	}

	/* The rest (+ - | ^ || .neqv.) start from 0. */
	return 0;
}

/*
 * Returns which floating value is the identity of op.
 *
 * Procedure referenced: [OMP52] 5.5.3 (Table 5.1: 0 for + - ||, 1 for *
 * &&; Table 5.2: for a floating type max starts from the least value,
 * minus infinity, and min from plus infinity).
 */
static enum reduce_float
float_kind(
	enum om_op op)
{
	/* The products start from 1.0. */
	if (op == OM_OP_MUL || op == OM_OP_LAND)
		return REDUCE_ONE;

	if (op == OM_OP_MAX)
		return REDUCE_NEG_INF;

	if (op == OM_OP_MIN)
		return REDUCE_POS_INF;

	return REDUCE_ZERO;
}

/*
 * Emits the constant of a floating value in type.
 *
 * Returns the register.
 */
static ir_vreg
float_const(
	struct ir_builder *b,
	enum ir_type type,
	enum reduce_float kind)
{
	uint64_t high;
	uint64_t low;

	/* The value is +0.0 unless a case below sets it. */
	high = 0;
	low = 0;

	/*
	 * Values referenced: IEEE 754-2008 3.4 (the encodings of binary32,
	 * binary64 and binary128: the sign, the biased exponent and the
	 * fraction; 1.0 has the biased exponent of the bias, infinity has
	 * an exponent of all ones and a zero fraction) and Intel 64 and
	 * IA-32 Architectures Software Developer's Manual, Volume 1, the
	 * double extended-precision floating-point format (the sign and
	 * the 15-bit exponent in the high 16 bits of the 80, and the
	 * 64-bit significand with its explicit integer bit in the low 64).
	 */
	switch (type) {
	case IR_F32:
		/* 1.0f is 0x3f800000, the infinities are 0x7f800000 and 0xff800000. */
		if (kind == REDUCE_ONE)
			low = 0x3f800000U;
		else if (kind == REDUCE_NEG_INF)
			low = 0xff800000U;
		else if (kind == REDUCE_POS_INF)
			low = 0x7f800000U;
		break;
	case IR_F64:
		/* 1.0 is 0x3ff0000000000000, the infinities are 0x7ff0... and 0xfff0.... */
		if (kind == REDUCE_ONE)
			low = make_bits(0x3ff00000U, 0);
		else if (kind == REDUCE_NEG_INF)
			low = make_bits(0xfff00000U, 0);
		else if (kind == REDUCE_POS_INF)
			low = make_bits(0x7ff00000U, 0);
		break;
	case IR_F80:
		/* The significand has its integer bit set for every value but zero. */
		if (kind != REDUCE_ZERO)
			low = make_bits(0x80000000U, 0);

		if (kind == REDUCE_ONE)
			high = 0x3fff;
		else if (kind == REDUCE_NEG_INF)
			high = 0xffff;
		else if (kind == REDUCE_POS_INF)
			high = 0x7fff;
		break;
	case IR_F128:
		/* The high half holds the sign, the exponent and the top of the fraction. */
		if (kind == REDUCE_ONE)
			high = make_bits(0x3fff0000U, 0);
		else if (kind == REDUCE_NEG_INF)
			high = make_bits(0xffff0000U, 0);
		else if (kind == REDUCE_POS_INF)
			high = make_bits(0x7fff0000U, 0);
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "OpenMP reduction on a type the builder does not take");
	}

	return ir_emit_const(b, type, low, high);
}

/*
 * Converts an I32 value to the integer type (the result of a comparison, 0
 * or 1).
 *
 * Returns the register of the converted value, or value itself for I32.
 */
static ir_vreg
from_i32(
	struct ir_builder *b,
	enum ir_type type,
	ir_vreg value)
{
	/* A narrow type loses the high bits, which are zero. */
	if (type == IR_I8 || type == IR_I16)
		return ir_emit_convert(b, IR_TRUNC, type, IR_I32, ir_opd_vreg(value));

	/* A wide type is zero extended. */
	if (type == IR_I64)
		return ir_emit_convert(b, IR_ZEXT, IR_I64, IR_I32, ir_opd_vreg(value));

	return value;
}

/*
 * Makes the value of a boolean 0 or 1: value != 0 in its type.
 *
 * Returns the register.
 *
 * Procedure referenced: C17 6.3.1.2 (a conversion to _Bool gives 0 if the
 * value compares equal to 0, else 1).
 */
static ir_vreg
normalize_bool(
	struct ir_builder *b,
	const struct reduce_type *rt,
	ir_vreg value)
{
	ir_vreg flag;

	flag = ir_emit_compare(b, IR_ICMP, IR_NE, rt->type, ir_opd_vreg(value), ir_opd_imm(0));

	return from_i32(b, rt->type, flag);
}

/*
 * Returns an I32 register that is 1 when the value is not 0, 0 otherwise.
 */
static ir_vreg
logical_value(
	struct ir_builder *b,
	const struct reduce_type *rt,
	ir_vreg value)
{
	ir_vreg zero;

	/* A floating value is compared with 0.0; NaN is not 0. */
	if (rt->cls == REDUCE_FLOAT) {
		zero = float_const(b, rt->type, REDUCE_ZERO);
		return ir_emit_compare(b, IR_FCMP, IR_FNE, rt->type, ir_opd_vreg(value), ir_opd_vreg(zero));
	}

	return ir_emit_compare(b, IR_ICMP, IR_NE, rt->type, ir_opd_vreg(value), ir_opd_imm(0));
}

/*
 * Emits && || .eqv. or .neqv. of two values, the truth value converted
 * back to the type.
 *
 * Returns the register of the result.
 *
 * Procedure referenced: [OMP52] 5.5.3 (Table 5.1: the combiner of && is
 * omp_out = omp_in && omp_out, of || omp_out = omp_in || omp_out, and of
 * .eqv. and .neqv. the same on logical values; both operands are compared
 * with 0, and the order does not change the value).
 */
static ir_vreg
logical_combine(
	struct ir_builder *b,
	enum om_op op,
	const struct reduce_type *rt,
	ir_vreg o,
	ir_vreg p)
{
	ir_vreg a;
	ir_vreg c;
	ir_vreg flag;

	/* Both operands as truth values. */
	a = logical_value(b, rt, o);
	c = logical_value(b, rt, p);

	/* The truth value of the result, as an I32. */
	if (op == OM_OP_LAND)
		flag = ir_emit_binary(b, IR_AND, IR_I32, ir_opd_vreg(a), ir_opd_vreg(c));
	else if (op == OM_OP_LOR)
		flag = ir_emit_binary(b, IR_OR, IR_I32, ir_opd_vreg(a), ir_opd_vreg(c));
	else if (op == OM_OP_EQV)
		flag = ir_emit_compare(b, IR_ICMP, IR_EQ, IR_I32, ir_opd_vreg(a), ir_opd_vreg(c));
	else
		flag = ir_emit_compare(b, IR_ICMP, IR_NE, IR_I32, ir_opd_vreg(a), ir_opd_vreg(c));

	/* A floating value is 1.0 or 0.0. */
	if (rt->cls == REDUCE_FLOAT)
		return ir_emit_convert(b, IR_UITOFP, rt->type, IR_I32, ir_opd_vreg(flag));

	return from_i32(b, rt->type, flag);
}

/*
 * Emits the combiner of an integer or boolean type for the operations other
 * than max and min.
 *
 * Returns the register of the result, ready to be stored.
 *
 * Procedure referenced: [OMP52] 5.5.3 (Table 5.1: the combiners
 * omp_out += omp_in for + and -, *= for *, and &= |= ^= for the bit
 * operations).
 */
static ir_vreg
integer_combine(
	struct ir_builder *b,
	enum om_op op,
	const struct reduce_type *rt,
	ir_vreg o,
	ir_vreg p)
{
	enum ir_op ir_op;
	ir_vreg r;

	/* The logical operators compare with 0 first. */
	if (op == OM_OP_LAND || op == OM_OP_LOR || op == OM_OP_EQV || op == OM_OP_NEQV)
		return logical_combine(b, op, rt, o, p);

	/* The - identifier combines with +. */
	if (op == OM_OP_MUL)
		ir_op = IR_MUL;
	else if (op == OM_OP_AND)
		ir_op = IR_AND;
	else if (op == OM_OP_OR)
		ir_op = IR_OR;
	else if (op == OM_OP_XOR)
		ir_op = IR_XOR;
	else
		ir_op = IR_ADD;

	r = ir_emit_binary(b, ir_op, rt->type, ir_opd_vreg(o), ir_opd_vreg(p));

	/* A boolean result is made 0 or 1. */
	if (rt->cls == REDUCE_BOOL)
		return normalize_bool(b, rt, r);

	return r;
}

/*
 * Emits max or min: *orig = p when p is greater (max) or less (min) than o.
 *
 * Leaves the builder in the block after the store.  A floating comparison
 * is false for NaN, so a NaN in p leaves orig as it is.
 *
 * Procedure referenced: [OMP52] 5.5.3 (Table 5.2: the combiner of max is
 * omp_out = omp_in > omp_out ? omp_in : omp_out, and of min
 * omp_in < omp_out ? omp_in : omp_out).
 */
static void
combine_extreme(
	struct ir_builder *b,
	enum om_op op,
	const struct reduce_type *rt,
	struct ir_operand orig,
	ir_vreg o,
	ir_vreg p)
{
	struct ir_block *take;
	struct ir_block *done;
	enum ir_cond cond;
	ir_vreg wins;

	/* The comparison of p with o, in the signedness of the type. */
	if (rt->cls == REDUCE_FLOAT) {
		cond = (op == OM_OP_MAX) ? IR_FGT : IR_FLT;
		wins = ir_emit_compare(b, IR_FCMP, cond, rt->type, ir_opd_vreg(p), ir_opd_vreg(o));
	} else {
		if (rt->is_signed)
			cond = (op == OM_OP_MAX) ? IR_SGT : IR_SLT;
		else
			cond = (op == OM_OP_MAX) ? IR_UGT : IR_ULT;

		wins = ir_emit_compare(b, IR_ICMP, cond, rt->type, ir_opd_vreg(p), ir_opd_vreg(o));
	}

	/* A branch stores p only when it wins. */
	take = ir_block_new(b->func);
	done = ir_block_new(b->func);
	ir_emit_cbr(b, ir_opd_vreg(wins), take, done);
	ir_builder_set_block(b, take);
	ir_emit_store(b, rt->type, orig, 0, ir_opd_vreg(p), rt->align, 0);
	ir_emit_br(b, done);
	ir_builder_set_block(b, done);
}

/*
 * Emits the sum of a complex number: the real parts, then the imaginary
 * parts.
 *
 * Procedure referenced: [OMP52] 5.5.3 (Table 5.1: the combiner of + and -
 * is omp_out += omp_in, which adds the parts of a complex number).
 */
static void
combine_complex(
	struct ir_builder *b,
	const struct reduce_type *rt,
	struct ir_operand orig,
	struct ir_operand priv)
{
	uint64_t offsets[2];
	ir_vreg o;
	ir_vreg p;
	ir_vreg r;
	unsigned i;

	offsets[0] = 0;
	offsets[1] = rt->imag_offset;

	/* Each part is loaded from both, added and stored to the original. */
	for (i = 0; i < 2; i++) {
		o = ir_emit_load(b, rt->type, orig, (int64_t)offsets[i], rt->align, 0);
		p = ir_emit_load(b, rt->type, priv, (int64_t)offsets[i], rt->align, 0);
		r = ir_emit_binary(b, IR_FADD, rt->type, ir_opd_vreg(o), ir_opd_vreg(p));
		ir_emit_store(b, rt->type, orig, (int64_t)offsets[i], ir_opd_vreg(r), rt->align, 0);
	}
}

/*
 * Stores the identity value of a reduction.
 */
void
om_reduce_init(
	struct ir_builder *b,
	enum om_op op,
	const struct om_type *t,
	struct ir_operand priv)
{
	struct reduce_type rt;
	ir_vreg value;
	ir_vreg zero;

	/* The builder has a block; the type and the pair are checked. */
	om_builder_ready(b);
	reduce_type_of(t, &rt);
	reduce_check(op, &rt, 0);

	/* An integer or a boolean: the bits of the identity as an immediate. */
	if (rt.cls == REDUCE_INTEGER || rt.cls == REDUCE_BOOL) {
		ir_emit_store(b, rt.type, priv, 0, ir_opd_imm(identity_bits(op, &rt)), rt.align, 0);
		return;
	}

	/* A floating value: a constant of the identity. */
	value = float_const(b, rt.type, float_kind(op));
	ir_emit_store(b, rt.type, priv, 0, ir_opd_vreg(value), rt.align, 0);
	if (rt.cls == REDUCE_FLOAT)
		return;

	/* A complex number: the identity is in the real part, 0 in the imaginary part. */
	zero = float_const(b, rt.type, REDUCE_ZERO);
	ir_emit_store(b, rt.type, priv, (int64_t)rt.imag_offset, ir_opd_vreg(zero), rt.align, 0);
}

/*
 * Emits the entry of the reduction lock.
 */
void
om_reduce_lock(
	struct ir_builder *b)
{
	om_rt_call(b, OM_RT_REDUCE_ENTER, NULL, 0);
}

/*
 * Emits the exit of the reduction lock.
 */
void
om_reduce_unlock(
	struct ir_builder *b)
{
	om_rt_call(b, OM_RT_REDUCE_EXIT, NULL, 0);
}

/*
 * Emits the combination of a private copy into the original.
 */
void
om_reduce_combine(
	struct ir_builder *b,
	enum om_op op,
	const struct om_type *t,
	struct ir_operand orig,
	struct ir_operand priv)
{
	struct reduce_type rt;
	ir_vreg o;
	ir_vreg p;
	ir_vreg r;

	/* The builder has a block; the type and the pair are checked. */
	om_builder_ready(b);
	reduce_type_of(t, &rt);
	reduce_check(op, &rt, 1);

	/* A complex number is added part by part. */
	if (rt.cls == REDUCE_COMPLEX) {
		combine_complex(b, &rt, orig, priv);
		return;
	}

	/* Both values are read, the original first. */
	o = ir_emit_load(b, rt.type, orig, 0, rt.align, 0);
	p = ir_emit_load(b, rt.type, priv, 0, rt.align, 0);

	/* max and min branch on a comparison. */
	if (op == OM_OP_MAX || op == OM_OP_MIN) {
		combine_extreme(b, op, &rt, orig, o, p);
		return;
	}

	/* A floating value is combined by the floating operations. */
	if (rt.cls == REDUCE_FLOAT) {
		if (op == OM_OP_LAND || op == OM_OP_LOR)
			r = logical_combine(b, op, &rt, o, p);
		else if (op == OM_OP_MUL)
			r = ir_emit_binary(b, IR_FMUL, rt.type, ir_opd_vreg(o), ir_opd_vreg(p));
		else
			r = ir_emit_binary(b, IR_FADD, rt.type, ir_opd_vreg(o), ir_opd_vreg(p));
	} else {
		r = integer_combine(b, op, &rt, o, p);
	}

	/* The result goes to the original. */
	ir_emit_store(b, rt.type, orig, 0, ir_opd_vreg(r), rt.align, 0);
}
