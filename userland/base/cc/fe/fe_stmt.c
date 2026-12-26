/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Statement syntax (C90 6.6) and function bodies: compound statements with
 * their declarations, selection, iteration and jumps, labels and the case
 * list of each switch, with the constraint checks that need the context
 * (break outside a loop, duplicate case values, undefined labels).
 *
 * Every parse function returns a statement, never NULL: after a diagnostic
 * it returns a null statement, and the compound statement that called it goes
 * on from the next token.  In the syntax-only mode the expressions are not
 * typed, and a case value is known only when it is an integer literal.
 *
 * The tables a function body fills while it is read (its labels and its stack
 * of switch statements) are freed when the body ends.  The case list of each
 * switch is copied into the arena then, so the tree is complete without them.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"

/*
 * The deepest nesting of statements the dump writes before it abbreviates the
 * rest, so a pathological tree cannot exhaust the stack of a test.
 */
#define DUMP_DEPTH_LIMIT	4096U

/*
 * The values of one case with the place it was written in, for the search for
 * duplicates.  Both ends are biased by case_bias, so that unsigned
 * comparisons order them as the controlling type does.
 */
struct case_key {
	uint64_t value;		/* the lower end */
	uint64_t last;		/* the upper end, value itself for one value */
	size_t index;		/* position in the case list, so equal values keep source order */
};

/*
 * A switch statement being read: its case list, and the scope of variable
 * length arrays the statement itself is in.  The case list is the first
 * member, so a pointer to it also points to the frame.
 */
struct switch_frame {
	struct fe_switch_info info;
	const struct fe_vla_scope *vla_scope;
	const struct fe_stmt_expr_scope *stmt_expr_scope;
};

/*
 * What the __attribute__ lists at a place where a statement or a block item
 * starts are.
 */
enum attribute_lists {
	ATTRIBUTE_LISTS_NONE,		/* no list starts here; nothing was read */
	ATTRIBUTE_LISTS_LEADING,	/* the lists were read and something other than a semicolon follows */
	ATTRIBUTE_LISTS_STATEMENT	/* the lists and their semicolon were read: a statement with no effect on the code */
};

/*
 * Where in a compound statement the next block item stands.
 */
enum block_place {
	BLOCK_PLACE_DECLARATIONS,	/* at the start or after a declaration: every edition allows a declaration */
	BLOCK_PLACE_LABEL,		/* right after a label, where C23 allows a declaration and the earlier editions have it as an extension */
	BLOCK_PLACE_STATEMENTS		/* after a statement, where C90 allows no declaration */
};

static struct fe_stmt *parse_if(struct fe_ctx *ctx);
static struct fe_stmt *parse_switch(struct fe_ctx *ctx);
static struct fe_stmt *parse_while(struct fe_ctx *ctx);
static struct fe_stmt *parse_do(struct fe_ctx *ctx);
static struct fe_stmt *parse_for(struct fe_ctx *ctx);
static struct fe_stmt *parse_jump(struct fe_ctx *ctx);
static struct fe_stmt *parse_labeled(struct fe_ctx *ctx, int *leaves_rest, const struct fe_attr_seq *label_attrs);
static struct fe_stmt *parse_label_body(struct fe_ctx *ctx, int *leaves_rest, const char *label_name);
static int sequence_is_statement(const struct fe_attr_seq *seq);
static enum attribute_lists read_attribute_lists(struct fe_ctx *ctx, struct fe_attrs *attrs, int after_label);
static int label_follows(struct fe_ctx *ctx);
static struct fe_expr *computed_goto_operand(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *full_expression(struct fe_ctx *ctx, struct fe_expr *expr);
static void parse_local_labels(struct fe_ctx *ctx, size_t first, int misplaced);
static void check_local_labels(struct fe_ctx *ctx, size_t first);
static int for_symbol_is_allowed(const struct fe_symbol *symbol);
static void check_for_declaration(struct fe_ctx *ctx, const struct zc_loc *loc, unsigned count);
static struct fe_stmt *parse_expression_statement(struct fe_ctx *ctx);
static struct fe_expr *full_expression(struct fe_ctx *ctx, struct fe_expr *expr);
static int check_case_duplicates(struct fe_ctx *ctx, struct fe_switch_info *info);
static void skip_statement(struct fe_ctx *ctx);
static void skip_to_block_end(struct fe_ctx *ctx);
static void dump_stmt(const struct fe_stmt *stmt, unsigned depth, struct zc_buf *out);
static int parse_block_item(struct fe_ctx *ctx, struct zc_vec *items, struct zc_vec *locals, enum block_place *place);
static void parse_block_items(struct fe_ctx *ctx, struct fe_stmt *block, int open_scope, int stop_at_section);
static int at_section_pragma(struct fe_ctx *ctx);
static struct fe_stmt *parse_for_declaration(struct fe_ctx *ctx, struct fe_stmt *stmt, const struct fe_attr_seq *leading);
static void resolve_fallthrough(struct fe_ctx *ctx);
static void end_fallthrough_scope(struct fe_ctx *ctx);
static void report_fallthrough(struct fe_ctx *ctx);
static int token_is_punct(struct fe_ctx *ctx, unsigned distance, enum fe_punct punct);
static void expect_closing(struct fe_ctx *ctx, enum fe_punct punct, const char *context, unsigned long errors_before);
static struct fe_stmt *null_statement(struct fe_ctx *ctx, const struct zc_loc *loc);
static struct fe_stmt *parse_statement_nested(struct fe_ctx *ctx);
static struct fe_stmt *parse_pending_directives(struct fe_ctx *ctx, enum fe_omp_place place);
static struct fe_expr *parse_parenthesized(struct fe_ctx *ctx, const char *context);
static struct fe_expr *condition_expression(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_stmt *parse_loop_body(struct fe_ctx *ctx);
static void skip_for_header(struct fe_ctx *ctx);
static struct fe_stmt *parse_return(struct fe_ctx *ctx, const struct zc_loc *loc);
static int case_value(struct fe_ctx *ctx, struct fe_switch_info *info, struct fe_expr *expr, uint64_t *value);
static void add_case(struct fe_switch_info *info, struct fe_stmt *stmt, uint64_t value, uint64_t last, int is_default, int is_empty);
static uint64_t case_bias(struct fe_ctx *ctx, const struct fe_switch_info *info);
static void record_case(struct fe_ctx *ctx, struct fe_switch_info *info, struct fe_stmt *stmt);
static void freeze_cases(struct fe_ctx *ctx, struct fe_switch_info *info);
static int compare_case_keys(const void *left, const void *right);
static void check_labels_defined(struct fe_ctx *ctx, struct fe_function *function);
static void check_goto_scopes(struct fe_ctx *ctx, const struct fe_stmt *stmt);
static void dump_declarations(const struct fe_stmt *stmt, struct zc_buf *out);
static void dump_optional(const struct fe_expr *expr, struct zc_buf *out);

/*
 * Parses one statement (C90 6.6).
 *
 * The statement is chosen by its first token: a brace opens a compound
 * statement, a keyword names a selection, iteration, jump or case statement,
 * an identifier followed by a colon is a label, and anything else is an
 * expression statement.  The result is never NULL.
 */
struct fe_stmt *
fe_parse_statement(
	struct fe_ctx *ctx)
{
	struct fe_stmt *stmt;
	struct zc_loc loc;
	int status;

	/* Remembers where the statement starts for the error of a nesting that is too deep. */
	loc = fe_peek(&ctx->lexer, 0)->loc;

	/* A statement nested past the limit is an error and reads as a null statement; the place is reset as the body would. */
	status = fe_nest_enter_at(ctx, &loc, "statement");
	if (status != 0) {
		skip_to_block_end(ctx);
		ctx->omp_statement_place = FE_OMP_AS_SUBSTATEMENT;
		return null_statement(ctx, &loc);
	}

	stmt = parse_statement_nested(ctx);
	fe_nest_leave(ctx);
	return stmt;
}

/*
 * Reads the statement fe_parse_statement counted as one nesting level.
 */
static struct fe_stmt *
parse_statement_nested(
	struct fe_ctx *ctx)
{
	struct fe_stmt *stmt;
	struct fe_attr_seq leading;
	struct fe_attrs gnu;
	const struct fe_token *token;
	struct zc_loc loc;
	enum attribute_lists lists;
	enum fe_keyword keyword;
	enum fe_omp_place place;
	int is_colon;
	int is_label;
	int at_attr;
	int status;

	/* A statement is only read inside the body of a function. */
	if (ctx->function == NULL)
		zc_internal_error(__FILE__, __LINE__, "a statement outside a function");

	/*
	 * Takes the place the caller put this statement at and resets it, every
	 * time, so that the statements read inside this one start from the
	 * default place.
	 */
	place = (enum fe_omp_place)ctx->omp_statement_place;
	ctx->omp_statement_place = FE_OMP_AS_SUBSTATEMENT;

	/* Reads the OpenMP directives written before the statement; one that fails leaves the next pragma or the statement itself. */
	stmt = parse_pending_directives(ctx, place);
	if (stmt != NULL)
		return stmt;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;

	/* The end of the input or of the block leaves nothing to read as a statement. */
	if (token->kind == FE_T_EOF ||
	    (token->kind == FE_T_PUNCT && token->punct == FE_P_RBRACE)) {
		zc_error(ctx->diag, &loc, "expected a statement");
		stmt = null_statement(ctx, &loc);
		return stmt;
	}

	/* An attribute specifier sequence at the start appertains to the statement, or to the label that starts it. */
	at_attr = fe_attr_at_start(ctx);
	if (at_attr != 0) {
		status = fe_attr_parse_sequence(ctx, &leading);
		if (status != 0) {
			skip_statement(ctx);
			stmt = null_statement(ctx, &loc);
			return stmt;
		}

		/* A fallthrough declaration needs a case or default label next. */
		resolve_fallthrough(ctx);

		is_label = label_follows(ctx);
		if (is_label != 0) {
			stmt = parse_labeled(ctx, NULL, &leading);
			return stmt;
		}

		status = fe_attr_apply(ctx, &leading, FE_AP_STATEMENT, NULL);
		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		if (status != 0) {
			skip_statement(ctx);
			stmt = null_statement(ctx, &loc);
			return stmt;
		}
	} else {
		resolve_fallthrough(ctx);
	}

	/* __attribute__ lists may be the whole statement; before another statement they are warned about and read past. */
	lists = read_attribute_lists(ctx, &gnu, 0);
	if (lists == ATTRIBUTE_LISTS_STATEMENT) {
		stmt = null_statement(ctx, &loc);
		return stmt;
	}

	if (lists == ATTRIBUTE_LISTS_LEADING)
		zc_warning(ctx->diag, &loc, "attributes before a statement are ignored");

	/* A directive may be written between the attributes and the rest of the statement, and stands where the statement does. */
	stmt = parse_pending_directives(ctx, place);
	if (stmt != NULL)
		return stmt;

	token = fe_peek(&ctx->lexer, 0);

	/* A brace opens a compound statement, a semicolon alone is the null statement. */
	if (token->kind == FE_T_PUNCT) {
		if (token->punct == FE_P_LBRACE) {
			stmt = fe_parse_compound(ctx, 1);
			return stmt;
		}

		/* A semicolon alone is a statement that does nothing. */
		if (token->punct == FE_P_SEMICOLON) {
			fe_advance(&ctx->lexer);
			stmt = null_statement(ctx, &loc);
			return stmt;
		}
	}

	/* A keyword names the kind of statement. */
	if (token->kind == FE_T_KEYWORD) {
		keyword = token->keyword;
		switch (keyword) {
		case FE_KW_IF:
			stmt = parse_if(ctx);
			return stmt;
		case FE_KW_SWITCH:
			stmt = parse_switch(ctx);
			return stmt;
		case FE_KW_WHILE:
			stmt = parse_while(ctx);
			return stmt;
		case FE_KW_DO:
			stmt = parse_do(ctx);
			return stmt;
		case FE_KW_FOR:
			stmt = parse_for(ctx);
			return stmt;
		case FE_KW_GOTO:
		case FE_KW_CONTINUE:
		case FE_KW_BREAK:
		case FE_KW_RETURN:
			stmt = parse_jump(ctx);
			return stmt;
		case FE_KW_CASE:
		case FE_KW_DEFAULT:
			stmt = parse_labeled(ctx, NULL, NULL);
			return stmt;
		case FE_KW_ASM:
			stmt = fe_parse_asm_statement(ctx);
			return stmt;
		default:
			break;
		}
	}

	/* An identifier and a colon make a label. */
	if (token->kind == FE_T_IDENT) {
		is_colon = token_is_punct(ctx, 1, FE_P_COLON);
		if (is_colon != 0) {
			stmt = parse_labeled(ctx, NULL, NULL);
			return stmt;
		}
	}

	/* Everything else is an expression statement. */
	stmt = parse_expression_statement(ctx);

	/* Succeeded: the statement that was read. */
	return stmt;
}

/*
 * Reads the OpenMP directives that stand before the current token: the
 * statement of the first one that makes one, or NULL when none does.
 */
static struct fe_stmt *
parse_pending_directives(
	struct fe_ctx *ctx,
	enum fe_omp_place place)
{
	struct fe_stmt *stmt;
	int is_pending;

	/* A directive that fails leaves the next one or the statement itself. */
	for (;;) {
		is_pending = fe_omp_pending(ctx);
		if (is_pending == 0)
			break;

		stmt = fe_omp_parse_pragma(ctx, place);
		if (stmt != NULL)
			return stmt;
	}

	/* No directive made a statement. */
	return NULL;
}

/*
 * Parses a compound statement (C90 6.6.2) from its opening brace.
 *
 * Its declarations come first and its statements after them; a declaration
 * after a statement is an error in C90.  When open_scope is 1 the block gets a
 * scope of its own; a function body passes 0 and is read in the scope that
 * already holds the parameters.  The objects of the block are kept in the
 * order they were declared, for the code generator.
 *
 * Procedure referenced: [C90] 6.6.2 Compound statement, or block.
 */
struct fe_stmt *
fe_parse_compound(
	struct fe_ctx *ctx,
	int open_scope)
{
	struct fe_stmt *block;
	const struct fe_token *token;
	struct zc_loc loc;
	int status;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	block = fe_stmt_new(ctx, FE_S_COMPOUND, &loc);

	/* A compound statement begins with a brace. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LBRACE, "the start of a block");
	if (status == 0) {
		skip_statement(ctx);
		return block;
	}

	/* Reads the items up to the closing brace. */
	parse_block_items(ctx, block, open_scope, 0);

	/* The closing brace is taken when it is there. */
	fe_accept_punct(&ctx->lexer, FE_P_RBRACE);

	/* Succeeded: the compound statement. */
	return block;
}

/*
 * Reads block items in a scope of their own up to '}', EOF or an
 * unclaimed "omp section" pragma, as an FE_S_COMPOUND.
 *
 * Procedure referenced: [OMP52] 11.3 (each section of a sections construct
 * is a structured block sequence).
 */
struct fe_stmt *
fe_parse_block_sequence(
	struct fe_ctx *ctx,
	const struct zc_loc *loc)
{
	struct fe_stmt *block;

	/* The sequence is a compound statement of its own, placed where the caller says. */
	block = fe_stmt_new(ctx, FE_S_COMPOUND, loc);

	/* Reads the items; a section directive ends the sequence. */
	parse_block_items(ctx, block, 1, 1);

	/* Succeeded: the sequence, with the closing brace or the directive still unread. */
	return block;
}

/*
 * Reads the items of block, after its opening brace, up to its closing brace
 * (not consumed), the end of the input or, when stop_at_section is 1, a
 * "section" directive.
 *
 * Declares the objects of the block in a scope of its own when open_scope is
 * 1, keeps them in declaration order for the code generator and ends the
 * scopes of the variable length arrays the block declared.
 */
static void
parse_block_items(
	struct fe_ctx *ctx,
	struct fe_stmt *block,
	int open_scope,
	int stop_at_section)
{
	struct fe_stmt **items_copy;
	struct fe_local_decl *local;
	struct fe_scope_record *record;
	struct fe_symbol **symbols;
	const struct fe_token *token;
	const struct fe_vla_scope *outer_vla_scope;
	struct zc_vec items;
	struct zc_vec locals;
	unsigned long start_line;
	unsigned long start_column;
	unsigned long errors_before;
	unsigned long claimed_before;
	unsigned count;
	unsigned index;
	enum block_place place;
	size_t first_local_label;
	int is_pending;
	int is_section;

	/* A nested block is its own scope; a function body shares the scope of its parameters. */
	if (open_scope != 0)
		fe_scope_push(ctx, FE_SCOPE_BLOCK);

	/* The local labels (__label__) of the block start at the first declaration of it and end with the block. */
	first_local_label = 0;
	if (ctx->function != NULL) {
		first_local_label = ctx->function->local_labels.count;
		parse_local_labels(ctx, first_local_label, 0);
	}

	/* The scopes of the variable length arrays declared in the block end with it (C99 6.8.6.1p1). */
	outer_vla_scope = NULL;
	if (ctx->function != NULL)
		outer_vla_scope = ctx->function->vla_scope;

	zc_vec_init(&items, sizeof(struct fe_stmt *));
	zc_vec_init(&locals, sizeof(struct fe_local_decl));
	place = BLOCK_PLACE_DECLARATIONS;

	/* Reads declarations and statements until the closing brace. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);

		/* The input may end inside the block. */
		if (token->kind == FE_T_EOF) {
			zc_error(ctx->diag, &token->loc, "expected '}' at the end of the input");
			break;
		}

		/* The closing brace ends the block, unless an OpenMP directive written before it is still to be read as an item. */
		if (token->kind == FE_T_PUNCT && token->punct == FE_P_RBRACE) {
			is_pending = fe_omp_pending(ctx);
			if (is_pending == 0)
				break;
		}

		/* A section directive ends the sequence of one section. */
		if (stop_at_section != 0) {
			is_section = at_section_pragma(ctx);
			if (is_section != 0)
				break;
		}

		/* A local label declaration after the first item is an error, but the labels it names are still declared. */
		if (ctx->function != NULL && token->kind == FE_T_KEYWORD && token->keyword == FE_KW_LABEL) {
			parse_local_labels(ctx, first_local_label, 1);
			continue;
		}

		start_line = token->loc.line;
		start_column = token->loc.column;
		errors_before = ctx->diag->error_count;
		claimed_before = ctx->lexer.pragmas_claimed;

		/* Reads one declaration, statement or label. */
		parse_block_item(ctx, &items, &locals, &place);

		/*
		 * An item that failed without consuming anything would repeat forever, so
		 * one token is dropped.  An item that processed an OpenMP directive made
		 * progress by that.
		 */
		token = fe_peek(&ctx->lexer, 0);
		if (ctx->diag->error_count != errors_before &&
		    token->kind != FE_T_EOF &&
		    token->loc.line == start_line &&
		    token->loc.column == start_column &&
		    ctx->lexer.pragmas_claimed == claimed_before)
			fe_advance(&ctx->lexer);
	}

	/* The items move into the arena, where the tree keeps them. */
	count = (unsigned)items.count;
	if (count != 0) {
		items_copy = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_stmt *), 8);
		for (index = 0; index < count; index++)
			items_copy[index] = *(struct fe_stmt **)zc_vec_at(&items, index);

		block->items = items_copy;
		block->item_count = count;
	}

	/* The objects the block declared are recorded in declaration order for the slots of the code generator. */
	record = zc_arena_alloc(&ctx->arena, sizeof(*record), 8);
	count = (unsigned)locals.count;
	if (count != 0) {
		symbols = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_symbol *), 8);
		for (index = 0; index < count; index++) {
			local = zc_vec_at(&locals, index);
			symbols[index] = local->symbol;
		}

		record->symbols = symbols;
		record->count = count;
	}

	block->scope = record;
	zc_vec_free(&items);
	zc_vec_free(&locals);

	/* A scope that is still open here was begun by a declaration of this block. */
	if (ctx->function != NULL) {
		if (ctx->function->vla_scope != outer_vla_scope)
			block->has_vla = 1;

		ctx->function->vla_scope = outer_vla_scope;
	}

	/* The local labels end with the block; each that was named by a goto has to be defined in it. */
	if (ctx->function != NULL)
		check_local_labels(ctx, first_local_label);

	/* The block's scope ends with the block. */
	if (open_scope != 0)
		fe_scope_pop(ctx);
}

/*
 * Reads the local label declarations (__label__ a, b;) at the current token
 * and declares each label in the block whose labels start at first.
 *
 * misplaced says that the declaration is not at the start of its block, which
 * is an error; the labels are declared anyway so their uses do not follow it
 * with errors of their own.
 */
static void
parse_local_labels(
	struct fe_ctx *ctx,
	size_t first,
	int misplaced)
{
	const struct fe_token *token;
	struct fe_symbol **other;
	struct zc_loc loc;
	unsigned long errors_before;
	size_t index;
	int duplicate;

	/* One declaration per keyword; several may follow one another. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_KEYWORD || token->keyword != FE_KW_LABEL)
			return;

		loc = token->loc;
		errors_before = ctx->diag->error_count;
		fe_advance(&ctx->lexer);
		if (misplaced != 0)
			zc_error(ctx->diag, &loc, "a local label declaration must come at the start of a block");

		/* The names are separated by commas. */
		for (;;) {
			token = fe_peek(&ctx->lexer, 0);
			if (token->kind != FE_T_IDENT) {
				zc_error(ctx->diag, &token->loc, "expected a label name in a local label declaration");
				break;
			}

			/* A name may be declared once in a block. */
			duplicate = 0;
			for (index = first; index < ctx->function->local_labels.count; index++) {
				other = zc_vec_at(&ctx->function->local_labels, index);
				if (strcmp((*other)->name, token->spelling) == 0)
					duplicate = 1;
			}

			if (duplicate != 0)
				zc_error(ctx->diag, &token->loc, "label '%s' is declared twice in a block", token->spelling);
			else
				fe_label_declare_local(ctx, token->spelling, &token->loc);

			fe_advance(&ctx->lexer);
			token = fe_peek(&ctx->lexer, 0);
			if (token->kind != FE_T_PUNCT || token->punct != FE_P_COMMA)
				break;

			fe_advance(&ctx->lexer);
		}

		expect_closing(ctx, FE_P_SEMICOLON, "the local label declaration", errors_before);
	}
}

/*
 * Ends the local labels of a block, the ones from index first on: each that a
 * goto named but no statement defined is an error.
 */
static void
check_local_labels(
	struct fe_ctx *ctx,
	size_t first)
{
	struct fe_symbol **entry;
	struct fe_symbol *label;
	size_t index;

	/* Looks at each label the block declared. */
	for (index = first; index < ctx->function->local_labels.count; index++) {
		entry = zc_vec_at(&ctx->function->local_labels, index);
		label = *entry;
		if (label->used != 0 && label->label_defined == 0)
			zc_error(ctx->diag, &label->loc, "label '%s' is used but not defined", label->name);
	}

	/* The labels are out of scope from here on. */
	ctx->function->local_labels.count = first;
}

/*
 * Tells whether the first unclaimed OpenMP pragma of the current token is
 * the section directive: 1 or 0.
 */
static int
at_section_pragma(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	const struct fe_pragma *pragma;
	int is_equal;

	/* Without openmp no pragma is an OpenMP directive. */
	if (ctx->options->openmp == 0)
		return 0;

	/* Looks for the first OpenMP pragma that no entry has processed. */
	token = fe_peek(&ctx->lexer, 0);
	for (pragma = token->pragmas; pragma != NULL; pragma = pragma->next) {
		if (pragma->kind != FE_PRAGMA_OMP)
			continue;

		if (pragma->claimed != 0)
			continue;

		/* The directive name is the first token of the line. */
		if (pragma->token_count == 0)
			return 0;

		if (pragma->tokens[0].kind != PP_TOKEN_IDENTIFIER)
			return 0;

		is_equal = strcmp(pragma->tokens[0].spelling, "section");
		if (is_equal != 0)
			return 0;

		/* Succeeded: the next directive is a section. */
		return 1;
	}

	/* No unclaimed OpenMP pragma. */
	return 0;
}

/*
 * Reads the body of a function and checks its labels: 0, or -1 when errors were
 * reported.
 *
 * The caller has made the parameters the current scope.  The body is kept in
 * function->body; a label that was used but never defined is an error.  The
 * tables the body needed (the labels and the stack of switch statements) are
 * freed here, and ctx->function is set back to NULL.
 *
 * Procedure referenced: [C90] 6.7.1 Function definitions; 6.1.2.1 (the scope
 * of a label is the function).
 */
int
fe_parse_function_body(
	struct fe_ctx *ctx,
	struct fe_function *function)
{
	unsigned long errors_before;

	errors_before = ctx->diag->error_count;
	ctx->function = function;

	/* Reads the block in the scope of the parameters. */
	function->body = fe_parse_compound(ctx, 0);

	/* Every label that was named by a goto has to be defined somewhere in the function. */
	check_labels_defined(ctx, function);

	/* The labels whose address was taken move into the arena, where code generation finds them. */
	function->addr_label_count = (unsigned)function->addr_labels.count;
	if (function->addr_label_count != 0) {
		function->addr_label_list = zc_arena_alloc(&ctx->arena, (size_t)function->addr_label_count * sizeof(struct fe_symbol *), 8);
		memcpy(function->addr_label_list, function->addr_labels.items, (size_t)function->addr_label_count * sizeof(struct fe_symbol *));
	}

	/* No goto may enter or leave the structured block of an OpenMP construct. */
	if (ctx->options->openmp != 0)
		fe_omp_check_function(ctx, function);

	/* The tables that only the parser needed are released; the tree keeps what it needs in the arena. */
	zc_hash_free(&function->labels);
	zc_vec_free(&function->switch_stack);
	zc_vec_free(&function->gotos);
	zc_vec_free(&function->local_labels);
	zc_vec_free(&function->addr_labels);
	ctx->function = NULL;

	/* Reports whether the body had errors. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the body is read. */
	return 0;
}

/*
 * Returns a new zero-filled statement node (arena).
 */
struct fe_stmt *
fe_stmt_new(
	struct fe_ctx *ctx,
	enum fe_stmt_kind kind,
	const struct zc_loc *loc)
{
	struct fe_stmt *stmt;

	/* Takes zero-filled storage for the node. */
	stmt = zc_arena_alloc(&ctx->arena, sizeof(*stmt), 8);
	stmt->kind = kind;

	/* A node made without a place keeps the zero place. */
	if (loc != NULL)
		stmt->loc = *loc;

	/* Succeeded: the new node. */
	return stmt;
}

/*
 * Writes a statement as an S-expression on one line.
 *
 * A compound statement is (block item...), where a declaration item is
 * <decl name : type> for each object; the other statements are (if c a b),
 * (while c s), (do s c), (for init cond step s) with - for an omitted part,
 * (switch e s), (case e s), (default s), (label L s), (goto L), (break),
 * (continue), (return e), (expr e) and (null).
 */
void
fe_stmt_dump(
	const struct fe_stmt *stmt,
	struct zc_buf *out)
{
	/* Writes the tree from its root. */
	dump_stmt(stmt, 0, out);
}

/*
 * Parses an if statement (C90 6.6.4.1) from the keyword.
 *
 * An else belongs to the nearest if that has none, which reading the then
 * statement first gives for free.
 */
static struct fe_stmt *
parse_if(
	struct fe_ctx *ctx)
{
	struct fe_stmt *stmt;
	struct fe_expr *condition;
	const struct fe_token *token;
	struct zc_loc loc;
	struct zc_loc saved_loc;
	int saved_pending;
	int has_else;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	/* Reads the condition and the statement it guards. */
	condition = parse_parenthesized(ctx, "if");
	condition = condition_expression(ctx, condition);

	stmt = fe_stmt_new(ctx, FE_S_IF, &loc);
	stmt->expr = condition;
	stmt->body = fe_parse_statement(ctx);

	/* An else attaches to this if. */
	has_else = fe_accept_keyword(&ctx->lexer, FE_KW_ELSE);
	if (has_else != 0) {
		/*
		 * A fallthrough declaration that ends the guarded statement is followed in
		 * execution by what follows the whole if statement, not by the else part, so
		 * the else part is read without it and it is put back after.
		 */
		saved_pending = ctx->function->fallthrough_pending;
		saved_loc = ctx->function->fallthrough_loc;
		ctx->function->fallthrough_pending = 0;

		stmt->else_body = fe_parse_statement(ctx);

		/* One declaration is kept for both parts: a standard one, whose missing label is an error, before a GNU one. */
		if (saved_pending != 0 && ctx->function->fallthrough_pending != FE_FALLTHROUGH_STANDARD) {
			ctx->function->fallthrough_pending = saved_pending;
			ctx->function->fallthrough_loc = saved_loc;
		}
	}

	/* Succeeded: the if statement. */
	return stmt;
}

/*
 * Parses a switch statement (C90 6.6.4.2) from the keyword and collects its
 * case list.
 *
 * The controlling expression has to be of integer type; its promoted type is
 * the type every case value is converted to.  The switch is the innermost one
 * while its body is read, so a case label finds it on the stack; when the body
 * is done the values are checked for duplicates.
 */
static struct fe_stmt *
parse_switch(
	struct fe_ctx *ctx)
{
	struct fe_stmt *stmt;
	struct fe_expr *control;
	struct fe_switch_info *info;
	struct switch_frame *frame;
	struct fe_function *function;
	const struct fe_token *token;
	struct zc_loc loc;
	int is_integer;
	int is_int128;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);
	function = ctx->function;

	/* Reads the controlling expression and, after typing it, requires an integer. */
	control = parse_parenthesized(ctx, "switch");
	frame = zc_arena_alloc(&ctx->arena, sizeof(*frame), 8);
	frame->vla_scope = function->vla_scope;
	frame->stmt_expr_scope = function->stmt_expr_scope;
	info = &frame->info;
	zc_vec_init(&info->cases, sizeof(struct fe_case));
	if (ctx->options->syntax_only == 0) {
		control = full_expression(ctx, control);
		control = fe_sema_rvalue(ctx, control);
		is_integer = fe_type_is_integer(control->type);
		is_int128 = fe_type_is_int128(control->type);
		if (is_integer == 0) {
			zc_error(ctx->diag, &control->loc, "the controlling expression of a switch is not an integer");
			info->control_type = ctx->basic[FE_TY_INT];
		} else if (is_int128 != 0) {
			zc_error(ctx->diag, &control->loc, "a switch on a 128-bit integer is not supported");
			info->control_type = ctx->basic[FE_TY_INT];
		} else {
			info->control_type = fe_type_promote(ctx, control->type);
		}
	}

	stmt = fe_stmt_new(ctx, FE_S_SWITCH, &loc);
	stmt->expr = control;
	stmt->switch_info = info;
	stmt->vla_scope = function->vla_scope;

	/* The switch is the innermost one, and a break leaves it, while its body is read. */
	*(struct fe_switch_info **)zc_vec_push(&function->switch_stack) = info;
	function->breakable_depth++;
	stmt->body = fe_parse_statement(ctx);
	function->breakable_depth--;
	zc_vec_truncate(&function->switch_stack, function->switch_stack.count - 1);

	/* A fallthrough declaration cannot reach out of the body of its switch. */
	end_fallthrough_scope(ctx);

	/* No value may be used by two cases. */
	check_case_duplicates(ctx, info);

	/* The case list moves into the arena, where the tree keeps it. */
	freeze_cases(ctx, info);

	/* Succeeded: the switch statement. */
	return stmt;
}

/*
 * Parses a while statement (C90 6.6.5.1) from the keyword.
 */
static struct fe_stmt *
parse_while(
	struct fe_ctx *ctx)
{
	struct fe_stmt *stmt;
	struct fe_expr *condition;
	const struct fe_token *token;
	struct zc_loc loc;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	/* Reads the condition, then the body inside the loop. */
	condition = parse_parenthesized(ctx, "while");
	condition = condition_expression(ctx, condition);

	stmt = fe_stmt_new(ctx, FE_S_WHILE, &loc);
	stmt->expr = condition;
	stmt->body = parse_loop_body(ctx);

	/* Succeeded: the while statement. */
	return stmt;
}

/*
 * Parses a do statement (C90 6.6.5.2) from the keyword.
 *
 * The condition follows the body, after the keyword while, and the whole
 * statement ends with a semicolon.
 */
static struct fe_stmt *
parse_do(
	struct fe_ctx *ctx)
{
	struct fe_stmt *stmt;
	struct fe_expr *condition;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	int has_while;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	stmt = fe_stmt_new(ctx, FE_S_DO, &loc);
	stmt->body = parse_loop_body(ctx);

	/* The body is followed by while ( condition ) and a semicolon. */
	errors_before = ctx->diag->error_count;
	has_while = fe_accept_keyword(&ctx->lexer, FE_KW_WHILE);
	if (has_while == 0) {
		token = fe_peek(&ctx->lexer, 0);
		zc_error(ctx->diag, &token->loc, "expected 'while' after the body of a do statement");
		skip_statement(ctx);
		return stmt;
	}

	condition = parse_parenthesized(ctx, "while");
	condition = condition_expression(ctx, condition);
	stmt->expr = condition;
	expect_closing(ctx, FE_P_SEMICOLON, "the do statement", errors_before);

	/* Succeeded: the do statement. */
	return stmt;
}

/*
 * Parses a for statement (C90 6.6.5.3) from the keyword.
 *
 * The three parts between the parentheses are each an expression that may be
 * omitted; a missing condition means forever.  A declaration in the first part
 * is a feature of the later standards, and in C90 it is an error whose header
 * is skipped so that the body is still read.
 */
static struct fe_stmt *
parse_for(
	struct fe_ctx *ctx)
{
	struct fe_stmt *stmt;
	struct fe_expr *expr;
	struct fe_attr_seq leading;
	const struct fe_attr_seq *leading_ptr;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	int status;
	int is_semicolon;
	int is_close;
	int is_declaration;
	int at_attr;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	stmt = fe_stmt_new(ctx, FE_S_FOR, &loc);
	errors_before = ctx->diag->error_count;

	/* The header is in parentheses. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "for");
	if (status == 0) {
		skip_statement(ctx);
		return stmt;
	}

	/* A declaration in the first part may start with an attribute specifier sequence. */
	leading_ptr = NULL;
	at_attr = fe_attr_at_start(ctx);
	if (at_attr != 0) {
		status = fe_attr_parse_sequence(ctx, &leading);
		if (status != 0) {
			skip_for_header(ctx);
			stmt->body = parse_loop_body(ctx);
			return stmt;
		}

		leading_ptr = &leading;
	}

	/* A declaration in the first part belongs to the later standards. */
	is_declaration = fe_is_declaration_start(ctx);
	if (at_attr != 0)
		is_declaration = 1;

	if (is_declaration != 0) {
		if (ctx->options->standard != FE_STD_C89) {
			/* The later standards read the whole statement, the body included, inside the scope of the declaration. */
			stmt = parse_for_declaration(ctx, stmt, leading_ptr);
			return stmt;
		}

		token = fe_peek(&ctx->lexer, 0);
		zc_error(ctx->diag, &token->loc, "a declaration in a for statement is not allowed in C90");
		skip_for_header(ctx);
		stmt->body = parse_loop_body(ctx);
		return stmt;
	}

	/* The first part is evaluated once before the loop. */
	is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (is_semicolon == 0) {
		expr = fe_parse_expression(ctx);
		stmt->expr = full_expression(ctx, expr);
	}

	expect_closing(ctx, FE_P_SEMICOLON, "the first part of for", errors_before);

	/* The second part is the condition, tested before each iteration. */
	is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (is_semicolon == 0) {
		expr = fe_parse_expression(ctx);
		stmt->cond = condition_expression(ctx, expr);
	}

	expect_closing(ctx, FE_P_SEMICOLON, "the condition of for", errors_before);

	/* The third part is evaluated after each iteration. */
	is_close = token_is_punct(ctx, 0, FE_P_RPAREN);
	if (is_close == 0) {
		expr = fe_parse_expression(ctx);
		stmt->step = full_expression(ctx, expr);
	}

	expect_closing(ctx, FE_P_RPAREN, "the header of for", errors_before);
	stmt->body = parse_loop_body(ctx);

	/* Succeeded: the for statement. */
	return stmt;
}

/*
 * Types the operand of goto * as a full expression and a pointer value.
 */
static struct fe_expr *
computed_goto_operand(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *typed;

	/* The syntax-only mode has no typing. */
	if (ctx->options->syntax_only != 0)
		return expr;

	typed = full_expression(ctx, expr);
	typed = fe_sema_rvalue(ctx, typed);
	if (typed->type != NULL && typed->type->kind != FE_TY_POINTER)
		zc_error(ctx->diag, &typed->loc, "the operand of goto * is not a pointer");

	/* Succeeded: the typed operand. */
	return typed;
}

/*
 * Parses goto, continue, break and return (C90 6.6.6) from the keyword.
 *
 * A continue needs an enclosing loop and a break an enclosing loop or switch,
 * which the counters of the function say.
 */
static struct fe_stmt *
parse_jump(
	struct fe_ctx *ctx)
{
	struct fe_stmt *stmt;
	struct fe_symbol *label;
	struct fe_expr *expr;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	enum fe_keyword keyword;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	keyword = token->keyword;
	errors_before = ctx->diag->error_count;

	fe_advance(&ctx->lexer);

	/* A return has its own rules about the value. */
	if (keyword == FE_KW_RETURN) {
		stmt = parse_return(ctx, &loc);
		return stmt;
	}

	/* A goto names a label, which may be defined later in the function. */
	if (keyword == FE_KW_GOTO) {
		stmt = fe_stmt_new(ctx, FE_S_GOTO, &loc);
		stmt->vla_scope = ctx->function->vla_scope;
		stmt->stmt_expr_scope = ctx->function->stmt_expr_scope;
		*(struct fe_stmt **)zc_vec_push(&ctx->function->gotos) = stmt;
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_PUNCT && token->punct == FE_P_STAR) {
			/* goto *expression (GNU): the label is the one whose address the pointer holds. */
			fe_advance(&ctx->lexer);
			expr = fe_parse_expression(ctx);
			stmt->expr = computed_goto_operand(ctx, expr);
		} else if (token->kind == FE_T_IDENT) {
			label = fe_label_lookup(ctx, token->spelling, &token->loc);
			label->used = 1;
			stmt->label = label;
			fe_advance(&ctx->lexer);
		} else {
			zc_error(ctx->diag, &token->loc, "expected a label name after goto");
		}

		expect_closing(ctx, FE_P_SEMICOLON, "the goto statement", errors_before);
		return stmt;
	}

	/* A continue repeats the innermost loop. */
	if (keyword == FE_KW_CONTINUE) {
		stmt = fe_stmt_new(ctx, FE_S_CONTINUE, &loc);
		if (ctx->function->loop_depth == 0)
			zc_error(ctx->diag, &loc, "a continue statement is not inside a loop");

		expect_closing(ctx, FE_P_SEMICOLON, "the continue statement", errors_before);
		return stmt;
	}

	/* A break leaves the innermost loop or switch. */
	stmt = fe_stmt_new(ctx, FE_S_BREAK, &loc);
	if (ctx->function->breakable_depth == 0)
		zc_error(ctx->diag, &loc, "a break statement is not inside a loop or a switch");

	expect_closing(ctx, FE_P_SEMICOLON, "the break statement", errors_before);

	/* Succeeded: the break statement. */
	return stmt;
}

/*
 * Parses a labeled statement (C90 6.6.1): an identifier label, a case or a
 * default, up to and including the statement it labels.
 *
 * A case and a default are recorded in the case list of the innermost switch;
 * outside a switch they are errors, but the statement is still read.
 * leaves_rest is not NULL when the label stands directly in a compound
 * statement, where a declaration or the closing brace may follow it; it says
 * then whether what follows the label is left for the block to read (1) or
 * was read as the statement of the label (0).
 */
static struct fe_stmt *
parse_labeled(
	struct fe_ctx *ctx,
	int *leaves_rest,
	const struct fe_attr_seq *label_attrs)
{
	struct fe_stmt *stmt;
	struct fe_expr *expr;
	struct fe_symbol *label;
	struct fe_switch_info *info;
	const struct switch_frame *frame;
	struct fe_function *function;
	const struct fe_token *token;
	struct zc_loc loc;
	struct zc_loc range_loc;
	const char *name;
	unsigned long errors_before;
	int is_default;
	int is_range;
	int range_from_system;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	errors_before = ctx->diag->error_count;

	function = ctx->function;

	/* An identifier label names a place a goto can jump to. */
	if (token->kind == FE_T_IDENT) {
		name = token->spelling;
		fe_advance(&ctx->lexer);
		fe_advance(&ctx->lexer);

		label = fe_label_lookup(ctx, name, &loc);
		if (label_attrs != NULL)
			fe_attr_apply(ctx, label_attrs, FE_AP_LABEL, &label->attrs);

		if (label->label_defined != 0)
			zc_error(ctx->diag, &loc, "label '%s' is defined twice", name);

		label->label_defined = 1;
		label->vla_scope = function->vla_scope;
		label->stmt_expr_scope = function->stmt_expr_scope;
		stmt = fe_stmt_new(ctx, FE_S_LABEL, &loc);
		stmt->label = label;
		stmt->body = parse_label_body(ctx, leaves_rest, name);
		return stmt;
	}

	/* Attributes of a case or default label have no entity to keep their effect. */
	if (label_attrs != NULL)
		fe_attr_apply(ctx, label_attrs, FE_AP_LABEL, NULL);

	/* A case or default names a value of the innermost switch. */
	is_default = 0;
	if (token->keyword == FE_KW_DEFAULT)
		is_default = 1;

	fe_advance(&ctx->lexer);
	if (is_default == 0) {
		expr = fe_parse_conditional(ctx);
		stmt = fe_stmt_new(ctx, FE_S_CASE, &loc);
		stmt->expr = expr;

		/* A range case LOW ... HIGH (GNU) names every value from one end to the other. */
		is_range = token_is_punct(ctx, 0, FE_P_ELLIPSIS);
		if (is_range != 0) {
			token = fe_peek(&ctx->lexer, 0);
			range_loc = token->loc;
			range_from_system = token->from_system_header;
			fe_advance(&ctx->lexer);
			stmt->range_last = fe_parse_conditional(ctx);
			fe_extension(ctx, &range_loc, range_from_system, FE_EXT_CASE_RANGE, "case ranges");
		}
	} else {
		stmt = fe_stmt_new(ctx, FE_S_DEFAULT, &loc);
	}

	expect_closing(ctx, FE_P_COLON, "the label", errors_before);
	stmt->vla_scope = function->vla_scope;

	/* Outside a switch the label has no list to join. */
	if (function->switch_stack.count == 0) {
		if (is_default != 0)
			zc_error(ctx->diag, &loc, "a default label is not inside a switch");
		else
			zc_error(ctx->diag, &loc, "a case label is not inside a switch");

		stmt->body = parse_label_body(ctx, leaves_rest, NULL);
		return stmt;
	}

	/* The innermost switch gets the value, in source order. */
	info = *(struct fe_switch_info **)zc_vec_at(&function->switch_stack, function->switch_stack.count - 1);

	/* The switch jumps to the label, which may not be in the scope of a variable length array the switch is not in (C99 6.8.4.2p2). */
	frame = (const struct switch_frame *)info;
	if (frame->vla_scope != stmt->vla_scope)
		zc_error(ctx->diag, &loc, "switch jumps into the scope of a variable length array");

	/* Nor may the label be inside a statement expression the switch is not in. */
	if (frame->stmt_expr_scope != function->stmt_expr_scope)
		zc_error(ctx->diag, &loc, "switch jumps into a statement expression");

	if (is_default != 0) {
		if (info->has_default != 0)
			zc_error(ctx->diag, &loc, "a switch has more than one default label");

		info->has_default = 1;
		add_case(info, stmt, 0, 0, 1, 0);
	} else {
		record_case(ctx, info, stmt);
	}

	stmt->body = parse_label_body(ctx, leaves_rest, NULL);

	/* Succeeded: the labeled statement. */
	return stmt;
}

/*
 * Tells whether the next tokens start a label: an identifier and a colon, a
 * case or a default: 1 or 0.
 */
static int
label_follows(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	int is_colon;

	token = fe_peek(&ctx->lexer, 0);

	/* A case or default starts a label. */
	if (token->kind == FE_T_KEYWORD && (token->keyword == FE_KW_CASE || token->keyword == FE_KW_DEFAULT))
		return 1;

	/* An identifier and a colon make a label. */
	if (token->kind == FE_T_IDENT) {
		is_colon = token_is_punct(ctx, 1, FE_P_COLON);
		if (is_colon != 0)
			return 1;
	}

	/* Anything else is not a label. */
	return 0;
}

/*
 * Parses the statement a label labels.
 *
 * Procedure referenced: [C23] 6.8.2p4 and 6.8.3p2 (a label is a block item
 * of its own and is translated as if a null statement followed it).  A
 * label that stands in a compound statement (leaves_rest is not NULL) and is
 * followed by a declaration, another label or the closing brace therefore
 * labels a null statement and leaves what follows to the block.  Before C23
 * a declaration or the closing brace there is an extension.
 *
 * Where a single statement is needed a declaration after a label is one
 * error in every edition; the declaration is still read, so the names it
 * declares are known to the code that follows (C99 6.8.1, 6.8.2).
 *
 * __attribute__ lists after a named label (is_named) appertain to the label,
 * where none of them has an effect; after case and default they begin the
 * statement or the declaration that follows.
 */
static struct fe_stmt *
parse_label_body(
	struct fe_ctx *ctx,
	int *leaves_rest,
	const char *label_name)
{
	struct fe_stmt *body;
	const struct fe_attrs *gnu_ptr;
	struct fe_attrs gnu;
	enum attribute_lists lists;
	const struct fe_token *token;
	struct zc_vec locals;
	struct zc_loc loc;
	int starts_declaration;
	int is_close;
	int is_label;
	int is_attribute;
	int is_pending;
	int from_system;

	/* The label takes the statement that follows until the block is found to go on with it. */
	if (leaves_rest != NULL)
		*leaves_rest = 0;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	from_system = token->from_system_header;

	/* An OpenMP directive after the label is the label's statement in every standard; the rule of a block below would leave it to the block. */
	is_pending = fe_omp_pending(ctx);
	if (is_pending != 0) {
		ctx->omp_statement_place = FE_OMP_AFTER_LABEL;
		body = fe_parse_statement(ctx);
		return body;
	}

	/* The lists of a named label are read with it, and a semicolon after them is the statement it labels. */
	if (label_name != NULL) {
		lists = read_attribute_lists(ctx, &gnu, 1);
		if (lists != ATTRIBUTE_LISTS_NONE)
			fe_builtin_check_place(ctx, &loc, &gnu, FE_PLACE_LABEL, label_name, from_system);

		if (lists == ATTRIBUTE_LISTS_STATEMENT) {
			body = null_statement(ctx, &loc);
			return body;
		}

		/* A declaration that follows does not get them, which its author may have meant. */
		starts_declaration = fe_is_declaration_start(ctx);
		if (lists == ATTRIBUTE_LISTS_LEADING && starts_declaration != 0)
			zc_warning(ctx->diag, &loc, "attributes between a label and a declaration belong to the label and are ignored");
	}

	/* In a block the label labels a null statement when a declaration, an attribute specifier sequence, a label or the end of the block follows. */
	if (leaves_rest != NULL)
		fe_skip_extension_before_attributes(ctx);

	starts_declaration = fe_is_declaration_start(ctx);
	if (leaves_rest != NULL) {
		is_close = token_is_punct(ctx, 0, FE_P_RBRACE);
		is_label = label_follows(ctx);
		is_attribute = fe_attr_at_start(ctx);
		if (is_close != 0) {
			token = fe_peek(&ctx->lexer, 0);
			fe_extension(ctx, &token->loc, token->from_system_header, FE_EXT_LABEL_AT_END, "a label at the end of a compound statement");
		}

		if (is_close != 0 || is_label != 0 || starts_declaration != 0 || is_attribute != 0) {
			*leaves_rest = 1;
			body = null_statement(ctx, &loc);
			return body;
		}
	}

	/* A statement is read as usual. */
	if (starts_declaration == 0) {
		body = fe_parse_statement(ctx);
		return body;
	}

	/* __attribute__ lists that a semicolon follows are a statement, not a declaration. */
	gnu_ptr = NULL;
	lists = read_attribute_lists(ctx, &gnu, 0);
	if (lists == ATTRIBUTE_LISTS_STATEMENT) {
		body = null_statement(ctx, &loc);
		return body;
	}

	if (lists == ATTRIBUTE_LISTS_LEADING)
		gnu_ptr = &gnu;

	/* A declaration is reported once and read for the names it declares. */
	zc_error(ctx->diag, &loc, "a label has to be followed by a statement, not a declaration");
	zc_vec_init(&locals, sizeof(struct fe_local_decl));
	fe_parse_block_declaration_after_attrs(ctx, &locals, NULL, gnu_ptr);
	zc_vec_free(&locals);
	body = null_statement(ctx, &loc);

	/* Succeeded: a null statement stands for the declaration. */
	return body;
}

/*
 * Parses an expression statement (C90 6.6.3) up to its semicolon.
 *
 * When the expression already reported an error, the rest of the statement is
 * skipped without a second report.
 */
static struct fe_stmt *
parse_expression_statement(
	struct fe_ctx *ctx)
{
	struct fe_stmt *stmt;
	struct fe_expr *expr;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	errors_before = ctx->diag->error_count;

	/* Reads the expression. */
	expr = fe_parse_expression(ctx);
	stmt = fe_stmt_new(ctx, FE_S_EXPR, &loc);
	stmt->expr = expr;

	/* After a mistake in the expression the rest of the statement is dropped. */
	if (ctx->diag->error_count != errors_before) {
		skip_statement(ctx);
		return stmt;
	}

	/* The statement ends with a semicolon, and its expression is a full expression. */
	fe_expect_punct(&ctx->lexer, FE_P_SEMICOLON, "the expression");
	stmt->expr = full_expression(ctx, expr);

	/* The value of the expression is discarded. */
	if (ctx->options->syntax_only == 0 && ctx->diag->error_count == errors_before)
		fe_sema_check_discard(ctx, stmt->expr);

	/* Succeeded: the expression statement. */
	return stmt;
}

/*
 * Types a full expression, except in the syntax-only mode, where it is left as
 * it was parsed.
 */
static struct fe_expr *
full_expression(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *typed;

	/* The syntax-only mode has no typing. */
	if (ctx->options->syntax_only != 0)
		return expr;

	/* Types the whole tree and inserts the conversions. */
	typed = fe_sema_full_expr(ctx, expr);

	/* Succeeded: the typed tree. */
	return typed;
}

/*
 * Reports the case values that two cases of one switch share (C90 6.6.4.2): 0,
 * or -1 when there are duplicates.
 *
 * A case stands for the values from its lower end to its upper end.  The
 * cases are sorted by lower end, equal ones staying in source order, and one
 * that starts at or below the highest upper end so far overlaps the case that
 * reaches it; the later of the two in the source is reported at its own place.
 */
static int
check_case_duplicates(
	struct fe_ctx *ctx,
	struct fe_switch_info *info)
{
	struct case_key *keys;
	struct fe_case *entry;
	struct fe_case *first;
	size_t count;
	size_t used;
	size_t index;
	size_t highest;
	size_t later;
	size_t earlier;
	uint64_t bias;
	int failed;

	count = info->cases.count;
	failed = 0;

	/* One case, or none, cannot repeat. */
	if (count < 2)
		return 0;

	/* Collects the values of the case labels; default and empty ranges have none. */
	bias = case_bias(ctx, info);
	keys = zc_xmalloc(count * sizeof(*keys));
	used = 0;
	for (index = 0; index < count; index++) {
		entry = zc_vec_at(&info->cases, index);
		if (entry->is_default != 0 || entry->is_empty != 0)
			continue;

		keys[used].value = entry->value ^ bias;
		keys[used].last = entry->last ^ bias;
		keys[used].index = index;
		used++;
	}

	/* Sorts by lower end, so overlapping cases follow each other. */
	qsort(keys, used, sizeof(*keys), compare_case_keys);

	/* A case that starts within the values seen so far repeats the one that reaches highest. */
	highest = 0;
	for (index = 1; index < used; index++) {
		if (keys[index].value <= keys[highest].last) {
			later = keys[index].index;
			earlier = keys[highest].index;
			if (later < earlier) {
				later = keys[highest].index;
				earlier = keys[index].index;
			}

			entry = zc_vec_at(&info->cases, later);
			first = zc_vec_at(&info->cases, earlier);
			zc_error(ctx->diag, &entry->stmt->loc, "duplicate case value");
			zc_note(ctx->diag, &first->stmt->loc, "the value is first used here");
			failed = 1;
		}

		/* The case reaching highest is the one later cases are compared with; of equal ones the latest. */
		if (keys[index].last >= keys[highest].last)
			highest = index;
	}

	free(keys);

	/* Reports whether any value was used twice. */
	if (failed != 0)
		return -1;

	/* Succeeded: every case value is different. */
	return 0;
}

/*
 * Skips what is left of the block that holds a statement nested too deeply.
 *
 * Unlike skip_statement, a semicolon at the outermost level does not end it:
 * the rest of the block would otherwise be read as statements one level up,
 * each adding an error.  It stops at the end of the input or at a closer of
 * an outer level, which it leaves for the construct that owns it.
 */
static void
skip_to_block_end(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned long depth;

	/* Reads tokens, keeping the brackets balanced. */
	depth = 0;
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;
		if (token->kind == FE_T_PUNCT) {
			if (token->punct == FE_P_LPAREN ||
			    token->punct == FE_P_LBRACKET ||
			    token->punct == FE_P_LBRACE) {
				depth++;
			} else if (token->punct == FE_P_RPAREN ||
			           token->punct == FE_P_RBRACKET ||
			           token->punct == FE_P_RBRACE) {
				if (depth == 0)
					return;
				depth--;
			}
		}

		/* A pragma is claimed by fe_skip_token, which fe_advance would diagnose. */
		fe_skip_token(&ctx->lexer);
	}
}

/*
 * Skips the rest of a statement after an error.
 *
 * A semicolon at the outermost level ends the statement and is consumed; a
 * closing brace at the outermost level is left for the block that owns it; a
 * brace that opens at the outermost level is skipped with its contents, and
 * the statement ends after it.
 */
static void
skip_statement(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned depth;

	depth = 0;

	/* Drops tokens until the statement is over. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;

		/* Only punctuators change the nesting or end the statement. */
		if (token->kind == FE_T_PUNCT) {
			/* A brace that opens at the outermost level starts a nested block to be skipped whole. */
			if (token->punct == FE_P_LBRACE) {
				depth++;
				fe_skip_token(&ctx->lexer);
				continue;
			}

			/* A closing brace is the end of a nested block, or the end of the enclosing block. */
			if (token->punct == FE_P_RBRACE) {
				if (depth == 0)
					return;

				depth--;
				fe_skip_token(&ctx->lexer);
				if (depth == 0)
					return;

				continue;
			}

			/* A semicolon outside a nested block ends the statement. */
			if (token->punct == FE_P_SEMICOLON && depth == 0) {
				fe_skip_token(&ctx->lexer);
				return;
			}
		}

		fe_skip_token(&ctx->lexer);
	}
}

/*
 * Writes one statement as an S-expression; depth is how deep the statement is
 * nested, and a statement deeper than the limit is written as (...).
 */
static void
dump_stmt(
	const struct fe_stmt *stmt,
	unsigned depth,
	struct zc_buf *out)
{
	unsigned index;

	/* A missing statement has no text of its own. */
	if (stmt == NULL) {
		zc_buf_puts(out, "(null)");
		return;
	}

	/* A tree this deep is abbreviated. */
	if (depth > DUMP_DEPTH_LIMIT) {
		zc_buf_puts(out, "(...)");
		return;
	}

	/* Writes the form of the kind. */
	switch (stmt->kind) {
	case FE_S_NULL:
		zc_buf_puts(out, "(null)");
		break;
	case FE_S_EXPR:
		zc_buf_puts(out, "(expr ");
		fe_expr_dump(stmt->expr, out);
		zc_buf_putc(out, ')');
		break;
	case FE_S_COMPOUND:
		zc_buf_puts(out, "(block");
		for (index = 0; index < stmt->item_count; index++) {
			zc_buf_putc(out, ' ');
			dump_stmt(stmt->items[index], depth + 1, out);
		}

		zc_buf_putc(out, ')');
		break;
	case FE_S_DECL:
		dump_declarations(stmt, out);
		break;
	case FE_S_IF:
		zc_buf_puts(out, "(if ");
		fe_expr_dump(stmt->expr, out);
		zc_buf_putc(out, ' ');
		dump_stmt(stmt->body, depth + 1, out);
		if (stmt->else_body != NULL) {
			zc_buf_putc(out, ' ');
			dump_stmt(stmt->else_body, depth + 1, out);
		}

		zc_buf_putc(out, ')');
		break;
	case FE_S_SWITCH:
		zc_buf_puts(out, "(switch ");
		fe_expr_dump(stmt->expr, out);
		zc_buf_putc(out, ' ');
		dump_stmt(stmt->body, depth + 1, out);
		zc_buf_putc(out, ')');
		break;
	case FE_S_WHILE:
		zc_buf_puts(out, "(while ");
		fe_expr_dump(stmt->expr, out);
		zc_buf_putc(out, ' ');
		dump_stmt(stmt->body, depth + 1, out);
		zc_buf_putc(out, ')');
		break;
	case FE_S_DO:
		zc_buf_puts(out, "(do ");
		dump_stmt(stmt->body, depth + 1, out);
		zc_buf_putc(out, ' ');
		fe_expr_dump(stmt->expr, out);
		zc_buf_putc(out, ')');
		break;
	case FE_S_FOR:
		zc_buf_puts(out, "(for ");
		dump_optional(stmt->expr, out);
		zc_buf_putc(out, ' ');
		dump_optional(stmt->cond, out);
		zc_buf_putc(out, ' ');
		dump_optional(stmt->step, out);
		zc_buf_putc(out, ' ');
		dump_stmt(stmt->body, depth + 1, out);
		zc_buf_putc(out, ')');
		break;
	case FE_S_GOTO:
		zc_buf_puts(out, "(goto ");
		if (stmt->label != NULL)
			zc_buf_puts(out, stmt->label->name);

		zc_buf_putc(out, ')');
		break;
	case FE_S_CONTINUE:
		zc_buf_puts(out, "(continue)");
		break;
	case FE_S_BREAK:
		zc_buf_puts(out, "(break)");
		break;
	case FE_S_RETURN:
		zc_buf_puts(out, "(return");
		if (stmt->expr != NULL) {
			zc_buf_putc(out, ' ');
			fe_expr_dump(stmt->expr, out);
		}

		zc_buf_putc(out, ')');
		break;
	case FE_S_LABEL:
		zc_buf_puts(out, "(label ");
		zc_buf_puts(out, stmt->label->name);
		zc_buf_putc(out, ' ');
		dump_stmt(stmt->body, depth + 1, out);
		zc_buf_putc(out, ')');
		break;
	case FE_S_CASE:
		if (stmt->range_last != NULL)
			zc_buf_puts(out, "(case-range ");
		else
			zc_buf_puts(out, "(case ");

		fe_expr_dump(stmt->expr, out);
		if (stmt->range_last != NULL) {
			zc_buf_putc(out, ' ');
			fe_expr_dump(stmt->range_last, out);
		}

		zc_buf_putc(out, ' ');
		dump_stmt(stmt->body, depth + 1, out);
		zc_buf_putc(out, ')');
		break;
	case FE_S_DEFAULT:
		zc_buf_puts(out, "(default ");
		dump_stmt(stmt->body, depth + 1, out);
		zc_buf_putc(out, ')');
		break;
	case FE_S_ASM:
		fe_asm_dump(stmt->inline_asm, out);
		break;
	case FE_S_OMP:
		fe_omp_dump(stmt->omp, out);
		break;
	default:
		zc_buf_puts(out, "(unknown)");
		break;
	}
}

/*
 * Parses one block item, a declaration, a statement or a label: 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C99] 6.8.2 (a compound statement is a list of block
 * items, each a declaration or a statement); [C90] 6.6.2 (the declarations
 * come before the statements); [C23] 6.8.3p1 (a label is a block item).
 *
 * The objects a declaration makes are appended to locals and become one
 * declaration item.  *place is where the item stands and is updated for the
 * next one.  Before C23 a declaration right after a label is an extension,
 * which opens the declarations of a C90 block again.  The caller goes on
 * after an error.
 */
static int
parse_block_item(
	struct fe_ctx *ctx,
	struct zc_vec *items,
	struct zc_vec *locals,
	enum block_place *place)
{
	struct fe_stmt *item;
	struct fe_stmt *decl_stmt;
	struct fe_local_decl *local;
	struct fe_attr_seq leading;
	const struct fe_attr_seq *leading_ptr;
	const struct fe_attrs *gnu_ptr;
	struct fe_attrs gnu;
	enum attribute_lists lists;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	unsigned before;
	unsigned added;
	unsigned index;
	int from_system;
	int starts_declaration;
	int is_declaration;
	int is_statement;
	int leaves_rest;
	int is_label;
	int is_semicolon;
	int is_pending;
	int at_attr;
	int status;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	from_system = token->from_system_header;
	errors_before = ctx->diag->error_count;

	/* An OpenMP directive written before the item is an item of its own; a construct is a statement, a declarative directive or an error makes no item. */
	is_pending = fe_omp_pending(ctx);
	if (is_pending != 0) {
		item = fe_omp_parse_pragma(ctx, FE_OMP_AT_BLOCK_ITEM);
		if (item != NULL) {
			*(struct fe_stmt **)zc_vec_push(items) = item;
			*place = BLOCK_PLACE_STATEMENTS;
		}

		/* Reports whether the directive had an error, which the block recovers from. */
		if (ctx->diag->error_count != errors_before)
			return -1;

		/* Succeeded: the directive is read. */
		return 0;
	}

	/* __extension__ changes nothing in the attributes that may stand first. */
	fe_skip_extension_before_attributes(ctx);

	/*
	 * A block item may start with an attribute specifier sequence, which belongs to
	 * a label, a declaration, an attribute declaration (when only a semicolon
	 * follows) or the statement that comes next; what follows tells which.
	 */
	leading_ptr = NULL;
	at_attr = fe_attr_at_start(ctx);
	if (at_attr != 0) {
		status = fe_attr_parse_sequence(ctx, &leading);
		if (status != 0) {
			skip_statement(ctx);
			return -1;
		}

		leading_ptr = &leading;
	}

	/* A fallthrough declaration needs a case or default label next; another statement attribute is a statement in between, and not the null statement its semicolon looks like. */
	is_statement = 0;
	is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (leading_ptr != NULL && is_semicolon != 0)
		is_statement = sequence_is_statement(leading_ptr);

	if (is_statement != 0)
		end_fallthrough_scope(ctx);

	resolve_fallthrough(ctx);

	/* A label is a block item of its own, so it is read here and may leave what follows to the next item. */
	is_label = label_follows(ctx);
	if (is_label != 0) {
		item = parse_labeled(ctx, &leaves_rest, leading_ptr);
		*(struct fe_stmt **)zc_vec_push(items) = item;
		*place = BLOCK_PLACE_STATEMENTS;
		if (leaves_rest != 0)
			*place = BLOCK_PLACE_LABEL;

		if (ctx->diag->error_count != errors_before)
			return -1;

		return 0;
	}

	/* A declaration is read by the declaration parser; a statement by the statement parser. */
	starts_declaration = fe_is_declaration_start(ctx);

	/* __attribute__ lists start a declaration unless they are a statement of their own. */
	gnu_ptr = NULL;
	if (leading_ptr == NULL) {
		lists = read_attribute_lists(ctx, &gnu, 0);
		if (lists == ATTRIBUTE_LISTS_STATEMENT) {
			/* A statement attribute makes a statement; any other list leaves no trace. */
			if (gnu.fallthrough != 0 || gnu.assume != 0) {
				item = null_statement(ctx, &loc);
				item->is_attribute = 1;
				*(struct fe_stmt **)zc_vec_push(items) = item;
			}

			/* They leave the declarations of a C90 block as open as they were, and no label stands before the next item. */
			if (*place == BLOCK_PLACE_LABEL)
				*place = BLOCK_PLACE_DECLARATIONS;

			if (ctx->diag->error_count != errors_before)
				return -1;

			return 0;
		}

		/* Lists with an error before what is no declaration are reported once, and the statement is read past with them. */
		is_declaration = fe_is_declaration_start(ctx);
		if (lists == ATTRIBUTE_LISTS_LEADING &&
		    is_declaration == 0 &&
		    ctx->diag->error_count != errors_before) {
			skip_statement(ctx);
			return -1;
		}

		if (lists == ATTRIBUTE_LISTS_LEADING)
			gnu_ptr = &gnu;
	}

	is_semicolon = 0;
	if (leading_ptr != NULL)
		is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);

	if (starts_declaration != 0 || is_semicolon != 0) {
		if (starts_declaration != 0) {
			/* C90 has every declaration before the first statement. */
			if (ctx->options->standard == FE_STD_C89 && *place == BLOCK_PLACE_STATEMENTS)
				zc_error(ctx->diag, &loc, "a declaration after a statement is not allowed in C90");

			/* Right after a label it is what C23 added, and more declarations may follow it. */
			if (*place == BLOCK_PLACE_LABEL) {
				fe_extension(ctx, &loc, from_system, FE_EXT_LABEL_DECLARATION, "a declaration after a label");
				*place = BLOCK_PLACE_DECLARATIONS;
			}
		}

		before = (unsigned)locals->count;
		fe_parse_block_declaration_after_attrs(ctx, locals, leading_ptr, gnu_ptr);
		added = (unsigned)locals->count - before;

		/* The objects the declaration made become one declaration item. */
		if (added != 0) {
			decl_stmt = fe_stmt_new(ctx, FE_S_DECL, &loc);
			decl_stmt->decls = zc_arena_alloc(&ctx->arena, (size_t)added * sizeof(struct fe_local_decl), 8);
			for (index = 0; index < added; index++) {
				local = zc_vec_at(locals, before + index);
				decl_stmt->decls[index] = *local;
			}

			decl_stmt->decl_count = added;
			*(struct fe_stmt **)zc_vec_push(items) = decl_stmt;
		}

		/* An attribute declaration of a statement attribute is a statement. */
		if (is_statement != 0) {
			item = null_statement(ctx, &loc);
			item->is_attribute = 1;
			*(struct fe_stmt **)zc_vec_push(items) = item;
		}
	} else {
		/* The attributes of a statement are checked before it is read. */
		if (leading_ptr != NULL) {
			status = fe_attr_apply(ctx, leading_ptr, FE_AP_STATEMENT, NULL);
			if (status != 0) {
				skip_statement(ctx);
				return -1;
			}
		}

		item = fe_parse_statement(ctx);
		*(struct fe_stmt **)zc_vec_push(items) = item;
		*place = BLOCK_PLACE_STATEMENTS;
	}

	/* Reports whether the item had an error, which the block recovers from. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the item is read. */
	return 0;
}

/*
 * Tells whether the symbol may be declared by the first clause of a for
 * statement: an object.
 *
 * Procedure referenced: [C99] 6.8.5p3 (the declaration part of a for
 * statement shall only declare identifiers for objects having storage class
 * auto or register).  An object with static or extern storage is not among
 * the automatic objects the declaration parser keeps, so the count of those
 * objects tells it.
 */
static int
for_symbol_is_allowed(
	const struct fe_symbol *symbol)
{
	/* Only an object is allowed: not a function, a typedef name or an enumeration constant. */
	if (symbol->kind != FE_SYM_OBJECT)
		return 0;

	/* Succeeded: an object. */
	return 1;
}

/*
 * Checks what the declaration of a for statement declared in its scope and
 * reports one error when it is not allowed.
 *
 * Procedure referenced: [C99] 6.8.5p3.  A tag declared there is an identifier
 * that is not an object, and a declaration with no automatic object (a
 * static or extern object, a typedef, a function) declares none for the
 * loop.  count is the number of automatic objects declared.
 */
static void
check_for_declaration(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	unsigned count)
{
	const struct zc_hash_entry *entry;
	const struct fe_symbol *symbol;
	size_t index;
	size_t total;
	int is_allowed;
	int allowed;

	/* A declaration that declares nothing was reported by the declaration parser and is no more than an empty clause. */
	total = zc_hash_count(&ctx->scope->ordinary) + zc_hash_count(&ctx->scope->tags);
	if (total == 0 && count == 0)
		return;

	allowed = 1;

	/* Every ordinary identifier of the scope has to be an automatic object. */
	total = zc_hash_count(&ctx->scope->ordinary);
	for (index = 0; index < total; index++) {
		entry = zc_hash_entry_at(&ctx->scope->ordinary, index);
		symbol = entry->value;
		is_allowed = for_symbol_is_allowed(symbol);
		if (is_allowed == 0)
			allowed = 0;
	}

	/* A tag is not an object. */
	total = zc_hash_count(&ctx->scope->tags);
	if (total != 0)
		allowed = 0;

	/* A declaration with no object declares nothing the loop can use. */
	if (count == 0)
		allowed = 0;

	if (allowed == 0)
		zc_error(ctx->diag, loc, "the declaration in a for statement may only declare objects with automatic storage");
}

/*
 * Parses the declaration clause of a for statement (C99 6.8.5) and the rest of the statement.
 *
 * The statement is a block of its own: the scope opened here holds the
 * declared objects and ends after the body, so the objects are not visible
 * after the loop (6.8.5p5).
 *
 * Procedure referenced: [C99] 6.8.5p3 and p5.
 */
static struct fe_stmt *
parse_for_declaration(
	struct fe_ctx *ctx,
	struct fe_stmt *stmt,
	const struct fe_attr_seq *leading)
{
	struct fe_stmt *decl_stmt;
	struct fe_expr *expr;
	struct fe_local_decl *local;
	struct fe_scope_record *record;
	struct fe_symbol **symbols;
	const struct fe_token *token;
	const struct fe_vla_scope *outer_vla_scope;
	struct zc_vec locals;
	struct zc_loc loc;
	unsigned long errors_before;
	unsigned count;
	unsigned index;
	int is_semicolon;
	int is_close;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	errors_before = ctx->diag->error_count;

	/* The declaration lives in a scope of its own, which ends the scopes of the variable length arrays it declares. */
	outer_vla_scope = ctx->function->vla_scope;
	fe_scope_push(ctx, FE_SCOPE_BLOCK);
	zc_vec_init(&locals, sizeof(struct fe_local_decl));

	/* The declaration takes its own semicolon. */
	fe_parse_block_declaration_after_attrs(ctx, &locals, leading, NULL);
	count = (unsigned)locals.count;

	/* A mistake the declaration already reported is not reported again. */
	if (ctx->diag->error_count == errors_before)
		check_for_declaration(ctx, &loc, count);

	/* The objects become one declaration item, run once before the loop. */
	record = zc_arena_alloc(&ctx->arena, sizeof(*record), 8);
	if (count != 0) {
		decl_stmt = fe_stmt_new(ctx, FE_S_DECL, &loc);
		decl_stmt->decls = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_local_decl), 8);
		symbols = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_symbol *), 8);
		for (index = 0; index < count; index++) {
			local = zc_vec_at(&locals, index);
			decl_stmt->decls[index] = *local;
			symbols[index] = local->symbol;
		}

		decl_stmt->decl_count = count;
		stmt->init_decl = decl_stmt;
		record->symbols = symbols;
		record->count = count;
	}

	stmt->scope = record;
	zc_vec_free(&locals);

	/* The condition is tested before each pass; a missing one means forever. */
	is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (is_semicolon == 0) {
		expr = fe_parse_expression(ctx);
		stmt->cond = condition_expression(ctx, expr);
	}

	expect_closing(ctx, FE_P_SEMICOLON, "the condition of for", errors_before);

	/* The step is evaluated after each pass. */
	is_close = token_is_punct(ctx, 0, FE_P_RPAREN);
	if (is_close == 0) {
		expr = fe_parse_expression(ctx);
		stmt->step = full_expression(ctx, expr);
	}

	expect_closing(ctx, FE_P_RPAREN, "the header of for", errors_before);

	/* The body is inside the scope of the declaration. */
	stmt->body = parse_loop_body(ctx);
	fe_scope_pop(ctx);

	/* A scope still open here was begun by the declaration of the statement. */
	if (ctx->function->vla_scope != outer_vla_scope)
		stmt->has_vla = 1;

	ctx->function->vla_scope = outer_vla_scope;

	/* Succeeded: the for statement. */
	return stmt;
}

/* Tells whether the token at distance is the punctuator. */
static int
token_is_punct(
	struct fe_ctx *ctx,
	unsigned distance,
	enum fe_punct punct)
{
	const struct fe_token *token;

	/* Looks at the token. */
	token = fe_peek(&ctx->lexer, distance);
	if (token->kind != FE_T_PUNCT)
		return 0;

	/* Only the wanted punctuator matches. */
	if (token->punct != punct)
		return 0;

	/* The punctuator is there. */
	return 1;
}

/*
 * Takes the closing punctuator of a construct.
 *
 * When the construct already reported an error since errors_before, the
 * punctuator is taken if it is there and its absence is not reported, so one
 * mistake is not diagnosed twice.
 */
static void
expect_closing(
	struct fe_ctx *ctx,
	enum fe_punct punct,
	const char *context,
	unsigned long errors_before)
{
	/* After an error the missing token is probably a consequence of it. */
	if (ctx->diag->error_count != errors_before) {
		fe_accept_punct(&ctx->lexer, punct);
		return;
	}

	/* Otherwise the punctuator has to be there. */
	fe_expect_punct(&ctx->lexer, punct, context);
}

/*
 * Makes the null statement that stands for a statement that was not read.
 */
static struct fe_stmt *
null_statement(
	struct fe_ctx *ctx,
	const struct zc_loc *loc)
{
	struct fe_stmt *stmt;

	/* A null statement at the place of the mistake. */
	stmt = fe_stmt_new(ctx, FE_S_NULL, loc);

	/* Succeeded: the stand-in statement. */
	return stmt;
}

/*
 * Reads ( expression ) after the keyword of a selection or iteration statement.
 *
 * The expression is parsed but not typed; the caller types it as a condition
 * or as a controlling expression.
 */
static struct fe_expr *
parse_parenthesized(
	struct fe_ctx *ctx,
	const char *context)
{
	struct fe_expr *expr;
	unsigned long errors_before;

	errors_before = ctx->diag->error_count;

	/* The expression is in parentheses; a missing opening one is reported once, for both. */
	fe_expect_punct(&ctx->lexer, FE_P_LPAREN, context);
	expr = fe_parse_expression(ctx);
	expect_closing(ctx, FE_P_RPAREN, context, errors_before);

	/* Succeeded: the expression between the parentheses. */
	return expr;
}

/*
 * Types a controlling expression as a full expression and a scalar condition,
 * except in the syntax-only mode.
 */
static struct fe_expr *
condition_expression(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *typed;

	/* The syntax-only mode has no typing. */
	if (ctx->options->syntax_only != 0)
		return expr;

	/* Types the tree, then requires a scalar value. */
	typed = full_expression(ctx, expr);
	typed = fe_sema_condition(ctx, typed);

	/* Succeeded: the typed condition. */
	return typed;
}

/*
 * Reads the body of a loop, which is the statement a break and a continue
 * belong to.
 */
static struct fe_stmt *
parse_loop_body(
	struct fe_ctx *ctx)
{
	struct fe_stmt *body;

	/* A break or continue in the body leaves or repeats this loop. */
	ctx->function->loop_depth++;
	ctx->function->breakable_depth++;
	body = fe_parse_statement(ctx);
	ctx->function->breakable_depth--;
	ctx->function->loop_depth--;

	/* A fallthrough declaration at the end of the body has no label after it in the same execution of the body. */
	end_fallthrough_scope(ctx);

	/* Succeeded: the body. */
	return body;
}

/*
 * Checks that a pending fallthrough declaration is followed by a case or
 * default label, and ends the pending state.
 *
 * Procedure referenced: [C23] 6.7.13.6p1 (the next block item in the
 * execution order shall be, or shall be followed by, a case or default
 * label of the innermost switch).
 */
static void
resolve_fallthrough(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	int is_label;
	int is_colon;

	/* Nothing is pending. */
	if (ctx->function->fallthrough_pending == 0)
		return;

	/*
	 * What does nothing by itself does not separate the declaration from the
	 * label: a null statement (the second semicolon of a macro that brings its
	 * own) and the brace of a block, and a named label for the GNU spelling.
	 * The statement that comes next in the block or after the label is asked
	 * instead.
	 */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind == FE_T_PUNCT &&
	    (token->punct == FE_P_SEMICOLON || token->punct == FE_P_LBRACE))
		return;

	if (ctx->function->fallthrough_pending == FE_FALLTHROUGH_GNU) {
		is_colon = token_is_punct(ctx, 1, FE_P_COLON);
		if (token->kind == FE_T_IDENT && is_colon != 0)
			return;
	}

	/* A case or default label is what the declaration is for. */
	is_label = 0;
	if (token->kind == FE_T_KEYWORD && (token->keyword == FE_KW_CASE || token->keyword == FE_KW_DEFAULT))
		is_label = 1;

	if (is_label == 0)
		report_fallthrough(ctx);

	ctx->function->fallthrough_pending = 0;
}

/*
 * Ends the pending state at the end of a switch body or a loop body, or
 * before a statement attribute, where a fallthrough declaration has no label
 * after it.
 */
static void
end_fallthrough_scope(
	struct fe_ctx *ctx)
{
	/* A declaration still pending is not followed by a label. */
	if (ctx->function->fallthrough_pending != 0) {
		report_fallthrough(ctx);
		ctx->function->fallthrough_pending = 0;
	}
}

/*
 * Reports the pending fallthrough declaration that no label follows.
 *
 * The standard spelling breaks a constraint; the GNU one, which no standard
 * constrains, has no effect on the code and only warns.
 */
static void
report_fallthrough(
	struct fe_ctx *ctx)
{
	/* The GNU spelling is a warning. */
	if (ctx->function->fallthrough_pending == FE_FALLTHROUGH_GNU) {
		zc_warning(ctx->diag, &ctx->function->fallthrough_loc, "a fallthrough attribute is not followed by a case or default label");
		return;
	}

	zc_error(ctx->diag, &ctx->function->fallthrough_loc, "a fallthrough declaration has to be followed by a case or default label");
}

/*
 * Tells whether an attribute declaration of the sequence is a statement by
 * itself, which fallthrough and an assumption are: 1 or 0.
 */
static int
sequence_is_statement(
	const struct fe_attr_seq *seq)
{
	const struct fe_attr *attr;
	unsigned index;

	/* One such attribute is enough. */
	for (index = 0; index < seq->count; index++) {
		attr = &seq->attrs[index];
		if (attr->kind == FE_ATTR_FALLTHROUGH)
			return 1;

		if (attr->kind == FE_ATTR_GNU && attr->gnu->assume != 0)
			return 1;
	}

	/* No other attribute does anything here. */
	return 0;
}

/*
 * Reads the __attribute__ lists at the current token into attrs and tells
 * what they are.
 *
 * With a semicolon after them they are a statement of their own, and the
 * semicolon is taken.  Such a statement may say fallthrough inside a switch,
 * which is noted for the check of the block item that follows, or make an
 * assumption, whose expression is dropped as it is read; any other
 * attribute has nothing to apply to, unless after_label says that the lists
 * follow a named label and appertain to it.  Lists that are not well formed
 * are reported and read as a statement up to its end.
 */
static enum attribute_lists
read_attribute_lists(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs,
	int after_label)
{
	const struct fe_token *token;
	struct zc_loc loc;
	int is_semicolon;
	int status;

	/* Only the keyword starts a list. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_KEYWORD || token->keyword != FE_KW_ATTRIBUTE)
		return ATTRIBUTE_LISTS_NONE;

	/* Reads every list in a row. */
	loc = token->loc;
	memset(attrs, 0, sizeof(*attrs));
	status = fe_builtin_parse_attributes(ctx, attrs);
	if (status != 0) {
		skip_statement(ctx);
		return ATTRIBUTE_LISTS_STATEMENT;
	}

	/* Anything but a semicolon is what the lists stand before. */
	is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (is_semicolon == 0)
		return ATTRIBUTE_LISTS_LEADING;

	fe_advance(&ctx->lexer);

	/* Notes a fallthrough, which the next block item has to answer. */
	if (attrs->fallthrough != 0) {
		if (ctx->function == NULL || ctx->function->switch_stack.count == 0) {
			zc_error(ctx->diag, &loc, "fallthrough attribute outside a switch");
		} else {
			ctx->function->fallthrough_pending = FE_FALLTHROUGH_GNU;
			ctx->function->fallthrough_loc = loc;
		}
	} else if (after_label == 0 && attrs->assume == 0) {
		zc_warning(ctx->diag, &loc, "attributes with no declaration or label to apply to are ignored");
	}

	/* Succeeded: the lists were a statement. */
	return ATTRIBUTE_LISTS_STATEMENT;
}

/*
 * Skips the rest of the header of a for statement, through its closing
 * parenthesis, after an error in its first part.
 */
static void
skip_for_header(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned depth;

	depth = 0;

	/* Drops tokens through the parenthesis that closes the header. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;

		/* A brace is where the header cannot continue: the body or the block is next. */
		if (token->kind == FE_T_PUNCT &&
		    (token->punct == FE_P_LBRACE || token->punct == FE_P_RBRACE))
			return;

		/* Only punctuators change the nesting of the header. */
		if (token->kind == FE_T_PUNCT) {
			/* A parenthesis opens a nested group. */
			if (token->punct == FE_P_LPAREN)
				depth++;

			/* The parenthesis at the outermost level closes the header. */
			if (token->punct == FE_P_RPAREN) {
				fe_skip_token(&ctx->lexer);
				if (depth == 0)
					return;

				depth--;
				continue;
			}
		}

		fe_skip_token(&ctx->lexer);
	}
}

/*
 * Parses a return statement (C90 6.6.6.4) after the keyword.
 *
 * A value is an error in a function that returns void; a missing value in
 * another function is an error in C99 and C17 (C99 6.8.6.4p1) and a warning
 * under -Wall in C90.  A returned value is converted to
 * the return type by the rules of assignment.
 */
static struct fe_stmt *
parse_return(
	struct fe_ctx *ctx,
	const struct zc_loc *loc)
{
	struct fe_stmt *stmt;
	struct fe_expr *expr;
	const struct fe_type *result_type;
	unsigned long errors_before;
	int is_semicolon;
	int is_void;

	stmt = fe_stmt_new(ctx, FE_S_RETURN, loc);
	errors_before = ctx->diag->error_count;
	result_type = ctx->function->type->base;
	is_void = 0;
	if (result_type->kind == FE_TY_VOID)
		is_void = 1;

	/* A value follows unless the statement ends at once. */
	is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (is_semicolon == 0) {
		expr = fe_parse_expression(ctx);

		/* A function that returns void cannot return a value. */
		if (is_void != 0)
			zc_error(ctx->diag, loc, "a return statement with a value in a function that returns void");

		stmt->expr = full_expression(ctx, expr);

		/* The value is converted to the type the function returns. */
		if (is_void == 0 && ctx->options->syntax_only == 0)
			stmt->expr = fe_sema_assign_convert(ctx, stmt->expr, result_type, "return");
	} else if (is_void == 0 && ctx->options->standard != FE_STD_C89) {
		/* The later standards make a return without an expression in such a function a constraint violation (C99 6.8.6.4p1). */
		zc_error(ctx->diag, loc, "a return statement without a value in a function that returns a value");
	} else if (is_void == 0 && ctx->options->warn_all != 0) {
		/* A function that returns a value should not return without one. */
		zc_warning(ctx->diag, loc, "a return statement without a value in a function that returns a value");
	}

	expect_closing(ctx, FE_P_SEMICOLON, "the return statement", errors_before);

	/* Succeeded: the return statement. */
	return stmt;
}

/*
 * Gets the value of a case label: 1 with the value in *value, or 0 when the
 * label has no usable value.
 *
 * In the syntax-only mode only an integer literal has a value, and it is used
 * as written; any other expression is left unevaluated and the label joins no
 * list.  Otherwise the expression is an integral constant expression, which is
 * converted to the promoted type of the controlling expression (C90 6.6.4.2).
 */
static int
case_value(
	struct fe_ctx *ctx,
	struct fe_switch_info *info,
	struct fe_expr *expr,
	uint64_t *value)
{
	struct fe_const constant;
	uint64_t size;
	uint64_t unsigned_max;
	int64_t signed_min;
	int64_t signed_max;
	int64_t signed_val;
	unsigned width;
	int status;
	int src_signed;
	int is_signed;
	int is_negative;
	int overflowed;

	/* The syntax-only mode knows the integer literals only. */
	if (ctx->options->syntax_only != 0) {
		if (expr->kind != FE_E_INT)
			return 0;

		/* A character constant takes the type of its prefix, so its value is left to the typing pass. */
		if (expr->is_char_constant != 0)
			return 0;

		*value = expr->int_value;
		return 1;
	}

	/* The label has to be an integral constant expression. */
	status = fe_const_integer(ctx, expr, "case label", &constant);
	if (status == 0)
		return 0;

	/* A 128-bit value that no 64-bit type holds is changed by the conversion below, which its author may not expect. */
	src_signed = fe_type_is_signed(ctx, constant.type);
	is_negative = 0;
	if (src_signed != 0 &&
	    constant.bits_high == ~(uint64_t)0 &&
	    (int64_t)constant.bits < 0)
		is_negative = 1;

	overflowed = 0;
	if (constant.bits_high != 0 && is_negative == 0)
		overflowed = 1;

	/* The value is converted to the type the controlling expression was promoted to, which has at most 64 bits. */
	size = fe_type_size(ctx, info->control_type, &expr->loc);
	width = (unsigned)(size * 8);
	is_signed = fe_type_is_signed(ctx, info->control_type);

	/* Checks whether a 64-bit constant overflows a narrower controlling type. */
	if (overflowed == 0 && width < 64) {
		unsigned_max = ((uint64_t)1 << width) - 1;
		signed_max = (int64_t)(((uint64_t)1 << (width - 1)) - 1);
		signed_min = -signed_max - 1;
		if (src_signed != 0) {
			signed_val = (int64_t)constant.bits;
			if (is_signed != 0) {
				if (signed_val < signed_min || signed_val > signed_max)
					overflowed = 1;
			} else {
				if (signed_val < signed_min || (signed_val > 0 && (uint64_t)signed_val > unsigned_max))
					overflowed = 1;
			}
		} else {
			if (constant.bits > unsigned_max)
				overflowed = 1;
		}
	}

	if (overflowed != 0)
		zc_warning(ctx->diag, &expr->loc, "case label value does not fit the type of the controlling expression and is converted");

	*value = zc_int_wrap(constant.bits, width, is_signed);

	/* Succeeded: the converted value. */
	return 1;
}

/*
 * Appends a case or default to the case list of a switch.
 *
 * The statement points into the list until the list is moved into the arena.
 */
static void
add_case(
	struct fe_switch_info *info,
	struct fe_stmt *stmt,
	uint64_t value,
	uint64_t last,
	int is_default,
	int is_empty)
{
	struct fe_case *entry;

	/* The entry remembers its statement, which the code generator turns into a block. */
	entry = zc_vec_push(&info->cases);
	entry->value = value;
	entry->last = last;
	entry->is_default = is_default;
	entry->is_empty = is_empty;
	entry->stmt = stmt;
	stmt->case_entry = entry;
}

/*
 * The bias that makes unsigned comparisons of case values order them as the
 * controlling type does: the top bit for a signed type, whose values are
 * sign-extended to 64 bits, and nothing for an unsigned one.
 */
static uint64_t
case_bias(
	struct fe_ctx *ctx,
	const struct fe_switch_info *info)
{
	int is_signed;

	/* The syntax-only mode does not type the controlling expression, and it knows only literals, which are not negative. */
	if (ctx->options->syntax_only != 0)
		return 0;

	/* An unsigned type already orders as unsigned values do. */
	is_signed = fe_type_is_signed(ctx, info->control_type);
	if (is_signed == 0)
		return 0;

	/* Succeeded: the sign bit, which swaps the negative values below the others. */
	return (uint64_t)1 << 63;
}

/*
 * Adds the values of a case label to the case list of its switch: one value,
 * or the values of a range case LOW ... HIGH (GNU).
 */
static void
record_case(
	struct fe_ctx *ctx,
	struct fe_switch_info *info,
	struct fe_stmt *stmt)
{
	uint64_t value;
	uint64_t last;
	uint64_t bias;
	int known;
	int known_last;
	int is_empty;

	/* The lower end is the value of a case of one value. */
	value = 0;
	known = case_value(ctx, info, stmt->expr, &value);
	last = value;
	known_last = known;
	if (stmt->range_last != NULL)
		known_last = case_value(ctx, info, stmt->range_last, &last);

	/* A label without usable values joins no list. */
	if (known == 0 || known_last == 0)
		return;

	/* A range whose upper end is below its lower end holds no value. */
	bias = case_bias(ctx, info);
	is_empty = 0;
	if ((last ^ bias) < (value ^ bias)) {
		zc_warning(ctx->diag, &stmt->loc, "empty case range");
		is_empty = 1;
	}

	add_case(info, stmt, value, last, 0, is_empty);
}

/*
 * Moves the case list of a switch into the arena and points each case
 * statement at its new entry.
 *
 * After this the list is read-only and owned by the arena: it is not pushed to
 * or freed, which the parse of the function body no longer needs.
 */
static void
freeze_cases(
	struct fe_ctx *ctx,
	struct fe_switch_info *info)
{
	struct fe_case *entries;
	struct fe_case *entry;
	size_t count;
	size_t index;

	count = info->cases.count;

	/* A switch without cases has nothing to move. */
	if (count == 0)
		return;

	/* Copies the entries, and makes each case statement point at its copy. */
	entries = zc_arena_alloc(&ctx->arena, count * sizeof(*entries), 8);
	for (index = 0; index < count; index++) {
		entry = zc_vec_at(&info->cases, index);
		entries[index] = *entry;
		entries[index].stmt->case_entry = &entries[index];
	}

	/* The vector's own memory is released and the list is the arena's copy. */
	zc_vec_free(&info->cases);
	info->cases.items = entries;
	info->cases.count = count;
}

/*
 * Orders two case values for qsort: by value, then by position in the list.
 */
static int
compare_case_keys(
	const void *left,
	const void *right)
{
	const struct case_key *left_key;
	const struct case_key *right_key;

	left_key = left;
	right_key = right;

	/* The smaller value comes first. */
	if (left_key->value < right_key->value)
		return -1;

	/* The larger value comes last. */
	if (left_key->value > right_key->value)
		return 1;

	/* Equal values keep their order in the source. */
	if (left_key->index < right_key->index)
		return -1;

	/* The later case comes last. */
	if (left_key->index > right_key->index)
		return 1;

	/* Same value at the same place. */
	return 0;
}

/*
 * Reports each label that a goto named but no statement defined.
 *
 * The labels are visited in the order they were first mentioned.
 */
static void
check_labels_defined(
	struct fe_ctx *ctx,
	struct fe_function *function)
{
	struct zc_hash_entry *entry;
	struct fe_symbol *label;
	size_t index;

	/* Looks at every label of the function. */
	for (index = 0; index < function->labels.entries.count; index++) {
		entry = zc_vec_at(&function->labels.entries, index);
		label = entry->value;
		if (label->used != 0 && label->label_defined == 0)
			zc_error(ctx->diag, &label->loc, "label '%s' is used but not defined", label->name);
	}

	/* No goto may enter the scope of a variable length array or a statement expression. */
	for (index = 0; index < function->gotos.count; index++)
		check_goto_scopes(ctx, *(const struct fe_stmt **)zc_vec_at(&function->gotos, index));
}

/*
 * Reports a goto whose label is in the scope of a variable length array that the goto is not in,
 * or inside a statement expression that the goto is not in.
 *
 * Procedure referenced: [C99] 6.8.6.1p1 (a goto shall not jump from outside
 * the scope of an identifier having a variably modified type to inside that
 * scope).  The scope of the label is allowed when it is the scope of the
 * goto or one that contains it, so the walk goes up from the goto.  The
 * statement expressions are checked the same way (GCC 14 manual, 6.1
 * Statements and Declarations in Expressions: jumping into a statement
 * expression is not permitted).
 */
static void
check_goto_scopes(
	struct fe_ctx *ctx,
	const struct fe_stmt *stmt)
{
	const struct fe_vla_scope *label_scope;
	const struct fe_vla_scope *scope;
	const struct fe_stmt_expr_scope *label_expr;
	const struct fe_stmt_expr_scope *expr_scope;

	/* A goto to a label that was not defined has been reported. */
	if (stmt->label == NULL || stmt->label->label_defined == 0)
		return;

	label_scope = stmt->label->vla_scope;
	scope = stmt->vla_scope;

	/* Walks up from the goto's scope until the label's scope, or the outermost, is reached. */
	while (scope != NULL && scope != label_scope)
		scope = scope->parent;

	/* Not reaching it means the label is inside a scope the goto is not in. */
	if (scope != label_scope)
		zc_error(ctx->diag, &stmt->loc, "jump into the scope of a variable length array");

	/* The statement expressions are walked the same way. */
	label_expr = stmt->label->stmt_expr_scope;
	expr_scope = stmt->stmt_expr_scope;
	while (expr_scope != NULL && expr_scope != label_expr)
		expr_scope = expr_scope->parent;

	if (expr_scope != label_expr)
		zc_error(ctx->diag, &stmt->loc, "jump into a statement expression");
}

/*
 * Writes the objects of a declaration item as <decl name : type> each.
 */
static void
dump_declarations(
	const struct fe_stmt *stmt,
	struct zc_buf *out)
{
	const struct fe_local_decl *local;
	unsigned index;

	/* Each object has its own form; an initializer is only marked. */
	for (index = 0; index < stmt->decl_count; index++) {
		local = &stmt->decls[index];
		if (index != 0)
			zc_buf_putc(out, ' ');

		zc_buf_printf(out, "<decl %s : ", local->symbol->name);
		fe_type_print(local->symbol->type, out);
		if (local->init != NULL)
			zc_buf_puts(out, " = init");

		zc_buf_putc(out, '>');
	}
}

/*
 * Writes an expression that may be omitted: the expression, or - for none.
 */
static void
dump_optional(
	const struct fe_expr *expr,
	struct zc_buf *out)
{
	/* An omitted part is a dash. */
	if (expr == NULL) {
		zc_buf_putc(out, '-');
		return;
	}

	fe_expr_dump(expr, out);
}
