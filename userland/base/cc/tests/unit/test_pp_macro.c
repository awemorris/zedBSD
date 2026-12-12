/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of macro definition and expansion.
 *
 * Every expectation is worked out by hand from the rules of C90 (the
 * draft's 3.8.3.1 to 3.8.3.5), including the examples printed in 3.8.3.5,
 * which are part of the standard's text.  The tests run the text through
 * pp_open_memory and pp_next; they put macros in with the command-line
 * options (-D and -U, which end in pp_define_option) because the reader
 * of #define lines is not part of what is tested here.
 *
 * A result is compared as its tokens' spellings joined by one space.  Where
 * the standard prints a result with its own spacing, the expected text is
 * read back through the lexer first, so that only the tokens are compared.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/*
 * The most tokens one run records, and the longest text of their spellings.
 */
#define RUN_TOKENS_MAX	64
#define RUN_TEXT_MAX	8192

/*
 * The most tokens one run reads before it is judged not to end.
 */
#define RUN_GUARD	20000

/*
 * One token as a test sees it, copied out of the run so that it outlives
 * the state.
 */
struct run_token {
	enum pp_token_kind kind;
	unsigned flags;
	char spelling[96];
};

/*
 * What running one text through the preprocessor produced: the tokens it
 * returned, their spellings joined by one space, the state of the run at
 * its end, and how many errors and warnings were written.
 */
struct run_result {
	struct run_token tokens[RUN_TOKENS_MAX];
	unsigned count;
	char text[RUN_TEXT_MAX];
	unsigned long errors;
	unsigned long warnings;
	int stopped;
	int finished;
};

/*
 * What one run is told: the command-line options that define macros (each
 * "-Dname=value" or "-Uname"), the text and its file name, the switches of
 * the preprocessor, and the translation date and time to install, if any.
 */
struct run_config {
	const char *const *options;
	unsigned option_count;
	const char *source;
	const char *name;
	int pedantic;
	int pedantic_errors;
	int has_source_epoch;
	const char *date_text;
	const char *time_text;
};

/*
 * One preprocessor state with its options and diagnostic sink, so that a
 * test can open it, use it, and release everything.
 */
struct harness {
	struct pp_options options;
	struct zc_diag diag;
	FILE *stream;
	struct pp_state *pp;
};

static void harness_open(struct harness *harness, const struct run_config *config);
static void harness_close(struct harness *harness);
static void run_config_init(struct run_config *config, const char *const *options, unsigned option_count, const char *source);
static void run_macros(const struct run_config *config, struct run_result *result);
static void run_simple(const char *const *options, unsigned option_count, const char *source, struct run_result *result);
static void normalize(const char *text, char *out, size_t size);
static void expect_exact(const struct run_result *result, const char *expected, unsigned long errors, unsigned long warnings);
static void expect_lexed(const struct run_result *result, const char *expected, unsigned long errors, unsigned long warnings);
static void expect_flags(const struct run_result *result, unsigned index, unsigned mask, unsigned expected);
static void check_hide_set_algebra(void);
static void random_text(uint32_t *seed, const char *const *words, unsigned word_count, unsigned count, char *out);
static uint32_t next_random(uint32_t *seed);

/*
 * Opens a state over config's text with its options applied.
 */
static void
harness_open(
	struct harness *harness,
	const struct run_config *config)
{
	struct pp_define *define;
	const char *name;
	const char *source;
	char *text;
	size_t length;
	unsigned index;

	/* Sets the options the tests use: C90, no directories, the switches asked for. */
	memset(&harness->options, 0, sizeof(harness->options));
	harness->options.standard = PP_STD_C89;
	harness->options.pedantic = config->pedantic;
	harness->options.pedantic_errors = config->pedantic_errors;
	harness->options.has_source_epoch = config->has_source_epoch;
	zc_vec_init(&harness->options.include_dirs, sizeof(const char *));
	zc_vec_init(&harness->options.system_dirs, sizeof(const char *));
	zc_vec_init(&harness->options.predefines, sizeof(struct pp_define));
	zc_vec_init(&harness->options.defines, sizeof(struct pp_define));

	/* Turns each "-D" or "-U" text into the option that pp_open_memory applies. */
	for (index = 0; index < config->option_count; index++) {
		define = zc_vec_push(&harness->options.defines);
		define->undefine = 0;
		if (config->options[index][1] == 'U')
			define->undefine = 1;
		define->text = config->options[index] + 2;
	}

	/* Sends the diagnostics to a scratch stream, where they are only counted. */
	harness->stream = tmpfile();
	CHECK(harness->stream != NULL);
	zc_diag_init(&harness->diag, "test", harness->stream);

	/* Opens the text as a file. */
	name = config->name;
	if (name == NULL)
		name = "t.c";
	source = config->source;

	/* Ends the text with a new-line, which a source file has; a missing one is a warning of its own. */
	length = strlen(source);
	text = zc_xmalloc(length + 2);
	memcpy(text, source, length);
	if (length == 0 || text[length - 1] != '\n') {
		text[length] = '\n';
		length++;
	}

	text[length] = '\0';
	harness->pp = pp_open_memory(&harness->options, name, text, length, &harness->diag);
	free(text);
	CHECK(harness->pp != NULL);

	/* Installs the translation date and time, which the open does not compute. */
	if (harness->pp != NULL && config->date_text != NULL) {
		CHECK(strlen(config->date_text) < sizeof(harness->pp->date_text));
		strcpy(harness->pp->date_text, config->date_text);
	}

	if (harness->pp != NULL && config->time_text != NULL) {
		CHECK(strlen(config->time_text) < sizeof(harness->pp->time_text));
		strcpy(harness->pp->time_text, config->time_text);
	}
}

/*
 * Releases the state, the options and the scratch stream.
 */
static void
harness_close(
	struct harness *harness)
{
	/* Frees the state, then what it was made from. */
	if (harness->pp != NULL)
		pp_close(harness->pp);
	zc_vec_free(&harness->options.include_dirs);
	zc_vec_free(&harness->options.system_dirs);
	zc_vec_free(&harness->options.predefines);
	zc_vec_free(&harness->options.defines);
	if (harness->stream != NULL)
		fclose(harness->stream);
}

/*
 * Fills config with the options and the text and the defaults of everything else.
 */
static void
run_config_init(
	struct run_config *config,
	const char *const *options,
	unsigned option_count,
	const char *source)
{
	/* Zero is the default of every switch. */
	memset(config, 0, sizeof(*config));
	config->options = options;
	config->option_count = option_count;
	config->source = source;
}

/*
 * Reads the text of config through pp_next until its end and records the tokens.
 */
static void
run_macros(
	const struct run_config *config,
	struct run_result *result)
{
	struct harness harness;
	struct pp_token token;
	struct run_token *saved;
	size_t used;
	size_t length;
	unsigned guard;
	int status;

	/* Opens the state. */
	memset(result, 0, sizeof(*result));
	harness_open(&harness, config);
	if (harness.pp == NULL) {
		harness_close(&harness);
		return;
	}

	/* Reads tokens until the end, with a bound against an expansion that does not end. */
	used = 0;
	guard = 0;
	for (;;) {
		status = pp_next(harness.pp, &token);
		if (status <= 0) {
			result->finished = 1;
			break;
		}

		guard++;
		if (guard > RUN_GUARD)
			break;

		/* A returned token is a real one and carries no internal mark of the expansion. */
		CHECK(token.kind != PP_TOKEN_END);
		CHECK(token.spelling != NULL);
		CHECK_U64(token.flags & (PP_TOKEN_PLACEMARKER | PP_TOKEN_PASTE_OP), 0);
		CHECK_U64(token.length, strlen(token.spelling));

		/* Copies the token out, since its spelling dies with the state. */
		if (result->count < RUN_TOKENS_MAX) {
			saved = &result->tokens[result->count];
			saved->kind = token.kind;
			saved->flags = token.flags;
			CHECK(token.length < sizeof(saved->spelling));
			if (token.length < sizeof(saved->spelling)) {
				memcpy(saved->spelling, token.spelling, token.length);
				saved->spelling[token.length] = '\0';
			}
		}

		result->count++;

		/* Joins the spelling to the text with one space between tokens. */
		length = token.length;
		if (used + length + 2 < sizeof(result->text)) {
			if (used > 0) {
				result->text[used] = ' ';
				used++;
			}

			memcpy(result->text + used, token.spelling, length);
			used += length;
			result->text[used] = '\0';
		}
	}

	/* Records the end of the run, then frees everything. */
	result->errors = harness.diag.error_count;
	result->warnings = harness.diag.warning_count;
	result->stopped = harness.pp->stopped;
	harness_close(&harness);
}

/*
 * Runs a text with only options and no other switch.
 */
static void
run_simple(
	const char *const *options,
	unsigned option_count,
	const char *source,
	struct run_result *result)
{
	struct run_config config;

	/* Fills the configuration and runs. */
	run_config_init(&config, options, option_count, source);
	run_macros(&config, result);
}

/*
 * Reads text through the lexer and writes its tokens' spellings joined by one space.
 */
static void
normalize(
	const char *text,
	char *out,
	size_t size)
{
	struct harness harness;
	struct run_config config;
	struct pp_token tokens[128];
	unsigned count;
	unsigned index;
	size_t used;
	int status;

	/* Needs a state only for its intern table and diagnostics. */
	run_config_init(&config, NULL, 0, "");
	harness_open(&harness, &config);
	out[0] = '\0';
	if (harness.pp == NULL) {
		harness_close(&harness);
		return;
	}

	/* Lexes the text as a string. */
	status = pp_lex_spelling(harness.pp, text, strlen(text), 1, tokens, 128, &count);
	CHECK_I64(status, 0);
	CHECK(count < 128);

	/* Joins the spellings. */
	used = 0;
	for (index = 0; index < count; index++) {
		CHECK(used + tokens[index].length + 2 < size);
		if (used + tokens[index].length + 2 >= size)
			break;
		if (index > 0) {
			out[used] = ' ';
			used++;
		}

		memcpy(out + used, tokens[index].spelling, tokens[index].length);
		used += tokens[index].length;
		out[used] = '\0';
	}

	harness_close(&harness);
}

/*
 * Checks the joined text of a result and the counts of errors and warnings.
 */
static void
expect_exact(
	const struct run_result *result,
	const char *expected,
	unsigned long errors,
	unsigned long warnings)
{
	/* The run must have come to its end. */
	CHECK_I64(result->finished, 1);

	/* Compares what was read with what the rules of C90 give. */
	CHECK_STR(result->text, expected);
	CHECK_U64(result->errors, errors);
	CHECK_U64(result->warnings, warnings);
}

/*
 * Like expect_exact, with the expected text read through the lexer so that spacing is not compared.
 */
static void
expect_lexed(
	const struct run_result *result,
	const char *expected,
	unsigned long errors,
	unsigned long warnings)
{
	char normal[RUN_TEXT_MAX];

	/* Reduces the expected text to its tokens, then compares. */
	normalize(expected, normal, sizeof(normal));
	expect_exact(result, normal, errors, warnings);
}

/*
 * Checks the bits of a recorded token's flags selected by mask.
 */
static void
expect_flags(
	const struct run_result *result,
	unsigned index,
	unsigned mask,
	unsigned expected)
{
	/* A missing token is one failure, not an invalid read. */
	CHECK(index < result->count);
	if (index >= result->count || index >= RUN_TOKENS_MAX)
		return;

	/* Compares the selected bits. */
	CHECK_U64(result->tokens[index].flags & mask, expected);
}

/*
 * Checks the hide set operations directly: union, intersection, adding a
 * name, membership, and that equal sets are the same set.
 */
static void
check_hide_set_algebra(void)
{
	struct harness harness;
	struct run_config config;
	struct pp_state *pp;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t set_a;
	uint32_t set_ab;
	uint32_t set_bc;
	uint32_t both;
	uint32_t common;
	uint32_t again;
	uint32_t single_b;
	uint32_t single_c;
	uint32_t single_ab;
	uint32_t made;

	/* Opens a state for its tables. */
	run_config_init(&config, NULL, 0, "");
	harness_open(&harness, &config);
	if (harness.pp == NULL) {
		harness_close(&harness);
		return;
	}

	pp = harness.pp;

	/* Names get numbers from 1 in the order of first use, and keep them. */
	a = pp_name_id(pp, "alpha");
	b = pp_name_id(pp, "beta");
	c = pp_name_id(pp, "gamma");
	CHECK(a > 0);
	CHECK_U64(b, a + 1);
	CHECK_U64(c, a + 2);
	made = pp_name_id(pp, "beta");
	CHECK_U64(made, b);
	made = pp_name_id(pp, "alpha");
	CHECK_U64(made, a);

	/* The empty set (index 0) holds nothing. */
	CHECK_I64(pp_hide_set_contains(pp, 0, a), 0);

	/* Adding names builds sets; the same members make the same set. */
	set_a = pp_hide_set_add(pp, 0, a);
	set_ab = pp_hide_set_add(pp, set_a, b);
	single_b = pp_hide_set_add(pp, 0, b);
	again = pp_hide_set_add(pp, single_b, a);
	CHECK_U64(again, set_ab);
	CHECK_I64(pp_hide_set_contains(pp, set_ab, a), 1);
	CHECK_I64(pp_hide_set_contains(pp, set_ab, b), 1);
	CHECK_I64(pp_hide_set_contains(pp, set_ab, c), 0);
	CHECK_I64(pp_hide_set_contains(pp, set_a, b), 0);

	/* Adding a member that is there changes nothing. */
	made = pp_hide_set_add(pp, set_ab, a);
	CHECK_U64(made, set_ab);

	/* The union has every member of either set, the intersection only the common ones. */
	set_bc = pp_hide_set_add(pp, single_b, c);
	both = pp_hide_set_union(pp, set_ab, set_bc);
	CHECK_I64(pp_hide_set_contains(pp, both, a), 1);
	CHECK_I64(pp_hide_set_contains(pp, both, b), 1);
	CHECK_I64(pp_hide_set_contains(pp, both, c), 1);
	common = pp_hide_set_intersect(pp, set_ab, set_bc);
	CHECK_I64(pp_hide_set_contains(pp, common, a), 0);
	CHECK_I64(pp_hide_set_contains(pp, common, b), 1);
	CHECK_I64(pp_hide_set_contains(pp, common, c), 0);

	/* The empty set is the identity of the union and the zero of the intersection. */
	made = pp_hide_set_union(pp, 0, set_ab);
	CHECK_U64(made, set_ab);
	made = pp_hide_set_union(pp, set_ab, 0);
	CHECK_U64(made, set_ab);
	made = pp_hide_set_intersect(pp, 0, set_ab);
	CHECK_U64(made, 0);
	made = pp_hide_set_intersect(pp, set_ab, 0);
	CHECK_U64(made, 0);

	/* Disjoint sets have the empty intersection, which is the set 0. */
	single_c = pp_hide_set_add(pp, 0, c);
	made = pp_hide_set_intersect(pp, set_a, single_c);
	CHECK_U64(made, 0);

	/* A set joined with itself, or with a subset, is itself. */
	made = pp_hide_set_union(pp, set_ab, set_a);
	CHECK_U64(made, set_ab);
	made = pp_hide_set_intersect(pp, set_ab, set_a);
	CHECK_U64(made, set_a);
	single_ab = pp_hide_set_union(pp, set_a, single_b);
	CHECK_U64(single_ab, set_ab);
	harness_close(&harness);
}

/* Checks object like. */
static void
test_object_like(void)
{
	static const char *const power[] = { "-DX=1+2" };
	static const char *const chain[] = { "-DA=B", "-DB=3" };
	static const char *const empty[] = { "-DE=" };
	static const char *const places[] = { "-DA=1", "-DB=2", "-DC=3" };
	static const char *const bare[] = { "-DX" };
	static const char *const spaced[] = { "-DP=a   b" };
	struct run_result result;

	/* The replacement list takes the place of the name, and each use is replaced (C90 3.8.3, 3.8.3.4). */
	run_simple(power, 1, "X*X", &result);
	expect_exact(&result, "1 + 2 * 1 + 2", 0, 0);

	/* A macro whose list names another macro is replaced again by the rescan. */
	run_simple(chain, 2, "A B", &result);
	expect_exact(&result, "3 3", 0, 0);

	/* An empty list replaces the name by nothing. */
	run_simple(empty, 1, "a E b", &result);
	expect_exact(&result, "a b", 0, 0);

	/* The replacement begins where the invocation began: its line and its white space. */
	run_simple(places, 3, "A B\nC", &result);
	expect_exact(&result, "1 2 3", 0, 0);
	expect_flags(&result, 0, PP_TOKEN_LINE_START | PP_TOKEN_LEADING_SPACE, PP_TOKEN_LINE_START);
	expect_flags(&result, 1, PP_TOKEN_LINE_START | PP_TOKEN_LEADING_SPACE, PP_TOKEN_LEADING_SPACE);
	expect_flags(&result, 2, PP_TOKEN_LINE_START | PP_TOKEN_LEADING_SPACE, PP_TOKEN_LINE_START);

	/* A macro with no value given by -D is defined as 1. */
	run_simple(bare, 1, "X", &result);
	expect_exact(&result, "1", 0, 0);

	/* White space inside the list is kept as the white-space flag between tokens. */
	run_simple(spaced, 1, "P", &result);
	expect_exact(&result, "a b", 0, 0);
	expect_flags(&result, 1, PP_TOKEN_LEADING_SPACE, PP_TOKEN_LEADING_SPACE);
}

/* Checks function like. */
static void
test_function_like(void)
{
	static const char *const plus[] = { "-Df(a,b)=a+b" };
	static const char *const plus_x[] = { "-Df(a,b)=a+b", "-DX=5" };
	static const char *const none[] = { "-Dz()=9" };
	static const char *const twice[] = { "-Dsq(a)=a*a" };
	static const char *const wrap[] = { "-Dwrap(a)=[a]" };
	static const char *const wrap_space[] = { "-Dwrap(a)=[ a ]" };
	struct run_config config;
	struct run_result result;

	/* Arguments replace the parameters; a space before the parenthesis is allowed; no parenthesis is no call. */
	run_simple(plus, 1, "f(1,2) f (3, 4) f", &result);
	expect_exact(&result, "1 + 2 3 + 4 f", 0, 0);

	/* A comma inside inner parentheses does not separate arguments. */
	run_simple(plus, 1, "f((1,2),3)", &result);
	expect_exact(&result, "( 1 , 2 ) + 3", 0, 0);

	/* A call may span lines. */
	run_simple(plus, 1, "f(1,\n2) tail", &result);
	expect_exact(&result, "1 + 2 tail", 0, 0);

	/* An argument that is a macro is replaced before it is put in (C90 3.8.3.1). */
	run_simple(plus_x, 2, "f(X,X)", &result);
	expect_exact(&result, "5 + 5", 0, 0);

	/* A macro with no parameters is called with "()" or "( )". */
	run_simple(none, 1, "z() z( ) z", &result);
	expect_exact(&result, "9 9 z", 0, 0);

	/* A parameter used twice is replaced twice. */
	run_simple(twice, 1, "sq(1+2)", &result);
	expect_exact(&result, "1 + 2 * 1 + 2", 0, 0);

	/* An empty argument is accepted without a diagnostic unless -pedantic is given. */
	run_simple(plus, 1, "f(,2)", &result);
	expect_exact(&result, "+ 2", 0, 0);
	run_config_init(&config, plus, 1, "f(,2)");
	config.pedantic = 1;
	run_macros(&config, &result);
	expect_exact(&result, "+ 2", 0, 1);
	config.pedantic_errors = 1;
	run_macros(&config, &result);
	expect_exact(&result, "+ 2", 1, 0);

	/* The argument's first token stands where the parameter stood, with the parameter's white space. */
	run_simple(wrap, 1, "wrap( 1 )", &result);
	expect_exact(&result, "[ 1 ]", 0, 0);
	expect_flags(&result, 1, PP_TOKEN_LEADING_SPACE, 0);
	run_simple(wrap_space, 1, "wrap(1)", &result);
	expect_exact(&result, "[ 1 ]", 0, 0);
	expect_flags(&result, 1, PP_TOKEN_LEADING_SPACE, PP_TOKEN_LEADING_SPACE);
	expect_flags(&result, 2, PP_TOKEN_LEADING_SPACE, PP_TOKEN_LEADING_SPACE);
}

/* Checks not invocation. */
static void
test_not_invocation(void)
{
	static const char *const one[] = { "-Df(a)=a" };
	struct run_result result;

	/* A function-like name without a parenthesis after it is an ordinary name, and the next token is not lost. */
	run_simple(one, 1, "f x", &result);
	expect_exact(&result, "f x", 0, 0);

	/* At the end of the text. */
	run_simple(one, 1, "f", &result);
	expect_exact(&result, "f", 0, 0);

	/* The next line's first token is looked at, and kept when it is not a parenthesis. */
	run_simple(one, 1, "f\n+", &result);
	expect_exact(&result, "f +", 0, 0);
	expect_flags(&result, 1, PP_TOKEN_LINE_START, PP_TOKEN_LINE_START);

	/* A parenthesis on the next line does make a call. */
	run_simple(one, 1, "f\n(7)", &result);
	expect_exact(&result, "7", 0, 0);

	/* The token looked at may itself be a call. */
	run_simple(one, 1, "f f(1)", &result);
	expect_exact(&result, "f 1", 0, 0);
}

/* Checks recursion stops. */
static void
test_recursion_stops(void)
{
	static const char *const grow[] = { "-DX=X+1" };
	static const char *const cycle[] = { "-DA=B", "-DB=A" };
	static const char *const call[] = { "-Df(a)=f(a)+1" };
	static const char *const inner[] = { "-Dg(a)=a", "-Df(a)=g(f(a))" };
	struct run_result result;

	/* The name found in its own replacement is not replaced, and stays barred (C90 3.8.3.4). */
	run_simple(grow, 1, "X", &result);
	expect_exact(&result, "X + 1", 0, 0);
	expect_flags(&result, 0, PP_TOKEN_NO_EXPAND, PP_TOKEN_NO_EXPAND);

	/* Two macros that name each other stop after one round. */
	run_simple(cycle, 2, "A", &result);
	expect_exact(&result, "A", 0, 0);
	expect_flags(&result, 0, PP_TOKEN_NO_EXPAND, PP_TOKEN_NO_EXPAND);

	/* A function-like macro that calls itself. */
	run_simple(call, 1, "f(2)", &result);
	expect_exact(&result, "f ( 2 ) + 1", 0, 0);
	expect_flags(&result, 0, PP_TOKEN_NO_EXPAND, PP_TOKEN_NO_EXPAND);

	/* A nested replacement that meets the name of the macro being replaced does not replace it. */
	run_simple(inner, 2, "f(1)", &result);
	expect_exact(&result, "f ( 1 )", 0, 0);
	expect_flags(&result, 0, PP_TOKEN_NO_EXPAND, PP_TOKEN_NO_EXPAND);
}

/* Checks c90 examples. */
static void
test_c90_examples(void)
{
	/*
	 * The examples of 3.8.3.5, taken from the draft's text.  The first
	 * defines x as 3, undefines it and defines it as 2; the options cannot
	 * express that order (every -U is applied after every -D), and the value
	 * 3 is never used by an expansion, so x is given as 2 only.
	 */
	static const char *const redefine[] = {
		"-Df(a)=f(x * (a))",
		"-Dx=2",
		"-Dg=f",
		"-Dz=z[0]",
		"-Dh=g(~",
		"-Dm(a)=a(w)",
		"-Dw=0,1",
		"-Dt(a)=a"
	};
	static const char *const strings[] = {
		"-Dstr(s)=# s",
		"-Dxstr(s)=str(s)",
		"-Ddebug(s, t)=printf(\"x\" # s \"= %d, x\" # t \"= %s\", x ## s, x ## t)",
		"-DINCFILE(n)=vers ## n",
		"-Dglue(a, b)=a ## b",
		"-Dxglue(a, b)=glue(a, b)",
		"-DHIGHLOW=\"hello\"",
		"-DLOW=LOW \", world\""
	};
	struct run_result result;

	/* The rescanning and redefinition example: two statements. */
	run_simple(redefine, 8,
		   "f(y+1) + f(f(z)) % t(t(g)(0) + t)(1);\n"
		   "g(x+(3,4)-w) | h 5) & m\n"
		   "(f)^m(m);\n",
		   &result);
	expect_lexed(&result,
		     "f(2 * (y+1)) + f(2 * (f(2 * (z[0])))) % f(2 * (0)) + t(1);"
		     "f(2 * (2+(3,4)-0,1)) | f(2 * (~ 5)) & f(2 * (0,1))^m(0,1);",
		     0, 0);

	/* The # and ## example: debug builds a printf call from the parameters. */
	run_simple(strings, 8, "debug(1, 2);\n", &result);
	expect_lexed(&result, "printf(\"x\" \"1\" \"= %d, x\" \"2\" \"= %s\", x1, x2);", 0, 0);

	/* The stringized argument has its quotes and backslashes escaped; the comment is white space. */
	run_simple(strings, 8,
		   "fputs(str(strncmp(\"abc\\0d\", \"abc\", '\\4')  /* this goes away */\n"
		   "         == 0) str(: @\\n), s);\n",
		   &result);
	expect_lexed(&result, "fputs(\"strncmp(\\\"abc\\\\0d\\\", \\\"abc\\\", '\\\\4') == 0\" \": @\\n\", s);", 0, 0);

	/* The argument is replaced first through xstr, so INCFILE(2) is vers2 before it is stringized. */
	run_simple(strings, 8, "xstr(INCFILE(2).h)\n", &result);
	expect_lexed(&result, "\"vers2.h\"", 0, 0);

	/* glue does not replace its operands, xglue does. */
	run_simple(strings, 8, "glue(HIGH, LOW);\nxglue(HIGH, LOW)\n", &result);
	expect_lexed(&result, "\"hello\"; \"hello\" \", world\"", 0, 0);
}

/* Checks stringize. */
static void
test_stringize(void)
{
	static const char *const str[] = { "-Dstr(s)=#s" };
	struct run_result result;

	/* White space between tokens becomes one space, and " and \ in literals are escaped (C90 3.8.3.2). */
	run_simple(str, 1, "str( a  \"b\\n\" 'c' )", &result);
	CHECK_U64(result.count, 1);
	CHECK_I64(result.tokens[0].kind, PP_TOKEN_STRING_LITERAL);
	CHECK_STR(result.tokens[0].spelling, "\"a \\\"b\\\\n\\\" 'c'\"");
	CHECK_U64(result.errors, 0);

	/* An empty argument gives the empty string. */
	run_simple(str, 1, "str()", &result);
	expect_exact(&result, "\"\"", 0, 0);

	/* A backslash outside a literal is not escaped, so an argument ending in one makes no string: an error. */
	run_simple(str, 1, "str(\\)", &result);
	CHECK_U64(result.errors, 1);
	CHECK_U64(result.count, 0);

	/* Tokens with no white space between them stay joined. */
	run_simple(str, 1, "str(a+b  +c)", &result);
	expect_exact(&result, "\"a+b +c\"", 0, 0);
}

/* Checks paste. */
static void
test_paste(void)
{
	static const char *const cat[] = { "-Dcat(a,b)=a ## b" };
	static const char *const cat3[] = { "-Dcat3(a,b,c)=a##b##c" };
	static const char *const object[] = { "-DX=a ## b" };
	static const char *const same[] = { "-Dh(a)=a" };
	struct run_result result;

	/* Two tokens joined into one (C90 3.8.3.3). */
	run_simple(cat, 1, "cat(x,y) cat(1,2) cat(+,=)", &result);
	expect_exact(&result, "xy 12 +=", 0, 0);

	/* A join that is not one token is an error; the left token is what stays. */
	run_simple(cat, 1, "cat(+,-)", &result);
	expect_exact(&result, "+", 1, 0);

	/* An empty argument joins to the other side as it is. */
	run_simple(cat, 1, "cat(,y) cat(x,)", &result);
	expect_exact(&result, "y x", 0, 0);

	/* Both empty gives nothing. */
	run_simple(cat, 1, "[cat(,)]", &result);
	expect_exact(&result, "[ ]", 0, 0);

	/* Several ## join from the left. */
	run_simple(cat3, 1, "cat3(1,2,3)", &result);
	expect_exact(&result, "123", 0, 0);

	/* An object-like macro joins too. */
	run_simple(object, 1, "X", &result);
	expect_exact(&result, "ab", 0, 0);

	/* A ## that came from an argument is an ordinary token, not an operator. */
	run_simple(same, 1, "h(x ## y)", &result);
	expect_exact(&result, "x ## y", 0, 0);

	/* A join that cannot be one token because it would begin a comment. */
	run_simple(cat, 1, "cat(/,*)", &result);
	CHECK_U64(result.errors, 1);
}

/* Checks paste no expand operands. */
static void
test_paste_no_expand_operands(void)
{
	static const char *const options[] = { "-Dcat(a,b)=a##b", "-DAB=1", "-DA=X" };
	struct run_result result;

	/* The operands of ## are not replaced first; the joined AB is replaced by the rescan (C90 3.8.3.3). */
	run_simple(options, 3, "cat(A,B)", &result);
	expect_exact(&result, "1", 0, 0);
}

/* Checks argument preexpansion. */
static void
test_argument_preexpansion(void)
{
	static const char *const options[] = { "-Df(a)=a", "-Dg=f" };
	struct run_result result;

	/*
	 * f(g)(1).  The invocation f has the empty hide set and so does its
	 * closing parenthesis, so the hide set of the replacement is {f}.
	 * The argument g is replaced first by f, with the hide set {g}; that
	 * f is not followed by a parenthesis inside the argument, so it is
	 * not a call.  The replacement list puts the argument in, giving f
	 * the hide set {f, g}.  Rescanning meets f, whose hide set holds f,
	 * so it is not replaced and does not take the (1) as its call
	 * (C90 3.8.3.1 and 3.8.3.4).
	 */
	run_simple(options, 2, "f(g)(1)", &result);
	expect_exact(&result, "f ( 1 )", 0, 0);
	expect_flags(&result, 0, PP_TOKEN_NO_EXPAND, PP_TOKEN_NO_EXPAND);
}

/* Checks hide set rparen. */
static void
test_hide_set_rparen(void)
{
	static const char *const options[] = { "-Df(x)=g", "-Dg=f" };
	static const char *const inherit[] = { "-Dg=f", "-Df(a)=a g" };
	struct run_result result;

	/*
	 * f(1)(2)(3).  The invocation f and its closing parenthesis both
	 * have the empty hide set, so the replacement g has {f}.  Rescanning
	 * replaces g (object-like) by f with the hide set {f, g}; f is
	 * barred by its own name in the set, so it is not replaced and the
	 * (2)(3) stay (C90 3.8.3.4).
	 */
	run_simple(options, 2, "f(1)(2)(3)", &result);
	expect_exact(&result, "f ( 2 ) ( 3 )", 0, 0);
	expect_flags(&result, 0, PP_TOKEN_NO_EXPAND, PP_TOKEN_NO_EXPAND);

	/*
	 * g(1) with g defined as f and f(a) as "a g".  The name f comes from
	 * g's replacement, so its hide set is {g}; its closing parenthesis
	 * comes from the source, so its hide set is empty.  Only the names in
	 * both sets are inherited: none.  The hide set of the replacement of f
	 * is {f}, so the g in it is not barred and is replaced by f, which is
	 * barred by its own name.
	 */
	run_simple(inherit, 2, "g(1)", &result);
	expect_exact(&result, "1 f", 0, 0);

	/* The sets themselves behave as sets. */
	check_hide_set_algebra();
}

/* Checks arg count errors. */
static void
test_arg_count_errors(void)
{
	static const char *const two[] = { "-Df(a,b)=a+b" };
	static const char *const none[] = { "-Dz()=0" };
	struct run_result result;

	/* Too many arguments (C90 3.8.3: the number of arguments shall agree with the parameters). */
	run_simple(two, 1, "f(1,2,3) tail", &result);
	expect_exact(&result, "tail", 1, 0);

	/* Too few arguments. */
	run_simple(two, 1, "f(1) tail", &result);
	expect_exact(&result, "tail", 1, 0);
	run_simple(two, 1, "f() tail", &result);
	expect_exact(&result, "tail", 1, 0);

	/* The text ends inside the list. */
	run_simple(two, 1, "f(1,2", &result);
	expect_exact(&result, "", 1, 0);
	run_simple(two, 1, "f(", &result);
	expect_exact(&result, "", 1, 0);

	/* A macro with no parameters takes no argument. */
	run_simple(none, 1, "z(1) tail", &result);
	expect_exact(&result, "tail", 1, 0);
	run_simple(none, 1, "z(,) tail", &result);
	expect_exact(&result, "tail", 1, 0);
}

/* Checks redefinition. */
static void
test_redefinition(void)
{
	/* The valid and invalid redefinitions of 3.8.3.5, in the forms -D can write. */
	static const char *const same_object[] = { "-DOBJ=(1-1)", "-DOBJ=/* white space */ (1-1) /* other */" };
	static const char *const same_function[] = { "-DFTN(a)=( a )", "-DFTN( a )=( /* note the white space */ a /* other stuff */ )" };
	static const char *const other_tokens[] = { "-DOBJ=(1-1)", "-DOBJ=(0)" };
	static const char *const other_space[] = { "-DOBJ=(1-1)", "-DOBJ=(1 - 1)" };
	static const char *const other_usage[] = { "-DFTN(a)=( a )", "-DFTN(b)=( a )" };
	static const char *const other_name[] = { "-DFTN(a)=( a )", "-DFTN(b)=( b )" };
	static const char *const other_form[] = { "-DX=1", "-DX()=1" };
	static const char *const same_value[] = { "-DX=1", "-DX" };
	static const char *const replaced[] = { "-DX=1", "-DX=2" };
	static const char *const forgotten[] = { "-DX=1", "-UX", "-DX=2" };
	struct run_config config;
	struct run_result result;

	/* Definitions that differ only in white space of a comment or its amount are the same. */
	run_simple(same_object, 2, "OBJ", &result);
	expect_exact(&result, "( 1 - 1 )", 0, 0);
	run_simple(same_function, 2, "FTN(7)", &result);
	expect_exact(&result, "( 7 )", 0, 0);
	run_simple(same_value, 2, "X", &result);
	expect_exact(&result, "1", 0, 0);

	/* A different token sequence, white space, parameter usage or spelling, or form, is a warning. */
	run_simple(other_tokens, 2, "OBJ", &result);
	expect_exact(&result, "( 0 )", 0, 1);
	run_simple(other_space, 2, "OBJ", &result);
	expect_exact(&result, "( 1 - 1 )", 0, 1);
	run_simple(other_usage, 2, "FTN(7)", &result);
	expect_exact(&result, "( a )", 0, 1);
	run_simple(other_name, 2, "FTN(7)", &result);
	expect_exact(&result, "( 7 )", 0, 1);
	run_simple(other_form, 2, "X X()", &result);
	expect_exact(&result, "X 1", 0, 1);

	/* The new definition replaces the old one. */
	run_simple(replaced, 2, "X", &result);
	expect_exact(&result, "2", 0, 1);

	/* With -pedantic-errors the same redefinition is an error. */
	run_config_init(&config, replaced, 2, "X");
	config.pedantic_errors = 1;
	run_macros(&config, &result);
	expect_exact(&result, "2", 1, 0);

	/* A name given to -U ends up undefined whatever the order of the options (the second -D is a redefinition, warned about). */
	run_simple(forgotten, 3, "X", &result);
	expect_exact(&result, "X", 0, 1);
}

/* Checks builtins. */
static void
test_builtins(void)
{
	static const char *const wrapper[] = { "-Dlinecall(a)=a", "-DL=__LINE__" };
	static const char *const redefine_line[] = { "-D__LINE__=5" };
	static const char *const undefine_file[] = { "-U__FILE__" };
	static const char *const define_defined[] = { "-Ddefined=1" };
	struct run_config config;
	struct run_result result;

	/* __LINE__ is the line of the invocation (C90 3.8.8). */
	run_simple(NULL, 0, "__LINE__ __LINE__\n__LINE__", &result);
	expect_exact(&result, "1 1 2", 0, 0);
	CHECK_I64(result.tokens[0].kind, PP_TOKEN_PP_NUMBER);

	/* In the replacement list of another macro it is the line of that macro's use, not of its definition. */
	run_simple(wrapper, 2, "\n\nL", &result);
	expect_exact(&result, "3", 0, 0);

	/* An argument that spans lines gets the line of its own token. */
	run_simple(wrapper, 2, "linecall(\n__LINE__\n)", &result);
	expect_exact(&result, "2", 0, 0);

	/* __FILE__ is the presumed name as a string literal, with " and \ escaped. */
	run_config_init(&config, NULL, 0, "__FILE__");
	config.name = "t.c";
	run_macros(&config, &result);
	expect_exact(&result, "\"t.c\"", 0, 0);
	CHECK_I64(result.tokens[0].kind, PP_TOKEN_STRING_LITERAL);
	config.name = "a\\b.c";
	run_macros(&config, &result);
	expect_exact(&result, "\"a\\\\b.c\"", 0, 0);

	/* __DATE__ and __TIME__ are the texts the run holds (C90 3.8.8). */
	run_config_init(&config, NULL, 0, "__DATE__ __TIME__");
	config.date_text = "\"Jan  1 1970\"";
	config.time_text = "\"00:00:00\"";
	run_macros(&config, &result);
	expect_exact(&result, "\"Jan  1 1970\" \"00:00:00\"", 0, 0);
	config.date_text = "\"Jan  1 1971\"";
	run_macros(&config, &result);
	expect_exact(&result, "\"Jan  1 1971\" \"00:00:00\"", 0, 0);

	/* With the epoch 0 given as SOURCE_DATE_EPOCH and no date installed, the epoch is what is used. */
	run_config_init(&config, NULL, 0, "__DATE__ __TIME__");
	config.has_source_epoch = 1;
	run_macros(&config, &result);
	expect_exact(&result, "\"Jan  1 1970\" \"00:00:00\"", 0, 0);

	/* A built-in macro, and defined, cannot be defined or undefined (C90 3.8.8). */
	run_simple(redefine_line, 1, "__LINE__", &result);
	expect_exact(&result, "1", 1, 0);
	run_simple(undefine_file, 1, "__FILE__", &result);
	expect_exact(&result, "\"t.c\"", 1, 0);
	run_simple(define_defined, 1, "defined", &result);
	expect_exact(&result, "defined", 1, 0);
}

/* Checks deep nesting. */
static void
test_deep_nesting(void)
{
	static const char *const options[] = { "-Df(a)=a" };
	char source[2048];
	size_t used;
	size_t level;
	size_t depth;
	struct run_result result;

	/* A nest of 100 calls, each the argument of the one outside, is replaced to its innermost token. */
	depth = 100;
	used = 0;
	for (level = 0; level < depth; level++) {
		source[used] = 'f';
		source[used + 1] = '(';
		used += 2;
	}

	source[used] = '1';
	used++;
	for (level = 0; level < depth; level++) {
		source[used] = ')';
		used++;
	}

	source[used] = '\0';
	run_simple(options, 1, source, &result);
	expect_exact(&result, "1", 0, 0);
	CHECK_I64(result.stopped, 0);

	/* A nest of 300 is past the bound on argument replacement and stops the run with one error. */
	depth = 300;
	used = 0;
	for (level = 0; level < depth; level++) {
		source[used] = 'f';
		source[used + 1] = '(';
		used += 2;
	}

	source[used] = '1';
	used++;
	for (level = 0; level < depth; level++) {
		source[used] = ')';
		used++;
	}

	source[used] = '\0';
	run_simple(options, 1, source, &result);
	CHECK_I64(result.stopped, 1);
	CHECK_U64(result.errors, 1);
	CHECK_U64(result.count, 0);
}

/*
 * Makes a random text of count tokens drawn from words, into out.
 */
static void
random_text(
	uint32_t *seed,
	const char *const *words,
	unsigned word_count,
	unsigned count,
	char *out)
{
	unsigned index;
	unsigned choice;

	/* Writes each word with a space before it. */
	out[0] = '\0';
	for (index = 0; index < count; index++) {
		choice = next_random(seed) % word_count;
		strcat(out, words[choice]);
		strcat(out, " ");
	}
}

/*
 * Returns the next number of a linear congruential sequence.
 */
static uint32_t
next_random(
	uint32_t *seed)
{
	/* The multiplier and increment are the usual ones of a 32-bit generator; only the spread matters here. */
	*seed = *seed * 1664525U + 1013904223U;
	return *seed >> 8;
}

/* Checks random macros. */
static void
test_random_macros(void)
{
	static const char *const names[] = { "A", "B", "C", "f", "g", "h" };
	static const char *const body_words[] = { "A", "B", "C", "f", "g", "h", "x", "y", "1", "+", "(", ")", ",", "#", "##", "\"s\"" };
	static const char *const input_words[] = { "A", "B", "C", "f", "g", "h", "(", ")", ",", "1", "+" };
	static const char *const params[] = { "", "x", "x,y" };
	char option_text[10][160];
	char body[96];
	const char *options[10];
	char source[256];
	struct run_result result;
	uint32_t seed;
	unsigned iteration;
	unsigned index;
	unsigned kind;
	unsigned option_count;

	/* Runs 5000 random sets of ten small definitions over random inputs; each must come to an end. */
	seed = 12345;
	for (iteration = 0; iteration < 5000; iteration++) {
		option_count = 10;
		for (index = 0; index < option_count; index++) {
			/* One definition: an object-like or function-like macro with a short random list. */
			kind = next_random(&seed) % 4;
			random_text(&seed, body_words, ZC_COUNTOF(body_words), next_random(&seed) % 5, body);
			if (kind == 0) {
				sprintf(option_text[index], "-D%s=%s", names[next_random(&seed) % 6], body);
			} else {
				sprintf(option_text[index], "-D%s(%s)=%s", names[next_random(&seed) % 6], params[kind - 1], body);
			}

			options[index] = option_text[index];
		}

		random_text(&seed, input_words, ZC_COUNTOF(input_words), next_random(&seed) % 12, source);

		/* The run ends: it reads to the end of the text before the guard of the harness. */
		run_simple(options, option_count, source, &result);
		CHECK_I64(result.finished, 1);
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_object_like();
	test_function_like();
	test_not_invocation();
	test_recursion_stops();
	test_c90_examples();
	test_stringize();
	test_paste();
	test_paste_no_expand_operands();
	test_argument_preexpansion();
	test_hide_set_rparen();
	test_arg_count_errors();
	test_redefinition();
	test_builtins();
	test_deep_nesting();
	test_random_macros();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_macro");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
