/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker's version script (--version-script) and of the --icf option.
 *
 * The grammar tests write a script to a file and read it with lk_version_load.  The link
 * tests assemble a shared object with the tree's assembler, link it with lk_link and read
 * the output file back with the small reader below, which shares no code with the linker's
 * output writer.  The expected values come from the rules of a version script (a name
 * that "global:" lists, or that no pattern names, is exported; a name that only "local:"
 * lists is bound inside the shared object and left out of .dynsym) and from the gABI: the
 * symbol table's entries are 24 bytes, a local symbol comes before every global one, and
 * the section header's sh_info of .symtab is the index of the first global symbol.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "ld/ld.h"

/* The size of the buffers that hold a diagnostic text. */
#define TEXT_MAX 8192

/* The size of one entry of .symtab, .dynsym and .rela.dyn on x86_64. */
#define SYM_SIZE	24U
#define RELA_SIZE	24U

/* The binding of a symbol, from the high four bits of st_info. */
#define BIND_LOCAL	0U
#define BIND_GLOBAL	1U

/* The relocation type of a GOT slot that holds a symbol's address on x86_64. */
#define R_GLOB_DAT	6U

/* The most entries of a table the reader lists. */
#define NAMES_MAX	16

/* One shared object with three definitions: two of the exported family and one internal. */
#define THREE_FUNCTIONS \
	"\t.text\n" \
	"\t.globl api_x\n\t.type api_x,@function\napi_x:\tret\n" \
	"\t.globl api_y\n\t.type api_y,@function\napi_y:\tret\n" \
	"\t.globl internal_z\n\t.type internal_z,@function\ninternal_z:\tret\n"

/* A function that reads a variable through the GOT, and the variable. */
#define READS_COUNTER \
	"\t.text\n" \
	"\t.globl api_f\n\t.type api_f,@function\napi_f:\n" \
	"\tmovq internal_counter@GOTPCREL(%rip), %rax\n\tmovl (%rax), %eax\n\tret\n" \
	"\t.data\n\t.p2align 2\n" \
	"\t.globl internal_counter\n\t.type internal_counter,@object\n\t.size internal_counter,4\n" \
	"internal_counter:\t.long 5\n"

/* An entry point for the position-independent executable. */
#define START_TEXT "\t.text\n\t.globl _start\n_start:\tret\n"

/*
 * The output file as written.
 */
struct linked {
	int status;
	unsigned char *bytes;
	size_t size;
	char message[TEXT_MAX];
};

/*
 * The symbols one table holds: their names and bindings, and the table's sh_info.
 */
struct table_view {
	unsigned count;			/* entries, the null one included */
	char names[NAMES_MAX][32];
	unsigned bindings[NAMES_MAX];
	unsigned visibilities[NAMES_MAX];	/* the low two bits of st_other */
	unsigned info;			/* the section header's sh_info */
};

/* The files of the tests, named after the process. */
static char output_path[256];
static char script_path[256];

/* Reads a little-endian number of size bytes. */
static uint64_t
le(
	const unsigned char *bytes,
	unsigned size)
{
	uint64_t value;
	unsigned index;

	/* The last byte is the most significant. */
	value = 0;
	for (index = size; index > 0; index--)
		value = (value << 8) | bytes[index - 1U];

	/* The number. */
	return value;
}

/* Starts a diagnostic sink in a temporary file. */
static FILE *
open_log(
	struct zc_diag *diag)
{
	FILE *log;

	/* The diagnostics go to a file so a test can read what was said. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(diag, "ld", log);

	/* The file. */
	return log;
}

/* Reads what a sink has collected into text. */
static void
read_log(
	FILE *log,
	char *text,
	size_t size)
{
	size_t length;

	/* Rewinds to read. */
	fflush(log);
	rewind(log);
	length = fread(text, 1, size - 1U, log);
	text[length] = '\0';
}

/* Writes a text into the script file. */
static void
write_script(
	const char *text)
{
	FILE *file;

	/* The whole text in one write. */
	file = fopen(script_path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	CHECK_U64(fwrite(text, 1, strlen(text), file), strlen(text));
	fclose(file);
}

/* Reads the script file's text with lk_version_load: returns the status and the diagnostics. */
static int
load_text(
	const char *text,
	struct lk_version_script *script,
	char *message,
	size_t size)
{
	struct zc_diag diag;
	FILE *log;
	int status;

	/* The file, then the load. */
	write_script(text);
	log = open_log(&diag);
	status = lk_version_load(script_path, script, &diag);
	read_log(log, message, size);
	fclose(log);

	/* The status; the script is the caller's to free. */
	return status;
}

/* Counts the patterns a script has on one side: 0 for "global:", 1 for "local:". */
static unsigned
pattern_count(
	const struct lk_version_script *script,
	int local)
{
	const struct lk_version_pattern *pattern;
	unsigned count;
	size_t index;

	/* Each pattern knows its side. */
	count = 0;
	for (index = 0; index < script->patterns.count; index++) {
		pattern = zc_vec_at(&script->patterns, index);
		if (pattern->local == local)
			count++;
	}

	/* The number. */
	return count;
}

/* Returns the text of the pattern of an index on one side, or an empty text. */
static const char *
pattern_text(
	const struct lk_version_script *script,
	int local,
	unsigned wanted)
{
	const struct lk_version_pattern *pattern;
	unsigned count;
	size_t index;

	/* Counts the patterns of the side up to the wanted one. */
	count = 0;
	for (index = 0; index < script->patterns.count; index++) {
		pattern = zc_vec_at(&script->patterns, index);
		if (pattern->local != local)
			continue;
		if (count == wanted)
			return pattern->text;
		count++;
	}

	/* There are not so many. */
	return "";
}

/* Assembles a text for x86_64; the text must be accepted. */
static struct zc_obj *
assemble(
	const char *text)
{
	struct zc_diag diag;
	struct zc_obj *object;
	char message[TEXT_MAX];
	FILE *log;
	int status;

	/* An empty object for the target, filled by the assembler. */
	log = open_log(&diag);
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_x86_64);
	status = as_assemble("test.s", text, strlen(text), &zc_target_x86_64, object, &diag);
	read_log(log, message, sizeof(message));
	if (status != 0)
		fprintf(stderr, "assembly of the test text failed:\n%s\n", message);
	CHECK_I64(status, 0);
	fclose(log);

	/* The object. */
	return object;
}

/* Links an assembled text as a shared object (or a PIE) with a version script text (NULL for none) and reads the output back. */
static void
link_text(
	struct linked *result,
	enum lk_output_kind kind,
	const char *script,
	const char *icf,
	const char *text)
{
	struct lk_input inputs[1];
	struct zc_vec words_inputs;
	struct zc_diag diag;
	struct lk_options options;
	struct zc_obj *object;
	char *words[2];
	FILE *log;
	FILE *file;
	size_t index;
	long length;

	/* The options; a shared object has no entry. */
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = kind;
	options.output = output_path;
	if (kind == LK_OUTPUT_SHARED)
		options.entry = NULL;
	log = open_log(&diag);
	if (script != NULL) {
		write_script(script);
		options.version_script = script_path;
	}
	if (icf != NULL) {
		zc_vec_init(&words_inputs, sizeof(struct lk_input));
		words[0] = (char *)icf;
		index = 0;
		CHECK_I64(lk_options_parse_word(&options, &words_inputs, words, 1, &index, &diag), 0);
		zc_vec_free(&words_inputs);
	}

	/* The one object. */
	object = assemble(text);
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = object;
	inputs[0].name = "a.o";

	/* Runs the link. */
	remove(output_path);
	memset(result, 0, sizeof(*result));
	result->status = lk_link(&options, inputs, 1, &diag);
	read_log(log, result->message, sizeof(result->message));
	fclose(log);
	zc_obj_free(object);
	free(object);

	/* A link that failed wrote nothing. */
	file = fopen(output_path, "rb");
	if (result->status != 0) {
		CHECK(file == NULL);
		if (file != NULL)
			fclose(file);
		return;
	}

	/* A link that worked wrote the file; read it. */
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	fseek(file, 0, SEEK_SET);
	result->size = (size_t)length;
	result->bytes = zc_xmalloc(result->size);
	CHECK_U64(fread(result->bytes, 1, result->size, file), result->size);
	fclose(file);
	remove(output_path);
}

/* Frees what link_text read. */
static void
release(
	struct linked *result)
{
	/* The bytes of the output file, if there were any. */
	free(result->bytes);
	result->bytes = NULL;
}

/* Finds a section header of the output by name: returns the header's address in the image, or NULL. */
static const unsigned char *
find_header(
	const struct linked *result,
	const char *name)
{
	const unsigned char *names;
	const unsigned char *header;
	uint64_t table;
	unsigned count;
	unsigned names_index;
	unsigned index;

	/* e_shoff at 0x28, e_shnum at 0x3c, e_shstrndx at 0x3e; each header is 64 bytes. */
	table = le(result->bytes + 0x28, 8);
	count = (unsigned)le(result->bytes + 0x3c, 2);
	names_index = (unsigned)le(result->bytes + 0x3e, 2);
	CHECK(table + (uint64_t)count * 64U <= result->size);
	names = result->bytes + le(result->bytes + table + (uint64_t)names_index * 64U + 0x18, 8);

	/* Looks at each section's name. */
	for (index = 1; index < count; index++) {
		header = result->bytes + table + (uint64_t)index * 64U;
		if (strcmp((const char *)names + le(header, 4), name) == 0)
			return header;
	}

	/* No section of that name. */
	return NULL;
}

/* Reads the symbols of .symtab or .dynsym of the output into a view; the section must exist. */
static void
read_table(
	const struct linked *result,
	const char *name,
	struct table_view *view)
{
	const unsigned char *header;
	const unsigned char *entry;
	const unsigned char *strings;
	const unsigned char *string_header;
	uint64_t table;
	unsigned index;

	/* The section header, and the string table its sh_link names. */
	memset(view, 0, sizeof(*view));
	header = find_header(result, name);
	CHECK(header != NULL);
	if (header == NULL)
		return;
	table = le(result->bytes + 0x28, 8);
	string_header = result->bytes + table + le(header + 0x28, 4) * 64U;
	strings = result->bytes + le(string_header + 0x18, 8);
	view->info = (unsigned)le(header + 0x2c, 4);
	view->count = (unsigned)(le(header + 0x20, 8) / SYM_SIZE);
	CHECK(view->count <= NAMES_MAX);
	if (view->count > NAMES_MAX)
		view->count = NAMES_MAX;

	/* Each entry's name and binding. */
	for (index = 0; index < view->count; index++) {
		entry = result->bytes + le(header + 0x18, 8) + (uint64_t)index * SYM_SIZE;
		strncpy(view->names[index], (const char *)strings + le(entry, 4), sizeof(view->names[index]) - 1U);
		view->bindings[index] = (unsigned)(entry[4] >> 4);
		view->visibilities[index] = (unsigned)(entry[5] & 3U);
	}
}

/* Finds a name in a view: its index, or 0 when the table has no such name. */
static unsigned
view_find(
	const struct table_view *view,
	const char *name)
{
	unsigned index;

	/* Entry 0 is the null symbol. */
	for (index = 1; index < view->count; index++) {
		if (strcmp(view->names[index], name) == 0)
			return index;
	}

	/* No such name. */
	return 0;
}

/* Tells whether text contains needle: 1 or 0. */
static int
contains(
	const char *text,
	const char *needle)
{
	/* The first position of the needle, if any. */
	if (strstr(text, needle) == NULL)
		return 0;

	/* Found. */
	return 1;
}

/* Checks the script `{ global: a; b_*; local: *; };`: two global patterns and one local. */
static void
test_grammar(void)
{
	struct lk_version_script script;
	char message[TEXT_MAX];
	int status;

	/* The patterns go to their lists in the order written. */
	status = load_text("{ global: a; b_*; local: *; };", &script, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_U64(pattern_count(&script, 0), 2);
	CHECK_U64(pattern_count(&script, 1), 1);
	CHECK_STR(pattern_text(&script, 0, 0), "a");
	CHECK_STR(pattern_text(&script, 0, 1), "b_*");
	CHECK_STR(pattern_text(&script, 1, 0), "*");
	lk_version_free(&script);

	/* Local first, then global, newlines between the words, and brackets in a pattern. */
	status = load_text("{\n\tlocal:\n\t\tx[0-9]?;\n\tglobal:\n\t\ty;\n};\n", &script, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_U64(pattern_count(&script, 0), 1);
	CHECK_U64(pattern_count(&script, 1), 1);
	CHECK_STR(pattern_text(&script, 1, 0), "x[0-9]?");
	lk_version_free(&script);

	/* Patterns before any label are global, and an empty node is accepted. */
	status = load_text("{ p; q; };", &script, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_U64(pattern_count(&script, 0), 2);
	CHECK_U64(pattern_count(&script, 1), 0);
	lk_version_free(&script);
	status = load_text("{ };", &script, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_U64(pattern_count(&script, 0), 0);
	lk_version_free(&script);
}

/* A comment between words is skipped, one that spans lines too, and an unfinished one is an error. */
static void
test_comment(void)
{
	struct lk_version_script script;
	char message[TEXT_MAX];
	int status;

	/* Comments before the node, inside it and after the labels. */
	status = load_text("/* x */ { global: /* y */ a; /* two\nlines */ };", &script, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_U64(pattern_count(&script, 0), 1);
	CHECK_STR(pattern_text(&script, 0, 0), "a");
	lk_version_free(&script);

	/* A "#" comment runs to the end of its line, before, inside and after the node, and at the end of the file. */
	status = load_text("# head\n{ global: a; # tail; b;\n\tlocal: *; #\n};\n# end", &script, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_U64(pattern_count(&script, 0), 1);
	CHECK_U64(pattern_count(&script, 1), 1);
	CHECK_STR(pattern_text(&script, 0, 0), "a");
	lk_version_free(&script);

	/* The line of a mistake after a "#" comment is counted. */
	status = load_text("# one\n# two\n{ global: a };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, ":3:"));
	lk_version_free(&script);

	/* A comment that never ends. */
	status = load_text("{ global: a; /* never", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, "unterminated comment"));
	lk_version_free(&script);
}

/* A named node, a broken extern block and other shapes are errors with a message. */
static void
test_refusals(void)
{
	struct lk_version_script script;
	char message[TEXT_MAX];
	int status;

	/* A node with a name. */
	status = load_text("V1 { global: a; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, "named version nodes are not supported"));
	lk_version_free(&script);

	/* An extern block of another language, of none, without its brace, with a label inside, and without its semicolon. */
	status = load_text("{ global: extern \"Java\" { x; }; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, "neither \"C\" nor \"C++\""));
	lk_version_free(&script);
	status = load_text("{ global: extern { x; }; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, "expected a language"));
	lk_version_free(&script);
	status = load_text("{ global: extern \"C\" x; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, "expected `{'"));
	lk_version_free(&script);
	status = load_text("{ extern \"C\" { local: x; }; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, "in an extern block"));
	lk_version_free(&script);
	status = load_text("{ extern \"C\" { x; } };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, "after an extern block"));
	lk_version_free(&script);

	/* A string that does not end on its line, and a string where a label goes. */
	status = load_text("{ global: \"api_x\n; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, ":1:"));
	CHECK(contains(message, "unterminated string"));
	lk_version_free(&script);
	status = load_text("{ \"global\": a; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	lk_version_free(&script);

	/* A second node after the first. */
	status = load_text("{ global: a; }; { global: b; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	lk_version_free(&script);

	/* A label that is repeated, an unknown label, a pattern without its semicolon, no semicolon after the brace. */
	status = load_text("{ global: a; global: b; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, "`global:' appears twice"));
	lk_version_free(&script);
	status = load_text("{ other: a; };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	lk_version_free(&script);
	status = load_text("{ global: a };", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	lk_version_free(&script);
	status = load_text("{ global: a; }", &script, message, sizeof(message));
	CHECK_I64(status, -1);
	lk_version_free(&script);

	/* A file that is not there. */
	remove(script_path);
	{
		struct zc_diag diag;
		FILE *log;

		log = open_log(&diag);
		status = lk_version_load(script_path, &script, &diag);
		read_log(log, message, sizeof(message));
		fclose(log);
		CHECK_I64(status, -1);
		CHECK(contains(message, "cannot read the version script"));
		lk_version_free(&script);
	}
}

/* Names in double quotes, and the patterns of extern blocks, go to the side of the label before them. */
static void
test_strings_and_extern(void)
{
	struct lk_version_script script;
	char message[TEXT_MAX];
	int status;

	/* A string is the text between its quotes, a word of the grammar among them. */
	status = load_text("{ global: \"a b\"; \"extern\"; local: \"x*\"; };", &script, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_STR(message, "");
	CHECK_U64(pattern_count(&script, 0), 2);
	CHECK_STR(pattern_text(&script, 0, 0), "a b");
	CHECK_STR(pattern_text(&script, 0, 1), "extern");
	CHECK_STR(pattern_text(&script, 1, 0), "x*");
	lk_version_free(&script);

	/* The last pattern of a block may go without its semicolon; a block may be empty. */
	status = load_text("{ extern \"C\" { a; b }; c; local: extern \"C++\" { ns::d*; ns::~e; \"f(int, char)\"; }; extern \"C\" { }; g; };", &script, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_STR(message, "");
	CHECK_U64(pattern_count(&script, 0), 3);
	CHECK_STR(pattern_text(&script, 0, 0), "a");
	CHECK_STR(pattern_text(&script, 0, 1), "b");
	CHECK_STR(pattern_text(&script, 0, 2), "c");
	CHECK_U64(pattern_count(&script, 1), 4);
	CHECK_STR(pattern_text(&script, 1, 0), "ns::d*");
	CHECK_STR(pattern_text(&script, 1, 1), "ns::~e");
	CHECK_STR(pattern_text(&script, 1, 2), "f(int, char)");
	CHECK_STR(pattern_text(&script, 1, 3), "g");
	lk_version_free(&script);
}

/* A string is never a wildcard; an extern "C++" pattern matches the names that are not mangled, and a mangled name it could mean is an error. */
static void
test_strings_and_extern_link(void)
{
	struct linked result;
	struct table_view dynsym;

	/* The same characters, in quotes and not. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: \"api_*\"; \"api_y\"; local: *; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK_U64(dynsym.count, 2);
		CHECK(view_find(&dynsym, "api_y") != 0);
	}
	release(&result);

	/* A name and a wildcard of extern blocks. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: extern \"C++\" { api_*; }; extern \"C\" { internal_z }; local: *; extern \"C++\" { api_x; }; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK_U64(dynsym.count, 3);
		CHECK(view_find(&dynsym, "api_y") != 0);
		CHECK(view_find(&dynsym, "internal_z") != 0);
	}
	release(&result);

	/* A mangled name the script has no way to tell from a C++ pattern. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: extern \"C++\" { f*; }; local: *; };", NULL, THREE_FUNCTIONS "\t.globl _Z1fv\n_Z1fv:\tret\n");
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "`_Z1fv'"));
	release(&result);

	/* The mangled name written out, and the lone "*" of a C++ block, are clear. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: extern \"C++\" { f*; }; _Z1fv; local: *; };", NULL, THREE_FUNCTIONS "\t.globl _Z1fv\n_Z1fv:\tret\n");
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK_U64(dynsym.count, 2);
		CHECK(view_find(&dynsym, "_Z1fv") != 0);
	}
	release(&result);
	link_text(&result, LK_OUTPUT_SHARED, "{ global: api_x; local: extern \"C++\" { *; }; };", NULL, THREE_FUNCTIONS "\t.globl _Z1fv\n_Z1fv:\tret\n");
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK_U64(dynsym.count, 2);
		CHECK(view_find(&dynsym, "api_x") != 0);
	}
	release(&result);
}

/* The exports.map files of the desktop libraries are read with no error. */
static void
test_real_scripts(void)
{
	static const char *const libraries[] = { "libvulkan", "libwayland" };
	struct lk_version_script script;
	struct zc_diag diag;
	char path[512];
	char message[TEXT_MAX];
	const char *marker;
	FILE *log;
	size_t index;
	int status;

	/* The tree's place, found from this file's own path. */
	marker = strstr(__FILE__, "/userland/base/cc/tests/unit/");
	CHECK(marker != NULL);
	if (marker == NULL)
		return;

	/* Each library's script loads, and each ends with "local: *". */
	for (index = 0; index < sizeof(libraries) / sizeof(libraries[0]); index++) {
		sprintf(path, "%.*s/userland/desktop/%s/exports.map", (int)(marker - __FILE__), __FILE__, libraries[index]);
		log = open_log(&diag);
		status = lk_version_load(path, &script, &diag);
		read_log(log, message, sizeof(message));
		fclose(log);
		CHECK_I64(status, 0);
		CHECK_U64(diag.error_count, 0);
		CHECK(pattern_count(&script, 0) >= 1);
		CHECK_U64(pattern_count(&script, 1), 1);
		CHECK_STR(pattern_text(&script, 1, 0), "*");
		lk_version_free(&script);
	}
}

/* A shared object linked with `global: api_*; local: *;` exports the two api names and not the internal one. */
static void
test_shared_link(void)
{
	struct linked result;
	struct table_view dynsym;
	struct table_view symtab;
	unsigned index;

	/* The link works. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: api_*; local: *; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;

	/* The dynamic symbol table has the two exported names and not the internal one. */
	read_table(&result, ".dynsym", &dynsym);
	CHECK(view_find(&dynsym, "api_x") != 0);
	CHECK(view_find(&dynsym, "api_y") != 0);
	CHECK_U64(view_find(&dynsym, "internal_z"), 0);
	CHECK_U64(dynsym.count, 3);

	/* The static symbol table still has it, as a local symbol, ahead of every global one. */
	read_table(&result, ".symtab", &symtab);
	index = view_find(&symtab, "internal_z");
	CHECK(index != 0);
	CHECK_U64(symtab.bindings[index], BIND_LOCAL);
	CHECK_U64(symtab.bindings[view_find(&symtab, "api_x")], BIND_GLOBAL);
	CHECK_U64(symtab.bindings[view_find(&symtab, "api_y")], BIND_GLOBAL);
	CHECK(index < symtab.info);

	/* sh_info is the index of the first global: every entry before it is local, and it and the entries after it are global. */
	CHECK(symtab.info >= 1);
	CHECK(symtab.info < symtab.count);
	for (index = 1; index < symtab.info; index++)
		CHECK_U64(symtab.bindings[index], BIND_LOCAL);
	for (index = symtab.info; index < symtab.count; index++)
		CHECK(symtab.bindings[index] != BIND_LOCAL);
	release(&result);
}

/* An exact name in "global:" beats a "local: *;", and an exact "local:" name beats a glob in "global:". */
static void
test_precedence(void)
{
	struct linked result;
	struct table_view dynsym;

	/* The exact global name is exported though the local pattern is a wildcard that matches it. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: internal_z; local: *; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK_U64(dynsym.count, 2);
		CHECK(view_find(&dynsym, "internal_z") != 0);
		CHECK_U64(view_find(&dynsym, "api_x"), 0);
	}
	release(&result);

	/* The exact local name wins over the wildcard of "global:". */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: api_*; internal_*; local: api_y; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK(view_find(&dynsym, "api_x") != 0);
		CHECK_U64(view_find(&dynsym, "api_y"), 0);
		CHECK(view_find(&dynsym, "internal_z") != 0);
	}
	release(&result);

	/* A wildcard of "global:" wins over a wildcard of "local:". */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: api_*; local: a*; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK(view_find(&dynsym, "api_x") != 0);
		CHECK(view_find(&dynsym, "api_y") != 0);
		CHECK(view_find(&dynsym, "internal_z") != 0);
	}
	release(&result);

	/* The lone "*" of "global:" comes after every wildcard of "local:", as in GNU ld and lld. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: *; local: internal_*; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK(view_find(&dynsym, "api_x") != 0);
		CHECK(view_find(&dynsym, "api_y") != 0);
		CHECK_U64(view_find(&dynsym, "internal_z"), 0);
	}
	release(&result);

	/* A wildcard of "global:" still beats the lone "*" of "local:", and an exact local name beats the lone "*" of "global:". */
	link_text(&result, LK_OUTPUT_SHARED, "{ local: *; api_y; global: *; api_?; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK(view_find(&dynsym, "api_x") != 0);
		CHECK_U64(view_find(&dynsym, "api_y"), 0);
		CHECK(view_find(&dynsym, "internal_z") != 0);
	}
	release(&result);
}

/* A hidden definition is a local symbol of the static symbol table that keeps its visibility, and stays out of the dynamic one. */
static void
test_hidden_local(void)
{
	struct linked result;
	struct table_view dynsym;
	struct table_view symtab;
	unsigned index;

	/* A shared object with a hidden function besides the three. */
	link_text(&result, LK_OUTPUT_SHARED, NULL, NULL, THREE_FUNCTIONS "\t.globl hid\n\t.hidden hid\n\t.type hid,@function\nhid:\tret\n");
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;

	read_table(&result, ".dynsym", &dynsym);
	CHECK_U64(view_find(&dynsym, "hid"), 0);
	read_table(&result, ".symtab", &symtab);
	index = view_find(&symtab, "hid");
	CHECK(index != 0);
	CHECK_U64(symtab.bindings[index], BIND_LOCAL);
	CHECK_U64(symtab.visibilities[index], ZC_STV_HIDDEN);
	CHECK(index < symtab.info);
	CHECK_U64(symtab.bindings[view_find(&symtab, "api_x")], BIND_GLOBAL);

	/* Every entry before sh_info is local, and every one from it on is not. */
	for (index = 1; index < symtab.info; index++)
		CHECK_U64(symtab.bindings[index], BIND_LOCAL);
	for (index = symtab.info; index < symtab.count; index++)
		CHECK(symtab.bindings[index] != BIND_LOCAL);
	release(&result);
}

/* An exact name in both lists is an error of the link; a script without "local:" keeps all three. */
static void
test_conflict_and_no_local(void)
{
	struct linked result;
	struct table_view dynsym;

	/* The same name in both lists. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: api_x; local: api_x; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "both global and local"));
	release(&result);

	/* No "local:": nothing is made local. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: api_x; };", NULL, THREE_FUNCTIONS);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK(view_find(&dynsym, "api_x") != 0);
		CHECK(view_find(&dynsym, "api_y") != 0);
		CHECK(view_find(&dynsym, "internal_z") != 0);
	}
	release(&result);
}

/* Reads the symbol names that the relocations of .rela.dyn with a given type name; returns how many name `symbol_name`. */
static unsigned
count_relocations_of(
	const struct linked *result,
	const struct table_view *dynsym,
	const char *symbol_name,
	unsigned type)
{
	const unsigned char *header;
	const unsigned char *entry;
	uint64_t offset;
	uint64_t size;
	uint64_t position;
	uint64_t info;
	unsigned count;
	unsigned symbol;

	/* No .rela.dyn means no relocation at all. */
	header = find_header(result, ".rela.dyn");
	if (header == NULL)
		return 0;
	offset = le(header + 0x18, 8);
	size = le(header + 0x20, 8);

	/* Each entry's type is the low half of r_info and its symbol index the high half. */
	count = 0;
	for (position = 0; position + RELA_SIZE <= size; position += RELA_SIZE) {
		entry = result->bytes + offset + position;
		info = le(entry + 8, 8);
		symbol = (unsigned)(info >> 32);
		if ((unsigned)(info & 0xffffffffU) != type)
			continue;
		if (symbol == 0 || symbol >= dynsym->count)
			continue;
		if (strcmp(dynsym->names[symbol], symbol_name) == 0)
			count++;
	}

	/* The number. */
	return count;
}

/* A variable the script makes local is not reached through a GLOB_DAT slot and is not in .dynsym. */
static void
test_local_data(void)
{
	struct linked result;
	struct table_view dynsym;
	struct table_view symtab;
	unsigned index;

	/* Without a script the GOT slot of the variable is resolved by the loader: it is in .dynsym and has a GLOB_DAT. */
	link_text(&result, LK_OUTPUT_SHARED, NULL, NULL, READS_COUNTER);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		read_table(&result, ".dynsym", &dynsym);
		CHECK(view_find(&dynsym, "internal_counter") != 0);
		CHECK_U64(count_relocations_of(&result, &dynsym, "internal_counter", R_GLOB_DAT), 1);
	}
	release(&result);

	/* With the script the variable binds inside the object: no relocation names it, and it is not in .dynsym. */
	link_text(&result, LK_OUTPUT_SHARED, "{ global: api_*; local: *; };", NULL, READS_COUNTER);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	read_table(&result, ".dynsym", &dynsym);
	CHECK_U64(view_find(&dynsym, "internal_counter"), 0);
	CHECK(view_find(&dynsym, "api_f") != 0);
	CHECK_U64(count_relocations_of(&result, &dynsym, "internal_counter", R_GLOB_DAT), 0);

	/* .symtab lists it as a local symbol, and sh_info points at the first global. */
	read_table(&result, ".symtab", &symtab);
	index = view_find(&symtab, "internal_counter");
	CHECK(index != 0);
	CHECK_U64(symtab.bindings[index], BIND_LOCAL);
	CHECK(index < symtab.info);
	CHECK_U64(symtab.bindings[symtab.info], BIND_GLOBAL);
	release(&result);
}

/* A position-independent executable reads the script and changes nothing in its output. */
static void
test_pie_unchanged(void)
{
	struct linked plain;
	struct linked scripted;

	/* The same text, linked with and without the script. */
	link_text(&plain, LK_OUTPUT_PIE, NULL, NULL, START_TEXT THREE_FUNCTIONS);
	link_text(&scripted, LK_OUTPUT_PIE, "{ global: api_*; local: *; };", NULL, START_TEXT THREE_FUNCTIONS);
	CHECK_I64(plain.status, 0);
	CHECK_I64(scripted.status, 0);
	CHECK_U64(scripted.size, plain.size);
	if (plain.bytes != NULL && scripted.bytes != NULL && plain.size == scripted.size)
		CHECK(memcmp(plain.bytes, scripted.bytes, plain.size) == 0);
	release(&plain);
	release(&scripted);

	/* The script of an executable is still read: a script with an error is an error. */
	link_text(&plain, LK_OUTPUT_PIE, "V1 { global: a; };", NULL, START_TEXT THREE_FUNCTIONS);
	CHECK_I64(plain.status, -1);
	CHECK(contains(plain.message, "named version nodes are not supported"));
	release(&plain);
}

/* --icf=all, safe and none leave the output as it is without them. */
static void
test_icf(void)
{
	static const char *const modes[] = { "--icf=none", "--icf=safe", "--icf=all" };
	struct linked plain;
	struct linked other;
	size_t index;

	/* The link with no option. */
	link_text(&plain, LK_OUTPUT_SHARED, NULL, NULL, THREE_FUNCTIONS);
	CHECK_I64(plain.status, 0);

	/* The link with each mode gives the same bytes. */
	for (index = 0; index < sizeof(modes) / sizeof(modes[0]); index++) {
		link_text(&other, LK_OUTPUT_SHARED, NULL, modes[index], THREE_FUNCTIONS);
		CHECK_I64(other.status, 0);
		CHECK_U64(other.size, plain.size);
		if (plain.bytes != NULL && other.bytes != NULL && other.size == plain.size)
			CHECK(memcmp(plain.bytes, other.bytes, plain.size) == 0);
		release(&other);
	}
	release(&plain);
}

int
main(void)
{
	const char *directory;
	int status;

	/* The files of the tests are in the temporary directory and named after the process. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(output_path, "%s/zcc-ldversion-%lu.out", directory, (unsigned long)getpid());
	sprintf(script_path, "%s/zcc-ldversion-%lu.map", directory, (unsigned long)getpid());

	/* Runs the tests in the order they are written. */
	test_grammar();
	test_comment();
	test_refusals();
	test_strings_and_extern();
	test_strings_and_extern_link();
	test_real_scripts();
	test_shared_link();
	test_precedence();
	test_hidden_local();
	test_conflict_and_no_local();
	test_local_data();
	test_pie_unchanged();
	test_icf();

	/* The script file the tests made is no longer needed. */
	remove(script_path);

	/* The summary line the runner reads. */
	status = check_report("test_ld_version");
	return status;
}
