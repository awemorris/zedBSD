/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for arm64: IR into MIR over virtual registers, with
 * the values the calling convention fixes copied into their registers
 * around each instruction, narrow integers extended before the operations
 * that read their upper bits, and position-independent addresses (adrp and
 * add for local definitions, a GOT load otherwise).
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

/*
 * The general and V registers of the arguments: x0 to x7 and v0 to v7.
 *
 * Values referenced: [AAPCS64] 2026Q3, "General-purpose Registers" and "SIMD and Floating-Point
 * Registers" (the argument registers r0-r7 and v0-v7).
 */
ZC_STUB_STATIC static const cg_reg a64_gpr_argument_registers[8] = {
	A64_X0, A64_X1, A64_X2, A64_X3, A64_X4, A64_X5, A64_X6, A64_X7
};

/* The V registers of the floating arguments (see a64_gpr_argument_registers). */
ZC_STUB_STATIC static const cg_reg a64_fpr_argument_registers[8] = {
	A64_V0, A64_V1, A64_V2, A64_V3, A64_V4, A64_V5, A64_V6, A64_V7
};

/*
 * The registers every call destroys (caller-saved, x16, x17 and v16 to v31
 * included), CG_REG_NONE-terminated.  The tables marked ZC_STUB_STATIC
 * below hold only their terminator until instruction selection fills them.
 */
ZC_STUB_STATIC static const cg_reg a64_call_clobbers[] = {
	CG_REG_NONE
};

/* The registers a call may write as results: x0, x1, v0 to v3. */
ZC_STUB_STATIC static const cg_reg a64_call_results[] = {
	CG_REG_NONE
};

/*
 * The implicit uses of the call being lowered, built from the register
 * masks in the BL's operand (terminated).  Rewritten for each call.
 */
ZC_STUB_STATIC static cg_reg a64_call_uses_buffer[19];

/* The implicit uses of a return: [x count 0..2][v count 0..4], terminated; filled once. */
ZC_STUB_STATIC static cg_reg a64_return_uses[3][5][7];

/* The general registers allocation may use, in preference order. */
ZC_STUB_STATIC static const cg_reg a64_gpr_allocatable[] = {
	CG_REG_NONE
};

/* The two general registers reserved for spill reloads. */
ZC_STUB_STATIC static const cg_reg a64_gpr_scratch[] = {
	CG_REG_NONE
};

/* The V registers allocation may use, in preference order. */
ZC_STUB_STATIC static const cg_reg a64_fpr_allocatable[] = {
	CG_REG_NONE
};

/* The two V registers reserved for spill reloads. */
ZC_STUB_STATIC static const cg_reg a64_fpr_scratch[] = {
	CG_REG_NONE
};

/* The register classes: general registers and V registers. */
static const struct cg_reg_class a64_classes[2] = {
	{ "gpr", 8, a64_gpr_allocatable, a64_gpr_scratch, 0 },
	{ "fpr", 16, a64_fpr_allocatable, a64_fpr_scratch, 0 }
};

/* IR integer comparison condition -> arm64 condition code. */
ZC_STUB_STATIC static const unsigned char a64_icmp_condition[10] = {
	0
};

/*
 * The code generator of arm64.  The target field is set when the table is
 * completed.
 */
const struct cg_target_ops a64_cg_target_ops = {
	NULL,
	2,
	a64_classes,
	a64_lower_function,
	a64_operand_info,
	a64_successors,
	a64_spill_code,
	a64_finish_frame,
	a64_emit_body,
	a64_register_name
};

ZC_STUB_STATIC static void a64_count_uses(struct a64_isel *isel);
ZC_STUB_STATIC static void a64_map_registers(struct a64_isel *isel);
ZC_STUB_STATIC static void a64_lower_entry(struct a64_isel *isel);
ZC_STUB_STATIC static void a64_lower_block(struct a64_isel *isel, const struct ir_block *block);
ZC_STUB_STATIC static void a64_lower_inst(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
ZC_STUB_STATIC static cg_reg a64_value(struct a64_isel *isel, const struct ir_operand *operand, enum ir_type type);
ZC_STUB_STATIC static struct cg_operand a64_address(struct a64_isel *isel, const struct ir_operand *base, int64_t offset, unsigned access_size);
ZC_STUB_STATIC static void a64_lower_global_address(struct a64_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
ZC_STUB_STATIC static int a64_symbol_is_local(const struct ir_module *module, uint32_t symbol);
ZC_STUB_STATIC static void a64_lower_binary(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_division(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_shift(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_icmp(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
ZC_STUB_STATIC static void a64_extend_for_compare(struct a64_isel *isel, cg_reg *left, cg_reg *right, enum ir_type type, int is_signed);
ZC_STUB_STATIC static void a64_lower_int_conversion(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_load(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_store(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_memcpy(struct a64_isel *isel, const struct ir_operand *dst, const struct ir_operand *src, uint64_t size, unsigned align);
ZC_STUB_STATIC static void a64_lower_memset(struct a64_isel *isel, const struct ir_operand *dst, const struct ir_operand *byte, uint64_t size, unsigned align);
ZC_STUB_STATIC static void a64_lower_alloca(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_call(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_return(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_branch(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_switch(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_vastart(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_vaarg(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_load_pieces(struct a64_isel *isel, cg_reg dst, const struct cg_operand *address, unsigned size);
ZC_STUB_STATIC static void a64_store_pieces(struct a64_isel *isel, const struct cg_operand *address, cg_reg src, unsigned size);
ZC_STUB_STATIC static void a64_move_constant(struct a64_isel *isel, cg_reg dst, uint64_t value, unsigned size);
ZC_STUB_STATIC static void a64_estimate_size(struct a64_isel *isel);
ZC_STUB_STATIC static void a64_init_call_tables(void);
ZC_STUB_STATIC static void a64_lower_stacksave(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_stackrestore(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_tls_address(struct a64_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
ZC_STUB_STATIC static void a64_lower_atomic_load(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_atomic_store(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_atomic_rmw(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_cmpxchg(struct a64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void a64_lower_fence(struct a64_isel *isel, const struct ir_inst *inst);

/*
 * Lowers one IR function into MIR with virtual registers: 0, or -1 after a diagnostic.
 */
int
a64_lower_function(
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
a64_operand_info(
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
a64_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	ZC_UNUSED_PARAMETER(terminator);
	ZC_UNUSED_PARAMETER(succs);

	ZC_STUB();
}

/* Counts the uses of every IR register of the function. */
ZC_STUB_STATIC static void
a64_count_uses(
	struct a64_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Gives every IR register a virtual register of its class, or a slot for F80. */
ZC_STUB_STATIC static void
a64_map_registers(
	struct a64_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Lowers the entry: parameters from their ABI locations, the variadic save areas. */
ZC_STUB_STATIC static void
a64_lower_entry(
	struct a64_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Lowers one IR block. */
ZC_STUB_STATIC static void
a64_lower_block(
	struct a64_isel *isel,
	const struct ir_block *block)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(block);

	ZC_STUB();
}

/* Lowers one IR instruction, fusing it with the next one when they combine. */
ZC_STUB_STATIC static void
a64_lower_inst(
	struct a64_isel *isel,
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
a64_value(
	struct a64_isel *isel,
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
ZC_STUB_STATIC static struct cg_operand
a64_address(
	struct a64_isel *isel,
	const struct ir_operand *base,
	int64_t offset,
	unsigned access_size)
{
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(access_size);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/* Lowers the address of a symbol: adrp and add for local definitions, a GOT load otherwise. */
ZC_STUB_STATIC static void
a64_lower_global_address(
	struct a64_isel *isel,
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
a64_symbol_is_local(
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
a64_lower_binary(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers division and remainder with sdiv, udiv and msub. */
ZC_STUB_STATIC static void
a64_lower_division(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a shift, extending a narrow operand first. */
ZC_STUB_STATIC static void
a64_lower_shift(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an integer comparison, fused with its branch when it is next. */
ZC_STUB_STATIC static void
a64_lower_icmp(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(branch);

	ZC_STUB();
}

/* Extends narrow comparison operands to 32 bits by their signedness. */
ZC_STUB_STATIC static void
a64_extend_for_compare(
	struct a64_isel *isel,
	cg_reg *left,
	cg_reg *right,
	enum ir_type type,
	int is_signed)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(is_signed);

	ZC_STUB();
}

/* Lowers sign extension, zero extension and truncation. */
ZC_STUB_STATIC static void
a64_lower_int_conversion(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a load of each size. */
ZC_STUB_STATIC static void
a64_lower_load(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a store of each size. */
ZC_STUB_STATIC static void
a64_lower_store(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a block copy inline or as a call to memcpy. */
ZC_STUB_STATIC static void
a64_lower_memcpy(
	struct a64_isel *isel,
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
a64_lower_memset(
	struct a64_isel *isel,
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
a64_lower_alloca(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a call by the calling convention. */
ZC_STUB_STATIC static void
a64_lower_call(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a return by the calling convention. */
ZC_STUB_STATIC static void
a64_lower_return(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an unconditional or conditional branch. */
ZC_STUB_STATIC static void
a64_lower_branch(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a switch as a jump table or a compare chain. */
ZC_STUB_STATIC static void
a64_lower_switch(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers va_start over the general and V save areas. */
ZC_STUB_STATIC static void
a64_lower_vastart(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers va_arg from the save areas or the stack. */
ZC_STUB_STATIC static void
a64_lower_vaarg(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Loads a value of size bytes in pieces that do not read past it. */
ZC_STUB_STATIC static void
a64_load_pieces(
	struct a64_isel *isel,
	cg_reg dst,
	const struct cg_operand *address,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(dst);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/* Stores a value of size bytes in pieces that do not write past it. */
ZC_STUB_STATIC static void
a64_store_pieces(
	struct a64_isel *isel,
	const struct cg_operand *address,
	cg_reg src,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(src);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/* Moves a constant into a register with movz, movn and movk, or a logical immediate. */
ZC_STUB_STATIC static void
a64_move_constant(
	struct a64_isel *isel,
	cg_reg dst,
	uint64_t value,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(dst);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/* Estimates the function's code size to decide whether branches may be far. */
ZC_STUB_STATIC static void
a64_estimate_size(
	struct a64_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Fills the implicit-use tables of calls and returns once. */
ZC_STUB_STATIC static void
a64_init_call_tables(void)
{
	ZC_STUB();
}

/* Lowers the save of the stack position (C99) */
ZC_STUB_STATIC static void
a64_lower_stacksave(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers the restore of a stack position (C99) */
ZC_STUB_STATIC static void
a64_lower_stackrestore(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers the address of a thread-local symbol by the TLS model (C11) */
ZC_STUB_STATIC static void
a64_lower_tls_address(
	struct a64_isel *isel,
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
a64_lower_atomic_load(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an atomic store (C11) */
ZC_STUB_STATIC static void
a64_lower_atomic_store(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an atomic read-modify-write (C11) */
ZC_STUB_STATIC static void
a64_lower_atomic_rmw(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a compare-and-exchange (C11) */
ZC_STUB_STATIC static void
a64_lower_cmpxchg(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a fence (C11) */
ZC_STUB_STATIC static void
a64_lower_fence(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
