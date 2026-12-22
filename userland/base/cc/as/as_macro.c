/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The assembler's text blocks: .macro and .endm, .rept, .irp and .irpc
 * with .endr, .exitm and .purgem.
 *
 * A block is recorded statement by statement, as the core splits the lines,
 * until the directive that ends it; blocks of its own family nested inside
 * are counted and recorded as text.  A macro is kept until it is called; the
 * other blocks are expanded where they end.  An expansion is text again: its
 * statements go back through the core, so that they can define and call
 * macros and open blocks of their own.
 *
 * The rules follow the GNU assembler and LLVM's without .altmacro: \name is
 * an argument, \() is nothing and \@ is the number of macro expansions so
 * far; arguments are separated by commas, or by blanks that do not sit next
 * to an operator; an argument that is one string loses its outer quotes;
 * names are matched exactly.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "as/as.h"

/* How deep expansions may nest; a macro that calls itself without end stops here. */
#define AS_EXPANSION_DEPTH_MAX 100U

/* The kinds of block that can be recorded. */
#define AS_BLOCK_MACRO	1U
#define AS_BLOCK_REPT	2U
#define AS_BLOCK_IRP	3U
#define AS_BLOCK_IRPC	4U

/*
 * The families of directive that count nesting: a .macro block ends with
 * .endm, and a .rept, .irp or .irpc block ends with .endr.  A word of the
 * other family inside a block is only text of the body.
 */
#define AS_FAMILY_MACRO	1U
#define AS_FAMILY_REPEAT	2U

/*
 * A piece of text that points into some other buffer: an argument of a
 * call, a value of .irp, or the name of a parameter.
 */
struct as_arg {
	const char *text;
	size_t length;
};

/*
 * One parameter of a macro, as the .macro line declared it.  The macro
 * owns the default text.
 */
struct as_macro_param {
	const char *name;		/* interned */
	size_t length;
	char *default_text;		/* malloc'd, or NULL */
	size_t default_length;
	int required;			/* :req */
	int vararg;			/* :vararg, the last parameter only */
};

/*
 * One statement of a recorded body.  The place it came from is kept so that
 * an error in an expansion points at the line of the body.
 */
struct as_body_line {
	size_t offset;			/* in the body text */
	size_t length;
	struct zc_loc loc;
};

/*
 * A recorded body: the text of its statements and where each came from.
 * Whoever holds the body frees it.
 */
struct as_body {
	struct zc_buf text;
	struct zc_vec lines;		/* struct as_body_line */
};

/*
 * A macro, kept in the assembly's table from its .endm until the assembly
 * ends.  After .purgem the slot stays and is marked undefined, because the
 * name table cannot forget a key.
 */
struct as_macro {
	const char *name;		/* interned */
	int defined;			/* 0 after .purgem */
	struct zc_vec params;		/* struct as_macro_param */
	struct as_body body;
	struct zc_loc loc;
};

/*
 * The block being recorded, from its opening directive to the directive
 * that ends it.  There is at most one at a time: blocks nested inside are
 * only counted.
 */
struct as_block {
	unsigned kind;			/* AS_BLOCK_* */
	unsigned depth;			/* blocks of the same family open inside */
	unsigned level;			/* the expansion depth it was opened at */
	int failed;			/* the opening directive was in error: the body is skipped */
	struct zc_loc loc;
	struct as_macro macro;		/* MACRO: the macro being defined (its body is body) */
	uint64_t count;			/* REPT: how many times */
	char *header;			/* IRP, IRPC: the directive's operands, malloc'd */
	struct as_arg symbol;		/* IRP, IRPC: the parameter's name, points into header */
	struct zc_vec values;		/* IRP, IRPC: struct as_arg into header */
	struct as_body body;
};

/*
 * One name that a body may use as \name, with the text it stands for.  The
 * binding owns the copy of a default value, because the expansion may purge
 * or redefine the macro the default came from.
 */
struct as_binding {
	struct as_arg name;
	struct as_arg value;
	char *owned;			/* malloc'd copy of a default value, or NULL */
	int given;			/* the call supplied this parameter */
};

/*
 * What one run of a body needs: the names it replaces, and the facts the
 * replacement and the diagnostics use.  It lives for one run.
 */
struct as_expansion {
	const struct as_binding *bindings;
	size_t count;
	int substitute;			/* 0 for .rept: the body is run as written */
	int is_macro;			/* \@ is replaced */
	unsigned long number;		/* the value of \@ */
	const char *macro_name;		/* for the note after an error, or NULL */
	struct zc_loc call;		/* where the call or the block was */
};

/*
 * The kinds of conditional directive.  The .if family opens a conditional,
 * .elseif and .else start its next branch and .endif closes it.
 */
#define AS_COND_IF	1U	/* an expression compared with zero */
#define AS_COND_IFDEF	2U	/* a symbol defined or not */
#define AS_COND_IFB	3U	/* operands blank or not */
#define AS_COND_IFC	4U	/* two pieces of text the same or not */
#define AS_COND_IFEQS	5U	/* two strings the same or not */
#define AS_COND_ELSEIF	6U
#define AS_COND_ELSE	7U
#define AS_COND_ENDIF	8U

/* How the value of an expression is compared with zero (AS_COND_IF and AS_COND_ELSEIF). */
#define AS_TEST_NE	1U
#define AS_TEST_EQ	2U
#define AS_TEST_GE	3U
#define AS_TEST_GT	4U
#define AS_TEST_LE	5U
#define AS_TEST_LT	6U

/*
 * One conditional directive.  sense is the comparison for an expression,
 * and for the other tests 1 when a true test assembles the branch, 0 when
 * a false one does.
 */
struct as_cond_directive {
	const char *name;		/* without the dot */
	unsigned kind;			/* AS_COND_* */
	unsigned sense;
};

/*
 * One open conditional, from its .if to its .endif.  A conditional opened
 * where statements are skipped is skipped whole: it starts as taken.
 */
struct as_cond {
	const char *name;		/* the directive that opened it, without the dot (static) */
	int active;			/* the statements of the present branch are assembled */
	int taken;			/* a branch was assembled, or none may be: later branches are skipped */
	int else_seen;			/* .else was seen */
	unsigned level;			/* the expansion depth it was opened at */
	struct zc_loc loc;		/* the opening directive */
};

/* The conditional directives, by name without the dot.  It is constant and lives as long as the program. */
static const struct as_cond_directive as_cond_directives[] = {
	{ "if", AS_COND_IF, AS_TEST_NE },
	{ "ifne", AS_COND_IF, AS_TEST_NE },
	{ "ifeq", AS_COND_IF, AS_TEST_EQ },
	{ "ifge", AS_COND_IF, AS_TEST_GE },
	{ "ifgt", AS_COND_IF, AS_TEST_GT },
	{ "ifle", AS_COND_IF, AS_TEST_LE },
	{ "iflt", AS_COND_IF, AS_TEST_LT },
	{ "ifdef", AS_COND_IFDEF, 1 },
	{ "ifndef", AS_COND_IFDEF, 0 },
	{ "ifnotdef", AS_COND_IFDEF, 0 },
	{ "ifb", AS_COND_IFB, 1 },
	{ "ifnb", AS_COND_IFB, 0 },
	{ "ifc", AS_COND_IFC, 1 },
	{ "ifnc", AS_COND_IFC, 0 },
	{ "ifeqs", AS_COND_IFEQS, 1 },
	{ "ifnes", AS_COND_IFEQS, 0 },
	{ "elseif", AS_COND_ELSEIF, AS_TEST_NE },
	{ "else", AS_COND_ELSE, 0 },
	{ "endif", AS_COND_ENDIF, 0 },
	{ NULL, 0, 0 }
};

static void as_body_init(struct as_body *body);
static void as_body_free(struct as_body *body);
static void as_body_add(struct as_body *body, const char *text, size_t length, const struct zc_loc *loc);
static void as_macro_free(struct as_macro *macro);
static void as_block_free(struct as_block *block);
static void as_block_discard(struct as_ctx *ctx);
static const char *as_block_directive_name(unsigned kind);
static int as_is_name_start(int c);
static int as_is_name_char(int c);
static int as_is_operator(int c);
static int as_is_blank_char(int c);
static size_t as_skip_blanks(const char *text, size_t length, size_t index);
static size_t as_name_end(const char *text, size_t length, size_t index);
static size_t as_trim_end(const char *text, size_t end);
static size_t as_scan_arg(const char *text, size_t length, size_t index);
static void as_split_args(const char *text, size_t length, struct zc_vec *args);
static int as_first_word(const char *text, size_t length, size_t *start, size_t *word_length);
static unsigned as_block_family(const char *word, size_t length, int *closes);
static int as_word_is(const char *word, size_t length, const char *name);
static int as_open_macro(struct as_ctx *ctx, struct as_block *block, const char *text, size_t length);
static int as_open_param(struct as_ctx *ctx, struct as_block *block, const char *text, size_t length, size_t *index);
static int as_open_rept(struct as_ctx *ctx, struct as_block *block, const char *text, size_t length);
static int as_open_irp(struct as_ctx *ctx, struct as_block *block, const char *text, size_t length);
static int as_block_end(struct as_ctx *ctx);
static int as_define_macro(struct as_ctx *ctx, struct as_block *block);
static int as_repeat_block(struct as_ctx *ctx, struct as_block *block);
static int as_irp_block(struct as_ctx *ctx, struct as_block *block);
static int as_purgem(struct as_ctx *ctx, const char *text, size_t length);
static int as_read_args(struct as_ctx *ctx, const struct as_macro *macro, const char *text, size_t length, struct as_binding *bindings);
static void as_unquote(struct as_arg *value);
static int as_bind_keyword(const struct as_arg *arg, struct as_binding *bindings, size_t count);
static void as_bindings_free(struct as_binding *bindings, size_t count);
static void as_substitute(struct zc_buf *out, const char *text, size_t length, const struct as_expansion *expansion);
static int as_run_body(struct as_ctx *ctx, const struct as_body *body, const struct as_expansion *expansion);
static const struct as_cond_directive *as_cond_find(const char *name, size_t length);
static int as_cond_apply(struct as_ctx *ctx, const struct as_cond_directive *entry, const char *text, size_t length);
static void as_cond_open(struct as_ctx *ctx, const struct as_cond_directive *entry, int active, int taken);
static int as_cond_test(struct as_ctx *ctx, const struct as_cond_directive *entry, const char *text, size_t length, int *truth);
static int as_cond_expr(struct as_ctx *ctx, const struct as_cond_directive *entry, const char *text, size_t length, int *truth);
static int as_cond_defined(struct as_ctx *ctx, const struct as_cond_directive *entry, const char *text, size_t length, int *truth);
static int as_cond_same_text(struct as_ctx *ctx, const struct as_cond_directive *entry, const char *text, size_t length, int *truth);
static int as_cond_same_string(struct as_ctx *ctx, const struct as_cond_directive *entry, const char *text, size_t length, int *truth);
static size_t as_string_end(const char *text, size_t length, size_t index);
static int as_cond_close_level(struct as_ctx *ctx, unsigned level, int quietly);

/*
 * Initializes the tables of an assembly.
 */
void
as_macro_init(
	struct as_ctx *ctx)
{
	/* Starts with no macro, no block being recorded and no expansion running. */
	zc_vec_init(&ctx->macros, sizeof(struct as_macro));
	zc_hash_init(&ctx->macro_index);
	ctx->block = NULL;
	ctx->expansion_depth = 0;
	ctx->noted_errors = 0;
	ctx->macro_count = 0;
	ctx->exit_macro = 0;
	zc_vec_init(&ctx->conds, sizeof(struct as_cond));
}

/*
 * Frees the tables of an assembly.
 */
void
as_macro_free_all(
	struct as_ctx *ctx)
{
	struct as_macro *macro;
	size_t index;

	/* Frees the body and the parameters of every macro. */
	for (index = 0;
	     index < ctx->macros.count;
	     index++) {
		macro = zc_vec_at(&ctx->macros, index);
		as_macro_free(macro);
	}
	zc_vec_free(&ctx->macros);
	zc_hash_free(&ctx->macro_index);

	/* Frees a block that was still being recorded. */
	as_block_discard(ctx);
	zc_vec_free(&ctx->conds);
}

/*
 * Reports a block still open at the end of the source.
 */
void
as_macro_finish(
	struct as_ctx *ctx)
{
	const struct as_cond *cond;
	const char *closer;

	/* Names the opening directive of a block left open and the one that was missing, and drops the block. */
	if (ctx->block != NULL) {
		closer = "endr";
		if (ctx->block->kind == AS_BLOCK_MACRO)
			closer = "endm";
		zc_error(ctx->diag, &ctx->block->loc, "'.%s' without '.%s'", as_block_directive_name(ctx->block->kind), closer);
		as_block_discard(ctx);
	}

	/* Names the innermost conditional left open, and forgets them all. */
	if (ctx->conds.count > 0) {
		cond = zc_vec_at(&ctx->conds, ctx->conds.count - 1);
		zc_error(ctx->diag, &cond->loc, "'.%s' without '.endif'", cond->name);
		zc_vec_truncate(&ctx->conds, 0);
	}
}

/*
 * Takes a statement into the block being recorded: 1 when a block is open
 * (the statement was taken), 0 when none is, -1 after a diagnostic.
 */
int
as_macro_record(
	struct as_ctx *ctx,
	const char *text,
	size_t length)
{
	struct as_block *block;
	size_t start;
	size_t word_length;
	size_t after;
	unsigned family;
	unsigned block_family;
	int closes;
	int found;
	int status;

	block = ctx->block;

	/* Without a block open the statement is an ordinary one. */
	if (block == NULL)
		return 0;

	/* A statement of nothing but blanks adds nothing to the body. */
	after = as_skip_blanks(text, length, 0);
	if (after >= length)
		return 1;

	/* Finds the word that says whether the statement opens or closes a block. */
	family = 0;
	closes = 0;
	found = as_first_word(text, length, &start, &word_length);
	if (found)
		family = as_block_family(text + start, word_length, &closes);

	/* A word of the other family is body text; only the block's own family is counted. */
	block_family = AS_FAMILY_REPEAT;
	if (block->kind == AS_BLOCK_MACRO)
		block_family = AS_FAMILY_MACRO;
	if (family != block_family)
		family = 0;

	/* A block of the same family nested inside makes the next closing word belong to it. */
	if (family != 0 && !closes) {
		block->depth++;
		as_body_add(&block->body, text, length, &ctx->loc);
		return 1;
	}

	/* A closing word of a nested block is body text. */
	if (family != 0 && block->depth > 0) {
		block->depth--;
		as_body_add(&block->body, text, length, &ctx->loc);
		return 1;
	}

	/* Anything that does not close the block is body text. */
	if (family == 0) {
		as_body_add(&block->body, text, length, &ctx->loc);
		return 1;
	}

	/* The closing word of the block itself: nothing may follow it. */
	status = 1;
	after = as_skip_blanks(text, length, start + word_length);
	if (after < length) {
		zc_error(ctx->diag, &ctx->loc, "junk at the end of the statement");
		status = -1;
	}

	/* Ends the block: defines the macro or expands the repetition, even after the junk. */
	if (as_block_end(ctx) != 0)
		status = -1;

	/* Succeeded when no diagnostic was written: the statement was the end of the block. */
	return status;
}

/*
 * Carries out a block directive (name without the dot) whose operands are
 * the length bytes at text: 1 handled, 0 not a block directive, -1 after a
 * diagnostic.
 */
int
as_macro_directive(
	struct as_ctx *ctx,
	const char *name,
	const char *text,
	size_t length)
{
	const struct as_cond_directive *cond;
	struct as_block *block;
	size_t name_length;
	unsigned kind;
	int status;

	name_length = strlen(name);

	/* A conditional directive opens, continues or closes a conditional. */
	cond = as_cond_find(name, name_length);
	if (cond != NULL) {
		status = as_cond_apply(ctx, cond, text, length);
		if (status != 0)
			return -1;
		return 1;
	}

	/* A closing directive with nothing open is a mistake. */
	if (as_word_is(name, name_length, "endm")) {
		zc_error(ctx->diag, &ctx->loc, "'.endm' without '.macro'");
		return -1;
	}
	if (as_word_is(name, name_length, "endr")) {
		zc_error(ctx->diag, &ctx->loc, "'.endr' without '.rept', '.irp' or '.irpc'");
		return -1;
	}

	/* Leaves the innermost expansion: the rest of its body, and of its repetitions, is skipped. */
	if (as_word_is(name, name_length, "exitm")) {
		if (ctx->expansion_depth == 0) {
			zc_error(ctx->diag, &ctx->loc, "'.exitm' outside a macro");
			return -1;
		}
		ctx->exit_macro = 1;
		return 1;
	}

	/* Forgets a macro. */
	if (as_word_is(name, name_length, "purgem")) {
		status = as_purgem(ctx, text, length);
		if (status != 0)
			return -1;
		return 1;
	}

	/* Finds out which kind of block the directive opens. */
	kind = 0;
	if (as_word_is(name, name_length, "macro"))
		kind = AS_BLOCK_MACRO;
	else if (as_word_is(name, name_length, "rept"))
		kind = AS_BLOCK_REPT;
	else if (as_word_is(name, name_length, "irp"))
		kind = AS_BLOCK_IRP;
	else if (as_word_is(name, name_length, "irpc"))
		kind = AS_BLOCK_IRPC;

	/* Any other directive belongs to the target or the core. */
	if (kind == 0)
		return 0;

	/* Starts the block, which is empty until its statements are recorded. */
	block = zc_xmalloc(sizeof(*block));
	memset(block, 0, sizeof(*block));
	as_body_init(&block->body);
	as_body_init(&block->macro.body);
	zc_vec_init(&block->values, sizeof(struct as_arg));
	zc_vec_init(&block->macro.params, sizeof(struct as_macro_param));
	block->kind = kind;
	block->loc = ctx->loc;
	block->level = ctx->expansion_depth;

	/* Reads the operands of the opening directive. */
	if (kind == AS_BLOCK_MACRO)
		status = as_open_macro(ctx, block, text, length);
	else if (kind == AS_BLOCK_REPT)
		status = as_open_rept(ctx, block, text, length);
	else
		status = as_open_irp(ctx, block, text, length);

	/*
	 * The body is recorded even after an error in the opening line, so that
	 * it is skipped and not assembled as if it stood on its own.
	 */
	if (status != 0)
		block->failed = 1;
	ctx->block = block;
	if (status != 0)
		return -1;

	/* Succeeded: the block is open. */
	return 1;
}

/*
 * Expands the macro called name with the operands at text: 1 expanded, 0
 * no such macro, -1 after a diagnostic.
 */
int
as_macro_call(
	struct as_ctx *ctx,
	const char *name,
	size_t name_length,
	const char *text,
	size_t length)
{
	struct as_macro *macro;
	const struct as_macro_param *param;
	struct as_binding *bindings;
	struct as_expansion expansion;
	struct as_body body;
	const struct as_body_line *line;
	struct as_body_line *copy;
	struct zc_loc call;
	void *found;
	size_t count;
	size_t index;
	int status;

	/* Finds the macro; a name that was never defined, or was purged, is not a call. */
	found = zc_hash_get(&ctx->macro_index, name, name_length);
	if (found == NULL)
		return 0;
	macro = zc_vec_at(&ctx->macros, (size_t)found - 1);
	if (!macro->defined)
		return 0;

	/* Starts a binding for every parameter, holding a copy of its default value. */
	count = macro->params.count;
	bindings = zc_xmalloc((count + 1) * sizeof(*bindings));
	for (index = 0;
	     index < count;
	     index++) {
		param = zc_vec_at(&macro->params, index);
		memset(&bindings[index], 0, sizeof(bindings[index]));
		bindings[index].name.text = param->name;
		bindings[index].name.length = param->length;
		if (param->default_text != NULL)
			bindings[index].owned = zc_xstrndup(param->default_text, param->default_length);
		else
			bindings[index].owned = zc_xstrndup("", 0);
		bindings[index].value.text = bindings[index].owned;
		bindings[index].value.length = param->default_length;
	}

	/* Reads the arguments of the call into the bindings. */
	status = as_read_args(ctx, macro, text, length, bindings);
	if (status != 0) {
		as_bindings_free(bindings, count);
		return -1;
	}

	/*
	 * Copies the body: a statement of the expansion may redefine or purge
	 * this macro, which would free the body that is being run.
	 */
	as_body_init(&body);
	zc_buf_append(&body.text, macro->body.text.data, macro->body.text.length);
	for (index = 0;
	     index < macro->body.lines.count;
	     index++) {
		line = zc_vec_at(&macro->body.lines, index);
		copy = zc_vec_push(&body.lines);
		*copy = *line;
	}

	/* Describes the expansion: \@ is the number of expansions before this one. */
	call = ctx->loc;
	memset(&expansion, 0, sizeof(expansion));
	expansion.bindings = bindings;
	expansion.count = count;
	expansion.substitute = 1;
	expansion.is_macro = 1;
	expansion.number = ctx->macro_count;
	expansion.macro_name = macro->name;
	expansion.call = call;
	ctx->macro_count++;

	/* Runs the body; .exitm inside it ends only this expansion. */
	status = as_run_body(ctx, &body, &expansion);
	ctx->exit_macro = 0;
	ctx->loc = call;

	/* Releases what the expansion held. */
	as_body_free(&body);
	as_bindings_free(bindings, count);
	if (status != 0)
		return -1;

	/* Succeeded: the macro was expanded. */
	return 1;
}

/*
 * Passes over a statement that an .if made false, carrying out only the
 * conditional directives: 1 when the statement was taken (skipped or
 * carried out), 0 when statements are being assembled, -1 after a
 * diagnostic.
 */
int
as_cond_skip(
	struct as_ctx *ctx,
	const char *text,
	size_t length)
{
	const struct as_cond *cond;
	const struct as_cond_directive *entry;
	size_t start;
	size_t word_length;
	size_t after;
	int found;
	int status;

	/* Outside a conditional, or in a branch that is assembled, the statement is an ordinary one. */
	if (ctx->conds.count == 0)
		return 0;
	cond = zc_vec_at(&ctx->conds, ctx->conds.count - 1);
	if (cond->active)
		return 0;

	/* Only a conditional directive is looked at; its labels are skipped with the rest. */
	found = as_first_word(text, length, &start, &word_length);
	if (!found)
		return 1;
	if (word_length < 2 || text[start] != '.')
		return 1;
	entry = as_cond_find(text + start + 1, word_length - 1);
	if (entry == NULL)
		return 1;

	/* Carries out the directive on the operands after its name. */
	after = start + word_length;
	status = as_cond_apply(ctx, entry, text + after, length - after);
	if (status != 0)
		return -1;

	/* Succeeded: the statement was taken. */
	return 1;
}

/*
 * Finds the conditional directive of the name (without the dot), or NULL.
 */
static const struct as_cond_directive *
as_cond_find(
	const char *name,
	size_t length)
{
	const struct as_cond_directive *entry;
	int same;

	/* Looks the name up in the table. */
	for (entry = as_cond_directives;
	     entry->name != NULL;
	     entry++) {
		same = as_word_is(name, length, entry->name);
		if (same)
			return entry;
	}

	/* Any other name is not a conditional directive. */
	return NULL;
}

/*
 * Carries out a conditional directive whose operands are the length bytes
 * at text.  0, or -1 after a diagnostic.
 */
static int
as_cond_apply(
	struct as_ctx *ctx,
	const struct as_cond_directive *entry,
	const char *text,
	size_t length)
{
	struct as_cond *cond;
	size_t after;
	int enclosing;
	int truth;
	int status;

	/* The .if family opens a conditional. */
	if (entry->kind != AS_COND_ELSEIF && entry->kind != AS_COND_ELSE && entry->kind != AS_COND_ENDIF) {
		/* Inside a skipped branch the whole conditional is skipped, and its test is not read. */
		enclosing = 1;
		if (ctx->conds.count > 0) {
			cond = zc_vec_at(&ctx->conds, ctx->conds.count - 1);
			enclosing = cond->active;
		}
		if (!enclosing) {
			as_cond_open(ctx, entry, 0, 1);
			return 0;
		}

		/* A test in error skips every branch, so that the .endif still matches. */
		status = as_cond_test(ctx, entry, text, length, &truth);
		if (status != 0) {
			as_cond_open(ctx, entry, 0, 1);
			return -1;
		}
		as_cond_open(ctx, entry, truth, truth);
		return 0;
	}

	/* The other directives belong to a conditional opened in the same expansion. */
	cond = NULL;
	if (ctx->conds.count > 0)
		cond = zc_vec_at(&ctx->conds, ctx->conds.count - 1);
	if (cond == NULL || cond->level != ctx->expansion_depth) {
		zc_error(ctx->diag, &ctx->loc, "'.%s' without '.if'", entry->name);
		return -1;
	}

	/* .elseif tests only when no branch before it was assembled. */
	if (entry->kind == AS_COND_ELSEIF) {
		if (cond->else_seen) {
			zc_error(ctx->diag, &ctx->loc, "'.elseif' after '.else'");
			cond->active = 0;
			cond->taken = 1;
			return -1;
		}
		if (cond->taken) {
			cond->active = 0;
			return 0;
		}
		status = as_cond_test(ctx, entry, text, length, &truth);
		cond = zc_vec_at(&ctx->conds, ctx->conds.count - 1);
		if (status != 0) {
			cond->taken = 1;
			return -1;
		}
		cond->active = truth;
		cond->taken = truth;
		return 0;
	}

	/* .else assembles its branch when no branch before it was; .endif closes the conditional. */
	status = 0;
	if (entry->kind == AS_COND_ELSE) {
		if (cond->else_seen) {
			zc_error(ctx->diag, &ctx->loc, "'.else' after '.else'");
			status = -1;
		}
		cond->active = !cond->taken;
		cond->taken = 1;
		cond->else_seen = 1;
	} else {
		zc_vec_truncate(&ctx->conds, ctx->conds.count - 1);
	}

	/* Nothing may follow either of them. */
	after = as_skip_blanks(text, length, 0);
	if (after < length) {
		zc_error(ctx->diag, &ctx->loc, "junk at the end of the statement");
		status = -1;
	}

	/* Reports whether the directive was written correctly; the conditional moved on either way. */
	return status;
}

/*
 * Opens a conditional at the present place and expansion depth.
 */
static void
as_cond_open(
	struct as_ctx *ctx,
	const struct as_cond_directive *entry,
	int active,
	int taken)
{
	struct as_cond *cond;

	cond = zc_vec_push(&ctx->conds);
	cond->name = entry->name;
	cond->active = active;
	cond->taken = taken;
	cond->else_seen = 0;
	cond->level = ctx->expansion_depth;
	cond->loc = ctx->loc;
}

/*
 * Works out the test of an .if or an .elseif: *truth is 1 when its branch
 * is assembled.  0, or -1 after a diagnostic.
 */
static int
as_cond_test(
	struct as_ctx *ctx,
	const struct as_cond_directive *entry,
	const char *text,
	size_t length,
	int *truth)
{
	size_t after;
	int blank;

	*truth = 0;

	/* An expression, a symbol, or text. */
	if (entry->kind == AS_COND_IF || entry->kind == AS_COND_ELSEIF)
		return as_cond_expr(ctx, entry, text, length, truth);
	if (entry->kind == AS_COND_IFDEF)
		return as_cond_defined(ctx, entry, text, length, truth);
	if (entry->kind == AS_COND_IFC)
		return as_cond_same_text(ctx, entry, text, length, truth);
	if (entry->kind == AS_COND_IFEQS)
		return as_cond_same_string(ctx, entry, text, length, truth);

	/* .ifb and .ifnb: whether anything but blanks follows the directive. */
	after = as_skip_blanks(text, length, 0);
	blank = after >= length;
	*truth = blank == (int)entry->sense;
	return 0;
}

/*
 * Compares the expression of .if, .elseif and the .ifeq family with zero.
 * 0, or -1 after a diagnostic.
 */
static int
as_cond_expr(
	struct as_ctx *ctx,
	const struct as_cond_directive *entry,
	const char *text,
	size_t length,
	int *truth)
{
	struct as_lexer lex;
	struct as_expr expr;
	int status;
	int at_end;

	/* Reads the expression, which must be the whole of the operands. */
	as_lex_init(&lex, text, length, &ctx->loc, ctx->diag);
	status = as_parse_expr(ctx, &lex, &expr);
	at_end = 0;
	if (status == 0)
		at_end = as_lex_at_end(&lex);
	as_lex_free(&lex);
	if (status != 0)
		return -1;
	if (!at_end) {
		zc_error(ctx->diag, &ctx->loc, "junk at the end of the statement");
		return -1;
	}

	/*
	 * The value must be known now.  Where the CPU assembles in passes, a
	 * value that depends on the layout could choose another branch in the
	 * next pass, and change the numbers of the relax items with it.
	 */
	if (!expr.is_constant || (expr.layout_constant && ctx->relax != NULL)) {
		zc_error(ctx->diag, &ctx->loc, "the expression of '.%s' must be a constant known before the layout", entry->name);
		return -1;
	}

	/* Compares the value with zero. */
	if (entry->sense == AS_TEST_NE)
		*truth = expr.value != 0;
	else if (entry->sense == AS_TEST_EQ)
		*truth = expr.value == 0;
	else if (entry->sense == AS_TEST_GE)
		*truth = expr.value >= 0;
	else if (entry->sense == AS_TEST_GT)
		*truth = expr.value > 0;
	else if (entry->sense == AS_TEST_LE)
		*truth = expr.value <= 0;
	else
		*truth = expr.value < 0;

	/* Succeeded: the test is known. */
	return 0;
}

/*
 * Tells whether the symbol named by .ifdef, .ifndef or .ifnotdef has been
 * defined.  The symbol is only looked up: a name that was never seen is not
 * made a symbol.  0, or -1 after a diagnostic.
 */
static int
as_cond_defined(
	struct as_ctx *ctx,
	const struct as_cond_directive *entry,
	const char *text,
	size_t length,
	int *truth)
{
	const struct as_symbol *symbol;
	struct as_lexer lex;
	struct as_token token;
	void *found;
	int defined;
	int status;
	int at_end;

	/* Reads the name, which must be the whole of the operands. */
	as_lex_init(&lex, text, length, &ctx->loc, ctx->diag);
	status = as_lex_next(&lex, &token);
	at_end = 0;
	if (status == 0 && token.kind == AS_TOK_NAME)
		at_end = as_lex_at_end(&lex);
	as_lex_free(&lex);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME) {
		zc_error(ctx->diag, &ctx->loc, "expected a symbol name after '.%s'", entry->name);
		return -1;
	}
	if (!at_end) {
		zc_error(ctx->diag, &ctx->loc, "junk at the end of the statement");
		return -1;
	}

	/* A symbol is defined once it has a place or a value. */
	defined = 0;
	found = zc_hash_get(&ctx->symbol_index, token.text, token.length);
	if (found != NULL) {
		symbol = zc_vec_at(&ctx->symbols, (size_t)found - 1);
		defined = symbol->defined;
	}
	*truth = defined == (int)entry->sense;

	/* Succeeded: the test is known. */
	return 0;
}

/*
 * Compares the two pieces of text of .ifc and .ifnc: the first ends at the
 * first comma outside a string, the second at the end of the statement, and
 * the blanks around each are not compared.  0, or -1 after a diagnostic.
 */
static int
as_cond_same_text(
	struct as_ctx *ctx,
	const struct as_cond_directive *entry,
	const char *text,
	size_t length,
	int *truth)
{
	size_t index;
	size_t first_start;
	size_t first_end;
	size_t second_start;
	size_t second_end;
	int same;

	/* Finds the comma, passing over strings whole. */
	index = 0;
	while (index < length && text[index] != ',') {
		if (text[index] == '"') {
			index = as_string_end(text, length, index);
			continue;
		}
		index++;
	}
	if (index >= length) {
		zc_error(ctx->diag, &ctx->loc, "expected ',' between the operands of '.%s'", entry->name);
		return -1;
	}

	/* Trims the blanks from both pieces. */
	first_start = as_skip_blanks(text, index, 0);
	first_end = as_trim_end(text, index);
	second_start = as_skip_blanks(text, length, index + 1);
	second_end = as_trim_end(text, length);
	if (second_end < second_start)
		second_end = second_start;

	/* The pieces are the same when they have the same bytes. */
	same = 0;
	if (first_end - first_start == second_end - second_start)
		same = memcmp(text + first_start, text + second_start, first_end - first_start) == 0;
	*truth = same == (int)entry->sense;

	/* Succeeded: the test is known. */
	return 0;
}

/*
 * Compares the two strings of .ifeqs and .ifnes, each written in double
 * quotes; the bytes between the quotes are compared as written.  0, or -1
 * after a diagnostic.
 */
static int
as_cond_same_string(
	struct as_ctx *ctx,
	const struct as_cond_directive *entry,
	const char *text,
	size_t length,
	int *truth)
{
	size_t first_start;
	size_t first_end;
	size_t second_start;
	size_t second_end;
	size_t after;
	int same;

	/* Reads the first string and the comma. */
	first_start = as_skip_blanks(text, length, 0);
	if (first_start >= length || text[first_start] != '"') {
		zc_error(ctx->diag, &ctx->loc, "expected a string after '.%s'", entry->name);
		return -1;
	}
	first_end = as_string_end(text, length, first_start);
	after = as_skip_blanks(text, length, first_end);
	if (after >= length || text[after] != ',') {
		zc_error(ctx->diag, &ctx->loc, "expected ',' between the operands of '.%s'", entry->name);
		return -1;
	}

	/* Reads the second string, which ends the statement. */
	second_start = as_skip_blanks(text, length, after + 1);
	if (second_start >= length || text[second_start] != '"') {
		zc_error(ctx->diag, &ctx->loc, "expected a string after ','");
		return -1;
	}
	second_end = as_string_end(text, length, second_start);
	after = as_skip_blanks(text, length, second_end);
	if (after < length) {
		zc_error(ctx->diag, &ctx->loc, "junk at the end of the statement");
		return -1;
	}

	/* An unterminated string ends at the end of the text; it is compared as it is. */
	same = 0;
	if (first_end - first_start == second_end - second_start)
		same = memcmp(text + first_start, text + second_start, first_end - first_start) == 0;
	*truth = same == (int)entry->sense;

	/* Succeeded: the test is known. */
	return 0;
}

/*
 * Returns the index after the string whose opening quote is at index; a
 * backslash hides the character after it.
 */
static size_t
as_string_end(
	const char *text,
	size_t length,
	size_t index)
{
	/* Passes the opening quote and the characters up to the closing one. */
	index++;
	while (index < length && text[index] != '"') {
		if (text[index] == '\\')
			index++;
		index++;
	}
	if (index < length)
		index++;
	if (index > length)
		index = length;

	/* Reports where the string ends. */
	return index;
}

/*
 * Closes the conditionals opened at the expansion depth level, which have
 * to end there.  Without quietly each one is an error.  0, or -1 after a
 * diagnostic.
 */
static int
as_cond_close_level(
	struct as_ctx *ctx,
	unsigned level,
	int quietly)
{
	const struct as_cond *cond;
	int status;

	/* Closes them from the innermost. */
	status = 0;
	while (ctx->conds.count > 0) {
		cond = zc_vec_at(&ctx->conds, ctx->conds.count - 1);
		if (cond->level != level)
			break;
		if (!quietly) {
			zc_error(ctx->diag, &cond->loc, "'.%s' not ended in the same expansion", cond->name);
			status = -1;
		}
		zc_vec_truncate(&ctx->conds, ctx->conds.count - 1);
	}

	/* Reports whether every one was ended where it was opened. */
	return status;
}

/*
 * Reads the arguments of a call into the bindings: positional ones fill
 * the parameters in order, name=value ones fill the parameter they name,
 * and a vararg parameter takes the rest of the line.  0, or -1 after a
 * diagnostic.
 */
static int
as_read_args(
	struct as_ctx *ctx,
	const struct as_macro *macro,
	const char *text,
	size_t length,
	struct as_binding *bindings)
{
	const struct as_macro_param *param;
	const struct as_arg *arg;
	struct zc_vec args;
	size_t count;
	size_t position;
	size_t index;
	size_t k;
	size_t rest;
	int named;

	count = macro->params.count;
	zc_vec_init(&args, sizeof(struct as_arg));
	as_split_args(text, length, &args);

	/* Gives each argument to the parameter it belongs to. */
	position = 0;
	for (k = 0;
	     k < args.count;
	     k++) {
		arg = zc_vec_at(&args, k);

		/* An argument of the form name=value names its parameter. */
		named = as_bind_keyword(arg, bindings, count);
		if (named)
			continue;

		/* More arguments than parameters is a mistake, except a trailing empty one. */
		if (position >= count) {
			if (arg->length == 0 && k + 1 == args.count)
				break;
			zc_error(ctx->diag, &ctx->loc, "too many arguments to macro '%s'", macro->name);
			zc_vec_free(&args);
			return -1;
		}

		/* A vararg parameter takes everything from its argument to the end of the line. */
		param = zc_vec_at(&macro->params, position);
		if (param->vararg) {
			rest = length - (size_t)(arg->text - text);
			rest = as_trim_end(arg->text, rest);
			bindings[position].value.text = arg->text;
			bindings[position].value.length = rest;
			bindings[position].given = 1;
			position++;
			break;
		}

		/* An empty argument leaves the default in place. */
		if (arg->length > 0) {
			bindings[position].value = *arg;
			bindings[position].given = 1;
		}
		position++;
	}
	zc_vec_free(&args);

	/* Takes the quotes off a value that is one string, and checks that a :req parameter has a value. */
	for (index = 0;
	     index < count;
	     index++) {
		param = zc_vec_at(&macro->params, index);
		if (!param->vararg)
			as_unquote(&bindings[index].value);
		if (param->required && !bindings[index].given) {
			zc_error(ctx->diag, &ctx->loc, "macro '%s' needs a value for '%s'", macro->name, param->name);
			return -1;
		}
	}

	/* Succeeded: every parameter has its value. */
	return 0;
}

/*
 * Takes the quotes off a value that is exactly one string: "a b" becomes
 * a b.  Any other value is left as it is.
 */
static void
as_unquote(
	struct as_arg *value)
{
	size_t index;

	/* Only a text that begins and ends with a quote can be one string. */
	if (value->length < 2)
		return;
	if (value->text[0] != '"')
		return;
	if (value->text[value->length - 1] != '"')
		return;

	/* The first closing quote, past the escaped ones, must be the last character. */
	index = 1;
	while (index < value->length && value->text[index] != '"') {
		if (value->text[index] == '\\')
			index++;
		index++;
	}
	if (index != value->length - 1)
		return;

	/* Keeps what is between the quotes. */
	value->text++;
	value->length -= 2;
}

/*
 * Gives an argument of the form name=value to the parameter it names: 1
 * when it did, 0 when the argument is a positional one.
 */
static int
as_bind_keyword(
	const struct as_arg *arg,
	struct as_binding *bindings,
	size_t count)
{
	size_t end;
	size_t index;
	int same;

	/* The name is the run of name characters up to '='. */
	end = as_name_end(arg->text, arg->length, 0);
	if (end == 0 || end >= arg->length)
		return 0;
	if (arg->text[end] != '=')
		return 0;

	/* "name==..." is an expression and not a keyword argument. */
	if (end + 1 < arg->length && arg->text[end + 1] == '=')
		return 0;

	/* Looks for the parameter of that name. */
	for (index = 0;
	     index < count;
	     index++) {
		same = 0;
		if (bindings[index].name.length == end)
			same = memcmp(bindings[index].name.text, arg->text, end) == 0;
		if (!same)
			continue;

		/* Gives it the text after '='. */
		bindings[index].value.text = arg->text + end + 1;
		bindings[index].value.length = arg->length - end - 1;
		bindings[index].given = 1;
		return 1;
	}

	/* No parameter has that name: the argument is positional. */
	return 0;
}

/*
 * Releases the bindings of a call.
 */
static void
as_bindings_free(
	struct as_binding *bindings,
	size_t count)
{
	size_t index;

	/* Frees the copies of the default values. */
	for (index = 0;
	     index < count;
	     index++)
		free(bindings[index].owned);
	free(bindings);
}

/*
 * Runs a body: substitutes each statement and gives it to the core.  0, or
 * -1 when a statement failed.
 */
static int
as_run_body(
	struct as_ctx *ctx,
	const struct as_body *body,
	const struct as_expansion *expansion)
{
	struct zc_buf line;
	const struct as_body_line *entry;
	const char *base;
	unsigned long errors;
	size_t index;
	int failed;
	int status;

	/* A body that expands itself without end is stopped here. */
	if (ctx->expansion_depth >= AS_EXPANSION_DEPTH_MAX) {
		zc_error(ctx->diag, &expansion->call, "expansions nested more than %u deep", AS_EXPANSION_DEPTH_MAX);
		return -1;
	}
	ctx->expansion_depth++;

	/* Gives every statement of the body to the core, until .exitm. */
	failed = 0;
	base = (const char *)body->text.data;
	if (base == NULL)
		base = "";
	zc_buf_init(&line);
	for (index = 0;
	     index < body->lines.count;
	     index++) {
		if (ctx->exit_macro)
			break;
		entry = zc_vec_at(&body->lines, index);

		/* Makes the text of the statement, with the arguments in place. */
		zc_buf_reset(&line);
		as_substitute(&line, base + entry->offset, entry->length, expansion);

		/* Assembles it as if it stood in the source at the line it was written on. */
		ctx->loc = entry->loc;
		errors = ctx->diag->error_count;
		status = as_split_statements(ctx, (const char *)line.data, line.length);
		if (status != 0)
			failed = 1;

		/* Tells which macro an error came from, once: the outer expansions that it passes through stay quiet. */
		if (expansion->macro_name != NULL &&
		    ctx->diag->error_count != errors &&
		    ctx->diag->error_count != ctx->noted_errors) {
			zc_note(ctx->diag, &expansion->call, "in the expansion of macro '%s'", expansion->macro_name);
			ctx->noted_errors = ctx->diag->error_count;
		}
	}
	zc_buf_free(&line);

	/* A block opened in this expansion must end in it. */
	if (ctx->block != NULL && ctx->block->level == ctx->expansion_depth && !ctx->exit_macro) {
		zc_error(ctx->diag, &ctx->block->loc, "'.%s' not ended in the same expansion", as_block_directive_name(ctx->block->kind));
		as_block_discard(ctx);
		failed = 1;
	}

	/* So must a conditional, except that .exitm leaves the ones it is in. */
	status = as_cond_close_level(ctx, ctx->expansion_depth, ctx->exit_macro);
	if (status != 0)
		failed = 1;
	ctx->expansion_depth--;

	/* Reports whether every statement was assembled. */
	if (failed)
		return -1;

	/* Succeeded: the body was run. */
	return 0;
}

/*
 * Ends the block being recorded: defines the macro or expands the
 * repetition.  0, or -1 after a diagnostic.
 */
static int
as_block_end(
	struct as_ctx *ctx)
{
	struct as_block *block;
	struct zc_loc saved;
	int status;

	/* The block is no longer recorded: statements of its expansion are ordinary ones. */
	block = ctx->block;
	ctx->block = NULL;
	saved = ctx->loc;
	status = 0;

	/* A block whose opening line was in error is dropped silently: that error was reported. */
	if (block->failed) {
		as_block_free(block);
		free(block);
		return 0;
	}

	/* Defines the macro, or runs the repetition. */
	if (block->kind == AS_BLOCK_MACRO)
		status = as_define_macro(ctx, block);
	else if (block->kind == AS_BLOCK_REPT)
		status = as_repeat_block(ctx, block);
	else
		status = as_irp_block(ctx, block);

	/* The expansion moved the position; the statement that ended the block is the current one again. */
	ctx->loc = saved;
	as_block_free(block);
	free(block);
	if (status != 0)
		return -1;

	/* Succeeded: the block was defined or expanded. */
	return 0;
}

/*
 * Stores the macro of a block in the table, reusing the slot of a purged
 * macro of the same name.  0.
 */
static int
as_define_macro(
	struct as_ctx *ctx,
	struct as_block *block)
{
	struct as_macro *macro;
	void *found;
	size_t name_length;

	name_length = strlen(block->macro.name);

	/* A purged macro keeps its slot and its place in the name table. */
	found = zc_hash_get(&ctx->macro_index, block->macro.name, name_length);
	if (found != NULL) {
		macro = zc_vec_at(&ctx->macros, (size_t)found - 1);
		as_macro_free(macro);
	} else {
		macro = zc_vec_push(&ctx->macros);
		zc_hash_put(&ctx->macro_index, block->macro.name, name_length, (void *)(size_t)ctx->macros.count);
	}

	/* The macro takes over the parameters and the body; the block is left empty. */
	*macro = block->macro;
	macro->body = block->body;
	macro->defined = 1;
	zc_vec_init(&block->macro.params, sizeof(struct as_macro_param));
	as_body_init(&block->macro.body);
	as_body_init(&block->body);

	/* Succeeded: the macro can be called. */
	return 0;
}

/*
 * Runs the body of .rept as many times as it was asked for.  0, or -1
 * after a diagnostic.
 */
static int
as_repeat_block(
	struct as_ctx *ctx,
	struct as_block *block)
{
	struct as_expansion expansion;
	uint64_t index;
	int status;

	/* The text is run as written: .rept replaces nothing. */
	memset(&expansion, 0, sizeof(expansion));
	expansion.call = block->loc;

	/* Runs the body again and again, until .exitm or an error. */
	status = 0;
	for (index = 0;
	     index < block->count;
	     index++) {
		if (ctx->exit_macro)
			break;
		status = as_run_body(ctx, &block->body, &expansion);
		if (status != 0)
			break;
	}

	/* An .exitm in the body ended this repetition, and only it. */
	ctx->exit_macro = 0;
	if (status != 0)
		return -1;

	/* Succeeded: every repetition ran. */
	return 0;
}

/*
 * Runs the body of .irp once for each value, and of .irpc once for each
 * character.  A list with nothing in it still runs the body once, with an
 * empty value.  0, or -1 after a diagnostic.
 */
static int
as_irp_block(
	struct as_ctx *ctx,
	struct as_block *block)
{
	struct as_expansion expansion;
	struct as_binding binding;
	const struct as_arg *value;
	size_t k;
	size_t index;
	int blank;
	int status;

	/* One name, whose value changes from run to run. */
	memset(&binding, 0, sizeof(binding));
	binding.name = block->symbol;
	binding.value.text = "";
	memset(&expansion, 0, sizeof(expansion));
	expansion.bindings = &binding;
	expansion.count = 1;
	expansion.substitute = 1;
	expansion.call = block->loc;
	status = 0;

	/* An empty list runs the body once with an empty value, as the GNU assembler does. */
	if (block->values.count == 0)
		status = as_run_body(ctx, &block->body, &expansion);

	/* Runs the body for each value, or for each character of the value. */
	for (k = 0;
	     k < block->values.count;
	     k++) {
		if (status != 0 || ctx->exit_macro)
			break;
		value = zc_vec_at(&block->values, k);

		/* .irp gives the whole value. */
		if (block->kind == AS_BLOCK_IRP) {
			binding.value = *value;
			status = as_run_body(ctx, &block->body, &expansion);
			continue;
		}

		/* .irpc gives one character at a time. */
		for (index = 0;
		     index < value->length;
		     index++) {
			if (status != 0 || ctx->exit_macro)
				break;

			/* Blanks between the characters are not characters, as in the GNU assembler. */
			blank = as_is_blank_char((unsigned char)value->text[index]);
			if (blank)
				continue;
			binding.value.text = value->text + index;
			binding.value.length = 1;
			status = as_run_body(ctx, &block->body, &expansion);
		}
	}

	/* An .exitm in the body ended this repetition, and only it. */
	ctx->exit_macro = 0;
	if (status != 0)
		return -1;

	/* Succeeded: every value ran. */
	return 0;
}

/*
 * Reads ".macro name [param[=default][:req|:vararg]] ..." into the block.
 * 0, or -1 after a diagnostic.
 */
static int
as_open_macro(
	struct as_ctx *ctx,
	struct as_block *block,
	const char *text,
	size_t length)
{
	const struct as_macro *existing;
	void *found;
	size_t index;
	size_t start;
	int status;

	block->macro.loc = ctx->loc;

	/* Reads the name of the macro. */
	index = as_skip_blanks(text, length, 0);
	start = index;
	if (index >= length || !as_is_name_start((unsigned char)text[index])) {
		zc_error(ctx->diag, &ctx->loc, "expected the name of the macro");
		return -1;
	}
	index = as_name_end(text, length, index);
	block->macro.name = zc_intern_text(&ctx->names, text + start, index - start);

	/* Defining a name again without .purgem is a mistake. */
	found = zc_hash_get(&ctx->macro_index, text + start, index - start);
	if (found != NULL) {
		existing = zc_vec_at(&ctx->macros, (size_t)found - 1);
		if (existing->defined) {
			zc_error(ctx->diag, &ctx->loc, "macro '%s' is already defined", block->macro.name);
			return -1;
		}
	}

	/* Reads the parameters, separated by commas or blanks. */
	while (1) {
		index = as_skip_blanks(text, length, index);
		if (index < length && text[index] == ',')
			index = as_skip_blanks(text, length, index + 1);
		if (index >= length)
			break;
		status = as_open_param(ctx, block, text, length, &index);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the macro's parameters are known. */
	return 0;
}

/*
 * Reads one parameter "name[:qualifier][=default]" of a .macro line, which
 * starts at *index, and adds it to the block's macro.  0, or -1 after a
 * diagnostic.
 */
static int
as_open_param(
	struct as_ctx *ctx,
	struct as_block *block,
	const char *text,
	size_t length,
	size_t *index)
{
	struct as_macro_param *param;
	const struct as_macro_param *other;
	size_t position;
	size_t start;
	size_t end;
	size_t k;
	int same;

	position = *index;

	/* A parameter has a name. */
	start = position;
	if (!as_is_name_start((unsigned char)text[position])) {
		zc_error(ctx->diag, &ctx->loc, "expected the name of a parameter");
		return -1;
	}
	position = as_name_end(text, length, position);

	/* A name used twice, or anything after a vararg parameter, is a mistake. */
	for (k = 0;
	     k < block->macro.params.count;
	     k++) {
		other = zc_vec_at(&block->macro.params, k);
		same = 0;
		if (other->length == position - start)
			same = memcmp(other->name, text + start, other->length) == 0;
		if (same) {
			zc_error(ctx->diag, &ctx->loc, "parameter '%.*s' appears twice", (int)other->length, other->name);
			return -1;
		}
		if (other->vararg) {
			zc_error(ctx->diag, &ctx->loc, "a vararg parameter must be the last");
			return -1;
		}
	}

	/* Adds the parameter. */
	param = zc_vec_push(&block->macro.params);
	memset(param, 0, sizeof(*param));
	param->name = zc_intern_text(&ctx->names, text + start, position - start);
	param->length = position - start;

	/* A qualifier says that the value is required or takes the rest of the line. */
	position = as_skip_blanks(text, length, position);
	if (position < length && text[position] == ':') {
		position = as_skip_blanks(text, length, position + 1);
		start = position;
		position = as_name_end(text, length, position);
		if (as_word_is(text + start, position - start, "req")) {
			param->required = 1;
		} else if (as_word_is(text + start, position - start, "vararg")) {
			param->vararg = 1;
		} else {
			zc_error(ctx->diag, &ctx->loc, "unknown qualifier of parameter '%s'", param->name);
			return -1;
		}
		position = as_skip_blanks(text, length, position);
	}

	/* A default value is used when the call gives none. */
	if (position < length && text[position] == '=') {
		position = as_skip_blanks(text, length, position + 1);
		end = as_scan_arg(text, length, position);
		param->default_text = zc_xstrndup(text + position, end - position);
		param->default_length = end - position;
		position = end;
	}
	*index = position;

	/* Succeeded: the parameter was added. */
	return 0;
}

/*
 * Reads ".rept count" into the block.  0, or -1 after a diagnostic.
 */
static int
as_open_rept(
	struct as_ctx *ctx,
	struct as_block *block,
	const char *text,
	size_t length)
{
	struct as_lexer lex;
	struct as_expr expr;
	int status;
	int at_end;

	/* Reads the count as an expression. */
	as_lex_init(&lex, text, length, &ctx->loc, ctx->diag);
	status = as_parse_expr(ctx, &lex, &expr);
	at_end = 0;
	if (status == 0)
		at_end = as_lex_at_end(&lex);
	as_lex_free(&lex);
	if (status != 0)
		return -1;

	/* Nothing may follow the count. */
	if (!at_end) {
		zc_error(ctx->diag, &ctx->loc, "junk at the end of the statement");
		return -1;
	}

	/*
	 * The count must be known now.  Where the CPU assembles in passes, a
	 * count that depends on the layout would change the number of
	 * instructions from pass to pass, and the numbers of the relax items
	 * with it.
	 */
	if (!expr.is_constant) {
		zc_error(ctx->diag, &ctx->loc, "the count of '.rept' must be a constant known before the layout");
		return -1;
	}
	if (expr.layout_constant && ctx->relax != NULL) {
		zc_error(ctx->diag, &ctx->loc, "the count of '.rept' must be a constant known before the layout");
		return -1;
	}

	/* A negative count is a mistake. */
	if (expr.value < 0) {
		zc_error(ctx->diag, &ctx->loc, "the count of '.rept' is negative");
		return -1;
	}
	block->count = (uint64_t)expr.value;

	/* Succeeded: the count is known. */
	return 0;
}

/*
 * Reads ".irp symbol[,] values" and ".irpc symbol[,] characters" into the
 * block.  0, or -1 after a diagnostic.
 */
static int
as_open_irp(
	struct as_ctx *ctx,
	struct as_block *block,
	const char *text,
	size_t length)
{
	struct as_arg *value;
	const char *operands;
	size_t index;
	size_t start;
	size_t end;

	/* Keeps a copy of the operands: the values point into it for as long as the block lives. */
	block->header = zc_xstrndup(text, length);
	operands = block->header;

	/* Reads the name that the body uses as \name. */
	index = as_skip_blanks(operands, length, 0);
	start = index;
	if (index >= length || !as_is_name_start((unsigned char)operands[index])) {
		zc_error(ctx->diag, &ctx->loc, "expected the name of a parameter");
		return -1;
	}
	index = as_name_end(operands, length, index);
	block->symbol.text = operands + start;
	block->symbol.length = index - start;

	/* The name may be followed by a comma. */
	index = as_skip_blanks(operands, length, index);
	if (index < length && operands[index] == ',')
		index++;
	index = as_skip_blanks(operands, length, index);

	/* .irp takes a list of values. */
	if (block->kind == AS_BLOCK_IRP) {
		as_split_args(operands + index, length - index, &block->values);
		return 0;
	}

	/* .irpc takes the characters as one text, whatever blanks it holds. */
	end = as_trim_end(operands + index, length - index);
	if (end > 0) {
		value = zc_vec_push(&block->values);
		value->text = operands + index;
		value->length = end;
	}

	/* Succeeded: the values are known. */
	return 0;
}

/*
 * Carries out ".purgem name".  0, or -1 after a diagnostic.
 */
static int
as_purgem(
	struct as_ctx *ctx,
	const char *text,
	size_t length)
{
	struct as_macro *macro;
	void *found;
	size_t index;
	size_t start;

	/* Reads the name. */
	index = as_skip_blanks(text, length, 0);
	start = index;
	index = as_name_end(text, length, index);

	/* Only a macro that is defined can be forgotten. */
	macro = NULL;
	found = zc_hash_get(&ctx->macro_index, text + start, index - start);
	if (found != NULL)
		macro = zc_vec_at(&ctx->macros, (size_t)found - 1);
	if (macro == NULL || !macro->defined) {
		zc_error(ctx->diag, &ctx->loc, "no macro '%.*s' to purge", (int)(index - start), text + start);
		return -1;
	}

	/* The slot stays, because the name table cannot forget a key; a new definition reuses it. */
	as_macro_free(macro);
	macro->defined = 0;

	/* Succeeded: the macro is gone. */
	return 0;
}

/*
 * Writes the text with the names of the expansion replaced: \name by its
 * value, \() by nothing, and for a macro \@ by the number of the expansion.
 * Anything else, including a \name that is no parameter, is kept as it is.
 */
static void
as_substitute(
	struct zc_buf *out,
	const char *text,
	size_t length,
	const struct as_expansion *expansion)
{
	size_t index;
	size_t end;
	size_t k;
	int c;
	int same;

	/* A body that is run as written is copied. */
	if (!expansion->substitute) {
		zc_buf_append(out, text, length);
		return;
	}

	/* Copies the text, replacing each backslash sequence that names something. */
	index = 0;
	while (index < length) {
		c = (unsigned char)text[index];

		/* An ordinary character, or a backslash that ends the text, is copied. */
		if (c != '\\' || index + 1 >= length) {
			zc_buf_putc(out, c);
			index++;
			continue;
		}
		c = (unsigned char)text[index + 1];

		/* \@ is the number of the macro expansion. */
		if (c == '@' && expansion->is_macro) {
			zc_buf_printf(out, "%lu", expansion->number);
			index += 2;
			continue;
		}

		/* \() separates a name from the text after it. */
		if (c == '(' && index + 2 < length && text[index + 2] == ')') {
			index += 3;
			continue;
		}

		/* \name is the longest name; it is replaced when a parameter has exactly that name. */
		if (as_is_name_start(c)) {
			end = as_name_end(text, length, index + 1);
			for (k = 0;
			     k < expansion->count;
			     k++) {
				same = 0;
				if (expansion->bindings[k].name.length == end - index - 1)
					same = memcmp(expansion->bindings[k].name.text, text + index + 1, end - index - 1) == 0;
				if (!same)
					continue;
				zc_buf_append(out, expansion->bindings[k].value.text, expansion->bindings[k].value.length);
				index = end;
				break;
			}
			if (k < expansion->count)
				continue;
		}

		/* The backslash stays and the lexer judges it later. */
		zc_buf_putc(out, '\\');
		index++;
	}
}

/*
 * Splits operands into arguments, at commas and at blanks that do not sit
 * next to an operator.  The arguments point into the text.
 */
static void
as_split_args(
	const char *text,
	size_t length,
	struct zc_vec *args)
{
	struct as_arg *arg;
	size_t index;
	size_t end;

	/* Nothing but blanks has no arguments. */
	index = as_skip_blanks(text, length, 0);
	if (index >= length)
		return;

	/* Takes one argument at a time. */
	while (1) {
		end = as_scan_arg(text, length, index);
		arg = zc_vec_push(args);
		arg->text = text + index;
		arg->length = end - index;

		/* The end of the text ends the last argument. */
		index = as_skip_blanks(text, length, end);
		if (index >= length)
			break;

		/* A comma separates; one at the very end leaves an empty argument after it. */
		if (text[index] == ',') {
			index = as_skip_blanks(text, length, index + 1);
			if (index >= length) {
				arg = zc_vec_push(args);
				arg->text = text + length;
				arg->length = 0;
				break;
			}
		}
	}
}

/*
 * Returns the end of the argument that starts at index.  Commas and
 * parentheses nest as in an expression; a string is one piece with its
 * quotes; a blank ends the argument unless it sits next to an operator.
 */
static size_t
as_scan_arg(
	const char *text,
	size_t length,
	size_t index)
{
	size_t next;
	size_t start;
	unsigned depth;
	int last;
	int c;
	int operator_before;
	int operator_after;

	/* Reads characters up to the comma or the blank that ends the argument. */
	start = index;
	depth = 0;
	last = 0;
	while (index < length) {
		c = (unsigned char)text[index];

		/* A string is taken whole, with its quotes, and a backslash hides the next character. */
		if (c == '"') {
			index++;
			while (index < length && text[index] != '"') {
				if (text[index] == '\\')
					index++;
				index++;
			}

			/* A backslash at the very end of the text must not carry the index past it. */
			if (index > length)
				index = length;
			if (index < length)
				index++;
			last = '"';
			continue;
		}

		/* Parentheses nest; a comma inside them does not separate. */
		if (c == '(') {
			depth++;
		} else if (c == ')') {
			if (depth > 0)
				depth--;
		} else if (c == ',' && depth == 0) {
			break;
		} else if (as_is_blank_char(c) && depth == 0) {
			/* A blank ends the argument unless an operator joins what is on either side. */
			next = as_skip_blanks(text, length, index);
			if (next >= length)
				break;
			if (text[next] == ',')
				break;
			operator_before = as_is_operator(last);
			operator_after = as_is_operator((unsigned char)text[next]);
			if (!operator_before && !operator_after)
				break;
			index = next;
			continue;
		}
		last = c;
		index++;
	}

	/* The blanks at the end are not part of the argument; an empty argument stays empty. */
	index = as_trim_end(text, index);
	if (index < start)
		index = start;

	/* Reports where the argument ends. */
	return index;
}

/*
 * Finds the first word of a statement after its labels: 1 when there is
 * one, with its start and length.
 */
static int
as_first_word(
	const char *text,
	size_t length,
	size_t *start,
	size_t *word_length)
{
	size_t index;
	size_t begin;

	/* Skips the labels, each a name and a single ':'. */
	index = 0;
	while (1) {
		index = as_skip_blanks(text, length, index);
		begin = index;
		index = as_name_end(text, length, index);
		if (index == begin)
			return 0;
		if (index < length && text[index] == ':') {
			if (index + 1 >= length || text[index + 1] != ':') {
				index++;
				continue;
			}
		}
		*start = begin;
		*word_length = index - begin;

		/* Succeeded: the word is the first thing after the labels. */
		return 1;
	}
}

/*
 * Tells which family of block a word opens or closes (0 for none), and
 * whether it closes.
 */
static unsigned
as_block_family(
	const char *word,
	size_t length,
	int *closes)
{
	*closes = 0;

	/* Every one of these words begins with a dot. */
	if (length < 2 || word[0] != '.')
		return 0;
	word++;
	length--;

	/* A macro block: .macro opens it, .endm closes it. */
	if (as_word_is(word, length, "macro"))
		return AS_FAMILY_MACRO;
	if (as_word_is(word, length, "endm")) {
		*closes = 1;
		return AS_FAMILY_MACRO;
	}

	/* A repeat block: .rept, .irp and .irpc open it, .endr closes it. */
	if (as_word_is(word, length, "rept"))
		return AS_FAMILY_REPEAT;
	if (as_word_is(word, length, "irp"))
		return AS_FAMILY_REPEAT;
	if (as_word_is(word, length, "irpc"))
		return AS_FAMILY_REPEAT;
	if (as_word_is(word, length, "endr")) {
		*closes = 1;
		return AS_FAMILY_REPEAT;
	}

	/* Any other word is not a block word. */
	return 0;
}

/*
 * Tells whether the length bytes at word are exactly name: 1 or 0.
 */
static int
as_word_is(
	const char *word,
	size_t length,
	const char *name)
{
	size_t name_length;

	/* The lengths must agree before the bytes are compared. */
	name_length = strlen(name);
	if (name_length != length)
		return 0;
	if (memcmp(word, name, length) != 0)
		return 0;

	/* Succeeded: the word is the name. */
	return 1;
}

/*
 * Returns the index of the first byte at or after index that is not a blank.
 */
static size_t
as_skip_blanks(
	const char *text,
	size_t length,
	size_t index)
{
	int blank;

	/* Passes spaces and tabs. */
	while (index < length) {
		blank = as_is_blank_char((unsigned char)text[index]);
		if (!blank)
			break;
		index++;
	}

	/* Reports where the blanks end. */
	return index;
}

/*
 * Returns the index after the run of name characters that starts at index.
 */
static size_t
as_name_end(
	const char *text,
	size_t length,
	size_t index)
{
	int name_char;

	/* Passes the characters that can be part of a name. */
	while (index < length) {
		name_char = as_is_name_char((unsigned char)text[index]);
		if (!name_char)
			break;
		index++;
	}

	/* Reports where the name ends. */
	return index;
}

/*
 * Returns end moved back over the blanks before it.
 */
static size_t
as_trim_end(
	const char *text,
	size_t end)
{
	int blank;

	/* Drops spaces and tabs from the end. */
	while (end > 0) {
		blank = as_is_blank_char((unsigned char)text[end - 1]);
		if (!blank)
			break;
		end--;
	}

	/* Reports the new end. */
	return end;
}

/*
 * Tells whether c is a space or a tab: 1 or 0.
 */
static int
as_is_blank_char(
	int c)
{
	if (c == ' ')
		return 1;
	if (c == '\t')
		return 1;

	/* Any other character is not a blank. */
	return 0;
}

/*
 * Tells whether c can begin a name, as the lexer reads one: 1 or 0.
 */
static int
as_is_name_start(
	int c)
{
	if (c >= 'a' && c <= 'z')
		return 1;
	if (c >= 'A' && c <= 'Z')
		return 1;
	if (c == '_' || c == '.')
		return 1;
	if (c >= 0x80)
		return 1;

	/* A digit or '$' cannot begin a name. */
	return 0;
}

/*
 * Tells whether c can continue a name: 1 or 0.
 */
static int
as_is_name_char(
	int c)
{
	int start;

	start = as_is_name_start(c);
	if (start)
		return 1;
	if (c >= '0' && c <= '9')
		return 1;
	if (c == '$')
		return 1;

	/* Any other character ends a name. */
	return 0;
}

/*
 * Tells whether c is a character that joins two operands of an expression:
 * 1 or 0.
 */
static int
as_is_operator(
	int c)
{
	const char *found;

	/* The end of the text is not an operator. */
	if (c == 0)
		return 0;

	/* Looks c up among the operator characters. */
	found = strchr("+-*/%&|^~!<>=", c);
	if (found != NULL)
		return 1;

	/* Any other character is part of an operand. */
	return 0;
}

/*
 * Names the directive that opens a block of the kind, without the dot.
 */
static const char *
as_block_directive_name(
	unsigned kind)
{
	if (kind == AS_BLOCK_MACRO)
		return "macro";
	if (kind == AS_BLOCK_REPT)
		return "rept";
	if (kind == AS_BLOCK_IRP)
		return "irp";

	/* The remaining kind is .irpc. */
	return "irpc";
}

/*
 * Starts an empty body.
 */
static void
as_body_init(
	struct as_body *body)
{
	zc_buf_init(&body->text);
	zc_vec_init(&body->lines, sizeof(struct as_body_line));
}

/*
 * Frees a body.
 */
static void
as_body_free(
	struct as_body *body)
{
	zc_buf_free(&body->text);
	zc_vec_free(&body->lines);
}

/*
 * Appends one statement to a body, with the place it was written at.
 */
static void
as_body_add(
	struct as_body *body,
	const char *text,
	size_t length,
	const struct zc_loc *loc)
{
	struct as_body_line *line;

	/* Notes where the statement's text begins in the body. */
	line = zc_vec_push(&body->lines);
	line->offset = body->text.length;
	line->length = length;
	line->loc = *loc;

	/* Appends the text. */
	zc_buf_append(&body->text, text, length);
}

/*
 * Frees what a macro owns and leaves it empty, so that it can be freed or
 * filled again.
 */
static void
as_macro_free(
	struct as_macro *macro)
{
	struct as_macro_param *param;
	size_t index;

	/* Frees the default values, which the parameters own. */
	for (index = 0;
	     index < macro->params.count;
	     index++) {
		param = zc_vec_at(&macro->params, index);
		free(param->default_text);
	}
	zc_vec_free(&macro->params);
	as_body_free(&macro->body);

	/* Leaves the macro empty. */
	zc_vec_init(&macro->params, sizeof(struct as_macro_param));
	as_body_init(&macro->body);
}

/*
 * Frees what a block owns; the block itself is the caller's.
 */
static void
as_block_free(
	struct as_block *block)
{
	as_macro_free(&block->macro);
	as_body_free(&block->body);
	zc_vec_free(&block->values);
	free(block->header);
	block->header = NULL;
}

/*
 * Drops the block being recorded, if any.
 */
static void
as_block_discard(
	struct as_ctx *ctx)
{
	/* Without a block there is nothing to drop. */
	if (ctx->block == NULL)
		return;

	/* Frees the block and forgets it. */
	as_block_free(ctx->block);
	free(ctx->block);
	ctx->block = NULL;
}
