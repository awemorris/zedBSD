/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AT&T assembly text of x86_64 MIR: register names by size, memory
 * operands with RIP-relative, GOT and PLT forms, size suffixes, block
 * labels, and jump tables as PC-relative words.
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
 * Names of the general registers by size: [hardware number 0..15][1, 2, 4,
 * 8 bytes -> 0..3].  The name tables hold no names until filled.
 */
ZC_STUB_STATIC static const char *const x64_gpr_names[16][4] = {
	{ NULL, NULL, NULL, NULL }
};

/* Names of the XMM registers. */
ZC_STUB_STATIC static const char *const x64_xmm_names[16] = {
	NULL
};

/* Condition suffixes by tttn: "o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g". */
ZC_STUB_STATIC static const char *const x64_condition_names[16] = {
	NULL
};

ZC_STUB_STATIC static void x64_emit_inst(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
ZC_STUB_STATIC static void x64_emit_operand(const struct cg_func *func, const struct ir_module *module, const struct cg_operand *operand, struct zc_buf *out);
ZC_STUB_STATIC static void x64_emit_memory(const struct ir_module *module, const struct cg_mem *mem, struct zc_buf *out);
ZC_STUB_STATIC static void x64_emit_symbol(const struct ir_module *module, uint32_t symbol, int64_t addend, enum cg_sym_ref ref, struct zc_buf *out);
ZC_STUB_STATIC static void x64_emit_jump_table(const struct cg_func *func, const struct cg_block *block, size_t first, struct zc_buf *out);
ZC_STUB_STATIC static const char *x64_size_suffix(unsigned size);

/*
 * Writes one function's body as AT&T assembly: block labels, instructions and jump tables.
 */
void
x64_emit_body(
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
 * Returns the AT&T name of a register accessed with size bytes, without '%'.
 */
const char *
x64_register_name(
	cg_reg reg,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the AT&T mnemonic of an instruction with its size suffix.
 */
const char *
x64_mnemonic(
	const struct cg_inst *inst)
{
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return NULL;
}

/* Writes one instruction line. */
ZC_STUB_STATIC static void
x64_emit_inst(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes one operand in AT&T form. */
ZC_STUB_STATIC static void
x64_emit_operand(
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

/* Writes a memory operand in AT&T form. */
ZC_STUB_STATIC static void
x64_emit_memory(
	const struct ir_module *module,
	const struct cg_mem *mem,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(mem);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes a symbol reference with its PLT, GOTPCREL or TLS modifier. */
ZC_STUB_STATIC static void
x64_emit_symbol(
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend,
	enum cg_sym_ref ref,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(addend);
	ZC_UNUSED_PARAMETER(ref);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes the jump table that follows a table jump. */
ZC_STUB_STATIC static void
x64_emit_jump_table(
	const struct cg_func *func,
	const struct cg_block *block,
	size_t first,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(first);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Returns the AT&T suffix of an operand size. */
ZC_STUB_STATIC static const char *
x64_size_suffix(
	unsigned size)
{
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return NULL;
}
