/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the assembler text that C source carries: asm declarations
 * at file scope, asm labels on declarations, and the assembler's .incbin
 * directive that such text uses to embed a file.  Also what the object says
 * of a symbol that the unit only refers to.
 *
 * Every expectation is worked out by hand from the meaning of the
 * construct, not from the output of the tools: a file-scope asm text goes to
 * the assembler as written, after the code of the unit and in source order; an
 * asm label replaces the symbol name of the declaration with the text of the
 * label; .incbin appends the bytes of a file, from a byte offset skip for a
 * count of bytes, and looks for the file in the current directory and then in
 * the include directories in order.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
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
#include "ir/ir.h"
#include "fe/fe.h"
#include "cg/cg.h"
#include "as/as.h"
#include "tests/unit/fe_testlib.h"

/* The longest path or command the tests build. */
#define PATH_MAX_TEST 2048

/* The size one byte over the largest file .incbin takes: 64 MiB and one byte. */
#define INCBIN_TOO_LARGE 0x4000001L

/*
 * The directory made for this run alone.
 *
 * It is filled by work_setup before the first test; the files the tests write
 * go into it, and it is never emptied while the program runs.
 */
static char run_directory[PATH_MAX_TEST];

/*
 * A C unit translated, written as assembly and assembled for x86_64.
 */
struct built {
	struct fe_test_unit unit;
	struct zc_buf text;
	struct zc_obj obj;
	int opened;
	int has_text;
	int assembled;
};

static void work_setup(void);
static void write_file_in_run(const char *name, const unsigned char *bytes, size_t size);
static void make_directory_in_run(const char *name);
static int assemble_text(const char *text, const char *const *directories, size_t directory_count, struct zc_obj *obj, struct zc_buf *messages);
static int built_make(struct built *built, const char *source, int pic);
static void built_free(struct built *built);
static const struct zc_obj_section *object_section(const struct zc_obj *obj, const char *name);
static int section_has_bytes(const struct zc_obj *obj, const char *name, const unsigned char *expected, size_t size);
static int relocation_names_symbol(const struct zc_obj *obj, const char *section_name, const char *symbol_name);
static int run_command(const char *command);
static const char *host_binaries(const char *test);
static int tree_root(char *root, size_t size);
static uint64_t read_le(const unsigned char *bytes, unsigned count);
static long count_named_dynamic_relocations(const struct zc_buf *image);

static void test_incbin_whole_file(void);
static void test_incbin_skip_and_count(void);
static void test_incbin_search_order(void);
static void test_incbin_out_of_range(void);
static void test_incbin_unusable_file(void);
static void test_file_asm_and_label(void);
static void test_file_asm_order(void);
static void test_asm_label_function(void);
static void test_asm_label_object(void);
static void test_asm_label_errors(void);
static void test_asm_label_after_use(void);
static void test_asm_label_shared_name(void);
static void test_asm_identifier_in_c(void);
static void test_reference_visibility(void);
static void test_ir_text_roundtrip(void);
static void test_pie_link(void);
static void test_fonts_compile(void);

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
	snprintf(work_directory, sizeof(work_directory), "%s/zcc-test-fe-asm-XXXXXX", temporary);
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
	const unsigned char *bytes,
	size_t size)
{
	char path[PATH_MAX_TEST];
	int error;

	/* The run's directory and the name. */
	CHECK(strlen(run_directory) + strlen(name) + 2 < sizeof(path));
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	error = zc_file_write(path, bytes, size, 0644);
	CHECK_I64(error, 0);
}

/* Makes a directory inside the run's directory. */
static void
make_directory_in_run(
	const char *name)
{
	char path[PATH_MAX_TEST];
	int status;

	/* The run's directory and the name. */
	CHECK(strlen(run_directory) + strlen(name) + 2 < sizeof(path));
	snprintf(path, sizeof(path), "%s/%s", run_directory, name);
	status = mkdir(path, 0777);
	CHECK_I64(status, 0);
}

/*
 * Assembles text for x86_64 with .incbin searching the directories: the status of the assembler.
 *
 * The messages of the assembler are appended to messages (terminated).  obj is
 * initialized here and the caller frees it.
 */
static int
assemble_text(
	const char *text,
	const char *const *directories,
	size_t directory_count,
	struct zc_obj *obj,
	struct zc_buf *messages)
{
	struct zc_diag diag;
	char buffer[4096];
	FILE *stream;
	size_t count;
	int status;

	/* The diagnostics go to a stream that is read back. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "as", stream);

	/* Assembles the text into a fresh object. */
	zc_obj_init(obj, &zc_target_x86_64);
	status = as_assemble_with_paths("t.s", text, strlen(text), &zc_target_x86_64, directories, directory_count, obj, &diag);

	/* Keeps what the assembler said. */
	fflush(stream);
	rewind(stream);
	count = fread(buffer, 1, sizeof(buffer) - 1, stream);
	buffer[count] = '\0';
	zc_buf_puts(messages, buffer);
	zc_buf_putc(messages, 0);
	messages->length--;
	fclose(stream);
	return status;
}

/*
 * Translates a C source for x86_64 and assembles the code: 0, or -1 after the failed checks.
 *
 * When the source has errors the front end's messages stay in built->unit and
 * built->assembled is 0.  The caller always calls built_free.
 */
static int
built_make(
	struct built *built,
	const char *source,
	int pic)
{
	int status;

	built->opened = 0;
	built->has_text = 0;
	built->assembled = 0;

	/* Opens and translates the unit. */
	status = fe_test_open(&built->unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	built->opened = 1;
	built->unit.module.pic = pic;
	status = fe_test_compile(&built->unit);
	if (status != 0)
		return -1;

	/* Writes the assembly text of the module. */
	zc_buf_init(&built->text);
	built->has_text = 1;
	status = cg_compile(&built->unit.module, 0, &built->text, &built->unit.diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* Assembles it. */
	zc_obj_init(&built->obj, &zc_target_x86_64);
	status = as_assemble("unit.s", (const char *)built->text.data, built->text.length, &zc_target_x86_64, &built->obj, &built->unit.diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		zc_obj_free(&built->obj);
		return -1;
	}

	built->assembled = 1;

	/* Succeeded: the object is ready. */
	return 0;
}

/* Frees what built_make made. */
static void
built_free(
	struct built *built)
{
	if (built->assembled != 0)
		zc_obj_free(&built->obj);

	if (built->has_text != 0)
		zc_buf_free(&built->text);

	if (built->opened != 0)
		fe_test_close(&built->unit);
}

/* Returns the section called name of an object, or NULL. */
static const struct zc_obj_section *
object_section(
	const struct zc_obj *obj,
	const char *name)
{
	uint32_t index;

	index = zc_obj_find_section(obj, name);
	if (index == ZC_OBJ_NONE)
		return NULL;

	/* Succeeded: the section. */
	return zc_obj_section_at(obj, index);
}

/* Tells whether the section holds exactly the bytes: 1 or 0. */
static int
section_has_bytes(
	const struct zc_obj *obj,
	const char *name,
	const unsigned char *expected,
	size_t size)
{
	const struct zc_obj_section *section;
	int different;

	/* The section has to exist and have the size. */
	section = object_section(obj, name);
	if (section == NULL)
		return 0;

	if (section->data.length != size)
		return 0;

	/* The bytes have to agree. */
	if (size == 0)
		return 1;

	different = memcmp(section->data.data, expected, size);
	if (different != 0)
		return 0;

	/* Succeeded: the section holds the bytes. */
	return 1;
}

/* Tells whether a relocation of the section is against the symbol of the name: 1 or 0. */
static int
relocation_names_symbol(
	const struct zc_obj *obj,
	const char *section_name,
	const char *symbol_name)
{
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	size_t index;

	section = object_section(obj, section_name);
	if (section == NULL)
		return 0;

	/* Looks at the symbol of each relocation. */
	for (index = 0;
	     index < section->relocs.count;
	     index++) {
		reloc = zc_vec_at(&section->relocs, index);
		if (reloc->symbol == 0)
			continue;

		symbol = zc_obj_symbol_at(obj, reloc->symbol);
		if (strcmp(symbol->name, symbol_name) == 0)
			return 1;
	}

	/* No relocation names it. */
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
 * Finds the root of the source tree from the current directory (which is
 * the directory of the C compiler's tools inside the tree): 0, or -1.
 */
static int
tree_root(
	char *root,
	size_t size)
{
	char current[PATH_MAX_TEST];
	const char *suffix;
	size_t length;
	size_t suffix_length;

	/* The tests are started from userland/base/cc of the tree. */
	if (getcwd(current, sizeof(current)) == NULL)
		return -1;

	suffix = "/userland/base/cc";
	suffix_length = strlen(suffix);
	length = strlen(current);
	if (length <= suffix_length)
		return -1;

	if (strcmp(current + length - suffix_length, suffix) != 0)
		return -1;

	if (length - suffix_length + 1 > size)
		return -1;

	/* The root is the path without that suffix. */
	memcpy(root, current, length - suffix_length);
	root[length - suffix_length] = '\0';

	/* Succeeded: the root of the tree. */
	return 0;
}

/*
 * A file of the four bytes "abcd" included whole goes into .data as
 * 61 62 63 64, by an absolute path and by a path under an include directory.
 */
static void
test_incbin_whole_file(void)
{
	static const unsigned char expected[4] = { 0x61, 0x62, 0x63, 0x64 };
	static const unsigned char contents[4] = { 'a', 'b', 'c', 'd' };
	const char *directories[1];
	struct zc_obj obj;
	struct zc_buf messages;
	char text[PATH_MAX_TEST + 64];
	int status;

	write_file_in_run("f", contents, sizeof(contents));

	/* An absolute path is used as it is. */
	snprintf(text, sizeof(text), ".data\nx: .incbin \"%s/f\"\n", run_directory);
	zc_buf_init(&messages);
	status = assemble_text(text, NULL, 0, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", expected, sizeof(expected)));
	zc_obj_free(&obj);
	zc_buf_free(&messages);

	/* A relative path is found under the include directory. */
	directories[0] = run_directory;
	zc_buf_init(&messages);
	status = assemble_text(".data\nx: .incbin \"f\"\n", directories, 1, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", expected, sizeof(expected)));
	zc_obj_free(&obj);
	zc_buf_free(&messages);
}

/*
 * ".incbin "f", 1, 2" takes two bytes from offset 1: 62 63.  A skip alone
 * takes the rest: 63 64 from offset 2.  A skip equal to the size takes nothing.
 */
static void
test_incbin_skip_and_count(void)
{
	static const unsigned char contents[4] = { 'a', 'b', 'c', 'd' };
	static const unsigned char middle[2] = { 0x62, 0x63 };
	static const unsigned char tail[2] = { 0x63, 0x64 };
	const char *directories[1];
	struct zc_obj obj;
	struct zc_buf messages;
	int status;

	write_file_in_run("f", contents, sizeof(contents));
	directories[0] = run_directory;

	/* Skip one byte, take two. */
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"f\", 1, 2\n", directories, 1, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", middle, sizeof(middle)));
	zc_obj_free(&obj);
	zc_buf_free(&messages);

	/* Skip two bytes, take the rest. */
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"f\", 2\n", directories, 1, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", tail, sizeof(tail)));
	zc_obj_free(&obj);
	zc_buf_free(&messages);

	/* A skip as large as the file leaves nothing to take, and is not an error. */
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"f\", 4\n", directories, 1, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", tail, 0));
	zc_obj_free(&obj);
	zc_buf_free(&messages);
}

/*
 * The current directory is searched first and then the directories in order:
 * the file of the second directory is found when the first has none, the
 * first directory wins when both have the name, the current directory wins
 * over both, a directory of the searched name is passed over, and a file that
 * is nowhere is an error.
 */
static void
test_incbin_search_order(void)
{
	static const unsigned char first_contents[1] = { '1' };
	static const unsigned char second_contents[1] = { '2' };
	static const unsigned char cwd_contents[1] = { '3' };
	static const unsigned char first_bytes[1] = { 0x31 };
	static const unsigned char second_bytes[1] = { 0x32 };
	static const unsigned char cwd_bytes[1] = { 0x33 };
	char first_dir[PATH_MAX_TEST];
	char second_dir[PATH_MAX_TEST];
	char missing_dir[PATH_MAX_TEST];
	char original[PATH_MAX_TEST];
	const char *directories[2];
	struct zc_obj obj;
	struct zc_buf messages;
	int status;
	int changed;

	make_directory_in_run("d1");
	make_directory_in_run("d2");
	snprintf(first_dir, sizeof(first_dir), "%s/d1", run_directory);
	snprintf(second_dir, sizeof(second_dir), "%s/d2", run_directory);
	snprintf(missing_dir, sizeof(missing_dir), "%s/nowhere", run_directory);
	write_file_in_run("d1/both", first_contents, sizeof(first_contents));
	write_file_in_run("d2/both", second_contents, sizeof(second_contents));
	write_file_in_run("d2/only2", second_contents, sizeof(second_contents));

	/* A file only the second directory has is found there. */
	directories[0] = first_dir;
	directories[1] = second_dir;
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"only2\"\n", directories, 2, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", second_bytes, sizeof(second_bytes)));
	zc_obj_free(&obj);
	zc_buf_free(&messages);

	/* When both have it, the first directory in the list wins. */
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"both\"\n", directories, 2, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", first_bytes, sizeof(first_bytes)));
	zc_obj_free(&obj);
	zc_buf_free(&messages);

	/* A directory that does not exist, and no other place that has the file, make an error that says it could not be opened. */
	directories[0] = missing_dir;
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"only2\"\n", directories, 1, &obj, &messages);
	CHECK_I64(status, -1);
	CHECK(strstr((const char *)messages.data, ".incbin: cannot open 'only2'") != NULL);
	zc_obj_free(&obj);
	zc_buf_free(&messages);

	/* The current directory is a place too: a file only there is found. */
	write_file_in_run("cwdonly", cwd_contents, sizeof(cwd_contents));
	write_file_in_run("both", cwd_contents, sizeof(cwd_contents));
	make_directory_in_run("d1/dirname");
	write_file_in_run("d2/dirname", second_contents, sizeof(second_contents));
	CHECK(getcwd(original, sizeof(original)) != NULL);
	changed = chdir(run_directory);
	CHECK_I64(changed, 0);
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"cwdonly\"\n", directories, 1, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", cwd_bytes, sizeof(cwd_bytes)));
	zc_obj_free(&obj);
	zc_buf_free(&messages);

	/* The file of the current directory wins over the one of a directory with the same name. */
	directories[0] = first_dir;
	directories[1] = second_dir;
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"both\"\n", directories, 2, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", cwd_bytes, sizeof(cwd_bytes)));
	zc_obj_free(&obj);
	zc_buf_free(&messages);

	/* A directory of that name in the first directory is passed over, and the file of the second is found. */
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"dirname\"\n", directories, 2, &obj, &messages);
	CHECK_I64(status, 0);
	CHECK(section_has_bytes(&obj, ".data", second_bytes, sizeof(second_bytes)));
	zc_obj_free(&obj);
	zc_buf_free(&messages);
	changed = chdir(original);
	CHECK_I64(changed, 0);
}

/*
 * A skip larger than the file, a skip plus count larger than the file, and a
 * negative skip are all errors that say the range is outside the file.
 */
static void
test_incbin_out_of_range(void)
{
	static const unsigned char contents[4] = { 'a', 'b', 'c', 'd' };
	static const char *const cases[] = {
		".data\n.incbin \"f\", 5\n",
		".data\n.incbin \"f\", 1, 4\n",
		".data\n.incbin \"f\", 0, 5\n",
		".data\n.incbin \"f\", -1\n"
	};
	const char *directories[1];
	struct zc_obj obj;
	struct zc_buf messages;
	size_t index;
	int status;

	write_file_in_run("f", contents, sizeof(contents));
	directories[0] = run_directory;

	/* Each case is refused with the same message. */
	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		zc_buf_init(&messages);
		status = assemble_text(cases[index], directories, 1, &obj, &messages);
		CHECK_I64(status, -1);
		CHECK(strstr((const char *)messages.data, ".incbin: skip/count is out of the file") != NULL);
		zc_obj_free(&obj);
		zc_buf_free(&messages);
	}
}

/*
 * A file over 64 MiB is refused, and a name that is not a string is refused.
 */
static void
test_incbin_unusable_file(void)
{
	char path[PATH_MAX_TEST];
	const char *directories[1];
	struct zc_obj obj;
	struct zc_buf messages;
	int status;
	int error;
	FILE *file;

	/* A sparse file one byte over the limit: the file is large, but its contents are not stored. */
	snprintf(path, sizeof(path), "%s/big", run_directory);
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		fclose(file);
		error = truncate(path, INCBIN_TOO_LARGE);
		CHECK_I64(error, 0);
	}

	directories[0] = run_directory;
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin \"big\"\n", directories, 1, &obj, &messages);
	CHECK_I64(status, -1);
	CHECK(strstr((const char *)messages.data, ".incbin: file is too large") != NULL);
	zc_obj_free(&obj);
	zc_buf_free(&messages);

	/* The name has to be a quoted string. */
	zc_buf_init(&messages);
	status = assemble_text(".data\n.incbin 5\n", directories, 1, &obj, &messages);
	CHECK_I64(status, -1);
	CHECK(strstr((const char *)messages.data, "expected a quoted file name") != NULL);
	zc_obj_free(&obj);
	zc_buf_free(&messages);
}

/*
 * A file-scope asm text that defines the label L in .rodata with the byte 7,
 * and an extern declaration of L with the asm label "L": the object has the
 * byte 07 in .rodata, the symbol L is in .rodata at offset 0, and the code of
 * f refers to the symbol L.
 */
static void
test_file_asm_and_label(void)
{
	static const unsigned char expected[1] = { 7 };
	static const char source[] =
		"__asm__(\".pushsection .rodata\\nL: .byte 7\\n.popsection\\n\");\n"
		"extern const unsigned char L[] __asm__(\"L\");\n"
		"int f(void) { return L[0]; }\n";
	struct built built;
	const struct zc_obj_symbol *symbol;
	uint32_t index;
	int status;

	status = built_make(&built, source, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(built.unit.diag.error_count, 0);
		CHECK(section_has_bytes(&built.obj, ".rodata", expected, sizeof(expected)));

		/* The label L is defined in .rodata at its start. */
		index = zc_obj_find_symbol(&built.obj, "L");
		CHECK(index != ZC_OBJ_NONE);
		if (index != ZC_OBJ_NONE) {
			symbol = zc_obj_symbol_at(&built.obj, index);
			CHECK_U64(symbol->value, 0);
			CHECK_U64(symbol->section, zc_obj_find_section(&built.obj, ".rodata"));
		}

		/* The code of f reaches L through a relocation against it. */
		CHECK(relocation_names_symbol(&built.obj, ".text", "L"));
	}

	built_free(&built);
}

/*
 * Two asm texts come out in the order they were written, after the code: the
 * bytes 01 and 02 of .data are in that order, and the second label is one byte
 * after the first.
 */
static void
test_file_asm_order(void)
{
	static const unsigned char expected[2] = { 1, 2 };
	static const char source[] =
		"__asm__(\".data\\nA: .byte 1\");\n"
		"int unrelated(void) { return 0; }\n"
		"__asm__(\".data\\nB: .byte 2\\n\");\n";
	struct built built;
	const struct zc_obj_symbol *symbol;
	uint32_t index;
	int status;

	status = built_make(&built, source, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(section_has_bytes(&built.obj, ".data", expected, sizeof(expected)));

		/* The text of the first asm has no newline at its end; the next one still starts on a line of its own. */
		index = zc_obj_find_symbol(&built.obj, "B");
		CHECK(index != ZC_OBJ_NONE);
		if (index != ZC_OBJ_NONE) {
			symbol = zc_obj_symbol_at(&built.obj, index);
			CHECK_U64(symbol->value, 1);
		}
	}

	built_free(&built);
}

/*
 * A function declared with the asm label "real_g" and defined later is the
 * symbol real_g and there is no symbol g, even though g is called in the
 * same unit.
 */
static void
test_asm_label_function(void)
{
	static const char source[] =
		"int g(void) __asm__(\"real_g\");\n"
		"int g(void) { return 1; }\n"
		"int h(void) { return g(); }\n";
	struct built built;
	int status;

	status = built_make(&built, source, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(zc_obj_find_symbol(&built.obj, "real_g") != ZC_OBJ_NONE);
		CHECK(zc_obj_find_symbol(&built.obj, "g") == ZC_OBJ_NONE);
		CHECK(zc_obj_find_symbol(&built.obj, "h") != ZC_OBJ_NONE);
	}

	built_free(&built);
}

/*
 * An object defined with an asm label is the symbol of the label with the
 * initial value in .data; a later declaration without a label still means the
 * same symbol; an extern declaration inside a function may carry a label,
 * and the use of it refers to the label's symbol.
 */
static void
test_asm_label_object(void)
{
	static const unsigned char expected[4] = { 3, 0, 0, 0 };
	static const char source[] =
		"int v __asm__(\"w\") = 3;\n"
		"extern int v;\n"
		"int use(void) { extern int e __asm__(\"ee\"); return v + e; }\n";
	struct built built;
	int status;

	status = built_make(&built, source, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(section_has_bytes(&built.obj, ".data", expected, sizeof(expected)));
		CHECK(zc_obj_find_symbol(&built.obj, "w") != ZC_OBJ_NONE);
		CHECK(zc_obj_find_symbol(&built.obj, "v") == ZC_OBJ_NONE);
		CHECK(relocation_names_symbol(&built.obj, ".text", "ee"));
		CHECK(relocation_names_symbol(&built.obj, ".text", "w"));
	}

	built_free(&built);
}

/*
 * The errors of an asm label: on an object of a block (automatic, static or
 * register) there is no symbol name to replace, a typedef has no symbol, two
 * different labels for one identifier cannot both hold, a wide string is not a
 * label, and an asm label has to be a string.
 */
static void
test_asm_label_errors(void)
{
	static const struct {
		const char *source;
		const char *message;
	} cases[] = {
		{ "int f(void) { int x __asm__(\"y\"); return x; }\n", "asm label on a block-scope declaration is not supported" },
		{ "int f(void) { static int x __asm__(\"y\"); return x; }\n", "asm label on a block-scope declaration is not supported" },
		{ "int f(void) { register int x __asm__(\"y\"); return x; }\n", "invalid register name 'y' for register variable 'x'" },
		{ "typedef int t __asm__(\"y\");\n", "asm label on the typedef" },
		{ "extern int x __asm__(\"a\");\nextern int x __asm__(\"b\");\n", "has two different asm labels" },
		{ "extern int x __asm__(L\"a\");\n", "expected a string literal" },
		{ "extern int x __asm__(1);\n", "expected a string literal" },
		{ "__asm__(L\"nop\");\n", "expected a string literal" },
		{ "__asm__(\"nop\")\nint x;\n", "expected ';'" },
		{ "int x __asm__(\"f\") = 1;\nint f(void) { return x; }\n", "have the same symbol name" },
		{ "int f(void) { return 0; }\nint g(void) __asm__(\"f\");\nint g(void) { return 1; }\n", "have the same symbol name" },
		{ "int a __asm__(\"same\") = 1;\nint b __asm__(\"same\") = 2;\n", "have the same symbol name" },
		{ "int a __asm__(\"same\");\nint b __asm__(\"same\");\n", "have the same symbol name" },
		{ "int same;\nint q __asm__(\"same\");\n", "have the same symbol name" },
		{ "int g;\nint *p = &g;\nextern int g __asm__(\"gg\");\n", "comes after its symbol was used" }
	};
	struct fe_test_unit unit;
	size_t index;
	int status;

	/* Each case is refused with its own message. */
	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		status = fe_test_open(&unit, "x86_64", cases[index].source, 0);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		status = fe_test_compile(&unit);
		CHECK_I64(status, -1);
		CHECK(fe_test_diag_contains(&unit, cases[index].message));
		fe_test_close(&unit);
	}
}

/*
 * An asm label that comes after a use inside a function body is not an
 * error, and every reference, those before the label too, names the label.
 */
static void
test_asm_label_after_use(void)
{
	static const char source[] =
		"extern int g;\n"
		"int use(void) { return g; }\n"
		"extern int g __asm__(\"gg\");\n";
	struct built built;
	int status;

	status = built_make(&built, source, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(relocation_names_symbol(&built.obj, ".text", "gg"));
		CHECK(zc_obj_find_symbol(&built.obj, "g") == ZC_OBJ_NONE);
	}

	built_free(&built);
}

/*
 * Extern declarations that give two identifiers one label, and an extern
 * declaration with the label of an object that is defined, share the symbol
 * and are no error.
 */
static void
test_asm_label_shared_name(void)
{
	static const char source[] =
		"extern int a __asm__(\"s\");\n"
		"extern int b __asm__(\"s\");\n"
		"int c __asm__(\"s\") = 5;\n"
		"int use(void) { return a + b; }\n";
	struct built built;
	int status;

	status = built_make(&built, source, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(zc_obj_find_symbol(&built.obj, "s") != ZC_OBJ_NONE);
		CHECK(relocation_names_symbol(&built.obj, ".text", "s"));
	}

	built_free(&built);
}

/*
 * The plain word asm is an identifier, because the front end has no GNU
 * dialect to turn it into a keyword: a variable may be called asm.  The
 * reserved spellings __asm and __asm__ work the same for the file-scope text.
 */
static void
test_asm_identifier_in_c(void)
{
	static const unsigned char expected[5] = { 1, 0, 0, 0, 9 };
	static const char source[] =
		"int asm = 1;\n"
		"int use(void) { return asm; }\n"
		"__asm(\".data\\nQ: .byte 9\\n\");\n";
	struct built built;
	int status;

	status = built_make(&built, source, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		/* The int asm is four bytes of .data, and the byte of the text follows it. */
		CHECK(zc_obj_find_symbol(&built.obj, "asm") != ZC_OBJ_NONE);
		CHECK(section_has_bytes(&built.obj, ".data", expected, sizeof(expected)));
	}

	built_free(&built);
}

/*
 * Checks that a symbol the unit refers to and does not define carries the
 * visibility its declarations ask for, wherever they stand.
 *
 * Expectations: the GNU C documentation of the visibility attribute (it may
 * be put on an extern declaration) and [GABI] "Symbol Table" (st_other); gcc
 * and clang give each of these symbols the same visibility.
 */
static void
test_reference_visibility(void)
{
	static const struct {
		const char *name;
		unsigned char binding;
		unsigned char visibility;
	} expected[] = {
		{ "in_block", ZC_STB_GLOBAL, ZC_STV_HIDDEN },
		{ "after_name", ZC_STB_GLOBAL, ZC_STV_HIDDEN },
		{ "in_file", ZC_STB_GLOBAL, ZC_STV_HIDDEN },
		{ "called", ZC_STB_GLOBAL, ZC_STV_HIDDEN },
		{ "guarded", ZC_STB_GLOBAL, ZC_STV_PROTECTED },
		{ "maybe", ZC_STB_WEAK, ZC_STV_HIDDEN },
		{ "pointed", ZC_STB_GLOBAL, ZC_STV_HIDDEN },
		{ "added_later", ZC_STB_GLOBAL, ZC_STV_HIDDEN },
		{ "plain", ZC_STB_GLOBAL, ZC_STV_DEFAULT }
	};
	struct built built;
	const struct zc_obj_symbol *symbol;
	uint32_t index;
	size_t number;
	int status;

	status = built_make(&built,
	                    "#define H __attribute__((visibility(\"hidden\")))\n"
	                    "extern int in_file H, plain, added_later, pointed H, not_used H;\n"
	                    "int *pointer = &pointed;\n"
	                    "int f(void) {\n"
	                    "H extern int in_block;\n"
	                    "extern int after_name H, maybe H __attribute__((weak)), not_used_here H;\n"
	                    "extern int guarded __attribute__((visibility(\"protected\")));\n"
	                    "H int called(void);\n"
	                    "return in_block + after_name + in_file + called() + guarded + maybe + added_later + plain;\n"
	                    "}\n"
	                    "int g(void) { extern int added_later H; return added_later; }\n",
	                    0);
	CHECK_I64(status, 0);
	if (status == 0) {
		for (number = 0; number < ZC_COUNTOF(expected); number++) {
			index = zc_obj_find_symbol(&built.obj, expected[number].name);
			CHECK(index != ZC_OBJ_NONE);
			if (index == ZC_OBJ_NONE)
				continue;

			symbol = zc_obj_symbol_at(&built.obj, index);
			CHECK_U64(symbol->section, ZC_OBJ_UNDEF);
			CHECK_U64(symbol->binding, expected[number].binding);
			CHECK_U64(symbol->visibility, expected[number].visibility);
		}

		/* A name that is declared and never used does not become a reference. */
		zc_buf_putc(&built.text, 0);
		CHECK(strstr((const char *)built.text.data, "not_used") == NULL);
	}

	built_free(&built);
}

/*
 * The IR text of a module with three file-scope asm texts is the same after
 * it is read back and printed again, and the texts are the ones written, with
 * the quote, the backslash, the tab and a byte of 0x80 and above kept.
 */
static void
test_ir_text_roundtrip(void)
{
	static const char source[] =
		"__asm__(\"first\\n\");\n"
		"__asm__(\".ascii \\\"q\\\\\\\\\\\\\\\"\\\"\\t\\n\");\n"
		"__asm__(\"\\200last\");\n"
		"int unrelated(void) { return 0; }\n";
	static const char *const expected[3] = {
		"first\n",
		".ascii \"q\\\\\\\"\"\t\n",
		"\200last"
	};
	struct fe_test_unit unit;
	struct ir_module again;
	struct zc_diag diag;
	struct zc_buf first;
	struct zc_buf second;
	size_t index;
	int status;

	status = fe_test_open(&unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&unit);
		return;
	}

	/* The module holds the three texts in the order written. */
	CHECK_U64(unit.module.toplevel_asm.count, 3);
	for (index = 0;
	     index < 3 && index < unit.module.toplevel_asm.count;
	     index++)
		CHECK_STR(*(const char *const *)zc_vec_at(&unit.module.toplevel_asm, index), expected[index]);

	/* Prints the module, reads that text into a new module and prints again. */
	zc_buf_init(&first);
	ir_print(&unit.module, &first);
	zc_buf_putc(&first, 0);
	first.length--;
	zc_diag_init(&diag, "ir", NULL);
	ir_module_init(&again, &zc_target_x86_64, &diag);
	status = ir_parse((const char *)first.data, first.length, "again.ir", &again);
	CHECK_I64(status, 0);
	zc_buf_init(&second);
	ir_print(&again, &second);
	zc_buf_putc(&second, 0);
	second.length--;

	/* The two texts are the same, and the second module holds the same three. */
	CHECK_STR((const char *)second.data, (const char *)first.data);
	CHECK_U64(again.toplevel_asm.count, 3);
	for (index = 0;
	     index < 3 && index < again.toplevel_asm.count;
	     index++)
		CHECK_STR(*(const char *const *)zc_vec_at(&again.toplevel_asm, index), expected[index]);

	zc_buf_free(&first);
	zc_buf_free(&second);
	ir_module_free(&again);
	fe_test_close(&unit);
}

/*
 * Reads a little-endian number of count bytes at bytes.
 */
static uint64_t
read_le(
	const unsigned char *bytes,
	unsigned count)
{
	uint64_t value;
	unsigned index;

	/* The first byte is the least significant. */
	value = 0;
	for (index = 0;
	     index < count;
	     index++)
		value |= (uint64_t)bytes[index] << (8 * index);

	/* Succeeded: the number. */
	return value;
}

/*
 * Counts the entries of every .rela.dyn section of an ELF64 file whose symbol
 * is not the null symbol: the dynamic relocations that name a symbol.  Returns
 * -1 when the file is not laid out as a 64-bit ELF file with section headers.
 */
static long
count_named_dynamic_relocations(
	const struct zc_buf *image)
{
	const unsigned char *bytes;
	uint64_t section_table;
	uint64_t name_table;
	uint64_t header;
	uint64_t offset;
	uint64_t size;
	uint64_t entry_offset;
	uint64_t name_offset;
	unsigned section_size;
	unsigned section_count;
	unsigned names_index;
	unsigned index;
	long named;

	/* The file header has to be there and be a 64-bit file. */
	bytes = image->data;
	if (image->length < 64 || bytes[4] != 2)
		return -1;

	/* Where the section headers are, how big each is, how many there are, and which one holds the names. */
	section_table = read_le(bytes + 0x28, 8);
	section_size = (unsigned)read_le(bytes + 0x3a, 2);
	section_count = (unsigned)read_le(bytes + 0x3c, 2);
	names_index = (unsigned)read_le(bytes + 0x3e, 2);
	if (section_size < 64 || names_index >= section_count)
		return -1;

	if (section_table + (uint64_t)section_count * section_size > image->length)
		return -1;

	name_table = read_le(bytes + section_table + (uint64_t)names_index * section_size + 0x18, 8);

	/* Looks at each section named .rela.dyn. */
	named = 0;
	for (index = 0;
	     index < section_count;
	     index++) {
		header = section_table + (uint64_t)index * section_size;
		name_offset = read_le(bytes + header, 4);
		if (name_table + name_offset + 10 > image->length)
			continue;

		if (strcmp((const char *)bytes + name_table + name_offset, ".rela.dyn") != 0)
			continue;

		offset = read_le(bytes + header + 0x18, 8);
		size = read_le(bytes + header + 0x20, 8);
		if (offset + size > image->length)
			return -1;

		/* Each entry is 24 bytes: the place, then info, whose high half is the symbol, then the addend. */
		for (entry_offset = offset;
		     entry_offset + 24 <= offset + size;
		     entry_offset += 24) {
			if ((read_le(bytes + entry_offset + 8, 8) >> 32) != 0)
				named++;
		}
	}

	/* Succeeded: how many entries name a symbol. */
	return named;
}

/*
 * The file-scope asm test source, compiled for position independent code and
 * linked into a position independent executable with a main, links without
 * an error and leaves no dynamic relocation that names a symbol: the address
 * of L is known to the linker, so the load of it through the GOT is made a
 * plain address, or its slot is filled at link time.
 */
static void
test_pie_link(void)
{
	static const char source[] =
		"__asm__(\".pushsection .rodata\\nL: .byte 7\\n.popsection\\n\");\n"
		"extern const unsigned char L[] __asm__(\"L\");\n"
		"int f(void) { return L[0]; }\n"
		"int main(void) { return f(); }\n";
	char command[PATH_MAX_TEST * 2];
	char path[PATH_MAX_TEST];
	const char *host_bin;
	struct zc_buf image;
	long named;
	int error;
	int status;

	host_bin = host_binaries("pie_link");
	if (host_bin == NULL)
		return;

	/* Compiles for position independent code, then links an executable of that kind. */
	write_file_in_run("pie.c", (const unsigned char *)source, strlen(source));
	snprintf(command, sizeof(command),
		 "cd '%s' && '%s/cc' --target x86_64 --sysroot /s -nostdinc -fPIC -c -o pie.o pie.c > cc.txt 2>&1 && '%s/ld' --target=x86_64 -pie -e main -o pie.out pie.o > ld.txt 2>&1",
		 run_directory, host_bin, host_bin);
	status = run_command(command);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* Reads the linked file and counts the dynamic relocations that name a symbol. */
	snprintf(path, sizeof(path), "%s/pie.out", run_directory);
	zc_buf_init(&image);
	error = zc_file_read(path, &image);
	CHECK_I64(error, 0);
	if (error == 0) {
		named = count_named_dynamic_relocations(&image);
		CHECK_I64(named, 0);
	}

	zc_buf_free(&image);
}

/*
 * The file that embeds three fonts with .incbin is compiled with the tree
 * root as an include directory: no error, and its .rodata holds the three
 * files, each starting on a 16-byte boundary.
 */
static void
test_fonts_compile(void)
{
	static const char *const font_files[3] = {
		"userland/desktop/fonts/mahora/Mahora-Regular.ttf",
		"userland/desktop/fonts/mahora/Mahora-Bold.ttf",
		"userland/desktop/fonts/mahora/Mahora-Mono.ttf"
	};
	char root[PATH_MAX_TEST];
	char path[PATH_MAX_TEST * 2];
	char command[PATH_MAX_TEST * 4];
	const char *host_bin;
	struct zc_buf object_image;
	struct zc_buf font_image;
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *rodata;
	uint64_t minimum;
	size_t index;
	int error;
	int status;

	host_bin = host_binaries("fonts_compile");
	if (host_bin == NULL)
		return;

	/* The file is part of the tree this test runs in. */
	status = tree_root(root, sizeof(root));
	if (status != 0) {
		printf("SKIP fonts_compile: not started from userland/base/cc of a tree\n");
		return;
	}

	/* The least size of .rodata: the three files one after another, each on a 16-byte boundary. */
	minimum = 0;
	for (index = 0;
	     index < 3;
	     index++) {
		snprintf(path, sizeof(path), "%s/%s", root, font_files[index]);
		zc_buf_init(&font_image);
		error = zc_file_read(path, &font_image);
		CHECK_I64(error, 0);
		if (error != 0) {
			zc_buf_free(&font_image);
			return;
		}

		minimum = (minimum + 15U) & ~(uint64_t)15U;
		minimum += font_image.length;
		zc_buf_free(&font_image);
	}

	/* Compiles the file with the tree root as an include directory, so the paths of .incbin are found. */
	snprintf(command, sizeof(command),
		 "cd '%s' && '%s/cc' --target x86_64 --sysroot /s -nostdinc -isystem '%s/include/libc' -isystem '%s/include' -I'%s' -c -o fonts.o '%s/userland/desktop/preview/fonts.c' > fonts.txt 2>&1",
		 run_directory, host_bin, root, root, root, root);
	status = run_command(command);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* Reads the object back and looks at .rodata. */
	snprintf(path, sizeof(path), "%s/fonts.o", run_directory);
	zc_buf_init(&object_image);
	error = zc_file_read(path, &object_image);
	CHECK_I64(error, 0);
	if (error != 0) {
		zc_buf_free(&object_image);
		return;
	}

	zc_diag_init(&diag, "elf", NULL);
	zc_obj_init(&obj, &zc_target_x86_64);
	status = zc_elf_read(object_image.data, object_image.length, "fonts.o", &zc_target_x86_64, &obj, &diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		rodata = object_section(&obj, ".rodata");
		CHECK(rodata != NULL);
		if (rodata != NULL)
			CHECK(rodata->size >= minimum);

		CHECK(zc_obj_find_symbol(&obj, "preview_font_sans") != ZC_OBJ_NONE);
		CHECK(zc_obj_find_symbol(&obj, "preview_font_mono_end") != ZC_OBJ_NONE);
	}

	zc_obj_free(&obj);
	zc_buf_free(&object_image);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* The files the tests write go into a directory of their own. */
	work_setup();

	/* Runs the tests in the order they are written. */
	test_incbin_whole_file();
	test_incbin_skip_and_count();
	test_incbin_search_order();
	test_incbin_out_of_range();
	test_incbin_unusable_file();
	test_file_asm_and_label();
	test_file_asm_order();
	test_asm_label_function();
	test_asm_label_object();
	test_asm_label_errors();
	test_asm_label_after_use();
	test_asm_label_shared_name();
	test_asm_identifier_in_c();
	test_reference_visibility();
	test_ir_text_roundtrip();
	test_pie_link();
	test_fonts_compile();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_asm");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
