/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the response files (@file arguments): how the text of a
 * file is split into arguments, the nested files, and the files that are
 * refused.
 *
 * Values referenced: the manual of GCC, "Overall Options", @file (white space
 * separates, quotes surround an argument with white space, a backslash takes
 * any character, an @file in the file is read recursively, and a file that
 * does not exist leaves the argument as it is); the splitting of each text
 * was compared with what gcc -### and clang -### print for it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_args.h"

/* The longest path of a file of the test. */
#define PATH_MAX_TEST	1024

/* The private directory of the run, which is the working directory. */
static char work_directory[PATH_MAX_TEST];

static void enter_directory(void);
static void write_bytes(const char *name, const char *bytes, size_t length);
static void write_text(const char *name, const char *text);
static void check_expansion(int argc, char **argv, const char *expected);
static void check_text(const char *text, const char *expected);
static void check_refused(int argc, char **argv, const char *expected);

/* Makes the private directory of the run under the temporary directory and enters it. */
static void
enter_directory(void)
{
	const char *temporary;
	const char *made;
	size_t length;
	int status;

	/* The name is a new one for each run. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	if (length + 40 >= sizeof(work_directory)) {
		CHECK(0);
		exit(1);
	}
	strcpy(work_directory, temporary);
	strcpy(work_directory + length, "/zcc-test-zc-args-XXXXXX");

	/* Without the directory the files would go to the caller's. */
	made = mkdtemp(work_directory);
	if (made == NULL) {
		CHECK(0);
		exit(1);
	}

	/* The names of the response files are relative to it. */
	status = chdir(work_directory);
	if (status != 0) {
		CHECK(0);
		exit(1);
	}
}

/* Writes a file of length bytes. */
static void
write_bytes(
	const char *name,
	const char *bytes,
	size_t length)
{
	FILE *file;
	size_t written;

	/* Writes the bytes as they are. */
	file = fopen(name, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	written = fwrite(bytes, 1, length, file);
	CHECK_U64(written, length);
	fclose(file);
}

/* Writes a file that holds text. */
static void
write_text(
	const char *name,
	const char *text)
{
	/* The NUL is not a part of the file. */
	write_bytes(name, text, strlen(text));
}

/* Expands a command line and checks the arguments behind the command, each written in brackets. */
static void
check_expansion(
	int argc,
	char **argv,
	const char *expected)
{
	struct zc_args args;
	struct zc_buf joined;
	char error[256];
	int index;
	int status;

	/* The expansion succeeds and keeps the name of the command. */
	strcpy(error, "");
	status = zc_args_expand(&args, argc, argv, error, sizeof(error));
	CHECK_I64(status, 0);
	CHECK_STR(error, "");
	if (status != 0)
		return;
	CHECK_STR(args.values[0], argv[0]);
	CHECK(args.values[args.count] == NULL);

	/* Joins the arguments, so that one comparison shows them all. */
	zc_buf_init(&joined);
	for (index = 1; index < args.count; index++) {
		zc_buf_putc(&joined, '[');
		zc_buf_puts(&joined, args.values[index]);
		zc_buf_putc(&joined, ']');
	}
	zc_buf_putc(&joined, 0);
	CHECK_STR((const char *)joined.data, expected);
	zc_buf_free(&joined);
	zc_args_free(&args);
	CHECK_I64(args.count, 0);
	CHECK(args.values == NULL);
}

/* Checks the arguments of a response file that holds text. */
static void
check_text(
	const char *text,
	const char *expected)
{
	char *argv[3];

	/* The file is the only argument of the command. */
	write_text("text", text);
	argv[0] = "cc";
	argv[1] = "@text";
	argv[2] = NULL;
	check_expansion(2, argv, expected);
}

/* Checks that a command line is refused with a message that has the expected text, and that nothing is left. */
static void
check_refused(
	int argc,
	char **argv,
	const char *expected)
{
	struct zc_args args;
	const char *found;
	char error[256];
	int status;

	/* The message says what is wrong. */
	strcpy(error, "");
	status = zc_args_expand(&args, argc, argv, error, sizeof(error));
	CHECK_I64(status, -1);
	found = strstr(error, expected);
	if (found == NULL)
		printf("  the message is `%s'\n", error);
	CHECK(found != NULL);
	CHECK_I64(args.count, 0);
	CHECK(args.values == NULL);
}

/* Checks how the text of a file is split. */
static void
test_splitting(void)
{
	/* Every kind of white space separates, and any amount of it. */
	check_text("a b", "[a][b]");
	check_text(" \ta\r\n\vb\f c\n\n", "[a][b][c]");
	check_text("", "");
	check_text(" \n", "");

	/* Quotes keep white space, may stand inside an argument, and hold the other kind of quote. */
	check_text("-DA='x y' -DB=\"p q\"", "[-DA=x y][-DB=p q]");
	check_text("-D'E=1 2'3", "[-DE=1 23]");
	check_text("'a\"b' \"c'd\"", "[a\"b][c'd]");
	check_text("'a\nb'", "[a\nb]");

	/* Two quotes with nothing in them are an empty argument. */
	check_text("a '' \"\" b", "[a][][][b]");
	check_text("''", "[]");
	check_text("a''b", "[ab]");

	/* A backslash takes the next character as it is, in both kinds of quotes too. */
	check_text("a\\ b c\\\\d \\'z", "[a b][c\\d]['z]");
	check_text("\"x\\\"y\\ny\" 'a\\'b'", "[x\"yny][a'b]");
	check_text("x\\\ny", "[x\ny]");

	/* A comment is nothing special, and neither is a variable. */
	check_text("a # b $HOME", "[a][#][b][$HOME]");

	/* A quote that is not closed runs to the end, and a backslash at the end is dropped. */
	check_text("a 'b c", "[a][b c]");
	check_text("a\\", "[a]");
}

/* Checks where a response file is read, and what stays as it is written. */
static void
test_arguments(void)
{
	char *argv[6];

	write_text("one", "1 2");
	write_text("@lit", "literal");

	/* The arguments of the file take the place of its name; one after -- and one behind an option are read too. */
	argv[0] = "cc";
	argv[1] = "a";
	argv[2] = "@one";
	argv[3] = "--";
	argv[4] = "@one";
	argv[5] = NULL;
	check_expansion(5, argv, "[a][1][2][--][1][2]");

	/* A file that is not there, and the mark alone, are the arguments themselves. */
	argv[1] = "@missing";
	argv[2] = "@";
	argv[3] = "x@one";
	argv[4] = "";
	check_expansion(5, argv, "[@missing][@][x@one][]");

	/* The mark is one character: the rest is the name. */
	argv[1] = "@@lit";
	check_expansion(2, argv, "[literal]");

	/* The name of the command is not read. */
	argv[0] = "@one";
	argv[1] = "a";
	check_expansion(2, argv, "[a]");
	check_expansion(1, argv, "");
}

/* Checks the files named by files. */
static void
test_nested(void)
{
	/* The names in a file are relative to the working directory: sub/in names in2, not sub/in2. */
	mkdir("sub", 0777);
	write_text("sub/in", "n @in2 m");
	write_text("sub/in2", "wrong");
	write_text("in2", "right");
	check_text("a @sub/in b", "[a][n][right][m][b]");

	/* The mark is read after the quotes and the backslashes are taken away. */
	check_text("'@in2' \\@in2 \"@in\"2", "[right][right][right]");

	/* A nested file that is not there stays too. */
	check_text("a @missing b", "[a][@missing][b]");
}

/* Checks the files that are refused. */
static void
test_refused(void)
{
	static const char with_nul[] = "a\0b";
	struct zc_buf text;
	char *argv[4];
	char name[32];
	unsigned index;

	argv[0] = "cc";
	argv[2] = NULL;

	/* A file that names itself, and two that name each other. */
	write_text("self", "a @self");
	argv[1] = "@self";
	check_refused(2, argv, "more than 2000 response files, the last one `self'");
	write_text("left", "@right @right");
	write_text("right", "@left @left");
	argv[1] = "@left";
	check_refused(2, argv, "more than 2000 response files");

	/* A chain of the most files that are read is right, and one more is not. */
	for (index = 0; index < ZC_ARGS_FILES_MAX; index++) {
		snprintf(name, sizeof(name), "chain%u", index);
		zc_buf_init(&text);
		zc_buf_printf(&text, "@chain%u", index + 1);
		zc_buf_putc(&text, 0);
		write_text(name, (const char *)text.data);
		zc_buf_free(&text);
	}
	argv[1] = "@chain0";
	check_expansion(2, argv, "[@chain2000]");
	write_text("chain2000", "end");
	check_refused(2, argv, "more than 2000 response files, the last one `chain2000'");
	argv[1] = "@chain1";
	check_expansion(2, argv, "[end]");

	/* A directory, and a file with a NUL. */
	mkdir("directory", 0777);
	argv[1] = "@directory";
	check_refused(2, argv, "response file `directory': ");
	write_bytes("binary", with_nul, sizeof(with_nul));
	argv[1] = "@binary";
	check_refused(2, argv, "it has a NUL character");
}

/* Checks long files: one long argument, many arguments, a file without an end, and files that are too long together. */
static void
test_long(void)
{
	struct zc_args args;
	struct zc_buf text;
	char *argv[5];
	char error[256];
	unsigned index;
	int different;
	int status;

	/* One argument that is longer than the first buffer, and a hundred thousand short ones behind it. */
	zc_buf_init(&text);
	for (index = 0; index < 10000; index++)
		zc_buf_putc(&text, 'x');
	for (index = 0; index < 100000; index++)
		zc_buf_printf(&text, " %u", index);
	write_bytes("long", (const char *)text.data, text.length);
	zc_buf_free(&text);

	/* Every one of them arrives, in order. */
	argv[0] = "cc";
	argv[1] = "@long";
	argv[2] = NULL;
	status = zc_args_expand(&args, 2, argv, error, sizeof(error));
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(args.count, 100002);
		CHECK_U64(strlen(args.values[1]), 10000);
		different = strcmp(args.values[2], "0");
		CHECK_I64(different, 0);
		different = strcmp(args.values[100001], "99999");
		CHECK_I64(different, 0);
		zc_args_free(&args);
	}

	/* A device that never ends is stopped at the limit. */
	argv[1] = "@/dev/zero";
	check_refused(2, argv, "the response files hold more than 67108864 bytes");

	/* The limit is that of all the files together: two of 22 MiB are read, and three are not. */
	zc_buf_init(&text);
	for (index = 0; index < 22UL * 1024UL * 1024UL; index++)
		zc_buf_putc(&text, ' ');
	zc_buf_putc(&text, 'z');
	write_bytes("third", (const char *)text.data, text.length);
	zc_buf_free(&text);
	argv[1] = "@third";
	argv[2] = "@third";
	argv[3] = NULL;
	check_expansion(3, argv, "[z][z]");
	argv[3] = "@third";
	argv[4] = NULL;
	check_refused(4, argv, "response file `third': the response files hold more than 67108864 bytes");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* The tests read files of their own directory. */
	enter_directory();
	test_splitting();
	test_arguments();
	test_nested();
	test_refused();
	test_long();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_args");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
