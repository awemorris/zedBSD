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
 *
 * The compiler writes no compressed instruction, so every instruction is
 * four bytes and the distance of a branch is known before the text is
 * written.  The assembler does not relax, which is why the lengthening of
 * branches is decided here.
 *
 * The immediates of the atomic and fence instructions follow the layout
 * named by the RV_ATOMIC_* and RV_FENCE_* macros of rv.h.
 *
 * Labels written inside a function, besides the block labels:
 *   .L<f>.p<n>  the auipc of a pc-relative pair (the %pcrel_lo anchor)
 *   .L<f>.j<n>  the jump table number n
 *   .L<f>.c<n>  the start and the end of a compare-and-swap loop
 * where <f> is the index of the function's symbol and <n> counts the
 * labels of kinds p and c together, in the order they are written.
 */

#include <string.h>
#include <stdint.h>
#include <stdlib.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

/* The reach of a conditional branch in bytes, in each direction: its immediate has 12 bits that count two-byte units. */
#define RV_BRANCH_REACH		4096

/* The reach of an unconditional jump in bytes, in each direction: its immediate has 20 bits that count two-byte units. */
#define RV_JUMP_REACH		1048576

/* The distance kept free at the end of both reaches, so that a small error in the count of bytes cannot break a branch. */
#define RV_REACH_MARGIN		16

/* Bytes of one machine instruction. */
#define RV_WORD			4U

/* Bytes of the table jump: auipc, addi, slli, add, lw, add and jr. */
#define RV_JUMP_TABLE_BYTES	28U

/* ABI names of x0 to x31, by hardware register number. */
static const char *const rv_xreg_names[32] = {
	"zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
	"s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
	"a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
	"s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"
};

/* ABI names of f0 to f31, by hardware register number. */
static const char *const rv_freg_names[32] = {
	"ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7",
	"fs0", "fs1", "fa0", "fa1", "fa2", "fa3", "fa4", "fa5",
	"fa6", "fa7", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7",
	"fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11"
};

/*
 * Mnemonics by MIR opcode, for the opcodes that are one instruction whose operands are written as they stand.
 *
 * An opcode with a form of its own (a constant, an address, a branch, a call, a table jump, the atomics and the thread-local sequences) has no entry.  The entries follow the order of enum rv_op.
 */
static const char *const rv_mnemonics[RV_OP_LIMIT] = {
	NULL,
	"mv", NULL, "lui", NULL,
	"add", "addw", "sub", "subw", "and", "or", "xor",
	"sll", "sllw", "srl", "srlw", "sra", "sraw", "slt", "sltu",
	"addi", "addiw", "andi", "ori", "xori", "slti", "sltiu",
	"slli", "slliw", "srli", "srliw", "srai", "sraiw",
	"mul", "mulw", "div", "divu", "divw", "divuw", "rem", "remu", "remw", "remuw",
	"lb", "lh", "lw", "ld", "lbu", "lhu", "lwu",
	"sb", "sh", "sw", "sd",
	NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL,
	"flw", "fld", "fsw", "fsd",
	"fsgnj.s", "fsgnj.d", "fsgnjn.s", "fsgnjn.d",
	"fadd.s", "fadd.d", "fsub.s", "fsub.d", "fmul.s", "fmul.d", "fdiv.s", "fdiv.d",
	"feq.s", "feq.d", "flt.s", "flt.d", "fle.s", "fle.d",
	"fcvt.s.d", "fcvt.d.s",
	"fcvt.w.s", "fcvt.wu.s", "fcvt.l.s", "fcvt.lu.s",
	"fcvt.w.d", "fcvt.wu.d", "fcvt.l.d", "fcvt.lu.d",
	"fcvt.s.w", "fcvt.s.wu", "fcvt.s.l", "fcvt.s.lu",
	"fcvt.d.w", "fcvt.d.wu", "fcvt.d.l", "fcvt.d.lu",
	"fmv.x.w", "fmv.x.d", "fmv.w.x", "fmv.d.x",
	NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL,
	NULL,
	NULL,
	"mulhu", "mulh"
};

/* Branch mnemonics by enum rv_cond.  The two values the hardware has no branch for are empty. */
static const char *const rv_branch_names[8] = {
	"beq", "bne", NULL, NULL, "blt", "bge", "bltu", "bgeu"
};

/* The inverse of each branch condition, for lengthened branches.  The two unused values stay 0. */
static const unsigned char rv_branch_inverse[8] = {
	RV_CC_NE, RV_CC_EQ, 0, 0, RV_CC_GE, RV_CC_LT, RV_CC_GEU, RV_CC_LTU
};

/*
 * What a sub-word atomic pseudo-instruction asks for once its operands have been checked.
 *
 * compare is 1 for the compare and exchange form (three operands) and 0 for the read-modify-write form (four); size is 1 for a byte and 2 for a halfword; kind is RV_AMO_ADD or RV_AMO_SWAP; ordering holds the RV_ATOMIC_AQ and RV_ATOMIC_RL bits.
 */
struct rv_subword_form {
	int compare;
	unsigned size;
	unsigned kind;
	unsigned ordering;
};

static void rv_emit_inst(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, int long_branch, struct zc_buf *out, unsigned *label_count);
static void rv_emit_asm(const struct cg_asm *inline_asm, int protect_rvc, struct zc_buf *out);
static unsigned rv_asm_length(const struct cg_asm *inline_asm);
static void rv_emit_memory(const struct cg_operand *operand, struct zc_buf *out);
static void rv_emit_symbol(const struct ir_module *module, uint32_t symbol, int64_t addend, struct zc_buf *out);
static void rv_emit_pcrel_pair(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out, unsigned *label_count);
static void rv_emit_li(cg_reg reg, int64_t value, struct zc_buf *out);
static void rv_emit_jump_table(const struct cg_func *func, const struct ir_module *module, const struct cg_block *block, size_t first, struct zc_buf *out, unsigned *label_count);
static void rv_layout_branches(const struct cg_func *func, unsigned char *long_branch);
static uint32_t rv_function_symbol(const struct cg_func *func, const struct ir_module *module);
static void rv_emit_register(cg_reg reg, struct zc_buf *out);
static void rv_emit_start(const char *mnemonic, struct zc_buf *out);
static void rv_emit_block_name(const struct cg_func *func, const struct ir_module *module, uint32_t block, struct zc_buf *out);
static void rv_emit_local_name(const struct cg_func *func, const struct ir_module *module, char kind, unsigned number, struct zc_buf *out);
static void rv_emit_operand(const struct cg_func *func, const struct ir_module *module, const struct cg_operand *operand, struct zc_buf *out);
static void rv_emit_operand_list(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, unsigned first, unsigned count, struct zc_buf *out);
static void rv_emit_branch(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, int long_branch, struct zc_buf *out);
static void rv_emit_atomic(const struct cg_inst *inst, struct zc_buf *out);
static void rv_emit_fence(const struct cg_inst *inst, struct zc_buf *out);
static void rv_emit_compare_swap(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out, unsigned *label_count);
static void rv_emit_subword_atomic(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out, unsigned *label_count);
static void rv_check_subword(const struct cg_inst *inst, struct rv_subword_form *form);
static unsigned rv_subword_length(const struct cg_inst *inst);
static void rv_emit_three_registers(const char *mnemonic, cg_reg first, cg_reg second, cg_reg third, struct zc_buf *out);
static void rv_emit_register_immediate(const char *mnemonic, cg_reg first, cg_reg second, int64_t immediate, struct zc_buf *out);
static void rv_emit_thread_local(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out, unsigned *label_count);
static void rv_emit_ordering(int64_t immediate, struct zc_buf *out);
static const char *rv_atomic_width(int64_t immediate);
static unsigned rv_li_length(int64_t value);
static const struct cg_operand *rv_operand_checked(const struct cg_inst *inst, unsigned position, enum cg_operand_kind kind);
static uint32_t rv_target_block(const struct cg_func *func, const struct cg_inst *inst);
static int rv_is_store(uint32_t opcode);
static unsigned rv_layout_length(const struct cg_inst *inst, unsigned char long_branch);

/*
 * Writes one function's body as riscv64 assembly: block labels, instructions, lengthened branches and jump tables.
 *
 * A jump to the next block is left out of the text, but the count of the branch distances keeps its four bytes, so a branch the count finds near is near in the text too.
 */
void
rv_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_inst *entry;
	unsigned char *long_branch;
	size_t total;
	size_t global_index;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned label_count;

	/* Counts the instructions of the function, one flag of lengthening for each. */
	block_count = cg_block_count(func);
	total = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = cg_block_at(func, block_number);
		total += cg_inst_count(block);
	}

	/* Decides which conditional branches must be lengthened. */
	long_branch = zc_xcalloc(total + 1, 1);
	rv_layout_branches(func, long_branch);

	/* Writes each block in order. */
	label_count = 0;
	global_index = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = cg_block_at(func, block_number);

		/* Every block has a label, the first one included. */
		rv_emit_block_name(func, module, block_number, out);
		zc_buf_puts(out, ":\n");

		/* Writes the block's instructions. */
		inst_count = cg_inst_count(block);
		inst_number = 0;
		while (inst_number < inst_count) {
			inst = cg_inst_at(block, inst_number);

			/* A table jump writes its table and takes the entries that follow it with it. */
			if (inst->opcode == RV_JMP_TABLE) {
				rv_emit_jump_table(func, module, block, inst_number, out, &label_count);
				inst_number++;
				global_index++;

				/* The table's entries, which the jump has written, are skipped. */
				while (inst_number < inst_count) {
					entry = cg_inst_at(block, inst_number);
					if (entry->opcode != RV_JT_TARGET)
						break;

					inst_number++;
					global_index++;
				}

				continue;
			}

			/* A jump that ends the block, to the block that follows, falls through; the layout counted it, so every branch distance is still within what it found. */
			if (inst->opcode == RV_J && inst_number + 1 == inst_count && inst->op[0].kind == CG_OPD_BLOCK && inst->op[0].u.block == block_number + 1) {
				inst_number++;
				global_index++;
				continue;
			}

			rv_emit_inst(func, module, inst, long_branch[global_index], out, &label_count);
			inst_number++;
			global_index++;
		}
	}

	free(long_branch);
}

/*
 * Returns the ABI name of a register.
 *
 * The name does not depend on the size an operand is accessed with.
 */
const char *
rv_register_name(
	cg_reg reg,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(size);

	/* An integer register. */
	if (reg >= RV_X0 && reg <= RV_X31)
		return rv_xreg_names[reg - RV_X0];

	/* A floating-point register. */
	if (reg >= RV_F0 && reg <= RV_F31)
		return rv_freg_names[reg - RV_F0];

	/* No other register has a name. */
	zc_internal_error(__FILE__, __LINE__, "register name for an unknown register");
	return NULL;
}

/*
 * Returns the branch condition that holds exactly when cond does not.
 */
unsigned
rv_inverse_condition(
	unsigned cond)
{
	/* Only the conditions the hardware has a branch for have an inverse. */
	if (cond >= ZC_COUNTOF(rv_branch_names) || rv_branch_names[cond] == NULL)
		zc_internal_error(__FILE__, __LINE__, "inverse of a condition without a branch");

	/* Succeeded: the condition that branches when cond does not. */
	return rv_branch_inverse[cond];
}

/*
 * Returns the bytes the instruction expands to (4 for each machine instruction).
 *
 * A conditional branch counts as one instruction: the lengthening of a branch is decided for a whole function and is not a property of the instruction.
 */
unsigned
rv_inst_length(
	const struct cg_inst *inst)
{
	/* Picks the length by the opcode. */
	switch (inst->opcode) {
	case RV_LI:
		return rv_li_length(inst->op[1].u.imm);

	case RV_LA:
	case RV_CALL:
		return 2U * RV_WORD;

	case RV_JMP_TABLE:
		return RV_JUMP_TABLE_BYTES;

	case RV_CAS:
	case RV_TLS_GD:
		return 4U * RV_WORD;

	case RV_TLS_LE:
	case RV_TLS_IE:
		return 3U * RV_WORD;

	case RV_ATOMIC_SUBWORD:
		return rv_subword_length(inst);

	case RV_ASM:
		return rv_asm_length(inst->inline_asm);

	default:
		break;
	}

	/* Every other opcode of the target is one instruction. */
	if (inst->opcode < RV_MV || inst->opcode >= RV_OP_LIMIT)
		zc_internal_error(__FILE__, __LINE__, "length of an unknown opcode");

	return RV_WORD;
}

/* Returns the bytes of the instructions that build a constant. */
static unsigned
rv_li_length(
	int64_t value)
{
	struct rv_const_step steps[8];
	unsigned count;

	/* Each step is one instruction. */
	count = rv_constant_steps(value, steps);
	return count * RV_WORD;
}

/* Returns the bytes an instruction takes in the text, which a lengthened branch doubles. */
static unsigned
rv_layout_length(
	const struct cg_inst *inst,
	unsigned char long_branch)
{
	unsigned length;

	/* The instruction's own length. */
	length = rv_inst_length(inst);

	/* A lengthened branch is the inverted branch and the jump. */
	if (inst->opcode == RV_BCC && long_branch)
		length += RV_WORD;

	return length;
}

/* Returns the module symbol index of the function being written. */
static uint32_t
rv_function_symbol(
	const struct cg_func *func,
	const struct ir_module *module)
{
	uint32_t symbol;

	/* The function's own symbol numbers its labels. */
	symbol = ir_symbol_find(module, func->name);
	if (symbol == IR_NONE)
		zc_internal_error(__FILE__, __LINE__, "function without a symbol");

	/* Succeeded: the symbol's index. */
	return symbol;
}

/* Writes the ABI name of a physical register. */
static void
rv_emit_register(
	cg_reg reg,
	struct zc_buf *out)
{
	const char *name;

	/* Names the register. */
	name = rv_register_name(reg, 8);
	zc_buf_puts(out, name);
}

/* Writes the start of an instruction line: a tab, the mnemonic and a tab. */
static void
rv_emit_start(
	const char *mnemonic,
	struct zc_buf *out)
{
	/* The first tab separates the mnemonic from the label column and the second from its operands. */
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, mnemonic);
	zc_buf_putc(out, '\t');
}

/* Writes the name of a block's label. */
static void
rv_emit_block_name(
	const struct cg_func *func,
	const struct ir_module *module,
	uint32_t block,
	struct zc_buf *out)
{
	uint32_t symbol;

	/* The label is the shared form, so that every target names blocks alike. */
	symbol = rv_function_symbol(func, module);
	cg_emit_block_label(module, symbol, block, out);
}

/* Writes the name of a label made inside the function. */
static void
rv_emit_local_name(
	const struct cg_func *func,
	const struct ir_module *module,
	char kind,
	unsigned number,
	struct zc_buf *out)
{
	uint32_t symbol;

	/* The shared form, which no block label can equal. */
	symbol = rv_function_symbol(func, module);
	cg_emit_local_label(module, symbol, kind, number, out);
}

/* Writes a memory operand: offset(base).  A slot or a symbol must have been resolved. */
static void
rv_emit_memory(
	const struct cg_operand *operand,
	struct zc_buf *out)
{
	const struct cg_mem *mem;

	mem = &operand->u.mem;

	/* A form the instruction set has no address for cannot be written. */
	if (mem->slot >= 0 || mem->symbol != 0 || mem->index != CG_REG_NONE)
		zc_internal_error(__FILE__, __LINE__, "memory operand that is not resolved");

	/* The offset, which is written even when it is zero, and the base register. */
	zc_buf_printf(out, "%ld(", (long)mem->disp);
	rv_emit_register(mem->base, out);
	zc_buf_putc(out, ')');
}

/* Writes a symbol and its addend: "name", "name+8" or "name-8". */
static void
rv_emit_symbol(
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend,
	struct zc_buf *out)
{
	/* The name first. */
	cg_emit_symbol_name(module, symbol, out);

	/* A positive addend is written with a plus; a negative one carries its own minus. */
	if (addend > 0)
		zc_buf_printf(out, "+%ld", (long)addend);
	else if (addend < 0)
		zc_buf_printf(out, "%ld", (long)addend);
}

/* Writes one operand: a register, a decimal immediate, an offset(base) form or a block label. */
static void
rv_emit_operand(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_operand *operand,
	struct zc_buf *out)
{
	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		rv_emit_register(operand->u.reg, out);
		break;

	case CG_OPD_IMM:
		zc_buf_printf(out, "%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		rv_emit_memory(operand, out);
		break;

	case CG_OPD_BLOCK:
		rv_emit_block_name(func, module, operand->u.block, out);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that cannot be written");
		break;
	}
}

/* Writes count operands from first, separated by a comma and a space. */
static void
rv_emit_operand_list(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	unsigned first,
	unsigned count,
	struct zc_buf *out)
{
	unsigned position;

	/* The instruction must hold the operands asked for. */
	if (first + count > inst->operand_count)
		zc_internal_error(__FILE__, __LINE__, "instruction with too few operands");

	/* Writes them in order. */
	for (position = first;
	     position < first + count;
	     position++) {
		if (position != first)
			zc_buf_puts(out, ", ");

		rv_emit_operand(func, module, &inst->op[position], out);
	}
}

/* Returns an operand of the expected kind, or stops on an instruction that does not hold it. */
static const struct cg_operand *
rv_operand_checked(
	const struct cg_inst *inst,
	unsigned position,
	enum cg_operand_kind kind)
{
	/* The instruction must hold the operand. */
	if (position >= inst->operand_count)
		zc_internal_error(__FILE__, __LINE__, "instruction with too few operands");

	/* The operand must be of the kind the form needs. */
	if (inst->op[position].kind != kind)
		zc_internal_error(__FILE__, __LINE__, "operand of the wrong kind");

	return &inst->op[position];
}

/* Returns the block a branch or a jump goes to, stopping on an index outside the function. */
static uint32_t
rv_target_block(
	const struct cg_func *func,
	const struct cg_inst *inst)
{
	const struct cg_operand *operand;
	uint32_t target;

	/* The target is the last operand of a branch (the fourth) and the only one of a jump. */
	if (inst->opcode == RV_BCC)
		operand = rv_operand_checked(inst, 3, CG_OPD_BLOCK);
	else
		operand = rv_operand_checked(inst, 0, CG_OPD_BLOCK);

	/* A block of the function. */
	target = operand->u.block;
	if (target >= cg_block_count(func))
		zc_internal_error(__FILE__, __LINE__, "branch to a block that does not exist");

	return target;
}

/* Tells whether the opcode stores a register, whose operands are the memory first and the register second. */
static int
rv_is_store(
	uint32_t opcode)
{
	/* The integer stores. */
	if (opcode >= RV_SB && opcode <= RV_SD)
		return 1;

	/* The floating stores. */
	if (opcode == RV_FSW || opcode == RV_FSD)
		return 1;

	return 0;
}

/* Writes a conditional branch: one instruction, or an inverted branch over a jump. */
static void
rv_emit_branch(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	int long_branch,
	struct zc_buf *out)
{
	const struct cg_operand *condition;
	unsigned cond;
	unsigned inverse;

	/* The condition is one of the six the hardware has. */
	condition = rv_operand_checked(inst, 0, CG_OPD_IMM);
	if (condition->u.imm < 0 || condition->u.imm > 7)
		zc_internal_error(__FILE__, __LINE__, "branch condition out of range");

	cond = (unsigned)condition->u.imm;
	if (rv_branch_names[cond] == NULL)
		zc_internal_error(__FILE__, __LINE__, "branch condition without an instruction");

	/* The two registers compared and the target must be there. */
	rv_operand_checked(inst, 1, CG_OPD_REG);
	rv_operand_checked(inst, 2, CG_OPD_REG);
	rv_operand_checked(inst, 3, CG_OPD_BLOCK);

	/* A branch within reach is one instruction to the target. */
	if (!long_branch) {
		rv_emit_start(rv_branch_names[cond], out);
		rv_emit_operand_list(func, module, inst, 1, 3, out);
		zc_buf_putc(out, '\n');
		return;
	}

	/* A branch beyond reach is the inverted branch over a jump, which reaches a megabyte. */
	inverse = rv_inverse_condition(cond);
	rv_emit_start(rv_branch_names[inverse], out);
	rv_emit_operand_list(func, module, inst, 1, 2, out);
	zc_buf_puts(out, ", .+8\n");
	rv_emit_start("j", out);
	rv_emit_operand(func, module, &inst->op[3], out);
	zc_buf_putc(out, '\n');
}

/* Writes the auipc and addi (or ld) pair that forms an address, with the label its %pcrel_lo names. */
static void
rv_emit_pcrel_pair(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out,
	unsigned *label_count)
{
	const struct cg_operand *target;
	const struct cg_operand *symbol;
	unsigned number;

	/* The destination register and the symbol. */
	target = rv_operand_checked(inst, 0, CG_OPD_REG);
	symbol = rv_operand_checked(inst, 1, CG_OPD_SYM);

	/* Only a direct address and a slot of the GOT have a pair. */
	if (symbol->u.sym.ref != CG_REF_PCREL && symbol->u.sym.ref != CG_REF_GOT)
		zc_internal_error(__FILE__, __LINE__, "address of a symbol with a reference that has no pair");

	/* The slot of the GOT holds the symbol's own address, so an offset cannot be part of the reference. */
	if (symbol->u.sym.ref == CG_REF_GOT && symbol->u.sym.addend != 0)
		zc_internal_error(__FILE__, __LINE__, "slot of the GOT with an offset");

	/* The label of the auipc, numbered in the order they are written. */
	number = *label_count;
	*label_count = number + 1;
	rv_emit_local_name(func, module, 'p', number, out);
	zc_buf_puts(out, ":\n");

	/* The high part: the address of the symbol relative to this instruction, or of its slot in the GOT. */
	rv_emit_start("auipc", out);
	rv_emit_register(target->u.reg, out);
	if (symbol->u.sym.ref == CG_REF_PCREL) {
		zc_buf_puts(out, ", %pcrel_hi(");
		rv_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, out);
	} else {
		zc_buf_puts(out, ", %got_pcrel_hi(");
		rv_emit_symbol(module, symbol->u.sym.symbol, 0, out);
	}

	zc_buf_puts(out, ")\n");

	/* The low part: an addition for a direct address, a load for the slot of the GOT. */
	if (symbol->u.sym.ref == CG_REF_PCREL) {
		rv_emit_start("addi", out);
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", ");
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", %pcrel_lo(");
		rv_emit_local_name(func, module, 'p', number, out);
		zc_buf_puts(out, ")\n");
	} else {
		rv_emit_start("ld", out);
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", %pcrel_lo(");
		rv_emit_local_name(func, module, 'p', number, out);
		zc_buf_puts(out, ")(");
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ")\n");
	}
}

/* Writes the instructions that build a constant, one for each step of the sequence. */
static void
rv_emit_li(
	cg_reg reg,
	int64_t value,
	struct zc_buf *out)
{
	struct rv_const_step steps[8];
	unsigned count;
	unsigned number;

	/* The steps of the sequence. */
	count = rv_constant_steps(value, steps);

	/* Writes them in order: the first writes the register, the others change it. */
	for (number = 0;
	     number < count;
	     number++) {
		if (steps[number].op == RV_LUI) {
			rv_emit_start("lui", out);
			rv_emit_register(reg, out);
			zc_buf_printf(out, ", %ld\n", (long)steps[number].imm);
		} else if (steps[number].op == RV_ADDI && number == 0) {
			rv_emit_start("addi", out);
			rv_emit_register(reg, out);
			zc_buf_printf(out, ", zero, %ld\n", (long)steps[number].imm);
		} else if (steps[number].op == RV_ADDI) {
			rv_emit_start("addi", out);
			rv_emit_register(reg, out);
			zc_buf_puts(out, ", ");
			rv_emit_register(reg, out);
			zc_buf_printf(out, ", %ld\n", (long)steps[number].imm);
		} else if (steps[number].op == RV_ADDIW) {
			rv_emit_start("addiw", out);
			rv_emit_register(reg, out);
			zc_buf_puts(out, ", ");
			rv_emit_register(reg, out);
			zc_buf_printf(out, ", %ld\n", (long)steps[number].imm);
		} else if (steps[number].op == RV_SLLI) {
			rv_emit_start("slli", out);
			rv_emit_register(reg, out);
			zc_buf_puts(out, ", ");
			rv_emit_register(reg, out);
			zc_buf_printf(out, ", %ld\n", (long)steps[number].imm);
		} else {
			zc_internal_error(__FILE__, __LINE__, "constant step that is not an instruction");
		}
	}
}

/*
 * Writes the table jump and the table that follows it.
 *
 * The index register is overwritten.  The work register holds the address of the table, then the address of the target.
 */
static void
rv_emit_jump_table(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_block *block,
	size_t first,
	struct zc_buf *out,
	unsigned *label_count)
{
	const struct cg_inst *inst;
	const struct cg_inst *entry;
	const struct cg_operand *index;
	const struct cg_operand *work;
	const struct cg_operand *number;
	unsigned label_number;
	unsigned table_number;
	uint32_t inst_count;
	size_t position;

	/* The index register, the register that holds the table's address and the number of the table. */
	inst = cg_inst_at(block, (uint32_t)first);
	index = rv_operand_checked(inst, 0, CG_OPD_REG);
	work = rv_operand_checked(inst, 1, CG_OPD_REG);
	number = rv_operand_checked(inst, 2, CG_OPD_IMM);
	table_number = (unsigned)number->u.imm;

	/* The label of the auipc, numbered in the order they are written. */
	label_number = *label_count;
	*label_count = label_number + 1;
	rv_emit_local_name(func, module, 'p', label_number, out);
	zc_buf_puts(out, ":\n");

	/* The address of the table, relative to the auipc. */
	rv_emit_start("auipc", out);
	rv_emit_register(work->u.reg, out);
	zc_buf_puts(out, ", %pcrel_hi(");
	rv_emit_local_name(func, module, 'j', table_number, out);
	zc_buf_puts(out, ")\n");

	rv_emit_start("addi", out);
	rv_emit_register(work->u.reg, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(work->u.reg, out);
	zc_buf_puts(out, ", %pcrel_lo(");
	rv_emit_local_name(func, module, 'p', label_number, out);
	zc_buf_puts(out, ")\n");

	/* The entry is four bytes at the table plus four times the index, and holds the target's distance from the table. */
	rv_emit_start("slli", out);
	rv_emit_register(index->u.reg, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(index->u.reg, out);
	zc_buf_puts(out, ", 2\n");

	rv_emit_start("add", out);
	rv_emit_register(index->u.reg, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(work->u.reg, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(index->u.reg, out);
	zc_buf_putc(out, '\n');

	rv_emit_start("lw", out);
	rv_emit_register(index->u.reg, out);
	zc_buf_puts(out, ", 0(");
	rv_emit_register(index->u.reg, out);
	zc_buf_puts(out, ")\n");

	/* The target is the table plus the distance. */
	rv_emit_start("add", out);
	rv_emit_register(index->u.reg, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(work->u.reg, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(index->u.reg, out);
	zc_buf_putc(out, '\n');

	rv_emit_start("jr", out);
	rv_emit_register(index->u.reg, out);
	zc_buf_putc(out, '\n');

	/* The table, whose words are aligned. */
	zc_buf_puts(out, "\t.p2align\t2\n");
	rv_emit_local_name(func, module, 'j', table_number, out);
	zc_buf_puts(out, ":\n");

	/* One word for each target: the distance of its block from the start of the table. */
	inst_count = cg_inst_count(block);
	for (position = first + 1;
	     position < inst_count;
	     position++) {
		entry = cg_inst_at(block, (uint32_t)position);
		if (entry->opcode != RV_JT_TARGET)
			break;

		zc_buf_puts(out, "\t.word\t");
		rv_emit_operand(func, module, rv_operand_checked(entry, 0, CG_OPD_BLOCK), out);
		zc_buf_putc(out, '-');
		rv_emit_local_name(func, module, 'j', table_number, out);
		zc_buf_putc(out, '\n');
	}
}

/* Writes the ordering suffix of an atomic instruction: "", ".aq", ".rl" or ".aqrl". */
static void
rv_emit_ordering(
	int64_t immediate,
	struct zc_buf *out)
{
	int acquire;
	int release;

	/* Which of the two ordering bits are set. */
	acquire = (immediate & (int64_t)RV_ATOMIC_AQ) != 0;
	release = (immediate & (int64_t)RV_ATOMIC_RL) != 0;

	/* Writes the suffix the two bits name. */
	if (acquire && release)
		zc_buf_puts(out, ".aqrl");
	else if (acquire)
		zc_buf_puts(out, ".aq");
	else if (release)
		zc_buf_puts(out, ".rl");
}

/* Returns the width letter of an atomic instruction: "d" for a doubleword, "w" for a word. */
static const char *
rv_atomic_width(
	int64_t immediate)
{
	/* The wide bit selects the doubleword form. */
	if ((immediate & (int64_t)RV_ATOMIC_WIDE) != 0)
		return "d";

	return "w";
}

/* Writes a load-reserved, a store-conditional or an atomic memory operation. */
static void
rv_emit_atomic(
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const struct cg_operand *immediate;
	const char *name;
	unsigned funct5;

	/* The first operand is the result in every form, the second the address. */
	rv_operand_checked(inst, 0, CG_OPD_REG);
	rv_operand_checked(inst, 1, CG_OPD_REG);

	/* A load-reserved: "lr.d.aq rd, (address)". */
	if (inst->opcode == RV_LR) {
		immediate = rv_operand_checked(inst, 2, CG_OPD_IMM);
		zc_buf_printf(out, "\tlr.%s", rv_atomic_width(immediate->u.imm));
		rv_emit_ordering(immediate->u.imm, out);
		zc_buf_putc(out, '\t');
		rv_emit_register(inst->op[0].u.reg, out);
		zc_buf_puts(out, ", (");
		rv_emit_register(inst->op[1].u.reg, out);
		zc_buf_puts(out, ")\n");
		return;
	}

	/* The other two take the value as a third register and the immediate as a fourth operand. */
	rv_operand_checked(inst, 2, CG_OPD_REG);
	immediate = rv_operand_checked(inst, 3, CG_OPD_IMM);

	/* A store-conditional: "sc.d.rl status, value, (address)". */
	if (inst->opcode == RV_SC) {
		zc_buf_printf(out, "\tsc.%s", rv_atomic_width(immediate->u.imm));
	} else {
		/* An atomic memory operation, named by its funct5 field. */
		funct5 = (unsigned)(immediate->u.imm >> RV_ATOMIC_FUNCT5_SHIFT);
		name = NULL;
		if (funct5 == RV_AMO_ADD)
			name = "amoadd";
		else if (funct5 == RV_AMO_SWAP)
			name = "amoswap";
		else if (funct5 == RV_AMO_XOR)
			name = "amoxor";
		else if (funct5 == RV_AMO_OR)
			name = "amoor";
		else if (funct5 == RV_AMO_AND)
			name = "amoand";
		else
			zc_internal_error(__FILE__, __LINE__, "atomic operation without an instruction");

		zc_buf_printf(out, "\t%s.%s", name, rv_atomic_width(immediate->u.imm));
	}

	rv_emit_ordering(immediate->u.imm, out);
	zc_buf_putc(out, '\t');
	rv_emit_register(inst->op[0].u.reg, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(inst->op[2].u.reg, out);
	zc_buf_puts(out, ", (");
	rv_emit_register(inst->op[1].u.reg, out);
	zc_buf_puts(out, ")\n");
}

/* Writes a fence: the sets in the order i, o, r, w, or fence.tso for the total store order form. */
static void
rv_emit_fence(
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	static const char letters[4] = { 'w', 'r', 'o', 'i' };
	const struct cg_operand *immediate;
	unsigned mode;
	unsigned predecessor;
	unsigned successor;
	unsigned readwrite;
	int bit;

	/* The mode and the two sets are packed into the immediate. */
	immediate = rv_operand_checked(inst, 0, CG_OPD_IMM);
	mode = (unsigned)(immediate->u.imm >> RV_FENCE_FM_SHIFT) & 15U;
	predecessor = (unsigned)(immediate->u.imm >> RV_FENCE_PRED_SHIFT) & 15U;
	successor = (unsigned)immediate->u.imm & 15U;
	readwrite = RV_FENCE_R | RV_FENCE_W;

	/* The total store order fence is its own mnemonic, and reads and writes on both sides. */
	if (mode == RV_FENCE_FM_TSO) {
		if (predecessor != readwrite || successor != readwrite)
			zc_internal_error(__FILE__, __LINE__, "total store order fence with other sets");

		zc_buf_puts(out, "\tfence.tso\n");
		return;
	}

	/* No other mode is written. */
	if (mode != 0)
		zc_internal_error(__FILE__, __LINE__, "fence mode without an instruction");

	/* Both sets must name something. */
	if (predecessor == 0 || successor == 0)
		zc_internal_error(__FILE__, __LINE__, "fence with an empty set");

	/* Writes the predecessor set as letters, i first and w last. */
	rv_emit_start("fence", out);
	for (bit = 3;
	     bit >= 0;
	     bit--) {
		if ((predecessor & (1U << bit)) != 0)
			zc_buf_putc(out, letters[bit]);
	}

	/* Writes the successor set the same way. */
	zc_buf_putc(out, ',');
	for (bit = 3;
	     bit >= 0;
	     bit--) {
		if ((successor & (1U << bit)) != 0)
			zc_buf_putc(out, letters[bit]);
	}

	zc_buf_putc(out, '\n');
}

/*
 * Writes a compare-and-swap loop: load-reserved, compare, store-conditional, retry.
 *
 * The width is the size of the register that receives the old value.  The loop is the fixed sequence the memory model needs to be lock-free: nothing else sits between the reservation and the store.
 */
static void
rv_emit_compare_swap(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out,
	unsigned *label_count)
{
	const char *width;
	unsigned start;
	unsigned end;

	/* The old value, the address, the expected value and the new value. */
	rv_operand_checked(inst, 0, CG_OPD_REG);
	rv_operand_checked(inst, 1, CG_OPD_REG);
	rv_operand_checked(inst, 2, CG_OPD_REG);
	rv_operand_checked(inst, 3, CG_OPD_REG);

	/* A word or a doubleword, by the size of the old value. */
	width = "d";
	if (inst->op[0].size == 4)
		width = "w";
	else if (inst->op[0].size != 8)
		zc_internal_error(__FILE__, __LINE__, "compare and swap of a size that has no instruction");

	/* The two labels of the loop. */
	start = *label_count;
	end = start + 1;
	*label_count = start + 2;

	/* Reserves the address and reads the old value. */
	rv_emit_local_name(func, module, 'c', start, out);
	zc_buf_puts(out, ":\n");
	zc_buf_printf(out, "\tlr.%s.aqrl\t", width);
	rv_emit_register(inst->op[0].u.reg, out);
	zc_buf_puts(out, ", (");
	rv_emit_register(inst->op[1].u.reg, out);
	zc_buf_puts(out, ")\n");

	/* Leaves the loop when the old value is not the expected one. */
	rv_emit_start("bne", out);
	rv_emit_register(inst->op[0].u.reg, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(inst->op[2].u.reg, out);
	zc_buf_puts(out, ", ");
	rv_emit_local_name(func, module, 'c', end, out);
	zc_buf_putc(out, '\n');

	/* Stores the new value, and tries again when the reservation was lost. */
	zc_buf_printf(out, "\tsc.%s.rl\t", width);
	rv_emit_register(RV_T4, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(inst->op[3].u.reg, out);
	zc_buf_puts(out, ", (");
	rv_emit_register(inst->op[1].u.reg, out);
	zc_buf_puts(out, ")\n");

	rv_emit_start("bnez", out);
	rv_emit_register(RV_T4, out);
	zc_buf_puts(out, ", ");
	rv_emit_local_name(func, module, 'c', start, out);
	zc_buf_putc(out, '\n');

	/* The end of the loop. */
	rv_emit_local_name(func, module, 'c', end, out);
	zc_buf_puts(out, ":\n");
}

/*
 * Checks the operands of a sub-word atomic pseudo-instruction and reads what it asks for.
 *
 * The three registers are t0 (the old word, or the expected value of an exchange), t1 (the address) and t2 (the value), exactly as the instruction selection places them, so that a pseudo-instruction that breaks the register contract is refused here as well.  A read-modify-write has a fourth operand that holds the ordering bits and the operation (add or swap).
 */
static void
rv_check_subword(
	const struct cg_inst *inst,
	struct rv_subword_form *form)
{
	int64_t immediate;
	int64_t allowed;
	cg_reg reg;
	unsigned position;
	unsigned funct5;

	/* A read-modify-write has four operands and a compare and exchange three. */
	if (inst->operand_count != 3 && inst->operand_count != 4)
		zc_internal_error(__FILE__, __LINE__, "sub-word atomic with a wrong number of operands");

	form->compare = 0;
	if (inst->operand_count == 3)
		form->compare = 1;

	/* The three registers are exactly t0, t1 and t2 in this order. */
	for (position = 0;
	     position < 3;
	     position++) {
		rv_operand_checked(inst, position, CG_OPD_REG);
		reg = inst->op[position].u.reg;
		if (reg != (cg_reg)(RV_X5 + position))
			zc_internal_error(__FILE__, __LINE__, "sub-word atomic with a register that is not the one the form fixes");
	}

	/* The width is the size of the first register operand: a byte or a halfword. */
	form->size = inst->op[0].size;
	if (form->size != 1 && form->size != 2)
		zc_internal_error(__FILE__, __LINE__, "sub-word atomic of a size that is no byte or halfword");

	/* A compare and exchange has the one ordering that is always the strongest. */
	form->kind = 0;
	form->ordering = RV_ATOMIC_AQ | RV_ATOMIC_RL;
	if (form->compare)
		return;

	/* The immediate holds the ordering bits and the operation, nothing else. */
	immediate = rv_operand_checked(inst, 3, CG_OPD_IMM)->u.imm;
	allowed = (int64_t)(RV_ATOMIC_AQ | RV_ATOMIC_RL | (0x1FU << RV_ATOMIC_FUNCT5_SHIFT));
	if ((immediate & ~allowed) != 0)
		zc_internal_error(__FILE__, __LINE__, "sub-word atomic with an immediate that holds more than the ordering and the operation");

	funct5 = (unsigned)((immediate >> RV_ATOMIC_FUNCT5_SHIFT) & 0x1FU);
	if (funct5 != RV_AMO_ADD && funct5 != RV_AMO_SWAP)
		zc_internal_error(__FILE__, __LINE__, "sub-word atomic of an operation the expansion does not make");

	form->kind = funct5;
	form->ordering = (unsigned)(immediate & (int64_t)(RV_ATOMIC_AQ | RV_ATOMIC_RL));
}

/*
 * Returns the bytes of a sub-word atomic pseudo-instruction.
 *
 * Six instructions find the word and the field (a seventh builds a halfword mask), a compare and exchange adds the shift of the expected value, and the loop is seven instructions for an add, six for an exchange and nine for a compare and exchange.
 */
static unsigned
rv_subword_length(
	const struct cg_inst *inst)
{
	struct rv_subword_form form;
	unsigned count;

	rv_check_subword(inst, &form);

	/* The front: six instructions, and one more for the mask of a halfword. */
	count = 6;
	if (form.size == 2)
		count++;

	/* The loop by form. */
	if (form.compare)
		count += 1 + 9;
	else if (form.kind == RV_AMO_ADD)
		count += 7;
	else
		count += 6;

	/* Succeeded: four bytes an instruction. */
	return count * RV_WORD;
}

/* Writes an instruction of three registers: "mnemonic first, second, third". */
static void
rv_emit_three_registers(
	const char *mnemonic,
	cg_reg first,
	cg_reg second,
	cg_reg third,
	struct zc_buf *out)
{
	/* The mnemonic and the three register names. */
	rv_emit_start(mnemonic, out);
	rv_emit_register(first, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(second, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(third, out);
	zc_buf_putc(out, '\n');
}

/* Writes an instruction of two registers and an immediate: "mnemonic first, second, immediate". */
static void
rv_emit_register_immediate(
	const char *mnemonic,
	cg_reg first,
	cg_reg second,
	int64_t immediate,
	struct zc_buf *out)
{
	/* The mnemonic, the two register names and the number. */
	rv_emit_start(mnemonic, out);
	rv_emit_register(first, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(second, out);
	zc_buf_printf(out, ", %ld\n", (long)immediate);
}

/*
 * Writes the loop that changes one byte or halfword inside the aligned word that holds it.
 *
 * The word is read by a load-reserved, only the field of the mask is replaced, and the store-conditional writes the word back; nothing else sits between the two, so the loop keeps the guarantee of the instruction set that it ends when no other processor interferes.  After the loop the first register holds the whole word that was read last, which the instruction selection shifts down to the field.
 *
 * Procedure referenced: [RVISA] "Zalrsc" Standard Extension (LR.W and SC.W: the word is read and sign-extended, the store writes a word and reports 0 on success) and "Eventual Success of Store-Conditional Instructions" (the constrained loop); the word address, the shift of the field and the replacement of the field by xor and mask are the technique of the field, written out here from those rules.
 */
static void
rv_emit_subword_atomic(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out,
	unsigned *label_count)
{
	struct rv_subword_form form;
	cg_reg old;
	cg_reg address;
	cg_reg value;
	unsigned start;
	unsigned end;
	int acquire;
	int release;

	rv_check_subword(inst, &form);
	old = inst->op[0].u.reg;
	address = inst->op[1].u.reg;
	value = inst->op[2].u.reg;

	/* t6 gets the shift of the field inside its word: the byte position in the word times eight. */
	rv_emit_register_immediate("andi", RV_T6, address, 3, out);
	rv_emit_register_immediate("slli", RV_T6, RV_T6, 3, out);

	/* The address becomes the address of the aligned word. */
	rv_emit_register_immediate("andi", address, address, -4, out);

	/* t5 gets the mask of the field before it is shifted: 0xff for a byte, 0xffff for a halfword. */
	if (form.size == 1) {
		rv_emit_register_immediate("addi", RV_T5, RV_ZERO, 255, out);
	} else {
		rv_emit_start("lui", out);
		rv_emit_register(RV_T5, out);
		zc_buf_puts(out, ", 16\n");
		rv_emit_register_immediate("addi", RV_T5, RV_T5, -1, out);
	}

	/* The mask and the value move to the position of the field; the rest of the value is dropped when the field is merged. */
	rv_emit_three_registers("sll", RV_T5, RV_T5, RV_T6, out);
	rv_emit_three_registers("sll", value, value, RV_T6, out);

	/* A compare and exchange also moves the expected value, which is in the first register, to the position of the field. */
	if (form.compare)
		rv_emit_three_registers("sll", RV_T4, old, RV_T6, out);

	/* The labels: the start of the loop, and for a compare and exchange the end. */
	start = *label_count;
	end = start + 1;
	if (form.compare)
		*label_count = start + 2;
	else
		*label_count = start + 1;

	/* The ordering suffixes: a load-reserved takes the acquire bit, and a store-conditional the release bit. */
	acquire = (form.ordering & RV_ATOMIC_AQ) != 0;
	release = (form.ordering & RV_ATOMIC_RL) != 0;

	/* The load-reserved at the start of the loop. */
	rv_emit_local_name(func, module, 'c', start, out);
	zc_buf_puts(out, ":\n");
	zc_buf_puts(out, "\tlr.w");
	if (acquire && release)
		zc_buf_puts(out, ".aqrl");
	else if (acquire)
		zc_buf_puts(out, ".aq");

	zc_buf_putc(out, '\t');
	rv_emit_register(old, out);
	zc_buf_puts(out, ", (");
	rv_emit_register(address, out);
	zc_buf_puts(out, ")\n");

	/* A compare and exchange leaves the loop when the field is not the expected value. */
	if (form.compare) {
		rv_emit_three_registers("xor", RV_T6, old, RV_T4, out);
		rv_emit_three_registers("and", RV_T6, RV_T6, RV_T5, out);
		rv_emit_start("bnez", out);
		rv_emit_register(RV_T6, out);
		zc_buf_puts(out, ", ");
		rv_emit_local_name(func, module, 'c', end, out);
		zc_buf_putc(out, '\n');
	}

	/* The new word: the old word with the field replaced by the field of the sum (add) or of the value (exchange and compare and exchange). */
	if (!form.compare && form.kind == RV_AMO_ADD) {
		rv_emit_three_registers("add", RV_T6, old, value, out);
		rv_emit_three_registers("xor", RV_T6, RV_T6, old, out);
	} else {
		rv_emit_three_registers("xor", RV_T6, old, value, out);
	}

	rv_emit_three_registers("and", RV_T6, RV_T6, RV_T5, out);
	rv_emit_three_registers("xor", RV_T6, RV_T6, old, out);

	/* The store-conditional writes the word, and a nonzero status in t6 sends the loop back. */
	zc_buf_puts(out, "\tsc.w");
	if (release || form.compare)
		zc_buf_puts(out, ".rl");

	zc_buf_putc(out, '\t');
	rv_emit_register(RV_T6, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(RV_T6, out);
	zc_buf_puts(out, ", (");
	rv_emit_register(address, out);
	zc_buf_puts(out, ")\n");
	rv_emit_start("bnez", out);
	rv_emit_register(RV_T6, out);
	zc_buf_puts(out, ", ");
	rv_emit_local_name(func, module, 'c', start, out);
	zc_buf_putc(out, '\n');

	/* The end of a compare and exchange. */
	if (form.compare) {
		rv_emit_local_name(func, module, 'c', end, out);
		zc_buf_puts(out, ":\n");
	}
}

/* Writes the sequence that forms the address of a thread-local symbol: local-exec, initial-exec or general-dynamic. */
static void
rv_emit_thread_local(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out,
	unsigned *label_count)
{
	const struct cg_operand *target;
	const struct cg_operand *symbol;
	unsigned number;

	/* General-dynamic names only the symbol, and its result is a0; the other two name a register first. */
	if (inst->opcode == RV_TLS_GD) {
		symbol = rv_operand_checked(inst, 0, CG_OPD_SYM);
		target = NULL;
	} else {
		target = rv_operand_checked(inst, 0, CG_OPD_REG);
		symbol = rv_operand_checked(inst, 1, CG_OPD_SYM);
	}

	/* Local-exec: the offset from the thread pointer, added in three parts. */
	if (inst->opcode == RV_TLS_LE) {
		rv_emit_start("lui", out);
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", %tprel_hi(");
		rv_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, out);
		zc_buf_puts(out, ")\n");

		rv_emit_start("add", out);
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", ");
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", tp, %tprel_add(");
		rv_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, out);
		zc_buf_puts(out, ")\n");

		rv_emit_start("addi", out);
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", ");
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", %tprel_lo(");
		rv_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, out);
		zc_buf_puts(out, ")\n");
		return;
	}

	/* The other two start with a pc-relative pair, whose label is numbered with the others. */
	number = *label_count;
	*label_count = number + 1;
	rv_emit_local_name(func, module, 'p', number, out);
	zc_buf_puts(out, ":\n");

	/* Initial-exec: the offset is loaded from the GOT and added to the thread pointer. */
	if (inst->opcode == RV_TLS_IE) {
		rv_emit_start("auipc", out);
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", %tls_ie_pcrel_hi(");
		rv_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, out);
		zc_buf_puts(out, ")\n");

		rv_emit_start("ld", out);
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", %pcrel_lo(");
		rv_emit_local_name(func, module, 'p', number, out);
		zc_buf_puts(out, ")(");
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ")\n");

		rv_emit_start("add", out);
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", ");
		rv_emit_register(target->u.reg, out);
		zc_buf_puts(out, ", tp\n");
		return;
	}

	/* General-dynamic: the address of the descriptor goes in a0, and the runtime returns the address in a0. */
	rv_emit_start("auipc", out);
	rv_emit_register(RV_A0, out);
	zc_buf_puts(out, ", %tls_gd_pcrel_hi(");
	rv_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, out);
	zc_buf_puts(out, ")\n");

	rv_emit_start("addi", out);
	rv_emit_register(RV_A0, out);
	zc_buf_puts(out, ", ");
	rv_emit_register(RV_A0, out);
	zc_buf_puts(out, ", %pcrel_lo(");
	rv_emit_local_name(func, module, 'p', number, out);
	zc_buf_puts(out, ")\n");

	rv_emit_start("call", out);
	zc_buf_puts(out, "__tls_get_addr@plt\n");
}

/*
 * Returns an upper bound of the bytes an inline assembly statement expands
 * to: 0 for an empty text, else 32 bytes for each line the text may hold (a
 * newline or a semicolon starts another one), which is eight instructions
 * for a line that expands to a pseudo-instruction.  A bound that is too
 * large only makes a branch over the statement longer than it has to be; one
 * that is too small would leave a branch that cannot reach.
 */
static unsigned
rv_asm_length(
	const struct cg_asm *inline_asm)
{
	const char *cursor;
	unsigned lines;

	if (inline_asm == NULL)
		zc_internal_error(__FILE__, __LINE__, "asm instruction without its description");

	/* An empty text writes nothing. */
	if (inline_asm->text[0] == '\0')
		return 0;

	/* Each separator starts one more line. */
	lines = 1;
	for (cursor = inline_asm->text;
	     *cursor != '\0';
	     cursor++) {
		if (*cursor == '\n' || *cursor == ';')
			lines++;
	}

	/* Succeeded: the bound. */
	return lines * 32U;
}

/*
 * Writes an inline assembly statement: nothing for an empty text; else a
 * tab, the text (expanded unless basic: %% is one %, and an optional
 * modifier c and an operand number write that operand: a register by its
 * ABI name, a memory operand as 0(register), a constant in decimal) and a
 * newline unless the text already ends with one.
 *
 * Values referenced: GCC 14 manual, gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/
 * Extended-Asm.html (the public user documentation, not code: %% and %N in
 * the template) and "Generic Operand Modifiers" (c: a constant without
 * punctuation).
 */
static void
rv_emit_asm(
	const struct cg_asm *inline_asm,
	int protect_rvc,
	struct zc_buf *out)
{
	const char *text;
	const struct cg_asm_operand *operand;
	size_t length;
	size_t position;
	unsigned long number;
	char last;

	text = inline_asm->text;
	length = strlen(text);

	/* An empty text writes nothing at all. */
	if (length == 0)
		return;

	/* Keeps inline assembly uncompressed when instruction compression is enabled. */
	if (protect_rvc != 0)
		zc_buf_puts(out, "\t.option\tpush\n\t.option\tnorvc\n");

	/* The text starts on its own line, indented like an instruction. */
	zc_buf_putc(out, '\t');
	last = '\0';

	/* A basic statement is written as it is. */
	if (inline_asm->is_basic) {
		zc_buf_puts(out, text);
		last = text[length - 1];
	}

	/* An extended statement has its operands filled in. */
	position = 0;
	while (!inline_asm->is_basic && position < length) {
		/* Any character but '%' is copied. */
		if (text[position] != '%') {
			zc_buf_putc(out, text[position]);
			last = text[position];
			position++;
			continue;
		}

		/* "%%" is one '%'. */
		position++;
		if (text[position] == '%') {
			zc_buf_putc(out, '%');
			last = '%';
			position++;
			continue;
		}

		/* Otherwise an optional modifier letter and an operand number follow. */
		if (text[position] == 'c')
			position++;

		if (text[position] < '0' || text[position] > '9')
			zc_internal_error(__FILE__, __LINE__, "asm text with a '%' that names no operand");

		number = 0;
		while (text[position] >= '0' && text[position] <= '9') {
			number = number * 10 + (unsigned long)(text[position] - '0');
			position++;
			if (number >= inline_asm->operand_count)
				zc_internal_error(__FILE__, __LINE__, "asm text names an operand that does not exist");
		}

		operand = &inline_asm->operands[number];
		last = 'x';

		/* A register is written by its name, whatever its size. */
		if (operand->kind == CG_ASM_REG) {
			rv_emit_register(operand->reg, out);
			continue;
		}

		/* A memory operand is the memory its address register holds. */
		if (operand->kind == CG_ASM_MEM) {
			zc_buf_puts(out, "0(");
			rv_emit_register(operand->reg, out);
			zc_buf_putc(out, ')');
			continue;
		}

		/* A constant is the bare number. */
		zc_buf_printf(out, "%ld", (long)operand->imm);
	}

	/* The statement ends its line. */
	if (last != '\n')
		zc_buf_putc(out, '\n');

	/* Restores the enclosing compression state after the inline assembly. */
	if (protect_rvc != 0)
		zc_buf_puts(out, "\t.option\tpop\n");
}

/* Writes one instruction line, or the few lines of an instruction that expands. */
static void
rv_emit_inst(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	int long_branch,
	struct zc_buf *out,
	unsigned *label_count)
{
	const struct cg_operand *operand;
	const char *mnemonic;

	/* Instructions with a form of their own. */
	switch (inst->opcode) {
	case RV_LI:
		rv_operand_checked(inst, 0, CG_OPD_REG);
		operand = rv_operand_checked(inst, 1, CG_OPD_IMM);
		rv_emit_li(inst->op[0].u.reg, operand->u.imm, out);
		return;

	case RV_LA:
		rv_emit_pcrel_pair(func, module, inst, out, label_count);
		return;

	case RV_BCC:
		rv_emit_branch(func, module, inst, long_branch, out);
		return;

	case RV_J:
		rv_target_block(func, inst);
		rv_emit_start("j", out);
		rv_emit_operand(func, module, &inst->op[0], out);
		zc_buf_putc(out, '\n');
		return;

	case RV_CALL:
		operand = rv_operand_checked(inst, 0, CG_OPD_SYM);
		if (operand->u.sym.addend != 0)
			zc_internal_error(__FILE__, __LINE__, "call of a symbol with an offset");

		rv_emit_start("call", out);
		rv_emit_symbol(module, operand->u.sym.symbol, 0, out);
		zc_buf_puts(out, "@plt\n");
		return;

	case RV_CALLR:
		rv_operand_checked(inst, 0, CG_OPD_REG);
		zc_buf_puts(out, "\tjalr\tra, 0(");
		rv_emit_register(inst->op[0].u.reg, out);
		zc_buf_puts(out, ")\n");
		return;

	case RV_RET:
		zc_buf_puts(out, "\tret\n");
		return;

	case RV_SUB_SP:
		rv_operand_checked(inst, 0, CG_OPD_REG);
		zc_buf_puts(out, "\tsub\tsp, sp, ");
		rv_emit_register(inst->op[0].u.reg, out);
		zc_buf_putc(out, '\n');
		return;

	case RV_SP_SAVE:
		rv_operand_checked(inst, 0, CG_OPD_REG);
		rv_emit_start("mv", out);
		rv_emit_register(inst->op[0].u.reg, out);
		zc_buf_puts(out, ", sp\n");
		return;

	case RV_SP_RESTORE:
		rv_operand_checked(inst, 0, CG_OPD_REG);
		zc_buf_puts(out, "\tmv\tsp, ");
		rv_emit_register(inst->op[0].u.reg, out);
		zc_buf_putc(out, '\n');
		return;

	case RV_LR:
	case RV_SC:
	case RV_AMO:
		rv_emit_atomic(inst, out);
		return;

	case RV_FENCE:
		rv_emit_fence(inst, out);
		return;

	case RV_TRAP:
		zc_buf_puts(out, "\tebreak\n");
		return;

	case RV_CAS:
		rv_emit_compare_swap(func, module, inst, out, label_count);
		return;

	case RV_ATOMIC_SUBWORD:
		rv_emit_subword_atomic(func, module, inst, out, label_count);
		return;

	case RV_ASM:
		rv_emit_asm(inst->inline_asm,
			    (func->passes & IR_PASS_COMPRESS) != 0 && (module->features & ZC_FEAT_RISCV_NO_C) == 0,
			    out);
		return;

	case RV_TLS_LE:
	case RV_TLS_IE:
	case RV_TLS_GD:
		rv_emit_thread_local(func, module, inst, out, label_count);
		return;

	case RV_SLOTADDR:
	case RV_ALLOCA_ADDR:
		zc_internal_error(__FILE__, __LINE__, "frame address that the frame layout did not resolve");
		return;

	case RV_JMP_TABLE:
	case RV_JT_TARGET:
		zc_internal_error(__FILE__, __LINE__, "table jump written outside its block loop");
		return;

	default:
		break;
	}

	/* The rest are one instruction whose operands are written as they stand. */
	if (inst->opcode < RV_MV || inst->opcode >= RV_OP_LIMIT)
		zc_internal_error(__FILE__, __LINE__, "unknown opcode");

	mnemonic = rv_mnemonics[inst->opcode];
	if (mnemonic == NULL)
		zc_internal_error(__FILE__, __LINE__, "opcode without an instruction");

	rv_emit_start(mnemonic, out);

	/* A store names the register first and the memory second. */
	if (rv_is_store(inst->opcode)) {
		rv_operand_checked(inst, 0, CG_OPD_MEM);
		rv_operand_checked(inst, 1, CG_OPD_REG);
		rv_emit_operand(func, module, &inst->op[1], out);
		zc_buf_puts(out, ", ");
		rv_emit_operand(func, module, &inst->op[0], out);
		zc_buf_putc(out, '\n');
		return;
	}

	/* A move and a negation of a floating value are a sign-injection that names its source twice. */
	if (inst->opcode >= RV_FMV_S && inst->opcode <= RV_FNEG_D) {
		rv_emit_operand_list(func, module, inst, 0, 2, out);
		zc_buf_puts(out, ", ");
		rv_emit_operand(func, module, &inst->op[1], out);
		zc_buf_putc(out, '\n');
		return;
	}

	/* A conversion of a floating value to an integer truncates, which is written as a rounding mode. */
	if (inst->opcode >= RV_FCVT_W_S && inst->opcode <= RV_FCVT_LU_D) {
		rv_emit_operand_list(func, module, inst, 0, 2, out);
		zc_buf_puts(out, ", rtz\n");
		return;
	}

	/* The operands in the order they are held: the result first. */
	rv_emit_operand_list(func, module, inst, 0, inst->operand_count, out);
	zc_buf_putc(out, '\n');
}

/*
 * Decides which conditional branches must be lengthened, to a fixed point.
 *
 * The flags are indexed by the position of the instruction in the function, counting the blocks in order.  A branch is lengthened when its target is farther than the reach of a conditional branch less a margin; lengthening moves later code away, so the check is repeated until no branch changes.  A jump beyond the reach of the unconditional jump cannot be written.
 */
static void
rv_layout_branches(
	const struct cg_func *func,
	unsigned char *long_branch)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint64_t *block_start;
	uint64_t offset;
	int64_t distance;
	int64_t limit;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	uint32_t target;
	size_t global_index;
	unsigned length;
	int changed;

	/* The offset of the start of every block. */
	block_count = cg_block_count(func);
	block_start = zc_xcalloc((size_t)block_count + 1, sizeof(*block_start));

	/* Repeats while a branch is newly lengthened. */
	do {
		changed = 0;

		/* The start of each block from the lengths the flags give now. */
		offset = 0;
		global_index = 0;
		for (block_number = 0;
		     block_number < block_count;
		     block_number++) {
			block = cg_block_at(func, block_number);
			block_start[block_number] = offset;
			inst_count = cg_inst_count(block);
			for (inst_number = 0;
			     inst_number < inst_count;
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				offset += rv_layout_length(inst, long_branch[global_index]);
				global_index++;
			}
		}

		/* Looks at each conditional branch and the distance to its block. */
		offset = 0;
		global_index = 0;
		limit = (int64_t)RV_BRANCH_REACH - RV_REACH_MARGIN;
		for (block_number = 0;
		     block_number < block_count;
		     block_number++) {
			block = cg_block_at(func, block_number);
			inst_count = cg_inst_count(block);
			for (inst_number = 0;
			     inst_number < inst_count;
			     inst_number++) {
				inst = cg_inst_at(block, inst_number);
				length = rv_layout_length(inst, long_branch[global_index]);

				if (inst->opcode == RV_BCC && !long_branch[global_index]) {
					target = rv_target_block(func, inst);
					distance = (int64_t)block_start[target] - (int64_t)offset;
					if (distance > limit - 1 || distance < -limit) {
						long_branch[global_index] = 1;
						changed = 1;
					}
				}

				offset += length;
				global_index++;
			}
		}
	} while (changed);

	/* The jumps, and the jump a lengthened branch holds at its second word, must reach their block. */
	offset = 0;
	global_index = 0;
	limit = (int64_t)RV_JUMP_REACH - RV_REACH_MARGIN;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = cg_block_at(func, block_number);
		inst_count = cg_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			length = rv_layout_length(inst, long_branch[global_index]);

			if (inst->opcode == RV_J || (inst->opcode == RV_BCC && long_branch[global_index])) {
				target = rv_target_block(func, inst);
				distance = (int64_t)block_start[target] - (int64_t)offset;
				if (distance > limit - 1 || distance < -limit)
					zc_internal_error(__FILE__, __LINE__, "function too large for a jump");
			}

			offset += length;
			global_index++;
		}
	}

	free(block_start);
}
