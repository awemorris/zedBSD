/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C99 and C17 preprocessor features: line comments,
 * digraphs, universal character names, pp-numbers, variadic macros, the
 * _Pragma operator, the predefined macros and the encoding prefixes.
 *
 * Every expectation is worked out by hand from the text of C99 (the
 * numbering of N1256: 6.4.3, 6.4.6, 6.4.8, 6.4.9, 6.10.3, 6.10.3.5, 6.10.4,
 * 6.10.8 and 6.10.9) and, for the prefixes and the C17 values, of C17.  The
 * tests run a text through pp_open_memory and pp_next (or pp_write_text); a
 * result is compared as its tokens' spellings joined by one space, with the
 * number of errors and warnings the run wrote.
 *
 * The one test that needs real files writes its header under a fixed name
 * in the temporary directory.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/*
 * The most tokens one run records, the longest text and diagnostic line a
 * result keeps, the longest path of the header tree, and the most tokens one
 * run reads before it is judged not to end.
 */
#define RUN_TOKENS_MAX	64
#define RUN_TEXT_MAX	8192
#define RUN_DIAG_MAX	512
#define PATH_MAX_TEST	512
#define RUN_GUARD	20000

/*
 * What one run is told: the standard, the text, and the switches of the
 * preprocessor; write_text asks for the -E output instead of the tokens.
 */
struct run_config {
	enum pp_standard standard;
	const char *source;
	const char *include_dir;
	const char *system_dir;		/* searched as a system directory, as -isystem */
	int pedantic;
	int pedantic_errors;
	int strict_iso;			/* ISO C as named, by -std=c89 and the like or -ansi */
	int assembler;
	int traditional;
	int write_text;
	int keep_comments;		/* -C, for write_text */
	int freestanding;
};

/*
 * What one run produced: the kinds of the tokens it returned, their
 * spellings joined by one space (or the -E output), the counts of errors and
 * warnings, and the text of the diagnostics.
 */
struct run_result {
	enum pp_token_kind kinds[RUN_TOKENS_MAX];
	unsigned count;
	char text[RUN_TEXT_MAX];
	char first_diagnostic[RUN_DIAG_MAX];
	unsigned long errors;
	unsigned long warnings;
	int finished;
};

/*
 * The directory the header of the _Pragma test is written under: the
 * temporary directory and a fixed name, set up once by the test that needs it.
 */
static char tree_root[PATH_MAX_TEST];

static void run_text(const struct run_config *config, struct run_result *result);
static void run_standard(enum pp_standard standard, const char *source, struct run_result *result);
static void run_output(enum pp_standard standard, const char *source, struct run_result *result);
static void expect_text(const struct run_result *result, const char *expected, unsigned long errors, unsigned long warnings);
static void expect_diagnostic(const struct run_result *result, const char *fragment);
static void expect_kind(const struct run_result *result, unsigned index, enum pp_token_kind expected);
static void check_undefined(enum pp_standard standard, const char *name);
static void probe_pragma_token(const char *source, const char *include_dir, struct pp_token *found, char *spelling, size_t size);
static void tree_setup(void);
static void test_long_long_in_if(void);
static int define_option_status(enum pp_standard standard, const char *text);
static void expect_every_standard(const char *source, const char *expected);
static void test_named_variadic(void);
static void test_line_comments_c90(void);

/*
 * Runs config's text through the preprocessor and records what came out.
 */
static void
run_text(
	const struct run_config *config,
	struct run_result *result)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_token token;
	struct zc_buf out;
	const char **directory;
	FILE *stream;
	char *text;
	size_t length;
	size_t used;
	size_t read_count;
	unsigned guard;
	int status;

	memset(result, 0, sizeof(*result));

	/* Starts from options with no target and no standard header directory. */
	pp_options_init(&options, NULL);
	options.standard_dir = NULL;
	options.standard = config->standard;
	options.pedantic = config->pedantic;
	options.pedantic_errors = config->pedantic_errors;
	options.strict_iso = config->strict_iso;
	options.assembler = config->assembler;
	options.traditional = config->traditional;
	options.keep_comments = config->keep_comments;
	options.freestanding = config->freestanding;
	if (config->include_dir != NULL) {
		directory = zc_vec_push(&options.include_dirs);
		*directory = config->include_dir;
	}
	if (config->system_dir != NULL) {
		directory = zc_vec_push(&options.system_dirs);
		*directory = config->system_dir;
	}

	/* Sends the diagnostics to a scratch stream, where they are counted and read back. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);

	/* Opens the text, ended by a new-line, as a file. */
	length = strlen(config->source);
	text = zc_xmalloc(length + 2);
	memcpy(text, config->source, length);
	if (length == 0 || text[length - 1] != '\n') {
		text[length] = '\n';
		length++;
	}

	text[length] = '\0';
	pp = pp_open_memory(&options, "t.c", text, length, &diag);
	free(text);
	CHECK(pp != NULL);

	/* Reads the run as the -E text when asked. */
	if (pp != NULL && config->write_text != 0) {
		zc_buf_init(&out);
		status = pp_write_text(pp, 0, &out);
		CHECK_I64(status, 0);
		CHECK(out.length < sizeof(result->text));
		if (out.length < sizeof(result->text)) {
			if (out.length > 0)
				memcpy(result->text, out.data, out.length);
			result->text[out.length] = '\0';
		}

		result->finished = 1;
		zc_buf_free(&out);
	}

	/* Otherwise reads token by token, joining the spellings with one space and bounding a run that does not end. */
	if (pp != NULL && config->write_text == 0) {
		used = 0;
		guard = 0;
		for (;;) {
			status = pp_next(pp, &token);
			if (status <= 0) {
				result->finished = 1;
				break;
			}

			guard++;
			if (guard > RUN_GUARD)
				break;

			if (result->count < RUN_TOKENS_MAX)
				result->kinds[result->count] = token.kind;
			result->count++;

			if (used + token.length + 2 < sizeof(result->text)) {
				if (used > 0) {
					result->text[used] = ' ';
					used++;
				}

				memcpy(result->text + used, token.spelling, token.length);
				used += token.length;
				result->text[used] = '\0';
			}
		}
	}

	/* Records the counts and what the diagnostics wrote. */
	result->errors = diag.error_count;
	result->warnings = diag.warning_count;
	rewind(stream);
	read_count = fread(result->first_diagnostic, 1, sizeof(result->first_diagnostic) - 1, stream);
	result->first_diagnostic[read_count] = '\0';

	/* Releases everything. */
	if (pp != NULL)
		pp_close(pp);
	pp_options_free(&options);
	fclose(stream);
}

/*
 * Runs a text under a standard with no other switch.
 */
static void
run_standard(
	enum pp_standard standard,
	const char *source,
	struct run_result *result)
{
	struct run_config config;

	/* Zero is the default of every switch. */
	memset(&config, 0, sizeof(config));
	config.standard = standard;
	config.source = source;
	run_text(&config, result);
}

/*
 * Runs a text under a standard and records the -E output.
 */
static void
run_output(
	enum pp_standard standard,
	const char *source,
	struct run_result *result)
{
	struct run_config config;

	/* Zero is the default of every switch; the text is written as -E does. */
	memset(&config, 0, sizeof(config));
	config.standard = standard;
	config.source = source;
	config.write_text = 1;
	run_text(&config, result);
}

/*
 * Checks the joined text of a result and the counts of errors and warnings.
 */
static void
expect_text(
	const struct run_result *result,
	const char *expected,
	unsigned long errors,
	unsigned long warnings)
{
	/* The run must have come to its end. */
	CHECK_I64(result->finished, 1);

	/* Compares what was read with what the rules give. */
	CHECK_STR(result->text, expected);
	CHECK_U64(result->errors, errors);
	CHECK_U64(result->warnings, warnings);
}

/*
 * Checks that the diagnostics of a result contain fragment.
 */
static void
expect_diagnostic(
	const struct run_result *result,
	const char *fragment)
{
	/* A missing message is one failure. */
	CHECK(strstr(result->first_diagnostic, fragment) != NULL);
}

/*
 * Checks the kind of the token at index in a result.
 */
static void
expect_kind(
	const struct run_result *result,
	unsigned index,
	enum pp_token_kind expected)
{
	/* A missing token is one failure, not an invalid read. */
	CHECK(index < result->count);
	if (index >= result->count || index >= RUN_TOKENS_MAX)
		return;

	/* Compares the kind. */
	CHECK_I64(result->kinds[index], expected);
}

/*
 * Checks that a macro name is not defined under a standard: an #ifdef on it is false.
 */
static void
check_undefined(
	enum pp_standard standard,
	const char *name)
{
	struct run_result result;
	char source[256];

	/* Writes a text that shows BAD only when the name is defined. */
	CHECK(strlen(name) + 40 < sizeof(source));
	sprintf(source, "#ifdef %s\nBAD\n#endif\nGOOD\n", name);

	/* Runs it and expects only GOOD. */
	run_standard(standard, source, &result);
	expect_text(&result, "GOOD", 0, 0);
}

/*
 * Runs a text with the reader that keeps pragma lines and copies out the first such token.
 *
 * found gets the token and spelling (of size bytes) its spelling, which dies with the run.
 * A text without a pragma leaves found zeroed.
 */
static void
probe_pragma_token(
	const char *source,
	const char *include_dir,
	struct pp_token *found,
	char *spelling,
	size_t size)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_token token;
	const char **directory;
	FILE *stream;
	size_t length;
	unsigned guard;
	int status;

	memset(found, 0, sizeof(*found));
	spelling[0] = '\0';

	/* Starts a C99 run, with the header directory when there is one. */
	pp_options_init(&options, NULL);
	options.standard_dir = NULL;
	options.standard = PP_STD_C99;
	if (include_dir != NULL) {
		directory = zc_vec_push(&options.include_dirs);
		*directory = include_dir;
	}

	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	length = strlen(source);
	pp = pp_open_memory(&options, "t.c", source, length, &diag);
	CHECK(pp != NULL);

	/* Asks for the pragma lines, as the writer of -E text does, and reads until the pragma token or the end. */
	if (pp != NULL) {
		pp->keep_pragmas = 1;
		guard = 0;
		for (;;) {
			status = pp_next(pp, &token);
			if (status <= 0)
				break;

			guard++;
			if (guard > RUN_GUARD)
				break;

			if ((token.flags & PP_TOKEN_PRAGMA) != 0) {
				*found = token;
				CHECK(token.length < size);
				if (token.length < size) {
					memcpy(spelling, token.spelling, token.length);
					spelling[token.length] = '\0';
				}

				break;
			}
		}

		pp_close(pp);
	}

	pp_options_free(&options);
	fclose(stream);
}

/*
 * Defines a macro the way a -D option does and returns the answer of pp_define_option.
 *
 * The run reads an empty text; the answer is 0 for a macro that was defined and -1 for a refused definition.
 */
static int
define_option_status(
	enum pp_standard standard,
	const char *text)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	FILE *stream;
	int status;

	/* Starts a run of the standard with no target and an empty text. */
	pp_options_init(&options, NULL);
	options.standard_dir = NULL;
	options.standard = standard;
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = pp_open_memory(&options, "t.c", "\n", 1, &diag);
	CHECK(pp != NULL);

	/* Defines the macro and keeps the answer. */
	status = -2;
	if (pp != NULL) {
		status = pp_define_option(pp, text, 0);
		pp_close(pp);
	}

	/* Releases the run. */
	pp_options_free(&options);
	fclose(stream);

	/* Succeeded: the answer of the definition. */
	return status;
}

/*
 * Makes the directory and the header of the _Pragma test under the temporary directory.
 */
static void
tree_setup(void)
{
	char path[PATH_MAX_TEST];
	const char *temporary;
	const char *contents;
	size_t length;
	int error;

	/* The root is a private one, made afresh in the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	CHECK(length + 40 < sizeof(tree_root));
	strcpy(tree_root, temporary);
	strcpy(tree_root + length, "/zcc-test-pp-c99-XXXXXX");
	CHECK(mkdtemp(tree_root) != NULL);

	/* A header that asks, with the operator, to be read only once. */
	strcpy(path, tree_root);
	strcat(path, "/once.h");
	contents = "_Pragma(\"once\")\nONCE\n";
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);

	/* A header that asks to be read once with a token after once. */
	strcpy(path, tree_root);
	strcat(path, "/oncex.h");
	contents = "_Pragma(\"once extra\")\nONCEX\n";
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);

	/* A header that defines named variable parameters, and one that calls a macro of the text including it. */
	strcpy(path, tree_root);
	strcat(path, "/named.h");
	contents = "#define SF(a...) sf(a)\n#define SH(x, a...) sh(x, ## a)\n#define SV(x, ...) sv(x, ## __VA_ARGS__)\n";
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);
	strcpy(path, tree_root);
	strcat(path, "/calls.h");
	contents = "H(2) V(3)\n";
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);

	/* A header with a line comment. */
	strcpy(path, tree_root);
	strcat(path, "/slashes.h");
	contents = "A // b\n";
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);

	/* A header whose pragma is not once. */
	strcpy(path, tree_root);
	strcat(path, "/plain.h");
	contents = "_Pragma(\"foo\")\nTWICE\n";
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);
}

/* Checks line comments. */
static void
test_line_comments(void)
{
	struct run_result result;
	struct run_config config;

	/* A line comment runs to the end of the line, and a block-comment opener inside it means nothing (C99 6.4.9). */
	run_standard(PP_STD_C99, "a // b /* c\nd", &result);
	expect_text(&result, "a d", 0, 0);

	/* A pair of slashes inside a block comment is part of the comment. */
	run_standard(PP_STD_C99, "a /* // */ b", &result);
	expect_text(&result, "a b", 0, 0);

	/* A line continuation joins the next line to the comment (5.1.1.2 phase 2). */
	run_standard(PP_STD_C99, "a //\\\nb", &result);
	expect_text(&result, "a", 0, 0);

	/* A comment before a directive on the next line does not disturb it. */
	run_standard(PP_STD_C99, "x // c\n#define Y 1\nY", &result);
	expect_text(&result, "x 1", 0, 0);

	/* Two slashes written next to each other would start a comment in C99 and in the GNU dialect of C90, so the output keeps them apart. */
	run_output(PP_STD_C99, "#define f(x) x\nf(/)f(/)\n", &result);
	expect_text(&result, "/ /\n", 0, 0);
	run_output(PP_STD_C89, "#define f(x) x\nf(/)f(/)\n", &result);
	expect_text(&result, "/ /\n", 0, 0);

	/* In assembler input two slashes start a comment whatever the standard. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.assembler = 1;
	config.source = "a // b";
	run_text(&config, &result);
	expect_text(&result, "a", 0, 0);
	config.standard = PP_STD_C89;
	run_text(&config, &result);
	expect_text(&result, "a", 0, 0);

	/* The traditional mode has no such comment, in assembler input too: the line stays as it was written. */
	config.traditional = 1;
	config.write_text = 1;
	run_text(&config, &result);
	expect_text(&result, "a // b\n", 0, 0);
}

/* Checks line comments under C90: the GNU dialect has them and ISO C90 does not. */
static void
test_line_comments_c90(void)
{
	static const char quotient[] = "a //**/ b\n+ c";
	static const char twice[] = "a // b\nc // d";
	static const char skipped[] = "#if 0\n// a\n#endif\nx";
	struct run_result result;
	struct run_config config;

	/* The GNU dialect takes the comment on a text line, on a directive line and in a macro's definition. */
	run_standard(PP_STD_C89, twice, &result);
	expect_text(&result, "a c", 0, 0);
	run_standard(PP_STD_C89, "#define N 3 // three\n#if N // yes\nN\n#endif // end", &result);
	expect_text(&result, "3", 0, 0);
	run_standard(PP_STD_C89, quotient, &result);
	expect_text(&result, "a + c", 0, 0);

	/* A spliced line goes on with the comment, and so do slashes that a splice parts; -C keeps the comment. */
	run_standard(PP_STD_C89, "a // b\\\nc\nd /\\\n/ e\nf", &result);
	expect_text(&result, "a d f", 0, 0);
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C89;
	config.write_text = 1;
	config.keep_comments = 1;
	config.source = "a // b\nc\n";
	run_text(&config, &result);
	expect_text(&result, "a // b\nc\n", 0, 0);

	/* -pedantic mentions the first one, -pedantic-errors refuses it, and neither speaks of a skipped group. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C89;
	config.pedantic = 1;
	config.source = twice;
	run_text(&config, &result);
	expect_text(&result, "a c", 0, 1);
	CHECK(strstr(result.first_diagnostic, "t.c:1:3: ") != NULL);
	CHECK(strstr(result.first_diagnostic, "extension of ISO C90") != NULL);
	config.source = skipped;
	run_text(&config, &result);
	expect_text(&result, "x", 0, 0);
	config.pedantic_errors = 1;
	config.source = twice;
	run_text(&config, &result);
	expect_text(&result, "a c", 1, 0);

	/* A block comment that starts at the second slash is still part of a line comment there. */
	config.pedantic_errors = 0;
	config.source = quotient;
	run_text(&config, &result);
	expect_text(&result, "a + c", 0, 1);

	/* ISO C90 divides by what follows the block comment, which is valid and not mentioned (C90 6.1.9). */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C89;
	config.strict_iso = 1;
	config.source = quotient;
	run_text(&config, &result);
	expect_text(&result, "a / b + c", 0, 0);
	config.pedantic = 1;
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "a / b + c", 0, 0);

	/* Two slashes alone are two operators, and the first pair is mentioned. */
	config.source = twice;
	run_text(&config, &result);
	expect_text(&result, "a / / b c / / d", 0, 1);
	CHECK(strstr(result.first_diagnostic, "t.c:1:3: ") != NULL);
	CHECK(strstr(result.first_diagnostic, "does not start a comment in ISO C90") != NULL);
	config.source = skipped;
	run_text(&config, &result);
	expect_text(&result, "x", 0, 0);

	/* The two operators of two macros need no space between them in the output, which says nothing of them. */
	config.write_text = 1;
	config.source = "#define f(x) x\nf(/)f(/)\n";
	run_text(&config, &result);
	expect_text(&result, "//\n", 0, 0);

	/* A system header is not spoken of in either mode, and a header of the user's is. */
	tree_setup();
	config.write_text = 0;
	config.pedantic_errors = 0;
	config.source = "#include <slashes.h>\nx";
	config.system_dir = tree_root;
	run_text(&config, &result);
	expect_text(&result, "A / / b x", 0, 0);
	config.strict_iso = 0;
	run_text(&config, &result);
	expect_text(&result, "A x", 0, 0);
	config.system_dir = NULL;
	config.include_dir = tree_root;
	run_text(&config, &result);
	expect_text(&result, "A x", 0, 1);

	/* An ISO name of a later standard has the comment. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.strict_iso = 1;
	config.pedantic = 1;
	config.source = twice;
	run_text(&config, &result);
	expect_text(&result, "a c", 0, 0);
}

/* Checks digraphs. */
static void
test_digraphs(void)
{
	struct run_result result;
	unsigned index;

	/* The six digraphs are punctuators that keep their own spelling (C99 6.4.6). */
	run_standard(PP_STD_C99, "<: :> <% %> %: %:%:", &result);
	expect_text(&result, "<: :> <% %> %: %:%:", 0, 0);
	CHECK_U64(result.count, 6);
	for (index = 0; index < 6; index++)
		expect_kind(&result, index, PP_TOKEN_PUNCTUATOR);

	/* The longest match gives <: and then a colon. */
	run_standard(PP_STD_C99, "<::", &result);
	expect_text(&result, "<: :", 0, 0);

	/* %:% is %: and a percent sign, not the start of %:%:. */
	run_standard(PP_STD_C99, "x %:%", &result);
	expect_text(&result, "x %: %", 0, 0);

	/* C90 has no digraphs: the characters are separate tokens. */
	run_standard(PP_STD_C89, "<:", &result);
	expect_text(&result, "< :", 0, 0);

	/* Written next to each other, a less-than sign and a colon would run together into a digraph in C99; in C90 they would not. */
	run_output(PP_STD_C99, "#define f(x) x\nf(<)f(:)\n", &result);
	expect_text(&result, "< :\n", 0, 0);
	run_output(PP_STD_C99, "#define f(x) x\nf(%)f(:)\n", &result);
	expect_text(&result, "% :\n", 0, 0);
	run_output(PP_STD_C89, "#define f(x) x\nf(<)f(:)\n", &result);
	expect_text(&result, "<:\n", 0, 0);
}

/* Checks ucn. */
static void
test_ucn(void)
{
	struct run_result result;

	/* A universal character name continues an identifier (C99 6.4.2.1). */
	run_standard(PP_STD_C99, "caf\\u00e9", &result);
	expect_text(&result, "caf\\u00E9", 0, 0);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);

	/*
	 * An identifier is the same whichever name designates its characters
	 * (6.4.3 paragraph 2), so it is spelled in one form: \u and upper-case
	 * digits up to FFFF, \U above.  A macro named in one form is found in
	 * the others.
	 */
	run_standard(PP_STD_C99, "\\U000000e9t\\u00E9 \\U0001f600", &result);
	expect_text(&result, "\\u00E9t\\u00E9 \\U0001F600", 0, 0);
	run_output(PP_STD_C99, "#define \\u00e9clair 5\n\\u00e9clair \\u00E9clair \\U000000e9clair \\U000000E9clair\n", &result);
	expect_text(&result, "5 5 5 5\n", 0, 0);
	run_output(PP_STD_C99, "#define \\U000000E9 1\n#ifdef \\u00e9\nyes\n#endif\n", &result);
	expect_text(&result, "yes\n", 0, 0);
	run_output(PP_STD_C99, "#define \\U000000E9 1\n#undef \\u00E9\n\\u00e9\n", &result);
	expect_text(&result, "\\u00E9\n", 0, 0);

	/* One may begin an identifier, and a long one is eight digits. */
	run_standard(PP_STD_C99, "\\U0001F600x", &result);
	expect_text(&result, "\\U0001F600x", 0, 0);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);

	/* A value below 00A0 (here A) is not allowed, and the token is not split by the error (6.4.3 paragraph 2). */
	run_standard(PP_STD_C99, "a\\u0041", &result);
	expect_text(&result, "a\\u0041", 1, 0);
	CHECK_U64(result.count, 1);
	expect_diagnostic(&result, "universal character name");

	/* The three characters below 00A0 that are allowed are $, @ and the grave accent. */
	run_standard(PP_STD_C99, "a\\u0024 b\\u0040 c\\u0060", &result);
	expect_text(&result, "a\\u0024 b\\u0040 c\\u0060", 0, 0);

	/* A surrogate (D800 to DFFF) is not allowed. */
	run_standard(PP_STD_C99, "\\uD800", &result);
	expect_text(&result, "\\uD800", 1, 0);
	CHECK_U64(result.count, 1);

	/* The ends of the surrogate range: D7FF and E000 are allowed, DFFF is not. */
	run_standard(PP_STD_C99, "\\uD7FF \\uE000", &result);
	expect_text(&result, "\\uD7FF \\uE000", 0, 0);
	run_standard(PP_STD_C99, "\\uDFFF", &result);
	expect_text(&result, "\\uDFFF", 1, 0);

	/* A value above 10FFFF is not allowed; 10FFFF is. */
	run_standard(PP_STD_C99, "\\U00110000x", &result);
	expect_text(&result, "\\U00110000x", 1, 0);
	run_standard(PP_STD_C99, "\\U0010FFFF", &result);
	expect_text(&result, "\\U0010FFFF", 0, 0);

	/* The smallest allowed value is 00A0; 009F is not. */
	run_standard(PP_STD_C99, "\\u00A0", &result);
	expect_text(&result, "\\u00A0", 0, 0);
	run_standard(PP_STD_C99, "\\u009F", &result);
	expect_text(&result, "\\u009F", 1, 0);

	/* Too few digits is no name at all: a backslash and an identifier. */
	run_standard(PP_STD_C99, "\\u12", &result);
	expect_text(&result, "\\ u12", 0, 0);
	expect_kind(&result, 0, PP_TOKEN_OTHER);
	expect_kind(&result, 1, PP_TOKEN_IDENTIFIER);

	/* The error names the value as written and the place of the backslash. */
	run_standard(PP_STD_C99, "a\\u0041", &result);
	expect_diagnostic(&result, "t.c:1:2: error: universal character name \\u0041 is not allowed");

	/* Every hexadecimal digit counts, in either case, and nothing else does. */
	run_standard(PP_STD_C99, "\\u00ff \\u00FF \\u00aA", &result);
	expect_text(&result, "\\u00FF \\u00FF \\u00AA", 0, 0);
	run_standard(PP_STD_C99, "\\u00eg", &result);
	expect_text(&result, "\\ u00eg", 0, 0);
	run_standard(PP_STD_C99, "\\ug000", &result);
	expect_text(&result, "\\ ug000", 0, 0);
	run_standard(PP_STD_C99, "\\u00e`", &result);
	expect_text(&result, "\\ u00e `", 0, 0);

	/* A skipped group is not diagnosed. */
	run_standard(PP_STD_C99, "#if 0\n\\u0041\n#endif\nok", &result);
	expect_text(&result, "ok", 0, 0);

	/* C90 has no such names. */
	run_standard(PP_STD_C89, "a\\u00e9", &result);
	expect_text(&result, "a \\ u00e9", 0, 0);
}

/* Checks variadic macros. */
static void
test_variadic_macros(void)
{
	struct run_result result;
	struct run_config config;

	/* The arguments after the named ones are joined, commas included (C99 6.10.3 paragraph 12). */
	run_standard(PP_STD_C99, "#define f(a, ...) a:__VA_ARGS__\nf(1, 2, 3)", &result);
	expect_text(&result, "1 : 2 , 3", 0, 0);

	/* An empty variadic argument is the empty list. */
	run_standard(PP_STD_C99, "#define f(a, ...) a:__VA_ARGS__\nf(1,)", &result);
	expect_text(&result, "1 :", 0, 0);

	/* A call without any argument for the dots violates a constraint, which only -pedantic says. */
	run_standard(PP_STD_C99, "#define f(a, ...) a:__VA_ARGS__\nf(1)", &result);
	expect_text(&result, "1 :", 0, 0);
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.pedantic = 1;
	config.source = "#define f(a, ...) a:__VA_ARGS__\nf(1)";
	run_text(&config, &result);
	expect_text(&result, "1 :", 0, 1);
	expect_diagnostic(&result, "requires at least one argument");

	/* With -pedantic-errors the same call is an error. */
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "1 :", 1, 0);

	/* The same holds when the named argument is missing too. */
	run_standard(PP_STD_C99, "#define f(a, ...) a:__VA_ARGS__\nf()", &result);
	expect_text(&result, ":", 0, 0);
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.pedantic = 1;
	config.source = "#define f(a, ...) a:__VA_ARGS__\nf()";
	run_text(&config, &result);
	expect_text(&result, ":", 0, 1);

	/* A macro with only the dots takes any list, and none at all. */
	run_standard(PP_STD_C99, "#define g(...) [__VA_ARGS__]\ng()", &result);
	expect_text(&result, "[ ]", 0, 0);
	run_standard(PP_STD_C99, "#define g(...) [__VA_ARGS__]\ng((a,b),c)", &result);
	expect_text(&result, "[ ( a , b ) , c ]", 0, 0);

	/* The # operator makes one string of the whole list; the white space between tokens is one space where there was some (6.10.3.2). */
	run_standard(PP_STD_C99, "#define h(...) #__VA_ARGS__\nh(x , y)", &result);
	expect_text(&result, "\"x , y\"", 0, 0);
	run_standard(PP_STD_C99, "#define h(...) #__VA_ARGS__\nh(x,y)", &result);
	expect_text(&result, "\"x,y\"", 0, 0);
	run_standard(PP_STD_C99, "#define h(...) #__VA_ARGS__\nh(a,   b)", &result);
	expect_text(&result, "\"a, b\"", 0, 0);

	/* An empty argument is defined by C99, so -pedantic says nothing of it there, and C90 says so unless in a system header or for the variadic parameter. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C89;
	config.pedantic = 1;
	config.source = "#define e(a) a\ne()";
	run_text(&config, &result);
	expect_text(&result, "", 0, 1);
	config.source = "#define F(...) 1\nF()";
	run_text(&config, &result);
	expect_text(&result, "1", 0, 1);
	config.source = "#define G(a, ...) a\nG(, 1)";
	run_text(&config, &result);
	expect_text(&result, "", 0, 2);
	config.source = "#define e(a) a\ne()";
	config.standard = PP_STD_C99;
	run_text(&config, &result);
	expect_text(&result, "", 0, 0);

	/* C17 behaves as C99. */
	run_standard(PP_STD_C17, "#define f(a, ...) a:__VA_ARGS__\nf(1, 2, 3)", &result);
	expect_text(&result, "1 : 2 , 3", 0, 0);

	/* C90 has no dots in a parameter list; the definition is taken all the same, and only -pedantic says so. */
	run_standard(PP_STD_C89, "#define f(a, ...) a:__VA_ARGS__\nf(1, 2, 3)", &result);
	expect_text(&result, "1 : 2 , 3", 0, 0);
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C89;
	config.pedantic = 1;
	config.source = "#define f(a, ...) a\n";
	run_text(&config, &result);
	expect_text(&result, "", 0, 1);
	expect_diagnostic(&result, "variadic macros need C99");
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "", 1, 0);
}

/* Runs a text under C89, C99, C17 and C23 and expects the same tokens with no diagnostic from each. */
static void
expect_every_standard(
	const char *source,
	const char *expected)
{
	static const enum pp_standard standards[] = { PP_STD_C89, PP_STD_C99, PP_STD_C17, PP_STD_C23 };
	struct run_result result;
	size_t index;

	/* Each standard reads the same text alike. */
	for (index = 0; index < sizeof(standards) / sizeof(standards[0]); index++) {
		run_standard(standards[index], source, &result);
		expect_text(&result, expected, 0, 0);
	}
}

/* Checks named variable parameters "a..." and the comma of ", ## a" (the GNU forms gcc and clang take in every standard). */
static void
test_named_variadic(void)
{
	static const enum pp_standard standards[] = { PP_STD_C89, PP_STD_C99, PP_STD_C17, PP_STD_C23 };
	static const enum pp_standard reserving[] = { PP_STD_C99, PP_STD_C17, PP_STD_C23 };
	static const char *const refused[] = {
		"#define F(a..., b) a\n",
		"#define F(a... b) a\n",
		"#define F(a...\nx\n",
		"#define F(a,a...) a\n"
	};
	static const char *const reserved[] = {
		"#define F(__VA_ARGS__...) x\n",
		"#define A(a...) __VA_ARGS__\n"
	};
	static const struct {
		const char *source;
		unsigned long warnings;
	} redefinitions[] = {
		{ "#define F(a...) a\n#define F(a...) a\n", 0 },
		{ "#define F(a...) a\n#define F( a ... ) a\n", 0 },
		{ "#define F(a...) x\n#define F(...) x\n", 1 },
		{ "#define F(a...) a\n#define F(b...) b\n", 1 },
		{ "#define F(a...) a\n#define F(a) a\n", 1 }
	};
	struct run_result result;
	struct run_config config;
	size_t index;
	size_t which;

	/* The name takes all the arguments, commas included, and the parameter may be spaced from its dots. */
	expect_every_standard("#define F(a...) f(a)\nF() F(1) F(1,2)", "f ( ) f ( 1 ) f ( 1 , 2 )");
	expect_every_standard("#define F(a ...) a\nF(1,2)", "1 , 2");
	expect_every_standard("#define G(x, a...) g(x, a)\nG(1) G(1,2,3)", "g ( 1 , ) g ( 1 , 2 , 3 )");

	/* ", ## a" drops the comma when nothing was given, keeps it before an empty argument, and leaves the argument to the rescan. */
	expect_every_standard("#define H(x, a...) h(x, ## a)\nH(1) H(1,) H(1,2,3)", "h ( 1 ) h ( 1 , ) h ( 1 , 2 , 3 )");
	expect_every_standard("#define M 7\n#define H(x, a...) h(x, ## a)\nH(1,M)", "h ( 1 , 7 )");
	expect_every_standard("#define EMPTY\n#define H(x, a...) h(x, ## a)\nH(1,EMPTY)", "h ( 1 , )");
	expect_every_standard("#define H(x, a...) h(x, ## a)\nH(1, H(2,3))", "h ( 1 , H ( 2 , 3 ) )");
	expect_every_standard("#define P(a...) p(0, ## a)\nP() P(1)", "p ( 0 ) p ( 0 , 1 )");
	expect_every_standard("#define S(a...) #a\nS() S(a, b)", "\"\" \"a, b\"");
	expect_every_standard("#define N(x, a...) n(x ## a)\nN(1) N(1,2,3)", "n ( 1 ) n ( 12 , 3 )");

	/* A comma two tokens before the variable parameter is no part of the rule without a ##. */
	expect_every_standard("#define W(a...) w(, -a)\nW(2)", "w ( , - 2 )");

	/* The comma stays with the argument's tokens as they were written, white space included. */
	expect_every_standard("#define STR(x...) #x\n#define L(x,a...) STR(x , ## a)\n#define M 7\nL(1) L(1,) L(1,M) L(1, M , 2)",
	    "\"1\" \"1 ,\" \"1 ,M\" \"1 , M , 2\"");
	expect_every_standard("#define STR(x...) #x\n#define L6(x,a...) STR([ , ## a , ## a])\nL6(1) L6(1,) L6(1,2,3)",
	    "\"[]\" \"[ , ,]\" \"[ ,2,3 ,2,3]\"");

	/* A ## before the comma joins the placeholder the comma leaves behind. */
	expect_every_standard("#define STR(x...) #x\n#define L4d(y,a...) STR(y ## , ## a ;)\nL4d() L4d(,3) L4d(,)",
	    "\";\" \",3 ;\" \", ;\"");

	/* The "..." form takes the same comma rule, and only -pedantic speaks of a call without its arguments. */
	for (index = 0; index < sizeof(standards) / sizeof(standards[0]); index++) {
		run_standard(standards[index], "#define V(x, ...) v(x, ## __VA_ARGS__)\nV(1,) V(1,2,3)", &result);
		expect_text(&result, "v ( 1 , ) v ( 1 , 2 , 3 )", 0, 0);
		run_standard(standards[index], "#define V(x, ...) v(x, ## __VA_ARGS__)\nV(1)", &result);
		expect_text(&result, "v ( 1 )", 0, 0);
	}
	memset(&config, 0, sizeof(config));
	config.pedantic = 1;
	config.source = "#define V(x, ...) v(x, ## __VA_ARGS__)\nV(1)";
	config.standard = PP_STD_C99;
	run_text(&config, &result);
	expect_text(&result, "v ( 1 )", 0, 1);

	/* In C89 the definition is one warning and the call one more: the argument left out is not also an empty one. */
	config.standard = PP_STD_C89;
	run_text(&config, &result);
	expect_text(&result, "v ( 1 )", 0, 2);
	config.standard = PP_STD_C17;
	run_text(&config, &result);
	expect_text(&result, "v ( 1 )", 0, 1);
	config.standard = PP_STD_C23;
	run_text(&config, &result);
	expect_text(&result, "v ( 1 )", 0, 0);

	/* A __VA_OPT__ of C23 and # of it work with a named variable parameter. */
	run_standard(PP_STD_C23, "#define O(x,a...) o(x __VA_OPT__(,) a)\nO(1) O(1,2,3) O(1,)", &result);
	expect_text(&result, "o ( 1 ) o ( 1 , 2 , 3 ) o ( 1 )", 0, 0);
	run_standard(PP_STD_C23, "#define R(a...) #__VA_OPT__(q a)\nR() R(1,2)", &result);
	expect_text(&result, "\"\" \"q 1,2\"", 0, 0);

	/* The dots end the list, the name is not repeated, and a list that does not close is an error. */
	for (index = 0; index < sizeof(standards) / sizeof(standards[0]); index++) {
		for (which = 0; which < sizeof(refused) / sizeof(refused[0]); which++) {
			run_standard(standards[index], refused[which], &result);
			CHECK_U64(result.errors, 1);
		}
	}

	/* __VA_ARGS__ is no name for the parameter, and a named one does not give it to the replacement list. */
	for (index = 0; index < sizeof(reserving) / sizeof(reserving[0]); index++) {
		for (which = 0; which < sizeof(reserved) / sizeof(reserved[0]); which++) {
			run_standard(reserving[index], reserved[which], &result);
			CHECK_U64(result.errors, 1);
		}
	}

	/* A ## after a comma and before a parameter that is not the variable one is still a join, and so is one with a second ##. */
	run_standard(PP_STD_C17, "#define E(x) e(, ## x)\nE(1)", &result);
	CHECK(result.errors != 0);
	expect_diagnostic(&result, "pasting");
	run_standard(PP_STD_C17, "#define E3(x, a...) e(, ## x)\nE3(1)", &result);
	CHECK(result.errors != 0);
	expect_diagnostic(&result, "pasting");
	run_standard(PP_STD_C17, "#define E2(a...) e(, ## a ## 9)\nE2(1)", &result);
	CHECK(result.errors != 0);
	expect_diagnostic(&result, "pasting");

	/* The same definition again is no redefinition; another spelling of the list is one. */
	for (index = 0; index < sizeof(standards) / sizeof(standards[0]); index++) {
		for (which = 0; which < sizeof(redefinitions) / sizeof(redefinitions[0]); which++) {
			run_standard(standards[index], redefinitions[which].source, &result);
			CHECK_U64(result.errors, 0);
			CHECK_U64(result.warnings, redefinitions[which].warnings);
		}
	}

	/* -pedantic says the named form of its definition in every standard, as a warning. */
	memset(&config, 0, sizeof(config));
	config.pedantic = 1;
	config.source = "#define F(a...) f(a)\n";
	for (index = 0; index < sizeof(standards) / sizeof(standards[0]); index++) {
		config.standard = standards[index];
		config.pedantic_errors = 0;
		run_text(&config, &result);
		expect_text(&result, "", 0, 1);
		expect_diagnostic(&result, "named variable arguments");
		config.pedantic_errors = 1;
		run_text(&config, &result);
		expect_text(&result, "", 1, 0);
	}

	/* A call without the arguments of the named form is one more, before C23. */
	config.pedantic_errors = 0;
	config.source = "#define H(x, a...) h(x, ## a)\nH(1)";
	config.standard = PP_STD_C17;
	run_text(&config, &result);
	expect_text(&result, "h ( 1 )", 0, 2);
	config.standard = PP_STD_C23;
	run_text(&config, &result);
	expect_text(&result, "h ( 1 )", 0, 1);
	config.standard = PP_STD_C89;
	config.source = "#define F(a...) f(a)\nF()";
	run_text(&config, &result);
	expect_text(&result, "f ( )", 0, 1);

	/* A system header's definitions say nothing, in C89 too, and neither does a call of its macros with an omitted or explicit empty argument. */
	tree_setup();
	config.system_dir = tree_root;
	config.source = "#include <named.h>\nSH(1) SV(1) SH(1,)";
	for (index = 0; index < sizeof(standards) / sizeof(standards[0]); index++) {
		config.standard = standards[index];
		run_text(&config, &result);
		expect_text(&result, "sh ( 1 ) sv ( 1 ) sh ( 1 , )", 0, 0);
	}

	/* A system header's call of the text's macros says nothing either; the definitions of the text are still the text's. */
	config.source = "#define H(x, a...) h(x, ## a)\n#define V(x, ...) v(x, ## __VA_ARGS__)\n#include <calls.h>\n";
	config.standard = PP_STD_C17;
	run_text(&config, &result);
	expect_text(&result, "h ( 2 ) v ( 3 )", 0, 1);
	config.standard = PP_STD_C89;
	run_text(&config, &result);
	expect_text(&result, "h ( 2 ) v ( 3 )", 0, 2);

	/* A parameter named __VA_ARGS__ before the "..." is a duplicate in C89, as the later standards refuse the name itself. */
	run_standard(PP_STD_C89, "#define F(__VA_ARGS__, ...) x\n", &result);
	CHECK_U64(result.errors, 1);
	expect_diagnostic(&result, "duplicate macro parameter");
	run_standard(PP_STD_C89, "#define F(x, __VA_ARGS__, ...) x\n", &result);
	CHECK_U64(result.errors, 1);
	run_standard(PP_STD_C89, "#define F(__VA_ARGS__) __VA_ARGS__\n", &result);
	CHECK_U64(result.errors, 0);
	for (index = 0; index < sizeof(reserving) / sizeof(reserving[0]); index++) {
		run_standard(reserving[index], "#define F(__VA_ARGS__, ...) x\n", &result);
		CHECK_U64(result.errors, 1);
		expect_diagnostic(&result, "can only appear");
	}
}

/* Checks pragma operator. */
static void
test_pragma_operator(void)
{
	struct run_result result;
	struct run_config config;

	/* The tree holds a header that asks to be read once by the operator (C99 6.10.9). */
	tree_setup();
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.include_dir = tree_root;
	config.source = "#include \"once.h\"\n#include \"once.h\"\n";
	run_text(&config, &result);
	expect_text(&result, "ONCE", 0, 0);

	/* A token after once is warned about at the operator, and the header is still read once. */
	tree_setup();
	config.source = "#include \"oncex.h\"\n#include \"oncex.h\"\n";
	run_text(&config, &result);
	expect_text(&result, "ONCEX", 0, 1);
	CHECK(strstr(result.first_diagnostic, "oncex.h:1:1: warning: extra tokens at end of #pragma once directive") != NULL);

	/* A pragma that is not once leaves the header open to a second reading. */
	tree_setup();
	config.source = "#include \"plain.h\"\n#include \"plain.h\"\n";
	run_text(&config, &result);
	expect_text(&result, "TWICE TWICE", 0, 0);

	/* The text of the pragma is lexed without a diagnostic of its own. */
	run_standard(PP_STD_C99, "_Pragma(\"a'b\")", &result);
	expect_text(&result, "", 0, 0);

	/* The operator without anything after it is an error. */
	run_standard(PP_STD_C99, "_Pragma", &result);
	CHECK_U64(result.errors, 1);

	/* The L prefix is dropped in C99. */
	run_standard(PP_STD_C99, "_Pragma(L\"x\")", &result);
	expect_text(&result, "", 0, 0);

	/* C99 has no u8 prefix: u8 is a name and the operator's argument is not a string. */
	run_standard(PP_STD_C99, "_Pragma(u8\"x\")", &result);
	CHECK_U64(result.errors, 1);

	/* C17 drops every encoding prefix. */
	run_standard(PP_STD_C17, "_Pragma(u8\"x\")", &result);
	expect_text(&result, "", 0, 0);
	run_standard(PP_STD_C17, "_Pragma(U\"x\")", &result);
	expect_text(&result, "", 0, 0);
	run_standard(PP_STD_C17, "_Pragma(L\"x\")", &result);
	expect_text(&result, "", 0, 0);

	/* An argument that is no string literal is an error. */
	run_standard(PP_STD_C99, "_Pragma(x)", &result);
	CHECK_U64(result.errors, 1);
	expect_diagnostic(&result, "_Pragma");

	/* So is a missing closing parenthesis. */
	run_standard(PP_STD_C99, "_Pragma(\"x\"", &result);
	CHECK_U64(result.errors, 1);

	/* And a missing opening parenthesis. */
	run_standard(PP_STD_C99, "_Pragma \"x\"", &result);
	CHECK_U64(result.errors, 1);

	/* A text that ends inside the operator is an error whatever came before the end. */
	run_standard(PP_STD_C99, "_Pragma(", &result);
	CHECK_U64(result.errors, 1);
	run_standard(PP_STD_C99, "x _Pragma", &result);
	expect_text(&result, "x", 1, 0);

	/* In C90 the name is an ordinary identifier. */
	run_standard(PP_STD_C89, "_Pragma(\"x\")", &result);
	expect_text(&result, "_Pragma ( \"x\" )", 0, 0);
}

/* Checks c99 predefines. */
static void
test_c99_predefines(void)
{
	static const char *const never[] = {
		"__STDC_NO_COMPLEX__",
		"__STDC_NO_ATOMICS__",
		"__STDC_NO_THREADS__",
		"__STDC_NO_VLA__",
		"__STDC_IEC_559__",
		"__STDC_IEC_559_COMPLEX__",
		"__STDC_LIB_EXT1__",
		"__STDC_ANALYZABLE__",
		"__STDC_ISO_10646__",
		"__STDC_MB_MIGHT_NEQ_WC__"
	};
	struct run_result result;
	unsigned index;

	/* C99 names its edition and says it is hosted (C99 6.10.8). */
	run_standard(PP_STD_C99, "__STDC_VERSION__ __STDC_HOSTED__", &result);
	expect_text(&result, "199901L 1", 0, 0);

	/* The UTF macros belong to C17 only. */
	check_undefined(PP_STD_C99, "__STDC_UTF_16__");
	check_undefined(PP_STD_C99, "__STDC_UTF_32__");

	/* C17 has its own edition number and the two UTF macros (C17 6.10.8.1 and 6.10.8.2). */
	run_standard(PP_STD_C17, "__STDC_VERSION__ __STDC_HOSTED__ __STDC_UTF_16__ __STDC_UTF_32__", &result);
	expect_text(&result, "201710L 1 1 1", 0, 0);

	/* C90 has no edition macro, but says it is hosted like the later editions. */
	check_undefined(PP_STD_C89, "__STDC_VERSION__");
	run_standard(PP_STD_C89, "__STDC_HOSTED__", &result);
	expect_text(&result, "1", 0, 0);

	/* A freestanding implementation says it is not hosted, in C90 as in the later editions (C17 6.10.8.1p1). */
	{
		static const enum pp_standard editions[] = { PP_STD_C89, PP_STD_C99, PP_STD_C17, PP_STD_C23 };
		struct run_config config;

		for (index = 0; index < ZC_COUNTOF(editions); index++) {
			memset(&config, 0, sizeof(config));
			config.standard = editions[index];
			config.source = "__STDC_HOSTED__";
			config.freestanding = 1;
			run_text(&config, &result);
			expect_text(&result, "0", 0, 0);
		}
	}

	/* The macros that would deny a feature, or claim an annex, are never defined. */
	for (index = 0; index < ZC_COUNTOF(never); index++) {
		check_undefined(PP_STD_C89, never[index]);
		check_undefined(PP_STD_C99, never[index]);
		check_undefined(PP_STD_C17, never[index]);
	}
}

/* Checks c17 prefixes. */
static void
test_c17_prefixes(void)
{
	struct run_result result;

	/* C17 has three more prefixes for string literals (C17 6.4.5). */
	run_standard(PP_STD_C17, "u8\"a\" u\"a\" U\"a\"", &result);
	expect_text(&result, "u8\"a\" u\"a\" U\"a\"", 0, 0);
	CHECK_U64(result.count, 3);
	expect_kind(&result, 0, PP_TOKEN_STRING_LITERAL);
	expect_kind(&result, 1, PP_TOKEN_STRING_LITERAL);
	expect_kind(&result, 2, PP_TOKEN_STRING_LITERAL);

	/* And two for character constants (C17 6.4.4.4). */
	run_standard(PP_STD_C17, "u'a' U'a'", &result);
	expect_text(&result, "u'a' U'a'", 0, 0);
	CHECK_U64(result.count, 2);
	expect_kind(&result, 0, PP_TOKEN_CHAR_CONSTANT);
	expect_kind(&result, 1, PP_TOKEN_CHAR_CONSTANT);

	/* u8 has no character constants in C17: a name and a constant. */
	run_standard(PP_STD_C17, "u8'a'", &result);
	expect_text(&result, "u8 'a'", 0, 0);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);
	expect_kind(&result, 1, PP_TOKEN_CHAR_CONSTANT);

	/* C99 has none of them: a name and a literal. */
	run_standard(PP_STD_C99, "u\"a\"", &result);
	expect_text(&result, "u \"a\"", 0, 0);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);
	expect_kind(&result, 1, PP_TOKEN_STRING_LITERAL);
	run_standard(PP_STD_C99, "u8\"a\"", &result);
	expect_text(&result, "u8 \"a\"", 0, 0);

	/* L stays a prefix in every standard. */
	run_standard(PP_STD_C99, "L\"a\" L'a'", &result);
	expect_text(&result, "L\"a\" L'a'", 0, 0);
	CHECK_U64(result.count, 2);

	/* A name that only ends in u is not a prefix. */
	run_standard(PP_STD_C17, "menu\"a\"", &result);
	expect_text(&result, "menu \"a\"", 0, 0);
}

/* Checks pp numbers. */
static void
test_pp_numbers(void)
{
	struct run_result result;

	/* A sign follows e, E, p and P in a pp-number (C99 6.4.8). */
	run_standard(PP_STD_C99, "0x1p-2", &result);
	expect_text(&result, "0x1p-2", 0, 0);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_PP_NUMBER);
	run_standard(PP_STD_C99, "1e+5", &result);
	expect_text(&result, "1e+5", 0, 0);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C99, "0x1P+3f", &result);
	expect_text(&result, "0x1P+3f", 0, 0);
	CHECK_U64(result.count, 1);

	/* The form is all that counts for a pp-number: 1p-2 is one though it is no number. */
	run_standard(PP_STD_C99, "1p-2", &result);
	expect_text(&result, "1p-2", 0, 0);
	CHECK_U64(result.count, 1);

	/* A sign after any other letter ends the number. */
	run_standard(PP_STD_C99, "0x1a-2", &result);
	expect_text(&result, "0x1a - 2", 0, 0);

	/* A universal character name continues the number. */
	run_standard(PP_STD_C99, "1\\u00e9", &result);
	expect_text(&result, "1\\u00e9", 0, 0);
	CHECK_U64(result.count, 1);

	/* A backslash that does not begin a name ends the number, in every standard. */
	run_standard(PP_STD_C99, "1\\x41", &result);
	expect_text(&result, "1 \\ x41", 0, 0);
	run_standard(PP_STD_C89, "1\\u00e9", &result);
	expect_text(&result, "1 \\ u00e9", 0, 0);

	/* C90 has no p in its pp-numbers: the sign ends the number. */
	run_standard(PP_STD_C89, "0x1p-2", &result);
	expect_text(&result, "0x1p - 2", 0, 0);
	CHECK_U64(result.count, 3);

	/* A number followed by a minus sign written next to it would run together in C99 but not in C90, and the output keeps them apart only where they would. */
	run_output(PP_STD_C99, "#define f(x) x\nf(0x1p)f(-)\n", &result);
	expect_text(&result, "0x1p -\n", 0, 0);
	run_output(PP_STD_C89, "#define f(x) x\nf(0x1p)f(-)\n", &result);
	expect_text(&result, "0x1p-\n", 0, 0);
}

/* Checks va args misuse. */
static void
test_va_args_misuse(void)
{
	struct run_result result;
	struct run_config config;

	/* __VA_ARGS__ is no parameter name (C99 6.10.3 paragraph 5). */
	run_standard(PP_STD_C99, "#define f(__VA_ARGS__) x\n", &result);
	CHECK_U64(result.errors, 1);

	/* It may not appear in the replacement list of a macro without the dots. */
	run_standard(PP_STD_C99, "#define g(a) __VA_ARGS__\n", &result);
	CHECK_U64(result.errors, 1);
	run_standard(PP_STD_C99, "#define g2 __VA_ARGS__\n", &result);
	CHECK_U64(result.errors, 1);

	/* A macro with the dots may use it, even with no replacement list. */
	run_standard(PP_STD_C99, "#define h(a, ...) a\n", &result);
	CHECK_U64(result.errors, 0);
	run_standard(PP_STD_C99, "#define e(...)\ne(1)", &result);
	expect_text(&result, "", 0, 0);

	/* A definition that was refused leaves the name an ordinary identifier. */
	run_standard(PP_STD_C99, "#define g(a) __VA_ARGS__\ng(1)", &result);
	expect_text(&result, "g ( 1 )", 1, 0);

	/* Outside a macro it violates a constraint: a warning without -pedantic. */
	run_standard(PP_STD_C99, "int __VA_ARGS__;", &result);
	expect_text(&result, "int __VA_ARGS__ ;", 0, 1);
	expect_diagnostic(&result, "__VA_ARGS__");

	/* With -pedantic-errors it is an error. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.pedantic_errors = 1;
	config.source = "int __VA_ARGS__;";
	run_text(&config, &result);
	expect_text(&result, "int __VA_ARGS__ ;", 1, 0);

	/* In C90 it is an ordinary name. */
	run_standard(PP_STD_C89, "int __VA_ARGS__;", &result);
	expect_text(&result, "int __VA_ARGS__ ;", 0, 0);
	run_standard(PP_STD_C89, "#define g(a) __VA_ARGS__\n", &result);
	CHECK_U64(result.errors, 0);

	/* An object-like macro needs white space before its replacement list in C99 (6.10.3 paragraph 3). */
	run_standard(PP_STD_C99, "#define X+1\n", &result);
	CHECK_U64(result.warnings, 1);
	CHECK_U64(result.errors, 0);
	run_standard(PP_STD_C99, "#define X +1\n", &result);
	CHECK_U64(result.warnings, 0);
	run_standard(PP_STD_C99, "#define X\"a\"\n", &result);
	CHECK_U64(result.warnings, 1);
	run_standard(PP_STD_C99, "#define X\n", &result);
	CHECK_U64(result.warnings, 0);
	run_standard(PP_STD_C89, "#define X+1\n", &result);
	CHECK_U64(result.warnings, 0);

	/* A variadic macro and an ordinary one of the same name differ: a redefinition. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.pedantic_errors = 1;
	config.source = "#define k(...) a\n#define k(b) a\n";
	run_text(&config, &result);
	CHECK_U64(result.errors, 1);
	expect_diagnostic(&result, "redefined");

	/* The same variadic macro twice is no redefinition. */
	config.source = "#define k(...) a\n#define k(...) a\n";
	run_text(&config, &result);
	CHECK_U64(result.errors, 0);

	/* The dots must end the list. */
	run_standard(PP_STD_C99, "#define m(..., a) x\n", &result);
	CHECK_U64(result.errors, 1);

	/* A refused definition leaves the name ordinary, and the option that gave it is told so. */
	run_standard(PP_STD_C99, "#define m(..., a) x\nm(1, 2)", &result);
	expect_text(&result, "m ( 1 , 2 )", 1, 0);
	run_standard(PP_STD_C99, "#define n(...\nn(1)", &result);
	expect_text(&result, "n ( 1 )", 1, 0);
	CHECK_I64(define_option_status(PP_STD_C99, "m(..., a)=x"), -1);
	CHECK_I64(define_option_status(PP_STD_C99, "n(..."), -1);
	CHECK_I64(define_option_status(PP_STD_C99, "g(a)=__VA_ARGS__"), -1);
	CHECK_I64(define_option_status(PP_STD_C99, "f(__VA_ARGS__)=x"), -1);
	CHECK_I64(define_option_status(PP_STD_C99, "v(a, ...)=__VA_ARGS__"), 0);
	CHECK_I64(define_option_status(PP_STD_C89, "g(a)=__VA_ARGS__"), 0);

	/* A call that lacks more than the dots is a count error only: no missing-dots warning and no argument added for it. */
	run_standard(PP_STD_C99, "#define q(a, b, ...) a\nq(1)", &result);
	CHECK_U64(result.errors, 1);
	CHECK_U64(result.warnings, 0);
	expect_diagnostic(&result, "takes 3 arguments, but 1 were given");
}

/* Checks c99 macro examples. */
static void
test_c99_macro_examples(void)
{
	struct run_result result;
	struct run_config config;

	/*
	 * EXAMPLE 5 of C99 6.10.3.5: empty arguments next to ## give placemarkers.
	 * The standard prints int j[] = { 123, 45, 67, 89, 10, 11, 12, }; and
	 * the last call, with three empty arguments, adds nothing.
	 */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.pedantic = 1;
	config.source =
	    "#define t(x,y,z) x ## y ## z\n"
	    "int j[] = { t(1,2,3), t(,4,5), t(6,,7), t(8,9,),\n"
	    " t(10,,), t(,11,), t(,,12), t(,,) };\n";
	run_text(&config, &result);
	expect_text(&result, "int j [ ] = { 123 , 45 , 67 , 89 , 10 , 11 , 12 , } ;", 0, 0);

	/* EXAMPLE 7 of C99 6.10.3.5: variadic macros and the # operator. */
	run_standard(PP_STD_C99,
	    "#define debug(...) fprintf(stderr, __VA_ARGS__)\n"
	    "#define showlist(...) puts(#__VA_ARGS__)\n"
	    "#define report(test, ...) ((test)?puts(#test):\\\n"
	    " printf(__VA_ARGS__))\n"
	    "debug(\"Flag\");\n"
	    "debug(\"X = %d\\n\", x);\n"
	    "showlist(The first, second, and third items.);\n"
	    "report(x>y, \"x is %d but y is %d\", x, y);\n",
	    &result);
	expect_text(&result,
	    "fprintf ( stderr , \"Flag\" ) ; "
	    "fprintf ( stderr , \"X = %d\\n\" , x ) ; "
	    "puts ( \"The first, second, and third items.\" ) ; "
	    "( ( x > y ) ? puts ( \"x>y\" ) : printf ( \"x is %d but y is %d\" , x , y ) ) ;",
	    0, 0);
}

/* Checks digraph directives. */
static void
test_digraph_directives(void)
{
	struct run_result result;

	/* %: begins a directive at the start of a line (C99 6.4.6 paragraph 3). */
	run_standard(PP_STD_C99, "%:define X 1\nX", &result);
	expect_text(&result, "1", 0, 0);

	/* As # in a replacement list it makes a string. */
	run_standard(PP_STD_C99, "#define s(x) %:x\ns(a)", &result);
	expect_text(&result, "\"a\"", 0, 0);

	/* As ## it pastes. */
	run_standard(PP_STD_C99, "#define p(x,y) x %:%: y\np(a,b)", &result);
	expect_text(&result, "ab", 0, 0);

	/* The string keeps the digraph's own spelling of its argument. */
	run_standard(PP_STD_C99, "#define q(x) #x\nq(<:)", &result);
	expect_text(&result, "\"<:\"", 0, 0);

	/* The directives that end a skipped group may be written with it too. */
	run_standard(PP_STD_C99, "%:if 0\nno\n%:else\nyes\n%:endif\n", &result);
	expect_text(&result, "yes", 0, 0);

	/* A line in a skipped group that merely starts with a percent sign is no directive, and neither is the digraph in C90. */
	run_standard(PP_STD_C99, "#if 0\n%endif\nX\n#endif\n", &result);
	expect_text(&result, "", 0, 0);
	run_standard(PP_STD_C89, "#if 0\n%:endif\nX\n#endif\n", &result);
	expect_text(&result, "", 0, 0);

	/* A digraph that is not at the start of a line is an ordinary token. */
	run_standard(PP_STD_C99, "a %: b", &result);
	expect_text(&result, "a %: b", 0, 0);
}

/* Checks line limit. */
static void
test_line_limit(void)
{
	struct run_result result;
	struct run_config config;

	/* C99 allows line numbers up to 2147483647 (6.10.4 paragraph 3), so 40000 is no cause for a warning. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.pedantic = 1;
	config.source = "#line 40000\nx";
	run_text(&config, &result);
	expect_text(&result, "x", 0, 0);
	config.source = "#line 2147483647\nx";
	run_text(&config, &result);
	expect_text(&result, "x", 0, 0);

	/* One more is a warning under -pedantic and an error under -pedantic-errors. */
	config.source = "#line 2147483648\nx";
	run_text(&config, &result);
	expect_text(&result, "x", 0, 1);
	config.pedantic_errors = 1;
	run_text(&config, &result);
	CHECK_U64(result.errors, 1);
	config.pedantic_errors = 0;

	/* C90 allows only 32767, and says so under -pedantic. */
	config.standard = PP_STD_C89;
	config.source = "#line 40000\nx";
	run_text(&config, &result);
	expect_text(&result, "x", 0, 1);
	config.source = "#line 32767\nx";
	run_text(&config, &result);
	expect_text(&result, "x", 0, 0);
	config.source = "#line 32768\nx";
	run_text(&config, &result);
	expect_text(&result, "x", 0, 1);
}

/* Checks pragma operator output. */
static void
test_pragma_operator_output(void)
{
	struct run_result result;
	struct run_config config;
	struct pp_token token;
	char spelling[64];

	/* The operator becomes a #pragma line of its own in the preprocessed text (C99 6.10.9). */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.write_text = 1;
	config.source = "a _Pragma(\"foo bar\") b\n";
	run_text(&config, &result);
	expect_text(&result, "a\n#pragma foo bar\nb\n", 0, 0);

	/* The example of 6.10.9: the string made by # is destringized, so \" and \\ lose their backslash. */
	config.source =
	    "#define P(x) _Pragma(#x)\n"
	    "P(listing on \"..\\\\listing.dir\")\n";
	run_text(&config, &result);
	expect_text(&result, "#pragma listing on \"..\\\\listing.dir\"\n", 0, 0);

	/* The escapes the string literal added are taken out again: \" is a quote and \\ a backslash (C99 6.10.9). */
	config.source = "_Pragma(\"a \\\"b\\\" \\\\ c\")\n";
	run_text(&config, &result);
	expect_text(&result, "#pragma a \"b\" \\ c\n", 0, 0);

	/* A text that does not read as tokens keeps the tokens before the fault, quietly: here the quote opens a string that never ends. */
	config.source = "_Pragma(\"a \\\"b\")\n";
	run_text(&config, &result);
	expect_text(&result, "#pragma a\n", 0, 0);

	/* An empty string is a pragma with nothing after the word. */
	config.source = "a _Pragma(\"\") b\n";
	run_text(&config, &result);
	expect_text(&result, "a\n#pragma\nb\n", 0, 0);

	/* The pragma stands on a line of its own; the blank line before it is not kept, as the text keeps no line numbers. */
	config.source = "a\n\n_Pragma(\"x\")\nb\n";
	run_text(&config, &result);
	expect_text(&result, "a\n#pragma x\nb\n", 0, 0);

	/* The kept pragma is one token of its own: a line start, of the include depth it was written at. */
	probe_pragma_token("a _Pragma(\"foo bar\") b\n", NULL, &token, spelling, sizeof(spelling));
	CHECK_STR(spelling, "#pragma foo bar");
	CHECK_I64(token.kind, PP_TOKEN_OTHER);
	CHECK_U64(token.flags & PP_TOKEN_LINE_START, PP_TOKEN_LINE_START);
	CHECK_U64(token.depth, 0);
	CHECK_U64(token.loc.line, 1);
	tree_setup();
	probe_pragma_token("#include \"plain.h\"\n", tree_root, &token, spelling, sizeof(spelling));
	CHECK_STR(spelling, "#pragma foo");
	CHECK_U64(token.depth, 1);

	/* C17 drops the u8 prefix of the string. */
	config.standard = PP_STD_C17;
	config.source = "_Pragma(u8\"x y\")\n";
	run_text(&config, &result);
	expect_text(&result, "#pragma x y\n", 0, 0);
}

/* Checks that the compiler names itself and its version in every standard. */
static void
test_compiler_predefines(void)
{
	static const enum pp_standard standards[] = { PP_STD_C89, PP_STD_C99, PP_STD_C11, PP_STD_C17, PP_STD_C23 };
	struct run_result result;
	size_t index;

	/* The headers and CMake tell this compiler by the macros in every standard. */
	for (index = 0; index < sizeof(standards) / sizeof(standards[0]); index++) {
		run_standard(standards[index], "__ZCC__", &result);
		expect_text(&result, "1", 0, 0);

		/* The two numbers are the ones --version prints. */
		run_standard(standards[index], "__ZCC_MAJOR__ __ZCC_MINOR__", &result);
		expect_text(&result, ZC_DIGITS(ZC_VERSION_MAJOR) " " ZC_DIGITS(ZC_VERSION_MINOR), 0, 0);
	}

	/* The compiler is neither GCC nor clang. */
	run_standard(PP_STD_C17, "__GNUC__ __clang__", &result);
	expect_text(&result, "__GNUC__ __clang__", 0, 0);
}

/* Checks that -pedantic reports a long long constant in #if only in C90. */
static void
test_long_long_in_if(void)
{
	static const enum pp_standard standards[] = { PP_STD_C99, PP_STD_C11, PP_STD_C17, PP_STD_C23 };
	struct run_result result;
	struct run_config config;
	unsigned index;

	/* long long is in the standard from C99 on: no warning, and no error with -pedantic-errors. */
	for (index = 0; index < sizeof(standards) / sizeof(standards[0]); index++) {
		memset(&config, 0, sizeof(config));
		config.standard = standards[index];
		config.pedantic = 1;
		config.source = "#if 1LL == 1 && 1ULL == 1 && 1llu == 1\nT\n#else\nF\n#endif\n";
		run_text(&config, &result);
		expect_text(&result, "T", 0, 0);
		config.pedantic_errors = 1;
		run_text(&config, &result);
		expect_text(&result, "T", 0, 0);
	}

	/* C90 has no long long: -pedantic warns, once for each constant, and -pedantic-errors makes it an error. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C89;
	config.pedantic = 1;
	config.source = "#if 1LL == 1\nT\n#else\nF\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "T", 0, 1);
	config.pedantic_errors = 1;
	run_text(&config, &result);
	CHECK_U64(result.errors, 1);

	/* Without -pedantic C90 says nothing. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C89;
	config.source = "#if 1LL == 1\nT\n#else\nF\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "T", 0, 0);
}

/*
 * Checks that _Pragma operators nested far past the limit stop the run with an
 * error and do not exhaust the stack, and that the nesting the limit allows is
 * not refused by it.
 */
static void
test_pragma_operator_nesting(void)
{
	struct run_result result;
	struct zc_buf source;
	unsigned long index;
	unsigned long depth;
	static const unsigned long depths[] = { 255, 300, 100000 };
	unsigned which;

	for (which = 0; which < sizeof(depths) / sizeof(depths[0]); which++) {
		depth = depths[which];
		zc_buf_init(&source);
		for (index = 0; index < depth; index++)
			zc_buf_puts(&source, "_Pragma(");

		zc_buf_puts(&source, "\"once\"");
		for (index = 0; index < depth; index++)
			zc_buf_putc(&source, ')');

		zc_buf_putc(&source, 0);
		run_standard(PP_STD_C99, (const char *)source.data, &result);
		zc_buf_free(&source);

		/* The run ends, and the error says the nesting is too deep once the limit is passed. */
		CHECK_I64(result.finished, 1);
		CHECK(result.errors >= 1);
		if (depth > 256)
			expect_diagnostic(&result, "_Pragma nested more than 256 deep");
		else
			CHECK(strstr(result.first_diagnostic, "nested more than") == NULL);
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
	test_line_comments();
	test_line_comments_c90();
	test_digraphs();
	test_ucn();
	test_variadic_macros();
	test_named_variadic();
	test_pragma_operator();
	test_c99_predefines();
	test_c17_prefixes();
	test_pp_numbers();
	test_va_args_misuse();
	test_c99_macro_examples();
	test_digraph_directives();
	test_line_limit();
	test_pragma_operator_output();
	test_compiler_predefines();
	test_pragma_operator_nesting();
	test_long_long_in_if();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_c99");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
