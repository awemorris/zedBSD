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
 * headers, a directory of system headers, and the switches of
 * pp_write_text.
 */
struct text_case {
	const char *name;
	const char *source;
	const char *const *options;
	unsigned option_count;
	const char *include_dir;
	const char *system_dir;
	int assembler;
	int preprocessed;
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
static void tree_make_dir(const char *relative);
static void tree_write(const char *relative, const char *contents);
static void tree_setup(void);
static int run_cpp(const char *arguments);
static int run_cpp_environment(const char *environment, const char *arguments);
static void read_text_file(const char *relative, char *result, size_t size);
static void check_blank_gap(unsigned gap);
static void check_stopped_run(void);
static void list_tokens(const char *source, int preprocessed, char *list, size_t size);
static void check_round_trip(const char *source);
static void check_system_macros(void);
static void expect_program(const char *environment, const char *arguments, int expected_status, const char *output_name, const char *expected_text);
static void check_ignored_epoch(const char *environment, const char *output_name);
static void check_program_basics(void);
static void check_program_options(void);
static void check_program_extra_options(void);
static void check_program_dump_options(void);
static void check_program_response_files(void);
static void check_program_rules(void);
static void check_text_file(const char *relative, const char *expected);
static void check_program_assembler(void);
static void check_program_errors(void);
static void check_program_traditional(void);
static void check_program_named_variadic(void);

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
	options.preprocessed = test->preprocessed;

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

	/* Adds the directory of system headers, when the text has one. */
	if (test->system_dir != NULL) {
		directory = zc_vec_push(&options.system_dirs);
		*directory = test->system_dir;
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
 * Makes a directory of the tree; one left by an earlier run is as good.
 */
static void
tree_make_dir(
	const char *relative)
{
	char path[PATH_MAX_TEST];
	int status;

	/* Makes the directory, and accepts that it exists already. */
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
 * Makes the tree of headers and inputs the tests use, under the temporary directory.
 */
static void
tree_setup(void)
{
	char standard_text[PATH_MAX_TEST + 64];
	const char *temporary;
	size_t length;

	/* The root is a private one, made afresh in the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	CHECK(length + 40 < sizeof(tree_root));
	strcpy(tree_root, temporary);
	strcpy(tree_root + length, "/zcc-test-pp-out-XXXXXX");
	CHECK(mkdtemp(tree_root) != NULL);

	/* The headers of the line marker tests. */
	tree_write("a.h", "int h;\n");
	tree_write("b.h", "#include \"a.h\"\nint b;\n");
	tree_write("lead.h", "\n\nint lead;\n");
	tree_write("e.h", "#define E 1\n");
	tree_write("rec.h", "#ifndef R\n#define R\nx\n#include \"rec.h\"\ny\n#else\nz\n#endif\n");
	tree_write("self.h", "x\n#include \"self.h\"\n");
	tree_write("tail.h", "int t;\nF\n");
	tree_make_dir("sys");
	tree_write("sys/s.h", "int s1;\n\n\n\n\n\n\n\n\n\n\n\nint s2;\n");

	/* A system header with macros, and one whose text uses a macro of the program. */
	tree_write("sys/m.h", "#define SNULL ((void *)0)\n#define SID(x) (x)\n#define SLONG long long\n");
	tree_write("sys/u.h", "USERM u;\n");

	/* The inputs of the cpp program tests. */
	tree_write("in_predefined.c", "v=__x86_64__.__SIZEOF_INT__;\n");
	tree_write("in.c", "int x;\n#define A 5\nA\n");
	tree_write("in_error.c", "#error boom\nint z;\n");
	tree_write("in_define.c", "X __x86_64__ __aarch64__\n");
	tree_write("in_include.c", "#include <a.h>\n");
	tree_write("in_date.c", "__DATE__ __TIME__\n");
	tree_write("in_std.c", "__STDC__\n");
	tree_write("in_stdver.c", "__STDC_VERSION__\n");
	tree_write("in_strict.c", "__STRICT_ANSI__ __STDC_VERSION__\n");
	tree_write("in_slashes.c", "a //**/ b\n+ c\n");
	tree_write("in_hosted.c", "__STDC_HOSTED__\n");
	tree_write("in_openmp.c", "#ifdef _OPENMP\nomp\n#else\nno_omp\n#endif\n");
	tree_write("in_redefine.c", "#define A 1\n#define A 2\nA\n");
	tree_write("force.h", "#define FORCED 7\n");
	tree_write("in_forced.c", "FORCED\n");
	tree_write("in_empty.c", "");
	tree_write("in_keep1.c", "int a; /* c */\n#define X 1 /* d */\nX\n");
	tree_write("in_keep2.c", "/* a\nb */ x\ny\n");
	tree_write("in_keep3.c", "/* l */ #define H 3\nH\n");
	tree_write("in_keep4.c", "#define f(x) [x]\nf(a // c\nb)\n");
	tree_write("in_keep5.c", "#define D /\nD/*k*/\n");
	tree_write("in_keep6.c", "#define f(x) [x]\nf /*c*/ (1)\n");
	tree_write("in_keep7.c", "#define C(a,b) a ## b\n#define M(a,b) p a ## b\n#define V(...) x ## __VA_OPT__(__VA_ARGS__)\nC(a /*e*/, 2) C(3, /*f*/ b) C(/*g*/ c, 4)\nM(/*h*/, 1) V(/*i*/ q)\n");
	tree_write("in_keep8.c", "#define Z() z\n#define G(a,...) [a __VA_OPT__(y)]\n#define E(a) <a>\nZ(/*e*/) G(1, /*d*/) G(1, /*d*/ 2)\nE(/*c*/)\n");
	tree_write("in_keep9.c", "#define E(a) <a>\nE(/*c*/)\n");
	tree_write("in_macros.h", "#define MAC 9\ntext_of_macros\n#pragma foo\n#include \"in_nested.h\"\n");
	tree_write("in_nested.h", "text_of_nested\n#define NEST 4\n");
	tree_write("in_imacros.c", "MAC NEST end\n");
	tree_write("in_zed.c", "__ZEDBSD__ __ZCC__ __ZCC_MAJOR__ __ZEDBSD_CC__ __STDC__\n");
	tree_write("in_prefix.c", "#define JOIN_(a,b) a ## b\n#define JOIN(a,b) JOIN_(a,b)\nJOIN(__USER_LABEL_PREFIX__, name) JOIN(__REGISTER_PREFIX__, rax)\n");
	tree_write("in_dump.c", "#define E\n#define F(a,b) a ## b\n#define G(x,...) x\n#define U 1\n#undef U\n#define H __FILE__ + 2\nE\n");
	tree_write("in_dd.c", "#define A 1\n#undef A\n#undef Q\n#define M(a,b) \\\n   a + \\\n   b\nM(1,2)\nx\n");
	tree_write("in_dih.h", "int h;\n");
	tree_write("in_di.c", "#include \"in_dih.h\"\n#define HH \"in_dih.h\"\n#include HH\nz\n");
	tree_write("in_di2.c", "#define HH \"in_dih.h\"\n#include HH\n");
	tree_write("in_du.c", "#define A 1\n#define C(x) x\n#ifdef N\n#endif\n#ifndef N\n#endif\n#if X\n#endif\nint a = A + A;\n#undef A\n#define A 2\nint b = A;\nint c = C;\n");
	tree_write("in_cc1.c", "#define V 1 /* v */\n#if V > 0\nyes\n#endif\n#define G(x /*p*/, y) x y // g\nG(1,2)\n#define P(a,b) a /*x*/ ## /*y*/ b\nP(c,d)\n");
	tree_write("in_cc2.c", "#define V 1 /* v */\nV\n");
	tree_write("in_cc3.c", "#define X 1 /* a\n b */ + 2\n\nint a;\n");
	tree_write("in_du2.c", "#define A 1\n#define F(x) x\nA;\nint b = F(2);\n");
	tree_write("-dash.c", "int d;\n");
	tree_make_dir("inc1");
	tree_make_dir("inc2");
	sprintf(standard_text, "#include <../../%s/a.h>\n", tree_root + 1);
	tree_write("in_standard.c", standard_text);
	tree_write("inc1/a.h", "int inc1;\n");
	tree_write("inc2/a.h", "int inc2;\n");
	tree_make_dir("quote");
	tree_make_dir("after");
	tree_make_dir("src");
	tree_write("quote/q.h", "int quote;\n");
	tree_write("after/a.h", "int after;\n");
	tree_write("src/in_quote.c", "#include \"q.h\"\n");
	tree_write("src/in_quote_a.c", "#include \"a.h\"\n");
	tree_write("src/in_angled_q.c", "#include <q.h>\n");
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
	char root_rec[PATH_MAX_TEST];
	char root_e[PATH_MAX_TEST];
	char root_tail[PATH_MAX_TEST];
	char root_sys[PATH_MAX_TEST];
	char sys_directory[PATH_MAX_TEST];

	tree_path(root_a, sizeof(root_a), "a.h");
	tree_path(root_b, sizeof(root_b), "b.h");
	tree_path(root_lead, sizeof(root_lead), "lead.h");

	/* A header entered after a line of the main file, and the main file returned to on line 3. */
	case_init(&test, "int x;\n#include \"a.h\"\nint y;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\nint x;\n# 1 \"%s\" 1\n# 1 \"%s\"\nint h;\n# 3 \"main.c\" 2\nint y;\n", root_a, root_a);
	expect_output(&test, expected);

	/* A header that includes another: the output leaves the inner one for the outer (flag 2) and then for the main file. */
	case_init(&test, "#include \"b.h\"\nint z;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1\n# 1 \"%s\"\n# 1 \"%s\" 1\n# 1 \"%s\"\nint h;\n# 2 \"%s\" 2\nint b;\n# 2 \"main.c\" 2\nint z;\n", root_b, root_b, root_a, root_a, root_b);
	expect_output(&test, expected);

	/* A header whose first line is blank: its lines before the first token are blank lines, and the return to the main file follows its last token. */
	case_init(&test, "int x;\n#include \"lead.h\"\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\nint x;\n# 1 \"%s\" 1\n# 1 \"%s\"\n\n\nint lead;\n# 3 \"main.c\" 2\n", root_lead, root_lead);
	expect_output(&test, expected);

	/* A header that includes itself once: the inner copy is the same file one level deeper, so it gets a marker with the flag 1 and one without a flag, and each return the flag 2. */
	tree_path(root_rec, sizeof(root_rec), "rec.h");
	case_init(&test, "#include \"rec.h\"\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1\n# 1 \"%s\"\n\n\nx\n# 1 \"%s\" 1\n# 1 \"%s\"\n\n\n\n\n\n\nz\n# 5 \"%s\" 2\ny\n# 2 \"main.c\" 2\n", root_rec, root_rec, root_rec, root_rec, root_rec);
	expect_output(&test, expected);

	/* A header with no token: its entry still gets the line without a flag, and the return follows. */
	tree_path(root_e, sizeof(root_e), "e.h");
	case_init(&test, "#include \"e.h\"\nint m;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1\n# 1 \"%s\"\n# 2 \"main.c\" 2\nint m;\n", root_e, root_e);
	expect_output(&test, expected);

	/* A header with no token between two with tokens: each of the three is entered and left. */
	case_init(&test, "#include \"a.h\"\n#include \"e.h\"\n#include \"lead.h\"\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1\n# 1 \"%s\"\nint h;\n# 2 \"main.c\" 2\n# 1 \"%s\" 1\n# 1 \"%s\"\n# 3 \"main.c\" 2\n# 1 \"%s\" 1\n# 1 \"%s\"\n\n\nint lead;\n# 4 \"main.c\" 2\n", root_a, root_a, root_e, root_e, root_lead, root_lead);
	expect_output(&test, expected);

	/* A function-like macro name before an #include: the look for its parenthesis enters the header, but the name is written first and the header entered once. */
	case_init(&test, "#define F(x) x\nF\n#include \"a.h\"\nint w;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 2 \"main.c\"\nF\n# 1 \"%s\" 1\n# 1 \"%s\"\nint h;\n# 4 \"main.c\" 2\nint w;\n", root_a, root_a);
	expect_output(&test, expected);

	/* A #pragma line between the name and the #include: the line is put back with the look, but is written before the header is entered once. */
	case_init(&test, "#define F(x) x\nF\n#pragma foo\n#include \"a.h\"\nint w;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 2 \"main.c\"\nF\n#pragma foo\n# 1 \"%s\" 1\n# 1 \"%s\"\nint h;\n# 5 \"main.c\" 2\nint w;\n", root_a, root_a);
	expect_output(&test, expected);

	/* #pragma lines on both sides of a header with no token: the header is entered and left between them. */
	case_init(&test, "#define F(x) x\nF\n#pragma foo\n#include \"e.h\"\n#pragma bar\nint w;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 2 \"main.c\"\nF\n#pragma foo\n# 1 \"%s\" 1\n# 1 \"%s\"\n# 5 \"main.c\" 2\n#pragma bar\nint w;\n", root_e, root_e);
	expect_output(&test, expected);

	/* The same name last in a header: the look leaves the header, but the name is written in it and the header left once. */
	tree_path(root_tail, sizeof(root_tail), "tail.h");
	case_init(&test, "#define F(x) x\n#include \"tail.h\"\nint w;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1\n# 1 \"%s\"\nint t;\nF\n# 3 \"main.c\" 2\nint w;\n", root_tail, root_tail);
	expect_output(&test, expected);

	/* The text read back as preprocessed input gives each token its file and line again. */
	check_round_trip("#define F(x) x\nF\n#include \"a.h\"\nint w;\n#include \"tail.h\"\nint v;\n");
	check_round_trip("#include \"a.h\"\n#include \"e.h\"\nint m;\n#include \"b.h\"\n#include \"lead.h\"\nint n;\n");
	check_round_trip("#include \"rec.h\"\nint o;\n");
	check_round_trip("#define F(x) x\n#include \"e.h\"\nint p;\n");

	/* A '#' that a macro put at the start of a line is written after a space, and read back as text, not as a directive. */
	case_init(&test, "#define H #\nH define x 1\nH undef x\n");
	expect_output(&test, "# 2 \"main.c\"\n # define x 1\n # undef x\n");
	check_round_trip("#define H #\nH define x 1\nH pragma y\nH 5 \"z\"\n");

	/* A #line directive changes the name and the number with no flag. */
	case_init(&test, "a\n#line 100 \"x.c\"\nb\n");
	expect_output(&test, "# 1 \"main.c\"\na\n# 100 \"x.c\"\nb\n");

	/* A marker's flag 3 is written again, after the flag 1 and on the line without one, and ends at the return without it. */
	case_init(&test, "# 5 \"h.h\" 1 3\nint y;\n# 9 \"f.c\" 2\nint z;\n");
	test.name = "f.c";
	expect_output(&test, "# 1 \"f.c\"\n# 5 \"h.h\" 1 3\n# 5 \"h.h\" 3\nint y;\n# 9 \"f.c\" 2\nint z;\n");

	/* A name given with no text after it is written before the entry from that file, at the start of the output and after text. */
	case_init(&test, "#line 10 \"m.c\"\n#include \"a.h\"\nint a;\n#line 20 \"n.c\"\n#include \"a.h\"\nint b;\n");
	test.include_dir = tree_root;
	sprintf(expected, "# 1 \"main.c\"\n# 10 \"m.c\"\n# 1 \"%s\" 1\n# 1 \"%s\"\nint h;\n# 11 \"m.c\" 2\nint a;\n# 20 \"n.c\"\n# 1 \"%s\" 1\n# 1 \"%s\"\nint h;\n# 21 \"n.c\" 2\nint b;\n", root_a, root_a, root_a, root_a);
	expect_output(&test, expected);

	/* So it is before a marker that enters a file; the output of a preprocessed input starts with the name its first marker gave, not with its own. */
	case_init(&test, "#line 10 \"m.c\"\n# 1 \"h.h\" 1\nint h;\n# 11 \"m.c\" 2\nint a;\n");
	expect_output(&test, "# 1 \"main.c\"\n# 10 \"m.c\"\n# 1 \"h.h\" 1\n# 1 \"h.h\"\nint h;\n# 11 \"m.c\" 2\nint a;\n");
	case_init(&test, "# 1 \"m.c\"\n# 1 \"h.h\" 1\nint h;\n# 2 \"m.c\" 2\nint a;\n");
	test.name = "m.i";
	test.preprocessed = 1;
	expect_output(&test, "# 1 \"m.c\"\n# 1 \"h.h\" 1\n# 1 \"h.h\"\nint h;\n# 2 \"m.c\" 2\nint a;\n");

	/* The markers of a header of an -isystem directory have the flag 3, a jump over blank lines too; the return to the main file does not. */
	tree_path(root_sys, sizeof(root_sys), "sys/s.h");
	tree_path(sys_directory, sizeof(sys_directory), "sys");
	case_init(&test, "#include <s.h>\nint m;\n");
	test.system_dir = sys_directory;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1 3\n# 1 \"%s\" 3\nint s1;\n# 13 \"%s\" 3\nint s2;\n# 2 \"main.c\" 2\nint m;\n", root_sys, root_sys, root_sys);
	expect_output(&test, expected);

	/* The tokens of a system header's macros are told from the user's. */
	check_system_macros();

	/* The marker's name has the backslash and the double quote escaped. */
	case_init(&test, "a\n");
	test.name = "d\\x\"y.c";
	expect_output(&test, "# 1 \"d\\\\x\\\"y.c\"\na\n");

	/* A run that the include depth limit stops. */
	check_stopped_run();
}

/*
 * Writes the tokens of a text, each as its spelling, file and line, into list.
 *
 * The text is read through pp_next with the tree for its headers; with
 * preprocessed it is read as preprocessed input, so that the markers set the
 * file and the line.
 */
static void
list_tokens(
	const char *source,
	int preprocessed,
	char *list,
	size_t size)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_token token;
	const char **directory;
	const char *mark;
	char sys_directory[PATH_MAX_TEST];
	FILE *stream;
	size_t length;
	size_t used;
	size_t guard;
	int status;

	pp_options_init(&options, NULL);
	options.standard_dir = NULL;
	options.preprocessed = preprocessed;
	directory = zc_vec_push(&options.include_dirs);
	*directory = tree_root;
	tree_path(sys_directory, sizeof(sys_directory), "sys");
	directory = zc_vec_push(&options.system_dirs);
	*directory = sys_directory;
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	length = strlen(source);
	pp = pp_open_memory(&options, "main.c", source, length, &diag);
	CHECK(pp != NULL);

	/* Appends "spelling file:line " for each token until the end, with a '!' after the line of a system header's token. */
	used = 0;
	list[0] = '\0';
	for (guard = 0; pp != NULL && guard < RUN_GUARD; guard++) {
		status = pp_next(pp, &token);
		if (status <= 0)
			break;
		CHECK(used + token.length + strlen(token.loc.file) + 40 < size);
		if (used + token.length + strlen(token.loc.file) + 40 >= size)
			break;
		mark = "";
		if ((token.flags & PP_TOKEN_SYSTEM_HEADER) != 0)
			mark = "!";
		used += (size_t)sprintf(list + used, "%s %s:%lu%s ", token.spelling, token.loc.file, (unsigned long)token.loc.line, mark);
	}
	CHECK_U64(diag.error_count, 0);
	if (pp != NULL)
		pp_close(pp);
	pp_options_free(&options);
	if (stream != NULL)
		fclose(stream);
}

/*
 * Checks how the tokens that a system header's macro puts into a user's line are told from the user's.
 */
static void
check_system_macros(void)
{
	static const char source[] = "#include <m.h>\nint *p = SNULL, q;\nSID(1)\n+ 2;\n";
	struct text_case test;
	char sys_directory[PATH_MAX_TEST];
	char header[PATH_MAX_TEST];
	char expected[OUTPUT_MAX];

	/* They stand on lines of their own, after a marker with the flag 3; the user's tokens, an argument too, follow a marker without it. */
	tree_path(sys_directory, sizeof(sys_directory), "sys");
	tree_path(header, sizeof(header), "sys/m.h");
	case_init(&test, source);
	test.system_dir = sys_directory;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1 3\n# 1 \"%s\" 3\n# 2 \"main.c\" 2\n"
	    "int *p =\n# 2 \"main.c\" 3\n((void *)0)\n# 2 \"main.c\"\n, q;\n"
	    "# 3 \"main.c\" 3\n(\n# 3 \"main.c\"\n1\n# 3 \"main.c\" 3\n)\n# 4 \"main.c\"\n+ 2;\n", header, header);
	expect_output(&test, expected);

	/* Without markers nothing can tell them apart, and the line stays whole. */
	test.line_markers = 0;
	expect_output(&test, "int *p = ((void *)0), q;\n(1)\n+ 2;\n");

	/* In assembler text a new line would end the statement. */
	case_init(&test, "#include <m.h>\n.quad SID(1)+2\n");
	test.system_dir = sys_directory;
	test.assembler = 1;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1 3\n# 1 \"%s\" 3\n# 2 \"main.c\" 2\n.quad (1)+2\n", header, header);
	expect_output(&test, expected);

	/* The text of a system header is not split where it uses a macro of the program. */
	tree_path(header, sizeof(header), "sys/u.h");
	case_init(&test, "#define USERM long long\n#include <u.h>\nUSERM v;\n");
	test.system_dir = sys_directory;
	sprintf(expected, "# 1 \"main.c\"\n# 1 \"%s\" 1 3\n# 1 \"%s\" 3\nlong long u;\n# 3 \"main.c\" 2\nlong long v;\n", header, header);
	expect_output(&test, expected);

	/* Read back, every token has its line and is a system header's or not as it was. */
	check_round_trip(source);
	check_round_trip("#define USERM long long\n#include <u.h>\nUSERM v;\n");
	check_round_trip("#include <m.h>\n#define USERM SLONG\nUSERM a;\nSID(USERM) b; SID(SNULL\n)\n\n\nc\n#include <u.h>\nSLONG d;\n");
}

/*
 * Checks that the output of a text, read back as preprocessed input, has the same tokens at the same files and lines, and the same of them from a system header.
 */
static void
check_round_trip(
	const char *source)
{
	struct text_case test;
	char text[OUTPUT_MAX];
	char original[OUTPUT_MAX];
	char again[OUTPUT_MAX];
	char sys_directory[PATH_MAX_TEST];
	unsigned long errors;
	int status;

	case_init(&test, source);
	test.include_dir = tree_root;
	tree_path(sys_directory, sizeof(sys_directory), "sys");
	test.system_dir = sys_directory;
	status = run_case(&test, text, sizeof(text), &errors);
	CHECK_I64(status, 0);
	CHECK_U64(errors, 0);
	list_tokens(source, 0, original, sizeof(original));
	list_tokens(text, 1, again, sizeof(again));
	CHECK(original[0] != '\0');
	CHECK_STR(again, original);
}

/*
 * Checks a run that stops with an error: the text read so far is written and the result is -1.
 *
 * A header that includes itself without end is read 200 levels deep; the
 * 201st include is the error that stops the run.
 */
static void
check_stopped_run(void)
{
	struct text_case test;
	char result[OUTPUT_MAX];
	unsigned long errors;
	size_t length;
	size_t count;
	size_t index;
	int status;

	/* Runs the text without markers, so that each header's token is one short line. */
	case_init(&test, "#include \"self.h\"\n");
	test.include_dir = tree_root;
	test.line_markers = 0;
	status = run_case(&test, result, sizeof(result), &errors);

	/* The run was stopped, with one error, and what had been read is written whole. */
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	length = strlen(result);
	CHECK(length > 0);
	if (length > 0)
		CHECK(result[length - 1] == '\n');

	/* The output is the 200 levels' x, one on each line. */
	count = 0;
	for (index = 0; index < length; index++) {
		if (result[index] == 'x')
			count++;
	}
	CHECK_U64(count, 200);
}

/*
 * Checks one gap of blank source lines between two tokens, with and without markers.
 *
 * A gap of up to eight blank lines stays blank lines; a larger one becomes
 * a marker naming the line of the second token.  With markers off no line
 * number is kept, and the second token is simply on the next line.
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

	/* Without markers: no blank line for any gap. */
	case_init(&test, source);
	test.line_markers = 0;
	expect_output(&test, "a\nb\n");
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

	/* A macro that expands to nothing at the start of a line: the token after it is not joined to the line before, and keeps its column. */
	case_init(&test, "a\nE b\n");
	test.options = empty_define;
	test.option_count = 1;
	expect_output(&test, "# 1 \"main.c\"\na\n  b\n");

	/* A C line continued by a backslash: the token on the continued line moves to its own line, numbered right. */
	case_init(&test, "int a \\\n= 1;\nint b;\n");
	expect_output(&test, "# 1 \"main.c\"\nint a\n= 1;\nint b;\n");

	/* Without markers no line number is kept: the tokens after a call that spans lines stay on its line. */
	case_init(&test, "#define f(a) [a]\nf(1\n) x\ny\n");
	test.line_markers = 0;
	expect_output(&test, "[1] x\ny\n");

	/* The same for the tokens of a call whose argument runs over a line, and the line after it. */
	case_init(&test, "#define f(a) [a]\nf(a\nb) z\nnext\n");
	test.line_markers = 0;
	expect_output(&test, "[a b] z\nnext\n");

	/* Without markers a C line continued by a backslash is one line. */
	case_init(&test, "int a \\\n= 1;\nint b;\n");
	test.line_markers = 0;
	expect_output(&test, "int a = 1;\nint b;\n");

	/* Without markers a macro that expands to nothing at the start of a line still starts the line, once or twice in a row. */
	case_init(&test, "a\nE b\nE E c\n");
	test.options = empty_define;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "a\n  b\n    c\n");

	/* In assembler text a macro that expands to nothing at the start of a line leaves the next token on that line, not the one before. */
	case_init(&test, "nop\nE mov\n");
	test.options = empty_define;
	test.option_count = 1;
	test.assembler = 1;
	expect_output(&test, "# 1 \"main.c\"\nnop\nmov\n");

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
	char result[OUTPUT_MAX];
	unsigned long errors;
	int status;
	static const char *const plus[] = { "-Dp=+" };
	static const char *const minus[] = { "-Dm=-" };
	static const char *const empty[] = { "-DE=" };
	static const char *const number[] = { "-DA=1e" };
	static const char *const call[] = { "-DI(x)=x" };
	static const char *const quote[] = { "-DQ(x)=#x" };
	static const char *const identity[] = { "-DJ(a)=a" };
	static const char *const constants[] = { "-DS=\"a\"", "-DC='c'" };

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

	/* Two tokens that read back as two, but split differently, are kept apart: + then += would read as ++ then =. */
	case_init(&test, "p+=\n");
	test.options = plus;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "+ +=\n");

	/* A string or character constant is complete: the next token is written right after it. */
	case_init(&test, "S\"b\" C'd'\n");
	test.options = constants;
	test.option_count = 2;
	test.line_markers = 0;
	expect_output(&test, "\"a\"\"b\" 'c''d'\n");

	/* A quote left open on a text line is no error in the text output: the line is written as it stands, with no space before the quote. */
	case_init(&test, "don't\nI(x) it's here\nsay \"hi\n");
	test.options = call;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "don't\nx it's here\nsay \"hi\n");

	/* So is one in a definition: the replacement is written as it stands, with nothing put between the open literal and what follows the macro. */
	case_init(&test, "#define X don't\nX+y\n");
	test.line_markers = 0;
	expect_output(&test, "don't+y\n");

	/* A directive that takes a literal refuses an open one, from a macro too: the #if is an error and its group is skipped. */
	case_init(&test, "#define C 'ab\n#if C == 'a'\nyes\n#endif\n");
	test.line_markers = 0;
	status = run_case(&test, result, sizeof(result), &errors);
	CHECK_I64(status, 0);
	CHECK_U64(errors, 1);
	CHECK_STR(result, "");

	/* The # operator escapes an open literal as it does a closed one. */
	case_init(&test, "Q(say \"hi\n)\n");
	test.options = quote;
	test.option_count = 1;
	test.line_markers = 0;
	expect_output(&test, "\"say \\\"hi\"\n");

	/* Each run of white space becomes one space, while a line's leading indentation is preserved. */
	case_init(&test, "   a   +   b  /* c */  d\n");
	test.line_markers = 0;
	expect_output(&test, "   a + b d\n");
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
	static const char *const empty_macro[] = { "-DE=" };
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

	/* In assembler text a token after a pragma line stays off that line even if a macro that expanded to nothing took its line's mark. */
	case_init(&test, "#pragma x\nE y\n");
	test.options = empty_macro;
	test.option_count = 1;
	test.assembler = 1;
	expect_output(&test, "# 1 \"main.c\"\n#pragma x\ny\n");

	/* #ident and #sccs are written as #ident and the string, which a macro may give. */
	case_init(&test, "#define S \"s\"\n#ident \"a b\"\n#sccs S\nint x;\n");
	test.line_markers = 0;
	expect_output(&test, "#ident \"a b\"\n#ident \"s\"\nint x;\n");

	/* #pragma once is carried out by the preprocessor and not copied into the output. */
	case_init(&test, "#pragma once\nint x;\n");
	test.line_markers = 0;
	expect_output(&test, "int x;\n");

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
 * Runs the cpp program and checks its exit status and the text it wrote.
 *
 * output_name names the file the arguments make the program write (in the
 * tree); it is first filled with a marker text, so that a file left by an
 * earlier run cannot pass for this run's output.  expected_text NULL skips
 * the comparison of the text.
 */
static void
expect_program(
	const char *environment,
	const char *arguments,
	int expected_status,
	const char *output_name,
	const char *expected_text)
{
	char result[OUTPUT_MAX];
	int status;

	/* Replaces any output of an earlier run with a text no run writes. */
	if (output_name != NULL)
		tree_write(output_name, "<not written>\n");

	/* Runs the program, and checks how it exited. */
	status = run_cpp_environment(environment, arguments);
	CHECK_I64(status, expected_status);

	/* Checks the text it wrote, when the test knows it. */
	if (output_name != NULL && expected_text != NULL) {
		read_text_file(output_name, result, sizeof(result));
		CHECK_STR(result, expected_text);
	}
}

/*
 * Checks that a file of the tree holds exactly the text expected.
 */
static void
check_text_file(
	const char *relative,
	const char *expected)
{
	char result[OUTPUT_MAX];

	/* Reads the file and compares it whole. */
	read_text_file(relative, result, sizeof(result));
	CHECK_STR(result, expected);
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
	expect_program("", "-target x86_64 in_predefined.c out_pre.i", 0, "out_pre.i", "# 1 \"in_predefined.c\"\nv=1 . 4;\n");
	expect_program("", "in.c out.i", 0, "out.i", "# 1 \"in.c\"\nint x;\n\n5\n");

	/* -P leaves the marker out, and the blank line that kept the line number of what follows the directive. */
	expect_program("", "-P in.c out_p.i", 0, "out_p.i", "int x;\n5\n");

	/* No operands: the standard input to the standard output. */
	expect_program("", "-P < in.c > out_stdio.i", 0, "out_stdio.i", "int x;\n5\n");

	/* "-" names the standard input and the standard output as operands. */
	expect_program("", "-P - - < in.c > out_dash.i", 0, "out_dash.i", "int x;\n5\n");

	/* The marker of the standard input names it "<stdin>". */
	expect_program("", "< in.c > out_marker.i", 0, "out_marker.i", "# 1 \"<stdin>\"\nint x;\n\n5\n");

	/* An error in the input: the output is still written, and the status is 1. */
	expect_program("", "-P in_error.c out_error.i", 1, "out_error.i", "int z;\n");

	/* A file that cannot be read: status 1, and no output file is written. */
	expect_program("", "-P nonexistent.c out_none.i", 1, "out_none.i", "<not written>\n");

	/* The output goes to the file named, and the input is not changed. */
	status = run_cpp("-P in.c out_again.i");
	CHECK_I64(status, 0);
	read_text_file("in.c", result, sizeof(result));
	CHECK_STR(result, "int x;\n#define A 5\nA\n");
}

/*
 * Checks the cpp program's -D, -U, -I, -isystem, -iquote, -idirafter, -include, -nostdinc, -nostdlibinc, -target, -std, -ffreestanding, -fhosted, -fopenmp, -fno-openmp, -ansi, -Werror, the words it ignores and SOURCE_DATE_EPOCH.
 */
static void
check_program_options(void)
{
	/* -D with the name and value in one word or two; the target's own macro is defined. */
	expect_program("", "-P -target x86_64 -D X=3 in_define.c out_d1.i", 0, "out_d1.i", "3 1 __aarch64__\n");
	expect_program("", "-P -target arm64 -DX=4 in_define.c out_d2.i", 0, "out_d2.i", "4 __x86_64__ 1\n");
	expect_program("", "-P --target=arm64 -DX=4 in_define.c out_d5.i", 0, "out_d5.i", "4 __x86_64__ 1\n");
	expect_program("", "-P --target arm64 -DX=4 in_define.c out_d6.i", 0, "out_d6.i", "4 __x86_64__ 1\n");

	/* -U wins over -D whichever comes first. */
	expect_program("", "-P -target x86_64 -D X=3 -U X in_define.c out_d3.i", 0, "out_d3.i", "X 1 __aarch64__\n");
	expect_program("", "-P -target x86_64 -U X -D X=3 in_define.c out_d4.i", 0, "out_d4.i", "X 1 __aarch64__\n");

	/* -I with its argument in the same word or the next, and without the standard directory. */
	expect_program("", "-P -nostdinc -I . in_include.c out_i1.i", 0, "out_i1.i", "int h;\n");
	expect_program("", "-P -nostdinc -I. in_include.c out_i2.i", 0, "out_i2.i", "int h;\n");

	/* Without -I and with -nostdinc the header is not found: an error, status 1. */
	expect_program("", "-P -nostdinc in_include.c out_i3.i", 1, NULL, NULL);

	/* -isystem is a search directory too, searched after the -I directories whatever the order of the options. */
	expect_program("", "-P -nostdinc -isystem . in_include.c out_i4.i", 0, "out_i4.i", "int h;\n");
	expect_program("", "-P -nostdinc -isystem inc1 -I inc2 in_include.c out_i5.i", 0, "out_i5.i", "int inc2;\n");

	/* -iquote is searched for a "..." name only, before the -I directories whatever the order of the options. */
	expect_program("", "-P -nostdinc -iquote quote src/in_quote.c out_q1.i", 0, "out_q1.i", "int quote;\n");
	expect_program("", "-P -nostdinc -iquote quote src/in_angled_q.c out_q2.i", 1, NULL, NULL);
	expect_program("", "-P -nostdinc -I inc2 -iquote inc1 src/in_quote_a.c out_q3.i", 0, "out_q3.i", "int inc1;\n");

	/* -idirafter is searched for either form, after the -I and -isystem directories whatever the order of the options. */
	expect_program("", "-P -nostdinc -idirafter after in_include.c out_f1.i", 0, "out_f1.i", "int after;\n");
	expect_program("", "-P -nostdinc -idirafter after -isystem inc2 in_include.c out_f2.i", 0, "out_f2.i", "int inc2;\n");
	expect_program("", "-P -nostdinc -idirafter after src/in_quote_a.c out_f3.i", 0, "out_f3.i", "int after;\n");

	/* -iquote and -idirafter need the next word. */
	expect_program("", "-P in.c -iquote", 2, NULL, NULL);
	expect_program("", "-P in.c -idirafter", 2, NULL, NULL);

	/* -include reads the file before the main file, and needs the next word. */
	expect_program("", "-P -include force.h in_forced.c out_fi1.i", 0, "out_fi1.i", "7\n");
	expect_program("", "-P -include force.h -D FORCED=3 in_forced.c out_fi2.i", 0, "out_fi2.i", "7\n");
	expect_program("", "-P in_forced.c -include", 2, NULL, NULL);
	expect_program("", "-P -include nosuch.h in_forced.c out_fi3.i", 1, NULL, NULL);

	/* The standard directory (/usr/include) is searched unless -nostdinc says not to. */
	expect_program("", "-P in_standard.c out_n1.i", 0, "out_n1.i", "int h;\n");
	expect_program("", "-P -nostdinc in_standard.c out_n2.i", 1, NULL, NULL);

	/* -nostdlibinc is accepted and keeps a header that is not freestanding out of the standard directory; -I is still searched. */
	expect_program("", "-P -nostdlibinc in_standard.c out_n3.i", 1, NULL, NULL);
	expect_program("", "-P -Wp,-nostdlibinc in_standard.c out_n4.i", 1, NULL, NULL);
	expect_program("", "-P -nostdlibinc -I . in_include.c out_n5.i", 0, "out_n5.i", "int h;\n");

	/* -std=c89 and its names are accepted; __STDC__ is 1. */
	expect_program("", "-P -std=c89 in_std.c out_s1.i", 0, "out_s1.i", "1\n");
	expect_program("", "-P -std=iso9899:1990 in_std.c out_s2.i", 0, "out_s2.i", "1\n");
	expect_program("", "-P -std=ansi in_std.c out_s3.i", 0, "out_s3.i", "1\n");

	/* -std= selects the edition: __STDC_VERSION__ follows it, and the GNU names select the same editions. */
	expect_program("", "-P -std=c99 in_stdver.c out_s4.i", 0, "out_s4.i", "199901L\n");
	expect_program("", "-P -std=c11 in_stdver.c out_s5.i", 0, "out_s5.i", "201112L\n");
	expect_program("", "-P -std=c17 in_stdver.c out_s6.i", 0, "out_s6.i", "201710L\n");
	expect_program("", "-P -std=c23 in_stdver.c out_s7.i", 0, "out_s7.i", "202311L\n");
	expect_program("", "-P -std=gnu99 in_stdver.c out_s8.i", 0, "out_s8.i", "199901L\n");
	expect_program("", "-P -std=gnu17 in_stdver.c out_s9.i", 0, "out_s9.i", "201710L\n");
	expect_program("", "-P -std=gnu89 in_std.c out_s10.i", 0, "out_s10.i", "1\n");

	/* -ffreestanding makes __STDC_HOSTED__ 0 in every edition; the last of it and -fhosted wins. */
	expect_program("", "-P in_hosted.c out_h1.i", 0, "out_h1.i", "1\n");
	expect_program("", "-P -ffreestanding in_hosted.c out_h2.i", 0, "out_h2.i", "0\n");
	expect_program("", "-P -std=c17 -ffreestanding in_hosted.c out_h3.i", 0, "out_h3.i", "0\n");
	expect_program("", "-P -ffreestanding -fhosted in_hosted.c out_h4.i", 0, "out_h4.i", "1\n");
	expect_program("", "-P -fhosted -ffreestanding in_hosted.c out_h5.i", 0, "out_h5.i", "0\n");
	expect_program("", "-P -Wp,-ffreestanding in_hosted.c out_h6.i", 0, "out_h6.i", "0\n");

	/* -fopenmp and -fno-openmp are accepted, the last winning; as in cc, -fopenmp has no effect while the OpenMP switch is off. */
	expect_program("", "-P in_openmp.c out_o1.i", 0, "out_o1.i", "no_omp\n");
	expect_program("", "-P -fopenmp in_openmp.c out_o2.i", 0, "out_o2.i", PP_OPENMP_ENABLED != 0 ? "omp\n" : "no_omp\n");
	expect_program("", "-P -fopenmp -fno-openmp in_openmp.c out_o3.i", 0, "out_o3.i", "no_omp\n");
	expect_program("", "-P -fno-openmp -fopenmp in_openmp.c out_o4.i", 0, "out_o4.i", PP_OPENMP_ENABLED != 0 ? "omp\n" : "no_omp\n");
	expect_program("", "-P -Wp,-fopenmp in_openmp.c out_o5.i", 0, "out_o5.i", PP_OPENMP_ENABLED != 0 ? "omp\n" : "no_omp\n");

	/* -ansi is -std=c89, and the last of it and -std= wins. */
	expect_program("", "-P -std=c99 -ansi in_stdver.c out_an1.i", 0, "out_an1.i", "__STDC_VERSION__\n");
	expect_program("", "-P -ansi -std=c99 in_stdver.c out_an2.i", 0, "out_an2.i", "199901L\n");

	/* An ISO name of -std= and -ansi define __STRICT_ANSI__ as 1, the last of them and -std= deciding; a GNU name, no option and -undef leave it out, and -U cancels it. */
	expect_program("", "-P in_strict.c out_sa1.i", 0, "out_sa1.i", "__STRICT_ANSI__ __STDC_VERSION__\n");
	expect_program("", "-P -ansi in_strict.c out_sa2.i", 0, "out_sa2.i", "1 __STDC_VERSION__\n");
	expect_program("", "-P -std=c89 in_strict.c out_sa3.i", 0, "out_sa3.i", "1 __STDC_VERSION__\n");
	expect_program("", "-P -std=c17 in_strict.c out_sa4.i", 0, "out_sa4.i", "1 201710L\n");
	expect_program("", "-P -std=iso9899:2024 in_strict.c out_sa5.i", 0, "out_sa5.i", "1 202311L\n");
	expect_program("", "-P -std=gnu89 in_strict.c out_sa6.i", 0, "out_sa6.i", "__STRICT_ANSI__ __STDC_VERSION__\n");
	expect_program("", "-P -std=gnu17 in_strict.c out_sa7.i", 0, "out_sa7.i", "__STRICT_ANSI__ 201710L\n");
	expect_program("", "-P -ansi -std=gnu99 in_strict.c out_sa8.i", 0, "out_sa8.i", "__STRICT_ANSI__ 199901L\n");
	expect_program("", "-P -std=gnu99 -ansi in_strict.c out_sa9.i", 0, "out_sa9.i", "1 __STDC_VERSION__\n");
	expect_program("", "-P -undef -ansi in_strict.c out_sa10.i", 0, "out_sa10.i", "__STRICT_ANSI__ __STDC_VERSION__\n");
	expect_program("", "-P -ansi -U __STRICT_ANSI__ in_strict.c out_sa11.i", 0, "out_sa11.i", "__STRICT_ANSI__ __STDC_VERSION__\n");
	expect_program("", "-P -std=c99 -D __STRICT_ANSI__=7 in_strict.c out_sa12.i", 0, "out_sa12.i", "7 199901L\n");

	/* Two slashes divide in ISO C90 as named and start a comment everywhere else. */
	expect_program("", "-P in_slashes.c out_sl1.i", 0, "out_sl1.i", "a\n+ c\n");
	expect_program("", "-P -std=gnu89 in_slashes.c out_sl2.i", 0, "out_sl2.i", "a\n+ c\n");
	expect_program("", "-P -std=c89 in_slashes.c out_sl3.i", 0, "out_sl3.i", "a / b\n+ c\n");
	expect_program("", "-P -ansi in_slashes.c out_sl4.i", 0, "out_sl4.i", "a / b\n+ c\n");
	expect_program("", "-P -std=c99 in_slashes.c out_sl5.i", 0, "out_sl5.i", "a\n+ c\n");

	/* The -f, -W, -O and -g words of a compiler and -E are accepted and change nothing. */
	expect_program("", "-P -E -Wall -Wextra -Wunknown-pragmas -Wno-error -W -fPIC -fno-common -fbogus -O -O2 -Os -g -g3 -gdwarf-4 in.c out_ig1.i", 0, "out_ig1.i", "int x;\n5\n");
	expect_program("", "-P -Wp,-Wall,-O2,-fPIC,-E in.c out_ig2.i", 0, "out_ig2.i", "int x;\n5\n");

	/* -Werror makes a warning an error, status 1, and the text is still written. */
	expect_program("", "-P in_redefine.c out_we1.i", 0, "out_we1.i", "2\n");
	expect_program("", "-P -Werror in_redefine.c out_we2.i", 1, "out_we2.i", "2\n");

	/* SOURCE_DATE_EPOCH gives the translation time in UTC: 0 is the first second of 1970, a year of days later is 1971. */
	expect_program("SOURCE_DATE_EPOCH=0", "-P in_date.c out_e1.i", 0, "out_e1.i", "\"Jan  1 1970\" \"00:00:00\"\n");
	expect_program("SOURCE_DATE_EPOCH=31536000", "-P in_date.c out_e2.i", 0, "out_e2.i", "\"Jan  1 1971\" \"00:00:00\"\n");

	/* A value that is not a count of seconds is ignored with a warning: the run succeeds and the date is the clock's. */
	check_ignored_epoch("SOURCE_DATE_EPOCH=abc", "out_e3.i");
	check_ignored_epoch("SOURCE_DATE_EPOCH=99999999999999999999999", "out_e4.i");
	check_ignored_epoch("SOURCE_DATE_EPOCH=", "out_e5.i");
	check_ignored_epoch("SOURCE_DATE_EPOCH=12x", "out_e6.i");
}

/*
 * Checks the @file arguments of the cpp program: options, their arguments and operands, a file in a file, and the ones that cannot be used.
 */
static void
check_program_response_files(void)
{
	/* The options and the input come from the file, and an option of a file in the file. */
	tree_write("rf_all", "-P '-DX=a b'\n@rf_target in_define.c\n");
	tree_write("rf_target", "-target x86_64");
	tree_write("rf_output", "out_rf2.i");
	tree_write("rf_define", "in_define.c");
	expect_program("", "@rf_all out_rf1.i", 0, "out_rf1.i", "a b 1 __aarch64__\n");

	/* The argument of an option and an operand behind -- are read too. */
	expect_program("", "-P -target x86_64 -DX=3 -o @rf_output -- @rf_define", 0, "out_rf2.i", "3 1 __aarch64__\n");

	/* The names of the files of a rule live as long as the run. */
	tree_write("rf_rule", "-P -MD -MF out_rf3.d -MT rule in_define.c out_rf3.i");
	tree_write("out_rf3.d", "<not written>\n");
	expect_program("", "@rf_rule", 0, "out_rf3.i", NULL);
	check_text_file("out_rf3.d", "rule: in_define.c\n");

	/* A file that is not there is an operand of that name, which cannot be read; one of that name that is there is the input. */
	expect_program("", "-P @rf_none out_rf4.i", 1, "out_rf4.i", "<not written>\n");
	tree_write("@rf_text", "int at;\n");
	expect_program("", "-P @rf_text out_rf5.i", 0, "out_rf5.i", "int at;\n");

	/* One that names itself, and a directory, are usage errors, and nothing is written. */
	tree_write("rf_self", "@rf_self");
	expect_program("", "-P @rf_self in_define.c out_rf6.i", 2, "out_rf6.i", "<not written>\n");
	expect_program("", "-P @. in_define.c out_rf7.i", 2, "out_rf7.i", "<not written>\n");
}

/*
 * Checks that an unusable SOURCE_DATE_EPOCH is ignored: the run succeeds and the date is not the epoch's.
 */
static void
check_ignored_epoch(
	const char *environment,
	const char *output_name)
{
	char result[OUTPUT_MAX];
	char arguments[PATH_MAX_TEST];
	int status;

	/* Runs the program with the bad value and a fresh output file. */
	tree_write(output_name, "<not written>\n");
	sprintf(arguments, "-P in_date.c %s", output_name);
	status = run_cpp_environment(environment, arguments);
	CHECK_I64(status, 0);

	/* The text is a date and a time of the clock (not the first of 1970, which a value of 0 or a parse of "12" could give). */
	read_text_file(output_name, result, sizeof(result));
	CHECK(strstr(result, "1970") == NULL);
	CHECK(strstr(result, "<not written>") == NULL);
}

/*
 * Checks -o, -imacros, -undef, -dM and -C.
 */
static void
check_program_extra_options(void)
{
	/* -o names the output as the second operand does, in one word or two; naming it twice or without a word is a usage error. */
	expect_program("", "-P -o out_o1.i in.c", 0, "out_o1.i", "int x;\n5\n");
	expect_program("", "-P -oout_o2.i in.c", 0, "out_o2.i", "int x;\n5\n");
	expect_program("", "-P in.c x_o3.i -o y_o3.i", 2, NULL, NULL);
	expect_program("", "-P in.c -o", 2, NULL, NULL);

	/* -imacros keeps the macros of the file, and of what it includes, and none of their text. */
	expect_program("", "-P -imacros in_macros.h in_imacros.c out_im1.i", 0, "out_im1.i", "9 4 end\n");
	expect_program("", "-P -imacros in_macros.h in_imacros.c -imacros in_nested.h out_im2.i", 0, "out_im2.i", "9 4 end\n");
	expect_program("", "-P in_imacros.c -imacros", 2, NULL, NULL);
	expect_program("", "-P -imacros nosuch.h in_imacros.c out_im3.i", 1, NULL, NULL);
	expect_program("", "-P -M -imacros in_macros.h in_imacros.c out_im4.i", 0, "out_im4.i", "in_imacros.o: in_imacros.c \\\n in_macros.h \\\n in_nested.h\n");

	/* -undef leaves __STDC__ and the standard's own macros, and drops the macros of the target and of the compiler. */
	expect_program("", "-P in_zed.c out_u1.i", 0, "out_u1.i", "1 1 0 __ZEDBSD_CC__ 1\n");
	expect_program("", "-P -undef in_zed.c out_u2.i", 0, "out_u2.i", "__ZEDBSD__ __ZCC__ __ZCC_MAJOR__ __ZEDBSD_CC__ 1\n");
	expect_program("", "-P -undef -std=c99 in_stdver.c out_u3.i", 0, "out_u3.i", "199901L\n");

	/* The prefixes of symbol and register names are empty on ELF, and -undef leaves them out. */
	expect_program("", "-P in_prefix.c out_u4.i", 0, "out_u4.i", "name rax\n");
	expect_program("", "-P -undef in_prefix.c out_u5.i", 0, "out_u5.i", "__USER_LABEL_PREFIX__name __REGISTER_PREFIX__rax\n");

	/* -dM writes the macros defined at the end in place of the text. */
	expect_program("", "-undef -dM in_empty.c out_dm1.i", 0, "out_dm1.i", "#define __STDC__ 1\n#define __STDC_HOSTED__ 1\n");
	expect_program("", "-undef -std=c99 -dM in_dump.c out_dm2.i", 0, "out_dm2.i",
	    "#define __STDC__ 1\n#define __STDC_VERSION__ 199901L\n#define __STDC_HOSTED__ 1\n#define E \n#define F(a,b) a ## b\n#define G(x,...) x\n#define H __FILE__ + 2\n");
	expect_program("", "-undef -dM -D D1=3 -U D2 in_empty.c out_dm3.i", 0, "out_dm3.i", "#define __STDC__ 1\n#define __STDC_HOSTED__ 1\n#define D1 3\n");

	/* -C keeps the comments of a line of text, and drops the one in a directive. */
	expect_program("", "-P -C in_keep1.c out_k1.i", 0, "out_k1.i", "int a; /* c */\n1\n");
	expect_program("", "-P in_keep1.c out_k1a.i", 0, "out_k1a.i", "int a;\n1\n");

	/* A comment of several lines keeps the line numbers of what follows it. */
	expect_program("", "-C in_keep2.c out_k2.i", 0, "out_k2.i", "# 1 \"in_keep2.c\"\n/* a\nb */ x\ny\n");

	/* A number sign after a comment at the start of a line is still a directive, and its macro is defined. */
	expect_program("", "-P -C in_keep3.c out_k3.i", 0, "out_k3.i", "/* l */\n3\n");

	/* A comment in the arguments of a call stays in the argument, a line comment of C99 written as a block comment. */
	expect_program("", "-P -C -std=c99 in_keep4.c out_k4.i", 0, "out_k4.i", "[a /* c */ b]\n");

	/* A comment does not run into the slash before it, and keeps a name from being a call. */
	expect_program("", "-P -C in_keep5.c out_k5.i", 0, "out_k5.i", "/ /*k*/\n");
	expect_program("", "-P -C in_keep6.c out_k6.i", 0, "out_k6.i", "f /*c*/ (1)\n");

	/* A comment at the end of an operand of ## is white space, so the join is as without -C; one away from the operator stays. */
	expect_program("", "-P -C -std=c2x in_keep7.c out_k7.i", 0, "out_k7.i", "a2 3b /*g*/ c4\np 1 xq\n");

	/* An argument of comments alone is empty, as without -C: the "()" of a macro with no parameters, __VA_OPT__, and the C90 diagnostic. */
	expect_program("", "-P -C -std=c2x in_keep8.c out_k8.i", 0, "out_k8.i", "z [1] [1 y]\n</*c*/>\n");
	expect_program("", "-P -C -std=c89 -pedantic-errors in_keep9.c out_k9.i", 1, NULL, NULL);

	/* The rule takes the place of the macros with -M. */
	expect_program("", "-P -M -dM in.c out_dm4.i", 0, "out_dm4.i", "in.o: in.c\n");
}

/*
 * Checks -dD, -dN, -dU, -dI and -CC.
 */
static void
check_program_dump_options(void)
{
	/* -dD writes the predefined macros first, then each #define and #undef where it stands; a #define of several lines is one line, and the lines after it keep their numbers. */
	expect_program("", "-P -undef -dD in_dd.c out_dd1.i", 0, "out_dd1.i",
	    "#define __STDC__ 1\n#define __STDC_HOSTED__ 1\n#define A 1\n#undef A\n#undef Q\n#define M(a,b) a + b\n1 + 2\nx\n");
	expect_program("", "-undef -dD in_dd.c out_dd2.i", 0, "out_dd2.i",
	    "# 1 \"<built-in>\"\n#define __STDC__ 1\n#define __STDC_HOSTED__ 1\n# 1 \"in_dd.c\"\n#define A 1\n#undef A\n#undef Q\n#define M(a,b) a + b\n\n\n1 + 2\nx\n");

	/* -dN writes the names only, with nothing after them. */
	expect_program("", "-P -undef -dN in_dd.c out_dn1.i", 0, "out_dn1.i",
	    "#define __STDC__\n#define __STDC_HOSTED__\n#define A\n#undef A\n#undef Q\n#define M\n1 + 2\nx\n");

	/* -dI writes each #include line, with the name it came to, before the text of the file. */
	expect_program("", "-P -dI in_di.c out_di1.i", 0, "out_di1.i", "#include \"in_dih.h\"\nint h;\n#include \"in_dih.h\"\nint h;\nz\n");

	/* The letters may be one word, and both are in effect. */
	expect_program("", "-P -undef -dDI in_di2.c out_di2.i", 0, "out_di2.i",
	    "#define __STDC__ 1\n#define __STDC_HOSTED__ 1\n#define HH \"in_dih.h\"\n#include \"in_dih.h\"\nint h;\n");

	/* -dU writes a #define once, after the line that first uses it, and once more after a redefinition; a #undef for a name tested while undefined, once; nothing for an undefined name of an #if or for a function-like name without a parenthesis. */
	expect_program("", "-P -undef -dU in_du.c out_du1.i", 0, "out_du1.i",
	    "#undef N\nint a = 1 + 1;\n#define A 1\nint b = 2;\n#define A 2\nint c = C;\n");

	/* The last of M, D, N and U is the one in effect. */
	expect_program("", "-P -undef -dU -dD in_dd.c out_dd3.i", 0, "out_dd3.i",
	    "#define __STDC__ 1\n#define __STDC_HOSTED__ 1\n#define A 1\n#undef A\n#undef Q\n#define M(a,b) a + b\n1 + 2\nx\n");

	/* -CC keeps the comment of a #define in the replacement list, and a #if on such a macro still reads it as white space. */
	expect_program("", "-P -CC -std=c99 in_cc1.c out_cc1.i", 0, "out_cc1.i", "yes\n1 2 /* g */\ncd\n");
	expect_program("", "-P -undef -std=c99 -CC -dD in_cc2.c out_cc2.i", 0, "out_cc2.i",
	    "#define __STDC__ 1\n#define __STDC_VERSION__ 199901L\n#define __STDC_HOSTED__ 1\n#define V 1 /* v */\n1 /* v */\n");
	expect_program("", "-P -undef -std=c99 -C -dD in_cc2.c out_cc3.i", 0, "out_cc3.i",
	    "#define __STDC__ 1\n#define __STDC_VERSION__ 199901L\n#define __STDC_HOSTED__ 1\n#define V 1\n1\n");

	/* A #define of a comment that runs over lines is written whole, and the lines after it keep their numbers without a new marker. */
	expect_program("", "-undef -std=c99 -CC -dD in_cc3.c out_cc4.i", 0, "out_cc4.i",
	    "# 1 \"<built-in>\"\n#define __STDC__ 1\n#define __STDC_VERSION__ 199901L\n#define __STDC_HOSTED__ 1\n# 1 \"in_cc3.c\"\n#define X 1 /* a\n b */ + 2\n\nint a;\n");

	/* -dU writes the #define of a macro at the start of a line after the line of its use, with and without line markers. */
	expect_program("", "-P -undef -dU in_du2.c out_du2.i", 0, "out_du2.i", "1;\n#define A 1\nint b = 2;\n#define F(x) x\n");
	expect_program("", "-undef -dU in_du2.c out_du3.i", 0, "out_du3.i", "# 3 \"in_du2.c\"\n1;\n#define A 1\n# 4 \"in_du2.c\"\nint b = 2;\n#define F(x) x\n");

	/* A letter that is not known, and -d without letters, are usage errors. */
	expect_program("", "-dZ in.c", 2, NULL, NULL);
	expect_program("", "-d in.c", 2, NULL, NULL);
}

/*
 * Checks the make rules of -M, -MM, -MD, -MMD and their companions, and -Wp,.
 */
static void
check_program_rules(void)
{
	/* -MD writes the rule next to the output, the header on a continued line; the text is still written. */
	expect_program("", "-P -nostdinc -I . -MD in_include.c out_m1.i", 0, "out_m1.i", "int h;\n");
	check_text_file("out_m1.d", "in_include.o: in_include.c \\\n a.h\n");

	/* With the standard output, the rule goes to the input's name in the current directory. */
	expect_program("", "-P -nostdinc -I . -MD in_include.c > out_m2.i", 0, "out_m2.i", "int h;\n");
	check_text_file("in_include.d", "in_include.o: in_include.c \\\n a.h\n");

	/* -MMD leaves the system headers out. */
	expect_program("", "-P -nostdinc -isystem . -MMD in_include.c out_m3.i", 0, "out_m3.i", "int h;\n");
	check_text_file("out_m3.d", "in_include.o: in_include.c\n");
	expect_program("", "-P -nostdinc -isystem . -MD in_include.c out_m3a.i", 0, "out_m3a.i", "int h;\n");
	check_text_file("out_m3a.d", "in_include.o: in_include.c \\\n a.h\n");

	/* -M writes the rule in place of the text. */
	expect_program("", "-P -nostdinc -I . -M in_include.c out_m4.i", 0, "out_m4.i", "in_include.o: in_include.c \\\n a.h\n");
	expect_program("", "-P -nostdinc -isystem . -MM in_include.c out_m4a.i", 0, "out_m4a.i", "in_include.o: in_include.c\n");

	/* -MF names the file of the rule; -MD with -MF - writes the rule after the text on the standard output. */
	expect_program("", "-P -nostdinc -I . -MD -MF out_m5.dep in_include.c out_m5.i", 0, "out_m5.i", "int h;\n");
	check_text_file("out_m5.dep", "in_include.o: in_include.c \\\n a.h\n");
	expect_program("", "-P -nostdinc -I . -MD -MF - in_include.c > out_m5a.i", 0, "out_m5a.i", "int h;\nin_include.o: in_include.c \\\n a.h\n");

	/* -MT is written as it is, -MQ escapes what make reads, and each of them may be repeated. */
	expect_program("", "-P -nostdinc -M -MT 'a$b' in.c out_m6.i", 0, "out_m6.i", "a$b: in.c\n");
	expect_program("", "-P -nostdinc -M -MQ 'a$b' in.c out_m7.i", 0, "out_m7.i", "a$$b: in.c\n");
	expect_program("", "-P -nostdinc -M -MT x -MQ 'y z' -MF out_m8.dep in.c out_m8.i", 0, "out_m8.dep", "x y\\ z: in.c\n");

	/* -MP adds an empty rule for each header. */
	expect_program("", "-P -nostdinc -I . -M -MP in_include.c out_m9.i", 0, "out_m9.i", "in_include.o: in_include.c \\\n a.h\na.h:\n");

	/* The standard input has no source to list, and its target is "-". */
	expect_program("", "-P -nostdinc -I . -M < in_include.c > out_m10.i", 0, "out_m10.i", "-: \\\n a.h\n");

	/* -Wp, carries out its words as options; the word after -MD that is not an option names the file. */
	expect_program("", "-P -target x86_64 -Wp,-MD,out_w1.d,-DX=1 in_define.c out_w1.i", 0, "out_w1.i", "1 1 __aarch64__\n");
	check_text_file("out_w1.d", "in_define.o: in_define.c\n");
	expect_program("", "-P -target x86_64 -Wp,-D,X=2 in_define.c out_w2.i", 0, "out_w2.i", "2 1 __aarch64__\n");
	expect_program("", "-P -Wp, in.c out_w3.i", 0, "out_w3.i", "int x;\n5\n");
}

/*
 * Checks the cpp program's assembler mode: the -x option, the suffix .S and the lower-case .s.
 */
static void
check_program_assembler(void)
{
	/* -x assembler-with-cpp drops the comment line. */
	expect_program("", "-P -x assembler-with-cpp in_asm.S out_a1.i", 0, "out_a1.i", ".globl start\nmovq %rsp, %r12\n");

	/* The suffix .S alone chooses the assembler mode. */
	expect_program("", "-P in_asm.S out_a2.i", 0, "out_a2.i", ".globl start\nmovq %rsp, %r12\n");

	/* The lower-case .s does not: the number sign line is an unknown directive, an error (the text is still written). */
	expect_program("", "-P in_asm_lower.s out_a3.i", 1, "out_a3.i", ".globl start\n");

	/* -x c turns the assembler mode off for a .S file, so its comment line is an error. */
	expect_program("", "-P -x c in_asm.S out_a4.i", 1, "out_a4.i", NULL);

	/* -x assembler-with-cpp turns it on for a .s file. */
	expect_program("", "-P -x assembler-with-cpp in_asm_lower.s out_a5.i", 0, "out_a5.i", ".globl start\n");

	/* -x none goes back to the suffix. */
	expect_program("", "-P -x assembler-with-cpp -x none in_asm_lower.s out_a6.i", 1, "out_a6.i", NULL);
}

/*
 * Checks the cpp program's exit status 2 for each kind of usage error, and the words that are not errors.
 */
static void
check_program_errors(void)
{
	/* An option the program does not have, also one that starts as an ignored option does (-E is a whole word). */
	expect_program("", "-bogus in.c out_u.i", 2, NULL, NULL);
	expect_program("", "-Efoo in.c out_u.i", 2, NULL, NULL);

	/* Three operands. */
	expect_program("", "in.c out_u.i extra", 2, NULL, NULL);

	/* An option that needs an argument and has none. */
	expect_program("", "in.c -I", 2, NULL, NULL);
	expect_program("", "in.c -x", 2, NULL, NULL);
	expect_program("", "in.c -target", 2, NULL, NULL);

	/* A target the tools do not have. */
	expect_program("", "-target nosuch in.c out_u.i", 2, NULL, NULL);

	/* A standard that does not exist. */
	expect_program("", "-std=c2y in.c out_u.i", 2, NULL, NULL);
	expect_program("", "-std=gnu in.c out_u.i", 2, NULL, NULL);

	/* The options of -M that need an argument and have none, and a -Wp, word that is not an option. */
	expect_program("", "in.c -MF", 2, NULL, NULL);
	expect_program("", "in.c -MT", 2, NULL, NULL);
	expect_program("", "in.c -MQ", 2, NULL, NULL);
	expect_program("", "-Wp,foo in.c out_u.i", 2, NULL, NULL);
	expect_program("", "-Wp,-include in.c out_u.i", 2, NULL, NULL);

	/* A language the program does not know. */
	expect_program("", "-x c++ in.c out_u.i", 2, NULL, NULL);

	/* "--" ends the options: the word after it is an operand even if it starts with a minus. */
	expect_program("", "-P -- -dash.c out_dd.i", 0, "out_dd.i", "int d;\n");
}

/*
 * Checks the traditional mode of the cpp program: text lines read as text, and macros that replace inside quotes.
 */
static void
check_program_traditional(void)
{
	/* White space stays as written, tabs too. */
	tree_write("in_tr1.c", "Does cpp preserve   \"whitespace\"?\na\ttab\n");
	expect_program("", "-P -traditional in_tr1.c out_t1.i", 0, "out_t1.i", "Does cpp preserve   \"whitespace\"?\na\ttab\n");
	expect_program("", "-P -traditional-cpp in_tr1.c out_t1b.i", 0, "out_t1b.i", "Does cpp preserve   \"whitespace\"?\na\ttab\n");

	/* A comment goes with nothing in its place, so it joins what it stands between. */
	tree_write("in_tr2.c", "#define cat(a,b) a/**/b\ncat(ab,cd) x/**/y\n");
	expect_program("", "-P -traditional in_tr2.c out_t2.i", 0, "out_t2.i", "abcd xy\n");

	/* A parameter is replaced inside quotes, and the comment of an argument is gone. */
	tree_write("in_tr3.c", "#define str(x) \"x\"\nstr(/* c */some text )\n");
	expect_program("", "-P -traditional in_tr3.c out_t3.i", 0, "out_t3.i", "\"some text \"\n");

	/* A quote not closed on its line is no error. */
	tree_write("in_tr4.c", "don't\nnext\n");
	expect_program("", "-P -traditional in_tr4.c out_t4.i", 0, "out_t4.i", "don't\nnext\n");

	/* # and ## are not operators. */
	tree_write("in_tr5.c", "#define st(x) #x\n#define pa(a,b) a##b\nst(q) pa(x,y)\n");
	expect_program("", "-P -traditional in_tr5.c out_t5.i", 0, "out_t5.i", "#q x##y\n");

	/* Only a '#' in the first column begins a directive, in a taken group and in a skipped one. */
	tree_write("in_tr6.c", "  #define IND 1\nIND\n");
	expect_program("", "-P -traditional in_tr6.c out_t6.i", 0, "out_t6.i", "  #define IND 1\nIND\n");
	tree_write("in_tr7.c", "#if 0\n  #endif\n#endif\nz\n");
	expect_program("", "-P -traditional in_tr7.c out_t7.i", 0, "out_t7.i", "z\n");

	/* __STDC__ is not defined, and the other predefined macros are the same. */
	tree_write("in_tr8.c", "__STDC__\n");
	expect_program("", "-P -traditional in_tr8.c out_t8.i", 0, "out_t8.i", "__STDC__\n");
	tree_write("in_tr9.c", "\n");
	expect_program("", "-undef -traditional -dM in_tr9.c out_t9.i", 0, "out_t9.i", "#define __STDC_HOSTED__ 1\n");

	/* // is no comment, whatever the standard. */
	tree_write("in_tr10.c", "x // y\n");
	expect_program("", "-P -std=c99 -traditional in_tr10.c out_t10.i", 0, "out_t10.i", "x // y\n");

	/* A replacement that ends in an open quote goes on into the text after it. */
	tree_write("in_tr11.c", "#define A 1\n#define open \"u\nopen here\" A\n");
	expect_program("", "-P -traditional in_tr11.c out_t11.i", 0, "out_t11.i", "\"u here\" 1\n");

	/* The arguments of a call keep their white space, a new-line is a space, a quote hides its comma, and the parenthesis may be on the next line. */
	tree_write("in_tr12.c", "#define h(x) [x]\nh( a\n  b )  after\n");
	expect_program("", "-P -traditional in_tr12.c out_t12.i", 0, "out_t12.i", "[ a   b ]  after\n");
	tree_write("in_tr13.c", "#define two(a,b) <a|b>\ntwo('x,y', z)\n");
	expect_program("", "-P -traditional in_tr13.c out_t13.i", 0, "out_t13.i", "<'x,y'| z>\n");
	tree_write("in_tr14.c", "#define h(x) [x]\nh\n(z)\n");
	expect_program("", "-P -traditional in_tr14.c out_t14.i", 0, "out_t14.i", "[z]\n");

	/* The comments outside a replacement list are not part of it. */
	tree_write("in_tr15.c", "#define X 1 /* x */\nX|\n");
	expect_program("", "-P -traditional in_tr15.c out_t15.i", 0, "out_t15.i", "1|\n");

	/* A variadic macro is an error; a macro that names itself is left as it stands. */
	tree_write("in_tr16.c", "#define V(x,...) x\n");
	expect_program("", "-P -std=c99 -traditional in_tr16.c out_t16.i", 1, NULL, NULL);
	tree_write("in_tr17.c", "#define self self+1\nself\n");
	expect_program("", "-P -traditional in_tr17.c out_t17.i", 0, "out_t17.i", "self+1\n");

	/* A trigraph is not replaced. */
	tree_write("in_tr18.c", "a ?\?= b\n");
	expect_program("", "-P -traditional in_tr18.c out_t18.i", 0, "out_t18.i", "a ?\?= b\n");

	/* In assembler text the number sign line is a comment, and the tab stays. */
	tree_write("in_tr19.S", "# comment\n\tmovq %rsp, %r12\n");
	expect_program("", "-P -x assembler-with-cpp -traditional in_tr19.S out_t19.i", 0, "out_t19.i", "\tmovq %rsp, %r12\n");

	/* -dM writes the replacement list as it was written. */
	tree_write("in_tr20.c", "#define F(a,b) a/**/b\n");
	expect_program("", "-undef -traditional -dM in_tr20.c out_t20.i", 0, "out_t20.i", "#define __STDC_HOSTED__ 1\n#define F(a,b) a/**/b\n");
}

/*
 * Checks named variable parameters "a..." and the comma of ", ## a" through the cpp program.
 */
static void
check_program_named_variadic(void)
{
	/* A macro whose only parameter is variable keeps the comma of an empty list in ISO C as named, and drops it otherwise; H has a named parameter, so its comma goes away either way. */
	tree_write("in_va1.c", "#define P(a...) p(0, ## a)\n#define H(x, a...) h(x, ## a)\nP() H(1)\n");
	expect_program("", "-P -std=c17 in_va1.c out_va1.i", 0, "out_va1.i", "p(0,) h(1)\n");
	expect_program("", "-P -std=c89 in_va1.c out_va2.i", 0, "out_va2.i", "p(0,) h(1)\n");
	expect_program("", "-P -std=c23 in_va1.c out_va3.i", 0, "out_va3.i", "p(0,) h(1)\n");
	expect_program("", "-P -std=gnu17 in_va1.c out_va4.i", 0, "out_va4.i", "p(0) h(1)\n");
	expect_program("", "-P in_va1.c out_va5.i", 0, "out_va5.i", "p(0) h(1)\n");

	/* -dM and -dD write the named parameter with its dots. */
	tree_write("in_va2.c", "#define F(a...) f(a)\n#define G(x, a...) g(x , ## a)\n");
	expect_program("", "-undef -dM in_va2.c out_va6.i", 0, "out_va6.i", "#define __STDC__ 1\n#define __STDC_HOSTED__ 1\n#define F(a...) f(a)\n#define G(x,a...) g(x , ## a)\n");
	expect_program("", "-P -undef -dD in_va2.c out_va7.i", 0, "out_va7.i", "#define __STDC__ 1\n#define __STDC_HOSTED__ 1\n#define F(a...) f(a)\n#define G(x,a...) g(x , ## a)\n");

	/* -D defines a named variable parameter too. */
	tree_write("in_va3.c", "F(1,2) F()\n");
	expect_program("", "-P -D 'F(a...)=f(0,##a)' in_va3.c out_va8.i", 0, "out_va8.i", "f(0,1,2) f(0)\n");

	/* The traditional mode has no variadic macros, named ones neither. */
	tree_write("in_va4.c", "#define F(a...) f(a)\n");
	expect_program("", "-P -traditional in_va4.c out_va9.i", 1, NULL, NULL);

	/* -C keeps a comment of the argument that follows the comma. */
	tree_write("in_va5.c", "#define G(x, a...) g(x, ## a)\nG(1,/*t*/2)\n");
	expect_program("", "-P -C in_va5.c out_va10.i", 0, "out_va10.i", "g(1,/*t*/2)\n");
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
	check_program_extra_options();
	check_program_dump_options();
	check_program_response_files();
	check_program_rules();
	check_program_assembler();
	check_program_errors();
	check_program_traditional();
	check_program_named_variadic();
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
