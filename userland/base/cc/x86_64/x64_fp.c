/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * x86_64 floating point: SSE scalar instructions for float and double, and
 * x87 for long double through memory (each operation loads its operands,
 * computes, and stores its result to a slot), so that no x87 register is
 * live between instructions.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"

/*
 * How one floating comparison condition is computed from ucomis flags:
 * whether to swap the operands, the first SETCC, the second SETCC (0xff
 * when one suffices) and whether the two combine with OR or AND.
 */
struct x64_fcmp_rule {
	unsigned char swap;
	unsigned char first;
	unsigned char second;	/* 0xff when one SETCC suffices */
	unsigned char combine_or;
};

/* FCMP condition -> rule, in enum ir_cond order from IR_FEQ.  Holds zero rows until filled. */
ZC_STUB_STATIC static const struct x64_fcmp_rule x64_fcmp_rules[6] = {
	{ 0, 0, 0, 0 }
};

ZC_STUB_STATIC static void x64_fp_const(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_fp_arith_sse(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_fp_neg_sse(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_fp_compare_sse(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
ZC_STUB_STATIC static void x64_fp_int_to_sse(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_fp_sse_to_int(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_fp_sse_resize(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_fp_x87_arith(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_fp_x87_compare(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
ZC_STUB_STATIC static void x64_fp_x87_convert(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_fp_x87_truncate_to_int(struct x64_isel *isel, int32_t source_slot, cg_reg result, unsigned size, int is_signed);
ZC_STUB_STATIC static void x64_fp_store_f80_constant(struct x64_isel *isel, int32_t slot, uint64_t low, uint64_t high);
ZC_STUB_STATIC static void x64_fp_complex_return(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_fp_complex_call_result(struct x64_isel *isel, const struct ir_inst *inst);

/*
 * Lowers one floating-point instruction: SSE for F32 and F64, x87 through memory for F80.
 */
void
x64_fp_lower(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(next);

	ZC_STUB();
}

/* Lowers a floating constant: xor for +0, a constant load otherwise. */
ZC_STUB_STATIC static void
x64_fp_const(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers SSE addition, subtraction, multiplication and division. */
ZC_STUB_STATIC static void
x64_fp_arith_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers SSE negation by flipping the sign bit. */
ZC_STUB_STATIC static void
x64_fp_neg_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an SSE comparison by its rule, fused with its branch when next. */
ZC_STUB_STATIC static void
x64_fp_compare_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(branch);

	ZC_STUB();
}

/* Lowers integer to float or double, with the unsigned 64-bit sequence. */
ZC_STUB_STATIC static void
x64_fp_int_to_sse(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers float or double to integer, with the unsigned 64-bit sequence. */
ZC_STUB_STATIC static void
x64_fp_sse_to_int(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers float to double and double to float. */
ZC_STUB_STATIC static void
x64_fp_sse_resize(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers long double arithmetic through memory. */
ZC_STUB_STATIC static void
x64_fp_x87_arith(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a long double comparison. */
ZC_STUB_STATIC static void
x64_fp_x87_compare(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(branch);

	ZC_STUB();
}

/* Lowers conversions to and from long double. */
ZC_STUB_STATIC static void
x64_fp_x87_convert(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Converts a long double slot to an integer truncating, with the control word changed around it. */
ZC_STUB_STATIC static void
x64_fp_x87_truncate_to_int(
	struct x64_isel *isel,
	int32_t source_slot,
	cg_reg result,
	unsigned size,
	int is_signed)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(source_slot);
	ZC_UNUSED_PARAMETER(result);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(is_signed);

	ZC_STUB();
}

/* Stores a long double constant into a slot. */
ZC_STUB_STATIC static void
x64_fp_store_f80_constant(
	struct x64_isel *isel,
	int32_t slot,
	uint64_t low,
	uint64_t high)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(slot);
	ZC_UNUSED_PARAMETER(low);
	ZC_UNUSED_PARAMETER(high);

	ZC_STUB();
}

/* Lowers the return of a complex value (C99) */
ZC_STUB_STATIC static void
x64_fp_complex_return(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers the result of a call returning a complex value (C99) */
ZC_STUB_STATIC static void
x64_fp_complex_call_result(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
