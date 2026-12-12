/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The assembly text of arm64 MIR: register names, memory forms, adrp with
 * :lo12: and :got: modifiers, block labels, jump tables, and far
 * conditional branches in large functions (an inverted branch around an
 * unconditional one).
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

/* General register names: [hardware number 0..30][w, x].  The name tables hold no names until filled. */
ZC_STUB_STATIC static const char *const a64_gpr_names[31][2] = {
	{ NULL, NULL }
};

/* V register names: [number 0..31][s, d, q]. */
ZC_STUB_STATIC static const char *const a64_fpr_names[32][3] = {
	{ NULL, NULL, NULL }
};

/* Condition names by enum a64_cond: "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al". */
ZC_STUB_STATIC static const char *const a64_condition_names[15] = {
	NULL
};

ZC_STUB_STATIC static void a64_emit_inst(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, int far_branches, struct zc_buf *out);
ZC_STUB_STATIC static void a64_emit_operand(const struct cg_func *func, const struct ir_module *module, const struct cg_operand *operand, struct zc_buf *out);
ZC_STUB_STATIC static void a64_emit_memory(const struct cg_mem *mem, struct zc_buf *out);
ZC_STUB_STATIC static void a64_emit_symbol(const struct ir_module *module, uint32_t symbol, int64_t addend, const char *modifier, struct zc_buf *out);
ZC_STUB_STATIC static void a64_emit_block_label(const struct cg_func *func, const struct ir_module *module, uint32_t block, struct zc_buf *out);
ZC_STUB_STATIC static void a64_emit_jump_table(const struct cg_func *func, const struct ir_module *module, const struct cg_block *block, size_t first, struct zc_buf *out);
ZC_STUB_STATIC static void a64_emit_far_conditional(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, unsigned serial, struct zc_buf *out);
ZC_STUB_STATIC static int a64_function_is_large(const struct cg_func *func);
ZC_STUB_STATIC static const char *a64_mnemonic(const struct cg_inst *inst);
ZC_STUB_STATIC static void a64_emit_atomic_rmw_loop(const struct cg_inst *inst, unsigned serial, struct zc_buf *out);
ZC_STUB_STATIC static void a64_emit_cmpxchg_loop(const struct cg_inst *inst, unsigned serial, struct zc_buf *out);
ZC_STUB_STATIC static void a64_emit_tls_gd(const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);

/*
 * Writes one function's body as arm64 assembly: block labels, instructions, far branches and jump tables.
 */
void
a64_emit_body(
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
 * Returns the name of a register accessed with size bytes.
 */
const char *
a64_register_name(
	cg_reg reg,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}

/* Writes one instruction line. */
ZC_STUB_STATIC static void
a64_emit_inst(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	int far_branches,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(far_branches);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes one operand in AT&T form. */
ZC_STUB_STATIC static void
a64_emit_operand(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_operand *operand,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes a memory operand. */
ZC_STUB_STATIC static void
a64_emit_memory(
	const struct cg_mem *mem,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(mem);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes a symbol reference with its modifier. */
ZC_STUB_STATIC static void
a64_emit_symbol(
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend,
	const char *modifier,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(addend);
	ZC_UNUSED_PARAMETER(modifier);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes the name cg_emit_block_label makes, so all targets use one form. */
ZC_STUB_STATIC static void
a64_emit_block_label(
	const struct cg_func *func,
	const struct ir_module *module,
	uint32_t block,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes the jump table that follows a table jump. */
ZC_STUB_STATIC static void
a64_emit_jump_table(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_block *block,
	size_t first,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(first);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes a far conditional branch as an inverted branch around an unconditional one. */
ZC_STUB_STATIC static void
a64_emit_far_conditional(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	unsigned serial,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(serial);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Tells whether a function may hold branches beyond the conditional range. */
ZC_STUB_STATIC static int
a64_function_is_large(
	const struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/* Returns the mnemonic of an instruction. */
ZC_STUB_STATIC static const char *
a64_mnemonic(
	const struct cg_inst *inst)
{
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return NULL;
}

/* Writes the exclusive-load and store loop of an atomic read-modify-write (C11) */
ZC_STUB_STATIC static void
a64_emit_atomic_rmw_loop(
	const struct cg_inst *inst,
	unsigned serial,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(serial);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes the loop of a compare-and-exchange (C11) */
ZC_STUB_STATIC static void
a64_emit_cmpxchg_loop(
	const struct cg_inst *inst,
	unsigned serial,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(serial);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes the general-dynamic TLS sequence (C11) */
ZC_STUB_STATIC static void
a64_emit_tls_gd(
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}
