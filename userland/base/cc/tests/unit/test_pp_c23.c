/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C23 preprocessor features: #elifdef, #elifndef,
 * #warning, __has_include, __has_c_attribute, true and false in #if,
 * binary constants, digit separators, bit-precise suffixes, u8 character
 * constants, ::, UTF-8 identifiers and the predefined macros ([C23]
 * 6.4, 6.10).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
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
 * The most tokens one run records, the longest text and diagnostic a result
 * keeps, the longest path of the header tree, and the most tokens one run
 * reads before it is judged not to end.
 */
#define RUN_TOKENS_MAX	64
#define RUN_TEXT_MAX	8192
#define RUN_DIAG_MAX	2048
#define PATH_MAX_TEST	512
#define RUN_GUARD	20000

/*
 * What one run is told: the standard, the text, the directory that holds
 * the main file and is searched for <...> headers (include_directory, when
 * set, is searched in its place), and the switches of the
 * preprocessor; write_text asks for the -E output instead of the tokens.
 */
struct run_config {
	enum pp_standard standard;
	const char *source;
	const char *directory;
	const char *include_directory;
	int pedantic;
	int pedantic_errors;
	int write_text;
};

/*
 * What one run produced: the kinds of the tokens it returned, their
 * spellings joined by one space (or the -E output), the counts of errors and
 * warnings, the text of the diagnostics and the number of headers the run
 * listed as dependencies.
 */
struct run_result {
	enum pp_token_kind kinds[RUN_TOKENS_MAX];
	unsigned count;
	char text[RUN_TEXT_MAX];
	char diagnostics[RUN_DIAG_MAX];
	unsigned long errors;
	unsigned long warnings;
	unsigned long dependencies;
	int finished;
};

/*
 * The directory the header tests write their files under: the temporary
 * directory and a private name made once by the test that needs it.
 */
static char tree_root[PATH_MAX_TEST];

static void run_text(const struct run_config *config, struct run_result *result);
static void run_standard(enum pp_standard standard, const char *source, struct run_result *result);
static void run_pedantic(enum pp_standard standard, const char *source, struct run_result *result);
static void run_output(enum pp_standard standard, const char *source, struct run_result *result);
static void expect_text(const struct run_result *result, const char *expected, unsigned long errors, unsigned long warnings);
static void expect_kind(const struct run_result *result, unsigned index, enum pp_token_kind expected);
static void expect_standard(enum pp_standard standard, const char *source, const char *expected, unsigned long errors, unsigned long warnings);
static void expect_if(enum pp_standard standard, const char *condition, int expected_true);
static void expect_if_error(enum pp_standard standard, const char *condition);
static void check_undefined(enum pp_standard standard, const char *name);
static void check_attribute(enum pp_standard standard, const char *attribute, int supported);
static void tree_path(char *out, size_t size, const char *relative);
static void tree_make_dir(const char *relative);
static void tree_write(const char *relative, const char *contents);
static void tree_setup(void);
static void test_elifdef(void);
static void test_warning_directive(void);
static void test_has_include(void);
static void test_has_c_attribute(void);
static void test_has_builtin(void);
static void test_has_operators_in_text(void);
static void test_has_attribute(void);
static void test_has_feature(void);
static void test_if_true_false(void);
static void test_binary_constants(void);
static void test_digit_separators(void);
static void test_bitint_suffix_in_if(void);
static void test_u8_char_prefix(void);
static void test_char_prefixes_in_if(void);
static void test_coloncolon(void);
static void test_utf8_identifiers(void);
static void test_c23_predefines(void);
static void test_has_operators_in_ifdef(void);
static void test_separator_output(void);
static void test_c23_regression(void);
static void test_line_limit_c23(void);
static void test_operand_edges(void);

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
	const struct zc_vec *dependencies;
	const char **slot;
	char name[PATH_MAX_TEST];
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
	strcpy(name, "t.c");
	if (config->directory != NULL) {
		slot = zc_vec_push(&options.include_dirs);
		*slot = config->directory;
		if (config->include_directory != NULL)
			*slot = config->include_directory;
		CHECK(strlen(config->directory) + 8 < sizeof(name));
		strcpy(name, config->directory);
		strcat(name, "/main.c");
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
	pp = pp_open_memory(&options, name, text, length, &diag);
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

	/* Counts the headers the run listed as dependencies. */
	if (pp != NULL) {
		dependencies = pp_dependencies(pp);
		result->dependencies = dependencies->count;
	}

	/* Records the counts and what the diagnostics wrote. */
	result->errors = diag.error_count;
	result->warnings = diag.warning_count;
	fflush(stream);
	rewind(stream);
	read_count = fread(result->diagnostics, 1, sizeof(result->diagnostics) - 1, stream);
	result->diagnostics[read_count] = '\0';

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
 * Runs a text under a standard with -pedantic.
 */
static void
run_pedantic(
	enum pp_standard standard,
	const char *source,
	struct run_result *result)
{
	struct run_config config;

	/* Zero is the default of every other switch. */
	memset(&config, 0, sizeof(config));
	config.standard = standard;
	config.source = source;
	config.pedantic = 1;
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
	/* A mismatch prints what the run said, to tell which expectation it was. */
	if (strcmp(result->text, expected) != 0 || result->errors != errors || result->warnings != warnings)
		printf("diagnostics:\n%s", result->diagnostics);

	/* The run must have come to its end, and said what the rules give. */
	CHECK_I64(result->finished, 1);
	CHECK_STR(result->text, expected);
	CHECK_U64(result->errors, errors);
	CHECK_U64(result->warnings, warnings);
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
 * Runs a text under a standard and checks its text and its counts.
 */
static void
expect_standard(
	enum pp_standard standard,
	const char *source,
	const char *expected,
	unsigned long errors,
	unsigned long warnings)
{
	struct run_result result;

	/* Runs and compares. */
	run_standard(standard, source, &result);
	expect_text(&result, expected, errors, warnings);
}

/*
 * Checks that a #if condition is true or false under a standard, with no diagnostic.
 */
static void
expect_if(
	enum pp_standard standard,
	const char *condition,
	int expected_true)
{
	struct run_result result;
	char source[512];

	/* Writes a text that shows T for a true condition and F for a false one. */
	CHECK(strlen(condition) + 40 < sizeof(source));
	sprintf(source, "#if %s\nT\n#else\nF\n#endif\n", condition);

	/* Runs it and expects the one letter. */
	run_standard(standard, source, &result);
	if (strcmp(result.text, expected_true != 0 ? "T" : "F") != 0)
		printf("condition: %s\ndiagnostics:\n%s", condition, result.diagnostics);
	expect_text(&result, expected_true != 0 ? "T" : "F", 0, 0);
}

/*
 * Checks that a #if condition is one error under a standard, and takes no group.
 */
static void
expect_if_error(
	enum pp_standard standard,
	const char *condition)
{
	struct run_result result;
	char source[512];

	/* Writes the same text; an error leaves the group not taken, so F is shown. */
	CHECK(strlen(condition) + 40 < sizeof(source));
	sprintf(source, "#if %s\nT\n#else\nF\n#endif\n", condition);

	/* Runs it and expects one error. */
	run_standard(standard, source, &result);
	if (result.errors != 1)
		printf("condition: %s\ndiagnostics:\n%s", condition, result.diagnostics);
	CHECK_I64(result.finished, 1);
	CHECK_U64(result.errors, 1);
	CHECK_STR(result.text, "F");
}

/*
 * Checks that a macro name is not defined under a standard: an #ifdef on it is false.
 */
static void
check_undefined(
	enum pp_standard standard,
	const char *name)
{
	char source[256];

	/* Writes a text that shows BAD only when the name is defined. */
	CHECK(strlen(name) + 40 < sizeof(source));
	sprintf(source, "#ifdef %s\nBAD\n#endif\nGOOD\n", name);

	/* Runs it and expects only GOOD. */
	expect_standard(standard, source, "GOOD", 0, 0);
}

/*
 * Checks the value of __has_c_attribute for the operand text: nonzero or 0.
 */
static void
check_attribute(
	enum pp_standard standard,
	const char *attribute,
	int supported)
{
	char condition[256];

	/* The value of a supported attribute is 202311L; every other one is 0. */
	CHECK(strlen(attribute) + 64 < sizeof(condition));
	if (supported != 0)
		sprintf(condition, "__has_c_attribute(%s) == 202311L", attribute);
	else
		sprintf(condition, "__has_c_attribute(%s) == 0", attribute);
	expect_if(standard, condition, 1);
}

/*
 * Makes the path of a file or directory of the header tests' tree.
 */
static void
tree_path(
	char *out,
	size_t size,
	const char *relative)
{
	size_t root_length;
	size_t relative_length;

	/* The path is the root, a slash and the relative name. */
	root_length = strlen(tree_root);
	relative_length = strlen(relative);
	CHECK(root_length + relative_length + 2 < size);
	memcpy(out, tree_root, root_length);
	out[root_length] = '/';
	memcpy(out + root_length + 1, relative, relative_length + 1);
}

/*
 * Makes a directory of the tree (one level).
 */
static void
tree_make_dir(
	const char *relative)
{
	char path[PATH_MAX_TEST];
	int status;

	/* The directory is new, since the root is private to this run. */
	tree_path(path, sizeof(path), relative);
	status = mkdir(path, 0777);
	CHECK_I64(status, 0);
}

/*
 * Writes a file of the tree with the given contents.
 */
static void
tree_write(
	const char *relative,
	const char *contents)
{
	char path[PATH_MAX_TEST];
	int error;

	/* Writes the whole file at once. */
	tree_path(path, sizeof(path), relative);
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);
}

/*
 * Makes the tree of headers the __has_include tests use, under the temporary directory.
 *
 *   a.h        next to main.c and in the search path
 *   errno.h    a header whose name is also a macro of the test
 *   sub/       a directory, for the name "sub" and for sub/../a.h, and sub/s.h
 *   a b.h      a header whose name has a space in it
 *   z          a file whose name has no dot, one character long
 *   g.h, n.h   headers that look like guarded ones but have an #elifdef or #elifndef
 */
static void
tree_setup(void)
{
	const char *temporary;
	size_t length;

	/* The root is a private one, made afresh in the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	CHECK(length + 40 < sizeof(tree_root));
	strcpy(tree_root, temporary);
	strcpy(tree_root + length, "/zcc-test-pp-c23-XXXXXX");
	CHECK(mkdtemp(tree_root) != NULL);

	/* The directory and the two headers. */
	tree_make_dir("sub");
	tree_write("a.h", "A\n");
	tree_write("errno.h", "E\n");
	tree_write("a b.h", "AB\n");
	tree_write("z", "Z\n");
	tree_write("sub/s.h", "S\n");
	tree_write("g.h", "#ifndef G\n#define G\nfirst\n#elifdef Q\nsecond\n#endif\n");
	tree_write("n.h", "#ifndef N\n#define N\nfirst\n#elifndef Q\nsecond\n#endif\n");
}

/* Checks #elifdef and #elifndef. */
static void
test_elifdef(void)
{
	struct run_result result;

	/* An #elifdef is an #elif defined: a defined name takes the group. */
	expect_standard(PP_STD_C23, "#define A\n#if 0\n#elifdef A\nx\n#endif\n", "x", 0, 0);

	/* An #elifndef is an #elif !defined: an undefined name takes the group. */
	expect_standard(PP_STD_C23, "#ifdef B\ny\n#elifndef B\nz\n#endif\n", "z", 0, 0);
	expect_standard(PP_STD_C23, "#define A\n#if 0\n#elifndef A\nn\n#else\ne\n#endif\n", "e", 0, 0);

	/* A name that is not defined leaves the group skipped, and the next one is tried. */
	expect_standard(PP_STD_C23, "#if 0\n#elifdef A\nq\n#elifndef A\nr\n#endif\n", "r", 0, 0);

	/* Once a group was taken, the later #elifdef is not looked at. */
	expect_standard(PP_STD_C23, "#define A\n#if 1\np\n#elifdef A\nq\n#else\nr\n#endif\n", "p", 0, 0);
	expect_standard(PP_STD_C23, "#define A\n#if 0\n#elifdef A\nq\n#elif 1\nr\n#endif\n", "q", 0, 0);

	/* A group in a skipped group is counted and never taken. */
	expect_standard(PP_STD_C23, "#define A\n#if 0\nno\n#if 0\n#elifdef A\nno2\n#endif\n#endif\nafter\n", "after", 0, 0);
	expect_standard(PP_STD_C23, "#define A\n#if 0\n#if 1\n#elifdef A\nno\n#endif\n#endif\nok\n", "ok", 0, 0);
	expect_standard(PP_STD_C23, "#define A\n#if 0\n#if 0\n#elifndef B\nno\n#endif\n#endif\nok\n", "ok", 0, 0);

	/* After an #else, an #elifdef is an error and the group goes on. */
	expect_standard(PP_STD_C23, "#if 0\n#else\ne\n#elifdef A\nf\n#endif\n", "e f", 1, 0);
	expect_standard(PP_STD_C23, "#if 0\n#else\ne\n#elifndef A\nf\n#endif\n", "e f", 1, 0);

	/* Without an #if it is an error. */
	expect_standard(PP_STD_C23, "#elifdef A\n", "", 1, 0);

	/* A missing name is an error, a name that is no identifier too, and the group is not taken. */
	expect_standard(PP_STD_C23, "#if 0\n#elifdef\nx\n#endif\n", "", 1, 0);
	expect_standard(PP_STD_C23, "#if 0\n#elifdef 3\nx\n#endif\n", "", 1, 0);

	/* A token after the name is a warning, and the test still counts. */
	expect_standard(PP_STD_C23, "#define A\n#if 0\n#elifdef A junk\nx\n#endif\n", "x", 0, 1);

	/* A skipped #elifdef does not read its name, so it cannot be an error. */
	expect_standard(PP_STD_C23, "#if 1\np\n#elifdef\nq\n#endif\n", "p", 0, 0);

	/* The test sees the macros defined in the group before it. */
	expect_standard(PP_STD_C23, "#if 0\n#else\n#define Z\n#endif\n#if 0\n#elifdef Z\nzz\n#endif\n", "zz", 0, 0);

	/* Before C23 the directives are not known: in a skipped group they are ignored. */
	expect_standard(PP_STD_C17, "#if 0\n#elifdef A\nw\n#endif\nafter\n", "after", 0, 0);
	expect_standard(PP_STD_C99, "#define A\n#if 0\n#elifdef A\nw\n#endif\nafter\n", "after", 0, 0);
	expect_standard(PP_STD_C17, "#define A\n#if 0\n#elifndef B\nw\n#endif\nafter\n", "after", 0, 0);

	/* And in a group that is read they are an unknown directive. */
	run_standard(PP_STD_C17, "#if 1\n#elifdef A\n#endif\n", &result);
	expect_text(&result, "", 1, 0);
	CHECK(strstr(result.diagnostics, "invalid preprocessing directive #elifdef") != NULL);
	run_standard(PP_STD_C11, "#if 1\n#elifndef A\n#endif\n", &result);
	expect_text(&result, "", 1, 0);
}

/* Checks #warning. */
static void
test_warning_directive(void)
{
	struct run_result result;
	struct run_config config;

	/* The warning carries the text of the line and the translation goes on. */
	run_standard(PP_STD_C23, "#warning hello world\nafter\n", &result);
	expect_text(&result, "after", 0, 1);
	CHECK(strstr(result.diagnostics, "hello world") != NULL);

	/* With -pedantic there is nothing more to say in C23. */
	run_pedantic(PP_STD_C23, "#warning hello world\nafter\n", &result);
	expect_text(&result, "after", 0, 1);

	/* Before C23 the directive is accepted, and -pedantic adds a warning that it is a C23 feature. */
	run_standard(PP_STD_C17, "#warning hello\nafter\n", &result);
	expect_text(&result, "after", 0, 1);
	run_pedantic(PP_STD_C17, "#warning hello\nafter\n", &result);
	expect_text(&result, "after", 0, 2);
	CHECK(strstr(result.diagnostics, "#warning is a C23 feature") != NULL);
	run_pedantic(PP_STD_C89, "#warning hello\nafter\n", &result);
	expect_text(&result, "after", 0, 2);

	/* With -pedantic-errors the feature warning is an error. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C17;
	config.pedantic = 1;
	config.pedantic_errors = 1;
	config.source = "#warning hello\nafter\n";
	run_text(&config, &result);
	expect_text(&result, "after", 1, 1);

	/* A line with no text is a warning too. */
	expect_standard(PP_STD_C23, "#warning\nz\n", "z", 0, 1);

	/* The text may hold quotes and other tokens a program would not lex alone; macros are not expanded. */
	run_standard(PP_STD_C23, "#define X 1\n#warning X is not 2\nz\n", &result);
	expect_text(&result, "z", 0, 1);
	CHECK(strstr(result.diagnostics, "X is not 2") != NULL);

	/* A skipped group does not carry the directive out. */
	expect_standard(PP_STD_C23, "#if 0\n#warning no\n#endif\nz\n", "z", 0, 0);
}

/* Checks __has_include. */
static void
test_has_include(void)
{
	struct run_result result;
	struct run_config config;
	char directory[PATH_MAX_TEST];

	/* Writes the headers under a private directory and searches it. */
	tree_setup();
	strcpy(directory, tree_root);
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C23;
	config.directory = directory;

	/* A header that exists gives 1, in both forms of the name. */
	config.source = "#if __has_include(\"a.h\")\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#if __has_include(<a.h>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);

	/* A header that does not exist gives 0. */
	config.source = "#if __has_include(<no_such.h>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 0, 0);
	config.source = "#if __has_include(\"no_such.h\")\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 0, 0);

	/* A directory is not a header. */
	config.source = "#if __has_include(\"sub\")\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 0, 0);

	/* The second form: a macro that stands for a header name. */
	config.source = "#define H \"a.h\"\n#if __has_include(H)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#define H <a.h>\n#if __has_include(H)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#define H \"nope.h\"\n#if __has_include(H)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 0, 0);

	/* The operator is a defined name. */
	config.source = "#ifdef __has_include\nyes\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);

	/* The name of a header is read as a header name, so a macro of the same name is not expanded. */
	config.source = "#define errno X\n#if __has_include(<errno.h>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#define a X\n#define h Y\n#if __has_include(<a.h>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);

	/* The search is the one of #include: a path with .. is followed. */
	config.source = "#if __has_include(<sub/../a.h>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#if __has_include(\"sub/../a.h\")\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);

	/* The operator is an expression: it combines with the others. */
	config.source = "#if __has_include(\"a.h\") && !__has_include(<no_such.h>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);

	/* In an #elif it works the same. */
	config.source = "#if 0\n#elif __has_include(\"a.h\")\nyes\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);

	/* Looking for a header lists no dependency. */
	config.source = "#if __has_include(\"a.h\")\nyes\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	CHECK_U64(result.dependencies, 0);

	/* The value is the same in the earlier standards, where the operator is an extension. */
	config.standard = PP_STD_C89;
	config.source = "#if __has_include(<a.h>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.standard = PP_STD_C17;
	config.source = "#if __has_include(\"a.h\")\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.standard = PP_STD_C23;

	/* Malformed uses are one error each. */
	expect_if_error(PP_STD_C23, "__has_include");
	expect_if_error(PP_STD_C23, "__has_include()");
	expect_if_error(PP_STD_C23, "__has_include(<a.h)");
	expect_if_error(PP_STD_C23, "__has_include(1)");
	expect_if_error(PP_STD_C23, "__has_include(\"a.h\" junk)");
	expect_if_error(PP_STD_C23, "__has_include(\"a.h\"");
}

/* Checks __has_c_attribute. */
static void
test_has_c_attribute(void)
{
	/* Every standard attribute gives 202311L, in either spelling. */
	check_attribute(PP_STD_C23, "nodiscard", 1);
	check_attribute(PP_STD_C23, "deprecated", 1);
	check_attribute(PP_STD_C23, "fallthrough", 1);
	check_attribute(PP_STD_C23, "maybe_unused", 1);
	check_attribute(PP_STD_C23, "noreturn", 1);
	check_attribute(PP_STD_C23, "_Noreturn", 1);
	check_attribute(PP_STD_C23, "unsequenced", 1);
	check_attribute(PP_STD_C23, "reproducible", 1);
	check_attribute(PP_STD_C23, "__nodiscard__", 1);
	check_attribute(PP_STD_C23, "__deprecated__", 1);
	check_attribute(PP_STD_C23, "__fallthrough__", 1);
	check_attribute(PP_STD_C23, "__maybe_unused__", 1);
	check_attribute(PP_STD_C23, "__noreturn__", 1);
	check_attribute(PP_STD_C23, "__unsequenced__", 1);
	check_attribute(PP_STD_C23, "__reproducible__", 1);

	/* An attribute with a prefix is a vendor attribute, which is not supported. */
	check_attribute(PP_STD_C23, "vendor::x", 0);
	check_attribute(PP_STD_C23, "gnu::nodiscard", 0);

	/* Other names are not attributes of the implementation; neither is a name that only starts or ends alike. */
	check_attribute(PP_STD_C23, "unknown", 0);
	check_attribute(PP_STD_C23, "nodiscar", 0);
	check_attribute(PP_STD_C23, "nodiscardx", 0);
	check_attribute(PP_STD_C23, "__nodiscard", 0);
	check_attribute(PP_STD_C23, "nodiscard__", 0);
	check_attribute(PP_STD_C23, "____", 0);
	check_attribute(PP_STD_C23, "__a__", 0);
	check_attribute(PP_STD_C23, "Nodiscard", 0);

	/* The value is a number that can be used where a number is: it is not 0 and it is not 1. */
	expect_if(PP_STD_C23, "__has_c_attribute(nodiscard) > 1", 1);
	expect_if(PP_STD_C23, "__has_c_attribute(nodiscard) && __has_c_attribute(deprecated)", 1);
	expect_if(PP_STD_C23, "!__has_c_attribute(unknown)", 1);

	/* Before C23 no attribute is supported, in any spelling, and the operator is accepted. */
	check_attribute(PP_STD_C17, "nodiscard", 0);
	check_attribute(PP_STD_C17, "__nodiscard__", 0);
	check_attribute(PP_STD_C17, "vendor::x", 0);
	check_attribute(PP_STD_C11, "deprecated", 0);
	check_attribute(PP_STD_C99, "fallthrough", 0);
	check_attribute(PP_STD_C89, "noreturn", 0);

	/* An operator that a macro expands to is replaced too, with its value. */
	expect_standard(PP_STD_C23, "#define HCA(a) __has_c_attribute(a)\n#if HCA(nodiscard) > 1 && HCA(gnu::nodiscard) == 0\nT\n#else\nF\n#endif\n", "T", 0, 0);

	/* An operand that is not an attribute token is an error. */
	expect_if_error(PP_STD_C23, "__has_c_attribute");
	expect_if_error(PP_STD_C23, "__has_c_attribute()");
	expect_if_error(PP_STD_C23, "__has_c_attribute(1)");
	expect_if_error(PP_STD_C23, "__has_c_attribute(a b)");
	expect_if_error(PP_STD_C23, "__has_c_attribute(a::)");
	expect_if_error(PP_STD_C23, "__has_c_attribute(a::b::c)");
	expect_if_error(PP_STD_C23, "__has_c_attribute(nodiscard");
}

/* Checks __has_builtin. */
static void
test_has_builtin(void)
{
	/* Builtin functions and the keywords that are used like functions give 1. */
	expect_if(PP_STD_C23, "__has_builtin(__builtin_constant_p)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__atomic_load_n)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__sync_synchronize)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_offsetof)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_va_arg)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_trap)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_return_address)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_clz)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_memcpy)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_sqrtl)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_isnan)", 1);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_types_compatible_p)", 1);

	/* Other names, including the type __builtin_va_list, give 0. */
	expect_if(PP_STD_C23, "__has_builtin(__builtin_nope)", 0);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_sqrtx)", 0);
	expect_if(PP_STD_C23, "__has_builtin(__builtin_va_list)", 0);
	expect_if(PP_STD_C23, "__has_builtin(foo)", 0);

	/* The operator counts as a defined name and can be guarded. */
	expect_if(PP_STD_C23, "defined(__has_builtin) && __has_builtin(__builtin_expect)", 1);

	/* It is known in every edition. */
	expect_if(PP_STD_C89, "__has_builtin(__builtin_expect)", 1);
	expect_if(PP_STD_C17, "__has_builtin(__builtin_expect)", 1);

	/* The operand is one name that is not expanded. */
	expect_standard(PP_STD_C23, "#define B __builtin_expect\n#if __has_builtin(B)\nT\n#else\nF\n#endif\n", "F", 0, 0);

	/* An operator that a macro expands to is replaced too. */
	expect_standard(PP_STD_C23, "#if defined(__has_builtin)\n#define HAS_BUILTIN(f) __has_builtin(f)\n#else\n#define HAS_BUILTIN(f) 0\n#endif\n#if HAS_BUILTIN(__builtin_expect)\nT\n#else\nF\n#endif\n", "T", 0, 0);
	expect_standard(PP_STD_C17, "#define HB __has_builtin\n#if HB(__builtin_expect) && !HB(foo)\nT\n#else\nF\n#endif\n", "T", 0, 0);

	/* Malformed uses are one error each. */
	expect_if_error(PP_STD_C23, "__has_builtin");
	expect_if_error(PP_STD_C23, "__has_builtin()");
	expect_if_error(PP_STD_C23, "__has_builtin(1)");
	expect_if_error(PP_STD_C23, "__has_builtin(a b)");
	expect_if_error(PP_STD_C23, "__has_builtin(x");
}

/* Checks the operators met in the text, outside #if, which are replaced as gcc and clang replace them. */
static void
test_has_operators_in_text(void)
{
	/* Each operator but __has_include and __has_embed becomes its value. */
	expect_standard(PP_STD_C17, "int a = __has_builtin(__builtin_expect) + __has_builtin(foo);", "int a = 1 + 0 ;", 0, 0);
	expect_standard(PP_STD_C17, "__has_attribute(packed) __has_feature(c_static_assert) __has_extension(c_static_assert)", "1 1 1", 0, 0);
	expect_standard(PP_STD_C23, "__has_c_attribute(nodiscard)", "202311L", 0, 0);
	expect_standard(PP_STD_C17, "__has_include(<x.h>) __has_embed(\"x\")", "__has_include ( < x . h > ) __has_embed ( \"x\" )", 0, 0);
	expect_standard(PP_STD_C17, "__has_include_next(<x.h>)", "__has_include_next ( < x . h > )", 0, 0);

	/* The operand may go over lines, is not expanded, and may come from a macro or end one. */
	expect_standard(PP_STD_C17, "__has_builtin\n(\n__builtin_trap)", "1", 0, 0);
	expect_standard(PP_STD_C17, "#define B __builtin_expect\n__has_builtin(B)", "0", 0, 0);
	expect_standard(PP_STD_C17, "#define HB(f) __has_builtin(f)\n#define H __has_builtin\nHB(__builtin_trap) H(__builtin_trap)", "1 1", 0, 0);

	/* A macro argument is expanded with the operator in it, before # makes it a string; # alone keeps the text. */
	expect_standard(PP_STD_C17, "#define S(x) #x\n#define X(x) S(x)\nX(__has_builtin(__builtin_trap)) S(__has_builtin(foo))", "\"1\" \"__has_builtin(foo)\"", 0, 0);

	/* A macro of the same name is expanded instead. */
	expect_standard(PP_STD_C17, "#define __has_builtin(x) 7\n__has_builtin(__builtin_trap)", "7", 0, 0);

	/* Malformed uses are one error each, and the text goes on. */
	expect_standard(PP_STD_C17, "__has_builtin ;", ";", 1, 0);
	expect_standard(PP_STD_C17, "__has_builtin(1) x", "x", 1, 0);
	expect_standard(PP_STD_C17, "__has_feature(a b) x", "x", 1, 0);
	expect_standard(PP_STD_C17, "__has_builtin(x", "", 1, 0);
	expect_standard(PP_STD_C17, "#define A(x) x(__builtin_trap)\nA(__has_builtin)", "( __builtin_trap )", 1, 0);
}

/* Checks __has_attribute. */
static void
test_has_attribute(void)
{
	/* Attributes that __attribute__ takes give 1, in either spelling and in every edition. */
	expect_if(PP_STD_C89, "__has_attribute(packed) && __has_attribute(__aligned__)", 1);
	expect_if(PP_STD_C17, "defined(__has_attribute) && __has_attribute(visibility)", 1);
	expect_if(PP_STD_C23, "__has_attribute(__format__)", 1);
	expect_if(PP_STD_C17, "__has_attribute(fallthrough) && __has_attribute(__fallthrough__) && __has_attribute(assume)", 1);

	/* An attribute that is an error to use, a standard attribute the table lacks and an unknown name give 0. */
	expect_if(PP_STD_C23, "__has_attribute(cleanup) || __has_attribute(musttail) || __has_attribute(nodiscard) || __has_attribute(foo)", 0);
	expect_if(PP_STD_C17, "__has_attribute(ifunc) || __has_attribute(__naked__) || __has_attribute(gnu_inline) || __has_attribute(stdcall)", 0);

	/* The operand is one name that is not expanded. */
	expect_standard(PP_STD_C23, "#define P packed\n#if __has_attribute(P)\nT\n#else\nF\n#endif\n", "F", 0, 0);

	/* An operator that a macro expands to is replaced too. */
	expect_standard(PP_STD_C17, "#define HAS_ATTRIBUTE(a) __has_attribute(a)\n#if HAS_ATTRIBUTE(packed) && !HAS_ATTRIBUTE(foo)\nT\n#else\nF\n#endif\n", "T", 0, 0);

	/* Malformed uses are one error each. */
	expect_if_error(PP_STD_C23, "__has_attribute");
	expect_if_error(PP_STD_C23, "__has_attribute()");
	expect_if_error(PP_STD_C23, "__has_attribute(1)");
	expect_if_error(PP_STD_C23, "__has_attribute(a b)");
	expect_if_error(PP_STD_C23, "__has_attribute(gnu::packed)");
	expect_if_error(PP_STD_C23, "__has_attribute(packed");
}

/* Checks __has_feature and __has_extension. */
static void
test_has_feature(void)
{
	struct run_result result;
	struct run_config config;

	/* The features of C11 are features from C11 on. */
	expect_if(PP_STD_C11, "__has_feature(c_alignas) && __has_feature(c_alignof) && __has_feature(c_atomic)", 1);
	expect_if(PP_STD_C17, "__has_feature(c_generic_selections) && __has_feature(c_static_assert) && __has_feature(c_thread_local)", 1);
	expect_if(PP_STD_C23, "__has_feature(__c_atomic__)", 1);

	/* Before C11 they are not; as extensions, only what the compiler takes there. */
	expect_if(PP_STD_C99, "__has_feature(c_static_assert) || __has_feature(c_generic_selections)", 0);
	expect_if(PP_STD_C89, "__has_extension(c_static_assert)", 1);
	expect_if(PP_STD_C89, "__has_extension(c_generic_selections)", 0);
	expect_if(PP_STD_C99, "__has_extension(c_generic_selections)", 1);
	expect_if(PP_STD_C99, "__has_extension(c_alignas) || __has_extension(c_alignof) || __has_extension(c_atomic) || __has_extension(c_thread_local)", 0);

	/* The features that do not hang on the edition. */
	expect_if(PP_STD_C89, "__has_feature(tls) && __has_feature(enumerator_attributes) && __has_feature(attribute_deprecated_with_message)", 1);

	/* Sanitizers and unknown names give 0, as features and as extensions. */
	expect_if(PP_STD_C17, "__has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_extension(memory_sanitizer)", 0);
	expect_if(PP_STD_C17, "__has_feature(cxx_static_assert) || __has_feature(blocks) || __has_feature(____) || __has_extension(foo)", 0);

	/* With -pedantic-errors an extension is an error, so __has_extension is __has_feature. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.pedantic = 1;
	config.pedantic_errors = 1;
	config.source = "#if __has_extension(c_static_assert)\nT\n#else\nF\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "F", 0, 0);

	/* The operators count as defined names and can be guarded. */
	expect_if(PP_STD_C17, "defined(__has_feature) && __has_feature(c_atomic)", 1);
	expect_standard(PP_STD_C89, "#ifdef __has_extension\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C17, "#ifndef __has_feature\n#define __has_feature(x) 0\n#endif\n#if __has_feature(c_alignas)\nT\n#else\nF\n#endif\n", "T", 0, 0);

	/* The operand is one name that is not expanded. */
	expect_standard(PP_STD_C17, "#define F c_alignas\n#if __has_feature(F)\nT\n#else\nN\n#endif\n", "N", 0, 0);

	/* An operator that a macro expands to is replaced too: a function-like macro around it, and an object-like macro for its name. */
	expect_standard(PP_STD_C17, "#if defined(__has_feature)\n#define HAS_FEATURE(f) __has_feature(f)\n#else\n#define HAS_FEATURE(f) 0\n#endif\n#if HAS_FEATURE(c_atomic)\nT\n#else\nF\n#endif\n", "T", 0, 0);
	expect_standard(PP_STD_C17, "#ifdef __has_feature\n#define g_has_feature __has_feature\n#else\n#define g_has_feature(x) 0\n#endif\n#if g_has_feature(attribute_deprecated_with_message)\nT\n#else\nF\n#endif\n", "T", 0, 0);
	expect_standard(PP_STD_C99, "#define HE(f) __has_extension(f)\n#define HF(f) __has_feature(f)\n#if HE(c_generic_selections) && !HF(c_generic_selections)\nT\n#else\nF\n#endif\n", "T", 0, 0);
	expect_standard(PP_STD_C99, "#define HF(f) __has_feature(f)\n#if HF(c_atomic) || HF(foo)\nT\n#else\nF\n#endif\n", "F", 0, 0);

	/* #elif takes the operators as #if does, written out or made by a macro. */
	expect_standard(PP_STD_C17, "#if 0\n#elif __has_feature(c_static_assert)\nT\n#else\nF\n#endif\n", "T", 0, 0);
	expect_standard(PP_STD_C17, "#define HF(f) __has_feature(f)\n#if 0\n#elif HF(c_static_assert)\nT\n#else\nF\n#endif\n", "T", 0, 0);

	/* An operator that a macro expands to still needs its parentheses. */
	expect_standard(PP_STD_C17, "#define HF __has_feature\n#if HF\nT\n#endif\n", "", 1, 0);

	/* Malformed uses are one error each. */
	expect_if_error(PP_STD_C17, "__has_feature");
	expect_if_error(PP_STD_C17, "__has_feature()");
	expect_if_error(PP_STD_C17, "__has_extension(1)");
	expect_if_error(PP_STD_C17, "__has_feature(a b)");
	expect_if_error(PP_STD_C17, "__has_extension(x");
}

/* Checks true and false in #if. */
static void
test_if_true_false(void)
{
	/* In C23, true is 1 and false is 0. */
	expect_if(PP_STD_C23, "true", 1);
	expect_if(PP_STD_C23, "false", 0);
	expect_if(PP_STD_C23, "true + true == 2", 1);
	expect_if(PP_STD_C23, "!false", 1);
	expect_if(PP_STD_C23, "!true", 0);
	expect_if(PP_STD_C23, "true && !false", 1);

	/* Other names are 0, and a name of the same spelling in other case is another name. */
	expect_if(PP_STD_C23, "True", 0);
	expect_if(PP_STD_C23, "truex", 0);
	expect_if(PP_STD_C23, "tru", 0);
	expect_if(PP_STD_C23, "bool", 0);

	/* A macro of that name is expanded first. */
	expect_standard(PP_STD_C23, "#define true 0\n#if true\nT\n#else\nF\n#endif\n", "F", 0, 0);

	/* Before C23 every name is 0. */
	expect_if(PP_STD_C17, "true", 0);
	expect_if(PP_STD_C17, "!true", 1);
	expect_if(PP_STD_C11, "true", 0);
	expect_if(PP_STD_C99, "true", 0);
	expect_if(PP_STD_C89, "true", 0);
}

/* Checks binary constants in #if. */
static void
test_binary_constants(void)
{
	struct run_result result;
	struct run_config config;

	/* A binary constant has its value, in every standard. */
	expect_if(PP_STD_C23, "0b101 == 5", 1);
	expect_if(PP_STD_C17, "0b101 == 5", 1);
	expect_if(PP_STD_C99, "0b101 == 5", 1);
	expect_if(PP_STD_C89, "0b101 == 5", 1);
	expect_if(PP_STD_C23, "0B11 == 3", 1);
	expect_if(PP_STD_C23, "0b0 == 0", 1);
	expect_if(PP_STD_C23, "0b1111 == 15", 1);
	expect_if(PP_STD_C23, "0b11111111 == 255", 1);
	expect_if(PP_STD_C23, "0b1 + 0b10 == 3", 1);

	/* A suffix goes with it as with the other bases. */
	expect_if(PP_STD_C23, "0b11u == 3", 1);
	expect_if(PP_STD_C23, "0b11ul == 3", 1);

	/* A hexadecimal constant with a b is not a binary one. */
	expect_if(PP_STD_C23, "0xb == 11", 1);
	expect_if(PP_STD_C23, "0x1b == 27", 1);

	/* Before C23 -pedantic says that it is a feature of C23. */
	run_pedantic(PP_STD_C17, "#if 0b101 == 5\nY\n#endif\n", &result);
	expect_text(&result, "Y", 0, 1);
	CHECK(strstr(result.diagnostics, "binary constants are a C23 feature") != NULL);
	run_pedantic(PP_STD_C23, "#if 0b101 == 5\nY\n#endif\n", &result);
	expect_text(&result, "Y", 0, 0);
	expect_standard(PP_STD_C17, "#if 0b101 == 5\nY\n#endif\n", "Y", 0, 0);

	/* With -pedantic-errors it is an error. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C99;
	config.pedantic = 1;
	config.pedantic_errors = 1;
	config.source = "#if 0b101 == 5\nY\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "", 1, 0);

	/* A digit that is not 0 or 1, or no digit, is an error. */
	expect_if_error(PP_STD_C23, "0b102");
	expect_if_error(PP_STD_C23, "0b2");
	expect_if_error(PP_STD_C23, "0b");
	expect_if_error(PP_STD_C17, "0b102");
}

/* Checks digit separators in pp-numbers and #if. */
static void
test_digit_separators(void)
{
	struct run_result result;

	/* The three examples of the standard with a valid separator are the numbers without them. */
	expect_if(PP_STD_C23, "11'22 == 1122", 1);
	expect_if(PP_STD_C23, "0x1'2'3'4AB'C'D == 0x1234ABCD", 1);
	expect_if(PP_STD_C23, "0b11'10'11'01 == 0b11101101", 1);

	/* More numbers, worked out by hand. */
	expect_if(PP_STD_C23, "1'000'000 == 1000000", 1);
	expect_if(PP_STD_C23, "100'000'000'000 == 100000000000", 1);
	expect_if(PP_STD_C23, "1'0 == 10", 1);
	expect_if(PP_STD_C23, "0'7 == 7", 1);
	expect_if(PP_STD_C23, "0x1'f == 31", 1);
	expect_if(PP_STD_C23, "0xA'B == 171", 1);
	expect_if(PP_STD_C23, "1'0u == 10", 1);
	expect_if(PP_STD_C23, "1'0 + 1'0 == 20", 1);

	/* A separator must stand between two digits. */
	expect_if_error(PP_STD_C23, "0x'FFFF'FFFF");
	expect_if_error(PP_STD_C23, "0x'1");
	expect_if_error(PP_STD_C23, "0b'1");
	expect_if_error(PP_STD_C23, "1'a");
	expect_if_error(PP_STD_C23, "1'u");
	expect_if_error(PP_STD_C23, "1''2");
	expect_if_error(PP_STD_C23, "0x1'g");

	/* A separator at the end is not part of the number: the quote begins a character constant that is not closed. */
	run_standard(PP_STD_C23, "#if 12'\nT\n#endif\n", &result);
	CHECK(result.errors >= 1);
	CHECK_I64(result.finished, 1);

	/* A number with separators is one token; a quote before a digit that follows a character constant is not a separator. */
	run_standard(PP_STD_C23, "11'22", &result);
	expect_text(&result, "11'22", 0, 0);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_PP_NUMBER);
	run_standard(PP_STD_C23, "0x1'2'3'4AB'C'D", &result);
	expect_text(&result, "0x1'2'3'4AB'C'D", 0, 0);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "'1'2", &result);
	expect_text(&result, "'1' 2", 0, 0);
	CHECK_U64(result.count, 2);
	expect_kind(&result, 0, PP_TOKEN_CHAR_CONSTANT);
	expect_kind(&result, 1, PP_TOKEN_PP_NUMBER);

	/* A letter after a separator continues the number as an identifier character does. */
	run_standard(PP_STD_C23, "1'a", &result);
	expect_text(&result, "1'a", 0, 0);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "1'_x", &result);
	expect_text(&result, "1'_x", 0, 0);
	CHECK_U64(result.count, 1);

	/* A floating number may have separators in its digits. */
	run_standard(PP_STD_C23, "1'000.5'5e+1", &result);
	expect_text(&result, "1'000.5'5e+1", 0, 0);
	CHECK_U64(result.count, 1);

	/* A quote followed by a space does not continue the number: it starts a character constant, which is not closed. */
	run_standard(PP_STD_C23, "1' x", &result);
	CHECK_U64(result.errors, 1);
	CHECK_U64(result.count, 2);
	expect_kind(&result, 0, PP_TOKEN_PP_NUMBER);

	/* Before C23 the quote is the beginning of a character constant. */
	run_standard(PP_STD_C17, "11'22'", &result);
	expect_text(&result, "11 '22'", 0, 0);
	CHECK_U64(result.count, 2);
	expect_kind(&result, 0, PP_TOKEN_PP_NUMBER);
	expect_kind(&result, 1, PP_TOKEN_CHAR_CONSTANT);
	run_standard(PP_STD_C17, "11'22", &result);
	CHECK_U64(result.errors, 1);
	CHECK_U64(result.count, 2);
	run_standard(PP_STD_C99, "1'2", &result);
	CHECK_U64(result.errors, 1);
}

/* Checks the wb and uwb suffixes in #if. */
static void
test_bitint_suffix_in_if(void)
{
	/* The suffix gives a signed or unsigned integer of the same value. */
	expect_if(PP_STD_C23, "3wb == 3", 1);
	expect_if(PP_STD_C23, "3WB == 3", 1);
	expect_if(PP_STD_C23, "3uwb == 3", 1);
	expect_if(PP_STD_C23, "3UWB == 3", 1);
	expect_if(PP_STD_C23, "3wbu == 3", 1);
	expect_if(PP_STD_C23, "3WBU == 3", 1);
	expect_if(PP_STD_C23, "3Uwb == 3", 1);
	expect_if(PP_STD_C23, "0x1fwb == 31", 1);
	expect_if(PP_STD_C23, "0b11wb == 3", 1);
	expect_if(PP_STD_C23, "010wb == 8", 1);

	/* The signed one is signed: its negation is below 0. */
	expect_if(PP_STD_C23, "-1wb < 0", 1);
	expect_if(PP_STD_C23, "3wb - 4 < 0", 1);

	/* The unsigned one is unsigned: 3 - 4 wraps around and is above 0. */
	expect_if(PP_STD_C23, "3uwb - 4 > 0", 1);
	expect_if(PP_STD_C23, "3wb - 4u > 0", 1);

	/* A suffix that is not allowed is an error: wb takes no l, no second wb, no mixed case. */
	expect_if_error(PP_STD_C23, "3wbl");
	expect_if_error(PP_STD_C23, "3lwb");
	expect_if_error(PP_STD_C23, "3wbwb");
	expect_if_error(PP_STD_C23, "3wB");
	expect_if_error(PP_STD_C23, "3Wb");
	expect_if_error(PP_STD_C23, "3uwbu");
	expect_if_error(PP_STD_C23, "3w");
	expect_if_error(PP_STD_C23, "3b");

	/* Before C23 the suffix is not known. */
	expect_if_error(PP_STD_C17, "3wb");
	expect_if_error(PP_STD_C99, "3uwb");
}

/* Checks u8 character constants. */
static void
test_u8_char_prefix(void)
{
	struct run_result result;

	/* In C23 u8'a' is one character constant. */
	run_standard(PP_STD_C23, "u8'a'", &result);
	expect_text(&result, "u8'a'", 0, 0);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_CHAR_CONSTANT);

	/* Its value is the code point, as an unsigned code unit. */
	expect_if(PP_STD_C23, "u8'a' == 97", 1);
	expect_if(PP_STD_C23, "u8'\\x7f' == 127", 1);
	expect_if(PP_STD_C23, "u8'\\xff' == 255", 1);
	expect_if(PP_STD_C23, "u8'\\xff' > 0", 1);

	/* More than one character is an error. */
	expect_if_error(PP_STD_C23, "u8'ab'");
	expect_if_error(PP_STD_C23, "u8'\\x100' == 0");

	/* The u8 prefix of a string literal is as before, and u8 alone is a name. */
	run_standard(PP_STD_C23, "u8\"a\" u8 x", &result);
	expect_text(&result, "u8\"a\" u8 x", 0, 0);
	expect_kind(&result, 0, PP_TOKEN_STRING_LITERAL);
	expect_kind(&result, 1, PP_TOKEN_IDENTIFIER);

	/* A name that ends in u8 is a name, followed by a character constant. */
	run_standard(PP_STD_C23, "xu8'a'", &result);
	expect_text(&result, "xu8 'a'", 0, 0);

	/* Before C23 u8 is a name and the constant follows. */
	run_standard(PP_STD_C17, "u8'a'", &result);
	expect_text(&result, "u8 'a'", 0, 0);
	CHECK_U64(result.count, 2);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);
	expect_kind(&result, 1, PP_TOKEN_CHAR_CONSTANT);
	run_standard(PP_STD_C11, "u8'a'", &result);
	expect_text(&result, "u8 'a'", 0, 0);
}

/* Checks the u, U, u8 and L constants and universal character names in #if. */
static void
test_char_prefixes_in_if(void)
{
	static const enum pp_standard standards[] = { PP_STD_C11, PP_STD_C17, PP_STD_C23 };
	struct run_result result;
	unsigned index;
	enum pp_standard standard;

	for (index = 0; index < sizeof(standards) / sizeof(standards[0]); index++) {
		standard = standards[index];

		/* The prefix is not a character: one character is its code unit. */
		expect_if(standard, "u'a' == 97", 1);
		expect_if(standard, "U'a' == 97", 1);
		expect_if(standard, "u'\\xffff' == 65535", 1);
		expect_if(standard, "U'\\xffffffff' == 4294967295", 1);
		expect_if(standard, "u'\303\251' == 0xe9", 1);
		expect_if(standard, "U'\360\237\230\200' == 0x1F600", 1);
		expect_if(standard, "u'\\u00e9' == 0xe9", 1);
		expect_if(standard, "U'\\U0001F600' == 0x1F600", 1);
		expect_if(standard, "U'\\u0040' == 64", 1);

		/* char16_t and char32_t are unsigned, so the constant is an unsigned 64-bit value. */
		expect_if(standard, "u'a' > -1", 0);
		expect_if(standard, "U'a' > -1", 0);
		expect_if(standard, "u'a' - 98 > 0", 1);

		/* More than one character, an escape that does not fit and a forbidden or short name are errors. */
		expect_if_error(standard, "u'ab'");
		expect_if_error(standard, "U'ab'");
		expect_if_error(standard, "u'\\x10000'");
		expect_if_error(standard, "U'\\x100000000'");
		expect_if_error(standard, "U'\\uD800'");
		expect_if_error(standard, "U'\\U00110000'");
		expect_if_error(standard, "u'\\u12'");

		/* A universal character name in a narrow constant is its UTF-8 bytes; in an L constant one element. */
		expect_if(standard, "L'\\u00e9' == 0xe9", 1);
		run_standard(standard, "#if '\\u00e9' == 0xc3a9\nT\n#else\nF\n#endif\n", &result);
		expect_text(&result, "T", 0, 1);
	}

	/* A u constant of a character above FFFF keeps the first surrogate with a warning before C23. */
	run_standard(PP_STD_C17, "#if u'\\U0001F600' == 0xD83D\nT\n#else\nF\n#endif\n", &result);
	expect_text(&result, "T", 0, 1);
	run_standard(PP_STD_C11, "#if u'\360\237\230\200' == 0xD83D\nT\n#else\nF\n#endif\n", &result);
	expect_text(&result, "T", 0, 1);
	run_standard(PP_STD_C17, "#if u'\\xD83D\\xDE00' == 0xD83D\nT\n#else\nF\n#endif\n", &result);
	expect_text(&result, "T", 0, 1);

	/* Before C23 a name below 00A0 other than $, @ and ` is an error in a constant too. */
	expect_if_error(PP_STD_C11, "u'\\u0041'");
	expect_if_error(PP_STD_C17, "u'\\u0041'");
	expect_if_error(PP_STD_C17, "'\\u0041'");
	expect_if_error(PP_STD_C17, "U'\\u0000'");
	expect_if_error(PP_STD_C99, "L'\\u007F'");

	/* In C23 it is allowed inside a character constant, where it is the code point. */
	expect_if(PP_STD_C23, "u'\\u0041' == 65", 1);
	expect_if(PP_STD_C23, "U'\\U00000041' == 'A'", 1);
	expect_if(PP_STD_C23, "'\\u0041' == 'A'", 1);
	expect_if(PP_STD_C23, "L'\\u0000' == 0", 1);
	expect_if(PP_STD_C23, "u8'\\u007F' == 127", 1);
	expect_if(PP_STD_C23, "U'\\u009F' == 0x9F", 1);
	run_standard(PP_STD_C23, "#if '\\u0080' == 0xc280\nT\n#else\nF\n#endif\n", &result);
	expect_text(&result, "T", 0, 1);
	expect_if_error(PP_STD_C23, "U'\\uDFFF'");
	expect_if_error(PP_STD_C23, "U'\\U00110000'");

	/* Outside a constant C23 forbids every name below 00A0, $, @ and ` included. */
	run_standard(PP_STD_C23, "a\\u0024 b\\u0040 c\\u0060 d\\u0041", &result);
	expect_text(&result, "a\\u0024 b\\u0040 c\\u0060 d\\u0041", 4, 0);
	run_standard(PP_STD_C17, "a\\u0024 b\\u0040 c\\u0060", &result);
	expect_text(&result, "a\\u0024 b\\u0040 c\\u0060", 0, 0);

	/* In C23 such a constant is an error. */
	expect_if_error(PP_STD_C23, "u'\\U0001F600' == 0xD83D");
	expect_if_error(PP_STD_C23, "u'\360\237\230\200'");

	/* A u8 constant is an unsigned char8_t; a name that needs two code units is an error. */
	expect_if(PP_STD_C23, "u8'a' > -1", 0);
	expect_if(PP_STD_C23, "u8'\\u0040' == 64", 1);
	expect_if_error(PP_STD_C23, "u8'\\u00e9'");

	/* Before C11 u'a' is the name u and a constant. */
	run_standard(PP_STD_C99, "#if u'a' == 97\nT\n#else\nF\n#endif\n", &result);
	CHECK_U64(result.errors, 1);
}

/* Checks the :: punctuator. */
static void
test_coloncolon(void)
{
	struct run_result result;

	/* In C23 two colons are one punctuator. */
	run_standard(PP_STD_C23, "a::b", &result);
	expect_text(&result, "a :: b", 0, 0);
	CHECK_U64(result.count, 3);
	expect_kind(&result, 1, PP_TOKEN_PUNCTUATOR);

	/* The digraph comes first: <: is a token and the colon after it is one. */
	run_standard(PP_STD_C23, "<::", &result);
	expect_text(&result, "<: :", 0, 0);
	CHECK_U64(result.count, 2);

	/* The longest match takes :: first, then the rest. */
	run_standard(PP_STD_C23, ":::", &result);
	expect_text(&result, ":: :", 0, 0);
	CHECK_U64(result.count, 2);
	run_standard(PP_STD_C23, "::>", &result);
	expect_text(&result, ":: >", 0, 0);
	run_standard(PP_STD_C23, "a:>", &result);
	expect_text(&result, "a :>", 0, 0);
	run_standard(PP_STD_C23, "a : : b", &result);
	expect_text(&result, "a : : b", 0, 0);
	CHECK_U64(result.count, 4);
	run_standard(PP_STD_C23, "a:b", &result);
	expect_text(&result, "a : b", 0, 0);

	/* Before C23 they are two tokens. */
	run_standard(PP_STD_C17, "a::b", &result);
	expect_text(&result, "a : : b", 0, 0);
	CHECK_U64(result.count, 4);
	run_standard(PP_STD_C99, "a::b", &result);
	expect_text(&result, "a : : b", 0, 0);
	run_standard(PP_STD_C89, "a::b", &result);
	expect_text(&result, "a : : b", 0, 0);
}

/* Checks UTF-8 characters in identifiers. */
static void
test_utf8_identifiers(void)
{
	struct run_result result;

	/* A name with a two-byte character is one identifier, and it is the same name each time it is written. */
	run_standard(PP_STD_C23, "caf" "\xc3\xa9", &result);
	expect_text(&result, "caf" "\xc3\xa9", 0, 0);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);
	run_standard(PP_STD_C23, "#define caf" "\xc3\xa9" " 1\ncaf" "\xc3\xa9" "\n", &result);
	expect_text(&result, "1", 0, 0);

	/* The character may be first, in the middle or last, and of three or four bytes. */
	run_standard(PP_STD_C23, "\xc3\xa9" "a a" "\xc3\xa9" "b", &result);
	expect_text(&result, "\xc3\xa9" "a a" "\xc3\xa9" "b", 0, 0);
	CHECK_U64(result.count, 2);
	run_standard(PP_STD_C23, "\xe6\x97\xa5\xe6\x9c\xac", &result);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);
	run_standard(PP_STD_C23, "x" "\xf0\x9f\x98\x80" "y", &result);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);

	/* The ends of every range of well-formed sequences are accepted. */
	run_standard(PP_STD_C23, "\xc2\x80", &result);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);
	run_standard(PP_STD_C23, "\xdf\xbf", &result);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "\xe0\xa0\x80", &result);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "\xed\x9f\xbf", &result);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "\xee\x80\x80", &result);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "\xef\xbf\xbf", &result);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "\xf0\x90\x80\x80", &result);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "\xf4\x8f\xbf\xbf", &result);
	CHECK_U64(result.count, 1);

	/* A byte that is no start of a sequence is a token of its own between two names. */
	run_standard(PP_STD_C23, "a\xff" "b", &result);
	CHECK_U64(result.count, 3);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);
	expect_kind(&result, 1, PP_TOKEN_OTHER);
	expect_kind(&result, 2, PP_TOKEN_IDENTIFIER);
	run_standard(PP_STD_C23, "a\x80" "b", &result);
	CHECK_U64(result.count, 3);
	run_standard(PP_STD_C23, "a\xc3\n", &result);
	CHECK_U64(result.count, 2);
	run_standard(PP_STD_C23, "a\xc3" "b", &result);
	CHECK_U64(result.count, 3);

	/* A sequence that is not the shortest form, a surrogate and a value above U+10FFFF are not characters. */
	run_standard(PP_STD_C23, "a\xc0\x80" "b", &result);
	CHECK_U64(result.count, 4);
	run_standard(PP_STD_C23, "a\xc1\xbf" "b", &result);
	CHECK_U64(result.count, 4);
	run_standard(PP_STD_C23, "a\xe0\x80\x80" "b", &result);
	CHECK_U64(result.count, 5);
	run_standard(PP_STD_C23, "a\xe0\x9f\xbf" "b", &result);
	CHECK_U64(result.count, 5);
	run_standard(PP_STD_C23, "a\xed\xa0\x80" "b", &result);
	CHECK_U64(result.count, 5);
	run_standard(PP_STD_C23, "a\xf0\x80\x80\x80" "b", &result);
	CHECK_U64(result.count, 6);
	run_standard(PP_STD_C23, "a\xf0\x8f\xbf\xbf" "b", &result);
	CHECK_U64(result.count, 6);
	run_standard(PP_STD_C23, "a\xf4\x90\x80\x80" "b", &result);
	CHECK_U64(result.count, 6);
	run_standard(PP_STD_C23, "a\xf5\x80\x80\x80" "b", &result);
	CHECK_U64(result.count, 6);
	run_standard(PP_STD_C23, "a\xe3\x81" "b", &result);
	CHECK_U64(result.count, 4);

	/* The same character continues a number, as an identifier character does. */
	run_standard(PP_STD_C23, "1" "\xc3\xa9", &result);
	expect_text(&result, "1" "\xc3\xa9", 0, 0);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_PP_NUMBER);
	run_standard(PP_STD_C23, "1'" "\xc3\xa9", &result);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "1\xff", &result);
	CHECK_U64(result.count, 2);

	/* Before C23 the bytes are not identifier characters. */
	run_standard(PP_STD_C17, "caf" "\xc3\xa9", &result);
	CHECK_U64(result.count, 3);
	expect_kind(&result, 0, PP_TOKEN_IDENTIFIER);
	expect_kind(&result, 1, PP_TOKEN_OTHER);
	expect_kind(&result, 2, PP_TOKEN_OTHER);
	run_standard(PP_STD_C17, "1" "\xc3\xa9", &result);
	CHECK_U64(result.count, 3);
	run_standard(PP_STD_C89, "caf" "\xc3\xa9", &result);
	CHECK_U64(result.count, 3);
}

/* Checks the predefined macros of C23. */
static void
test_c23_predefines(void)
{
	/* The values of C23 are the ones of the standard. */
	expect_standard(PP_STD_C23, "__STDC_VERSION__", "202311L", 0, 0);
	expect_standard(PP_STD_C23, "__STDC_EMBED_NOT_FOUND__", "0", 0, 0);
	expect_standard(PP_STD_C23, "__STDC_EMBED_FOUND__", "1", 0, 0);
	expect_standard(PP_STD_C23, "__STDC_EMBED_EMPTY__", "2", 0, 0);
	expect_standard(PP_STD_C23, "__STDC_UTF_16__", "1", 0, 0);
	expect_standard(PP_STD_C23, "__STDC_UTF_32__", "1", 0, 0);
	expect_standard(PP_STD_C23, "__STDC_HOSTED__", "1", 0, 0);
	expect_standard(PP_STD_C23, "__BITINT_MAXWIDTH__", "64", 0, 0);

	/* The macros of the optional annexes are not defined in any standard: the implementation does not claim them. */
	check_undefined(PP_STD_C23, "__STDC_IEC_60559_DFP__");
	check_undefined(PP_STD_C23, "__STDC_IEC_60559_BFP__");
	check_undefined(PP_STD_C23, "__STDC_IEC_60559_COMPLEX__");
	check_undefined(PP_STD_C23, "__STDC_IEC_60559_TYPES__");
	check_undefined(PP_STD_C23, "__STDC_IEC_559__");
	check_undefined(PP_STD_C23, "__STDC_NO_VLA__");
	check_undefined(PP_STD_C17, "__STDC_IEC_60559_DFP__");
	check_undefined(PP_STD_C17, "__STDC_IEC_60559_BFP__");
	check_undefined(PP_STD_C17, "__STDC_IEC_60559_COMPLEX__");
	check_undefined(PP_STD_C17, "__STDC_IEC_60559_TYPES__");
	check_undefined(PP_STD_C17, "__STDC_NO_VLA__");
	check_undefined(PP_STD_C99, "__STDC_IEC_60559_DFP__");

	/* The macros of C23 are not defined before it. */
	check_undefined(PP_STD_C17, "__STDC_EMBED_FOUND__");
	check_undefined(PP_STD_C17, "__STDC_EMBED_NOT_FOUND__");
	check_undefined(PP_STD_C17, "__STDC_EMBED_EMPTY__");
	check_undefined(PP_STD_C17, "__BITINT_MAXWIDTH__");
	check_undefined(PP_STD_C11, "__BITINT_MAXWIDTH__");
	check_undefined(PP_STD_C99, "__STDC_EMBED_FOUND__");

	/* The earlier editions keep their values. */
	expect_standard(PP_STD_C17, "__STDC_VERSION__", "201710L", 0, 0);
	expect_standard(PP_STD_C11, "__STDC_VERSION__", "201112L", 0, 0);
	expect_standard(PP_STD_C99, "__STDC_VERSION__", "199901L", 0, 0);
}

/* Checks the __has operators as defined names. */
static void
test_has_operators_in_ifdef(void)
{
	/* The operators count as defined macros in every standard. */
	expect_standard(PP_STD_C23, "#ifdef __has_c_attribute\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C23, "#ifdef __has_include\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C23, "#ifdef __has_embed\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C23, "#ifdef __has_builtin\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C89, "#if defined(__has_builtin)\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C17, "#ifdef __has_attribute\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C23, "#if defined(__has_attribute)\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C23, "#ifndef __has_include\nN\n#else\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C17, "#ifdef __has_include\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C89, "#ifdef __has_c_attribute\nY\n#endif\n", "Y", 0, 0);

	/* So they do for the defined operator, with or without parentheses; the operand is not read as an operator. */
	expect_standard(PP_STD_C23, "#if defined(__has_embed)\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C23, "#if defined __has_include && defined(__has_c_attribute)\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C23, "#if !defined(__has_include)\nN\n#else\nY\n#endif\n", "Y", 0, 0);

	/* A name that is not one of them is still not defined. */
	expect_standard(PP_STD_C23, "#ifdef __has_nothing\nN\n#else\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C23, "#if defined(__has_includes)\nN\n#else\nY\n#endif\n", "Y", 0, 0);

	/* #elifdef and #elifndef see them too. */
	expect_standard(PP_STD_C23, "#if 0\n#elifdef __has_include\nY\n#endif\n", "Y", 0, 0);
	expect_standard(PP_STD_C23, "#if 0\n#elifndef __has_embed\nN\n#else\nE\n#endif\n", "E", 0, 0);
	expect_standard(PP_STD_C23, "#if 0\n#elifndef __has_nothing\nY\n#endif\n", "Y", 0, 0);
}

/* Checks the -E text of :: and digit separators. */
static void
test_separator_output(void)
{
	struct run_result result;

	/* Tokens that were not apart in the source stay together. */
	run_output(PP_STD_C23, "a::b\n", &result);
	expect_text(&result, "a::b\n", 0, 0);
	run_output(PP_STD_C23, "1'2\n", &result);
	expect_text(&result, "1'2\n", 0, 0);
	run_output(PP_STD_C23, "x ? 1 : 2\n", &result);
	expect_text(&result, "x ? 1 : 2\n", 0, 0);

	/* Two colons that meet through a macro would be read back as one token in C23, so a space is written. */
	run_output(PP_STD_C23, "#define COL :\n:COL\n", &result);
	expect_text(&result, ": :\n", 0, 0);

	/* Before C23 they stay two tokens and need no space. */
	run_output(PP_STD_C17, "#define COL :\n:COL\n", &result);
	expect_text(&result, "::\n", 0, 0);

	/* A number and a character constant that meet would run into a digit separator in C23. */
	run_output(PP_STD_C23, "#define F(x) x'2'\nF(1)\n", &result);
	expect_text(&result, "1 '2'\n", 0, 0);
	run_output(PP_STD_C17, "#define F(x) x'2'\nF(1)\n", &result);
	expect_text(&result, "1'2'\n", 0, 0);
}

/* Checks that the C17 lexing results hold in C23. */
static void
test_c23_regression(void)
{
	struct run_result result;

	/* The prefixes of literals and the numbers of C17 are the same. */
	run_standard(PP_STD_C23, "u8\"a\" u\"a\" U\"a\"", &result);
	expect_text(&result, "u8\"a\" u\"a\" U\"a\"", 0, 0);
	CHECK_U64(result.count, 3);
	expect_kind(&result, 0, PP_TOKEN_STRING_LITERAL);
	expect_kind(&result, 1, PP_TOKEN_STRING_LITERAL);
	expect_kind(&result, 2, PP_TOKEN_STRING_LITERAL);
	run_standard(PP_STD_C23, "u'a' U'a' L'a' L\"a\"", &result);
	expect_text(&result, "u'a' U'a' L'a' L\"a\"", 0, 0);
	CHECK_U64(result.count, 4);
	run_standard(PP_STD_C23, "0x1p-2", &result);
	expect_text(&result, "0x1p-2", 0, 0);
	CHECK_U64(result.count, 1);
	expect_kind(&result, 0, PP_TOKEN_PP_NUMBER);
	run_standard(PP_STD_C23, "1e+5 0x1P+3f 1.5e-3 .5", &result);
	expect_text(&result, "1e+5 0x1P+3f 1.5e-3 .5", 0, 0);
	CHECK_U64(result.count, 4);

	/* A single colon is a single token, and a conditional expression is read as before. */
	run_standard(PP_STD_C23, "a?b:c", &result);
	expect_text(&result, "a ? b : c", 0, 0);
	expect_if(PP_STD_C23, "(1 ? 2 : 3) == 2", 1);
	expect_if(PP_STD_C23, "(0 ? 2 : 3) == 3", 1);

	/* A character constant after a number that has a space is still a character constant. */
	run_standard(PP_STD_C23, "1 'a'", &result);
	expect_text(&result, "1 'a'", 0, 0);
	CHECK_U64(result.count, 2);
	expect_kind(&result, 1, PP_TOKEN_CHAR_CONSTANT);

	/* The constants of the earlier lexing give the same values. */
	expect_if(PP_STD_C23, "'a' == 97", 1);
	expect_if(PP_STD_C23, "0x10 == 16", 1);
	expect_if(PP_STD_C23, "010 == 8", 1);
	expect_if(PP_STD_C23, "10ul == 10", 1);
	expect_if(PP_STD_C23, "L'a' == 97", 1);
	expect_if_error(PP_STD_C23, "1.5");
	expect_if_error(PP_STD_C23, "08");
	expect_if_error(PP_STD_C23, "1x");

	/* The identifiers and the operators of the earlier standards keep their meaning. */
	run_standard(PP_STD_C23, "a->b a++ <: :> %: ... <<= >>=", &result);
	expect_text(&result, "a -> b a ++ <: :> %: ... <<= >>=", 0, 0);
}

/* Checks the #line limit in C23. */
static void
test_line_limit_c23(void)
{
	struct run_result result;

	/* C23 allows a line number up to 2147483647, as C99 does. */
	run_pedantic(PP_STD_C23, "#line 40000\nx\n", &result);
	expect_text(&result, "x", 0, 0);
	run_pedantic(PP_STD_C23, "#line 2147483647\nx\n", &result);
	expect_text(&result, "x", 0, 0);

	/* One more is a warning under -pedantic. */
	run_pedantic(PP_STD_C23, "#line 2147483648\nx\n", &result);
	expect_text(&result, "x", 0, 1);
}

/* Checks the corners of numbers, header names and attribute operands. */
static void
test_operand_edges(void)
{
	struct run_result result;
	struct run_config config;
	char directory[PATH_MAX_TEST];
	char include_directory[PATH_MAX_TEST];

	/* A separator after a hexadecimal prefix of either case needs the hexadecimal digits of both cases. */
	expect_if(PP_STD_C23, "0X1'F == 31", 1);
	expect_if(PP_STD_C23, "0X1'f == 31", 1);
	expect_if(PP_STD_C23, "0xA'b == 171", 1);
	expect_if(PP_STD_C23, "0x1'a == 26", 1);
	expect_if(PP_STD_C23, "0x1'A == 26", 1);
	expect_if(PP_STD_C23, "0x9'9 == 153", 1);
	expect_if(PP_STD_C23, "9'9 == 99", 1);
	expect_if(PP_STD_C23, "0x0'0 == 0", 1);
	expect_if(PP_STD_C23, "0x1'0 == 16", 1);
	expect_if(PP_STD_C23, "0B1'1 == 3", 1);
	expect_if(PP_STD_C23, "0X1'1 == 17", 1);

	/* A separator is not a digit of its own: it may not follow the prefix or stand next to a letter that is no digit. */
	expect_if_error(PP_STD_C23, "0X'1");
	expect_if_error(PP_STD_C23, "0B'1");
	expect_if_error(PP_STD_C23, "0x1'g");
	expect_if_error(PP_STD_C23, "0x1'G");
	expect_if_error(PP_STD_C23, "1'e");

	/* A binary constant of 63 and 64 digits fits 64 bits; one of 65 digits does not. */
	expect_if(PP_STD_C23, "0b111111111111111111111111111111111111111111111111111111111111111 == 0x7FFFFFFFFFFFFFFF", 1);
	expect_if(PP_STD_C23, "0b1111111111111111111111111111111111111111111111111111111111111111 == 0xFFFFFFFFFFFFFFFF", 1);
	expect_if(PP_STD_C23, "0b1000000000000000000000000000000000000000000000000000000000000000 == 0x8000000000000000", 1);
	expect_if(PP_STD_C23, "0b0001111111111111111111111111111111111111111111111111111111111111111 == 0xFFFFFFFFFFFFFFFF", 1);
	expect_if_error(PP_STD_C23, "0b11111111111111111111111111111111111111111111111111111111111111111");
	expect_if_error(PP_STD_C23, "0b10000000000000000000000000000000000000000000000000000000000000000");

	/* Each binary constant is warned about before C23 under -pedantic, and a constant of another base is not. */
	run_pedantic(PP_STD_C17, "#if 0b101 == 0b11 + 2\nY\n#endif\n", &result);
	expect_text(&result, "Y", 0, 2);
	run_pedantic(PP_STD_C17, "#if 5 == 5 && 0x5 == 5 && 05 == 5\nY\n#endif\n", &result);
	expect_text(&result, "Y", 0, 0);

	/* A number refused for its digits has no value, so the test around it cannot come out true. */
	expect_if_error(PP_STD_C23, "0x'1 == 0");
	expect_if_error(PP_STD_C23, "0b2 == 0");
	expect_if_error(PP_STD_C23, "0b102 == 0");
	expect_if_error(PP_STD_C23, "!__has_include()");
	expect_if_error(PP_STD_C23, "!__has_include(1)");

	/* The error of a number with separators names the number as it is without them. */
	run_standard(PP_STD_C23, "#if 1'000'000'000'000'000'000'000\nT\n#endif\n", &result);
	CHECK_U64(result.errors, 1);
	CHECK(strstr(result.diagnostics, "\"1000000000000000000000\" is too large") != NULL);

	/* Only the token right after "__has_include (" is read as a header name: the tokens after it are not. */
	expect_if(PP_STD_C23, "!__has_include(<no_such.h>) && 1 < 2 > 0", 1);
	expect_if(PP_STD_C23, "!__has_include(\"no_such.h\") && (1 < 2 > 0)", 1);

	/* A quote followed by a universal character name is a separator; one followed by a backslash that is no name is not. */
	run_standard(PP_STD_C23, "1'\\u00e9", &result);
	expect_text(&result, "1'\\u00e9", 0, 0);
	CHECK_U64(result.count, 1);
	run_standard(PP_STD_C23, "1'\\q", &result);
	CHECK_U64(result.errors, 1);
	CHECK_U64(result.count, 2);

	/* Before C23 the two colons of an attribute scope are two tokens, and each must be a colon. */
	expect_if(PP_STD_C17, "__has_c_attribute(a::b) == 0", 1);
	expect_if(PP_STD_C17, "__has_c_attribute(a : : b) == 0", 1);
	expect_if(PP_STD_C17, "__has_c_attribute(nodiscard) == 0", 1);
	expect_if_error(PP_STD_C17, "__has_c_attribute(a : b c)");
	expect_if_error(PP_STD_C17, "__has_c_attribute(a b : c)");
	expect_if_error(PP_STD_C17, "__has_c_attribute(a : : 1)");
	expect_if_error(PP_STD_C23, "__has_c_attribute(a : : b)");
	expect_if_error(PP_STD_C23, "__has_c_attribute(1::b)");
	expect_if_error(PP_STD_C23, "__has_c_attribute(a::1)");
	expect_if_error(PP_STD_C23, "__has_c_attribute(a:b)");

	/* A name that has underscores in its second character and at its end is not the __name__ form. */
	check_attribute(PP_STD_C23, "x_nodiscard__", 0);
	check_attribute(PP_STD_C23, "_xnodiscard__", 0);
	check_attribute(PP_STD_C23, "__nodiscard_x", 0);

	/* A #elifdef that follows a group already taken is not looked at, whatever its name says. */
	expect_standard(PP_STD_C23, "#define A\n#if 1\np\n#elifdef A\nq\n#elifdef A\nr\n#endif\n", "p", 0, 0);
	expect_standard(PP_STD_C23, "#if 1\np\n#elifndef B\nq\n#elifndef B\nr\n#endif\n", "p", 0, 0);
	expect_standard(PP_STD_C23, "#define A\n#if 0\n#elifdef A\nq\n#elifdef A\nr\n#endif\n", "q", 0, 0);
	expect_standard(PP_STD_C23, "#define A\n#if 1\np\n#elifdef A\nq\n#elifdef A\nA\nr\n#endif\n", "p", 0, 0);

	/* Writes the header tree, and searches the main file's directory for "..." and another one for <...>. */
	tree_setup();
	strcpy(directory, tree_root);
	strcpy(include_directory, tree_root);
	CHECK(strlen(include_directory) + 8 < sizeof(include_directory));
	strcat(include_directory, "/sub");
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C23;
	config.directory = directory;
	config.include_directory = include_directory;

	/* A quoted name is looked for next to the main file; an angled one only in the search path. */
	config.source = "#if __has_include(\"a.h\")\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#if __has_include(<a.h>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 0, 0);
	config.source = "#if __has_include(<s.h>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#if __has_include(\"s.h\")\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);

	/* The names that a macro stands for are searched the same way. */
	config.source = "#define H <a.h>\n#if __has_include(H)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 0, 0);
	config.source = "#define H \"a.h\"\n#if __has_include(H)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#define H <s.h>\n#if __has_include(H)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.include_directory = NULL;

	/* A name of one character, with no dot, is a name. */
	config.source = "#if __has_include(\"z\")\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);

	/* A space inside a name made of tokens is kept; the ones next to the angle brackets are not. */
	config.source = "#define E <a b.h>\n#if __has_include(E)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#define E < a.h >\n#if __has_include(E)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#define E <a  b.h>\n#if __has_include(E)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "yes", 0, 0);
	config.source = "#define E <ab.h>\n#if __has_include(E)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 0, 0);

	/* The first ">" ends the name, so tokens after it are an error, and so is an empty name. */
	config.source = "#define E <>a.h>\n#if __has_include(E)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 1, 0);
	config.source = "#define E <a.h> junk\n#if __has_include(E)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 1, 0);
	config.source = "#if __has_include(\"\")\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 1, 0);
	config.source = "#if __has_include(<>)\nyes\n#else\nno\n#endif\n";
	run_text(&config, &result);
	expect_text(&result, "no", 1, 0);

	/* A header with an #elifdef or #elifndef is no include guard: it is read again by the next #include. */
	config.source = "#include \"g.h\"\n#define Q\n#include \"g.h\"\n";
	run_text(&config, &result);
	expect_text(&result, "first second", 0, 0);
	config.source = "#include \"n.h\"\n#include \"n.h\"\n";
	run_text(&config, &result);
	expect_text(&result, "first second", 0, 0);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_elifdef();
	test_warning_directive();
	test_has_include();
	test_has_c_attribute();
	test_has_builtin();
	test_has_operators_in_text();
	test_has_attribute();
	test_has_feature();
	test_if_true_false();
	test_binary_constants();
	test_digit_separators();
	test_bitint_suffix_in_if();
	test_u8_char_prefix();
	test_coloncolon();
	test_utf8_identifiers();
	test_c23_predefines();
	test_has_operators_in_ifdef();
	test_separator_output();
	test_c23_regression();
	test_char_prefixes_in_if();
	test_line_limit_c23();
	test_operand_edges();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_c23");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
