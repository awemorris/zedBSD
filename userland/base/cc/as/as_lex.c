/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tokenizer of one assembly statement: names, numbers in every base
 * the syntax allows, numeric local label references ("1b", "2f"), quoted
 * strings with escapes, and punctuators.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"

ZC_STUB_STATIC static int as_lex_number(struct as_lexer *lex, struct as_token *token);
ZC_STUB_STATIC static int as_lex_string(struct as_lexer *lex, struct as_token *token);
ZC_STUB_STATIC static void as_lex_name(struct as_lexer *lex, struct as_token *token);
ZC_STUB_STATIC static void as_lex_punct(struct as_lexer *lex, struct as_token *token);
ZC_STUB_STATIC static void as_lex_skip_space(struct as_lexer *lex);

/*
 * Starts a cursor over one statement of length bytes at text.
 */
void
as_lex_init(
	struct as_lexer *lex,
	const char *text,
	size_t length,
	const struct zc_loc *loc,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
}

/*
 * Frees the string a cursor decoded last.
 */
void
as_lex_free(
	struct as_lexer *lex)
{
	ZC_UNUSED_PARAMETER(lex);

	ZC_STUB();
}

/*
 * 0, or -1 after a diagnostic (bad number, bad escape).
 */
int
as_lex_next(
	struct as_lexer *lex,
	struct as_token *token)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return -1;
}

/*
 * Reads the next token without consuming it: 0, or -1 after a diagnostic.
 */
int
as_lex_peek(
	struct as_lexer *lex,
	struct as_token *token)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return -1;
}

/*
 * 1 and consumes when the next token is that punctuator.
 */
int
as_lex_accept(
	struct as_lexer *lex,
	int punct)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(punct);

	ZC_STUB();
	return 0;
}

/*
 * 1 when only AS_TOK_END remains.
 */
int
as_lex_at_end(
	struct as_lexer *lex)
{
	ZC_UNUSED_PARAMETER(lex);

	ZC_STUB();
	return 0;
}

/* Reads a number or a numeric label reference: 0, or -1 after a diagnostic. */
ZC_STUB_STATIC static int
as_lex_number(
	struct as_lexer *lex,
	struct as_token *token)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return -1;
}

/* Reads a quoted string and decodes its escapes: 0, or -1 after a diagnostic. */
ZC_STUB_STATIC static int
as_lex_string(
	struct as_lexer *lex,
	struct as_token *token)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
	return -1;
}

/* Reads a name of letters, digits, '_', '.' and '$'. */
ZC_STUB_STATIC static void
as_lex_name(
	struct as_lexer *lex,
	struct as_token *token)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
}

/* Reads one or two punctuator characters. */
ZC_STUB_STATIC static void
as_lex_punct(
	struct as_lexer *lex,
	struct as_token *token)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(token);

	ZC_STUB();
}

/* Skips spaces and tabs. */
ZC_STUB_STATIC static void
as_lex_skip_space(
	struct as_lexer *lex)
{
	ZC_UNUSED_PARAMETER(lex);

	ZC_STUB();
}
