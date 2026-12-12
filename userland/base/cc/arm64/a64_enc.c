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
#include "arm64/a64.h"

ZC_STUB_STATIC static int a64_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
ZC_STUB_STATIC static int a64_as_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
ZC_STUB_STATIC static unsigned a64_as_modifier(const char *name);
ZC_STUB_STATIC static int a64_as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
ZC_STUB_STATIC static uint32_t a64_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);
ZC_STUB_STATIC static int a64_as_fill_code(unsigned char *out, size_t size);

/*
 * What one operand position of a form accepts.
 */
enum a64_form_operand {
	A64F_NONE,
	A64F_W, A64F_X,			/* general register, ZR allowed at 31 */
	A64F_WSP, A64F_XSP,		/* general register, SP allowed at 31 */
	A64F_S, A64F_D, A64F_Q,		/* V register as scalar */
	A64F_IMM,			/* '#' immediate (range by the field kinds) */
	A64F_SHIFT,			/* optional ", lsl|lsr|asr #n" */
	A64F_MEM_UOFF,			/* [Xn|SP{, #uimm12 * scale}] or with :lo12: */
	A64F_MEM_SOFF9,			/* [Xn|SP{, #simm9}] (ldur/stur) */
	A64F_MEM_PAIR,			/* [Xn|SP{, #simm7 * scale}] */
	A64F_MEM_PRE,			/* [Xn|SP, #simm]! */
	A64F_MEM_POST,			/* [Xn|SP], #simm */
	A64F_MEM_REG,			/* [Xn|SP, Xm{, lsl #s}] */
	A64F_MEM_BASE,			/* [Xn|SP] only (exclusive and acquire/release forms) */
	A64F_LABEL26, A64F_LABEL19, A64F_LABEL14,	/* PC-relative branch targets */
	A64F_ADR, A64F_ADRP,		/* PC-relative address targets */
	A64F_COND, A64F_SYSREG, A64F_BARRIER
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
	A64FK_IMM12,		/* bits 21:10, value / scale, with bit 22 the lsl #12 flag for add/sub */
	A64FK_IMM9,		/* bits 20:12, signed */
	A64FK_IMM7,		/* bits 21:15, signed, value / scale */
	A64FK_IMM16_HW,		/* bits 20:5 and hw in 22:21 */
	A64FK_BITMASK,		/* N at 22, immr at 21:16, imms at 15:10 */
	A64FK_SHIFT,		/* type at 23:22, amount at 15:10 */
	A64FK_UBFM_LSL,		/* lsl #n as immr = -n mod size, imms = size - 1 - n */
	A64FK_UBFM_LSR,		/* lsr/asr #n as immr = n, imms = size - 1 */
	A64FK_COND,		/* bits 15:12 (csinc, inverted for cset) or 3:0 (b.cond) */
	A64FK_LABEL26,		/* bits 25:0, (target - P) / 4 */
	A64FK_LABEL19,		/* bits 23:5 */
	A64FK_LABEL14,		/* bits 18:5 */
	A64FK_ADR,		/* immlo at 30:29, immhi at 23:5; adrp in pages */
	A64FK_SYSREG,		/* bits 20:5 */
	A64FK_CRM,		/* bits 11:8 (dmb option) */
	A64FK_IMM16_SVC		/* bits 20:5 (svc, brk) */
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
 * The forms, grouped by mnemonic, in the order the matcher tries them; the
 * first match wins (an immediate form before the register form of the same mnemonic).
 */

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

/* The forms; only the terminating row until the table is filled. */
ZC_STUB_STATIC static const struct a64_form a64_forms[] = {
	{ NULL, 0, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, 0, 0 }
};

/* The condition names and aliases; only the terminating row until filled. */
ZC_STUB_STATIC static const struct a64_condition_name a64_condition_aliases[] = {
	{ NULL, 0 }
};

/* The register names; only the terminating row until filled. */
ZC_STUB_STATIC static const struct a64_register_name a64_register_names[] = {
	{ NULL, CG_REG_NONE, 0, 0 }
};

/*
 * The assembler part of arm64.  The target field is set when the table is
 * completed.
 */
const struct as_target_ops a64_as_target_ops = {
	NULL,
	"//",
	a64_as_instruction,
	a64_as_apply_fixup,
	a64_as_modifier,
	a64_as_directive,
	a64_as_data_reloc,
	a64_as_fill_code
};

ZC_STUB_STATIC static const struct a64_form *a64_find_form(const struct a64_asm_inst *inst, const char *mnemonic, unsigned *condition);
ZC_STUB_STATIC static int a64_operand_matches(const struct a64_asm_operand *operand, unsigned form_operand, unsigned scale_log2);
ZC_STUB_STATIC static int a64_put_field(uint32_t *word, unsigned field_kind, const struct a64_asm_operand *operand, unsigned scale_log2, unsigned size, const char **message);
ZC_STUB_STATIC static int a64_resolve_alias(struct a64_asm_inst *inst, const char **message);
ZC_STUB_STATIC static uint32_t a64_reloc_for(const struct a64_form *form, const struct a64_asm_operand *operand);
ZC_STUB_STATIC static unsigned a64_hw_number(cg_reg reg);
ZC_STUB_STATIC static int a64_parse_memory(struct as_ctx *ctx, struct as_lexer *lex, struct a64_asm_operand *operand);
ZC_STUB_STATIC static int a64_parse_modifier(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *expr);

/*
 * Encodes one parsed instruction: 0 with the word and its fixup, or -1 with message set when no form takes the operands.
 */
int
a64_encode(
	const struct a64_asm_inst *inst,
	struct a64_encoded *out,
	const char **message)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(message);

	ZC_STUB();
	return -1;
}

/*
 * Parses one operand (register, #immediate with modifier, memory, target, shift, condition, system register, barrier): 0, or -1 after a diagnostic.
 */
int
a64_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct a64_asm_operand *operand)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(operand);

	ZC_STUB();
	return -1;
}

/* Parses, encodes and emits one instruction line. */
ZC_STUB_STATIC static int
a64_as_instruction(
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

/* Patches a fixup resolved inside the object, or keeps page-relative ones as relocations. */
ZC_STUB_STATIC static int
a64_as_apply_fixup(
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
a64_as_modifier(
	const char *name)
{
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Handles the arm64 directives (.arch); 0 for others. */
ZC_STUB_STATIC static int
a64_as_directive(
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
a64_as_data_reloc(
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
a64_as_fill_code(
	unsigned char *out,
	size_t size)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}

/* Finds the first form of a mnemonic whose operands match. */
ZC_STUB_STATIC static const struct a64_form *
a64_find_form(
	const struct a64_asm_inst *inst,
	const char *mnemonic,
	unsigned *condition)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(mnemonic);
	ZC_UNUSED_PARAMETER(condition);

	ZC_STUB();
	return NULL;
}

/* Tells whether a parsed operand fits a form's operand position. */
ZC_STUB_STATIC static int
a64_operand_matches(
	const struct a64_asm_operand *operand,
	unsigned form_operand,
	unsigned scale_log2)
{
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(form_operand);
	ZC_UNUSED_PARAMETER(scale_log2);

	ZC_STUB();
	return 0;
}

/* Writes an operand's value into a field of the word. */
ZC_STUB_STATIC static int
a64_put_field(
	uint32_t *word,
	unsigned field_kind,
	const struct a64_asm_operand *operand,
	unsigned scale_log2,
	unsigned size,
	const char **message)
{
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(field_kind);
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(scale_log2);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(message);

	ZC_STUB();
	return 0;
}

/* Rewrites an alias (mov, cmp, lsl and others) to its preferred form. */
ZC_STUB_STATIC static int
a64_resolve_alias(
	struct a64_asm_inst *inst,
	const char **message)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(message);

	ZC_STUB();
	return 0;
}

/* Returns the relocation of a form's symbol operand. */
ZC_STUB_STATIC static uint32_t
a64_reloc_for(
	const struct a64_form *form,
	const struct a64_asm_operand *operand)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(operand);

	ZC_STUB();
	return 0;
}

/* Returns the hardware number of a register. */
ZC_STUB_STATIC static unsigned
a64_hw_number(
	cg_reg reg)
{
	ZC_UNUSED_PARAMETER(reg);

	ZC_STUB();
	return 0;
}

/* Parses a memory operand in its five forms. */
ZC_STUB_STATIC static int
a64_parse_memory(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct a64_asm_operand *operand)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(operand);

	ZC_STUB();
	return 0;
}

/* Parses a :name: modifier before an expression. */
ZC_STUB_STATIC static int
a64_parse_modifier(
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
