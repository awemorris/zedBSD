/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the c99 utility: its defaults, the standards it
 * accepts, its predefined macros and its library names ([POSIX7] c99).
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

/* The stages' own functions are tested where they are static (the preprocessing of a C17 source goes through here: the driver refuses C17 before its translation exists). */
#include "driver/ccd_run.c"

/* The longest path or command the tests build. */
#define PATH_MAX_TEST 2048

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
	snprintf(work_directory, sizeof(work_directory), "%s/zcc-test-ccd-c99-XXXXXX", temporary);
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

/* Tells whether an object of the run's directory names a symbol, defined or not: 1 or 0, or -1 when it cannot be read. */
static int
object_has_symbol_in_run(
	const char *name,
	const char *symbol)
{
	char path[PATH_MAX_TEST];
	struct zc_buf bytes;
	struct zc_obj obj;
	struct zc_diag diag;
	int status;
	int found;

	/* Reads the object. */
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	zc_buf_init(&bytes);
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	status = zc_file_read(path, &bytes);
	if (status == 0)
		status = zc_elf_read(bytes.data, bytes.length, name, &zc_target_x86_64, &obj, &diag);

	if (status != 0) {
		zc_obj_free(&obj);
		zc_buf_free(&bytes);
		return -1;
	}

	/* Looks the name up in its symbol table. */
	found = 0;
	if (zc_obj_find_symbol(&obj, symbol) != ZC_OBJ_NONE)
		found = 1;

	zc_obj_free(&obj);
	zc_buf_free(&bytes);
	return found;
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

/* Checks that two files of the run's directory hold the same text, which is not empty. */
static void
check_same_text_in_run(
	const char *left_name,
	const char *right_name)
{
	struct zc_buf left;
	struct zc_buf right;

	/* Compares the two texts as strings. */
	read_text_in_run(left_name, &left);
	read_text_in_run(right_name, &right);
	CHECK(left.length != 0);
	CHECK_STR((const char *)left.data, (const char *)right.data);
	zc_buf_free(&left);
	zc_buf_free(&right);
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

/* Parses the words of a command line for utility; returns the status and sets *saw_message when the diagnostics hold text. */
static int
parse_line(
	enum ccd_utility utility,
	struct ccd_options *options,
	char **words,
	int count,
	const char *text,
	int *saw_message)
{
	struct zc_diag diag;
	FILE *log;
	char buffer[4096];
	size_t length;
	int status;

	/* The diagnostics go to a file that is read back. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "c99", log);
	ccd_options_init(options, utility, "c99");
	status = ccd_parse_options(options, count, words, &diag);

	/* Looks for the text in what was written. */
	fflush(log);
	rewind(log);
	length = fread(buffer, 1, sizeof(buffer) - 1, log);
	buffer[length] = '\0';
	*saw_message = 0;
	if (text != NULL && strstr(buffer, text) != NULL)
		*saw_message = 1;
	fclose(log);
	return status;
}

/* Checks c99 defaults: [POSIX7] c99 compiles C99, and the links it makes are dynamic like cc's. */
static void
test_c99_defaults(void)
{
	struct ccd_options options;

	/* The defaults come from the utility alone. */
	ccd_options_init(&options, CCD_UTILITY_C99, "c99");
	CHECK_I64(options.utility, CCD_UTILITY_C99);
	CHECK_I64(options.standard, PP_STD_C99);
	CHECK_I64(options.pedantic, 0);
	CHECK_I64(options.mode, CCD_MODE_LINK);
	CHECK_I64(options.link_kind, CCD_LINK_DYNAMIC);
	ccd_options_free(&options);

	/* c89 keeps C89 and cc is in C17 (the pedantic one is c89's alone). */
	ccd_options_init(&options, CCD_UTILITY_C89, "c89");
	CHECK_I64(options.standard, PP_STD_C89);
	CHECK_I64(options.pedantic, 1);
	ccd_options_free(&options);
	ccd_options_init(&options, CCD_UTILITY_CC, "cc");
	CHECK_I64(options.standard, PP_STD_C17);
	CHECK_I64(options.pedantic, 0);
	ccd_options_free(&options);
}

/* Checks c99 standard restriction: -std= names C99 only, and a usage error ends the command with status 2. */
static void
test_c99_standard_restriction(void)
{
	static const char *accepted[] = { "-std=c99", "-std=iso9899:1999" };
	static const char *refused[] = { "-std=c17", "-std=c18", "-std=iso9899:2017", "-std=c89", "-std=c90", "-std=iso9899:1990" };
	struct ccd_options options;
	char *words[4];
	const char *host_bin;
	char arguments[PATH_MAX_TEST];
	size_t index;
	int saw;
	int status;

	/* The names of C99 are taken, and leave the standard C99. */
	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++) {
		words[0] = (char *)"c99";
		words[1] = (char *)accepted[index];
		words[2] = (char *)"a.c";
		status = parse_line(CCD_UTILITY_C99, &options, words, 3, "not accepted", &saw);
		CHECK_I64(status, 0);
		CHECK_I64(saw, 0);
		CHECK_I64(options.standard, PP_STD_C99);
		ccd_options_free(&options);
	}

	/* Every name of another revision is a usage error that says so, and the standard stays C99. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		words[0] = (char *)"c99";
		words[1] = (char *)refused[index];
		words[2] = (char *)"a.c";
		status = parse_line(CCD_UTILITY_C99, &options, words, 3, "is not accepted by c99", &saw);
		CHECK_I64(status, -1);
		CHECK_I64(saw, 1);
		CHECK_I64(options.standard, PP_STD_C99);
		ccd_options_free(&options);
	}

	/* The utility of the later revision takes the names of its own revision only, by the same rule. */
	words[0] = (char *)"c17";
	words[1] = (char *)"-std=c18";
	words[2] = (char *)"a.c";
	status = parse_line(CCD_UTILITY_C17, &options, words, 3, "is not accepted by c17", &saw);
	CHECK_I64(status, 0);
	CHECK_I64(saw, 0);
	CHECK_I64(options.standard, PP_STD_C17);
	ccd_options_free(&options);
	words[1] = (char *)"-std=c99";
	status = parse_line(CCD_UTILITY_C17, &options, words, 3, "is not accepted by c17", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);

	/* A name nobody knows is a usage error too, with its own message. */
	words[0] = (char *)"c99";
	words[1] = (char *)"-std=gnu99";
	words[2] = (char *)"a.c";
	status = parse_line(CCD_UTILITY_C99, &options, words, 3, "unknown language standard", &saw);
	CHECK_I64(status, -1);
	CHECK_I64(saw, 1);
	ccd_options_free(&options);

	/* The program ends with status 2 for the usage errors and reads C99 after the accepted names. */
	host_bin = host_binaries("test_c99_standard_restriction");
	if (host_bin == NULL)
		return;
	write_file_in_run("r.c", "int r;\n");
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot /s -c %s r.c", refused[index]);
		status = run_tool(host_bin, "c99", arguments);
		CHECK_I64(status, 2);
	}
	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++) {
		snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot /s -c %s r.c", accepted[index]);
		status = run_tool(host_bin, "c99", arguments);
		CHECK_I64(status, 0);
	}
}

/* Runs `<tool> <arguments> -E s.c` on a source whose one line names the two macros; returns 1 when the output has the line expected. */
static int
expands_to(
	const char *host_bin,
	const char *tool,
	const char *arguments,
	const char *expected)
{
	struct zc_buf text;
	char command_arguments[PATH_MAX_TEST];
	int status;
	int found;

	/* The source is the same for every run; the output is the preprocessed text. */
	write_file_in_run("s.c", "__STRICT_ANSI__ __STDC_VERSION__\n");
	snprintf(command_arguments, sizeof(command_arguments), "--target x86_64 --sysroot /s -nostdinc %s -E s.c", arguments);
	status = run_tool(host_bin, tool, command_arguments);
	CHECK_I64(status, 0);
	read_text_in_run("out.txt", &text);

	/* The expansion is a whole line of the output. */
	found = 0;
	if (strstr((const char *)text.data, expected) != NULL)
		found = 1;
	zc_buf_free(&text);
	return found;
}

/* Preprocesses a source of the strict-macro line as the driver does for C17 (the finish of the options refuses C17 until the front end translates it, so the stage is called directly); returns 1 when the text has expected. */
static int
c17_expands_to(
	const char *expected)
{
	struct ccd_options options;
	struct ccd_target_paths paths;
	struct zc_diag diag;
	struct zc_buf text;
	char path[PATH_MAX_TEST];
	int status;
	int found;

	/* The options are those of `cc -std=c17 --target x86_64 --sysroot /s -nostdinc`. */
	write_file_in_run("c17.c", "__STRICT_ANSI__ __STDC_VERSION__\n");
	snprintf(path, sizeof(path), "%s/c17.c", run_directory);
	ccd_options_init(&options, CCD_UTILITY_CC, "cc");
	options.standard = PP_STD_C17;
	options.strict_ansi = 1;
	options.target = &zc_target_x86_64;
	options.sysroot = "/s";
	options.no_standard_includes = 1;
	ccd_target_paths(&options, &paths);
	zc_diag_init(&diag, "cc", stderr);
	zc_buf_init(&text);
	status = preprocess_to_text(&options, &paths, path, CCD_LANG_C, NULL, &text, &diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&text, '\0');

	/* The expansion is a whole line of the output. */
	found = 0;
	if (strstr((const char *)text.data, expected) != NULL)
		found = 1;
	zc_buf_free(&text);
	ccd_target_paths_release();
	ccd_options_free(&options);
	return found;
}

/* Checks c99 strict ansi: the ISO names (-std=, -ansi, the utilities) define __STRICT_ANSI__ as 1 (the libc header features.h reads it); cc without -std= does not. */
static void
test_c99_strict_ansi(void)
{
	const char *host_bin;

	/* [C17] 6.10.8.1: 201710L, with the same strict macro. */
	CHECK_I64(c17_expands_to("\n1 201710L"), 1);

	/* Without the tools there is nothing more to run. */
	host_bin = host_binaries("test_c99_strict_ansi");
	if (host_bin == NULL)
		return;

	/* [C99] 6.10.8: __STDC_VERSION__ is 199901L; the utility and the explicit option agree. */
	CHECK_I64(expands_to(host_bin, "c99", "", "\n1 199901L\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=c99", "\n1 199901L\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=iso9899:1999", "\n1 199901L\n"), 1);

	/* C89 is strict too, with no __STDC_VERSION__ (the 199409L of Amendment 1 is not claimed); cc alone is C17 and not strict. */
	CHECK_I64(expands_to(host_bin, "cc", "", "\n__STRICT_ANSI__ 201710L\n"), 1);
	CHECK_I64(expands_to(host_bin, "cc", "-std=c89", "\n1 __STDC_VERSION__\n"), 1);
	CHECK_I64(expands_to(host_bin, "c89", "", "\n1 __STDC_VERSION__\n"), 1);

	/* A command line -U or -D comes after the strict macro and wins over it. */
	CHECK_I64(expands_to(host_bin, "c99", "-U__STRICT_ANSI__", "\n__STRICT_ANSI__ 199901L\n"), 1);
	CHECK_I64(expands_to(host_bin, "c99", "-D__STRICT_ANSI__=7", "\n7 199901L\n"), 1);
}

/* Checks c99 library names: -l c m pthread rt xnet are satisfied by the C library, l and y are not. */
static void
test_c99_library_names(void)
{
	static const char *satisfied[] = { "c", "m", "pthread", "rt", "xnet" };
	static const char *absent[] = { "l", "y", "trace" };
	struct ccd_options options;
	char arguments[PATH_MAX_TEST];
	char sysroot[PATH_MAX_TEST];
	struct zc_buf text;
	const char *environment;
	const char *host_bin;
	size_t length;
	size_t index;
	char *path;
	int error;
	int status;

	/* The search itself, with a sysroot that holds nothing: the standard names are found without a file, the others are not. */
	ccd_options_init(&options, CCD_UTILITY_C99, "c99");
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
	host_bin = host_binaries("test_c99_library_names");
	if (host_bin == NULL)
		return;
	environment = getenv("ZCC_SYSROOT");
	if (environment == NULL || environment[0] == '\0') {
		printf("SKIP test_c99_library_names: no sysroot (set ZCC_SYSROOT to its usr/lib)\n");
		return;
	}
	length = strlen(environment);
	if (length <= 8 || strcmp(environment + length - 8, "/usr/lib") != 0 || length - 8 >= sizeof(sysroot)) {
		printf("SKIP test_c99_library_names: ZCC_SYSROOT does not end in /usr/lib\n");
		return;
	}
	memcpy(sysroot, environment, length - 8);
	sysroot[length - 8] = '\0';

	/* A program linked with every standard name succeeds. */
	write_file_in_run("l.c", "int main(void)\n{\n\treturn 0;\n}\n");
	snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot '%s' -o l1 l.c -lm -lpthread -lrt -lxnet -lc", sysroot);
	status = run_tool(host_bin, "c99", arguments);
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("l1"), 1);

	/* l and y (lex and yacc's libraries) are not provided: the link fails with the name in the message and no output. */
	snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot '%s' -o l2 l.c -ll", sysroot);
	status = run_tool(host_bin, "c99", arguments);
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("l2"), 0);
	read_text_in_run("err.txt", &text);
	CHECK(strstr((const char *)text.data, "cannot find -ll") != NULL);
	zc_buf_free(&text);
	snprintf(arguments, sizeof(arguments), "--target x86_64 --sysroot '%s' -o l3 l.c -ly", sysroot);
	status = run_tool(host_bin, "c99", arguments);
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("l3"), 0);
	read_text_in_run("err.txt", &text);
	CHECK(strstr((const char *)text.data, "cannot find -ly") != NULL);
	zc_buf_free(&text);
}

/* Checks c99 program: C99 source is compiled by c99, the same source is an error for c89, and a bad option is a usage error. */
static void
test_c99_program(void)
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
	host_bin = host_binaries("test_c99_program");
	if (host_bin == NULL)
		return;

	/* [C99] 6.4.9 // comments and 6.8.5p3 a declaration in the first clause of for. */
	write_file_in_run("p.c", "// the sum of the numbers below n\nint sum(int n)\n{\n\tint total = 0;\n\n\tfor (int i = 0; i < n; i++)\n\t\ttotal += i;\n\treturn total;\n}\n");
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -c p.c");
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("p.o"), 1);

	/* The object defines the global function sum. */
	snprintf(path, sizeof(path), "%s/p.o", run_directory);
	zc_buf_init(&bytes);
	error = zc_file_read(path, &bytes);
	CHECK_I64(error, 0);
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(bytes.data, bytes.length, "p.o", &zc_target_x86_64, &obj, &diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		symbol = zc_obj_find_symbol(&obj, "sum");
		CHECK(symbol != ZC_OBJ_NONE);
		if (symbol != ZC_OBJ_NONE) {
			CHECK_I64(zc_obj_symbol_at(&obj, symbol)->binding, ZC_STB_GLOBAL);
			CHECK_I64(zc_obj_symbol_at(&obj, symbol)->type, ZC_STT_FUNC);
		}
	}
	zc_obj_free(&obj);
	zc_buf_free(&bytes);

	/* [C90] has neither: c89 says the same source is in error (status 1, no object). */
	write_file_in_run("q.c", "// not a comment in C90\nint q;\n");
	status = run_tool(host_bin, "c89", "--target x86_64 --sysroot /s -c q.c");
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("q.o"), 0);

	/* cc takes it in the GNU dialect of C89 and not in ISO C89, by either name. */
	status = run_tool(host_bin, "cc", "-std=c89 --target x86_64 --sysroot /s -c q.c");
	CHECK_I64(status, 1);
	status = run_tool(host_bin, "cc", "-ansi --target x86_64 --sysroot /s -c q.c");
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("q.o"), 0);
	status = run_tool(host_bin, "cc", "-std=gnu89 --target x86_64 --sysroot /s -c -o r.o q.c");
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("r.o"), 1);
	status = run_tool(host_bin, "cc", "-std=gnu89 -pedantic-errors --target x86_64 --sysroot /s -c q.c");
	CHECK_I64(status, 1);
	CHECK_I64(file_exists_in_run("q.o"), 0);

	/* An undeclared alloca is the builtin in the GNU dialect of C89 alone, so the object asks for no function of that name; from C99 on the missing declaration is an error. */
	write_file_in_run("al.c", "int g(void)\n{\n\tchar *p = alloca(16);\n\n\tp[0] = 1;\n\treturn p[0];\n}\n");
	status = run_tool(host_bin, "cc", "-std=gnu89 --target x86_64 --sysroot /s -c -o al-gnu.o al.c");
	CHECK_I64(status, 0);
	CHECK_I64(object_has_symbol_in_run("al-gnu.o", "g"), 1);
	CHECK_I64(object_has_symbol_in_run("al-gnu.o", "alloca"), 0);
	status = run_tool(host_bin, "cc", "-std=c89 --target x86_64 --sysroot /s -c -o al-iso.o al.c");
	CHECK_I64(status, 0);
	CHECK_I64(object_has_symbol_in_run("al-iso.o", "alloca"), 1);
	status = run_tool(host_bin, "cc", "-std=gnu99 --target x86_64 --sysroot /s -c -o al-99.o al.c");
	CHECK_I64(status, 1);

	/* Among the arguments of a call, some of them on the stack, it gives the code of the builtin called by its own name. */
	write_file_in_run("al2.c", "int h(int, int, int, int, int, int, int, char *, int);\nint g(int n)\n{\n\treturn h(1, 2, 3, 4, 5, 6, 7, alloca(n), 9);\n}\n");
	status = run_tool(host_bin, "cc", "-std=gnu89 --target x86_64 --sysroot /s -O2 -S -o al2.s al2.c");
	CHECK_I64(status, 0);
	status = run_tool(host_bin, "cc", "-std=gnu89 -Dalloca=__builtin_alloca --target x86_64 --sysroot /s -O2 -S -o al3.s al2.c");
	CHECK_I64(status, 0);
	check_same_text_in_run("al2.s", "al3.s");

	/* An assembler source is no C of any revision: its '//' stays a comment under every -std=. */
	write_file_in_run("as.S", "\tnop // a comment\n#define V 1 // one\n\t.long V /* two */ // three\n");
	status = run_tool(host_bin, "cc", "-std=gnu17 --target arm64 --sysroot /s -E -o as17.i as.S");
	CHECK_I64(status, 0);
	status = run_tool(host_bin, "cc", "-std=c89 --target arm64 --sysroot /s -E -o as89.i as.S");
	CHECK_I64(status, 0);
	status = run_tool(host_bin, "cc", "-std=gnu89 --target arm64 --sysroot /s -E -o asgnu.i as.S");
	CHECK_I64(status, 0);
	check_same_text_in_run("as17.i", "as89.i");
	check_same_text_in_run("as17.i", "asgnu.i");

	/* A volatile atomic structure whose value is thrown away is read by an atomic load. */
	write_file_in_run("va.c", "struct s { long a, b; };\nvoid f(volatile _Atomic struct s *p)\n{\n\t*p;\n}\n");
	status = run_tool(host_bin, "cc", "--target x86_64 --sysroot /s -c va.c");
	CHECK_I64(status, 0);
	CHECK_I64(object_has_symbol_in_run("va.o", "__atomic_load"), 1);

#if !defined(__ZEDBSD__)
	/* Without a sysroot -nostdlibinc compiles what names no header of the standard directory; the headers of the system that runs cc are not found, a freestanding one included. */
	write_file_in_run("ns.c", "#include \"ns.h\"\nint n = N;\n");
	write_file_in_run("ns.h", "#define N 3\n");
	status = run_tool(host_bin, "cc", "--target riscv64 -nostdlibinc -I . -c ns.c");
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("ns.o"), 1);
	write_file_in_run("ns-lib.c", "#include <stdio.h>\n");
	status = run_tool(host_bin, "cc", "--target riscv64 -nostdlibinc -E ns-lib.c");
	CHECK_I64(status, 1);
	write_file_in_run("ns-free.c", "#if __has_include(<limits.h>) || __has_include(<stdint.h>) || __has_include(<stdio.h>)\n#error found\n#endif\n");
	status = run_tool(host_bin, "cc", "--target riscv64 -nostdlibinc -E ns-free.c");
	CHECK_I64(status, 0);
#endif

	/* C99 has the comment. */
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -c q.c");
	CHECK_I64(status, 0);
	CHECK_I64(file_exists_in_run("q.o"), 1);

	/* A syntax error is status 1, an unknown option is a usage error (status 2) and --version succeeds. */
	write_file_in_run("bad.c", "int f(void) { return ; }\nint g(void) { return 1 +; }\n");
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -c bad.c");
	CHECK_I64(status, 1);
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -c -bogus p.c");
	CHECK_I64(status, 2);
	status = run_tool(host_bin, "c99", "--version");
	CHECK_I64(status, 0);
}

/* Checks c99 -mgeneral-regs-only: code that only puts floating constants in memory or converts them compiles, and uses no floating-point register. */
static void
test_c99_general_regs(void)
{
	static const char *const commands[] = {
		"--target x86_64 --sysroot /s -mgeneral-regs-only -O 0 -c g.c",
		"--target x86_64 --sysroot /s -mgeneral-regs-only -O 1 -c g.c",
		"--target arm64 --sysroot /s -mgeneral-regs-only -O 0 -c g.c",
		"--target riscv64 --sysroot /s -mabi=lp64 -O 0 -c g.c"
	};
	struct zc_buf text;
	const char *host_bin;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = host_binaries("test_c99_general_regs");
	if (host_bin == NULL)
		return;

	/* A zeroed structure with floating members, constant arithmetic converted to an integer and constants stored in members. */
	write_file_in_run("g.c",
	    "struct point { double x; double y; float z; };\n"
	    "void use(struct point *);\n"
	    "void zero(void) { struct point a = {0}; use(&a); }\n"
	    "int product(void) { return (int)(1.5 * 2.0); }\n"
	    "void set(struct point *p) { p->x = 2.5; p->z = -0.0f; }\n");
	for (index = 0; index < ZC_COUNTOF(commands); index++) {
		status = run_tool(host_bin, "c99", commands[index]);
		CHECK_I64(status, 0);
		if (status != 0)
			printf("  command: %s\n", commands[index]);
	}

	/* The assembly names no vector register. */
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -mgeneral-regs-only -O 0 -S g.c");
	CHECK_I64(status, 0);
	read_text_in_run("g.s", &text);
	CHECK(strstr((const char *)text.data, "%xmm") == NULL);
	zc_buf_free(&text);

	/* Arithmetic on a floating value that is not a constant is still refused. */
	write_file_in_run("h.c", "double d; double e; void twice(void) { e = d + d; }\n");
	status = run_tool(host_bin, "c99", "--target x86_64 --sysroot /s -mgeneral-regs-only -c h.c");
	CHECK_I64(status, 1);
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
	test_c99_defaults();
	test_c99_standard_restriction();
	test_c99_strict_ansi();
	test_c99_library_names();
	test_c99_program();
	test_c99_general_regs();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ccd_c99");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
