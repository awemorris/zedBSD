/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vector instructions of the arm64 assembler: their table of forms, the
 * matching of the operands, the writing of the word, and the parsing of the
 * vector operands.  The rest of the instructions are in a64_enc.c, which
 * asks this file when none of its forms takes an instruction.
 *
 * One form of a vector mnemonic serves many arrangements ("add v0.4s,
 * v1.4s, v2.4s" and "add v0.8b, v1.8b, v2.8b" are one row), so a row of
 * a64_vec_forms names the shape of each operand relative to one
 * arrangement t, and the set of arrangements the instruction takes.  The
 * encoder tries the arrangements of a row from the smallest, and the first
 * that every operand fits gives the word.  A row with has_second also
 * answers to its name with a 2 appended, whose narrow side is the whole
 * 128-bit register.  The scalar forms (add d0, d1, d2) are arrangements
 * too.
 *
 * Operand syntax: v0..v31 with an arrangement 8b, 16b, 4h, 8h, 2s, 4s, 1d
 * or 2d, or with an element letter b, h, s or d and the index of a lane
 * (v2.s[1]), in either case; and a list of 1 to 4 registers of one
 * arrangement that follow one another, written with commas or as a range
 * ({ v0.4s, v1.4s } or { v0.4s-v3.4s }), v31 being followed by v0 and a
 * range not ending where it begins; a list of element letters with the index
 * of a lane ({ v0.s, v1.s }[1]); and "msl #n" after the immediate of movi and
 * mvni.  The address of a load or store of structures is a memory operand,
 * which a64_enc.c reads.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "as/as.h"
#include "arm64/a64.h"

/*
 * The arrangements, numbered so that the element of a vector arrangement t
 * has 8 << (t >> 1) bits and t & 1 says that it takes 128 bits: 8B 16B 4H
 * 8H 2S 4S 1D 2D.  From A64_VEC_SCALAR on stand the scalar forms with an
 * element of 1, 2, 4 and 8 bytes.
 */
#define A64_VEC_SCALAR		8U
#define A64_VEC_ARRANGEMENTS	12U

/* The sets of arrangements a form takes, one bit for each number. */
#define A64VA_8B		(1U << 0)
#define A64VA_16B		(1U << 1)
#define A64VA_4H		(1U << 2)
#define A64VA_8H		(1U << 3)
#define A64VA_2S		(1U << 4)
#define A64VA_4S		(1U << 5)
#define A64VA_1D		(1U << 6)
#define A64VA_2D		(1U << 7)
#define A64VA_SB		(1U << 8)
#define A64VA_SH		(1U << 9)
#define A64VA_SS		(1U << 10)
#define A64VA_SD		(1U << 11)
#define A64VA_B			(A64VA_8B | A64VA_16B)
#define A64VA_BH		(A64VA_B | A64VA_4H | A64VA_8H)
#define A64VA_HS		(A64VA_4H | A64VA_8H | A64VA_2S | A64VA_4S)
#define A64VA_I			(A64VA_BH | A64VA_2S | A64VA_4S)
#define A64VA_A			(A64VA_I | A64VA_2D)
#define A64VA_F			(A64VA_2S | A64VA_4S | A64VA_2D)
#define A64VA_R			(A64VA_A | A64VA_1D)
#define A64VA_N			(A64VA_8B | A64VA_4H | A64VA_2S)
#define A64VA_NHS		(A64VA_4H | A64VA_2S)
#define A64VA_L			(A64VA_BH | A64VA_4S)

/*
 * What an operand of a form must be, relative to the arrangement t of the
 * instruction, whose element has 1 << n bytes.
 */
enum a64_vec_shape {
	A64VS_NONE = 0,		/* no operand: the form ends */
	A64VS_T,		/* a vector of t; a scalar register of the element when t is scalar */
	A64VS_TW,		/* a 128-bit vector of the doubled element; a scalar register of it when t is scalar */
	A64VS_TL,		/* a vector of the doubled element and the size of t */
	A64VS_TE,		/* a scalar register of the element */
	A64VS_TEW,		/* a scalar register of the doubled element */
	A64VS_IMM,		/* a constant immediate */
	A64VS_ZERO,		/* the immediate 0 */
	A64VS_E,		/* a lane of the element (v2.s[1]) */
	A64VS_G,		/* an x register for an element of 8 bytes, a w register for a smaller one, not sp */
	A64VS_W,		/* a w register, not wsp */
	A64VS_X,		/* an x register, not sp */
	A64VS_LB,		/* a list of 1 to 4 registers of 16 bytes */
	A64VS_LSL,		/* "lsl #n", which may be left out; the last operand of its form */
	A64VS_MSL,		/* "msl #n" */
	A64VS_FIMM,		/* a floating-point constant, or an integer constant that stands for one */
	A64VS_L1,		/* a list of 1 register of t */
	A64VS_L2,		/* a list of 2 registers of t */
	A64VS_L3,		/* a list of 3 registers of t */
	A64VS_L4,		/* a list of 4 registers of t */
	A64VS_E1,		/* a lane of the element in 1 register */
	A64VS_E2,		/* a lane of the element in each of 2 registers */
	A64VS_E3,		/* a lane of the element in each of 3 registers */
	A64VS_E4,		/* a lane of the element in each of 4 registers */
	A64VS_MEM,		/* [base], [base], #n or [base], xm; the last operand of its form */
	A64VS_FZERO		/* #0.0 or #0, which the word does not hold */
};

/*
 * Where an operand of a form goes in the word.
 */
enum a64_vec_field {
	A64VF_NONE = 0,		/* nowhere */
	A64VF_RD,		/* bits 4:0 */
	A64VF_RN,		/* bits 9:5 */
	A64VF_RM,		/* bits 20:16 */
	A64VF_RN_RM,		/* bits 9:5 and 20:16 */
	A64VF_SHLL,		/* the shift of shll, which is the width of the element and is not written */
	A64VF_RM_LANE,		/* a register in bits 19:16 or 20:16, and the lane in H, L and M */
	A64VF_SHR,		/* a right shift of 1 to the width, as twice the width less it in bits 22:16 */
	A64VF_SHL,		/* a left shift of 0 to the width less 1, as the width plus it in bits 22:16 */
	A64VF_RN_LANE,		/* a register in bits 9:5 and the element and its index in bits 20:16 */
	A64VF_RD_LANE,		/* a register in bits 4:0 and the element and its index in bits 20:16 */
	A64VF_RN_LANE4,		/* a register in bits 9:5 and the index of the source element of ins in bits 14:11 */
	A64VF_RN_TOP,		/* a register in bits 9:5 of which only the lane 1 is taken */
	A64VF_RD_TOP,		/* a register in bits 4:0 of which only the lane 1 is taken */
	A64VF_EXT,		/* the first byte of ext in bits 14:11: 0 to 7, or to 15 for 16b */
	A64VF_TBL,		/* the first register of a table in bits 9:5 and the number less 1 in bits 14:13 */
	A64VF_IMM8,		/* 0 to 255, the high 3 bits in bits 18:16 and the low 5 in bits 9:5 */
	A64VF_IMM64,		/* a doubleword of bytes 0x00 and 0xFF, one bit for each byte, where IMM8 goes */
	A64VF_LSL16,		/* a shift of 0 or 8 in bit 13 */
	A64VF_LSL32,		/* a shift of 0, 8, 16 or 24 in bits 14:13 */
	A64VF_MSL,		/* a shift of 8 or 16 in bit 12 */
	A64VF_FIMM8,		/* the 8 bits of a floating-point immediate, where IMM8 goes */
	A64VF_RD_LDLANE		/* the first register of a list in bits 4:0 and the lane in Q, S and size */
};

/*
 * Which bits of the word the arrangement sets.
 */
enum a64_vec_size {
	A64VK_NONE = 0,		/* none */
	A64VK_SIZE,		/* the element size in bits 23:22, Q in bit 30, and the scalar class */
	A64VK_Q,		/* Q in bit 30, and the scalar class */
	A64VK_SIZE8,		/* the width of the element in bits 22:16 (sxtl, uxtl), Q and the scalar class */
	A64VK_FP,		/* the size of a floating-point element in bit 22, Q and the scalar class */
	A64VK_GEN,		/* Q in bit 30 and the element size as the lowest set bit of imm5 (dup from a register) */
	A64VK_QBIT,		/* Q in bit 30 only, without the scalar class (movi of d0 and of v0.2d) */
	A64VK_LDST,		/* Q in bit 30 and the element size in bits 11:10 */
	A64VK_FPW,		/* the size of the narrow side of a conversion in bit 22 (half or single), Q and the scalar class */
	A64VK_FPONLY		/* the size of a floating-point element in bit 22, for a base that is a scalar form */
};

/* One form of a vector instruction. */
struct a64_vec_form {
	const char *mnemonic;
	unsigned char shapes[4];	/* enum a64_vec_shape */
	unsigned char fields[4];	/* enum a64_vec_field */
	unsigned short arrangements;	/* A64VA_* */
	unsigned char size_kind;	/* enum a64_vec_size */
	unsigned char has_second;	/* the name with a 2 takes the upper halves */
	uint32_t base;			/* the word with the fields and the size clear */
};

/*
 * The forms.
 *
 * Values referenced: [ARMARM] the encoding diagrams of Advanced SIMD three
 * same, two-register miscellaneous, across lanes, scalar pairwise, three
 * different, vector by indexed element, shift by immediate, copy, permute,
 * extract and table lookup, the moves between a general register and the
 * upper half of a vector register, modified immediate, the loads and stores
 * of multiple and of single structures, and the scalar forms of them; the
 * floating-point forms of these.  A comparison with zero takes #0.0, and the
 * comparisons written the other way round (fcmle, fcmlt, facle and faclt of
 * two registers) are the aliases of fcmge, fcmgt, facge and facgt.  The
 * compare instructions written with the second source first (cmlt, cmlo, cmle
 * and cmls of two registers) are the aliases of cmgt, cmhi, cmge and cmhs,
 * mov of a vector is orr of the source twice, and sxtl and uxtl are sshll and
 * ushll by 0.
 */
static const struct a64_vec_form a64_vec_forms[] = {
	/* integer three same */
	{ "shadd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E200400U },
	{ "uhadd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E200400U },
	{ "sqadd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x0E200C00U },
	{ "uqadd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x2E200C00U },
	{ "srhadd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E201400U },
	{ "urhadd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E201400U },
	{ "shsub", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E202400U },
	{ "uhsub", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E202400U },
	{ "sqsub", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x0E202C00U },
	{ "uqsub", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x2E202C00U },
	{ "cmgt", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E203400U },
	{ "cmhi", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E203400U },
	{ "cmge", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E203C00U },
	{ "cmhs", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E203C00U },
	{ "cmtst", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E208C00U },
	{ "cmeq", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E208C00U },
	{ "cmlt", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RM, A64VF_RN, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E203400U },
	{ "cmlo", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RM, A64VF_RN, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E203400U },
	{ "cmle", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RM, A64VF_RN, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E203C00U },
	{ "cmls", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RM, A64VF_RN, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E203C00U },
	{ "sshl", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E204400U },
	{ "ushl", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E204400U },
	{ "sqshl", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x0E204C00U },
	{ "uqshl", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x2E204C00U },
	{ "srshl", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E205400U },
	{ "urshl", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E205400U },
	{ "sqrshl", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x0E205C00U },
	{ "uqrshl", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x2E205C00U },
	{ "smax", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E206400U },
	{ "umax", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E206400U },
	{ "smin", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E206C00U },
	{ "umin", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E206C00U },
	{ "sabd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E207400U },
	{ "uabd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E207400U },
	{ "saba", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E207C00U },
	{ "uaba", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E207C00U },
	{ "add", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E208400U },
	{ "sub", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E208400U },
	{ "mla", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E209400U },
	{ "mls", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E209400U },
	{ "mul", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E209C00U },
	{ "pmul", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_B, A64VK_SIZE, 0, 0x2E209C00U },
	{ "smaxp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E20A400U },
	{ "umaxp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E20A400U },
	{ "sminp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E20AC00U },
	{ "uminp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E20AC00U },
	{ "sqdmulh", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_HS | A64VA_SH | A64VA_SS, A64VK_SIZE, 0, 0x0E20B400U },
	{ "sqrdmulh", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_HS | A64VA_SH | A64VA_SS, A64VK_SIZE, 0, 0x2E20B400U },
	{ "addp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A, A64VK_SIZE, 0, 0x0E20BC00U },
	/* logical */
	{ "and", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x0E201C00U },
	{ "bic", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x0E601C00U },
	{ "orr", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x0EA01C00U },
	{ "orn", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x0EE01C00U },
	{ "eor", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x2E201C00U },
	{ "bsl", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x2E601C00U },
	{ "bit", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x2EA01C00U },
	{ "bif", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x2EE01C00U },
	{ "mov", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN_RM, 0, 0 }, A64VA_B, A64VK_Q, 0, 0x0EA01C00U },
	/* integer two registers */
	{ "rev64", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E200800U },
	{ "rev16", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_B, A64VK_SIZE, 0, 0x0E201800U },
	{ "rev32", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_BH, A64VK_SIZE, 0, 0x2E200800U },
	{ "saddlp", { A64VS_TL, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E202800U },
	{ "uaddlp", { A64VS_TL, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E202800U },
	{ "suqadd", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x0E203800U },
	{ "usqadd", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x2E203800U },
	{ "cls", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E204800U },
	{ "clz", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E204800U },
	{ "cnt", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_B, A64VK_Q, 0, 0x0E205800U },
	{ "mvn", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_B, A64VK_Q, 0, 0x2E205800U },
	{ "not", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_B, A64VK_Q, 0, 0x2E205800U },
	{ "rbit", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_B, A64VK_Q, 0, 0x2E605800U },
	{ "sadalp", { A64VS_TL, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_I, A64VK_SIZE, 0, 0x0E206800U },
	{ "uadalp", { A64VS_TL, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_I, A64VK_SIZE, 0, 0x2E206800U },
	{ "sqabs", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x0E207800U },
	{ "sqneg", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_SIZE, 0, 0x2E207800U },
	{ "cmgt", { A64VS_T, A64VS_T, A64VS_ZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E208800U },
	{ "cmge", { A64VS_T, A64VS_T, A64VS_ZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E208800U },
	{ "cmeq", { A64VS_T, A64VS_T, A64VS_ZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E209800U },
	{ "cmle", { A64VS_T, A64VS_T, A64VS_ZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E209800U },
	{ "cmlt", { A64VS_T, A64VS_T, A64VS_ZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E20A800U },
	{ "abs", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x0E20B800U },
	{ "neg", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A | A64VA_SD, A64VK_SIZE, 0, 0x2E20B800U },
	{ "xtn", { A64VS_T, A64VS_TW, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E212800U },
	{ "sqxtun", { A64VS_T, A64VS_TW, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_N | A64VA_SB | A64VA_SH | A64VA_SS, A64VK_SIZE, 1, 0x2E212800U },
	{ "sqxtn", { A64VS_T, A64VS_TW, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_N | A64VA_SB | A64VA_SH | A64VA_SS, A64VK_SIZE, 1, 0x0E214800U },
	{ "uqxtn", { A64VS_T, A64VS_TW, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_N | A64VA_SB | A64VA_SH | A64VA_SS, A64VK_SIZE, 1, 0x2E214800U },
	{ "shll", { A64VS_TW, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHLL, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E213800U },
	/* across lanes and the scalar pair */
	{ "saddlv", { A64VS_TEW, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_L, A64VK_SIZE, 0, 0x0E303800U },
	{ "uaddlv", { A64VS_TEW, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_L, A64VK_SIZE, 0, 0x2E303800U },
	{ "smaxv", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_L, A64VK_SIZE, 0, 0x0E30A800U },
	{ "umaxv", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_L, A64VK_SIZE, 0, 0x2E30A800U },
	{ "sminv", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_L, A64VK_SIZE, 0, 0x0E31A800U },
	{ "uminv", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_L, A64VK_SIZE, 0, 0x2E31A800U },
	{ "addv", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_L, A64VK_SIZE, 0, 0x0E31B800U },
	{ "addp", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_2D, A64VK_NONE, 0, 0x5EF1B800U },
	/* three different */
	{ "saddl", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E200000U },
	{ "uaddl", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E200000U },
	{ "saddw", { A64VS_TW, A64VS_TW, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E201000U },
	{ "uaddw", { A64VS_TW, A64VS_TW, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E201000U },
	{ "ssubl", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E202000U },
	{ "usubl", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E202000U },
	{ "ssubw", { A64VS_TW, A64VS_TW, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E203000U },
	{ "usubw", { A64VS_TW, A64VS_TW, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E203000U },
	{ "addhn", { A64VS_T, A64VS_TW, A64VS_TW, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E204000U },
	{ "raddhn", { A64VS_T, A64VS_TW, A64VS_TW, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E204000U },
	{ "sabal", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E205000U },
	{ "uabal", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E205000U },
	{ "subhn", { A64VS_T, A64VS_TW, A64VS_TW, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E206000U },
	{ "rsubhn", { A64VS_T, A64VS_TW, A64VS_TW, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E206000U },
	{ "sabdl", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E207000U },
	{ "uabdl", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E207000U },
	{ "smlal", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E208000U },
	{ "umlal", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E208000U },
	{ "sqdmlal", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_NHS | A64VA_SH | A64VA_SS, A64VK_SIZE, 1, 0x0E209000U },
	{ "smlsl", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E20A000U },
	{ "umlsl", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E20A000U },
	{ "sqdmlsl", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_NHS | A64VA_SH | A64VA_SS, A64VK_SIZE, 1, 0x0E20B000U },
	{ "smull", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x0E20C000U },
	{ "umull", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_N, A64VK_SIZE, 1, 0x2E20C000U },
	{ "sqdmull", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_NHS | A64VA_SH | A64VA_SS, A64VK_SIZE, 1, 0x0E20D000U },
	{ "pmull", { A64VS_TW, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_8B, A64VK_SIZE, 1, 0x0E20E000U },
	/* by element */
	{ "mla", { A64VS_T, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_HS, A64VK_SIZE, 0, 0x2F000000U },
	{ "mls", { A64VS_T, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_HS, A64VK_SIZE, 0, 0x2F004000U },
	{ "mul", { A64VS_T, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_HS, A64VK_SIZE, 0, 0x0F008000U },
	{ "smlal", { A64VS_TW, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_NHS, A64VK_SIZE, 1, 0x0F002000U },
	{ "umlal", { A64VS_TW, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_NHS, A64VK_SIZE, 1, 0x2F002000U },
	{ "sqdmlal", { A64VS_TW, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_NHS | A64VA_SH | A64VA_SS, A64VK_SIZE, 1, 0x0F003000U },
	{ "smlsl", { A64VS_TW, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_NHS, A64VK_SIZE, 1, 0x0F006000U },
	{ "umlsl", { A64VS_TW, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_NHS, A64VK_SIZE, 1, 0x2F006000U },
	{ "sqdmlsl", { A64VS_TW, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_NHS | A64VA_SH | A64VA_SS, A64VK_SIZE, 1, 0x0F007000U },
	{ "smull", { A64VS_TW, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_NHS, A64VK_SIZE, 1, 0x0F00A000U },
	{ "umull", { A64VS_TW, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_NHS, A64VK_SIZE, 1, 0x2F00A000U },
	{ "sqdmull", { A64VS_TW, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_NHS | A64VA_SH | A64VA_SS, A64VK_SIZE, 1, 0x0F00B000U },
	{ "sqdmulh", { A64VS_T, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_HS | A64VA_SH | A64VA_SS, A64VK_SIZE, 0, 0x0F00C000U },
	{ "sqrdmulh", { A64VS_T, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_HS | A64VA_SH | A64VA_SS, A64VK_SIZE, 0, 0x0F00D000U },
	{ "fmla", { A64VS_T, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0F801000U },
	{ "fmls", { A64VS_T, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0F805000U },
	{ "fmul", { A64VS_T, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0F809000U },
	{ "fmulx", { A64VS_T, A64VS_T, A64VS_E, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM_LANE, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2F809000U },
	/* shifts by an immediate */
	{ "sshr", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x0F000400U },
	{ "ushr", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x2F000400U },
	{ "ssra", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x0F001400U },
	{ "usra", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x2F001400U },
	{ "srshr", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x0F002400U },
	{ "urshr", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x2F002400U },
	{ "srsra", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x0F003400U },
	{ "ursra", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x2F003400U },
	{ "sri", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x2F004400U },
	{ "shl", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHL, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x0F005400U },
	{ "sli", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHL, 0 }, A64VA_A | A64VA_SD, A64VK_Q, 0, 0x2F005400U },
	{ "sqshlu", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHL, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_Q, 0, 0x2F006400U },
	{ "sqshl", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHL, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_Q, 0, 0x0F007400U },
	{ "uqshl", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHL, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_Q, 0, 0x2F007400U },
	{ "shrn", { A64VS_T, A64VS_TW, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_N, A64VK_Q, 1, 0x0F008400U },
	{ "rshrn", { A64VS_T, A64VS_TW, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_N, A64VK_Q, 1, 0x0F008C00U },
	{ "sqshrun", { A64VS_T, A64VS_TW, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_N | A64VA_SB | A64VA_SH | A64VA_SS, A64VK_Q, 1, 0x2F008400U },
	{ "sqrshrun", { A64VS_T, A64VS_TW, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_N | A64VA_SB | A64VA_SH | A64VA_SS, A64VK_Q, 1, 0x2F008C00U },
	{ "sqshrn", { A64VS_T, A64VS_TW, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_N | A64VA_SB | A64VA_SH | A64VA_SS, A64VK_Q, 1, 0x0F009400U },
	{ "uqshrn", { A64VS_T, A64VS_TW, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_N | A64VA_SB | A64VA_SH | A64VA_SS, A64VK_Q, 1, 0x2F009400U },
	{ "sqrshrn", { A64VS_T, A64VS_TW, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_N | A64VA_SB | A64VA_SH | A64VA_SS, A64VK_Q, 1, 0x0F009C00U },
	{ "uqrshrn", { A64VS_T, A64VS_TW, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_N | A64VA_SB | A64VA_SH | A64VA_SS, A64VK_Q, 1, 0x2F009C00U },
	{ "sshll", { A64VS_TW, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHL, 0 }, A64VA_N, A64VK_Q, 1, 0x0F00A400U },
	{ "ushll", { A64VS_TW, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHL, 0 }, A64VA_N, A64VK_Q, 1, 0x2F00A400U },
	{ "sxtl", { A64VS_TW, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_N, A64VK_SIZE8, 1, 0x0F00A400U },
	{ "uxtl", { A64VS_TW, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_N, A64VK_SIZE8, 1, 0x2F00A400U },
	/* lanes, permutations, tables */
	{ "dup", { A64VS_T, A64VS_E, 0, 0 }, { A64VF_RD, A64VF_RN_LANE, 0, 0 }, A64VA_A | A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_Q, 0, 0x0E000400U },
	{ "mov", { A64VS_T, A64VS_E, 0, 0 }, { A64VF_RD, A64VF_RN_LANE, 0, 0 }, A64VA_SB | A64VA_SH | A64VA_SS | A64VA_SD, A64VK_Q, 0, 0x0E000400U },
	{ "dup", { A64VS_T, A64VS_G, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A, A64VK_GEN, 0, 0x0E000C00U },
	{ "smov", { A64VS_W, A64VS_E, 0, 0 }, { A64VF_RD, A64VF_RN_LANE, 0, 0 }, A64VA_8B | A64VA_4H, A64VK_NONE, 0, 0x0E002C00U },
	{ "smov", { A64VS_X, A64VS_E, 0, 0 }, { A64VF_RD, A64VF_RN_LANE, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S, A64VK_NONE, 0, 0x4E002C00U },
	{ "umov", { A64VS_W, A64VS_E, 0, 0 }, { A64VF_RD, A64VF_RN_LANE, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S, A64VK_NONE, 0, 0x0E003C00U },
	{ "umov", { A64VS_X, A64VS_E, 0, 0 }, { A64VF_RD, A64VF_RN_LANE, 0, 0 }, A64VA_2D, A64VK_NONE, 0, 0x4E003C00U },
	{ "mov", { A64VS_W, A64VS_E, 0, 0 }, { A64VF_RD, A64VF_RN_LANE, 0, 0 }, A64VA_2S, A64VK_NONE, 0, 0x0E003C00U },
	{ "mov", { A64VS_X, A64VS_E, 0, 0 }, { A64VF_RD, A64VF_RN_LANE, 0, 0 }, A64VA_2D, A64VK_NONE, 0, 0x4E003C00U },
	{ "ins", { A64VS_E, A64VS_G, 0, 0 }, { A64VF_RD_LANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x4E001C00U },
	{ "mov", { A64VS_E, A64VS_G, 0, 0 }, { A64VF_RD_LANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x4E001C00U },
	{ "ins", { A64VS_E, A64VS_E, 0, 0 }, { A64VF_RD_LANE, A64VF_RN_LANE4, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x6E000400U },
	{ "mov", { A64VS_E, A64VS_E, 0, 0 }, { A64VF_RD_LANE, A64VF_RN_LANE4, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x6E000400U },
	{ "fmov", { A64VS_X, A64VS_E, 0, 0 }, { A64VF_RD, A64VF_RN_TOP, 0, 0 }, A64VA_2D, A64VK_NONE, 0, 0x9EAE0000U },
	{ "fmov", { A64VS_E, A64VS_X, 0, 0 }, { A64VF_RD_TOP, A64VF_RN, 0, 0 }, A64VA_2D, A64VK_NONE, 0, 0x9EAF0000U },
	{ "uzp1", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A, A64VK_SIZE, 0, 0x0E001800U },
	{ "trn1", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A, A64VK_SIZE, 0, 0x0E002800U },
	{ "zip1", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A, A64VK_SIZE, 0, 0x0E003800U },
	{ "uzp2", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A, A64VK_SIZE, 0, 0x0E005800U },
	{ "trn2", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A, A64VK_SIZE, 0, 0x0E006800U },
	{ "zip2", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_A, A64VK_SIZE, 0, 0x0E007800U },
	{ "ext", { A64VS_T, A64VS_T, A64VS_T, A64VS_IMM }, { A64VF_RD, A64VF_RN, A64VF_RM, A64VF_EXT }, A64VA_B, A64VK_Q, 0, 0x2E000000U },
	{ "tbl", { A64VS_T, A64VS_LB, A64VS_T, 0 }, { A64VF_RD, A64VF_TBL, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x0E000000U },
	{ "tbx", { A64VS_T, A64VS_LB, A64VS_T, 0 }, { A64VF_RD, A64VF_TBL, A64VF_RM, 0 }, A64VA_B, A64VK_Q, 0, 0x0E001000U },
	/* modified immediates */
	{ "movi", { A64VS_T, A64VS_IMM, 0, 0 }, { A64VF_RD, A64VF_IMM8, 0, 0 }, A64VA_B, A64VK_Q, 0, 0x0F00E400U },
	{ "movi", { A64VS_T, A64VS_IMM, A64VS_LSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_LSL16, 0 }, A64VA_4H | A64VA_8H, A64VK_Q, 0, 0x0F008400U },
	{ "movi", { A64VS_T, A64VS_IMM, A64VS_LSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_LSL32, 0 }, A64VA_2S | A64VA_4S, A64VK_Q, 0, 0x0F000400U },
	{ "movi", { A64VS_T, A64VS_IMM, A64VS_MSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_MSL, 0 }, A64VA_2S | A64VA_4S, A64VK_Q, 0, 0x0F00C400U },
	{ "movi", { A64VS_T, A64VS_IMM, 0, 0 }, { A64VF_RD, A64VF_IMM64, 0, 0 }, A64VA_2D | A64VA_SD, A64VK_QBIT, 0, 0x2F00E400U },
	{ "mvni", { A64VS_T, A64VS_IMM, A64VS_LSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_LSL16, 0 }, A64VA_4H | A64VA_8H, A64VK_Q, 0, 0x2F008400U },
	{ "mvni", { A64VS_T, A64VS_IMM, A64VS_LSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_LSL32, 0 }, A64VA_2S | A64VA_4S, A64VK_Q, 0, 0x2F000400U },
	{ "mvni", { A64VS_T, A64VS_IMM, A64VS_MSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_MSL, 0 }, A64VA_2S | A64VA_4S, A64VK_Q, 0, 0x2F00C400U },
	{ "orr", { A64VS_T, A64VS_IMM, A64VS_LSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_LSL16, 0 }, A64VA_4H | A64VA_8H, A64VK_Q, 0, 0x0F009400U },
	{ "orr", { A64VS_T, A64VS_IMM, A64VS_LSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_LSL32, 0 }, A64VA_2S | A64VA_4S, A64VK_Q, 0, 0x0F001400U },
	{ "bic", { A64VS_T, A64VS_IMM, A64VS_LSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_LSL16, 0 }, A64VA_4H | A64VA_8H, A64VK_Q, 0, 0x2F009400U },
	{ "bic", { A64VS_T, A64VS_IMM, A64VS_LSL, 0 }, { A64VF_RD, A64VF_IMM8, A64VF_LSL32, 0 }, A64VA_2S | A64VA_4S, A64VK_Q, 0, 0x2F001400U },
	{ "fmov", { A64VS_T, A64VS_FIMM, 0, 0 }, { A64VF_RD, A64VF_FIMM8, 0, 0 }, A64VA_2S | A64VA_4S, A64VK_Q, 0, 0x0F00F400U },
	{ "fmov", { A64VS_T, A64VS_FIMM, 0, 0 }, { A64VF_RD, A64VF_FIMM8, 0, 0 }, A64VA_2D, A64VK_NONE, 0, 0x6F00F400U },
	/* loads and stores of structures (rows of the lists) */
	{ "ld1", { A64VS_L1, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0C407000U },
	{ "ld1", { A64VS_L2, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0C40A000U },
	{ "ld1", { A64VS_L3, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0C406000U },
	{ "ld1", { A64VS_L4, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0C402000U },
	{ "ld2", { A64VS_L2, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A, A64VK_LDST, 0, 0x0C408000U },
	{ "ld3", { A64VS_L3, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A, A64VK_LDST, 0, 0x0C404000U },
	{ "ld4", { A64VS_L4, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A, A64VK_LDST, 0, 0x0C400000U },
	{ "st1", { A64VS_L1, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0C007000U },
	{ "st1", { A64VS_L2, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0C00A000U },
	{ "st1", { A64VS_L3, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0C006000U },
	{ "st1", { A64VS_L4, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0C002000U },
	{ "st2", { A64VS_L2, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A, A64VK_LDST, 0, 0x0C008000U },
	{ "st3", { A64VS_L3, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A, A64VK_LDST, 0, 0x0C004000U },
	{ "st4", { A64VS_L4, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_A, A64VK_LDST, 0, 0x0C000000U },
	{ "ld1", { A64VS_E1, A64VS_MEM, 0, 0 }, { A64VF_RD_LDLANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x0D400000U },
	{ "ld2", { A64VS_E2, A64VS_MEM, 0, 0 }, { A64VF_RD_LDLANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x0D600000U },
	{ "ld3", { A64VS_E3, A64VS_MEM, 0, 0 }, { A64VF_RD_LDLANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x0D402000U },
	{ "ld4", { A64VS_E4, A64VS_MEM, 0, 0 }, { A64VF_RD_LDLANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x0D602000U },
	{ "st1", { A64VS_E1, A64VS_MEM, 0, 0 }, { A64VF_RD_LDLANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x0D000000U },
	{ "st2", { A64VS_E2, A64VS_MEM, 0, 0 }, { A64VF_RD_LDLANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x0D200000U },
	{ "st3", { A64VS_E3, A64VS_MEM, 0, 0 }, { A64VF_RD_LDLANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x0D002000U },
	{ "st4", { A64VS_E4, A64VS_MEM, 0, 0 }, { A64VF_RD_LDLANE, A64VF_RN, 0, 0 }, A64VA_8B | A64VA_4H | A64VA_2S | A64VA_2D, A64VK_NONE, 0, 0x0D202000U },
	{ "ld1r", { A64VS_L1, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0D40C000U },
	{ "ld2r", { A64VS_L2, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0D60C000U },
	{ "ld3r", { A64VS_L3, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0D40E000U },
	{ "ld4r", { A64VS_L4, A64VS_MEM, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_R, A64VK_LDST, 0, 0x0D60E000U },
	/* floating point three same */
	{ "fmaxnm", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x0E20C400U },
	{ "fmla", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x0E20CC00U },
	{ "fadd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x0E20D400U },
	{ "fmulx", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0E20DC00U },
	{ "fcmeq", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0E20E400U },
	{ "fmax", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x0E20F400U },
	{ "frecps", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0E20FC00U },
	{ "fminnm", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x0EA0C400U },
	{ "fmls", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x0EA0CC00U },
	{ "fsub", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x0EA0D400U },
	{ "fmin", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x0EA0F400U },
	{ "frsqrts", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0EA0FC00U },
	{ "fmaxnmp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x2E20C400U },
	{ "faddp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x2E20D400U },
	{ "fmul", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x2E20DC00U },
	{ "fcmge", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2E20E400U },
	{ "facge", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2E20EC00U },
	{ "fmaxp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x2E20F400U },
	{ "fdiv", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x2E20FC00U },
	{ "fminnmp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x2EA0C400U },
	{ "fabd", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA0D400U },
	{ "fcmgt", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA0E400U },
	{ "facgt", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA0EC00U },
	{ "fminp", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RN, A64VF_RM, 0 }, A64VA_F, A64VK_FP, 0, 0x2EA0F400U },
	{ "fcmle", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RM, A64VF_RN, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2E20E400U },
	{ "fcmlt", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RM, A64VF_RN, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA0E400U },
	{ "facle", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RM, A64VF_RN, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2E20EC00U },
	{ "faclt", { A64VS_T, A64VS_T, A64VS_T, 0 }, { A64VF_RD, A64VF_RM, A64VF_RN, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA0EC00U },
	/* floating point two registers */
	{ "fcmgt", { A64VS_T, A64VS_T, A64VS_FZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0EA0C800U },
	{ "fcmge", { A64VS_T, A64VS_T, A64VS_FZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA0C800U },
	{ "fcmeq", { A64VS_T, A64VS_T, A64VS_FZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0EA0D800U },
	{ "fcmle", { A64VS_T, A64VS_T, A64VS_FZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA0D800U },
	{ "fcmlt", { A64VS_T, A64VS_T, A64VS_FZERO, 0 }, { A64VF_RD, A64VF_RN, A64VF_NONE, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0EA0E800U },
	{ "fabs", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x0EA0F800U },
	{ "fneg", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x2EA0F800U },
	{ "fsqrt", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x2EA1F800U },
	{ "fcvtn", { A64VS_T, A64VS_TW, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_NHS, A64VK_FPW, 1, 0x0E216800U },
	{ "fcvtl", { A64VS_TW, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_NHS, A64VK_FPW, 1, 0x0E217800U },
	{ "fcvtxn", { A64VS_T, A64VS_TW, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_2S | A64VA_SS, A64VK_FPW, 1, 0x2E216800U },
	{ "frintn", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x0E218800U },
	{ "frintm", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x0E219800U },
	{ "frintp", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x0EA18800U },
	{ "frintz", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x0EA19800U },
	{ "frinta", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x2E218800U },
	{ "frintx", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x2E219800U },
	{ "frinti", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F, A64VK_FP, 0, 0x2EA19800U },
	{ "fcvtns", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0E21A800U },
	{ "fcvtnu", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2E21A800U },
	{ "fcvtms", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0E21B800U },
	{ "fcvtmu", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2E21B800U },
	{ "fcvtas", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0E21C800U },
	{ "fcvtau", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2E21C800U },
	{ "scvtf", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0E21D800U },
	{ "ucvtf", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2E21D800U },
	{ "fcvtps", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0EA1A800U },
	{ "fcvtpu", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA1A800U },
	{ "fcvtzs", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0EA1B800U },
	{ "fcvtzu", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA1B800U },
	{ "urecpe", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_2S | A64VA_4S, A64VK_FP, 0, 0x0EA1C800U },
	{ "ursqrte", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_2S | A64VA_4S, A64VK_FP, 0, 0x2EA1C800U },
	{ "frecpe", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0EA1D800U },
	{ "frsqrte", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x2EA1D800U },
	{ "frecpx", { A64VS_T, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_SS | A64VA_SD, A64VK_FP, 0, 0x0EA1F800U },
	{ "scvtf", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_Q, 0, 0x0F00E400U },
	{ "ucvtf", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_Q, 0, 0x2F00E400U },
	{ "fcvtzs", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_Q, 0, 0x0F00FC00U },
	{ "fcvtzu", { A64VS_T, A64VS_T, A64VS_IMM, 0 }, { A64VF_RD, A64VF_RN, A64VF_SHR, 0 }, A64VA_F | A64VA_SS | A64VA_SD, A64VK_Q, 0, 0x2F00FC00U },
	/* floating point across lanes and the scalar pair */
	{ "fmaxnmv", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_4S, A64VK_FP, 0, 0x2E30C800U },
	{ "fmaxv", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_4S, A64VK_FP, 0, 0x2E30F800U },
	{ "fminnmv", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_4S, A64VK_FP, 0, 0x2EB0C800U },
	{ "fminv", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_4S, A64VK_FP, 0, 0x2EB0F800U },
	{ "fmaxnmp", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_2S | A64VA_2D, A64VK_FPONLY, 0, 0x7E30C800U },
	{ "faddp", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_2S | A64VA_2D, A64VK_FPONLY, 0, 0x7E30D800U },
	{ "fmaxp", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_2S | A64VA_2D, A64VK_FPONLY, 0, 0x7E30F800U },
	{ "fminnmp", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_2S | A64VA_2D, A64VK_FPONLY, 0, 0x7EB0C800U },
	{ "fminp", { A64VS_TE, A64VS_T, 0, 0 }, { A64VF_RD, A64VF_RN, 0, 0 }, A64VA_2S | A64VA_2D, A64VK_FPONLY, 0, 0x7EB0F800U },
	{ NULL, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, 0, 0, 0, 0 }
};

static int a64_vec_is_second(const struct a64_vec_form *form, const char *mnemonic);
static int a64_vec_match(const struct a64_vec_form *form, unsigned t, const struct a64_asm_inst *inst, uint32_t *word);
static unsigned a64_vec_element(unsigned t);
static int a64_vec_shape_matches(const struct a64_asm_operand *operand, unsigned shape, unsigned t);
static int a64_vec_is_vector(const struct a64_asm_operand *operand, unsigned t);
static int a64_vec_is_scalar(const struct a64_asm_operand *operand, unsigned size);
static int a64_vec_put_field(uint32_t *word, unsigned field, const struct a64_asm_operand *operand, unsigned t);
static uint32_t a64_vec_size_bits(unsigned size_kind, unsigned t);
static int a64_vec_register_name(const char *text, size_t length, unsigned *number, unsigned *t);
static int a64_vec_put_lane(uint32_t *word, const struct a64_asm_operand *operand, unsigned n);
static int a64_vec_parse_lane(struct as_ctx *ctx, struct as_lexer *lex, unsigned *lane);
static int a64_vec_is_general(const struct a64_asm_operand *operand, unsigned size);
static int a64_vec_put_element(uint32_t *word, const struct a64_asm_operand *operand, unsigned n);
static int a64_vec_parse_list(struct as_ctx *ctx, struct as_lexer *lex, struct a64_asm_operand *operand);
static int a64_vec_parse_listed(struct as_ctx *ctx, struct as_lexer *lex, unsigned *number, unsigned *t, int *upper_arr);
static void a64_vec_put_imm8(uint32_t *word, unsigned imm8);
static int a64_vec_parse_msl(struct as_ctx *ctx, struct as_lexer *lex, struct a64_asm_operand *operand);
static void a64_vec_put_load_lane(uint32_t *word, const struct a64_asm_operand *operand, unsigned n);
static int a64_vec_put_address(uint32_t *word, const struct a64_asm_operand *list, const struct a64_asm_operand *memory, unsigned n);

/*
 * Encodes a vector instruction: 0 with its word, 1 when no vector
 * instruction has this mnemonic, or -1 with message set when none of its
 * forms takes the operands.
 */
int
a64_vec_encode(
	const struct a64_asm_inst *inst,
	uint32_t *word,
	const char **message)
{
	const struct a64_vec_form *form;
	unsigned t;
	int different;
	int matches;
	int second;
	int named;

	/* The forms of the mnemonic, each arrangement from the smallest. */
	named = 0;
	for (form = a64_vec_forms;
	     form->mnemonic != NULL;
	     form++) {
		different = strcmp(form->mnemonic, inst->mnemonic);
		if (different != 0)
			continue;
		named = 1;
		for (t = 0;
		     t < A64_VEC_ARRANGEMENTS;
		     t++) {
			if ((form->arrangements & (1U << t)) == 0)
				continue;
			matches = a64_vec_match(form, t, inst, word);
			if (matches)
				return 0;
		}
	}

	/* The second halves: the name with a 2, whose narrow side takes 128 bits. */
	for (form = a64_vec_forms;
	     form->mnemonic != NULL;
	     form++) {
		second = a64_vec_is_second(form, inst->mnemonic);
		if (!second)
			continue;
		named = 1;
		for (t = 0;
		     t < A64_VEC_SCALAR;
		     t++) {
			if ((form->arrangements & (1U << t)) == 0)
				continue;
			matches = a64_vec_match(form, t | 1U, inst, word);
			if (matches)
				return 0;
		}
	}

	/* No vector instruction has the name. */
	if (!named)
		return 1;

	/* The name is known, but not with these operands. */
	*message = "operand combination not supported";
	return -1;
}

/*
 * Parses a vector operand: 1 when it read one, 0 when the text is not one
 * (and nothing is consumed), or -1 after a diagnostic.
 */
int
a64_vec_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct a64_asm_operand *operand)
{
	struct as_token token;
	const char *after;
	const char *end;
	unsigned number;
	unsigned t;
	int different;
	int upper;
	int found;
	int status;

	/* A vector register is a name, and a list of them begins with a '{'. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_PUNCT && token.punct == '{') {
		status = a64_vec_parse_list(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 1;
	}
	if (token.kind != AS_TOK_NAME)
		return 0;

	/* "msl" and its amount, in lower case or all upper case. */
	different = 1;
	if (token.length == 3) {
		different = strncmp(token.text, "msl", 3);
		if (different != 0) {
			upper = strncmp(token.text, "MSL", 3);
			if (upper == 0 && a64_amount_follows(lex, &token))
				different = 0;
		}
	}
	if (different == 0)
		return a64_vec_parse_msl(ctx, lex, operand);

	/* The name of a register and its arrangement; anything else is not ours. */
	found = a64_vec_register_name(token.text, token.length, &number, &t);
	if (!found)
		return 0;

	/* An element letter names a lane only with its index; without one the name stays free as a symbol. */
	if (t >= A64_VEC_SCALAR) {
		after = token.text + token.length;
		end = lex->text + lex->length;
		while (after < end && (*after == ' ' || *after == '\t'))
			after++;
		if (after == end || *after != '[')
			return 0;
	}

	/* The register, with its arrangement. */
	as_lex_next(lex, &token);
	operand->reg = (cg_reg)(A64_V0 + number);
	if (t < A64_VEC_SCALAR) {
		operand->kind = A64_OPD_VECTOR;
		operand->value = t;
		return 1;
	}

	/* The index of a lane follows. */
	status = a64_vec_parse_lane(ctx, lex, &operand->lane);
	if (status != 0)
		return -1;
	operand->kind = A64_OPD_LANE;
	operand->value = t - A64_VEC_SCALAR;

	/* Succeeded: the lane of the register. */
	return 1;
}

/*
 * Tells whether a mnemonic is the name of a form with a 2 appended.
 */
static int
a64_vec_is_second(
	const struct a64_vec_form *form,
	const char *mnemonic)
{
	size_t length;
	int different;

	/* Only a form with upper halves answers to the second name. */
	if (!form->has_second)
		return 0;

	/* The mnemonic is the name of the form followed by a 2 and nothing else. */
	length = strlen(form->mnemonic);
	different = strncmp(mnemonic, form->mnemonic, length);
	if (different != 0)
		return 0;
	if (mnemonic[length] != '2' || mnemonic[length + 1] != '\0')
		return 0;

	/* The mnemonic names the second half of the form. */
	return 1;
}

/*
 * Tries one form with the arrangement t: 1 with the word when every operand fits, or 0.
 */
static int
a64_vec_match(
	const struct a64_vec_form *form,
	unsigned t,
	const struct a64_asm_inst *inst,
	uint32_t *word)
{
	unsigned count;
	unsigned index;
	uint32_t bits;
	int matches;
	int status;

	/* The instruction has as many operands as the form has shapes. */
	for (count = 0;
	     count < 4;
	     count++) {
		if (form->shapes[count] == A64VS_NONE)
			break;
	}
	if (inst->operand_count != count) {
		/* Only a trailing "lsl #n" may be left out, which is a shift of 0. */
		if (inst->operand_count + 1 != count || form->shapes[count - 1] != A64VS_LSL)
			return 0;
	}

	/* Every operand is of its shape and goes into its field. */
	bits = form->base;
	for (index = 0;
	     index < inst->operand_count;
	     index++) {
		matches = a64_vec_shape_matches(&inst->op[index], form->shapes[index], t);
		if (!matches)
			return 0;
		status = a64_vec_put_field(&bits, form->fields[index], &inst->op[index], t);
		if (status != 0)
			return 0;
	}

	/* Adds what the arrangement sets. */
	bits |= a64_vec_size_bits(form->size_kind, t);

	/* The address of a load or store depends on the size of the transfer, which the whole word gives. */
	if (form->shapes[count - 1] == A64VS_MEM) {
		status = a64_vec_put_address(&bits, &inst->op[0], &inst->op[count - 1], a64_vec_element(t));
		if (status != 0)
			return 0;
	}

	/* Succeeded: the word of the form with these operands. */
	*word = bits;
	return 1;
}

/*
 * Returns the base-2 logarithm of the element size in bytes of an arrangement.
 */
static unsigned
a64_vec_element(
	unsigned t)
{
	/* The vector arrangements come in pairs of one element size. */
	if (t < A64_VEC_SCALAR)
		return t >> 1;

	/* The scalar forms come one for each element size. */
	return t - A64_VEC_SCALAR;
}

/*
 * Tells whether an operand has the shape a form wants in the arrangement t.
 */
static int
a64_vec_shape_matches(
	const struct a64_asm_operand *operand,
	unsigned shape,
	unsigned t)
{
	unsigned n;
	int constant;

	/* The element of the arrangement. */
	n = a64_vec_element(t);

	/* Chooses the rule of the shape. */
	switch (shape) {
	case A64VS_T:
		if (t >= A64_VEC_SCALAR)
			return a64_vec_is_scalar(operand, 1U << n);
		return a64_vec_is_vector(operand, t);

	case A64VS_TW:
		if (t >= A64_VEC_SCALAR)
			return a64_vec_is_scalar(operand, 2U << n);
		return a64_vec_is_vector(operand, (n + 1) * 2 + 1);

	case A64VS_TL:
		return a64_vec_is_vector(operand, t + 2);

	case A64VS_TE:
		return a64_vec_is_scalar(operand, 1U << n);

	case A64VS_TEW:
		return a64_vec_is_scalar(operand, 2U << n);

	case A64VS_E:
		if (operand->kind != A64_OPD_LANE || operand->value != n)
			return 0;
		return 1;

	case A64VS_G:
		if (n == 3)
			return a64_vec_is_general(operand, 8);
		return a64_vec_is_general(operand, 4);

	case A64VS_W:
		return a64_vec_is_general(operand, 4);

	case A64VS_X:
		return a64_vec_is_general(operand, 8);

	case A64VS_LB:
		if (operand->kind != A64_OPD_LIST || operand->value != 1)
			return 0;
		return 1;

	case A64VS_L1:
	case A64VS_L2:
	case A64VS_L3:
	case A64VS_L4:
		if (operand->kind != A64_OPD_LIST || operand->value != t)
			return 0;
		if (operand->count != shape - A64VS_L1 + 1)
			return 0;
		return 1;

	case A64VS_E1:
	case A64VS_E2:
	case A64VS_E3:
	case A64VS_E4:
		if (operand->kind != A64_OPD_LIST_LANE || operand->value != n)
			return 0;
		if (operand->count != shape - A64VS_E1 + 1)
			return 0;
		return 1;

	case A64VS_MEM:
		if (operand->kind != A64_OPD_MEM)
			return 0;
		if (operand->mem_mode != A64_MEM_OFFSET && operand->mem_mode != A64_MEM_POST_INDEX &&
		    operand->mem_mode != A64_MEM_POST_REGISTER)
			return 0;
		/* A written offset is refused even when it is 0. */
		if (operand->offset_written)
			return 0;
		return 1;

	case A64VS_LSL:
		if (operand->kind != A64_OPD_SHIFT || operand->shift_type != 0)
			return 0;
		return 1;

	case A64VS_MSL:
		if (operand->kind != A64_OPD_MSL)
			return 0;
		return 1;

	case A64VS_FZERO:
		/* +0.0 has all its bits clear; an integer 0 is taken as below. */
		if (operand->kind == A64_OPD_FIMM && operand->expr.value != 0)
			return 0;
		/* FALLTHROUGH */

	case A64VS_FIMM:
		if (operand->kind == A64_OPD_FIMM)
			return 1;
		/* An integer constant, as for the IMM shape. */
		/* FALLTHROUGH */

	case A64VS_IMM:
	case A64VS_ZERO:
		if (operand->kind != A64_OPD_IMM || operand->expr.modifier != 0)
			return 0;
		constant = a64_is_constant(&operand->expr);
		if (!constant)
			return 0;
		if ((shape == A64VS_ZERO || shape == A64VS_FZERO) && operand->expr.value != 0)
			return 0;
		return 1;

	default:
		return 0;
	}
}

/*
 * Tells whether an operand is a vector register of the arrangement t.
 */
static int
a64_vec_is_vector(
	const struct a64_asm_operand *operand,
	unsigned t)
{
	/* The arrangement is part of the operand. */
	if (operand->kind != A64_OPD_VECTOR)
		return 0;
	if (operand->value != t)
		return 0;

	/* The operand is a vector of t. */
	return 1;
}

/*
 * Tells whether an operand is a scalar floating-point register of size bytes.
 */
static int
a64_vec_is_scalar(
	const struct a64_asm_operand *operand,
	unsigned size)
{
	/* The b, h, s, d and q names are registers of their own size. */
	if (operand->kind != A64_OPD_REG || !operand->is_fp)
		return 0;
	if (operand->size != size)
		return 0;

	/* The operand is a scalar register of that size. */
	return 1;
}

/*
 * Tells whether an operand is a general register of size bytes other than the stack pointer.
 */
static int
a64_vec_is_general(
	const struct a64_asm_operand *operand,
	unsigned size)
{
	/* The zero register is taken, the stack pointer is not. */
	if (operand->kind != A64_OPD_REG || operand->is_fp)
		return 0;
	if (operand->reg == A64_SP || operand->size != size)
		return 0;

	/* The operand is a general register of that size. */
	return 1;
}

/*
 * Writes an operand into its field: 0, or -1 when its value does not fit.
 */
static int
a64_vec_put_field(
	uint32_t *word,
	unsigned field,
	const struct a64_asm_operand *operand,
	unsigned t)
{
	unsigned n;
	unsigned width;
	unsigned limit;
	unsigned amount;
	unsigned imm8;
	unsigned index;
	unsigned byte;
	uint64_t value;
	int found;

	/* The element of the arrangement, which some values depend on. */
	n = a64_vec_element(t);

	/* Chooses the field. */
	switch (field) {
	case A64VF_RD:
		*word |= a64_hw_number(operand->reg);
		return 0;

	case A64VF_RN:
		*word |= a64_hw_number(operand->reg) << 5;
		return 0;

	case A64VF_RM:
		*word |= a64_hw_number(operand->reg) << 16;
		return 0;

	case A64VF_RN_RM:
		*word |= (a64_hw_number(operand->reg) << 5) | (a64_hw_number(operand->reg) << 16);
		return 0;

	case A64VF_SHLL:
		if (operand->expr.value != (int64_t)(8U << n))
			return -1;
		return 0;

	case A64VF_RM_LANE:
		return a64_vec_put_lane(word, operand, n);

	case A64VF_SHR:
		width = 8U << n;
		if (operand->expr.value < 1 || operand->expr.value > (int64_t)width)
			return -1;
		*word |= (2U * width - (unsigned)operand->expr.value) << 16;
		return 0;

	case A64VF_SHL:
		width = 8U << n;
		if (operand->expr.value < 0 || operand->expr.value >= (int64_t)width)
			return -1;
		*word |= (width + (unsigned)operand->expr.value) << 16;
		return 0;

	case A64VF_RN_LANE:
		*word |= a64_hw_number(operand->reg) << 5;
		return a64_vec_put_element(word, operand, n);

	case A64VF_RD_LANE:
		*word |= a64_hw_number(operand->reg);
		return a64_vec_put_element(word, operand, n);

	case A64VF_RN_LANE4:
		if (operand->lane >= (16U >> n))
			return -1;
		*word |= (a64_hw_number(operand->reg) << 5) | ((operand->lane << n) << 11);
		return 0;

	case A64VF_RN_TOP:
		if (operand->lane != 1)
			return -1;
		*word |= a64_hw_number(operand->reg) << 5;
		return 0;

	case A64VF_RD_TOP:
		if (operand->lane != 1)
			return -1;
		*word |= a64_hw_number(operand->reg);
		return 0;

	case A64VF_EXT:
		limit = 7;
		if ((t & 1U) != 0)
			limit = 15;
		if (operand->expr.value < 0 || operand->expr.value > (int64_t)limit)
			return -1;
		*word |= (unsigned)operand->expr.value << 11;
		return 0;

	case A64VF_TBL:
		*word |= ((operand->count - 1U) << 13) | (a64_hw_number(operand->reg) << 5);
		return 0;

	case A64VF_IMM8:
		if (operand->expr.value < 0 || operand->expr.value > 255)
			return -1;
		a64_vec_put_imm8(word, (unsigned)operand->expr.value);
		return 0;

	case A64VF_IMM64:
		value = (uint64_t)operand->expr.value;
		imm8 = 0;
		for (index = 0;
		     index < 8;
		     index++) {
			byte = (unsigned)(value >> (8 * index)) & 0xFFU;
			if (byte != 0 && byte != 0xFFU)
				return -1;
			imm8 |= (byte & 1U) << index;
		}
		a64_vec_put_imm8(word, imm8);
		return 0;

	case A64VF_LSL16:
	case A64VF_LSL32:
		limit = 8;
		if (field == A64VF_LSL32)
			limit = 24;
		amount = operand->shift_amount;
		if (amount > limit || (amount & 7U) != 0)
			return -1;
		*word |= (amount / 8U) << 13;
		return 0;

	case A64VF_MSL:
		amount = operand->shift_amount;
		if (amount != 8 && amount != 16)
			return -1;
		*word |= (amount / 16U) << 12;
		return 0;

	case A64VF_FIMM8:
		found = a64_float_immediate(operand, &imm8);
		if (!found)
			return -1;
		a64_vec_put_imm8(word, imm8);
		return 0;

	case A64VF_RD_LDLANE:
		if (operand->lane >= (16U >> n))
			return -1;
		*word |= a64_hw_number(operand->reg);
		a64_vec_put_load_lane(word, operand, n);
		return 0;

	default:
		return 0;
	}
}

/*
 * Writes the imm5 of a lane of an element of 1 << n bytes, the index above the bit that gives the size: 0, or -1
 * when the register has no such lane.
 *
 * Values referenced: [ARMARM] Advanced SIMD copy.
 */
static int
a64_vec_put_element(
	uint32_t *word,
	const struct a64_asm_operand *operand,
	unsigned n)
{
	/* A lane is one of the 16 >> n elements of the register. */
	if (operand->lane >= (16U >> n))
		return -1;

	/* Succeeded: imm5 holds the size and the index. */
	*word |= (((operand->lane << 1) | 1U) << n) << 16;
	return 0;
}

/*
 * Returns the bits the arrangement t adds to the word of a form.
 *
 * Values referenced: [ARMARM] the size and Q fields of Advanced SIMD; a
 * scalar form is the vector form with bits 30 and 28 set.
 */
static uint32_t
a64_vec_size_bits(
	unsigned size_kind,
	unsigned t)
{
	uint32_t bits;

	/* A form with a fixed arrangement adds nothing. */
	if (size_kind == A64VK_NONE)
		return 0;

	/* movi of 64 bits is one instruction for d0 and for v0.2d, which differ in Q alone. */
	if (size_kind == A64VK_QBIT) {
		if (t < A64_VEC_SCALAR && (t & 1U) != 0)
			return 0x40000000U;
		return 0;
	}

	/* The scalar pairs of floating-point elements have their class in the base. */
	if (size_kind == A64VK_FPONLY)
		return (uint32_t)(a64_vec_element(t) - 2) << 22;

	/* Q for a 128-bit vector, or the scalar class. */
	bits = 0;
	if (t >= A64_VEC_SCALAR)
		bits = 0x50000000U;
	else if ((t & 1U) != 0)
		bits = 0x40000000U;

	/* The element size, when the form has a size field. */
	if (size_kind == A64VK_SIZE)
		bits |= (uint32_t)a64_vec_element(t) << 22;

	/* The width of the element where sxtl and uxtl have their shift, and the size of a floating-point element. */
	if (size_kind == A64VK_SIZE8)
		bits |= (8U << a64_vec_element(t)) << 16;
	if (size_kind == A64VK_FP)
		bits |= (uint32_t)(a64_vec_element(t) - 2) << 22;
	if (size_kind == A64VK_FPW)
		bits |= (uint32_t)(a64_vec_element(t) - 1) << 22;
	if (size_kind == A64VK_GEN)
		bits |= (1U << a64_vec_element(t)) << 16;
	if (size_kind == A64VK_LDST)
		bits |= a64_vec_element(t) << 10;

	/* The bits of the arrangement. */
	return bits;
}

/*
 * Reads a name as a vector register: 1 with its number and the arrangement, A64_VEC_SCALAR and more for an element
 * letter, or 0.
 *
 * The name is "v" and a number from 0 to 31 without a leading zero, a dot,
 * and the arrangement or the element letter; a name of another shape stays free as a symbol.
 */
static int
a64_vec_register_name(
	const char *text,
	size_t length,
	unsigned *number,
	unsigned *t)
{
	static const char *const arrangements[A64_VEC_ARRANGEMENTS] = { "8b", "16b", "4h", "8h", "2s", "4s", "1d", "2d", "b", "h", "s", "d" };
	char suffix[4];
	unsigned value;
	unsigned index;
	size_t at;
	size_t rest;
	int different;

	/* A "v" and at least one digit of the number. */
	if (length < 4 || (text[0] != 'v' && text[0] != 'V'))
		return 0;
	if (text[1] < '0' || text[1] > '9')
		return 0;
	value = (unsigned)(text[1] - '0');
	at = 2;

	/* The second digit, which a number that starts with 0 does not have. */
	if (value != 0 && text[at] >= '0' && text[at] <= '9') {
		value = value * 10 + (unsigned)(text[at] - '0');
		at++;
	}
	if (value > 31)
		return 0;

	/* The dot and the one to three letters of the arrangement or the element, in small letters. */
	if (at >= length || text[at] != '.')
		return 0;
	at++;
	rest = length - at;
	if (rest < 1 || rest > 3)
		return 0;
	for (index = 0;
	     index < rest;
	     index++) {
		suffix[index] = text[at + index];
		if (suffix[index] >= 'A' && suffix[index] <= 'Z')
			suffix[index] = (char)(suffix[index] - 'A' + 'a');
	}
	suffix[rest] = '\0';

	/* The arrangement by its name. */
	for (index = 0;
	     index < A64_VEC_ARRANGEMENTS;
	     index++) {
		different = strcmp(suffix, arrangements[index]);
		if (different == 0) {
			*number = value;
			*t = index;
			return 1;
		}
	}

	/* Not a vector register name. */
	return 0;
}

/*
 * Writes a lane operand into the Rm, H, L and M fields of a form by an indexed element of 1 << n bytes: 0, or -1
 * when the index or the register does not fit them.
 *
 * Values referenced: [ARMARM] Advanced SIMD vector x indexed element: for a
 * halfword element the register is 0 to 15 and the index is H:L:M, for a
 * word element H:L, for a doubleword element H.
 */
static int
a64_vec_put_lane(
	uint32_t *word,
	const struct a64_asm_operand *operand,
	unsigned n)
{
	unsigned number;
	unsigned lane;

	/* A lane is one of the 16 >> n elements of the register. */
	lane = operand->lane;
	number = a64_hw_number(operand->reg);
	if (lane >= (16U >> n))
		return -1;

	/* The index, in as many of H (bit 11), L (bit 21) and M (bit 20) as the element leaves. */
	switch (n) {
	case 1:
		if (number > 15)
			return -1;
		*word |= ((lane >> 2) << 11) | (((lane >> 1) & 1U) << 21) | ((lane & 1U) << 20);
		break;

	case 2:
		*word |= ((lane >> 1) << 11) | ((lane & 1U) << 21);
		break;

	default:
		*word |= lane << 11;
		break;
	}
	*word |= number << 16;

	/* Succeeded: the register and its lane are written. */
	return 0;
}

/*
 * Parses the index of a lane, "[" a constant from 0 to 15 and "]": 0, or -1 after a diagnostic.
 */
static int
a64_vec_parse_lane(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	unsigned *lane)
{
	struct as_expr expr;
	int accepted;
	int constant;
	int status;

	/* The caller has seen the '['. */
	accepted = as_lex_accept(lex, '[');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected the index of a lane");
		return -1;
	}
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;
	constant = a64_is_constant(&expr);
	if (!constant || expr.modifier != 0 || expr.value < 0 || expr.value > 15) {
		zc_error(as_diag(ctx), as_location(ctx), "the index of a lane must be a constant from 0 to 15");
		return -1;
	}
	accepted = as_lex_accept(lex, ']');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ']' after the index of a lane");
		return -1;
	}

	/* Succeeded: the index is read. */
	*lane = (unsigned)expr.value;
	return 0;
}

/*
 * Parses a list of vector registers from its '{': 0, or -1 after a diagnostic.
 */
static int
a64_vec_parse_list(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct a64_asm_operand *operand)
{
	struct as_token token;
	unsigned first;
	unsigned number;
	unsigned count;
	unsigned lane;
	unsigned t;
	unsigned next_t;
	int upper_arr;
	int next_upper;
	int accepted;
	int status;

	/* The caller has seen the '{'. */
	as_lex_next(lex, &token);
	status = a64_vec_parse_listed(ctx, lex, &first, &t, &upper_arr);
	if (status != 0)
		return -1;
	count = 1;

	/* A range names its first and last register; otherwise the registers are listed with commas. */
	accepted = as_lex_accept(lex, '-');
	if (accepted) {
		status = a64_vec_parse_listed(ctx, lex, &number, &next_t, &next_upper);
		if (status != 0)
			return -1;
		if (next_t != t || next_upper != upper_arr) {
			zc_error(as_diag(ctx), as_location(ctx), "the registers of a list must have one arrangement");
			return -1;
		}
		count = ((number + 32U - first) & 31U) + 1U;
		if (count == 1) {
			zc_error(as_diag(ctx), as_location(ctx), "the two ends of a range of registers must differ");
			return -1;
		}
	} else {
		for (;;) {
			accepted = as_lex_accept(lex, ',');
			if (!accepted)
				break;
			status = a64_vec_parse_listed(ctx, lex, &number, &next_t, &next_upper);
			if (status != 0)
				return -1;
			if (next_t != t || next_upper != upper_arr) {
				zc_error(as_diag(ctx), as_location(ctx), "the registers of a list must have one arrangement");
				return -1;
			}
			if (number != ((first + count) & 31U)) {
				zc_error(as_diag(ctx), as_location(ctx), "the registers of a list must follow one another");
				return -1;
			}
			count++;
		}
	}

	/* No instruction takes more than 4 registers. */
	if (count > 4) {
		zc_error(as_diag(ctx), as_location(ctx), "a list holds 1 to 4 registers");
		return -1;
	}
	accepted = as_lex_accept(lex, '}');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected '}' after the list of registers");
		return -1;
	}

	/* The registers of the list. */
	operand->reg = (cg_reg)(A64_V0 + first);
	operand->count = count;
	if (t < A64_VEC_SCALAR) {
		operand->kind = A64_OPD_LIST;
		operand->value = t;
		return 0;
	}

	/* A list of element letters names one lane of each register, whose index follows. */
	status = a64_vec_parse_lane(ctx, lex, &lane);
	if (status != 0)
		return -1;
	operand->kind = A64_OPD_LIST_LANE;
	operand->value = t - A64_VEC_SCALAR;
	operand->lane = lane;

	/* Succeeded: the list and its lane are read. */
	return 0;
}

/*
 * Parses one register of a list, which has an arrangement or an element letter: 0, or -1 after a diagnostic.
 */
static int
a64_vec_parse_listed(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	unsigned *number,
	unsigned *t,
	int *upper_arr)
{
	struct as_token token;
	char last_char;
	int found;
	int status;

	/* The register is a name. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	found = 0;
	if (token.kind == AS_TOK_NAME)
		found = a64_vec_register_name(token.text, token.length, number, t);
	if (!found) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a vector register in the list");
		return -1;
	}

	/* Records whether the arrangement letter is uppercase so mixed-case lists are refused. */
	last_char = token.text[token.length - 1U];
	*upper_arr = 0;
	if (last_char >= 'A' && last_char <= 'Z')
		*upper_arr = 1;

	/* Succeeded: the register of the list. */
	return 0;
}

/*
 * Writes 8 bits of an immediate into the a:b:c and d:e:f:g:h fields.
 *
 * Values referenced: [ARMARM] Advanced SIMD modified immediate.
 */
static void
a64_vec_put_imm8(
	uint32_t *word,
	unsigned imm8)
{
	/* The high 3 bits and the low 5 are apart. */
	*word |= ((imm8 >> 5) << 16) | ((imm8 & 0x1FU) << 5);
}

/*
 * Parses "msl" and its amount: 1 when it read them, 0 when no amount follows the name (and nothing is consumed, so
 * the name stays free as a symbol), or -1 after a diagnostic.
 */
static int
a64_vec_parse_msl(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct a64_asm_operand *operand)
{
	struct as_token token;
	const char *after;
	const char *end;
	unsigned amount;
	int status;

	/* An amount begins with '#' or a digit. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	after = token.text + token.length;
	end = lex->text + lex->length;
	while (after < end && (*after == ' ' || *after == '\t'))
		after++;
	if (after == end || (*after != '#' && (*after < '0' || *after > '9')))
		return 0;

	/* The amount of the shift. */
	as_lex_next(lex, &token);
	status = a64_parse_shift_amount(ctx, lex, &amount);
	if (status != 0)
		return -1;
	operand->kind = A64_OPD_MSL;
	operand->shift_amount = amount;

	/* Succeeded: the shift is read. */
	return 1;
}

/*
 * Writes the lane of a load or store of one structure into Q, S, size and the low bit of the opcode, for an element of
 * 1 << n bytes.  The index is one the register has.
 *
 * Values referenced: [ARMARM] Advanced SIMD load/store single structure.
 */
static void
a64_vec_put_load_lane(
	uint32_t *word,
	const struct a64_asm_operand *operand,
	unsigned n)
{
	unsigned lane;

	/* The index takes Q (bit 30), S (bit 12) and size (bits 11:10), in fewer of them the larger the element is. */
	lane = operand->lane;
	switch (n) {
	case 0:
		*word |= ((lane >> 3) << 30) | (((lane >> 2) & 1U) << 12) | ((lane & 3U) << 10);
		break;

	case 1:
		*word |= 0x4000U | ((lane >> 2) << 30) | (((lane >> 1) & 1U) << 12) | ((lane & 1U) << 11);
		break;

	case 2:
		*word |= 0x8000U | ((lane >> 1) << 30) | ((lane & 1U) << 12);
		break;

	default:
		*word |= 0x8400U | (lane << 30);
		break;
	}
}

/*
 * Writes the addressing of a load or store of structures: [base], [base], #n where n is the number of bytes the
 * instruction transfers, or [base], xm.  Returns 0, or -1 when the address is none of them.
 *
 * Values referenced: [ARMARM] the post-index forms set bit 23 and put Rm in
 * bits 20:16, 31 meaning the number of bytes.
 */
static int
a64_vec_put_address(
	uint32_t *word,
	const struct a64_asm_operand *list,
	const struct a64_asm_operand *memory,
	unsigned n)
{
	unsigned bytes;
	int constant;

	/* A register post-index, which cannot be xzr since its number means the bytes. */
	if (memory->mem_mode == A64_MEM_POST_REGISTER) {
		if (memory->index == A64_XZR)
			return -1;
		*word |= 0x00800000U | (a64_hw_number(memory->index) << 16);
		return 0;
	}

	/* The offset and the post-index immediate are numbers. */
	constant = a64_is_constant(&memory->expr);
	if (!constant || memory->expr.modifier != 0)
		return -1;

	/* Without a post-index the offset is 0. */
	if (memory->mem_mode == A64_MEM_OFFSET) {
		if (memory->expr.value != 0)
			return -1;
		return 0;
	}

	/* Whole registers of 8 or 16 bytes for multiple structures, one element of each for a single one. */
	if ((*word & 0x0F000000U) == 0x0C000000U) {
		bytes = list->count * 8U;
		if ((*word & 0x40000000U) != 0)
			bytes = list->count * 16U;
	} else {
		bytes = list->count << n;
	}
	if (memory->expr.value != (int64_t)bytes)
		return -1;

	/* Succeeded: the post-index by the size of the transfer. */
	*word |= 0x00800000U | (31U << 16);
	return 0;
}
