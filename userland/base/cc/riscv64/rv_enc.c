/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 instruction encoder of the assembler: the R, I, S, B, U and J
 * formats with their immediate scattering, the pseudo-instructions (li, la,
 * call, tail and the others) expanded into real ones, the %modifiers of
 * relocated fields, and constant materialization shared with the code
 * generator.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

ZC_STUB_STATIC static int rv_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
ZC_STUB_STATIC static int rv_as_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
ZC_STUB_STATIC static unsigned rv_as_modifier(const char *name);
ZC_STUB_STATIC static int rv_as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
ZC_STUB_STATIC static uint32_t rv_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);
ZC_STUB_STATIC static int rv_as_fill_code(unsigned char *out, size_t size);

/*
 * The instruction formats of the base ISA and the extensions used.
 */
enum rv_format {
	RV_FMT_R, RV_FMT_I, RV_FMT_S, RV_FMT_B, RV_FMT_U, RV_FMT_J,
	RV_FMT_I_SHIFT64,	/* slli/srli/srai: shamt[5:0], funct6 in imm[11:6] */
	RV_FMT_I_SHIFT32,	/* slliw/srliw/sraiw: shamt[4:0], funct7 in imm[11:5] */
	RV_FMT_R_RM,		/* floating arithmetic and conversions with a rounding-mode funct3 */
	RV_FMT_R_UNARY,		/* floating with a fixed rs2 field (conversions, moves) */
	RV_FMT_AMO,		/* funct5, aq, rl */
	RV_FMT_FENCE,
	RV_FMT_SYSTEM		/* ecall, ebreak: fixed words */
};

/*
 * What one written operand position accepts.
 */
enum rv_form_operand {
	RV_FO_NONE, RV_FO_XD, RV_FO_XS1, RV_FO_XS2, RV_FO_FD, RV_FO_FS1, RV_FO_FS2,
	RV_FO_IMM12, RV_FO_IMM20, RV_FO_SHAMT6, RV_FO_SHAMT5,
	RV_FO_MEM,		/* imm12(xs1) */
	RV_FO_MEM0,		/* (xs1) only: lr, sc, amo */
	RV_FO_BTARGET, RV_FO_JTARGET, RV_FO_RM, RV_FO_FENCE_PRED, RV_FO_FENCE_SUCC
};

/*
 * One encodable real instruction, a row of the constant table of forms.
 */
struct rv_form {
	const char *mnemonic;		/* "addi", "fcvt.l.d", "amoadd.w" (the .aq/.rl suffix is parsed separately) */
	unsigned char format;		/* enum rv_format */
	unsigned char opcode;		/* bits 6..0 */
	unsigned char funct3;		/* bits 14..12; for RV_FMT_R_RM the default when no rm is written is DYN */
	unsigned char funct7;		/* bits 31..25 (R), funct6 for SHIFT64, funct5 for AMO (bits 31..27) */
	unsigned char rs2_fixed;	/* R_UNARY: the fixed rs2 field; 0xff when rs2 is an operand */
	unsigned char operand_count;
	unsigned char operands[4];	/* enum rv_form_operand in written order */
	unsigned char rm_fixed;		/* 0xff: rm from the operand or DYN; else forced (fmv, fsgnj, feq...) */
};

/*
 * One pseudo-instruction and how it expands, a row of a constant table.
 */
struct rv_pseudo {
	const char *mnemonic;
	unsigned char kind;		/* expansion procedure number */
	unsigned char operand_count;
	unsigned char operands[3];
};

/*
 * One register name and its id, for the parser.
 */
struct rv_register_name {
	const char *name;
	cg_reg reg;
};

/* The real instructions; only the terminating row until the table is filled. */
ZC_STUB_STATIC static const struct rv_form rv_forms[] = {
	{ NULL, 0, 0, 0, 0, 0, 0, { 0, 0, 0, 0 }, 0 }
};

/* The pseudo-instructions; only the terminating row until filled. */
ZC_STUB_STATIC static const struct rv_pseudo rv_pseudos[] = {
	{ NULL, 0, 0, { 0, 0, 0 } }
};

/* The register names (x and ABI names); only the terminating row until filled. */
ZC_STUB_STATIC static const struct rv_register_name rv_register_names[] = {
	{ NULL, CG_REG_NONE }
};

/*
 * The assembler part of riscv64.  The target field is set when the table
 * is completed.
 */
const struct as_target_ops rv_as_target_ops = {
	NULL,
	"#",
	rv_as_instruction,
	rv_as_apply_fixup,
	rv_as_modifier,
	rv_as_directive,
	rv_as_data_reloc,
	rv_as_fill_code
};

ZC_STUB_STATIC static const struct rv_form *rv_find_form(const char *mnemonic, unsigned *aq, unsigned *rl);
ZC_STUB_STATIC static const struct rv_pseudo *rv_find_pseudo(const char *mnemonic);
ZC_STUB_STATIC static int rv_operand_matches(const struct rv_asm_operand *operand, unsigned form_operand);
ZC_STUB_STATIC static unsigned rv_hw_number(cg_reg reg);
ZC_STUB_STATIC static uint32_t rv_pack_i(unsigned opcode, unsigned funct3, unsigned rd, unsigned rs1, int64_t imm);
ZC_STUB_STATIC static uint32_t rv_pack_s(unsigned opcode, unsigned funct3, unsigned rs1, unsigned rs2, int64_t imm);
ZC_STUB_STATIC static uint32_t rv_pack_b(unsigned funct3, unsigned rs1, unsigned rs2, int64_t imm);
ZC_STUB_STATIC static uint32_t rv_pack_u(unsigned opcode, unsigned rd, int64_t imm20);
ZC_STUB_STATIC static uint32_t rv_pack_j(unsigned rd, int64_t imm);
ZC_STUB_STATIC static int rv_encode_real(const struct rv_form *form, const struct rv_asm_inst *inst, unsigned aq, unsigned rl, struct rv_encoded *out, const char **message);
ZC_STUB_STATIC static int rv_expand_pseudo(const struct rv_pseudo *pseudo, const struct rv_asm_inst *inst, struct rv_encoded *out, const char **message);
ZC_STUB_STATIC static int rv_parse_modifier(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *expr);

/*
 * Splits value into the steps that build it in a register: returns 1..8.
 */
unsigned
rv_constant_steps(
	int64_t value,
	struct rv_const_step steps[8])
{
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(steps);

	ZC_STUB();
	return 0;
}

/*
 * Encodes one real instruction or pseudo-instruction: 0 with the words and fixups, or -1 with message set.
 */
int
rv_encode(
	const struct rv_asm_inst *inst,
	struct rv_encoded *out,
	const char **message)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(message);

	ZC_STUB();
	return -1;
}

/*
 * Parses one operand (register, immediate with %modifier, offset(base), target, rounding mode, fence set): 0, or -1 after a diagnostic.
 */
int
rv_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct rv_asm_operand *operand)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(operand);

	ZC_STUB();
	return -1;
}

/* Parses, encodes and emits one instruction line. */
ZC_STUB_STATIC static int
rv_as_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(mnemonic);
	ZC_UNUSED_PARAMETER(lex);

	ZC_STUB();
	return 0;
}

/* Patches a fixup resolved inside the object, or keeps %pcrel_hi ones as relocations. */
ZC_STUB_STATIC static int
rv_as_apply_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(fixup);
	ZC_UNUSED_PARAMETER(place);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Maps :lo12:, :got: and the other modifiers to their numbers, 0 when unknown. */
ZC_STUB_STATIC static unsigned
rv_as_modifier(
	const char *name)
{
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Handles .option and .attribute; 0 for others. */
ZC_STUB_STATIC static int
rv_as_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(lex);

	ZC_STUB();
	return 0;
}

/* Returns the relocation of a data directive of size bytes, 0 when none exists. */
ZC_STUB_STATIC static uint32_t
rv_as_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(pc_relative);
	ZC_UNUSED_PARAMETER(modifier);

	ZC_STUB();
	return 0;
}

/* Fills code padding with nop words. */
ZC_STUB_STATIC static int
rv_as_fill_code(
	unsigned char *out,
	size_t size)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}

/* Finds the real instruction of a mnemonic, splitting its .aq and .rl suffixes. */
ZC_STUB_STATIC static const struct rv_form *
rv_find_form(
	const char *mnemonic,
	unsigned *aq,
	unsigned *rl)
{
	ZC_UNUSED_PARAMETER(mnemonic);
	ZC_UNUSED_PARAMETER(aq);
	ZC_UNUSED_PARAMETER(rl);

	ZC_STUB();
	return NULL;
}

/* Finds the pseudo-instruction of a mnemonic. */
ZC_STUB_STATIC static const struct rv_pseudo *
rv_find_pseudo(
	const char *mnemonic)
{
	ZC_UNUSED_PARAMETER(mnemonic);

	ZC_STUB();
	return NULL;
}

/* Tells whether a parsed operand fits a form's operand position. */
ZC_STUB_STATIC static int
rv_operand_matches(
	const struct rv_asm_operand *operand,
	unsigned form_operand)
{
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(form_operand);

	ZC_STUB();
	return 0;
}

/* Returns the hardware number of a register. */
ZC_STUB_STATIC static unsigned
rv_hw_number(
	cg_reg reg)
{
	ZC_UNUSED_PARAMETER(reg);

	ZC_STUB();
	return 0;
}

/* Builds an I-type word. */
ZC_STUB_STATIC static uint32_t
rv_pack_i(
	unsigned opcode,
	unsigned funct3,
	unsigned rd,
	unsigned rs1,
	int64_t imm)
{
	ZC_UNUSED_PARAMETER(opcode);
	ZC_UNUSED_PARAMETER(funct3);
	ZC_UNUSED_PARAMETER(rd);
	ZC_UNUSED_PARAMETER(rs1);
	ZC_UNUSED_PARAMETER(imm);

	ZC_STUB();
	return 0;
}

/* Builds an S-type word. */
ZC_STUB_STATIC static uint32_t
rv_pack_s(
	unsigned opcode,
	unsigned funct3,
	unsigned rs1,
	unsigned rs2,
	int64_t imm)
{
	ZC_UNUSED_PARAMETER(opcode);
	ZC_UNUSED_PARAMETER(funct3);
	ZC_UNUSED_PARAMETER(rs1);
	ZC_UNUSED_PARAMETER(rs2);
	ZC_UNUSED_PARAMETER(imm);

	ZC_STUB();
	return 0;
}

/* Builds a B-type word. */
ZC_STUB_STATIC static uint32_t
rv_pack_b(
	unsigned funct3,
	unsigned rs1,
	unsigned rs2,
	int64_t imm)
{
	ZC_UNUSED_PARAMETER(funct3);
	ZC_UNUSED_PARAMETER(rs1);
	ZC_UNUSED_PARAMETER(rs2);
	ZC_UNUSED_PARAMETER(imm);

	ZC_STUB();
	return 0;
}

/* Builds a U-type word. */
ZC_STUB_STATIC static uint32_t
rv_pack_u(
	unsigned opcode,
	unsigned rd,
	int64_t imm20)
{
	ZC_UNUSED_PARAMETER(opcode);
	ZC_UNUSED_PARAMETER(rd);
	ZC_UNUSED_PARAMETER(imm20);

	ZC_STUB();
	return 0;
}

/* Builds a J-type word. */
ZC_STUB_STATIC static uint32_t
rv_pack_j(
	unsigned rd,
	int64_t imm)
{
	ZC_UNUSED_PARAMETER(rd);
	ZC_UNUSED_PARAMETER(imm);

	ZC_STUB();
	return 0;
}

/* Encodes one real instruction from its form. */
ZC_STUB_STATIC static int
rv_encode_real(
	const struct rv_form *form,
	const struct rv_asm_inst *inst,
	unsigned aq,
	unsigned rl,
	struct rv_encoded *out,
	const char **message)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(aq);
	ZC_UNUSED_PARAMETER(rl);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(message);

	ZC_STUB();
	return 0;
}

/* Expands a pseudo-instruction into real instructions. */
ZC_STUB_STATIC static int
rv_expand_pseudo(
	const struct rv_pseudo *pseudo,
	const struct rv_asm_inst *inst,
	struct rv_encoded *out,
	const char **message)
{
	ZC_UNUSED_PARAMETER(pseudo);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(message);

	ZC_STUB();
	return 0;
}

/* Parses a :name: modifier before an expression. */
ZC_STUB_STATIC static int
rv_parse_modifier(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return 0;
}
