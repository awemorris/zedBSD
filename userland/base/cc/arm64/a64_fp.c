/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * arm64 floating point: FP instructions for float and double in V
 * registers, and binary128 long double in 16-byte slots through the C
 * library's helper functions (__addtf3 and the others), called by the
 * ordinary calling convention.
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
#include "arm64/a64.h"

/* FCMP condition -> arm64 condition, in enum ir_cond order from IR_FEQ.  Zero until filled. */
ZC_STUB_STATIC static const unsigned char a64_fcmp_condition[6] = {
	0
};

/*
 * One binary128 helper by role (A64_F128_ADD and the others), a row of a
 * constant table.
 */
struct a64_f128_helper {
	unsigned char role;
	const char *name;
};

/* The binary128 helpers; only the terminating row until the table is filled. */
ZC_STUB_STATIC static const struct a64_f128_helper a64_f128_helpers[] = {
	{ 0, NULL }
};

ZC_STUB_STATIC static void a64_fp_const(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_fp_arith(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_fp_compare(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
ZC_STUB_STATIC static void a64_fp_convert(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_f128_call(struct a64_isel *isel, uint32_t runtime_symbol, const int32_t *argument_slots, unsigned argument_count, enum ir_type result_type, cg_reg result, int32_t result_slot);
ZC_STUB_STATIC static uint32_t a64_runtime_symbol(struct a64_isel *isel, const char *name);
ZC_STUB_STATIC static void a64_f128_arith(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_f128_compare(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
ZC_STUB_STATIC static void a64_f128_convert(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_f128_negate(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_f128_copy(struct a64_isel *isel, int32_t to_slot, int32_t from_slot);
ZC_STUB_STATIC static void a64_f128_store_constant(struct a64_isel *isel, int32_t slot, uint64_t low, uint64_t high);

/*
 * Lowers one floating-point instruction: FP instructions for F32 and F64, binary128 helper calls through slots for F128.
 */
void
a64_fp_lower(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(next);

	ZC_STUB();
}

/* Lowers a floating constant: fmov of zero, or the bits through a general register. */
ZC_STUB_STATIC static void
a64_fp_const(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers FP addition, subtraction, multiplication and division. */
ZC_STUB_STATIC static void
a64_fp_arith(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an FP comparison, fused with its branch when next. */
ZC_STUB_STATIC static void
a64_fp_compare(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(branch);

	ZC_STUB();
}

/* Lowers conversions between integers, float and double. */
ZC_STUB_STATIC static void
a64_fp_convert(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Calls a binary128 helper with arguments and a result in slots. */
ZC_STUB_STATIC static void
a64_f128_call(
	struct a64_isel *isel,
	uint32_t runtime_symbol,
	const int32_t *argument_slots,
	unsigned argument_count,
	enum ir_type result_type,
	cg_reg result,
	int32_t result_slot)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(runtime_symbol);
	ZC_UNUSED_PARAMETER(argument_slots);
	ZC_UNUSED_PARAMETER(argument_count);
	ZC_UNUSED_PARAMETER(result_type);
	ZC_UNUSED_PARAMETER(result);
	ZC_UNUSED_PARAMETER(result_slot);

	ZC_STUB();
}

/* Returns the module symbol of a runtime helper. */
ZC_STUB_STATIC static uint32_t
a64_runtime_symbol(
	struct a64_isel *isel,
	const char *name)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Lowers binary128 arithmetic through the helpers. */
ZC_STUB_STATIC static void
a64_f128_arith(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a binary128 comparison through the helpers. */
ZC_STUB_STATIC static void
a64_f128_compare(
	struct a64_isel *isel,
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
a64_f128_convert(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers binary128 negation by flipping the sign bit in memory. */
ZC_STUB_STATIC static void
a64_f128_negate(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Copies a binary128 value between slots. */
ZC_STUB_STATIC static void
a64_f128_copy(
	struct a64_isel *isel,
	int32_t to_slot,
	int32_t from_slot)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(to_slot);
	ZC_UNUSED_PARAMETER(from_slot);

	ZC_STUB();
}

/* Stores a binary128 constant into a slot. */
ZC_STUB_STATIC static void
a64_f128_store_constant(
	struct a64_isel *isel,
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
