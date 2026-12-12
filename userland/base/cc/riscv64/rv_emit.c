/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The assembly text of riscv64 MIR: ABI register names, offset(base)
 * memory forms, auipc pairs with %pcrel_hi and %pcrel_lo labels, li
 * sequences, jump tables, and conditional branches lengthened into an
 * inverted branch around a jal when the target is beyond 4 KiB.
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

/* ABI names of x0 to x31.  The name tables hold no names until filled. */
ZC_STUB_STATIC static const char *const rv_xreg_names[32] = {
	NULL
};

/* ABI names of f0 to f31. */
ZC_STUB_STATIC static const char *const rv_freg_names[32] = {
	NULL
};

/* Mnemonics by MIR opcode, for the opcodes that are one instruction. */
ZC_STUB_STATIC static const char *const rv_mnemonics[RV_OP_LIMIT] = {
	NULL
};

/* Branch mnemonics by enum rv_cond. */
ZC_STUB_STATIC static const char *const rv_branch_names[8] = {
	NULL
};

/* The inverse of each branch condition, for lengthened branches. */
ZC_STUB_STATIC static const unsigned char rv_branch_inverse[8] = {
	0
};

ZC_STUB_STATIC static void rv_emit_inst(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, int long_branch, struct zc_buf *out, unsigned *label_count);
ZC_STUB_STATIC static void rv_emit_memory(const struct cg_operand *operand, struct zc_buf *out);
ZC_STUB_STATIC static void rv_emit_symbol(const struct ir_module *module, uint32_t symbol, int64_t addend, struct zc_buf *out);
ZC_STUB_STATIC static void rv_emit_pcrel_pair(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out, unsigned *label_count);
ZC_STUB_STATIC static void rv_emit_li(cg_reg reg, int64_t value, struct zc_buf *out);
ZC_STUB_STATIC static void rv_emit_jump_table(const struct cg_func *func, const struct ir_module *module, const struct cg_block *block, size_t first, struct zc_buf *out, unsigned *label_count);
ZC_STUB_STATIC static void rv_layout_branches(const struct cg_func *func, unsigned char *long_branch);

/*
 * Writes one function's body as riscv64 assembly: block labels, instructions, lengthened branches and jump tables.
 */
void
rv_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Returns the ABI name of a register.
 */
const char *
rv_register_name(
	cg_reg reg,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the bytes the instruction expands to (4 for each machine instruction).
 */
unsigned
rv_inst_length(
	const struct cg_inst *inst)
{
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Writes one instruction line. */
ZC_STUB_STATIC static void
rv_emit_inst(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	int long_branch,
	struct zc_buf *out,
	unsigned *label_count)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(long_branch);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(label_count);

	ZC_STUB();
}

/* Writes a memory operand. */
ZC_STUB_STATIC static void
rv_emit_memory(
	const struct cg_operand *operand,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes a symbol reference with its modifier. */
ZC_STUB_STATIC static void
rv_emit_symbol(
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(addend);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes an auipc and addi pair with its %pcrel_lo label. */
ZC_STUB_STATIC static void
rv_emit_pcrel_pair(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out,
	unsigned *label_count)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(label_count);

	ZC_STUB();
}

/* Writes the li sequence of a constant. */
ZC_STUB_STATIC static void
rv_emit_li(
	cg_reg reg,
	int64_t value,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes the jump table that follows a table jump. */
ZC_STUB_STATIC static void
rv_emit_jump_table(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_block *block,
	size_t first,
	struct zc_buf *out,
	unsigned *label_count)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(first);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(label_count);

	ZC_STUB();
}

/* Decides which conditional branches must be lengthened, to a fixed point. */
ZC_STUB_STATIC static void
rv_layout_branches(
	const struct cg_func *func,
	unsigned char *long_branch)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(long_branch);

	ZC_STUB();
}
