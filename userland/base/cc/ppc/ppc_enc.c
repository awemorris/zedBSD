/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PowerPC instruction encoder of the assembler, for the 32-bit and the
 * 64-bit mode: operand parsing, the instruction forms, the fixups and
 * relocation types they ask for, the canonical text of an instruction, and
 * the hooks the assembler's core calls (struct as_target_ops).
 *
 * Every instruction is one four-byte word, written big endian.  The
 * encodings follow the instruction formats of the PowerPC architecture books
 * (bit 0 is the most significant bit of the word): the primary opcode in bits
 * 0..5 and the register, immediate and extended-opcode fields of the D, DS,
 * X, XO, XL, XFX, A, M, MD, B, I and SC forms.  The 64-bit mode adds the
 * doubleword instructions and refuses them in the 32-bit mode.
 *
 * Each instruction is a row of one table: a mnemonic, the word with every
 * operand field zero, and the kind of each operand.  A kind knows how to put
 * its operand into the word, how to read it back, and how to write it.  The
 * extended mnemonics are rows too, listed first: the canonical text of a
 * word is the first row, in table order, that rebuilds the word from the
 * operands read out of it.
 *
 * A field a symbol decides is left zero and described by one fixup: the
 * 16-bit field of a D or DS form is the half of the word at offset 2, a
 * branch field is the whole word.  A difference of two labels in a 16-bit
 * field is a PC-relative relocation against the first label.
 */

#include <string.h>
#include <stdint.h>
#include <stdio.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/* The padding word of executable sections: a trap instruction (tw 31,0,0). */
#define PPC_TRAP_WORD		0x7FE00008U

/* The most operands an instruction takes (rlwinm and fmadd take five and four). */
#define PPC_MAX_OPERANDS	5

/* What a row of the form table says about its instruction. */
#define PPF_MODE64	1U	/* the instruction exists only in the 64-bit mode */
#define PPF_INPUT	2U	/* accepted as input only: the canonical text never uses this row */
#define PPF_RC		4U	/* the record bit (bit 31) may be set by a trailing '.' on the mnemonic */

/*
 * How one operand is placed in the word, read back, and written.
 *
 * The register kinds say which field the register goes to: T is bits 6..10
 * (rD, rS, rT, frD), A is bits 11..15, B is bits 16..20, C is bits 21..25.
 */
enum ppc_kind {
	PPK_NONE,
	PPK_GPR_T, PPK_GPR_A, PPK_GPR_B,
	PPK_GPR_S_B,		/* one register written to both the T and the B fields (mr, not) */
	PPK_FPR_T, PPK_FPR_A, PPK_FPR_B, PPK_FPR_C,
	PPK_CRF,		/* a CR field, 0..7, in bits 6..8 */
	PPK_CRF_BI,		/* a CR field that selects the group of four bits of the BI field */
	PPK_CRB_T, PPK_CRB_A, PPK_CRB_B,	/* a CR bit, 0..31, in the T, A or B field */
	PPK_CRB_ALL,		/* one CR bit written to the T, A and B fields (crset, crclr) */
	PPK_BO, PPK_BI, PPK_TO,
	PPK_L,			/* the L bit of a compare: 0, or 1 in the 64-bit mode */
	PPK_SI,			/* signed 16-bit immediate */
	PPK_SIH,		/* the immediate of addis: -32768..65535 */
	PPK_SI_NEG,		/* signed 16-bit immediate, negated on its way in (subi) */
	PPK_UI,			/* unsigned 16-bit immediate */
	PPK_MEM_D,		/* d(rA) with a 16-bit displacement */
	PPK_MEM_DS,		/* ds(rA) with a displacement that is a multiple of 4 */
	PPK_SH5, PPK_MB5, PPK_ME5,
	PPK_SH6, PPK_MB6, PPK_ME6,
	PPK_N_SLWI, PPK_N_SRWI, PPK_N_CLRLWI, PPK_N_CLRRWI, PPK_N_ROTLWI, PPK_N_EXTLWI,
	PPK_N_SLDI, PPK_N_SRDI, PPK_N_CLRLDI, PPK_N_CLRRDI,
	PPK_SPR,		/* a special-purpose register number, 0..1023 */
	PPK_FXM,		/* the 8-bit field mask of mtcrf */
	PPK_FM,			/* the 8-bit field mask of mtfsf */
	PPK_SYNC_L,		/* the 2-bit L field of sync */
	PPK_LI_REL, PPK_LI_ABS,	/* the 24-bit branch field of b, bl (relative) and ba, bla (absolute) */
	PPK_BD_REL, PPK_BD_ABS	/* the 14-bit branch field of bc and its variants */
};

/*
 * One instruction the encoder accepts.
 *
 * The rows of one mnemonic differ in the operand kinds (the number and the
 * kinds of operands pick the row).  The template holds the opcode and every
 * fixed field; an operand field of the template is zero.
 */
struct ppc_form {
	const char *mnemonic;
	uint32_t template_word;
	unsigned flags;
	unsigned char kinds[PPC_MAX_OPERANDS];
};

/*
 * One modifier name written after '@' and its number.
 */
struct ppc_modifier_name {
	const char *name;
	unsigned number;
};

/*
 * The modifier names as they are written in text, indexed by modifier number.
 */
static const char *const ppc_modifier_text[] = {
	"", "l", "h", "ha", "higher", "highera", "highest", "highesta",
	"got", "got@l", "got@h", "got@ha", "toc", "toc@l", "toc@h", "toc@ha",
	"plt", "localentry",
	"tprel", "tprel@l", "tprel@h", "tprel@ha",
	"got@tprel", "got@tprel@l", "got@tprel@ha",
	"got@tlsgd", "got@tlsgd@l", "got@tlsgd@ha",
	"tls", "tlsgd"
};

/*
 * The modifiers a symbol takes straight after '@'.  The combined ones (got@ha,
 * got@tprel@l and the like) are several names, so the operand parser joins them.
 */
static const struct ppc_modifier_name ppc_modifier_names[] = {
	{ "l", PPC_MOD_L },
	{ "h", PPC_MOD_H },
	{ "ha", PPC_MOD_HA },
	{ "higher", PPC_MOD_HIGHER },
	{ "highera", PPC_MOD_HIGHERA },
	{ "highest", PPC_MOD_HIGHEST },
	{ "highesta", PPC_MOD_HIGHESTA },
	{ "got", PPC_MOD_GOT },
	{ "toc", PPC_MOD_TOC },
	{ "plt", PPC_MOD_PLT },
	{ "localentry", PPC_MOD_LOCALENTRY },
	{ "tprel", PPC_MOD_TPREL },
	{ "tls", PPC_MOD_TLS },
	{ "tlsgd", PPC_MOD_TLSGD },
	{ NULL, 0 }
};

/*
 * The instruction forms.
 *
 * Values referenced: Power ISA Version 3.0B Book I, Chapter 1 "Instruction
 * Formats" (the field positions) and the instruction pages of Book I
 * (primary opcode and XO of each instruction); PowerPC Microprocessor Family:
 * The Programming Environments Manual for 32-Bit Implementations, Chapter 8
 * "Instruction Set" and Appendix F "Simplified Mnemonics" (the extended
 * mnemonics); the 64-bit Programming Environments Manual, Chapter 8 (the
 * doubleword instructions).  The extended mnemonics come first: the
 * canonical text of a word takes the first row that rebuilds it.
 */
static const struct ppc_form ppc_forms[] = {

	/* Extended mnemonics, in the order the canonical text tries them. */
	{ "nop", 0x60000000U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "li", 0x38000000U, 0, { PPK_GPR_T, PPK_SI, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "lis", 0x3C000000U, 0, { PPK_GPR_T, PPK_SIH, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mr", 0x7C000378U, PPF_RC, { PPK_GPR_A, PPK_GPR_S_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "not", 0x7C0000F8U, PPF_RC, { PPK_GPR_A, PPK_GPR_S_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "slwi", 0x54000000U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_SLWI, PPK_NONE, PPK_NONE } },
	{ "srwi", 0x54000000U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_SRWI, PPK_NONE, PPK_NONE } },
	{ "clrlwi", 0x54000000U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_CLRLWI, PPK_NONE, PPK_NONE } },
	{ "clrrwi", 0x54000000U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_CLRRWI, PPK_NONE, PPK_NONE } },
	{ "rotlwi", 0x54000000U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_ROTLWI, PPK_NONE, PPK_NONE } },
	{ "extlwi", 0x54000000U, PPF_INPUT | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_EXTLWI, PPK_SH5, PPK_NONE } },
	{ "sldi", 0x78000004U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_SLDI, PPK_NONE, PPK_NONE } },
	{ "srdi", 0x78000000U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_SRDI, PPK_NONE, PPK_NONE } },
	{ "clrldi", 0x78000000U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_CLRLDI, PPK_NONE, PPK_NONE } },
	{ "clrrdi", 0x78000004U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_N_CLRRDI, PPK_NONE, PPK_NONE } },
	{ "cmpw", 0x7C000000U, 0, { PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "cmpw", 0x7C000000U, 0, { PPK_CRF, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "cmplw", 0x7C000040U, 0, { PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "cmplw", 0x7C000040U, 0, { PPK_CRF, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "cmpd", 0x7C200000U, PPF_MODE64, { PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "cmpd", 0x7C200000U, PPF_MODE64, { PPK_CRF, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "cmpld", 0x7C200040U, PPF_MODE64, { PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "cmpld", 0x7C200040U, PPF_MODE64, { PPK_CRF, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "cmpwi", 0x2C000000U, 0, { PPK_GPR_A, PPK_SI, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "cmpwi", 0x2C000000U, 0, { PPK_CRF, PPK_GPR_A, PPK_SI, PPK_NONE, PPK_NONE } },
	{ "cmplwi", 0x28000000U, 0, { PPK_GPR_A, PPK_UI, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "cmplwi", 0x28000000U, 0, { PPK_CRF, PPK_GPR_A, PPK_UI, PPK_NONE, PPK_NONE } },
	{ "cmpdi", 0x2C200000U, PPF_MODE64, { PPK_GPR_A, PPK_SI, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "cmpdi", 0x2C200000U, PPF_MODE64, { PPK_CRF, PPK_GPR_A, PPK_SI, PPK_NONE, PPK_NONE } },
	{ "cmpldi", 0x28200000U, PPF_MODE64, { PPK_GPR_A, PPK_UI, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "cmpldi", 0x28200000U, PPF_MODE64, { PPK_CRF, PPK_GPR_A, PPK_UI, PPK_NONE, PPK_NONE } },
	{ "blr", 0x4E800020U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bctr", 0x4E800420U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bctrl", 0x4E800421U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "blrl", 0x4E800021U, PPF_INPUT, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "blt", 0x41800000U, 0, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "blt", 0x41800000U, 0, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bgt", 0x41810000U, 0, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bgt", 0x41810000U, 0, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "beq", 0x41820000U, 0, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "beq", 0x41820000U, 0, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bun", 0x41830000U, 0, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bun", 0x41830000U, 0, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bge", 0x40800000U, 0, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bge", 0x40800000U, 0, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "ble", 0x40810000U, 0, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "ble", 0x40810000U, 0, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bne", 0x40820000U, 0, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bne", 0x40820000U, 0, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bnu", 0x40830000U, 0, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bnu", 0x40830000U, 0, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bltlr", 0x4D800020U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bltlr", 0x4D800020U, 0, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bgtlr", 0x4D810020U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bgtlr", 0x4D810020U, 0, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "beqlr", 0x4D820020U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "beqlr", 0x4D820020U, 0, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bunlr", 0x4D830020U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bunlr", 0x4D830020U, 0, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bgelr", 0x4C800020U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bgelr", 0x4C800020U, 0, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "blelr", 0x4C810020U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "blelr", 0x4C810020U, 0, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bnelr", 0x4C820020U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bnelr", 0x4C820020U, 0, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bnulr", 0x4C830020U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bnulr", 0x4C830020U, 0, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bso", 0x41830000U, PPF_INPUT, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bso", 0x41830000U, PPF_INPUT, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bns", 0x40830000U, PPF_INPUT, { PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bns", 0x40830000U, PPF_INPUT, { PPK_CRF_BI, PPK_BD_REL, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bsolr", 0x4D830020U, PPF_INPUT, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bsolr", 0x4D830020U, PPF_INPUT, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bnslr", 0x4C830020U, PPF_INPUT, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bnslr", 0x4C830020U, PPF_INPUT, { PPK_CRF_BI, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mflr", 0x7C0802A6U, 0, { PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mtlr", 0x7C0803A6U, 0, { PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mfctr", 0x7C0902A6U, 0, { PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mtctr", 0x7C0903A6U, 0, { PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mfxer", 0x7C0102A6U, 0, { PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mtxer", 0x7C0103A6U, 0, { PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "trap", 0x7FE00008U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "crset", 0x4C000242U, 0, { PPK_CRB_ALL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "crclr", 0x4C000182U, 0, { PPK_CRB_ALL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "lwsync", 0x7C2004ACU, PPF_MODE64, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "la", 0x38000000U, PPF_INPUT, { PPK_GPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "sub", 0x7C000050U, PPF_INPUT | PPF_RC, { PPK_GPR_T, PPK_GPR_B, PPK_GPR_A, PPK_NONE, PPK_NONE } },
	{ "subi", 0x38000000U, PPF_INPUT, { PPK_GPR_T, PPK_GPR_A, PPK_SI_NEG, PPK_NONE, PPK_NONE } },
	{ "subis", 0x3C000000U, PPF_INPUT, { PPK_GPR_T, PPK_GPR_A, PPK_SI_NEG, PPK_NONE, PPK_NONE } },

	/* D form: 16-bit immediate. */
	{ "addi", 0x38000000U, 0, { PPK_GPR_T, PPK_GPR_A, PPK_SI, PPK_NONE, PPK_NONE } },
	{ "addis", 0x3C000000U, 0, { PPK_GPR_T, PPK_GPR_A, PPK_SIH, PPK_NONE, PPK_NONE } },
	{ "addic", 0x30000000U, 0, { PPK_GPR_T, PPK_GPR_A, PPK_SI, PPK_NONE, PPK_NONE } },
	{ "mulli", 0x1C000000U, 0, { PPK_GPR_T, PPK_GPR_A, PPK_SI, PPK_NONE, PPK_NONE } },
	{ "subfic", 0x20000000U, 0, { PPK_GPR_T, PPK_GPR_A, PPK_SI, PPK_NONE, PPK_NONE } },
	{ "cmpi", 0x2C000000U, 0, { PPK_CRF, PPK_L, PPK_GPR_A, PPK_SI, PPK_NONE } },
	{ "cmpli", 0x28000000U, 0, { PPK_CRF, PPK_L, PPK_GPR_A, PPK_UI, PPK_NONE } },
	{ "andi.", 0x70000000U, 0, { PPK_GPR_A, PPK_GPR_T, PPK_UI, PPK_NONE, PPK_NONE } },
	{ "andis.", 0x74000000U, 0, { PPK_GPR_A, PPK_GPR_T, PPK_UI, PPK_NONE, PPK_NONE } },
	{ "ori", 0x60000000U, 0, { PPK_GPR_A, PPK_GPR_T, PPK_UI, PPK_NONE, PPK_NONE } },
	{ "oris", 0x64000000U, 0, { PPK_GPR_A, PPK_GPR_T, PPK_UI, PPK_NONE, PPK_NONE } },
	{ "xori", 0x68000000U, 0, { PPK_GPR_A, PPK_GPR_T, PPK_UI, PPK_NONE, PPK_NONE } },
	{ "xoris", 0x6C000000U, 0, { PPK_GPR_A, PPK_GPR_T, PPK_UI, PPK_NONE, PPK_NONE } },
	{ "twi", 0x0C000000U, 0, { PPK_TO, PPK_GPR_A, PPK_SI, PPK_NONE, PPK_NONE } },

	/* D form: loads and stores. */
	{ "lbz", 0x88000000U, 0, { PPK_GPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "lhz", 0xA0000000U, 0, { PPK_GPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "lha", 0xA8000000U, 0, { PPK_GPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "lwz", 0x80000000U, 0, { PPK_GPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "stb", 0x98000000U, 0, { PPK_GPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "sth", 0xB0000000U, 0, { PPK_GPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "stw", 0x90000000U, 0, { PPK_GPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "stwu", 0x94000000U, 0, { PPK_GPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "lfs", 0xC0000000U, 0, { PPK_FPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "lfd", 0xC8000000U, 0, { PPK_FPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "stfs", 0xD0000000U, 0, { PPK_FPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "stfd", 0xD8000000U, 0, { PPK_FPR_T, PPK_MEM_D, PPK_NONE, PPK_NONE, PPK_NONE } },

	/* DS form (64-bit mode). */
	{ "ld", 0xE8000000U, PPF_MODE64, { PPK_GPR_T, PPK_MEM_DS, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "ldu", 0xE8000001U, PPF_MODE64, { PPK_GPR_T, PPK_MEM_DS, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "lwa", 0xE8000002U, PPF_MODE64, { PPK_GPR_T, PPK_MEM_DS, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "std", 0xF8000000U, PPF_MODE64, { PPK_GPR_T, PPK_MEM_DS, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "stdu", 0xF8000001U, PPF_MODE64, { PPK_GPR_T, PPK_MEM_DS, PPK_NONE, PPK_NONE, PPK_NONE } },

	/* X and XO forms. */
	{ "cmp", 0x7C000000U, 0, { PPK_CRF, PPK_L, PPK_GPR_A, PPK_GPR_B, PPK_NONE } },
	{ "cmpl", 0x7C000040U, 0, { PPK_CRF, PPK_L, PPK_GPR_A, PPK_GPR_B, PPK_NONE } },
	{ "add", 0x7C000214U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "addc", 0x7C000014U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "adde", 0x7C000114U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "subf", 0x7C000050U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "subfc", 0x7C000010U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "subfe", 0x7C000110U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "mullw", 0x7C0001D6U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "mulhw", 0x7C000096U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "mulhwu", 0x7C000016U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "divw", 0x7C0003D6U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "divwu", 0x7C000396U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "addze", 0x7C000194U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "subfze", 0x7C000190U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "neg", 0x7C0000D0U, PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mulld", 0x7C0001D2U, PPF_MODE64 | PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "mulhd", 0x7C000092U, PPF_MODE64 | PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "mulhdu", 0x7C000012U, PPF_MODE64 | PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "divd", 0x7C0003D2U, PPF_MODE64 | PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "divdu", 0x7C000392U, PPF_MODE64 | PPF_RC, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "and", 0x7C000038U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "andc", 0x7C000078U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "or", 0x7C000378U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "xor", 0x7C000278U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "nor", 0x7C0000F8U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "slw", 0x7C000030U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "srw", 0x7C000430U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "sraw", 0x7C000630U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "sld", 0x7C000036U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "srd", 0x7C000436U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "srad", 0x7C000634U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "srawi", 0x7C000670U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_SH5, PPK_NONE, PPK_NONE } },
	{ "sradi", 0x7C000674U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_SH6, PPK_NONE, PPK_NONE } },
	{ "extsb", 0x7C000774U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "extsh", 0x7C000734U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "extsw", 0x7C0007B4U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "lbzx", 0x7C0000AEU, 0, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "lhzx", 0x7C00022EU, 0, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "lhax", 0x7C0002AEU, 0, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "lwzx", 0x7C00002EU, 0, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "stbx", 0x7C0001AEU, 0, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "sthx", 0x7C00032EU, 0, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "stwx", 0x7C00012EU, 0, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "lwarx", 0x7C000028U, 0, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "ldx", 0x7C00002AU, PPF_MODE64, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "stdx", 0x7C00012AU, PPF_MODE64, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "ldarx", 0x7C0000A8U, PPF_MODE64, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "stwcx.", 0x7C00012DU, 0, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "stdcx.", 0x7C0001ADU, PPF_MODE64, { PPK_GPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "lfsx", 0x7C00042EU, 0, { PPK_FPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "lfdx", 0x7C0004AEU, 0, { PPK_FPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "stfsx", 0x7C00052EU, 0, { PPK_FPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "stfdx", 0x7C0005AEU, 0, { PPK_FPR_T, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },
	{ "mfcr", 0x7C000026U, 0, { PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mtcrf", 0x7C000120U, 0, { PPK_FXM, PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mfspr", 0x7C0002A6U, 0, { PPK_GPR_T, PPK_SPR, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mtspr", 0x7C0003A6U, 0, { PPK_SPR, PPK_GPR_T, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "sync", 0x7C0004ACU, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "sync", 0x7C0004ACU, 0, { PPK_SYNC_L, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "isync", 0x4C00012CU, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "tw", 0x7C000008U, 0, { PPK_TO, PPK_GPR_A, PPK_GPR_B, PPK_NONE, PPK_NONE } },

	/* M and MD forms. */
	{ "rlwinm", 0x54000000U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_SH5, PPK_MB5, PPK_ME5 } },
	{ "rlwimi", 0x50000000U, PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_SH5, PPK_MB5, PPK_ME5 } },
	{ "rldicl", 0x78000000U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_SH6, PPK_MB6, PPK_NONE } },
	{ "rldicr", 0x78000004U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_SH6, PPK_ME6, PPK_NONE } },
	{ "rldic", 0x78000008U, PPF_MODE64 | PPF_RC, { PPK_GPR_A, PPK_GPR_T, PPK_SH6, PPK_MB6, PPK_NONE } },

	/* Floating point. */
	{ "fadd", 0xFC00002AU, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_B, PPK_NONE, PPK_NONE } },
	{ "fadds", 0xEC00002AU, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_B, PPK_NONE, PPK_NONE } },
	{ "fsub", 0xFC000028U, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_B, PPK_NONE, PPK_NONE } },
	{ "fsubs", 0xEC000028U, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_B, PPK_NONE, PPK_NONE } },
	{ "fdiv", 0xFC000024U, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_B, PPK_NONE, PPK_NONE } },
	{ "fdivs", 0xEC000024U, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_B, PPK_NONE, PPK_NONE } },
	{ "fmul", 0xFC000032U, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_C, PPK_NONE, PPK_NONE } },
	{ "fmuls", 0xEC000032U, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_C, PPK_NONE, PPK_NONE } },
	{ "fmadd", 0xFC00003AU, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_C, PPK_FPR_B, PPK_NONE } },
	{ "fmsub", 0xFC000038U, PPF_RC, { PPK_FPR_T, PPK_FPR_A, PPK_FPR_C, PPK_FPR_B, PPK_NONE } },
	{ "fneg", 0xFC000050U, PPF_RC, { PPK_FPR_T, PPK_FPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "fabs", 0xFC000210U, PPF_RC, { PPK_FPR_T, PPK_FPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "fmr", 0xFC000090U, PPF_RC, { PPK_FPR_T, PPK_FPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "frsp", 0xFC000018U, PPF_RC, { PPK_FPR_T, PPK_FPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "fctiwz", 0xFC00001EU, PPF_RC, { PPK_FPR_T, PPK_FPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "fctidz", 0xFC00065EU, PPF_MODE64 | PPF_RC, { PPK_FPR_T, PPK_FPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "fcfid", 0xFC00069CU, PPF_MODE64 | PPF_RC, { PPK_FPR_T, PPK_FPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "fcmpu", 0xFC000000U, 0, { PPK_CRF, PPK_FPR_A, PPK_FPR_B, PPK_NONE, PPK_NONE } },
	{ "fcmpo", 0xFC000040U, 0, { PPK_CRF, PPK_FPR_A, PPK_FPR_B, PPK_NONE, PPK_NONE } },
	{ "mffs", 0xFC00048EU, PPF_RC, { PPK_FPR_T, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "mtfsf", 0xFC00058EU, PPF_RC, { PPK_FM, PPK_FPR_B, PPK_NONE, PPK_NONE, PPK_NONE } },

	/* Condition register and branches. */
	{ "creqv", 0x4C000242U, 0, { PPK_CRB_T, PPK_CRB_A, PPK_CRB_B, PPK_NONE, PPK_NONE } },
	{ "crxor", 0x4C000182U, 0, { PPK_CRB_T, PPK_CRB_A, PPK_CRB_B, PPK_NONE, PPK_NONE } },
	{ "crnor", 0x4C000042U, 0, { PPK_CRB_T, PPK_CRB_A, PPK_CRB_B, PPK_NONE, PPK_NONE } },
	{ "cror", 0x4C000382U, 0, { PPK_CRB_T, PPK_CRB_A, PPK_CRB_B, PPK_NONE, PPK_NONE } },
	{ "bclr", 0x4C000020U, 0, { PPK_BO, PPK_BI, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bclrl", 0x4C000021U, 0, { PPK_BO, PPK_BI, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bcctr", 0x4C000420U, 0, { PPK_BO, PPK_BI, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bcctrl", 0x4C000421U, 0, { PPK_BO, PPK_BI, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "b", 0x48000000U, 0, { PPK_LI_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "ba", 0x48000002U, 0, { PPK_LI_ABS, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bl", 0x48000001U, 0, { PPK_LI_REL, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bla", 0x48000003U, 0, { PPK_LI_ABS, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
	{ "bc", 0x40000000U, 0, { PPK_BO, PPK_BI, PPK_BD_REL, PPK_NONE, PPK_NONE } },
	{ "bca", 0x40000002U, 0, { PPK_BO, PPK_BI, PPK_BD_ABS, PPK_NONE, PPK_NONE } },
	{ "bcl", 0x40000001U, 0, { PPK_BO, PPK_BI, PPK_BD_REL, PPK_NONE, PPK_NONE } },
	{ "bcla", 0x40000003U, 0, { PPK_BO, PPK_BI, PPK_BD_ABS, PPK_NONE, PPK_NONE } },
	{ "sc", 0x44000002U, 0, { PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE, PPK_NONE } },
};

static int ppc_expr_is_constant(const struct as_expr *expr);
static int ppc_is_plain_number(const struct ppc_asm_operand *operand);
static uint32_t ppc_type_pair(enum ppc_mode mode, uint32_t type32, uint32_t type64);
static int ppc_names_equal_folded(const char *left, const char *right);
static int ppc_parse_register_name(const char *text, size_t length, enum ppc_operand_kind *kind, unsigned *number);
static unsigned ppc_combine_modifier(unsigned current, unsigned next);
static int ppc_parse_trailing_modifier(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *expr);
static int ppc_parse_argument(struct as_ctx *ctx, struct as_lexer *lex, struct ppc_asm_operand *operand);
static int ppc_is_tls_register(const struct ppc_asm_operand *operand);
static int ppc_insert_tls_register(const struct ppc_asm_operand *operand, enum ppc_mode mode, uint32_t *word, struct ppc_encoded *out, const char **message);
static int ppc_push_fixup(struct ppc_encoded *out, unsigned offset, enum ppc_field field, uint32_t type, const struct as_expr *expr, int pc_relative);
static int ppc_parse_base(struct as_ctx *ctx, struct as_lexer *lex, unsigned *base);
static unsigned ppc_kind_count(const struct ppc_form *form);
static int ppc_shape_matches(enum ppc_kind kind, const struct ppc_asm_operand *operand);
static int ppc_operand_number(const struct ppc_asm_operand *operand, unsigned maximum, unsigned *number, const char **message);
static uint32_t ppc_split6_shift(unsigned value);
static uint32_t ppc_split6_mask(unsigned value);
static int ppc_modifier_value(enum ppc_mode mode, unsigned modifier, int64_t value, int64_t *result, const char **message);
static int ppc_half16_reloc(enum ppc_mode mode, unsigned modifier, int pc_relative, int ds_form, uint32_t *type, const char **message);
static int ppc_add_fixup(struct ppc_encoded *out, unsigned offset, enum ppc_field field, uint32_t type, const struct as_expr *expr, int pc_relative, const char **message);
static int ppc_insert_half16(enum ppc_kind kind, const struct as_expr *expr, enum ppc_mode mode, uint32_t *word, struct ppc_encoded *out, const char **message);
static int ppc_insert_branch(enum ppc_kind kind, const struct ppc_asm_operand *operand, enum ppc_mode mode, uint32_t *word, struct ppc_encoded *out, const char **message);
static int ppc_insert_operand(enum ppc_kind kind, const struct ppc_asm_operand *operand, enum ppc_mode mode, uint32_t *word, struct ppc_encoded *out, const char **message);
static int ppc_encode_form(const struct ppc_asm_inst *inst, enum ppc_mode mode, struct ppc_encoded *out, const char **message, unsigned *form_index, int *record);
static int ppc_extract_operand(enum ppc_kind kind, uint32_t word, struct ppc_asm_operand *operand);
static int ppc_text_append(char *text, size_t size, size_t *used, const char *piece);
static int ppc_text_number(char *text, size_t size, size_t *used, int64_t value);
static int ppc_print_expr(const struct as_expr *expr, int relative, char *text, size_t size, size_t *used);
static int ppc_print_operand(const struct ppc_asm_operand *operand, int relative, char *text, size_t size, size_t *used);
static int ppc_format_word(uint32_t word, enum ppc_mode mode, char *text, size_t size);
static int ppc_format_written(const struct ppc_asm_inst *inst, unsigned form_index, char *text, size_t size);
static int ppc_has_relative_target(const char *mnemonic, unsigned operand_count);

/*
 * Encodes one parsed instruction.
 *
 * The row of the form table whose mnemonic, number of operands and operand
 * shapes fit is used.  An operand a symbol decides is left zero in the word
 * and described by the one fixup.  Returns 0, or -1 with message set.
 */
int
ppc_encode(
	const struct ppc_asm_inst *inst,
	enum ppc_mode mode,
	struct ppc_encoded *out,
	const char **message)
{
	unsigned form_index;
	int record;
	int status;

	/* Encodes with the row the operands select. */
	status = ppc_encode_form(inst, mode, out, message, &form_index, &record);
	if (status != 0)
		return -1;

	/* Succeeded: the word and its fixup are in out. */
	return 0;
}

/*
 * Parses one operand: a register, a CR field, an expression with its
 * modifiers, or a displacement with the base register in parentheses.
 *
 * Registers are written %r0..%r31, %f0..%f31 and %cr0..%cr7 (cr0..cr7 also
 * for a CR field).  Anything else is an expression, which a place that
 * expects a register may read as its number.  Returns 0, or -1 after a
 * diagnostic.
 */
int
ppc_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct ppc_asm_operand *operand)
{
	struct as_token token;
	enum ppc_operand_kind register_kind;
	unsigned number;
	int accepted;
	int status;

	/* Starts from an operand that is nothing yet. */
	memset(operand, 0, sizeof(*operand));

	/* Looks at how the operand begins. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_END) {
		zc_error(as_diag(ctx), as_location(ctx), "expected an operand");
		return -1;
	}

	/* A '%' begins a register. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '%') {
		as_lex_next(lex, &token);
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind != AS_TOK_NAME) {
			zc_error(as_diag(ctx), as_location(ctx), "expected a register name after '%%'");
			return -1;
		}
		status = ppc_parse_register_name(token.text, token.length, &register_kind, &number);
		if (status != 0) {
			zc_error(as_diag(ctx), as_location(ctx), "unknown register");
			return -1;
		}
		operand->kind = register_kind;
		operand->number = number;
		return 0;
	}

	/* A bare cr0..cr7 is a CR field. */
	if (token.kind == AS_TOK_NAME) {
		status = ppc_parse_register_name(token.text, token.length, &register_kind, &number);
		if (status == 0 && register_kind == PPC_OPD_CR) {
			as_lex_next(lex, &token);
			operand->kind = PPC_OPD_CR;
			operand->number = number;
			return 0;
		}
	}

	/* Everything else begins an expression. */
	status = as_parse_expr(ctx, lex, &operand->expr);
	if (status != 0)
		return -1;

	/* A modifier written after the whole expression applies to all of it. */
	status = ppc_parse_trailing_modifier(ctx, lex, &operand->expr);
	if (status != 0)
		return -1;

	/* An expression without '(' after it is an immediate, a target or a register number. */
	accepted = as_lex_accept(lex, '(');
	if (!accepted) {
		operand->kind = PPC_OPD_EXPR;
		return 0;
	}

	/* A name in the parentheses is the thread-local variable of a call (bl f(x@tlsgd)). */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_NAME) {
		status = ppc_parse_argument(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The expression was the displacement of a memory operand: the base register follows. */
	status = ppc_parse_base(ctx, lex, &number);
	if (status != 0)
		return -1;
	operand->kind = PPC_OPD_MEM;
	operand->base = number;

	/* Succeeded: the memory operand is parsed. */
	return 0;
}

/*
 * Writes the canonical text of an instruction.
 *
 * An instruction with no symbol in it is written the way the instruction's
 * word reads: the first extended mnemonic that fits, else the basic one,
 * registers as %r3, immediates in decimal, a relative branch as .+N or .-N,
 * a record form with a '.' after the mnemonic.  An instruction that holds a
 * symbol is written as it was given, the symbol as sym<id>.  Returns 0, or
 * -1 when the instruction cannot be encoded or size is too small.
 */
int
ppc_format_inst(
	const struct ppc_asm_inst *inst,
	enum ppc_mode mode,
	char *text,
	size_t size)
{
	struct ppc_encoded encoded;
	const char *message;
	unsigned form_index;
	int record;
	int status;

	/* Starts with an empty text. */
	if (size == 0)
		return -1;
	text[0] = '\0';

	/* An instruction that cannot be encoded has no text. */
	status = ppc_encode_form(inst, mode, &encoded, &message, &form_index, &record);
	if (status != 0)
		return -1;

	/* A word without a fixup has one canonical text, found from the word; every word an encodable instruction makes is read by a row. */
	if (encoded.fixup_count == 0) {
		status = ppc_format_word(encoded.word, mode, text, size);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A word that holds a symbol is written as given, with the symbol as sym<id>. */
	status = ppc_format_written(inst, form_index, text, size);
	if (status != 0)
		return -1;

	/* Succeeded: the text is complete. */
	return 0;
}

/*
 * Assembles one instruction line in the 32-bit mode.
 */
int
p32_as_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	int status;

	/* The shared reader and encoder do the work. */
	status = ppc_as_instruction_mode(ctx, mnemonic, lex, PPC_MODE_32);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is in the section. */
	return 0;
}

/*
 * Assembles one instruction line in the 64-bit mode.
 */
int
p64_as_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	int status;

	/* The shared reader and encoder do the work. */
	status = ppc_as_instruction_mode(ctx, mnemonic, lex, PPC_MODE_64);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is in the section. */
	return 0;
}

/*
 * Parses, encodes and emits one instruction line.
 *
 * The word is appended big endian.  A target of a relative branch must be a
 * symbol (a plain number has nothing to be relative to in an object file).
 */
int
ppc_as_instruction_mode(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex,
	enum ppc_mode mode)
{
	struct ppc_asm_inst inst;
	struct ppc_encoded encoded;
	struct as_fixup fixup;
	unsigned char bytes[4];
	const char *message;
	uint64_t start;
	unsigned last;
	unsigned index;
	int relative;
	int constant;
	int at_end;
	int accepted;
	int status;

	/* Starts from an instruction with no operands. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = mnemonic;

	/* Reads the operands, separated by commas. */
	at_end = as_lex_at_end(lex);
	while (!at_end) {
		if (inst.operand_count == PPC_MAX_OPERANDS) {
			zc_error(as_diag(ctx), as_location(ctx), "too many operands for '%s'", mnemonic);
			return -1;
		}
		status = ppc_parse_operand(ctx, lex, &inst.op[inst.operand_count]);
		if (status != 0)
			return -1;
		inst.operand_count++;
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/* Refuses anything left after the operands. */
	at_end = as_lex_at_end(lex);
	if (!at_end) {
		zc_error(as_diag(ctx), as_location(ctx), "unexpected text after the operands of '%s'", mnemonic);
		return -1;
	}

	/* The target of a relative branch must be a symbol. */
	relative = ppc_has_relative_target(mnemonic, inst.operand_count);
	if (relative && inst.operand_count != 0) {
		last = inst.operand_count - 1;
		constant = ppc_expr_is_constant(&inst.op[last].expr);
		if (inst.op[last].kind == PPC_OPD_EXPR && constant) {
			zc_error(as_diag(ctx), as_location(ctx), "the target of '%s' must be a symbol", mnemonic);
			return -1;
		}
	}

	/* Encodes the instruction. */
	status = ppc_encode(&inst, mode, &encoded, &message);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "%s: '%s'", message, mnemonic);
		return -1;
	}

	/* Appends the word to the current section, most significant byte first. */
	start = as_offset(ctx);
	ppc_put_be32(bytes, encoded.word);
	as_emit_bytes(ctx, bytes, 4);

	/* Registers the fields that hold a symbol, in the order the encoder gave them. */
	for (index = 0;
	     index < encoded.fixup_count;
	     index++) {
		memset(&fixup, 0, sizeof(fixup));
		fixup.offset = start + encoded.fixups[index].offset;
		fixup.reloc_type = encoded.fixups[index].reloc_type;
		fixup.expr = encoded.fixups[index].expr;
		fixup.pc_relative = encoded.fixups[index].pc_relative;
		fixup.size = 4;
		if (encoded.fixups[index].field == PPC_FIELD_HALF16 || encoded.fixups[index].field == PPC_FIELD_HALF16DS)
			fixup.size = 2;

		/* A half of the difference of two labels is written as a constant when both are in one section, like GNU as. */
		if (fixup.pc_relative && fixup.expr.minus_symbol != 0 && encoded.fixups[index].field == PPC_FIELD_HALF16)
			fixup.flags |= AS_FIXUP_DIFFERENCE;

		/* The linker makes the GOT slot for the symbol, so a label of this object is named itself, not by its section and offset. */
		if (fixup.expr.modifier >= PPC_MOD_GOT && fixup.expr.modifier <= PPC_MOD_GOT_HA)
			fixup.flags |= AS_FIXUP_KEEP_SYMBOL;
		as_add_fixup(ctx, &fixup);
	}

	/* Succeeded: the instruction is in the section. */
	return 0;
}

/*
 * Patches a fixup that resolved inside the object, or keeps it.
 *
 * Branch fields (a same-section distance), halfwords and data words are
 * written big endian after their range is checked.  A constant that reaches
 * a modifier type is cut to the half the type names first.  The types that
 * need the linker (the table and GOT offsets, the PLT call) stay
 * relocations.  The REL16 halves are written only when the assembler folded
 * a difference of two labels of one section into a constant (the fixup
 * carries AS_FIXUP_DIFFERENCE); otherwise they stay relocations.  Returns 0 when patched, 1 when kept, or -1
 * after a diagnostic.
 *
 * Values referenced: the PowerPC and 64-bit PowerPC ELF relocation tables:
 * the value of each type and the shape of its field (word32, doubleword64,
 * half16, half16ds, low24, low14), and the #lo, #hi, #ha, #higher, #highera,
 * #highest and #highesta definitions.
 */
int
ppc_as_apply_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	const char *message;
	enum ppc_field field;
	unsigned size;
	int64_t written;
	int signed_only;
	int status;

	/* Takes the shape of the field each type writes, and what is done to the value first. */
	written = value;
	signed_only = 0;
	switch (fixup->reloc_type) {
	case ZC_R_PPC_ADDR32:
	case ZC_R_PPC_UADDR32:
		field = PPC_FIELD_WORD32;
		size = 4;
		break;

	case ZC_R_PPC_REL32:
		field = PPC_FIELD_WORD32;
		size = 4;
		signed_only = 1;
		break;

	case ZC_R_PPC64_ADDR64:
	case ZC_R_PPC64_UADDR64:
	case ZC_R_PPC64_REL64:
		field = PPC_FIELD_DWORD64;
		size = 8;
		break;

	case ZC_R_PPC_ADDR16:
	case ZC_R_PPC_UADDR16:
		field = PPC_FIELD_HALF16;
		size = 2;
		break;

	case ZC_R_PPC_REL16:
		field = PPC_FIELD_HALF16;
		size = 2;
		signed_only = 1;
		break;

	case ZC_R_PPC_REL16_LO:
	case ZC_R_PPC_ADDR16_LO:
		field = PPC_FIELD_HALF16;
		size = 2;
		written = ppc_lo((uint64_t)value);
		break;

	case ZC_R_PPC_REL16_HI:
	case ZC_R_PPC_ADDR16_HI:
		field = PPC_FIELD_HALF16;
		size = 2;
		written = ppc_hi((uint64_t)value);
		break;

	case ZC_R_PPC_REL16_HA:
	case ZC_R_PPC_ADDR16_HA:
		field = PPC_FIELD_HALF16;
		size = 2;
		written = ppc_ha((uint64_t)value);
		break;

	case ZC_R_PPC64_ADDR16_HIGHER:
		field = PPC_FIELD_HALF16;
		size = 2;
		written = (int64_t)ppc_higher((uint64_t)value);
		break;

	case ZC_R_PPC64_ADDR16_HIGHERA:
		field = PPC_FIELD_HALF16;
		size = 2;
		written = (int64_t)ppc_highera((uint64_t)value);
		break;

	case ZC_R_PPC64_ADDR16_HIGHEST:
		field = PPC_FIELD_HALF16;
		size = 2;
		written = (int64_t)ppc_highest((uint64_t)value);
		break;

	case ZC_R_PPC64_ADDR16_HIGHESTA:
		field = PPC_FIELD_HALF16;
		size = 2;
		written = (int64_t)ppc_highesta((uint64_t)value);
		break;

	case ZC_R_PPC64_ADDR16_DS:
		field = PPC_FIELD_HALF16DS;
		size = 2;
		break;

	case ZC_R_PPC64_ADDR16_LO_DS:
		field = PPC_FIELD_HALF16DS;
		size = 2;
		written = ppc_lo((uint64_t)value);
		break;

	case ZC_R_PPC_REL24:
	case ZC_R_PPC_ADDR24:
		field = PPC_FIELD_LOW24;
		size = 4;
		break;

	case ZC_R_PPC_REL14:
	case ZC_R_PPC_ADDR14:
		field = PPC_FIELD_LOW14;
		size = 4;
		break;

	case ZC_R_PPC_PLTREL24:
		/* Whether the call goes through the PLT is the linker's decision. */
		return 1;

	default:
		/* The remaining types are computed by the linker; a constant cannot be given to them. */
		if (fixup->pc_relative)
			return 1;
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u cannot be resolved by the assembler", (unsigned)fixup->reloc_type);
		return -1;
	}

	/* The field must be the size the type writes. */
	if (fixup->size != size) {
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u does not fit a field of %u bytes", (unsigned)fixup->reloc_type, fixup->size);
		return -1;
	}

	/* A PC-relative halfword or word is a signed distance. */
	if (signed_only) {
		if (size == 2 && (value < -32768 || value > 32767)) {
			zc_error(as_diag(ctx), as_location(ctx), "value %ld does not fit in %u bytes", (long)value, size);
			return -1;
		}
		if (size == 4 && (value < -2147483647 - 1 || value > 2147483647)) {
			zc_error(as_diag(ctx), as_location(ctx), "value %ld does not fit in %u bytes", (long)value, size);
			return -1;
		}
	}

	/* Writes the field, which checks the range and the alignment. */
	message = NULL;
	status = ppc_field_put(place, field, (uint64_t)written, &message);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "%s", message);
		return -1;
	}

	/* Succeeded: the field is written. */
	return 0;
}

/*
 * Maps the name written after '@' to its modifier number, 0 when unknown.
 */
unsigned
ppc_as_modifier(
	const char *name)
{
	const struct ppc_modifier_name *entry;
	int equal;

	/* Looks the name up without regard to case. */
	for (entry = ppc_modifier_names;
	     entry->name != NULL;
	     entry++) {
		equal = ppc_names_equal_folded(name, entry->name);
		if (equal)
			return entry->number;
	}

	/* The target has no such modifier. */
	return 0;
}

/*
 * Handles .abiversion, which says which version of the 64-bit ABI the file follows.
 *
 * Only version 2 exists here: the file's flags word then holds 2.
 *
 * Values referenced: [ELFV2] 3.1 (e_flags holds the ABI version).
 */
static int
ppc_directive_abiversion(
	struct as_ctx *ctx,
	struct as_lexer *lex)
{
	struct as_expr expr;
	int status;

	/* The version is a constant. */
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;
	if (!expr.is_constant) {
		zc_error(as_diag(ctx), as_location(ctx), "the version of .abiversion must be a constant");
		return -1;
	}
	if (expr.value != 2) {
		zc_error(as_diag(ctx), as_location(ctx), "only ABI version 2 is supported");
		return -1;
	}

	/* The object's flags word is the version. */
	ctx->obj->elf_flags = (uint32_t)expr.value;

	/* Succeeded: the directive is handled. */
	return 1;
}

/*
 * Encodes the distance from a function's first instruction to its local entry as bits 5..7 of st_other.
 *
 * The distance is 0 (one entry) or 4, 8, 16, 32 or 64 bytes, coded 0 and 2..6.  Returns the st_other bits, or -1.
 *
 * Values referenced: [ELFV2] 3.4.1 (the local entry point offset in st_other).
 */
static int
ppc_local_entry_bits(
	int64_t offset)
{
	unsigned code;

	/* Looks the distance up. */
	if (offset == 0)
		return 0;
	code = 2;
	while (code <= 6) {
		if (offset == (int64_t)(1U << code))
			return (int)(code << 5);
		code++;
	}

	/* No code stands for this distance. */
	return -1;
}

/*
 * Handles ".localentry symbol, distance": the symbol's local entry point is that many bytes after its start.
 *
 * The distance is a constant, or the difference of two places in one section ("." minus the function's label).
 */
static int
ppc_directive_localentry(
	struct as_ctx *ctx,
	struct as_lexer *lex)
{
	const struct as_symbol *first;
	const struct as_symbol *second;
	struct as_symbol *symbol;
	struct as_token token;
	struct as_expr expr;
	int64_t offset;
	uint32_t id;
	int bits;
	int accepted;
	int status;

	/* The symbol, a comma and the distance. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a symbol name after .localentry");
		return -1;
	}
	id = as_symbol_lookup(ctx, token.text, token.length);
	accepted = as_lex_accept(lex, ',');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ',' after the symbol of .localentry");
		return -1;
	}
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;
	/* Folds the distance: a constant, or two places of one section. */
	offset = expr.value;
	if (!expr.is_constant) {
		if (expr.symbol == 0 || expr.minus_symbol == 0) {
			zc_error(as_diag(ctx), as_location(ctx), "the distance of .localentry must be a constant or a difference of two places");
			return -1;
		}
		first = zc_vec_at(&ctx->symbols, expr.symbol - 1);
		second = zc_vec_at(&ctx->symbols, expr.minus_symbol - 1);
		if (!first->defined || !second->defined || first->section != second->section) {
			zc_error(as_diag(ctx), as_location(ctx), "the distance of .localentry must be a constant or a difference of two places");
			return -1;
		}
		offset += (int64_t)first->value - (int64_t)second->value;
	}

	/* Codes the distance into the symbol's st_other. */
	bits = ppc_local_entry_bits(offset);
	if (bits < 0) {
		zc_error(as_diag(ctx), as_location(ctx), "the local entry of a function must be 0, 4, 8, 16, 32 or 64 bytes after its start");
		return -1;
	}
	symbol = zc_vec_at(&ctx->symbols, id - 1);
	symbol->other = (unsigned char)bits;

	/* Succeeded: the directive is handled. */
	return 1;
}

/*
 * Handles .machine, which names a processor and changes nothing here, and for the 64-bit
 * target .abiversion and .localentry.
 */
int
ppc_as_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	const struct zc_target *target;
	struct as_token token;
	int different;
	int status;

	/* The directives of the 64-bit ABI belong to that target only. */
	target = as_target(ctx);
	if (target->arch == ZC_ARCH_PPC64) {
		different = strcmp(name, "abiversion");
		if (different == 0)
			return ppc_directive_abiversion(ctx, lex);
		different = strcmp(name, "localentry");
		if (different == 0)
			return ppc_directive_localentry(ctx, lex);
	}

	/* Otherwise only .machine is this target's directive. */
	different = strcmp(name, "machine");
	if (different != 0)
		return 0;

	/* The processor name (a word or a string) is read and dropped: the encoder accepts every instruction of the mode. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_END) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a processor name after .machine");
		return -1;
	}
	while (status == 0 && token.kind != AS_TOK_END)
		status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;

	/* Succeeded: the directive is handled. */
	return 1;
}

/*
 * Returns the relocation of a data directive in the 32-bit mode, 0 when none exists.
 *
 * Values referenced: the PowerPC ELF relocation table (R_PPC_ADDR32, ADDR16,
 * ADDR16_LO, ADDR16_HI, ADDR16_HA, REL32, REL16).
 */
uint32_t
p32_as_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	/* A PC-relative field takes no modifier. */
	if (pc_relative) {
		if (modifier != 0)
			return 0;
		if (size == 4)
			return ZC_R_PPC_REL32;
		if (size == 2)
			return ZC_R_PPC_REL16;
		return 0;
	}

	/* A halfword takes the half modifiers. */
	if (size == 2) {
		if (modifier == 0)
			return ZC_R_PPC_ADDR16;
		if (modifier == PPC_MOD_L)
			return ZC_R_PPC_ADDR16_LO;
		if (modifier == PPC_MOD_H)
			return ZC_R_PPC_ADDR16_HI;
		if (modifier == PPC_MOD_HA)
			return ZC_R_PPC_ADDR16_HA;
		return 0;
	}

	/* A word is an address. */
	if (size == 4 && modifier == 0)
		return ZC_R_PPC_ADDR32;

	/* No other size or modifier has a relocation. */
	return 0;
}

/*
 * Returns the relocation of a data directive in the 64-bit mode, 0 when none exists.
 *
 * Values referenced: the 64-bit PowerPC ELF relocation table (R_PPC64_ADDR64,
 * ADDR32, ADDR16 and the half types, REL64, REL32, REL16).
 */
uint32_t
p64_as_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	/* A PC-relative field takes no modifier. */
	if (pc_relative) {
		if (modifier != 0)
			return 0;
		if (size == 8)
			return ZC_R_PPC64_REL64;
		if (size == 4)
			return ZC_R_PPC64_REL32;
		if (size == 2)
			return ZC_R_PPC64_REL16;
		return 0;
	}

	/* A halfword takes the half modifiers. */
	if (size == 2) {
		if (modifier == 0)
			return ZC_R_PPC64_ADDR16;
		if (modifier == PPC_MOD_L)
			return ZC_R_PPC64_ADDR16_LO;
		if (modifier == PPC_MOD_H)
			return ZC_R_PPC64_ADDR16_HI;
		if (modifier == PPC_MOD_HA)
			return ZC_R_PPC64_ADDR16_HA;
		if (modifier == PPC_MOD_HIGHER)
			return ZC_R_PPC64_ADDR16_HIGHER;
		if (modifier == PPC_MOD_HIGHERA)
			return ZC_R_PPC64_ADDR16_HIGHERA;
		if (modifier == PPC_MOD_HIGHEST)
			return ZC_R_PPC64_ADDR16_HIGHEST;
		if (modifier == PPC_MOD_HIGHESTA)
			return ZC_R_PPC64_ADDR16_HIGHESTA;
		return 0;
	}

	/* Words and doublewords are addresses. */
	if (modifier == 0) {
		if (size == 4)
			return ZC_R_PPC64_ADDR32;
		if (size == 8)
			return ZC_R_PPC64_ADDR64;
	}

	/* No other size or modifier has a relocation. */
	return 0;
}

/*
 * Fills size bytes of padding with the trap word, big endian: 0, or -1 when size is not a multiple of 4.
 */
int
ppc_as_fill_code(
	unsigned char *out,
	size_t size)
{
	size_t offset;

	/* Whole words only. */
	if ((size % 4) != 0)
		return -1;

	/* Writes one trap word after another. */
	for (offset = 0;
	     offset < size;
	     offset += 4)
		ppc_put_be32(out + offset, PPC_TRAP_WORD);

	/* Succeeded: the padding is filled. */
	return 0;
}

/*
 * The assembler part of the 32-bit PowerPC.
 */
/* Tells whether a 32-bit PowerPC relocation type requires its target symbol to have type STT_TLS. */
static int
p32_as_is_tls_reloc(
	uint32_t type)
{
	/* TLS relocations on ppc32 (marks the TLS symbol, never __tls_get_addr). */
	switch (type) {
	case ZC_R_PPC_TLS:
	case ZC_R_PPC_DTPMOD32:
	case ZC_R_PPC_TPREL16:
	case ZC_R_PPC_TPREL16_LO:
	case ZC_R_PPC_TPREL16_HI:
	case ZC_R_PPC_TPREL16_HA:
	case ZC_R_PPC_TPREL32:
	case ZC_R_PPC_DTPREL16:
	case ZC_R_PPC_DTPREL16_LO:
	case ZC_R_PPC_DTPREL16_HI:
	case ZC_R_PPC_DTPREL16_HA:
	case ZC_R_PPC_DTPREL32:
	case ZC_R_PPC_GOT_TLSGD16:
	case ZC_R_PPC_GOT_TLSGD16_LO:
	case ZC_R_PPC_GOT_TLSGD16_HI:
	case ZC_R_PPC_GOT_TLSGD16_HA:
	case ZC_R_PPC_GOT_TLSLD16:
	case ZC_R_PPC_GOT_TLSLD16_LO:
	case ZC_R_PPC_GOT_TLSLD16_HI:
	case ZC_R_PPC_GOT_TLSLD16_HA:
	case ZC_R_PPC_GOT_TPREL16:
	case ZC_R_PPC_GOT_TPREL16_LO:
	case ZC_R_PPC_GOT_TPREL16_HI:
	case ZC_R_PPC_GOT_TPREL16_HA:
	case ZC_R_PPC_TLSGD:
	case ZC_R_PPC_TLSLD:
		return 1;
	default:
		return 0;
	}
}

/* Tells whether a 64-bit PowerPC relocation type requires its target symbol to have type STT_TLS. */
static int
p64_as_is_tls_reloc(
	uint32_t type)
{
	/* TLS relocations on ppc64 (marks the TLS symbol, never __tls_get_addr). */
	switch (type) {
	case ZC_R_PPC64_TLS:
	case ZC_R_PPC64_DTPMOD64:
	case ZC_R_PPC64_TPREL16:
	case ZC_R_PPC64_TPREL16_LO:
	case ZC_R_PPC64_TPREL16_HI:
	case ZC_R_PPC64_TPREL16_HA:
	case ZC_R_PPC64_TPREL64:
	case ZC_R_PPC64_DTPREL16:
	case ZC_R_PPC64_DTPREL16_LO:
	case ZC_R_PPC64_DTPREL16_HI:
	case ZC_R_PPC64_DTPREL16_HA:
	case ZC_R_PPC64_DTPREL64:
	case ZC_R_PPC64_GOT_TLSGD16:
	case ZC_R_PPC64_GOT_TLSGD16_LO:
	case ZC_R_PPC64_GOT_TLSGD16_HI:
	case ZC_R_PPC64_GOT_TLSGD16_HA:
	case ZC_R_PPC64_GOT_TLSLD16:
	case ZC_R_PPC64_GOT_TLSLD16_LO:
	case ZC_R_PPC64_GOT_TLSLD16_HI:
	case ZC_R_PPC64_GOT_TLSLD16_HA:
	case ZC_R_PPC64_GOT_TPREL16_DS:
	case ZC_R_PPC64_GOT_TPREL16_LO_DS:
	case ZC_R_PPC64_GOT_TPREL16_HI:
	case ZC_R_PPC64_GOT_TPREL16_HA:
	case ZC_R_PPC64_GOT_DTPREL16_DS:
	case ZC_R_PPC64_GOT_DTPREL16_LO_DS:
	case ZC_R_PPC64_GOT_DTPREL16_HI:
	case ZC_R_PPC64_GOT_DTPREL16_HA:
	case ZC_R_PPC64_TPREL16_DS:
	case ZC_R_PPC64_TPREL16_LO_DS:
	case ZC_R_PPC64_TPREL16_HIGHER:
	case ZC_R_PPC64_TPREL16_HIGHERA:
	case ZC_R_PPC64_TPREL16_HIGHEST:
	case ZC_R_PPC64_TPREL16_HIGHESTA:
	case ZC_R_PPC64_DTPREL16_DS:
	case ZC_R_PPC64_DTPREL16_LO_DS:
	case ZC_R_PPC64_DTPREL16_HIGHER:
	case ZC_R_PPC64_DTPREL16_HIGHERA:
	case ZC_R_PPC64_DTPREL16_HIGHEST:
	case ZC_R_PPC64_DTPREL16_HIGHESTA:
	case ZC_R_PPC64_TLSGD:
	case ZC_R_PPC64_TLSLD:
	case ZC_R_PPC64_TPREL16_HIGH:
	case ZC_R_PPC64_TPREL16_HIGHA:
	case ZC_R_PPC64_DTPREL16_HIGH:
	case ZC_R_PPC64_DTPREL16_HIGHA:
	case ZC_R_PPC64_TPREL34:
	case ZC_R_PPC64_DTPREL34:
	case ZC_R_PPC64_GOT_TLSGD_PCREL34:
	case ZC_R_PPC64_GOT_TLSLD_PCREL34:
	case ZC_R_PPC64_GOT_TPREL_PCREL34:
	case ZC_R_PPC64_GOT_DTPREL_PCREL34:
		return 1;
	default:
		return 0;
	}
}

const struct as_target_ops p32_as_target_ops = {
	&zc_target_ppc32,
	"#",
	p32_as_instruction,
	ppc_as_apply_fixup,
	ppc_as_modifier,
	ppc_as_directive,
	p32_as_data_reloc,
	ppc_as_fill_code,
	0,
	NULL,
	p32_as_is_tls_reloc
};

/*
 * The assembler part of the 64-bit PowerPC.
 */
const struct as_target_ops p64_as_target_ops = {
	&zc_target_ppc64,
	"#",
	p64_as_instruction,
	ppc_as_apply_fixup,
	ppc_as_modifier,
	ppc_as_directive,
	p64_as_data_reloc,
	ppc_as_fill_code,
	0,
	NULL,
	p64_as_is_tls_reloc
};

/*
 * Tells whether an expression is a plain number: no symbol in it.
 */
static int
ppc_expr_is_constant(
	const struct as_expr *expr)
{
	/* A symbol, or a symbol subtracted, makes the value known only later. */
	if (expr->symbol != 0)
		return 0;
	if (expr->minus_symbol != 0)
		return 0;

	/* Only a number is left. */
	return 1;
}

/*
 * Tells whether an operand is a number with no modifier, which a place that expects a register or a small field accepts.
 */
static int
ppc_is_plain_number(
	const struct ppc_asm_operand *operand)
{
	int constant;

	/* Only an expression can be a number. */
	if (operand->kind != PPC_OPD_EXPR)
		return 0;

	/* A modifier or a symbol makes it more than a number. */
	if (operand->expr.modifier != 0)
		return 0;
	constant = ppc_expr_is_constant(&operand->expr);
	if (!constant)
		return 0;

	/* A plain number. */
	return 1;
}

/*
 * Picks the relocation type of the mode: the 32-bit or the 64-bit number of the same relocation.
 */
static uint32_t
ppc_type_pair(
	enum ppc_mode mode,
	uint32_t type32,
	uint32_t type64)
{
	/* The two tables number most of the half-word and branch types alike, but not all. */
	if (mode == PPC_MODE_32)
		return type32;
	return type64;
}

/*
 * Compares two names without regard to case.
 */
static int
ppc_names_equal_folded(
	const char *left,
	const char *right)
{
	unsigned char left_char;
	unsigned char right_char;

	/* Walks both names together. */
	while (*left != '\0' && *right != '\0') {
		left_char = (unsigned char)*left;
		right_char = (unsigned char)*right;
		if (left_char >= 'A' && left_char <= 'Z')
			left_char = (unsigned char)(left_char - 'A' + 'a');
		if (right_char >= 'A' && right_char <= 'Z')
			right_char = (unsigned char)(right_char - 'A' + 'a');
		if (left_char != right_char)
			return 0;
		left++;
		right++;
	}

	/* They are equal when both ended together. */
	if (*left != *right)
		return 0;
	return 1;
}

/*
 * Reads a register name written after the '%': rN, fN or crN.
 *
 * Returns 0 with the kind and the number, or -1 when the text is no register.
 */
static int
ppc_parse_register_name(
	const char *text,
	size_t length,
	enum ppc_operand_kind *kind,
	unsigned *number)
{
	size_t first;
	size_t index;
	unsigned value;

	/* The letters that name the register file. */
	if (length >= 2 && text[0] == 'r') {
		*kind = PPC_OPD_GPR;
		first = 1;
	} else if (length >= 2 && text[0] == 'f') {
		*kind = PPC_OPD_FPR;
		first = 1;
	} else if (length >= 3 && text[0] == 'c' && text[1] == 'r') {
		*kind = PPC_OPD_CR;
		first = 2;
	} else {
		return -1;
	}

	/* One or two digits, with no leading zero. */
	if (length - first > 2)
		return -1;
	if (length - first == 2 && text[first] == '0')
		return -1;
	value = 0;
	for (index = first;
	     index < length;
	     index++) {
		if (text[index] < '0' || text[index] > '9')
			return -1;
		value = value * 10 + (unsigned)(text[index] - '0');
	}

	/* The register files have 32 registers, the CR has 8 fields. */
	if (*kind == PPC_OPD_CR && value > 7)
		return -1;
	if (value > 31)
		return -1;

	/* Succeeded: the register. */
	*number = value;
	return 0;
}

/*
 * Joins a modifier to the one before it: got and toc take a half (l, h, ha), got takes tprel and tlsgd, and those take l and ha.
 * Returns the number of the combination, or 0 when it is not defined.
 *
 * Values referenced: [ELFV2] 3.5.5 and 3.7.3 (the relocation specifiers @got@tprel, @got@tlsgd and their @l, @ha halves).
 */
static unsigned
ppc_combine_modifier(
	unsigned current,
	unsigned next)
{
	/* The table and GOT offsets take a half. */
	if (current == PPC_MOD_GOT) {
		if (next == PPC_MOD_L)
			return PPC_MOD_GOT_L;
		if (next == PPC_MOD_H)
			return PPC_MOD_GOT_H;
		if (next == PPC_MOD_HA)
			return PPC_MOD_GOT_HA;
		if (next == PPC_MOD_TPREL)
			return PPC_MOD_GOT_TPREL;
		if (next == PPC_MOD_TLSGD)
			return PPC_MOD_GOT_TLSGD;
		return 0;
	}
	if (current == PPC_MOD_TOC) {
		if (next == PPC_MOD_L)
			return PPC_MOD_TOC_L;
		if (next == PPC_MOD_H)
			return PPC_MOD_TOC_H;
		if (next == PPC_MOD_HA)
			return PPC_MOD_TOC_HA;
		return 0;
	}

	/* The thread-pointer offset takes a half. */
	if (current == PPC_MOD_TPREL) {
		if (next == PPC_MOD_L)
			return PPC_MOD_TPREL_L;
		if (next == PPC_MOD_H)
			return PPC_MOD_TPREL_H;
		if (next == PPC_MOD_HA)
			return PPC_MOD_TPREL_HA;
		return 0;
	}

	/* The GOT entries of the thread-local models take the low half and the adjusted high half. */
	if (current == PPC_MOD_GOT_TPREL) {
		if (next == PPC_MOD_L)
			return PPC_MOD_GOT_TPREL_L;
		if (next == PPC_MOD_HA)
			return PPC_MOD_GOT_TPREL_HA;
		return 0;
	}
	if (current == PPC_MOD_GOT_TLSGD) {
		if (next == PPC_MOD_L)
			return PPC_MOD_GOT_TLSGD_L;
		if (next == PPC_MOD_HA)
			return PPC_MOD_GOT_TLSGD_HA;
		return 0;
	}

	/* No other modifier takes a second one. */
	return 0;
}

/*
 * Reads the thread-local variable after a call target, "(x@tlsgd)", with the closing parenthesis and an optional "@plt" of the target: 0, or -1 after a diagnostic.
 *
 * The opening parenthesis was read.  The operand stays an expression (the call target) with the variable in its argument.
 *
 * Values referenced: [ELFV2] 3.7.3.1 Table 3.3 (bl __tls_get_addr(x@tlsgd)).
 */
static int
ppc_parse_argument(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct ppc_asm_operand *operand)
{
	int accepted;
	int status;

	/* The variable is a symbol with the @tlsgd modifier. */
	status = as_parse_expr(ctx, lex, &operand->argument);
	if (status != 0)
		return -1;
	status = ppc_parse_trailing_modifier(ctx, lex, &operand->argument);
	if (status != 0)
		return -1;
	if (operand->argument.symbol == 0 || operand->argument.modifier != PPC_MOD_TLSGD) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a symbol with @tlsgd in the parentheses");
		return -1;
	}

	/* The closing parenthesis ends the argument. */
	accepted = as_lex_accept(lex, ')');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ')' after the symbol");
		return -1;
	}

	/* The call target may say @plt after the argument. */
	status = ppc_parse_trailing_modifier(ctx, lex, &operand->expr);
	if (status != 0)
		return -1;

	/* Succeeded: the target and its argument. */
	operand->kind = PPC_OPD_EXPR;
	operand->has_argument = 1;
	return 0;
}

/*
 * Reads the modifiers written after an expression ("(sym-1b)@ha", "sym@got@l"): 0, or -1 after a diagnostic.
 *
 * A first modifier the core read after a symbol may be completed here: got and toc take a second one (l, h, ha).
 */
static int
ppc_parse_trailing_modifier(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *expr)
{
	struct as_token token;
	char name[24];
	unsigned modifier;
	unsigned current;
	unsigned combined;
	int accepted;
	int status;

	/* Reads each '@name' that follows. */
	accepted = as_lex_accept(lex, '@');
	while (accepted) {
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind != AS_TOK_NAME || token.length >= sizeof(name)) {
			zc_error(as_diag(ctx), as_location(ctx), "expected a modifier name after '@'");
			return -1;
		}
		memcpy(name, token.text, token.length);
		name[token.length] = '\0';
		modifier = ppc_as_modifier(name);
		if (modifier == 0) {
			zc_error(as_diag(ctx), as_location(ctx), "unknown modifier '@%s'", name);
			return -1;
		}

		/* The first modifier is taken as it is; the others join it where the combination is defined (got@l, got@tprel@ha). */
		current = expr->modifier;
		if (current == 0) {
			expr->modifier = modifier;
		} else {
			combined = ppc_combine_modifier(current, modifier);
			if (combined == 0) {
				zc_error(as_diag(ctx), as_location(ctx), "this combination of modifiers is not defined");
				return -1;
			}
			expr->modifier = combined;
		}
		accepted = as_lex_accept(lex, '@');
	}

	/* Succeeded: the expression carries its modifier. */
	return 0;
}

/*
 * Reads the base register of a memory operand and the closing parenthesis: 0, or -1 after a diagnostic.
 */
static int
ppc_parse_base(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	unsigned *base)
{
	struct as_token token;
	enum ppc_operand_kind register_kind;
	unsigned number;
	int accepted;
	int status;

	/* The base is a register or a number. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_PUNCT && token.punct == '%') {
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind != AS_TOK_NAME) {
			zc_error(as_diag(ctx), as_location(ctx), "expected a register name after '%%'");
			return -1;
		}
		status = ppc_parse_register_name(token.text, token.length, &register_kind, &number);
		if (status != 0 || register_kind != PPC_OPD_GPR) {
			zc_error(as_diag(ctx), as_location(ctx), "the base of a memory operand must be a general register");
			return -1;
		}
	} else if (token.kind == AS_TOK_NUMBER && token.number <= 31) {
		number = (unsigned)token.number;
	} else {
		zc_error(as_diag(ctx), as_location(ctx), "expected a base register");
		return -1;
	}

	/* The closing parenthesis ends the operand. */
	accepted = as_lex_accept(lex, ')');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ')' after the base register");
		return -1;
	}

	/* Succeeded: the base register. */
	*base = number;
	return 0;
}

/*
 * Counts the operands a row takes.
 */
static unsigned
ppc_kind_count(
	const struct ppc_form *form)
{
	unsigned count;

	/* The kinds end at the first PPK_NONE. */
	count = 0;
	while (count < PPC_MAX_OPERANDS && form->kinds[count] != PPK_NONE)
		count++;

	/* The number of operands. */
	return count;
}

/*
 * Tells whether an operand is "sym@tls": a symbol with no offset, which stands for the thread pointer register.
 */
static int
ppc_is_tls_register(
	const struct ppc_asm_operand *operand)
{
	/* Only an expression can be one. */
	if (operand->kind != PPC_OPD_EXPR)
		return 0;

	/* A bare symbol with the modifier. */
	if (operand->expr.modifier != PPC_MOD_TLS)
		return 0;
	if (operand->expr.symbol == 0 || operand->expr.minus_symbol != 0 || operand->expr.value != 0)
		return 0;
	if (operand->has_argument)
		return 0;

	/* Succeeded: the thread pointer. */
	return 1;
}

/*
 * Puts the thread pointer register (r13 in the 64-bit mode, r2 in the 32-bit mode) in the field of rB and leaves the marker relocation: 0, or -1 with message set.
 *
 * Values referenced: [ELFV2] 3.7.3.3 (x@tls tells the assembler to use the r13 form and tags the instruction with R_PPC64_TLS) and [PPC32ABI] TLS (r2, R_PPC_TLS).
 */
static int
ppc_insert_tls_register(
	const struct ppc_asm_operand *operand,
	enum ppc_mode mode,
	uint32_t *word,
	struct ppc_encoded *out,
	const char **message)
{
	uint32_t type;
	uint32_t number;
	int status;

	/* The register of the thread pointer of the mode. */
	if (mode == PPC_MODE_64)
		number = 13;
	else
		number = 2;
	*word |= number << 11;

	/* The marker is at the instruction and writes nothing. */
	type = ppc_type_pair(mode, ZC_R_PPC_TLS, ZC_R_PPC64_TLS);
	status = ppc_add_fixup(out, 0, PPC_FIELD_NONE, type, &operand->expr, 0, message);
	if (status != 0)
		return -1;

	/* Succeeded: the register and the marker. */
	return 0;
}

/*
 * Tells whether a parsed operand is the sort of operand a kind takes (its value is checked later).
 */
static int
ppc_shape_matches(
	enum ppc_kind kind,
	const struct ppc_asm_operand *operand)
{
	int number;

	/* The second source of an add or an indexed access may be written sym@tls for the thread pointer. */
	if (kind == PPK_GPR_B && ppc_is_tls_register(operand))
		return 1;

	/* Registers are written as registers, and a place that wants one also takes its number. */
	number = ppc_is_plain_number(operand);
	switch (kind) {
	case PPK_GPR_T:
	case PPK_GPR_A:
	case PPK_GPR_B:
	case PPK_GPR_S_B:
		if (operand->kind == PPC_OPD_GPR)
			return 1;
		return number;

	case PPK_FPR_T:
	case PPK_FPR_A:
	case PPK_FPR_B:
	case PPK_FPR_C:
		if (operand->kind == PPC_OPD_FPR)
			return 1;
		return number;

	case PPK_CRF:
	case PPK_CRF_BI:
		if (operand->kind == PPC_OPD_CR)
			return 1;
		return number;

	case PPK_SI:
	case PPK_SIH:
	case PPK_SI_NEG:
	case PPK_UI:
	case PPK_LI_REL:
	case PPK_LI_ABS:
	case PPK_BD_REL:
	case PPK_BD_ABS:
		/* An expression, which may hold a symbol or a modifier. */
		if (operand->kind == PPC_OPD_EXPR)
			return 1;
		return 0;

	case PPK_MEM_D:
	case PPK_MEM_DS:
		if (operand->kind == PPC_OPD_MEM)
			return 1;
		return 0;

	case PPK_NONE:
		return 0;

	default:
		break;
	}

	/* Every other kind is a small number. */
	return number;
}

/*
 * Reads the number an operand stands for: a register's number or the value of a plain number.
 *
 * Returns 0, or -1 with message set when it is above the maximum or negative.
 */
static int
ppc_operand_number(
	const struct ppc_asm_operand *operand,
	unsigned maximum,
	unsigned *number,
	const char **message)
{
	int64_t value;

	/* A register or a CR field carries its number. */
	if (operand->kind == PPC_OPD_GPR || operand->kind == PPC_OPD_FPR || operand->kind == PPC_OPD_CR) {
		value = (int64_t)operand->number;
	} else {
		value = operand->expr.value;
	}

	/* The number must fit the field. */
	if (value < 0 || value > (int64_t)maximum) {
		*message = "operand out of range";
		return -1;
	}

	/* Succeeded: the number. */
	*number = (unsigned)value;
	return 0;
}

/*
 * Places a 6-bit shift amount of the MD and XS forms: bits 16..20 hold its low five bits and bit 30 the high one.
 */
static uint32_t
ppc_split6_shift(
	unsigned value)
{
	/* The low five bits at bit 16, the sixth at bit 30. */
	return ((uint32_t)(value & 31U) << 11) | ((uint32_t)(value >> 5) << 1);
}

/*
 * Places a 6-bit mask boundary of the MD forms: bits 21..26 hold the low five bits first, then the high one.
 */
static uint32_t
ppc_split6_mask(
	unsigned value)
{
	/* The low five bits at bit 21, the sixth at bit 26. */
	return ((uint32_t)(value & 31U) << 6) | ((uint32_t)(value >> 5) << 5);
}

/*
 * Cuts a constant to the half a modifier names: 0, or -1 with message set.
 *
 * Values referenced: the #lo, #hi, #ha, #higher, #highera, #highest and
 * #highesta definitions of the 64-bit PowerPC ELF specification.
 */
static int
ppc_modifier_value(
	enum ppc_mode mode,
	unsigned modifier,
	int64_t value,
	int64_t *result,
	const char **message)
{
	uint64_t address;
	int64_t cut;

	/* The 16-bit half the modifier names. */
	switch (modifier) {
	case PPC_MOD_L:
		*result = ppc_lo((uint64_t)value);
		return 0;

	case PPC_MOD_H:
	case PPC_MOD_HA:
		/* An address of the 32-bit mode wraps at 32 bits, so its halves are 16-bit numbers. */
		address = (uint64_t)value;
		if (mode == PPC_MODE_32)
			address &= 0xFFFFFFFFU;
		if (modifier == PPC_MOD_H)
			cut = ppc_hi(address);
		else
			cut = ppc_ha(address);
		if (mode == PPC_MODE_32)
			cut &= 0xFFFF;
		if (cut < -32768 || cut > 65535) {
			*message = "value out of range for the modifier";
			return -1;
		}
		*result = cut;
		return 0;

	case PPC_MOD_HIGHER:
	case PPC_MOD_HIGHERA:
	case PPC_MOD_HIGHEST:
	case PPC_MOD_HIGHESTA:
		if (mode == PPC_MODE_32) {
			*message = "the modifier needs the 64-bit mode";
			return -1;
		}
		if (modifier == PPC_MOD_HIGHER)
			*result = (int64_t)ppc_higher((uint64_t)value);
		else if (modifier == PPC_MOD_HIGHERA)
			*result = (int64_t)ppc_highera((uint64_t)value);
		else if (modifier == PPC_MOD_HIGHEST)
			*result = (int64_t)ppc_highest((uint64_t)value);
		else
			*result = (int64_t)ppc_highesta((uint64_t)value);
		return 0;

	default:
		break;
	}

	/* The table, GOT and PLT modifiers name a place the linker lays out. */
	*message = "the modifier needs a symbol";
	return -1;
}

/*
 * Chooses the relocation type of a 16-bit field: 0, or -1 with message set.
 *
 * A difference of two labels is the PC-relative REL16 family.  Otherwise the
 * modifier picks the half and the table it is relative to; the DS form has
 * its own types for the ones that can reach it.
 *
 * Values referenced: [PPC32ABI] 4.13.5 Table 4-9 and [ELFV2] 3.5.3 Table 3.2
 * (ADDR16, ADDR16_LO, _HI, _HA, _HIGHER..., GOT16 and its halves, TOC16 and
 * its halves, REL16 and its halves, and the _DS types).
 */
static int
ppc_half16_reloc(
	enum ppc_mode mode,
	unsigned modifier,
	int pc_relative,
	int ds_form,
	uint32_t *type,
	const char **message)
{
	int mode64;

	/* A difference of labels is relative to the place of the field. */
	if (pc_relative) {
		if (ds_form) {
			*message = "a difference of labels does not fit a DS-form field";
			return -1;
		}
		switch (modifier) {
		case 0:
			*type = ppc_type_pair(mode, ZC_R_PPC_REL16, ZC_R_PPC64_REL16);
			return 0;
		case PPC_MOD_L:
			*type = ppc_type_pair(mode, ZC_R_PPC_REL16_LO, ZC_R_PPC64_REL16_LO);
			return 0;
		case PPC_MOD_H:
			*type = ppc_type_pair(mode, ZC_R_PPC_REL16_HI, ZC_R_PPC64_REL16_HI);
			return 0;
		case PPC_MOD_HA:
			*type = ppc_type_pair(mode, ZC_R_PPC_REL16_HA, ZC_R_PPC64_REL16_HA);
			return 0;
		default:
			*message = "the modifier does not apply to a difference of labels";
			return -1;
		}
	}

	/* The modifier picks the type. */
	mode64 = (mode == PPC_MODE_64);
	switch (modifier) {
	case 0:
		if (ds_form)
			*type = ZC_R_PPC64_ADDR16_DS;
		else
			*type = ppc_type_pair(mode, ZC_R_PPC_ADDR16, ZC_R_PPC64_ADDR16);
		return 0;

	case PPC_MOD_L:
		if (ds_form)
			*type = ZC_R_PPC64_ADDR16_LO_DS;
		else
			*type = ppc_type_pair(mode, ZC_R_PPC_ADDR16_LO, ZC_R_PPC64_ADDR16_LO);
		return 0;

	case PPC_MOD_H:
		*type = ppc_type_pair(mode, ZC_R_PPC_ADDR16_HI, ZC_R_PPC64_ADDR16_HI);
		break;

	case PPC_MOD_HA:
		*type = ppc_type_pair(mode, ZC_R_PPC_ADDR16_HA, ZC_R_PPC64_ADDR16_HA);
		break;

	case PPC_MOD_HIGHER:
		*type = ZC_R_PPC64_ADDR16_HIGHER;
		break;

	case PPC_MOD_HIGHERA:
		*type = ZC_R_PPC64_ADDR16_HIGHERA;
		break;

	case PPC_MOD_HIGHEST:
		*type = ZC_R_PPC64_ADDR16_HIGHEST;
		break;

	case PPC_MOD_HIGHESTA:
		*type = ZC_R_PPC64_ADDR16_HIGHESTA;
		break;

	case PPC_MOD_GOT:
		if (ds_form)
			*type = ZC_R_PPC64_GOT16_DS;
		else
			*type = ppc_type_pair(mode, ZC_R_PPC_GOT16, ZC_R_PPC64_GOT16);
		return 0;

	case PPC_MOD_GOT_L:
		if (ds_form)
			*type = ZC_R_PPC64_GOT16_LO_DS;
		else
			*type = ppc_type_pair(mode, ZC_R_PPC_GOT16_LO, ZC_R_PPC64_GOT16_LO);
		return 0;

	case PPC_MOD_GOT_H:
		*type = ppc_type_pair(mode, ZC_R_PPC_GOT16_HI, ZC_R_PPC64_GOT16_HI);
		break;

	case PPC_MOD_GOT_HA:
		*type = ppc_type_pair(mode, ZC_R_PPC_GOT16_HA, ZC_R_PPC64_GOT16_HA);
		break;

	case PPC_MOD_TOC:
		if (!mode64) {
			*message = "the modifier needs the 64-bit mode";
			return -1;
		}
		if (ds_form)
			*type = ZC_R_PPC64_TOC16_DS;
		else
			*type = ZC_R_PPC64_TOC16;
		return 0;

	case PPC_MOD_TOC_L:
		if (!mode64) {
			*message = "the modifier needs the 64-bit mode";
			return -1;
		}
		if (ds_form)
			*type = ZC_R_PPC64_TOC16_LO_DS;
		else
			*type = ZC_R_PPC64_TOC16_LO;
		return 0;

	case PPC_MOD_TOC_H:
		if (!mode64) {
			*message = "the modifier needs the 64-bit mode";
			return -1;
		}
		*type = ZC_R_PPC64_TOC16_HI;
		break;

	case PPC_MOD_TOC_HA:
		if (!mode64) {
			*message = "the modifier needs the 64-bit mode";
			return -1;
		}
		*type = ZC_R_PPC64_TOC16_HA;
		break;

	case PPC_MOD_TPREL:
		if (ds_form)
			*type = ZC_R_PPC64_TPREL16_DS;
		else
			*type = ppc_type_pair(mode, ZC_R_PPC_TPREL16, ZC_R_PPC64_TPREL16);
		return 0;

	case PPC_MOD_TPREL_L:
		if (ds_form)
			*type = ZC_R_PPC64_TPREL16_LO_DS;
		else
			*type = ppc_type_pair(mode, ZC_R_PPC_TPREL16_LO, ZC_R_PPC64_TPREL16_LO);
		return 0;

	case PPC_MOD_TPREL_H:
		*type = ppc_type_pair(mode, ZC_R_PPC_TPREL16_HI, ZC_R_PPC64_TPREL16_HI);
		break;

	case PPC_MOD_TPREL_HA:
		*type = ppc_type_pair(mode, ZC_R_PPC_TPREL16_HA, ZC_R_PPC64_TPREL16_HA);
		break;

	case PPC_MOD_GOT_TPREL:
		/* The 64-bit mode has the DS type only. */
		if (ds_form)
			*type = ZC_R_PPC64_GOT_TPREL16_DS;
		else if (mode64) {
			*message = "the modifier needs a DS-form field in the 64-bit mode";
			return -1;
		} else
			*type = ZC_R_PPC_GOT_TPREL16;
		return 0;

	case PPC_MOD_GOT_TPREL_L:
		if (ds_form)
			*type = ZC_R_PPC64_GOT_TPREL16_LO_DS;
		else if (mode64) {
			*message = "the modifier needs a DS-form field in the 64-bit mode";
			return -1;
		} else
			*type = ZC_R_PPC_GOT_TPREL16_LO;
		return 0;

	case PPC_MOD_GOT_TPREL_HA:
		*type = ppc_type_pair(mode, ZC_R_PPC_GOT_TPREL16_HA, ZC_R_PPC64_GOT_TPREL16_HA);
		break;

	case PPC_MOD_GOT_TLSGD:
		*type = ppc_type_pair(mode, ZC_R_PPC_GOT_TLSGD16, ZC_R_PPC64_GOT_TLSGD16);
		break;

	case PPC_MOD_GOT_TLSGD_L:
		*type = ppc_type_pair(mode, ZC_R_PPC_GOT_TLSGD16_LO, ZC_R_PPC64_GOT_TLSGD16_LO);
		break;

	case PPC_MOD_GOT_TLSGD_HA:
		*type = ppc_type_pair(mode, ZC_R_PPC_GOT_TLSGD16_HA, ZC_R_PPC64_GOT_TLSGD16_HA);
		break;

	default:
		*message = "the modifier is not for a 16-bit field";
		return -1;
	}

	/* The types that stop here have no DS form, and the 64-bit-only halves need that mode. */
	if (ds_form) {
		*message = "the modifier does not fit a DS-form field";
		return -1;
	}
	if (!mode64) {
		if (modifier == PPC_MOD_HIGHER || modifier == PPC_MOD_HIGHERA || modifier == PPC_MOD_HIGHEST || modifier == PPC_MOD_HIGHESTA) {
			*message = "the modifier needs the 64-bit mode";
			return -1;
		}
	}

	/* Succeeded: the type. */
	return 0;
}

/*
 * Appends one fixup to the instruction: 0, or -1 when there is no room.
 */
static int
ppc_push_fixup(
	struct ppc_encoded *out,
	unsigned offset,
	enum ppc_field field,
	uint32_t type,
	const struct as_expr *expr,
	int pc_relative)
{
	struct ppc_enc_fixup *fixup;

	/* An instruction has room for two fixups. */
	if (out->fixup_count >= ZC_COUNTOF(out->fixups))
		return -1;

	/* Fills the next fixup. */
	fixup = &out->fixups[out->fixup_count];
	fixup->offset = offset;
	fixup->field = field;
	fixup->reloc_type = type;
	fixup->expr = *expr;
	fixup->pc_relative = pc_relative;
	out->fixup_count++;

	/* Succeeded: the fixup is recorded. */
	return 0;
}

/*
 * Records the one field an instruction leaves to the assembler or the linker: 0, or -1 with message set.
 */
static int
ppc_add_fixup(
	struct ppc_encoded *out,
	unsigned offset,
	enum ppc_field field,
	uint32_t type,
	const struct as_expr *expr,
	int pc_relative,
	const char **message)
{
	int status;

	/* An operand has room for one fixup, and an instruction takes the fixup of one operand. */
	if (out->fixup_count != 0) {
		*message = "only one operand may hold a symbol";
		return -1;
	}

	/* Fills the fixup. */
	status = ppc_push_fixup(out, offset, field, type, expr, pc_relative);
	if (status != 0) {
		*message = "only one operand may hold a symbol";
		return -1;
	}

	/* Succeeded: the fixup is recorded. */
	return 0;
}

/*
 * Puts the 16-bit field of a D or DS form into the word, or leaves a fixup for it: 0, or -1 with message set.
 *
 * A constant is range-checked for the kind of field (after a half modifier
 * has cut it); a symbol makes a fixup of the halfword at offset 2.
 */
static int
ppc_insert_half16(
	enum ppc_kind kind,
	const struct as_expr *expr,
	enum ppc_mode mode,
	uint32_t *word,
	struct ppc_encoded *out,
	const char **message)
{
	uint32_t type;
	int64_t value;
	int ds_form;
	int constant;
	int pc_relative;
	int status;

	/* Tells the DS forms, whose displacement is a multiple of 4. */
	ds_form = (kind == PPK_MEM_DS);

	/* A constant goes straight into the word. */
	constant = ppc_expr_is_constant(expr);
	if (constant) {
		value = expr->value;
		if (kind == PPK_SI_NEG) {
			if (expr->modifier != 0) {
				*message = "a modifier cannot be used with this instruction";
				return -1;
			}
			if (value < -INT64_MAX) {
				*message = "operand out of range";
				return -1;
			}
			value = -value;
		}

		/* A modifier cuts the value to a half; otherwise the kind of field gives the range. */
		if (expr->modifier != 0) {
			status = ppc_modifier_value(mode, expr->modifier, value, &value, message);
			if (status != 0)
				return -1;
		} else if (kind == PPK_UI) {
			if (value < 0 || value > 65535) {
				*message = "operand out of range";
				return -1;
			}
		} else if (kind == PPK_SIH) {
			if (value < -32768 || value > 65535) {
				*message = "operand out of range";
				return -1;
			}
		} else {
			if (value < -32768 || value > 32767) {
				*message = "operand out of range";
				return -1;
			}
		}
		if (ds_form && (value & 3) != 0) {
			*message = "the displacement must be a multiple of 4";
			return -1;
		}
		*word |= (uint32_t)((uint64_t)value & 0xFFFFU);
		return 0;
	}

	/* A symbol is left to a relocation of the halfword. */
	if (kind == PPK_SI_NEG) {
		*message = "a symbol cannot be negated";
		return -1;
	}
	pc_relative = (expr->minus_symbol != 0);
	status = ppc_half16_reloc(mode, expr->modifier, pc_relative, ds_form, &type, message);
	if (status != 0)
		return -1;
	if (ds_form)
		status = ppc_add_fixup(out, 2, PPC_FIELD_HALF16DS, type, expr, pc_relative, message);
	else
		status = ppc_add_fixup(out, 2, PPC_FIELD_HALF16, type, expr, pc_relative, message);
	if (status != 0)
		return -1;

	/* Succeeded: the field is left zero for the fixup. */
	return 0;
}

/*
 * Puts the target of a branch into the word, or leaves a fixup for it: 0, or -1 with message set.
 *
 * A constant is the distance in bytes from the instruction (the address for
 * the absolute forms).  A symbol makes a fixup of the whole word.
 */
static int
ppc_insert_branch(
	enum ppc_kind kind,
	const struct ppc_asm_operand *operand,
	enum ppc_mode mode,
	uint32_t *word,
	struct ppc_encoded *out,
	const char **message)
{
	const struct as_expr *expr;
	enum ppc_field field;
	uint32_t type;
	uint32_t type_tls;
	int64_t value;
	int long_form;
	int absolute;
	int constant;
	int status;

	/* Tells which of the four fields this is. */
	long_form = (kind == PPK_LI_REL || kind == PPK_LI_ABS);
	absolute = (kind == PPK_LI_ABS || kind == PPK_BD_ABS);
	expr = &operand->expr;

	/* A thread-local argument goes with the target of a call to a symbol. */
	constant = ppc_expr_is_constant(expr);
	if (operand->has_argument) {
		if (kind != PPK_LI_REL || constant || expr->minus_symbol != 0) {
			*message = "only a call to a symbol takes a thread-local argument";
			return -1;
		}
		if (operand->argument.symbol == 0 || operand->argument.modifier != PPC_MOD_TLSGD) {
			*message = "the argument of a call must be a symbol with @tlsgd";
			return -1;
		}
	}

	/* A constant is the distance or the address itself. */
	if (constant) {
		if (expr->modifier != 0) {
			*message = "the modifier needs a symbol";
			return -1;
		}
		value = expr->value;
		if ((value & 3) != 0) {
			*message = "the branch target is not a multiple of 4";
			return -1;
		}
		if (long_form && (value < -33554432 || value > 33554428)) {
			*message = "the branch target is out of range";
			return -1;
		}
		if (!long_form && (value < -32768 || value > 32764)) {
			*message = "the branch target is out of range";
			return -1;
		}
		if (long_form)
			*word |= (uint32_t)((uint64_t)value & 0x03FFFFFCU);
		else
			*word |= (uint32_t)((uint64_t)value & 0x0000FFFCU);
		return 0;
	}

	/* A difference of labels is not a branch target. */
	if (expr->minus_symbol != 0) {
		*message = "a difference of labels is not a branch target";
		return -1;
	}

	/* Only @plt may follow a call target. */
	if (expr->modifier != 0 && (expr->modifier != PPC_MOD_PLT || kind != PPK_LI_REL)) {
		*message = "the modifier does not fit a branch target";
		return -1;
	}

	/* Picks the relocation: the PLT call is its own type only in the 32-bit mode. */
	if (kind == PPK_LI_REL && expr->modifier == PPC_MOD_PLT)
		type = ppc_type_pair(mode, ZC_R_PPC_PLTREL24, ZC_R_PPC64_REL24);
	else if (kind == PPK_LI_REL)
		type = ppc_type_pair(mode, ZC_R_PPC_REL24, ZC_R_PPC64_REL24);
	else if (kind == PPK_LI_ABS)
		type = ppc_type_pair(mode, ZC_R_PPC_ADDR24, ZC_R_PPC64_ADDR24);
	else if (kind == PPK_BD_REL)
		type = ppc_type_pair(mode, ZC_R_PPC_REL14, ZC_R_PPC64_REL14);
	else
		type = ppc_type_pair(mode, ZC_R_PPC_ADDR14, ZC_R_PPC64_ADDR14);
	if (long_form)
		field = PPC_FIELD_LOW24;
	else
		field = PPC_FIELD_LOW14;

	/* An instruction takes the fixup of one operand. */
	if (out->fixup_count != 0) {
		*message = "only one operand may hold a symbol";
		return -1;
	}

	/* A call with a thread-local argument first carries the marker that ties it to the argument setup, then the call target. */
	if (operand->has_argument) {
		type_tls = ppc_type_pair(mode, ZC_R_PPC_TLSGD, ZC_R_PPC64_TLSGD);
		status = ppc_push_fixup(out, 0, PPC_FIELD_NONE, type_tls, &operand->argument, 0);
		if (status != 0) {
			*message = "only one operand may hold a symbol";
			return -1;
		}
	}

	/* Leaves the field zero for the fixup. */
	status = ppc_push_fixup(out, 0, field, type, expr, !absolute);
	if (status != 0) {
		*message = "only one operand may hold a symbol";
		return -1;
	}

	/* Succeeded: the fixup is recorded. */
	return 0;
}

/*
 * Puts one operand into the word the row builds: 0, or -1 with message set.
 */
static int
ppc_insert_operand(
	enum ppc_kind kind,
	const struct ppc_asm_operand *operand,
	enum ppc_mode mode,
	uint32_t *word,
	struct ppc_encoded *out,
	const char **message)
{
	unsigned number;
	unsigned maximum;
	int status;

	/* sym@tls in the place of rB is the thread pointer register and a marker. */
	if (kind == PPK_GPR_B && ppc_is_tls_register(operand)) {
		status = ppc_insert_tls_register(operand, mode, word, out, message);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The immediates and the branch targets may leave a fixup. */
	switch (kind) {
	case PPK_SI:
	case PPK_SIH:
	case PPK_SI_NEG:
	case PPK_UI:
		status = ppc_insert_half16(kind, &operand->expr, mode, word, out, message);
		if (status != 0)
			return -1;
		return 0;

	case PPK_MEM_D:
	case PPK_MEM_DS:
		if (operand->base > 31) {
			*message = "operand out of range";
			return -1;
		}
		*word |= (uint32_t)operand->base << 16;
		status = ppc_insert_half16(kind, &operand->expr, mode, word, out, message);
		if (status != 0)
			return -1;
		return 0;

	case PPK_LI_REL:
	case PPK_LI_ABS:
	case PPK_BD_REL:
	case PPK_BD_ABS:
		status = ppc_insert_branch(kind, operand, mode, word, out, message);
		if (status != 0)
			return -1;
		return 0;

	default:
		break;
	}

	/* Every other kind is a number: the largest it can be depends on the field. */
	switch (kind) {
	case PPK_CRF:
	case PPK_CRF_BI:
		maximum = 7;
		break;
	case PPK_L:
		maximum = 1;
		break;
	case PPK_SH6:
	case PPK_MB6:
	case PPK_ME6:
	case PPK_N_SLDI:
	case PPK_N_SRDI:
	case PPK_N_CLRLDI:
	case PPK_N_CLRRDI:
		maximum = 63;
		break;
	case PPK_N_EXTLWI:
		maximum = 32;
		break;
	case PPK_SPR:
		maximum = 1023;
		break;
	case PPK_FXM:
	case PPK_FM:
		maximum = 255;
		break;
	case PPK_SYNC_L:
		maximum = 3;
		break;
	default:
		maximum = 31;
		break;
	}
	status = ppc_operand_number(operand, maximum, &number, message);
	if (status != 0)
		return -1;

	/* Places the number in its field. */
	switch (kind) {
	case PPK_GPR_T:
	case PPK_FPR_T:
	case PPK_CRB_T:
	case PPK_BO:
	case PPK_TO:
		*word |= (uint32_t)number << 21;
		break;
	case PPK_GPR_A:
	case PPK_FPR_A:
	case PPK_CRB_A:
	case PPK_BI:
		*word |= (uint32_t)number << 16;
		break;
	case PPK_GPR_B:
	case PPK_FPR_B:
	case PPK_CRB_B:
		*word |= (uint32_t)number << 11;
		break;
	case PPK_GPR_S_B:
		*word |= ((uint32_t)number << 21) | ((uint32_t)number << 11);
		break;
	case PPK_FPR_C:
		*word |= (uint32_t)number << 6;
		break;
	case PPK_CRB_ALL:
		*word |= ((uint32_t)number << 21) | ((uint32_t)number << 16) | ((uint32_t)number << 11);
		break;
	case PPK_CRF:
		*word |= (uint32_t)number << 23;
		break;
	case PPK_CRF_BI:
		*word |= (uint32_t)number << 18;
		break;
	case PPK_L:
		if (mode == PPC_MODE_32 && number != 0) {
			*message = "the L field must be 0 in the 32-bit mode";
			return -1;
		}
		*word |= (uint32_t)number << 21;
		break;
	case PPK_SH5:
		*word |= (uint32_t)number << 11;
		break;
	case PPK_MB5:
		*word |= (uint32_t)number << 6;
		break;
	case PPK_ME5:
		*word |= (uint32_t)number << 1;
		break;
	case PPK_SH6:
		*word |= ppc_split6_shift(number);
		break;
	case PPK_MB6:
	case PPK_ME6:
		*word |= ppc_split6_mask(number);
		break;
	case PPK_N_SLWI:
		*word |= ((uint32_t)number << 11) | ((uint32_t)(31 - number) << 1);
		break;
	case PPK_N_SRWI:
		*word |= ((uint32_t)((32 - number) & 31U) << 11) | ((uint32_t)number << 6) | (31U << 1);
		break;
	case PPK_N_CLRLWI:
		*word |= ((uint32_t)number << 6) | (31U << 1);
		break;
	case PPK_N_CLRRWI:
		*word |= (uint32_t)(31 - number) << 1;
		break;
	case PPK_N_ROTLWI:
		*word |= ((uint32_t)number << 11) | (31U << 1);
		break;
	case PPK_N_EXTLWI:
		if (number == 0) {
			*message = "operand out of range";
			return -1;
		}
		*word |= (uint32_t)(number - 1) << 1;
		break;
	case PPK_N_SLDI:
		*word |= ppc_split6_shift(number) | ppc_split6_mask(63 - number);
		break;
	case PPK_N_SRDI:
		*word |= ppc_split6_shift((64 - number) & 63U) | ppc_split6_mask(number);
		break;
	case PPK_N_CLRLDI:
		*word |= ppc_split6_mask(number);
		break;
	case PPK_N_CLRRDI:
		*word |= ppc_split6_mask(63 - number);
		break;
	case PPK_SPR:
		/* The two halves of the register number are swapped in the field. */
		*word |= (uint32_t)(((number & 31U) << 5) | (number >> 5)) << 11;
		break;
	case PPK_FXM:
		*word |= (uint32_t)number << 12;
		break;
	case PPK_FM:
		*word |= (uint32_t)number << 17;
		break;
	case PPK_SYNC_L:
		*word |= (uint32_t)number << 21;
		break;
	default:
		*message = "operand of an unknown kind";
		return -1;
	}

	/* Succeeded: the operand is in the word. */
	return 0;
}

/*
 * Finds the row an instruction selects and encodes it: 0, or -1 with message set.
 *
 * Also reports which row was used and whether the mnemonic carried a record '.'.
 */
static int
ppc_encode_form(
	const struct ppc_asm_inst *inst,
	enum ppc_mode mode,
	struct ppc_encoded *out,
	const char **message,
	unsigned *form_index,
	int *record)
{
	const struct ppc_form *form;
	size_t length;
	size_t name_length;
	unsigned index;
	unsigned operand_index;
	unsigned count;
	uint32_t word;
	int same_prefix;
	int dotted;
	int exact;
	int record_match;
	int named;
	int counted;
	int refused;
	int shaped;
	int fits;
	int status;

	/* Starts from an instruction that has no word and no fixup yet. */
	memset(out, 0, sizeof(*out));
	*form_index = 0;
	*record = 0;
	length = strlen(inst->mnemonic);
	dotted = (length > 1 && inst->mnemonic[length - 1] == '.');

	/* Looks for the row the mnemonic, the operand count, the mode and the operand shapes select. */
	named = 0;
	counted = 0;
	refused = 0;
	for (index = 0;
	     index < ZC_COUNTOF(ppc_forms);
	     index++) {
		form = &ppc_forms[index];

		/* A mnemonic written with a '.' may be the record form of a row. */
		exact = (strcmp(form->mnemonic, inst->mnemonic) == 0);
		record_match = 0;
		if (!exact && dotted && (form->flags & PPF_RC) != 0) {
			name_length = strlen(form->mnemonic);
			if (name_length == length - 1) {
				same_prefix = memcmp(form->mnemonic, inst->mnemonic, name_length);
				if (same_prefix == 0)
					record_match = 1;
			}
		}
		if (!exact && !record_match)
			continue;
		named = 1;
		count = ppc_kind_count(form);
		if (count != inst->operand_count)
			continue;
		counted = 1;
		if ((form->flags & PPF_MODE64) != 0 && mode == PPC_MODE_32) {
			refused = 1;
			continue;
		}

		/* Every operand must be of the sort its kind takes. */
		shaped = 1;
		for (operand_index = 0;
		     operand_index < inst->operand_count;
		     operand_index++) {
			fits = ppc_shape_matches((enum ppc_kind)form->kinds[operand_index], &inst->op[operand_index]);
			if (!fits)
				shaped = 0;
		}
		if (!shaped)
			continue;

		/* Builds the word from the template and the operands. */
		word = form->template_word;
		if (record_match)
			word |= 1U;
		for (operand_index = 0;
		     operand_index < inst->operand_count;
		     operand_index++) {
			status = ppc_insert_operand((enum ppc_kind)form->kinds[operand_index], &inst->op[operand_index], mode, &word, out, message);
			if (status != 0)
				return -1;
		}
		out->word = word;
		*form_index = index;
		*record = record_match;
		return 0;
	}

	/* No row fits: says which part is wrong. */
	if (!named)
		*message = "unknown instruction";
	else if (!counted)
		*message = "wrong number of operands";
	else if (refused)
		*message = "the instruction needs the 64-bit mode";
	else
		*message = "operand of the wrong kind";
	return -1;
}

/*
 * Reads the operand a kind holds out of a word: 0, or -1 when the field cannot be an operand of that kind.
 */
static int
ppc_extract_operand(
	enum ppc_kind kind,
	uint32_t word,
	struct ppc_asm_operand *operand)
{
	uint32_t field;
	int64_t value;

	/* Starts from an operand that is a plain number. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = PPC_OPD_EXPR;
	value = 0;

	/* Reads the field. */
	switch (kind) {
	case PPK_GPR_T:
	case PPK_GPR_S_B:
		operand->kind = PPC_OPD_GPR;
		operand->number = (word >> 21) & 31U;
		return 0;
	case PPK_GPR_A:
		operand->kind = PPC_OPD_GPR;
		operand->number = (word >> 16) & 31U;
		return 0;
	case PPK_GPR_B:
		operand->kind = PPC_OPD_GPR;
		operand->number = (word >> 11) & 31U;
		return 0;
	case PPK_FPR_T:
		operand->kind = PPC_OPD_FPR;
		operand->number = (word >> 21) & 31U;
		return 0;
	case PPK_FPR_A:
		operand->kind = PPC_OPD_FPR;
		operand->number = (word >> 16) & 31U;
		return 0;
	case PPK_FPR_B:
		operand->kind = PPC_OPD_FPR;
		operand->number = (word >> 11) & 31U;
		return 0;
	case PPK_FPR_C:
		operand->kind = PPC_OPD_FPR;
		operand->number = (word >> 6) & 31U;
		return 0;
	case PPK_CRF:
		operand->kind = PPC_OPD_CR;
		operand->number = (word >> 23) & 7U;
		return 0;
	case PPK_CRF_BI:
		operand->kind = PPC_OPD_CR;
		operand->number = (word >> 18) & 7U;
		return 0;
	case PPK_CRB_T:
	case PPK_CRB_ALL:
	case PPK_BO:
	case PPK_TO:
		value = (int64_t)((word >> 21) & 31U);
		break;
	case PPK_CRB_A:
	case PPK_BI:
		value = (int64_t)((word >> 16) & 31U);
		break;
	case PPK_CRB_B:
		value = (int64_t)((word >> 11) & 31U);
		break;
	case PPK_L:
		value = (int64_t)((word >> 21) & 1U);
		break;
	case PPK_SI:
	case PPK_SIH:
		field = word & 0xFFFFU;
		value = (int64_t)field;
		if (field >= 0x8000U)
			value -= 0x10000;
		break;
	case PPK_UI:
		value = (int64_t)(word & 0xFFFFU);
		break;
	case PPK_MEM_D:
		operand->kind = PPC_OPD_MEM;
		operand->base = (word >> 16) & 31U;
		field = word & 0xFFFFU;
		value = (int64_t)field;
		if (field >= 0x8000U)
			value -= 0x10000;
		break;
	case PPK_MEM_DS:
		operand->kind = PPC_OPD_MEM;
		operand->base = (word >> 16) & 31U;
		field = word & 0xFFFCU;
		value = (int64_t)field;
		if (field >= 0x8000U)
			value -= 0x10000;
		break;
	case PPK_SH5:
		value = (int64_t)((word >> 11) & 31U);
		break;
	case PPK_MB5:
		value = (int64_t)((word >> 6) & 31U);
		break;
	case PPK_ME5:
		value = (int64_t)((word >> 1) & 31U);
		break;
	case PPK_SH6:
		value = (int64_t)(((word >> 11) & 31U) | (((word >> 1) & 1U) << 5));
		break;
	case PPK_MB6:
	case PPK_ME6:
		value = (int64_t)(((word >> 6) & 31U) | (((word >> 5) & 1U) << 5));
		break;
	case PPK_N_SLWI:
	case PPK_N_ROTLWI:
		value = (int64_t)((word >> 11) & 31U);
		break;
	case PPK_N_SRWI:
	case PPK_N_CLRLWI:
		value = (int64_t)((word >> 6) & 31U);
		break;
	case PPK_N_CLRRWI:
		value = 31 - (int64_t)((word >> 1) & 31U);
		break;
	case PPK_N_SLDI:
		value = (int64_t)(((word >> 11) & 31U) | (((word >> 1) & 1U) << 5));
		break;
	case PPK_N_SRDI:
	case PPK_N_CLRLDI:
		value = (int64_t)(((word >> 6) & 31U) | (((word >> 5) & 1U) << 5));
		break;
	case PPK_N_CLRRDI:
		value = 63 - (int64_t)(((word >> 6) & 31U) | (((word >> 5) & 1U) << 5));
		break;
	case PPK_SPR:
		field = (word >> 11) & 0x3FFU;
		value = (int64_t)(((field & 31U) << 5) | (field >> 5));
		break;
	case PPK_FXM:
		value = (int64_t)((word >> 12) & 255U);
		break;
	case PPK_FM:
		value = (int64_t)((word >> 17) & 255U);
		break;
	case PPK_SYNC_L:
		value = (int64_t)((word >> 21) & 3U);
		break;
	case PPK_LI_REL:
	case PPK_LI_ABS:
		field = word & 0x03FFFFFCU;
		value = (int64_t)field;
		if (field >= 0x02000000U)
			value -= 0x04000000;
		break;
	case PPK_BD_REL:
	case PPK_BD_ABS:
		field = word & 0xFFFCU;
		value = (int64_t)field;
		if (field >= 0x8000U)
			value -= 0x10000;
		break;
	default:
		return -1;
	}

	/* A shift or a count that is the plain-text n of an extended mnemonic is at least 1. */
	if (kind == PPK_N_SLWI || kind == PPK_N_SRWI || kind == PPK_N_CLRLWI || kind == PPK_N_CLRRWI || kind == PPK_N_ROTLWI ||
	    kind == PPK_N_SLDI || kind == PPK_N_SRDI || kind == PPK_N_CLRLDI || kind == PPK_N_CLRRDI) {
		if (value < 1)
			return -1;
	}

	/* Succeeded: the operand holds the number (or the displacement). */
	operand->expr.value = value;
	operand->expr.is_constant = 1;
	return 0;
}

/*
 * Appends a piece of text: 0, or -1 when it does not fit.
 */
static int
ppc_text_append(
	char *text,
	size_t size,
	size_t *used,
	const char *piece)
{
	size_t length;

	/* The piece and the terminating NUL must fit. */
	length = strlen(piece);
	if (*used + length + 1 > size)
		return -1;

	/* Copies the piece, with its NUL. */
	memcpy(text + *used, piece, length + 1);
	*used += length;

	/* Succeeded: the piece is in the text. */
	return 0;
}

/*
 * Appends a decimal number: 0, or -1 when it does not fit.
 */
static int
ppc_text_number(
	char *text,
	size_t size,
	size_t *used,
	int64_t value)
{
	char digits[32];
	int status;

	/* Writes the number, with a minus sign for a negative one. */
	sprintf(digits, "%ld", (long)value);
	status = ppc_text_append(text, size, used, digits);
	if (status != 0)
		return -1;

	/* Succeeded: the number is in the text. */
	return 0;
}

/*
 * Appends an expression: a number, or sym<id> with +N or -N for one that holds a symbol.
 *
 * A relative branch distance is written .+N or .-N.
 */
static int
ppc_print_expr(
	const struct as_expr *expr,
	int relative,
	char *text,
	size_t size,
	size_t *used)
{
	char digits[32];
	int constant;
	int status;

	/* A constant is its number. */
	constant = ppc_expr_is_constant(expr);
	if (constant) {
		if (relative) {
			status = ppc_text_append(text, size, used, ".");
			if (status != 0)
				return -1;
			if (expr->value >= 0) {
				status = ppc_text_append(text, size, used, "+");
				if (status != 0)
					return -1;
			}
		}
		status = ppc_text_number(text, size, used, expr->value);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A symbol is written by its number, and so is a symbol subtracted. */
	if (expr->symbol != 0) {
		sprintf(digits, "sym%lu", (unsigned long)expr->symbol);
		status = ppc_text_append(text, size, used, digits);
		if (status != 0)
			return -1;
	}
	if (expr->minus_symbol != 0) {
		sprintf(digits, "-sym%lu", (unsigned long)expr->minus_symbol);
		status = ppc_text_append(text, size, used, digits);
		if (status != 0)
			return -1;
	}

	/* The constant part follows with its sign. */
	if (expr->value > 0) {
		status = ppc_text_append(text, size, used, "+");
		if (status != 0)
			return -1;
	}
	if (expr->value != 0) {
		status = ppc_text_number(text, size, used, expr->value);
		if (status != 0)
			return -1;
	}

	/* The modifier is written after the whole expression. */
	if (expr->modifier != 0 && expr->modifier < ZC_COUNTOF(ppc_modifier_text)) {
		status = ppc_text_append(text, size, used, "@");
		if (status != 0)
			return -1;
		status = ppc_text_append(text, size, used, ppc_modifier_text[expr->modifier]);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the expression is in the text. */
	return 0;
}

/*
 * Appends the text of one operand: 0, or -1 when it does not fit.
 */
static int
ppc_print_operand(
	const struct ppc_asm_operand *operand,
	int relative,
	char *text,
	size_t size,
	size_t *used)
{
	char piece[16];
	int status;

	/* A register or a CR field is '%' and its name. */
	if (operand->kind == PPC_OPD_GPR)
		sprintf(piece, "%%r%u", operand->number);
	else if (operand->kind == PPC_OPD_FPR)
		sprintf(piece, "%%f%u", operand->number);
	else if (operand->kind == PPC_OPD_CR)
		sprintf(piece, "%%cr%u", operand->number);
	else
		piece[0] = '\0';
	if (piece[0] != '\0') {
		status = ppc_text_append(text, size, used, piece);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A memory operand is the displacement (written even when 0) and the base in parentheses. */
	if (operand->kind == PPC_OPD_MEM) {
		status = ppc_print_expr(&operand->expr, 0, text, size, used);
		if (status != 0)
			return -1;
		sprintf(piece, "(%%r%u)", operand->base);
		status = ppc_text_append(text, size, used, piece);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Anything else is an expression, with the variable of a call after it. */
	status = ppc_print_expr(&operand->expr, relative, text, size, used);
	if (status != 0)
		return -1;
	if (operand->has_argument) {
		status = ppc_text_append(text, size, used, "(");
		if (status != 0)
			return -1;
		status = ppc_print_expr(&operand->argument, 0, text, size, used);
		if (status != 0)
			return -1;
		status = ppc_text_append(text, size, used, ")");
		if (status != 0)
			return -1;
	}

	/* Succeeded: the operand is in the text. */
	return 0;
}

/*
 * Writes the canonical text of a word: 0 when written, 1 when no row reads the word back, -1 when size is too small.
 *
 * The rows are tried in table order.  A row reads the word when the
 * operands taken out of the word put back into its template make the same
 * word, so the fixed bits, the reserved bits and the fields that depend on one
 * another (the extended shifts) are all checked.
 */
static int
ppc_format_word(
	uint32_t word,
	enum ppc_mode mode,
	char *text,
	size_t size)
{
	const struct ppc_form *form;
	struct ppc_asm_operand operands[PPC_MAX_OPERANDS];
	struct ppc_encoded scratch;
	const char *message;
	size_t used;
	uint32_t base_word;
	uint32_t rebuilt;
	unsigned index;
	unsigned operand_index;
	unsigned count;
	int record;
	int usable;
	int relative;
	int status;

	/* Tries each row in turn. */
	for (index = 0;
	     index < ZC_COUNTOF(ppc_forms);
	     index++) {
		form = &ppc_forms[index];
		if ((form->flags & PPF_INPUT) != 0)
			continue;
		if ((form->flags & PPF_MODE64) != 0 && mode == PPC_MODE_32)
			continue;

		/* A record form has bit 31 set; the rest of the word is read without it. */
		record = 0;
		base_word = word;
		if ((form->flags & PPF_RC) != 0) {
			record = (int)(word & 1U);
			base_word = word & ~1U;
		}

		/* Takes each operand out of the word. */
		count = ppc_kind_count(form);
		usable = 1;
		for (operand_index = 0;
		     operand_index < count;
		     operand_index++) {
			status = ppc_extract_operand((enum ppc_kind)form->kinds[operand_index], base_word, &operands[operand_index]);
			if (status != 0)
				usable = 0;
		}
		if (!usable)
			continue;

		/* Puts them back: the row reads the word only when the result is the word. */
		rebuilt = form->template_word;
		memset(&scratch, 0, sizeof(scratch));
		for (operand_index = 0;
		     operand_index < count;
		     operand_index++) {
			status = ppc_insert_operand((enum ppc_kind)form->kinds[operand_index], &operands[operand_index], mode, &rebuilt, &scratch, &message);
			if (status != 0)
				usable = 0;
		}
		if (!usable)
			continue;
		if (scratch.fixup_count != 0)
			continue;
		if (rebuilt != base_word)
			continue;

		/* The mnemonic, with a '.' for a record form. */
		used = 0;
		status = ppc_text_append(text, size, &used, form->mnemonic);
		if (status != 0)
			return -1;
		if (record) {
			status = ppc_text_append(text, size, &used, ".");
			if (status != 0)
				return -1;
		}

		/* The operands, after a tab, separated by ", ". */
		for (operand_index = 0;
		     operand_index < count;
		     operand_index++) {
			if (operand_index == 0)
				status = ppc_text_append(text, size, &used, "\t");
			else
				status = ppc_text_append(text, size, &used, ", ");
			if (status != 0)
				return -1;
			relative = (form->kinds[operand_index] == PPK_LI_REL || form->kinds[operand_index] == PPK_BD_REL);
			status = ppc_print_operand(&operands[operand_index], relative, text, size, &used);
			if (status != 0)
				return -1;
		}

		/* Succeeded: the text is complete. */
		return 0;
	}

	/* No row reads the word. */
	return 1;
}

/*
 * Writes an instruction as it was given: the mnemonic, a tab, the operands: 0, or -1 when size is too small.
 */
static int
ppc_format_written(
	const struct ppc_asm_inst *inst,
	unsigned form_index,
	char *text,
	size_t size)
{
	size_t used;
	unsigned operand_index;
	int relative;
	int status;

	/* The mnemonic as written. */
	used = 0;
	text[0] = '\0';
	status = ppc_text_append(text, size, &used, inst->mnemonic);
	if (status != 0)
		return -1;

	/* The operands, after a tab, separated by ", ". */
	for (operand_index = 0;
	     operand_index < inst->operand_count;
	     operand_index++) {
		if (operand_index == 0)
			status = ppc_text_append(text, size, &used, "\t");
		else
			status = ppc_text_append(text, size, &used, ", ");
		if (status != 0)
			return -1;
		relative = (ppc_forms[form_index].kinds[operand_index] == PPK_LI_REL || ppc_forms[form_index].kinds[operand_index] == PPK_BD_REL);
		status = ppc_print_operand(&inst->op[operand_index], relative, text, size, &used);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the text is complete. */
	return 0;
}

/*
 * Tells whether a mnemonic with this many operands is a branch whose target is relative to the instruction.
 */
static int
ppc_has_relative_target(
	const char *mnemonic,
	unsigned operand_count)
{
	const struct ppc_form *form;
	unsigned index;
	unsigned operand_index;
	unsigned count;
	int different;

	/* Looks at every row of that mnemonic and operand count. */
	for (index = 0;
	     index < ZC_COUNTOF(ppc_forms);
	     index++) {
		form = &ppc_forms[index];
		different = strcmp(form->mnemonic, mnemonic);
		if (different != 0)
			continue;
		count = ppc_kind_count(form);
		if (count != operand_count)
			continue;
		for (operand_index = 0;
		     operand_index < count;
		     operand_index++) {
			if (form->kinds[operand_index] == PPK_LI_REL || form->kinds[operand_index] == PPK_BD_REL)
				return 1;
		}
	}

	/* No such row. */
	return 0;
}
