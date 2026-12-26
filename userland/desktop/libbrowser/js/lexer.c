/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The JavaScript lexer (ES2024 §12): white space, line terminators and
 * comments (with the HTML-like comments of scripts), identifiers (with
 * \u escapes), private names, numeric literals (with separators, the
 * hexadecimal, octal and binary forms, the legacy octal forms and BigInt
 * suffixes), string literals, template parts and regular expression
 * literals, and the punctuators.
 *
 * Whether a / starts a regular expression depends on the grammar, so the
 * parser says so with each call.  A template's parts after the first are
 * read when the parser reaches the } that ends a substitution.
 *
 * Non-ASCII identifier characters are checked against the Unicode ID_Start
 * and ID_Continue tables (UAX #31).
 */

#include "js/internal.h"
#include "js/regexp.h"
#include "js/unicode-props.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The line terminators beyond LF and CR. */
#define LEXER_LS		0x2028U
#define LEXER_PS		0x2029U

/* The zero-width joiners that may continue an identifier. */
#define LEXER_ZWNJ		0x200CU
#define LEXER_ZWJ		0x200DU

/* The longest numeral read into a buffer for strtod. */
#define LEXER_NUMERAL_MAX	512U

/*
 * The classes of the ASCII characters, for the fast paths: what may start
 * an identifier, what may continue one, blanks, line terminators, digits,
 * the quotes of a string, the slash, and the first characters of the
 * punctuators.  A unit from 0x80 on takes the general paths.
 */
#define LEX_ID_START		0x01U
#define LEX_ID_PART		0x02U
#define LEX_SPACE		0x04U
#define LEX_LINE		0x08U
#define LEX_DIGIT		0x10U
#define LEX_QUOTE		0x20U
#define LEX_SLASH		0x40U
#define LEX_PUNCT		0x80U
#define LEX_ID			(LEX_ID_START | LEX_ID_PART)
#define LEX_NUM			(LEX_DIGIT | LEX_ID_PART)
#define LEX_DIV			(LEX_SLASH | LEX_PUNCT)

static const unsigned char lexer_ascii[128] = {
	0, 0, 0, 0, 0, 0, 0, 0,
	0, LEX_SPACE, LEX_LINE, LEX_SPACE, LEX_SPACE, LEX_LINE, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0,
	LEX_SPACE, LEX_PUNCT, LEX_QUOTE, 0, LEX_ID, LEX_PUNCT, LEX_PUNCT, LEX_QUOTE,
	LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, LEX_DIV,
	LEX_NUM, LEX_NUM, LEX_NUM, LEX_NUM, LEX_NUM, LEX_NUM, LEX_NUM, LEX_NUM,
	LEX_NUM, LEX_NUM, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT,
	0, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID,
	LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID,
	LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID,
	LEX_ID, LEX_ID, LEX_ID, LEX_PUNCT, 0, LEX_PUNCT, LEX_PUNCT, LEX_ID,
	0, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID,
	LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID,
	LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID, LEX_ID,
	LEX_ID, LEX_ID, LEX_ID, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, LEX_PUNCT, 0,
};

/*
 * One punctuator's spelling and value, for the longest-match search.
 */
struct lexer_punctuator {
	const char *text;
	int punctuator;
};

/* The punctuators, longest first within each first character. */
static const struct lexer_punctuator lexer_punctuators[] = {
	{ ">>>=", JS_P_SHR_ASSIGN }, { "...", JS_P_ELLIPSIS }, { "===", JS_P_STRICT_EQ }, { "!==", JS_P_STRICT_NE },
	{ "**=", JS_P_POWER_ASSIGN }, { "<<=", JS_P_SHL_ASSIGN }, { ">>=", JS_P_SAR_ASSIGN }, { ">>>", JS_P_SHR },
	{ "&&=", JS_P_AND_ASSIGN }, { "||=", JS_P_OR_ASSIGN }, { "?\?=", JS_P_NULLISH_ASSIGN }, { "?.", JS_P_OPTIONAL },
	{ "=>", JS_P_ARROW }, { "==", JS_P_EQ }, { "!=", JS_P_NE }, { "<=", JS_P_LE }, { ">=", JS_P_GE },
	{ "**", JS_P_POWER }, { "++", JS_P_INCREMENT }, { "--", JS_P_DECREMENT }, { "<<", JS_P_SHL }, { ">>", JS_P_SAR },
	{ "&&", JS_P_AND }, { "||", JS_P_OR }, { "??", JS_P_NULLISH }, { "+=", JS_P_PLUS_ASSIGN }, { "-=", JS_P_MINUS_ASSIGN },
	{ "*=", JS_P_STAR_ASSIGN }, { "/=", JS_P_SLASH_ASSIGN }, { "%=", JS_P_PERCENT_ASSIGN }, { "&=", JS_P_AMP_ASSIGN },
	{ "|=", JS_P_BAR_ASSIGN }, { "^=", JS_P_CARET_ASSIGN },
	{ "{", JS_P_LBRACE }, { "}", JS_P_RBRACE }, { "(", JS_P_LPAREN }, { ")", JS_P_RPAREN }, { "[", JS_P_LBRACKET },
	{ "]", JS_P_RBRACKET }, { ".", JS_P_DOT }, { ";", JS_P_SEMICOLON }, { ",", JS_P_COMMA }, { "<", JS_P_LT },
	{ ">", JS_P_GT }, { "+", JS_P_PLUS }, { "-", JS_P_MINUS }, { "*", JS_P_STAR }, { "/", JS_P_SLASH },
	{ "%", JS_P_PERCENT }, { "&", JS_P_AMP }, { "|", JS_P_BAR }, { "^", JS_P_CARET }, { "!", JS_P_NOT },
	{ "~", JS_P_TILDE }, { "?", JS_P_QUESTION }, { ":", JS_P_COLON }, { "=", JS_P_ASSIGN },
	{ NULL, JS_P_NONE }
};

/* The spellings of the words, in the order of enum js_word. */
static const char *const lexer_words[JS_WORDS] = {
	NULL,
	"as", "async", "await", "break", "case", "catch", "class", "const", "continue", "debugger",
	"default", "delete", "do", "else", "export", "extends", "false", "finally", "for", "from",
	"function", "get", "if", "import", "in", "instanceof", "let", "meta", "new", "null", "of", "return",
	"set", "static", "super", "switch", "target", "this", "throw", "true", "try", "typeof", "var",
	"void", "while", "with", "yield", "eval", "arguments", "constructor", "prototype", "__proto__",
};

/*
 * The words of lexer_words grouped by their first character (a to z, then
 * _), for js_word_of: lexer_word_first[c] to lexer_word_first[c + 1] are
 * the places in lexer_word_order of the words that start with the c-th
 * character.
 */
static const unsigned char lexer_word_order[] = {
	JS_W_AS, JS_W_ASYNC, JS_W_AWAIT, JS_W_ARGUMENTS,
	JS_W_BREAK,
	JS_W_CASE, JS_W_CATCH, JS_W_CLASS, JS_W_CONST, JS_W_CONTINUE, JS_W_CONSTRUCTOR,
	JS_W_DEBUGGER, JS_W_DEFAULT, JS_W_DELETE, JS_W_DO,
	JS_W_ELSE, JS_W_EXPORT, JS_W_EXTENDS, JS_W_EVAL,
	JS_W_FALSE, JS_W_FINALLY, JS_W_FOR, JS_W_FROM, JS_W_FUNCTION,
	JS_W_GET,
	JS_W_IF, JS_W_IMPORT, JS_W_IN, JS_W_INSTANCEOF,
	JS_W_LET,
	JS_W_META,
	JS_W_NEW, JS_W_NULL,
	JS_W_OF,
	JS_W_PROTOTYPE,
	JS_W_RETURN,
	JS_W_SET, JS_W_STATIC, JS_W_SUPER, JS_W_SWITCH,
	JS_W_TARGET, JS_W_THIS, JS_W_THROW, JS_W_TRUE, JS_W_TRY, JS_W_TYPEOF,
	JS_W_VAR, JS_W_VOID,
	JS_W_WHILE, JS_W_WITH,
	JS_W_YIELD,
	JS_W_PROTO,
};

static const unsigned char lexer_word_first[28] = {
	0, 4, 5, 11, 15, 19, 24,
	25, 25, 29, 29, 29, 30, 31,
	33, 34, 35, 35, 36, 40, 46,
	46, 48, 50, 50, 51, 51, 52,
};

/* Which of the words are reserved everywhere, and which only in strict code. */
static const unsigned char lexer_word_reserved[JS_WORDS] = {
	[JS_W_BREAK] = 1,
	[JS_W_CASE] = 1,
	[JS_W_CATCH] = 1,
	[JS_W_CLASS] = 1,
	[JS_W_CONST] = 1,
	[JS_W_CONTINUE] = 1,
	[JS_W_DEBUGGER] = 1,
	[JS_W_DEFAULT] = 1,
	[JS_W_DELETE] = 1,
	[JS_W_DO] = 1,
	[JS_W_ELSE] = 1,
	[JS_W_EXPORT] = 1,
	[JS_W_EXTENDS] = 1,
	[JS_W_FALSE] = 1,
	[JS_W_FINALLY] = 1,
	[JS_W_FOR] = 1,
	[JS_W_FUNCTION] = 1,
	[JS_W_IF] = 1,
	[JS_W_IMPORT] = 1,
	[JS_W_IN] = 1,
	[JS_W_INSTANCEOF] = 1,
	[JS_W_NEW] = 1,
	[JS_W_NULL] = 1,
	[JS_W_RETURN] = 1,
	[JS_W_SUPER] = 1,
	[JS_W_SWITCH] = 1,
	[JS_W_THIS] = 1,
	[JS_W_THROW] = 1,
	[JS_W_TRUE] = 1,
	[JS_W_TRY] = 1,
	[JS_W_TYPEOF] = 1,
	[JS_W_VAR] = 1,
	[JS_W_VOID] = 1,
	[JS_W_WHILE] = 1,
	[JS_W_WITH] = 1,
};

static const unsigned char lexer_word_strict_reserved[JS_WORDS] = {
	[JS_W_LET] = 1,
	[JS_W_STATIC] = 1,
	[JS_W_YIELD] = 1,
};

/* The words reserved everywhere (await and yield depend on the context, which the parser knows). */
static const char *const lexer_reserved[] = {
	"break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete", "do", "else",
	"enum", "export", "extends", "false", "finally", "for", "function", "if", "import", "in", "instanceof", "new",
	"null", "return", "super", "switch", "this", "throw", "true", "try", "typeof", "var", "void", "while", "with",
	NULL
};

/* The words reserved in strict code only. */
static const char *const lexer_strict_reserved[] = {
	"implements", "interface", "let", "package", "private", "protected", "public", "static", "yield", NULL
};

static uint32_t lexer_peek(const struct js_lexer *lexer, uint32_t ahead);
static uint32_t lexer_code_point(const struct js_lexer *lexer, uint32_t at, uint32_t *size);
static int lexer_is_line_terminator(uint32_t unit);
static int lexer_is_space(uint32_t code_point);
static int lexer_is_identifier_start(struct js_lexer *lexer, uint32_t code_point);
static int lexer_is_identifier_part(struct js_lexer *lexer, uint32_t code_point);
static void lexer_newline(struct js_lexer *lexer, uint32_t at);
static void lexer_skip(struct js_lexer *lexer);
static void lexer_skip_line(struct js_lexer *lexer);
static void lexer_skip_block(struct js_lexer *lexer);
static void lexer_identifier(struct js_lexer *lexer, struct js_token *token);
static uint32_t lexer_unicode_escape(struct js_lexer *lexer, int *valid);
static void lexer_number(struct js_lexer *lexer, struct js_token *token);
static void lexer_digits(struct js_lexer *lexer, int base, char *numeral, size_t *count, int separators);
static void lexer_string(struct js_lexer *lexer, struct js_token *token);
static void lexer_template(struct js_lexer *lexer, struct js_token *token);
static int lexer_escape(struct js_lexer *lexer, struct wb_units *cooked, int template_part, struct js_token *token);
static void lexer_regexp(struct js_lexer *lexer, struct js_token *token);
static void lexer_punctuator(struct js_lexer *lexer, struct js_token *token);
static void lexer_finish(struct js_lexer *lexer, struct js_token *token, struct wb_units *units, const uint16_t *plain, size_t plain_length);
static int lexer_hex(uint32_t unit);
static void lexer_fail(struct js_lexer *lexer, const char *message);
static int lexer_line_ends(const struct js_lexer *lexer);
static int lexer_has_char(const char *text, size_t length, char wanted);
static void lexer_next(struct js_lexer *lexer, int regexp_allowed);
static void lexer_append(struct js_lexer *lexer, struct wb_units *units, const uint16_t *source, size_t length);
static void lexer_append_code_point(struct js_lexer *lexer, struct wb_units *units, uint32_t code_point);

/*
 * Starts a lexer at the beginning of a source whose first character is on
 * line and in column (1-based, where the source starts in a document that
 * holds it; 1 and 1 for a source of its own); a hashbang comment on the
 * first line is skipped.
 */
void
js_lexer_init(
	struct js_lexer *lexer,
	struct js_parser *parser,
	const uint16_t *source,
	size_t length,
	int module,
	uint32_t line,
	uint32_t column)
{
	/* The source, from its first character at the place given. */
	js_lexer_init_at(lexer, parser, source, length, module, 0U, line, column);

	/* A hashbang (#!) at the very start is a comment to the end of its line. */
	if (length >= 2U && source[0] == '#' && source[1] == '!')
		lexer_skip_line(lexer);
}

/*
 * Starts a lexer in the middle of a source: the units are the part of it
 * that begins at origin, on a line and in a column.  Every position the
 * tokens report is a position in the whole source (the unit's index in the
 * part plus origin), and the lines and columns follow from the first.
 */
void
js_lexer_init_at(
	struct js_lexer *lexer,
	struct js_parser *parser,
	const uint16_t *source,
	size_t length,
	int module,
	uint32_t origin,
	uint32_t line,
	uint32_t column)
{
	/* The part and empty buffers. */
	memset(lexer, 0, sizeof(*lexer));
	wb_units_init(&lexer->cooked);
	wb_units_init(&lexer->raw);
	lexer->source = source;
	lexer->length = (uint32_t)length;
	lexer->origin = origin;
	lexer->line = line;
	lexer->module = module;
	lexer->parser = parser;

	/* The first unit is in the column: its line started before it (an unsigned wrap, exact for the columns taken from it). */
	lexer->line_start = 0U - (column - 1U);
}

/*
 * Reads the next token; regexp_allowed says whether a / there starts a
 * regular expression (it does where an expression can start).  The
 * token's start and end are positions in the whole source.
 */
void
js_lexer_next(
	struct js_lexer *lexer,
	int regexp_allowed)
{
	/* The token, with its positions in the part the lexer reads. */
	lexer_next(lexer, regexp_allowed);

	/* Its place in the whole source. */
	if (lexer->origin != 0U) {
		lexer->token.start += lexer->origin;
		lexer->token.end += lexer->origin;
	}
}

/* Reads the next token (js_lexer_next, before its positions are moved by the origin). */
static void
lexer_next(
	struct js_lexer *lexer,
	int regexp_allowed)
{
	struct js_token *token;
	uint32_t unit;
	uint32_t second;
	uint32_t size;
	uint32_t code_point;
	unsigned bits;
	int starts_identifier;
	int numeral;

	/* The blanks and comments before the token, noting a line terminator among them. */
	token = &lexer->token;
	lexer->previous_end = token->end;
	memset(token, 0, sizeof(*token));
	lexer_skip(lexer);
	token->newline_before = lexer->token.newline_before;

	/* Where the token starts. */
	token->start = lexer->position;
	token->line = lexer->line;
	token->column = lexer->position - lexer->line_start + 1U;
	lexer->token_on_line = 1;

	/* The end of the source. */
	if (lexer->position >= lexer->length) {
		token->kind = JS_TOKEN_END;
		token->end = lexer->position;
		return;
	}

	/* An ASCII character: its class decides, without the general paths. */
	unit = lexer->source[lexer->position];
	if (unit < 0x80U) {
		bits = lexer_ascii[unit];
		if (bits & LEX_ID_START) {
			lexer_identifier(lexer, token);
			return;
		}
		if (bits & LEX_DIGIT) {
			lexer_number(lexer, token);
			return;
		}
		if (bits & LEX_PUNCT) {
			second = lexer_peek(lexer, 1);
			if (unit == '.' && second >= '0' && second <= '9') {
				lexer_number(lexer, token);
				return;
			}
			if ((bits & LEX_SLASH) && regexp_allowed) {
				lexer_regexp(lexer, token);
				return;
			}
			lexer_punctuator(lexer, token);
			return;
		}
		if (bits & LEX_QUOTE) {
			lexer_string(lexer, token);
			return;
		}
	}

	/* An identifier or a word. */
	code_point = lexer_code_point(lexer, lexer->position, &size);
	starts_identifier = lexer_is_identifier_start(lexer, code_point);
	if (starts_identifier || unit == '\\') {
		lexer_identifier(lexer, token);
		return;
	}

	/* A private name: # and an identifier. */
	if (unit == '#') {
		lexer->position++;
		code_point = lexer_code_point(lexer, lexer->position, &size);
		starts_identifier = lexer_is_identifier_start(lexer, code_point);
		unit = lexer_peek(lexer, 0);
		if (!starts_identifier && unit != '\\')
			lexer_fail(lexer, "Invalid or unexpected token");
		lexer_identifier(lexer, token);
		token->kind = JS_TOKEN_PRIVATE_NAME;
		return;
	}

	/* A numeral: a digit, or . and a digit. */
	second = lexer_peek(lexer, 1);
	numeral = 0;
	if (unit >= '0' && unit <= '9')
		numeral = 1;
	if (unit == '.' && second >= '0' && second <= '9')
		numeral = 1;
	if (numeral) {
		lexer_number(lexer, token);
		return;
	}

	/* A string. */
	if (unit == '"' || unit == '\'') {
		lexer_string(lexer, token);
		return;
	}

	/* A template's first part. */
	if (unit == '`') {
		lexer->position++;
		lexer_template(lexer, token);
		return;
	}

	/* A regular expression where one may start. */
	if (unit == '/' && regexp_allowed) {
		lexer_regexp(lexer, token);
		return;
	}

	/* Otherwise a punctuator. */
	lexer_punctuator(lexer, token);
}

/*
 * Reads a template's next part after the } that ends a substitution (the
 * current token).
 */
void
js_lexer_template_continue(
	struct js_lexer *lexer)
{
	struct js_token *token;
	uint32_t start;
	uint32_t line;
	uint32_t column;

	/* The part starts right after the }. */
	token = &lexer->token;
	start = token->start;
	line = token->line;
	column = token->column;
	lexer->position = token->end - lexer->origin;
	memset(token, 0, sizeof(*token));
	token->start = start;
	token->line = line;
	token->column = column;

	/* Reads it. */
	lexer_template(lexer, token);
	token->end += lexer->origin;
}

/*
 * Copies a lexer's state, to go back to it after looking ahead.
 */
void
js_lexer_save(
	const struct js_lexer *lexer,
	struct js_lexer *saved)
{
	/* The whole state, token included. */
	*saved = *lexer;
}

/*
 * Goes back to a lexer's saved state (the buffers are the lexer's own,
 * which may have grown since, and stay).
 */
void
js_lexer_restore(
	struct js_lexer *lexer,
	const struct js_lexer *saved)
{
	struct wb_units cooked;
	struct wb_units raw;

	/* The state, token included, but the live buffers. */
	cooked = lexer->cooked;
	raw = lexer->raw;
	*lexer = *saved;
	lexer->cooked = cooked;
	lexer->raw = raw;
}

/*
 * Frees the lexer's buffers.
 */
void
js_lexer_release(
	struct js_lexer *lexer)
{
	/* The two buffers. */
	wb_units_release(&lexer->cooked);
	wb_units_release(&lexer->raw);
}

/*
 * Tells whether a token is an identifier spelled as a word without
 * escapes (a keyword written with an escape is not the keyword).
 */
int
js_token_is(
	const struct js_token *token,
	const char *word)
{
	int same;

	/* Only identifiers are words, and an escaped one never matches. */
	if (token->kind != JS_TOKEN_IDENTIFIER || token->escaped)
		return 0;

	/* The characters. */
	same = js_text_is(token->text, token->text_length, word);

	/* Reports whether they match. */
	return same;
}

/*
 * Tells whether an identifier token (escapes decoded) is a reserved word,
 * counting the words reserved in strict code when strict is set.
 */
int
js_token_is_reserved(
	const struct js_token *token,
	int strict)
{
	int reserved;

	/* The token's decoded characters. */
	reserved = js_word_is_reserved(token->text, token->text_length, strict);

	/* Reports it. */
	return reserved;
}

/*
 * Reports the js_word a text spells, or JS_W_NONE.
 */
int
js_word_of(
	const uint16_t *text,
	size_t length)
{
	size_t index;
	size_t end;
	unsigned first;
	int word;
	int same;

	/* Only short ASCII words are in the table, and they start with a small letter (or _). */
	if (length < 2U || length > 11U)
		return JS_W_NONE;
	first = text[0];
	if (first >= 'a' && first <= 'z') {
		first -= 'a';
	} else if (first == '_') {
		first = 26U;
	} else {
		return JS_W_NONE;
	}

	/* The words of that first character. */
	end = lexer_word_first[first + 1U];
	for (index = lexer_word_first[first]; index < end; index++) {
		word = lexer_word_order[index];
		same = js_text_is(text, length, lexer_words[word]);
		if (same)
			return word;
	}

	/* No word of the table. */
	return JS_W_NONE;
}

/*
 * Tells whether a word (escapes decoded) is reserved, counting the words
 * reserved in strict code when strict is set.
 */
int
js_word_is_reserved(
	const uint16_t *text,
	size_t length,
	int strict)
{
	size_t index;
	int word;
	int same;

	/* Every reserved word is of small letters (await and yield are decided by the parser's context). */
	if (length == 0 || text[0] < 'a' || text[0] > 'z')
		return 0;

	/* A word of the table is answered by its flags. */
	word = js_word_of(text, length);
	if (word != JS_W_NONE) {
		if (lexer_word_reserved[word])
			return 1;
		if (strict && lexer_word_strict_reserved[word])
			return 1;
		return 0;
	}

	/* The words reserved everywhere (one of another first character passed over at once). */
	for (index = 0; lexer_reserved[index] != NULL; index++) {
		if ((uint16_t)(unsigned char)lexer_reserved[index][0] != text[0])
			continue;
		same = js_text_is(text, length, lexer_reserved[index]);
		if (same)
			return 1;
	}

	/* Sloppy code reserves no more. */
	if (!strict)
		return 0;

	/* The words strict code reserves. */
	for (index = 0; lexer_strict_reserved[index] != NULL; index++) {
		if ((uint16_t)(unsigned char)lexer_strict_reserved[index][0] != text[0])
			continue;
		same = js_text_is(text, length, lexer_strict_reserved[index]);
		if (same)
			return 1;
	}

	/* Not reserved. */
	return 0;
}

/* Reports the code unit some units ahead, or 0 past the end. */
static uint32_t
lexer_peek(
	const struct js_lexer *lexer,
	uint32_t ahead)
{
	/* Past the end is nothing. */
	if (lexer->position + ahead >= lexer->length)
		return 0;

	/* The unit. */
	return lexer->source[lexer->position + ahead];
}

/* Reads the code point at a place (a surrogate pair is one) and how many units it takes. */
static uint32_t
lexer_code_point(
	const struct js_lexer *lexer,
	uint32_t at,
	uint32_t *size)
{
	uint32_t high;
	uint32_t low;

	/* Past the end is nothing. */
	*size = 1;
	if (at >= lexer->length)
		return 0;

	/* A high surrogate followed by a low one is a pair. */
	high = lexer->source[at];
	if (high >= 0xD800U && high <= 0xDBFFU && at + 1U < lexer->length) {
		low = lexer->source[at + 1U];
		if (low >= 0xDC00U && low <= 0xDFFFU) {
			*size = 2;
			return 0x10000U + ((high - 0xD800U) << 10) + (low - 0xDC00U);
		}
	}

	/* Any other unit is itself. */
	return high;
}

/* Tells whether a unit is a line terminator. */
static int
lexer_is_line_terminator(
	uint32_t unit)
{
	/* LF, CR, LS and PS. */
	if (unit == 0x0AU || unit == 0x0DU)
		return 1;
	if (unit == LEXER_LS || unit == LEXER_PS)
		return 1;

	/* Nothing else. */
	return 0;
}

/* Tells whether a code point is white space (not a line terminator). */
static int
lexer_is_space(
	uint32_t code_point)
{
	/* Tab, vertical tab, form feed, space, no-break space and the byte order mark. */
	if (code_point == 0x09U || code_point == 0x0BU || code_point == 0x0CU || code_point == 0x20U)
		return 1;
	if (code_point == 0xA0U || code_point == 0xFEFFU)
		return 1;

	/* The other space separators (Zs). */
	if (code_point == 0x1680U || (code_point >= 0x2000U && code_point <= 0x200AU))
		return 1;
	if (code_point == 0x202FU || code_point == 0x205FU || code_point == 0x3000U)
		return 1;

	/* Nothing else. */
	return 0;
}

/* Tells whether a code point may start an identifier (ASCII, $, _, or Unicode ID_Start). */
static int
lexer_is_identifier_start(
	struct js_lexer *lexer,
	uint32_t code_point)
{
	int has;

	/* The ASCII letters, $ and _. */
	if ((code_point >= 'a' && code_point <= 'z') || (code_point >= 'A' && code_point <= 'Z'))
		return 1;
	if (code_point == '$' || code_point == '_')
		return 1;

	/* ASCII's other characters never start one. */
	if (code_point < 0x80U)
		return 0;

	/* Beyond ASCII, check Unicode ID_Start (cached on the lexer). */
	if (lexer->id_start == NULL)
		lexer->id_start = js_unicode_property(JS_PROPERTY_BINARY, "ID_Start");
	if (lexer->id_start == NULL)
		return 0;

	/* Reports whether the code point is in ID_Start. */
	has = js_unicode_property_has(lexer->id_start, code_point);
	if (has)
		return 1;

	/* Not an identifier start. */
	return 0;
}

/* Tells whether a code point may continue an identifier (ASCII, $, _, ZWNJ, ZWJ, or Unicode ID_Continue). */
static int
lexer_is_identifier_part(
	struct js_lexer *lexer,
	uint32_t code_point)
{
	int has;

	/* ASCII letters, digits, $ and _. */
	if ((code_point >= 'a' && code_point <= 'z') || (code_point >= 'A' && code_point <= 'Z'))
		return 1;
	if ((code_point >= '0' && code_point <= '9') || code_point == '$' || code_point == '_')
		return 1;

	/* ASCII's other characters never continue one. */
	if (code_point < 0x80U)
		return 0;

	/* The zero-width joiners may continue an identifier. */
	if (code_point == LEXER_ZWNJ || code_point == LEXER_ZWJ)
		return 1;

	/* Beyond ASCII, check Unicode ID_Continue (cached on the lexer). */
	if (lexer->id_continue == NULL)
		lexer->id_continue = js_unicode_property(JS_PROPERTY_BINARY, "ID_Continue");
	if (lexer->id_continue == NULL)
		return 0;

	/* Reports whether the code point is in ID_Continue. */
	has = js_unicode_property_has(lexer->id_continue, code_point);
	if (has)
		return 1;

	/* Not an identifier part. */
	return 0;
}

/* Counts a line terminator at a place: the next line starts after it (a CR LF pair is one). */
static void
lexer_newline(
	struct js_lexer *lexer,
	uint32_t at)
{
	/* CR LF is one line terminator. */
	if (lexer->source[at] == 0x0DU && at + 1U < lexer->length && lexer->source[at + 1U] == 0x0AU)
		at++;

	/* The next line (the caller says whether it comes before a token). */
	lexer->line++;
	lexer->line_start = at + 1U;
	lexer->position = at + 1U;
	lexer->token_on_line = 0;
}

/* Skips white space, line terminators and comments before a token. */
static void
lexer_skip(
	struct js_lexer *lexer)
{
	uint32_t unit;
	uint32_t second;
	uint32_t third;
	uint32_t fourth;
	uint32_t size;
	uint32_t code_point;
	unsigned bits;
	int space;
	int terminator;
	int html_open;
	int html_close;

	/* Until something that is neither. */
	while (lexer->position < lexer->length) {
		unit = lexer->source[lexer->position];

		/* An ASCII character is classified by its table entry; only the three that may start a comment need a look ahead. */
		if (unit < 0x80U) {
			bits = lexer_ascii[unit];
			if (bits & LEX_SPACE) {
				lexer->position++;
				continue;
			}
			if (bits & LEX_LINE) {
				lexer_newline(lexer, lexer->position);
				lexer->token.newline_before = 1;
				continue;
			}
			if (unit != '/' && unit != '<' && unit != '-')
				return;
		} else {
			/* A line terminator beyond ASCII (LS, PS). */
			terminator = lexer_is_line_terminator(unit);
			if (terminator) {
				lexer_newline(lexer, lexer->position);
				lexer->token.newline_before = 1;
				continue;
			}

			/* White space beyond ASCII. */
			code_point = lexer_code_point(lexer, lexer->position, &size);
			space = lexer_is_space(code_point);
			if (space) {
				lexer->position += size;
				continue;
			}

			/* No comment starts with such a character. */
			return;
		}

		/* A comment may start here. */
		second = lexer_peek(lexer, 1);
		third = lexer_peek(lexer, 2);
		fourth = lexer_peek(lexer, 3);

		/* A comment to the end of the line. */
		if (unit == '/' && second == '/') {
			lexer_skip_line(lexer);
			continue;
		}

		/* A block comment. */
		if (unit == '/' && second == '*') {
			lexer_skip_block(lexer);
			continue;
		}

		/* A script's HTML-like comments: <!-- anywhere, --> at the start of a line. */
		html_open = 0;
		if (unit == '<' && second == '!' && third == '-' && fourth == '-')
			html_open = 1;
		html_close = 0;
		if (!lexer->token_on_line && unit == '-' && second == '-' && third == '>')
			html_close = 1;
		if (!lexer->module && (html_open || html_close)) {
			lexer_skip_line(lexer);
			continue;
		}

		/* A token starts here. */
		return;
	}
}

/* Skips to the end of the line (the terminator itself is left for the caller). */
static void
lexer_skip_line(
	struct js_lexer *lexer)
{
	int terminator;

	/* Every unit up to a line terminator. */
	while (lexer->position < lexer->length) {
		terminator = lexer_is_line_terminator(lexer->source[lexer->position]);
		if (terminator)
			break;
		lexer->position++;
	}
}

/* Skips a block comment, counting its line terminators; an unclosed one is an error. */
static void
lexer_skip_block(
	struct js_lexer *lexer)
{
	uint32_t unit;
	uint32_t second;
	int terminator;

	/* Past the opening. */
	lexer->position += 2U;
	while (lexer->position < lexer->length) {
		/* The closing ends it. */
		unit = lexer->source[lexer->position];
		second = lexer_peek(lexer, 1);
		if (unit == '*' && second == '/') {
			lexer->position += 2U;
			return;
		}

		/* A line terminator inside counts as one before the next token. */
		terminator = lexer_is_line_terminator(unit);
		if (terminator) {
			lexer_newline(lexer, lexer->position);
			lexer->token.newline_before = 1;
			continue;
		}

		/* Anything else is skipped. */
		lexer->position++;
	}

	/* The source ended inside the comment. */
	lexer_fail(lexer, "Invalid or unexpected token");
}

/* Reads an identifier (escapes decoded into the arena, else the text points into the source). */
static void
lexer_identifier(
	struct js_lexer *lexer,
	struct js_token *token)
{
	struct wb_units *units;
	uint32_t start;
	uint32_t at;
	uint32_t size;
	uint32_t code_point;
	uint32_t unit;
	uint32_t second;
	int first;
	int allowed;
	int valid;

	/* A run of ASCII identifier characters only moves the place: nothing is copied, and the text is the source's own. */
	units = &lexer->cooked;
	start = lexer->position;
	at = start;
	first = 1;
	if (at < lexer->length && lexer->source[at] < 0x80U && (lexer_ascii[lexer->source[at]] & LEX_ID_START)) {
		at++;
		first = 0;
		while (at < lexer->length && lexer->source[at] < 0x80U && (lexer_ascii[lexer->source[at]] & LEX_ID_PART))
			at++;
	}
	lexer->position = at;

	/* A source that ends, or goes on with an ASCII character that does not belong, ends the identifier. */
	if (at >= lexer->length || (lexer->source[at] < 0x80U && lexer->source[at] != '\\')) {
		token->kind = JS_TOKEN_IDENTIFIER;
		lexer_finish(lexer, token, units, &lexer->source[start], at - start);
		token->word = js_word_of(token->text, token->text_length);
		token->keyword = token->word;
		return;
	}

	/* An escape or a character beyond ASCII: the characters so far are copied, and the general loop goes on from here. */
	wb_units_clear(units);
	lexer_append(lexer, units, &lexer->source[start], at - start);

	/* Each character, the first by the start rule and the rest by the part rule. */
	for (;;) {
		/* An escape stands for the character it names, which must fit where it is. */
		unit = lexer_peek(lexer, 0);
		second = lexer_peek(lexer, 1);
		if (unit == '\\') {
			if (second != 'u')
				lexer_fail(lexer, "a '\\' in a name must begin a '\\u' escape");
			lexer->position += 2U;
			code_point = lexer_unicode_escape(lexer, &valid);
			if (!valid)
				lexer_fail(lexer, "'\\u' is not followed by a code point");
			allowed = lexer_is_identifier_part(lexer, code_point);
			if (first)
				allowed = lexer_is_identifier_start(lexer, code_point);
			if (!allowed)
				lexer_fail(lexer, "a '\\u' escape names a character that cannot be in a name");
			token->escaped = 1;
			lexer_append_code_point(lexer, units, code_point);
			first = 0;
			continue;
		}

		/* A plain character that continues the identifier. */
		code_point = lexer_code_point(lexer, lexer->position, &size);
		allowed = lexer_is_identifier_part(lexer, code_point);
		if (first)
			allowed = lexer_is_identifier_start(lexer, code_point);
		if (lexer->position >= lexer->length || !allowed)
			break;
		lexer_append(lexer, units, &lexer->source[lexer->position], size);
		lexer->position += size;
		first = 0;
	}

	/* The token: the source's characters, or the decoded ones when there was an escape. */
	token->kind = JS_TOKEN_IDENTIFIER;
	if (token->escaped) {
		lexer_finish(lexer, token, units, NULL, 0);
	} else {
		lexer_finish(lexer, token, units, &lexer->source[start], lexer->position - start);
	}

	/* The word it spells; a keyword only without escapes. */
	token->word = js_word_of(token->text, token->text_length);
	token->keyword = JS_W_NONE;
	if (!token->escaped)
		token->keyword = token->word;
}

/* Reads the digits of a \u escape after the u: four hexadecimal digits or {code point}. */
static uint32_t
lexer_unicode_escape(
	struct js_lexer *lexer,
	int *valid)
{
	uint32_t code_point;
	uint32_t digits;
	uint32_t unit;
	int value;

	/* The braced form: one or more digits up to U+10FFFF. */
	*valid = 0;
	code_point = 0;
	unit = lexer_peek(lexer, 0);
	if (unit == '{') {
		lexer->position++;
		digits = 0;
		for (;;) {
			value = lexer_hex(lexer_peek(lexer, 0));
			if (value < 0)
				break;
			code_point = code_point * 16U + (uint32_t)value;
			if (code_point > 0x10FFFFU)
				return 0;
			lexer->position++;
			digits++;
		}

		/* The brace must close a code point of at least one digit. */
		unit = lexer_peek(lexer, 0);
		if (digits == 0 || unit != '}')
			return 0;
		lexer->position++;
		*valid = 1;
		return code_point;
	}

	/* Four digits. */
	for (digits = 0; digits < 4U; digits++) {
		value = lexer_hex(lexer_peek(lexer, 0));
		if (value < 0)
			return 0;
		code_point = code_point * 16U + (uint32_t)value;
		lexer->position++;
	}

	/* Succeeded: the code point. */
	*valid = 1;
	return code_point;
}

/* Reads a numeric literal. */
static void
lexer_number(
	struct js_lexer *lexer,
	struct js_token *token)
{
	char numeral[LEXER_NUMERAL_MAX + 1U];
	size_t count;
	uint32_t start;
	uint32_t size;
	uint32_t next;
	uint32_t unit;
	uint32_t second;
	uint32_t prefix;
	uint32_t index;
	int base;
	int legacy;
	int decimal;
	int bigint;
	int all_octal;
	int fraction;
	int exponent;
	int follows;
	double value;

	/* The prefixed forms: 0x, 0o and 0b. */
	start = lexer->position;
	count = 0;
	base = 10;
	legacy = 0;
	decimal = 1;
	unit = lexer_peek(lexer, 0);
	second = lexer_peek(lexer, 1);
	prefix = second | 0x20U;
	if (unit == '0' && (prefix == 'x' || prefix == 'o' || prefix == 'b')) {
		if (prefix == 'x')
			base = 16;
		if (prefix == 'o')
			base = 8;
		if (prefix == 'b')
			base = 2;
		lexer->position += 2U;
		lexer_digits(lexer, base, numeral, &count, 1);
		if (count == 0)
			lexer_fail(lexer, "Invalid or unexpected token");
		decimal = 0;
	} else if (unit == '0' && second >= '0' && second <= '9') {
		/* A leading zero followed by digits: legacy octal, or decimal when an 8 or a 9 is among them. */
		legacy = JS_LEGACY_DECIMAL;
		lexer_digits(lexer, 10, numeral, &count, 0);
		all_octal = 1;
		for (index = 0; index < count; index++) {
			if (numeral[index] > '7')
				all_octal = 0;
		}

		/* All octal digits make an octal numeral. */
		if (all_octal) {
			legacy = JS_LEGACY_OCTAL;
			base = 8;
			decimal = 0;
		}
	} else {
		/* A decimal integer part (possibly empty before a .); a separator never follows a leading 0. */
		if (unit == '0' && second == '_')
			lexer_fail(lexer, "a numeric separator cannot follow the 0 a number begins with");
		lexer_digits(lexer, 10, numeral, &count, 1);
	}

	/* A decimal numeral may have a fraction and an exponent. */
	bigint = 0;
	if (decimal) {
		unit = lexer_peek(lexer, 0);
		if (unit == '.') {
			numeral[count++] = '.';
			lexer->position++;
			lexer_digits(lexer, 10, numeral, &count, 1);
		}

		/* The exponent. */
		unit = lexer_peek(lexer, 0);
		if ((unit | 0x20U) == 'e') {
			numeral[count++] = 'e';
			lexer->position++;
			unit = lexer_peek(lexer, 0);
			if (unit == '+' || unit == '-') {
				numeral[count++] = (char)unit;
				lexer->position++;
			}

			/* At least one digit. */
			next = lexer_peek(lexer, 0);
			if (next < '0' || next > '9')
				lexer_fail(lexer, "Invalid or unexpected token");
			lexer_digits(lexer, 10, numeral, &count, 1);
		}
	}

	/* A BigInt's n follows an integer without a fraction or an exponent, never a legacy one. */
	unit = lexer_peek(lexer, 0);
	if (unit == 'n') {
		fraction = lexer_has_char(numeral, count, '.');
		exponent = 0;
		if (decimal)
			exponent = lexer_has_char(numeral, count, 'e');
		if (legacy || fraction || exponent)
			lexer_fail(lexer, "Invalid or unexpected token");
		bigint = 1;
		lexer->position++;
	}

	/* The numeral must not run into an identifier or a digit. */
	next = lexer_code_point(lexer, lexer->position, &size);
	follows = lexer_is_identifier_start(lexer, next);
	if (next == '\\' || (next >= '0' && next <= '9'))
		follows = 1;
	if (follows)
		lexer_fail(lexer, "Invalid or unexpected token");

	/* The value, read exactly and rounded once: a decimal numeral, or the digits of another base. */
	numeral[count] = '\0';
	if (decimal && base == 10) {
		value = vm_number_parse(numeral, count);
	} else {
		value = vm_number_parse_radix(numeral, count, (int)base);
	}

	/* The token. */
	token->kind = JS_TOKEN_NUMBER;
	if (bigint)
		token->kind = JS_TOKEN_BIGINT;
	token->number = value;
	token->legacy_octal = legacy;
	token->text = &lexer->source[start];
	token->text_length = lexer->position - start;
	token->end = lexer->position;
}

/* Reads digits of a base into a numeral (separators _ between digits allowed when asked). */
static void
lexer_digits(
	struct js_lexer *lexer,
	int base,
	char *numeral,
	size_t *count,
	int separators)
{
	uint32_t unit;
	int value;
	int after_digit;

	/* Each digit, or a separator between two. */
	after_digit = 0;
	for (;;) {
		unit = lexer_peek(lexer, 0);

		/* A separator must sit between two digits. */
		if (unit == '_' && separators) {
			value = lexer_hex(lexer_peek(lexer, 1));
			if (!after_digit || value < 0 || value >= base)
				lexer_fail(lexer, "a numeric separator must sit between digits");
			lexer->position++;
			after_digit = 0;
			continue;
		}

		/* A digit of the base; past the buffer's room the rest only moves on (their precision is lost anyway). */
		value = lexer_hex(unit);
		if (value < 0 || value >= base)
			break;
		if (*count < LEXER_NUMERAL_MAX - 32U)
			numeral[(*count)++] = (char)unit;
		lexer->position++;
		after_digit = 1;
	}
}

/* Reads a string literal. */
static void
lexer_string(
	struct js_lexer *lexer,
	struct js_token *token)
{
	struct wb_units *units;
	uint32_t quote;
	uint32_t unit;
	uint32_t start;
	int escaped;

	/* After the opening quote, up to the same quote. */
	units = &lexer->cooked;
	wb_units_clear(units);
	quote = lexer->source[lexer->position];
	lexer->position++;
	start = lexer->position;
	escaped = 0;
	for (;;) {
		/* The source must not end inside. */
		if (lexer->position >= lexer->length)
			lexer_fail(lexer, "Invalid or unexpected token");

		/* The closing quote. */
		unit = lexer->source[lexer->position];
		if (unit == quote)
			break;

		/* LF and CR cannot be in a string (LS and PS can). */
		if (unit == 0x0AU || unit == 0x0DU)
			lexer_fail(lexer, "Invalid or unexpected token");

		/* An escape. */
		if (unit == '\\') {
			escaped = 1;
			lexer_escape(lexer, units, 0, token);
			continue;
		}

		/* A plain character. */
		lexer_append(lexer, units, &lexer->source[lexer->position], 1);
		lexer->position++;
	}

	/* The token: the cooked text, or the source's when there was no escape (a directive must have none). */
	token->kind = JS_TOKEN_STRING;
	token->escaped = escaped;
	if (escaped) {
		lexer->position++;
		lexer_finish(lexer, token, units, NULL, 0);
	} else {
		lexer_finish(lexer, token, units, &lexer->source[start], lexer->position - start);
		lexer->position++;
	}

	/* The token ends after the quote. */
	token->end = lexer->position;

	/* The word it spells (a string key may be constructor or __proto__). */
	token->word = js_word_of(token->text, token->text_length);
}

/*
 * Reads a template part after its ` or }: up to ` (the last part) or ${
 * (a substitution follows), cooking the escapes and normalizing the raw
 * line terminators.
 */
static void
lexer_template(
	struct js_lexer *lexer,
	struct js_token *token)
{
	struct wb_units *cooked;
	struct wb_units *raw;
	uint32_t unit;
	uint32_t second;
	uint32_t before;
	uint16_t newline;
	int valid;
	int terminator;

	/* Each character up to the end of the part. */
	cooked = &lexer->cooked;
	raw = &lexer->raw;
	wb_units_clear(cooked);
	wb_units_clear(raw);
	newline = 0x0AU;
	token->kind = JS_TOKEN_TEMPLATE;
	for (;;) {
		/* The source must not end inside. */
		if (lexer->position >= lexer->length)
			lexer_fail(lexer, "Unexpected end of input");

		/* ` ends the template. */
		unit = lexer->source[lexer->position];
		if (unit == '`') {
			lexer->position++;
			token->template_tail = 1;
			break;
		}

		/* ${ starts a substitution. */
		second = lexer_peek(lexer, 1);
		if (unit == '$' && second == '{') {
			lexer->position += 2U;
			break;
		}

		/* An escape: its raw characters, and its cooked value unless it is invalid. */
		if (unit == '\\') {
			before = lexer->position;
			valid = lexer_escape(lexer, cooked, 1, token);
			if (!valid)
				token->invalid_cooked = 1;
			lexer_append(lexer, raw, &lexer->source[before], lexer->position - before);
			continue;
		}

		/* A line terminator is counted; CR and CR LF become LF. */
		terminator = lexer_is_line_terminator(unit);
		if (terminator) {
			if (unit == 0x0DU) {
				lexer_append(lexer, cooked, &newline, 1);
				lexer_append(lexer, raw, &newline, 1);
			} else {
				lexer_append(lexer, cooked, &lexer->source[lexer->position], 1);
				lexer_append(lexer, raw, &lexer->source[lexer->position], 1);
			}

			/* The next line. */
			lexer_newline(lexer, lexer->position);
			continue;
		}

		/* A plain character. */
		lexer_append(lexer, cooked, &lexer->source[lexer->position], 1);
		lexer_append(lexer, raw, &lexer->source[lexer->position], 1);
		lexer->position++;
	}

	/* The token's cooked and raw texts. */
	lexer_finish(lexer, token, cooked, NULL, 0);
	token->raw = js_arena_copy(lexer->parser, raw->data, raw->length * sizeof(uint16_t));
	token->raw_length = raw->length;
	token->end = lexer->position;
}

/*
 * Reads an escape (at its \) into the cooked text; reports whether it was
 * valid.  An invalid escape is a syntax error in a string and makes the
 * cooked value undefined in a template.  Legacy octal escapes (and \8,
 * \9) are marked on the token, since strict code forbids them.
 */
static int
lexer_escape(
	struct js_lexer *lexer,
	struct wb_units *cooked,
	int template_part,
	struct js_token *token)
{
	uint32_t unit;
	uint32_t next;
	uint32_t code_point;
	uint32_t value;
	uint16_t single;
	int high;
	int low;
	int valid;
	int terminator;

	/* The character after the backslash. */
	lexer->position++;
	if (lexer->position >= lexer->length)
		lexer_fail(lexer, "Invalid or unexpected token");
	unit = lexer->source[lexer->position];

	/* A line continuation adds nothing. */
	terminator = lexer_is_line_terminator(unit);
	if (terminator) {
		lexer_newline(lexer, lexer->position);
		return 1;
	}

	/* \x: two hexadecimal digits. */
	if (unit == 'x') {
		high = lexer_hex(lexer_peek(lexer, 1));
		low = lexer_hex(lexer_peek(lexer, 2));
		if (high < 0 || low < 0) {
			if (!template_part)
				lexer_fail(lexer, "'\\x' is not followed by two hexadecimal digits");
			if (token->invalid_escape == NULL)
				token->invalid_escape = "'\\x' is not followed by two hexadecimal digits";
			lexer->position++;
			return 0;
		}

		/* The byte they name. */
		single = (uint16_t)(high * 16 + low);
		lexer_append(lexer, cooked, &single, 1);
		lexer->position += 3U;
		return 1;
	}

	/* \u: four digits or a braced code point. */
	if (unit == 'u') {
		lexer->position++;
		code_point = lexer_unicode_escape(lexer, &valid);
		if (!valid) {
			if (!template_part)
				lexer_fail(lexer, "'\\u' is not followed by a code point");
			if (token->invalid_escape == NULL)
				token->invalid_escape = "'\\u' is not followed by a code point";
			return 0;
		}

		/* The code point they name. */
		lexer_append_code_point(lexer, cooked, code_point);
		return 1;
	}

	/* \0 not followed by a digit is NUL. */
	next = lexer_peek(lexer, 1);
	if (unit == '0' && (next < '0' || next > '9')) {
		single = 0;
		lexer_append(lexer, cooked, &single, 1);
		lexer->position++;
		return 1;
	}

	/* The legacy octal escapes (up to \377), and \8 and \9: never in a template, marked in a string. */
	if (unit >= '0' && unit <= '9') {
		if (template_part) {
			if (token->invalid_escape == NULL) {
				token->invalid_escape = "a template cannot hold an octal escape";
				if (unit >= '8')
					token->invalid_escape = "a template cannot hold '\\8' or '\\9'";
			}
			lexer->position++;
			return 0;
		}

		/* \8 and \9 stand for themselves. */
		token->legacy_octal = JS_LEGACY_OCTAL;
		if (unit >= '8') {
			token->legacy_octal = JS_LEGACY_DECIMAL;
			single = (uint16_t)unit;
			lexer_append(lexer, cooked, &single, 1);
			lexer->position++;
			return 1;
		}

		/* One to three octal digits (three only from \0 to \3). */
		value = unit - '0';
		lexer->position++;
		next = lexer_peek(lexer, 0);
		if (next >= '0' && next <= '7') {
			value = value * 8U + (next - '0');
			lexer->position++;
			next = lexer_peek(lexer, 0);
			if (unit <= '3' && next >= '0' && next <= '7') {
				value = value * 8U + (next - '0');
				lexer->position++;
			}
		}

		/* The character they name. */
		single = (uint16_t)value;
		lexer_append(lexer, cooked, &single, 1);
		return 1;
	}

	/* The single-character escapes. */
	switch (unit) {
	case 'b':
		single = 0x08U;
		break;
	case 't':
		single = 0x09U;
		break;
	case 'n':
		single = 0x0AU;
		break;
	case 'v':
		single = 0x0BU;
		break;
	case 'f':
		single = 0x0CU;
		break;
	case 'r':
		single = 0x0DU;
		break;
	default:
		/* Any other character stands for itself. */
		single = (uint16_t)unit;
		break;
	}

	/* The character. */
	lexer_append(lexer, cooked, &single, 1);
	lexer->position++;
	return 1;
}

/* Reads a regular expression literal: its body (not checked until the RegExp engine arrives) and flags. */
static void
lexer_regexp(
	struct js_lexer *lexer,
	struct js_token *token)
{
	uint32_t start;
	uint32_t end;
	uint32_t unit;
	uint32_t size;
	uint32_t code_point;
	int in_class;
	int part;
	int ended;

	/* The body, up to a / outside a class. */
	lexer->position++;
	start = lexer->position;
	in_class = 0;
	for (;;) {
		/* The body must end on its line. */
		ended = lexer_line_ends(lexer);
		if (ended)
			lexer_fail(lexer, "A RegExp literal must end with a / on its line");
		unit = lexer->source[lexer->position];

		/* An escape takes the next character, which must not end the line. */
		if (unit == '\\') {
			lexer->position++;
			ended = lexer_line_ends(lexer);
			if (ended)
				lexer_fail(lexer, "A RegExp literal must end with a / on its line");
			lexer->position++;
			continue;
		}

		/* A class holds / as a plain character. */
		if (unit == '[')
			in_class = 1;
		if (unit == ']')
			in_class = 0;

		/* The closing /. */
		if (unit == '/' && !in_class)
			break;
		lexer->position++;
	}

	/* The body ends before the closing /. */
	end = lexer->position;
	lexer->position++;

	/* The flags: identifier characters. */
	token->raw = &lexer->source[lexer->position];
	for (;;) {
		code_point = lexer_code_point(lexer, lexer->position, &size);
		part = lexer_is_identifier_part(lexer, code_point);
		if (lexer->position >= lexer->length || !part)
			break;
		lexer->position += size;
	}

	/* An escape cannot spell a flag. */
	unit = lexer_peek(lexer, 0);
	if (unit == '\\')
		lexer_fail(lexer, "Unknown or repeated flag after a RegExp literal");

	/* The token. */
	token->kind = JS_TOKEN_REGEXP;
	token->raw_length = (size_t)(&lexer->source[lexer->position] - token->raw);
	token->text = &lexer->source[start];
	token->text_length = end - start;
	token->end = lexer->position;
}

/* Reads a punctuator by the longest spelling that matches. */
static void
lexer_punctuator(
	struct js_lexer *lexer,
	struct js_token *token)
{
	const struct lexer_punctuator *candidate;
	uint32_t first;
	uint32_t second;
	uint32_t third;
	uint32_t fourth;
	uint32_t length;
	uint32_t index;
	uint32_t unit;
	int punctuator;
	int matches;

	/* The first character decides the group, the second and those after it (looked at only when one follows) the spelling. */
	first = lexer_peek(lexer, 0);
	second = lexer_peek(lexer, 1);
	third = 0;
	fourth = 0;

	/* By the first character: the longest spelling that follows, ending in the shortest. */
	punctuator = JS_P_NONE;
	length = 1;
	switch (first) {
	case '{':
		punctuator = JS_P_LBRACE;
		break;
	case '}':
		punctuator = JS_P_RBRACE;
		break;
	case '(':
		punctuator = JS_P_LPAREN;
		break;
	case ')':
		punctuator = JS_P_RPAREN;
		break;
	case '[':
		punctuator = JS_P_LBRACKET;
		break;
	case ']':
		punctuator = JS_P_RBRACKET;
		break;
	case ';':
		punctuator = JS_P_SEMICOLON;
		break;
	case ',':
		punctuator = JS_P_COMMA;
		break;
	case '~':
		punctuator = JS_P_TILDE;
		break;
	case ':':
		punctuator = JS_P_COLON;
		break;
	case '.':
		punctuator = JS_P_DOT;
		if (second == '.') {
			third = lexer_peek(lexer, 2);
			if (third == '.') {
				punctuator = JS_P_ELLIPSIS;
				length = 3;
			}
		}
		break;
	case '<':
		punctuator = JS_P_LT;
		if (second == '<') {
			third = lexer_peek(lexer, 2);
			punctuator = JS_P_SHL;
			length = 2;
			if (third == '=') {
				punctuator = JS_P_SHL_ASSIGN;
				length = 3;
			}
		} else if (second == '=') {
			punctuator = JS_P_LE;
			length = 2;
		}
		break;
	case '>':
		punctuator = JS_P_GT;
		if (second == '>') {
			third = lexer_peek(lexer, 2);
			punctuator = JS_P_SAR;
			length = 2;
			if (third == '>') {
				fourth = lexer_peek(lexer, 3);
				punctuator = JS_P_SHR;
				length = 3;
				if (fourth == '=') {
					punctuator = JS_P_SHR_ASSIGN;
					length = 4;
				}
			} else if (third == '=') {
				punctuator = JS_P_SAR_ASSIGN;
				length = 3;
			}
		} else if (second == '=') {
			punctuator = JS_P_GE;
			length = 2;
		}
		break;
	case '=':
		punctuator = JS_P_ASSIGN;
		if (second == '=') {
			third = lexer_peek(lexer, 2);
			punctuator = JS_P_EQ;
			length = 2;
			if (third == '=') {
				punctuator = JS_P_STRICT_EQ;
				length = 3;
			}
		} else if (second == '>') {
			punctuator = JS_P_ARROW;
			length = 2;
		}
		break;
	case '!':
		punctuator = JS_P_NOT;
		if (second == '=') {
			third = lexer_peek(lexer, 2);
			punctuator = JS_P_NE;
			length = 2;
			if (third == '=') {
				punctuator = JS_P_STRICT_NE;
				length = 3;
			}
		}
		break;
	case '+':
		punctuator = JS_P_PLUS;
		if (second == '+') {
			punctuator = JS_P_INCREMENT;
			length = 2;
		} else if (second == '=') {
			punctuator = JS_P_PLUS_ASSIGN;
			length = 2;
		}
		break;
	case '-':
		punctuator = JS_P_MINUS;
		if (second == '-') {
			punctuator = JS_P_DECREMENT;
			length = 2;
		} else if (second == '=') {
			punctuator = JS_P_MINUS_ASSIGN;
			length = 2;
		}
		break;
	case '*':
		punctuator = JS_P_STAR;
		if (second == '*') {
			third = lexer_peek(lexer, 2);
			punctuator = JS_P_POWER;
			length = 2;
			if (third == '=') {
				punctuator = JS_P_POWER_ASSIGN;
				length = 3;
			}
		} else if (second == '=') {
			punctuator = JS_P_STAR_ASSIGN;
			length = 2;
		}
		break;
	case '/':
		punctuator = JS_P_SLASH;
		if (second == '=') {
			punctuator = JS_P_SLASH_ASSIGN;
			length = 2;
		}
		break;
	case '%':
		punctuator = JS_P_PERCENT;
		if (second == '=') {
			punctuator = JS_P_PERCENT_ASSIGN;
			length = 2;
		}
		break;
	case '&':
		punctuator = JS_P_AMP;
		if (second == '&') {
			third = lexer_peek(lexer, 2);
			punctuator = JS_P_AND;
			length = 2;
			if (third == '=') {
				punctuator = JS_P_AND_ASSIGN;
				length = 3;
			}
		} else if (second == '=') {
			punctuator = JS_P_AMP_ASSIGN;
			length = 2;
		}
		break;
	case '|':
		punctuator = JS_P_BAR;
		if (second == '|') {
			third = lexer_peek(lexer, 2);
			punctuator = JS_P_OR;
			length = 2;
			if (third == '=') {
				punctuator = JS_P_OR_ASSIGN;
				length = 3;
			}
		} else if (second == '=') {
			punctuator = JS_P_BAR_ASSIGN;
			length = 2;
		}
		break;
	case '^':
		punctuator = JS_P_CARET;
		if (second == '=') {
			punctuator = JS_P_CARET_ASSIGN;
			length = 2;
		}
		break;
	case '?':
		punctuator = JS_P_QUESTION;
		if (second == '?') {
			third = lexer_peek(lexer, 2);
			punctuator = JS_P_NULLISH;
			length = 2;
			if (third == '=') {
				punctuator = JS_P_NULLISH_ASSIGN;
				length = 3;
			}
		} else if (second == '.') {
			/* ?. followed by a digit is ? and a numeral (a ? b ?.5 : c). */
			third = lexer_peek(lexer, 2);
			if (!(third >= '0' && third <= '9')) {
				punctuator = JS_P_OPTIONAL;
				length = 2;
			}
		}
		break;
	default:
		/* Not the first character of any spelling the tree knows: the table, which says the same, has the last word. */
		for (candidate = lexer_punctuators; candidate->text != NULL; candidate++) {
			if ((uint32_t)(unsigned char)candidate->text[0] != first)
				continue;
			length = (uint32_t)strlen(candidate->text);
			matches = 1;
			for (index = 1; index < length; index++) {
				unit = lexer_peek(lexer, index);
				if (unit != (uint32_t)(unsigned char)candidate->text[index]) {
					matches = 0;
					break;
				}
			}
			if (matches) {
				punctuator = candidate->punctuator;
				break;
			}
		}
		break;
	}

	/* Nothing matches. */
	if (punctuator == JS_P_NONE)
		lexer_fail(lexer, "Invalid or unexpected token");

	/* The token. */
	token->kind = JS_TOKEN_PUNCTUATOR;
	token->punctuator = punctuator;
	lexer->position += length;
	token->end = lexer->position;
}

/* Appends units to a token's buffer; a buffer that cannot grow ends the parse (a token is never cut short). */
static void
lexer_append(
	struct js_lexer *lexer,
	struct wb_units *units,
	const uint16_t *source,
	size_t length)
{
	int error;

	/* The units, or no more memory. */
	error = wb_units_append(units, source, length);
	if (error != 0)
		js_fail_out_of_memory(lexer->parser);
}

/* Appends a code point to a token's buffer, as lexer_append does. */
static void
lexer_append_code_point(
	struct js_lexer *lexer,
	struct wb_units *units,
	uint32_t code_point)
{
	int error;

	/* The code point, or no more memory. */
	error = wb_units_append_code_point(units, code_point);
	if (error != 0)
		js_fail_out_of_memory(lexer->parser);
}

/* Gives a token its text: the plain source when it had no escape, else the cooked units copied to the arena. */
static void
lexer_finish(
	struct js_lexer *lexer,
	struct js_token *token,
	struct wb_units *units,
	const uint16_t *plain,
	size_t plain_length)
{
	/* The source's own characters. */
	token->end = lexer->position;
	if (plain != NULL) {
		token->text = plain;
		token->text_length = plain_length;
		return;
	}

	/* A copy of the cooked characters. */
	token->text = js_arena_copy(lexer->parser, units->data, units->length * sizeof(uint16_t));
	token->text_length = units->length;
}

/* Reports a hexadecimal digit's value, or -1. */
static int
lexer_hex(
	uint32_t unit)
{
	/* The digits and the letters in either case. */
	if (unit >= '0' && unit <= '9')
		return (int)(unit - '0');
	if (unit >= 'a' && unit <= 'f')
		return (int)(unit - 'a' + 10U);
	if (unit >= 'A' && unit <= 'F')
		return (int)(unit - 'A' + 10U);

	/* Not a digit. */
	return -1;
}

/* Tells whether a numeral's text has a character. */
static int
lexer_has_char(
	const char *text,
	size_t length,
	char wanted)
{
	const char *found;

	/* The first one, if any. */
	found = memchr(text, wanted, length);
	if (found == NULL)
		return 0;

	/* It has. */
	return 1;
}

/* Tells whether the source or the line ends at the lexer's place. */
static int
lexer_line_ends(
	const struct js_lexer *lexer)
{
	int terminator;

	/* The source's end. */
	if (lexer->position >= lexer->length)
		return 1;

	/* A line terminator. */
	terminator = lexer_is_line_terminator(lexer->source[lexer->position]);

	/* Reports it. */
	return terminator;
}

/*
 * Fails the parse at the current token with V8's words for a token that
 * cannot stand there: "Unexpected end of input", "Unexpected identifier
 * 'NAME'", "Unexpected number", "Unexpected string", "Unexpected template
 * string", "Unexpected strict mode reserved word", and else "Unexpected
 * token 'TEXT'" with the token's text.
 */
void
js_fail_unexpected(
	struct js_parser *parser)
{
	const struct js_token *token;
	const struct js_lexer *lexer;
	char message[sizeof(((struct js_syntax_error *)NULL)->message)];
	const char *words;
	size_t used;
	uint32_t index;
	uint32_t first;
	uint32_t last;
	uint32_t point;
	uint16_t unit;
	int strict;
	int quoted;
	int reserved_sloppy;
	int reserved_strict;
	int reserved;

	/* The kinds that are named without their text. */
	lexer = &parser->lexer;
	token = &lexer->token;
	strict = parser->context.strict;
	words = NULL;
	quoted = 0;
	switch (token->kind) {
	case JS_TOKEN_END:
		words = "Unexpected end of input";
		break;
	case JS_TOKEN_NUMBER:
	case JS_TOKEN_BIGINT:
		words = "Unexpected number";
		break;
	case JS_TOKEN_STRING:
		words = "Unexpected string";
		break;
	case JS_TOKEN_TEMPLATE:
		words = "Unexpected template string";
		break;
	case JS_TOKEN_REGEXP:
		words = "Unexpected regular expression";
		break;
	case JS_TOKEN_IDENTIFIER:
		/* A word reserved in strict code only, a word reserved here, or a name. */
		reserved_sloppy = js_word_is_reserved(token->text, token->text_length, 0);
		reserved_strict = js_token_is_reserved(token, 1);
		reserved = js_token_is_reserved(token, strict);
		if (strict && !reserved_sloppy && reserved_strict) {
			words = "Unexpected strict mode reserved word";
		} else if (reserved) {
			words = "Unexpected token";
			quoted = 1;
		} else {
			words = "Unexpected identifier";
			quoted = 1;
		}
		break;
	case JS_TOKEN_PRIVATE_NAME:
		words = "Unexpected identifier";
		quoted = 1;
		break;
	default:
		words = "Unexpected token";
		quoted = 1;
		break;
	}
	if (!quoted)
		js_fail(parser, words);

	/* The others with their text in quotes (UTF-8, cut short when it does not fit). */
	used = (size_t)snprintf(message, sizeof(message), "%s '", words);
	first = token->start >= lexer->origin ? token->start - lexer->origin : 0U;
	last = token->end >= lexer->origin ? token->end - lexer->origin : first;
	if (last > lexer->length)
		last = lexer->length;
	for (index = first; index < last && used + 6U < sizeof(message); index++) {
		unit = lexer->source[index];
		point = unit;
		if (unit >= 0xD800U && unit < 0xDC00U && index + 1U < last &&
		    lexer->source[index + 1U] >= 0xDC00U && lexer->source[index + 1U] < 0xE000U) {
			point = 0x10000U + (((uint32_t)unit - 0xD800U) << 10) + ((uint32_t)lexer->source[index + 1U] - 0xDC00U);
			index++;
		}
		if (point < 0x80U) {
			message[used++] = (char)point;
		} else if (point < 0x800U) {
			message[used++] = (char)(0xC0U | (point >> 6));
			message[used++] = (char)(0x80U | (point & 0x3FU));
		} else if (point < 0x10000U) {
			message[used++] = (char)(0xE0U | (point >> 12));
			message[used++] = (char)(0x80U | ((point >> 6) & 0x3FU));
			message[used++] = (char)(0x80U | (point & 0x3FU));
		} else {
			message[used++] = (char)(0xF0U | (point >> 18));
			message[used++] = (char)(0x80U | ((point >> 12) & 0x3FU));
			message[used++] = (char)(0x80U | ((point >> 6) & 0x3FU));
			message[used++] = (char)(0x80U | (point & 0x3FU));
		}
	}
	message[used++] = '\'';
	message[used] = '\0';
	js_fail(parser, message);
}

/*
 * Reports V8's words for what a token has that strict code forbids
 * (legacy_octal, JS_LEGACY_OCTAL or JS_LEGACY_DECIMAL): of a number when
 * number is not 0, else of a string.
 */
const char *
js_legacy_octal_message(
	int legacy_octal,
	int number)
{
	/* A number: 01 or 08. */
	if (number) {
		if (legacy_octal == JS_LEGACY_DECIMAL)
			return "strict code cannot hold a decimal number with a leading 0";
		return "strict code cannot hold an octal number with a leading 0";
	}

	/* A string: \8 or \9, or an octal escape. */
	if (legacy_octal == JS_LEGACY_DECIMAL)
		return "strict code cannot hold '\\8' or '\\9'";
	return "strict code cannot hold an octal escape";
}

/* Fails the parse at the lexer's place. */
static void
lexer_fail(
	struct js_lexer *lexer,
	const char *message)
{
	/* The line and the column of the character being read. */
	js_fail_at(lexer->parser, lexer->line, lexer->position - lexer->line_start + 1U, message);
}
