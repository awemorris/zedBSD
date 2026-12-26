/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the pragma lines the preprocessor passes to the front end:
 * PRAGMA_BEGIN and PRAGMA_END, the expansion of OpenMP directives and not
 * of loop pragmas, the pragma lines set aside around a macro invocation,
 * -E, .i input, -Wunknown-pragmas and _OPENMP ([OMP52] 3.1 directive
 * format, 3.2 conditional compilation and _OPENMP).
 *
 * The harness opens the source with pp_open_memory and writes the tokens
 * pp_next returns as one string ("<omp" for PRAGMA_BEGIN with its name, ">"
 * for PRAGMA_END); include files go under TMPDIR.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. "#pragma omp parallel num_threads(N)" then "x;" with openmp 0: only "x
 *    ;", no warning.
 * 2. "#define N 4", the same pragma, openmp 1: "<omp parallel num_threads (
 *    4 ) > x ;".
 * 3. "#pragma omp" alone: "<omp > x ;" (no tokens).
 * 4. A pragma line continued with a backslash: one BEGIN...END with 5
 *    tokens.
 * 5. _Pragma("omp barrier") x; in C99: "<omp barrier > x ;", BEGIN at the
 *    place of _Pragma.
 * 6. The same in C89: _Pragma is an identifier, the tokens are unchanged.
 * 7. "#define P _Pragma("omp for")" and "P for (;;) ;": "<omp for > for ( ;
 *    ; ) ;".
 * 8. _Pragma in a macro argument: resolved after the replacement, "<omp
 *    barrier > y ;".
 * 9. A pragma line between a function-like macro name and its "(": set
 *    aside and read after the replacement, "2 + 1 <omp barrier > ;".
 * 10. The same when the name is not followed by "(": the order is kept, "f
 *     <omp barrier > ;".
 * 11. _Pragma inside the expansion of a pragma line: one error "'_Pragma'
 *     cannot appear in a pragma directive", one BEGIN only.
 * 12. An unterminated macro argument list on a pragma line: one error, END
 *     before the next line, no stop.
 * 13. loop_pragmas 1: "#pragma ivdep" and "#pragma GCC unroll N" pass
 *     unexpanded (NO_EXPAND), "GCC diagnostic" is dropped.
 * 14. The same with loop_pragmas 0 and openmp 1: nothing passes.
 * 15. warn_unknown_pragmas 1, openmp 0: foo, omp and STDC lines warn (3),
 *     once does not.
 * 16. The same with the warning off: no warning.
 * 17. An unknown pragma in a system header (-isystem): no warning.
 * 18. A pragma in a skipped #if 0 group is not processed: one BEGIN.
 * 19. A pragma in an included header: "<omp barrier >" with depth 1.
 * 20. _OPENMP with openmp 1 in C89, C99, C17 and C23: 200505.
 * 21. _OPENMP with openmp 0: stays an identifier.
 * 22. _OPENMP with openmp 1 and -U _OPENMP: an identifier.
 * 23. -E with openmp 1: the pragma line written with its expanded tokens,
 *     _Pragma written as a #pragma line (line breaks from the rules of
 *     begins_line).
 * 24. The same input with openmp 0: the line as before (no expansion, one
 *     space where LEADING_SPACE was).
 * 25. -E of loop pragmas with loop_pragmas 1: the lines as before, no
 *     warning.
 * 26. .i round trip: the -E text of the inputs of 2, 5 and 9 read with
 *     preprocessed 1 gives the same kinds and spellings.
 * 27. .i input with a pragma using N: N is not expanded.
 * 28. 1000 random pragma lines from a fixed-seed xorshift under ASan: no
 *     crash, it ends, BEGIN and END pair up and never nest.
 *
 * #pragma pack (warned about unless -Wno-pragmas), numbered in main:
 * 33-37. every form, the _Pragma operator and a macro of it, a system
 *     header, the two warning options, and -E.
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
 * The most tokens one run records, the longest text of their spellings,
 * and the longest path and message a test keeps.
 */
#define RUN_TOKENS_MAX	64
#define RUN_TEXT_MAX	2048
#define PATH_MAX_TEST	512
#define MESSAGE_MAX	4096

/*
 * The most tokens one run reads before it is judged not to end.
 */
#define RUN_GUARD	200000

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
	char spelling[48];
};

/*
 * What running one text produced: its tokens, their spellings joined by
 * one space (a PRAGMA_BEGIN as "<" and its name, a PRAGMA_END as ">"), the
 * diagnostics and how many errors and warnings there were.
 */
struct run_result {
	struct run_token tokens[RUN_TOKENS_MAX];
	unsigned count;
	char text[RUN_TEXT_MAX];
	char messages[MESSAGE_MAX];
	unsigned long errors;
	unsigned long warnings;
	int finished;
	int stopped;
};

/*
 * What one run is told: the text, the switches of the preprocessor and the
 * directories and options of the command line.
 */
struct run_config {
	const char *source;
	enum pp_standard standard;
	int openmp;
	int loop_pragmas;
	int warn_unknown_pragmas;
	int no_warn_pragmas;
	int keep_pragmas;
	int preprocessed;
	const char *const *options;
	unsigned option_count;
	const char *const *include_dirs;
	unsigned include_count;
	const char *const *system_dirs;
	unsigned system_count;
};

/*
 * One preprocessor state with its options and diagnostic sink.
 */
struct harness {
	struct pp_options options;
	struct zc_diag diag;
	FILE *stream;
	struct pp_state *pp;
};

/*
 * The directory the include tests write their headers under, as a path
 * (the temporary directory and a made-up name), set up once by main.
 */
static char tree_root[PATH_MAX_TEST];
static char tree_user[PATH_MAX_TEST];
static char tree_system[PATH_MAX_TEST];

static void config_init(struct run_config *config, const char *source);
static void harness_open(struct harness *harness, const struct run_config *config);
static void harness_close(struct harness *harness);
static void harness_messages(struct harness *harness, struct run_result *result);
static void run_tokens(const struct run_config *config, struct run_result *result);
static void run_write(const struct run_config *config, struct run_result *result);
static void expect_text(const struct run_result *result, const char *expected, unsigned long errors, unsigned long warnings);
static void expect_standard_text(enum pp_standard standard, int openmp, const char *source, const char *expected, unsigned long errors, unsigned long warnings);
static int has_message(const struct run_result *result, const char *part);
static void tree_write(const char *directory, const char *name, const char *contents);
static void tree_setup(void);
static uint32_t next_random(uint32_t *state);
static void make_random_source(struct zc_buf *source, uint32_t *state, unsigned lines);
static void test_pairs_never_nest(void);
static void check_round_trip(const char *source);

/*
 * Fills config with the defaults: C17, every switch off, the text given.
 */
static void
config_init(
	struct run_config *config,
	const char *source)
{
	/* Zero is the default of every switch; the standard is C17. */
	memset(config, 0, sizeof(*config));
	config->source = source;
	config->standard = PP_STD_C17;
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

	/* Starts from options with no target and sets the switches. */
	pp_options_init(&harness->options, NULL);
	harness->options.standard = config->standard;
	harness->options.standard_dir = NULL;
	harness->options.openmp = config->openmp;
	harness->options.loop_pragmas = config->loop_pragmas;
	harness->options.warn_unknown_pragmas = config->warn_unknown_pragmas;
	harness->options.no_warn_pragmas = config->no_warn_pragmas;
	harness->options.preprocessed = config->preprocessed;

	/* Adds the directories, in order. */
	for (index = 0; index < config->include_count; index++) {
		slot = zc_vec_push(&harness->options.include_dirs);
		*slot = config->include_dirs[index];
	}

	for (index = 0; index < config->system_count; index++) {
		slot = zc_vec_push(&harness->options.system_dirs);
		*slot = config->system_dirs[index];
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

	/* Opens the text, ended by a new-line, as a file. */
	length = strlen(config->source);
	text = zc_xmalloc(length + 2);
	memcpy(text, config->source, length);
	if (length == 0 || text[length - 1] != '\n') {
		text[length] = '\n';
		length++;
	}

	text[length] = '\0';
	harness->pp = pp_open_memory(&harness->options, "t.c", text, length, &harness->diag);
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
 * Records the diagnostics the run made.
 */
static void
harness_messages(
	struct harness *harness,
	struct run_result *result)
{
	size_t read_count;

	/* Counts them, then reads the messages back from the scratch stream. */
	result->errors = harness->diag.error_count;
	result->warnings = harness->diag.warning_count;
	if (harness->pp != NULL)
		result->stopped = harness->pp->stopped;
	fflush(harness->stream);
	rewind(harness->stream);
	read_count = fread(result->messages, 1, sizeof(result->messages) - 1, harness->stream);
	result->messages[read_count] = '\0';
}

/*
 * Reads a configuration's text to its end with pp_next and records the tokens.
 */
static void
run_tokens(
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

	memset(result, 0, sizeof(*result));
	harness_open(&harness, config);
	if (harness.pp == NULL) {
		harness_close(&harness);
		return;
	}

	/* Reads tokens until the end, with a bound against a run that does not end. */
	used = 0;
	guard = 0;
	for (;;) {
		status = pp_next(harness.pp, &token);
		if (status < 0)
			break;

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
			saved->spelling[0] = '\0';
			if (token.length < sizeof(saved->spelling)) {
				memcpy(saved->spelling, token.spelling, token.length);
				saved->spelling[token.length] = '\0';
			}
		}

		result->count++;

		/* Joins the spelling to the text: "<name" for a BEGIN, ">" for an END, with one space between tokens. */
		length = token.length;
		if (used + length + 3 < sizeof(result->text)) {
			if (used > 0) {
				result->text[used] = ' ';
				used++;
			}

			if (token.kind == PP_TOKEN_PRAGMA_BEGIN) {
				result->text[used] = '<';
				used++;
			}

			if (token.kind == PP_TOKEN_PRAGMA_END) {
				result->text[used] = '>';
				used++;
			} else {
				memcpy(result->text + used, token.spelling, length);
				used += length;
			}

			result->text[used] = '\0';
		}
	}

	harness_messages(&harness, result);
	harness_close(&harness);
}

/*
 * Writes a configuration's text as pp_write_text does for -E (no line markers); the text goes to result->text.
 */
static void
run_write(
	const struct run_config *config,
	struct run_result *result)
{
	struct harness harness;
	struct zc_buf out;
	int status;

	memset(result, 0, sizeof(*result));
	harness_open(&harness, config);
	if (harness.pp == NULL) {
		harness_close(&harness);
		return;
	}

	/* Writes everything, then ends the text with a NUL to compare it. */
	zc_buf_init(&out);
	status = pp_write_text(harness.pp, 0, &out);
	result->finished = status == 0;
	zc_buf_putc(&out, '\0');
	CHECK(out.length < sizeof(result->text));
	if (out.length < sizeof(result->text))
		memcpy(result->text, out.data, out.length);
	zc_buf_free(&out);

	harness_messages(&harness, result);
	harness_close(&harness);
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

	/* The run must have come to its end, and said what was worked out. */
	CHECK_I64(result->finished, 1);
	CHECK_STR(result->text, expected);
	CHECK_U64(result->errors, errors);
	CHECK_U64(result->warnings, warnings);
}

/*
 * Runs a text under a standard with openmp as given and checks its result.
 */
static void
expect_standard_text(
	enum pp_standard standard,
	int openmp,
	const char *source,
	const char *expected,
	unsigned long errors,
	unsigned long warnings)
{
	struct run_config config;
	struct run_result result;

	/* Fills the configuration, runs and compares. */
	config_init(&config, source);
	config.standard = standard;
	config.openmp = openmp;
	run_tokens(&config, &result);
	expect_text(&result, expected, errors, warnings);
}

/*
 * Tells whether the diagnostics of a run contain a text.
 */
static int
has_message(
	const struct run_result *result,
	const char *part)
{
	/* A plain search of the messages. */
	return strstr(result->messages, part) != NULL;
}

/*
 * Writes a file of the tree with the given contents.
 */
static void
tree_write(
	const char *directory,
	const char *name,
	const char *contents)
{
	char path[PATH_MAX_TEST];
	int error;

	/* The write is atomic. */
	CHECK(strlen(directory) + strlen(name) + 2 < sizeof(path));
	strcpy(path, directory);
	strcat(path, "/");
	strcat(path, name);
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);
}

/*
 * Makes the tree of headers the include tests use, under the temporary directory.
 *
 *   user/user.h   an unknown pragma, then a token
 *   user/omp.h    an OpenMP directive, then a token
 *   sys/sys.h     an unknown pragma, then a token (found through the system directories)
 *   sys/sysp.h    a macro that expands to a _Pragma, then an OpenMP directive
 */
static void
tree_setup(void)
{
	const char *temporary;
	size_t length;
	int status;

	/* The root is a private one, made afresh in the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	CHECK(length + 40 < sizeof(tree_root));
	strcpy(tree_root, temporary);
	strcpy(tree_root + length, "/zcc-test-pp-omp-XXXXXX");
	CHECK(mkdtemp(tree_root) != NULL);

	/* The two header directories. */
	strcpy(tree_user, tree_root);
	strcat(tree_user, "/user");
	strcpy(tree_system, tree_root);
	strcat(tree_system, "/sys");
	status = mkdir(tree_user, 0777);
	CHECK(status == 0 || errno == EEXIST);
	status = mkdir(tree_system, 0777);
	CHECK(status == 0 || errno == EEXIST);

	/* The headers. */
	tree_write(tree_user, "user.h", "#pragma foo\nUSERTOK\n");
	tree_write(tree_user, "omp.h", "#pragma omp barrier\nHDR\n");
	tree_write(tree_system, "sys.h", "#pragma foo\nSYSTOK\n");
	tree_write(tree_system, "sysp.h", "#define SYSP _Pragma(\"foo\")\n#pragma omp barrier\n");
	tree_write(tree_system, "pack.h", "#pragma pack(1)\nSYSPACK\n");
}

/*
 * Returns the next number of a xorshift generator (a fixed seed gives a fixed sequence).
 */
static uint32_t
next_random(
	uint32_t *state)
{
	uint32_t value;

	/* The 13, 17, 5 xorshift of 32 bits. */
	value = *state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	*state = value;

	/* Succeeded: the next number. */
	return value;
}

/*
 * Builds a text of pragma-like lines: directives, _Pragma operators and macros made from the same few tokens.
 */
static void
make_random_source(
	struct zc_buf *source,
	uint32_t *state,
	unsigned lines)
{
	static const char *const pieces[] = {
		"omp", "parallel", "(", ")", ",", "_Pragma", "\"omp x\"", "N", "G(", "G", "a"
	};
	unsigned line;
	unsigned count;
	unsigned index;
	unsigned kind;

	/* Each line is one of six shapes, followed by up to eight pieces. */
	for (line = 0; line < lines; line++) {
		kind = next_random(state) % 6;
		if (kind == 0)
			zc_buf_puts(source, "#pragma omp");
		else if (kind == 1)
			zc_buf_puts(source, "#pragma");
		else if (kind == 3)
			zc_buf_puts(source, "#define N");
		else if (kind == 4)
			zc_buf_puts(source, "#define G(a)");
		else if (kind == 5)
			zc_buf_puts(source, "_Pragma(\"omp x\")");

		count = next_random(state) % 9;
		for (index = 0; index < count; index++) {
			zc_buf_putc(source, ' ');
			zc_buf_puts(source, pieces[next_random(state) % (sizeof(pieces) / sizeof(pieces[0]))]);
		}

		zc_buf_putc(source, '\n');
	}

	zc_buf_putc(source, '\0');
}

/*
 * Reads 1000 random lines and checks the run ends and the pragma lines pair up and never nest.
 */
static void
test_pairs_never_nest(void)
{
	struct run_config config;
	struct harness harness;
	struct zc_buf source;
	struct pp_token token;
	uint32_t state;
	unsigned guard;
	unsigned depth;
	unsigned begins;
	unsigned ends;
	unsigned round;
	int status;
	int finished;
	int nested;
	int unpaired;

	state = 2463534242U;
	for (round = 0; round < 3; round++) {
		/* Builds the text. */
		zc_buf_init(&source);
		make_random_source(&source, &state, 1000);

		/* Reads it to the end. */
		config_init(&config, (const char *)source.data);
		config.openmp = 1;
		harness_open(&harness, &config);
		depth = 0;
		begins = 0;
		ends = 0;
		guard = 0;
		finished = 0;
		nested = 0;
		unpaired = 0;
		for (;;) {
			status = pp_next(harness.pp, &token);
			if (status < 0)
				break;

			if (status == 0) {
				finished = 1;
				break;
			}

			guard++;
			if (guard > RUN_GUARD)
				break;

			/* A BEGIN inside a line is nesting, an END outside one is a lone END. */
			if (token.kind == PP_TOKEN_PRAGMA_BEGIN) {
				if (depth != 0)
					nested = 1;
				depth = 1;
				begins++;
			} else if (token.kind == PP_TOKEN_PRAGMA_END) {
				if (depth == 0)
					unpaired = 1;
				depth = 0;
				ends++;
			}
		}

		/* The run ended, with as many ENDs as BEGINs and no line open. */
		CHECK_I64(finished, 1);
		CHECK_I64(nested, 0);
		CHECK_I64(unpaired, 0);
		CHECK_U64(begins, ends);
		CHECK_U64(depth, 0);
		CHECK(begins > 0);

		harness_close(&harness);
		zc_buf_free(&source);
	}
}

/*
 * Checks that the -E text of a source, read as a preprocessed input, gives the same kinds and spellings as reading the source itself.
 */
static void
check_round_trip(
	const char *source)
{
	struct run_config config;
	struct run_result direct;
	struct run_result written;
	struct run_result again;
	unsigned index;

	/* Reads the source directly, with openmp. */
	config_init(&config, source);
	config.openmp = 1;
	run_tokens(&config, &direct);
	CHECK_I64(direct.finished, 1);
	CHECK_U64(direct.errors, 0);

	/* Writes it as -E does with openmp, then reads that text as preprocessed. */
	run_write(&config, &written);
	CHECK_I64(written.finished, 1);
	config.source = written.text;
	config.preprocessed = 1;
	run_tokens(&config, &again);
	CHECK_I64(again.finished, 1);

	/* The tokens are the same, kind by kind. */
	CHECK_U64(again.count, direct.count);
	CHECK_STR(again.text, direct.text);
	for (index = 0; index < direct.count && index < again.count && index < RUN_TOKENS_MAX; index++)
		CHECK_I64(again.tokens[index].kind, direct.tokens[index].kind);
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	struct run_config config;
	struct run_result result;
	const char *options[2];
	const char *include_dirs[1];
	const char *system_dirs[1];
	int status;

	tree_setup();

	/*
	 * 1. Without openmp an omp line is an unknown pragma and is dropped.
	 * Expected from [OMP52] 3.1 (an omp directive is recognised only when the OpenMP
	 * extension is on) and C17 6.10.6 (an unrecognised pragma is ignored): only the
	 * tokens of the next line.
	 */
	expect_standard_text(PP_STD_C17, 0, "#pragma omp parallel num_threads(N)\nx;\n", "x ;", 0, 0);

	/*
	 * 2. The tokens of an omp directive are macro-expanded.
	 * Expected from [OMP52] 3.1 (the tokens after omp are subject to macro replacement):
	 * N becomes 4; BEGIN is on line 2 column 1, END is at the ")" in column 35.
	 */
	config_init(&config, "#define N 4\n#pragma omp parallel num_threads(N)\nx;\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp parallel num_threads ( 4 ) > x ;", 0, 0);
	CHECK_U64(result.tokens[0].kind, PP_TOKEN_PRAGMA_BEGIN);
	CHECK_U64(result.tokens[0].line, 2);
	CHECK_U64(result.tokens[0].column, 1);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_LINE_START, PP_TOKEN_LINE_START);
	CHECK_U64(result.tokens[6].kind, PP_TOKEN_PRAGMA_END);
	CHECK_U64(result.tokens[6].line, 2);
	CHECK_U64(result.tokens[6].column, 35);
	CHECK_STR(result.tokens[6].spelling, "");

	/*
	 * 3. A directive of the name only has no tokens.
	 * Expected from [OMP52] 3.1: "#pragma omp" followed by a new-line is a directive
	 * with an empty specification; END sits where BEGIN does.
	 */
	config_init(&config, "#pragma omp\nx;\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp > x ;", 0, 0);
	CHECK_U64(result.tokens[1].line, 1);
	CHECK_U64(result.tokens[1].column, 1);

	/*
	 * 4. A directive continued by a backslash is one line.
	 * Expected from C17 5.1.1.2 translation phase 2 and [OMP52] 3.1: the continued
	 * line has five tokens, parallel num_threads ( 2 ), in one BEGIN and END.
	 */
	config_init(&config, "#pragma omp parallel \\\nnum_threads(2)\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp parallel num_threads ( 2 ) >", 0, 0);
	CHECK_U64(result.count, 7);

	/*
	 * 5. The _Pragma operator makes the same directive, at the operator's place.
	 * Expected from C17 6.10.9 and [OMP52] 3.1 (the _Pragma form): "int a; " is 7
	 * characters, so the operator is at line 1 column 8, where BEGIN is.
	 */
	config_init(&config, "int a; _Pragma(\"omp barrier\") x;\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "int a ; <omp barrier > x ;", 0, 0);
	CHECK_U64(result.tokens[3].kind, PP_TOKEN_PRAGMA_BEGIN);
	CHECK_U64(result.tokens[3].line, 1);
	CHECK_U64(result.tokens[3].column, 8);
	CHECK_U64(result.tokens[4].line, 1);
	CHECK_U64(result.tokens[4].column, 8);
	CHECK_U64(result.tokens[5].kind, PP_TOKEN_PRAGMA_END);

	/*
	 * 6. C90 has no _Pragma operator.
	 * Expected from C90 6.8 (the operator was added in C99 6.10.9): the name is an
	 * ordinary identifier, so every token passes unchanged.
	 */
	expect_standard_text(PP_STD_C89, 1, "_Pragma(\"omp barrier\") x;\n", "_Pragma ( \"omp barrier\" ) x ;", 0, 0);

	/*
	 * 7. A _Pragma made by a macro is carried out where the macro is used.
	 * Expected from C17 6.10.9 (the operator is processed when the macro is
	 * rescanned): the directive comes first, then the tokens after the macro.
	 */
	expect_standard_text(PP_STD_C17, 1, "#define P _Pragma(\"omp for\")\nP for (;;) ;\n", "<omp for > for ( ; ; ) ;", 0, 0);

	/*
	 * 8. A _Pragma in a macro argument is carried out after the replacement.
	 * Expected from C17 6.10.3.1 (arguments are replaced, then the result is
	 * rescanned) and 6.10.9: the argument is kept as it is until the rescan, which
	 * carries out the operator.
	 */
	expect_standard_text(PP_STD_C17, 1, "#define F(a) a\nF(_Pragma(\"omp barrier\")) y;\n", "<omp barrier > y ;", 0, 0);

	/*
	 * 9. A directive between a function-like macro's name and its "(" ends the search.
	 * Expected from gcc and clang, which take a directive line there as the end of
	 * the invocation: the name stays what it is and the order of the text is kept,
	 * and the directive's macros are expanded before the lines after it are read.
	 */
	expect_standard_text(PP_STD_C17, 1, "#define f(a) a+1\nf\n#pragma omp barrier\n(2);\n", "f <omp barrier > ( 2 ) ;", 0, 0);
	expect_standard_text(PP_STD_C17, 1, "#define N 4\n#define f(a) a\nf\n#pragma omp parallel num_threads(N)\n#undef N\n#define N 8\n(1);\n", "f <omp parallel num_threads ( 4 ) > ( 1 ) ;", 0, 0);

	/*
	 * 10. The same when no "(" follows.
	 * Expected from C17 6.10.3 paragraph 10: the name stays what it is and the
	 * order of the text is kept, name, directive, ";".
	 */
	expect_standard_text(PP_STD_C17, 1, "#define f(a) a\nf\n#pragma omp barrier\n;\n", "f <omp barrier > ;", 0, 0);

	/*
	 * 11. A _Pragma met while a directive is expanded is an error.
	 * Expected from [OMP52] 3.1 (a directive's tokens are those of the one line) and
	 * C17 6.10.9: one error, the operator and its operand are dropped, there is one
	 * BEGIN, and the 4 follows in place.
	 */
	config_init(&config, "#define NT _Pragma(\"omp barrier\") 4\n#pragma omp parallel num_threads(NT)\nx;\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp parallel num_threads ( 4 ) > x ;", 1, 0);
	CHECK(has_message(&result, "'_Pragma' cannot appear in a pragma directive"));

	/*
	 * 12. A macro argument list left open by the end of the line is an error at the line's end.
	 * Expected from C17 6.10.3 paragraph 11 and 6.10 paragraph 2 (a directive ends at
	 * its new-line): one error naming G, END before the next line's ")", the run
	 * goes on; the dropped G ( 1 leaves "parallel num_threads (".
	 */
	config_init(&config, "#define G(a) a\n#pragma omp parallel num_threads(G(1\n);\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp parallel num_threads ( > ) ;", 1, 0);
	CHECK(has_message(&result, "unterminated argument list invoking the macro \"G\""));

	/*
	 * 13. Loop pragmas pass as written.
	 * Expected from design rule: with loop_pragmas the names ivdep, vector, novector,
	 * simd, and GCC with ivdep, unroll or novector, pass unexpanded; the macros ivdep
	 * and N are not applied; GCC diagnostic is not one of them and is dropped.
	 */
	config_init(&config, "#define ivdep X\n#define N 4\n#pragma ivdep\n#pragma GCC unroll N\n#pragma GCC diagnostic push\n");
	config.loop_pragmas = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<ivdep > <GCC unroll N >", 0, 0);
	CHECK_U64(result.tokens[3].flags & PP_TOKEN_NO_EXPAND, PP_TOKEN_NO_EXPAND);
	CHECK_U64(result.tokens[4].flags & PP_TOKEN_NO_EXPAND, PP_TOKEN_NO_EXPAND);
	CHECK_U64(result.tokens[2].line, 4);
	CHECK_U64(result.tokens[2].column, 1);
	CHECK_U64(result.tokens[5].kind, PP_TOKEN_PRAGMA_END);
	config_init(&config, "#pragma vector always\n#pragma novector\n#pragma simd\n#pragma GCC novector\n#pragma GCC ivdep\n#pragma GCC other\n");
	config.loop_pragmas = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<vector always > <novector > <simd > <GCC novector > <GCC ivdep >", 0, 0);

	/*
	 * 14. Without loop_pragmas a loop pragma is dropped, and an omp line is not a loop pragma.
	 * Expected from the same rule: nothing passes, even with openmp.
	 */
	config_init(&config, "#pragma ivdep\n#pragma GCC unroll N\n#pragma GCC diagnostic push\n#pragma vector\n#pragma simd\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "", 0, 0);

	/*
	 * The options pragmas of GCC pass without loop_pragmas too, and are known.
	 * Expected from the same rule: the macro target is not applied, and only the
	 * dropped line "GCC targets" warns.
	 */
	config_init(&config, "#define target X\n#pragma GCC target(\"sse2\")\n#pragma GCC push_options\n_Pragma(\"GCC pop_options\")\n#pragma GCC reset_options\n#pragma GCC visibility push(hidden)\n#pragma GCC targets\n");
	config.warn_unknown_pragmas = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<GCC target ( \"sse2\" ) > <GCC push_options > <GCC pop_options > <GCC reset_options > <GCC visibility push ( hidden ) >", 0, 1);

	/*
	 * -E keeps the lines, and writes one for _Pragma, which the compiler reads again from its output.
	 * Expected from the rule that the text of -E compiles to the same code.
	 */
	config_init(&config, "#pragma GCC push_options\n#pragma GCC target(\"no-sse\")\nint x;\n_Pragma(\"GCC reset_options\")\n#pragma GCC pop_options\n#pragma GCC visibility push(hidden)\nint y;\n#pragma GCC visibility pop\n");
	run_write(&config, &result);
	expect_text(&result, "#pragma GCC push_options\n#pragma GCC target(\"no-sse\")\nint x;\n#pragma GCC reset_options\n#pragma GCC pop_options\n#pragma GCC visibility push(hidden)\nint y;\n#pragma GCC visibility pop\n", 0, 0);

	/*
	 * 15. With -Wunknown-pragmas each dropped line warns once.
	 * Expected from the same rule: foo, omp (openmp is off) and STDC FP_CONTRACT warn
	 * (3); once is understood and warns only because it is in the main file.
	 */
	config_init(&config, "#pragma foo\n#pragma omp parallel\n#pragma STDC FP_CONTRACT ON\n#pragma once\n");
	config.warn_unknown_pragmas = 1;
	run_tokens(&config, &result);
	expect_text(&result, "", 0, 4);
	CHECK(has_message(&result, "unknown pragma ignored"));
	CHECK(has_message(&result, "#pragma once in main file"));

	/*
	 * 16. Without the option nothing warns.
	 * Expected from the same rule: the option is off by default; only the
	 * main file's once warns, whatever the option.
	 */
	config_init(&config, "#pragma foo\n#pragma omp parallel\n#pragma STDC FP_CONTRACT ON\n#pragma once\n");
	run_tokens(&config, &result);
	expect_text(&result, "", 0, 1);

	/*
	 * 17. A pragma in a system header never warns; one in a user header does.
	 * Expected from the same rule: sys.h is found through the system directories, so
	 * its "#pragma foo" is silent; user.h is found through -I and warns once.
	 */
	system_dirs[0] = tree_system;
	include_dirs[0] = tree_user;
	config_init(&config, "#include <sys.h>\n");
	config.warn_unknown_pragmas = 1;
	config.system_dirs = system_dirs;
	config.system_count = 1;
	run_tokens(&config, &result);
	expect_text(&result, "SYSTOK", 0, 0);
	config_init(&config, "#include <user.h>\n");
	config.warn_unknown_pragmas = 1;
	config.include_dirs = include_dirs;
	config.include_count = 1;
	run_tokens(&config, &result);
	expect_text(&result, "USERTOK", 0, 1);

	/*
	 * 17b. The system header mark follows a pragma into the tokens.
	 * Expected from the same rule: a _Pragma made by a macro of a system header is
	 * silent in the user's text; an omp directive of a system header begins with a
	 * BEGIN marked as of a system header, and one in the user's text is not marked.
	 */
	config_init(&config, "#include <sysp.h>\nSYSP x;\n_Pragma(\"bar\")\n");
	config.openmp = 1;
	config.warn_unknown_pragmas = 1;
	config.system_dirs = system_dirs;
	config.system_count = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp barrier > x ;", 0, 1);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, PP_TOKEN_SYSTEM_HEADER);
	config_init(&config, "#pragma omp barrier\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp barrier >", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_SYSTEM_HEADER, 0);

	/*
	 * 18. A group that is skipped is not read.
	 * Expected from C17 6.10.1 paragraph 6 (directives in a skipped group are
	 * processed only to find the end of the group): one BEGIN.
	 */
	expect_standard_text(PP_STD_C17, 1, "#pragma omp parallel\n#if 0\n#pragma omp barrier\n#endif\n", "<omp parallel >", 0, 0);

	/*
	 * 19. A directive in an included header carries the header's depth.
	 * Expected from C17 6.10.2 and the token's depth being the include depth: BEGIN,
	 * barrier and END are at depth 1 and the header's own token follows.
	 */
	config_init(&config, "#include <omp.h>\nz;\n");
	config.openmp = 1;
	config.include_dirs = include_dirs;
	config.include_count = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp barrier > HDR z ;", 0, 0);
	CHECK_U64(result.tokens[0].depth, 1);
	CHECK_U64(result.tokens[1].depth, 1);
	CHECK_U64(result.tokens[2].depth, 1);
	CHECK_U64(result.tokens[4].depth, 0);

	/*
	 * 20. _OPENMP is 200505 in every standard.
	 * Expected from [OMP52] 3.2 (the macro is defined to the version of the supported
	 * API) and [OMP25] 2.2 (yyyymm 200505 for version 2.5).
	 */
	expect_standard_text(PP_STD_C89, 1, "_OPENMP\n", "200505", 0, 0);
	expect_standard_text(PP_STD_C99, 1, "_OPENMP\n", "200505", 0, 0);
	expect_standard_text(PP_STD_C17, 1, "_OPENMP\n", "200505", 0, 0);
	expect_standard_text(PP_STD_C23, 1, "_OPENMP\n", "200505", 0, 0);

	/*
	 * 21. Without openmp the name is not defined.
	 * Expected from [OMP52] 3.2: the macro is predefined only by an OpenMP compiler.
	 */
	expect_standard_text(PP_STD_C17, 0, "_OPENMP\n", "_OPENMP", 0, 0);

	/*
	 * 22. -U removes it after the predefinition.
	 * Expected from the order of the options: -D and -U apply after the predefined
	 * macros.
	 */
	options[0] = "-U_OPENMP";
	config_init(&config, "_OPENMP\n");
	config.openmp = 1;
	config.options = options;
	config.option_count = 1;
	run_tokens(&config, &result);
	expect_text(&result, "_OPENMP", 0, 0);

	/*
	 * 23. -E writes an omp directive with its expanded tokens, a _Pragma as a line.
	 * Expected by hand from the rules of begins_line: each BEGIN starts a line, the
	 * tokens stay on it with a space only where the source had one (or after the
	 * name), and the token after an END starts a line.
	 */
	config_init(&config, "#define N 4\n#pragma omp parallel num_threads(N)\na; _Pragma(\"omp barrier\") b;\n");
	config.openmp = 1;
	run_write(&config, &result);
	expect_text(&result, "#pragma omp parallel num_threads(4)\na;\n#pragma omp barrier\nb;\n", 0, 0);

	/*
	 * 24. Without openmp -E keeps the line as it was written.
	 * Expected from the rules of a kept line: no expansion, one space where the
	 * source had white space, and _Pragma as a "#pragma" line of its tokens.
	 */
	config.openmp = 0;
	run_write(&config, &result);
	expect_text(&result, "#pragma omp parallel num_threads(N)\na;\n#pragma omp barrier\nb;\n", 0, 0);

	/*
	 * 25. Loop pragmas in -E are kept lines, and do not warn.
	 * Expected from the same rules: a kept line each, whatever loop_pragmas and
	 * warn_unknown_pragmas say.
	 */
	config_init(&config, "#pragma ivdep\n#pragma GCC unroll 4\n#pragma foo\n");
	config.openmp = 1;
	config.loop_pragmas = 1;
	config.warn_unknown_pragmas = 1;
	run_write(&config, &result);
	expect_text(&result, "#pragma ivdep\n#pragma GCC unroll 4\n#pragma foo\n", 0, 0);

	/*
	 * 26. The -E text read again as preprocessed input gives the same tokens.
	 * Expected from [OMP52] 3.1 (the same directive) and the .i rule: kinds and
	 * spellings equal, for the inputs of cases 2, 5 and 9.
	 */
	check_round_trip("#define N 4\n#pragma omp parallel num_threads(N)\nx;\n");
	check_round_trip("_Pragma(\"omp barrier\") x;\n");
	check_round_trip("#define f(a) a+1\nf\n#pragma omp barrier\n(2);\n");

	/*
	 * 27. Preprocessed input is not macro-expanded.
	 * Expected from the .i rule: the directive's tokens come as written, N included
	 * although -DN=4 is given.
	 */
	options[0] = "-DN=4";
	config_init(&config, "#pragma omp parallel num_threads(N)\nx;\n");
	config.openmp = 1;
	config.preprocessed = 1;
	config.options = options;
	config.option_count = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp parallel num_threads ( N ) > x ;", 0, 0);

	/*
	 * 28. Random pragma-like lines end, and BEGIN and END pair up without nesting.
	 * Expected from the one-line rule: whatever the lines hold, the number of BEGIN
	 * equals that of END and none is inside another.
	 */
	test_pairs_never_nest();

	/*
	 * 29. A _Pragma operator cut short by a directive's end leaves the pair whole.
	 * Expected from the same rule: the operator is an error, and the END (or the next
	 * directive's BEGIN) it met is still delivered, so no BEGIN is left open.
	 */
	config_init(&config, "#pragma omp parallel _Pragma\nx;\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp parallel > x ;", 1, 0);
	config_init(&config, "_Pragma\n#pragma omp barrier\nx;\n");
	config.openmp = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<omp barrier > x ;", 1, 0);

	/*
	 * 30. A _Pragma whose text is a loop pragma and one that is unknown follow the same rules.
	 * Expected from the table: loop pragmas pass unexpanded, an unknown one warns once
	 * (not in a system header) and is dropped.
	 */
	config_init(&config, "#define N 4\n_Pragma(\"GCC unroll N\") _Pragma(\"foo\") _Pragma(\"once\") x;\n");
	config.loop_pragmas = 1;
	config.warn_unknown_pragmas = 1;
	run_tokens(&config, &result);
	expect_text(&result, "<GCC unroll N > x ;", 0, 2);
	CHECK_U64(result.tokens[2].flags & PP_TOKEN_NO_EXPAND, PP_TOKEN_NO_EXPAND);

	/*
	 * 31. A reader that keeps pragma lines gets a loop pragma as one token of its own.
	 * Expected from the rule that -E output is as before: the line "#pragma ivdep" is
	 * one token with the pragma flag, and an omp line is still BEGIN and END.
	 */
	config_init(&config, "#pragma ivdep\n#pragma omp barrier\n_Pragma(\"GCC unroll 4\")\n");
	config.openmp = 1;
	config.loop_pragmas = 1;
	config.keep_pragmas = 1;
	run_tokens(&config, &result);
	expect_text(&result, "#pragma ivdep <omp barrier > #pragma GCC unroll 4", 0, 0);
	CHECK_U64(result.tokens[0].flags & PP_TOKEN_PRAGMA, PP_TOKEN_PRAGMA);
	CHECK_U64(result.tokens[4].flags & PP_TOKEN_PRAGMA, PP_TOKEN_PRAGMA);

	/*
	 * 32. -E: a directive's first token is separated from its name; a continued line stays one line.
	 * Expected by hand from the rules of the written line: "#pragma omp" then a space
	 * before a first token that had none; the backslash line gives one output line.
	 */
	config_init(&config, "#pragma omp(1)\n#pragma omp parallel \\\nnum_threads(2)\n");
	config.openmp = 1;
	run_write(&config, &result);
	expect_text(&result, "#pragma omp (1)\n#pragma omp parallel num_threads(2)\n", 0, 0);

	/*
	 * 33. Every form of #pragma pack warns by default, one warning a line.
	 * Expected from the rule that packing is not carried out: six directive
	 * lines give six warnings and the token after them passes.
	 */
	config_init(&config, "#pragma pack(1)\n#pragma pack(push)\n#pragma pack(push, 4)\n#pragma pack(pop)\n#pragma pack()\n#pragma pack\nx\n");
	run_tokens(&config, &result);
	expect_text(&result, "x", 0, 6);
	CHECK(has_message(&result, "#pragma pack ignored: the layout of structures and unions is not packed"));

	/*
	 * 34. The same from the _Pragma operator, written in the text or in a macro.
	 * Expected from the rule that _Pragma is a #pragma line: one warning each.
	 */
	config_init(&config, "_Pragma(\"pack(1)\") x\n");
	run_tokens(&config, &result);
	expect_text(&result, "x", 0, 1);
	config_init(&config, "#define PACKED _Pragma(\"pack(push, 1)\")\nPACKED y\n");
	run_tokens(&config, &result);
	expect_text(&result, "y", 0, 1);

	/*
	 * 35. In a system header a pack line warns too.
	 * Expected from the same rule: the layout there changes as silently.
	 */
	config_init(&config, "#include <pack.h>\n");
	config.system_dirs = system_dirs;
	config.system_count = 1;
	run_tokens(&config, &result);
	expect_text(&result, "SYSPACK", 0, 1);

	/*
	 * 36. -Wno-pragmas stops the warning, and -Wunknown-pragmas still reports
	 * the line as before.
	 * Expected from the two options' rules: none; then the pack warning and
	 * the unknown one; then the unknown one alone.
	 */
	config_init(&config, "#pragma pack(1)\n_Pragma(\"pack()\") x\n");
	config.no_warn_pragmas = 1;
	run_tokens(&config, &result);
	expect_text(&result, "x", 0, 0);
	config_init(&config, "#pragma pack(1)\nx\n");
	config.warn_unknown_pragmas = 1;
	run_tokens(&config, &result);
	expect_text(&result, "x", 0, 2);
	CHECK(has_message(&result, "unknown pragma ignored"));
	config.no_warn_pragmas = 1;
	run_tokens(&config, &result);
	expect_text(&result, "x", 0, 1);
	CHECK(has_message(&result, "unknown pragma ignored"));

	/*
	 * 37. -E keeps the line for the compiler of its output, which warns then.
	 * Expected from the rule that -E lays nothing out: no warning.
	 */
	config_init(&config, "#pragma pack(1)\n_Pragma(\"pack\")\nint x;\n");
	run_write(&config, &result);
	expect_text(&result, "#pragma pack(1)\n#pragma pack\nint x;\n", 0, 0);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
