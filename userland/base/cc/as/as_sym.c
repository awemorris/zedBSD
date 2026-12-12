/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Expressions, symbols and fixups of the assembler.
 *
 * An expression reduces to a constant, a symbol plus a constant, or the
 * difference of two symbols in one section.  At the end of the source the
 * fixups that resolved inside the object are patched (the target decides
 * which it keeps as relocations), the others become relocations against a
 * global symbol or the section symbol of a local one, and the symbol table
 * is written with the locals first.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"

ZC_STUB_STATIC static int as_parse_or(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
ZC_STUB_STATIC static int as_parse_xor(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
ZC_STUB_STATIC static int as_parse_and(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
ZC_STUB_STATIC static int as_parse_shift(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
ZC_STUB_STATIC static int as_parse_add(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
ZC_STUB_STATIC static int as_parse_mul(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
ZC_STUB_STATIC static int as_parse_unary(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
ZC_STUB_STATIC static int as_parse_primary(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
ZC_STUB_STATIC static int as_combine(struct as_ctx *ctx, int op, const struct as_expr *left, const struct as_expr *right, struct as_expr *out);
ZC_STUB_STATIC static int as_eval_final(struct as_ctx *ctx, const struct as_expr *in, struct as_expr *out, const struct zc_loc *loc);
ZC_STUB_STATIC static int as_resolve_equated(struct as_ctx *ctx, uint32_t symbol, uint32_t *target, int64_t *offset, unsigned depth);
ZC_STUB_STATIC static int as_finish_equates(struct as_ctx *ctx);
ZC_STUB_STATIC static int as_finish_sizes(struct as_ctx *ctx);
ZC_STUB_STATIC static void as_emit_symbols(struct as_ctx *ctx);
ZC_STUB_STATIC static uint32_t as_section_symbol(struct as_ctx *ctx, uint32_t section);
ZC_STUB_STATIC static int as_resolve_fixup(struct as_ctx *ctx, const struct as_pending_fixup *pending);
ZC_STUB_STATIC static void as_emit_relocation(struct as_ctx *ctx, uint32_t section, const struct as_fixup *fixup, uint32_t symbol, int64_t addend);
ZC_STUB_STATIC static int as_symbol_is_local_definition(const struct as_symbol *symbol);

/*
 * 0, or -1 after a diagnostic.
 */
int
as_parse_expr(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *expr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(expr);

	ZC_STUB();
	return -1;
}

/*
 * Assembler symbol id (>= 1), created undefined when new.
 */
uint32_t
as_symbol_lookup(
	struct as_ctx *ctx,
	const char *name,
	size_t length)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return 0;
}

/*
 * Defines at the current location; -1 when already defined.
 */
int
as_symbol_define_here(
	struct as_ctx *ctx,
	uint32_t symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Finishes an assembly: resolves every fixup, .size and .set, and writes the symbols and relocations into the object: 0, or -1 after diagnostics.
 */
int
as_finish(
	struct as_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return -1;
}

/* Parses or := xor ( '. */
ZC_STUB_STATIC static int
as_parse_or(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/* Parses xor := and ( '^' and )*. */
ZC_STUB_STATIC static int
as_parse_xor(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/* Parses and := shift ( '&' shift )*. */
ZC_STUB_STATIC static int
as_parse_and(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/* Parses shift := add ( ( '<<'. */
ZC_STUB_STATIC static int
as_parse_shift(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/* Parses add := mul ( ( '+'. */
ZC_STUB_STATIC static int
as_parse_add(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/* Parses mul := unary ( ( '*'. */
ZC_STUB_STATIC static int
as_parse_mul(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/* Parses a unary operator and its operand. */
ZC_STUB_STATIC static int
as_parse_unary(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/* Parses a number, label reference, name with modifier, '.' or a parenthesized expression. */
ZC_STUB_STATIC static int
as_parse_primary(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/* Combines two operands by an operator, diagnosing what does not reduce. */
ZC_STUB_STATIC static int
as_combine(
	struct as_ctx *ctx,
	int op,
	const struct as_expr *left,
	const struct as_expr *right,
	struct as_expr *out)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return 0;
}

/* Evaluates an expression at the end, when every symbol is known. */
ZC_STUB_STATIC static int
as_eval_final(
	struct as_ctx *ctx,
	const struct as_expr *in,
	struct as_expr *out,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(in);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return 0;
}

/* Follows .set chains to a symbol and offset, refusing cycles. */
ZC_STUB_STATIC static int
as_resolve_equated(
	struct as_ctx *ctx,
	uint32_t symbol,
	uint32_t *target,
	int64_t *offset,
	unsigned depth)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(depth);

	ZC_STUB();
	return 0;
}

/* Resolves every .set symbol. */
ZC_STUB_STATIC static int
as_finish_equates(
	struct as_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Evaluates every .size expression. */
ZC_STUB_STATIC static int
as_finish_sizes(
	struct as_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Writes the symbols into the object, locals first. */
ZC_STUB_STATIC static void
as_emit_symbols(
	struct as_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Returns the section symbol of an object section, creating it. */
ZC_STUB_STATIC static uint32_t
as_section_symbol(
	struct as_ctx *ctx,
	uint32_t section)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(section);

	ZC_STUB();
	return 0;
}

/* Patches a fixup that resolved inside the object, or makes it a relocation. */
ZC_STUB_STATIC static int
as_resolve_fixup(
	struct as_ctx *ctx,
	const struct as_pending_fixup *pending)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(pending);

	ZC_STUB();
	return 0;
}

/* Adds one relocation to the object. */
ZC_STUB_STATIC static void
as_emit_relocation(
	struct as_ctx *ctx,
	uint32_t section,
	const struct as_fixup *fixup,
	uint32_t symbol,
	int64_t addend)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(section);
	ZC_UNUSED_PARAMETER(fixup);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(addend);

	ZC_STUB();
}

/* Tells whether a symbol is a local definition that fixups may resolve against. */
ZC_STUB_STATIC static int
as_symbol_is_local_definition(
	const struct as_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}
