/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the WGSL tokens (libbrowser/wgsl/) linked alone: each rule of the
 * language's lexical structure with a source that keeps it and one that
 * breaks it, the '<' and '>' of template lists, every byte of a source with
 * every kind of token changed and the source cut at every length, sources of
 * the largest size that must be read in one pass, the failure of each
 * allocation, and the places told to a page.
 *
 * Every expected list, value and place below is written by hand from the
 * language's rules, not taken from a run of the reader.
 */

#include "wgsl/token.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest expected list a check writes. */
#define LIST_SIZE	4096U

/* The most seconds one large source may take, under the sanitizers. */
#define LARGE_SECONDS	5.0

/* The checks that failed, and the allocation that is to fail next (0 for none). */
static int failures;
static long allocation_countdown;

/* The test's own short spelling of each kind, in the order of the enum. */
static const char *const kind_words[] = {
	"END", "ID", "_", "INT", "FLOAT",
	"alias", "break", "case", "const", "const_assert",
	"continue", "continuing", "default", "diagnostic", "discard",
	"else", "enable", "false", "fn", "for",
	"if", "let", "loop", "override", "requires",
	"return", "struct", "switch", "true", "var",
	"while",
	"&", "&&", "->", "@", "/", "!",
	"[", "]", "{", "}",
	":", ",", "=", "==", "!=",
	"<", "<=", "<<",
	">", ">=", ">>",
	"TSTART", "TEND",
	"%", "-", "--", ".",
	"+", "++", "|", "||",
	"(", ")", ";", "*",
	"~", "^",
	"+=", "-=", "*=", "/=",
	"%=", "&=", "|=", "^=",
	"<<=", ">>="
};

/* The 27 keywords, in the order of their names. */
static const char *const keywords[] = {
	"alias", "break", "case", "const", "const_assert", "continue", "continuing", "default", "diagnostic",
	"discard", "else", "enable", "false", "fn", "for", "if", "let", "loop", "override", "requires", "return",
	"struct", "switch", "true", "var", "while"
};

/* The reserved words. */
static const char reserved_words[] =
	"NULL Self abstract active alignas alignof as asm asm_fragment async attribute auto await become cast "
	"catch class co_await co_return co_yield coherent column_major common compile compile_fragment concept "
	"const_cast consteval constexpr constinit crate debugger decltype delete demote demote_to_helper do "
	"dynamic_cast enum explicit export extends extern external fallthrough filter final finally friend from "
	"fxgroup get goto groupshared highp impl implements import inline instanceof interface layout lowp macro "
	"macro_rules match mediump meta mod module move mut mutable namespace new nil noexcept noinline "
	"nointerpolation non_coherent noncoherent noperspective null nullptr of operator package packoffset "
	"partition pass patch pixelfragment precise precision premerge priv protected pub public readonly ref "
	"regardless register reinterpret_cast require resource restrict self set shared sizeof smooth snorm "
	"static static_assert static_cast std subroutine super target template this thread_local throw trait try "
	"type typedef typeid typename typeof union unless unorm unsafe unsized use using varying virtual "
	"volatile wgsl where with writeonly yield";

static void check(const char *label, int condition);
static int read_copy(const char *source, size_t length, struct wgsl_token **tokens, uint32_t *count, struct wgsl_error *error);
static void list_of(const struct wgsl_token *tokens, uint32_t count, char *list, size_t size);
static void print_refusal(int status, const struct wgsl_error *error);
static void check_kinds_n(const char *label, const char *source, size_t length, const char *expected);
static void check_kinds(const char *label, const char *source, const char *expected);
static void check_error_n(const char *label, const char *source, size_t length, long offset, long bytes, const char *text);
static void check_error(const char *label, const char *source, long offset, long bytes, const char *text);
static void check_integer(const char *label, const char *source, int64_t value, enum wgsl_suffix suffix);
static void check_float(const char *label, const char *source, double value, enum wgsl_suffix suffix);
static void check_characters(void);
static void check_blanks(void);
static void check_line_comments(void);
static void check_block_comments(void);
static void check_names(void);
static void check_keywords(void);
static void check_reserved(void);
static void check_integers(void);
static void check_decimal_floats(void);
static void check_hex_floats(void);
static void check_float_values(void);
static void check_number_ends(void);
static void check_punctuation(void);
static void check_templates(void);
static void check_size(void);
static int read_checked(const char *source, size_t length);
static void check_damaged(void);
static void large_one(const char *label, const char *unit, size_t total);
static void check_large(void);
static void check_memory_failure(void);
static void check_place(const char *label, const char *source, uint32_t offset, uint32_t bytes, uint32_t line, uint32_t column, uint32_t units, uint32_t length);
static void check_places(void);
static void check_names_of_kinds(void);

void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);

int
main(void)
{
	/* Each rule in turn, then the damaged, large and failing reads. */
	check_characters();
	check_blanks();
	check_line_comments();
	check_block_comments();
	check_names();
	check_keywords();
	check_reserved();
	check_integers();
	check_decimal_floats();
	check_hex_floats();
	check_float_values();
	check_number_ends();
	check_punctuation();
	check_templates();
	check_size();
	check_damaged();
	check_large();
	check_memory_failure();
	check_places();
	check_names_of_kinds();

	if (failures != 0) {
		printf("browser-wgsl-token-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	printf("browser-wgsl-token-host-test: PASS\n");
	return 0;
}

/* Counts a check and prints the ones that fail. */
static void
check(
	const char *label,
	int condition)
{
	if (condition == 0) {
		printf("FAIL %s\n", label);
		failures++;
		return;
	}

	printf("ok %s\n", label);
}

/* Reads a copy of the source that ends exactly at its last byte, so that a read past it is caught. */
static int
read_copy(
	const char *source,
	size_t length,
	struct wgsl_token **tokens,
	uint32_t *count,
	struct wgsl_error *error)
{
	char *copy;
	size_t size;
	int status;

	/* A buffer of no bytes may be NULL, so one byte stands for an empty source. */
	size = length;
	if (size == 0)
		size = 1;

	copy = malloc(size);
	if (copy == NULL)
		exit(2);
	memcpy(copy, source, length);

	status = wgsl_tokens_read(copy, length, tokens, count, error);
	free(copy);
	return status;
}

/* Writes the tokens before END as the test's words, spaces between. */
static void
list_of(
	const struct wgsl_token *tokens,
	uint32_t count,
	char *list,
	size_t size)
{
	uint32_t index;
	size_t used;

	list[0] = '\0';
	used = 0;
	for (index = 0; index + 1U < count; index++) {
		if (used + 32U >= size)
			return;
		if (index != 0)
			list[used++] = ' ';
		used += (size_t)snprintf(list + used, size - used, "%s", kind_words[tokens[index].kind]);
	}
}

/* Prints why a source that should be read was refused. */
static void
print_refusal(
	int status,
	const struct wgsl_error *error)
{
	/* Only a refusal carries a text. */
	if (status == EINVAL)
		printf("  error at %u: %s\n", error->offset, error->text);
	else
		printf("  error %d\n", status);
}

/* Reads a source and compares its list of kinds, and its END, with the expected ones. */
static void
check_kinds_n(
	const char *label,
	const char *source,
	size_t length,
	const char *expected)
{
	static char list[LIST_SIZE];
	struct wgsl_token *tokens;
	struct wgsl_error error;
	uint32_t count;
	int status;
	int good;

	tokens = NULL;
	count = 0;
	status = read_copy(source, length, &tokens, &count, &error);
	if (status != 0) {
		print_refusal(status, &error);
		check(label, 0);
		return;
	}

	list_of(tokens, count, list, sizeof(list));
	good = strcmp(list, expected) == 0;
	if (count == 0 || tokens[count - 1U].kind != WGSL_TOKEN_END || tokens[count - 1U].offset != length)
		good = 0;
	if (good == 0)
		printf("  got [%s] expected [%s]\n", list, expected);
	free(tokens);
	check(label, good);
}

/* As check_kinds_n, for a source that is a C string. */
static void
check_kinds(
	const char *label,
	const char *source,
	const char *expected)
{
	check_kinds_n(label, source, strlen(source), expected);
}

/* Reads a source that must be refused, at the place and with the words given (-1 and NULL take any). */
static void
check_error_n(
	const char *label,
	const char *source,
	size_t length,
	long offset,
	long bytes,
	const char *text)
{
	struct wgsl_token *tokens;
	struct wgsl_error error;
	uint32_t count;
	int status;
	int good;

	tokens = NULL;
	count = 7U;
	memset(&error, 0, sizeof(error));
	status = read_copy(source, length, &tokens, &count, &error);
	if (status == 0)
		free(tokens);

	/* A refusal leaves the results alone, and its place lies in the source. */
	good = status == EINVAL && tokens == NULL && count == 7U;
	if (status == EINVAL) {
		if (error.text[0] == '\0' || (size_t)error.offset + error.length > length)
			good = 0;
		if (offset >= 0 && error.offset != (uint32_t)offset)
			good = 0;
		if (bytes >= 0 && error.length != (uint32_t)bytes)
			good = 0;
		if (text != NULL && strstr(error.text, text) == NULL)
			good = 0;
	}

	if (good == 0)
		printf("  status %d offset %u length %u text '%s'\n", status, error.offset, error.length, error.text);
	check(label, good);
}

/* As check_error_n, for a source that is a C string. */
static void
check_error(
	const char *label,
	const char *source,
	long offset,
	long bytes,
	const char *text)
{
	check_error_n(label, source, strlen(source), offset, bytes, text);
}

/* Reads a source of one integer and compares its value and its suffix. */
static void
check_integer(
	const char *label,
	const char *source,
	int64_t value,
	enum wgsl_suffix suffix)
{
	struct wgsl_token *tokens;
	struct wgsl_error error;
	uint32_t count;
	int status;
	int good;

	tokens = NULL;
	status = read_copy(source, strlen(source), &tokens, &count, &error);
	if (status != 0) {
		check(label, 0);
		return;
	}

	good = count == 2U && tokens[0].kind == WGSL_TOKEN_INTEGER && tokens[0].length == strlen(source);
	if (good != 0 && (tokens[0].value.integer != value || tokens[0].suffix != suffix))
		good = 0;
	if (good == 0)
		printf("  count %u kind %d value %lld suffix %d\n", count, (int)tokens[0].kind, (long long)tokens[0].value.integer, (int)tokens[0].suffix);
	free(tokens);
	check(label, good);
}

/* Reads a source of one float and compares the bits of its value and its suffix. */
static void
check_float(
	const char *label,
	const char *source,
	double value,
	enum wgsl_suffix suffix)
{
	struct wgsl_token *tokens;
	struct wgsl_error error;
	uint32_t count;
	int status;
	int good;

	tokens = NULL;
	status = read_copy(source, strlen(source), &tokens, &count, &error);
	if (status != 0) {
		print_refusal(status, &error);
		check(label, 0);
		return;
	}

	good = count == 2U && tokens[0].kind == WGSL_TOKEN_FLOAT && tokens[0].length == strlen(source);
	if (good != 0 && (memcmp(&tokens[0].value.number, &value, sizeof(value)) != 0 || tokens[0].suffix != suffix))
		good = 0;
	if (good == 0)
		printf("  count %u kind %d value %a suffix %d\n", count, (int)tokens[0].kind, tokens[0].value.number, (int)tokens[0].suffix);
	free(tokens);
	check(label, good);
}

/* Row 1: only well-formed UTF-8, no NUL anywhere, a BOM only in a comment. */
static void
check_characters(void)
{
	check_kinds("row 1: names of letters outside ASCII", "\xc3\xa9t \xe6\x97\xa5\xe6\x9c\xac", "ID ID");
	check_kinds("row 1: U+FFFD written out in a comment", "a /* \xef\xbf\xbd */ // \xef\xbf\xbd", "ID");
	check_kinds("row 1: BOM in a comment", "// \xef\xbb\xbf\nx", "ID");
	check_error("row 1: a byte that is no UTF-8", "a \xff", 2, 1, NULL);
	check_error("row 1: a lone continuation byte", "\x80", 0, 1, NULL);
	check_error("row 1: a sequence cut by the end", "a \xe3\x81", 2, 2, NULL);
	check_error("row 1: an overlong form", "\xc0\xaf", 0, -1, NULL);
	check_error("row 1: a surrogate", "\xed\xa0\x80", 0, -1, NULL);
	check_error("row 1: a bad byte in a line comment", "// a\xff\nx", 4, 1, NULL);
	check_error("row 1: a bad byte in a block comment", "/* \xfe */", 3, 1, NULL);
	check_error_n("row 1: NUL in the code", "a\0b", 3, 1, 1, NULL);
	check_error_n("row 1: NUL in a line comment", "//\0", 3, 2, 1, NULL);
	check_error_n("row 1: NUL in a block comment", "/*\0*/", 5, 2, 1, NULL);
	check_error("row 1: BOM before the code", "\xef\xbb\xbfx", 0, 3, "U+FEFF");
}

/* Row 2: eleven blank code points and no other. */
static void
check_blanks(void)
{
	static const char *const blanks[] = {
		" ", "\t", "\n", "\x0b", "\x0c", "\r", "\xc2\x85", "\xe2\x80\x8e", "\xe2\x80\x8f", "\xe2\x80\xa8", "\xe2\x80\xa9"
	};
	char source[32];
	char label[64];
	size_t index;

	for (index = 0; index < sizeof(blanks) / sizeof(blanks[0]); index++) {
		snprintf(source, sizeof(source), "%sa%sb%s", blanks[index], blanks[index], blanks[index]);
		snprintf(label, sizeof(label), "row 2: blank %lu", (unsigned long)index);
		check_kinds(label, source, "ID ID");
	}

	check_kinds("row 2: an empty source", "", "");
	check_error("row 2: a no-break space is no blank", "a\xc2\xa0" "b", 1, 2, "U+00A0");
	check_error("row 2: an ideographic space is no blank", "a \xe3\x80\x80", 2, 3, "U+3000");
}

/* Row 3: a line comment runs to any line break or to the end. */
static void
check_line_comments(void)
{
	static const char *const breaks[] = { "\n", "\x0b", "\x0c", "\r", "\xc2\x85", "\xe2\x80\xa8", "\xe2\x80\xa9" };
	char source[32];
	char label[64];
	size_t index;

	for (index = 0; index < sizeof(breaks) / sizeof(breaks[0]); index++) {
		snprintf(source, sizeof(source), "a // x y%sb", breaks[index]);
		snprintf(label, sizeof(label), "row 3: line break %lu", (unsigned long)index);
		check_kinds(label, source, "ID ID");
	}

	check_kinds("row 3: a comment to the end", "a // b c", "ID");
	check_kinds("row 3: a tab and a space end nothing", "a //\t b", "ID");
	check_kinds("row 3: a block comment sign inside", "a // /* b\nc", "ID ID");
	check_kinds("row 3: a slash alone is a division", "a / b", "ID / ID");
}

/* Row 4: block comments nest, and an open one is refused where it began. */
static void
check_block_comments(void)
{
	check_kinds("row 4: a block comment", "a/* x */b", "ID ID");
	check_kinds("row 4: nested comments", "/* /* */ */c", "ID");
	check_kinds("row 4: a line comment sign inside", "/* // */ d", "ID");
	check_kinds("row 4: a star before the end", "/***/e", "ID");
	check_error("row 4: an open comment", "a /* b", 2, 2, NULL);
	check_error("row 4: a comment with one of two ends", "a /* /* */", 2, 2, NULL);
	check_error("row 4: /*/ does not close", "/*/", 0, 2, NULL);
}

/* Row 5: names by XID, the lone underscore, and the refused __. */
static void
check_names(void)
{
	check_kinds("row 5: a lone underscore", "_", "_");
	check_kinds("row 5: names with underscores", "_a a__b a_ x1 A9_", "ID ID ID ID ID");
	check_kinds("row 5: a middle dot continues a name", "a\xc2\xb7" "b", "ID");
	check_error("row 5: __ begins a name", "a __b", 2, 3, NULL);
	check_error("row 5: __ alone", "__", 0, 2, NULL);
	check_error("row 5: a middle dot cannot begin a name", "\xc2\xb7" "a", 0, 2, "U+00B7");
}

/* Row 6: each keyword is its own kind. */
static void
check_keywords(void)
{
	char label[64];
	size_t index;

	check("row 6: 26 words from alias to while", sizeof(keywords) / sizeof(keywords[0]) == (size_t)(WGSL_TOKEN_WHILE - WGSL_TOKEN_ALIAS) + 1U);
	for (index = 0; index < sizeof(keywords) / sizeof(keywords[0]); index++) {
		snprintf(label, sizeof(label), "row 6: keyword %s", keywords[index]);
		check_kinds(label, keywords[index], kind_words[WGSL_TOKEN_ALIAS + index]);
	}

	check_kinds("row 6: near words are names", "Var vars constx whil _if continue_", "ID ID ID ID ID ID");
}

/* Row 7: a reserved word is refused and named; type names are plain names. */
static void
check_reserved(void)
{
	char word[64];
	char source[80];
	char label[96];
	const char *at;
	size_t size;
	unsigned words;

	words = 0;
	for (at = reserved_words; *at != '\0'; at += size) {
		if (*at == ' ') {
			size = 1;
			continue;
		}

		size = strcspn(at, " ");
		memcpy(word, at, size);
		word[size] = '\0';
		snprintf(source, sizeof(source), "x %s", word);
		snprintf(label, sizeof(label), "row 7: reserved %s", word);
		check_error(label, source, 2, (long)size, word);
		words++;
	}

	printf("reserved words: %u\n", words);
	check_kinds("row 7: type and builtin names are names", "f32 vec2 vec2f i32 u32 bool array texture_2d sampler abs", "ID ID ID ID ID ID ID ID ID ID");
	check_kinds("row 7: near words are names", "Null null_ as1 asynch yields volatil", "ID ID ID ID ID ID");
}

/* Row 8: integers, their suffixes and the largest value of each. */
static void
check_integers(void)
{
	check_integer("row 8: 0", "0", 0, WGSL_SUFFIX_NONE);
	check_integer("row 8: 1", "1", 1, WGSL_SUFFIX_NONE);
	check_integer("row 8: 1234i", "1234i", 1234, WGSL_SUFFIX_I);
	check_integer("row 8: 7u", "7u", 7, WGSL_SUFFIX_U);
	check_integer("row 8: 0x3f", "0x3f", 63, WGSL_SUFFIX_NONE);
	check_integer("row 8: 0X1Fu", "0X1Fu", 31, WGSL_SUFFIX_U);
	check_integer("row 8: 0x0i", "0x0i", 0, WGSL_SUFFIX_I);
	check_integer("row 8: the largest without a suffix", "9223372036854775807", INT64_C(9223372036854775807), WGSL_SUFFIX_NONE);
	check_integer("row 8: the largest hex without a suffix", "0x7fffffffffffffff", INT64_C(9223372036854775807), WGSL_SUFFIX_NONE);
	check_error("row 8: past the largest without a suffix", "9223372036854775808", 0, 19, "too large");
	check_error("row 8: past the largest hex", "0x8000000000000000", 0, 18, "too large");
	check_error("row 8: past 64 bits", "0x10000000000000000", 0, -1, "too large");
	check_error("row 8: many digits", "99999999999999999999999999999999", 0, 32, "too large");
	check_integer("row 8: the largest i", "2147483647i", 2147483647, WGSL_SUFFIX_I);
	check_error("row 8: past the largest i", "2147483648i", 0, 11, "too large");
	check_error("row 8: past the largest hex i", "0x80000000i", 0, 11, "too large");
	check_integer("row 8: 2147483648 without a suffix", "2147483648", INT64_C(2147483648), WGSL_SUFFIX_NONE);
	check_kinds("row 8: the smallest i32 is a minus and a number", "-2147483648", "- INT");
	check_integer("row 8: the largest u", "4294967295u", INT64_C(4294967295), WGSL_SUFFIX_U);
	check_integer("row 8: the largest hex u", "0xffffffffu", INT64_C(4294967295), WGSL_SUFFIX_U);
	check_error("row 8: past the largest u", "4294967296u", 0, 11, "too large");
	check_error("row 8: past the largest hex u", "0x100000000u", 0, 12, "too large");
}

/* Row 9: decimal floats and the refused leading zeros. */
static void
check_decimal_floats(void)
{
	check_float("row 9: .5", ".5", 0.5, WGSL_SUFFIX_NONE);
	check_float("row 9: 5.", "5.", 5.0, WGSL_SUFFIX_NONE);
	check_float("row 9: 00012.", "00012.", 12.0, WGSL_SUFFIX_NONE);
	check_float("row 9: 00.5", "00.5", 0.5, WGSL_SUFFIX_NONE);
	check_float("row 9: 1e4", "1e4", 10000.0, WGSL_SUFFIX_NONE);
	check_float("row 9: 007e2", "007e2", 700.0, WGSL_SUFFIX_NONE);
	check_float("row 9: 1.5e-2", "1.5e-2", 0.015, WGSL_SUFFIX_NONE);
	check_float("row 9: 1.E+3f", "1.E+3f", 1000.0, WGSL_SUFFIX_F);
	check_float("row 9: 1.e4", "1.e4", 10000.0, WGSL_SUFFIX_NONE);
	check_float("row 9: 0f", "0f", 0.0, WGSL_SUFFIX_F);
	check_float("row 9: 12f", "12f", 12.0, WGSL_SUFFIX_F);
	check_float("row 9: 1h", "1h", 1.0, WGSL_SUFFIX_H);
	check_float("row 9: 0.5h", "0.5h", 0.5, WGSL_SUFFIX_H);
	check_kinds("row 9: 1..2 is two floats", "1..2", "FLOAT FLOAT");
	check_kinds("row 9: a member is no number", "v.x", "ID . ID");
	check_kinds("row 9: a number after a name", "a.5", "ID FLOAT");
	check_error("row 9: 0123", "0123", 0, 4, NULL);
	check_error("row 9: 0123f", "0123f", 0, -1, NULL);
	check_error("row 9: 00", "00", 0, -1, NULL);
	check_error("row 9: 01u", "01u", 0, -1, NULL);
	check_error("row 9: an exponent without digits", "1e", 0, -1, "exponent");
	check_error("row 9: a signed exponent without digits", "1.1e+h", 0, -1, "exponent");
	check_error("row 9: a point and a bare e", "1.e", 0, -1, "exponent");
}

/* Row 10: hex floats. */
static void
check_hex_floats(void)
{
	check_float("row 10: 0x.3", "0x.3", 0.1875, WGSL_SUFFIX_NONE);
	check_float("row 10: 0x1.", "0x1.", 1.0, WGSL_SUFFIX_NONE);
	check_float("row 10: 0xa.fp+2", "0xa.fp+2", 43.75, WGSL_SUFFIX_NONE);
	check_float("row 10: 0x1P+4f", "0x1P+4f", 16.0, WGSL_SUFFIX_F);
	check_float("row 10: 0xep2h", "0xep2h", 56.0, WGSL_SUFFIX_H);
	check_float("row 10: 0x1p-1", "0x1p-1", 0.5, WGSL_SUFFIX_NONE);
	check_float("row 10: without an exponent f is a digit", "0x3.f", 3.9375, WGSL_SUFFIX_NONE);
	check_integer("row 10: 0x3f is an integer", "0x3f", 63, WGSL_SUFFIX_NONE);
	check_error("row 10: h without an exponent", "0xf.h", 0, -1, NULL);
	check_error("row 10: no digits", "0x.p2", 0, -1, "digit");
	check_error("row 10: 0x alone", "0x", 0, 2, "digit");
	check_error("row 10: 0x.", "0x.", 0, -1, "digit");
	check_error("row 10: an exponent without digits", "0x1p", 0, -1, "exponent");
	check_error("row 10: a signed exponent without digits", "0x1p+", 0, -1, "exponent");
}

/* Row 11: overflow and exactness of float values, and the rounding to f32 and f16. */
static void
check_float_values(void)
{
	check_float("row 11: 1e308", "1e308", 1e308, WGSL_SUFFIX_NONE);
	check_error("row 11: 1e309 overflows", "1e309", 0, 5, "too large");
	check_error("row 11: a huge exponent overflows", "1e999999999999", 0, -1, "too large");
	check_float("row 11: a tiny number rounds to 0", "1e-400", 0.0, WGSL_SUFFIX_NONE);
	check_float("row 11: a tiny f rounds to 0", "1e-50f", 0.0, WGSL_SUFFIX_F);
	check_float("row 11: 0.1 is the nearest f64", "0.1", 0.1, WGSL_SUFFIX_NONE);
	check_float("row 11: 0.1f is the nearest f32", "0.1f", 0x1.99999ap-4, WGSL_SUFFIX_F);
	check_float("row 11: 0.1h is the nearest f16", "0.1h", 0x1.998p-4, WGSL_SUFFIX_H);
	check_float("row 11: 16777217f is a tie to even", "16777217f", 16777216.0, WGSL_SUFFIX_F);
	check_float("row 11: 2049h is a tie to even", "2049h", 2048.0, WGSL_SUFFIX_H);
	check_float("row 11: 2051h is a tie to even", "2051h", 2052.0, WGSL_SUFFIX_H);
	check_float("row 11: h is not rounded through f32", "1.0004883110523223876953125h", 0x1.004p0, WGSL_SUFFIX_H);
	check_float("row 11: the largest f32", "3.4028234e38f", 0x1.fffffep127, WGSL_SUFFIX_F);
	check_float("row 11: rounds to the largest f32", "3.4028235e38f", 0x1.fffffep127, WGSL_SUFFIX_F);
	check_error("row 11: past the largest f32", "3.4028236e38f", 0, -1, "too large");
	check_error("row 11: 1e39f overflows", "1e39f", 0, -1, "too large");
	check_float("row 11: the largest f16", "65504h", 65504.0, WGSL_SUFFIX_H);
	check_float("row 11: rounds to the largest f16", "65519h", 65504.0, WGSL_SUFFIX_H);
	check_error("row 11: 65520h rounds past the f16", "65520h", 0, -1, "too large");
	check_error("row 11: 65536h overflows", "65536h", 0, -1, "too large");
	check_float("row 11: hex, the largest f32", "0x1.fffffep127f", 0x1.fffffep127, WGSL_SUFFIX_F);
	check_error("row 11: hex, one bit too many for f32", "0x1.ffffffp127f", 0, -1, "exactly");
	check_error("row 11: hex, past the f32 range", "0x1p128f", 0, -1, "too large");
	check_error("row 11: hex, 25 bits for f32", "0x1.000001p0f", 0, -1, "exactly");
	check_float("row 11: hex, 24 bits for f32", "0x1.000002p0f", 0x1.000002p0, WGSL_SUFFIX_F);
	check_float("row 11: hex, the smallest f32", "0x1p-149f", 0x1p-149, WGSL_SUFFIX_F);
	check_error("row 11: hex, under the smallest f32", "0x1p-150f", 0, -1, "exactly");
	check_error("row 11: hex, a subnormal f32 too fine", "0x1.000002p-127f", 0, -1, "exactly");
	check_float("row 11: hex, the largest f16", "0x1.ffcp15h", 65504.0, WGSL_SUFFIX_H);
	check_error("row 11: hex, past the f16 range", "0x1p16h", 0, -1, "too large");
	check_float("row 11: hex, 11 bits for f16", "0x1.ffcp0h", 0x1.ffcp0, WGSL_SUFFIX_H);
	check_error("row 11: hex, 12 bits for f16", "0x1.ffep0h", 0, -1, "exactly");
	check_float("row 11: hex, the smallest f16", "0x1p-24h", 0x1p-24, WGSL_SUFFIX_H);
	check_error("row 11: hex, under the smallest f16", "0x1p-25h", 0, -1, "exactly");
	check_float("row 11: hex, the largest power of f64", "0x1p1023", 0x1p1023, WGSL_SUFFIX_NONE);
	check_error("row 11: hex, past the f64 range", "0x1p1024", 0, -1, "too large");
	check_float("row 11: hex, the smallest f64", "0x1p-1074", 0x1p-1074, WGSL_SUFFIX_NONE);
	check_error("row 11: hex, under the smallest f64", "0x1p-1075", 0, -1, "exactly");
	check_error("row 11: hex, 57 bits for f64", "0x1.00000000000001p0", 0, -1, "exactly");
	check_float("row 11: hex, trailing zeros past 64 bits", "0x10000000000000000000p0", 0x1p76, WGSL_SUFFIX_NONE);
	check_error("row 11: hex, a one past 64 bits", "0x100000000000000000001p0", 0, -1, "exactly");
	check_float("row 11: hex, zeros after the point", "0x1.00000000000000000000000p0", 1.0, WGSL_SUFFIX_NONE);
	check_float("row 11: hex, zero with a huge exponent", "0x0p999999999", 0.0, WGSL_SUFFIX_NONE);
	check_error("row 11: hex, a huge exponent", "0x1p999999999", 0, -1, "too large");
	check_error("row 11: hex, a huge negative exponent", "0x1p-999999999", 0, -1, "exactly");
}

/* Row 12: a number cannot run into a name or a digit. */
static void
check_number_ends(void)
{
	check_error("row 12: 12a", "12a", 0, 3, NULL);
	check_error("row 12: 94iu", "94iu", 0, 4, NULL);
	check_error("row 12: 1.5x", "1.5x", 0, 4, NULL);
	check_error("row 12: 1u5", "1u5", 0, 3, NULL);
	check_error("row 12: 1.0i", "1.0i", 0, 4, NULL);
	check_error("row 12: 5f5", "5f5", 0, 3, NULL);
	check_error("row 12: 1_000", "1_000", 0, 2, NULL);
	check_error("row 12: 0x1g", "0x1g", 0, 4, NULL);
	check_error("row 12: a letter outside ASCII", "1\xc3\xa9", 0, 3, NULL);
	check_kinds("row 12: a number before a sign or a blank", "1+2 3;4)", "INT + INT INT ; INT )");
}

/* Row 13: every sign, the longest first, and the refused characters. */
static void
check_punctuation(void)
{
	static const char *const signs[] = {
		"&", "&&", "->", "@", "/", "!", "[", "]", "{", "}", ":", ",", "=", "==", "!=", "<", "<=", "<<", ">",
		">=", ">>", "%", "-", "--", ".", "+", "++", "|", "||", "(", ")", ";", "*", "~", "^", "+=", "-=", "*=",
		"/=", "%=", "&=", "|=", "^=", "<<=", ">>="
	};
	static const char *const refused[] = { "#", "$", "?", "\"", "'", "\\", "`", "\x01", "\x7f" };
	char label[64];
	size_t index;

	for (index = 0; index < sizeof(signs) / sizeof(signs[0]); index++) {
		snprintf(label, sizeof(label), "row 13: sign %s", signs[index]);
		check_kinds(label, signs[index], signs[index]);
	}

	check_kinds("row 13: &&& and +++", "&&& +++", "&& & ++ +");
	check_kinds("row 13: --- ||| ->>", "--- ||| ->>", "-- - || | -> >");
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		snprintf(label, sizeof(label), "row 13: refused character %lu", (unsigned long)index);
		check_error(label, refused[index], 0, 1, "U+");
	}
}

/* Row 14: the '<' and '>' of template lists, and the joined signs. */
static void
check_templates(void)
{
	check_kinds("row 14: var<private>", "var<private> x = 1u;", "var TSTART ID TEND ID = INT ;");
	check_kinds("row 14: < closed by )", "if (a<b) { }", "if ( ID < ID ) { }");
	check_kinds("row 14: a<b>(c)", "a<b>(c)", "ID TSTART ID TEND ( ID )");
	check_kinds("row 14: array parameter", "fn f(a: array<i32,4>) -> i32", "fn ID ( ID : ID TSTART ID , INT TEND ) -> ID");
	check_kinds("row 14: storage array of vectors", "var<storage,read_write> x: array<vec4<f32>>;", "var TSTART ID , ID TEND ID : ID TSTART ID TSTART ID TEND TEND ;");
	check_kinds("row 14: a[i<j]", "a[i<j]", "ID [ ID < ID ]");
	check_kinds("row 14: comparisons around ||", "(a<b)||(c>d)", "( ID < ID ) || ( ID > ID )");
	check_kinds("row 14: || ends a candidate", "a<b||c>d", "ID < ID || ID > ID");
	check_kinds("row 14: && ends a candidate", "a<b&&c>d", "ID < ID && ID > ID");
	check_kinds("row 14: ; ends a candidate", "a<b;c>d", "ID < ID ; ID > ID");
	check_kinds("row 14: { ends a candidate", "a<b{c>d", "ID < ID { ID > ID");
	check_kinds("row 14: : ends a candidate", "a<b:c>d", "ID < ID : ID > ID");
	check_kinds("row 14: = ends a candidate", "a<b=c>d", "ID < ID = ID > ID");
	check_kinds("row 14: += ends a candidate", "a<b+=c>d", "ID < ID += ID > ID");
	check_kinds("row 14: == does not end a candidate", "a<b==c>d", "ID TSTART ID == ID TEND ID");
	check_kinds("row 14: != does not end a candidate", "a<b!=c>d", "ID TSTART ID != ID TEND ID");
	check_kinds("row 14: a <= does not end a candidate", "array<f32,(x)<=0>", "ID TSTART ID , ( ID ) <= INT TEND");
	check_kinds("row 14: a >= does not end a candidate", "a<(b>=c)>", "ID TSTART ( ID >= ID ) TEND");
	check_kinds("row 14: a > in parentheses", "a<(b>c)>", "ID TSTART ( ID > ID ) TEND");
	check_kinds("row 14: a < in parentheses", "a<(b<c)>d", "ID TSTART ( ID < ID ) TEND ID");
	check_kinds("row 14: nested lists", "vec2<vec2<f32>>", "ID TSTART ID TSTART ID TEND TEND");
	check_kinds("row 14: the end of a list before =", "array<i32>=", "ID TSTART ID TEND =");
	check_kinds("row 14: a list after a keyword", "a = vec3<f32>(1.0);", "ID = ID TSTART ID TEND ( FLOAT ) ;");
	check_kinds("row 14: a unary minus in a list", "a<-b>c", "ID TSTART - ID TEND ID");
	check_kinds("row 14: a comment before <", "a /* x */ <b>", "ID TSTART ID TEND");
	check_kinds("row 14: no list after _", "_<b>c", "_ < ID > ID");
	check_kinds("row 14: no list after a number", "1<b>c", "INT < ID > ID");
	check_kinds("row 14: x<<=1", "x<<=1", "ID <<= INT");
	check_kinds("row 14: a<=b", "a<=b", "ID <= ID");
	check_kinds("row 14: a>=b", "a>=b", "ID >= ID");
	check_kinds("row 14: a>>b", "a>>b", "ID >> ID");
	check_kinds("row 14: a>>=b", "a>>=b", "ID >>= ID");
	check_kinds("row 14: a<<b", "a<<b", "ID << ID");
	check_kinds("row 14: a<<b>c", "a<<b>c", "ID << ID > ID");
	check_kinds("row 14: blanks keep signs apart", "1< <b> >c> =d< =e", "INT < < ID > > ID > = ID < = ID");
	check_kinds("row 14: a < not against the one before it may begin a list", "a< <b>", "ID TSTART < ID TEND");
	check_kinds("row 14: 1<<2", "1<<2", "INT << INT");
	check_kinds("row 14: a lone > and <", "> <", "> <");
}

/* Row 15: a source of the largest size is read and a longer one refused. */
static void
check_size(void)
{
	struct wgsl_token *tokens;
	struct wgsl_error error;
	char *source;
	uint32_t count;
	int status;

	source = malloc((size_t)WGSL_MAX_SOURCE + 1U);
	if (source == NULL)
		exit(2);
	memset(source, ' ', (size_t)WGSL_MAX_SOURCE + 1U);

	tokens = NULL;
	status = wgsl_tokens_read(source, WGSL_MAX_SOURCE, &tokens, &count, &error);
	check("row 15: the largest source", status == 0 && count == 1U && tokens[0].offset == WGSL_MAX_SOURCE);
	if (status == 0)
		free(tokens);

	memset(&error, 0, sizeof(error));
	status = wgsl_tokens_read(source, (size_t)WGSL_MAX_SOURCE + 1U, &tokens, &count, &error);
	check("row 15: one byte more", status == EINVAL && strcmp(error.text, "the shader is longer than 1048576 bytes") == 0 && error.offset + error.length <= WGSL_MAX_SOURCE);
	free(source);
}

/* Reads a damaged source and checks that the result, either way, is in order. */
static int
read_checked(
	const char *source,
	size_t length)
{
	struct wgsl_token *tokens;
	struct wgsl_error error;
	uint32_t count;
	uint32_t index;
	size_t end;
	int status;

	tokens = NULL;
	count = 0;
	memset(&error, 0, sizeof(error));
	status = read_copy(source, length, &tokens, &count, &error);

	/* A refusal has its text and a place inside the source. */
	if (status == EINVAL) {
		if (tokens != NULL || error.text[0] == '\0')
			return 0;
		if ((size_t)error.offset + error.length > length)
			return 0;
		return 1;
	}
	if (status != 0 || count == 0)
		return 0;

	/* The tokens follow one another inside the source and end with END. */
	end = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].offset < end || (size_t)tokens[index].offset + tokens[index].length > length)
			return 0;
		end = (size_t)tokens[index].offset + tokens[index].length;
	}
	status = tokens[count - 1U].kind == WGSL_TOKEN_END && tokens[count - 1U].offset == length;
	free(tokens);
	return status;
}

/* Every byte of a source with every kind changed, and every length of it. */
static void
check_damaged(void)
{
	static const char full[] =
		"alias break case const const_assert continue continuing default diagnostic discard else enable false "
		"fn for if let loop override requires return struct switch true var while\n"
		"name _ 12i 0x1fu 2.5f 0xa.fp+2 & && -> @ / ! [ ] { } : , = == != < <= << > >= >> % - -- . + ++ | || "
		"( ) ; * ~ ^ += -= *= /= %= &= |= ^= <<= >>= v<vec2<f32>> // c\n /* /* b */ */ \xc3\xa9";
	static char changed[sizeof(full)];
	int seen[WGSL_TOKEN_COUNT];
	struct wgsl_token *tokens;
	struct wgsl_error error;
	uint32_t count;
	uint32_t index;
	size_t length;
	size_t position;
	unsigned variant;
	unsigned char byte;
	int status;
	int good;

	length = sizeof(full) - 1U;
	memset(seen, 0, sizeof(seen));
	tokens = NULL;
	status = read_copy(full, length, &tokens, &count, &error);
	if (status != 0) {
		print_refusal(status, &error);
		check("damage: the full source is read", 0);
		return;
	}
	for (index = 0; index < count; index++)
		seen[tokens[index].kind] = 1;
	free(tokens);
	good = 1;
	for (index = 0; index < (uint32_t)WGSL_TOKEN_COUNT; index++) {
		if (seen[index] == 0) {
			printf("  kind not seen: %s\n", kind_words[index]);
			good = 0;
		}
	}
	check("damage: the full source has every kind", good);

	good = 1;
	for (position = 0; position < length; position++) {
		byte = (unsigned char)full[position];
		for (variant = 0; variant < 11U; variant++) {
			memcpy(changed, full, length);
			if (variant == 0)
				changed[position] = 0;
			else if (variant == 1U)
				changed[position] = (char)0xff;
			else if (variant == 2U)
				changed[position] = (char)(byte + 1U);
			else
				changed[position] = (char)(byte ^ (1U << (variant - 3U)));
			if (read_checked(changed, length) == 0) {
				printf("  changed byte %lu variant %u\n", (unsigned long)position, variant);
				good = 0;
			}
		}
	}
	check("damage: every byte changed", good);

	good = 1;
	for (position = 0; position <= length; position++) {
		if (read_checked(full, position) == 0) {
			printf("  cut at %lu\n", (unsigned long)position);
			good = 0;
		}
	}
	check("damage: cut at every length", good);
}

/* Reads total bytes made of one unit repeated, which must return in time. */
static void
large_one(
	const char *label,
	const char *unit,
	size_t total)
{
	struct wgsl_token *tokens;
	struct wgsl_error error;
	char *source;
	uint32_t count;
	size_t unit_size;
	size_t position;
	clock_t start;
	double seconds;
	int status;

	source = malloc(total);
	if (source == NULL)
		exit(2);
	unit_size = strlen(unit);
	for (position = 0; position < total; position++)
		source[position] = unit[position % unit_size];

	tokens = NULL;
	start = clock();
	status = wgsl_tokens_read(source, total, &tokens, &count, &error);
	seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
	printf("%s: %.3f s, status %d\n", label, seconds, status);
	check(label, (status == 0 || status == EINVAL) && seconds < LARGE_SECONDS);
	if (status == 0)
		free(tokens);
	free(source);
}

/* The sources that would take long if a pass went back over what it read. */
static void
check_large(void)
{
	static const size_t total = WGSL_MAX_SOURCE;
	char *source;
	struct wgsl_token *tokens;
	struct wgsl_error error;
	uint32_t count;
	size_t position;
	int status;

	large_one("large: <", "<", total);
	large_one("large: >", ">", total);
	large_one("large: /*", "/*", total);
	large_one("large: a<", "a<", total);
	large_one("large: (", "(", total);
	large_one("large: a<(", "a<(", total);
	large_one("large: a<b||", "a<b||", total);
	large_one("large: 1.5e2 ", "1.5e2 ", total);
	large_one("large: names", "x ", total);

	/* Lists nested to the end all close. */
	source = malloc(total);
	if (source == NULL)
		exit(2);
	for (position = 0; position < total / 3U * 2U; position++)
		source[position] = "a<"[position % 2U];
	memset(source + position, '>', total - position);
	source[position] = 'b';
	tokens = NULL;
	status = wgsl_tokens_read(source, position + 1U + position / 2U, &tokens, &count, &error);
	check("large: every nested list closes", status == 0 && count == (uint32_t)(position + 1U + position / 2U + 1U) && tokens[1].kind == WGSL_TOKEN_TEMPLATE_START && tokens[count - 2U].kind == WGSL_TOKEN_TEMPLATE_END);
	if (status == 0)
		free(tokens);
	free(source);
}

/* The test's allocator: fails the allocation the countdown reaches. */
void *
wgsl_test_malloc(
	size_t size)
{
	if (allocation_countdown > 0 && --allocation_countdown == 0)
		return NULL;

	return malloc(size);
}

/* The test's calloc, as wgsl_test_malloc. */
void *
wgsl_test_calloc(
	size_t count,
	size_t size)
{
	if (allocation_countdown > 0 && --allocation_countdown == 0)
		return NULL;

	return calloc(count, size);
}

/* The test's realloc, as wgsl_test_malloc. */
void *
wgsl_test_realloc(
	void *pointer,
	size_t size)
{
	if (allocation_countdown > 0 && --allocation_countdown == 0)
		return NULL;

	return realloc(pointer, size);
}

/* Each allocation of a read fails in turn: ENOMEM, and nothing is kept (the leak check sees it). */
static void
check_memory_failure(void)
{
	static char source[4096];
	struct wgsl_token *tokens;
	struct wgsl_error error;
	uint32_t count;
	size_t position;
	long which;
	int status;
	int good;

	/* Many candidates and many tokens, so that both arrays grow several times. */
	for (position = 0; position < 1024U; position++)
		source[position] = "a<"[position % 2U];
	for (; position < sizeof(source); position++)
		source[position] = "x "[position % 2U];

	good = 1;
	for (which = 1; which < 1000; which++) {
		tokens = NULL;
		count = 7U;
		allocation_countdown = which;
		status = wgsl_tokens_read(source, sizeof(source), &tokens, &count, &error);
		allocation_countdown = 0;
		if (status == 0) {
			free(tokens);
			break;
		}

		if (status != ENOMEM || tokens != NULL || count != 7U)
			good = 0;
	}

	printf("allocations of one read: %ld\n", which - 1);
	check("memory: ENOMEM at every allocation", good != 0 && which > 3 && which < 1000);
}

/* Compares the place of a run of bytes with a hand count of lines and UTF-16 units. */
static void
check_place(
	const char *label,
	const char *source,
	uint32_t offset,
	uint32_t bytes,
	uint32_t line,
	uint32_t column,
	uint32_t units,
	uint32_t length)
{
	struct wgsl_place place;
	int good;

	wgsl_place_of(source, strlen(source), offset, bytes, &place);
	good = place.line == line && place.column == column && place.offset == units && place.length == length;
	if (good == 0)
		printf("  line %u column %u offset %u length %u\n", place.line, place.column, place.offset, place.length);
	check(label, good);
}

/* Lines and columns, with each line break and a character of two units. */
static void
check_places(void)
{
	static const char *const breaks[] = { "\n", "\x0b", "\x0c", "\r", "\xc2\x85", "\xe2\x80\xa8", "\xe2\x80\xa9", "\r\n" };
	static const char mixed[] = "ab\r\ncd\xe2\x80\xa8" "e\xf0\x9d\x92\xb3" "f";
	char source[32];
	char label[64];
	size_t index;
	uint32_t units;
	uint32_t size;

	check_place("place: the start", "abc", 0U, 1U, 1U, 1U, 0U, 1U);
	check_place("place: in the first line", "abc", 2U, 1U, 1U, 3U, 2U, 1U);
	check_place("place: the end", "abc", 3U, 0U, 1U, 4U, 3U, 0U);

	/* "a" then the break then "b": b is on line 2. */
	for (index = 0; index < sizeof(breaks) / sizeof(breaks[0]); index++) {
		size = (uint32_t)strlen(breaks[index]);
		snprintf(source, sizeof(source), "a%sb", breaks[index]);
		units = 1U;
		if (index == 7U)
			units = 2U;
		snprintf(label, sizeof(label), "place: line break %lu", (unsigned long)index);
		check_place(label, source, 1U + size, 1U, 2U, 1U, 1U + units, 1U);
	}

	check_place("place: the LF of CR LF is still on the first line", "a\r\nb", 2U, 1U, 1U, 3U, 2U, 1U);
	check_place("place: LF CR is two breaks", "a\n\rb", 3U, 1U, 3U, 1U, 3U, 1U);
	check_place("place: after CR LF, U+2028 and a surrogate pair", mixed, 14U, 1U, 3U, 4U, 10U, 1U);
	check_place("place: the pair itself", mixed, 10U, 4U, 3U, 2U, 8U, 2U);
	check_place("place: a two-byte letter is one unit", "\xc3\xa9x", 2U, 1U, 1U, 2U, 1U, 1U);
	check_place("place: a length past the end is cut", "ab", 1U, 10U, 1U, 2U, 1U, 1U);
}

/* Every kind has a name, and the messages write them in one form. */
static void
check_names_of_kinds(void)
{
	const char *name;
	unsigned kind;
	int good;

	good = 1;
	for (kind = 0; kind < (unsigned)WGSL_TOKEN_COUNT; kind++) {
		name = wgsl_token_name((enum wgsl_token_kind)kind);
		if (name == NULL || name[0] == '\0')
			good = 0;
	}
	check("names: every kind has one", good);
	check("names: identifier", strcmp(wgsl_token_name(WGSL_TOKEN_IDENTIFIER), "identifier") == 0);
	check("names: <<=", strcmp(wgsl_token_name(WGSL_TOKEN_SHIFT_LEFT_ASSIGN), "'<<='") == 0);
	check("names: while", strcmp(wgsl_token_name(WGSL_TOKEN_WHILE), "'while'") == 0);
	check("names: alias", strcmp(wgsl_token_name(WGSL_TOKEN_ALIAS), "'alias'") == 0);
	check("names: a template start reads as <", strcmp(wgsl_token_name(WGSL_TOKEN_TEMPLATE_START), "'<'") == 0);
	check("names: ^=", strcmp(wgsl_token_name(WGSL_TOKEN_CARET_ASSIGN), "'^='") == 0);
}
