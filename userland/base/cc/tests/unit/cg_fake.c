/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test machine of target-independent code generation: its operation
 * table, its lowering of a small IR subset, its MIR interpreter and its
 * random MIR generator.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "tests/unit/cg_fake.h"

ZC_STUB_STATIC static int fake_lower_function(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);
ZC_STUB_STATIC static void fake_operand_info(const struct cg_inst *inst, struct cg_operand_info *info);
ZC_STUB_STATIC static void fake_successors(const struct cg_inst *terminator, struct zc_vec *succs);
ZC_STUB_STATIC static void fake_spill_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);
ZC_STUB_STATIC static void fake_finish_frame(struct cg_func *func);
ZC_STUB_STATIC static void fake_emit_body(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);
ZC_STUB_STATIC static const char *fake_register_name(cg_reg reg, unsigned size);

/* The registers allocation may use, in preference order: 1, 2 caller-saved, 3, 4 callee-saved. */
static const cg_reg fake_allocatable[] = {
	1, 2, 3, 4, CG_REG_NONE
};

/* The two spill scratch registers. */
static const cg_reg fake_scratch[] = {
	5, 6, CG_REG_NONE
};

/* The one register class of the test machine; 3 and 4 are callee-saved. */
static const struct cg_reg_class fake_classes[1] = {
	{ "gpr", 8, fake_allocatable, fake_scratch, (1U << 3) | (1U << 4) }
};

/* The code generator of the test machine.  It has no target of its own. */
const struct cg_target_ops cg_fake_ops = {
	&zc_target_x86_64,
	1,
	fake_classes,
	fake_lower_function,
	fake_operand_info,
	fake_successors,
	fake_spill_code,
	fake_finish_frame,
	fake_emit_body,
	fake_register_name
};

/*
 * Runs a machine function before or after allocation with args in registers 1 and 2 and collects the FAKE_OUT values.
 */
int
cg_fake_run(
	const struct cg_func *func,
	const int64_t *args,
	unsigned arg_count,
	int64_t *outputs,
	unsigned *output_count,
	unsigned output_limit)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(args);
	ZC_UNUSED_PARAMETER(arg_count);
	ZC_UNUSED_PARAMETER(outputs);
	ZC_UNUSED_PARAMETER(output_count);
	ZC_UNUSED_PARAMETER(output_limit);

	ZC_STUB();
	return -1;
}

/*
 * Fills func with random MIR from seed: 1 to 6 blocks, 1 to 40 virtual registers, size instructions, loops bounded by counters.
 */
void
cg_fake_random_func(
	struct cg_func *func,
	uint64_t seed,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(seed);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/* Lowers the IR subset the tests use into fake MIR. */
ZC_STUB_STATIC static int
fake_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Reports the uses, defs, ties and fixed registers of one fake instruction. */
ZC_STUB_STATIC static void
fake_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(info);

	ZC_STUB();
}

/* Appends the blocks one fake terminator can reach. */
ZC_STUB_STATIC static void
fake_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	ZC_UNUSED_PARAMETER(terminator);
	ZC_UNUSED_PARAMETER(succs);

	ZC_STUB();
}

/* Appends FAKE_LD or FAKE_ST of a spill slot. */
ZC_STUB_STATIC static void
fake_spill_code(
	struct cg_func *func,
	struct zc_vec *insts,
	cg_reg reg,
	unsigned reg_class,
	int32_t slot,
	int is_load)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(insts);
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(reg_class);
	ZC_UNUSED_PARAMETER(slot);
	ZC_UNUSED_PARAMETER(is_load);

	ZC_STUB();
}

/* Assigns slot offsets from register 7 and saves the callee-saved registers. */
ZC_STUB_STATIC static void
fake_finish_frame(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/* Writes fake instructions in the machine's own syntax. */
ZC_STUB_STATIC static void
fake_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Returns r1 to r8. */
ZC_STUB_STATIC static const char *
fake_register_name(
	cg_reg reg,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}
