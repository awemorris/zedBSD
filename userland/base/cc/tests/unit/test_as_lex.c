/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the assembler's tokenizer.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"

/*
 * The diagnostics of the cursor under test: messages go to a stream that is
 * discarded, and the error count is what the tests read.
 */
static struct zc_diag lex_diag;

/*
 * The place of the statement under test.
 */
static struct zc_loc lex_loc;

/* Starts a cursor over text with fresh diagnostics. */
static void
lex_start(
	struct as_lexer *lex,
	FILE *sink,
	const char *text)
{
	/* Starts diagnostics that write to the sink and count from zero. */
	zc_diag_init(&lex_diag, "as", sink);
	lex_loc.file = "lex.s";
	lex_loc.line = 1;
	lex_loc.column = 0;

	/* Starts the cursor over the whole text. */
	as_lex_init(lex, text, strlen(text), &lex_loc, &lex_diag);
}

/* Reads the next token and checks that it is a name with the given spelling. */
static void
expect_name(
	struct as_lexer *lex,
	const char *spelling)
{
	struct as_token token;
	int status;

	status = as_lex_next(lex, &token);
	CHECK_I64(status, 0);
	CHECK_I64(token.kind, AS_TOK_NAME);
	CHECK_U64(token.length, strlen(spelling));
	CHECK_MEM(token.text, spelling, strlen(spelling));
}

/* Reads the next token and checks that it is a number of the given value. */
static void
expect_number(
	struct as_lexer *lex,
	uint64_t value)
{
	struct as_token token;
	int status;

	status = as_lex_next(lex, &token);
	CHECK_I64(status, 0);
	CHECK_I64(token.kind, AS_TOK_NUMBER);
	CHECK_U64(token.number, value);
}

/* Reads the next token and checks that it is a punctuator. */
static void
expect_punct(
	struct as_lexer *lex,
	int punct)
{
	struct as_token token;
	int status;

	status = as_lex_next(lex, &token);
	CHECK_I64(status, 0);
	CHECK_I64(token.kind, AS_TOK_PUNCT);
	CHECK_I64(token.punct, punct);
}

/* Reads the next token and checks that it is the end of the statement. */
static void
expect_end(
	struct as_lexer *lex)
{
	struct as_token token;
	int status;

	status = as_lex_next(lex, &token);
	CHECK_I64(status, 0);
	CHECK_I64(token.kind, AS_TOK_END);
}

/* Reads the next token and checks that it is a numeric label reference. */
static void
expect_local_ref(
	struct as_lexer *lex,
	uint64_t number,
	int forward,
	const char *spelling)
{
	struct as_token token;
	int status;

	status = as_lex_next(lex, &token);
	CHECK_I64(status, 0);
	CHECK_I64(token.kind, AS_TOK_LOCAL_REF);
	CHECK_U64(token.number, number);
	CHECK_I64(token.forward, forward);
	CHECK_U64(token.length, strlen(spelling));
	CHECK_MEM(token.text, spelling, strlen(spelling));
}

/* Checks that reading the text gives one error, and then the tokens that follow it. */
static void
expect_one_error(
	const char *text)
{
	struct as_lexer lex;
	struct as_token token;
	FILE *sink;
	int status;

	sink = tmpfile();
	lex_start(&lex, sink, text);

	/* The first token is the bad one. */
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, -1);
	CHECK_U64(lex_diag.error_count, 1);

	/* Reading on reaches the end without a second report of the same fault. */
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_I64(token.kind, AS_TOK_END);
	CHECK_U64(lex_diag.error_count, 1);

	as_lex_free(&lex);
	fclose(sink);
}

/* Checks lex names. */
static void
test_lex_names(void)
{
	struct as_lexer lex;
	FILE *sink;

	sink = tmpfile();

	/* Names begin with a letter, '_' or '.', and go on with digits and '$'. */
	lex_start(&lex, sink, "foo _bar .L1 a.b$c .text\t.4byte  x9");
	expect_name(&lex, "foo");
	expect_name(&lex, "_bar");
	expect_name(&lex, ".L1");
	expect_name(&lex, "a.b$c");
	expect_name(&lex, ".text");
	expect_name(&lex, ".4byte");
	expect_name(&lex, "x9");
	expect_end(&lex);

	/* A '$' at the start is the immediate marker, not a name. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "$5 $x");
	expect_punct(&lex, '$');
	expect_number(&lex, 5);
	expect_punct(&lex, '$');
	expect_name(&lex, "x");
	expect_end(&lex);

	/* The bytes of a UTF-8 sequence belong to a name, at its start and inside it (U+00E9 is C3 A9, U+1F600 is F0 9F 98 80). */
	as_lex_free(&lex);
	lex_start(&lex, sink, "caf\xc3\xa9 \xf0\x9f\x98\x80x .L\xc3\xa9 b \x80_\xff");
	expect_name(&lex, "caf\xc3\xa9");
	expect_name(&lex, "\xf0\x9f\x98\x80x");
	expect_name(&lex, ".L\xc3\xa9");
	expect_name(&lex, "b");
	expect_name(&lex, "\x80_\xff");
	expect_end(&lex);
	CHECK_U64(lex_diag.error_count, 0);

	/* Blank text has no token. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "  \t ");
	expect_end(&lex);
	CHECK_U64(lex_diag.error_count, 0);

	as_lex_free(&lex);
	fclose(sink);
}

/* Checks lex numbers. */
static void
test_lex_numbers(void)
{
	struct as_lexer lex;
	FILE *sink;

	sink = tmpfile();

	/* Decimal, octal, hexadecimal and binary numbers, with prefixes in either case. */
	lex_start(&lex, sink, "0 7 10 017 0x1F 0XaB 0b101 0B11 00 0x0");
	expect_number(&lex, 0);
	expect_number(&lex, 7);
	expect_number(&lex, 10);
	expect_number(&lex, 15);
	expect_number(&lex, 31);
	expect_number(&lex, 171);
	expect_number(&lex, 5);
	expect_number(&lex, 3);
	expect_number(&lex, 0);
	expect_number(&lex, 0);
	expect_end(&lex);

	/* The 64-bit boundary: the largest value is accepted. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "9223372036854775808 18446744073709551615 0xffffffffffffffff 01777777777777777777777");
	expect_number(&lex, (uint64_t)1 << 63);
	expect_number(&lex, 0xffffffffffffffffUL);
	expect_number(&lex, 0xffffffffffffffffUL);
	expect_number(&lex, 0xffffffffffffffffUL);
	expect_end(&lex);
	CHECK_U64(lex_diag.error_count, 0);

	/* One more than the largest value is an error, in each base. */
	as_lex_free(&lex);
	expect_one_error("18446744073709551616");
	expect_one_error("0x10000000000000000");
	expect_one_error("02000000000000000000000");
	expect_one_error("0b10000000000000000000000000000000000000000000000000000000000000000");

	/* The suffixes of a C integer constant, as a preprocessed header leaves them, are skipped and keep the value. */
	lex_start(&lex, sink, "0xffffffffc2000000ULL 10UL 1u 0xffULL 0xfful 7L 8LL 9llu 10LU 11Ul 017u 0b11u 0u 0xbU");
	expect_number(&lex, 0xffffffffc2000000UL);
	expect_number(&lex, 10);
	expect_number(&lex, 1);
	expect_number(&lex, 0xff);
	expect_number(&lex, 0xff);
	expect_number(&lex, 7);
	expect_number(&lex, 8);
	expect_number(&lex, 9);
	expect_number(&lex, 10);
	expect_number(&lex, 11);
	expect_number(&lex, 15);
	expect_number(&lex, 3);
	expect_number(&lex, 0);
	expect_number(&lex, 11);
	expect_end(&lex);
	CHECK_U64(lex_diag.error_count, 0);

	/* A suffix ends an expression term like the digits do. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "1u+0x10UL");
	expect_number(&lex, 1);
	expect_punct(&lex, '+');
	expect_number(&lex, 16);
	expect_end(&lex);
	CHECK_U64(lex_diag.error_count, 0);

	/* What is not a suffix of C stays a bad number: a repeated letter, ll of mixed case, a suffix with no digits, letters after it. */
	as_lex_free(&lex);
	expect_one_error("1uu");
	expect_one_error("1lll");
	expect_one_error("1lL");
	expect_one_error("1ulu");
	expect_one_error("1ux");
	expect_one_error("1xu");
	expect_one_error("0xu");
	expect_one_error("08u");
	expect_one_error("0x1g");

	/* A number is followed by an operator without a space. */
	lex_start(&lex, sink, "0x10+3");
	expect_number(&lex, 16);
	expect_punct(&lex, '+');
	expect_number(&lex, 3);
	expect_end(&lex);

	as_lex_free(&lex);
	fclose(sink);
}

/* Checks lex local refs. */
static void
test_lex_local_refs(void)
{
	struct as_lexer lex;
	FILE *sink;

	sink = tmpfile();

	/* A decimal number directly followed by 'b' or 'f' refers to a numeric label. */
	lex_start(&lex, sink, "1b 12f 0f 100b 0b");
	expect_local_ref(&lex, 1, 0, "1b");
	expect_local_ref(&lex, 12, 1, "12f");
	expect_local_ref(&lex, 0, 1, "0f");
	expect_local_ref(&lex, 100, 0, "100b");
	expect_local_ref(&lex, 0, 0, "0b");
	expect_end(&lex);

	/* After the reference comes whatever the expression has. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "1b,2f+3 1f-1b");
	expect_local_ref(&lex, 1, 0, "1b");
	expect_punct(&lex, ',');
	expect_local_ref(&lex, 2, 1, "2f");
	expect_punct(&lex, '+');
	expect_number(&lex, 3);
	expect_local_ref(&lex, 1, 1, "1f");
	expect_punct(&lex, '-');
	expect_local_ref(&lex, 1, 0, "1b");
	expect_end(&lex);

	/* "0b" followed by a binary digit is a binary number; hexadecimal digits b and f are not references. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "0b1 0b0 0x1b 0x1f 0xb");
	expect_number(&lex, 1);
	expect_number(&lex, 0);
	expect_number(&lex, 27);
	expect_number(&lex, 31);
	expect_number(&lex, 11);
	expect_end(&lex);
	CHECK_U64(lex_diag.error_count, 0);

	/* A name character after the letter makes it a bad number, not a reference. */
	as_lex_free(&lex);
	expect_one_error("1bx");
	expect_one_error("2f_");
	expect_one_error("2b2");

	fclose(sink);
}

/* Checks lex strings escapes. */
static void
test_lex_strings_escapes(void)
{
	static const char expected_simple[] = "a\n\t\r\b\f\v\a\\\"z";
	static const char expected_numeric[] = "A\0\007";
	static const char expected_hex[] = "A\004g";
	struct as_lexer lex;
	struct as_token token;
	FILE *sink;
	int status;

	sink = tmpfile();

	/* A plain string, and an empty one that still has a (terminated) buffer. */
	lex_start(&lex, sink, "\"abc\" \"\"");
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_I64(token.kind, AS_TOK_STRING);
	CHECK_U64(token.string_length, 3);
	CHECK_STR(token.string, "abc");
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_I64(token.kind, AS_TOK_STRING);
	CHECK_U64(token.string_length, 0);
	CHECK(token.string != NULL);
	CHECK_U64(token.length, 2);
	expect_end(&lex);

	/* Every one-letter escape, the backslash and the quote. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "\"a\\n\\t\\r\\b\\f\\v\\a\\\\\\\"z\"");
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_U64(token.string_length, sizeof(expected_simple) - 1);
	CHECK_MEM(token.string, expected_simple, sizeof(expected_simple) - 1);

	/* Octal escapes of one to three digits; a NUL stays inside the length. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "\"\\101\\0\\7\"");
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_U64(token.string_length, 3);
	CHECK_MEM(token.string, expected_numeric, 3);

	/* Hexadecimal escapes take one or two digits and stop at the first other character. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "\"\\x41\\x4g\"");
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_U64(token.string_length, 3);
	CHECK_MEM(token.string, expected_hex, 3);

	/* An octal escape reads at most three digits, so the fourth is an ordinary character. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "\"\\1017\"");
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_U64(token.string_length, 2);
	CHECK_STR(token.string, "A7");
	CHECK_U64(lex_diag.error_count, 0);

	/* A peeked string is the same token when it is read. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "\"p\" x");
	status = as_lex_peek(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_STR(token.string, "p");
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_STR(token.string, "p");
	expect_name(&lex, "x");

	as_lex_free(&lex);
	fclose(sink);
}

/* Checks lex punct. */
static void
test_lex_punct(void)
{
	static const char single[] = "+-*/%(),:$@<>&|^~!=[]#{}";
	struct as_lexer lex;
	struct as_token token;
	char text[64];
	size_t index;
	FILE *sink;
	int status;
	int accepted;

	sink = tmpfile();

	/* Every punctuator by itself, separated by blanks so that none joins another. */
	text[0] = '\0';
	for (index = 0;
	     index < sizeof(single) - 1;
	     index++) {
		text[index * 2] = single[index];
		text[index * 2 + 1] = ' ';
		text[index * 2 + 2] = '\0';
	}
	lex_start(&lex, sink, text);
	for (index = 0;
	     index < sizeof(single) - 1;
	     index++)
		expect_punct(&lex, single[index]);
	expect_end(&lex);

	/* "<<" and ">>" are one punctuator each; a third character starts the next token. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "<< >> <<< >>> <> ><");
	expect_punct(&lex, AS_PUNCT_SHL);
	expect_punct(&lex, AS_PUNCT_SHR);
	expect_punct(&lex, AS_PUNCT_SHL);
	expect_punct(&lex, '<');
	expect_punct(&lex, AS_PUNCT_SHR);
	expect_punct(&lex, '>');
	expect_punct(&lex, AS_PUNCT_NE);
	expect_punct(&lex, '>');
	expect_punct(&lex, '<');
	expect_end(&lex);

	/* The comparison and logical operators are one punctuator each. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "== != <= >= && || =!");
	expect_punct(&lex, AS_PUNCT_EQ);
	expect_punct(&lex, AS_PUNCT_NE);
	expect_punct(&lex, AS_PUNCT_LE);
	expect_punct(&lex, AS_PUNCT_GE);
	expect_punct(&lex, AS_PUNCT_LAND);
	expect_punct(&lex, AS_PUNCT_LOR);
	expect_punct(&lex, '=');
	expect_punct(&lex, '!');
	expect_end(&lex);

	/* A register such as %rax is a '%' and a name. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "%rax,(%rsp)");
	expect_punct(&lex, '%');
	expect_name(&lex, "rax");
	expect_punct(&lex, ',');
	expect_punct(&lex, '(');
	expect_punct(&lex, '%');
	expect_name(&lex, "rsp");
	expect_punct(&lex, ')');
	expect_end(&lex);

	/* Peek shows a token without consuming it, accept consumes only the punctuator asked for. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "a , 5");
	status = as_lex_peek(&lex, &token);
	CHECK_I64(status, 0);
	CHECK_I64(token.kind, AS_TOK_NAME);
	accepted = as_lex_accept(&lex, ',');
	CHECK_I64(accepted, 0);
	expect_name(&lex, "a");
	accepted = as_lex_accept(&lex, '+');
	CHECK_I64(accepted, 0);
	accepted = as_lex_accept(&lex, ',');
	CHECK_I64(accepted, 1);
	status = as_lex_at_end(&lex);
	CHECK_I64(status, 0);
	expect_number(&lex, 5);
	status = as_lex_at_end(&lex);
	CHECK_I64(status, 1);
	expect_end(&lex);
	CHECK_U64(lex_diag.error_count, 0);

	as_lex_free(&lex);
	fclose(sink);
}

/* Checks lex errors. */
static void
test_lex_errors(void)
{
	struct as_lexer lex;
	struct as_token token;
	FILE *sink;
	int status;

	/* Each fault is one error, and reading goes on after it. */
	expect_one_error("0x");
	expect_one_error("08");
	expect_one_error("12abc");
	expect_one_error("0xfg");
	expect_one_error("\"abc");
	expect_one_error("\"abc\\");
	expect_one_error("\"\\q\"");
	expect_one_error("\"\\x\"");
	expect_one_error("\"\\400\"");
	expect_one_error("`");
	expect_one_error("\\");
	expect_one_error("'");

	/* The byte just below the UTF-8 name bytes is a stray character. */
	expect_one_error("\x7f");

	/* After a bad number the next tokens are read as usual. */
	sink = tmpfile();
	lex_start(&lex, sink, "08 5 ?x");
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, -1);
	expect_number(&lex, 5);
	status = as_lex_next(&lex, &token);
	CHECK_I64(status, -1);
	expect_name(&lex, "x");
	CHECK_U64(lex_diag.error_count, 2);

	/* A peek that fails is reported once, and accept and at_end report no match. */
	as_lex_free(&lex);
	lex_start(&lex, sink, "08");
	status = as_lex_at_end(&lex);
	CHECK_I64(status, 0);
	CHECK_U64(lex_diag.error_count, 1);

	as_lex_free(&lex);
	fclose(sink);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_lex_names();
	test_lex_numbers();
	test_lex_local_refs();
	test_lex_strings_escapes();
	test_lex_punct();
	test_lex_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_lex");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
