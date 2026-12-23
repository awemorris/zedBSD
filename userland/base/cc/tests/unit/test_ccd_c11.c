/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the c11 utility and of the order of the editions: its
 * defaults, the standards it accepts, its predefined macros and the C11
 * rules the front end applies ([C23] Annex M.4, [C17] Annex M.3).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
 *
 * Procedure referenced: [C23] Annex M.4 and [C17] Annex M.3 (the editions
 * and their __STDC_VERSION__ values 201112L for C11, 201710L for C17), [C17]
 * 6.10.8.2 (__STDC_UTF_16__ and __STDC_UTF_32__), 6.4.1 (_Alignof,
 * _Generic, _Static_assert and _Thread_local are keywords), 6.4.5 (a u
 * string literal has elements of the type char16_t, which is two bytes), 6.5.1.1
 * (a generic selection has the value of the association whose type is
 * compatible with the controlling expression), 6.7.10 (_Static_assert) and
 * 6.7.2.1 (anonymous structures and unions, which are part of C11).
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/* The longest path or command the tests build. */
#define PATH_MAX_TEST 2048

/* The most words a command line of the tests has. */
#define WORDS_MAX_TEST 32

/*
 * The directory made for this run alone.
 *
 * It is filled by work_setup before the first test and every file the tools
 * write goes into it; it is never emptied while the program runs.
 */
static char run_directory[PATH_MAX_TEST];

static void work_setup(void);
static void write_file_in_run(const char *name, const char *contents);
static int run_command(const char *command);
static int run_tool(const char *host_bin, const char *tool, const char *arguments);
static int run_file_has(const char *name, const char *text);
static const char *host_binaries(const char *test);
static int parse_text(struct ccd_options *options, enum ccd_utility utility, const char *program, const char *text, const char *message, int *saw_message);
static int expands_to(const char *host_bin, const char *tool, const char *arguments, const char *source, const char *expected);
static int program_name_in_message(enum ccd_utility utility, const char *expected);
static void check_predefines_in_process(enum pp_standard standard, const char *version, const char *utf16, const char *utf32);
static int open_lexer(struct fe_test_unit *unit, const char *source, enum fe_standard standard);
static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static void check_ordered_standard(enum fe_standard standard, const char *standard_name);
static void check_keywords(enum fe_standard standard, int is_keyword);

static void test_c11_defaults(void);
static void test_c11_standard_restriction(void);
static void test_c11_predefines(void);
static void test_c11_language(void);
static void test_c11_ansi_rejected(void);
static void test_ordered_standards(void);

/* Makes the directory this run works in (the process number and the time are in its name). */
static void
work_setup(void)
{
	char work_directory[PATH_MAX_TEST];
	const char *temporary;
	int status;

	/* A private directory under the temporary directory, made afresh. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	CHECK(strlen(temporary) + 64 < sizeof(work_directory));
	snprintf(work_directory, sizeof(work_directory), "%s/zcc-test-ccd-c11-XXXXXX", temporary);
	CHECK(mkdtemp(work_directory) != NULL);

	/* The directory of this run, which no earlier run has made. */
	snprintf(run_directory, sizeof(run_directory), "%s/run-%ld-%ld", work_directory, (long)getpid(), (long)time(NULL));
	status = mkdir(run_directory, 0777);
	CHECK_I64(status, 0);
}

/* Writes a file of the run's directory. */
static void
write_file_in_run(
	const char *name,
	const char *contents)
{
	char path[PATH_MAX_TEST];
	int error;

	/* The run's directory and the name. */
	CHECK(strlen(run_directory) + strlen(name) + 2 < sizeof(path));
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);
}

/* Runs a command with the shell; returns its exit status, or 128 and more for a signal. */
static int
run_command(
	const char *command)
{
	pid_t child;
	pid_t waited;
	int status;

	/* The child leaves no core file if a tool aborts. */
	child = fork();
	if (child < 0)
		return -1;
	if (child == 0) {
		check_child_no_core();
		execl("/bin/sh", "sh", "-c", command, (char *)NULL);
		_exit(127);
	}

	/* Waits for it. */
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return -1;
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return -1;
}

/* Runs `<host_bin>/<tool> <arguments>` in the run's directory with the output in out.txt and the messages in err.txt; returns the exit status. */
static int
run_tool(
	const char *host_bin,
	const char *tool,
	const char *arguments)
{
	char command[PATH_MAX_TEST];

	/* The directory is the run's, so the files the tool makes stay in it. */
	CHECK(strlen(run_directory) + strlen(host_bin) + strlen(tool) + strlen(arguments) + 100 < sizeof(command));
	snprintf(command, sizeof(command), "cd '%s' && '%s/%s' %s > out.txt 2> err.txt", run_directory, host_bin, tool, arguments);
	return run_command(command);
}

/* Tells whether a file of the run's directory holds text: 1 or 0. */
static int
run_file_has(
	const char *name,
	const char *text)
{
	struct zc_buf contents;
	char path[PATH_MAX_TEST];
	int error;
	int found;

	/* The tool wrote the file just before. */
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	zc_buf_init(&contents);
	error = zc_file_read(path, &contents);
	CHECK_I64(error, 0);
	zc_buf_putc(&contents, '\0');
	contents.length--;

	/* The text is somewhere in the file. */
	found = 0;
	if (strstr((const char *)contents.data, text) != NULL)
		found = 1;
	zc_buf_free(&contents);
	return found;
}

/* Returns the ZCC_HOST_BIN directory, or NULL (with a SKIP line for test) when the tools were not built. */
static const char *
host_binaries(
	const char *test)
{
	const char *host_bin;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP %s: ZCC_HOST_BIN is not set\n", test);
		return NULL;
	}
	return host_bin;
}

/*
 * Parses the words of text (separated by single spaces) as the command line
 * of utility; returns the status and sets *saw_message when the diagnostics
 * hold message.  The options must be freed by the caller.
 */
static int
parse_text(
	struct ccd_options *options,
	enum ccd_utility utility,
	const char *program,
	const char *text,
	const char *message,
	int *saw_message)
{
	static char buffer[1024];
	static char log_text[4096];
	char *words[WORDS_MAX_TEST];
	struct zc_diag diag;
	FILE *log;
	size_t length;
	int count;
	int status;
	char *cursor;

	/* Cuts a copy of the text at the spaces; the first word is the program's name. */
	CHECK(strlen(text) < sizeof(buffer));
	strcpy(buffer, text);
	count = 1;
	words[0] = (char *)program;
	cursor = buffer;
	while (*cursor != '\0') {
		CHECK(count < WORDS_MAX_TEST - 1);
		words[count] = cursor;
		count++;
		while (*cursor != '\0' && *cursor != ' ')
			cursor++;
		if (*cursor == ' ') {
			*cursor = '\0';
			cursor++;
		}
	}

	/* The word after the last one is NULL, as in a real argv. */
	words[count] = NULL;

	/* The diagnostics go to a file that is read back. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, program, log);
	ccd_options_init(options, utility, program);
	status = ccd_parse_options(options, count, words, &diag);

	/* Looks for the message in what was written. */
	fflush(log);
	rewind(log);
	length = fread(log_text, 1, sizeof(log_text) - 1, log);
	log_text[length] = '\0';
	*saw_message = 0;
	if (message != NULL && strstr(log_text, message) != NULL)
		*saw_message = 1;
	fclose(log);
	return status;
}

/* Runs `<tool> <arguments> -E s.c` on a source of one line; returns 1 when the output has the text expected. */
static int
expands_to(
	const char *host_bin,
	const char *tool,
	const char *arguments,
	const char *source,
	const char *expected)
{
	char command_arguments[PATH_MAX_TEST];
	int status;

	/* The source is one line; the output is the preprocessed text. */
	write_file_in_run("s.c", source);
	snprintf(command_arguments, sizeof(command_arguments), "--target x86_64 --sysroot /s -nostdinc %s -E s.c", arguments);
	status = run_tool(host_bin, tool, command_arguments);
	CHECK_I64(status, 0);
	return run_file_has("out.txt", expected);
}

/*
 * Runs ccd_main for utility with an empty program name and no operand in a
 * child process whose standard error goes to the run's err.txt; returns 1
 * when the message begins with the text expected (the name the driver gives
 * itself when the command line has none), else 0.
 */
static int
program_name_in_message(
	enum ccd_utility utility,
	const char *expected)
{
	char path[PATH_MAX_TEST];
	char *words[2];
	pid_t child;
	pid_t waited;
	int descriptor;
	int status;
	int exit_status;

	/* The child writes its messages to a file that is read back. */
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	child = fork();
	if (child < 0)
		return 0;
	if (child == 0) {
		check_child_no_core();
		descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (descriptor < 0)
			_exit(125);
		dup2(descriptor, 2);
		words[0] = (char *)"";
		words[1] = NULL;
		exit_status = ccd_main(1, words, utility);
		_exit(exit_status);
	}

	/* The command line has no operand, so the driver ends with a usage error. */
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return 0;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 2)
		return 0;

	/* The first message starts with the program's name. */
	return run_file_has("err.txt", expected);
}

/* Expands the three macros of the edition in the preprocessor itself and checks their spellings. */
static void
check_predefines_in_process(
	enum pp_standard standard,
	const char *version,
	const char *utf16,
	const char *utf32)
{
	static const char text[] = "__STDC_VERSION__ __STDC_UTF_16__ __STDC_UTF_32__\n";
	struct pp_options options;
	struct pp_state *pp;
	struct pp_token token;
	struct zc_diag diag;
	int status;

	/* Opens the text as the edition asked for. */
	zc_diag_init(&diag, "test", stderr);
	pp_options_init(&options, &zc_target_x86_64);
	options.standard = standard;
	options.no_standard_includes = 1;
	pp = pp_open_memory(&options, "v.c", text, sizeof(text) - 1, &diag);
	CHECK(pp != NULL);
	if (pp == NULL) {
		pp_options_free(&options);
		return;
	}

	/* The version is the number the edition is given, and the UTF macros follow it. */
	status = pp_next(pp, &token);
	CHECK_I64(status, 1);
	CHECK_STR(token.spelling, version);
	status = pp_next(pp, &token);
	CHECK_I64(status, 1);
	CHECK_STR(token.spelling, utf16);
	status = pp_next(pp, &token);
	CHECK_I64(status, 1);
	CHECK_STR(token.spelling, utf32);
	CHECK_U64(diag.error_count, 0);
	pp_close(pp);
	pp_options_free(&options);
}

/* Opens source for reading tokens under standard: 0, or -1. */
static int
open_lexer(
	struct fe_test_unit *unit,
	const char *source,
	enum fe_standard standard)
{
	int status;

	/* Opens the preprocessor and the lexer over the text. */
	status = fe_test_lexer_open(unit, "x86_64", source);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* Makes both the preprocessor and the front end follow the standard. */
	use_standard(unit, standard);
	return 0;
}

/*
 * Makes the preprocessor and the front end of a unit follow standard.
 *
 * The test library opens every unit as C90, so the keyword table is built
 * again after the options change.
 */
static void
use_standard(
	struct fe_test_unit *unit,
	enum fe_standard standard)
{
	/* The preprocessor reads its options when it scans, so changing them before the first token is enough. */
	unit->options.standard = standard;
	unit->pp_options.standard = PP_STD_C89;
	if (standard == FE_STD_C99)
		unit->pp_options.standard = PP_STD_C99;
	if (standard == FE_STD_C11)
		unit->pp_options.standard = PP_STD_C11;
	if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	if (standard == FE_STD_C23)
		unit->pp_options.standard = PP_STD_C23;

	/* The keyword table depends on the standard. */
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
}

/* Checks the defaults of the c11 utility. */
static void
test_c11_defaults(void)
{
	struct ccd_options options;

	/* The defaults come from the utility alone: C11, a dynamic link, not pedantic, -O1. */
	ccd_options_init(&options, CCD_UTILITY_C11, "c11");
	CHECK_I64(options.utility, CCD_UTILITY_C11);
	CHECK_I64(options.standard, PP_STD_C11);
	CHECK_I64(options.pedantic, 0);
	CHECK_I64(options.mode, CCD_MODE_LINK);
	CHECK_I64(options.link_kind, CCD_LINK_DYNAMIC);
	CHECK_I64(options.link_kind_given, 0);
	CHECK_I64(options.optimize, 1);
	ccd_options_free(&options);

	/* The utility of C23 starts in its own language, and the others keep theirs. */
	ccd_options_init(&options, CCD_UTILITY_C23, "c23");
	CHECK_I64(options.standard, PP_STD_C23);
	ccd_options_free(&options);
	ccd_options_init(&options, CCD_UTILITY_C17, "c17");
	CHECK_I64(options.standard, PP_STD_C17);
	ccd_options_free(&options);
	ccd_options_init(&options, CCD_UTILITY_C99, "c99");
	CHECK_I64(options.standard, PP_STD_C99);
	ccd_options_free(&options);
	ccd_options_init(&options, CCD_UTILITY_CC, "cc");
	CHECK_I64(options.standard, PP_STD_C17);
	ccd_options_free(&options);

	/* A command line that gives no name to go by is reported under the utility's own name. */
	CHECK_I64(program_name_in_message(CCD_UTILITY_C11, "c11: "), 1);
	CHECK_I64(program_name_in_message(CCD_UTILITY_C23, "c23: "), 1);
	CHECK_I64(program_name_in_message(CCD_UTILITY_C17, "c17: "), 1);
	CHECK_I64(program_name_in_message(CCD_UTILITY_C99, "c99: "), 1);
	CHECK_I64(program_name_in_message(CCD_UTILITY_C89, "c89: "), 1);
	CHECK_I64(program_name_in_message(CCD_UTILITY_CC, "cc: "), 1);

	/* The editions are in order, so that a rule that holds from one edition on is a >= test. */
	CHECK(PP_STD_C89 < PP_STD_C99);
	CHECK(PP_STD_C99 < PP_STD_C11);
	CHECK(PP_STD_C11 < PP_STD_C17);
	CHECK(PP_STD_C17 < PP_STD_C23);
	CHECK(FE_STD_C89 < FE_STD_C99);
	CHECK(FE_STD_C99 < FE_STD_C11);
	CHECK(FE_STD_C11 < FE_STD_C17);
	CHECK(FE_STD_C17 < FE_STD_C23);
}

/* Checks the -std values c11, cc and c17 accept. */
static void
test_c11_standard_restriction(void)
{
	static const char *const accepted[] = { "-std=c11", "-std=c1x", "-std=iso9899:2011" };
	static const char *const refused[] = {
		"-std=c17", "-std=c18", "-std=iso9899:2017", "-std=iso9899:2018",
		"-std=c99", "-std=iso9899:1999",
		"-std=c89", "-std=c90", "-std=iso9899:1990",
		"-std=c23", "-std=c2x", "-std=iso9899:2024"
	};
	static const char *const c23_accepted[] = { "-std=c23", "-std=c2x", "-std=iso9899:2024" };
	static const char *const c23_refused[] = { "-std=c11", "-std=c17", "-std=iso9899:2018", "-std=c99", "-std=c89" };
	static const char *const editions[][2] = {
		{ "c99", "199901L" }, { "iso9899:1999", "199901L" },
		{ "c11", "201112L" }, { "c1x", "201112L" }, { "iso9899:2011", "201112L" },
		{ "c17", "201710L" }, { "c18", "201710L" }, { "iso9899:2017", "201710L" }, { "iso9899:2018", "201710L" },
		{ "c23", "202311L" }, { "c2x", "202311L" }, { "iso9899:2024", "202311L" }
	};
	struct ccd_options options;
	const char *host_bin;
	char text[PATH_MAX_TEST];
	char arguments[PATH_MAX_TEST];
	size_t index;
	int saw;
	int status;

	/* The three names of C11 are taken by c11 and leave the standard C11. */
	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++) {
		snprintf(text, sizeof(text), "%s a.c", accepted[index]);
		status = parse_text(&options, CCD_UTILITY_C11, "c11", text, "not accepted", &saw);
		CHECK_I64(status, 0);
		CHECK_I64(saw, 0);
		CHECK_I64(options.standard, PP_STD_C11);
		ccd_options_free(&options);
	}

	/* Every name of another edition is a usage error that says so, and the standard stays C11. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		snprintf(text, sizeof(text), "%s a.c", refused[index]);
		status = parse_text(&options, CCD_UTILITY_C11, "c11", text, "is not accepted by c11: only c11, c1x and iso9899:2011 are", &saw);
		CHECK_I64(status, -1);
		CHECK_I64(saw, 1);
		CHECK_I64(options.standard, PP_STD_C11);
		ccd_options_free(&options);
	}

	/* A dialect of another compiler is not known at all. */
	status = parse_text(&options, CCD_UTILITY_C11, "c11", "-std=gnu11 a.c", "unknown language standard", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);

	/* cc takes the names of C11, C17 (the name of the 2018 publication too) and C23 and leaves each standard. */
	status = parse_text(&options, CCD_UTILITY_CC, "cc", "-std=c11 a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.standard, PP_STD_C11);
	ccd_options_free(&options);
	status = parse_text(&options, CCD_UTILITY_CC, "cc", "-std=c1x a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.standard, PP_STD_C11);
	ccd_options_free(&options);
	status = parse_text(&options, CCD_UTILITY_CC, "cc", "-std=iso9899:2011 a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.standard, PP_STD_C11);
	ccd_options_free(&options);
	status = parse_text(&options, CCD_UTILITY_CC, "cc", "-std=iso9899:2018 a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.standard, PP_STD_C17);
	ccd_options_free(&options);
	status = parse_text(&options, CCD_UTILITY_CC, "cc", "-std=c2x a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.standard, PP_STD_C23);
	ccd_options_free(&options);
	status = parse_text(&options, CCD_UTILITY_CC, "cc", "-std=iso9899:2024 a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.standard, PP_STD_C23);
	ccd_options_free(&options);

	/* c17 takes the name of the 2018 publication and refuses C11. */
	status = parse_text(&options, CCD_UTILITY_C17, "c17", "-std=iso9899:2018 a.c", "not accepted", &saw);
	CHECK_I64(status, 0);
	CHECK_I64(saw, 0);
	CHECK_I64(options.standard, PP_STD_C17);
	ccd_options_free(&options);
	status = parse_text(&options, CCD_UTILITY_C17, "c17", "-std=c11 a.c", "is not accepted by c17: only c17, c18, iso9899:2017 and iso9899:2018 are", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);

	/* The utility of C23 takes the three names of C23 and refuses every other edition. */
	for (index = 0; index < sizeof(c23_accepted) / sizeof(c23_accepted[0]); index++) {
		snprintf(text, sizeof(text), "%s a.c", c23_accepted[index]);
		status = parse_text(&options, CCD_UTILITY_C23, "c23", text, "not accepted", &saw);
		CHECK_I64(status, 0);
		CHECK_I64(saw, 0);
		CHECK_I64(options.standard, PP_STD_C23);
		ccd_options_free(&options);
	}
	for (index = 0; index < sizeof(c23_refused) / sizeof(c23_refused[0]); index++) {
		snprintf(text, sizeof(text), "%s a.c", c23_refused[index]);
		status = parse_text(&options, CCD_UTILITY_C23, "c23", text, "is not accepted by c23: only c23, c2x and iso9899:2024 are", &saw);
		CHECK_I64(status, -1);
		CHECK_I64(saw, 1);
		CHECK_I64(options.standard, PP_STD_C23);
		ccd_options_free(&options);
	}

	/* The program ends with status 2 for the usage errors and 0 after the accepted names. */
	host_bin = host_binaries("test_c11_standard_restriction");
	if (host_bin == NULL)
		return;
	write_file_in_run("r.c", "int r;\n");
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot /s -c %s r.c", refused[index]);
		status = run_tool(host_bin, "c11", arguments);
		CHECK_I64(status, 2);
	}
	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++) {
		snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot /s -c %s r.c", accepted[index]);
		status = run_tool(host_bin, "c11", arguments);
		CHECK_I64(status, 0);
	}

	/* c17 takes the name of the 2018 publication. */
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c -std=iso9899:2018 r.c");
	CHECK_I64(status, 0);

	/* The driver translates C23 now that the front end does. */
	status = run_tool(host_bin, "cc", "--target x86_64 --sysroot /s -c -std=c23 r.c");
	CHECK_I64(status, 0);

	/* The preprocessor program follows every name after C90, as gcc and clang do: __STDC_VERSION__ is the edition's. */
	write_file_in_run("v.c", "__STDC_VERSION__\n");
	for (index = 0; index < sizeof(editions) / sizeof(editions[0]); index++) {
		snprintf(arguments, sizeof(arguments), "-nostdinc -P -std=%s v.c", editions[index][0]);
		status = run_tool(host_bin, "cpp", arguments);
		CHECK_I64(status, 0);
		CHECK_I64(run_file_has("out.txt", editions[index][1]), 1);
	}

	/* A name the preprocessor does not know is a usage error. */
	status = run_tool(host_bin, "cpp", "-nostdinc -std=c-unknown v.c");
	CHECK_I64(status, 2);
	CHECK_I64(run_file_has("err.txt", "unknown standard 'c-unknown'"), 1);
}

/* Checks the predefined macros of c11 and cc -std=c11. */
static void
test_c11_predefines(void)
{
	const char *host_bin;
	const char *all_four;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_c11_predefines");
	if (host_bin == NULL)
		return;

	/* One line with the four macros, in the order the expectations are written. */
	all_four = "__STDC_VERSION__ __STRICT_ANSI__ __STDC_UTF_16__ __STDC_UTF_32__\n";

	/* [C23] Annex M.4: the edition of C11 is 201112L, and the strict mode and the two UTF macros are defined. */
	CHECK_I64(expands_to(host_bin, "c11", "", all_four, "\n201112L 1 1 1\n"), 1);
	CHECK_I64(expands_to(host_bin, "c11", "-std=c11", all_four, "\n201112L 1 1 1\n"), 1);
	CHECK_I64(expands_to(host_bin, "c11", "-std=c1x", all_four, "\n201112L 1 1 1\n"), 1);
	CHECK_I64(expands_to(host_bin, "c11", "-std=iso9899:2011", all_four, "\n201112L 1 1 1\n"), 1);

	/* cc with a name of C11 gives the same macros. */
	CHECK_I64(expands_to(host_bin, "cc", "-std=c11", all_four, "\n201112L 1 1 1\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=c1x", all_four, "\n201112L 1 1 1\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=iso9899:2011", all_four, "\n201112L 1 1 1\n"), 1);

	/* [C17] Annex M.3: C17 is 201710L, and both of its names say so (the regression of the neighbour). */
	CHECK_I64(expands_to(host_bin, "cc", "-std=c17", all_four, "\n201710L 1 1 1\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=iso9899:2018", all_four, "\n201710L 1 1 1\n"), 1);
	CHECK_I64(expands_to(host_bin, "c17", "", all_four, "\n201710L 1 1 1\n"), 1);

	/* C99 has no UTF macro: the names stay as they are written. */
	CHECK_I64(expands_to(host_bin, "cc", "-std=c99", all_four, "\n199901L 1 __STDC_UTF_16__ __STDC_UTF_32__\n"), 1);

	/* C90 has no version and is strict; cc without an option is C17 and not strict. */
	CHECK_I64(expands_to(host_bin, "cc", "-std=c89", all_four, "\n__STDC_VERSION__ 1 __STDC_UTF_16__ __STDC_UTF_32__\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "", all_four, "\n201710L __STRICT_ANSI__ 1 1\n"), 1);
}

/* Checks a C11 source compiled by c11 and refused by c99. */
static void
test_c11_language(void)
{
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_c11_language");
	if (host_bin == NULL)
		return;

	/* _Static_assert, _Generic, _Alignof and a u8 string literal are the language of C11. */
	write_file_in_run("l.c",
	    "_Static_assert(sizeof(int) == 4, \"int is four bytes\");\n"
	    "int pick(int x)\n"
	    "{\n"
	    "\treturn _Generic(x, int: 1, long: 2, default: 0) + (int)_Alignof(double);\n"
	    "}\n"
	    "const char *text(void)\n"
	    "{\n"
	    "\treturn u8\"x\";\n"
	    "}\n");
	status = run_tool(host_bin, "c11", "--target x86_64 --sysroot /s -c l.c");
	CHECK_I64(status, 0);
	status = run_tool(host_bin, "cc", "--target x86_64 --sysroot /s -c -std=c11 l.c");
	CHECK_I64(status, 0);

	/* C99 reads the same source as errors: _Alignof and u8 are not in its language. */
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -c l.c");
	CHECK_I64(status, 1);

	/* The front end follows the edition asked for: -pedantic names it in the warning about a construct no edition has. */
	write_file_in_run("e.c", "/* nothing */\n");
	status = run_tool(host_bin, "c11", "--target x86_64 --sysroot /s -pedantic -c e.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("err.txt", "ISO C11 does not support an empty translation unit"), 1);
	status = run_tool(host_bin, "cc", "--target x86_64 --sysroot /s -std=c1x -pedantic -c e.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("err.txt", "ISO C11 does not support an empty translation unit"), 1);
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -pedantic -c e.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("err.txt", "ISO C17 does not support an empty translation unit"), 1);
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -pedantic -c e.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("err.txt", "ISO C99 does not support an empty translation unit"), 1);

	/* The u8 prefix alone is enough: in C99 it is the name u8 followed by a string. */
	write_file_in_run("u.c", "const char *text(void)\n{\n\treturn u8\"x\";\n}\n");
	status = run_tool(host_bin, "c11", "--target x86_64 --sysroot /s -c u.c");
	CHECK_I64(status, 0);
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -c u.c");
	CHECK_I64(status, 1);
}

/* Checks that c11 refuses -ansi. */
static void
test_c11_ansi_rejected(void)
{
	struct ccd_options options;
	const char *host_bin;
	int saw;
	int status;

	/* -ansi selects C90, which c11 does not translate: a usage error that says so. */
	status = parse_text(&options, CCD_UTILITY_C11, "c11", "-ansi a.c", "-ansi is not accepted by c11", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);

	/* c17 and c23 refuse it in the same way. */
	status = parse_text(&options, CCD_UTILITY_C17, "c17", "-ansi a.c", "-ansi is not accepted by c17: it selects C90", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);
	status = parse_text(&options, CCD_UTILITY_C23, "c23", "-ansi a.c", "-ansi is not accepted by c23: it selects C90", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);

	/* The place of the option does not matter. */
	status = parse_text(&options, CCD_UTILITY_C11, "c11", "-c a.c -ansi", "-ansi is not accepted by c11", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);

	/* cc still takes it and selects C90. */
	status = parse_text(&options, CCD_UTILITY_CC, "cc", "-std=c11 -ansi a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.standard, PP_STD_C89);
	ccd_options_free(&options);

	/* The program ends with status 2 for -ansi and 0 for the standard of its own name. */
	host_bin = host_binaries("test_c11_ansi_rejected");
	if (host_bin == NULL)
		return;
	write_file_in_run("ok.c", "int ok(void)\n{\n\treturn 1;\n}\n");
	status = run_tool(host_bin, "c11", "--target x86_64 --sysroot /s -ansi -c ok.c");
	CHECK_I64(status, 2);
	status = run_tool(host_bin, "c11", "--target x86_64 --sysroot /s -std=c11 -c ok.c");
	CHECK_I64(status, 0);
}

/* Checks that the five keywords C11 added are keywords from C11 on (is_keyword 1) or plain names before it (0). */
static void
check_keywords(
	enum fe_standard standard,
	int is_keyword)
{
	static const struct {
		const char *spelling;
		enum fe_keyword keyword;
	} words[] = {
		{ "_Alignas", FE_KW_ALIGNAS },
		{ "_Alignof", FE_KW_ALIGNOF },
		{ "_Atomic", FE_KW_ATOMIC },
		{ "_Noreturn", FE_KW_NORETURN },
		{ "_Thread_local", FE_KW_THREAD_LOCAL }
	};
	struct fe_test_unit unit;
	const struct fe_token *current;
	size_t index;
	int status;

	/* Reads each word as the first token of its own text. */
	for (index = 0; index < sizeof(words) / sizeof(words[0]); index++) {
		status = open_lexer(&unit, words[index].spelling, standard);
		if (status != 0)
			continue;
		current = fe_peek(&unit.ctx.lexer, 0);
		if (is_keyword != 0) {
			CHECK_U64(current->kind, FE_T_KEYWORD);
			CHECK_U64(current->keyword, words[index].keyword);
		} else {
			CHECK_U64(current->kind, FE_T_IDENT);
		}
		fe_test_close(&unit);
	}
}

/* Checks the three C11 rules of the front end under one standard that is C11 or later. */
static void
check_ordered_standard(
	enum fe_standard standard,
	const char *standard_name)
{
	static const unsigned char utf16_a[] = { 0x61, 0x00, 0x00, 0x00 };
	struct fe_test_unit unit;
	struct fe_token token;
	const struct fe_token *current;
	struct zc_loc loc;
	char message[64];
	int status;

	/* A u string literal has elements of char16_t, which is an unsigned short of two bytes: "a" and the terminator. */
	status = open_lexer(&unit, "u\"a\"", standard);
	if (status == 0) {
		current = fe_peek(&unit.ctx.lexer, 0);
		token = *current;
		CHECK_U64(token.kind, FE_T_STRING);
		CHECK_U64(token.char_kind, FE_CHAR_UTF16);
		CHECK_U64(token.element_size, 2);
		CHECK_U64(token.element_count, 2);
		if (token.element_count == 2)
			CHECK_MEM(token.bytes, utf16_a, sizeof(utf16_a));
		CHECK_U64(fe_test_error_count(&unit), 0);
		fe_test_close(&unit);
	}

	/* _Thread_local is a keyword. */
	status = open_lexer(&unit, "_Thread_local", standard);
	if (status == 0) {
		current = fe_peek(&unit.ctx.lexer, 0);
		token = *current;
		CHECK_U64(token.kind, FE_T_KEYWORD);
		CHECK_U64(token.keyword, FE_KW_THREAD_LOCAL);
		fe_test_close(&unit);
	}

	/* An anonymous member is in the language of C11, so -pedantic has nothing to say about it. */
	status = fe_test_open(&unit, "x86_64", "int x;\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC);
	CHECK_I64(status, 0);
	if (status == 0) {
		unit.options.standard = standard;
		memset(&loc, 0, sizeof(loc));
		fe_extension(&unit.ctx, &loc, 0, FE_EXT_ANON_MEMBER, "anonymous members");
		CHECK_U64(unit.diag.warning_count, 0);
		CHECK_U64(unit.diag.error_count, 0);

		/* A construct that is no edition's language still gets a warning, and the message names the edition. */
		fe_extension(&unit.ctx, &loc, 0, FE_EXT_EMPTY_TU, "an empty translation unit");
		CHECK_U64(unit.diag.warning_count, 1);
		snprintf(message, sizeof(message), "%s does not support an empty translation unit", standard_name);
		CHECK_I64(fe_test_diag_contains(&unit, message), 1);
		fe_test_close(&unit);
	}
}

/* Checks that C11 and C23 follow the C17 rules of the front end. */
static void
test_ordered_standards(void)
{
	struct fe_test_unit unit;
	struct zc_loc loc;
	int status;

	/* C11 and C23 read the rules of C17. */
	check_ordered_standard(FE_STD_C11, "ISO C11");
	check_ordered_standard(FE_STD_C17, "ISO C17");
	check_ordered_standard(FE_STD_C23, "ISO C23");

	/* The five keywords of C11 are keywords from C11 on, and in C99 they are only names. */
	check_keywords(FE_STD_C11, 1);
	check_keywords(FE_STD_C17, 1);
	check_keywords(FE_STD_C23, 1);
	check_keywords(FE_STD_C99, 0);

	/* The version macro and the UTF macros of each edition, read from the preprocessor itself. */
	check_predefines_in_process(PP_STD_C99, "199901L", "__STDC_UTF_16__", "__STDC_UTF_32__");
	check_predefines_in_process(PP_STD_C11, "201112L", "1", "1");
	check_predefines_in_process(PP_STD_C17, "201710L", "1", "1");
	check_predefines_in_process(PP_STD_C23, "202311L", "1", "1");

	/* In C99 an anonymous member is still an extension: one warning, with the name of the edition. */
	status = fe_test_open(&unit, "x86_64", "int x;\n", FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC);
	CHECK_I64(status, 0);
	if (status == 0) {
		unit.options.standard = FE_STD_C99;
		memset(&loc, 0, sizeof(loc));
		fe_extension(&unit.ctx, &loc, 0, FE_EXT_ANON_MEMBER, "anonymous members");
		CHECK_U64(unit.diag.warning_count, 1);
		CHECK_I64(fe_test_diag_contains(&unit, "ISO C99 does not support anonymous members"), 1);
		fe_test_close(&unit);
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* The directory the tools' files go into. */
	work_setup();

	/* Runs the tests in the order they are written. */
	test_c11_defaults();
	test_c11_standard_restriction();
	test_c11_predefines();
	test_c11_language();
	test_c11_ansi_rejected();
	test_ordered_standards();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ccd_c11");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
