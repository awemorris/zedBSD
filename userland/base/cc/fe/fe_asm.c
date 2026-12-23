/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The asm statement of a function body: its syntax, its constraints, its
 * template and its clobbers.
 *
 * The statement is read as a whole by fe_parse_asm_statement.  A mistake in
 * its spelling (a missing parenthesis, a string that is not an ordinary
 * one) skips the rest of the statement.  A mistake in its meaning (an
 * unknown constraint letter, a type that does not fit, a register used
 * twice) is reported with every other mistake of the same statement, and
 * the statement then reads as a null statement.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "fe/fe.h"

/*
 * The most outputs, and the most operands of every kind, an asm statement
 * has (the inputs that '+' implies count as operands).
 */
#define ASM_MAX_OUTPUTS		10U
#define ASM_MAX_OPERANDS	30U

/*
 * One operand while the statement is checked: the operand the later stages
 * keep, with the constraint it was written with.
 */
struct asm_item {
	struct fe_asm_operand operand;
	const char *constraint;		/* NUL-terminated (arena) */
	size_t constraint_length;
	int is_output;
};

/*
 * One clobber while the statement is checked.
 */
struct asm_clobber {
	const char *text;		/* NUL-terminated (arena) */
	size_t length;
	struct zc_loc loc;
};

/*
 * One input the statement reads, written or implied by a '+' output, with
 * the register its constraint fixes (NULL when none does).
 */
struct asm_input {
	const char *name;
	int tied;			/* the output whose register it shares, or -1 */
	struct zc_loc loc;
};

/*
 * The statement as the parser read it, before any check of its meaning.
 */
struct asm_parsed {
	struct zc_vec items;		/* struct asm_item: the outputs, then the inputs */
	struct zc_vec clobbers;		/* struct asm_clobber */
	const char *text;		/* the template (arena) */
	size_t text_length;
	struct zc_loc text_loc;
	unsigned flags;			/* FE_ASM_VOLATILE */
	int is_extended;		/* at least one colon */
};

static const char *operand_register(const struct ir_asm_target *target, const struct asm_item *items, unsigned output_count, unsigned index);
static int parse_asm_syntax(struct fe_ctx *ctx, struct asm_parsed *parsed);
static int parse_asm_operand(struct fe_ctx *ctx, struct zc_vec *items, int is_output);
static int parse_asm_clobber(struct fe_ctx *ctx, struct zc_vec *clobbers);
static int read_asm_string(struct fe_ctx *ctx, const char *message, const unsigned char **bytes, size_t *length, struct zc_loc *loc);
static int at_list_end(struct fe_ctx *ctx);
static void skip_asm(struct fe_ctx *ctx);
static struct fe_stmt *check_asm(struct fe_ctx *ctx, struct asm_parsed *parsed, const struct zc_loc *loc);
static void parse_constraint(struct fe_ctx *ctx, const struct ir_asm_target *target, struct asm_item *item);
static char choose_letter(const struct ir_asm_target *target, const char *letters, size_t count, int is_output);
static void check_names(struct fe_ctx *ctx, const struct asm_item *items, unsigned count);
static void check_counts(struct fe_ctx *ctx, const struct asm_item *items, unsigned count);
static void check_matching(struct fe_ctx *ctx, const struct asm_item *items, unsigned output_count, unsigned count);
static void check_operand_types(struct fe_ctx *ctx, const struct ir_asm_target *target, struct asm_item *items, unsigned output_count, unsigned count);
static void check_output_expr(struct fe_ctx *ctx, const struct ir_asm_target *target, struct asm_item *item, unsigned number);
static void check_memory_expr(struct fe_ctx *ctx, struct asm_item *item, unsigned number);
static void check_input_expr(struct fe_ctx *ctx, const struct ir_asm_target *target, struct asm_item *item, const struct asm_item *output, unsigned number);
static void check_immediate_expr(struct fe_ctx *ctx, struct asm_item *item, unsigned number);
static int refuse_int128_operand(struct fe_ctx *ctx, const struct fe_expr *expr, unsigned number);
static int integer_type_fits(struct fe_ctx *ctx, const struct fe_type *type, const struct zc_loc *loc);
static int is_float_type(const struct fe_type *type);
static int is_atomic_object(const struct fe_expr *expr);
static int is_writable_memory_output(const struct fe_expr *expr);
static void apply_register_variables(struct fe_ctx *ctx, const struct ir_asm_target *target, struct asm_item *items, unsigned count);
static void check_registers(struct fe_ctx *ctx, const struct ir_asm_target *target, const struct asm_item *items, unsigned output_count, unsigned count);
static void convert_clobbers(struct fe_ctx *ctx, const struct ir_asm_target *target, const struct asm_item *items, unsigned output_count, unsigned count, const struct asm_clobber *clobbers, unsigned clobber_count, struct fe_asm *inline_asm);
static const char *rewrite_template(struct fe_ctx *ctx, const struct ir_asm_target *target, const struct zc_loc *loc, const char *text, size_t length, const struct asm_item *items, unsigned output_count, unsigned count);
static int modifier_is_known(const struct ir_asm_target *target, char modifier);
static int operand_letter_in(const char *set, const struct asm_item *items, unsigned output_count, unsigned index);
static int is_output_letter(const struct ir_asm_target *target, char letter);
static int letter_is_in(const char *set, char letter);
static void dump_asm_string(const char *text, struct zc_buf *out);
static void dump_asm_operand(const struct fe_asm_operand *operand, const char *word, struct zc_buf *out);

/*
 * Parses an asm statement from its keyword.
 *
 * Procedure referenced: GCC 14 manual, gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/
 * Extended-Asm.html (the public user documentation, not code: the output,
 * input and clobber lists, the constraint modifiers '=', '+' and '&',
 * matching constraints, the template's %%, %N and %[name], the "memory"
 * and "cc" clobbers) and Simple-Constraints.html (several letters in one
 * constraint are alternatives, of which the compiler takes one; g).
 * Values referenced: GCC 14 manual, Machine-Constraints.html, x86 family
 * (the letters a, b, c, d, S, D, q, Q and x) and RISC-V (the letter f); the
 * letters of each target are in its table (ir_asm_target).
 */
struct fe_stmt *
fe_parse_asm_statement(
	struct fe_ctx *ctx)
{
	struct asm_parsed parsed;
	struct fe_stmt *stmt;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	int status;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	errors_before = ctx->diag->error_count;
	zc_vec_init(&parsed.items, sizeof(struct asm_item));
	zc_vec_init(&parsed.clobbers, sizeof(struct asm_clobber));
	parsed.text = NULL;
	parsed.text_length = 0;
	parsed.text_loc = loc;
	parsed.flags = 0;
	parsed.is_extended = 0;

	/* Reads the whole statement; a mistake in its spelling drops what is left of it. */
	status = parse_asm_syntax(ctx, &parsed);
	if (status != 0) {
		skip_asm(ctx);
		zc_vec_free(&parsed.items);
		zc_vec_free(&parsed.clobbers);
		stmt = fe_stmt_new(ctx, FE_S_NULL, &loc);
		return stmt;
	}

	/* An expression that failed to parse reported itself; the statement is read and has no meaning to check. */
	if (ctx->diag->error_count != errors_before) {
		zc_vec_free(&parsed.items);
		zc_vec_free(&parsed.clobbers);
		stmt = fe_stmt_new(ctx, FE_S_NULL, &loc);
		return stmt;
	}

	/* Checks what the statement means and makes its description. */
	stmt = check_asm(ctx, &parsed, &loc);
	zc_vec_free(&parsed.items);
	zc_vec_free(&parsed.clobbers);

	/* Succeeded: the statement, or a null statement after a mistake of meaning. */
	return stmt;
}

/*
 * Reads the qualifiers, the template, the lists and the closing semicolon:
 * 0 once the semicolon is read, or -1 after a diagnostic with the statement
 * unfinished.
 */
static int
parse_asm_syntax(
	struct fe_ctx *ctx,
	struct asm_parsed *parsed)
{
	const struct fe_token *token;
	const unsigned char *bytes;
	struct zc_loc loc;
	unsigned section;
	unsigned colons;
	int is_qualifier;
	int is_empty;
	int has_more;
	int status;

	/* The keyword is the token at the lexer. */
	fe_advance(&ctx->lexer);

	/* The qualifiers between the keyword and the parenthesis: volatile and inline are accepted, goto is not. */
	is_qualifier = 1;
	while (is_qualifier != 0) {
		is_qualifier = 0;
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_KEYWORD)
			break;

		if (token->keyword == FE_KW_VOLATILE || token->keyword == FE_KW_VOLATILE_ALT) {
			parsed->flags |= FE_ASM_VOLATILE;
			is_qualifier = 1;
		} else if (token->keyword == FE_KW_INLINE) {
			is_qualifier = 1;
		} else if (token->keyword == FE_KW_GOTO) {
			zc_error(ctx->diag, &token->loc, "asm goto is not supported");
			return -1;
		}

		if (is_qualifier != 0)
			fe_advance(&ctx->lexer);
	}

	/* The template is one ordinary string in parentheses. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "the asm statement");
	if (status == 0)
		return -1;

	status = read_asm_string(ctx, "the asm template must be an ordinary string literal", &bytes, &parsed->text_length, &parsed->text_loc);
	if (status != 0)
		return -1;

	/* A zero byte in the template would end the text the assembler reads. */
	if (memchr(bytes, 0, parsed->text_length) != NULL) {
		zc_error(ctx->diag, &parsed->text_loc, "the asm template contains a null character");
		return -1;
	}

	parsed->text = zc_arena_strndup(&ctx->arena, (const char *)bytes, parsed->text_length);

	/* Every colon starts the next list; '::' is two colons with an empty list between, and a fourth list is the labels of an asm goto. */
	section = 0;
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		colons = 0;
		if (token->kind == FE_T_PUNCT && token->punct == FE_P_COLON)
			colons = 1;

		if (token->kind == FE_T_PUNCT && token->punct == FE_P_COLONCOLON)
			colons = 2;

		if (colons == 0)
			break;

		parsed->is_extended = 1;
		loc = token->loc;
		fe_advance(&ctx->lexer);

		/* Reads the list each colon opens; all but the last of a '::' are empty. */
		while (colons > 0) {
			colons--;
			section++;
			if (section > 3) {
				zc_error(ctx->diag, &loc, "asm goto is not supported");
				return -1;
			}

			if (colons > 0)
				continue;

			is_empty = at_list_end(ctx);
			if (is_empty != 0)
				continue;

			/* The entries of the list, separated by commas. */
			has_more = 1;
			while (has_more != 0) {
				if (section == 3)
					status = parse_asm_clobber(ctx, &parsed->clobbers);
				else
					status = parse_asm_operand(ctx, &parsed->items, section == 1);

				if (status != 0)
					return -1;

				has_more = fe_accept_punct(&ctx->lexer, FE_P_COMMA);
			}
		}
	}

	/* The statement ends with the parenthesis and the semicolon. */
	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the asm statement");
	if (status == 0)
		return -1;

	status = fe_expect_punct(&ctx->lexer, FE_P_SEMICOLON, "the asm statement");
	if (status == 0)
		return -1;

	/* Succeeded: the semicolon is read. */
	return 0;
}

/*
 * Reads one operand: [name] "constraint" ( expression ); 0, or -1 after a
 * diagnostic.
 */
static int
parse_asm_operand(
	struct fe_ctx *ctx,
	struct zc_vec *items,
	int is_output)
{
	struct asm_item *item;
	const struct fe_token *token;
	const unsigned char *bytes;
	size_t length;
	int status;

	item = zc_vec_push(items);
	memset(item, 0, sizeof(*item));
	item->is_output = is_output;

	/* The name that a template can use in place of the number. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind == FE_T_PUNCT && token->punct == FE_P_LBRACKET) {
		fe_advance(&ctx->lexer);
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_IDENT) {
			zc_error(ctx->diag, &token->loc, "expected an operand name in the asm statement");
			return -1;
		}

		item->operand.name = token->spelling;
		fe_advance(&ctx->lexer);
		status = fe_expect_punct(&ctx->lexer, FE_P_RBRACKET, "the asm operand name");
		if (status == 0)
			return -1;
	}

	/* The constraint is one ordinary string; its letters are checked once the statement is read. */
	status = read_asm_string(ctx, "an asm constraint must be an ordinary string literal", &bytes, &length, &item->operand.loc);
	if (status != 0)
		return -1;

	item->constraint = zc_arena_strndup(&ctx->arena, (const char *)bytes, length);
	item->constraint_length = length;

	/* The expression is in parentheses; a comma inside them belongs to it. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "the asm operand");
	if (status == 0)
		return -1;

	item->operand.expr = fe_parse_expression(ctx);
	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the asm operand");
	if (status == 0)
		return -1;

	/* Succeeded: the operand is read. */
	return 0;
}

/*
 * Reads one clobber, a string; 0, or -1 after a diagnostic.
 */
static int
parse_asm_clobber(
	struct fe_ctx *ctx,
	struct zc_vec *clobbers)
{
	struct asm_clobber *clobber;
	const unsigned char *bytes;
	struct zc_loc loc;
	size_t length;
	int status;

	status = read_asm_string(ctx, "an asm clobber must be an ordinary string literal", &bytes, &length, &loc);
	if (status != 0)
		return -1;

	clobber = zc_vec_push(clobbers);
	clobber->text = zc_arena_strndup(&ctx->arena, (const char *)bytes, length);
	clobber->length = length;
	clobber->loc = loc;

	/* Succeeded: the clobber is read. */
	return 0;
}

/*
 * Takes an ordinary narrow string literal from the lexer: its bytes without
 * the terminating zero, their count and the place; 0, or -1 after message.
 */
static int
read_asm_string(
	struct fe_ctx *ctx,
	const char *message,
	const unsigned char **bytes,
	size_t *length,
	struct zc_loc *loc)
{
	const struct fe_token *token;

	token = fe_peek(&ctx->lexer, 0);
	*loc = token->loc;

	/* Only an ordinary string without a prefix is a template, a constraint or a clobber. */
	if (token->kind != FE_T_STRING || token->char_kind != FE_CHAR_PLAIN || token->element_size != 1) {
		zc_error(ctx->diag, &token->loc, "%s", message);
		return -1;
	}

	*bytes = token->bytes;
	*length = token->element_count - 1;
	fe_advance(&ctx->lexer);

	/* Succeeded: the string is taken. */
	return 0;
}

/*
 * Tells whether the next token ends a list: a colon, '::' or the closing
 * parenthesis.
 */
static int
at_list_end(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;

	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_PUNCT)
		return 0;

	if (token->punct == FE_P_COLON || token->punct == FE_P_COLONCOLON || token->punct == FE_P_RPAREN)
		return 1;

	return 0;
}

/*
 * Drops the tokens up to the semicolon that ends the statement, which it
 * takes.  A closing brace or the end of the input stops it and is left.
 */
static void
skip_asm(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned depth;

	depth = 0;

	/* Drops tokens until the semicolon outside every parenthesis. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;

		if (token->kind == FE_T_PUNCT) {
			if (token->punct == FE_P_RBRACE)
				return;

			if (token->punct == FE_P_LPAREN || token->punct == FE_P_LBRACKET) {
				depth++;
			} else if (token->punct == FE_P_RPAREN || token->punct == FE_P_RBRACKET) {
				if (depth > 0)
					depth--;
			} else if (token->punct == FE_P_SEMICOLON && depth == 0) {
				fe_skip_token(&ctx->lexer);
				return;
			}
		}

		fe_skip_token(&ctx->lexer);
	}
}

/*
 * Returns the register an operand needs, or NULL: the register its letter
 * fixes, or for a matching input the one of its output.
 */
static const char *
operand_register(
	const struct ir_asm_target *target,
	const struct asm_item *items,
	unsigned output_count,
	unsigned index)
{
	const char *name;
	char letter;
	unsigned number;

	letter = items[index].operand.letter;
	if (items[index].operand.reg != NULL)
		return items[index].operand.reg;

	name = ir_asm_fixed_name(target, letter);
	if (name != NULL)
		return name;

	/* A digit ties the input to the output of that number. */
	if (letter >= '0' && letter <= '9') {
		number = (unsigned)(letter - '0');
		if (number < output_count) {
			if (items[number].operand.reg != NULL)
				return items[number].operand.reg;

			name = ir_asm_fixed_name(target, items[number].operand.letter);
			return name;
		}
	}

	/* Succeeded: no register is fixed. */
	return NULL;
}

/*
 * Tells whether the letter is one of the set.  The letter zero is in none.
 */
static int
letter_is_in(
	const char *set,
	char letter)
{
	if (letter == '\0')
		return 0;

	if (strchr(set, letter) != NULL)
		return 1;

	return 0;
}

/*
 * Tells whether the letter is one an output may have on the target: a
 * register letter or m.
 */
static int
is_output_letter(
	const struct ir_asm_target *target,
	char letter)
{
	if (letter_is_in(target->general_letters, letter) != 0)
		return 1;

	if (letter_is_in(target->vector_letters, letter) != 0)
		return 1;

	if (letter == 'm')
		return 1;

	/* Succeeded: the target has no such output letter. */
	return 0;
}

/*
 * Checks the meaning of a statement that was read and makes its
 * description; a null statement after a mistake.
 */
static struct fe_stmt *
check_asm(
	struct fe_ctx *ctx,
	struct asm_parsed *parsed,
	const struct zc_loc *loc)
{
	struct fe_stmt *stmt;
	struct fe_asm *inline_asm;
	struct asm_item *items;
	struct asm_clobber *clobbers;
	const struct ir_asm_target *target;
	unsigned long errors_before;
	unsigned output_count;
	unsigned input_count;
	unsigned clobber_count;
	unsigned count;
	unsigned index;

	errors_before = ctx->diag->error_count;

	/* Only a target with a table lowers an asm statement; syntax-only keeps the statement for the dump. */
	target = ir_asm_target_of(ctx->target->arch);
	if (target == NULL && ctx->options->syntax_only == 0) {
		zc_error(ctx->diag, loc, "asm statements are not supported on this target yet");
		stmt = fe_stmt_new(ctx, FE_S_NULL, loc);
		return stmt;
	}

	if (target == NULL)
		target = ir_asm_target_of(ZC_ARCH_X86_64);

	/* The operands are numbered as the template numbers them: the outputs, then the inputs. */
	count = (unsigned)parsed->items.count;
	items = zc_arena_alloc(&ctx->arena, ((size_t)count + 1) * sizeof(*items), 8);
	output_count = 0;
	input_count = 0;
	for (index = 0;
	     index < count;
	     index++) {
		items[index] = *(struct asm_item *)zc_vec_at(&parsed->items, index);
		if (items[index].is_output != 0)
			output_count++;
		else
			input_count++;
	}

	clobber_count = (unsigned)parsed->clobbers.count;
	clobbers = zc_arena_alloc(&ctx->arena, ((size_t)clobber_count + 1) * sizeof(*clobbers), 8);
	for (index = 0;
	     index < clobber_count;
	     index++)
		clobbers[index] = *(struct asm_clobber *)zc_vec_at(&parsed->clobbers, index);

	inline_asm = zc_arena_alloc(&ctx->arena, sizeof(*inline_asm), 8);
	memset(inline_asm, 0, sizeof(*inline_asm));
	inline_asm->flags = parsed->flags;
	inline_asm->output_count = output_count;
	inline_asm->input_count = input_count;
	inline_asm->text = parsed->text;
	inline_asm->operands = zc_arena_alloc(&ctx->arena, ((size_t)count + 1) * sizeof(*inline_asm->operands), 8);
	inline_asm->clobbers = zc_arena_alloc(&ctx->arena, ((size_t)clobber_count + 1) * sizeof(*inline_asm->clobbers), 8);

	/* A basic statement is written as it is: no operands, no clobbers and no expansion of the text. */
	if (parsed->is_extended == 0) {
		inline_asm->flags |= FE_ASM_BASIC;
		stmt = fe_stmt_new(ctx, FE_S_ASM, loc);
		stmt->inline_asm = inline_asm;
		return stmt;
	}

	/* The constraints first, since every other check reads the letters. */
	for (index = 0;
	     index < count;
	     index++)
		parse_constraint(ctx, target, &items[index]);

	check_names(ctx, items, count);
	check_counts(ctx, items, count);
	check_matching(ctx, items, output_count, count);

	/* The types need typed expressions, which the syntax-only mode does not make. */
	if (ctx->options->syntax_only == 0) {
		check_operand_types(ctx, target, items, output_count, count);
		apply_register_variables(ctx, target, items, count);
	}

	check_registers(ctx, target, items, output_count, count);
	convert_clobbers(ctx, target, items, output_count, count, clobbers, clobber_count, inline_asm);
	inline_asm->text = rewrite_template(ctx, target, &parsed->text_loc, parsed->text, parsed->text_length, items, output_count, count);

	/* A mistake of meaning makes the statement a null statement. */
	if (ctx->diag->error_count != errors_before || inline_asm->text == NULL) {
		stmt = fe_stmt_new(ctx, FE_S_NULL, loc);
		return stmt;
	}

	for (index = 0;
	     index < count;
	     index++)
		inline_asm->operands[index] = items[index].operand;

	stmt = fe_stmt_new(ctx, FE_S_ASM, loc);
	stmt->inline_asm = inline_asm;

	/* Succeeded: the checked statement. */
	return stmt;
}

/*
 * Reads the modifiers of one constraint and the letter it is read as into
 * its operand; a constraint that is not understood leaves the letter zero.
 */
static void
parse_constraint(
	struct fe_ctx *ctx,
	const struct ir_asm_target *target,
	struct asm_item *item)
{
	const char *text;
	size_t length;
	size_t position;
	char letter;

	text = item->constraint;
	length = item->constraint_length;
	item->operand.letter = '\0';
	item->operand.flags = 0;

	/* A zero byte inside the constraint is no letter of any set. */
	if (memchr(text, 0, length) != NULL) {
		zc_error(ctx->diag, &item->operand.loc, "unsupported asm constraint '%s'", text);
		return;
	}

	/* An output starts with '=' or '+', then an optional '&', then its letters. */
	if (item->is_output != 0) {
		if (length == 0 || (text[0] != '=' && text[0] != '+')) {
			zc_error(ctx->diag, &item->operand.loc, "an asm output constraint must begin with '=' or '+'");
			return;
		}

		item->operand.flags |= FE_ASM_OPD_OUTPUT;
		if (text[0] == '+')
			item->operand.flags |= FE_ASM_OPD_INOUT;

		position = 1;
		if (length > position && text[position] == '&') {
			item->operand.flags |= FE_ASM_OPD_EARLY;
			position++;
		}

		letter = choose_letter(target, text + position, length - position, 1);
		if (letter == '\0') {
			zc_error(ctx->diag, &item->operand.loc, "unsupported asm constraint '%s'", text);
			return;
		}

		/* Early clobbering has meaning for a register only. */
		if (letter == 'm' && (item->operand.flags & FE_ASM_OPD_EARLY) != 0) {
			zc_error(ctx->diag, &item->operand.loc, "unsupported asm constraint '%s'", text);
			return;
		}

		item->operand.letter = letter;
		return;
	}

	/* An input is its letters, or one digit that ties it to an output. */
	if (length > 0 && (text[0] == '=' || text[0] == '+' || text[0] == '&')) {
		zc_error(ctx->diag, &item->operand.loc, "'%c' is only allowed in an asm output constraint", text[0]);
		return;
	}

	letter = choose_letter(target, text, length, 0);
	if (letter == '\0') {
		zc_error(ctx->diag, &item->operand.loc, "unsupported asm constraint '%s'", text);
		return;
	}

	item->operand.letter = letter;
}

/*
 * Returns the one letter that the letters of a constraint are read as, or
 * zero when they are not understood.  Each letter is an alternative, and
 * any of them may be taken: the first register letter written (a synonym
 * of the target and g read as r), else m, else i or n.  r beside a Q
 * written first is taken instead, because the registers of Q are among those
 * of r.  A constant letter of the target is dropped beside another
 * alternative, and a digit stands alone.
 */
static char
choose_letter(
	const struct ir_asm_target *target,
	const char *letters,
	size_t count,
	int is_output)
{
	size_t index;
	char letter;
	char chosen;
	char immediate;
	int has_memory;

	/* A digit ties an input to an output; it has no alternative. */
	if (count == 1 && is_output == 0 && letters[0] >= '0' && letters[0] <= '9')
		return letters[0];

	chosen = '\0';
	immediate = '\0';
	has_memory = 0;

	/* Reads the letters in the order they are written; an unknown one refuses the constraint. */
	for (index = 0;
	     index < count;
	     index++) {
		letter = letters[index];
		if (letter == 'g' || letter_is_in(target->register_synonyms, letter) != 0)
			letter = 'r';

		if (letter == 'm') {
			has_memory = 1;
		} else if (is_output == 0 && (letter == 'i' || letter == 'n')) {
			if (immediate == '\0')
				immediate = letter;
		} else if (is_output_letter(target, letter) != 0) {
			/* The first register letter, or r in place of the narrower Q. */
			if (chosen == '\0' || (chosen == 'Q' && letter == 'r'))
				chosen = letter;
		} else if (letter_is_in(target->constant_letters, letter) == 0) {
			return '\0';
		}
	}

	if (chosen != '\0')
		return chosen;

	if (has_memory != 0)
		return 'm';

	/* Succeeded: an immediate, or zero for constant letters alone. */
	return immediate;
}

/*
 * Reports an operand name that two operands share.
 */
static void
check_names(
	struct fe_ctx *ctx,
	const struct asm_item *items,
	unsigned count)
{
	unsigned first;
	unsigned second;

	/* Compares every name with the names before it. */
	for (second = 1;
	     second < count;
	     second++) {
		if (items[second].operand.name == NULL)
			continue;

		for (first = 0;
		     first < second;
		     first++) {
			if (items[first].operand.name == NULL)
				continue;

			if (strcmp(items[first].operand.name, items[second].operand.name) != 0)
				continue;

			zc_error(ctx->diag, &items[second].operand.loc, "duplicate asm operand name '%s'", items[second].operand.name);
			break;
		}
	}
}

/*
 * Reports a statement with more outputs than the limit, or more operands
 * than the limit once the inputs a '+' implies are counted.
 */
static void
check_counts(
	struct fe_ctx *ctx,
	const struct asm_item *items,
	unsigned count)
{
	unsigned outputs;
	unsigned total;
	unsigned index;
	int reported_outputs;
	int reported_total;

	outputs = 0;
	total = 0;
	reported_outputs = 0;
	reported_total = 0;

	/* Counts the operands in the order they are written. */
	for (index = 0;
	     index < count;
	     index++) {
		total++;
		if (items[index].is_output != 0) {
			outputs++;
			if (outputs > ASM_MAX_OUTPUTS && reported_outputs == 0) {
				zc_error(ctx->diag, &items[index].operand.loc, "too many asm outputs (at most %u)", ASM_MAX_OUTPUTS);
				reported_outputs = 1;
			}

			/* A '+' on a register output reads the register too, as an input of its own. */
			if ((items[index].operand.flags & FE_ASM_OPD_INOUT) != 0 && items[index].operand.letter != 'm')
				total++;
		}

		if (total > ASM_MAX_OPERANDS && reported_total == 0) {
			zc_error(ctx->diag, &items[index].operand.loc, "too many asm operands (at most %u)", ASM_MAX_OPERANDS);
			reported_total = 1;
		}
	}
}

/*
 * Checks that every matching input names a register output and that no
 * output is named twice (a '+' output names itself).
 */
static void
check_matching(
	struct fe_ctx *ctx,
	const struct asm_item *items,
	unsigned output_count,
	unsigned count)
{
	unsigned char *matched;
	unsigned number;
	unsigned index;
	char letter;

	matched = zc_xcalloc((size_t)output_count + 1, 1);

	/* A '+' register output is already read by an input of its own. */
	for (index = 0;
	     index < output_count;
	     index++) {
		if ((items[index].operand.flags & FE_ASM_OPD_INOUT) != 0 && items[index].operand.letter != 'm')
			matched[index] = 1;
	}

	/* Each input with a digit for a letter names an output. */
	for (index = output_count;
	     index < count;
	     index++) {
		letter = items[index].operand.letter;
		if (letter < '0' || letter > '9')
			continue;

		number = (unsigned)(letter - '0');
		if (number >= output_count || items[number].operand.letter == 'm') {
			zc_error(ctx->diag, &items[index].operand.loc, "asm matching constraint '%c' names no register output", letter);
			continue;
		}

		/* An output with a letter that failed to read was reported already. */
		if (items[number].operand.letter == '\0')
			continue;

		if (matched[number] != 0) {
			zc_error(ctx->diag, &items[index].operand.loc, "asm output %u is matched by more than one input", number);
			continue;
		}

		matched[number] = 1;
	}

	free(matched);
}

/*
 * Types the expression of every operand and checks it against the letter.
 */
static void
check_operand_types(
	struct fe_ctx *ctx,
	const struct ir_asm_target *target,
	struct asm_item *items,
	unsigned output_count,
	unsigned count)
{
	struct asm_item *item;
	unsigned index;
	unsigned number;
	char letter;

	/* Checks each operand by what its letter asks of the expression. */
	for (index = 0;
	     index < count;
	     index++) {
		item = &items[index];
		letter = item->operand.letter;
		if (letter == '\0')
			continue;

		if (letter == 'm') {
			check_memory_expr(ctx, item, index);
		} else if (item->is_output != 0) {
			check_output_expr(ctx, target, item, index);
		} else if (letter == 'i' || letter == 'n') {
			check_immediate_expr(ctx, item, index);
		} else if (letter >= '0' && letter <= '9') {
			number = (unsigned)(letter - '0');
			if (number < output_count && items[number].operand.letter != '\0' && items[number].operand.letter != 'm')
				check_input_expr(ctx, target, item, &items[number], index);
		} else {
			check_input_expr(ctx, target, item, NULL, index);
		}
	}
}

/*
 * Checks the expression of a register output: a modifiable lvalue of a
 * type the register holds.
 */
static void
check_output_expr(
	struct fe_ctx *ctx,
	const struct ir_asm_target *target,
	struct asm_item *item,
	unsigned number)
{
	struct fe_expr *expr;
	unsigned long errors_before;
	int fits;
	int refused;

	errors_before = ctx->diag->error_count;
	expr = fe_sema_full_expr(ctx, item->operand.expr);
	item->operand.expr = expr;

	/* A mistake in the expression itself was reported by the typing. */
	if (ctx->diag->error_count != errors_before)
		return;

	if (expr->is_lvalue == 0 || fe_is_modifiable_lvalue(expr) == 0) {
		zc_error(ctx->diag, &expr->loc, "asm output operand %u is not a modifiable lvalue", number);
		return;
	}

	if (is_atomic_object(expr) != 0) {
		zc_error(ctx->diag, &expr->loc, "asm operand %u cannot be atomic", number);
		return;
	}

	refused = refuse_int128_operand(ctx, expr, number);
	if (refused != 0)
		return;

	/* A vector letter holds a float or a double, the others an integer or a pointer of 1, 2, 4 or 8 bytes. */
	if (letter_is_in(target->vector_letters, item->operand.letter) != 0)
		fits = is_float_type(expr->type);
	else
		fits = integer_type_fits(ctx, expr->type, &expr->loc);

	if (fits == 0)
		zc_error(ctx->diag, &expr->loc, "the type of asm operand %u does not fit its constraint", number);
}

/*
 * Checks the expression of a memory operand, input or output, and replaces
 * it with the address of the object.
 */
static void
check_memory_expr(
	struct fe_ctx *ctx,
	struct asm_item *item,
	unsigned number)
{
	struct fe_expr *expr;
	struct fe_expr *address;
	unsigned long errors_before;
	int refused;

	errors_before = ctx->diag->error_count;
	expr = fe_sema_full_expr(ctx, item->operand.expr);
	item->operand.expr = expr;
	if (ctx->diag->error_count != errors_before)
		return;

	if (expr->is_lvalue == 0) {
		zc_error(ctx->diag, &expr->loc, "asm memory operand %u is not an lvalue", number);
		return;
	}

	if (item->is_output != 0 && is_writable_memory_output(expr) == 0) {
		zc_error(ctx->diag, &expr->loc, "asm output operand %u is not a modifiable lvalue", number);
		return;
	}

	if (is_atomic_object(expr) != 0) {
		zc_error(ctx->diag, &expr->loc, "asm operand %u cannot be atomic", number);
		return;
	}

	refused = refuse_int128_operand(ctx, expr, number);
	if (refused != 0)
		return;

	/* The statement gets the address of the object; taking it also keeps the object in memory. */
	address = fe_expr_new(ctx, FE_E_ADDR, &expr->loc);
	address->left = expr;
	address = fe_sema_expr(ctx, address);
	item->operand.expr = address;
}

/*
 * Tells whether a memory output can name the object: a modifiable lvalue,
 * or an array whose elements are not const.  The instruction writes the
 * object through its address, so an array is accepted as GCC and clang
 * accept it, even when its length is not known.
 */
static int
is_writable_memory_output(
	const struct fe_expr *expr)
{
	const struct fe_type *type;

	type = expr->type;
	if (type == NULL || type->kind != FE_TY_ARRAY)
		return fe_is_modifiable_lvalue(expr);

	/* An array of const elements, however deep, cannot be written. */
	while (type->kind == FE_TY_ARRAY) {
		if ((type->quals & FE_QUAL_CONST) != 0)
			return 0;
		type = type->base;
	}

	if ((type->quals & FE_QUAL_CONST) != 0)
		return 0;

	/* Succeeded: the elements can be written. */
	return 1;
}

/*
 * Checks the expression of a register input, or of an input tied to an
 * output (output is that output): the value of an integer, a pointer or a
 * floating type the register holds.
 */
static void
check_input_expr(
	struct fe_ctx *ctx,
	const struct ir_asm_target *target,
	struct asm_item *item,
	const struct asm_item *output,
	unsigned number)
{
	struct fe_expr *expr;
	unsigned long errors_before;
	int is_vector;
	int fits;
	int refused;

	errors_before = ctx->diag->error_count;
	expr = fe_sema_full_expr(ctx, item->operand.expr);
	item->operand.expr = expr;
	if (ctx->diag->error_count != errors_before)
		return;

	if (is_atomic_object(expr) != 0) {
		zc_error(ctx->diag, &expr->loc, "asm operand %u cannot be atomic", number);
		return;
	}

	/* The value is what the expression holds: an array and a function decay. */
	expr = fe_sema_rvalue(ctx, expr);
	item->operand.expr = expr;
	if (ctx->diag->error_count != errors_before)
		return;

	refused = refuse_int128_operand(ctx, expr, number);
	if (refused != 0)
		return;

	/* The register is a vector one for a vector letter, and for an input tied to such an output. */
	is_vector = letter_is_in(target->vector_letters, item->operand.letter);
	if (output != NULL && letter_is_in(target->vector_letters, output->operand.letter) != 0)
		is_vector = 1;

	if (is_vector != 0) {
		fits = is_float_type(expr->type);

		/* A tied input holds the type of its output, so a float is never mixed with a double. */
		if (fits != 0 && output != NULL && output->operand.expr != NULL && output->operand.expr->type != NULL) {
			if (fe_type_ir(ctx, expr->type) != fe_type_ir(ctx, output->operand.expr->type))
				fits = 0;
		}
	} else {
		fits = integer_type_fits(ctx, expr->type, &expr->loc);
	}

	if (fits == 0)
		zc_error(ctx->diag, &expr->loc, "the type of asm operand %u does not fit its constraint", number);
}

/*
 * Checks the expression of an immediate operand: an integer constant
 * expression of a type of 1, 2, 4 or 8 bytes.
 */
static void
check_immediate_expr(
	struct fe_ctx *ctx,
	struct asm_item *item,
	unsigned number)
{
	struct fe_expr *expr;
	unsigned long errors_before;
	uint64_t value;
	int status;
	int fits;
	int refused;

	errors_before = ctx->diag->error_count;
	expr = fe_sema_full_expr(ctx, item->operand.expr);
	item->operand.expr = expr;
	if (ctx->diag->error_count != errors_before)
		return;

	refused = refuse_int128_operand(ctx, expr, number);
	if (refused != 0)
		return;

	/* The value is needed now, at compile time. */
	status = fe_const_int(ctx, expr, "an asm immediate operand", &value);
	if (status == 0)
		return;

	item->operand.constant = value;
	fits = integer_type_fits(ctx, expr->type, &expr->loc);
	if (fits == 0 || expr->type->kind == FE_TY_POINTER)
		zc_error(ctx->diag, &expr->loc, "the type of asm operand %u does not fit its constraint", number);
}

/* Refuses an operand of a 128-bit integer type: 1 after the error, else 0. */
static int
refuse_int128_operand(
	struct fe_ctx *ctx,
	const struct fe_expr *expr,
	unsigned number)
{
	int is_int128;

	if (expr->type == NULL)
		return 0;

	is_int128 = fe_type_is_int128(expr->type);
	if (is_int128 == 0)
		return 0;

	zc_error(ctx->diag, &expr->loc, "asm operand %u has a 128-bit integer type, which is not supported", number);

	/* The operand is refused. */
	return 1;
}

/*
 * Tells whether a register holds a value of the type: an integer, an
 * enumeration, a _Bool, a _BitInt or a pointer of 1, 2, 4 or 8 bytes.
 */
static int
integer_type_fits(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	const struct zc_loc *loc)
{
	uint64_t size;
	int is_integer;

	if (type == NULL)
		return 0;

	is_integer = 0;
	if (type->kind == FE_TY_POINTER)
		is_integer = 1;

	if (fe_type_is_integer(type) != 0)
		is_integer = 1;

	if (fe_type_is_bitint(type) != 0)
		is_integer = 1;

	if (is_integer == 0)
		return 0;

	size = fe_type_size(ctx, type, loc);
	if (size == 1 || size == 2 || size == 4 || size == 8)
		return 1;

	/* Succeeded: no other size fits a register. */
	return 0;
}

/*
 * Tells whether the type is float or double, the types a vector register
 * holds.
 */
static int
is_float_type(
	const struct fe_type *type)
{
	if (type == NULL)
		return 0;

	if (type->kind == FE_TY_FLOAT || type->kind == FE_TY_DOUBLE)
		return 1;

	return 0;
}

/*
 * Tells whether an lvalue designates an atomic object.
 *
 * The typing strips the qualifiers of an lvalue that is read, so the
 * declared type of the object is asked as well.
 */
static int
is_atomic_object(
	const struct fe_expr *expr)
{
	const struct fe_type *type;

	type = expr->type;
	if (type != NULL && type->kind != FE_TY_ARRAY && (type->quals & FE_QUAL_ATOMIC) != 0)
		return 1;

	/* Each kind of lvalue keeps the declared type in a different place. */
	type = NULL;
	if (expr->kind == FE_E_IDENT && expr->symbol != NULL)
		type = expr->symbol->type;
	else if (expr->kind == FE_E_DEREF && expr->left != NULL && expr->left->type != NULL && expr->left->type->kind == FE_TY_POINTER)
		type = expr->left->type->base;
	else if ((expr->kind == FE_E_MEMBER || expr->kind == FE_E_ARROW) && expr->member != NULL)
		type = expr->member->type;

	if (type != NULL && type->kind != FE_TY_ARRAY && (type->quals & FE_QUAL_ATOMIC) != 0)
		return 1;

	/* Succeeded: the object is not atomic. */
	return 0;
}

/*
 * Puts each register operand that is a register variable with an asm label
 * in the register the label names.  A letter that fixes another register,
 * or a register of the other class, is an error.
 */
static void
apply_register_variables(
	struct fe_ctx *ctx,
	const struct ir_asm_target *target,
	struct asm_item *items,
	unsigned count)
{
	const struct fe_expr *expr;
	const char *reg;
	const char *fixed;
	unsigned index;
	char letter;
	int is_vector;

	for (index = 0;
	     index < count;
	     index++) {
		letter = items[index].operand.letter;
		expr = items[index].operand.expr;

		/* Only an operand in a register of its own choice, written as the variable itself, is placed. */
		if (letter == '\0' || letter == 'm' || letter == 'i' || letter == 'n' || (letter >= '0' && letter <= '9'))
			continue;

		if (expr == NULL || expr->kind != FE_E_IDENT || expr->symbol == NULL || expr->symbol->asm_register == NULL)
			continue;

		reg = expr->symbol->asm_register;

		/* A letter that fixes a register has to fix that one. */
		fixed = ir_asm_fixed_name(target, letter);
		if (fixed != NULL && strcmp(fixed, reg) != 0) {
			zc_error(ctx->diag, &items[index].operand.loc, "asm operand %u is the register variable '%s' in '%s', but its constraint asks for '%s'", index, expr->symbol->name, reg, fixed);
			continue;
		}

		/* The register is of the class the letter asks for. */
		is_vector = letter_is_in(target->vector_letters, letter);
		if (is_vector != ir_asm_register_is_vector(target, reg)) {
			zc_error(ctx->diag, &items[index].operand.loc, "asm operand %u is the register variable '%s' in '%s', which its constraint cannot use", index, expr->symbol->name, reg);
			continue;
		}

		items[index].operand.reg = reg;
	}
}

/*
 * Reports a register that two outputs share, two inputs share, or an early
 * output and an input that is not tied to it share.
 */
static void
check_registers(
	struct fe_ctx *ctx,
	const struct ir_asm_target *target,
	const struct asm_item *items,
	unsigned output_count,
	unsigned count)
{
	struct asm_input *inputs;
	const char *name;
	const char *other;
	unsigned input_count;
	unsigned first;
	unsigned second;
	unsigned index;

	/* Two outputs cannot be written to one fixed register. */
	for (second = 1;
	     second < output_count;
	     second++) {
		name = operand_register(target, items, output_count, second);
		if (name == NULL)
			continue;

		for (first = 0;
		     first < second;
		     first++) {
			other = operand_register(target, items, output_count, first);
			if (other == NULL || strcmp(name, other) != 0)
				continue;

			zc_error(ctx->diag, &items[second].operand.loc, "two asm outputs use the register '%s'", name);
			break;
		}
	}

	/* The inputs: the ones written, then one for each '+' register output. */
	inputs = zc_xcalloc((size_t)count + 1, sizeof(*inputs));
	input_count = 0;
	for (index = output_count;
	     index < count;
	     index++) {
		inputs[input_count].name = operand_register(target, items, output_count, index);
		inputs[input_count].tied = -1;
		if (items[index].operand.letter >= '0' && items[index].operand.letter <= '9')
			inputs[input_count].tied = items[index].operand.letter - '0';

		inputs[input_count].loc = items[index].operand.loc;
		input_count++;
	}

	for (index = 0;
	     index < output_count;
	     index++) {
		if ((items[index].operand.flags & FE_ASM_OPD_INOUT) == 0 || items[index].operand.letter == 'm' || items[index].operand.letter == '\0')
			continue;

		inputs[input_count].name = operand_register(target, items, output_count, index);
		inputs[input_count].tied = (int)index;
		inputs[input_count].loc = items[index].operand.loc;
		input_count++;
	}

	/* Two inputs cannot be read from one fixed register. */
	for (second = 1;
	     second < input_count;
	     second++) {
		if (inputs[second].name == NULL)
			continue;

		for (first = 0;
		     first < second;
		     first++) {
			if (inputs[first].name == NULL || strcmp(inputs[first].name, inputs[second].name) != 0)
				continue;

			zc_error(ctx->diag, &inputs[second].loc, "two asm inputs use the register '%s'", inputs[second].name);
			break;
		}
	}

	/* An early output is written before the inputs are read, so no input may sit in its register unless it is tied to it. */
	for (index = 0;
	     index < output_count;
	     index++) {
		if ((items[index].operand.flags & FE_ASM_OPD_EARLY) == 0)
			continue;

		name = operand_register(target, items, output_count, index);
		if (name == NULL)
			continue;

		for (second = 0;
		     second < input_count;
		     second++) {
			if (inputs[second].name == NULL || strcmp(inputs[second].name, name) != 0)
				continue;

			if (inputs[second].tied == (int)index)
				continue;

			zc_error(ctx->diag, &inputs[second].loc, "an early-clobber asm output and an input use the register '%s'", name);
		}
	}

	free(inputs);
}

/*
 * Reads the clobbers into the description: "memory" is a flag, "cc" is
 * dropped, a register is kept once under its canonical name.
 */
static void
convert_clobbers(
	struct fe_ctx *ctx,
	const struct ir_asm_target *target,
	const struct asm_item *items,
	unsigned output_count,
	unsigned count,
	const struct asm_clobber *clobbers,
	unsigned clobber_count,
	struct fe_asm *inline_asm)
{
	const struct asm_clobber *clobber;
	const char *text;
	const char *name;
	const char *used;
	unsigned index;
	unsigned operand;
	unsigned seen;
	unsigned char reserved;
	int is_new;

	/* Reads the clobbers in the order they are written. */
	for (index = 0;
	     index < clobber_count;
	     index++) {
		clobber = &clobbers[index];
		text = clobber->text;

		/* One percent sign may come before a register name. */
		if (text[0] == '%')
			text++;

		if (memchr(clobber->text, 0, clobber->length) != NULL) {
			zc_error(ctx->diag, &clobber->loc, "unknown asm clobber '%s'", clobber->text);
			continue;
		}

		if (strcmp(text, "memory") == 0) {
			inline_asm->flags |= FE_ASM_MEMORY;
			continue;
		}

		if (strcmp(text, "cc") == 0)
			continue;

		name = ir_asm_register_name(target, text, &reserved);
		if (name == NULL) {
			zc_error(ctx->diag, &clobber->loc, "unknown asm clobber '%s'", clobber->text);
			continue;
		}

		if (reserved == IR_ASM_RESERVED_STACK) {
			zc_error(ctx->diag, &clobber->loc, "the asm clobber '%s' is the stack pointer or the frame pointer", clobber->text);
			continue;
		}

		if (reserved == IR_ASM_RESERVED_OTHER) {
			zc_error(ctx->diag, &clobber->loc, "the asm clobber '%s' is a register the compiler reserves", clobber->text);
			continue;
		}

		/* A register an operand holds cannot also be clobbered. */
		for (operand = 0;
		     operand < count;
		     operand++) {
			used = operand_register(target, items, output_count, operand);
			if (used != NULL && strcmp(used, name) == 0) {
				zc_error(ctx->diag, &clobber->loc, "the asm clobber '%s' is the register of an operand", clobber->text);
				break;
			}
		}

		/* The same register named twice is kept once. */
		is_new = 1;
		for (seen = 0;
		     seen < inline_asm->clobber_count;
		     seen++) {
			if (strcmp(inline_asm->clobbers[seen], name) == 0)
				is_new = 0;
		}

		if (is_new != 0 && inline_asm->clobber_count >= IR_ASM_MAX_CLOBBERS) {
			zc_error(ctx->diag, &clobber->loc, "too many asm clobbers (at most %u)", IR_ASM_MAX_CLOBBERS);
			break;
		}

		if (is_new != 0) {
			inline_asm->clobbers[inline_asm->clobber_count] = name;
			inline_asm->clobber_count++;
		}
	}
}

/*
 * Tells whether an operand has a letter of the set: its own letter or, for
 * an input tied to an output, the letter of that output.
 */
static int
operand_letter_in(
	const char *set,
	const struct asm_item *items,
	unsigned output_count,
	unsigned index)
{
	unsigned number;
	char letter;

	letter = items[index].operand.letter;
	if (letter >= '0' && letter <= '9') {
		number = (unsigned)(letter - '0');
		if (number >= output_count)
			return 0;

		letter = items[number].operand.letter;
	}

	if (letter_is_in(set, letter) != 0)
		return 1;

	/* Succeeded: the operand has no letter of the set. */
	return 0;
}

/*
 * Tells whether the target knows the operand modifier.
 */
static int
modifier_is_known(
	const struct ir_asm_target *target,
	char modifier)
{
	if (letter_is_in(target->general_modifiers, modifier) != 0)
		return 1;

	if (letter_is_in(target->vector_modifiers, modifier) != 0)
		return 1;

	if (letter_is_in(target->constant_modifiers, modifier) != 0)
		return 1;

	/* Succeeded: the target has no such modifier. */
	return 0;
}

/*
 * Reads the template of an extended statement and returns it with every
 * operand written as its number (%[name] becomes %N, %k[name] becomes %kN);
 * NULL after a diagnostic.
 *
 * Values referenced: GCC 14 manual, Extended-Asm.html, "x86 Operand
 * Modifiers" (k, q, w and b: the 32-, 64-, 16- and low 8-bit register
 * names; h: the high 8-bit name; c: a constant without '$'), "Generic
 * Operand Modifiers" (c).  The modifiers a target knows are those of its
 * table.
 */
static const char *
rewrite_template(
	struct fe_ctx *ctx,
	const struct ir_asm_target *target,
	const struct zc_loc *loc,
	const char *text,
	size_t length,
	const struct asm_item *items,
	unsigned output_count,
	unsigned count)
{
	struct zc_buf out;
	const char *result;
	size_t position;
	size_t name_start;
	size_t name_length;
	unsigned long number;
	unsigned found;
	unsigned index;
	char modifier;
	char letter;
	char name[64];
	int has_reference;
	int is_bad;
	int is_name;
	int fits;

	zc_buf_init(&out);
	is_bad = 0;
	position = 0;

	/* Walks the text; a percent sign starts a reference to an operand. */
	while (position < length) {
		if (text[position] != '%') {
			zc_buf_putc(&out, (unsigned char)text[position]);
			position++;
			continue;
		}

		position++;
		if (position >= length) {
			zc_error(ctx->diag, loc, "'%%' at the end of the asm template");
			is_bad = 1;
			break;
		}

		/* Two percent signs are one, written by the code generator. */
		if (text[position] == '%') {
			zc_buf_puts(&out, "%%");
			position++;
			continue;
		}

		/* A letter before the reference is a modifier. */
		modifier = '\0';
		letter = text[position];
		if ((letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z')) {
			modifier = letter;
			position++;
			letter = '\0';
			if (position < length)
				letter = text[position];
		}

		has_reference = 0;
		if (letter >= '0' && letter <= '9')
			has_reference = 1;

		if (letter == '[')
			has_reference = 1;

		if (has_reference == 0) {
			zc_error(ctx->diag, loc, "unsupported '%c' after '%%' in the asm template", modifier != '\0' ? modifier : letter);
			is_bad = 1;
			if (modifier == '\0')
				position++;

			continue;
		}

		if (modifier != '\0' && modifier_is_known(target, modifier) == 0) {
			zc_error(ctx->diag, loc, "unsupported asm operand modifier '%c'", modifier);
			is_bad = 1;
		}

		/* The operand is a decimal number or a name in brackets. */
		is_name = letter == '[';
		number = 0;
		found = 0;
		if (is_name == 0) {
			while (position < length && text[position] >= '0' && text[position] <= '9') {
				if (number < 100000UL)
					number = number * 10UL + (unsigned long)(text[position] - '0');

				position++;
			}
		} else {
			position++;
			name_start = position;
			while (position < length && text[position] != ']')
				position++;

			if (position >= length) {
				zc_error(ctx->diag, loc, "unterminated operand name in the asm template");
				is_bad = 1;
				break;
			}

			name_length = position - name_start;
			position++;
			if (name_length >= sizeof(name))
				name_length = sizeof(name) - 1;

			memcpy(name, text + name_start, name_length);
			name[name_length] = '\0';
			for (index = 0;
			     index < count;
			     index++) {
				if (items[index].operand.name != NULL && strcmp(items[index].operand.name, name) == 0) {
					number = index;
					found = 1;
					break;
				}
			}

			if (found == 0) {
				zc_error(ctx->diag, loc, "the asm template names no operand '%s'", name);
				is_bad = 1;
				continue;
			}
		}

		if (number >= count) {
			zc_error(ctx->diag, loc, "the asm template names operand %lu, but there are %u", number, count);
			is_bad = 1;
			continue;
		}

		/* A modifier suits one kind of operand: a general register, a vector register or a constant. */
		if (modifier != '\0' && modifier_is_known(target, modifier) != 0) {
			if (letter_is_in(target->constant_modifiers, modifier) != 0)
				fits = items[number].operand.letter == 'i' || items[number].operand.letter == 'n';
			else if (letter_is_in(target->general_modifiers, modifier) != 0)
				fits = operand_letter_in(target->general_letters, items, output_count, (unsigned)number);
			else
				fits = operand_letter_in(target->vector_letters, items, output_count, (unsigned)number);

			if (fits == 0) {
				zc_error(ctx->diag, loc, "the asm operand modifier '%c' does not fit operand %lu", modifier, number);
				is_bad = 1;
			}
		}

		zc_buf_putc(&out, '%');
		if (modifier != '\0')
			zc_buf_putc(&out, (unsigned char)modifier);

		zc_buf_printf(&out, "%lu", number);
	}

	/* A template with a mistake is not kept. */
	if (is_bad != 0) {
		zc_buf_free(&out);
		return NULL;
	}

	result = zc_arena_strndup(&ctx->arena, (const char *)out.data, out.length);
	zc_buf_free(&out);

	/* Succeeded: the template with the numbers of its operands. */
	return result;
}

/*
 * Writes an asm statement as an S-expression for tests.
 */
void
fe_asm_dump(
	const struct fe_asm *inline_asm,
	struct zc_buf *out)
{
	unsigned index;

	zc_buf_puts(out, "(asm");
	if ((inline_asm->flags & FE_ASM_VOLATILE) != 0)
		zc_buf_puts(out, " volatile");

	if ((inline_asm->flags & FE_ASM_BASIC) != 0)
		zc_buf_puts(out, " basic");

	zc_buf_putc(out, ' ');
	dump_asm_string(inline_asm->text, out);

	/* The outputs, then the inputs. */
	for (index = 0;
	     index < inline_asm->output_count;
	     index++)
		dump_asm_operand(&inline_asm->operands[index], "out", out);

	for (index = 0;
	     index < inline_asm->input_count;
	     index++)
		dump_asm_operand(&inline_asm->operands[inline_asm->output_count + index], "in", out);

	if ((inline_asm->flags & FE_ASM_MEMORY) != 0)
		zc_buf_puts(out, " memory");

	if (inline_asm->clobber_count > 0) {
		zc_buf_puts(out, " (clobber");
		for (index = 0;
		     index < inline_asm->clobber_count;
		     index++) {
			zc_buf_putc(out, ' ');
			dump_asm_string(inline_asm->clobbers[index], out);
		}

		zc_buf_putc(out, ')');
	}

	zc_buf_putc(out, ')');
}

/*
 * Writes one operand: (out [name] "constraint" expression).
 */
static void
dump_asm_operand(
	const struct fe_asm_operand *operand,
	const char *word,
	struct zc_buf *out)
{
	zc_buf_puts(out, " (");
	zc_buf_puts(out, word);
	if (operand->name != NULL) {
		zc_buf_puts(out, " [");
		zc_buf_puts(out, operand->name);
		zc_buf_putc(out, ']');
	}

	/* The constraint as it was written: the modifiers follow from the flags. */
	zc_buf_puts(out, " \"");
	if ((operand->flags & FE_ASM_OPD_OUTPUT) != 0) {
		if ((operand->flags & FE_ASM_OPD_INOUT) != 0)
			zc_buf_putc(out, '+');
		else
			zc_buf_putc(out, '=');

		if ((operand->flags & FE_ASM_OPD_EARLY) != 0)
			zc_buf_putc(out, '&');
	}

	zc_buf_putc(out, (unsigned char)operand->letter);
	zc_buf_puts(out, "\" ");
	fe_expr_dump(operand->expr, out);
	zc_buf_putc(out, ')');
}

/*
 * Writes a quoted string with the escapes of the IR text.
 */
static void
dump_asm_string(
	const char *text,
	struct zc_buf *out)
{
	static const char digits[] = "0123456789ABCDEF";
	const unsigned char *cursor;

	zc_buf_putc(out, '"');

	/* Escapes what would break the line or the quotes. */
	for (cursor = (const unsigned char *)text;
	     *cursor != '\0';
	     cursor++) {
		if (*cursor == '"') {
			zc_buf_puts(out, "\\\"");
		} else if (*cursor == '\\') {
			zc_buf_puts(out, "\\\\");
		} else if (*cursor == '\n') {
			zc_buf_puts(out, "\\n");
		} else if (*cursor == '\t') {
			zc_buf_puts(out, "\\t");
		} else if (*cursor < 0x20 || *cursor >= 0x7f) {
			zc_buf_puts(out, "\\x");
			zc_buf_putc(out, digits[*cursor >> 4]);
			zc_buf_putc(out, digits[*cursor & 15]);
		} else {
			zc_buf_putc(out, *cursor);
		}
	}

	zc_buf_putc(out, '"');
}
