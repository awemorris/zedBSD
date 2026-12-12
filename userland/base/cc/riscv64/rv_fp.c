/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * riscv64 floating point: F and D instructions for float and double, and
 * binary128 long double in 16-byte slots through the C library's helper
 * functions.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

/*
 * How one floating comparison condition is computed: the instruction (0
 * feq, 1 flt, 2 fle), whether the operands are swapped, and whether the
 * result is inverted.
 */
struct rv_fcmp_rule {
	unsigned char op;		/* 0 feq, 1 flt, 2 fle */
	unsigned char swap;
	unsigned char invert;
};

/* FCMP condition -> rule, in enum ir_cond order from IR_FEQ.  Zero until filled. */
ZC_STUB_STATIC static const struct rv_fcmp_rule rv_fcmp_rules[6] = {
	{ 0, 0, 0 }
};

/* One binary128 helper by IR operation and types, a row of a constant table. */
struct rv_f128_helper {
	unsigned char ir_op;		/* enum ir_op, or a conversion key */
	unsigned char from_type;
	unsigned char to_type;
	const char *name;
};

/* The binary128 helpers; only the terminating row until the table is filled. */
ZC_STUB_STATIC static const struct rv_f128_helper rv_f128_helpers[] = {
	{ 0, 0, 0, NULL }
};

ZC_STUB_STATIC static void rv_fp_const(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_fp_arith(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_fp_neg(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_fp_compare(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
ZC_STUB_STATIC static void rv_fp_int_to_fp(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_fp_fp_to_int(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_fp_resize(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_fp_load_store(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_f128_call(struct rv_isel *isel, const char *helper, const struct ir_operand *left, const struct ir_operand *right, enum ir_type left_type, enum ir_type result_type, ir_vreg result);
ZC_STUB_STATIC static void rv_f128_arith(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_f128_compare(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
ZC_STUB_STATIC static void rv_f128_convert(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_f128_copy_const(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static uint32_t rv_runtime_symbol(struct rv_isel *isel, const char *name);

/*
 * Lowers one floating-point instruction: F and D instructions for F32 and F64, binary128 helper calls for F128.
 */
void
rv_fp_lower(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(next);

	ZC_STUB();
}

/* Lowers a floating constant: fmv from zero, or the bits through an integer register. */
ZC_STUB_STATIC static void
rv_fp_const(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers FP addition, subtraction, multiplication and division. */
ZC_STUB_STATIC static void
rv_fp_arith(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers floating negation with fsgnjn. */
ZC_STUB_STATIC static void
rv_fp_neg(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an FP comparison, fused with its branch when next. */
ZC_STUB_STATIC static void
rv_fp_compare(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(branch);

	ZC_STUB();
}

/* Lowers integer to float or double. */
ZC_STUB_STATIC static void
rv_fp_int_to_fp(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers float or double to integer, rounding toward zero. */
ZC_STUB_STATIC static void
rv_fp_fp_to_int(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers float to double and double to float. */
ZC_STUB_STATIC static void
rv_fp_resize(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers loads and stores of floating values. */
ZC_STUB_STATIC static void
rv_fp_load_store(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Calls a binary128 helper with arguments and a result in slots. */
ZC_STUB_STATIC static void
rv_f128_call(
	struct rv_isel *isel,
	const char *helper,
	const struct ir_operand *left,
	const struct ir_operand *right,
	enum ir_type left_type,
	enum ir_type result_type,
	ir_vreg result)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(helper);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(left_type);
	ZC_UNUSED_PARAMETER(result_type);
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
}

/* Lowers binary128 arithmetic through the helpers. */
ZC_STUB_STATIC static void
rv_f128_arith(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a binary128 comparison through the helpers. */
ZC_STUB_STATIC static void
rv_f128_compare(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(branch);

	ZC_STUB();
}

/* Lowers conversions to and from binary128 through the helpers. */
ZC_STUB_STATIC static void
rv_f128_convert(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a binary128 copy or constant into a slot. */
ZC_STUB_STATIC static void
rv_f128_copy_const(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Ir_module_runtime_symbol(isel->module, name) */
ZC_STUB_STATIC static uint32_t
rv_runtime_symbol(
	struct rv_isel *isel,
	const char *name)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}
