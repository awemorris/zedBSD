/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the text output and the cpp program.
 *
 * Every expected text is written out by hand from the rules of the
 * output: a source line starts an output line, a short gap of source
 * lines is kept by blank lines (at most eight) and a longer one by a line
 * marker, a header entered or left has a marker with the flag 1 or 2, and
 * two tokens written together are kept apart when their joined text would
 * read back as other tokens (C90 6.1, maximal munch).  The texts run
 * through pp_open_memory and pp_write_text; the headers are small files
 * under a directory of the temporary directory with a fixed name and fixed
 * contents, so that two runs at once write the same bytes.  The cpp
 * program is run as the host executable that run-host.sh builds, found
 * through the environment variable ZCC_HOST_BIN.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/*
 * The longest output a test reads back, the longest path and command it
 * builds, and the most tokens one run of pp_next may return before the
 * test judges that the run does not end.
 */
#define OUTPUT_MAX	8192
#define PATH_MAX_TEST	512
#define COMMAND_MAX	2048
#define RUN_GUARD	20000

/*
 * What one text is run with: its name and text, the -D and -U options
 * (as "-Dname=value" and "-Uname" texts), a directory to search for
 * headers, and the switches of pp_write_text.
 */
struct text_case {
	const char *name;
	const char *source;
	const char *const *options;
	unsigned option_count;
	const char *include_dir;
	int assembler;
	int line_markers;
};

/*
 * The directory the tests write their headers and inputs under, as a path
 * (the system's temporary directory and a fixed name), set up once by main.
 */
static char tree_root[PATH_MAX_TEST];

static void case_init(struct text_case *test, const char *source);
static int run_case(const struct text_case *test, char *result, size_t size, unsigned long *errors);
static void expect_output(const struct text_case *test, const char *expected);
static void tree_path(char *out, size_t size, const char *relative);
static void tree_write(const char *relative, const char *contents);
static void tree_setup(void);
static int run_cpp(const char *arguments);
static int run_cpp_environment(const char *environment, const char *arguments);
static void read_text_file(const char *relative, char *result, size_t size);
static void check_blank_gap(unsigned gap);
static void check_program_basics(void);
static void check_program_options(void);
static void check_program_assembler(void);
static void check_program_errors(void);

/*
 * Fills a case with the defaults: text named main.c, no options, no
 * header directory, C text, line markers on.
 */
static void
case_init(
	struct text_case *test,
	const char *source)
{
	/* Names the text and leaves every switch at its usual setting. */
	memset(test, 0, sizeof(*test));
	test->name = "main.c";
	test->source = source;
	test->line_markers = 1;
}

/*
 * Runs a text through pp_open_memory and pp_write_text.
 *
 * The output goes to result (NUL-terminated, at most size bytes) and the
 * number of errors to *errors.  Returns what pp_write_text returned, or -2
 * when the run could not be opened.
 */
static int
run_case(
	const struct text_case *test,
	char *result,
	size_t size,
	unsigned long *errors)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_define *define;
	const char **directory;
	struct pp_state *pp;
	struct zc_buf out;
	FILE *stream;
	char *text;
	size_t length;
	unsigned index;
	int status;

	/* Starts from options with no target and no standard header directory. */
	pp_options_init(&options, NULL);
	options.standard_dir = NULL;
	options.assembler = test->assembler;

	/* Turns each "-D" or "-U" text into the option that the run applies. */
	for (index = 0; index < test->option_count; index++) {
		define = zc_vec_push(&options.defines);
		define->undefine = 0;
		if (test->options[index][1] == 'U')
			define->undefine = 1;
		define->text = test->options[index] + 2;
	}

	/* Adds the header directory the text may include from. */
	if (test->include_dir != NULL) {
		directory = zc_vec_push(&options.include_dirs);
		*directory = test->include_dir;
	}

	/* Sends the diagnostics to a scratch stream. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);

	/* Opens the text, ended by a new-line, as a file. */
	length = strlen(test->source);
	text = zc_xmalloc(length + 2);
	memcpy(text, test->source, length);
	if (length == 0 || text[length - 1] != '\n') {
		text[length] = '\n';
		length++;
	}
	text[length] = '\0';
	pp = pp_open_memory(&options, test->name, text, length, &diag);
	free(text);
	CHECK(pp != NULL);

	/* Writes the output, copies it out, and releases everything. */
	status = -2;
	result[0] = '\0';
	if (pp != NULL) {
		zc_buf_init(&out);
		status = pp_write_text(pp, test->line_markers, &out);
		CHECK(out.length < size);
		if (out.length < size) {
			if (out.length > 0)
				memcpy(result, out.data, out.length);
			result[out.length] = '\0';
		}
		zc_buf_free(&out);
		pp_close(pp);
	}

	*errors = diag.error_count;
	pp_options_free(&options);
	if (stream != NULL)
		fclose(stream);

	/* Reports how pp_write_text ended. */
	return status;
}

/*
 * Runs a case and checks that the run ended well, without errors, and wrote exactly the expected text.
 */
static void
expect_output(
	const struct text_case *test,
	const char *expected)
{
	char result[OUTPUT_MAX];
	unsigned long errors;
	int status;

	/* Runs the text. */
	status = run_case(test, result, sizeof(result), &errors);

	/* The run ended at the end of the text, with no diagnostics, and the output is the hand-written one. */
	CHECK_I64(status, 0);
	CHECK_U64(errors, 0);
	CHECK_STR(result, expected);
}

/*
 * Makes the path of a file of the tree under the temporary directory.
 */
static void
tree_path(
	char *out,
	size_t size,
	const char *relative)
{
	size_t length;

	/* The root, a slash and the relative name must fit. */
	length = strlen(tree_root) + 1 + strlen(relative) + 1;
	CHECK(length <= size);
	if (length > size) {
		out[0] = '\0';
		return;
	}

	sprintf(out, "%s/%s", tree_root, relative);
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
 * Makes the tree of headers and inputs the tests use, under the temporary directory.
 */
static void
tree_setup(void)
{
	const char *temporary;
	size_t length;
	int status;

	/* The root is a fixed name in the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	CHECK(length + 40 < sizeof(tree_root));
	strcpy(tree_root, temporary);
	strcpy(tree_root + length, "/zcc-test-pp-out");
	status = mkdir(tree_root, 0777);
	if (status != 0)
		CHECK(errno == EEXIST);

	/* The headers of the line marker tests. */
	tree_write("a.h", "int h;\n");
	tree_write("b.h", "#include \"a.h\"\nint b;\n");
	tree_write("lead.h", "\n\nint lead;\n");

	/* The inputs of the cpp program tests. */
	tree_write("in.c", "int x;\n#define A 5\nA\n");
	tree_write("in_error.c", "#error boom\nint z;\n");
	tree_write("in_define.c", "X __x86_64__ __aarch64__\n");
	tree_write("in_include.c", "#include <a.h>\n");
	tree_write("in_date.c", "__DATE__ __TIME__\n");
	tree_write("in_std.c", "__STDC__\n");
	tree_write("in_asm.S", "# a comment\n.globl start\nmovq %rsp, %r12\n");
	tree_write("in_asm_lower.s", "# a comment\n.globl start\n");
}

/*
 * Runs the cpp program of the host build with the given arguments through the shell.
 *
 * The standard error is discarded.  Returns the exit status, or -1 when the program did not exit normally.
 */
static int
run_cpp(
	const char *arguments)
{
	int status;

	/* Runs it with the environment of the test. */
	status = run_cpp_environment("", arguments);

	/* Reports the exit status of the program. */
	return status;
}

/*
 * Runs the cpp program like run_cpp, with environment (assignments such as "SOURCE_DATE_EPOCH=0", or empty) in front of the command.
 */
static int
run_cpp_environment(
	const char *environment,
	const char *arguments)
{
	char command[COMMAND_MAX];
	const char *binary;
	int status;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return -1;

	/* Builds the command: the program, the arguments run in the tree, the standard error thrown away. */
	CHECK(strlen(binary) + strlen(tree_root) + strlen(environment) + strlen(arguments) + 64 < sizeof(command));
	sprintf(command, "cd '%s' && %s '%s/cpp' %s 2>/dev/null", tree_root, environment, binary, arguments);

	/* Runs it and takes the exit status from the wait status. */
	status = system(command);
	if (status == -1)
		return -1;
	if (!WIFEXITED(status))
		return -1;

	/* Succeeded: the program exited with this status. */
	return WEXITSTATUS(status);
}

/*
 * Reads a file of the tree into result, NUL-terminated; an unreadable file leaves "<unreadable>".
 */
static void
read_text_file(
	const char *relative,
	char *result,
	size_t size)
{
	char path[PATH_MAX_TEST];
	FILE *stream;
	size_t count;

	/* Opens the file by its path in the tree. */
	tree_path(path, sizeof(path), relative);
	stream = fopen(path, "rb");
	if (stream == NULL) {
		strcpy(result, "<unreadable>");
		return;
	}

	/* Reads it whole, leaving room for the NUL. */
	count = fread(result, 1, size - 1, stream);
	result[count] = '\0';
	fclose(stream);
}

/*
 * Checks the markers of the changes of file: a header entered and left, #line, a name that needs escaping, and a header at the very start.
 */
static void
test_line_markers(void)
{
	struct text_case test;
	char expected[OUTPUT_MAX];
	char root_a[PATH_MAX_TEST];
	char root_b[PATH_MAX_TEST];
	char root_lead[PATH_MAX_TEST];

	tree_path(root_a, sizeof(root_a), "a.h");
	tree_path(root_b, sizeof(root_b), "b.h");
	tree_path(root_lead, sizeof(root_lead), "lead.h");

	/* A header entered after a line of the main file, and the main file returned to on line 3. */
	case_init(&test, "int x;\n#include \"a.h\"\nint y;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\nint x;\n# 1 \"%s\" 1\nint h;\n# 3 \"main.c\" 2\nint y;\n", root_a);
	expect_output(&test, expected);

	/* A header that includes another: the output leaves the inner one for the outer (flag 2) and then for the main file. */
	case_init(&test, "#include \"b.h\"\nint z;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1\nint h;\n# 2 \"%s\" 2\nint b;\n# 2 \"main.c\" 2\nint z;\n", root_a, root_b);
	expect_output(&test, expected);

	/* A header whose first line is blank: the marker names the line of its first token. */
	case_init(&test, "int x;\n#include \"lead.h\"\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\nint x;\n# 3 \"%s\" 1\nint lead;\n", root_lead);
	expect_output(&test, expected);

	/* A #line directive changes the name and the number with no flag. */
	case_init(&test, "a\n#line 100 \"x.c\"\nb\n");
	expect_output(&test, "# 1 \"main.c\"\na\n# 100 \"x.c\"\nb\n");

	/* The marker's name has the backslash and the double quote escaped. */
	case_init(&test, "a\n");
	test.name = "d\\x\"y.c";
	expect_output(&test, "# 1 \"d\\\\x\\\"y.c\"\na\n");
}

/*
 * Checks one gap of blank source lines between two tokens, with and without markers.
 *
 * A gap of up to eight blank lines stays blank lines; a larger one becomes
 * a marker naming the line of the second token (with markers off it is
 * simply the next line).
 */
static void
check_blank_gap(
	unsigned gap)
{
	struct text_case test;
	char source[OUTPUT_MAX];
	char expected[OUTPUT_MAX];
	unsigned index;
	size_t used;

	/* Builds "a", the gap of blank lines, and "b". */
	strcpy(source, "a\n");
	used = strlen(source);
	for (index = 0; index < gap; index++) {
		source[used] = '\n';
		used++;
	}
	strcpy(source + used, "b\n");

	/* With markers: blank lines up to eight, a marker beyond. */
	case_init(&test, source);
	strcpy(expected, "# 1 \"main.c\"\na\n");
	used = strlen(expected);
	if (gap <= 8) {
		for (index = 0; index < gap; index++) {
			expected[used] = '\n';
			used++;
		}
		strcpy(expected + used, "b\n");
	} else {
		sprintf(expected + used, "# %u \"main.c\"\nb\n", gap + 2);
	}
	expect_output(&test, expected);

	/* Without markers: the same blank lines up to eight, and no gap beyond. */
	case_init(&test, source);
	test.line_markers = 0;
	strcpy(expected, "a\n");
	used = strlen(expected);
	if (gap <= 8) {
		for (index = 0; index < gap; index++) {
			expected[used] = '\n';
			used++;
		}
	}
	strcpy(expected + used, "b\n");
	expect_output(&test, expected);
}

/*
 * Checks the blank lines kept for short gaps, and the lines a token's own source line starts.
 */
static void
test_blank_lines(void)
{
	struct text_case test;
	static const char *const empty_define[] = { "-DE=" };

	/* The gaps of 0, 1 and 3 blank lines, the largest short gap (8), the smallest long one (9) and a long one (20). */
	check_blank_gap(0);
	check_blank_gap(1);
	check_blank_gap(3);
	check_blank_gap(8);
	check_blank_gap(9);
	check_blank_gap(20);

	/* A macro call that spans two lines: the token after it, on the second line, starts a line of its own. */
	case_init(&test, "#define f(a) [a]\nf(1\n) x\ny\n");
	expect_output(&test, "# 2 \"main.c\"\n[1]\nx\ny\n");

	/* A macro that expands to nothing at the start of a line: the token after it is not joined to the line before. */
	case_init(&test, "a\nE b\n");
	test.options = empty_define;
	test.option_count = 1;
	expect_output(&test, "# 1 \"main.c\"\na\nb\n");

	/* A C line continued by a backslash: the token on the continued line moves to its own line, numbered right. */
	case_init(&test, "int a \\\n= 1;\nint b;\n");
	expect_output(&test, "# 1 \"main.c\"\nint a\n= 1;\nint b;\n");

	/* An empty text writes nothing at all, not even a marker. */
	case_init(&test, "\n\n");
	expect_output(&test, "");
}

/*
 * Checks that tokens which would run together are kept apart, and the rest are not.
 */
static void
test_separator(void)
{
	struct text_case test;
	static const char *const plus[] = { "-Dp=+" };
	static const char *const minus[] = { "-Dm=-" };
	static const char *const empty[] = { "-DE=" };
	static const char *const number[] = { "-DA=1e" };
	static const char *const call[] = { "-DI(x)=x" };
	static const char *const identity[] = { "-DJ(a)=a" };

	/* A + next to a + from a macro would read back as ++. */
	case_init(&test, "p+\n");
	test.options = plus;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "+ +\n");

	/* A - next to a > would read back as ->. */
	case_init(&test, "m>\n");
	test.options = minus;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "- >\n");

	/* Two - tokens left side by side by an empty macro would read back as --. */
	case_init(&test, "-E-\n");
	test.options = empty;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "- -\n");

	/* A / and a * that a macro brings together would start a comment; the text could not be read, so a space goes between. */
	case_init(&test, "/E*b\n");
	test.options = empty;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "/ *b\n");

	/* A pp-number continues with + after e: 1e and + must stay apart. */
	case_init(&test, "A+5\n");
	test.options = number;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "1e +5\n");

	/* Two identifiers (the result of a call and the name after it) must not become one. */
	case_init(&test, "I(a)b\n");
	test.options = call;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "a b\n");

	/* A . and a digit make a pp-number, so they are kept apart; a . before an identifier does not join. */
	case_init(&test, ".J(5) x.J(y)\n");
	test.options = identity;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, ". 5 x.y\n");

	/* Tokens that do not join are left exactly as written: no space is added. */
	case_init(&test, "x=y+1;f(a,b)[2]->c.d\n");
	test.line_markers = 0;
	expect_output(&test, "x=y+1;f(a,b)[2]->c.d\n");

	/* Each run of white space becomes one space, and a line's indentation is dropped. */
	case_init(&test, "   a   +   b  /* c */  d\n");
	test.line_markers = 0;
	expect_output(&test, "a + b d\n");
}

/*
 * Checks that a #pragma line is copied, in its place, and is not a token of pp_next.
 */
static void
test_pragma_passthrough(void)
{
	struct text_case test;
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_token token;
	struct zc_buf joined;
	static const char *const function[] = { "-Df(a)=a" };
	static const char text[] = "#pragma foo bar\nint x;\n";
	FILE *stream;
	unsigned guard;
	int status;

	/* The line stays in the output, in its place, with and without markers. */
	case_init(&test, "#pragma foo bar\nint x;\n");
	expect_output(&test, "# 1 \"main.c\"\n#pragma foo bar\nint x;\n");

	test.line_markers = 0;
	expect_output(&test, "#pragma foo bar\nint x;\n");

	/* A pragma between two tokens of the text keeps its line and the tokens after it start theirs. */
	case_init(&test, "int a;\n#pragma pack(1)\nint b;\n");
	test.line_markers = 0;
	expect_output(&test, "int a;\n#pragma pack(1)\nint b;\n");

	/* A function-like macro name that is not called, followed by a pragma: the order of the text is kept. */
	case_init(&test, "f\n#pragma x\ny\n");
	test.options = function;
	test.option_count = 1;
	expect_output(&test, "# 1 \"main.c\"\nf\n#pragma x\ny\n");

	/* #pragma once is understood by the preprocessor and still copied into the output. */
	case_init(&test, "#pragma once\nint x;\n");
	test.line_markers = 0;
	expect_output(&test, "#pragma once\nint x;\n");

	/* The front end's reader, pp_next, never returns the pragma line: only int, x and the semicolon. */
	pp_options_init(&options, NULL);
	options.standard_dir = NULL;
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	pp = pp_open_memory(&options, "main.c", text, sizeof(text) - 1, &diag);
	CHECK(pp != NULL);
	zc_buf_init(&joined);
	if (pp != NULL) {
		for (guard = 0; guard < RUN_GUARD; guard++) {
			status = pp_next(pp, &token);
			if (status <= 0)
				break;

			if (joined.length > 0)
				zc_buf_putc(&joined, ' ');
			zc_buf_append(&joined, token.spelling, token.length);
		}
		CHECK(guard < RUN_GUARD);
		zc_buf_putc(&joined, '\0');
		CHECK_STR((const char *)joined.data, "int x ;");
		pp_close(pp);
	}
	zc_buf_free(&joined);
	pp_options_free(&options);
	if (stream != NULL)
		fclose(stream);
}

/*
 * Checks that with line markers off no line starting with a number sign is written.
 */
static void
test_no_markers(void)
{
	struct text_case test;
	char result[OUTPUT_MAX];
	unsigned long errors;
	int status;

	/* A header entered and left, a #line and a long gap: no marker anywhere, only newlines. */
	case_init(&test, "int x;\n#include \"a.h\"\nint y;\n#line 500 \"z.c\"\nint w;\n");
	test.include_dir = tree_root;
	test.line_markers = 0;
	expect_output(&test, "int x;\nint h;\nint y;\nint w;\n");

	/* The same run has no line that starts with a number sign. */
	status = run_case(&test, result, sizeof(result), &errors);
	CHECK_I64(status, 0);
	CHECK(strchr(result, '#') == NULL);

	/* With the markers on the same text does have them, so the check above could have failed. */
	test.line_markers = 1;
	status = run_case(&test, result, sizeof(result), &errors);
	CHECK_I64(status, 0);
	CHECK(strchr(result, '#') != NULL);
}

/*
 * Checks assembler text: statements keep their tokens' spacing, comment lines go, continued statements stay whole.
 */
static void
test_assembler_output(void)
{
	struct text_case test;
	static const char crt[] =
		".globl _start\n"
		"_start:\n"
		"\tmovq %rsp, %r12\n"
		"\tleaq 16(%r12,%rdi,8), %rdx\n"
		".size _start, .-_start\n"
		"1:\n"
		"\tjmp 1b\n";

	/* The statements of a start-up file come out one to a line with the spacing of their tokens kept. */
	case_init(&test, crt);
	test.name = "crt.S";
	test.assembler = 1;
	expect_output(&test, "# 1 \"crt.S\"\n.globl _start\n_start:\nmovq %rsp, %r12\nleaq 16(%r12,%rdi,8), %rdx\n.size _start, .-_start\n1:\njmp 1b\n");

	/* The same without markers. */
	test.line_markers = 0;
	expect_output(&test, ".globl _start\n_start:\nmovq %rsp, %r12\nleaq 16(%r12,%rdi,8), %rdx\n.size _start, .-_start\n1:\njmp 1b\n");

	/* A comment line is dropped, and a blank line keeps the line numbers of what follows. */
	case_init(&test, ".text\n# a comment\nret\n");
	test.assembler = 1;
	expect_output(&test, "# 1 \"main.c\"\n.text\n\nret\n");

	/* A number sign inside a statement is an immediate, not a comment, and its spacing is kept. */
	case_init(&test, "ldr x0, [sp, #8]\nmov x1, #1\n");
	test.assembler = 1;
	expect_output(&test, "# 1 \"main.c\"\nldr x0, [sp, #8]\nmov x1, #1\n");

	/* A statement continued with a backslash stays on one line; the next statement is on the right line. */
	case_init(&test, "mov $1, \\\n %rax\nnop\n");
	test.assembler = 1;
	expect_output(&test, "# 1 \"main.c\"\nmov $1, %rax\nnop\n");

	/* A macro that expands to a statement from a definition. */
	case_init(&test, "#define LOAD(r) movq $1, %r\nLOAD(rax)\n");
	test.assembler = 1;
	test.line_markers = 0;
	expect_output(&test, "movq $1, %rax\n");
}

/*
 * Checks the cpp program's output files, standard input and output, and the -P switch.
 */
static void
check_program_basics(void)
{
	char result[OUTPUT_MAX];
	int status;

	/* A file to a file: the line numbers of the source are kept by one blank line, and markers are written. */
	status = run_cpp("in.c out.i");
	CHECK_I64(status, 0);
	read_text_file("out.i", result, sizeof(result));
	CHECK_STR(result, "# 1 \"in.c\"\nint x;\n\n5\n");

	/* -P leaves the marker out. */
	status = run_cpp("-P in.c out_p.i");
	CHECK_I64(status, 0);
	read_text_file("out_p.i", result, sizeof(result));
	CHECK_STR(result, "int x;\n\n5\n");

	/* No operands: the standard input to the standard output. */
	status = run_cpp("-P < in.c > out_stdio.i");
	CHECK_I64(status, 0);
	read_text_file("out_stdio.i", result, sizeof(result));
	CHECK_STR(result, "int x;\n\n5\n");

	/* "-" names the standard input and the standard output as operands. */
	status = run_cpp("-P - - < in.c > out_dash.i");
	CHECK_I64(status, 0);
	read_text_file("out_dash.i", result, sizeof(result));
	CHECK_STR(result, "int x;\n\n5\n");

	/* The marker of standard input names it "<stdin>" or whatever the run calls it: the text after it is the same. */
	status = run_cpp("< in.c > out_marker.i");
	CHECK_I64(status, 0);
	read_text_file("out_marker.i", result, sizeof(result));
	CHECK(strstr(result, "int x;\n\n5\n") != NULL);

	/* An error in the input: the output is still written, and the status is 1. */
	status = run_cpp("-P in_error.c out_error.i");
	CHECK_I64(status, 1);
	read_text_file("out_error.i", result, sizeof(result));
	CHECK_STR(result, "int z;\n");

	/* A file that cannot be read: status 1. */
	status = run_cpp("-P nonexistent.c out_none.i");
	CHECK_I64(status, 1);
}

/*
 * Checks the cpp program's -D, -U, -I, -nostdinc, -target, -std and SOURCE_DATE_EPOCH.
 */
static void
check_program_options(void)
{
	char result[OUTPUT_MAX];
	int status;

	/* -D with the name and value in one word or two; the host target's macro is defined. */
	status = run_cpp("-P -target x86_64 -D X=3 in_define.c out_d1.i");
	CHECK_I64(status, 0);
	read_text_file("out_d1.i", result, sizeof(result));
	CHECK_STR(result, "3 1 __aarch64__\n");

	status = run_cpp("-P -target arm64 -DX=4 in_define.c out_d2.i");
	CHECK_I64(status, 0);
	read_text_file("out_d2.i", result, sizeof(result));
	CHECK_STR(result, "4 __x86_64__ 1\n");

	/* -U after -D wins, as does -U before -D (the -U names are applied last). */
	status = run_cpp("-P -target x86_64 -D X=3 -U X in_define.c out_d3.i");
	CHECK_I64(status, 0);
	read_text_file("out_d3.i", result, sizeof(result));
	CHECK_STR(result, "X 1 __aarch64__\n");

	status = run_cpp("-P -target x86_64 -U X -D X=3 in_define.c out_d4.i");
	CHECK_I64(status, 0);
	read_text_file("out_d4.i", result, sizeof(result));
	CHECK_STR(result, "X 1 __aarch64__\n");

	/* -I and -nostdinc: the header is found through -I, and not at all without it. */
	status = run_cpp("-P -nostdinc -I . in_include.c out_i1.i");
	CHECK_I64(status, 0);
	read_text_file("out_i1.i", result, sizeof(result));
	CHECK_STR(result, "int h;\n");

	status = run_cpp("-P -nostdinc -I. in_include.c out_i2.i");
	CHECK_I64(status, 0);
	read_text_file("out_i2.i", result, sizeof(result));
	CHECK_STR(result, "int h;\n");

	status = run_cpp("-P -nostdinc in_include.c out_i3.i");
	CHECK_I64(status, 1);

	/* -isystem is a search directory too. */
	status = run_cpp("-P -nostdinc -isystem . in_include.c out_i4.i");
	CHECK_I64(status, 0);
	read_text_file("out_i4.i", result, sizeof(result));
	CHECK_STR(result, "int h;\n");

	/* -std=c89 and its names are accepted; __STDC__ is 1. */
	status = run_cpp("-P -std=c89 in_std.c out_s1.i");
	CHECK_I64(status, 0);
	read_text_file("out_s1.i", result, sizeof(result));
	CHECK_STR(result, "1\n");

	status = run_cpp("-P -std=iso9899:1990 in_std.c out_s2.i");
	CHECK_I64(status, 0);

	/* SOURCE_DATE_EPOCH gives the translation time in UTC: 0 is the first second of 1970, a year of days later is 1971. */
	status = run_cpp_environment("SOURCE_DATE_EPOCH=0", "-P in_date.c out_e1.i");
	CHECK_I64(status, 0);
	read_text_file("out_e1.i", result, sizeof(result));
	CHECK_STR(result, "\"Jan  1 1970\" \"00:00:00\"\n");

	status = run_cpp_environment("SOURCE_DATE_EPOCH=31536000", "-P in_date.c out_e2.i");
	CHECK_I64(status, 0);
	read_text_file("out_e2.i", result, sizeof(result));
	CHECK_STR(result, "\"Jan  1 1971\" \"00:00:00\"\n");

	/* A value that is not a count of seconds is ignored with a warning: the run succeeds and the date is not the epoch's. */
	status = run_cpp_environment("SOURCE_DATE_EPOCH=abc", "-P in_date.c out_e3.i");
	CHECK_I64(status, 0);
	read_text_file("out_e3.i", result, sizeof(result));
	CHECK(strstr(result, "1970") == NULL);

	status = run_cpp_environment("SOURCE_DATE_EPOCH=99999999999999999999999", "-P in_date.c out_e4.i");
	CHECK_I64(status, 0);
	read_text_file("out_e4.i", result, sizeof(result));
	CHECK(strstr(result, "1970") == NULL);

	status = run_cpp_environment("SOURCE_DATE_EPOCH=", "-P in_date.c out_e5.i");
	CHECK_I64(status, 0);
	read_text_file("out_e5.i", result, sizeof(result));
	CHECK(strstr(result, "1970") == NULL);
}

/*
 * Checks the cpp program's assembler mode: the -x option, the suffix .S and the lower-case .s.
 */
static void
check_program_assembler(void)
{
	char result[OUTPUT_MAX];
	int status;

	/* -x assembler-with-cpp drops the comment line. */
	status = run_cpp("-P -x assembler-with-cpp in_asm.S out_a1.i");
	CHECK_I64(status, 0);
	read_text_file("out_a1.i", result, sizeof(result));
	CHECK_STR(result, ".globl start\nmovq %rsp, %r12\n");

	/* The suffix .S alone chooses the assembler mode. */
	status = run_cpp("-P in_asm.S out_a2.i");
	CHECK_I64(status, 0);
	read_text_file("out_a2.i", result, sizeof(result));
	CHECK_STR(result, ".globl start\nmovq %rsp, %r12\n");

	/* The lower-case .s does not: the number sign line is an unknown directive, an error. */
	status = run_cpp("-P in_asm_lower.s out_a3.i");
	CHECK_I64(status, 1);

	/* -x c turns the assembler mode off for a .S file, so its comment line is an error. */
	status = run_cpp("-P -x c in_asm.S out_a4.i");
	CHECK_I64(status, 1);

	/* -x assembler-with-cpp turns it on for a .s file. */
	status = run_cpp("-P -x assembler-with-cpp in_asm_lower.s out_a5.i");
	CHECK_I64(status, 0);
	read_text_file("out_a5.i", result, sizeof(result));
	CHECK_STR(result, ".globl start\n");
}

/*
 * Checks the cpp program's exit status 2 for each kind of usage error.
 */
static void
check_program_errors(void)
{
	int status;

	/* An option the program does not have. */
	status = run_cpp("-bogus in.c out_u.i");
	CHECK_I64(status, 2);

	/* Three operands. */
	status = run_cpp("in.c out_u.i extra");
	CHECK_I64(status, 2);

	/* An option that needs an argument and has none. */
	status = run_cpp("in.c -I");
	CHECK_I64(status, 2);

	/* A target the tools do not have. */
	status = run_cpp("-target nosuch in.c out_u.i");
	CHECK_I64(status, 2);

	/* The standards the preprocessor cannot follow yet, and one that does not exist. */
	status = run_cpp("-std=c99 in.c out_u.i");
	CHECK_I64(status, 2);

	status = run_cpp("-std=c17 in.c out_u.i");
	CHECK_I64(status, 2);

	status = run_cpp("-std=gnu89 in.c out_u.i");
	CHECK_I64(status, 2);

	/* A language the program does not know. */
	status = run_cpp("-x c++ in.c out_u.i");
	CHECK_I64(status, 2);

	/* "--" ends the options: the word after it is an operand even if it starts with a minus. */
	status = run_cpp("-P -- in.c out_u.i");
	CHECK_I64(status, 0);
}

/*
 * Checks the cpp program through the host executable, in its files, options and exit statuses.
 */
static void
test_cpp_program(void)
{
	/* The tree of inputs is made once, by main; each group of checks runs the program many times. */
	check_program_basics();
	check_program_options();
	check_program_assembler();
	check_program_errors();
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Makes the headers and inputs the tests read. */
	tree_setup();

	/* Runs the tests in the order they are written. */
	test_line_markers();
	test_blank_lines();
	test_separator();
	test_pragma_passthrough();
	test_no_markers();
	test_assembler_output();
	test_cpp_program();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_out");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
