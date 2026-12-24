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
 * or 2d, in either case.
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
	A64VS_ZERO		/* the immediate 0 */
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
	A64VF_SHLL		/* the shift of shll, which is the width of the element and is not written */
};

/*
 * Which bits of the word the arrangement sets.
 */
enum a64_vec_size {
	A64VK_NONE = 0,		/* none */
	A64VK_SIZE,		/* the element size in bits 23:22, Q in bit 30, and the scalar class */
	A64VK_Q			/* Q in bit 30, and the scalar class */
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
 * same, two-register miscellaneous, across lanes, scalar pairwise and three
 * different, and the scalar forms of them.  The compare instructions written with the
 * second source first (cmlt, cmlo, cmle and cmls of two registers) are the
 * aliases of cmgt, cmhi, cmge and cmhs, and mov of a vector is orr of the
 * source twice.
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
	unsigned number;
	unsigned t;
	int found;
	int status;

	ZC_UNUSED_PARAMETER(ctx);

	/* A vector register is a name. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME)
		return 0;

	/* The name of a register and its arrangement; anything else is not ours. */
	found = a64_vec_register_name(token.text, token.length, &number, &t);
	if (!found)
		return 0;

	/* Succeeded: the register with its arrangement. */
	as_lex_next(lex, &token);
	operand->kind = A64_OPD_VECTOR;
	operand->reg = (cg_reg)(A64_V0 + number);
	operand->value = t;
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
	if (inst->operand_count != count)
		return 0;

	/* Every operand is of its shape and goes into its field. */
	bits = form->base;
	for (index = 0;
	     index < count;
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

	case A64VS_IMM:
	case A64VS_ZERO:
		if (operand->kind != A64_OPD_IMM || operand->expr.modifier != 0)
			return 0;
		constant = a64_is_constant(&operand->expr);
		if (!constant)
			return 0;
		if (shape == A64VS_ZERO && operand->expr.value != 0)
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

	default:
		return 0;
	}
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

	/* Q for a 128-bit vector, or the scalar class. */
	bits = 0;
	if (t >= A64_VEC_SCALAR)
		bits = 0x50000000U;
	else if ((t & 1U) != 0)
		bits = 0x40000000U;

	/* The element size, when the form has a size field. */
	if (size_kind == A64VK_SIZE)
		bits |= (uint32_t)a64_vec_element(t) << 22;

	/* The bits of the arrangement. */
	return bits;
}

/*
 * Reads a name as a vector register with an arrangement: 1 with its number and the arrangement, or 0.
 *
 * The name is "v" and a number from 0 to 31 without a leading zero, a dot,
 * and the arrangement; a name of another shape stays free as a symbol.
 */
static int
a64_vec_register_name(
	const char *text,
	size_t length,
	unsigned *number,
	unsigned *t)
{
	static const char *const arrangements[A64_VEC_SCALAR] = { "8b", "16b", "4h", "8h", "2s", "4s", "1d", "2d" };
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

	/* The dot and the two or three letters of the arrangement, in small letters. */
	if (at >= length || text[at] != '.')
		return 0;
	at++;
	rest = length - at;
	if (rest < 2 || rest > 3)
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
	     index < A64_VEC_SCALAR;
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
