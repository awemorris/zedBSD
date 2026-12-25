/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout a linker script makes: the addresses and load addresses of the
 * output sections, their members, the program headers, the file offsets and
 * the symbols.
 *
 * The statements are walked in their order, the location counter starting at
 * 0.  A section takes the address the script writes, else the location
 * counter rounded up to its alignment; its load address is AT(), else its
 * address less the distance the last section that takes memory had.  The walk
 * is repeated until no address, size, load address, alignment, symbol value
 * or number of program headers changes, since an expression may name what
 * comes later; errors and ASSERTs are reported in one more walk, over the
 * settled values.
 *
 * A value is always an absolute number.  It carries the output section it is
 * relative to, or none: the location counter the section it is in (outside
 * one, the last one laid out), ADDR its section, a symbol its own.  Adding or
 * subtracting a plain number keeps the mark; the bit operators, ALIGN, MAX and
 * MIN keep a single mark, or the left one of two; every other result is a
 * plain number.  The mark only says which section a symbol is in, and whether
 * a value may be assigned to the location counter inside a section.
 *
 * The program headers are the ones PHDRS lists, or a new load segment at the
 * first section, at a change of the permissions or of the distance between
 * address and load address, at a section with AT() and at one below the
 * section before it.  Sections of size 0 are placed but take no part in the
 * segments.
 *
 * Format referenced: the GNU ld manual, "Linker Scripts".
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "ld/ld_script.h"

/* The walks over the statements within which the values must settle. */
#define LK_SCRIPT_PASSES	16U

/* The largest alignment ALIGN() and SUBALIGN() of an output section may ask for. */
#define LK_SCRIPT_ALIGN_MAX	0x40000000U

/*
 * Where one walk over the statements is.
 */
struct lk_script_state {
	struct lk_ctx *ctx;
	struct lk_output_section *section;	/* the output section being laid out, or NULL outside */
	struct lk_output_section *previous;	/* the last one laid out, or NULL */
	uint64_t dot;				/* the location counter */
	uint64_t distance;			/* address minus load address, carried to the next section */
	uint64_t headers_size;			/* SIZEOF_HEADERS */
	int report;				/* the last walk: errors are shown */
	int changed;				/* a value of this walk differs from the walk before */
	int failed;				/* an error was reported */
	int overflowed;				/* the section being laid out has run past the address space */
};

/* The bytes one section takes, from start to end. */
struct lk_range {
	uint64_t start;
	uint64_t end;
};

static void prepare_layout(struct lk_script_state *state);
static void run_pass(struct lk_script_state *state);
static void place_section(struct lk_script_state *state, struct lk_statement *statement);
static void place_member(struct lk_script_state *state, const struct lk_statement *statement, struct lk_input_section *input, uint64_t align);
static void assign_value(struct lk_script_state *state, const struct lk_statement *statement);
static void check_assertion(struct lk_script_state *state, const struct lk_statement *statement);
static void settle_symbols(struct lk_script_state *state);
static void evaluate(struct lk_script_state *state, const struct lk_expr *expr, struct lk_script_value *value);
static void evaluate_symbol(struct lk_script_state *state, const struct lk_expr *expr, struct lk_script_value *value);
static void evaluate_section(struct lk_script_state *state, const struct lk_expr *expr, struct lk_script_value *value);
static void evaluate_unary(struct lk_script_state *state, const struct lk_expr *expr, struct lk_script_value *value);
static void evaluate_binary(struct lk_script_state *state, const struct lk_expr *expr, struct lk_script_value *value);
static void evaluate_align(struct lk_script_state *state, const struct lk_expr *expr, struct lk_script_value *value);
static uint64_t evaluate_alignment(struct lk_script_state *state, const struct lk_expr *expr);
static struct lk_output_section *either_mark(const struct lk_script_value *left, const struct lk_script_value *right);
static void build_segments(struct lk_script_state *state);
static void list_phdr_segments(struct lk_script_state *state);
static void make_load_segments(struct lk_script_state *state);
static size_t find_segment(const struct lk_script *script, const char *name);
static uint32_t segment_flags(const struct lk_output_section *section);
static void check_extents(struct lk_script_state *state);
static void check_overlaps(struct lk_script_state *state);
static int sections_share_memory(struct lk_script_state *state);
static int ranges_overlap(struct lk_range *ranges, size_t count);
static int compare_ranges(const void *left, const void *right);
static void check_overlap_pair(struct lk_script_state *state, const struct lk_statement *first, const struct lk_statement *second);
static void check_segment_overlaps(struct lk_script_state *state);
static void check_segment_pair(struct lk_script_state *state, const struct lk_statement *first, const struct lk_statement *second);
static void check_symbol_widths(struct lk_script_state *state);
static void check_width(struct lk_script_state *state, unsigned long line, const char *name, uint64_t value);
static void assign_offsets(struct lk_script_state *state);
static void finish_symbols(struct lk_script_state *state);
static void set_entry(struct lk_ctx *ctx);
static int round_up(uint64_t value, uint64_t align, uint64_t *result);
static struct lk_statement *find_section(const struct lk_script_state *state, const char *name);
static struct lk_statement *statement_at(const struct lk_script_state *state, size_t index);
static void report_overflow(struct lk_script_state *state, const struct lk_statement *statement);
static int report_at(struct lk_script_state *state, unsigned long line, struct zc_loc *loc);

/*
 * Lays the output out as the script says: the addresses and load addresses of
 * the output sections, the program headers, the file offsets, every symbol's
 * address and the entry, checking the ASSERTs and the limits of the output.
 * Returns 0, or -1 after diagnostics.
 */
int
lk_script_layout(
	struct lk_ctx *ctx)
{
	struct lk_script_state state;
	struct zc_loc loc;
	unsigned passes;

	/* Starts from nothing placed. */
	memset(&state, 0, sizeof(state));
	state.ctx = ctx;
	prepare_layout(&state);

	/* Walks until the values stop changing. */
	passes = 0;
	do {
		run_pass(&state);
		passes++;
	} while (state.changed != 0 && passes < LK_SCRIPT_PASSES);
	if (state.changed != 0) {
		loc.file = ctx->script->path;
		loc.line = 0;
		loc.column = 0;
		zc_error(ctx->diag, &loc, "the layout of the linker script does not settle");
		return -1;
	}

	/* One more walk over the settled values says what is wrong. */
	state.report = 1;
	run_pass(&state);
	check_symbol_widths(&state);
	if (state.failed != 0)
		return -1;

	/* The output fits its address space, its sections apart. */
	check_extents(&state);
	if (state.failed != 0)
		return -1;
	check_overlaps(&state);
	if (state.failed != 0)
		return -1;

	/* The places in the file. */
	assign_offsets(&state);
	if (state.failed != 0)
		return -1;

	/* No segment covers another, whose bytes the gaps of the one would overwrite. */
	check_segment_overlaps(&state);
	if (state.failed != 0)
		return -1;

	/* The symbols and the entry. */
	finish_symbols(&state);
	lk_assign_symbol_addresses(ctx);
	set_entry(ctx);
	ctx->phdr_count = (unsigned)ctx->segments.count;

	/* Succeeded: the output is laid out. */
	return 0;
}

/* Puts every value the walks compute back to nothing placed. */
static void
prepare_layout(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	struct lk_output_section *section;
	struct lk_input_section *member;
	struct lk_statement *statement;
	struct lk_symbol *symbol;
	struct zc_elf_form form;
	const char *name;
	size_t index;
	size_t other;
	int placed;

	/* The values of the names the script assigns. */
	script = state->ctx->script;
	for (index = 0; index < script->assigned_names.count; index++) {
		name = *(const char **)zc_vec_at(&script->assigned_names, index);
		symbol = lk_symbol_lookup(state->ctx, name);
		if (symbol == NULL || symbol->script_defined == 0)
			continue;
		symbol->address = 0;
		symbol->value = 0;
		symbol->synthetic_section = NULL;
	}

	/* The output sections and the places of their members. */
	for (index = 0; index < script->statements.count; index++) {
		statement = statement_at(state, index);
		placed = lk_script_is_section(statement);
		if (placed == 0)
			continue;
		statement->output->load_address = 0;
		statement->output->segment_index = LK_NO_SEGMENT;
		section = statement->output->section;
		section->address = 0;
		section->size = 0;
		section->offset = 0;
		section->relro = 0;
		for (other = 0; other < section->members.count; other++) {
			member = *(struct lk_input_section **)zc_vec_at(&section->members, other);
			member->offset = 0;
		}
	}

	/* The headers before any program header is made. */
	zc_elf_form_of(state->ctx->target, &form);
	state->headers_size = zc_elf_ehdr_size(&form);
}

/* Walks the statements once, then settles the symbols and the segments. */
static void
run_pass(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	struct lk_statement *statement;
	size_t index;
	int placed;

	/* The location counter starts at 0, outside every section. */
	state->section = NULL;
	state->previous = NULL;
	state->dot = 0;
	state->distance = 0;
	state->changed = 0;

	/* Each statement in its turn; /DISCARD/ places nothing. */
	script = state->ctx->script;
	for (index = 0; index < script->statements.count; index++) {
		statement = statement_at(state, index);
		if (statement->kind == LK_STATEMENT_ASSIGN) {
			assign_value(state, statement);
			continue;
		}
		if (statement->kind == LK_STATEMENT_ASSERT) {
			check_assertion(state, statement);
			continue;
		}
		placed = lk_script_is_section(statement);
		if (placed != 0)
			place_section(state, statement);
	}

	/* What the walk found. */
	settle_symbols(state);
	build_segments(state);
}

/* Places an output section at the location counter or its own address, and its contents in it. */
static void
place_section(
	struct lk_script_state *state,
	struct lk_statement *statement)
{
	struct lk_script_output *output;
	struct lk_output_section *section;
	struct lk_input_section *member;
	struct lk_statement *inner;
	struct lk_script_value value;
	struct zc_loc loc;
	uint64_t old_address;
	uint64_t old_size;
	uint64_t old_align;
	uint64_t old_load;
	uint64_t subalign;
	uint64_t align;
	uint64_t attribute;
	uint64_t address;
	uint64_t load;
	size_t index;
	size_t other;
	int shown;
	int status;

	/* What the walk before gave the section. */
	output = statement->output;
	section = output->section;
	old_address = section->address;
	old_size = section->size;
	old_align = section->align;
	old_load = output->load_address;

	/* SUBALIGN() replaces the alignment of every member; ALIGN() raises the section's. */
	state->overflowed = 0;
	subalign = 0;
	if (output->subalign != NULL)
		subalign = evaluate_alignment(state, output->subalign);
	align = 1;
	for (index = 0; index < section->members.count; index++) {
		member = *(struct lk_input_section **)zc_vec_at(&section->members, index);
		attribute = subalign;
		if (attribute == 0)
			attribute = member->section->align;
		if (attribute > align)
			align = attribute;
	}
	if (output->align != NULL) {
		attribute = evaluate_alignment(state, output->align);
		if (attribute > align)
			align = attribute;
	}
	section->align = align;

	/* The address the script writes is taken as it is; otherwise the location counter is rounded up. */
	if (output->address != NULL) {
		evaluate(state, output->address, &value);
		state->dot = value.number;
		if ((state->dot & (align - 1U)) != 0) {
			shown = report_at(state, output->address->line, &loc);
			if (shown != 0)
				zc_error(state->ctx->diag, &loc, "the address 0x%lx of the output section `%s' is not a multiple of its alignment 0x%lx", (unsigned long)state->dot, output->name, (unsigned long)align);
		}
	} else {
		status = round_up(state->dot, align, &address);
		if (status == 0)
			state->dot = address;
		else
			report_overflow(state, statement);
	}
	section->address = state->dot;

	/* The load address: AT(), which may name the section's own address, or the distance carried. */
	load = section->address - state->distance;
	if (output->at != NULL) {
		evaluate(state, output->at, &value);
		load = value.number;
	}
	output->load_address = load;

	/* The contents, in the order written. */
	state->section = section;
	for (index = 0; index < output->statements.count; index++) {
		inner = *(struct lk_statement **)zc_vec_at(&output->statements, index);

		/* The assignments and ASSERTs among the input descriptions. */
		if (inner->kind == LK_STATEMENT_ASSIGN) {
			assign_value(state, inner);
			continue;
		}
		if (inner->kind == LK_STATEMENT_ASSERT) {
			check_assertion(state, inner);
			continue;
		}

		/* The members of one input description. */
		for (other = 0; other < inner->members.count; other++) {
			member = *(struct lk_input_section **)zc_vec_at(&inner->members, other);
			attribute = subalign;
			if (attribute == 0)
				attribute = member->section->align;
			place_member(state, statement, member, attribute);
		}
	}

	/* The size is what the location counter moved. */
	section->size = state->dot - section->address;
	if (section->size > LK_EXTENT_MAX) {
		shown = report_at(state, statement->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the output section `%s' is too large: 0x%lx bytes", output->name, (unsigned long)section->size);
	}

	/* A section without memory carries no distance on. */
	if (section->size != 0)
		state->distance = section->address - output->load_address;
	state->previous = section;
	state->section = NULL;

	/* Any difference asks for another walk. */
	if (section->address != old_address || section->size != old_size || section->align != old_align || output->load_address != old_load)
		state->changed = 1;
}

/* Puts one input section at the location counter, rounded up to its alignment. */
static void
place_member(
	struct lk_script_state *state,
	const struct lk_statement *statement,
	struct lk_input_section *input,
	uint64_t align)
{
	uint64_t address;
	uint64_t size;
	uint64_t offset;
	int status;

	/* An alignment of 0 asks for nothing. */
	if (align == 0)
		align = 1;

	/* Where it starts and ends, both in the address space. */
	status = round_up(state->dot, align, &address);
	if (status != 0) {
		report_overflow(state, statement);
		return;
	}
	size = lk_section_size(input);
	if (address + size < address) {
		report_overflow(state, statement);
		return;
	}

	/* Its place in the section. */
	offset = address - state->section->address;
	if (input->offset != offset)
		state->changed = 1;
	input->offset = offset;
	state->dot = address + size;
}

/* Evaluates an assignment and gives the value to the location counter or to the symbol. */
static void
assign_value(
	struct lk_script_state *state,
	const struct lk_statement *statement)
{
	struct lk_script_value value;
	struct lk_symbol *symbol;
	struct zc_loc loc;
	int shown;
	int status;

	/* A PROVIDE that lost gives nothing. */
	if (statement->inactive != 0)
		return;
	evaluate(state, statement->value, &value);

	/* A symbol keeps the value, its mark and where it got them. */
	status = strcmp(statement->name, ".");
	if (status != 0) {
		symbol = lk_symbol_lookup(state->ctx, statement->name);
		if (symbol == NULL)
			zc_internal_error(__FILE__, __LINE__, "a name the linker script assigns has no symbol");
		symbol->address = value.number;
		symbol->synthetic_section = value.section;
		symbol->script_line = statement->line;
		return;
	}

	/* The location counter is a value of the output too. */
	check_width(state, statement->line, statement->name, value.number);

	/* Outside a section the location counter goes wherever it is told. */
	if (state->section == NULL) {
		state->dot = value.number;
		return;
	}

	/* Inside one, only a place in this section, further on. */
	if (value.section != state->section) {
		shown = report_at(state, statement->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "an absolute value is assigned to the location counter in `%s'", state->section->name);
	} else if (value.number < state->dot) {
		shown = report_at(state, statement->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the location counter moves backwards in `%s'", state->section->name);
	}

	/* It never moves back, which would put contents over contents. */
	if (value.number >= state->dot)
		state->dot = value.number;
}

/* Checks an ASSERT, in the last walk only. */
static void
check_assertion(
	struct lk_script_state *state,
	const struct lk_statement *statement)
{
	struct lk_script_value value;
	struct zc_loc loc;
	int shown;

	/* Earlier walks have not settled what it names. */
	if (state->report == 0)
		return;
	evaluate(state, statement->value, &value);
	if (value.number != 0)
		return;

	/* The condition does not hold. */
	shown = report_at(state, statement->line, &loc);
	if (shown != 0)
		zc_error(state->ctx->diag, &loc, "ASSERT failed: %s", statement->message);
}

/* Compares each symbol the script assigns with its value at the end of the walk before, which its value field keeps. */
static void
settle_symbols(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	struct lk_symbol *symbol;
	const char *name;
	size_t index;

	/* Only the end of a walk counts: a name may be assigned more than once in it. */
	script = state->ctx->script;
	for (index = 0; index < script->assigned_names.count; index++) {
		name = *(const char **)zc_vec_at(&script->assigned_names, index);
		symbol = lk_symbol_lookup(state->ctx, name);
		if (symbol == NULL || symbol->script_defined == 0)
			continue;
		if (symbol->value != symbol->address)
			state->changed = 1;
		symbol->value = symbol->address;
	}
}

/* Evaluates an expression; before the last walk an error gives 0 without a word. */
static void
evaluate(
	struct lk_script_state *state,
	const struct lk_expr *expr,
	struct lk_script_value *value)
{
	struct lk_script_value left;
	struct lk_script_value right;

	/* A plain number unless the node says otherwise. */
	value->number = 0;
	value->section = NULL;
	switch (expr->kind) {
	case LK_EXPR_NUMBER:
		value->number = expr->number;
		break;
	case LK_EXPR_DOT:
		value->number = state->dot;
		value->section = state->section;
		if (value->section == NULL)
			value->section = state->previous;
		break;
	case LK_EXPR_SYMBOL:
		evaluate_symbol(state, expr, value);
		break;
	case LK_EXPR_UNARY:
		evaluate_unary(state, expr, value);
		break;
	case LK_EXPR_BINARY:
		evaluate_binary(state, expr, value);
		break;
	case LK_EXPR_CONDITIONAL:
		evaluate(state, expr->a, &left);
		if (left.number != 0)
			evaluate(state, expr->b, value);
		else
			evaluate(state, expr->c, value);
		break;
	case LK_EXPR_ADDR:
	case LK_EXPR_LOADADDR:
	case LK_EXPR_SIZEOF:
	case LK_EXPR_ALIGNOF:
		evaluate_section(state, expr, value);
		break;
	case LK_EXPR_SIZEOF_HEADERS:
		value->number = state->headers_size;
		break;
	case LK_EXPR_ALIGN:
		evaluate_align(state, expr, value);
		break;
	case LK_EXPR_ABSOLUTE:
		evaluate(state, expr->a, &left);
		value->number = left.number;
		break;
	case LK_EXPR_MAX:
	case LK_EXPR_MIN:
		evaluate(state, expr->a, &left);
		evaluate(state, expr->b, &right);
		value->number = left.number;
		if ((expr->kind == LK_EXPR_MAX && right.number > left.number) || (expr->kind == LK_EXPR_MIN && right.number < left.number))
			value->number = right.number;
		value->section = either_mark(&left, &right);
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "an expression of an unknown kind");
		break;
	}
}

/* The value of a name: one the script assigns, one an input defines, or an end of a section. */
static void
evaluate_symbol(
	struct lk_script_state *state,
	const struct lk_expr *expr,
	struct lk_script_value *value)
{
	const struct lk_symbol *symbol;
	const struct lk_statement *statement;
	const char *section_name;
	struct zc_loc loc;
	int start;
	int stop;
	int shown;

	/* The script's own names carry their value and mark. */
	symbol = lk_symbol_lookup(state->ctx, expr->name);
	if (symbol != NULL && symbol->script_defined != 0) {
		value->number = symbol->address;
		value->section = symbol->synthetic_section;
		return;
	}

	/* A definition of an input, where the layout has put it so far. */
	if (symbol != NULL && symbol->state == LK_SYM_DEFINED && (symbol->section == NULL || symbol->section->output != NULL)) {
		value->number = lk_symbol_compute_address(symbol);
		if (symbol->section != NULL)
			value->section = symbol->section->output;
		return;
	}

	/* "__start_X" and "__stop_X" are the two ends of the output section X. */
	statement = NULL;
	start = 1;
	stop = 1;
	if (symbol != NULL && symbol->state == LK_SYM_SYNTHETIC) {
		start = strncmp(expr->name, LK_START_PREFIX, strlen(LK_START_PREFIX));
		stop = strncmp(expr->name, LK_STOP_PREFIX, strlen(LK_STOP_PREFIX));
	}
	section_name = NULL;
	if (start == 0)
		section_name = expr->name + strlen(LK_START_PREFIX);
	else if (stop == 0)
		section_name = expr->name + strlen(LK_STOP_PREFIX);
	if (section_name != NULL)
		statement = find_section(state, section_name);
	if (statement != NULL) {
		value->section = statement->output->section;
		value->number = value->section->address;
		if (stop == 0)
			value->number += value->section->size;
		return;
	}

	/* No value is known for the name. */
	shown = report_at(state, expr->line, &loc);
	if (shown != 0)
		zc_error(state->ctx->diag, &loc, "the symbol `%s' in the linker script is not defined", expr->name);
}

/* ADDR, LOADADDR, SIZEOF and ALIGNOF of an output section, which a section not yet walked gives from the walk before. */
static void
evaluate_section(
	struct lk_script_state *state,
	const struct lk_expr *expr,
	struct lk_script_value *value)
{
	const struct lk_statement *statement;
	struct lk_output_section *section;
	struct zc_loc loc;
	int shown;

	/* A section the output does not have has no size, and no place either. */
	statement = find_section(state, expr->name);
	if (statement == NULL) {
		if (expr->kind == LK_EXPR_SIZEOF)
			return;
		shown = report_at(state, expr->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the output section `%s' does not exist", expr->name);
		return;
	}

	/* What the question asks of it. */
	section = statement->output->section;
	if (expr->kind == LK_EXPR_ADDR) {
		value->number = section->address;
		value->section = section;
	} else if (expr->kind == LK_EXPR_LOADADDR) {
		value->number = statement->output->load_address;
	} else if (expr->kind == LK_EXPR_SIZEOF) {
		value->number = section->size;
	} else {
		value->number = section->align;
	}
}

/* A unary operator; its result is a plain number. */
static void
evaluate_unary(
	struct lk_script_state *state,
	const struct lk_expr *expr,
	struct lk_script_value *value)
{
	struct lk_script_value operand;

	/* Computed without a sign. */
	evaluate(state, expr->a, &operand);
	switch (expr->op) {
	case LK_OP_NEGATE:
		value->number = 0 - operand.number;
		break;
	case LK_OP_COMPLEMENT:
		value->number = ~operand.number;
		break;
	case LK_OP_NOT:
		value->number = operand.number == 0;
		break;
	case LK_OP_PLUS:
		value->number = operand.number;
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "a unary operator of an unknown kind");
		break;
	}
}

/* A binary operator, computed without a sign; && and || evaluate only what decides them. */
static void
evaluate_binary(
	struct lk_script_state *state,
	const struct lk_expr *expr,
	struct lk_script_value *value)
{
	struct lk_script_value left;
	struct lk_script_value right;
	struct zc_loc loc;
	uint64_t a;
	uint64_t b;
	int shown;

	/* The logical operators stop at the side that decides. */
	evaluate(state, expr->a, &left);
	a = left.number;
	if (expr->op == LK_OP_LOGICAL_OR && a != 0) {
		value->number = 1;
		return;
	}
	if (expr->op == LK_OP_LOGICAL_AND && a == 0)
		return;
	evaluate(state, expr->b, &right);
	b = right.number;

	/* Division and remainder by 0 give nothing. */
	if ((expr->op == LK_OP_DIVIDE || expr->op == LK_OP_REMAINDER) && b == 0) {
		shown = report_at(state, expr->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "division by zero");
		return;
	}

	/* The number, and the mark the result keeps. */
	switch (expr->op) {
	case LK_OP_LOGICAL_OR:
	case LK_OP_LOGICAL_AND:
		value->number = b != 0;
		break;
	case LK_OP_OR:
		value->number = a | b;
		value->section = either_mark(&left, &right);
		break;
	case LK_OP_XOR:
		value->number = a ^ b;
		break;
	case LK_OP_AND:
		value->number = a & b;
		value->section = either_mark(&left, &right);
		break;
	case LK_OP_EQUAL:
		value->number = a == b;
		break;
	case LK_OP_NOT_EQUAL:
		value->number = a != b;
		break;
	case LK_OP_LESS:
		value->number = a < b;
		break;
	case LK_OP_LESS_EQUAL:
		value->number = a <= b;
		break;
	case LK_OP_GREATER:
		value->number = a > b;
		break;
	case LK_OP_GREATER_EQUAL:
		value->number = a >= b;
		break;
	case LK_OP_SHIFT_LEFT:
		if (b < 64U)
			value->number = a << b;
		break;
	case LK_OP_SHIFT_RIGHT:
		if (b < 64U)
			value->number = a >> b;
		break;
	case LK_OP_ADD:
		value->number = a + b;
		if (left.section == NULL)
			value->section = right.section;
		else if (right.section == NULL)
			value->section = left.section;
		break;
	case LK_OP_SUBTRACT:
		value->number = a - b;
		if (right.section == NULL)
			value->section = left.section;
		break;
	case LK_OP_MULTIPLY:
		value->number = a * b;
		break;
	case LK_OP_DIVIDE:
		value->number = a / b;
		break;
	case LK_OP_REMAINDER:
		value->number = a % b;
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "a binary operator of an unknown kind");
		break;
	}
}

/* ALIGN(a, b): a rounded up to b, a power of two. */
static void
evaluate_align(
	struct lk_script_state *state,
	const struct lk_expr *expr,
	struct lk_script_value *value)
{
	struct lk_script_value left;
	struct lk_script_value right;
	struct zc_loc loc;
	uint64_t result;
	int status;
	int shown;

	/* Unless it can be rounded, the first value stands. */
	evaluate(state, expr->a, &left);
	evaluate(state, expr->b, &right);
	value->number = left.number;
	value->section = either_mark(&left, &right);

	/* The alignment must be a power of two. */
	if (right.number == 0 || (right.number & (right.number - 1U)) != 0) {
		shown = report_at(state, expr->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the alignment 0x%lx is not a power of two", (unsigned long)right.number);
		return;
	}

	/* Rounded up, inside the address space. */
	status = round_up(left.number, right.number, &result);
	if (status != 0) {
		shown = report_at(state, expr->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the alignment 0x%lx is too large", (unsigned long)right.number);
		return;
	}
	value->number = result;
}

/* The value of ALIGN() or SUBALIGN() of an output section; 1 after an error. */
static uint64_t
evaluate_alignment(
	struct lk_script_state *state,
	const struct lk_expr *expr)
{
	struct lk_script_value value;
	struct zc_loc loc;
	int shown;

	/* A power of two, within the limit. */
	evaluate(state, expr, &value);
	if (value.number == 0 || (value.number & (value.number - 1U)) != 0) {
		shown = report_at(state, expr->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the alignment 0x%lx is not a power of two", (unsigned long)value.number);
		return 1;
	}
	if (value.number > LK_SCRIPT_ALIGN_MAX) {
		shown = report_at(state, expr->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the alignment 0x%lx is too large", (unsigned long)value.number);
		return 1;
	}

	/* The alignment. */
	return value.number;
}

/* The mark of a result that keeps one of two: the only one there is, else the left one. */
static struct lk_output_section *
either_mark(
	const struct lk_script_value *left,
	const struct lk_script_value *right)
{
	/* The left mark wins when both have one. */
	if (left->section != NULL)
		return left->section;
	return right->section;
}

/* Makes the program headers of this walk, from the sections that take memory. */
static void
build_segments(
	struct lk_script_state *state)
{
	struct zc_elf_form form;
	uint64_t headers_size;

	/* Made again each time, since sizes and addresses move. */
	zc_vec_truncate(&state->ctx->segments, 0);
	if (state->ctx->script->has_phdrs != 0)
		list_phdr_segments(state);
	else
		make_load_segments(state);

	/* The headers grow with their number, which SIZEOF_HEADERS reads. */
	zc_elf_form_of(state->ctx->target, &form);
	headers_size = zc_elf_ehdr_size(&form) + (uint64_t)zc_elf_phdr_size(&form) * state->ctx->segments.count;
	if (headers_size != state->headers_size)
		state->changed = 1;
	state->headers_size = headers_size;
}

/* The program headers PHDRS lists: each section goes into the one it names, else the one of the section before it. */
static void
list_phdr_segments(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	const struct lk_script_segment *listed;
	const struct lk_output_section *section;
	struct lk_statement *statement;
	struct lk_script_value value;
	struct lk_segment *segment;
	struct zc_loc loc;
	uint64_t distance;
	uint64_t previous_distance;
	uint64_t previous_address;
	size_t current;
	size_t previous;
	size_t index;
	int placed;
	int shown;

	/* As many as listed, in their order, whatever goes into them. */
	script = state->ctx->script;
	for (index = 0; index < script->segments.count; index++) {
		segment = zc_vec_push(&state->ctx->segments);
		segment->type = ZC_PT_LOAD;
	}

	/* The sections in the order of the layout. */
	current = LK_NO_SEGMENT;
	previous = LK_NO_SEGMENT;
	previous_address = 0;
	previous_distance = 0;
	for (index = 0; index < script->statements.count; index++) {
		statement = statement_at(state, index);
		placed = lk_script_is_section(statement);
		if (placed == 0)
			continue;

		/* A :segment is passed on even from a section without memory. */
		if (statement->output->segment != NULL)
			current = find_segment(script, statement->output->segment);
		statement->output->segment_index = LK_NO_SEGMENT;
		section = statement->output->section;
		if (section->size == 0)
			continue;
		if (current == LK_NO_SEGMENT) {
			shown = report_at(state, statement->line, &loc);
			if (shown != 0)
				zc_error(state->ctx->diag, &loc, "the output section `%s' is in no segment", section->name);
			continue;
		}

		/* A segment is one run of sections, at one distance, in the order of their addresses. */
		segment = zc_vec_at(&state->ctx->segments, current);
		listed = zc_vec_at(&script->segments, current);
		distance = section->address - statement->output->load_address;
		if (current != previous && segment->flags != 0) {
			shown = report_at(state, statement->line, &loc);
			if (shown != 0)
				zc_error(state->ctx->diag, &loc, "the output section `%s' uses the segment `%s' again after another segment", section->name, listed->name);
		} else if (current == previous && distance != previous_distance) {
			shown = report_at(state, statement->line, &loc);
			if (shown != 0)
				zc_error(state->ctx->diag, &loc, "the output section `%s' changes the distance between address and load address in the segment `%s'", section->name, listed->name);
		} else if (current == previous && section->address < previous_address) {
			shown = report_at(state, statement->line, &loc);
			if (shown != 0)
				zc_error(state->ctx->diag, &loc, "the output section `%s' is not in address order in the segment `%s'", section->name, listed->name);
		}

		/* The segment permits what its sections ask. */
		statement->output->segment_index = current;
		segment->flags |= segment_flags(section);
		previous = current;
		previous_address = section->address;
		previous_distance = distance;
	}

	/* FLAGS() says the permissions itself. */
	for (index = 0; index < script->segments.count; index++) {
		listed = zc_vec_at(&script->segments, index);
		if (listed->flags == NULL)
			continue;
		evaluate(state, listed->flags, &value);
		segment = zc_vec_at(&state->ctx->segments, index);
		segment->flags = (uint32_t)value.number;
	}
}

/* Without PHDRS, a new load segment wherever one cannot hold the next section. */
static void
make_load_segments(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	const struct lk_output_section *section;
	const struct lk_output_section *previous;
	struct lk_statement *statement;
	struct lk_segment *segment;
	uint64_t distance;
	uint64_t previous_distance;
	uint32_t flags;
	uint32_t previous_flags;
	size_t index;
	int placed;

	/* The sections in the order of the layout. */
	script = state->ctx->script;
	previous = NULL;
	previous_distance = 0;
	previous_flags = 0;
	for (index = 0; index < script->statements.count; index++) {
		statement = statement_at(state, index);
		placed = lk_script_is_section(statement);
		if (placed == 0)
			continue;
		statement->output->segment_index = LK_NO_SEGMENT;
		section = statement->output->section;
		if (section->size == 0)
			continue;

		/* The first one, other permissions, AT(), another distance, or a lower address. */
		flags = segment_flags(section);
		distance = section->address - statement->output->load_address;
		if (previous == NULL ||
		    flags != previous_flags ||
		    statement->output->at != NULL ||
		    distance != previous_distance ||
		    section->address < previous->address) {
			segment = zc_vec_push(&state->ctx->segments);
			segment->type = ZC_PT_LOAD;
			segment->flags = flags;
		}
		statement->output->segment_index = state->ctx->segments.count - 1;
		previous = section;
		previous_distance = distance;
		previous_flags = flags;
	}
}

/* Returns the index in PHDRS of the segment named name, which the reader has checked is there. */
static size_t
find_segment(
	const struct lk_script *script,
	const char *name)
{
	const struct lk_script_segment *segment;
	size_t index;
	int status;

	/* The names are unique. */
	for (index = 0; index < script->segments.count; index++) {
		segment = zc_vec_at(&script->segments, index);
		status = strcmp(segment->name, name);
		if (status == 0)
			return index;
	}

	/* The reader refuses a name that PHDRS does not list. */
	zc_internal_error(__FILE__, __LINE__, "a segment that PHDRS does not list");
	return LK_NO_SEGMENT;
}

/* The permissions a section needs of its segment. */
static uint32_t
segment_flags(
	const struct lk_output_section *section)
{
	uint32_t flags;

	/* Readable always, written and run as it says. */
	flags = ZC_PF_R;
	if ((section->flags & ZC_SHF_WRITE) != 0)
		flags |= ZC_PF_W;
	if ((section->flags & ZC_SHF_EXECINSTR) != 0)
		flags |= ZC_PF_X;

	/* The permissions. */
	return flags;
}

/* Every section that takes memory lies in the address space, and the whole output within what the linker makes. */
static void
check_extents(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	const struct lk_output_section *section;
	const struct lk_statement *statement;
	struct zc_loc loc;
	uint64_t low;
	uint64_t high;
	uint64_t load_high;
	uint64_t end;
	uint64_t load_end;
	size_t index;
	int placed;
	int shown;

	/* The ends of each section, at its address and where it is loaded. */
	script = state->ctx->script;
	low = UINT64_MAX;
	high = 0;
	load_high = 0;
	for (index = 0; index < script->statements.count; index++) {
		statement = statement_at(state, index);
		placed = lk_script_is_section(statement);
		if (placed == 0)
			continue;
		section = statement->output->section;
		if (section->size == 0)
			continue;
		end = section->address + section->size;
		load_end = statement->output->load_address + section->size;
		if (end < section->address || load_end < statement->output->load_address) {
			shown = report_at(state, statement->line, &loc);
			if (shown != 0)
				zc_error(state->ctx->diag, &loc, "the output section `%s' does not fit in the address space", section->name);
			continue;
		}
		if (section->address < low)
			low = section->address;
		if (end > high)
			high = end;
		if (load_end > load_high)
			load_high = load_end;
	}
	if (state->failed != 0 || high == 0)
		return;

	/* What a 32-bit displacement reaches from one end to the other. */
	loc.file = script->path;
	loc.line = 0;
	loc.column = 0;
	if (high - low > LK_EXTENT_MAX) {
		zc_error(state->ctx->diag, &loc, "the output is too large: it spans 0x%lx bytes", (unsigned long)(high - low));
		state->failed = 1;
		return;
	}

	/* An ELF32 output holds every address, the load addresses too, in 32 bits. */
	if (load_high > high)
		high = load_high;
	if (state->ctx->target->elf_class == ZC_ELFCLASS32 && high > LK_ADDRESS32_MAX) {
		zc_error(state->ctx->diag, &loc, "the output reaches address 0x%lx, above the 4 GiB of a 32-bit output", (unsigned long)high);
		state->failed = 1;
	}
}

/* No two sections that take memory overlap, neither where they run nor, for those with contents, where they are loaded. */
static void
check_overlaps(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	const struct lk_statement *first;
	const struct lk_statement *second;
	size_t index;
	size_t other;
	int placed;
	int shared;

	/* A script without overlaps, the usual one, needs no look at each pair. */
	shared = sections_share_memory(state);
	if (shared == 0)
		return;

	/* Each pair, the earlier one first. */
	script = state->ctx->script;
	for (index = 0; index < script->statements.count; index++) {
		second = statement_at(state, index);
		placed = lk_script_is_section(second);
		if (placed == 0 || second->output->section->size == 0)
			continue;
		for (other = 0; other < index; other++) {
			first = statement_at(state, other);
			placed = lk_script_is_section(first);
			if (placed == 0 || first->output->section->size == 0)
				continue;
			check_overlap_pair(state, first, second);
		}
	}
}

/* Tells whether some two sections of a size share a byte where they run, or two with contents where they are loaded: 1 or 0. */
static int
sections_share_memory(
	struct lk_script_state *state)
{
	const struct lk_statement *statement;
	const struct lk_output_section *section;
	struct lk_range *run;
	struct lk_range *load;
	size_t count;
	size_t run_count;
	size_t load_count;
	size_t index;
	int placed;
	int shared;

	/* The ranges of the addresses, and of the load addresses of what has contents. */
	count = state->ctx->script->statements.count;
	run = zc_xmalloc((count + 1) * sizeof(*run));
	load = zc_xmalloc((count + 1) * sizeof(*load));
	run_count = 0;
	load_count = 0;
	for (index = 0; index < count; index++) {
		statement = statement_at(state, index);
		placed = lk_script_is_section(statement);
		if (placed == 0 || statement->output->section->size == 0)
			continue;
		section = statement->output->section;
		run[run_count].start = section->address;
		run[run_count].end = section->address + section->size;
		run_count++;
		if (section->type == ZC_SHT_NOBITS)
			continue;
		load[load_count].start = statement->output->load_address;
		load[load_count].end = statement->output->load_address + section->size;
		load_count++;
	}

	/* Either kind of overlap. */
	shared = ranges_overlap(run, run_count);
	if (shared == 0)
		shared = ranges_overlap(load, load_count);
	free(load);
	free(run);
	return shared;
}

/* Tells whether two of the ranges, none of them empty, share a byte: 1 or 0 (1 also when one wraps around, which the pairs then sort out). */
static int
ranges_overlap(
	struct lk_range *ranges,
	size_t count)
{
	uint64_t end;
	size_t index;

	/* In the order of their starts, a range that begins before the furthest end so far shares a byte with an earlier one. */
	if (count != 0)
		qsort(ranges, count, sizeof(*ranges), compare_ranges);
	end = 0;
	for (index = 0; index < count; index++) {
		if (ranges[index].end < ranges[index].start || ranges[index].start < end)
			return 1;
		end = ranges[index].end;
	}

	/* None do. */
	return 0;
}

/* Orders two ranges by their starts. */
static int
compare_ranges(
	const void *left,
	const void *right)
{
	const struct lk_range *a;
	const struct lk_range *b;

	/* Equal starts share a byte whichever comes first. */
	a = left;
	b = right;
	if (a->start < b->start)
		return -1;
	if (a->start > b->start)
		return 1;
	return 0;
}

/* Refuses two sections of a size whose addresses, or load addresses of contents, share a byte. */
static void
check_overlap_pair(
	struct lk_script_state *state,
	const struct lk_statement *first,
	const struct lk_statement *second)
{
	const struct lk_output_section *a;
	const struct lk_output_section *b;
	struct zc_loc loc;
	uint64_t a_load;
	uint64_t b_load;
	int shown;

	/* Where they run; the sections' ends are known to be in the address space. */
	a = first->output->section;
	b = second->output->section;
	if (a->address < b->address + b->size && b->address < a->address + a->size) {
		shown = report_at(state, second->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the sections `%s' and `%s' overlap in address", a->name, b->name);
		return;
	}

	/* Zero-filled memory takes nothing of the load. */
	if (a->type == ZC_SHT_NOBITS || b->type == ZC_SHT_NOBITS)
		return;
	a_load = first->output->load_address;
	b_load = second->output->load_address;
	if (a_load < b_load + b->size && b_load < a_load + a->size) {
		shown = report_at(state, second->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the sections `%s' and `%s' overlap in load address", a->name, b->name);
	}
}

/* No two segments overlap either, for a segment spans the gaps between its sections and the loader fills them. */
static void
check_segment_overlaps(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	struct lk_statement *statement;
	struct lk_statement **entry;
	struct zc_vec firsts;
	unsigned char *seen;
	size_t index;
	size_t other;
	int placed;

	/* The first section of each segment in the script's order, which names it and gives its line. */
	script = state->ctx->script;
	zc_vec_init(&firsts, sizeof(struct lk_statement *));
	seen = zc_arena_alloc(&state->ctx->arena, state->ctx->segments.count + 1U, 1);
	for (index = 0; index < script->statements.count; index++) {
		statement = statement_at(state, index);
		placed = lk_script_is_section(statement);
		if (placed == 0 || statement->output->section->size == 0)
			continue;
		if (seen[statement->output->segment_index] != 0)
			continue;
		seen[statement->output->segment_index] = 1;
		entry = zc_vec_push(&firsts);
		*entry = statement;
	}

	/* Each pair, the earlier one first. */
	for (index = 1; index < firsts.count; index++) {
		for (other = 0; other < index; other++) {
			entry = zc_vec_at(&firsts, other);
			statement = *(struct lk_statement **)zc_vec_at(&firsts, index);
			check_segment_pair(state, *entry, statement);
		}
	}
	zc_vec_free(&firsts);
}

/* Refuses two segments, named by their first sections, whose memory, or whose loaded contents, share a byte. */
static void
check_segment_pair(
	struct lk_script_state *state,
	const struct lk_statement *first,
	const struct lk_statement *second)
{
	const struct lk_segment *a;
	const struct lk_segment *b;
	const char *first_name;
	const char *second_name;
	struct zc_loc loc;
	int shown;

	/* Where they run; a segment's ends are the ends of its sections, known to be in the address space. */
	a = zc_vec_at(&state->ctx->segments, first->output->segment_index);
	b = zc_vec_at(&state->ctx->segments, second->output->segment_index);
	first_name = first->output->section->name;
	second_name = second->output->section->name;
	if (a->vaddr < b->vaddr + b->memory_size && b->vaddr < a->vaddr + a->memory_size) {
		shown = report_at(state, second->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the segments of the sections `%s' and `%s' overlap in address", first_name, second_name);
		return;
	}

	/* A segment with nothing in the file loads nothing. */
	if (a->file_size == 0 || b->file_size == 0)
		return;
	if (a->paddr < b->paddr + b->file_size && b->paddr < a->paddr + a->file_size) {
		shown = report_at(state, second->line, &loc);
		if (shown != 0)
			zc_error(state->ctx->diag, &loc, "the segments of the sections `%s' and `%s' overlap in load address", first_name, second_name);
	}
}

/* An ELF32 output holds the value of every name the script assigns in 32 bits. */
static void
check_symbol_widths(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	const struct lk_symbol *symbol;
	const char *name;
	size_t index;

	/* The values the names settled on. */
	script = state->ctx->script;
	for (index = 0; index < script->assigned_names.count; index++) {
		name = *(const char **)zc_vec_at(&script->assigned_names, index);
		symbol = lk_symbol_lookup(state->ctx, name);
		if (symbol == NULL || symbol->script_defined == 0)
			continue;
		check_width(state, symbol->script_line, name, symbol->address);
	}
}

/* Refuses a value an ELF32 output would cut: one whose upper 32 bits are neither all clear nor, as of a negative number, all set. */
static void
check_width(
	struct lk_script_state *state,
	unsigned long line,
	const char *name,
	uint64_t value)
{
	struct zc_loc loc;
	uint64_t upper;
	int shown;

	/* ELF64 holds any value. */
	if (state->ctx->target->elf_class != ZC_ELFCLASS32)
		return;
	upper = value >> 32;
	if (upper == 0 || upper == UINT32_MAX)
		return;

	/* The value does not fit. */
	shown = report_at(state, line, &loc);
	if (shown != 0)
		zc_error(state->ctx->diag, &loc, "the value 0x%lx%08lx assigned to `%s' does not fit in 32 bits", (unsigned long)upper, (unsigned long)(value & UINT32_MAX), name);
}

/* Gives the segments their places and every section its offset in the file, in the order of the layout. */
static void
assign_offsets(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	struct lk_output_section *section;
	struct lk_statement *statement;
	struct lk_segment *segment;
	struct zc_elf_form form;
	struct zc_loc loc;
	uint64_t page;
	uint64_t position;
	size_t index;
	int placed;
	int shown;

	/* The headers come first, outside every segment. */
	script = state->ctx->script;
	zc_elf_form_of(state->ctx->target, &form);
	state->ctx->header_size = zc_elf_ehdr_size(&form) + (uint64_t)zc_elf_phdr_size(&form) * state->ctx->segments.count;

	/* Each segment is aligned to a page and to every section it holds; an empty one is all 0 but that. */
	page = state->ctx->target->page_size;
	for (index = 0; index < state->ctx->segments.count; index++) {
		segment = zc_vec_at(&state->ctx->segments, index);
		segment->align = page;
	}
	for (index = 0; index < script->statements.count; index++) {
		statement = statement_at(state, index);
		placed = lk_script_is_section(statement);
		if (placed == 0 || statement->output->section->size == 0)
			continue;
		segment = zc_vec_at(&state->ctx->segments, statement->output->segment_index);
		if (statement->output->section->align > segment->align)
			segment->align = statement->output->section->align;
	}

	/* A segment starts at the first offset after the last that agrees with its address. */
	position = state->ctx->header_size;
	for (index = 0; index < script->statements.count; index++) {
		statement = statement_at(state, index);
		placed = lk_script_is_section(statement);
		if (placed == 0)
			continue;
		section = statement->output->section;
		if (section->size == 0) {
			section->offset = position;
			continue;
		}
		segment = zc_vec_at(&state->ctx->segments, statement->output->segment_index);
		if (segment->memory_size == 0) {
			segment->offset = position + ((section->address - position) & (segment->align - 1U));
			segment->vaddr = section->address;
			segment->paddr = statement->output->load_address;
		}

		/* Contents take file room up to their end; zero-filled memory only takes the place the contents reached. */
		if (section->type != ZC_SHT_NOBITS) {
			section->offset = segment->offset + (section->address - segment->vaddr);
			segment->file_size = section->address + section->size - segment->vaddr;
		} else {
			section->offset = segment->offset + segment->file_size;
		}
		segment->memory_size = section->address + section->size - segment->vaddr;

		/* The file is limited as the address space of one output is. */
		position = segment->offset + segment->file_size;
		if (position > LK_EXTENT_MAX) {
			shown = report_at(state, statement->line, &loc);
			if (shown != 0)
				zc_error(state->ctx->diag, &loc, "the output file is too large: 0x%lx bytes", (unsigned long)position);
			return;
		}
	}
}

/* Leaves each symbol of the script in the section its value lies in, as an offset in it. */
static void
finish_symbols(
	struct lk_script_state *state)
{
	const struct lk_script *script;
	struct lk_output_section *section;
	struct lk_symbol *symbol;
	const char *name;
	uint64_t address;
	size_t index;

	/* A mark stays only while the value lies in the section, its end included. */
	script = state->ctx->script;
	for (index = 0; index < script->assigned_names.count; index++) {
		name = *(const char **)zc_vec_at(&script->assigned_names, index);
		symbol = lk_symbol_lookup(state->ctx, name);
		if (symbol == NULL || symbol->script_defined == 0)
			continue;
		address = symbol->address;
		section = symbol->synthetic_section;
		if (section != NULL) {
			if (section->size == 0 || address < section->address || address > section->address + section->size)
				section = NULL;
		}
		symbol->synthetic_section = section;
		symbol->value = address;
		if (section != NULL)
			symbol->value = address - section->address;
	}
}

/* The program starts at the entry symbol, or at 0 without one. */
static void
set_entry(
	struct lk_ctx *ctx)
{
	const struct lk_symbol *symbol;
	const char *name;

	/* As the layout without a script does. */
	ctx->entry = 0;
	name = lk_entry_name(ctx);
	if (name == NULL)
		return;
	symbol = lk_symbol_lookup(ctx, name);
	if (symbol != NULL)
		ctx->entry = symbol->address;
}

/* Rounds value up to align, a power of two: 0, or -1 when the result would not be in the address space. */
static int
round_up(
	uint64_t value,
	uint64_t align,
	uint64_t *result)
{
	/* A multiple already stands. */
	*result = value;
	if ((value & (align - 1U)) == 0)
		return 0;

	/* The next multiple, which may be past the last address. */
	*result = (value | (align - 1U)) + 1U;
	if (*result == 0)
		return -1;

	/* Succeeded: rounded up. */
	return 0;
}

/* Returns the statement of the output section named name, or NULL. */
static struct lk_statement *
find_section(
	const struct lk_script_state *state,
	const char *name)
{
	struct lk_statement *statement;
	size_t index;
	int placed;
	int status;

	/* /DISCARD/ is no section. */
	for (index = 0; index < state->ctx->script->statements.count; index++) {
		statement = statement_at(state, index);
		placed = lk_script_is_section(statement);
		if (placed == 0)
			continue;
		status = strcmp(statement->output->name, name);
		if (status == 0)
			return statement;
	}

	/* No section has the name. */
	return NULL;
}

/* Returns a statement of the script by its index. */
static struct lk_statement *
statement_at(
	const struct lk_script_state *state,
	size_t index)
{
	/* The list holds pointers. */
	return *(struct lk_statement **)zc_vec_at(&state->ctx->script->statements, index);
}

/* Says, once for a section, that it runs past the address space. */
static void
report_overflow(
	struct lk_script_state *state,
	const struct lk_statement *statement)
{
	struct zc_loc loc;
	int shown;

	/* The members after the first that fails would say the same. */
	if (state->overflowed != 0)
		return;
	state->overflowed = 1;
	shown = report_at(state, statement->line, &loc);
	if (shown != 0)
		zc_error(state->ctx->diag, &loc, "the output section `%s' does not fit in the address space", statement->output->name);
}

/* Tells whether an error is shown now, giving its place in the script: 1 or 0. */
static int
report_at(
	struct lk_script_state *state,
	unsigned long line,
	struct zc_loc *loc)
{
	/* Before the last walk the values are not settled. */
	if (state->report == 0)
		return 0;
	state->failed = 1;

	/* A section the linker added has no line, and only the file is named. */
	loc->file = state->ctx->script->path;
	loc->line = line;
	loc->column = 0;
	return 1;
}
