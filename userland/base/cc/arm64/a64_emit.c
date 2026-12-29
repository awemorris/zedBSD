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

/*
 * The number of the machine words above which a function may hold a conditional branch that cannot reach its target: the reach of b.cond and cbnz is 1 MiB, less 64 KiB of margin for what the count does not see.
 *
 * Values referenced: [ARMARM] B.cond and CBNZ: a 19-bit signed word offset, a reach of +-1 MiB.
 */
#define A64_NEAR_WORD_LIMIT	245760UL

/*
 * The number of machine words above which a TBZ or TBNZ may exceed its 14-bit signed word reach of +-32 KiB; half of that range (16 KiB = 4096 words) is used as the conservative limit.
 *
 * Values referenced: [ARMARM] "TBZ" and "TBNZ": a 14-bit signed word offset, a reach of +-32 KiB.
 */
#define A64_TBZ_WORD_LIMIT	4096UL

/* The words of a loop pseudo-instruction, counted high so that a function near the limit is treated as large. */
#define A64_LOOP_WORDS	12UL

/* General register names: [hardware number 0..30][w, x]. */
static const char *const a64_gpr_names[31][2] = {
	{ "w0", "x0" },
	{ "w1", "x1" },
	{ "w2", "x2" },
	{ "w3", "x3" },
	{ "w4", "x4" },
	{ "w5", "x5" },
	{ "w6", "x6" },
	{ "w7", "x7" },
	{ "w8", "x8" },
	{ "w9", "x9" },
	{ "w10", "x10" },
	{ "w11", "x11" },
	{ "w12", "x12" },
	{ "w13", "x13" },
	{ "w14", "x14" },
	{ "w15", "x15" },
	{ "w16", "x16" },
	{ "w17", "x17" },
	{ "w18", "x18" },
	{ "w19", "x19" },
	{ "w20", "x20" },
	{ "w21", "x21" },
	{ "w22", "x22" },
	{ "w23", "x23" },
	{ "w24", "x24" },
	{ "w25", "x25" },
	{ "w26", "x26" },
	{ "w27", "x27" },
	{ "w28", "x28" },
	{ "w29", "x29" },
	{ "w30", "x30" }
};

/* V register names: [number 0..31][s, d, q]. */
static const char *const a64_fpr_names[32][3] = {
	{ "s0", "d0", "q0" },
	{ "s1", "d1", "q1" },
	{ "s2", "d2", "q2" },
	{ "s3", "d3", "q3" },
	{ "s4", "d4", "q4" },
	{ "s5", "d5", "q5" },
	{ "s6", "d6", "q6" },
	{ "s7", "d7", "q7" },
	{ "s8", "d8", "q8" },
	{ "s9", "d9", "q9" },
	{ "s10", "d10", "q10" },
	{ "s11", "d11", "q11" },
	{ "s12", "d12", "q12" },
	{ "s13", "d13", "q13" },
	{ "s14", "d14", "q14" },
	{ "s15", "d15", "q15" },
	{ "s16", "d16", "q16" },
	{ "s17", "d17", "q17" },
	{ "s18", "d18", "q18" },
	{ "s19", "d19", "q19" },
	{ "s20", "d20", "q20" },
	{ "s21", "d21", "q21" },
	{ "s22", "d22", "q22" },
	{ "s23", "d23", "q23" },
	{ "s24", "d24", "q24" },
	{ "s25", "d25", "q25" },
	{ "s26", "d26", "q26" },
	{ "s27", "d27", "q27" },
	{ "s28", "d28", "q28" },
	{ "s29", "d29", "q29" },
	{ "s30", "d30", "q30" },
	{ "s31", "d31", "q31" }
};

/* Condition names by enum a64_cond: "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al". */
static const char *const a64_condition_names[15] = {
	"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al"
};

/* The conditional branch mnemonics by enum a64_cond. */
static const char *const a64_branch_names[15] = {
	"b.eq",
	"b.ne",
	"b.hs",
	"b.lo",
	"b.mi",
	"b.pl",
	"b.vs",
	"b.vc",
	"b.hi",
	"b.ls",
	"b.ge",
	"b.lt",
	"b.gt",
	"b.le",
	"b.al"
};

static void a64_emit_inst(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static void a64_emit_operand(const struct cg_func *func, const struct ir_module *module, const struct cg_operand *operand, struct zc_buf *out);
static void a64_emit_memory(const struct cg_mem *mem, struct zc_buf *out);
static void a64_emit_symbol(const struct ir_module *module, uint32_t symbol, int64_t addend, const char *modifier, struct zc_buf *out);
static void a64_emit_block_label(const struct cg_func *func, const struct ir_module *module, uint32_t block, struct zc_buf *out);
static void a64_emit_jump_table(const struct cg_func *func, const struct ir_module *module, const struct cg_block *block, size_t first, struct zc_buf *out);
static void a64_emit_far_conditional(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, unsigned serial, struct zc_buf *out);
static unsigned long a64_function_words(const struct cg_func *func);
static int a64_invert_branch(const struct cg_func *func, const struct cg_inst *inst, uint32_t fallthrough_block, uint32_t target_block, struct cg_inst *inverted);
static int a64_branch_needs_far(uint32_t opcode, int large, int large_tbz);
static const char *a64_mnemonic(const struct cg_inst *inst);
static void a64_emit_atomic_rmw_loop(const struct cg_inst *inst, unsigned serial, struct zc_buf *out);
static void a64_emit_cmpxchg_loop(const struct cg_inst *inst, unsigned serial, struct zc_buf *out);
static void a64_emit_tls_gd(const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static uint32_t a64_function_symbol(const struct cg_func *func, const struct ir_module *module);
static unsigned long a64_instruction_words(const struct cg_inst *inst);
static unsigned long a64_asm_words(const struct cg_asm *inline_asm);
static void a64_emit_asm(const struct cg_asm *inline_asm, struct zc_buf *out);
static void a64_emit_asm_register(const struct cg_asm_operand *operand, char modifier, struct zc_buf *out);
static void a64_emit_register(cg_reg reg, unsigned size, struct zc_buf *out);
static void a64_emit_immediate(int64_t value, struct zc_buf *out);
static void a64_emit_start(const char *mnemonic, struct zc_buf *out);
static int a64_scaled_fits(int64_t disp, unsigned size);
static void a64_emit_access(const struct cg_inst *inst, struct zc_buf *out);
static void a64_emit_move_wide(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, const char *mnemonic, struct zc_buf *out);
static void a64_emit_extend(const struct cg_inst *inst, const char *mnemonic, struct zc_buf *out);
static void a64_emit_compare(const struct cg_inst *inst, struct zc_buf *out);
static void a64_emit_address_pair(const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static void a64_emit_generic(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, const char *mnemonic, struct zc_buf *out);
static void a64_emit_shifted_alu(const struct cg_inst *inst, const char *mnemonic, struct zc_buf *out);
static void a64_emit_barrier(const struct cg_inst *inst, struct zc_buf *out);
static void a64_emit_thread_pointer_forms(const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);

/*
 * Writes one function's body as arm64 assembly: block labels, instructions, far branches and jump tables.
 *
 * A branch to the block that follows is left out, and a conditional branch to it before a branch elsewhere becomes the opposite conditional branch.  The words of a jump table follow the instruction that reads it, and the table's entries are not instructions of their own.
 */
void
a64_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_inst *entry;
	const struct cg_inst *next;
	struct cg_inst inverted;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned far_serial;
	unsigned long words;
	int large;
	int large_tbz;

	/* Decides once whether the conditional branches of this function must be written in the far form. */
	words = a64_function_words(func);
	large = words > A64_NEAR_WORD_LIMIT;
	large_tbz = words > A64_TBZ_WORD_LIMIT;
	far_serial = 0;
	block_count = cg_block_count(func);

	/* Writes each block in order. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = cg_block_at(func, block_number);

		/* Every block has a label, the first one included. */
		a64_emit_block_label(func, module, block_number, out);
		zc_buf_puts(out, ":\n");

		/* Writes the block's instructions. */
		inst_count = cg_inst_count(block);
		inst_number = 0;
		while (inst_number < inst_count) {
			inst = cg_inst_at(block, inst_number);

			/* A table jump writes its table and takes the entries that follow it with it. */
			if (inst->opcode == A64_JMP_TABLE) {
				a64_emit_jump_table(func, module, block, inst_number, out);
				inst_number++;

				/* The table's entries, which the jump has written, are skipped. */
				while (inst_number < inst_count) {
					entry = cg_inst_at(block, inst_number);
					if (entry->opcode != A64_JT_TARGET)
						break;

					inst_number++;
				}

				continue;
			}

			/* A conditional branch to the next block, before a branch elsewhere, becomes the opposite conditional branch to that place. */
			if (inst_number + 2 == inst_count) {
				next = cg_inst_at(block, inst_number + 1);
				if (next->opcode == A64_B && next->op[0].kind == CG_OPD_BLOCK &&
				    a64_invert_branch(func, inst, block_number + 1, next->op[0].u.block, &inverted)) {
					if (a64_branch_needs_far(inverted.opcode, large, large_tbz)) {
						a64_emit_far_conditional(func, module, &inverted, far_serial, out);
						far_serial++;
					} else {
						a64_emit_inst(func, module, &inverted, out);
					}

					inst_number += 2;
					continue;
				}
			}

			/* A jump that ends the block, to the block that follows, falls through. */
			if (inst->opcode == A64_B && inst_number + 1 == inst_count && inst->op[0].kind == CG_OPD_BLOCK && inst->op[0].u.block == block_number + 1) {
				inst_number++;
				continue;
			}

			/* In a large function a conditional branch becomes an inverted branch around an unconditional one. */
			if (a64_branch_needs_far(inst->opcode, large, large_tbz)) {
				a64_emit_far_conditional(func, module, inst, far_serial, out);
				far_serial++;
				inst_number++;
				continue;
			}

			a64_emit_inst(func, module, inst, out);
			inst_number++;
		}
	}
}

/*
 * Returns the name of a register accessed with size bytes.
 *
 * Hardware number 31 is the stack pointer or the zero register by the form of the instruction, so they are separate registers here.
 */
const char *
a64_register_name(
	cg_reg reg,
	unsigned size)
{
	/* A general register is a w or an x register. */
	if (reg >= A64_X0 && reg <= A64_X30) {
		if (size == 4)
			return a64_gpr_names[reg - A64_X0][0];

		if (size == 8)
			return a64_gpr_names[reg - A64_X0][1];
	}

	/* A V register is an s, d or q register. */
	if (reg >= A64_V0 && reg <= A64_V31) {
		if (size == 4)
			return a64_fpr_names[reg - A64_V0][0];

		if (size == 8)
			return a64_fpr_names[reg - A64_V0][1];

		if (size == 16)
			return a64_fpr_names[reg - A64_V0][2];
	}

	/* The stack pointer and the zero register. */
	if (reg == A64_SP) {
		if (size == 4)
			return "wsp";

		if (size == 8)
			return "sp";
	}

	if (reg == A64_XZR) {
		if (size == 4)
			return "wzr";

		if (size == 8)
			return "xzr";
	}

	/* No other register or size has a name. */
	zc_internal_error(__FILE__, __LINE__, "register name for an unknown register or size");
	return NULL;
}

/* Returns the module symbol index of the function being written. */
static uint32_t
a64_function_symbol(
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

/* Writes a register by the size it is accessed with. */
static void
a64_emit_register(
	cg_reg reg,
	unsigned size,
	struct zc_buf *out)
{
	const char *name;

	/* Names the register. */
	name = a64_register_name(reg, size);
	zc_buf_puts(out, name);
}

/* Writes an immediate: a hash and the signed decimal value. */
static void
a64_emit_immediate(
	int64_t value,
	struct zc_buf *out)
{
	/* The assembler reads a negative value with its minus sign. */
	zc_buf_printf(out, "#%ld", (long)value);
}

/* Writes the start of an instruction line: a tab, the mnemonic and a tab. */
static void
a64_emit_start(
	const char *mnemonic,
	struct zc_buf *out)
{
	/* The two tabs separate the mnemonic from the label column and from its operands. */
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, mnemonic);
	zc_buf_putc(out, '\t');
}

/* Writes the name of a block label. */
static void
a64_emit_block_label(
	const struct cg_func *func,
	const struct ir_module *module,
	uint32_t block,
	struct zc_buf *out)
{
	uint32_t symbol;

	/* The label is the shared form, so that every target names blocks alike. */
	symbol = a64_function_symbol(func, module);
	cg_emit_block_label(module, symbol, block, out);
}

/* Writes a symbol with its modifier and addend: ":lo12:name+8". */
static void
a64_emit_symbol(
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend,
	const char *modifier,
	struct zc_buf *out)
{
	/* The modifier, then the name. */
	zc_buf_puts(out, modifier);
	cg_emit_symbol_name(module, symbol, out);

	/* A positive addend is written with a plus; a negative one carries its own minus. */
	if (addend > 0)
		zc_buf_printf(out, "+%ld", (long)addend);
	else if (addend < 0)
		zc_buf_printf(out, "%ld", (long)addend);
}

/*
 * Writes a memory operand: [base], [base, #disp] or [base, index{, lsl #n}].
 *
 * A slot or a symbol must have been resolved before the text is written.
 */
static void
a64_emit_memory(
	const struct cg_mem *mem,
	struct zc_buf *out)
{
	unsigned shift;
	unsigned scale;

	/* A reference that is not a register and a displacement cannot be written. */
	if (mem->slot >= 0 || mem->symbol != 0)
		zc_internal_error(__FILE__, __LINE__, "memory operand that is not resolved");

	zc_buf_putc(out, '[');
	a64_emit_register(mem->base, 8, out);

	/* A register offset, shifted by the log of the scale and optionally sign/zero extended from 32 bits. */
	if (mem->index != CG_REG_NONE) {
		shift = 0;
		scale = mem->scale;
		while (scale > 1) {
			scale >>= 1;
			shift++;
		}

		zc_buf_puts(out, ", ");
		if (mem->extend == CG_MEM_EXT_SXTW || mem->extend == CG_MEM_EXT_UXTW) {
			a64_emit_register(mem->index, 4, out);
			zc_buf_puts(out, mem->extend == CG_MEM_EXT_SXTW ? ", sxtw" : ", uxtw");
			if (shift != 0)
				zc_buf_printf(out, " #%u", shift);
		} else {
			a64_emit_register(mem->index, 8, out);
			if (shift != 0)
				zc_buf_printf(out, ", lsl #%u", shift);
		}
	} else if (mem->disp != 0) {
		zc_buf_puts(out, ", ");
		a64_emit_immediate(mem->disp, out);
	}

	zc_buf_putc(out, ']');
}

/* Writes one operand: a register, an immediate, a memory form, a symbol or a block label. */
static void
a64_emit_operand(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_operand *operand,
	struct zc_buf *out)
{
	/* Writes the operand by its kind. */
	switch (operand->kind) {
	case CG_OPD_REG:
		a64_emit_register(operand->u.reg, operand->size, out);
		break;

	case CG_OPD_IMM:
		a64_emit_immediate(operand->u.imm, out);
		break;

	case CG_OPD_MEM:
		a64_emit_memory(&operand->u.mem, out);
		break;

	case CG_OPD_SYM:
		a64_emit_symbol(module, operand->u.sym.symbol, operand->u.sym.addend, "", out);
		break;

	case CG_OPD_BLOCK:
		a64_emit_block_label(func, module, operand->u.block, out);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that cannot be written");
		break;
	}
}

/* Tells whether a displacement is a multiple of the access size within the 12-bit scaled range. */
static int
a64_scaled_fits(
	int64_t disp,
	unsigned size)
{
	/* The scaled form holds an unsigned count of the access size. */
	if (disp < 0)
		return 0;

	if ((disp % (int64_t)size) != 0)
		return 0;

	if ((disp / (int64_t)size) > 4095)
		return 0;

	/* Succeeded: the scaled form can hold it. */
	return 1;
}

/*
 * Returns the mnemonic of an instruction.
 *
 * A load or store is the scaled form when its displacement fits that form and the unscaled form otherwise, because the assembler of this tool set does not choose between them.
 *
 * Values referenced: [ARMARM] LDR, LDRB, LDRH, LDRSB, LDRSH, LDRSW and STR, STRB, STRH (immediate, unsigned offset) and LDUR, LDURB, LDURH, LDURSB, LDURSH, LDURSW and STUR, STURB, STURH (unscaled offset).
 */
static const char *
a64_mnemonic(
	const struct cg_inst *inst)
{
	const struct cg_operand *memory;
	unsigned size;
	int scaled;
	int signed_load;

	/* Picks the mnemonic by the opcode. */
	switch (inst->opcode) {
	case A64_MOV:
	case A64_MOV_FROM_SP:
	case A64_MOV_TO_SP:
	case A64_UXTW:
		return "mov";

	case A64_MOVZ:
		return "movz";

	case A64_MOVN:
		return "movn";

	case A64_MOVK:
		return "movk";

	case A64_ORR_IMM_ZR:
	case A64_ORR:
		return "orr";

	case A64_ADD:
	case A64_ADD_LO12:
	case A64_TLS_LE:
		return "add";

	case A64_SUB:
	case A64_SUB_SP:
		return "sub";

	case A64_AND:
		return "and";

	case A64_EOR:
		return "eor";

	case A64_MVN:
		return "mvn";

	case A64_NEG:
		return "neg";

	case A64_MUL:
		return "mul";

	case A64_UMULH:
		return "umulh";

	case A64_SMULH:
		return "smulh";

	case A64_SDIV:
		return "sdiv";

	case A64_UDIV:
		return "udiv";

	case A64_LSL:
		return "lsl";

	case A64_LSR:
		return "lsr";

	case A64_ASR:
		return "asr";

	case A64_ROR:
		if (inst->op[2].kind == CG_OPD_REG)
			return "rorv";

		return "ror";

	case A64_SXTB:
		return "sxtb";

	case A64_SXTH:
		return "sxth";

	case A64_SXTW:
		return "sxtw";

	case A64_UXTB:
		return "uxtb";

	case A64_UXTH:
		return "uxth";

	case A64_CMP:
		/* A negative immediate is compared by adding its magnitude. */
		if (inst->op[1].kind == CG_OPD_IMM && inst->op[1].u.imm < 0)
			return "cmn";

		return "cmp";

	case A64_CSET:
		return "cset";

	case A64_REV16:
		return "rev16";

	case A64_REV:
		return "rev";

	case A64_ADRP:
		return "adrp";

	case A64_LDR_GOT:
		return "ldr";

	case A64_B:
		return "b";

	case A64_BCOND:
		return a64_branch_names[inst->op[0].u.imm];

	case A64_CBZ:
		return "cbz";

	case A64_CBNZ:
		return "cbnz";

	case A64_TBZ:
		return "tbz";

	case A64_TBNZ:
		return "tbnz";

	case A64_BL:
		if (inst->op[0].kind == CG_OPD_REG)
			return "blr";

		return "bl";

	case A64_RET:
		return "ret";

	case A64_LDP:
		return "ldp";

	case A64_STP:
		return "stp";

	case A64_FMOV:
	case A64_FMOV_TO_GPR:
	case A64_FMOV_FROM_GPR:
	case A64_FMOV_ZERO:
		return "fmov";

	case A64_FADD:
		return "fadd";

	case A64_FSUB:
		return "fsub";

	case A64_FMUL:
		return "fmul";

	case A64_FDIV:
		return "fdiv";

	case A64_FNEG:
		return "fneg";

	case A64_FCMP:
		return "fcmp";

	case A64_SCVTF:
		return "scvtf";

	case A64_UCVTF:
		return "ucvtf";

	case A64_FCVTZS:
		return "fcvtzs";

	case A64_FCVTZU:
		return "fcvtzu";

	case A64_FCVT:
		return "fcvt";

	case A64_DMB:
		return "dmb";

	case A64_TRAP:
		return "brk";

	case A64_MRS_TP:
		return "mrs";

	case A64_TLS_IE:
		return "adrp";

	case A64_LDR:
	case A64_STR:
	case A64_LDR_FP:
	case A64_STR_FP:
	case A64_LDAR:
	case A64_STLR:
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "instruction without a mnemonic");
		break;
	}

	/* A load or store is named by its access size and by the form of its displacement. */
	memory = &inst->op[1];
	size = memory->size;
	scaled = 1;
	if (memory->u.mem.index == CG_REG_NONE)
		scaled = a64_scaled_fits(memory->u.mem.disp, size);

	/* An acquire load and a release store have no displacement and no unscaled form. */
	if (inst->opcode == A64_LDAR) {
		if (size == 1)
			return "ldarb";

		if (size == 2)
			return "ldarh";

		return "ldar";
	}

	if (inst->opcode == A64_STLR) {
		if (size == 1)
			return "stlrb";

		if (size == 2)
			return "stlrh";

		return "stlr";
	}

	/* A load into a general register may extend its value. */
	signed_load = inst->opcode == A64_LDR && inst->operand_count == 3;
	if (inst->opcode == A64_LDR || inst->opcode == A64_LDR_FP) {
		if (signed_load) {
			if (size == 1)
				return scaled ? "ldrsb" : "ldursb";

			if (size == 2)
				return scaled ? "ldrsh" : "ldursh";

			return scaled ? "ldrsw" : "ldursw";
		}

		if (size == 1)
			return scaled ? "ldrb" : "ldurb";

		if (size == 2)
			return scaled ? "ldrh" : "ldurh";

		return scaled ? "ldr" : "ldur";
	}

	/* A store. */
	if (size == 1)
		return scaled ? "strb" : "sturb";

	if (size == 2)
		return scaled ? "strh" : "sturh";

	return scaled ? "str" : "stur";
}

/* Writes ADD/SUB/AND/ORR/EOR with a shifted or extended second register operand. */
static void
a64_emit_shifted_alu(
	const struct cg_inst *inst,
	const char *mnemonic,
	struct zc_buf *out)
{
	a64_emit_start(mnemonic, out);
	a64_emit_register(inst->op[0].u.reg, inst->op[0].size, out);
	zc_buf_puts(out, ", ");
	a64_emit_register(inst->op[1].u.reg, inst->op[1].size, out);
	zc_buf_puts(out, ", ");
	a64_emit_register(inst->op[2].u.reg, inst->op[2].size, out);

	if (inst->op[3].size == CG_MEM_EXT_SXTW) {
		zc_buf_puts(out, ", sxtw");
		if (inst->op[3].u.imm != 0)
			zc_buf_printf(out, " #%ld", (long)inst->op[3].u.imm);
	} else if (inst->op[3].size == CG_MEM_EXT_UXTW) {
		zc_buf_puts(out, ", uxtw");
		if (inst->op[3].u.imm != 0)
			zc_buf_printf(out, " #%ld", (long)inst->op[3].u.imm);
	} else if (inst->op[3].u.imm != 0) {
		zc_buf_printf(out, ", lsl #%ld", (long)inst->op[3].u.imm);
	}

	zc_buf_putc(out, '\n');
}

/* Writes the operands of an instruction as they are, separated by commas. */
static void
a64_emit_generic(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	const char *mnemonic,
	struct zc_buf *out)
{
	unsigned number;

	/* The mnemonic, then each operand in written order. */
	a64_emit_start(mnemonic, out);
	for (number = 0;
	     number < inst->operand_count;
	     number++) {
		if (number != 0)
			zc_buf_puts(out, ", ");

		a64_emit_operand(func, module, &inst->op[number], out);
	}

	zc_buf_putc(out, '\n');
}

/* Writes a movz, movn or movk: the immediate, and its shift when it is not zero. */
static void
a64_emit_move_wide(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	const char *mnemonic,
	struct zc_buf *out)
{
	/* The register and the 16-bit immediate. */
	a64_emit_start(mnemonic, out);
	a64_emit_operand(func, module, &inst->op[0], out);
	zc_buf_puts(out, ", ");
	a64_emit_operand(func, module, &inst->op[1], out);

	/* A shift of zero is not written. */
	if (inst->op[2].u.imm != 0) {
		zc_buf_puts(out, ", lsl ");
		a64_emit_immediate(inst->op[2].u.imm, out);
	}

	zc_buf_putc(out, '\n');
}

/*
 * Writes an extension: the result register by its size, the source always as a w register.
 *
 * An unsigned extension and the 32-to-64 bit zero extension are written with a w result, since a write to a w register clears the upper half.
 */
static void
a64_emit_extend(
	const struct cg_inst *inst,
	const char *mnemonic,
	struct zc_buf *out)
{
	unsigned result_size;

	/* The unsigned forms write a w register. */
	result_size = inst->op[0].size;
	if (inst->opcode == A64_UXTB || inst->opcode == A64_UXTH || inst->opcode == A64_UXTW)
		result_size = 4;

	a64_emit_start(mnemonic, out);
	a64_emit_register(inst->op[0].u.reg, result_size, out);
	zc_buf_puts(out, ", ");
	a64_emit_register(inst->op[1].u.reg, 4, out);
	zc_buf_putc(out, '\n');
}

/* Writes a compare; a negative immediate is written as the magnitude of a cmn. */
static void
a64_emit_compare(
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const char *mnemonic;

	/* The register, then the register or the immediate. */
	mnemonic = a64_mnemonic(inst);
	a64_emit_start(mnemonic, out);
	a64_emit_register(inst->op[0].u.reg, inst->op[0].size, out);
	zc_buf_puts(out, ", ");
	if (inst->op[1].kind == CG_OPD_IMM) {
		if (inst->op[1].u.imm < 0)
			a64_emit_immediate(-inst->op[1].u.imm, out);
		else
			a64_emit_immediate(inst->op[1].u.imm, out);
	} else {
		a64_emit_register(inst->op[1].u.reg, inst->op[1].size, out);
	}

	zc_buf_putc(out, '\n');
}

/* Writes a load or a store: the register and the memory operand. */
static void
a64_emit_access(
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const char *mnemonic;

	/* The mnemonic depends on the access size and the displacement. */
	mnemonic = a64_mnemonic(inst);
	a64_emit_start(mnemonic, out);
	a64_emit_register(inst->op[0].u.reg, inst->op[0].size, out);
	zc_buf_puts(out, ", ");
	a64_emit_memory(&inst->op[1].u.mem, out);
	zc_buf_putc(out, '\n');
}

/* Writes the two instructions of an address from a symbol: adrp, then the add or the load of the low part. */
static void
a64_emit_address_pair(
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const struct cg_operand *symbol;
	const char *modifier;

	/* Only the part of the address pair this instruction stands for is written. */
	if (inst->opcode == A64_ADRP) {
		symbol = &inst->op[1];
		modifier = "";
		if (symbol->u.sym.ref == CG_REF_GOT)
			modifier = ":got:";

		a64_emit_start("adrp", out);
		a64_emit_register(inst->op[0].u.reg, 8, out);
		zc_buf_puts(out, ", ");
		a64_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, modifier, out);
		zc_buf_putc(out, '\n');
		return;
	}

	symbol = &inst->op[2];
	if (inst->opcode == A64_ADD_LO12) {
		a64_emit_start("add", out);
		a64_emit_register(inst->op[0].u.reg, 8, out);
		zc_buf_puts(out, ", ");
		a64_emit_register(inst->op[1].u.reg, 8, out);
		zc_buf_puts(out, ", ");
		a64_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, ":lo12:", out);
		zc_buf_putc(out, '\n');
		return;
	}

	/* The load of the address from the symbol's GOT slot. */
	a64_emit_start("ldr", out);
	a64_emit_register(inst->op[0].u.reg, 8, out);
	zc_buf_puts(out, ", [");
	a64_emit_register(inst->op[1].u.reg, 8, out);
	zc_buf_puts(out, ", ");
	a64_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, ":got_lo12:", out);
	zc_buf_puts(out, "]\n");
}

/*
 * Writes the memory barrier of a DMB: option 0 is the inner-shareable full barrier, 1 its load form and 2 its store form.
 *
 * Values referenced: [ARMARM] DMB: the options ISH, ISHLD and ISHST.
 */
static void
a64_emit_barrier(
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	/* Names the barrier option. */
	if (inst->op[0].u.imm == 1)
		zc_buf_puts(out, "\tdmb\tishld\n");
	else if (inst->op[0].u.imm == 2)
		zc_buf_puts(out, "\tdmb\tishst\n");
	else
		zc_buf_puts(out, "\tdmb\tish\n");
}

/* Writes the thread pointer forms that are one or two plain lines: the read of tpidr_el0 and the local-exec and initial-exec addresses. */
static void
a64_emit_thread_pointer_forms(
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const struct cg_operand *symbol;

	/* The thread pointer register. */
	if (inst->opcode == A64_MRS_TP) {
		a64_emit_start("mrs", out);
		a64_emit_register(inst->op[0].u.reg, 8, out);
		zc_buf_puts(out, ", tpidr_el0\n");
		return;
	}

	/* The local-exec address: the high and the low twelve bits of the offset from the thread pointer. */
	if (inst->opcode == A64_TLS_LE) {
		symbol = &inst->op[2];
		a64_emit_start("add", out);
		a64_emit_register(inst->op[0].u.reg, 8, out);
		zc_buf_puts(out, ", ");
		a64_emit_register(inst->op[1].u.reg, 8, out);
		zc_buf_puts(out, ", #");
		a64_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, ":tprel_hi12:", out);
		zc_buf_puts(out, ", lsl #12\n");

		a64_emit_start("add", out);
		a64_emit_register(inst->op[0].u.reg, 8, out);
		zc_buf_puts(out, ", ");
		a64_emit_register(inst->op[0].u.reg, 8, out);
		zc_buf_puts(out, ", #");
		a64_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, ":tprel_lo12_nc:", out);
		zc_buf_putc(out, '\n');
		return;
	}

	/* The initial-exec address: the offset is loaded from a GOT slot. */
	symbol = &inst->op[1];
	a64_emit_start("adrp", out);
	a64_emit_register(inst->op[0].u.reg, 8, out);
	zc_buf_puts(out, ", ");
	a64_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, ":gottprel:", out);
	zc_buf_putc(out, '\n');

	a64_emit_start("ldr", out);
	a64_emit_register(inst->op[0].u.reg, 8, out);
	zc_buf_puts(out, ", [");
	a64_emit_register(inst->op[0].u.reg, 8, out);
	zc_buf_puts(out, ", #");
	a64_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, ":gottprel_lo12:", out);
	zc_buf_puts(out, "]\n");
}

/* Writes one instruction line. */
static void
a64_emit_inst(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const char *mnemonic;

	/* The jump table's entries and the pseudo instructions of the frame are never written here. */
	if (inst->opcode == A64_JT_TARGET || inst->opcode == A64_ALLOCA_ADDR || inst->opcode == A64_JMP_TABLE)
		zc_internal_error(__FILE__, __LINE__, "instruction that has no text of its own");

	/* Writes the instruction by its opcode. */
	switch (inst->opcode) {
	case A64_MOVZ:
	case A64_MOVN:
	case A64_MOVK:
		mnemonic = a64_mnemonic(inst);
		a64_emit_move_wide(func, module, inst, mnemonic, out);
		break;

	case A64_ORR_IMM_ZR:
		/* The zero register is the first source, in the size of the result. */
		a64_emit_start("orr", out);
		a64_emit_register(inst->op[0].u.reg, inst->op[0].size, out);
		zc_buf_puts(out, ", ");
		if (inst->op[0].size == 4)
			zc_buf_puts(out, "wzr");
		else
			zc_buf_puts(out, "xzr");

		zc_buf_puts(out, ", ");
		a64_emit_immediate(inst->op[1].u.imm, out);
		zc_buf_putc(out, '\n');
		break;

	case A64_SXTB:
	case A64_SXTH:
	case A64_SXTW:
	case A64_UXTB:
	case A64_UXTH:
	case A64_UXTW:
		mnemonic = a64_mnemonic(inst);
		a64_emit_extend(inst, mnemonic, out);
		break;

	case A64_CMP:
		a64_emit_compare(inst, out);
		break;

	case A64_CSET:
		a64_emit_start("cset", out);
		a64_emit_register(inst->op[0].u.reg, inst->op[0].size, out);
		zc_buf_puts(out, ", ");
		zc_buf_puts(out, a64_condition_names[inst->op[1].u.imm]);
		zc_buf_putc(out, '\n');
		break;

	case A64_ADRP:
	case A64_ADD_LO12:
	case A64_LDR_GOT:
		a64_emit_address_pair(module, inst, out);
		break;

	case A64_LDR:
	case A64_STR:
	case A64_LDR_FP:
	case A64_STR_FP:
	case A64_LDAR:
	case A64_STLR:
		a64_emit_access(inst, out);
		break;

	case A64_BCOND:
		mnemonic = a64_mnemonic(inst);
		a64_emit_start(mnemonic, out);
		a64_emit_block_label(func, module, inst->op[1].u.block, out);
		zc_buf_putc(out, '\n');
		break;

	case A64_BL:
		/* The packed register masks that follow the callee describe the call to the allocator and are not text. */
		mnemonic = a64_mnemonic(inst);
		a64_emit_start(mnemonic, out);
		a64_emit_operand(func, module, &inst->op[0], out);
		zc_buf_putc(out, '\n');
		break;

	case A64_RET:
		zc_buf_puts(out, "\tret\n");
		break;

	case A64_SUB_SP:
		a64_emit_start("sub", out);
		zc_buf_puts(out, "sp, sp, ");
		a64_emit_register(inst->op[0].u.reg, 8, out);
		zc_buf_putc(out, '\n');
		break;

	case A64_MOV_FROM_SP:
		a64_emit_start("mov", out);
		a64_emit_register(inst->op[0].u.reg, 8, out);
		zc_buf_puts(out, ", sp\n");
		break;

	case A64_MOV_TO_SP:
		a64_emit_start("mov", out);
		zc_buf_puts(out, "sp, ");
		a64_emit_register(inst->op[0].u.reg, 8, out);
		zc_buf_putc(out, '\n');
		break;

	case A64_FMOV_ZERO:
		a64_emit_start("fmov", out);
		a64_emit_register(inst->op[0].u.reg, inst->op[0].size, out);
		if (inst->op[0].size == 4)
			zc_buf_puts(out, ", wzr\n");
		else
			zc_buf_puts(out, ", xzr\n");
		break;

	case A64_DMB:
		a64_emit_barrier(inst, out);
		break;

	case A64_TRAP:
		zc_buf_puts(out, "\tbrk\t#1\n");
		break;

	case A64_MRS_TP:
	case A64_TLS_LE:
	case A64_TLS_IE:
		a64_emit_thread_pointer_forms(module, inst, out);
		break;

	case A64_ATOMIC_RMW_LOOP:
		a64_emit_atomic_rmw_loop(inst, 0, out);
		break;

	case A64_CMPXCHG_LOOP:
		a64_emit_cmpxchg_loop(inst, 0, out);
		break;

	case A64_TLS_GD:
		a64_emit_tls_gd(module, inst, out);
		break;

	case A64_ASM:
		a64_emit_asm(inst->inline_asm, out);
		break;

	case A64_ADD:
	case A64_SUB:
	case A64_AND:
	case A64_ORR:
	case A64_EOR:
		mnemonic = a64_mnemonic(inst);
		if (inst->operand_count == 4)
			a64_emit_shifted_alu(inst, mnemonic, out);
		else
			a64_emit_generic(func, module, inst, mnemonic, out);
		break;

	default:
		/* The plain forms: the mnemonic and the operands as they are. */
		mnemonic = a64_mnemonic(inst);
		a64_emit_generic(func, module, inst, mnemonic, out);
		break;
	}
}

/*
 * Writes the table jump of a switch and its table.
 *
 * The index register is overwritten, which is allowed because the jump is the last use of it; x15 holds the address of the table.
 *
 * Values referenced: [ARMARM] ADR (a 21-bit byte offset, +-1 MiB), LDRSW (register offset, lsl #2) and BR.
 */
static void
a64_emit_jump_table(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_block *block,
	size_t first,
	struct zc_buf *out)
{
	const struct cg_inst *jump;
	const struct cg_inst *entry;
	uint32_t symbol;
	uint32_t table;
	size_t number;
	size_t count;

	/* The register that holds the index and the number of the table. */
	jump = cg_inst_at(block, (uint32_t)first);
	symbol = a64_function_symbol(func, module);
	table = (uint32_t)jump->op[1].u.imm;

	/* Loads the table's address, the entry the index selects, and jumps to the table plus the entry. */
	zc_buf_puts(out, "\tadr\tx15, ");
	cg_emit_local_label(module, symbol, 'j', table, out);
	zc_buf_putc(out, '\n');

	zc_buf_puts(out, "\tldrsw\t");
	a64_emit_register(jump->op[0].u.reg, 8, out);
	zc_buf_puts(out, ", [x15, ");
	a64_emit_register(jump->op[0].u.reg, 8, out);
	zc_buf_puts(out, ", lsl #2]\n");

	zc_buf_puts(out, "\tadd\tx15, x15, ");
	a64_emit_register(jump->op[0].u.reg, 8, out);
	zc_buf_putc(out, '\n');

	zc_buf_puts(out, "\tbr\tx15\n");

	/* The table: each entry is the distance from the table to a block. */
	cg_emit_local_label(module, symbol, 'j', table, out);
	zc_buf_puts(out, ":\n");

	count = cg_inst_count(block);
	for (number = first + 1;
	     number < count;
	     number++) {
		entry = cg_inst_at(block, (uint32_t)number);
		if (entry->opcode != A64_JT_TARGET)
			break;

		zc_buf_puts(out, "\t.word\t");
		a64_emit_block_label(func, module, entry->op[0].u.block, out);
		zc_buf_putc(out, '-');
		cg_emit_local_label(module, symbol, 'j', table, out);
		zc_buf_putc(out, '\n');
	}
}

/*
 * Writes a conditional branch as an inverted branch around an unconditional one, which reaches 128 MiB.
 *
 * The inverse of a condition is the condition with the lowest bit of its number flipped.
 */
static void
a64_emit_far_conditional(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	unsigned serial,
	struct zc_buf *out)
{
	uint32_t symbol;
	uint32_t target;

	symbol = a64_function_symbol(func, module);

	/* The inverted test, jumping over the unconditional branch. */
	if (inst->opcode == A64_BCOND) {
		zc_buf_printf(out, "\t%s\t", a64_branch_names[inst->op[0].u.imm ^ 1]);
		target = inst->op[1].u.block;
	} else if (inst->opcode == A64_CBZ || inst->opcode == A64_CBNZ) {
		a64_emit_start(inst->opcode == A64_CBZ ? "cbnz" : "cbz", out);
		a64_emit_register(inst->op[0].u.reg, inst->op[0].size, out);
		zc_buf_puts(out, ", ");
		target = inst->op[1].u.block;
	} else {
		a64_emit_start(inst->opcode == A64_TBZ ? "tbnz" : "tbz", out);
		a64_emit_register(inst->op[0].u.reg, inst->op[0].size, out);
		zc_buf_puts(out, ", ");
		a64_emit_immediate(inst->op[1].u.imm, out);
		zc_buf_puts(out, ", ");
		target = inst->op[2].u.block;
	}

	cg_emit_local_label(module, symbol, 'c', serial, out);
	zc_buf_putc(out, '\n');

	/* The unconditional branch to the real target, and the label after it. */
	a64_emit_start("b", out);
	a64_emit_block_label(func, module, target, out);
	zc_buf_putc(out, '\n');

	cg_emit_local_label(module, symbol, 'c', serial, out);
	zc_buf_puts(out, ":\n");
}

/* Returns the number of machine words an instruction is written as, counting the pseudo instructions at their expansions and a conditional branch at its far form. */
static unsigned long
a64_instruction_words(
	const struct cg_inst *inst)
{
	/* The instructions that are written as more than one word. */
	switch (inst->opcode) {
	case A64_BCOND:
	case A64_CBZ:
	case A64_CBNZ:
	case A64_TBZ:
	case A64_TBNZ:
	case A64_TLS_LE:
	case A64_TLS_IE:
		return 2;

	case A64_JMP_TABLE:
	case A64_TLS_GD:
		return 4;

	case A64_ATOMIC_RMW_LOOP:
	case A64_CMPXCHG_LOOP:
		return A64_LOOP_WORDS;

	case A64_ASM:
		return a64_asm_words(inst->inline_asm);

	default:
		break;
	}

	/* Everything else, and each word of a jump table, is one word. */
	return 1;
}

/*
 * Returns an upper bound of the machine words an inline assembly statement is
 * written as: none for an empty text, else eight for each line (a newline or a
 * semicolon starts another one), which is more than any line of an instruction
 * the assembler expands to.  A bound that is too large only makes a function
 * count as large a little early; one that is too small would leave a
 * conditional branch that cannot reach, which the assembler reports.
 */
static unsigned long
a64_asm_words(
	const struct cg_asm *inline_asm)
{
	const char *cursor;
	unsigned long lines;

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
	return lines * 8UL;
}

/* Writes a register operand of an asm statement: a general register by its x name unless the modifier says w, a V register by the modifier or else by the size of the operand. */
static void
a64_emit_asm_register(
	const struct cg_asm_operand *operand,
	char modifier,
	struct zc_buf *out)
{
	unsigned size;

	/* A general register is written as x, or as w when asked. */
	if (operand->reg >= A64_X0 && operand->reg <= A64_X30) {
		size = 8;
		if (modifier == 'w')
			size = 4;

		zc_buf_puts(out, a64_register_name(operand->reg, size));
		return;
	}

	if (operand->reg < A64_V0 || operand->reg > A64_V31)
		zc_internal_error(__FILE__, __LINE__, "asm operand in a register that is neither general nor V");

	/* The b and h names have no table entry. */
	if (modifier == 'b' || modifier == 'h') {
		zc_buf_printf(out, "%c%u", modifier, (unsigned)(operand->reg - A64_V0));
		return;
	}

	size = operand->size;
	if (modifier == 's')
		size = 4;
	else if (modifier == 'd')
		size = 8;
	else if (modifier == 'q')
		size = 16;

	zc_buf_puts(out, a64_register_name(operand->reg, size));
}

/*
 * Writes an inline assembly statement: nothing for an empty text; else a
 * tab, the text (expanded unless basic: %% is one %, and an optional
 * modifier letter and an operand number write that operand: a general
 * register by its x name (w with the modifier w), a V register by its
 * size (or the name the modifier gives), a memory operand as [register], a
 * constant in decimal without a hash) and a newline unless the text already
 * ends with one.
 *
 * Values referenced: GCC 14 manual, gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/
 * Extended-Asm.html (the public user documentation, not code: %% and %N in
 * the template) and "Generic Operand Modifiers" (c: a constant without
 * punctuation).
 */
static void
a64_emit_asm(
	const struct cg_asm *inline_asm,
	struct zc_buf *out)
{
	const char *text;
	const struct cg_asm_operand *operand;
	size_t length;
	size_t position;
	unsigned long number;
	char modifier;
	char last;

	text = inline_asm->text;
	length = strlen(text);

	/* An empty text writes nothing at all. */
	if (length == 0)
		return;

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
		modifier = '\0';
		if (text[position] >= 'a' && text[position] <= 'z') {
			modifier = text[position];
			position++;
		}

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

		/* A register is written by its name. */
		if (operand->kind == CG_ASM_REG) {
			a64_emit_asm_register(operand, modifier, out);
			continue;
		}

		/* A memory operand is the memory its address register holds. */
		if (operand->kind == CG_ASM_MEM) {
			zc_buf_putc(out, '[');
			zc_buf_puts(out, a64_register_name(operand->reg, 8));
			zc_buf_putc(out, ']');
			continue;
		}

		/* A constant is the bare number. */
		zc_buf_printf(out, "%ld", (long)operand->imm);
	}

	/* The statement ends its line. */
	if (last != '\n')
		zc_buf_putc(out, '\n');
}

/* Inverts a conditional branch that jumps to fallthrough_block so it jumps to target_block instead. */
static int
a64_invert_branch(
	const struct cg_func *func,
	const struct cg_inst *inst,
	uint32_t fallthrough_block,
	uint32_t target_block,
	struct cg_inst *inverted)
{
	if (inst->opcode == A64_BCOND) {
		if (inst->op[0].u.imm >= A64_CC_AL)
			return 0;

		if (inst->op[1].kind != CG_OPD_BLOCK || inst->op[1].u.block != fallthrough_block)
			return 0;

		*inverted = *inst;
		inverted->op[0].u.imm = inst->op[0].u.imm ^ 1;
		inverted->op[1] = cg_opd_block(target_block);
		return 1;
	}

	if (inst->opcode == A64_CBZ || inst->opcode == A64_CBNZ) {
		if (inst->opcode == A64_CBNZ && (func->passes & IR_PASS_TEST_BRANCH) == 0)
			return 0;

		if (inst->op[1].kind != CG_OPD_BLOCK || inst->op[1].u.block != fallthrough_block)
			return 0;

		*inverted = *inst;
		inverted->opcode = (inst->opcode == A64_CBZ) ? A64_CBNZ : A64_CBZ;
		inverted->op[1] = cg_opd_block(target_block);
		return 1;
	}

	if (inst->opcode == A64_TBZ || inst->opcode == A64_TBNZ) {
		if (inst->op[2].kind != CG_OPD_BLOCK || inst->op[2].u.block != fallthrough_block)
			return 0;

		*inverted = *inst;
		inverted->opcode = (inst->opcode == A64_TBZ) ? A64_TBNZ : A64_TBZ;
		inverted->op[2] = cg_opd_block(target_block);
		return 1;
	}

	return 0;
}

/* Tells whether a conditional branch opcode requires the two-instruction far form in this function. */
static int
a64_branch_needs_far(
	uint32_t opcode,
	int large,
	int large_tbz)
{
	if (opcode == A64_BCOND || opcode == A64_CBZ || opcode == A64_CBNZ)
		return large;

	if (opcode == A64_TBZ || opcode == A64_TBNZ)
		return large_tbz;

	return 0;
}

/* Returns an upper bound of the machine words a function emits. */
static unsigned long
a64_function_words(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	unsigned long words;
	uint32_t block_number;
	uint32_t inst_number;

	/* Counts the words of the whole function. */
	words = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			words += a64_instruction_words(inst);
		}
	}

	return words;
}

/*
 * Writes the exclusive-load and store loop of an atomic read-modify-write (C11)
 *
 * The first operand carries the operation and, in its size, the width of the access.  The loop reads the address in x9
 * and the operand in x10, leaves the old value in x12, builds the new value in x13 and tells the status of the
 * store in w15.  The labels are numeric, so that every loop of a function can use the same one.
 *
 * Procedure referenced: [ARMARM] LDAXR, LDAXRB, LDAXRH, STLXR, STLXRB, STLXRH and CBNZ (the load-acquire-exclusive
 * and store-release-exclusive pair retries until the store succeeds).
 */
static void
a64_emit_atomic_rmw_loop(
	const struct cg_inst *inst,
	unsigned serial,
	struct zc_buf *out)
{
	const char *suffix;
	const char *operation;
	unsigned width;
	unsigned size;

	ZC_UNUSED_PARAMETER(serial);

	/* A byte and a halfword have their own exclusive forms, and everything up to four bytes works in w registers. */
	size = inst->op[0].size;
	width = 4;
	if (size == 8)
		width = 8;

	suffix = "";
	if (size == 1)
		suffix = "b";
	else if (size == 2)
		suffix = "h";

	/* The operation that makes the new value from the old one in x12 and the operand in x10. */
	switch ((enum ir_rmw_op)inst->op[0].u.imm) {
	case IR_RMW_ADD:
		operation = "add";
		break;

	case IR_RMW_SUB:
		operation = "sub";
		break;

	case IR_RMW_AND:
		operation = "and";
		break;

	case IR_RMW_OR:
		operation = "orr";
		break;

	case IR_RMW_XOR:
		operation = "eor";
		break;

	default:
		operation = NULL;
		break;
	}

	/* The retry label, and the load of the old value. */
	zc_buf_puts(out, "1:\n");
	zc_buf_printf(out, "\tldaxr%s\t", suffix);
	a64_emit_register(A64_X12, width, out);
	zc_buf_puts(out, ", [x9]\n");

	/* An exchange takes the operand as it is. */
	if (operation == NULL) {
		a64_emit_start("mov", out);
		a64_emit_register(A64_X13, width, out);
		zc_buf_puts(out, ", ");
		a64_emit_register(A64_X10, width, out);
		zc_buf_putc(out, '\n');
	} else {
		a64_emit_start(operation, out);
		a64_emit_register(A64_X13, width, out);
		zc_buf_puts(out, ", ");
		a64_emit_register(A64_X12, width, out);
		zc_buf_puts(out, ", ");
		a64_emit_register(A64_X10, width, out);
		zc_buf_putc(out, '\n');
	}

	/* The store of the new value, and the retry when another observer touched the location. */
	zc_buf_printf(out, "\tstlxr%s\t", suffix);
	a64_emit_register(A64_X15, 4, out);
	zc_buf_puts(out, ", ");
	a64_emit_register(A64_X13, width, out);
	zc_buf_puts(out, ", [x9]\n");
	zc_buf_puts(out, "\tcbnz\tw15, 1b\n");
}

/*
 * Writes the loop of a compare-and-exchange (C11)
 *
 * The first operand carries, in its size, the width of the access.  The loop reads the address in x9, the expected
 * value in x10 and the new value in x11, and leaves the old value in x12.  A mismatch leaves the loop through
 * CLREX, which drops the exclusive monitor the load set.
 *
 * Procedure referenced: [ARMARM] LDAXR, STLXR, CBNZ and CLREX; B (an unconditional branch to a numeric label).
 */
static void
a64_emit_cmpxchg_loop(
	const struct cg_inst *inst,
	unsigned serial,
	struct zc_buf *out)
{
	const char *suffix;
	unsigned width;
	unsigned size;

	ZC_UNUSED_PARAMETER(serial);

	/* A byte and a halfword have their own exclusive forms, and everything up to four bytes works in w registers. */
	size = inst->op[0].size;
	width = 4;
	if (size == 8)
		width = 8;

	suffix = "";
	if (size == 1)
		suffix = "b";
	else if (size == 2)
		suffix = "h";

	/* The load of the old value, and the comparison with the expected one. */
	zc_buf_puts(out, "1:\n");
	zc_buf_printf(out, "\tldaxr%s\t", suffix);
	a64_emit_register(A64_X12, width, out);
	zc_buf_puts(out, ", [x9]\n");
	a64_emit_start("cmp", out);
	a64_emit_register(A64_X12, width, out);
	zc_buf_puts(out, ", ");
	a64_emit_register(A64_X10, width, out);
	zc_buf_putc(out, '\n');
	zc_buf_puts(out, "\tb.ne\t2f\n");

	/* The store of the new value, and the retry when it failed. */
	zc_buf_printf(out, "\tstlxr%s\t", suffix);
	a64_emit_register(A64_X15, 4, out);
	zc_buf_puts(out, ", ");
	a64_emit_register(A64_X11, width, out);
	zc_buf_puts(out, ", [x9]\n");
	zc_buf_puts(out, "\tcbnz\tw15, 1b\n");
	zc_buf_puts(out, "\tb\t3f\n");

	/* A mismatch gives up the exclusive monitor. */
	zc_buf_puts(out, "2:\n");
	zc_buf_puts(out, "\tclrex\n");
	zc_buf_puts(out, "3:\n");
}

/*
 * Writes the general-dynamic TLS sequence (C11)
 *
 * The four instructions are exactly the ones the linker recognises: it may rewrite them to the local-exec or the
 * initial-exec form, and the nop is the room for the fourth instruction of that form.  The address of the variable
 * is returned in x0.
 *
 * Procedure referenced: [AAELF64] 2026Q3, "Thread-Local Storage" (the general-dynamic sequence with
 * R_AARCH64_TLSGD_ADR_PAGE21, R_AARCH64_TLSGD_ADD_LO12_NC and a call of __tls_get_addr).
 */
static void
a64_emit_tls_gd(
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const struct cg_operand *symbol;

	symbol = &inst->op[0];

	/* The page of the pair of GOT slots, and the low part of its address. */
	a64_emit_start("adrp", out);
	zc_buf_puts(out, "x0, ");
	a64_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, ":tlsgd:", out);
	zc_buf_putc(out, '\n');
	a64_emit_start("add", out);
	zc_buf_puts(out, "x0, x0, ");
	a64_emit_symbol(module, symbol->u.sym.symbol, symbol->u.sym.addend, ":tlsgd_lo12:", out);
	zc_buf_putc(out, '\n');

	/* The runtime's lookup, and the room for the fourth instruction of the relaxed form. */
	zc_buf_puts(out, "\tbl\t__tls_get_addr\n");
	zc_buf_puts(out, "\tnop\n");
}
