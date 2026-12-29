/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The independent arm64 decoder of the round-trip tests, written from the
 * architecture reference without reading the encoder.
 *
 * The decoder chooses the group of an instruction word by the bit fields of
 * the top-level encoding table (op0, bits 28:25), then the instruction by the
 * fields of its group, and so is keyed by bits and not by mnemonic.  It
 * returns the instruction as the encoder takes it: the preferred alias of the
 * architecture where the encoder has the alias (mov of registers, cmp, tst,
 * neg, mvn, mul, lsl, lsr, asr, sxt, uxt and cset), and the movz, movn and
 * orr spellings for the wide and bitmask immediates, so that encoding what
 * was decoded gives the word back.  A word outside the instructions the
 * encoder writes is refused.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "arm64/a64.h"
#include "tests/a64dec.h"

/* How the register number 31 is read: as the zero register, as the stack pointer, or (for floating point) as V31. */
#define A64DEC_ZR	0
#define A64DEC_SP	1
#define A64DEC_FP	2

static unsigned a64dec_field(uint32_t word, unsigned high, unsigned low);
static int64_t a64dec_sign_extend(uint64_t value, unsigned bits);
static void a64dec_start(struct a64dec_inst *out, const char *mnemonic);
static void a64dec_register(struct a64_asm_operand *operand, unsigned number, unsigned size, int reading);
static void a64dec_immediate(struct a64_asm_operand *operand, int64_t value);
static void a64dec_target(struct a64_asm_operand *operand, int64_t offset);
static void a64dec_shift(struct a64dec_inst *out, unsigned type, unsigned amount);
static void a64dec_memory(struct a64_asm_operand *operand, unsigned base, unsigned mode, int64_t offset);
static int a64dec_bitmask_decode(unsigned n, unsigned imms, unsigned immr, unsigned width, uint64_t *value);
static int a64dec_data_imm(uint32_t word, struct a64dec_inst *out);
static int a64dec_pc_relative(uint32_t word, struct a64dec_inst *out);
static int a64dec_add_sub_immediate(uint32_t word, struct a64dec_inst *out);
static int a64dec_logical_immediate(uint32_t word, struct a64dec_inst *out);
static int a64dec_move_wide(uint32_t word, struct a64dec_inst *out);
static int a64dec_bitfield(uint32_t word, struct a64dec_inst *out);
static int a64dec_extract(uint32_t word, struct a64dec_inst *out);
static int a64dec_branch_system(uint32_t word, struct a64dec_inst *out);
static int a64dec_system(uint32_t word, struct a64dec_inst *out);
static int a64dec_load_store(uint32_t word, struct a64dec_inst *out);
static int a64dec_exclusive_ordered(uint32_t word, struct a64dec_inst *out);
static int a64dec_pair(uint32_t word, struct a64dec_inst *out);
static int a64dec_register_access(uint32_t word, struct a64dec_inst *out);
static int a64dec_data_reg(uint32_t word, struct a64dec_inst *out);
static int a64dec_logical_shifted(uint32_t word, struct a64dec_inst *out);
static int a64dec_add_sub_register(uint32_t word, struct a64dec_inst *out);
static int a64dec_two_source(uint32_t word, struct a64dec_inst *out);
static int a64dec_one_source(uint32_t word, struct a64dec_inst *out);
static int a64dec_conditional_select(uint32_t word, struct a64dec_inst *out);
static int a64dec_three_source(uint32_t word, struct a64dec_inst *out);
static int a64dec_fp(uint32_t word, struct a64dec_inst *out);
static int a64dec_fp_integer(uint32_t word, struct a64dec_inst *out);

/*
 * The names of the conditional branches by condition code, in the spelling the decoder returns.
 */
static const char *const a64dec_branch_names[15] = {
	"b.eq", "b.ne", "b.hs", "b.lo", "b.mi", "b.pl", "b.vs", "b.vc",
	"b.hi", "b.ls", "b.ge", "b.lt", "b.gt", "b.le", "b.al"
};

/*
 * Decodes one instruction word at address: 0, or -1 for an encoding outside the subset.
 *
 * Values referenced: [ARMARM] the top-level encoding table of the A64
 * instruction set (op0 = bits 28:25: 100x data processing (immediate), 101x
 * branches, exception generating and system, x1x0 loads and stores, x101
 * data processing (register), x111 scalar floating point and Advanced SIMD).
 * The PC-relative operands are returned as byte offsets from the
 * instruction, so the address is not needed.
 */
int
a64dec_decode(
	uint32_t word,
	uint64_t address,
	struct a64dec_inst *out)
{
	unsigned op0;
	int status;

	/* The address is not used: a target is returned as the offset from the instruction. */
	ZC_UNUSED_PARAMETER(address);

	/* Starts from an instruction that is nothing yet. */
	memset(out, 0, sizeof(*out));

	/* Chooses the group by op0. */
	op0 = a64dec_field(word, 28, 25);
	status = -1;
	switch (op0) {
	case 8:
	case 9:
		status = a64dec_data_imm(word, out);
		break;

	case 10:
	case 11:
		status = a64dec_branch_system(word, out);
		break;

	case 4:
	case 6:
	case 12:
	case 14:
		status = a64dec_load_store(word, out);
		break;

	case 5:
	case 13:
		status = a64dec_data_reg(word, out);
		break;

	case 7:
	case 15:
		status = a64dec_fp(word, out);
		break;

	default:
		/* The other groups (reserved, SVE and SME) hold no instruction of the subset. */
		break;
	}

	/* Reports whether the word is an instruction of the subset. */
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Returns the bits high down to low of a word.
 */
static unsigned
a64dec_field(
	uint32_t word,
	unsigned high,
	unsigned low)
{
	uint32_t mask;

	/* A field of the full word needs no mask. */
	if (high - low == 31)
		return (unsigned)word;

	/* Shifts the field down and keeps its width. */
	mask = ((uint32_t)1 << (high - low + 1)) - 1;
	return (unsigned)((word >> low) & mask);
}

/*
 * Sign-extends a value of that many bits.
 */
static int64_t
a64dec_sign_extend(
	uint64_t value,
	unsigned bits)
{
	uint64_t sign;

	/* A set top bit subtracts the range of the field. */
	sign = (uint64_t)1 << (bits - 1);
	if ((value & sign) != 0)
		return (int64_t)value - (int64_t)((uint64_t)1 << bits);

	/* A clear top bit leaves the value as it is. */
	return (int64_t)value;
}

/*
 * Starts the decoded instruction with its mnemonic.
 */
static void
a64dec_start(
	struct a64dec_inst *out,
	const char *mnemonic)
{
	/* The mnemonics are short, and the field holds 15 characters. */
	strncpy(out->mnemonic, mnemonic, sizeof(out->mnemonic) - 1);
	out->mnemonic[sizeof(out->mnemonic) - 1] = '\0';
	out->operand_count = 0;
}

/*
 * Fills a register operand: the number, the size in bytes and how 31 is read.
 */
static void
a64dec_register(
	struct a64_asm_operand *operand,
	unsigned number,
	unsigned size,
	int reading)
{
	/* Starts from an operand that is nothing yet. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = A64_OPD_REG;
	operand->size = size;

	/* A floating-point register is V0..V31. */
	if (reading == A64DEC_FP) {
		operand->reg = A64_V0 + number;
		operand->is_fp = 1;
		return;
	}

	/* Number 31 of a general register is the zero register or the stack pointer. */
	if (number == 31) {
		operand->reg = A64_XZR;
		if (reading == A64DEC_SP)
			operand->reg = A64_SP;
		return;
	}
	operand->reg = A64_X0 + number;
}

/*
 * Fills an immediate operand with a number.
 */
static void
a64dec_immediate(
	struct a64_asm_operand *operand,
	int64_t value)
{
	/* The immediate is a constant with no modifier. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = A64_OPD_IMM;
	operand->expr.is_constant = 1;
	operand->expr.value = value;
}

/*
 * Fills a target operand with the byte offset from the instruction.
 */
static void
a64dec_target(
	struct a64_asm_operand *operand,
	int64_t offset)
{
	/* The target is a constant: the offset the instruction encodes. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = A64_OPD_TARGET;
	operand->expr.is_constant = 1;
	operand->expr.value = offset;
}

/*
 * Appends a shift operand when the shift is not "lsl #0".
 */
static void
a64dec_shift(
	struct a64dec_inst *out,
	unsigned type,
	unsigned amount)
{
	struct a64_asm_operand *operand;

	/* No shift at all is the same word as lsl #0. */
	if (type == 0 && amount == 0)
		return;

	/* Appends the shift. */
	operand = &out->op[out->operand_count];
	memset(operand, 0, sizeof(*operand));
	operand->kind = A64_OPD_SHIFT;
	operand->shift_type = type;
	operand->shift_amount = amount;
	out->operand_count++;
}

/*
 * Fills a memory operand: the base register (31 is the stack pointer), the mode and the offset.
 */
static void
a64dec_memory(
	struct a64_asm_operand *operand,
	unsigned base,
	unsigned mode,
	int64_t offset)
{
	/* The base is a 64-bit register or the stack pointer. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = A64_OPD_MEM;
	operand->mem_mode = mode;
	operand->reg = A64_SP;
	if (base != 31)
		operand->reg = A64_X0 + base;
	operand->expr.is_constant = 1;
	operand->expr.value = offset;
}

/*
 * Decodes N, imms and immr of a logical immediate for a register width: 0 with the value, or -1 when the combination is reserved.
 *
 * Procedure referenced: [ARMARM] DecodeBitMasks (the pseudocode of the shared
 * functions): the highest set bit of N:NOT(imms) gives the element size, imms
 * counts the ones of the element less one, immr rotates the element right,
 * and the element is replicated over the register.
 */
static int
a64dec_bitmask_decode(
	unsigned n,
	unsigned imms,
	unsigned immr,
	unsigned width,
	uint64_t *value)
{
	uint64_t element;
	uint64_t mask;
	uint64_t result;
	unsigned combined;
	unsigned length;
	unsigned size;
	unsigned levels;
	unsigned ones;
	unsigned rotation;
	unsigned position;

	/* The highest set bit of the 7-bit N:NOT(imms) is the base-2 logarithm of the element size. */
	combined = (n << 6) | (~imms & 0x3F);
	length = 0;
	while (combined >> (length + 1) != 0)
		length++;
	if (length < 1)
		return -1;

	/* The element must fit the register, and an all-ones run is reserved. */
	size = 1U << length;
	if (size > width)
		return -1;
	levels = size - 1;
	if ((imms & levels) == levels)
		return -1;
	ones = (imms & levels) + 1;
	rotation = immr & levels;

	/* The element is a run of ones rotated right within its size. */
	element = ((uint64_t)1 << ones) - 1;
	if (rotation != 0) {
		mask = ~(uint64_t)0;
		if (size < 64)
			mask = ((uint64_t)1 << size) - 1;
		element = ((element >> rotation) | (element << (size - rotation))) & mask;
	}

	/* Replicates the element over the width. */
	result = 0;
	for (position = 0;
	     position < width;
	     position += size)
		result |= element << position;
	*value = result;

	/* Succeeded: the value is decoded. */
	return 0;
}

/*
 * Decodes the data-processing (immediate) group (bits 28:25 = 100x).
 *
 * Values referenced: [ARMARM] C4.1.2 Data Processing -- Immediate: bits
 * 25:23 select PC-relative addressing (00x), add and subtract (010), logical
 * (100), move wide (101) and bitfield (110) instructions.
 */
static int
a64dec_data_imm(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned op1;
	int status;

	/* Chooses the class by bits 25:23. */
	op1 = a64dec_field(word, 25, 23);
	status = -1;
	switch (op1) {
	case 0:
	case 1:
		status = a64dec_pc_relative(word, out);
		break;

	case 2:
		status = a64dec_add_sub_immediate(word, out);
		break;

	case 4:
		status = a64dec_logical_immediate(word, out);
		break;

	case 5:
		status = a64dec_move_wide(word, out);
		break;

	case 6:
		status = a64dec_bitfield(word, out);
		break;

	case 7:
		status = a64dec_extract(word, out);
		break;

	default:
		/* The add and subtract with tags instructions are not in the subset. */
		break;
	}

	/* Reports whether the class decoded the word. */
	if (status != 0)
		return -1;

	/* Succeeded: the word is decoded. */
	return 0;
}

/*
 * Decodes ADR and ADRP: immlo at bits 30:29, immhi at 23:5, op (page) at bit 31.
 */
static int
a64dec_pc_relative(
	uint32_t word,
	struct a64dec_inst *out)
{
	int64_t offset;
	unsigned immediate;
	unsigned page;

	/* The 21-bit signed immediate, immhi:immlo. */
	immediate = (a64dec_field(word, 23, 5) << 2) | a64dec_field(word, 30, 29);
	offset = a64dec_sign_extend(immediate, 21);
	page = a64dec_field(word, 31, 31);

	/* ADRP counts pages, ADR bytes. */
	a64dec_start(out, "adr");
	if (page) {
		a64dec_start(out, "adrp");
		offset = offset * 4096;
	}
	a64dec_register(&out->op[0], a64dec_field(word, 4, 0), 8, A64DEC_ZR);
	a64dec_target(&out->op[1], offset);
	out->operand_count = 2;

	/* Succeeded: the address instruction is decoded. */
	return 0;
}

/*
 * Decodes ADD and SUB with an immediate, and the CMP, CMN and MOV aliases.
 */
static int
a64dec_add_sub_immediate(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned sf;
	unsigned op;
	unsigned set_flags;
	unsigned shift;
	unsigned immediate;
	unsigned rd;
	unsigned rn;
	unsigned size;

	/* The fields: sf, op (subtract), S (set flags), sh (shift by 12), imm12, Rn, Rd. */
	sf = a64dec_field(word, 31, 31);
	op = a64dec_field(word, 30, 30);
	set_flags = a64dec_field(word, 29, 29);
	shift = a64dec_field(word, 22, 22);
	immediate = a64dec_field(word, 21, 10);
	rn = a64dec_field(word, 9, 5);
	rd = a64dec_field(word, 4, 0);
	size = 4;
	if (sf)
		size = 8;

	/* The forms that set the flags exist as aliases only when they compare: Rd is the zero register. */
	if (set_flags) {
		if (rd != 31)
			return -1;
		a64dec_start(out, "cmn");
		if (op)
			a64dec_start(out, "cmp");
		a64dec_register(&out->op[0], rn, size, A64DEC_SP);
		a64dec_immediate(&out->op[1], immediate);
		out->operand_count = 2;
		if (shift) {
			out->operand_count = 3;
			memset(&out->op[2], 0, sizeof(out->op[2]));
			out->op[2].kind = A64_OPD_SHIFT;
			out->op[2].shift_amount = 12;
		}
		return 0;
	}

	/* An add of 0 with the stack pointer on either side is the preferred alias mov. */
	if (op == 0 && immediate == 0 && shift == 0 && (rd == 31 || rn == 31)) {
		a64dec_start(out, "mov");
		a64dec_register(&out->op[0], rd, size, A64DEC_SP);
		a64dec_register(&out->op[1], rn, size, A64DEC_SP);
		out->operand_count = 2;
		return 0;
	}

	/* The plain add or sub, both registers possibly the stack pointer. */
	a64dec_start(out, "add");
	if (op)
		a64dec_start(out, "sub");
	a64dec_register(&out->op[0], rd, size, A64DEC_SP);
	a64dec_register(&out->op[1], rn, size, A64DEC_SP);
	a64dec_immediate(&out->op[2], immediate);
	out->operand_count = 3;
	if (shift) {
		out->operand_count = 4;
		memset(&out->op[3], 0, sizeof(out->op[3]));
		out->op[3].kind = A64_OPD_SHIFT;
		out->op[3].shift_amount = 12;
	}

	/* Succeeded: the add or subtract is decoded. */
	return 0;
}

/*
 * Decodes AND, ORR and EOR with a bitmask immediate, and the TST alias of ANDS.
 */
static int
a64dec_logical_immediate(
	uint32_t word,
	struct a64dec_inst *out)
{
	uint64_t value;
	unsigned sf;
	unsigned opc;
	unsigned n;
	unsigned rd;
	unsigned rn;
	unsigned size;
	int status;

	/* The fields: sf, opc, N, immr, imms, Rn, Rd. */
	sf = a64dec_field(word, 31, 31);
	opc = a64dec_field(word, 30, 29);
	n = a64dec_field(word, 22, 22);
	rn = a64dec_field(word, 9, 5);
	rd = a64dec_field(word, 4, 0);
	size = 4;
	if (sf)
		size = 8;

	/* A 32-bit operation with N set is reserved. */
	if (!sf && n)
		return -1;
	status = a64dec_bitmask_decode(n, a64dec_field(word, 15, 10), a64dec_field(word, 21, 16), size * 8, &value);
	if (status != 0)
		return -1;

	/* ANDS with the zero register as the destination is the alias TST; other ANDS is not in the subset. */
	if (opc == 3) {
		if (rd != 31)
			return -1;
		a64dec_start(out, "tst");
		a64dec_register(&out->op[0], rn, size, A64DEC_ZR);
		a64dec_immediate(&out->op[1], (int64_t)value);
		out->operand_count = 2;
		return 0;
	}

	/* AND, ORR and EOR: the destination may be the stack pointer, the source is the zero register at 31. */
	a64dec_start(out, "and");
	if (opc == 1)
		a64dec_start(out, "orr");
	if (opc == 2)
		a64dec_start(out, "eor");
	a64dec_register(&out->op[0], rd, size, A64DEC_SP);
	a64dec_register(&out->op[1], rn, size, A64DEC_ZR);
	a64dec_immediate(&out->op[2], (int64_t)value);
	out->operand_count = 3;

	/* Succeeded: the logical immediate is decoded. */
	return 0;
}

/*
 * Decodes MOVN, MOVZ and MOVK.
 */
static int
a64dec_move_wide(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned sf;
	unsigned opc;
	unsigned hw;
	unsigned size;

	/* The fields: sf, opc, hw, imm16, Rd. */
	sf = a64dec_field(word, 31, 31);
	opc = a64dec_field(word, 30, 29);
	hw = a64dec_field(word, 22, 21);
	size = 4;
	if (sf)
		size = 8;

	/* Opcode 01 is reserved, and a 32-bit move shifts by 0 or 16 only. */
	if (opc == 1)
		return -1;
	if (!sf && hw > 1)
		return -1;

	/* opc 00 is MOVN, 10 is MOVZ, 11 is MOVK. */
	a64dec_start(out, "movn");
	if (opc == 2)
		a64dec_start(out, "movz");
	if (opc == 3)
		a64dec_start(out, "movk");
	a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, A64DEC_ZR);
	a64dec_immediate(&out->op[1], a64dec_field(word, 20, 5));
	out->operand_count = 2;

	/* A non-zero position is written as lsl. */
	if (hw != 0) {
		out->operand_count = 3;
		memset(&out->op[2], 0, sizeof(out->op[2]));
		out->op[2].kind = A64_OPD_SHIFT;
		out->op[2].shift_amount = 16 * hw;
	}

	/* Succeeded: the move is decoded. */
	return 0;
}

/*
 * Decodes SBFM and UBFM into asr, lsr, lsl, sxtb, sxth, sxtw, uxtb and uxth.
 *
 * Values referenced: [ARMARM] the Alias conditions of SBFM (ASR when imms is
 * the last bit; SXTB, SXTH, SXTW when immr is 0 and imms is 7, 15 or 31) and of
 * UBFM (LSR when imms is the last bit; LSL when imms + 1 equals immr; UXTB and
 * UXTH when immr is 0 and imms is 7 or 15).
 */
static int
a64dec_bitfield(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned sf;
	unsigned opc;
	unsigned n;
	unsigned immr;
	unsigned imms;
	unsigned rn;
	unsigned rd;
	unsigned size;
	unsigned last;

	/* The fields: sf, opc, N, immr, imms, Rn, Rd. */
	sf = a64dec_field(word, 31, 31);
	opc = a64dec_field(word, 30, 29);
	n = a64dec_field(word, 22, 22);
	immr = a64dec_field(word, 21, 16);
	imms = a64dec_field(word, 15, 10);
	rn = a64dec_field(word, 9, 5);
	rd = a64dec_field(word, 4, 0);
	size = 4;
	last = 31;
	if (sf) {
		size = 8;
		last = 63;
	}

	/* N must equal sf, and BFM (opc 01) is not in the subset. */
	if (n != sf)
		return -1;
	if (opc == 1 || opc == 3)
		return -1;
	if (!sf && ((immr & 0x20) != 0 || (imms & 0x20) != 0))
		return -1;

	/* The shift aliases come first: asr and lsr when the field reaches the top bit. */
	if (imms == last) {
		a64dec_start(out, "lsr");
		if (opc == 0)
			a64dec_start(out, "asr");
		a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
		a64dec_register(&out->op[1], rn, size, A64DEC_ZR);
		a64dec_immediate(&out->op[2], immr);
		out->operand_count = 3;
		return 0;
	}

	/* lsl when imms + 1 == immr (an unsigned bitfield insert at the bottom of a wider field). */
	if (opc == 2 && imms + 1 == immr) {
		a64dec_start(out, "lsl");
		a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
		a64dec_register(&out->op[1], rn, size, A64DEC_ZR);
		a64dec_immediate(&out->op[2], last - imms);
		out->operand_count = 3;
		return 0;
	}

	/* The extends: immr 0 and imms 7, 15 or (for sxtw) 31. */
	if (immr != 0)
		return -1;
	if (opc == 0 && imms == 7)
		a64dec_start(out, "sxtb");
	else if (opc == 0 && imms == 15)
		a64dec_start(out, "sxth");
	else if (opc == 0 && imms == 31 && sf)
		a64dec_start(out, "sxtw");
	else if (opc == 2 && imms == 7 && !sf)
		a64dec_start(out, "uxtb");
	else if (opc == 2 && imms == 15 && !sf)
		a64dec_start(out, "uxth");
	else
		return -1;
	a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
	a64dec_register(&out->op[1], rn, 4, A64DEC_ZR);
	out->operand_count = 2;

	/* Succeeded: the bitfield instruction is decoded. */
	return 0;
}

/*
 * Decodes EXTR and its ROR (immediate) alias (Rn = Rm).
 *
 * Values referenced: [ARMARM] EXTR encoding (sf, op21 = 00, N = sf, o0 = 0,
 * Rm, imms, Rn, Rd) and Alias condition Rn == Rm -> ROR.
 */
static int
a64dec_extract(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned sf;
	unsigned op21;
	unsigned n;
	unsigned o0;
	unsigned rm;
	unsigned imms;
	unsigned rn;
	unsigned rd;
	unsigned size;

	sf = a64dec_field(word, 31, 31);
	op21 = a64dec_field(word, 30, 29);
	n = a64dec_field(word, 22, 22);
	o0 = a64dec_field(word, 21, 21);
	rm = a64dec_field(word, 20, 16);
	imms = a64dec_field(word, 15, 10);
	rn = a64dec_field(word, 9, 5);
	rd = a64dec_field(word, 4, 0);

	if (op21 != 0 || o0 != 0 || n != sf)
		return -1;
	if (!sf && (imms & 0x20U) != 0)
		return -1;

	size = sf ? 8 : 4;
	if (rn == rm) {
		a64dec_start(out, "ror");
		a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
		a64dec_register(&out->op[1], rn, size, A64DEC_ZR);
		a64dec_immediate(&out->op[2], imms);
		out->operand_count = 3;
		return 0;
	}

	a64dec_start(out, "extr");
	a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
	a64dec_register(&out->op[1], rn, size, A64DEC_ZR);
	a64dec_register(&out->op[2], rm, size, A64DEC_ZR);
	a64dec_immediate(&out->op[3], imms);
	out->operand_count = 4;

	/* Succeeded: the extract or rotate instruction is decoded. */
	return 0;
}

/*
 * Decodes the branches, exception generating and system group (bits 28:25 = 101x).
 *
 * Values referenced: [ARMARM] C4.1.3 Branches, Exception Generating and System
 * Instructions: unconditional branch (immediate) 000101 and 100101 at 31:26,
 * compare and branch 011010 at 30:25, conditional branch 0101010 at 31:25,
 * exception generation 11010100 at 31:24, system 1101010100 at 31:22 and
 * unconditional branch (register) 1101011 at 31:25.
 */
static int
a64dec_branch_system(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned opc;
	unsigned rn;
	unsigned exception;
	unsigned condition;
	unsigned size;

	/* B and BL: the 26-bit offset in words. */
	if (a64dec_field(word, 30, 26) == 5) {
		a64dec_start(out, "b");
		if (a64dec_field(word, 31, 31))
			a64dec_start(out, "bl");
		a64dec_target(&out->op[0], 4 * a64dec_sign_extend(a64dec_field(word, 25, 0), 26));
		out->operand_count = 1;
		return 0;
	}

	/* CBZ and CBNZ: the 19-bit offset in words. */
	if (a64dec_field(word, 30, 25) == 26) {
		size = 4;
		if (a64dec_field(word, 31, 31))
			size = 8;
		a64dec_start(out, "cbz");
		if (a64dec_field(word, 24, 24))
			a64dec_start(out, "cbnz");
		a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, A64DEC_ZR);
		a64dec_target(&out->op[1], 4 * a64dec_sign_extend(a64dec_field(word, 23, 5), 19));
		out->operand_count = 2;
		return 0;
	}

	/* TBZ and TBNZ: b5 at bit 31, b40 at 23:19, 14-bit signed offset in words. */
	if (a64dec_field(word, 30, 25) == 27) {
		size = 4;
		if (a64dec_field(word, 31, 31))
			size = 8;
		a64dec_start(out, "tbz");
		if (a64dec_field(word, 24, 24))
			a64dec_start(out, "tbnz");
		a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, A64DEC_ZR);
		a64dec_immediate(&out->op[1], (int64_t)((a64dec_field(word, 31, 31) << 5) | a64dec_field(word, 23, 19)));
		a64dec_target(&out->op[2], 4 * a64dec_sign_extend(a64dec_field(word, 18, 5), 14));
		out->operand_count = 3;
		return 0;
	}

	/* B.cond: bit 24 and bit 4 are zero, and the condition is bits 3:0. */
	if (a64dec_field(word, 31, 25) == 42) {
		if (a64dec_field(word, 24, 24) != 0 || a64dec_field(word, 4, 4) != 0)
			return -1;
		condition = a64dec_field(word, 3, 0);
		if (condition == 15)
			return -1;
		a64dec_start(out, a64dec_branch_names[condition]);
		a64dec_target(&out->op[0], 4 * a64dec_sign_extend(a64dec_field(word, 23, 5), 19));
		out->operand_count = 1;
		return 0;
	}

	/* SVC and BRK: opc 000 with LL 01, and opc 001 with LL 00; imm16 at 20:5. */
	if (a64dec_field(word, 31, 24) == 0xD4) {
		exception = (a64dec_field(word, 23, 21) << 2) | a64dec_field(word, 1, 0);
		if (a64dec_field(word, 4, 2) != 0)
			return -1;
		if (exception == 1)
			a64dec_start(out, "svc");
		else if (exception == 4)
			a64dec_start(out, "brk");
		else
			return -1;
		a64dec_immediate(&out->op[0], a64dec_field(word, 20, 5));
		out->operand_count = 1;
		return 0;
	}

	/* The system instructions. */
	if (a64dec_field(word, 31, 22) == 0x354)
		return a64dec_system(word, out);

	/* BR, BLR and RET: opc at 24:21, op2 = 11111, op3 = 0 and op4 = 0. */
	if (a64dec_field(word, 31, 25) == 0x6B) {
		opc = a64dec_field(word, 24, 21);
		rn = a64dec_field(word, 9, 5);
		if (a64dec_field(word, 20, 16) != 31 || a64dec_field(word, 15, 10) != 0 || a64dec_field(word, 4, 0) != 0)
			return -1;
		if (opc == 0)
			a64dec_start(out, "br");
		else if (opc == 1)
			a64dec_start(out, "blr");
		else if (opc == 2)
			a64dec_start(out, "ret");
		else
			return -1;

		/* RET of the link register is written without an operand. */
		out->operand_count = 1;
		a64dec_register(&out->op[0], rn, 8, A64DEC_ZR);
		if (opc == 2 && rn == 30)
			out->operand_count = 0;
		return 0;
	}

	/* No other group of this part holds an instruction of the subset. */
	return -1;
}

/*
 * Decodes the system instructions: the hints, MRS and MSR of any system register, ISB, DSB, DMB, CLREX, and the SYS aliases DC and IC.
 *
 * Values referenced: [ARMARM] C4.1.3 "Branches, exception generating and system instructions": the system
 * instruction group at bits 31:22 = 0x354 has L at bit 21, op0 at 20:19, op1 at 18:16, CRn at 15:12, CRm at 11:8,
 * op2 at 7:5 and Rt; op0 = 0 holds the hints (CRn 2) and the barriers (CRn 3), op0 = 1 is SYS, op0 = 2 and 3 are
 * MSR and MRS (register).
 */
static int
a64dec_system(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned crn;
	unsigned crm;
	unsigned op0;
	unsigned op1;
	unsigned op2;
	unsigned rt;
	unsigned operation;

	/* The fields. */
	op0 = a64dec_field(word, 20, 19);
	op1 = a64dec_field(word, 18, 16);
	crn = a64dec_field(word, 15, 12);
	crm = a64dec_field(word, 11, 8);
	op2 = a64dec_field(word, 7, 5);
	rt = a64dec_field(word, 4, 0);

	/* MRS (L = 1) and MSR (L = 0) of op0 = 2 or 3 name any system register by the 16 bits at 20:5. */
	if (op0 >= 2) {
		a64dec_start(out, "mrs");
		if (a64dec_field(word, 21, 21) == 0)
			a64dec_start(out, "msr");

		out->operand_count = 2;
		if (a64dec_field(word, 21, 21) == 1) {
			a64dec_register(&out->op[0], rt, 8, A64DEC_ZR);
			memset(&out->op[1], 0, sizeof(out->op[1]));
			out->op[1].kind = A64_OPD_SYSREG;
			out->op[1].value = a64dec_field(word, 20, 5);
		} else {
			memset(&out->op[0], 0, sizeof(out->op[0]));
			out->op[0].kind = A64_OPD_SYSREG;
			out->op[0].value = a64dec_field(word, 20, 5);
			a64dec_register(&out->op[1], rt, 8, A64DEC_ZR);
		}
		return 0;
	}

	/* SYS (op0 = 1, L = 0) of the five cache operations: op1 = 3, CRn = 7. */
	if (op0 == 1 && a64dec_field(word, 21, 21) == 0) {
		if (op1 != 3 || crn != 7)
			return -1;

		/* DC CIVAC, CVAC, CVAU and ZVA, IC IVAU. */
		operation = (crm << 3) | op2;
		if (operation == ((14U << 3) | 1U) || operation == ((10U << 3) | 1U) || operation == ((11U << 3) | 1U) || operation == ((4U << 3) | 1U))
			a64dec_start(out, "dc");
		else if (operation == ((5U << 3) | 1U))
			a64dec_start(out, "ic");
		else
			return -1;

		memset(&out->op[0], 0, sizeof(out->op[0]));
		out->op[0].kind = A64_OPD_SYSOP;
		out->op[0].value = a64dec_field(word, 18, 5);
		a64dec_register(&out->op[1], rt, 8, A64DEC_ZR);
		out->operand_count = 2;
		return 0;
	}

	/* The rest is op0 = 0, L = 0 and Rt = 31 (the PSTATE forms have CRn = 4 and are not here). */
	if (op0 != 0 || a64dec_field(word, 21, 21) != 0 || rt != 31)
		return -1;

	/* The hints are op1 = 3, CRn = 2: HINT #(CRm:op2), and the first six have a name. */
	if (op1 == 3 && crn == 2) {
		operation = (crm << 3) | op2;
		if (operation == 0)
			a64dec_start(out, "nop");
		else if (operation == 1)
			a64dec_start(out, "yield");
		else if (operation == 2)
			a64dec_start(out, "wfe");
		else if (operation == 3)
			a64dec_start(out, "wfi");
		else if (operation == 4)
			a64dec_start(out, "sev");
		else if (operation == 5)
			a64dec_start(out, "sevl");
		else
			a64dec_start(out, "hint");

		out->operand_count = 0;
		if (operation > 5) {
			a64dec_immediate(&out->op[0], (int64_t)operation);
			out->operand_count = 1;
		}
		return 0;
	}

	/* The barriers are op1 = 3, CRn = 3: CLREX is op2 = 2 with CRm = 15, DSB is op2 = 4, DMB op2 = 5 and ISB is op2 = 6 with CRm = 15. */
	if (op1 == 3 && crn == 3) {
		if (op2 == 2 && crm == 15) {
			a64dec_start(out, "clrex");
			out->operand_count = 0;
			return 0;
		}
		if (op2 == 6 && crm == 15) {
			a64dec_start(out, "isb");
			out->operand_count = 0;
			return 0;
		}
		if ((op2 == 4 && crm != 0 && crm != 4) || op2 == 5) {
			a64dec_start(out, "dmb");
			if (op2 == 4)
				a64dec_start(out, "dsb");

			memset(&out->op[0], 0, sizeof(out->op[0]));
			out->op[0].kind = A64_OPD_BARRIER;
			out->op[0].value = crm;
			out->operand_count = 1;
			return 0;
		}
	}

	/* No other system instruction is in the subset. */
	return -1;
}

/*
 * Decodes the loads and stores group (bits 28:25 = x1x0).
 *
 * Values referenced: [ARMARM] C4.1.4 Loads and Stores: load and store
 * exclusive and ordered 001000 at bits 29:24, load and store pair 101 at
 * 29:27, load and store register 111 at 29:27.
 */
static int
a64dec_load_store(
	uint32_t word,
	struct a64dec_inst *out)
{
	int status;

	/* Chooses the class by the fields of bits 29:24. */
	status = -1;
	if (a64dec_field(word, 29, 24) == 8)
		status = a64dec_exclusive_ordered(word, out);
	else if (a64dec_field(word, 29, 27) == 5)
		status = a64dec_pair(word, out);
	else if (a64dec_field(word, 29, 27) == 7)
		status = a64dec_register_access(word, out);

	/* Reports whether the class decoded the word. */
	if (status != 0)
		return -1;

	/* Succeeded: the word is decoded. */
	return 0;
}

/*
 * Decodes LDAR, STLR, LDAXR and STLXR and their byte and halfword forms.
 */
static int
a64dec_exclusive_ordered(
	uint32_t word,
	struct a64dec_inst *out)
{
	char name[16];
	unsigned size_field;
	unsigned o2;
	unsigned load;
	unsigned o1;
	unsigned o0;
	unsigned rs;
	unsigned size;
	unsigned count;
	const char *root;

	/* The fields: size, o2, L, o1, Rs, o0, Rt2, Rn, Rt. */
	size_field = a64dec_field(word, 31, 30);
	o2 = a64dec_field(word, 23, 23);
	load = a64dec_field(word, 22, 22);
	o1 = a64dec_field(word, 21, 21);
	rs = a64dec_field(word, 20, 16);
	o0 = a64dec_field(word, 15, 15);

	/* Only the acquire and release forms with o0 = 1 and no pair are in the subset. */
	if (o1 != 0 || o0 != 1 || a64dec_field(word, 14, 10) != 31)
		return -1;

	/* Chooses the instruction by o2 and L: acquire load, release store, acquire-exclusive load, release-exclusive store. */
	root = NULL;
	if (o2 == 1 && load == 1)
		root = "ldar";
	else if (o2 == 1 && load == 0)
		root = "stlr";
	else if (o2 == 0 && load == 1)
		root = "ldaxr";
	else
		root = "stlxr";
	if (o2 == 1 && rs != 31)
		return -1;
	if (o2 == 0 && load == 1 && rs != 31)
		return -1;

	/* The size field gives the byte and halfword forms their suffix, and the others 32 or 64 bits. */
	size = 4;
	strcpy(name, root);
	if (size_field == 0)
		strcat(name, "b");
	else if (size_field == 1)
		strcat(name, "h");
	else if (size_field == 3)
		size = 8;
	a64dec_start(out, name);

	/* The store-exclusive names its status register first. */
	count = 0;
	if (o2 == 0 && load == 0) {
		a64dec_register(&out->op[count], rs, 4, A64DEC_ZR);
		count++;
	}
	a64dec_register(&out->op[count], a64dec_field(word, 4, 0), size, A64DEC_ZR);
	count++;
	a64dec_memory(&out->op[count], a64dec_field(word, 9, 5), A64_MEM_OFFSET, 0);
	count++;
	out->operand_count = count;

	/* Succeeded: the ordered or exclusive access is decoded. */
	return 0;
}

/*
 * Decodes LDP and STP of general and floating-point registers.
 */
static int
a64dec_pair(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned opc;
	unsigned vector;
	unsigned load;
	unsigned mode_bits;
	unsigned size;
	unsigned scale;
	unsigned mode;
	int reading;

	/* The fields: opc, V, the addressing mode at bits 24:23, L, imm7, Rt2, Rn, Rt. */
	opc = a64dec_field(word, 31, 30);
	vector = a64dec_field(word, 26, 26);
	mode_bits = a64dec_field(word, 24, 23);
	load = a64dec_field(word, 22, 22);

	/* The register size and the scale of the offset come from opc, for general and for vector registers. */
	reading = A64DEC_ZR;
	if (vector) {
		reading = A64DEC_FP;
		if (opc == 0) {
			size = 4;
			scale = 4;
		} else if (opc == 1) {
			size = 8;
			scale = 8;
		} else if (opc == 2) {
			size = 16;
			scale = 16;
		} else {
			return -1;
		}
	} else if (opc == 0) {
		size = 4;
		scale = 4;
	} else if (opc == 2) {
		size = 8;
		scale = 8;
	} else {
		/* LDPSW is not in the subset. */
		return -1;
	}

	/* The addressing mode: 01 post-index, 11 pre-index, 10 signed offset; 00 is the non-temporal pair. */
	if (mode_bits == 1)
		mode = A64_MEM_POST_INDEX;
	else if (mode_bits == 3)
		mode = A64_MEM_PRE_INDEX;
	else if (mode_bits == 2)
		mode = A64_MEM_OFFSET;
	else
		return -1;

	/* Builds the instruction. */
	a64dec_start(out, "stp");
	if (load)
		a64dec_start(out, "ldp");
	a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, reading);
	a64dec_register(&out->op[1], a64dec_field(word, 14, 10), size, reading);
	a64dec_memory(&out->op[2], a64dec_field(word, 9, 5), mode, (int64_t)scale * a64dec_sign_extend(a64dec_field(word, 21, 15), 7));
	out->operand_count = 3;

	/* Succeeded: the pair is decoded. */
	return 0;
}

/*
 * Decodes LDR, STR and their byte, halfword and signed-word forms, scaled, unscaled, indexed or with a register offset.
 */
static int
a64dec_register_access(
	uint32_t word,
	struct a64dec_inst *out)
{
	char name[16];
	struct a64_asm_operand *memory;
	unsigned size_field;
	unsigned vector;
	unsigned opc;
	unsigned load;
	unsigned size;
	unsigned scale;
	unsigned form;
	unsigned mode;
	unsigned rn;
	unsigned option;
	unsigned idx_size;
	int64_t offset;
	int reading;

	/* The fields: size, V, opc, and the bits that tell the addressing form. */
	size_field = a64dec_field(word, 31, 30);
	vector = a64dec_field(word, 26, 26);
	opc = a64dec_field(word, 23, 22);
	rn = a64dec_field(word, 9, 5);

	/* The access: load or store, the register size, the log2 of the scale and the suffix of the name. */
	reading = A64DEC_ZR;
	strcpy(name, "");
	if (!vector) {
		/* A general register: store (opc 0) or load (opc 1) of 8, 16, 32 or 64 bits, or the load of a signed word. */
		size = 4;
		scale = size_field;
		if (size_field == 3)
			size = 8;
		if (opc == 0 || opc == 1) {
			load = opc;
			if (size_field == 0)
				strcpy(name, "b");
			if (size_field == 1)
				strcpy(name, "h");
		} else if (opc == 2 && size_field == 2) {
			load = 1;
			size = 8;
			strcpy(name, "sw");
		} else {
			return -1;
		}
	} else {
		/* A floating-point register: S or D by size, Q by opc 2 and 3 with size 0. */
		reading = A64DEC_FP;
		if (opc == 0 || opc == 1) {
			load = opc;
			if (size_field == 2) {
				size = 4;
				scale = 2;
			} else if (size_field == 3) {
				size = 8;
				scale = 3;
			} else {
				return -1;
			}
		} else if (size_field == 0) {
			load = opc - 2;
			size = 16;
			scale = 4;
		} else {
			return -1;
		}
	}

	/* The addressing form. */
	memory = &out->op[1];
	form = 0;
	offset = 0;
	mode = A64_MEM_OFFSET;
	if (a64dec_field(word, 24, 24) == 1) {
		/* Unsigned scaled offset. */
		form = 1;
		offset = (int64_t)a64dec_field(word, 21, 10) << scale;
	} else if (a64dec_field(word, 21, 21) == 0) {
		/* Unscaled, post-index or pre-index, with the signed 9-bit offset. */
		offset = a64dec_sign_extend(a64dec_field(word, 20, 12), 9);
		if (a64dec_field(word, 11, 10) == 0)
			form = 2;
		else if (a64dec_field(word, 11, 10) == 1)
			mode = A64_MEM_POST_INDEX;
		else if (a64dec_field(word, 11, 10) == 3)
			mode = A64_MEM_PRE_INDEX;
		else
			return -1;
	} else if (a64dec_field(word, 11, 10) == 2) {
		/* Register offset: option 2 (uxtw), 3 (lsl) or 6 (sxtw). */
		option = a64dec_field(word, 15, 13);
		form = 3;
		if (option != 2 && option != 3 && option != 6)
			return -1;
	} else {
		return -1;
	}

	/* The name: ldr or str with the suffix, or ldur or stur for the unscaled form. */
	if (form == 2)
		strcpy(out->mnemonic, load ? "ldur" : "stur");
	else
		strcpy(out->mnemonic, load ? "ldr" : "str");
	strcat(out->mnemonic, name);

	/* The register, then the memory operand. */
	a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, reading);
	a64dec_memory(memory, rn, mode, offset);
	if (form == 3) {
		option = a64dec_field(word, 15, 13);
		idx_size = (option == 3) ? 8U : 4U;
		memory->mem_mode = A64_MEM_REGISTER;
		a64dec_register(&out->op[2], a64dec_field(word, 20, 16), idx_size, A64DEC_ZR);
		memory->index = out->op[2].reg;
		if (option != 3)
			memory->extend = option;

		memory->expr.value = 0;
		if (a64dec_field(word, 12, 12) == 1) {
			memory->shift_amount = scale;
			if (scale == 0 || option != 3)
				memory->value = 1;
		}
	}
	out->operand_count = 2;

	/* Succeeded: the load or store is decoded. */
	return 0;
}

/*
 * Decodes the data-processing (register) group (bits 28:25 = x101).
 *
 * Values referenced: [ARMARM] C4.1.5 Data Processing -- Register: logical
 * (shifted register) 01010 and add and subtract (shifted and extended
 * register) 01011 at bits 28:24, two-source 11010110 with bit 30 clear,
 * one-source 11010110 with bit 30 set, conditional select 11010100 at bits
 * 28:21, three-source 11011 at bits 28:24.
 */
static int
a64dec_data_reg(
	uint32_t word,
	struct a64dec_inst *out)
{
	int status;

	/* Chooses the class by the fields of bits 28:21. */
	status = -1;
	if (a64dec_field(word, 28, 24) == 0x0A)
		status = a64dec_logical_shifted(word, out);
	else if (a64dec_field(word, 28, 24) == 0x0B)
		status = a64dec_add_sub_register(word, out);
	else if (a64dec_field(word, 28, 21) == 0xD6 && a64dec_field(word, 30, 30) == 0)
		status = a64dec_two_source(word, out);
	else if (a64dec_field(word, 28, 21) == 0xD6)
		status = a64dec_one_source(word, out);
	else if (a64dec_field(word, 28, 21) == 0xD4)
		status = a64dec_conditional_select(word, out);
	else if (a64dec_field(word, 28, 24) == 0x1B)
		status = a64dec_three_source(word, out);

	/* Reports whether the class decoded the word. */
	if (status != 0)
		return -1;

	/* Succeeded: the word is decoded. */
	return 0;
}

/*
 * Decodes AND, ORR, EOR, ORN and ANDS of shifted registers, and the MOV, MVN and TST aliases.
 */
static int
a64dec_logical_shifted(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned sf;
	unsigned opc;
	unsigned shift;
	unsigned invert;
	unsigned amount;
	unsigned rm;
	unsigned rn;
	unsigned rd;
	unsigned size;
	unsigned count;

	/* The fields: sf, opc, shift, N, Rm, imm6, Rn, Rd. */
	sf = a64dec_field(word, 31, 31);
	opc = a64dec_field(word, 30, 29);
	shift = a64dec_field(word, 23, 22);
	invert = a64dec_field(word, 21, 21);
	rm = a64dec_field(word, 20, 16);
	amount = a64dec_field(word, 15, 10);
	rn = a64dec_field(word, 9, 5);
	rd = a64dec_field(word, 4, 0);
	size = 4;
	if (sf)
		size = 8;

	/* A rotate is not in the subset, and a 32-bit shift amount has 5 bits. */
	if (shift == 3)
		return -1;
	if (!sf && amount >= 32)
		return -1;

	/* The inverted forms are in the subset only as MVN (ORN from the zero register). */
	if (invert) {
		if (opc != 1 || rn != 31)
			return -1;
		a64dec_start(out, "mvn");
		a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
		a64dec_register(&out->op[1], rm, size, A64DEC_ZR);
		out->operand_count = 2;
		a64dec_shift(out, shift, amount);
		return 0;
	}

	/* ANDS is in the subset only as TST (destination the zero register). */
	if (opc == 3) {
		if (rd != 31)
			return -1;
		a64dec_start(out, "tst");
		a64dec_register(&out->op[0], rn, size, A64DEC_ZR);
		a64dec_register(&out->op[1], rm, size, A64DEC_ZR);
		out->operand_count = 2;
		a64dec_shift(out, shift, amount);
		return 0;
	}

	/* ORR from the zero register with no shift is MOV. */
	if (opc == 1 && rn == 31 && shift == 0 && amount == 0) {
		a64dec_start(out, "mov");
		a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
		a64dec_register(&out->op[1], rm, size, A64DEC_ZR);
		out->operand_count = 2;
		return 0;
	}

	/* The plain AND, ORR and EOR of shifted registers. */
	a64dec_start(out, "and");
	if (opc == 1)
		a64dec_start(out, "orr");
	if (opc == 2)
		a64dec_start(out, "eor");
	a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
	a64dec_register(&out->op[1], rn, size, A64DEC_ZR);
	a64dec_register(&out->op[2], rm, size, A64DEC_ZR);
	count = 3;
	out->operand_count = count;
	a64dec_shift(out, shift, amount);

	/* Succeeded: the logical instruction is decoded. */
	return 0;
}

/*
 * Decodes ADD and SUB of shifted and extended registers, and the CMP, CMN and NEG aliases.
 */
static int
a64dec_add_sub_register(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned sf;
	unsigned op;
	unsigned set_flags;
	unsigned shift;
	unsigned amount;
	unsigned rm;
	unsigned rn;
	unsigned rd;
	unsigned size;
	unsigned option;
	unsigned ext_shift;

	/* The fields: sf, op, S, shift, Rm, imm6, Rn, Rd. */
	sf = a64dec_field(word, 31, 31);
	op = a64dec_field(word, 30, 30);
	set_flags = a64dec_field(word, 29, 29);
	shift = a64dec_field(word, 23, 22);
	rm = a64dec_field(word, 20, 16);
	amount = a64dec_field(word, 15, 10);
	rn = a64dec_field(word, 9, 5);
	rd = a64dec_field(word, 4, 0);
	size = 4;
	if (sf)
		size = 8;

	/* The extended-register form (bit 21): 64-bit UXTX (no shift) or UXTW/SXTW (shift 0..4). */
	if (a64dec_field(word, 21, 21) == 1) {
		option = a64dec_field(word, 15, 13);
		ext_shift = a64dec_field(word, 12, 10);
		if (!sf || set_flags || shift != 0)
			return -1;
		if (option == 3 && ext_shift == 0) {
			a64dec_start(out, "add");
			if (op)
				a64dec_start(out, "sub");
			a64dec_register(&out->op[0], rd, 8, A64DEC_SP);
			a64dec_register(&out->op[1], rn, 8, A64DEC_SP);
			a64dec_register(&out->op[2], rm, 8, A64DEC_ZR);
			out->operand_count = 3;
			return 0;
		}
		if ((option == 2 || option == 6) && ext_shift <= 4) {
			a64dec_start(out, "add");
			if (op)
				a64dec_start(out, "sub");
			a64dec_register(&out->op[0], rd, 8, A64DEC_SP);
			a64dec_register(&out->op[1], rn, 8, A64DEC_SP);
			a64dec_register(&out->op[2], rm, 4, A64DEC_ZR);
			memset(&out->op[3], 0, sizeof(out->op[3]));
			out->op[3].kind = A64_OPD_EXTEND;
			out->op[3].value = option;
			out->op[3].shift_amount = ext_shift;
			out->operand_count = 4;
			return 0;
		}
		return -1;
	}

	/* A shifted register cannot rotate, and a 32-bit shift amount has 5 bits. */
	if (shift == 3)
		return -1;
	if (!sf && amount >= 32)
		return -1;

	/* The forms that set the flags are in the subset as CMP and CMN (destination the zero register). */
	if (set_flags) {
		if (rd != 31)
			return -1;
		a64dec_start(out, "cmn");
		if (op)
			a64dec_start(out, "cmp");
		a64dec_register(&out->op[0], rn, size, A64DEC_ZR);
		a64dec_register(&out->op[1], rm, size, A64DEC_ZR);
		out->operand_count = 2;
		a64dec_shift(out, shift, amount);
		return 0;
	}

	/* SUB from the zero register is NEG. */
	if (op && rn == 31) {
		a64dec_start(out, "neg");
		a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
		a64dec_register(&out->op[1], rm, size, A64DEC_ZR);
		out->operand_count = 2;
		a64dec_shift(out, shift, amount);
		return 0;
	}

	/* The plain ADD or SUB of shifted registers. */
	a64dec_start(out, "add");
	if (op)
		a64dec_start(out, "sub");
	a64dec_register(&out->op[0], rd, size, A64DEC_ZR);
	a64dec_register(&out->op[1], rn, size, A64DEC_ZR);
	a64dec_register(&out->op[2], rm, size, A64DEC_ZR);
	out->operand_count = 3;
	a64dec_shift(out, shift, amount);

	/* Succeeded: the add or subtract is decoded. */
	return 0;
}

/*
 * Decodes UDIV, SDIV, LSLV, LSRV and ASRV, spelled udiv, sdiv, lsl, lsr and asr.
 */
static int
a64dec_two_source(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned opcode;
	unsigned size;

	/* S must be clear; the opcode at bits 15:10 chooses the operation. */
	if (a64dec_field(word, 29, 29) != 0)
		return -1;
	opcode = a64dec_field(word, 15, 10);
	if (opcode == 2)
		a64dec_start(out, "udiv");
	else if (opcode == 3)
		a64dec_start(out, "sdiv");
	else if (opcode == 8)
		a64dec_start(out, "lsl");
	else if (opcode == 9)
		a64dec_start(out, "lsr");
	else if (opcode == 10)
		a64dec_start(out, "asr");
	else if (opcode == 11)
		a64dec_start(out, "ror");
	else
		return -1;

	/* Three registers of the size sf gives. */
	size = 4;
	if (a64dec_field(word, 31, 31))
		size = 8;
	a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, A64DEC_ZR);
	a64dec_register(&out->op[1], a64dec_field(word, 9, 5), size, A64DEC_ZR);
	a64dec_register(&out->op[2], a64dec_field(word, 20, 16), size, A64DEC_ZR);
	out->operand_count = 3;

	/* Succeeded: the two-source instruction is decoded. */
	return 0;
}

/*
 * Decodes REV and REV16.
 */
static int
a64dec_one_source(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned sf;
	unsigned opcode;
	unsigned size;

	/* S and opcode2 are clear; the opcode at bits 15:10 chooses the operation. */
	sf = a64dec_field(word, 31, 31);
	if (a64dec_field(word, 29, 29) != 0 || a64dec_field(word, 20, 16) != 0)
		return -1;
	opcode = a64dec_field(word, 15, 10);
	if (opcode == 1)
		a64dec_start(out, "rev16");
	else if (opcode == 2 && !sf)
		a64dec_start(out, "rev");
	else if (opcode == 3 && sf)
		a64dec_start(out, "rev");
	else
		return -1;

	/* Two registers of the size sf gives. */
	size = 4;
	if (sf)
		size = 8;
	a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, A64DEC_ZR);
	a64dec_register(&out->op[1], a64dec_field(word, 9, 5), size, A64DEC_ZR);
	out->operand_count = 2;

	/* Succeeded: the one-source instruction is decoded. */
	return 0;
}

/*
 * Decodes CSINC from the zero register twice, which is the alias CSET with the condition inverted.
 */
static int
a64dec_conditional_select(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned condition;
	unsigned size;

	/* Only CSINC (op = 0, S = 0, op2 = 01) with Rn = Rm = 31 and a condition below AL has the alias. */
	if (a64dec_field(word, 30, 29) != 0 || a64dec_field(word, 11, 10) != 1)
		return -1;
	if (a64dec_field(word, 20, 16) != 31 || a64dec_field(word, 9, 5) != 31)
		return -1;
	condition = a64dec_field(word, 15, 12);
	if (condition >= 14)
		return -1;

	/* CSET Rd, cond is CSINC Rd, ZR, ZR, invert(cond). */
	size = 4;
	if (a64dec_field(word, 31, 31))
		size = 8;
	a64dec_start(out, "cset");
	a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, A64DEC_ZR);
	memset(&out->op[1], 0, sizeof(out->op[1]));
	out->op[1].kind = A64_OPD_COND;
	out->op[1].value = condition ^ 1;
	out->operand_count = 2;

	/* Succeeded: the set instruction is decoded. */
	return 0;
}

/*
 * Decodes MADD with the zero register as the addend, which is the alias MUL.
 */
static int
a64dec_three_source(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned size;

	/* Only MADD (op54 = 00, op31 = 000, o0 = 0) with Ra = 31 is in the subset. */
	if (a64dec_field(word, 30, 29) != 0 || a64dec_field(word, 23, 21) != 0 || a64dec_field(word, 15, 15) != 0)
		return -1;
	if (a64dec_field(word, 14, 10) != 31)
		return -1;

	/* Three registers of the size sf gives. */
	size = 4;
	if (a64dec_field(word, 31, 31))
		size = 8;
	a64dec_start(out, "mul");
	a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, A64DEC_ZR);
	a64dec_register(&out->op[1], a64dec_field(word, 9, 5), size, A64DEC_ZR);
	a64dec_register(&out->op[2], a64dec_field(word, 20, 16), size, A64DEC_ZR);
	out->operand_count = 3;

	/* Succeeded: the multiply is decoded. */
	return 0;
}

/*
 * Decodes the scalar floating-point group (bits 28:25 = x111).
 *
 * Values referenced: [ARMARM] C4.1.6 Data Processing -- Scalar Floating-Point
 * and Advanced SIMD: bits 28:24 = 11110 with bit 21 set select the scalar
 * floating-point operations: conversions to and from integer (bits 15:10 =
 * 000000), the one-source (bits 14:10 = 10000), compare (13:10 = 1000) and
 * two-source (11:10 = 10) groups; ftype at bits 23:22 is 00 for single and 01
 * for double precision.
 */
static int
a64dec_fp(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned ftype;
	unsigned opcode;
	unsigned size;

	/* Only the scalar floating-point encodings (bits 28:24 = 11110, bit 21 set) are in the subset. */
	if (a64dec_field(word, 28, 24) != 0x1E || a64dec_field(word, 21, 21) != 1)
		return -1;

	/* The conversions and moves between a floating-point and a general register have bits 15:10 clear. */
	if (a64dec_field(word, 15, 10) == 0)
		return a64dec_fp_integer(word, out);

	/* The other groups have M = 0 and S = 0, and are of single or double precision. */
	ftype = a64dec_field(word, 23, 22);
	if (a64dec_field(word, 31, 29) != 0 || ftype > 1)
		return -1;
	size = 4;
	if (ftype == 1)
		size = 8;

	/* Two-source arithmetic: opcode at bits 15:12. */
	if (a64dec_field(word, 11, 10) == 2) {
		opcode = a64dec_field(word, 15, 12);
		if (opcode == 0)
			a64dec_start(out, "fmul");
		else if (opcode == 1)
			a64dec_start(out, "fdiv");
		else if (opcode == 2)
			a64dec_start(out, "fadd");
		else if (opcode == 3)
			a64dec_start(out, "fsub");
		else
			return -1;
		a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, A64DEC_FP);
		a64dec_register(&out->op[1], a64dec_field(word, 9, 5), size, A64DEC_FP);
		a64dec_register(&out->op[2], a64dec_field(word, 20, 16), size, A64DEC_FP);
		out->operand_count = 3;
		return 0;
	}

	/* One-source: opcode at bits 20:15 chooses fmov, fneg or a conversion between single and double. */
	if (a64dec_field(word, 14, 10) == 16) {
		opcode = a64dec_field(word, 20, 15);
		if (opcode == 0) {
			a64dec_start(out, "fmov");
		} else if (opcode == 2) {
			a64dec_start(out, "fneg");
		} else if (opcode == 5 && ftype == 0) {
			/* FCVT to double from single. */
			a64dec_start(out, "fcvt");
			a64dec_register(&out->op[0], a64dec_field(word, 4, 0), 8, A64DEC_FP);
			a64dec_register(&out->op[1], a64dec_field(word, 9, 5), 4, A64DEC_FP);
			out->operand_count = 2;
			return 0;
		} else if (opcode == 4 && ftype == 1) {
			/* FCVT to single from double. */
			a64dec_start(out, "fcvt");
			a64dec_register(&out->op[0], a64dec_field(word, 4, 0), 4, A64DEC_FP);
			a64dec_register(&out->op[1], a64dec_field(word, 9, 5), 8, A64DEC_FP);
			out->operand_count = 2;
			return 0;
		} else {
			return -1;
		}
		a64dec_register(&out->op[0], a64dec_field(word, 4, 0), size, A64DEC_FP);
		a64dec_register(&out->op[1], a64dec_field(word, 9, 5), size, A64DEC_FP);
		out->operand_count = 2;
		return 0;
	}

	/* Compare of two registers: op at bits 15:14 and opcode2 at 4:0 both clear. */
	if (a64dec_field(word, 13, 10) == 8) {
		if (a64dec_field(word, 15, 14) != 0 || a64dec_field(word, 4, 0) != 0)
			return -1;
		a64dec_start(out, "fcmp");
		a64dec_register(&out->op[0], a64dec_field(word, 9, 5), size, A64DEC_FP);
		a64dec_register(&out->op[1], a64dec_field(word, 20, 16), size, A64DEC_FP);
		out->operand_count = 2;
		return 0;
	}

	/* No other scalar floating-point group is in the subset. */
	return -1;
}

/*
 * Decodes the conversions and moves between a floating-point and a general register.
 */
static int
a64dec_fp_integer(
	uint32_t word,
	struct a64dec_inst *out)
{
	unsigned sf;
	unsigned ftype;
	unsigned rmode;
	unsigned opcode;
	unsigned fp_size;
	unsigned int_size;
	unsigned rd;
	unsigned rn;

	/* The fields: sf, S, ftype, rmode, opcode, Rn, Rd. */
	sf = a64dec_field(word, 31, 31);
	ftype = a64dec_field(word, 23, 22);
	rmode = a64dec_field(word, 20, 19);
	opcode = a64dec_field(word, 18, 16);
	rd = a64dec_field(word, 4, 0);
	rn = a64dec_field(word, 9, 5);
	if (a64dec_field(word, 29, 29) != 0 || ftype > 1)
		return -1;
	fp_size = 4;
	if (ftype == 1)
		fp_size = 8;
	int_size = 4;
	if (sf)
		int_size = 8;

	/* Conversions to floating point read a general register. */
	if (rmode == 0 && (opcode == 2 || opcode == 3)) {
		a64dec_start(out, "scvtf");
		if (opcode == 3)
			a64dec_start(out, "ucvtf");
		a64dec_register(&out->op[0], rd, fp_size, A64DEC_FP);
		a64dec_register(&out->op[1], rn, int_size, A64DEC_ZR);
		out->operand_count = 2;
		return 0;
	}

	/* Conversions to integer, rounding toward zero (rmode 11), write a general register. */
	if (rmode == 3 && (opcode == 0 || opcode == 1)) {
		a64dec_start(out, "fcvtzs");
		if (opcode == 1)
			a64dec_start(out, "fcvtzu");
		a64dec_register(&out->op[0], rd, int_size, A64DEC_ZR);
		a64dec_register(&out->op[1], rn, fp_size, A64DEC_FP);
		out->operand_count = 2;
		return 0;
	}

	/* FMOV between the register files, where the sizes agree: S with W, D with X. */
	if (rmode == 0 && (opcode == 6 || opcode == 7)) {
		if (fp_size != int_size)
			return -1;
		a64dec_start(out, "fmov");
		if (opcode == 6) {
			a64dec_register(&out->op[0], rd, int_size, A64DEC_ZR);
			a64dec_register(&out->op[1], rn, fp_size, A64DEC_FP);
		} else {
			a64dec_register(&out->op[0], rd, fp_size, A64DEC_FP);
			a64dec_register(&out->op[1], rn, int_size, A64DEC_ZR);
		}
		out->operand_count = 2;
		return 0;
	}

	/* No other conversion is in the subset. */
	return -1;
}
