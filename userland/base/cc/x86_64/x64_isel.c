/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for x86_64: IR into MIR over virtual registers.
 *
 * Values that the calling convention or an instruction fixes in a register
 * (arguments, results, the dividend of div, shift counts) are copied into
 * that physical register right around the instruction; two-address
 * instructions tie their destination to their first source.  A comparison
 * followed by the branch on it becomes one cmp and jcc.  Addresses of
 * external data go through the GOT and calls to external functions
 * through the PLT.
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
 * The general registers of the integer arguments, in order: rdi, rsi, rdx,
 * rcx, r8, r9.
 *
 * Values referenced: [X64] 1.0, 3.2.3 "Parameter Passing" (the INTEGER register sequence).
 */
ZC_STUB_STATIC static const cg_reg x64_gp_argument_registers[6] = {
	X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9
};

/*
 * The XMM registers of the floating arguments: xmm0 to xmm7.
 *
 * Values referenced: [X64] 1.0, 3.2.3 "Parameter Passing" (the SSE register sequence).
 */
ZC_STUB_STATIC static const cg_reg x64_sse_argument_registers[8] = {
	X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3, X64_XMM4, X64_XMM5, X64_XMM6, X64_XMM7
};

/*
 * The registers every call destroys (caller-saved), CG_REG_NONE-terminated.
 * The tables below marked ZC_STUB_STATIC hold only their terminator until
 * instruction selection fills them.
 */
ZC_STUB_STATIC static const cg_reg x64_call_clobbers[] = {
	CG_REG_NONE
};

/* The registers a call may write as results: rax, rdx, xmm0, xmm1. */
ZC_STUB_STATIC static const cg_reg x64_call_results[] = {
	CG_REG_NONE
};

/*
 * The implicit uses of a call, by general argument count (0..6), SSE
 * argument count (0..8) and whether %al is passed (0..1), each
 * CG_REG_NONE-terminated.  Filled once by x64_init_call_tables; zero until
 * then.
 */
ZC_STUB_STATIC static cg_reg x64_call_uses[7][9][2][16];

/*
 * The implicit uses of a return, by the mask of rax, rdx, xmm0 and xmm1
 * (0..15), each terminated.  Filled once by x64_init_call_tables.
 */
ZC_STUB_STATIC static cg_reg x64_return_uses[16][5];

/* The general registers allocation may use, in preference order. */
ZC_STUB_STATIC static const cg_reg x64_gpr_allocatable[] = {
	CG_REG_NONE
};

/* The two general registers reserved for spill reloads. */
ZC_STUB_STATIC static const cg_reg x64_gpr_scratch[] = {
	CG_REG_NONE
};

/* The XMM registers allocation may use, in preference order. */
ZC_STUB_STATIC static const cg_reg x64_xmm_allocatable[] = {
	CG_REG_NONE
};

/* The two XMM registers reserved for spill reloads. */
ZC_STUB_STATIC static const cg_reg x64_xmm_scratch[] = {
	CG_REG_NONE
};

/* The register classes: general registers and XMM registers. */
static const struct cg_reg_class x64_classes[2] = {
	{ "gpr", 8, x64_gpr_allocatable, x64_gpr_scratch, 0 },
	{ "xmm", 16, x64_xmm_allocatable, x64_xmm_scratch, 0 }
};

/* IR integer comparison condition -> x86 condition code (signed and unsigned). */
ZC_STUB_STATIC static const unsigned char x64_icmp_condition[10] = {
	0
};

/*
 * The code generator of x86_64.  The target field is set when the table is
 * completed.
 */
const struct cg_target_ops x64_cg_target_ops = {
	NULL,
	2,
	x64_classes,
	x64_lower_function,
	x64_operand_info,
	x64_successors,
	x64_spill_code,
	x64_finish_frame,
	x64_emit_body,
	x64_register_name
};

ZC_STUB_STATIC static void x64_count_uses(struct x64_isel *isel);
ZC_STUB_STATIC static void x64_map_registers(struct x64_isel *isel);
ZC_STUB_STATIC static void x64_lower_entry(struct x64_isel *isel);
ZC_STUB_STATIC static void x64_lower_block(struct x64_isel *isel, const struct ir_block *block);
ZC_STUB_STATIC static void x64_lower_inst(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
ZC_STUB_STATIC static struct cg_operand x64_value(struct x64_isel *isel, const struct ir_operand *operand, enum ir_type type);
ZC_STUB_STATIC static struct cg_operand x64_address(struct x64_isel *isel, const struct ir_operand *base, int64_t offset, unsigned size);
ZC_STUB_STATIC static void x64_lower_global_address(struct x64_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
ZC_STUB_STATIC static int x64_symbol_is_local(const struct ir_module *module, uint32_t symbol);
ZC_STUB_STATIC static void x64_lower_binary(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_division(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_shift(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_icmp(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
ZC_STUB_STATIC static void x64_lower_int_conversion(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_load(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_store(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_memcpy(struct x64_isel *isel, const struct ir_operand *dst, const struct ir_operand *src, uint64_t size, unsigned align);
ZC_STUB_STATIC static void x64_lower_memset(struct x64_isel *isel, const struct ir_operand *dst, const struct ir_operand *byte, uint64_t size, unsigned align);
ZC_STUB_STATIC static void x64_lower_alloca(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_call(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_return(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_branch(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_switch(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_vastart(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_vaarg(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_load_pieces(struct x64_isel *isel, cg_reg dst, const struct cg_operand *address, unsigned size);
ZC_STUB_STATIC static void x64_store_pieces(struct x64_isel *isel, const struct cg_operand *address, cg_reg src, unsigned size);
ZC_STUB_STATIC static void x64_move_constant(struct x64_isel *isel, cg_reg dst, uint64_t value, unsigned size);
ZC_STUB_STATIC static void x64_init_call_tables(void);
ZC_STUB_STATIC static void x64_lower_stacksave(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_stackrestore(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_tls_address(struct x64_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
ZC_STUB_STATIC static void x64_lower_atomic_load(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_atomic_store(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_atomic_rmw(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_cmpxchg(struct x64_isel *isel, const struct ir_inst *inst);
ZC_STUB_STATIC static void x64_lower_fence(struct x64_isel *isel, const struct ir_inst *inst);

/*
 * Lowers one IR function into MIR with virtual registers: the calling convention, then each instruction: 0, or -1 after a diagnostic.
 */
int
x64_lower_function(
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
 * Reports the uses, definitions, ties, fixed registers, clobbers and terminator, call and copy flags of one MIR instruction.
 */
void
x64_operand_info(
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
x64_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	ZC_UNUSED_PARAMETER(terminator);
	ZC_UNUSED_PARAMETER(succs);

	ZC_STUB();
}

/* Counts the uses of every IR register of the function. */
ZC_STUB_STATIC static void
x64_count_uses(
	struct x64_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Gives every IR register a virtual register of its class, or a slot for F80. */
ZC_STUB_STATIC static void
x64_map_registers(
	struct x64_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Lowers the entry: parameters from their ABI locations, the variadic save area. */
ZC_STUB_STATIC static void
x64_lower_entry(
	struct x64_isel *isel)
{
	ZC_UNUSED_PARAMETER(isel);

	ZC_STUB();
}

/* Lowers one IR block. */
ZC_STUB_STATIC static void
x64_lower_block(
	struct x64_isel *isel,
	const struct ir_block *block)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(block);

	ZC_STUB();
}

/* Lowers one IR instruction, fusing it with the next one when they combine. */
ZC_STUB_STATIC static void
x64_lower_inst(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(next);

	ZC_STUB();
}

/* Returns the MIR operand of an IR value: register or immediate. */
ZC_STUB_STATIC static struct cg_operand
x64_value(
	struct x64_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(type);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/* Returns the MIR memory operand of base plus offset. */
ZC_STUB_STATIC static struct cg_operand
x64_address(
	struct x64_isel *isel,
	const struct ir_operand *base,
	int64_t offset,
	unsigned size)
{
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(size);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/* Lowers the address of a symbol: lea for local definitions, a GOT load otherwise. */
ZC_STUB_STATIC static void
x64_lower_global_address(
	struct x64_isel *isel,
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
x64_symbol_is_local(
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
x64_lower_binary(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers division and remainder through rax and rdx. */
ZC_STUB_STATIC static void
x64_lower_division(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a shift with its count in cl or an immediate. */
ZC_STUB_STATIC static void
x64_lower_shift(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an integer comparison, fused with its branch when it is next. */
ZC_STUB_STATIC static void
x64_lower_icmp(
	struct x64_isel *isel,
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
x64_lower_int_conversion(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a load of each size. */
ZC_STUB_STATIC static void
x64_lower_load(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a store of each size. */
ZC_STUB_STATIC static void
x64_lower_store(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a block copy inline or as a call to memcpy. */
ZC_STUB_STATIC static void
x64_lower_memcpy(
	struct x64_isel *isel,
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
x64_lower_memset(
	struct x64_isel *isel,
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
x64_lower_alloca(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a call by the calling convention. */
ZC_STUB_STATIC static void
x64_lower_call(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a return by the calling convention. */
ZC_STUB_STATIC static void
x64_lower_return(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an unconditional or conditional branch. */
ZC_STUB_STATIC static void
x64_lower_branch(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a switch as a jump table or a compare chain. */
ZC_STUB_STATIC static void
x64_lower_switch(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers va_start over the register save area. */
ZC_STUB_STATIC static void
x64_lower_vastart(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers va_arg from the register save area or the overflow area. */
ZC_STUB_STATIC static void
x64_lower_vaarg(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Loads a value of size bytes in pieces that do not read past it. */
ZC_STUB_STATIC static void
x64_load_pieces(
	struct x64_isel *isel,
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
x64_store_pieces(
	struct x64_isel *isel,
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

/* Moves a constant into a register with the shortest form. */
ZC_STUB_STATIC static void
x64_move_constant(
	struct x64_isel *isel,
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

/* Fills the implicit-use tables of calls and returns once. */
ZC_STUB_STATIC static void
x64_init_call_tables(void)
{
	ZC_STUB();
}

/* Lowers the save of the stack position (C99) */
ZC_STUB_STATIC static void
x64_lower_stacksave(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers the restore of a stack position (C99) */
ZC_STUB_STATIC static void
x64_lower_stackrestore(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers the address of a thread-local symbol by the TLS model (C11) */
ZC_STUB_STATIC static void
x64_lower_tls_address(
	struct x64_isel *isel,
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
x64_lower_atomic_load(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an atomic store (C11) */
ZC_STUB_STATIC static void
x64_lower_atomic_store(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers an atomic read-modify-write (C11) */
ZC_STUB_STATIC static void
x64_lower_atomic_rmw(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a compare-and-exchange (C11) */
ZC_STUB_STATIC static void
x64_lower_cmpxchg(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}

/* Lowers a fence (C11) */
ZC_STUB_STATIC static void
x64_lower_fence(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(isel);
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
}
