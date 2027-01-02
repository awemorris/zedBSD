/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the JavaScript parser, shared by the files of js/.
 */

#ifndef KEILAND_BROWSER_JS_INTERNAL_H
#define KEILAND_BROWSER_JS_INTERNAL_H

#include "js/js.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <setjmp.h>

/*
 * How much of the C stack one parse or one compile may use, from where it
 * starts: what is left of a script thread's stack (WB_SCRIPT_STACK_64,
 * WB_SCRIPT_STACK_32 where the address space is 32-bit) past what a script
 * may have used when it asks for one (vm_stack_check) holds it with room for
 * the collector.  It is counted from the start, so the same source is
 * refused or taken wherever it is compiled, on a parse thread too.
 */
#define JS_STACK_MOST_64	(2U * 1024U * 1024U)
#define JS_STACK_MOST_32	(768U * 1024U)

/* What a script is told when its source nests too deeply (a RangeError). */
#define JS_TOO_DEEP_MESSAGE	"Maximum call stack size exceeded"

/* The kinds of token. */
enum js_token_kind {
	JS_TOKEN_END,
	JS_TOKEN_IDENTIFIER,
	JS_TOKEN_PRIVATE_NAME,
	JS_TOKEN_NUMBER,
	JS_TOKEN_BIGINT,
	JS_TOKEN_STRING,
	JS_TOKEN_TEMPLATE,
	JS_TOKEN_REGEXP,
	JS_TOKEN_PUNCTUATOR
};

/* The punctuators, and the operators the tree's op fields name. */
enum js_punctuator {
	JS_P_NONE,
	JS_P_LBRACE, JS_P_RBRACE, JS_P_LPAREN, JS_P_RPAREN, JS_P_LBRACKET, JS_P_RBRACKET,
	JS_P_DOT, JS_P_ELLIPSIS, JS_P_SEMICOLON, JS_P_COMMA,
	JS_P_LT, JS_P_GT, JS_P_LE, JS_P_GE, JS_P_EQ, JS_P_NE, JS_P_STRICT_EQ, JS_P_STRICT_NE,
	JS_P_PLUS, JS_P_MINUS, JS_P_STAR, JS_P_SLASH, JS_P_PERCENT, JS_P_POWER,
	JS_P_INCREMENT, JS_P_DECREMENT,
	JS_P_SHL, JS_P_SAR, JS_P_SHR, JS_P_AMP, JS_P_BAR, JS_P_CARET,
	JS_P_NOT, JS_P_TILDE, JS_P_AND, JS_P_OR, JS_P_NULLISH,
	JS_P_QUESTION, JS_P_OPTIONAL, JS_P_COLON,
	JS_P_ASSIGN, JS_P_PLUS_ASSIGN, JS_P_MINUS_ASSIGN, JS_P_STAR_ASSIGN, JS_P_SLASH_ASSIGN, JS_P_PERCENT_ASSIGN,
	JS_P_POWER_ASSIGN, JS_P_SHL_ASSIGN, JS_P_SAR_ASSIGN, JS_P_SHR_ASSIGN, JS_P_AMP_ASSIGN, JS_P_BAR_ASSIGN,
	JS_P_CARET_ASSIGN, JS_P_AND_ASSIGN, JS_P_OR_ASSIGN, JS_P_NULLISH_ASSIGN,
	JS_P_ARROW,

	/* Operators that are words, for the tree's op fields. */
	JS_P_TYPEOF, JS_P_VOID, JS_P_DELETE, JS_P_IN, JS_P_INSTANCEOF,

	/* The declaration kinds of JS_NODE_VARIABLES. */
	JS_P_VAR, JS_P_LET, JS_P_CONST, JS_P_USING,

	JS_PUNCTUATORS
};

/*
 * The words the grammar and its early errors look for, found once by the
 * lexer (js_word_of) so the parser compares numbers.
 */
enum js_word {
	JS_W_NONE,
	JS_W_AS,
	JS_W_ASYNC,
	JS_W_AWAIT,
	JS_W_BREAK,
	JS_W_CASE,
	JS_W_CATCH,
	JS_W_CLASS,
	JS_W_CONST,
	JS_W_CONTINUE,
	JS_W_DEBUGGER,
	JS_W_DEFAULT,
	JS_W_DELETE,
	JS_W_DO,
	JS_W_ELSE,
	JS_W_EXPORT,
	JS_W_EXTENDS,
	JS_W_FALSE,
	JS_W_FINALLY,
	JS_W_FOR,
	JS_W_FROM,
	JS_W_FUNCTION,
	JS_W_GET,
	JS_W_IF,
	JS_W_IMPORT,
	JS_W_IN,
	JS_W_INSTANCEOF,
	JS_W_LET,
	JS_W_META,
	JS_W_NEW,
	JS_W_NULL,
	JS_W_OF,
	JS_W_RETURN,
	JS_W_SET,
	JS_W_STATIC,
	JS_W_SUPER,
	JS_W_SWITCH,
	JS_W_TARGET,
	JS_W_THIS,
	JS_W_THROW,
	JS_W_TRUE,
	JS_W_TRY,
	JS_W_TYPEOF,
	JS_W_VAR,
	JS_W_VOID,
	JS_W_WHILE,
	JS_W_WITH,
	JS_W_YIELD,
	JS_W_EVAL,
	JS_W_ARGUMENTS,
	JS_W_CONSTRUCTOR,
	JS_W_PROTOTYPE,
	JS_W_PROTO,
	JS_WORDS
};

/*
 * What a token has that strict code forbids (its legacy_octal): an octal
 * escape or an octal literal (01), or else \8 or \9 in a string or a
 * decimal literal with a leading zero (08).  A string with both kinds of
 * escape has the kind of its last one, as V8 tells it.
 */
#define JS_LEGACY_OCTAL		1
#define JS_LEGACY_DECIMAL	2

/*
 * One token: its kind, the punctuator it is, its place in the source,
 * whether a line terminator comes before it, and its value: the cooked
 * characters of an identifier, a string or a template part (and the raw
 * ones of a template part or a regular expression's flags), or a number.
 * word is the js_word its characters spell (identifiers and strings);
 * keyword is the same for an identifier written without escapes, the only
 * way a keyword is a keyword, and JS_W_NONE otherwise.
 */
struct js_token {
	int kind;
	int punctuator;
	int word;
	int keyword;
	uint32_t start;
	uint32_t end;
	uint32_t line;
	uint32_t column;
	int newline_before;
	int escaped;
	int legacy_octal;	/* JS_LEGACY_OCTAL or JS_LEGACY_DECIMAL, or 0 */
	int template_tail;
	int invalid_cooked;
	const char *invalid_escape;	/* what is wrong with a template part's first invalid escape */
	const uint16_t *text;
	size_t text_length;
	const uint16_t *raw;
	size_t raw_length;
	double number;
};

struct js_property;

/*
 * The lexer: the source, where it is, the line it is on and where that
 * line starts, the token just read, and whether the source is a module
 * (which forbids HTML-like comments).
 *
 * cooked and raw are the buffers a token's decoded characters are built
 * in before they are copied to the arena; they belong to the lexer (not
 * to a function that a syntax error could jump out of), survive a save
 * and restore of the rest, and are freed by js_parse.
 */
struct js_lexer {
	const uint16_t *source;
	uint32_t length;
	uint32_t position;
	uint32_t line;
	uint32_t line_start;
	/* Where the units begin in the whole source: the positions of the tokens are in it. */
	uint32_t origin;
	int module;
	int token_on_line;
	/* Where the token before the current one ends (the end of a construct just parsed). */
	uint32_t previous_end;
	struct js_token token;
	struct js_parser *parser;
	/* Cached Unicode ID_Start and ID_Continue tables for non-ASCII identifier characters. */
	const struct js_property *id_start;
	const struct js_property *id_continue;
	struct wb_units cooked;
	struct wb_units raw;
};

/*
 * What the parser knows of the function it is in: whether yield and await
 * are operators there, whether return is allowed, whether super calls and
 * super properties are, whether the body is strict.
 */
struct js_context {
	int in_function;
	int in_generator;
	int in_async;
	int in_class_field;
	int in_static_block;
	int in_parameters;
	int no_arguments;
	int strict;
	int super_call;
	int super_property;
	int new_target;
	int in_iteration;
	int in_switch;
	/* Position + 1 of the last yield/await expression or await identifier in this context (0: none), for arrow parameter checks. */
	uint32_t last_yield;
	uint32_t last_await;
	uint32_t last_await_ident;
	struct js_label *labels;
};

/*
 * A label in force: its name, whether it labels a loop, and the one
 * outside it.
 */
struct js_label {
	const uint16_t *name;
	size_t length;
	int loop;
	struct js_label *outer;
};

/*
 * The parser: the lexer, the program's arena, the context of the function
 * being parsed, and where to go on a syntax error (the parse unwinds to
 * js_parse with longjmp, since every level would otherwise check).
 *
 * no_in forbids the in operator (a for statement's head).  The cover
 * fields remember the first `{ a = 1 }` shorthand seen in an object
 * literal that is not yet known to be a pattern: it is an error unless the
 * literal becomes the target of an assignment or an arrow's parameters.
 * arrow_start is where an arrow function may begin (the start of the
 * assignment expression being parsed).  derived says the class being
 * parsed has a heritage, so its constructor may call super.
 */
struct js_parser {
	struct js_lexer lexer;
	/* Where the C stack was when the parse started (js_stack_is_deep). */
	const void *stack_start;
	struct wb_arena *arena;
	struct js_context context;
	struct js_syntax_error *error;
	jmp_buf failure;
	int module;
	/* A module's top level awaits (its program runs as an async function). */
	int top_await;
	int no_in;
	int cover_pending;
	uint32_t cover_line;
	uint32_t cover_column;
	uint32_t arrow_start;
	int derived;
	/* Where a function expression or an arrow that starts is likely called at once (right after a parenthesis or a !): 0 for none. */
	uint32_t eager_hint;
	/* Asked now and then whether the parse is to stop, with its context (NULL: it never is), how many stack checks passed since it was last asked, and whether it said so. */
	int (*stop)(void *context);
	void *stop_context;
	uint32_t stop_steps;
	int stopped;
	/* Whether the body of a function that becomes a stub is given back (JS_PARSE_OUTLINE), whether one was, and whether the parse starts again without it. */
	int outline;
	int outlined;
	int restart;
	/* Whether the body about to start is a class's constructor's, and how many initializers of class fields are around: those functions are compiled with the class. */
	int constructor_body;
	uint32_t field_depth;
	/* Why a function in the body being parsed kept its tree (JS_OUTLINE_KEPT_*), so that the functions around it do not try in vain. */
	int outline_kept;
};

/* A function's tree was given back, or nothing was tried. */
#define JS_OUTLINE_KEPT_NONE	0
/* An arrow function uses more than this of the function around it: each arrow function around it does too. */
#define JS_OUTLINE_KEPT_ARROW	1
/* A name of the class around it, or an error: each function up to the end of that class has it too. */
#define JS_OUTLINE_KEPT_CLASS	2

struct js_node *js_outline_body(struct js_parser *parser, struct js_node *function, struct js_node *body, struct wb_arena_mark mark, uint32_t start);
void js_outline_stop(struct js_parser *parser);

/*
 * What a function's node remembers of where it was parsed, to parse its
 * source text again by itself (js_parse_lazy): its form, and the parser's
 * context around it.  It is kept in the raw_length of the node (whose raw
 * holds the name js_infer_names gave the function, js_function_inferred_name).
 */
#define JS_LAZY_FORM_FUNCTION		0x00000001U	/* function and async function, expression or declaration, generator or not */
#define JS_LAZY_FORM_ARROW		0x00000002U
#define JS_LAZY_FORM_METHOD		0x00000004U	/* of an object literal: get, set, async, generator, plain */
#define JS_LAZY_FORM_CLASS_METHOD	0x00000008U
#define JS_LAZY_FORM_MASK		0x0000000fU
#define JS_LAZY_DECLARATION		0x00000010U	/* a function declaration */
#define JS_LAZY_STATIC			0x00000020U	/* a class method after static (its source text starts after static) */
#define JS_LAZY_DERIVED			0x00000040U	/* a class method of a class with a heritage */
#define JS_LAZY_MODULE			0x00000080U	/* in a module */
#define JS_LAZY_IN_FUNCTION		0x00000100U
#define JS_LAZY_IN_GENERATOR		0x00000200U
#define JS_LAZY_IN_ASYNC		0x00000400U
#define JS_LAZY_IN_CLASS_FIELD		0x00000800U
#define JS_LAZY_IN_STATIC_BLOCK		0x00001000U
#define JS_LAZY_NO_ARGUMENTS		0x00002000U
#define JS_LAZY_STRICT			0x00004000U
#define JS_LAZY_SUPER_CALL		0x00008000U
#define JS_LAZY_SUPER_PROPERTY		0x00010000U
#define JS_LAZY_NEW_TARGET		0x00020000U
#define JS_LAZY_IN_ITERATION		0x00040000U
#define JS_LAZY_IN_SWITCH		0x00080000U
#define JS_LAZY_NAME_OPTIONAL		0x00100000U	/* a function declaration that may have no name (export default function () {}) */

/* The state of a function's node (JS_LAZY_*); the node must be a function's. */
static __inline uint32_t
js_function_context(
	const struct js_node *node)
{
	/* The bits kept in raw_length. */
	assert(node->kind == JS_NODE_FUNCTION || node->kind == JS_NODE_FUNCTION_DECLARATION);
	return (uint32_t)node->raw_length;
}

/* Keeps the state in a function's node. */
static __inline void
js_function_set_context(
	struct js_node *node,
	uint32_t state)
{
	/* In raw_length (raw is the inferred name's). */
	assert(node->kind == JS_NODE_FUNCTION || node->kind == JS_NODE_FUNCTION_DECLARATION);
	node->raw_length = (size_t)state;
}

/*
 * Where a function's source text starts (its first keyword or modifier, or
 * an arrow's first token), counted as the lexer does: its line and column,
 * both from 1.  The node's own line and column are those of a token inside
 * it (a name, or a parenthesis).  A function's node has no operator and no
 * number, so they are kept there.
 */
static __inline uint32_t
js_function_start_line(
	const struct js_node *node)
{
	/* In op. */
	assert(node->kind == JS_NODE_FUNCTION || node->kind == JS_NODE_FUNCTION_DECLARATION);
	return (uint32_t)node->op;
}

static __inline uint32_t
js_function_start_column(
	const struct js_node *node)
{
	/* In number (exact for a 32-bit value). */
	assert(node->kind == JS_NODE_FUNCTION || node->kind == JS_NODE_FUNCTION_DECLARATION);
	return (uint32_t)node->number;
}

/* Keeps where a function's source text starts in its node. */
static __inline void
js_function_set_start(
	struct js_node *node,
	uint32_t line,
	uint32_t column)
{
	/* In op and number. */
	assert(node->kind == JS_NODE_FUNCTION || node->kind == JS_NODE_FUNCTION_DECLARATION);
	node->op = (int)line;
	node->number = (double)column;
}

/*
 * Tells how many bytes of the C stack are in use since a place in it (PORTABLE_FRAME_ADDRESS), whichever way the stack grows.
 * The two addresses are only subtracted, to give a count of bytes: nothing is read from memory at either address.
 */
static PORTABLE_ALWAYS_INLINE size_t
js_stack_used(
	const void *start)
{
	uintptr_t here;
	uintptr_t base;

	/* The distance from the start. */
	here = (uintptr_t)PORTABLE_FRAME_ADDRESS();
	base = (uintptr_t)start;
	if (here > base)
		return (size_t)(here - base);
	return (size_t)(base - here);
}

/* Tells whether the C stack has grown past what a parse or a compile may use since its start. */
static __inline int
js_stack_is_deep(
	const void *start)
{
	size_t used;
	size_t most;

	/* The most for the address space. */
	most = JS_STACK_MOST_64;
	if (sizeof(void *) < 8U)
		most = JS_STACK_MOST_32;

	/* Deep once past it. */
	used = js_stack_used(start);
	if (used > most)
		return 1;

	/* Not too deep yet. */
	return 0;
}

/* The lexer (lexer.c). */
void js_lexer_init(struct js_lexer *lexer, struct js_parser *parser, const uint16_t *source, size_t length, int module, uint32_t line, uint32_t column);
void js_lexer_init_at(struct js_lexer *lexer, struct js_parser *parser, const uint16_t *source, size_t length, int module, uint32_t origin, uint32_t line, uint32_t column);
void js_lexer_next(struct js_lexer *lexer, int regexp_allowed);
void js_lexer_template_continue(struct js_lexer *lexer);
void js_lexer_save(const struct js_lexer *lexer, struct js_lexer *saved);
void js_lexer_restore(struct js_lexer *lexer, const struct js_lexer *saved);
void js_lexer_release(struct js_lexer *lexer);
int js_token_is(const struct js_token *token, const char *word);
int js_token_is_reserved(const struct js_token *token, int strict);
int js_word_is_reserved(const uint16_t *text, size_t length, int strict);
int js_word_of(const uint16_t *text, size_t length);
void js_fail_unexpected(struct js_parser *parser);
const char *js_legacy_octal_message(int legacy_octal, int number);

/* The parser's shared parts (parser.c). */
void js_fail(struct js_parser *parser, const char *message);
void js_fail_at(struct js_parser *parser, uint32_t line, uint32_t column, const char *message);
PORTABLE_NORETURN void js_fail_out_of_memory(struct js_parser *parser);
struct js_node *js_node_new(struct js_parser *parser, int kind);
int js_export_is_declaration(const struct js_node *node);
void *js_arena_copy(struct js_parser *parser, const void *data, size_t size);
void js_next(struct js_parser *parser);
void js_next_regexp(struct js_parser *parser);
int js_is_punctuator(const struct js_parser *parser, int punctuator);
int js_is_word(const struct js_parser *parser, const char *word);
void js_expect(struct js_parser *parser, int punctuator);
int js_eat(struct js_parser *parser, int punctuator);
void js_semicolon(struct js_parser *parser);
void js_append(struct js_node **first, struct js_node **last, struct js_node *node);
int js_text_is(const uint16_t *text, size_t length, const char *word);
int js_text_equal(const uint16_t *left, size_t left_length, const uint16_t *right, size_t right_length);
uint32_t js_context_state(const struct js_parser *parser);
void js_context_restore(struct js_parser *parser, uint32_t state);
void js_check_stack(struct js_parser *parser);

/* Statements (parse_stmt.c). */
struct js_node *js_parse_statement_list_item(struct js_parser *parser);
struct js_node *js_parse_function_body(struct js_parser *parser, struct js_node *function);
struct js_node *js_parse_binding_target(struct js_parser *parser);
struct js_node *js_parse_class(struct js_parser *parser, int declaration);
struct js_node *js_parse_class_element(struct js_parser *parser, int *constructors, int is_static);
struct js_node *js_parse_module_item(struct js_parser *parser);

/* Expressions (parse_expr.c). */
struct js_node *js_parse_expression(struct js_parser *parser);
struct js_node *js_parse_assignment(struct js_parser *parser);
struct js_node *js_parse_lhs(struct js_parser *parser);
struct js_node *js_parse_expression_cover(struct js_parser *parser);
int js_next_is_name(struct js_parser *parser, int star);
void js_name_default_export(struct js_node *node);
int js_names_default_export(const uint16_t *name);
struct js_node *js_parse_function(struct js_parser *parser, uint32_t flags, int declaration, int name_optional, uint32_t start, uint32_t line, uint32_t column);
struct js_node *js_parse_method(struct js_parser *parser, struct js_node *key, uint32_t key_flags, int kind, uint32_t flags, uint32_t start, uint32_t line, uint32_t column, uint32_t form);
struct js_node *js_parse_property_definition(struct js_parser *parser);
struct js_node *js_parse_identifier_reference(struct js_parser *parser);
int js_is_binding_identifier(const struct js_parser *parser);
void js_enter_function(struct js_parser *parser, struct js_context *saved, uint32_t flags, int method);
struct js_node *js_parse_property_name(struct js_parser *parser, uint32_t *flags);
struct js_node *js_to_pattern(struct js_parser *parser, struct js_node *node, int binding);
void js_parse_parameters(struct js_parser *parser, struct js_node *function);
void js_check_binding_name(struct js_parser *parser, const struct js_node *name);
void js_check_parameters(struct js_parser *parser, struct js_node *function, int use_strict);

#endif
