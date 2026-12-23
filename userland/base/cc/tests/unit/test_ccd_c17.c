/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the c17 utility against the POSIX.1-2024 c17 page: its
 * defaults, options, library names, exit status and the handling of an
 * operand that fails ([POSIX] c17).
 *
 * Procedure referenced: the expected values come from the c17 utility
 * page of POSIX (the options -B, -c, -D, -E, -G, -g, -I, -L, -l, -O, -o, -R,
 * -s and -U, the operands, the exit status and the consequences of
 * errors), [C17] 6.10.8.1 (__STDC_VERSION__ is 201710L), 6.4.1 (_Alignof
 * and _Generic are keywords), 6.5.1.1 (a generic selection has the value
 * of the association whose type is compatible with the controlling
 * expression) and 6.5.3.4 (_Alignof of double is 8 on the targets).
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"

/* The longest path or command the tests build. */
#define PATH_MAX_TEST 2048

/* The most words a command line of the tests has. */
#define WORDS_MAX_TEST 32

/* The directory made for this run alone. */
static char run_directory[PATH_MAX_TEST];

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
	snprintf(work_directory, sizeof(work_directory), "%s/zcc-test-ccd-c17-XXXXXX", temporary);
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

/* Tells whether a file of the run's directory exists: 1 or 0. */
static int
file_exists_in_run(
	const char *name)
{
	char path[PATH_MAX_TEST];
	struct stat information;
	int status;

	/* stat succeeds for a name that exists. */
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	status = stat(path, &information);
	if (status == 0)
		return 1;
	return 0;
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

/* Reads a file of the run's directory into text, NUL terminated; an unreadable file gives an empty text. */
static void
read_text_in_run(
	const char *name,
	struct zc_buf *text)
{
	char path[PATH_MAX_TEST];
	int error;

	/* The tool wrote it just before. */
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	zc_buf_init(text);
	error = zc_file_read(path, text);
	CHECK_I64(error, 0);
	zc_buf_putc(text, '\0');
	text->length--;
}

/* Tells whether a file of the run's directory holds text: 1 or 0. */
static int
run_file_has(
	const char *name,
	const char *text)
{
	struct zc_buf contents;
	int found;

	/* The text is somewhere in the file. */
	read_text_in_run(name, &contents);
	found = 0;
	if (strstr((const char *)contents.data, text) != NULL)
		found = 1;
	zc_buf_free(&contents);
	return found;
}

/* Counts the lines of a file of the run's directory that hold text. */
static int
run_file_count(
	const char *name,
	const char *text)
{
	struct zc_buf contents;
	const char *cursor;
	int count;

	/* Counts each place the text is found. */
	read_text_in_run(name, &contents);
	count = 0;
	cursor = strstr((const char *)contents.data, text);
	while (cursor != NULL) {
		count++;
		cursor = strstr(cursor + strlen(text), text);
	}
	zc_buf_free(&contents);
	return count;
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
 * Parses the words of text (separated by single spaces) as a c17 command
 * line; returns the status and sets *saw_message when the diagnostics hold
 * message.  The words live in a static buffer, so the options must be
 * freed before the next call.
 */
static int
parse_text(
	struct ccd_options *options,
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
	words[0] = (char *)"c17";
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
	zc_diag_init(&diag, "c17", log);
	ccd_options_init(options, CCD_UTILITY_C17, "c17");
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

/* Checks c17 defaults: [POSIX] c17 compiles C17, links a dynamic program, and [C17] 6.10.8.1 gives it __STDC_VERSION__ 201710L. */
static void
test_c17_defaults(void)
{
	struct ccd_options options;
	const char *host_bin;

	/* The defaults come from the utility alone. */
	ccd_options_init(&options, CCD_UTILITY_C17, "c17");
	CHECK_I64(options.utility, CCD_UTILITY_C17);
	CHECK_I64(options.standard, PP_STD_C17);
	CHECK_I64(options.pedantic, 0);
	CHECK_I64(options.mode, CCD_MODE_LINK);
	CHECK_I64(options.link_kind, CCD_LINK_DYNAMIC);
	CHECK_I64(options.link_kind_given, 0);
	CHECK_I64(options.optimize, 1);
	CHECK_I64(options.shared_code, 0);
	ccd_options_free(&options);

	/* The other utilities keep their own standard. */
	ccd_options_init(&options, CCD_UTILITY_CC, "cc");
	CHECK_I64(options.standard, PP_STD_C17);
	ccd_options_free(&options);
	ccd_options_init(&options, CCD_UTILITY_C99, "c99");
	CHECK_I64(options.standard, PP_STD_C99);
	ccd_options_free(&options);

	/* Without the tools there is nothing more to run. */
	host_bin = host_binaries("test_c17_defaults");
	if (host_bin == NULL)
		return;

	/* The utility, and cc with any name of C17, define the version and the strict macro that the C library header reads. */
	CHECK_I64(expands_to(host_bin, "c17", "", "__STRICT_ANSI__ __STDC_VERSION__\n", "\n1 201710L\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=c17", "__STRICT_ANSI__ __STDC_VERSION__\n", "\n1 201710L\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=c18", "__STRICT_ANSI__ __STDC_VERSION__\n", "\n1 201710L\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=iso9899:2017", "__STRICT_ANSI__ __STDC_VERSION__\n", "\n1 201710L\n"), 1);

	/* A C source is not an assembler source. */
	CHECK_I64(expands_to(host_bin, "c17", "", "__ASSEMBLER__\n", "\n__ASSEMBLER__\n"), 1);

	/* An assembler source says so, a C source does not. */
	CHECK_I64(expands_to(host_bin, "c17", "-x assembler-with-cpp", "__ASSEMBLER__\n", "\n1\n"), 1);

	/* cc with -std=c89 is C90 in the strict mode (no version macro); without -std= cc is C17 and not strict, as the cc of other compilers. */
	CHECK_I64(expands_to(host_bin, "cc", "-std=c89", "__STRICT_ANSI__ __STDC_VERSION__\n", "\n1 __STDC_VERSION__\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "", "__STRICT_ANSI__ __STDC_VERSION__\n", "\n__STRICT_ANSI__ 201710L\n"), 1);
}

/* Checks c17 standard restriction: -std= names C17 only (its four names), and a usage error ends the command with status 2; -ansi is C90 and is refused likewise. */
static void
test_c17_standard_restriction(void)
{
	static const char *const accepted[] = { "-std=c17", "-std=c18", "-std=iso9899:2017", "-std=iso9899:2018" };
	static const char *const refused[] = { "-std=c99", "-std=iso9899:1999", "-std=c89", "-std=c90", "-std=iso9899:1990", "-std=c11", "-std=c1x", "-std=iso9899:2011", "-std=c23", "-std=c2x", "-std=iso9899:2024", "-ansi" };
	static const char *const unknown[] = { "-std=gnu11", "-std=gnu17", "-std=gnu2x" };
	struct ccd_options options;
	const char *host_bin;
	char text[PATH_MAX_TEST];
	char arguments[PATH_MAX_TEST];
	size_t index;
	int saw;
	int status;

	/* The names of C17 are taken, and leave the standard C17. */
	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++) {
		snprintf(text, sizeof(text), "%s a.c", accepted[index]);
		status = parse_text(&options, text, "not accepted", &saw);
		CHECK_I64(status, 0);
		CHECK_I64(saw, 0);
		CHECK_I64(options.standard, PP_STD_C17);
		ccd_options_free(&options);
	}

	/* Every name of another revision is a usage error that says so, and the standard stays C17. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		snprintf(text, sizeof(text), "%s a.c", refused[index]);
		status = parse_text(&options, text, "is not accepted by c17", &saw);
		CHECK_I64(status, -1);
		CHECK_I64(saw, 1);
		CHECK_I64(options.standard, PP_STD_C17);
		ccd_options_free(&options);
	}

	/* A name the utility has no revision for is a usage error with its own message. */
	for (index = 0; index < sizeof(unknown) / sizeof(unknown[0]); index++) {
		snprintf(text, sizeof(text), "%s a.c", unknown[index]);
		status = parse_text(&options, text, "unknown language standard", &saw);
		CHECK_I64(status, -1);
		CHECK_I64(saw, 1);
		ccd_options_free(&options);
	}

	/* The program ends with status 2 for the usage errors and 0 after the accepted names. */
	host_bin = host_binaries("test_c17_standard_restriction");
	if (host_bin == NULL)
		return;
	write_file_in_run("r.c", "int r;\n");
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot /s -c %s r.c", refused[index]);
		status = run_tool(host_bin, "c17", arguments);
		CHECK_I64(status, 2);
	}
	for (index = 0; index < sizeof(unknown) / sizeof(unknown[0]); index++) {
		snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot /s -c %s r.c", unknown[index]);
		status = run_tool(host_bin, "c17", arguments);
		CHECK_I64(status, 2);
	}
	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++) {
		snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot /s -c %s r.c", accepted[index]);
		status = run_tool(host_bin, "c17", arguments);
		CHECK_I64(status, 0);
	}
}

/* Checks the -B, -G and -R options of c17 and the link kind and the run path they set. */
static void
check_link_options(void)
{
	struct ccd_options options;
	const struct ccd_operand *operand;
	const char *const *directory;
	int saw;
	int status;

	/* -B static and -B dynamic choose the link; the last one wins. */
	status = parse_text(&options, "-B static a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.link_kind, CCD_LINK_STATIC);
	CHECK_I64(options.link_kind_given, 1);
	ccd_options_free(&options);
	status = parse_text(&options, "-B dynamic a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.link_kind, CCD_LINK_DYNAMIC);
	CHECK_I64(options.link_kind_given, 1);
	ccd_options_free(&options);
	status = parse_text(&options, "-B static -B dynamic a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.link_kind, CCD_LINK_DYNAMIC);
	ccd_options_free(&options);
	status = parse_text(&options, "-B dynamic -B static a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.link_kind, CCD_LINK_STATIC);
	ccd_options_free(&options);

	/* The argument may be the last word of the line. */
	status = parse_text(&options, "a.c -B static", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.link_kind, CCD_LINK_STATIC);
	ccd_options_free(&options);

	/* Any other argument of -B, or none, is a usage error. */
	status = parse_text(&options, "-B x a.c", "-B takes dynamic or static", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	CHECK_I64(options.link_kind, CCD_LINK_DYNAMIC);
	ccd_options_free(&options);
	status = parse_text(&options, "a.c -B", "option -B needs an argument", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);

	/* A word that only starts with -B is not one of the two; it goes on to the linker as it is, and nothing is refused. */
	status = parse_text(&options, "-Bsymbolic a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.link_kind_given, 0);
	CHECK_I64(options.operands.count, 2);
	if (options.operands.count == 2) {
		operand = zc_vec_at(&options.operands, 0);
		CHECK_I64(operand->kind, CCD_OPERAND_LINKER_ARGUMENT);
		CHECK_STR(operand->text, "-Bsymbolic");
	}
	ccd_options_free(&options);

	/* -G makes a shared object, and its code may be used in one. */
	status = parse_text(&options, "-G -o l.so a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.link_kind, CCD_LINK_SHARED);
	CHECK_I64(options.shared_code, 1);
	CHECK_I64(options.link_kind_given, 1);
	ccd_options_free(&options);
	status = parse_text(&options, "-G -fno-pic -o l.so a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.shared_code, 1);
	ccd_options_free(&options);

	/* -R keeps its directories in order, in either spelling. */
	status = parse_text(&options, "-R /a a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.runpath_dirs.count, 1);
	if (options.runpath_dirs.count == 1) {
		directory = zc_vec_at(&options.runpath_dirs, 0);
		CHECK_STR(*directory, "/a");
	}
	ccd_options_free(&options);
	status = parse_text(&options, "-R/a -R /b a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.runpath_dirs.count, 2);
	if (options.runpath_dirs.count == 2) {
		directory = zc_vec_at(&options.runpath_dirs, 0);
		CHECK_STR(*directory, "/a");
		directory = zc_vec_at(&options.runpath_dirs, 1);
		CHECK_STR(*directory, "/b");
	}
	ccd_options_free(&options);

	/* A directory with ':' or '$' cannot be in the run path list: a usage error, and nothing is kept. */
	status = parse_text(&options, "-R /a:/b a.c", "must not contain", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	CHECK_I64(options.runpath_dirs.count, 0);
	ccd_options_free(&options);
	status = parse_text(&options, "-R /a$ORIGIN a.c", "must not contain", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	CHECK_I64(options.runpath_dirs.count, 0);
	ccd_options_free(&options);
	status = parse_text(&options, "a.c -R", "needs an argument", &saw);
	CHECK_I64(status, -1);
	ccd_options_free(&options);
}

/* Checks that -l with an empty name is one usage error (a word cannot be empty in the text parse_text cuts). */
static void
check_empty_library(void)
{
	struct ccd_options options;
	struct zc_diag diag;
	char *words[5];
	FILE *log;
	int status;

	/* The command line is `c17 -l "" a.c`. */
	words[0] = (char *)"c17";
	words[1] = (char *)"-l";
	words[2] = (char *)"";
	words[3] = (char *)"a.c";
	words[4] = NULL;
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "c17", log);
	ccd_options_init(&options, CCD_UTILITY_C17, "c17");
	status = ccd_parse_options(&options, 4, words, &diag);
	CHECK_I64(status, -1);
	CHECK_I64(diag.error_count, 1);
	ccd_options_free(&options);
	fclose(log);
}

/* Checks the -O, -s, -g, -D and -U, -I, -L, -l, -o, -c and -E options of c17. */
static void
check_common_options(void)
{
	struct ccd_options options;
	const struct pp_define *define;
	const struct ccd_operand *operand;
	int saw;
	int status;

	/* -O 0 and -O0 do not optimize; every other level, and -O alone, is -O1; the separate level is not an operand. */
	status = parse_text(&options, "-O 0 a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.optimize, 0);
	CHECK_I64(options.operands.count, 1);
	ccd_options_free(&options);
	status = parse_text(&options, "-O0 a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.optimize, 0);
	ccd_options_free(&options);
	status = parse_text(&options, "-O 1 a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.optimize, 1);
	CHECK_I64(options.operands.count, 1);
	ccd_options_free(&options);
	status = parse_text(&options, "-O2 a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.optimize, 1);
	ccd_options_free(&options);
	status = parse_text(&options, "-O0 -O a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.optimize, 1);
	CHECK_I64(options.operands.count, 1);
	ccd_options_free(&options);
	status = parse_text(&options, "-O 0 -O 3 a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.optimize, 1);
	ccd_options_free(&options);

	/* -O is the last word, or is followed by a level that is the last word, or by a one-letter word that is no level (an operand). */
	status = parse_text(&options, "a.c -O", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.optimize, 1);
	CHECK_I64(options.operands.count, 1);
	ccd_options_free(&options);
	status = parse_text(&options, "a.c -O 0", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.optimize, 0);
	CHECK_I64(options.operands.count, 1);
	ccd_options_free(&options);
	status = parse_text(&options, "-O x a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.optimize, 1);
	CHECK_I64(options.operands.count, 2);
	ccd_options_free(&options);

	/* -D N and -D N=v, in either spelling, and -U N are kept in order for the preprocessor (-D without a value defines 1 there). */
	status = parse_text(&options, "-D N -DM=2 -U K a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.defines.count, 3);
	if (options.defines.count == 3) {
		define = zc_vec_at(&options.defines, 0);
		CHECK_I64(define->undefine, 0);
		CHECK_STR(define->text, "N");
		define = zc_vec_at(&options.defines, 1);
		CHECK_I64(define->undefine, 0);
		CHECK_STR(define->text, "M=2");
		define = zc_vec_at(&options.defines, 2);
		CHECK_I64(define->undefine, 1);
		CHECK_STR(define->text, "K");
	}
	ccd_options_free(&options);

	/* -s and -g: -s strips, -g keeps symbols, and -s wins when both are given. */
	status = parse_text(&options, "-g a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.debug, 1);
	CHECK_I64(options.strip, 0);
	ccd_options_free(&options);
	status = parse_text(&options, "-s -g a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.debug, 1);
	CHECK_I64(options.strip, 1);
	ccd_options_free(&options);

	/* -c and -E choose the mode, -o the output, and the operands are kept in order with -l in its place. */
	status = parse_text(&options, "-c -o x.o a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.mode, CCD_MODE_COMPILE);
	CHECK_STR(options.output, "x.o");
	ccd_options_free(&options);
	status = parse_text(&options, "-E a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.mode, CCD_MODE_PREPROCESS);
	ccd_options_free(&options);
	status = parse_text(&options, "-I inc -Iinc2 -L lib -Llib2 a.c -l m b.c -lc", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.include_dirs.count, 2);
	CHECK_I64(options.library_dirs.count, 2);
	CHECK_I64(options.operands.count, 4);
	if (options.operands.count == 4) {
		operand = zc_vec_at(&options.operands, 0);
		CHECK_I64(operand->kind, CCD_OPERAND_FILE);
		operand = zc_vec_at(&options.operands, 1);
		CHECK_I64(operand->kind, CCD_OPERAND_LIBRARY);
		CHECK_STR(operand->text, "m");
		operand = zc_vec_at(&options.operands, 2);
		CHECK_I64(operand->kind, CCD_OPERAND_FILE);
		CHECK_STR(operand->text, "b.c");
		operand = zc_vec_at(&options.operands, 3);
		CHECK_I64(operand->kind, CCD_OPERAND_LIBRARY);
		CHECK_STR(operand->text, "c");
	}
	ccd_options_free(&options);

	/* The traditional options of cc are taken as well: nothing in the page forbids them. */
	status = parse_text(&options, "-S -static -nostdinc -Wall -pedantic -v a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_I64(options.mode, CCD_MODE_ASSEMBLY);
	CHECK_I64(options.link_kind, CCD_LINK_STATIC);
	CHECK_I64(options.no_standard_includes, 1);
	CHECK_I64(options.warn_all, 1);
	CHECK_I64(options.pedantic, 1);
	CHECK_I64(options.verbose, 1);
	CHECK_I64(options.standard, PP_STD_C17);
	ccd_options_free(&options);

	/* The words of the dependency options and the linker's own words are kept. */
	status = parse_text(&options, "-MD -MF dep.d -MT tgt -Xlinker --gc-sections a.c", NULL, &saw);
	CHECK_I64(status, 0);
	CHECK_STR(options.dependency_file, "dep.d");
	CHECK_STR(options.dependency_target, "tgt");
	CHECK_I64(options.operands.count, 2);
	if (options.operands.count == 2) {
		operand = zc_vec_at(&options.operands, 0);
		CHECK_I64(operand->kind, CCD_OPERAND_LINKER_ARGUMENT);
		CHECK_STR(operand->text, "--gc-sections");
	}
	ccd_options_free(&options);

	/* An empty library name is a usage error. */
	check_empty_library();

	/* An option nobody knows is a usage error. */
	status = parse_text(&options, "-bogus a.c", "unknown option", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);
}

/* Checks the macros the options define through the program: -D N is N defined as 1, and -U wins over -D in either order. */
static void
check_define_options(void)
{
	const char *host_bin;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_c17_options");
	if (host_bin == NULL)
		return;

	/* -D N is as if N was defined as 1; -D N=v gives v. */
	CHECK_I64(expands_to(host_bin, "c17", "-D N", "N\n", "\n1\n"), 1);
	CHECK_I64(expands_to(host_bin, "c17", "-DN", "N\n", "\n1\n"), 1);
	CHECK_I64(expands_to(host_bin, "c17", "-D N=7", "N\n", "\n7\n"), 1);
	CHECK_I64(expands_to(host_bin, "c17", "-D N=7 -D N=8", "N\n", "\n8\n"), 1);

	/* -U removes the definition, whichever came first on the command line. */
	CHECK_I64(expands_to(host_bin, "c17", "-D N -U N", "N\n", "\nN\n"), 1);
	CHECK_I64(expands_to(host_bin, "c17", "-U N -D N", "N\n", "\nN\n"), 1);
	CHECK_I64(expands_to(host_bin, "c17", "-D N=3 -U N -D N=4", "N\n", "\nN\n"), 1);

	/* -U also removes what the utility defines itself. */
	CHECK_I64(expands_to(host_bin, "c17", "-U __STRICT_ANSI__", "__STRICT_ANSI__ __STDC_VERSION__\n", "\n__STRICT_ANSI__ 201710L\n"), 1);
	CHECK_I64(expands_to(host_bin, "c17", "-D __STRICT_ANSI__=7", "__STRICT_ANSI__ __STDC_VERSION__\n", "\n7 201710L\n"), 1);
}

/* Checks c17 options: the options of the page and those of the traditional cc. */
static void
test_c17_options(void)
{
	/* The link options, the common options and the macros they define. */
	check_link_options();
	check_common_options();
	check_define_options();
}

/* Checks c17 library names: -l c m pthread rt xnet are satisfied by the C library, l and y are not. */
static void
test_c17_library_names(void)
{
	static const char *const satisfied[] = { "c", "m", "pthread", "rt", "xnet" };
	static const char *const absent[] = { "l", "y", "trace" };
	struct ccd_options options;
	char arguments[PATH_MAX_TEST];
	char sysroot[PATH_MAX_TEST];
	const char *environment;
	const char *host_bin;
	size_t length;
	size_t index;
	char *path;
	int error;
	int status;

	/* The search itself, with a sysroot that holds nothing: the standard names are found without a file, the others are not. */
	ccd_options_init(&options, CCD_UTILITY_C17, "c17");
	options.sysroot = "/zcc-test-no-such-sysroot";
	for (index = 0; index < sizeof(satisfied) / sizeof(satisfied[0]); index++) {
		path = NULL;
		error = ccd_find_library(&options, satisfied[index], 1, &path);
		CHECK_I64(error, 0);
		free(path);
	}
	for (index = 0; index < sizeof(absent) / sizeof(absent[0]); index++) {
		path = NULL;
		error = ccd_find_library(&options, absent[index], 1, &path);
		CHECK_I64(error, ENOENT);
		free(path);
	}
	ccd_options_free(&options);

	/* The whole link needs the target's start files and C library. */
	host_bin = host_binaries("test_c17_library_names");
	if (host_bin == NULL)
		return;
	environment = getenv("ZCC_SYSROOT");
	if (environment == NULL || environment[0] == '\0') {
		printf("SKIP test_c17_library_names: no sysroot (set ZCC_SYSROOT to its usr/lib)\n");
		return;
	}
	length = strlen(environment);
	if (length <= 8 || strcmp(environment + length - 8, "/usr/lib") != 0 || length - 8 >= sizeof(sysroot)) {
		printf("SKIP test_c17_library_names: ZCC_SYSROOT does not end in /usr/lib\n");
		return;
	}
	memcpy(sysroot, environment, length - 8);
	sysroot[length - 8] = '\0';

	/* A program linked with every standard name succeeds. */
	write_file_in_run("l.c", "int main(void)\n{\n\treturn 0;\n}\n");
	snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot '%s' -o l1 l.c -lm -lpthread -lrt -lxnet -lc", sysroot);
	status = run_tool(host_bin, "c17", arguments);
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("l1"), 1);

	/* l and y (lex and yacc's libraries) are not provided: the link fails with the name in the message and no output. */
	snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot '%s' -o l2 l.c -ll", sysroot);
	status = run_tool(host_bin, "c17", arguments);
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("l2"), 0);
	CHECK_I64(run_file_has("err.txt", "cannot find -ll"), 1);
	CHECK_I64(run_file_count("err.txt", "error:"), 1);
	snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot '%s' -o l3 l.c -ly", sysroot);
	status = run_tool(host_bin, "c17", arguments);
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("l3"), 0);
	CHECK_I64(run_file_has("err.txt", "cannot find -ly"), 1);
}

/* Checks c17 exit status: 0 for a command that succeeds, 1 for an error in the sources, 2 for a usage error. */
static void
test_c17_exit_status(void)
{
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_c17_exit_status");
	if (host_bin == NULL)
		return;

	/* A correct source is compiled: status 0 and the object. */
	write_file_in_run("ok.c", "int ok(void)\n{\n\treturn 1;\n}\n");
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c ok.c");
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("ok.o"), 1);

	/* -o names the object of a single operand under -c, and the object is not also made under the operand's own name. */
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c -o named.o ok.c");
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("named.o"), 1);
	write_file_in_run("single.c", "int single(void)\n{\n\treturn 3;\n}\n");
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c -o only.o single.c");
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("only.o"), 1);
	CHECK_I64(file_exists_in_run("single.o"), 0);

	/* A syntax error is status 1, says where, and leaves no object. */
	write_file_in_run("bad.c", "int f(void) { return ; }\nint g(void) { return 1 +; }\n");
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c bad.c");
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("bad.o"), 0);
	CHECK_I64(run_file_has("err.txt", "bad.c:2:"), 1);

	/* A file that cannot be read is an error of the command too. */
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c missing.c");
	CHECK_I64(status, 1);

	/* -v alone has nothing to compile: it names the utility and the target, and ends with status 0. */
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -v");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("err.txt", "c17"), 1);
	CHECK_I64(run_file_has("err.txt", "x86_64"), 1);

	/* An unknown option and a command with no operand are usage errors; --version succeeds. */
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c -bogus ok.c");
	CHECK_I64(status, 2);
	status = run_tool(host_bin, "c17", "--version");
	CHECK_I64(status, 0);
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c");
	CHECK_I64(status, 2);
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c -R /a:/b ok.c");
	CHECK_I64(status, 2);
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -B x ok.c");
	CHECK_I64(status, 2);
}

/* Checks c17 operand error continues: an operand that fails does not stop the others, and nothing is linked after it. */
static void
test_c17_operand_error_continues(void)
{
	const char *host_bin;
	const char *environment;
	char arguments[PATH_MAX_TEST];
	char sysroot[PATH_MAX_TEST];
	size_t length;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_c17_operand_error_continues");
	if (host_bin == NULL)
		return;
	write_file_in_run("good.c", "int good(void)\n{\n\treturn 1;\n}\n");
	write_file_in_run("bad.c", "int bad(void)\n{\n\treturn 1 +;\n}\n");
	write_file_in_run("later.c", "int later(void)\n{\n\treturn 2;\n}\n");

	/* Without -c the objects are only in memory: the failed operand means status 1, no link (no message about the start files) and neither an output nor an object. */
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -o out good.c bad.c");
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("out"), 0);
	CHECK_I64(file_exists_in_run("a.out"), 0);
	CHECK_I64(file_exists_in_run("good.o"), 0);
	CHECK_I64(file_exists_in_run("bad.o"), 0);
	CHECK_I64(run_file_count("err.txt", "error:"), 1);
	CHECK_I64(run_file_has("err.txt", "bad.c:3:"), 1);

	/* With -c every operand that is correct gets its object, before or after the one that fails. */
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c good.c bad.c later.c");
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("good.o"), 1);
	CHECK_I64(file_exists_in_run("bad.o"), 0);
	CHECK_I64(file_exists_in_run("later.o"), 1);
	CHECK_I64(run_file_count("err.txt", "error:"), 1);

	/* Where the target's files exist, a correct program with a failing operand still makes no output file. */
	environment = getenv("ZCC_SYSROOT");
	if (environment == NULL || environment[0] == '\0') {
		printf("SKIP test_c17_operand_error_continues: no sysroot (set ZCC_SYSROOT to its usr/lib)\n");
		return;
	}
	length = strlen(environment);
	if (length <= 8 || strcmp(environment + length - 8, "/usr/lib") != 0 || length - 8 >= sizeof(sysroot)) {
		printf("SKIP test_c17_operand_error_continues: ZCC_SYSROOT does not end in /usr/lib\n");
		return;
	}
	memcpy(sysroot, environment, length - 8);
	sysroot[length - 8] = '\0';
	write_file_in_run("main.c", "int main(void)\n{\n\treturn 0;\n}\n");
	snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot '%s' -o linked main.c bad.c", sysroot);
	status = run_tool(host_bin, "c17", arguments);
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("linked"), 0);
	snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot '%s' -o linked main.c", sysroot);
	status = run_tool(host_bin, "c17", arguments);
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("linked"), 1);
}

/* Checks c17 program: [C17] 6.4.1 _Generic and _Alignof are accepted and their values are right. */
static void
test_c17_program(void)
{
	char path[PATH_MAX_TEST];
	struct zc_buf bytes;
	struct zc_obj obj;
	struct zc_diag diag;
	const char *host_bin;
	uint32_t symbol;
	int status;
	int error;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_c17_program");
	if (host_bin == NULL)
		return;

	/* [C17] 6.5.1.1 the association of int is chosen (1), and 6.5.3.4 _Alignof(double) is 8: the function returns 9. */
	write_file_in_run("g.c", "int kind(int x)\n{\n\treturn _Generic(x, int: 1, long: 2, default: 0) + (int)_Alignof(double);\n}\n");
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -c g.c");
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("g.o"), 1);

	/* The object defines the global function kind. */
	snprintf(path, sizeof(path), "%s/g.o", run_directory);
	zc_buf_init(&bytes);
	error = zc_file_read(path, &bytes);
	CHECK_I64(error, 0);
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(bytes.data, bytes.length, "g.o", &zc_target_x86_64, &obj, &diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		symbol = zc_obj_find_symbol(&obj, "kind");
		CHECK(symbol != ZC_OBJ_NONE);
		if (symbol != ZC_OBJ_NONE) {
			CHECK_I64(zc_obj_symbol_at(&obj, symbol)->binding, ZC_STB_GLOBAL);
			CHECK_I64(zc_obj_symbol_at(&obj, symbol)->type, ZC_STT_FUNC);
		}
	}
	zc_obj_free(&obj);
	zc_buf_free(&bytes);

	/* The value is in the assembly: 1 from the association of int plus 8, not the default's 0. */
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -S g.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("g.s", "$9,"), 1);

	/* C99 has no _Alignof: the same source is an error there. */
	write_file_in_run("h.c", "int kind(int x)\n{\n\treturn _Generic(x, int: 1, long: 2, default: 0) + (int)_Alignof(double);\n}\n");
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -c h.c");
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("h.o"), 0);
}

/* Checks c17 on a .i operand: [POSIX] c17 treats it as preprocessed, so -D and the built-in macros are not applied to it again. */
static void
test_c17_preprocessed_operand(void)
{
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_c17_preprocessed_operand");
	if (host_bin == NULL)
		return;

	/* -D FOO="1 1" would make "int 1 1 = 3;" if FOO were expanded in t.i. */
	write_file_in_run("t.i", "int FOO = 3;\n");
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -nostdinc -D 'FOO=1 1' -c t.i");
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("t.o"), 1);

	/* -E on a .i writes the text as it is: __LINE__ is not replaced. */
	write_file_in_run("u.i", "int x = __LINE__;\n");
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -nostdinc -E u.i");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("out.txt", "int x = __LINE__;"), 1);

	/* A .c file with the same text is expanded. */
	write_file_in_run("v.c", "int x = __LINE__;\n");
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -nostdinc -E v.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("out.txt", "int x = 1;"), 1);
}

/* Checks c17 -E: [POSIX] c17 STDOUT has a line "# %d \"%s\"" for each included file, also for a header with no token. */
static void
test_c17_include_marker(void)
{
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_c17_include_marker");
	if (host_bin == NULL)
		return;

	/* A header of declarations and a header of only a #define. */
	write_file_in_run("h.h", "int h;\n");
	write_file_in_run("e.h", "#define E 1\n");
	write_file_in_run("m.c", "#include \"h.h\"\n#include \"e.h\"\nint m;\n");
	status = run_tool(host_bin, "c17", "--target x86_64 --sysroot /s -nostdinc -E m.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("out.txt", "\n# 1 \"h.h\"\n"), 1);
	CHECK_I64(run_file_has("out.txt", "\n# 1 \"e.h\"\n"), 1);
	CHECK_I64(run_file_has("out.txt", "\n# 3 \"m.c\" 2\n"), 1);
}

/* Checks the strict mode: __STRICT_ANSI__ is defined by the ISO names only; cc alone and the GNU dialects of cc leave it a plain name, and the last of -std= and -ansi decides. */
static void
test_strict_ansi_modes(void)
{
	static const char *const source = "__STRICT_ANSI__ __STDC_VERSION__\n";
	static const char *const libc_source = "#include <limits.h>\n#include <stdint.h>\nLLONG_MAX BOOL_WIDTH INT8_WIDTH\n";
	static const char *const gnu89_names[] = { "-std=gnu89", "-std=gnu90" };
	static const char *const gnu11_names[] = { "-std=gnu11", "-std=gnu1x" };
	static const char *const gnu17_names[] = { "-std=gnu17", "-std=gnu18" };
	static const char *const gnu23_names[] = { "-std=gnu23", "-std=gnu2x" };
	static const char *const iso89_names[] = { "-std=c89", "-std=c90", "-std=iso9899:1990", "-ansi" };
	const char *host_bin;
	char *libc_directory;
	char *include_directory;
	char *directory;
	char arguments[PATH_MAX_TEST];
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_strict_ansi_modes");
	if (host_bin == NULL)
		return;

	/* cc alone is C17 and not strict; the GNU dialects have the language of the ISO name and are not strict. */
	CHECK_I64(expands_to(host_bin, "cc", "", source, "\n__STRICT_ANSI__ 201710L\n"), 1);
	for (index = 0; index < ZC_COUNTOF(gnu89_names); index++)
		CHECK_I64(expands_to(host_bin, "cc", gnu89_names[index], source, "\n__STRICT_ANSI__ __STDC_VERSION__\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=gnu99", source, "\n__STRICT_ANSI__ 199901L\n"), 1);
	for (index = 0; index < ZC_COUNTOF(gnu11_names); index++)
		CHECK_I64(expands_to(host_bin, "cc", gnu11_names[index], source, "\n__STRICT_ANSI__ 201112L\n"), 1);
	for (index = 0; index < ZC_COUNTOF(gnu17_names); index++)
		CHECK_I64(expands_to(host_bin, "cc", gnu17_names[index], source, "\n__STRICT_ANSI__ 201710L\n"), 1);
	for (index = 0; index < ZC_COUNTOF(gnu23_names); index++)
		CHECK_I64(expands_to(host_bin, "cc", gnu23_names[index], source, "\n__STRICT_ANSI__ 202311L\n"), 1);

	/* C90 is strict however it is asked for. */
	for (index = 0; index < ZC_COUNTOF(iso89_names); index++)
		CHECK_I64(expands_to(host_bin, "cc", iso89_names[index], source, "\n1 __STDC_VERSION__\n"), 1);
	CHECK_I64(expands_to(host_bin, "c89", "", source, "\n1 __STDC_VERSION__\n"), 1);

	/* The last of -std= and -ansi decides. */
	CHECK_I64(expands_to(host_bin, "cc", "-std=c17 -std=gnu17", source, "\n__STRICT_ANSI__ 201710L\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=gnu17 -std=c17", source, "\n1 201710L\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=gnu17 -ansi", source, "\n1 __STDC_VERSION__\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-ansi -std=gnu99", source, "\n__STRICT_ANSI__ 199901L\n"), 1);

	/* A -D and a -U of the command line come after the mode. */
	CHECK_I64(expands_to(host_bin, "cc", "-D__STRICT_ANSI__", source, "\n1 201710L\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=c89 -U__STRICT_ANSI__", source, "\n__STRICT_ANSI__ __STDC_VERSION__\n"), 1);

	/* The utilities are ISO C and do not know the GNU dialects. */
	write_file_in_run("r.c", "int r;\n");
	status = run_tool(host_bin, "c89", "--target x86_64 --sysroot /s -c -std=gnu89 r.c");
	CHECK_I64(status, 2);

	/*
	 * The names the C library of the tree shows: LLONG_MAX and the widths of C23 depend on the mode.
	 * A name the mode does not show is text of s.c, so a line marker divides it from the macro of the system header.
	 */
	libc_directory = NULL;
	include_directory = NULL;
	directory = zc_path_dirname(__FILE__);
	libc_directory = zc_path_join(directory, "../../../../../include/libc");
	include_directory = zc_path_join(directory, "../../../../../include");
	free(directory);
	snprintf(arguments, sizeof(arguments), "-isystem '%s' -isystem '%s'", libc_directory, include_directory);
	CHECK(strlen(arguments) + 64 < sizeof(arguments));
	{
		static const struct {
			const char *tool;
			const char *mode;
			const char *expected;
		} cases[] = {
			{ "cc", "", "\n9223372036854775807LL 1 8\n" },
			{ "cc", "-std=gnu17", "\n9223372036854775807LL 1 8\n" },
			{ "cc", "-std=gnu89", "\n9223372036854775807LL 1 8\n" },
			{ "cc", "-std=c17", "\n9223372036854775807LL\n# 3 \"s.c\"\nBOOL_WIDTH INT8_WIDTH\n" },
			{ "c17", "", "\n9223372036854775807LL\n# 3 \"s.c\"\nBOOL_WIDTH INT8_WIDTH\n" },
			{ "cc", "-std=c89", "\nLLONG_MAX BOOL_WIDTH INT8_WIDTH\n" },
			{ "c89", "", "\nLLONG_MAX BOOL_WIDTH INT8_WIDTH\n" },
			{ "cc", "-std=c89 -D_POSIX_C_SOURCE=200809L", "\n9223372036854775807LL\n# 3 \"s.c\"\nBOOL_WIDTH INT8_WIDTH\n" }
		};
		char full[PATH_MAX_TEST];

		for (index = 0; index < ZC_COUNTOF(cases); index++) {
			snprintf(full, sizeof(full), "%s %s", arguments, cases[index].mode);
			CHECK_I64(expands_to(host_bin, cases[index].tool, full, libc_source, cases[index].expected), 1);
		}
	}
	free(libc_directory);
	free(include_directory);
}

/* Checks that ccrun, the interpreter, defines __STRICT_ANSI__ as the driver does: with any -std= and not without. */
static void
test_ccrun_strict_ansi(void)
{
	const char *host_bin;
	char path[PATH_MAX_TEST];
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_ccrun_strict_ansi");
	if (host_bin == NULL)
		return;
	snprintf(path, sizeof(path), "%s/ccrun", host_bin);
	status = access(path, X_OK);
	if (status != 0) {
		printf("  test_ccrun_strict_ansi: ccrun is not built (run-host.sh builds it)\n");
		CHECK(status == 0);
		return;
	}

	/* The program's status tells which mode it was compiled in. */
	write_file_in_run("k.c", "int main(void)\n{\n#ifdef __STRICT_ANSI__\n\treturn 7;\n#else\n\treturn 3;\n#endif\n}\n");
	status = run_tool(host_bin, "ccrun", "-std=c89 k.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("out.txt", "ccrun: exit 7"), 1);
	status = run_tool(host_bin, "ccrun", "-std=c17 k.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("out.txt", "ccrun: exit 7"), 1);
	status = run_tool(host_bin, "ccrun", "k.c");
	CHECK_I64(status, 0);
	CHECK_I64(run_file_has("out.txt", "ccrun: exit 3"), 1);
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
	test_c17_defaults();
	test_strict_ansi_modes();
	test_ccrun_strict_ansi();
	test_c17_standard_restriction();
	test_c17_options();
	test_c17_library_names();
	test_c17_exit_status();
	test_c17_operand_error_continues();
	test_c17_program();
	test_c17_preprocessed_operand();
	test_c17_include_marker();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ccd_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
