/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compresses 32-bit riscv64 instruction words into 16-bit RV64C encodings.
 *
 * Every decision is made from the 32-bit instruction word alone, following the
 * RISC-V Unprivileged ISA "C" Standard Extension for Compressed Instructions
 * ("Compressed Instruction Formats" and "RVC Instruction Set Listings").
 * Jumps, conditional branches, ebreak, and instructions with relocations stay
 * 32-bit words; only register-only and immediate instructions whose operands
 * satisfy every sign, alignment, non-zero, and register-range rule are
 * compressed.
 */

#include <stddef.h>
#include <stdint.h>

#include "riscv64/rv.h"

static int rv_is_compressed_reg(unsigned reg);
static int32_t rv_decode_i_imm(uint32_t word);
static int32_t rv_decode_s_imm(uint32_t word);
static int32_t rv_decode_u_imm(uint32_t word);
static unsigned rv_compress_load(uint32_t funct3, unsigned rd, unsigned rs1, int32_t imm, uint16_t *half);
static unsigned rv_compress_load_fp(uint32_t funct3, unsigned rd, unsigned rs1, int32_t imm, uint16_t *half);
static unsigned rv_compress_store(uint32_t funct3, unsigned rs1, unsigned rs2, int32_t imm, uint16_t *half);
static unsigned rv_compress_store_fp(uint32_t funct3, unsigned rs1, unsigned rs2, int32_t imm, uint16_t *half);
static unsigned rv_compress_op_imm(uint32_t word, uint32_t funct3, unsigned rd, unsigned rs1, int32_t imm, uint16_t *half);
static unsigned rv_compress_op_imm32(uint32_t funct3, unsigned rd, unsigned rs1, int32_t imm, uint16_t *half);
static unsigned rv_compress_op(uint32_t funct7, uint32_t funct3, unsigned rd, unsigned rs1, unsigned rs2, uint16_t *half);
static unsigned rv_compress_op32(uint32_t funct7, uint32_t funct3, unsigned rd, unsigned rs1, unsigned rs2, uint16_t *half);
static unsigned rv_compress_jalr(uint32_t funct3, unsigned rd, unsigned rs1, int32_t imm, uint16_t *half);

/*
 * Compresses one 32-bit riscv64 instruction word into its 16-bit RV64C form.
 *
 * Returns 1 and stores the encoding in *half when the word matches an eligible
 * entry of the RV64C instruction set; returns 0 otherwise without modifying *half.
 *
 * Values referenced: [RVISA] "C" Standard Extension for Compressed
 * Instructions, "Compressed Instruction Formats" and "RVC Instruction Set
 * Listings" (Quadrants 0, 1, 2 for RV64C).
 */
unsigned
rv_compress(
	uint32_t word,
	uint16_t *half)
{
	uint32_t opcode;
	uint32_t funct3;
	uint32_t funct7;
	unsigned rd;
	unsigned rs1;
	unsigned rs2;
	int32_t imm_i;
	int32_t imm_s;
	int32_t imm_u;

	/* Refuses a missing output pointer or a non-32-bit instruction encoding. */
	if (half == NULL)
		return 0;
	if ((word & 0x3U) != 0x3U)
		return 0;
	if ((word & 0x1CU) == 0x1CU)
		return 0;

	/* Extracts the common instruction fields from the 32-bit word. */
	opcode = word & 0x7FU;
	rd = (unsigned)((word >> 7) & 0x1FU);
	funct3 = (word >> 12) & 0x7U;
	rs1 = (unsigned)((word >> 15) & 0x1FU);
	rs2 = (unsigned)((word >> 20) & 0x1FU);
	funct7 = (word >> 25) & 0x7FU;

	/* Dispatches by major opcode to the matching RV64C compression rules. */
	switch (opcode) {
	case 0x03U:
		imm_i = rv_decode_i_imm(word);
		return rv_compress_load(funct3, rd, rs1, imm_i, half);

	case 0x07U:
		imm_i = rv_decode_i_imm(word);
		return rv_compress_load_fp(funct3, rd, rs1, imm_i, half);

	case 0x23U:
		imm_s = rv_decode_s_imm(word);
		return rv_compress_store(funct3, rs1, rs2, imm_s, half);

	case 0x27U:
		imm_s = rv_decode_s_imm(word);
		return rv_compress_store_fp(funct3, rs1, rs2, imm_s, half);

	case 0x13U:
		imm_i = rv_decode_i_imm(word);
		return rv_compress_op_imm(word, funct3, rd, rs1, imm_i, half);

	case 0x1BU:
		imm_i = rv_decode_i_imm(word);
		return rv_compress_op_imm32(funct3, rd, rs1, imm_i, half);

	case 0x37U:
		imm_u = rv_decode_u_imm(word);
		if (rd != 0U &&
		    rd != 2U &&
		    imm_u != 0 &&
		    imm_u >= -32 &&
		    imm_u <= 31) {
			*half = (uint16_t)(0x6001U |
					   ((((uint32_t)imm_u >> 5) & 1U) << 12) |
					   (rd << 7) |
					   (((uint32_t)imm_u & 0x1FU) << 2));
			return 1;
		}
		return 0;

	case 0x33U:
		return rv_compress_op(funct7, funct3, rd, rs1, rs2, half);

	case 0x3BU:
		return rv_compress_op32(funct7, funct3, rd, rs1, rs2, half);

	case 0x67U:
		imm_i = rv_decode_i_imm(word);
		return rv_compress_jalr(funct3, rd, rs1, imm_i, half);

	default:
		break;
	}

	/* Any other opcode has no compressed counterpart here. */
	return 0;
}

/* Tells whether a register number is in the compressed register subset x8..x15 / f8..f15. */
static int
rv_is_compressed_reg(
	unsigned reg)
{
	/* Registers 8 through 15 encode in 3 bits as reg - 8. */
	if (reg >= 8U && reg <= 15U)
		return 1;

	return 0;
}

/* Extracts the signed 12-bit I-type immediate from word. */
static int32_t
rv_decode_i_imm(
	uint32_t word)
{
	int32_t value;

	/* Sign-extends bits 31:20 from bit 11. */
	value = (int32_t)(word >> 20);
	if (value >= 0x800)
		value -= 0x1000;

	return value;
}

/* Extracts the signed 12-bit S-type immediate from word. */
static int32_t
rv_decode_s_imm(
	uint32_t word)
{
	int32_t value;

	/* Joins imm[11:5] in bits 31:25 with imm[4:0] in bits 11:7 and sign-extends. */
	value = (int32_t)(((word >> 25) << 5) | ((word >> 7) & 0x1FU));
	if (value >= 0x800)
		value -= 0x1000;

	return value;
}

/* Extracts the signed 20-bit U-type upper immediate from word. */
static int32_t
rv_decode_u_imm(
	uint32_t word)
{
	int32_t value;

	/* Sign-extends bits 31:12 from bit 19. */
	value = (int32_t)(word >> 12);
	if (value >= 0x80000)
		value -= 0x100000;

	return value;
}

/* Compresses integer load instructions (lw -> c.lwsp / c.lw, ld -> c.ldsp / c.ld). */
static unsigned
rv_compress_load(
	uint32_t funct3,
	unsigned rd,
	unsigned rs1,
	int32_t imm,
	uint16_t *half)
{
	uint32_t uimm;

	/* Negative offsets cannot be encoded in RVC loads. */
	if (imm < 0)
		return 0;
	uimm = (uint32_t)imm;

	/* Word loads: c.lwsp uses sp with non-zero rd, c.lw uses compressed registers. */
	if (funct3 == 2U) {
		if (rs1 == 2U && rd != 0U && (uimm & 3U) == 0U && uimm <= 252U) {
			*half = (uint16_t)(0x4002U |
					   (((uimm >> 5) & 1U) << 12) |
					   (rd << 7) |
					   (((uimm >> 2) & 7U) << 4) |
					   (((uimm >> 6) & 3U) << 2));
			return 1;
		}
		if (rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs1) && (uimm & 3U) == 0U && uimm <= 124U) {
			*half = (uint16_t)(0x4000U |
					   (((uimm >> 3) & 7U) << 10) |
					   ((rs1 & 7U) << 7) |
					   (((uimm >> 2) & 1U) << 6) |
					   (((uimm >> 6) & 1U) << 5) |
					   ((rd & 7U) << 2));
			return 1;
		}
		return 0;
	}

	/* Doubleword loads: c.ldsp uses sp with non-zero rd, c.ld uses compressed registers. */
	if (funct3 == 3U) {
		if (rs1 == 2U && rd != 0U && (uimm & 7U) == 0U && uimm <= 504U) {
			*half = (uint16_t)(0x6002U |
					   (((uimm >> 5) & 1U) << 12) |
					   (rd << 7) |
					   (((uimm >> 3) & 3U) << 5) |
					   (((uimm >> 6) & 7U) << 2));
			return 1;
		}
		if (rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs1) && (uimm & 7U) == 0U && uimm <= 248U) {
			*half = (uint16_t)(0x6000U |
					   (((uimm >> 3) & 7U) << 10) |
					   ((rs1 & 7U) << 7) |
					   (((uimm >> 6) & 3U) << 5) |
					   ((rd & 7U) << 2));
			return 1;
		}
		return 0;
	}

	return 0;
}

/* Compresses floating-point doubleword loads (fld -> c.fldsp / c.fld). */
static unsigned
rv_compress_load_fp(
	uint32_t funct3,
	unsigned rd,
	unsigned rs1,
	int32_t imm,
	uint16_t *half)
{
	uint32_t uimm;

	/* Only doubleword loads have RV64C forms, with non-negative 8-byte aligned offsets. */
	if (funct3 != 3U || imm < 0)
		return 0;
	uimm = (uint32_t)imm;
	if ((uimm & 7U) != 0U)
		return 0;

	/* c.fldsp allows any floating destination register f0..f31. */
	if (rs1 == 2U && uimm <= 504U) {
		*half = (uint16_t)(0x2002U |
				   (((uimm >> 5) & 1U) << 12) |
				   (rd << 7) |
				   (((uimm >> 3) & 3U) << 5) |
				   (((uimm >> 6) & 7U) << 2));
		return 1;
	}

	/* c.fld restricts both base and destination to compressed registers. */
	if (rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs1) && uimm <= 248U) {
		*half = (uint16_t)(0x2000U |
				   (((uimm >> 3) & 7U) << 10) |
				   ((rs1 & 7U) << 7) |
				   (((uimm >> 6) & 3U) << 5) |
				   ((rd & 7U) << 2));
		return 1;
	}

	return 0;
}

/* Compresses integer store instructions (sw -> c.swsp / c.sw, sd -> c.sdsp / c.sd). */
static unsigned
rv_compress_store(
	uint32_t funct3,
	unsigned rs1,
	unsigned rs2,
	int32_t imm,
	uint16_t *half)
{
	uint32_t uimm;

	/* Negative offsets cannot be encoded in RVC stores. */
	if (imm < 0)
		return 0;
	uimm = (uint32_t)imm;

	/* Word stores: c.swsp from sp, c.sw with compressed registers. */
	if (funct3 == 2U) {
		if (rs1 == 2U && (uimm & 3U) == 0U && uimm <= 252U) {
			*half = (uint16_t)(0xC002U |
					   (((uimm >> 2) & 0xFU) << 9) |
					   (((uimm >> 6) & 3U) << 7) |
					   (rs2 << 2));
			return 1;
		}
		if (rv_is_compressed_reg(rs1) && rv_is_compressed_reg(rs2) && (uimm & 3U) == 0U && uimm <= 124U) {
			*half = (uint16_t)(0xC000U |
					   (((uimm >> 3) & 7U) << 10) |
					   ((rs1 & 7U) << 7) |
					   (((uimm >> 2) & 1U) << 6) |
					   (((uimm >> 6) & 1U) << 5) |
					   ((rs2 & 7U) << 2));
			return 1;
		}
		return 0;
	}

	/* Doubleword stores: c.sdsp from sp, c.sd with compressed registers. */
	if (funct3 == 3U) {
		if (rs1 == 2U && (uimm & 7U) == 0U && uimm <= 504U) {
			*half = (uint16_t)(0xE002U |
					   (((uimm >> 3) & 7U) << 10) |
					   (((uimm >> 6) & 7U) << 7) |
					   (rs2 << 2));
			return 1;
		}
		if (rv_is_compressed_reg(rs1) && rv_is_compressed_reg(rs2) && (uimm & 7U) == 0U && uimm <= 248U) {
			*half = (uint16_t)(0xE000U |
					   (((uimm >> 3) & 7U) << 10) |
					   ((rs1 & 7U) << 7) |
					   (((uimm >> 6) & 3U) << 5) |
					   ((rs2 & 7U) << 2));
			return 1;
		}
		return 0;
	}

	return 0;
}

/* Compresses floating-point doubleword stores (fsd -> c.fsdsp / c.fsd). */
static unsigned
rv_compress_store_fp(
	uint32_t funct3,
	unsigned rs1,
	unsigned rs2,
	int32_t imm,
	uint16_t *half)
{
	uint32_t uimm;

	/* Only doubleword stores have RV64C forms, with non-negative 8-byte aligned offsets. */
	if (funct3 != 3U || imm < 0)
		return 0;
	uimm = (uint32_t)imm;
	if ((uimm & 7U) != 0U)
		return 0;

	/* c.fsdsp allows any floating source register f0..f31. */
	if (rs1 == 2U && uimm <= 504U) {
		*half = (uint16_t)(0xA002U |
				   (((uimm >> 3) & 7U) << 10) |
				   (((uimm >> 6) & 7U) << 7) |
				   (rs2 << 2));
		return 1;
	}

	/* c.fsd restricts both base and source to compressed registers. */
	if (rv_is_compressed_reg(rs1) && rv_is_compressed_reg(rs2) && uimm <= 248U) {
		*half = (uint16_t)(0xA000U |
				   (((uimm >> 3) & 7U) << 10) |
				   ((rs1 & 7U) << 7) |
				   (((uimm >> 6) & 3U) << 5) |
				   ((rs2 & 7U) << 2));
		return 1;
	}

	return 0;
}

/* Compresses OP-IMM instructions (addi, slli, srli, srai, andi). */
static unsigned
rv_compress_op_imm(
	uint32_t word,
	uint32_t funct3,
	unsigned rd,
	unsigned rs1,
	int32_t imm,
	uint16_t *half)
{
	uint32_t funct6;
	uint32_t shamt;
	uint32_t uimm;

	/* addi covers c.nop, c.mv, c.li, c.addi, c.addi16sp, and c.addi4spn. */
	if (funct3 == 0U) {
		if (rd == 0U && rs1 == 0U && imm == 0) {
			*half = 0x0001U;
			return 1;
		}
		if (rd != 0U && rs1 != 0U && imm == 0) {
			*half = (uint16_t)(0x8002U | (rd << 7) | (rs1 << 2));
			return 1;
		}
		if (rd != 0U && rs1 == 0U && imm >= -32 && imm <= 31) {
			uimm = (uint32_t)imm;
			*half = (uint16_t)(0x4001U |
					   (((uimm >> 5) & 1U) << 12) |
					   (rd << 7) |
					   ((uimm & 0x1FU) << 2));
			return 1;
		}
		if (rd != 0U && rd == rs1 && imm != 0 && imm >= -32 && imm <= 31) {
			uimm = (uint32_t)imm;
			*half = (uint16_t)(0x0001U |
					   (((uimm >> 5) & 1U) << 12) |
					   (rd << 7) |
					   ((uimm & 0x1FU) << 2));
			return 1;
		}
		if (rd == 2U && rs1 == 2U && imm != 0 && (imm & 15) == 0 && imm >= -512 && imm <= 496) {
			uimm = (uint32_t)imm;
			*half = (uint16_t)(0x6101U |
					   (((uimm >> 9) & 1U) << 12) |
					   (((uimm >> 4) & 1U) << 6) |
					   (((uimm >> 6) & 1U) << 5) |
					   (((uimm >> 7) & 3U) << 3) |
					   (((uimm >> 5) & 1U) << 2));
			return 1;
		}
		if (rv_is_compressed_reg(rd) && rs1 == 2U && (imm & 3) == 0 && imm >= 4 && imm <= 1020) {
			uimm = (uint32_t)imm;
			*half = (uint16_t)(0x0000U |
					   (((uimm >> 4) & 3U) << 11) |
					   (((uimm >> 6) & 0xFU) << 7) |
					   (((uimm >> 2) & 1U) << 6) |
					   (((uimm >> 3) & 1U) << 5) |
					   ((rd & 7U) << 2));
			return 1;
		}
		return 0;
	}

	/* slli compresses to c.slli for non-zero rd and non-zero 6-bit shamt. */
	if (funct3 == 1U) {
		funct6 = (word >> 26) & 0x3FU;
		shamt = (word >> 20) & 0x3FU;
		if (funct6 == 0x00U && rd == rs1 && rd != 0U && shamt >= 1U) {
			*half = (uint16_t)(0x0002U |
					   (((shamt >> 5) & 1U) << 12) |
					   (rd << 7) |
					   ((shamt & 0x1FU) << 2));
			return 1;
		}
		return 0;
	}

	/* srli and srai compress to c.srli and c.srai for compressed registers and non-zero shamt. */
	if (funct3 == 5U) {
		funct6 = (word >> 26) & 0x3FU;
		shamt = (word >> 20) & 0x3FU;
		if (rd == rs1 && rv_is_compressed_reg(rd) && shamt >= 1U) {
			if (funct6 == 0x00U) {
				*half = (uint16_t)(0x8001U |
						   (((shamt >> 5) & 1U) << 12) |
						   ((rd & 7U) << 7) |
						   ((shamt & 0x1FU) << 2));
				return 1;
			}
			if (funct6 == 0x10U) {
				*half = (uint16_t)(0x8401U |
						   (((shamt >> 5) & 1U) << 12) |
						   ((rd & 7U) << 7) |
						   ((shamt & 0x1FU) << 2));
				return 1;
			}
		}
		return 0;
	}

	/* andi compresses to c.andi for compressed registers and signed 6-bit immediate. */
	if (funct3 == 7U) {
		if (rd == rs1 && rv_is_compressed_reg(rd) && imm >= -32 && imm <= 31) {
			uimm = (uint32_t)imm;
			*half = (uint16_t)(0x8801U |
					   (((uimm >> 5) & 1U) << 12) |
					   ((rd & 7U) << 7) |
					   ((uimm & 0x1FU) << 2));
			return 1;
		}
		return 0;
	}

	return 0;
}

/* Compresses OP-IMM-32 instructions (addiw -> c.addiw). */
static unsigned
rv_compress_op_imm32(
	uint32_t funct3,
	unsigned rd,
	unsigned rs1,
	int32_t imm,
	uint16_t *half)
{
	uint32_t uimm;

	/* c.addiw requires rd == rs1, rd != 0, and a signed 6-bit immediate (zero allowed). */
	if (funct3 == 0U && rd != 0U && rd == rs1 && imm >= -32 && imm <= 31) {
		uimm = (uint32_t)imm;
		*half = (uint16_t)(0x2001U |
				   (((uimm >> 5) & 1U) << 12) |
				   (rd << 7) |
				   ((uimm & 0x1FU) << 2));
		return 1;
	}

	return 0;
}

/* Compresses OP register-register instructions (add, sub, xor, or, and). */
static unsigned
rv_compress_op(
	uint32_t funct7,
	uint32_t funct3,
	unsigned rd,
	unsigned rs1,
	unsigned rs2,
	uint16_t *half)
{
	/* add compresses to c.mv when one operand is zero, or c.add when one equals rd. */
	if (funct7 == 0x00U && funct3 == 0U) {
		if (rd != 0U && rs1 == 0U && rs2 != 0U) {
			*half = (uint16_t)(0x8002U | (rd << 7) | (rs2 << 2));
			return 1;
		}
		if (rd != 0U && rs2 == 0U && rs1 != 0U) {
			*half = (uint16_t)(0x8002U | (rd << 7) | (rs1 << 2));
			return 1;
		}
		if (rd != 0U && rd == rs1 && rs2 != 0U) {
			*half = (uint16_t)(0x9002U | (rd << 7) | (rs2 << 2));
			return 1;
		}
		if (rd != 0U && rd == rs2 && rs1 != 0U) {
			*half = (uint16_t)(0x9002U | (rd << 7) | (rs1 << 2));
			return 1;
		}
		return 0;
	}

	/* sub is not commutative and requires compressed registers with rd == rs1. */
	if (funct7 == 0x20U && funct3 == 0U) {
		if (rd == rs1 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs2)) {
			*half = (uint16_t)(0x8C01U | ((rd & 7U) << 7) | ((rs2 & 7U) << 2));
			return 1;
		}
		return 0;
	}

	/* xor, or, and and are commutative and require compressed registers. */
	if (funct7 == 0x00U && funct3 == 4U) {
		if (rd == rs1 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs2)) {
			*half = (uint16_t)(0x8C21U | ((rd & 7U) << 7) | ((rs2 & 7U) << 2));
			return 1;
		}
		if (rd == rs2 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs1)) {
			*half = (uint16_t)(0x8C21U | ((rd & 7U) << 7) | ((rs1 & 7U) << 2));
			return 1;
		}
		return 0;
	}
	if (funct7 == 0x00U && funct3 == 6U) {
		if (rd == rs1 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs2)) {
			*half = (uint16_t)(0x8C41U | ((rd & 7U) << 7) | ((rs2 & 7U) << 2));
			return 1;
		}
		if (rd == rs2 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs1)) {
			*half = (uint16_t)(0x8C41U | ((rd & 7U) << 7) | ((rs1 & 7U) << 2));
			return 1;
		}
		return 0;
	}
	if (funct7 == 0x00U && funct3 == 7U) {
		if (rd == rs1 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs2)) {
			*half = (uint16_t)(0x8C61U | ((rd & 7U) << 7) | ((rs2 & 7U) << 2));
			return 1;
		}
		if (rd == rs2 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs1)) {
			*half = (uint16_t)(0x8C61U | ((rd & 7U) << 7) | ((rs1 & 7U) << 2));
			return 1;
		}
		return 0;
	}

	return 0;
}

/* Compresses OP-32 register-register instructions (subw -> c.subw, addw -> c.addw). */
static unsigned
rv_compress_op32(
	uint32_t funct7,
	uint32_t funct3,
	unsigned rd,
	unsigned rs1,
	unsigned rs2,
	uint16_t *half)
{
	/* subw is not commutative and requires compressed registers with rd == rs1. */
	if (funct7 == 0x20U && funct3 == 0U) {
		if (rd == rs1 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs2)) {
			*half = (uint16_t)(0x9C01U | ((rd & 7U) << 7) | ((rs2 & 7U) << 2));
			return 1;
		}
		return 0;
	}

	/* addw is commutative and requires compressed registers. */
	if (funct7 == 0x00U && funct3 == 0U) {
		if (rd == rs1 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs2)) {
			*half = (uint16_t)(0x9C21U | ((rd & 7U) << 7) | ((rs2 & 7U) << 2));
			return 1;
		}
		if (rd == rs2 && rv_is_compressed_reg(rd) && rv_is_compressed_reg(rs1)) {
			*half = (uint16_t)(0x9C21U | ((rd & 7U) << 7) | ((rs1 & 7U) << 2));
			return 1;
		}
		return 0;
	}

	return 0;
}

/* Compresses register-indirect jumps (jalr x0, 0(rs1) -> c.jr, jalr x1, 0(rs1) -> c.jalr). */
static unsigned
rv_compress_jalr(
	uint32_t funct3,
	unsigned rd,
	unsigned rs1,
	int32_t imm,
	uint16_t *half)
{
	/* Only zero-offset jumps with non-zero source and rd in {0, 1} compress. */
	if (funct3 != 0U || imm != 0 || rs1 == 0U)
		return 0;
	if (rd == 0U) {
		*half = (uint16_t)(0x8002U | (rs1 << 7));
		return 1;
	}
	if (rd == 1U) {
		*half = (uint16_t)(0x9002U | (rs1 << 7));
		return 1;
	}

	return 0;
}
