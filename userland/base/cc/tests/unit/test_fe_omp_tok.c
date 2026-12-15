/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the token source with pragma lines: struct fe_pragma
 * attached to the next ordinary token (EOF included), lookahead that does
 * not change it, the diagnostics of fe_advance, fe_skip_token and
 * fe_pragma_claim, and the pp token array source of fe_lexer_push_array and
 * fe_lexer_pop ([OMP52] 3.1).
 *
 * Each source is opened with fe_test_lexer_open and openmp is set in both
 * pp_options and options before the first token is read (loop pragmas are
 * switched on by the cases that need them).  The arrays pushed are the
 * tokens of a real pragma line of the source, claimed before the push.
 * The expected values come from the specification or by hand, never from
 * the compiler's output.
 *
 * Cases:
 * 1. "#pragma omp parallel" then "x;": x carries one pragma (FE_PRAGMA_OMP,
 *    name omp, one token parallel, loc on line 1, end_loc at parallel); ";"
 *    carries none.
 * 2. Two pragma lines before x: two pragmas in source order.
 * 3. A pragma after the last declaration: attached to EOF; peeks past EOF
 *    give EOF.
 * 4. "#pragma omp" alone: tokens NULL, token_count 0.
 * 5. A loop pragma between two string literals: one token "ab" (bytes a, b,
 *    0) carrying the pragma, then ")".
 * 6. The input of 1 peeked to distance 3 first: attached the same way.
 * 7. Reading the input of 1 with fe_advance only: one error "OpenMP
 *    directive cannot appear here" at the pragma line.
 * 8. The same with "#pragma ivdep" (loop pragmas on, openmp off): one
 *    warning "pragma ignored here", no error.
 * 9. The input of 7 read with fe_skip_token: no diagnostic, pragmas_claimed
 *    grows by 1.
 * 10. fe_pragma_claim before fe_advance: no diagnostic.
 * 11. Array "n + 1" pushed after peeking 4 tokens: n, +, 1, then FE_T_EOF
 *     at end_loc and EOF again; after the pop the ring is a b c d, then e
 *     and ";".
 * 12. Array "sizeof ( \"ab\" )": sizeof, (, "ab", ), FE_T_EOF (the ")"
 *     pending after the string is not lost).
 * 13. An array pushed while the pp END is pending at EOF: barrier, then
 *     FE_T_EOF; after the pop EOF again and the EOF token's pragma
 *     unchanged.
 * 14. An array of 0 tokens: the first read is FE_T_EOF.
 * 15. openmp 0: no pragma attached, no diagnostic (as before).
 * 16. A pragma using a macro: the tokens are the expanded ones.
 * 17. A stray character after a pragma line: the stray diagnostic, and the
 *     pragma is attached to the next token.
 * 18 and later. Pragmas on different tokens, a pragma inside a run of
 *     string literals on an array token, a pragma on a keyword, a number
 *     and a character constant, and the claim counters.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"
#include "tests/unit/fe_testlib.h"

/*
 * Opens source with openmp on in both the preprocessor and the front end
 * options (and loop pragmas when loop is 1), and checks that it opened.
 */
static void
open_source(
	struct fe_test_unit *unit,
	const char *source,
	int loop)
{
	int status;

	/* Opens the preprocessor and the lexer over the text. */
	status = fe_test_lexer_open(unit, "x86_64", source);
	CHECK_I64(status, 0);

	/* Switches the pragma lines on before any token is read. */
	unit->pp_options.openmp = 1;
	unit->options.openmp = 1;
	unit->pp_options.loop_pragmas = loop;
}

/*
 * Checks that token is the identifier name.
 */
static void
expect_ident(
	const struct fe_token *token,
	const char *name)
{
	CHECK_U64(token->kind, FE_T_IDENT);
	CHECK_STR(token->spelling, name);
}

/*
 * Checks that token is the punctuator punct.
 */
static void
expect_punct(
	const struct fe_token *token,
	enum fe_punct punct)
{
	CHECK_U64(token->kind, FE_T_PUNCT);
	CHECK_U64(token->punct, punct);
}

/*
 * Counts the pragmas attached to token.
 */
static unsigned
pragma_count(
	const struct fe_token *token)
{
	const struct fe_pragma *pragma;
	unsigned count;

	count = 0;
	for (pragma = token->pragmas; pragma != NULL; pragma = pragma->next)
		count++;

	return count;
}

/*
 * Checks that pragma is an unclaimed OpenMP pragma of the one token text.
 */
static void
expect_omp_one(
	const struct fe_pragma *pragma,
	const char *text,
	unsigned long line)
{
	CHECK(pragma != NULL);
	if (pragma == NULL)
		return;

	CHECK_U64(pragma->kind, FE_PRAGMA_OMP);
	CHECK_STR(pragma->name, "omp");
	CHECK_U64(pragma->token_count, 1);
	CHECK(pragma->tokens != NULL);
	if (pragma->tokens != NULL)
		CHECK_STR(pragma->tokens[0].spelling, text);

	CHECK_U64(pragma->loc.line, line);
	CHECK_U64(pragma->end_loc.line, line);
	CHECK_U64(pragma->claimed, 0);
}

/*
 * The cases 1 to 4 and 6: where the pragma lines are attached.
 */
static void
test_attach(void)
{
	struct fe_test_unit unit;
	const struct fe_token *token;
	const struct fe_pragma *pragma;

	/* Expected from [OMP52] 3.1: the directive is the line after "#pragma omp", attached to the next token x. */
	open_source(&unit, "#pragma omp parallel\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	CHECK_U64(pragma_count(token), 1);
	expect_omp_one(token->pragmas, "parallel", 1);
	pragma = token->pragmas;
	if (pragma != NULL) {
		CHECK(pragma->next == NULL);
		CHECK_U64(pragma->end_loc.column, pragma->tokens[0].loc.column);
		CHECK_U64(pragma->loc.column, 1);
		CHECK_U64(pragma->tokens[0].kind, PP_TOKEN_IDENTIFIER);
	}

	fe_pragma_claim(&unit.ctx.lexer, token->pragmas);
	fe_advance(&unit.ctx.lexer);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_punct(token, FE_P_SEMICOLON);
	CHECK(token->pragmas == NULL);
	fe_test_close(&unit);

	/* Expected from [OMP52] 3.1: two directive lines before one token are both its pragmas, in source order. */
	open_source(&unit, "#pragma omp barrier\n#pragma omp flush\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	CHECK_U64(pragma_count(token), 2);
	if (pragma_count(token) == 2) {
		expect_omp_one(token->pragmas, "barrier", 1);
		expect_omp_one(token->pragmas->next, "flush", 2);
		CHECK(token->pragmas->next->next == NULL);
	}

	fe_test_close(&unit);

	/* Expected from [OMP52] 3.1: a directive line after the last token of the file belongs to the end of the file. */
	open_source(&unit, "x;\n#pragma omp barrier\n", 0);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_EOF);
	CHECK_U64(pragma_count(token), 1);
	expect_omp_one(token->pragmas, "barrier", 2);
	token = fe_peek(&unit.ctx.lexer, 1);
	CHECK_U64(token->kind, FE_T_EOF);
	CHECK(token->pragmas == NULL);
	token = fe_peek(&unit.ctx.lexer, 2);
	CHECK_U64(token->kind, FE_T_EOF);
	CHECK(token->pragmas == NULL);
	token = fe_peek(&unit.ctx.lexer, 3);
	CHECK_U64(token->kind, FE_T_EOF);
	CHECK(token->pragmas == NULL);
	fe_test_close(&unit);

	/* Expected from [OMP52] 3.1: "#pragma omp" with nothing after it is a line of no tokens. */
	open_source(&unit, "#pragma omp\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	CHECK_U64(pragma_count(token), 1);
	if (token->pragmas != NULL) {
		CHECK(token->pragmas->tokens == NULL);
		CHECK_U64(token->pragmas->token_count, 0);
		CHECK_U64(token->pragmas->kind, FE_PRAGMA_OMP);
	}

	fe_test_close(&unit);

	/* Expected from the lookahead rule: peeking to distance 3 first does not change what x carries. */
	open_source(&unit, "#pragma omp parallel\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 3);
	CHECK_U64(token->kind, FE_T_EOF);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	CHECK_U64(pragma_count(token), 1);
	expect_omp_one(token->pragmas, "parallel", 1);
	token = fe_peek(&unit.ctx.lexer, 1);
	expect_punct(token, FE_P_SEMICOLON);
	CHECK(token->pragmas == NULL);
	token = fe_peek(&unit.ctx.lexer, 2);
	CHECK_U64(token->kind, FE_T_EOF);
	CHECK(token->pragmas == NULL);
	fe_test_close(&unit);
}

/*
 * The case 5: a pragma line in a run of string literals.
 */
static void
test_string_run(void)
{
	struct fe_test_unit unit;
	const struct fe_token *token;

	/* Expected from C90 5.1.1.2 phase 6: adjacent literals join, a pragma line between them is not a token. */
	open_source(&unit, "puts(\"a\"\n#pragma GCC ivdep\n\"b\");\n", 1);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "puts");
	CHECK(token->pragmas == NULL);
	fe_advance(&unit.ctx.lexer);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_punct(token, FE_P_LPAREN);
	fe_advance(&unit.ctx.lexer);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_STRING);
	CHECK_U64(token->element_count, 3);
	if (token->element_count == 3 && token->bytes != NULL) {
		CHECK_U64(token->bytes[0], 'a');
		CHECK_U64(token->bytes[1], 'b');
		CHECK_U64(token->bytes[2], 0);
	}

	CHECK_U64(pragma_count(token), 1);
	if (token->pragmas != NULL) {
		CHECK_U64(token->pragmas->kind, FE_PRAGMA_LOOP);
		CHECK_STR(token->pragmas->name, "GCC");
		CHECK_U64(token->pragmas->token_count, 1);
		CHECK_STR(token->pragmas->tokens[0].spelling, "ivdep");
		CHECK_U64(token->pragmas->loc.line, 2);
	}

	fe_skip_token(&unit.ctx.lexer);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_punct(token, FE_P_RPAREN);
	CHECK(token->pragmas == NULL);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);

	/* Expected from the same rule: the run is still open when the pragma line is met, so a pragma line after the last literal goes to the string, and the next token has none. */
	open_source(&unit, "\"a\"\n\"b\"\n#pragma GCC ivdep\n;\n", 1);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_STRING);
	CHECK_U64(token->element_count, 3);
	CHECK_U64(pragma_count(token), 1);
	token = fe_peek(&unit.ctx.lexer, 1);
	expect_punct(token, FE_P_SEMICOLON);
	CHECK(token->pragmas == NULL);
	fe_test_close(&unit);

	/* Expected from the same rule: two pragma lines inside the run are both attached, in source order. */
	open_source(&unit, "\"a\"\n#pragma ivdep\n\"b\"\n#pragma GCC unroll 4\n\"c\";\n", 1);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_STRING);
	CHECK_U64(token->element_count, 4);
	CHECK_U64(pragma_count(token), 2);
	if (pragma_count(token) == 2) {
		CHECK_STR(token->pragmas->name, "ivdep");
		CHECK_STR(token->pragmas->next->name, "GCC");
		CHECK_U64(token->pragmas->next->token_count, 2);
	}

	fe_test_close(&unit);
}

/*
 * The cases 7 to 10: what fe_advance, fe_skip_token and fe_pragma_claim say.
 */
static void
test_claim(void)
{
	struct fe_test_unit unit;
	const struct fe_token *token;
	unsigned long before;

	/* Expected from [OMP52] 2.1 (a directive is a statement-level or declaration-level construct): reaching it unprocessed is an error at the line. */
	open_source(&unit, "#pragma omp barrier\nx;\n", 0);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK_U64(unit.diag.warning_count, 0);
	CHECK(fe_test_diag_contains(&unit, "test.c:1:") != 0);
	CHECK(fe_test_diag_contains(&unit, "error: OpenMP directive cannot appear here\n") != 0);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, 1);
	fe_test_close(&unit);

	/* Expected from the same rule: a loop pragma is only a hint, so it is a warning. */
	open_source(&unit, "#pragma ivdep\nx;\n", 1);
	unit.pp_options.openmp = 0;
	unit.options.openmp = 0;
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 1);
	CHECK(fe_test_diag_contains(&unit, "warning: pragma ignored here\n") != 0);
	CHECK(fe_test_diag_contains(&unit, "test.c:1:") != 0);
	fe_test_close(&unit);

	/* Expected from the contract of fe_skip_token: it claims silently and counts the claim. */
	open_source(&unit, "#pragma omp barrier\nx;\n", 0);
	before = unit.ctx.lexer.pragmas_claimed;
	CHECK_U64(before, 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	fe_skip_token(&unit.ctx.lexer);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, before + 1);
	fe_skip_token(&unit.ctx.lexer);
	fe_skip_token(&unit.ctx.lexer);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, before + 1);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);

	/* Expected from the contract of fe_pragma_claim: a claimed pragma is not diagnosed by fe_advance. */
	open_source(&unit, "#pragma omp barrier\n#pragma omp flush\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(pragma_count(token), 2);
	fe_pragma_claim(&unit.ctx.lexer, token->pragmas);
	CHECK_U64(token->pragmas->claimed, 1);
	CHECK_U64(token->pragmas->next->claimed, 0);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, 1);
	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, 2);
	CHECK(fe_test_diag_contains(&unit, "test.c:2:") != 0);
	CHECK(fe_test_diag_contains(&unit, "test.c:1:") == 0);
	fe_test_close(&unit);

	open_source(&unit, "#pragma omp barrier\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	fe_pragma_claim(&unit.ctx.lexer, token->pragmas);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, 1);
	fe_test_close(&unit);

	/* Expected from the contract of fe_advance: each unclaimed pragma of the token is diagnosed once, and a pragma of a later token is not touched. */
	open_source(&unit, "#pragma omp barrier\n#pragma omp flush\nx;\n#pragma omp taskwait\ny;\n", 0);
	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 2);
	token = fe_peek(&unit.ctx.lexer, 1);
	expect_ident(token, "y");
	CHECK_U64(token->pragmas->claimed, 0);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, 2);
	fe_test_close(&unit);

	/* Expected from the contract of fe_advance: the end of the file with a pragma is diagnosed when it is consumed, once. */
	open_source(&unit, "x;\n#pragma omp barrier\n", 0);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 0);
	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 1);
	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 1);
	fe_test_close(&unit);
}

/*
 * Reads the next token from the lexer, and consumes it.
 */
static struct fe_token
take(
	struct fe_test_unit *unit)
{
	struct fe_token token;

	token = *fe_peek(&unit->ctx.lexer, 0);
	fe_advance(&unit->ctx.lexer);
	return token;
}

/*
 * The cases 11 to 14: a pragma's tokens read in place of the preprocessor's.
 */
static void
test_array(void)
{
	struct fe_test_unit unit;
	struct fe_lexer_saved saved;
	struct fe_token token;
	const struct fe_token *peeked;
	struct fe_pragma *pragma;
	struct zc_loc end_loc;
	unsigned long claimed;

	/* Expected from [OMP52] 3.1: the clause argument "n + 1" is read as the tokens n, +, 1, and then the end of the line. */
	open_source(&unit, "#pragma omp n + 1\na b c d e;\n", 0);
	peeked = fe_peek(&unit.ctx.lexer, 3);
	expect_ident(peeked, "d");
	peeked = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(peeked, "a");
	pragma = peeked->pragmas;
	CHECK(pragma != NULL);
	if (pragma == NULL) {
		fe_test_close(&unit);
		return;
	}

	CHECK_U64(pragma->token_count, 3);
	fe_pragma_claim(&unit.ctx.lexer, pragma);
	fe_lexer_push_array(&unit.ctx.lexer, pragma->tokens, pragma->token_count, &pragma->end_loc, &saved);
	token = take(&unit);
	expect_ident(&token, "n");
	token = take(&unit);
	expect_punct(&token, FE_P_PLUS);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_INT_CONST);
	CHECK_U64(token.int_value, 1);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_EOF);
	CHECK_U64(token.loc.line, pragma->end_loc.line);
	CHECK_U64(token.loc.column, pragma->end_loc.column);
	CHECK(token.pragmas == NULL);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_EOF);
	peeked = fe_peek(&unit.ctx.lexer, 3);
	CHECK_U64(peeked->kind, FE_T_EOF);
	fe_lexer_pop(&unit.ctx.lexer, &saved);
	token = take(&unit);
	expect_ident(&token, "a");
	CHECK(token.pragmas == pragma);
	CHECK_U64(token.pragmas->claimed, 1);
	token = take(&unit);
	expect_ident(&token, "b");
	token = take(&unit);
	expect_ident(&token, "c");
	token = take(&unit);
	expect_ident(&token, "d");
	token = take(&unit);
	expect_ident(&token, "e");
	token = take(&unit);
	expect_punct(&token, FE_P_SEMICOLON);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_EOF);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.ctx.lexer.array_active, 0);
	fe_test_close(&unit);

	/* Expected from C90 6.1.4 and 5.1.1.2: the string "ab" is one token, and the ")" read after it is not lost. */
	open_source(&unit, "#pragma omp sizeof(\"ab\")\nx;\n", 0);
	peeked = fe_peek(&unit.ctx.lexer, 0);
	pragma = peeked->pragmas;
	CHECK(pragma != NULL);
	if (pragma != NULL) {
		CHECK_U64(pragma->token_count, 4);
		fe_pragma_claim(&unit.ctx.lexer, pragma);
		fe_lexer_push_array(&unit.ctx.lexer, pragma->tokens, pragma->token_count, &pragma->end_loc, &saved);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_KEYWORD);
		CHECK_U64(token.keyword, FE_KW_SIZEOF);
		token = take(&unit);
		expect_punct(&token, FE_P_LPAREN);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_STRING);
		CHECK_U64(token.element_count, 3);
		token = take(&unit);
		expect_punct(&token, FE_P_RPAREN);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_EOF);
		fe_lexer_pop(&unit.ctx.lexer, &saved);
		token = take(&unit);
		expect_ident(&token, "x");
	}

	fe_test_close(&unit);

	/* Expected from the same rule at the end of the file: the held-back end of the input is not the end of the array. */
	open_source(&unit, "x;\n#pragma omp barrier\n", 0);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	peeked = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(peeked->kind, FE_T_EOF);
	pragma = peeked->pragmas;
	CHECK(pragma != NULL);
	if (pragma != NULL) {
		CHECK_U64(unit.ctx.lexer.has_pending, 1);
		memset(&saved, 0x5A, sizeof(saved));
		fe_pragma_claim(&unit.ctx.lexer, pragma);
		fe_lexer_push_array(&unit.ctx.lexer, pragma->tokens, pragma->token_count, &pragma->end_loc, &saved);
		CHECK_U64(unit.ctx.lexer.has_pending, 0);
		CHECK_U64(unit.ctx.lexer.at_end, 0);
		token = take(&unit);
		expect_ident(&token, "barrier");
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_EOF);
		CHECK_U64(token.loc.line, 2);
		fe_lexer_pop(&unit.ctx.lexer, &saved);
		CHECK_U64(unit.ctx.lexer.has_pending, 1);
		CHECK_U64(unit.ctx.lexer.pending.kind, PP_TOKEN_END);
		CHECK_U64(unit.ctx.lexer.at_end, 1);
		peeked = fe_peek(&unit.ctx.lexer, 0);
		CHECK_U64(peeked->kind, FE_T_EOF);
		CHECK(peeked->pragmas == pragma);
		CHECK_U64(peeked->pragmas->claimed, 1);
		fe_advance(&unit.ctx.lexer);
		peeked = fe_peek(&unit.ctx.lexer, 0);
		CHECK_U64(peeked->kind, FE_T_EOF);
		CHECK(peeked->pragmas == NULL);
		CHECK_U64(unit.diag.error_count, 0);
	}

	fe_test_close(&unit);

	/* Expected from the same rule: a string run inside the array leaves a pp token of its own pending, and the pop puts the held-back END of the input back over it. */
	open_source(&unit, "x;\n#pragma omp sizeof(\"ab\") y\n", 0);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	peeked = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(peeked->kind, FE_T_EOF);
	pragma = peeked->pragmas;
	CHECK(pragma != NULL);
	if (pragma != NULL) {
		CHECK_U64(pragma->token_count, 5);
		memset(&saved, 0x5A, sizeof(saved));
		fe_pragma_claim(&unit.ctx.lexer, pragma);
		fe_lexer_push_array(&unit.ctx.lexer, pragma->tokens, pragma->token_count, &pragma->end_loc, &saved);
		token = take(&unit);
		CHECK_U64(token.keyword, FE_KW_SIZEOF);
		token = take(&unit);
		expect_punct(&token, FE_P_LPAREN);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_STRING);
		peeked = fe_peek(&unit.ctx.lexer, 0);
		expect_punct(peeked, FE_P_RPAREN);
		fe_lexer_pop(&unit.ctx.lexer, &saved);
		CHECK_U64(unit.ctx.lexer.has_pending, 1);
		CHECK_U64(unit.ctx.lexer.pending.kind, PP_TOKEN_END);
		peeked = fe_peek(&unit.ctx.lexer, 0);
		CHECK_U64(peeked->kind, FE_T_EOF);
		CHECK(peeked->pragmas == pragma);
		fe_advance(&unit.ctx.lexer);
		peeked = fe_peek(&unit.ctx.lexer, 0);
		CHECK_U64(peeked->kind, FE_T_EOF);
	}

	fe_test_close(&unit);

	/* Expected from the same rule: a pragma that was not claimed before the push stays unclaimed through it. */
	open_source(&unit, "x;\n#pragma omp barrier\n", 0);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	peeked = fe_peek(&unit.ctx.lexer, 0);
	pragma = peeked->pragmas;
	CHECK(pragma != NULL);
	if (pragma != NULL) {
		claimed = unit.ctx.lexer.pragmas_claimed;
		fe_lexer_push_array(&unit.ctx.lexer, pragma->tokens, pragma->token_count, &pragma->end_loc, &saved);
		token = take(&unit);
		expect_ident(&token, "barrier");
		fe_lexer_pop(&unit.ctx.lexer, &saved);
		CHECK_U64(pragma->claimed, 0);
		CHECK_U64(unit.ctx.lexer.pragmas_claimed, claimed);
		CHECK_U64(unit.diag.error_count, 0);
	}

	fe_test_close(&unit);

	/* Expected from the contract of fe_lexer_push_array: an array of no tokens reads as the end at once, at end_loc. */
	open_source(&unit, "a b;\n", 0);
	peeked = fe_peek(&unit.ctx.lexer, 1);
	expect_ident(peeked, "b");
	end_loc.file = "end.c";
	end_loc.line = 7;
	end_loc.column = 9;
	fe_lexer_push_array(&unit.ctx.lexer, NULL, 0, &end_loc, &saved);
	CHECK_U64(unit.ctx.lexer.array_active, 1);
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_EOF);
	CHECK_U64(token.loc.line, 7);
	CHECK_U64(token.loc.column, 9);
	CHECK_STR(token.loc.file, "end.c");
	token = take(&unit);
	CHECK_U64(token.kind, FE_T_EOF);
	fe_lexer_pop(&unit.ctx.lexer, &saved);
	CHECK_U64(unit.ctx.lexer.array_active, 0);
	CHECK(unit.ctx.lexer.array == NULL);
	CHECK_U64(unit.ctx.lexer.array_count, 0);
	CHECK_U64(unit.ctx.lexer.array_next, 0);
	token = take(&unit);
	expect_ident(&token, "a");
	token = take(&unit);
	expect_ident(&token, "b");
	token = take(&unit);
	expect_punct(&token, FE_P_SEMICOLON);
	fe_test_close(&unit);

	/* Expected from the contract of fe_lexer_push_array: a pragma met by the preprocessor after the pop is read as before the push. */
	open_source(&unit, "#pragma omp n\na\n#pragma omp m\nb\n", 0);
	peeked = fe_peek(&unit.ctx.lexer, 0);
	pragma = peeked->pragmas;
	CHECK(pragma != NULL);
	if (pragma != NULL) {
		fe_pragma_claim(&unit.ctx.lexer, pragma);
		fe_lexer_push_array(&unit.ctx.lexer, pragma->tokens, pragma->token_count, &pragma->end_loc, &saved);
		token = take(&unit);
		expect_ident(&token, "n");
		fe_lexer_pop(&unit.ctx.lexer, &saved);
		token = take(&unit);
		expect_ident(&token, "a");
		peeked = fe_peek(&unit.ctx.lexer, 0);
		expect_ident(peeked, "b");
		CHECK_U64(pragma_count(peeked), 1);
		expect_omp_one(peeked->pragmas, "m", 3);
	}

	fe_test_close(&unit);

	/* Expected from the rule that the array holds a pragma's own tokens: a pragma line of the array source does not exist, and a string run of the array ends at its end. */
	open_source(&unit, "#pragma omp \"a\" \"b\"\nx;\n", 0);
	peeked = fe_peek(&unit.ctx.lexer, 0);
	pragma = peeked->pragmas;
	CHECK(pragma != NULL);
	if (pragma != NULL) {
		CHECK_U64(pragma->token_count, 2);
		fe_pragma_claim(&unit.ctx.lexer, pragma);
		fe_lexer_push_array(&unit.ctx.lexer, pragma->tokens, pragma->token_count, &pragma->end_loc, &saved);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_STRING);
		CHECK_U64(token.element_count, 3);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_EOF);
		token = take(&unit);
		CHECK_U64(token.kind, FE_T_EOF);
		fe_lexer_pop(&unit.ctx.lexer, &saved);
		token = take(&unit);
		expect_ident(&token, "x");
	}

	fe_test_close(&unit);
}

/*
 * The cases 15 to 17: the switches, macros and stray characters.
 */
static void
test_source(void)
{
	struct fe_test_unit unit;
	const struct fe_token *token;
	const struct fe_pragma *pragma;

	/* Expected from the pragma rule of C90 6.8.8 (unknown pragmas are ignored): without openmp the line is not a token and not a pragma. */
	open_source(&unit, "#pragma omp parallel\nx;\n", 0);
	unit.pp_options.openmp = 0;
	unit.options.openmp = 0;
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	CHECK(token->pragmas == NULL);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, 0);
	fe_test_close(&unit);

	/* Expected from [OMP52] 3.1: the directive's macros are expanded, so num_threads(N) with N defined as 4 is num_threads ( 4 ). */
	open_source(&unit, "#define N 4\n#pragma omp parallel num_threads(N)\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	pragma = token->pragmas;
	CHECK(pragma != NULL);
	if (pragma != NULL) {
		CHECK_U64(pragma->token_count, 5);
		if (pragma->token_count == 5) {
			CHECK_STR(pragma->tokens[0].spelling, "parallel");
			CHECK_STR(pragma->tokens[1].spelling, "num_threads");
			CHECK_STR(pragma->tokens[2].spelling, "(");
			CHECK_STR(pragma->tokens[3].spelling, "4");
			CHECK_STR(pragma->tokens[4].spelling, ")");
		}

		CHECK_U64(pragma->loc.line, 2);
	}

	fe_test_close(&unit);

	/* Expected from C90 6.1: a lone @ is not a token; it is diagnosed, dropped, and the pragma goes on to the next token. */
	open_source(&unit, "#pragma omp barrier\n@\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	CHECK_U64(pragma_count(token), 1);
	expect_omp_one(token->pragmas, "barrier", 1);
	CHECK_U64(unit.diag.error_count, 1);
	fe_pragma_claim(&unit.ctx.lexer, token->pragmas);
	fe_test_close(&unit);

	/* Expected from C90 6.1: "##" outside a macro definition is a preprocessing token that is no parser token; it is diagnosed and dropped like the stray character, and the pragma goes on. */
	open_source(&unit, "#pragma omp barrier\n##\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	CHECK_U64(pragma_count(token), 1);
	CHECK_U64(unit.diag.error_count, 1);
	fe_skip_token(&unit.ctx.lexer);
	fe_test_close(&unit);

	/* Expected from the same rule: a pragma before and a pragma after the stray character are both on the next token, in order. */
	open_source(&unit, "#pragma omp barrier\n@\n#pragma omp flush\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "x");
	CHECK_U64(pragma_count(token), 2);
	if (pragma_count(token) == 2) {
		expect_omp_one(token->pragmas, "barrier", 1);
		expect_omp_one(token->pragmas->next, "flush", 3);
	}

	fe_test_close(&unit);
}

/*
 * The cases 18 and later: pragmas on each kind of token.
 */
static void
test_kinds(void)
{
	struct fe_test_unit unit;
	const struct fe_token *token;

	/* Expected from [OMP52] 3.1: a directive line belongs to the next token whatever its kind. */
	open_source(&unit, "#pragma omp a\nint\n#pragma omp b\n42\n#pragma omp c\n'x'\n#pragma omp d\n(\n#pragma omp e\n\"s\"\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_KEYWORD);
	CHECK_U64(token->keyword, FE_KW_INT);
	expect_omp_one(token->pragmas, "a", 1);
	token = fe_peek(&unit.ctx.lexer, 1);
	CHECK_U64(token->kind, FE_T_INT_CONST);
	expect_omp_one(token->pragmas, "b", 3);
	CHECK(token->pragmas->next == NULL);
	token = fe_peek(&unit.ctx.lexer, 2);
	CHECK_U64(token->kind, FE_T_CHAR_CONST);
	expect_omp_one(token->pragmas, "c", 5);
	token = fe_peek(&unit.ctx.lexer, 3);
	expect_punct(token, FE_P_LPAREN);
	expect_omp_one(token->pragmas, "d", 7);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	fe_advance(&unit.ctx.lexer);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_STRING);
	expect_omp_one(token->pragmas, "e", 9);
	CHECK_U64(unit.diag.error_count, 4);
	fe_test_close(&unit);

	/* Expected from the lookahead rule: a pragma before a token is attached whether the token is read at distance 0 or at distance 2. */
	open_source(&unit, "a b\n#pragma omp barrier\nc d\n", 0);
	token = fe_peek(&unit.ctx.lexer, 2);
	expect_ident(token, "c");
	CHECK_U64(pragma_count(token), 1);
	token = fe_peek(&unit.ctx.lexer, 0);
	expect_ident(token, "a");
	CHECK(token->pragmas == NULL);
	token = fe_peek(&unit.ctx.lexer, 1);
	CHECK(token->pragmas == NULL);
	fe_test_close(&unit);

	/* Expected from the contract of fe_pragma_claim: the counter grows by one for each claim, from any entry. */
	open_source(&unit, "#pragma omp a\n#pragma omp b\n#pragma omp c\nx;\n", 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(pragma_count(token), 3);
	fe_pragma_claim(&unit.ctx.lexer, token->pragmas->next);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, 1);
	fe_skip_token(&unit.ctx.lexer);
	CHECK_U64(unit.ctx.lexer.pragmas_claimed, 3);
	CHECK_U64(unit.diag.error_count, 0);
	fe_test_close(&unit);

	/* Expected from the OpenMP name rule: "omp" is OpenMP and every other name is a loop pragma. */
	open_source(&unit, "#pragma omp x\n#pragma ivdep\n#pragma vector\n#pragma GCC unroll 4\ny;\n", 1);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(pragma_count(token), 4);
	if (pragma_count(token) == 4) {
		CHECK_U64(token->pragmas->kind, FE_PRAGMA_OMP);
		CHECK_U64(token->pragmas->next->kind, FE_PRAGMA_LOOP);
		CHECK_U64(token->pragmas->next->next->kind, FE_PRAGMA_LOOP);
		CHECK_U64(token->pragmas->next->next->next->kind, FE_PRAGMA_LOOP);
		CHECK_STR(token->pragmas->next->next->next->name, "GCC");
	}

	fe_advance(&unit.ctx.lexer);
	CHECK_U64(unit.diag.error_count, 1);
	CHECK_U64(unit.diag.warning_count, 3);
	fe_test_close(&unit);
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Runs every group of cases. */
	test_attach();
	test_string_run();
	test_claim();
	test_array();
	test_source();
	test_kinds();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_omp_tok");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
