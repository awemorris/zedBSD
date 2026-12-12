/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The x86_64 instruction encoder of the assembler: AT&T operands into
 * prefixes, REX, opcode, ModRM, SIB, displacement and immediate, from a
 * table of forms grouped by mnemonic (the shorter encoding first), and the
 * fixups of fields that hold symbols.
 *
 * Branches and calls are always rel32: the assembler does not relax.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"

ZC_STUB_STATIC static int x64_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
ZC_STUB_STATIC static int x64_as_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
ZC_STUB_STATIC static unsigned x64_as_modifier(const char *name);
ZC_STUB_STATIC static int x64_as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
ZC_STUB_STATIC static uint32_t x64_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);
ZC_STUB_STATIC static int x64_as_fill_code(unsigned char *out, size_t size);

/*
 * What one operand position of a form accepts.
 */
enum x64_form_operand {
	X64F_NONE,
	X64F_R8, X64F_R16, X64F_R32, X64F_R64,
	X64F_RM8, X64F_RM16, X64F_RM32, X64F_RM64,	/* register or memory of that size */
	X64F_M,		/* memory of any size (lea) */
	X64F_M16, X64F_M32, X64F_M64, X64F_M80,
	X64F_XMM, X64F_XMM_M32, X64F_XMM_M64, X64F_XMM_M128,
	X64F_IMM8,	/* sign-extended 8-bit: the value fits in -128..127 */
	X64F_IMM8U,	/* 8-bit unsigned (int, shift counts): 0..255 */
	X64F_IMM16,
	X64F_IMM32,	/* sign-extended 32-bit, or a symbol (R_X86_64_32S) */
	X64F_IMM32U,	/* zero-extended 32-bit (movl $sym: R_X86_64_32) */
	X64F_IMM64,
	X64F_REL32,
	X64F_CL,	/* the %cl register */
	X64F_ST0,	/* %st */
	X64F_STI	/* %st(i) */
};

/* How the ModRM byte and the opcode's low bits are formed. */
#define X64_MODRM_NONE	(-1)	/* no ModRM */
#define X64_MODRM_REG	(-2)	/* reg field from the register operand */
#define X64_PLUS_R	(-3)	/* register number added to the last opcode byte */
#define X64_PLUS_I	(-4)	/* st(i) index added to the last opcode byte */
/* 0..7: the /digit opcode extension in the reg field */

/*
 * One encodable form of one mnemonic.
 */
struct x64_form {
	const char *mnemonic;		/* full AT&T spelling with suffix */
	unsigned char operand_count;
	unsigned char operands[3];	/* enum x64_form_operand, AT&T order */
	unsigned char operand_size;	/* 2 emits the 0x66 operand-size prefix; 0 otherwise */
	unsigned char mandatory_prefix;	/* 0, 0x66, 0xF2, 0xF3 (before REX) */
	unsigned char rex_w;
	unsigned char opcode_length;
	unsigned char opcode[3];
	signed char modrm;		/* X64_MODRM_* or 0..7 */
	signed char reg_operand;	/* operand index into the reg field / +r, or -1 */
	signed char rm_operand;		/* operand index into r/m, or -1 */
	signed char imm_operand;	/* operand index of the immediate or rel32, or -1 */
};

/*
 * The forms, grouped by mnemonic; within a mnemonic the shorter encoding first
 * (an imm8 form before the imm32 form) so that the first match is the shortest.
 */

/*
 * Condition names and aliases -> tttn, for j<cc> and set<cc>.
 */
struct x64_condition_name {
	const char *name;		/* "e", "z", "ne", "nz", ... */
	unsigned char code;
};

/*
 * Register names -> (id, size), for the parser.
 */
struct x64_register_name {
	const char *name;		/* without '%' */
	cg_reg reg;
	unsigned char size;		/* 1, 2, 4, 8, 16 (XMM) */
	unsigned char needs_rex;	/* spl, bpl, sil, dil */
};

/* The forms; only the terminating row until the table is filled. */
ZC_STUB_STATIC static const struct x64_form x64_forms[] = {
	{ NULL, 0, { 0, 0, 0 }, 0, 0, 0, 0, { 0, 0, 0 }, 0, 0, 0, 0 }
};

/* The condition names and aliases; only the terminating row until filled. */
ZC_STUB_STATIC static const struct x64_condition_name x64_condition_aliases[] = {
	{ NULL, 0 }
};

/* The register names; only the terminating row until filled. */
ZC_STUB_STATIC static const struct x64_register_name x64_register_names[] = {
	{ NULL, CG_REG_NONE, 0, 0 }
};

/*
 * The assembler part of x86_64.  The target field is set when the table is
 * completed.
 */
const struct as_target_ops x64_as_target_ops = {
	NULL,
	"#",
	x64_as_instruction,
	x64_as_apply_fixup,
	x64_as_modifier,
	x64_as_directive,
	x64_as_data_reloc,
	x64_as_fill_code
};

ZC_STUB_STATIC static const struct x64_form *x64_find_form(const struct x64_asm_inst *inst, const char *mnemonic, unsigned condition);
ZC_STUB_STATIC static int x64_operand_matches(const struct x64_asm_operand *operand, unsigned form_operand);
ZC_STUB_STATIC static int x64_immediate_fits(const struct as_expr *expr, unsigned form_operand);
ZC_STUB_STATIC static unsigned x64_hw_number(cg_reg reg);
ZC_STUB_STATIC static int x64_emit_modrm(struct x64_encoded *out, unsigned reg_field, const struct x64_asm_operand *rm, unsigned *rex);
ZC_STUB_STATIC static void x64_put_bytes(struct x64_encoded *out, uint64_t value, unsigned size);
ZC_STUB_STATIC static int x64_resolve_mnemonic(const char *written, char *base, unsigned *condition);

/*
 * Encodes one parsed instruction.
 */
int
x64_encode(
	const struct x64_asm_inst *inst,
	struct x64_encoded *out,
	const char **message)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(message);

	ZC_STUB();
	return -1;
}

/*
 * Parses one AT&T operand (register, $immediate, memory, branch target): 0, or -1 after a diagnostic.
 */
int
x64_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct x64_asm_operand *operand)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(operand);

	ZC_STUB();
	return -1;
}

/* Parses, encodes and emits one instruction line. */
ZC_STUB_STATIC static int
x64_as_instruction(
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

/* Patches a fixup resolved inside the object, or keeps GOT and TLS ones as relocations. */
ZC_STUB_STATIC static int
x64_as_apply_fixup(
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

/* Maps @PLT, @GOTPCREL and the TLS modifiers to their numbers, 0 when unknown. */
ZC_STUB_STATIC static unsigned
x64_as_modifier(
	const char *name)
{
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Handles .code64; other .code widths are errors. */
ZC_STUB_STATIC static int
x64_as_directive(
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
x64_as_data_reloc(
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

/* Fills code padding with nop bytes. */
ZC_STUB_STATIC static int
x64_as_fill_code(
	unsigned char *out,
	size_t size)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}

/* Finds the first form of a mnemonic whose operands match. */
ZC_STUB_STATIC static const struct x64_form *
x64_find_form(
	const struct x64_asm_inst *inst,
	const char *mnemonic,
	unsigned condition)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(mnemonic);
	ZC_UNUSED_PARAMETER(condition);

	ZC_STUB();
	return NULL;
}

/* Tells whether a parsed operand fits a form's operand position. */
ZC_STUB_STATIC static int
x64_operand_matches(
	const struct x64_asm_operand *operand,
	unsigned form_operand)
{
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(form_operand);

	ZC_STUB();
	return 0;
}

/* Tells whether an immediate fits a form's immediate width. */
ZC_STUB_STATIC static int
x64_immediate_fits(
	const struct as_expr *expr,
	unsigned form_operand)
{
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(form_operand);

	ZC_STUB();
	return 0;
}

/* Returns the hardware number of a register. */
ZC_STUB_STATIC static unsigned
x64_hw_number(
	cg_reg reg)
{
	ZC_UNUSED_PARAMETER(reg);

	ZC_STUB();
	return 0;
}

/* Writes the ModRM, SIB and displacement of a register or memory operand. */
ZC_STUB_STATIC static int
x64_emit_modrm(
	struct x64_encoded *out,
	unsigned reg_field,
	const struct x64_asm_operand *rm,
	unsigned *rex)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(reg_field);
	ZC_UNUSED_PARAMETER(rm);
	ZC_UNUSED_PARAMETER(rex);

	ZC_STUB();
	return 0;
}

/* Appends a little-endian value of size bytes to an encoded instruction. */
ZC_STUB_STATIC static void
x64_put_bytes(
	struct x64_encoded *out,
	uint64_t value,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/* Splits a written mnemonic into its base and a condition code. */
ZC_STUB_STATIC static int
x64_resolve_mnemonic(
	const char *written,
	char *base,
	unsigned *condition)
{
	ZC_UNUSED_PARAMETER(written);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(condition);

	ZC_STUB();
	return 0;
}
