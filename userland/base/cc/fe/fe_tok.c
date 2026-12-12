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

ZC_STUB_STATIC static int lexer_read_pp(struct fe_lexer *lexer, struct pp_token *token);
ZC_STUB_STATIC static int lexer_produce(struct fe_lexer *lexer, struct fe_token *token);
ZC_STUB_STATIC static void keyword_add(struct fe_lexer *lexer, const char *text, enum fe_keyword keyword);
ZC_STUB_STATIC static enum fe_keyword keyword_lookup(const struct fe_lexer *lexer, const char *spelling, int from_system_header);
ZC_STUB_STATIC static enum fe_punct punct_lookup(const char *spelling, size_t length);
ZC_STUB_STATIC static int integer_suffix(const char *text, size_t length, int *is_unsigned, unsigned *long_count);
ZC_STUB_STATIC static enum fe_int_const_type integer_type(const struct zc_target *target, enum fe_standard standard, uint64_t value, int is_decimal, int is_unsigned, unsigned long_count, int *fits);
ZC_STUB_STATIC static int float_syntax(const char *text, size_t length, size_t *mantissa_length, enum fe_float_const_type *type);
ZC_STUB_STATIC static int decode_escape(struct fe_lexer *lexer, const char **cursor, const char *end, uint64_t limit, uint64_t *value, const struct zc_loc *loc);
ZC_STUB_STATIC static int decode_literal(struct fe_lexer *lexer, const struct pp_token *pp_token, int wide, struct zc_vec *elements);
ZC_STUB_STATIC static int decode_utf8(const char **cursor, const char *end, uint64_t *code_point);
ZC_STUB_STATIC static uint64_t signed_limit(const struct zc_target *target, enum zc_ctype ctype);
ZC_STUB_STATIC static uint64_t unsigned_limit(const struct zc_target *target, enum zc_ctype ctype);
ZC_STUB_STATIC static int parse_hex_float(struct fe_lexer *lexer, const struct pp_token *pp_token, struct fe_token *token);
ZC_STUB_STATIC static int decode_ucn(struct fe_lexer *lexer, const char **cursor, const char *end, uint64_t *code_point, const struct zc_loc *loc);
ZC_STUB_STATIC static int encode_utf16(uint64_t code_point, struct zc_vec *elements);

/*
 * Initializes a token source over pp and interns the keyword spellings of the selected standard in the preprocessor's table.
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
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
}

/*
 * Distance 0..3.
 */
const struct fe_token *
fe_peek(
	struct fe_lexer *lexer,
	unsigned distance)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(distance);

	ZC_STUB();
	return NULL;
}

/*
 * Consumes the current token.
 */
void
fe_advance(
	struct fe_lexer *lexer)
{
	ZC_UNUSED_PARAMETER(lexer);

	ZC_STUB();
}

/*
 * Consumes and returns 1 when it matches.
 */
int
fe_accept_punct(
	struct fe_lexer *lexer,
	enum fe_punct punct)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(punct);

	ZC_STUB();
	return 0;
}

/*
 * Diagnoses when missing; 1/0.
 */
int
fe_expect_punct(
	struct fe_lexer *lexer,
	enum fe_punct punct,
	const char *context)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(punct);
	ZC_UNUSED_PARAMETER(context);

	ZC_STUB();
	return 0;
}

/*
 * Consumes the current token when it is keyword: 1, else 0.
 */
int
fe_accept_keyword(
	struct fe_lexer *lexer,
	enum fe_keyword keyword)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(keyword);

	ZC_STUB();
	return 0;
}

/*
 * Converts a pp-number to an integer or floating constant token (C90 6.1.3.1, 6.1.3.2): 1, or 0 after a diagnostic.
 */
int
fe_convert_pp_number(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	struct fe_token *token)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(pp_token);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return 0;
}

/*
 * Converts a character constant to its value (C90 6.1.3.4): 1, or 0 after a diagnostic.
 */
int
fe_convert_char_constant(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	struct fe_token *token)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(pp_token);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return 0;
}

/*
 * Concatenates adjacent string literals into one token with its element bytes in target order (C90 6.1.4): 1, or 0 after a diagnostic.
 */
int
fe_convert_string(
	struct fe_lexer *lexer,
	const struct pp_token *literals,
	unsigned literal_count,
	struct fe_token *token)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(literals);
	ZC_UNUSED_PARAMETER(literal_count);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return 0;
}

/* Pending token first, else pp_next. */
ZC_STUB_STATIC static int
lexer_read_pp(
	struct fe_lexer *lexer,
	struct pp_token *token)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return 0;
}

/* One parser token from one or more pp tokens. */
ZC_STUB_STATIC static int
lexer_produce(
	struct fe_lexer *lexer,
	struct fe_token *token)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return 0;
}

/* Intern and record. */
ZC_STUB_STATIC static void
keyword_add(
	struct fe_lexer *lexer,
	const char *text,
	enum fe_keyword keyword)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(keyword);

	ZC_STUB();
}

/* Pointer comparison; inline under C89 pedantic only inside system headers. */
ZC_STUB_STATIC static enum fe_keyword
keyword_lookup(
	const struct fe_lexer *lexer,
	const char *spelling,
	int from_system_header)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(spelling);
	ZC_UNUSED_PARAMETER(from_system_header);

	ZC_STUB();
	return FE_KW_NONE;
}

/* Returns the punctuator a spelling names, or FE_P_NONE. */
ZC_STUB_STATIC static enum fe_punct
punct_lookup(
	const char *spelling,
	size_t length)
{
	ZC_UNUSED_PARAMETER(spelling);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return FE_P_NONE;
}

/* 1 valid, 0 invalid. */
ZC_STUB_STATIC static int
integer_suffix(
	const char *text,
	size_t length,
	int *is_unsigned,
	unsigned *long_count)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(is_unsigned);
	ZC_UNUSED_PARAMETER(long_count);

	ZC_STUB();
	return 0;
}

/* The type lists of the selected standard. */
ZC_STUB_STATIC static enum fe_int_const_type
integer_type(
	const struct zc_target *target,
	enum fe_standard standard,
	uint64_t value,
	int is_decimal,
	int is_unsigned,
	unsigned long_count,
	int *fits)
{
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(standard);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(is_decimal);
	ZC_UNUSED_PARAMETER(is_unsigned);
	ZC_UNUSED_PARAMETER(long_count);
	ZC_UNUSED_PARAMETER(fits);

	ZC_STUB();
	return FE_ICT_INT;
}

/* Checks a floating constant's form and splits off its suffix: 1 valid, 0 invalid. */
ZC_STUB_STATIC static int
float_syntax(
	const char *text,
	size_t length,
	size_t *mantissa_length,
	enum fe_float_const_type *type)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(mantissa_length);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Decodes one escape sequence of a character constant or string literal (C90 6.1.3.4) */
ZC_STUB_STATIC static int
decode_escape(
	struct fe_lexer *lexer,
	const char **cursor,
	const char *end,
	uint64_t limit,
	uint64_t *value,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(cursor);
	ZC_UNUSED_PARAMETER(end);
	ZC_UNUSED_PARAMETER(limit);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return 0;
}

/* Uint64_t element values, no terminator. */
ZC_STUB_STATIC static int
decode_literal(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	int wide,
	struct zc_vec *elements)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(pp_token);
	ZC_UNUSED_PARAMETER(wide);
	ZC_UNUSED_PARAMETER(elements);

	ZC_STUB();
	return 0;
}

/* Wide literals only. */
ZC_STUB_STATIC static int
decode_utf8(
	const char **cursor,
	const char *end,
	uint64_t *code_point)
{
	ZC_UNUSED_PARAMETER(cursor);
	ZC_UNUSED_PARAMETER(end);
	ZC_UNUSED_PARAMETER(code_point);

	ZC_STUB();
	return 0;
}

/* Maximum of the signed type. */
ZC_STUB_STATIC static uint64_t
signed_limit(
	const struct zc_target *target,
	enum zc_ctype ctype)
{
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(ctype);

	ZC_STUB();
	return 0;
}

/* Returns the maximum of an unsigned type of the target. */
ZC_STUB_STATIC static uint64_t
unsigned_limit(
	const struct zc_target *target,
	enum zc_ctype ctype)
{
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(ctype);

	ZC_STUB();
	return 0;
}

/* Converts a hexadecimal floating constant (C99 6.4.4.2) */
ZC_STUB_STATIC static int
parse_hex_float(
	struct fe_lexer *lexer,
	const struct pp_token *pp_token,
	struct fe_token *token)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(pp_token);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return 0;
}

/* Decodes a universal character name (C99 6.4.3) */
ZC_STUB_STATIC static int
decode_ucn(
	struct fe_lexer *lexer,
	const char **cursor,
	const char *end,
	uint64_t *code_point,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(lexer);
	ZC_UNUSED_PARAMETER(cursor);
	ZC_UNUSED_PARAMETER(end);
	ZC_UNUSED_PARAMETER(code_point);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return 0;
}

/* Appends a code point as UTF-16 elements (C11 6.4.5) */
ZC_STUB_STATIC static int
encode_utf16(
	uint64_t code_point,
	struct zc_vec *elements)
{
	ZC_UNUSED_PARAMETER(code_point);
	ZC_UNUSED_PARAMETER(elements);

	ZC_STUB();
	return 0;
}
