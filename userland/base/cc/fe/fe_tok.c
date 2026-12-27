/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tokens of the parser from preprocessing tokens (translation phases 5 to 7
 * of C90 5.1.1.2): keywords, integer and floating constants with their
 * types, character constants and concatenated string literals with their
 * element values in the target's representation.
 *
 * Keywords are recognized by comparing interned spellings by pointer.
 * Floating constants are converted with the exact software arithmetic, so
 * the values do not depend on the host.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/*
 * The largest value of one element of a narrow character constant or
 * string literal: an unsigned char.
 */
#define NARROW_ELEMENT_MAX	255U

/*
 * The most spellings the keyword table can hold: the entries of
 * keyword_table at their most (all keywords of the widest standard).
 */
#define KEYWORD_SPELLING_MAX	(FE_KW_COUNT * 2)

/*
 * Which standards accept a keyword spelling.
 */
enum keyword_level {
	KW_LEVEL_ALL,		/* every standard (the extensions of C89 included) */
	KW_LEVEL_C99,		/* C99 and later */
	KW_LEVEL_C11,		/* C11 and later */
	KW_LEVEL_C23,		/* C23 and later */
	KW_LEVEL_BOOL		/* C99 and later, and C89 when options->allow_bool */
};

/*
 * One spelling of a keyword with the standards that accept it.
 */
struct keyword_entry {
	const char *text;
	enum fe_keyword keyword;
	enum keyword_level level;
};

/*
 * One punctuator with its spelling.
 */
struct punct_entry {
	const char *text;
	enum fe_punct punct;
};

/*
 * Every keyword spelling of C90 6.1.1, the extensions that zedBSD's headers
 * use, and the keywords of the later standards.  Constant for the life of
 * the program; fe_lexer_init interns the entries a standard accepts.
 *
 * Values referenced: [C23] 6.4.1 (the keywords and, in paragraph 3, the
 * alternative spellings _Bool, _Alignas, _Alignof, _Static_assert and
 * _Thread_local of bool, alignas, alignof, static_assert and thread_local),
 * 6.4.4.6 (true and false), 6.7.3.6 (typeof and typeof_unqual), 6.7.3.1
 * (_BitInt and the decimal floating types).
 */
static const struct keyword_entry keyword_table[] = {
	{ "auto", FE_KW_AUTO, KW_LEVEL_ALL },
	{ "break", FE_KW_BREAK, KW_LEVEL_ALL },
	{ "case", FE_KW_CASE, KW_LEVEL_ALL },
	{ "char", FE_KW_CHAR, KW_LEVEL_ALL },
	{ "const", FE_KW_CONST, KW_LEVEL_ALL },
	{ "continue", FE_KW_CONTINUE, KW_LEVEL_ALL },
	{ "default", FE_KW_DEFAULT, KW_LEVEL_ALL },
	{ "do", FE_KW_DO, KW_LEVEL_ALL },
	{ "double", FE_KW_DOUBLE, KW_LEVEL_ALL },
	{ "else", FE_KW_ELSE, KW_LEVEL_ALL },
	{ "enum", FE_KW_ENUM, KW_LEVEL_ALL },
	{ "extern", FE_KW_EXTERN, KW_LEVEL_ALL },
	{ "float", FE_KW_FLOAT, KW_LEVEL_ALL },
	{ "for", FE_KW_FOR, KW_LEVEL_ALL },
	{ "goto", FE_KW_GOTO, KW_LEVEL_ALL },
	{ "if", FE_KW_IF, KW_LEVEL_ALL },
	{ "int", FE_KW_INT, KW_LEVEL_ALL },
	{ "long", FE_KW_LONG, KW_LEVEL_ALL },
	{ "register", FE_KW_REGISTER, KW_LEVEL_ALL },
	{ "return", FE_KW_RETURN, KW_LEVEL_ALL },
	{ "short", FE_KW_SHORT, KW_LEVEL_ALL },
	{ "signed", FE_KW_SIGNED, KW_LEVEL_ALL },
	{ "sizeof", FE_KW_SIZEOF, KW_LEVEL_ALL },
	{ "static", FE_KW_STATIC, KW_LEVEL_ALL },
	{ "struct", FE_KW_STRUCT, KW_LEVEL_ALL },
	{ "switch", FE_KW_SWITCH, KW_LEVEL_ALL },
	{ "typedef", FE_KW_TYPEDEF, KW_LEVEL_ALL },
	{ "union", FE_KW_UNION, KW_LEVEL_ALL },
	{ "unsigned", FE_KW_UNSIGNED, KW_LEVEL_ALL },
	{ "void", FE_KW_VOID, KW_LEVEL_ALL },
	{ "volatile", FE_KW_VOLATILE, KW_LEVEL_ALL },
	{ "while", FE_KW_WHILE, KW_LEVEL_ALL },
	{ "restrict", FE_KW_RESTRICT, KW_LEVEL_C99 },
	{ "__restrict", FE_KW_RESTRICT, KW_LEVEL_ALL },
	{ "__restrict__", FE_KW_RESTRICT, KW_LEVEL_ALL },
	{ "inline", FE_KW_INLINE, KW_LEVEL_ALL },
	{ "__inline", FE_KW_INLINE, KW_LEVEL_ALL },
	{ "__inline__", FE_KW_INLINE, KW_LEVEL_ALL },
	{ "_Static_assert", FE_KW_STATIC_ASSERT, KW_LEVEL_ALL },
	{ "__attribute__", FE_KW_ATTRIBUTE, KW_LEVEL_ALL },
	{ "__attribute", FE_KW_ATTRIBUTE, KW_LEVEL_ALL },
	{ "__extension__", FE_KW_EXTENSION, KW_LEVEL_ALL },
	{ "_Bool", FE_KW_BOOL, KW_LEVEL_BOOL },
	{ "__signed", FE_KW_SIGNED_ALT, KW_LEVEL_ALL },
	{ "__signed__", FE_KW_SIGNED_ALT, KW_LEVEL_ALL },
	{ "__const", FE_KW_CONST_ALT, KW_LEVEL_ALL },
	{ "__const__", FE_KW_CONST_ALT, KW_LEVEL_ALL },
	{ "__volatile", FE_KW_VOLATILE_ALT, KW_LEVEL_ALL },
	{ "__volatile__", FE_KW_VOLATILE_ALT, KW_LEVEL_ALL },
	{ "__builtin_va_list", FE_KW_VA_LIST, KW_LEVEL_ALL },
	{ "__builtin_va_start", FE_KW_VA_START, KW_LEVEL_ALL },
	{ "__builtin_va_arg", FE_KW_VA_ARG, KW_LEVEL_ALL },
	{ "__builtin_va_end", FE_KW_VA_END, KW_LEVEL_ALL },
	{ "__builtin_va_copy", FE_KW_VA_COPY, KW_LEVEL_ALL },
	{ "__builtin_offsetof", FE_KW_OFFSETOF, KW_LEVEL_ALL },
	{ "__builtin_types_compatible_p", FE_KW_TYPES_COMPATIBLE_P, KW_LEVEL_ALL },
	{ "__asm__", FE_KW_ASM, KW_LEVEL_ALL },
	{ "__asm", FE_KW_ASM, KW_LEVEL_ALL },
	{ "_Complex", FE_KW_COMPLEX, KW_LEVEL_C99 },
	{ "_Alignas", FE_KW_ALIGNAS, KW_LEVEL_C11 },
	{ "_Alignof", FE_KW_ALIGNOF, KW_LEVEL_C11 },
	{ "_Atomic", FE_KW_ATOMIC, KW_LEVEL_C11 },
	{ "_Generic", FE_KW_GENERIC, KW_LEVEL_C99 },
	{ "_Noreturn", FE_KW_NORETURN, KW_LEVEL_C11 },
	{ "_Thread_local", FE_KW_THREAD_LOCAL, KW_LEVEL_C11 },
	{ "__thread", FE_KW_THREAD_LOCAL, KW_LEVEL_ALL },
	{ "bool", FE_KW_BOOL, KW_LEVEL_C23 },
	{ "true", FE_KW_TRUE, KW_LEVEL_C23 },
	{ "false", FE_KW_FALSE, KW_LEVEL_C23 },
	{ "alignas", FE_KW_ALIGNAS, KW_LEVEL_C23 },
	{ "alignof", FE_KW_ALIGNOF, KW_LEVEL_C23 },
	{ "__alignof__", FE_KW_ALIGNOF, KW_LEVEL_ALL },
	{ "__alignof", FE_KW_ALIGNOF, KW_LEVEL_ALL },
	{ "static_assert", FE_KW_STATIC_ASSERT, KW_LEVEL_C23 },
	{ "thread_local", FE_KW_THREAD_LOCAL, KW_LEVEL_C23 },
	{ "nullptr", FE_KW_NULLPTR, KW_LEVEL_C23 },
	{ "typeof", FE_KW_TYPEOF, KW_LEVEL_C23 },
	{ "typeof_unqual", FE_KW_TYPEOF_UNQUAL, KW_LEVEL_C23 },
	{ "constexpr", FE_KW_CONSTEXPR, KW_LEVEL_C23 },
	{ "_BitInt", FE_KW_BITINT, KW_LEVEL_C23 },
	{ "_Decimal32", FE_KW_DECIMAL32, KW_LEVEL_C23 },
	{ "_Decimal64", FE_KW_DECIMAL64, KW_LEVEL_C23 },
	{ "_Decimal128", FE_KW_DECIMAL128, KW_LEVEL_C23 },
	{ "__typeof__", FE_KW_TYPEOF, KW_LEVEL_ALL },
	{ "__typeof", FE_KW_TYPEOF, KW_LEVEL_ALL },
	{ "__typeof_unqual__", FE_KW_TYPEOF_UNQUAL, KW_LEVEL_ALL },
	{ "__typeof_unqual", FE_KW_TYPEOF_UNQUAL, KW_LEVEL_ALL },
	{ "__real__", FE_KW_REAL, KW_LEVEL_ALL },
	{ "__real", FE_KW_REAL, KW_LEVEL_ALL },
	{ "__imag__", FE_KW_IMAG, KW_LEVEL_ALL },
	{ "__imag", FE_KW_IMAG, KW_LEVEL_ALL },
	{ "__label__", FE_KW_LABEL, KW_LEVEL_ALL },
	{ "__int128", FE_KW_INT128, KW_LEVEL_ALL },
	{ "__auto_type", FE_KW_AUTO_TYPE, KW_LEVEL_ALL }
};

/*
 * Every punctuator of C90 6.1.5 and 6.1.6 that reaches the parser, with
 * its spelling.  Constant for the life of the program.
 *
 * Values referenced: [C23] 6.4.6 paragraph 1 (the punctuator ::, which the
 * preprocessor makes one token only in C23).
 */
static const struct punct_entry punct_table[] = {
	{ "[", FE_P_LBRACKET },
	{ "]", FE_P_RBRACKET },
	{ "(", FE_P_LPAREN },
	{ ")", FE_P_RPAREN },
	{ "{", FE_P_LBRACE },
	{ "}", FE_P_RBRACE },
	{ ".", FE_P_DOT },
	{ "->", FE_P_ARROW },
	{ "++", FE_P_INC },
	{ "--", FE_P_DEC },
	{ "&", FE_P_AMP },
	{ "*", FE_P_STAR },
	{ "+", FE_P_PLUS },
	{ "-", FE_P_MINUS },
	{ "~", FE_P_TILDE },
	{ "!", FE_P_BANG },
	{ "/", FE_P_SLASH },
	{ "%", FE_P_PERCENT },
	{ "<<", FE_P_SHL },
	{ ">>", FE_P_SHR },
	{ "<", FE_P_LT },
	{ ">", FE_P_GT },
	{ "<=", FE_P_LE },
	{ ">=", FE_P_GE },
	{ "==", FE_P_EQ },
	{ "!=", FE_P_NE },
	{ "^", FE_P_CARET },
	{ "|", FE_P_PIPE },
	{ "&&", FE_P_ANDAND },
	{ "||", FE_P_OROR },
	{ "?", FE_P_QUESTION },
	{ ":", FE_P_COLON },
	{ "=", FE_P_ASSIGN },
	{ "*=", FE_P_MUL_ASSIGN },
	{ "/=", FE_P_DIV_ASSIGN },
	{ "%=", FE_P_MOD_ASSIGN },
	{ "+=", FE_P_ADD_ASSIGN },
	{ "-=", FE_P_SUB_ASSIGN },
	{ "<<=", FE_P_SHL_ASSIGN },
	{ ">>=", FE_P_SHR_ASSIGN },
	{ "&=", FE_P_AND_ASSIGN },
	{ "^=", FE_P_XOR_ASSIGN },
	{ "|=", FE_P_OR_ASSIGN },
	{ ",", FE_P_COMMA },
	{ ";", FE_P_SEMICOLON },
	{ "...", FE_P_ELLIPSIS },
	{ "::", FE_P_COLONCOLON }
};

static int lexer_read_pp(struct fe_lexer *lexer, struct pp_token *token);
static int lexer_produce(struct fe_lexer *lexer, struct fe_token *token);
static struct fe_pragma *collect_pragma(struct fe_lexer *lexer, const struct pp_token *begin);
static void keyword_add(struct fe_lexer *lexer, const char *text, enum fe_keyword keyword);
static enum fe_keyword keyword_lookup(const struct fe_lexer *lexer, const char *spelling, int from_system_header);
static enum fe_punct punct_lookup(const char *spelling, size_t length);
static int integer_suffix(const char *text, size_t length, int allow_bitint, int *is_unsigned, unsigned *long_count, int *is_bitint);
static unsigned bit_length(uint64_t value);
static enum fe_int_const_type integer_type(const struct zc_target *target, enum fe_standard standard, uint64_t value, int is_decimal, int is_unsigned, unsigned long_count, int *fits);
static int float_syntax(const char *text, size_t length, size_t *mantissa_length, enum fe_float_const_type *type);
static int decode_escape(struct fe_lexer *lexer, const char **cursor, const char *end, uint64_t limit, uint64_t *value, const struct zc_loc *loc);
static int decode_literal(struct fe_lexer *lexer, const struct pp_token *pp_token, enum fe_char_kind kind, struct zc_vec *elements);
static int literal_is_closed(const char *cursor, const char *end);
static enum fe_char_kind literal_kind(const struct pp_token *pp_token);
static unsigned literal_element_size(const struct zc_target *target, enum fe_char_kind kind);
static uint64_t literal_element_limit(const struct zc_target *target, enum fe_char_kind kind);
static int decode_utf8(const char **cursor, const char *end, uint64_t *code_point);
static int read_ucn(const char **cursor, const char *end, uint64_t *code_point);
static int ucn_is_forbidden(uint64_t code_point, enum fe_standard standard);
static unsigned encode_utf8(uint64_t code_point, unsigned char bytes[4]);
static int push_ucn_elements(struct fe_lexer *lexer, const struct zc_loc *loc, enum fe_char_kind kind, uint64_t limit, uint64_t code_point, struct zc_vec *elements);
static const char *identifier_spelling(struct fe_lexer *lexer, const struct pp_token *pp_token, size_t *length);
static uint64_t signed_limit(const struct zc_target *target, enum zc_ctype ctype);
static uint64_t unsigned_limit(const struct zc_target *target, enum zc_ctype ctype);
static int parse_hex_float(struct fe_lexer *lexer, const struct pp_token *pp_token, struct fe_token *token);
static int decode_ucn(struct fe_lexer *lexer, const char **cursor, const char *end, uint64_t *code_point, const struct zc_loc *loc);
static int encode_utf16(uint64_t code_point, struct zc_vec *elements);
static int keyword_accepted(const struct fe_options *options, enum keyword_level level);
static void token_begin(struct fe_token *token, const struct pp_token *pp_token, enum fe_token_kind kind);
static void token_set_zero_int(struct fe_token *token);
static int convert_integer(struct fe_lexer *lexer, const struct pp_token *pp_token, struct fe_token *token);
static int convert_float(struct fe_lexer *lexer, const struct pp_token *pp_token, struct fe_token *token);
static int strip_digit_separators(struct fe_lexer *lexer, const struct pp_token *pp_token, int is_hex, int is_float, struct pp_token *stripped);
static int has_decimal_float_suffix(const char *text, size_t length);
static int imaginary_suffix(const char *text, size_t length, int is_float, size_t *position);
static int separator_digit(int character, int is_hex_digit);
static int parse_binary_digits(const char *digits, size_t length, uint64_t *value);
static int hex_digit_value(int character);
static int int_const_type_is_signed(enum fe_int_const_type type);
static enum zc_ctype int_const_type_ctype(enum fe_int_const_type type);
static const char *punct_text(enum fe_punct punct);
static void diagnose_stray_character(struct fe_lexer *lexer, const struct pp_token *pp_token);
static void write_elements(const struct zc_vec *elements, unsigned element_size, int big_endian, unsigned char *bytes);

/*
 * Initializes a token source over pp and interns the keyword spellings of the selected standard in the preprocessor's table.
 *
 * A name is a keyword exactly when its interned spelling is in the table
 * built here, so the parser tells keywords from names by comparing
 * pointers.
 */
void
fe_lexer_init(
	struct fe_lexer *lexer,
	struct pp_state *pp,
	struct zc_arena *arena,
	const struct zc_target *target,
	const struct fe_options *options,
	struct zc_diag *diag)
{
	unsigned entry_count;
	unsigned index;
	int accepted;

	/* Starts from an empty lookahead and an empty keyword table. */
	memset(lexer, 0, sizeof(*lexer));
	lexer->pp = pp;
	lexer->arena = arena;
	lexer->diag = diag;
	lexer->target = target;
	lexer->options = options;

	/* Interns the spellings the selected standard accepts. */
	entry_count = (unsigned)(sizeof(keyword_table) / sizeof(keyword_table[0]));
	for (index = 0; index < entry_count; index++) {
		accepted = keyword_accepted(options, keyword_table[index].level);
		if (accepted == 0)
			continue;

		keyword_add(lexer, keyword_table[index].text, keyword_table[index].keyword);
	}
}

/*
 * Returns the token at distance (0 is the current token), reading more of the preprocessor's output as needed.
 *
 * Distance 0..3.  After the end of the input every distance gives a token
 * of kind FE_T_EOF.  The pointer stays valid until the next fe_advance.
 */
const struct fe_token *
fe_peek(
	struct fe_lexer *lexer,
	unsigned distance)
{
	unsigned slot;
	int status;

	/* Refuses a distance the four-token ring cannot hold. */
	if (distance > 3)
		zc_internal_error(__FILE__, __LINE__, "lookahead distance is more than 3");

	/* Reads tokens until the ring holds the one asked for. */
	while (lexer->ahead_count <= distance) {
		slot = (lexer->ahead_start + lexer->ahead_count) % 4;
		status = lexer_produce(lexer, &lexer->ahead[slot]);
		if (status == 0)
			zc_internal_error(__FILE__, __LINE__, "no token was produced");

		lexer->ahead_count++;
	}

	/* Succeeded: the token is in the ring. */
	slot = (lexer->ahead_start + distance) % 4;
	return &lexer->ahead[slot];
}

/*
 * Consumes the current token.
 */
void
fe_advance(
	struct fe_lexer *lexer)
{
	const struct fe_token *token;
	struct fe_pragma *pragma;

	/* Makes sure there is a current token to drop. */
	token = fe_peek(lexer, 0);

	/* An options pragma may stand before any token and waits for the next declaration it applies to. */
	fe_lexer_take_options(lexer);

	/* A pragma no entry processed has no place here: says so once and marks it as handled. */
	for (pragma = token->pragmas; pragma != NULL; pragma = pragma->next) {
		if (pragma->claimed != 0)
			continue;

		fe_pragma_claim(lexer, pragma);
		if (pragma->kind == FE_PRAGMA_OMP)
			zc_error(lexer->diag, &pragma->loc, "OpenMP directive cannot appear here");
		else
			zc_warning(lexer->diag, &pragma->loc, "pragma ignored here");
	}

	/* Moves the ring past it. */
	lexer->ahead_start = (lexer->ahead_start + 1) % 4;
	lexer->ahead_count--;
}

/*
 * Consumes the current token when it is the punctuator, returning 1; otherwise leaves it and returns 0.
 */
int
fe_accept_punct(
	struct fe_lexer *lexer,
	enum fe_punct punct)
{
	const struct fe_token *token;

	/* Looks at the current token. */
	token = fe_peek(lexer, 0);

	/* Anything but the wanted punctuator stays where it is. */
	if (token->kind != FE_T_PUNCT)
		return 0;
	if (token->punct != punct)
		return 0;

	/* Consumes the match. */
	fe_advance(lexer);

	/* Succeeded: the punctuator was there and is consumed. */
	return 1;
}

/*
 * Consumes the punctuator, or diagnoses that it is missing and returns 0 without consuming anything.
 */
int
fe_expect_punct(
	struct fe_lexer *lexer,
	enum fe_punct punct,
	const char *context)
{
	const struct fe_token *token;
	int accepted;

	/* Takes the punctuator when it is the current token. */
	accepted = fe_accept_punct(lexer, punct);
	if (accepted != 0)
		return 1;

	/* Reports what was wanted, at the token that is there instead. */
	token = fe_peek(lexer, 0);
	zc_error(lexer->diag, &token->loc, "expected '%s' after %s", punct_text(punct), context);

	/* Reports the punctuator as missing. */
	return 0;
}

/*
 * Consumes the current token when it is the keyword, returning 1; otherwise leaves it and returns 0.
 */
int
fe_accept_keyword(
	struct fe_lexer *lexer,
	enum fe_keyword keyword)
{
	const struct fe_token *token;

	/* Looks at the current token. */
	token = fe_peek(lexer, 0);

	/* Anything but the wanted keyword stays where it is. */
	if (token->kind != FE_T_KEYWORD)
		return 0;
	if (token->keyword != keyword)
		return 0;

	/* Consumes the match. */
	fe_advance(lexer);

	/* Succeeded: the keyword was there and is consumed. */
	return 1;
}

/*
 * Converts a pp-number to an integer or floating constant token (C90 6.1.3.1, 6.1.3.2): 1, or 0 after a diagnostic.
 *
 * Procedure referenced: [C90] 6.1.3.1 (floating constants), 6.1.3.2 (integer constants);
 * [C23] 6.4.4.2 (the binary prefix 0b and 0B, and the digit separator '
 * between two digits of a digit sequence) and 6.4.4.3 (the digit separator in
 * the digit sequences of a floating constant).
 *
 * A failed conversion leaves an int constant of value 0, so the parser can
 * go on.
 */
int
fe_convert_pp_number(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	struct fe_token *token)
{
	struct pp_token plain;
	const char *text;
	size_t length;
	size_t index;
	int is_hex;
	int is_binary;
	int is_float;
	int has_separator;
	int is_imaginary;
	int status;
	int character;
	size_t position;
	char *copy;

	/* Starts the token as an int constant; the conversion changes it when the number is a float. */
	token_begin(token, pp_token, FE_T_INT_CONST);

	text = pp_token->spelling;
	length = pp_token->length;

	/* A hexadecimal number starts with 0x or 0X, a binary one with 0b or 0B. */
	is_hex = 0;
	is_binary = 0;
	if (length >= 2 && text[0] == '0') {
		if (text[1] == 'x' || text[1] == 'X')
			is_hex = 1;
		else if (text[1] == 'b' || text[1] == 'B')
			is_binary = 1;
	}

	/*
	 * A number is a floating constant when it has a decimal point, a
	 * decimal exponent, or a hexadecimal binary exponent.  The letter e is
	 * a digit in a hexadecimal number, so it does not count there, and a
	 * binary constant has no exponent.
	 */
	is_float = 0;
	has_separator = 0;
	for (index = 0; index < length; index++) {
		character = (unsigned char)text[index];
		if (character == '\'')
			has_separator = 1;
		else if (character == '.')
			is_float = 1;
		else if (is_hex == 0 && is_binary == 0 && (character == 'e' || character == 'E'))
			is_float = 1;
		else if (is_hex != 0 && (character == 'p' || character == 'P'))
			is_float = 1;
	}

	/* The digit separators are taken out of the digits, which the conversions below read. */
	plain = *pp_token;
	if (has_separator != 0) {
		status = strip_digit_separators(lexer, pp_token, is_hex, is_float, &plain);
		if (status == 0) {
			token_set_zero_int(token);
			return 0;
		}
	}

	/*
	 * The GNU imaginary suffix is taken out of the text, so the
	 * conversions below read the constant without it.  This compiler has
	 * no complex integer types, so only a floating constant takes it.
	 */
	is_imaginary = imaginary_suffix(plain.spelling, plain.length, is_float, &position);
	if (is_imaginary != 0) {
		if (is_float == 0) {
			zc_error(lexer->diag, &pp_token->loc, "imaginary integer constant \"%s\" is not supported", text);
			token_set_zero_int(token);
			return 0;
		}

		copy = zc_arena_alloc(lexer->arena, plain.length, 1);
		memcpy(copy, plain.spelling, position);
		memcpy(copy + position, plain.spelling + position + 1, plain.length - position - 1);
		copy[plain.length - 1] = '\0';
		plain.spelling = copy;
		plain.length = plain.length - 1;
	}

	/* A hexadecimal floating constant is a C99 feature. */
	if (is_float != 0 && is_hex != 0) {
		if (lexer->options->standard == FE_STD_C89) {
			zc_error(lexer->diag, &pp_token->loc, "hexadecimal floating constant \"%s\" requires C99", text);
			token_set_zero_int(token);
			return 0;
		}

		status = parse_hex_float(lexer, &plain, token);
		token->spelling = pp_token->spelling;
		token->length = pp_token->length;
		if (status == 0)
			return 0;

		token->imaginary = is_imaginary;

		/* Succeeded: the hexadecimal floating constant is converted. */
		return 1;
	}

	/* Converts a decimal floating constant. */
	if (is_float != 0) {
		status = convert_float(lexer, &plain, token);
		token->spelling = pp_token->spelling;
		token->length = pp_token->length;
		if (status == 0)
			return 0;

		token->imaginary = is_imaginary;

		/* Succeeded: the floating constant is converted. */
		return 1;
	}

	/* Converts an integer constant. */
	status = convert_integer(lexer, &plain, token);
	token->spelling = pp_token->spelling;
	token->length = pp_token->length;
	if (status == 0)
		return 0;

	/* Succeeded: the integer constant is converted. */
	return 1;
}

/*
 * Converts a character constant to its value (C90 6.1.3.4): 1, or 0 after a diagnostic.
 *
 * Procedure referenced: [C90] 6.1.3.4 (character constants); [C17] 6.4.4.4p10 and p11 (the u and U constants and their implementation-defined values);
 * [C23] 6.4.4.5p9 to p12 (a u8, u or U constant is one character whose value is one code unit; the u8 constant has type char8_t).
 *
 * A narrow constant of one character has the value of its byte as the
 * target's char widened to int; one of several characters has the bytes
 * taken big endian into 32 bits.  A wide constant has the value of its
 * first element as the target's wchar_t.
 */
int
fe_convert_char_constant(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	struct fe_token *token)
{
	const struct zc_target *target;
	struct zc_vec elements;
	const uint64_t *element_array;
	enum fe_char_kind kind;
	uint64_t first;
	uint64_t accumulated;
	size_t index;
	unsigned width;
	int is_wide;
	int is_pair;
	int status;

	target = lexer->target;

	/* Starts the token as an int constant of value 0, which is what a diagnosed constant stays. */
	token_begin(token, pp_token, FE_T_CHAR_CONST);
	token->int_type = FE_ICT_INT;

	/* The prefix decides the type of the constant; L makes it wide. */
	kind = literal_kind(pp_token);
	is_wide = 0;
	if (kind == FE_CHAR_WIDE)
		is_wide = 1;

	token->wide = is_wide;
	token->char_kind = kind;

	/* Decodes the characters between the quotes. */
	zc_vec_init(&elements, sizeof(uint64_t));
	status = decode_literal(lexer, pp_token, kind, &elements);
	if (status == 0) {
		zc_vec_free(&elements);
		return 0;
	}

	/* An empty constant has no value. */
	if (elements.count == 0) {
		zc_error(lexer->diag, &pp_token->loc, "empty character constant");
		zc_vec_free(&elements);
		return 0;
	}

	element_array = elements.items;
	first = element_array[0];

	/* A u or U constant is its character as char16_t or char32_t. */
	if (kind == FE_CHAR_UTF16 || kind == FE_CHAR_UTF32) {
		width = literal_element_size(target, kind) * 8;

		/* A character above FFFF takes two char16_t elements; the constant keeps the first (implementation-defined, C17 6.4.4.4p11). */
		is_pair = 0;
		if (kind == FE_CHAR_UTF16 &&
		    elements.count == 2 &&
		    first >= 0xD800 && first <= 0xDBFF &&
		    element_array[1] >= 0xDC00 && element_array[1] <= 0xDFFF)
			is_pair = 1;

		/* C23 makes a character that needs two code units a constraint violation; C11 and C17 keep the first surrogate. */
		if (is_pair != 0 && lexer->options->standard >= FE_STD_C23) {
			zc_error(lexer->diag, &pp_token->loc, "the character does not fit in one char16_t code unit");
			zc_vec_free(&elements);
			return 0;
		}

		if (is_pair != 0) {
			zc_warning(lexer->diag, &pp_token->loc, "the character does not fit in char16_t: its first surrogate is the value");
		} else if (elements.count > 1) {
			zc_error(lexer->diag, &pp_token->loc, "a character constant with a u or U prefix has more than one character");
			zc_vec_free(&elements);
			return 0;
		}

		token->int_value = zc_int_wrap(first, width, 0);
		zc_vec_free(&elements);

		/* Succeeded: the constant has its value. */
		return 1;
	}

	/* A u8 constant is one UTF-8 code unit, of the unsigned type char8_t. */
	if (kind == FE_CHAR_UTF8) {
		if (elements.count > 1) {
			/* The first byte of a character of several bytes starts with 11. */
			if ((first & 0xC0) == 0xC0)
				zc_error(lexer->diag, &pp_token->loc, "the character does not fit in one UTF-8 code unit");
			else
				zc_error(lexer->diag, &pp_token->loc, "a character constant with a u8 prefix has more than one character");

			zc_vec_free(&elements);
			return 0;
		}

		token->int_value = zc_int_wrap(first, 8, 0);
		zc_vec_free(&elements);

		/* Succeeded: the constant is its code unit. */
		return 1;
	}

	/* A wide constant is its first element converted to wchar_t. */
	if (is_wide != 0) {
		if (elements.count > 1)
			zc_warning(lexer->diag, &pp_token->loc, "wide character constant has more than one character");

		width = target->size[target->wchar_type] * 8;
		token->int_value = zc_int_wrap(first, width, target->wchar_is_signed);
		zc_vec_free(&elements);

		/* Succeeded: the wide character constant has its value. */
		return 1;
	}

	/* One character is its byte as the target's char, widened to int. */
	if (elements.count == 1) {
		token->int_value = zc_int_wrap(first, 8, target->char_is_signed);
		zc_vec_free(&elements);

		/* Succeeded: the character constant has its value. */
		return 1;
	}

	/* Several characters: the value is implementation-defined, here the bytes big endian in 32 bits. */
	accumulated = 0;
	for (index = 0; index < elements.count; index++)
		accumulated = ((accumulated << 8) + element_array[index]) & 0xffffffffU;

	/* A constant of several characters is always warned about; one longer than an int is warned about again. */
	zc_warning(lexer->diag, &pp_token->loc, "multi-character character constant");
	if (elements.count > 4)
		zc_warning(lexer->diag, &pp_token->loc, "character constant too long for its type");

	token->int_value = zc_int_wrap(accumulated, 32, 1);
	zc_vec_free(&elements);

	/* Succeeded: the multi-character constant has its value. */
	return 1;
}

/*
 * Concatenates adjacent string literals into one token with its element bytes in target order (C90 6.1.4): 1, or 0 after a diagnostic.
 *
 * Procedure referenced: [C90] 6.1.4 (string literals), 5.1.1.2 (translation phase 6);
 * [C99] 6.4.5p4 and [C17] 6.4.5p5 (a literal with a prefix joined to one
 * without takes the prefix; two different prefixes are refused here).
 *
 * A failed conversion leaves an empty string, so the parser can go on.
 */
int
fe_convert_string(
	struct fe_lexer *lexer,
	const struct pp_token *literals,
	unsigned literal_count,
	struct fe_token *token)
{
	const struct zc_target *target;
	struct zc_vec elements;
	uint64_t *terminator;
	unsigned char *bytes;
	unsigned index;
	unsigned element_size;
	enum fe_char_kind kind;
	enum fe_char_kind literal;
	int status;

	target = lexer->target;

	/* The prefix of the whole string: the one every prefixed literal writes. */
	kind = FE_CHAR_PLAIN;
	for (index = 0; index < literal_count; index++) {
		literal = literal_kind(&literals[index]);
		if (literal != FE_CHAR_PLAIN) {
			kind = literal;
			break;
		}
	}

	/* Starts the token from the first literal. */
	token_begin(token, &literals[0], FE_T_STRING);
	token->wide = 0;
	if (kind == FE_CHAR_WIDE)
		token->wide = 1;

	token->char_kind = kind;
	element_size = literal_element_size(target, kind);
	token->element_size = element_size;

	/* Decodes every literal into the one run of elements. */
	zc_vec_init(&elements, sizeof(uint64_t));
	status = 1;
	for (index = 0; index < literal_count; index++) {
		literal = literal_kind(&literals[index]);

		/* C90 joins only literals of one kind; the later standards let an unprefixed literal join a prefixed one (C99 6.4.5p4, C17 6.4.5p5), but not two different prefixes. */
		if (literal != kind && (literal != FE_CHAR_PLAIN || lexer->options->standard == FE_STD_C89)) {
			zc_error(lexer->diag, &literals[index].loc, "cannot concatenate string literals with different prefixes");
			zc_vec_truncate(&elements, 0);
			status = 0;
			break;
		}

		status = decode_literal(lexer, &literals[index], kind, &elements);
		if (status == 0) {
			zc_vec_truncate(&elements, 0);
			break;
		}
	}

	/* Ends the string with the terminating zero. */
	terminator = zc_vec_push(&elements);
	*terminator = 0;

	/* Writes the elements, in the target's byte order, into the arena. */
	token->element_count = elements.count;
	bytes = zc_arena_alloc(lexer->arena, elements.count * element_size, 1);
	write_elements(&elements, element_size, target->big_endian, bytes);
	token->bytes = bytes;
	zc_vec_free(&elements);

	/* Reports a failed literal after leaving the empty string. */
	if (status == 0)
		return 0;

	/* Succeeded: the literals are one string. */
	return 1;
}

/*
 * Reads the next preprocessing token: the one held back first, otherwise the preprocessor's.
 *
 * Returns 1 with a token, or 0 with a PP_TOKEN_END token.  The end is kept
 * as the held-back token for good, so the preprocessor is not called
 * again after it ended or stopped.
 */
static int
lexer_read_pp(
	struct fe_lexer *lexer,
	struct pp_token *token)
{
	int status;

	/* Gives back the token that was read past a string literal run. */
	if (lexer->has_pending != 0) {
		*token = lexer->pending;
		if (token->kind == PP_TOKEN_END)
			return 0;

		lexer->has_pending = 0;
		return 1;
	}

	/* Reads from the token array of a pragma line while one is pushed. */
	if (lexer->array_active != 0) {
		if (lexer->array_next < lexer->array_count) {
			*token = lexer->array[lexer->array_next];
			lexer->array_next++;
			return 1;
		}

		/* The array is used up: every later read is its end, which is not remembered. */
		memset(token, 0, sizeof(*token));
		token->kind = PP_TOKEN_END;
		token->spelling = "";
		token->loc = lexer->array_end_loc;
		return 0;
	}

	/* Reads from the preprocessor. */
	status = pp_next(lexer->pp, token);
	if (status > 0)
		return 1;

	/* The preprocessor stopped on an error it diagnosed: the input ends here. */
	if (status < 0) {
		memset(token, 0, sizeof(*token));
		token->kind = PP_TOKEN_END;
		token->spelling = "";
	}

	/* Remembers the end, so every later read gives it again without asking the preprocessor. */
	lexer->pending = *token;
	lexer->has_pending = 1;
	lexer->at_end = 1;

	/* Reports the end of the input. */
	return 0;
}

/*
 * Makes one parser token from one or more preprocessing tokens.
 *
 * Diagnosed tokens that cannot be parsed (stray characters) are dropped
 * and the next one is read.  Returns 1 with the token; at the end of the
 * input the token is of kind FE_T_EOF.
 */
static int
lexer_produce(
	struct fe_lexer *lexer,
	struct fe_token *token)
{
	struct pp_token pp_token;
	struct pp_token next;
	struct zc_vec literals;
	const struct pp_token *literal_array;
	const char *spelling;
	size_t spelling_length;
	enum fe_punct punct;
	enum fe_keyword keyword;
	struct fe_pragma *pragmas;
	struct fe_pragma **tail;
	int from_system_header;
	int status;

	/* The pragma lines met so far go to the token returned next, in source order. */
	pragmas = NULL;
	tail = &pragmas;

	/* Reads preprocessing tokens until one makes a parser token. */
	for (;;) {
		status = lexer_read_pp(lexer, &pp_token);
		if (status == 0) {
			/* The end of the input. */
			token_begin(token, &pp_token, FE_T_EOF);
			token->pragmas = pragmas;
			return 1;
		}

		switch (pp_token.kind) {
		case PP_TOKEN_PRAGMA_BEGIN:
			/* A pragma line is not a token: it waits for the next one. */
			*tail = collect_pragma(lexer, &pp_token);
			tail = &(*tail)->next;
			break;

		case PP_TOKEN_PRAGMA_END:
			zc_internal_error(__FILE__, __LINE__, "a pragma line end without its start");
			break;

		case PP_TOKEN_IDENTIFIER:
			/* A name is a keyword when its spelling is in the keyword table. */
			from_system_header = 0;
			if ((pp_token.flags & PP_TOKEN_SYSTEM_HEADER) != 0)
				from_system_header = 1;

			spelling = identifier_spelling(lexer, &pp_token, &spelling_length);
			keyword = keyword_lookup(lexer, spelling, from_system_header);
			if (keyword != FE_KW_NONE) {
				token_begin(token, &pp_token, FE_T_KEYWORD);
				token->keyword = keyword;
			} else {
				token_begin(token, &pp_token, FE_T_IDENT);
			}

			/* A name written with universal character names is known by its UTF-8 spelling. */
			token->spelling = spelling;
			token->length = spelling_length;
			token->pragmas = pragmas;
			return 1;

		case PP_TOKEN_PP_NUMBER:
			/* A diagnosed number is an int constant of value 0, which the parser takes as it is. */
			status = fe_convert_pp_number(lexer, &pp_token, token);
			ZC_UNUSED_PARAMETER(status);
			token->pragmas = pragmas;
			return 1;

		case PP_TOKEN_CHAR_CONSTANT:
			/* A diagnosed constant has the value 0, which the parser takes as it is. */
			status = fe_convert_char_constant(lexer, &pp_token, token);
			ZC_UNUSED_PARAMETER(status);
			token->pragmas = pragmas;
			return 1;

		case PP_TOKEN_STRING_LITERAL:
			/* Collects the run of adjacent string literals. */
			zc_vec_init(&literals, sizeof(struct pp_token));
			*(struct pp_token *)zc_vec_push(&literals) = pp_token;
			for (;;) {
				status = lexer_read_pp(lexer, &next);
				if (status == 0)
					break;

				/* A pragma line between two literals does not end the run (the literals are still one string). */
				if (next.kind == PP_TOKEN_PRAGMA_BEGIN) {
					*tail = collect_pragma(lexer, &next);
					tail = &(*tail)->next;
					continue;
				}

				if (next.kind != PP_TOKEN_STRING_LITERAL) {
					/* This token starts the next parser token: holds it back. */
					lexer->pending = next;
					lexer->has_pending = 1;
					break;
				}

				*(struct pp_token *)zc_vec_push(&literals) = next;
			}

			/* Concatenates them; a diagnosed run is an empty string. */
			literal_array = literals.items;
			status = fe_convert_string(lexer, literal_array, (unsigned)literals.count, token);
			ZC_UNUSED_PARAMETER(status);
			zc_vec_free(&literals);
			token->pragmas = pragmas;
			return 1;

		case PP_TOKEN_PUNCTUATOR:
			/* A spelling the parser has no punctuator for cannot be parsed. */
			punct = punct_lookup(pp_token.spelling, pp_token.length);
			if (punct == FE_P_NONE) {
				diagnose_stray_character(lexer, &pp_token);
				break;
			}

			token_begin(token, &pp_token, FE_T_PUNCT);
			token->punct = punct;
			token->pragmas = pragmas;
			return 1;

		default:
			/* Any other character has no place in a C program. */
			diagnose_stray_character(lexer, &pp_token);
			break;
		}
	}
}

/*
 * Reads the rest of a pragma line after its start token and returns it as a pragma (in the arena).
 *
 * The tokens between the start and the end are copied; the pragma is not
 * claimed.  A start inside a pragma line, a start while a token array is
 * read, or an input that ends inside the line is an internal error: the
 * preprocessor pairs every start with its end.
 *
 * Procedure referenced: [OMP52] 3.1 (a directive is "#pragma omp" and the
 * rest of the line, as a sequence of preprocessing tokens).
 */
static struct fe_pragma *
collect_pragma(
	struct fe_lexer *lexer,
	const struct pp_token *begin)
{
	static const char *const options_names[] = {"target", "push_options", "pop_options", "reset_options", "visibility"};
	struct fe_pragma *pragma;
	struct pp_token inner;
	struct pp_token *copy;
	struct zc_vec inside;
	size_t index;
	int different;
	int status;

	/* A token array is the inside of a pragma line, which has no start of its own. */
	if (lexer->array_active != 0)
		zc_internal_error(__FILE__, __LINE__, "a pragma line start in a token array");

	/* Names the line after its start. */
	pragma = zc_arena_alloc(lexer->arena, sizeof(*pragma), 8);
	if (strcmp(begin->spelling, "omp") == 0)
		pragma->kind = FE_PRAGMA_OMP;
	else
		pragma->kind = FE_PRAGMA_LOOP;

	pragma->name = begin->spelling;
	pragma->loc = begin->loc;

	/* Collects the tokens up to the end. */
	zc_vec_init(&inside, sizeof(struct pp_token));
	for (;;) {
		status = lexer_read_pp(lexer, &inner);
		if (status == 0)
			zc_internal_error(__FILE__, __LINE__, "a pragma line without its end");

		if (inner.kind == PP_TOKEN_PRAGMA_END)
			break;
		if (inner.kind == PP_TOKEN_PRAGMA_BEGIN)
			zc_internal_error(__FILE__, __LINE__, "a pragma line inside a pragma line");

		*(struct pp_token *)zc_vec_push(&inside) = inner;
	}

	/* Records the end and copies the tokens into the arena. */
	pragma->end_loc = inner.loc;
	if (inside.count != 0) {
		copy = zc_arena_alloc(lexer->arena, inside.count * sizeof(struct pp_token), 8);
		memcpy(copy, inside.items, inside.count * sizeof(struct pp_token));
		pragma->tokens = copy;
		pragma->token_count = (unsigned)inside.count;
	}

	/* #pragma pack is carried out in source order alongside the options pragmas. */
	different = strcmp(begin->spelling, "pack");
	if (different == 0)
		pragma->kind = FE_PRAGMA_OPTIONS;

	/* GCC names the options pragmas as well as three loop pragmas. */
	different = strcmp(begin->spelling, "GCC");
	if (different == 0 && pragma->token_count != 0) {
		for (index = 0;
		     index < sizeof(options_names) / sizeof(options_names[0]);
		     index++) {
			different = strcmp(pragma->tokens[0].spelling, options_names[index]);
			if (different == 0)
				pragma->kind = FE_PRAGMA_OPTIONS;
		}
	}

	zc_vec_free(&inside);
	return pragma;
}

/*
 * Interns text and records it as a spelling of keyword.
 */
static void
keyword_add(
	struct fe_lexer *lexer,
	const char *text,
	enum fe_keyword keyword)
{
	struct zc_intern *table;
	const char *spelling;

	/* Refuses a table that is full: the keyword table is a fixed size. */
	if (lexer->kw_count >= KEYWORD_SPELLING_MAX)
		zc_internal_error(__FILE__, __LINE__, "keyword table is full");

	/* Interns the spelling in the preprocessor's table, where every identifier's spelling is interned. */
	table = pp_intern_table(lexer->pp);
	spelling = zc_intern_text(table, text, strlen(text));

	/* Records the pointer with its keyword. */
	lexer->kw_spelling[lexer->kw_count] = spelling;
	lexer->kw_value[lexer->kw_count] = keyword;
	lexer->kw_count++;
}

/*
 * Returns the keyword a spelling names, or FE_KW_NONE.
 *
 * Under C89 with -pedantic, plain inline is not a keyword outside system
 * headers, since it is an extension there (the spellings __inline and
 * __inline__ always are).
 */
static enum fe_keyword
keyword_lookup(
	const struct fe_lexer *lexer,
	const char *spelling,
	int from_system_header)
{
	unsigned index;
	int is_pedantic;
	int same;

	/* Compares the interned spelling with each recorded one by pointer. */
	for (index = 0; index < lexer->kw_count; index++) {
		if (lexer->kw_spelling[index] != spelling)
			continue;

		/* Plain inline is an extension that -pedantic hides from user code. */
		if (lexer->kw_value[index] == FE_KW_INLINE && lexer->options->standard == FE_STD_C89) {
			is_pedantic = 0;
			if (lexer->options->pedantic != 0 || lexer->options->pedantic_errors != 0)
				is_pedantic = 1;

			same = strcmp(spelling, "inline");
			if (is_pedantic != 0 && same == 0 && from_system_header == 0)
				return FE_KW_NONE;
		}

		/* Succeeded: the spelling is a keyword. */
		return lexer->kw_value[index];
	}

	/* The spelling is an ordinary name. */
	return FE_KW_NONE;
}

/*
 * Returns the punctuator a spelling names, or FE_P_NONE.
 */
static enum fe_punct
punct_lookup(
	const char *spelling,
	size_t length)
{
	unsigned entry_count;
	unsigned index;
	size_t entry_length;
	int different;

	/* Compares the spelling with each punctuator's. */
	entry_count = (unsigned)(sizeof(punct_table) / sizeof(punct_table[0]));
	for (index = 0; index < entry_count; index++) {
		entry_length = strlen(punct_table[index].text);
		if (entry_length != length)
			continue;

		different = memcmp(punct_table[index].text, spelling, length);
		if (different != 0)
			continue;

		/* Succeeded: the spelling is this punctuator. */
		return punct_table[index].punct;
	}

	/* No punctuator has that spelling. */
	return FE_P_NONE;
}

/*
 * Reads the suffix of an integer constant: 1 valid, 0 invalid.
 *
 * Procedure referenced: [C90] 6.1.3.2 (integer constants: u, l, ul, lu),
 * with the long long extension (ll, ull, llu).  The two l of ll have the
 * same case and are adjacent.  [C23] 6.4.4.2 (the suffix of a bit-precise
 * constant is wb or WB, alone or with one u or U before or after it; w and
 * b have the same case, and it does not stand with l or ll) when
 * allow_bitint is set.
 */
static int
integer_suffix(
	const char *text,
	size_t length,
	int allow_bitint,
	int *is_unsigned,
	unsigned *long_count,
	int *is_bitint)
{
	size_t index;
	int character;
	int previous;

	*is_unsigned = 0;
	*long_count = 0;
	*is_bitint = 0;
	previous = 0;

	/* Reads each letter of the suffix. */
	for (index = 0; index < length; index++) {
		character = (unsigned char)text[index];
		if (character == 'u' || character == 'U') {
			/* Only one u. */
			if (*is_unsigned != 0)
				return 0;

			*is_unsigned = 1;
		} else if (character == 'l' || character == 'L') {
			/* l does not stand with wb. */
			if (*is_bitint != 0)
				return 0;

			if (*long_count == 0) {
				*long_count = 1;
			} else if (*long_count == 1 && previous == character) {
				/* The second l follows the first at once, in the same case. */
				*long_count = 2;
			} else {
				return 0;
			}
		} else if (allow_bitint != 0 && (character == 'w' || character == 'W')) {
			/* wb or WB, once, with no l before it. */
			if (*is_bitint != 0 || *long_count != 0)
				return 0;

			if (index + 1 >= length)
				return 0;

			if (character == 'w' && text[index + 1] != 'b')
				return 0;

			if (character == 'W' && text[index + 1] != 'B')
				return 0;

			*is_bitint = 1;
			index++;
			character = (unsigned char)text[index];
		} else {
			return 0;
		}

		previous = character;
	}

	/* Succeeded: the suffix is one of the allowed forms. */
	return 1;
}

/* Returns the number of bits in value without leading zeros: 0 for 0. */
static unsigned
bit_length(
	uint64_t value)
{
	unsigned count;

	/* Shifts the value away one bit at a time. */
	count = 0;
	while (value != 0) {
		count++;
		value >>= 1;
	}

	/* Succeeded: the length. */
	return count;
}

/*
 * Returns the type of the first one in the standard's list that holds value; *fits is 0 when none does.
 *
 * Procedure referenced: [C90] 6.1.3.2 (the list int, long int, unsigned long int
 * for an unsuffixed decimal constant; int, unsigned int, long int, unsigned
 * long int for an octal or hexadecimal one; unsigned int, unsigned long int
 * for u; long int, unsigned long int for l; unsigned long int for ul), and
 * for ll and ull the long long extension of the same shape.  C99 6.4.4.1
 * has its own table of lists, which the later standards use.
 */
static enum fe_int_const_type
integer_type(
	const struct zc_target *target,
	enum fe_standard standard,
	uint64_t value,
	int is_decimal,
	int is_unsigned,
	unsigned long_count,
	int *fits)
{
	enum fe_int_const_type candidates[6];
	enum fe_int_const_type candidate;
	enum zc_ctype ctype;
	uint64_t limit;
	unsigned count;
	unsigned index;

	count = 0;

	if (standard == FE_STD_C89) {
		/* The list of C90 6.1.3.2, with long long for the ll suffixes. */
		if (long_count == 2) {
			if (is_unsigned == 0) {
				candidates[count] = FE_ICT_LLONG;
				count++;
			}

			candidates[count] = FE_ICT_ULLONG;
			count++;
		} else if (long_count == 1) {
			if (is_unsigned == 0) {
				candidates[count] = FE_ICT_LONG;
				count++;
			}

			candidates[count] = FE_ICT_ULONG;
			count++;
		} else if (is_unsigned != 0) {
			candidates[count] = FE_ICT_UINT;
			count++;
			candidates[count] = FE_ICT_ULONG;
			count++;
		} else {
			candidates[count] = FE_ICT_INT;
			count++;
			if (is_decimal == 0) {
				candidates[count] = FE_ICT_UINT;
				count++;
			}

			candidates[count] = FE_ICT_LONG;
			count++;
			candidates[count] = FE_ICT_ULONG;
			count++;
		}
	} else {
		/* The table of C99 6.4.4.1: an unsuffixed decimal constant never becomes unsigned. */
		if (long_count == 2) {
			if (is_unsigned == 0) {
				candidates[count] = FE_ICT_LLONG;
				count++;
			}

			if (is_unsigned != 0 || is_decimal == 0) {
				candidates[count] = FE_ICT_ULLONG;
				count++;
			}
		} else if (long_count == 1) {
			if (is_unsigned == 0) {
				candidates[count] = FE_ICT_LONG;
				count++;
			}

			if (is_unsigned != 0 || is_decimal == 0) {
				candidates[count] = FE_ICT_ULONG;
				count++;
			}

			if (is_unsigned == 0) {
				candidates[count] = FE_ICT_LLONG;
				count++;
			}

			if (is_unsigned != 0 || is_decimal == 0) {
				candidates[count] = FE_ICT_ULLONG;
				count++;
			}
		} else {
			if (is_unsigned == 0) {
				candidates[count] = FE_ICT_INT;
				count++;
			}

			if (is_unsigned != 0 || is_decimal == 0) {
				candidates[count] = FE_ICT_UINT;
				count++;
			}

			if (is_unsigned == 0) {
				candidates[count] = FE_ICT_LONG;
				count++;
			}

			if (is_unsigned != 0 || is_decimal == 0) {
				candidates[count] = FE_ICT_ULONG;
				count++;
			}

			if (is_unsigned == 0) {
				candidates[count] = FE_ICT_LLONG;
				count++;
			}

			if (is_unsigned != 0 || is_decimal == 0) {
				candidates[count] = FE_ICT_ULLONG;
				count++;
			}
		}
	}

	/* Takes the first type of the list that holds the value. */
	for (index = 0; index < count; index++) {
		candidate = candidates[index];
		ctype = int_const_type_ctype(candidate);
		if (int_const_type_is_signed(candidate) != 0)
			limit = signed_limit(target, ctype);
		else
			limit = unsigned_limit(target, ctype);

		if (value <= limit) {
			*fits = 1;
			return candidate;
		}
	}

	/* No type of the list holds the value. */
	*fits = 0;
	return candidates[count - 1];
}

/*
 * Checks a floating constant's form and splits off its suffix: 1 valid, 0 invalid.
 *
 * Procedure referenced: [C90] 6.1.3.1 (floating constants: digits with a
 * point or an exponent, then f, F, l or L).
 *
 * *mantissa_length is the length of the text without the suffix.
 */
static int
float_syntax(
	const char *text,
	size_t length,
	size_t *mantissa_length,
	enum fe_float_const_type *type)
{
	size_t index;
	unsigned digit_count;
	unsigned exponent_digits;
	int has_point;
	int has_exponent;
	int character;

	index = 0;
	digit_count = 0;
	has_point = 0;
	has_exponent = 0;

	/* Reads the digits before the point. */
	while (index < length && text[index] >= '0' && text[index] <= '9') {
		index++;
		digit_count++;
	}

	/* Reads the point and the digits after it. */
	if (index < length && text[index] == '.') {
		has_point = 1;
		index++;
		while (index < length && text[index] >= '0' && text[index] <= '9') {
			index++;
			digit_count++;
		}
	}

	/* A number with no digit at all is not a constant. */
	if (digit_count == 0)
		return 0;

	/* Reads the exponent: e or E, an optional sign, and at least one digit. */
	if (index < length && (text[index] == 'e' || text[index] == 'E')) {
		has_exponent = 1;
		index++;
		if (index < length && (text[index] == '+' || text[index] == '-'))
			index++;

		exponent_digits = 0;
		while (index < length && text[index] >= '0' && text[index] <= '9') {
			index++;
			exponent_digits++;
		}

		if (exponent_digits == 0)
			return 0;
	}

	/* A floating constant has a point or an exponent. */
	if (has_point == 0 && has_exponent == 0)
		return 0;

	/* Reads the optional suffix, which must be the last character. */
	*mantissa_length = index;
	*type = FE_FCT_DOUBLE;
	if (index < length) {
		character = (unsigned char)text[index];
		if (character == 'f' || character == 'F')
			*type = FE_FCT_FLOAT;
		else if (character == 'l' || character == 'L')
			*type = FE_FCT_LONG_DOUBLE;
		else
			return 0;

		index++;
		if (index != length)
			return 0;
	}

	/* Succeeded: the text is a floating constant. */
	return 1;
}

/*
 * Decodes one escape sequence of a character constant or string literal: 1, or 0 after a diagnostic.
 *
 * Procedure referenced: [C90] 6.1.3.4 (character constants: simple, octal and
 * hexadecimal escapes; an escape the standard does not define is
 * undefined, and here warns and stands for the character itself).
 *
 * *cursor is just past the backslash and is moved past the escape.  A value
 * above limit is an error.  Returns 1 for an escape that stands for one
 * element, 2 for a universal character name (C99 6.4.3), whose *value is a
 * code point that the caller encodes for the kind of literal, and 0 after a
 * diagnostic.
 */
static int
decode_escape(
	struct fe_lexer *lexer,
	const char **cursor,
	const char *end,
	uint64_t limit,
	uint64_t *value,
	const struct zc_loc *loc)
{
	const char *text;
	uint64_t result;
	unsigned digits;
	int character;
	int digit;
	int status;

	text = *cursor;

	/* A backslash must be followed by the escape. */
	if (text >= end) {
		zc_error(lexer->diag, loc, "incomplete escape sequence");
		return 0;
	}

	character = (unsigned char)*text;
	text++;

	/* The simple escapes. */
	switch (character) {
	case '\'':
	case '"':
	case '?':
	case '\\':
		*value = (uint64_t)character;
		*cursor = text;
		return 1;
	case 'a':
		*value = 7;
		*cursor = text;
		return 1;
	case 'b':
		*value = 8;
		*cursor = text;
		return 1;
	case 'f':
		*value = 12;
		*cursor = text;
		return 1;
	case 'n':
		*value = 10;
		*cursor = text;
		return 1;
	case 'r':
		*value = 13;
		*cursor = text;
		return 1;
	case 't':
		*value = 9;
		*cursor = text;
		return 1;
	case 'v':
		*value = 11;
		*cursor = text;
		return 1;
	default:
		break;
	}

	/* An octal escape has one to three octal digits. */
	if (character >= '0' && character <= '7') {
		result = (uint64_t)(character - '0');
		digits = 1;
		while (digits < 3 && text < end && *text >= '0' && *text <= '7') {
			result = result * 8 + (uint64_t)(*text - '0');
			text++;
			digits++;
		}

		if (result > limit) {
			zc_error(lexer->diag, loc, "octal escape sequence out of range");
			return 0;
		}

		*value = result;
		*cursor = text;
		return 1;
	}

	/* A hexadecimal escape has any number of digits, and its value must fit. */
	if (character == 'x') {
		result = 0;
		digits = 0;
		while (text < end) {
			digit = hex_digit_value((unsigned char)*text);
			if (digit < 0)
				break;

			result = result * 16 + (uint64_t)digit;
			if (result > limit) {
				zc_error(lexer->diag, loc, "hexadecimal escape sequence out of range");
				return 0;
			}

			text++;
			digits++;
		}

		if (digits == 0) {
			zc_error(lexer->diag, loc, "\\x used with no following hexadecimal digits");
			return 0;
		}

		*value = result;
		*cursor = text;
		return 1;
	}

	/* A universal character name is a C99 feature; C90 has no such escape. */
	if ((character == 'u' || character == 'U') && lexer->options->standard != FE_STD_C89) {
		*cursor = text - 1;
		status = decode_ucn(lexer, cursor, end, value, loc);
		if (status == 0)
			return 0;

		/* Succeeded: the universal character name is a code point the caller encodes. */
		return 2;
	}

	/* Any other escape is undefined in C90: warns and stands for the character. */
	zc_warning(lexer->diag, loc, "unknown escape sequence '\\%c'", character);
	*value = (uint64_t)character;
	*cursor = text;

	/* Succeeded: the unknown escape stands for its character. */
	return 1;
}

/*
 * Decodes the characters between the quotes of a character constant or string literal into element values.
 *
 * Procedure referenced: [C90] 6.1.3.4 and 6.1.4 (the characters and escape
 * sequences of constants and literals), 5.2.1.2 (multibyte characters);
 * [C17] 6.4.4.4 and 6.4.5 (the prefixes L, u, U and u8).
 *
 * Each element is pushed as a uint64_t.  An escape's value must fit an
 * unsigned char, or in a literal with a prefix the element type of the
 * prefix.  A source byte of a wide, u or U literal is decoded as UTF-8.  A
 * universal character name is one element in a wide or U literal, one or two
 * in a u literal (a surrogate pair above FFFF) and its UTF-8 bytes in a
 * narrow or u8 one (the execution character set is UTF-8).  Returns 1, or 0
 * after a diagnostic.
 */
static int
decode_literal(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	enum fe_char_kind kind,
	struct zc_vec *elements)
{
	const struct zc_target *target;
	const char *cursor;
	const char *end;
	uint64_t *slot;
	uint64_t element;
	uint64_t limit;
	int status;
	int is_narrow;

	target = lexer->target;
	cursor = pp_token->spelling;
	end = cursor + pp_token->length;

	/* Skips the prefix, if any, up to the opening quote. */
	while (cursor < end && *cursor != '\'' && *cursor != '"')
		cursor++;

	/* The spelling must be a prefix, an opening quote, the body and a closing quote. */
	if (cursor == end) {
		zc_error(lexer->diag, &pp_token->loc, "malformed literal");
		return 0;
	}

	if (literal_is_closed(cursor, end) == 0) {
		zc_error(lexer->diag, &pp_token->loc, "unterminated literal");
		return 0;
	}

	cursor++;
	end--;

	/* An escape's value is limited by the element type; the characters and u8 elements are bytes. */
	limit = literal_element_limit(target, kind);
	is_narrow = 0;
	if (kind == FE_CHAR_PLAIN || kind == FE_CHAR_UTF8)
		is_narrow = 1;

	/* Decodes the body one element at a time. */
	while (cursor < end) {
		if (*cursor == '\\') {
			cursor++;
			status = decode_escape(lexer, &cursor, end, limit, &element, &pp_token->loc);
			if (status == 0)
				return 0;

			/* A universal character name becomes the elements of its code point, which is not one element in a narrow literal. */
			if (status == 2) {
				status = push_ucn_elements(lexer, &pp_token->loc, kind, limit, element, elements);
				if (status == 0)
					return 0;

				continue;
			}
		} else if (is_narrow == 0) {
			/* A source character of a wide, u or U literal is a code point of its UTF-8 form. */
			status = decode_utf8(&cursor, end, &element);
			ZC_UNUSED_PARAMETER(status);

			/* A u literal holds a code point above FFFF as a surrogate pair. */
			if (kind == FE_CHAR_UTF16) {
				encode_utf16(element, elements);
				continue;
			}
		} else {
			element = (unsigned char)*cursor;
			cursor++;
		}

		slot = zc_vec_push(elements);
		*slot = element;
	}

	/* Succeeded: every element is decoded. */
	return 1;
}

/*
 * Tells whether a character constant or string literal is closed: 1 when the
 * quote that ends its body is the last character of the spelling, else 0.
 *
 * cursor is at the opening quote.  A backslash protects the character after
 * it, as the preprocessor reads the literal, so a quote after an odd run of
 * backslashes does not close it.
 */
static int
literal_is_closed(
	const char *cursor,
	const char *end)
{
	char quote;

	quote = *cursor;
	cursor++;
	while (cursor < end) {
		/* A backslash protects the next character; with none left, the literal is open. */
		if (*cursor == '\\') {
			if (end - cursor < 2)
				return 0;

			cursor += 2;
			continue;
		}

		/* The first unprotected quote ends the body, and it must end the spelling. */
		if (*cursor == quote) {
			if (cursor + 1 == end)
				return 1;

			return 0;
		}

		cursor++;
	}

	/* No quote closes the body. */
	return 0;
}

/*
 * Returns the prefix of a character constant or string literal from its spelling.
 *
 * Values referenced: [C17] 6.4.4.4 and 6.4.5 (the prefixes L, u, U and u8).
 */
static enum fe_char_kind
literal_kind(
	const struct pp_token *pp_token)
{
	const char *text;

	text = pp_token->spelling;

	/* The prefixes are written before the quote. */
	if (text[0] == 'L')
		return FE_CHAR_WIDE;

	if (text[0] == 'U')
		return FE_CHAR_UTF32;

	if (text[0] == 'u' && text[1] == '8')
		return FE_CHAR_UTF8;

	if (text[0] == 'u')
		return FE_CHAR_UTF16;

	/* No prefix. */
	return FE_CHAR_PLAIN;
}

/*
 * Returns the size in bytes of one element of a literal with the prefix.
 *
 * Values referenced: [C17] 6.4.5p5 and p6 (char16_t is 16 bits and char32_t 32
 * bits; u8 elements are char); wchar_t is the target's.
 */
static unsigned
literal_element_size(
	const struct zc_target *target,
	enum fe_char_kind kind)
{
	/* The sizes the prefixes give. */
	if (kind == FE_CHAR_WIDE)
		return target->size[target->wchar_type];

	if (kind == FE_CHAR_UTF16)
		return 2;

	if (kind == FE_CHAR_UTF32)
		return 4;

	/* A character and a u8 element are one byte. */
	return 1;
}

/*
 * Returns the largest value an escape sequence may have in a literal with the prefix.
 */
static uint64_t
literal_element_limit(
	const struct zc_target *target,
	enum fe_char_kind kind)
{
	uint64_t limit;

	/* The widest value an element can hold. */
	if (kind == FE_CHAR_WIDE) {
		limit = unsigned_limit(target, target->wchar_type);
		return limit;
	}

	if (kind == FE_CHAR_UTF16)
		return 0xFFFF;

	if (kind == FE_CHAR_UTF32)
		return 0xFFFFFFFFU;

	/* A character and a u8 element are one byte. */
	return NARROW_ELEMENT_MAX;
}

/*
 * Decodes one source character of a wide literal and moves past it: 1 for a well-formed UTF-8 sequence, 0 for a lone byte.
 *
 * Procedure referenced: the UTF-8 form of Unicode: one to four bytes, shortest
 * form only, no surrogates, nothing above U+10FFFF.
 *
 * A byte that does not start a well-formed sequence is its own value, so no
 * byte string is an error.
 */
static int
decode_utf8(
	const char **cursor,
	const char *end,
	uint64_t *code_point)
{
	const char *text;
	uint64_t code;
	uint64_t minimum;
	unsigned lead;
	unsigned length;
	unsigned position;
	unsigned next;

	text = *cursor;
	lead = (unsigned char)*text;

	/* An ASCII byte, or a byte that cannot start a sequence, is its own value. */
	if (lead < 0xc2 || lead > 0xf4) {
		*code_point = lead;
		*cursor = text + 1;
		return 0;
	}

	/* The lead byte gives the length of the sequence and its first bits. */
	if (lead < 0xe0) {
		length = 2;
		code = lead & 0x1f;
		minimum = 0x80;
	} else if (lead < 0xf0) {
		length = 3;
		code = lead & 0x0f;
		minimum = 0x800;
	} else {
		length = 4;
		code = lead & 0x07;
		minimum = 0x10000;
	}

	/* The sequence must fit in what is left of the literal. */
	if ((size_t)(end - text) < length) {
		*code_point = lead;
		*cursor = text + 1;
		return 0;
	}

	/* Each following byte is 10xxxxxx and adds six bits. */
	for (position = 1; position < length; position++) {
		next = (unsigned char)text[position];
		if ((next & 0xc0) != 0x80) {
			*code_point = lead;
			*cursor = text + 1;
			return 0;
		}

		code = (code << 6) | (uint64_t)(next & 0x3f);
	}

	/* An overlong form, a surrogate and a value past U+10FFFF are not code points. */
	if (code < minimum || (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff) {
		*code_point = lead;
		*cursor = text + 1;
		return 0;
	}

	*code_point = code;
	*cursor = text + length;

	/* Succeeded: the sequence is one code point. */
	return 1;
}

/*
 * Returns the largest value of the signed integer type of the target.
 */
static uint64_t
signed_limit(
	const struct zc_target *target,
	enum zc_ctype ctype)
{
	unsigned bits;

	/* A 64-bit type has the largest 64-bit signed value; a narrower one has 2^(bits-1) - 1. */
	bits = target->size[ctype] * 8;
	if (bits >= 64)
		return ~(uint64_t)0 >> 1;

	return ((uint64_t)1 << (bits - 1)) - 1;
}

/*
 * Returns the largest value of the unsigned integer type of the target.
 */
static uint64_t
unsigned_limit(
	const struct zc_target *target,
	enum zc_ctype ctype)
{
	unsigned bits;

	/* A 64-bit type has all 64 bits; a narrower one has 2^bits - 1. */
	bits = target->size[ctype] * 8;
	if (bits >= 64)
		return ~(uint64_t)0;

	return ((uint64_t)1 << bits) - 1;
}

/*
 * Tells whether a keyword level is accepted by the options' standard.
 */
static int
keyword_accepted(
	const struct fe_options *options,
	enum keyword_level level)
{
	/* The keywords of C90 and its extensions are accepted everywhere. */
	if (level == KW_LEVEL_ALL)
		return 1;

	/* C99's keywords need C99 or a later standard. */
	if (level == KW_LEVEL_C99) {
		if (options->standard != FE_STD_C89)
			return 1;

		return 0;
	}

	/* C11's keywords need C11 or a later standard. */
	if (level == KW_LEVEL_C11) {
		if (options->standard >= FE_STD_C11)
			return 1;

		return 0;
	}

	/* C23's keywords need C23. */
	if (level == KW_LEVEL_C23) {
		if (options->standard >= FE_STD_C23)
			return 1;

		return 0;
	}

	/* _Bool is a keyword of C99 and later, and of C89 when the extension is on. */
	if (options->standard != FE_STD_C89)
		return 1;
	if (options->allow_bool != 0)
		return 1;

	return 0;
}

/*
 * Clears token and fills in what every token of a preprocessing token has: its place, spelling and system header mark.
 */
static void
token_begin(
	struct fe_token *token,
	const struct pp_token *pp_token,
	enum fe_token_kind kind)
{
	/* Clears the token so no field keeps a value from an earlier use. */
	memset(token, 0, sizeof(*token));

	/* Copies what the preprocessing token says. */
	token->kind = kind;
	token->loc = pp_token->loc;
	token->spelling = pp_token->spelling;
	token->length = pp_token->length;
	token->int_type = FE_ICT_INT;
	if ((pp_token->flags & PP_TOKEN_SYSTEM_HEADER) != 0)
		token->from_system_header = 1;

	/* Two punctuators written apart never join, wherever the macros that wrote them are used. */
	if ((pp_token->flags & (PP_TOKEN_LEADING_SPACE | PP_TOKEN_LINE_START)) != 0)
		token->preceded_by_space = 1;
}

/*
 * Makes the token an int constant of value 0, the shape a diagnosed constant stays in.
 */
static void
token_set_zero_int(
	struct fe_token *token)
{
	token->kind = FE_T_INT_CONST;
	token->int_value = 0;
	token->int_type = FE_ICT_INT;
}

/*
 * Converts a pp-number that is an integer constant: 1, or 0 after a diagnostic.
 *
 * Procedure referenced: [C90] 6.1.3.2 (integer constants); [C23] 6.4.4.2
 * (binary constants, whose type list is that of octal and hexadecimal ones,
 * paragraph 6).
 *
 * The digit separators are already out of the text.
 */
static int
convert_integer(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	struct fe_token *token)
{
	const char *text;
	size_t length;
	size_t start;
	size_t end;
	size_t index;
	unsigned base;
	unsigned long_count;
	uint64_t value;
	unsigned width;
	int is_unsigned;
	int is_bitint;
	int is_decimal;
	int digit;
	int status;
	int fits;
	enum fe_int_const_type type;

	text = pp_token->spelling;
	length = pp_token->length;
	token_begin(token, pp_token, FE_T_INT_CONST);

	/* The prefix gives the base: 0x or 0X is hexadecimal, 0b or 0B binary, a leading 0 octal, anything else decimal. */
	base = 10;
	start = 0;
	if (length >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
		base = 16;
		start = 2;
	} else if (length >= 2 && text[0] == '0' && (text[1] == 'b' || text[1] == 'B')) {
		base = 2;
		start = 2;
	} else if (text[0] == '0') {
		base = 8;
	}

	/* Finds where the digits end. */
	end = start;
	while (end < length) {
		if (base == 16)
			digit = hex_digit_value((unsigned char)text[end]);
		else if (base == 2 && text[end] != '0' && text[end] != '1')
			digit = -1;
		else if (text[end] >= '0' && text[end] <= '9')
			digit = text[end] - '0';
		else
			digit = -1;

		if (digit < 0)
			break;

		end++;
	}

	/* A hexadecimal constant needs at least one digit after 0x. */
	if (end == start) {
		zc_error(lexer->diag, &pp_token->loc, "invalid integer constant \"%s\"", text);
		token_set_zero_int(token);
		return 0;
	}

	/* An octal constant has only the digits 0 to 7. */
	if (base == 8) {
		for (index = start; index < end; index++) {
			if (text[index] > '7') {
				zc_error(lexer->diag, &pp_token->loc, "invalid digit '%c' in octal constant", text[index]);
				token_set_zero_int(token);
				return 0;
			}
		}
	}

	/* What follows the digits must be a valid suffix. */
	status = integer_suffix(text + end, length - end, lexer->options->standard >= FE_STD_C23, &is_unsigned, &long_count, &is_bitint);
	if (status == 0) {
		zc_error(lexer->diag, &pp_token->loc, "invalid suffix \"%s\" on integer constant", text + end);
		token_set_zero_int(token);
		return 0;
	}

	/* Reads the value; one past 64 bits is too large for any type. */
	if (base == 2)
		status = parse_binary_digits(text + start, end - start, &value);
	else
		status = zc_int_parse(text + start, end - start, base, &value);

	if (status != 0) {
		zc_error(lexer->diag, &pp_token->loc, "integer constant \"%s\" is too large", text);
		token_set_zero_int(token);
		return 0;
	}

	/*
	 * A bit-precise constant has the smallest width that holds its value and
	 * its sign bit, at least 2; an unsigned one the smallest that holds the
	 * value, at least 1.  A width above the largest is a constant with no type.
	 *
	 * Procedure referenced: [C23] 6.4.4.2p6 (the types of wb and uwb
	 * constants), 6.4.4.1p2 (a constant has a type that can represent it).
	 */
	if (is_bitint != 0) {
		width = bit_length(value);
		if (is_unsigned == 0)
			width = width + 1;

		if (is_unsigned == 0 && width < 2)
			width = 2;

		if (is_unsigned != 0 && width < 1)
			width = 1;

		if (width > FE_BITINT_MAXWIDTH) {
			zc_error(lexer->diag, &pp_token->loc, "integer constant \"%s\" is too large for _BitInt(%u)", text, (unsigned)FE_BITINT_MAXWIDTH);
			token_set_zero_int(token);
			return 0;
		}

		token->int_value = value;
		token->int_type = FE_ICT_BITINT;
		if (is_unsigned != 0)
			token->int_type = FE_ICT_UBITINT;

		token->bit_width = width;

		/* Succeeded: the bit-precise constant has its value and type. */
		return 1;
	}

	/* Gives the constant the first type of the standard's list that holds it. */
	is_decimal = 0;
	if (base == 10)
		is_decimal = 1;

	type = integer_type(lexer->target, lexer->options->standard, value, is_decimal, is_unsigned, long_count, &fits);

	/* A decimal constant too large for every type of its list violates a constraint (C99 6.4.4p2); the later standards warn and take unsigned long long. */
	if (fits == 0 && lexer->options->standard != FE_STD_C89 && is_decimal != 0 && is_unsigned == 0) {
		if (lexer->options->pedantic_errors != 0)
			zc_error(lexer->diag, &pp_token->loc, "integer constant is too large for its type; it is unsigned long long");
		else
			zc_warning(lexer->diag, &pp_token->loc, "integer constant is too large for its type; it is unsigned long long");

		type = FE_ICT_ULLONG;
		fits = 1;
	}

	if (fits == 0) {
		zc_error(lexer->diag, &pp_token->loc, "integer constant \"%s\" is too large for its type", text);
		token_set_zero_int(token);
		return 0;
	}

	token->int_value = value;
	token->int_type = type;

	/* Succeeded: the integer constant has its value and type. */
	return 1;
}

/*
 * Converts length binary digits (0 and 1, no prefix, no suffix): 0, or 1 when the value does not fit in 64 bits.
 *
 * Values referenced: [C23] 6.4.4.2 paragraph 1 (a binary constant is the
 * digits 0 and 1 after the prefix 0b or 0B).
 */
static int
parse_binary_digits(
	const char *digits,
	size_t length,
	uint64_t *value)
{
	size_t index;
	uint64_t accumulated;

	/* Shifts each digit in; a 1 shifted out of the top would be lost. */
	accumulated = 0;
	for (index = 0; index < length; index++) {
		if ((accumulated >> 63) != 0)
			return 1;

		accumulated = (accumulated << 1) | (uint64_t)(digits[index] - '0');
	}

	/* Publishes the value. */
	*value = accumulated;

	/* Succeeded: the digits fit in 64 bits. */
	return 0;
}

/*
 * Tells whether a digit separator may stand next to character: 1 or 0.
 *
 * Values referenced: [C23] 6.4.4.2 and 6.4.4.3 (a separator is written
 * between two digits of one digit sequence: decimal digits, or hexadecimal
 * ones in the digits of a hexadecimal constant before its exponent).
 */
static int
separator_digit(
	int character,
	int is_hex_digit)
{
	int digit;

	/* A hexadecimal digit sequence takes the letters a to f. */
	if (is_hex_digit != 0) {
		digit = hex_digit_value(character);
		if (digit >= 0)
			return 1;

		return 0;
	}

	/* Any other digit sequence is decimal. */
	if (character >= '0' && character <= '9')
		return 1;

	/* Succeeded: no other character is a digit. */
	return 0;
}

/*
 * Copies a number without its digit separators into *stripped: 1, or 0 after a diagnostic.
 *
 * Procedure referenced: [C23] 6.4.4.2 (integer constants) and 6.4.4.3
 * (floating constants): a separator is written between two digits of the
 * same digit sequence, so none stands next to the prefix, the point, the
 * exponent letter, the sign or the suffix, and two do not follow each other.
 *
 * *stripped is the token with the text changed; the arena keeps the text.
 */
static int
strip_digit_separators(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	int is_hex,
	int is_float,
	struct pp_token *stripped)
{
	const char *text;
	char *copy;
	size_t length;
	size_t index;
	size_t count;
	int in_exponent;
	int before;
	int after;

	text = pp_token->spelling;
	length = pp_token->length;
	copy = zc_arena_alloc(lexer->arena, length + 1, 1);

	/* Walks the text; the exponent of a hexadecimal constant has decimal digits. */
	in_exponent = 0;
	count = 0;
	for (index = 0; index < length; index++) {
		if (is_hex != 0 && (text[index] == 'p' || text[index] == 'P'))
			in_exponent = 1;

		if (text[index] != '\'') {
			copy[count] = text[index];
			count++;
			continue;
		}

		/* A separator needs a digit on each side. */
		before = 0;
		after = 0;
		if (index > 0)
			before = separator_digit((unsigned char)text[index - 1], is_hex != 0 && in_exponent == 0);

		if (index + 1 < length)
			after = separator_digit((unsigned char)text[index + 1], is_hex != 0 && in_exponent == 0);

		if (before == 0 || after == 0) {
			if (is_float != 0)
				zc_error(lexer->diag, &pp_token->loc, "invalid digit separator in a floating constant");
			else
				zc_error(lexer->diag, &pp_token->loc, "invalid digit separator in an integer constant");

			return 0;
		}
	}

	copy[count] = '\0';
	*stripped = *pp_token;
	stripped->spelling = copy;
	stripped->length = count;

	/* Succeeded: the digits are one run. */
	return 1;
}

/*
 * Tells whether a floating constant ends in the suffix of a decimal floating type: 1 or 0.
 *
 * Values referenced: [C23] 6.4.4.3 (the decimal floating suffixes df, dd,
 * dl, DF, DD and DL).  The text before the suffix must itself be a
 * floating constant without a suffix.
 */
static int
has_decimal_float_suffix(
	const char *text,
	size_t length)
{
	size_t mantissa_length;
	enum fe_float_const_type type;
	int first;
	int second;
	int valid;

	/* The suffix is two letters of the same case, d first. */
	if (length < 3)
		return 0;

	first = (unsigned char)text[length - 2];
	second = (unsigned char)text[length - 1];
	valid = 0;
	if (first == 'd' && (second == 'f' || second == 'd' || second == 'l'))
		valid = 1;
	else if (first == 'D' && (second == 'F' || second == 'D' || second == 'L'))
		valid = 1;

	if (valid == 0)
		return 0;

	/* What comes before it has to be a whole floating constant. */
	valid = float_syntax(text, length - 2, &mantissa_length, &type);
	if (valid == 0 || mantissa_length != length - 2)
		return 0;

	/* Succeeded: a floating constant with a decimal suffix. */
	return 1;
}

/*
 * Finds the GNU imaginary suffix of a number: 1 with *position at its letter, or 0 when it has none.
 *
 * The suffix is one of the letters i, I, j and J, among the letters of the
 * suffix of the constant and in any place there: only the letters f, F, l
 * and L of a floating constant, or u, U, l and L of an integer constant, may
 * follow it.  None of the four letters is a digit, so it cannot stand
 * elsewhere in a well-formed constant.  A number with two of them has no
 * suffix that this function takes, and stays invalid.
 */
static int
imaginary_suffix(
	const char *text,
	size_t length,
	int is_float,
	size_t *position)
{
	size_t index;
	size_t count;
	int character;

	/* Finds the letter, which has to be the only one of its kind. */
	count = 0;
	for (index = 0; index < length; index++) {
		character = (unsigned char)text[index];
		if (character == 'i' || character == 'I' || character == 'j' || character == 'J') {
			*position = index;
			count++;
		}
	}

	if (count != 1 || *position == 0)
		return 0;

	/* What follows it is the rest of the suffix. */
	for (index = *position + 1; index < length; index++) {
		character = (unsigned char)text[index];
		if (character == 'l' || character == 'L')
			continue;

		if (is_float != 0 && (character == 'f' || character == 'F'))
			continue;

		if (is_float == 0 && (character == 'u' || character == 'U'))
			continue;

		return 0;
	}

	/* Succeeded: the letter is in the suffix. */
	return 1;
}

/*
 * Converts a pp-number that is a decimal floating constant: 1, or 0 after a diagnostic.
 */
static int
convert_float(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	struct fe_token *token)
{
	size_t mantissa_length;
	enum fe_float_const_type type;
	enum zc_fp_format format;
	unsigned status;
	int is_decimal_suffix;
	int valid;

	token_begin(token, pp_token, FE_T_FLOAT_CONST);

	/* Checks the form and splits off the suffix. */
	valid = float_syntax(pp_token->spelling, pp_token->length, &mantissa_length, &type);
	if (valid == 0) {
		/* C23 names the suffixes of the decimal floating types, which this compiler does not support. */
		is_decimal_suffix = 0;
		if (lexer->options->standard >= FE_STD_C23)
			is_decimal_suffix = has_decimal_float_suffix(pp_token->spelling, pp_token->length);

		if (is_decimal_suffix != 0)
			zc_error(lexer->diag, &pp_token->loc, "decimal floating constants are not supported");
		else
			zc_error(lexer->diag, &pp_token->loc, "invalid floating constant \"%s\"", pp_token->spelling);

		token_set_zero_int(token);
		return 0;
	}

	/* The suffix picks the type, and the type the format the value is rounded to. */
	format = ZC_FP_BINARY64;
	if (type == FE_FCT_FLOAT)
		format = ZC_FP_BINARY32;
	else if (type == FE_FCT_LONG_DOUBLE)
		format = lexer->target->long_double_format;

	/* Converts with exact arithmetic, rounding to nearest. */
	status = zc_fp_parse_decimal(pp_token->spelling, mantissa_length, format, &token->float_value);
	if ((status & ZC_FP_INVALID) != 0) {
		zc_error(lexer->diag, &pp_token->loc, "invalid floating constant \"%s\"", pp_token->spelling);
		token_set_zero_int(token);
		return 0;
	}

	/* A value past the type's range is an error; one below it is zero or subnormal and is not. */
	if ((status & ZC_FP_OVERFLOW) != 0) {
		zc_error(lexer->diag, &pp_token->loc, "floating constant \"%s\" is out of range", pp_token->spelling);
		token_set_zero_int(token);
		return 0;
	}

	token->float_type = type;

	/* Succeeded: the floating constant has its value and type. */
	return 1;
}

/*
 * Returns the value of a hexadecimal digit, or -1 when the character is not one.
 */
static int
hex_digit_value(
	int character)
{
	/* The digits 0 to 9, a to f and A to F. */
	if (character >= '0' && character <= '9')
		return character - '0';
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Any other character is not a digit. */
	return -1;
}

/*
 * Tells whether an integer constant type is signed: 1 or 0.
 */
static int
int_const_type_is_signed(
	enum fe_int_const_type type)
{
	/* int, long and long long are signed; their unsigned forms are not. */
	if (type == FE_ICT_INT)
		return 1;
	if (type == FE_ICT_LONG)
		return 1;
	if (type == FE_ICT_LLONG)
		return 1;

	return 0;
}

/*
 * Returns the target type an integer constant type is sized by.
 */
static enum zc_ctype
int_const_type_ctype(
	enum fe_int_const_type type)
{
	/* The unsigned and signed forms of a type have the same size. */
	switch (type) {
	case FE_ICT_INT:
	case FE_ICT_UINT:
		return ZC_CT_INT;
	case FE_ICT_LONG:
	case FE_ICT_ULONG:
		return ZC_CT_LONG;
	default:
		break;
	}

	return ZC_CT_LONG_LONG;
}

/*
 * Returns the spelling of a punctuator, for messages.
 */
static const char *
punct_text(
	enum fe_punct punct)
{
	unsigned entry_count;
	unsigned index;

	/* Searches the table for the punctuator. */
	entry_count = (unsigned)(sizeof(punct_table) / sizeof(punct_table[0]));
	for (index = 0; index < entry_count; index++) {
		if (punct_table[index].punct == punct)
			return punct_table[index].text;
	}

	/* A value that is not a punctuator has no spelling. */
	return "?";
}

/*
 * Diagnoses a preprocessing token the parser cannot take: # and ## outside a directive, and any character that is not part of a C token.
 */
static void
diagnose_stray_character(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token)
{
	int character;

	/* A # or ## that reaches the parser has no meaning outside macro definitions. */
	if (pp_token->kind == PP_TOKEN_PUNCTUATOR) {
		zc_error(lexer->diag, &pp_token->loc, "stray '%s' in program", pp_token->spelling);
		return;
	}

	/* Shows a printable character as it is and anything else by its code. */
	character = (unsigned char)pp_token->spelling[0];
	if (character >= 0x20 && character < 0x7f)
		zc_error(lexer->diag, &pp_token->loc, "stray '%c' in program", character);
	else
		zc_error(lexer->diag, &pp_token->loc, "stray '\\%o' in program", (unsigned)character);
}

/*
 * Writes elements into bytes, element_size bytes each in the target's byte order.
 */
static void
write_elements(
	const struct zc_vec *elements,
	unsigned element_size,
	int big_endian,
	unsigned char *bytes)
{
	const uint64_t *values;
	size_t index;

	/* Stores each element's bytes in the byte order of the target. */
	values = elements->items;
	for (index = 0; index < elements->count; index++)
		zc_put_endian(bytes + index * element_size, values[index], element_size, big_endian);
}

/*
 * Converts a hexadecimal floating constant (C99 6.4.4.2): 1, or 0 after a diagnostic.
 *
 * Procedure referenced: [C99] 6.4.4.2 paragraphs 1 to 4 (the digits after 0x,
 * an optional point, the required binary exponent, and the suffix f, F, l or
 * L that picks float or long double over the default double).
 *
 * The suffix letters f and F are hexadecimal digits, so the suffix is only
 * looked for after the exponent.  A failed conversion leaves an int constant
 * of value 0.
 */
static int
parse_hex_float(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	struct fe_token *token)
{
	const char *text;
	size_t length;
	size_t index;
	enum fe_float_const_type type;
	enum zc_fp_format format;
	unsigned status;
	int character;

	token_begin(token, pp_token, FE_T_FLOAT_CONST);
	text = pp_token->spelling;
	length = pp_token->length;

	/* Finds the binary exponent letter after the digits and takes the exponent with its sign and digits. */
	index = 2;
	while (index < length && text[index] != 'p' && text[index] != 'P')
		index++;

	if (index < length) {
		index++;
		if (index < length && (text[index] == '+' || text[index] == '-'))
			index++;

		while (index < length && text[index] >= '0' && text[index] <= '9')
			index++;
	}

	/* What follows the exponent is the suffix, at most one letter. */
	type = FE_FCT_DOUBLE;
	if (index < length) {
		character = (unsigned char)text[index];
		if (character == 'f' || character == 'F') {
			type = FE_FCT_FLOAT;
		} else if (character == 'l' || character == 'L') {
			type = FE_FCT_LONG_DOUBLE;
		} else {
			zc_error(lexer->diag, &pp_token->loc, "invalid hexadecimal floating constant \"%s\"", text);
			token_set_zero_int(token);
			return 0;
		}

		if (index + 1 != length) {
			zc_error(lexer->diag, &pp_token->loc, "invalid hexadecimal floating constant \"%s\"", text);
			token_set_zero_int(token);
			return 0;
		}
	}

	/* The suffix picks the type, and the type the format the value is rounded to. */
	format = ZC_FP_BINARY64;
	if (type == FE_FCT_FLOAT)
		format = ZC_FP_BINARY32;
	else if (type == FE_FCT_LONG_DOUBLE)
		format = lexer->target->long_double_format;

	/* Converts the digits and the exponent, which lie between the 0x and the suffix. */
	status = zc_fp_parse_hex(text + 2, index - 2, format, &token->float_value);
	if ((status & ZC_FP_INVALID) != 0) {
		zc_error(lexer->diag, &pp_token->loc, "invalid hexadecimal floating constant \"%s\"", text);
		token_set_zero_int(token);
		return 0;
	}

	/* A value past the type's range is an error, as for a decimal constant. */
	if ((status & ZC_FP_OVERFLOW) != 0) {
		zc_error(lexer->diag, &pp_token->loc, "floating constant \"%s\" is out of range", text);
		token_set_zero_int(token);
		return 0;
	}

	token->float_type = type;
	token->hex_float = 1;

	/* Succeeded: the hexadecimal floating constant has its value and type. */
	return 1;
}

/*
 * Decodes the universal character name whose letter u or U is at *cursor: 1 with the code point and *cursor past the name, or 0 after a diagnostic.
 *
 * Procedure referenced: [C99] 6.4.3 (\\u and four hexadecimal digits, \\U and
 * eight; paragraph 2 up to [C17]: the value shall not be below 00A0 other
 * than 0024, 0040 and 0060, nor in D800 to DFFF; [C23] paragraph 2: in a
 * character constant or string literal only D800 to DFFF is forbidden;
 * above 10FFFF is refused in every edition).
 */
static int
decode_ucn(
	struct fe_lexer *lexer,
	const char **cursor,
	const char *end,
	uint64_t *code_point,
	const struct zc_loc *loc)
{
	const char *start;
	char spelling[16];
	size_t length;
	int forbidden;
	int status;

	/* The name begins at the backslash before the letter. */
	start = *cursor - 1;

	/* Reads the digits; a name that is too short is incomplete. */
	status = read_ucn(cursor, end, code_point);
	if (status == 0) {
		zc_error(lexer->diag, loc, "incomplete universal character name");
		return 0;
	}

	forbidden = ucn_is_forbidden(*code_point, lexer->options->standard);

	/* A value the constraint forbids is named as it was written. */
	if (forbidden != 0) {
		length = (size_t)(*cursor - start);
		memcpy(spelling, start, length);
		spelling[length] = '\0';
		zc_error(lexer->diag, loc, "universal character name %s is not allowed", spelling);
		return 0;
	}

	/* Succeeded: the code point is allowed. */
	return 1;
}

/*
 * Reads the digits of a universal character name whose letter u or U is at *cursor, without any diagnostic: 1, or 0 when the letter or the digits are missing.
 *
 * *cursor moves past the name only on success.
 */
static int
read_ucn(
	const char **cursor,
	const char *end,
	uint64_t *code_point)
{
	const char *text;
	uint64_t value;
	unsigned digit_count;
	unsigned index;
	int digit;

	text = *cursor;

	/* The letter gives the number of digits: u four, U eight. */
	if (text >= end)
		return 0;

	if (*text == 'u')
		digit_count = 4;
	else if (*text == 'U')
		digit_count = 8;
	else
		return 0;

	if ((size_t)(end - text) < (size_t)digit_count + 1)
		return 0;

	/* Reads the hexadecimal digits into the value. */
	value = 0;
	for (index = 1; index <= digit_count; index++) {
		digit = hex_digit_value((unsigned char)text[index]);
		if (digit < 0)
			return 0;

		value = value * 16 + (uint64_t)digit;
	}

	/* Succeeded: the code point. */
	*code_point = value;
	*cursor = text + digit_count + 1;
	return 1;
}

/*
 * Tells whether a code point may not be written as a universal character name in a character constant or string literal: 1 or 0.
 *
 * The rule for a name in an identifier is checked by the preprocessor.
 *
 * Values referenced: [C99] 6.4.3 paragraph 2 up to [C17] (below 00A0 only
 * 0024, 0040 and 0060 are allowed); [C23] 6.4.3 paragraph 2 (inside a
 * literal only D800 to DFFF and above 10FFFF are forbidden).
 */
static int
ucn_is_forbidden(
	uint64_t code_point,
	enum fe_standard standard)
{
	/* Before C23, below 00A0 only the three characters of the basic set that have no other spelling are allowed; from C23 on a literal may hold any of them. */
	if (code_point < 0xA0 && standard < FE_STD_C23) {
		if (code_point == 0x24 || code_point == 0x40 || code_point == 0x60)
			return 0;

		return 1;
	}

	/* The surrogates are not characters. */
	if (code_point >= 0xD800 && code_point <= 0xDFFF)
		return 1;

	/* Nothing above the last Unicode code point. */
	if (code_point > 0x10FFFF)
		return 1;

	/* Succeeded: the name is allowed. */
	return 0;
}

/*
 * Writes a code point as UTF-8 and returns the number of bytes, one to four.
 *
 * Values referenced: RFC 3629 (the byte layouts of UTF-8).
 */
static unsigned
encode_utf8(
	uint64_t code_point,
	unsigned char bytes[4])
{
	/* One byte for ASCII. */
	if (code_point < 0x80) {
		bytes[0] = (unsigned char)code_point;
		return 1;
	}

	/* Two bytes up to 07FF: 110xxxxx 10xxxxxx. */
	if (code_point < 0x800) {
		bytes[0] = (unsigned char)(0xC0 | (code_point >> 6));
		bytes[1] = (unsigned char)(0x80 | (code_point & 0x3F));
		return 2;
	}

	/* Three bytes up to FFFF: 1110xxxx 10xxxxxx 10xxxxxx. */
	if (code_point < 0x10000) {
		bytes[0] = (unsigned char)(0xE0 | (code_point >> 12));
		bytes[1] = (unsigned char)(0x80 | ((code_point >> 6) & 0x3F));
		bytes[2] = (unsigned char)(0x80 | (code_point & 0x3F));
		return 3;
	}

	/* Four bytes: 11110xxx 10xxxxxx 10xxxxxx 10xxxxxx. */
	bytes[0] = (unsigned char)(0xF0 | (code_point >> 18));
	bytes[1] = (unsigned char)(0x80 | ((code_point >> 12) & 0x3F));
	bytes[2] = (unsigned char)(0x80 | ((code_point >> 6) & 0x3F));
	bytes[3] = (unsigned char)(0x80 | (code_point & 0x3F));
	return 4;
}

/*
 * Appends the elements a universal character name stands for: 1, or 0 after a diagnostic.
 *
 * A wide literal takes the code point as one element, which must fit
 * wchar_t (limit).  A narrow literal takes its UTF-8 bytes, one element each
 * (the execution character set is UTF-8, which [C99] 5.2.1.2 leaves to the
 * implementation).
 */
static int
push_ucn_elements(
	struct fe_lexer *lexer,
	const struct zc_loc *loc,
	enum fe_char_kind kind,
	uint64_t limit,
	uint64_t code_point,
	struct zc_vec *elements)
{
	unsigned char bytes[4];
	unsigned count;
	unsigned index;
	uint64_t *slot;

	/* A u literal holds a code point above FFFF as a surrogate pair. */
	if (kind == FE_CHAR_UTF16) {
		encode_utf16(code_point, elements);
		return 1;
	}

	/* A wide or U literal holds the code point in one element, which must fit. */
	if (kind == FE_CHAR_WIDE || kind == FE_CHAR_UTF32) {
		if (code_point > limit) {
			zc_error(lexer->diag, loc, "universal character name is out of range for a wide character");
			return 0;
		}

		slot = zc_vec_push(elements);
		*slot = code_point;
		return 1;
	}

	/* A narrow literal holds the UTF-8 bytes of the code point. */
	count = encode_utf8(code_point, bytes);
	for (index = 0; index < count; index++) {
		slot = zc_vec_push(elements);
		*slot = bytes[index];
	}

	/* Succeeded: the elements are appended. */
	return 1;
}

/*
 * Returns the spelling an identifier is known by, and its length in *length.
 *
 * In the later standards a universal character name inside a name stands
 * for its character, which is spelled in UTF-8 (so é and the UTF-8
 * bytes of that character are one name).  The converted spelling is interned
 * in the preprocessor's table, so equal names compare equal by pointer.  No
 * diagnostic is made: the preprocessor reported a forbidden name already, and
 * a malformed one was never part of the identifier.
 */
static const char *
identifier_spelling(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	size_t *length)
{
	struct zc_buf converted;
	const char *text;
	const char *cursor;
	const char *interned;
	unsigned char bytes[4];
	uint64_t code_point;
	size_t size;
	size_t index;
	unsigned count;
	int status;

	text = pp_token->spelling;
	size = pp_token->length;
	*length = size;

	/* C90 has no universal character names, and a name without a backslash has nothing to convert. */
	if (lexer->options->standard == FE_STD_C89)
		return text;

	if (memchr(text, '\\', size) == NULL)
		return text;

	/* Rewrites each universal character name as the UTF-8 bytes of its character. */
	zc_buf_init(&converted);
	index = 0;
	while (index < size) {
		if (text[index] == '\\') {
			cursor = text + index + 1;
			status = read_ucn(&cursor, text + size, &code_point);
			if (status != 0) {
				count = encode_utf8(code_point, bytes);
				zc_buf_append(&converted, bytes, count);
				index = (size_t)(cursor - text);
				continue;
			}
		}

		zc_buf_putc(&converted, (unsigned char)text[index]);
		index++;
	}

	/* Interns the converted spelling. */
	interned = pp_intern(lexer->pp, (const char *)converted.data, converted.length);
	*length = converted.length;
	zc_buf_free(&converted);

	/* Succeeded: the interned UTF-8 spelling. */
	return interned;
}

/*
 * Appends a code point as UTF-16 elements: 1, or 0 for a value that is not a code point.
 *
 * Procedure referenced: [C17] 6.4.5p6 (a u literal is encoded as UTF-16, the
 * code points above FFFF as a surrogate pair) and RFC 2781 clause 2.1: the
 * pair is D800 + ((c - 10000) >> 10) and DC00 + ((c - 10000) & 3FF).
 *
 * The values D800 to DFFF are not code points; the callers have refused them
 * as universal character names, and a source character cannot be one.
 */
static int
encode_utf16(
	uint64_t code_point,
	struct zc_vec *elements)
{
	uint64_t *slot;
	uint64_t offset;

	/* Nothing above U+10FFFF is a code point. */
	if (code_point > 0x10FFFF)
		return 0;

	/* A code point of the basic plane is one element. */
	if (code_point < 0x10000) {
		slot = zc_vec_push(elements);
		*slot = code_point;
		return 1;
	}

	/* Any other is the high and the low surrogate. */
	offset = code_point - 0x10000;
	slot = zc_vec_push(elements);
	*slot = 0xD800 + (offset >> 10);
	slot = zc_vec_push(elements);
	*slot = 0xDC00 + (offset & 0x3FF);

	/* Succeeded: the elements are appended. */
	return 1;
}

/*
 * Makes the token source read a pragma's pp tokens in place of the
 * preprocessor until fe_lexer_pop, after saving its state into *saved.
 *
 * Procedure referenced: [OMP52] 3.1 (the directive-specification is a
 * sequence of preprocessing tokens; clause arguments are C expressions).
 */
void
fe_lexer_push_array(
	struct fe_lexer *lexer,
	const struct pp_token *tokens,
	unsigned count,
	const struct zc_loc *end_loc,
	struct fe_lexer_saved *saved)
{
	/* Directives do not nest. */
	if (lexer->array_active != 0)
		zc_internal_error(__FILE__, __LINE__, "the token array is already pushed");

	/* Saves the state the array's reads would disturb. */
	memcpy(saved->ahead, lexer->ahead, sizeof(saved->ahead));
	saved->ahead_start = lexer->ahead_start;
	saved->ahead_count = lexer->ahead_count;
	saved->pending = lexer->pending;
	saved->has_pending = lexer->has_pending;
	saved->at_end = lexer->at_end;

	/* Starts the array from an empty ring; an END held back at the end of the input is not the array's. */
	lexer->ahead_start = 0;
	lexer->ahead_count = 0;
	lexer->has_pending = 0;
	lexer->at_end = 0;

	/* Reads the array from its first token. */
	lexer->array = tokens;
	lexer->array_count = count;
	lexer->array_next = 0;
	lexer->array_end_loc = *end_loc;
	lexer->array_active = 1;
}

/*
 * Ends the array of fe_lexer_push_array and puts the saved state back.
 */
void
fe_lexer_pop(
	struct fe_lexer *lexer,
	const struct fe_lexer_saved *saved)
{
	/* There must be an array to end. */
	if (lexer->array_active == 0)
		zc_internal_error(__FILE__, __LINE__, "no token array is pushed");

	/* Puts back what the push saved; what the array's reads left is dropped. */
	memcpy(lexer->ahead, saved->ahead, sizeof(lexer->ahead));
	lexer->ahead_start = saved->ahead_start;
	lexer->ahead_count = saved->ahead_count;
	lexer->pending = saved->pending;
	lexer->has_pending = saved->has_pending;
	lexer->at_end = saved->at_end;

	/* The preprocessor is the source again. */
	lexer->array = NULL;
	lexer->array_count = 0;
	lexer->array_next = 0;
	lexer->array_active = 0;
}

/*
 * Consumes the current token after claiming its unclaimed pragmas silently.
 */
void
fe_skip_token(
	struct fe_lexer *lexer)
{
	const struct fe_token *token;
	struct fe_pragma *pragma;

	/* Claims what no entry processed, so fe_advance has nothing to diagnose. */
	token = fe_peek(lexer, 0);
	fe_lexer_take_options(lexer);
	for (pragma = token->pragmas; pragma != NULL; pragma = pragma->next) {
		if (pragma->claimed == 0)
			fe_pragma_claim(lexer, pragma);
	}

	fe_advance(lexer);
}

/* Claims the options pragmas of the current token and puts them in the list of those to carry out. */
void
fe_lexer_take_options(
	struct fe_lexer *lexer)
{
	const struct fe_token *token;
	struct fe_pragma *pragma;

	/* The list keeps the order of the source. */
	token = fe_peek(lexer, 0);
	for (pragma = token->pragmas; pragma != NULL; pragma = pragma->next) {
		if (pragma->kind != FE_PRAGMA_OPTIONS || pragma->claimed != 0)
			continue;

		fe_pragma_claim(lexer, pragma);
		if (lexer->options_first == NULL)
			lexer->options_first = pragma;
		else
			lexer->options_last->next_options = pragma;

		lexer->options_last = pragma;
	}
}

/*
 * Marks a pragma as processed and counts the claim.
 */
void
fe_pragma_claim(
	struct fe_lexer *lexer,
	struct fe_pragma *pragma)
{
	/* A pragma is processed once. */
	if (pragma->claimed != 0)
		zc_internal_error(__FILE__, __LINE__, "a pragma is claimed twice");

	pragma->claimed = 1;
	lexer->pragmas_claimed++;
}
