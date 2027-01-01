/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The JavaScript parser's entry and its shared parts: the program, the
 * directive prologue, the tokens as the grammar reads them (a / is read
 * as division and read again as a regular expression where an expression
 * starts), automatic semicolon insertion, nodes and errors.
 *
 * A syntax error ends the parse at once: js_fail records it and jumps back
 * to js_parse (setjmp and longjmp), since every level of the recursive
 * descent would otherwise have to check.  Everything the parse made lives
 * in the arena, so nothing leaks by the jump.
 */

#include "js/internal.h"
#include "js/lazy.h"
#include "base/stats.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The deepest nesting of expressions and statements parsed (deeper is an error, not a crash). */
#define PARSER_DEPTH_MAX	1000U

/* How many stack checks (about one for each operand) a parse that may be stopped goes on between two times it asks. */
#define PARSER_STOP_STEPS	2048U

/* The size of the first blocks of a program's arena; those of a large tree grow. */
#define PARSER_ARENA_BLOCK	(64U * 1024U)

static struct js_node *parser_program(struct js_parser *parser);
static void parser_fail_deep(struct js_parser *parser);
static void parser_check_stop(struct js_parser *parser);
static int parser_run(const uint16_t *source, size_t length, unsigned how, uint32_t line, uint32_t column, int (*stop)(void *context), void *stop_context, struct js_program *program, struct js_syntax_error *error);
static int parser_run_lazy(const uint16_t *units, size_t length, uint32_t origin, uint32_t line, uint32_t column, uint32_t state, struct js_program *program, struct js_syntax_error *error);
static struct js_node *parser_lazy_nameless(struct js_parser *parser, uint32_t line, uint32_t column);

/*
 * Parses a script (or a module, with JS_PARSE_MODULE) into a tree.
 * Returns 0, EINVAL with *error describing the syntax error, or ENOMEM
 * (memory that ran out is never reported as a syntax error).
 * The time and the size of every parse are counted.
 */
int
js_parse(
	const uint16_t *source,
	size_t length,
	unsigned how,
	struct js_program *program,
	struct js_syntax_error *error)
{
	int status;

	/* A source of its own starts on line 1, in column 1. */
	status = js_parse_at(source, length, how, 1U, 1U, program, error);
	return status;
}

/*
 * Parses a script as js_parse does, for a source whose first character is
 * on line and in column (1-based) of a document that holds it, as an
 * inline script's text is in its page: the places of the tree, of the
 * code made from it and of a syntax error are the document's.
 */
int
js_parse_at(
	const uint16_t *source,
	size_t length,
	unsigned how,
	uint32_t line,
	uint32_t column,
	struct js_program *program,
	struct js_syntax_error *error)
{
	int64_t started;
	int status;

	/* Parses, and counts what it took (the source's size in bytes of its UTF-16 units). */
	started = wb_stats_now_us();
	status = parser_run(source, length, how, line, column, NULL, NULL, program, error);
	wb_stats_add(WB_STAT_JS_PARSE_US, wb_stats_now_us() - started);
	wb_stats_add(WB_STAT_JS_PARSE_BYTES, (int64_t)length * 2);

	/* The tree, until the program is released (a failed parse left none). */
	js_program_count(program);

	/* Succeeded or not: the parse's own result. */
	return status;
}

/*
 * Parses a script as js_parse does, and asks stop now and then (with
 * stop_context) whether the tree is still wanted: once it returns non-zero
 * the parse ends.  Returns as js_parse does, or ECANCELED for a parse that
 * was stopped.
 */
int
js_parse_until(
	const uint16_t *source,
	size_t length,
	unsigned how,
	int (*stop)(void *context),
	void *stop_context,
	struct js_program *program,
	struct js_syntax_error *error)
{
	int64_t started;
	int status;

	/* Parses, and counts what it took, a parse that was stopped too. */
	started = wb_stats_now_us();
	status = parser_run(source, length, how, 1U, 1U, stop, stop_context, program, error);
	wb_stats_add(WB_STAT_JS_PARSE_US, wb_stats_now_us() - started);
	wb_stats_add(WB_STAT_JS_PARSE_BYTES, (int64_t)length * 2);

	/* The tree, until the program is released (a failed parse left none). */
	js_program_count(program);

	/* Succeeded or not: the parse's own result. */
	return status;
}

/* Parses a source into a program (js_parse without the counting). */
static int
parser_run(
	const uint16_t *source,
	size_t length,
	unsigned how,
	uint32_t line,
	uint32_t column,
	int (*stop)(void *context),
	void *stop_context,
	struct js_program *program,
	struct js_syntax_error *error)
{
	struct js_parser *parser;
	int stopped;
	int restart;
	int jumped;
	int lazy_mode;
	int status;

	/* An empty tree and no error yet. */
	memset(program, 0, sizeof(*program));
	memset(error, 0, sizeof(*error));
	wb_arena_init_growing(&program->arena, PARSER_ARENA_BLOCK);

	/* The parser lives in the arena too (its jump buffer must outlive setjmp's frame). */
	parser = wb_arena_zalloc(&program->arena, sizeof(*parser));
	if (parser == NULL) {
		wb_arena_release(&program->arena);
		return ENOMEM;
	}

	/* Its arena and error, and whether the source is a module. */
	parser->arena = &program->arena;
	parser->error = error;
	parser->stack_start = PORTABLE_FRAME_ADDRESS();
	parser->stop = stop;
	parser->stop_context = stop_context;
	program->scoped = (how & JS_PARSE_SCOPED) != 0U;
	program->browser = (how & JS_PARSE_NO_SOURCE) != 0U;
	program->builtin = program->browser && (how & JS_PARSE_BUILTIN) != 0U;
	if ((how & JS_PARSE_NO_SOURCE) == 0U) {
		program->source = source;
		program->source_length = length;
	}
	parser->module = 0;
	if ((how & JS_PARSE_MODULE) != 0U)
		parser->module = 1;

	/* The bodies of functions are given back only where js_compile makes stubs: in a script with its source, while stubs are made at all. */
	lazy_mode = js_lazy_mode();
	if ((how & JS_PARSE_OUTLINE) != 0U && lazy_mode != JS_LAZY_MODE_OFF && program->source != NULL && !program->scoped && !parser->module)
		parser->outline = 1;

	/* Modules and strict scripts are strict code; a module is async at its top (await is a keyword). */
	parser->context.strict = 0;
	if ((how & (JS_PARSE_STRICT | JS_PARSE_MODULE)) != 0U)
		parser->context.strict = 1;
	if (parser->module)
		parser->context.in_async = 1;
	if ((how & JS_PARSE_NEW_TARGET) != 0U)
		parser->context.new_target = 1;
	if ((how & JS_PARSE_SUPER) != 0U)
		parser->context.super_property = 1;
	if ((how & JS_PARSE_SUPER_CALL) != 0U)
		parser->context.super_call = 1;
	if ((how & JS_PARSE_NO_ARGUMENTS) != 0U)
		parser->context.no_arguments = 1;

	/* The lexer, before the jump point (its buffers are freed on both ways out). */
	js_lexer_init(&parser->lexer, parser, source, length, parser->module, line, column);

	/* A syntax error, or memory that ran out, comes back here. */
	jumped = setjmp(parser->failure);
	if (jumped) {
		stopped = parser->stopped;
		restart = parser->restart;
		js_lexer_release(&parser->lexer);
		wb_arena_release(&program->arena);
		memset(&program->arena, 0, sizeof(program->arena));

		/* A script whose functions are no stubs after all is parsed again with every body (js_outline_stop). */
		if (restart) {
			status = parser_run(source, length, how & ~JS_PARSE_OUTLINE, line, column, stop, stop_context, program, error);
			return status;
		}

		/* Stopped, out of memory, or a syntax error. */
		if (stopped)
			return ECANCELED;
		if (error->out_of_memory)
			return ENOMEM;
		return EINVAL;
	}

	/* The first token (where an expression may start), then the program. */
	js_lexer_next(&parser->lexer, 1);
	program->root = parser_program(parser);
	if (parser->top_await)
		program->root->flags |= JS_FLAG_ASYNC;
	js_lexer_release(&parser->lexer);

	/* Succeeded: the tree. */
	return 0;
}

/*
 * Parses the source text of one function again by itself: units are that
 * text (the part of the whole source from origin on, length units), which
 * starts on a line and in a column of the whole source, and state is what
 * the function's node kept of where it was parsed (js_function_context);
 * line and column are where that text starts in the whole source
 * (js_function_start_line and js_function_start_column).  The program's
 * root is the function's node, with the positions it had in the whole
 * source.  Returns 0, EINVAL with *error (the text is not that function,
 * or has a syntax error) or ENOMEM.
 *
 * Only program->root is made: the whole source is not in the program
 * (source and source_length stay 0); the caller keeps it.  The time and
 * the bytes are counted apart from the whole parse's.
 */
int
js_parse_lazy(
	const uint16_t *units,
	size_t length,
	uint32_t origin,
	uint32_t line,
	uint32_t column,
	uint32_t state,
	struct js_program *program,
	struct js_syntax_error *error)
{
	int64_t started;
	int status;

	/* Parses, and counts what it took. */
	started = wb_stats_now_us();
	status = parser_run_lazy(units, length, origin, line, column, state, program, error);
	wb_stats_add(WB_STAT_JS_REPARSE_US, wb_stats_now_us() - started);
	wb_stats_add(WB_STAT_JS_REPARSE_BYTES, (int64_t)length * 2);

	/* The tree, until the program is released (a failed parse left none). */
	js_program_count(program);

	/* Succeeded or not: the parse's own result. */
	return status;
}

/*
 * Parses a source that must be one function expression and nothing after it,
 * as the Function constructors require when checking parameters and body.
 * Returns 0, EINVAL with *error describing the syntax error, or ENOMEM.
 */
int
js_parse_function_expression(
	const uint16_t *source,
	size_t length,
	struct js_program *program,
	struct js_syntax_error *error)
{
	struct js_parser *parser;
	struct js_node *root;
	int jumped;

	/* An empty tree and no error yet. */
	memset(program, 0, sizeof(*program));
	memset(error, 0, sizeof(*error));
	wb_arena_init_growing(&program->arena, PARSER_ARENA_BLOCK);

	/* The parser lives in the arena so its jump buffer outlives setjmp's frame. */
	parser = wb_arena_zalloc(&program->arena, sizeof(*parser));
	if (parser == NULL) {
		wb_arena_release(&program->arena);
		return ENOMEM;
	}

	/* Initializes the parser for a standalone non-strict script expression. */
	parser->arena = &program->arena;
	parser->error = error;
	parser->stack_start = PORTABLE_FRAME_ADDRESS();
	program->source = source;
	program->source_length = length;

	/* Initializes the lexer before the jump point so it is released on every exit. */
	js_lexer_init(&parser->lexer, parser, source, length, 0, 1U, 1U);

	/* A syntax error, or memory that ran out, comes back here. */
	jumped = setjmp(parser->failure);
	if (jumped) {
		js_lexer_release(&parser->lexer);
		wb_arena_release(&program->arena);
		memset(&program->arena, 0, sizeof(program->arena));
		if (error->out_of_memory)
			return ENOMEM;
		return EINVAL;
	}

	/* Reads the first token where an expression may start, then parses one assignment expression. */
	js_lexer_next(&parser->lexer, 1);
	root = js_parse_assignment(parser);

	/* The source must be a single non-arrow function expression with nothing after it. */
	if (root == NULL || root->kind != JS_NODE_FUNCTION || (root->flags & JS_FLAG_ARROW) != 0U)
		js_fail(parser, "expected a function expression");
	if (parser->lexer.token.kind != JS_TOKEN_END)
		js_fail(parser, "unexpected token after function expression");

	/* Releases the lexer and publishes the parsed function node. */
	js_lexer_release(&parser->lexer);
	program->root = root;

	/* Succeeded: one complete function expression. */
	return 0;
}

/* Parses the declaration of an exported default function, which may have no name: its prefix (async, function and *) and the function. */
static struct js_node *
parser_lazy_nameless(
	struct js_parser *parser,
	uint32_t line,
	uint32_t column)
{
	struct js_node *function;
	uint32_t flags;
	uint32_t start;

	/* async, function, and *, as stmt_function_declaration reads them. */
	start = parser->lexer.token.start;
	flags = 0;
	if (parser->lexer.token.keyword == JS_W_ASYNC) {
		flags |= JS_FLAG_ASYNC;
		js_next(parser);
	}
	if (parser->lexer.token.keyword != JS_W_FUNCTION)
		js_fail(parser, "not a function's source text");
	js_next(parser);
	if (parser->lexer.token.punctuator == JS_P_STAR) {
		js_next(parser);
		flags |= JS_FLAG_GENERATOR;
	}

	/* The function, with no name needed; with none, it is named as the export names it. */
	function = js_parse_function(parser, flags, 1, 1, start, line, column);
	js_name_default_export(function);
	return function;
}

/* Parses a function's source text again (js_parse_lazy without the counting). */
static int
parser_run_lazy(
	const uint16_t *units,
	size_t length,
	uint32_t origin,
	uint32_t line,
	uint32_t column,
	uint32_t state,
	struct js_program *program,
	struct js_syntax_error *error)
{
	struct js_parser *parser;
	struct js_node *root;
	struct js_node *node;
	uint32_t form;
	int constructors;
	int jumped;

	/* An empty tree and no error yet. */
	memset(program, 0, sizeof(*program));
	memset(error, 0, sizeof(*error));
	wb_arena_init_growing(&program->arena, PARSER_ARENA_BLOCK);

	/* The parser lives in the arena too. */
	parser = wb_arena_zalloc(&program->arena, sizeof(*parser));
	if (parser == NULL) {
		wb_arena_release(&program->arena);
		return ENOMEM;
	}
	parser->arena = &program->arena;
	parser->error = error;
	parser->stack_start = PORTABLE_FRAME_ADDRESS();

	/* The context the function was parsed in, and the lexer at its first unit. */
	js_context_restore(parser, state);
	form = state & JS_LAZY_FORM_MASK;
	parser->derived = (state & JS_LAZY_DERIVED) != 0U;
	js_lexer_init_at(&parser->lexer, parser, units, length, parser->module, origin, line, column);

	/* A syntax error, or memory that ran out, comes back here. */
	jumped = setjmp(parser->failure);
	if (jumped) {
		js_lexer_release(&parser->lexer);
		wb_arena_release(&program->arena);
		memset(&program->arena, 0, sizeof(program->arena));
		if (error->out_of_memory)
			return ENOMEM;
		return EINVAL;
	}

	/* The first token (where an expression may start), then the construct the function is in. */
	js_lexer_next(&parser->lexer, 1);
	root = NULL;
	constructors = 0;
	if (form == JS_LAZY_FORM_FUNCTION && (state & JS_LAZY_DECLARATION) != 0U && (state & JS_LAZY_NAME_OPTIONAL) != 0U) {
		root = parser_lazy_nameless(parser, line, column);
	} else if (form == JS_LAZY_FORM_FUNCTION && (state & JS_LAZY_DECLARATION) != 0U) {
		root = js_parse_statement_list_item(parser);
	} else if (form == JS_LAZY_FORM_FUNCTION || form == JS_LAZY_FORM_ARROW) {
		root = js_parse_assignment(parser);
	} else if (form == JS_LAZY_FORM_METHOD) {
		node = js_parse_property_definition(parser);
		root = node->second;
	} else if (form == JS_LAZY_FORM_CLASS_METHOD) {
		node = js_parse_class_element(parser, &constructors, (state & JS_LAZY_STATIC) != 0U);
		root = NULL;
		if (node->kind == JS_NODE_METHOD)
			root = node->second;
	} else {
		js_fail(parser, "not a function's source text");
	}

	/* It must be one function that is all of the text. */
	if (root == NULL || (root->kind != JS_NODE_FUNCTION && root->kind != JS_NODE_FUNCTION_DECLARATION))
		js_fail(parser, "not a function's source text");
	if (root->offset != origin || root->end != origin + (uint32_t)length || parser->lexer.token.kind != JS_TOKEN_END)
		js_fail(parser, "not a function's source text");
	js_lexer_release(&parser->lexer);

	/* Succeeded: the function. */
	program->root = root;
	return 0;
}

/*
 * Packs the parser's context and whether it parses a module into the bits
 * of JS_LAZY_*.
 */
uint32_t
js_context_state(
	const struct js_parser *parser)
{
	const struct js_context *context;
	uint32_t state;

	/* Each of the context's flags is a bit. */
	context = &parser->context;
	state = 0;
	if (parser->module)
		state |= JS_LAZY_MODULE;
	if (context->in_function)
		state |= JS_LAZY_IN_FUNCTION;
	if (context->in_generator)
		state |= JS_LAZY_IN_GENERATOR;
	if (context->in_async)
		state |= JS_LAZY_IN_ASYNC;
	if (context->in_class_field)
		state |= JS_LAZY_IN_CLASS_FIELD;
	if (context->in_static_block)
		state |= JS_LAZY_IN_STATIC_BLOCK;
	if (context->no_arguments)
		state |= JS_LAZY_NO_ARGUMENTS;
	if (context->strict)
		state |= JS_LAZY_STRICT;
	if (context->super_call)
		state |= JS_LAZY_SUPER_CALL;
	if (context->super_property)
		state |= JS_LAZY_SUPER_PROPERTY;
	if (context->new_target)
		state |= JS_LAZY_NEW_TARGET;
	if (context->in_iteration)
		state |= JS_LAZY_IN_ITERATION;
	if (context->in_switch)
		state |= JS_LAZY_IN_SWITCH;

	/* The bits. */
	return state;
}

/*
 * Sets the parser's context (with no labels) and whether it parses a module
 * from the bits of JS_LAZY_*.
 */
void
js_context_restore(
	struct js_parser *parser,
	uint32_t state)
{
	struct js_context *context;

	/* Each bit is one of the context's flags. */
	context = &parser->context;
	memset(context, 0, sizeof(*context));
	parser->module = (state & JS_LAZY_MODULE) != 0U;
	context->in_function = (state & JS_LAZY_IN_FUNCTION) != 0U;
	context->in_generator = (state & JS_LAZY_IN_GENERATOR) != 0U;
	context->in_async = (state & JS_LAZY_IN_ASYNC) != 0U;
	context->in_class_field = (state & JS_LAZY_IN_CLASS_FIELD) != 0U;
	context->in_static_block = (state & JS_LAZY_IN_STATIC_BLOCK) != 0U;
	context->no_arguments = (state & JS_LAZY_NO_ARGUMENTS) != 0U;
	context->strict = (state & JS_LAZY_STRICT) != 0U;
	context->super_call = (state & JS_LAZY_SUPER_CALL) != 0U;
	context->super_property = (state & JS_LAZY_SUPER_PROPERTY) != 0U;
	context->new_target = (state & JS_LAZY_NEW_TARGET) != 0U;
	context->in_iteration = (state & JS_LAZY_IN_ITERATION) != 0U;
	context->in_switch = (state & JS_LAZY_IN_SWITCH) != 0U;
}

/*
 * Counts the bytes a program's arena holds now among the memory of the
 * process, in place of those counted for it before.
 */
void
js_program_count(
	struct js_program *program)
{
	size_t bytes;

	/* The difference to what was counted last. */
	bytes = wb_arena_bytes(&program->arena);
	wb_stats_memory_add(WB_MEMORY_SCRIPT, (int64_t)bytes - (int64_t)program->counted);
	program->counted = bytes;
}

/*
 * Frees a program's tree.
 */
void
js_program_release(
	struct js_program *program)
{
	/* Every node and string is in the arena. */
	wb_arena_release(&program->arena);
	js_program_count(program);
	memset(program, 0, sizeof(*program));
}

/*
 * Fails the parse at the current token with a message.
 */
void
js_fail(
	struct js_parser *parser,
	const char *message)
{
	/* The token's place. */
	js_fail_at(parser, parser->lexer.token.line, parser->lexer.token.column, message);
}

/*
 * Fails the parse at a place with a message.
 */
void
js_fail_at(
	struct js_parser *parser,
	uint32_t line,
	uint32_t column,
	const char *message)
{
	/* The error, then back to js_parse. */
	parser->error->line = line;
	parser->error->column = column;
	snprintf(parser->error->message, sizeof(parser->error->message), "%s", message);
	longjmp(parser->failure, 1);
}

/*
 * Fails the parse for want of memory: the parse's entry returns ENOMEM,
 * not a syntax error.
 */
void
js_fail_out_of_memory(
	struct js_parser *parser)
{
	/* The token's place, and the mark that tells the entry which failure this is. */
	parser->error->line = parser->lexer.token.line;
	parser->error->column = parser->lexer.token.column;
	parser->error->out_of_memory = 1;
	snprintf(parser->error->message, sizeof(parser->error->message), "out of memory");
	longjmp(parser->failure, 1);
}

/*
 * Tells whether an export node wraps a declaration of this module (a
 * variable, function or class declaration, or a default export of a
 * function or class), not specifiers or a re-export.
 */
int
js_export_is_declaration(
	const struct js_node *node)
{
	/* A re-export or specifiers are not. */
	if ((node->flags & JS_FLAG_ALL) != 0U || node->second != NULL)
		return 0;
	if (node->first == NULL || node->first->kind == JS_NODE_EXPORT_SPECIFIER)
		return 0;

	/* A default export of a function or class needs a name. */
	if ((node->flags & JS_FLAG_DEFAULT) != 0U && node->first->text == NULL)
		return 0;
	return 1;
}

/*
 * Makes a node of a kind at the current token's place.
 */
struct js_node *
js_node_new(
	struct js_parser *parser,
	int kind)
{
	struct js_node *node;

	/* A zeroed node; running out of memory ends the parse. */
	node = wb_arena_zalloc(parser->arena, sizeof(*node));
	if (node == NULL)
		js_fail_out_of_memory(parser);
	node->kind = kind;
	node->offset = parser->lexer.token.start;
	node->line = parser->lexer.token.line;
	node->column = parser->lexer.token.column;

	/* Succeeded: the node. */
	return node;
}

/*
 * Copies bytes into the parse's arena.
 */
void *
js_arena_copy(
	struct js_parser *parser,
	const void *data,
	size_t size)
{
	void *copy;

	/* The copy (at least one byte, so an empty text has an address). */
	copy = wb_arena_alloc(parser->arena, size + 1U);
	if (copy == NULL)
		js_fail_out_of_memory(parser);
	if (size != 0)
		memcpy(copy, data, size);

	/* Succeeded: the copy. */
	return copy;
}

/*
 * Moves to the next token, reading a / as division.
 */
void
js_next(
	struct js_parser *parser)
{
	/* The next token. */
	js_lexer_next(&parser->lexer, 0);
}

/*
 * Reads the current token again as the start of an expression: a / or /=
 * there starts a regular expression.
 */
void
js_next_regexp(
	struct js_parser *parser)
{
	struct js_lexer *lexer;
	uint32_t previous_end;
	int newline_before;

	/* A token read as something else first is read again from its start (the token before stays the same). */
	lexer = &parser->lexer;
	if (lexer->token.kind == JS_TOKEN_PUNCTUATOR &&
	    (lexer->token.punctuator == JS_P_SLASH || lexer->token.punctuator == JS_P_SLASH_ASSIGN)) {
		newline_before = lexer->token.newline_before;
		previous_end = lexer->previous_end;
		lexer->position = lexer->token.start - lexer->origin;
		js_lexer_next(lexer, 1);
		lexer->token.newline_before = newline_before;
		lexer->previous_end = previous_end;
	}
}

/*
 * Tells whether the current token is a punctuator.
 */
int
js_is_punctuator(
	const struct js_parser *parser,
	int punctuator)
{
	/* The kind and the punctuator. */
	if (parser->lexer.token.kind != JS_TOKEN_PUNCTUATOR)
		return 0;
	if (parser->lexer.token.punctuator != punctuator)
		return 0;

	/* It is. */
	return 1;
}

/*
 * Tells whether the current token is an unescaped word.
 */
int
js_is_word(
	const struct js_parser *parser,
	const char *word)
{
	int same;

	/* The word, spelled without escapes. */
	same = js_token_is(&parser->lexer.token, word);

	/* Reports it. */
	return same;
}

/*
 * Requires a punctuator and moves past it.
 */
void
js_expect(
	struct js_parser *parser,
	int punctuator)
{
	int found;

	/* The punctuator must be there. */
	found = js_is_punctuator(parser, punctuator);
	if (!found)
		js_fail_unexpected(parser);

	/* Past it. */
	js_next(parser);
}

/*
 * Moves past a punctuator when it is there; reports whether it was.
 */
int
js_eat(
	struct js_parser *parser,
	int punctuator)
{
	int found;

	/* Only that punctuator. */
	found = js_is_punctuator(parser, punctuator);
	if (!found)
		return 0;

	/* Past it. */
	js_next(parser);
	return 1;
}

/*
 * Ends a statement: a semicolon, or one inserted before }, the end or a
 * line terminator (automatic semicolon insertion).
 */
void
js_semicolon(
	struct js_parser *parser)
{
	int eaten;

	/* A written semicolon. */
	eaten = js_eat(parser, JS_P_SEMICOLON);
	if (eaten)
		return;

	/* An inserted one. */
	if (parser->lexer.token.punctuator == JS_P_RBRACE || parser->lexer.token.kind == JS_TOKEN_END)
		return;
	if (parser->lexer.token.newline_before)
		return;

	/* Anything else cannot follow. */
	js_fail_unexpected(parser);
}

/*
 * Appends a node to a list kept by its first and last members.
 */
void
js_append(
	struct js_node **first,
	struct js_node **last,
	struct js_node *node)
{
	/* The first member, or after the last. */
	if (*first == NULL) {
		*first = node;
	} else {
		(*last)->next = node;
	}

	/* The node is the last now. */
	*last = node;
}

/*
 * Tells whether a text is an ASCII word.
 */
int
js_text_is(
	const uint16_t *text,
	size_t length,
	const char *word)
{
	size_t index;

	/* Every character, the word ending no sooner (most words differ at the first, and are passed over without being measured). */
	for (index = 0; index < length; index++) {
		if (word[index] == '\0' || text[index] != (uint16_t)(unsigned char)word[index])
			return 0;
	}

	/* Nor later. */
	if (word[length] != '\0')
		return 0;

	/* The same word. */
	return 1;
}

/*
 * Tells whether two texts are the same characters.
 */
int
js_text_equal(
	const uint16_t *left,
	size_t left_length,
	const uint16_t *right,
	size_t right_length)
{
	int differs;

	/* The lengths must agree. */
	if (left_length != right_length)
		return 0;

	/* Then the characters. */
	differs = memcmp(left, right, left_length * sizeof(uint16_t));
	if (differs != 0)
		return 0;

	/* The same text. */
	return 1;
}

/*
 * Counts one more level of nesting; too deep a source is an error, not a
 * stack overflow.
 */
void
js_enter(
	struct js_parser *parser)
{
	/* The limit by count. */
	parser->depth++;
	if (parser->depth > PARSER_DEPTH_MAX)
		parser_fail_deep(parser);

	/* The limit by the stack used, which a level may take much of. */
	js_check_stack(parser);
}

/*
 * Fails the parse when it has used the C stack it may use: for the
 * recursions that are not counted as nesting (a row of prefix operators).
 * Every statement and every operand of an expression passes here, so a parse
 * that may be stopped is asked about here too.
 */
void
js_check_stack(
	struct js_parser *parser)
{
	int deep;

	/* Measures from where the parse started. */
	deep = js_stack_is_deep(parser->stack_start);
	if (deep)
		parser_fail_deep(parser);

	/* A parse that may be stopped is asked about at every so many. */
	if (parser->stop != NULL) {
		parser->stop_steps++;
		if (parser->stop_steps >= PARSER_STOP_STEPS)
			parser_check_stop(parser);
	}
}

/* Ends the parse when what may stop it says so (js_parse_until); it is asked again after as many steps. */
static void
parser_check_stop(
	struct js_parser *parser)
{
	int stop;

	/* Asks. */
	parser->stop_steps = 0;
	stop = parser->stop(parser->stop_context);
	if (!stop)
		return;

	/* The entry tells a parse that was stopped from one that failed. */
	parser->stopped = 1;
	longjmp(parser->failure, 1);
}

/*
 * Counts one level of nesting less.
 */
void
js_leave(
	struct js_parser *parser)
{
	/* One level out. */
	parser->depth--;
}

/*
 * Stops giving back the bodies of functions: a with statement or a direct
 * eval was met, and the script that holds one makes no stubs.  When a body
 * was given back already, the parse starts again and keeps them all.
 */
void
js_outline_stop(
	struct js_parser *parser)
{
	/* Nothing more is given back. */
	parser->outline = 0;
	if (!parser->outlined)
		return;

	/* The parse starts again (parser_run). */
	parser->restart = 1;
	longjmp(parser->failure, 1);
}

/*
 * Reports the kind of error (VM_ERROR_*) a source that does not compile is
 * for the script.
 */
int
js_syntax_error_kind(
	const struct js_syntax_error *error)
{
	/* What is not supported yet is no fault of the source. */
	if (error->unsupported)
		return VM_ERROR_PLAIN;

	/* Too deep a nesting is a stack overflow. */
	if (error->too_deep)
		return VM_ERROR_RANGE;

	/* Anything else is wrong syntax. */
	return VM_ERROR_SYNTAX;
}

/* Fails the parse of a source that nests too deeply. */
static void
parser_fail_deep(
	struct js_parser *parser)
{
	/* The mark makes it a RangeError for the script rather than a SyntaxError. */
	parser->error->too_deep = 1;
	js_fail(parser, JS_TOO_DEEP_MESSAGE);
}

/* Parses the program: its directives (a "use strict" makes it strict), then its statements to the end. */
static struct js_node *
parser_program(
	struct js_parser *parser)
{
	struct js_node *program;

	/* The program node. */
	program = js_node_new(parser, JS_NODE_PROGRAM);

	/* The statements (or module items) to the end, the directive prologue among them. */
	program->first = js_parse_function_body(parser, NULL);

	/* The program's flags. */
	if (parser->context.strict)
		program->flags |= JS_FLAG_STRICT;
	if (parser->module)
		program->flags |= JS_FLAG_MODULE;

	/* Succeeded: the program. */
	return program;
}
