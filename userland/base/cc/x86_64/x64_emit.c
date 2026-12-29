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
 *
 * Every instruction is one line: a tab, the mnemonic, a tab and the operands
 * separated by ", ", the source first and the destination last.  MIR lists the
 * destination first, so the operands are written in the reverse of the MIR
 * order; an operand the instruction takes implicitly (the divisor's partners,
 * the condition of a jump) is left out.
 *
 * Values referenced: [SDM1] Vol.1 3.4.1.1 Table 3-2 (the names of the
 * general registers by operand size), [SDM2] Vol.2 appendix B / the Jcc and
 * SETcc pages (the condition suffixes), the pages of the instructions
 * named in x64_emit_inst (operand order and the size each takes).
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
 * 8 bytes -> 0..3], without the '%'.
 *
 * Values referenced: [SDM1] Vol.1 3.4.1.1 Table 3-2 (with a REX prefix the
 * byte registers of numbers 4 to 7 are spl, bpl, sil and dil).
 */
static const char *const x64_gpr_names[16][4] = {
	{ "al", "ax", "eax", "rax" },
	{ "cl", "cx", "ecx", "rcx" },
	{ "dl", "dx", "edx", "rdx" },
	{ "bl", "bx", "ebx", "rbx" },
	{ "spl", "sp", "esp", "rsp" },
	{ "bpl", "bp", "ebp", "rbp" },
	{ "sil", "si", "esi", "rsi" },
	{ "dil", "di", "edi", "rdi" },
	{ "r8b", "r8w", "r8d", "r8" },
	{ "r9b", "r9w", "r9d", "r9" },
	{ "r10b", "r10w", "r10d", "r10" },
	{ "r11b", "r11w", "r11d", "r11" },
	{ "r12b", "r12w", "r12d", "r12" },
	{ "r13b", "r13w", "r13d", "r13" },
	{ "r14b", "r14w", "r14d", "r14" },
	{ "r15b", "r15w", "r15d", "r15" }
};

/* Names of the XMM registers, without the '%'. */
static const char *const x64_xmm_names[16] = {
	"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
	"xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"
};

/*
 * Condition suffixes by tttn, the number a condition has in the Jcc and SETcc opcodes.
 *
 * Values referenced: [SDM1] Vol.1 appendix B "EFLAGS Condition Codes" (the first name of each pair).
 */
static const char *const x64_condition_names[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"
};

/*
 * The text of the last mnemonic x64_mnemonic built from a base and a suffix.
 *
 * The code generator is one thread, and a caller uses the text before it asks
 * for the next one, so one buffer is enough.  The longest is "lock cmpxchgq".
 */
static char x64_mnemonic_text[24];

static void x64_emit_inst(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static void x64_emit_operand(const struct cg_func *func, const struct ir_module *module, const struct cg_operand *operand, struct zc_buf *out);
static void x64_emit_memory(const struct ir_module *module, const struct cg_mem *mem, struct zc_buf *out);
static void x64_emit_symbol(const struct ir_module *module, uint32_t symbol, int64_t addend, enum cg_sym_ref ref, struct zc_buf *out);
static void x64_emit_jump_table(const struct cg_func *func, const struct ir_module *module, const struct cg_block *block, size_t first, struct zc_buf *out);
static const char *x64_size_suffix(unsigned size);
static const char *x64_x87_suffix(unsigned size);
static const char *x64_join_mnemonic(const char *base, const char *suffix_first, const char *suffix_second);
static void x64_emit_number(struct zc_buf *out, int64_t value);
static void x64_emit_register(struct zc_buf *out, cg_reg reg, unsigned size);
static void x64_emit_reversed(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static int x64_jumps_to(const struct cg_inst *inst, uint32_t target);
static void x64_emit_tls_call(const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);

/*
 * Writes one function's body as AT&T assembly: block labels, instructions and jump tables.
 *
 * Every block gets a label, the entry block too.  A table jump is followed in
 * its block by the entries of its table, which are written with it as data.
 * A jump to the block that follows is left out, and a block that ends in a
 * conditional jump to the block that follows and a jump elsewhere ends in
 * the opposite conditional jump instead (the condition codes come in pairs
 * that differ in their lowest bit).
 */
void
x64_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_inst *next;
	struct cg_inst inverted;
	uint32_t func_symbol;
	uint32_t block_number;
	uint32_t inst_number;

	/* The labels are numbered by the symbol of the function. */
	func_symbol = ir_symbol_find(module, func->name);
	if (func_symbol == IR_NONE)
		zc_internal_error(__FILE__, __LINE__, "function without a symbol");

	/* Writes each block: its label, then its instructions. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		cg_emit_block_label(module, func_symbol, block_number, out);
		zc_buf_puts(out, ":\n");

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);

			/* A table jump writes its table, which takes the table entries that follow it. */
			if (inst->opcode == X64_JMP_TABLE) {
				x64_emit_jump_table(func, module, block, inst_number, out);
				while (inst_number + 1 < cg_inst_count(block) && cg_inst_at(block, inst_number + 1)->opcode == X64_JT_TARGET)
					inst_number++;

				continue;
			}

			/* A jump to the block that follows, at the end of its block, falls through. */
			if (inst->opcode == X64_JMP && inst_number + 1 == cg_inst_count(block) && x64_jumps_to(inst, block_number + 1))
				continue;

			/* A conditional jump to the block that follows, before a jump elsewhere, becomes the opposite conditional jump to that place. */
			if (inst->opcode == X64_JCC && inst_number + 2 == cg_inst_count(block) && x64_jumps_to(inst, block_number + 1)) {
				next = cg_inst_at(block, inst_number + 1);
				if (next->opcode == X64_JMP && next->op[0].kind == CG_OPD_BLOCK) {
					inverted = *inst;
					inverted.op[0].u.imm = (int64_t)(((unsigned)inst->op[0].u.imm & 15U) ^ 1U);
					inverted.op[1] = next->op[0];
					x64_emit_inst(func, module, &inverted, out);
					inst_number++;
					continue;
				}
			}

			x64_emit_inst(func, module, inst, out);
		}
	}
}

/*
 * Tells whether inst is a direct jump, conditional or not, to the block numbered target.
 */
static int
x64_jumps_to(
	const struct cg_inst *inst,
	uint32_t target)
{
	const struct cg_operand *operand;

	/* The block is the only operand of a jump and the second of a conditional jump. */
	if (inst->opcode == X64_JMP)
		operand = &inst->op[0];
	else if (inst->opcode == X64_JCC)
		operand = &inst->op[1];
	else
		return 0;

	/* An indirect jump has no block. */
	if (operand->kind != CG_OPD_BLOCK)
		return 0;

	/* Succeeded: the jump goes to the block or elsewhere. */
	return operand->u.block == target;
}

/*
 * Returns the AT&T name of a register accessed with size bytes, without '%'.
 *
 * A general register has the name of its 1, 2, 4 or 8 byte part.  A vector
 * register has one name whatever the size read from it, 4, 8 or 16.
 */
const char *
x64_register_name(
	cg_reg reg,
	unsigned size)
{
	unsigned size_index;

	/* A vector register is named the same for a float, a double or a whole register. */
	if (reg >= X64_XMM0 && reg <= X64_XMM15) {
		if (size != 4 && size != 8 && size != 16)
			zc_internal_error(__FILE__, __LINE__, "vector register accessed with an unknown size");

		return x64_xmm_names[reg - X64_XMM0];
	}

	/* Only the sixteen general registers are left; a virtual register or rip has no name here. */
	if (reg < X64_RAX || reg > X64_R15)
		zc_internal_error(__FILE__, __LINE__, "register without a name");

	/* The columns of the table are the sizes 1, 2, 4 and 8. */
	switch (size) {
	case 1:
		size_index = 0;
		break;
	case 2:
		size_index = 1;
		break;
	case 4:
		size_index = 2;
		break;
	case 8:
		size_index = 3;
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "general register accessed with an unknown size");
		size_index = 0;
		break;
	}

	/* Succeeded: the name of that part of the register. */
	return x64_gpr_names[reg - X64_RAX][size_index];
}

/*
 * Returns the AT&T mnemonic of an instruction with its size suffix.
 *
 * The size comes from the operand that carries the width of the access.  An
 * instruction that is not one line of assembly (the table jump with its
 * entries, the thread-local call sequence and a stack allocation that frame
 * layout has not resolved) has no mnemonic and gets NULL.  The text is valid
 * until the next call.
 */
const char *
x64_mnemonic(
	const struct cg_inst *inst)
{
	const char *base;
	const char *first;
	const char *second;
	const char *text;
	unsigned condition;

	/*
	 * Picks the name by the opcode.  A fixed name is returned as it is; a
	 * sized one is a base with the suffixes the operands call for.
	 */
	first = NULL;
	second = NULL;
	switch (inst->opcode) {
	case X64_MOV:
		base = "mov";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_MOVABS:
		return "movabsq";
	case X64_MOVSX:
		base = "movs";
		first = x64_size_suffix(inst->op[1].size);
		second = x64_size_suffix(inst->op[0].size);
		break;
	case X64_MOVZX:
		base = "movz";
		first = x64_size_suffix(inst->op[1].size);
		second = x64_size_suffix(inst->op[0].size);
		break;
	case X64_ZEXT32:
		return "movl";
	case X64_ZERO:
		return "xorl";
	case X64_LEA:
		base = "lea";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_ADD:
		base = "add";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_SUB:
		base = "sub";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_AND:
		base = "and";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_OR:
		base = "or";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_XOR:
		base = "xor";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_CMP:
		base = "cmp";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_TEST:
		base = "test";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_IMUL2:
	case X64_IMUL3:
		base = "imul";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_NEG:
		base = "neg";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_NOT:
		base = "not";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_SHL:
		base = "shl";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_SHR:
		base = "shr";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_SAR:
		base = "sar";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_ROL:
		base = "rol";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_CQTO:
		return "cqto";
	case X64_CLTD:
		return "cltd";
	case X64_IDIV:
		base = "idiv";
		first = x64_size_suffix(inst->op[2].size);
		break;
	case X64_DIV:
		base = "div";
		first = x64_size_suffix(inst->op[2].size);
		break;
	case X64_MUL1:
		base = "mul";
		first = x64_size_suffix(inst->op[2].size);
		break;
	case X64_IMUL1:
		base = "imul";
		first = x64_size_suffix(inst->op[2].size);
		break;
	case X64_SETCC:
		condition = (unsigned)inst->op[1].u.imm & 15U;
		base = "set";
		first = x64_condition_names[condition];
		break;
	case X64_JCC:
		condition = (unsigned)inst->op[0].u.imm & 15U;
		base = "j";
		first = x64_condition_names[condition];
		break;
	case X64_JMP:
		return "jmp";
	case X64_CALL:
		return "call";
	case X64_RET:
		return "ret";
	case X64_PUSH:
		return "pushq";
	case X64_POP:
		return "popq";
	case X64_MOVSS:
		return "movss";
	case X64_MOVSD:
		return "movsd";
	case X64_MOVAPS:
		return "movaps";
	case X64_MOVQ_TO_GPR:
	case X64_MOVQ_TO_XMM:
	case X64_FS_BASE:
		return "movq";
	case X64_ADDSS:
		return "addss";
	case X64_ADDSD:
		return "addsd";
	case X64_SUBSS:
		return "subss";
	case X64_SUBSD:
		return "subsd";
	case X64_MULSS:
		return "mulss";
	case X64_MULSD:
		return "mulsd";
	case X64_DIVSS:
		return "divss";
	case X64_DIVSD:
		return "divsd";
	case X64_UCOMISS:
		return "ucomiss";
	case X64_UCOMISD:
		return "ucomisd";
	case X64_XMM_ZERO:
		return "xorps";
	case X64_CVTSI2SS:
		base = "cvtsi2ss";
		first = x64_size_suffix(inst->op[1].size);
		break;
	case X64_CVTSI2SD:
		base = "cvtsi2sd";
		first = x64_size_suffix(inst->op[1].size);
		break;
	case X64_CVTTSS2SI:
		base = "cvttss2si";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_CVTTSD2SI:
		base = "cvttsd2si";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_CVTSS2SD:
		return "cvtss2sd";
	case X64_CVTSD2SS:
		return "cvtsd2ss";
	case X64_FLD:
		base = "fld";
		first = x64_x87_suffix(inst->op[0].size);
		break;
	case X64_FSTP:
		base = "fstp";
		first = x64_x87_suffix(inst->op[0].size);
		break;
	case X64_FILD:
		base = "fild";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_FISTP:
		base = "fistp";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_FARITH:
		/* The operation is the immediate: add, subtract, multiply or divide. */
		switch (inst->op[0].u.imm) {
		case X64_FARITH_ADD:
			return "fadd";
		case X64_FARITH_SUB:
			return "fsub";
		case X64_FARITH_MUL:
			return "fmul";
		case X64_FARITH_DIV:
			return "fdiv";
		default:
			zc_internal_error(__FILE__, __LINE__, "unknown x87 operation");
			return NULL;
		}
	case X64_FCHS:
		return "fchs";
	case X64_FUCOMIP:
		return "fucomip";
	case X64_FPOP:
		return "fstp";
	case X64_FNSTCW:
		return "fnstcw";
	case X64_FLDCW:
		return "fldcw";
	case X64_XCHG:
		base = "xchg";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_LOCK_XADD:
		base = "lock xadd";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_LOCK_CMPXCHG:
		base = "lock cmpxchg";
		first = x64_size_suffix(inst->op[1].size);
		break;
	case X64_LOCK_ADD:
		base = "lock add";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_LOCK_AND:
		base = "lock and";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_LOCK_OR:
		base = "lock or";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_LOCK_XOR:
		base = "lock xor";
		first = x64_size_suffix(inst->op[0].size);
		break;
	case X64_MFENCE:
		return "mfence";
	case X64_UD2:
		return "ud2";
	case X64_JMP_TABLE:
	case X64_JT_TARGET:
	case X64_TLS_GD:
	case X64_ASM:
	case X64_ALLOCA_ADDR:
		return NULL;
	default:
		zc_internal_error(__FILE__, __LINE__, "opcode without a mnemonic");
		return NULL;
	}

	/* Joins the base with its suffixes in the shared text. */
	text = x64_join_mnemonic(base, first, second);

	/* Succeeded: the mnemonic, valid until the next call. */
	return text;
}

/*
 * Writes an inline assembly statement: nothing for an empty text; else a
 * tab, the text (expanded unless basic: %% is one %, and an optional
 * modifier k, q, w, b, h or c and an operand number write that operand)
 * and a newline unless the text already ends with one.  h is the high 8-bit
 * name (%ah); the lowering refuses a register that has none.
 *
 * Values referenced: GCC 14 manual, gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/
 * Extended-Asm.html (the public user documentation, not code: %% and %N
 * in the template, and "x86 Operand Modifiers") (k: the 32-bit name, q: the 64-bit name, w: the 16-bit name,
 * b: the low 8-bit name, h: the high 8-bit name, c: a constant without '$').
 */
void
x64_emit_asm(
	const struct cg_asm *inline_asm,
	struct zc_buf *out)
{
	const char *text;
	const struct cg_asm_operand *operand;
	size_t length;
	size_t position;
	unsigned long number;
	unsigned size;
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
		if (text[position] == 'k' || text[position] == 'q' || text[position] == 'w' || text[position] == 'b' || text[position] == 'h' || text[position] == 'c') {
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

		/* A register is written at the size the modifier names, or at its own size. */
		if (operand->kind == CG_ASM_REG) {
			/* The high byte of ax, cx, dx or bx: the 16-bit name's first letter and "h". */
			if (modifier == 'h') {
				zc_buf_putc(out, '%');
				zc_buf_putc(out, x64_register_name(operand->reg, 2)[0]);
				zc_buf_putc(out, 'h');
				continue;
			}

			size = operand->size;
			if (modifier == 'k')
				size = 4;
			else if (modifier == 'q')
				size = 8;
			else if (modifier == 'w')
				size = 2;
			else if (modifier == 'b')
				size = 1;

			x64_emit_register(out, operand->reg, size);
			continue;
		}

		/* A memory operand is the memory its address register holds. */
		if (operand->kind == CG_ASM_MEM) {
			zc_buf_putc(out, '(');
			x64_emit_register(out, operand->reg, 8);
			zc_buf_putc(out, ')');
			continue;
		}

		/* A constant is written with '$' unless the modifier c asks for the bare number. */
		if (modifier != 'c')
			zc_buf_putc(out, '$');

		x64_emit_number(out, operand->imm);
	}

	/* The statement ends its line. */
	if (last != '\n')
		zc_buf_putc(out, '\n');
}

/* Writes one instruction line. */
static void
x64_emit_inst(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const char *mnemonic;

	/* The jump table and its entries are written together by the body. */
	if (inst->opcode == X64_JT_TARGET || inst->opcode == X64_JMP_TABLE)
		zc_internal_error(__FILE__, __LINE__, "table jump written as a plain instruction");

	/* A stack allocation has to be turned into an address by the frame layout first. */
	if (inst->opcode == X64_ALLOCA_ADDR)
		zc_internal_error(__FILE__, __LINE__, "stack allocation address left after frame layout");

	/* The call that finds a thread-local address is a fixed sequence of several lines. */
	if (inst->opcode == X64_TLS_GD) {
		x64_emit_tls_call(module, inst, out);
		return;
	}

	/* An inline assembly statement is the text its author wrote, with the operands filled in. */
	if (inst->opcode == X64_ASM) {
		x64_emit_asm(inst->inline_asm, out);
		return;
	}

	/* Every other instruction is one line that starts with its mnemonic. */
	mnemonic = x64_mnemonic(inst);
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, mnemonic);

	/* Picks which operands are written and in what order. */
	switch (inst->opcode) {
	case X64_RET:
	case X64_CQTO:
	case X64_CLTD:
	case X64_MFENCE:
	case X64_UD2:
	case X64_FCHS:
		/* These take every operand implicitly. */
		break;

	case X64_ZERO:
	case X64_XMM_ZERO:
		/* The register is both the source and the destination of the exclusive or that clears it. */
		zc_buf_putc(out, '\t');
		x64_emit_operand(func, module, &inst->op[0], out);
		zc_buf_puts(out, ", ");
		x64_emit_operand(func, module, &inst->op[0], out);
		break;

	case X64_SETCC:
	case X64_NEG:
	case X64_NOT:
	case X64_PUSH:
	case X64_POP:
	case X64_JMP:
	case X64_FLD:
	case X64_FSTP:
	case X64_FILD:
	case X64_FISTP:
	case X64_FNSTCW:
	case X64_FLDCW:
		/* One operand: the first. */
		zc_buf_putc(out, '\t');
		x64_emit_operand(func, module, &inst->op[0], out);
		break;

	case X64_JCC:
		/* The condition is in the mnemonic, the target is the second operand. */
		zc_buf_putc(out, '\t');
		x64_emit_operand(func, module, &inst->op[1], out);
		break;

	case X64_IDIV:
	case X64_DIV:
	case X64_MUL1:
	case X64_IMUL1:
		/* rax and rdx are implicit; the register operand is the third operand. */
		zc_buf_putc(out, '\t');
		x64_emit_operand(func, module, &inst->op[2], out);
		break;

	case X64_CALL:
		/* An indirect call is written with a star before the register or memory it goes through. */
		zc_buf_putc(out, '\t');
		if (inst->op[0].kind == CG_OPD_REG || inst->op[0].kind == CG_OPD_MEM)
			zc_buf_putc(out, '*');

		x64_emit_operand(func, module, &inst->op[0], out);
		break;

	case X64_XCHG:
	case X64_LOCK_XADD:
		/* The register is the source and the memory the destination, as MIR already has them. */
		zc_buf_putc(out, '\t');
		x64_emit_operand(func, module, &inst->op[0], out);
		zc_buf_puts(out, ", ");
		x64_emit_operand(func, module, &inst->op[1], out);
		break;

	case X64_LOCK_CMPXCHG:
		/* The expected value in rax is implicit: the new value is the source, the memory the destination. */
		zc_buf_putc(out, '\t');
		x64_emit_operand(func, module, &inst->op[1], out);
		zc_buf_puts(out, ", ");
		x64_emit_operand(func, module, &inst->op[2], out);
		break;

	case X64_FARITH:
		/* st(0) = st(0) op st(1): the register form whose destination is st(0). */
		zc_buf_puts(out, "\t%st(1), %st");
		break;

	case X64_FUCOMIP:
		/* Compares st(0) with st(1) and pops st(0). */
		zc_buf_puts(out, "\t%st(1), %st");
		break;

	case X64_FPOP:
		/* Stores st(0) into itself, which pops it and keeps nothing. */
		zc_buf_puts(out, "\t%st(0)");
		break;

	case X64_FS_BASE:
		/* The first word at the thread pointer holds the thread pointer itself. */
		zc_buf_puts(out, "\t%fs:0, ");
		x64_emit_operand(func, module, &inst->op[0], out);
		break;

	default:
		/* The rest list their operands in the reverse of MIR order. */
		x64_emit_reversed(func, module, inst, out);
		break;
	}

	/* Ends the line. */
	zc_buf_putc(out, '\n');
}

/* Writes the operands of an instruction in the reverse of the MIR order, after a tab. */
static void
x64_emit_reversed(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	unsigned position;

	/* The source operands come first and the destination last. */
	for (position = inst->operand_count;
	     position > 0;
	     position--) {
		if (position == inst->operand_count)
			zc_buf_putc(out, '\t');
		else
			zc_buf_puts(out, ", ");

		x64_emit_operand(func, module, &inst->op[position - 1], out);
	}
}

/* Writes one operand in AT&T form. */
static void
x64_emit_operand(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_operand *operand,
	struct zc_buf *out)
{
	uint32_t func_symbol;

	/* Picks the form by the kind of operand. */
	switch (operand->kind) {
	case CG_OPD_REG:
		x64_emit_register(out, operand->u.reg, operand->size);
		break;

	case CG_OPD_IMM:
		zc_buf_putc(out, '$');
		x64_emit_number(out, operand->u.imm);
		break;

	case CG_OPD_MEM:
		x64_emit_memory(module, &operand->u.mem, out);
		break;

	case CG_OPD_SYM:
		x64_emit_symbol(module, operand->u.sym.symbol, operand->u.sym.addend, operand->u.sym.ref, out);
		break;

	case CG_OPD_BLOCK:
		/* The label of a block is numbered by the symbol of the function that owns it. */
		func_symbol = ir_symbol_find(module, func->name);
		if (func_symbol == IR_NONE)
			zc_internal_error(__FILE__, __LINE__, "function without a symbol");

		cg_emit_block_label(module, func_symbol, operand->u.block, out);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "empty operand written");
		break;
	}
}

/* Writes a memory operand in AT&T form. */
static void
x64_emit_memory(
	const struct ir_module *module,
	const struct cg_mem *mem,
	struct zc_buf *out)
{
	/* A frame slot has to be an rbp offset by now. */
	if (mem->slot >= 0)
		zc_internal_error(__FILE__, __LINE__, "frame slot left after frame layout");

	/* A symbol, with its modifier and the displacement as an addend, is addressed from rip or, for the local-exec thread offset, from a register. */
	if (mem->symbol != 0) {
		x64_emit_symbol(module, mem->symbol, mem->disp, mem->ref, out);

		if (mem->ref == CG_REF_TLS_LE) {
			if (mem->base != CG_REG_NONE) {
				zc_buf_puts(out, "(%");
				zc_buf_puts(out, x64_register_name(mem->base, 8));
				zc_buf_putc(out, ')');
			}
		} else if (mem->ref == CG_REF_PCREL || mem->ref == CG_REF_GOT || mem->ref == CG_REF_TLS_IE) {
			if (mem->base != CG_REG_NONE)
				zc_internal_error(__FILE__, __LINE__, "rip-relative symbol with a base register");

			zc_buf_puts(out, "(%rip)");
		} else {
			zc_internal_error(__FILE__, __LINE__, "symbol memory with a call or general-dynamic reference");
		}

		return;
	}

	/* The displacement is left out when it is zero and a register carries the address. */
	if (mem->disp != 0 || (mem->base == CG_REG_NONE && mem->index == CG_REG_NONE))
		x64_emit_number(out, mem->disp);

	/* A memory operand with no register is an absolute address, written as the displacement alone. */
	if (mem->base == CG_REG_NONE && mem->index == CG_REG_NONE)
		return;

	/* The registers: the base, then the index with its scale. */
	zc_buf_putc(out, '(');
	if (mem->base != CG_REG_NONE) {
		zc_buf_putc(out, '%');
		zc_buf_puts(out, x64_register_name(mem->base, 8));
	}

	if (mem->index != CG_REG_NONE) {
		zc_buf_puts(out, ",%");
		zc_buf_puts(out, x64_register_name(mem->index, 8));
		zc_buf_printf(out, ",%u", mem->scale);
	}

	zc_buf_putc(out, ')');
}

/* Writes a symbol reference with its PLT, GOTPCREL or TLS modifier. */
static void
x64_emit_symbol(
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend,
	enum cg_sym_ref ref,
	struct zc_buf *out)
{
	/* The name of the symbol comes first. */
	cg_emit_symbol_name(module, symbol, out);

	/* Names the relocation the reference needs, which the assembler turns into the right type. */
	switch (ref) {
	case CG_REF_PCREL:
		break;
	case CG_REF_CALL:
		zc_buf_puts(out, "@PLT");
		break;
	case CG_REF_GOT:
		zc_buf_puts(out, "@GOTPCREL");
		break;
	case CG_REF_TLS_LE:
		zc_buf_puts(out, "@tpoff");
		break;
	case CG_REF_TLS_IE:
		zc_buf_puts(out, "@gottpoff");
		break;
	case CG_REF_TLS_GD:
		zc_buf_puts(out, "@tlsgd");
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "unknown symbol reference kind");
		break;
	}

	/* A nonzero addend follows with its sign. */
	if (addend > 0) {
		zc_buf_putc(out, '+');
		x64_emit_number(out, addend);
	} else if (addend < 0) {
		x64_emit_number(out, addend);
	}
}

/* Writes the jump table that follows a table jump. */
static void
x64_emit_jump_table(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_block *block,
	size_t first,
	struct zc_buf *out)
{
	const struct cg_inst *jump;
	const struct cg_inst *entry;
	const char *base_name;
	const char *index_name;
	uint32_t func_symbol;
	uint32_t table_number;
	cg_reg base_reg;
	size_t entry_number;

	/* The table is numbered per function, and its labels per function symbol. */
	jump = cg_inst_at(block, (uint32_t)first);
	table_number = (uint32_t)jump->op[1].u.imm;
	func_symbol = ir_symbol_find(module, func->name);
	if (func_symbol == IR_NONE)
		zc_internal_error(__FILE__, __LINE__, "function without a symbol");

	/*
	 * The address of the table needs a register, and r10 and r11 are the two
	 * the allocator keeps free for reloads.  The jump has already read its
	 * index register, so r11 serves unless the index is in it.
	 */
	base_reg = X64_R11;
	if (jump->op[0].u.reg == X64_R11)
		base_reg = X64_R10;

	base_name = x64_register_name(base_reg, 8);
	index_name = x64_register_name(jump->op[0].u.reg, 8);

	/* Computes the address of the entry: table + entry, where the entry is a signed offset from the table. */
	zc_buf_puts(out, "\tleaq\t");
	cg_emit_local_label(module, func_symbol, 'j', table_number, out);
	zc_buf_printf(out, "(%%rip), %%%s\n", base_name);
	zc_buf_printf(out, "\tmovslq\t(%%%s,%%%s,4), %%%s\n", base_name, index_name, index_name);
	zc_buf_printf(out, "\taddq\t%%%s, %%%s\n", base_name, index_name);
	zc_buf_printf(out, "\tjmp\t*%%%s\n", index_name);

	/* The table: 4-byte entries, each the distance from the table to a block. */
	zc_buf_puts(out, "\t.p2align\t2\n");
	cg_emit_local_label(module, func_symbol, 'j', table_number, out);
	zc_buf_puts(out, ":\n");
	for (entry_number = first + 1;
	     entry_number < cg_inst_count(block);
	     entry_number++) {
		entry = cg_inst_at(block, (uint32_t)entry_number);
		if (entry->opcode != X64_JT_TARGET)
			break;

		zc_buf_puts(out, "\t.long\t");
		cg_emit_block_label(module, func_symbol, entry->op[0].u.block, out);
		zc_buf_putc(out, '-');
		cg_emit_local_label(module, func_symbol, 'j', table_number, out);
		zc_buf_putc(out, '\n');
	}
}

/*
 * Writes the general-dynamic TLS address sequence, which the linker may relax in place.
 *
 * The 16 bytes are the operand-size prefix, a 7-byte lea of the descriptor into
 * rdi, two more prefixes and the 5-byte call; the padding is written as data so
 * that the call stays at the offset the linker looks for.
 */
static void
x64_emit_tls_call(
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	/* The first padding byte, then the load of the argument. */
	zc_buf_puts(out, "\t.byte\t0x66\n");
	zc_buf_puts(out, "\tleaq\t");
	x64_emit_symbol(module, inst->op[0].u.sym.symbol, inst->op[0].u.sym.addend, CG_REF_TLS_GD, out);
	zc_buf_puts(out, "(%rip), %rdi\n");

	/* Two more padding bytes and the REX prefix the call carries. */
	zc_buf_puts(out, "\t.short\t0x6666\n");
	zc_buf_puts(out, "\t.byte\t0x48\n");

	/* The call through the procedure linkage table. */
	zc_buf_puts(out, "\tcall\t__tls_get_addr@PLT\n");
}

/* Returns the AT&T suffix of an operand size. */
static const char *
x64_size_suffix(
	unsigned size)
{
	/* The suffix letters are b, w, l and q for 1, 2, 4 and 8 bytes. */
	switch (size) {
	case 1:
		return "b";
	case 2:
		return "w";
	case 4:
		return "l";
	case 8:
		return "q";
	default:
		zc_internal_error(__FILE__, __LINE__, "operand size has no suffix");
		return NULL;
	}
}

/* Returns the suffix of an x87 memory operand: single, double or extended. */
static const char *
x64_x87_suffix(
	unsigned size)
{
	/* The letters are s, l and t for 4, 8 and 10 bytes. */
	switch (size) {
	case 4:
		return "s";
	case 8:
		return "l";
	case 10:
		return "t";
	default:
		zc_internal_error(__FILE__, __LINE__, "x87 operand size has no suffix");
		return NULL;
	}
}

/* Builds a mnemonic from a base and up to two suffixes in the shared text and returns it. */
static const char *
x64_join_mnemonic(
	const char *base,
	const char *suffix_first,
	const char *suffix_second)
{
	size_t length;

	/* Writes the base, then each suffix that is present. */
	length = strlen(base);
	if (length >= sizeof(x64_mnemonic_text))
		zc_internal_error(__FILE__, __LINE__, "mnemonic too long");

	memcpy(x64_mnemonic_text, base, length);
	x64_mnemonic_text[length] = '\0';
	if (suffix_first != NULL) {
		if (length + strlen(suffix_first) >= sizeof(x64_mnemonic_text))
			zc_internal_error(__FILE__, __LINE__, "mnemonic too long");

		strcat(x64_mnemonic_text, suffix_first);
	}

	if (suffix_second != NULL) {
		if (strlen(x64_mnemonic_text) + strlen(suffix_second) >= sizeof(x64_mnemonic_text))
			zc_internal_error(__FILE__, __LINE__, "mnemonic too long");

		strcat(x64_mnemonic_text, suffix_second);
	}

	/* Succeeded: the shared text, valid until the next call. */
	return x64_mnemonic_text;
}

/* Writes a signed decimal number, which also holds the most negative 64-bit value. */
static void
x64_emit_number(
	struct zc_buf *out,
	int64_t value)
{
	char digits[24];
	uint64_t magnitude;
	unsigned count;

	/* The magnitude of a negative value is taken in unsigned arithmetic so that the most negative one does not overflow. */
	if (value < 0) {
		zc_buf_putc(out, '-');
		magnitude = (uint64_t)0 - (uint64_t)value;
	} else {
		magnitude = (uint64_t)value;
	}

	/* Collects the digits from the lowest up, and writes them back in the right order. */
	count = 0;
	do {
		digits[count] = (char)('0' + (int)(magnitude % 10));
		magnitude = magnitude / 10;
		count++;
	} while (magnitude != 0);

	while (count > 0) {
		count--;
		zc_buf_putc(out, digits[count]);
	}
}

/* Writes a register with its '%' and its name at the access size. */
static void
x64_emit_register(
	struct zc_buf *out,
	cg_reg reg,
	unsigned size)
{
	/* A virtual register that survived allocation is a fault of the allocator. */
	if (reg >= CG_VREG_BASE)
		zc_internal_error(__FILE__, __LINE__, "virtual register left after allocation");

	zc_buf_putc(out, '%');
	zc_buf_puts(out, x64_register_name(reg, size));
}
