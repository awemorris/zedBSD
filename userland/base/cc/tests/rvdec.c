/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The independent riscv64 decoder of the round-trip tests, written from
 * the ISA manual without reading the encoder.
 *
 * The decoder follows the opcode map of the manual: the major opcode in
 * bits 6:0 selects a group, and within the group funct3, funct7 and (for
 * the floating-point conversions) the rs2 field select the instruction.  The
 * table of the groups is keyed by those bits, where the encoder's table is
 * keyed by mnemonic, so that a slip copied between the two is unlikely.
 *
 * A word is decoded to the same normalized form the encoder takes: the real
 * instruction, its operands in written order, memory operands as a base
 * register and an offset, branch and jump offsets as constant targets, the
 * rounding mode as an operand where the instruction has one.  Words outside
 * the subset the assembler produces are refused: the compressed
 * instructions, the encodings the manual reserves, and the instructions of
 * the extensions the assembler does not know.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "riscv64/rv.h"
#include "tests/rvdec.h"

/* The wildcard of a field of the table of encodings: the field is not part of the key. */
#define RVDEC_ANY	0xFF

/*
 * How the operands of an instruction are taken from its fields.
 */
enum rvdec_shape {
	RVDEC_X_RRR,		/* xd, xs1, xs2 */
	RVDEC_X_RRI,		/* xd, xs1, imm12 */
	RVDEC_X_LOAD,		/* xd, imm12(xs1) */
	RVDEC_X_STORE,		/* xs2, imm12(xs1) */
	RVDEC_X_BRANCH,		/* xs1, xs2, offset */
	RVDEC_X_UPPER,		/* xd, imm20 */
	RVDEC_X_JUMP,		/* xd, offset */
	RVDEC_X_JALR,		/* xd, imm12(xs1) */
	RVDEC_X_SHIFT6,		/* xd, xs1, shamt (6 bits) */
	RVDEC_X_SHIFT5,		/* xd, xs1, shamt (5 bits) */
	RVDEC_F_LOAD,		/* fd, imm12(xs1) */
	RVDEC_F_STORE,		/* fs2, imm12(xs1) */
	RVDEC_F_RRR_RM,		/* fd, fs1, fs2, rm */
	RVDEC_F_RRR,		/* fd, fs1, fs2 */
	RVDEC_F_COMPARE,	/* xd, fs1, fs2 */
	RVDEC_F_TO_F_RM,	/* fd, fs1, rm */
	RVDEC_F_TO_F,		/* fd, fs1, rm field 0 */
	RVDEC_F_TO_X_RM,	/* xd, fs1, rm */
	RVDEC_X_TO_F_RM,	/* fd, xs1, rm */
	RVDEC_X_TO_F,		/* fd, xs1, rm field 0 */
	RVDEC_F_MOVE_X,		/* xd, fs1 */
	RVDEC_X_MOVE_F		/* fd, xs1 */
};

/*
 * One instruction of the opcode map: the fields that identify it, and how to read its operands.
 */
struct rvdec_entry {
	unsigned char opcode;		/* bits 6:0 */
	unsigned char funct3;		/* bits 14:12, or RVDEC_ANY */
	unsigned char funct7;		/* bits 31:25, or RVDEC_ANY */
	unsigned char rs2;		/* bits 24:20, or RVDEC_ANY */
	unsigned char shape;		/* enum rvdec_shape */
	const char *name;
};

/*
 * The instructions identified by major opcode, funct3, funct7 and rs2.  The
 * shifts, the atomics, the fences and the environment instructions have
 * their own readers below.
 *
 * Values referenced: [RVISA] chapter "RV32/64G Instruction Set Listings", the opcode map and the instruction listings.
 */
static const struct rvdec_entry rvdec_op_map[] = {
	/* LOAD (0000011). */
	{ 0x03, 0, RVDEC_ANY, RVDEC_ANY, RVDEC_X_LOAD, "lb" },
	{ 0x03, 1, RVDEC_ANY, RVDEC_ANY, RVDEC_X_LOAD, "lh" },
	{ 0x03, 2, RVDEC_ANY, RVDEC_ANY, RVDEC_X_LOAD, "lw" },
	{ 0x03, 3, RVDEC_ANY, RVDEC_ANY, RVDEC_X_LOAD, "ld" },
	{ 0x03, 4, RVDEC_ANY, RVDEC_ANY, RVDEC_X_LOAD, "lbu" },
	{ 0x03, 5, RVDEC_ANY, RVDEC_ANY, RVDEC_X_LOAD, "lhu" },
	{ 0x03, 6, RVDEC_ANY, RVDEC_ANY, RVDEC_X_LOAD, "lwu" },

	/* LOAD-FP (0000111). */
	{ 0x07, 2, RVDEC_ANY, RVDEC_ANY, RVDEC_F_LOAD, "flw" },
	{ 0x07, 3, RVDEC_ANY, RVDEC_ANY, RVDEC_F_LOAD, "fld" },

	/* OP-IMM (0010011), the non-shifts. */
	{ 0x13, 0, RVDEC_ANY, RVDEC_ANY, RVDEC_X_RRI, "addi" },
	{ 0x13, 2, RVDEC_ANY, RVDEC_ANY, RVDEC_X_RRI, "slti" },
	{ 0x13, 3, RVDEC_ANY, RVDEC_ANY, RVDEC_X_RRI, "sltiu" },
	{ 0x13, 4, RVDEC_ANY, RVDEC_ANY, RVDEC_X_RRI, "xori" },
	{ 0x13, 6, RVDEC_ANY, RVDEC_ANY, RVDEC_X_RRI, "ori" },
	{ 0x13, 7, RVDEC_ANY, RVDEC_ANY, RVDEC_X_RRI, "andi" },

	/* AUIPC (0010111) and LUI (0110111). */
	{ 0x17, RVDEC_ANY, RVDEC_ANY, RVDEC_ANY, RVDEC_X_UPPER, "auipc" },
	{ 0x37, RVDEC_ANY, RVDEC_ANY, RVDEC_ANY, RVDEC_X_UPPER, "lui" },

	/* OP-IMM-32 (0011011), the non-shift. */
	{ 0x1B, 0, RVDEC_ANY, RVDEC_ANY, RVDEC_X_RRI, "addiw" },

	/* STORE (0100011) and STORE-FP (0100111). */
	{ 0x23, 0, RVDEC_ANY, RVDEC_ANY, RVDEC_X_STORE, "sb" },
	{ 0x23, 1, RVDEC_ANY, RVDEC_ANY, RVDEC_X_STORE, "sh" },
	{ 0x23, 2, RVDEC_ANY, RVDEC_ANY, RVDEC_X_STORE, "sw" },
	{ 0x23, 3, RVDEC_ANY, RVDEC_ANY, RVDEC_X_STORE, "sd" },
	{ 0x27, 2, RVDEC_ANY, RVDEC_ANY, RVDEC_F_STORE, "fsw" },
	{ 0x27, 3, RVDEC_ANY, RVDEC_ANY, RVDEC_F_STORE, "fsd" },

	/* OP (0110011), funct7 0000000. */
	{ 0x33, 0, 0x00, RVDEC_ANY, RVDEC_X_RRR, "add" },
	{ 0x33, 1, 0x00, RVDEC_ANY, RVDEC_X_RRR, "sll" },
	{ 0x33, 2, 0x00, RVDEC_ANY, RVDEC_X_RRR, "slt" },
	{ 0x33, 3, 0x00, RVDEC_ANY, RVDEC_X_RRR, "sltu" },
	{ 0x33, 4, 0x00, RVDEC_ANY, RVDEC_X_RRR, "xor" },
	{ 0x33, 5, 0x00, RVDEC_ANY, RVDEC_X_RRR, "srl" },
	{ 0x33, 6, 0x00, RVDEC_ANY, RVDEC_X_RRR, "or" },
	{ 0x33, 7, 0x00, RVDEC_ANY, RVDEC_X_RRR, "and" },

	/* OP, funct7 0100000. */
	{ 0x33, 0, 0x20, RVDEC_ANY, RVDEC_X_RRR, "sub" },
	{ 0x33, 5, 0x20, RVDEC_ANY, RVDEC_X_RRR, "sra" },

	/* OP, funct7 0000001 (M). */
	{ 0x33, 0, 0x01, RVDEC_ANY, RVDEC_X_RRR, "mul" },
	{ 0x33, 1, 0x01, RVDEC_ANY, RVDEC_X_RRR, "mulh" },
	{ 0x33, 2, 0x01, RVDEC_ANY, RVDEC_X_RRR, "mulhsu" },
	{ 0x33, 3, 0x01, RVDEC_ANY, RVDEC_X_RRR, "mulhu" },
	{ 0x33, 4, 0x01, RVDEC_ANY, RVDEC_X_RRR, "div" },
	{ 0x33, 5, 0x01, RVDEC_ANY, RVDEC_X_RRR, "divu" },
	{ 0x33, 6, 0x01, RVDEC_ANY, RVDEC_X_RRR, "rem" },
	{ 0x33, 7, 0x01, RVDEC_ANY, RVDEC_X_RRR, "remu" },

	/* OP-32 (0111011). */
	{ 0x3B, 0, 0x00, RVDEC_ANY, RVDEC_X_RRR, "addw" },
	{ 0x3B, 1, 0x00, RVDEC_ANY, RVDEC_X_RRR, "sllw" },
	{ 0x3B, 5, 0x00, RVDEC_ANY, RVDEC_X_RRR, "srlw" },
	{ 0x3B, 0, 0x20, RVDEC_ANY, RVDEC_X_RRR, "subw" },
	{ 0x3B, 5, 0x20, RVDEC_ANY, RVDEC_X_RRR, "sraw" },
	{ 0x3B, 0, 0x01, RVDEC_ANY, RVDEC_X_RRR, "mulw" },
	{ 0x3B, 4, 0x01, RVDEC_ANY, RVDEC_X_RRR, "divw" },
	{ 0x3B, 5, 0x01, RVDEC_ANY, RVDEC_X_RRR, "divuw" },
	{ 0x3B, 6, 0x01, RVDEC_ANY, RVDEC_X_RRR, "remw" },
	{ 0x3B, 7, 0x01, RVDEC_ANY, RVDEC_X_RRR, "remuw" },

	/* BRANCH (1100011), JALR (1100111) and JAL (1101111). */
	{ 0x63, 0, RVDEC_ANY, RVDEC_ANY, RVDEC_X_BRANCH, "beq" },
	{ 0x63, 1, RVDEC_ANY, RVDEC_ANY, RVDEC_X_BRANCH, "bne" },
	{ 0x63, 4, RVDEC_ANY, RVDEC_ANY, RVDEC_X_BRANCH, "blt" },
	{ 0x63, 5, RVDEC_ANY, RVDEC_ANY, RVDEC_X_BRANCH, "bge" },
	{ 0x63, 6, RVDEC_ANY, RVDEC_ANY, RVDEC_X_BRANCH, "bltu" },
	{ 0x63, 7, RVDEC_ANY, RVDEC_ANY, RVDEC_X_BRANCH, "bgeu" },
	{ 0x67, 0, RVDEC_ANY, RVDEC_ANY, RVDEC_X_JALR, "jalr" },
	{ 0x6F, RVDEC_ANY, RVDEC_ANY, RVDEC_ANY, RVDEC_X_JUMP, "jal" },

	/* OP-FP (1010011): arithmetic, funct7 with the format in its low two bits (00 single, 01 double). */
	{ 0x53, RVDEC_ANY, 0x00, RVDEC_ANY, RVDEC_F_RRR_RM, "fadd.s" },
	{ 0x53, RVDEC_ANY, 0x01, RVDEC_ANY, RVDEC_F_RRR_RM, "fadd.d" },
	{ 0x53, RVDEC_ANY, 0x04, RVDEC_ANY, RVDEC_F_RRR_RM, "fsub.s" },
	{ 0x53, RVDEC_ANY, 0x05, RVDEC_ANY, RVDEC_F_RRR_RM, "fsub.d" },
	{ 0x53, RVDEC_ANY, 0x08, RVDEC_ANY, RVDEC_F_RRR_RM, "fmul.s" },
	{ 0x53, RVDEC_ANY, 0x09, RVDEC_ANY, RVDEC_F_RRR_RM, "fmul.d" },
	{ 0x53, RVDEC_ANY, 0x0C, RVDEC_ANY, RVDEC_F_RRR_RM, "fdiv.s" },
	{ 0x53, RVDEC_ANY, 0x0D, RVDEC_ANY, RVDEC_F_RRR_RM, "fdiv.d" },

	/* OP-FP: sign injection, funct7 0010000 and 0010001. */
	{ 0x53, 0, 0x10, RVDEC_ANY, RVDEC_F_RRR, "fsgnj.s" },
	{ 0x53, 1, 0x10, RVDEC_ANY, RVDEC_F_RRR, "fsgnjn.s" },
	{ 0x53, 2, 0x10, RVDEC_ANY, RVDEC_F_RRR, "fsgnjx.s" },
	{ 0x53, 0, 0x11, RVDEC_ANY, RVDEC_F_RRR, "fsgnj.d" },
	{ 0x53, 1, 0x11, RVDEC_ANY, RVDEC_F_RRR, "fsgnjn.d" },
	{ 0x53, 2, 0x11, RVDEC_ANY, RVDEC_F_RRR, "fsgnjx.d" },

	/* OP-FP: comparisons, funct7 1010000 and 1010001. */
	{ 0x53, 2, 0x50, RVDEC_ANY, RVDEC_F_COMPARE, "feq.s" },
	{ 0x53, 1, 0x50, RVDEC_ANY, RVDEC_F_COMPARE, "flt.s" },
	{ 0x53, 0, 0x50, RVDEC_ANY, RVDEC_F_COMPARE, "fle.s" },
	{ 0x53, 2, 0x51, RVDEC_ANY, RVDEC_F_COMPARE, "feq.d" },
	{ 0x53, 1, 0x51, RVDEC_ANY, RVDEC_F_COMPARE, "flt.d" },
	{ 0x53, 0, 0x51, RVDEC_ANY, RVDEC_F_COMPARE, "fle.d" },

	/* OP-FP: conversion between the formats, funct7 0100000 (to single) and 0100001 (to double). */
	{ 0x53, RVDEC_ANY, 0x2C, 0, RVDEC_F_TO_F_RM, "fsqrt.s" },
	{ 0x53, RVDEC_ANY, 0x2D, 0, RVDEC_F_TO_F_RM, "fsqrt.d" },
	{ 0x53, RVDEC_ANY, 0x20, 1, RVDEC_F_TO_F_RM, "fcvt.s.d" },
	{ 0x53, 0, 0x21, 0, RVDEC_F_TO_F, "fcvt.d.s" },

	/* OP-FP: floating to integer, funct7 1100000 (single) and 1100001 (double), rs2 selecting the integer type. */
	{ 0x53, RVDEC_ANY, 0x60, 0, RVDEC_F_TO_X_RM, "fcvt.w.s" },
	{ 0x53, RVDEC_ANY, 0x60, 1, RVDEC_F_TO_X_RM, "fcvt.wu.s" },
	{ 0x53, RVDEC_ANY, 0x60, 2, RVDEC_F_TO_X_RM, "fcvt.l.s" },
	{ 0x53, RVDEC_ANY, 0x60, 3, RVDEC_F_TO_X_RM, "fcvt.lu.s" },
	{ 0x53, RVDEC_ANY, 0x61, 0, RVDEC_F_TO_X_RM, "fcvt.w.d" },
	{ 0x53, RVDEC_ANY, 0x61, 1, RVDEC_F_TO_X_RM, "fcvt.wu.d" },
	{ 0x53, RVDEC_ANY, 0x61, 2, RVDEC_F_TO_X_RM, "fcvt.l.d" },
	{ 0x53, RVDEC_ANY, 0x61, 3, RVDEC_F_TO_X_RM, "fcvt.lu.d" },

	/* OP-FP: integer to floating, funct7 1101000 (single) and 1101001 (double). */
	{ 0x53, RVDEC_ANY, 0x68, 0, RVDEC_X_TO_F_RM, "fcvt.s.w" },
	{ 0x53, RVDEC_ANY, 0x68, 1, RVDEC_X_TO_F_RM, "fcvt.s.wu" },
	{ 0x53, RVDEC_ANY, 0x68, 2, RVDEC_X_TO_F_RM, "fcvt.s.l" },
	{ 0x53, RVDEC_ANY, 0x68, 3, RVDEC_X_TO_F_RM, "fcvt.s.lu" },
	{ 0x53, 0, 0x69, 0, RVDEC_X_TO_F, "fcvt.d.w" },
	{ 0x53, 0, 0x69, 1, RVDEC_X_TO_F, "fcvt.d.wu" },
	{ 0x53, RVDEC_ANY, 0x69, 2, RVDEC_X_TO_F_RM, "fcvt.d.l" },
	{ 0x53, RVDEC_ANY, 0x69, 3, RVDEC_X_TO_F_RM, "fcvt.d.lu" },

	/* OP-FP: moves of the bits, funct7 1110000, 1110001, 1111000 and 1111001, funct3 000 and rs2 00000. */
	{ 0x53, 0, 0x70, 0, RVDEC_F_MOVE_X, "fmv.x.w" },
	{ 0x53, 0, 0x71, 0, RVDEC_F_MOVE_X, "fmv.x.d" },
	{ 0x53, 0, 0x78, 0, RVDEC_X_MOVE_F, "fmv.w.x" },
	{ 0x53, 0, 0x79, 0, RVDEC_X_MOVE_F, "fmv.d.x" },

	/* The end of the table. */
	{ 0, 0, 0, 0, 0, NULL }
};

/*
 * The atomic instructions: the funct5 field of an AMO (bits 31:27) and the name it gives.
 *
 * Values referenced: [RVISA] "RV32A Standard Extension" and "RV64A Standard Extension" listings.
 */
static const struct {
	unsigned char funct5;
	const char *name;
} rvdec_amo_map[] = {
	{ 0x02, "lr" },
	{ 0x03, "sc" },
	{ 0x01, "amoswap" },
	{ 0x00, "amoadd" },
	{ 0x04, "amoxor" },
	{ 0x0C, "amoand" },
	{ 0x08, "amoor" },
	{ 0, NULL }
};

static int32_t rvdec_imm_i(uint32_t word);
static int32_t rvdec_imm_s(uint32_t word);
static int32_t rvdec_imm_b(uint32_t word);
static uint32_t rvdec_imm_u(uint32_t word);
static int32_t rvdec_imm_j(uint32_t word);
static void rvdec_set_register(struct rv_asm_operand *operand, int is_float, unsigned number);
static void rvdec_set_immediate(struct rv_asm_operand *operand, int64_t value);
static void rvdec_set_memory(struct rv_asm_operand *operand, unsigned base, int64_t offset);
static void rvdec_set_target(struct rv_asm_operand *operand, int64_t offset);
static void rvdec_set_round(struct rv_asm_operand *operand, unsigned rm);
static int rvdec_shift(uint32_t word, struct rvdec_inst *out);
static int rvdec_amo(uint32_t word, struct rvdec_inst *out);
static int rvdec_misc(uint32_t word, struct rvdec_inst *out);
static int rvdec_operands(const struct rvdec_entry *entry, uint32_t word, struct rvdec_inst *out);
static int rvdec_rounding_valid(unsigned rm);
static int rvdec_expand16(uint16_t half, uint32_t *word);
static int rvdec_expand_q0(uint16_t half, uint32_t funct3, uint32_t *word);
static int rvdec_expand_q1(uint16_t half, uint32_t funct3, uint32_t *word);
static int rvdec_expand_q2(uint16_t half, uint32_t funct3, uint32_t *word);
static uint32_t rvdec_pack_r(unsigned opcode, unsigned funct3, unsigned funct7, unsigned rd, unsigned rs1, unsigned rs2);
static uint32_t rvdec_pack_i(unsigned opcode, unsigned funct3, unsigned rd, unsigned rs1, int32_t imm);
static uint32_t rvdec_pack_s(unsigned opcode, unsigned funct3, unsigned rs1, unsigned rs2, int32_t imm);
static uint32_t rvdec_pack_b(unsigned opcode, unsigned funct3, unsigned rs1, unsigned rs2, int32_t imm);
static uint32_t rvdec_pack_u(unsigned opcode, unsigned rd, int32_t imm);
static uint32_t rvdec_pack_j(unsigned opcode, unsigned rd, int32_t imm);

/*
 * Decodes one instruction word: 0, or -1 for an encoding outside the subset (compressed instructions included).
 */
int
rvdec_decode(
	uint32_t word,
	struct rvdec_inst *out)
{
	const struct rvdec_entry *entry;
	unsigned opcode;
	unsigned funct3;
	unsigned funct7;
	unsigned rs2;
	unsigned index;
	int status;

	/* A word whose two low bits are not 11 is a compressed instruction, and one whose bits 4:2 are 111 is longer than 32 bits. */
	memset(out, 0, sizeof(*out));
	if ((word & 0x3U) != 0x3U)
		return -1;
	if ((word & 0x1CU) == 0x1CU)
		return -1;

	/* The fields that select an instruction. */
	opcode = word & 0x7FU;
	funct3 = (word >> 12) & 0x7U;
	funct7 = (word >> 25) & 0x7FU;
	rs2 = (word >> 20) & 0x1FU;

	/* The groups that are not read from the table of encodings. */
	if (opcode == 0x13 && (funct3 == 1 || funct3 == 5)) {
		status = rvdec_shift(word, out);
		if (status != 0)
			return -1;
		return 0;
	}
	if (opcode == 0x1B && (funct3 == 1 || funct3 == 5)) {
		status = rvdec_shift(word, out);
		if (status != 0)
			return -1;
		return 0;
	}
	if (opcode == 0x2F) {
		status = rvdec_amo(word, out);
		if (status != 0)
			return -1;
		return 0;
	}
	if (opcode == 0x0F || opcode == 0x73) {
		status = rvdec_misc(word, out);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Looks for the instruction in the table. */
	for (index = 0;
	     rvdec_op_map[index].name != NULL;
	     index++) {
		entry = &rvdec_op_map[index];
		if (entry->opcode != opcode)
			continue;
		if (entry->funct3 != RVDEC_ANY && entry->funct3 != funct3)
			continue;
		if (entry->funct7 != RVDEC_ANY && entry->funct7 != funct7)
			continue;
		if (entry->rs2 != RVDEC_ANY && entry->rs2 != rs2)
			continue;

		/* Found: reads its operands. */
		strcpy(out->mnemonic, entry->name);
		status = rvdec_operands(entry, word, out);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The word encodes nothing the assembler produces. */
	return -1;
}

/*
 * Expands and decodes one 16-bit RV64C halfword: 0, or -1 for reserved, HINT, or non-compressed encodings.
 */
int
rvdec_decode16(
	uint16_t half,
	uint32_t *word,
	struct rvdec_inst *out)
{
	uint32_t expanded;
	int status;

	/* Expands the compressed encoding to its equivalent 32-bit word. */
	expanded = 0U;
	status = rvdec_expand16(half, &expanded);
	if (status != 0)
		return -1;

	/* Decodes the expanded word through the standard 32-bit decoder. */
	status = rvdec_decode(expanded, out);
	if (status != 0)
		return -1;

	if (word != NULL)
		*word = expanded;

	/* Succeeded: the compressed instruction is decoded. */
	return 0;
}

/*
 * Reads the I immediate: bits 31:20 as a signed number.
 */
static int32_t
rvdec_imm_i(
	uint32_t word)
{
	int32_t value;

	/* The 12 bits, with bit 11 as the sign. */
	value = (int32_t)(word >> 20);
	if (value >= 0x800)
		value -= 0x1000;

	/* The signed value. */
	return value;
}

/*
 * Reads the S immediate: bits 31:25 are imm[11:5] and bits 11:7 are imm[4:0].
 */
static int32_t
rvdec_imm_s(
	uint32_t word)
{
	int32_t value;

	/* The two pieces joined, with bit 11 as the sign. */
	value = (int32_t)(((word >> 25) << 5) | ((word >> 7) & 0x1FU));
	if (value >= 0x800)
		value -= 0x1000;

	/* The signed value. */
	return value;
}

/*
 * Reads the B immediate: imm[12|10:5] in bits 31:25 and imm[4:1|11] in bits 11:7.
 */
static int32_t
rvdec_imm_b(
	uint32_t word)
{
	int32_t value;

	/* Puts each bit group where it belongs in the offset. */
	value = (int32_t)(((word >> 31) & 0x1U) << 12);
	value |= (int32_t)(((word >> 25) & 0x3FU) << 5);
	value |= (int32_t)(((word >> 8) & 0xFU) << 1);
	value |= (int32_t)(((word >> 7) & 0x1U) << 11);
	if (value >= 0x1000)
		value -= 0x2000;

	/* The signed offset. */
	return value;
}

/*
 * Reads the U immediate: bits 31:12, as the 20-bit field value.
 */
static uint32_t
rvdec_imm_u(
	uint32_t word)
{
	/* The upper 20 bits of the word. */
	return word >> 12;
}

/*
 * Reads the J immediate: imm[20|10:1|11|19:12] in bits 31:12.
 */
static int32_t
rvdec_imm_j(
	uint32_t word)
{
	int32_t value;

	/* Puts each bit group where it belongs in the offset. */
	value = (int32_t)(((word >> 31) & 0x1U) << 20);
	value |= (int32_t)(((word >> 21) & 0x3FFU) << 1);
	value |= (int32_t)(((word >> 20) & 0x1U) << 11);
	value |= (int32_t)(((word >> 12) & 0xFFU) << 12);
	if (value >= 0x100000)
		value -= 0x200000;

	/* The signed offset. */
	return value;
}

/*
 * Makes an operand of an integer or floating register by its number.
 */
static void
rvdec_set_register(
	struct rv_asm_operand *operand,
	int is_float,
	unsigned number)
{
	/* The register ids of the code generator number x0 and f0 from RV_X0 and RV_F0. */
	memset(operand, 0, sizeof(*operand));
	if (is_float) {
		operand->kind = RV_OPD_FREG;
		operand->reg = (cg_reg)(RV_F0 + number);
	} else {
		operand->kind = RV_OPD_XREG;
		operand->reg = (cg_reg)(RV_X0 + number);
	}
}

/*
 * Makes an operand of a constant immediate.
 */
static void
rvdec_set_immediate(
	struct rv_asm_operand *operand,
	int64_t value)
{
	/* A constant expression. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = RV_OPD_IMM;
	operand->expr.is_constant = 1;
	operand->expr.value = value;
}

/*
 * Makes a memory operand of a base register and a constant offset.
 */
static void
rvdec_set_memory(
	struct rv_asm_operand *operand,
	unsigned base,
	int64_t offset)
{
	/* The offset is a constant expression and the base an integer register. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = RV_OPD_MEM;
	operand->reg = (cg_reg)(RV_X0 + base);
	operand->expr.is_constant = 1;
	operand->expr.value = offset;
}

/*
 * Makes an operand of a branch or jump target given as an offset from the instruction.
 */
static void
rvdec_set_target(
	struct rv_asm_operand *operand,
	int64_t offset)
{
	/* The offset is a constant expression. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = RV_OPD_TARGET;
	operand->expr.is_constant = 1;
	operand->expr.value = offset;
}

/*
 * Makes a rounding mode operand.
 */
static void
rvdec_set_round(
	struct rv_asm_operand *operand,
	unsigned rm)
{
	/* The mode number is the field of the instruction. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = RV_OPD_ROUND;
	operand->value = rm;
}

/*
 * Tells whether a value of the rm field names a rounding mode (101 and 110 are reserved).
 */
static int
rvdec_rounding_valid(
	unsigned rm)
{
	/* The reserved values. */
	if (rm == 5 || rm == 6)
		return 0;

	/* A mode. */
	return 1;
}

/*
 * Reads the operands of an instruction of the table by their shape.
 *
 * Values referenced: [RVISA] "Base Instruction Formats": rd in bits 11:7, rs1 19:15, rs2 24:20, rm = funct3.
 */
static int
rvdec_operands(
	const struct rvdec_entry *entry,
	uint32_t word,
	struct rvdec_inst *out)
{
	unsigned rd;
	unsigned rs1;
	unsigned rs2;
	unsigned rm;
	int valid;

	/* The register fields and the rounding mode. */
	rd = (word >> 7) & 0x1FU;
	rs1 = (word >> 15) & 0x1FU;
	rs2 = (word >> 20) & 0x1FU;
	rm = (word >> 12) & 0x7U;

	/* Reads the operands in written order. */
	switch (entry->shape) {
	case RVDEC_X_RRR:
		rvdec_set_register(&out->op[0], 0, rd);
		rvdec_set_register(&out->op[1], 0, rs1);
		rvdec_set_register(&out->op[2], 0, rs2);
		out->operand_count = 3;
		break;

	case RVDEC_X_RRI:
		rvdec_set_register(&out->op[0], 0, rd);
		rvdec_set_register(&out->op[1], 0, rs1);
		rvdec_set_immediate(&out->op[2], rvdec_imm_i(word));
		out->operand_count = 3;
		break;

	case RVDEC_X_LOAD:
	case RVDEC_X_JALR:
		rvdec_set_register(&out->op[0], 0, rd);
		rvdec_set_memory(&out->op[1], rs1, rvdec_imm_i(word));
		out->operand_count = 2;
		break;

	case RVDEC_X_STORE:
		rvdec_set_register(&out->op[0], 0, rs2);
		rvdec_set_memory(&out->op[1], rs1, rvdec_imm_s(word));
		out->operand_count = 2;
		break;

	case RVDEC_X_BRANCH:
		rvdec_set_register(&out->op[0], 0, rs1);
		rvdec_set_register(&out->op[1], 0, rs2);
		rvdec_set_target(&out->op[2], rvdec_imm_b(word));
		out->operand_count = 3;
		break;

	case RVDEC_X_UPPER:
		rvdec_set_register(&out->op[0], 0, rd);
		rvdec_set_immediate(&out->op[1], rvdec_imm_u(word));
		out->operand_count = 2;
		break;

	case RVDEC_X_JUMP:
		rvdec_set_register(&out->op[0], 0, rd);
		rvdec_set_target(&out->op[1], rvdec_imm_j(word));
		out->operand_count = 2;
		break;

	case RVDEC_F_LOAD:
		rvdec_set_register(&out->op[0], 1, rd);
		rvdec_set_memory(&out->op[1], rs1, rvdec_imm_i(word));
		out->operand_count = 2;
		break;

	case RVDEC_F_STORE:
		rvdec_set_register(&out->op[0], 1, rs2);
		rvdec_set_memory(&out->op[1], rs1, rvdec_imm_s(word));
		out->operand_count = 2;
		break;

	case RVDEC_F_RRR_RM:
		valid = rvdec_rounding_valid(rm);
		if (!valid)
			return -1;
		rvdec_set_register(&out->op[0], 1, rd);
		rvdec_set_register(&out->op[1], 1, rs1);
		rvdec_set_register(&out->op[2], 1, rs2);
		rvdec_set_round(&out->op[3], rm);
		out->operand_count = 4;
		break;

	case RVDEC_F_RRR:
		rvdec_set_register(&out->op[0], 1, rd);
		rvdec_set_register(&out->op[1], 1, rs1);
		rvdec_set_register(&out->op[2], 1, rs2);
		out->operand_count = 3;
		break;

	case RVDEC_F_COMPARE:
		rvdec_set_register(&out->op[0], 0, rd);
		rvdec_set_register(&out->op[1], 1, rs1);
		rvdec_set_register(&out->op[2], 1, rs2);
		out->operand_count = 3;
		break;

	case RVDEC_F_TO_F_RM:
		valid = rvdec_rounding_valid(rm);
		if (!valid)
			return -1;
		rvdec_set_register(&out->op[0], 1, rd);
		rvdec_set_register(&out->op[1], 1, rs1);
		rvdec_set_round(&out->op[2], rm);
		out->operand_count = 3;
		break;

	case RVDEC_F_TO_F:
		rvdec_set_register(&out->op[0], 1, rd);
		rvdec_set_register(&out->op[1], 1, rs1);
		out->operand_count = 2;
		break;

	case RVDEC_F_TO_X_RM:
		valid = rvdec_rounding_valid(rm);
		if (!valid)
			return -1;
		rvdec_set_register(&out->op[0], 0, rd);
		rvdec_set_register(&out->op[1], 1, rs1);
		rvdec_set_round(&out->op[2], rm);
		out->operand_count = 3;
		break;

	case RVDEC_X_TO_F_RM:
		valid = rvdec_rounding_valid(rm);
		if (!valid)
			return -1;
		rvdec_set_register(&out->op[0], 1, rd);
		rvdec_set_register(&out->op[1], 0, rs1);
		rvdec_set_round(&out->op[2], rm);
		out->operand_count = 3;
		break;

	case RVDEC_X_TO_F:
		rvdec_set_register(&out->op[0], 1, rd);
		rvdec_set_register(&out->op[1], 0, rs1);
		out->operand_count = 2;
		break;

	case RVDEC_F_MOVE_X:
		rvdec_set_register(&out->op[0], 0, rd);
		rvdec_set_register(&out->op[1], 1, rs1);
		out->operand_count = 2;
		break;

	case RVDEC_X_MOVE_F:
		rvdec_set_register(&out->op[0], 1, rd);
		rvdec_set_register(&out->op[1], 0, rs1);
		out->operand_count = 2;
		break;

	default:
		return -1;
	}

	/* Succeeded: the operands are read. */
	return 0;
}

/*
 * Decodes the shifts by an immediate: the 64-bit ones in OP-IMM (funct6 in bits 31:26) and the 32-bit ones in OP-IMM-32 (funct7).
 *
 * Values referenced: [RVISA] RV64I listing: SLLI, SRLI, SRAI (funct6 000000, 000000, 010000), SLLIW, SRLIW, SRAIW (funct7 0000000, 0000000, 0100000).
 */
static int
rvdec_shift(
	uint32_t word,
	struct rvdec_inst *out)
{
	const char *name;
	unsigned opcode;
	unsigned funct3;
	unsigned rd;
	unsigned rs1;
	unsigned shamt;
	unsigned top;
	int is_word;

	/* The fields. */
	opcode = word & 0x7FU;
	funct3 = (word >> 12) & 0x7U;
	rd = (word >> 7) & 0x1FU;
	rs1 = (word >> 15) & 0x1FU;
	is_word = (opcode == 0x1B);

	/* The top bits that select the shift: funct6 for the 64-bit shifts, funct7 for the 32-bit ones. */
	top = word >> 26;
	if (is_word)
		top = word >> 25;

	/* Chooses the instruction. */
	name = NULL;
	if (funct3 == 1 && top == 0x00)
		name = is_word ? "slliw" : "slli";
	if (funct3 == 5 && top == 0x00)
		name = is_word ? "srliw" : "srli";
	if (funct3 == 5 && top == (is_word ? 0x20U : 0x10U))
		name = is_word ? "sraiw" : "srai";
	if (name == NULL)
		return -1;

	/* The amount is 6 bits for the 64-bit shifts, and 5 for the 32-bit shifts, whose bit 25 must be 0. */
	shamt = (word >> 20) & 0x3FU;
	if (is_word)
		shamt = (word >> 20) & 0x1FU;
	strcpy(out->mnemonic, name);
	rvdec_set_register(&out->op[0], 0, rd);
	rvdec_set_register(&out->op[1], 0, rs1);
	rvdec_set_immediate(&out->op[2], shamt);
	out->operand_count = 3;

	/* Succeeded: the shift is read. */
	return 0;
}

/*
 * Decodes an atomic instruction: LR, SC and the read-modify-writes, word and doubleword, with the ordering bits as a suffix.
 *
 * Values referenced: [RVISA] "RV32A Standard Extension" and "RV64A Standard Extension" listings: funct5
 * in bits 31:27, aq bit 26, rl bit 25, rs2, rs1, funct3 (010 word, 011 doubleword), rd, opcode 0101111;
 * LR has rs2 00000.
 */
static int
rvdec_amo(
	uint32_t word,
	struct rvdec_inst *out)
{
	unsigned funct5;
	unsigned funct3;
	unsigned aq;
	unsigned rl;
	unsigned rd;
	unsigned rs1;
	unsigned rs2;
	unsigned index;
	int found;

	/* The fields. */
	funct5 = word >> 27;
	aq = (word >> 26) & 1U;
	rl = (word >> 25) & 1U;
	rs2 = (word >> 20) & 0x1FU;
	rs1 = (word >> 15) & 0x1FU;
	funct3 = (word >> 12) & 0x7U;
	rd = (word >> 7) & 0x1FU;

	/* The width: word or doubleword. */
	if (funct3 != 2 && funct3 != 3)
		return -1;

	/* The operation. */
	found = 0;
	for (index = 0;
	     rvdec_amo_map[index].name != NULL;
	     index++) {
		if (rvdec_amo_map[index].funct5 == funct5) {
			found = 1;
			strcpy(out->mnemonic, rvdec_amo_map[index].name);
			break;
		}
	}
	if (!found)
		return -1;

	/* The suffixes: the width, then the ordering bits. */
	strcat(out->mnemonic, funct3 == 2 ? ".w" : ".d");
	if (aq && rl)
		strcat(out->mnemonic, ".aqrl");
	else if (aq)
		strcat(out->mnemonic, ".aq");
	else if (rl)
		strcat(out->mnemonic, ".rl");

	/* The operands: xd, then xs2 (unless a load-reserved), then the address in parentheses. */
	rvdec_set_register(&out->op[0], 0, rd);
	if (funct5 == 0x02) {
		if (rs2 != 0)
			return -1;
		rvdec_set_memory(&out->op[1], rs1, 0);
		out->operand_count = 2;
	} else {
		rvdec_set_register(&out->op[1], 0, rs2);
		rvdec_set_memory(&out->op[2], rs1, 0);
		out->operand_count = 3;
	}

	/* Succeeded: the atomic instruction is read. */
	return 0;
}

/*
 * Decodes FENCE (and FENCE.TSO), FENCE.I, the CSR instructions and the two environment instructions.
 *
 * Values referenced: [RVISA] RV32I listing: FENCE (fm, pred, succ, rs1 and rd zero, funct3 000), FENCE.TSO
 * (fm 1000, pred and succ 0011), ECALL (0x00000073) and EBREAK (0x00100073); the Zifencei chapter: FENCE.I
 * (funct3 001, the other fields zero); the Zicsr chapter: CSRRW, CSRRS and CSRRC (funct3 001, 010, 011) and
 * the same with a 5-bit immediate (funct3 101, 110, 111), the CSR number in bits 31:20.
 */
static int
rvdec_misc(
	uint32_t word,
	struct rvdec_inst *out)
{
	static const char *const csr_names[] = { "csrrw", "csrrs", "csrrc", "", "csrrwi", "csrrsi", "csrrci" };
	unsigned funct3;
	unsigned fm;
	unsigned pred;
	unsigned succ;

	/* The environment instructions are single words. */
	if (word == 0x00000073U) {
		strcpy(out->mnemonic, "ecall");
		return 0;
	}
	if (word == 0x00100073U) {
		strcpy(out->mnemonic, "ebreak");
		return 0;
	}

	/* The register and immediate forms of the CSR instructions: funct3 001, 010, 011, 101, 110 and 111 of the SYSTEM opcode. */
	if ((word & 0x7FU) == 0x73U) {
		funct3 = (word >> 12) & 0x7U;
		if (funct3 == 0 || funct3 == 4)
			return -1;

		strcpy(out->mnemonic, csr_names[funct3 - 1]);
		rvdec_set_register(&out->op[0], 0, (word >> 7) & 0x1FU);
		rvdec_set_immediate(&out->op[1], (int64_t)(word >> 20));
		if (funct3 < 4)
			rvdec_set_register(&out->op[2], 0, (word >> 15) & 0x1FU);
		else
			rvdec_set_immediate(&out->op[2], (int64_t)((word >> 15) & 0x1FU));

		out->operand_count = 3;
		return 0;
	}

	/* The instruction fence: opcode 0001111, funct3 001 and all the other fields zero. */
	if (word == 0x0000100FU) {
		strcpy(out->mnemonic, "fence.i");
		return 0;
	}

	/* A fence has the opcode 0001111, funct3 000 and zero register fields. */
	if ((word & 0x7FU) != 0x0FU)
		return -1;
	if (((word >> 12) & 0x7U) != 0 || ((word >> 7) & 0x1FU) != 0 || ((word >> 15) & 0x1FU) != 0)
		return -1;
	fm = word >> 28;
	pred = (word >> 24) & 0xFU;
	succ = (word >> 20) & 0xFU;

	/* The ordinary fence and the total store ordering fence. */
	if (fm == 0) {
		strcpy(out->mnemonic, "fence");
		memset(&out->op[0], 0, sizeof(out->op[0]));
		out->op[0].kind = RV_OPD_FENCE_SET;
		out->op[0].value = pred;
		out->op[1] = out->op[0];
		out->op[1].value = succ;
		out->operand_count = 2;
		return 0;
	}
	if (fm == 8 && pred == 3 && succ == 3) {
		strcpy(out->mnemonic, "fence.tso");
		return 0;
	}

	/* Another fm is reserved. */
	return -1;
}

/*
 * Expands one 16-bit RV64C instruction halfword into its 32-bit instruction word: 0, or -1 if invalid.
 *
 * Values referenced: [RVISA] "C" Standard Extension for Compressed Instructions,
 * "Compressed Instruction Formats" and "RVC Instruction Set Listings".
 */
static int
rvdec_expand16(
	uint16_t half,
	uint32_t *word)
{
	uint32_t op;
	uint32_t funct3;
	int status;

	/* Bits 1:0 select the quadrant; 11 is a 32-bit or longer encoding. */
	op = half & 0x3U;
	funct3 = (half >> 13) & 0x7U;
	if (op == 0U) {
		status = rvdec_expand_q0(half, funct3, word);
		return status;
	}
	if (op == 1U) {
		status = rvdec_expand_q1(half, funct3, word);
		return status;
	}
	if (op == 2U) {
		status = rvdec_expand_q2(half, funct3, word);
		return status;
	}

	return -1;
}

/* Expands Quadrant 0 (C0) compressed instructions. */
static int
rvdec_expand_q0(
	uint16_t half,
	uint32_t funct3,
	uint32_t *word)
{
	unsigned rd;
	unsigned rs1;
	unsigned rs2;
	uint32_t uimm;

	rd = 8U + ((half >> 2) & 7U);
	rs1 = 8U + ((half >> 7) & 7U);
	rs2 = rd;

	switch (funct3) {
	case 0U:
		uimm = (((uint32_t)(half >> 11) & 3U) << 4) |
		       (((uint32_t)(half >> 7) & 0xFU) << 6) |
		       (((uint32_t)(half >> 6) & 1U) << 2) |
		       (((uint32_t)(half >> 5) & 1U) << 3);
		if (uimm == 0U)
			return -1;
		*word = rvdec_pack_i(0x13U, 0U, rd, 2U, (int32_t)uimm);
		return 0;

	case 1U:
		uimm = (((uint32_t)(half >> 10) & 7U) << 3) |
		       (((uint32_t)(half >> 5) & 3U) << 6);
		*word = rvdec_pack_i(0x07U, 3U, rd, rs1, (int32_t)uimm);
		return 0;

	case 2U:
		uimm = (((uint32_t)(half >> 10) & 7U) << 3) |
		       (((uint32_t)(half >> 6) & 1U) << 2) |
		       (((uint32_t)(half >> 5) & 1U) << 6);
		*word = rvdec_pack_i(0x03U, 2U, rd, rs1, (int32_t)uimm);
		return 0;

	case 3U:
		uimm = (((uint32_t)(half >> 10) & 7U) << 3) |
		       (((uint32_t)(half >> 5) & 3U) << 6);
		*word = rvdec_pack_i(0x03U, 3U, rd, rs1, (int32_t)uimm);
		return 0;

	case 5U:
		uimm = (((uint32_t)(half >> 10) & 7U) << 3) |
		       (((uint32_t)(half >> 5) & 3U) << 6);
		*word = rvdec_pack_s(0x27U, 3U, rs1, rs2, (int32_t)uimm);
		return 0;

	case 6U:
		uimm = (((uint32_t)(half >> 10) & 7U) << 3) |
		       (((uint32_t)(half >> 6) & 1U) << 2) |
		       (((uint32_t)(half >> 5) & 1U) << 6);
		*word = rvdec_pack_s(0x23U, 2U, rs1, rs2, (int32_t)uimm);
		return 0;

	case 7U:
		uimm = (((uint32_t)(half >> 10) & 7U) << 3) |
		       (((uint32_t)(half >> 5) & 3U) << 6);
		*word = rvdec_pack_s(0x23U, 3U, rs1, rs2, (int32_t)uimm);
		return 0;

	default:
		break;
	}

	return -1;
}

/* Expands Quadrant 1 (C1) compressed instructions. */
static int
rvdec_expand_q1(
	uint16_t half,
	uint32_t funct3,
	uint32_t *word)
{
	unsigned rd;
	unsigned rs1;
	unsigned rs2;
	unsigned funct2;
	unsigned funct2b;
	unsigned bit12;
	uint32_t shamt;
	int32_t imm;

	switch (funct3) {
	case 0U:
		rd = (half >> 7) & 0x1FU;
		imm = (int32_t)((((uint32_t)(half >> 12) & 1U) << 5) |
				((uint32_t)(half >> 2) & 0x1FU));
		if (imm >= 32)
			imm -= 64;
		if (rd == 0U) {
			if (imm != 0)
				return -1;
			*word = 0x00000013U;
			return 0;
		}
		if (imm == 0)
			return -1;
		*word = rvdec_pack_i(0x13U, 0U, rd, rd, imm);
		return 0;

	case 1U:
		rd = (half >> 7) & 0x1FU;
		if (rd == 0U)
			return -1;
		imm = (int32_t)((((uint32_t)(half >> 12) & 1U) << 5) |
				((uint32_t)(half >> 2) & 0x1FU));
		if (imm >= 32)
			imm -= 64;
		*word = rvdec_pack_i(0x1BU, 0U, rd, rd, imm);
		return 0;

	case 2U:
		rd = (half >> 7) & 0x1FU;
		if (rd == 0U)
			return -1;
		imm = (int32_t)((((uint32_t)(half >> 12) & 1U) << 5) |
				((uint32_t)(half >> 2) & 0x1FU));
		if (imm >= 32)
			imm -= 64;
		*word = rvdec_pack_i(0x13U, 0U, rd, 0U, imm);
		return 0;

	case 3U:
		rd = (half >> 7) & 0x1FU;
		if (rd == 0U)
			return -1;
		if (rd == 2U) {
			imm = (int32_t)((((uint32_t)(half >> 12) & 1U) << 9) |
					(((uint32_t)(half >> 6) & 1U) << 4) |
					(((uint32_t)(half >> 5) & 1U) << 6) |
					(((uint32_t)(half >> 3) & 3U) << 7) |
					(((uint32_t)(half >> 2) & 1U) << 5));
			if (imm >= 512)
				imm -= 1024;
			if (imm == 0)
				return -1;
			*word = rvdec_pack_i(0x13U, 0U, 2U, 2U, imm);
			return 0;
		}
		imm = (int32_t)((((uint32_t)(half >> 12) & 1U) << 5) |
				((uint32_t)(half >> 2) & 0x1FU));
		if (imm >= 32)
			imm -= 64;
		if (imm == 0)
			return -1;
		*word = rvdec_pack_u(0x37U, rd, imm);
		return 0;

	case 4U:
		funct2 = (half >> 10) & 3U;
		rd = 8U + ((half >> 7) & 7U);
		if (funct2 == 0U) {
			shamt = (((uint32_t)(half >> 12) & 1U) << 5) |
				((uint32_t)(half >> 2) & 0x1FU);
			if (shamt == 0U)
				return -1;
			*word = rvdec_pack_i(0x13U, 5U, rd, rd, (int32_t)shamt);
			return 0;
		}
		if (funct2 == 1U) {
			shamt = (((uint32_t)(half >> 12) & 1U) << 5) |
				((uint32_t)(half >> 2) & 0x1FU);
			if (shamt == 0U)
				return -1;
			*word = rvdec_pack_i(0x13U, 5U, rd, rd, (int32_t)(0x400U | shamt));
			return 0;
		}
		if (funct2 == 2U) {
			imm = (int32_t)((((uint32_t)(half >> 12) & 1U) << 5) |
					((uint32_t)(half >> 2) & 0x1FU));
			if (imm >= 32)
				imm -= 64;
			*word = rvdec_pack_i(0x13U, 7U, rd, rd, imm);
			return 0;
		}
		bit12 = (half >> 12) & 1U;
		funct2b = (half >> 5) & 3U;
		rs2 = 8U + ((half >> 2) & 7U);
		if (bit12 == 0U) {
			if (funct2b == 0U)
				*word = rvdec_pack_r(0x33U, 0U, 0x20U, rd, rd, rs2);
			else if (funct2b == 1U)
				*word = rvdec_pack_r(0x33U, 4U, 0x00U, rd, rd, rs2);
			else if (funct2b == 2U)
				*word = rvdec_pack_r(0x33U, 6U, 0x00U, rd, rd, rs2);
			else
				*word = rvdec_pack_r(0x33U, 7U, 0x00U, rd, rd, rs2);
			return 0;
		}
		if (funct2b == 0U) {
			*word = rvdec_pack_r(0x3BU, 0U, 0x20U, rd, rd, rs2);
			return 0;
		}
		if (funct2b == 1U) {
			*word = rvdec_pack_r(0x3BU, 0U, 0x00U, rd, rd, rs2);
			return 0;
		}
		return -1;

	case 5U:
		imm = (int32_t)((((uint32_t)(half >> 12) & 1U) << 11) |
				(((uint32_t)(half >> 11) & 1U) << 4) |
				(((uint32_t)(half >> 9) & 3U) << 8) |
				(((uint32_t)(half >> 8) & 1U) << 10) |
				(((uint32_t)(half >> 7) & 1U) << 6) |
				(((uint32_t)(half >> 6) & 1U) << 7) |
				(((uint32_t)(half >> 3) & 7U) << 1) |
				(((uint32_t)(half >> 2) & 1U) << 5));
		if (imm >= 2048)
			imm -= 4096;
		*word = rvdec_pack_j(0x6FU, 0U, imm);
		return 0;

	case 6U:
	case 7U:
		rs1 = 8U + ((half >> 7) & 7U);
		imm = (int32_t)((((uint32_t)(half >> 12) & 1U) << 8) |
				(((uint32_t)(half >> 10) & 3U) << 3) |
				(((uint32_t)(half >> 5) & 3U) << 6) |
				(((uint32_t)(half >> 3) & 3U) << 1) |
				(((uint32_t)(half >> 2) & 1U) << 5));
		if (imm >= 256)
			imm -= 512;
		*word = rvdec_pack_b(0x63U, funct3 == 6U ? 0U : 1U, rs1, 0U, imm);
		return 0;

	default:
		break;
	}

	return -1;
}

/* Expands Quadrant 2 (C2) compressed instructions. */
static int
rvdec_expand_q2(
	uint16_t half,
	uint32_t funct3,
	uint32_t *word)
{
	unsigned rd;
	unsigned rs2;
	unsigned bit12;
	uint32_t shamt;
	uint32_t uimm;

	switch (funct3) {
	case 0U:
		rd = (half >> 7) & 0x1FU;
		shamt = (((uint32_t)(half >> 12) & 1U) << 5) |
			((uint32_t)(half >> 2) & 0x1FU);
		if (rd == 0U || shamt == 0U)
			return -1;
		*word = rvdec_pack_i(0x13U, 1U, rd, rd, (int32_t)shamt);
		return 0;

	case 1U:
		rd = (half >> 7) & 0x1FU;
		uimm = (((uint32_t)(half >> 12) & 1U) << 5) |
		       (((uint32_t)(half >> 5) & 3U) << 3) |
		       (((uint32_t)(half >> 2) & 7U) << 6);
		*word = rvdec_pack_i(0x07U, 3U, rd, 2U, (int32_t)uimm);
		return 0;

	case 2U:
		rd = (half >> 7) & 0x1FU;
		if (rd == 0U)
			return -1;
		uimm = (((uint32_t)(half >> 12) & 1U) << 5) |
		       (((uint32_t)(half >> 4) & 7U) << 2) |
		       (((uint32_t)(half >> 2) & 3U) << 6);
		*word = rvdec_pack_i(0x03U, 2U, rd, 2U, (int32_t)uimm);
		return 0;

	case 3U:
		rd = (half >> 7) & 0x1FU;
		if (rd == 0U)
			return -1;
		uimm = (((uint32_t)(half >> 12) & 1U) << 5) |
		       (((uint32_t)(half >> 5) & 3U) << 3) |
		       (((uint32_t)(half >> 2) & 7U) << 6);
		*word = rvdec_pack_i(0x03U, 3U, rd, 2U, (int32_t)uimm);
		return 0;

	case 4U:
		bit12 = (half >> 12) & 1U;
		rd = (half >> 7) & 0x1FU;
		rs2 = (half >> 2) & 0x1FU;
		if (bit12 == 0U) {
			if (rs2 == 0U) {
				if (rd == 0U)
					return -1;
				*word = rvdec_pack_i(0x67U, 0U, 0U, rd, 0);
				return 0;
			}
			if (rd == 0U)
				return -1;
			*word = rvdec_pack_i(0x13U, 0U, rd, rs2, 0);
			return 0;
		}
		if (rs2 == 0U) {
			if (rd == 0U) {
				*word = 0x00100073U;
				return 0;
			}
			*word = rvdec_pack_i(0x67U, 0U, 1U, rd, 0);
			return 0;
		}
		if (rd == 0U)
			return -1;
		*word = rvdec_pack_r(0x33U, 0U, 0x00U, rd, rd, rs2);
		return 0;

	case 5U:
		rs2 = (half >> 2) & 0x1FU;
		uimm = (((uint32_t)(half >> 10) & 7U) << 3) |
		       (((uint32_t)(half >> 7) & 7U) << 6);
		*word = rvdec_pack_s(0x27U, 3U, 2U, rs2, (int32_t)uimm);
		return 0;

	case 6U:
		rs2 = (half >> 2) & 0x1FU;
		uimm = (((uint32_t)(half >> 9) & 0xFU) << 2) |
		       (((uint32_t)(half >> 7) & 3U) << 6);
		*word = rvdec_pack_s(0x23U, 2U, 2U, rs2, (int32_t)uimm);
		return 0;

	case 7U:
		rs2 = (half >> 2) & 0x1FU;
		uimm = (((uint32_t)(half >> 10) & 7U) << 3) |
		       (((uint32_t)(half >> 7) & 7U) << 6);
		*word = rvdec_pack_s(0x23U, 3U, 2U, rs2, (int32_t)uimm);
		return 0;

	default:
		break;
	}

	return -1;
}

/* Packs an R-type 32-bit instruction word. */
static uint32_t
rvdec_pack_r(
	unsigned opcode,
	unsigned funct3,
	unsigned funct7,
	unsigned rd,
	unsigned rs1,
	unsigned rs2)
{
	return (funct7 << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode;
}

/* Packs an I-type 32-bit instruction word. */
static uint32_t
rvdec_pack_i(
	unsigned opcode,
	unsigned funct3,
	unsigned rd,
	unsigned rs1,
	int32_t imm)
{
	return (((uint32_t)imm & 0xFFFU) << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode;
}

/* Packs an S-type 32-bit instruction word. */
static uint32_t
rvdec_pack_s(
	unsigned opcode,
	unsigned funct3,
	unsigned rs1,
	unsigned rs2,
	int32_t imm)
{
	uint32_t uimm;

	uimm = (uint32_t)imm & 0xFFFU;
	return ((uimm >> 5) << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | ((uimm & 0x1FU) << 7) | opcode;
}

/* Packs a B-type 32-bit instruction word. */
static uint32_t
rvdec_pack_b(
	unsigned opcode,
	unsigned funct3,
	unsigned rs1,
	unsigned rs2,
	int32_t imm)
{
	uint32_t uimm;

	uimm = (uint32_t)imm;
	return (((uimm >> 12) & 1U) << 31) |
	       (((uimm >> 5) & 0x3FU) << 25) |
	       (rs2 << 20) |
	       (rs1 << 15) |
	       (funct3 << 12) |
	       (((uimm >> 1) & 0xFU) << 8) |
	       (((uimm >> 11) & 1U) << 7) |
	       opcode;
}

/* Packs a U-type 32-bit instruction word. */
static uint32_t
rvdec_pack_u(
	unsigned opcode,
	unsigned rd,
	int32_t imm)
{
	return (((uint32_t)imm & 0xFFFFFU) << 12) | (rd << 7) | opcode;
}

/* Packs a J-type 32-bit instruction word. */
static uint32_t
rvdec_pack_j(
	unsigned opcode,
	unsigned rd,
	int32_t imm)
{
	uint32_t uimm;

	uimm = (uint32_t)imm;
	return (((uimm >> 20) & 1U) << 31) |
	       (((uimm >> 1) & 0x3FFU) << 21) |
	       (((uimm >> 11) & 1U) << 20) |
	       (((uimm >> 12) & 0xFFU) << 12) |
	       (rd << 7) |
	       opcode;
}
