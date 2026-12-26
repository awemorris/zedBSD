/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The toy assembler target of the assembler core's tests (see as_toy.h for
 * its instructions, relocation numbers and directives).
 *
 * The directives make their effect visible in the object: .toyflag [value]
 * sets bit 1 of the flags (to 1 unless the value is 0) and writes the flag as
 * one byte, and .toystate value [, slot] adds the value to a state slot
 * (slot 0 unless named) and writes the new low byte of the slot.  The target
 * knows one modifier, spelled TOY, for the tests of modifiers.
 * .toyconst expression writes two bytes that tell what the core made of the
 * expression: 0, 1 or 2 (not constant, constant, constant that is a
 * distance between labels) and the low byte of its value.
 *
 * A second table, as_toy_relax_ops, is the same target with may_relax and
 * two instructions that have a short and a long form, for the tests of the
 * passes: t.br and t.imm.  It pads code with 0xDD through fill_code_at.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"

/* The relocation numbers the toy instructions and data directives ask for. */
#define TOY_RELOC_ABS8		100U
#define TOY_RELOC_ABS32		101U
#define TOY_RELOC_REL32		102U
#define TOY_RELOC_KEEP		103U
#define TOY_RELOC_RELKEEP	104U
#define TOY_RELOC_DATA8		110U
#define TOY_RELOC_DATA16	111U
#define TOY_RELOC_DATA32	112U
#define TOY_RELOC_DATA64	113U
#define TOY_RELOC_PC32		114U
#define TOY_RELOC_PC64		115U
#define TOY_RELOC_REL8		116U

/* The number of the one modifier the toy target knows, spelled TOY. */
#define TOY_MODIFIER		7U

static int toy_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
static int toy_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
static unsigned toy_modifier(const char *name);
static int toy_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
static uint32_t toy_data_reloc(unsigned size, int pc_relative, unsigned modifier);
static int toy_fill_code(unsigned char *out, size_t size);
static int toy_fill_code_at(struct as_ctx *ctx, unsigned char *out, size_t size);
static int toy_emit_with_fixup(struct as_ctx *ctx, struct as_lexer *lex, unsigned size, uint32_t type, int pc_relative, unsigned flags);
static void toy_emit_expr_fixup(struct as_ctx *ctx, struct as_expr *expr, unsigned size, uint32_t type, int pc_relative, unsigned flags);
static int toy_relaxing_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);

/*
 * The toy target's operations; it borrows the x86_64 description for the
 * object's machine.  Its instructions are 1 or 4 zero bytes, some with a
 * fixup: t.abs8, t.abs32, t.rel32 (PC-relative, bias -4), t.keep (keeps
 * its symbol), t.relkeep (PC-relative, bias -4, left as a relocation) and
 * t.reldiff (PC-relative, no bias, AS_FIXUP_DIFFERENCE: a difference that
 * folds to a constant is written).
 */
const struct as_target_ops as_toy_ops = {
	&zc_target_x86_64,
	"#",
	toy_instruction,
	toy_apply_fixup,
	toy_modifier,
	toy_directive,
	toy_data_reloc,
	toy_fill_code,
	0,
	NULL,
	NULL
};

/*
 * The toy target with passes: the same functions, may_relax, and code
 * padding that sees the assembly (0xDD instead of 0xCC).
 */
const struct as_target_ops as_toy_relax_ops = {
	&zc_target_x86_64,
	"#",
	toy_instruction,
	toy_apply_fixup,
	toy_modifier,
	toy_directive,
	toy_data_reloc,
	toy_fill_code,
	1,
	toy_fill_code_at,
	NULL
};

/* Writes size zero bytes and asks for a fixup of them from the expression that follows. */
static int
toy_emit_with_fixup(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	unsigned size,
	uint32_t type,
	int pc_relative,
	unsigned flags)
{
	struct as_expr expr;
	int status;

	/* Reads the operand. */
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;

	/* Writes the field and asks for its fixup. */
	toy_emit_expr_fixup(ctx, &expr, size, type, pc_relative, flags);

	/* Succeeded: the instruction is written. */
	return 0;
}

/* Writes size zero bytes and asks for a fixup of them from an expression already read. */
static void
toy_emit_expr_fixup(
	struct as_ctx *ctx,
	struct as_expr *expr,
	unsigned size,
	uint32_t type,
	int pc_relative,
	unsigned flags)
{
	struct as_fixup fixup;
	unsigned char zeros[8];

	/* A PC-relative field counts from the end of the field, so the addend is lower by its size; a field that holds a difference has no bias. */
	if (pc_relative && (flags & AS_FIXUP_DIFFERENCE) == 0)
		expr->value -= size;

	/* Asks for the fixup at the place of the bytes, and writes the bytes as zeros. */
	memset(zeros, 0, sizeof(zeros));
	memset(&fixup, 0, sizeof(fixup));
	fixup.offset = as_offset(ctx);
	fixup.reloc_type = type;
	fixup.expr = *expr;
	fixup.pc_relative = pc_relative;
	fixup.size = size;
	fixup.flags = flags;
	as_emit_bytes(ctx, zeros, size);
	as_add_fixup(ctx, &fixup);
}

/* Encodes t.br and t.imm, which have a short and a long form that the core chooses: 0, or -1 after a diagnostic; 1 when the mnemonic is not one of them. */
static int
toy_relaxing_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	struct as_relax_request request;
	struct as_expr expr;
	unsigned char opcode;
	int branch;
	int is_short;
	int status;

	/* Which of the two it is. */
	branch = (strcmp(mnemonic, "t.br") == 0);
	if (!branch && strcmp(mnemonic, "t.imm") != 0)
		return 1;

	/* Reads the operand and asks the core which form to write. */
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;
	memset(&request, 0, sizeof(request));
	request.kind = AS_RELAX_IMM8;
	if (branch) {
		request.kind = AS_RELAX_BRANCH8;
		request.short_length = 2;
	}
	request.expr = expr;
	is_short = as_relax_item(ctx, &request);

	/* The branch is 0xB0 and a signed byte, or 0xB1 and a 32-bit field; the immediate is 0xB2 and a byte, or 0xB3 and a 32-bit field. */
	if (branch && is_short) {
		opcode = 0xb0;
		as_emit_bytes(ctx, &opcode, 1);
		toy_emit_expr_fixup(ctx, &expr, 1, TOY_RELOC_REL8, 1, 0);
	} else if (branch) {
		opcode = 0xb1;
		as_emit_bytes(ctx, &opcode, 1);
		toy_emit_expr_fixup(ctx, &expr, 4, TOY_RELOC_REL32, 1, 0);
	} else if (is_short) {
		opcode = 0xb2;
		as_emit_bytes(ctx, &opcode, 1);
		toy_emit_expr_fixup(ctx, &expr, 1, TOY_RELOC_ABS8, 0, 0);
	} else {
		opcode = 0xb3;
		as_emit_bytes(ctx, &opcode, 1);
		toy_emit_expr_fixup(ctx, &expr, 4, TOY_RELOC_ABS32, 0, 0);
	}

	/* Succeeded: the instruction is written. */
	return 0;
}

/* Encodes one toy instruction and its fixup. */
static int
toy_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	unsigned char zero;
	int different;
	int status;

	/* t.nop is one zero byte. */
	different = strcmp(mnemonic, "t.nop");
	if (different == 0) {
		zero = 0;
		as_emit_bytes(ctx, &zero, 1);
		return 0;
	}

	/* The instructions with a short and a long form exist only where the core runs passes. */
	if (ctx->ops->may_relax) {
		status = toy_relaxing_instruction(ctx, mnemonic, lex);
		if (status <= 0)
			return status;
	}

	/* The other instructions write a field and a fixup of an operand. */
	different = strcmp(mnemonic, "t.abs8");
	if (different == 0) {
		status = toy_emit_with_fixup(ctx, lex, 1, TOY_RELOC_ABS8, 0, 0);
		if (status != 0)
			return -1;
		return 0;
	}
	different = strcmp(mnemonic, "t.abs32");
	if (different == 0) {
		status = toy_emit_with_fixup(ctx, lex, 4, TOY_RELOC_ABS32, 0, 0);
		if (status != 0)
			return -1;
		return 0;
	}
	different = strcmp(mnemonic, "t.rel32");
	if (different == 0) {
		status = toy_emit_with_fixup(ctx, lex, 4, TOY_RELOC_REL32, 1, 0);
		if (status != 0)
			return -1;
		return 0;
	}
	different = strcmp(mnemonic, "t.reldiff");
	if (different == 0) {
		status = toy_emit_with_fixup(ctx, lex, 4, TOY_RELOC_REL32, 1, AS_FIXUP_DIFFERENCE);
		if (status != 0)
			return -1;
		return 0;
	}
	different = strcmp(mnemonic, "t.keep");
	if (different == 0) {
		status = toy_emit_with_fixup(ctx, lex, 4, TOY_RELOC_KEEP, 0, AS_FIXUP_KEEP_SYMBOL);
		if (status != 0)
			return -1;
		return 0;
	}
	different = strcmp(mnemonic, "t.relkeep");
	if (different == 0) {
		status = toy_emit_with_fixup(ctx, lex, 4, TOY_RELOC_RELKEEP, 1, 0);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Any other mnemonic is not an instruction of the toy target. */
	zc_error(as_diag(ctx), as_location(ctx), "unknown instruction '%s'", mnemonic);
	return -1;
}

/* Writes types 100 to 103 and 110 to 115 with range checks; keeps 104 as a relocation. */
static int
toy_apply_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	int64_t minimum;
	int64_t maximum;
	unsigned bits;
	int signed_only;

	/* Type 104 stays a relocation whatever its value. */
	if (fixup->reloc_type == TOY_RELOC_RELKEEP)
		return 1;

	/* The other types are signed when they are PC-relative and either when absolute. */
	signed_only = 0;
	switch (fixup->reloc_type) {
	case TOY_RELOC_REL32:
	case TOY_RELOC_REL8:
	case TOY_RELOC_PC32:
	case TOY_RELOC_PC64:
		signed_only = 1;
		break;

	case TOY_RELOC_ABS8:
	case TOY_RELOC_ABS32:
	case TOY_RELOC_KEEP:
	case TOY_RELOC_DATA8:
	case TOY_RELOC_DATA16:
	case TOY_RELOC_DATA32:
	case TOY_RELOC_DATA64:
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "toy fixup of an unknown type");
		break;
	}

	/* Refuses a value that does not fit the field. */
	bits = fixup->size * 8;
	if (bits < 64) {
		minimum = -((int64_t)1 << (bits - 1));
		maximum = ((int64_t)1 << bits) - 1;
		if (signed_only)
			maximum = ((int64_t)1 << (bits - 1)) - 1;
		if (value < minimum || value > maximum) {
			zc_error(as_diag(ctx), as_location(ctx), "value %ld does not fit in %u bytes", (long)value, fixup->size);
			return -1;
		}
	}

	/* Writes the value least significant byte first. */
	zc_put_le(place, (uint64_t)value, fixup->size);

	/* Succeeded: the field is written. */
	return 0;
}

/* Knows one modifier, TOY. */
static unsigned
toy_modifier(
	const char *name)
{
	int different;

	/* The one name the toy target knows. */
	different = strcmp(name, "TOY");
	if (different == 0)
		return TOY_MODIFIER;

	/* Any other name is no modifier here. */
	return 0;
}

/* Handles .toyflag and .toystate. */
static int
toy_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	struct as_expr value_expr;
	struct as_expr slot_expr;
	unsigned char byte;
	int64_t slot;
	int64_t total;
	int different;
	int accepted;
	int at_end;
	int flag_value;
	int status;

	/* .toyflag [value] sets flag bit 1 (to 1 unless a value says 0) and writes the flag as a byte. */
	different = strcmp(name, "toyflag");
	if (different == 0) {
		value_expr.value = 1;
		at_end = as_lex_at_end(lex);
		if (!at_end) {
			status = as_parse_expr(ctx, lex, &value_expr);
			if (status != 0)
				return -1;
		}
		flag_value = 0;
		if (value_expr.value != 0)
			flag_value = 1;
		as_set_flag(ctx, 1, flag_value);
		byte = (unsigned char)as_get_flag(ctx, 1);
		as_emit_bytes(ctx, &byte, 1);
		return 1;
	}

	/* .toystate value [, slot] adds the value to a state slot (0 unless named) and writes the slot's low byte. */
	different = strcmp(name, "toystate");
	if (different == 0) {
		status = as_parse_expr(ctx, lex, &value_expr);
		if (status != 0)
			return -1;
		slot = 0;
		accepted = as_lex_accept(lex, ',');
		if (accepted) {
			status = as_parse_expr(ctx, lex, &slot_expr);
			if (status != 0)
				return -1;
			slot = slot_expr.value;
		}
		total = as_get_state(ctx, (unsigned)slot) + value_expr.value;
		as_set_state(ctx, (unsigned)slot, total);
		byte = (unsigned char)total;
		as_emit_bytes(ctx, &byte, 1);
		return 1;
	}

	/* .toyconst value writes what the core made of the value: 0 for a symbol, 1 for a constant, 2 for a distance between labels, then its low byte. */
	different = strcmp(name, "toyconst");
	if (different == 0) {
		status = as_parse_expr(ctx, lex, &value_expr);
		if (status != 0)
			return -1;
		byte = 0;
		if (value_expr.is_constant)
			byte = 1;
		if (value_expr.is_constant && value_expr.layout_constant)
			byte = 2;
		as_emit_bytes(ctx, &byte, 1);
		byte = (unsigned char)value_expr.value;
		as_emit_bytes(ctx, &byte, 1);
		return 1;
	}

	/* Any other directive is not the toy target's. */
	return 0;
}

/* Returns 110 to 115. */
static uint32_t
toy_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	/* No relocation exists for a data value with a modifier. */
	if (modifier != 0)
		return 0;

	/* A PC-relative data value is 4 or 8 bytes. */
	if (pc_relative) {
		if (size == 4)
			return TOY_RELOC_PC32;
		if (size == 8)
			return TOY_RELOC_PC64;
		return 0;
	}

	/* An absolute data value is 1, 2, 4 or 8 bytes. */
	if (size == 1)
		return TOY_RELOC_DATA8;
	if (size == 2)
		return TOY_RELOC_DATA16;
	if (size == 4)
		return TOY_RELOC_DATA32;
	if (size == 8)
		return TOY_RELOC_DATA64;

	/* Any other size has no relocation. */
	return 0;
}

/* Fills code padding with 0xCC. */
static int
toy_fill_code(
	unsigned char *out,
	size_t size)
{
	/* Every padding byte is the same one-byte no-op of the toy target. */
	memset(out, 0xcc, size);

	/* Succeeded: any size can be filled. */
	return 0;
}

/* Fills code padding with 0xDD: the padding of the table with passes. */
static int
toy_fill_code_at(
	struct as_ctx *ctx,
	unsigned char *out,
	size_t size)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* Every padding byte is the same one-byte no-op of this table. */
	memset(out, 0xdd, size);

	/* Succeeded: any size can be filled. */
	return 0;
}
