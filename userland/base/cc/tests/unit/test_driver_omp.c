/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the driver's OpenMP options: -fopenmp, -fno-openmp,
 * -Wunknown-pragmas, -Wno-unknown-pragmas, passing them on to the
 * preprocessor, the front end, the module and the link line (-lzomp), and
 * where the outlining pass runs.
 *
 * The driver's functions are tested in process with the OpenMP switch on
 * (CCD_OPENMP_ENABLED defined as 1 before including driver/ccd_run.c); the
 * cc program the runner builds keeps the switch off and is run from outside
 * in case 12. Cases 9 to 12 need the target's sysroot and count as todo
 * without it.
 *
 * The cases, each with its expected values derived from the specification
 * or by hand (never from the compiler's output):
 * 1. "-fopenmp a.c", "-fopenmp -fno-openmp a.c", "-fno-openmp -fopenmp
 *    a.c", none: openmp 1, 0, 1, 0.
 * 2. -Wunknown-pragmas, -Wno-unknown-pragmas, -Wall, -Wall
 *    -Wno-unknown-pragmas, -Wall -Wunknown-pragmas, -Wunknown-pragmas
 *    -Wno-unknown-pragmas, none: warn_unknown_pragmas 1, 0, -1, 0, 1, 0,
 *    -1; the preprocessor's value after open_preprocessor 1, 0, 0, 0, 1, 0,
 *    0 (-Wall alone does not warn).
 * 3. Every utility (cc, c89, c99, c11, c17, c23) accepts "-fopenmp a.c".
 * 4. openmp_in_effect with openmp 1 and 0: 1 and 0.
 * 5. open_preprocessor with and without -fopenmp: pp openmp 1 and 0,
 *    loop_pragmas 0.
 * 6. set_module_options: module openmp equals options openmp.
 * 7. In process, -fopenmp -S of a source with no pragma: succeeds without
 *    reaching the outlining pass, output byte for byte the same as without
 *    -fopenmp.
 * 8. module_has_omp: no function, a function with no region, a function
 *    with one region pushed, no region but omp_runtime_used 1: 0, 0, 1, 1.
 * 9. The ld line with -v and an empty libzomp.so and libzomp.a under -L:
 *    libzomp.so just before libc for dynamic and shared links, libzomp.a
 *    before the static group with -static, none with -nodefaultlibs,
 *    -nostdlib or -fno-openmp after -fopenmp; a -Bstatic of the command line
 *    does not reach it.
 * 10. -fopenmp with a sysroot that has no libzomp: nonzero status, "cannot
 *     find -lzomp", no ld line.
 * 11. -fopenmp -nodefaultlibs and -fopenmp -nostdlib with that sysroot: no
 *     "cannot find -lzomp".
 * 12. The cc program with the switch off: with and without -fopenmp, the
 *     same ld line, the same -E output of _OPENMP and the same -S output
 *     and diagnostics of a function holding "#pragma omp parallel" and "{
 *     }".
 * 13. "", -Wno-pragmas, -Wpragmas, both orders, -Wall -Wextra:
 *     no_warn_pragmas 0, 1, 0, 0, 1, 0, passed to the preprocessor.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"

/*
 * The stages' own functions are tested where they are static, with the
 * OpenMP switch on.
 */
#define CCD_OPENMP_ENABLED 1
#include "driver/ccd_run.c"

/* The longest path or command the tests build. */
#define PATH_MAX_TEST 2048

/* The longest linker line or command line text the tests read or build. */
#define TEXT_MAX_TEST 16384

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

/* The directory made for this run alone (the process number and the time are in its name). */
static char run_directory[PATH_MAX_TEST];

/* The tree's sysroot copied without a libzomp, and the directory with the empty libzomp files; empty until made. */
static char stub_sysroot[PATH_MAX_TEST];
static char zomp_directory[PATH_MAX_TEST];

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

/* Cuts line into words at the spaces, after the program name "cc"; returns the number of words, the program name included. */
static int
split_words(
	char *line,
	char **words)
{
	char *cursor;
	int count;

	/* The program name comes first, then every run of non-space characters. */
	words[0] = (char *)"cc";
	count = 1;
	cursor = line;
	while (*cursor != '\0') {
		if (*cursor == ' ') {
			cursor++;
			continue;
		}
		CHECK(count < WORDS_MAX);
		words[count] = cursor;
		count++;
		while (*cursor != '\0' && *cursor != ' ')
			cursor++;
		if (*cursor == ' ') {
			*cursor = '\0';
			cursor++;
		}
	}
	return count;
}

/* Parses a command line given as words separated by single spaces (the program name is added); 0 or -1. */
static int
session_parse(
	struct session *session,
	const char *line)
{
	size_t length;

	/* Copies the line, and cuts it into words. */
	length = strlen(line);
	CHECK(length < sizeof(session->line));
	memcpy(session->line, line, length + 1);
	session->count = split_words(session->line, session->words);

	/* Parses the words. */
	return ccd_parse_options(&session->options, session->count, session->words, &session->diag);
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

/* Makes the directory of this run under the temporary directory. */
static void
work_setup(void)
{
	const char *temporary;
	char work_directory[PATH_MAX_TEST];
	int status;

	/* A private directory under the temporary directory, made afresh. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	CHECK(strlen(temporary) + 64 < sizeof(work_directory));
	snprintf(work_directory, sizeof(work_directory), "%s/zcc-test-driver-omp-XXXXXX", temporary);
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

/* Writes a file of the run's directory. */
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

/* Copies every regular file of the sysroot's library directory but those of libzomp into the library directory of a new sysroot in the run's directory. */
static void
make_stub_sysroot(
	const char *sysroot)
{
	struct zc_buf bytes;
	DIR *directory;
	struct dirent *entry;
	struct stat information;
	char source[PATH_MAX_TEST];
	char target[PATH_MAX_TEST];
	int error;
	int status;

	/* The sysroot is made of the directories the driver looks in. */
	snprintf(stub_sysroot, sizeof(stub_sysroot), "%s/stub", run_directory);
	make_directory(stub_sysroot);
	snprintf(target, sizeof(target), "%s/usr", stub_sysroot);
	make_directory(target);
	snprintf(target, sizeof(target), "%s/usr/lib", stub_sysroot);
	make_directory(target);

	/* Copies the files, so that a link in the stub sysroot works as in the real one. */
	snprintf(source, sizeof(source), "%s/usr/lib", sysroot);
	directory = opendir(source);
	CHECK(directory != NULL);
	if (directory == NULL)
		return;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strncmp(entry->d_name, "libzomp", 7) == 0)
			continue;
		snprintf(source, sizeof(source), "%s/usr/lib/%s", sysroot, entry->d_name);
		status = stat(source, &information);
		if (status != 0 || S_ISREG(information.st_mode) == 0)
			continue;
		snprintf(target, sizeof(target), "%s/usr/lib/%s", stub_sysroot, entry->d_name);
		zc_buf_init(&bytes);
		error = zc_file_read(source, &bytes);
		CHECK_I64(error, 0);
		error = zc_file_write(target, bytes.data, bytes.length, 0644);
		CHECK_I64(error, 0);
		zc_buf_free(&bytes);
	}
	closedir(directory);
}

/* Makes the directory with an empty libzomp.so and an empty libzomp.a. */
static void
make_zomp_directory(void)
{
	char path[PATH_MAX_TEST];

	/* Empty files are enough: the line of the linker command is shown before the linker reads them. */
	snprintf(zomp_directory, sizeof(zomp_directory), "%s/zomp", run_directory);
	make_directory(zomp_directory);
	snprintf(path, sizeof(path), "%s/libzomp.so", zomp_directory);
	write_file(path, "");
	snprintf(path, sizeof(path), "%s/libzomp.a", zomp_directory);
	write_file(path, "");
}

/* Runs the driver in this process (as the cc utility) with the words of line and the standard error in the file log_path; returns its status. */
static int
run_in_process(
	const char *line,
	const char *log_path)
{
	char text[TEXT_MAX_TEST];
	char *words[WORDS_MAX];
	int count;
	int saved;
	int log_fd;
	int status;
	size_t length;

	/* The words are cut as the session does. */
	length = strlen(line);
	CHECK(length < sizeof(text));
	memcpy(text, line, length + 1);
	count = split_words(text, words);

	/* The standard error goes to the file while the driver runs. */
	fflush(stderr);
	saved = dup(2);
	CHECK(saved >= 0);
	log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	CHECK(log_fd >= 0);
	dup2(log_fd, 2);
	close(log_fd);
	status = ccd_main(count, words, CCD_UTILITY_CC);
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	return status;
}

/* Copies the line that starts with "ld " (after a newline) of text into line; "" when there is none. */
static void
take_linker_line(
	const char *text,
	char *line,
	size_t size)
{
	const char *start;
	const char *end;
	size_t length;

	/* The line ends at the newline. */
	line[0] = '\0';
	start = strstr(text, "\nld ");
	if (start == NULL)
		return;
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

/* Runs "cc --target x86_64 --sysroot <sysroot> -v arguments" in this process; returns the status, the whole standard error in messages (to be freed) and the linker line in line. */
static int
run_verbose(
	const char *sysroot,
	const char *arguments,
	struct zc_buf *messages,
	char *line,
	size_t size)
{
	char command[TEXT_MAX_TEST];
	char log_path[PATH_MAX_TEST];
	int status;

	/* The target and the sysroot come first. */
	CHECK(strlen(sysroot) + strlen(arguments) + 64 < sizeof(command));
	snprintf(command, sizeof(command), "--target x86_64 --sysroot %s -v %s", sysroot, arguments);
	snprintf(log_path, sizeof(log_path), "%s/log.txt", run_directory);
	status = run_in_process(command, log_path);

	/* The messages and the line of the linker command. */
	read_text(log_path, messages);
	take_linker_line((const char *)messages->data, line, size);
	return status;
}

/* Runs the cc program of the host build (the OpenMP switch off) with arguments in the run's directory, the standard output and error in files named for tag; returns its status. */
static int
run_host_cc(
	const char *host_bin,
	const char *sysroot,
	const char *tag,
	const char *arguments)
{
	char command[TEXT_MAX_TEST];

	/* The program is run from outside, in the run's directory. */
	CHECK(strlen(run_directory) + strlen(host_bin) + strlen(sysroot) + strlen(arguments) + 200 < sizeof(command));
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' %s > out-%s.txt 2> err-%s.txt", run_directory, host_bin, sysroot, arguments, tag, tag);
	return run_command(command);
}

/* Reads the file name of the run's directory into text. */
static void
read_in_run(
	const char *name,
	struct zc_buf *text)
{
	char path[PATH_MAX_TEST];

	/* The run's directory and the name. */
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	read_text(path, text);
}

/* Checks that two files of the run's directory are the same bytes. */
static void
expect_same_files(
	const char *first,
	const char *second)
{
	struct zc_buf one;
	struct zc_buf two;
	int same;

	/* The lengths and the bytes. */
	read_in_run(first, &one);
	read_in_run(second, &two);
	same = 0;
	if (one.length == two.length && memcmp(one.data, two.data, one.length) == 0)
		same = 1;
	if (same == 0)
		printf("  %s and %s differ\n", first, second);
	CHECK_I64(same, 1);
	zc_buf_free(&one);
	zc_buf_free(&two);
}

/* The no_warn_pragmas that open_with's preprocessor was told. */
static int passed_no_warn_pragmas;

/* Parses and finishes a command line (the target and a sysroot are given before it), opens the preprocessor over an empty source and returns what it was told in pp_options; the options and the log are freed. */
static void
open_with(
	const char *line,
	int *openmp,
	int *warn_unknown_pragmas,
	int *loop_pragmas)
{
	struct session session;
	struct ccd_target_paths paths;
	struct pp_options pp_options;
	struct pp_state *pp;
	char text[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	int status;

	/* The command line, with a target and a sysroot that need not exist. */
	snprintf(text, sizeof(text), "--target x86_64 --sysroot /s %s a.c", line);
	session_start(&session, CCD_UTILITY_CC);
	status = session_parse(&session, text);
	CHECK_I64(status, 0);
	status = ccd_finish_options(&session.options, &session.diag);
	CHECK_I64(status, 0);

	/* An empty source of the run's directory. */
	write_file_in_run("empty.c", "");
	snprintf(path, sizeof(path), "%s/empty.c", run_directory);
	ccd_target_paths(&session.options, &paths);
	pp = open_preprocessor(&session.options, &paths, path, CCD_LANG_C, &pp_options, &session.diag);
	CHECK(pp != NULL);

	/* What the preprocessor was told. */
	*openmp = pp_options.openmp;
	*warn_unknown_pragmas = pp_options.warn_unknown_pragmas;
	*loop_pragmas = pp_options.loop_pragmas;
	passed_no_warn_pragmas = pp_options.no_warn_pragmas;
	if (pp != NULL) {
		pp_close(pp);
		pp_options_free(&pp_options);
	}
	session_stop(&session);
}

/* Case 1: -fopenmp and -fno-openmp, the last one winning. */
static void
test_openmp_option(void)
{
	static const char *const lines[] = {
		"-fopenmp a.c", "-fopenmp -fno-openmp a.c", "-fno-openmp -fopenmp a.c", "a.c"
	};
	static const int expected[] = { 1, 0, 1, 0 };
	struct session session;
	size_t index;
	int status;

	/* Expected: the option is 1 after the last of the two was -fopenmp, else 0 (the options' own rule: the later of -fopenmp and -fno-openmp wins). */
	for (index = 0; index < ZC_COUNTOF(lines); index++) {
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, lines[index]);
		CHECK_I64(status, 0);
		CHECK_I64(session.options.openmp, expected[index]);
		session_stop(&session);
	}
}

/* Case 2: the warning for unknown pragmas is asked for only by -Wunknown-pragmas. */
static void
test_unknown_pragma_option(void)
{
	static const char *const lines[] = {
		"-Wunknown-pragmas", "-Wno-unknown-pragmas", "-Wall", "-Wall -Wno-unknown-pragmas",
		"-Wall -Wunknown-pragmas", "-Wunknown-pragmas -Wno-unknown-pragmas", ""
	};
	static const int parsed[] = { 1, 0, -1, 0, 1, 0, -1 };
	static const int passed[] = { 1, 0, 0, 0, 1, 0, 0 };
	struct session session;
	size_t index;
	int openmp;
	int warn;
	int loop;
	int status;

	/* Expected: -1 for neither option; the preprocessor warns only after -Wunknown-pragmas (-Wall does not imply it, so a -Werror build is not broken by it). */
	for (index = 0; index < ZC_COUNTOF(lines); index++) {
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, lines[index]);
		CHECK_I64(status, 0);
		CHECK_I64(session.options.warn_unknown_pragmas, parsed[index]);
		session_stop(&session);
		open_with(lines[index], &openmp, &warn, &loop);
		CHECK_I64(warn, passed[index]);
	}
}

/* Case 13: #pragma pack is warned about unless the last of -Wpragmas and -Wno-pragmas says not. */
static void
test_pragmas_option(void)
{
	static const char *const lines[] = {
		"", "-Wno-pragmas", "-Wpragmas", "-Wno-pragmas -Wpragmas", "-Wpragmas -Wno-pragmas", "-Wall -Wextra"
	};
	static const int expected[] = { 0, 1, 0, 0, 1, 0 };
	struct session session;
	size_t index;
	int openmp;
	int warn;
	int loop;
	int status;

	/* Expected: the warning is on by default; only a last -Wno-pragmas turns it off, and the preprocessor is told. */
	for (index = 0; index < ZC_COUNTOF(lines); index++) {
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, lines[index]);
		CHECK_I64(status, 0);
		CHECK_I64(session.options.no_warn_pragmas, expected[index]);
		session_stop(&session);
		open_with(lines[index], &openmp, &warn, &loop);
		CHECK_I64(passed_no_warn_pragmas, expected[index]);
	}
}

/* Case 3: every utility takes -fopenmp as it took every -f option. */
static void
test_utilities(void)
{
	static const enum ccd_utility utilities[] = {
		CCD_UTILITY_CC, CCD_UTILITY_C89, CCD_UTILITY_C99, CCD_UTILITY_C11, CCD_UTILITY_C17, CCD_UTILITY_C23
	};
	size_t index;

	/* The accepted-and-ignored families took every -f and -W word, so the new spellings must still not be a usage error. */
	for (index = 0; index < ZC_COUNTOF(utilities); index++)
		expect_accepted(utilities[index], "--sysroot=/s --target x86_64 -fopenmp a.c");
}

/* Case 4: openmp_in_effect follows the option while the switch is on. */
static void
test_in_effect(void)
{
	struct session session;

	/* The switch of this test is on: the answer is the option itself. */
	session_start(&session, CCD_UTILITY_CC);
	session.options.openmp = 1;
	CHECK_I64(openmp_in_effect(&session.options), 1);
	session.options.openmp = 0;
	CHECK_I64(openmp_in_effect(&session.options), 0);
	session_stop(&session);
}

/* Case 5: the preprocessor is told -fopenmp and not the loop pragmas. */
static void
test_open_preprocessor(void)
{
	int openmp;
	int warn;
	int loop;

	/* With and without -fopenmp. */
	open_with("-fopenmp", &openmp, &warn, &loop);
	CHECK_I64(openmp, 1);
	CHECK_I64(loop, 0);
	open_with("", &openmp, &warn, &loop);
	CHECK_I64(openmp, 0);
	CHECK_I64(loop, 0);
	open_with("-fopenmp -fno-openmp", &openmp, &warn, &loop);
	CHECK_I64(openmp, 0);
}

/* Case 6: the module takes -fopenmp from the options. */
static void
test_module_options(void)
{
	static const char *const lines[] = { "-fopenmp", "", "-fopenmp -fno-openmp", "-fno-openmp -fopenmp" };
	static const int expected[] = { 1, 0, 0, 1 };
	struct session session;
	struct ir_module module;
	char text[PATH_MAX_TEST];
	size_t index;
	int status;

	/* Expected: the module's flag equals the option's. */
	for (index = 0; index < ZC_COUNTOF(lines); index++) {
		snprintf(text, sizeof(text), "--target x86_64 --sysroot /s %s a.c", lines[index]);
		session_start(&session, CCD_UTILITY_CC);
		status = session_parse(&session, text);
		CHECK_I64(status, 0);
		status = ccd_finish_options(&session.options, &session.diag);
		CHECK_I64(status, 0);
		ir_module_init(&module, session.options.target, &session.diag);
		set_module_options(&session.options, &module);
		CHECK_I64(module.openmp, expected[index]);
		CHECK_I64(module.openmp, session.options.openmp);
		ir_module_free(&module);
		session_stop(&session);
	}
}

/* Case 7: -fopenmp -S of a source with no pragma does not reach the outlining pass and makes the same assembly. */
static void
test_compile_without_pragma(void)
{
	char arguments[TEXT_MAX_TEST];
	char line[TEXT_MAX_TEST];
	struct zc_buf messages;
	int status;

	/* A function with no pragma; the sysroot is not read by -S of a source with no #include. */
	write_file_in_run("m.c", "int main(void)\n{\n\treturn 0;\n}\n");
	snprintf(arguments, sizeof(arguments), "-fopenmp -S -o %s/m-omp.s %s/m.c", run_directory, run_directory);
	status = run_verbose(run_directory, arguments, &messages, line, sizeof(line));
	CHECK_I64(status, 0);
	zc_buf_free(&messages);
	snprintf(arguments, sizeof(arguments), "-S -o %s/m-plain.s %s/m.c", run_directory, run_directory);
	status = run_verbose(run_directory, arguments, &messages, line, sizeof(line));
	CHECK_I64(status, 0);
	zc_buf_free(&messages);
	expect_same_files("m-omp.s", "m-plain.s");
}

/* Case 8: module_has_omp. */
static void
test_module_has_omp(void)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_func *func;
	struct ir_omp_region *region;
	uint32_t symbol;

	/* No function: nothing to outline. */
	zc_diag_init(&diag, "cc", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	CHECK_I64(module_has_omp(&module), 0);

	/* A function with no region. */
	symbol = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_VOID, NULL, 0);
	CHECK(func != NULL);
	CHECK_I64(module_has_omp(&module), 0);

	/* A function with one region pushed. */
	region = zc_vec_push(&func->omp_regions);
	memset(region, 0, sizeof(*region));
	zc_vec_init(&region->copies, sizeof(struct ir_omp_copy));
	CHECK_I64(module_has_omp(&module), 1);
	ir_module_free(&module);

	/* No region, but a call of the runtime was emitted. */
	ir_module_init(&module, &zc_target_x86_64, &diag);
	symbol = ir_symbol_get(&module, "g", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_VOID, NULL, 0);
	CHECK(func != NULL);
	module.omp_runtime_used = 1;
	CHECK_I64(module_has_omp(&module), 1);
	ir_module_free(&module);
}

/* Builds the expected linker line from the line of the same link without -fopenmp: libzomp (library, with its suffix) put just before the marker. */
static void
expect_zomp_inserted(
	const char *plain,
	const char *with_openmp,
	const char *marker,
	const char *library)
{
	char expected[TEXT_MAX_TEST];
	const char *position;
	size_t before;
	int written;

	/* The marker is where the default libraries start: the C library, or the static group. */
	position = strstr(plain, marker);
	CHECK(position != NULL);
	if (position == NULL)
		return;
	before = (size_t)(position - plain);
	written = snprintf(expected, sizeof(expected), "%.*s%s/%s %s", (int)before, plain, zomp_directory, library, position);
	CHECK(written > 0 && (size_t)written < sizeof(expected));
	if (strcmp(expected, with_openmp) != 0)
		printf("  expected `%s'\n  got      `%s'\n", expected, with_openmp);
	CHECK_STR(with_openmp, expected);
}

/* Runs a link in this process with common_words and arguments, with and without openmp_words (the -fopenmp words) in front; with_openmp gets the first line and plain the second. */
static void
link_pair(
	const char *openmp_words,
	const char *common_words,
	const char *arguments,
	char *with_openmp,
	char *plain,
	size_t size)
{
	char command[TEXT_MAX_TEST];
	struct zc_buf messages;

	/* The same library directory, input and output; only the words in front differ. */
	snprintf(command, sizeof(command), "%s %s -L %s %s", openmp_words, common_words, zomp_directory, arguments);
	run_verbose(stub_sysroot, command, &messages, with_openmp, size);
	zc_buf_free(&messages);
	snprintf(command, sizeof(command), "%s -L %s %s", common_words, zomp_directory, arguments);
	run_verbose(stub_sysroot, command, &messages, plain, size);
	zc_buf_free(&messages);
}

/* Case 9: where -lzomp goes on the linker line. */
static void
test_link_lines(void)
{
	char with_openmp[TEXT_MAX_TEST];
	char plain[TEXT_MAX_TEST];
	char arguments[PATH_MAX_TEST];
	char marker[PATH_MAX_TEST];

	/* The object comes from the host's own tool in the run's directory (the link line does not depend on its contents). */
	snprintf(marker, sizeof(marker), "%s/usr/lib/libc.so", stub_sysroot);

	/* Dynamic: libzomp.so just before the shared C library. */
	snprintf(arguments, sizeof(arguments), "-o %s/l1 %s/a.o -lm", run_directory, run_directory);
	link_pair("-fopenmp", "", arguments, with_openmp, plain, sizeof(with_openmp));
	CHECK(plain[0] != '\0');
	CHECK(strstr(plain, "libzomp") == NULL);
	expect_zomp_inserted(plain, with_openmp, marker, "libzomp.so");

	/* Static: libzomp.a after the operands and before the group of the static libraries. */
	snprintf(arguments, sizeof(arguments), "-o %s/l2 %s/a.o", run_directory, run_directory);
	link_pair("-fopenmp", "-static", arguments, with_openmp, plain, sizeof(with_openmp));
	CHECK(plain[0] != '\0');
	CHECK(strstr(plain, "libzomp") == NULL);
	expect_zomp_inserted(plain, with_openmp, "--start-group", "libzomp.a");

	/* A shared object: libzomp.so before the C library. */
	snprintf(arguments, sizeof(arguments), "-o %s/x.so %s/a.o", run_directory, run_directory);
	link_pair("-fopenmp", "-shared", arguments, with_openmp, plain, sizeof(with_openmp));
	CHECK(plain[0] != '\0');
	expect_zomp_inserted(plain, with_openmp, marker, "libzomp.so");

	/* A -Bstatic that lasts to the end of the command is taken back before the runtime, which stays a shared object. */
	snprintf(arguments, sizeof(arguments), "-o %s/l4 %s/a.o -Wl,-Bstatic", run_directory, run_directory);
	link_pair("-fopenmp", "", arguments, with_openmp, plain, sizeof(with_openmp));
	CHECK(strstr(plain, " -Bstatic -Bdynamic ") != NULL);
	expect_zomp_inserted(plain, with_openmp, marker, "libzomp.so");

	/* Nothing is added with -nodefaultlibs, -nostdlib or a later -fno-openmp: the line is the line of the link without -fopenmp. */
	snprintf(arguments, sizeof(arguments), "-o %s/l3 %s/a.o", run_directory, run_directory);
	link_pair("-fopenmp", "-nodefaultlibs", arguments, with_openmp, plain, sizeof(with_openmp));
	CHECK(plain[0] != '\0');
	CHECK(strstr(with_openmp, "libzomp") == NULL);
	CHECK(strstr(plain, "libzomp") == NULL);
	link_pair("-fopenmp", "-nostdlib", arguments, with_openmp, plain, sizeof(with_openmp));
	CHECK(with_openmp[0] != '\0');
	CHECK(strstr(with_openmp, "libzomp") == NULL);
	link_pair("-fopenmp -fno-openmp", "", arguments, with_openmp, plain, sizeof(with_openmp));
	CHECK(plain[0] != '\0');
	CHECK_STR(with_openmp, plain);
}

/* Case 10 and 11: no libzomp in the sysroot or the -L directories. */
static void
test_missing_library(void)
{
	char arguments[PATH_MAX_TEST];
	char line[TEXT_MAX_TEST];
	struct zc_buf messages;
	int status;

	/* -fopenmp alone: the library is needed and cannot be found, so nothing is linked. */
	snprintf(arguments, sizeof(arguments), "-fopenmp -o %s/m1 %s/a.o", run_directory, run_directory);
	status = run_verbose(stub_sysroot, arguments, &messages, line, sizeof(line));
	CHECK(status != 0);
	CHECK(strstr((const char *)messages.data, "cannot find -lzomp") != NULL);
	CHECK_I64(line[0], 0);
	zc_buf_free(&messages);

	/* -nodefaultlibs and -nostdlib leave the libraries to the command line: no complaint. */
	snprintf(arguments, sizeof(arguments), "-fopenmp -nodefaultlibs -o %s/m2 %s/a.o", run_directory, run_directory);
	run_verbose(stub_sysroot, arguments, &messages, line, sizeof(line));
	CHECK(strstr((const char *)messages.data, "cannot find -lzomp") == NULL);
	zc_buf_free(&messages);
	snprintf(arguments, sizeof(arguments), "-fopenmp -nostdlib -o %s/m3 %s/a.o", run_directory, run_directory);
	run_verbose(stub_sysroot, arguments, &messages, line, sizeof(line));
	CHECK(strstr((const char *)messages.data, "cannot find -lzomp") == NULL);
	zc_buf_free(&messages);
}

/* Case 12: the cc program of the host build, with the switch off, does as it did before with -fopenmp. */
static void
test_switch_off(
	const char *host_bin)
{
	char arguments[PATH_MAX_TEST];
	char line_openmp[TEXT_MAX_TEST];
	char line_plain[TEXT_MAX_TEST];
	struct zc_buf text;
	int status_openmp;
	int status_plain;
	int found;

	/* The same link line and status, with no libzomp. */
	snprintf(arguments, sizeof(arguments), "-fopenmp -v -o %s/s1 -L %s %s/a.o", run_directory, zomp_directory, run_directory);
	status_openmp = run_host_cc(host_bin, stub_sysroot, "l1", arguments);
	read_in_run("err-l1.txt", &text);
	take_linker_line((const char *)text.data, line_openmp, sizeof(line_openmp));
	zc_buf_free(&text);
	snprintf(arguments, sizeof(arguments), "-v -o %s/s1 -L %s %s/a.o", run_directory, zomp_directory, run_directory);
	status_plain = run_host_cc(host_bin, stub_sysroot, "l2", arguments);
	read_in_run("err-l2.txt", &text);
	take_linker_line((const char *)text.data, line_plain, sizeof(line_plain));
	zc_buf_free(&text);
	CHECK_I64(status_openmp, 0);
	CHECK_I64(status_plain, 0);
	CHECK(line_plain[0] != '\0');
	CHECK(strstr(line_openmp, "libzomp") == NULL);
	CHECK_STR(line_openmp, line_plain);

	/* -E: _OPENMP stays as written, in both. */
	write_file_in_run("omp.c", "_OPENMP\n");
	snprintf(arguments, sizeof(arguments), "-fopenmp -E %s/omp.c", run_directory);
	status_openmp = run_host_cc(host_bin, stub_sysroot, "e1", arguments);
	snprintf(arguments, sizeof(arguments), "-E %s/omp.c", run_directory);
	status_plain = run_host_cc(host_bin, stub_sysroot, "e2", arguments);
	CHECK_I64(status_openmp, 0);
	CHECK_I64(status_plain, 0);
	expect_same_files("out-e1.txt", "out-e2.txt");
	expect_same_files("err-e1.txt", "err-e2.txt");
	read_in_run("out-e1.txt", &text);
	found = 0;
	if (strstr((const char *)text.data, "_OPENMP") != NULL && strstr((const char *)text.data, "200505") == NULL)
		found = 1;
	CHECK_I64(found, 1);
	zc_buf_free(&text);

	/* -S: a function holding a pragma and a block; the pragma is dropped as before, with no warning. */
	write_file_in_run("pr.c", "void f(void)\n{\n#pragma omp parallel\n\t{\n\t}\n}\n");
	snprintf(arguments, sizeof(arguments), "-fopenmp -S -o %s/pr1.s %s/pr.c", run_directory, run_directory);
	status_openmp = run_host_cc(host_bin, stub_sysroot, "s1", arguments);
	snprintf(arguments, sizeof(arguments), "-S -o %s/pr2.s %s/pr.c", run_directory, run_directory);
	status_plain = run_host_cc(host_bin, stub_sysroot, "s2", arguments);
	CHECK_I64(status_openmp, 0);
	CHECK_I64(status_plain, 0);
	expect_same_files("pr1.s", "pr2.s");
	expect_same_files("err-s1.txt", "err-s2.txt");
	read_in_run("err-s1.txt", &text);
	CHECK_U64(text.length, 0);
	zc_buf_free(&text);
}

/* Cases 9 to 12 need the host build's cc and the target's sysroot. */
static void
test_with_sysroot(void)
{
	char root[PATH_MAX_TEST];
	char sysroot[PATH_MAX_TEST];
	char command[TEXT_MAX_TEST];
	const char *host_bin;
	int found;
	int status;

	/* Without the tools or the target's files there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_with_sysroot: ZCC_HOST_BIN is not set\n");
		return;
	}
	found = tree_root(root, sizeof(root));
	if (found != 0)
		found = find_sysroot(root, sysroot, sizeof(sysroot));
	if (found == 0) {
		printf("SKIP test_with_sysroot: no sysroot (set ZCC_SYSROOT to its usr/lib)\n");
		return;
	}

	/* The sysroot without libzomp, the directory with the empty libraries, and an object made by the host's cc. */
	make_stub_sysroot(sysroot);
	make_zomp_directory();
	write_file_in_run("a.c", "int main(void)\n{\n\treturn 0;\n}\n");
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -c a.c > obj-out.txt 2> obj-err.txt", run_directory, host_bin, stub_sysroot);
	status = run_command(command);
	CHECK_I64(status, 0);

	/* The cases that use them. */
	test_link_lines();
	test_missing_library();
	test_switch_off(host_bin);
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* The directory of the run. */
	work_setup();

	/* The options, and what the stages are told. */
	test_openmp_option();
	test_unknown_pragma_option();
	test_pragmas_option();
	test_utilities();
	test_in_effect();
	test_open_preprocessor();
	test_module_options();
	test_compile_without_pragma();
	test_module_has_omp();

	/* The link and the program of the host build. */
	test_with_sysroot();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_driver_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
