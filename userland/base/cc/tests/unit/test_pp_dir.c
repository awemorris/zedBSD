/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the directives, include search and predefined macros.
 *
 * Every expectation is worked out by hand from the rules of C90 (the
 * draft's 3.8): the conditional groups and what a skipped group may
 * contain, #include and its three forms, #line, #error, #pragma, and the
 * meaning of the predefined macros of each target's psABI.  The tests run
 * a text through pp_open_memory and pp_next, as a file whose neighbours
 * are real files: the include tests write their headers under a directory
 * of the temporary directory whose name is fixed and whose files have
 * fixed contents, so that two runs at once write the same bytes.
 *
 * A result is compared as its tokens' spellings joined by one space.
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
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/*
 * The most tokens one run records, the longest text of their spellings,
 * and the longest path and message a test keeps.
 */
#define RUN_TOKENS_MAX	128
#define RUN_TEXT_MAX	4096
#define PATH_MAX_TEST	512
#define MESSAGE_MAX	4096

/*
 * The most tokens one run reads before it is judged not to end.
 */
#define RUN_GUARD	20000

/*
 * A header with text after the operands of eight directives: a warning for
 * each when it is a user's header.
 */
#define EXTRA_TOKENS_TEXT	"#pragma once extra\n#ifndef EXTRA_H extra\n#endif extra\n#undef EXTRA_H extra\n#if 1\n#else extra\n#endif\n#include \"empty.h\" extra\n#ident \"i\" extra\n#line 90 \"e.h\" extra\nEXTRA\n"

/*
 * One token as a test sees it, copied out of the run so that it outlives
 * the state.
 */
struct run_token {
	enum pp_token_kind kind;
	unsigned flags;
	unsigned depth;
	unsigned long line;
	unsigned long column;
	char file[128];
	char spelling[160];
};

/*
 * What running one text produced: its tokens, their spellings joined by
 * one space, the diagnostics, how many errors and warnings there were, and
 * how the run ended.
 */
struct run_result {
	struct run_token tokens[RUN_TOKENS_MAX];
	unsigned count;
	char text[RUN_TEXT_MAX];
	char messages[MESSAGE_MAX];
	unsigned long errors;
	unsigned long warnings;
	int stopped;
	int finished;
	int saw_failure;
};

/*
 * What one run is told: the text and its name, the target, the options of
 * the command line, and the switches of the preprocessor.
 */
struct run_config {
	const char *name;
	const char *source;
	const struct zc_target *target;
	const char *const *options;
	unsigned option_count;
	const char *const *include_dirs;
	unsigned include_count;
	const char *const *system_dirs;
	unsigned system_count;
	const char *const *quote_dirs;
	unsigned quote_count;
	const char *const *after_dirs;
	unsigned after_count;
	const char *const *forced_includes;
	unsigned forced_count;
	const char *standard_dir;
	int no_standard_includes;
	int no_library_includes;
	enum pp_standard standard;
	int assembler;
	int preprocessed;
	int pedantic;
	int pedantic_errors;
	int keep_pragmas;
	int keep_last_line;	/* 1 to open the source as it is, 0 to end its last line with a new-line first */
	int has_source_epoch;
	long source_epoch;
};

/*
 * One predefined macro as a test expects it: its name and what a use of it
 * expands to, as the tokens joined by one space.  A macro the target does
 * not define expands to its own name.  The end of a table is a NULL name.
 */
struct macro_expect {
	const char *name;
	const char *value;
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

/*
 * The directory the include tests write their headers under, as a path
 * (the system's temporary directory and a fixed name), set up once by main.
 */
static char tree_root[PATH_MAX_TEST];

static void run_config_init(struct run_config *config, const char *source);
static void harness_open(struct harness *harness, const struct run_config *config);
static void harness_close(struct harness *harness);
static void run_read(struct harness *harness, struct run_result *result);
static void run_text(const struct run_config *config, struct run_result *result);
static void run_default(const char *source, struct run_result *result);
static void expect_text(const struct run_result *result, const char *expected, unsigned long errors, unsigned long warnings);
static void expect_default(const char *source, const char *expected, unsigned long errors, unsigned long warnings);
static void tree_path(char *out, size_t size, const char *relative);
static void tree_make_dir(const char *relative);
static void tree_write(const char *relative, const char *contents);
static void tree_setup(void);
static void check_open_by_path(const char *path);
static void check_open_fails(const char *path);
static void check_stopped_run(const struct run_config *config);
static void power_of_two(struct zc_fp *value, int32_t exponent);
static void check_ldbl_macro(const struct zc_target *target, const char *name, const struct zc_fp *expected);
static void check_macro_table(const struct zc_target *target, const struct macro_expect *table);
static void check_limits_condition(const struct zc_target *target, const char *condition, const char *expected);

/*
 * Fills config with the defaults of everything but the text.
 */
static void
run_config_init(
	struct run_config *config,
	const char *source)
{
	/* Zero is the default of every switch; the file is named t.c. */
	memset(config, 0, sizeof(*config));
	config->name = "t.c";
	config->source = source;
}

/*
 * Opens a state over config's text with its options applied.
 */
static void
harness_open(
	struct harness *harness,
	const struct run_config *config)
{
	struct pp_define *define;
	const char **slot;
	char *text;
	size_t length;
	unsigned index;

	/* Starts from the target's options, then sets the switches. */
	pp_options_init(&harness->options, config->target);
	harness->options.standard_dir = config->standard_dir;
	harness->options.no_standard_includes = config->no_standard_includes;
	harness->options.no_library_includes = config->no_library_includes;
	harness->options.assembler = config->assembler;
	harness->options.preprocessed = config->preprocessed;
	harness->options.standard = config->standard;
	harness->options.pedantic = config->pedantic;
	harness->options.pedantic_errors = config->pedantic_errors;
	harness->options.has_source_epoch = config->has_source_epoch;
	harness->options.source_epoch = config->source_epoch;

	/* Adds the directories, in order. */
	for (index = 0; index < config->include_count; index++) {
		slot = zc_vec_push(&harness->options.include_dirs);
		*slot = config->include_dirs[index];
	}

	for (index = 0; index < config->system_count; index++) {
		slot = zc_vec_push(&harness->options.system_dirs);
		*slot = config->system_dirs[index];
	}

	for (index = 0; index < config->quote_count; index++) {
		slot = zc_vec_push(&harness->options.quote_dirs);
		*slot = config->quote_dirs[index];
	}

	for (index = 0; index < config->after_count; index++) {
		slot = zc_vec_push(&harness->options.after_dirs);
		*slot = config->after_dirs[index];
	}

	for (index = 0; index < config->forced_count; index++) {
		slot = zc_vec_push(&harness->options.forced_includes);
		*slot = config->forced_includes[index];
	}

	/* Turns each "-D" or "-U" text into the option that pp_open_memory applies. */
	for (index = 0; index < config->option_count; index++) {
		define = zc_vec_push(&harness->options.defines);
		define->undefine = 0;
		if (config->options[index][1] == 'U')
			define->undefine = 1;
		define->text = config->options[index] + 2;
	}

	/* Sends the diagnostics to a scratch stream, which is read back afterwards. */
	harness->stream = tmpfile();
	CHECK(harness->stream != NULL);
	zc_diag_init(&harness->diag, "test", harness->stream);

	/* Opens the text, ended by a new-line unless the test leaves it out, as a file. */
	length = strlen(config->source);
	text = zc_xmalloc(length + 2);
	memcpy(text, config->source, length);
	if (config->keep_last_line == 0 && (length == 0 || text[length - 1] != '\n')) {
		text[length] = '\n';
		length++;
	}

	text[length] = '\0';
	harness->pp = pp_open_memory(&harness->options, config->name, text, length, &harness->diag);
	free(text);
	CHECK(harness->pp != NULL);
	if (harness->pp != NULL)
		harness->pp->keep_pragmas = config->keep_pragmas;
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
	pp_options_free(&harness->options);
	if (harness->stream != NULL)
		fclose(harness->stream);
}

/*
 * Reads the run to its end and records the tokens and the diagnostics.
 */
static void
run_read(
	struct harness *harness,
	struct run_result *result)
{
	struct pp_token token;
	struct run_token *saved;
	size_t used;
	size_t length;
	size_t read_count;
	unsigned guard;
	int status;

	memset(result, 0, sizeof(*result));
	if (harness->pp == NULL)
		return;

	/* Reads tokens until the end, with a bound against a run that does not end. */
	used = 0;
	guard = 0;
	for (;;) {
		status = pp_next(harness->pp, &token);
		if (status < 0) {
			result->saw_failure = 1;
			break;
		}

		if (status == 0) {
			result->finished = 1;
			break;
		}

		guard++;
		if (guard > RUN_GUARD)
			break;

		/* A returned token is a real one. */
		CHECK(token.kind != PP_TOKEN_END);
		CHECK(token.spelling != NULL);
		CHECK_U64(token.length, strlen(token.spelling));

		/* Copies the token out, since its spelling dies with the state. */
		if (result->count < RUN_TOKENS_MAX) {
			saved = &result->tokens[result->count];
			saved->kind = token.kind;
			saved->flags = token.flags;
			saved->depth = token.depth;
			saved->line = token.loc.line;
			saved->column = token.loc.column;
			saved->file[0] = '\0';
			if (token.loc.file != NULL && strlen(token.loc.file) < sizeof(saved->file))
				strcpy(saved->file, token.loc.file);
			saved->spelling[0] = '\0';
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

	/* Records the end of the run. */
	result->errors = harness->diag.error_count;
	result->warnings = harness->diag.warning_count;
	result->stopped = harness->pp->stopped;
	fflush(harness->stream);
	rewind(harness->stream);
	read_count = fread(result->messages, 1, sizeof(result->messages) - 1, harness->stream);
	result->messages[read_count] = '\0';
}

/*
 * Runs a configuration's text to its end and releases the state.
 */
static void
run_text(
	const struct run_config *config,
	struct run_result *result)
{
	struct harness harness;

	/* Opens, reads everything, closes. */
	harness_open(&harness, config);
	run_read(&harness, result);
	harness_close(&harness);
}

/*
 * Runs a text with no option at all.
 */
static void
run_default(
	const char *source,
	struct run_result *result)
{
	struct run_config config;

	/* Fills the configuration and runs. */
	run_config_init(&config, source);
	run_text(&config, result);
}

/*
 * Checks the text of a run and its counts of errors and warnings; the messages are shown when it does not match.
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
		printf("messages:\n%s", result->messages);

	/* The run must have come to its end, and said what the rules of C90 give. */
	CHECK_I64(result->finished, 1);
	CHECK_STR(result->text, expected);
	CHECK_U64(result->errors, errors);
	CHECK_U64(result->warnings, warnings);
}

/*
 * Runs a text with no option and checks its result.
 */
static void
expect_default(
	const char *source,
	const char *expected,
	unsigned long errors,
	unsigned long warnings)
{
	struct run_result result;

	/* Runs and compares. */
	run_default(source, &result);
	expect_text(&result, expected, errors, warnings);
}

/*
 * Makes the path of a file or directory of the include tests' tree.
 */
static void
tree_path(
	char *out,
	size_t size,
	const char *relative)
{
	size_t root_length;
	size_t relative_length;

	/* The path is the root, a slash and the relative name; the sizes are fixed by the tests. */
	root_length = strlen(tree_root);
	relative_length = strlen(relative);
	CHECK(root_length + relative_length + 2 < size);
	memcpy(out, tree_root, root_length);
	out[root_length] = '/';
	memcpy(out + root_length + 1, relative, relative_length + 1);
}

/*
 * Makes a directory of the tree (one level), which may already exist.
 */
static void
tree_make_dir(
	const char *relative)
{
	char path[PATH_MAX_TEST];
	int status;

	/* An existing directory is fine: the tree has the same contents in every run. */
	tree_path(path, sizeof(path), relative);
	status = mkdir(path, 0777);
	if (status != 0)
		CHECK(errno == EEXIST);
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

	/* The write is atomic, so two runs writing the same bytes do not disturb each other. */
	tree_path(path, sizeof(path), relative);
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);
}

/*
 * Makes the tree of headers the include tests use, under the temporary directory.
 *
 *   a.h              HERE            (next to main.c)
 *   work/            has no a.h
 *   inc1/a.h         INC1            inc1/incmac.h  inctok
 *   inc2/a.h         INC2
 *   sys/a.h          SYS             sys/sysmac.h   a macro and a token of a system header
 *   std/a.h          STD
 *   sub/b.h          includes "c.h"  sub/c.h        C
 *   once.h, guard.h and others: see the lines below.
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
	strcpy(tree_root + length, "/zcc-test-pp-dir-XXXXXX");
	CHECK(mkdtemp(tree_root) != NULL);

	/* The directories. */
	tree_make_dir("work");
	tree_make_dir("inc1");
	tree_make_dir("inc2");
	tree_make_dir("sys");
	tree_make_dir("std");
	tree_make_dir("sub");
	tree_make_dir("quote");
	tree_make_dir("after");

	/* The files that tell the search order apart. */
	tree_write("a.h", "HERE\n");
	tree_write("inc1/a.h", "INC1\n");
	tree_write("inc2/a.h", "INC2\n");
	tree_write("sys/a.h", "SYS\n");
	tree_write("std/a.h", "STD\n");
	tree_write("std/stdint.h", "#include <inner.h>\n#include \"near.h\"\nFREE\n");
	tree_write("std/inner.h", "INNER\n");
	tree_write("std/near.h", "NEAR\n");
	tree_write("std/stdio.h", "HOSTED\n");
	tree_write("sub/b.h", "#include \"c.h\"\nB\n");
	tree_write("sub/c.h", "C\n");

	/* The files of the -iquote, -idirafter and -include tests. */
	tree_write("quote/q.h", "QUOTE\n");
	tree_write("quote/a.h", "QA\n");
	tree_write("after/a.h", "AFTER\n");
	tree_write("after/z.h", "ZAFTER\n");
	tree_write("force1.h", "#define X 3\nF1\n");
	tree_write("force2.h", "F2 X\n");
	tree_write("forcea.h", "#include \"forceb.h\"\n");
	tree_write("forceb.h", "#pragma once\nstruct s { int x; };\n");

	/* The files that read once. */
	tree_write("once.h", "#pragma once\nONCE\n");
	tree_write("oncex.h", "#pragma once extra more\nONCEX\n");
	tree_write("guard.h", "#ifndef GUARD_H\n#define GUARD_H\nGUARD\n#endif\n");
	tree_write("guard2.h", "junk\n#ifndef G2\n#define G2\nG2TEXT\n#endif\n");
	tree_write("guard3.h", "#ifndef G3\n#define G3\nA3\n#else\nB3\n#endif\n");
	tree_write("guard4.h", "#ifndef G4\n#define G4\nX4\n#endif\ntail\n");
	tree_write("guard5.h", "/* a comment */\n\n#ifndef G5\n#define G5\nG5TEXT\n#endif\n/* the end */\n");

	/* The files of the error and flag tests. */
	tree_write("self.h", "x\n#include \"self.h\"\n");
	tree_write("open_if.h", "#if 1\nOPEN\n");
	tree_write("inc1/incmac.h", "inctok\n");
	tree_write("sys/sysmac.h", "#define SYSM sysvalue\nsystok\n");
	tree_write("macro.h", "#define FROM_HEADER 7\n");

	/* Text after the operands of every directive that may have it, for a user's header and a system one. */
	tree_write("markers.h", "# 30 \"main.c\" 2\nMARKED\n# 1 \"m.c\" 1\n");
	tree_write("empty.h", "");
	tree_write("sys/empty.h", "");
	tree_write("extra.h", EXTRA_TOKENS_TEXT);
	tree_write("sys/extra.h", EXTRA_TOKENS_TEXT);
	tree_write("sys/pragmac.h", "#define PRAGOP _Pragma(\"foo\")\n");
	tree_write("sys/oncemac.h", "#define ONCEOP _Pragma(\"once extra\")\n");
	tree_write("main_file.c", "#define MAINDEF 5\nMAINDEF here\n");

	/* A header whose last line has no new-line. */
	tree_write("inc1/nonl.h", "NONL");

	/* The files of the #include_next tests. */
	tree_write("inc1/n.h", "N1\n#include_next <n.h>\n");
	tree_write("inc2/n.h", "N2\n");
	tree_write("inc1/only.h", "ONLY\n");
	tree_write("inc1/hn.h", "#if __has_include_next(<n.h>)\nNEXT_YES\n#else\nNEXT_NO\n#endif\n");
	tree_write("inc1/hno.h", "#if __has_include_next(<only.h>)\nONLY_YES\n#else\nONLY_NO\n#endif\n");
	tree_write("inc1/chain.h", "C1\n#include_next <chain.h>\n");
	tree_write("inc2/chain.h", "C2\n#include_next <chain.h>\n");
	tree_write("sys/chain.h", "CS\n#include_next <chain.h>\n");
	tree_write("std/chain.h", "CD\n#include_next <chain.h>\n");
	tree_write("after/chain.h", "CA\n");
	tree_write("inc2/last.h", "LAST\n#include_next <last.h>\n");

	/* The files of the tests of a macro's name and its '(' in two files. */
	tree_write("paren.h", "(1, 2)\n");
	tree_write("tailname.h", "T\nf\n");
}

/*
 * Opens a file of the tree by its path and checks its first token.
 *
 * The file's text is "#define MAINDEF 5" and a line that uses it, so the
 * first token is the 5 the directive gave.
 */
static void
check_open_by_path(
	const char *path)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_token token;
	FILE *stream;
	int status;

	/* Opens the file as the main file of a run with no target and no standard directory. */
	pp_options_init(&options, NULL);
	options.standard_dir = NULL;
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = pp_open(&options, path, &diag);
	CHECK(pp != NULL);

	/* Reads the first token. */
	status = 0;
	if (pp != NULL)
		status = pp_next(pp, &token);
	CHECK_I64(status, 1);
	if (status == 1)
		CHECK_STR(token.spelling, "5");

	/* Releases everything. */
	if (pp != NULL)
		pp_close(pp);
	pp_options_free(&options);
	fclose(stream);
}

/*
 * Checks that a main file that cannot be read is an error and gives no state.
 */
static void
check_open_fails(
	const char *path)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	FILE *stream;

	/* Tries to open it. */
	pp_options_init(&options, NULL);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = pp_open(&options, path, &diag);
	CHECK(pp == NULL);
	CHECK_U64(diag.error_count, 1);

	/* Releases everything. */
	if (pp != NULL)
		pp_close(pp);
	pp_options_free(&options);
	fclose(stream);
}

/*
 * Checks that a run that includes a file nested past the limit answers -1 once and the end after.
 */
static void
check_stopped_run(
	const struct run_config *config)
{
	struct harness harness;
	struct pp_token token;
	int status;
	int again;

	/* Reads past the tokens before the failure, then once more. */
	harness_open(&harness, config);
	status = pp_next(harness.pp, &token);
	while (status == 1)
		status = pp_next(harness.pp, &token);
	again = pp_next(harness.pp, &token);
	CHECK_I64(status, -1);
	CHECK_I64(again, 0);
	CHECK_I64(token.kind, PP_TOKEN_END);
	harness_close(&harness);
}

/* Checks define undef directives. */
static void
test_define_undef_directives(void)
{
	/* #define and #undef lines act on the lines that follow them. */
	expect_default("#define A 1\n#define F(x) x+1\nA F(2)\n#undef A\nA\n#define A 2\nA\n", "1 2 + 1 A 2", 0, 0);

	/* A macro may be undefined when it is not defined; the line ends the directive. */
	expect_default("#undef B\nB\n", "B", 0, 0);

	/* Redefinition: the same definition is silent, a different one is a warning. */
	expect_default("#define A 1\n#define A 1\nA\n", "1", 0, 0);
	expect_default("#define A 1\n#define A 2\nA\n", "2", 0, 1);

	/* A directive's name may be written with a space after the '#' and with a comment before it. */
	expect_default("# define A 1\n  #  define B 2\n/* c */ # define C 3\nA B C\n", "1 2 3", 0, 0);

	/* Errors: no name, a name that is not an identifier, defined, and the built-in macros. */
	expect_default("#define\n", "", 1, 0);
	expect_default("#define 3 4\n", "", 1, 0);
	expect_default("#define defined 1\n", "", 1, 0);
	expect_default("#undef\n", "", 1, 0);
	expect_default("#undef 3\n", "", 1, 0);
	expect_default("#undef defined\n", "", 1, 0);
	expect_default("#undef __FILE__\n__FILE__\n", "\"t.c\"", 1, 0);
	expect_default("#define __LINE__ 7\n__LINE__\n", "2", 1, 0);

	/* Text after the name of #undef is a warning. */
	expect_default("#define A 1\n#undef A extra\nA\n", "A", 0, 1);

	/* A directive that is not at the start of a line is not a directive. */
	expect_default("x #define A 1\nA\n", "x # define A 1 A", 0, 0);

	/* The null directive, a '#' alone, does nothing. */
	expect_default("#\nx\n# \ny\n", "x y", 0, 0);

	/* A macro defined by a directive is used in the same way as one from the command line, in a function-like call across lines. */
	expect_default("#define F(a, b) a - b\nF(1,\n2)\n", "1 - 2", 0, 0);

	/* A directive ends at its line, and a backslash-newline continues it. */
	expect_default("#define LONG 1 \\\n + 2\nLONG\n", "1 + 2", 0, 0);
}

/* Checks conditionals. */
static void
test_conditionals(void)
{
	static const char *const options[] = { "-DX=1" };
	struct run_config config;
	struct run_result result;

	/* The group of the first true condition is taken, and no later one. */
	expect_default("#if 0\na\n#elif 1\nb\n#else\nc\n#endif\nd\n", "b d", 0, 0);
	expect_default("#if 1\na\n#elif 1\nb\n#else\nc\n#endif\n", "a", 0, 0);
	expect_default("#if 0\na\n#elif 0\nb\n#else\nc\n#endif\n", "c", 0, 0);
	expect_default("#if 0\na\n#elif 0\nb\n#elif 1\nc\n#elif 1\nd\n#endif\n", "c", 0, 0);
	expect_default("#if 1\na\n#endif\n#if 0\nb\n#endif\n", "a", 0, 0);

	/* Groups nest; a group inside one that is not taken is not taken whatever its test. */
	expect_default("#if 1\n#if 0\nx\n#else\ny\n#endif\n#endif\n", "y", 0, 0);
	expect_default("#if 0\n#if 1\nx\n#else\ny\n#endif\n#else\nz\n#endif\n", "z", 0, 0);
	expect_default("#if 0\n#if 1\n#elif 1\n#else\n#endif\n#endif\nafter\n", "after", 0, 0);

	/* A skipped group may hold an invalid directive and a stray quote without a diagnostic (C90 3.8.1). */
	expect_default("#if 0\n#foo bar\n it's here\n#bad 'x\n\"never closed\n#endif\nok\n", "ok", 0, 0);
	expect_default("#if 0\n/* # if the comment hides this */\n#endif\nok\n", "ok", 0, 0);

	/* A skipped group's tests are not evaluated: no division by zero, no #include of a missing file. */
	expect_default("#if 0\n#if 1/0\n#endif\n#include \"nowhere.h\"\n#define A 1\n#endif\nA\n", "A", 0, 0);

	/* A test after a taken group is not evaluated either. */
	expect_default("#if 1\na\n#elif 1/0\nb\n#endif\n", "a", 0, 0);

	/* A test before the taken group that is false is evaluated, and an error in it counts. */
	expect_default("#if 0\na\n#elif 1/0\nb\n#else\nc\n#endif\n", "c", 1, 0);

	/* A directive written with a comment before the '#' ends a skipped group too. */
	expect_default("#if 0\nx\n/* c */ #endif\ny\n", "y", 0, 0);
	expect_default("#if 0\nx\n/* a\nb */ #else\ny\n#endif\n", "y", 0, 0);

	/* Misplaced directives: an #elif or #else after #else, a stray #endif, #else or #elif. */
	expect_default("#if 0\n#else\n#elif 1\n#endif\n", "", 1, 0);
	expect_default("#if 0\n#else\n#else\n#endif\n", "", 1, 0);
	expect_default("#endif\n", "", 1, 0);
	expect_default("#else\n", "", 1, 0);
	expect_default("#elif 1\n", "", 1, 0);

	/* A group left open at the end of the file is an error at the line of its #if. */
	run_default("a\n#if 1\nb\n#if 0\nc\n", &result);
	expect_text(&result, "a b", 2, 0);
	CHECK(strstr(result.messages, "t.c:2:") != NULL);
	CHECK(strstr(result.messages, "t.c:4:") != NULL);

	/* Text after #else and #endif is a warning, not an error. */
	expect_default("#if 1\na\n#else junk\nb\n#endif junk\n", "a", 0, 2);

	/* An expression with a macro, and an identifier that is not a macro. */
	run_config_init(&config, "#if X == 1\na\n#endif\n#if Y\nb\n#endif\n#if defined X && !defined Y\nc\n#endif\n");
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "a c", 0, 0);

	/* A test that is an error is false, and the group goes on to its #else. */
	expect_default("#if 1.5\na\n#else\nb\n#endif\n", "b", 1, 0);
	expect_default("#if\na\n#else\nb\n#endif\n", "b", 1, 0);

	/* The line numbers of tokens after a skipped group are those of the file. */
	run_default("#if 0\nx\ny\n#endif\nz\n", &result);
	expect_text(&result, "z", 0, 0);
	CHECK_U64(result.tokens[0].line, 5);
}

/* Checks ifdef ifndef. */
static void
test_ifdef_ifndef(void)
{
	static const char *const options[] = { "-DX" };
	struct run_config config;
	struct run_result result;

	/* The two tests, with a name that is defined and one that is not. */
	run_config_init(&config, "#ifdef X\na\n#endif\n#ifndef X\nb\n#endif\n#ifdef Y\nc\n#else\nd\n#endif\n#ifndef Y\ne\n#endif\n");
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "a d e", 0, 0);

	/* A name that was undefined is not defined; one defined by a directive is. */
	expect_default("#define Y 1\n#ifdef Y\na\n#endif\n#undef Y\n#ifdef Y\nb\n#else\nc\n#endif\n", "a c", 0, 0);

	/* The built-in macros are defined, and defined has no meaning to #ifdef. */
	expect_default("#ifdef __FILE__\na\n#endif\n#ifdef __LINE__\nb\n#endif\n#ifdef defined\nc\n#endif\n", "a b", 0, 0);

	/* A missing or invalid name is an error; the group is not taken and still needs its #endif. */
	expect_default("#ifdef\na\n#else\nb\n#endif\nc\n", "b c", 1, 0);
	expect_default("#ifndef\na\n#else\nb\n#endif\nc\n", "b c", 1, 0);
	expect_default("#ifdef 3\na\n#else\nb\n#endif\n", "b", 1, 0);
	expect_default("#ifndef 3\na\n#else\nb\n#endif\n", "b", 1, 0);

	/* Text after the name is a warning, and the test still works. */
	expect_default("#ifdef Y junk\na\n#else\nb\n#endif\n", "b", 0, 1);
	expect_default("#ifndef Y junk\na\n#else\nb\n#endif\n", "a", 0, 1);

	/* Nested tests in a group that is not taken, and #elif after #ifdef. */
	expect_default("#ifdef Y\n#ifdef Z\n#endif\n#elif 1\nok\n#endif\n", "ok", 0, 0);
	expect_default("#ifndef Y\n#ifndef Z\nin\n#endif\n#endif\n", "in", 0, 0);
}

/* Checks the search of -iquote and -idirafter, and the files of -include. */
static void
test_include_extra_options(void)
{
	struct run_config config;
	struct run_result result;
	char quote[PATH_MAX_TEST];
	char after[PATH_MAX_TEST];
	char inc1[PATH_MAX_TEST];
	char std[PATH_MAX_TEST];
	char main_work[PATH_MAX_TEST];
	char force1[PATH_MAX_TEST];
	char force2[PATH_MAX_TEST];
	char forcea[PATH_MAX_TEST];
	char forceb[PATH_MAX_TEST];
	const char *quote_dirs[1];
	const char *after_dirs[1];
	const char *include_dirs[1];
	const char *forced[2];

	tree_path(quote, sizeof(quote), "quote");
	tree_path(after, sizeof(after), "after");
	tree_path(inc1, sizeof(inc1), "inc1");
	tree_path(std, sizeof(std), "std");
	tree_path(main_work, sizeof(main_work), "work/main.c");
	tree_path(force1, sizeof(force1), "force1.h");
	tree_path(force2, sizeof(force2), "force2.h");
	tree_path(forcea, sizeof(forcea), "forcea.h");
	tree_path(forceb, sizeof(forceb), "forceb.h");
	quote_dirs[0] = quote;
	after_dirs[0] = after;
	include_dirs[0] = inc1;
	forced[0] = force1;
	forced[1] = force2;

	/* -iquote: a "..." name finds q.h there; a <...> name does not. */
	run_config_init(&config, "#include \"q.h\"\n");
	config.name = main_work;
	config.quote_dirs = quote_dirs;
	config.quote_count = 1;
	run_text(&config, &result);
	expect_text(&result, "QUOTE", 0, 0);
	run_config_init(&config, "#include <q.h>\n");
	config.name = main_work;
	config.quote_dirs = quote_dirs;
	config.quote_count = 1;
	run_text(&config, &result);
	expect_text(&result, "", 1, 0);

	/* -iquote comes before -I for a "..." name, and has no effect on a <...> name. */
	run_config_init(&config, "#include \"a.h\"\n");
	config.name = main_work;
	config.quote_dirs = quote_dirs;
	config.quote_count = 1;
	config.include_dirs = include_dirs;
	config.include_count = 1;
	run_text(&config, &result);
	expect_text(&result, "QA", 0, 0);
	run_config_init(&config, "#include <a.h>\n");
	config.name = main_work;
	config.quote_dirs = quote_dirs;
	config.quote_count = 1;
	config.include_dirs = include_dirs;
	config.include_count = 1;
	run_text(&config, &result);
	expect_text(&result, "INC1", 0, 0);

	/* -idirafter: searched after the standard directory, for both forms. */
	run_config_init(&config, "#include <a.h>\n");
	config.name = main_work;
	config.standard_dir = std;
	config.after_dirs = after_dirs;
	config.after_count = 1;
	run_text(&config, &result);
	expect_text(&result, "STD", 0, 0);
	run_config_init(&config, "#include <z.h>\n");
	config.name = main_work;
	config.standard_dir = std;
	config.after_dirs = after_dirs;
	config.after_count = 1;
	run_text(&config, &result);
	expect_text(&result, "ZAFTER", 0, 0);
	run_config_init(&config, "#include \"z.h\"\n");
	config.name = main_work;
	config.standard_dir = std;
	config.after_dirs = after_dirs;
	config.after_count = 1;
	run_text(&config, &result);
	expect_text(&result, "ZAFTER", 0, 0);

	/* -include: the files are read in order before the main file, and a macro one defines is seen by the next and by the main file. */
	run_config_init(&config, "int y = X;\n");
	config.name = main_work;
	config.forced_includes = forced;
	config.forced_count = 2;
	run_text(&config, &result);
	expect_text(&result, "F1 F2 3 int y = 3 ;", 0, 0);

	/* A file that cannot be found is an error that names it; the main file is still read. */
	forced[0] = "no-such-forced.h";
	run_config_init(&config, "ok\n");
	config.name = main_work;
	config.forced_includes = forced;
	config.forced_count = 1;
	run_text(&config, &result);
	expect_text(&result, "ok", 1, 0);
	CHECK(strstr(result.messages, "-include: cannot find 'no-such-forced.h'") != NULL);

	/* Each -include file is read on its own, not inside the next one: a file that the first one includes and that has #pragma once is not read a second time. */
	forced[0] = forcea;
	forced[1] = forceb;
	run_config_init(&config, "ok\n");
	config.name = main_work;
	config.forced_includes = forced;
	config.forced_count = 2;
	run_text(&config, &result);
	expect_text(&result, "struct s { int x ; } ; ok", 0, 0);

	/* Files that cannot be found are reported in the order of the command line. */
	forced[0] = "nx1-forced.h";
	forced[1] = "nx2-forced.h";
	run_config_init(&config, "ok\n");
	config.name = main_work;
	config.forced_includes = forced;
	config.forced_count = 2;
	run_text(&config, &result);
	expect_text(&result, "ok", 2, 0);
	{
		const char *first;
		const char *second;

		first = strstr(result.messages, "nx1-forced.h");
		second = strstr(result.messages, "nx2-forced.h");
		CHECK(first != NULL);
		CHECK(second != NULL);
		if (first != NULL && second != NULL)
			CHECK(first < second);
	}
}

/* Checks include search. */
static void
test_include_search(void)
{
	struct run_config config;
	struct run_result result;
	const struct zc_vec *dependencies;
	const struct pp_dependency *dependency;
	struct harness harness;
	char inc1[PATH_MAX_TEST];
	char inc2[PATH_MAX_TEST];
	char sub[PATH_MAX_TEST];
	char sys[PATH_MAX_TEST];
	char std[PATH_MAX_TEST];
	char main_here[PATH_MAX_TEST];
	char main_work[PATH_MAX_TEST];
	char absolute[PATH_MAX_TEST];
	char text[PATH_MAX_TEST + 16];
	const char *dirs_12[2];
	const char *dirs_21[2];
	const char *one_dir[1];

	tree_path(inc1, sizeof(inc1), "inc1");
	tree_path(inc2, sizeof(inc2), "inc2");
	tree_path(sub, sizeof(sub), "sub");
	tree_path(sys, sizeof(sys), "sys");
	tree_path(std, sizeof(std), "std");
	tree_path(main_here, sizeof(main_here), "main.c");
	tree_path(main_work, sizeof(main_work), "work/main.c");
	dirs_12[0] = inc1;
	dirs_12[1] = inc2;
	dirs_21[0] = inc2;
	dirs_21[1] = inc1;

	/* A "..." name is tried next to the including file first, then -I in order. */
	run_config_init(&config, "#include \"a.h\"\n");
	config.name = main_work;
	config.include_dirs = dirs_12;
	config.include_count = 2;
	run_text(&config, &result);
	expect_text(&result, "INC1", 0, 0);
	config.include_dirs = dirs_21;
	run_text(&config, &result);
	expect_text(&result, "INC2", 0, 0);

	/* The directory of the including file wins over -I. */
	config.name = main_here;
	config.include_dirs = dirs_12;
	run_text(&config, &result);
	expect_text(&result, "HERE", 0, 0);

	/* A <...> name is not tried next to the including file: -I, -isystem, the standard directory, in that order. */
	run_config_init(&config, "#include <a.h>\n");
	config.name = main_here;
	config.include_dirs = dirs_12;
	config.include_count = 2;
	one_dir[0] = sys;
	config.system_dirs = one_dir;
	config.system_count = 1;
	config.standard_dir = std;
	run_text(&config, &result);
	expect_text(&result, "INC1", 0, 0);
	config.include_count = 0;
	run_text(&config, &result);
	expect_text(&result, "SYS", 0, 0);
	config.system_count = 0;
	run_text(&config, &result);
	expect_text(&result, "STD", 0, 0);

	/* With -nostdinc the standard directory is not searched: the file is not found. */
	config.no_standard_includes = 1;
	run_text(&config, &result);
	expect_text(&result, "", 1, 0);
	config.no_standard_includes = 0;

	/* With -nostdlibinc the standard directory is searched only for a freestanding header and from the files found there. */
	config.no_library_includes = 1;
	run_text(&config, &result);
	expect_text(&result, "", 1, 0);
	run_config_init(&config, "#include <stdint.h>\n");
	config.name = main_here;
	config.standard_dir = std;
	config.no_library_includes = 1;
	run_text(&config, &result);
	expect_text(&result, "INNER NEAR FREE", 0, 0);
	run_config_init(&config, "#include <stdio.h>\n");
	config.name = main_here;
	config.standard_dir = std;
	config.no_library_includes = 1;
	run_text(&config, &result);
	expect_text(&result, "", 1, 0);
	config.no_library_includes = 0;
	run_text(&config, &result);
	expect_text(&result, "HOSTED", 0, 0);

	/* -nostdinc wins over -nostdlibinc: not even a freestanding header is found. */
	run_config_init(&config, "#include <stdint.h>\n");
	config.name = main_here;
	config.standard_dir = std;
	config.no_library_includes = 1;
	config.no_standard_includes = 1;
	run_text(&config, &result);
	expect_text(&result, "", 1, 0);

	/* The same name through "..." falls back to the same lists after the directory of the file. */
	run_config_init(&config, "#include \"a.h\"\n");
	config.name = main_work;
	config.standard_dir = std;
	run_text(&config, &result);
	expect_text(&result, "STD", 0, 0);

	/* A header's own #include "..." is found in its directory, though the main file is elsewhere. */
	run_config_init(&config, "#include <b.h>\nafter\n");
	config.name = main_work;
	one_dir[0] = sub;
	config.include_dirs = one_dir;
	config.include_count = 1;
	run_text(&config, &result);
	expect_text(&result, "C B after", 0, 0);

	/* The tokens of an included file carry its name, its lines and the include depth. */
	CHECK_U64(result.tokens[0].depth, 2);
	CHECK_U64(result.tokens[1].depth, 1);
	CHECK_U64(result.tokens[2].depth, 0);
	CHECK(strstr(result.tokens[0].file, "sub/c.h") != NULL);
	CHECK_U64(result.tokens[0].line, 1);
	CHECK(strstr(result.tokens[1].file, "sub/b.h") != NULL);
	CHECK_U64(result.tokens[1].line, 2);
	CHECK_STR(result.tokens[2].file, main_work);
	CHECK_U64(result.tokens[2].line, 2);

	/* An absolute name is not searched for. */
	tree_path(absolute, sizeof(absolute), "inc2/a.h");
	CHECK(strlen(absolute) + 16 < sizeof(text));
	strcpy(text, "#include \"");
	strcat(text, absolute);
	strcat(text, "\"\n");
	run_config_init(&config, text);
	config.name = main_work;
	run_text(&config, &result);
	expect_text(&result, "INC2", 0, 0);

	/* The headers a run opened are listed once each, in the order they were first opened, system or not. */
	run_config_init(&config, "#include \"a.h\"\n#include <b.h>\n#include \"a.h\"\n#include <a.h>\n");
	config.name = main_work;
	config.include_dirs = dirs_12;
	config.include_count = 2;
	one_dir[0] = sys;
	config.system_dirs = one_dir;
	config.system_count = 1;
	harness_open(&harness, &config);
	run_read(&harness, &result);
	dependencies = pp_dependencies(harness.pp);
	CHECK_U64(dependencies->count, 1);
	if (dependencies->count > 0) {
		dependency = zc_vec_at(dependencies, 0);
		CHECK(strstr(dependency->path, "inc1/a.h") != NULL);
		CHECK_I64(dependency->system, 0);
	}

	CHECK_STR(pp_presumed_file(harness.pp), main_work);
	harness_close(&harness);
	expect_text(&result, "INC1 INC1 INC1", 1, 0);

	/* A header found through -isystem is listed as a system header. */
	run_config_init(&config, "#include <a.h>\n#include <a.h>\n");
	config.name = main_work;
	one_dir[0] = sys;
	config.system_dirs = one_dir;
	config.system_count = 1;
	harness_open(&harness, &config);
	run_read(&harness, &result);
	dependencies = pp_dependencies(harness.pp);
	CHECK_U64(dependencies->count, 1);
	if (dependencies->count > 0) {
		dependency = zc_vec_at(dependencies, 0);
		CHECK_I64(dependency->system, 1);
	}

	harness_close(&harness);
	expect_text(&result, "SYS SYS", 0, 0);

	/* A file opened by its path reads like the same text in memory. */
	tree_path(text, sizeof(text), "main_file.c");
	check_open_by_path(text);
}

/* Checks include macro form. */
static void
test_include_macro_form(void)
{
	struct run_config config;
	struct run_result result;
	char inc1[PATH_MAX_TEST];
	char main_work[PATH_MAX_TEST];
	char main_here[PATH_MAX_TEST];
	const char *dirs[1];

	tree_path(inc1, sizeof(inc1), "inc1");
	tree_path(main_work, sizeof(main_work), "work/main.c");
	tree_path(main_here, sizeof(main_here), "main.c");
	dirs[0] = inc1;

	/* A macro that expands to a <...> sequence names a header searched for like <a.h>. */
	run_config_init(&config, "#define H <a.h>\n#include H\n");
	config.name = main_work;
	config.include_dirs = dirs;
	config.include_count = 1;
	run_text(&config, &result);
	expect_text(&result, "INC1", 0, 0);

	/* A macro that expands to a string literal names a header searched for like "a.h". */
	run_config_init(&config, "#define Q \"a.h\"\n#include Q\n");
	config.name = main_here;
	run_text(&config, &result);
	expect_text(&result, "HERE", 0, 0);

	/* The tokens between < and > are joined: a function-like macro builds the name. */
	run_config_init(&config, "#define P(x) <x.h>\n#include P(a)\n");
	config.name = main_work;
	config.include_dirs = dirs;
	config.include_count = 1;
	run_text(&config, &result);
	expect_text(&result, "INC1", 0, 0);

	/* A comment inside the name is not part of it, and the macro's own spaces are kept as one space. */
	run_config_init(&config, "#define H2 <a.h> /* c */\n#include H2\n");
	config.name = main_work;
	config.include_dirs = dirs;
	config.include_count = 1;
	run_text(&config, &result);
	expect_text(&result, "INC1", 0, 0);

	/* Text after the name of the expanded form is a warning; a macro that is not a header name is an error. */
	run_config_init(&config, "#define H <a.h> junk\n#include H\n");
	config.name = main_work;
	config.include_dirs = dirs;
	config.include_count = 1;
	run_text(&config, &result);
	expect_text(&result, "INC1", 0, 1);
	expect_default("#define E 5\n#include E\n", "", 1, 0);
	expect_default("#define E <a.h\n#include E\n", "", 1, 0);
	expect_default("#include\n", "", 1, 0);
	expect_default("#include <>\n", "", 1, 0);
	expect_default("#include \"\"\n", "", 1, 0);
	expect_default("#include 'a'\n", "", 1, 0);
}

/* Checks include errors. */
static void
test_include_errors(void)
{
	struct run_config config;
	struct run_result result;
	char main_here[PATH_MAX_TEST];
	char open_path[PATH_MAX_TEST];
	char missing[PATH_MAX_TEST];

	tree_path(main_here, sizeof(main_here), "main.c");

	/* A file that cannot be found is an error, and reading goes on after the line. */
	run_config_init(&config, "before\n#include \"nowhere.h\"\nafter\n");
	config.name = main_here;
	run_text(&config, &result);
	expect_text(&result, "before after", 1, 0);
	CHECK(strstr(result.messages, "nowhere.h") != NULL);
	CHECK_I64(result.stopped, 0);

	/* A directory is not a file that can be included. */
	run_config_init(&config, "#include \"sub\"\n");
	config.name = main_here;
	run_text(&config, &result);
	expect_text(&result, "", 1, 0);

	/* A file that includes itself stops the run at the nesting limit: pp_next answers -1, then 0. */
	run_config_init(&config, "#include \"self.h\"\nnever\n");
	config.name = main_here;
	run_text(&config, &result);
	CHECK_I64(result.saw_failure, 1);
	CHECK_I64(result.stopped, 1);
	CHECK_U64(result.errors, 1);
	CHECK_U64(result.count, PP_INCLUDE_DEPTH_MAX);
	CHECK(strstr(result.messages, "nested") != NULL);

	/* After the failure the run keeps answering the end. */
	check_stopped_run(&config);

	/* A group left open in an included file is an error at its #if, reported when the file ends. */
	run_config_init(&config, "#include \"open_if.h\"\nafter\n");
	config.name = main_here;
	run_text(&config, &result);
	expect_text(&result, "OPEN after", 1, 0);
	CHECK(strstr(result.messages, "open_if.h:1:") != NULL);

	/* A main file that cannot be read, or that is a directory, is an error and no state. */
	tree_path(missing, sizeof(missing), "no-such-file.c");
	check_open_fails(missing);
	tree_path(open_path, sizeof(open_path), "sub");
	check_open_fails(open_path);
}

/* Checks pragma once and guard. */
static void
test_pragma_once_and_guard(void)
{
	struct run_config config;
	struct run_result result;
	struct harness harness;
	char main_here[PATH_MAX_TEST];
	char guard_path[PATH_MAX_TEST];
	const void *registered;

	tree_path(main_here, sizeof(main_here), "main.c");

	/* A token after once is warned about once, at the first such token, and the file is still read once. */
	run_config_init(&config, "#include \"oncex.h\"\n#include \"oncex.h\"\nend\n");
	config.name = main_here;
	run_text(&config, &result);
	expect_text(&result, "ONCEX end", 0, 1);
	CHECK(strstr(result.messages, "oncex.h:1:14: warning: extra tokens at end of #pragma once directive") != NULL);

	/* A file with #pragma once is read once, however many times it is included. */
	run_config_init(&config, "#include \"once.h\"\n#include \"once.h\"\nend\n");
	config.name = main_here;
	run_text(&config, &result);
	expect_text(&result, "ONCE end", 0, 0);

	/* Even when pragmas are kept, #pragma once leaves no token (and warns in the main file); another pragma is a token of its own. */
	run_config_init(&config, "#pragma once\n#pragma foo bar\nx\n");
	config.name = main_here;
	config.keep_pragmas = 1;
	run_text(&config, &result);
	expect_text(&result, "#pragma foo bar x", 0, 1);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_PRAGMA, PP_TOKEN_PRAGMA);
	CHECK_U64(result.tokens[1].flags & PP_TOKEN_PRAGMA, 0);

	/* In a header the kept run neither writes nor warns about #pragma once, and still reads the header once. */
	run_config_init(&config, "#include \"once.h\"\n#include \"once.h\"\nend\n");
	config.name = main_here;
	config.keep_pragmas = 1;
	run_text(&config, &result);
	expect_text(&result, "ONCE end", 0, 0);

	/* A file that is one #ifndef group is read once, and is remembered as guarded. */
	run_config_init(&config, "#include \"guard.h\"\n#include \"guard.h\"\nend\n");
	config.name = main_here;
	harness_open(&harness, &config);
	run_read(&harness, &result);
	tree_path(guard_path, sizeof(guard_path), "guard.h");
	registered = zc_hash_get(&harness.pp->guard_macros, guard_path, strlen(guard_path));
	CHECK(registered != NULL);
	harness_close(&harness);
	expect_text(&result, "GUARD end", 0, 0);

	/* After the guard macro is undefined, the file is read again. */
	run_config_init(&config, "#include \"guard.h\"\n#undef GUARD_H\n#include \"guard.h\"\nend\n");
	config.name = main_here;
	run_text(&config, &result);
	expect_text(&result, "GUARD GUARD end", 0, 0);

	/* A comment and blank lines around the one group do not spoil the guard. */
	run_config_init(&config, "#include \"guard5.h\"\n#include \"guard5.h\"\nend\n");
	config.name = main_here;
	harness_open(&harness, &config);
	run_read(&harness, &result);
	tree_path(guard_path, sizeof(guard_path), "guard5.h");
	registered = zc_hash_get(&harness.pp->guard_macros, guard_path, strlen(guard_path));
	CHECK(registered != NULL);
	harness_close(&harness);
	expect_text(&result, "G5TEXT end", 0, 0);

	/* A file that does not look like a guarded file is read in full each time: the result is what the text says. */
	run_config_init(&config, "#include \"guard2.h\"\n#include \"guard2.h\"\nend\n");
	config.name = main_here;
	harness_open(&harness, &config);
	run_read(&harness, &result);
	tree_path(guard_path, sizeof(guard_path), "guard2.h");
	registered = zc_hash_get(&harness.pp->guard_macros, guard_path, strlen(guard_path));
	CHECK(registered == NULL);
	harness_close(&harness);
	expect_text(&result, "junk G2TEXT junk end", 0, 0);

	/* A guard with an #else, or with text after its #endif, is not a guarded file. */
	run_config_init(&config, "#include \"guard3.h\"\n#include \"guard3.h\"\nend\n");
	config.name = main_here;
	harness_open(&harness, &config);
	run_read(&harness, &result);
	tree_path(guard_path, sizeof(guard_path), "guard3.h");
	registered = zc_hash_get(&harness.pp->guard_macros, guard_path, strlen(guard_path));
	CHECK(registered == NULL);
	harness_close(&harness);
	expect_text(&result, "A3 B3 end", 0, 0);

	run_config_init(&config, "#include \"guard4.h\"\n#include \"guard4.h\"\nend\n");
	config.name = main_here;
	harness_open(&harness, &config);
	run_read(&harness, &result);
	tree_path(guard_path, sizeof(guard_path), "guard4.h");
	registered = zc_hash_get(&harness.pp->guard_macros, guard_path, strlen(guard_path));
	CHECK(registered == NULL);
	harness_close(&harness);
	expect_text(&result, "X4 tail tail end", 0, 0);
}

/* Checks line directive. */
static void
test_line_directive(void)
{
	struct run_config config;
	struct run_result result;
	char main_c[PATH_MAX_TEST];

	/* The line after #line has the number; the name changes with it. */
	run_default("#line 100 \"x.c\"\nfoo\n__LINE__\n", &result);
	expect_text(&result, "foo 101", 0, 0);
	CHECK_STR(result.tokens[0].file, "x.c");
	CHECK_U64(result.tokens[0].line, 100);
	CHECK_STR(result.tokens[1].file, "x.c");
	CHECK_U64(result.tokens[1].line, 101);

	/* Without a file name the name stays, and the number applies. */
	run_default("a\n#line 7\nb\n", &result);
	expect_text(&result, "a b", 0, 0);
	CHECK_STR(result.tokens[1].file, "t.c");
	CHECK_U64(result.tokens[1].line, 7);

	/* The directive's tokens are macro-expanded (C90 3.8.4). */
	run_default("#define N 70\n#define F \"m.c\"\n#line N F\nz\n", &result);
	expect_text(&result, "z", 0, 0);
	CHECK_STR(result.tokens[0].file, "m.c");
	CHECK_U64(result.tokens[0].line, 70);

	/* Only the backslash and the quote are escapes in the name. */
	run_default("#line 3 \"a\\\\b\\\"c.c\"\nz\n", &result);
	expect_text(&result, "z", 0, 0);
	CHECK_STR(result.tokens[0].file, "a\\b\"c.c");

	/* The numbers a later line is counted from: a physical line after a #line directive adds one each. */
	run_default("#line 10\na\n\nb\n", &result);
	expect_text(&result, "a b", 0, 0);
	CHECK_U64(result.tokens[0].line, 10);
	CHECK_U64(result.tokens[1].line, 12);

	/* Out-of-range #line numbers are silent without -pedantic, warned with -pedantic, and errors with -pedantic-errors. */
	run_default("#line 0\nx\n", &result);
	expect_text(&result, "x", 0, 0);
	CHECK_U64(result.tokens[0].line, 0);
	run_default("#line\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	run_default("#line abc\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	run_default("#line 5x\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	run_default("#line 5 foo\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	run_default("#line -5\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	run_default("#line 99999999999\nx\n", &result);
	expect_text(&result, "x", 0, 0);

	/* A number past C90's 32767 is fine without -pedantic, warned with -pedantic, and an error with -pedantic-errors. */
	run_default("#line 40000\nx\n", &result);
	expect_text(&result, "x", 0, 0);
	CHECK_U64(result.tokens[0].line, 40000);
	run_config_init(&config, "#line 40000\nx\n");
	config.pedantic = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 0, 1);
	run_config_init(&config, "#line 40000\nx\n");
	config.pedantic = 1;
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 1, 0);
	run_config_init(&config, "#line 10\nx\n");
	config.pedantic = 1;
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 0, 0);
	CHECK_U64(result.tokens[0].line, 10);

	/* Text after the name is a warning. */
	run_default("#line 5 \"a.c\" extra\nx\n", &result);
	expect_text(&result, "x", 0, 1);
	CHECK_U64(result.tokens[0].line, 5);

	/* A fault is reported at the word that has it, a missing number at the end of the line. */
	run_default("#line\nx\n", &result);
	CHECK(strstr(result.messages, "t.c:1:6: error: #line requires a line number") != NULL);
	run_default("#line   abc\nx\n", &result);
	CHECK(strstr(result.messages, "t.c:1:9: error: \"abc\" after #line is not a positive integer") != NULL);
	run_default("  #  line 5x\nx\n", &result);
	CHECK(strstr(result.messages, "t.c:1:11: error: \"5x\" after #line is not a positive integer") != NULL);
	run_config_init(&config, "#line  0\nx\n");
	config.pedantic = 1;
	run_text(&config, &result);
	CHECK(strstr(result.messages, "t.c:1:8: warning: line number out of range") != NULL);
	run_config_init(&config, "#line  0\nx\n");
	config.pedantic = 1;
	config.pedantic_errors = 1;
	run_text(&config, &result);
	CHECK(strstr(result.messages, "t.c:1:8: error: line number out of range") != NULL);
	run_default("#line 5  foo\nx\n", &result);
	CHECK(strstr(result.messages, "t.c:1:10: error: invalid file name \"foo\" in #line") != NULL);
	run_default("#line 5 \"a.c\"  extra more\nx\n", &result);
	CHECK(strstr(result.messages, "t.c:1:16: warning: extra tokens at end of #line directive") != NULL);
	run_default("# 7 foo\nx\n", &result);
	CHECK(strstr(result.messages, "t.c:1:5: error: invalid file name \"foo\" in #line") != NULL);
	run_config_init(&config, "#line  40000\nx\n");
	config.pedantic = 1;
	run_text(&config, &result);
	CHECK(strstr(result.messages, "t.c:1:8: warning: line number out of range for C90") != NULL);

	/* A word a macro made is at the macro's name. */
	run_default("#define N abc\n#line  N\nx\n", &result);
	CHECK(strstr(result.messages, "t.c:2:8: error: \"abc\" after #line is not a positive integer") != NULL);

	/* __FILE__ follows the name. */
	run_default("#line 1 \"renamed.c\"\n__FILE__\n", &result);
	expect_text(&result, "\"renamed.c\"", 0, 0);

	/* An error message names the line as #line set it. */
	run_default("#line 50 \"e.c\"\n#error here\n", &result);
	expect_text(&result, "", 1, 0);
	CHECK(strstr(result.messages, "e.c:50:") != NULL);

	/* A line marker is taken in C input too: the next line has the number and the name, and __LINE__ follows them. */
	run_default("a\n# 33 \"x.c\"\nb __LINE__ __FILE__\n", &result);
	expect_text(&result, "a b 33 \"x.c\"", 0, 0);
	CHECK_STR(result.tokens[1].file, "x.c");
	CHECK_U64(result.tokens[1].line, 33);

	/* A marker is not macro-expanded, may end in flags, and may have no name. */
	run_default("#define N 70\n# 5 \"h.h\" 1 3\nN\n# 9\nz\n", &result);
	expect_text(&result, "70 z", 0, 0);
	CHECK_STR(result.tokens[1].file, "h.h");
	CHECK_U64(result.tokens[1].line, 9);
	run_default("#define N 70\n# N\nz\n", &result);
	expect_text(&result, "z", 1, 0);

	/* A marker in a skipped group is skipped; -pedantic warns about one, -pedantic-errors refuses it. */
	run_default("#if 0\n# 77 \"z.c\"\n#endif\nc __LINE__\n", &result);
	expect_text(&result, "c 4", 0, 0);
	run_config_init(&config, "# 33 \"x.c\"\nx\n");
	config.pedantic = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 0, 1);
	CHECK_U64(result.tokens[0].line, 33);
	run_config_init(&config, "# 33 \"x.c\"\nx\n");
	config.pedantic = 1;
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 1, 0);

	/* A flag is 1 or 2, then 3, then 4 after a 3: the first word that breaks the order is an error at that word. */
	run_default("# 5 \"a.c\" 9\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	CHECK(strstr(result.messages, "t.c:1:11: error: invalid flag \"9\" in line directive") != NULL);
	run_default("# 5 \"a.c\" 1 1\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	CHECK(strstr(result.messages, "t.c:1:13: error: invalid flag \"1\" in line directive") != NULL);
	run_default("# 5 \"a.c\" 3 1\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	CHECK(strstr(result.messages, "t.c:1:13: error: invalid flag \"1\" in line directive") != NULL);
	run_default("# 5 \"a.c\" 1 2\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	run_default("# 5 \"a.c\" 4\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	CHECK(strstr(result.messages, "t.c:1:11: error: invalid flag \"4\" in line directive") != NULL);
	run_default("# 5 \"a.c\" x\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	CHECK(strstr(result.messages, "t.c:1:11: error: invalid flag \"x\" in line directive") != NULL);

	/* What follows the bad flag, or a 4, is warned about once, at its first word. */
	run_default("# 5 \"a.c\" 9 9\nx\n", &result);
	expect_text(&result, "x", 1, 1);
	CHECK(strstr(result.messages, "t.c:1:13: warning: extra tokens at end of line marker") != NULL);
	run_default("# 5 \"a.c\" 1 3 4 5\nx\n", &result);
	expect_text(&result, "x", 0, 1);
	CHECK(strstr(result.messages, "t.c:1:17: warning: extra tokens at end of line marker") != NULL);
	run_default("# 5 \"a.c\" 1 3 4\nx\n", &result);
	expect_text(&result, "x", 0, 0);

	/* The line and the name apply after a bad flag too. */
	run_default("# 5 \"a.c\" 3 1\nx\n", &result);
	CHECK_STR(result.tokens[0].file, "a.c");
	CHECK_U64(result.tokens[0].line, 5);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);

	/* The flag 3 makes a system header of what follows and of the macros defined there, until a marker with a name and without it. */
	run_default("a\n# 5 \"h.h\" 1 3\nb\n#define M m1\nM\n# 9 \"t.c\" 2\nc\nM\n", &result);
	expect_text(&result, "a b m1 c m1", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, 0);
	CHECK_U64(result.tokens[1].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	CHECK_U64(result.tokens[2].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	CHECK_U64(result.tokens[3].flags & PP_TOKEN_SYSTEM_HEADER, 0);
	CHECK_U64(result.tokens[4].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);

	/* A marker with no name, and #line, keep the file a system header. */
	run_default("# 5 \"h.h\" 3\n# 20\nb\n#line 30 \"x.c\"\nc\n", &result);
	expect_text(&result, "b c", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	CHECK_U64(result.tokens[1].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);

	/* A return names the file that the entry came from, by the name it had there, or gives an empty name for it. */
	run_default("#line 3 \"q.c\"\n# 1 \"h.h\" 1\n# 1 \"i.h\" 1\n#line 20 \"other.h\"\na\n# 6 \"h.h\" 2\nb\n# 7 \"\" 2\nc\n", &result);
	expect_text(&result, "a b c", 0, 0);
	CHECK_STR(result.tokens[0].file, "other.h");
	CHECK_STR(result.tokens[1].file, "h.h");
	CHECK_U64(result.tokens[1].line, 6);
	CHECK_STR(result.tokens[2].file, "q.c");
	CHECK_U64(result.tokens[2].line, 7);

	/* A return with no entry, or to another file, is dropped with a warning: neither the name, the number nor the flag 3 applies. */
	run_default("# 5 \"h.h\" 2 3\na\n# 5 \"\" 2\nb\n", &result);
	expect_text(&result, "a b", 0, 2);
	CHECK(strstr(result.messages, "t.c:1:11: warning: file \"h.h\" linemarker ignored due to incorrect nesting") != NULL);
	CHECK_STR(result.tokens[0].file, "t.c");
	CHECK_U64(result.tokens[0].line, 2);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, 0);
	CHECK_STR(result.tokens[1].file, "t.c");

	/* Mismatched line-marker warnings are capped so broken input cannot flood diagnostics. */
	run_default(
		"# 1 \"a.h\" 2\n# 1 \"a.h\" 2\n# 1 \"a.h\" 2\n# 1 \"a.h\" 2\n"
		"# 1 \"a.h\" 2\n# 1 \"a.h\" 2\n# 1 \"a.h\" 2\n# 1 \"a.h\" 2\n"
		"# 1 \"a.h\" 2\n# 1 \"a.h\" 2\n# 1 \"a.h\" 2\n# 1 \"a.h\" 2\n"
		"x\n",
		&result);
	expect_text(&result, "x", 0, 10);

	/* Macro redefinition is silenced in a system header, while user code still warns. */
	run_default("# 1 \"sys.h\" 3\n#define M 1\n#define M 2\nM\n", &result);
	expect_text(&result, "2", 0, 0);
	run_default("#define M 1\n#define M 2\nM\n", &result);
	expect_text(&result, "2", 0, 1);
	run_default("# 1 \"h.h\" 1\n# 1 \"i.h\" 1\na\n# 6 \"t.c\" 2\nb\n# 7 \"h.h\" 2\nc\n# 8 \"t.c\" 2\nd\n# 9 \"t.c\" 2\ne\n", &result);
	expect_text(&result, "a b c d e", 0, 2);
	CHECK_STR(result.tokens[1].file, "i.h");
	CHECK_U64(result.tokens[1].line, 3);
	CHECK_STR(result.tokens[2].file, "h.h");
	CHECK_STR(result.tokens[3].file, "t.c");
	CHECK_U64(result.tokens[4].line, 10);

	/* A marker of an included file returns neither from that file nor to the main one, and its entries end with it. */
	tree_path(main_c, sizeof(main_c), "main.c");
	run_config_init(&config, "#include \"markers.h\"\nb __LINE__\n# 9 \"m.c\" 2\nc __LINE__\n");
	config.name = main_c;
	run_text(&config, &result);
	expect_text(&result, "MARKED b 2 c 4", 0, 2);
	CHECK_U64(result.tokens[0].line, 2);
	CHECK_STR(result.tokens[1].file, main_c);

	/* Under -pedantic a marker inside a system header is not warned about. */
	run_config_init(&config, "# 5 \"h.h\" 3\n# 9 \"h.h\" 3\nx\n");
	config.pedantic = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 0, 1);
}

/* Checks that text after the operands of a directive is reported, but not in a system header. */
static void
test_extra_tokens(void)
{
	struct run_config config;
	struct run_result result;
	char sys[PATH_MAX_TEST];
	char main_c[PATH_MAX_TEST];
	const char *sys_dirs[1];

	tree_path(sys, sizeof(sys), "sys");
	tree_path(main_c, sizeof(main_c), "main.c");
	sys_dirs[0] = sys;

	/* A user's header is warned about at each of its eight directives. */
	run_config_init(&config, "#include \"extra.h\"\n");
	config.name = main_c;
	run_text(&config, &result);
	expect_text(&result, "EXTRA", 0, 8);
	CHECK(strstr(result.messages, "extra tokens at end of #pragma once directive") != NULL);
	CHECK(strstr(result.messages, "extra tokens at end of #ifndef directive") != NULL);
	CHECK(strstr(result.messages, "extra tokens at end of #endif directive") != NULL);
	CHECK(strstr(result.messages, "extra tokens at end of #undef directive") != NULL);
	CHECK(strstr(result.messages, "extra tokens at end of #else directive") != NULL);
	CHECK(strstr(result.messages, "extra tokens at end of #include directive") != NULL);
	CHECK(strstr(result.messages, "extra tokens at end of #ident directive") != NULL);
	CHECK(strstr(result.messages, "extra tokens at end of #line directive") != NULL);

	/* -pedantic-errors makes an error of each; #ident is one more, an extension itself. */
	config.pedantic = 1;
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "EXTRA", 9, 0);
	CHECK(strstr(result.messages, "error: extra tokens at end of #line directive") != NULL);
	CHECK(strstr(result.messages, "error: extra tokens at end of #endif directive") != NULL);

	/* So does a line marker's text, besides the marker itself. */
	run_config_init(&config, "# 5 \"a.c\" 1 3 4 5\nx\n");
	config.pedantic = 1;
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 2, 0);
	CHECK(strstr(result.messages, "t.c:1:17: error: extra tokens at end of line marker") != NULL);

	/* After a name that a macro made, the text is at the macro's name. */
	run_config_init(&config, "#define H \"empty.h\" extra\n#include  H\nx\n");
	config.name = main_c;
	run_text(&config, &result);
	expect_text(&result, "x", 0, 1);
	CHECK(strstr(result.messages, "main.c:2:11: warning: extra tokens at end of #include directive") != NULL);

	/* The same text in a system header is the system's own business. */
	run_config_init(&config, "#include <extra.h>\n");
	config.name = main_c;
	config.system_dirs = sys_dirs;
	config.system_count = 1;
	run_text(&config, &result);
	expect_text(&result, "EXTRA", 0, 0);
	config.pedantic = 1;
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "EXTRA", 0, 0);

	/* A _Pragma operator belongs to the place its name was spelled in. */
	run_config_init(&config, "#include <oncemac.h>\nx ONCEOP\n_Pragma(\"once extra\")\n");
	config.name = main_c;
	config.standard = PP_STD_C99;
	config.system_dirs = sys_dirs;
	config.system_count = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 0, 3);
	CHECK(strstr(result.messages, "main.c:2:3: warning: extra tokens") == NULL);
	CHECK(strstr(result.messages, "main.c:3:1: warning: extra tokens at end of #pragma once directive") != NULL);

	/* The flag 3 of a line marker makes a system header too, and the marker without it ends that. */
	run_default("# 5 \"h.h\" 3\n#undef A extra\n# 9 \"h.h\" 3 4 extra\n# 1 \"t.c\"\n#undef A extra\nx\n", &result);
	expect_text(&result, "x", 0, 1);
	CHECK(strstr(result.messages, "t.c:1:10: warning: extra tokens at end of #undef directive") != NULL);
}

/* Checks a file that does not end in a new-line. */
static void
test_file_without_newline(void)
{
	const char *include_dirs[1];
	char include_path[PATH_MAX_TEST];
	struct run_config config;
	struct run_result result;

	/* The main file and a header are read as if they ended in one, and nothing is said of it by default. */
	tree_path(include_path, sizeof(include_path), "inc1");
	include_dirs[0] = include_path;
	run_config_init(&config, "#include <nonl.h>\nMAIN");
	config.include_dirs = include_dirs;
	config.include_count = 1;
	config.keep_last_line = 1;
	run_text(&config, &result);
	expect_text(&result, "NONL MAIN", 0, 0);

	/* -pedantic warns once for each file, and -pedantic-errors makes no error of it: the standard asks for no diagnostic. */
	config.pedantic = 1;
	run_text(&config, &result);
	expect_text(&result, "NONL MAIN", 0, 2);
	CHECK(strstr(result.messages, "t.c:2:5: warning: no newline at end of file") != NULL);
	CHECK(strstr(result.messages, "nonl.h:1:5: warning: no newline at end of file") != NULL);
	config.pedantic_errors = 1;
	run_text(&config, &result);
	expect_text(&result, "NONL MAIN", 0, 2);

	/* A system header is not warned about. */
	run_config_init(&config, "#include <nonl.h>\nMAIN\n");
	config.system_dirs = include_dirs;
	config.system_count = 1;
	config.pedantic = 1;
	run_text(&config, &result);
	expect_text(&result, "NONL MAIN", 0, 0);

	/* A backslash-newline at the end is warned about without an option. */
	run_default("a\\\n", &result);
	expect_text(&result, "a", 0, 1);
	CHECK(strstr(result.messages, "backslash-newline at end of file") != NULL);
}

/* Checks error directive. */
static void
test_error_directive(void)
{
	struct run_result result;

	/* #error is an error with the text of the line, single spaces between its tokens; reading goes on. */
	run_default("#error a  b\nnext\n", &result);
	expect_text(&result, "next", 1, 0);
	CHECK(strstr(result.messages, "#error a b") != NULL);

	/* An #error with nothing after it still counts. */
	run_default("#error\nx\n", &result);
	expect_text(&result, "x", 1, 0);

	/* An #error in a group that is not taken is not carried out. */
	run_default("#if 0\n#error never\n#endif\nx\n", &result);
	expect_text(&result, "x", 0, 0);

	/* Quotes in the message are not diagnosed beyond the lexer's own rule: a closed string is text. */
	run_default("#error \"quoted\" text\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	CHECK(strstr(result.messages, "\"quoted\" text") != NULL);

	/* The message is not macro-expanded. */
	run_default("#define M 1\n#error M\n", &result);
	expect_text(&result, "", 1, 0);
	CHECK(strstr(result.messages, "#error M") != NULL);
}

/* Checks unknown directive. */
static void
test_unknown_directive(void)
{
	struct run_config config;
	struct run_result result;

	/* In a C source an unknown directive is an error, and the line is dropped; a number after the '#' is a line marker instead. */
	run_default("#foo bar\nx\n", &result);
	expect_text(&result, "x", 1, 0);
	run_default("# \"x\"\ny\n", &result);
	expect_text(&result, "y", 1, 0);
	run_default("#!shebang\ny\n", &result);
	expect_text(&result, "y", 1, 0);

	/* In assembler input the line is dropped without a diagnostic: it is an assembler comment. */
	run_config_init(&config, "#foo bar\nx\n# it's a comment\n#! text\ny\n# 12 \"file.S\"\nz\n");
	config.assembler = 1;
	run_text(&config, &result);
	expect_text(&result, "x y z", 0, 0);

	/* A real directive in assembler input is carried out, and __ASSEMBLER__ is defined. */
	run_config_init(&config, "#define A 3\n#ifdef __ASSEMBLER__\nA\n#endif\n");
	config.assembler = 1;
	run_text(&config, &result);
	expect_text(&result, "3", 0, 0);

	/* A '#' in the middle of an assembler line is just a token. */
	run_config_init(&config, "ldr x0, [sp, #8]\n");
	config.assembler = 1;
	run_text(&config, &result);
	expect_text(&result, "ldr x0 , [ sp , # 8 ]", 0, 0);

	/* Without assembler input __ASSEMBLER__ is not defined. */
	expect_default("#ifdef __ASSEMBLER__\nasm\n#else\nc\n#endif\n", "c", 0, 0);
}

/* Checks #ident and #sccs. */
static void
test_ident_directive(void)
{
	struct run_config config;
	struct run_result result;

	/* A string literal, given or made by a macro, leaves no token; text after it is a warning. */
	expect_default("#ident \"a\"\n#sccs \"b\"\n#define S \"c\"\n#ident S\nx\n", "x", 0, 0);
	expect_default("#ident \"a\" b\nx\n", "x", 0, 1);

	/* Anything but a string literal without a prefix is an error. */
	expect_default("#ident\n#ident a\n#sccs L\"w\"\nx\n", "x", 3, 0);

	/* It is an extension that -pedantic reports. */
	run_config_init(&config, "#ident \"a\"\nx\n");
	config.pedantic = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 0, 1);

	/* In preprocessed input it is read, and not macro-expanded. */
	run_config_init(&config, "#ident \"a\"\n#define S \"b\"\n#ident S\nx\n");
	config.preprocessed = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 1, 0);
}

/* Checks preprocessed mode. */
static void
test_preprocessed_mode(void)
{
	static const char *const foo_define[] = { "-DFOO=1" };
	struct run_config config;
	struct run_result result;

	/* A line marker sets the file and the number of the next line. */
	run_config_init(&config, "# 5 \"h.h\" 1\nx\ny\n");
	config.preprocessed = 1;
	run_text(&config, &result);
	expect_text(&result, "x y", 0, 0);
	CHECK_STR(result.tokens[0].file, "h.h");
	CHECK_U64(result.tokens[0].line, 5);
	CHECK_U64(result.tokens[1].line, 6);

	/* Its flag 3 makes a system header until the marker that returns, and a flag out of order is an error. */
	run_config_init(&config, "# 5 \"h.h\" 1 3\nx\n# 9 \"t.c\" 2\ny\n");
	config.preprocessed = 1;
	run_text(&config, &result);
	expect_text(&result, "x y", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	CHECK_U64(result.tokens[1].flags & PP_TOKEN_SYSTEM_HEADER, 0);
	run_config_init(&config, "# 5 \"h.h\" 9\nq\n");
	config.preprocessed = 1;
	run_text(&config, &result);
	expect_text(&result, "q", 1, 0);

	/* The #define and #undef lines that -dD keeps are dropped, and the macro is not expanded. */
	run_config_init(&config, "# 7 \"h.h\"\n#define A 1\n#undef A\n#define B(x) x\nA B(2)\n");
	config.preprocessed = 1;
	run_text(&config, &result);
	expect_text(&result, "A B ( 2 )", 0, 0);
	CHECK_U64(result.tokens[0].line, 10);

	/* A '#' after white space is text, as the output writes a '#' that a macro made. */
	run_config_init(&config, " # define A 1\n\t#pragma x\n");
	config.preprocessed = 1;
	run_text(&config, &result);
	expect_text(&result, "# define A 1 # pragma x", 0, 0);

	/* Any other directive is an error, #pragma excepted. */
	run_config_init(&config, "#pragma foo\nx\n#include \"a.h\"\n#if 1\n");
	config.preprocessed = 1;
	run_text(&config, &result);
	expect_text(&result, "x", 2, 0);

	/* A marker with no file name changes the number only. */
	run_config_init(&config, "# 20\nq\n");
	config.preprocessed = 1;
	run_text(&config, &result);
	expect_text(&result, "q", 0, 0);
	CHECK_STR(result.tokens[0].file, "t.c");
	CHECK_U64(result.tokens[0].line, 20);

	/* A marker with a bad number or name is an error. */
	run_config_init(&config, "# x \"h.h\"\nq\n");
	config.preprocessed = 1;
	run_text(&config, &result);
	expect_text(&result, "q", 1, 0);

	/* The text is not preprocessed again: a macro of -D, the built-in __LINE__ and __FILE__ and a _Pragma stay as they are. */
	run_config_init(&config, "FOO __LINE__ __FILE__\n_Pragma(\"x\") FOO\n");
	config.preprocessed = 1;
	config.options = foo_define;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "FOO __LINE__ __FILE__ _Pragma ( \"x\" ) FOO", 0, 0);

	/* The same text, not preprocessed, is expanded. */
	run_config_init(&config, "FOO __LINE__ __FILE__\n");
	config.options = foo_define;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "1 1 \"t.c\"", 0, 0);
}

/* Checks predefines. */
static void
test_predefines(void)
{
	static const char *const u_then_d[] = { "-Ufoo", "-Dfoo=1" };
	static const char *const d_then_u[] = { "-Dfoo=1", "-Ufoo" };
	static const char *const unset_predefined[] = { "-U__x86_64__", "-U__CHAR_BIT__" };
	static const char *const override_predefined[] = { "-D__ZEDBSD__=2" };
	struct run_config config;
	struct run_result result;
	struct pp_options options;

	/* The x86_64 target: its marks and the type sizes and names. */
	run_config_init(&config, "__x86_64__ __CHAR_BIT__ __INT64_TYPE__ __STDC__ __SIZEOF_LONG__ __LP64__ __ZEDBSD__\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "1 8 long int 1 8 1 1", 0, 0);

	/* x86_64 has a signed char: __CHAR_UNSIGNED__ is not defined; arm64 and riscv64 define it. */
	run_config_init(&config, "__CHAR_UNSIGNED__ __aarch64__ __riscv __x86_64__\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "__CHAR_UNSIGNED__ __aarch64__ __riscv 1", 0, 0);
	config.target = &zc_target_arm64;
	run_text(&config, &result);
	expect_text(&result, "1 1 __riscv __x86_64__", 0, 0);
	config.target = &zc_target_riscv64;
	run_text(&config, &result);
	expect_text(&result, "1 __aarch64__ 1 __x86_64__", 0, 0);

	/* The Arm C language extension macros: arm64 has the architecture and floating point (not NEON); the others have none. */
	run_config_init(&config, "__ARM_ARCH __ARM_FP __ARM_NEON __ARM_ARCH_ISA_A64\n");
	config.target = &zc_target_arm64;
	run_text(&config, &result);
	expect_text(&result, "8 0xE __ARM_NEON 1", 0, 0);
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "__ARM_ARCH __ARM_FP __ARM_NEON __ARM_ARCH_ISA_A64", 0, 0);
	config.target = &zc_target_riscv64;
	run_text(&config, &result);
	expect_text(&result, "__ARM_ARCH __ARM_FP __ARM_NEON __ARM_ARCH_ISA_A64", 0, 0);

	/* The SSE macros: x86_64 marks only that its floating point is SSE's (no intrinsics); the other targets have none of the four. */
	run_config_init(&config, "__SSE__ __SSE2__ __SSE_MATH__ __SSE2_MATH__\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "__SSE__ __SSE2__ 1 1", 0, 0);
	config.target = &zc_target_arm64;
	run_text(&config, &result);
	expect_text(&result, "__SSE__ __SSE2__ __SSE_MATH__ __SSE2_MATH__", 0, 0);
	config.target = &zc_target_riscv64;
	run_text(&config, &result);
	expect_text(&result, "__SSE__ __SSE2__ __SSE_MATH__ __SSE2_MATH__", 0, 0);
	config.target = &zc_target_i386;
	run_text(&config, &result);
	expect_text(&result, "__SSE__ __SSE2__ __SSE_MATH__ __SSE2_MATH__", 0, 0);

	/* The wchar_t of each target: int on x86_64 and riscv64, unsigned int on arm64. */
	run_config_init(&config, "__WCHAR_TYPE__ __WCHAR_MAX__\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "int 2147483647", 0, 0);
	config.target = &zc_target_arm64;
	run_text(&config, &result);
	expect_text(&result, "unsigned int 4294967295U", 0, 0);
	config.target = &zc_target_riscv64;
	run_text(&config, &result);
	expect_text(&result, "int 2147483647", 0, 0);

	/* The integer types and limits of the library headers. */
	run_config_init(&config, "__INT32_TYPE__ __UINT64_MAX__ __INT64_C_SUFFIX__ __UINT32_C_SUFFIX__ __SIZE_TYPE__ __INTPTR_MAX__\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "int 18446744073709551615UL L U unsigned long int 9223372036854775807L", 0, 0);

	/* An empty suffix is a macro with no tokens. */
	run_config_init(&config, "x __INT8_C_SUFFIX__ y\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "x y", 0, 0);

	/* The macros are defined by the C library headers' own conditions: the long double of riscv64 is binary128. */
	run_config_init(&config, "__LDBL_MANT_DIG__ __riscv_xlen __riscv_flen\n");
	config.target = &zc_target_riscv64;
	run_text(&config, &result);
	expect_text(&result, "113 64 64", 0, 0);

	/* The x86_64 long double is the x87 80-bit format, or binary64 in the variant of -mlong-double-64; no macro is defined twice. */
	run_config_init(&config, "__SIZEOF_LONG_DOUBLE__ __LDBL_MANT_DIG__ __LDBL_DIG__ __LDBL_DENORM_MIN__ __x86_64__\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "16 64 18 3.64519953188247460253e-4951L 1", 0, 0);
	run_config_init(&config, "__SIZEOF_LONG_DOUBLE__ __LDBL_MANT_DIG__ __LDBL_DIG__ __LDBL_DENORM_MIN__ __x86_64__\n");
	config.target = &zc_target_x86_64_ld64;
	run_text(&config, &result);
	expect_text(&result, "8 53 15 4.94065645841246544177e-324L 1", 0, 0);

	/* A run with no target has only __STDC__. */
	run_config_init(&config, "__STDC__ __ZEDBSD__ __x86_64__\n");
	run_text(&config, &result);
	expect_text(&result, "1 __ZEDBSD__ __x86_64__", 0, 0);

	/* C90 has no __STDC_VERSION__, but says it is hosted. */
	run_config_init(&config, "__STDC_VERSION__ __STDC_HOSTED__\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "__STDC_VERSION__ 1", 0, 0);

	/* A name given to -U and to -D stays undefined whatever the order (POSIX c99's -D and -U). */
	run_config_init(&config, "foo\n");
	config.options = u_then_d;
	config.option_count = 2;
	run_text(&config, &result);
	expect_text(&result, "foo", 0, 0);
	config.options = d_then_u;
	run_text(&config, &result);
	expect_text(&result, "foo", 0, 0);

	/* -U removes a predefined macro. */
	run_config_init(&config, "__x86_64__ __CHAR_BIT__ __amd64__\n");
	config.target = &zc_target_x86_64;
	config.options = unset_predefined;
	config.option_count = 2;
	run_text(&config, &result);
	expect_text(&result, "__x86_64__ __CHAR_BIT__ 1", 0, 0);

	/* -D replaces a predefined macro (the change is a redefinition, warned about). */
	run_config_init(&config, "__ZEDBSD__\n");
	config.target = &zc_target_x86_64;
	config.options = override_predefined;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "2", 0, 1);

	/* pp_options_init puts the target's macros in the predefines, as "name=value" entries. */
	pp_options_init(&options, &zc_target_arm64);
	CHECK(options.predefines.count > 100);
	CHECK(options.target == &zc_target_arm64);
	CHECK_STR(options.standard_dir, "/usr/include");
	CHECK_U64(options.defines.count, 0);
	pp_options_free(&options);
	pp_options_init(&options, NULL);
	CHECK_U64(options.predefines.count, 1);
	pp_options_free(&options);

	/* __DATE__ and __TIME__ come from SOURCE_DATE_EPOCH when it is given, in UTC (C90 3.8.8). */
	run_config_init(&config, "__DATE__ __TIME__\n");
	config.has_source_epoch = 1;
	config.source_epoch = 0;
	run_text(&config, &result);
	expect_text(&result, "\"Jan  1 1970\" \"00:00:00\"", 0, 0);
	config.source_epoch = 86400L * 365L;
	run_text(&config, &result);
	expect_text(&result, "\"Jan  1 1971\" \"00:00:00\"", 0, 0);
	config.source_epoch = 86400L * 9L + 13L * 3600L + 61L;
	run_text(&config, &result);
	expect_text(&result, "\"Jan 10 1970\" \"13:01:01\"", 0, 0);
	config.source_epoch = 1000000000L;
	run_text(&config, &result);
	expect_text(&result, "\"Sep  9 2001\" \"01:46:40\"", 0, 0);
	config.source_epoch = 951782400L + 86399L;
	run_text(&config, &result);
	expect_text(&result, "\"Feb 29 2000\" \"23:59:59\"", 0, 0);

	/* Without it the clock is used: a real date has the shape of a C string of 11 characters, a time of 8. */
	run_config_init(&config, "__DATE__ __TIME__\n");
	run_text(&config, &result);
	CHECK_U64(result.count, 2);
	CHECK_U64(strlen(result.tokens[0].spelling), 13);
	CHECK_U64(strlen(result.tokens[1].spelling), 10);
	CHECK_I64(result.tokens[0].kind, PP_TOKEN_STRING_LITERAL);
	CHECK_I64(result.tokens[1].kind, PP_TOKEN_STRING_LITERAL);
	CHECK_I64(result.errors, 0);
}

/*
 * The macros every target defines with the same value.
 */
static const struct macro_expect common_macros[] = {
	{ "__STDC__", "1" },
	{ "__ZEDBSD__", "1" },
	{ "__ELF__", "1" },
	{ "__unix__", "1" },
	{ "__unix", "1" },
	{ "__USER_LABEL_PREFIX__", "" },
	{ "__CHAR_BIT__", "8" },
	{ "__SIZEOF_SHORT__", "2" },
	{ "__SIZEOF_INT__", "4" },
	{ "__SIZEOF_LONG_LONG__", "8" },
	{ "__SIZEOF_FLOAT__", "4" },
	{ "__SIZEOF_DOUBLE__", "8" },
	{ "__SIZEOF_WCHAR_T__", "4" },
	{ "__SIZEOF_WINT_T__", "4" },
	{ "__ORDER_LITTLE_ENDIAN__", "1234" },
	{ "__ORDER_BIG_ENDIAN__", "4321" },
	{ "__INT8_TYPE__", "signed char" },
	{ "__INT16_TYPE__", "short" },
	{ "__INT32_TYPE__", "int" },
	{ "__UINT8_TYPE__", "unsigned char" },
	{ "__UINT16_TYPE__", "unsigned short" },
	{ "__UINT32_TYPE__", "unsigned int" },
	{ "__INT_LEAST16_TYPE__", "short" },
	{ "__UINT_FAST8_TYPE__", "unsigned char" },
	{ "__CHAR16_TYPE__", "unsigned short" },
	{ "__CHAR32_TYPE__", "unsigned int" },
	{ "__INT8_MAX__", "127" },
	{ "__INT16_MAX__", "32767" },
	{ "__INT32_MAX__", "2147483647" },
	{ "__UINT8_MAX__", "255" },
	{ "__UINT16_MAX__", "65535" },
	{ "__UINT32_MAX__", "4294967295U" },
	{ "__INT_FAST32_MAX__", "2147483647" },
	{ "__SIG_ATOMIC_TYPE__", "int" },
	{ "__SIG_ATOMIC_MAX__", "2147483647" },
	{ "__SIG_ATOMIC_MIN__", "( - 2147483647 - 1 )" },
	{ "__SIG_ATOMIC_WIDTH__", "32" },
	{ "__WINT_TYPE__", "unsigned int" },
	{ "__WINT_MAX__", "4294967295U" },
	{ "__WINT_MIN__", "0U" },
	{ "__WINT_WIDTH__", "32" },
	{ "__SCHAR_MAX__", "127" },
	{ "__SHRT_MAX__", "32767" },
	{ "__INT_MAX__", "2147483647" },
	{ "__LONG_LONG_MAX__", "9223372036854775807LL" },
	{ "__SCHAR_WIDTH__", "8" },
	{ "__SHRT_WIDTH__", "16" },
	{ "__INT_WIDTH__", "32" },
	{ "__LONG_LONG_WIDTH__", "64" },
	{ "__INT_LEAST8_WIDTH__", "8" },
	{ "__INT_LEAST16_WIDTH__", "16" },
	{ "__INT_LEAST32_WIDTH__", "32" },
	{ "__INT_LEAST64_WIDTH__", "64" },
	{ "__INT_FAST8_WIDTH__", "8" },
	{ "__INT_FAST16_WIDTH__", "16" },
	{ "__INT_FAST32_WIDTH__", "32" },
	{ "__INT_FAST64_WIDTH__", "64" },
	{ "__INTMAX_WIDTH__", "64" },
	{ "__WCHAR_WIDTH__", "32" },
	{ "__INT8_C_SUFFIX__", "" },
	{ "__INT32_C_SUFFIX__", "" },
	{ "__UINT32_C_SUFFIX__", "U" },
	{ "__INT8_C(7)", "7" },
	{ "__UINT32_C(7)", "7U" },
	{ "__FLT_EVAL_METHOD__", "0" },
	{ NULL, NULL }
};

/*
 * The size of __int128, defined by the targets that have the type (x86_64,
 * arm64, riscv64).
 */
static const struct macro_expect int128_macros[] = {
	{ "__SIZEOF_INT128__", "16" },
	{ NULL, NULL }
};

/*
 * The targets without __int128 leave its size undefined, ppc64 included
 * though it is LP64.
 */
static const struct macro_expect no_int128_macros[] = {
	{ "__SIZEOF_INT128__", "__SIZEOF_INT128__" },
	{ NULL, NULL }
};

/*
 * The macros of the targets whose long and pointers are 64 bits wide.
 */
static const struct macro_expect lp64_macros[] = {
	{ "__LP64__", "1" },
	{ "_LP64", "1" },
	{ "__ILP32__", "__ILP32__" },
	{ "_ILP32", "_ILP32" },
	{ "__SIZEOF_LONG__", "8" },
	{ "__SIZEOF_POINTER__", "8" },
	{ "__SIZEOF_SIZE_T__", "8" },
	{ "__SIZEOF_PTRDIFF_T__", "8" },
	{ "__INT64_TYPE__", "long int" },
	{ "__UINT64_TYPE__", "unsigned long int" },
	{ "__INT_LEAST64_TYPE__", "long int" },
	{ "__UINT_FAST64_TYPE__", "unsigned long int" },
	{ "__INTPTR_TYPE__", "long int" },
	{ "__UINTPTR_TYPE__", "unsigned long int" },
	{ "__INTMAX_TYPE__", "long int" },
	{ "__UINTMAX_TYPE__", "unsigned long int" },
	{ "__SIZE_TYPE__", "unsigned long int" },
	{ "__PTRDIFF_TYPE__", "long int" },
	{ "__INT64_MAX__", "9223372036854775807L" },
	{ "__UINT64_MAX__", "18446744073709551615UL" },
	{ "__INT_FAST64_MAX__", "9223372036854775807L" },
	{ "__INTPTR_MAX__", "9223372036854775807L" },
	{ "__PTRDIFF_MAX__", "9223372036854775807L" },
	{ "__LONG_MAX__", "9223372036854775807L" },
	{ "__UINTPTR_MAX__", "18446744073709551615UL" },
	{ "__SIZE_MAX__", "18446744073709551615UL" },
	{ "__INT64_C_SUFFIX__", "L" },
	{ "__UINT64_C_SUFFIX__", "UL" },
	{ "__INTMAX_C_SUFFIX__", "L" },
	{ "__UINTMAX_C_SUFFIX__", "UL" },
	{ "__INT64_C(7)", "7L" },
	{ "__UINT64_C(7)", "7UL" },
	{ "__LONG_WIDTH__", "64" },
	{ "__INTPTR_WIDTH__", "64" },
	{ "__PTRDIFF_WIDTH__", "64" },
	{ "__SIZE_WIDTH__", "64" },
	{ NULL, NULL }
};

/*
 * The macros of the targets whose long and pointers are 32 bits wide (the
 * 64-bit types are long long).
 */
static const struct macro_expect ilp32_macros[] = {
	{ "__ILP32__", "1" },
	{ "_ILP32", "1" },
	{ "__LP64__", "__LP64__" },
	{ "_LP64", "_LP64" },
	{ "__SIZEOF_LONG__", "4" },
	{ "__SIZEOF_POINTER__", "4" },
	{ "__SIZEOF_SIZE_T__", "4" },
	{ "__SIZEOF_PTRDIFF_T__", "4" },
	{ "__INT64_TYPE__", "long long int" },
	{ "__UINT64_TYPE__", "long long unsigned int" },
	{ "__INT_LEAST64_TYPE__", "long long int" },
	{ "__UINT_LEAST64_TYPE__", "long long unsigned int" },
	{ "__INT_FAST64_TYPE__", "long long int" },
	{ "__UINT_FAST64_TYPE__", "long long unsigned int" },
	{ "__INTPTR_TYPE__", "int" },
	{ "__UINTPTR_TYPE__", "unsigned int" },
	{ "__INTMAX_TYPE__", "long long int" },
	{ "__UINTMAX_TYPE__", "long long unsigned int" },
	{ "__SIZE_TYPE__", "unsigned int" },
	{ "__PTRDIFF_TYPE__", "int" },
	{ "__INT64_MAX__", "9223372036854775807LL" },
	{ "__UINT64_MAX__", "18446744073709551615ULL" },
	{ "__INT_LEAST64_MAX__", "9223372036854775807LL" },
	{ "__UINT_LEAST64_MAX__", "18446744073709551615ULL" },
	{ "__INT_FAST64_MAX__", "9223372036854775807LL" },
	{ "__UINT_FAST64_MAX__", "18446744073709551615ULL" },
	{ "__INTPTR_MAX__", "2147483647" },
	{ "__INTMAX_MAX__", "9223372036854775807LL" },
	{ "__PTRDIFF_MAX__", "2147483647" },
	{ "__LONG_MAX__", "2147483647L" },
	{ "__UINTPTR_MAX__", "4294967295U" },
	{ "__UINTMAX_MAX__", "18446744073709551615ULL" },
	{ "__SIZE_MAX__", "4294967295U" },
	{ "__INT64_C_SUFFIX__", "LL" },
	{ "__UINT64_C_SUFFIX__", "ULL" },
	{ "__INTMAX_C_SUFFIX__", "LL" },
	{ "__UINTMAX_C_SUFFIX__", "ULL" },
	{ "__INT64_C(7)", "7LL" },
	{ "__UINT64_C(7)", "7ULL" },
	{ "__LONG_WIDTH__", "32" },
	{ "__INTPTR_WIDTH__", "32" },
	{ "__PTRDIFF_WIDTH__", "32" },
	{ "__SIZE_WIDTH__", "32" },
	{ NULL, NULL }
};

/*
 * The macros of the targets whose wchar_t is the signed int.
 */
static const struct macro_expect int_wchar_macros[] = {
	{ "__WCHAR_TYPE__", "int" },
	{ "__WCHAR_MAX__", "2147483647" },
	{ "__WCHAR_MIN__", "( - 2147483647 - 1 )" },
	{ NULL, NULL }
};

/*
 * The long double macros of the targets whose long double is binary64.
 */
static const struct macro_expect binary64_ldbl_macros[] = {
	{ "__SIZEOF_LONG_DOUBLE__", "8" },
	{ "__LDBL_MANT_DIG__", "53" },
	{ "__LDBL_DIG__", "15" },
	{ "__LDBL_DECIMAL_DIG__", "17" },
	{ "__LDBL_MIN_EXP__", "( - 1021 )" },
	{ "__LDBL_MAX_EXP__", "1024" },
	{ "__LDBL_MIN_10_EXP__", "( - 307 )" },
	{ "__LDBL_MAX_10_EXP__", "308" },
	{ "__LDBL_MAX__", "1.79769313486231570815e+308L" },
	{ "__LDBL_MIN__", "2.22507385850720138309e-308L" },
	{ "__LDBL_EPSILON__", "2.22044604925031308085e-16L" },
	{ "__LDBL_DENORM_MIN__", "4.94065645841246544177e-324L" },
	{ NULL, NULL }
};

/*
 * The macros of the big endian targets.
 */
static const struct macro_expect big_endian_macros[] = {
	{ "__BYTE_ORDER__", "4321" },
	{ "__BIG_ENDIAN__", "1" },
	{ "_BIG_ENDIAN", "1" },
	{ NULL, NULL }
};

/*
 * The macros of the little endian targets: no __BIG_ENDIAN__.
 */
static const struct macro_expect little_endian_macros[] = {
	{ "__BYTE_ORDER__", "1234" },
	{ "__BIG_ENDIAN__", "__BIG_ENDIAN__" },
	{ "_BIG_ENDIAN", "_BIG_ENDIAN" },
	{ NULL, NULL }
};

/*
 * The macros of i386 alone.  "i386" is not defined (it would be a name of
 * the C89 name space), nor are the macros of a CPU level or of the
 * floating-point options, which the driver adds.
 */
static const struct macro_expect i386_macros[] = {
	{ "__i386__", "1" },
	{ "__i386", "1" },
	{ "i386", "i386" },
	{ "__CHAR_UNSIGNED__", "__CHAR_UNSIGNED__" },
	{ "__i486__", "__i486__" },
	{ "__i586__", "__i586__" },
	{ "__i686__", "__i686__" },
	{ "__SSE__", "__SSE__" },
	{ "__x86_64__", "__x86_64__" },
	{ "__powerpc__", "__powerpc__" },
	{ "__m68k__", "__m68k__" },
	{ "KERN_USER_ABI_PPC32", "KERN_USER_ABI_PPC32" },
	{ NULL, NULL }
};

/*
 * The macros of ppc32 and ppc64 both.  No CPU model is marked.
 */
static const struct macro_expect ppc_macros[] = {
	{ "__powerpc__", "1" },
	{ "__powerpc", "1" },
	{ "__ppc__", "1" },
	{ "__PPC__", "1" },
	{ "_ARCH_PPC", "1" },
	{ "__CHAR_UNSIGNED__", "1" },
	{ "_ARCH_PWR4", "_ARCH_PWR4" },
	{ "_ARCH_PPCGR", "_ARCH_PPCGR" },
	{ "_ARCH_970", "_ARCH_970" },
	{ "__i386__", "__i386__" },
	{ "__m68k__", "__m68k__" },
	{ "__x86_64__", "__x86_64__" },
	{ NULL, NULL }
};

static const struct macro_expect ppc32_macros[] = {
	{ "KERN_USER_ABI_PPC32", "1" },
	{ "__powerpc64__", "__powerpc64__" },
	{ "__ppc64__", "__ppc64__" },
	{ "__PPC64__", "__PPC64__" },
	{ "_ARCH_PPC64", "_ARCH_PPC64" },
	{ "_CALL_ELF", "_CALL_ELF" },
	{ NULL, NULL }
};

static const struct macro_expect ppc64_macros[] = {
	{ "__powerpc64__", "1" },
	{ "__ppc64__", "1" },
	{ "__PPC64__", "1" },
	{ "_ARCH_PPC64", "1" },
	{ "_CALL_ELF", "2" },
	{ "__SIZEOF_LONG_DOUBLE__", "8" },
	{ "KERN_USER_ABI_PPC32", "KERN_USER_ABI_PPC32" },
	{ NULL, NULL }
};

/*
 * The register names of every target but m68k are written bare.
 */
static const struct macro_expect bare_register_macros[] = {
	{ "__REGISTER_PREFIX__", "" },
	{ NULL, NULL }
};

/*
 * The macros of m68k alone: the 68020 instructions are marked, the 68030,
 * 68040 and the coprocessor, which the driver adds, are not.
 */
static const struct macro_expect m68k_macros[] = {
	{ "__m68k__", "1" },
	{ "__mc68000__", "1" },
	{ "__mc68020__", "1" },
	{ "__REGISTER_PREFIX__", "%" },
	{ "__mc68030__", "__mc68030__" },
	{ "__mc68040__", "__mc68040__" },
	{ "__HAVE_68881__", "__HAVE_68881__" },
	{ "__CHAR_UNSIGNED__", "__CHAR_UNSIGNED__" },
	{ "__powerpc__", "__powerpc__" },
	{ "__i386__", "__i386__" },
	{ "KERN_USER_ABI_PPC32", "KERN_USER_ABI_PPC32" },
	{ NULL, NULL }
};

/*
 * The macros the three older targets do not have.
 */
static const struct macro_expect older_target_macros[] = {
	{ "__ILP32__", "__ILP32__" },
	{ "_ILP32", "_ILP32" },
	{ "__BIG_ENDIAN__", "__BIG_ENDIAN__" },
	{ "__i386__", "__i386__" },
	{ "__powerpc__", "__powerpc__" },
	{ "__m68k__", "__m68k__" },
	{ "KERN_USER_ABI_PPC32", "KERN_USER_ABI_PPC32" },
	{ NULL, NULL }
};

/*
 * Runs each macro of a table through the preprocessor of a target and compares what it expands to.
 */
static void
check_macro_table(
	const struct zc_target *target,
	const struct macro_expect *table)
{
	struct run_config config;
	struct run_result result;
	char text[96];
	unsigned index;

	/* A use of each name is a run of its own, so that a wrong one is named. */
	for (index = 0; table[index].name != NULL; index++) {
		CHECK(strlen(table[index].name) + 2 < sizeof(text));
		strcpy(text, table[index].name);
		strcat(text, "\n");
		run_config_init(&config, text);
		config.target = target;
		run_text(&config, &result);
		if (strcmp(result.text, table[index].value) != 0)
			printf("target %s macro %s: got \"%s\", expected \"%s\"\n", target->name, table[index].name, result.text, table[index].value);
		expect_text(&result, table[index].value, 0, 0);
	}
}

/*
 * Runs a #if over the pointer-sized limits of a target and says whether it holds.
 */
static void
check_limits_condition(
	const struct zc_target *target,
	const char *condition,
	const char *expected)
{
	struct run_config config;
	struct run_result result;
	char text[512];

	/* The text is the condition between a #if that selects "yes" and an #else that selects "no". */
	CHECK(strlen(condition) + 40 < sizeof(text));
	strcpy(text, "#if ");
	strcat(text, condition);
	strcat(text, "\nyes\n#else\nno\n#endif\n");
	run_config_init(&config, text);
	config.target = target;
	run_text(&config, &result);
	expect_text(&result, expected, 0, 0);
}

/* Checks the predefined macros of i386, ppc32, ppc64 and m68k. */
static void
test_new_target_predefines(void)
{
	static const char *const ilp32_condition =
		"__SIZE_MAX__ == 4294967295U && __UINTPTR_MAX__ == 4294967295U"
		" && __INTPTR_MAX__ == 2147483647 && __PTRDIFF_MAX__ == 2147483647"
		" && __LONG_MAX__ == 2147483647L && __INT64_MAX__ == 9223372036854775807LL"
		" && __UINT64_MAX__ == 18446744073709551615ULL && __INTMAX_MAX__ == __INT64_MAX__";
	static const char *const lp64_condition =
		"__SIZE_MAX__ == 18446744073709551615UL && __LONG_MAX__ == 9223372036854775807L"
		" && __INT64_MAX__ == __LONG_MAX__ && __PTRDIFF_MAX__ == __LONG_MAX__";
	const struct zc_target *ilp32_targets[3];
	const struct zc_target *all_targets[7];
	const struct zc_target *lp64_targets[4];
	const struct zc_target *big_endian_targets[3];
	const struct zc_target *new_targets[4];
	unsigned index;

	ilp32_targets[0] = &zc_target_i386;
	ilp32_targets[1] = &zc_target_ppc32;
	ilp32_targets[2] = &zc_target_m68k;
	all_targets[0] = &zc_target_x86_64;
	all_targets[1] = &zc_target_arm64;
	all_targets[2] = &zc_target_riscv64;
	all_targets[3] = &zc_target_i386;
	all_targets[4] = &zc_target_ppc32;
	all_targets[5] = &zc_target_ppc64;
	all_targets[6] = &zc_target_m68k;
	lp64_targets[0] = &zc_target_x86_64;
	lp64_targets[1] = &zc_target_arm64;
	lp64_targets[2] = &zc_target_riscv64;
	lp64_targets[3] = &zc_target_ppc64;
	big_endian_targets[0] = &zc_target_ppc32;
	big_endian_targets[1] = &zc_target_ppc64;
	big_endian_targets[2] = &zc_target_m68k;
	new_targets[0] = &zc_target_i386;
	new_targets[1] = &zc_target_ppc32;
	new_targets[2] = &zc_target_ppc64;
	new_targets[3] = &zc_target_m68k;

	/* What every target defines. */
	for (index = 0; index < 7; index++)
		check_macro_table(all_targets[index], common_macros);

	/* The prefix of register names is empty on all of them but m68k, the last of the list. */
	for (index = 0; index < 6; index++)
		check_macro_table(all_targets[index], bare_register_macros);

	/* The width of long and pointers: LP64 for the 64-bit targets, ILP32 for the others. */
	for (index = 0; index < 4; index++)
		check_macro_table(lp64_targets[index], lp64_macros);
	for (index = 0; index < 3; index++)
		check_macro_table(ilp32_targets[index], ilp32_macros);

	/* __int128 exists on the three 64-bit targets the compiler splits it for. */
	for (index = 0; index < 3; index++)
		check_macro_table(all_targets[index], int128_macros);
	check_macro_table(&zc_target_x86_64_ld64, int128_macros);
	for (index = 0; index < 4; index++)
		check_macro_table(new_targets[index], no_int128_macros);

	/* The byte order. */
	for (index = 0; index < 3; index++)
		check_macro_table(big_endian_targets[index], big_endian_macros);
	check_macro_table(&zc_target_x86_64, little_endian_macros);
	check_macro_table(&zc_target_arm64, little_endian_macros);
	check_macro_table(&zc_target_riscv64, little_endian_macros);
	check_macro_table(&zc_target_i386, little_endian_macros);

	/* The wchar_t of the four new targets is the signed int. */
	for (index = 0; index < 4; index++)
		check_macro_table(new_targets[index], int_wchar_macros);

	/* The long double of the four new targets and of the x86_64 variant of -mlong-double-64 is binary64; the three older ones keep 16 bytes. */
	for (index = 0; index < 4; index++)
		check_macro_table(new_targets[index], binary64_ldbl_macros);
	check_macro_table(&zc_target_x86_64_ld64, binary64_ldbl_macros);
	for (index = 0; index < 3; index++)
		check_macro_table(all_targets[index], older_target_macros);

	/* The marks of each CPU. */
	check_macro_table(&zc_target_i386, i386_macros);
	check_macro_table(&zc_target_ppc32, ppc_macros);
	check_macro_table(&zc_target_ppc64, ppc_macros);
	check_macro_table(&zc_target_ppc32, ppc32_macros);
	check_macro_table(&zc_target_ppc64, ppc64_macros);
	check_macro_table(&zc_target_m68k, m68k_macros);

	/* The limits agree with each other as the preprocessor's own arithmetic reads them. */
	for (index = 0; index < 3; index++)
		check_limits_condition(ilp32_targets[index], ilp32_condition, "yes");
	for (index = 0; index < 4; index++)
		check_limits_condition(lp64_targets[index], lp64_condition, "yes");
}

/* Checks directive inside args. */
static void
test_directive_inside_args(void)
{
	static const char *const options[] = { "-Df(a,b)=a+b" };
	struct run_config config;
	struct run_result result;

	/* A directive between the arguments of an invocation is an error, and it has no effect (C90 3.8.3 leaves it undefined). */
	run_config_init(&config, "f(1,\n#define X 5\n2)\nX\n");
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "1 + 2 X", 1, 0);

	/* A conditional directive there is refused too, and everything after it is read. */
	run_config_init(&config, "f(1,\n#if 0\n2)\nX\n#endif\n3)\n");
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	CHECK_U64(result.errors, 2);

	/* A directive after the invocation, or before the name, is carried out as usual. */
	run_config_init(&config, "#define X 5\nf(1, 2)\n#define Y 6\nX Y\n");
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "1 + 2 5 6", 0, 0);

	/* A directive line between a macro's name and the parenthesis ends the search: the name is not an invocation, as gcc and clang have it. */
	run_config_init(&config, "f\n#define X 5\n(1, 2)\nX\n");
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "f ( 1 , 2 ) 5", 0, 0);
}

/* Checks that any directive line between a macro's name and its '(' makes no invocation. */
static void
test_directive_before_paren(void)
{
	static const char *const options[] = { "-Df(a)=<a>" };
	static const char *const sources[] = {
		"f\n#undef X\n(1)\n",
		"f\n#if 1\n(1)\n#endif\n",
		"f\n#if 0\nx\n#endif\n(1)\n",
		"#if 1\nf\n#endif\n(1)\n",
		"f\n#ifdef f\n(1)\n#endif\n",
		"f\n#\n(1)\n",
		"f\n#line 50\n(1)\n",
		"f\n#pragma x\n(1)\n",
	};
	struct run_config config;
	struct run_result result;
	size_t index;

	for (index = 0; index < sizeof(sources) / sizeof(sources[0]); index++) {
		run_config_init(&config, sources[index]);
		config.options = options;
		config.option_count = 1;
		run_text(&config, &result);
		expect_text(&result, "f ( 1 )", 0, 0);
	}

	/* Blank lines alone are white space: the invocation is made. */
	run_config_init(&config, "f\n\n\n(1)\n");
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "< 1 >", 0, 0);
}

/* Checks that a macro's name and its '(' in different files make no invocation. */
static void
test_paren_in_other_file(void)
{
	static const char *const options[] = { "-Df(a,b)=a+b" };
	struct run_config config;
	struct run_result result;
	char main_here[PATH_MAX_TEST];

	tree_path(main_here, sizeof(main_here), "main.c");

	/* The '(' at the start of an included file does not follow the name before the #include line (C99 5.1.1.2 paragraph 1, phase 4). */
	run_config_init(&config, "f\n#include \"paren.h\"\nend\n");
	config.name = main_here;
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "f ( 1 , 2 ) end", 0, 0);

	/* A name at the end of an included file is not followed by the '(' of the file that included it. */
	run_config_init(&config, "#include \"tailname.h\"\n(1, 2)\n");
	config.name = main_here;
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "T f ( 1 , 2 )", 0, 0);

	/* An #include line of a guarded file read before ends the search too, so that the result does not depend on the guard. */
	run_config_init(&config, "#include \"guard.h\"\nf\n#include \"guard.h\"\n(1, 2)\n");
	config.name = main_here;
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "GUARD f ( 1 , 2 )", 0, 0);

	/* A #pragma line before the #include line keeps its place between the name and the '('. */
	run_config_init(&config, "f\n#pragma x\n#include \"paren.h\"\n");
	config.name = main_here;
	config.options = options;
	config.option_count = 1;
	config.keep_pragmas = 1;
	run_text(&config, &result);
	expect_text(&result, "f #pragma x ( 1 , 2 )", 0, 0);

	/* An invocation written after the #include line in one file is still replaced. */
	run_config_init(&config, "#include \"paren.h\"\nf\n(3, 4)\n");
	config.name = main_here;
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "( 1 , 2 ) 3 + 4", 0, 0);
}

/* Checks pragma order after lookahead. */
static void
test_pragma_order_after_lookahead(void)
{
	static const char *const options[] = { "-Df(a)=a" };
	struct run_config config;
	struct run_result result;

	/* The lookahead for the '(' of a function-like macro reads past a #pragma line; the order of what is returned is unchanged. */
	run_config_init(&config, "f\n#pragma x\ny\n");
	config.options = options;
	config.option_count = 1;
	config.keep_pragmas = 1;
	run_text(&config, &result);
	expect_text(&result, "f #pragma x y", 0, 0);
	CHECK_U64(result.tokens[1].flags & PP_TOKEN_PRAGMA, PP_TOKEN_PRAGMA);

	/* A '(' after the #pragma line does not make an invocation: the order is still unchanged. */
	run_config_init(&config, "f\n#pragma x\n(1) y\n");
	config.options = options;
	config.option_count = 1;
	config.keep_pragmas = 1;
	run_text(&config, &result);
	expect_text(&result, "f #pragma x ( 1 ) y", 0, 0);

	/* Without keeping pragmas the line is dropped entirely, and still ends the search. */
	run_config_init(&config, "f\n#pragma x\n(1) y\n");
	config.options = options;
	config.option_count = 1;
	run_text(&config, &result);
	expect_text(&result, "f ( 1 ) y", 0, 0);
}

/*
 * Builds the value 2^exponent as a floating-point value of the library.
 */
static void
power_of_two(
	struct zc_fp *value,
	int32_t exponent)
{
	/* The significand is the single leading bit: value = 2^127 * 2^(exponent - 127). */
	value->kind = ZC_FP_FINITE;
	value->negative = 0;
	value->exponent = exponent;
	value->significand_high = 0x8000000000000000UL;
	value->significand_low = 0;
}

/*
 * Reads the long double macro of a target from a run of its predefines and compares it with the exact value.
 */
static void
check_ldbl_macro(
	const struct zc_target *target,
	const char *name,
	const struct zc_fp *expected)
{
	struct run_config config;
	struct run_result result;
	struct zc_fp parsed;
	unsigned status;
	size_t length;
	char text[64];

	/* Reads the macro's replacement through the preprocessor. */
	CHECK(strlen(name) + 2 < sizeof(text));
	strcpy(text, name);
	strcat(text, "\n");
	run_config_init(&config, text);
	config.target = target;
	run_text(&config, &result);
	CHECK_U64(result.errors, 0);
	CHECK_U64(result.warnings, 0);
	CHECK_U64(result.count, 1);

	/* Parses the decimal text without its L suffix in the target's long double format, then compares the exact values. */
	length = strlen(result.tokens[0].spelling);
	CHECK(length > 1);
	CHECK_U64(result.tokens[0].spelling[length - 1], 'L');
	status = zc_fp_parse_decimal(result.tokens[0].spelling, length - 1, target->long_double_format, &parsed);
	CHECK_U64(status & (ZC_FP_INVALID | ZC_FP_OVERFLOW), 0);
	CHECK_I64(parsed.kind, ZC_FP_FINITE);
	CHECK_I64(zc_fp_compare(&parsed, expected), 0);
}

/* Checks ldbl predefines. */
static void
test_ldbl_predefines(void)
{
	const struct zc_target *new_targets[4];
	unsigned index;
	struct zc_fp expected;
	struct run_config config;
	struct run_result result;

	/* The x87 extended format: 64-bit significand, exponents from -16382 to 16383. */
	CHECK_I64(zc_target_x86_64.long_double_format, ZC_FP_X87_80);

	/* LDBL_MAX is (1 - 2^-64) * 2^16384: sixty-four one bits at the top of the significand, weight 2^16383. */
	expected.kind = ZC_FP_FINITE;
	expected.negative = 0;
	expected.exponent = 16383;
	expected.significand_high = 0xffffffffffffffffUL;
	expected.significand_low = 0;
	check_ldbl_macro(&zc_target_x86_64, "__LDBL_MAX__", &expected);

	/* LDBL_MIN is 2^-16382, LDBL_EPSILON is 2^-63, the smallest denormal is 2^(-16382-63). */
	power_of_two(&expected, -16382);
	check_ldbl_macro(&zc_target_x86_64, "__LDBL_MIN__", &expected);
	power_of_two(&expected, -63);
	check_ldbl_macro(&zc_target_x86_64, "__LDBL_EPSILON__", &expected);
	power_of_two(&expected, -16445);
	check_ldbl_macro(&zc_target_x86_64, "__LDBL_DENORM_MIN__", &expected);

	/* The binary128 format of arm64 and riscv64: 113-bit significand, the same exponent range. */
	CHECK_I64(zc_target_arm64.long_double_format, ZC_FP_BINARY128);
	CHECK_I64(zc_target_riscv64.long_double_format, ZC_FP_BINARY128);

	/* LDBL_MAX is (1 - 2^-113) * 2^16384: 113 one bits, so the low word has its top 49 bits set. */
	expected.kind = ZC_FP_FINITE;
	expected.negative = 0;
	expected.exponent = 16383;
	expected.significand_high = 0xffffffffffffffffUL;
	expected.significand_low = 0xffffffffffff8000UL;
	check_ldbl_macro(&zc_target_arm64, "__LDBL_MAX__", &expected);
	check_ldbl_macro(&zc_target_riscv64, "__LDBL_MAX__", &expected);

	/* LDBL_MIN is 2^-16382, LDBL_EPSILON is 2^-112, the smallest denormal is 2^(-16382-112). */
	power_of_two(&expected, -16382);
	check_ldbl_macro(&zc_target_arm64, "__LDBL_MIN__", &expected);
	check_ldbl_macro(&zc_target_riscv64, "__LDBL_MIN__", &expected);
	power_of_two(&expected, -112);
	check_ldbl_macro(&zc_target_arm64, "__LDBL_EPSILON__", &expected);
	check_ldbl_macro(&zc_target_riscv64, "__LDBL_EPSILON__", &expected);
	power_of_two(&expected, -16494);
	check_ldbl_macro(&zc_target_arm64, "__LDBL_DENORM_MIN__", &expected);
	check_ldbl_macro(&zc_target_riscv64, "__LDBL_DENORM_MIN__", &expected);

	/* The binary64 format of i386, ppc32, ppc64 and m68k: 53-bit significand, exponents from -1022 to 1023. */
	CHECK_I64(zc_target_i386.long_double_format, ZC_FP_BINARY64);
	CHECK_I64(zc_target_ppc32.long_double_format, ZC_FP_BINARY64);
	CHECK_I64(zc_target_ppc64.long_double_format, ZC_FP_BINARY64);
	CHECK_I64(zc_target_m68k.long_double_format, ZC_FP_BINARY64);
	new_targets[0] = &zc_target_i386;
	new_targets[1] = &zc_target_ppc32;
	new_targets[2] = &zc_target_ppc64;
	new_targets[3] = &zc_target_m68k;

	/* LDBL_MAX is (1 - 2^-53) * 2^1024: 53 one bits at the top of the significand, weight 2^1023. */
	expected.kind = ZC_FP_FINITE;
	expected.negative = 0;
	expected.exponent = 1023;
	expected.significand_high = 0xfffffffffffff800UL;
	expected.significand_low = 0;
	for (index = 0; index < 4; index++)
		check_ldbl_macro(new_targets[index], "__LDBL_MAX__", &expected);

	/* LDBL_MIN is 2^-1022, LDBL_EPSILON is 2^-52, the smallest denormal is 2^(-1022-52). */
	for (index = 0; index < 4; index++) {
		power_of_two(&expected, -1022);
		check_ldbl_macro(new_targets[index], "__LDBL_MIN__", &expected);
		power_of_two(&expected, -52);
		check_ldbl_macro(new_targets[index], "__LDBL_EPSILON__", &expected);
		power_of_two(&expected, -1074);
		check_ldbl_macro(new_targets[index], "__LDBL_DENORM_MIN__", &expected);
	}

	/* The size of long double: 16 bytes on the three 64-bit targets with a wide format, 8 on the others. */
	run_config_init(&config, "__SIZEOF_LONG_DOUBLE__\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "16", 0, 0);
	config.target = &zc_target_arm64;
	run_text(&config, &result);
	expect_text(&result, "16", 0, 0);
	config.target = &zc_target_riscv64;
	run_text(&config, &result);
	expect_text(&result, "16", 0, 0);

	/* The mantissa digits and the decimal digits of the three targets. */
	run_config_init(&config, "__LDBL_MANT_DIG__ __LDBL_DIG__ __LDBL_DECIMAL_DIG__ __LDBL_MIN_EXP__ __LDBL_MAX_EXP__ __LDBL_MIN_10_EXP__ __LDBL_MAX_10_EXP__\n");
	config.target = &zc_target_x86_64;
	run_text(&config, &result);
	expect_text(&result, "64 18 21 ( - 16381 ) 16384 ( - 4931 ) 4932", 0, 0);
	config.target = &zc_target_arm64;
	run_text(&config, &result);
	expect_text(&result, "113 33 36 ( - 16381 ) 16384 ( - 4931 ) 4932", 0, 0);
	config.target = &zc_target_riscv64;
	run_text(&config, &result);
	expect_text(&result, "113 33 36 ( - 16381 ) 16384 ( - 4931 ) 4932", 0, 0);
}

/* Checks system header flag. */
static void
test_system_header_flag(void)
{
	struct run_config config;
	struct run_result result;
	char inc1[PATH_MAX_TEST];
	char sys[PATH_MAX_TEST];
	char main_work[PATH_MAX_TEST];
	const char *inc_dirs[1];
	const char *sys_dirs[1];

	tree_path(inc1, sizeof(inc1), "inc1");
	tree_path(sys, sizeof(sys), "sys");
	tree_path(main_work, sizeof(main_work), "work/main.c");
	inc_dirs[0] = inc1;
	sys_dirs[0] = sys;

	/* Tokens spelled in a header found through -isystem, and the replacement of a macro defined there, carry the flag. */
	run_config_init(&config, "mainone\n#include <sysmac.h>\nSYSM\nmaintwo\n#include <incmac.h>\n");
	config.name = main_work;
	config.include_dirs = inc_dirs;
	config.include_count = 1;
	config.system_dirs = sys_dirs;
	config.system_count = 1;
	run_text(&config, &result);
	expect_text(&result, "mainone systok sysvalue maintwo inctok", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, 0);
	CHECK_U64(result.tokens[1].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	CHECK_U64(result.tokens[2].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	CHECK_U64(result.tokens[3].flags & PP_TOKEN_SYSTEM_HEADER, 0);
	CHECK_U64(result.tokens[4].flags & PP_TOKEN_SYSTEM_HEADER, 0);

	/* A header found through the standard directory is a system header as well. */
	run_config_init(&config, "#include <sysmac.h>\nSYSM\n");
	config.name = main_work;
	config.standard_dir = sys;
	run_text(&config, &result);
	expect_text(&result, "systok sysvalue", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	CHECK_U64(result.tokens[1].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);

	/* A pragma line kept for the text output is the system header's when its macro made the operator, and the user's otherwise. */
	run_config_init(&config, "#include <pragmac.h>\nPRAGOP\n_Pragma(\"bar\")\nx\n");
	config.name = main_work;
	config.standard = PP_STD_C99;
	config.system_dirs = sys_dirs;
	config.system_count = 1;
	config.keep_pragmas = 1;
	run_text(&config, &result);
	expect_text(&result, "#pragma foo #pragma bar x", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	CHECK_U64(result.tokens[1].flags & PP_TOKEN_SYSTEM_HEADER, 0);

	/* A predefined macro is the program's own text, except where the text holds long long, an extension that the program did not write. */
	run_config_init(&config, "__SIZEOF_INT__ __INT64_TYPE__\n");
	config.target = zc_target_find("i386");
	run_text(&config, &result);
	expect_text(&result, "4 long long int", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, 0);
	CHECK_U64(result.tokens[1].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);

	/* A macro of the main file has unflagged tokens in the main file, and flagged ones where a system header's text uses it. */
	run_config_init(&config, "#define MAINM mval\nMAINM\n");
	config.name = main_work;
	run_text(&config, &result);
	expect_text(&result, "mval", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, 0);
}

/* Checks #include_next and __has_include_next. */
static void
test_include_next(void)
{
	struct run_config config;
	struct run_result result;
	char inc1[PATH_MAX_TEST];
	char inc2[PATH_MAX_TEST];
	char sys[PATH_MAX_TEST];
	char std[PATH_MAX_TEST];
	char after[PATH_MAX_TEST];
	char main_work[PATH_MAX_TEST];
	const char *dirs_12[2];
	const char *sys_dirs[1];
	const char *after_dirs[1];

	tree_path(inc1, sizeof(inc1), "inc1");
	tree_path(inc2, sizeof(inc2), "inc2");
	tree_path(sys, sizeof(sys), "sys");
	tree_path(std, sizeof(std), "std");
	tree_path(after, sizeof(after), "after");
	tree_path(main_work, sizeof(main_work), "work/main.c");
	dirs_12[0] = inc1;
	dirs_12[1] = inc2;
	sys_dirs[0] = sys;
	after_dirs[0] = after;

	/* A header that is found in -I inc1 goes on to the next directory. */
	run_config_init(&config, "#include <n.h>\n");
	config.name = main_work;
	config.include_dirs = dirs_12;
	config.include_count = 2;
	run_text(&config, &result);
	expect_text(&result, "N1 N2", 0, 0);

	/* The search goes on past -I, -isystem and the standard directory to -idirafter. */
	run_config_init(&config, "#include <chain.h>\n");
	config.name = main_work;
	config.include_dirs = dirs_12;
	config.include_count = 2;
	config.system_dirs = sys_dirs;
	config.system_count = 1;
	config.standard_dir = std;
	config.after_dirs = after_dirs;
	config.after_count = 1;
	run_text(&config, &result);
	expect_text(&result, "C1 C2 CS CD CA", 0, 0);

	/* __has_include_next looks only after the directory the file was found in. */
	run_config_init(&config, "#include <hn.h>\n#include <hno.h>\n");
	config.name = main_work;
	config.include_dirs = dirs_12;
	config.include_count = 2;
	run_text(&config, &result);
	expect_text(&result, "NEXT_YES ONLY_NO", 0, 0);

	/* In the main file #include_next searches from the start, with a warning. */
	run_config_init(&config, "#include_next <a.h>\n");
	config.name = main_work;
	config.include_dirs = dirs_12;
	config.include_count = 2;
	run_text(&config, &result);
	expect_text(&result, "INC1", 0, 1);

	/* -pedantic adds a warning that it is an extension. */
	config.pedantic = 1;
	run_text(&config, &result);
	expect_text(&result, "INC1", 0, 2);

	/* A header with nothing after its directory is an error. */
	run_config_init(&config, "#include <last.h>\n");
	config.name = main_work;
	config.include_dirs = dirs_12;
	config.include_count = 2;
	run_text(&config, &result);
	expect_text(&result, "LAST", 1, 0);

	/* The operator is known, and #ifdef sees it. */
	run_config_init(&config, "#if defined(__has_include_next)\nYES\n#endif\n#ifdef __has_include_next\nYES2\n#endif\n");
	config.name = main_work;
	run_text(&config, &result);
	expect_text(&result, "YES YES2", 0, 0);

	/* In the main file __has_include_next searches from the start, and does not warn. */
	run_config_init(&config, "#if __has_include_next(<a.h>)\nFOUND\n#endif\n");
	config.name = main_work;
	config.include_dirs = dirs_12;
	config.include_count = 2;
	run_text(&config, &result);
	expect_text(&result, "FOUND", 0, 0);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Makes the headers the include tests read. */
	tree_setup();

	/* Runs the tests in the order they are written. */
	test_define_undef_directives();
	test_conditionals();
	test_ifdef_ifndef();
	test_include_search();
	test_include_extra_options();
	test_include_next();
	test_include_macro_form();
	test_include_errors();
	test_pragma_once_and_guard();
	test_line_directive();
	test_extra_tokens();
	test_file_without_newline();
	test_error_directive();
	test_unknown_directive();
	test_ident_directive();
	test_preprocessed_mode();
	test_predefines();
	test_directive_inside_args();
	test_directive_before_paren();
	test_paren_in_other_file();
	test_pragma_order_after_lookahead();
	test_ldbl_predefines();
	test_new_target_predefines();
	test_system_header_flag();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_dir");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
