/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of #embed, __has_embed and __VA_OPT__ ([C23] 6.10.4,
 * 6.10.2, 6.10.5.1).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"


/*
 * The most tokens one run records, the longest text and diagnostic a result
 * keeps, the longest path of the resource tree, and the most tokens one run
 * reads before it is judged not to end.
 */
#define RUN_TEXT_MAX	8192
#define RUN_DIAG_MAX	2048
#define PATH_MAX_TEST	512
#define RUN_GUARD	20000
#define KIND_MAX	16

/*
 * What one run is told: the standard, the text, and the switches of the
 * preprocessor.  stop_after, when not 0, ends the run after that many
 * tokens, which leaves the rest of an expansion unread; write_text asks for
 * the -E output instead of the tokens.
 */
struct run_config {
	enum pp_standard standard;
	const char *source;
	unsigned stop_after;
	int write_text;
	int system_directory;		/* the tree's sys directory is searched as a system directory */
};

/*
 * What one run produced: the kinds of the first tokens, their spellings
 * joined by one space (or the -E output), the counts of errors and warnings,
 * the text of the diagnostics, the headers and resources listed as
 * dependencies and the first of them.
 */
struct run_result {
	enum pp_token_kind kinds[KIND_MAX];
	unsigned flags[KIND_MAX];
	unsigned long lines[KIND_MAX];
	unsigned count;
	unsigned system_tokens;
	char text[RUN_TEXT_MAX];
	char diagnostics[RUN_DIAG_MAX];
	char first_dependency[PATH_MAX_TEST];
	unsigned long errors;
	unsigned long warnings;
	unsigned long dependencies;
	int finished;
};

/*
 * The directory the tests' resources live in: the temporary directory and a
 * private name made once.  The main file is named as if it were in it, and it
 * is searched for <...> names too.
 */
static char tree_root[PATH_MAX_TEST];

/*
 * The directory of the tree that holds the system headers of the tests, made
 * with the tree.
 */
static char system_root[PATH_MAX_TEST];

static void run_text(const struct run_config *config, struct run_result *result);
static void run_standard(enum pp_standard standard, const char *source, struct run_result *result);
static void expect_text(const struct run_result *result, const char *expected, unsigned long errors);
static void expect_c23(const char *source, const char *expected, unsigned long errors);
static void expect_if_value(const char *operand, int expected, unsigned long errors);
static void expect_diagnostic(const struct run_result *result, const char *text);
static void tree_path(char *out, size_t size, const char *relative);
static void tree_write(const char *relative, const void *contents, size_t size);
static void tree_setup(void);
static void nest_calls(char *out, size_t size, const char *head, const char *innermost, const char *tail);

/*
 * Runs config's text through the preprocessor and records what came out.
 */
static void
run_text(
	const struct run_config *config,
	struct run_result *result)
{
	struct pp_options options;
	struct zc_diag diag;
	struct pp_state *pp;
	struct pp_token token;
	struct zc_buf out;
	const struct zc_vec *dependencies;
	const struct pp_dependency *dependency;
	const char **slot;
	char name[PATH_MAX_TEST];
	FILE *stream;
	char *text;
	size_t length;
	size_t used;
	size_t read_count;
	unsigned guard;
	int status;

	memset(result, 0, sizeof(*result));

	/* Starts from options with no target and no standard header directory; the resource tree is searched for <...> names. */
	pp_options_init(&options, NULL);
	options.standard_dir = NULL;
	options.standard = config->standard;
	slot = zc_vec_push(&options.include_dirs);
	*slot = tree_root;
	if (config->system_directory != 0) {
		slot = zc_vec_push(&options.system_dirs);
		*slot = system_root;
	}

	CHECK(strlen(tree_root) + 8 < sizeof(name));
	strcpy(name, tree_root);
	strcat(name, "/main.c");

	/* Sends the diagnostics to a scratch stream, where they are counted and read back. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);

	/* Opens the text, ended by a new-line, as a file. */
	length = strlen(config->source);
	text = zc_xmalloc(length + 2);
	memcpy(text, config->source, length);
	if (length == 0 || text[length - 1] != '\n') {
		text[length] = '\n';
		length++;
	}

	text[length] = '\0';
	pp = pp_open_memory(&options, name, text, length, &diag);
	free(text);
	CHECK(pp != NULL);

	/* Reads the run as the -E text when asked. */
	if (pp != NULL && config->write_text != 0) {
		zc_buf_init(&out);
		status = pp_write_text(pp, 0, &out);
		CHECK_I64(status, 0);
		CHECK(out.length < sizeof(result->text));
		if (out.length < sizeof(result->text)) {
			if (out.length > 0)
				memcpy(result->text, out.data, out.length);
			result->text[out.length] = '\0';
		}

		result->finished = 1;
		zc_buf_free(&out);
	}

	/* Otherwise reads token by token, joining the spellings with one space and bounding a run that does not end. */
	if (pp != NULL && config->write_text == 0) {
		used = 0;
		guard = 0;
		for (;;) {
			status = pp_next(pp, &token);
			if (status <= 0) {
				result->finished = 1;
				break;
			}

			guard++;
			if (guard > RUN_GUARD)
				break;
			if (config->stop_after != 0 && guard > config->stop_after)
				break;

			if (result->count < KIND_MAX) {
				result->kinds[result->count] = token.kind;
				result->flags[result->count] = token.flags;
				result->lines[result->count] = token.loc.line;
			}

			if ((token.flags & PP_TOKEN_SYSTEM_HEADER) != 0)
				result->system_tokens++;
			result->count++;

			if (used + token.length + 2 < sizeof(result->text)) {
				if (used > 0) {
					result->text[used] = ' ';
					used++;
				}

				memcpy(result->text + used, token.spelling, token.length);
				used += token.length;
				result->text[used] = '\0';
			}
		}
	}

	/* Counts the headers and resources the run listed as dependencies, and keeps the first one's path. */
	if (pp != NULL) {
		dependencies = pp_dependencies(pp);
		result->dependencies = dependencies->count;
		if (dependencies->count > 0) {
			dependency = zc_vec_at(dependencies, 0);
			CHECK(strlen(dependency->path) < sizeof(result->first_dependency));
			strncpy(result->first_dependency, dependency->path, sizeof(result->first_dependency) - 1);
		}
	}

	/* Records the counts and what the diagnostics wrote. */
	result->errors = diag.error_count;
	result->warnings = diag.warning_count;
	fflush(stream);
	rewind(stream);
	read_count = fread(result->diagnostics, 1, sizeof(result->diagnostics) - 1, stream);
	result->diagnostics[read_count] = '\0';

	/* Releases everything, with an expansion that was not read to its end. */
	if (pp != NULL)
		pp_close(pp);
	pp_options_free(&options);
	fclose(stream);
}

/* Runs a text under a standard with no other switch. */
static void
run_standard(
	enum pp_standard standard,
	const char *source,
	struct run_result *result)
{
	struct run_config config;

	/* Zero is the default of every switch. */
	memset(&config, 0, sizeof(config));
	config.standard = standard;
	config.source = source;
	run_text(&config, result);
}

/* Checks the joined text of a result and the count of errors. */
static void
expect_text(
	const struct run_result *result,
	const char *expected,
	unsigned long errors)
{
	/* A mismatch prints what the run said, to tell which expectation it was. */
	if (strcmp(result->text, expected) != 0 || result->errors != errors)
		printf("diagnostics:\n%s", result->diagnostics);

	/* The run must have come to its end, and said what the rules give. */
	CHECK_I64(result->finished, 1);
	CHECK_STR(result->text, expected);
	CHECK_U64(result->errors, errors);
}

/* Runs a text under C23 and checks its text and its error count. */
static void
expect_c23(
	const char *source,
	const char *expected,
	unsigned long errors)
{
	struct run_result result;

	/* Runs and compares. */
	run_standard(PP_STD_C23, source, &result);
	if (strcmp(result.text, expected) != 0 || result.errors != errors)
		printf("source: %s\n", source);
	expect_text(&result, expected, errors);
}

/* Checks that "#if __has_embed(operand) == expected" is true, or is the one error asked for. */
static void
expect_if_value(
	const char *operand,
	int expected,
	unsigned long errors)
{
	struct run_result result;
	char source[512];

	/* Writes a text that shows T for a true condition and F for a false one. */
	CHECK(strlen(operand) + 80 < sizeof(source));
	sprintf(source, "#define R \"r.bin\"\n#if __has_embed(%s) == %d\nT\n#else\nF\n#endif\n", operand, expected);

	/* A well formed operand gives T with no diagnostic; an error leaves the group not taken. */
	run_standard(PP_STD_C23, source, &result);
	if (errors == 0)
		expect_text(&result, "T", 0);
	else
		expect_text(&result, "F", errors);
	if (result.text[0] != 'T' && errors == 0)
		printf("operand: %s\n", operand);
}

/* Checks that the diagnostics of a result hold a text. */
static void
expect_diagnostic(
	const struct run_result *result,
	const char *text)
{
	/* Prints what was said when the text is missing. */
	if (strstr(result->diagnostics, text) == NULL)
		printf("diagnostics:\n%s", result->diagnostics);
	CHECK(strstr(result->diagnostics, text) != NULL);
}

/* Makes the path of a file of the resource tree. */
static void
tree_path(
	char *out,
	size_t size,
	const char *relative)
{
	size_t root_length;
	size_t relative_length;

	/* The path is the root, a slash and the relative name. */
	root_length = strlen(tree_root);
	relative_length = strlen(relative);
	CHECK(root_length + relative_length + 2 < size);
	memcpy(out, tree_root, root_length);
	out[root_length] = '/';
	memcpy(out + root_length + 1, relative, relative_length + 1);
}

/* Writes a file of the resource tree with the given bytes. */
static void
tree_write(
	const char *relative,
	const void *contents,
	size_t size)
{
	char path[PATH_MAX_TEST];
	int error;

	/* Writes the whole file at once. */
	tree_path(path, sizeof(path), relative);
	error = zc_file_write(path, contents, size, 0644);
	CHECK_I64(error, 0);
}

/*
 * Makes the resources the tests use, under the temporary directory.
 *
 *   r.bin      three bytes 41 00 FF
 *   empty.bin  no byte
 *   d.bin      eight bytes at the edges of the one-, two- and three-digit numbers
 *   big.bin    PP_EMBED_MAX_BYTES + 1 bytes, all 0 (a sparse file)
 *   exact.bin  PP_EMBED_MAX_BYTES bytes, all 0 (a sparse file)
 */
static void
tree_setup(void)
{
	static const unsigned char three[3] = { 0x41, 0x00, 0xff };
	static const unsigned char edges[8] = { 0x00, 0x09, 0x0a, 0x63, 0x64, 0x65, 0x7f, 0x80 };
	const char *temporary;
	char path[PATH_MAX_TEST];
	size_t length;
	FILE *stream;
	int status;

	/* The root is a private one, made afresh in the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	CHECK(length + 40 < sizeof(tree_root));
	strcpy(tree_root, temporary);
	strcpy(tree_root + length, "/zcc-test-pp-embed-XXXXXX");
	CHECK(mkdtemp(tree_root) != NULL);

	/* The system headers: one reads a resource, one defines a macro. */
	strcpy(system_root, tree_root);
	strcat(system_root, "/sys");
	CHECK_I64(mkdir(system_root, 0777), 0);
	tree_write("sys/e.h", "#embed <r.bin>\n", strlen("#embed <r.bin>\n"));
	tree_write("sys/v.h", "#define SV(...) #__VA_OPT__(a) __VA_OPT__(b) c\n", strlen("#define SV(...) #__VA_OPT__(a) __VA_OPT__(b) c\n"));

	/* A directory that is no search directory, with a resource and two headers that read it, by "" and by <>. */
	strcpy(path, tree_root);
	strcat(path, "/sub");
	CHECK_I64(mkdir(path, 0777), 0);
	tree_write("sub/only.bin", "Z", 1);
	tree_write("sub/q.h", "#embed \"only.bin\"\n", strlen("#embed \"only.bin\"\n"));
	tree_write("sub/a.h", "#embed <only.bin>\n", strlen("#embed <only.bin>\n"));

	/* The small resources. */
	tree_write("r.bin", three, sizeof(three));
	tree_write("empty.bin", "", 0);
	tree_write("d.bin", edges, sizeof(edges));

	/* The two large ones are made by extending a file, which costs no disk. */
	tree_path(path, sizeof(path), "big.bin");
	stream = fopen(path, "wb");
	CHECK(stream != NULL);
	if (stream != NULL) {
		status = ftruncate(fileno(stream), (off_t)PP_EMBED_MAX_BYTES + 1);
		CHECK_I64(status, 0);
		fclose(stream);
	}

	tree_path(path, sizeof(path), "exact.bin");
	stream = fopen(path, "wb");
	CHECK(stream != NULL);
	if (stream != NULL) {
		status = ftruncate(fileno(stream), (off_t)PP_EMBED_MAX_BYTES);
		CHECK_I64(status, 0);
		fclose(stream);
	}
}

static void test_embed_bytes(void);
static void test_embed_limit(void);
static void test_embed_prefix_suffix(void);
static void test_embed_errors(void);
static void test_embed_macro_name(void);
static void test_has_embed(void);
static void test_embed_in_initializer(void);
static void test_embed_dependency(void);
static void test_embed_too_large(void);
static void test_va_opt(void);


/* Writes head, 300 calls of the macro A nested in each other around innermost, and tail: more than the nesting an argument's expansion may have. */
static void
nest_calls(
	char *out,
	size_t size,
	const char *head,
	const char *innermost,
	const char *tail)
{
	size_t index;

	/* The text must fit: 600 characters for the calls and the parentheses. */
	CHECK(strlen(head) + strlen(innermost) + strlen(tail) + 700 < size);

	/* The head, the openings, the innermost text, the closings and the tail. */
	strcpy(out, head);
	for (index = 0; index < 300; index++)
		strcat(out, "A(");
	strcat(out, innermost);
	for (index = 0; index < 300; index++)
		strcat(out, ")");
	strcat(out, tail);
}

/* Checks the expansion of a resource's bytes. */
static void
test_embed_bytes(void)
{
	struct run_result result;
	struct run_config config;

	/* Three bytes 41 00 FF are the numbers 65, 0 and 255 with commas between and none at the ends (6.10.4.1 paragraph 7). */
	expect_c23("#embed \"r.bin\"\n", "65 , 0 , 255", 0);

	/* The numbers are pp-numbers and the commas punctuators. */
	run_standard(PP_STD_C23, "#embed \"r.bin\"\n", &result);
	CHECK_U64(result.count, 5);
	CHECK_I64(result.kinds[0], PP_TOKEN_PP_NUMBER);
	CHECK_I64(result.kinds[1], PP_TOKEN_PUNCTUATOR);
	CHECK_I64(result.kinds[4], PP_TOKEN_PP_NUMBER);

	/* An empty resource gives no token. */
	expect_c23("#embed \"empty.bin\"\n", "", 0);

	/* The tokens before and after the directive stay where they were. */
	expect_c23("x\n#embed \"r.bin\"\ny\n", "x 65 , 0 , 255 y", 0);
	expect_c23("x\n#embed \"empty.bin\"\ny\n", "x y", 0);

	/* A number of one, two and three digits is spelled in decimal without leading zeros. */
	expect_c23("#embed \"d.bin\"\n", "0 , 9 , 10 , 99 , 100 , 101 , 127 , 128", 0);

	/* The same resource may be read twice. */
	expect_c23("#embed \"r.bin\"\n#embed \"r.bin\"\n", "65 , 0 , 255 65 , 0 , 255", 0);

	/* A name between angle brackets is searched for in the include directories. */
	expect_c23("#embed <r.bin>\n", "65 , 0 , 255", 0);

	/* The -E text puts the numbers on one line, a comma right after a number and a space before each later number. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C23;
	config.source = "a\n#embed \"r.bin\"\nb\n";
	config.write_text = 1;
	run_text(&config, &result);
	CHECK_STR(result.text, "a\n65, 0, 255\nb\n");
	CHECK_U64(result.errors, 0);

	/* Every token stands at the directive's line, the first starts a line, a number after a comma has white space before it, a comma has none. */
	run_standard(PP_STD_C23, "a\n#embed \"r.bin\"\nb\n", &result);
	CHECK_U64(result.count, 7);
	CHECK_U64(result.lines[0], 1);
	CHECK_U64(result.lines[1], 2);
	CHECK_U64(result.lines[2], 2);
	CHECK_U64(result.lines[5], 2);
	CHECK_U64(result.lines[6], 3);
	CHECK((result.flags[1] & PP_TOKEN_LINE_START) != 0);
	CHECK((result.flags[2] & PP_TOKEN_LINE_START) == 0);
	CHECK((result.flags[2] & PP_TOKEN_LEADING_SPACE) == 0);
	CHECK((result.flags[3] & PP_TOKEN_LEADING_SPACE) != 0);
	CHECK((result.flags[3] & PP_TOKEN_LINE_START) == 0);
	CHECK((result.flags[4] & PP_TOKEN_LEADING_SPACE) == 0);
	CHECK((result.flags[5] & PP_TOKEN_LEADING_SPACE) != 0);
	CHECK_U64(result.system_tokens, 0);

	/* The parameters of one directive do not carry over to the next. */
	expect_c23("#embed \"r.bin\" limit(1) prefix(p) suffix(s)\n#embed \"r.bin\"\n", "p 65 s 65 , 0 , 255", 0);
	expect_c23("#embed \"r.bin\" limit(1) prefix(p) suffix(s)\n#embed \"empty.bin\"\n", "p 65 s", 0);
	expect_c23("#embed \"empty.bin\" if_empty(e)\n#embed \"empty.bin\"\n", "e", 0);

	/* A directive of a system header makes system tokens, one of the main file does not. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C23;
	config.system_directory = 1;
	config.source = "#include <e.h>\n";
	run_text(&config, &result);
	expect_text(&result, "65 , 0 , 255", 0);
	CHECK_U64(result.system_tokens, 5);
	config.source = "#include <e.h>\nx\n";
	run_text(&config, &result);
	CHECK_U64(result.system_tokens, 5);

	/* A "" name is searched next to the file that has the directive; a <> name is searched in the search directories only. */
	expect_c23("#include \"sub/q.h\"\n", "90", 0);
	expect_c23("#include \"sub/a.h\"\nz\n", "z", 1);

	/* The directive is no preprocessing directive before C23 (6.10.4 is new there). */
	run_standard(PP_STD_C17, "#embed \"r.bin\"\n", &result);
	CHECK_U64(result.errors, 1);
	CHECK_STR(result.text, "");
}

/* Checks the limit parameter. */
static void
test_embed_limit(void)
{
	/* limit(2) keeps the first two bytes (6.10.4.2 paragraph 4). */
	expect_c23("#embed \"r.bin\" limit(2)\n", "65 , 0", 0);

	/* limit(0) makes the resource empty. */
	expect_c23("#embed \"r.bin\" limit(0)\n", "", 0);

	/* The width is the smaller of the limit and the resource: equal, larger and huge limits keep all three. */
	expect_c23("#embed \"r.bin\" limit(3)\n", "65 , 0 , 255", 0);
	expect_c23("#embed \"r.bin\" limit(4)\n", "65 , 0 , 255", 0);
	expect_c23("#embed \"r.bin\" limit(0x10000000000)\n", "65 , 0 , 255", 0);

	/* The underscored spelling is the same parameter. */
	expect_c23("#embed \"r.bin\" __limit__(10)\n", "65 , 0 , 255", 0);
	expect_c23("#embed \"r.bin\" __limit__(1)\n", "65", 0);

	/* The argument is a constant expression of #if, with its macros replaced. */
	expect_c23("#define X 1\n#embed \"r.bin\" limit(X)\n", "65", 0);
	expect_c23("#embed \"r.bin\" limit(1 + 1)\n", "65 , 0", 0);
	expect_c23("#embed \"r.bin\" limit((2))\n", "65 , 0", 0);
	expect_c23("#define TWO 1+1\n#embed \"r.bin\" limit(TWO)\n", "65 , 0", 0);
	expect_c23("#embed \"r.bin\" limit(__has_builtin(__builtin_expect))\n", "65", 0);
	expect_c23("#define HB(x) __has_builtin(x)\n#embed \"r.bin\" limit(HB(__builtin_expect) + 1)\n", "65 , 0", 0);

	/* A negative value is an error, and the directive gives no token. */
	expect_c23("#embed \"r.bin\" limit(-1)\nz\n", "z", 1);

	/* An empty argument, defined, and a malformed expression are errors. */
	expect_c23("#embed \"r.bin\" limit()\nz\n", "z", 1);
	expect_c23("#define D\n#embed \"r.bin\" limit(defined D)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" limit(1 2)\nz\n", "z", 1);

	/* A parameter after the failed one is still read, and the directive is not carried out. */
	expect_c23("#embed \"r.bin\" limit(-1) if_empty(e)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" limit() if_empty(e)\nz\n", "z", 1);
	expect_c23("#define D\n#embed \"r.bin\" limit(defined D) if_empty(e)\nz\n", "z", 1);
	expect_c23("#define D\n#embed \"r.bin\" limit(1 + defined D) if_empty(e)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" limit(1 2) if_empty(e)\nz\n", "z", 1);
	expect_c23("#define D\n#define M defined\n#embed \"r.bin\" limit(M D) if_empty(e)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" limit(1 +) if_empty(e)\nz\n", "z", 1);

	/* The operators of #if may be used. */
	expect_c23("#embed \"r.bin\" limit(__has_embed(\"r.bin\"))\n", "65", 0);

	/* A value that is only a name that is not a macro is 0, as in #if. */
	expect_c23("#embed \"r.bin\" limit(NOTHING)\n", "", 0);
}

/* Checks the prefix, suffix and if_empty parameters. */
static void
test_embed_prefix_suffix(void)
{
	/* The prefix comes before the numbers and the suffix after them (6.10.4.3 and 6.10.4.4). */
	expect_c23("#embed \"r.bin\" prefix(p ,) suffix(, s)\n", "p , 65 , 0 , 255 , s", 0);
	expect_c23("#embed \"r.bin\" prefix(p)\n", "p 65 , 0 , 255", 0);
	expect_c23("#embed \"r.bin\" suffix(s)\n", "65 , 0 , 255 s", 0);

	/* The order of the parameters does not matter. */
	expect_c23("#embed \"r.bin\" suffix(s) prefix(p)\n", "p 65 , 0 , 255 s", 0);

	/* The underscored spellings are the same parameters. */
	expect_c23("#embed \"r.bin\" __prefix__(p) __suffix__(s)\n", "p 65 , 0 , 255 s", 0);

	/* An empty resource ignores the prefix and the suffix and gives the if_empty tokens (6.10.4.5 paragraph 2). */
	expect_c23("#embed \"empty.bin\" prefix(p) suffix(s) if_empty(e)\n", "e", 0);
	expect_c23("#embed \"empty.bin\" prefix(p) suffix(s)\n", "", 0);
	expect_c23("#embed \"empty.bin\" __if_empty__(a b)\n", "a b", 0);

	/* A resource that is not empty ignores if_empty. */
	expect_c23("#embed \"r.bin\" if_empty(e)\n", "65 , 0 , 255", 0);

	/* A limit of 0 makes the resource empty. */
	expect_c23("#embed \"r.bin\" limit(0) prefix(p) suffix(s) if_empty(e)\n", "e", 0);
	expect_c23("#embed \"r.bin\" limit(0) prefix(p) suffix(s)\n", "", 0);

	/* An empty argument adds nothing. */
	expect_c23("#embed \"r.bin\" prefix() suffix()\n", "65 , 0 , 255", 0);
	expect_c23("#embed \"empty.bin\" if_empty()\n", "", 0);

	/* The argument is a balanced token sequence: brackets of the three kinds nest and may hold commas. */
	expect_c23("#embed \"r.bin\" prefix((a, b) [c] {d}) suffix(<: e :>)\n", "( a , b ) [ c ] { d } 65 , 0 , 255 <: e :>", 0);

	/* A macro among the tokens is replaced when they are read after the directive. */
	expect_c23("#define P 7\n#embed \"r.bin\" prefix(P ,)\n", "7 , 65 , 0 , 255", 0);
}

/* Checks the errors of #embed. */
static void
test_embed_errors(void)
{
	struct run_result result;
	static char deep_source[2048];

	/* A macro that takes an argument, called with 300 of its own calls nested in each other. */
	nest_calls(deep_source, sizeof(deep_source), "#define A(x) x\n#embed ", "\"r.bin\"", "\n");

	/* A resource that is not found is an error. */
	run_standard(PP_STD_C23, "#embed \"nope.bin\"\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "#embed resource not found: nope.bin");
	expect_c23("#embed <nope.bin>\nz\n", "z", 1);

	/* Not even a limit of 0 excuses a resource that cannot be found (6.10.4.5 EXAMPLE 3). */
	expect_c23("#embed \"nope.bin\" limit(0) if_empty(e)\nz\n", "z", 1);

	/* A name that is a directory is not a resource, and "-" is not the standard input. */
	expect_c23("#embed \".\"\nz\n", "z", 1);
	expect_c23("#embed \"-\"\nz\n", "z", 1);

	/* A parameter that is not supported is an error, with or without a vendor prefix, with or without an argument. */
	run_standard(PP_STD_C23, "#embed \"r.bin\" foo(1)\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "unsupported #embed parameter 'foo'");
	run_standard(PP_STD_C23, "#embed \"r.bin\" vendor::x\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "unsupported #embed parameter 'vendor::x'");
	expect_c23("#embed \"r.bin\" foo\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" vendor::x(1 2)\nz\n", "z", 1);

	/* A vendor prefix does not make a standard name the standard parameter. */
	expect_c23("#embed \"r.bin\" vendor::limit(1)\nz\n", "z", 1);

	/* A parameter given twice is an error, under either spelling. */
	expect_c23("#embed \"r.bin\" limit(1) limit(2)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" limit(1) __limit__(2)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" prefix(a) prefix(b)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" suffix(a) suffix(b)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" if_empty(a) if_empty(b)\nz\n", "z", 1);

	/* A standard parameter needs its argument, and the brackets of the argument must balance. */
	expect_c23("#embed \"r.bin\" prefix(a\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" prefix\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" limit\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" suffix(a])\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" if_empty((a)\nz\n", "z", 1);

	/* A token that cannot start a parameter is an error. */
	expect_c23("#embed \"r.bin\" 123\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" vendor::\nz\n", "z", 1);

	/* A directive with no name, or a name that is not one, is an error. */
	expect_c23("#embed\nz\n", "z", 1);
	expect_c23("#embed 5\nz\n", "z", 1);
	expect_c23("#embed \"\"\nz\n", "z", 1);

	/* A limit that is empty or ends up as no expression is an error, and a macro that makes a header name is looked up by the name it spells. */
	expect_c23("#define E\n#embed \"r.bin\" limit(E) if_empty(e)\nz\n", "z", 1);
	expect_c23("#define H2 <r .bin>\n#embed H2\nz\n", "z", 1);
	expect_c23("#define H3 <r.bin>\n#embed H3 limit(1)\n", "65", 0);

	/* The diagnostics tell what was wrong. */
	run_standard(PP_STD_C23, "#embed \"\"\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "#embed expects");
	run_standard(PP_STD_C23, "#embed limit(1)\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "#embed expects");
	run_standard(PP_STD_C23, "#embed \"r.bin\" foo :\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "malformed #embed parameter ':'");
	run_standard(PP_STD_C23, "#embed \"r.bin\" foo :x\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "malformed #embed parameter");

	/* A name made of tokens: a first token that is no "<" is no name, however the line goes on. */
	expect_c23("#embed 5 r.bin >\nz\n", "z", 1);
	expect_c23("#define H < r.bin >\n#embed H\n", "65 , 0 , 255", 0);

	/* A name that is spelled like a standard parameter's but is not one is not supported. */
	run_standard(PP_STD_C23, "#embed \"r.bin\" xxlimitxx(1)\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "unsupported #embed parameter 'xxlimitxx'");
	expect_c23("#embed \"r.bin\" _xlimit__(1)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" __limitxx(1)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" __limit_x(1)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" __limit_(1)\nz\n", "z", 1);
	expect_c23("#embed \"r.bin\" ___limit__(1)\nz\n", "z", 1);

	/* A directive that makes the run stop reports it once. */
	run_standard(PP_STD_C23, deep_source, &result);
	CHECK_I64(result.finished, 1);
	CHECK_U64(result.errors, 1);
	expect_diagnostic(&result, "nested more than");

	/* Before C23 the directive is unknown; a group that is skipped carries out nothing. */
	run_standard(PP_STD_C17, "#embed \"r.bin\"\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "invalid preprocessing directive #embed");
	expect_c23("#if 0\n#embed \"nope.bin\"\n#endif\nz\n", "z", 0);
}

/* Checks a resource named by a macro. */
static void
test_embed_macro_name(void)
{
	/* A line that is no header name is macro-replaced, and must then be a name (6.10.4.1 paragraph 11). */
	expect_c23("#define R \"r.bin\"\n#embed R limit(1)\n", "65", 0);
	expect_c23("#define H <r.bin>\n#embed H\n", "65 , 0 , 255", 0);

	/* The parameters of such a line are replaced too. */
	expect_c23("#define R \"r.bin\"\n#define P limit(1)\n#embed R P\n", "65", 0);

	/* A macro that gives no name is an error. */
	expect_c23("#define E\n#embed E\nz\n", "z", 1);
	expect_c23("#define N 5\n#embed N\nz\n", "z", 1);

	/* Written as a name, the parameters are not replaced: P is then an unknown parameter. */
	expect_c23("#define P limit(1)\n#embed \"r.bin\" P\nz\n", "z", 1);
}

/* Checks __has_embed. */
static void
test_has_embed(void)
{
	struct run_result result;

	/* A resource that is found and not empty is __STDC_EMBED_FOUND__ (1), an empty one __STDC_EMBED_EMPTY__ (2), a missing one __STDC_EMBED_NOT_FOUND__ (0). */
	expect_if_value("\"r.bin\"", 1, 0);
	expect_if_value("\"empty.bin\"", 2, 0);
	expect_if_value("\"nope.bin\"", 0, 0);
	expect_if_value("<r.bin>", 1, 0);
	expect_if_value("<nope.bin>", 0, 0);

	/* A limit of 0 makes the resource empty; a limit does not hide what is found. */
	expect_if_value("\"r.bin\" limit(0)", 2, 0);
	expect_if_value("\"r.bin\" limit(1)", 1, 0);
	expect_if_value("\"r.bin\" __limit__(0)", 2, 0);
	expect_if_value("\"nope.bin\" limit(0)", 0, 0);

	/* The other standard parameters do not change the answer. */
	expect_if_value("\"r.bin\" prefix(a) suffix(b) limit(2)", 1, 0);
	expect_if_value("\"empty.bin\" if_empty(9)", 2, 0);

	/* A parameter that is not supported, with a vendor prefix or without, makes the answer 0 and is no error (6.10.2 paragraph 8). */
	expect_if_value("\"r.bin\" vendor::x", 0, 0);
	expect_if_value("\"r.bin\" foo", 0, 0);
	expect_if_value("\"r.bin\" foo(1 2)", 0, 0);
	expect_if_value("\"r.bin\" vendor::x(1) limit(1)", 0, 0);

	/* The second form: macros are replaced first. */
	expect_if_value("R", 1, 0);
	expect_if_value("R limit(0)", 2, 0);
	expect_if_value("__FILE__", 0, 0);

	/* The second form with parameters that are not supported or that are standard. */
	expect_if_value("R foo", 0, 0);
	expect_if_value("R vendor::x", 0, 0);
	expect_if_value("R limit(5)", 1, 0);
	expect_if_value("R if_empty(5)", 1, 0);

	/* A vendor parameter that is named like a standard one does not make the standard one. */
	expect_if_value("\"r.bin\" vendor::limit(1) limit(2)", 0, 0);
	expect_if_value("\"r.bin\" xxlimitxx(1)", 0, 0);
	expect_if_value("\"r.bin\" _xlimit__(1)", 0, 0);
	expect_if_value("\"r.bin\" __limit_x(1)", 0, 0);
	expect_if_value("\"r.bin\" __limitxx(1)", 0, 0);
	expect_if_value("\"r.bin\" foo :", 0, 1);
	expect_if_value("\"r.bin\" foo :x", 0, 1);

	/* A limit that is no valid expression, a parameter given twice, and a missing name are errors. */
	expect_if_value("\"r.bin\" limit(-1)", 0, 1);
	expect_if_value("\"r.bin\" limit(1) limit(2)", 0, 1);
	expect_if_value("", 0, 1);
	expect_if_value("5", 0, 1);
	expect_if_value("R limit(1) limit(2)", 0, 1);
	expect_if_value("R limit(-1)", 0, 1);

	/* A parameter name that only looks like a standard one (a second underscore pair, a prefix or a suffix) is another name. */
	expect_if_value("\"r.bin\" x_limit__(1)", 0, 0);
	expect_if_value("\"r.bin\" __limitx_(1)", 0, 0);
	expect_if_value("\"r.bin\" __limit__x(1)", 0, 0);
	expect_if_value("\"r.bin\" _limit_(1)", 0, 0);

	/* The parameters follow a header name unexpanded; they are expanded after any other first token. */
	run_standard(PP_STD_C23, "#define P limit(0)\n#if __has_embed(\"r.bin\" P) == 0\nT\n#else\nF\n#endif\n", &result);
	expect_text(&result, "T", 0);
	run_standard(PP_STD_C23, "#define P limit(0)\n#define R \"r.bin\"\n#if __has_embed(R P) == 2\nT\n#else\nF\n#endif\n", &result);
	expect_text(&result, "T", 0);

	/* The operator is the same in every standard, and the answer is a number that combines with others. */
	run_standard(PP_STD_C17, "#if __has_embed(\"r.bin\") == 1\nT\n#endif\n", &result);
	expect_text(&result, "T", 0);
	run_standard(PP_STD_C23, "#if __has_embed(\"r.bin\") && __has_embed(\"empty.bin\") == 2 && !__has_embed(\"nope.bin\")\nT\n#endif\n", &result);
	expect_text(&result, "T", 0);

	/* Before C23 the scope is two colons, and the parameter is the same. */
	run_standard(PP_STD_C17, "#if __has_embed(\"r.bin\" vendor::x) == 0\nT\n#endif\n", &result);
	expect_text(&result, "T", 0);
	run_standard(PP_STD_C17, "#if __has_embed(\"r.bin\" vendor : :x) == 0\nT\n#else\nF\n#endif\n", &result);
	expect_text(&result, "F", 1);
	run_standard(PP_STD_C17, "#if __has_embed(\"r.bin\" vendor::limit(1)) == 0 && __has_embed(\"r.bin\" vendor::) == 0\nT\n#else\nF\n#endif\n", &result);
	expect_text(&result, "F", 1);

	/* The predefined values are the three answers. */
	expect_c23("#if __STDC_EMBED_NOT_FOUND__ == 0 && __STDC_EMBED_FOUND__ == 1 && __STDC_EMBED_EMPTY__ == 2\nT\n#endif\n", "T", 0);
	expect_c23("#if __has_embed(\"r.bin\") == __STDC_EMBED_FOUND__\nT\n#endif\n", "T", 0);
}

/* Checks #embed in an array initializer. */
static void
test_embed_in_initializer(void)
{
	static const char source[] =
		"static const unsigned char a[] = {\n"
		"#embed \"r.bin\"\n"
		"};\n"
		"int main(void)\n"
		"{\n"
		"\tif (sizeof a != 3)\n"
		"\t\treturn 1;\n"
		"\tif (a[0] != 65)\n"
		"\t\treturn 2;\n"
		"\tif (a[1] != 0)\n"
		"\t\treturn 3;\n"
		"\tif (a[2] != 255)\n"
		"\t\treturn 4;\n"
		"\treturn 0;\n"
		"}\n";
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result outcome;
	struct pp_state *reopened;
	const char **directory;
	int status;

	/* Opens a unit, then reads the text through a preprocessor of C23 that searches the resource tree: the unit's own is C89. */
	status = fe_test_open(&unit, "x86_64", "", 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	pp_close(unit.pp);
	unit.pp = NULL;
	unit.pp_options.standard = PP_STD_C23;
	directory = zc_vec_push(&unit.pp_options.include_dirs);
	*directory = tree_root;
	reopened = pp_open_memory(&unit.pp_options, "test.c", source, strlen(source), &unit.diag);
	CHECK(reopened != NULL);
	unit.pp = reopened;
	if (reopened == NULL) {
		fe_test_close(&unit);
		return;
	}

	/* Translates the unit and runs main in the interpreter. */
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	if (status == 0) {
		ir_interp_options_init(&options);
		status = ir_interp_run(&unit.module, &options, &outcome);
		CHECK_I64(status, 0);
		if (status == 0) {
			CHECK_I64(outcome.status, IR_INTERP_EXIT);
			CHECK_I64(outcome.exit_code & 255, 0);
			ir_interp_result_free(&outcome);
		}
	}

	fe_test_close(&unit);
}

/* Checks that a resource is a dependency. */
static void
test_embed_dependency(void)
{
	struct run_result result;
	size_t length;

	/* The resource is listed once, under the path it was found at. */
	run_standard(PP_STD_C23, "#embed \"r.bin\"\n#embed \"r.bin\" limit(1)\n", &result);
	CHECK_U64(result.errors, 0);
	CHECK_U64(result.dependencies, 1);
	length = strlen(result.first_dependency);
	CHECK(length >= 5);
	if (length >= 5)
		CHECK_STR(result.first_dependency + length - 5, "r.bin");

	/* A second resource is a second dependency. */
	run_standard(PP_STD_C23, "#embed \"r.bin\"\n#embed <d.bin>\n", &result);
	CHECK_U64(result.dependencies, 2);

	/* A resource that is not found is no dependency. */
	run_standard(PP_STD_C23, "#embed \"nope.bin\"\n", &result);
	CHECK_U64(result.dependencies, 0);
}

/* Checks the size limit of a resource. */
static void
test_embed_too_large(void)
{
	struct run_result result;
	struct run_config config;

	/* One byte past the limit is an error, and the directive gives no token. */
	run_standard(PP_STD_C23, "#embed \"big.bin\"\nz\n", &result);
	expect_text(&result, "z", 1);
	expect_diagnostic(&result, "#embed resource is too large");

	/* A limit that cuts the resource to a few bytes is accepted. */
	expect_c23("#embed \"big.bin\" limit(4)\n", "0 , 0 , 0 , 0", 0);

	/* A limit that leaves it over the size is refused too. */
	expect_c23("#embed \"big.bin\" limit(4194305)\nz\n", "z", 1);

	/* A limit of exactly the size, and a resource of exactly the size, are accepted: only the first tokens are read, and the rest is freed with the run. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C23;
	config.stop_after = 5;
	config.source = "#embed \"big.bin\" limit(4194304)\n";
	run_text(&config, &result);
	CHECK_U64(result.errors, 0);
	CHECK_STR(result.text, "0 , 0 , 0");
	config.source = "#embed \"exact.bin\"\n";
	run_text(&config, &result);
	CHECK_U64(result.errors, 0);
	CHECK_STR(result.text, "0 , 0 , 0");

	/* __has_embed does not need the resource to be small. */
	expect_if_value("\"big.bin\"", 1, 0);
}

/* Checks __VA_OPT__. */
static void
test_va_opt(void)
{
	static const char first_definitions[] =
		"#define F(...) f(0 __VA_OPT__(,) __VA_ARGS__)\n"
		"#define G(X, ...) f(0, X __VA_OPT__(,) __VA_ARGS__)\n"
		"#define SDEF(sname, ...) S sname __VA_OPT__(= { __VA_ARGS__ })\n"
		"#define EMP\n";
	static const char second_definitions[] =
		"#define H2(X, Y, ...) __VA_OPT__(X ## Y,) __VA_ARGS__\n"
		"#define H3(X, ...) #__VA_OPT__(X##X X##X)\n"
		"#define H4(X, ...) __VA_OPT__(a X ## X) ## b\n"
		"#define H5A(...) __VA_OPT__()/**/__VA_OPT__()\n"
		"#define H5B(X) a ## X ## b\n"
		"#define H5C(X) H5B(X)\n";
	struct run_result result;
	struct run_config config;
	char source[1024];
	static char deep[2048];
	size_t index;
	static const char *const bad_definitions[] = {
		"#define H1(...) X __VA_OPT__(##) __VA_ARGS__\n",
		"#define H1(...) __VA_OPT__(## x)\n",
		"#define H1(...) __VA_OPT__(x ##)\n",
		"#define H1(...) __VA_OPT__(__VA_OPT__())\n",
		"#define H1(...) __VA_OPT__(x __VA_OPT__(y))\n",
		"#define H1(x) __VA_OPT__(x)\n",
		"#define H1(...) __VA_OPT__ x\n",
		"#define H1(...) a __VA_OPT__\n",
		"#define H1(...) __VA_OPT__(x\n",
		"#define H1(...) __VA_OPT__(\n",
		"#define H1(...) #__VA_OPT__\n",
		"#define H1(...) #__VA_OPT__ x\n",
		NULL
	};
	static const char *const uses[][2] = {
		{ "F(a, b, c)", "f ( 0 , a , b , c )" },
		{ "F()", "f ( 0 )" },
		{ "F(EMP)", "f ( 0 )" },
		{ "G(a, b, c)", "f ( 0 , a , b , c )" },
		{ "G(a, )", "f ( 0 , a )" },
		{ "G(a)", "f ( 0 , a )" },
		{ "SDEF(foo);", "S foo ;" },
		{ "SDEF(bar, 1, 2);", "S bar = { 1 , 2 } ;" },
		{ NULL, NULL }
	};
	static const char *const second_uses[][2] = {
		{ "H2(a, b, c, d)", "ab , c , d" },
		{ "H3(, 0)", "\"\"" },
		{ "H4(, 1)", "a b" },
		{ "H5C(H5A())", "ab" },
		{ NULL, NULL }
	};

	/* The first example: the tokens of __VA_OPT__ are replaced with the macro's parameters, and the argument R is replaced before it is put in (6.10.5.1 EXAMPLE 1). */
	expect_c23("#define LPAREN() (\n#define G(Q) 42\n#define F(R, X, ...) __VA_OPT__(G R X) )\nint x = F(LPAREN(), 0, <:-);\n", "int x = 42 ;", 0);

	/* The eight uses of the second example. */
	for (index = 0; uses[index][0] != NULL; index++) {
		CHECK(strlen(first_definitions) + strlen(uses[index][0]) + 2 < sizeof(source));
		strcpy(source, first_definitions);
		strcat(source, uses[index][0]);
		strcat(source, "\n");
		expect_c23(source, uses[index][1], 0);
	}

	/* The other macros of that example, with the ## and # operators next to __VA_OPT__. */
	for (index = 0; second_uses[index][0] != NULL; index++) {
		CHECK(strlen(second_definitions) + strlen(second_uses[index][0]) + 2 < sizeof(source));
		strcpy(source, second_definitions);
		strcat(source, second_uses[index][0]);
		strcat(source, "\n");
		expect_c23(source, second_uses[index][1], 0);
	}

	/* A __VA_OPT__ with no tokens, with and without variable arguments. */
	expect_c23("#define EC(...) a __VA_OPT__() b\nEC(1) EC()\n", "a b a b", 0);

	/* Tokens of the construct: parentheses nest, and a comma in the variable arguments counts as one token. */
	expect_c23("#define C(...) x __VA_OPT__(y) z\nC() C(1) C(,) C(1, 2)\n", "x z x y z x y z x y z", 0);
	expect_c23("#define P(...) __VA_OPT__((a)(b))\nP(1) P()\n", "( a ) ( b )", 0);

	/* The parameters of the macro are replaced inside the construct. */
	expect_c23("#define M(a, ...) __VA_OPT__(a + a)\nM(1, 2) M(1)\n", "1 + 1", 0);

	/* # before __VA_OPT__ makes a string of what it gives, without placeholders (6.10.5.2). */
	expect_c23("#define T(...) #__VA_OPT__(a   b)\nT(1) T()\n", "\"a b\" \"\"", 0);
	expect_c23("#define T2(X, ...) #__VA_OPT__(X + X)\nT2(q, 1)\n", "\"q + q\"", 0);

	/* ## before and after __VA_OPT__ pastes with its first and last token; an empty one is a placeholder (6.10.5.3 paragraph 2). */
	expect_c23("#define Q(a, ...) a ## __VA_OPT__(b c)\nQ(x, 1) Q(x)\n", "xb c x", 0);
	expect_c23("#define Q2(...) __VA_OPT__(a b) ## c\nQ2(1) Q2()\n", "a bc c", 0);

	/* Argument pre-expansion decides whether there are variable arguments: a macro that gives nothing is none. */
	expect_c23("#define EMP\n#define W(...) <__VA_OPT__(w)>\nW(EMP) W(EMP 1)\n", "< > < w >", 0);

	/* A definition that violates a constraint is an error (6.10.5 paragraph 5, 6.10.5.1 paragraph 3, 6.10.5.3 paragraph 1). */
	expect_c23("#define H1(X, ...) X __VA_OPT__(##) __VA_ARGS__\n", "", 1);
	expect_c23("#define E1(...) __VA_OPT__(x ##)\n", "", 1);
	expect_c23("#define V(...) __VA_OPT__(__VA_OPT__())\n", "", 1);
	expect_c23("#define N(x) __VA_OPT__(x)\n", "", 1);
	expect_c23("#define O __VA_OPT__(x)\n", "", 1);
	expect_c23("#define W1(...) __VA_OPT__ x\n", "", 1);
	expect_c23("#define W2(...) __VA_OPT__\n", "", 1);
	expect_c23("#define U(...) __VA_OPT__(x\n", "", 1);
	expect_c23("#define H(...) #__VA_OPT__\n", "", 1);
	expect_c23("#define PN(__VA_OPT__) 1\n", "", 1);

	/* A macro whose definition was refused is not defined: its name is an ordinary name afterwards. */
	for (index = 0; bad_definitions[index] != NULL; index++) {
		CHECK(strlen(bad_definitions[index]) + 16 < sizeof(source));
		strcpy(source, bad_definitions[index]);
		strcat(source, "H1(1)\n");
		expect_c23(source, "H1 ( 1 )", 1);
	}

	expect_c23("#define O __VA_OPT__(x)\nO\n", "O", 1);

	/* The diagnostics tell which rule was broken. */
	run_standard(PP_STD_C23, "#define Z2(...) __VA_OPT__(\n", &result);
	expect_diagnostic(&result, "missing ) after __VA_OPT__");
	run_standard(PP_STD_C23, "#define Z3(...) __VA_OPT__ x\n", &result);
	expect_diagnostic(&result, "__VA_OPT__ must be followed by (");
	run_standard(PP_STD_C23, "#define Z4(...) __VA_OPT__(## x)\n", &result);
	expect_diagnostic(&result, "## cannot begin");
	run_standard(PP_STD_C23, "#define Z5(...) __VA_OPT__(x ##)\n", &result);
	expect_diagnostic(&result, "## cannot end");

	/* A # whose operand makes no valid string is an error, and the string is not made. */
	expect_c23("#define S(X, ...) #__VA_OPT__(X)\nS(\\, 1)\n", "", 1);

	/* White space before the tokens a __VA_OPT__ gives is the white space before the __VA_OPT__. */
	run_standard(PP_STD_C23, "#define F(...) a __VA_OPT__(b)\nF(1)\n", &result);
	CHECK_U64(result.count, 2);
	CHECK((result.flags[1] & PP_TOKEN_LEADING_SPACE) != 0);
	run_standard(PP_STD_C23, "#define F(...) a(__VA_OPT__( b))\nF(1)\n", &result);
	expect_text(&result, "a ( b )", 0);
	CHECK((result.flags[2] & PP_TOKEN_LEADING_SPACE) == 0);
	run_standard(PP_STD_C23, "#define F(...) a #__VA_OPT__(x)\nF(1)\n", &result);
	expect_text(&result, "a \"x\"", 0);
	CHECK((result.flags[1] & PP_TOKEN_LEADING_SPACE) != 0);

	/* The placeholders go before the string is made. */
	expect_c23("#define T3(X, ...) #__VA_OPT__(X ## X a)\nT3(, 1)\n", "\"a\"", 0);
	expect_c23("#define T4(X, ...) #__VA_OPT__(a X ## X)\nT4(, 1)\n", "\"a\"", 0);
	expect_c23("#define T5(X, ...) #__VA_OPT__(X)\nT5(, 1)\n", "\"\"", 0);

	/* Tokens of a macro defined in a system header are system tokens, those of a __VA_OPT__ and of a # before it too. */
	memset(&config, 0, sizeof(config));
	config.standard = PP_STD_C23;
	config.system_directory = 1;
	config.source = "#include <v.h>\nSV(1)\n";
	run_text(&config, &result);
	expect_text(&result, "\"a\" b c", 0);
	CHECK_U64(result.system_tokens, 3);
	config.source = "#include <v.h>\nSV()\n";
	run_text(&config, &result);
	expect_text(&result, "\"\" c", 0);
	CHECK_U64(result.system_tokens, 2);
	run_standard(PP_STD_C23, "#define SV(...) #__VA_OPT__(a) __VA_OPT__(b) c\nSV(1)\n", &result);
	CHECK_U64(result.system_tokens, 0);

	/* No variable arguments at all is fine from C23 on, and before it only -pedantic speaks of the missing argument for the .... */
	run_standard(PP_STD_C23, "#define G(X, ...) X\nG(a)\n", &result);
	expect_text(&result, "a", 0);
	CHECK_U64(result.warnings, 0);
	run_standard(PP_STD_C17, "#define G(X, ...) X\nG(a)\n", &result);
	expect_text(&result, "a", 0);
	CHECK_U64(result.warnings, 0);
	run_standard(PP_STD_C11, "#define G(X, ...) X\nG(a)\n", &result);
	CHECK_U64(result.warnings, 0);
	run_standard(PP_STD_C23, "#define G(X, ...) f(0, X __VA_OPT__(,) __VA_ARGS__)\nG(a) G(a, 1)\n", &result);
	expect_text(&result, "f ( 0 , a ) f ( 0 , a , 1 )", 0);
	CHECK_U64(result.warnings, 0);

	/* A # before a parameter gives a string with the white space before the #; a system macro gives a system token. */
	run_standard(PP_STD_C23, "#define F(X) a #X\nF(1)\n", &result);
	expect_text(&result, "a \"1\"", 0);
	CHECK((result.flags[1] & PP_TOKEN_LEADING_SPACE) != 0);
	CHECK_U64(result.system_tokens, 0);

	/* __VA_OPT__ as one of the last tokens of a body: the definition is an error and the macro is not defined. */
	expect_c23("#define L(...) a __VA_OPT__(\nL(1)\n", "L ( 1 )", 1);
	expect_c23("#define L(...) a __VA_OPT__\nL(1)\n", "L ( 1 )", 1);
	expect_c23("#define L(...) __VA_OPT__ (a)\nL(1) L()\n", "a", 0);

	/* An expansion that cannot go on stops the run, inside a __VA_OPT__ too. */
	nest_calls(deep, sizeof(deep), "#define A(x) x\n#define V(...) __VA_OPT__(x)\nV(", "1", ")\n");
	run_standard(PP_STD_C23, deep, &result);
	expect_text(&result, "", 1);
	expect_diagnostic(&result, "nested more than");
	nest_calls(deep, sizeof(deep), "#define A(x) x\n#define V2(X, ...) __VA_OPT__(X)\nV2(", "1", ", 1)\n");
	run_standard(PP_STD_C23, deep, &result);
	expect_text(&result, "", 1);
	expect_diagnostic(&result, "nested more than");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Makes the resources the tests read. */
	tree_setup();

	/* Runs the tests in the order they are written. */
	test_embed_bytes();
	test_embed_limit();
	test_embed_prefix_suffix();
	test_embed_errors();
	test_embed_macro_name();
	test_has_embed();
	test_embed_in_initializer();
	test_embed_dependency();
	test_embed_too_large();
	test_va_opt();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_embed");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
