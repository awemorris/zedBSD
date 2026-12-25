/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arm64 instruction encoder of the assembler: operands into the fields
 * of a 32-bit word from a table of forms (the first matching form wins),
 * the aliases resolved to their preferred forms, and the relocations of
 * fields that hold symbols.
 *
 * Every instruction is one word.  The table a64_forms has one row for each
 * written shape of each mnemonic: which kind of operand stands at each
 * position, which field of the word receives it, and the word with those
 * fields clear.  An operand that is a symbol (a branch target, an address,
 * or an immediate or memory offset with a :name: modifier) leaves its field
 * clear and becomes the one fixup of the instruction.  The assembler takes
 * only a symbol as a branch or address target and refuses a plain number;
 * a64_encode, called directly, takes a number as the byte offset from the
 * instruction and writes it at once.
 *
 * The atomic instructions of Armv8.1 (the ld<op> and
 * st<op> families, swp, cas and casp) have no rows in the table: their forms
 * are built from the name and the suffixes of the mnemonic with
 * a64_atomic_ops.  The vector instructions have a table of their own in
 * a64_vec.c.  The assembler's own part is at the end of the file:
 * the syntax of the operands, the writing of the word and its fixup, the
 * patching of a fixup that resolved inside the object, and the directives.
 *
 * A mnemonic is read in any case.  The register, shift, extension, condition
 * and barrier words and the operations of prfm and bti are read in lower or
 * all upper case, the operations of dc, ic, tlbi and at in any case; an
 * upper case word stays a symbol in the place of a label or of the literal
 * of a load.  Where a condition or a barrier option stands, its name is that
 * keyword even when .set, .equ or = has defined it; elsewhere an upper case
 * one is a symbol once so defined, or before an operator.  A shift, an
 * extension or msl is a symbol only where a number alone is taken, as by
 * svc; where LLVM would read the keyword and GNU as a symbol, the line is
 * refused.  So is one with ip0 or ip1 once so defined, which GNU as reads as
 * x16 or x17 and LLVM as the symbol, but for the number of movz, movk and
 * movn.  A symbol's name is always case-sensitive.
 *
 * Operand syntax: x0..x30, w0..w30, sp, wsp, xzr, wzr, fp, lr and the scalar
 * names b, h, s, d, q of the floating-point registers, the vector registers
 * with an arrangement ("v0.16b") or a lane ("v0.s[1]") and lists of them
 * ("{ v0.16b, v1.16b }", "{ v0.s, v1.s }[1]") and "msl #n" after the
 * immediate of movi and mvni, all read by a64_vec.c; "#expr" for an
 * immediate, or "#1.0", "#-0.125" and the like (a point or an exponent) for a
 * floating-point one (fmov takes a decimal integer of the same value too,
 * fcmp and fcmpe only "#0.0"); "[base]", "[base, #imm]", "[base, #imm]!",
 * "[base], #imm", "[base], xm" (the vector loads and stores),
 * "[base, xm{, lsl|sxtx #n}]" and "[base, wm, uxtw|sxtw {#n}]" for memory, a
 * negative or unaligned offset from -256 to 255 making the load or store the
 * unscaled one (ldr is ldur); ":lo12:sym" and the other names listed in
 * a64_modifier_names in front of a symbol, with or without the "#"; "lsl #n",
 * "lsr #n", "asr #n" and "ror #n" after a register, and the extensions
 * "uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw" and "sxtx" with an
 * optional "#n" after the index of an extended register; the names of the
 * condition codes, of the system registers, of the barrier options (or their
 * numbers), of the operations of dc, ic, tlbi and at and of the prefetch
 * operations (pldl1keep and the others) as operands of their own; a constant
 * needs no "#".  The label of a branch, of cbz and cbnz, of tbz and tbnz, of
 * adr and of adrp is always a symbol, whatever its spelling; ldr, ldrsw and
 * prfm take a symbol too, and read a literal from it.  :tprel_hi12: in an add
 * always shifts by 12, written with "lsl #12" or without.
 */

#include <ctype.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"

static int a64_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
static int a64_label_operand_index(const char *mnemonic);
static int a64_reloc_uses_got(uint32_t type);
static int a64_as_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
static unsigned a64_as_modifier(const char *name);
static int a64_as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
static int a64_as_inst(struct as_ctx *ctx, struct as_lexer *lex);
static int a64_directive_tlsdesccall(struct as_ctx *ctx, struct as_lexer *lex);
static int a64_waiting_tlsdesccall(struct as_ctx *ctx, int take);
static int a64_directive_variant_pcs(struct as_ctx *ctx, struct as_lexer *lex);
static uint32_t a64_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);
static int a64_as_fill_code(unsigned char *out, size_t size);
static int a64_as_is_tls_reloc(uint32_t type);
static int a64_system_register_lookup(const char *name, unsigned *value);
static int a64_system_operation_lookup(const char *mnemonic, const char *name, unsigned *value);
static int a64_parse_system_operation(struct as_ctx *ctx, struct as_lexer *lex, const char *mnemonic, const char *written, struct a64_asm_operand *operand);
static int a64_has_operation_names(const char *mnemonic);
static int a64_is_system_register_place(const char *mnemonic, unsigned operand_index);
static int a64_system_register_token(const struct as_token *token, unsigned *value, unsigned *pstate);

/* The numbers of the :name: modifiers in as_expr.modifier; 1 is the number every target keeps for PLT, which arm64 does not accept. */
#define A64_MOD_LO12		2U
#define A64_MOD_GOT		3U
#define A64_MOD_GOT_LO12	4U
#define A64_MOD_TPREL_HI12	5U
#define A64_MOD_TPREL_LO12_NC	6U
#define A64_MOD_GOTTPREL	7U
#define A64_MOD_GOTTPREL_LO12	8U
#define A64_MOD_TLSGD		9U
#define A64_MOD_TLSGD_LO12	10U
#define A64_MOD_TLSDESC		11U
#define A64_MOD_TLSDESC_LO12	12U
#define A64_MOD_TPREL_LO12	13U
#define A64_MOD_DTPREL_LO12	14U

/*
 * The parts of an address movz, movk and movn take, in the order of their
 * relocation types: A64_MOD_ABS_G0 + 2 * group, plus 1 for the unchecked
 * form (:abs_g3: has none).
 */
#define A64_MOD_ABS_G0		15U
#define A64_MOD_ABS_G0_NC	16U
#define A64_MOD_ABS_G1		17U
#define A64_MOD_ABS_G1_NC	18U
#define A64_MOD_ABS_G2		19U
#define A64_MOD_ABS_G2_NC	20U
#define A64_MOD_ABS_G3		21U

/* The target state slot that counts the .tlsdesccall fixups still waiting for their instruction. */
#define A64_STATE_TLSDESC_WAITING	0U

/* The word of the nop instruction, which pads code. */
#define A64_NOP_WORD		0xD503201FU

/* The st_other bit of a symbol whose calls do not follow the base procedure call standard ([AAELF64] STO_AARCH64_VARIANT_PCS). */
#define A64_STO_VARIANT_PCS	0x80U

/*
 * The encoded op0:op1:CRn:CRm:op2 of a system register: op0 in bits 15:14, op1
 * in 13:11, CRn in 10:7, CRm in 6:3 and op2 in 2:0, the order of bits 20:5 of
 * MRS and MSR.
 */
#define A64_SYSREG(op0, op1, crn, crm, op2) \
	(((op0) << 14) | ((op1) << 11) | ((crn) << 7) | ((crm) << 3) | (op2))

/*
 * The encoded op1:CRn:op2 of a processor state field that msr #imm writes, CRn
 * being 4 and CRm the immediate, in the order of bits 18:5 of MSR (immediate).
 */
#define A64_PSTATE(op1, op2) \
	(((op1) << 11) | (4U << 7) | (op2))

/*
 * What one operand position of a form accepts.
 */
enum a64_form_operand {
	A64F_NONE,
	A64F_W, A64F_X,			/* general register, ZR allowed at 31 */
	A64F_WSP, A64F_XSP,		/* general register, SP allowed at 31 */
	A64F_S, A64F_D, A64F_Q,		/* V register as scalar */
	A64F_B, A64F_H,
	A64F_IMM,			/* '#' immediate (range by the field kinds) */
	A64F_FIMM,			/* a floating-point immediate of fmov: a constant with a point or an exponent, or an integer */
	A64F_FZERO,			/* #0.0, which fcmp and fcmpe compare with */
	A64F_SHIFT,			/* optional ", lsl|lsr|asr|ror #n" */
	A64F_EXTEND,			/* ", uxtb|uxth|uxtw|sxtb|sxth|sxtw {#n}" after a 32-bit index */
	A64F_EXTEND_OPT,		/* optional ", <extension> {#n}" or ", lsl #n" after an index */
	A64F_MEM_UOFF,			/* [Xn|SP{, #uimm12 * scale}] or with :lo12: */
	A64F_MEM_SOFF9,			/* [Xn|SP{, #simm9}] (ldur/stur) */
	A64F_MEM_PAIR,			/* [Xn|SP{, #simm7 * scale}] */
	A64F_MEM_PRE,			/* [Xn|SP, #simm]! */
	A64F_MEM_POST,			/* [Xn|SP], #simm */
	A64F_MEM_REG,			/* [Xn|SP, Xm{, lsl|sxtx #s}] or [Xn|SP, Wm, uxtw|sxtw {#s}] */
	A64F_MEM_BASE,			/* [Xn|SP] only (exclusive and acquire/release forms) */
	A64F_LABEL26, A64F_LABEL19, A64F_LABEL14,	/* PC-relative branch targets */
	A64F_ADR, A64F_ADRP,		/* PC-relative address targets */
	A64F_COND, A64F_SYSREG, A64F_BARRIER,
	A64F_SYSOP,			/* the operation of dc, ic and prfm, a name the instruction reads itself */
	A64F_PSTATE			/* a processor state field of msr #imm (daifset, spsel, ...) */
};

/*
 * Where an operand's value goes in the instruction word.
 */
enum a64_field_kind {
	A64FK_NONE,
	A64FK_RD,		/* bits 4:0 */
	A64FK_RN,		/* bits 9:5 */
	A64FK_RM,		/* bits 20:16 */
	A64FK_RT2,		/* bits 14:10 */
	A64FK_RS,		/* bits 20:16, the status register of store-exclusive */
	A64FK_RA,		/* bits 14:10, the addend of the multiply-add instructions */
	A64FK_RN_RM,		/* one register written in both Rn (bits 9:5) and Rm (bits 20:16) */
	A64FK_IMM12,		/* bits 21:10, value / scale, with bit 22 the lsl #12 flag for add/sub */
	A64FK_IMM9,		/* bits 20:12, signed */
	A64FK_IMM7,		/* bits 21:15, signed, value / scale */
	A64FK_IMM16_HW,		/* bits 20:5 and hw in 22:21 */
	A64FK_BITMASK,		/* N at 22, immr at 21:16, imms at 15:10 */
	A64FK_SHIFT,		/* type at 23:22, amount at 15:10 */
	A64FK_EXTEND,		/* option at 15:13, amount at 12:10; lsl is the extension of the full width */
	A64FK_EXTEND_W,		/* the same for the 32-bit index of a 64-bit instruction (no uxtx, sxtx or lsl) */
	A64FK_UBFM_LSL,		/* lsl #n as immr = -n mod size, imms = size - 1 - n */
	A64FK_UBFM_LSR,		/* lsr/asr #n as immr = n, imms = size - 1 */
	A64FK_COND,		/* bits 15:12, inverted (cset, csetm, cinc, cinv and cneg stand for the opposite condition) */
	A64FK_COND_RAW,		/* bits 15:12 as written (csel, ccmp, fcsel and the others) */
	A64FK_NZCV,		/* bits 3:0, the flags of a conditional compare, 0 to 15 */
	A64FK_IMM5,		/* bits 20:16, the unsigned immediate of a conditional compare, 0 to 31 */
	A64FK_IMMR,		/* bits 21:16, immr of a bitfield move, below the register width */
	A64FK_IMMS,		/* bits 15:10, imms of a bitfield move or the lsb of extr, below the register width */
	A64FK_BFX_LSB,		/* the lsb of ubfx, sbfx and bfxil as immr */
	A64FK_BFX_WIDTH,	/* the width of ubfx, sbfx and bfxil as imms = lsb + width - 1 (immr already written) */
	A64FK_BFI_LSB,		/* the lsb of ubfiz, sbfiz, bfi and bfc as immr = -lsb mod width */
	A64FK_BFI_WIDTH,	/* the width of ubfiz, sbfiz, bfi and bfc as imms = width - 1 (immr already written) */
	A64FK_PRFOP,		/* bits 4:0, the operation of prfm: a name or an immediate from 0 to 31 */
	A64FK_LABEL26,		/* bits 25:0, (target - P) / 4 */
	A64FK_LABEL19,		/* bits 23:5 */
	A64FK_LABEL14,		/* bits 18:5 */
	A64FK_ADR,		/* immlo at 30:29, immhi at 23:5; adrp in pages */
	A64FK_SYSREG,		/* bits 20:5 */
	A64FK_CRM,		/* bits 11:8 (dmb and dsb option) */
	A64FK_HINT,		/* bits 11:5 (hint number, 0 to 127) */
	A64FK_SYSOP,		/* bits 18:5 (op1, CRn, CRm, op2 of dc and ic) */
	A64FK_IMM16_SVC,	/* bits 20:5 (svc, brk, hlt, dcps) */
	A64FK_PSTATE,		/* bits 18:5 (op1, CRn, op2 of msr #imm) */
	A64FK_CRM_IMM,		/* bits 11:8, a constant from 0 to 15 (msr #imm, and the barriers written with a number) */
	A64FK_BITPOS,		/* the bit tbz and tbnz test: bit 31 (b5) and bits 23:19 (b40), below the register width */
	A64FK_FIMM8,		/* bits 20:13, the 8 bits of a floating-point immediate */
	A64FK_FBITS,		/* bits 15:10, 64 minus the number of fraction bits of a fixed-point conversion */
	A64FK_IMM16_LOW,	/* bits 15:0 (udf) */
	A64FK_SY		/* no field: the option of isb, which must be sy */
};

/*
 * One encodable form of one mnemonic, a row of the constant table of forms.
 */
struct a64_form {
	const char *mnemonic;
	unsigned char operand_count;
	unsigned char operands[5];	/* enum a64_form_operand, written order */
	unsigned char fields[5];	/* enum a64_field_kind for each operand (a MEM operand fills Rn and its offset field) */
	unsigned char scale_log2;	/* load/store access size log2 (offset scaling), 0 otherwise */
	uint32_t base;			/* the fixed bits (sf, opc, size and op fields set for this form) */
};

/*
 * One condition name or alias and its code, for b.cond and cset.
 */
struct a64_condition_name {
	const char *name;		/* "eq", "ne", "hs", "cs", "lo", "cc", ... */
	unsigned char code;
};

/*
 * One register name and its id, size and kind, for the parser.
 */
struct a64_register_name {
	const char *name;
	cg_reg reg;
	unsigned char size;		/* 4, 8, 16 */
	unsigned char is_fp;
};

/*
 * One modifier written between colons in front of a symbol, and its number.
 */
struct a64_modifier_name {
	const char *name;
	unsigned number;
};

/*
 * One name of a barrier option and the CRm value it stands for.
 */
struct a64_barrier_name {
	const char *name;
	unsigned option;
};

/*
 * One instruction that stands for another when its last operand is a constant: the negated constant, or the complement.
 */
struct a64_immediate_alias {
	const char *mnemonic;
	const char *target;
	unsigned char position;		/* the operand that holds the constant */
	unsigned char inverted;		/* 1: the complement in the register width, 0: the negated value of a negative constant */
};

/*
 * One load or store with a scaled offset, and the one with an unscaled offset that stands for it when the offset does not fit the scaled field.
 */
struct a64_unscaled_alias {
	const char *mnemonic;
	const char *target;
	unsigned char size;		/* bytes of one access, 0 for the width of the register */
};

/*
 * One name of a system register and its encoded op0:op1:CRn:CRm:op2.
 */
struct a64_sysreg_name {
	const char *name;
	unsigned value;
};

/*
 * One operation of dc, ic, tlbi, at, bti, psb, tsb or prfm: the instruction
 * it belongs to, its name, its encoded value, and whether dc, ic, tlbi or at
 * takes a register after the name (the others have none).
 */
struct a64_sysop_name {
	const char *mnemonic;
	const char *name;
	unsigned value;
	unsigned takes_register;
};

/*
 * The operands of a family of the atomic instructions of Armv8.1.
 */
enum a64_atomic_kind {
	A64AK_LOAD,		/* Rs, Rt, [Xn]: the ld<op> family and swp */
	A64AK_CAS,		/* Rs, Rt, [Xn]: cas */
	A64AK_CASP,		/* Rs, Rs+1, Rt, Rt+1, [Xn]: casp */
	A64AK_STORE		/* Rs, [Xn]: the st<op> family, the ld<op> family with the zero register as Rt */
};

/*
 * One family of the atomic instructions of Armv8.1 (FEAT_LSE): the name its
 * mnemonics start with, and the word of the form of one byte (of the 32-bit
 * pair for casp) without acquire and release, its registers clear.
 */
struct a64_atomic_op {
	const char *name;
	uint32_t base;
	unsigned char kind;		/* enum a64_atomic_kind */
};

/*
 * The forms, grouped by mnemonic, in the order the matcher tries them; the
 * first match wins (an immediate form before the register form of the same mnemonic).
 *
 * The mnemonic "b.cond" stands for b.eq, b.ne and the others: the
 * condition is the suffix the instruction was written with.  The aliases
 * (cmp, mov of registers, lsl by an immediate and the others) have their own
 * rows with the fixed bits of the instruction they stand for already set.
 */
static const struct a64_form a64_forms[] = {
	/*
	 * MOVZ, MOVK and MOVN (wide immediate), 32-bit and 64-bit: hw is the shift of the 16-bit immediate in units of 16 bits.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "movz", 3, { A64F_X, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_IMM16_HW, A64FK_NONE, 0, 0 }, 0, 0xD2800000U },
	{ "movz", 3, { A64F_W, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_IMM16_HW, A64FK_NONE, 0, 0 }, 0, 0x52800000U },
	{ "movk", 3, { A64F_X, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_IMM16_HW, A64FK_NONE, 0, 0 }, 0, 0xF2800000U },
	{ "movk", 3, { A64F_W, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_IMM16_HW, A64FK_NONE, 0, 0 }, 0, 0x72800000U },
	{ "movn", 3, { A64F_X, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_IMM16_HW, A64FK_NONE, 0, 0 }, 0, 0x92800000U },
	{ "movn", 3, { A64F_W, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_IMM16_HW, A64FK_NONE, 0, 0 }, 0, 0x12800000U },

	/*
	 * ADD and SUB: immediate, shifted register, and extended register (with a 32-bit or a 64-bit
	 * index; the default extension, and lsl, of a form that names the stack pointer is UXTX or UXTW).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "add", 4, { A64F_XSP, A64F_XSP, A64F_IMM, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMM12, A64FK_NONE, 0 }, 0, 0x91000000U },
	{ "add", 4, { A64F_WSP, A64F_WSP, A64F_IMM, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMM12, A64FK_NONE, 0 }, 0, 0x11000000U },
	{ "add", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x8B000000U },
	{ "add", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x0B000000U },
	{ "add", 4, { A64F_XSP, A64F_XSP, A64F_W, A64F_EXTEND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND_W, 0 }, 0, 0x8B200000U },
	{ "add", 4, { A64F_XSP, A64F_XSP, A64F_X, A64F_EXTEND_OPT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND, 0 }, 0, 0x8B206000U },
	{ "add", 4, { A64F_WSP, A64F_WSP, A64F_W, A64F_EXTEND_OPT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND, 0 }, 0, 0x0B204000U },
	{ "sub", 4, { A64F_XSP, A64F_XSP, A64F_IMM, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMM12, A64FK_NONE, 0 }, 0, 0xD1000000U },
	{ "sub", 4, { A64F_WSP, A64F_WSP, A64F_IMM, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMM12, A64FK_NONE, 0 }, 0, 0x51000000U },
	{ "sub", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0xCB000000U },
	{ "sub", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x4B000000U },
	{ "sub", 4, { A64F_XSP, A64F_XSP, A64F_W, A64F_EXTEND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND_W, 0 }, 0, 0xCB200000U },
	{ "sub", 4, { A64F_XSP, A64F_XSP, A64F_X, A64F_EXTEND_OPT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND, 0 }, 0, 0xCB206000U },
	{ "sub", 4, { A64F_WSP, A64F_WSP, A64F_W, A64F_EXTEND_OPT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND, 0 }, 0, 0x4B204000U },

	/*
	 * ADDS and SUBS: immediate, shifted register and extended register.  The
	 * destination is the zero register at 31; the first source may be the stack pointer
	 * in the immediate and the extended forms.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "adds", 4, { A64F_X, A64F_XSP, A64F_IMM, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMM12, A64FK_NONE, 0 }, 0, 0xB1000000U },
	{ "adds", 4, { A64F_W, A64F_WSP, A64F_IMM, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMM12, A64FK_NONE, 0 }, 0, 0x31000000U },
	{ "adds", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0xAB000000U },
	{ "adds", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x2B000000U },
	{ "adds", 4, { A64F_X, A64F_XSP, A64F_W, A64F_EXTEND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND_W, 0 }, 0, 0xAB200000U },
	{ "adds", 4, { A64F_X, A64F_XSP, A64F_X, A64F_EXTEND_OPT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND, 0 }, 0, 0xAB206000U },
	{ "adds", 4, { A64F_W, A64F_WSP, A64F_W, A64F_EXTEND_OPT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND, 0 }, 0, 0x2B204000U },
	{ "subs", 4, { A64F_X, A64F_XSP, A64F_IMM, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMM12, A64FK_NONE, 0 }, 0, 0xF1000000U },
	{ "subs", 4, { A64F_W, A64F_WSP, A64F_IMM, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMM12, A64FK_NONE, 0 }, 0, 0x71000000U },
	{ "subs", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0xEB000000U },
	{ "subs", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x6B000000U },
	{ "subs", 4, { A64F_X, A64F_XSP, A64F_W, A64F_EXTEND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND_W, 0 }, 0, 0xEB200000U },
	{ "subs", 4, { A64F_X, A64F_XSP, A64F_X, A64F_EXTEND_OPT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND, 0 }, 0, 0xEB206000U },
	{ "subs", 4, { A64F_W, A64F_WSP, A64F_W, A64F_EXTEND_OPT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_EXTEND, 0 }, 0, 0x6B204000U },

	/*
	 * CMP and CMN: the aliases of SUBS and ADDS with the destination register ZR (immediate, shifted register and extended register).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "cmp", 3, { A64F_XSP, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_IMM12, A64FK_NONE, 0, 0 }, 0, 0xF100001FU },
	{ "cmp", 3, { A64F_WSP, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_IMM12, A64FK_NONE, 0, 0 }, 0, 0x7100001FU },
	{ "cmp", 3, { A64F_X, A64F_X, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0xEB00001FU },
	{ "cmp", 3, { A64F_W, A64F_W, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0x6B00001FU },
	{ "cmn", 3, { A64F_XSP, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_IMM12, A64FK_NONE, 0, 0 }, 0, 0xB100001FU },
	{ "cmn", 3, { A64F_WSP, A64F_IMM, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_IMM12, A64FK_NONE, 0, 0 }, 0, 0x3100001FU },
	{ "cmn", 3, { A64F_X, A64F_X, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0xAB00001FU },
	{ "cmn", 3, { A64F_W, A64F_W, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0x2B00001FU },
	{ "cmp", 3, { A64F_XSP, A64F_W, A64F_EXTEND, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_EXTEND_W, 0, 0 }, 0, 0xEB20001FU },
	{ "cmp", 3, { A64F_XSP, A64F_X, A64F_EXTEND_OPT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_EXTEND, 0, 0 }, 0, 0xEB20601FU },
	{ "cmp", 3, { A64F_WSP, A64F_W, A64F_EXTEND_OPT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_EXTEND, 0, 0 }, 0, 0x6B20401FU },
	{ "cmn", 3, { A64F_XSP, A64F_W, A64F_EXTEND, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_EXTEND_W, 0, 0 }, 0, 0xAB20001FU },
	{ "cmn", 3, { A64F_XSP, A64F_X, A64F_EXTEND_OPT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_EXTEND, 0, 0 }, 0, 0xAB20601FU },
	{ "cmn", 3, { A64F_WSP, A64F_W, A64F_EXTEND_OPT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_EXTEND, 0, 0 }, 0, 0x2B20401FU },

	/*
	 * AND, ORR and EOR: bitmask immediate (the destination may be the stack pointer) and shifted register.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "and", 3, { A64F_XSP, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_BITMASK, 0, 0 }, 0, 0x92000000U },
	{ "and", 3, { A64F_WSP, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_BITMASK, 0, 0 }, 0, 0x12000000U },
	{ "and", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x8A000000U },
	{ "and", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x0A000000U },
	{ "orr", 3, { A64F_XSP, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_BITMASK, 0, 0 }, 0, 0xB2000000U },
	{ "orr", 3, { A64F_WSP, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_BITMASK, 0, 0 }, 0, 0x32000000U },
	{ "orr", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0xAA000000U },
	{ "orr", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x2A000000U },
	{ "eor", 3, { A64F_XSP, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_BITMASK, 0, 0 }, 0, 0xD2000000U },
	{ "eor", 3, { A64F_WSP, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_BITMASK, 0, 0 }, 0, 0x52000000U },
	{ "eor", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0xCA000000U },
	{ "eor", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x4A000000U },

	/*
	 * ANDS (bitmask immediate and shifted register; the destination is the zero register at 31),
	 * and BIC, BICS, ORN and EON, the shifted register forms with the second source inverted.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ands", 3, { A64F_X, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_BITMASK, 0, 0 }, 0, 0xF2000000U },
	{ "ands", 3, { A64F_W, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_BITMASK, 0, 0 }, 0, 0x72000000U },
	{ "ands", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0xEA000000U },
	{ "ands", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x6A000000U },
	{ "bic", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x8A200000U },
	{ "bic", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x0A200000U },
	{ "bics", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0xEA200000U },
	{ "bics", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x6A200000U },
	{ "orn", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0xAA200000U },
	{ "orn", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x2A200000U },
	{ "eon", 4, { A64F_X, A64F_X, A64F_X, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0xCA200000U },
	{ "eon", 4, { A64F_W, A64F_W, A64F_W, A64F_SHIFT, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_SHIFT, 0 }, 0, 0x4A200000U },

	/*
	 * TST: the alias of ANDS with the destination register ZR.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "tst", 2, { A64F_X, A64F_IMM, 0, 0, 0 }, { A64FK_RN, A64FK_BITMASK, 0, 0, 0 }, 0, 0xF200001FU },
	{ "tst", 2, { A64F_W, A64F_IMM, 0, 0, 0 }, { A64FK_RN, A64FK_BITMASK, 0, 0, 0 }, 0, 0x7200001FU },
	{ "tst", 3, { A64F_X, A64F_X, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0xEA00001FU },
	{ "tst", 3, { A64F_W, A64F_W, A64F_SHIFT, 0, 0 }, { A64FK_RN, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0x6A00001FU },

	/*
	 * MOV between registers: the alias of ORR (shifted register) with Rn = ZR, and between a register and the stack pointer the alias of ADD (immediate) with imm 0.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "mov", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0xAA0003E0U },
	{ "mov", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0x2A0003E0U },
	{ "mov", 2, { A64F_XSP, A64F_XSP, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x91000000U },
	{ "mov", 2, { A64F_WSP, A64F_WSP, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x11000000U },

	/*
	 * MVN (alias of ORN with Rn = ZR), NEG and NEGS (aliases of SUB and SUBS shifted with Rn = ZR) and MUL (alias of MADD with Ra = ZR).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "mvn", 3, { A64F_X, A64F_X, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0xAA2003E0U },
	{ "mvn", 3, { A64F_W, A64F_W, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0x2A2003E0U },
	{ "neg", 3, { A64F_X, A64F_X, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0xCB0003E0U },
	{ "neg", 3, { A64F_W, A64F_W, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0x4B0003E0U },
	{ "negs", 3, { A64F_X, A64F_X, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0xEB0003E0U },
	{ "negs", 3, { A64F_W, A64F_W, A64F_SHIFT, 0, 0 }, { A64FK_RD, A64FK_RM, A64FK_SHIFT, 0, 0 }, 0, 0x6B0003E0U },
	{ "mul", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9B007C00U },
	{ "mul", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1B007C00U },

	/*
	 * ADC, ADCS, SBC and SBCS, and NGC and NGCS (aliases of SBC and SBCS with Rn = ZR).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "adc", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9A000000U },
	{ "adc", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1A000000U },
	{ "adcs", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0xBA000000U },
	{ "adcs", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x3A000000U },
	{ "sbc", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0xDA000000U },
	{ "sbc", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x5A000000U },
	{ "sbcs", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0xFA000000U },
	{ "sbcs", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x7A000000U },
	{ "ngc", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0xDA0003E0U },
	{ "ngc", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0x5A0003E0U },
	{ "ngcs", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0xFA0003E0U },
	{ "ngcs", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0x7A0003E0U },

	/*
	 * SDIV and UDIV.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "sdiv", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC00C00U },
	{ "sdiv", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC00C00U },
	{ "udiv", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC00800U },
	{ "udiv", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC00800U },

	/*
	 * LSLV, LSRV, ASRV and RORV (the shifts by a register under their own names), and CRC32B to CRC32CX
	 * (the 64-bit ones take a 64-bit data register and a 32-bit accumulator).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "lslv", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC02000U },
	{ "lslv", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC02000U },
	{ "lsrv", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC02400U },
	{ "lsrv", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC02400U },
	{ "asrv", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC02800U },
	{ "asrv", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC02800U },
	{ "rorv", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC02C00U },
	{ "rorv", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC02C00U },
	{ "crc32b", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC04000U },
	{ "crc32h", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC04400U },
	{ "crc32w", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC04800U },
	{ "crc32cb", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC05000U },
	{ "crc32ch", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC05400U },
	{ "crc32cw", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC05800U },
	{ "crc32x", 3, { A64F_W, A64F_W, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC04C00U },
	{ "crc32cx", 3, { A64F_W, A64F_W, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC05C00U },

	/*
	 * MADD and MSUB, MNEG (alias of MSUB with Ra = ZR), SMADDL, SMSUBL, UMADDL and UMSUBL, their aliases SMULL,
	 * SMNEGL, UMULL and UMNEGL with Ra = ZR, and SMULH and UMULH (Ra is 31).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "madd", 4, { A64F_X, A64F_X, A64F_X, A64F_X, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x9B000000U },
	{ "madd", 4, { A64F_W, A64F_W, A64F_W, A64F_W, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1B000000U },
	{ "msub", 4, { A64F_X, A64F_X, A64F_X, A64F_X, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x9B008000U },
	{ "msub", 4, { A64F_W, A64F_W, A64F_W, A64F_W, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1B008000U },
	{ "mneg", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9B00FC00U },
	{ "mneg", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1B00FC00U },
	{ "smaddl", 4, { A64F_X, A64F_W, A64F_W, A64F_X, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x9B200000U },
	{ "smsubl", 4, { A64F_X, A64F_W, A64F_W, A64F_X, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x9B208000U },
	{ "umaddl", 4, { A64F_X, A64F_W, A64F_W, A64F_X, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x9BA00000U },
	{ "umsubl", 4, { A64F_X, A64F_W, A64F_W, A64F_X, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x9BA08000U },
	{ "smull", 3, { A64F_X, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9B207C00U },
	{ "smnegl", 3, { A64F_X, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9B20FC00U },
	{ "umull", 3, { A64F_X, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9BA07C00U },
	{ "umnegl", 3, { A64F_X, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9BA0FC00U },
	{ "smulh", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9B407C00U },
	{ "umulh", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9BC07C00U },

	/*
	 * LSL, LSR and ASR: by immediate the aliases of UBFM and SBFM (immr and imms from the shift amount), by register LSLV, LSRV and ASRV.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "lsl", 3, { A64F_X, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_UBFM_LSL, 0, 0 }, 0, 0xD3400000U },
	{ "lsl", 3, { A64F_W, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_UBFM_LSL, 0, 0 }, 0, 0x53000000U },
	{ "lsl", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC02000U },
	{ "lsl", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC02000U },
	{ "lsr", 3, { A64F_X, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_UBFM_LSR, 0, 0 }, 0, 0xD3400000U },
	{ "lsr", 3, { A64F_W, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_UBFM_LSR, 0, 0 }, 0, 0x53000000U },
	{ "lsr", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC02400U },
	{ "lsr", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC02400U },
	{ "asr", 3, { A64F_X, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_UBFM_LSR, 0, 0 }, 0, 0x93400000U },
	{ "asr", 3, { A64F_W, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_UBFM_LSR, 0, 0 }, 0, 0x13000000U },
	{ "asr", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC02800U },
	{ "asr", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC02800U },

	/*
	 * ROR: by an immediate the alias of EXTR with Rn = Rm, by a register RORV; and EXTR.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ror", 3, { A64F_X, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN_RM, A64FK_IMMS, 0, 0 }, 0, 0x93C00000U },
	{ "ror", 3, { A64F_W, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN_RM, A64FK_IMMS, 0, 0 }, 0, 0x13800000U },
	{ "ror", 3, { A64F_X, A64F_X, A64F_X, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x9AC02C00U },
	{ "ror", 3, { A64F_W, A64F_W, A64F_W, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1AC02C00U },
	{ "extr", 4, { A64F_X, A64F_X, A64F_X, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_IMMS, 0 }, 0, 0x93C00000U },
	{ "extr", 4, { A64F_W, A64F_W, A64F_W, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_IMMS, 0 }, 0, 0x13800000U },

	/*
	 * SXTB, SXTH, SXTW, UXTB and UXTH: the aliases of SBFM and UBFM with immr = 0 and imms = 7, 15 or 31.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "sxtb", 2, { A64F_X, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x93401C00U },
	{ "sxtb", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x13001C00U },
	{ "sxth", 2, { A64F_X, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x93403C00U },
	{ "sxth", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x13003C00U },
	{ "sxtw", 2, { A64F_X, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x93407C00U },
	{ "uxtb", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x53001C00U },
	{ "uxth", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x53003C00U },

	/*
	 * SBFM, BFM and UBFM, and their aliases: SBFX, BFXIL and UBFX (immr = lsb, imms = lsb + width - 1), SBFIZ,
	 * BFI and UBFIZ (immr = -lsb mod the register width, imms = width - 1), and BFC (BFM with Rn = ZR).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "sbfm", 4, { A64F_X, A64F_X, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMMR, A64FK_IMMS, 0 }, 0, 0x93400000U },
	{ "sbfm", 4, { A64F_W, A64F_W, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMMR, A64FK_IMMS, 0 }, 0, 0x13000000U },
	{ "bfm", 4, { A64F_X, A64F_X, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMMR, A64FK_IMMS, 0 }, 0, 0xB3400000U },
	{ "bfm", 4, { A64F_W, A64F_W, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMMR, A64FK_IMMS, 0 }, 0, 0x33000000U },
	{ "ubfm", 4, { A64F_X, A64F_X, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMMR, A64FK_IMMS, 0 }, 0, 0xD3400000U },
	{ "ubfm", 4, { A64F_W, A64F_W, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_IMMR, A64FK_IMMS, 0 }, 0, 0x53000000U },
	{ "sbfx", 4, { A64F_X, A64F_X, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFX_LSB, A64FK_BFX_WIDTH, 0 }, 0, 0x93400000U },
	{ "sbfx", 4, { A64F_W, A64F_W, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFX_LSB, A64FK_BFX_WIDTH, 0 }, 0, 0x13000000U },
	{ "bfxil", 4, { A64F_X, A64F_X, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFX_LSB, A64FK_BFX_WIDTH, 0 }, 0, 0xB3400000U },
	{ "bfxil", 4, { A64F_W, A64F_W, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFX_LSB, A64FK_BFX_WIDTH, 0 }, 0, 0x33000000U },
	{ "ubfx", 4, { A64F_X, A64F_X, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFX_LSB, A64FK_BFX_WIDTH, 0 }, 0, 0xD3400000U },
	{ "ubfx", 4, { A64F_W, A64F_W, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFX_LSB, A64FK_BFX_WIDTH, 0 }, 0, 0x53000000U },
	{ "sbfiz", 4, { A64F_X, A64F_X, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFI_LSB, A64FK_BFI_WIDTH, 0 }, 0, 0x93400000U },
	{ "sbfiz", 4, { A64F_W, A64F_W, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFI_LSB, A64FK_BFI_WIDTH, 0 }, 0, 0x13000000U },
	{ "bfi", 4, { A64F_X, A64F_X, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFI_LSB, A64FK_BFI_WIDTH, 0 }, 0, 0xB3400000U },
	{ "bfi", 4, { A64F_W, A64F_W, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFI_LSB, A64FK_BFI_WIDTH, 0 }, 0, 0x33000000U },
	{ "ubfiz", 4, { A64F_X, A64F_X, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFI_LSB, A64FK_BFI_WIDTH, 0 }, 0, 0xD3400000U },
	{ "ubfiz", 4, { A64F_W, A64F_W, A64F_IMM, A64F_IMM, 0 }, { A64FK_RD, A64FK_RN, A64FK_BFI_LSB, A64FK_BFI_WIDTH, 0 }, 0, 0x53000000U },
	{ "bfc", 3, { A64F_X, A64F_IMM, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_BFI_LSB, A64FK_BFI_WIDTH, 0, 0 }, 0, 0xB34003E0U },
	{ "bfc", 3, { A64F_W, A64F_IMM, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_BFI_LSB, A64FK_BFI_WIDTH, 0, 0 }, 0, 0x330003E0U },

	/*
	 * REV and REV16.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "rev", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xDAC00C00U },
	{ "rev", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x5AC00800U },
	{ "rev16", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xDAC00400U },
	{ "rev16", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x5AC00400U },

	/*
	 * RBIT, REV32, REV64 (the other name of REV of a 64-bit register), CLZ and CLS.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "rbit", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xDAC00000U },
	{ "rbit", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x5AC00000U },
	{ "rev32", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xDAC00800U },
	{ "rev64", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xDAC00C00U },
	{ "clz", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xDAC01000U },
	{ "clz", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x5AC01000U },
	{ "cls", 2, { A64F_X, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xDAC01400U },
	{ "cls", 2, { A64F_W, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x5AC01400U },

	/*
	 * CSET: the alias of CSINC Rd, ZR, ZR with the condition inverted.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "cset", 2, { A64F_X, A64F_COND, 0, 0, 0 }, { A64FK_RD, A64FK_COND, 0, 0, 0 }, 0, 0x9A9F07E0U },
	{ "cset", 2, { A64F_W, A64F_COND, 0, 0, 0 }, { A64FK_RD, A64FK_COND, 0, 0, 0 }, 0, 0x1A9F07E0U },

	/*
	 * CSEL, CSINC, CSINV and CSNEG; CSETM (CSINV Rd, ZR, ZR with the condition inverted); CINC, CINV and CNEG
	 * (CSINC, CSINV and CSNEG with Rn = Rm and the condition inverted); CCMN and CCMP, immediate and register.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "csel", 4, { A64F_X, A64F_X, A64F_X, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0x9A800000U },
	{ "csel", 4, { A64F_W, A64F_W, A64F_W, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0x1A800000U },
	{ "csinc", 4, { A64F_X, A64F_X, A64F_X, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0x9A800400U },
	{ "csinc", 4, { A64F_W, A64F_W, A64F_W, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0x1A800400U },
	{ "csinv", 4, { A64F_X, A64F_X, A64F_X, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0xDA800000U },
	{ "csinv", 4, { A64F_W, A64F_W, A64F_W, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0x5A800000U },
	{ "csneg", 4, { A64F_X, A64F_X, A64F_X, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0xDA800400U },
	{ "csneg", 4, { A64F_W, A64F_W, A64F_W, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0x5A800400U },
	{ "csetm", 2, { A64F_X, A64F_COND, 0, 0, 0 }, { A64FK_RD, A64FK_COND, 0, 0, 0 }, 0, 0xDA9F03E0U },
	{ "csetm", 2, { A64F_W, A64F_COND, 0, 0, 0 }, { A64FK_RD, A64FK_COND, 0, 0, 0 }, 0, 0x5A9F03E0U },
	{ "cinc", 3, { A64F_X, A64F_X, A64F_COND, 0, 0 }, { A64FK_RD, A64FK_RN_RM, A64FK_COND, 0, 0 }, 0, 0x9A800400U },
	{ "cinc", 3, { A64F_W, A64F_W, A64F_COND, 0, 0 }, { A64FK_RD, A64FK_RN_RM, A64FK_COND, 0, 0 }, 0, 0x1A800400U },
	{ "cinv", 3, { A64F_X, A64F_X, A64F_COND, 0, 0 }, { A64FK_RD, A64FK_RN_RM, A64FK_COND, 0, 0 }, 0, 0xDA800000U },
	{ "cinv", 3, { A64F_W, A64F_W, A64F_COND, 0, 0 }, { A64FK_RD, A64FK_RN_RM, A64FK_COND, 0, 0 }, 0, 0x5A800000U },
	{ "cneg", 3, { A64F_X, A64F_X, A64F_COND, 0, 0 }, { A64FK_RD, A64FK_RN_RM, A64FK_COND, 0, 0 }, 0, 0xDA800400U },
	{ "cneg", 3, { A64F_W, A64F_W, A64F_COND, 0, 0 }, { A64FK_RD, A64FK_RN_RM, A64FK_COND, 0, 0 }, 0, 0x5A800400U },
	{ "ccmn", 4, { A64F_X, A64F_IMM, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_IMM5, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0xBA400800U },
	{ "ccmn", 4, { A64F_W, A64F_IMM, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_IMM5, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0x3A400800U },
	{ "ccmn", 4, { A64F_X, A64F_X, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_RM, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0xBA400000U },
	{ "ccmn", 4, { A64F_W, A64F_W, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_RM, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0x3A400000U },
	{ "ccmp", 4, { A64F_X, A64F_IMM, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_IMM5, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0xFA400800U },
	{ "ccmp", 4, { A64F_W, A64F_IMM, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_IMM5, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0x7A400800U },
	{ "ccmp", 4, { A64F_X, A64F_X, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_RM, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0xFA400000U },
	{ "ccmp", 4, { A64F_W, A64F_W, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_RM, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0x7A400000U },

	/*
	 * LDR and STR of a general register: unsigned scaled offset, pre-index, post-index and register offset (option 011, LSL, S = 1 when the index is scaled).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldr", 2, { A64F_X, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 3, 0xF9400000U },
	{ "ldr", 2, { A64F_W, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 2, 0xB9400000U },
	{ "ldr", 2, { A64F_X, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 3, 0xF8400C00U },
	{ "ldr", 2, { A64F_W, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xB8400C00U },
	{ "ldr", 2, { A64F_X, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 3, 0xF8400400U },
	{ "ldr", 2, { A64F_W, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xB8400400U },
	{ "ldr", 2, { A64F_X, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 3, 0xF8606800U },
	{ "ldr", 2, { A64F_W, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 2, 0xB8606800U },
	{ "str", 2, { A64F_X, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 3, 0xF9000000U },
	{ "str", 2, { A64F_W, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 2, 0xB9000000U },
	{ "str", 2, { A64F_X, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 3, 0xF8000C00U },
	{ "str", 2, { A64F_W, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xB8000C00U },
	{ "str", 2, { A64F_X, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 3, 0xF8000400U },
	{ "str", 2, { A64F_W, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xB8000400U },
	{ "str", 2, { A64F_X, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 3, 0xF8206800U },
	{ "str", 2, { A64F_W, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 2, 0xB8206800U },

	/*
	 * LDR and STR of a scalar floating-point register (S, D, Q): the same four addressing forms.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldr", 2, { A64F_S, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 2, 0xBD400000U },
	{ "ldr", 2, { A64F_D, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 3, 0xFD400000U },
	{ "ldr", 2, { A64F_Q, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 4, 0x3DC00000U },
	{ "ldr", 2, { A64F_S, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xBC400C00U },
	{ "ldr", 2, { A64F_D, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 3, 0xFC400C00U },
	{ "ldr", 2, { A64F_Q, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 4, 0x3CC00C00U },
	{ "ldr", 2, { A64F_S, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xBC400400U },
	{ "ldr", 2, { A64F_D, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 3, 0xFC400400U },
	{ "ldr", 2, { A64F_Q, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 4, 0x3CC00400U },
	{ "ldr", 2, { A64F_S, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 2, 0xBC606800U },
	{ "ldr", 2, { A64F_D, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 3, 0xFC606800U },
	{ "ldr", 2, { A64F_Q, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 4, 0x3CE06800U },
	{ "str", 2, { A64F_S, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 2, 0xBD000000U },
	{ "str", 2, { A64F_D, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 3, 0xFD000000U },
	{ "str", 2, { A64F_Q, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 4, 0x3D800000U },
	{ "str", 2, { A64F_S, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xBC000C00U },
	{ "str", 2, { A64F_D, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 3, 0xFC000C00U },
	{ "str", 2, { A64F_Q, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 4, 0x3C800C00U },
	{ "str", 2, { A64F_S, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xBC000400U },
	{ "str", 2, { A64F_D, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 3, 0xFC000400U },
	{ "str", 2, { A64F_Q, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 4, 0x3C800400U },
	{ "str", 2, { A64F_S, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 2, 0xBC206800U },
	{ "str", 2, { A64F_D, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 3, 0xFC206800U },
	{ "str", 2, { A64F_Q, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 4, 0x3CA06800U },
	{ "ldr", 2, { A64F_B, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 0, 0x3D400000U },
	{ "ldr", 2, { A64F_B, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x3C400C00U },
	{ "ldr", 2, { A64F_B, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x3C400400U },
	{ "ldr", 2, { A64F_B, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0x3C606800U },
	{ "str", 2, { A64F_B, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 0, 0x3D000000U },
	{ "str", 2, { A64F_B, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x3C000C00U },
	{ "str", 2, { A64F_B, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x3C000400U },
	{ "str", 2, { A64F_B, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0x3C206800U },
	{ "ldr", 2, { A64F_H, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 1, 0x7D400000U },
	{ "ldr", 2, { A64F_H, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x7C400C00U },
	{ "ldr", 2, { A64F_H, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x7C400400U },
	{ "ldr", 2, { A64F_H, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 1, 0x7C606800U },
	{ "str", 2, { A64F_H, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 1, 0x7D000000U },
	{ "str", 2, { A64F_H, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x7C000C00U },
	{ "str", 2, { A64F_H, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x7C000400U },
	{ "str", 2, { A64F_H, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 1, 0x7C206800U },

	/*
	 * LDRB, LDRH, STRB and STRH: unsigned scaled offset, pre-index, post-index and register offset.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldrb", 2, { A64F_W, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 0, 0x39400000U },
	{ "ldrb", 2, { A64F_W, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38400C00U },
	{ "ldrb", 2, { A64F_W, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38400400U },
	{ "ldrb", 2, { A64F_W, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0x38606800U },
	{ "strb", 2, { A64F_W, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 0, 0x39000000U },
	{ "strb", 2, { A64F_W, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38000C00U },
	{ "strb", 2, { A64F_W, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38000400U },
	{ "strb", 2, { A64F_W, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0x38206800U },
	{ "ldrh", 2, { A64F_W, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 1, 0x79400000U },
	{ "ldrh", 2, { A64F_W, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x78400C00U },
	{ "ldrh", 2, { A64F_W, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x78400400U },
	{ "ldrh", 2, { A64F_W, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 1, 0x78606800U },
	{ "strh", 2, { A64F_W, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 1, 0x79000000U },
	{ "strh", 2, { A64F_W, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x78000C00U },
	{ "strh", 2, { A64F_W, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x78000400U },
	{ "strh", 2, { A64F_W, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 1, 0x78206800U },

	/*
	 * LDRSW: unsigned scaled offset, pre-index, post-index and register offset.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldrsw", 2, { A64F_X, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 2, 0xB9800000U },
	{ "ldrsw", 2, { A64F_X, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xB8800C00U },
	{ "ldrsw", 2, { A64F_X, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 2, 0xB8800400U },
	{ "ldrsw", 2, { A64F_X, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 2, 0xB8A06800U },

	/*
	 * LDRSB and LDRSH into a 64-bit or a 32-bit register, and PRFM (the operation is a name or an immediate in the
	 * place of Rt): unsigned scaled offset, pre-index, post-index and register offset.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldrsb", 2, { A64F_X, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 0, 0x39800000U },
	{ "ldrsb", 2, { A64F_X, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38800C00U },
	{ "ldrsb", 2, { A64F_X, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38800400U },
	{ "ldrsb", 2, { A64F_X, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0x38A06800U },
	{ "ldrsb", 2, { A64F_W, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 0, 0x39C00000U },
	{ "ldrsb", 2, { A64F_W, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38C00C00U },
	{ "ldrsb", 2, { A64F_W, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38C00400U },
	{ "ldrsb", 2, { A64F_W, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 0, 0x38E06800U },
	{ "ldrsh", 2, { A64F_X, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 1, 0x79800000U },
	{ "ldrsh", 2, { A64F_X, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x78800C00U },
	{ "ldrsh", 2, { A64F_X, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x78800400U },
	{ "ldrsh", 2, { A64F_X, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 1, 0x78A06800U },
	{ "ldrsh", 2, { A64F_W, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_RD, A64FK_IMM12, 0, 0, 0 }, 1, 0x79C00000U },
	{ "ldrsh", 2, { A64F_W, A64F_MEM_PRE, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x78C00C00U },
	{ "ldrsh", 2, { A64F_W, A64F_MEM_POST, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 1, 0x78C00400U },
	{ "ldrsh", 2, { A64F_W, A64F_MEM_REG, 0, 0, 0 }, { A64FK_RD, A64FK_RM, 0, 0, 0 }, 1, 0x78E06800U },
	{ "prfm", 2, { A64F_SYSOP, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_PRFOP, A64FK_IMM12, 0, 0, 0 }, 3, 0xF9800000U },
	{ "prfm", 2, { A64F_IMM, A64F_MEM_UOFF, 0, 0, 0 }, { A64FK_PRFOP, A64FK_IMM12, 0, 0, 0 }, 3, 0xF9800000U },
	{ "prfm", 2, { A64F_SYSOP, A64F_MEM_REG, 0, 0, 0 }, { A64FK_PRFOP, A64FK_RM, 0, 0, 0 }, 3, 0xF8A06800U },
	{ "prfm", 2, { A64F_IMM, A64F_MEM_REG, 0, 0, 0 }, { A64FK_PRFOP, A64FK_RM, 0, 0, 0 }, 3, 0xF8A06800U },

	/*
	 * LDUR, STUR, LDURB, STURB, LDURH, STURH and LDURSW: the unscaled signed 9-bit offset.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldur", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xF8400000U },
	{ "ldur", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xB8400000U },
	{ "stur", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xF8000000U },
	{ "stur", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xB8000000U },
	{ "ldur", 2, { A64F_S, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xBC400000U },
	{ "ldur", 2, { A64F_D, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xFC400000U },
	{ "ldur", 2, { A64F_Q, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x3CC00000U },
	{ "stur", 2, { A64F_S, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xBC000000U },
	{ "stur", 2, { A64F_D, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xFC000000U },
	{ "stur", 2, { A64F_Q, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x3C800000U },
	{ "ldurb", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38400000U },
	{ "sturb", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38000000U },
	{ "ldurh", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x78400000U },
	{ "sturh", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x78000000U },
	{ "ldursw", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xB8800000U },
	{ "ldur", 2, { A64F_B, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x3C400000U },
	{ "stur", 2, { A64F_B, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x3C000000U },
	{ "ldur", 2, { A64F_H, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x7C400000U },
	{ "stur", 2, { A64F_H, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x7C000000U },

	/*
	 * LDURSB, LDURSH and PRFUM: the unscaled signed 9-bit offset.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldursb", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38800000U },
	{ "ldursb", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38C00000U },
	{ "ldursh", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x78800000U },
	{ "ldursh", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x78C00000U },
	{ "prfum", 2, { A64F_SYSOP, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_PRFOP, A64FK_IMM9, 0, 0, 0 }, 0, 0xF8800000U },
	{ "prfum", 2, { A64F_IMM, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_PRFOP, A64FK_IMM9, 0, 0, 0 }, 0, 0xF8800000U },

	/*
	 * LDTR, STTR and their byte, halfword and sign-extending forms: the unprivileged accesses, with the unscaled signed 9-bit offset.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldtr", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xF8400800U },
	{ "ldtr", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xB8400800U },
	{ "sttr", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xF8000800U },
	{ "sttr", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xB8000800U },
	{ "ldtrb", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38400800U },
	{ "sttrb", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38000800U },
	{ "ldtrh", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x78400800U },
	{ "sttrh", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x78000800U },
	{ "ldtrsb", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38800800U },
	{ "ldtrsb", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x38C00800U },
	{ "ldtrsh", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x78800800U },
	{ "ldtrsh", 2, { A64F_W, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0x78C00800U },
	{ "ldtrsw", 2, { A64F_X, A64F_MEM_SOFF9, 0, 0, 0 }, { A64FK_RD, A64FK_IMM9, 0, 0, 0 }, 0, 0xB8800800U },

	/*
	 * LDP and STP of general and floating-point registers: signed offset, pre-index and post-index with the 7-bit offset scaled by the register size.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldp", 3, { A64F_X, A64F_X, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0xA9400000U },
	{ "ldp", 3, { A64F_W, A64F_W, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x29400000U },
	{ "ldp", 3, { A64F_X, A64F_X, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0xA9C00000U },
	{ "ldp", 3, { A64F_W, A64F_W, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x29C00000U },
	{ "ldp", 3, { A64F_X, A64F_X, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0xA8C00000U },
	{ "ldp", 3, { A64F_W, A64F_W, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x28C00000U },
	{ "stp", 3, { A64F_X, A64F_X, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0xA9000000U },
	{ "stp", 3, { A64F_W, A64F_W, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x29000000U },
	{ "stp", 3, { A64F_X, A64F_X, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0xA9800000U },
	{ "stp", 3, { A64F_W, A64F_W, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x29800000U },
	{ "stp", 3, { A64F_X, A64F_X, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0xA8800000U },
	{ "stp", 3, { A64F_W, A64F_W, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x28800000U },
	{ "ldp", 3, { A64F_S, A64F_S, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x2D400000U },
	{ "ldp", 3, { A64F_D, A64F_D, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0x6D400000U },
	{ "ldp", 3, { A64F_Q, A64F_Q, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 4, 0xAD400000U },
	{ "ldp", 3, { A64F_S, A64F_S, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x2DC00000U },
	{ "ldp", 3, { A64F_D, A64F_D, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0x6DC00000U },
	{ "ldp", 3, { A64F_Q, A64F_Q, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 4, 0xADC00000U },
	{ "ldp", 3, { A64F_S, A64F_S, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x2CC00000U },
	{ "ldp", 3, { A64F_D, A64F_D, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0x6CC00000U },
	{ "ldp", 3, { A64F_Q, A64F_Q, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 4, 0xACC00000U },
	{ "stp", 3, { A64F_S, A64F_S, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x2D000000U },
	{ "stp", 3, { A64F_D, A64F_D, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0x6D000000U },
	{ "stp", 3, { A64F_Q, A64F_Q, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 4, 0xAD000000U },
	{ "stp", 3, { A64F_S, A64F_S, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x2D800000U },
	{ "stp", 3, { A64F_D, A64F_D, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0x6D800000U },
	{ "stp", 3, { A64F_Q, A64F_Q, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 4, 0xAD800000U },
	{ "stp", 3, { A64F_S, A64F_S, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x2C800000U },
	{ "stp", 3, { A64F_D, A64F_D, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0x6C800000U },
	{ "stp", 3, { A64F_Q, A64F_Q, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 4, 0xAC800000U },

	/*
	 * LDNP and STNP (the pair with a non-temporal hint, signed offset only), and LDPSW: signed offset, pre-index and post-index.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldnp", 3, { A64F_X, A64F_X, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0xA8400000U },
	{ "ldnp", 3, { A64F_W, A64F_W, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x28400000U },
	{ "ldnp", 3, { A64F_S, A64F_S, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x2C400000U },
	{ "ldnp", 3, { A64F_D, A64F_D, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0x6C400000U },
	{ "ldnp", 3, { A64F_Q, A64F_Q, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 4, 0xAC400000U },
	{ "stnp", 3, { A64F_X, A64F_X, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0xA8000000U },
	{ "stnp", 3, { A64F_W, A64F_W, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x28000000U },
	{ "stnp", 3, { A64F_S, A64F_S, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x2C000000U },
	{ "stnp", 3, { A64F_D, A64F_D, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 3, 0x6C000000U },
	{ "stnp", 3, { A64F_Q, A64F_Q, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 4, 0xAC000000U },
	{ "ldpsw", 3, { A64F_X, A64F_X, A64F_MEM_PAIR, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x69400000U },
	{ "ldpsw", 3, { A64F_X, A64F_X, A64F_MEM_PRE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x69C00000U },
	{ "ldpsw", 3, { A64F_X, A64F_X, A64F_MEM_POST, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_IMM7, 0, 0 }, 2, 0x68C00000U },

	/*
	 * B, BL, B.cond (the condition is the suffix of the mnemonic), CBZ, CBNZ, TBZ, TBNZ, BR, BLR and RET.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "b", 1, { A64F_LABEL26, 0, 0, 0, 0 }, { A64FK_LABEL26, 0, 0, 0, 0 }, 0, 0x14000000U },
	{ "bl", 1, { A64F_LABEL26, 0, 0, 0, 0 }, { A64FK_LABEL26, 0, 0, 0, 0 }, 0, 0x94000000U },
	{ "b.cond", 1, { A64F_LABEL19, 0, 0, 0, 0 }, { A64FK_LABEL19, 0, 0, 0, 0 }, 0, 0x54000000U },
	{ "cbz", 2, { A64F_X, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0xB4000000U },
	{ "cbz", 2, { A64F_W, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0x34000000U },
	{ "cbnz", 2, { A64F_X, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0xB5000000U },
	{ "cbnz", 2, { A64F_W, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0x35000000U },
	{ "tbz", 3, { A64F_X, A64F_IMM, A64F_LABEL14, 0, 0 }, { A64FK_RD, A64FK_BITPOS, A64FK_LABEL14, 0, 0 }, 0, 0x36000000U },
	{ "tbz", 3, { A64F_W, A64F_IMM, A64F_LABEL14, 0, 0 }, { A64FK_RD, A64FK_BITPOS, A64FK_LABEL14, 0, 0 }, 0, 0x36000000U },
	{ "tbnz", 3, { A64F_X, A64F_IMM, A64F_LABEL14, 0, 0 }, { A64FK_RD, A64FK_BITPOS, A64FK_LABEL14, 0, 0 }, 0, 0x37000000U },
	{ "tbnz", 3, { A64F_W, A64F_IMM, A64F_LABEL14, 0, 0 }, { A64FK_RD, A64FK_BITPOS, A64FK_LABEL14, 0, 0 }, 0, 0x37000000U },
	{ "ldr", 2, { A64F_X, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0x58000000U },
	{ "ldr", 2, { A64F_W, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0x18000000U },
	{ "ldr", 2, { A64F_S, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0x1C000000U },
	{ "ldr", 2, { A64F_D, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0x5C000000U },
	{ "ldr", 2, { A64F_Q, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0x9C000000U },
	{ "ldrsw", 2, { A64F_X, A64F_LABEL19, 0, 0, 0 }, { A64FK_RD, A64FK_LABEL19, 0, 0, 0 }, 0, 0x98000000U },
	{ "prfm", 2, { A64F_SYSOP, A64F_LABEL19, 0, 0, 0 }, { A64FK_PRFOP, A64FK_LABEL19, 0, 0, 0 }, 0, 0xD8000000U },
	{ "prfm", 2, { A64F_IMM, A64F_LABEL19, 0, 0, 0 }, { A64FK_PRFOP, A64FK_LABEL19, 0, 0, 0 }, 0, 0xD8000000U },
	{ "br", 1, { A64F_X, 0, 0, 0, 0 }, { A64FK_RN, 0, 0, 0, 0 }, 0, 0xD61F0000U },
	{ "blr", 1, { A64F_X, 0, 0, 0, 0 }, { A64FK_RN, 0, 0, 0, 0 }, 0, 0xD63F0000U },
	{ "ret", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD65F03C0U },
	{ "ret", 1, { A64F_X, 0, 0, 0, 0 }, { A64FK_RN, 0, 0, 0, 0 }, 0, 0xD65F0000U },
	{ "eret", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD69F03E0U },

	/*
	 * ADR and ADRP: immlo at bits 30:29 and immhi at bits 23:5.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "adr", 2, { A64F_X, A64F_ADR, 0, 0, 0 }, { A64FK_RD, A64FK_ADR, 0, 0, 0 }, 0, 0x10000000U },
	{ "adrp", 2, { A64F_X, A64F_ADRP, 0, 0, 0 }, { A64FK_RD, A64FK_ADR, 0, 0, 0 }, 0, 0x90000000U },

	/*
	 * SVC, BRK, HVC, SMC, HLT, DCPS1 to DCPS3, DRPS, UDF, NOP, WFE (HINT #2), MRS and MSR (the system register fills bits 20:5), DMB and
	 * CLREX (CRm = 15 when written without an operand, or the constant written), and SSBB and PSSBB (DSB with CRm 0 and 4).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "svc", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_IMM16_SVC, 0, 0, 0, 0 }, 0, 0xD4000001U },
	{ "brk", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_IMM16_SVC, 0, 0, 0, 0 }, 0, 0xD4200000U },
	{ "hvc", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_IMM16_SVC, 0, 0, 0, 0 }, 0, 0xD4000002U },
	{ "smc", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_IMM16_SVC, 0, 0, 0, 0 }, 0, 0xD4000003U },
	{ "hlt", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_IMM16_SVC, 0, 0, 0, 0 }, 0, 0xD4400000U },
	{ "dcps1", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD4A00001U },
	{ "dcps1", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_IMM16_SVC, 0, 0, 0, 0 }, 0, 0xD4A00001U },
	{ "dcps2", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD4A00002U },
	{ "dcps2", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_IMM16_SVC, 0, 0, 0, 0 }, 0, 0xD4A00002U },
	{ "dcps3", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD4A00003U },
	{ "dcps3", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_IMM16_SVC, 0, 0, 0, 0 }, 0, 0xD4A00003U },
	{ "drps", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD6BF03E0U },
	{ "udf", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_IMM16_LOW, 0, 0, 0, 0 }, 0, 0x00000000U },
	{ "nop", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503201FU },
	{ "wfe", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503205FU },
	{ "mrs", 2, { A64F_X, A64F_SYSREG, 0, 0, 0 }, { A64FK_RD, A64FK_SYSREG, 0, 0, 0 }, 0, 0xD5200000U },
	{ "dmb", 1, { A64F_BARRIER, 0, 0, 0, 0 }, { A64FK_CRM, 0, 0, 0, 0 }, 0, 0xD50330BFU },
	{ "clrex", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD5033F5FU },
	{ "ssbb", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503309FU },
	{ "pssbb", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503349FU },
	{ "dmb", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_CRM_IMM, 0, 0, 0, 0 }, 0, 0xD50330BFU },
	{ "clrex", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_CRM_IMM, 0, 0, 0, 0 }, 0, 0xD503305FU },

	/*
	 * MSR (register), MSR (immediate), ISB, DSB (also with a constant CRm, and ISB with sy), the hint aliases YIELD, WFI, SEV and SEVL,
	 * HINT, and the SYS aliases DC, IC, TLBI and AT (Rt is 31 when the operation takes no register).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "msr", 2, { A64F_SYSREG, A64F_X, 0, 0, 0 }, { A64FK_SYSREG, A64FK_RD, 0, 0, 0 }, 0, 0xD5000000U },
	{ "msr", 2, { A64F_PSTATE, A64F_IMM, 0, 0, 0 }, { A64FK_PSTATE, A64FK_CRM_IMM, 0, 0, 0 }, 0, 0xD500001FU },
	{ "isb", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD5033FDFU },
	{ "dsb", 1, { A64F_BARRIER, 0, 0, 0, 0 }, { A64FK_CRM, 0, 0, 0, 0 }, 0, 0xD503309FU },
	{ "yield", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503203FU },
	{ "wfi", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503207FU },
	{ "sev", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503209FU },
	{ "sevl", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD50320BFU },
	{ "hint", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_HINT, 0, 0, 0, 0 }, 0, 0xD503201FU },
	{ "dsb", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_CRM_IMM, 0, 0, 0, 0 }, 0, 0xD503309FU },
	{ "isb", 1, { A64F_IMM, 0, 0, 0, 0 }, { A64FK_CRM_IMM, 0, 0, 0, 0 }, 0, 0xD50330DFU },
	{ "isb", 1, { A64F_BARRIER, 0, 0, 0, 0 }, { A64FK_SY, 0, 0, 0, 0 }, 0, 0xD5033FDFU },

	/*
	 * The other hints that have a name: HINT with the number CRm:op2 in bits 11:5.  The
	 * target of BTI and the CSYNC of PSB and TSB are names of the operation, as for dc and ic.
	 *
	 * Values referenced: [ARMARM] the HINT instruction description and the descriptions of
	 * DGH, XPACLRI, PACIA1716 and the other pointer authentication hints, ESB, PSB CSYNC,
	 * TSB CSYNC, CSDB and BTI (their CRm and op2).
	 */
	{ "dgh", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD50320DFU },
	{ "xpaclri", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD50320FFU },
	{ "pacia1716", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503211FU },
	{ "pacib1716", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503215FU },
	{ "autia1716", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503219FU },
	{ "autib1716", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD50321DFU },
	{ "esb", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503221FU },
	{ "csdb", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503229FU },
	{ "paciaz", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503231FU },
	{ "paciasp", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503233FU },
	{ "pacibz", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503235FU },
	{ "pacibsp", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503237FU },
	{ "autiaz", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503239FU },
	{ "autiasp", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD50323BFU },
	{ "autibz", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD50323DFU },
	{ "autibsp", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD50323FFU },
	{ "bti", 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0xD503241FU },
	{ "bti", 1, { A64F_SYSOP, 0, 0, 0, 0 }, { A64FK_SYSOP, 0, 0, 0, 0 }, 0, 0xD503201FU },
	{ "psb", 1, { A64F_SYSOP, 0, 0, 0, 0 }, { A64FK_SYSOP, 0, 0, 0, 0 }, 0, 0xD503201FU },
	{ "tsb", 1, { A64F_SYSOP, 0, 0, 0, 0 }, { A64FK_SYSOP, 0, 0, 0, 0 }, 0, 0xD503201FU },
	{ "dc", 2, { A64F_SYSOP, A64F_X, 0, 0, 0 }, { A64FK_SYSOP, A64FK_RD, 0, 0, 0 }, 0, 0xD5080000U },
	{ "ic", 2, { A64F_SYSOP, A64F_X, 0, 0, 0 }, { A64FK_SYSOP, A64FK_RD, 0, 0, 0 }, 0, 0xD5080000U },
	{ "ic", 1, { A64F_SYSOP, 0, 0, 0, 0 }, { A64FK_SYSOP, 0, 0, 0, 0 }, 0, 0xD508001FU },
	{ "tlbi", 2, { A64F_SYSOP, A64F_X, 0, 0, 0 }, { A64FK_SYSOP, A64FK_RD, 0, 0, 0 }, 0, 0xD5080000U },
	{ "tlbi", 1, { A64F_SYSOP, 0, 0, 0, 0 }, { A64FK_SYSOP, 0, 0, 0, 0 }, 0, 0xD508001FU },
	{ "at", 2, { A64F_SYSOP, A64F_X, 0, 0, 0 }, { A64FK_SYSOP, A64FK_RD, 0, 0, 0 }, 0, 0xD5080000U },

	/*
	 * Load-acquire, store-release and the exclusive pairs: LDAR, STLR, LDAXR, STLXR and their byte and halfword forms.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldar", 2, { A64F_X, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xC8DFFC00U },
	{ "ldar", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x88DFFC00U },
	{ "stlr", 2, { A64F_X, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xC89FFC00U },
	{ "stlr", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x889FFC00U },
	{ "ldaxr", 2, { A64F_X, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xC85FFC00U },
	{ "ldaxr", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x885FFC00U },
	{ "ldarb", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x08DFFC00U },
	{ "ldarh", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x48DFFC00U },
	{ "stlrb", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x089FFC00U },
	{ "stlrh", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x489FFC00U },
	{ "ldaxrb", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x085FFC00U },
	{ "ldaxrh", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x485FFC00U },
	{ "stlxr", 3, { A64F_W, A64F_X, A64F_MEM_BASE, 0, 0 }, { A64FK_RS, A64FK_RD, A64FK_RN, 0, 0 }, 0, 0xC800FC00U },
	{ "stlxr", 3, { A64F_W, A64F_W, A64F_MEM_BASE, 0, 0 }, { A64FK_RS, A64FK_RD, A64FK_RN, 0, 0 }, 0, 0x8800FC00U },
	{ "stlxrb", 3, { A64F_W, A64F_W, A64F_MEM_BASE, 0, 0 }, { A64FK_RS, A64FK_RD, A64FK_RN, 0, 0 }, 0, 0x0800FC00U },
	{ "stlxrh", 3, { A64F_W, A64F_W, A64F_MEM_BASE, 0, 0 }, { A64FK_RS, A64FK_RD, A64FK_RN, 0, 0 }, 0, 0x4800FC00U },

	/*
	 * The exclusives without acquire or release: LDXR, STXR and their byte and halfword forms; and the exclusive
	 * pairs LDXP, LDAXP, STXP and STLXP.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "ldxr", 2, { A64F_X, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0xC85F7C00U },
	{ "ldxr", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x885F7C00U },
	{ "ldxrb", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x085F7C00U },
	{ "ldxrh", 2, { A64F_W, A64F_MEM_BASE, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x485F7C00U },
	{ "stxr", 3, { A64F_W, A64F_X, A64F_MEM_BASE, 0, 0 }, { A64FK_RS, A64FK_RD, A64FK_RN, 0, 0 }, 0, 0xC8007C00U },
	{ "stxr", 3, { A64F_W, A64F_W, A64F_MEM_BASE, 0, 0 }, { A64FK_RS, A64FK_RD, A64FK_RN, 0, 0 }, 0, 0x88007C00U },
	{ "stxrb", 3, { A64F_W, A64F_W, A64F_MEM_BASE, 0, 0 }, { A64FK_RS, A64FK_RD, A64FK_RN, 0, 0 }, 0, 0x08007C00U },
	{ "stxrh", 3, { A64F_W, A64F_W, A64F_MEM_BASE, 0, 0 }, { A64FK_RS, A64FK_RD, A64FK_RN, 0, 0 }, 0, 0x48007C00U },
	{ "ldxp", 3, { A64F_X, A64F_X, A64F_MEM_BASE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_RN, 0, 0 }, 0, 0xC87F0000U },
	{ "ldxp", 3, { A64F_W, A64F_W, A64F_MEM_BASE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_RN, 0, 0 }, 0, 0x887F0000U },
	{ "ldaxp", 3, { A64F_X, A64F_X, A64F_MEM_BASE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_RN, 0, 0 }, 0, 0xC87F8000U },
	{ "ldaxp", 3, { A64F_W, A64F_W, A64F_MEM_BASE, 0, 0 }, { A64FK_RD, A64FK_RT2, A64FK_RN, 0, 0 }, 0, 0x887F8000U },
	{ "stxp", 4, { A64F_W, A64F_X, A64F_X, A64F_MEM_BASE, 0 }, { A64FK_RS, A64FK_RD, A64FK_RT2, A64FK_RN, 0 }, 0, 0xC8200000U },
	{ "stxp", 4, { A64F_W, A64F_W, A64F_W, A64F_MEM_BASE, 0 }, { A64FK_RS, A64FK_RD, A64FK_RT2, A64FK_RN, 0 }, 0, 0x88200000U },
	{ "stlxp", 4, { A64F_W, A64F_X, A64F_X, A64F_MEM_BASE, 0 }, { A64FK_RS, A64FK_RD, A64FK_RT2, A64FK_RN, 0 }, 0, 0xC8208000U },
	{ "stlxp", 4, { A64F_W, A64F_W, A64F_W, A64F_MEM_BASE, 0 }, { A64FK_RS, A64FK_RD, A64FK_RT2, A64FK_RN, 0 }, 0, 0x88208000U },

	/*
	 * Scalar floating point: FMOV (register, between a general and a floating-point register, and of an immediate), FADD, FSUB,
	 * FMUL, FDIV, FNEG, FCMP (with a register or zero), SCVTF, UCVTF, FCVTZS and FCVTZU (with an integer, or a fixed-point number
	 * with its number of fraction bits) and FCVT (half, single and double); the type field selects the precision.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "fmov", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E204000U },
	{ "fmov", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E604000U },
	{ "fmov", 2, { A64F_S, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E270000U },
	{ "fmov", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E260000U },
	{ "fmov", 2, { A64F_D, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E670000U },
	{ "fmov", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E660000U },
	{ "fmov", 2, { A64F_S, A64F_FIMM, 0, 0, 0 }, { A64FK_RD, A64FK_FIMM8, 0, 0, 0 }, 0, 0x1E201000U },
	{ "fmov", 2, { A64F_D, A64F_FIMM, 0, 0, 0 }, { A64FK_RD, A64FK_FIMM8, 0, 0, 0 }, 0, 0x1E601000U },
	{ "fadd", 3, { A64F_S, A64F_S, A64F_S, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E202800U },
	{ "fadd", 3, { A64F_D, A64F_D, A64F_D, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E602800U },
	{ "fsub", 3, { A64F_S, A64F_S, A64F_S, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E203800U },
	{ "fsub", 3, { A64F_D, A64F_D, A64F_D, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E603800U },
	{ "fmul", 3, { A64F_S, A64F_S, A64F_S, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E200800U },
	{ "fmul", 3, { A64F_D, A64F_D, A64F_D, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E600800U },
	{ "fdiv", 3, { A64F_S, A64F_S, A64F_S, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E201800U },
	{ "fdiv", 3, { A64F_D, A64F_D, A64F_D, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E601800U },
	{ "fneg", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E214000U },
	{ "fneg", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E614000U },
	{ "fcmp", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RN, A64FK_RM, 0, 0, 0 }, 0, 0x1E202000U },
	{ "fcmp", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RN, A64FK_RM, 0, 0, 0 }, 0, 0x1E602000U },
	{ "fcmp", 2, { A64F_S, A64F_FZERO, 0, 0, 0 }, { A64FK_RN, A64FK_NONE, 0, 0, 0 }, 0, 0x1E202008U },
	{ "fcmp", 2, { A64F_D, A64F_FZERO, 0, 0, 0 }, { A64FK_RN, A64FK_NONE, 0, 0, 0 }, 0, 0x1E602008U },
	{ "scvtf", 2, { A64F_S, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E220000U },
	{ "scvtf", 2, { A64F_S, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E220000U },
	{ "scvtf", 2, { A64F_D, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E620000U },
	{ "scvtf", 2, { A64F_D, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E620000U },
	{ "scvtf", 3, { A64F_S, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x1E020000U },
	{ "scvtf", 3, { A64F_S, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x9E020000U },
	{ "scvtf", 3, { A64F_D, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x1E420000U },
	{ "scvtf", 3, { A64F_D, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x9E420000U },
	{ "ucvtf", 2, { A64F_S, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E230000U },
	{ "ucvtf", 2, { A64F_S, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E230000U },
	{ "ucvtf", 2, { A64F_D, A64F_W, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E630000U },
	{ "ucvtf", 2, { A64F_D, A64F_X, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E630000U },
	{ "ucvtf", 3, { A64F_S, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x1E030000U },
	{ "ucvtf", 3, { A64F_S, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x9E030000U },
	{ "ucvtf", 3, { A64F_D, A64F_W, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x1E430000U },
	{ "ucvtf", 3, { A64F_D, A64F_X, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x9E430000U },
	{ "fcvtzs", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E380000U },
	{ "fcvtzs", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E380000U },
	{ "fcvtzs", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E780000U },
	{ "fcvtzs", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E780000U },
	{ "fcvtzs", 3, { A64F_W, A64F_S, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x1E180000U },
	{ "fcvtzs", 3, { A64F_X, A64F_S, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x9E180000U },
	{ "fcvtzs", 3, { A64F_W, A64F_D, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x1E580000U },
	{ "fcvtzs", 3, { A64F_X, A64F_D, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x9E580000U },
	{ "fcvtzu", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E390000U },
	{ "fcvtzu", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E390000U },
	{ "fcvtzu", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E790000U },
	{ "fcvtzu", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E790000U },
	{ "fcvtzu", 3, { A64F_W, A64F_S, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x1E190000U },
	{ "fcvtzu", 3, { A64F_X, A64F_S, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x9E190000U },
	{ "fcvtzu", 3, { A64F_W, A64F_D, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x1E590000U },
	{ "fcvtzu", 3, { A64F_X, A64F_D, A64F_IMM, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_FBITS, 0, 0 }, 0, 0x9E590000U },
	{ "fcvt", 2, { A64F_D, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E22C000U },
	{ "fcvt", 2, { A64F_S, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E624000U },
	{ "fcvt", 2, { A64F_H, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E23C000U },
	{ "fcvt", 2, { A64F_H, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E63C000U },
	{ "fcvt", 2, { A64F_S, A64F_H, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1EE24000U },
	{ "fcvt", 2, { A64F_D, A64F_H, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1EE2C000U },

	/*
	 * Scalar floating point to an integer with a rounding of its own: FCVTNS and FCVTNU (to the nearest, ties to even), FCVTPS
	 * and FCVTPU (toward plus infinity), FCVTMS and FCVTMU (toward minus infinity), FCVTAS and FCVTAU (to the nearest, ties away from zero).
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "fcvtns", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E200000U },
	{ "fcvtns", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E200000U },
	{ "fcvtns", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E600000U },
	{ "fcvtns", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E600000U },
	{ "fcvtnu", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E210000U },
	{ "fcvtnu", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E210000U },
	{ "fcvtnu", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E610000U },
	{ "fcvtnu", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E610000U },
	{ "fcvtps", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E280000U },
	{ "fcvtps", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E280000U },
	{ "fcvtps", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E680000U },
	{ "fcvtps", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E680000U },
	{ "fcvtpu", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E290000U },
	{ "fcvtpu", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E290000U },
	{ "fcvtpu", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E690000U },
	{ "fcvtpu", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E690000U },
	{ "fcvtms", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E300000U },
	{ "fcvtms", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E300000U },
	{ "fcvtms", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E700000U },
	{ "fcvtms", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E700000U },
	{ "fcvtmu", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E310000U },
	{ "fcvtmu", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E310000U },
	{ "fcvtmu", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E710000U },
	{ "fcvtmu", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E710000U },
	{ "fcvtas", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E240000U },
	{ "fcvtas", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E240000U },
	{ "fcvtas", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E640000U },
	{ "fcvtas", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E640000U },
	{ "fcvtau", 2, { A64F_W, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E250000U },
	{ "fcvtau", 2, { A64F_X, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E250000U },
	{ "fcvtau", 2, { A64F_W, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E650000U },
	{ "fcvtau", 2, { A64F_X, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x9E650000U },

	/*
	 * Scalar floating point: FMADD, FMSUB, FNMADD and FNMSUB; FABS, FSQRT and the roundings FRINTN, FRINTP, FRINTM,
	 * FRINTZ, FRINTA, FRINTX and FRINTI; FMAX, FMIN, FMAXNM, FMINNM and FNMUL; FCSEL, FCCMP, FCCMPE and FCMPE.
	 *
	 * Values referenced: [ARMARM] the encoding diagrams of the instructions named above, in
	 * the A64 instruction set description (A64 ISA release 2023-09).
	 */
	{ "fmadd", 4, { A64F_S, A64F_S, A64F_S, A64F_S, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1F000000U },
	{ "fmadd", 4, { A64F_D, A64F_D, A64F_D, A64F_D, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1F400000U },
	{ "fmsub", 4, { A64F_S, A64F_S, A64F_S, A64F_S, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1F008000U },
	{ "fmsub", 4, { A64F_D, A64F_D, A64F_D, A64F_D, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1F408000U },
	{ "fnmadd", 4, { A64F_S, A64F_S, A64F_S, A64F_S, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1F200000U },
	{ "fnmadd", 4, { A64F_D, A64F_D, A64F_D, A64F_D, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1F600000U },
	{ "fnmsub", 4, { A64F_S, A64F_S, A64F_S, A64F_S, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1F208000U },
	{ "fnmsub", 4, { A64F_D, A64F_D, A64F_D, A64F_D, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_RA, 0 }, 0, 0x1F608000U },
	{ "fabs", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E20C000U },
	{ "fabs", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E60C000U },
	{ "fsqrt", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E21C000U },
	{ "fsqrt", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E61C000U },
	{ "frintn", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E244000U },
	{ "frintn", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E644000U },
	{ "frintp", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E24C000U },
	{ "frintp", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E64C000U },
	{ "frintm", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E254000U },
	{ "frintm", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E654000U },
	{ "frintz", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E25C000U },
	{ "frintz", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E65C000U },
	{ "frinta", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E264000U },
	{ "frinta", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E664000U },
	{ "frintx", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E274000U },
	{ "frintx", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E674000U },
	{ "frinti", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E27C000U },
	{ "frinti", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RD, A64FK_RN, 0, 0, 0 }, 0, 0x1E67C000U },
	{ "fmax", 3, { A64F_S, A64F_S, A64F_S, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E204800U },
	{ "fmax", 3, { A64F_D, A64F_D, A64F_D, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E604800U },
	{ "fmin", 3, { A64F_S, A64F_S, A64F_S, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E205800U },
	{ "fmin", 3, { A64F_D, A64F_D, A64F_D, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E605800U },
	{ "fmaxnm", 3, { A64F_S, A64F_S, A64F_S, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E206800U },
	{ "fmaxnm", 3, { A64F_D, A64F_D, A64F_D, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E606800U },
	{ "fminnm", 3, { A64F_S, A64F_S, A64F_S, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E207800U },
	{ "fminnm", 3, { A64F_D, A64F_D, A64F_D, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E607800U },
	{ "fnmul", 3, { A64F_S, A64F_S, A64F_S, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E208800U },
	{ "fnmul", 3, { A64F_D, A64F_D, A64F_D, 0, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, 0, 0 }, 0, 0x1E608800U },
	{ "fcsel", 4, { A64F_S, A64F_S, A64F_S, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0x1E200C00U },
	{ "fcsel", 4, { A64F_D, A64F_D, A64F_D, A64F_COND, 0 }, { A64FK_RD, A64FK_RN, A64FK_RM, A64FK_COND_RAW, 0 }, 0, 0x1E600C00U },
	{ "fccmp", 4, { A64F_S, A64F_S, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_RM, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0x1E200400U },
	{ "fccmp", 4, { A64F_D, A64F_D, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_RM, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0x1E600400U },
	{ "fccmpe", 4, { A64F_S, A64F_S, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_RM, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0x1E200410U },
	{ "fccmpe", 4, { A64F_D, A64F_D, A64F_IMM, A64F_COND, 0 }, { A64FK_RN, A64FK_RM, A64FK_NZCV, A64FK_COND_RAW, 0 }, 0, 0x1E600410U },
	{ "fcmpe", 2, { A64F_S, A64F_S, 0, 0, 0 }, { A64FK_RN, A64FK_RM, 0, 0, 0 }, 0, 0x1E202010U },
	{ "fcmpe", 2, { A64F_D, A64F_D, 0, 0, 0 }, { A64FK_RN, A64FK_RM, 0, 0, 0 }, 0, 0x1E602010U },
	{ "fcmpe", 2, { A64F_S, A64F_FZERO, 0, 0, 0 }, { A64FK_RN, A64FK_NONE, 0, 0, 0 }, 0, 0x1E202018U },
	{ "fcmpe", 2, { A64F_D, A64F_FZERO, 0, 0, 0 }, { A64FK_RN, A64FK_NONE, 0, 0, 0 }, 0, 0x1E602018U },
	/* The end of the table. */
	{ NULL, 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0 }
};

/*
 * The condition names and aliases.
 *
 * Values referenced: [ARMARM] the table of condition codes (EQ 0000, NE 0001,
 * CS or HS 0010, CC or LO 0011, MI 0100, PL 0101, VS 0110, VC 0111, HI 1000,
 * LS 1001, GE 1010, LT 1011, GT 1100, LE 1101, AL 1110, NV 1111).
 */
static const struct a64_condition_name a64_condition_aliases[] = {
	{ "eq", 0 },
	{ "ne", 1 },
	{ "cs", 2 },
	{ "hs", 2 },
	{ "cc", 3 },
	{ "lo", 3 },
	{ "mi", 4 },
	{ "pl", 5 },
	{ "vs", 6 },
	{ "vc", 7 },
	{ "hi", 8 },
	{ "ls", 9 },
	{ "ge", 10 },
	{ "lt", 11 },
	{ "gt", 12 },
	{ "le", 13 },
	{ "al", 14 },
	{ "nv", 15 },
	{ NULL, 0 }
};

/*
 * The register names; the parser looks a written name up here.
 *
 * Values referenced: [ARMARM] the register names of the A64 instruction
 * descriptions: Xn and Wn for the general registers (31 is SP or ZR by the
 * instruction), Bn, Hn, Sn, Dn and Qn for the scalar views of the SIMD and
 * floating-point registers; LR is the name of X30 in the procedure call
 * standard.
 */
static const struct a64_register_name a64_register_names[] = {
	/* General registers, 64-bit names (x0..x30), the link register alias and the stack and zero registers. */
	{ "x0", A64_X0, 8, 0 },
	{ "x1", A64_X1, 8, 0 },
	{ "x2", A64_X2, 8, 0 },
	{ "x3", A64_X3, 8, 0 },
	{ "x4", A64_X4, 8, 0 },
	{ "x5", A64_X5, 8, 0 },
	{ "x6", A64_X6, 8, 0 },
	{ "x7", A64_X7, 8, 0 },
	{ "x8", A64_X8, 8, 0 },
	{ "x9", A64_X9, 8, 0 },
	{ "x10", A64_X10, 8, 0 },
	{ "x11", A64_X11, 8, 0 },
	{ "x12", A64_X12, 8, 0 },
	{ "x13", A64_X13, 8, 0 },
	{ "x14", A64_X14, 8, 0 },
	{ "x15", A64_X15, 8, 0 },
	{ "x16", A64_X16, 8, 0 },
	{ "x17", A64_X17, 8, 0 },
	{ "x18", A64_X18, 8, 0 },
	{ "x19", A64_X19, 8, 0 },
	{ "x20", A64_X20, 8, 0 },
	{ "x21", A64_X21, 8, 0 },
	{ "x22", A64_X22, 8, 0 },
	{ "x23", A64_X23, 8, 0 },
	{ "x24", A64_X24, 8, 0 },
	{ "x25", A64_X25, 8, 0 },
	{ "x26", A64_X26, 8, 0 },
	{ "x27", A64_X27, 8, 0 },
	{ "x28", A64_X28, 8, 0 },
	{ "x29", A64_X29, 8, 0 },
	{ "x30", A64_X30, 8, 0 },
	{ "fp", A64_X29, 8, 0 },
	{ "lr", A64_X30, 8, 0 },
	{ "sp", A64_SP, 8, 0 },
	{ "xzr", A64_XZR, 8, 0 },

	/* General registers, 32-bit names (w0..w30), the stack and zero registers. */
	{ "w0", A64_X0, 4, 0 },
	{ "w1", A64_X1, 4, 0 },
	{ "w2", A64_X2, 4, 0 },
	{ "w3", A64_X3, 4, 0 },
	{ "w4", A64_X4, 4, 0 },
	{ "w5", A64_X5, 4, 0 },
	{ "w6", A64_X6, 4, 0 },
	{ "w7", A64_X7, 4, 0 },
	{ "w8", A64_X8, 4, 0 },
	{ "w9", A64_X9, 4, 0 },
	{ "w10", A64_X10, 4, 0 },
	{ "w11", A64_X11, 4, 0 },
	{ "w12", A64_X12, 4, 0 },
	{ "w13", A64_X13, 4, 0 },
	{ "w14", A64_X14, 4, 0 },
	{ "w15", A64_X15, 4, 0 },
	{ "w16", A64_X16, 4, 0 },
	{ "w17", A64_X17, 4, 0 },
	{ "w18", A64_X18, 4, 0 },
	{ "w19", A64_X19, 4, 0 },
	{ "w20", A64_X20, 4, 0 },
	{ "w21", A64_X21, 4, 0 },
	{ "w22", A64_X22, 4, 0 },
	{ "w23", A64_X23, 4, 0 },
	{ "w24", A64_X24, 4, 0 },
	{ "w25", A64_X25, 4, 0 },
	{ "w26", A64_X26, 4, 0 },
	{ "w27", A64_X27, 4, 0 },
	{ "w28", A64_X28, 4, 0 },
	{ "w29", A64_X29, 4, 0 },
	{ "w30", A64_X30, 4, 0 },
	{ "wsp", A64_SP, 4, 0 },
	{ "wzr", A64_XZR, 4, 0 },

	/* Floating-point and vector registers named as a scalar of single precision (s0..s31). */
	{ "s0", A64_V0, 4, 1 },
	{ "s1", A64_V1, 4, 1 },
	{ "s2", A64_V2, 4, 1 },
	{ "s3", A64_V3, 4, 1 },
	{ "s4", A64_V4, 4, 1 },
	{ "s5", A64_V5, 4, 1 },
	{ "s6", A64_V6, 4, 1 },
	{ "s7", A64_V7, 4, 1 },
	{ "s8", A64_V8, 4, 1 },
	{ "s9", A64_V9, 4, 1 },
	{ "s10", A64_V10, 4, 1 },
	{ "s11", A64_V11, 4, 1 },
	{ "s12", A64_V12, 4, 1 },
	{ "s13", A64_V13, 4, 1 },
	{ "s14", A64_V14, 4, 1 },
	{ "s15", A64_V15, 4, 1 },
	{ "s16", A64_V16, 4, 1 },
	{ "s17", A64_V17, 4, 1 },
	{ "s18", A64_V18, 4, 1 },
	{ "s19", A64_V19, 4, 1 },
	{ "s20", A64_V20, 4, 1 },
	{ "s21", A64_V21, 4, 1 },
	{ "s22", A64_V22, 4, 1 },
	{ "s23", A64_V23, 4, 1 },
	{ "s24", A64_V24, 4, 1 },
	{ "s25", A64_V25, 4, 1 },
	{ "s26", A64_V26, 4, 1 },
	{ "s27", A64_V27, 4, 1 },
	{ "s28", A64_V28, 4, 1 },
	{ "s29", A64_V29, 4, 1 },
	{ "s30", A64_V30, 4, 1 },
	{ "s31", A64_V31, 4, 1 },

	/* Floating-point and vector registers named as a scalar of double precision (d0..d31). */
	{ "d0", A64_V0, 8, 1 },
	{ "d1", A64_V1, 8, 1 },
	{ "d2", A64_V2, 8, 1 },
	{ "d3", A64_V3, 8, 1 },
	{ "d4", A64_V4, 8, 1 },
	{ "d5", A64_V5, 8, 1 },
	{ "d6", A64_V6, 8, 1 },
	{ "d7", A64_V7, 8, 1 },
	{ "d8", A64_V8, 8, 1 },
	{ "d9", A64_V9, 8, 1 },
	{ "d10", A64_V10, 8, 1 },
	{ "d11", A64_V11, 8, 1 },
	{ "d12", A64_V12, 8, 1 },
	{ "d13", A64_V13, 8, 1 },
	{ "d14", A64_V14, 8, 1 },
	{ "d15", A64_V15, 8, 1 },
	{ "d16", A64_V16, 8, 1 },
	{ "d17", A64_V17, 8, 1 },
	{ "d18", A64_V18, 8, 1 },
	{ "d19", A64_V19, 8, 1 },
	{ "d20", A64_V20, 8, 1 },
	{ "d21", A64_V21, 8, 1 },
	{ "d22", A64_V22, 8, 1 },
	{ "d23", A64_V23, 8, 1 },
	{ "d24", A64_V24, 8, 1 },
	{ "d25", A64_V25, 8, 1 },
	{ "d26", A64_V26, 8, 1 },
	{ "d27", A64_V27, 8, 1 },
	{ "d28", A64_V28, 8, 1 },
	{ "d29", A64_V29, 8, 1 },
	{ "d30", A64_V30, 8, 1 },
	{ "d31", A64_V31, 8, 1 },

	/* Floating-point and vector registers named as a scalar of quad word (q0..q31). */
	{ "q0", A64_V0, 16, 1 },
	{ "q1", A64_V1, 16, 1 },
	{ "q2", A64_V2, 16, 1 },
	{ "q3", A64_V3, 16, 1 },
	{ "q4", A64_V4, 16, 1 },
	{ "q5", A64_V5, 16, 1 },
	{ "q6", A64_V6, 16, 1 },
	{ "q7", A64_V7, 16, 1 },
	{ "q8", A64_V8, 16, 1 },
	{ "q9", A64_V9, 16, 1 },
	{ "q10", A64_V10, 16, 1 },
	{ "q11", A64_V11, 16, 1 },
	{ "q12", A64_V12, 16, 1 },
	{ "q13", A64_V13, 16, 1 },
	{ "q14", A64_V14, 16, 1 },
	{ "q15", A64_V15, 16, 1 },
	{ "q16", A64_V16, 16, 1 },
	{ "q17", A64_V17, 16, 1 },
	{ "q18", A64_V18, 16, 1 },
	{ "q19", A64_V19, 16, 1 },
	{ "q20", A64_V20, 16, 1 },
	{ "q21", A64_V21, 16, 1 },
	{ "q22", A64_V22, 16, 1 },
	{ "q23", A64_V23, 16, 1 },
	{ "q24", A64_V24, 16, 1 },
	{ "q25", A64_V25, 16, 1 },
	{ "q26", A64_V26, 16, 1 },
	{ "q27", A64_V27, 16, 1 },
	{ "q28", A64_V28, 16, 1 },
	{ "q29", A64_V29, 16, 1 },
	{ "q30", A64_V30, 16, 1 },
	{ "q31", A64_V31, 16, 1 },

	/* Floating-point and vector registers named as a scalar of byte (b0..b31). */
	{ "b0", A64_V0, 1, 1 },
	{ "b1", A64_V1, 1, 1 },
	{ "b2", A64_V2, 1, 1 },
	{ "b3", A64_V3, 1, 1 },
	{ "b4", A64_V4, 1, 1 },
	{ "b5", A64_V5, 1, 1 },
	{ "b6", A64_V6, 1, 1 },
	{ "b7", A64_V7, 1, 1 },
	{ "b8", A64_V8, 1, 1 },
	{ "b9", A64_V9, 1, 1 },
	{ "b10", A64_V10, 1, 1 },
	{ "b11", A64_V11, 1, 1 },
	{ "b12", A64_V12, 1, 1 },
	{ "b13", A64_V13, 1, 1 },
	{ "b14", A64_V14, 1, 1 },
	{ "b15", A64_V15, 1, 1 },
	{ "b16", A64_V16, 1, 1 },
	{ "b17", A64_V17, 1, 1 },
	{ "b18", A64_V18, 1, 1 },
	{ "b19", A64_V19, 1, 1 },
	{ "b20", A64_V20, 1, 1 },
	{ "b21", A64_V21, 1, 1 },
	{ "b22", A64_V22, 1, 1 },
	{ "b23", A64_V23, 1, 1 },
	{ "b24", A64_V24, 1, 1 },
	{ "b25", A64_V25, 1, 1 },
	{ "b26", A64_V26, 1, 1 },
	{ "b27", A64_V27, 1, 1 },
	{ "b28", A64_V28, 1, 1 },
	{ "b29", A64_V29, 1, 1 },
	{ "b30", A64_V30, 1, 1 },
	{ "b31", A64_V31, 1, 1 },

	/* Floating-point and vector registers named as a scalar of half precision (h0..h31). */
	{ "h0", A64_V0, 2, 1 },
	{ "h1", A64_V1, 2, 1 },
	{ "h2", A64_V2, 2, 1 },
	{ "h3", A64_V3, 2, 1 },
	{ "h4", A64_V4, 2, 1 },
	{ "h5", A64_V5, 2, 1 },
	{ "h6", A64_V6, 2, 1 },
	{ "h7", A64_V7, 2, 1 },
	{ "h8", A64_V8, 2, 1 },
	{ "h9", A64_V9, 2, 1 },
	{ "h10", A64_V10, 2, 1 },
	{ "h11", A64_V11, 2, 1 },
	{ "h12", A64_V12, 2, 1 },
	{ "h13", A64_V13, 2, 1 },
	{ "h14", A64_V14, 2, 1 },
	{ "h15", A64_V15, 2, 1 },
	{ "h16", A64_V16, 2, 1 },
	{ "h17", A64_V17, 2, 1 },
	{ "h18", A64_V18, 2, 1 },
	{ "h19", A64_V19, 2, 1 },
	{ "h20", A64_V20, 2, 1 },
	{ "h21", A64_V21, 2, 1 },
	{ "h22", A64_V22, 2, 1 },
	{ "h23", A64_V23, 2, 1 },
	{ "h24", A64_V24, 2, 1 },
	{ "h25", A64_V25, 2, 1 },
	{ "h26", A64_V26, 2, 1 },
	{ "h27", A64_V27, 2, 1 },
	{ "h28", A64_V28, 2, 1 },
	{ "h29", A64_V29, 2, 1 },
	{ "h30", A64_V30, 2, 1 },
	{ "h31", A64_V31, 2, 1 },
	/* The end of the table. */
	{ NULL, CG_REG_NONE, 0, 0 }
};

/*
 * The modifiers that may be written as :name: in front of a symbol.
 *
 * Values referenced: the assembly syntax of the relocation operators of
 * [AAELF64] (the "Relocation operations" columns of its static relocation
 * tables: :lo12:, :got:, :got_lo12:, :tprel_hi12:, :tprel_lo12_nc:,
 * :gottprel:, :gottprel_lo12:, :tlsgd:, :tlsgd_lo12:, :tlsdesc:,
 * :tlsdesc_lo12:, :tprel_lo12:, :dtprel_lo12: and the :abs_g0: to
 * :abs_g3: groups of movz, movk and movn).
 */
static const struct a64_modifier_name a64_modifier_names[] = {
	{ "lo12", A64_MOD_LO12 },
	{ "got", A64_MOD_GOT },
	{ "got_lo12", A64_MOD_GOT_LO12 },
	{ "tprel_hi12", A64_MOD_TPREL_HI12 },
	{ "tprel_lo12_nc", A64_MOD_TPREL_LO12_NC },
	{ "gottprel", A64_MOD_GOTTPREL },
	{ "gottprel_lo12", A64_MOD_GOTTPREL_LO12 },
	{ "tlsgd", A64_MOD_TLSGD },
	{ "tlsgd_lo12", A64_MOD_TLSGD_LO12 },
	{ "tlsdesc", A64_MOD_TLSDESC },
	{ "tlsdesc_lo12", A64_MOD_TLSDESC_LO12 },
	{ "tprel_lo12", A64_MOD_TPREL_LO12 },
	{ "dtprel_lo12", A64_MOD_DTPREL_LO12 },
	{ "abs_g0", A64_MOD_ABS_G0 },
	{ "abs_g0_nc", A64_MOD_ABS_G0_NC },
	{ "abs_g1", A64_MOD_ABS_G1 },
	{ "abs_g1_nc", A64_MOD_ABS_G1_NC },
	{ "abs_g2", A64_MOD_ABS_G2 },
	{ "abs_g2_nc", A64_MOD_ABS_G2_NC },
	{ "abs_g3", A64_MOD_ABS_G3 },
	{ NULL, 0 }
};

/*
 * The names of the barrier options and their CRm field.
 *
 * Values referenced: [ARMARM] DMB, the table of the option names (OSHLD 0001,
 * OSHST 0010, OSH 0011, NSHLD 0101, NSHST 0110, NSH 0111, ISHLD 1001,
 * ISHST 1010, ISH 1011, LD 1101, ST 1110, SY 1111).
 */
static const struct a64_barrier_name a64_barrier_names[] = {
	{ "oshld", 1 },
	{ "oshst", 2 },
	{ "osh", 3 },
	{ "nshld", 5 },
	{ "nshst", 6 },
	{ "nsh", 7 },
	{ "ishld", 9 },
	{ "ishst", 10 },
	{ "ish", 11 },
	{ "ld", 13 },
	{ "st", 14 },
	{ "sy", 15 },
	{ NULL, 0 }
};

/*
 * The processor state fields that msr #imm writes, and their encoded op1:CRn:op2.
 *
 * Values referenced: [ARMARM] MSR (immediate), the table of the PSTATE fields
 * (UAO, PAN, SPSel, SSBS, DIT, DAIFSet, DAIFClr).
 */
static const struct a64_sysreg_name a64_pstate_names[] = {
	{ "uao", A64_PSTATE(0U, 3U) },
	{ "pan", A64_PSTATE(0U, 4U) },
	{ "spsel", A64_PSTATE(0U, 5U) },
	{ "ssbs", A64_PSTATE(3U, 1U) },
	{ "dit", A64_PSTATE(3U, 2U) },
	{ "daifset", A64_PSTATE(3U, 6U) },
	{ "daifclr", A64_PSTATE(3U, 7U) },
	{ NULL, 0 }
};

/*
 * The system registers that have a name: the names objdump writes, so that its
 * listing assembles again.  Any other one is written s<op0>_<op1>_c<CRn>_c<CRm>_<op2>.
 *
 * Values referenced: [ARMARM] the system register descriptions (the op0, op1,
 * CRn, CRm and op2 of each register, in the AArch64 System Register encodings,
 * as the MRS and MSR encoding diagrams use them).
 */
static const struct a64_sysreg_name a64_system_register_names[] = {
	/* The processor state: NZCV, DAIF, the exception level, the stack pointer select and the other state bits. */
	{ "nzcv", A64_SYSREG(3, 3, 4, 2, 0) },
	{ "daif", A64_SYSREG(3, 3, 4, 2, 1) },
	{ "currentel", A64_SYSREG(3, 0, 4, 2, 2) },
	{ "spsel", A64_SYSREG(3, 0, 4, 2, 0) },
	{ "pan", A64_SYSREG(3, 0, 4, 2, 3) },
	{ "uao", A64_SYSREG(3, 0, 4, 2, 4) },
	{ "dit", A64_SYSREG(3, 3, 4, 2, 5) },
	{ "ssbs", A64_SYSREG(3, 3, 4, 2, 6) },
	{ "tco", A64_SYSREG(3, 3, 4, 2, 7) },
	{ "fpcr", A64_SYSREG(3, 3, 4, 4, 0) },
	{ "fpsr", A64_SYSREG(3, 3, 4, 4, 1) },

	/* The saved state and the stack pointers of the exception levels. */
	{ "spsr_el1", A64_SYSREG(3, 0, 4, 0, 0) },
	{ "elr_el1", A64_SYSREG(3, 0, 4, 0, 1) },
	{ "sp_el0", A64_SYSREG(3, 0, 4, 1, 0) },
	{ "spsr_el2", A64_SYSREG(3, 4, 4, 0, 0) },
	{ "elr_el2", A64_SYSREG(3, 4, 4, 0, 1) },
	{ "sp_el1", A64_SYSREG(3, 4, 4, 1, 0) },
	{ "spsr_el3", A64_SYSREG(3, 6, 4, 0, 0) },
	{ "elr_el3", A64_SYSREG(3, 6, 4, 0, 1) },
	{ "sp_el2", A64_SYSREG(3, 6, 4, 1, 0) },

	/* The identification registers. */
	{ "midr_el1", A64_SYSREG(3, 0, 0, 0, 0) },
	{ "mpidr_el1", A64_SYSREG(3, 0, 0, 0, 5) },
	{ "revidr_el1", A64_SYSREG(3, 0, 0, 0, 6) },
	{ "vpidr_el2", A64_SYSREG(3, 4, 0, 0, 0) },
	{ "vmpidr_el2", A64_SYSREG(3, 4, 0, 0, 5) },
	{ "ctr_el0", A64_SYSREG(3, 3, 0, 0, 1) },
	{ "dczid_el0", A64_SYSREG(3, 3, 0, 0, 7) },
	{ "ccsidr_el1", A64_SYSREG(3, 1, 0, 0, 0) },
	{ "clidr_el1", A64_SYSREG(3, 1, 0, 0, 1) },
	{ "csselr_el1", A64_SYSREG(3, 2, 0, 0, 0) },
	{ "id_aa64pfr0_el1", A64_SYSREG(3, 0, 0, 4, 0) },
	{ "id_aa64pfr1_el1", A64_SYSREG(3, 0, 0, 4, 1) },
	{ "id_aa64zfr0_el1", A64_SYSREG(3, 0, 0, 4, 4) },
	{ "id_aa64dfr0_el1", A64_SYSREG(3, 0, 0, 5, 0) },
	{ "id_aa64dfr1_el1", A64_SYSREG(3, 0, 0, 5, 1) },
	{ "id_aa64afr0_el1", A64_SYSREG(3, 0, 0, 5, 4) },
	{ "id_aa64afr1_el1", A64_SYSREG(3, 0, 0, 5, 5) },
	{ "id_aa64isar0_el1", A64_SYSREG(3, 0, 0, 6, 0) },
	{ "id_aa64isar1_el1", A64_SYSREG(3, 0, 0, 6, 1) },
	{ "id_aa64isar2_el1", A64_SYSREG(3, 0, 0, 6, 2) },
	{ "id_aa64mmfr0_el1", A64_SYSREG(3, 0, 0, 7, 0) },
	{ "id_aa64mmfr1_el1", A64_SYSREG(3, 0, 0, 7, 1) },
	{ "id_aa64mmfr2_el1", A64_SYSREG(3, 0, 0, 7, 2) },

	/* The system control registers. */
	{ "sctlr_el1", A64_SYSREG(3, 0, 1, 0, 0) },
	{ "actlr_el1", A64_SYSREG(3, 0, 1, 0, 1) },
	{ "cpacr_el1", A64_SYSREG(3, 0, 1, 0, 2) },
	{ "zcr_el1", A64_SYSREG(3, 0, 1, 2, 0) },
	{ "sctlr_el2", A64_SYSREG(3, 4, 1, 0, 0) },
	{ "actlr_el2", A64_SYSREG(3, 4, 1, 0, 1) },
	{ "hcr_el2", A64_SYSREG(3, 4, 1, 1, 0) },
	{ "mdcr_el2", A64_SYSREG(3, 4, 1, 1, 1) },
	{ "cptr_el2", A64_SYSREG(3, 4, 1, 1, 2) },
	{ "hstr_el2", A64_SYSREG(3, 4, 1, 1, 3) },
	{ "hacr_el2", A64_SYSREG(3, 4, 1, 1, 7) },
	{ "zcr_el2", A64_SYSREG(3, 4, 1, 2, 0) },
	{ "sctlr_el3", A64_SYSREG(3, 6, 1, 0, 0) },
	{ "actlr_el3", A64_SYSREG(3, 6, 1, 0, 1) },
	{ "scr_el3", A64_SYSREG(3, 6, 1, 1, 0) },
	{ "cptr_el3", A64_SYSREG(3, 6, 1, 1, 2) },
	{ "mdcr_el3", A64_SYSREG(3, 6, 1, 3, 1) },

	/* The translation tables and the pointer authentication keys. */
	{ "ttbr0_el1", A64_SYSREG(3, 0, 2, 0, 0) },
	{ "ttbr1_el1", A64_SYSREG(3, 0, 2, 0, 1) },
	{ "tcr_el1", A64_SYSREG(3, 0, 2, 0, 2) },
	{ "ttbr0_el2", A64_SYSREG(3, 4, 2, 0, 0) },
	{ "ttbr1_el2", A64_SYSREG(3, 4, 2, 0, 1) },
	{ "tcr_el2", A64_SYSREG(3, 4, 2, 0, 2) },
	{ "vttbr_el2", A64_SYSREG(3, 4, 2, 1, 0) },
	{ "vtcr_el2", A64_SYSREG(3, 4, 2, 1, 2) },
	{ "ttbr0_el3", A64_SYSREG(3, 6, 2, 0, 0) },
	{ "tcr_el3", A64_SYSREG(3, 6, 2, 0, 2) },
	{ "apiakeylo_el1", A64_SYSREG(3, 0, 2, 1, 0) },
	{ "apiakeyhi_el1", A64_SYSREG(3, 0, 2, 1, 1) },
	{ "apibkeylo_el1", A64_SYSREG(3, 0, 2, 1, 2) },
	{ "apibkeyhi_el1", A64_SYSREG(3, 0, 2, 1, 3) },
	{ "apdakeylo_el1", A64_SYSREG(3, 0, 2, 2, 0) },
	{ "apdakeyhi_el1", A64_SYSREG(3, 0, 2, 2, 1) },
	{ "apdbkeylo_el1", A64_SYSREG(3, 0, 2, 2, 2) },
	{ "apdbkeyhi_el1", A64_SYSREG(3, 0, 2, 2, 3) },
	{ "apgakeylo_el1", A64_SYSREG(3, 0, 2, 3, 0) },
	{ "apgakeyhi_el1", A64_SYSREG(3, 0, 2, 3, 1) },
	{ "rndr", A64_SYSREG(3, 3, 2, 4, 0) },
	{ "rndrrs", A64_SYSREG(3, 3, 2, 4, 1) },

	/* The fault status and address registers. */
	{ "dacr32_el2", A64_SYSREG(3, 4, 3, 0, 0) },
	{ "afsr0_el1", A64_SYSREG(3, 0, 5, 1, 0) },
	{ "afsr1_el1", A64_SYSREG(3, 0, 5, 1, 1) },
	{ "esr_el1", A64_SYSREG(3, 0, 5, 2, 0) },
	{ "ifsr32_el2", A64_SYSREG(3, 4, 5, 0, 1) },
	{ "esr_el2", A64_SYSREG(3, 4, 5, 2, 0) },
	{ "fpexc32_el2", A64_SYSREG(3, 4, 5, 3, 0) },
	{ "esr_el3", A64_SYSREG(3, 6, 5, 2, 0) },
	{ "far_el1", A64_SYSREG(3, 0, 6, 0, 0) },
	{ "far_el2", A64_SYSREG(3, 4, 6, 0, 0) },
	{ "hpfar_el2", A64_SYSREG(3, 4, 6, 0, 4) },
	{ "far_el3", A64_SYSREG(3, 6, 6, 0, 0) },
	{ "par_el1", A64_SYSREG(3, 0, 7, 4, 0) },

	/* The performance monitors. */
	{ "pmcr_el0", A64_SYSREG(3, 3, 9, 12, 0) },
	{ "pmcntenset_el0", A64_SYSREG(3, 3, 9, 12, 1) },
	{ "pmcntenclr_el0", A64_SYSREG(3, 3, 9, 12, 2) },
	{ "pmovsclr_el0", A64_SYSREG(3, 3, 9, 12, 3) },
	{ "pmswinc_el0", A64_SYSREG(3, 3, 9, 12, 4) },
	{ "pmselr_el0", A64_SYSREG(3, 3, 9, 12, 5) },
	{ "pmceid0_el0", A64_SYSREG(3, 3, 9, 12, 6) },
	{ "pmceid1_el0", A64_SYSREG(3, 3, 9, 12, 7) },
	{ "pmccntr_el0", A64_SYSREG(3, 3, 9, 13, 0) },
	{ "pmxevtyper_el0", A64_SYSREG(3, 3, 9, 13, 1) },
	{ "pmxevcntr_el0", A64_SYSREG(3, 3, 9, 13, 2) },
	{ "pmuserenr_el0", A64_SYSREG(3, 3, 9, 14, 0) },
	{ "pmintenset_el1", A64_SYSREG(3, 0, 9, 14, 1) },
	{ "pmintenclr_el1", A64_SYSREG(3, 0, 9, 14, 2) },
	{ "pmovsset_el0", A64_SYSREG(3, 3, 9, 14, 3) },
	{ "pmccfiltr_el0", A64_SYSREG(3, 3, 14, 15, 7) },

	/* The memory attributes. */
	{ "mair_el1", A64_SYSREG(3, 0, 10, 2, 0) },
	{ "amair_el1", A64_SYSREG(3, 0, 10, 3, 0) },
	{ "mair_el2", A64_SYSREG(3, 4, 10, 2, 0) },
	{ "mair_el3", A64_SYSREG(3, 6, 10, 2, 0) },

	/* The vector base addresses and the interrupt status. */
	{ "vbar_el1", A64_SYSREG(3, 0, 12, 0, 0) },
	{ "rvbar_el1", A64_SYSREG(3, 0, 12, 0, 1) },
	{ "isr_el1", A64_SYSREG(3, 0, 12, 1, 0) },
	{ "vbar_el2", A64_SYSREG(3, 4, 12, 0, 0) },
	{ "vbar_el3", A64_SYSREG(3, 6, 12, 0, 0) },

	/* The interrupt controller registers of the CPU interface. */
	{ "icc_pmr_el1", A64_SYSREG(3, 0, 4, 6, 0) },
	{ "icc_iar0_el1", A64_SYSREG(3, 0, 12, 8, 0) },
	{ "icc_eoir0_el1", A64_SYSREG(3, 0, 12, 8, 1) },
	{ "icc_hppir0_el1", A64_SYSREG(3, 0, 12, 8, 2) },
	{ "icc_bpr0_el1", A64_SYSREG(3, 0, 12, 8, 3) },
	{ "icc_dir_el1", A64_SYSREG(3, 0, 12, 11, 1) },
	{ "icc_rpr_el1", A64_SYSREG(3, 0, 12, 11, 3) },
	{ "icc_sgi1r_el1", A64_SYSREG(3, 0, 12, 11, 5) },
	{ "icc_asgi1r_el1", A64_SYSREG(3, 0, 12, 11, 6) },
	{ "icc_sgi0r_el1", A64_SYSREG(3, 0, 12, 11, 7) },
	{ "icc_iar1_el1", A64_SYSREG(3, 0, 12, 12, 0) },
	{ "icc_eoir1_el1", A64_SYSREG(3, 0, 12, 12, 1) },
	{ "icc_hppir1_el1", A64_SYSREG(3, 0, 12, 12, 2) },
	{ "icc_bpr1_el1", A64_SYSREG(3, 0, 12, 12, 3) },
	{ "icc_ctlr_el1", A64_SYSREG(3, 0, 12, 12, 4) },
	{ "icc_sre_el1", A64_SYSREG(3, 0, 12, 12, 5) },
	{ "icc_igrpen0_el1", A64_SYSREG(3, 0, 12, 12, 6) },
	{ "icc_igrpen1_el1", A64_SYSREG(3, 0, 12, 12, 7) },
	{ "icc_sre_el2", A64_SYSREG(3, 4, 12, 9, 5) },
	{ "icc_sre_el3", A64_SYSREG(3, 6, 12, 12, 5) },

	/* The thread and context identification. */
	{ "contextidr_el1", A64_SYSREG(3, 0, 13, 0, 1) },
	{ "tpidr_el1", A64_SYSREG(3, 0, 13, 0, 4) },
	{ "tpidr_el0", A64_SYSREG(3, 3, 13, 0, 2) },
	{ "tpidrro_el0", A64_SYSREG(3, 3, 13, 0, 3) },
	{ "tpidr_el2", A64_SYSREG(3, 4, 13, 0, 2) },
	{ "tpidr_el3", A64_SYSREG(3, 6, 13, 0, 2) },

	/* The generic timer. */
	{ "cntfrq_el0", A64_SYSREG(3, 3, 14, 0, 0) },
	{ "cntpct_el0", A64_SYSREG(3, 3, 14, 0, 1) },
	{ "cntvct_el0", A64_SYSREG(3, 3, 14, 0, 2) },
	{ "cntvoff_el2", A64_SYSREG(3, 4, 14, 0, 3) },
	{ "cntkctl_el1", A64_SYSREG(3, 0, 14, 1, 0) },
	{ "cnthctl_el2", A64_SYSREG(3, 4, 14, 1, 0) },
	{ "cntp_tval_el0", A64_SYSREG(3, 3, 14, 2, 0) },
	{ "cntp_ctl_el0", A64_SYSREG(3, 3, 14, 2, 1) },
	{ "cntp_cval_el0", A64_SYSREG(3, 3, 14, 2, 2) },
	{ "cntv_tval_el0", A64_SYSREG(3, 3, 14, 3, 0) },
	{ "cntv_ctl_el0", A64_SYSREG(3, 3, 14, 3, 1) },
	{ "cntv_cval_el0", A64_SYSREG(3, 3, 14, 3, 2) },
	{ "cnthp_tval_el2", A64_SYSREG(3, 4, 14, 2, 0) },
	{ "cnthp_ctl_el2", A64_SYSREG(3, 4, 14, 2, 1) },
	{ "cnthp_cval_el2", A64_SYSREG(3, 4, 14, 2, 2) },
	{ "cntps_ctl_el1", A64_SYSREG(3, 7, 14, 2, 1) },

	/* The debug registers. */
	{ "mdccint_el1", A64_SYSREG(2, 0, 0, 2, 0) },
	{ "mdscr_el1", A64_SYSREG(2, 0, 0, 2, 2) },
	{ "mdccsr_el0", A64_SYSREG(2, 3, 0, 1, 0) },
	{ "oslar_el1", A64_SYSREG(2, 0, 1, 0, 4) },
	{ "oslsr_el1", A64_SYSREG(2, 0, 1, 1, 4) },
	{ "osdlr_el1", A64_SYSREG(2, 0, 1, 3, 4) },

	/* The end of the table. */
	{ NULL, 0 }
};

/*
 * The operations of dc and ic (by address, by set and way, and the whole-cache ones), of tlbi at EL1, EL2 and EL3 and of
 * at: the value is op1:CRn:CRm:op2 of the SYS instruction they stand for.
 * The names that follow bti, psb and tsb: the value is the hint number CRm:op2, which the form adds to bits 11:5 of HINT.
 * The operations of prfm (prfum shares them): the value is the Rt field, type (pld 0, pli 1, pst 2) << 3, target
 * (l1 0, l2 1, l3 2) << 1 and policy (keep 0, strm 1).
 *
 * Values referenced: [ARMARM] DC (the table of the DC operations: CIVAC, CVAC, CVAU, ZVA, IVAC, ISW, CSW, CISW), IC
 * (IVAU, IALLU, IALLUIS), TLBI (the table of the TLBI operations: the EL1 ones VMALLE1, VAE1, ASIDE1, VAAE1, VALE1, VAALE1,
 * the stage 2 ones, the EL2 and EL3 ones, and their IS forms) and AT (the table of the AT operations: S1E0R to S1E3W and
 * S12E0R to S12E1W); the HINT instruction description (PSB CSYNC 17, TSB CSYNC 18, BTI c 34, BTI j 36, BTI jc 38);
 * PRFM (immediate), the encoding of the prfop field.
 */
static const struct a64_sysop_name a64_sysop_names[] = {
	{ "dc", "civac", (3U << 11) | (7U << 7) | (14U << 3) | 1U, 1 },
	{ "dc", "cvac", (3U << 11) | (7U << 7) | (10U << 3) | 1U, 1 },
	{ "dc", "cvau", (3U << 11) | (7U << 7) | (11U << 3) | 1U, 1 },
	{ "dc", "zva", (3U << 11) | (7U << 7) | (4U << 3) | 1U, 1 },
	{ "dc", "ivac", (7U << 7) | (6U << 3) | 1U, 1 },
	{ "dc", "isw", (7U << 7) | (6U << 3) | 2U, 1 },
	{ "dc", "csw", (7U << 7) | (10U << 3) | 2U, 1 },
	{ "dc", "cisw", (7U << 7) | (14U << 3) | 2U, 1 },
	{ "ic", "ivau", (3U << 11) | (7U << 7) | (5U << 3) | 1U, 1 },
	{ "ic", "iallu", (7U << 7) | (5U << 3), 0 },
	{ "ic", "ialluis", (7U << 7) | (1U << 3), 0 },
	{ "tlbi", "vmalle1is", (8U << 7) | (3U << 3), 0 },
	{ "tlbi", "vae1is", (8U << 7) | (3U << 3) | 1U, 1 },
	{ "tlbi", "aside1is", (8U << 7) | (3U << 3) | 2U, 1 },
	{ "tlbi", "vaae1is", (8U << 7) | (3U << 3) | 3U, 1 },
	{ "tlbi", "vale1is", (8U << 7) | (3U << 3) | 5U, 1 },
	{ "tlbi", "vaale1is", (8U << 7) | (3U << 3) | 7U, 1 },
	{ "tlbi", "vmalle1", (8U << 7) | (7U << 3), 0 },
	{ "tlbi", "vae1", (8U << 7) | (7U << 3) | 1U, 1 },
	{ "tlbi", "aside1", (8U << 7) | (7U << 3) | 2U, 1 },
	{ "tlbi", "vaae1", (8U << 7) | (7U << 3) | 3U, 1 },
	{ "tlbi", "vale1", (8U << 7) | (7U << 3) | 5U, 1 },
	{ "tlbi", "vaale1", (8U << 7) | (7U << 3) | 7U, 1 },
	{ "tlbi", "ipas2e1is", (4U << 11) | (8U << 7) | 1U, 1 },
	{ "tlbi", "ipas2le1is", (4U << 11) | (8U << 7) | 5U, 1 },
	{ "tlbi", "alle2is", (4U << 11) | (8U << 7) | (3U << 3), 0 },
	{ "tlbi", "vae2is", (4U << 11) | (8U << 7) | (3U << 3) | 1U, 1 },
	{ "tlbi", "alle1is", (4U << 11) | (8U << 7) | (3U << 3) | 4U, 0 },
	{ "tlbi", "vale2is", (4U << 11) | (8U << 7) | (3U << 3) | 5U, 1 },
	{ "tlbi", "vmalls12e1is", (4U << 11) | (8U << 7) | (3U << 3) | 6U, 0 },
	{ "tlbi", "ipas2e1", (4U << 11) | (8U << 7) | (4U << 3) | 1U, 1 },
	{ "tlbi", "ipas2le1", (4U << 11) | (8U << 7) | (4U << 3) | 5U, 1 },
	{ "tlbi", "alle2", (4U << 11) | (8U << 7) | (7U << 3), 0 },
	{ "tlbi", "vae2", (4U << 11) | (8U << 7) | (7U << 3) | 1U, 1 },
	{ "tlbi", "alle1", (4U << 11) | (8U << 7) | (7U << 3) | 4U, 0 },
	{ "tlbi", "vale2", (4U << 11) | (8U << 7) | (7U << 3) | 5U, 1 },
	{ "tlbi", "vmalls12e1", (4U << 11) | (8U << 7) | (7U << 3) | 6U, 0 },
	{ "tlbi", "alle3is", (6U << 11) | (8U << 7) | (3U << 3), 0 },
	{ "tlbi", "vae3is", (6U << 11) | (8U << 7) | (3U << 3) | 1U, 1 },
	{ "tlbi", "vale3is", (6U << 11) | (8U << 7) | (3U << 3) | 5U, 1 },
	{ "tlbi", "alle3", (6U << 11) | (8U << 7) | (7U << 3), 0 },
	{ "tlbi", "vae3", (6U << 11) | (8U << 7) | (7U << 3) | 1U, 1 },
	{ "tlbi", "vale3", (6U << 11) | (8U << 7) | (7U << 3) | 5U, 1 },
	{ "at", "s1e1r", (7U << 7) | (8U << 3), 1 },
	{ "at", "s1e1w", (7U << 7) | (8U << 3) | 1U, 1 },
	{ "at", "s1e0r", (7U << 7) | (8U << 3) | 2U, 1 },
	{ "at", "s1e0w", (7U << 7) | (8U << 3) | 3U, 1 },
	{ "at", "s1e2r", (4U << 11) | (7U << 7) | (8U << 3), 1 },
	{ "at", "s1e2w", (4U << 11) | (7U << 7) | (8U << 3) | 1U, 1 },
	{ "at", "s12e1r", (4U << 11) | (7U << 7) | (8U << 3) | 4U, 1 },
	{ "at", "s12e1w", (4U << 11) | (7U << 7) | (8U << 3) | 5U, 1 },
	{ "at", "s12e0r", (4U << 11) | (7U << 7) | (8U << 3) | 6U, 1 },
	{ "at", "s12e0w", (4U << 11) | (7U << 7) | (8U << 3) | 7U, 1 },
	{ "at", "s1e3r", (6U << 11) | (7U << 7) | (8U << 3), 1 },
	{ "at", "s1e3w", (6U << 11) | (7U << 7) | (8U << 3) | 1U, 1 },
	{ "psb", "csync", 17U, 0 },
	{ "tsb", "csync", 18U, 0 },
	{ "bti", "c", 34U, 0 },
	{ "bti", "j", 36U, 0 },
	{ "bti", "jc", 38U, 0 },
	{ "prfm", "pldl1keep", 0U, 0 },
	{ "prfm", "pldl1strm", 1U, 0 },
	{ "prfm", "pldl2keep", 2U, 0 },
	{ "prfm", "pldl2strm", 3U, 0 },
	{ "prfm", "pldl3keep", 4U, 0 },
	{ "prfm", "pldl3strm", 5U, 0 },
	{ "prfm", "plil1keep", 8U, 0 },
	{ "prfm", "plil1strm", 9U, 0 },
	{ "prfm", "plil2keep", 10U, 0 },
	{ "prfm", "plil2strm", 11U, 0 },
	{ "prfm", "plil3keep", 12U, 0 },
	{ "prfm", "plil3strm", 13U, 0 },
	{ "prfm", "pstl1keep", 16U, 0 },
	{ "prfm", "pstl1strm", 17U, 0 },
	{ "prfm", "pstl2keep", 18U, 0 },
	{ "prfm", "pstl2strm", 19U, 0 },
	{ "prfm", "pstl3keep", 20U, 0 },
	{ "prfm", "pstl3strm", 21U, 0 },
	{ NULL, NULL, 0, 0 }
};

/*
 * The families of the atomic instructions of Armv8.1, in the order their
 * names are tried: a mnemonic is a name, then "a" (acquire), then "l"
 * (release), then "b" or "h" for a byte or a halfword, each optional; casp
 * comes before cas because it begins with it.
 *
 * Values referenced: [ARMARM] the encoding diagrams of the atomic memory
 * operations, of swap and of compare and swap (size in bits 31:30; A in bit
 * 23 and R in bit 22 for the memory operations and swap, L in bit 22 and o0
 * in bit 15 for compare and swap; Rs in bits 20:16, Rt in bits 4:0).
 */
static const struct a64_atomic_op a64_atomic_ops[] = {
	{ "ldadd", 0x38200000U, A64AK_LOAD },
	{ "ldclr", 0x38201000U, A64AK_LOAD },
	{ "ldeor", 0x38202000U, A64AK_LOAD },
	{ "ldset", 0x38203000U, A64AK_LOAD },
	{ "ldsmax", 0x38204000U, A64AK_LOAD },
	{ "ldsmin", 0x38205000U, A64AK_LOAD },
	{ "ldumax", 0x38206000U, A64AK_LOAD },
	{ "ldumin", 0x38207000U, A64AK_LOAD },
	{ "swp", 0x38208000U, A64AK_LOAD },
	{ "casp", 0x08207C00U, A64AK_CASP },
	{ "cas", 0x08A07C00U, A64AK_CAS },
	{ "stadd", 0x3820001FU, A64AK_STORE },
	{ "stclr", 0x3820101FU, A64AK_STORE },
	{ "steor", 0x3820201FU, A64AK_STORE },
	{ "stset", 0x3820301FU, A64AK_STORE },
	{ "stsmax", 0x3820401FU, A64AK_STORE },
	{ "stsmin", 0x3820501FU, A64AK_STORE },
	{ "stumax", 0x3820601FU, A64AK_STORE },
	{ "stumin", 0x3820701FU, A64AK_STORE },
	{ NULL, 0, 0 }
};

/*
 * The names of the shifts that may follow a register, in the order of the shift field (lsl 00, lsr 01, asr 10, ror 11).
 */
static const char *const a64_shift_names[] = {
	"lsl",
	"lsr",
	"asr",
	"ror",
	NULL
};

/*
 * The names of the extensions that may follow the index of an extended register, in the order of the option field.
 */
static const char *const a64_extend_names[] = {
	"uxtb",
	"uxth",
	"uxtw",
	"uxtx",
	"sxtb",
	"sxth",
	"sxtw",
	"sxtx",
	NULL
};

/*
 * The assembler part of arm64.
 */
const struct as_target_ops a64_as_target_ops = {
	&zc_target_arm64,
	"//",
	a64_as_instruction,
	a64_as_apply_fixup,
	a64_as_modifier,
	a64_as_directive,
	a64_as_data_reloc,
	a64_as_fill_code,
	0,
	NULL,
	a64_as_is_tls_reloc
};

/* Tells whether an arm64 relocation type requires its target symbol to have type STT_TLS. */
static int
a64_as_is_tls_reloc(
	uint32_t type)
{
	/* TLSGD, TLSLD (including DTPREL 529..537), TLSIE, TLSLE, TLSDESC 562..564 and 569 (call marker). Excludes :got: and plain data. */
	switch (type) {
	case ZC_R_AARCH64_TLSGD_ADR_PREL21:
	case ZC_R_AARCH64_TLSGD_ADR_PAGE21:
	case ZC_R_AARCH64_TLSGD_ADD_LO12_NC:
	case ZC_R_AARCH64_TLSLD_ADD_DTPREL_LO12:
	case ZC_R_AARCH64_TLSLD_LDST8_DTPREL_LO12:
	case ZC_R_AARCH64_TLSLD_LDST16_DTPREL_LO12:
	case ZC_R_AARCH64_TLSLD_LDST32_DTPREL_LO12:
	case ZC_R_AARCH64_TLSLD_LDST64_DTPREL_LO12:
	case ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
	case ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
	case ZC_R_AARCH64_TLSIE_LD_GOTTPREL_PREL19:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G2:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G1:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G1_NC:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G0:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G0_NC:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSDESC_ADR_PAGE21:
	case ZC_R_AARCH64_TLSDESC_LD64_LO12:
	case ZC_R_AARCH64_TLSDESC_ADD_LO12:
	case ZC_R_AARCH64_TLSDESC_CALL:
	case ZC_R_AARCH64_TLS_DTPMOD64:
	case ZC_R_AARCH64_TLS_DTPREL64:
	case ZC_R_AARCH64_TLS_TPREL64:
	case ZC_R_AARCH64_TLSDESC:
		return 1;
	default:
		return 0;
	}
}

static const struct a64_form *a64_find_form(const struct a64_asm_inst *inst, const char *mnemonic, unsigned *condition);
static int a64_operand_matches(const struct a64_asm_operand *operand, unsigned form_operand, unsigned scale_log2);
static int a64_put_field(uint32_t *word, unsigned field_kind, const struct a64_asm_operand *operand, unsigned scale_log2, unsigned size, const char **message);
static int a64_resolve_alias(struct a64_asm_inst *inst, const char **message);
static int a64_resolve_immediate_alias(struct a64_asm_inst *inst, const char **message);
static void a64_resolve_unscaled_alias(struct a64_asm_inst *inst);
static uint32_t a64_reloc_for(const struct a64_form *form, const struct a64_asm_operand *operand);
static int a64_parse_memory(struct as_ctx *ctx, struct as_lexer *lex, struct a64_asm_operand *operand);
static int a64_parse_index_extension(struct as_ctx *ctx, struct as_lexer *lex, struct a64_asm_operand *operand, unsigned index_size);
static int a64_parse_float(struct as_ctx *ctx, struct as_lexer *lex, struct a64_asm_operand *operand);
static int a64_parse_modifier(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *expr);
static int a64_parse_immediate(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *expr);
static int a64_is_general(cg_reg reg);
static int a64_is_vector(cg_reg reg);
static int a64_is_difference(const struct as_expr *expr);
static int a64_is_prefixed_number(const char *text, const char *end);
static int a64_resolve_literal(struct as_ctx *ctx, struct a64_asm_inst *inst);
static unsigned a64_form_size(const struct a64_form *form);
static int a64_mnemonic_known(const char *mnemonic);
static int a64_find_atomic_form(const struct a64_asm_inst *inst, struct a64_form *form, const char **message);
static const struct a64_atomic_op *a64_split_atomic(const char *mnemonic, int *acquire, int *release, char *width);
static int a64_condition_lookup(const char *text, size_t length, unsigned *code);
static const struct a64_register_name *a64_register_lookup(const char *text, size_t length);
static int a64_fold_upper(char *name);
static unsigned a64_operand_place(const char *mnemonic, unsigned index);
static int a64_name_listed(const char *name, const char *const *names);
static int a64_is_modifier_token(const struct as_token *token);
static int a64_follower(const struct as_lexer *lex, const struct as_token *token);
static int a64_ends_operand(int follower);
static int a64_names_set_symbol(struct as_ctx *ctx, const struct as_token *token);
static int a64_is_set_ip_name(struct as_ctx *ctx, const struct as_lexer *lex, const struct as_token *token);
static const struct a64_register_name *a64_register_token(const struct as_lexer *lex, const struct as_token *token);
static int a64_reloc_is_pc_relative(uint32_t type);
static int a64_wants_fixup(unsigned field_kind, const struct a64_asm_operand *operand);
static int a64_add_fixup_record(struct a64_encoded *out, const struct a64_form *form, const struct a64_asm_operand *operand, const char **message);
static int a64_needs_symbol(const struct a64_form *form, unsigned modifier);
static int a64_put_target(uint32_t *word, const struct a64_form *form, const struct a64_asm_operand *operand, const char **message);
static int a64_put_immediate12(uint32_t *word, const struct a64_asm_operand *operand, const char **message);
static int a64_put_address_group(uint32_t *word, const struct a64_asm_operand *operand, unsigned size, const char **message);
static int a64_put_memory_offset(uint32_t *word, unsigned field_kind, const struct a64_asm_operand *operand, unsigned scale_log2, const char **message);
static int a64_fold_shifts(const struct a64_form *form, struct a64_asm_inst *inst, const char **message);
static int a64_check_overlap(const struct a64_form *form, const struct a64_asm_inst *inst, const char **message);
static int a64_check_operation_register(const struct a64_asm_inst *inst, const char **message);

/*
 * Encodes one parsed instruction: 0 with the word and its fixup, or -1 with message set when no form takes the operands.
 *
 * Procedure referenced: [ARMARM] the encoding diagram of each instruction
 * (the fixed bits are in the table, the fields are written by
 * a64_put_field), the aliases of the mov, cmp, tst, neg, mvn, mul, mneg,
 * smull, smnegl, umull, umnegl, lsl, lsr, asr, ror, sxt, uxt, ubfx, sbfx,
 * bfxil, ubfiz, sbfiz, bfi, bfc, cset, csetm, cinc, cinv and cneg
 * instructions, the negative immediates of add, sub, adds, subs, cmp and
 * cmn, the immediates of bic, bics, orn and eon, and the
 * CONSTRAINED UNPREDICTABLE register overlaps of the load and store pairs,
 * the write-back forms and the store-exclusives.
 */
int
a64_encode(
	const struct a64_asm_inst *inst,
	struct a64_encoded *out,
	const char **message)
{
	struct a64_asm_inst work;
	const struct a64_form *form;
	const struct a64_asm_operand *operand;
	struct a64_form atomic;
	uint32_t word;
	unsigned condition;
	unsigned size;
	unsigned index;
	int known;
	int wants;
	int status;

	/* Starts from an instruction that is nothing yet. */
	memset(out, 0, sizeof(*out));
	*message = NULL;
	work = *inst;

	/* Rewrites a mov of an immediate to the movz, movn or orr that stands for it, and the other immediate aliases. */
	status = a64_resolve_alias(&work, message);
	if (status != 0)
		return -1;

	/* Finds the first form of the mnemonic that takes these operands. */
	condition = 0;
	form = a64_find_form(&work, work.mnemonic, &condition);

	/* The atomic instructions of Armv8.1 have no rows in the table; their form is built from the parts of the mnemonic. */
	if (form == NULL) {
		status = a64_find_atomic_form(&work, &atomic, message);
		if (status < 0)
			return -1;
		if (status == 1)
			form = &atomic;
	}

	/* The vector instructions have a table of their own; a mnemonic of both is refused only when neither takes it. */
	if (form == NULL) {
		status = a64_vec_encode(&work, &word, message);
		if (status < 0)
			return -1;
		if (status == 0) {
			out->word = word;
			return 0;
		}
	}

	/* No form takes the instruction. */
	if (form == NULL) {
		known = a64_mnemonic_known(work.mnemonic);
		if (known)
			*message = "operand combination not supported";
		else
			*message = "unknown instruction";
		return -1;
	}

	/* Joins an explicit "lsl #n" to the immediate it shifts, which has no field of its own. */
	status = a64_fold_shifts(form, &work, message);
	if (status != 0)
		return -1;

	/* Refuses the register overlaps the architecture leaves unpredictable. */
	status = a64_check_overlap(form, &work, message);
	if (status != 0)
		return -1;

	/* Refuses a cache or TLB operation whose register does not fit the operation. */
	status = a64_check_operation_register(&work, message);
	if (status != 0)
		return -1;

	/* Writes each operand into its field, and keeps the one that holds a symbol as the fixup. */
	word = form->base;
	size = a64_form_size(form);
	for (index = 0;
	     index < form->operand_count;
	     index++) {
		/* A trailing shift the instruction was written without is not there. */
		if (index >= work.operand_count)
			break;
		operand = &work.op[index];

		/* A branch or address target is a symbol (a fixup) or a byte offset (written now). */
		if (form->fields[index] == A64FK_LABEL26 ||
		    form->fields[index] == A64FK_LABEL19 ||
		    form->fields[index] == A64FK_LABEL14 ||
		    form->fields[index] == A64FK_ADR) {
			status = a64_put_target(&word, form, operand, message);
			if (status < 0)
				return -1;
			if (status == 1) {
				status = a64_add_fixup_record(out, form, operand, message);
				if (status != 0)
					return -1;
			}
			continue;
		}

		/* Every other field is written from the operand, and a modifier turns the field's value into a fixup. */
		status = a64_put_field(&word, form->fields[index], operand, form->scale_log2, size, message);
		if (status != 0)
			return -1;
		wants = a64_wants_fixup(form->fields[index], operand);
		if (wants) {
			status = a64_add_fixup_record(out, form, operand, message);
			if (status != 0)
				return -1;
		}
	}

	/* The condition of a conditional branch is part of its mnemonic. */
	status = strcmp(form->mnemonic, "b.cond");
	if (status == 0)
		word |= condition;

	/* A mov of a difference of labels may be negative, which the fixup writes as a movn; a movz as written stays unsigned. */
	status = strcmp(inst->mnemonic, "mov");
	if (status == 0 && out->fixup_count != 0 && out->fixup.reloc_type == ZC_R_AARCH64_MOVW_UABS_G0)
		out->fixup.reloc_type = ZC_R_AARCH64_MOVW_SABS_G0;

	/* Succeeded: the word is complete, and the fixup (if any) is recorded. */
	out->word = word;
	return 0;
}

/*
 * Tells whether a floating-point constant, or an integer constant written in decimal, is one of the immediates of FMOV: 1 with
 * its 8 bits, or 0.
 *
 * Procedure referenced: [ARMARM] VFPExpandImm: the 8 bits are the sign, an
 * exponent from -3 to 4 and the high 4 bits of the fraction, so the values
 * are (16 to 31) / 16 * 2^exponent with either sign.  Zero is none.
 */
int
a64_float_immediate(
	const struct a64_asm_operand *operand,
	unsigned *imm8)
{
	uint64_t bits;
	uint64_t fraction;
	int64_t value;
	int64_t magnitude;
	int exponent;
	unsigned high;
	unsigned sign;

	/* Takes the sign, the exponent and the 4 high bits of the fraction of a binary64 constant. */
	if (operand->kind == A64_OPD_FIMM) {
		bits = (uint64_t)operand->expr.value;
		sign = (unsigned)(bits >> 63);
		exponent = (int)((bits >> 52) & 0x7FFU) - 1023;
		fraction = bits & (((uint64_t)1 << 52) - 1);
		if ((fraction & (((uint64_t)1 << 48) - 1)) != 0)
			return 0;
		if (exponent < -3 || exponent > 4)
			return 0;
		high = (unsigned)(fraction >> 48);
	} else {
		/* An integer written with a prefix is refused: the other assemblers read it as the 8 bits, as another number or not at all. */
		if (operand->prefixed)
			return 0;

		/* An integer is in the set when it is (16 + high) * 2^(exponent + 3) / 128, at most 31 in magnitude. */
		value = operand->expr.value;
		if (value == 0 || value < -31 || value > 31)
			return 0;
		sign = 0;
		magnitude = value;
		if (value < 0) {
			sign = 1;
			magnitude = -value;
		}
		exponent = 0;
		while (magnitude >= ((int64_t)2 << exponent))
			exponent++;
		high = (unsigned)((magnitude << 4) >> exponent) - 16U;
	}

	/* The exponent is 3 bits: -3 to 0 with the top one set, 1 to 4 with it clear. */
	if (exponent <= 0)
		*imm8 = (sign << 7) | 0x40U | ((unsigned)(exponent + 3) << 4) | high;
	else
		*imm8 = (sign << 7) | ((unsigned)(exponent - 1) << 4) | high;
	return 1;
}

/*
 * Reads a decimal number of one or two digits with no leading zero from the text at *position: 1 with the number and the position after it, or 0.
 */
static int
a64_system_register_number(
	const char *name,
	size_t *position,
	unsigned limit,
	unsigned *value)
{
	size_t at;
	unsigned number;

	at = *position;
	if (name[at] < '0' || name[at] > '9')
		return 0;

	number = (unsigned)(name[at] - '0');
	at++;
	if (name[at] >= '0' && name[at] <= '9') {
		/* A leading zero is not a spelling of the register. */
		if (number == 0)
			return 0;
		number = number * 10 + (unsigned)(name[at] - '0');
		at++;
	}

	if (number > limit)
		return 0;

	*value = number;
	*position = at;
	return 1;
}

/*
 * Looks a system register up by its name, or in the general form s<op0>_<op1>_c<CRn>_c<CRm>_<op2> (lower case only, op0 2 or 3): 0 with the encoded value, or -1 when the text is neither.
 */
static int
a64_system_register_lookup(
	const char *name,
	unsigned *value)
{
	size_t position;
	unsigned op0;
	unsigned op1;
	unsigned crn;
	unsigned crm;
	unsigned op2;
	unsigned index;
	int different;
	int found;

	/* The names of the table. */
	for (index = 0;
	     a64_system_register_names[index].name != NULL;
	     index++) {
		different = strcmp(name, a64_system_register_names[index].name);
		if (different == 0) {
			*value = a64_system_register_names[index].value;
			return 0;
		}
	}

	/*
	 * The breakpoint and watchpoint registers dbg<b|w><v|c>r<n>_el1, n 0 to 15: op0 2, op1 0, CRn 0, CRm n and op2 4
	 * (bvr), 5 (bcr), 6 (wvr) or 7 (wcr).
	 *
	 * Values referenced: [ARMARM] the descriptions of DBGBVR<n>_EL1, DBGBCR<n>_EL1, DBGWVR<n>_EL1 and DBGWCR<n>_EL1.
	 */
	different = strncmp(name, "dbg", 3);
	if (different == 0 &&
	    (name[3] == 'b' || name[3] == 'w') &&
	    (name[4] == 'v' || name[4] == 'c') &&
	    name[5] == 'r') {
		position = 6;
		found = a64_system_register_number(name, &position, 15, &crm);
		different = 1;
		if (found)
			different = strcmp(name + position, "_el1");
		if (different == 0) {
			op2 = 4U;
			if (name[3] == 'w')
				op2 += 2U;
			if (name[4] == 'c')
				op2 += 1U;
			*value = A64_SYSREG(2U, 0U, 0U, crm, op2);
			return 0;
		}
	}

	/* The general form. */
	if (name[0] != 's')
		return -1;

	position = 1;
	found = a64_system_register_number(name, &position, 3, &op0);
	if (!found || op0 < 2 || name[position] != '_')
		return -1;
	position++;
	found = a64_system_register_number(name, &position, 7, &op1);
	if (!found || name[position] != '_' || name[position + 1] != 'c')
		return -1;
	position += 2;
	found = a64_system_register_number(name, &position, 15, &crn);
	if (!found || name[position] != '_' || name[position + 1] != 'c')
		return -1;
	position += 2;
	found = a64_system_register_number(name, &position, 15, &crm);
	if (!found || name[position] != '_')
		return -1;
	position++;
	found = a64_system_register_number(name, &position, 7, &op2);
	if (!found || name[position] != '\0')
		return -1;

	/* Succeeded: the five fields make the value. */
	*value = (op0 << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2;
	return 0;
}

/*
 * Parses one operand (register, #immediate with modifier, memory, target, shift, condition, barrier): 0, or -1 after a diagnostic.
 * A system register is read by the caller, in its place in mrs and msr.
 *
 * The register, shift, extension, condition and barrier words are read in
 * lower case or all upper case, as LLVM and GNU read them.  place, a set of
 * A64_PLACE_* bits, says what stands at the operand: in the literal of a
 * load an upper case word is a symbol; a condition or barrier name in its
 * own place is that keyword; elsewhere an upper case one is a symbol before
 * an operator or when .set, .equ or = has defined it.
 */
int
a64_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct a64_asm_operand *operand,
	unsigned place)
{
	struct as_token token;
	const struct a64_register_name *entry;
	char name[32];
	unsigned code;
	unsigned amount;
	unsigned index;
	int different;
	int found;
	int status;
	int upper;
	int follower;
	int keyword;
	int literal;
	int number;
	int amount_follows;
	int bare;
	int is_set;

	literal = (place & A64_PLACE_LITERAL) != 0;
	number = (place & A64_PLACE_NUMBER) != 0;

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

	/* A '[' begins a memory operand. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '[') {
		as_lex_next(lex, &token);
		status = a64_parse_memory(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A '#' begins an immediate: a floating-point constant, or an expression, which may carry a modifier. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '#') {
		as_lex_next(lex, &token);
		status = a64_parse_float(ctx, lex, operand);
		if (status < 0)
			return -1;
		if (status == 1)
			return 0;
		operand->kind = A64_OPD_IMM;
		operand->prefixed = a64_is_prefixed_number(token.text + 1, lex->text + lex->length);
		status = a64_parse_immediate(ctx, lex, &operand->expr);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A '{' begins a list of vector registers. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '{') {
		status = a64_vec_parse_operand(ctx, lex, operand);
		if (status < 0)
			return -1;
		return 0;
	}

	/* A '=' begins the value of a load from a literal pool. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '=') {
		as_lex_next(lex, &token);
		operand->kind = A64_OPD_LITERAL;
		status = as_parse_expr(ctx, lex, &operand->expr);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A modifier without the '#' is the symbol of adrp or the immediate of an add; the form decides which. */
	if (token.kind == AS_TOK_PUNCT && token.punct == ':') {
		operand->kind = A64_OPD_TARGET;
		status = a64_parse_modifier(ctx, lex, &operand->expr);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A name may be a register, a shift, a condition or a barrier option; anything else is a symbol. */
	if (token.kind == AS_TOK_NAME && token.length < sizeof(name)) {
		memcpy(name, token.text, token.length);
		name[token.length] = '\0';

		/* An upper case name is folded, and may then be a keyword; one not folded matches no word below. */
		upper = 0;
		if (!literal)
			upper = a64_fold_upper(name);
		follower = a64_follower(lex, &token);
		amount_follows = a64_amount_follows(lex, &token);

		/* Whether a condition or barrier word outside its own place is a keyword rather than a .set symbol. */
		is_set = a64_names_set_symbol(ctx, &token);
		keyword = 1;
		if (upper)
			keyword = a64_ends_operand(follower);
		if (keyword && is_set)
			keyword = 0;

		/* A register, read even when .set has defined its upper case name, but not before an operator. */
		entry = a64_register_lookup(name, token.length);
		if (entry != NULL && upper && !a64_ends_operand(follower))
			entry = NULL;
		if (entry != NULL) {
			as_lex_next(lex, &token);
			operand->kind = A64_OPD_REG;
			operand->reg = entry->reg;
			operand->size = entry->size;
			operand->is_fp = entry->is_fp;
			return 0;
		}

		/* ip0 or ip1 that .set has defined is refused where GNU as reads the register and LLVM the symbol. */
		if ((place & (A64_PLACE_LITERAL | A64_PLACE_MOVE_WIDE)) == 0 && a64_is_set_ip_name(ctx, lex, &token)) {
			zc_error(as_diag(ctx), as_location(ctx), "'%.*s' is a reserved word here", (int)token.length, token.text);
			return -1;
		}

		/*
		 * msl, or a shift in upper case, without its amount: a symbol where a number alone is taken,
		 * and refused elsewhere, where LLVM reads the keyword and GNU as a symbol.
		 */
		bare = !amount_follows && !literal && !number;
		if (bare && (strcmp(name, "msl") == 0 || (upper && a64_name_listed(name, a64_shift_names)))) {
			zc_error(as_diag(ctx), as_location(ctx), "'%.*s' without its amount is a reserved word here", (int)token.length, token.text);
			return -1;
		}

		/* A vector register with its arrangement. */
		status = a64_vec_parse_operand(ctx, lex, operand);
		if (status < 0)
			return -1;
		if (status == 1)
			return 0;

		/* A shift, whose amount follows. */
		for (index = 0;
		     a64_shift_names[index] != NULL;
		     index++) {
			different = strcmp(name, a64_shift_names[index]);
			if (different == 0 && !amount_follows && (upper || is_set))
				different = 1;
			if (different == 0) {
				as_lex_next(lex, &token);
				status = a64_parse_shift_amount(ctx, lex, &amount);
				if (status != 0)
					return -1;
				operand->kind = A64_OPD_SHIFT;
				operand->shift_type = index;
				operand->shift_amount = amount;
				return 0;
			}
		}

		/* An extension, whose amount may follow after a '#'. */
		for (index = 0;
		     a64_extend_names[index] != NULL;
		     index++) {
			different = strcmp(name, a64_extend_names[index]);
			if (different == 0 && (place & A64_PLACE_EXTEND) == 0 && ((!upper && is_set) || (upper && number)))
				different = 1;
			if (different == 0) {
				as_lex_next(lex, &token);
				amount = 0;
				status = as_lex_peek(lex, &token);
				if (status != 0)
					return -1;
				if (token.kind == AS_TOK_PUNCT && token.punct == '#') {
					status = a64_parse_shift_amount(ctx, lex, &amount);
					if (status != 0)
						return -1;
				}
				operand->kind = A64_OPD_EXTEND;
				operand->value = index;
				operand->shift_amount = amount;
				return 0;
			}
		}

		/* A condition. */
		found = a64_condition_lookup(name, token.length, &code);
		if (found == 0 && (keyword || (place & A64_PLACE_CONDITION) != 0)) {
			as_lex_next(lex, &token);
			operand->kind = A64_OPD_COND;
			operand->value = code;
			return 0;
		}

		/* A barrier option. */
		for (index = 0;
		     a64_barrier_names[index].name != NULL;
		     index++) {
			different = strcmp(name, a64_barrier_names[index].name);
			if (different == 0 && (keyword || (place & A64_PLACE_BARRIER) != 0)) {
				as_lex_next(lex, &token);
				operand->kind = A64_OPD_BARRIER;
				operand->value = a64_barrier_names[index].option;
				return 0;
			}
		}
	}

	/* Anything else is an expression: the target of a branch or the symbol of adr and adrp. */
	operand->kind = A64_OPD_TARGET;
	status = as_parse_expr(ctx, lex, &operand->expr);
	if (status != 0)
		return -1;

	/* A number written without the '#' is an immediate. */
	if (operand->expr.modifier == 0 && a64_is_constant(&operand->expr)) {
		operand->kind = A64_OPD_IMM;
		operand->prefixed = a64_is_prefixed_number(token.text, lex->text + lex->length);
	}

	/* Succeeded: the target or the immediate is parsed. */
	return 0;
}

/*
 * Looks the operation of dc, ic, bti, psb, tsb, prfm or prfum up: 0 with its encoded value, or -1 when the instruction has no such operation.
 */
static int
a64_system_operation_lookup(
	const char *mnemonic,
	const char *name,
	unsigned *value)
{
	unsigned index;
	int different;

	/* The unscaled prefetch has the operations of prfm. */
	different = strcmp(mnemonic, "prfum");
	if (different == 0)
		mnemonic = "prfm";

	/* The entries of the instruction. */
	for (index = 0;
	     a64_sysop_names[index].name != NULL;
	     index++) {
		if (strcmp(mnemonic, a64_sysop_names[index].mnemonic) != 0)
			continue;
		if (strcmp(name, a64_sysop_names[index].name) != 0)
			continue;

		*value = a64_sysop_names[index].value;
		return 0;
	}

	/* No such operation. */
	return -1;
}

/*
 * Tells whether an operand is the place of a system register: the second of mrs and the first of msr.
 */
static int
a64_is_system_register_place(
	const char *mnemonic,
	unsigned operand_index)
{
	/* mrs reads the register into its first operand. */
	if (strcmp(mnemonic, "mrs") == 0 && operand_index == 1)
		return 1;

	/* msr writes the register of its first operand. */
	if (strcmp(mnemonic, "msr") == 0 && operand_index == 0)
		return 1;

	/* Any other place holds no system register. */
	return 0;
}

/*
 * Tells whether a name token is a system register, by its name or in the general form, or a processor state field of
 * msr #imm: 1 for a system register (with the encoded value, and the field plus 1 in pstate when it is also one, else
 * 0), 2 for a processor state field alone (in pstate), or 0.
 */
static int
a64_system_register_token(
	const struct as_token *token,
	unsigned *value,
	unsigned *pstate)
{
	char name[32];
	size_t index;
	int different;
	int found;

	/* A name too long for any system register is not one. */
	*pstate = 0;
	if (token->length >= sizeof(name))
		return 0;

	/* The name is compared in lower case, as a system register may be written in any case (CurrentEL). */
	for (index = 0; index < token->length; index++)
		name[index] = (char)tolower((unsigned char)token->text[index]);
	name[token->length] = '\0';
	for (index = 0;
	     a64_pstate_names[index].name != NULL;
	     index++) {
		different = strcmp(name, a64_pstate_names[index].name);
		if (different == 0)
			*pstate = a64_pstate_names[index].value + 1U;
	}
	found = a64_system_register_lookup(name, value);
	if (found != 0)
		return *pstate != 0 ? 2 : 0;

	/* Succeeded: the name is a system register. */
	return 1;
}

/*
 * Tells whether the first operand of an instruction is the name of an operation, as that of dc, ic, bti, psb, tsb and prfm is.
 */
static int
a64_has_operation_names(
	const char *mnemonic)
{
	unsigned index;
	int different;

	/* The unscaled prefetch has the operations of prfm. */
	different = strcmp(mnemonic, "prfum");
	if (different == 0)
		mnemonic = "prfm";

	/* Looks for any operation of the instruction. */
	for (index = 0;
	     a64_sysop_names[index].name != NULL;
	     index++) {
		if (strcmp(mnemonic, a64_sysop_names[index].mnemonic) == 0)
			return 1;
	}

	/* The instruction has none. */
	return 0;
}

/*
 * Parses the operation name of dc, ic, tlbi, at, bti, psb, tsb, prfm or prfum: 0, or -1 after a diagnostic.
 *
 * Those of dc, ic, tlbi and at are read in any case and those of prfm and
 * bti in lower or all upper case, as LLVM and GNU read them; written is the
 * mnemonic as the source has it, for the messages.
 */
static int
a64_parse_system_operation(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const char *mnemonic,
	const char *written,
	struct a64_asm_operand *operand)
{
	struct as_token token;
	char name[32];
	unsigned value;
	size_t index;
	int status;
	int any_case;
	int upper_case;

	/* The name is the next token. */
	memset(operand, 0, sizeof(*operand));
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;

	if (token.length >= sizeof(name)) {
		zc_error(as_diag(ctx), as_location(ctx), "unknown operation of '%s'", written);
		return -1;
	}

	memcpy(name, token.text, token.length);
	name[token.length] = '\0';

	/* Folds the name by the rule of its instruction. */
	any_case = strcmp(mnemonic, "dc") == 0 || strcmp(mnemonic, "ic") == 0 || strcmp(mnemonic, "tlbi") == 0 || strcmp(mnemonic, "at") == 0;
	upper_case = strcmp(mnemonic, "prfm") == 0 || strcmp(mnemonic, "prfum") == 0 || strcmp(mnemonic, "bti") == 0;
	if (any_case) {
		for (index = 0; index < token.length; index++)
			name[index] = (char)tolower((unsigned char)name[index]);
	} else if (upper_case) {
		(void)a64_fold_upper(name);
	}

	status = a64_system_operation_lookup(mnemonic, name, &value);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "unknown operation '%.*s' of '%s'", (int)token.length, token.text, written);
		return -1;
	}

	/* Succeeded: the operation. */
	operand->kind = A64_OPD_SYSOP;
	operand->value = value;
	return 0;
}

/*
 * Parses, encodes and emits one instruction line.
 */
static int
a64_as_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	struct a64_asm_inst inst;
	struct a64_encoded encoded;
	struct as_fixup fixup;
	struct as_token token;
	unsigned char bytes[4];
	char dotted[8];
	char lowered[32];
	const char *message;
	const char *written;
	uint64_t start;
	size_t length;
	unsigned index;
	unsigned code;
	int label_index;
	unsigned pstate;
	int is_system_register;
	int at_end;
	int accepted;
	int status;
	unsigned place;

	/* The mnemonic is read in any case, as LLVM and GNU read it; the messages keep the written one. */
	written = mnemonic;
	length = strlen(mnemonic);
	if (length < sizeof(lowered)) {
		for (index = 0; index <= length; index++)
			lowered[index] = (char)tolower((unsigned char)mnemonic[index]);
		mnemonic = lowered;
	}

	/* A conditional branch may be spelled without its dot: bne is b.ne. */
	status = -1;
	if (mnemonic[0] == 'b')
		status = a64_condition_lookup(mnemonic + 1, strlen(mnemonic + 1), &code);
	if (status == 0) {
		sprintf(dotted, "b.%s", mnemonic + 1);
		mnemonic = dotted;
	}

	/* Starts from an instruction with no operands. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = mnemonic;
	label_index = a64_label_operand_index(mnemonic);

	/* Reads the operands, separated by commas. */
	at_end = as_lex_at_end(lex);
	while (!at_end) {
		if (inst.operand_count == 5) {
			zc_error(as_diag(ctx), as_location(ctx), "too many operands for '%s'", written);
			return -1;
		}
		status = as_lex_peek(lex, &token);
		if (status != 0)
			return -1;
		is_system_register = 0;
		code = 0;
		pstate = 0;
		if (token.kind == AS_TOK_NAME && a64_is_system_register_place(mnemonic, inst.operand_count))
			is_system_register = a64_system_register_token(&token, &code, &pstate);
		if (token.kind == AS_TOK_NAME && inst.operand_count == 0 && a64_has_operation_names(mnemonic)) {
			/* The operation of dc, ic, bti, psb, tsb and prfm is a name only here, so that its names stay free as symbols elsewhere. */
			status = a64_parse_system_operation(ctx, lex, mnemonic, written, &inst.op[0]);
		} else if (is_system_register) {
			/* A system register is a name only in its place in mrs and msr, so that its names stay free as symbols elsewhere. */
			as_lex_next(lex, &token);
			memset(&inst.op[inst.operand_count], 0, sizeof(inst.op[0]));
			inst.op[inst.operand_count].kind = is_system_register == 2 ? A64_OPD_PSTATE : A64_OPD_SYSREG;
			inst.op[inst.operand_count].value = code;
			inst.op[inst.operand_count].pstate = pstate;
			status = 0;
		} else if (token.kind == AS_TOK_NAME && (int)inst.operand_count == label_index) {
			/* A name in the place of a label is a symbol, whatever else its spelling means. */
			memset(&inst.op[inst.operand_count], 0, sizeof(inst.op[0]));
			inst.op[inst.operand_count].kind = A64_OPD_TARGET;
			status = as_parse_expr(ctx, lex, &inst.op[inst.operand_count].expr);
		} else {
			place = a64_operand_place(mnemonic, inst.operand_count);
			status = a64_parse_operand(ctx, lex, &inst.op[inst.operand_count], place);
		}
		if (status != 0)
			return -1;
		inst.operand_count++;
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/* A load of "=value" becomes a move of the value, or a load from the literal pool. */
	status = a64_resolve_literal(ctx, &inst);
	if (status != 0)
		return -1;

	/* The assembler takes only a symbol as a branch or address target: a plain number is refused, not read as an offset. */
	for (index = 0;
	     index < inst.operand_count;
	     index++) {
		if (inst.op[index].kind == A64_OPD_TARGET && inst.op[index].expr.modifier == 0 && a64_is_constant(&inst.op[index].expr)) {
			zc_error(as_diag(ctx), as_location(ctx), "the target of '%s' must be a symbol", written);
			return -1;
		}
	}

	/* Encodes the instruction. */
	status = a64_encode(&inst, &encoded, &message);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "%s: '%s'", message, written);
		return -1;
	}

	/* A .tlsdesccall before the line names this instruction. */
	a64_waiting_tlsdesccall(ctx, 1);

	/* Appends the word to the current section, least significant byte first. */
	start = as_offset(ctx);
	zc_put_le(bytes, encoded.word, 4);
	as_emit_bytes(ctx, bytes, 4);

	/* Registers the field that holds a symbol. */
	if (encoded.fixup_count != 0) {
		memset(&fixup, 0, sizeof(fixup));
		fixup.offset = start;
		fixup.reloc_type = encoded.fixup.reloc_type;
		fixup.expr = encoded.fixup.expr;
		fixup.pc_relative = encoded.fixup.pc_relative;
		fixup.size = 4;
		fixup.flags = encoded.fixup.flags;
		if (a64_reloc_uses_got(fixup.reloc_type))
			fixup.flags |= AS_FIXUP_KEEP_SYMBOL;
		as_add_fixup(ctx, &fixup);
	}

	/* Succeeded: the instruction is in the section. */
	return 0;
}

/*
 * Rewrites "ldr Xt, =value" into the instruction that loads the value.
 *
 * A value that is one non-zero 16-bit chunk of the register (or none) is a
 * movz of that chunk, so that no memory is read for it.  Any other value,
 * and every symbol, becomes a load from a word of the literal pool of the
 * section, which the core writes at the next .ltorg or at the end of the
 * section.  An instruction that is not an "ldr" of a general register is
 * left for the encoder to refuse.
 *
 * Procedure referenced: the "ldr Xt, =expr" pseudo-instruction of the
 * assembler (LDR literal, the movz and the pool word it stands for); the
 * movz is chosen as the LLVM and GNU assemblers choose it.
 */
static int
a64_resolve_literal(
	struct as_ctx *ctx,
	struct a64_asm_inst *inst)
{
	struct as_expr expr;
	uint64_t value;
	uint32_t symbol;
	unsigned width;
	unsigned chunk;
	unsigned chunks;
	unsigned nonzero;
	unsigned position;
	int different;
	int constant;

	/* Only an ldr of a general register and a value is a pseudo-instruction. */
	different = strcmp(inst->mnemonic, "ldr");
	if (different != 0)
		return 0;
	if (inst->operand_count != 2 || inst->op[1].kind != A64_OPD_LITERAL)
		return 0;
	if (inst->op[0].kind != A64_OPD_REG || inst->op[0].is_fp || inst->op[0].reg == A64_SP)
		return 0;
	expr = inst->op[1].expr;

	/* A modifier names a relocation of an instruction field, which a pool word is not. */
	if (expr.modifier != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "a modifier cannot be used with a literal");
		return -1;
	}

	/* A number that is one chunk of the register is a movz of that chunk. */
	width = (unsigned)inst->op[0].size * 8;
	constant = a64_is_constant(&expr);
	if (constant) {
		if (width == 32 && (expr.value < -2147483647 - 1 || expr.value > 4294967295)) {
			zc_error(as_diag(ctx), as_location(ctx), "the immediate does not fit in 32 bits");
			return -1;
		}
		value = (uint64_t)expr.value;
		if (width == 32)
			value &= 0xFFFFFFFFUL;

		/* Finds the one chunk that is not zero, if there is only one. */
		chunks = width / 16;
		nonzero = 0;
		position = 0;
		for (chunk = 0;
		     chunk < chunks;
		     chunk++) {
			if (((value >> (16 * chunk)) & 0xFFFF) != 0) {
				nonzero++;
				position = chunk;
			}
		}
		if (nonzero <= 1) {
			inst->mnemonic = "movz";
			inst->op[1].kind = A64_OPD_IMM;
			inst->op[1].expr.value = (int64_t)((value >> (16 * position)) & 0xFFFF);
			inst->op[1].value = 1;
			inst->op[1].shift_type = 0;
			inst->op[1].shift_amount = 16 * position;
			return 0;
		}
	}

	/* Any other value is a word of the pool, and the instruction loads it from its label. */
	symbol = as_literal_add(ctx, &expr, width / 8);
	memset(&inst->op[1], 0, sizeof(inst->op[1]));
	inst->op[1].kind = A64_OPD_TARGET;
	inst->op[1].expr.symbol = symbol;

	/* Succeeded: the instruction names the pool word. */
	return 0;
}

/*
 * Returns the position of the operand that is a label in the instruction (0, 1 or 2), or -1 if no operand is.
 *
 * Values referenced: [ARMARM] the encoding diagrams of B, BL, B.cond, CBZ, CBNZ, TBZ, TBNZ, ADR and ADRP (the label operand).
 */
static int
a64_label_operand_index(
	const char *mnemonic)
{
	/* The branches whose only operand is a label. */
	if (strcmp(mnemonic, "b") == 0 || strcmp(mnemonic, "bl") == 0 || strncmp(mnemonic, "b.", 2) == 0)
		return 0;

	/* The instructions with a register first and a label second. */
	if (strcmp(mnemonic, "cbz") == 0 || strcmp(mnemonic, "cbnz") == 0 || strcmp(mnemonic, "adr") == 0 || strcmp(mnemonic, "adrp") == 0)
		return 1;

	/* The test-and-branch names a register and a bit number before its label. */
	if (strcmp(mnemonic, "tbz") == 0 || strcmp(mnemonic, "tbnz") == 0)
		return 2;

	/* Any other instruction has no label operand. */
	return -1;
}

/*
 * Tells whether a relocation type makes the linker give its symbol a slot in the GOT or a TLS entry (1), or not (0).
 *
 * Values referenced: [AAELF64] static relocations: the GOT-relative and TLS types (ADR_GOT_PAGE, LD64_GOT_LO12_NC, TLSGD_*, TLSIE_*, TLSDESC_*).
 * The slot belongs to the symbol, so the relocation cannot be rewritten against the section the symbol is in.
 */
static int
a64_reloc_uses_got(
	uint32_t type)
{
	/* The types whose calculation names a GOT entry of the symbol. */
	switch (type) {
	case ZC_R_AARCH64_ADR_GOT_PAGE:
	case ZC_R_AARCH64_LD64_GOT_LO12_NC:
	case ZC_R_AARCH64_TLSGD_ADR_PAGE21:
	case ZC_R_AARCH64_TLSGD_ADD_LO12_NC:
	case ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
	case ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
	case ZC_R_AARCH64_TLSDESC_ADR_PAGE21:
	case ZC_R_AARCH64_TLSDESC_LD64_LO12:
	case ZC_R_AARCH64_TLSDESC_ADD_LO12:
		return 1;

	default:
		break;
	}

	/* Any other type is computed from the symbol's address or offset and may name its section. */
	return 0;
}

/*
 * Patches a fixup resolved inside the object, or keeps page-relative ones as relocations.
 *
 * The data types (the absolute and relative words a jump table or a .word
 * of a difference leaves) are written here as well, after a check of their
 * range.  The page and GOT and TLS types are left to the linker.
 *
 * Values referenced: [AAELF64] static relocations: the data types
 * R_AARCH64_ABS16, ABS32, ABS64, PREL16, PREL32 and PREL64 (field size and
 * overflow check), and the instruction types, each of whose calculation
 * a64_patch_field carries out.
 */
static int
a64_as_apply_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	const char *message;
	uint32_t word;
	int64_t minimum;
	int64_t maximum;
	unsigned size;
	int full_width;
	int status;

	/* Takes the size and the range of values of each data type that can be written here. */
	full_width = 0;
	size = 0;
	minimum = 0;
	maximum = 0;
	switch (fixup->reloc_type) {
	case ZC_R_AARCH64_ABS16:
		size = 2;
		minimum = -32768;
		maximum = 65535;
		break;

	case ZC_R_AARCH64_ABS32:
		size = 4;
		minimum = -2147483647 - 1;
		maximum = 4294967295;
		break;

	case ZC_R_AARCH64_ABS64:
	case ZC_R_AARCH64_PREL64:
		size = 8;
		full_width = 1;
		break;

	case ZC_R_AARCH64_PREL16:
		size = 2;
		minimum = -32768;
		maximum = 32767;
		break;

	case ZC_R_AARCH64_PREL32:
		size = 4;
		minimum = -2147483647 - 1;
		maximum = 2147483647;
		break;

	case ZC_R_AARCH64_ADR_PREL_PG_HI21:
	case ZC_R_AARCH64_ADR_GOT_PAGE:
	case ZC_R_AARCH64_LD64_GOT_LO12_NC:
	case ZC_R_AARCH64_TLSGD_ADR_PAGE21:
	case ZC_R_AARCH64_TLSGD_ADD_LO12_NC:
	case ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
	case ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12:
	case ZC_R_AARCH64_TLSLD_ADD_DTPREL_LO12:
	case ZC_R_AARCH64_TLSLD_LDST8_DTPREL_LO12:
	case ZC_R_AARCH64_TLSLD_LDST16_DTPREL_LO12:
	case ZC_R_AARCH64_TLSLD_LDST32_DTPREL_LO12:
	case ZC_R_AARCH64_TLSLD_LDST64_DTPREL_LO12:
	case ZC_R_AARCH64_TLSDESC_ADR_PAGE21:
	case ZC_R_AARCH64_TLSDESC_LD64_LO12:
	case ZC_R_AARCH64_TLSDESC_ADD_LO12:
	case ZC_R_AARCH64_TLSDESC_CALL:
		/* The page of an address, the GOT and the thread offsets are known only to the linker, so these stay relocations; a descriptor call computes nothing and takes no number. */
		return 1;

	default:
		/* The remaining types are fields of an instruction, written by the shared patcher. */
		break;
	}

	/* A data field is the size the type writes. */
	if (size != 0) {
		if (fixup->size != size) {
			zc_error(as_diag(ctx), as_location(ctx), "relocation type %u does not fit a field of %u bytes", (unsigned)fixup->reloc_type, fixup->size);
			return -1;
		}

		/* Refuses a value the field cannot hold. */
		if (!full_width) {
			if (value < minimum || value > maximum) {
				zc_error(as_diag(ctx), as_location(ctx), "value %ld does not fit in %u bytes", (long)value, size);
				return -1;
			}
		}

		/* Writes the value, least significant byte first. */
		zc_put_le(place, (uint64_t)value, size);

		/* Succeeded: the data field is written. */
		return 0;
	}

	/* A difference of labels in an add or sub immediate has no modifier to take the low bits, so it must fit the 12 bits whole. */
	if (fixup->reloc_type == ZC_R_AARCH64_ADD_ABS_LO12_NC && fixup->expr.modifier == 0 && (value < 0 || value > 4095)) {
		zc_error(as_diag(ctx), as_location(ctx), "the immediate does not fit in 12 bits");
		return -1;
	}

	/* An instruction field is one word. */
	if (fixup->size != 4) {
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u does not fit a field of %u bytes", (unsigned)fixup->reloc_type, fixup->size);
		return -1;
	}

	/* Patches the field in the word the encoder wrote. */
	message = NULL;
	word = (uint32_t)zc_get_le(place, 4);
	status = a64_patch_field(fixup->reloc_type, &word, value, &message);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "%s", message);
		return -1;
	}
	zc_put_le(place, word, 4);

	/* Succeeded: the instruction field is written. */
	return 0;
}

/*
 * Maps :lo12:, :got: and the other modifiers to their numbers, 0 when unknown.
 */
static unsigned
a64_as_modifier(
	const char *name)
{
	unsigned index;
	int different;

	/* Looks the name up; the names are written in lower case. */
	for (index = 0;
	     a64_modifier_names[index].name != NULL;
	     index++) {
		different = strcmp(name, a64_modifier_names[index].name);
		if (different == 0)
			return a64_modifier_names[index].number;
	}

	/* The target has no such modifier (arm64 has no @plt). */
	return 0;
}

/*
 * Handles the arm64 directives (.inst, .xword, .dword, .variant_pcs,
 * .tlsdesccall and .arch); 0 for others.
 *
 * .xword and .dword are 64-bit words, the same as .quad.  .arch accepts the
 * baseline armv8-a and armv8.1-a, with any extension list after them
 * (+fp+simd and the like) ignored.  It selects nothing: the atomic
 * instructions of Armv8.1 are assembled whatever .arch says.
 */
static int
a64_as_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	struct as_token token;
	char value[64];
	size_t length;
	size_t name_length;
	int different;
	int status;

	/* .inst writes instructions given as numbers. */
	different = strcmp(name, "inst");
	if (different == 0) {
		status = a64_as_inst(ctx, lex);
		if (status != 0)
			return -1;
		return 1;
	}

	/* .xword and .dword write 64-bit words, which the core writes under the name .quad. */
	different = strcmp(name, "xword");
	if (different != 0)
		different = strcmp(name, "dword");
	if (different == 0) {
		status = as_directive(ctx, "quad", lex);
		return status;
	}

	/* .variant_pcs marks a symbol in the symbol table. */
	different = strcmp(name, "variant_pcs");
	if (different == 0) {
		status = a64_directive_variant_pcs(ctx, lex);
		return status;
	}

	/* Alignment between a .tlsdesccall and its instruction could pad the gap, and the assemblers disagree on it. */
	different = strcmp(name, "align");
	if (different != 0)
		different = strcmp(name, "p2align");
	if (different != 0)
		different = strcmp(name, "balign");
	if (different == 0 && a64_waiting_tlsdesccall(ctx, 0)) {
		zc_error(as_diag(ctx), as_location(ctx), "an instruction must follow .tlsdesccall");
		return -1;
	}

	/* .tlsdesccall marks the call of a TLS descriptor for the linker. */
	different = strcmp(name, "tlsdesccall");
	if (different == 0) {
		status = a64_directive_tlsdesccall(ctx, lex);
		return status;
	}

	/* Any other directive but .arch is the core's. */
	different = strcmp(name, "arch");
	if (different != 0)
		return 0;

	/* Gathers the text of the architecture name, which the lexer reads as several tokens. */
	length = 0;
	value[0] = '\0';
	for (;;) {
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind == AS_TOK_END)
			break;
		if (token.kind == AS_TOK_STRING || length + token.length >= sizeof(value)) {
			zc_error(as_diag(ctx), as_location(ctx), "unsupported architecture");
			return -1;
		}
		memcpy(value + length, token.text, token.length);
		length += token.length;
		value[length] = '\0';
	}

	/* Only the baseline architecture and Armv8.1, with or without extensions after the name. */
	name_length = 0;
	if (length >= 7 && memcmp(value, "armv8-a", 7) == 0)
		name_length = 7;
	else if (length >= 9 && memcmp(value, "armv8.1-a", 9) == 0)
		name_length = 9;
	if (name_length == 0 || (length > name_length && value[name_length] != '+')) {
		zc_error(as_diag(ctx), as_location(ctx), "unsupported architecture '%s'", value);
		return -1;
	}

	/* Succeeded: the directive is handled. */
	return 1;
}

/*
 * Records an R_AARCH64_TLSDESC_CALL at the place of the next instruction, the call of the TLS descriptor of the named variable: 1, or -1
 * after a diagnostic.
 *
 * The directive writes no bytes.  The instruction it names has to be written at its place: other bytes there (data, padding or nothing
 * at all) would be rewritten by the linker in place of the call.  The fixup is marked as followed until that instruction comes, and the
 * assembler core refuses one still marked at the end.
 *
 * Values referenced: [AAELF64] R_AARCH64_TLSDESC_CALL 569: marks the BLR of the descriptor sequence for relaxation and computes nothing.
 */
static int
a64_directive_tlsdesccall(
	struct as_ctx *ctx,
	struct as_lexer *lex)
{
	struct as_fixup fixup;
	struct as_expr expr;
	int status;

	/* The operand is the variable itself. */
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;
	if (expr.symbol == 0 || expr.minus_symbol != 0 || expr.value != 0 || expr.modifier != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a symbol name after .tlsdesccall");
		return -1;
	}

	/* Records the fixup at the place of the instruction to come. */
	memset(&fixup, 0, sizeof(fixup));
	fixup.offset = as_offset(ctx);
	fixup.size = 4;
	fixup.reloc_type = ZC_R_AARCH64_TLSDESC_CALL;
	fixup.expr = expr;
	fixup.flags = AS_FIXUP_KEEP_SYMBOL | AS_FIXUP_FOLLOWED;
	as_add_fixup(ctx, &fixup);

	/* Counts it, so that the instructions written from now on look for it. */
	as_set_state(ctx, A64_STATE_TLSDESC_WAITING, as_get_state(ctx, A64_STATE_TLSDESC_WAITING) + 1);

	/* Succeeded: the directive is handled; the caller refuses anything after the name. */
	return 1;
}

/*
 * Tells whether a .tlsdesccall waits for an instruction at the place of the next byte (1) or not (0); take marks those as followed.
 */
static int
a64_waiting_tlsdesccall(
	struct as_ctx *ctx,
	int take)
{
	struct as_pending_fixup *pending;
	int64_t waiting;
	uint64_t offset;
	size_t index;
	int found;

	/* Nothing waits for an instruction, which is the usual case. */
	waiting = as_get_state(ctx, A64_STATE_TLSDESC_WAITING);
	if (waiting == 0)
		return 0;

	/* Several directives may name one instruction; those of another place or section keep waiting. */
	offset = as_offset(ctx);
	found = 0;
	for (index = ctx->fixups.count;
	     index > 0;
	     index--) {
		pending = zc_vec_at(&ctx->fixups, index - 1);
		if ((pending->fixup.flags & AS_FIXUP_FOLLOWED) == 0)
			continue;
		if (pending->section != ctx->current || pending->fixup.offset != offset)
			continue;
		found = 1;
		if (take) {
			pending->fixup.flags &= ~AS_FIXUP_FOLLOWED;
			waiting--;

			/* Stops when none waits any more, so that each call does not walk the whole list. */
			if (waiting == 0)
				break;
		}
	}
	as_set_state(ctx, A64_STATE_TLSDESC_WAITING, waiting);

	/* Succeeded: the answer for this place. */
	return found;
}

/* Writes the instruction words of .inst, each a constant of 32 bits: 0, or -1 after a diagnostic. */
static int
a64_as_inst(
	struct as_ctx *ctx,
	struct as_lexer *lex)
{
	struct as_expr expr;
	unsigned char bytes[4];
	int constant;
	int accepted;
	int status;

	/* An empty list writes nothing, as that of a data directive. */
	accepted = !as_lex_at_end(lex);
	while (accepted) {
		status = as_parse_expr(ctx, lex, &expr);
		if (status != 0)
			return -1;
		constant = a64_is_constant(&expr);
		if (!constant || expr.modifier != 0 || expr.value < -2147483647 - 1 || expr.value > 4294967295) {
			zc_error(as_diag(ctx), as_location(ctx), "an instruction word must be a constant of 32 bits");
			return -1;
		}

		/* A word of .inst is an instruction, so a .tlsdesccall before it names it. */
		a64_waiting_tlsdesccall(ctx, 1);

		/* An instruction is stored with the least significant byte first whatever the order of the data. */
		zc_put_le(bytes, (uint64_t)expr.value, 4);
		as_emit_bytes(ctx, bytes, 4);
		accepted = as_lex_accept(lex, ',');
	}

	/* Succeeded: every word is written. */
	return 0;
}

/* Marks the symbol .variant_pcs names as one whose calls do not follow the base procedure call standard: 1, or -1 after a diagnostic. */
static int
a64_directive_variant_pcs(
	struct as_ctx *ctx,
	struct as_lexer *lex)
{
	struct as_token token;
	struct as_symbol *symbol;
	uint32_t id;
	int status;

	/* Reads the name of the symbol. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a symbol name after .variant_pcs");
		return -1;
	}

	/* Sets the bit in st_other, and counts the symbol as used so that an undefined one is written as an external reference. */
	id = as_symbol_lookup(ctx, token.text, token.length);
	symbol = zc_vec_at(&ctx->symbols, id - 1);
	symbol->other |= A64_STO_VARIANT_PCS;
	symbol->referenced = 1;

	/* Succeeded: the directive is handled; the caller refuses anything after the name. */
	return 1;
}

/*
 * Returns the relocation of a data directive of size bytes, 0 when none exists.
 *
 * Values referenced: [AAELF64] data relocations: R_AARCH64_ABS16 259, ABS32 258, ABS64 257, PREL16 262, PREL32 261, PREL64 260.
 */
static uint32_t
a64_as_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	/* A modifier has no meaning in a data word. */
	if (modifier != 0)
		return 0;

	/* A PC-relative data value. */
	if (pc_relative) {
		if (size == 2)
			return ZC_R_AARCH64_PREL16;
		if (size == 4)
			return ZC_R_AARCH64_PREL32;
		if (size == 8)
			return ZC_R_AARCH64_PREL64;
		return 0;
	}

	/* An absolute data value. */
	if (size == 2)
		return ZC_R_AARCH64_ABS16;
	if (size == 4)
		return ZC_R_AARCH64_ABS32;
	if (size == 8)
		return ZC_R_AARCH64_ABS64;

	/* A byte has no relocation, nor has any other size. */
	return 0;
}

/*
 * Fills code padding with nop words.
 *
 * Values referenced: [ARMARM] NOP (the hint instruction 0xD503201F).
 */
static int
a64_as_fill_code(
	unsigned char *out,
	size_t size)
{
	size_t offset;

	/* An instruction is four bytes, so only a multiple of four can be filled. */
	if ((size & 3) != 0)
		return -1;

	/* Writes one nop word after another. */
	for (offset = 0;
	     offset < size;
	     offset += 4)
		zc_put_le(out + offset, A64_NOP_WORD, 4);

	/* Succeeded: the padding is nops. */
	return 0;
}

/*
 * Finds the first form of a mnemonic whose operands match.
 *
 * A written mnemonic "b.ne" names the form "b.cond"; the condition it spells is returned in condition.
 */
static const struct a64_form *
a64_find_form(
	const struct a64_asm_inst *inst,
	const char *mnemonic,
	unsigned *condition)
{
	const struct a64_form *form;
	const char *name;
	unsigned index;
	int different;
	int matches;
	int status;

	/* A branch with a condition spells the condition after a dot. */
	name = mnemonic;
	if (mnemonic[0] == 'b' && mnemonic[1] == '.') {
		status = a64_condition_lookup(mnemonic + 2, strlen(mnemonic + 2), condition);
		if (status != 0)
			return NULL;
		name = "b.cond";
	}

	/* Tries the forms of the mnemonic in the order of the table. */
	for (form = a64_forms;
	     form->mnemonic != NULL;
	     form++) {
		different = strcmp(form->mnemonic, name);
		if (different != 0)
			continue;

		/* The operand count must be the form's, or one less when the form ends with an optional shift or extension. */
		if (inst->operand_count != form->operand_count) {
			if (form->operand_count == 0)
				continue;
			if (form->operands[form->operand_count - 1] != A64F_SHIFT && form->operands[form->operand_count - 1] != A64F_EXTEND_OPT)
				continue;
			if (inst->operand_count + 1 != form->operand_count)
				continue;
		}

		/* Every written operand must be of the kind the form takes at its position. */
		matches = 1;
		for (index = 0;
		     index < inst->operand_count;
		     index++) {
			matches = a64_operand_matches(&inst->op[index], form->operands[index], form->scale_log2);
			if (!matches)
				break;
		}
		if (matches)
			return form;
	}

	/* No form takes these operands. */
	return NULL;
}

/*
 * Builds the form of an atomic instruction of Armv8.1 from its mnemonic and
 * operands: 1 with the form, 0 when the mnemonic names none, or -1 with
 * message set when the operands are not the ones the instruction takes.
 *
 * The width comes from the suffix (b or h, which take 32-bit registers), or
 * else from the first register.  The registers of casp are two pairs, each
 * an even register and the next one.
 */
static int
a64_find_atomic_form(
	const struct a64_asm_inst *inst,
	struct a64_form *form,
	const char **message)
{
	const struct a64_atomic_op *op;
	unsigned registers;
	unsigned reg_operand;
	unsigned acquire_bit;
	unsigned release_bit;
	unsigned first;
	unsigned second;
	unsigned index;
	char width;
	int acquire;
	int release;
	int matches;

	/* A mnemonic of none of the families is not this function's. */
	op = a64_split_atomic(inst->mnemonic, &acquire, &release, &width);
	if (op == NULL)
		return 0;

	/* The registers the instruction takes before its memory operand. */
	registers = 2;
	if (op->kind == A64AK_CASP)
		registers = 4;
	else if (op->kind == A64AK_STORE)
		registers = 1;
	if (inst->operand_count != registers + 1) {
		*message = "operand combination not supported";
		return -1;
	}

	/* Starts the form from the family's word. */
	memset(form, 0, sizeof(*form));
	form->mnemonic = op->name;
	form->base = op->base;
	reg_operand = A64F_W;
	if (width == '\0' && inst->op[0].size == 8)
		reg_operand = A64F_X;

	/* The size in bits 31:30; casp has only bit 30, for 64-bit pairs. */
	if (op->kind == A64AK_CASP) {
		if (reg_operand == A64F_X)
			form->base |= 1U << 30;
	} else if (width == 'h') {
		form->base |= 1U << 30;
	} else if (width == '\0') {
		if (reg_operand == A64F_X)
			form->base |= 3U << 30;
		else
			form->base |= 2U << 30;
	}

	/* The acquire and release bits, which compare and swap puts elsewhere. */
	acquire_bit = 23;
	release_bit = 22;
	if (op->kind == A64AK_CAS || op->kind == A64AK_CASP) {
		acquire_bit = 22;
		release_bit = 15;
	}
	if (acquire)
		form->base |= 1U << acquire_bit;
	if (release)
		form->base |= 1U << release_bit;

	/* The registers in Rs (bits 20:16) and Rt (bits 4:0), and the base register; casp's second registers have no field. */
	form->operand_count = (unsigned char)(registers + 1);
	for (index = 0;
	     index < registers;
	     index++)
		form->operands[index] = (unsigned char)reg_operand;
	form->operands[registers] = A64F_MEM_BASE;
	form->fields[0] = A64FK_RM;
	if (op->kind == A64AK_CASP)
		form->fields[2] = A64FK_RD;
	else if (op->kind != A64AK_STORE)
		form->fields[1] = A64FK_RD;
	form->fields[registers] = A64FK_RN;

	/* Every operand must be of the kind the form takes at its position. */
	for (index = 0;
	     index < inst->operand_count;
	     index++) {
		matches = a64_operand_matches(&inst->op[index], form->operands[index], form->scale_log2);
		if (!matches) {
			*message = "operand combination not supported";
			return -1;
		}
	}

	/* Each pair of casp is an even register and the next one (after x30 comes xzr). */
	if (op->kind == A64AK_CASP) {
		for (index = 0;
		     index < 4;
		     index += 2) {
			first = a64_hw_number(inst->op[index].reg);
			second = a64_hw_number(inst->op[index + 1].reg);
			if (first % 2 != 0 || second != first + 1) {
				*message = "the registers of casp must be an even register and the next one";
				return -1;
			}
		}
	}

	/* Succeeded: the form of this instruction. */
	return 1;
}

/*
 * Splits a mnemonic into a family of a64_atomic_ops and the parts after its
 * name: the family with acquire, release and the width ('b', 'h' or '\0')
 * set, or NULL when the mnemonic is none of the atomic instructions.
 */
static const struct a64_atomic_op *
a64_split_atomic(
	const char *mnemonic,
	int *acquire,
	int *release,
	char *width)
{
	const struct a64_atomic_op *op;
	const char *rest;
	size_t length;
	int different;

	/* Tries each name at the head of the mnemonic, and the parts after it. */
	for (op = a64_atomic_ops;
	     op->name != NULL;
	     op++) {
		length = strlen(op->name);
		different = strncmp(mnemonic, op->name, length);
		if (different != 0)
			continue;
		rest = mnemonic + length;

		/* "a" for acquire, then "l" for release, then "b" or "h". */
		*acquire = 0;
		if (*rest == 'a') {
			*acquire = 1;
			rest++;
		}
		*release = 0;
		if (*rest == 'l') {
			*release = 1;
			rest++;
		}
		*width = '\0';
		if (*rest == 'b' || *rest == 'h') {
			*width = *rest;
			rest++;
		}
		if (*rest != '\0')
			continue;

		/* The st<op> family has no acquire form, and casp takes no byte or halfword. */
		if (op->kind == A64AK_STORE && *acquire)
			continue;
		if (op->kind == A64AK_CASP && *width != '\0')
			continue;

		/* Found: the family of the mnemonic. */
		return op;
	}

	/* No family has this mnemonic. */
	return NULL;
}

/*
 * Tells whether a parsed operand fits a form's operand position.
 *
 * Only the kind and the size of the operand are judged; whether an
 * immediate or an offset fits its field is judged when the field is
 * written, so that the message can name the limit.
 */
static int
a64_operand_matches(
	const struct a64_asm_operand *operand,
	unsigned form_operand,
	unsigned scale_log2)
{
	ZC_UNUSED_PARAMETER(scale_log2);

	/* Chooses the rule of the position. */
	switch (form_operand) {
	case A64F_W:
		if (operand->kind != A64_OPD_REG || operand->is_fp || operand->size != 4)
			return 0;
		if (operand->reg == A64_SP)
			return 0;
		return 1;

	case A64F_X:
		if (operand->kind != A64_OPD_REG || operand->is_fp || operand->size != 8)
			return 0;
		if (operand->reg == A64_SP)
			return 0;
		return 1;

	case A64F_WSP:
		if (operand->kind != A64_OPD_REG || operand->is_fp || operand->size != 4)
			return 0;
		if (operand->reg == A64_XZR)
			return 0;
		return 1;

	case A64F_XSP:
		if (operand->kind != A64_OPD_REG || operand->is_fp || operand->size != 8)
			return 0;
		if (operand->reg == A64_XZR)
			return 0;
		return 1;

	case A64F_S:
		if (operand->kind != A64_OPD_REG || !operand->is_fp)
			return 0;
		if (operand->size != 4)
			return 0;
		return 1;

	case A64F_D:
		if (operand->kind != A64_OPD_REG || !operand->is_fp)
			return 0;
		if (operand->size != 8)
			return 0;
		return 1;

	case A64F_Q:
		if (operand->kind != A64_OPD_REG || !operand->is_fp)
			return 0;
		if (operand->size != 16)
			return 0;
		return 1;

	case A64F_B:
		if (operand->kind != A64_OPD_REG || !operand->is_fp)
			return 0;
		if (operand->size != 1)
			return 0;
		return 1;

	case A64F_H:
		if (operand->kind != A64_OPD_REG || !operand->is_fp)
			return 0;
		if (operand->size != 2)
			return 0;
		return 1;

	case A64F_IMM:
		/* A '#' immediate, or an operand written with a modifier and no '#'. */
		if (operand->kind == A64_OPD_IMM)
			return 1;
		if (operand->kind == A64_OPD_TARGET && operand->expr.modifier != 0)
			return 1;
		return 0;

	case A64F_FIMM:
		/* A floating-point constant, or an integer constant, whose value the field code judges. */
		if (operand->kind == A64_OPD_FIMM)
			return 1;
		if (operand->kind != A64_OPD_IMM || !a64_is_constant(&operand->expr))
			return 0;
		return 1;

	case A64F_FZERO:
		/* #0.0 alone: every bit of the constant is clear. */
		if (operand->kind != A64_OPD_FIMM || operand->expr.value != 0)
			return 0;
		return 1;

	case A64F_SHIFT:
		if (operand->kind != A64_OPD_SHIFT)
			return 0;
		return 1;

	case A64F_EXTEND:
		if (operand->kind != A64_OPD_EXTEND)
			return 0;
		return 1;

	case A64F_EXTEND_OPT:
		/* An extension, or lsl for the extension of the full width. */
		if (operand->kind != A64_OPD_EXTEND && operand->kind != A64_OPD_SHIFT)
			return 0;
		return 1;

	case A64F_MEM_UOFF:
	case A64F_MEM_SOFF9:
	case A64F_MEM_PAIR:
	case A64F_MEM_BASE:
		if (operand->kind != A64_OPD_MEM || operand->mem_mode != A64_MEM_OFFSET)
			return 0;
		return 1;

	case A64F_MEM_PRE:
		if (operand->kind != A64_OPD_MEM || operand->mem_mode != A64_MEM_PRE_INDEX)
			return 0;
		return 1;

	case A64F_MEM_POST:
		if (operand->kind != A64_OPD_MEM || operand->mem_mode != A64_MEM_POST_INDEX)
			return 0;
		return 1;

	case A64F_MEM_REG:
		if (operand->kind != A64_OPD_MEM || operand->mem_mode != A64_MEM_REGISTER)
			return 0;
		return 1;

	case A64F_LABEL26:
	case A64F_LABEL19:
	case A64F_LABEL14:
	case A64F_ADR:
	case A64F_ADRP:
		if (operand->kind != A64_OPD_TARGET)
			return 0;
		return 1;

	case A64F_COND:
		if (operand->kind != A64_OPD_COND)
			return 0;
		return 1;

	case A64F_SYSREG:
		if (operand->kind != A64_OPD_SYSREG)
			return 0;
		return 1;

	case A64F_BARRIER:
		if (operand->kind != A64_OPD_BARRIER)
			return 0;
		return 1;

	case A64F_SYSOP:
		if (operand->kind != A64_OPD_SYSOP)
			return 0;
		return 1;

	case A64F_PSTATE:
		if (operand->kind != A64_OPD_PSTATE && operand->kind != A64_OPD_SYSREG)
			return 0;
		if (operand->pstate == 0)
			return 0;
		return 1;

	default:
		/* A position the table never uses matches nothing. */
		return 0;
	}
}

/*
 * Writes an operand's value into a field of the word.
 *
 * A branch or address target is not written here: a64_put_target does it
 * (or leaves it to a fixup).  An immediate or memory offset that carries a
 * modifier leaves its offset field clear, for the fixup to describe.
 */
static int
a64_put_field(
	uint32_t *word,
	unsigned field_kind,
	const struct a64_asm_operand *operand,
	unsigned scale_log2,
	unsigned size,
	const char **message)
{
	int64_t value;
	unsigned width;
	unsigned n;
	unsigned immr;
	unsigned imms;
	unsigned amount;
	unsigned option;
	unsigned imm8;
	int64_t limit;
	int status;

	/* Chooses the field. */
	switch (field_kind) {
	case A64FK_NONE:
		/* A position that has no field of its own (an optional shift folded into the immediate before it). */
		return 0;

	case A64FK_RD:
		*word |= a64_hw_number(operand->reg);
		return 0;

	case A64FK_RN:
		/* The base register of a memory operand is Rn as well, and an access that takes no offset refuses one. */
		if (operand->kind == A64_OPD_MEM) {
			if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr) || operand->expr.value != 0) {
				*message = "this access takes only a base register";
				return -1;
			}
		}
		*word |= a64_hw_number(operand->reg) << 5;
		return 0;

	case A64FK_RT2:
		*word |= a64_hw_number(operand->reg) << 10;
		return 0;

	case A64FK_RS:
		*word |= a64_hw_number(operand->reg) << 16;
		return 0;

	case A64FK_RA:
		*word |= a64_hw_number(operand->reg) << 10;
		return 0;

	case A64FK_RN_RM:
		/* The one register an alias writes once stands in both source fields. */
		*word |= (a64_hw_number(operand->reg) << 5) | (a64_hw_number(operand->reg) << 16);
		return 0;

	case A64FK_RM:
		/* A register, or the index of a register-offset memory operand together with its base, option and S. */
		if (operand->kind != A64_OPD_MEM) {
			*word |= a64_hw_number(operand->reg) << 16;
			return 0;
		}
		return a64_put_memory_offset(word, field_kind, operand, scale_log2, message);

	case A64FK_IMM12:
		/* The 12-bit field of an add, sub, cmp or cmn immediate, or of an unsigned scaled load or store offset. */
		if (operand->kind != A64_OPD_MEM)
			return a64_put_immediate12(word, operand, message);
		return a64_put_memory_offset(word, field_kind, operand, scale_log2, message);

	case A64FK_IMM9:
	case A64FK_IMM7:
		return a64_put_memory_offset(word, field_kind, operand, scale_log2, message);

	case A64FK_IMM16_HW:
		/* An :abs_g*: part of an address names its chunk itself. */
		if (operand->expr.modifier >= A64_MOD_ABS_G0 && operand->expr.modifier <= A64_MOD_ABS_G3)
			return a64_put_address_group(word, operand, size, message);

		/* A 16-bit chunk and the position of the chunk (hw) from an explicit "lsl #16n", 0 when none was written. */
		if (operand->expr.modifier != 0) {
			*message = "a modifier does not apply to a wide immediate";
			return -1;
		}

		/* A difference of labels is the lowest chunk, written by the fixup, so it cannot be shifted. */
		if (a64_is_difference(&operand->expr)) {
			if (operand->value != 0 && operand->shift_amount != 0) {
				*message = "a difference of labels cannot be shifted";
				return -1;
			}
			return 0;
		}
		if (!a64_is_constant(&operand->expr)) {
			*message = "the immediate must be a constant";
			return -1;
		}
		value = operand->expr.value;
		if (value < 0 || value > 65535) {
			*message = "the immediate does not fit in 16 bits";
			return -1;
		}
		amount = 0;
		if (operand->value != 0)
			amount = operand->shift_amount;
		if ((amount & 15) != 0 || amount > 16 * (size / 4 * 2 - 1)) {
			*message = "the shift of a wide immediate is out of range";
			return -1;
		}
		*word |= ((uint32_t)value << 5) | ((amount / 16) << 21);
		return 0;

	case A64FK_BITMASK:
		/* The N, immr and imms fields of a logical immediate for the register size. */
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the immediate must be a constant";
			return -1;
		}
		width = size * 8;
		value = operand->expr.value;
		if (width == 32 && (value < -2147483647 - 1 || value > 4294967295)) {
			*message = "the immediate does not fit in 32 bits";
			return -1;
		}
		status = a64_logical_immediate((uint64_t)value, width, &n, &immr, &imms);
		if (!status) {
			*message = "the immediate is not a valid bitmask";
			return -1;
		}
		*word |= (n << 22) | (immr << 16) | (imms << 10);
		return 0;

	case A64FK_SHIFT:
		/* The type and the amount of the shift of a shifted-register operand. */
		if (operand->kind != A64_OPD_SHIFT)
			return -1;
		if (operand->shift_amount >= size * 8) {
			*message = "the shift amount is out of range";
			return -1;
		}

		/* ROR is a shift of the logical instructions only; the encodings of add and subtract (bits 28:24 01011) do not have it. */
		if (operand->shift_type == 3 && (*word & 0x1F000000U) == 0x0B000000U) {
			*message = "ror does not apply to an add or a subtract";
			return -1;
		}
		*word |= (operand->shift_type << 22) | (operand->shift_amount << 10);
		return 0;

	case A64FK_EXTEND:
	case A64FK_EXTEND_W:
		/* The option and the amount of an extended register, in place of the default option of the form. */
		if (operand->kind == A64_OPD_SHIFT) {
			if (field_kind == A64FK_EXTEND_W || operand->shift_type != 0) {
				*message = "only an extension or lsl may follow this index";
				return -1;
			}
			option = size == 8 ? 3U : 2U;
		} else {
			option = operand->value;
			if (field_kind == A64FK_EXTEND_W && (option & 3U) == 3U) {
				*message = "a 32-bit index takes uxtb, uxth, uxtw, sxtb, sxth or sxtw";
				return -1;
			}
			if (field_kind == A64FK_EXTEND && size == 8 && (option & 3U) != 3U) {
				*message = "a 64-bit index takes uxtx, sxtx or lsl";
				return -1;
			}
		}
		if (operand->shift_amount > 4) {
			*message = "the amount of an extension is from 0 to 4";
			return -1;
		}
		*word = (*word & ~(uint32_t)0xFC00U) | (option << 13) | (operand->shift_amount << 10);
		return 0;

	case A64FK_UBFM_LSL:
	case A64FK_UBFM_LSR:
		/* The immr and imms of the bitfield move a shift by an immediate stands for. */
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the shift amount must be a constant";
			return -1;
		}
		width = size * 8;
		value = operand->expr.value;
		if (value < 0 || value >= (int64_t)width) {
			*message = "the shift amount is out of range";
			return -1;
		}
		if (field_kind == A64FK_UBFM_LSL) {
			immr = (unsigned)((width - (unsigned)value) % width);
			imms = width - 1 - (unsigned)value;
		} else {
			immr = (unsigned)value;
			imms = width - 1;
		}
		*word |= (immr << 16) | (imms << 10);
		return 0;

	case A64FK_COND:
		/* The condition of cset is inverted, because it stands for csinc with the opposite condition. */
		if (operand->value >= 14) {
			*message = "the condition al or nv cannot be used here";
			return -1;
		}
		*word |= (operand->value ^ 1U) << 12;
		return 0;

	case A64FK_COND_RAW:
		/* The condition as written; al is allowed. */
		*word |= operand->value << 12;
		return 0;

	case A64FK_NZCV:
	case A64FK_IMM5:
	case A64FK_PRFOP:
		/* A small unsigned constant: the flags (4 bits), the immediate of a conditional compare or the operation of a prefetch (5 bits). */
		if (field_kind == A64FK_PRFOP && operand->kind == A64_OPD_SYSOP) {
			*word |= operand->value & 31U;
			return 0;
		}
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the immediate must be a constant";
			return -1;
		}
		value = operand->expr.value;
		if (field_kind == A64FK_NZCV && (value < 0 || value > 15)) {
			*message = "the flags are a number from 0 to 15";
			return -1;
		}
		if (value < 0 || value > 31) {
			*message = "the immediate is a number from 0 to 31";
			return -1;
		}
		if (field_kind == A64FK_IMM5)
			*word |= (uint32_t)value << 16;
		else
			*word |= (uint32_t)value;
		return 0;

	case A64FK_IMMR:
	case A64FK_IMMS:
	case A64FK_BFX_LSB:
	case A64FK_BFI_LSB:
		/* A bit position below the register width: immr or imms as written, or the lsb of an alias. */
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the bit position must be a constant";
			return -1;
		}
		width = size * 8;
		value = operand->expr.value;
		if (value < 0 || value >= (int64_t)width) {
			*message = "the bit position is not below the register width";
			return -1;
		}
		if (field_kind == A64FK_IMMS)
			*word |= (uint32_t)value << 10;
		else if (field_kind == A64FK_BFI_LSB)
			*word |= ((width - (unsigned)value) % width) << 16;
		else
			*word |= (uint32_t)value << 16;
		return 0;

	case A64FK_BFX_WIDTH:
	case A64FK_BFI_WIDTH:
		/* The width of the field, from 1 to what is left of the register above the lsb, which immr already holds. */
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the width must be a constant";
			return -1;
		}
		width = size * 8;
		immr = (*word >> 16) & 63U;
		if (field_kind == A64FK_BFX_WIDTH) {
			/* ubfx and its kin wrote the lsb itself. */
			amount = immr;
		} else {
			/* ubfiz and its kin wrote the lsb negated modulo the width. */
			amount = (width - immr) % width;
		}
		value = operand->expr.value;
		if (value < 1 || value > (int64_t)(width - amount)) {
			*message = "the field does not fit in the register";
			return -1;
		}
		if (field_kind == A64FK_BFX_WIDTH)
			imms = amount + (unsigned)value - 1;
		else
			imms = (unsigned)value - 1;
		*word |= imms << 10;
		return 0;

	case A64FK_SYSREG:
		*word |= (operand->value & 0xFFFFU) << 5;
		return 0;

	case A64FK_CRM:
		*word |= (operand->value & 15U) << 8;
		return 0;

	case A64FK_HINT:
		/* The hint number, 0 to 127. */
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the immediate must be a constant";
			return -1;
		}
		value = operand->expr.value;
		if (value < 0 || value > 127) {
			*message = "the hint number does not fit in 7 bits";
			return -1;
		}
		*word |= (uint32_t)value << 5;
		return 0;

	case A64FK_SYSOP:
		*word |= (operand->value & 0x3FFFU) << 5;
		return 0;

	case A64FK_PSTATE:
		*word |= ((operand->pstate - 1U) & 0x3FFFU) << 5;
		return 0;

	case A64FK_CRM_IMM:
		/* The immediate of msr #imm or of a barrier, 0 to 15. */
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the immediate must be a constant";
			return -1;
		}
		value = operand->expr.value;
		if (value < 0 || value > 15) {
			*message = "the immediate does not fit in 4 bits";
			return -1;
		}
		*word |= (uint32_t)value << 8;
		return 0;

	case A64FK_IMM16_SVC:
	case A64FK_IMM16_LOW:
		/* The 16-bit immediate of svc, brk, hlt and dcps in bits 20:5, or of udf in bits 15:0. */
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the immediate must be a constant";
			return -1;
		}
		value = operand->expr.value;
		if (value < 0 || value > 65535) {
			*message = "the immediate does not fit in 16 bits";
			return -1;
		}
		if (field_kind == A64FK_IMM16_SVC)
			*word |= (uint32_t)value << 5;
		else
			*word |= (uint32_t)value;
		return 0;

	case A64FK_SY:
		/* isb takes no option but sy (15), which its word already holds. */
		if (operand->value != 15) {
			*message = "isb takes only sy";
			return -1;
		}
		return 0;

	case A64FK_BITPOS:
		/* The number of the bit tbz and tbnz test: its bit 5 goes to b5 (bit 31), the others to b40 (bits 23:19). */
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the bit number must be a constant";
			return -1;
		}
		value = operand->expr.value;
		if (value < 0 || value >= (int64_t)(size * 8)) {
			*message = "the bit number is not below the register width";
			return -1;
		}
		*word |= ((uint32_t)(value >> 5) << 31) | (((uint32_t)value & 31U) << 19);
		return 0;

	case A64FK_FIMM8:
		/* The 8 bits of a floating-point immediate of FMOV. */
		status = a64_float_immediate(operand, &imm8);
		if (status == 0) {
			*message = "the constant is not a floating-point immediate";
			return -1;
		}
		*word |= imm8 << 13;
		return 0;

	case A64FK_FBITS:
		/* The number of fraction bits of a fixed-point conversion, at most the width of the general register (sf, bit 31). */
		if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
			*message = "the number of fraction bits must be a constant";
			return -1;
		}
		value = operand->expr.value;
		limit = 32;
		if ((*word & 0x80000000U) != 0)
			limit = 64;
		if (value < 1 || value > limit) {
			*message = "the number of fraction bits is out of range";
			return -1;
		}
		*word |= (uint32_t)(64 - value) << 10;
		return 0;

	case A64FK_LABEL26:
	case A64FK_LABEL19:
	case A64FK_LABEL14:
	case A64FK_ADR:
		/* Targets are written by a64_put_target. */
		return 0;

	default:
		/* A field the table names but the encoder does not write is a broken table. */
		zc_internal_error(__FILE__, __LINE__, "unknown field kind in the table of forms");
		return -1;
	}
}

/*
 * The aliases of the immediates: add, sub, adds, subs, cmp and cmn of a
 * negative constant are the opposite instruction of the negated constant,
 * and bic, bics, orn and eon, which have no immediate form, are and, ands,
 * orr and eor of the complement.
 *
 * Values referenced: the assemblers of the GNU and LLVM projects accept
 * these aliases (add x0, x1, #-1 is sub x0, x1, #1; bic x0, x1, #1 is
 * and x0, x1, #0xfffffffffffffffe).
 */
static const struct a64_immediate_alias a64_immediate_aliases[] = {
	{ "add", "sub", 2, 0 },
	{ "sub", "add", 2, 0 },
	{ "adds", "subs", 2, 0 },
	{ "subs", "adds", 2, 0 },
	{ "cmp", "cmn", 1, 0 },
	{ "cmn", "cmp", 1, 0 },
	{ "bic", "and", 2, 1 },
	{ "bics", "ands", 2, 1 },
	{ "orn", "orr", 2, 1 },
	{ "eon", "eor", 2, 1 }
};

/*
 * The loads and stores that are written as their unscaled forms for a negative or an unaligned offset.
 *
 * Values referenced: the assemblers of the GNU and LLVM projects accept
 * these aliases (ldr x0, [x1, #-8] is ldur x0, [x1, #-8]).
 */
static const struct a64_unscaled_alias a64_unscaled_aliases[] = {
	{ "ldr", "ldur", 0 },
	{ "str", "stur", 0 },
	{ "ldrb", "ldurb", 1 },
	{ "strb", "sturb", 1 },
	{ "ldrsb", "ldursb", 1 },
	{ "ldrh", "ldurh", 2 },
	{ "strh", "sturh", 2 },
	{ "ldrsh", "ldursh", 2 },
	{ "ldrsw", "ldursw", 4 }
};

/*
 * Rewrites an instruction of a64_immediate_aliases with a constant immediate to the instruction it stands for: 0, or -1 with message set.
 *
 * A negative value is negated only down to -(2^24 - 1), the reach of the
 * 12-bit immediate and its lsl #12 (an explicit lsl #12 shifts the negated
 * value); any other value is left for the error of the immediate.
 */
static int
a64_resolve_immediate_alias(
	struct a64_asm_inst *inst,
	const char **message)
{
	const struct a64_immediate_alias *alias;
	struct a64_asm_operand *operand;
	int64_t value;
	unsigned index;
	int different;

	/* Finds the row of the mnemonic. */
	alias = NULL;
	for (index = 0;
	     index < sizeof(a64_immediate_aliases) / sizeof(a64_immediate_aliases[0]);
	     index++) {
		different = strcmp(inst->mnemonic, a64_immediate_aliases[index].mnemonic);
		if (different == 0) {
			alias = &a64_immediate_aliases[index];
			break;
		}
	}
	if (alias == NULL || inst->operand_count <= alias->position || inst->op[0].kind != A64_OPD_REG)
		return 0;
	operand = &inst->op[alias->position];
	if (operand->kind != A64_OPD_IMM)
		return 0;
	if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr)) {
		if (!alias->inverted)
			return 0;
		*message = "the immediate must be a constant";
		return -1;
	}
	value = operand->expr.value;

	/* A negative constant is the magnitude of the opposite instruction. */
	if (!alias->inverted) {
		if (value >= 0 || value <= -0x1000000)
			return 0;
		inst->mnemonic = alias->target;
		operand->expr.value = -value;
		return 0;
	}

	/* The complement of a 32-bit value (signed or unsigned) stays in 32 bits. */
	if (inst->op[0].size == 4) {
		if (value < -2147483647 - 1 || value > 4294967295) {
			*message = "the immediate does not fit in 32 bits";
			return -1;
		}
		value = (int64_t)(~(uint64_t)value & 0xFFFFFFFFUL);
	} else {
		value = ~value;
	}
	inst->mnemonic = alias->target;
	operand->expr.value = value;
	return 0;
}

/*
 * Rewrites a load or store of a64_unscaled_aliases whose constant offset is negative or not a multiple of the access size, and from -256 to 255, to its unscaled form.
 *
 * Any other offset is left to the scaled form, which takes it or refuses it.
 */
static void
a64_resolve_unscaled_alias(
	struct a64_asm_inst *inst)
{
	const struct a64_unscaled_alias *alias;
	const struct a64_asm_operand *operand;
	int64_t value;
	int64_t size;
	unsigned index;
	int different;

	/* Only a register and a base with a constant offset can need it. */
	if (inst->operand_count != 2 || inst->op[0].kind != A64_OPD_REG)
		return;
	operand = &inst->op[1];
	if (operand->kind != A64_OPD_MEM || operand->mem_mode != A64_MEM_OFFSET)
		return;
	if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr))
		return;

	/* Finds the row of the mnemonic. */
	alias = NULL;
	for (index = 0;
	     index < sizeof(a64_unscaled_aliases) / sizeof(a64_unscaled_aliases[0]);
	     index++) {
		different = strcmp(inst->mnemonic, a64_unscaled_aliases[index].mnemonic);
		if (different == 0) {
			alias = &a64_unscaled_aliases[index];
			break;
		}
	}
	if (alias == NULL)
		return;

	/* A positive multiple of the access size is the scaled form's, and nothing beyond 9 signed bits has an unscaled one. */
	size = alias->size;
	if (size == 0)
		size = inst->op[0].size;
	value = operand->expr.value;
	if (value >= 0 && value % size == 0)
		return;
	if (value < -256 || value > 255)
		return;
	inst->mnemonic = alias->target;
}

/*
 * Rewrites a mov of an immediate to the instruction that stands for it,
 * and the other aliases of an immediate (a64_resolve_immediate_alias), and
 * leaves any other instruction alone.
 *
 * Procedure referenced: [ARMARM] MOV (wide immediate), MOV (inverted wide
 * immediate) and MOV (bitmask immediate): the value is one 16-bit chunk
 * (movz), or the complement is one chunk (movn), or it is a bitmask
 * immediate (orr with the zero register), tried in that order.
 */
static int
a64_resolve_alias(
	struct a64_asm_inst *inst,
	const char **message)
{
	uint64_t value;
	uint64_t mask;
	uint64_t inverted;
	unsigned width;
	unsigned chunk;
	unsigned chunks;
	unsigned nonzero;
	unsigned position;
	unsigned n;
	unsigned immr;
	unsigned imms;
	int different;
	int status;

	/* The arithmetic instructions with a negative immediate, and the logical ones without an immediate form. */
	status = a64_resolve_immediate_alias(inst, message);
	if (status != 0)
		return -1;

	/* The loads and stores with an offset only their unscaled forms hold. */
	a64_resolve_unscaled_alias(inst);

	/* Only mov with a register and an immediate needs rewriting. */
	different = strcmp(inst->mnemonic, "mov");
	if (different != 0)
		return 0;
	if (inst->operand_count != 2 || inst->op[1].kind != A64_OPD_IMM)
		return 0;
	if (inst->op[0].kind != A64_OPD_REG || inst->op[0].is_fp) {
		*message = "operand combination not supported";
		return -1;
	}

	/* A difference of labels is a movz of the lowest chunk, which the fixup writes once the labels have their places. */
	if (a64_is_difference(&inst->op[1].expr)) {
		inst->mnemonic = "movz";
		inst->op[1].value = 0;
		return 0;
	}

	/* The value must be a number. */
	if (inst->op[1].expr.modifier != 0 || !a64_is_constant(&inst->op[1].expr)) {
		*message = "the immediate must be a constant";
		return -1;
	}

	/* A 32-bit register takes 32 bits, as a signed or an unsigned number. */
	width = (unsigned)inst->op[0].size * 8;
	value = (uint64_t)inst->op[1].expr.value;
	mask = ~(uint64_t)0;
	if (width == 32) {
		if (inst->op[1].expr.value < -2147483647 - 1 || inst->op[1].expr.value > 4294967295) {
			*message = "the immediate does not fit in 32 bits";
			return -1;
		}
		mask = 0xFFFFFFFFUL;
	}
	value &= mask;
	chunks = width / 16;

	/* A value with at most one non-zero chunk is a movz of that chunk. */
	nonzero = 0;
	position = 0;
	for (chunk = 0;
	     chunk < chunks;
	     chunk++) {
		if (((value >> (16 * chunk)) & 0xFFFF) != 0) {
			nonzero++;
			position = chunk;
		}
	}
	if (nonzero <= 1) {
		inst->mnemonic = "movz";
		inst->op[1].expr.value = (int64_t)((value >> (16 * position)) & 0xFFFF);
		inst->op[1].value = 1;
		inst->op[1].shift_type = 0;
		inst->op[1].shift_amount = 16 * position;
		return 0;
	}

	/* A value whose complement has at most one non-zero chunk is a movn of that chunk. */
	inverted = ~value & mask;
	nonzero = 0;
	position = 0;
	for (chunk = 0;
	     chunk < chunks;
	     chunk++) {
		if (((inverted >> (16 * chunk)) & 0xFFFF) != 0) {
			nonzero++;
			position = chunk;
		}
	}
	if (nonzero <= 1) {
		inst->mnemonic = "movn";
		inst->op[1].expr.value = (int64_t)((inverted >> (16 * position)) & 0xFFFF);
		inst->op[1].value = 1;
		inst->op[1].shift_type = 0;
		inst->op[1].shift_amount = 16 * position;
		return 0;
	}

	/* A bitmask immediate is an orr with the zero register. */
	status = a64_logical_immediate(value, width, &n, &immr, &imms);
	if (status) {
		inst->mnemonic = "orr";
		inst->op[2] = inst->op[1];
		inst->op[2].value = 0;
		memset(&inst->op[1], 0, sizeof(inst->op[1]));
		inst->op[1].kind = A64_OPD_REG;
		inst->op[1].reg = A64_XZR;
		inst->op[1].size = inst->op[0].size;
		inst->operand_count = 3;
		return 0;
	}

	/* The value needs more than one instruction. */
	*message = "the immediate cannot be moved in one instruction";
	return -1;
}

/*
 * Returns the relocation of a form's symbol operand, 0 when the modifier does not apply to the instruction.
 *
 * Values referenced: [AAELF64] static relocations and the TLS relocations,
 * the table of the instruction each type applies to: B JUMP26, BL CALL26,
 * B.cond and CBZ CONDBR19, ADR ADR_PREL_LO21, ADRP ADR_PREL_PG_HI21,
 * ADRP :got: ADR_GOT_PAGE, ADD ADD_ABS_LO12_NC, LDR and STR LDST*_ABS_LO12_NC,
 * LDR :got_lo12: LD64_GOT_LO12_NC, MOVZ, MOVK and MOVN :abs_g*: MOVW_UABS_*,
 * and the TLS general-dynamic, descriptor, local-dynamic (the offsets),
 * initial-exec and local-exec types.
 */
static uint32_t
a64_reloc_for(
	const struct a64_form *form,
	const struct a64_asm_operand *operand)
{
	unsigned modifier;
	unsigned index;
	int is_memory;
	int is_adrp;
	int is_load;
	int different;

	/* Looks at which field of the form holds the symbol. */
	modifier = operand->expr.modifier;
	is_memory = operand->kind == A64_OPD_MEM;
	for (index = 0;
	     index < form->operand_count;
	     index++) {
		/* A branch has no modifier. */
		if (form->fields[index] == A64FK_LABEL26) {
			if (modifier != 0)
				return 0;
			different = strcmp(form->mnemonic, "bl");
			if (different == 0)
				return ZC_R_AARCH64_CALL26;
			return ZC_R_AARCH64_JUMP26;
		}

		/* A conditional branch and the compare-and-branch have no modifier either. */
		if (form->fields[index] == A64FK_LABEL19) {
			if (modifier != 0)
				return 0;

			/* The loads and the prefetch from a literal count their offset in the same way, but in a relocation of their own. */
			different = strcmp(form->mnemonic, "ldr");
			if (different != 0)
				different = strcmp(form->mnemonic, "ldrsw");
			if (different != 0)
				different = strcmp(form->mnemonic, "prfm");
			if (different == 0)
				return ZC_R_AARCH64_LD_PREL_LO19;
			return ZC_R_AARCH64_CONDBR19;
		}

		/* The test-and-branch has a shorter offset and no modifier either. */
		if (form->fields[index] == A64FK_LABEL14) {
			if (modifier != 0)
				return 0;
			return ZC_R_AARCH64_TSTBR14;
		}

		/* An :abs_g*: part names one of the MOVW_UABS types, in the order of the modifiers, for movz, movk and movn alike. */
		if (form->fields[index] == A64FK_IMM16_HW) {
			if (modifier >= A64_MOD_ABS_G0 && modifier <= A64_MOD_ABS_G3)
				return ZC_R_AARCH64_MOVW_UABS_G0 + (modifier - A64_MOD_ABS_G0);

			/* Without a modifier, the 16-bit immediate of a movz is the low chunk of a difference of labels. */
			if (modifier != 0)
				return 0;
			different = strcmp(form->mnemonic, "movz");
			if (different != 0)
				return 0;
			return ZC_R_AARCH64_MOVW_UABS_G0;
		}

		/* The address of adr is relative to the instruction, that of adrp to its page, possibly through the GOT or the TLS slots. */
		if (form->fields[index] == A64FK_ADR) {
			is_adrp = form->operands[index] == A64F_ADRP;
			if (!is_adrp) {
				if (modifier != 0)
					return 0;
				return ZC_R_AARCH64_ADR_PREL_LO21;
			}
			if (modifier == 0)
				return ZC_R_AARCH64_ADR_PREL_PG_HI21;
			if (modifier == A64_MOD_GOT)
				return ZC_R_AARCH64_ADR_GOT_PAGE;
			if (modifier == A64_MOD_GOTTPREL)
				return ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21;
			if (modifier == A64_MOD_TLSGD)
				return ZC_R_AARCH64_TLSGD_ADR_PAGE21;
			if (modifier == A64_MOD_TLSDESC)
				return ZC_R_AARCH64_TLSDESC_ADR_PAGE21;
			return 0;
		}
	}

	/* The 12-bit offset of an add or of a load or store. */
	if (!is_memory) {
		/* The immediate of an add that is a difference of labels is the offset itself, which the assembler checks. */
		if (modifier == 0) {
			if (a64_is_difference(&operand->expr))
				return ZC_R_AARCH64_ADD_ABS_LO12_NC;
			return 0;
		}

		/* Only an add takes a part of an address or of a thread offset; adds, sub, subs, cmp and cmn refuse the modifier. */
		different = strcmp(form->mnemonic, "add");
		if (different != 0)
			return 0;
		if (modifier == A64_MOD_LO12)
			return ZC_R_AARCH64_ADD_ABS_LO12_NC;
		if (modifier == A64_MOD_TPREL_HI12)
			return ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12;
		if (modifier == A64_MOD_TPREL_LO12_NC)
			return ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC;
		if (modifier == A64_MOD_TLSGD_LO12)
			return ZC_R_AARCH64_TLSGD_ADD_LO12_NC;
		if (modifier == A64_MOD_TLSDESC_LO12)
			return ZC_R_AARCH64_TLSDESC_ADD_LO12;
		if (modifier == A64_MOD_TPREL_LO12)
			return ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12;
		if (modifier == A64_MOD_DTPREL_LO12)
			return ZC_R_AARCH64_TLSLD_ADD_DTPREL_LO12;
		return 0;
	}

	/* A load or store offset by the low 12 bits of the symbol, scaled by the access size. */
	if (modifier == A64_MOD_LO12) {
		if (form->scale_log2 == 0)
			return ZC_R_AARCH64_LDST8_ABS_LO12_NC;
		if (form->scale_log2 == 1)
			return ZC_R_AARCH64_LDST16_ABS_LO12_NC;
		if (form->scale_log2 == 2)
			return ZC_R_AARCH64_LDST32_ABS_LO12_NC;
		if (form->scale_log2 == 3)
			return ZC_R_AARCH64_LDST64_ABS_LO12_NC;
		return ZC_R_AARCH64_LDST128_ABS_LO12_NC;
	}

	/*
	 * The GOT entry, the initial-exec slot and the descriptor are 8 bytes: ldr and str of an x register take the first two, not ldrsw and its
	 * kin.  An ldr of a d register takes the GOT entry as well.  A linker that relaxes a thread-local sequence rewrites its load into a move
	 * of an x register, so the initial-exec slot goes to no d register and the descriptor only to an ldr of an x register.
	 */
	if (modifier == A64_MOD_GOT_LO12 || modifier == A64_MOD_GOTTPREL_LO12 || modifier == A64_MOD_TLSDESC_LO12) {
		if (form->scale_log2 != 3)
			return 0;
		is_load = strcmp(form->mnemonic, "ldr") == 0;
		if (form->operands[0] != A64F_X) {
			if (modifier != A64_MOD_GOT_LO12 || form->operands[0] != A64F_D || !is_load)
				return 0;
			return ZC_R_AARCH64_LD64_GOT_LO12_NC;
		}
		if (modifier == A64_MOD_GOT_LO12)
			return ZC_R_AARCH64_LD64_GOT_LO12_NC;
		if (modifier == A64_MOD_GOTTPREL_LO12)
			return ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC;
		if (!is_load)
			return 0;
		return ZC_R_AARCH64_TLSDESC_LD64_LO12;
	}

	/* The checked thread offsets of a direct access step by two from the 8-bit types; there is none for 16 bytes here. */
	if (modifier == A64_MOD_TPREL_LO12 || modifier == A64_MOD_DTPREL_LO12) {
		if (form->scale_log2 > 3)
			return 0;
		if (modifier == A64_MOD_TPREL_LO12)
			return ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12 + 2 * form->scale_log2;
		return ZC_R_AARCH64_TLSLD_LDST8_DTPREL_LO12 + 2 * form->scale_log2;
	}

	/* The local-exec offset of a thread-local variable loaded or stored directly. */
	if (modifier == A64_MOD_TPREL_LO12_NC) {
		if (form->scale_log2 == 0)
			return ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC;
		if (form->scale_log2 == 1)
			return ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC;
		if (form->scale_log2 == 2)
			return ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC;
		if (form->scale_log2 == 3)
			return ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC;
		return 0;
	}

	/* The other modifiers do not apply to a load or store. */
	return 0;
}

/*
 * Returns the hardware number of a register.
 */
unsigned
a64_hw_number(
	cg_reg reg)
{
	/* The stack pointer and the zero register are both number 31. */
	if (reg == A64_SP || reg == A64_XZR)
		return 31;

	/* X0..X30 are 1..31 in the code generator's numbering. */
	if (a64_is_general(reg))
		return (unsigned)(reg - A64_X0);

	/* V0..V31 follow them. */
	if (a64_is_vector(reg))
		return (unsigned)(reg - A64_V0);

	/* No other value is a register. */
	zc_internal_error(__FILE__, __LINE__, "not an arm64 register");
	return 0;
}

/*
 * Parses a memory operand in its five forms, after its opening bracket.
 *
 * [base], [base, #imm], [base, #imm]!, [base, :modifier:sym], [base, xm],
 * [base, xm, lsl|sxtx #n] and [base, wm, uxtw|sxtw {#n}] are inside the brackets; [base], #imm and [base], xm
 * (post-index) have the offset after the closing bracket.  A memory operand is always the last
 * operand of an instruction, so a comma after the bracket can only start
 * the post-index offset.
 */
static int
a64_parse_memory(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct a64_asm_operand *operand)
{
	struct as_token token;
	const struct a64_register_name *entry;
	int has_offset;
	int accepted;
	int status;
	int reserved;

	/* The displacement is the constant 0 until one is written. */
	has_offset = 0;
	operand->kind = A64_OPD_MEM;
	operand->mem_mode = A64_MEM_OFFSET;
	operand->expr.is_constant = 1;

	/* Reads the base register: a 64-bit register or the stack pointer. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	entry = a64_register_token(lex, &token);
	if (entry == NULL || entry->is_fp || entry->size != 8 || entry->reg == A64_XZR) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a 64-bit base register in the memory operand");
		return -1;
	}
	operand->reg = entry->reg;

	/* A comma inside the brackets is followed by an offset or an index register. */
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = as_lex_peek(lex, &token);
		if (status != 0)
			return -1;

		/* An index register, with what may follow it. */
		entry = a64_register_token(lex, &token);
		if (entry != NULL) {
			if (entry->is_fp || (entry->size != 4 && entry->size != 8) || entry->reg == A64_SP) {
				zc_error(as_diag(ctx), as_location(ctx), "the index register must be a general register other than sp");
				return -1;
			}
			as_lex_next(lex, &token);
			operand->mem_mode = A64_MEM_REGISTER;
			operand->index = entry->reg;
			status = a64_parse_index_extension(ctx, lex, operand, entry->size);
			if (status != 0)
				return -1;
		} else {
			/* A shift or extension word alone, or ip0 or ip1 that .set has defined: LLVM and GNU as read it differently, so it is refused. */
			reserved = a64_is_modifier_token(&token) || a64_is_set_ip_name(ctx, lex, &token);
			if (reserved) {
				zc_error(as_diag(ctx), as_location(ctx), "'%.*s' is a reserved word here", (int)token.length, token.text);
				return -1;
			}

			/* An immediate offset, which may be a symbol with a modifier; the '#' is optional in front of the modifier. */
			(void)as_lex_accept(lex, '#');
			status = a64_parse_immediate(ctx, lex, &operand->expr);
			if (status != 0)
				return -1;
			has_offset = 1;
			operand->offset_written = 1;
		}
	}

	/* The closing bracket. */
	accepted = as_lex_accept(lex, ']');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ']' in the memory operand");
		return -1;
	}

	/* A '!' after the bracket makes the offset a pre-index with write-back, which needs an offset written. */
	accepted = as_lex_accept(lex, '!');
	if (accepted) {
		if (operand->mem_mode != A64_MEM_OFFSET || !has_offset) {
			zc_error(as_diag(ctx), as_location(ctx), "write-back needs an immediate offset");
			return -1;
		}
		operand->mem_mode = A64_MEM_PRE_INDEX;
		return 0;
	}

	/* An offset after the bracket is a post-index. */
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		if (operand->mem_mode != A64_MEM_OFFSET || has_offset) {
			zc_error(as_diag(ctx), as_location(ctx), "a post-index offset follows a bare base register");
			return -1;
		}

		/* A 64-bit register is the post-index of the loads and stores of structures. */
		accepted = as_lex_accept(lex, '#');
		if (!accepted) {
			status = as_lex_peek(lex, &token);
			if (status != 0)
				return -1;
			entry = a64_register_token(lex, &token);
			if (entry != NULL && !entry->is_fp && entry->size == 8 && entry->reg != A64_SP) {
				as_lex_next(lex, &token);
				operand->mem_mode = A64_MEM_POST_REGISTER;
				operand->index = entry->reg;
				return 0;
			}
			reserved = a64_is_set_ip_name(ctx, lex, &token);
			if (reserved) {
				zc_error(as_diag(ctx), as_location(ctx), "'%.*s' is a reserved word here", (int)token.length, token.text);
				return -1;
			}
		}
		status = as_parse_expr(ctx, lex, &operand->expr);
		if (status != 0)
			return -1;
		operand->mem_mode = A64_MEM_POST_INDEX;
	}

	/* Succeeded: the memory operand is parsed. */
	return 0;
}

/*
 * Parses what follows the index of a register offset: nothing, "lsl #n", or an extension with an optional amount.
 *
 * index_size is 4 for a W index, which must say how it is extended (uxtw or
 * sxtw), and 8 for an X index, which takes lsl or sxtx.
 */
static int
a64_parse_index_extension(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct a64_asm_operand *operand,
	unsigned index_size)
{
	struct as_token token;
	char name[8];
	unsigned option;
	unsigned amount;
	unsigned index;
	int different;
	int accepted;
	int status;

	/* A 64-bit index may stand alone; a 32-bit one may not. */
	accepted = as_lex_accept(lex, ',');
	if (!accepted) {
		if (index_size == 4) {
			zc_error(as_diag(ctx), as_location(ctx), "a 32-bit index register needs uxtw or sxtw");
			return -1;
		}
		return 0;
	}

	/* Reads the name. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	name[0] = '\0';
	if (token.kind == AS_TOK_NAME && token.length < sizeof(name)) {
		memcpy(name, token.text, token.length);
		name[token.length] = '\0';
	}

	/* Only a keyword stands here, so an upper case one is folded without a look at what follows. */
	(void)a64_fold_upper(name);

	/* "lsl #n" scales a 64-bit index, and names no extension. */
	different = strcmp(name, "lsl");
	if (different == 0 && index_size == 8) {
		status = a64_parse_shift_amount(ctx, lex, &amount);
		if (status != 0)
			return -1;
		operand->shift_amount = amount;
		operand->value = 1;
		return 0;
	}

	/* The option of the extension; a name that is none leaves 0 (uxtb), which no index takes. */
	option = 0;
	for (index = 0;
	     a64_extend_names[index] != NULL;
	     index++) {
		different = strcmp(name, a64_extend_names[index]);
		if (different == 0) {
			option = index;
			break;
		}
	}

	/* A 32-bit index takes uxtw (2) or sxtw (6). */
	if (index_size == 4 && option != 2 && option != 6) {
		zc_error(as_diag(ctx), as_location(ctx), "a 32-bit index register needs uxtw or sxtw");
		return -1;
	}

	/* A 64-bit index takes sxtx (7) besides lsl. */
	if (index_size == 8 && option != 7) {
		zc_error(as_diag(ctx), as_location(ctx), "only lsl or sxtx may follow a 64-bit index register");
		return -1;
	}
	operand->extend = option;

	/* The amount after an extension may be left out. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_PUNCT && token.punct == ']')
		return 0;
	status = a64_parse_shift_amount(ctx, lex, &amount);
	if (status != 0)
		return -1;
	operand->shift_amount = amount;
	operand->value = 1;

	/* Succeeded: the extension and its amount are read. */
	return 0;
}

/*
 * Reads a floating-point constant after the '#' of an immediate: 1 when operand holds it, 0 when the text is none (an expression is left for its parser), or -1 after a diagnostic.
 *
 * The constant is an optional sign, digits and a point or an exponent
 * ("1.0", "-31.0", "0.125", "1.0e+01").  The lexer does not read such a
 * number, so it is cut from the text here.
 */
static int
a64_parse_float(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct a64_asm_operand *operand)
{
	struct zc_fp value;
	unsigned char bytes[16];
	uint64_t bits;
	size_t start;
	size_t end;
	size_t exponent_end;
	unsigned status;
	unsigned index;
	int negative;
	int is_float;
	int follows;

	/* The sign. */
	start = lex->position;
	while (start < lex->length && (lex->text[start] == ' ' || lex->text[start] == '\t'))
		start++;
	negative = 0;
	if (start < lex->length && (lex->text[start] == '-' || lex->text[start] == '+')) {
		negative = lex->text[start] == '-';
		start++;
	}

	/* The integer digits, of which there is at least one. */
	end = start;
	while (end < lex->length && isdigit((unsigned char)lex->text[end]))
		end++;
	if (end == start)
		return 0;

	/* A point and its digits. */
	is_float = 0;
	if (end < lex->length && lex->text[end] == '.') {
		is_float = 1;
		end++;
		while (end < lex->length && isdigit((unsigned char)lex->text[end]))
			end++;
	}

	/* An exponent, which counts only with its digits. */
	if (end < lex->length && (lex->text[end] == 'e' || lex->text[end] == 'E')) {
		exponent_end = end + 1;
		if (exponent_end < lex->length && (lex->text[exponent_end] == '-' || lex->text[exponent_end] == '+'))
			exponent_end++;
		if (exponent_end < lex->length && isdigit((unsigned char)lex->text[exponent_end])) {
			is_float = 1;
			end = exponent_end;
			while (end < lex->length && isdigit((unsigned char)lex->text[end]))
				end++;
		}
	}
	if (!is_float)
		return 0;

	/* Nothing of a name or a number may follow. */
	if (end < lex->length) {
		follows = (unsigned char)lex->text[end];
		if (isalnum(follows) || follows == '_' || follows == '.') {
			zc_error(as_diag(ctx), as_location(ctx), "invalid floating-point constant");
			return -1;
		}
	}

	/* Converts the digits to the nearest binary64, and gives them the sign. */
	status = zc_fp_parse_decimal(lex->text + start, end - start, ZC_FP_BINARY64, &value);
	if ((status & (ZC_FP_INVALID | ZC_FP_OVERFLOW)) != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "invalid floating-point constant");
		return -1;
	}
	value.negative = negative;
	zc_fp_encode(&value, ZC_FP_BINARY64, bytes);
	bits = 0;
	for (index = 0;
	     index < 8;
	     index++)
		bits |= (uint64_t)bytes[index] << (8 * index);

	/* The lexer goes on after the constant. */
	lex->position = end;
	lex->has_peeked = 0;
	operand->kind = A64_OPD_FIMM;
	operand->expr.value = (int64_t)bits;
	operand->expr.is_constant = 1;

	/* Succeeded: the constant is read. */
	return 1;
}

/*
 * Parses a :name: modifier before an expression.
 */
static int
a64_parse_modifier(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *expr)
{
	struct as_token token;
	char name[32];
	unsigned number;
	int accepted;
	int status;

	/* The opening colon, the name and the closing colon. */
	accepted = as_lex_accept(lex, ':');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ':'");
		return -1;
	}
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME || token.length >= sizeof(name)) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a modifier name after ':'");
		return -1;
	}
	memcpy(name, token.text, token.length);
	name[token.length] = '\0';
	accepted = as_lex_accept(lex, ':');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ':' after the modifier name");
		return -1;
	}

	/* Asks for the number of the modifier. */
	number = a64_as_modifier(name);
	if (number == 0) {
		zc_error(as_diag(ctx), as_location(ctx), "unknown modifier ':%s:'", name);
		return -1;
	}

	/* The expression the modifier applies to. */
	status = as_parse_expr(ctx, lex, expr);
	if (status != 0)
		return -1;
	if (expr->modifier != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "an operand cannot carry two modifiers");
		return -1;
	}
	expr->modifier = number;

	/* Succeeded: the expression carries its modifier. */
	return 0;
}

/*
 * Parses what follows a '#': an expression, or a modifier and its expression.
 */
static int
a64_parse_immediate(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *expr)
{
	struct as_token token;
	int status;

	/* A colon starts a modifier. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_PUNCT && token.punct == ':') {
		status = a64_parse_modifier(ctx, lex, expr);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Anything else is a plain expression. */
	status = as_parse_expr(ctx, lex, expr);
	if (status != 0)
		return -1;

	/* Succeeded: the immediate is parsed. */
	return 0;
}

/*
 * Parses the amount after a shift name: an optional '#' and a constant.
 */
int
a64_parse_shift_amount(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	unsigned *amount)
{
	struct as_expr expr;
	int status;

	/* The amount is a constant between 0 and 63, and the '#' in front of it may be left out. */
	(void)as_lex_accept(lex, '#');
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;
	if (!a64_is_constant(&expr) || expr.modifier != 0 || expr.value < 0 || expr.value > 63) {
		zc_error(as_diag(ctx), as_location(ctx), "the shift amount must be a constant from 0 to 63");
		return -1;
	}
	*amount = (unsigned)expr.value;

	/* Succeeded: the amount is read. */
	return 0;
}

/*
 * Tells whether a register id is one of X0..X30.
 */
static int
a64_is_general(
	cg_reg reg)
{
	/* The general registers are the ids from X0 to X30. */
	if (reg < A64_X0)
		return 0;
	if (reg > A64_X30)
		return 0;

	/* The id is a general register. */
	return 1;
}

/*
 * Tells whether a register id is one of V0..V31.
 */
static int
a64_is_vector(
	cg_reg reg)
{
	/* The vector registers are the ids from V0 to V31. */
	if (reg < A64_V0)
		return 0;
	if (reg > A64_V31)
		return 0;

	/* The id is a vector register. */
	return 1;
}

/*
 * Tells whether an expression is a number, with no symbol and no modifier standing in for part of it.
 */
int
a64_is_constant(
	const struct as_expr *expr)
{
	/* A symbol, or the difference of two, is not a number yet. */
	if (!expr->is_constant)
		return 0;
	if (expr->symbol != 0)
		return 0;
	if (expr->minus_symbol != 0)
		return 0;

	/* The expression is a number. */
	return 1;
}

/*
 * Tells whether the number that stands at text is written with a prefix (0x, 0b or a leading zero), behind blanks, signs
 * and parentheses.
 */
static int
a64_is_prefixed_number(
	const char *text,
	const char *end)
{
	/* Skips what may stand before the digits. */
	while (text < end && (*text == ' ' || *text == '\t' || *text == '-' || *text == '+' || *text == '('))
		text++;

	/* A zero followed by a digit or a letter is a prefix; a zero alone is the number 0. */
	if (end - text < 2 || text[0] != '0')
		return 0;
	if (!isalnum((unsigned char)text[1]))
		return 0;

	/* The number has a prefix. */
	return 1;
}

/*
 * Tells whether an expression is the difference of two labels, A - B, with no modifier.
 *
 * The labels may still move (the places of later instructions are not known yet), so the number is left to the fixup the assembler resolves at the end.
 */
static int
a64_is_difference(
	const struct as_expr *expr)
{
	/* A difference has both symbols, and is not a number yet. */
	if (expr->is_constant)
		return 0;
	if (expr->symbol == 0 || expr->minus_symbol == 0)
		return 0;

	/* A modifier makes it a relocation of its own. */
	if (expr->modifier != 0)
		return 0;

	/* The expression is a difference of labels. */
	return 1;
}

/*
 * Returns the size in bytes of the register a form's first operand names: the width of the operation.
 */
static unsigned
a64_form_size(
	const struct a64_form *form)
{
	/* The first operand is a register for every form but the ones with no register (the width is then unused). */
	switch (form->operands[0]) {
	case A64F_B:
		return 1;

	case A64F_H:
		return 2;

	case A64F_W:
	case A64F_WSP:
	case A64F_S:
		return 4;

	case A64F_X:
	case A64F_XSP:
	case A64F_D:
		return 8;

	case A64F_Q:
		return 16;

	default:
		/* The operation has no register width. */
		return 8;
	}
}

/*
 * Tells whether any form of the table has this mnemonic.
 */
static int
a64_mnemonic_known(
	const char *mnemonic)
{
	const struct a64_form *form;
	const char *name;
	unsigned condition;
	int different;
	int status;

	/* A conditional branch is known when its suffix is a condition. */
	name = mnemonic;
	if (mnemonic[0] == 'b' && mnemonic[1] == '.') {
		status = a64_condition_lookup(mnemonic + 2, strlen(mnemonic + 2), &condition);
		if (status != 0)
			return 0;
		name = "b.cond";
	}

	/* Looks for a form of the name. */
	for (form = a64_forms;
	     form->mnemonic != NULL;
	     form++) {
		different = strcmp(form->mnemonic, name);
		if (different == 0)
			return 1;
	}

	/* The mnemonic is not in the table; mov is known as the alias that becomes another instruction. */
	different = strcmp(mnemonic, "mov");
	if (different == 0)
		return 1;
	return 0;
}

/*
 * Looks a condition name up: 0 with its code, or -1 when the text is not a condition.
 */
static int
a64_condition_lookup(
	const char *text,
	size_t length,
	unsigned *code)
{
	const struct a64_condition_name *entry;
	int different;

	/* Compares the text with each name in turn. */
	for (entry = a64_condition_aliases;
	     entry->name != NULL;
	     entry++) {
		if (strlen(entry->name) != length)
			continue;
		different = memcmp(entry->name, text, length);
		if (different == 0) {
			*code = entry->code;
			return 0;
		}
	}

	/* The text is not a condition name. */
	return -1;
}

/*
 * Looks a register name up, or returns NULL when the text is not one.
 */
static const struct a64_register_name *
a64_register_lookup(
	const char *text,
	size_t length)
{
	const struct a64_register_name *entry;
	int different;

	/* Compares the text with each name in turn. */
	for (entry = a64_register_names;
	     entry->name != NULL;
	     entry++) {
		if (strlen(entry->name) != length)
			continue;
		different = memcmp(entry->name, text, length);
		if (different == 0)
			return entry;
	}

	/* The text names no register. */
	return NULL;
}

/*
 * Folds a name written all in upper case to lower case, as LLVM and GNU
 * take the words of an operand in lower or upper case but not mixed: 1 when
 * it was folded, or 0 with the name unchanged.
 */
static int
a64_fold_upper(
	char *name)
{
	size_t index;
	int upper;

	/* A lower case letter anywhere leaves the name as written. */
	upper = 0;
	for (index = 0; name[index] != '\0'; index++) {
		if (islower((unsigned char)name[index]))
			return 0;
		if (isupper((unsigned char)name[index]))
			upper = 1;
	}
	if (!upper)
		return 0;

	for (index = 0; name[index] != '\0'; index++)
		name[index] = (char)tolower((unsigned char)name[index]);

	/* Succeeded: the name is in lower case now. */
	return 1;
}

/*
 * Returns the first character after a name token in the statement that is not
 * a blank, or 0 at its end; nothing is consumed.
 */
static int
a64_follower(
	const struct as_lexer *lex,
	const struct as_token *token)
{
	size_t position;

	position = (size_t)(token->text - lex->text) + token->length;
	while (position < lex->length && (lex->text[position] == ' ' || lex->text[position] == '\t'))
		position++;
	if (position >= lex->length)
		return 0;

	/* Succeeded: the character that follows. */
	return (unsigned char)lex->text[position];
}

/*
 * Tells whether a character that follows a word ends its operand, so that
 * the word is not the start of an expression.
 */
static int
a64_ends_operand(
	int follower)
{
	return follower == 0 || follower == ',' || follower == ']';
}

/*
 * Tells whether .set, .equ or = has defined the symbol a token names; the
 * symbol table is not changed.
 */
static int
a64_names_set_symbol(
	struct as_ctx *ctx,
	const struct as_token *token)
{
	const struct as_symbol *symbol;
	void *found;

	found = zc_hash_get(&ctx->symbol_index, token->text, token->length);
	if (found == NULL)
		return 0;
	symbol = zc_vec_at(&ctx->symbols, (size_t)found - 1);

	/* Succeeded: whether the value came from an assignment. */
	return symbol->assigned;
}

/*
 * Tells whether a token that ends its operand is ip0 or ip1, in lower or all
 * upper case, defined by .set, .equ or =.
 */
static int
a64_is_set_ip_name(
	struct as_ctx *ctx,
	const struct as_lexer *lex,
	const struct as_token *token)
{
	int different;

	/* Compares with the two names. */
	if (token->kind != AS_TOK_NAME || token->length != 3)
		return 0;
	different = memcmp(token->text, "ip", 2) != 0 && memcmp(token->text, "IP", 2) != 0;
	if (different || (token->text[2] != '0' && token->text[2] != '1'))
		return 0;
	if (!a64_ends_operand(a64_follower(lex, token)))
		return 0;

	/* Succeeded: whether it is so defined. */
	return a64_names_set_symbol(ctx, token);
}

/*
 * Finds the register a name token stands for in a memory operand, written in
 * lower or all upper case, an upper case one ending its operand; NULL when
 * it names none.
 */
static const struct a64_register_name *
a64_register_token(
	const struct as_lexer *lex,
	const struct as_token *token)
{
	const struct a64_register_name *entry;
	char name[32];
	int upper;
	int follower;

	if (token->kind != AS_TOK_NAME || token->length >= sizeof(name))
		return NULL;
	memcpy(name, token->text, token->length);
	name[token->length] = '\0';
	upper = a64_fold_upper(name);
	entry = a64_register_lookup(name, token->length);

	/* An upper case name followed by an operator is a symbol of an expression. */
	follower = a64_follower(lex, token);
	if (entry != NULL && upper && !a64_ends_operand(follower))
		return NULL;

	/* Succeeded: the register, or none. */
	return entry;
}

/*
 * Tells whether an amount, a '#' or a digit, follows a shift name or msl.
 */
int
a64_amount_follows(
	const struct as_lexer *lex,
	const struct as_token *token)
{
	int follower;

	follower = a64_follower(lex, token);

	/* Succeeded: whether an amount begins there. */
	return follower == '#' || isdigit(follower);
}

/*
 * Tells what stands at one operand of a mnemonic, as a set of A64_PLACE_*
 * bits taken from its forms: a condition, a barrier option, a number alone,
 * the number of movz, movk and movn, or the literal a load reads.
 */
static unsigned
a64_operand_place(
	const char *mnemonic,
	unsigned index)
{
	const struct a64_form *form;
	unsigned place;
	unsigned field;

	/* The second operand of ldr, ldrsw and prfm may be the literal they read. */
	place = 0;
	if (index == 1 && (strcmp(mnemonic, "ldr") == 0 || strcmp(mnemonic, "ldrsw") == 0 || strcmp(mnemonic, "prfm") == 0))
		place |= A64_PLACE_LITERAL;

	/* What the forms of the mnemonic take there. */
	for (form = a64_forms;
	     form->mnemonic != NULL;
	     form++) {
		if (index >= form->operand_count || strcmp(form->mnemonic, mnemonic) != 0)
			continue;
		if (form->operands[index] == A64F_COND)
			place |= A64_PLACE_CONDITION;
		if (form->operands[index] == A64F_BARRIER)
			place |= A64_PLACE_BARRIER;
		if (form->operands[index] == A64F_EXTEND || form->operands[index] == A64F_EXTEND_OPT)
			place |= A64_PLACE_EXTEND;

		/* The numbers of svc, brk, hint, clrex, msr and tbz, where no keyword is read. */
		field = form->fields[index];
		if (field == A64FK_IMM16_SVC || field == A64FK_IMM16_LOW || field == A64FK_HINT || field == A64FK_CRM_IMM || field == A64FK_BITPOS)
			place |= A64_PLACE_NUMBER;
		if (field == A64FK_IMM16_HW)
			place |= A64_PLACE_MOVE_WIDE;
	}

	/* dmb, dsb and isb take a number as well as a name, and LLVM reads the keywords there. */
	if ((place & A64_PLACE_BARRIER) != 0)
		place &= ~(unsigned)A64_PLACE_NUMBER;

	/* Succeeded: the set of the operand. */
	return place;
}

/*
 * Tells whether a name in lower case is one of a list that NULL ends.
 */
static int
a64_name_listed(
	const char *name,
	const char *const *names)
{
	unsigned index;

	/* Compares with each name of the list. */
	for (index = 0; names[index] != NULL; index++) {
		if (strcmp(name, names[index]) == 0)
			return 1;
	}

	/* The name is not listed. */
	return 0;
}

/*
 * Tells whether a token is a shift, an extension or msl, in lower or all
 * upper case.
 */
static int
a64_is_modifier_token(
	const struct as_token *token)
{
	char name[32];
	int found;

	/* Only a name can be such a word. */
	if (token->kind != AS_TOK_NAME || token->length >= sizeof(name))
		return 0;
	memcpy(name, token->text, token->length);
	name[token->length] = '\0';
	(void)a64_fold_upper(name);

	found = a64_name_listed(name, a64_shift_names) || a64_name_listed(name, a64_extend_names) || strcmp(name, "msl") == 0;

	/* Succeeded: whether it is one. */
	return found;
}

/*
 * Tells whether a relocation type is relative to the place of the instruction.
 */
static int
a64_reloc_is_pc_relative(
	uint32_t type)
{
	/* The branches, the address forms and the page forms count from the instruction. */
	switch (type) {
	case ZC_R_AARCH64_JUMP26:
	case ZC_R_AARCH64_CALL26:
	case ZC_R_AARCH64_CONDBR19:
	case ZC_R_AARCH64_TSTBR14:
	case ZC_R_AARCH64_LD_PREL_LO19:
	case ZC_R_AARCH64_ADR_PREL_LO21:
	case ZC_R_AARCH64_ADR_PREL_PG_HI21:
	case ZC_R_AARCH64_ADR_GOT_PAGE:
	case ZC_R_AARCH64_TLSGD_ADR_PAGE21:
	case ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
	case ZC_R_AARCH64_TLSDESC_ADR_PAGE21:
		return 1;

	default:
		/* The low 12 bits and the thread offsets are absolute. */
		return 0;
	}
}

/*
 * Tells whether a field's operand needs a relocation: a modifier in front of its symbol.
 */
static int
a64_wants_fixup(
	unsigned field_kind,
	const struct a64_asm_operand *operand)
{
	/* Only the 12-bit offset and the wide immediate can be filled in later. */
	if (field_kind != A64FK_IMM12 && field_kind != A64FK_IMM16_HW)
		return 0;

	/* A difference of labels is a number the assembler works out at the end. */
	if (operand->kind == A64_OPD_IMM && a64_is_difference(&operand->expr))
		return 1;

	/* Of the modifiers a wide immediate takes only :abs_g*:, and a number under one is already written. */
	if (field_kind != A64FK_IMM12) {
		if (operand->expr.modifier < A64_MOD_ABS_G0 || operand->expr.modifier > A64_MOD_ABS_G3)
			return 0;
		return !a64_is_constant(&operand->expr);
	}

	/* A plain number needs none. */
	if (operand->expr.modifier == 0)
		return 0;

	/* The modifier names the relocation. */
	return 1;
}

/*
 * Records the operand's symbol as the instruction's fixup: 0, or -1 with message set.
 */
static int
a64_add_fixup_record(
	struct a64_encoded *out,
	const struct a64_form *form,
	const struct a64_asm_operand *operand,
	const char **message)
{
	uint32_t type;
	int difference;
	int constant;

	/* An instruction word has room for one field to be finished later. */
	if (out->fixup_count != 0) {
		*message = "only one relocation fits in an instruction";
		return -1;
	}

	/* The relocation the form and the modifier name. */
	type = a64_reloc_for(form, operand);

	/* A difference of labels is accepted only as the number of a field that holds one. */
	difference = a64_is_difference(&operand->expr);
	if (operand->expr.minus_symbol != 0 && !difference) {
		*message = "a difference of symbols cannot be used here";
		return -1;
	}
	if (difference && type != ZC_R_AARCH64_ADD_ABS_LO12_NC && type != ZC_R_AARCH64_MOVW_UABS_G0) {
		*message = "a difference of symbols cannot be used here";
		return -1;
	}
	if (type == 0) {
		*message = "the modifier does not apply to this instruction";
		return -1;
	}

	/* A thread variable or a GOT entry belongs to a symbol; the assemblers disagree on a number in its place. */
	constant = a64_is_constant(&operand->expr);
	if (constant && a64_needs_symbol(form, operand->expr.modifier)) {
		*message = "this modifier needs a symbol";
		return -1;
	}

	/* Records the fixup; a difference must be a constant by the end of the assembly. */
	out->fixup_count = 1;
	out->fixup.reloc_type = type;
	out->fixup.expr = operand->expr;
	out->fixup.pc_relative = a64_reloc_is_pc_relative(type);
	out->fixup.flags = 0;
	if (difference)
		out->fixup.flags = AS_FIXUP_FOLD_ONLY;

	/* Succeeded: the fixup is recorded. */
	return 0;
}

/*
 * Tells whether a modifier takes only a symbol: the descriptor and the checked thread offsets, and the GOT entry loaded into a d register.
 */
static int
a64_needs_symbol(
	const struct a64_form *form,
	unsigned modifier)
{
	/* The descriptor and the checked thread offsets. */
	if (modifier >= A64_MOD_TLSDESC && modifier <= A64_MOD_DTPREL_LO12)
		return 1;

	/* A load of a d register from a GOT entry. */
	return modifier == A64_MOD_GOT_LO12 && form->operands[0] == A64F_D;
}

/*
 * Writes a branch or address target that is a byte offset; tells the caller to record a fixup when it is a symbol.
 *
 * Returns 0 when the offset was written, 1 when the operand is a symbol (a fixup), or -1 with message set.
 */
static int
a64_put_target(
	uint32_t *word,
	const struct a64_form *form,
	const struct a64_asm_operand *operand,
	const char **message)
{
	uint32_t type;
	int status;

	/* A symbol, or any operand with a modifier, is finished by the linker or the assembler's fixup pass. */
	if (operand->expr.modifier != 0 || !a64_is_constant(&operand->expr))
		return 1;

	/* A number is the offset from the instruction, written as the relocation of the same type would. */
	type = a64_reloc_for(form, operand);
	if (type == 0) {
		*message = "the operand does not apply to this instruction";
		return -1;
	}
	status = a64_patch_field(type, word, operand->expr.value, message);
	if (status != 0)
		return -1;

	/* Succeeded: the offset is in the word. */
	return 0;
}

/*
 * Writes the hw field of an :abs_g*: part of a wide immediate, and the chunk itself when the operand is a number: 0, or -1 with message set.
 *
 * :abs_gN: names bits 16N+15:16N of an address and places the chunk at lsl 16N, so no shift is written beside it.  Without
 * _nc the address must have no bits above the chunk (G3 is the last chunk, so it has none to check).  A symbol leaves the
 * immediate clear for the fixup.
 *
 * Values referenced: [AAELF64] R_AARCH64_MOVW_UABS_G0 to G3: the chunk each takes and the check 0 <= X < 2^(16 N + 16);
 * [ARMARM] MOVZ, MOVN, MOVK: imm16 is bits 20:5 and hw bits 22:21.
 */
static int
a64_put_address_group(
	uint32_t *word,
	const struct a64_asm_operand *operand,
	unsigned size,
	const char **message)
{
	uint64_t value;
	unsigned index;
	unsigned group;
	int checked;
	int constant;

	/* The modifiers are numbered in pairs from G0, the plain one first; G3 has no _nc form. */
	index = operand->expr.modifier - A64_MOD_ABS_G0;
	group = index / 2;
	checked = (index & 1) == 0 && group < 3;

	/* The group names the position of the chunk. */
	if (operand->value != 0) {
		*message = "an :abs_g*: part takes no shift";
		return -1;
	}

	/* A w register has no chunk above bit 31. */
	if (size == 4 && group >= 2) {
		*message = "a w register has no such chunk";
		return -1;
	}

	/* A difference of labels has no relocation here, and the assemblers disagree on it. */
	if (operand->expr.minus_symbol != 0 || operand->expr.layout_constant) {
		*message = "a difference of labels cannot be used with :abs_g*:";
		return -1;
	}

	/* A symbol leaves the chunk to the fixup; a number writes it now. */
	constant = a64_is_constant(&operand->expr);
	value = 0;
	if (constant) {
		value = (uint64_t)operand->expr.value;
		if (checked && (operand->expr.value < 0 || (value >> (16 * (group + 1))) != 0)) {
			*message = "the address does not fit the group";
			return -1;
		}
		value = (value >> (16 * group)) & 0xFFFF;
	}
	*word |= ((uint32_t)value << 5) | ((uint32_t)group << 21);

	/* Succeeded: the position is in the word, and the chunk when it is known. */
	return 0;
}

/*
 * Writes the 12-bit immediate of an add, sub, cmp or cmn, with its shift flag.
 */
static int
a64_put_immediate12(
	uint32_t *word,
	const struct a64_asm_operand *operand,
	const char **message)
{
	int64_t value;
	unsigned imm12;
	unsigned shift12;
	unsigned amount;
	int explicit_shift;
	int status;

	/* An "lsl #n" after the immediate was folded into the operand. */
	explicit_shift = operand->value != 0;
	amount = operand->shift_amount;
	if (explicit_shift && amount != 0 && amount != 12) {
		*message = "an immediate may be shifted by 0 or 12";
		return -1;
	}

	/* A modifier leaves the field to the relocation; the shift flag still belongs to the instruction. */
	if (operand->expr.modifier != 0) {
		/* The high part of a thread offset is always the shifted immediate, written with "lsl #12" or without. */
		if (operand->expr.modifier == A64_MOD_TPREL_HI12) {
			*word |= (uint32_t)1 << 22;
			return 0;
		}

		/* Any other modifier names the low 12 bits, which are not shifted. */
		if (explicit_shift && amount == 12) {
			*message = "this modifier does not take the shift lsl #12";
			return -1;
		}
		return 0;
	}

	/* A difference of labels is written by the fixup, which checks that it fits; the shift would act on a value not known yet. */
	if (a64_is_difference(&operand->expr)) {
		if (explicit_shift && amount == 12) {
			*message = "a difference of labels cannot be shifted by 12";
			return -1;
		}
		return 0;
	}

	/* Without a modifier the immediate is a number. */
	if (!a64_is_constant(&operand->expr)) {
		*message = "the immediate must be a constant or carry a modifier";
		return -1;
	}
	value = operand->expr.value;

	/* A shift that was written is taken as written. */
	if (explicit_shift) {
		if (value < 0 || value > 4095) {
			*message = "the immediate does not fit in 12 bits";
			return -1;
		}
		if (amount == 12)
			*word |= (uint32_t)1 << 22;
		*word |= (uint32_t)value << 10;
		return 0;
	}

	/* Otherwise the immediate is 12 bits, or 12 bits shifted left by 12. */
	if (value < 0) {
		*message = "the immediate is negative";
		return -1;
	}
	status = a64_add_immediate((uint64_t)value, &imm12, &shift12);
	if (!status) {
		*message = "the immediate does not fit in 12 bits, shifted or not";
		return -1;
	}
	*word |= ((uint32_t)shift12 << 22) | ((uint32_t)imm12 << 10);

	/* Succeeded: the immediate is in the word. */
	return 0;
}

/*
 * Writes the base register and the offset of a memory operand into the fields of a load or store.
 */
static int
a64_put_memory_offset(
	uint32_t *word,
	unsigned field_kind,
	const struct a64_asm_operand *operand,
	unsigned scale_log2,
	const char **message)
{
	int64_t value;
	int64_t scale;
	unsigned amount;
	unsigned scaled;
	unsigned option;

	/* The base register is Rn in every form. */
	*word |= a64_hw_number(operand->reg) << 5;

	/* A register offset: the index register, the option (lsl is 011, the extension of the full width), and S for a scaled index. */
	if (field_kind == A64FK_RM) {
		amount = operand->shift_amount;
		if (scale_log2 == 0 && amount != 0) {
			*message = "the index of a byte access cannot be scaled";
			return -1;
		}
		if (scale_log2 != 0 && amount != 0 && amount != scale_log2) {
			*message = "the index must be scaled by the size of the access";
			return -1;
		}
		scaled = 0;
		if (scale_log2 == 0) {
			if (operand->value != 0)
				scaled = 1;
		} else if (amount != 0) {
			scaled = 1;
		}
		option = 3U;
		if (operand->extend != 0)
			option = operand->extend;

		/* The form's fixed bits hold the option of lsl, so the field is cleared before it is written. */
		*word &= ~(uint32_t)0xE000U;
		*word |= (a64_hw_number(operand->index) << 16) | (option << 13) | (scaled << 12);
		return 0;
	}

	/* A modifier on an unsigned offset leaves the field to the relocation. */
	if (operand->expr.modifier != 0) {
		if (field_kind != A64FK_IMM12) {
			*message = "a modifier cannot be used with this addressing mode";
			return -1;
		}
		return 0;
	}

	/* Every other offset is a number. */
	if (!a64_is_constant(&operand->expr)) {
		*message = "the offset must be a constant or carry a modifier";
		return -1;
	}
	value = operand->expr.value;
	scale = (int64_t)1 << scale_log2;

	/* The unsigned offset is a multiple of the access size, counted in units of it. */
	if (field_kind == A64FK_IMM12) {
		if (value < 0 || (value % scale) != 0 || (value / scale) > 4095) {
			*message = "the offset must be a multiple of the access size, from 0 to 4095 times it";
			return -1;
		}
		*word |= (uint32_t)(value / scale) << 10;
		return 0;
	}

	/* The unscaled, pre-index and post-index offsets are signed 9 bits. */
	if (field_kind == A64FK_IMM9) {
		if (value < -256 || value > 255) {
			*message = "the offset must be from -256 to 255";
			return -1;
		}
		*word |= ((uint32_t)value & 0x1FF) << 12;
		return 0;
	}

	/* The offset of a pair is signed 7 bits counted in units of the register size. */
	if (value % scale != 0 || (value / scale) < -64 || (value / scale) > 63) {
		*message = "the offset must be a multiple of the register size, from -64 to 63 times it";
		return -1;
	}
	*word |= ((uint32_t)(value / scale) & 0x7F) << 15;

	/* Succeeded: the base and the offset are in the word. */
	return 0;
}

/*
 * Joins the "lsl #n" written after an immediate to the immediate, which is the operand that has the field for it.
 */
static int
a64_fold_shifts(
	const struct a64_form *form,
	struct a64_asm_inst *inst,
	const char **message)
{
	unsigned index;

	/* Looks for an immediate position followed by a shift position of the form. */
	for (index = 0;
	     index + 1 < form->operand_count;
	     index++) {
		if (form->operands[index] != A64F_IMM || form->operands[index + 1] != A64F_SHIFT)
			continue;

		/* The shift may have been left out. */
		if (index + 1 >= inst->operand_count)
			continue;

		/* Only a left shift applies to an immediate. */
		if (inst->op[index + 1].shift_type != 0) {
			*message = "only lsl may shift an immediate";
			return -1;
		}

		/* Marks the immediate as having a written shift of this amount. */
		inst->op[index].value = 1;
		inst->op[index].shift_type = 0;
		inst->op[index].shift_amount = inst->op[index + 1].shift_amount;
	}

	/* Succeeded: the shifts are folded. */
	return 0;
}

/*
 * Refuses an operation of ic or tlbi written with a register it does not take, or without the register it needs.
 *
 * The register of such an operation is otherwise written as xzr without a word said, which names the address 0.
 * dc and at have forms with a register only, so the table of forms refuses them without one.
 *
 * Values referenced: [ARMARM] the SYS aliases IC and TLBI: which of their operations take Xt.
 */
static int
a64_check_operation_register(
	const struct a64_asm_inst *inst,
	const char **message)
{
	const struct a64_sysop_name *entry;
	unsigned takes;
	int different;

	/* Only ic and tlbi have forms both with and without a register. */
	different = strcmp(inst->mnemonic, "ic");
	if (different != 0)
		different = strcmp(inst->mnemonic, "tlbi");
	if (different != 0)
		return 0;
	if (inst->operand_count == 0 || inst->op[0].kind != A64_OPD_SYSOP)
		return 0;

	/* The operation of the instruction, and whether a register was written after it. */
	takes = inst->operand_count > 1;
	for (entry = a64_sysop_names;
	     entry->name != NULL;
	     entry++) {
		if (entry->value != inst->op[0].value)
			continue;
		different = strcmp(entry->mnemonic, inst->mnemonic);
		if (different != 0)
			continue;

		if (entry->takes_register == takes)
			break;
		if (takes)
			*message = "the operation takes no register";
		else
			*message = "the operation takes a register";
		return -1;
	}

	/* Succeeded: the register is as the operation has it. */
	return 0;
}

/*
 * Refuses the register overlaps the architecture leaves unpredictable.
 *
 * Values referenced: [ARMARM] STLXR, STXR, STXP and STLXP (the status register
 * must differ from the data registers and from the base), LDP, LDNP, LDPSW,
 * LDXP and LDAXP (the two registers must differ), and
 * the load and store forms with write-back (the base must differ from the
 * transferred registers unless it is the stack pointer).
 */
static int
a64_check_overlap(
	const struct a64_form *form,
	const struct a64_asm_inst *inst,
	const char **message)
{
	unsigned first;
	unsigned second;
	unsigned base;
	unsigned index;
	int is_general;
	int writes_back;
	int different;

	/* The store-exclusive writes a status that must not be a register it stores (one, or two of a pair) or the base. */
	if (form->fields[0] == A64FK_RS) {
		first = a64_hw_number(inst->op[0].reg);
		second = a64_hw_number(inst->op[1].reg);
		base = a64_hw_number(inst->op[form->operand_count - 1].reg);
		if (first == second || (first == base && base != 31)) {
			*message = "the status register overlaps the data or the base register";
			return -1;
		}
		if (form->fields[2] == A64FK_RT2) {
			/* The second register a store-exclusive pair stores. */
			second = a64_hw_number(inst->op[2].reg);
			if (first == second) {
				*message = "the status register overlaps the data or the base register";
				return -1;
			}
		}
		return 0;
	}

	/* A pair with two equal registers: undefined for a load (ldp, ldnp, ldpsw, ldxp and ldaxp, the pairs whose mnemonic begins with "ld"). */
	is_general = form->operands[0] == A64F_W || form->operands[0] == A64F_X;
	if (form->fields[1] == A64FK_RT2) {
		different = strncmp(form->mnemonic, "ld", 2);
		first = a64_hw_number(inst->op[0].reg);
		second = a64_hw_number(inst->op[1].reg);
		if (different == 0 && first == second) {
			*message = "the two registers of a load pair must differ";
			return -1;
		}
	}

	/* A write-back form with the transferred register as the base register, unless the base is the stack pointer. */
	writes_back = 0;
	for (index = 0;
	     index < form->operand_count;
	     index++) {
		if (form->operands[index] == A64F_MEM_PRE || form->operands[index] == A64F_MEM_POST)
			writes_back = 1;
	}
	if (writes_back && is_general) {
		index = form->operand_count - 1;
		base = a64_hw_number(inst->op[index].reg);
		first = a64_hw_number(inst->op[0].reg);
		if (base != 31 && first == base) {
			*message = "the base register is also the transferred register of a write-back access";
			return -1;
		}
		if (form->fields[1] == A64FK_RT2) {
			second = a64_hw_number(inst->op[1].reg);
			if (base != 31 && second == base) {
				*message = "the base register is also the transferred register of a write-back access";
				return -1;
			}
		}
	}

	/* Succeeded: no overlap the architecture leaves unpredictable. */
	return 0;
}
