/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for riscv64: IR into MIR over virtual registers.
 * A 32-bit value is kept sign-extended in its register (the canonical form
 * the psABI uses), narrower ones are kept extended by their signedness, and
 * addresses are position independent (auipc with %pcrel_hi and %pcrel_lo
 * for local definitions, a GOT load otherwise).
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
 * The integer and floating argument registers: a0 to a7 and fa0 to fa7.
 *
 * Values referenced: [RVPSABI] v1.0, "Register Convention" (a0-a7 are x10-x17, fa0-fa7 are
 * f10-f17).
 */
ZC_STUB_STATIC static const cg_reg rv_gp_argument_registers[8] = {
	RV_X10, RV_X11, RV_X12, RV_X13, RV_X14, RV_X15, RV_X16, RV_X17
};

/* The floating argument registers (see rv_gp_argument_registers). */
ZC_STUB_STATIC static const cg_reg rv_fp_argument_registers[8] = {
	RV_F10, RV_F11, RV_F12, RV_F13, RV_F14, RV_F15, RV_F16, RV_F17
};

/*
 * The caller-saved registers a call destroys (ra, t0 to t6, a0 to a7, ft0
 * to ft11, fa0 to fa7), CG_REG_NONE-terminated.  The tables marked
 * ZC_STUB_STATIC below hold only their terminator until instruction
 * selection fills them.
 */
ZC_STUB_STATIC static const cg_reg rv_call_clobbers[] = {
	CG_REG_NONE
};

/* The registers a call may write as results: a0, a1, fa0, fa1. */
ZC_STUB_STATIC static const cg_reg rv_call_results[] = {
	CG_REG_NONE
};

/* The implicit uses of a call: [a-registers used 0..8][fa-registers used 0..8], terminated; filled once. */
ZC_STUB_STATIC static cg_reg rv_call_uses[9][9][18];

/* The implicit uses of a return: [mask of a0, a1, fa0, fa1 (0..15)], terminated; filled once. */
ZC_STUB_STATIC static cg_reg rv_return_uses[16][5];

/* The integer registers allocation may use, in preference order. */
ZC_STUB_STATIC static const cg_reg rv_gpr_allocatable[] = {
	CG_REG_NONE
};

/* The two integer registers reserved for spill reloads (t5, t6). */
ZC_STUB_STATIC static const cg_reg rv_gpr_scratch[] = {
	CG_REG_NONE
};

/* The floating registers allocation may use, in preference order. */
ZC_STUB_STATIC static const cg_reg rv_fpr_allocatable[] = {
	CG_REG_NONE
};

/* The two floating registers reserved for spill reloads (ft10, ft11). */
ZC_STUB_STATIC static const cg_reg rv_fpr_scratch[] = {
	CG_REG_NONE
};

/* The register classes: integer registers and floating registers. */
static const struct cg_reg_class rv_classes[2] = {
	{ "gpr", 8, rv_gpr_allocatable, rv_gpr_scratch, 0 },
	{ "fpr", 8, rv_fpr_allocatable, rv_fpr_scratch, 0 }
};

/*
 * The code generator of riscv64.  The target field is set when the table
 * is completed.
 */
const struct cg_target_ops rv_cg_target_ops = {
	NULL,
	2,
	rv_classes,
	rv_lower_function,
	rv_operand_info,
	rv_successors,
	rv_spill_code,
	rv_finish_frame,
	rv_emit_body,
	rv_register_name
};

ZC_STUB_STATIC static void rv_count_uses(struct rv_isel *isel);
ZC_STUB_STATIC static void rv_map_registers(struct rv_isel *isel);
ZC_STUB_STATIC static void rv_lower_entry(struct rv_isel *isel);
ZC_STUB_STATIC static void rv_lower_block(struct rv_isel *isel, const struct ir_block *block);
ZC_STUB_STATIC static void rv_lower_inst(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
ZC_STUB_STATIC static cg_reg rv_value(struct rv_isel *isel, const struct ir_operand *operand, enum ir_type type);
ZC_STUB_STATIC static void rv_address(struct rv_isel *isel, const struct ir_operand *base, int64_t offset, cg_reg *base_reg, int64_t *disp, int32_t *slot);
ZC_STUB_STATIC static void rv_lower_global_address(struct rv_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
ZC_STUB_STATIC static int rv_symbol_is_local(const struct ir_module *module, uint32_t symbol);
ZC_STUB_STATIC static void rv_lower_binary(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_division(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_shift(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_icmp(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
ZC_STUB_STATIC static void rv_lower_int_conversion(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_canonicalize(struct rv_isel *isel, cg_reg reg, enum ir_type type);
ZC_STUB_STATIC static void rv_lower_load(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_store(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_memcpy(struct rv_isel *isel, const struct ir_operand *dst, const struct ir_operand *src, uint64_t size, unsigned align);
ZC_STUB_STATIC static void rv_lower_memset(struct rv_isel *isel, const struct ir_operand *dst, const struct ir_operand *byte, uint64_t size, unsigned align);
ZC_STUB_STATIC static void rv_lower_alloca(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_call(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_return(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_branch(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_switch(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_vastart(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_vaarg(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_load_pieces(struct rv_isel *isel, cg_reg dst, cg_reg base, int64_t disp, int32_t slot, unsigned size);
ZC_STUB_STATIC static void rv_store_pieces(struct rv_isel *isel, cg_reg base, int64_t disp, int32_t slot, cg_reg src, unsigned size);
ZC_STUB_STATIC static void rv_move_constant(struct rv_isel *isel, cg_reg dst, int64_t value);
ZC_STUB_STATIC static void rv_init_call_tables(void);
ZC_STUB_STATIC static void rv_lower_stacksave(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_stackrestore(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_tls_address(struct rv_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
ZC_STUB_STATIC static void rv_lower_atomic_load(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_atomic_store(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_atomic_rmw(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_cmpxchg(struct rv_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void rv_lower_fence(struct rv_isel *isel, const struct ir_inst *inst);

/*
 * Lowers one IR function into MIR with virtual registers: 0, or -1 after a diagnostic.
 */
int
rv_lower_function(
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
	return -1;
}

/*
 * Reports the uses, definitions, fixed registers, clobbers and terminator, call and copy flags of one MIR instruction.
 */
void
rv_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(info);

	ZC_STUB();
}

/*
 * Appends the blocks one terminator can reach.
 */
void
rv_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	ZC_UNUSED_PARAMETER(terminator);
	ZC_UNUSED_PARAMETER(succs);

	ZC_STUB();
}

/* Counts the uses of every IR register of the function. */
ZC_STUB_STATIC static void
rv_count_uses(
	struct rv_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Gives every IR register a virtual register of its class, or a slot for F80. */
ZC_STUB_STATIC static void
rv_map_registers(
	struct rv_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Lowers the entry: parameters from their ABI locations, the variadic save area. */
ZC_STUB_STATIC static void
rv_lower_entry(
	struct rv_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Lowers one IR block. */
ZC_STUB_STATIC static void
rv_lower_block(
	struct rv_isel *isel,
	const struct ir_block *block)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(block);

	ZC_STUB();
}

/* Lowers one IR instruction, fusing it with the next one when they combine. */
ZC_STUB_STATIC static void
rv_lower_inst(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(next);

	ZC_STUB();
}

/* Returns the MIR operand of an IR value: register or immediate. */
ZC_STUB_STATIC static cg_reg
rv_value(
	struct rv_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Returns the MIR memory operand of base plus offset. */
ZC_STUB_STATIC static void
rv_address(
	struct rv_isel *isel,
	const struct ir_operand *base,
	int64_t offset,
	cg_reg *base_reg,
	int64_t *disp,
	int32_t *slot)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(base_reg);
	ZC_UNUSED_PARAMETER(disp);
	ZC_UNUSED_PARAMETER(slot);

	ZC_STUB();
}

/* Lowers the address of a symbol: auipc and addi for local definitions, a GOT load otherwise. */
ZC_STUB_STATIC static void
rv_lower_global_address(
	struct rv_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(result);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
}

/* Tells whether a symbol is defined in this module and bound here. */
ZC_STUB_STATIC static int
rv_symbol_is_local(
	const struct ir_module *module,
	uint32_t symbol)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/* Lowers a two-address integer operation. */
ZC_STUB_STATIC static void
rv_lower_binary(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers division and remainder with the M extension, the 32-bit forms for I32. */
ZC_STUB_STATIC static void
rv_lower_division(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a shift, the 32-bit forms for I32. */
ZC_STUB_STATIC static void
rv_lower_shift(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an integer comparison, fused with its branch when it is next. */
ZC_STUB_STATIC static void
rv_lower_icmp(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(branch);

	ZC_STUB();
}

/* Lowers sign extension, zero extension and truncation. */
ZC_STUB_STATIC static void
rv_lower_int_conversion(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Puts a register back into the canonical extended form of its type. */
ZC_STUB_STATIC static void
rv_canonicalize(
	struct rv_isel *isel,
	cg_reg reg,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
}

/* Lowers a load of each size. */
ZC_STUB_STATIC static void
rv_lower_load(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a store of each size. */
ZC_STUB_STATIC static void
rv_lower_store(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a block copy inline or as a call to memcpy. */
ZC_STUB_STATIC static void
rv_lower_memcpy(
	struct rv_isel *isel,
	const struct ir_operand *dst,
	const struct ir_operand *src,
	uint64_t size,
	unsigned align)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(dst);
	ZC_UNUSED_PARAMETER(src);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
}

/* Lowers a block fill inline or as a call to memset. */
ZC_STUB_STATIC static void
rv_lower_memset(
	struct rv_isel *isel,
	const struct ir_operand *dst,
	const struct ir_operand *byte,
	uint64_t size,
	unsigned align)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(dst);
	ZC_UNUSED_PARAMETER(byte);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
}

/* Lowers a stack allocation. */
ZC_STUB_STATIC static void
rv_lower_alloca(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a call by the calling convention. */
ZC_STUB_STATIC static void
rv_lower_call(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a return by the calling convention. */
ZC_STUB_STATIC static void
rv_lower_return(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an unconditional or conditional branch. */
ZC_STUB_STATIC static void
rv_lower_branch(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a switch as a jump table or a compare chain. */
ZC_STUB_STATIC static void
rv_lower_switch(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers va_start over the general and V save areas. */
ZC_STUB_STATIC static void
rv_lower_vastart(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers va_arg from the save areas or the stack. */
ZC_STUB_STATIC static void
rv_lower_vaarg(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Loads a value of size bytes in pieces that do not read past it. */
ZC_STUB_STATIC static void
rv_load_pieces(
	struct rv_isel *isel,
	cg_reg dst,
	cg_reg base,
	int64_t disp,
	int32_t slot,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(dst);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(disp);
	ZC_UNUSED_PARAMETER(slot);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/* Stores a value of size bytes in pieces that do not write past it. */
ZC_STUB_STATIC static void
rv_store_pieces(
	struct rv_isel *isel,
	cg_reg base,
	int64_t disp,
	int32_t slot,
	cg_reg src,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(disp);
	ZC_UNUSED_PARAMETER(slot);
	ZC_UNUSED_PARAMETER(src);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/* Moves a constant into a register by its constant steps. */
ZC_STUB_STATIC static void
rv_move_constant(
	struct rv_isel *isel,
	cg_reg dst,
	int64_t value)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(dst);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}

/* Fills the implicit-use tables of calls and returns once. */
ZC_STUB_STATIC static void
rv_init_call_tables(void)
{
	ZC_STUB();
}

/* Lowers the save of the stack position (C99) */
ZC_STUB_STATIC static void
rv_lower_stacksave(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers the restore of a stack position (C99) */
ZC_STUB_STATIC static void
rv_lower_stackrestore(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers the address of a thread-local symbol by the TLS model (C11) */
ZC_STUB_STATIC static void
rv_lower_tls_address(
	struct rv_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(result);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
}

/* Lowers an atomic load (C11) */
ZC_STUB_STATIC static void
rv_lower_atomic_load(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an atomic store (C11) */
ZC_STUB_STATIC static void
rv_lower_atomic_store(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an atomic read-modify-write (C11) */
ZC_STUB_STATIC static void
rv_lower_atomic_rmw(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a compare-and-exchange (C11) */
ZC_STUB_STATIC static void
rv_lower_cmpxchg(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a fence (C11) */
ZC_STUB_STATIC static void
rv_lower_fence(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
