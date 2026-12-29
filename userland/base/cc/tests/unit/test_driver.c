/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the driver: option parsing, the target's paths, the library
 * search, the file names the stages make and, with the tools built and the
 * target's sysroot at hand, end to end through the cc program.
 *
 * The expected values are worked out from the option and operand rules of
 * the C compiler utility in POSIX.1-2024 and from the layout of the
 * development files (/usr/include, /usr/lib, /lib/ld.so), not taken from the
 * driver's output.  The file names the stages make are the ones the utility
 * description gives (a .c source makes a .o in the current directory).
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>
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
#include "ir/ir.h"
#include "driver/ccd.h"

/* The stages' own functions are tested where they are static. */
#include "driver/ccd_run.c"

/* The longest path or command the tests build. */
#define PATH_MAX_TEST 2048

/* The most words one test command line has. */
#define WORDS_MAX 64

/*
 * One driver command line under test: its options, the diagnostics (written
 * to a temporary file that can be read back) and the words.
 */
struct session {
	struct ccd_options options;
	struct zc_diag diag;
	FILE *log;
	char *words[WORDS_MAX];
	char line[1024];
	int count;
};

/*
 * The directory the tests work in, a fixed name under the temporary
 * directory; files in it are overwritten by every run.  Files whose absence
 * is checked go into a directory made for the run alone.
 */
static char work_directory[PATH_MAX_TEST];

/* The directory made for this run alone (the process number and the time are in its name). */
static char run_directory[PATH_MAX_TEST];

/* Starts a session for utility; the diagnostics go to a temporary file. */
static void
session_start(
	struct session *session,
	enum ccd_utility utility)
{
	/* The diagnostics are read back by the tests, so they go to a file. */
	memset(session, 0, sizeof(*session));
	session->log = tmpfile();
	CHECK(session->log != NULL);
	zc_diag_init(&session->diag, "cc", session->log);
	ccd_options_init(&session->options, utility, "cc");
}

/* Ends a session. */
static void
session_stop(
	struct session *session)
{
	/* Frees the options and closes the log. */
	ccd_options_free(&session->options);
	if (session->log != NULL)
		fclose(session->log);
}

/* Parses a command line given as words separated by single spaces (the program name is added); 0 or -1. */
static int
session_parse(
	struct session *session,
	const char *line)
{
	char *cursor;
	size_t length;

	/* Copies the line, and cuts it into words at the spaces. */
	length = strlen(line);
	CHECK(length < sizeof(session->line));
	memcpy(session->line, line, length + 1);
	session->words[0] = (char *)"cc";
	session->count = 1;
	cursor = session->line;
	while (*cursor != '\0') {
		if (*cursor == ' ') {
			cursor++;
			continue;
		}
		CHECK(session->count < WORDS_MAX);
		session->words[session->count] = cursor;
		session->count++;
		while (*cursor != '\0' && *cursor != ' ')
			cursor++;
		if (*cursor == ' ') {
			*cursor = '\0';
			cursor++;
		}
	}

	/* Parses the words. */
	return ccd_parse_options(&session->options, session->count, session->words, &session->diag);
}

/* Tells whether the diagnostics written so far contain text: 1 or 0. */
static int
session_log_has(
	struct session *session,
	const char *text)
{
	char buffer[4096];
	size_t length;

	/* Reads the whole log back. */
	fflush(session->log);
	rewind(session->log);
	length = fread(buffer, 1, sizeof(buffer) - 1, session->log);
	buffer[length] = '\0';
	fseek(session->log, 0, SEEK_END);

	/* Looks for the text. */
	if (strstr(buffer, text) != NULL)
		return 1;
	return 0;
}

/* Returns operand number index of a session. */
static const struct ccd_operand *
session_operand(
	const struct session *session,
	size_t index)
{
	/* The operands are in command-line order. */
	return zc_vec_at(&session->options.operands, index);
}

/* Returns the string number index of a vector of strings. */
static const char *
string_at(
	const struct zc_vec *vec,
	size_t index)
{
	/* The vectors of directories hold string pointers. */
	return *(const char *const *)zc_vec_at(vec, index);
}

/* Checks that a command line is refused, by the parse or by the finish, with a message that contains text (when not NULL). */
static void
expect_usage_error(
	enum ccd_utility utility,
	const char *line,
	const char *text)
{
	struct session session;
	int status;
	int has_text;

	/* A sysroot is given, so that a missing one is not the reason of the refusal. */
	session_start(&session, utility);
	status = session_parse(&session, line);
	if (status == 0)
		status = ccd_finish_options(&session.options, &session.diag);
	if (status != -1)
		printf("  not refused: %s\n", line);
	CHECK_I64(status, -1);

	/* The message says why. */
	if (text != NULL) {
		has_text = session_log_has(&session, text);
		if (has_text == 0)
			printf("  message of `%s' lacks `%s'\n", line, text);
		CHECK_I64(has_text, 1);
	}
	session_stop(&session);
}

/* Checks that a command line is accepted by the parse and the finish. */
static void
expect_accepted(
	enum ccd_utility utility,
	const char *line)
{
	struct session session;
	int status;

	/* Parses and finishes. */
	session_start(&session, utility);
	status = session_parse(&session, line);
	if (status == 0)
		status = ccd_finish_options(&session.options, &session.diag);
	if (status != 0)
		printf("  refused: %s\n", line);
	CHECK_I64(status, 0);
	session_stop(&session);
}

/* Checks how far a command line goes. */
static void
expect_mode(
	enum ccd_utility utility,
	const char *line,
	enum ccd_mode mode)
{
	struct session session;
	int status;

	/* The parse alone settles it. */
	session_start(&session, utility);
	status = session_parse(&session, line);
	CHECK_I64(status, 0);
	if (session.options.mode != mode)
		printf("  the mode of `%s'\n", line);
	CHECK_I64(session.options.mode, mode);
	session_stop(&session);
}

/* Makes the working directory and the directory of this run. */
static void
work_setup(void)
{
	const char *temporary;
	int status;

	/* A private directory under the temporary directory, made afresh. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	CHECK(strlen(temporary) + 64 < sizeof(work_directory));
	snprintf(work_directory, sizeof(work_directory), "%s/zcc-test-driver-XXXXXX", temporary);
	CHECK(mkdtemp(work_directory) != NULL);

	/* The directory of this run, which no earlier run has made. */
	snprintf(run_directory, sizeof(run_directory), "%s/run-%ld-%ld", work_directory, (long)getpid(), (long)time(NULL));
	status = mkdir(run_directory, 0777);
	CHECK_I64(status, 0);
}

/* Writes a file with the given contents. */
static void
write_file(
	const char *path,
	const char *contents)
{
	int error;

	/* Writes it whole. */
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);
}

/* Makes a directory (and accepts one that exists). */
static void
make_directory(
	const char *path)
{
	int status;

	/* One left by an earlier run is as good. */
	status = mkdir(path, 0777);
	if (status != 0)
		CHECK(errno == EEXIST);
}

/* Writes a file of the run's directory (a name may have a directory part that exists). */
static void
write_file_in_run(
	const char *name,
	const char *contents)
{
	char path[PATH_MAX_TEST];

	/* The run's directory and the name. */
	CHECK(strlen(run_directory) + strlen(name) + 2 < sizeof(path));
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	write_file(path, contents);
}

/* Tells whether the run's directory has a file of the name: 1 or 0. */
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

	/* There is no such file. */
	return 0;
}

/* Makes a directory inside the run's directory. */
static void
make_directory_in_run(
	const char *name)
{
	char path[PATH_MAX_TEST];

	/* The run's directory and the name. */
	CHECK(strlen(run_directory) + strlen(name) + 2 < sizeof(path));
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	make_directory(path);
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

/* Tells whether a file exists: 1 or 0. */
static int
file_exists(
	const char *path)
{
	struct stat information;
	int status;

	/* stat succeeds for a name that exists. */
	status = stat(path, &information);
	if (status == 0)
		return 1;
	return 0;
}

/* Checks the options init sets and the POSIX options that every utility has. */
static void
test_parse_posix_options(void)
{
	struct session session;
	const struct ccd_operand *operand;
	const struct pp_define *define;
	int status;

	/* Initialization: link, dynamic, optimized, C17, no sysroot yet; cc is not pedantic. */
	session_start(&session, CCD_UTILITY_CC);
	CHECK_I64(session.options.mode, CCD_MODE_LINK);
	CHECK_I64(session.options.link_kind, CCD_LINK_DYNAMIC);
	CHECK_I64(session.options.optimize, 1);
	CHECK_I64(session.options.standard, PP_STD_C17);
	CHECK(session.options.sysroot == NULL);
	CHECK(session.options.output == NULL);
	CHECK(session.options.target == NULL);
	CHECK_I64(session.options.pedantic, 0);
	CHECK_I64(session.options.strip, 0);
	CHECK_I64(session.options.debug, 0);
	session_stop(&session);

	/* The line of the utility description: each option and its argument in the attached or the separate form. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-c -D A -DB=2 -U A -I x -Iy -L z -O 0 -o out.o a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_COMPILE);
	CHECK_U64(session.options.defines.count, 3);
	define = zc_vec_at(&session.options.defines, 0);
	CHECK_I64(define->undefine, 0);
	CHECK_STR(define->text, "A");
	define = zc_vec_at(&session.options.defines, 1);
	CHECK_I64(define->undefine, 0);
	CHECK_STR(define->text, "B=2");
	define = zc_vec_at(&session.options.defines, 2);
	CHECK_I64(define->undefine, 1);
	CHECK_STR(define->text, "A");
	CHECK_U64(session.options.include_dirs.count, 2);
	CHECK_STR(string_at(&session.options.include_dirs, 0), "x");
	CHECK_STR(string_at(&session.options.include_dirs, 1), "y");
	CHECK_U64(session.options.library_dirs.count, 1);
	CHECK_STR(string_at(&session.options.library_dirs, 0), "z");
	CHECK_I64(session.options.optimize, 0);
	CHECK_STR(session.options.output, "out.o");
	CHECK_U64(session.options.operands.count, 1);
	operand = session_operand(&session, 0);
	CHECK_I64(operand->kind, CCD_OPERAND_FILE);
	CHECK_STR(operand->text, "a.c");
	CHECK_I64(operand->language, CCD_LANG_BY_SUFFIX);
	session_stop(&session);

	/* -O: the level is 0 or any other (one level); a lone -O takes a following word only when it is a level. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-O a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.optimize, 1);
	CHECK_U64(session.options.operands.count, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-O0 -O 2 a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.optimize, 1);
	CHECK_U64(session.options.operands.count, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-O2 -Os -O0 a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.optimize, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-O0 -O3 a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.optimize, 1);
	session_stop(&session);

	/* -g keeps symbols; -s drops them; -E and -S choose their stop. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-g -s -E a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.debug, 1);
	CHECK_I64(session.options.strip, 1);
	CHECK_I64(session.options.mode, CCD_MODE_PREPROCESS);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-S a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_ASSEMBLY);
	session_stop(&session);

	/* -fsyntax-only takes the place of -c and -S, before or after it; -E and -M take its place. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-fsyntax-only a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_SYNTAX);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-c -fsyntax-only -S a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_SYNTAX);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-c -fsyntax-only a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_SYNTAX);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-fsyntax-only -S a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_SYNTAX);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-fsyntax-only -E a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_PREPROCESS);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-M -fsyntax-only a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_PREPROCESS);
	session_stop(&session);

	/* Nothing is written to -o under -fsyntax-only, so it may come with several files, and -shared needs no name. */
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -fsyntax-only -o x a.c b.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -fsyntax-only -shared a.c");

	/* -B and -G choose the kind of link; the last one wins. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-B static a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_STATIC);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-Bstatic -B dynamic a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_DYNAMIC);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-G a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_SHARED);
	session_stop(&session);

	/* -R collects the run-time directories in order. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-R /a -R/b a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.runpath_dirs.count, 2);
	CHECK_STR(string_at(&session.options.runpath_dirs, 0), "/a");
	CHECK_STR(string_at(&session.options.runpath_dirs, 1), "/b");
	session_stop(&session);

	/* Options and operands may be mixed; "--" ends the options. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "a.c -c b.c -- -x.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.operands.count, 3);
	CHECK_STR(session_operand(&session, 0)->text, "a.c");
	CHECK_STR(session_operand(&session, 1)->text, "b.c");
	CHECK_STR(session_operand(&session, 2)->text, "-x.c");
	CHECK_I64(session.options.mode, CCD_MODE_COMPILE);
	session_stop(&session);
}

/* Checks that operands, libraries and linker words keep the order of the command line. */
static void
test_parse_operand_order(void)
{
	struct session session;
	const struct ccd_operand *operand;
	char directory[2] = "";
	size_t index;
	int status;

	/* The line has files, libraries and the words of -Wl, in one order, which is the order of the link. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "a.o -lm b.c -Wl,--start-group,-lx -lc");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.operands.count, 6);
	operand = session_operand(&session, 0);
	CHECK_I64(operand->kind, CCD_OPERAND_FILE);
	CHECK_STR(operand->text, "a.o");
	operand = session_operand(&session, 1);
	CHECK_I64(operand->kind, CCD_OPERAND_LIBRARY);
	CHECK_STR(operand->text, "m");
	operand = session_operand(&session, 2);
	CHECK_I64(operand->kind, CCD_OPERAND_FILE);
	CHECK_STR(operand->text, "b.c");
	operand = session_operand(&session, 3);
	CHECK_I64(operand->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(operand->text, "--start-group");
	operand = session_operand(&session, 4);
	CHECK_I64(operand->kind, CCD_OPERAND_LIBRARY);
	CHECK_STR(operand->text, "x");
	operand = session_operand(&session, 5);
	CHECK_I64(operand->kind, CCD_OPERAND_LIBRARY);
	CHECK_STR(operand->text, "c");
	session_stop(&session);

	/* The separate form of -l, -Xlinker and an empty item of -Wl, (dropped). */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-l q -Xlinker -z -Xlinker now -Wl,-soname,,x.so a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.operands.count, 6);
	CHECK_STR(session_operand(&session, 0)->text, "q");
	CHECK_I64(session_operand(&session, 0)->kind, CCD_OPERAND_LIBRARY);
	CHECK_STR(session_operand(&session, 1)->text, "-z");
	CHECK_I64(session_operand(&session, 1)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 2)->text, "now");
	CHECK_STR(session_operand(&session, 3)->text, "-soname");
	CHECK_STR(session_operand(&session, 4)->text, "x.so");
	CHECK_I64(session_operand(&session, 4)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 5)->text, "a.c");
	CHECK_I64(session_operand(&session, 5)->kind, CCD_OPERAND_FILE);
	session_stop(&session);

	/* -u NAME, -uNAME, and -e NAME are passed to the linker in command-line order; -undef stays a preprocessor flag. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-undef a.c -u foo -ubar -e start -Wl,-u,baz b.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.no_system_predefines, 1);
	CHECK_U64(session.options.operands.count, 10);
	CHECK_STR(session_operand(&session, 0)->text, "a.c");
	CHECK_I64(session_operand(&session, 0)->kind, CCD_OPERAND_FILE);
	CHECK_STR(session_operand(&session, 1)->text, "-u");
	CHECK_I64(session_operand(&session, 1)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 2)->text, "foo");
	CHECK_I64(session_operand(&session, 2)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 3)->text, "-u");
	CHECK_I64(session_operand(&session, 3)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 4)->text, "bar");
	CHECK_I64(session_operand(&session, 4)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 5)->text, "-e");
	CHECK_I64(session_operand(&session, 5)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 6)->text, "start");
	CHECK_I64(session_operand(&session, 6)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 7)->text, "-u");
	CHECK_I64(session_operand(&session, 7)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 8)->text, "baz");
	CHECK_I64(session_operand(&session, 8)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 9)->text, "b.c");
	CHECK_I64(session_operand(&session, 9)->kind, CCD_OPERAND_FILE);
	session_stop(&session);

	/* The linker's -l is a library too, with its name attached or in the next word, and its -static is -Bstatic; the driver's kind of link stays. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "a.c -Wl,-static,-l:q.a -Xlinker -l -Wl,r -Wl,--static -Xlinker -ls");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.operands.count, 6);
	CHECK_STR(session_operand(&session, 1)->text, "-Bstatic");
	CHECK_I64(session_operand(&session, 1)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 2)->text, ":q.a");
	CHECK_I64(session_operand(&session, 2)->kind, CCD_OPERAND_LIBRARY);
	CHECK_STR(session_operand(&session, 3)->text, "r");
	CHECK_I64(session_operand(&session, 3)->kind, CCD_OPERAND_LIBRARY);
	CHECK_STR(session_operand(&session, 4)->text, "-Bstatic");
	CHECK_STR(session_operand(&session, 5)->text, "s");
	CHECK_I64(session_operand(&session, 5)->kind, CCD_OPERAND_LIBRARY);
	CHECK_I64(session.options.link_kind, CCD_LINK_DYNAMIC);
	session_stop(&session);

	/* The long name of the linker's -l, and its -L by both names: the directories are searched as the driver's own are, and leave no operand. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-La a.c -Wl,-L,b -Wl,--library=q,--library,-r -Wl,-Lc -Xlinker --library-path=d -Xlinker -L -Xlinker e -Wl,--library-path -Wl,f -Lg -Wl,--library-paths");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.operands.count, 4);
	CHECK_STR(session_operand(&session, 1)->text, "q");
	CHECK_I64(session_operand(&session, 1)->kind, CCD_OPERAND_LIBRARY);
	CHECK_STR(session_operand(&session, 2)->text, "-r");
	CHECK_I64(session_operand(&session, 2)->kind, CCD_OPERAND_LIBRARY);
	CHECK_STR(session_operand(&session, 3)->text, "--library-paths");
	CHECK_I64(session_operand(&session, 3)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_U64(session.options.library_dirs.count, 7);
	for (index = 0; index < session.options.library_dirs.count && index < 7; index++) {
		directory[0] = (char)('a' + (int)index);
		CHECK_STR(*(const char *const *)zc_vec_at(&session.options.library_dirs, index), directory);
	}
	session_stop(&session);
}

/* Checks the traditional cc options and the ones that are accepted without effect. */
static void
test_parse_traditional(void)
{
	static const struct {
		const char *arguments;
		enum pp_standard standard;
		int strict;
	} gnu_dialects[] = {
		{ "-std=gnu89 a.c", PP_STD_C89, 0 },
		{ "-std=gnu90 a.c", PP_STD_C89, 0 },
		{ "-std=gnu99 a.c", PP_STD_C99, 0 },
		{ "-std=gnu11 a.c", PP_STD_C11, 0 },
		{ "-std=gnu1x a.c", PP_STD_C11, 0 },
		{ "-std=gnu17 a.c", PP_STD_C17, 0 },
		{ "-std=gnu18 a.c", PP_STD_C17, 0 },
		{ "-std=gnu23 a.c", PP_STD_C23, 0 },
		{ "-std=gnu2x a.c", PP_STD_C23, 0 },
		{ "-std=c17 -std=gnu17 a.c", PP_STD_C17, 0 },
		{ "-std=gnu17 -std=c17 a.c", PP_STD_C17, 1 },
		{ "-std=gnu17 -ansi a.c", PP_STD_C89, 1 },
		{ "-ansi -std=gnu99 a.c", PP_STD_C99, 0 }
	};
	struct session session;
	const struct pp_define *define;
	size_t index;
	int status;

	/* The target in the three spellings, and a triple whose first part is the CPU. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--target=x86_64-unknown-zedbsd a.c");
	CHECK_I64(status, 0);
	CHECK(session.options.target == &zc_target_x86_64);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--target arm64 a.c");
	CHECK_I64(status, 0);
	CHECK(session.options.target == &zc_target_arm64);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-target riscv64 a.c");
	CHECK_I64(status, 0);
	CHECK(session.options.target == &zc_target_riscv64);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--target=aarch64-unknown-zedbsd a.c");
	CHECK_I64(status, 0);
	CHECK(session.options.target == &zc_target_arm64);
	session_stop(&session);

	/* The sysroot in both forms; the last one wins. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s a.c");
	CHECK_I64(status, 0);
	CHECK_STR(session.options.sysroot, "/s");
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --sysroot /t a.c");
	CHECK_I64(status, 0);
	CHECK_STR(session.options.sysroot, "/t");
	session_stop(&session);

	/* The kinds of link and the flags that change nothing: no operand is made by them. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-static -fPIC -ffreestanding -fno-builtin -mno-red-zone -m64 --target x86_64 -march=x86-64 -mtune=generic -Wextra -Wno-unused a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_STATIC);
	CHECK_U64(session.options.operands.count, 1);
	session_stop(&session);

	/* -ffreestanding asks for __STDC_HOSTED__ 0, and the last of it and -fhosted wins. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.freestanding, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-ffreestanding a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.freestanding, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-ffreestanding -fhosted a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.freestanding, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-static -shared -pie a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_DYNAMIC);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-shared a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_SHARED);
	session_stop(&session);

	/* Dependency output. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-MMD -MP -MF d.d -MT t.o -c a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.dependencies, CCD_DEPS_USER);
	CHECK_I64(session.options.dependency_phony, 1);
	CHECK_STR(session.options.dependency_file, "d.d");
	CHECK_STR(session.options.dependency_target, "t.o");
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-MD -c a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.dependencies, CCD_DEPS_ALL);
	CHECK_I64(session.options.dependency_phony, 0);
	CHECK(session.options.dependency_file == NULL);
	session_stop(&session);

	/* -l:file is a library operand whose text keeps the colon. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-l:libc.so a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session_operand(&session, 0)->kind, CCD_OPERAND_LIBRARY);
	CHECK_STR(session_operand(&session, 0)->text, ":libc.so");
	session_stop(&session);

	/* -x applies to the files after it, until -x none. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-x assembler-with-cpp f.S -x c g.txt -x none h.s -x assembler i.x -x c-cpp-output j.i");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.operands.count, 5);
	CHECK_I64(session_operand(&session, 0)->language, CCD_LANG_ASM_CPP);
	CHECK_I64(session_operand(&session, 1)->language, CCD_LANG_C);
	CHECK_I64(session_operand(&session, 2)->language, CCD_LANG_BY_SUFFIX);
	CHECK_I64(session_operand(&session, 3)->language, CCD_LANG_ASM);
	CHECK_I64(session_operand(&session, 4)->language, CCD_LANG_PREPROCESSED);
	session_stop(&session);

	/* cpp-output is the name gcc and clang use for a preprocessed source; c-cpp-output is the same. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-x cpp-output a.i -x c-cpp-output b.i -x none c.i");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.operands.count, 3);
	CHECK_I64(session_operand(&session, 0)->language, CCD_LANG_PREPROCESSED);
	CHECK_I64(session_operand(&session, 1)->language, CCD_LANG_PREPROCESSED);
	CHECK_I64(session_operand(&session, 2)->language, CCD_LANG_BY_SUFFIX);
	session_stop(&session);

	/* c-header names a header; -x none goes back to the suffix, and a .h suffix is a header. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-x c-header a.h -x none b.h c.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.operands.count, 3);
	CHECK_I64(session_operand(&session, 0)->language, CCD_LANG_HEADER);
	CHECK_I64(session_operand(&session, 1)->language, CCD_LANG_BY_SUFFIX);
	CHECK_I64(ccd_operand_language(session_operand(&session, 1)), CCD_LANG_HEADER);
	CHECK_I64(ccd_operand_language(session_operand(&session, 2)), CCD_LANG_C);
	CHECK_I64(only_headers(&session.options), 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-x c-header a.h b.h");
	CHECK_I64(status, 0);
	CHECK_I64(only_headers(&session.options), 1);
	session_stop(&session);

	/* The default of cc is C17; -std=c89 and -ansi alone, and the c89 utility, are C89.  cc alone is not strict; every ISO name and -ansi are. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C17);
	CHECK_I64(session.options.strict_ansi, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-std=c89 a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C89);
	CHECK_I64(session.options.strict_ansi, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-ansi a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C89);
	CHECK_I64(session.options.strict_ansi, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_C89);
	status = session_parse(&session, "a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C89);
	CHECK_I64(session.options.strict_ansi, 1);
	session_stop(&session);

	/* The language standard: c89 and its names, and -ansi; the later ones are recorded. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-std=c99 -std=c89 a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C89);
	CHECK_I64(session.options.strict_ansi, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-std=c99 -ansi a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C89);
	CHECK_I64(session.options.strict_ansi, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-std=iso9899:1990 a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C89);
	CHECK_I64(session.options.strict_ansi, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-std=c99 a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C99);
	CHECK_I64(session.options.strict_ansi, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-std=c18 a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C17);
	CHECK_I64(session.options.strict_ansi, 1);
	session_stop(&session);

		/* The GNU dialects of cc: the language of the ISO name, and not strict; the last of -std= and -ansi decides. */
	for (index = 0; index < ZC_COUNTOF(gnu_dialects); index++) {
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, gnu_dialects[index].arguments);
		CHECK_I64(status, 0);
		CHECK_I64(session.options.standard, gnu_dialects[index].standard);
		CHECK_I64(session.options.strict_ansi, gnu_dialects[index].strict);
		session_stop(&session);
	}
	expect_usage_error(CCD_UTILITY_C89, "--sysroot=/s -std=gnu89 a.c", "unknown language standard");

/* -pedantic-errors turns the extension diagnostics on as well as into errors. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-pedantic-errors a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.pedantic, 1);
	CHECK_I64(session.options.pedantic_errors, 1);
	session_stop(&session);

	/* A lone -O as the last word has no level to take; two ABIs are both checked; a target name that is too long is refused. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "a.c -O");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.optimize, 1);
	CHECK_U64(session.options.operands.count, 1);
	session_stop(&session);
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -mabi=lp64 -mabi=lp64d --target arm64 a.c", "ABI");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-unknown a.c", "unknown target");

	/* Diagnostics switches and the other flags with a field of their own. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-pedantic -pedantic-errors -w -Wall -Werror -v -nostdinc -isystem /sys -nostdlib a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.pedantic, 1);
	CHECK_I64(session.options.pedantic_errors, 1);
	CHECK_I64(session.options.no_warnings, 1);
	CHECK_I64(session.options.warn_all, 1);
	CHECK_I64(session.options.warnings_are_errors, 1);
	CHECK_I64(session.options.verbose, 1);
	CHECK_I64(session.options.no_standard_includes, 1);
	CHECK_U64(session.options.system_dirs.count, 1);
	CHECK_STR(string_at(&session.options.system_dirs, 0), "/sys");
	CHECK_I64(session.options.no_start_files, 1);
	CHECK_I64(session.options.no_default_libraries, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-nostartfiles a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.no_start_files, 1);
	CHECK_I64(session.options.no_default_libraries, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-nodefaultlibs a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.no_start_files, 0);
	CHECK_I64(session.options.no_default_libraries, 1);
	session_stop(&session);

	/* Words that belong to the linker become linker operands, in place. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-rdynamic a.c -Bsymbolic-functions");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.operands.count, 3);
	CHECK_STR(session_operand(&session, 0)->text, "--export-dynamic");
	CHECK_I64(session_operand(&session, 0)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	CHECK_STR(session_operand(&session, 2)->text, "-Bsymbolic-functions");
	CHECK_I64(session_operand(&session, 2)->kind, CCD_OPERAND_LINKER_ARGUMENT);
	session_stop(&session);

	/* -D keeps its text whole, "=" included; -U undefines. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-DX= -DY=a=b -UZ a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.defines.count, 3);
	define = zc_vec_at(&session.options.defines, 0);
	CHECK_STR(define->text, "X=");
	define = zc_vec_at(&session.options.defines, 1);
	CHECK_STR(define->text, "Y=a=b");
	define = zc_vec_at(&session.options.defines, 2);
	CHECK_I64(define->undefine, 1);
	session_stop(&session);

	/* The ABI options: equal to the target's ABI, they do nothing. */
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mabi=lp64d a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -mabi=lp64 --target arm64 a.c");
}

/* Checks the -f options that change the meaning of the program: taken only when the target already does what they ask. */
static void
test_meaning_options(void)
{
	/* What the target does differently is refused, by the last word of its group. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -funsigned-char a.c", "plain char is signed");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -fsigned-char a.c", "plain char is unsigned");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -fsigned-char -funsigned-char a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -fshort-wchar a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -fshort-enums a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -fpack-struct=1 a.c", "packed");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -funsigned-bitfields a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -fsanitize=address a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -ftrapv a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -fexec-charset=EBCDIC-US a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -fwide-exec-charset=UTF-16 a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -fpcc-struct-return a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -freg-struct-return a.c", "not supported");

	/* What the target does already is taken, as are the words that undo a change. */
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -fsigned-char a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -funsigned-char a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -funsigned-char -fsigned-char a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -fno-short-wchar -fno-short-enums -fno-pack-struct -fsigned-bitfields -fcommon -fno-common -fwrapv -fvisibility=hidden -fno-sanitize=address a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -ftrapv -fwrapv a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -fexec-charset=utf-8 -finput-charset=UTF8 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -fwide-exec-charset=UTF-32LE a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target i386 -fpcc-struct-return a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -fsanitize-recover=all a.c");
}

/* Checks the level each -O word chooses and that the last one wins. */
static void
test_optimization_levels(void)
{
	static const struct {
		const char *line;
		int optimize;
		int level;
		int size;
	} rows[] = {
		{ "a.c", 1, 1, 0 },
		{ "-O0 a.c", 0, 0, 0 },
		{ "-O a.c", 1, 1, 0 },
		{ "-O1 a.c", 1, 1, 0 },
		{ "-Og a.c", 1, 1, 0 },
		{ "-O4 a.c", 1, 1, 0 },
		{ "-Ofoo a.c", 1, 1, 0 },
		{ "-O2 a.c", 1, 2, 0 },
		{ "-O3 a.c", 1, 2, 0 },
		{ "-Ofast a.c", 1, 2, 0 },
		{ "-Os a.c", 1, 2, 1 },
		{ "-Oz a.c", 1, 2, 1 },
		{ "-O 0 a.c", 0, 0, 0 },
		{ "-O 2 a.c", 1, 2, 0 },
		{ "-O s a.c", 1, 2, 1 },
		{ "-Os -O2 a.c", 1, 2, 0 },
		{ "-O2 -Os a.c", 1, 2, 1 },
		{ "-Os -O0 a.c", 0, 0, 0 },
		{ "-O0 -Os a.c", 1, 2, 1 },
		{ "-Os -O a.c", 1, 1, 0 },
		{ "-Os -O1 a.c", 1, 1, 0 }
	};
	struct session session;
	size_t index;
	int status;

	/* Each line parses to the level and the size flag its last -O gives. */
	for (index = 0; index < ZC_COUNTOF(rows); index++) {
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, rows[index].line);
		CHECK_I64(status, 0);
		if (session.options.optimize != rows[index].optimize ||
		    session.options.optimize_level != rows[index].level ||
		    session.options.optimize_size != rows[index].size)
			printf("  `%s': optimize %d level %d size %d\n", rows[index].line, session.options.optimize, session.options.optimize_level, session.options.optimize_size);
		CHECK_I64(session.options.optimize, rows[index].optimize);
		CHECK_I64(session.options.optimize_level, rows[index].level);
		CHECK_I64(session.options.optimize_size, rows[index].size);

		/* The passes are those of the level and the size flag. */
		CHECK_U64(session.options.passes, ir_passes_for(rows[index].level, rows[index].size));
		session_stop(&session);
	}
}

/* Checks -fzcc-pass=, -fno-zcc-pass=, -fzcc-opt-range= and -fzcc-opt-list: the sets, the order, the range and the refusals. */
static void
test_zcc_options(void)
{
	static const struct {
		const char *line;
		uint32_t passes;
	} rows[] = {
		{ "-fzcc-pass=slot-share -O2 a.c", IR_PASS_SLOT_SHARE | IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_LOOP_TEST | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS },
		{ "-O2 -fzcc-pass=slot-share a.c", IR_PASS_SLOT_SHARE | IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_LOOP_TEST | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS },
		/* A pass of the level is taken out, wherever the option is. */
		{ "-O1 a.c", 0 },
		{ "-O2 -fno-zcc-pass=push-saves a.c", IR_PASS_SHORT_BRANCH | IR_PASS_SLOT_SHARE | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_LOOP_TEST | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS },
		{ "-fno-zcc-pass=short-branch -O2 a.c", IR_PASS_PUSH_SAVES | IR_PASS_SLOT_SHARE | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_LOOP_TEST | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS },
		{ "-O2 -fno-zcc-pass=short-branch -fno-zcc-pass=push-saves a.c", IR_PASS_SLOT_SHARE | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_LOOP_TEST | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS },
		{ "-O2 -fno-zcc-pass=short-branch -fno-zcc-pass=push-saves -fno-zcc-pass=slot-share -fno-zcc-pass=const-arith -fno-zcc-pass=wide-copy -fno-zcc-pass=drop-extend -fno-zcc-pass=place -fno-zcc-pass=address -fno-zcc-pass=fold-load -fno-zcc-pass=loop-test -fno-zcc-pass=schedule -fno-zcc-pass=place-order -fno-zcc-pass=test-branch -fno-zcc-pass=rotate -fno-zcc-pass=wide-mul -fno-zcc-pass=compress a.c", 0 },
		{ "-Os a.c", IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_SLOT_SHARE | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_SIZE_INLINE | IR_PASS_NO_FUNCTION_ALIGN | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS },
		{ "-Os -fno-zcc-pass=size-inline -fno-zcc-pass=no-function-align a.c", IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_SLOT_SHARE | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS },
		{ "-O0 -fzcc-pass=slot-share a.c", IR_PASS_SLOT_SHARE },
		{ "-fno-zcc-pass=slot-share -O2 a.c", IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_LOOP_TEST | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS },
		{ "-Os -fno-zcc-pass=slot-share a.c", IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_SIZE_INLINE | IR_PASS_NO_FUNCTION_ALIGN | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS },
		{ "-fzcc-pass=place -fzcc-pass=address a.c", IR_PASS_PLACE | IR_PASS_ADDRESS },
		{ "-fzcc-pass=place -fno-zcc-pass=place a.c", 0 },
		{ "-fno-zcc-pass=place -fzcc-pass=place a.c", IR_PASS_PLACE },
		{ "-fzcc-pass=place -fno-zcc-pass=address a.c", IR_PASS_PLACE },
		{ "-fno-zcc-pass=fold-load a.c", 0 },
		{ "-fzcc-pass=short-branch -fzcc-pass=push-saves -fzcc-pass=size-inline -fzcc-pass=no-function-align -fzcc-pass=slot-share -fzcc-pass=const-arith a.c",
		  IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_SIZE_INLINE | IR_PASS_NO_FUNCTION_ALIGN | IR_PASS_SLOT_SHARE | IR_PASS_CONST_ARITH },
		{ "-fzcc-pass=copy-target -fzcc-pass=wide-copy -fzcc-pass=drop-extend -fzcc-pass=place -fzcc-pass=address -fzcc-pass=fold-load -fzcc-pass=loop-test -fzcc-pass=schedule -fzcc-pass=place-order -fzcc-pass=test-branch -fzcc-pass=rotate -fzcc-pass=wide-mul -fzcc-pass=compress a.c",
		  IR_PASS_COPY_TARGET | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_LOOP_TEST | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS }
	};
	static const struct {
		const char *word;
		uint32_t first;
		uint32_t last;
	} ranges[] = {
		{ "-fzcc-opt-range=0-0 a.c", 0, 0 },
		{ "-fzcc-opt-range=1-1 a.c", 1, 1 },
		{ "-fzcc-opt-range=5-2 a.c", 5, 2 },
		{ "-fzcc-opt-range=1-4294967295 a.c", 1, 4294967295U },
		{ "-fzcc-opt-range=2-3 -fzcc-opt-range=7-9 a.c", 7, 9 }
	};
	static const char *const bad_ranges[] = {
		"-fzcc-opt-range= a.c",
		"-fzcc-opt-range=3 a.c",
		"-fzcc-opt-range=1- a.c",
		"-fzcc-opt-range=-2 a.c",
		"-fzcc-opt-range=1-2-3 a.c",
		"-fzcc-opt-range=a-b a.c",
		"-fzcc-opt-range=1-4294967296 a.c",
		"-fzcc-opt-range=99999999999999999999-1 a.c"
	};
	struct session session;
	size_t index;
	int status;

	/* The sets, whatever the place of -O. */
	for (index = 0; index < ZC_COUNTOF(rows); index++) {
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, rows[index].line);
		CHECK_I64(status, 0);
		if (session.options.passes != rows[index].passes)
			printf("  `%s': passes %lx\n", rows[index].line, (unsigned long)session.options.passes);
		CHECK_U64(session.options.passes, rows[index].passes);
		session_stop(&session);
	}

	/* The default: every function and no list. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.opt_first, 1);
	CHECK_U64(session.options.opt_last, 0xffffffffU);
	CHECK_I64(session.options.opt_list, 0);
	session_stop(&session);

	/* The ranges, the last word winning. */
	for (index = 0; index < ZC_COUNTOF(ranges); index++) {
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, ranges[index].word);
		CHECK_I64(status, 0);
		CHECK_U64(session.options.opt_first, ranges[index].first);
		CHECK_U64(session.options.opt_last, ranges[index].last);
		session_stop(&session);
	}

	/* The list is a switch. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-fzcc-opt-list a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.opt_list, 1);
	session_stop(&session);

	/* What is no range, and what names no pass, is refused. */
	for (index = 0; index < ZC_COUNTOF(bad_ranges); index++)
		expect_usage_error(CCD_UTILITY_CC, bad_ranges[index], "bad range");
	expect_usage_error(CCD_UTILITY_CC, "-fzcc-pass=nothing a.c", "unknown pass `nothing' for -fzcc-pass=");
	expect_usage_error(CCD_UTILITY_CC, "-fzcc-pass= a.c", "unknown pass");
	expect_usage_error(CCD_UTILITY_CC, "-fno-zcc-pass=slot a.c", "unknown pass `slot' for -fno-zcc-pass=");
}

/* Checks -fvisibility=: the four ELF visibilities, the last one winning, and nothing else. */
static void
test_visibility_option(void)
{
	struct session session;
	int status;

	/* Without the option the definitions keep the default visibility. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.default_visibility, ZC_STV_DEFAULT);
	session_stop(&session);

	/* Each value names its visibility. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -fvisibility=hidden a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.default_visibility, ZC_STV_HIDDEN);
	session_stop(&session);

	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -fvisibility=protected a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.default_visibility, ZC_STV_PROTECTED);
	session_stop(&session);

	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -fvisibility=internal a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.default_visibility, ZC_STV_INTERNAL);
	session_stop(&session);

	/* The last one wins. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -fvisibility=hidden -fvisibility=default a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.default_visibility, ZC_STV_DEFAULT);
	session_stop(&session);

	/* The C++ option of the family is still taken and changes nothing. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -fvisibility-inlines-hidden a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.default_visibility, ZC_STV_DEFAULT);
	session_stop(&session);

	/* Any other value is refused. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -fvisibility=bogus a.c", "unknown visibility");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -fvisibility= a.c", "unknown visibility");
}

/* Checks -ffunction-sections and -fdata-sections and their -fno- words: off by default, the last word of a pair wins, each pair alone. */
static void
test_section_options(void)
{
	static const struct {
		const char *line;
		int functions;
		int data;
	} cases[] = {
		{ "--sysroot=/s a.c", 0, 0 },
		{ "--sysroot=/s -ffunction-sections a.c", 1, 0 },
		{ "--sysroot=/s -fdata-sections a.c", 0, 1 },
		{ "--sysroot=/s -ffunction-sections -fdata-sections a.c", 1, 1 },
		{ "--sysroot=/s -ffunction-sections -fno-function-sections a.c", 0, 0 },
		{ "--sysroot=/s -fdata-sections -fno-data-sections a.c", 0, 0 },
		{ "--sysroot=/s -fno-function-sections -ffunction-sections a.c", 1, 0 },
		{ "--sysroot=/s -fno-data-sections -fdata-sections a.c", 0, 1 }
	};
	struct session session;
	size_t index;
	int status;

	/* Each line is parsed and the two switches are read. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, cases[index].line);
		CHECK_I64(status, 0);
		if (session.options.function_sections != cases[index].functions || session.options.data_sections != cases[index].data)
			printf("  `%s' gives %d %d\n", cases[index].line, session.options.function_sections, session.options.data_sections);
		CHECK_I64(session.options.function_sections, cases[index].functions);
		CHECK_I64(session.options.data_sections, cases[index].data);
		session_stop(&session);
	}
}

/* Checks -Wframe-larger-than=: a decimal number of bytes, the last word wins against -Wno-frame-larger-than, anything else refused. */
static void
test_frame_limit_option(void)
{
	static const struct {
		const char *line;
		int given;
		uint64_t limit;
		int error;
	} cases[] = {
		{ "--sysroot=/s a.c", 0, 0, 0 },
		{ "--sysroot=/s -Wframe-larger-than=0 a.c", 1, 0, 0 },
		{ "--sysroot=/s -Wframe-larger-than=8192 a.c", 1, 8192, 0 },
		{ "--sysroot=/s -Wframe-larger-than=18446744073709551615 a.c", 1, ~(uint64_t)0, 0 },
		{ "--sysroot=/s -Wframe-larger-than=8 -Wframe-larger-than=16 a.c", 1, 16, 0 },
		{ "--sysroot=/s -Wframe-larger-than=8 -Wno-frame-larger-than a.c", 0, 0, 0 },
		{ "--sysroot=/s -Wno-frame-larger-than -Wframe-larger-than=8 a.c", 1, 8, 0 },
		{ "--sysroot=/s -Wframe-larger-than=8 -Wno-frame-larger-than= a.c", 0, 0, 0 },
		{ "--sysroot=/s -Werror=frame-larger-than=64 a.c", 1, 64, 1 },
		{ "--sysroot=/s -Werror=frame-larger-than=64 -Wframe-larger-than=128 -Wno-error a.c", 1, 128, 1 },
		{ "--sysroot=/s -Werror=frame-larger-than=64 -Wno-frame-larger-than a.c", 0, 0, 0 },
		{ "--sysroot=/s -Werror=frame-larger-than=64 -Wno-frame-larger-than= -Wframe-larger-than=8 a.c", 1, 8, 0 },
		{ "--sysroot=/s -Werror=frame-larger-than=64 -Wno-error=frame-larger-than a.c", 1, 64, 0 },
		{ "--sysroot=/s -Werror=frame-larger-than=64 -Wno-error=frame-larger-than= a.c", 1, 64, 0 },
		{ "--sysroot=/s -Werror=frame-larger-than=64 -Wno-error=frame-larger-than -Werror=frame-larger-than=32 a.c", 1, 32, 1 }
	};
	static const char *const refused[] = {
		"--sysroot=/s -Wframe-larger-than= a.c",
		"--sysroot=/s -Wframe-larger-than=abc a.c",
		"--sysroot=/s -Wframe-larger-than=0x10 a.c",
		"--sysroot=/s -Wframe-larger-than=8k a.c",
		"--sysroot=/s -Wframe-larger-than=-1 a.c",
		"--sysroot=/s -Wframe-larger-than=18446744073709551616 a.c",
		"--sysroot=/s -Werror=frame-larger-than= a.c",
		"--sysroot=/s -Werror=frame-larger-than=abc a.c"
	};
	struct session session;
	size_t index;
	int status;

	/* Each line is parsed and the limit is read. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, cases[index].line);
		CHECK_I64(status, 0);
		CHECK_I64(session.options.has_frame_limit, cases[index].given);
		if (cases[index].given)
			CHECK_U64(session.options.frame_limit, cases[index].limit);
		CHECK_I64(session.options.frame_limit_is_error, cases[index].error);
		session_stop(&session);
	}

	/* A value that is not a number of bytes is refused, and so is the option without one. */
	for (index = 0; index < ZC_COUNTOF(refused); index++)
		expect_usage_error(CCD_UTILITY_CC, refused[index], "bad value");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -Wframe-larger-than=abc a.c", "-Wframe-larger-than=");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -Werror=frame-larger-than=abc a.c", "-Werror=frame-larger-than=");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -Wno-frame-larger-than=5 a.c", "does not take a value");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -Wframe-larger-than a.c", "needs a number");
}

/* Checks the command lines that are refused. */
static void
test_usage_errors(void)
{
	/* An option no table row has. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -bogus a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -Mx a.c", "unknown option");

	/* An option without its argument. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s a.c -o", "needs an argument");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s a.c -D", "needs an argument");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s a.c -I", "needs an argument");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s a.c -l", "needs an argument");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s a.c -Xlinker", "needs an argument");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s a.c -u", "needs an argument");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s a.c -e", "needs an argument");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s a.c --target", "needs an argument");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s a.c -B", "needs an argument");

	/* Values no option accepts. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -std=gnu2y a.c", "unknown language standard");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -std=gnu++17 a.c", "unknown language standard");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -x fortran a.c", "unknown language");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target nosuch a.c", "unknown target");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target=-unknown a.c", "unknown target");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -B foo a.c", "dynamic or static");

	/* Targets the tools do not make code for. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -m32 a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -msoft-float a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -mfoo a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mabi=lp64d a.c", "ABI");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mabi=lp64d a.c", "ABI");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mabi=lp64f a.c", "ABI");

	/* A dynamic program is always position independent; -no-pie is allowed with -static in either order. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -no-pie a.c", "-no-pie");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -no-pie -static a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -static -no-pie a.c");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -static -no-pie -pie a.c", "-no-pie");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -shared -no-pie -o x.so a.c", "-no-pie");

	/* The object of -r is no program, and without a link there is none: -no-pie is no matter then. */
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -r -no-pie a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -no-pie -r a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -c -no-pie a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -no-pie -c a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -E -no-pie a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -S -no-pie a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -fsyntax-only -no-pie a.c");

	/* A run-time directory cannot hold the separators of DT_RUNPATH. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -R a:b a.c", "must not contain");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -R a$b a.c", "must not contain");

	/* A command needs at least one file operand; -v alone only shows the version. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s", "no input files");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -lm", "no input files");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -c -o x.o", "no input files");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -v");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -v -lm", "no input files");

	/* cc reads the standard input with -E or -x; the POSIX utilities do not take it. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -", "-E or -x");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -c -", "-E or -x");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -E -");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s - -E");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -x c -c -");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -x none -c -", "-E or -x");
	expect_usage_error(CCD_UTILITY_C17, "--sysroot=/s -E -", "standard input");
	expect_usage_error(CCD_UTILITY_C89, "--sysroot=/s -E -", "standard input");

	/* One output name cannot name several outputs. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -c -o x a.c b.c", "-o cannot be used");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -S -o x a.c b.c", "-o cannot be used");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -E -o x a.c b.c", "-o cannot be used");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -c -o x a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -c a.c b.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -o x a.c b.c");

	/* Of several stops the earliest stage counts, in any order. */
	expect_mode(CCD_UTILITY_CC, "-c -c a.c", CCD_MODE_COMPILE);
	expect_mode(CCD_UTILITY_CC, "-c -S a.c", CCD_MODE_ASSEMBLY);
	expect_mode(CCD_UTILITY_CC, "-S -c a.c", CCD_MODE_ASSEMBLY);
	expect_mode(CCD_UTILITY_CC, "-E -c a.c", CCD_MODE_PREPROCESS);
	expect_mode(CCD_UTILITY_CC, "-c -E a.c", CCD_MODE_PREPROCESS);
	expect_mode(CCD_UTILITY_CC, "-S -E -c a.c", CCD_MODE_PREPROCESS);
	expect_mode(CCD_UTILITY_CC, "-c a.c -MM", CCD_MODE_PREPROCESS);
	expect_mode(CCD_UTILITY_CC, "-M -c a.c", CCD_MODE_PREPROCESS);
	expect_mode(CCD_UTILITY_CC, "-c -S -fsyntax-only a.c", CCD_MODE_SYNTAX);
	expect_mode(CCD_UTILITY_CC, "-c -fsyntax-only -E a.c", CCD_MODE_PREPROCESS);
	expect_mode(CCD_UTILITY_C17, "-c -E a.c", CCD_MODE_PREPROCESS);
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -E -c -o x a.c");

	/* A shared object needs a name; a library or a linker word with -c is no matter. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -shared a.c", "needs a name");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -G a.c", "needs a name");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -shared -o x.so a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -c -lm -Wl,-z,now a.c");
	{
		struct session unused;

		/* The options of the link are left alone without a word when the link is not done, so that -Werror does not fail. */
		session_start(&unused, CCD_UTILITY_CC);
		CHECK_I64(session_parse(&unused, "--sysroot=/s -Werror -c -lm -L/x -Wl,-z,now -Xlinker --as-needed -rdynamic a.c"), 0);
		CHECK_I64(ccd_finish_options(&unused.options, &unused.diag), 0);
		CHECK_U64(unused.diag.warning_count, 0);
		CHECK_U64(unused.diag.error_count, 0);
		session_stop(&unused);
	}
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -lm a.c");

	/* -r makes one object of the inputs, not a shared object; without the link both words are no matter. */
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -r a.o b.o");
	expect_accepted(CCD_UTILITY_CC, "-nostdinc -r -o c.o a.o b.o");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -r -static -o c.o a.o");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -r -pie -o c.o a.o");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -r -shared -c a.c");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -r -shared -o c.o a.o", "-r cannot be used with -shared");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -G -r -o c.o a.o", "-r cannot be used with -shared");

	/* An object needs neither a run-time loader nor position independent code. */
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target m68k -r -o c.o a.o");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target m68k -r -pie -o c.o a.o");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target i386 -r -pie -fno-pic -o c.o a.o");
}

/* Checks the CPU options: arm64 and riscv64 take what their code runs on, every other target takes any value. */
static void
test_cpu_options(void)
{
	struct session session;
	int status;

	/* Values the arm64 and riscv64 code runs on, in either order against --target, and -mtune= of any value. */
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8.2-a+crypto a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv9-a a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8.9-a a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv9.5-a a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a+crc+aes a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=cortex-a72 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv9-a+sve2-aes+crypto a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=cortex-a76+rcpc+dotprod a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gc_sstc a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gc_xtheadba a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gc_zicsr2p0_zifencei2p0 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64imafdp a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64i9p9mafd a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=cortex-a76+crc a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=generic a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=neoverse-n1 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mtune=anything a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mtune=cortex-a8 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gc a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64imafdc a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64g_zba_zbb a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64imafd a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64i2p1mafdc a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64imafdc_zicsr_zifencei a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gcv a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64g2p0 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=sifive-u74 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=generic-rv64 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=spacemit-x60 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mtune=anything a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -march=x86-64 -mcpu=whatever -mtune=x a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -march=rv64gc --target riscv64 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -mcpu=cortex-a72 --target arm64 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=generic-rv64 -march=rv64gc -march=rv64imafdc a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=sukuna a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mtune=sukuna a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64g -mcpu=sukuna a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=sukuna -mabi=lp64 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gc -march=rv64g -mcpu=sukuna a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=sukuna -mcpu=sifive-u74 -march=rv64gc a.c");

	/* Values the code does not run on, or that are not of the target at all. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=rv64gc a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv7-a a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a+nofp a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a+nosimd a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a+crc+nofp a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a+ a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a++crc a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a+CRC a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a+A a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8.10-a a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv9.6-a a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march= a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-ax a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=cortex-a8 a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=native a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=sifive-u74 a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=cortex-a72+nofp a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=cortex-a72+ a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=cortex-a7 a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=cortex-a72x a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv32gc a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv60gc a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64e a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64imac a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64ima a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64imafc a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64imadc a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64iafdc a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64imfdc a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64i a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=RV64GC a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gc_ a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64g__zba a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64g_abc a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gc+x a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march= a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64 a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=armv8-a a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=cortex-a72 a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=generic a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=native a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=sifive-u74+c a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -march=armv8-a -march=rv64gc a.c", "architecture");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gc -march=rv64ima a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=sifive-u74 -mcpu=nosuch a.c", "CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64gc -mcpu=sukuna a.c", "-march=rv64gc has the compressed instructions, which -mcpu=sukuna does not run");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcpu=sukuna -march=rv64gc a.c", "-march=rv64gc has the compressed instructions, which -mcpu=sukuna does not run");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -march=rv64imafd_zca -mcpu=sukuna a.c", "compressed instructions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcpu=sukuna a.c", "CPU");

	/* The message names the option, the value and the target. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target riscv64 -march=rv64imac a.c");
	CHECK_I64(status, -1);
	CHECK_I64(session_log_has(&session, "-march=rv64imac"), 1);
	CHECK_I64(session_log_has(&session, "riscv64"), 1);
	CHECK_I64(session.diag.error_count, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target arm64 -mcpu=native a.c");
	CHECK_I64(status, -1);
	CHECK_I64(session_log_has(&session, "-mcpu=native"), 1);
	CHECK_I64(session_log_has(&session, "arm64"), 1);
	CHECK_I64(session.diag.error_count, 1);
	session_stop(&session);

	/* Every bad value is reported, not only the first. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target arm64 -march=armv7-a -mcpu=native a.c");
	CHECK_I64(status, -1);
	CHECK_I64(session.diag.error_count, 2);
	session_stop(&session);

	/* The target is not changed and no feature is set by the values. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target riscv64 -march=rv64gc -mcpu=sifive-u74 a.c");
	CHECK_I64(status, 0);
	CHECK(session.options.target == &zc_target_riscv64);
	CHECK_U64(session.options.features, 0);
	session_stop(&session);
}

/* Checks that a command line leaves exactly the features of a riscv64 compile. */
static void
expect_riscv64_features(
	const char *words,
	unsigned features)
{
	struct session session;
	char line[512];
	int status;

	/* The words after the sysroot and the target. */
	snprintf(line, sizeof(line), "--sysroot=/s --target riscv64 %s a.c", words);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, line);
	CHECK_I64(status, 0);
	if (session.options.features != features)
		printf("  the features of `%s'\n", words);
	CHECK_U64(session.options.features, features);
	session_stop(&session);
}

/* Checks which riscv64 command lines keep the compressed instructions out. */
static void
test_riscv64_compressed_choice(void)
{
	/* The last -march= decides: c, or a name that starts with zc, allows them. */
	expect_riscv64_features("-march=rv64g", ZC_FEAT_RISCV_NO_C);
	expect_riscv64_features("-march=rv64gc", 0);
	expect_riscv64_features("-march=rv64imafd_zca", 0);
	expect_riscv64_features("-march=rv64gzicsr", ZC_FEAT_RISCV_NO_C);
	expect_riscv64_features("-march=rv64gzcb", 0);
	expect_riscv64_features("-march=rv64g_zicsr", ZC_FEAT_RISCV_NO_C);
	expect_riscv64_features("-march=rv64g -march=rv64gc", 0);
	expect_riscv64_features("-march=rv64gc -march=rv64g", ZC_FEAT_RISCV_NO_C);
	expect_riscv64_features("-march=rv64i2p1mafd", ZC_FEAT_RISCV_NO_C);
	expect_riscv64_features("-march=rv64imafd2p0c2p0", 0);

	/* Without -march= the last -mcpu= decides; without either they are allowed. */
	expect_riscv64_features("", 0);
	expect_riscv64_features("-mcpu=sukuna", ZC_FEAT_RISCV_NO_C);
	expect_riscv64_features("-mcpu=sifive-u74", 0);
	expect_riscv64_features("-mcpu=sukuna -mcpu=sifive-u74", 0);
	expect_riscv64_features("-mcpu=sifive-u74 -mcpu=sukuna", ZC_FEAT_RISCV_NO_C);
	expect_riscv64_features("-mtune=sukuna", 0);
	expect_riscv64_features("-march=rv64g -mcpu=sifive-u74", ZC_FEAT_RISCV_NO_C);
	expect_riscv64_features("-mcpu=sukuna -mabi=lp64", ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY | ZC_FEAT_RISCV_NO_C);
}

/* Checks that a command line leaves the CPU the instructions of a compile are ordered for. */
static void
expect_riscv64_tune(
	const char *words,
	enum zc_tune tune)
{
	struct session session;
	char line[512];
	int status;

	/* The words after the sysroot and the target. */
	snprintf(line, sizeof(line), "--sysroot=/s --target riscv64 %s a.c", words);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, line);
	CHECK_I64(status, 0);
	if (session.options.tune != tune)
		printf("  the CPU of `%s'\n", words);
	CHECK_I64(session.options.tune, tune);
	session_stop(&session);
}

/* Checks which command lines choose the CPU the instructions are ordered for. */
static void
test_riscv64_tune_choice(void)
{
	struct session session;
	int status;

	/* -mcpu= or -mtune= of the CPU with issue rules chooses them, and no other CPU does. */
	expect_riscv64_tune("", ZC_TUNE_NONE);
	expect_riscv64_tune("-mcpu=sukuna", ZC_TUNE_SUKUNA);
	expect_riscv64_tune("-mtune=sukuna", ZC_TUNE_SUKUNA);
	expect_riscv64_tune("-mcpu=sifive-u74", ZC_TUNE_NONE);
	expect_riscv64_tune("-mcpu=generic-rv64", ZC_TUNE_NONE);
	expect_riscv64_tune("-mtune=spacemit-x60", ZC_TUNE_NONE);

	/* -mtune= decides over -mcpu=, wherever the two are on the line. */
	expect_riscv64_tune("-mcpu=sukuna -mtune=generic-rv64", ZC_TUNE_NONE);
	expect_riscv64_tune("-mtune=generic-rv64 -mcpu=sukuna", ZC_TUNE_NONE);
	expect_riscv64_tune("-mcpu=generic-rv64 -mtune=sukuna", ZC_TUNE_SUKUNA);
	expect_riscv64_tune("-mtune=sukuna -mcpu=generic-rv64", ZC_TUNE_SUKUNA);

	/* Of two words of one option the last wins. */
	expect_riscv64_tune("-mtune=sukuna -mtune=generic-rv64", ZC_TUNE_NONE);
	expect_riscv64_tune("-mtune=generic-rv64 -mtune=sukuna", ZC_TUNE_SUKUNA);
	expect_riscv64_tune("-mcpu=sukuna -mcpu=sifive-u74", ZC_TUNE_NONE);
	expect_riscv64_tune("-mcpu=sifive-u74 -mcpu=sukuna", ZC_TUNE_SUKUNA);

	/* A -mtune= of no CPU is accepted and chooses none, even beside a -mcpu= that would. */
	expect_riscv64_tune("-mtune=anything", ZC_TUNE_NONE);
	expect_riscv64_tune("-mcpu=sukuna -mtune=anything", ZC_TUNE_NONE);
	expect_riscv64_tune("-march=rv64g -mtune=sukuna", ZC_TUNE_SUKUNA);

	/* The other targets have no CPU to order for. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target arm64 -mtune=sukuna a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.tune, ZC_TUNE_NONE);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target x86_64 -mtune=sukuna a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.tune, ZC_TUNE_NONE);
	session_stop(&session);
}

/* Checks the defaults of c89 and the difference between it and cc. */
static void
test_c89_defaults(void)
{
	struct session session;
	int status;

	/* c89 warns about extensions by default, cc does not; both take _Bool as an extension. */
	session_start(&session, CCD_UTILITY_C89);
	CHECK_I64(session.options.pedantic, 1);
	CHECK_I64(session.options.allow_bool, 1);
	CHECK_I64(session.options.standard, PP_STD_C89);
	CHECK_I64(session.options.utility, CCD_UTILITY_C89);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	CHECK_I64(session.options.pedantic, 0);
	CHECK_I64(session.options.allow_bool, 1);
	CHECK_I64(session.options.standard, PP_STD_C17);
	CHECK_I64(session.options.utility, CCD_UTILITY_CC);
	session_stop(&session);

	/* The utilities of the later standards start in their own language. */
	session_start(&session, CCD_UTILITY_C99);
	CHECK_I64(session.options.standard, PP_STD_C99);
	CHECK_I64(session.options.pedantic, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_C17);
	CHECK_I64(session.options.standard, PP_STD_C17);
	session_stop(&session);

	/* c89 takes -std= only for C90, and the options of cc are accepted by it as well. */
	session_start(&session, CCD_UTILITY_C89);
	status = session_parse(&session, "-std=c99 a.c");
	CHECK_I64(status, -1);
	CHECK_I64(session_log_has(&session, "not accepted by c89"), 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_C89);
	status = session_parse(&session, "-std=c17 a.c");
	CHECK_I64(status, -1);
	session_stop(&session);
	expect_accepted(CCD_UTILITY_C89, "--sysroot=/s -std=c89 a.c");
	expect_accepted(CCD_UTILITY_C89, "--sysroot=/s -std=c90 a.c");
	expect_accepted(CCD_UTILITY_C89, "--sysroot=/s -std=iso9899:1990 a.c");
	expect_accepted(CCD_UTILITY_C89, "--sysroot=/s -ansi -static -fPIC -Wall -o x a.c");
	session_start(&session, CCD_UTILITY_C89);
	status = session_parse(&session, "-c -pedantic a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.pedantic, 1);
	session_stop(&session);

	/* -Wno-pedantic turns the warnings off, and -Wpedantic is -pedantic. */
	session_start(&session, CCD_UTILITY_C89);
	status = session_parse(&session, "-c -pedantic-errors -Wno-pedantic a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.pedantic, 0);
	CHECK_I64(session.options.pedantic_errors, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-c -Wpedantic a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.pedantic, 1);
	CHECK_I64(session.options.pedantic_errors, 0);
	session_stop(&session);
}

/* Checks that the finish of the options accepts C99 and C17, which the front end translates. */
static void
test_std_c99_c17_accepted(void)
{
	struct session session;
	int status;

	/* cc takes -std=c99 and the finish accepts it. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -std=c99 a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	session_stop(&session);

	/* cc takes -std=c17 and the finish accepts it too. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -std=c17 a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C17);
	session_stop(&session);

	/* The c17 and c99 utilities finish with their own standard. */
	expect_accepted(CCD_UTILITY_C17, "--sysroot=/s a.c");
	expect_accepted(CCD_UTILITY_C99, "--sysroot=/s a.c");
	expect_accepted(CCD_UTILITY_C17, "--sysroot=/s -std=c18 a.c");

	/* C89 in any of its names is supported. */
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -std=c90 a.c");
}

/* Checks that c99 and c17 refuse -ansi, which selects C90, as they refuse -std=c89, and that cc and c89 take it. */
static void
test_ansi_refused_by_later_utilities(void)
{
	struct session session;
	int status;

	/* c99 and c17 are usage errors with their own message. */
	session_start(&session, CCD_UTILITY_C99);
	status = session_parse(&session, "-ansi a.c");
	CHECK_I64(status, -1);
	CHECK_I64(session_log_has(&session, "-ansi is not accepted by c99"), 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_C17);
	status = session_parse(&session, "-ansi a.c");
	CHECK_I64(status, -1);
	CHECK_I64(session_log_has(&session, "-ansi is not accepted by c17"), 1);
	session_stop(&session);

	/* The refusal does not depend on the place of the option. */
	session_start(&session, CCD_UTILITY_C17);
	status = session_parse(&session, "-c a.c -ansi");
	CHECK_I64(status, -1);
	session_stop(&session);

	/* cc and c89 still take it and select C90. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-std=c17 -ansi a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.standard, PP_STD_C89);
	session_stop(&session);
	expect_accepted(CCD_UTILITY_C89, "--sysroot=/s -ansi a.c");
}

/* Checks that a cross driver (built without __ZEDBSD__) needs --sysroot, and that --target is decided. */
static void
test_sysroot_required(void)
{
	struct session session;
	int status;

#if defined(__ZEDBSD__)
	/* A program for zedBSD uses the root of the running system. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK_STR(session.options.sysroot, "");
	session_stop(&session);
#else
	/* The host's headers must not be taken for the target's: without --sysroot the command is refused. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-c a.c");
	CHECK_I64(status, 0);
	CHECK(session.options.sysroot == NULL);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, -1);
	CHECK_I64(session_log_has(&session, "--sysroot is required"), 1);
	session_stop(&session);

	/* A cross target is refused without --sysroot as well, whatever this host's CPU is. */
	expect_usage_error(CCD_UTILITY_CC, "--target arm64 -c a.c", "--sysroot is required");
	expect_usage_error(CCD_UTILITY_CC, "--target riscv64 -c a.c", "--sysroot is required");

	/* A command that reads none of the target's files needs no sysroot; one that reads any does. */
	expect_accepted(CCD_UTILITY_CC, "--target arm64 -nostdinc -c a.c");
	expect_accepted(CCD_UTILITY_CC, "--target riscv64 -nostdinc -S a.c");
	expect_accepted(CCD_UTILITY_CC, "--target x86_64 -nostdinc -nostdlib a.c -o a");
	expect_accepted(CCD_UTILITY_CC, "--target riscv64 -nostdlibinc -c a.c");
	expect_accepted(CCD_UTILITY_CC, "--target arm64 -nostdlibinc -S a.c");
	expect_accepted(CCD_UTILITY_CC, "--target x86_64 -nostdlibinc -E a.c");
	expect_accepted(CCD_UTILITY_CC, "--target x86_64 -nostdlibinc -nostdlib a.c -o a");
	expect_usage_error(CCD_UTILITY_CC, "--target x86_64 -nostdlibinc a.c -o a", "--sysroot is required");
	expect_usage_error(CCD_UTILITY_CC, "--target x86_64 -nostdlibinc -nostdlib a.c -lc -o a", "--sysroot is required");
	expect_usage_error(CCD_UTILITY_CC, "--target x86_64 -nostdinc -nostartfiles a.c -o a", "--sysroot is required");
	expect_usage_error(CCD_UTILITY_CC, "--target x86_64 -nostdinc -nodefaultlibs a.c -o a", "--sysroot is required");
	expect_usage_error(CCD_UTILITY_CC, "--target x86_64 -nostdinc -nostdlib a.c -lc -o a", "--sysroot is required");
	expect_usage_error(CCD_UTILITY_CC, "--target x86_64 -nostdlib a.c -o a", "--sysroot is required");

	/* With it the command is accepted and the sysroot is kept as given. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK_STR(session.options.sysroot, "/s");
	session_stop(&session);

	/* An empty sysroot is the root of the system; it counts as given. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot= -c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK_STR(session.options.sysroot, "");
	session_stop(&session);
#endif

	/* The target the command line names stays; without one the host's is taken when it has a back end. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target arm64 -c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK(session.options.target == &zc_target_arm64);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	if (zc_target_default() != NULL) {
		CHECK_I64(status, 0);
		CHECK(session.options.target == zc_target_default());
	} else {
		CHECK_I64(status, -1);
	}
	session_stop(&session);

	/* SOURCE_DATE_EPOCH: a number of seconds is taken as it is. */
	setenv("SOURCE_DATE_EPOCH", "1799999999", 1);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK_I64(session.options.has_source_epoch, 1);
	CHECK_I64(session.options.source_epoch, 1799999999L);
	CHECK_I64(session_log_has(&session, "SOURCE_DATE_EPOCH"), 0);
	session_stop(&session);

	/* Anything that is not a plain number (or does not fit) is left out with a warning, and the command still works. */
	setenv("SOURCE_DATE_EPOCH", "17x", 1);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK_I64(session.options.has_source_epoch, 0);
	CHECK_I64(session_log_has(&session, "SOURCE_DATE_EPOCH"), 1);
	session_stop(&session);
	setenv("SOURCE_DATE_EPOCH", "99999999999999999999999", 1);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK_I64(session.options.has_source_epoch, 0);
	CHECK_I64(session_log_has(&session, "SOURCE_DATE_EPOCH"), 1);
	session_stop(&session);
	setenv("SOURCE_DATE_EPOCH", "", 1);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK_I64(session.options.has_source_epoch, 0);
	CHECK_I64(session_log_has(&session, "SOURCE_DATE_EPOCH"), 1);
	session_stop(&session);
	unsetenv("SOURCE_DATE_EPOCH");
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s -c a.c");
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);
	CHECK_I64(session.options.has_source_epoch, 0);
	session_stop(&session);
}

/* Checks the target's paths under a sysroot. */
static void
test_target_paths(void)
{
	struct session session;
	struct ccd_target_paths paths;
	int status;

	/* Every path is the sysroot followed by the layout of the development files; the loader is not under the sysroot. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target x86_64 a.c");
	CHECK_I64(status, 0);
	status = ccd_target_paths(&session.options, &paths);
	CHECK_I64(status, 0);
	CHECK_STR(paths.include_dir, "/s/usr/include");
	CHECK_STR(paths.library_dirs[0], "/s/usr/lib");
	CHECK_STR(paths.library_dirs[1], "/s/lib");
	CHECK_STR(paths.crt_static, "/s/usr/lib/crt0.o");
	CHECK_STR(paths.crt_dynamic, "/s/usr/lib/crt1.o");
	CHECK_STR(paths.static_libraries[0], "/s/usr/lib/libm.a");
	CHECK_STR(paths.static_libraries[1], "/s/usr/lib/libc.a");
	CHECK_STR(paths.static_libraries[2], "/s/usr/lib/libzedbsd-compiler-rt.a");
	CHECK_STR(paths.static_libraries[3], "/s/usr/lib/libclang_rt.builtins.a");
	CHECK_STR(paths.shared_libc, "/s/usr/lib/libc.so");
	CHECK_STR(paths.interpreter, "/lib/ld.so");
	CHECK_U64(paths.stack_size, 0x100000);
	ccd_target_paths_release();
	session_stop(&session);

	/* A sysroot that has the zedBSD runtime archive links it; one that has not (above, /s) falls back to the toolchain's copy. */
	{
		char sysroot_option[PATH_MAX_TEST + 32];
		char archive_path[PATH_MAX_TEST];
		char expected[PATH_MAX_TEST];

		make_directory_in_run("rt-sysroot");
		make_directory_in_run("rt-sysroot/usr");
		make_directory_in_run("rt-sysroot/usr/lib");
		write_file_in_run("rt-sysroot/usr/lib/libzedbsd-builtins.a", "!<arch>\n");
		snprintf(archive_path, sizeof(archive_path), "%s/rt-sysroot", run_directory);
		snprintf(sysroot_option, sizeof(sysroot_option), "--sysroot=%s a.c", archive_path);
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, sysroot_option);
		CHECK_I64(status, 0);
		status = ccd_target_paths(&session.options, &paths);
		CHECK_I64(status, 0);
		snprintf(expected, sizeof(expected), "%s/usr/lib/libzedbsd-builtins.a", archive_path);
		CHECK_STR(paths.static_libraries[3], expected);
		ccd_target_paths_release();
		session_stop(&session);
	}

	/* A trailing slash of the sysroot is not doubled. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s/ a.c");
	CHECK_I64(status, 0);
	ccd_target_paths(&session.options, &paths);
	CHECK_STR(paths.include_dir, "/s/usr/include");
	CHECK_STR(paths.crt_static, "/s/usr/lib/crt0.o");
	ccd_target_paths_release();
	session_stop(&session);

	/* The root of the running system has an empty sysroot. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot= a.c");
	CHECK_I64(status, 0);
	ccd_target_paths(&session.options, &paths);
	CHECK_STR(paths.include_dir, "/usr/include");
	CHECK_STR(paths.library_dirs[1], "/lib");
	CHECK_STR(paths.shared_libc, "/usr/lib/libc.so");
	CHECK_STR(paths.interpreter, "/lib/ld.so");
	ccd_target_paths_release();
	session_stop(&session);

	/* The other targets have the same layout and the same loader. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/r --target riscv64 a.c");
	CHECK_I64(status, 0);
	ccd_target_paths(&session.options, &paths);
	CHECK_STR(paths.crt_dynamic, "/r/usr/lib/crt1.o");
	CHECK_STR(paths.interpreter, "/lib/ld.so");
	ccd_target_paths_release();
	session_stop(&session);
}

/* Checks the search of -l names and of -l:file names. */
static void
test_find_library(void)
{
	struct session session;
	char first[PATH_MAX_TEST];
	char second[PATH_MAX_TEST];
	char sysroot[PATH_MAX_TEST];
	char expected[PATH_MAX_TEST];
	char line[PATH_MAX_TEST];
	char *path;
	int status;

	/* Two library directories and a sysroot with a library directory, each with some libraries. */
	snprintf(first, sizeof(first), "%s/lib1", work_directory);
	snprintf(second, sizeof(second), "%s/lib2", work_directory);
	snprintf(sysroot, sizeof(sysroot), "%s/sysroot", work_directory);
	make_directory(first);
	make_directory(second);
	make_directory(sysroot);
	snprintf(expected, sizeof(expected), "%s/usr", sysroot);
	make_directory(expected);
	snprintf(expected, sizeof(expected), "%s/usr/lib", sysroot);
	make_directory(expected);
	snprintf(expected, sizeof(expected), "%s/libq.a", first);
	write_file(expected, "archive");
	snprintf(expected, sizeof(expected), "%s/libq.so", first);
	write_file(expected, "shared");
	snprintf(expected, sizeof(expected), "%s/libq.so", second);
	write_file(expected, "shared");
	snprintf(expected, sizeof(expected), "%s/libonly.a", second);
	write_file(expected, "archive");
	snprintf(expected, sizeof(expected), "%s/usr/lib/libdeep.so", sysroot);
	write_file(expected, "shared");
	snprintf(expected, sizeof(expected), "%s/usr/lib/libq.a", sysroot);
	write_file(expected, "archive");

	/* The options: -L first, second, and the sysroot. */
	session_start(&session, CCD_UTILITY_CC);
	snprintf(line, sizeof(line), "-L %s -L %s --sysroot=%s a.c", first, second, sysroot);
	status = session_parse(&session, line);
	CHECK_I64(status, 0);

	/* A dynamic link takes the shared object of the first directory that has either. */
	path = NULL;
	status = ccd_find_library(&session.options, "q", 1, &path);
	CHECK_I64(status, 0);
	snprintf(expected, sizeof(expected), "%s/libq.so", first);
	CHECK_STR(path, expected);
	free(path);

	/* A static link takes the archive only. */
	path = NULL;
	status = ccd_find_library(&session.options, "q", 0, &path);
	CHECK_I64(status, 0);
	snprintf(expected, sizeof(expected), "%s/libq.a", first);
	CHECK_STR(path, expected);
	free(path);

	/* -l:file is the file as named, with no prefix or suffix added. */
	path = NULL;
	status = ccd_find_library(&session.options, ":libq.a", 1, &path);
	CHECK_I64(status, 0);
	snprintf(expected, sizeof(expected), "%s/libq.a", first);
	CHECK_STR(path, expected);
	free(path);
	path = NULL;
	status = ccd_find_library(&session.options, ":libq.so", 0, &path);
	CHECK_I64(status, 0);
	snprintf(expected, sizeof(expected), "%s/libq.so", first);
	CHECK_STR(path, expected);
	free(path);

	/* A library only the second directory has; the archive is the fallback of a dynamic link. */
	path = NULL;
	status = ccd_find_library(&session.options, "only", 1, &path);
	CHECK_I64(status, 0);
	snprintf(expected, sizeof(expected), "%s/libonly.a", second);
	CHECK_STR(path, expected);
	free(path);

	/* A static link does not take a shared object. */
	path = NULL;
	status = ccd_find_library(&session.options, "deep", 0, &path);
	CHECK_I64(status, ENOENT);
	CHECK(path == NULL);

	/* The sysroot's library directory is searched after the -L directories. */
	path = NULL;
	status = ccd_find_library(&session.options, "deep", 1, &path);
	CHECK_I64(status, 0);
	snprintf(expected, sizeof(expected), "%s/usr/lib/libdeep.so", sysroot);
	CHECK_STR(path, expected);
	free(path);

	/* The names the C library satisfies need no file: success with no path. */
	path = (char *)"unset";
	status = ccd_find_library(&session.options, "m", 1, &path);
	CHECK_I64(status, 0);
	CHECK(path == NULL);
	path = (char *)"unset";
	status = ccd_find_library(&session.options, "c", 0, &path);
	CHECK_I64(status, 0);
	CHECK(path == NULL);
	path = (char *)"unset";
	status = ccd_find_library(&session.options, "pthread", 1, &path);
	CHECK_I64(status, 0);
	CHECK(path == NULL);
	path = (char *)"unset";
	status = ccd_find_library(&session.options, "rt", 1, &path);
	CHECK_I64(status, 0);
	CHECK(path == NULL);
	path = (char *)"unset";
	status = ccd_find_library(&session.options, "xnet", 1, &path);
	CHECK_I64(status, 0);
	CHECK(path == NULL);

	/* Other names have no stand-in: lex and yacc libraries do not exist, and neither does a name nobody has. */
	path = NULL;
	status = ccd_find_library(&session.options, "y", 1, &path);
	CHECK_I64(status, ENOENT);
	status = ccd_find_library(&session.options, "l", 1, &path);
	CHECK_I64(status, ENOENT);
	status = ccd_find_library(&session.options, "nosuchlib", 1, &path);
	CHECK_I64(status, ENOENT);
	status = ccd_find_library(&session.options, ":nosuchfile", 1, &path);
	CHECK_I64(status, ENOENT);

	/* A file name given with -l: that is a standard name is a file, not a name. */
	status = ccd_find_library(&session.options, ":m", 1, &path);
	CHECK_I64(status, ENOENT);
	ccd_target_paths_release();
	session_stop(&session);
}

/* Checks the names of the files the stages make. */
static void
test_output_names(void)
{
	struct ccd_options options;
	char *name;

	/* A source in another directory makes its object in the current one, named after its basename. */
	ccd_options_init(&options, CCD_UTILITY_CC, "cc");
	name = output_name(&options, "dir/a.c", ".o", 1);
	CHECK_STR(name, "a.o");
	free(name);
	name = output_name(&options, "dir/a.c", ".s", 1);
	CHECK_STR(name, "a.s");
	free(name);
	name = output_name(&options, "a.b.c", ".o", 0);
	CHECK_STR(name, "a.b.o");
	free(name);
	name = output_name(&options, "noext", ".o", 0);
	CHECK_STR(name, "noext.o");
	free(name);

	/* -o names the output of a command with one file operand, and only then. */
	options.output = "x/y.o";
	name = output_name(&options, "dir/a.c", ".o", 1);
	CHECK_STR(name, "x/y.o");
	free(name);
	name = output_name(&options, "dir/a.c", ".o", 0);
	CHECK_STR(name, "a.o");
	free(name);

	/* The dependency file sits next to the object file, with its suffix replaced; -MF names it. */
	name = dependency_file_name(&options, "x/a.o");
	CHECK_STR(name, "x/a.d");
	free(name);
	name = dependency_file_name(&options, "a.o");
	CHECK_STR(name, "a.d");
	free(name);
	name = dependency_file_name(&options, "dir.d/a");
	CHECK_STR(name, "dir.d/a.d");
	free(name);
	options.dependency_file = "m/f.dep";
	name = dependency_file_name(&options, "x/a.o");
	CHECK_STR(name, "m/f.dep");
	free(name);
	ccd_options_free(&options);
}

/* Reads a whole file into a buffer, or reports a failure. */
static void
read_binary(
	const char *path,
	struct zc_buf *contents)
{
	int error;

	/* The file was just written by the code under test. */
	zc_buf_init(contents);
	error = zc_file_read(path, contents);
	CHECK_I64(error, 0);
}

/* Reads a whole file into a buffer with a NUL after it (not counted in the length), or reports a failure. */
static void
read_text(
	const char *path,
	struct zc_buf *contents)
{
	int error;

	/* The file was just written by the code under test. */
	zc_buf_init(contents);
	error = zc_file_read(path, contents);
	CHECK_I64(error, 0);
	zc_buf_putc(contents, '\0');
	contents->length--;
}

/* Checks the text of the dependency file for -MD, -MMD, -MP, -MT and -MF. */
static void
test_dependency_text(void)
{
	struct ccd_options options;
	struct zc_diag diag;
	struct pp_options pp_options;
	struct pp_state *pp;
	struct pp_token token;
	struct zc_buf text;
	char source[PATH_MAX_TEST];
	char header[PATH_MAX_TEST];
	char system_directory[PATH_MAX_TEST];
	char system_header[PATH_MAX_TEST];
	char dependency[PATH_MAX_TEST];
	char expected[PATH_MAX_TEST * 2];
	int status;

	/* A source that includes a header of its own directory and then one found through -isystem. */
	snprintf(source, sizeof(source), "%s/dep.c", work_directory);
	snprintf(header, sizeof(header), "%s/dep-user.h", work_directory);
	snprintf(system_directory, sizeof(system_directory), "%s/depsys", work_directory);
	snprintf(system_header, sizeof(system_header), "%s/depsys/dep-sys.h", work_directory);
	snprintf(dependency, sizeof(dependency), "%s/dep.d", work_directory);
	make_directory(system_directory);
	write_file(source, "#include \"dep-user.h\"\n#include <dep-sys.h>\nint main_value;\n");
	write_file(header, "int user_value;\n");
	write_file(system_header, "int system_value;\n");

	/* Preprocesses it to the end, so that every header it reads is known. */
	zc_diag_init(&diag, "cc", stderr);
	pp_options_init(&pp_options, &zc_target_x86_64);
	pp_options.no_standard_includes = 1;
	*(const char **)zc_vec_push(&pp_options.system_dirs) = system_directory;
	pp = pp_open(&pp_options, source, &diag);
	CHECK(pp != NULL);
	if (pp == NULL)
		return;
	while (pp_next(pp, &token) == 1)
		;

	/* -MMD -MP: the rule lists the user's header only, and an empty rule is made for it. */
	ccd_options_init(&options, CCD_UTILITY_CC, "cc");
	options.dependencies = CCD_DEPS_USER;
	options.dependency_phony = 1;
	options.dependency_file = dependency;
	status = write_dependencies(&options, pp, "a.c", "a.o", &diag);
	CHECK_I64(status, 0);
	read_text(dependency, &text);
	snprintf(expected, sizeof(expected), "a.o: a.c \\\n %s\n%s:\n", header, header);
	CHECK_STR((const char *)text.data, expected);
	zc_buf_free(&text);

	/* -MD: both headers, in the order they were opened, with no empty rules. */
	options.dependencies = CCD_DEPS_ALL;
	options.dependency_phony = 0;
	status = write_dependencies(&options, pp, "a.c", "a.o", &diag);
	CHECK_I64(status, 0);
	read_text(dependency, &text);
	snprintf(expected, sizeof(expected), "a.o: a.c \\\n %s \\\n %s\n", header, system_header);
	CHECK_STR((const char *)text.data, expected);
	zc_buf_free(&text);

	/* The targets -MT and -MQ made are written as they are; the source's name is escaped for make. */
	options.dependency_target = "$(OBJ)/t.o b\\ $$.o";
	status = write_dependencies(&options, pp, "s r$.c", "a.o", &diag);
	CHECK_I64(status, 0);
	read_text(dependency, &text);
	snprintf(expected, sizeof(expected), "$(OBJ)/t.o b\\ $$.o: s\\ r$$.c \\\n %s \\\n %s\n", header, system_header);
	CHECK_STR((const char *)text.data, expected);
	zc_buf_free(&text);

	/* The default target, the object file's name, is escaped: a '$' is doubled, and a space and a '#' are escaped. */
	options.dependency_target = NULL;
	status = write_dependencies(&options, pp, "a.c", "q$ #.o", &diag);
	CHECK_I64(status, 0);
	read_text(dependency, &text);
	snprintf(expected, sizeof(expected), "q$$\\ \\#.o: a.c \\\n %s \\\n %s\n", header, system_header);
	CHECK_STR((const char *)text.data, expected);
	zc_buf_free(&text);

	/* Without -MF the file is next to the object file. */
	options.dependency_file = NULL;
	options.dependency_target = NULL;
	options.dependencies = CCD_DEPS_USER;
	snprintf(expected, sizeof(expected), "%s/dep-object.o", work_directory);
	status = write_dependencies(&options, pp, "a.c", expected, &diag);
	CHECK_I64(status, 0);
	snprintf(dependency, sizeof(dependency), "%s/dep-object.d", work_directory);
	read_text(dependency, &text);
	snprintf(expected, sizeof(expected), "%s/dep-object.o: a.c \\\n %s\n", work_directory, header);
	CHECK_STR((const char *)text.data, expected);
	zc_buf_free(&text);

	/* A source with no headers has the one line. */
	pp_close(pp);
	write_file(source, "int only;\n");
	pp = pp_open(&pp_options, source, &diag);
	CHECK(pp != NULL);
	if (pp != NULL) {
		while (pp_next(pp, &token) == 1)
			;
		options.dependency_file = dependency;
		options.dependency_phony = 1;
		status = write_dependencies(&options, pp, "a.c", "a.o", &diag);
		CHECK_I64(status, 0);
		read_text(dependency, &text);
		CHECK_STR((const char *)text.data, "a.o: a.c\n");
		zc_buf_free(&text);
		pp_close(pp);
	}
	pp_options_free(&pp_options);
	ccd_options_free(&options);
}

/* Checks -pthread, -pipe, the -g variants, -iquote, -idirafter, -include, -MQ and -Wp,. */
static void
test_extra_options(void)
{
	static const char *const debug_on[] = {
		"-g", "-ggdb", "-g1", "-g2", "-g3", "-gdwarf", "-gdwarf-2", "-gdwarf-3", "-gdwarf-4", "-gdwarf-5"
	};
	struct session session;
	char line[256];
	size_t index;
	int status;

	/* -pthread and -pipe are accepted and change nothing: the operand is the only difference from the empty command. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-pthread -pipe -c a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_COMPILE);
	CHECK_U64(session.options.operands.count, 1);
	CHECK_I64(session.options.debug, 0);
	CHECK_I64(session.options.optimize, 1);
	session_stop(&session);
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -pthread -pipe a.c");

	/* Every -g variant is -g; -g0 turns it off, whichever side of -g it is on. */
	for (index = 0; index < ZC_COUNTOF(debug_on); index++) {
		session_start(&session, CCD_UTILITY_CC);
		snprintf(line, sizeof(line), "%s -c a.c", debug_on[index]);
		status = session_parse(&session, line);
		CHECK_I64(status, 0);
		CHECK_I64(session.options.debug, 1);
		session_stop(&session);
	}
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-g -g0 -c a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.debug, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-g0 -g3 -c a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.debug, 1);
	session_stop(&session);

	/* -iquote and -idirafter take the attached or the next word; -include only the next word; each keeps its order. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-iquote q1 -iquoteq2 -idirafter a1 -idirafter a2 -include f1.h -include f2.h -c a.c");
	CHECK_I64(status, 0);
	CHECK_U64(session.options.quote_dirs.count, 2);
	CHECK_U64(session.options.after_dirs.count, 2);
	CHECK_U64(session.options.forced_includes.count, 2);
	CHECK_U64(session.options.include_dirs.count, 0);
	if (session.options.quote_dirs.count == 2 && session.options.after_dirs.count == 2 && session.options.forced_includes.count == 2) {
		CHECK_STR(string_at(&session.options.quote_dirs, 0), "q1");
		CHECK_STR(string_at(&session.options.quote_dirs, 1), "q2");
		CHECK_STR(string_at(&session.options.after_dirs, 0), "a1");
		CHECK_STR(string_at(&session.options.after_dirs, 1), "a2");
		CHECK_STR(string_at(&session.options.forced_includes, 0), "f1.h");
		CHECK_STR(string_at(&session.options.forced_includes, 1), "f2.h");
	}
	session_stop(&session);
	expect_usage_error(CCD_UTILITY_CC, "-include", "needs an argument");

	/* -MQ is the target of the dependency file, attached or next. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-MD -MQ a$b -c a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.dependencies, CCD_DEPS_ALL);
	CHECK(session.options.dependency_target != NULL);
	if (session.options.dependency_target != NULL)
		CHECK_STR(session.options.dependency_target, "a$$b");
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-MQx.o -c a.c");
	CHECK_I64(status, 0);
	CHECK(session.options.dependency_target != NULL);
	if (session.options.dependency_target != NULL)
		CHECK_STR(session.options.dependency_target, "x.o");
	session_stop(&session);

	/* -MT as written and -MQ quoted: each adds a target, in order. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-MT a -MT b -c a.c");
	CHECK_I64(status, 0);
	CHECK(session.options.dependency_target != NULL);
	if (session.options.dependency_target != NULL)
		CHECK_STR(session.options.dependency_target, "a b");
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-MT a$b -c a.c");
	CHECK_I64(status, 0);
	CHECK(session.options.dependency_target != NULL);
	if (session.options.dependency_target != NULL)
		CHECK_STR(session.options.dependency_target, "a$b");
	session_stop(&session);

	/* -M and -MM preprocess only and write the rule in place of the text; -P drops the line markers. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-M a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_PREPROCESS);
	CHECK_I64(session.options.dependencies, CCD_DEPS_ALL);
	CHECK_I64(session.options.dependency_only, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-MM a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.mode, CCD_MODE_PREPROCESS);
	CHECK_I64(session.options.dependencies, CCD_DEPS_USER);
	CHECK_I64(session.options.dependency_only, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-E -P a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.no_line_markers, 1);
	session_stop(&session);

	/* -undef, -C, -dM and -imacros, also as words of -Wp. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-E -undef -C -dM -imacros m.h -Wp,-imacros,n.h a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.no_system_predefines, 1);
	CHECK_I64(session.options.keep_comments, 1);
	CHECK_I64(session.options.dump_macros, 1);
	CHECK_U64(session.options.macro_includes.count, 2);
	CHECK_U64(session.options.operands.count, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-E -Wp,-undef,-C,-dM a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.no_system_predefines, 1);
	CHECK_I64(session.options.keep_comments, 1);
	CHECK_I64(session.options.dump_macros, 1);
	session_stop(&session);

	/* -CC and the letters of -d, the last of M, D, N and U counting, also as words of -Wp. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-E -CC -C -dM -dDI a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.keep_comments, 2);
	CHECK_I64(session.options.dump_macros, 0);
	CHECK_I64(session.options.dump_directives, PP_DUMP_DEFINES);
	CHECK_I64(session.options.dump_includes, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-E -Wp,-CC,-dN,-dU,-dM a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.keep_comments, 2);
	CHECK_I64(session.options.dump_macros, 1);
	CHECK_I64(session.options.dump_directives, PP_DUMP_NONE);
	CHECK_I64(session.options.dump_includes, 0);
	session_stop(&session);
	expect_usage_error(CCD_UTILITY_CC, "-E -dZ a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "-E -d a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "-E -Wp,-dZ a.c", "unknown option");

	/* -Wp,-MD,FILE is -MD -MF FILE; -MMD likewise. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-Wp,-MD,dep.d -c a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.dependencies, CCD_DEPS_ALL);
	CHECK(session.options.dependency_file != NULL);
	if (session.options.dependency_file != NULL)
		CHECK_STR(session.options.dependency_file, "dep.d");
	CHECK_U64(session.options.operands.count, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-Wp,-MMD,dep2.d,-MP -c a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.dependencies, CCD_DEPS_USER);
	CHECK_I64(session.options.dependency_phony, 1);
	CHECK(session.options.dependency_file != NULL);
	if (session.options.dependency_file != NULL)
		CHECK_STR(session.options.dependency_file, "dep2.d");
	session_stop(&session);

	/* -MD with no file after it leaves the file to the default; the other words take the attached or the next comma word. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-Wp,-MD,-MF,m.d,-MT,t.o,-MQ,u$.o,-DX=1,-U,Y,-D,Z,-Iinc,-I,inc2 -c a.c");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.dependencies, CCD_DEPS_ALL);
	CHECK(session.options.dependency_file != NULL);
	if (session.options.dependency_file != NULL)
		CHECK_STR(session.options.dependency_file, "m.d");
	CHECK(session.options.dependency_target != NULL);
	if (session.options.dependency_target != NULL)
		CHECK_STR(session.options.dependency_target, "t.o u$$.o");
	CHECK_U64(session.options.defines.count, 3);
	CHECK_U64(session.options.include_dirs.count, 2);
	if (session.options.defines.count == 3 && session.options.include_dirs.count == 2) {
		CHECK_STR(((const struct pp_define *)zc_vec_at(&session.options.defines, 0))->text, "X=1");
		CHECK_I64(((const struct pp_define *)zc_vec_at(&session.options.defines, 1))->undefine, 1);
		CHECK_STR(((const struct pp_define *)zc_vec_at(&session.options.defines, 1))->text, "Y");
		CHECK_STR(((const struct pp_define *)zc_vec_at(&session.options.defines, 2))->text, "Z");
		CHECK_STR(string_at(&session.options.include_dirs, 0), "inc");
		CHECK_STR(string_at(&session.options.include_dirs, 1), "inc2");
	}
	session_stop(&session);

	/* A word of -Wp, outside the list is an error, and so is one that lacks its argument; -W of any other kind is still ignored. */
	expect_usage_error(CCD_UTILITY_CC, "-Wp,-foo -c a.c", "unsupported -Wp option `-foo'");
	expect_usage_error(CCD_UTILITY_CC, "-Wp,-MD,x.d,-E -c a.c", "unsupported -Wp option `-E'");
	expect_usage_error(CCD_UTILITY_CC, "-Wp,-MF -c a.c", "needs an argument");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -Wextra -Wno-unused -c a.c");
}

/* Checks that the driver hands -iquote, -idirafter and -include to the preprocessor it opens. */
static void
test_extra_options_preprocessor(void)
{
	struct session session;
	struct ccd_target_paths paths;
	struct pp_options pp_options;
	struct pp_state *pp;
	struct pp_token token;
	char directory[PATH_MAX_TEST];
	char quote_directory[PATH_MAX_TEST];
	char after_directory[PATH_MAX_TEST];
	char source[PATH_MAX_TEST];
	char forced[PATH_MAX_TEST];
	char line[PATH_MAX_TEST * 4];
	int status;

	/* A main file that includes q.h by "..." and z.h by <...>, and a forced header that defines X. */
	snprintf(directory, sizeof(directory), "%s/extraopts", work_directory);
	snprintf(quote_directory, sizeof(quote_directory), "%s/quoted", directory);
	snprintf(after_directory, sizeof(after_directory), "%s/after", directory);
	snprintf(source, sizeof(source), "%s/main.c", directory);
	snprintf(forced, sizeof(forced), "%s/forced.h", directory);
	make_directory(directory);
	make_directory(quote_directory);
	make_directory(after_directory);
	snprintf(line, sizeof(line), "%s/q.h", quote_directory);
	write_file(line, "int from_quote;\n");
	snprintf(line, sizeof(line), "%s/z.h", after_directory);
	write_file(line, "int from_after;\n");
	write_file(forced, "#define X 3\n");
	write_file(source, "#include \"q.h\"\n#include <z.h>\nint y = X;\n");

	/* Opens it through the driver's own function with the three options. */
	session_start(&session, CCD_UTILITY_CC);
	snprintf(line, sizeof(line), "--sysroot=/nonexistent --target x86_64 -nostdinc -iquote %s -idirafter %s -include %s -E %s", quote_directory, after_directory, forced, source);
	status = session_parse(&session, line);
	CHECK_I64(status, 0);
	status = ccd_target_paths(&session.options, &paths);
	CHECK_I64(status, 0);
	pp = open_preprocessor(&session.options, &paths, source, CCD_LANG_C, &pp_options, &session.diag);
	CHECK(pp != NULL);
	if (pp != NULL) {
		/* int from_quote ; int from_after ; int y = 3 ; */
		status = 0;
		while (pp_next(pp, &token) == 1) {
			if (strcmp(token.spelling, "3") == 0)
				status = 1;
		}
		CHECK_I64(status, 1);
		CHECK_U64(session.diag.error_count, 0);
		pp_close(pp);
		pp_options_free(&pp_options);
	}
	ccd_target_paths_release();
	session_stop(&session);
}

/* Builds the command that runs a tool of the host build in the directory directory. */
static void
tool_command(
	char *command,
	const char *directory,
	const char *host_bin,
	const char *tool,
	const char *sysroot,
	const char *arguments)
{
	/* The tool's output and messages are kept for the checks. */
	CHECK(strlen(directory) + strlen(host_bin) + strlen(sysroot) + strlen(arguments) + 200 < PATH_MAX_TEST);
	snprintf(command, PATH_MAX_TEST, "cd '%s' && '%s/%s' --target x86_64 --sysroot '%s' %s > out.txt 2> err.txt", directory, host_bin, tool, sysroot, arguments);
}

/* Finds the root of the tree that holds this file: the part of the path before "/userland/base/cc/"; 1 and the root, or 0. */
static int
tree_root(
	char *root,
	size_t size)
{
	const char *here;
	const char *marker;
	size_t length;

	/* The compiler gives the path it was given, which run-host.sh makes absolute. */
	here = __FILE__;
	marker = strstr(here, "/userland/base/cc/");
	if (marker == NULL)
		return 0;
	length = (size_t)(marker - here);
	if (length + 1 > size)
		return 0;
	memcpy(root, here, length);
	root[length] = '\0';
	return 1;
}

/* Finds the sysroot of the target the tests link against: ZCC_SYSROOT names its library directory, else the tree's own; 1 and the path, or 0. */
static int
find_sysroot(
	const char *root,
	char *sysroot,
	size_t size)
{
	const char *environment;
	size_t length;
	char probe[PATH_MAX_TEST];

	/* ZCC_SYSROOT is the library directory <sysroot>/usr/lib. */
	environment = getenv("ZCC_SYSROOT");
	if (environment != NULL && environment[0] != '\0') {
		length = strlen(environment);
		if (length > 8 && strcmp(environment + length - 8, "/usr/lib") == 0 && length - 8 < size) {
			memcpy(sysroot, environment, length - 8);
			sysroot[length - 8] = '\0';
		} else {
			return 0;
		}
	} else {
		if (strlen(root) + 40 >= size)
			return 0;
		snprintf(sysroot, size, "%s/build/x86_64/sysroot", root);
	}

	/* The start file and the C library must be there. */
	snprintf(probe, sizeof(probe), "%s/usr/lib/crt0.o", sysroot);
	if (file_exists(probe) == 0)
		return 0;
	snprintf(probe, sizeof(probe), "%s/usr/lib/libc.a", sysroot);
	if (file_exists(probe) == 0)
		return 0;
	return 1;
}

/* Runs cc -v with arguments in the run's directory; returns the exit status and puts the line of the linker command in line ("" when there is none). */
static int
link_line(
	char *line,
	size_t size,
	const char *host_bin,
	const char *sysroot,
	const char *arguments)
{
	char path[PATH_MAX_TEST];
	struct zc_buf messages;
	const char *start;
	const char *end;
	size_t length;
	int status;

	/* Runs the command with -v, so that the linker command is shown. */
	line[0] = '\0';
	snprintf(path, sizeof(path), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -v %s > out.txt 2> err.txt", run_directory, host_bin, sysroot, arguments);
	status = run_command(path);

	/* Takes the line that starts with "ld ". */
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &messages);
	start = strstr((const char *)messages.data, "\nld ");
	if (start != NULL) {
		start++;
		end = strchr(start, '\n');
		length = strlen(start);
		if (end != NULL)
			length = (size_t)(end - start);
		if (length < size) {
			memcpy(line, start, length);
			line[length] = '\0';
		}
	}
	zc_buf_free(&messages);
	return status;
}

/* Parses and finishes line; the target and the features must be the expected ones, with no error. */
static void
expect_features(
	const char *line,
	const struct zc_target *target,
	unsigned features)
{
	struct session session;
	int status;

	/* Parses and finishes. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, line);
	if (status == 0)
		status = ccd_finish_options(&session.options, &session.diag);
	if (status != 0)
		printf("  refused: %s\n", line);
	CHECK_I64(status, 0);

	/* The features are worked out from the words in order. */
	if (session.options.features != features)
		printf("  features of `%s' are %#x, expected %#x\n", line, session.options.features, features);
	CHECK(session.options.target == target);
	CHECK_U64(session.options.features, features);
	session_stop(&session);
}

/* Parses and finishes line with the platform's default flags set to defaults; the target and the features must be the expected ones. */
static void
expect_default_features(
	const char *defaults,
	const char *line,
	const struct zc_target *target,
	unsigned features)
{
	struct session session;
	int status;

	/* The platform's flags are read before the words of the command line. */
	session_start(&session, CCD_UTILITY_CC);
	session.options.default_flags = defaults;
	status = session_parse(&session, line);
	if (status == 0)
		status = ccd_finish_options(&session.options, &session.diag);
	if (status != 0)
		printf("  refused: `%s' with defaults `%s'\n", line, defaults);
	CHECK_I64(status, 0);
	if (session.options.target != target || session.options.features != features)
		printf("  `%s' with defaults `%s': target %s, features %#x\n", line, defaults, session.options.target->name, session.options.features);
	CHECK(session.options.target == target);
	CHECK_U64(session.options.features, features);
	session_stop(&session);
}

/* Parses and finishes line; the choice of position independent code must be the expected one, with no error. */
static void
expect_pic(
	const char *line,
	int pic)
{
	struct session session;
	int status;

	/* Parses and finishes. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, line);
	if (status == 0)
		status = ccd_finish_options(&session.options, &session.diag);
	if (status != 0)
		printf("  refused: %s\n", line);
	CHECK_I64(status, 0);
	if (session.options.pic != pic)
		printf("  pic of `%s' is %d, expected %d\n", line, session.options.pic, pic);
	CHECK_I64(session.options.pic, pic);
	session_stop(&session);
}

/* Checks the i386 options: the level, the floating point, the width and the refused vector units. */
static void
test_machine_i386(void)
{
	static const struct {
		const char *line;
		unsigned features;
	} cases[] = {
		/* No option: the 386 level with the x87 (the floating point is soft only when asked for). */
		{ "--sysroot=/s --target i386 a.c", 0 },
		{ "--sysroot=/s --target i386 -march=i386 a.c", 0 },
		{ "--sysroot=/s --target i386 -march=i486 a.c", ZC_FEAT_X86_486 },
		{ "--sysroot=/s --target i386 -march=i586 a.c", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 },
		{ "--sysroot=/s --target i386 -march=pentium a.c", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 },
		{ "--sysroot=/s --target i386 -march=pentium-mmx a.c", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 },
		{ "--sysroot=/s --target i386 -march=i686 a.c", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686 },
		{ "--sysroot=/s --target i386 -march=pentiumpro a.c", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686 },
		{ "--sysroot=/s --target i386 -march=pentium2 a.c", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686 },
		{ "--sysroot=/s --target i386 -march=pentium3 a.c", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686 },

		/* -mcpu= takes the same names as -march=; -mtune= takes them and changes nothing. */
		{ "--sysroot=/s --target i386 -mcpu=i586 a.c", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 },
		{ "--sysroot=/s --target i386 -mcpu=i486 a.c", ZC_FEAT_X86_486 },
		{ "--sysroot=/s --target i386 -mtune=i686 a.c", 0 },
		{ "--sysroot=/s --target i386 -march=i486 -mtune=i686 a.c", ZC_FEAT_X86_486 },

		/* The last word wins, whichever of -march= and -mcpu= it is. */
		{ "--sysroot=/s --target i386 -march=i686 -march=i486 a.c", ZC_FEAT_X86_486 },
		{ "--sysroot=/s --target i386 -march=i686 -mcpu=i386 a.c", 0 },
		{ "--sysroot=/s --target i386 -mcpu=i386 -march=i586 a.c", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 },

		/* The floating point. */
		{ "--sysroot=/s --target i386 -msoft-float a.c", ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target i386 -mno-80387 a.c", ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target i386 -msoft-float -mhard-float a.c", 0 },
		{ "--sysroot=/s --target i386 -msoft-float -m80387 a.c", 0 },
		{ "--sysroot=/s --target i386 -mhard-float -msoft-float a.c", ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target i386 -mhard-float a.c", 0 },
		{ "--sysroot=/s --target i386 -march=i486 -msoft-float a.c", ZC_FEAT_X86_486 | ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target i386 -msoft-float -march=i486 a.c", ZC_FEAT_X86_486 | ZC_FEAT_SOFT_FLOAT },

		/* Words that change nothing, and the options of the tree's i386 builds. */
		{ "--sysroot=/s --target i386 -mlong-double-64 a.c", 0 },
		{ "--sysroot=/s --target i386 -m32 a.c", 0 },
		{ "--sysroot=/s --target i386 -mno-red-zone a.c", 0 },
		{ "--sysroot=/s --target i386 -mno-sse -mno-mmx -mno-3dnow -mno-avx -mno-fxsr a.c", 0 },
		{ "--sysroot=/s --target i386 -mno-sse2 -mno-sse4.1 -mno-ssse3 -mno-avx2 -mno-avx512f a.c", 0 },
		{ "--sysroot=/s --target i386 -m32 -march=i386 -msoft-float -mno-red-zone a.c", ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target i386 -m32 -march=i486 -mno-red-zone a.c", ZC_FEAT_X86_486 },
		{ "--sysroot=/s --target i386 -mno-outline-atomics -mno-relax a.c", 0 },

		/* Code that keeps out of the floating-point registers. */
		{ "--sysroot=/s --target i386 -mgeneral-regs-only a.c", ZC_FEAT_GENERAL_REGS_ONLY },
		{ "--sysroot=/s --target i386 -march=i486 -mgeneral-regs-only a.c", ZC_FEAT_X86_486 | ZC_FEAT_GENERAL_REGS_ONLY }
	};
	size_t index;

	/* Each case sets the features its words say. */
	for (index = 0; index < ZC_COUNTOF(cases); index++)
		expect_features(cases[index].line, &zc_target_i386, cases[index].features);

	/* A level that is not one of the four. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -march=i286 a.c", "levels are i386, i486, i586 and i686");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -march=x86-64 a.c", "levels");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -march=i686+sse a.c", "levels");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -march= a.c", "levels");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mcpu=core2 a.c", "levels");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mtune=k6 a.c", "levels");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -march=I686 a.c", "levels");

	/* What this cc does not make. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mno-fp-ret-in-387 a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mlong-double-80 a.c", "binary64");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mlong-double-128 a.c", "binary64");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -m64 a.c", "32 bit");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -msse a.c", "SSE");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -msse2 a.c", "SSE");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mmmx a.c", "SSE");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -m3dnow a.c", "SSE");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mavx2 a.c", "SSE");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mfoo a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mno-avxbar a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mno-ssefoo a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mfxsr a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mfpmath=sse a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -mabi=sysv a.c", "ABI");

	/* The 64-bit targets refuse the i386 words, with the way to ask for 32-bit code. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -m32 a.c", "--target i386");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -m32 a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -msoft-float a.c", "not supported");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -m64 a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -m64 -mno-outline-atomics a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mno-relax a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mtls-dialect=trad a.c");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mtls-dialect=desc a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mtls-dialect=trad a.c", "unknown option");
	expect_features("--sysroot=/s --target x86_64 -mtune=generic a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target arm64 a.c", &zc_target_arm64, 0);
	expect_features("--sysroot=/s --target riscv64 a.c", &zc_target_riscv64, 0);

	/* -mcmodel=: the models the pc-relative code satisfies are accepted, and the others refused. */
	expect_features("--sysroot=/s --target x86_64 -mcmodel=kernel a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mcmodel=small a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target arm64 -mcmodel=small a.c", &zc_target_arm64, 0);
	expect_features("--sysroot=/s --target riscv64 -mcmodel=medany a.c", &zc_target_riscv64, 0);
	expect_features("--sysroot=/s --target riscv64 -mcmodel=medium a.c", &zc_target_riscv64, 0);
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mcmodel=large a.c", "-mcmodel=small or kernel");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mcmodel=medium a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcmodel=tiny a.c", "-mcmodel=small");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mcmodel=kernel a.c", "not supported");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcmodel=medlow a.c", "-mcmodel=medany");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mcmodel=kernel a.c", "not supported");

	/* -mgeneral-regs-only: x86_64, arm64 and riscv64 take it. */
	expect_features("--sysroot=/s --target x86_64 -mgeneral-regs-only a.c", &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target arm64 -mgeneral-regs-only a.c", &zc_target_arm64, ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target riscv64 -mgeneral-regs-only a.c", &zc_target_riscv64, ZC_FEAT_GENERAL_REGS_ONLY);

	/* riscv64 -mabi=lp64 is the soft-float ABI: no floating-point register, and no F or D is needed; the last -mabi= wins. */
	expect_features("--sysroot=/s --target riscv64 -mabi=lp64 a.c", &zc_target_riscv64, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target riscv64 -march=rv64imac_zicsr_zifencei -mabi=lp64 a.c", &zc_target_riscv64, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s -mabi=lp64 -march=rv64imac --target riscv64 a.c", &zc_target_riscv64, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target riscv64 -march=rv64gc -mabi=lp64 a.c", &zc_target_riscv64, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target riscv64 -mabi=lp64d -mabi=lp64 a.c", &zc_target_riscv64, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target riscv64 -mabi=lp64 -mabi=lp64d a.c", &zc_target_riscv64, 0);
	expect_features("--sysroot=/s --target arm64 -mabi=lp64 a.c", &zc_target_arm64, 0);
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mabi=lp64 -march=rv64imc a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mabi=lp64 -march=rv64iac a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mabi=lp64d -march=rv64imac a.c", "extensions");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mabi=lp64 -mabi=lp64d -march=rv64imac a.c", "extensions");

	/* x86_64: -mno-sse and -mno-sse2 keep out of the vector registers; the other units that are turned off change nothing. */
	expect_features("--sysroot=/s --target x86_64 -mno-sse a.c", &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target x86_64 -mno-sse2 a.c", &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target x86_64 -mno-mmx -mno-3dnow -mno-avx -mno-sse4.2 a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mno-sse3 -mno-ssse3 -mno-sse4.1 -mno-avx2 -mno-avx512f a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mno-fxsr a.c", &zc_target_x86_64, 0);
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mno-sse -mno-mmx -mno-3dnow -mno-avx -mno-sse4.2 a.c");

	/* The names of the units are whole words: a misspelt one is refused. */
	expect_features("--sysroot=/s --target x86_64 -mno-3dnowa -mno-sse4 -mno-sse4a -mno-avx512bw -mno-avx512vp2intersect -mno-avx5124fmaps -mno-avxvnni -mno-avx10.1-256 a.c", &zc_target_x86_64, 0);
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mno-avxbar a.c", "unknown option `-mno-avxbar'");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mno-avx512 a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mno-sse4.3 a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mno-mmxx a.c", "unknown option");

	/* x86_64: the units that every such CPU has are taken, and the floating point is SSE's already; the x87 is not a choice, and the other targets have no such words. */
	expect_features("--sysroot=/s --target x86_64 -mmmx -mfxsr -mfpmath=sse a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mno-sse -mmmx -mfxsr -mfpmath=sse a.c", &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY);
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mfpmath=387 a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mmmxx a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mmmx a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mfpmath=sse a.c", "unknown option");

	/* x86_64: -msse and -msse2 name what the code uses already; a later -msse2 takes back the words that keep out of the vector registers, and -msse alone does not. */
	expect_features("--sysroot=/s --target x86_64 -msse -msse2 a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mno-sse -msse2 a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mno-sse2 -msse2 a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mgeneral-regs-only -msse2 a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mno-sse2 -msse a.c", &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target x86_64 -msse2 -mno-sse a.c", &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target x86_64 -msse2 -mno-sse2 a.c", &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY);
	expect_features("--sysroot=/s --target x86_64 -msse2 -mgeneral-regs-only a.c", &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY);
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -msse3 a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mno-ssefoo a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -msse2 a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -msse a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mno-sse a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mno-mmx a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mno-fxsr a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mno-sse a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mno-80387 a.c", "unknown option");

	/* -mlong-double-64 and -mlong-double-80: x86_64 only, and the later word wins. */
	expect_features("--sysroot=/s --target x86_64 -mlong-double-64 a.c", &zc_target_x86_64, ZC_FEAT_LONG_DOUBLE_64);
	expect_features("--sysroot=/s --target x86_64 -mlong-double-80 a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mlong-double-64 -mlong-double-80 a.c", &zc_target_x86_64, 0);
	expect_features("--sysroot=/s --target x86_64 -mlong-double-80 -mlong-double-64 a.c", &zc_target_x86_64, ZC_FEAT_LONG_DOUBLE_64);
	expect_features("--sysroot=/s --target x86_64 -mlong-double-64 -mgeneral-regs-only a.c", &zc_target_x86_64, ZC_FEAT_LONG_DOUBLE_64 | ZC_FEAT_GENERAL_REGS_ONLY);
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -mlong-double-128 a.c", "binary64 or the x87");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mlong-double-64 a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -mlong-double-64 a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -mlong-double-128 a.c", "unknown option");
}

/* Checks the ppc32 options: any 32-bit PowerPC CPU name, and the refusals of what the code does not use. */
static void
test_machine_ppc32(void)
{
	static const char *const cpus[] = {
		"ppc", "powerpc", "common", "601", "603", "603e", "604", "604e",
		"750", "g3", "7400", "7450", "g4"
	};
	static const char *const accepted[] = {
		"-mno-altivec", "-mhard-float", "-msecure-plt", "-msdata=none",
		"-m32", "-mno-red-zone", "-mtune=anything"
	};
	static const char *const cpus_64[] = {
		"970", "g5", "power4", "ppc64", "powerpc64", "power7"
	};
	static const char *const refused[] = {
		"-maltivec", "-msoft-float", "-mbss-plt", "-msdata=eabi", "-msdata=sysv", "-m64"
	};
	char line[128];
	size_t index;

	/* Every 32-bit CPU name gives the same code: no feature. */
	for (index = 0; index < ZC_COUNTOF(cpus); index++) {
		snprintf(line, sizeof(line), "--sysroot=/s --target ppc32 -mcpu=%s a.c", cpus[index]);
		expect_features(line, &zc_target_ppc32, 0);
	}

	/* The words that change nothing. */
	for (index = 0; index < ZC_COUNTOF(accepted); index++) {
		snprintf(line, sizeof(line), "--sysroot=/s --target ppc32 %s a.c", accepted[index]);
		expect_features(line, &zc_target_ppc32, 0);
	}
	expect_features("--sysroot=/s --target ppc32 a.c", &zc_target_ppc32, 0);
	expect_features("--sysroot=/s --target powerpc -mcpu=ppc -mno-red-zone a.c", &zc_target_ppc32, 0);

	/* A 64-bit CPU is for the other target. */
	for (index = 0; index < ZC_COUNTOF(cpus_64); index++) {
		snprintf(line, sizeof(line), "--sysroot=/s --target ppc32 -mcpu=%s a.c", cpus_64[index]);
		expect_usage_error(CCD_UTILITY_CC, line, "64-bit CPU");
	}
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc32 -mcpu=nosuch a.c", "not a known PowerPC CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc32 -mcpu= a.c", "not a known PowerPC CPU");

	/* What the code does not do. */
	for (index = 0; index < ZC_COUNTOF(refused); index++) {
		snprintf(line, sizeof(line), "--sysroot=/s --target ppc32 %s a.c", refused[index]);
		expect_usage_error(CCD_UTILITY_CC, line, "not supported");
	}
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc32 -march=ppc a.c", "-mcpu=");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc32 -mabi=elfv2 a.c", "ABI");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc32 -mfoo a.c", "unknown option");
}

/* Checks the ppc64 options: the 970 and its relatives, a warning for newer CPUs, and the refusals. */
static void
test_machine_ppc64(void)
{
	static const char *const cpus[] = {
		"ppc64", "powerpc64", "970", "g5", "power4"
	};
	static const char *const newer_cpus[] = {
		"power5", "power6", "power7", "power8", "power9", "power10"
	};
	static const char *const accepted[] = {
		"-mabi=elfv2", "-mno-altivec", "-mno-vsx", "-mcmodel=medium", "-m64",
		"-mno-red-zone", "-mtune=power9", "-mhard-float"
	};
	static const char *const refused[] = {
		"-maltivec", "-mvsx", "-msoft-float", "-mcmodel=small", "-mcmodel=large", "-m32"
	};
	struct session session;
	char line[128];
	size_t index;
	int status;

	/* Every 970-class name gives the 970 instruction set: no feature. */
	for (index = 0; index < ZC_COUNTOF(cpus); index++) {
		snprintf(line, sizeof(line), "--sysroot=/s --target ppc64 -mcpu=%s a.c", cpus[index]);
		expect_features(line, &zc_target_ppc64, 0);
	}

	/* A newer CPU is accepted with a warning, and the code is the same. */
	for (index = 0; index < ZC_COUNTOF(newer_cpus); index++) {
		snprintf(line, sizeof(line), "--sysroot=/s --target ppc64 -mcpu=%s a.c", newer_cpus[index]);
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, line);
		if (status == 0)
			status = ccd_finish_options(&session.options, &session.diag);
		CHECK_I64(status, 0);
		CHECK_U64(session.diag.warning_count, 1);
		CHECK_I64(session_log_has(&session, "970 instruction set"), 1);
		CHECK_U64(session.options.features, 0);
		session_stop(&session);
	}

	/* The words that change nothing, and the platform's own options. */
	for (index = 0; index < ZC_COUNTOF(accepted); index++) {
		snprintf(line, sizeof(line), "--sysroot=/s --target ppc64 %s a.c", accepted[index]);
		expect_features(line, &zc_target_ppc64, 0);
	}
	expect_features("--sysroot=/s --target ppc64 -mcpu=970 -mno-altivec a.c", &zc_target_ppc64, 0);
	expect_features("--sysroot=/s --target powerpc64 a.c", &zc_target_ppc64, 0);

	/* The refusals. */
	for (index = 0; index < ZC_COUNTOF(refused); index++) {
		snprintf(line, sizeof(line), "--sysroot=/s --target ppc64 %s a.c", refused[index]);
		expect_usage_error(CCD_UTILITY_CC, line, "not supported");
	}
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc64 -mabi=elfv1 a.c", "ABI");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc64 -mabi=elfv2 -mabi=elfv1 a.c", "ABI");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc64 -mcpu=603 a.c", "known 64-bit PowerPC CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc64 -mcpu=ppc a.c", "known 64-bit PowerPC CPU");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc64 -march=970 a.c", "-mcpu=");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc64 -mfoo a.c", "unknown option");
}

/* Checks the m68k options: the 68030 with the 68881 by default, the 68040, and soft float. */
static void
test_machine_m68k(void)
{
	static const struct {
		const char *line;
		unsigned features;
	} cases[] = {
		/* The default is the 68030 with its coprocessor. */
		{ "--sysroot=/s --target m68k a.c", ZC_FEAT_M68K_881 },
		{ "--sysroot=/s --target m68k -m68030 a.c", ZC_FEAT_M68K_881 },
		{ "--sysroot=/s --target m68k -mcpu=68030 a.c", ZC_FEAT_M68K_881 },
		{ "--sysroot=/s --target m68k -march=68030 a.c", ZC_FEAT_M68K_881 },

		/* A 68040 has its FPU inside: no coprocessor bit. */
		{ "--sysroot=/s --target m68k -m68040 a.c", ZC_FEAT_M68K_040 },
		{ "--sysroot=/s --target m68k -mcpu=68040 a.c", ZC_FEAT_M68K_040 },
		{ "--sysroot=/s --target m68k -march=68040 a.c", ZC_FEAT_M68K_040 },
		{ "--sysroot=/s --target m68k -m68040 -m68030 a.c", ZC_FEAT_M68K_881 },
		{ "--sysroot=/s --target m68k -m68030 -m68040 a.c", ZC_FEAT_M68K_040 },
		{ "--sysroot=/s --target m68k -mcpu=68040 -march=68030 a.c", ZC_FEAT_M68K_881 },

		/* Soft float has no coprocessor either. */
		{ "--sysroot=/s --target m68k -msoft-float a.c", ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target m68k -mno-68881 a.c", ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target m68k -m68040 -msoft-float a.c", ZC_FEAT_M68K_040 | ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target m68k -msoft-float -m68040 a.c", ZC_FEAT_M68K_040 | ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target m68k -m68030 -msoft-float a.c", ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target m68k -msoft-float -mhard-float a.c", ZC_FEAT_M68K_881 },
		{ "--sysroot=/s --target m68k -msoft-float -m68881 a.c", ZC_FEAT_M68K_881 },
		{ "--sysroot=/s --target m68k -mno-68881 -m68881 a.c", ZC_FEAT_M68K_881 },
		{ "--sysroot=/s --target m68k -m68881 -mno-68881 a.c", ZC_FEAT_SOFT_FLOAT },
		{ "--sysroot=/s --target m68k -mhard-float a.c", ZC_FEAT_M68K_881 },
		{ "--sysroot=/s --target m68k -m68040 -mhard-float a.c", ZC_FEAT_M68K_040 },

		/* -mtune= changes nothing. */
		{ "--sysroot=/s --target m68k -mtune=68040 a.c", ZC_FEAT_M68K_881 },
		{ "--sysroot=/s --target m68k -mno-red-zone a.c", ZC_FEAT_M68K_881 }
	};
	static const char *const refused_cpus[] = {
		"-m68000", "-m68010", "-m68020", "-m68060", "-mcpu=68020", "-mcpu=68060",
		"-march=68020", "-mcpu=cortex-a72", "-mcpu="
	};
	char line[128];
	size_t index;

	/* Each case sets the features its words say. */
	for (index = 0; index < ZC_COUNTOF(cases); index++)
		expect_features(cases[index].line, &zc_target_m68k, cases[index].features);

	/* The CPUs this target does not make code for. */
	for (index = 0; index < ZC_COUNTOF(refused_cpus); index++) {
		snprintf(line, sizeof(line), "--sysroot=/s --target m68k %s a.c", refused_cpus[index]);
		expect_usage_error(CCD_UTILITY_CC, line, "68030 and the 68040");
	}
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target m68k -m32 a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target m68k -m64 a.c", "unknown option");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target m68k -mabi=sysv a.c", "ABI");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target m68k -m68040 -m68020 a.c", "68030 and the 68040");
}

/* Checks the platform's default flags: read first, overridden by the command line, dropped for another target. */
static void
test_machine_defaults(void)
{
	static const char *const i386_soft = "--target i386 -march=i386 -msoft-float";
	static const char *const i486 = "--target i386 -march=i486";
	struct session session;

	/* This build gives no default flags (the tests are not built with the platform's). */
	CHECK_STR(ccd_default_machine_flags(), "");
	session_start(&session, CCD_UTILITY_CC);
	CHECK_STR(session.options.default_flags, "");
	session_stop(&session);

	/* The default flags choose the target and the features when the command line says nothing. */
	expect_default_features(i386_soft, "--sysroot=/s a.c", &zc_target_i386, ZC_FEAT_SOFT_FLOAT);
	expect_default_features(i486, "--sysroot=/s a.c", &zc_target_i386, ZC_FEAT_X86_486);
	expect_default_features("--target ppc32 -mcpu=ppc", "--sysroot=/s a.c", &zc_target_ppc32, 0);
	expect_default_features("--target ppc64 -mcpu=970 -mno-altivec", "--sysroot=/s a.c", &zc_target_ppc64, 0);
	expect_default_features("", "--sysroot=/s --target m68k a.c", &zc_target_m68k, ZC_FEAT_M68K_881);

	/* The command line adds to them, and the last word wins. */
	expect_default_features(i386_soft, "--sysroot=/s -march=i486 a.c", &zc_target_i386, ZC_FEAT_X86_486 | ZC_FEAT_SOFT_FLOAT);
	expect_default_features(i386_soft, "--sysroot=/s -march=i686 a.c", &zc_target_i386, ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686 | ZC_FEAT_SOFT_FLOAT);
	expect_default_features(i386_soft, "--sysroot=/s -mhard-float a.c", &zc_target_i386, 0);
	expect_default_features(i486, "--sysroot=/s -march=i386 a.c", &zc_target_i386, 0);
	expect_default_features(i486, "--sysroot=/s -msoft-float a.c", &zc_target_i386, ZC_FEAT_X86_486 | ZC_FEAT_SOFT_FLOAT);
	expect_default_features(i486, "--sysroot=/s --target i386 a.c", &zc_target_i386, ZC_FEAT_X86_486);

	/* A command line that names another target drops the platform's -m words: -msoft-float would be an error for arm64. */
	expect_default_features(i386_soft, "--sysroot=/s --target arm64 a.c", &zc_target_arm64, 0);
	expect_default_features(i386_soft, "--sysroot=/s --target x86_64 a.c", &zc_target_x86_64, 0);
	expect_default_features(i386_soft, "--sysroot=/s --target m68k a.c", &zc_target_m68k, ZC_FEAT_M68K_881);
	expect_default_features("--target ppc64 -mcpu=970 -mno-altivec", "--sysroot=/s --target ppc32 a.c", &zc_target_ppc32, 0);

	/* The platform's words are judged like any other: a bad one is an error. */
	session_start(&session, CCD_UTILITY_CC);
	session.options.default_flags = "--target i386 -march=i286";
	CHECK_I64(session_parse(&session, "--sysroot=/s a.c"), -1);
	CHECK_I64(session_log_has(&session, "levels"), 1);
	session_stop(&session);
}

/* Checks the closing of the feature bits and the macros they define. */
static void
test_machine_features(void)
{
	struct pp_options pp_options;
	struct pp_define *define;
	size_t index;
	size_t found;
	size_t base;
	size_t count;
	unsigned all_i386;
	int different;

	all_i386 = ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686;

	/* A 686 has the instructions of the 586 and the 486; a 586 those of the 486. */
	CHECK_U64(ccd_close_features(&zc_target_i386, ZC_FEAT_X86_686), all_i386);
	CHECK_U64(ccd_close_features(&zc_target_i386, ZC_FEAT_X86_586), ZC_FEAT_X86_486 | ZC_FEAT_X86_586);
	CHECK_U64(ccd_close_features(&zc_target_i386, ZC_FEAT_X86_486), ZC_FEAT_X86_486);
	CHECK_U64(ccd_close_features(&zc_target_i386, 0), 0);
	CHECK_U64(ccd_close_features(&zc_target_i386, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_X86_686), all_i386 | ZC_FEAT_SOFT_FLOAT);

	/* An m68k has the coprocessor unless it is a 68040 or soft float. */
	CHECK_U64(ccd_close_features(&zc_target_m68k, 0), ZC_FEAT_M68K_881);
	CHECK_U64(ccd_close_features(&zc_target_m68k, ZC_FEAT_SOFT_FLOAT), ZC_FEAT_SOFT_FLOAT);
	CHECK_U64(ccd_close_features(&zc_target_m68k, ZC_FEAT_M68K_040), ZC_FEAT_M68K_040);
	CHECK_U64(ccd_close_features(&zc_target_m68k, ZC_FEAT_M68K_040 | ZC_FEAT_M68K_881), ZC_FEAT_M68K_040);
	CHECK_U64(ccd_close_features(&zc_target_m68k, ZC_FEAT_M68K_881 | ZC_FEAT_SOFT_FLOAT), ZC_FEAT_SOFT_FLOAT);

	/* The other targets keep their bits. */
	CHECK_U64(ccd_close_features(&zc_target_ppc64, ZC_FEAT_PPC_FSQRT), ZC_FEAT_PPC_FSQRT);
	CHECK_U64(ccd_close_features(&zc_target_x86_64, 0), 0);
	CHECK_U64(ccd_close_features(&zc_target_ppc32, 0), 0);

	/* The macros of each feature set: [target, features, names that are defined, names that are not]. */
	pp_options_init(&pp_options, &zc_target_i386);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_i386, 0);
	CHECK_U64(pp_options.predefines.count, base + 10);
	ccd_add_feature_macros(&pp_options, &zc_target_i386, ZC_FEAT_SOFT_FLOAT);
	CHECK_U64(pp_options.predefines.count, base + 20);
	ccd_add_feature_macros(&pp_options, &zc_target_i386, ZC_FEAT_X86_486);
	CHECK_U64(pp_options.predefines.count, base + 20 + 2 + 10);
	pp_options_free(&pp_options);

	/* The ten lock-free macros of the CPU come with each set (a 386, 486 or 586 and up is one of three groups).  A 586: the 486's and the 586's (four more); a 686: all ten. */
	pp_options_init(&pp_options, &zc_target_i386);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_i386, ccd_close_features(&zc_target_i386, ZC_FEAT_X86_586));
	CHECK_U64(pp_options.predefines.count, base + 6 + 10);
	found = 0;
	for (index = base; index < pp_options.predefines.count; index++) {
		define = zc_vec_at(&pp_options.predefines, index);
		different = strcmp(define->text, "__pentium__=1");
		if (different == 0)
			found++;
		different = strcmp(define->text, "__i586=1");
		if (different == 0)
			found++;
		different = strcmp(define->text, "__i686__=1");
		if (different == 0)
			found += 100;
	}
	CHECK_U64(found, 2);
	pp_options_free(&pp_options);
	pp_options_init(&pp_options, &zc_target_i386);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_i386, all_i386);
	CHECK_U64(pp_options.predefines.count, base + 10 + 10);
	found = 0;
	for (index = base; index < pp_options.predefines.count; index++) {
		define = zc_vec_at(&pp_options.predefines, index);
		CHECK_I64(define->undefine, 0);
		different = strcmp(define->text, "__pentiumpro__=1");
		if (different == 0)
			found++;
		different = strcmp(define->text, "__i686=1");
		if (different == 0)
			found++;
		different = strcmp(define->text, "__i486__=1");
		if (different == 0)
			found++;
	}
	CHECK_U64(found, 3);
	pp_options_free(&pp_options);

	/* x86_64 without the vector registers does not compute with SSE: the two macros are removed, and only then. */
	pp_options_init(&pp_options, &zc_target_x86_64);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_x86_64, 0);
	CHECK_U64(pp_options.predefines.count, base);
	ccd_add_feature_macros(&pp_options, &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY);
	CHECK_U64(pp_options.predefines.count, base + 2);
	found = 0;
	for (index = base; index < pp_options.predefines.count; index++) {
		define = zc_vec_at(&pp_options.predefines, index);
		CHECK_I64(define->undefine, 1);
		different = strcmp(define->text, "__SSE_MATH__");
		if (different == 0)
			found++;
		different = strcmp(define->text, "__SSE2_MATH__");
		if (different == 0)
			found += 10;
	}
	CHECK_U64(found, 11);
	pp_options_free(&pp_options);

	/* arm64 without the floating-point registers has no floating point: __ARM_FP is removed, and only then. */
	pp_options_init(&pp_options, &zc_target_arm64);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_arm64, 0);
	CHECK_U64(pp_options.predefines.count, base);
	ccd_add_feature_macros(&pp_options, &zc_target_arm64, ZC_FEAT_GENERAL_REGS_ONLY);
	CHECK_U64(pp_options.predefines.count, base + 1);
	define = zc_vec_at(&pp_options.predefines, base);
	CHECK_I64(define->undefine, 1);
	different = strcmp(define->text, "__ARM_FP");
	CHECK_I64(different, 0);
	pp_options_free(&pp_options);

	/* riscv64 soft float: the soft-float macro is defined and the two of the floating-point registers are removed. */
	pp_options_init(&pp_options, &zc_target_riscv64);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_riscv64, 0);
	CHECK_U64(pp_options.predefines.count, base);
	ccd_add_feature_macros(&pp_options, &zc_target_riscv64, ZC_FEAT_GENERAL_REGS_ONLY);
	CHECK_U64(pp_options.predefines.count, base);
	ccd_add_feature_macros(&pp_options, &zc_target_riscv64, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY);
	CHECK_U64(pp_options.predefines.count, base + 3);
	found = 0;
	for (index = base; index < pp_options.predefines.count; index++) {
		define = zc_vec_at(&pp_options.predefines, index);
		different = strcmp(define->text, "__riscv_float_abi_soft=1");
		if (different == 0 && define->undefine == 0)
			found++;
		different = strcmp(define->text, "__riscv_flen");
		if (different == 0 && define->undefine != 0)
			found += 10;
		different = strcmp(define->text, "__riscv_float_abi_double");
		if (different == 0 && define->undefine != 0)
			found += 100;
	}
	CHECK_U64(found, 111);
	pp_options_free(&pp_options);

	/* m68k: the default is the 68030 with the 68881; a 68040 has the 68040's only; soft float drops the 68881. */
	pp_options_init(&pp_options, &zc_target_m68k);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_m68k, ZC_FEAT_M68K_881);
	CHECK_U64(pp_options.predefines.count, base + 3 + 10);
	found = 0;
	for (index = base; index < pp_options.predefines.count; index++) {
		define = zc_vec_at(&pp_options.predefines, index);
		different = strcmp(define->text, "__mc68030__=1");
		if (different == 0)
			found++;
		different = strcmp(define->text, "__mc68030=1");
		if (different == 0)
			found++;
		different = strcmp(define->text, "__HAVE_68881__=1");
		if (different == 0)
			found++;
	}
	CHECK_U64(found, 3);
	pp_options_free(&pp_options);
	/* m68k: 68030 and 68040 with hard float both define __HAVE_68881__ once; soft float drops it. */
	pp_options_init(&pp_options, &zc_target_m68k);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_m68k, ZC_FEAT_M68K_040);
	CHECK_U64(pp_options.predefines.count, base + 3 + 10);
	count = 0;
	for (index = base; index < pp_options.predefines.count; index++) {
		define = zc_vec_at(&pp_options.predefines, index);
		different = strcmp(define->text, "__mc68040__=1");
		if (different == 0)
			count++;
		different = strcmp(define->text, "__mc68040=1");
		if (different == 0)
			count++;
		different = strcmp(define->text, "__HAVE_68881__=1");
		if (different == 0)
			count++;
	}
	CHECK_U64(count, 3);
	pp_options_free(&pp_options);
	pp_options_init(&pp_options, &zc_target_m68k);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_m68k, ZC_FEAT_M68K_040 | ZC_FEAT_SOFT_FLOAT);
	CHECK_U64(pp_options.predefines.count, base + 2 + 10);
	pp_options_free(&pp_options);
	pp_options_init(&pp_options, &zc_target_m68k);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_m68k, ZC_FEAT_M68K_040 | ZC_FEAT_M68K_881);
	CHECK_U64(pp_options.predefines.count, base + 3 + 10);
	pp_options_free(&pp_options);
	pp_options_init(&pp_options, &zc_target_m68k);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_m68k, ZC_FEAT_SOFT_FLOAT);
	CHECK_U64(pp_options.predefines.count, base + 2 + 10);
	pp_options_free(&pp_options);

	/* The targets that have no CPU macros, and a run with no target. */
	pp_options_init(&pp_options, &zc_target_x86_64);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_x86_64, 0);
	ccd_add_feature_macros(&pp_options, &zc_target_x86_64, ZC_FEAT_X86_686 | ZC_FEAT_M68K_881);
	ccd_add_feature_macros(&pp_options, NULL, ZC_FEAT_X86_686);
	CHECK_U64(pp_options.predefines.count, base);
	pp_options_free(&pp_options);
	pp_options_init(&pp_options, &zc_target_ppc64);
	base = pp_options.predefines.count;
	ccd_add_feature_macros(&pp_options, &zc_target_ppc64, ZC_FEAT_PPC_FSQRT);
	CHECK_U64(pp_options.predefines.count, base + 10);
	pp_options_free(&pp_options);
}

/*
 * Returns the value of the predefined macro name among the predefines from index from on, or -1 when it is not defined.
 */
static int
predefine_value(
	const struct pp_options *pp_options,
	size_t from,
	const char *name)
{
	const struct pp_define *define;
	size_t length;
	size_t index;
	int different;

	/* A define reads "NAME=value" when it has a value. */
	length = strlen(name);
	for (index = from; index < pp_options->predefines.count; index++) {
		define = zc_vec_at(&pp_options->predefines, index);
		different = strncmp(define->text, name, length);
		if (different != 0)
			continue;
		if (define->text[length] != '=')
			continue;

		/* Succeeded: the value after the equal sign. */
		return atoi(define->text + length + 1);
	}

	/* Not defined. */
	return -1;
}

/*
 * Counts the predefines from index from on whose text starts with prefix.
 */
static size_t
count_predefines_with_prefix(
	const struct pp_options *pp_options,
	size_t from,
	const char *prefix)
{
	const struct pp_define *define;
	size_t count;
	size_t index;
	int different;

	/* Compares each text with the prefix. */
	count = 0;
	for (index = from; index < pp_options->predefines.count; index++) {
		define = zc_vec_at(&pp_options->predefines, index);
		different = strncmp(define->text, prefix, strlen(prefix));
		if (different == 0)
			count++;
	}

	/* Succeeded: the count. */
	return count;
}

/*
 * Checks the lock-free macros of the four targets with a lock-free table to apply.
 *
 * Expected values: [C17] 7.17.1p2 gives 2 for always lock-free and 1 for
 * lock-free for some objects (here: through the library); the widths of
 * the CPUs' own instructions are [SDM2] (CMPXCHG and XADD from the 486,
 * CMPXCHG8B from the 586), [PEM32] 8 (lwarx and stwcx.: 4 bytes), [PEM64] 8
 * (ldarx and stdcx.: 8 bytes) and [M68KPRM] CAS (4 bytes), and the type
 * sizes are those of each ABI's type table: 1, 1, 2, 4, 4, 2, 4, long (4,
 * 8 on ppc64), 8 and pointer (4, 8 on ppc64) bytes in the order of names.
 * So a type is 2 when its size is no more than the width and 1 otherwise.
 */
static void
test_atomic_lock_free_macros(void)
{
	static const char *const names[10] = {
		"__ZCC_ATOMIC_BOOL_LOCK_FREE",
		"__ZCC_ATOMIC_CHAR_LOCK_FREE",
		"__ZCC_ATOMIC_CHAR16_T_LOCK_FREE",
		"__ZCC_ATOMIC_CHAR32_T_LOCK_FREE",
		"__ZCC_ATOMIC_WCHAR_T_LOCK_FREE",
		"__ZCC_ATOMIC_SHORT_LOCK_FREE",
		"__ZCC_ATOMIC_INT_LOCK_FREE",
		"__ZCC_ATOMIC_LONG_LOCK_FREE",
		"__ZCC_ATOMIC_LLONG_LOCK_FREE",
		"__ZCC_ATOMIC_POINTER_LOCK_FREE"
	};
	static const struct {
		const char *target;
		unsigned features;
		int expected[10];
	} cases[] = {
		/* An i386 386: no atomic instruction at all, so every type goes through the library. */
		{ "i386", 0, { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 } },
		{ "i386", ZC_FEAT_SOFT_FLOAT, { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 } },
		/* A 486: 1, 2 and 4 bytes; the long long (8 bytes) is not. */
		{ "i386", ZC_FEAT_X86_486, { 2, 2, 2, 2, 2, 2, 2, 2, 1, 2 } },
		/* A 586: CMPXCHG8B takes the 8 bytes. */
		{ "i386", ZC_FEAT_X86_486 | ZC_FEAT_X86_586, { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 } },
		{ "i386", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686, { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 } },
		/* ppc32: 4 bytes. */
		{ "ppc32", 0, { 2, 2, 2, 2, 2, 2, 2, 2, 1, 2 } },
		/* ppc64: 8 bytes, the long is 8 bytes as well. */
		{ "ppc64", ZC_FEAT_PPC_FSQRT, { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 } },
		/* m68k: 4 bytes. */
		{ "m68k", ZC_FEAT_M68K_881, { 2, 2, 2, 2, 2, 2, 2, 2, 1, 2 } },
		{ "m68k", ZC_FEAT_M68K_040, { 2, 2, 2, 2, 2, 2, 2, 2, 1, 2 } },
		{ "m68k", ZC_FEAT_SOFT_FLOAT, { 2, 2, 2, 2, 2, 2, 2, 2, 1, 2 } }
	};
	static const char *const no_names[] = { "x86_64", "arm64", "riscv64" };
	const struct zc_target *target;
	struct pp_options pp_options;
	size_t base;
	size_t index;
	size_t name;
	int value;

	/* Each target and feature set has its ten macros with the expected values. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		target = zc_target_find(cases[index].target);
		CHECK_I64(target != NULL, 1);
		if (target == NULL)
			continue;

		pp_options_init(&pp_options, target);
		base = pp_options.predefines.count;
		ccd_add_feature_macros(&pp_options, target, ccd_close_features(target, cases[index].features));
		for (name = 0; name < 10; name++) {
			value = predefine_value(&pp_options, base, names[name]);
			CHECK_I64(value, cases[index].expected[name]);
		}

		/* Nothing but the ten, and no GCC name: a header that sees a GCC name chooses the GCC builtins. */
		CHECK_U64(count_predefines_with_prefix(&pp_options, 0, "__ZCC_ATOMIC_"), 10);
		CHECK_U64(count_predefines_with_prefix(&pp_options, 0, "__GCC_ATOMIC_"), 0);
		pp_options_free(&pp_options);
	}

	/* The three 64-bit targets of the first release have no such macros. */
	for (index = 0; index < ZC_COUNTOF(no_names); index++) {
		target = zc_target_find(no_names[index]);
		CHECK_I64(target != NULL, 1);
		if (target == NULL)
			continue;

		pp_options_init(&pp_options, target);
		ccd_add_feature_macros(&pp_options, target, ccd_close_features(target, target->default_features));
		CHECK_U64(count_predefines_with_prefix(&pp_options, 0, "__ZCC_ATOMIC_"), 0);
		CHECK_U64(count_predefines_with_prefix(&pp_options, 0, "__GCC_ATOMIC_"), 0);
		pp_options_free(&pp_options);
	}
}

/* Checks the position independent code choice and the default link kind of each target. */
static void
test_machine_pic_and_link(void)
{
	struct session session;
	int status;

	/* The 64-bit targets link dynamically by default, as before, and their objects are for a dynamic program. */
	session_start(&session, CCD_UTILITY_CC);
	CHECK_I64(session_parse(&session, "--sysroot=/s --target x86_64 a.c"), 0);
	CHECK_I64(ccd_finish_options(&session.options, &session.diag), 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_DYNAMIC);
	CHECK_I64(session.options.pic, 1);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	CHECK_I64(session_parse(&session, "--sysroot=/s --target arm64 -static a.c"), 0);
	CHECK_I64(ccd_finish_options(&session.options, &session.diag), 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_STATIC);
	CHECK_I64(session.options.pic, 0);
	session_stop(&session);

	/* The other targets link statically until their dynamic link exists; their code is then not position independent. */
	session_start(&session, CCD_UTILITY_CC);
	CHECK_I64(session_parse(&session, "--sysroot=/s --target i386 a.c"), 0);
	CHECK_I64(ccd_finish_options(&session.options, &session.diag), 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_STATIC);
	CHECK_I64(session.options.pic, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	CHECK_I64(session_parse(&session, "--sysroot=/s --target ppc32 -c a.c"), 0);
	CHECK_I64(ccd_finish_options(&session.options, &session.diag), 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_STATIC);
	CHECK_I64(session.options.pic, 0);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	CHECK_I64(session_parse(&session, "--sysroot=/s --target ppc64 a.c"), 0);
	CHECK_I64(ccd_finish_options(&session.options, &session.diag), 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_STATIC);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	CHECK_I64(session_parse(&session, "--sysroot=/s --target m68k a.c"), 0);
	CHECK_I64(ccd_finish_options(&session.options, &session.diag), 0);
	CHECK_I64(session.options.link_kind, CCD_LINK_STATIC);
	CHECK_I64(session.options.pic, 0);
	session_stop(&session);

	/* -fPIC and its kin ask for position independent code; the last of the two kinds of option wins. */
	expect_pic("--sysroot=/s --target i386 -fPIC a.c", 1);
	expect_pic("--sysroot=/s --target i386 -fpic a.c", 1);
	expect_pic("--sysroot=/s --target i386 -fPIE a.c", 1);
	expect_pic("--sysroot=/s --target i386 -fpie a.c", 1);
	expect_pic("--sysroot=/s --target i386 -fPIC -fno-pic a.c", 0);
	expect_pic("--sysroot=/s --target i386 -fPIC -fno-PIC a.c", 0);
	expect_pic("--sysroot=/s --target i386 -fPIC -fno-pie a.c", 0);
	expect_pic("--sysroot=/s --target i386 -fPIC -fno-PIE a.c", 0);
	expect_pic("--sysroot=/s --target i386 -fno-pic -fPIE a.c", 1);
	expect_pic("--sysroot=/s --target i386 -c -fno-pic a.c", 0);
	expect_pic("--sysroot=/s --target ppc32 -c -fpic a.c", 1);
	expect_pic("--sysroot=/s --target i386 -static -fPIC a.c", 1);

	/* An output that is dynamic needs position independent code; -pie and -shared ask for a dynamic output. */
	expect_pic("--sysroot=/s --target i386 -pie a.c", 1);
	expect_pic("--sysroot=/s --target ppc32 -shared -o x.so a.c", 1);
	expect_pic("--sysroot=/s --target i386 -c -pie a.c", 1);
	expect_pic("--sysroot=/s --target ppc32 -Bdynamic a.c", 1);
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -pie -fno-pic a.c", "position independent");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target i386 -shared -o x.so -fno-pie a.c", "position independent");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc32 -pie -fno-pic a.c", "position independent");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target ppc32 -Bdynamic -fno-PIC a.c", "position independent");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target i386 -c -pie -fno-pic a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target i386 -static -fno-pic a.c");

	/* The code of the other targets is always position independent, so -fno-pic never stops a dynamic link. */
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target x86_64 -fno-pic a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target arm64 -pie -fno-pie a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target riscv64 -shared -o x.so -fno-pic a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target ppc64 -pie -fno-pic a.c");
	expect_pic("--sysroot=/s --target ppc64 -pie -fno-pic a.c", 0);

	/* m68k has no run-time loader: a dynamic link is refused, a static link and an object are not. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target m68k -pie a.c", "no dynamic link");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target m68k -shared -o x.so a.c", "no dynamic link");
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s --target m68k -Bdynamic a.c", "no dynamic link");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target m68k -static a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target m68k -c -shared a.c");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s --target m68k -Bstatic a.c");

	/* The targets that can link dynamically say so, and the others do not. */
	CHECK_I64(ccd_target_has_dynamic_link(&zc_target_x86_64), 1);
	CHECK_I64(ccd_target_has_dynamic_link(&zc_target_arm64), 1);
	CHECK_I64(ccd_target_has_dynamic_link(&zc_target_riscv64), 1);
	CHECK_I64(ccd_target_has_dynamic_link(&zc_target_i386), 0);
	CHECK_I64(ccd_target_has_dynamic_link(&zc_target_ppc32), 0);
	CHECK_I64(ccd_target_has_dynamic_link(&zc_target_ppc64), 0);
	CHECK_I64(ccd_target_has_dynamic_link(&zc_target_m68k), 0);
	CHECK_I64(ccd_target_has_dynamic_link(NULL), 0);

	/* The module gets the features and the choice of the options. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target i386 -march=i586 -msoft-float -fPIC a.c");
	CHECK_I64(status, 0);
	CHECK_I64(ccd_finish_options(&session.options, &session.diag), 0);
	{
		struct ir_module module;

		ir_module_init(&module, session.options.target, &session.diag);
		CHECK_U64(module.features, 0);
		CHECK_I64(module.pic, 0);
		set_module_options(&session.options, &module);
		CHECK_U64(module.features, ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_SOFT_FLOAT);
		CHECK_I64(module.pic, 1);
		ir_module_free(&module);
	}
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--sysroot=/s --target m68k a.c");
	CHECK_I64(status, 0);
	CHECK_I64(ccd_finish_options(&session.options, &session.diag), 0);
	{
		struct ir_module module;

		ir_module_init(&module, session.options.target, &session.diag);
		set_module_options(&session.options, &module);
		CHECK_U64(module.features, ZC_FEAT_M68K_881);
		CHECK_I64(module.pic, 0);
		ir_module_free(&module);
	}
	session_stop(&session);
}

/* Checks that cc takes a C header: it is checked as C and an empty file stands for the precompiled header. */
static void
test_header_end_to_end(void)
{
	char command[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	struct zc_buf output;
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_header_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* A header with static names nothing in it uses compiles under -Wall -Werror, and leaves an empty file next to it. */
	write_file_in_run("w.h", "static int unused_function(void) { return 0; }\nstatic int unused_variable;\nint arr[];\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -Wall -Werror -x c-header -c w.h --sysroot /s -nostdinc 2> w.err", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/w.h.gch", run_directory);
	read_binary(path, &output);
	CHECK_U64(output.length, 0);
	zc_buf_free(&output);

	/* -o names the file. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -x c-header -c w.h -o o.gch --sysroot /s -nostdinc 2> w.err", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/o.gch", run_directory);
	CHECK_I64(file_exists(path), 1);

	/* A header with an error fails and leaves no file. */
	write_file_in_run("bad.h", "int x = ;\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -x c-header -c bad.h --sysroot /s -nostdinc 2> bad.err", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(path, sizeof(path), "%s/bad.h.gch", run_directory);
	CHECK_I64(file_exists(path), 0);

	/* Headers alone make nothing to link. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -x c-header w.h --sysroot /s -nostdinc 2> w.err", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/a.out", run_directory);
	CHECK_I64(file_exists(path), 0);

	/* A header's macro writes an attribute with a prefix, and the macro reads the same in every edition before C23. */
	write_file_in_run("attr.h", "#define USED [[gnu::used]]\n");
	write_file_in_run("attr.c", "#include \"attr.h\"\nUSED static int x;\n");
	snprintf(command, sizeof(command), "cd '%s' && for s in c89 c99 c11 gnu17; do '%s/cc' -std=$s -Werror -c attr.c -o attr.o --sysroot /s -nostdinc 2> attr.err || exit 1; done", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
}

/* Runs a tool with words in the run's directory "extra", without a sysroot, and keeps its output in out.txt and err.txt there: the exit status. */
static int
run_in_extra(
	const char *host_bin,
	const char *tool,
	const char *words)
{
	char command[PATH_MAX_TEST];
	const char *sysroot;
	int different;
	int status;

	/* Only the drivers know the sysroot. */
	sysroot = "--sysroot /nonexistent";
	different = strcmp(tool, "cpp");
	if (different == 0)
		sysroot = "";
	different = strcmp(tool, "as");
	if (different == 0)
		sysroot = "";

	/* x86_64 is the target, so that the result does not depend on the machine. */
	snprintf(command, sizeof(command), "cd '%s/extra' && '%s/%s' --target x86_64 %s %s > out.txt 2> err.txt", run_directory, host_bin, tool, sysroot, words);
	status = run_command(command);
	return status;
}

/* Runs a command of the shell in the run's directory "extra": the exit status. */
static int
run_command_in_extra(
	const char *words)
{
	char command[PATH_MAX_TEST];
	int status;

	/* The command follows the change of the directory. */
	snprintf(command, sizeof(command), "cd '%s/extra' && %s", run_directory, words);
	status = run_command(command);
	return status;
}

/* Tells whether a file in the run's directory "extra" has text: 1 or 0. */
static int
extra_has(
	const char *name,
	const char *text)
{
	char path[PATH_MAX_TEST];
	struct zc_buf content;
	const char *found;

	/* Reads the file and searches it. */
	snprintf(path, sizeof(path), "%s/extra/%s", run_directory, name);
	read_text(path, &content);
	found = strstr((const char *)content.data, text);
	zc_buf_free(&content);
	if (found == NULL)
		return 0;

	/* The text is there. */
	return 1;
}

/* Tells whether a file is in the run's directory "extra": 1 or 0. */
static int
extra_exists(
	const char *name)
{
	char path[PATH_MAX_TEST];
	int exists;

	/* The name is one of the directory's. */
	snprintf(path, sizeof(path), "%s/extra/%s", run_directory, name);
	exists = file_exists(path);
	return exists;
}

/* Checks -r (one object made of the inputs) and the link's options when no link is done. */
static void
test_relocatable_end_to_end(void)
{
	const char *host_bin;
	char path[PATH_MAX_TEST];
	struct zc_buf object;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_relocatable_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/r1.c", "int r2(void);\nint r1(void) { return r2(); }\n");
	write_file_in_run("extra/r2.c", "int r2(void) { return undefined_yet; }\n");
	write_file_in_run("extra/r3.c", "extern int undefined_yet;\nint r2(void) { return undefined_yet; }\n");

	/* The linker is given -r, and neither the start file nor a library. */
	status = run_in_extra(host_bin, "cc", "-v -r r1.c r3.c -o r.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "\nld -r "), 1);
	CHECK_I64(extra_has("err.txt", "crt"), 0);
	CHECK_I64(extra_has("err.txt", "libc"), 0);
	CHECK_I64(extra_has("err.txt", "--dynamic-linker"), 0);

	/* The output is a relocatable file (ET_REL) for the target, and it is an input of another -r. */
	snprintf(path, sizeof(path), "%s/extra/r.o", run_directory);
	read_binary(path, &object);
	CHECK(object.length > 64);
	if (object.length > 64) {
		CHECK_I64(object.data[16], 1);
		CHECK_I64(object.data[17], 0);
	}
	zc_buf_free(&object);
	status = run_in_extra(host_bin, "cc", "-r -static r.o -o rr.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_exists("rr.o"), 1);

	/* A library is taken from its archive, not from its shared object, whether -r is the driver's word or the linker's. */
	write_file_in_run("extra/lib.c", "int undefined_yet = 7;\n");
	status = run_in_extra(host_bin, "cc", "-c lib.c -o liblib.a");
	CHECK_I64(status, 0);
	status = run_in_extra(host_bin, "cc", "-shared -nostdlib lib.c -o liblib.so");
	CHECK_I64(status, 0);
	status = run_in_extra(host_bin, "cc", "-v -r r3.c -L. -llib -o rl.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "liblib.a"), 1);
	CHECK_I64(extra_has("err.txt", "liblib.so"), 0);
	CHECK_I64(extra_exists("rl.o"), 1);
	status = run_in_extra(host_bin, "cc", "-v -nostdlib r3.c -L. -llib -Wl,-r -o rw.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "liblib.so"), 0);
	CHECK_I64(extra_exists("rw.o"), 1);
	status = run_in_extra(host_bin, "cc", "-v -shared -nostdlib r3.c -L. -llib -o rs.so");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "liblib.so"), 1);

	/* -no-pie is about a program: -r and the commands without a link succeed with it. */
	status = run_in_extra(host_bin, "cc", "-r -no-pie r1.c -o rn.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_exists("rn.o"), 1);
	status = run_in_extra(host_bin, "cc", "-no-pie -r r1.c -o rn2.o");
	CHECK_I64(status, 0);
	status = run_in_extra(host_bin, "cc", "-c -no-pie r1.c");
	CHECK_I64(status, 0);
	status = run_in_extra(host_bin, "cc", "-E -no-pie r1.c");
	CHECK_I64(status, 0);
	status = run_in_extra(host_bin, "cc", "-S -no-pie r1.c");
	CHECK_I64(status, 0);
	status = run_in_extra(host_bin, "cc", "-no-pie r1.c -o rn");
	CHECK_I64(status, 2);
	CHECK_I64(extra_has("err.txt", "-no-pie is not supported"), 1);

	/* A source that fails leaves no output. */
	status = run_in_extra(host_bin, "cc", "-r r1.c r2.c -o rf.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_exists("rf.o"), 0);

	/* The options of the link say nothing with -c, even with -Werror. */
	status = run_in_extra(host_bin, "cc", "-Werror -c -r -lm -Wl,-z,now -Xlinker --bogus r1.c -o rc.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "unused"), 0);
	CHECK_I64(extra_exists("rc.o"), 1);
}

/* Checks the words for the assembler (-Wa, and -Xassembler): they reach it, one it does not know is an error, and they are no matter when nothing is assembled. */
static void
test_assembler_words_end_to_end(void)
{
	static const char *const unused[] = {
		"-E -Wa,--bogus wa.c",
		"-S -Wa,--bogus wa.c",
		"-M -Wa,--bogus wa.c",
		"-fsyntax-only -Wa,--bogus wa.c",
		"-E -Wa,--version wa.c",
		"-S -Xassembler --bogus wa.c",
		"-c -Wa,--bogus -x c-header wa.h",
		"-r -Wa,--bogus wa.o -o wj.o"
	};
	const char *host_bin;
	size_t index;
	int status;

	/* An argument is needed, the list's words between two commas may be missing. */
	expect_usage_error(CCD_UTILITY_CC, "--sysroot=/s -c a.c -Xassembler", "needs an argument");
	expect_accepted(CCD_UTILITY_CC, "--sysroot=/s -c a.c -Wa,");

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_assembler_words_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/wa.c", "int wa(void) { return 1; }\n");
	write_file_in_run("extra/wa.h", "int wa(void);\n");
	write_file_in_run("extra/ww.s", "\t.warning \"careful\"\n\t.text\nww:\tret\n");

	/* The words that are often given are taken, and the object is made. */
	status = run_in_extra(host_bin, "cc", "-Werror -c -Wa,--noexecstack,,--64 -Xassembler -g -Wa, wa.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_exists("wa.o"), 1);
	CHECK_I64(extra_has("err.txt", "warning"), 0);

	/* A word the assembler does not know is an error that names it, before anything is made. */
	status = run_in_extra(host_bin, "cc", "-c -Wa,--noexecstack,--bogus wa.c -o wb.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "unknown assembler option `--bogus'"), 1);
	CHECK_I64(extra_exists("wb.o"), 0);
	status = run_in_extra(host_bin, "cc", "-c -Xassembler --bogus ww.s -o wb.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "unknown assembler option `--bogus'"), 1);
	status = run_in_extra(host_bin, "cc", "-r -Wa,--bogus wa.c -o wb.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_exists("wb.o"), 0);

	/* The output, the target and the inputs are the driver's to name. */
	status = run_in_extra(host_bin, "cc", "-c -Wa,-o,wc.o wa.c -o wb.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "unknown assembler option `-o'"), 1);
	status = run_in_extra(host_bin, "cc", "-c -Wa,ww.s wa.c -o wb.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "unknown assembler option `ww.s'"), 1);
	CHECK_I64(extra_exists("wb.o"), 0);

	/* A word for another CPU is refused as the assembler does. */
	status = run_in_extra(host_bin, "cc", "--target arm64 -c -Wa,--64 wa.c -o wb.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "option --64 needs the x86_64 target"), 1);
	status = run_in_extra(host_bin, "cc", "-c -Wa,--32 wa.c -o wb.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "option --32 needs the i386 target"), 1);
	status = run_in_extra(host_bin, "cc", "--target i386 -c -Wa,--32 wa.c -o wb32.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_exists("wb32.o"), 1);

	/* -Wa,-I appends directories for .include and .incbin after -I. */
	make_directory_in_run("extra/asinc1");
	make_directory_in_run("extra/asinc2");
	write_file_in_run("extra/asinc1/a.inc", "\t.byte 0x55\n");
	write_file_in_run("extra/asinc2/b.inc", "\t.byte 0x66\n");
	write_file_in_run("extra/asinc2/b.bin", "\x77");
	write_file_in_run("extra/wainc.s", "\t.data\n\t.include \"a.inc\"\n\t.include \"b.inc\"\n\t.incbin \"b.bin\"\n");
	status = run_in_extra(host_bin, "cc", "-c -Wa,-Iasinc1 -Wa,-I,asinc2 wainc.s -o wainc.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_exists("wainc.o"), 1);

	/* The words are no matter when nothing is assembled. */
	for (index = 0; index < ZC_COUNTOF(unused); index++) {
		status = run_in_extra(host_bin, "cc", unused[index]);
		if (status != 0)
			printf("  refused: %s\n", unused[index]);
		CHECK_I64(status, 0);
		CHECK_I64(extra_has("err.txt", "bogus"), 0);
		CHECK_I64(extra_has("out.txt", "zedBSD as"), 0);
	}

	/* The switches of the warnings: none, all again, and as errors; the last one wins. */
	status = run_in_extra(host_bin, "cc", "-c ww.s -o w1.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "careful"), 1);
	status = run_in_extra(host_bin, "cc", "-c -Wa,-W ww.s -o w1.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "careful"), 0);
	status = run_in_extra(host_bin, "cc", "-c -Wa,--no-warn ww.s -o w1.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "careful"), 0);
	status = run_in_extra(host_bin, "cc", "-c -Wa,--no-warn,--warn ww.s -o w1.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "careful"), 1);
	status = run_in_extra(host_bin, "cc", "-c -Wa,--fatal-warnings ww.s -o w2.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "careful"), 1);
	CHECK_I64(extra_exists("w2.o"), 0);

	/* --fatal-warnings is about the assembler's warnings, not the compiler's. */
	write_file_in_run("extra/wn.c", "#warning note\nint wn;\n");
	status = run_in_extra(host_bin, "cc", "-c -Wa,--fatal-warnings wn.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "note"), 1);

	/* The words change the assembler's run alone: a source compiled after an assembled one has its own warnings as before. */
	write_file_in_run("extra/wq.s", "\t.text\nwq:\tret\n");
	status = run_in_extra(host_bin, "cc", "-c -Wa,--no-warn ww.s wn.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "careful"), 0);
	CHECK_I64(extra_has("err.txt", "warning: #warning: note"), 1);
	status = run_in_extra(host_bin, "cc", "-c -Wa,--fatal-warnings wq.s wn.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: #warning: note"), 1);
	CHECK_I64(extra_has("err.txt", "error"), 0);

	/* The command's own -w holds for the assembler too; -Werror is about the compiler's warnings, in a C source with an asm statement as well. */
	status = run_in_extra(host_bin, "cc", "-w -c ww.s");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "careful"), 0);
	status = run_in_extra(host_bin, "cc", "-Werror -c ww.s -o w3.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: careful"), 1);
	CHECK_I64(extra_exists("w3.o"), 1);
	write_file_in_run("extra/wi.c", "__asm__(\".warning \\\"careful\\\"\");\nint wi;\n");
	status = run_in_extra(host_bin, "cc", "-Werror -c wi.c -o w4.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: careful"), 1);
	CHECK_I64(extra_exists("w4.o"), 1);

	/* With -Werror the assembler's own word still makes errors of its warnings. */
	status = run_in_extra(host_bin, "cc", "-Werror -Wa,--fatal-warnings -c ww.s -o w5.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "error: careful"), 1);
	CHECK_I64(extra_exists("w5.o"), 0);

	/* --version prints the assembler's identity in place of the work; a word before it is judged first. */
	status = run_in_extra(host_bin, "cc", "-c -Wa,--version,--bogus wa.c -o wv.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("out.txt", "zedBSD as 0.1\nTarget: x86_64"), 1);
	CHECK_I64(extra_exists("wv.o"), 0);
	status = run_in_extra(host_bin, "cc", "-c -Wa,--bogus,--version wa.c -o wv.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("out.txt", "zedBSD as"), 0);

	/* -v prints the assembler's version line and goes on. */
	status = run_in_extra(host_bin, "cc", "-c -Wa,-v wa.c -o wv.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "zedBSD as 0.1 (target x86_64)\n"), 1);
	CHECK_I64(extra_exists("wv.o"), 1);
}

/* Checks what -Werror does: a warning of any stage of the compiler leaves no output, and the driver's and the linker's own warnings stay warnings. */
static void
test_warnings_as_errors_end_to_end(void)
{
	static const char *const modes[] = { "-c", "-S", "-E", "-fsyntax-only", "-M" };
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_warnings_as_errors_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/en.c", "int en;");
	write_file_in_run("extra/eo.c", "int eo;\n");
	write_file_in_run("extra/ew.c", "#warning note\nint ew;\n");

	/* A warning made while the source is opened (its last line has no new-line) leaves no object, no assembly text and no dependency rule. */
	status = run_in_extra(host_bin, "cc", "-pedantic -Werror -c en.c -o en1.o -MD -MF en1.d");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "error: no newline at end of file"), 1);
	CHECK_I64(extra_exists("en1.o"), 0);
	CHECK_I64(extra_exists("en1.d"), 0);
	status = run_in_extra(host_bin, "cc", "-pedantic -Werror -S en.c -o en1.s");
	CHECK_I64(status, 1);
	CHECK_I64(extra_exists("en1.s"), 0);
	status = run_in_extra(host_bin, "cc", "-pedantic -Werror -r en.c -o en2.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_exists("en2.o"), 0);

	/* The failure is that source's alone: the next one still gets its object. */
	status = run_in_extra(host_bin, "cc", "-pedantic -Werror -c en.c eo.c");
	CHECK_I64(status, 1);
	CHECK_I64(extra_exists("en.o"), 0);
	CHECK_I64(extra_exists("eo.o"), 1);

	/* Without -Werror the warning is a warning, and the object is made. */
	status = run_in_extra(host_bin, "cc", "-pedantic -c en.c -o en3.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: no newline at end of file"), 1);
	CHECK_I64(extra_exists("en3.o"), 1);

	/* A file for the linker that no link takes is not a fault of the source; the sources after it have their errors as before. */
	status = run_in_extra(host_bin, "cc", "-c -Werror en.c en3.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: en3.o: the file is unused"), 1);
	CHECK_I64(extra_exists("en.o"), 1);
	status = run_in_extra(host_bin, "cc", "-c -Werror en3.o ew.c");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "warning: en3.o: the file is unused"), 1);
	CHECK_I64(extra_has("err.txt", "error: #warning: note"), 1);
	CHECK_I64(extra_exists("ew.o"), 0);

	/* Such a file makes no output, so -o names the output of the one source beside it; two sources have two. */
	status = run_in_extra(host_bin, "cc", "-c eo.c en3.o -o eo2.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: en3.o: the file is unused"), 1);
	CHECK_I64(extra_exists("eo2.o"), 1);
	write_file_in_run("extra/libno.a", "!<arch>\n");
	status = run_in_extra(host_bin, "cc", "-S en3.o eo.c libno.a -o eo2.s");
	CHECK_I64(status, 0);
	CHECK_I64(extra_exists("eo2.s"), 1);
	status = run_in_extra(host_bin, "cc", "-E en3.o eo.c -o eo2.i");
	CHECK_I64(status, 0);
	CHECK_I64(extra_exists("eo2.i"), 1);
	status = run_in_extra(host_bin, "cc", "-c en3.o eo.c en.c -o eo3.o");
	CHECK_I64(status, 2);
	CHECK_I64(extra_has("err.txt", "more than one source file"), 1);
	CHECK_I64(extra_exists("eo3.o"), 0);

	/* A file that is not there is an error, whatever stage the command stops at; the source beside it still gets its output. */
	for (index = 0; index < ZC_COUNTOF(modes); index++) {
		snprintf(command, sizeof(command), "%s missing.o", modes[index]);
		status = run_in_extra(host_bin, "cc", command);
		CHECK_I64(status, 1);
		CHECK_I64(extra_has("err.txt", "error: missing.o: "), 1);
		CHECK_I64(extra_has("err.txt", "unused"), 0);
	}

	status = run_in_extra(host_bin, "cc", "-c -w missing.o");
	CHECK_I64(status, 1);
	status = run_in_extra(host_bin, "cc", "-c eo.c missing.o -o eo4.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_exists("eo4.o"), 1);
	status = run_in_extra(host_bin, "cc", "-S missing.s");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "error: missing.s: "), 1);

	/* A directory is there. */
	status = run_in_extra(host_bin, "cc", "-c .");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: .: the file is unused"), 1);

	/* A .s has no use before the assembler: the warning of that stays one too. */
	write_file_in_run("extra/es.s", "\t.text\n");
	status = run_in_extra(host_bin, "cc", "-Werror -S es.s");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: es.s: the file is already assembly"), 1);
	status = run_in_extra(host_bin, "cc", "-Werror -fsyntax-only es.s");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: es.s: the file is assembly"), 1);
	status = run_in_extra(host_bin, "cc", "-Werror -E es.s");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: es.s: the file is not preprocessed"), 1);
	status = run_in_extra(host_bin, "cc", "-Werror -S es.s ew.c");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "error: #warning: note"), 1);

	/* A warning of the linker: a common symbol larger than the definition that replaces it. */
	write_file_in_run("extra/lc.s", "\t.comm lc,16,4\n");
	write_file_in_run("extra/ld.s", "\t.data\n\t.globl lc\n\t.type lc,@object\n\t.size lc,4\nlc:\t.long 1\n");
	status = run_in_extra(host_bin, "cc", "-Werror -r lc.s ld.s -o lw.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: lc.s: common symbol `lc' is larger"), 1);
	CHECK_I64(extra_exists("lw.o"), 1);
}

/* Checks -Wno-error in cc and cpp: it takes back an earlier -Werror, and leaves the errors of -pedantic-errors. */
static void
test_no_werror_end_to_end(void)
{
	static const struct {
		const char *words;
		const char *source;
		int expected;
	} cases[] = {
		{ "-Werror -Wno-error", "nw.c", 0 },
		{ "-Wno-error -Werror", "nw.c", 1 },
		{ "-Werror -Wno-error -Werror", "nw.c", 1 },
		{ "-pedantic-errors -Wno-error", "nw.c", 1 },
		{ "-Wno-error -pedantic-errors", "nw.c", 1 },
		{ "-pedantic-errors -Wno-error", "pe.c", 1 },
		{ "-Wno-error -pedantic-errors", "pe.c", 1 }
	};
	static const char *const tools[] = { "cc -E", "cpp" };
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t tool;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_no_werror_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/nw.c", "#warning note\nint nw;\n");
	write_file_in_run("extra/pe.c", "#if 0b1\n#endif\nint pe;\n");
	write_file_in_run("extra/nt.c", "int nt;\n");

	/* Each line of words, in the compiler driver and in the preprocessor. */
	for (tool = 0; tool < ZC_COUNTOF(tools); tool++) {
		for (index = 0; index < ZC_COUNTOF(cases); index++) {
			snprintf(command, sizeof(command), "'%s'/%s --target=x86_64 -nostdinc %s %s > out.txt 2> err.txt", host_bin, tools[tool], cases[index].words, cases[index].source);
			status = run_command_in_extra(command);
			if (status != cases[index].expected)
				printf("  %s %s %s\n", tools[tool], cases[index].words, cases[index].source);
			CHECK_I64(status, cases[index].expected);

			/* A command that goes on still writes its warning. */
			if (cases[index].expected == 0)
				CHECK_I64(extra_has("err.txt", "warning: #warning: note"), 1);
		}
	}

	/* The object is made once the warning is a warning again. */
	status = run_in_extra(host_bin, "cc", "-Werror -Wno-error -c nw.c -o nw.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: #warning: note"), 1);
	CHECK_I64(extra_exists("nw.o"), 1);

	/* -Wno-error read from a response file counts at the place of the file's name. */
	write_file_in_run("extra/nw-args", "-Wno-error\n");
	status = run_in_extra(host_bin, "cc", "-Werror @nw-args -c nw.c -o na.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: #warning: note"), 1);
	CHECK_I64(extra_exists("na.o"), 1);

	/* The warning about -flto is one of the warnings -Wno-error leaves alone. */
	status = run_in_extra(host_bin, "cc", "-Werror -Wno-error -flto -c nt.c -o nt.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: option `-flto' is not supported"), 1);
	CHECK_I64(extra_exists("nt.o"), 1);
}

/* Checks the options about a missing new-line in cc and cpp: which of them make a warning (1) or an error (2) of it, and which nothing (0). */
static void
test_newline_eof_end_to_end(void)
{
	static const struct {
		const char *words;
		int expected;
	} cases[] = {
		{ "nl.c", 0 },
		{ "-pedantic nl.c", 1 },
		{ "-Wnewline-eof nl.c", 1 },
		{ "-pedantic -Wno-newline-eof nl.c", 0 },
		{ "-Wno-newline-eof -pedantic nl.c", 0 },
		{ "-pedantic-errors -Wno-newline-eof nl.c", 0 },
		{ "-Wno-newline-eof -Wnewline-eof nl.c", 1 },
		{ "-Wnewline-eof -Wno-newline-eof nl.c", 0 },
		{ "-Wnewline-eof -w nl.c", 0 },
		{ "-Wpedantic nl.c", 1 },
		{ "-Wpedantic -Wno-pedantic nl.c", 0 },
		{ "-Wno-pedantic -pedantic nl.c", 1 },
		{ "-pedantic-errors nl.c", 1 },
		{ "-pedantic-errors -Wno-pedantic nl.c", 0 },
		{ "-pedantic-errors -Wnewline-eof nl.c", 1 },
		{ "-pedantic-errors -Wno-error=newline-eof nl.c", 1 },
		{ "-pedantic-errors -w nl.c", 0 },
		{ "-Werror=newline-eof nl.c", 2 },
		{ "-Werror=newline-eof -Wnewline-eof nl.c", 2 },
		{ "-Werror=newline-eof -Wno-newline-eof nl.c", 0 },
		{ "-Wno-newline-eof -Werror=newline-eof nl.c", 2 },
		{ "-Werror=newline-eof -Wno-error=newline-eof nl.c", 1 },
		{ "-Werror=newline-eof -Wno-error nl.c", 2 },
		{ "-pedantic-errors -Werror=newline-eof -Wno-error=newline-eof nl.c", 1 },
		{ "-Wno-error=newline-eof nl.c", 0 },
		{ "-Werror=newline-eof -w nl.c", 0 }
	};
	static const char *const tools[] = { "cc -E", "cpp" };
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t tool;
	size_t index;
	int expected_status;
	int warns;
	int fails;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_newline_eof_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/nl.c", "#include \"nl.h\"\nint nl;\n");
	write_file_in_run("extra/nl.h", "int nh;");

	/* Each line of words, in the compiler driver and in the preprocessor. */
	for (tool = 0; tool < ZC_COUNTOF(tools); tool++) {
		for (index = 0; index < ZC_COUNTOF(cases); index++) {
			snprintf(command, sizeof(command), "'%s'/%s --target=x86_64 -nostdinc %s > out.txt 2> err.txt", host_bin, tools[tool], cases[index].words);
			status = run_command_in_extra(command);
			warns = extra_has("err.txt", "nl.h:1:8: warning: no newline at end of file");
			fails = extra_has("err.txt", "nl.h:1:8: error: no newline at end of file");
			if (warns + 2 * fails != cases[index].expected)
				printf("  %s %s\n", tools[tool], cases[index].words);
			CHECK_I64(warns + 2 * fails, cases[index].expected);

			/* Only an error fails the command. */
			expected_status = 0;
			if (cases[index].expected == 2)
				expected_status = 1;
			CHECK_I64(status, expected_status);
		}
	}

	/* -Werror makes an error of it. */
	status = run_in_extra(host_bin, "cc", "-Werror -Wnewline-eof -nostdinc -c nl.c -o nl.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "error: no newline at end of file"), 1);
	CHECK_I64(extra_exists("nl.o"), 0);

	/* So does the word for this one, and no object is made. */
	status = run_in_extra(host_bin, "cc", "-Werror=newline-eof -nostdinc -c nl.c -o nl.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_exists("nl.o"), 0);
}

/* Checks the @file arguments: they are read by the drivers before the options, and one that cannot be read is a usage error. */
static void
test_response_files_end_to_end(void)
{
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_response_files_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/rf.c", "const char *rf = TEXT;\nint value = VALUE;\n");
	write_file_in_run("extra/rf-all", "-c rf.c '-DTEXT=\"a b\"'\n@rf-value -o\nrf1.o\n");
	write_file_in_run("extra/rf-value", "-DVALUE=7");
	write_file_in_run("extra/rf-operand", "rf.c");
	write_file_in_run("extra/rf-name", "rf2.o");
	write_file_in_run("extra/rf-self", "@rf-self");

	/* The object is the one that the same words make on the command line. */
	status = run_in_extra(host_bin, "cc", "-c rf.c '-DTEXT=\"a b\"' -DVALUE=7 -o rf0.o");
	CHECK_I64(status, 0);
	status = run_in_extra(host_bin, "cc", "@rf-all");
	CHECK_I64(status, 0);
	status = run_command_in_extra("cmp rf0.o rf1.o");
	CHECK_I64(status, 0);

	/* The argument of an option and an operand behind -- are read too. */
	status = run_in_extra(host_bin, "cc", "-c -DTEXT=0 @rf-value -o @rf-name -- @rf-operand");
	CHECK_I64(status, 0);
	CHECK_I64(extra_exists("rf2.o"), 1);

	/* A file that is not there is an operand with that name, which is not there either. */
	status = run_in_extra(host_bin, "cc", "-c @rf-missing");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "error: @rf-missing: "), 1);

	/* An operand of that name that is there is only unused. */
	write_file_in_run("extra/@rf-none", "");
	status = run_in_extra(host_bin, "cc", "-c @rf-none");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: @rf-none: the file is unused"), 1);

	/* One that names itself, and a directory, are usage errors. */
	status = run_in_extra(host_bin, "cc", "-c @rf-self");
	CHECK_I64(status, 2);
	CHECK_I64(extra_has("err.txt", "cc: error: more than 2000 response files"), 1);
	status = run_in_extra(host_bin, "cc", "-c rf.c @.");
	CHECK_I64(status, 2);
	CHECK_I64(extra_has("err.txt", "cc: error: response file `.': "), 1);
}

/* Checks that cc keeps the comma of ", ## a" for a macro with only a variable parameter in ISO C as named, and drops it otherwise. */
static void
test_named_variadic_end_to_end(void)
{
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_named_variadic_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/nv.c", "#define P(a...) p(0, ## a)\nP()\n");

	/* -std=c17 names ISO C, so the comma stays; without it, it goes. */
	status = run_in_extra(host_bin, "cc", "-std=c17 -E -P nv.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("out.txt", "p(0,)"), 1);
	status = run_in_extra(host_bin, "cc", "-E -P nv.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("out.txt", "p(0)"), 1);
}

/* Checks -flto: a warning that build systems understand and an ordinary object, an error with -Werror, and nothing after -fno-lto or where no code is made. */
static void
test_lto_end_to_end(void)
{
	static const char *const silent[] = {
		"-Werror -fno-lto -c lt.c",
		"-Werror -flto=auto -fno-lto -c lt.c",
		"-Werror -flto -E lt.c",
		"-Werror -flto -fsyntax-only lt.c",
		"-Werror -flto -M lt.c",
		"-w -flto -c lt.c"
	};
	const char *host_bin;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_lto_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/lt.c", "int lt(void) { return 1; }\n");

	/* The object is the one that is made without the option. */
	status = run_in_extra(host_bin, "cc", "-c lt.c -o lt0.o");
	CHECK_I64(status, 0);
	status = run_in_extra(host_bin, "cc", "-flto -c lt.c -o lt0.o.lto");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: option `-flto' is not supported"), 1);
	status = run_command_in_extra("cmp lt0.o lt0.o.lto");
	CHECK_I64(status, 0);

	/* The form with a value, the later of two, and a link. */
	status = run_in_extra(host_bin, "cc", "-fno-lto -flto=thin -r lt0.o -o lt1.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "warning: option `-flto=thin' is not supported"), 1);
	CHECK_I64(extra_exists("lt1.o"), 1);

	/* -Werror makes an error of it, and nothing is made. */
	status = run_in_extra(host_bin, "cc", "-Werror -flto -c lt.c -o lt2.o");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "error: option `-flto' is not supported"), 1);
	CHECK_I64(extra_exists("lt2.o"), 0);

	/* Nothing is said where nothing is lost. */
	for (index = 0; index < ZC_COUNTOF(silent); index++) {
		status = run_in_extra(host_bin, "cc", silent[index]);
		if (status != 0)
			printf("  refused: %s\n", silent[index]);
		CHECK_I64(status, 0);
		CHECK_I64(extra_has("err.txt", "lto"), 0);
	}
}

/*
 * Checks one linker command that -v writes: it has shown, and the ld program
 * makes the same output, byte for byte, when it is given the command.
 *
 * words link objects of the run's directory "extra" into output with no
 * source among them, so that every input of the command is a file.
 */
static void
expect_link_reproduced(
	const char *host_bin,
	const char *words,
	const char *output,
	const char *shown)
{
	char command[PATH_MAX_TEST];
	int found;
	int status;

	/* Links with the driver, which writes the command. */
	snprintf(command, sizeof(command), "-v -nostdlib %s -o %s", words, output);
	status = run_in_extra(host_bin, "cc", command);
	CHECK_I64(status, 0);
	found = extra_has("err.txt", shown);
	if (found == 0)
		printf("  the link line of `%s' lacks `%s'\n", words, shown);
	CHECK_I64(found, 1);

	/* Keeps the output, gives the command to the linker, and compares. */
	snprintf(command,
		 sizeof(command),
		 "cd '%s/extra' && mv %s first.out && line=$(grep '^ld ' err.txt) && '%s'/$line && cmp %s first.out",
		 run_directory,
		 output,
		 host_bin,
		 output);
	status = run_command(command);
	if (status != 0)
		printf("  the link line of `%s' makes another output\n", words);
	CHECK_I64(status, 0);
}

/* Checks that the linker command -v writes has every word that stands between the files. */
static void
test_link_words_end_to_end(void)
{
	static const char *const targets[] = { "x86_64", "aarch64-unknown-zedbsd", "riscv64-unknown-zedbsd" };
	const char *host_bin;
	char words[256];
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_link_words_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/lk.c", "int lk;\n");
	status = run_in_extra(host_bin, "cc", "-c lk.c -o lk1.o");
	CHECK_I64(status, 0);

	/* The words that turn --whole-archive on and off stand where the command has them. */
	status = run_in_extra(host_bin, "cc", "-v -r -Wl,--whole-archive lk1.o -Wl,--no-whole-archive -o lk2.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", " --whole-archive lk1.o --no-whole-archive\n"), 1);
	CHECK_I64(extra_has("err.txt", "null"), 0);

	/* The groups too. */
	status = run_in_extra(host_bin, "cc", "-v -r -Wl,--start-group lk1.o -Wl,--end-group -o lk3.o");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", " --start-group lk1.o --end-group\n"), 1);

	/* Every word of -Wl and -Xlinker is shown, in its place among the files, and the command makes the same output. */
	write_file_in_run("extra/lu.c", "int lk(void);\nint lu(void) { return lk(); }\nint lv(void) { return 1; }\nint _start(void) { return lu(); }\n");
	write_file_in_run("extra/lf.c", "int lk(void) { return 2; }\n");
	write_file_in_run("extra/lu.map", "{ global: lu; local: *; };\n");
	write_file_in_run("extra/lu.list", "lu\n");
	status = run_in_extra(host_bin, "cc", "-c -fPIC lu.c lf.c");
	CHECK_I64(status, 0);
	status = run_in_extra(host_bin, "cc", "-nostdlib -shared -o liblf.so lf.o");
	CHECK_I64(status, 0);
	expect_link_reproduced(host_bin, "-shared lu.o -Wl,--as-needed liblf.so -Wl,--no-as-needed", "la.so", " lu.o --as-needed liblf.so --no-as-needed -soname la.so\n");
	expect_link_reproduced(host_bin, "-shared lu.o -Wl,--push-state,--no-as-needed ./liblf.so -Wl,--pop-state", "lb.so", " lu.o --push-state --no-as-needed ./liblf.so --pop-state -soname lb.so\n");
	expect_link_reproduced(host_bin, "-shared -Wl,-z,defs lu.o lf.o", "lc.so", " -z defs lu.o lf.o ");
	expect_link_reproduced(host_bin, "-shared -Wl,--no-undefined -Xlinker --fatal-warnings lu.o lf.o", "ld.so", " --no-undefined --fatal-warnings lu.o lf.o ");
	expect_link_reproduced(host_bin, "-shared -Wl,--version-script=lu.map -Wl,-soname,lz.so lu.o lf.o", "le.so", " --version-script=lu.map -soname lz.so lu.o lf.o\n");
	expect_link_reproduced(host_bin, "-shared -R /opt/a -R /opt/b -Wl,-z,stack-size=0x8000 lu.o lf.o", "lg.so", " -rpath /opt/a:/opt/b ");
	expect_link_reproduced(host_bin, "-rdynamic -s -Wl,-Map,lh.map lu.o lf.o", "lh", " --export-dynamic -Map lh.map lu.o lf.o\n");
	expect_link_reproduced(host_bin, "-static lu.o -Wl,--gc-sections lf.o", "li", " lu.o --gc-sections lf.o\n");

	/* The linker keeps the names of these files in memory of its own, which the driver gives back: the address sanitizer of the tools fails the command otherwise. */
	expect_link_reproduced(host_bin, "-Wl,--export-dynamic-symbol-list=lu.list lu.o lf.o", "ln", " --export-dynamic-symbol-list=lu.list lu.o lf.o\n");

	/* So are the run-time directories that several words of the linker join, which the driver gives back too. */
	expect_link_reproduced(host_bin, "-shared -Wl,-rpath,/opt/a -Wl,-R,/opt/b lu.o lf.o", "lo.so", " -rpath /opt/a -R /opt/b lu.o lf.o ");

	/* A relocatable object shows the archive it takes, with the shared object beside it, whether -r is the driver's word or the linker's. */
	status = run_in_extra(host_bin, "cc", "-c -fPIC lf.c -o liblf.a");
	CHECK_I64(status, 0);
	expect_link_reproduced(host_bin, "-r lu.o -L. -llf", "lj.o", " lu.o liblf.a\n");
	expect_link_reproduced(host_bin, "-r -s lu.o -L. -llf", "lk.o", " -s ");
	expect_link_reproduced(host_bin, "lu.o -L. -llf -Wl,-r", "ll.o", " lu.o liblf.a -r\n");
	expect_link_reproduced(host_bin, "-Wl,--relocatable lu.o -L. -llf", "lm.o", " --relocatable lu.o liblf.a\n");

	/* The library and the -static of the linker's words are shown as what they are to the ld program. */
	expect_link_reproduced(host_bin, "-shared lu.o -L. -Wl,-static,-llf,-Bdynamic -Wl,-llf", "lp.so", " lu.o -Bstatic liblf.a -Bdynamic liblf.so -soname lp.so\n");
	status = run_in_extra(host_bin, "cc", "-nostdlib -shared lu.o -L. -Wl,-lnone -o lq.so");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "cannot find -lnone"), 1);
	expect_link_reproduced(host_bin, "-shared lu.o -Wl,-L,.,--library=lf", "lr.so", " lu.o liblf.so -soname lr.so\n");
	expect_link_reproduced(host_bin, "-shared lu.o -Wl,--library,lf -Wl,--library-path=.", "ls.so", " lu.o liblf.so -soname ls.so\n");

	/* A long name without its value is named as it was written. */
	status = run_in_extra(host_bin, "cc", "-nostdlib -shared lu.o -Wl,--library -o lt.so");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "option `--library' needs a value"), 1);
	status = run_in_extra(host_bin, "cc", "-nostdlib -shared lu.o -Wl,--library-path -o lt.so");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "option `--library-path' needs a value"), 1);

	/* A hash style the linker does not know is refused. */
	status = run_in_extra(host_bin, "cc", "-nostdlib -shared lu.o lf.o -Wl,--hash-style=bogus -o lu.so");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "--hash-style: `bogus' is not sysv, gnu or both"), 1);

	/* -z text asks for what the linker does anyway: on every target a dynamic relocation in a read-only section is an error of a shared object. */
	write_file_in_run("extra/ro.s", "\t.text\n\t.globl f\nf:\n\t.section .rodata\n\t.p2align 3\n\t.quad f\n");
	for (index = 0; index < 3; index++) {
		snprintf(words, sizeof(words), "--target=%s -c ro.s -o ro.o", targets[index]);
		status = run_in_extra(host_bin, "cc", words);
		CHECK_I64(status, 0);
		snprintf(words, sizeof(words), "--target=%s -nostdlib -shared -Wl,-z,text ro.o -o ro.so", targets[index]);
		status = run_in_extra(host_bin, "cc", words);
		CHECK_I64(status, 1);
		CHECK_I64(extra_has("err.txt", "would need a text relocation"), 1);
	}
}

/* Links with cc and the target's sysroot in the run's directory "extra", with -v, and reads the output's dynamic section into dynamic.txt: cc's exit status. */
static int
link_dynamic(
	const char *host_bin,
	const char *sysroot,
	const char *words,
	const char *output)
{
	char command[PATH_MAX_TEST];
	int dumped;
	int status;

	/* The link, whose command line is kept in err.txt. */
	snprintf(command, sizeof(command), "'%s'/cc --target=x86_64 --sysroot '%s' -v %s -o %s > out.txt 2> err.txt", host_bin, sysroot, words, output);
	status = run_command_in_extra(command);

	/* The libraries the output needs; a failed link leaves none. */
	snprintf(command, sizeof(command), ": > dynamic.txt && test ! -f %s || '%s'/elfdump -d %s > dynamic.txt", output, host_bin, output);
	dumped = run_command_in_extra(command);
	CHECK_I64(dumped, 0);
	return status;
}

/* Checks that -Bstatic among the linker's words makes -l take the archive, and leaves the libraries the driver adds as they are. */
static void
test_static_search_end_to_end(void)
{
	static const char *const sources[] = { "sf", "sg", "so" };
	char command[PATH_MAX_TEST];
	char root[PATH_MAX_TEST];
	char sysroot[PATH_MAX_TEST];
	char name[64];
	char text[64];
	const char *host_bin;
	size_t index;
	int found;
	int status;

	/* Without the tools or the target's files there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_static_search_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	found = tree_root(root, sizeof(root));
	if (found != 0)
		found = find_sysroot(root, sysroot, sizeof(sysroot));
	if (found == 0) {
		printf("SKIP test_static_search_end_to_end: no sysroot (set ZCC_SYSROOT to its usr/lib)\n");
		return;
	}
	make_directory_in_run("extra");

	/* sf and sg have a shared object and an archive each; the library named `so' has only a shared object. */
	for (index = 0; index < ZC_COUNTOF(sources); index++) {
		snprintf(name, sizeof(name), "extra/%s.c", sources[index]);
		snprintf(text, sizeof(text), "int %s_value(void) { return 1; }\n", sources[index]);
		write_file_in_run(name, text);
		snprintf(command, sizeof(command), "-c -fPIC %s.c", sources[index]);
		status = run_in_extra(host_bin, "cc", command);
		CHECK_I64(status, 0);
		snprintf(command, sizeof(command), "-shared -nostdlib %s.o -o lib%s.so", sources[index], sources[index]);
		status = run_in_extra(host_bin, "cc", command);
		CHECK_I64(status, 0);

		/* The last one keeps no archive. */
		if (index + 1 == ZC_COUNTOF(sources))
			continue;
		snprintf(command, sizeof(command), "-c -fPIC %s.c -o lib%s.a", sources[index], sources[index]);
		status = run_in_extra(host_bin, "cc", command);
		CHECK_I64(status, 0);
	}
	write_file_in_run("extra/sm.c", "int sf_value(void);\nint sg_value(void);\nint main(void) { return sf_value() + sg_value(); }\n");
	status = run_in_extra(host_bin, "cc", "-c -fPIC sm.c");
	CHECK_I64(status, 0);

	/* Without a word about it, the shared objects are taken and the line says nothing of the choice. */
	status = link_dynamic(host_bin, sysroot, "sm.o -L. -lsf -lsg", "p0");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("dynamic.txt", "NEEDED \"libsf.so\""), 1);
	CHECK_I64(extra_has("err.txt", "-Bdynamic"), 0);

	/* Between -Bstatic and -Bdynamic the archive is taken. */
	status = link_dynamic(host_bin, sysroot, "sm.o -L. -Wl,-Bstatic -lsf -Wl,-Bdynamic -lsg", "p1");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("dynamic.txt", "libsf.so"), 0);
	CHECK_I64(extra_has("dynamic.txt", "NEEDED \"libsg.so\""), 1);
	CHECK_I64(extra_has("err.txt", " -Bstatic libsf.a -Bdynamic libsg.so "), 1);

	/* A command that ends under -Bstatic still takes the shared C library; the line says so, and the linker makes the same output from it. */
	status = link_dynamic(host_bin, sysroot, "sm.o -L. -Wl,--as-needed -Wl,-Bstatic -lsf -lsg", "p2");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("dynamic.txt", "libsf.so"), 0);
	CHECK_I64(extra_has("dynamic.txt", "libsg.so"), 0);
	CHECK_I64(extra_has("err.txt", " --as-needed -Bstatic libsf.a libsg.a -Bdynamic "), 1);
	snprintf(command, sizeof(command), "mv p2 first.out && line=$(grep '^ld ' err.txt) && '%s'/$line && cmp p2 first.out", host_bin);
	status = run_command_in_extra(command);
	CHECK_I64(status, 0);

	/* --pop-state brings the choice back. */
	status = link_dynamic(host_bin, sysroot, "sm.o -L. -Wl,--push-state,-Bstatic -lsf -Wl,--pop-state -lsg", "p3");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("dynamic.txt", "libsf.so"), 0);
	CHECK_I64(extra_has("dynamic.txt", "NEEDED \"libsg.so\""), 1);
	CHECK_I64(extra_has("err.txt", " --push-state -Bstatic libsf.a --pop-state libsg.so "), 1);

	/* So it does at the end of a command whose --push-state is still open. */
	status = link_dynamic(host_bin, sysroot, "sm.o -L. -Wl,--push-state,-Bstatic -lsf -lsg", "p4");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("dynamic.txt", "libsg.so"), 0);

	/* A shared object is linked the same way. */
	status = link_dynamic(host_bin, sysroot, "-shared sm.o -L. -Wl,-Bstatic -lsf -lsg", "p5.so");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("dynamic.txt", "libsf.so"), 0);
	CHECK_I64(extra_has("dynamic.txt", "libsg.so"), 0);
	CHECK_I64(extra_has("dynamic.txt", "NEEDED \"libc.so\""), 1);

	/* -Xlinker says it as -Wl does. */
	status = link_dynamic(host_bin, sysroot, "sm.o -L. -Xlinker -Bstatic -lsf -Xlinker -Bdynamic -lsg", "p7");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("dynamic.txt", "libsf.so"), 0);
	CHECK_I64(extra_has("dynamic.txt", "NEEDED \"libsg.so\""), 1);
	CHECK_I64(extra_has("err.txt", " -Bstatic libsf.a -Bdynamic libsg.so "), 1);

	/* The linker's -static says it too, and a -l among its words is searched for at its place. */
	status = link_dynamic(host_bin, sysroot, "sm.o -L. -Wl,-static,-lsf,-Bdynamic -Wl,-lsg", "p10");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("dynamic.txt", "libsf.so"), 0);
	CHECK_I64(extra_has("dynamic.txt", "NEEDED \"libsg.so\""), 1);
	CHECK_I64(extra_has("err.txt", " -Bstatic libsf.a -Bdynamic libsg.so "), 1);
	snprintf(command, sizeof(command), "mv p10 first.out && line=$(grep '^ld ' err.txt) && '%s'/$line && cmp p10 first.out", host_bin);
	status = run_command_in_extra(command);
	CHECK_I64(status, 0);

	/* A static link stays one under the linker's own word, and its line makes the same output. */
	status = link_dynamic(host_bin, sysroot, "-static sm.o -L. -Wl,-Bstatic -lsf -lsg", "p8");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("dynamic.txt", "NEEDED"), 0);
	snprintf(command, sizeof(command), "mv p8 first.out && line=$(grep '^ld ' err.txt) && '%s'/$line && cmp p8 first.out", host_bin);
	status = run_command_in_extra(command);
	CHECK_I64(status, 0);

	/* Without the default libraries nothing follows the operands, so the choice is not taken back. */
	status = link_dynamic(host_bin, sysroot, "-nostdlib -shared sm.o -L. -Wl,-Bstatic -lsf", "p9.so");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", " -Bstatic libsf.a "), 1);
	CHECK_I64(extra_has("err.txt", "-Bdynamic"), 0);

	/* A library that is a shared object alone is not found under -Bstatic. */
	status = link_dynamic(host_bin, sysroot, "sm.o -L. -lsf -lsg -Wl,-Bstatic -lso", "p6");
	CHECK_I64(status, 1);
	CHECK_I64(extra_has("err.txt", "cannot find -lso"), 1);
}

/* Checks the list of the include directories that -v writes: the form other tools read, in the order of the search. */
static void
test_include_list_end_to_end(void)
{
	static const char *const without_list[] = {
		"-E -nostdinc il.c",
		"-c -v -nostdinc il.i",
		"-c -v -nostdinc il.s"
	};
	const char *host_bin;
	char command[PATH_MAX_TEST];
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_include_list_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	make_directory_in_run("extra/iq");
	make_directory_in_run("extra/i1");
	make_directory_in_run("extra/i2");
	make_directory_in_run("extra/is");
	make_directory_in_run("extra/ia");
	make_directory_in_run("extra/root");
	make_directory_in_run("extra/root/usr");
	make_directory_in_run("extra/root/usr/include");
	write_file_in_run("extra/il.c", "int il;\n");
	write_file_in_run("extra/il.i", "int il;\n");
	write_file_in_run("extra/il.s", "\t.text\n");
	write_file_in_run("extra/il.S", "\t.text\n");

	/* Each kind of directory in the order it is searched; one that does not exist is named before the list. */
	status = run_in_extra(host_bin, "cc", "--sysroot root -E -v -idirafter ia -isystem is -I i2 -I nope -I i1 -iquote iq il.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt",
	    "cpp il.c\n"
	    "ignoring nonexistent directory \"nope\"\n"
	    "#include \"...\" search starts here:\n"
	    " iq\n"
	    "#include <...> search starts here:\n"
	    " i2\n"
	    " i1\n"
	    " is\n"
	    " root/usr/include\n"
	    " ia\n"
	    "End of search list.\n"), 1);
	CHECK_I64(extra_has("out.txt", "search"), 0);

	/* A file is not a directory, and neither is the standard directory of a sysroot that is not there. */
	status = run_in_extra(host_bin, "cc", "-c -v -I il.c il.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt",
	    "ignoring nonexistent directory \"il.c\"\n"
	    "ignoring nonexistent directory \"/nonexistent/usr/include\"\n"
	    "#include \"...\" search starts here:\n"
	    "#include <...> search starts here:\n"
	    "End of search list.\n"), 1);

	/* Without the standard directory the list ends with the command's own. */
	status = run_in_extra(host_bin, "cc", "--sysroot root -E -v -nostdinc -I i1 il.S");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "#include <...> search starts here:\n i1\nEnd of search list.\n"), 1);
	status = run_in_extra(host_bin, "cc", "--sysroot root -E -v -nostdlibinc -I i1 il.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "#include <...> search starts here:\n i1\nEnd of search list.\n"), 1);

	/* -Wp,-v writes the list alone, without the driver's trace. */
	status = run_in_extra(host_bin, "cc", "-c -Wp,-v -nostdinc -I i1 il.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", "#include <...> search starts here:\n i1\nEnd of search list.\n"), 1);
	CHECK_I64(extra_has("err.txt", "zedBSD"), 0);
	CHECK_I64(extra_has("err.txt", "cc1"), 0);

	/* Without -v, and for a source that is not preprocessed, there is no list. */
	for (index = 0; index < ZC_COUNTOF(without_list); index++) {
		status = run_in_extra(host_bin, "cc", without_list[index]);
		CHECK_I64(status, 0);
		CHECK_I64(extra_has("err.txt", "search"), 0);
	}

	/* The cpp program writes the same list after its version line. */
	status = run_in_extra(host_bin, "cpp", "-v -nostdinc -iquote iq -I i1 -P il.c");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt",
	    "zedBSD cpp 0.1 (target x86_64)\n"
	    "#include \"...\" search starts here:\n"
	    " iq\n"
	    "#include <...> search starts here:\n"
	    " i1\n"
	    "End of search list.\n"), 1);

	/* A shell script that reads the list as build tools do finds the standard directory last. */
	snprintf(command, sizeof(command), "cd '%s/extra' && '%s/cc' --target x86_64 --sysroot root -v -E -x c /dev/null 2>&1 > out.txt | sed -n '/#include <...> search starts here:/,/End of search list./{/^ /p;}' > err.txt", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("err.txt", " root/usr/include\n"), 1);
}

/* Checks that .sx is assembler text for the preprocessor, as .S is. */
static void
test_assembler_suffixes(void)
{
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_assembler_suffixes: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	write_file_in_run("extra/x.sx", "#define NAME sx_name\n\t.text\n\t.globl NAME\n# a comment's text\nNAME:\tret\n");

	/* The driver assembles it after the preprocessor, and -E shows the text. */
	status = run_in_extra(host_bin, "cc", "-c x.sx");
	CHECK_I64(status, 0);
	CHECK_I64(extra_exists("x.o"), 1);
	status = run_in_extra(host_bin, "cc", "-E x.sx");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("out.txt", "sx_name:"), 1);

	/* The cpp program knows the suffix too: the comment line is no error. */
	status = run_in_extra(host_bin, "cpp", "x.sx");
	CHECK_I64(status, 0);
	CHECK_I64(extra_has("out.txt", "sx_name:"), 1);
	CHECK_I64(extra_has("err.txt", "error"), 0);
}

/* Checks that the macros of the features reach the preprocessed text and that the driver's tools take the options. */
static void
test_machine_end_to_end(void)
{
	static const char source[] =
		"#ifdef __i486__\nhas486\n#endif\n"
		"#ifdef __i586__\nhas586\n#endif\n"
		"#ifdef __i686__\nhas686\n#endif\n"
		"#ifdef __pentiumpro\nhaspro\n#endif\n"
		"#ifdef __mc68030__\nhas030\n#endif\n"
		"#ifdef __mc68040__\nhas040\n#endif\n"
		"#ifdef __HAVE_68881__\nhas881\n#endif\n";
	static const struct {
		const char *arguments;
		const char *present;
		const char *absent;
	} cases[] = {
		{ "--target i386", NULL, "has486" },
		{ "--target i386 -march=i486", "has486", "has586" },
		{ "--target i386 -march=i586", "has586", "has686" },
		{ "--target i386 -mcpu=pentium3 -msoft-float", "haspro", "has030" },
		{ "--target i386 -march=i686 -march=i486", "has486", "has686" },
		{ "--target m68k", "has030", "has040" },
		{ "--target m68k", "has881", "has040" },
		{ "--target m68k -m68030", "has881", "has040" },
		{ "--target m68k -m68040", "has040", "has030" },
		{ "--target m68k -m68040", "has881", "has030" },
		{ "--target m68k -msoft-float", "has030", "has881" },
		{ "--target m68k -mno-68881", "has030", "has881" },
		{ "--target m68k -m68040 -msoft-float", "has040", "has881" },
		{ "--target m68k -m68040 -mno-68881", "has040", "has881" },
		{ "--target ppc32 -mcpu=ppc", NULL, "has486" },
		{ "--target x86_64", NULL, "has486" }
	};
	char command[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	struct zc_buf output;
	const char *host_bin;
	size_t index;
	int status;
	int found;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_machine_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* The source tests the macros one by one; -E shows which of its lines remain. */
	write_file_in_run("m.c", source);
	snprintf(path, sizeof(path), "%s/m.out", run_directory);
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -E %s --sysroot /s -nostdinc m.c > m.out 2> m.err", run_directory, host_bin, cases[index].arguments);
		status = run_command(command);
		CHECK_I64(status, 0);
		read_text(path, &output);
		if (cases[index].present != NULL) {
			found = strstr((const char *)output.data, cases[index].present) != NULL;
			if (found == 0)
				printf("  `%s' lacks %s\n", cases[index].arguments, cases[index].present);
			CHECK_I64(found, 1);
		}
		found = strstr((const char *)output.data, cases[index].absent) != NULL;
		if (found != 0)
			printf("  `%s' has %s\n", cases[index].arguments, cases[index].absent);
		CHECK_I64(found, 0);
		zc_buf_free(&output);
	}

	/* A bad option is a usage error of the program, status 2. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -E --target i386 -march=x86-64 --sysroot /s -nostdinc m.c > m.out 2> m.err", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 2);
}

/* Checks that the cc program turns the operations a target cannot do with instructions into runtime calls. */
static void
test_runtime_lowering_end_to_end(void)
{
	static const char source_small[] =
		"double add(double a, double b) { return a + b; }\n"
		"int lt(float a, float b) { return a < b; }\n"
		"double u2d(unsigned long u) { return u; }\n"
		"unsigned long d2u(double d) { return (unsigned long)d; }\n"
		"float l2f(long l) { return (float)l; }\n"
		"int d2i(double d) { return (int)d; }\n";
	static const char source_long[] =
		"long long m(long long a, long long b) { return a * b; }\n"
		"long long d(long long a, long long b) { return a / b; }\n"
		"long long s(long long a, int n) { return a << n; }\n";
	static const struct {
		const char *arguments;
		const char *file;
		const char *present[7];
		const char *absent[5];
	} cases[] = {
		{ "--target i386 -march=i386 -msoft-float -std=c89", "l.c",
			{ "call\t__adddf3", "call\t__ltsf2", "call\t__floatunsidf", "call\t__fixunsdfsi",
			  "call\t__floatsisf", "call\t__fixdfsi", NULL }, { NULL } },
		{ "--target i386 -march=i686 -std=c99", "ll.c",
			{ "call\t__muldi3", "call\t__divdi3", "call\t__ashldi3", NULL }, { NULL } },
		{ "--target ppc64 -std=c89", "l.c",
			{ "bl\t__floatundidf", "bl\t__fixunsdfdi", "bl\t__floatdisf", NULL }, { NULL } },
		{ "--target ppc32 -std=c89", "l.c",
			{ "bl\t__fixunsdfsi", NULL }, { NULL } },
		{ "--target ppc32 -std=c99", "ll.c",
			{ "bl\t__muldi3", NULL }, { NULL } },
		{ "--target m68k -std=c89", "l.c",
			{ "jsr\t__floatunsidf", "jsr\t__fixunsdfsi", NULL }, { NULL } },
		{ "--target m68k -msoft-float -std=c89", "l.c",
			{ "jsr\t__adddf3", "jsr\t__ltsf2", NULL }, { NULL } },
		{ "--target x86_64 -std=c89", "l.c",
			{ NULL }, { "__adddf3", "__floatundidf", "__fixunsdfdi", "__ltsf2", NULL } },
		{ "--target arm64 -std=c89", "l.c",
			{ NULL }, { "__adddf3", "__floatundidf", "__fixunsdfdi", "__ltsf2", NULL } },
		{ "--target riscv64 -std=c89", "l.c",
			{ NULL }, { "__adddf3", "__floatundidf", "__fixunsdfdi", "__ltsf2", NULL } }
	};
	char command[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	struct zc_buf output;
	const char *host_bin;
	size_t index;
	size_t name;
	int status;
	int found;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_runtime_lowering_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* Each case compiles to assembly, which has the calls the lowering makes and none where the target has instructions. */
	write_file_in_run("l.c", source_small);
	write_file_in_run("ll.c", source_long);
	snprintf(path, sizeof(path), "%s/l.s", run_directory);
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -S %s --sysroot /s -nostdinc -o l.s %s > l.out 2> l.err", run_directory, host_bin, cases[index].arguments, cases[index].file);
		status = run_command(command);
		if (status != 0)
			printf("  `%s' failed with status %d\n", cases[index].arguments, status);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;
		read_text(path, &output);
		for (name = 0; cases[index].present[name] != NULL; name++) {
			found = strstr((const char *)output.data, cases[index].present[name]) != NULL;
			if (found == 0)
				printf("  `%s' lacks %s\n", cases[index].arguments, cases[index].present[name]);
			CHECK_I64(found, 1);
		}
		for (name = 0; cases[index].absent[name] != NULL; name++) {
			found = strstr((const char *)output.data, cases[index].absent[name]) != NULL;
			if (found != 0)
				printf("  `%s' has %s\n", cases[index].arguments, cases[index].absent[name]);
			CHECK_I64(found, 0);
		}
		zc_buf_free(&output);
	}
}

/*
 * Checks that a parameter, an argument and a returned value of a type aligned
 * above 16 compile on every target: their frame slots get the alignment of
 * the type on x86_64 and the 16 the stack keeps elsewhere, as a declared
 * automatic object of such a type is an error.
 */
static void
test_overaligned_slots_end_to_end(void)
{
	static const char source[] =
		"struct S { _Alignas(64) int x; int y[3]; };\n"
		"typedef int T __attribute__((aligned(64)));\n"
		"extern struct S g;\n"
		"struct S r(void);\n"
		"int f(struct S s) { int *q = &s.x; return *q; }\n"
		"int t(T p) { int *q = &p; return *q; }\n"
		"struct S id(struct S s) { s.y[0] = 1; return s; }\n"
		"int c(void) { return f(g) + r().x + f(r()) + id(g).x; }\n";
	static const char *const targets[] = {
		"x86_64", "arm64", "riscv64", "i386", "ppc32", "ppc64", "m68k"
	};
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_overaligned_slots_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* Each target makes an object, with no diagnostic. */
	write_file_in_run("oa.c", source);
	for (index = 0; index < ZC_COUNTOF(targets); index++) {
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -c --target %s --sysroot /s -nostdinc -o oa.o oa.c > oa.out 2> oa.err && test ! -s oa.err", run_directory, host_bin, targets[index]);
		status = run_command(command);
		if (status != 0)
			printf("  %s failed with status %d\n", targets[index], status);
		CHECK_I64(status, 0);
	}
}

/*
 * Checks that the cc program makes an object of range cases, short and long,
 * for every target, and that -pedantic-errors refuses them.
 */
static void
test_case_range_end_to_end(void)
{
	static const char source[] =
		"int f(int x) { switch (x) { case -3 ... -1: return 1; case 10 ... 20: return 2; case 1000 ... 5000: return 3; default: return 4; } }\n"
		"int g(unsigned long long x) { switch (x) { case 0x100000000ull ... 0x200000000ull: return 1; } return 0; }\n"
		"int h(void) { switch (3) { case 0 ... 1000: return 1; } return 0; }\n";
	static const char *const targets[] = {
		"x86_64", "arm64", "riscv64", "i386", "ppc32", "ppc64", "m68k"
	};
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_case_range_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* Each target makes an optimized object, with no diagnostic. */
	write_file_in_run("cr.c", source);
	for (index = 0; index < ZC_COUNTOF(targets); index++) {
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -c -O2 --target %s --sysroot /s -nostdinc -o cr.o cr.c > cr.out 2> cr.err && test ! -s cr.err", run_directory, host_bin, targets[index]);
		status = run_command(command);
		if (status != 0)
			printf("  %s failed with status %d\n", targets[index], status);
		CHECK_I64(status, 0);
	}

	/* The extension is refused when the strict revision is asked for. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -c -std=c99 -pedantic-errors --target x86_64 --sysroot /s -nostdinc -o cr.o cr.c > cr.out 2> cr.err", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
}

/*
 * Checks -fzcc-opt-list through the cc program: the functions with a body,
 * numbered from 1 in the order the unit first names them, whatever the range.
 */
static void
test_zcc_list_end_to_end(void)
{
	static const char source[] =
		"int printf(const char *, ...);\n"
		"int first(void) { return 1; }\n"
		"int second(void) { return printf(\"x\"); }\n";
	char command[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	struct zc_buf listed;
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_zcc_list_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* The declaration of printf has no body and takes no number. */
	write_file_in_run("zl.c", source);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -c -O2 -fzcc-opt-list -fzcc-opt-range=2-2 --target x86_64 --sysroot /s -nostdinc -o zl.o zl.c > zl.out 2> zl.err", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	CHECK(strlen(run_directory) + 8 < sizeof(path));
	snprintf(path, sizeof(path), "%s/zl.err", run_directory);
	read_text(path, &listed);
	CHECK_STR((const char *)listed.data, "1 first\n2 second\n");
	zc_buf_free(&listed);
}

/* Returns the length of .text of an object in the run directory, or 0 after a failure. */
static size_t
text_length_in_run(
	const char *name)
{
	char path[PATH_MAX_TEST];
	struct zc_buf bytes;
	struct zc_diag diag;
	struct zc_obj obj;
	uint32_t section;
	size_t length;
	int status;

	CHECK(strlen(run_directory) + strlen(name) + 2 < sizeof(path));
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	read_binary(path, &bytes);
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	length = 0;
	status = zc_elf_read(bytes.data, bytes.length, name, &zc_target_x86_64, &obj, &diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		section = zc_obj_find_section(&obj, ".text");
		CHECK(section != ZC_OBJ_NONE);
		if (section != ZC_OBJ_NONE)
			length = zc_obj_section_at(&obj, section)->data.length;
	}
	zc_obj_free(&obj);
	zc_buf_free(&bytes);

	/* Succeeded: the number of bytes of code. */
	return length;
}

/*
 * Checks which code the assembler gets with its branches shortened: the .S of
 * the user always, the compiler's text only with the short-branch pass for a
 * function of it.
 */
static void
test_branch_forms_end_to_end(void)
{
	static const char source[] =
		"int sum(int n)\n"
		"{\n"
		"\tint s;\n"
		"\ts = 0;\n"
		"\twhile (n > 0) {\n"
		"\t\tif (n & 1)\n"
		"\t\t\ts += n;\n"
		"\t\tn--;\n"
		"\t}\n"
		"\treturn s;\n"
		"}\n";
	static const char *const builds[] = {
		"-c -O1 -o near.o bf.c",
		"-c -O1 -fzcc-pass=short-branch -o short.o bf.c",
		"-c -O1 -fzcc-pass=short-branch -fzcc-opt-range=1-0 -o range.o bf.c",
		"-S -O1 -o bf.s bf.c",
		"-c -o text.o bf.s",
		"-c -O1 -o jump.o bj.S",
		"-c -O2 -o two.o bf.c",
		"-c -O1 -fzcc-pass=short-branch -fzcc-pass=push-saves -fzcc-pass=slot-share -fzcc-pass=wide-copy -fzcc-pass=drop-extend -fzcc-pass=address -fzcc-pass=fold-load -fzcc-pass=loop-test -fzcc-pass=place-order -fzcc-pass=test-branch -fzcc-pass=rotate -fzcc-pass=wide-mul -o on.o bf.c",
		"-c -O2 -fno-zcc-pass=short-branch -fno-zcc-pass=push-saves -fno-zcc-pass=slot-share -fno-zcc-pass=wide-copy -fno-zcc-pass=drop-extend -fno-zcc-pass=address -fno-zcc-pass=fold-load -fno-zcc-pass=loop-test -fno-zcc-pass=place-order -fno-zcc-pass=test-branch -fno-zcc-pass=rotate -fno-zcc-pass=wide-mul -o off.o bf.c"
	};
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t near_length;
	size_t short_length;
	size_t text_length;
	size_t jump_length;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_branch_forms_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	write_file_in_run("bf.c", source);
	write_file_in_run("bj.S", "\t.text\nf:\tjmp 1f\n1:\tret\n");
	for (index = 0; index < ZC_COUNTOF(builds); index++) {
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /s -nostdinc %s > bf.out 2> bf.err", run_directory, host_bin, builds[index]);
		status = run_command(command);
		CHECK_I64(status, 0);
	}

	/* The pass shortens the branches of the loop, and a range without a function leaves every byte as -O1 makes it. */
	near_length = text_length_in_run("near.o");
	short_length = text_length_in_run("short.o");
	CHECK(short_length < near_length);
	snprintf(command, sizeof(command), "cmp -s '%s/near.o' '%s/range.o'", run_directory, run_directory);
	status = run_command(command);
	CHECK_I64(status, 0);

	/* -O2 is -O1 with those of its passes that change this program, and taking them out gives -O1 again. */
	snprintf(command, sizeof(command), "cmp -s '%s/two.o' '%s/on.o'", run_directory, run_directory);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "cmp -s '%s/near.o' '%s/off.o'", run_directory, run_directory);
	status = run_command(command);
	CHECK_I64(status, 0);

	/* The text of -S assembled as a .s has its branches short, as a .S always does: EB 00 C3 is three bytes. */
	text_length = text_length_in_run("text.o");
	CHECK_U64(text_length, short_length);
	jump_length = text_length_in_run("jump.o");
	CHECK_U64(jump_length, 3);
}

/* Counts the lines of a file of the run directory that begin with a text. */
static unsigned
count_lines_in_run(
	const char *name,
	const char *beginning)
{
	char path[PATH_MAX_TEST];
	struct zc_buf text;
	const char *line;
	const char *next;
	size_t length;
	unsigned count;
	int different;

	CHECK(strlen(run_directory) + strlen(name) + 2 < sizeof(path));
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	read_text(path, &text);
	length = strlen(beginning);
	count = 0;
	line = (const char *)text.data;
	while (line != NULL && *line != '\0') {
		different = strncmp(line, beginning, length);
		if (different == 0)
			count++;

		next = strchr(line, '\n');
		if (next != NULL)
			next++;

		line = next;
	}

	zc_buf_free(&text);

	/* Succeeded: the number of such lines. */
	return count;
}

/*
 * Checks the push-saves pass through the program: __builtin_unwind_init saves
 * every callee-saved register by push, and a variable length array keeps the
 * move of rsp at the return.
 */
static void
test_push_saves_end_to_end(void)
{
	static const char unwind[] =
		"void keep(void)\n"
		"{\n"
		"\t__builtin_unwind_init();\n"
		"}\n";
	static const char array[] =
		"void use(char *p);\n"
		"void vla(int n)\n"
		"{\n"
		"\tchar a[n];\n"
		"\tuse(a);\n"
		"}\n";
	static const char *const builds[] = {
		"-S -O1 -fzcc-pass=push-saves -o unwind.s unwind.c",
		"-S -O1 -o unwind1.s unwind.c",
		"-S -O1 -fzcc-pass=push-saves -o vla.s vla.c"
	};
	char command[PATH_MAX_TEST];
	const char *host_bin;
	unsigned count;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_push_saves_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	write_file_in_run("unwind.c", unwind);
	write_file_in_run("vla.c", array);
	for (index = 0; index < ZC_COUNTOF(builds); index++) {
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /s -nostdinc %s > ps.out 2> ps.err", run_directory, host_bin, builds[index]);
		status = run_command(command);
		CHECK_I64(status, 0);
	}

	/* rbp and the five registers are pushed with the pass, rbp alone without it. */
	count = count_lines_in_run("unwind.s", "\tpushq");
	CHECK_U64(count, 6);
	count = count_lines_in_run("unwind1.s", "\tpushq");
	CHECK_U64(count, 1);

	/* The array moves rsp, so the return takes it back from rbp. */
	count = count_lines_in_run("vla.s", "\tmovq\t%rbp, %rsp");
	CHECK(count >= 1);
}

/*
 * Checks the size-inline and no-function-align passes through the program: a
 * callee called twice above the smaller limits stays a call, a tiny callee and
 * a callee called once are still copied, and no function is padded.
 */
static void
test_size_passes_end_to_end(void)
{
	static const char source[] =
		"static int mix(int a, int b) { return a*b+a-b+(a^b)+(a&b)+(a|b); }\n"
		"static int one(int a) { return a + 1; }\n"
		"static int once(int a, int b) { return a*b+a-b+(a^b)+(a&b)+(a|b); }\n"
		"static inline int big(int x, int y)\n"
		"{\n"
		"#define STEP x += y; x ^= x >> 3;\n"
		"\tSTEP STEP STEP STEP STEP STEP STEP STEP\n"
		"\tSTEP STEP STEP STEP STEP STEP STEP STEP\n"
		"\treturn x;\n"
		"}\n"
		"int f(int a, int b) { return mix(a, b) + one(a) + big(a, b); }\n"
		"int g(int a, int b) { return mix(b, a) + one(b) + once(a, b) + big(b, a); }\n";
	static const char *const builds[] = {
		"-S -O1 -o si1.s si.c",
		"-S -O1 -fzcc-pass=size-inline -o si.s si.c",
		"-S -O1 -fzcc-pass=no-function-align -o na.s si.c"
	};
	char command[PATH_MAX_TEST];
	const char *host_bin;
	unsigned count;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_size_passes_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	write_file_in_run("si.c", source);
	for (index = 0; index < ZC_COUNTOF(builds); index++) {
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /s -nostdinc %s > si.out 2> si.err", run_directory, host_bin, builds[index]);
		status = run_command(command);
		CHECK_I64(status, 0);
	}

	/* -O1 copies every callee; the smaller limits keep the two calls of mix and of big. */
	count = count_lines_in_run("si1.s", "\tcall");
	CHECK_U64(count, 0);
	count = count_lines_in_run("si.s", "\tcall");
	CHECK_U64(count, 4);

	/* f and g are padded to 16 bytes at -O1 and not with the pass. */
	count = count_lines_in_run("si1.s", "\t.p2align 4");
	CHECK_U64(count, 2);
	count = count_lines_in_run("na.s", "\t.p2align 4");
	CHECK_U64(count, 0);
}

/*
 * Checks how -Os aligns functions: not to 16 bytes, but still to the
 * instructions of the CPU where those are longer than one byte, so that
 * bytes written before a function never leave it where it cannot run.
 */
static void
test_function_alignment_end_to_end(void)
{
	static const char plain[] =
		"__asm__(\".byte 0\");\n"
		"int first(int a) { return a + 1; }\n"
		"int second(int a) { return a + 2; }\n";
	static const char odd[] =
		"void first(void) { __asm__(\".byte 0\"); }\n"
		"int second(void) { return 2; }\n";
	static const struct {
		const char *target;
		unsigned power;		/* of the alignment -Os asks for; 0 is none */
		int asm_byte;		/* asm statements there can leave a function short of an instruction */
	} targets[] = {
		{ "x86_64", 0, 0 },
		{ "i386", 0, 0 },
		{ "arm64", 2, 1 },
		{ "riscv64", 1, 1 },
		{ "ppc32", 2, 0 },
		{ "ppc64", 2, 0 },
		{ "m68k", 1, 0 }
	};
	static const char *const levels[] = { "-O1", "-Os" };
	char command[PATH_MAX_TEST];
	char wanted[32];
	const char *host_bin;
	unsigned expected;
	unsigned count;
	size_t index;
	size_t level;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_function_alignment_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	write_file_in_run("al.c", plain);
	write_file_in_run("ao.c", odd);
	for (index = 0; index < ZC_COUNTOF(targets); index++) {
		/* The file-scope asm is written after the functions; the object is made all the same. */
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target %s --sysroot /s -nostdinc -S -Os -o al.s al.c && '%s/cc' --target %s --sysroot /s -nostdinc -c -Os -o al.o al.c 2> al.err", run_directory, host_bin, targets[index].target, host_bin, targets[index].target);
		status = run_command(command);
		CHECK_I64(status, 0);

		/* Two functions, each with the alignment of the target and no other. */
		expected = 0;
		if (targets[index].power != 0)
			expected = 2;

		count = count_lines_in_run("al.s", "\t.p2align");
		CHECK_U64(count, expected);
		snprintf(wanted, sizeof(wanted), "\t.p2align %u", targets[index].power);
		count = count_lines_in_run("al.s", wanted);
		CHECK_U64(count, expected);

		/*
		 * One byte of inline asm in the function before: the assembler
		 * cannot pad these CPUs from there, and says so at -Os as at -O1
		 * instead of placing second at an odd address.
		 */
		if (!targets[index].asm_byte)
			continue;

		for (level = 0; level < ZC_COUNTOF(levels); level++) {
			snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target %s --sysroot /s -nostdinc -c %s -o ao.o ao.c 2> ao.err; test $? -ne 0 && grep -q 'bytes of code padding' ao.err", run_directory, host_bin, targets[index].target, levels[level]);
			status = run_command(command);
			CHECK_I64(status, 0);
		}
	}
}

/*
 * Checks the aligned attribute of functions: the largest of all the
 * declarations of a name, never below what the level gives, on every target.
 */
static void
test_aligned_functions_end_to_end(void)
{
	static const char source[] =
		"__attribute__((aligned(64))) void f1(void) {}\n"
		"void f2(void) __attribute__((aligned(32)));\n"
		"void f2(void) {}\n"
		"__attribute__((aligned(8))) void f3(void) {}\n"
		"__attribute__((aligned(4))) void f4(void);\n"
		"__attribute__((aligned(128))) void f4(void) {}\n"
		"void f5(void) {}\n"
		"void f5(void) __attribute__((aligned(256)));\n"
		"static inline __attribute__((aligned(64))) int f6(void) { return 1; }\n"
		"int (*keep)(void) = f6;\n"
		"__attribute__((aligned)) void f7(void) {}\n"
		"void f8(void) {}\n";
	/* f3 asks for less than 16 bytes, f7 for the largest alignment of the target, f8 for nothing. */
	static const struct {
		const char *target;
		const char *size;	/* at -Os, the other levels aligning each to 16 bytes at least */
	} targets[] = {
		{ "x86_64", "f1 6 f2 5 f3 3 f4 7 f5 8 f6 6 f7 4 f8  " },
		{ "i386", "f1 6 f2 5 f3 3 f4 7 f5 8 f6 6 f7 4 f8  " },
		{ "arm64", "f1 6 f2 5 f3 3 f4 7 f5 8 f6 6 f7 4 f8 2 " },
		{ "riscv64", "f1 6 f2 5 f3 3 f4 7 f5 8 f6 6 f7 4 f8 1 " },
		{ "ppc32", "f1 6 f2 5 f3 3 f4 7 f5 8 f6 6 f7 4 f8 2 " },
		{ "ppc64", "f1 6 f2 5 f3 3 f4 7 f5 8 f6 6 f7 4 f8 2 " },
		{ "m68k", "f1 6 f2 5 f3 3 f4 7 f5 8 f6 6 f7 1 f8 1 " }
	};
	static const char *const levels[] = { "-O0", "-O1", "-O2", "-Os" };
	static const char usual[] = "f1 6 f2 5 f3 4 f4 7 f5 8 f6 6 f7 4 f8 4 ";
	char command[PATH_MAX_TEST];
	const char *host_bin;
	const char *wanted;
	size_t index;
	size_t level;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_aligned_functions_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	write_file_in_run("af.c", source);
	for (index = 0; index < ZC_COUNTOF(targets); index++) {
		for (level = 0; level < ZC_COUNTOF(levels); level++) {
			wanted = usual;
			if (strcmp(levels[level], "-Os") == 0)
				wanted = targets[index].size;

			/* The power of two each function's .p2align gives, as "name power", and the object is made. */
			snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target %s --sysroot /s -nostdinc -S %s -o af.s af.c && '%s/cc' --target %s --sysroot /s -nostdinc -c %s -o af.o af.c && test \"$(awk '/^\\t\\.p2align/{p=$2; next} /^f[0-9]:$/{sub(/:/, \"\"); print $1 \" \" p} /:$/{p=\"\"}' af.s | sort | tr '\\n' ' ')\" = '%s'", run_directory, host_bin, targets[index].target, levels[level], host_bin, targets[index].target, levels[level], wanted);
			status = run_command(command);
			CHECK_I64(status, 0);
		}
	}
}

/*
 * Checks where the cc program passes a struct whose alignment a typedef
 * lowered: the calling conventions place it by the natural alignment of the
 * struct (16 here, 64 in the Microsoft convention cases), both at a call and
 * in the function that takes it.
 */
static void
test_lowered_typedef_passing_end_to_end(void)
{
	static const char types[] =
		"struct Q { _Alignas(16) long a; long b; };\n"
		"typedef struct Q Q1 __attribute__((aligned(1)));\n";
	static const char registers[] =
		"void g(int, Q1); void t(Q1 *p) { g(1, *p); }\n";
	static const char variadic[] =
		"void v(int, ...); void t(Q1 *p) { v(1, *p); }\n";
	static const char stack[] =
		"void k(long, long, long, long, long, long, long, long, int, Q1);\n"
		"void t(Q1 *p) { k(1, 2, 3, 4, 5, 6, 7, 8, 9, *p); }\n";
	static const char callee[] =
		"long c(long a, long b, long c, long d, long e, long f, long g, long h, int i, Q1 q) { return q.b; }\n";
	static const char list[] =
		"long c(int i, ...) { __builtin_va_list ap; Q1 q; __builtin_va_start(ap, i);\n"
		"q = __builtin_va_arg(ap, Q1); __builtin_va_end(ap); return q.b; }\n";
	static const char microsoft_lowered[] =
		"struct W { _Alignas(64) long a; long b; }; typedef struct W W1 __attribute__((aligned(1)));\n"
		"void __attribute__((ms_abi)) g(int, W1); void t(W1 *p) { g(1, *p); }\n";
	static const char microsoft_stack[] =
		"struct W { _Alignas(64) long a; long b; }; typedef struct W W1 __attribute__((aligned(1)));\n"
		"void __attribute__((ms_abi)) g(int, int, int, int, W1); void t(W1 *p) { g(1, 2, 3, 4, *p); }\n";
	static const char microsoft_natural[] =
		"struct W { _Alignas(64) long a; long b; };\n"
		"void __attribute__((ms_abi)) g(int, struct W); void t(struct W *p) { g(1, *p); }\n";
	static const char microsoft_plain[] =
		"struct V { long a, b, c; };\n"
		"void __attribute__((ms_abi)) g(int, struct V); void t(struct V *p) { g(1, *p); }\n";
	static const char microsoft_raised[] =
		"struct W { _Alignas(64) long a; long b; }; typedef struct W WR __attribute__((aligned(128)));\n"
		"void __attribute__((ms_abi)) g(int, WR); void t(WR *p) { g(1, *p); }\n";
	static const char copy[] =
		"struct B { _Alignas(16) char a[48]; }; typedef struct B B1 __attribute__((aligned(1)));\n"
		"void g(B1); void t(B1 *p) { g(*p); }\n";
	static const char copy_after_local[] =
		"struct B { _Alignas(16) char a[48]; }; typedef struct B B1 __attribute__((aligned(1)));\n"
		"void g(B1); void h(char *); void t(B1 *p) { char c[8]; h(c); g(*p); h(c); }\n";
	static const struct {
		const char *target;
		const char *body;
		const char *check;
	} cases[] = {
		/* x86_64: the stack argument starts at 32, and va_arg rounds to 16. */
		{ "x86_64", stack, "grep -q ', 40(%rsp)' lt.s && ! grep -q ', 24(%rsp)' lt.s" },
		{ "x86_64", callee, "grep -q '56(%rbp)' lt.s" },
		{ "x86_64", list, "grep -q 'andq.\\$-16,' lt.s" },

		/* x86_64 Microsoft convention: the copy a call passes by address is aligned to 64, as for the natural type. */
		{ "x86_64", microsoft_lowered, "grep -q 'andq.\\$-64,' lt.s" },
		{ "x86_64", microsoft_stack, "grep -q 'andq.\\$-64,' lt.s" },
		{ "x86_64", microsoft_natural, "grep -q 'andq.\\$-64,' lt.s" },

		/* A struct aligned to 8 needs no rounding, and a typedef that raises the alignment passes the value as its tag. */
		{ "x86_64", microsoft_plain, "! grep -q 'andq.\\$-' lt.s" },
		{ "x86_64", microsoft_raised, "grep -q 'andq.\\$-64,' lt.s" },

		/* arm64: an even pair of registers, a 16-byte boundary on the stack and in the list. */
		{ "arm64", registers, "grep -q 'ldr.x3, ' lt.s && ! grep -q 'ldr.x1, ' lt.s" },
		{ "arm64", variadic, "grep -q 'ldr.x3, ' lt.s && ! grep -q 'ldr.x1, ' lt.s" },
		{ "arm64", stack, "grep -q '\\[sp, #24\\]' lt.s" },
		{ "arm64", list, "grep -q '#-16$' lt.s" },

		/* riscv64: a1 and a2 when named, a2 and a3 when variadic, and 16(sp). */
		{ "riscv64", registers, "grep -q 'lbu.a2, ' lt.s && ! grep -q 'lbu.a3, ' lt.s" },
		{ "riscv64", variadic, "grep -q 'lbu.a3, ' lt.s && ! grep -q 'lbu.a1, ' lt.s" },
		{ "riscv64", stack, "grep -q ', 31(sp)' lt.s" },
		{ "riscv64", list, "grep -q 'andi.*, -16$' lt.s" },

		/* ppc64: an even doubleword, r5 and r6 after an int. */
		{ "ppc64", registers, "grep -q 'ld.%r6, ' lt.s && ! grep -q 'ld.%r4, ' lt.s" },

		/* The copy passed by address lies at a multiple of 16 from an aligned frame base, with a local before it too. */
		{ "arm64", copy, "awk '/add.x0, x29, #/ { sub(/.*#/, \"\"); n = $0 } /bl.g$/ { f = 1; exit } END { exit !(f && n != \"\" && n % 16 == 0) }' lt.s" },
		{ "arm64", copy_after_local, "awk '/add.x0, x29, #/ { sub(/.*#/, \"\"); n = $0 } /bl.g$/ { f = 1; exit } END { exit !(f && n != \"\" && n % 16 == 0) }' lt.s" },
		{ "riscv64", copy, "awk '/addi.a0, s0, -/ { sub(/.*-/, \"\"); n = $0 } /call.g@plt$/ { f = 1; exit } END { exit !(f && n != \"\" && n % 16 == 0) }' lt.s" },
		{ "riscv64", copy_after_local, "awk '/addi.a0, s0, -/ { sub(/.*-/, \"\"); n = $0 } /call.g@plt$/ { f = 1; exit } END { exit !(f && n != \"\" && n % 16 == 0) }' lt.s" },
		{ "ppc32", copy, "awk '/addi.%r3, %r1, / { sub(/.*, /, \"\"); n = $0 } /bl.g$/ { f = 1; exit } END { exit !(f && n != \"\" && n % 16 == 0) }' lt.s" },
		{ "ppc32", copy_after_local, "awk '/addi.%r3, %r1, / { sub(/.*, /, \"\"); n = $0 } /bl.g$/ { f = 1; exit } END { exit !(f && n != \"\" && n % 16 == 0) }' lt.s" }
	};
	char source[PATH_MAX_TEST];
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_lowered_typedef_passing_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* Each case compiles alone to optimized assembly, whose places are looked for. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		snprintf(source, sizeof(source), "%s%s", types, cases[index].body);
		write_file_in_run("lt.c", source);
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -S -O2 --target %s --sysroot /s -nostdinc -o lt.s lt.c > lt.out 2> lt.err && test ! -s lt.err && %s", run_directory, host_bin, cases[index].target, cases[index].check);
		status = run_command(command);
		if (status != 0)
			printf("  %s case %u failed with status %d\n", cases[index].target, (unsigned)index, status);
		CHECK_I64(status, 0);
	}
}

/* Checks the section of a const pointer table: .rodata only when -fno-pic or -fno-pie is the last word of its kind. */
static void
test_fixed_address_end_to_end(void)
{
	static const char fixed[] = "grep -q '\\.section \\.rodata,\"a\"' fa.s && ! grep -q 'data\\.rel\\.ro' fa.s";
	static const char relocated[] = "grep -q '\\.section \\.data\\.rel\\.ro,\"aw\"' fa.s && ! grep -q '\\.section \\.rodata,\"a\"' fa.s";
	static const struct {
		const char *words;
		const char *check;
	} cases[] = {
		{ "-fno-pic", fixed },
		{ "-fno-pie", fixed },
		{ "-fno-pic -fPIC", relocated },
		{ "", relocated },
		{ "-static", relocated },
		{ "-fPIC -fno-pic", fixed }
	};
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_fixed_address_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* Each set of words compiles the same table and looks for the section it went to. */
	write_file_in_run("fa.c", "static const char *const table[] = { \"a\", \"b\" };\nconst char *const *user(void) { return table; }\n");
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -S --target x86_64 --sysroot /s -nostdinc %s -o fa.s fa.c > fa.out 2> fa.err && test ! -s fa.err && %s", run_directory, host_bin, cases[index].words, cases[index].check);
		status = run_command(command);
		if (status != 0)
			printf("  `%s' failed with status %d\n", cases[index].words, status);
		CHECK_I64(status, 0);
	}
}

/* Checks that a link with -fno-pic or -fno-pie takes a const table of pointers: in .data.rel.ro of a dynamic output, in .rodata of a static one. */
static void
test_fixed_address_link_end_to_end(void)
{
	static const char *const targets[] = { "x86_64", "aarch64-unknown-zedbsd", "riscv64-unknown-zedbsd" };
	static const struct {
		const char *words;
		int relocated;
	} cases[] = {
		{ "", 1 },
		{ "-fno-pic", 1 },
		{ "-fno-pie", 1 },
		{ "-shared -fno-pic", 1 },
		{ "-static", 1 },
		{ "-static -fno-pic", 0 }
	};
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t target;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_fixed_address_link_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* The program needs no file of the target: its own _start, no libraries. */
	write_file_in_run("fl.c", "static const char *const table[] = { \"a\", \"b\" };\nconst char *const *user(void) { return table; }\nvoid _start(void) { user(); }\n");
	for (target = 0; target < ZC_COUNTOF(targets); target++) {
		for (index = 0; index < ZC_COUNTOF(cases); index++) {
			snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target %s --sysroot /s -nostdinc -nostdlib %s fl.c -o fl 2> fl.err && test ! -s fl.err && '%s/elfdump' -S fl > fl.sec && %s grep -q '\\.data\\.rel\\.ro ' fl.sec", run_directory, host_bin, targets[target], cases[index].words, host_bin, cases[index].relocated ? "" : "!");
			status = run_command(command);
			if (status != 0)
				printf("  %s `%s' failed with status %d\n", targets[target], cases[index].words, status);
			CHECK_I64(status, 0);
		}
	}
}

/* Runs commands that build a program in the run's directory, then runs it on an x86_64 Linux host and checks its exit status. */
static void
expect_program_status(
	const char *name,
	const char *build,
	const char *program,
	int wanted)
{
	char command[PATH_MAX_TEST];
	int status;

	/* The build. */
	snprintf(command, sizeof(command), "cd '%s' && %s", run_directory, build);
	status = run_command(command);
	if (status != 0)
		printf("  %s: the build failed with status %d\n", name, status);
	CHECK_I64(status, 0);

#if defined(__linux__) && defined(__x86_64__)
	/* The program exits with the value it computed. */
	snprintf(command, sizeof(command), "cd '%s' && ./%s", run_directory, program);
	status = run_command(command);
	if (status != wanted)
		printf("  %s: the program exited with %d\n", name, status);
	CHECK_I64(status, wanted);
#else
	(void)program;
	(void)wanted;
#endif
}

/* Checks the programs linked from a file-scope asm after data, and from functions and objects in sections of their own. */
static void
test_linked_programs_end_to_end(void)
{
	static const char first[] =
		"static const char *const names[] = { \"a\", \"bb\", \"ccc\" };\n"
		"static int op_one(int x) { return x + 1; }\n"
		"static int op_two(int x) { return x * 2; }\n"
		"static int (*const ops[])(int) = { op_one, op_two };\n"
		"static int counter(void) { static int n = 10; return ++n; }\n"
		"int unused_function(void) { return 99; }\n"
		"int first(void) { return ops[1](ops[0](0)) + counter() - 10 + names[2][0] - 'c'; }\n";
	static const char second[] =
		"static int op_one(int x) { return x + 100; }\n"
		"static int counter(void) { static int n = 20; return ++n; }\n"
		"static int pick(int n) { switch (n) { case 0: return 1; case 1: return 2; case 2: return 3; case 3: return 4; case 4: return 5; case 5: return 6; default: return 0; } }\n"
		"int second(void) { return op_one(0) - 90 + counter() - 20 + pick(3) - 4; }\n";
	char build[PATH_MAX_TEST];
	const char *host_bin;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_linked_programs_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* The programs start at their own _start, which gives run()'s value to the host's exit system call. */
	write_file_in_run("lp-start.c", "__asm__(\".globl _start\\n_start:\\n\\tcall run\\n\\tmovl %eax, %edi\\n\\tmovl $60, %eax\\n\\tsyscall\\n\");\n");

	/* An asm after a data object is in the code all the same. */
	write_file_in_run("lp-asm.c", "__asm__(\".globl asmfn\\nasmfn:\\n\\tmovl $42, %eax\\n\\tret\\n\");\nint tail = 5;\n");
	write_file_in_run("lp-run.c", "int asmfn(void);\nint run(void) { return asmfn(); }\n");
	snprintf(build, sizeof(build), "'%s/cc' --target x86_64 --sysroot /s -nostdinc -nostdlib -static lp-start.c lp-asm.c lp-run.c -o lp-a", host_bin);
	expect_program_status("asm after data", build, "lp-a", 42);
	snprintf(build, sizeof(build), "'%s/cc' --target x86_64 --sysroot /s -nostdinc -nostdlib -static -ffunction-sections -fdata-sections lp-start.c lp-asm.c lp-run.c -o lp-b", host_bin);
	expect_program_status("asm after data in sections", build, "lp-b", 42);

	/* Sections of their own, with the same names of static things in two files, linked with --gc-sections. */
	write_file_in_run("lp-first.c", first);
	write_file_in_run("lp-second.c", second);
	write_file_in_run("lp-both.c", "int first(void);\nint second(void);\nint run(void) { return first() * 16 + second(); }\n");
	snprintf(build, sizeof(build), "'%s/cc' --target x86_64 --sysroot /s -nostdinc -nostdlib -static -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections lp-start.c lp-first.c lp-second.c lp-both.c -o lp-c", host_bin);
	expect_program_status("gc-sections", build, "lp-c", 59);
}

/* Checks that -ffunction-sections and -fdata-sections reach the assembly, with a switch's table in the function's own section. */
static void
test_section_options_end_to_end(void)
{
	static const char source[] =
		"int counter;\n"
		"const int constant = 3;\n"
		"int pick(int n) { switch (n) { case 0: return 5; case 1: return 7; case 2: return 9; case 3: return 11; case 4: return 13; case 5: return 15; default: return counter + constant; } }\n"
		"static int helper(void) { return pick(2); }\n"
		"int user(void) { return helper() + pick(counter); }\n";
	char command[PATH_MAX_TEST];
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_section_options_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	write_file_in_run("so.c", source);

	/* Both options: a section for each function and each object; the text still assembles. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -S -O2 --target x86_64 --sysroot /s -nostdinc -fno-inline -ffunction-sections -fdata-sections -o so.s so.c > so.out 2> so.err && test ! -s so.err && '%s/cc' -c --target x86_64 --sysroot /s -o so.o so.s", run_directory, host_bin, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "cd '%s' && grep -q '\\.section \\.text\\.pick,' so.s && grep -q '\\.section \\.text\\.helper,' so.s && grep -q '\\.section \\.text\\.user,' so.s", run_directory);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "cd '%s' && grep -q '\\.section \\.bss\\.counter,' so.s && grep -q '\\.section \\.rodata\\.constant,' so.s", run_directory);
	status = run_command(command);
	CHECK_I64(status, 0);

	/* The body of a function, with its jump table, does not leave the function's section. */
	snprintf(command, sizeof(command), "cd '%s' && ! awk '/^\\t\\.type pick,/ { f = 1 } /^\\t\\.size pick,/ { f = 0 } f && /^\\t\\.(section|text|data|bss)/ { found = 1 } END { exit !found }' so.s", run_directory);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "cd '%s' && awk '/^\\t\\.type pick,/ { f = 1 } /^\\t\\.size pick,/ { f = 0 } f && /^\\tjmp\\t\\*%%/ { jump = 1 } f && /^\\t\\.long\\t\\.L/ { table = 1 } END { exit !(jump && table) }' so.s", run_directory);
	status = run_command(command);
	CHECK_I64(status, 0);

	/* Without them the text is in the one code section. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -S -O2 --target x86_64 --sysroot /s -nostdinc -fno-inline -o so.s so.c > so.out 2> so.err && test ! -s so.err && ! grep -q '\\.section \\.text\\.' so.s && ! grep -q '\\.section \\.bss\\.' so.s", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
}

/* Checks that the size -Wframe-larger-than= reports is what the prologue lowers the stack by, on every target, for a small frame, a variadic function and a frame past 4 KiB. */
static void
test_frame_limit_targets_end_to_end(void)
{
	static const char *const sources[] = {
		"void use(char *p);\nvoid f(int a, int b) { char buffer[200]; use(buffer); use(buffer + a + b); }\n",
		"void use(char *p);\nvoid f(int a, ...) { __builtin_va_list ap; char buffer[200]; __builtin_va_start(ap, a); use(buffer); use(__builtin_va_arg(ap, char *)); __builtin_va_end(ap); }\n",
		"void use(char *p);\nvoid f(int a, int b) { char buffer[5000]; use(buffer); use(buffer + a + b); }\n"
	};
	static const struct {
		const char *target;
		const char *lowered;
	} cases[] = {
		{ "x86_64", "/^\\tpushq\\t%/ { n += 8 } /^\\tsubq\\t\\$/ { sub(/.*\\$/, \"\"); sub(/,.*/, \"\"); print $0 + n; exit }" },
		{ "i386", "/^\\tsubl\\t\\$/ { sub(/.*\\$/, \"\"); sub(/,.*/, \"\"); print $0 + 4; exit }" },
		{ "arm64", "/^\\tsub\\tsp, sp, #/ { sub(/.*#/, \"\"); print; exit } /^\\tmovz\\tx15, #/ { sub(/.*#/, \"\"); v = $0 } /^\\tsub\\tsp, sp, x15/ { print v; exit }" },
		{ "riscv64", "/^\\taddi\\tsp, sp, -/ { sub(/.*-/, \"\"); n += $0 } /^\\tlui\\tt4, / { u = $NF } /^\\taddiw\\tt4, t4, / { l = $NF } /^\\tsub\\tsp, sp, t4/ { n += u * 4096 + l } /^\\.L[0-9]*\\.1:/ { exit } END { print n }" },
		{ "ppc32", "/^\\tstwu\\t%r1, -/ { sub(/.*-/, \"\"); sub(/\\(.*/, \"\"); print; exit }" },
		{ "ppc64", "/^\\tstdu\\t%r1, -/ { sub(/.*-/, \"\"); sub(/\\(.*/, \"\"); print; exit }" },
		{ "m68k", "/^\\tlink\\.w\\t%a6, #-/ { sub(/.*-/, \"\"); print $0 + 4; exit }" }
	};
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t source;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_frame_limit_targets_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* The number in the warning is compared with the sum the prologue subtracts. */
	for (source = 0; source < ZC_COUNTOF(sources); source++) {
		write_file_in_run("fr.c", sources[source]);
		for (index = 0; index < ZC_COUNTOF(cases); index++) {
			snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -S -O2 --target %s --sysroot /s -nostdinc -Wframe-larger-than=0 -o fr.s fr.c 2> fr.err && awk '%s' fr.s > fr.lowered", run_directory, host_bin, cases[index].target, cases[index].lowered);
			status = run_command(command);
			CHECK_I64(status, 0);
			snprintf(command, sizeof(command), "cd '%s' && test -s fr.lowered && test \"$(sed -n 's/.*stack frame of \\([0-9]*\\) bytes.*/\\1/p' fr.err)\" = \"$(cat fr.lowered)\"", run_directory);
			status = run_command(command);
			if (status != 0)
				printf("  %s, source %u: the warning and the prologue differ\n", cases[index].target, (unsigned)source);
			CHECK_I64(status, 0);
		}
	}
}

/* Checks when -Wframe-larger-than= warns: only past the limit, for every function, never with -w or after -Wno-frame-larger-than, and as an error with -Werror. */
static void
test_frame_limit_warning_end_to_end(void)
{
	static const char *const steps[] = {
		"\"$CC\" -c -o wa.o -Wframe-larger-than=$n wa.c 2> wa.err && test ! -s wa.err",
		"\"$CC\" -c -o wa.o -Wframe-larger-than=$((n - 1)) wa.c 2> wa.err && test \"$(grep -c 'stack frame' wa.err)\" = 1 && grep -q 'warning: large:' wa.err",
		"\"$CC\" -c -o wa.o -w -Wframe-larger-than=0 wa.c 2> wa.err && test ! -s wa.err",
		"\"$CC\" -c -o wa.o -Wframe-larger-than=0 -Wno-frame-larger-than wa.c 2> wa.err && test ! -s wa.err",
		"! \"$CC\" -c -o we.o -Werror -Wframe-larger-than=$((n - 1)) wa.c 2> wa.err && grep -q 'error:' wa.err && test ! -e we.o",
		"\"$CC\" -c -o wb.o -Werror=frame-larger-than=$n wb.c 2> wb.err && grep -q 'warning:' wb.err && ! grep -q 'error:' wb.err",
		"! \"$CC\" -c -o we.o -Werror=frame-larger-than=$((n - 1)) wb.c 2> wb.err && grep -q 'error: large:' wb.err && grep -q 'warning:' wb.err && test ! -e we.o",
		"! \"$CC\" -c -o we.o -Werror=frame-larger-than=$((n - 1)) -Wno-error wa.c 2> wa.err && grep -q 'error: large:' wa.err",
		"\"$CC\" -c -o wa.o -Werror=frame-larger-than=$((n - 1)) -Wno-error=frame-larger-than wa.c 2> wa.err && grep -q 'warning: large:' wa.err && ! grep -q 'error:' wa.err",
		"\"$CC\" -c -o wa.o -Werror=frame-larger-than=$((n - 1)) -Wno-error=frame-larger-than= wa.c 2> wa.err && grep -q 'warning: large:' wa.err && ! grep -q 'error:' wa.err",
		"\"$CC\" -c -o wa.o -Werror=frame-larger-than=$((n - 1)) -Wframe-larger-than=$n wa.c 2> wa.err && test ! -s wa.err",
		"\"$CC\" -c -o wa.o -Werror=frame-larger-than=0 -Wno-frame-larger-than= wa.c 2> wa.err && test ! -s wa.err"
	};
	char command[PATH_MAX_TEST];
	const char *host_bin;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_frame_limit_warning_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	write_file_in_run("wa.c", "void use(char *p);\nvoid small(void) { char buffer[8]; use(buffer); }\nvoid large(void) { char buffer[200]; use(buffer); }\n");
	write_file_in_run("wb.c", "#warning another\nvoid use(char *p);\nvoid large(void) { char buffer[200]; use(buffer); }\n");

	/* A script stands for cc with the target's words, so that each step is short. */
	snprintf(command, sizeof(command), "cd '%s' && printf '#!/bin/sh\\nexec %s/cc --target x86_64 --sysroot /s -nostdinc \"$@\"\\n' > wacc && chmod +x wacc", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);

	/* n is the size of the large frame, read from its warning; every step is judged against it. */
	for (index = 0; index < ZC_COUNTOF(steps); index++) {
		snprintf(command, sizeof(command), "cd '%s' && CC=./wacc && n=$(\"$CC\" -S -o wa.s -Wframe-larger-than=0 wa.c 2>&1 | sed -n 's/.*large: the stack frame of \\([0-9]*\\) .*/\\1/p') && test -n \"$n\" && %s", run_directory, steps[index]);
		status = run_command(command);
		if (status != 0)
			printf("  frame limit step %u failed with status %d\n", (unsigned)index, status);
		CHECK_I64(status, 0);
	}
}

/* Checks the cc program with -pthread, -pipe, -g variants, -include, -Wp, (no files of the target are needed: nothing is linked and no header of the system is read). */
static void
test_extra_options_end_to_end(void)
{
	char command[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	struct zc_buf plain;
	struct zc_buf other;
	const char *host_bin;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_extra_options_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	make_directory_in_run("extra");
	snprintf(path, sizeof(path), "%s/extra", run_directory);
	write_file_in_run("extra/a.c", "int a = 1;\n");
	write_file_in_run("extra/h.h", "#define X 3\n");
	write_file_in_run("extra/b.c", "int y = X;\n");
	write_file_in_run("extra/o.h", "int from_o;\n");
	write_file_in_run("extra/t.h", "int from_t;\n");
	write_file_in_run("extra/m.c", "int from_m;\n");

	/* -pthread, -pipe and -ggdb make the same object as the command without them. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c a.c -o plain.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -pthread -pipe -ggdb -c a.c -o flags.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/plain.o", path);
	read_binary(command, &plain);
	snprintf(command, sizeof(command), "%s/flags.o", path);
	read_binary(command, &other);
	CHECK(plain.length > 0);
	CHECK_U64(other.length, plain.length);
	if (other.length == plain.length)
		CHECK(memcmp(plain.data, other.data, plain.length) == 0);
	zc_buf_free(&plain);
	zc_buf_free(&other);

	/* -include h.h gives the macro X to the main file. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -include h.h b.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(strstr((const char *)plain.data, "int y = 3;") != NULL);
	zc_buf_free(&plain);

	/* Two -include files are both entered from the main file and left back to it, one after the other: the line markers never nest them. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -include o.h -include t.h m.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	{
		const char *text;
		const char *enter_o;
		const char *enter_t;
		const char *back;

		text = (const char *)plain.data;
		enter_o = strstr(text, "# 1 \"o.h\" 1");
		enter_t = strstr(text, "# 1 \"t.h\" 1");
		CHECK(enter_o != NULL);
		CHECK(enter_t != NULL);
		CHECK(strstr(text, "# 1 \"o.h\" 2") == NULL);
		CHECK(strstr(text, "# 1 \"t.h\" 2") == NULL);
		if (enter_o != NULL && enter_t != NULL) {
			CHECK(enter_o < enter_t);
			/* The main file is returned to (flag 2) before t.h is entered, and again after it. */
			back = strstr(enter_o, "m.c\" 2");
			CHECK(back != NULL);
			if (back != NULL)
				CHECK(back < enter_t);
			CHECK(strstr(enter_t, "m.c\" 2") != NULL);
		}
	}
	zc_buf_free(&plain);

	/* A file that includes a #pragma once header, then that header as the next -include, is no error. */
	write_file_in_run("extra/fa.h", "#include \"fb.h\"\n");
	write_file_in_run("extra/fb.h", "#pragma once\nstruct s { int x; };\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c -include fa.h -include fb.h m.c -o fa.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);

	/* -E with -c only preprocesses: the text goes to the standard output or to the file -o names, and no object is made. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c -E -P a.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK_STR((const char *)plain.data, "int a = 1;\n");
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "%s/a.o", path);
	CHECK_I64(file_exists(command), 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -c -P a.c -o both.i > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/both.i", path);
	read_text(command, &plain);
	CHECK_STR((const char *)plain.data, "int a = 1;\n");
	zc_buf_free(&plain);

	/* The dependency list follows the order of the command line, and so do the errors for files that are missing. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c -MD -MF order.d -include o.h -include t.h m.c -o order.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/order.d", path);
	read_text(command, &plain);
	{
		const char *first;
		const char *second;

		first = strstr((const char *)plain.data, "o.h");
		second = strstr((const char *)plain.data, "t.h");
		CHECK(first != NULL);
		CHECK(second != NULL);
		if (first != NULL && second != NULL)
			CHECK(first < second);
	}
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -include nx1.h -include nx2.h m.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK(status != 0);
	snprintf(command, sizeof(command), "%s/err.txt", path);
	read_text(command, &plain);
	{
		const char *first;
		const char *second;

		first = strstr((const char *)plain.data, "nx1.h");
		second = strstr((const char *)plain.data, "nx2.h");
		CHECK(first != NULL);
		CHECK(second != NULL);
		if (first != NULL && second != NULL)
			CHECK(first < second);
	}
	zc_buf_free(&plain);

	/* -Wp,-MD,dep.d writes dep.d. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c -Wp,-MD,dep.d a.c -o w.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/dep.d", path);
	CHECK_I64(file_exists(command), 1);

	/* -Wp,-foo is a usage error (status 2). */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c -Wp,-foo a.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 2);

	/* -E -MD writes the rule next to the text: m.d in the current directory without -o, and beside -o with it. */
	write_file_in_run("extra/dm.c", "#include \"h.h\"\nint dm = X;\n");
	make_directory_in_run("extra/sub");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -MD dm.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/dm.d", path);
	CHECK_I64(file_exists(command), 1);
	if (file_exists(command) != 0) {
		read_text(command, &plain);
		CHECK(strncmp((const char *)plain.data, "dm.o: dm.c \\\n h.h", 17) == 0);
		zc_buf_free(&plain);
	}
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -MD dm.c -o sub/out.i > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/sub/out.d", path);
	CHECK_I64(file_exists(command), 1);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -Wp,-MD,w.d dm.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/w.d", path);
	CHECK_I64(file_exists(command), 1);

	/* -M writes only the rule to the standard output. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -M dm.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(strncmp((const char *)plain.data, "dm.o: dm.c \\\n h.h", 17) == 0);
	CHECK(strstr((const char *)plain.data, "int dm") == NULL);
	zc_buf_free(&plain);

	/* -MM with -MF writes the rule to that file and nothing to the standard output. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -MM -MF r.d dm.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK_U64(plain.length, 0);
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "%s/r.d", path);
	CHECK_I64(file_exists(command), 1);

	/* -P leaves out the line markers. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -P dm.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(plain.length > 0);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "int dm") != NULL);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "# ") == NULL);
	zc_buf_free(&plain);

	/* After an error -E still writes the text to the standard output, the lines after the error too, and fails; with -o it makes no file. */
	write_file_in_run("extra/bad.c", "int before;\n#error stop\nint after;\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -P bad.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "int before;") != NULL);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "int after;") != NULL);
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -P bad.c -o bad.i > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(command, sizeof(command), "%s/bad.i", path);
	CHECK_I64(file_exists(command), 0);

	/* The standard input: -E reads it as C, -x c -c names the object after "-", and its rule lists no source. */
	snprintf(command, sizeof(command), "cd '%s' && printf 'int si = X;\\n' | '%s/cc' --target x86_64 --sysroot /nonexistent -E -DX=7 - > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "int si = 7;") != NULL);
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "cd '%s' && printf '#include \"h.h\"\\n' | '%s/cc' --target x86_64 --sysroot /nonexistent -M - > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(plain.length > 0 && strncmp((const char *)plain.data, "-.o: \\\n h.h", 11) == 0);
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "cd '%s' && printf 'int so;\\n' | '%s/cc' --target x86_64 --sysroot /nonexistent -x c -c - > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/-.o", path);
	CHECK_I64(file_exists(command), 1);
	snprintf(command, sizeof(command), "cd '%s' && printf 'int so;\\n' | '%s/cc' --target x86_64 --sysroot /nonexistent -c - > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 2);

	/* -dM lists the macros in place of the text; -undef leaves out the target's; -C keeps the comments; -imacros keeps only the macros of its file. */
	snprintf(command, sizeof(command), "cd '%s' && echo | '%s/cc' --target x86_64 --sysroot /nonexistent -nostdinc -E -dM - > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "#define __x86_64__ 1\n") != NULL);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "__LINE__") == NULL);
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "cd '%s' && echo | '%s/cc' --target x86_64 --sysroot /nonexistent -nostdinc -E -undef -DU=1 -dM - > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "#define __STDC__ 1\n") != NULL);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "#define U 1\n") != NULL);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "__x86_64__") == NULL);
	zc_buf_free(&plain);
	write_file_in_run("extra/im.h", "#define IM 5\nimtext\n");
	snprintf(command, sizeof(command), "cd '%s' && printf 'int im = IM; /* c */\\n' | '%s/cc' --target x86_64 --sysroot /nonexistent -nostdinc -E -P -C -imacros im.h - > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "int im = 5; /* c */") != NULL);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "imtext") == NULL);
	zc_buf_free(&plain);

	/* -dD writes the #define and #undef lines with the text; -dI the #include lines; -CC keeps the comments of a #define. */
	write_file_in_run("extra/dd.h", "int dh;\n");
	write_file_in_run("extra/dd.c", "#include \"dd.h\"\n#define DD 3 /* d */\nint dd = DD;\n#undef DD\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -nostdinc -E -P -dDI -CC dd.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK(plain.length > 0 && strstr((const char *)plain.data, "#include \"dd.h\"\nint dh;\n#define DD 3 /* d */\nint dd = 3 /* d */;\n#undef DD\n") != NULL);
	zc_buf_free(&plain);

	/* A source with an error in an include makes no dependency file. */
	write_file_in_run("extra/bad.c", "#include \"missing.h\"\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -MD bad.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(command, sizeof(command), "%s/bad.d", path);
	CHECK_I64(file_exists(command), 0);

	/* A .S compiled with -c writes the rule as a C source does: beside -o, and where -Wp,-MMD names; a .s has none. */
	write_file_in_run("extra/da.S", "#include \"h.h\"\n\t.text\n\t.globl da\nda:\tmovl $X, %eax\n\tret\n");
	write_file_in_run("extra/ds.s", "\t.text\n\t.globl ds\nds:\tret\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c -MD da.S -o sub/da.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/sub/da.d", path);
	CHECK_I64(file_exists(command), 1);
	if (file_exists(command) != 0) {
		read_text(command, &plain);
		CHECK(strncmp((const char *)plain.data, "sub/da.o: da.S \\\n h.h", 21) == 0);
		zc_buf_free(&plain);
	}
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c -Wp,-MMD,das.d da.S > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/das.d", path);
	CHECK_I64(file_exists(command), 1);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c -MD ds.s > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/ds.d", path);
	CHECK_I64(file_exists(command), 0);

	/* A preprocessed source (.i) has no rule: -MD writes no file with -c, -S or -E, and -M writes nothing. */
	write_file_in_run("extra/dp.i", "# 1 \"dp.c\"\nint dp(void) { return 1; }\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -c -MD dp.i -o sub/dp.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/sub/dp.o", path);
	CHECK_I64(file_exists(command), 1);
	snprintf(command, sizeof(command), "%s/sub/dp.d", path);
	CHECK_I64(file_exists(command), 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -S -MMD dp.i > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/dp.d", path);
	CHECK_I64(file_exists(command), 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -MD dp.i -o sub/dpe.i > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/sub/dpe.d", path);
	CHECK_I64(file_exists(command), 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -M dp.i > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK_I64((long)plain.length, 0);
	zc_buf_free(&plain);

	/* The flag 3 of a line marker in a preprocessed source makes what follows it a system header: -pedantic says nothing of it. */
	write_file_in_run("extra/sm.i", "# 1 \"sm.c\"\n# 1 \"h.h\" 1 3\nlong long big;\n# 2 \"sm.c\" 2\nint sm(void) { return 1; }\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -std=c89 -pedantic -c sm.i -o sub/sm.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/err.txt", path);
	read_text(command, &plain);
	CHECK_I64((long)plain.length, 0);
	zc_buf_free(&plain);

	/* So do the markers that -E writes around what a system header's macro made: the text compiles with the warnings of the source, none for the macro of <sysm.h> and one for the program's own line. */
	write_file_in_run("extra/sysm.h", "#define SYSBIG long long\n");
	write_file_in_run("extra/sx.c", "#include <sysm.h>\nSYSBIG a;\nint sx(void) { return sizeof(SYSBIG); }\n");
	write_file_in_run("extra/sw.c", "#include <sysm.h>\nSYSBIG a;\nlong long b;\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -isystem . -E sx.c -o sx.i > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -std=c89 -pedantic-errors -c sx.i -o sub/sx.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -isystem . -E sw.c -o sw.i > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -std=c89 -pedantic-errors -c sw.i -o sub/sw.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(command, sizeof(command), "%s/err.txt", path);
	read_text(command, &plain);
	CHECK(strstr((const char *)plain.data, "sw.c:3:") != NULL);
	CHECK(strstr((const char *)plain.data, "sw.c:2:") == NULL);
	zc_buf_free(&plain);

	/* -traditional and -traditional-cpp read the lines of text as text under -E: the white space stays, a comment joins what is around it, and a quote may be open. */
	write_file_in_run("extra/tr.c", "#define cat(a,b) a/**/b\nx   y\tcat(o,ne)   don't // z\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -E -P -traditional tr.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK_STR((const char *)plain.data, "x   y\tone   don't // z\n");
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -std=c99 -trigraphs -E -P -Wp,-traditional-cpp tr.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/out.txt", path);
	read_text(command, &plain);
	CHECK_STR((const char *)plain.data, "x   y\tone   don't // z\n");
	zc_buf_free(&plain);

	/* An assembler source is preprocessed so and assembled. */
	write_file_in_run("extra/tr.S", "#define N(a) a/**/_end\n\t.text\n\t.globl N(tr)\nN(tr):\n\tret\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -traditional-cpp -c tr.S -o sub/tr.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);

	/* The compiler reads tokens, so a C source or a header that is not only preprocessed is refused; one preprocessed already is compiled as ever. */
	write_file_in_run("extra/trc.c", "int trc;\n");
	write_file_in_run("extra/trh.h", "int trh;\n");
	write_file_in_run("extra/tri.i", "int tri;\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -traditional -c trc.c -o sub/trc.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(command, sizeof(command), "%s/err.txt", path);
	read_text(command, &plain);
	CHECK(strstr((const char *)plain.data, "trc.c: -traditional is only for -E and for assembler sources") != NULL);
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -traditional-cpp trh.h > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -traditional -c tri.i -o sub/tri.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);

	/* -fsyntax-only reports the errors of the language and writes no object, no assembly and no program, but still the rule of -MD. */
	write_file_in_run("extra/sy.c", "#include \"h.h\"\nint sy(void) { return X; }\n");
	write_file_in_run("extra/sb.c", "int sb(void) { return undeclared_name; }\n");
	write_file_in_run("extra/se.S", "#error stop\n");
	write_file_in_run("extra/ss.s", "\t.text\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -fsyntax-only sy.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/a.out", path);
	CHECK_I64(file_exists(command), 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -fsyntax-only -c -MD sy.c -o sub/sy.o > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/sub/sy.o", path);
	CHECK_I64(file_exists(command), 0);
	snprintf(command, sizeof(command), "%s/sub/sy.d", path);
	CHECK_I64(file_exists(command), 1);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -S -fsyntax-only sy.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/sy.s", path);
	CHECK_I64(file_exists(command), 0);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -fsyntax-only sy.c sb.c > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(command, sizeof(command), "%s/err.txt", path);
	read_text(command, &plain);
	CHECK(strstr((const char *)plain.data, "undeclared_name") != NULL);
	zc_buf_free(&plain);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -fsyntax-only se.S > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot /nonexistent -fsyntax-only ss.s > out.txt 2> err.txt", path, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(command, sizeof(command), "%s/ss.o", path);
	CHECK_I64(file_exists(command), 0);
}

/* Checks the cc program: usage errors, the stages, the objects and executables it makes, and that it builds every C90 test. */
static void
test_end_to_end(void)
{
	char command[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	char root[PATH_MAX_TEST];
	char sysroot[PATH_MAX_TEST];
	char line_buffer[PATH_MAX_TEST];
	char c90_directory[PATH_MAX_TEST];
	char name[PATH_MAX_TEST];
	char stem[PATH_MAX_TEST];
	char source_second[PATH_MAX_TEST];
	struct zc_buf bytes;
	struct zc_buf second;
	struct zc_buf messages;
	struct zc_obj obj;
	struct zc_diag diag;
	uint32_t symbol;
	struct dirent *entry;
	DIR *directory;
	const char *host_bin;
	const char *line;
	const char *end;
	size_t length;
	size_t built;
	size_t expected_built;
	int found;
	int status;
	int error;

	/* Without the tools or the target's files there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_end_to_end: ZCC_HOST_BIN is not set\n");
		return;
	}
	found = tree_root(root, sizeof(root));
	if (found == 0) {
		printf("SKIP test_end_to_end: the tree of the sources is not known\n");
		return;
	}
	found = find_sysroot(root, sysroot, sizeof(sysroot));
	if (found == 0) {
		printf("SKIP test_end_to_end: no sysroot (set ZCC_SYSROOT to its usr/lib)\n");
		return;
	}

	/* A cross driver needs a sysroot: without one the command is a usage error, status 2. */
	write_file_in_run("t.c", "int main(void)\n{\n\treturn 3;\n}\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' -c t.c > out.txt 2> err.txt", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 2);
	snprintf(path, sizeof(path), "%s/t.o", run_directory);
	CHECK_I64(file_exists(path), 0);

	/* An unknown option and a missing input are usage errors; a missing file is a compile error, status 1. */
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-bogus t.c");
	status = run_command(command);
	CHECK_I64(status, 2);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c");
	status = run_command(command);
	CHECK_I64(status, 2);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c missing.c");
	status = run_command(command);
	CHECK_I64(status, 1);

	/* -c: t.o appears in the current directory, and holds the global function main. */
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c t.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/t.o", run_directory);
	CHECK_I64(file_exists(path), 1);
	zc_buf_init(&bytes);
	error = zc_file_read(path, &bytes);
	CHECK_I64(error, 0);
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(bytes.data, bytes.length, "t.o", &zc_target_x86_64, &obj, &diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		symbol = zc_obj_find_symbol(&obj, "main");
		CHECK(symbol != ZC_OBJ_NONE);
		if (symbol != ZC_OBJ_NONE) {
			CHECK_I64(zc_obj_symbol_at(&obj, symbol)->binding, ZC_STB_GLOBAL);
			CHECK_I64(zc_obj_symbol_at(&obj, symbol)->type, ZC_STT_FUNC);
			CHECK(zc_obj_symbol_at(&obj, symbol)->section != ZC_OBJ_UNDEF);
		}
	}
	zc_obj_free(&obj);
	zc_buf_free(&bytes);

	/* -o names the object of a single input, in another directory. */
	make_directory_in_run("sub");
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c -o sub/named.o t.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/sub/named.o", run_directory);
	CHECK_I64(file_exists(path), 1);

	/* -E: the text begins with the marker of the main file at its first line that is not a directive (line 2 here), and macros and -D are expanded. */
	write_file_in_run("e.c", "#define TWICE(x) ((x) + (x))\nint value = TWICE(FOO);\n");
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-E -DFOO=21 e.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/out.txt", run_directory);
	read_text(path, &bytes);
	CHECK(strncmp((const char *)bytes.data, "# 2 \"e.c\"", 9) == 0);
	CHECK(strstr((const char *)bytes.data, "int value = ((21) + (21));") != NULL);
	zc_buf_free(&bytes);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-E -DFOO=21 -o e.i e.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/e.i", run_directory);
	read_text(path, &bytes);
	CHECK(strstr((const char *)bytes.data, "int value = ((21) + (21));") != NULL);
	zc_buf_free(&bytes);

	/* -S: assembly text with main, which the as program accepts. */
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-S t.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/t.s", run_directory);
	read_text(path, &bytes);
	CHECK(strstr((const char *)bytes.data, "main:") != NULL);
	zc_buf_free(&bytes);
	snprintf(command, sizeof(command), "cd '%s' && '%s/as' --target=x86_64 -o t-from-s.o t.s > out.txt 2> err.txt", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/t-from-s.o", run_directory);
	CHECK_I64(file_exists(path), 1);

	/* A .S file goes through the preprocessor, a .s file does not: both make an object that defines f. */
	write_file_in_run("f.S", "#define VALUE 5\n\t.text\n\t.globl f\nf:\tmovl $VALUE, %eax\n\tret\n");
	write_file_in_run("g.s", "\t.text\n\t.globl g\ng:\tmovl $6, %eax\n\tret\n");
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c f.S g.s");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/f.o", run_directory);
	read_binary(path, &bytes);
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(bytes.data, bytes.length, "f.o", &zc_target_x86_64, &obj, &diag);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK(zc_obj_find_symbol(&obj, "f") != ZC_OBJ_NONE);
	zc_obj_free(&obj);
	zc_buf_free(&bytes);
	snprintf(path, sizeof(path), "%s/g.o", run_directory);
	CHECK_I64(file_exists(path), 1);

	/* Static link: a.out is an executable at a fixed address of the x86_64 machine. */
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-static t.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/a.out", run_directory);
	read_binary(path, &bytes);
	CHECK(bytes.length > 64);
	CHECK(memcmp(bytes.data, "\177ELF", 4) == 0);
	CHECK_U64(zc_get_le(bytes.data + 16, 2), 2);
	CHECK_U64(zc_get_le(bytes.data + 18, 2), 62);
	zc_buf_free(&bytes);

	/* Dynamic link (the default): a position independent executable. */
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-o dyn t.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/dyn", run_directory);
	read_binary(path, &bytes);
	CHECK(bytes.length > 64);
	CHECK_U64(zc_get_le(bytes.data + 16, 2), 3);
	zc_buf_free(&bytes);

	/* The link command -v prints, given to the ld program, makes the same bytes (for object file operands). */
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-v -static -o t2 t.o");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &messages);
	line = strstr((const char *)messages.data, "\nld ");
	CHECK(line != NULL);
	if (line != NULL) {
		line++;
		end = strchr(line, '\n');
		CHECK(end != NULL);
		length = (size_t)(end - line);
		CHECK(length < sizeof(name));
		memcpy(name, line, length);
		name[length] = '\0';

		/* The line is "ld ... -o t2 ..."; the second link writes t3. */
		CHECK(strstr(name, " -o t2 ") != NULL);
		snprintf(command, sizeof(command), "cd '%s' && '%s/ld' %s", run_directory, host_bin, name + 3);
		found = 0;
		if (strstr(command, " -o t2 ") != NULL)
			found = 1;
		if (found != 0)
			memcpy(strstr(command, " -o t2 ") + 4, "t3", 2);
		strcat(command, " > out.txt 2> err.txt");
		status = run_command(command);
		CHECK_I64(status, 0);
		snprintf(path, sizeof(path), "%s/t2", run_directory);
		read_binary(path, &bytes);
		snprintf(path, sizeof(path), "%s/t3", run_directory);
		read_binary(path, &second);
		CHECK_U64(bytes.length, second.length);
		if (bytes.length == second.length)
			CHECK_MEM(bytes.data, second.data, bytes.length);
		CHECK(bytes.length > 64);
		zc_buf_free(&bytes);
		zc_buf_free(&second);
	}
	zc_buf_free(&messages);

	/* Dependencies: -MMD leaves out the header found through the system directory; the file is next to the object. */
	write_file_in_run("m.c", "#include \"m-user.h\"\n#include <m-sys.h>\nint m;\n");
	write_file_in_run("m-user.h", "int mu;\n");
	make_directory_in_run("msys");
	write_file_in_run("msys/m-sys.h", "int ms;\n");
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-MMD -MP -isystem msys -c -o sub/m.o m.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/sub/m.d", run_directory);
	read_text(path, &bytes);
	CHECK_STR((const char *)bytes.data, "sub/m.o: m.c \\\n m-user.h\nm-user.h:\n");
	zc_buf_free(&bytes);

	/* An error in one operand does not stop the others; the good one's object is made, and nothing is linked. */
	write_file_in_run("bad.c", "int bad(void) { return undeclared_name; }\n");
	write_file_in_run("good.c", "int good(void) { return 1; }\n");
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c bad.c good.c");
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(path, sizeof(path), "%s/good.o", run_directory);
	CHECK_I64(file_exists(path), 1);
	snprintf(path, sizeof(path), "%s/bad.o", run_directory);
	CHECK_I64(file_exists(path), 0);
	make_directory_in_run("linkfail");
	snprintf(command, sizeof(command), "cd '%s/linkfail' && '%s/cc' --target x86_64 --sysroot '%s' -static ../bad.c ../good.c > out.txt 2> err.txt", run_directory, host_bin, sysroot);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(path, sizeof(path), "%s/linkfail/a.out", run_directory);
	CHECK_I64(file_exists(path), 0);
	snprintf(path, sizeof(path), "%s/linkfail/err.txt", run_directory);
	read_text(path, &messages);
	CHECK(strstr((const char *)messages.data, "undeclared") != NULL);
	zc_buf_free(&messages);

	/* A library that cannot be found is an error of the link, status 1, and no output. */
	snprintf(command, sizeof(command), "cd '%s/linkfail' && '%s/cc' --target x86_64 --sysroot '%s' -static ../t.c -lnosuchlib > out.txt 2> err.txt", run_directory, host_bin, sysroot);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(path, sizeof(path), "%s/linkfail/a.out", run_directory);
	CHECK_I64(file_exists(path), 0);

	/* -v alone prints the version line and succeeds. */
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-v");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &messages);
	CHECK(strstr((const char *)messages.data, "zedBSD cc 0.1 (target x86_64)") != NULL);
	zc_buf_free(&messages);

	/* A library named twice with the C library is no problem, for a static and a dynamic link. */
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-static -o libs-static t.c -lm -lc");
	status = run_command(command);
	CHECK_I64(status, 0);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-o libs-dynamic t.c -lm -lc");
	status = run_command(command);
	CHECK_I64(status, 0);

	/* The warning switches (the file is C90, which allows an implicit declaration): -Wall warns and compiles, -Werror turns the warning into a failure with no object, -w silences it. */
	write_file_in_run("w.c", "int w(void)\n{\n\treturn implicit_function(1);\n}\n");
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c -std=c89 -Wall -o w-warn.o w.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &messages);
	CHECK(strstr((const char *)messages.data, "warning") != NULL);
	zc_buf_free(&messages);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c -std=c89 -Wall -Werror -o w-error.o w.c");
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(path, sizeof(path), "%s/w-error.o", run_directory);
	CHECK_I64(file_exists(path), 0);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c -std=c89 -Wall -w -o w-quiet.o w.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &messages);
	CHECK_U64(messages.length, 0);
	zc_buf_free(&messages);

	/* c89 warns about an extension without being asked; cc does not until -pedantic; -pedantic-errors fails. */
	write_file_in_run("ll.c", "long long ll;\n");
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-c -o ll-cc.o ll.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &messages);
	CHECK_U64(messages.length, 0);
	zc_buf_free(&messages);
	tool_command(command, run_directory, host_bin, "c89", sysroot, "-c -o ll-c89.o ll.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &messages);
	CHECK(strstr((const char *)messages.data, "long long") != NULL);
	zc_buf_free(&messages);
	tool_command(command, run_directory, host_bin, "c89", sysroot, "-c -pedantic-errors -o ll-c89e.o ll.c");
	status = run_command(command);
	CHECK_I64(status, 1);

	/* The linker command shows the choices of the link: the start file and the libraries of each kind, the order of the inputs, the run-time directories. */
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-o l1 t.c -lutil");
	CHECK_I64(status, 0);
	CHECK(strncmp(line_buffer, "ld -pie --dynamic-linker /lib/ld.so -z stack-size=0x100000 -o l1 ", 65) == 0);
	CHECK(strstr(line_buffer, "/usr/lib/crt1.o <memory:t.c> ") != NULL);
	snprintf(path, sizeof(path), " -o l1 -L%s/usr/lib -L%s/lib %s/usr/lib/crt1.o ", sysroot, sysroot, sysroot);
	CHECK(strstr(line_buffer, path) != NULL);
	CHECK(strstr(line_buffer, "/usr/lib/libutil.so ") != NULL);
	CHECK(strstr(line_buffer, "libutil.a") == NULL);
	CHECK(strstr(line_buffer, "/usr/lib/libutil.so ") < strstr(line_buffer, "/usr/lib/libc.so"));
	CHECK(strstr(line_buffer, "/usr/lib/libc.so") < strstr(line_buffer, "builtins.a"));
	CHECK(strstr(line_buffer, "/libzedbsd-builtins.a") != NULL || strstr(line_buffer, "/libclang_rt.builtins.a") != NULL);
	CHECK(strstr(line_buffer, "--start-group") == NULL);
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-static -o l2 t.c -lutil");
	CHECK_I64(status, 0);
	CHECK(strncmp(line_buffer, "ld -static -z stack-size=0x100000 -o l2 ", 40) == 0);
	CHECK(strstr(line_buffer, "--dynamic-linker") == NULL);
	CHECK(strstr(line_buffer, "/usr/lib/crt0.o <memory:t.c> ") != NULL);
	CHECK(strstr(line_buffer, "/usr/lib/libutil.a --start-group /") != NULL);
	CHECK(strstr(line_buffer, "libutil.so") == NULL);
	CHECK(strstr(line_buffer, "/libm.a ") != NULL);
	CHECK(strstr(line_buffer, "/libm.a ") < strstr(line_buffer, "/libc.a "));
	CHECK(strstr(line_buffer, "/libc.a ") < strstr(line_buffer, "/libzedbsd-compiler-rt.a "));
	CHECK(strstr(line_buffer, "/libzedbsd-builtins.a --end-group") != NULL || strstr(line_buffer, "/libclang_rt.builtins.a --end-group") != NULL);
	CHECK(strstr(line_buffer, "/libzedbsd-compiler-rt.a ") < strstr(line_buffer, "a --end-group"));
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-L. -L./no-such -o l3 t.c");
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), " -o l3 -L. -L./no-such -L%s/usr/lib ", sysroot);
	CHECK(strstr(line_buffer, path) != NULL);
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-shared -o s2.so t.c");
	CHECK_I64(status, 0);
	CHECK(strncmp(line_buffer, "ld -shared -z stack-size=0x100000 -o s2.so ", 43) == 0);
	CHECK(strstr(line_buffer, " -soname s2.so") != NULL);
	CHECK(strstr(line_buffer, "crt") == NULL);
	CHECK(strstr(line_buffer, "--dynamic-linker") == NULL);
	CHECK(strstr(line_buffer, " <memory:t.c> ") != NULL);
	CHECK(strstr(line_buffer, "/usr/lib/libc.so") != NULL);
	CHECK(strstr(line_buffer, "/usr/lib/libc.so") < strstr(line_buffer, "builtins.a"));
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-shared -Wl,-soname,foo.so -o s1.so t.c");
	CHECK_I64(status, 0);
	CHECK(strstr(line_buffer, " -soname foo.so ") != NULL);
	CHECK(strstr(line_buffer, " -soname s1.so ") == NULL);
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-o l3 -R /opt/lib -R /usr/x t.c");
	CHECK_I64(status, 0);
	CHECK(strstr(line_buffer, " -rpath /opt/lib:/usr/x ") != NULL);
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-static -nostartfiles -nodefaultlibs -s -rdynamic -o l4 t.c");
	CHECK_I64(status, 1);
	CHECK(strstr(line_buffer, "crt") == NULL);
	CHECK(strstr(line_buffer, "libc") == NULL);
	CHECK(strstr(line_buffer, "builtins") == NULL);
	CHECK(strstr(line_buffer, " -s ") != NULL);
	CHECK(strstr(line_buffer, " --export-dynamic ") != NULL);
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-Wl,-z,relro -Wl,-Bsymbolic -Xlinker --no-relax -o l5 t.c");
	CHECK_I64(status, 0);
	CHECK(strstr(line_buffer, " -Bsymbolic ") != NULL);
	CHECK(strstr(line_buffer, " --no-relax ") != NULL);
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-o l6 t.c -Wl,-bogus");
	CHECK_I64(status, 1);
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &messages);
	CHECK(strstr((const char *)messages.data, "unknown linker option `-bogus'") != NULL);
	zc_buf_free(&messages);
	snprintf(path, sizeof(path), "%s/l6", run_directory);
	CHECK_I64(file_exists(path), 0);

	/* -nostdlib leaves out the start file and the libraries. */
	status = link_line(line_buffer, sizeof(line_buffer), host_bin, sysroot, "-nostdlib -o l7 t.c");
	CHECK(strstr(line_buffer, "crt") == NULL);
	CHECK(strstr(line_buffer, "libc") == NULL);

	/* Dependency files: none without -MD or -MMD, none for a source that fails, and a file that cannot be written is an error. */
	snprintf(path, sizeof(path), "%s/t.d", run_directory);
	CHECK_I64(file_exists(path), 0);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-MMD -c bad.c");
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(path, sizeof(path), "%s/bad.d", run_directory);
	CHECK_I64(file_exists(path), 0);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-MD -MF nodir/x.d -c -o depfail.o t.c");
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(path, sizeof(path), "%s/depfail.o", run_directory);
	CHECK_I64(file_exists(path), 0);

	/* SOURCE_DATE_EPOCH reaches the preprocessor: 86400 is the second day of 1970 at midnight. */
	write_file_in_run("d.c", "char *d = __DATE__;\nchar *t = __TIME__;\n");
	snprintf(command, sizeof(command), "cd '%s' && SOURCE_DATE_EPOCH=86400 '%s/cc' --target x86_64 --sysroot '%s' -E d.c > out.txt 2> err.txt", run_directory, host_bin, sysroot);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/out.txt", run_directory);
	read_text(path, &bytes);
	CHECK(strstr((const char *)bytes.data, "char *d = \"Jan  2 1970\";") != NULL);
	CHECK(strstr((const char *)bytes.data, "char *t = \"00:00:00\";") != NULL);
	zc_buf_free(&bytes);

	/* In C89, -pedantic warns about a long long constant in #if, -pedantic-errors fails on it, neither is needed without. */
	write_file_in_run("pe.c", "#if 10000000000LL > 0\n#endif\nint pe;\n");
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-E -std=c89 pe.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-E -std=c89 -pedantic pe.c");
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &messages);
	CHECK(strstr((const char *)messages.data, "warning") != NULL);
	zc_buf_free(&messages);
	tool_command(command, run_directory, host_bin, "cc", sysroot, "-E -std=c89 -pedantic-errors pe.c");
	status = run_command(command);
	CHECK_I64(status, 1);

	/* Every conformance test program builds as a static executable (those with two files link both). */
	snprintf(c90_directory, sizeof(c90_directory), "%s/userland/base/cc/tests/c90", root);
	directory = opendir(c90_directory);
	CHECK(directory != NULL);
	if (directory == NULL)
		return;
	built = 0;
	expected_built = 0;
	make_directory_in_run("c90");
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		length = strlen(entry->d_name);
		if (length < 3 || strcmp(entry->d_name + length - 2, ".c") != 0)
			continue;

		/* The second file of a pair is built with the first. */
		memcpy(stem, entry->d_name, length - 2);
		stem[length - 2] = '\0';
		if (length >= 4 && strcmp(stem + strlen(stem) - 2, "-b") == 0)
			continue;
		expected_built++;
		snprintf(path, sizeof(path), "%s/%s", c90_directory, entry->d_name);
		source_second[0] = '\0';
		if (strlen(stem) >= 2 && strcmp(stem + strlen(stem) - 2, "-a") == 0) {
			stem[strlen(stem) - 2] = '\0';
			snprintf(source_second, sizeof(source_second), " '%s/%s-b.c'", c90_directory, stem);
		}
		snprintf(command, sizeof(command), "cd '%s/c90' && '%s/cc' --target x86_64 --sysroot '%s' -std=c89 -static -isystem '%s/include/libc' -isystem '%s/include' -o '%s' '%s'%s > '%s.log' 2>&1", run_directory, host_bin, sysroot, root, root, stem, path, source_second, stem);
		status = run_command(command);
		if (status != 0)
			printf("  %s does not build (status %d)\n", entry->d_name, status);
		CHECK_I64(status, 0);
		if (status == 0)
			built++;
	}
	closedir(directory);
	CHECK(expected_built >= 50);
	CHECK_U64(built, expected_built);
}

/* Runs a tool (cc, cpp, as or ld) with arguments in the run's directory and checks that it succeeds and what it writes to the standard output. */
static void
check_printed(
	const char *host_bin,
	const char *tool,
	const char *arguments,
	const char *expected)
{
	char command[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	struct zc_buf output;
	int status;

	/* The printing options need neither a sysroot nor an operand that exists. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/%s' %s > out.txt 2> err.txt < /dev/null", run_directory, host_bin, tool, arguments);
	status = run_command(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/out.txt", run_directory);
	read_text(path, &output);
	if (strcmp((const char *)output.data, expected) != 0)
		printf("  %s %s printed `%s'\n", tool, arguments, (const char *)output.data);
	CHECK_STR((const char *)output.data, expected);
	zc_buf_free(&output);
}

/* Checks -dumpmachine, -dumpversion, -dumpfullversion and --version: the first counts, and the command prints it and stops. */
static void
test_print_information(void)
{
	struct session session;
	const char *host_bin;
	char command[PATH_MAX_TEST];
	int status;

	/* The parse records the first of them. */
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-dumpversion -dumpmachine");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.print, CCD_PRINT_VERSION);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-dumpmachine -dumpfullversion");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.print, CCD_PRINT_MACHINE);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "--version -dumpmachine");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.print, CCD_PRINT_IDENTITY);
	session_stop(&session);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, "-dumpversion --version");
	CHECK_I64(status, 0);
	CHECK_I64(session.options.print, CCD_PRINT_VERSION);
	session_stop(&session);

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_print_information: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* The triple of each target, which --target takes back; the operands are not read. */
	check_printed(host_bin, "cc", "--target x86_64 -dumpmachine", "x86_64-unknown-zedbsd\n");
	check_printed(host_bin, "cc", "--target=aarch64-unknown-zedbsd -dumpmachine", "aarch64-unknown-zedbsd\n");
	check_printed(host_bin, "cc", "--target riscv64 -dumpmachine nonexistent.c", "riscv64-unknown-zedbsd\n");
	check_printed(host_bin, "cc", "--target ppc64 -dumpmachine", "powerpc64-unknown-zedbsd\n");
	check_printed(host_bin, "cc", "--target powerpc-unknown-zedbsd -dumpmachine", "powerpc-unknown-zedbsd\n");

	/* The version is the one of the -v line. */
	check_printed(host_bin, "cc", "-dumpversion", "0.1\n");
	check_printed(host_bin, "cc", "-dumpfullversion -c nonexistent.c", "0.1\n");
	check_printed(host_bin, "cc", "--target i386 -dumpversion -dumpmachine", "0.1\n");

	/* --version names the command and the version, then the target; the operands and the sysroot are not read. */
	check_printed(host_bin, "cc", "--target x86_64 --version", "zedBSD cc 0.1\nTarget: x86_64-unknown-zedbsd\n");
	check_printed(host_bin, "cc", "--target aarch64 --version nonexistent.c", "zedBSD cc 0.1\nTarget: aarch64-unknown-zedbsd\n");
	check_printed(host_bin, "cc", "--target x86_64 --version -dumpmachine --sysroot /nonexistent", "zedBSD cc 0.1\nTarget: x86_64-unknown-zedbsd\n");

	/* A usage error on the same line still ends the command with status 2. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --version -bogus > out.txt 2> err.txt", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 2);
}

/* Checks --version and -v of cpp, as and ld, and the linker's words of cc that ask for the same. */
static void
test_tool_versions(void)
{
	struct zc_buf output;
	const char *host_bin;
	char command[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_tool_versions: ZCC_HOST_BIN is not set\n");
		return;
	}

	/* --version names the tool, the version and the target, and reads no input: none of the files exists. */
	check_printed(host_bin, "cpp", "--target=x86_64 --version", "zedBSD cpp 0.1\nTarget: x86_64-unknown-zedbsd\n");
	check_printed(host_bin, "cpp", "--target=riscv64-unknown-zedbsd --version", "zedBSD cpp 0.1\nTarget: riscv64-unknown-zedbsd\n");
	check_printed(host_bin, "cpp", "-target aarch64-unknown-zedbsd --version", "zedBSD cpp 0.1\nTarget: aarch64-unknown-zedbsd\n");
	check_printed(host_bin, "cpp", "-target arm64 nonexistent.c --version", "zedBSD cpp 0.1\nTarget: aarch64-unknown-zedbsd\n");
	check_printed(host_bin, "as", "--target=x86_64 --version", "zedBSD as 0.1\nTarget: x86_64-unknown-zedbsd\n");
	check_printed(host_bin, "as", "--target=ppc64 --version -o version.o nonexistent.s", "zedBSD as 0.1\nTarget: powerpc64-unknown-zedbsd\n");
	CHECK_I64(file_exists_in_run("version.o"), 0);
	check_printed(host_bin, "ld", "--target=x86_64 --version", "zedBSD ld 0.1\nTarget: x86_64-unknown-zedbsd\n");
	check_printed(host_bin, "ld", "-m elf32ppc -o version.out nonexistent.o -lnonexistent --version", "zedBSD ld 0.1\nTarget: powerpc-unknown-zedbsd\n");
	CHECK_I64(file_exists_in_run("version.out"), 0);

	/* A command that links hands the linker's --version to the linker, which needs no input, no sysroot and no library. */
	check_printed(host_bin, "cc", "--target x86_64 -Wl,--version", "zedBSD ld 0.1\nTarget: x86_64-unknown-zedbsd\n");
	check_printed(host_bin, "cc", "--target riscv64 -Xlinker --version nonexistent.c -lnonexistent -o version.out", "zedBSD ld 0.1\nTarget: riscv64-unknown-zedbsd\n");
	CHECK_I64(file_exists_in_run("version.out"), 0);

	/* The command's own --version wins over the linker's, and without a link the linker's word is not used. */
	check_printed(host_bin, "cc", "--target x86_64 -Wl,--version --version", "zedBSD cc 0.1\nTarget: x86_64-unknown-zedbsd\n");
	write_file_in_run("version.c", "int version;\n");
	check_printed(host_bin, "cc", "--target x86_64 --sysroot /s -c -Wl,--version version.c", "");
	CHECK_I64(file_exists_in_run("version.o"), 1);

	/* ld -v writes its line to the standard output and needs no input; a missing input still fails the link. */
	check_printed(host_bin, "ld", "--target=x86_64 -v", "zedBSD ld 0.1 (target x86_64)\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/ld' --target=x86_64 -v nonexistent.o > out.txt 2> err.txt", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 1);
	snprintf(path, sizeof(path), "%s/out.txt", run_directory);
	read_text(path, &output);
	CHECK_STR((const char *)output.data, "zedBSD ld 0.1 (target x86_64)\n");
	zc_buf_free(&output);

	/* cpp -v and as -v write theirs to the standard error, and then do their work. */
	check_printed(host_bin, "cpp", "--target=x86_64 -v -P version.c", "int version;\n");
	snprintf(path, sizeof(path), "%s/err.txt", run_directory);
	read_text(path, &output);
	CHECK(strncmp((const char *)output.data, "zedBSD cpp 0.1 (target x86_64)\n", 31) == 0);
	zc_buf_free(&output);
	write_file_in_run("version.s", "\tnop\n");
	check_printed(host_bin, "as", "--target=x86_64 -v -o verbose.o version.s", "");
	CHECK_I64(file_exists_in_run("verbose.o"), 1);
	read_text(path, &output);
	CHECK_STR((const char *)output.data, "zedBSD as 0.1 (target x86_64)\n");
	zc_buf_free(&output);

	/* An unknown option is a usage error of cpp and as with --version too. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cpp' --version -bogus > out.txt 2> err.txt", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 2);
	snprintf(command, sizeof(command), "cd '%s' && '%s/as' --version -bogus > out.txt 2> err.txt", run_directory, host_bin);
	status = run_command(command);
	CHECK_I64(status, 2);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* The directories the tests that write files use. */
	work_setup();

	/* Runs the tests in the order they are written. */
	test_parse_posix_options();
	test_parse_operand_order();
	test_parse_traditional();
	test_usage_errors();
	test_print_information();
	test_tool_versions();
	test_meaning_options();
	test_visibility_option();
	test_section_options();
	test_frame_limit_option();
	test_optimization_levels();
	test_zcc_options();
	test_cpu_options();
	test_riscv64_compressed_choice();
	test_riscv64_tune_choice();
	test_c89_defaults();
	test_std_c99_c17_accepted();
	test_ansi_refused_by_later_utilities();
	test_sysroot_required();
	test_target_paths();
	test_find_library();
	test_output_names();
	test_dependency_text();
	test_extra_options();
	test_extra_options_preprocessor();
	test_machine_i386();
	test_machine_ppc32();
	test_machine_ppc64();
	test_machine_m68k();
	test_machine_defaults();
	test_machine_features();
	test_atomic_lock_free_macros();
	test_machine_pic_and_link();
	test_machine_end_to_end();
	test_header_end_to_end();
	test_runtime_lowering_end_to_end();
	test_overaligned_slots_end_to_end();
	test_case_range_end_to_end();
	test_zcc_list_end_to_end();
	test_branch_forms_end_to_end();
	test_push_saves_end_to_end();
	test_size_passes_end_to_end();
	test_function_alignment_end_to_end();
	test_aligned_functions_end_to_end();
	test_lowered_typedef_passing_end_to_end();
	test_fixed_address_end_to_end();
	test_fixed_address_link_end_to_end();
	test_section_options_end_to_end();
	test_linked_programs_end_to_end();
	test_frame_limit_targets_end_to_end();
	test_frame_limit_warning_end_to_end();
	test_extra_options_end_to_end();
	test_relocatable_end_to_end();
	test_assembler_words_end_to_end();
	test_warnings_as_errors_end_to_end();
	test_no_werror_end_to_end();
	test_link_words_end_to_end();
	test_static_search_end_to_end();
	test_lto_end_to_end();
	test_newline_eof_end_to_end();
	test_response_files_end_to_end();
	test_named_variadic_end_to_end();
	test_assembler_suffixes();
	test_include_list_end_to_end();
	test_end_to_end();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_driver");

	/* The exit status is the report's. */
	return status;
}
