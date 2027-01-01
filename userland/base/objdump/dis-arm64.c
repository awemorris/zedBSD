/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arm64 instruction decoder of the zedBSD objdump command: the A64
 * instructions of the integer data processing (immediate and register), of the
 * loads and stores in all their addressing modes, of the branches, the
 * exceptions and the system instructions, and the scalar floating-point
 * instructions.  It writes the spelling the zedBSD assembler reads: the
 * registers x0 to x30, w0 to w30, sp, xzr and wzr, a hash sign before an
 * immediate, and the memory operand in brackets.
 *
 * An instruction of A64 is one 32-bit word in little-endian order, so the
 * decoder reads four bytes or none.  The word is sorted by the bits 28 to 25
 * into the groups of the instruction set description, and each group is read
 * by the diagram of its encoding.  An instruction that has a preferred
 * alias (MOV, CMP, LSL, UBFX, CSET and the others) is written as the alias,
 * because that is what the assembler reads back to the same word.
 *
 * What the decoder does not know (the Advanced SIMD vector instructions, SVE
 * and SME, the atomic memory operations, the memory tagging extension and the
 * unallocated encodings) is written as ".word 0x" and the word, which the
 * assembler reads back to the same four bytes.  Only a cut-off instruction (the
 * section ends before the fourth byte) is refused, so that the caller writes
 * its bytes as data.
 */

#include <stddef.h>
#include <stdint.h>

#include "userland/base/objdump/dis.h"
#include "userland/base/objdump/dis-arm64.h"

/* The number of the stack pointer and of the zero register, which share the number 31. */
#define A64_REG_31		31

/* The values of the size class of a floating-point register: b, h, s, d and q. */
#define A64_SCALAR_B		0
#define A64_SCALAR_H		1
#define A64_SCALAR_S		2
#define A64_SCALAR_D		3
#define A64_SCALAR_Q		4

/*
 * The encodings of the breakpoint and watchpoint registers: op0 2, op1 0, CRn 0
 * and an op2 of 4 to 7, which says the kind; CRm is the number.
 */
#define A64_DEBUG_REGISTER	0x8004U
#define A64_DEBUG_REGISTER_MASK	0xFF84U

/*
 * Where the text of one instruction is built: the caller's buffer, its size and
 * how much of it is written.  A text that does not fit is cut off.
 */
struct a64_text {
	char *data;		/* the caller's buffer */
	size_t size;		/* its size, which may be 0 */
	size_t length;		/* the bytes written, never more than size - 1 */
	unsigned int operands;	/* how many operands are written, to place the commas */
	int has_reference;	/* the target of a branch, or a PC-relative address, is written (last) */
	uint64_t reference;	/* that address */
};

/* The names of the breakpoint and watchpoint registers, by the two low bits of op2. */
static const char *const a64_debug_registers[4] = { "dbgbvr", "dbgbcr", "dbgwvr", "dbgwcr" };

static int a64_decode(const unsigned char *bytes, size_t length, uint64_t address, char *text, size_t text_size, size_t *consumed, struct objdump_reference *reference);
static int a64_decode_word(uint32_t word, uint64_t address, struct a64_text *text);
static int a64_decode_immediate(uint32_t word, uint64_t address, struct a64_text *text);
static int a64_decode_add_subtract_immediate(uint32_t word, struct a64_text *text);
static int a64_decode_logical_immediate(uint32_t word, struct a64_text *text);
static int a64_decode_move_wide(uint32_t word, struct a64_text *text);
static int a64_decode_bitfield(uint32_t word, struct a64_text *text);
static int a64_decode_extract(uint32_t word, struct a64_text *text);
static int a64_decode_branch(uint32_t word, uint64_t address, struct a64_text *text);
static int a64_decode_exception(uint32_t word, struct a64_text *text);
static int a64_decode_system(uint32_t word, struct a64_text *text);
static int a64_decode_hint(uint32_t word, struct a64_text *text);
static int a64_decode_barrier(uint32_t word, struct a64_text *text);
static int a64_decode_state(uint32_t word, struct a64_text *text);
static int a64_decode_system_register(uint32_t word, struct a64_text *text);
static int a64_decode_system_operation(uint32_t word, struct a64_text *text);
static int a64_decode_branch_register(uint32_t word, struct a64_text *text);
static int a64_decode_load_store(uint32_t word, uint64_t address, struct a64_text *text);
static int a64_decode_exclusive(uint32_t word, struct a64_text *text);
static int a64_decode_literal(uint32_t word, uint64_t address, struct a64_text *text);
static int a64_decode_pair(uint32_t word, struct a64_text *text);
static int a64_decode_single(uint32_t word, struct a64_text *text);
static int a64_decode_register(uint32_t word, struct a64_text *text);
static int a64_decode_logical_register(uint32_t word, struct a64_text *text);
static int a64_decode_add_subtract_shifted(uint32_t word, struct a64_text *text);
static int a64_decode_add_subtract_extended(uint32_t word, struct a64_text *text);
static int a64_decode_add_subtract_carry(uint32_t word, struct a64_text *text);
static int a64_decode_conditional_compare(uint32_t word, struct a64_text *text);
static int a64_decode_conditional_select(uint32_t word, struct a64_text *text);
static int a64_decode_two_source(uint32_t word, struct a64_text *text);
static int a64_decode_one_source(uint32_t word, struct a64_text *text);
static int a64_decode_three_source(uint32_t word, struct a64_text *text);
static int a64_decode_floating_point(uint32_t word, struct a64_text *text);
static int a64_decode_fp_conversion(uint32_t word, struct a64_text *text);
static int a64_decode_fp_fixed_point(uint32_t word, struct a64_text *text);
static int a64_decode_fp_one_source(uint32_t word, struct a64_text *text);
static int a64_decode_fp_compare(uint32_t word, struct a64_text *text);
static int a64_decode_fp_immediate(uint32_t word, struct a64_text *text);
static int a64_decode_fp_conditional_compare(uint32_t word, struct a64_text *text);
static int a64_decode_fp_two_source(uint32_t word, struct a64_text *text);
static int a64_decode_fp_conditional_select(uint32_t word, struct a64_text *text);
static int a64_decode_fp_three_source(uint32_t word, struct a64_text *text);
static unsigned int a64_field(uint32_t word, unsigned int high, unsigned int low);
static int64_t a64_sign_extend(uint64_t value, unsigned int width);
static int a64_bitmask(unsigned int sf, unsigned int n, unsigned int imms, unsigned int immr, uint64_t *value);
static int a64_wide_move_representable(uint64_t value, unsigned int datasize);
static int a64_fp_type_size(unsigned int type);
static void a64_memory_operand(struct a64_text *text, unsigned int base, int64_t offset, int show_zero, int pre_index);
static void a64_extended_register_operand(struct a64_text *text, unsigned int option, unsigned int amount, int show_amount);
static void a64_shift_operand(struct a64_text *text, unsigned int shift, unsigned int amount);
static void a64_prefetch_operand(struct a64_text *text, unsigned int number);
static void a64_text_string(struct a64_text *text, const char *string);
static void a64_text_char(struct a64_text *text, char character);
static void a64_text_decimal(struct a64_text *text, uint64_t value);
static void a64_text_signed(struct a64_text *text, int64_t value);
static void a64_text_hex(struct a64_text *text, uint64_t value);
static void a64_text_separator(struct a64_text *text);
static void a64_text_register(struct a64_text *text, unsigned int number, int is64, int stack);
static void a64_text_general(struct a64_text *text, unsigned int number, int is64, int stack);
static void a64_text_scalar(struct a64_text *text, unsigned int number, unsigned int size);
static void a64_text_immediate(struct a64_text *text, int64_t value);
static void a64_text_unsigned_immediate(struct a64_text *text, uint64_t value);
static void a64_text_hex_immediate(struct a64_text *text, uint64_t value);
static void a64_text_target(struct a64_text *text, uint64_t target);
static void a64_text_condition(struct a64_text *text, unsigned int condition);
static void a64_text_word_data(struct a64_text *text, uint32_t word);

/*
 * The decoder of arm64 code.
 */
const struct objdump_disassembler objdump_disassembler_arm64 = {
	"arm64",
	a64_decode
};

/*
 * Reads one instruction and writes its text.
 *
 * It needs four bytes.  With fewer the instruction is cut off by the end of the
 * section, and the answer is a refusal, so that the caller writes the first byte
 * as data.  With four, every word has an answer: the instruction, or ".word" and
 * the word when the decoder does not know it.
 */
static int
a64_decode(
	const unsigned char *bytes,
	size_t length,
	uint64_t address,
	char *text,
	size_t text_size,
	size_t *consumed,
	struct objdump_reference *reference)
{
	struct a64_text out;
	uint32_t word;
	int status;

	/* Starts with an empty text, which stays a valid string whatever happens, and names no address. */
	out.data = text;
	out.size = text_size;
	out.length = 0;
	out.operands = 0;
	out.has_reference = 0;
	out.reference = 0;
	if (text_size > 0)
		text[0] = '\0';

	if (reference != NULL)
		reference->has_address = 0;

	/* Refuses a cut-off instruction. */
	if (length < 4) {
		*consumed = 1;
		return -1;
	}

	/* Reads the word in little-endian order. */
	word = (uint32_t)bytes[0];
	word |= (uint32_t)bytes[1] << 8;
	word |= (uint32_t)bytes[2] << 16;
	word |= (uint32_t)bytes[3] << 24;

	/* An instruction takes four bytes whether or not it is known. */
	*consumed = 4;

	/* Decodes the word, and writes it as data when it is not an instruction this decoder knows. */
	status = a64_decode_word(word, address, &out);
	if (status != 0) {
		out.length = 0;
		out.operands = 0;
		out.has_reference = 0;
		if (text_size > 0)
			text[0] = '\0';

		a64_text_word_data(&out, word);
	}

	/* Reports the instruction and the address it names. */
	if (reference != NULL) {
		reference->has_address = out.has_reference;
		reference->address = out.reference;
	}

	return 0;
}

/*
 * Sorts a word into the groups of the instruction set by the bits 28 to 25 and
 * decodes it.  Returns 0, or -1 when the word is not an instruction that is
 * known.
 *
 * Values referenced: [ARMARM] chapter "A64 Instruction Set Encoding", the table
 * "Top-level encodings for A64" (the op0 field, bits 28 to 25).
 */
static int
a64_decode_word(
	uint32_t word,
	uint64_t address,
	struct a64_text *text)
{
	unsigned int group;

	/* The bits 28 to 25 name the group. */
	group = a64_field(word, 28, 25);

	/* The data processing of an immediate (100x). */
	if (group == 8 || group == 9)
		return a64_decode_immediate(word, address, text);

	/* The branches, the exception generation and the system instructions (101x). */
	if (group == 10 || group == 11)
		return a64_decode_branch(word, address, text);

	/* The loads and stores (x1x0). */
	if (group == 4 || group == 6 || group == 12 || group == 14)
		return a64_decode_load_store(word, address, text);

	/* The data processing of registers (x101). */
	if (group == 5 || group == 13)
		return a64_decode_register(word, text);

	/* The scalar floating point and the vector instructions (x111). */
	if (group == 7 || group == 15)
		return a64_decode_floating_point(word, text);

	/* The groups that are reserved or that hold the SVE and SME instructions. */
	return -1;
}

/*
 * Decodes the data processing of an immediate, by the bits 25 to 23.
 *
 * Values referenced: [ARMARM] "Data Processing -- Immediate", the table of the
 * encoding groups (the op0 field, bits 25 to 23) and the diagrams "PC-rel.
 * addressing" (immlo in bits 30 to 29, immhi in bits 23 to 5, op in bit 31) and
 * "Add/subtract (immediate, with tags)".
 */
static int
a64_decode_immediate(
	uint32_t word,
	uint64_t address,
	struct a64_text *text)
{
	unsigned int kind;
	unsigned int rd;
	int64_t offset;
	uint64_t target;

	/* The bits 25 to 23 name the form. */
	kind = a64_field(word, 25, 23);

	/* ADR and ADRP: a 21-bit offset, in bytes or in pages. */
	if (kind == 0 || kind == 1) {
		rd = a64_field(word, 4, 0);
		offset = a64_sign_extend(((uint64_t)a64_field(word, 23, 5) << 2) | a64_field(word, 30, 29), 21);
		if (a64_field(word, 31, 31) == 0) {
			target = address + (uint64_t)offset;
			a64_text_string(text, "adr");
		} else {
			target = (address & ~(uint64_t)0xFFF) + ((uint64_t)offset << 12);
			a64_text_string(text, "adrp");
		}

		a64_text_general(text, rd, 1, 0);
		a64_text_target(text, target);
		return 0;
	}

	/* ADD and SUB of an immediate. */
	if (kind == 2)
		return a64_decode_add_subtract_immediate(word, text);

	/* AND, ORR, EOR and ANDS of a bitmask immediate. */
	if (kind == 4)
		return a64_decode_logical_immediate(word, text);

	/* MOVN, MOVZ and MOVK. */
	if (kind == 5)
		return a64_decode_move_wide(word, text);

	/* SBFM, BFM and UBFM. */
	if (kind == 6)
		return a64_decode_bitfield(word, text);

	/* EXTR. */
	if (kind == 7)
		return a64_decode_extract(word, text);

	/* The add and subtract with tags (3) are not known. */
	return -1;
}

/*
 * Decodes ADD, ADDS, SUB and SUBS of a 12-bit immediate, with the aliases MOV
 * (to and from the stack pointer), CMN and CMP.
 *
 * Values referenced: [ARMARM] "Data Processing -- Immediate", the diagram
 * "Add/subtract (immediate)" (sf, op, S, sh, imm12, Rn, Rd), and the conditions
 * of the aliases MOV (to or from SP), CMN and CMP in the instruction
 * descriptions of ADD and SUB.
 */
static int
a64_decode_add_subtract_immediate(
	uint32_t word,
	struct a64_text *text)
{
	static const char *const names[4] = { "add", "adds", "sub", "subs" };
	unsigned int sf;
	unsigned int op;
	unsigned int set_flags;
	unsigned int shift;
	unsigned int immediate;
	unsigned int rn;
	unsigned int rd;

	sf = a64_field(word, 31, 31);
	op = a64_field(word, 30, 30);
	set_flags = a64_field(word, 29, 29);
	shift = a64_field(word, 23, 22);
	immediate = a64_field(word, 21, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The shift is 0 or 12 bits; the other values are not allocated. */
	if (shift > 1)
		return -1;

	/* MOV between a register and the stack pointer is ADD of 0. */
	if (op == 0 && set_flags == 0 && shift == 0 && immediate == 0 && (rd == A64_REG_31 || rn == A64_REG_31)) {
		a64_text_string(text, "mov");
		a64_text_general(text, rd, (int)sf, 1);
		a64_text_general(text, rn, (int)sf, 1);
		return 0;
	}

	/* CMN and CMP are ADDS and SUBS that write the zero register. */
	if (set_flags == 1 && rd == A64_REG_31) {
		a64_text_string(text, op == 0 ? "cmn" : "cmp");
		a64_text_general(text, rn, (int)sf, 1);
	} else {
		a64_text_string(text, names[op * 2 + set_flags]);

		/* The result of ADD and SUB may be the stack pointer; that of ADDS and SUBS is the zero register. */
		a64_text_general(text, rd, (int)sf, (int)(set_flags == 0));
		a64_text_general(text, rn, (int)sf, 1);
	}

	/* The immediate, and the shift of 12 bits when it is set. */
	a64_text_unsigned_immediate(text, immediate);
	if (shift == 1)
		a64_text_string(text, ", lsl #12");

	return 0;
}

/*
 * Decodes AND, ORR, EOR and ANDS of a bitmask immediate, with the aliases TST
 * and MOV.
 *
 * Values referenced: [ARMARM] "Data Processing -- Immediate", the diagram
 * "Logical (immediate)" (sf, opc, N, immr, imms, Rn, Rd), the pseudocode
 * function DecodeBitMasks, and the conditions of the aliases MOV (bitmask
 * immediate) and TST in the instruction descriptions of ORR and ANDS.
 */
static int
a64_decode_logical_immediate(
	uint32_t word,
	struct a64_text *text)
{
	static const char *const names[4] = { "and", "orr", "eor", "ands" };
	unsigned int sf;
	unsigned int opc;
	unsigned int rn;
	unsigned int rd;
	uint64_t value;
	int status;

	sf = a64_field(word, 31, 31);
	opc = a64_field(word, 30, 29);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* Finds the value the fields stand for; a pattern that is not a bitmask is not an instruction. */
	status = a64_bitmask(sf, a64_field(word, 22, 22), a64_field(word, 15, 10), a64_field(word, 21, 16), &value);
	if (status != 0)
		return -1;

	/* TST is ANDS that writes the zero register. */
	if (opc == 3 && rd == A64_REG_31) {
		a64_text_string(text, "tst");
		a64_text_general(text, rn, (int)sf, 0);
		a64_text_hex_immediate(text, value);
		return 0;
	}

	/* MOV of a bitmask is ORR from the zero register, unless one MOVZ or MOVN makes the value. */
	if (opc == 1 && rn == A64_REG_31 && !a64_wide_move_representable(value, sf ? 64 : 32)) {
		a64_text_string(text, "mov");
		a64_text_general(text, rd, (int)sf, 1);
		a64_text_hex_immediate(text, value);
		return 0;
	}

	/* The result of AND, ORR and EOR may be the stack pointer; that of ANDS is the zero register. */
	a64_text_string(text, names[opc]);
	a64_text_general(text, rd, (int)sf, (int)(opc != 3));
	a64_text_general(text, rn, (int)sf, 0);
	a64_text_hex_immediate(text, value);
	return 0;
}

/*
 * Decodes MOVN, MOVZ and MOVK, with the alias MOV for the first two.
 *
 * Values referenced: [ARMARM] "Data Processing -- Immediate", the diagram "Move
 * wide (immediate)" (sf, opc, hw, imm16, Rd), and the conditions of the alias
 * MOV (wide immediate) in the instruction descriptions of MOVZ and MOVN.
 */
static int
a64_decode_move_wide(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int sf;
	unsigned int opc;
	unsigned int hw;
	unsigned int immediate;
	unsigned int rd;
	unsigned int shift;
	uint64_t value;
	uint64_t mask;
	int alias;

	sf = a64_field(word, 31, 31);
	opc = a64_field(word, 30, 29);
	hw = a64_field(word, 22, 21);
	immediate = a64_field(word, 20, 5);
	rd = a64_field(word, 4, 0);

	/* The opcode 1 is not allocated, and a 32-bit instruction shifts by 0 or 16 bits only. */
	if (opc == 1)
		return -1;

	if (sf == 0 && hw > 1)
		return -1;

	shift = hw * 16;
	mask = sf ? ~(uint64_t)0 : (uint64_t)0xFFFFFFFF;

	/* MOVK keeps the other bits of the register, so it has no alias. */
	if (opc == 3) {
		a64_text_string(text, "movk");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_hex_immediate(text, immediate);
		if (shift != 0) {
			a64_text_string(text, ", lsl #");
			a64_text_decimal(text, shift);
		}

		return 0;
	}

	/*
	 * MOV is the preferred spelling of MOVZ and of MOVN unless the immediate is 0 with a
	 * shift, and for 32 bits unless MOVN of 0xFFFF, whose value MOVZ makes with the other shift.
	 */
	alias = 1;
	if (immediate == 0 && hw != 0)
		alias = 0;

	if (opc == 0 && sf == 0 && immediate == 0xFFFF)
		alias = 0;

	/* Writes MOVZ and MOVN with their shift. */
	if (alias == 0) {
		a64_text_string(text, opc == 0 ? "movn" : "movz");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_hex_immediate(text, immediate);
		if (shift != 0) {
			a64_text_string(text, ", lsl #");
			a64_text_decimal(text, shift);
		}

		return 0;
	}

	/* Writes MOV of the value that the instruction puts in the register. */
	value = (uint64_t)immediate << shift;
	if (opc == 0)
		value = ~value & mask;

	a64_text_string(text, "mov");
	a64_text_general(text, rd, (int)sf, 0);
	if (opc == 0 && shift == 0) {
		/* A small negative value reads best as a negative number. */
		if (sf)
			a64_text_immediate(text, (int64_t)value);
		else
			a64_text_immediate(text, a64_sign_extend(value, 32));
	} else if (value < 0x10000) {
		a64_text_unsigned_immediate(text, value);
	} else {
		a64_text_hex_immediate(text, value);
	}

	return 0;
}

/*
 * Decodes SBFM, BFM and UBFM, with the aliases ASR, LSL, LSR, SXTB, SXTH, SXTW,
 * UXTB, UXTH, SBFIZ, SBFX, BFC, BFI, BFXIL, UBFIZ and UBFX.
 *
 * Values referenced: [ARMARM] "Data Processing -- Immediate", the diagram
 * "Bitfield" (sf, opc, N, immr, imms, Rn, Rd), and the conditions of the aliases
 * ASR, LSL, LSR, SXTB, SXTH, SXTW, UXTB, UXTH, SBFIZ, SBFX, BFC, BFI, BFXIL,
 * UBFIZ and UBFX in the instruction descriptions of SBFM, BFM and UBFM.
 */
static int
a64_decode_bitfield(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int sf;
	unsigned int opc;
	unsigned int immr;
	unsigned int imms;
	unsigned int rn;
	unsigned int rd;
	unsigned int top;
	unsigned int datasize;

	sf = a64_field(word, 31, 31);
	opc = a64_field(word, 30, 29);
	immr = a64_field(word, 21, 16);
	imms = a64_field(word, 15, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The opcode 3 is not allocated, N must equal sf, and a 32-bit form has 5-bit fields. */
	if (opc == 3)
		return -1;

	if (a64_field(word, 22, 22) != sf)
		return -1;

	if (sf == 0 && (immr > 31 || imms > 31))
		return -1;

	datasize = sf ? 64 : 32;
	top = datasize - 1;

	/* SBFM: ASR, SXTB, SXTH, SXTW, SBFIZ and SBFX. */
	if (opc == 0) {
		if (imms == top) {
			a64_text_string(text, "asr");
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_general(text, rn, (int)sf, 0);
			a64_text_immediate(text, (int64_t)immr);
			return 0;
		}

		if (immr == 0 && (imms == 7 || imms == 15 || (imms == 31 && sf == 1))) {
			a64_text_string(text, imms == 7 ? "sxtb" : (imms == 15 ? "sxth" : "sxtw"));
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_general(text, rn, 0, 0);
			return 0;
		}

		if (imms < immr) {
			a64_text_string(text, "sbfiz");
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_general(text, rn, (int)sf, 0);
			a64_text_immediate(text, (int64_t)((datasize - immr) % datasize));
			a64_text_immediate(text, (int64_t)imms + 1);
			return 0;
		}

		a64_text_string(text, "sbfx");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rn, (int)sf, 0);
		a64_text_immediate(text, (int64_t)immr);
		a64_text_immediate(text, (int64_t)imms - (int64_t)immr + 1);
		return 0;
	}

	/* UBFM: LSL, LSR, UXTB, UXTH, UBFIZ and UBFX. */
	if (opc == 2) {
		if (imms != top && imms + 1 == immr) {
			a64_text_string(text, "lsl");
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_general(text, rn, (int)sf, 0);
			a64_text_immediate(text, (int64_t)(top - imms));
			return 0;
		}

		if (imms == top) {
			a64_text_string(text, "lsr");
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_general(text, rn, (int)sf, 0);
			a64_text_immediate(text, (int64_t)immr);
			return 0;
		}

		if (sf == 0 && immr == 0 && (imms == 7 || imms == 15)) {
			a64_text_string(text, imms == 7 ? "uxtb" : "uxth");
			a64_text_general(text, rd, 0, 0);
			a64_text_general(text, rn, 0, 0);
			return 0;
		}

		if (imms < immr) {
			a64_text_string(text, "ubfiz");
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_general(text, rn, (int)sf, 0);
			a64_text_immediate(text, (int64_t)((datasize - immr) % datasize));
			a64_text_immediate(text, (int64_t)imms + 1);
			return 0;
		}

		a64_text_string(text, "ubfx");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rn, (int)sf, 0);
		a64_text_immediate(text, (int64_t)immr);
		a64_text_immediate(text, (int64_t)imms - (int64_t)immr + 1);
		return 0;
	}

	/* BFM with the field above the source field: BFC (no source) and BFI. */
	if (imms < immr) {
		if (rn == A64_REG_31) {
			a64_text_string(text, "bfc");
			a64_text_general(text, rd, (int)sf, 0);
		} else {
			a64_text_string(text, "bfi");
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_general(text, rn, (int)sf, 0);
		}

		a64_text_immediate(text, (int64_t)((datasize - immr) % datasize));
		a64_text_immediate(text, (int64_t)imms + 1);
		return 0;
	}

	/* BFM with the field at or below the source field: BFXIL. */
	a64_text_string(text, "bfxil");
	a64_text_general(text, rd, (int)sf, 0);
	a64_text_general(text, rn, (int)sf, 0);
	a64_text_immediate(text, (int64_t)immr);
	a64_text_immediate(text, (int64_t)imms - (int64_t)immr + 1);
	return 0;
}

/*
 * Decodes EXTR, with the alias ROR of an immediate.
 *
 * Values referenced: [ARMARM] "Data Processing -- Immediate", the diagram
 * "Extract" (sf, op21, N, o0, Rm, imms, Rn, Rd), and the alias ROR (immediate)
 * in the instruction description of EXTR.
 */
static int
a64_decode_extract(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int sf;
	unsigned int rm;
	unsigned int imms;
	unsigned int rn;
	unsigned int rd;

	sf = a64_field(word, 31, 31);
	rm = a64_field(word, 20, 16);
	imms = a64_field(word, 15, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The opcode fields are 0, N must equal sf, and a 32-bit form has a 5-bit position. */
	if (a64_field(word, 30, 29) != 0 || a64_field(word, 21, 21) != 0)
		return -1;

	if (a64_field(word, 22, 22) != sf)
		return -1;

	if (sf == 0 && imms > 31)
		return -1;

	/* ROR is EXTR of one register with itself. */
	if (rn == rm) {
		a64_text_string(text, "ror");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rn, (int)sf, 0);
		a64_text_immediate(text, (int64_t)imms);
		return 0;
	}

	a64_text_string(text, "extr");
	a64_text_general(text, rd, (int)sf, 0);
	a64_text_general(text, rn, (int)sf, 0);
	a64_text_general(text, rm, (int)sf, 0);
	a64_text_immediate(text, (int64_t)imms);
	return 0;
}

/*
 * Decodes the branches, the exception generation and the system instructions.
 *
 * Values referenced: [ARMARM] "Branches, Exception Generating and System
 * instructions", the table of the encoding groups (op0 in bits 31 to 29, op1 in
 * bits 25 to 12, op2 in bits 4 to 0) and the diagrams "Unconditional branch
 * (immediate)" (op, imm26), "Compare and branch (immediate)" (sf, op, imm19,
 * Rt), "Test and branch (immediate)" (b5, op, b40, imm14, Rt) and "Conditional
 * branch (immediate)" (imm19, o0, cond).
 */
static int
a64_decode_branch(
	uint32_t word,
	uint64_t address,
	struct a64_text *text)
{
	unsigned int rt;
	unsigned int sf;
	unsigned int op;
	unsigned int bit;
	int64_t offset;

	/* B and BL: a 26-bit offset in words. */
	if ((word & 0x7C000000U) == 0x14000000U) {
		offset = a64_sign_extend(a64_field(word, 25, 0), 26) * 4;
		a64_text_string(text, a64_field(word, 31, 31) == 0 ? "b" : "bl");
		a64_text_target(text, address + (uint64_t)offset);
		return 0;
	}

	/* CBZ and CBNZ: a 19-bit offset in words. */
	if ((word & 0x7E000000U) == 0x34000000U) {
		sf = a64_field(word, 31, 31);
		op = a64_field(word, 24, 24);
		rt = a64_field(word, 4, 0);
		offset = a64_sign_extend(a64_field(word, 23, 5), 19) * 4;
		a64_text_string(text, op == 0 ? "cbz" : "cbnz");
		a64_text_general(text, rt, (int)sf, 0);
		a64_text_target(text, address + (uint64_t)offset);
		return 0;
	}

	/* TBZ and TBNZ: the bit number is b5 and b40, the offset has 14 bits in words. */
	if ((word & 0x7E000000U) == 0x36000000U) {
		bit = (a64_field(word, 31, 31) << 5) | a64_field(word, 23, 19);
		op = a64_field(word, 24, 24);
		rt = a64_field(word, 4, 0);
		offset = a64_sign_extend(a64_field(word, 18, 5), 14) * 4;
		a64_text_string(text, op == 0 ? "tbz" : "tbnz");
		a64_text_general(text, rt, (int)(bit >= 32), 0);
		a64_text_immediate(text, (int64_t)bit);
		a64_text_target(text, address + (uint64_t)offset);
		return 0;
	}

	/* B.cond: the condition follows the dot, o0 and o1 are 0. */
	if ((word & 0xFF000010U) == 0x54000000U) {
		offset = a64_sign_extend(a64_field(word, 23, 5), 19) * 4;
		a64_text_string(text, "b.");
		a64_text_string(text, dis_arm64_conditions[a64_field(word, 3, 0)]);
		a64_text_target(text, address + (uint64_t)offset);
		return 0;
	}

	/* SVC, HVC, SMC, BRK and HLT. */
	if ((word & 0xFF000000U) == 0xD4000000U)
		return a64_decode_exception(word, text);

	/* The system instructions. */
	if ((word & 0xFFC00000U) == 0xD5000000U)
		return a64_decode_system(word, text);

	/* BR, BLR, RET, ERET and the pointer authentication forms. */
	if ((word & 0xFE000000U) == 0xD6000000U)
		return a64_decode_branch_register(word, text);

	/* The other words of the group are not allocated or are not known. */
	return -1;
}

/*
 * Decodes the instructions that generate an exception: SVC, HVC, SMC, BRK and
 * HLT, each with a 16-bit number.
 *
 * Values referenced: [ARMARM] "Branches, Exception Generating and System
 * instructions", the diagram "Exception generation" (opc, imm16, op2, LL).
 */
static int
a64_decode_exception(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int opc;
	unsigned int op2;
	unsigned int ll;
	const char *name;

	opc = a64_field(word, 23, 21);
	op2 = a64_field(word, 4, 2);
	ll = a64_field(word, 1, 0);
	name = NULL;

	/* The operation is told by opc and the last two bits. */
	if (op2 == 0) {
		if (opc == 0 && ll == 1)
			name = "svc";
		else if (opc == 0 && ll == 2)
			name = "hvc";
		else if (opc == 0 && ll == 3)
			name = "smc";
		else if (opc == 1 && ll == 0)
			name = "brk";
		else if (opc == 2 && ll == 0)
			name = "hlt";
	}

	if (name == NULL)
		return -1;

	a64_text_string(text, name);
	a64_text_immediate(text, (int64_t)a64_field(word, 20, 5));
	return 0;
}

/*
 * Decodes the system instructions: the hints, the barriers, the processor state
 * (MSR of an immediate), SYS and SYSL, and MRS and MSR of a system register.
 *
 * Values referenced: [ARMARM] "Branches, Exception Generating and System
 * instructions", the diagrams "Hints", "Barriers", "PSTATE", "System
 * instructions" and "System register move" (L, op0, op1, CRn, CRm, op2, Rt).
 */
static int
a64_decode_system(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int load;
	unsigned int op0;
	unsigned int crn;

	load = a64_field(word, 21, 21);
	op0 = a64_field(word, 20, 19);
	crn = a64_field(word, 15, 12);

	/* The instructions with op0 0 are told by CRn: the processor state, the hints and the barriers. */
	if (op0 == 0) {
		if (load != 0)
			return -1;

		if (crn == 4)
			return a64_decode_state(word, text);

		if (crn == 2)
			return a64_decode_hint(word, text);

		if (crn == 3)
			return a64_decode_barrier(word, text);

		return -1;
	}

	/* SYS and SYSL have op0 1. */
	if (op0 == 1)
		return a64_decode_system_operation(word, text);

	/* MRS and MSR of a system register have op0 2 or 3. */
	return a64_decode_system_register(word, text);
}

/*
 * Decodes a hint: NOP, YIELD, WFE, WFI, SEV, SEVL and the others by their
 * names, and HINT with a number for the rest.
 *
 * Values referenced: [ARMARM] "Branches, Exception Generating and System
 * instructions", the diagram "Hints" and the table of the hint numbers from CRm
 * and op2 (NOP, YIELD, WFE, WFI, SEV, SEVL and the others), and the instruction
 * description of HINT.
 */
static int
a64_decode_hint(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int key;
	unsigned int index;

	/* The hint has op1 3 and writes no register. */
	if (a64_field(word, 18, 16) != 3 || a64_field(word, 4, 0) != A64_REG_31)
		return -1;

	/* Looks for the name of CRm and op2. */
	key = a64_field(word, 11, 5);
	for (index = 0;
	     dis_arm64_hints[index].name != NULL;
	     index++) {
		if (dis_arm64_hints[index].key == key) {
			a64_text_string(text, dis_arm64_hints[index].name);
			return 0;
		}
	}

	/* A hint with no name is written by its number. */
	a64_text_string(text, "hint");
	a64_text_immediate(text, (int64_t)key);
	return 0;
}

/*
 * Decodes the barriers and CLREX: DSB, DMB, ISB, SB, SSBB, PSSBB and CLREX.
 *
 * Values referenced: [ARMARM] "Branches, Exception Generating and System
 * instructions", the diagram "Barriers" (CRm, op2) and the instruction
 * descriptions of DSB, DMB, ISB, SB, SSBB, PSSBB and CLREX.
 */
static int
a64_decode_barrier(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int crm;
	unsigned int op2;

	crm = a64_field(word, 11, 8);
	op2 = a64_field(word, 7, 5);

	/* The barriers have op1 3 and write no register. */
	if (a64_field(word, 18, 16) != 3 || a64_field(word, 4, 0) != A64_REG_31)
		return -1;

	/* CLREX takes an immediate, written unless it is 15. */
	if (op2 == 2) {
		a64_text_string(text, "clrex");
		if (crm != 15)
			a64_text_immediate(text, (int64_t)crm);

		return 0;
	}

	/* DSB with the options 0 and 4 is SSBB and PSSBB. */
	if (op2 == 4 && crm == 0) {
		a64_text_string(text, "ssbb");
		return 0;
	}

	if (op2 == 4 && crm == 4) {
		a64_text_string(text, "pssbb");
		return 0;
	}

	/* DSB and DMB take an option name, or its number when it has none. */
	if (op2 == 4 || op2 == 5) {
		a64_text_string(text, op2 == 4 ? "dsb" : "dmb");
		a64_text_separator(text);
		if (dis_arm64_barrier_options[crm] != NULL) {
			a64_text_string(text, dis_arm64_barrier_options[crm]);
		} else {
			a64_text_char(text, '#');
			a64_text_decimal(text, crm);
		}

		return 0;
	}

	/* ISB takes an immediate, written unless it is 15. */
	if (op2 == 6) {
		a64_text_string(text, "isb");
		if (crm != 15)
			a64_text_immediate(text, (int64_t)crm);

		return 0;
	}

	/* SB has CRm 0. */
	if (op2 == 7 && crm == 0) {
		a64_text_string(text, "sb");
		return 0;
	}

	return -1;
}

/*
 * Decodes MSR of an immediate to a field of the processor state.
 *
 * Values referenced: [ARMARM] "Branches, Exception Generating and System
 * instructions", the diagram "PSTATE" (op1, CRm, op2) and the instruction
 * description of MSR (immediate).
 */
static int
a64_decode_state(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int key;
	unsigned int index;

	/* The instruction writes no register. */
	if (a64_field(word, 4, 0) != A64_REG_31)
		return -1;

	/* Looks for the field by op1 and op2. */
	key = a64_field(word, 18, 16) * 8 + a64_field(word, 7, 5);
	for (index = 0;
	     dis_arm64_state_fields[index].name != NULL;
	     index++) {
		if (dis_arm64_state_fields[index].key == key) {
			a64_text_string(text, "msr");
			a64_text_separator(text);
			a64_text_string(text, dis_arm64_state_fields[index].name);
			a64_text_immediate(text, (int64_t)a64_field(word, 11, 8));
			return 0;
		}
	}

	return -1;
}

/*
 * Decodes MRS and MSR of a system register, which is written by its name or,
 * when the decoder has no name for it, by its five fields.  The breakpoint and
 * watchpoint registers are named after their number, which is CRm.
 *
 * Values referenced: [ARMARM] "Branches, Exception Generating and System
 * instructions", the diagram "System register move" (L, o0, op1, CRn, CRm, op2,
 * Rt), the instruction descriptions of MRS and MSR (register), and the
 * descriptions of DBGBVR<n>_EL1, DBGBCR<n>_EL1, DBGWVR<n>_EL1 and
 * DBGWCR<n>_EL1.
 */
static int
a64_decode_system_register(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int key;
	unsigned int rt;
	unsigned int index;
	const char *name;

	key = a64_field(word, 20, 5);
	rt = a64_field(word, 4, 0);

	/* Looks for the name of the register. */
	name = NULL;
	for (index = 0;
	     dis_arm64_system_registers[index].name != NULL;
	     index++) {
		if (dis_arm64_system_registers[index].key == key) {
			name = dis_arm64_system_registers[index].name;
			break;
		}
	}

	/* MRS reads the register into Xt, MSR writes Xt to it. */
	if (a64_field(word, 21, 21) != 0) {
		a64_text_string(text, "mrs");
		a64_text_general(text, rt, 1, 0);
	} else {
		a64_text_string(text, "msr");
	}

	/* Writes the name of the register. */
	a64_text_separator(text);
	if (name != NULL) {
		a64_text_string(text, name);
	} else if ((key & A64_DEBUG_REGISTER_MASK) == A64_DEBUG_REGISTER) {
		a64_text_string(text, a64_debug_registers[key & 3U]);
		a64_text_decimal(text, a64_field(word, 11, 8));
		a64_text_string(text, "_el1");
	} else {
		a64_text_char(text, 's');
		a64_text_decimal(text, a64_field(word, 20, 19));
		a64_text_char(text, '_');
		a64_text_decimal(text, a64_field(word, 18, 16));
		a64_text_string(text, "_c");
		a64_text_decimal(text, a64_field(word, 15, 12));
		a64_text_string(text, "_c");
		a64_text_decimal(text, a64_field(word, 11, 8));
		a64_text_char(text, '_');
		a64_text_decimal(text, a64_field(word, 7, 5));
	}

	if (a64_field(word, 21, 21) == 0)
		a64_text_general(text, rt, 1, 0);

	return 0;
}

/*
 * Decodes SYS and SYSL, with the aliases IC, DC, AT and TLBI of the operations
 * that have a name.
 *
 * Values referenced: [ARMARM] "Branches, Exception Generating and System
 * instructions", the diagram "System instructions" (L, op1, CRn, CRm, op2, Rt)
 * and the instruction descriptions of SYS, SYSL, IC, DC, AT and TLBI.
 */
static int
a64_decode_system_operation(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int key;
	unsigned int rt;
	unsigned int index;
	const struct dis_arm64_system_operation *operation;

	key = a64_field(word, 18, 5);
	rt = a64_field(word, 4, 0);

	/* SYS with a named operation is written as that operation. */
	if (a64_field(word, 21, 21) == 0) {
		for (index = 0;
		     dis_arm64_system_operations[index].name != NULL;
		     index++) {
			operation = &dis_arm64_system_operations[index];
			if (operation->key != key)
				continue;

			/* An operation that takes no register is not written when a register is given. */
			if (operation->uses_register == 0 && rt != A64_REG_31)
				break;

			a64_text_string(text, operation->mnemonic);
			a64_text_separator(text);
			a64_text_string(text, operation->name);
			if (operation->uses_register != 0)
				a64_text_general(text, rt, 1, 0);

			return 0;
		}
	}

	/* The general form: the operation by its numbers. */
	if (a64_field(word, 21, 21) == 0) {
		a64_text_string(text, "sys");
	} else {
		a64_text_string(text, "sysl");
		a64_text_general(text, rt, 1, 0);
	}

	a64_text_immediate(text, (int64_t)a64_field(word, 18, 16));
	a64_text_separator(text);
	a64_text_char(text, 'c');
	a64_text_decimal(text, a64_field(word, 15, 12));
	a64_text_separator(text);
	a64_text_char(text, 'c');
	a64_text_decimal(text, a64_field(word, 11, 8));
	a64_text_immediate(text, (int64_t)a64_field(word, 7, 5));

	/* SYS writes Xt after the numbers, unless it is the zero register. */
	if (a64_field(word, 21, 21) == 0 && rt != A64_REG_31)
		a64_text_general(text, rt, 1, 0);

	return 0;
}

/*
 * Decodes the branches to a register: BR, BLR, RET, ERET and the forms that
 * authenticate the target (BRAA, BLRAA, RETAA, ERETAA and the others).
 *
 * Values referenced: [ARMARM] "Branches, Exception Generating and System
 * instructions", the diagram "Unconditional branch (register)" (opc, op2, op3,
 * Rn, op4) and the instruction descriptions of BR, BLR, RET, ERET and their
 * pointer authentication forms.
 */
static int
a64_decode_branch_register(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int opc;
	unsigned int op2;
	unsigned int op3;
	unsigned int rn;
	unsigned int op4;
	const char *key_letter;

	opc = a64_field(word, 24, 21);
	op2 = a64_field(word, 20, 16);
	op3 = a64_field(word, 15, 10);
	rn = a64_field(word, 9, 5);
	op4 = a64_field(word, 4, 0);

	/* The op2 field is all ones in every one of them. */
	if (op2 != 31)
		return -1;

	/* The plain forms have op3 and op4 0. */
	if (op3 == 0 && op4 == 0) {
		if (opc == 0 || opc == 1) {
			a64_text_string(text, opc == 0 ? "br" : "blr");
			a64_text_general(text, rn, 1, 0);
			return 0;
		}

		/* RET names its register unless it is the link register. */
		if (opc == 2) {
			a64_text_string(text, "ret");
			if (rn != 30)
				a64_text_general(text, rn, 1, 0);

			return 0;
		}

		/* ERET has no register. */
		if (opc == 4 && rn == 31) {
			a64_text_string(text, "eret");
			return 0;
		}

		return -1;
	}

	/* The forms that authenticate the target use op3 000010 (key A) or 000011 (key B). */
	if (op3 != 2 && op3 != 3)
		return -1;

	key_letter = op3 == 2 ? "a" : "b";

	/* BRAAZ, BRABZ, BLRAAZ and BLRABZ authenticate with a zero modifier. */
	if ((opc == 0 || opc == 1) && op4 == 31) {
		a64_text_string(text, opc == 0 ? "bra" : "blra");
		a64_text_string(text, key_letter);
		a64_text_char(text, 'z');
		a64_text_general(text, rn, 1, 0);
		return 0;
	}

	/* RETAA, RETAB, ERETAA and ERETAB have no register. */
	if ((opc == 2 || opc == 4) && rn == 31 && op4 == 31) {
		a64_text_string(text, opc == 2 ? "reta" : "ereta");
		a64_text_string(text, key_letter);
		return 0;
	}

	/* BRAA, BRAB, BLRAA and BLRAB take the modifier in a register. */
	if (opc == 8 || opc == 9) {
		a64_text_string(text, opc == 8 ? "bra" : "blra");
		a64_text_string(text, key_letter);
		a64_text_general(text, rn, 1, 0);
		a64_text_general(text, op4, 1, 1);
		return 0;
	}

	return -1;
}

/*
 * Decodes the loads and stores, by the bits that tell their groups apart.
 *
 * Values referenced: [ARMARM] chapter "Loads and Stores", the table of the
 * encoding groups (op0 in bits 31 to 28, op1 in bit 26, op2 in bits 24 to 23,
 * op3 in bits 21 to 16, op4 in bits 11 to 10).
 */
static int
a64_decode_load_store(
	uint32_t word,
	uint64_t address,
	struct a64_text *text)
{
	/* The exclusive and ordered loads and stores. */
	if ((word & 0x3F000000U) == 0x08000000U)
		return a64_decode_exclusive(word, text);

	/* The loads of a register from a literal pool. */
	if ((word & 0x3B000000U) == 0x18000000U)
		return a64_decode_literal(word, address, text);

	/* The pairs of registers. */
	if ((word & 0x3A000000U) == 0x28000000U)
		return a64_decode_pair(word, text);

	/* The single registers. */
	if ((word & 0x3A000000U) == 0x38000000U)
		return a64_decode_single(word, text);

	/* The Advanced SIMD structure loads and stores, the atomics and the others are not known. */
	return -1;
}

/*
 * Decodes the exclusive and ordered loads and stores: STXR, STLXR, LDXR, LDAXR,
 * STXP, STLXP, LDXP, LDAXP, STLLR, STLR, LDLAR and LDAR, with their byte and
 * halfword forms.
 *
 * Values referenced: [ARMARM] "Loads and Stores", the diagram "Load/store
 * exclusive" (size, o2, L, o1, Rs, o0, Rt2, Rn, Rt) and the instruction
 * descriptions of the exclusive, ordered and limited-ordering loads and stores.
 */
static int
a64_decode_exclusive(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int size;
	unsigned int index;
	unsigned int pair;
	unsigned int load;
	unsigned int rs;
	unsigned int rt2;
	unsigned int rn;
	unsigned int rt;
	const char *name;
	int is64;

	size = a64_field(word, 31, 30);
	index = (a64_field(word, 23, 23) << 3) | (a64_field(word, 22, 22) << 2) | (a64_field(word, 21, 21) << 1) | a64_field(word, 15, 15);
	rs = a64_field(word, 20, 16);
	rt2 = a64_field(word, 14, 10);
	rn = a64_field(word, 9, 5);
	rt = a64_field(word, 4, 0);
	name = dis_arm64_exclusive[index];
	pair = a64_field(word, 21, 21);
	load = a64_field(word, 22, 22);

	/* The compare and swap instructions are not known. */
	if (name == NULL)
		return -1;

	/* The pairs are 32-bit or 64-bit only. */
	if (pair != 0 && size < 2)
		return -1;

	/* The fields that are all ones in the form must be. */
	if (pair == 0 && rt2 != 31)
		return -1;

	if (load != 0 && rs != 31)
		return -1;

	if (a64_field(word, 23, 23) != 0 && rs != 31)
		return -1;

	/* The status register of a store is written first. */
	is64 = size == 3;
	a64_text_string(text, name);
	if (size < 2) {
		a64_text_char(text, size == 0 ? 'b' : 'h');
	}

	if (load == 0 && a64_field(word, 23, 23) == 0)
		a64_text_general(text, rs, 0, 0);

	a64_text_general(text, rt, is64, 0);
	if (pair != 0)
		a64_text_general(text, rt2, is64, 0);

	a64_memory_operand(text, rn, 0, 0, 0);
	return 0;
}

/*
 * Decodes LDR, LDRSW and PRFM of a literal address: the register is loaded from
 * the word at an offset from the instruction.
 *
 * Values referenced: [ARMARM] "Loads and Stores", the diagram "Load register
 * (literal)" (opc, V, imm19, Rt) and the instruction descriptions of LDR
 * (literal), LDRSW (literal) and PRFM (literal).
 */
static int
a64_decode_literal(
	uint32_t word,
	uint64_t address,
	struct a64_text *text)
{
	unsigned int opc;
	unsigned int vector;
	unsigned int rt;
	int64_t offset;

	opc = a64_field(word, 31, 30);
	vector = a64_field(word, 26, 26);
	rt = a64_field(word, 4, 0);
	offset = a64_sign_extend(a64_field(word, 23, 5), 19) * 4;

	/* The registers of Advanced SIMD and floating point: S, D and Q. */
	if (vector != 0) {
		if (opc == 3)
			return -1;

		a64_text_string(text, "ldr");
		a64_text_scalar(text, rt, opc + 2);
		a64_text_target(text, address + (uint64_t)offset);
		return 0;
	}

	/* PRFM names the prefetch. */
	if (opc == 3) {
		a64_text_string(text, "prfm");
		a64_prefetch_operand(text, rt);
		a64_text_target(text, address + (uint64_t)offset);
		return 0;
	}

	/* LDR of a 32-bit or 64-bit register, and LDRSW. */
	a64_text_string(text, opc == 2 ? "ldrsw" : "ldr");
	a64_text_general(text, rt, opc != 0, 0);
	a64_text_target(text, address + (uint64_t)offset);
	return 0;
}

/*
 * Decodes LDP, STP, LDNP, STNP and LDPSW, in the offset, pre-index and
 * post-index modes.
 *
 * Values referenced: [ARMARM] "Loads and Stores", the diagrams "Load/store
 * no-allocate pair (offset)" and "Load/store register pair" in the post-indexed,
 * offset and pre-indexed forms (opc, V, L, imm7, Rt2, Rn, Rt).
 */
static int
a64_decode_pair(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int opc;
	unsigned int vector;
	unsigned int mode;
	unsigned int load;
	unsigned int rt2;
	unsigned int rn;
	unsigned int rt;
	unsigned int scale;
	int64_t offset;
	const char *name;

	opc = a64_field(word, 31, 30);
	vector = a64_field(word, 26, 26);
	mode = a64_field(word, 24, 23);
	load = a64_field(word, 22, 22);
	rt2 = a64_field(word, 14, 10);
	rn = a64_field(word, 9, 5);
	rt = a64_field(word, 4, 0);

	/* The opcode 3 is for the memory tagging extension. */
	if (opc == 3)
		return -1;

	/* LDPSW loads two words with their signs; there is no STPSW, and no non-temporal form. */
	if (vector == 0 && opc == 1 && (load == 0 || mode == 0))
		return -1;

	/* The offset is scaled by the size of the register. */
	scale = opc + 2;
	if (vector == 0 && opc != 2)
		scale = 2;
	else if (vector == 0)
		scale = 3;

	offset = a64_sign_extend(a64_field(word, 21, 15), 7) * ((int64_t)1 << scale);

	/* The mnemonic: the non-temporal forms have their own names. */
	if (mode == 0)
		name = load ? "ldnp" : "stnp";
	else if (vector == 0 && opc == 1)
		name = "ldpsw";
	else
		name = load ? "ldp" : "stp";

	a64_text_string(text, name);
	if (vector != 0) {
		a64_text_scalar(text, rt, scale);
		a64_text_scalar(text, rt2, scale);
	} else {
		a64_text_general(text, rt, opc != 0, 0);
		a64_text_general(text, rt2, opc != 0, 0);
	}

	/* Mode 1 is post-index, 2 is the signed offset, 3 is pre-index; 0 is the offset of the non-temporal pair. */
	if (mode == 1) {
		a64_text_separator(text);
		a64_text_char(text, '[');
		a64_text_register(text, rn, 1, 1);
		a64_text_char(text, ']');
		a64_text_immediate(text, offset);
		return 0;
	}

	a64_memory_operand(text, rn, offset, mode == 3, mode == 3);
	return 0;
}

/*
 * Decodes the loads and stores of one register: LDR, STR and their byte,
 * halfword and signed forms, the unscaled forms (LDUR, STUR), the unprivileged
 * forms (LDTR, STTR), and PRFM.
 *
 * Values referenced: [ARMARM] "Loads and Stores", the diagrams "Load/store
 * register" in the unscaled immediate, immediate post-indexed, unprivileged,
 * immediate pre-indexed, register offset and unsigned immediate forms (size, V,
 * opc, imm9 or imm12, Rn, Rt), and the instruction descriptions of the loads and
 * stores of one register.
 */
static int
a64_decode_single(
	uint32_t word,
	struct a64_text *text)
{
	static const char *const suffixes[6] = { "", "b", "h", "sb", "sh", "sw" };
	unsigned int size;
	unsigned int vector;
	unsigned int opc;
	unsigned int rn;
	unsigned int rt;
	unsigned int form;
	unsigned int load;
	unsigned int suffix;
	unsigned int scale;
	unsigned int option;
	unsigned int rm;
	unsigned int amount;
	int is64;
	int prefetch;
	int64_t offset;
	const char *prefix;

	size = a64_field(word, 31, 30);
	vector = a64_field(word, 26, 26);
	opc = a64_field(word, 23, 22);
	rn = a64_field(word, 9, 5);
	rt = a64_field(word, 4, 0);

	/*
	 * The form: 0 unsigned offset, 1 unscaled, 2 post-index, 3 unprivileged, 4 pre-index and
	 * 5 register offset.  The others (atomics and pointer authentication) are not known.
	 */
	if (a64_field(word, 24, 24) != 0) {
		form = 0;
	} else if (a64_field(word, 21, 21) == 0) {
		form = 1 + a64_field(word, 11, 10);
	} else if (a64_field(word, 11, 10) == 2) {
		form = 5;
	} else {
		return -1;
	}

	/* What is loaded or stored: the size, whether it loads, the suffix of the name and whether it is a prefetch. */
	prefetch = 0;
	scale = size;
	is64 = size == 3;
	load = opc != 0;
	suffix = 0;
	if (vector == 0) {
		if (opc == 2 && size == 3) {
			/* PRFM: only the forms that do not change the base. */
			if (form == 2 || form == 3 || form == 4)
				return -1;

			prefetch = 1;
			load = 1;
		} else if (opc == 3 && size >= 2) {
			return -1;
		} else if (opc >= 2) {
			/* A signed load: the byte, halfword or word, into a 64-bit (opc 2) or 32-bit (opc 3) register. */
			suffix = size == 0 ? 3 : (size == 1 ? 4 : 5);
			is64 = opc == 2;
		} else if (size == 0) {
			suffix = 1;
		} else if (size == 1) {
			suffix = 2;
		}
	} else {
		/* The registers of Advanced SIMD and floating point: a 128-bit register is size 0 with the high opcode bit. */
		if (size == 0 && opc >= 2) {
			scale = 4;
		} else if (opc >= 2) {
			return -1;
		}

		load = opc & 1;
	}

	/* The unprivileged and unscaled forms have the names of their own. */
	if (prefetch != 0) {
		prefix = form == 1 ? "prfum" : "prfm";
	} else if (form == 1) {
		prefix = load ? "ldur" : "stur";
	} else if (form == 3) {
		prefix = load ? "ldtr" : "sttr";
	} else {
		prefix = load ? "ldr" : "str";
	}

	/* The unprivileged forms exist for general registers only. */
	if (form == 3 && vector != 0)
		return -1;

	a64_text_string(text, prefix);
	if (prefetch == 0)
		a64_text_string(text, suffixes[suffix]);

	/* The register. */
	if (prefetch != 0)
		a64_prefetch_operand(text, rt);
	else if (vector != 0)
		a64_text_scalar(text, rt, scale);
	else
		a64_text_general(text, rt, is64, 0);

	/* The unsigned offset is scaled by the size of the access. */
	if (form == 0) {
		offset = (int64_t)a64_field(word, 21, 10) * ((int64_t)1 << scale);
		a64_memory_operand(text, rn, offset, 0, 0);
		return 0;
	}

	/* The register offset: an index register, an extension, and the shift by the size when it is scaled. */
	if (form == 5) {
		option = a64_field(word, 15, 13);
		rm = a64_field(word, 20, 16);
		if (option != 2 && option != 3 && option != 6 && option != 7)
			return -1;

		amount = a64_field(word, 12, 12) != 0 ? scale : 0;
		a64_text_separator(text);
		a64_text_char(text, '[');
		a64_text_register(text, rn, 1, 1);
		a64_text_string(text, ", ");
		a64_text_register(text, rm, (option & 1) != 0, 0);

		/* LSL is written only when the index is scaled; the other extensions are always written. */
		if (option == 3) {
			if (a64_field(word, 12, 12) != 0) {
				a64_text_string(text, ", lsl #");
				a64_text_decimal(text, amount);
			}
		} else {
			a64_extended_register_operand(text, option, amount, (int)a64_field(word, 12, 12));
		}

		a64_text_char(text, ']');
		return 0;
	}

	/* The forms with a 9-bit signed offset. */
	offset = a64_sign_extend(a64_field(word, 20, 12), 9);
	if (form == 2) {
		/* Post-index: the offset follows the bracket. */
		a64_text_separator(text);
		a64_text_char(text, '[');
		a64_text_register(text, rn, 1, 1);
		a64_text_char(text, ']');
		a64_text_immediate(text, offset);
		return 0;
	}

	a64_memory_operand(text, rn, offset, form == 4, form == 4);
	return 0;
}

/*
 * Decodes the data processing of registers, by the bits that tell the groups
 * apart.
 *
 * Values referenced: [ARMARM] chapter "Data Processing -- Register", the table
 * of the encoding groups (op0 in bit 30, op1 in bit 28, op2 in bits 24 to 21,
 * op3 in bits 15 to 10).
 */
static int
a64_decode_register(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int kind;

	/* The bits 28 to 24 name the group. */
	kind = a64_field(word, 28, 24);

	/* AND, ORR, EOR, ANDS, BIC, ORN, EON and BICS of a shifted register. */
	if (kind == 0x0A)
		return a64_decode_logical_register(word, text);

	/* ADD and SUB of a shifted register (bit 21 clear) or an extended register (bit 21 set). */
	if (kind == 0x0B) {
		if (a64_field(word, 21, 21) == 0)
			return a64_decode_add_subtract_shifted(word, text);

		return a64_decode_add_subtract_extended(word, text);
	}

	/* The group of the bits 28 to 24 11010 has six forms, told by the bits 23 to 21. */
	if (kind == 0x1A) {
		kind = a64_field(word, 23, 21);
		if (kind == 0)
			return a64_decode_add_subtract_carry(word, text);

		if (kind == 2)
			return a64_decode_conditional_compare(word, text);

		if (kind == 4)
			return a64_decode_conditional_select(word, text);

		if (kind == 6) {
			if (a64_field(word, 30, 30) == 0)
				return a64_decode_two_source(word, text);

			return a64_decode_one_source(word, text);
		}

		return -1;
	}

	/* The multiply instructions have three sources. */
	if (kind == 0x1B)
		return a64_decode_three_source(word, text);

	return -1;
}

/*
 * Decodes AND, BIC, ORR, ORN, EOR, EON, ANDS and BICS of a shifted register, with
 * the aliases MOV, MVN and TST.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the diagram
 * "Logical (shifted register)" (sf, opc, shift, N, Rm, imm6, Rn, Rd) and the
 * conditions of the aliases MOV, MVN and TST in the instruction descriptions of
 * ORR, ORN and ANDS.
 */
static int
a64_decode_logical_register(
	uint32_t word,
	struct a64_text *text)
{
	static const char *const names[8] = { "and", "bic", "orr", "orn", "eor", "eon", "ands", "bics" };
	unsigned int sf;
	unsigned int opc;
	unsigned int shift;
	unsigned int invert;
	unsigned int rm;
	unsigned int amount;
	unsigned int rn;
	unsigned int rd;

	sf = a64_field(word, 31, 31);
	opc = a64_field(word, 30, 29);
	shift = a64_field(word, 23, 22);
	invert = a64_field(word, 21, 21);
	rm = a64_field(word, 20, 16);
	amount = a64_field(word, 15, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* A 32-bit form shifts by less than 32. */
	if (sf == 0 && amount > 31)
		return -1;

	/* MOV is ORR of the zero register with no shift. */
	if (opc == 1 && invert == 0 && rn == A64_REG_31 && shift == 0 && amount == 0) {
		a64_text_string(text, "mov");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rm, (int)sf, 0);
		return 0;
	}

	/* MVN is ORN of the zero register. */
	if (opc == 1 && invert == 1 && rn == A64_REG_31) {
		a64_text_string(text, "mvn");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rm, (int)sf, 0);
		a64_shift_operand(text, shift, amount);
		return 0;
	}

	/* TST is ANDS that writes the zero register. */
	if (opc == 3 && invert == 0 && rd == A64_REG_31) {
		a64_text_string(text, "tst");
		a64_text_general(text, rn, (int)sf, 0);
		a64_text_general(text, rm, (int)sf, 0);
		a64_shift_operand(text, shift, amount);
		return 0;
	}

	a64_text_string(text, names[opc * 2 + invert]);
	a64_text_general(text, rd, (int)sf, 0);
	a64_text_general(text, rn, (int)sf, 0);
	a64_text_general(text, rm, (int)sf, 0);
	a64_shift_operand(text, shift, amount);
	return 0;
}

/*
 * Decodes ADD, ADDS, SUB and SUBS of a shifted register, with the aliases CMN,
 * CMP, NEG and NEGS.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the diagram
 * "Add/subtract (shifted register)" (sf, op, S, shift, Rm, imm6, Rn, Rd) and the
 * aliases CMN, CMP, NEG and NEGS.
 */
static int
a64_decode_add_subtract_shifted(
	uint32_t word,
	struct a64_text *text)
{
	static const char *const names[4] = { "add", "adds", "sub", "subs" };
	unsigned int sf;
	unsigned int op;
	unsigned int set_flags;
	unsigned int shift;
	unsigned int rm;
	unsigned int amount;
	unsigned int rn;
	unsigned int rd;

	sf = a64_field(word, 31, 31);
	op = a64_field(word, 30, 30);
	set_flags = a64_field(word, 29, 29);
	shift = a64_field(word, 23, 22);
	rm = a64_field(word, 20, 16);
	amount = a64_field(word, 15, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The shift ROR is not allocated here, and a 32-bit form shifts by less than 32. */
	if (shift == 3)
		return -1;

	if (sf == 0 && amount > 31)
		return -1;

	/* CMN and CMP write the zero register. */
	if (set_flags == 1 && rd == A64_REG_31) {
		a64_text_string(text, op == 0 ? "cmn" : "cmp");
		a64_text_general(text, rn, (int)sf, 0);
		a64_text_general(text, rm, (int)sf, 0);
		a64_shift_operand(text, shift, amount);
		return 0;
	}

	/* NEG and NEGS subtract from the zero register. */
	if (op == 1 && rn == A64_REG_31) {
		a64_text_string(text, set_flags == 0 ? "neg" : "negs");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rm, (int)sf, 0);
		a64_shift_operand(text, shift, amount);
		return 0;
	}

	a64_text_string(text, names[op * 2 + set_flags]);
	a64_text_general(text, rd, (int)sf, 0);
	a64_text_general(text, rn, (int)sf, 0);
	a64_text_general(text, rm, (int)sf, 0);
	a64_shift_operand(text, shift, amount);
	return 0;
}

/*
 * Decodes ADD, ADDS, SUB and SUBS of an extended register, with the aliases CMN
 * and CMP.  The extension is written LSL when it is the plain shift of the
 * register and the destination or the first source is the stack pointer.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the diagram
 * "Add/subtract (extended register)" (sf, op, S, opt, Rm, option, imm3, Rn, Rd)
 * and the conditions of the preferred LSL extension and of the aliases CMN and
 * CMP.
 */
static int
a64_decode_add_subtract_extended(
	uint32_t word,
	struct a64_text *text)
{
	static const char *const names[4] = { "add", "adds", "sub", "subs" };
	unsigned int sf;
	unsigned int op;
	unsigned int set_flags;
	unsigned int rm;
	unsigned int option;
	unsigned int amount;
	unsigned int rn;
	unsigned int rd;
	int stack_destination;
	int plain;

	sf = a64_field(word, 31, 31);
	op = a64_field(word, 30, 30);
	set_flags = a64_field(word, 29, 29);
	rm = a64_field(word, 20, 16);
	option = a64_field(word, 15, 13);
	amount = a64_field(word, 12, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The bits 23 and 22 are 0, and the amount is at most 4. */
	if (a64_field(word, 23, 22) != 0 || amount > 4)
		return -1;

	/* CMN and CMP write the zero register; ADD and SUB may write the stack pointer. */
	if (set_flags == 1 && rd == A64_REG_31) {
		a64_text_string(text, op == 0 ? "cmn" : "cmp");
		stack_destination = 0;
	} else {
		a64_text_string(text, names[op * 2 + set_flags]);
		a64_text_general(text, rd, (int)sf, (int)(set_flags == 0));
		stack_destination = set_flags == 0 && rd == A64_REG_31;
	}

	a64_text_general(text, rn, (int)sf, 1);

	/* The index register is 64-bit for the extension UXTX and SXTX of a 64-bit instruction, otherwise 32-bit. */
	a64_text_general(text, rm, sf == 1 && (option & 3) == 3, 0);

	/* The plain shift of the register is written LSL when a stack pointer takes part. */
	plain = (sf == 1 && option == 3) || (sf == 0 && option == 2);
	if (plain && (stack_destination || rn == A64_REG_31)) {
		if (amount != 0) {
			a64_text_string(text, ", lsl #");
			a64_text_decimal(text, amount);
		}

		return 0;
	}

	a64_extended_register_operand(text, option, amount, (int)(amount != 0));
	return 0;
}

/*
 * Decodes ADC, ADCS, SBC and SBCS, with the aliases NGC and NGCS.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the diagram
 * "Add/subtract (with carry)" (sf, op, S, Rm, Rn, Rd) and the aliases NGC and
 * NGCS.
 */
static int
a64_decode_add_subtract_carry(
	uint32_t word,
	struct a64_text *text)
{
	static const char *const names[4] = { "adc", "adcs", "sbc", "sbcs" };
	unsigned int sf;
	unsigned int op;
	unsigned int set_flags;
	unsigned int rm;
	unsigned int rn;
	unsigned int rd;

	sf = a64_field(word, 31, 31);
	op = a64_field(word, 30, 30);
	set_flags = a64_field(word, 29, 29);
	rm = a64_field(word, 20, 16);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The bits 15 to 10 are 0 (the other values are the flag instructions, which are not known). */
	if (a64_field(word, 15, 10) != 0)
		return -1;

	/* NGC and NGCS subtract from the zero register. */
	if (op == 1 && rn == A64_REG_31) {
		a64_text_string(text, set_flags == 0 ? "ngc" : "ngcs");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rm, (int)sf, 0);
		return 0;
	}

	a64_text_string(text, names[op * 2 + set_flags]);
	a64_text_general(text, rd, (int)sf, 0);
	a64_text_general(text, rn, (int)sf, 0);
	a64_text_general(text, rm, (int)sf, 0);
	return 0;
}

/*
 * Decodes CCMN and CCMP of a register or of a 5-bit immediate.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the diagrams
 * "Conditional compare (register)" and "Conditional compare (immediate)" (sf,
 * op, S, Rm or imm5, cond, Rn, nzcv).
 */
static int
a64_decode_conditional_compare(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int sf;
	unsigned int op;
	unsigned int rm;
	unsigned int rn;

	sf = a64_field(word, 31, 31);
	op = a64_field(word, 30, 30);
	rm = a64_field(word, 20, 16);
	rn = a64_field(word, 9, 5);

	/* The flags are set, and the bits 10 and 4 are 0. */
	if (a64_field(word, 29, 29) != 1 || a64_field(word, 10, 10) != 0 || a64_field(word, 4, 4) != 0)
		return -1;

	a64_text_string(text, op == 0 ? "ccmn" : "ccmp");
	a64_text_general(text, rn, (int)sf, 0);
	if (a64_field(word, 11, 11) == 0)
		a64_text_general(text, rm, (int)sf, 0);
	else
		a64_text_immediate(text, (int64_t)rm);

	a64_text_immediate(text, (int64_t)a64_field(word, 3, 0));
	a64_text_condition(text, a64_field(word, 15, 12));
	return 0;
}

/*
 * Decodes CSEL, CSINC, CSINV and CSNEG, with the aliases CSET, CSETM, CINC, CINV
 * and CNEG that name the inverted condition.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the diagram
 * "Conditional select" (sf, op, S, Rm, cond, op2, Rn, Rd) and the conditions of
 * the aliases CSET, CSETM, CINC, CINV and CNEG in the instruction descriptions
 * of CSINC, CSINV and CSNEG.
 */
static int
a64_decode_conditional_select(
	uint32_t word,
	struct a64_text *text)
{
	static const char *const names[4] = { "csel", "csinc", "csinv", "csneg" };
	unsigned int sf;
	unsigned int op;
	unsigned int op2;
	unsigned int rm;
	unsigned int condition;
	unsigned int rn;
	unsigned int rd;

	sf = a64_field(word, 31, 31);
	op = a64_field(word, 30, 30);
	rm = a64_field(word, 20, 16);
	condition = a64_field(word, 15, 12);
	op2 = a64_field(word, 11, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The flags are not set, and the op2 field is 0 or 1. */
	if (a64_field(word, 29, 29) != 0 || op2 > 1)
		return -1;

	/* The aliases name the inverted condition, so they need a condition that has an inverse (not AL or NV). */
	if ((condition >> 1) != 7 && rn == rm) {
		/* CSET and CINC: CSINC of the zero register twice, and of one other register twice. */
		if (op == 0 && op2 == 1) {
			if (rm == A64_REG_31) {
				a64_text_string(text, "cset");
				a64_text_general(text, rd, (int)sf, 0);
			} else {
				a64_text_string(text, "cinc");
				a64_text_general(text, rd, (int)sf, 0);
				a64_text_general(text, rn, (int)sf, 0);
			}

			a64_text_condition(text, condition ^ 1);
			return 0;
		}

		/* CSETM and CINV: the same for CSINV. */
		if (op == 1 && op2 == 0) {
			if (rm == A64_REG_31) {
				a64_text_string(text, "csetm");
				a64_text_general(text, rd, (int)sf, 0);
			} else {
				a64_text_string(text, "cinv");
				a64_text_general(text, rd, (int)sf, 0);
				a64_text_general(text, rn, (int)sf, 0);
			}

			a64_text_condition(text, condition ^ 1);
			return 0;
		}

		/* CNEG: CSNEG of one register twice. */
		if (op == 1 && op2 == 1) {
			a64_text_string(text, "cneg");
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_general(text, rn, (int)sf, 0);
			a64_text_condition(text, condition ^ 1);
			return 0;
		}
	}

	a64_text_string(text, names[op * 2 + op2]);
	a64_text_general(text, rd, (int)sf, 0);
	a64_text_general(text, rn, (int)sf, 0);
	a64_text_general(text, rm, (int)sf, 0);
	a64_text_condition(text, condition);
	return 0;
}

/*
 * Decodes the data processing with two sources: UDIV, SDIV, the shifts and
 * rotates by a register (LSL, LSR, ASR and ROR) and the CRC instructions.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the diagram
 * "Data-processing (2 source)" (sf, S, Rm, opcode, Rn, Rd) and the instruction
 * descriptions of UDIV, SDIV, LSLV, LSRV, ASRV, RORV and the CRC32 instructions.
 */
static int
a64_decode_two_source(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int sf;
	unsigned int rm;
	unsigned int opcode;
	unsigned int rn;
	unsigned int rd;
	unsigned int size;
	unsigned int castagnoli;
	const char *name;

	sf = a64_field(word, 31, 31);
	rm = a64_field(word, 20, 16);
	opcode = a64_field(word, 15, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The flag-setting form is not known. */
	if (a64_field(word, 29, 29) != 0)
		return -1;

	/* The division and the shifts. */
	name = NULL;
	if (opcode == 2)
		name = "udiv";
	else if (opcode == 3)
		name = "sdiv";
	else if (opcode >= 8 && opcode <= 11)
		name = dis_arm64_shifts[opcode - 8];

	if (name != NULL) {
		a64_text_string(text, name);
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rn, (int)sf, 0);
		a64_text_general(text, rm, (int)sf, 0);
		return 0;
	}

	/* The CRC instructions: opcode 010 C ss, where the size ss 3 is the 64-bit form. */
	if ((opcode & 0x38) == 0x10) {
		size = opcode & 3;
		castagnoli = (opcode >> 2) & 1;
		if ((size == 3) != (sf == 1))
			return -1;

		a64_text_string(text, castagnoli ? "crc32c" : "crc32");
		a64_text_char(text, size == 0 ? 'b' : (size == 1 ? 'h' : (size == 2 ? 'w' : 'x')));
		a64_text_general(text, rd, 0, 0);
		a64_text_general(text, rn, 0, 0);
		a64_text_general(text, rm, (int)sf, 0);
		return 0;
	}

	return -1;
}

/*
 * Decodes the data processing with one source: RBIT, REV16, REV32, REV, CLZ,
 * CLS and the pointer authentication instructions.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the diagram
 * "Data-processing (1 source)" (sf, S, opcode2, opcode, Rn, Rd) and the
 * instruction descriptions of RBIT, REV16, REV32, REV, CLZ, CLS and the pointer
 * authentication instructions.
 */
static int
a64_decode_one_source(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int sf;
	unsigned int opcode2;
	unsigned int opcode;
	unsigned int rn;
	unsigned int rd;
	const char *name;

	sf = a64_field(word, 31, 31);
	opcode2 = a64_field(word, 20, 16);
	opcode = a64_field(word, 15, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The flag-setting form is not known. */
	if (a64_field(word, 29, 29) != 0)
		return -1;

	/* The reversals, CLZ and CLS. */
	if (opcode2 == 0) {
		if (opcode > 5)
			return -1;

		/* REV32 is only for 64 bits, and the 32-bit REV has the opcode 2. */
		if (sf == 0 && opcode == 3)
			return -1;

		name = dis_arm64_one_source[opcode];
		if (sf == 0 && opcode == 2)
			name = "rev";

		a64_text_string(text, name);
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rn, (int)sf, 0);
		return 0;
	}

	/* The pointer authentication instructions are 64-bit. */
	if (opcode2 != 1 || sf == 0 || opcode > 17)
		return -1;

	name = dis_arm64_pointer_authentication[opcode];
	if (name == NULL)
		return -1;

	/* The forms with a zero modifier (opcodes 8 to 15) and the XPAC instructions have no second register. */
	a64_text_string(text, name);
	a64_text_general(text, rd, 1, 0);
	if (opcode >= 8) {
		if (rn != A64_REG_31)
			return -1;

		return 0;
	}

	a64_text_general(text, rn, 1, 1);
	return 0;
}

/*
 * Decodes the multiplies: MADD, MSUB, SMADDL, SMSUBL, SMULH, UMADDL, UMSUBL and
 * UMULH, with the aliases MUL, MNEG, SMULL, SMNEGL, UMULL and UMNEGL.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the diagram
 * "Data-processing (3 source)" (sf, op54, op31, Rm, o0, Ra, Rn, Rd) and the
 * conditions of the aliases MUL, MNEG, SMULL, SMNEGL, UMULL and UMNEGL.
 */
static int
a64_decode_three_source(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int sf;
	unsigned int op31;
	unsigned int o0;
	unsigned int rm;
	unsigned int ra;
	unsigned int rn;
	unsigned int rd;
	int long_form;
	const char *name;

	sf = a64_field(word, 31, 31);
	op31 = a64_field(word, 23, 21);
	o0 = a64_field(word, 15, 15);
	rm = a64_field(word, 20, 16);
	ra = a64_field(word, 14, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* The bits 30 and 29 are 0. */
	if (a64_field(word, 30, 29) != 0)
		return -1;

	/* MADD and MSUB, 32-bit or 64-bit. */
	if (op31 == 0) {
		if (ra == A64_REG_31) {
			a64_text_string(text, o0 == 0 ? "mul" : "mneg");
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_general(text, rn, (int)sf, 0);
			a64_text_general(text, rm, (int)sf, 0);
			return 0;
		}

		a64_text_string(text, o0 == 0 ? "madd" : "msub");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_general(text, rn, (int)sf, 0);
		a64_text_general(text, rm, (int)sf, 0);
		a64_text_general(text, ra, (int)sf, 0);
		return 0;
	}

	/* The rest are 64-bit. */
	if (sf == 0)
		return -1;

	/* SMULH and UMULH: the high half of the product, with the register Ra all ones. */
	if (op31 == 2 || op31 == 6) {
		if (o0 != 0 || ra != 31)
			return -1;

		a64_text_string(text, op31 == 2 ? "smulh" : "umulh");
		a64_text_general(text, rd, 1, 0);
		a64_text_general(text, rn, 1, 0);
		a64_text_general(text, rm, 1, 0);
		return 0;
	}

	/* SMADDL, SMSUBL, UMADDL and UMSUBL multiply two 32-bit registers and add a 64-bit one. */
	long_form = 0;
	name = NULL;
	if (op31 == 1) {
		long_form = 1;
		name = o0 == 0 ? (ra == 31 ? "smull" : "smaddl") : (ra == 31 ? "smnegl" : "smsubl");
	} else if (op31 == 5) {
		long_form = 1;
		name = o0 == 0 ? (ra == 31 ? "umull" : "umaddl") : (ra == 31 ? "umnegl" : "umsubl");
	}

	if (long_form == 0)
		return -1;

	a64_text_string(text, name);
	a64_text_general(text, rd, 1, 0);
	a64_text_general(text, rn, 0, 0);
	a64_text_general(text, rm, 0, 0);
	if (ra != 31)
		a64_text_general(text, ra, 1, 0);

	return 0;
}

/*
 * Decodes the scalar floating-point instructions.  The vector instructions of
 * the same group are not known.
 *
 * Values referenced: [ARMARM] chapter "Data Processing -- Scalar Floating-Point
 * and Advanced SIMD", the table of the encoding groups (op0 in bits 31 to 28,
 * op1 in bits 24 to 23, op2 in bits 22 to 19, op3 in bits 18 to 10).
 */
static int
a64_decode_floating_point(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int low;

	/* The conversions to and from fixed point have bit 21 clear. */
	if ((word & 0x7F200000U) == 0x1E000000U)
		return a64_decode_fp_fixed_point(word, text);

	/* The multiply-adds with three sources. */
	if ((word & 0xFF000000U) == 0x1F000000U)
		return a64_decode_fp_three_source(word, text);

	/* The other scalar instructions have the bits 30 and 29 clear, the bits 28 to 24 11110 and bit 21 set. */
	if ((word & 0x7F200000U) != 0x1E200000U)
		return -1;

	/* The conversions between floating point and integer have the bits 15 to 10 clear (bit 31 is their sf). */
	if (a64_field(word, 15, 10) == 0)
		return a64_decode_fp_conversion(word, text);

	/* Every other form has bit 31 clear. */
	if (a64_field(word, 31, 31) != 0)
		return -1;

	/* The form is told by the low bits: 00 is one source, compare or immediate, the others have two sources and the conditions. */
	low = a64_field(word, 11, 10);
	if (low == 1)
		return a64_decode_fp_conditional_compare(word, text);

	if (low == 2)
		return a64_decode_fp_two_source(word, text);

	if (low == 3)
		return a64_decode_fp_conditional_select(word, text);

	if (a64_field(word, 14, 10) == 0x10)
		return a64_decode_fp_one_source(word, text);

	if (a64_field(word, 13, 10) == 8)
		return a64_decode_fp_compare(word, text);

	if (a64_field(word, 12, 10) == 4)
		return a64_decode_fp_immediate(word, text);

	return -1;
}

/*
 * Decodes the conversions between floating point and integer: SCVTF, UCVTF,
 * FMOV between a general and a floating-point register, and FCVTNS, FCVTNU,
 * FCVTAS, FCVTAU, FCVTPS, FCVTPU, FCVTMS, FCVTMU, FCVTZS and FCVTZU.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the diagram "Conversion between floating-point and integer"
 * (sf, S, ptype, rmode, opcode, Rn, Rd).
 */
static int
a64_decode_fp_conversion(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int sf;
	unsigned int type;
	unsigned int rmode;
	unsigned int opcode;
	unsigned int rn;
	unsigned int rd;
	int size;
	const char *name;

	sf = a64_field(word, 31, 31);
	type = a64_field(word, 23, 22);
	rmode = a64_field(word, 20, 19);
	opcode = a64_field(word, 18, 16);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	/* FMOV of the top half of a 128-bit register: type 2 with rmode 1 and a 64-bit general register. */
	if (type == 2) {
		if (sf != 1 || rmode != 1 || (opcode != 6 && opcode != 7))
			return -1;

		a64_text_string(text, "fmov");
		if (opcode == 6) {
			a64_text_general(text, rd, 1, 0);
			a64_text_separator(text);
			a64_text_char(text, 'v');
			a64_text_decimal(text, rn);
			a64_text_string(text, ".d[1]");
		} else {
			a64_text_separator(text);
			a64_text_char(text, 'v');
			a64_text_decimal(text, rd);
			a64_text_string(text, ".d[1]");
			a64_text_general(text, rn, 1, 0);
		}

		return 0;
	}

	size = a64_fp_type_size(type);
	if (size < 0)
		return -1;

	/* SCVTF and UCVTF convert an integer to floating point. */
	if (rmode == 0 && (opcode == 2 || opcode == 3)) {
		a64_text_string(text, opcode == 2 ? "scvtf" : "ucvtf");
		a64_text_scalar(text, rd, (unsigned int)size);
		a64_text_general(text, rn, (int)sf, 0);
		return 0;
	}

	/* FMOV between the registers: 32 bits with a half or a single, 64 bits with a half or a double. */
	if (rmode == 0 && (opcode == 6 || opcode == 7)) {
		if (sf == 0 && size == A64_SCALAR_D)
			return -1;

		if (sf == 1 && size == A64_SCALAR_S)
			return -1;

		a64_text_string(text, "fmov");
		if (opcode == 6) {
			a64_text_general(text, rd, (int)sf, 0);
			a64_text_scalar(text, rn, (unsigned int)size);
		} else {
			a64_text_scalar(text, rd, (unsigned int)size);
			a64_text_general(text, rn, (int)sf, 0);
		}

		return 0;
	}

	/* The conversions of floating point to integer. */
	if (opcode > 5)
		return -1;

	name = dis_arm64_fp_to_integer[rmode * 8 + opcode];
	if (name == NULL)
		return -1;

	a64_text_string(text, name);
	a64_text_general(text, rd, (int)sf, 0);
	a64_text_scalar(text, rn, (unsigned int)size);
	return 0;
}

/*
 * Decodes the conversions between floating point and fixed point: SCVTF, UCVTF,
 * FCVTZS and FCVTZU with the number of fraction bits.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the diagram "Conversion between floating-point and
 * fixed-point" (sf, S, ptype, rmode, opcode, scale, Rn, Rd), where the number of
 * fraction bits is 64 - scale.
 */
static int
a64_decode_fp_fixed_point(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int sf;
	unsigned int type;
	unsigned int rmode;
	unsigned int opcode;
	unsigned int scale;
	unsigned int rn;
	unsigned int rd;
	int size;

	sf = a64_field(word, 31, 31);
	type = a64_field(word, 23, 22);
	rmode = a64_field(word, 20, 19);
	opcode = a64_field(word, 18, 16);
	scale = a64_field(word, 15, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	size = a64_fp_type_size(type);
	if (size < 0)
		return -1;

	/* A 32-bit integer has 32 fraction bits at most. */
	if (sf == 0 && scale < 32)
		return -1;

	/* SCVTF and UCVTF read the integer, FCVTZS and FCVTZU write it. */
	if (rmode == 0 && (opcode == 2 || opcode == 3)) {
		a64_text_string(text, opcode == 2 ? "scvtf" : "ucvtf");
		a64_text_scalar(text, rd, (unsigned int)size);
		a64_text_general(text, rn, (int)sf, 0);
	} else if (rmode == 3 && (opcode == 0 || opcode == 1)) {
		a64_text_string(text, opcode == 0 ? "fcvtzs" : "fcvtzu");
		a64_text_general(text, rd, (int)sf, 0);
		a64_text_scalar(text, rn, (unsigned int)size);
	} else {
		return -1;
	}

	a64_text_immediate(text, (int64_t)64 - (int64_t)scale);
	return 0;
}

/*
 * Decodes the floating-point operations with one source: FMOV, FABS, FNEG, FSQRT,
 * the FRINT instructions and FCVT between precisions.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the diagram "Floating-point data-processing (1 source)" (M, S,
 * ptype, opcode, Rn, Rd).
 */
static int
a64_decode_fp_one_source(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int type;
	unsigned int opcode;
	unsigned int rn;
	unsigned int rd;
	int size;
	int destination;
	const char *name;

	type = a64_field(word, 23, 22);
	opcode = a64_field(word, 20, 15);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	size = a64_fp_type_size(type);
	if (size < 0)
		return -1;

	/* FCVT: the opcode 0001 and the type of the result. */
	if ((opcode >> 2) == 1) {
		destination = a64_fp_type_size(opcode & 3);
		if (destination < 0 || destination == size)
			return -1;

		a64_text_string(text, "fcvt");
		a64_text_scalar(text, rd, (unsigned int)destination);
		a64_text_scalar(text, rn, (unsigned int)size);
		return 0;
	}

	name = dis_arm64_fp_one_source[opcode];
	if (name == NULL)
		return -1;

	a64_text_string(text, name);
	a64_text_scalar(text, rd, (unsigned int)size);
	a64_text_scalar(text, rn, (unsigned int)size);
	return 0;
}

/*
 * Decodes FCMP and FCMPE of two registers or of a register and zero.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the diagram "Floating-point compare" (M, S, ptype, Rm, op, Rn,
 * opcode2).
 */
static int
a64_decode_fp_compare(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int type;
	unsigned int rm;
	unsigned int rn;
	unsigned int opcode2;
	int size;

	type = a64_field(word, 23, 22);
	rm = a64_field(word, 20, 16);
	rn = a64_field(word, 9, 5);
	opcode2 = a64_field(word, 4, 0);

	size = a64_fp_type_size(type);
	if (size < 0)
		return -1;

	/* The op field is 0, the low three bits of opcode2 are 0, and a compare with zero has the register field 0. */
	if (a64_field(word, 15, 14) != 0 || (opcode2 & 7) != 0)
		return -1;

	if ((opcode2 & 8) != 0 && rm != 0)
		return -1;

	a64_text_string(text, (opcode2 & 16) != 0 ? "fcmpe" : "fcmp");
	a64_text_scalar(text, rn, (unsigned int)size);
	if ((opcode2 & 8) != 0) {
		a64_text_separator(text);
		a64_text_string(text, "#0.0");
	} else {
		a64_text_scalar(text, rm, (unsigned int)size);
	}

	return 0;
}

/*
 * Decodes FMOV of an 8-bit floating-point immediate.  The value is
 * (-1)^s * (16 + f) / 16 * 2^e, with e from -3 to 4.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the diagram "Floating-point immediate" (M, S, ptype, imm8,
 * imm5, Rd) and the pseudocode function VFPExpandImm.
 */
static int
a64_decode_fp_immediate(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int type;
	unsigned int imm8;
	unsigned int rd;
	unsigned int mantissa;
	unsigned int fraction;
	unsigned int digits;
	unsigned int place;
	unsigned int exponent_bits;
	unsigned int count;
	char buffer[12];
	int exponent;
	int size;
	uint64_t numerator;
	uint64_t integer_part;
	uint64_t remainder;
	uint64_t divisor;
	uint64_t scaled;
	uint64_t power;

	type = a64_field(word, 23, 22);
	imm8 = a64_field(word, 20, 13);
	rd = a64_field(word, 4, 0);

	size = a64_fp_type_size(type);
	if (size < 0)
		return -1;

	/* The bits 9 to 5 are 0. */
	if (a64_field(word, 9, 5) != 0)
		return -1;

	/* The exponent: the bit b is inverted and copied, then the bits c and d. */
	exponent_bits = (imm8 >> 4) & 3;
	if (((imm8 >> 6) & 1) != 0)
		exponent = (int)exponent_bits - 3;
	else
		exponent = (int)exponent_bits + 1;

	/* The value is mantissa * 2^(exponent - 4) with the mantissa from 16 to 31. */
	mantissa = 16 + (imm8 & 15);
	numerator = mantissa;
	a64_text_string(text, "fmov");
	a64_text_scalar(text, rd, (unsigned int)size);
	a64_text_separator(text);
	a64_text_char(text, '#');
	if ((imm8 >> 7) != 0)
		a64_text_char(text, '-');

	/* Writes the exact decimal of numerator * 2^(exponent - 4): the integer part, and the fraction with 10^k / 2^k digits. */
	if (exponent >= 4) {
		numerator = numerator << (exponent - 4);
		a64_text_decimal(text, numerator);
		a64_text_string(text, ".0");
		return 0;
	}

	place = (unsigned int)(4 - exponent);
	divisor = (uint64_t)1 << place;
	integer_part = numerator >> place;
	remainder = numerator & (divisor - 1);
	a64_text_decimal(text, integer_part);
	a64_text_char(text, '.');

	/* The fraction remainder / 2^place is remainder * 5^place / 10^place. */
	power = 1;
	for (digits = 0;
	     digits < place;
	     digits++)
		power *= 5;

	scaled = remainder * power;

	/* Writes the digits, dropping the zeros at the end but keeping one digit. */
	fraction = place;
	while (fraction > 1 && (scaled % 10) == 0) {
		scaled /= 10;
		fraction--;
	}

	for (count = 0;
	     count < fraction;
	     count++) {
		buffer[count] = (char)('0' + (int)(scaled % 10));
		scaled /= 10;
	}

	while (count > 0) {
		count--;
		a64_text_char(text, buffer[count]);
	}

	return 0;
}

/*
 * Decodes FCCMP and FCCMPE.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the diagram "Floating-point conditional compare" (M, S, ptype,
 * Rm, cond, Rn, op, nzcv).
 */
static int
a64_decode_fp_conditional_compare(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int type;
	unsigned int rm;
	unsigned int rn;
	int size;

	type = a64_field(word, 23, 22);
	rm = a64_field(word, 20, 16);
	rn = a64_field(word, 9, 5);

	size = a64_fp_type_size(type);
	if (size < 0)
		return -1;

	a64_text_string(text, a64_field(word, 4, 4) != 0 ? "fccmpe" : "fccmp");
	a64_text_scalar(text, rn, (unsigned int)size);
	a64_text_scalar(text, rm, (unsigned int)size);
	a64_text_immediate(text, (int64_t)a64_field(word, 3, 0));
	a64_text_condition(text, a64_field(word, 15, 12));
	return 0;
}

/*
 * Decodes the floating-point operations with two sources: FMUL, FDIV, FADD,
 * FSUB, FMAX, FMIN, FMAXNM, FMINNM and FNMUL.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the diagram "Floating-point data-processing (2 source)" (M, S,
 * ptype, Rm, opcode, Rn, Rd).
 */
static int
a64_decode_fp_two_source(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int type;
	unsigned int rm;
	unsigned int rn;
	unsigned int rd;
	int size;
	const char *name;

	type = a64_field(word, 23, 22);
	rm = a64_field(word, 20, 16);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	size = a64_fp_type_size(type);
	if (size < 0)
		return -1;

	name = dis_arm64_fp_two_source[a64_field(word, 15, 12)];
	if (name == NULL)
		return -1;

	a64_text_string(text, name);
	a64_text_scalar(text, rd, (unsigned int)size);
	a64_text_scalar(text, rn, (unsigned int)size);
	a64_text_scalar(text, rm, (unsigned int)size);
	return 0;
}

/*
 * Decodes FCSEL.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the diagram "Floating-point conditional select" (M, S, ptype,
 * Rm, cond, Rn, Rd).
 */
static int
a64_decode_fp_conditional_select(
	uint32_t word,
	struct a64_text *text)
{
	unsigned int type;
	unsigned int rm;
	unsigned int rn;
	unsigned int rd;
	int size;

	type = a64_field(word, 23, 22);
	rm = a64_field(word, 20, 16);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	size = a64_fp_type_size(type);
	if (size < 0)
		return -1;

	a64_text_string(text, "fcsel");
	a64_text_scalar(text, rd, (unsigned int)size);
	a64_text_scalar(text, rn, (unsigned int)size);
	a64_text_scalar(text, rm, (unsigned int)size);
	a64_text_condition(text, a64_field(word, 15, 12));
	return 0;
}

/*
 * Decodes FMADD, FMSUB, FNMADD and FNMSUB.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the diagram "Floating-point data-processing (3 source)" (M, S,
 * ptype, o1, Rm, o0, Ra, Rn, Rd).
 */
static int
a64_decode_fp_three_source(
	uint32_t word,
	struct a64_text *text)
{
	static const char *const names[4] = { "fmadd", "fmsub", "fnmadd", "fnmsub" };
	unsigned int type;
	unsigned int rm;
	unsigned int ra;
	unsigned int rn;
	unsigned int rd;
	int size;

	type = a64_field(word, 23, 22);
	rm = a64_field(word, 20, 16);
	ra = a64_field(word, 14, 10);
	rn = a64_field(word, 9, 5);
	rd = a64_field(word, 4, 0);

	size = a64_fp_type_size(type);
	if (size < 0)
		return -1;

	a64_text_string(text, names[(a64_field(word, 21, 21) << 1) | a64_field(word, 15, 15)]);
	a64_text_scalar(text, rd, (unsigned int)size);
	a64_text_scalar(text, rn, (unsigned int)size);
	a64_text_scalar(text, rm, (unsigned int)size);
	a64_text_scalar(text, ra, (unsigned int)size);
	return 0;
}

/*
 * Returns the bits of a word from high down to low, as a number.
 */
static unsigned int
a64_field(
	uint32_t word,
	unsigned int high,
	unsigned int low)
{
	uint32_t mask;

	/* The mask of the width of the field; a field of all 32 bits is not asked for. */
	mask = ((uint32_t)1 << (high - low + 1)) - 1;
	return (unsigned int)((word >> low) & mask);
}

/*
 * Extends a number of the given width in bits with its sign.
 */
static int64_t
a64_sign_extend(
	uint64_t value,
	unsigned int width)
{
	uint64_t sign_bit;

	/* A value with the sign bit set is the negative of what is missing from the next power of two. */
	sign_bit = (uint64_t)1 << (width - 1);
	if ((value & sign_bit) != 0)
		return -(int64_t)(sign_bit * 2 - value);

	return (int64_t)value;
}

/*
 * Finds the value of a bitmask immediate: a run of ones of the length imms + 1,
 * rotated right by immr inside an element of the size the N bit and the
 * complement of imms give, and repeated to fill the register.  Returns 0, or -1
 * for the fields that are not a bitmask.
 *
 * Values referenced: [ARMARM] the pseudocode function DecodeBitMasks (immN,
 * imms, immr), with R = immr AND levels.
 */
static int
a64_bitmask(
	unsigned int sf,
	unsigned int n,
	unsigned int imms,
	unsigned int immr,
	uint64_t *value)
{
	unsigned int combined;
	unsigned int length;
	unsigned int size;
	unsigned int levels;
	unsigned int ones;
	unsigned int rotation;
	unsigned int datasize;
	uint64_t element;
	uint64_t mask;
	uint64_t result;
	unsigned int place;

	/* A 32-bit instruction has no 64-bit element. */
	if (sf == 0 && n != 0)
		return -1;

	/* The size of the element is the highest set bit of N followed by the complement of imms. */
	combined = (n << 6) | ((~imms) & 0x3F);
	length = 0;
	for (place = 0;
	     place < 7;
	     place++) {
		if (((combined >> place) & 1) != 0)
			length = place;
	}

	/* An element of one bit is not allocated, and neither is none. */
	if (combined == 0 || length < 1)
		return -1;

	size = 1U << length;
	levels = size - 1;

	/* A run that fills the element is not a bitmask. */
	if ((imms & levels) == levels)
		return -1;

	ones = (imms & levels) + 1;
	rotation = immr & levels;
	datasize = sf ? 64 : 32;
	mask = size == 64 ? ~(uint64_t)0 : (((uint64_t)1 << size) - 1);

	/* The run of ones, rotated right inside the element. */
	element = (((uint64_t)1 << ones) - 1);
	if (rotation != 0)
		element = ((element >> rotation) | (element << (size - rotation))) & mask;

	/* The element is repeated to fill the register. */
	result = 0;
	for (place = 0;
	     place < datasize;
	     place += size)
		result |= element << place;

	*value = result;
	return 0;
}

/*
 * Tells whether a value is made by one MOVZ or by one MOVN: only one 16-bit part
 * of it is not zero, or only one is not all ones.
 *
 * Values referenced: [ARMARM] the conditions of the alias MOV (wide immediate)
 * in the instruction descriptions of MOVZ and MOVN, and of the alias MOV
 * (bitmask immediate) in the one of ORR (immediate).
 */
static int
a64_wide_move_representable(
	uint64_t value,
	unsigned int datasize)
{
	unsigned int place;
	unsigned int zero_parts;
	unsigned int ones_parts;
	unsigned int parts;
	unsigned int piece;

	parts = datasize / 16;
	zero_parts = 0;
	ones_parts = 0;

	/* Counts the 16-bit parts that are all zeros and those that are all ones. */
	for (place = 0;
	     place < parts;
	     place++) {
		piece = (unsigned int)((value >> (place * 16)) & 0xFFFF);
		if (piece == 0)
			zero_parts++;

		if (piece == 0xFFFF)
			ones_parts++;
	}

	/* MOVZ needs every part but one to be zeros, MOVN needs every part but one to be ones. */
	if (zero_parts + 1 >= parts)
		return 1;

	if (ones_parts + 1 >= parts)
		return 1;

	return 0;
}

/*
 * Returns the size class of the floating-point type field (0 single, 1 double, 3
 * half), or -1 for the type that is not allocated.
 *
 * Values referenced: [ARMARM] "Data Processing -- Scalar Floating-Point and
 * Advanced SIMD", the ptype field of the floating-point diagrams (00 single, 01
 * double, 11 half).
 */
static int
a64_fp_type_size(
	unsigned int type)
{
	if (type == 0)
		return A64_SCALAR_S;

	if (type == 1)
		return A64_SCALAR_D;

	if (type == 3)
		return A64_SCALAR_H;

	return -1;
}

/*
 * Writes a memory operand: the base register in brackets and the offset, with
 * the write-back mark of the pre-index form.  An offset of 0 is left out unless
 * show_zero says otherwise.
 *
 * Values referenced: [ARMARM] "Loads and Stores", the assembler symbols of the
 * addressing modes of the load and store instructions (the offset, pre-indexed
 * and post-indexed forms).
 */
static void
a64_memory_operand(
	struct a64_text *text,
	unsigned int base,
	int64_t offset,
	int show_zero,
	int pre_index)
{
	a64_text_separator(text);
	a64_text_char(text, '[');
	a64_text_register(text, base, 1, 1);
	if (offset != 0 || show_zero != 0) {
		a64_text_string(text, ", #");
		a64_text_signed(text, offset);
	}

	a64_text_char(text, ']');
	if (pre_index != 0)
		a64_text_char(text, '!');
}

/*
 * Writes the extension of a register inside a memory operand or after the
 * second source of ADD: a comma, the name and the amount.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register" and "Loads and
 * Stores", the option field (UXTB, UXTH, UXTW, LSL or UXTX, SXTB, SXTH, SXTW,
 * SXTX) of the extended register forms.
 */
static void
a64_extended_register_operand(
	struct a64_text *text,
	unsigned int option,
	unsigned int amount,
	int show_amount)
{
	a64_text_string(text, ", ");
	a64_text_string(text, dis_arm64_extends[option]);
	if (show_amount != 0) {
		a64_text_string(text, " #");
		a64_text_decimal(text, amount);
	}
}

/*
 * Writes the shift of a shifted register: nothing for LSL by 0, otherwise a
 * comma, the shift and its amount.
 *
 * Values referenced: [ARMARM] "Data Processing -- Register", the shift field of
 * the shifted register forms (LSL, LSR, ASR, ROR).
 */
static void
a64_shift_operand(
	struct a64_text *text,
	unsigned int shift,
	unsigned int amount)
{
	/* LSL by 0 is not written. */
	if (shift == 0 && amount == 0)
		return;

	a64_text_string(text, ", ");
	a64_text_string(text, dis_arm64_shifts[shift]);
	a64_text_string(text, " #");
	a64_text_decimal(text, amount);
}

/*
 * Writes the prefetch operation of PRFM: the name made of the type, the target
 * cache level and the policy, or the number when a field is not allocated.
 *
 * Values referenced: [ARMARM] the instruction description of PRFM, the table of
 * the prefetch operation (type in bits 4 to 3, target in bits 2 to 1, policy in
 * bit 0).
 */
static void
a64_prefetch_operand(
	struct a64_text *text,
	unsigned int number)
{
	static const char *const types[3] = { "pld", "pli", "pst" };
	static const char *const levels[3] = { "l1", "l2", "l3" };
	unsigned int type;
	unsigned int target;

	type = number >> 3;
	target = (number >> 1) & 3;
	a64_text_separator(text);

	/* A type or target that is not allocated is written as a number. */
	if (type > 2 || target > 2) {
		a64_text_char(text, '#');
		a64_text_decimal(text, number);
		return;
	}

	a64_text_string(text, types[type]);
	a64_text_string(text, levels[target]);
	a64_text_string(text, (number & 1) != 0 ? "strm" : "keep");
}

/*
 * Adds a string to the text, cutting it off when the buffer is full.
 */
static void
a64_text_string(
	struct a64_text *text,
	const char *string)
{
	/* Copies one character at a time while there is room. */
	while (*string != '\0') {
		a64_text_char(text, *string);
		string++;
	}
}

/*
 * Adds one character to the text, unless the buffer is full.
 */
static void
a64_text_char(
	struct a64_text *text,
	char character)
{
	/* A buffer of no size takes nothing. */
	if (text->size == 0)
		return;

	/* Keeps one place for the terminating zero. */
	if (text->length + 1 >= text->size)
		return;

	text->data[text->length] = character;
	text->length++;
	text->data[text->length] = '\0';
}

/*
 * Adds an unsigned number in decimal.
 */
static void
a64_text_decimal(
	struct a64_text *text,
	uint64_t value)
{
	char digits[20];
	int count;

	/* Collects the digits from the least significant. */
	count = 0;
	do {
		digits[count] = (char)('0' + (int)(value % 10));
		count++;
		value /= 10;
	} while (value != 0);

	/* Writes them from the most significant. */
	while (count > 0) {
		count--;
		a64_text_char(text, digits[count]);
	}
}

/*
 * Adds a signed number in decimal, with a minus sign when it is negative.
 */
static void
a64_text_signed(
	struct a64_text *text,
	int64_t value)
{
	/* A negative number is written as its magnitude after a minus sign. */
	if (value < 0) {
		a64_text_char(text, '-');
		a64_text_decimal(text, (uint64_t)0 - (uint64_t)value);
		return;
	}

	a64_text_decimal(text, (uint64_t)value);
}

/*
 * Adds a number as 0x and lower case hexadecimal digits with no leading zero.
 */
static void
a64_text_hex(
	struct a64_text *text,
	uint64_t value)
{
	char digits[16];
	int count;

	/* Collects the digits from the least significant. */
	count = 0;
	do {
		digits[count] = "0123456789abcdef"[value & 15];
		count++;
		value >>= 4;
	} while (value != 0);

	/* Writes them from the most significant. */
	a64_text_string(text, "0x");
	while (count > 0) {
		count--;
		a64_text_char(text, digits[count]);
	}
}

/*
 * Starts an operand: a space after the mnemonic, a comma and a space after
 * another operand.
 */
static void
a64_text_separator(
	struct a64_text *text)
{
	if (text->operands == 0)
		a64_text_char(text, ' ');
	else
		a64_text_string(text, ", ");

	text->operands++;
}

/*
 * Writes the name of a general register.  The number 31 is the stack pointer
 * when stack is set, the zero register otherwise.
 */
static void
a64_text_register(
	struct a64_text *text,
	unsigned int number,
	int is64,
	int stack)
{
	/* The register 31 is the stack pointer or the zero register. */
	if (number == A64_REG_31) {
		if (stack != 0) {
			if (is64 == 0)
				a64_text_char(text, 'w');

			a64_text_string(text, "sp");
		} else {
			a64_text_char(text, is64 != 0 ? 'x' : 'w');
			a64_text_string(text, "zr");
		}

		return;
	}

	a64_text_char(text, is64 != 0 ? 'x' : 'w');
	a64_text_decimal(text, number);
}

/*
 * Writes a general register operand.
 */
static void
a64_text_general(
	struct a64_text *text,
	unsigned int number,
	int is64,
	int stack)
{
	a64_text_separator(text);
	a64_text_register(text, number, is64, stack);
}

/*
 * Writes a floating-point register operand of the size class b, h, s, d or q.
 */
static void
a64_text_scalar(
	struct a64_text *text,
	unsigned int number,
	unsigned int size)
{
	a64_text_separator(text);
	a64_text_char(text, "bhsdq"[size]);
	a64_text_decimal(text, number);
}

/*
 * Writes a signed immediate operand, as a hash sign and a decimal number.
 */
static void
a64_text_immediate(
	struct a64_text *text,
	int64_t value)
{
	a64_text_separator(text);
	a64_text_char(text, '#');
	a64_text_signed(text, value);
}

/*
 * Writes an unsigned immediate operand in decimal.
 */
static void
a64_text_unsigned_immediate(
	struct a64_text *text,
	uint64_t value)
{
	a64_text_separator(text);
	a64_text_char(text, '#');
	a64_text_decimal(text, value);
}

/*
 * Writes an unsigned immediate operand in hexadecimal.
 */
static void
a64_text_hex_immediate(
	struct a64_text *text,
	uint64_t value)
{
	a64_text_separator(text);
	a64_text_char(text, '#');
	a64_text_hex(text, value);
}

/*
 * Writes the address a branch or a literal load names, as an absolute number.
 */
static void
a64_text_target(
	struct a64_text *text,
	uint64_t target)
{
	a64_text_separator(text);
	a64_text_hex(text, target);
	text->has_reference = 1;
	text->reference = target;
}

/*
 * Writes a condition code operand.
 */
static void
a64_text_condition(
	struct a64_text *text,
	unsigned int condition)
{
	a64_text_separator(text);
	a64_text_string(text, dis_arm64_conditions[condition]);
}

/*
 * Writes a word that is not an instruction the decoder knows, as the directive
 * that the assembler reads back to the same four bytes.
 */
static void
a64_text_word_data(
	struct a64_text *text,
	uint32_t word)
{
	int shift;

	a64_text_string(text, ".word 0x");

	/* Eight hexadecimal digits, from the most significant. */
	for (shift = 28;
	     shift >= 0;
	     shift -= 4)
		a64_text_char(text, "0123456789abcdef"[(word >> shift) & 15]);
}
