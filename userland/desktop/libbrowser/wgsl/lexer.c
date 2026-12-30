/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a WGSL source into its tokens.
 *
 * The source must be well-formed UTF-8 without U+0000, in its comments as
 * well.  Blanks and comments are dropped, names are told from keywords and
 * reserved words, numbers are read by number.c and the signs are taken the
 * longest first, except that '<' and '>' are read one at a time and left to
 * template.c, which finds the template lists and joins the rest.
 *
 * The first thing that is wrong ends the reading.
 */

#include "wgsl/internal.h"
#include "base/base.h"
#include "js/unicode-props.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The state of one reading of a source. */
struct wgsl_lexer {
	const unsigned char *source;
	size_t length;
	size_t position;
	struct wb_vector tokens;
	struct wgsl_error *error;
	const struct js_property *name_start;
	const struct js_property *name_continue;
};

/* One sign of the punctuation and the kind it reads as. */
struct wgsl_sign {
	const char *text;
	enum wgsl_token_kind kind;
};

/* How a message writes each kind, in the order of the enum; a template bracket reads as the sign it is. */
static const char *const token_names[WGSL_TOKEN_COUNT] = {
	"end of the shader",
	"identifier", "'_'", "integer literal", "float literal",
	"'alias'", "'break'", "'case'", "'const'", "'const_assert'",
	"'continue'", "'continuing'", "'default'", "'diagnostic'", "'discard'",
	"'else'", "'enable'", "'false'", "'fn'", "'for'",
	"'if'", "'let'", "'loop'", "'override'", "'requires'",
	"'return'", "'struct'", "'switch'", "'true'", "'var'",
	"'while'",
	"'&'", "'&&'", "'->'", "'@'", "'/'", "'!'",
	"'['", "']'", "'{'", "'}'",
	"':'", "','", "'='", "'=='", "'!='",
	"'<'", "'<='", "'<<'",
	"'>'", "'>='", "'>>'",
	"'<'", "'>'",
	"'%'", "'-'", "'--'", "'.'",
	"'+'", "'++'", "'|'", "'||'",
	"'('", "')'", "';'", "'*'",
	"'~'", "'^'",
	"'+='", "'-='", "'*='", "'/='",
	"'%='", "'&='", "'|='", "'^='",
	"'<<='", "'>>='"
};

/* The keywords, in the order of the kinds from WGSL_TOKEN_ALIAS. */
static const char *const keyword_words[] = {
	"alias", "break", "case", "const", "const_assert", "continue", "continuing", "default", "diagnostic",
	"discard", "else", "enable", "false", "fn", "for", "if", "let", "loop", "override", "requires", "return",
	"struct", "switch", "true", "var", "while"
};

/* The words the language keeps for itself, in the order of strcmp. */
static const char *const reserved_words[] = {
	"NULL", "Self", "abstract", "active", "alignas", "alignof", "as", "asm", "asm_fragment", "async",
	"attribute", "auto", "await", "become", "cast", "catch", "class", "co_await", "co_return", "co_yield",
	"coherent", "column_major", "common", "compile", "compile_fragment", "concept", "const_cast",
	"consteval", "constexpr", "constinit", "crate", "debugger", "decltype", "delete", "demote",
	"demote_to_helper", "do", "dynamic_cast", "enum", "explicit", "export", "extends", "extern",
	"external", "fallthrough", "filter", "final", "finally", "friend", "from", "fxgroup", "get", "goto",
	"groupshared", "highp", "impl", "implements", "import", "inline", "instanceof", "interface", "layout",
	"lowp", "macro", "macro_rules", "match", "mediump", "meta", "mod", "module", "move", "mut", "mutable",
	"namespace", "new", "nil", "noexcept", "noinline", "nointerpolation", "non_coherent", "noncoherent",
	"noperspective", "null", "nullptr", "of", "operator", "package", "packoffset", "partition", "pass",
	"patch", "pixelfragment", "precise", "precision", "premerge", "priv", "protected", "pub", "public",
	"readonly", "ref", "regardless", "register", "reinterpret_cast", "require", "resource", "restrict",
	"self", "set", "shared", "sizeof", "smooth", "snorm", "static", "static_assert", "static_cast", "std",
	"subroutine", "super", "target", "template", "this", "thread_local", "throw", "trait", "try", "type",
	"typedef", "typeid", "typename", "typeof", "union", "unless", "unorm", "unsafe", "unsized", "use",
	"using", "varying", "virtual", "volatile", "wgsl", "where", "with", "writeonly", "yield"
};

/*
 * The signs, the two-character ones first so that the longest is taken.
 * The signs that begin with '<' or '>' are not joined here.
 */
static const struct wgsl_sign signs[] = {
	{ "&&", WGSL_TOKEN_AND_AND },
	{ "->", WGSL_TOKEN_ARROW },
	{ "==", WGSL_TOKEN_EQUAL },
	{ "!=", WGSL_TOKEN_NOT_EQUAL },
	{ "--", WGSL_TOKEN_MINUS_MINUS },
	{ "++", WGSL_TOKEN_PLUS_PLUS },
	{ "||", WGSL_TOKEN_OR_OR },
	{ "+=", WGSL_TOKEN_PLUS_ASSIGN },
	{ "-=", WGSL_TOKEN_MINUS_ASSIGN },
	{ "*=", WGSL_TOKEN_STAR_ASSIGN },
	{ "/=", WGSL_TOKEN_SLASH_ASSIGN },
	{ "%=", WGSL_TOKEN_PERCENT_ASSIGN },
	{ "&=", WGSL_TOKEN_AND_ASSIGN },
	{ "|=", WGSL_TOKEN_OR_ASSIGN },
	{ "^=", WGSL_TOKEN_CARET_ASSIGN },
	{ "&", WGSL_TOKEN_AND },
	{ "@", WGSL_TOKEN_AT },
	{ "/", WGSL_TOKEN_SLASH },
	{ "!", WGSL_TOKEN_BANG },
	{ "[", WGSL_TOKEN_BRACKET_LEFT },
	{ "]", WGSL_TOKEN_BRACKET_RIGHT },
	{ "{", WGSL_TOKEN_BRACE_LEFT },
	{ "}", WGSL_TOKEN_BRACE_RIGHT },
	{ ":", WGSL_TOKEN_COLON },
	{ ",", WGSL_TOKEN_COMMA },
	{ "=", WGSL_TOKEN_ASSIGN },
	{ "<", WGSL_TOKEN_LESS },
	{ ">", WGSL_TOKEN_GREATER },
	{ "%", WGSL_TOKEN_PERCENT },
	{ "-", WGSL_TOKEN_MINUS },
	{ ".", WGSL_TOKEN_PERIOD },
	{ "+", WGSL_TOKEN_PLUS },
	{ "|", WGSL_TOKEN_OR },
	{ "(", WGSL_TOKEN_PARENTHESIS_LEFT },
	{ ")", WGSL_TOKEN_PARENTHESIS_RIGHT },
	{ ";", WGSL_TOKEN_SEMICOLON },
	{ "*", WGSL_TOKEN_STAR },
	{ "~", WGSL_TOKEN_TILDE },
	{ "^", WGSL_TOKEN_CARET }
};

static int lexer_scan(struct wgsl_lexer *lexer);
static int lexer_next(struct wgsl_lexer *lexer);
static int lexer_character(struct wgsl_lexer *lexer, size_t offset, uint32_t *code_point, size_t *size);
static unsigned char lexer_peek(const struct wgsl_lexer *lexer, size_t ahead);
static int lexer_is_line_break(uint32_t code_point);
static int lexer_is_blank(uint32_t code_point);
static int lexer_line_comment(struct wgsl_lexer *lexer);
static int lexer_block_comment(struct wgsl_lexer *lexer);
static const struct js_property *lexer_property(const char *name);
static int lexer_has(const struct js_property *property, uint32_t code_point);
static int lexer_is_name_start(const struct wgsl_lexer *lexer, uint32_t code_point);
static int lexer_is_name_continue(const struct wgsl_lexer *lexer, uint32_t code_point);
static int lexer_word(struct wgsl_lexer *lexer, size_t first_size);
static int lexer_keyword(const unsigned char *word, size_t length, enum wgsl_token_kind *kind);
static int lexer_is_reserved(const unsigned char *word, size_t length);
static int lexer_number(struct wgsl_lexer *lexer);
static int lexer_sign(struct wgsl_lexer *lexer, uint32_t code_point, size_t size);
static int lexer_push(struct wgsl_lexer *lexer, enum wgsl_token_kind kind, size_t offset, size_t length);

/*
 * Reads a source into its tokens.
 *
 * Gives 0 and an array to be freed by the caller, its last token END; EINVAL
 * with the place and the text of what is wrong in *error; or ENOMEM.  On a
 * failure *tokens and *count are left alone.
 */
int
wgsl_tokens_read(
	const char *source,
	size_t length,
	struct wgsl_token **tokens,
	uint32_t *count,
	struct wgsl_error *error)
{
	struct wgsl_lexer lexer;
	uint32_t found;
	int status;

	/* Refuses a source longer than any shader may be. */
	if (length > WGSL_MAX_SOURCE) {
		wgsl_error_set(error, 0U, 0U, "the shader is longer than 1048576 bytes");
		return EINVAL;
	}

	/* Starts at the first byte with the properties that names are made of. */
	lexer.source = (const unsigned char *)source;
	lexer.length = length;
	lexer.position = 0;
	lexer.error = error;
	lexer.name_start = lexer_property("XID_Start");
	lexer.name_continue = lexer_property("XID_Continue");
	wb_vector_init(&lexer.tokens, sizeof(struct wgsl_token));

	/* Reads the tokens one after another. */
	status = lexer_scan(&lexer);
	if (status != 0) {
		wb_vector_release(&lexer.tokens);
		return status;
	}

	/* Ends the array with the END of the source. */
	status = lexer_push(&lexer, WGSL_TOKEN_END, length, 0U);
	if (status != 0) {
		wb_vector_release(&lexer.tokens);
		return status;
	}

	/* Tells the template lists from the comparisons and shifts. */
	found = (uint32_t)lexer.tokens.count;
	status = wgsl_templates_find(lexer.tokens.items, &found);
	if (status != 0) {
		wb_vector_release(&lexer.tokens);
		return status;
	}

	*tokens = lexer.tokens.items;
	*count = found;

	/* Succeeded: the caller owns the array. */
	return 0;
}

/*
 * Names a kind of token as a message about an error writes it.
 */
const char *
wgsl_token_name(
	enum wgsl_token_kind kind)
{
	/* A value outside the kinds has no name of its own. */
	if ((unsigned)kind >= (unsigned)WGSL_TOKEN_COUNT)
		return "unknown token";

	/* Succeeded: the name in the table. */
	return token_names[kind];
}

/*
 * Tells where a run of bytes of a source is, as a page counts places.
 *
 * offset and bytes are in bytes of the UTF-8 source; the line, the column,
 * the offset and the length of *place count UTF-16 units.  CR LF is one line
 * break.  A run past the end of the source is cut at the end.
 */
void
wgsl_place_of(
	const char *source,
	size_t length,
	uint32_t offset,
	uint32_t bytes,
	struct wgsl_place *place)
{
	const unsigned char *text;
	uint32_t code_point;
	uint32_t units;
	size_t position;
	size_t end;
	size_t size;
	int line_break;

	place->line = 1U;
	place->column = 1U;
	place->offset = 0U;
	place->length = 0U;

	/* Counts the lines, the columns and the units before the run. */
	text = (const unsigned char *)source;
	position = 0;
	while (position < offset && position < length) {
		size = wb_utf8_decode(text + position, length - position, &code_point);
		units = 1U;
		if (code_point >= 0x10000U)
			units = 2U;
		place->offset += units;

		/* The CR of a CR LF leaves the breaking to the LF. */
		line_break = lexer_is_line_break(code_point);
		if (code_point == '\r' && position + 1U < length && text[position + 1U] == '\n')
			line_break = 0;
		if (line_break != 0) {
			place->line++;
			place->column = 1U;
		} else {
			place->column += units;
		}
		position += size;
	}

	/* Counts the units of the run itself. */
	end = (size_t)offset + bytes;
	while (position < end && position < length) {
		size = wb_utf8_decode(text + position, length - position, &code_point);
		units = 1U;
		if (code_point >= 0x10000U)
			units = 2U;
		place->length += units;
		position += size;
	}
}

/*
 * Records what is wrong with a source and the bytes it is about.
 */
void
wgsl_error_set(
	struct wgsl_error *error,
	size_t offset,
	size_t bytes,
	const char *text)
{
	/* The source is at most 1 MiB, so both numbers fit. */
	error->offset = (uint32_t)offset;
	error->length = (uint32_t)bytes;
	snprintf(error->text, sizeof(error->text), "%s", text);
}

/* Reads tokens until the source ends. */
static int
lexer_scan(
	struct wgsl_lexer *lexer)
{
	int status;

	/* Each step consumes at least one byte or fails. */
	while (lexer->position < lexer->length) {
		status = lexer_next(lexer);
		if (status != 0)
			return status;
	}

	/* Succeeded: the source is read. */
	return 0;
}

/* Reads one blank, comment or token at the position. */
static int
lexer_next(
	struct wgsl_lexer *lexer)
{
	uint32_t code_point;
	size_t size;
	unsigned char second;
	int status;
	int blank;
	int digit;
	int starts;

	/* Reads the character that begins what comes next. */
	status = lexer_character(lexer, lexer->position, &code_point, &size);
	if (status != 0)
		return status;

	/* A blank only separates. */
	blank = lexer_is_blank(code_point);
	if (blank != 0) {
		lexer->position += size;
		return 0;
	}

	/* A comment separates as well. */
	second = lexer_peek(lexer, 1U);
	if (code_point == '/' && second == '/') {
		status = lexer_line_comment(lexer);
		return status;
	}
	if (code_point == '/' && second == '*') {
		status = lexer_block_comment(lexer);
		return status;
	}

	/* A number begins with a digit, or a point before a digit. */
	digit = 0;
	if (code_point >= '0' && code_point <= '9')
		digit = 1;
	else if (code_point == '.' && second >= '0' && second <= '9')
		digit = 1;
	if (digit != 0) {
		status = lexer_number(lexer);
		return status;
	}

	/* A name, a keyword or a reserved word. */
	starts = lexer_is_name_start(lexer, code_point);
	if (starts != 0) {
		status = lexer_word(lexer, size);
		return status;
	}

	/* Anything else is a sign or has no place in a shader. */
	status = lexer_sign(lexer, code_point, size);
	return status;
}

/* Decodes the character at an offset, refusing bytes that are no UTF-8 and U+0000. */
static int
lexer_character(
	struct wgsl_lexer *lexer,
	size_t offset,
	uint32_t *code_point,
	size_t *size)
{
	const unsigned char *bytes;
	size_t taken;
	uint32_t value;
	int written;

	bytes = lexer->source + offset;
	taken = wb_utf8_decode(bytes, lexer->length - offset, &value);

	/* A replacement character the source does not spell out stands for malformed bytes. */
	if (value == WB_REPLACEMENT) {
		written = 0;
		if (taken == 3U && bytes[0] == 0xefU && bytes[1] == 0xbfU && bytes[2] == 0xbdU)
			written = 1;
		if (written == 0) {
			wgsl_error_set(lexer->error, offset, taken, "the shader is not valid UTF-8");
			return EINVAL;
		}
	}

	/* A shader may hold no NUL, not even in a comment. */
	if (value == 0U) {
		wgsl_error_set(lexer->error, offset, taken, "a NUL character is not allowed");
		return EINVAL;
	}

	*code_point = value;
	*size = taken;

	/* Succeeded: one character is decoded. */
	return 0;
}

/* Gives the byte so far ahead of the position, or 0 past the end. */
static unsigned char
lexer_peek(
	const struct wgsl_lexer *lexer,
	size_t ahead)
{
	/* A NUL is refused when it is read, so 0 stands for nothing here. */
	if (ahead >= lexer->length - lexer->position)
		return 0;

	/* Succeeded: the byte. */
	return lexer->source[lexer->position + ahead];
}

/* Tells whether a code point ends a line. */
static int
lexer_is_line_break(
	uint32_t code_point)
{
	/* LF, VT, FF and CR, then the next line and the two separators. */
	if (code_point >= 0x0aU && code_point <= 0x0dU)
		return 1;
	if (code_point == 0x85U || code_point == 0x2028U || code_point == 0x2029U)
		return 1;

	/* Any other code point stays on the line. */
	return 0;
}

/* Tells whether a code point is one of the blanks of the language. */
static int
lexer_is_blank(
	uint32_t code_point)
{
	int line_break;

	/* The space, the tab and the two direction marks, besides the line breaks. */
	if (code_point == 0x20U || code_point == 0x09U)
		return 1;
	if (code_point == 0x200eU || code_point == 0x200fU)
		return 1;
	line_break = lexer_is_line_break(code_point);
	return line_break;
}

/* Skips a comment to the next line break, which is left to be read as a blank. */
static int
lexer_line_comment(
	struct wgsl_lexer *lexer)
{
	uint32_t code_point;
	size_t size;
	int status;
	int line_break;

	/* The two slashes, then every character of the line. */
	lexer->position += 2U;
	while (lexer->position < lexer->length) {
		status = lexer_character(lexer, lexer->position, &code_point, &size);
		if (status != 0)
			return status;

		/* The break itself is not part of the comment. */
		line_break = lexer_is_line_break(code_point);
		if (line_break != 0)
			break;
		lexer->position += size;
	}

	/* Succeeded: the comment is skipped. */
	return 0;
}

/* Skips a block comment and the comments nested in it. */
static int
lexer_block_comment(
	struct wgsl_lexer *lexer)
{
	uint32_t code_point;
	size_t start;
	size_t size;
	size_t depth;
	unsigned char first;
	unsigned char second;
	int status;

	/* Counts the openings instead of calling itself, so nesting costs no stack. */
	start = lexer->position;
	lexer->position += 2U;
	depth = 1;
	while (depth > 0) {
		if (lexer->position >= lexer->length) {
			wgsl_error_set(lexer->error, start, 2U, "a block comment is not closed");
			return EINVAL;
		}

		/* An opening or an end is two bytes; every other character is read to be checked. */
		first = lexer_peek(lexer, 0U);
		second = lexer_peek(lexer, 1U);
		if (first == '/' && second == '*') {
			depth++;
			lexer->position += 2U;
		} else if (first == '*' && second == '/') {
			depth--;
			lexer->position += 2U;
		} else {
			status = lexer_character(lexer, lexer->position, &code_point, &size);
			if (status != 0)
				return status;
			lexer->position += size;
		}
	}

	/* Succeeded: the comment is closed. */
	return 0;
}

/* Finds a binary property of Unicode by its name; the tables always have the two asked for. */
static const struct js_property *
lexer_property(
	const char *name)
{
	size_t index;
	int order;

	/* The binary properties are among the first of the sorted table. */
	for (index = 0; index < js_property_count; index++) {
		if (js_properties[index].kind != JS_PROPERTY_BINARY)
			continue;
		order = strcmp(name, &js_property_names[js_properties[index].name]);
		if (order == 0)
			return &js_properties[index];
	}

	/* No property of that name. */
	return NULL;
}

/* Tells whether a code point is in a property's set, by a binary search of its sorted ranges. */
static int
lexer_has(
	const struct js_property *property,
	uint32_t code_point)
{
	const struct js_property_range *range;
	size_t low;
	size_t high;
	size_t middle;

	/* A property the tables lack holds nothing. */
	if (property == NULL)
		return 0;

	/* Halves the ranges until one holds the code point or none is left. */
	low = 0;
	high = property->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		range = &js_property_ranges[property->first + middle];
		if (code_point < range->first)
			high = middle;
		else if (code_point > range->last)
			low = middle + 1U;
		else
			return 1;
	}

	/* No range holds the code point. */
	return 0;
}

/* Tells whether a name may begin with a code point: XID_Start or '_'. */
static int
lexer_is_name_start(
	const struct wgsl_lexer *lexer,
	uint32_t code_point)
{
	int has;

	/* The ASCII characters are answered without the tables. */
	if (code_point == '_')
		return 1;
	if (code_point >= 'a' && code_point <= 'z')
		return 1;
	if (code_point >= 'A' && code_point <= 'Z')
		return 1;
	if (code_point < 0x80U)
		return 0;

	/* Succeeded: the answer of the tables. */
	has = lexer_has(lexer->name_start, code_point);
	return has;
}

/* Tells whether a name may go on with a code point: XID_Continue. */
static int
lexer_is_name_continue(
	const struct wgsl_lexer *lexer,
	uint32_t code_point)
{
	int has;
	int starts;

	/* The ASCII characters are answered without the tables. */
	if (code_point < 0x80U) {
		starts = lexer_is_name_start(lexer, code_point);
		if (starts != 0)
			return 1;
		if (code_point >= '0' && code_point <= '9')
			return 1;
		return 0;
	}

	/* Succeeded: the answer of the tables. */
	has = lexer_has(lexer->name_continue, code_point);
	return has;
}

/* Reads a name and tells a keyword or a reserved word from an identifier. */
static int
lexer_word(
	struct wgsl_lexer *lexer,
	size_t first_size)
{
	char text[WGSL_ERROR_TEXT];
	const unsigned char *word;
	enum wgsl_token_kind kind;
	uint32_t code_point;
	size_t start;
	size_t length;
	size_t size;
	int status;
	int continues;
	int keyword;
	int reserved;

	/* Takes the characters that continue the name. */
	start = lexer->position;
	lexer->position += first_size;
	while (lexer->position < lexer->length) {
		status = lexer_character(lexer, lexer->position, &code_point, &size);
		if (status != 0)
			return status;

		/* The first other character ends the name. */
		continues = lexer_is_name_continue(lexer, code_point);
		if (continues == 0)
			break;
		lexer->position += size;
	}
	word = lexer->source + start;
	length = lexer->position - start;

	/* A lone underscore is its own token, and two begin no name. */
	if (length == 1U && word[0] == '_') {
		status = lexer_push(lexer, WGSL_TOKEN_UNDERSCORE, start, length);
		return status;
	}
	if (length >= 2U && word[0] == '_' && word[1] == '_') {
		wgsl_error_set(lexer->error, start, length, "a name cannot begin with two underscores");
		return EINVAL;
	}

	/* A keyword is a kind of its own. */
	keyword = lexer_keyword(word, length, &kind);
	if (keyword != 0) {
		status = lexer_push(lexer, kind, start, length);
		return status;
	}

	/* A reserved word may not be used; they are short ASCII words, safe to quote. */
	reserved = lexer_is_reserved(word, length);
	if (reserved != 0) {
		snprintf(text, sizeof(text), "'%.*s' is a reserved word", (int)length, (const char *)word);
		wgsl_error_set(lexer->error, start, length, text);
		return EINVAL;
	}

	/* Succeeded: an identifier. */
	status = lexer_push(lexer, WGSL_TOKEN_IDENTIFIER, start, length);
	return status;
}

/* Finds the keyword a word is, if it is one. */
static int
lexer_keyword(
	const unsigned char *word,
	size_t length,
	enum wgsl_token_kind *kind)
{
	size_t index;
	size_t size;
	int order;

	/* The words are few, so each is tried in turn. */
	for (index = 0; index < sizeof(keyword_words) / sizeof(keyword_words[0]); index++) {
		size = strlen(keyword_words[index]);
		if (size != length)
			continue;
		order = memcmp(word, keyword_words[index], length);
		if (order == 0) {
			*kind = (enum wgsl_token_kind)(WGSL_TOKEN_ALIAS + index);
			return 1;
		}
	}

	/* The word is no keyword. */
	return 0;
}

/* Tells whether a word is reserved, by a binary search of the sorted words. */
static int
lexer_is_reserved(
	const unsigned char *word,
	size_t length)
{
	size_t low;
	size_t high;
	size_t middle;
	size_t size;
	size_t shared;
	int order;

	/* Halves the words until the word is met or none is left. */
	low = 0;
	high = sizeof(reserved_words) / sizeof(reserved_words[0]);
	while (low < high) {
		middle = low + (high - low) / 2U;
		size = strlen(reserved_words[middle]);

		/* The shared bytes decide, and then the shorter comes first. */
		shared = size;
		if (length < shared)
			shared = length;
		order = memcmp(word, reserved_words[middle], shared);
		if (order == 0 && length < size)
			order = -1;
		if (order == 0 && length > size)
			order = 1;

		/* Goes on in the half that can hold the word. */
		if (order < 0)
			high = middle;
		else if (order > 0)
			low = middle + 1U;
		else
			return 1;
	}

	/* The word is not reserved. */
	return 0;
}

/* Reads a number and refuses one that runs into a name or a digit. */
static int
lexer_number(
	struct wgsl_lexer *lexer)
{
	struct wgsl_token token;
	uint32_t code_point;
	size_t end;
	size_t size;
	int status;
	int continues;

	/* Measures and computes the number. */
	status = wgsl_number_read((const char *)lexer->source, lexer->length, lexer->position, &token, lexer->error);
	if (status != 0)
		return status;

	/* What follows a number must not continue it, as in 12a or 1u5. */
	end = lexer->position + token.length;
	if (end < lexer->length) {
		status = lexer_character(lexer, end, &code_point, &size);
		if (status != 0)
			return status;

		/* The error covers the number and the character it runs into. */
		continues = lexer_is_name_continue(lexer, code_point);
		if (continues != 0) {
			wgsl_error_set(lexer->error, lexer->position, end + size - lexer->position, "a number cannot run into a letter or a digit");
			return EINVAL;
		}
	}

	/* Keeps the token with its value. */
	status = wb_vector_push(&lexer->tokens, &token);
	if (status != 0)
		return status;
	lexer->position = end;

	/* Succeeded: the number is read. */
	return 0;
}

/* Reads a sign, the longest that the source spells. */
static int
lexer_sign(
	struct wgsl_lexer *lexer,
	uint32_t code_point,
	size_t size)
{
	char text[WGSL_ERROR_TEXT];
	size_t index;
	size_t length;
	size_t left;
	int order;
	int status;

	/* The table lists the longer signs first. */
	left = lexer->length - lexer->position;
	for (index = 0; index < sizeof(signs) / sizeof(signs[0]); index++) {
		length = strlen(signs[index].text);
		if (length > left)
			continue;
		order = memcmp(lexer->source + lexer->position, signs[index].text, length);
		if (order != 0)
			continue;

		status = lexer_push(lexer, signs[index].kind, lexer->position, length);
		if (status != 0)
			return status;
		lexer->position += length;

		/* Succeeded: the sign is read. */
		return 0;
	}

	/* The character is named by its number, so that no control character is quoted. */
	snprintf(text, sizeof(text), "unexpected character U+%04X", (unsigned)code_point);
	wgsl_error_set(lexer->error, lexer->position, size, text);
	return EINVAL;
}

/* Appends a token that carries no value. */
static int
lexer_push(
	struct wgsl_lexer *lexer,
	enum wgsl_token_kind kind,
	size_t offset,
	size_t length)
{
	struct wgsl_token token;
	int status;

	/* Fills the token with its place and no number. */
	memset(&token, 0, sizeof(token));
	token.kind = kind;
	token.suffix = WGSL_SUFFIX_NONE;
	token.offset = (uint32_t)offset;
	token.length = (uint32_t)length;

	/* Succeeded or out of memory: the array's answer. */
	status = wb_vector_push(&lexer->tokens, &token);
	return status;
}
