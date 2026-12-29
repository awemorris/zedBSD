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

/* The most equated symbols a chain of .set definitions may pass through. */
#define AS_EQUATE_DEPTH_MAX 16U

/* The most one expression may nest an unary operator inside another. */
#define AS_UNARY_DEPTH_MAX 256U

/* A binary operator level of the expression grammar: reads one operand of the level below. */
typedef int (*as_operand_parser)(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);

/* The punctuators of the "||" level, the weakest binding level of the grammar. */
static const int as_operators_logical_or[] = { AS_PUNCT_LOR };

/* The punctuators of the "&&" level. */
static const int as_operators_logical_and[] = { AS_PUNCT_LAND };

/* The punctuators of the comparison level. */
static const int as_operators_compare[] = { AS_PUNCT_EQ, AS_PUNCT_NE, AS_PUNCT_LE, AS_PUNCT_GE, '<', '>' };

/* The punctuators of the additive level. */
static const int as_operators_add[] = { '+', '-' };

/*
 * The punctuators of the bitwise level.  As in the GNU assembler and LLVM,
 * and unlike C, the four bind equally and more strongly than "+" and "-";
 * "!" between two operands is "or not".
 */
static const int as_operators_bitwise[] = { '|', '&', '^', '!' };

/*
 * The punctuators of the multiplicative level, the strongest binary level.
 * The shifts bind as strongly as "*", as in the GNU assembler and LLVM.
 */
static const int as_operators_mul[] = { '*', '/', '%', AS_PUNCT_SHL, AS_PUNCT_SHR };

static struct as_symbol *as_symbol_get(const struct as_ctx *ctx, uint32_t id);
static void as_expr_constant(struct as_expr *out, int64_t value);
static void as_error_complex(struct as_ctx *ctx);
static int as_compare(int op, int64_t left, int64_t right);
static int as_parse_logical_or(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
static int as_parse_logical_and(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
static int as_parse_compare(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
static int as_parse_chain(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out, as_operand_parser lower, const int *operators, size_t count);
static int as_parse_unary_depth(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out, unsigned depth);
static int as_parse_name(struct as_ctx *ctx, struct as_lexer *lex, const struct as_token *token, struct as_expr *out);
static int as_parse_local_ref(struct as_ctx *ctx, const struct as_token *token, struct as_expr *out);
static uint32_t as_numeric_instance(struct as_ctx *ctx, uint64_t number, uint32_t index);
static uint32_t as_numeric_count(const struct as_ctx *ctx, uint64_t number);
static int as_combine_constants(struct as_ctx *ctx, int op, int64_t left, int64_t right, struct as_expr *out);
static int as_eval_depth(struct as_ctx *ctx, const struct as_expr *in, struct as_expr *out, const struct zc_loc *loc, unsigned depth);
static int as_parse_add(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
static int as_parse_bitwise(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
static int as_parse_mul(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
static int as_parse_unary(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
static int as_parse_primary(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *out);
static int as_combine(struct as_ctx *ctx, int op, const struct as_expr *left, const struct as_expr *right, struct as_expr *out);
static void as_fold_layout_difference(const struct as_ctx *ctx, const struct as_expr *left, const struct as_expr *right, struct as_expr *result);
static int as_eval_final(struct as_ctx *ctx, const struct as_expr *in, struct as_expr *out, const struct zc_loc *loc);
static int as_resolve_equated(struct as_ctx *ctx, uint32_t symbol, uint32_t *target, int64_t *offset, unsigned depth);
static int as_finish_equates(struct as_ctx *ctx);
static int as_finish_sizes(struct as_ctx *ctx);
static void as_place_signatures(struct as_ctx *ctx);
static void as_finish_groups(struct as_ctx *ctx);
static void as_emit_symbols(struct as_ctx *ctx);
static void as_emit_one_symbol(struct as_ctx *ctx, struct as_symbol *symbol, unsigned binding);
static uint32_t as_section_symbol(struct as_ctx *ctx, uint32_t section);
static int as_resolve_fixup(struct as_ctx *ctx, const struct as_pending_fixup *pending);
static int as_write_data_constant(struct as_ctx *ctx, const struct as_pending_fixup *pending, unsigned char *place, int64_t value);
static void as_relocate_symbol(struct as_ctx *ctx, uint32_t section, const struct as_fixup *fixup, const struct as_symbol *symbol, int64_t addend);
static void as_emit_relocation(struct as_ctx *ctx, uint32_t section, const struct as_fixup *fixup, uint32_t symbol, int64_t addend);
static int as_symbol_is_local_definition(const struct as_symbol *symbol);
static void as_relax_link(struct as_ctx *ctx);
static int as_relax_fits(struct as_ctx *ctx, const struct as_relax_seen *seen);
static int64_t as_relax_stretch(const struct as_ctx *ctx, const struct as_relax_seen *seen, int64_t target);
static int as_symbol_needs_name(const struct as_ctx *ctx, const struct as_symbol *symbol);
static int as_symbol_in_section_with(const struct as_ctx *ctx, const struct as_symbol *symbol, uint64_t flag);
static int as_symbol_has_local_entry(const struct as_ctx *ctx, const struct as_symbol *symbol);
static int as_fixup_keeps_local_entry(const struct as_ctx *ctx, const struct as_fixup *fixup, const struct as_symbol *symbol);

/*
 * 0, or -1 after a diagnostic.
 */
int
as_parse_expr(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *expr)
{
	struct as_expr value;
	int status;

	/* Reads the whole expression, starting from the weakest operator. */
	status = as_parse_logical_or(ctx, lex, &value);
	if (status != 0)
		return -1;

	/* Succeeded: hands the value to the caller. */
	*expr = value;
	return 0;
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
	struct as_symbol *symbol;
	const char *interned;
	void *found;
	uint32_t id;

	/* Looks for the symbol under the one interned copy of its spelling. */
	interned = zc_intern_text(&ctx->names, name, length);
	found = zc_hash_get(&ctx->symbol_index, interned, length);
	if (found != NULL)
		return (uint32_t)(size_t)found;

	/* Makes a new symbol: undefined, local, with no type and the default visibility (all zero). */
	symbol = zc_vec_push(&ctx->symbols);
	id = (uint32_t)ctx->symbols.count;
	symbol->name = interned;
	symbol->section = ZC_OBJ_UNDEF;
	symbol->binding = ZC_STB_LOCAL;
	symbol->type = ZC_STT_NOTYPE;
	symbol->visibility = ZC_STV_DEFAULT;
	symbol->defined_at = ctx->loc;

	/* A name starting with ".L" is the assembler's own: it never reaches the symbol table. */
	if (length >= 2) {
		if (interned[0] == '.' && interned[1] == 'L')
			symbol->temporary = 1;
	}

	/* Records the symbol under its name. */
	zc_hash_put(&ctx->symbol_index, interned, length, (void *)(size_t)id);

	/* Succeeded: the id of the new symbol. */
	return id;
}

/*
 * Defines at the current location; -1 when already defined.
 */
int
as_symbol_define_here(
	struct as_ctx *ctx,
	uint32_t symbol)
{
	struct as_symbol *entry;

	entry = as_symbol_get(ctx, symbol);

	/* Refuses a second definition and points at the first. */
	if (entry->defined) {
		zc_error(ctx->diag, &ctx->loc, "symbol '%s' is already defined", entry->name);
		zc_note(ctx->diag, &entry->defined_at, "the first definition is here");
		return -1;
	}

	/* Defines the symbol at the current offset of the current section. */
	entry->defined = 1;
	entry->section = ctx->current;
	entry->value = as_offset(ctx);
	entry->varying_before = as_varying_count(ctx, ctx->current);
	entry->defined_at = ctx->loc;

	/* Succeeded: the symbol is a label here. */
	return 0;
}

/*
 * Gives the symbol the value of .set, .equ or =; -1 when it cannot be set.
 */
int
as_symbol_assign(
	struct as_ctx *ctx,
	uint32_t symbol,
	const struct as_expr *expr)
{
	struct as_symbol *entry;
	int late_use;

	entry = as_symbol_get(ctx, symbol);

	/* A label or a common symbol has a place, which a value cannot replace. */
	if (entry->defined && !entry->assigned) {
		zc_error(ctx->diag, &ctx->loc, "symbol '%s' is already defined", entry->name);
		zc_note(ctx->diag, &entry->defined_at, "the first definition is here");
		return -1;
	}

	/* A use that is worked out at the end would see the new value in place of the old one. */
	late_use = entry->used_before_set;
	if (entry->equated && entry->referenced)
		late_use = 1;
	if (entry->defined && late_use) {
		zc_error(ctx->diag, &ctx->loc, "symbol '%s' is used where its value is worked out at the end, and cannot be set again", entry->name);
		zc_note(ctx->diag, &entry->defined_at, "the value is set here");
		return -1;
	}

	/* Remembers whether a use came before the first value, which only the end can resolve. */
	if (!entry->defined)
		entry->used_before_set = entry->referenced;

	/* A constant value becomes an absolute symbol at once; the uses after an old one have folded it. */
	entry->defined = 1;
	entry->assigned = 1;
	entry->section = ZC_OBJ_ABS;
	entry->defined_at = ctx->loc;
	if (expr->is_constant) {
		entry->equated = 0;
		entry->value = (uint64_t)expr->value;
		entry->layout_constant = expr->layout_constant;
		entry->layout_varies = expr->layout_varies;
		return 0;
	}

	/* A value with symbols in it is worked out at the end, when the symbols have places. */
	entry->equated = 1;
	entry->equ_expr = *expr;
	entry->value = 0;
	entry->layout_constant = 0;
	entry->layout_varies = 0;

	/* Succeeded: the symbol is set. */
	return 0;
}

/*
 * Finishes an assembly: resolves every fixup, .size and .set, and writes
 * the symbols and relocations into the object: 0, or -1 after diagnostics.
 */
int
as_finish(
	struct as_ctx *ctx)
{
	const struct as_pending_fixup *pending;
	const struct as_symbol *symbol;
	unsigned long errors_before;
	size_t index;

	errors_before = ctx->diag->error_count;

	/* Gives every symbol made by .set or "=" its section and value. */
	as_finish_equates(ctx);

	/* Reports every local label that was used and never defined. */
	for (index = 0;
	     index < ctx->symbols.count;
	     index++) {
		symbol = zc_vec_at(&ctx->symbols, index);
		if (!symbol->temporary)
			continue;
		if (symbol->defined)
			continue;
		if (!symbol->referenced)
			continue;
		zc_error(ctx->diag, &symbol->defined_at, "undefined local label '%s'", symbol->name);
	}

	/* Evaluates the .size expressions, which may need the equated symbols. */
	as_finish_sizes(ctx);

	/* Gives the signatures that are nothing but the name of a group a place. */
	as_place_signatures(ctx);

	/* Writes the symbols into the object in their fixed order. */
	as_emit_symbols(ctx);

	/* Points each group at the object's symbol that is its signature. */
	as_finish_groups(ctx);

	/* Resolves the fixups in the order they were written. */
	for (index = 0;
	     index < ctx->fixups.count;
	     index++) {
		pending = zc_vec_at(&ctx->fixups, index);
		as_resolve_fixup(ctx, pending);
	}

	/* Reports that the assembly went wrong. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the object is complete. */
	return 0;
}

/*
 * Ends a trial pass of a CPU with may_relax.
 */
void
as_relax_check(
	struct as_ctx *ctx)
{
	struct as_relax_state *state;
	struct as_relax_item_state *item;
	struct as_relax_seen *seen;
	size_t count;
	size_t limit;
	size_t index;
	int pass_failed;
	int grew;
	int fits;

	state = ctx->relax;
	if (state == NULL)
		zc_internal_error(__FILE__, __LINE__, "relax check without relax state");

	/* A pass that met errors may have skipped the items of the statements that failed. */
	pass_failed = (ctx->diag->error_count != ctx->errors_before);
	if (pass_failed)
		state->had_errors = 1;

	/* Every pass asks for the same items in the same order, so a different number is a bug of the CPU's encoder. */
	count = ctx->relax_seen.count;
	if (state->items_known && count != state->items.count && !state->had_errors)
		zc_internal_error(__FILE__, __LINE__, "the number of relax items changed between passes");
	state->items_known = 1;

	/* After the first error of the pass the numbering of the items is not to be trusted: those are left to the next pass. */
	limit = count;
	if (ctx->relax_error_seen)
		limit = ctx->relax_error_cursor;
	if (limit > state->items.count)
		limit = state->items.count;

	/* Each question learns its neighbours of the same section, whose bytes lie between a branch and its target. */
	as_relax_link(ctx);

	/*
	 * Makes long every short item that does not reach in this pass's layout,
	 * grown by the branches made long so far; an item once long stays long.
	 * A branch made long can push another one out of reach, so the sweep
	 * repeats until none grows.  Alignment padding is taken as the pass laid
	 * it out; the growth may shorten it or lengthen it, so an item may be
	 * found short here that no longer reaches, which the next pass finds in
	 * its own layout.
	 */
	do {
		grew = 0;
		for (index = 0;
		     index < limit;
		     index++) {
			item = zc_vec_at(&state->items, index);
			if (item->long_form)
				continue;
			seen = zc_vec_at(&ctx->relax_seen, index);
			fits = as_relax_fits(ctx, seen);
			if (fits)
				continue;

			item->long_form = 1;
			state->changed = 1;

			/* The bytes it gains move the branches and targets after it, which another sweep looks at. */
			if (seen->request.long_length > seen->request.short_length) {
				seen->growth = seen->request.long_length - seen->request.short_length;
				grew = 1;
			}
		}
	} while (grew != 0);
}

/* Links every question of the pass with the one before and after it in its section, and forgets the growth. */
static void
as_relax_link(
	struct as_ctx *ctx)
{
	struct as_relax_seen *seen;
	struct as_relax_seen *earlier;
	size_t *latest;
	size_t sections;
	size_t index;

	/* Finds how many sections the questions span. */
	sections = 0;
	for (index = 0;
	     index < ctx->relax_seen.count;
	     index++) {
		seen = zc_vec_at(&ctx->relax_seen, index);
		if ((size_t)seen->section >= sections)
			sections = (size_t)seen->section + 1;
	}

	/* latest[s] is 1 + the index of the last question of section s so far; a section's questions come in the order of their places. */
	latest = zc_xcalloc(sections + 1, sizeof(*latest));
	for (index = 0;
	     index < ctx->relax_seen.count;
	     index++) {
		seen = zc_vec_at(&ctx->relax_seen, index);
		seen->growth = 0;
		seen->next = 0;
		seen->previous = latest[seen->section];
		if (seen->previous != 0) {
			earlier = zc_vec_at(&ctx->relax_seen, seen->previous - 1);
			earlier->next = index + 1;
		}

		latest[seen->section] = index + 1;
	}

	free(latest);
}

/* Tells whether the short form of one relax item reaches in the layout of the pass that is ending. */
static int
as_relax_fits(
	struct as_ctx *ctx,
	const struct as_relax_seen *seen)
{
	struct as_expr value;
	const struct as_symbol *symbol;
	unsigned long errors_before;
	int64_t target;
	int64_t delta;
	int local_definition;
	int status;

	/* Works the expression out as it will be at the end; one that cannot be worked out is not short. */
	errors_before = ctx->diag->error_count;
	status = as_eval_final(ctx, &seen->request.expr, &value, &seen->loc);
	ctx->diag->error_count = errors_before;
	if (status != 0)
		return 0;

	/* An immediate is short when it ends up a constant that fits a signed byte. */
	if (seen->request.kind == AS_RELAX_IMM8) {
		if (value.symbol != 0 || value.minus_symbol != 0 || value.modifier != 0)
			return 0;
		if (value.value < -128 || value.value > 127)
			return 0;
		return 1;
	}

	/* A branch is short only to a label of this section that cannot be replaced at link time, and near enough. */
	if (seen->request.kind != AS_RELAX_BRANCH8)
		zc_internal_error(__FILE__, __LINE__, "bad kind of relax item");
	if (value.symbol == 0 || value.minus_symbol != 0 || value.modifier != 0)
		return 0;
	symbol = as_symbol_get(ctx, value.symbol);
	if (!symbol->defined || symbol->section != seen->section)
		return 0;
	local_definition = as_symbol_is_local_definition(symbol);
	if (!local_definition)
		return 0;

	/* The distance is counted from the end of the short form. */
	target = (int64_t)(symbol->value + (uint64_t)value.value);
	delta = target - (int64_t)(seen->start + seen->request.short_length);
	if (delta < -128 || delta > 127)
		return 0;

	/* The branches made long in this check between the two move them apart. */
	if (target > (int64_t)seen->start)
		delta += as_relax_stretch(ctx, seen, target);
	else
		delta -= as_relax_stretch(ctx, seen, target);

	if (delta < -128 || delta > 127)
		return 0;

	/* Succeeded: the short form reaches. */
	return 1;
}

/*
 * Returns the bytes that the questions made long in this check add between a
 * branch and its target: those after the branch and before a target ahead of
 * it, or those from a target behind it up to the branch.
 */
static int64_t
as_relax_stretch(
	const struct as_ctx *ctx,
	const struct as_relax_seen *seen,
	int64_t target)
{
	const struct as_relax_seen *other;
	int64_t stretch;
	size_t link;

	stretch = 0;

	/* Forward: an instruction that begins at the target does not move it away. */
	if (target > (int64_t)seen->start) {
		link = seen->next;
		while (link != 0) {
			other = zc_vec_at(&ctx->relax_seen, link - 1);
			if ((int64_t)other->start >= target)
				break;

			stretch += other->growth;
			link = other->next;
		}

		/* Succeeded: the growth in front of the target. */
		return stretch;
	}

	/* Backward: an instruction that begins at the target lies after the label. */
	link = seen->previous;
	while (link != 0) {
		other = zc_vec_at(&ctx->relax_seen, link - 1);
		if ((int64_t)other->start < target)
			break;

		stretch += other->growth;
		link = other->previous;
	}

	/* Succeeded: the growth between the target and the branch. */
	return stretch;
}

/* Returns the symbol with the given id (from 1). */
static struct as_symbol *
as_symbol_get(
	const struct as_ctx *ctx,
	uint32_t id)
{
	/* A zero or too large id is a bug of the caller, not of the input. */
	if (id == 0 || id > ctx->symbols.count)
		zc_internal_error(__FILE__, __LINE__, "bad assembler symbol id");

	/* Succeeded: the symbol. */
	return zc_vec_at(&ctx->symbols, id - 1);
}

/* Makes out a constant. */
static void
as_expr_constant(
	struct as_expr *out,
	int64_t value)
{
	/* Clears the symbols and the modifier, so that only the value is left. */
	out->symbol = 0;
	out->minus_symbol = 0;
	out->value = value;
	out->is_constant = 1;
	out->modifier = 0;
	out->layout_constant = 0;
	out->layout_varies = 0;
}

/* Reports an expression that is not "symbol plus constant" or "symbol minus symbol". */
static void
as_error_complex(
	struct as_ctx *ctx)
{
	/* The assembler can express only those forms in a relocation. */
	zc_error(ctx->diag, &ctx->loc, "expression is too complex");
}

/* Reads "operand (operator operand)*" for one level of binary operators, folding left to right. */
static int
as_parse_chain(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out,
	as_operand_parser lower,
	const int *operators,
	size_t count)
{
	struct as_expr left;
	struct as_expr right;
	struct as_expr combined;
	size_t index;
	int matched;
	int accepted;
	int status;

	/* Reads the first operand from the level below. */
	status = lower(ctx, lex, &left);
	if (status != 0)
		return -1;

	/* Folds each "operator operand" into the value so far. */
	while (1) {
		/* Finds which operator of this level comes next, if any. */
		matched = 0;
		for (index = 0;
		     index < count;
		     index++) {
			accepted = as_lex_accept(lex, operators[index]);
			if (accepted) {
				matched = operators[index];
				break;
			}
		}

		/* The level ends where no operator of it follows. */
		if (matched == 0)
			break;

		/* Reads the right operand and combines. */
		status = lower(ctx, lex, &right);
		if (status != 0)
			return -1;
		status = as_combine(ctx, matched, &left, &right, &combined);
		if (status != 0)
			return -1;
		left = combined;
	}

	/* Succeeded: the value of the whole chain. */
	*out = left;
	return 0;
}

/* Reads the "||" level, which is the whole of an expression. */
static int
as_parse_logical_or(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	int status;

	/* Reads "&&" expressions joined by "||". */
	status = as_parse_chain(ctx, lex, out, as_parse_logical_and, as_operators_logical_or, ZC_COUNTOF(as_operators_logical_or));
	if (status != 0)
		return -1;

	/* Succeeded: the value of the level. */
	return 0;
}

/* Reads the "&&" level. */
static int
as_parse_logical_and(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	int status;

	/* Reads comparisons joined by "&&". */
	status = as_parse_chain(ctx, lex, out, as_parse_compare, as_operators_logical_and, ZC_COUNTOF(as_operators_logical_and));
	if (status != 0)
		return -1;

	/* Succeeded: the value of the level. */
	return 0;
}

/* Reads the comparison level. */
static int
as_parse_compare(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	int status;

	/* Reads additive expressions joined by comparisons. */
	status = as_parse_chain(ctx, lex, out, as_parse_add, as_operators_compare, ZC_COUNTOF(as_operators_compare));
	if (status != 0)
		return -1;

	/* Succeeded: the value of the level. */
	return 0;
}

/* Reads the "+" and "-" level. */
static int
as_parse_add(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	int status;

	/* Reads bitwise expressions joined by "+" and "-". */
	status = as_parse_chain(ctx, lex, out, as_parse_bitwise, as_operators_add, ZC_COUNTOF(as_operators_add));
	if (status != 0)
		return -1;

	/* Succeeded: the value of the level. */
	return 0;
}

/* Reads the "|", "&", "^" and binary "!" level. */
static int
as_parse_bitwise(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	int status;

	/* Reads multiplicative expressions joined by "|", "&", "^" and "!". */
	status = as_parse_chain(ctx, lex, out, as_parse_mul, as_operators_bitwise, ZC_COUNTOF(as_operators_bitwise));
	if (status != 0)
		return -1;

	/* Succeeded: the value of the level. */
	return 0;
}

/* Reads the "*", "/", "%", "<<" and ">>" level. */
static int
as_parse_mul(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	int status;

	/* Reads unary expressions joined by "*", "/", "%" and the shifts. */
	status = as_parse_chain(ctx, lex, out, as_parse_unary, as_operators_mul, ZC_COUNTOF(as_operators_mul));
	if (status != 0)
		return -1;

	/* Succeeded: the value of the level. */
	return 0;
}

/* Reads a unary expression. */
static int
as_parse_unary(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	int status;

	/* Starts counting how deeply unary operators nest. */
	status = as_parse_unary_depth(ctx, lex, out, 0);
	if (status != 0)
		return -1;

	/* Succeeded: the value of the unary expression. */
	return 0;
}

/* Reads "(- + ~ !) unary" or a primary, refusing operators nested absurdly deep. */
static int
as_parse_unary_depth(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out,
	unsigned depth)
{
	struct as_token token;
	struct as_expr operand;
	int operator_char;
	int status;
	int is_operator;

	/* Looks at the next token to see whether a unary operator starts the expression. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	is_operator = 0;
	operator_char = token.punct;
	if (token.kind == AS_TOK_PUNCT) {
		if (operator_char == '-' || operator_char == '+')
			is_operator = 1;
		if (operator_char == '~' || operator_char == '!')
			is_operator = 1;
	}

	/* Without an operator the expression is a primary. */
	if (!is_operator) {
		status = as_parse_primary(ctx, lex, out);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Refuses an input that nests operators so deep that the recursion would be a danger. */
	if (depth >= AS_UNARY_DEPTH_MAX || ctx->expr_depth >= AS_UNARY_DEPTH_MAX) {
		zc_error(ctx->diag, &ctx->loc, "expression is nested too deeply");
		return -1;
	}

	/* Consumes the operator, which the peek above found, and reads its operand; the operators count with the parentheses open around them. */
	as_lex_accept(lex, operator_char);
	ctx->expr_depth++;
	status = as_parse_unary_depth(ctx, lex, &operand, depth + 1);
	ctx->expr_depth--;
	if (status != 0)
		return -1;

	/* A plus sign leaves its operand alone, whatever it is. */
	if (operator_char == '+') {
		*out = operand;
		return 0;
	}

	/* The other operators work on constants only. */
	if (!operand.is_constant) {
		as_error_complex(ctx);
		return -1;
	}

	/* Applies the operator in 64-bit two's complement. */
	if (operator_char == '-') {
		as_expr_constant(out, (int64_t)((uint64_t)0 - (uint64_t)operand.value));
	} else if (operator_char == '~') {
		as_expr_constant(out, (int64_t)(~(uint64_t)operand.value));
	} else {
		as_expr_constant(out, operand.value == 0);
	}

	/* A value worked out from a distance between labels is still one. */
	out->layout_constant = operand.layout_constant;
	out->layout_varies = operand.layout_varies;

	/* Succeeded: the value of the operator applied. */
	return 0;
}

/* Reads a number, a numeric label reference, a name with an optional modifier, "." or a parenthesized expression. */
static int
as_parse_primary(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct as_expr *out)
{
	struct as_token token;
	int status;
	int closed;

	/* Reads the first token of the primary. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;

	/* A number is a constant. */
	if (token.kind == AS_TOK_NUMBER) {
		as_expr_constant(out, (int64_t)token.number);
		return 0;
	}

	/* A numeric label reference names the nearest label of that number. */
	if (token.kind == AS_TOK_LOCAL_REF) {
		status = as_parse_local_ref(ctx, &token, out);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A name is a symbol, or "." for the current location. */
	if (token.kind == AS_TOK_NAME) {
		status = as_parse_name(ctx, lex, &token, out);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A parenthesis encloses a whole expression. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '(') {
		/* Refuses an input that nests parentheses so deep that the recursion would be a danger. */
		if (ctx->expr_depth >= AS_UNARY_DEPTH_MAX) {
			zc_error(ctx->diag, &ctx->loc, "expression is nested too deeply");
			return -1;
		}

		ctx->expr_depth++;
		status = as_parse_logical_or(ctx, lex, out);
		ctx->expr_depth--;
		if (status != 0)
			return -1;
		closed = as_lex_accept(lex, ')');
		if (!closed) {
			zc_error(ctx->diag, &ctx->loc, "missing ')' in expression");
			return -1;
		}
		return 0;
	}

	/* Anything else cannot start an operand. */
	zc_error(ctx->diag, &ctx->loc, "expected an expression");
	return -1;
}

/* Reads a symbol name, "." or a name with "@modifier" after a name token. */
static int
as_parse_name(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_token *token,
	struct as_expr *out)
{
	struct as_token modifier_token;
	struct as_symbol *symbol;
	char *modifier_name;
	char dot_name[48];
	uint32_t id;
	unsigned modifier;
	int has_modifier;
	int status;

	/* A single "." is the current location: a fresh temporary label defined here. */
	if (token->length == 1 && token->text[0] == '.') {
		sprintf(dot_name, ".L.dot%lu", (unsigned long)ctx->symbols.count + 1);
		id = as_symbol_lookup(ctx, dot_name, strlen(dot_name));
		status = as_symbol_define_here(ctx, id);
		if (status != 0)
			return -1;
	} else {
		id = as_symbol_lookup(ctx, token->text, token->length);
	}

	/* Marks the symbol used, so that an undefined one is written as an external reference. */
	symbol = as_symbol_get(ctx, id);
	symbol->referenced = 1;

	/* A symbol already set to a constant is that constant, so that arithmetic on it folds at once. */
	if (symbol->defined &&
	    symbol->section == ZC_OBJ_ABS &&
	    !symbol->equated) {
		as_expr_constant(out, (int64_t)symbol->value);
		out->layout_constant = symbol->layout_constant;
		out->layout_varies = symbol->layout_varies;
		return 0;
	}

	/* Reads the value of the symbol: itself plus nothing. */
	as_expr_constant(out, 0);
	out->is_constant = 0;
	out->symbol = id;

	/* A name followed by '@' carries a target modifier such as PLT. */
	has_modifier = as_lex_accept(lex, '@');
	if (!has_modifier)
		return 0;

	/* Reads the modifier's name. */
	status = as_lex_next(lex, &modifier_token);
	if (status != 0)
		return -1;
	if (modifier_token.kind != AS_TOK_NAME) {
		zc_error(ctx->diag, &ctx->loc, "expected a modifier name after '@'");
		return -1;
	}

	/* Asks the target for the modifier's number; 0 means it does not know the name. */
	modifier_name = zc_xstrndup(modifier_token.text, modifier_token.length);
	modifier = ctx->ops->modifier(modifier_name);
	if (modifier == 0)
		zc_error(ctx->diag, &ctx->loc, "unknown modifier '@%s'", modifier_name);
	free(modifier_name);
	if (modifier == 0)
		return -1;

	/* Succeeded: the symbol with its modifier. */
	out->modifier = modifier;
	return 0;
}

/* Resolves "Nb" and "Nf" to the label instance they name. */
static int
as_parse_local_ref(
	struct as_ctx *ctx,
	const struct as_token *token,
	struct as_expr *out)
{
	struct as_symbol *symbol;
	uint32_t count;
	uint32_t id;

	count = as_numeric_count(ctx, token->number);

	/* "Nb" names the last definition so far; with none the reference is an error. */
	if (!token->forward) {
		if (count == 0) {
			zc_error(ctx->diag, &ctx->loc, "no previous definition of local label %lu", (unsigned long)token->number);
			return -1;
		}
		id = as_numeric_instance(ctx, token->number, count - 1);
	} else {
		/* "Nf" names the next definition, which is made as an undefined symbol until it comes. */
		id = as_numeric_instance(ctx, token->number, count);
	}

	/* Marks the label used. */
	symbol = as_symbol_get(ctx, id);
	symbol->referenced = 1;

	/* Succeeded: the instance plus nothing. */
	as_expr_constant(out, 0);
	out->is_constant = 0;
	out->symbol = id;
	return 0;
}

/* Returns the symbol of instance index of numeric label number, creating it undefined when new. */
static uint32_t
as_numeric_instance(
	struct as_ctx *ctx,
	uint64_t number,
	uint32_t index)
{
	char name[96];
	uint32_t id;

	/* The instance is named from the label number and its place in the sequence of definitions. */
	sprintf(name, ".L%lu$%lu", (unsigned long)number, (unsigned long)index);
	id = as_symbol_lookup(ctx, name, strlen(name));

	/* Succeeded: the symbol of the instance. */
	return id;
}

/* Returns how many times numeric label number has been defined so far. */
static uint32_t
as_numeric_count(
	const struct as_ctx *ctx,
	uint64_t number)
{
	const struct as_numeric_label *label;
	size_t index;

	/* Looks for the record of the label number. */
	for (index = 0;
	     index < ctx->numeric_labels.count;
	     index++) {
		label = zc_vec_at(&ctx->numeric_labels, index);
		if (label->number == number)
			return label->count;
	}

	/* A label number never defined has no definitions. */
	return 0;
}

/* Tells whether the comparison op holds between two signed values: 1 or 0. */
static int
as_compare(
	int op,
	int64_t left,
	int64_t right)
{
	if (op == AS_PUNCT_EQ)
		return left == right;
	if (op == AS_PUNCT_NE)
		return left != right;
	if (op == AS_PUNCT_LE)
		return left <= right;
	if (op == AS_PUNCT_GE)
		return left >= right;
	if (op == '<')
		return left < right;

	/* The remaining comparison is '>'. */
	return left > right;
}

/* Combines two constants in 64-bit two's complement: 0, or -1 after a diagnostic. */
static int
as_combine_constants(
	struct as_ctx *ctx,
	int op,
	int64_t left,
	int64_t right,
	struct as_expr *out)
{
	uint64_t unsigned_left;
	uint64_t unsigned_right;
	uint64_t magnitude_left;
	uint64_t magnitude_right;
	uint64_t result;
	int negative;
	int holds;

	unsigned_left = (uint64_t)left;
	unsigned_right = (uint64_t)right;
	result = 0;

	/* Applies the operator; arithmetic is done unsigned so that it wraps. */
	switch (op) {
	case '+':
		result = unsigned_left + unsigned_right;
		break;

	case '-':
		result = unsigned_left - unsigned_right;
		break;

	case '*':
		result = unsigned_left * unsigned_right;
		break;

	case '&':
		result = unsigned_left & unsigned_right;
		break;

	case '|':
		result = unsigned_left | unsigned_right;
		break;

	case '^':
		result = unsigned_left ^ unsigned_right;
		break;

	case '!':
		/* "or not", as in the GNU assembler and LLVM. */
		result = unsigned_left | ~unsigned_right;
		break;

	case '/':
	case '%':
		/* Refuses a division by zero. */
		if (right == 0) {
			zc_error(ctx->diag, &ctx->loc, "division by zero");
			return -1;
		}

		/* Divides the magnitudes, so that the rounding does not depend on the host; the quotient is negative when the signs differ and the remainder takes the sign of the dividend. */
		magnitude_left = unsigned_left;
		if (left < 0)
			magnitude_left = (uint64_t)0 - unsigned_left;
		magnitude_right = unsigned_right;
		if (right < 0)
			magnitude_right = (uint64_t)0 - unsigned_right;
		negative = ((left < 0) != (right < 0));
		if (op == '/') {
			result = magnitude_left / magnitude_right;
			if (negative)
				result = (uint64_t)0 - result;
		} else {
			result = magnitude_left % magnitude_right;
			if (left < 0)
				result = (uint64_t)0 - result;
		}
		break;

	case AS_PUNCT_SHL:
	case AS_PUNCT_SHR:
		/* Refuses a shift count outside 0 to 63. */
		if (right < 0 || right > 63) {
			zc_error(ctx->diag, &ctx->loc, "shift count is out of range");
			return -1;
		}

		/* Both shifts are logical, as in the GNU assembler and LLVM: a right shift brings in zero bits even into a negative value. */
		if (op == AS_PUNCT_SHL)
			result = unsigned_left << unsigned_right;
		else
			result = unsigned_left >> unsigned_right;
		break;

	case AS_PUNCT_EQ:
	case AS_PUNCT_NE:
	case AS_PUNCT_LE:
	case AS_PUNCT_GE:
	case '<':
	case '>':
		/* A comparison is signed, and is -1 when it holds and 0 when it does not, as in other assemblers. */
		holds = as_compare(op, left, right);
		result = 0;
		if (holds)
			result = ~(uint64_t)0;
		break;

	case AS_PUNCT_LAND:
		/* The logical operators are 1 or 0. */
		result = 0;
		if (left != 0 && right != 0)
			result = 1;
		break;

	case AS_PUNCT_LOR:
		result = 0;
		if (left != 0 || right != 0)
			result = 1;
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "bad operator in a constant expression");
		break;
	}

	/* Succeeded: the constant result. */
	as_expr_constant(out, (int64_t)result);
	return 0;
}

/* Combines two operands with a binary operator: 0, or -1 after a diagnostic. */
static int
as_combine(
	struct as_ctx *ctx,
	int op,
	const struct as_expr *left,
	const struct as_expr *right,
	struct as_expr *out)
{
	struct as_expr result;
	int status;

	/* Two constants fold at once, for every operator. */
	if (left->is_constant && right->is_constant) {
		status = as_combine_constants(ctx, op, left->value, right->value, out);
		if (status != 0)
			return -1;

		/* The result depends on the layout when either operand does. */
		if (left->layout_constant || right->layout_constant)
			out->layout_constant = 1;
		if (left->layout_varies || right->layout_varies)
			out->layout_varies = 1;
		return 0;
	}

	/* A symbol can take part only in "+" and "-". */
	if (op != '+' && op != '-') {
		as_error_complex(ctx);
		return -1;
	}

	/* A symbol plus or minus a constant keeps the symbol, its modifier and its difference part. */
	if (right->is_constant) {
		result = *left;
		if (op == '+')
			result.value = (int64_t)((uint64_t)left->value + (uint64_t)right->value);
		else
			result.value = (int64_t)((uint64_t)left->value - (uint64_t)right->value);
		*out = result;
		return 0;
	}

	/* A constant plus a symbol is the symbol plus the constant. */
	if (left->is_constant && op == '+') {
		result = *right;
		result.value = (int64_t)((uint64_t)right->value + (uint64_t)left->value);
		*out = result;
		return 0;
	}

	/* The only operation left on two symbols is a difference of plain symbols. */
	if (left->is_constant || op != '-') {
		as_error_complex(ctx);
		return -1;
	}
	if (left->minus_symbol != 0 || right->minus_symbol != 0) {
		as_error_complex(ctx);
		return -1;
	}
	if (left->modifier != 0 || right->modifier != 0) {
		as_error_complex(ctx);
		return -1;
	}

	/* Keeps "symbol minus symbol plus constant", or folds the difference of a symbol with itself. */
	result.symbol = left->symbol;
	result.minus_symbol = right->symbol;
	result.value = (int64_t)((uint64_t)left->value - (uint64_t)right->value);
	result.is_constant = 0;
	result.modifier = 0;
	result.layout_constant = 0;
	result.layout_varies = 0;
	if (left->symbol == right->symbol) {
		result.symbol = 0;
		result.minus_symbol = 0;
		result.is_constant = 1;
	} else {
		/* Two labels already placed in one section are a known distance apart, so the difference is that constant now. */
		as_fold_layout_difference(ctx, left, right, &result);
	}

	/* Succeeded: the difference. */
	*out = result;
	return 0;
}

/* Turns "left - right" into a layout constant when both labels are already placed in one section; leaves result alone otherwise. */
static void
as_fold_layout_difference(
	const struct as_ctx *ctx,
	const struct as_expr *left,
	const struct as_expr *right,
	struct as_expr *result)
{
	const struct as_symbol *plus;
	const struct as_symbol *minus;

	/* A symbol set to an expression has no place until the end, and an absolute symbol has none at all. */
	plus = as_symbol_get(ctx, left->symbol);
	minus = as_symbol_get(ctx, right->symbol);
	if (!plus->defined || !minus->defined)
		return;
	if (plus->equated || minus->equated)
		return;

	/* Only labels of an ordinary section have a distance. */
	if (plus->section == ZC_OBJ_ABS || plus->section == ZC_OBJ_UNDEF || plus->section == ZC_OBJ_COMMON)
		return;
	if (plus->section != minus->section)
		return;

	/* The distance, with the constants that were added to each label. */
	result->symbol = 0;
	result->minus_symbol = 0;
	result->value = (int64_t)((uint64_t)left->value - (uint64_t)right->value + plus->value - minus->value);
	result->is_constant = 1;
	result->layout_constant = 1;

	/*
	 * On x86_64, labels with no item of varying length between them are the
	 * same distance apart in every pass; i386 code keeps the strict rule,
	 * which its encoder's choices of length rest on.
	 */
	result->layout_varies = 1;
	if (ctx->target->arch == ZC_ARCH_X86_64 && plus->varying_before == minus->varying_before)
		result->layout_varies = 0;
}

/* Evaluates an expression at the end of the source: equated symbols replaced, constants folded, same-section differences folded. */
static int
as_eval_final(
	struct as_ctx *ctx,
	const struct as_expr *in,
	struct as_expr *out,
	const struct zc_loc *loc)
{
	int status;

	/* Starts at depth 0 of a chain of equated symbols. */
	status = as_eval_depth(ctx, in, out, loc, 0);
	if (status != 0)
		return -1;

	/* Succeeded: the evaluated expression. */
	return 0;
}

/* Evaluates an expression that is itself met inside depth equated symbols. */
static int
as_eval_depth(
	struct as_ctx *ctx,
	const struct as_expr *in,
	struct as_expr *out,
	const struct zc_loc *loc,
	unsigned depth)
{
	struct as_expr value;
	const struct as_symbol *plus;
	const struct as_symbol *minus;
	uint32_t target;
	int64_t offset;
	int status;

	value = *in;

	/* Replaces an equated symbol by the symbol and constant it was set to. */
	if (value.symbol != 0) {
		plus = as_symbol_get(ctx, value.symbol);
		if (plus->equated) {
			status = as_resolve_equated(ctx, value.symbol, &target, &offset, depth);
			if (status != 0)
				return -1;
			value.symbol = target;
			value.value = (int64_t)((uint64_t)value.value + (uint64_t)offset);
		}
	}

	/* Does the same for the symbol that is subtracted. */
	if (value.minus_symbol != 0) {
		minus = as_symbol_get(ctx, value.minus_symbol);
		if (minus->equated) {
			status = as_resolve_equated(ctx, value.minus_symbol, &target, &offset, depth);
			if (status != 0)
				return -1;
			value.minus_symbol = target;
			value.value = (int64_t)((uint64_t)value.value - (uint64_t)offset);
		}
	}

	/* Folds a symbol set to a constant into the value. */
	if (value.symbol != 0) {
		plus = as_symbol_get(ctx, value.symbol);
		if (plus->defined &&
		    plus->section == ZC_OBJ_ABS &&
		    !plus->equated) {
			value.value = (int64_t)((uint64_t)value.value + plus->value);
			value.symbol = 0;
		}
	}
	if (value.minus_symbol != 0) {
		minus = as_symbol_get(ctx, value.minus_symbol);
		if (minus->defined &&
		    minus->section == ZC_OBJ_ABS &&
		    !minus->equated) {
			value.value = (int64_t)((uint64_t)value.value - minus->value);
			value.minus_symbol = 0;
		}
	}

	/* A symbol minus itself is nothing. */
	if (value.symbol != 0 && value.symbol == value.minus_symbol) {
		value.symbol = 0;
		value.minus_symbol = 0;
	}

	/* A difference of two labels of one section is a constant: the distance between them. */
	if (value.symbol != 0 && value.minus_symbol != 0) {
		plus = as_symbol_get(ctx, value.symbol);
		minus = as_symbol_get(ctx, value.minus_symbol);
		if (plus->defined &&
		    minus->defined &&
		    plus->section == minus->section &&
		    plus->section != ZC_OBJ_COMMON) {
			value.value = (int64_t)((uint64_t)value.value + plus->value - minus->value);
			value.symbol = 0;
			value.minus_symbol = 0;
		}
	}

	/* A subtracted symbol with nothing to subtract it from has no meaning. */
	if (value.symbol == 0 && value.minus_symbol != 0) {
		zc_error(ctx->diag, loc, "expression is too complex");
		return -1;
	}

	/* Succeeded: the evaluated expression. */
	value.is_constant = 0;
	if (value.symbol == 0)
		value.is_constant = 1;
	*out = value;
	return 0;
}

/* Follows an equated symbol to the symbol it finally names and the constant to add: 0, or -1 after a diagnostic. */
static int
as_resolve_equated(
	struct as_ctx *ctx,
	uint32_t symbol,
	uint32_t *target,
	int64_t *offset,
	unsigned depth)
{
	const struct as_symbol *entry;
	struct as_expr value;
	int status;

	entry = as_symbol_get(ctx, symbol);

	/* A symbol that is not equated is its own end. */
	if (!entry->equated) {
		*target = symbol;
		*offset = 0;
		return 0;
	}

	/* Refuses a chain that is too long, which is how a cycle shows. */
	if (depth >= AS_EQUATE_DEPTH_MAX) {
		zc_error(ctx->diag, &entry->defined_at, "equated symbol cycle at '%s'", entry->name);
		return -1;
	}

	/* Evaluates what the symbol was set to, one level deeper. */
	status = as_eval_depth(ctx, &entry->equ_expr, &value, &entry->defined_at, depth + 1);
	if (status != 0)
		return -1;

	/* A difference that did not fold has no single symbol to name. */
	if (value.minus_symbol != 0) {
		zc_error(ctx->diag, &entry->defined_at, "cannot represent difference of symbols in different sections");
		return -1;
	}

	/* Succeeded: the symbol and the constant. */
	*target = value.symbol;
	*offset = value.value;
	return 0;
}

/* Gives every equated symbol the section and value of what it was set to: 0, or -1 after a diagnostic. */
static int
as_finish_equates(
	struct as_ctx *ctx)
{
	struct as_symbol *symbol;
	const struct as_symbol *named;
	unsigned long errors_before;
	uint32_t target;
	int64_t offset;
	size_t index;
	int status;

	errors_before = ctx->diag->error_count;

	/* Resolves each symbol that was set to an expression with a symbol in it. */
	for (index = 0;
	     index < ctx->symbols.count;
	     index++) {
		symbol = zc_vec_at(&ctx->symbols, index);
		if (!symbol->equated)
			continue;

		/* Follows the chain; a failure was reported, and the symbol becomes the constant 0 so that its users do not add errors. */
		status = as_resolve_equated(ctx, (uint32_t)index + 1, &target, &offset, 0);
		if (status != 0) {
			symbol->equated = 0;
			symbol->section = ZC_OBJ_ABS;
			symbol->value = 0;
			continue;
		}

		/* A chain that ends in a constant makes the symbol an absolute one. */
		if (target == 0) {
			symbol->equated = 0;
			symbol->section = ZC_OBJ_ABS;
			symbol->value = (uint64_t)offset;
			continue;
		}

		/* A chain that ends in a label makes the symbol a second name of that place. */
		named = as_symbol_get(ctx, target);
		if (!named->defined) {
			zc_error(ctx->diag, &symbol->defined_at, "symbol '%s' is equated to the undefined symbol '%s'", symbol->name, named->name);
			symbol->equated = 0;
			symbol->section = ZC_OBJ_ABS;
			symbol->value = 0;
			continue;
		}
		symbol->equated = 0;
		symbol->section = named->section;
		symbol->value = named->value + (uint64_t)offset;
	}

	/* Reports whether any equate failed. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: no symbol is equated any more. */
	return 0;
}

/* Evaluates the .size expressions into the symbols' sizes: 0, or -1 after a diagnostic. */
static int
as_finish_sizes(
	struct as_ctx *ctx)
{
	struct as_symbol *symbol;
	struct as_expr value;
	unsigned long errors_before;
	size_t index;
	int status;

	errors_before = ctx->diag->error_count;

	/* Evaluates the size of every symbol that has one. */
	for (index = 0;
	     index < ctx->symbols.count;
	     index++) {
		symbol = zc_vec_at(&ctx->symbols, index);
		if (!symbol->has_size_expr)
			continue;

		/* Evaluates the expression, which is usually "." minus the symbol. */
		status = as_eval_final(ctx, &symbol->size_expr, &value, &symbol->defined_at);
		if (status != 0)
			continue;

		/* A size must be a constant, and not negative. */
		if (!value.is_constant) {
			zc_error(ctx->diag, &symbol->defined_at, "size of '%s' is not a constant", symbol->name);
			continue;
		}
		if (value.value < 0) {
			zc_error(ctx->diag, &symbol->defined_at, "size of '%s' is negative", symbol->name);
			continue;
		}
		symbol->size = (uint64_t)value.value;
	}

	/* Reports whether any size failed. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: every size is known. */
	return 0;
}

/* Writes the symbols into the object: file, sections, locals, globals and weak ones, then undefined ones. */
static void
as_emit_symbols(
	struct as_ctx *ctx)
{
	struct as_symbol *symbol;
	const struct as_code_map *map;
	const char *map_name;
	size_t index;
	uint32_t section_count;
	uint32_t symbol_index;

	/* Makes room for the section symbols that relocations will name. */
	section_count = (uint32_t)ctx->obj->sections.count;
	ctx->section_symbols = zc_xcalloc(section_count, sizeof(uint32_t));

	/* Writes the file symbol first, when a .file named one. */
	if (ctx->file_symbol != NULL)
		zc_obj_add_symbol(ctx->obj, ctx->file_symbol, ZC_STB_LOCAL, ZC_STT_FILE, ZC_OBJ_ABS, 0, 0);

	/* Writes one nameless section symbol per section, in section order; a group names no place, so it has none. */
	for (index = 1;
	     index < section_count;
	     index++) {
		if (zc_obj_section_at(ctx->obj, (uint32_t)index)->type == ZC_SHT_GROUP)
			continue;
		symbol_index = zc_obj_add_symbol(ctx->obj, "", ZC_STB_LOCAL, ZC_STT_SECTION, (uint32_t)index, 0, 0);
		ctx->section_symbols[index] = symbol_index;
	}

	/* Writes the mapping symbols of the code sections, in the order their regions were written. */
	for (index = 0;
	     index < ctx->code_maps.count;
	     index++) {
		map = zc_vec_at(&ctx->code_maps, index);
		map_name = "$d";
		if (map->is_code != 0)
			map_name = "$x";
		zc_obj_add_symbol(ctx->obj, map_name, ZC_STB_LOCAL, ZC_STT_NOTYPE, map->section, map->offset, 0);
	}

	/* Writes the local symbols, and the temporary ones a relocation needs by name. */
	for (index = 0;
	     index < ctx->symbols.count;
	     index++) {
		symbol = zc_vec_at(&ctx->symbols, index);
		if (!symbol->defined)
			continue;
		if (symbol->equated)
			continue;
		if (symbol->binding != ZC_STB_LOCAL)
			continue;

		/* A temporary label stays out of the table, unless a relocation names it. */
		if (symbol->temporary && !as_symbol_needs_name(ctx, symbol))
			continue;
		as_emit_one_symbol(ctx, symbol, ZC_STB_LOCAL);
	}

	/* Writes the global and weak symbols, defined or declared. */
	for (index = 0;
	     index < ctx->symbols.count;
	     index++) {
		symbol = zc_vec_at(&ctx->symbols, index);
		if (symbol->temporary)
			continue;
		if (symbol->equated)
			continue;
		if (symbol->binding == ZC_STB_LOCAL)
			continue;
		as_emit_one_symbol(ctx, symbol, symbol->binding);
	}

	/* Writes the symbols that were only used, as undefined global ones. */
	for (index = 0;
	     index < ctx->symbols.count;
	     index++) {
		symbol = zc_vec_at(&ctx->symbols, index);
		if (symbol->temporary)
			continue;
		if (symbol->defined)
			continue;
		if (!symbol->referenced)
			continue;
		if (symbol->binding != ZC_STB_LOCAL)
			continue;
		as_emit_one_symbol(ctx, symbol, ZC_STB_GLOBAL);
	}
}

/*
 * Defines each signature that the text neither defines, declares nor uses as a local symbol of its group's section, so
 * that the name of a group asks no other file for a symbol.
 */
static void
as_place_signatures(
	struct as_ctx *ctx)
{
	const struct zc_obj_section *section;
	struct as_symbol *signature;
	size_t index;

	for (index = 1;
	     index < ctx->obj->sections.count;
	     index++) {
		section = zc_obj_section_at(ctx->obj, (uint32_t)index);
		if (section->type != ZC_SHT_GROUP)
			continue;

		/* Any other symbol goes out as it is. */
		signature = zc_vec_at(&ctx->symbols, section->info - 1);
		if (signature->defined ||
		    signature->referenced ||
		    signature->binding != ZC_STB_LOCAL)
			continue;
		signature->defined = 1;
		signature->section = (uint32_t)index;
		signature->value = 0;
	}
}

/* Replaces the assembler's symbol id that a group section holds as its signature by the symbol's index in the object. */
static void
as_finish_groups(
	struct as_ctx *ctx)
{
	struct zc_obj_section *section;
	const struct as_symbol *signature;
	size_t index;

	for (index = 1;
	     index < ctx->obj->sections.count;
	     index++) {
		section = zc_obj_section_at(ctx->obj, (uint32_t)index);
		if (section->type != ZC_SHT_GROUP)
			continue;

		/* A signature that no symbol of the object stands for cannot be written. */
		signature = zc_vec_at(&ctx->symbols, section->info - 1);
		if (signature->obj_index == 0) {
			zc_error(ctx->diag, &signature->defined_at, "the group signature '%s' is not a symbol of the object", signature->name);
			continue;
		}
		section->info = signature->obj_index;
	}
}

/* Writes one symbol into the object and remembers its index. */
static void
as_emit_one_symbol(
	struct as_ctx *ctx,
	struct as_symbol *symbol,
	unsigned binding)
{
	struct zc_obj_symbol *written;
	uint32_t section;
	uint64_t value;
	uint32_t symbol_index;
	unsigned type;
	int in_tls;

	/* An undefined symbol has no section and no value. */
	section = ZC_OBJ_UNDEF;
	value = 0;
	if (symbol->defined) {
		section = symbol->section;
		value = symbol->value;
	}

	/* A symbol defined in an SHF_TLS section always has type STT_TLS, overriding any explicit .type. */
	type = symbol->type;
	in_tls = as_symbol_in_section_with(ctx, symbol, ZC_SHF_TLS);
	if (in_tls != 0 && type != ZC_STT_SECTION)
		type = ZC_STT_TLS;

	/* Adds the symbol and fills in the visibility, which the adder leaves at the default. */
	symbol_index = zc_obj_add_symbol(ctx->obj, symbol->name, binding, type, section, value, symbol->size);
	written = zc_obj_symbol_at(ctx->obj, symbol_index);
	written->visibility = symbol->visibility;
	written->other = symbol->other;

	/* Remembers where the symbol went, for the relocations that name it. */
	symbol->obj_index = symbol_index;
}

/* Returns the index of the section symbol of a section. */
static uint32_t
as_section_symbol(
	struct as_ctx *ctx,
	uint32_t section)
{
	/* A section outside the table is a bug of the caller. */
	if (section >= ctx->obj->sections.count)
		zc_internal_error(__FILE__, __LINE__, "section symbol of a bad section");

	/* Succeeded: the index written by as_emit_symbols. */
	return ctx->section_symbols[section];
}

/* Resolves one fixup into bytes or a relocation: 0, or -1 after a diagnostic. */
static int
as_resolve_fixup(
	struct as_ctx *ctx,
	const struct as_pending_fixup *pending)
{
	const struct as_fixup *fixup;
	const struct as_symbol *symbol;
	const struct as_symbol *minus;
	struct zc_obj_section *section;
	struct as_expr expr;
	struct as_fixup converted;
	unsigned char *place;
	uint64_t value;
	uint32_t relocation_type;
	int64_t addend;
	int local_definition;
	int status;

	fixup = &pending->fixup;
	section = zc_obj_section_at(ctx->obj, pending->section);

	/* A fixup still waiting for its instruction has none, whatever bytes stand at its place. */
	if ((fixup->flags & AS_FIXUP_FOLLOWED) != 0) {
		zc_error(ctx->diag, &pending->loc, "an instruction must follow .tlsdesccall");
		return -1;
	}

	/* A fixup must lie inside the bytes already written. */
	if (fixup->offset + fixup->size > section->data.length)
		zc_internal_error(__FILE__, __LINE__, "fixup is outside its section");
	place = section->data.data + fixup->offset;

	/* Evaluates the expression with the equated symbols and same-section differences folded. */
	status = as_eval_final(ctx, &fixup->expr, &expr, &pending->loc);
	if (status != 0)
		return -1;

	/* A field that holds only a number is never left to the linker: what has not folded into a constant by now is an error. */
	if ((fixup->flags & AS_FIXUP_FOLD_ONLY) != 0 && !expr.is_constant) {
		zc_error(ctx->diag, &pending->loc, "the expression must be a constant at the end of assembly");
		return -1;
	}

	/* A field that holds an unsigned number refuses a constant that folded below 0 or past its bytes. */
	if ((fixup->flags & AS_FIXUP_UNSIGNED) != 0 && expr.is_constant &&
	    (expr.value < 0 || (fixup->size < 8 && ((uint64_t)expr.value >> (fixup->size * 8)) != 0))) {
		zc_error(ctx->diag, &pending->loc, "value %ld does not fit in an unsigned field of %u bytes", (long)expr.value, fixup->size);
		return -1;
	}

	/* The value of a data directive that turned out constant (for example the difference of two labels of one section) is written like any data constant; the type the target chose for a relocation does not matter, because there is none. */
	if (expr.is_constant &&
	    (fixup->flags & AS_FIXUP_DATA) != 0 &&
	    !fixup->pc_relative &&
	    expr.modifier == 0) {
		return as_write_data_constant(ctx, pending, place, expr.value);
	}

	/* A constant is written into the bytes by the target, which checks its range; a PC-relative field refuses it, unless the field holds a difference and the difference folded. */
	if (expr.is_constant) {
		if (fixup->pc_relative && (fixup->flags & AS_FIXUP_DIFFERENCE) == 0) {
			zc_error(ctx->diag, &pending->loc, "absolute value in a PC-relative field");
			return -1;
		}
		ctx->loc = pending->loc;
		status = ctx->ops->apply_fixup(ctx, fixup, place, expr.value);
		if (status < 0)
			return -1;
		if (status > 0) {
			zc_error(ctx->diag, &pending->loc, "cannot relocate a constant");
			return -1;
		}
		return 0;
	}

	/* A difference of two symbols: the second must be a label of this very section. */
	if (expr.minus_symbol != 0) {
		minus = as_symbol_get(ctx, expr.minus_symbol);
		symbol = as_symbol_get(ctx, expr.symbol);
		if (!minus->defined || minus->section != pending->section) {
			zc_error(ctx->diag, &pending->loc, "cannot represent difference of symbols in different sections");
			return -1;
		}

		/*
		 * The difference is the distance from the place to the first symbol, as a PC-relative relocation.  A PowerPC
		 * instruction chose its own type (the half modifiers make REL16_LO, _HI and _HA); a data value takes the one of its size.
		 */
		relocation_type = fixup->reloc_type;
		if ((fixup->flags & AS_FIXUP_DATA) != 0 || !fixup->pc_relative ||
		    (ctx->target->arch != ZC_ARCH_PPC32 && ctx->target->arch != ZC_ARCH_PPC64))
			relocation_type = ctx->ops->data_reloc(fixup->size, 1, 0);
		if (relocation_type == 0) {
			zc_error(ctx->diag, &pending->loc, "no relocation for this data size");
			return -1;
		}
		converted = *fixup;
		converted.reloc_type = relocation_type;
		converted.pc_relative = 1;
		addend = (int64_t)((uint64_t)expr.value + fixup->offset - minus->value);
		as_relocate_symbol(ctx, pending->section, &converted, symbol, addend);
		return 0;
	}

	/* A symbol plus a constant. */
	symbol = as_symbol_get(ctx, expr.symbol);

	/* A temporary label that was never defined was already reported. */
	if (symbol->temporary && !symbol->defined)
		return -1;

	/* A PC-relative reference to a local label of the same section is resolved here, unless the target keeps it as a relocation or a branch targets a distinct local entry. */
	if (fixup->pc_relative &&
	    symbol->defined &&
	    symbol->section == pending->section) {
		local_definition = as_symbol_is_local_definition(symbol);
		if (local_definition && !as_fixup_keeps_local_entry(ctx, fixup, symbol)) {
			value = symbol->value + (uint64_t)expr.value - fixup->offset;
			ctx->loc = pending->loc;
			status = ctx->ops->apply_fixup(ctx, fixup, place, (int64_t)value);
			if (status < 0)
				return -1;
			if (status == 0)
				return 0;
		}
	}

	/* Everything else becomes a relocation against the symbol, or its section. */
	as_relocate_symbol(ctx, pending->section, fixup, symbol, expr.value);

	/* Succeeded: the fixup is a relocation. */
	return 0;
}

/* Writes the constant value of a data fixup: it must fit the size as a signed or an unsigned number, as the constants of data directives do. */
static int
as_write_data_constant(
	struct as_ctx *ctx,
	const struct as_pending_fixup *pending,
	unsigned char *place,
	int64_t value)
{
	int64_t minimum;
	int64_t maximum;
	unsigned bits;

	/* Every 64-bit value fits eight bytes; smaller sizes have a range. */
	if (pending->fixup.size < 8) {
		bits = pending->fixup.size * 8;
		minimum = -((int64_t)1 << (bits - 1));
		maximum = ((int64_t)1 << bits) - 1;
		if (value < minimum || value > maximum) {
			zc_error(ctx->diag, &pending->loc, "value %ld does not fit in %u bytes", (long)value, pending->fixup.size);
			return -1;
		}
	}

	/* Writes the value in the byte order of the target. */
	zc_put_endian(place, (uint64_t)value, pending->fixup.size, ctx->target->big_endian);
	return 0;
}

/* Emits the relocation of a fixup against a symbol: a local definition is named by its section symbol and offset. */
static void
as_relocate_symbol(
	struct as_ctx *ctx,
	uint32_t section,
	const struct as_fixup *fixup,
	const struct as_symbol *symbol,
	int64_t addend)
{
	uint32_t section_symbol;
	int local_definition;
	int keeps_symbol;

	/* Asks whether the symbol is a local label, and whether the target needs the label itself in the table. */
	local_definition = as_symbol_is_local_definition(symbol);
	keeps_symbol = 0;
	if ((fixup->flags & AS_FIXUP_KEEP_SYMBOL) != 0)
		keeps_symbol = 1;

	/* A label of a thread-local section is named itself, because the linker keeps the slots of the dynamic models per symbol. */
	if (local_definition && as_symbol_in_section_with(ctx, symbol, ZC_SHF_TLS))
		keeps_symbol = 1;

	/* A branch to a symbol with a distinct local entry keeps the symbol itself so the linker sees its st_other. */
	if (local_definition && as_fixup_keeps_local_entry(ctx, fixup, symbol))
		keeps_symbol = 1;

	/*
	 * A label of a mergeable section is named itself when there is an addend.  The linker moves each piece of such a
	 * section on its own, and finds the piece from the symbol: the section's symbol and the whole offset would find the
	 * piece at the label plus the addend, which is another one when the addend is the -4 of a PC-relative field.  Without
	 * an addend the offset is the label's own, and finds the right piece.
	 */
	if (local_definition && addend != 0 && as_symbol_in_section_with(ctx, symbol, ZC_SHF_MERGE))
		keeps_symbol = 1;

	/* A local definition is named by its section's symbol, unless the target wants the label itself. */
	if (local_definition && !keeps_symbol) {
		section_symbol = as_section_symbol(ctx, symbol->section);
		as_emit_relocation(ctx, section, fixup, section_symbol, (int64_t)((uint64_t)addend + symbol->value));
		return;
	}

	/* Any other symbol is named itself. */
	as_emit_relocation(ctx, section, fixup, symbol->obj_index, addend);
}

/* Adds one relocation to a section of the object. */
static void
as_emit_relocation(
	struct as_ctx *ctx,
	uint32_t section,
	const struct as_fixup *fixup,
	uint32_t symbol,
	int64_t addend)
{
	struct zc_obj_symbol *target_sym;
	int is_tls;

	/* A TLS relocation marks an undefined non-section target symbol as STT_TLS; defined SHF_TLS symbols are marked in as_emit_one_symbol, while defined non-TLS symbols stay non-TLS so ld rejects the mismatch. */
	if (symbol != 0 && ctx->ops->is_tls_reloc != NULL) {
		is_tls = ctx->ops->is_tls_reloc(fixup->reloc_type);
		if (is_tls != 0) {
			target_sym = zc_obj_symbol_at(ctx->obj, symbol);
			if (target_sym->section == ZC_OBJ_UNDEF && target_sym->type != ZC_STT_SECTION)
				target_sym->type = ZC_STT_TLS;
		}
	}

	/* The relocation sits at the fixup's offset and has the type its encoder chose. */
	zc_obj_add_reloc(ctx->obj, section, fixup->offset, fixup->reloc_type, symbol, addend);
}

/* Tells whether a temporary label has to be in the symbol table, because a relocation names it (as_relocate_symbol). */
static int
as_symbol_needs_name(
	const struct as_ctx *ctx,
	const struct as_symbol *symbol)
{
	int in_section;

	/* The target asked for the label itself. */
	if (symbol->keep)
		return 1;

	/* A relocation to a label of a thread-local section names the label. */
	in_section = as_symbol_in_section_with(ctx, symbol, ZC_SHF_TLS);
	if (in_section && symbol->referenced)
		return 1;

	/* One to a label of a mergeable section names it when there is an addend. */
	in_section = as_symbol_in_section_with(ctx, symbol, ZC_SHF_MERGE);
	if (in_section && symbol->offset_used)
		return 1;

	/* Every other relocation names the section. */
	return 0;
}

/* Tells whether the symbol is defined in a section that has the flag (ZC_SHF_*). */
static int
as_symbol_in_section_with(
	const struct as_ctx *ctx,
	const struct as_symbol *symbol,
	uint64_t flag)
{
	/* An undefined, absolute or common symbol has no section. */
	if (!symbol->defined)
		return 0;
	if (symbol->section == ZC_OBJ_ABS ||
	    symbol->section == ZC_OBJ_COMMON ||
	    symbol->section == ZC_OBJ_UNDEF)
		return 0;

	/* Asks the section's flags. */
	if ((zc_obj_section_at(ctx->obj, symbol->section)->flags & flag) != 0)
		return 1;

	/* Succeeded: a section without the flag. */
	return 0;
}

/* Tells whether the symbol is defined here and is local: temporary or local binding. */
static int
as_symbol_is_local_definition(
	const struct as_symbol *symbol)
{
	/* An undefined symbol is defined nowhere. */
	if (!symbol->defined)
		return 0;

	/* An absolute or common symbol has no place in a section. */
	if (symbol->section == ZC_OBJ_ABS ||
	    symbol->section == ZC_OBJ_COMMON ||
	    symbol->section == ZC_OBJ_UNDEF)
		return 0;

	/* The assembler's own labels are always local. */
	if (symbol->temporary)
		return 1;

	/* A global or weak symbol may be replaced at link time. */
	if (symbol->binding != ZC_STB_LOCAL)
		return 0;

	/* Succeeded: a local label. */
	return 1;
}

/* Tells whether the symbol has a distinct 64-bit PowerPC ELFv2 local entry point in st_other. */
static int
as_symbol_has_local_entry(
	const struct as_ctx *ctx,
	const struct as_symbol *symbol)
{
	unsigned code;

	/* Only 64-bit PowerPC ELFv2 uses bits 5..7 of st_other for a local entry offset. */
	if (ctx->target->arch != ZC_ARCH_PPC64)
		return 0;

	/* Codes 0 and 1 share the global entry point; 2 and above place the local entry later. */
	code = ((unsigned)symbol->other >> 5) & 7U;
	if (code >= 2U)
		return 1;

	return 0;
}

/* Tells whether a branch fixup must keep its relocation against symbol itself to enter its local entry. */
static int
as_fixup_keeps_local_entry(
	const struct as_ctx *ctx,
	const struct as_fixup *fixup,
	const struct as_symbol *symbol)
{
	/* Only REL24 and REL14 branches enter the callee's local entry point. */
	if (!as_symbol_has_local_entry(ctx, symbol))
		return 0;
	if (fixup->reloc_type == ZC_R_PPC64_REL24)
		return 1;
	if (fixup->reloc_type == ZC_R_PPC64_REL14)
		return 1;

	return 0;
}
