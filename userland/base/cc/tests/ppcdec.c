/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The independent PowerPC decoder of the round-trip tests, written from the
 * programming environments manuals without reading the encoder.
 *
 * The decoder follows the opcode map of the manuals: the primary opcode in
 * bits 0-5 selects a group, and within the group the extended opcode (whose
 * width and position depend on the instruction form) selects the
 * instruction.  The table is keyed by those numbers, where the encoder's
 * table is keyed by mnemonic, so that a slip copied between the two is
 * unlikely.  The bit numbers in this file are the manuals' numbers: bit 0 is
 * the most significant bit of the word and bit 31 the least.
 *
 * A word is decoded to canonical text (see ppcdec.h).  The extended mnemonics
 * written, each only when the word is exactly that form (a word that sets the
 * record bit gets a "." after the mnemonic, and only these forms get an
 * extended mnemonic):
 *
 *   nop         ori 0,0,0
 *   li, lis     addi, addis with rA = 0
 *   mr, not     or, nor with rS = rB
 *   slwi        rlwinm rA,rS,n,0,31-n               1 <= n <= 31
 *   srwi        rlwinm rA,rS,32-n,n,31              1 <= n <= 31
 *   clrlwi      rlwinm rA,rS,0,n,31                 1 <= n <= 31
 *   clrrwi      rlwinm rA,rS,0,0,31-n               1 <= n <= 31
 *   rotlwi      rlwinm rA,rS,n,0,31                 n >= 1
 *               (tried in this order; the first that fits is written)
 *   sldi        rldicr rA,rS,n,63-n                 1 <= n <= 63
 *   srdi        rldicl rA,rS,64-n,n                 1 <= n <= 63
 *   clrldi      rldicl rA,rS,0,n                    1 <= n <= 63
 *   clrrdi      rldicr rA,rS,0,63-n                 1 <= n <= 63
 *   cmpw, cmpwi, cmplw, cmplwi     L = 0
 *   cmpd, cmpdi, cmpld, cmpldi     L = 1 (64-bit mode only)
 *               the CR field is written first as "%crN, " when it is not 0
 *   blt bgt beq bun / bge ble bne bnu     bc with BO = 12 (bit set) or
 *               BO = 4 (bit clear), LK = 0 and AA = 0; the same for bclr
 *               (beqlr and so on), but not for bcctr, whose conditional
 *               forms are written as "bcctr BO, BI"; the CR field is
 *               written first when it is not 0
 *   blr, bctr, bctrl     bclr, bcctr with BO = 20 and BI = 0
 *   mflr mtlr mfctr mtctr mfxer mtxer    mfspr, mtspr with spr 8, 9, 1
 *   trap        tw 31,0,0
 *   crset, crclr    creqv, crxor with the same bit three times
 *   lwsync      sync with L = 1 (64-bit mode only)
 *
 * Every other word is written with its basic mnemonic and each field as a
 * number (the basic form of a conditional branch is "bc BO, BI, target").
 * A word that sets a bit the manuals reserve (a field written as 0 or / in
 * the instruction layout) is refused, and so is a word of the instructions
 * this decoder leaves out: the load and store multiple and string
 * instructions, the AltiVec instructions, and the supervisor-level
 * instructions.  The refusals the layout alone does not show:
 *
 *   - an update load or store whose base register is r0, and an update load
 *     whose base register is its target (the manual's invalid forms);
 *   - bcctr with a BO that decrements the count register (BO bit 2 clear);
 *   - mftb of a register other than TBL (268) and TBU (269);
 *   - sync with L other than 0 (and 1 in the 64-bit mode);
 *   - sc with anything but bit 30 set.
 *
 * The BO field of a conditional branch is read as the 64-bit manual's table
 * gives it: the "z" bits are ignored and the "at" hint bits are not checked, so
 * every five-bit value is a branch; only the exact values 12, 4 and 20 get a
 * name.  The two manuals write the hint bit differently (y and at); neither is
 * refused here.
 *
 * Sources: [PEM32] chapter 8 and Appendix A, Table A-2 (the instruction
 * layouts and extended opcodes), Appendix F (simplified mnemonics); [PEM64]
 * chapter 8 and Appendix A Table A-2 (the 64-bit instructions and the
 * layouts of the doubleword rotates and the DS form).
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "tests/ppcdec.h"

/* The extended-opcode field of an instruction form, which decides how a row of the table matches a word. */
enum ppcdec_form {
	PPCDEC_FORM_D,		/* the primary opcode alone identifies the instruction */
	PPCDEC_FORM_X,		/* extended opcode in bits 21-30 (X, XL and the X-like FP forms) */
	PPCDEC_FORM_XO,		/* extended opcode in bits 22-30 with OE in bit 21 (XO form) */
	PPCDEC_FORM_A,		/* extended opcode in bits 26-30 (A form) */
	PPCDEC_FORM_DS,		/* extended opcode in bits 30-31 (DS form) */
	PPCDEC_FORM_XS,		/* extended opcode in bits 21-29 (XS form, sradi) */
	PPCDEC_FORM_MD,		/* extended opcode in bits 27-29 (MD form) */
	PPCDEC_FORM_MDS		/* extended opcode in bits 27-30 (MDS form) */
};

/* How the operands of an instruction are taken from its fields. */
enum ppcdec_shape {
	PPCDEC_S_ADDI,		/* rD, rA, SIMM; li when rA is 0 */
	PPCDEC_S_ADDIS,		/* rD, rA, SIMM; lis when rA is 0 */
	PPCDEC_S_DSIMM,		/* rD, rA, SIMM */
	PPCDEC_S_ORI,		/* rA, rS, UIMM; nop for ori 0,0,0 */
	PPCDEC_S_DUIMM,		/* rA, rS, UIMM */
	PPCDEC_S_MEM,		/* rD, d(rA) */
	PPCDEC_S_FMEM,		/* frD, d(rA) */
	PPCDEC_S_DSMEM,		/* rD, ds(rA) (DS form, displacement a multiple of 4) */
	PPCDEC_S_CMPI,		/* [crfD,] rA, SIMM with the L bit choosing w or d */
	PPCDEC_S_CMPLI,		/* [crfD,] rA, UIMM */
	PPCDEC_S_TWI,		/* TO, rA, SIMM */
	PPCDEC_S_RRR_D,		/* rD, rA, rB (OE and Rc allowed by the row) */
	PPCDEC_S_RR_D,		/* rD, rA (rB reserved) */
	PPCDEC_S_RRR_S,		/* rA, rS, rB */
	PPCDEC_S_OR,		/* rA, rS, rB; mr when rS = rB */
	PPCDEC_S_NOR,		/* rA, rS, rB; not when rS = rB */
	PPCDEC_S_RR_S,		/* rA, rS (rB reserved) */
	PPCDEC_S_SRAWI,		/* rA, rS, SH */
	PPCDEC_S_SRADI,		/* rA, rS, sh (6 bits) */
	PPCDEC_S_IDX,		/* rD, rA, rB (indexed, no Rc) */
	PPCDEC_S_FIDX,		/* frD, rA, rB */
	PPCDEC_S_CACHE,		/* rA, rB (the first register field reserved) */
	PPCDEC_S_CMP,		/* [crfD,] rA, rB with the L bit choosing w or d */
	PPCDEC_S_CMPL,		/* [crfD,] rA, rB */
	PPCDEC_S_TW,		/* TO, rA, rB; trap for 31,0,0 */
	PPCDEC_S_TD,		/* TO, rA, rB */
	PPCDEC_S_MFCR,		/* rD */
	PPCDEC_S_MTCRF,		/* CRM, rS */
	PPCDEC_S_MCRXR,		/* crfD */
	PPCDEC_S_MFSPR,		/* rD, spr; mflr and so on */
	PPCDEC_S_MTSPR,		/* spr, rS; mtlr and so on */
	PPCDEC_S_MFTB,		/* rD, tbr */
	PPCDEC_S_SYNC,		/* sync, lwsync */
	PPCDEC_S_NONE,		/* no operands, every other field reserved */
	PPCDEC_S_RLWIMI,	/* rA, rS, SH, MB, ME */
	PPCDEC_S_RLWINM,	/* rA, rS, SH, MB, ME with the shift forms */
	PPCDEC_S_RLWNM,		/* rA, rS, rB, MB, ME */
	PPCDEC_S_RLDICL,	/* rA, rS, sh, mb with srdi and clrldi */
	PPCDEC_S_RLDICR,	/* rA, rS, sh, me with sldi and clrrdi */
	PPCDEC_S_RLDMB,		/* rA, rS, sh, mb */
	PPCDEC_S_RLDCMB,	/* rA, rS, rB, mb or me */
	PPCDEC_S_B,		/* target; b, bl, ba, bla */
	PPCDEC_S_BC,		/* BO, BI, target and the conditional mnemonics */
	PPCDEC_S_BCLR,		/* BO, BI and blr and the conditional mnemonics */
	PPCDEC_S_BCCTR,		/* BO, BI and bctr, bctrl */
	PPCDEC_S_SC,		/* no operands, the word is exactly 0x44000002 */
	PPCDEC_S_CRLOG,		/* crbD, crbA, crbB; crset and crclr */
	PPCDEC_S_MCRF,		/* crfD, crfS */
	PPCDEC_S_F_DAB,		/* frD, frA, frB */
	PPCDEC_S_F_DAC,		/* frD, frA, frC */
	PPCDEC_S_F_DACB,	/* frD, frA, frC, frB */
	PPCDEC_S_F_DB,		/* frD, frB */
	PPCDEC_S_F_CMP,		/* crfD, frA, frB */
	PPCDEC_S_F_D,		/* frD */
	PPCDEC_S_MTFSF,		/* FM, frB */
	PPCDEC_S_MTFSFI,	/* crfD, IMM */
	PPCDEC_S_MTFSB,		/* crbD */
	PPCDEC_S_MCRFS		/* crfD, crfS */
};

/* Row flags. */
#define PPCDEC_P64	0x01U	/* the instruction exists only in the 64-bit architecture */
#define PPCDEC_RC	0x02U	/* bit 31 is the record bit, written as a "." after the mnemonic */
#define PPCDEC_RC_ONE	0x04U	/* bit 31 is part of the encoding and must be 1 (stwcx., stdcx.) */
#define PPCDEC_OWN	0x08U	/* the shape reads bit 31 itself (the link bit of a branch) */
#define PPCDEC_UPDATE_LOAD	0x10U	/* a load with update: rA = 0 or rA = rD is an invalid form */
#define PPCDEC_UPDATE_STORE	0x20U	/* a store (or floating-point load) with update: rA = 0 is an invalid form */

/*
 * One instruction of the opcode map: the fields that identify it and how to
 * read its operands.
 */
struct ppcdec_row {
	unsigned char opcode;		/* bits 0-5 */
	unsigned char form;		/* enum ppcdec_form */
	unsigned short xo;		/* the extended opcode in the form's field (unused for FORM_D) */
	unsigned char shape;		/* enum ppcdec_shape */
	unsigned char flags;		/* PPCDEC_* */
	const char *name;
};

/*
 * The text being built: the output area and how much of it is used.
 */
struct ppcdec_text {
	char *buffer;			/* the caller's area */
	size_t size;			/* its size in bytes */
	size_t length;			/* the characters written */
	int overflow;			/* set when a character did not fit */
	unsigned operands;		/* the operands written so far */
};

/*
 * The instructions of the map.  The first row of a primary opcode that matches
 * the word is used, so the A-form rows of opcode 63 come before its X-form
 * rows (no X-form extended opcode of that table has an A-form value in its
 * low five bits).
 *
 * Values referenced: [PEM32] Appendix A Table A-2 (the primary and extended
 * opcodes of every instruction), [PEM64] Appendix A Table A-2 (the
 * 64-bit instructions, opcodes 2, 30, 58 and 62 and the extended opcodes
 * 9, 21, 27, 53, 58, 68, 73, 84, 149, 181, 214, 233, 341, 373, 413, 457, 489,
 * 539, 794, 814, 815, 846 and 986 of opcode 31).
 */
static const struct ppcdec_row ppcdec_rows[] = {
	/* Opcodes 2 and 3: trap doubleword immediate and trap word immediate. */
	{ 2, PPCDEC_FORM_D, 0, PPCDEC_S_TWI, PPCDEC_P64, "tdi" },
	{ 3, PPCDEC_FORM_D, 0, PPCDEC_S_TWI, 0, "twi" },

	/* Opcodes 7 to 15: the arithmetic and compare immediates. */
	{ 7, PPCDEC_FORM_D, 0, PPCDEC_S_DSIMM, 0, "mulli" },
	{ 8, PPCDEC_FORM_D, 0, PPCDEC_S_DSIMM, 0, "subfic" },
	{ 10, PPCDEC_FORM_D, 0, PPCDEC_S_CMPLI, 0, "cmpl" },
	{ 11, PPCDEC_FORM_D, 0, PPCDEC_S_CMPI, 0, "cmp" },
	{ 12, PPCDEC_FORM_D, 0, PPCDEC_S_DSIMM, 0, "addic" },
	{ 13, PPCDEC_FORM_D, 0, PPCDEC_S_DSIMM, 0, "addic." },
	{ 14, PPCDEC_FORM_D, 0, PPCDEC_S_ADDI, 0, "addi" },
	{ 15, PPCDEC_FORM_D, 0, PPCDEC_S_ADDIS, 0, "addis" },

	/* Opcodes 16 to 18: the branches and the system call. */
	{ 16, PPCDEC_FORM_D, 0, PPCDEC_S_BC, PPCDEC_OWN, "bc" },
	{ 17, PPCDEC_FORM_D, 0, PPCDEC_S_SC, PPCDEC_OWN, "sc" },
	{ 18, PPCDEC_FORM_D, 0, PPCDEC_S_B, PPCDEC_OWN, "b" },

	/* Opcode 19: the branches to a register, the condition register logical and isync. */
	{ 19, PPCDEC_FORM_X, 0, PPCDEC_S_MCRF, 0, "mcrf" },
	{ 19, PPCDEC_FORM_X, 16, PPCDEC_S_BCLR, PPCDEC_OWN, "bclr" },
	{ 19, PPCDEC_FORM_X, 33, PPCDEC_S_CRLOG, 0, "crnor" },
	{ 19, PPCDEC_FORM_X, 129, PPCDEC_S_CRLOG, 0, "crandc" },
	{ 19, PPCDEC_FORM_X, 150, PPCDEC_S_NONE, 0, "isync" },
	{ 19, PPCDEC_FORM_X, 193, PPCDEC_S_CRLOG, 0, "crxor" },
	{ 19, PPCDEC_FORM_X, 225, PPCDEC_S_CRLOG, 0, "crnand" },
	{ 19, PPCDEC_FORM_X, 257, PPCDEC_S_CRLOG, 0, "crand" },
	{ 19, PPCDEC_FORM_X, 289, PPCDEC_S_CRLOG, 0, "creqv" },
	{ 19, PPCDEC_FORM_X, 417, PPCDEC_S_CRLOG, 0, "crorc" },
	{ 19, PPCDEC_FORM_X, 449, PPCDEC_S_CRLOG, 0, "cror" },
	{ 19, PPCDEC_FORM_X, 528, PPCDEC_S_BCCTR, PPCDEC_OWN, "bcctr" },

	/* Opcodes 20 to 23: the word rotates. */
	{ 20, PPCDEC_FORM_D, 0, PPCDEC_S_RLWIMI, PPCDEC_RC, "rlwimi" },
	{ 21, PPCDEC_FORM_D, 0, PPCDEC_S_RLWINM, PPCDEC_RC, "rlwinm" },
	{ 23, PPCDEC_FORM_D, 0, PPCDEC_S_RLWNM, PPCDEC_RC, "rlwnm" },

	/* Opcodes 24 to 29: the logical immediates. */
	{ 24, PPCDEC_FORM_D, 0, PPCDEC_S_ORI, 0, "ori" },
	{ 25, PPCDEC_FORM_D, 0, PPCDEC_S_DUIMM, 0, "oris" },
	{ 26, PPCDEC_FORM_D, 0, PPCDEC_S_DUIMM, 0, "xori" },
	{ 27, PPCDEC_FORM_D, 0, PPCDEC_S_DUIMM, 0, "xoris" },
	{ 28, PPCDEC_FORM_D, 0, PPCDEC_S_DUIMM, 0, "andi." },
	{ 29, PPCDEC_FORM_D, 0, PPCDEC_S_DUIMM, 0, "andis." },

	/* Opcode 30: the doubleword rotates (64-bit architecture). */
	{ 30, PPCDEC_FORM_MD, 0, PPCDEC_S_RLDICL, PPCDEC_P64 | PPCDEC_RC, "rldicl" },
	{ 30, PPCDEC_FORM_MD, 1, PPCDEC_S_RLDICR, PPCDEC_P64 | PPCDEC_RC, "rldicr" },
	{ 30, PPCDEC_FORM_MD, 2, PPCDEC_S_RLDMB, PPCDEC_P64 | PPCDEC_RC, "rldic" },
	{ 30, PPCDEC_FORM_MD, 3, PPCDEC_S_RLDMB, PPCDEC_P64 | PPCDEC_RC, "rldimi" },
	{ 30, PPCDEC_FORM_MDS, 8, PPCDEC_S_RLDCMB, PPCDEC_P64 | PPCDEC_RC, "rldcl" },
	{ 30, PPCDEC_FORM_MDS, 9, PPCDEC_S_RLDCMB, PPCDEC_P64 | PPCDEC_RC, "rldcr" },

	/* Opcode 31, X form: compares, traps, loads and stores, logicals and shifts, moves. */
	{ 31, PPCDEC_FORM_X, 0, PPCDEC_S_CMP, 0, "cmp" },
	{ 31, PPCDEC_FORM_X, 4, PPCDEC_S_TW, 0, "tw" },
	{ 31, PPCDEC_FORM_X, 9, PPCDEC_S_RRR_D, PPCDEC_P64 | PPCDEC_RC, "mulhdu" },
	{ 31, PPCDEC_FORM_X, 11, PPCDEC_S_RRR_D, PPCDEC_RC, "mulhwu" },
	{ 31, PPCDEC_FORM_X, 19, PPCDEC_S_MFCR, 0, "mfcr" },
	{ 31, PPCDEC_FORM_X, 20, PPCDEC_S_IDX, 0, "lwarx" },
	{ 31, PPCDEC_FORM_X, 21, PPCDEC_S_IDX, PPCDEC_P64, "ldx" },
	{ 31, PPCDEC_FORM_X, 23, PPCDEC_S_IDX, 0, "lwzx" },
	{ 31, PPCDEC_FORM_X, 24, PPCDEC_S_RRR_S, PPCDEC_RC, "slw" },
	{ 31, PPCDEC_FORM_X, 26, PPCDEC_S_RR_S, PPCDEC_RC, "cntlzw" },
	{ 31, PPCDEC_FORM_X, 27, PPCDEC_S_RRR_S, PPCDEC_P64 | PPCDEC_RC, "sld" },
	{ 31, PPCDEC_FORM_X, 28, PPCDEC_S_RRR_S, PPCDEC_RC, "and" },
	{ 31, PPCDEC_FORM_X, 32, PPCDEC_S_CMPL, 0, "cmpl" },
	{ 31, PPCDEC_FORM_X, 53, PPCDEC_S_IDX, PPCDEC_P64 | PPCDEC_UPDATE_LOAD, "ldux" },
	{ 31, PPCDEC_FORM_X, 54, PPCDEC_S_CACHE, 0, "dcbst" },
	{ 31, PPCDEC_FORM_X, 55, PPCDEC_S_IDX, PPCDEC_UPDATE_LOAD, "lwzux" },
	{ 31, PPCDEC_FORM_X, 58, PPCDEC_S_RR_S, PPCDEC_P64 | PPCDEC_RC, "cntlzd" },
	{ 31, PPCDEC_FORM_X, 60, PPCDEC_S_RRR_S, PPCDEC_RC, "andc" },
	{ 31, PPCDEC_FORM_X, 68, PPCDEC_S_TD, PPCDEC_P64, "td" },
	{ 31, PPCDEC_FORM_X, 73, PPCDEC_S_RRR_D, PPCDEC_P64 | PPCDEC_RC, "mulhd" },
	{ 31, PPCDEC_FORM_X, 75, PPCDEC_S_RRR_D, PPCDEC_RC, "mulhw" },
	{ 31, PPCDEC_FORM_X, 84, PPCDEC_S_IDX, PPCDEC_P64, "ldarx" },
	{ 31, PPCDEC_FORM_X, 86, PPCDEC_S_CACHE, 0, "dcbf" },
	{ 31, PPCDEC_FORM_X, 87, PPCDEC_S_IDX, 0, "lbzx" },
	{ 31, PPCDEC_FORM_X, 119, PPCDEC_S_IDX, PPCDEC_UPDATE_LOAD, "lbzux" },
	{ 31, PPCDEC_FORM_X, 124, PPCDEC_S_NOR, PPCDEC_RC, "nor" },
	{ 31, PPCDEC_FORM_X, 144, PPCDEC_S_MTCRF, 0, "mtcrf" },
	{ 31, PPCDEC_FORM_X, 149, PPCDEC_S_IDX, PPCDEC_P64, "stdx" },
	{ 31, PPCDEC_FORM_X, 150, PPCDEC_S_IDX, PPCDEC_RC_ONE, "stwcx." },
	{ 31, PPCDEC_FORM_X, 151, PPCDEC_S_IDX, 0, "stwx" },
	{ 31, PPCDEC_FORM_X, 181, PPCDEC_S_IDX, PPCDEC_P64 | PPCDEC_UPDATE_STORE, "stdux" },
	{ 31, PPCDEC_FORM_X, 183, PPCDEC_S_IDX, PPCDEC_UPDATE_STORE, "stwux" },
	{ 31, PPCDEC_FORM_X, 214, PPCDEC_S_IDX, PPCDEC_P64 | PPCDEC_RC_ONE, "stdcx." },
	{ 31, PPCDEC_FORM_X, 215, PPCDEC_S_IDX, 0, "stbx" },
	{ 31, PPCDEC_FORM_X, 246, PPCDEC_S_CACHE, 0, "dcbtst" },
	{ 31, PPCDEC_FORM_X, 247, PPCDEC_S_IDX, PPCDEC_UPDATE_STORE, "stbux" },
	{ 31, PPCDEC_FORM_X, 278, PPCDEC_S_CACHE, 0, "dcbt" },
	{ 31, PPCDEC_FORM_X, 279, PPCDEC_S_IDX, 0, "lhzx" },
	{ 31, PPCDEC_FORM_X, 284, PPCDEC_S_RRR_S, PPCDEC_RC, "eqv" },
	{ 31, PPCDEC_FORM_X, 311, PPCDEC_S_IDX, PPCDEC_UPDATE_LOAD, "lhzux" },
	{ 31, PPCDEC_FORM_X, 316, PPCDEC_S_RRR_S, PPCDEC_RC, "xor" },
	{ 31, PPCDEC_FORM_X, 339, PPCDEC_S_MFSPR, 0, "mfspr" },
	{ 31, PPCDEC_FORM_X, 341, PPCDEC_S_IDX, PPCDEC_P64, "lwax" },
	{ 31, PPCDEC_FORM_X, 343, PPCDEC_S_IDX, 0, "lhax" },
	{ 31, PPCDEC_FORM_X, 371, PPCDEC_S_MFTB, 0, "mftb" },
	{ 31, PPCDEC_FORM_X, 373, PPCDEC_S_IDX, PPCDEC_P64 | PPCDEC_UPDATE_LOAD, "lwaux" },
	{ 31, PPCDEC_FORM_X, 375, PPCDEC_S_IDX, PPCDEC_UPDATE_LOAD, "lhaux" },
	{ 31, PPCDEC_FORM_X, 407, PPCDEC_S_IDX, 0, "sthx" },
	{ 31, PPCDEC_FORM_X, 412, PPCDEC_S_RRR_S, PPCDEC_RC, "orc" },
	{ 31, PPCDEC_FORM_X, 439, PPCDEC_S_IDX, PPCDEC_UPDATE_STORE, "sthux" },
	{ 31, PPCDEC_FORM_X, 444, PPCDEC_S_OR, PPCDEC_RC, "or" },
	{ 31, PPCDEC_FORM_X, 467, PPCDEC_S_MTSPR, 0, "mtspr" },
	{ 31, PPCDEC_FORM_X, 476, PPCDEC_S_RRR_S, PPCDEC_RC, "nand" },
	{ 31, PPCDEC_FORM_X, 512, PPCDEC_S_MCRXR, 0, "mcrxr" },
	{ 31, PPCDEC_FORM_X, 534, PPCDEC_S_IDX, 0, "lwbrx" },
	{ 31, PPCDEC_FORM_X, 535, PPCDEC_S_FIDX, 0, "lfsx" },
	{ 31, PPCDEC_FORM_X, 536, PPCDEC_S_RRR_S, PPCDEC_RC, "srw" },
	{ 31, PPCDEC_FORM_X, 539, PPCDEC_S_RRR_S, PPCDEC_P64 | PPCDEC_RC, "srd" },
	{ 31, PPCDEC_FORM_X, 567, PPCDEC_S_FIDX, PPCDEC_UPDATE_STORE, "lfsux" },
	{ 31, PPCDEC_FORM_X, 598, PPCDEC_S_SYNC, 0, "sync" },
	{ 31, PPCDEC_FORM_X, 599, PPCDEC_S_FIDX, 0, "lfdx" },
	{ 31, PPCDEC_FORM_X, 631, PPCDEC_S_FIDX, PPCDEC_UPDATE_STORE, "lfdux" },
	{ 31, PPCDEC_FORM_X, 662, PPCDEC_S_IDX, 0, "stwbrx" },
	{ 31, PPCDEC_FORM_X, 663, PPCDEC_S_FIDX, 0, "stfsx" },
	{ 31, PPCDEC_FORM_X, 695, PPCDEC_S_FIDX, PPCDEC_UPDATE_STORE, "stfsux" },
	{ 31, PPCDEC_FORM_X, 727, PPCDEC_S_FIDX, 0, "stfdx" },
	{ 31, PPCDEC_FORM_X, 759, PPCDEC_S_FIDX, PPCDEC_UPDATE_STORE, "stfdux" },
	{ 31, PPCDEC_FORM_X, 790, PPCDEC_S_IDX, 0, "lhbrx" },
	{ 31, PPCDEC_FORM_X, 792, PPCDEC_S_RRR_S, PPCDEC_RC, "sraw" },
	{ 31, PPCDEC_FORM_X, 794, PPCDEC_S_RRR_S, PPCDEC_P64 | PPCDEC_RC, "srad" },
	{ 31, PPCDEC_FORM_X, 824, PPCDEC_S_SRAWI, PPCDEC_RC, "srawi" },
	{ 31, PPCDEC_FORM_X, 854, PPCDEC_S_NONE, 0, "eieio" },
	{ 31, PPCDEC_FORM_X, 918, PPCDEC_S_IDX, 0, "sthbrx" },
	{ 31, PPCDEC_FORM_X, 922, PPCDEC_S_RR_S, PPCDEC_RC, "extsh" },
	{ 31, PPCDEC_FORM_X, 954, PPCDEC_S_RR_S, PPCDEC_RC, "extsb" },
	{ 31, PPCDEC_FORM_X, 982, PPCDEC_S_CACHE, 0, "icbi" },
	{ 31, PPCDEC_FORM_X, 983, PPCDEC_S_FIDX, 0, "stfiwx" },
	{ 31, PPCDEC_FORM_X, 986, PPCDEC_S_RR_S, PPCDEC_P64 | PPCDEC_RC, "extsw" },
	{ 31, PPCDEC_FORM_X, 1014, PPCDEC_S_CACHE, 0, "dcbz" },

	/* Opcode 31, XS form: the shift right algebraic doubleword immediate. */
	{ 31, PPCDEC_FORM_XS, 413, PPCDEC_S_SRADI, PPCDEC_P64 | PPCDEC_RC, "sradi" },

	/* Opcode 31, XO form: the arithmetic with an overflow-enable bit. */
	{ 31, PPCDEC_FORM_XO, 8, PPCDEC_S_RRR_D, PPCDEC_RC, "subfc" },
	{ 31, PPCDEC_FORM_XO, 10, PPCDEC_S_RRR_D, PPCDEC_RC, "addc" },
	{ 31, PPCDEC_FORM_XO, 40, PPCDEC_S_RRR_D, PPCDEC_RC, "subf" },
	{ 31, PPCDEC_FORM_XO, 104, PPCDEC_S_RR_D, PPCDEC_RC, "neg" },
	{ 31, PPCDEC_FORM_XO, 136, PPCDEC_S_RRR_D, PPCDEC_RC, "subfe" },
	{ 31, PPCDEC_FORM_XO, 138, PPCDEC_S_RRR_D, PPCDEC_RC, "adde" },
	{ 31, PPCDEC_FORM_XO, 200, PPCDEC_S_RR_D, PPCDEC_RC, "subfze" },
	{ 31, PPCDEC_FORM_XO, 202, PPCDEC_S_RR_D, PPCDEC_RC, "addze" },
	{ 31, PPCDEC_FORM_XO, 232, PPCDEC_S_RR_D, PPCDEC_RC, "subfme" },
	{ 31, PPCDEC_FORM_XO, 233, PPCDEC_S_RRR_D, PPCDEC_P64 | PPCDEC_RC, "mulld" },
	{ 31, PPCDEC_FORM_XO, 234, PPCDEC_S_RR_D, PPCDEC_RC, "addme" },
	{ 31, PPCDEC_FORM_XO, 235, PPCDEC_S_RRR_D, PPCDEC_RC, "mullw" },
	{ 31, PPCDEC_FORM_XO, 266, PPCDEC_S_RRR_D, PPCDEC_RC, "add" },
	{ 31, PPCDEC_FORM_XO, 457, PPCDEC_S_RRR_D, PPCDEC_P64 | PPCDEC_RC, "divdu" },
	{ 31, PPCDEC_FORM_XO, 459, PPCDEC_S_RRR_D, PPCDEC_RC, "divwu" },
	{ 31, PPCDEC_FORM_XO, 489, PPCDEC_S_RRR_D, PPCDEC_P64 | PPCDEC_RC, "divd" },
	{ 31, PPCDEC_FORM_XO, 491, PPCDEC_S_RRR_D, PPCDEC_RC, "divw" },

	/* Opcodes 32 to 45: the integer loads and stores. */
	{ 32, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, 0, "lwz" },
	{ 33, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, PPCDEC_UPDATE_LOAD, "lwzu" },
	{ 34, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, 0, "lbz" },
	{ 35, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, PPCDEC_UPDATE_LOAD, "lbzu" },
	{ 36, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, 0, "stw" },
	{ 37, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, PPCDEC_UPDATE_STORE, "stwu" },
	{ 38, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, 0, "stb" },
	{ 39, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, PPCDEC_UPDATE_STORE, "stbu" },
	{ 40, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, 0, "lhz" },
	{ 41, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, PPCDEC_UPDATE_LOAD, "lhzu" },
	{ 42, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, 0, "lha" },
	{ 43, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, PPCDEC_UPDATE_LOAD, "lhau" },
	{ 44, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, 0, "sth" },
	{ 45, PPCDEC_FORM_D, 0, PPCDEC_S_MEM, PPCDEC_UPDATE_STORE, "sthu" },

	/* Opcodes 48 to 55: the floating-point loads and stores. */
	{ 48, PPCDEC_FORM_D, 0, PPCDEC_S_FMEM, 0, "lfs" },
	{ 49, PPCDEC_FORM_D, 0, PPCDEC_S_FMEM, PPCDEC_UPDATE_STORE, "lfsu" },
	{ 50, PPCDEC_FORM_D, 0, PPCDEC_S_FMEM, 0, "lfd" },
	{ 51, PPCDEC_FORM_D, 0, PPCDEC_S_FMEM, PPCDEC_UPDATE_STORE, "lfdu" },
	{ 52, PPCDEC_FORM_D, 0, PPCDEC_S_FMEM, 0, "stfs" },
	{ 53, PPCDEC_FORM_D, 0, PPCDEC_S_FMEM, PPCDEC_UPDATE_STORE, "stfsu" },
	{ 54, PPCDEC_FORM_D, 0, PPCDEC_S_FMEM, 0, "stfd" },
	{ 55, PPCDEC_FORM_D, 0, PPCDEC_S_FMEM, PPCDEC_UPDATE_STORE, "stfdu" },

	/* Opcode 58 and 62: the DS-form doubleword loads and stores (64-bit architecture). */
	{ 58, PPCDEC_FORM_DS, 0, PPCDEC_S_DSMEM, PPCDEC_P64, "ld" },
	{ 58, PPCDEC_FORM_DS, 1, PPCDEC_S_DSMEM, PPCDEC_P64 | PPCDEC_UPDATE_LOAD, "ldu" },
	{ 58, PPCDEC_FORM_DS, 2, PPCDEC_S_DSMEM, PPCDEC_P64, "lwa" },
	{ 62, PPCDEC_FORM_DS, 0, PPCDEC_S_DSMEM, PPCDEC_P64, "std" },
	{ 62, PPCDEC_FORM_DS, 1, PPCDEC_S_DSMEM, PPCDEC_P64 | PPCDEC_UPDATE_STORE, "stdu" },

	/* Opcode 59: the single-precision arithmetic (A form). */
	{ 59, PPCDEC_FORM_A, 18, PPCDEC_S_F_DAB, PPCDEC_RC, "fdivs" },
	{ 59, PPCDEC_FORM_A, 20, PPCDEC_S_F_DAB, PPCDEC_RC, "fsubs" },
	{ 59, PPCDEC_FORM_A, 21, PPCDEC_S_F_DAB, PPCDEC_RC, "fadds" },
	{ 59, PPCDEC_FORM_A, 22, PPCDEC_S_F_DB, PPCDEC_RC, "fsqrts" },
	{ 59, PPCDEC_FORM_A, 24, PPCDEC_S_F_DB, PPCDEC_RC, "fres" },
	{ 59, PPCDEC_FORM_A, 25, PPCDEC_S_F_DAC, PPCDEC_RC, "fmuls" },
	{ 59, PPCDEC_FORM_A, 28, PPCDEC_S_F_DACB, PPCDEC_RC, "fmsubs" },
	{ 59, PPCDEC_FORM_A, 29, PPCDEC_S_F_DACB, PPCDEC_RC, "fmadds" },
	{ 59, PPCDEC_FORM_A, 30, PPCDEC_S_F_DACB, PPCDEC_RC, "fnmsubs" },
	{ 59, PPCDEC_FORM_A, 31, PPCDEC_S_F_DACB, PPCDEC_RC, "fnmadds" },

	/* Opcode 63, A form: the double-precision arithmetic. */
	{ 63, PPCDEC_FORM_A, 18, PPCDEC_S_F_DAB, PPCDEC_RC, "fdiv" },
	{ 63, PPCDEC_FORM_A, 20, PPCDEC_S_F_DAB, PPCDEC_RC, "fsub" },
	{ 63, PPCDEC_FORM_A, 21, PPCDEC_S_F_DAB, PPCDEC_RC, "fadd" },
	{ 63, PPCDEC_FORM_A, 22, PPCDEC_S_F_DB, PPCDEC_RC, "fsqrt" },
	{ 63, PPCDEC_FORM_A, 23, PPCDEC_S_F_DACB, PPCDEC_RC, "fsel" },
	{ 63, PPCDEC_FORM_A, 25, PPCDEC_S_F_DAC, PPCDEC_RC, "fmul" },
	{ 63, PPCDEC_FORM_A, 26, PPCDEC_S_F_DB, PPCDEC_RC, "frsqrte" },
	{ 63, PPCDEC_FORM_A, 28, PPCDEC_S_F_DACB, PPCDEC_RC, "fmsub" },
	{ 63, PPCDEC_FORM_A, 29, PPCDEC_S_F_DACB, PPCDEC_RC, "fmadd" },
	{ 63, PPCDEC_FORM_A, 30, PPCDEC_S_F_DACB, PPCDEC_RC, "fnmsub" },
	{ 63, PPCDEC_FORM_A, 31, PPCDEC_S_F_DACB, PPCDEC_RC, "fnmadd" },

	/* Opcode 63, X form: compares, conversions, moves and the status register. */
	{ 63, PPCDEC_FORM_X, 0, PPCDEC_S_F_CMP, 0, "fcmpu" },
	{ 63, PPCDEC_FORM_X, 12, PPCDEC_S_F_DB, PPCDEC_RC, "frsp" },
	{ 63, PPCDEC_FORM_X, 14, PPCDEC_S_F_DB, PPCDEC_RC, "fctiw" },
	{ 63, PPCDEC_FORM_X, 15, PPCDEC_S_F_DB, PPCDEC_RC, "fctiwz" },
	{ 63, PPCDEC_FORM_X, 32, PPCDEC_S_F_CMP, 0, "fcmpo" },
	{ 63, PPCDEC_FORM_X, 38, PPCDEC_S_MTFSB, PPCDEC_RC, "mtfsb1" },
	{ 63, PPCDEC_FORM_X, 40, PPCDEC_S_F_DB, PPCDEC_RC, "fneg" },
	{ 63, PPCDEC_FORM_X, 64, PPCDEC_S_MCRFS, 0, "mcrfs" },
	{ 63, PPCDEC_FORM_X, 70, PPCDEC_S_MTFSB, PPCDEC_RC, "mtfsb0" },
	{ 63, PPCDEC_FORM_X, 72, PPCDEC_S_F_DB, PPCDEC_RC, "fmr" },
	{ 63, PPCDEC_FORM_X, 134, PPCDEC_S_MTFSFI, PPCDEC_RC, "mtfsfi" },
	{ 63, PPCDEC_FORM_X, 136, PPCDEC_S_F_DB, PPCDEC_RC, "fnabs" },
	{ 63, PPCDEC_FORM_X, 264, PPCDEC_S_F_DB, PPCDEC_RC, "fabs" },
	{ 63, PPCDEC_FORM_X, 583, PPCDEC_S_F_D, PPCDEC_RC, "mffs" },
	{ 63, PPCDEC_FORM_X, 711, PPCDEC_S_MTFSF, PPCDEC_RC, "mtfsf" },
	{ 63, PPCDEC_FORM_X, 814, PPCDEC_S_F_DB, PPCDEC_P64 | PPCDEC_RC, "fctid" },
	{ 63, PPCDEC_FORM_X, 815, PPCDEC_S_F_DB, PPCDEC_P64 | PPCDEC_RC, "fctidz" },
	{ 63, PPCDEC_FORM_X, 846, PPCDEC_S_F_DB, PPCDEC_P64 | PPCDEC_RC, "fcfid" },

	/* The end of the table. */
	{ 0, PPCDEC_FORM_D, 0, PPCDEC_S_NONE, 0, NULL }
};

/*
 * The names of the conditional branches by the bit within a condition register
 * field (LT, GT, EQ, SO) for a branch taken when the bit is set (BO = 12) and
 * taken when it is clear (BO = 4).
 *
 * Values referenced: [PEM32] Appendix F, section F.5 (branch mnemonics for
 * the condition register bits: lt, gt, eq, so/un, and the negations ge, le,
 * ne, ns/nu).
 */
static const char *const ppcdec_branch_true[4] = {
	"blt", "bgt", "beq", "bun"
};
static const char *const ppcdec_branch_false[4] = {
	"bge", "ble", "bne", "bnu"
};

/* Forward declarations. */
static unsigned ppcdec_field(uint32_t word, unsigned first, unsigned last);
static int32_t ppcdec_signed16(uint32_t value);
static void ppcdec_put_char(struct ppcdec_text *text, char character);
static void ppcdec_put_string(struct ppcdec_text *text, const char *string);
static void ppcdec_put_unsigned(struct ppcdec_text *text, uint64_t value);
static void ppcdec_put_signed(struct ppcdec_text *text, int64_t value);
static void ppcdec_put_name(struct ppcdec_text *text, const char *name, const char *suffix, int record);
static void ppcdec_begin_operand(struct ppcdec_text *text);
static void ppcdec_operand_register(struct ppcdec_text *text, char kind, unsigned number);
static void ppcdec_operand_cr(struct ppcdec_text *text, unsigned number);
static void ppcdec_operand_number(struct ppcdec_text *text, uint64_t value);
static void ppcdec_operand_signed(struct ppcdec_text *text, int64_t value);
static void ppcdec_operand_memory(struct ppcdec_text *text, int64_t displacement, unsigned base);
static void ppcdec_operand_relative(struct ppcdec_text *text, int64_t offset);
static int ppcdec_row_matches(const struct ppcdec_row *row, uint32_t word);
static const struct ppcdec_row *ppcdec_find(uint32_t word);
static int ppcdec_update_valid(const struct ppcdec_row *row, uint32_t word);
static int ppcdec_operands(struct ppcdec_text *text, const struct ppcdec_row *row, uint32_t word, int mode64, int record);
static int ppcdec_shape_dform(struct ppcdec_text *text, const struct ppcdec_row *row, uint32_t word);
static int ppcdec_shape_compare(struct ppcdec_text *text, const struct ppcdec_row *row, uint32_t word, int mode64);
static int ppcdec_shape_integer(struct ppcdec_text *text, const struct ppcdec_row *row, uint32_t word, int record);
static int ppcdec_shape_logical(struct ppcdec_text *text, const struct ppcdec_row *row, uint32_t word, int record);
static int ppcdec_shape_special(struct ppcdec_text *text, const struct ppcdec_row *row, uint32_t word, int mode64);
static int ppcdec_shape_rotate(struct ppcdec_text *text, const struct ppcdec_row *row, uint32_t word, int record);
static int ppcdec_shape_branch(struct ppcdec_text *text, const struct ppcdec_row *row, uint32_t word);
static int ppcdec_shape_float(struct ppcdec_text *text, const struct ppcdec_row *row, uint32_t word, int record);
static unsigned ppcdec_mb_field(uint32_t word);
static unsigned ppcdec_sh_field(uint32_t word);

/*
 * Decodes one instruction word to its canonical text.
 *
 * Returns 0 and a terminated string, or -1 and an empty string for a word
 * outside the instruction set or one the mode does not have.
 */
int
ppcdec_decode(
	uint32_t word,
	int mode64,
	char *text,
	size_t text_size)
{
	struct ppcdec_text out;
	const struct ppcdec_row *row;
	unsigned record_bit;
	int record;
	int status;

	/* Starts an empty string so that a refusal leaves nothing behind. */
	if (text_size == 0)
		return -1;
	text[0] = '\0';
	out.buffer = text;
	out.size = text_size;
	out.length = 0;
	out.overflow = 0;
	out.operands = 0;

	/* Finds the row of the opcode map the word belongs to. */
	row = ppcdec_find(word);
	if (row == NULL)
		return -1;

	/* Refuses an instruction of the 64-bit architecture in the 32-bit mode. */
	if ((row->flags & PPCDEC_P64) != 0 && !mode64)
		return -1;

	/* Refuses the invalid forms of the instructions that update their base register. */
	status = ppcdec_update_valid(row, word);
	if (status != 0)
		return -1;

	/*
	 * Reads the record bit: it is a "." after the mnemonic, a part of the
	 * encoding, or reserved.  In the D and DS forms (and the branches) bit 31
	 * belongs to the immediate or the extended opcode instead.
	 */
	record_bit = ppcdec_field(word, 31, 31);
	record = 0;
	if ((row->flags & PPCDEC_RC) != 0) {
		record = (int)record_bit;
	} else if ((row->flags & PPCDEC_RC_ONE) != 0) {
		if (record_bit != 1)
			return -1;
	} else if ((row->flags & PPCDEC_OWN) == 0 &&
		   row->form != PPCDEC_FORM_D &&
		   row->form != PPCDEC_FORM_DS) {
		if (record_bit != 0)
			return -1;
	}

	/* Writes the mnemonic and the operands. */
	status = ppcdec_operands(&out, row, word, mode64, record);
	if (status != 0) {
		text[0] = '\0';
		return -1;
	}

	/* Refuses a text that did not fit, and terminates the string. */
	if (out.overflow || out.length >= out.size) {
		text[0] = '\0';
		return -1;
	}
	text[out.length] = '\0';

	/* Succeeded: the word decoded to the text. */
	return 0;
}

/*
 * Extracts the bits first through last of word, bit 0 being the most significant.
 */
static unsigned
ppcdec_field(
	uint32_t word,
	unsigned first,
	unsigned last)
{
	unsigned width;
	uint32_t mask;

	/* The mask of the field's width. */
	width = last - first + 1;
	mask = (uint32_t)(((uint32_t)1 << width) - 1);

	/* The field moved to the least significant end. */
	return (unsigned)((word >> (31 - last)) & mask);
}

/*
 * Sign-extends a 16-bit value.
 */
static int32_t
ppcdec_signed16(
	uint32_t value)
{
	int32_t signed_value;

	/* The 16 bits with bit 0 of the immediate field (the most significant) as the sign. */
	signed_value = (int32_t)(value & 0xFFFFU);
	if (signed_value >= 0x8000)
		signed_value -= 0x10000;

	/* The signed value. */
	return signed_value;
}

/*
 * Appends one character, or records that the text does not fit.
 */
static void
ppcdec_put_char(
	struct ppcdec_text *text,
	char character)
{
	/* Keeps one byte for the terminator. */
	if (text->length + 1 >= text->size) {
		text->overflow = 1;
		return;
	}
	text->buffer[text->length] = character;
	text->length++;
}

/*
 * Appends a string.
 */
static void
ppcdec_put_string(
	struct ppcdec_text *text,
	const char *string)
{
	size_t index;

	/* Appends each character. */
	for (index = 0;
	     string[index] != '\0';
	     index++)
		ppcdec_put_char(text, string[index]);
}

/*
 * Appends an unsigned number in decimal.
 */
static void
ppcdec_put_unsigned(
	struct ppcdec_text *text,
	uint64_t value)
{
	char digits[24];
	unsigned count;

	/* Collects the digits, least significant first. */
	count = 0;
	do {
		digits[count] = (char)('0' + (unsigned)(value % 10));
		count++;
		value /= 10;
	} while (value != 0);

	/* Writes them most significant first. */
	while (count > 0) {
		count--;
		ppcdec_put_char(text, digits[count]);
	}
}

/*
 * Appends a signed number in decimal, with "-" when negative.
 */
static void
ppcdec_put_signed(
	struct ppcdec_text *text,
	int64_t value)
{
	uint64_t magnitude;

	/* A negative value is written as "-" and its magnitude (computed unsigned so the most negative value is safe). */
	if (value < 0) {
		ppcdec_put_char(text, '-');
		magnitude = (uint64_t)0 - (uint64_t)value;
	} else {
		magnitude = (uint64_t)value;
	}
	ppcdec_put_unsigned(text, magnitude);
}

/*
 * Appends a mnemonic with an optional suffix and the record dot.
 */
static void
ppcdec_put_name(
	struct ppcdec_text *text,
	const char *name,
	const char *suffix,
	int record)
{
	/* The mnemonic, then its suffix (overflow "o", w, d and so on), then the record dot. */
	ppcdec_put_string(text, name);
	if (suffix != NULL)
		ppcdec_put_string(text, suffix);
	if (record)
		ppcdec_put_char(text, '.');
}

/*
 * Starts an operand: a tab before the first, ", " before the others.
 */
static void
ppcdec_begin_operand(
	struct ppcdec_text *text)
{
	/* The separator. */
	if (text->operands == 0)
		ppcdec_put_char(text, '\t');
	else
		ppcdec_put_string(text, ", ");
	text->operands++;
}

/*
 * Appends a general or floating-point register operand: kind is 'r' or 'f'.
 */
static void
ppcdec_operand_register(
	struct ppcdec_text *text,
	char kind,
	unsigned number)
{
	/* "%r3" or "%f1". */
	ppcdec_begin_operand(text);
	ppcdec_put_char(text, '%');
	ppcdec_put_char(text, kind);
	ppcdec_put_unsigned(text, number);
}

/*
 * Appends a condition register field operand: "%cr1".
 */
static void
ppcdec_operand_cr(
	struct ppcdec_text *text,
	unsigned number)
{
	/* "%cr" and the number. */
	ppcdec_begin_operand(text);
	ppcdec_put_string(text, "%cr");
	ppcdec_put_unsigned(text, number);
}

/*
 * Appends an unsigned number operand.
 */
static void
ppcdec_operand_number(
	struct ppcdec_text *text,
	uint64_t value)
{
	/* The number in decimal. */
	ppcdec_begin_operand(text);
	ppcdec_put_unsigned(text, value);
}

/*
 * Appends a signed number operand.
 */
static void
ppcdec_operand_signed(
	struct ppcdec_text *text,
	int64_t value)
{
	/* The number in decimal. */
	ppcdec_begin_operand(text);
	ppcdec_put_signed(text, value);
}

/*
 * Appends a memory operand: "disp(%rA)", the displacement always written.
 */
static void
ppcdec_operand_memory(
	struct ppcdec_text *text,
	int64_t displacement,
	unsigned base)
{
	/* The displacement, then the base register in parentheses. */
	ppcdec_begin_operand(text);
	ppcdec_put_signed(text, displacement);
	ppcdec_put_string(text, "(%r");
	ppcdec_put_unsigned(text, base);
	ppcdec_put_char(text, ')');
}

/*
 * Appends a relative branch target: ".+N" or ".-N" in bytes.
 */
static void
ppcdec_operand_relative(
	struct ppcdec_text *text,
	int64_t offset)
{
	uint64_t magnitude;

	/* The sign, then the distance. */
	ppcdec_begin_operand(text);
	ppcdec_put_char(text, '.');
	if (offset < 0) {
		ppcdec_put_char(text, '-');
		magnitude = (uint64_t)0 - (uint64_t)offset;
	} else {
		ppcdec_put_char(text, '+');
		magnitude = (uint64_t)offset;
	}
	ppcdec_put_unsigned(text, magnitude);
}

/*
 * Reports whether a row of the table identifies the word.
 */
static int
ppcdec_row_matches(
	const struct ppcdec_row *row,
	uint32_t word)
{
	unsigned extended;

	/* The primary opcode must match first. */
	if (row->opcode != ppcdec_field(word, 0, 5))
		return 0;

	/* The extended opcode is read from the field the form puts it in. */
	switch (row->form) {
	case PPCDEC_FORM_D:
		return 1;
	case PPCDEC_FORM_X:
		extended = ppcdec_field(word, 21, 30);
		break;
	case PPCDEC_FORM_XO:
		extended = ppcdec_field(word, 22, 30);
		break;
	case PPCDEC_FORM_A:
		extended = ppcdec_field(word, 26, 30);
		break;
	case PPCDEC_FORM_DS:
		extended = ppcdec_field(word, 30, 31);
		break;
	case PPCDEC_FORM_XS:
		extended = ppcdec_field(word, 21, 29);
		break;
	case PPCDEC_FORM_MD:
		extended = ppcdec_field(word, 27, 29);
		break;
	case PPCDEC_FORM_MDS:
		extended = ppcdec_field(word, 27, 30);
		break;
	default:
		return 0;
	}

	/* The word's extended opcode against the row's. */
	if (extended != row->xo)
		return 0;

	/* Matched. */
	return 1;
}

/*
 * Finds the row of the table that identifies a word, or NULL.
 */
static const struct ppcdec_row *
ppcdec_find(
	uint32_t word)
{
	unsigned index;
	int matched;

	/* Tries the rows in order, the first that matches wins. */
	for (index = 0;
	     ppcdec_rows[index].name != NULL;
	     index++) {
		matched = ppcdec_row_matches(&ppcdec_rows[index], word);
		if (matched)
			return &ppcdec_rows[index];
	}

	/* The word is in no row. */
	return NULL;
}

/*
 * Checks the invalid forms of the update instructions: the base register must
 * not be r0, and a load must not load into its own base register.
 */
static int
ppcdec_update_valid(
	const struct ppcdec_row *row,
	uint32_t word)
{
	unsigned target;
	unsigned base;

	/* The instructions without update have no invalid form here. */
	if ((row->flags & (PPCDEC_UPDATE_LOAD | PPCDEC_UPDATE_STORE)) == 0)
		return 0;

	/* The target or source register (bits 6-10) and the base register (bits 11-15). */
	target = ppcdec_field(word, 6, 10);
	base = ppcdec_field(word, 11, 15);

	/* A base of r0 would read as zero, so nothing could be updated. */
	if (base == 0)
		return -1;

	/* A load into its own base register would lose the updated address. */
	if ((row->flags & PPCDEC_UPDATE_LOAD) != 0 && base == target)
		return -1;

	/* Succeeded: the form is valid. */
	return 0;
}

/*
 * Writes the mnemonic and operands of a word whose row is known.
 */
static int
ppcdec_operands(
	struct ppcdec_text *text,
	const struct ppcdec_row *row,
	uint32_t word,
	int mode64,
	int record)
{
	int status;

	/* Chooses the reader by the operand shape. */
	switch (row->shape) {
	case PPCDEC_S_ADDI:
	case PPCDEC_S_ADDIS:
	case PPCDEC_S_DSIMM:
	case PPCDEC_S_ORI:
	case PPCDEC_S_DUIMM:
	case PPCDEC_S_MEM:
	case PPCDEC_S_FMEM:
	case PPCDEC_S_DSMEM:
	case PPCDEC_S_TWI:
		status = ppcdec_shape_dform(text, row, word);
		break;
	case PPCDEC_S_CMPI:
	case PPCDEC_S_CMPLI:
	case PPCDEC_S_CMP:
	case PPCDEC_S_CMPL:
		status = ppcdec_shape_compare(text, row, word, mode64);
		break;
	case PPCDEC_S_RRR_D:
	case PPCDEC_S_RR_D:
	case PPCDEC_S_IDX:
	case PPCDEC_S_FIDX:
	case PPCDEC_S_CACHE:
		status = ppcdec_shape_integer(text, row, word, record);
		break;
	case PPCDEC_S_RRR_S:
	case PPCDEC_S_OR:
	case PPCDEC_S_NOR:
	case PPCDEC_S_RR_S:
	case PPCDEC_S_SRAWI:
	case PPCDEC_S_SRADI:
		status = ppcdec_shape_logical(text, row, word, record);
		break;
	case PPCDEC_S_RLWIMI:
	case PPCDEC_S_RLWINM:
	case PPCDEC_S_RLWNM:
	case PPCDEC_S_RLDICL:
	case PPCDEC_S_RLDICR:
	case PPCDEC_S_RLDMB:
	case PPCDEC_S_RLDCMB:
		status = ppcdec_shape_rotate(text, row, word, record);
		break;
	case PPCDEC_S_B:
	case PPCDEC_S_BC:
	case PPCDEC_S_BCLR:
	case PPCDEC_S_BCCTR:
	case PPCDEC_S_SC:
		status = ppcdec_shape_branch(text, row, word);
		break;
	case PPCDEC_S_F_DAB:
	case PPCDEC_S_F_DAC:
	case PPCDEC_S_F_DACB:
	case PPCDEC_S_F_DB:
	case PPCDEC_S_F_CMP:
	case PPCDEC_S_F_D:
	case PPCDEC_S_MTFSF:
	case PPCDEC_S_MTFSFI:
	case PPCDEC_S_MTFSB:
	case PPCDEC_S_MCRFS:
		status = ppcdec_shape_float(text, row, word, record);
		break;
	default:
		status = ppcdec_shape_special(text, row, word, mode64);
		break;
	}

	/* Reports whether the fields were valid. */
	if (status != 0)
		return -1;

	/* Succeeded: the text is complete. */
	return 0;
}

/*
 * Writes the instructions of the D, DS and I-type forms with a 16-bit immediate field:
 * the arithmetic and logical immediates, the loads and stores, and the trap immediates.
 */
static int
ppcdec_shape_dform(
	struct ppcdec_text *text,
	const struct ppcdec_row *row,
	uint32_t word)
{
	unsigned first;
	unsigned second;
	uint32_t immediate;
	int64_t displacement;

	/* The two register fields (bits 6-10 and 11-15) and the immediate (bits 16-31). */
	first = ppcdec_field(word, 6, 10);
	second = ppcdec_field(word, 11, 15);
	immediate = (uint32_t)ppcdec_field(word, 16, 31);

	/* Chooses the layout. */
	switch (row->shape) {
	case PPCDEC_S_ADDI:
		/* addi with rA = 0 is li. */
		if (second == 0) {
			ppcdec_put_name(text, "li", NULL, 0);
			ppcdec_operand_register(text, 'r', first);
			ppcdec_operand_signed(text, ppcdec_signed16(immediate));
		} else {
			ppcdec_put_name(text, "addi", NULL, 0);
			ppcdec_operand_register(text, 'r', first);
			ppcdec_operand_register(text, 'r', second);
			ppcdec_operand_signed(text, ppcdec_signed16(immediate));
		}
		break;
	case PPCDEC_S_ADDIS:
		/* addis with rA = 0 is lis. */
		if (second == 0) {
			ppcdec_put_name(text, "lis", NULL, 0);
			ppcdec_operand_register(text, 'r', first);
			ppcdec_operand_signed(text, ppcdec_signed16(immediate));
		} else {
			ppcdec_put_name(text, "addis", NULL, 0);
			ppcdec_operand_register(text, 'r', first);
			ppcdec_operand_register(text, 'r', second);
			ppcdec_operand_signed(text, ppcdec_signed16(immediate));
		}
		break;
	case PPCDEC_S_DSIMM:
		/* rD, rA and a signed immediate. */
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_register(text, 'r', first);
		ppcdec_operand_register(text, 'r', second);
		ppcdec_operand_signed(text, ppcdec_signed16(immediate));
		break;
	case PPCDEC_S_ORI:
		/* ori 0,0,0 is nop. */
		if (first == 0 && second == 0 && immediate == 0) {
			ppcdec_put_name(text, "nop", NULL, 0);
		} else {
			ppcdec_put_name(text, "ori", NULL, 0);
			ppcdec_operand_register(text, 'r', second);
			ppcdec_operand_register(text, 'r', first);
			ppcdec_operand_number(text, immediate);
		}
		break;
	case PPCDEC_S_DUIMM:
		/* rA (bits 11-15), rS (bits 6-10) and an unsigned immediate. */
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_register(text, 'r', second);
		ppcdec_operand_register(text, 'r', first);
		ppcdec_operand_number(text, immediate);
		break;
	case PPCDEC_S_MEM:
		/* rD or rS, then a displacement and a base register. */
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_register(text, 'r', first);
		ppcdec_operand_memory(text, ppcdec_signed16(immediate), second);
		break;
	case PPCDEC_S_FMEM:
		/* frD or frS, then a displacement and a base register. */
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_register(text, 'f', first);
		ppcdec_operand_memory(text, ppcdec_signed16(immediate), second);
		break;
	case PPCDEC_S_DSMEM:
		/* The displacement is the 14-bit field ds followed by two zero bits; the low two bits were the extended opcode. */
		displacement = ppcdec_signed16(immediate & 0xFFFCU);
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_register(text, 'r', first);
		ppcdec_operand_memory(text, displacement, second);
		break;
	case PPCDEC_S_TWI:
		/* The trap condition TO, rA and a signed immediate. */
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_number(text, first);
		ppcdec_operand_register(text, 'r', second);
		ppcdec_operand_signed(text, ppcdec_signed16(immediate));
		break;
	default:
		return -1;
	}

	/* Succeeded: the operands are written. */
	return 0;
}

/*
 * Reads the 6-bit mask field of the doubleword rotates (mb or me).
 */
static unsigned
ppcdec_mb_field(
	uint32_t word)
{
	unsigned encoded;
	unsigned low_part;
	unsigned high_bit;

	/*
	 * Bits 21-26 hold the number with its most significant bit moved to
	 * the least significant end of the field: mb[5] is bit 26 and
	 * mb[0:4] are bits 21-25.
	 */
	encoded = ppcdec_field(word, 21, 26);
	high_bit = encoded & 1U;
	low_part = encoded >> 1;

	/* The number reassembled. */
	return (high_bit << 5) | low_part;
}

/*
 * Reads the 6-bit shift amount of the doubleword immediate rotates and sradi.
 */
static unsigned
ppcdec_sh_field(
	uint32_t word)
{
	unsigned low_part;
	unsigned high_bit;

	/* sh[0:4] are bits 16-20 and sh[5] is bit 30. */
	low_part = ppcdec_field(word, 16, 20);
	high_bit = ppcdec_field(word, 30, 30);

	/* The number reassembled. */
	return (high_bit << 5) | low_part;
}

/*
 * Writes the compare instructions: cmpi, cmpli, cmp and cmpl.
 */
static int
ppcdec_shape_compare(
	struct ppcdec_text *text,
	const struct ppcdec_row *row,
	uint32_t word,
	int mode64)
{
	unsigned crf;
	unsigned reserved;
	unsigned length;
	unsigned ra;
	unsigned rb;
	uint32_t immediate;
	const char *name;

	/* The fields: the CR field (bits 6-8), a reserved bit 9, the L bit (bit 10) and rA. */
	crf = ppcdec_field(word, 6, 8);
	reserved = ppcdec_field(word, 9, 9);
	length = ppcdec_field(word, 10, 10);
	ra = ppcdec_field(word, 11, 15);
	rb = ppcdec_field(word, 16, 20);
	immediate = (uint32_t)ppcdec_field(word, 16, 31);

	/* Refuses a set reserved bit, and a doubleword compare in the 32-bit mode. */
	if (reserved != 0)
		return -1;
	if (length == 1 && !mode64)
		return -1;

	/* Chooses the mnemonic from the shape and the L bit. */
	if (row->shape == PPCDEC_S_CMPI)
		name = (length == 1) ? "cmpdi" : "cmpwi";
	else if (row->shape == PPCDEC_S_CMPLI)
		name = (length == 1) ? "cmpldi" : "cmplwi";
	else if (row->shape == PPCDEC_S_CMP)
		name = (length == 1) ? "cmpd" : "cmpw";
	else
		name = (length == 1) ? "cmpld" : "cmplw";

	/* The CR field is written only when it is not cr0. */
	ppcdec_put_name(text, name, NULL, 0);
	if (crf != 0)
		ppcdec_operand_cr(text, crf);
	ppcdec_operand_register(text, 'r', ra);

	/* The second operand: a register or an immediate (signed for cmpi, unsigned for cmpli). */
	if (row->shape == PPCDEC_S_CMPI)
		ppcdec_operand_signed(text, ppcdec_signed16(immediate));
	else if (row->shape == PPCDEC_S_CMPLI)
		ppcdec_operand_number(text, immediate);
	else
		ppcdec_operand_register(text, 'r', rb);

	/* Succeeded: the compare is written. */
	return 0;
}

/*
 * Writes the integer instructions with rD, rA and rB fields: the arithmetic,
 * the indexed loads and stores and the cache hints.
 */
static int
ppcdec_shape_integer(
	struct ppcdec_text *text,
	const struct ppcdec_row *row,
	uint32_t word,
	int record)
{
	unsigned first;
	unsigned second;
	unsigned third;
	unsigned overflow;
	const char *suffix;

	/* The three register fields: bits 6-10, 11-15 and 16-20. */
	first = ppcdec_field(word, 6, 10);
	second = ppcdec_field(word, 11, 15);
	third = ppcdec_field(word, 16, 20);

	/* Only the XO form has an OE bit (bit 21); the X-form rows have it as part of their extended opcode. */
	overflow = 0;
	if (row->form == PPCDEC_FORM_XO)
		overflow = ppcdec_field(word, 21, 21);
	suffix = NULL;
	if (overflow != 0)
		suffix = "o";

	/* Chooses the layout. */
	switch (row->shape) {
	case PPCDEC_S_RRR_D:
		/* rD, rA, rB. */
		ppcdec_put_name(text, row->name, suffix, record);
		ppcdec_operand_register(text, 'r', first);
		ppcdec_operand_register(text, 'r', second);
		ppcdec_operand_register(text, 'r', third);
		break;
	case PPCDEC_S_RR_D:
		/* rD, rA, with bits 16-20 reserved. */
		if (third != 0)
			return -1;
		ppcdec_put_name(text, row->name, suffix, record);
		ppcdec_operand_register(text, 'r', first);
		ppcdec_operand_register(text, 'r', second);
		break;
	case PPCDEC_S_IDX:
		/* rD or rS, rA, rB. */
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_register(text, 'r', first);
		ppcdec_operand_register(text, 'r', second);
		ppcdec_operand_register(text, 'r', third);
		break;
	case PPCDEC_S_FIDX:
		/* frD or frS, rA, rB. */
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_register(text, 'f', first);
		ppcdec_operand_register(text, 'r', second);
		ppcdec_operand_register(text, 'r', third);
		break;
	case PPCDEC_S_CACHE:
		/* rA, rB, with bits 6-10 reserved. */
		if (first != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_register(text, 'r', second);
		ppcdec_operand_register(text, 'r', third);
		break;
	default:
		return -1;
	}

	/* Succeeded: the operands are written. */
	return 0;
}

/*
 * Writes the logical, shift and extend instructions, whose result register
 * rA is in bits 11-15 and whose source rS is in bits 6-10.
 */
static int
ppcdec_shape_logical(
	struct ppcdec_text *text,
	const struct ppcdec_row *row,
	uint32_t word,
	int record)
{
	unsigned rs;
	unsigned ra;
	unsigned rb;
	unsigned shift;

	/* The fields: rS, rA and rB (or the shift amount). */
	rs = ppcdec_field(word, 6, 10);
	ra = ppcdec_field(word, 11, 15);
	rb = ppcdec_field(word, 16, 20);

	/* Chooses the layout. */
	switch (row->shape) {
	case PPCDEC_S_RRR_S:
		/* rA, rS, rB. */
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'r', ra);
		ppcdec_operand_register(text, 'r', rs);
		ppcdec_operand_register(text, 'r', rb);
		break;
	case PPCDEC_S_OR:
		/* or rA,rS,rS is mr. */
		if (rs == rb) {
			ppcdec_put_name(text, "mr", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
		} else {
			ppcdec_put_name(text, "or", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_register(text, 'r', rb);
		}
		break;
	case PPCDEC_S_NOR:
		/* nor rA,rS,rS is not. */
		if (rs == rb) {
			ppcdec_put_name(text, "not", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
		} else {
			ppcdec_put_name(text, "nor", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_register(text, 'r', rb);
		}
		break;
	case PPCDEC_S_RR_S:
		/* rA, rS, with bits 16-20 reserved. */
		if (rb != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'r', ra);
		ppcdec_operand_register(text, 'r', rs);
		break;
	case PPCDEC_S_SRAWI:
		/* rA, rS and the 5-bit shift amount in bits 16-20. */
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'r', ra);
		ppcdec_operand_register(text, 'r', rs);
		ppcdec_operand_number(text, rb);
		break;
	case PPCDEC_S_SRADI:
		/* rA, rS and the 6-bit shift amount. */
		shift = ppcdec_sh_field(word);
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'r', ra);
		ppcdec_operand_register(text, 'r', rs);
		ppcdec_operand_number(text, shift);
		break;
	default:
		return -1;
	}

	/* Succeeded: the operands are written. */
	return 0;
}

/*
 * Writes the rotate instructions and their shift and clear extended mnemonics.
 */
static int
ppcdec_shape_rotate(
	struct ppcdec_text *text,
	const struct ppcdec_row *row,
	uint32_t word,
	int record)
{
	unsigned rs;
	unsigned ra;
	unsigned rb;
	unsigned shift;
	unsigned mask_begin;
	unsigned mask_end;

	/* The fields. */
	rs = ppcdec_field(word, 6, 10);
	ra = ppcdec_field(word, 11, 15);
	rb = ppcdec_field(word, 16, 20);

	/* Chooses the layout. */
	switch (row->shape) {
	case PPCDEC_S_RLWIMI:
	case PPCDEC_S_RLWNM:
		/* rA, rS, SH or rB, MB, ME. */
		mask_begin = ppcdec_field(word, 21, 25);
		mask_end = ppcdec_field(word, 26, 30);
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'r', ra);
		ppcdec_operand_register(text, 'r', rs);
		if (row->shape == PPCDEC_S_RLWNM)
			ppcdec_operand_register(text, 'r', rb);
		else
			ppcdec_operand_number(text, rb);
		ppcdec_operand_number(text, mask_begin);
		ppcdec_operand_number(text, mask_end);
		break;
	case PPCDEC_S_RLWINM:
		/* The shift and clear forms are tried in order: slwi, srwi, clrlwi, clrrwi, rotlwi. */
		shift = rb;
		mask_begin = ppcdec_field(word, 21, 25);
		mask_end = ppcdec_field(word, 26, 30);
		if (shift >= 1 && mask_begin == 0 && mask_end == 31 - shift) {
			ppcdec_put_name(text, "slwi", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, shift);
		} else if (shift >= 1 && mask_end == 31 && mask_begin == 32 - shift) {
			ppcdec_put_name(text, "srwi", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, mask_begin);
		} else if (shift == 0 && mask_end == 31 && mask_begin >= 1) {
			ppcdec_put_name(text, "clrlwi", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, mask_begin);
		} else if (shift == 0 && mask_begin == 0 && mask_end <= 30) {
			ppcdec_put_name(text, "clrrwi", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, 31 - mask_end);
		} else if (shift >= 1 && mask_begin == 0 && mask_end == 31) {
			ppcdec_put_name(text, "rotlwi", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, shift);
		} else {
			ppcdec_put_name(text, "rlwinm", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, shift);
			ppcdec_operand_number(text, mask_begin);
			ppcdec_operand_number(text, mask_end);
		}
		break;
	case PPCDEC_S_RLDICL:
		/* srdi and clrldi are tried first. */
		shift = ppcdec_sh_field(word);
		mask_begin = ppcdec_mb_field(word);
		if (shift >= 1 && mask_begin == 64 - shift) {
			ppcdec_put_name(text, "srdi", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, mask_begin);
		} else if (shift == 0 && mask_begin >= 1) {
			ppcdec_put_name(text, "clrldi", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, mask_begin);
		} else {
			ppcdec_put_name(text, "rldicl", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, shift);
			ppcdec_operand_number(text, mask_begin);
		}
		break;
	case PPCDEC_S_RLDICR:
		/* sldi and clrrdi are tried first. */
		shift = ppcdec_sh_field(word);
		mask_end = ppcdec_mb_field(word);
		if (shift >= 1 && mask_end == 63 - shift) {
			ppcdec_put_name(text, "sldi", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, shift);
		} else if (shift == 0 && mask_end <= 62) {
			ppcdec_put_name(text, "clrrdi", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, 63 - mask_end);
		} else {
			ppcdec_put_name(text, "rldicr", NULL, record);
			ppcdec_operand_register(text, 'r', ra);
			ppcdec_operand_register(text, 'r', rs);
			ppcdec_operand_number(text, shift);
			ppcdec_operand_number(text, mask_end);
		}
		break;
	case PPCDEC_S_RLDMB:
		/* rldic and rldimi: rA, rS, sh, mb. */
		shift = ppcdec_sh_field(word);
		mask_begin = ppcdec_mb_field(word);
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'r', ra);
		ppcdec_operand_register(text, 'r', rs);
		ppcdec_operand_number(text, shift);
		ppcdec_operand_number(text, mask_begin);
		break;
	case PPCDEC_S_RLDCMB:
		/* rldcl and rldcr: rA, rS, rB, mb or me. */
		mask_begin = ppcdec_mb_field(word);
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'r', ra);
		ppcdec_operand_register(text, 'r', rs);
		ppcdec_operand_register(text, 'r', rb);
		ppcdec_operand_number(text, mask_begin);
		break;
	default:
		return -1;
	}

	/* Succeeded: the operands are written. */
	return 0;
}

/*
 * Writes the branches: b, bc, bclr, bcctr and the system call.
 */
static int
ppcdec_shape_branch(
	struct ppcdec_text *text,
	const struct ppcdec_row *row,
	uint32_t word)
{
	unsigned bo;
	unsigned bi;
	unsigned link;
	unsigned absolute;
	unsigned hint;
	unsigned field;
	unsigned bit;
	uint32_t raw;
	int64_t offset;
	const char *base_name;
	const char *name;

	/* The fields every branch uses: BO (bits 6-10), BI (bits 11-15), AA (bit 30) and LK (bit 31). */
	bo = ppcdec_field(word, 6, 10);
	bi = ppcdec_field(word, 11, 15);
	absolute = ppcdec_field(word, 30, 30);
	link = ppcdec_field(word, 31, 31);
	field = bi >> 2;
	bit = bi & 3U;

	/* Chooses the layout. */
	switch (row->shape) {
	case PPCDEC_S_SC:
		/* The system call is exactly bit 30 set and everything else (but the opcode) zero. */
		if (word != 0x44000002UL)
			return -1;
		ppcdec_put_name(text, "sc", NULL, 0);
		break;
	case PPCDEC_S_B:
		/* The 24-bit word displacement LI (bits 6-29) followed by two zero bits, sign-extended from 26 bits. */
		raw = word & 0x03FFFFFCUL;
		offset = (int64_t)raw;
		if (raw >= 0x02000000UL)
			offset -= 0x04000000L;
		ppcdec_put_string(text, "b");
		if (link != 0)
			ppcdec_put_string(text, "l");
		if (absolute != 0)
			ppcdec_put_string(text, "a");
		if (absolute != 0)
			ppcdec_operand_signed(text, offset);
		else
			ppcdec_operand_relative(text, offset);
		break;
	case PPCDEC_S_BC:
		/* The 14-bit word displacement BD (bits 16-29) followed by two zero bits, sign-extended from 16 bits. */
		raw = word & 0xFFFCUL;
		offset = ppcdec_signed16(raw);
		if (link == 0 && absolute == 0 && (bo == 12 || bo == 4)) {
			/* A branch on one condition bit with no link and no absolute address has its own mnemonic. */
			if (bo == 12)
				name = ppcdec_branch_true[bit];
			else
				name = ppcdec_branch_false[bit];
			ppcdec_put_name(text, name, NULL, 0);
			if (field != 0)
				ppcdec_operand_cr(text, field);
			ppcdec_operand_relative(text, offset);
		} else {
			ppcdec_put_string(text, "bc");
			if (link != 0)
				ppcdec_put_string(text, "l");
			if (absolute != 0)
				ppcdec_put_string(text, "a");
			ppcdec_operand_number(text, bo);
			ppcdec_operand_number(text, bi);
			if (absolute != 0)
				ppcdec_operand_signed(text, offset);
			else
				ppcdec_operand_relative(text, offset);
		}
		break;
	case PPCDEC_S_BCLR:
	case PPCDEC_S_BCCTR:
		/* Bits 16-20 (three reserved bits and the hint field BH) are reserved, and bcctr cannot decrement the count register. */
		hint = ppcdec_field(word, 16, 20);
		if (hint != 0)
			return -1;
		if (row->shape == PPCDEC_S_BCCTR && (bo & 4U) == 0)
			return -1;
		if (row->shape == PPCDEC_S_BCLR)
			base_name = "bclr";
		else
			base_name = "bcctr";

		/* Chooses between the unconditional, the one-bit conditional (the branch to the link register only) and the basic forms. */
		if (bo == 20 && bi == 0 && link == 0) {
			if (row->shape == PPCDEC_S_BCLR)
				ppcdec_put_name(text, "blr", NULL, 0);
			else
				ppcdec_put_name(text, "bctr", NULL, 0);
		} else if (bo == 20 && bi == 0 && link == 1 && row->shape == PPCDEC_S_BCCTR) {
			ppcdec_put_name(text, "bctrl", NULL, 0);
		} else if (row->shape == PPCDEC_S_BCLR && link == 0 && (bo == 12 || bo == 4)) {
			if (bo == 12)
				name = ppcdec_branch_true[bit];
			else
				name = ppcdec_branch_false[bit];
			ppcdec_put_name(text, name, "lr", 0);
			if (field != 0)
				ppcdec_operand_cr(text, field);
		} else {
			ppcdec_put_string(text, base_name);
			if (link != 0)
				ppcdec_put_string(text, "l");
			ppcdec_operand_number(text, bo);
			ppcdec_operand_number(text, bi);
		}
		break;
	default:
		return -1;
	}

	/* Succeeded: the branch is written. */
	return 0;
}

/*
 * Writes the floating-point instructions and the floating-point status
 * register instructions.
 */
static int
ppcdec_shape_float(
	struct ppcdec_text *text,
	const struct ppcdec_row *row,
	uint32_t word,
	int record)
{
	unsigned first;
	unsigned second;
	unsigned third;
	unsigned multiplier;
	unsigned crf;
	unsigned reserved;

	/* The fields: bits 6-10, 11-15, 16-20 and (for A form) FRC in bits 21-25. */
	first = ppcdec_field(word, 6, 10);
	second = ppcdec_field(word, 11, 15);
	third = ppcdec_field(word, 16, 20);
	multiplier = ppcdec_field(word, 21, 25);

	/* Chooses the layout. */
	switch (row->shape) {
	case PPCDEC_S_F_DAB:
		/* frD, frA, frB with bits 21-25 reserved. */
		if (multiplier != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'f', first);
		ppcdec_operand_register(text, 'f', second);
		ppcdec_operand_register(text, 'f', third);
		break;
	case PPCDEC_S_F_DAC:
		/* frD, frA, frC with bits 16-20 reserved. */
		if (third != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'f', first);
		ppcdec_operand_register(text, 'f', second);
		ppcdec_operand_register(text, 'f', multiplier);
		break;
	case PPCDEC_S_F_DACB:
		/* frD, frA, frC, frB. */
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'f', first);
		ppcdec_operand_register(text, 'f', second);
		ppcdec_operand_register(text, 'f', multiplier);
		ppcdec_operand_register(text, 'f', third);
		break;
	case PPCDEC_S_F_DB:
		/* frD, frB with bits 11-15 reserved, and bits 21-25 reserved for the A-form square root and estimates. */
		if (second != 0)
			return -1;
		if (row->form == PPCDEC_FORM_A && multiplier != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'f', first);
		ppcdec_operand_register(text, 'f', third);
		break;
	case PPCDEC_S_F_CMP:
		/* The CR field (bits 6-8), reserved bits 9-10, frA and frB. */
		crf = ppcdec_field(word, 6, 8);
		reserved = ppcdec_field(word, 9, 10);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_cr(text, crf);
		ppcdec_operand_register(text, 'f', second);
		ppcdec_operand_register(text, 'f', third);
		break;
	case PPCDEC_S_F_D:
		/* mffs: frD with bits 11-20 reserved. */
		reserved = ppcdec_field(word, 11, 20);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_register(text, 'f', first);
		break;
	case PPCDEC_S_MTFSF:
		/* The 8-bit field mask in bits 7-14 and frB, with bits 6 and 15 reserved. */
		reserved = ppcdec_field(word, 6, 6);
		if (reserved != 0)
			return -1;
		reserved = ppcdec_field(word, 15, 15);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_number(text, ppcdec_field(word, 7, 14));
		ppcdec_operand_register(text, 'f', third);
		break;
	case PPCDEC_S_MTFSFI:
		/* The CR field (bits 6-8) and the 4-bit immediate (bits 16-19), with bits 9-15 and 20 reserved. */
		crf = ppcdec_field(word, 6, 8);
		reserved = ppcdec_field(word, 9, 15);
		if (reserved != 0)
			return -1;
		reserved = ppcdec_field(word, 20, 20);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_cr(text, crf);
		ppcdec_operand_number(text, ppcdec_field(word, 16, 19));
		break;
	case PPCDEC_S_MTFSB:
		/* The status register bit number in bits 6-10, with bits 11-20 reserved. */
		reserved = ppcdec_field(word, 11, 20);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, record);
		ppcdec_operand_number(text, first);
		break;
	case PPCDEC_S_MCRFS:
		/* crfD (bits 6-8) and crfS (bits 11-13), with bits 9-10, 14-15 and 16-20 reserved. */
		reserved = ppcdec_field(word, 9, 10);
		if (reserved != 0)
			return -1;
		reserved = ppcdec_field(word, 14, 20);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, 0);
		ppcdec_operand_cr(text, ppcdec_field(word, 6, 8));
		ppcdec_operand_cr(text, ppcdec_field(word, 11, 13));
		break;
	default:
		return -1;
	}

	/* Succeeded: the operands are written. */
	return 0;
}

/*
 * Writes the instructions that move to and from the special registers, the
 * traps, the synchronization instructions and the condition register logical
 * instructions.
 */
static int
ppcdec_shape_special(
	struct ppcdec_text *text,
	const struct ppcdec_row *row,
	uint32_t word,
	int mode64)
{
	unsigned first;
	unsigned second;
	unsigned third;
	unsigned spr_low;
	unsigned spr_high;
	unsigned number;
	unsigned sync_kind;
	unsigned reserved;
	const char *name;

	/* The three five-bit fields. */
	first = ppcdec_field(word, 6, 10);
	second = ppcdec_field(word, 11, 15);
	third = ppcdec_field(word, 16, 20);

	/* The special-purpose register number: the two halves of bits 11-20 are swapped. */
	spr_low = ppcdec_field(word, 11, 15);
	spr_high = ppcdec_field(word, 16, 20);
	number = (spr_high << 5) | spr_low;

	/* Chooses the layout. */
	switch (row->shape) {
	case PPCDEC_S_TW:
		/* trap is tw 31,0,0. */
		if (first == 31 && second == 0 && third == 0) {
			ppcdec_put_name(text, "trap", NULL, 0);
		} else {
			ppcdec_put_name(text, "tw", NULL, 0);
			ppcdec_operand_number(text, first);
			ppcdec_operand_register(text, 'r', second);
			ppcdec_operand_register(text, 'r', third);
		}
		break;
	case PPCDEC_S_TD:
		/* The doubleword trap has no extended mnemonic here. */
		ppcdec_put_name(text, "td", NULL, 0);
		ppcdec_operand_number(text, first);
		ppcdec_operand_register(text, 'r', second);
		ppcdec_operand_register(text, 'r', third);
		break;
	case PPCDEC_S_MFCR:
		/* rD, with bits 11-20 reserved. */
		reserved = ppcdec_field(word, 11, 20);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, "mfcr", NULL, 0);
		ppcdec_operand_register(text, 'r', first);
		break;
	case PPCDEC_S_MTCRF:
		/* The 8-bit field mask in bits 12-19 and rS, with bits 11 and 20 reserved. */
		reserved = ppcdec_field(word, 11, 11);
		if (reserved != 0)
			return -1;
		reserved = ppcdec_field(word, 20, 20);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, "mtcrf", NULL, 0);
		ppcdec_operand_number(text, ppcdec_field(word, 12, 19));
		ppcdec_operand_register(text, 'r', first);
		break;
	case PPCDEC_S_MCRXR:
		/* The CR field in bits 6-8, with bits 9-20 reserved. */
		reserved = ppcdec_field(word, 9, 20);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, "mcrxr", NULL, 0);
		ppcdec_operand_cr(text, ppcdec_field(word, 6, 8));
		break;
	case PPCDEC_S_MFSPR:
		/* The registers XER (1), LR (8) and CTR (9) have their own mnemonics. */
		if (number == 1)
			name = "mfxer";
		else if (number == 8)
			name = "mflr";
		else if (number == 9)
			name = "mfctr";
		else
			name = NULL;
		if (name != NULL) {
			ppcdec_put_name(text, name, NULL, 0);
			ppcdec_operand_register(text, 'r', first);
		} else {
			ppcdec_put_name(text, "mfspr", NULL, 0);
			ppcdec_operand_register(text, 'r', first);
			ppcdec_operand_number(text, number);
		}
		break;
	case PPCDEC_S_MTSPR:
		/* The registers XER (1), LR (8) and CTR (9) have their own mnemonics. */
		if (number == 1)
			name = "mtxer";
		else if (number == 8)
			name = "mtlr";
		else if (number == 9)
			name = "mtctr";
		else
			name = NULL;
		if (name != NULL) {
			ppcdec_put_name(text, name, NULL, 0);
			ppcdec_operand_register(text, 'r', first);
		} else {
			ppcdec_put_name(text, "mtspr", NULL, 0);
			ppcdec_operand_number(text, number);
			ppcdec_operand_register(text, 'r', first);
		}
		break;
	case PPCDEC_S_MFTB:
		/* rD and the time base register number (the halves swapped like an spr): only TBL (268) and TBU (269) are defined. */
		if (number != 268 && number != 269)
			return -1;
		ppcdec_put_name(text, "mftb", NULL, 0);
		ppcdec_operand_register(text, 'r', first);
		ppcdec_operand_number(text, number);
		break;
	case PPCDEC_S_SYNC:
		/* The two-bit L field in bits 9-10 chooses sync (0) or lwsync (1, 64-bit mode); bits 6-8 and 11-20 are reserved. */
		sync_kind = ppcdec_field(word, 9, 10);
		reserved = ppcdec_field(word, 6, 8);
		if (reserved != 0)
			return -1;
		reserved = ppcdec_field(word, 11, 20);
		if (reserved != 0)
			return -1;
		if (sync_kind == 0) {
			ppcdec_put_name(text, "sync", NULL, 0);
		} else if (sync_kind == 1 && mode64) {
			ppcdec_put_name(text, "lwsync", NULL, 0);
		} else {
			return -1;
		}
		break;
	case PPCDEC_S_NONE:
		/* isync and eieio: every operand field is reserved. */
		reserved = ppcdec_field(word, 6, 20);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, row->name, NULL, 0);
		break;
	case PPCDEC_S_CRLOG:
		/* The three condition register bit numbers; the same bit three times in creqv and crxor is crset and crclr. */
		if (first == second && second == third && row->xo == 289) {
			ppcdec_put_name(text, "crset", NULL, 0);
			ppcdec_operand_number(text, first);
		} else if (first == second && second == third && row->xo == 193) {
			ppcdec_put_name(text, "crclr", NULL, 0);
			ppcdec_operand_number(text, first);
		} else {
			ppcdec_put_name(text, row->name, NULL, 0);
			ppcdec_operand_number(text, first);
			ppcdec_operand_number(text, second);
			ppcdec_operand_number(text, third);
		}
		break;
	case PPCDEC_S_MCRF:
		/* crfD (bits 6-8) and crfS (bits 11-13), with bits 9-10 and 14-20 reserved. */
		reserved = ppcdec_field(word, 9, 10);
		if (reserved != 0)
			return -1;
		reserved = ppcdec_field(word, 14, 20);
		if (reserved != 0)
			return -1;
		ppcdec_put_name(text, "mcrf", NULL, 0);
		ppcdec_operand_cr(text, ppcdec_field(word, 6, 8));
		ppcdec_operand_cr(text, ppcdec_field(word, 11, 13));
		break;
	default:
		return -1;
	}

	/* Succeeded: the operands are written. */
	return 0;
}
