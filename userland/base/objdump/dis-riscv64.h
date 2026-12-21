/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables of the riscv64 instruction decoder of the zedBSD objdump command,
 * as dis-riscv64.c reads them.
 *
 * The decoder follows the instruction listings of the RISC-V instruction set
 * manual: a 32-bit instruction is found by its fixed bits (an opcode, a mask
 * of the bits that are fixed and the value they have), and the format of the
 * row says which fields of the word are the operands.  The names of the
 * registers and of the control and status registers are tables here too.
 */

#ifndef USERLAND_BASE_OBJDUMP_DIS_RISCV64_H
#define USERLAND_BASE_OBJDUMP_DIS_RISCV64_H

#include <stddef.h>
#include <stdint.h>

/*
 * How the operands of an instruction are taken from its word.  The comments
 * name the operands in the order they are written.
 */
enum dis_rv_format {
	DIS_RV_FMT_NONE,	/* no operand */
	DIS_RV_FMT_R,		/* rd, rs1, rs2 */
	DIS_RV_FMT_I,		/* rd, rs1, a signed 12-bit immediate */
	DIS_RV_FMT_SHIFT,	/* rd, rs1, the shift amount of bits 25:20 */
	DIS_RV_FMT_LOAD,	/* rd, offset(rs1) */
	DIS_RV_FMT_FLOAD,	/* frd, offset(rs1) */
	DIS_RV_FMT_STORE,	/* rs2, offset(rs1) */
	DIS_RV_FMT_FSTORE,	/* frs2, offset(rs1) */
	DIS_RV_FMT_BRANCH,	/* rs1, rs2, the address of the target */
	DIS_RV_FMT_UPPER,	/* rd, the 20-bit immediate of bits 31:12 */
	DIS_RV_FMT_JAL,		/* rd, the address of the target */
	DIS_RV_FMT_JALR,	/* rd, offset(rs1) */
	DIS_RV_FMT_AMO,		/* rd, rs2, (rs1), after the ordering suffix */
	DIS_RV_FMT_LR,		/* rd, (rs1), after the ordering suffix */
	DIS_RV_FMT_FR,		/* frd, frs1, frs2 */
	DIS_RV_FMT_FR1,		/* frd, frs1 */
	DIS_RV_FMT_FMA,		/* frd, frs1, frs2, frs3 */
	DIS_RV_FMT_FCMP,	/* rd, frs1, frs2 */
	DIS_RV_FMT_X_F,		/* rd, frs1 */
	DIS_RV_FMT_F_X,		/* frd, rs1 */
	DIS_RV_FMT_FENCE,	/* the sets of the predecessors and the successors */
	DIS_RV_FMT_SFENCE,	/* the address and the address space of sfence.vma, both optional */
	DIS_RV_FMT_CSR,		/* rd, the control and status register, rs1 */
	DIS_RV_FMT_CSRI		/* rd, the control and status register, a 5-bit immediate */
};

/*
 * How a rounding mode in the field funct3 (bits 14:12) is written.  A word
 * whose field holds a reserved mode is not an instruction.
 */
enum dis_rv_rounding {
	DIS_RV_RM_NONE,		/* the field is part of the opcode */
	DIS_RV_RM_DYNAMIC,	/* written unless it is dyn, the mode in the register frm */
	DIS_RV_RM_EXACT		/* written unless it is rne, for a conversion that is always exact */
};

/*
 * The shorter spellings (pseudo-instructions) that some words have when their
 * operands take special values.
 */
enum dis_rv_alias {
	DIS_RV_ALIAS_NONE,
	DIS_RV_ALIAS_ADD,	/* mv, from a compressed instruction only */
	DIS_RV_ALIAS_ADDI,	/* nop, li, mv */
	DIS_RV_ALIAS_XORI,	/* not */
	DIS_RV_ALIAS_SLTIU,	/* seqz */
	DIS_RV_ALIAS_ADDIW,	/* sext.w */
	DIS_RV_ALIAS_SUB,	/* neg */
	DIS_RV_ALIAS_SLTU,	/* snez */
	DIS_RV_ALIAS_BEQ,	/* beqz */
	DIS_RV_ALIAS_BNE,	/* bnez */
	DIS_RV_ALIAS_BLT,	/* bltz, bgtz */
	DIS_RV_ALIAS_BGE,	/* bgez, blez */
	DIS_RV_ALIAS_JAL,	/* j, jal without the register */
	DIS_RV_ALIAS_JALR,	/* ret, jr, jalr without the register */
	DIS_RV_ALIAS_FSGNJ,	/* fmv.s, fmv.d */
	DIS_RV_ALIAS_FSGNJN,	/* fneg.s, fneg.d */
	DIS_RV_ALIAS_FSGNJX,	/* fabs.s, fabs.d */
	DIS_RV_ALIAS_CSRRW,	/* csrw */
	DIS_RV_ALIAS_CSRRS,	/* csrr, csrs */
	DIS_RV_ALIAS_CSRRC,	/* csrc */
	DIS_RV_ALIAS_CSRRWI,	/* csrwi */
	DIS_RV_ALIAS_CSRRSI,	/* csrsi */
	DIS_RV_ALIAS_CSRRCI	/* csrci */
};

/*
 * One 32-bit instruction: the bits that are fixed (mask), the value they have
 * (match), its name and how its operands are read.  The first row of the table
 * whose fixed bits match a word is the instruction; the rows do not overlap,
 * but the fence rows come in the order that puts the special fences first.
 */
struct dis_rv_form {
	uint32_t mask;
	uint32_t match;
	const char *mnemonic;
	unsigned char format;		/* an enum dis_rv_format */
	unsigned char rounding;		/* an enum dis_rv_rounding */
	unsigned char alias;		/* an enum dis_rv_alias */
};

/*
 * One name of a control and status register.
 */
struct dis_rv_csr {
	unsigned int number;
	const char *name;
};

/* The names of the integer registers x0 to x31 in the order of their numbers (the ABI names). */
extern const char *const dis_rv_integer_registers[32];

/* The names of the floating-point registers f0 to f31 in the order of their numbers (the ABI names). */
extern const char *const dis_rv_float_registers[32];

/* The names of the rounding modes in the order of the 3-bit field; NULL for the two reserved values. */
extern const char *const dis_rv_rounding_modes[8];

/* The 32-bit instructions, ended by a row with no name. */
extern const struct dis_rv_form dis_rv_forms[];

/* The names of the control and status registers, ended by a row with no name. */
extern const struct dis_rv_csr dis_rv_csrs[];

#endif
