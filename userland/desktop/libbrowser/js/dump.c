/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The syntax tree as text, for the tests and for debugging
 * (`browser --dump=ast FILE.js`): one node a line, indented by
 * its depth, with its kind, operator, flags, text or number.  The
 * lexer's tokens as text (`browser --dump=tokens FILE.js`): one token a
 * line with every field, to check that a change of the lexer reads the
 * same tokens.
 */

#include "js/internal.h"

#include <errno.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

/* The deepest node written (the parser caps nesting at a smaller depth anyway). */
#define DUMP_DEPTH_MAX		2000

/* The names of the node kinds, in the order of enum js_node_kind. */
static const char *const dump_kinds[JS_NODE_KINDS] = {
	"Program", "Variables", "Declarator", "FunctionDeclaration", "ClassDeclaration", "Block", "Empty",
	"ExpressionStatement", "If", "For", "ForIn", "ForOf", "While", "DoWhile", "Continue", "Break", "Return", "With",
	"Switch", "Case", "Labeled", "Throw", "Try", "Debugger", "Import", "ImportSpecifier", "Export", "ExportSpecifier",
	"Identifier", "PrivateName", "Number", "BigInt", "String", "Template", "TemplateString", "TaggedTemplate", "RegExp",
	"Null", "True", "False", "This", "Super", "Array", "Hole", "Object", "Property", "Function", "Class", "Method",
	"Field", "StaticBlock", "Unary", "Update", "Binary", "Logical", "Assign", "Conditional", "Call", "New", "Member",
	"OptionalChain", "Sequence", "Spread", "Yield", "Await", "MetaProperty", "ImportCall", "Parenthesized",
	"ArrayPattern", "ObjectPattern", "AssignmentPattern", "Rest"
};

/* The spellings of the operators, in the order of enum js_punctuator. */
static const char *const dump_operators[JS_PUNCTUATORS] = {
	"", "{", "}", "(", ")", "[", "]", ".", "...", ";", ",", "<", ">", "<=", ">=", "==", "!=", "===", "!==",
	"+", "-", "*", "/", "%", "**", "++", "--", "<<", ">>", ">>>", "&", "|", "^", "!", "~", "&&", "||", "??",
	"?", "?.", ":", "=", "+=", "-=", "*=", "/=", "%=", "**=", "<<=", ">>=", ">>>=", "&=", "|=", "^=", "&&=",
	"||=", "?\?=", "=>", "typeof", "void", "delete", "in", "instanceof", "var", "let", "const", "using"
};

/* The names of the property kinds. */
static const char *const dump_property_kinds[] = {
	"init", "get", "set", "method", "spread", "constructor"
};

/*
 * One flag's name.
 */
struct dump_flag {
	uint32_t flag;
	const char *name;
};

/* The flags' names. */
static const struct dump_flag dump_flags[] = {
	{ JS_FLAG_STRICT, "strict" }, { JS_FLAG_MODULE, "module" }, { JS_FLAG_AWAIT, "await" }, { JS_FLAG_ASYNC, "async" },
	{ JS_FLAG_GENERATOR, "generator" }, { JS_FLAG_ARROW, "arrow" }, { JS_FLAG_EXPRESSION_BODY, "expression" },
	{ JS_FLAG_COMPUTED, "computed" }, { JS_FLAG_SHORTHAND, "shorthand" }, { JS_FLAG_STATIC, "static" },
	{ JS_FLAG_OPTIONAL, "optional" }, { JS_FLAG_PREFIX, "prefix" }, { JS_FLAG_DELEGATE, "delegate" },
	{ JS_FLAG_DEFAULT, "default" }, { JS_FLAG_ALL, "all" }, { JS_FLAG_INVALID_COOKED, "invalid" },
	{ JS_FLAG_METHOD, "method" }, { 0, NULL }
};

static int dump_node(const struct js_node *node, int depth, int positions, struct wb_buffer *out);
static int dump_list(const struct js_node *list, int depth, int positions, struct wb_buffer *out);
static int dump_text(const uint16_t *text, size_t length, struct wb_buffer *out);

/*
 * Writes a tree (from its root, or any node) as text.
 */
int
js_dump(
	const struct js_node *node,
	struct wb_buffer *out)
{
	int error;

	/* The node and everything under it. */
	error = dump_node(node, 0, 0, out);
	if (error != 0)
		return error;

	/* Succeeded: the tree is written. */
	return 0;
}

/*
 * Writes a tree (from its root, or any node) as text with where each node
 * is: js_dump's lines with the node's offset and end in the source, its
 * line and column after each, and for a function the state its node
 * kept (JS_LAZY_*) and whether it was marked likely called at once.
 */
int
js_dump_positions(
	const struct js_node *node,
	struct wb_buffer *out)
{
	int error;

	/* The node and everything under it. */
	error = dump_node(node, 0, 1, out);
	if (error != 0)
		return error;

	/* Succeeded: the tree is written. */
	return 0;
}

/*
 * Reports a node kind's name.
 */
const char *
js_node_kind_name(
	int kind)
{
	/* A kind outside the table. */
	if (kind < 0 || kind >= JS_NODE_KINDS)
		return "?";

	/* The name. */
	return dump_kinds[kind];
}

/*
 * What the check of every function of a source (js_dump_functions) works on.
 */
struct dump_check {
	const uint16_t *source;
	size_t length;
	unsigned how;
	/* Where each line of the source starts. */
	uint32_t *lines;
	size_t line_count;
	/* The report, and how many functions were read again, and how many differed. */
	struct wb_buffer *out;
	size_t total;
	size_t bad;
};

static int dump_check_list(struct dump_check *check, const struct js_node *list);
static int dump_check_function(struct dump_check *check, const struct js_node *node);
static int dump_check_lines(struct dump_check *check);
static void dump_check_place(const struct dump_check *check, uint32_t offset, uint32_t *line, uint32_t *column);

/*
 * Parses a source, and every function of it again by itself from its
 * source text (js_parse_lazy), and writes a line for each one whose tree
 * (as js_dump_positions writes it) is not the one it has in the whole
 * program's tree, then the count of the functions and of those that
 * differ.  *mismatches is how many differ.
 *
 * Returns 0, EINVAL with *error describing the syntax error of the whole
 * source, or ENOMEM.
 */
int
js_dump_functions(
	const uint16_t *source,
	size_t length,
	unsigned how,
	struct wb_buffer *out,
	struct js_syntax_error *error,
	size_t *mismatches)
{
	struct dump_check check;
	struct js_program program;
	int status;

	/* The whole parse. */
	*mismatches = 0;
	status = js_parse(source, length, how, &program, error);
	if (status != 0)
		return status;

	/* Where each line starts, for the place a function starts at. */
	memset(&check, 0, sizeof(check));
	check.source = source;
	check.length = length;
	check.how = how;
	check.out = out;
	status = dump_check_lines(&check);

	/* Each function. */
	if (status == 0)
		status = dump_check_list(&check, program.root);
	if (status == 0)
		status = wb_buffer_printf(out, "functions=%zu mismatches=%zu\n", check.total, check.bad);
	free(check.lines);
	js_program_release(&program);
	*mismatches = check.bad;
	return status;
}

/* Finds where each line of the source starts (the line terminators the lexer counts). */
static int
dump_check_lines(
	struct dump_check *check)
{
	size_t index;
	size_t count;
	size_t at;
	uint16_t unit;

	/* The lines: after each line terminator (a CR and LF together are one). */
	count = 1;
	for (index = 0; index < check->length; index++) {
		unit = check->source[index];
		if (unit == '\r' && index + 1U < check->length && check->source[index + 1U] == '\n')
			index++;
		else if (unit != '\n' && unit != '\r' && unit != 0x2028U && unit != 0x2029U)
			continue;
		count++;
	}
	check->lines = malloc(count * sizeof(*check->lines));
	if (check->lines == NULL)
		return ENOMEM;

	/* Their starts. */
	at = 0;
	check->lines[at++] = 0;
	for (index = 0; index < check->length; index++) {
		unit = check->source[index];
		if (unit == '\r' && index + 1U < check->length && check->source[index + 1U] == '\n')
			index++;
		else if (unit != '\n' && unit != '\r' && unit != 0x2028U && unit != 0x2029U)
			continue;
		check->lines[at++] = (uint32_t)index + 1U;
	}
	check->line_count = count;

	/* Succeeded. */
	return 0;
}

/* Finds the line and the column (both from 1) of an offset in the source. */
static void
dump_check_place(
	const struct dump_check *check,
	uint32_t offset,
	uint32_t *line,
	uint32_t *column)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The last line that starts at or before the offset. */
	low = 0;
	high = check->line_count;
	while (high - low > 1U) {
		middle = low + (high - low) / 2U;
		if (check->lines[middle] <= offset)
			low = middle;
		else
			high = middle;
	}
	*line = (uint32_t)low + 1U;
	*column = offset - check->lines[low] + 1U;
}

/* Checks the functions in a list of nodes, and in the nodes under them. */
static int
dump_check_list(
	struct dump_check *check,
	const struct js_node *list)
{
	int error;

	/* Each node. */
	for (; list != NULL; list = list->next) {
		if (list->kind == JS_NODE_FUNCTION || list->kind == JS_NODE_FUNCTION_DECLARATION) {
			error = dump_check_function(check, list);
			if (error != 0)
				return error;
		}
		error = dump_check_list(check, list->first);
		if (error == 0)
			error = dump_check_list(check, list->second);
		if (error == 0)
			error = dump_check_list(check, list->third);
		if (error == 0)
			error = dump_check_list(check, list->fourth);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Reads one function's source text again and compares the trees. */
static int
dump_check_function(
	struct dump_check *check,
	const struct js_node *node)
{
	struct js_program again;
	struct js_syntax_error error;
	struct wb_buffer before;
	struct wb_buffer after;
	const char *left;
	const char *right;
	uint32_t line;
	uint32_t column;
	size_t at;
	int status;

	/* A function that has no source text of its own (made by the compiler) is not read again. */
	if (node->end <= node->offset || node->end > check->length)
		return 0;
	check->total++;

	/* Its text parsed again where it started. */
	dump_check_place(check, node->offset, &line, &column);
	status = js_parse_lazy(check->source + node->offset, node->end - node->offset, node->offset, line, column,
		js_function_context(node), &again, &error);
	if (status == ENOMEM)
		return ENOMEM;
	if (status != 0) {
		check->bad++;
		return wb_buffer_printf(check->out, "mismatch @%u-%u ctx=0x%x: %u:%u: %s\n", (unsigned)node->offset, (unsigned)node->end,
			(unsigned)js_function_context(node), error.line, error.column, error.message);
	}

	/* Whether it is marked likely called at once depends on what is around it, not on its text. */
	again.root->flags &= ~JS_FLAG_EAGER;
	again.root->flags |= node->flags & JS_FLAG_EAGER;

	/* Both trees as text. */
	wb_buffer_init(&before);
	wb_buffer_init(&after);
	status = js_dump_positions(node, &before);
	if (status == 0)
		status = js_dump_positions(again.root, &after);
	if (status == 0 && (before.length != after.length || memcmp(wb_buffer_string(&before), wb_buffer_string(&after), before.length) != 0)) {
		/* The first line where they differ. */
		check->bad++;
		left = wb_buffer_string(&before);
		right = wb_buffer_string(&after);
		at = 0;
		while (at < before.length && at < after.length && left[at] == right[at])
			at++;
		while (at > 0 && left[at - 1U] != '\n')
			at--;
		status = wb_buffer_printf(check->out, "mismatch @%u-%u ctx=0x%x: first difference at byte %zu\n", (unsigned)node->offset,
			(unsigned)node->end, (unsigned)js_function_context(node), at);
		if (status == 0)
			status = wb_buffer_printf(check->out, "  whole: %.*s", (int)(strcspn(left + at, "\n") + 1U), left + at);
		if (status == 0)
			status = wb_buffer_printf(check->out, "  again: %.*s", (int)(strcspn(right + at, "\n") + 1U), right + at);
	}
	wb_buffer_release(&before);
	wb_buffer_release(&after);
	js_program_release(&again);
	return status;
}

/* Writes a node on its line and its children below it. */
static int
dump_node(
	const struct js_node *node,
	int depth,
	int positions,
	struct wb_buffer *out)
{
	const struct dump_flag *flag;
	int level;
	int error;

	/* Too deep a tree is cut short. */
	if (depth > DUMP_DEPTH_MAX)
		return 0;

	/* The indentation and the kind. */
	error = 0;
	for (level = 0; error == 0 && level < depth; level++)
		error = wb_buffer_append_string(out, "  ");
	if (error == 0)
		error = wb_buffer_append_string(out, js_node_kind_name(node->kind));

	/* The operator: a property's kind, or a punctuator's spelling. */
	if (error == 0 && (node->kind == JS_NODE_PROPERTY || node->kind == JS_NODE_METHOD) && node->op >= 0 && node->op <= JS_PROPERTY_CONSTRUCTOR)
		error = wb_buffer_printf(out, " %s", dump_property_kinds[node->op]);
	if (error == 0 && node->kind != JS_NODE_PROPERTY && node->kind != JS_NODE_METHOD && node->op > 0 && node->op < JS_PUNCTUATORS)
		error = wb_buffer_printf(out, " %s", dump_operators[node->op]);

	/* The flags. */
	for (flag = dump_flags; error == 0 && flag->name != NULL; flag++) {
		if ((node->flags & flag->flag) != 0U)
			error = wb_buffer_printf(out, " %s", flag->name);
	}

	/* A number's value; a text in quotes; a raw text (a regular expression's flags) after it. */
	if (error == 0 && node->kind == JS_NODE_NUMBER)
		error = wb_buffer_printf(out, " %.17g", node->number);
	if (error == 0 && node->text != NULL && node->kind != JS_NODE_NUMBER) {
		error = wb_buffer_append_string(out, " \"");
		if (error == 0)
			error = dump_text(node->text, node->text_length, out);
		if (error == 0)
			error = wb_buffer_append_string(out, "\"");
	}

	/* A regular expression's flags after its pattern. */
	if (error == 0 && node->raw != NULL && node->kind == JS_NODE_REGEXP) {
		error = wb_buffer_append_string(out, " /");
		if (error == 0)
			error = dump_text(node->raw, node->raw_length, out);
	}

	/* Where the node is, and what a function's node kept. */
	if (error == 0 && positions) {
		error = wb_buffer_printf(out, " @%u-%u %u:%u", (unsigned)node->offset, (unsigned)node->end,
			(unsigned)node->line, (unsigned)node->column);
		if (error == 0 && (node->kind == JS_NODE_FUNCTION || node->kind == JS_NODE_FUNCTION_DECLARATION))
			error = wb_buffer_printf(out, " ctx=0x%x", (unsigned)js_function_context(node));
		if (error == 0 && (node->flags & JS_FLAG_EAGER) != 0U)
			error = wb_buffer_append_string(out, " eager");
	}

	/* The line's end. */
	if (error == 0)
		error = wb_buffer_append_string(out, "\n");

	/* The children, each a list. */
	if (error == 0 && node->first != NULL)
		error = dump_list(node->first, depth + 1, positions, out);
	if (error == 0 && node->second != NULL)
		error = dump_list(node->second, depth + 1, positions, out);
	if (error == 0 && node->third != NULL)
		error = dump_list(node->third, depth + 1, positions, out);
	if (error == 0 && node->fourth != NULL)
		error = dump_list(node->fourth, depth + 1, positions, out);

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the node is written. */
	return 0;
}

/* Writes each node of a list. */
static int
dump_list(
	const struct js_node *list,
	int depth,
	int positions,
	struct wb_buffer *out)
{
	int error;

	/* Each member in order. */
	for (; list != NULL; list = list->next) {
		error = dump_node(list, depth, positions, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the list is written. */
	return 0;
}

/* Writes a text as UTF-8, with quotes, backslashes and line breaks escaped. */
static int
dump_text(
	const uint16_t *text,
	size_t length,
	struct wb_buffer *out)
{
	size_t index;
	int error;

	/* Each unit: the escapes, the rest as UTF-8. */
	error = 0;
	for (index = 0; error == 0 && index < length; index++) {
		if (text[index] == '"' || text[index] == '\\')
			error = wb_buffer_printf(out, "\\%c", (char)text[index]);
		else if (text[index] == '\n')
			error = wb_buffer_append_string(out, "\\n");
		else if (text[index] < 0x20U)
			error = wb_buffer_printf(out, "\\x%02x", (unsigned)text[index]);
		else
			error = wb_units_to_utf8(&text[index], 1, out);
	}

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the text is written. */
	return 0;
}

/* The size of the stack of the open template substitutions the token dump follows. */
#define DUMP_TEMPLATES_MAX	64U

static int dump_token(const struct js_token *token, struct wb_buffer *out);
static int dump_units(const char *label, const uint16_t *text, size_t length, struct wb_buffer *out);
static int dump_regexp_allowed(const struct js_token *token, int started);

/*
 * Reads a source into tokens and writes each as a line with every field of
 * the token (where it starts and ends, its line and column, its flags, its
 * word, its text and raw units in hexadecimal, its number).  Where a / may
 * start a regular expression is guessed from the token before; the guess
 * matters only in that it is the same for every run.  A syntax error ends
 * the list after the tokens before it.
 *
 * Returns 0, EINVAL with *error describing the syntax error, or ENOMEM.
 */
int
js_dump_tokens(
	const uint16_t *source,
	size_t length,
	unsigned how,
	struct wb_buffer *out,
	struct js_syntax_error *error)
{
	struct wb_arena arena;
	struct js_parser *parser;
	struct js_token *token;
	unsigned depth[DUMP_TEMPLATES_MAX];
	unsigned open;
	int started;
	int status;
	int allowed;
	int jumped;

	/* The parser the lexer reports its errors to, in an arena. */
	memset(error, 0, sizeof(*error));
	wb_arena_init(&arena, 64U * 1024U);
	parser = wb_arena_zalloc(&arena, sizeof(*parser));
	if (parser == NULL) {
		wb_arena_release(&arena);
		return ENOMEM;
	}
	parser->arena = &arena;
	parser->error = error;
	if ((how & JS_PARSE_MODULE) != 0U)
		parser->module = 1;
	js_lexer_init(&parser->lexer, parser, source, length, parser->module);

	/* A syntax error comes back here. */
	jumped = setjmp(parser->failure);
	if (jumped) {
		js_lexer_release(&parser->lexer);
		wb_arena_release(&arena);
		return EINVAL;
	}

	/* Each token to the end. */
	token = &parser->lexer.token;
	started = 0;
	open = 0;
	status = 0;
	for (;;) {
		/* The next token. */
		allowed = dump_regexp_allowed(token, started);
		js_lexer_next(&parser->lexer, allowed);
		started = 1;
		status = dump_token(token, out);
		if (status != 0 || token->kind == JS_TOKEN_END)
			break;

		/* A template part with a substitution to come opens one; its } is read as the next part. */
		if (token->kind == JS_TOKEN_TEMPLATE && !token->template_tail && open < DUMP_TEMPLATES_MAX)
			depth[open++] = 0;
		if (token->kind == JS_TOKEN_PUNCTUATOR && token->punctuator == JS_P_LBRACE && open > 0)
			depth[open - 1U]++;
		if (token->kind == JS_TOKEN_PUNCTUATOR && token->punctuator == JS_P_RBRACE && open > 0) {
			if (depth[open - 1U] > 0) {
				depth[open - 1U]--;
			} else {
				js_lexer_template_continue(&parser->lexer);
				status = dump_token(token, out);
				if (status != 0)
					break;
				if (token->template_tail)
					open--;
			}
		}
	}

	/* The lexer and the arena are no longer needed. */
	js_lexer_release(&parser->lexer);
	wb_arena_release(&arena);
	return status;
}

/* Guesses whether a / after a token starts a regular expression. */
static int
dump_regexp_allowed(
	const struct js_token *token,
	int started)
{
	/* The start of the source. */
	if (!started)
		return 1;

	/* After a value, a / divides; after an operator, it starts an expression. */
	if (token->kind == JS_TOKEN_PUNCTUATOR) {
		if (token->punctuator == JS_P_RPAREN || token->punctuator == JS_P_RBRACKET || token->punctuator == JS_P_RBRACE)
			return 0;
		if (token->punctuator == JS_P_INCREMENT || token->punctuator == JS_P_DECREMENT)
			return 0;
		return 1;
	}

	/* The words that are followed by an expression. */
	if (token->kind == JS_TOKEN_IDENTIFIER) {
		switch (token->keyword) {
		case JS_W_RETURN:
		case JS_W_TYPEOF:
		case JS_W_INSTANCEOF:
		case JS_W_IN:
		case JS_W_OF:
		case JS_W_NEW:
		case JS_W_DELETE:
		case JS_W_VOID:
		case JS_W_THROW:
		case JS_W_CASE:
		case JS_W_DO:
		case JS_W_ELSE:
		case JS_W_YIELD:
		case JS_W_AWAIT:
			return 1;
		default:
			return 0;
		}
	}

	/* A literal is a value. */
	return 0;
}

/* Writes a token's fields as one line. */
static int
dump_token(
	const struct js_token *token,
	struct wb_buffer *out)
{
	int error;

	/* The numbers. */
	error = wb_buffer_printf(out, "kind=%d punct=%d word=%d kw=%d start=%u end=%u line=%u col=%u nl=%d esc=%d oct=%d tail=%d inv=%d num=%.17g",
		token->kind, token->punctuator, token->word, token->keyword, (unsigned)token->start, (unsigned)token->end,
		(unsigned)token->line, (unsigned)token->column, token->newline_before, token->escaped, token->legacy_octal,
		token->template_tail, token->invalid_cooked, token->number);

	/* The texts. */
	if (error == 0)
		error = dump_units(" text", token->text, token->text_length, out);
	if (error == 0)
		error = dump_units(" raw", token->raw, token->raw_length, out);
	if (error == 0)
		error = wb_buffer_append_string(out, "\n");
	return error;
}

/* Writes a text's units in hexadecimal (and nothing but the length for no text). */
static int
dump_units(
	const char *label,
	const uint16_t *text,
	size_t length,
	struct wb_buffer *out)
{
	size_t index;
	int error;

	/* The label and the length, then each unit. */
	error = wb_buffer_printf(out, "%s=%zu:", label, length);
	if (text == NULL && error == 0)
		error = wb_buffer_append_string(out, "-");
	for (index = 0; error == 0 && text != NULL && index < length; index++)
		error = wb_buffer_printf(out, "%04x", (unsigned)text[index]);
	return error;
}
