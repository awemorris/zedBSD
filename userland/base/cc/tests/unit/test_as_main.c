/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the as program.
 *
 * Each test calls as_main in this process with an argument vector, with the
 * standard input and the standard error pointed at files, so that the exit
 * status, the messages and the object file written can all be checked.  The
 * expected bytes are worked out from the x86_64 instruction encodings in the
 * Intel manual (nop is 90, ret is C3, call rel32 is E8) and from the object
 * file format, not taken from the program's output.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"

/* The longest path the tests build. */
#define PATH_MAX_TEST 1024

/* The most words a test gives the program. */
#define ARGUMENT_MAX 16

/* The text a failed run must leave in the output file: what was there before the run. */
#define STALE_TEXT "STALE"

/*
 * The directory the tests work in, a fixed name under the temporary
 * directory.  It is made once, by work_setup, and holds the inputs and the
 * outputs of every test; a run overwrites what an earlier run left.
 */
static char work_directory[PATH_MAX_TEST];

/*
 * A small program whose object is two bytes: nop, then ret.  The function f
 * is global, so the symbol table has an entry to check.
 */
static const char source_two_bytes[] =
	"\t.text\n"
	"\t.globl f\n"
	"\t.type f, @function\n"
	"f:\n"
	"\tnop\n"
	"\tret\n"
	"\t.size f, .-f\n";

/*
 * What a run left: the exit status and the text it wrote to the standard error.
 */
struct run_result {
	int status;
	struct zc_buf messages;
};

/* Makes the working directory, and accepts the one an earlier run left. */
static void
work_setup(void)
{
	const char *temporary;
	size_t length;

	/* The directory is a private one, made afresh in the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	CHECK(length + 40 < sizeof(work_directory));
	strcpy(work_directory, temporary);
	strcpy(work_directory + length, "/zcc-test-as-main-XXXXXX");

	/* Makes it; no other run shares it. */
	CHECK(mkdtemp(work_directory) != NULL);
}

/* Builds the path of a file in the working directory. */
static void
work_path(
	char *out,
	size_t size,
	const char *name)
{
	size_t length;

	/* The directory, a slash and the name must fit. */
	length = strlen(work_directory) + 1 + strlen(name) + 1;
	CHECK(length <= size);
	if (length > size) {
		out[0] = '\0';
		return;
	}

	sprintf(out, "%s/%s", work_directory, name);
}

/* Writes a file of the working directory with the given contents. */
static void
work_write(
	const char *name,
	const char *contents)
{
	char path[PATH_MAX_TEST];
	int error;

	/* Writes it whole; the write is atomic, so an earlier run's file is replaced. */
	work_path(path, sizeof(path), name);
	error = zc_file_write(path, contents, strlen(contents), 0644);
	CHECK_I64(error, 0);
}

/*
 * Reads a file of the working directory into contents, with a NUL after
 * the bytes (not counted in the length).  Returns 0, or an errno value.
 */
static int
work_read(
	const char *name,
	struct zc_buf *contents)
{
	char path[PATH_MAX_TEST];
	int error;

	/* Reads the whole file, then ends the text so that it can be searched. */
	work_path(path, sizeof(path), name);
	error = zc_file_read(path, contents);
	if (error != 0)
		return error;
	zc_buf_putc(contents, 0);
	contents->length--;

	/* Succeeded: the bytes are in contents. */
	return 0;
}

/*
 * Runs as_main with the given words after the program name.
 *
 * The standard input is the working file stdin_name when that is not NULL;
 * the standard error is the working file "stderr.txt", read back into the
 * result.  The caller frees the messages.
 */
static void
run_as(
	const char *const *words,
	size_t count,
	const char *stdin_name,
	struct run_result *result)
{
	char *arguments[ARGUMENT_MAX + 2];
	char path[PATH_MAX_TEST];
	size_t index;
	int saved_input;
	int saved_error;
	int input_fd;
	int error_fd;
	int error;

	/* The program's name comes first, then the words, then the NULL that ends the vector. */
	CHECK(count <= ARGUMENT_MAX);
	arguments[0] = "as";
	for (index = 0; index < count; index++)
		arguments[index + 1] = (char *)words[index];
	arguments[count + 1] = NULL;

	/* Keeps the real standard input and error, and points them at the files. */
	fflush(stdout);
	fflush(stderr);
	saved_input = dup(0);
	saved_error = dup(2);
	if (stdin_name != NULL) {
		work_path(path, sizeof(path), stdin_name);
		input_fd = open(path, O_RDONLY);
		CHECK(input_fd >= 0);
		dup2(input_fd, 0);
		close(input_fd);
		clearerr(stdin);
	}
	work_path(path, sizeof(path), "stderr.txt");
	error_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	CHECK(error_fd >= 0);
	dup2(error_fd, 2);
	close(error_fd);

	/* Runs the program. */
	result->status = as_main((int)count + 1, arguments);

	/* Puts the real standard input and error back. */
	fflush(stderr);
	dup2(saved_input, 0);
	dup2(saved_error, 2);
	close(saved_input);
	close(saved_error);
	clearerr(stdin);

	/* Reads back what the program wrote to the standard error. */
	zc_buf_init(&result->messages);
	error = work_read("stderr.txt", &result->messages);
	CHECK_I64(error, 0);
}

/*
 * Reads the object file the program wrote into obj (which the caller
 * frees), returning 0, or -1 when the file is missing or is no object.
 */
static int
read_object(
	const char *name,
	struct zc_obj *obj)
{
	struct zc_buf image;
	struct zc_diag diag;
	char path[PATH_MAX_TEST];
	int error;
	int status;

	/* Reads the file's bytes. */
	zc_buf_init(&image);
	work_path(path, sizeof(path), name);
	error = zc_file_read(path, &image);
	zc_obj_init(obj, NULL);
	if (error != 0) {
		zc_buf_free(&image);
		return -1;
	}

	/* Parses them as an x86_64 relocatable object; the reader's own messages are not wanted here. */
	zc_diag_init(&diag, "test_as_main", NULL);
	diag.warnings_suppressed = 1;
	status = zc_elf_read(image.data, image.length, name, &zc_target_x86_64, obj, &diag);
	zc_buf_free(&image);
	if (status != 0)
		return -1;

	/* Succeeded: obj holds the object. */
	return 0;
}

/*
 * Checks that the file is the object of source_two_bytes: the two bytes of
 * code and the one global function symbol.
 */
static void
check_two_byte_object(
	const char *name)
{
	static const unsigned char expected_code[2] = { 0x90, 0xC3 };
	struct zc_obj obj;
	struct zc_obj_section *text;
	struct zc_obj_symbol *symbol;
	uint32_t text_index;
	uint32_t symbol_index;
	int status;

	/* Reads the object the program wrote. */
	status = read_object(name, &obj);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* The code is nop (90) and ret (C3), in an allocated, executable section. */
	text_index = zc_obj_find_section(&obj, ".text");
	CHECK(text_index != ZC_OBJ_NONE);
	if (text_index != ZC_OBJ_NONE) {
		text = zc_obj_section_at(&obj, text_index);
		CHECK_U64(text->size, 2);
		CHECK_U64(text->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);
		if (text->data.length == 2)
			CHECK_MEM(text->data.data, expected_code, 2);

		/* The symbol f is the global function at the start of the code, two bytes long. */
		symbol_index = zc_obj_find_symbol(&obj, "f");
		CHECK(symbol_index != ZC_OBJ_NONE);
		if (symbol_index != ZC_OBJ_NONE) {
			symbol = zc_obj_symbol_at(&obj, symbol_index);
			CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
			CHECK_U64(symbol->type, ZC_STT_FUNC);
			CHECK_U64(symbol->section, text_index);
			CHECK_U64(symbol->value, 0);
			CHECK_U64(symbol->size, 2);
		}
	}

	zc_obj_free(&obj);
}

/*
 * Checks that the object file is a plain file the owner can read and write and nobody can execute (mode 0644, less
 * what the process's umask takes away).
 */
static void
check_file_mode(
	const char *name)
{
	struct stat information;
	char path[PATH_MAX_TEST];
	int status;

	/* Reads the file's mode. */
	work_path(path, sizeof(path), name);
	status = stat(path, &information);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* The owner can read and write it, and no one can run it. */
	CHECK_U64(information.st_mode & 0600, 0600);
	CHECK_U64(information.st_mode & 0111, 0);
}

/* Checks that the working file still has the stale text a failed run must not replace. */
static void
check_still_stale(
	const char *name)
{
	struct zc_buf contents;
	int error;

	/* Reads the file and compares it with the text put there before the run. */
	zc_buf_init(&contents);
	error = work_read(name, &contents);
	CHECK_I64(error, 0);
	if (error == 0) {
		CHECK_U64(contents.length, strlen(STALE_TEXT));
		CHECK_STR((const char *)contents.data, STALE_TEXT);
	}
	zc_buf_free(&contents);
}

/* Checks that the two working files hold the same bytes. */
static void
check_same_file(
	const char *left,
	const char *right)
{
	struct zc_buf left_contents;
	struct zc_buf right_contents;
	int error;

	/* Reads both. */
	zc_buf_init(&left_contents);
	zc_buf_init(&right_contents);
	error = work_read(left, &left_contents);
	CHECK_I64(error, 0);
	error = work_read(right, &right_contents);
	CHECK_I64(error, 0);

	/* The lengths and the bytes agree. */
	CHECK_U64(left_contents.length, right_contents.length);
	if (left_contents.length == right_contents.length && left_contents.length > 0)
		CHECK_MEM(left_contents.data, right_contents.data, left_contents.length);

	zc_buf_free(&left_contents);
	zc_buf_free(&right_contents);
}

/* Tells whether the messages contain the text (1) or not (0). */
static int
has_message(
	const struct run_result *result,
	const char *text)
{
	const char *found;

	/* The messages end in a NUL that work_read put there. */
	found = strstr((const char *)result->messages.data, text);
	if (found != NULL)
		return 1;

	/* The text is not there. */
	return 0;
}

/* Checks main output default aout. */
static void
test_main_output_default_aout(void)
{
	static const char *const words[] = { "in.s" };
	struct run_result result;
	char saved_directory[PATH_MAX_TEST];
	char *got;
	int status;

	work_setup();
	work_write("in.s", source_two_bytes);

	/* An earlier object named a.out must be replaced, so one is there first. */
	work_write("a.out", STALE_TEXT);

	/* Runs in the working directory, where a.out is the output when no -o is given. */
	got = getcwd(saved_directory, sizeof(saved_directory));
	CHECK(got != NULL);
	status = chdir(work_directory);
	CHECK_I64(status, 0);
	run_as(words, 1, NULL, &result);
	status = chdir(saved_directory);
	CHECK_I64(status, 0);

	/* The run succeeded quietly and a.out is the object. */
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	check_two_byte_object("a.out");

	zc_buf_free(&result.messages);
}

/* Checks main output option. */
static void
test_main_output_option(void)
{
	char input_path[PATH_MAX_TEST];
	char output_one[PATH_MAX_TEST];
	char output_two[PATH_MAX_TEST];
	char output_three[PATH_MAX_TEST];
	struct run_result result;
	const char *words[4];

	work_setup();
	work_write("in.s", source_two_bytes);
	work_write("a.out", STALE_TEXT);
	work_write("out1.o", STALE_TEXT);
	work_write("out2.o", STALE_TEXT);
	work_write("out3.o", STALE_TEXT);
	work_path(input_path, sizeof(input_path), "in.s");
	work_path(output_one, sizeof(output_one), "out1.o");
	work_path(output_two, sizeof(output_two), "out2.o");
	work_path(output_three, sizeof(output_three), "out3.o");

	/* The output name is the next word after -o. */
	words[0] = "-o";
	words[1] = output_one;
	words[2] = input_path;
	run_as(words, 3, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	zc_buf_free(&result.messages);

	/* It may also be the rest of the same word, as in -oFILE. */
	output_two[0] = '-';
	output_two[1] = 'o';
	work_path(output_two + 2, sizeof(output_two) - 2, "out2.o");
	words[0] = output_two;
	words[1] = input_path;
	run_as(words, 2, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	/* The option may come after the input. */
	words[0] = input_path;
	words[1] = "-o";
	words[2] = output_three;
	run_as(words, 3, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	/* Each run wrote its own file, with the same bytes. */
	check_two_byte_object("out1.o");
	check_file_mode("out1.o");
	check_two_byte_object("out2.o");
	check_two_byte_object("out3.o");
	check_same_file("out1.o", "out2.o");
	check_same_file("out1.o", "out3.o");

	/* None of them touched the default output. */
	check_still_stale("a.out");
}

/* Checks main stdin. */
static void
test_main_stdin(void)
{
	char output_path[PATH_MAX_TEST];
	char input_path[PATH_MAX_TEST];
	char saved_directory[PATH_MAX_TEST];
	struct run_result result;
	struct zc_obj obj;
	const char *words[4];
	char *got;
	int status;

	work_setup();
	work_write("in.s", source_two_bytes);
	work_write("stdin1.o", STALE_TEXT);
	work_write("stdin2.o", STALE_TEXT);
	work_path(output_path, sizeof(output_path), "stdin1.o");

	/* With no input named the program reads the standard input. */
	words[0] = "-o";
	words[1] = output_path;
	run_as(words, 2, "in.s", &result);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	zc_buf_free(&result.messages);
	check_two_byte_object("stdin1.o");

	/* A lone "-" names the standard input too. */
	work_path(output_path, sizeof(output_path), "stdin2.o");
	words[0] = "-o";
	words[1] = output_path;
	words[2] = "-";
	run_as(words, 3, "in.s", &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);
	check_two_byte_object("stdin2.o");
	check_same_file("stdin1.o", "stdin2.o");

	/* The standard input is not read when a file is named: a bad text there makes no difference. */
	work_write("stdin4.o", STALE_TEXT);
	work_path(output_path, sizeof(output_path), "stdin4.o");
	work_path(input_path, sizeof(input_path), "in.s");
	words[0] = "-o";
	words[1] = output_path;
	words[2] = input_path;
	work_write("bad.s", "\t.text\n\tbogus\n");
	run_as(words, 3, "bad.s", &result);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	zc_buf_free(&result.messages);
	check_two_byte_object("stdin4.o");

	/* An empty input is a valid text: the object has no code. */
	work_write("empty.s", "");
	work_write("empty.o", STALE_TEXT);
	work_path(output_path, sizeof(output_path), "empty.o");
	work_path(input_path, sizeof(input_path), "empty.s");
	run_as(words, 3, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	zc_buf_free(&result.messages);
	status = read_object("empty.o", &obj);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(zc_obj_section_at(&obj, zc_obj_find_section(&obj, ".text"))->size, 0);
		zc_obj_free(&obj);
	}

	/* An error in the standard input is placed in "<stdin>". */
	work_write("bad.s", "\t.text\n\tbogus\n");
	work_path(output_path, sizeof(output_path), "stdin3.o");
	words[0] = "-o";
	words[1] = output_path;
	run_as(words, 2, "bad.s", &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "<stdin>:2"));
	zc_buf_free(&result.messages);

	/* A file with a one-character name is a file and not the standard input: the message names it. */
	work_write("z", "\t.text\n\tbogus\n");
	got = getcwd(saved_directory, sizeof(saved_directory));
	CHECK(got != NULL);
	status = chdir(work_directory);
	CHECK_I64(status, 0);
	words[0] = "-o";
	words[1] = output_path;
	words[2] = "z";
	run_as(words, 3, NULL, &result);
	status = chdir(saved_directory);
	CHECK_I64(status, 0);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "z:2"));
	CHECK(has_message(&result, "<stdin>") == 0);
	zc_buf_free(&result.messages);
}

/* Checks main multiple inputs line markers. */
static void
test_main_multiple_inputs_line_markers(void)
{
	char first_path[PATH_MAX_TEST];
	char second_path[PATH_MAX_TEST];
	char third_path[PATH_MAX_TEST];
	char missing_path[PATH_MAX_TEST];
	char output_path[PATH_MAX_TEST];
	static const unsigned char expected_code[6] = { 0x90, 0xE8, 0x00, 0x00, 0x00, 0x00 };
	struct run_result result;
	struct zc_obj obj;
	struct zc_obj_section *text;
	struct zc_obj_symbol *symbol;
	struct zc_obj_reloc *reloc;
	const char *words[8];
	uint32_t text_index;
	uint32_t symbol_index;
	int status;

	work_setup();

	/* The first input ends with no newline: the next input must still start on a line of its own. */
	work_write("m1.s", "\t.text\n\t.globl f\nf:\n\tnop");
	work_write("m2.s", "\t.globl g\ng:\n\tcall f\n");
	work_write("m3.s", "\t.text\n\tnop\n\tbogus\n");
	work_write("multi.o", STALE_TEXT);
	work_path(first_path, sizeof(first_path), "m1.s");
	work_path(second_path, sizeof(second_path), "m2.s");
	work_path(third_path, sizeof(third_path), "m3.s");
	work_path(missing_path, sizeof(missing_path), "no-such-input.s");
	work_path(output_path, sizeof(output_path), "multi.o");

	/* Two inputs are one text: g follows f in the same .text. */
	words[0] = "-o";
	words[1] = output_path;
	words[2] = first_path;
	words[3] = second_path;
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	zc_buf_free(&result.messages);

	status = read_object("multi.o", &obj);
	CHECK_I64(status, 0);
	if (status == 0) {
		/* The code is nop, then call rel32 (E8) with a zero field the relocation fills. */
		text_index = zc_obj_find_section(&obj, ".text");
		CHECK(text_index != ZC_OBJ_NONE);
		if (text_index != ZC_OBJ_NONE) {
			text = zc_obj_section_at(&obj, text_index);
			CHECK_U64(text->size, 6);
			if (text->data.length == 6)
				CHECK_MEM(text->data.data, expected_code, 6);

			/* The call to the global f stays a PLT32 relocation, whose place is the rel32 field at offset 2. */
			CHECK_U64(text->relocs.count, 1);
			if (text->relocs.count == 1) {
				reloc = zc_vec_at(&text->relocs, 0);
				CHECK_U64(reloc->offset, 2);
				CHECK_U64(reloc->type, ZC_R_X86_64_PLT32);
				CHECK_I64(reloc->addend, -4);
				symbol = zc_obj_symbol_at(&obj, reloc->symbol);
				CHECK_STR(symbol->name, "f");
			}
		}

		/* f is at 0 and g, the first label of the second input, at 1. */
		symbol_index = zc_obj_find_symbol(&obj, "f");
		CHECK(symbol_index != ZC_OBJ_NONE);
		if (symbol_index != ZC_OBJ_NONE) {
			symbol = zc_obj_symbol_at(&obj, symbol_index);
			CHECK_U64(symbol->value, 0);
		}
		symbol_index = zc_obj_find_symbol(&obj, "g");
		CHECK(symbol_index != ZC_OBJ_NONE);
		if (symbol_index != ZC_OBJ_NONE) {
			symbol = zc_obj_symbol_at(&obj, symbol_index);
			CHECK_U64(symbol->value, 1);
		}
		zc_obj_free(&obj);
	}

	/* A message names the input and the line within it: the bad line is line 3 of the third input. */
	work_write("multi.o", STALE_TEXT);
	words[2] = first_path;
	words[3] = third_path;
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "/m3.s:3"));
	CHECK(has_message(&result, "/m1.s") == 0);
	zc_buf_free(&result.messages);
	check_still_stale("multi.o");

	/* An input that cannot be read is named, ends the run with status 1 and leaves the output alone. */
	words[2] = first_path;
	words[3] = missing_path;
	words[4] = second_path;
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "no-such-input.s"));
	zc_buf_free(&result.messages);
	check_still_stale("multi.o");

	/* A name with a quote or a backslash goes through the line marker whole: the message shows it as it is. */
	work_write("q\"uote.s", "\t.text\n\tbogus\n");
	work_write("b\\slash.s", "\t.text\n\tbogus\n");
	work_path(first_path, sizeof(first_path), "q\"uote.s");
	work_path(second_path, sizeof(second_path), "b\\slash.s");
	words[2] = first_path;
	run_as(words, 3, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "/q\"uote.s:2"));
	zc_buf_free(&result.messages);
	words[2] = second_path;
	run_as(words, 3, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "/b\\slash.s:2"));
	zc_buf_free(&result.messages);
}

/* Checks main bad option status 2. */
static void
test_main_bad_option_status_2(void)
{
	static const char *const unknown_option[] = { "-X" };
	static const char *const unknown_long_option[] = { "--no-such-option" };
	static const char *const output_without_name[] = { "-o" };
	static const char *const unknown_target[] = { "--target=nosuch" };
	static const char *const target_without_name[] = { "-target" };
	static const char *const sixty_four_for_arm[] = { "--64", "--target=arm64" };
	static const char *const case_messages[6] = {
		"unknown option -X",
		"unknown option --no-such-option",
		"option -o needs an argument",
		"unknown target 'nosuch'",
		"option -target needs an argument",
		"option --64 needs the x86_64 target"
	};
	static const char *const unknown_separate_target[] = { "-target", "nosuch" };
	const char *const *cases[6];
	size_t counts[6];
	struct run_result result;
	char input_path[PATH_MAX_TEST];
	const char *words[4];
	size_t index;

	work_setup();
	work_write("in.s", source_two_bytes);
	work_write("a.out", STALE_TEXT);
	cases[0] = unknown_option;
	counts[0] = 1;
	cases[1] = unknown_long_option;
	counts[1] = 1;
	cases[2] = output_without_name;
	counts[2] = 1;
	cases[3] = unknown_target;
	counts[3] = 1;
	cases[4] = target_without_name;
	counts[4] = 1;
	cases[5] = sixty_four_for_arm;
	counts[5] = 2;

	/* Each bad command line ends with status 2, the message that says what is wrong and the usage text, and writes no object. */
	for (index = 0; index < 6; index++) {
		run_as(cases[index], counts[index], NULL, &result);
		CHECK_I64(result.status, 2);
		CHECK(has_message(&result, case_messages[index]));
		CHECK(has_message(&result, "usage: as"));
		zc_buf_free(&result.messages);
	}

	/* A target named in the next word and unknown is the same error. */
	run_as(unknown_separate_target, 2, NULL, &result);
	CHECK_I64(result.status, 2);
	CHECK(has_message(&result, "unknown target 'nosuch'"));
	zc_buf_free(&result.messages);

	/* A good input beside a bad option is not assembled. */
	work_path(input_path, sizeof(input_path), "in.s");
	words[0] = input_path;
	words[1] = "-X";
	run_as(words, 2, NULL, &result);
	CHECK_I64(result.status, 2);
	CHECK(has_message(&result, "unknown option -X"));
	zc_buf_free(&result.messages);
	check_still_stale("a.out");
}

/* Checks main error status 1 no output. */
static void
test_main_error_status_1_no_output(void)
{
	char input_path[PATH_MAX_TEST];
	char output_path[PATH_MAX_TEST];
	struct run_result result;
	const char *words[6];

	work_setup();
	work_path(input_path, sizeof(input_path), "err.s");
	work_path(output_path, sizeof(output_path), "err.o");

	/* An unknown instruction is an error: status 1, the message, and no object. */
	work_write("err.s", "\t.text\n\tbogus %rax\n\tnop\n");
	work_write("err.o", STALE_TEXT);
	words[0] = "-o";
	words[1] = output_path;
	words[2] = input_path;
	run_as(words, 3, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "error:"));
	CHECK(has_message(&result, "err.s:2"));
	zc_buf_free(&result.messages);
	check_still_stale("err.o");

	/* An output that cannot be written (its directory is missing) is an error of the run too: status 1 and the message. */
	work_write("ok.s", source_two_bytes);
	work_path(input_path, sizeof(input_path), "ok.s");
	work_path(output_path, sizeof(output_path), "no-such-directory/out.o");
	words[0] = "-o";
	words[1] = output_path;
	words[2] = input_path;
	run_as(words, 3, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "no-such-directory/out.o: "));
	zc_buf_free(&result.messages);
	work_path(output_path, sizeof(output_path), "err.o");

	/* A section with no flags given is only a warning: the object is written. */
	work_write("warn.s", "\t.section .unflagged\n\t.byte 1\n");
	work_path(input_path, sizeof(input_path), "warn.s");
	work_write("err.o", STALE_TEXT);
	run_as(words, 3, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK(has_message(&result, "warning:"));
	zc_buf_free(&result.messages);

	/* -W silences the warning. */
	words[0] = "-W";
	words[1] = "-o";
	words[2] = output_path;
	words[3] = input_path;
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	zc_buf_free(&result.messages);

	/* --fatal-warnings turns it into an error: status 1 and no object. */
	work_write("err.o", STALE_TEXT);
	words[0] = "--fatal-warnings";
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "error:"));
	zc_buf_free(&result.messages);
	check_still_stale("err.o");

	/* --no-warn is -W, and leaves an earlier --fatal-warnings nothing to count. */
	words[0] = "--no-warn";
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	zc_buf_free(&result.messages);
	words[0] = "--fatal-warnings";
	words[4] = "--no-warn";
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	zc_buf_free(&result.messages);

	/* --warn goes back to plain warnings, after either of the two. */
	words[4] = "--warn";
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK(has_message(&result, "warning:"));
	zc_buf_free(&result.messages);
	words[0] = "-W";
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK(has_message(&result, "warning:"));
	zc_buf_free(&result.messages);

	/* --fatal-warnings after -W counts the warnings again. */
	work_write("err.o", STALE_TEXT);
	words[4] = "--fatal-warnings";
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "error:"));
	zc_buf_free(&result.messages);
	check_still_stale("err.o");
}

/* Checks main target option. */
static void
test_main_target_option(void)
{
	char input_path[PATH_MAX_TEST];
	char output_one[PATH_MAX_TEST];
	char output_two[PATH_MAX_TEST];
	char output_three[PATH_MAX_TEST];
	char output_four[PATH_MAX_TEST];
	char output_five[PATH_MAX_TEST];
	struct run_result result;
	struct zc_obj obj;
	const char *words[8];
	int status;

	work_setup();
	work_write("in.s", source_two_bytes);
	work_write("tgt1.o", STALE_TEXT);
	work_write("tgt2.o", STALE_TEXT);
	work_write("tgt3.o", STALE_TEXT);
	work_write("tgt4.o", STALE_TEXT);
	work_write("tgt5.o", STALE_TEXT);
	work_path(input_path, sizeof(input_path), "in.s");
	work_path(output_one, sizeof(output_one), "tgt1.o");
	work_path(output_two, sizeof(output_two), "tgt2.o");
	work_path(output_three, sizeof(output_three), "tgt3.o");
	work_path(output_four, sizeof(output_four), "tgt4.o");
	work_path(output_five, sizeof(output_five), "tgt5.o");

	/* The target is named in the joined form, with the alias amd64. */
	words[0] = "--target=x86_64";
	words[1] = "-o";
	words[2] = output_one;
	words[3] = input_path;
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);
	words[0] = "--target=amd64";
	words[2] = output_two;
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	/* It is named in the separate forms too. */
	words[0] = "-target";
	words[1] = "x86_64";
	words[2] = "-o";
	words[3] = output_three;
	words[4] = input_path;
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);
	words[0] = "--target";
	words[3] = output_four;
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	/* -g, --64 and --noexecstack are accepted and change nothing for x86_64. */
	words[0] = "--target=x86_64";
	words[1] = "-g";
	words[2] = "--64";
	words[3] = "-o";
	words[4] = output_five;
	words[5] = input_path;
	words[6] = "--noexecstack";
	run_as(words, 7, NULL, &result);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.messages.length, 0);
	zc_buf_free(&result.messages);

	/* Every one of them is the same x86_64 object. */
	check_two_byte_object("tgt1.o");
	check_same_file("tgt1.o", "tgt2.o");
	check_same_file("tgt1.o", "tgt3.o");
	check_same_file("tgt1.o", "tgt4.o");
	check_same_file("tgt1.o", "tgt5.o");
	status = read_object("tgt1.o", &obj);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK(obj.target == &zc_target_x86_64);
		zc_obj_free(&obj);
	}

	/* An x86_64 instruction is not an instruction of another CPU: the run fails with status 1 and no object. */
	work_write("tgt6.o", STALE_TEXT);
	work_write("x86.s", "\t.text\n\tmovq %rsp, %r12\n");
	work_path(input_path, sizeof(input_path), "x86.s");
	work_path(output_one, sizeof(output_one), "tgt6.o");
	words[0] = "--target=arm64";
	words[1] = "-o";
	words[2] = output_one;
	words[3] = input_path;
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "error:"));
	zc_buf_free(&result.messages);
	check_still_stale("tgt6.o");

	/* The separate forms of the option choose the target too: the same x86_64 instruction fails for arm64. */
	words[0] = "-target";
	words[1] = "arm64";
	words[2] = "-o";
	words[3] = output_one;
	words[4] = input_path;
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 1);
	zc_buf_free(&result.messages);
	check_still_stale("tgt6.o");
	words[0] = "--target";
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 1);
	zc_buf_free(&result.messages);
	check_still_stale("tgt6.o");
}

/*
 * Misaligned instructions are errors on arm64 (4 bytes) and riscv64 (2 bytes
 * with compressed instructions, 4 without), while re-aligned code, riscv64 at
 * offset 2 with compressed instructions, and x86_64 at offset 1 succeed.
 */
static void
test_instruction_alignment(void)
{
	struct run_result result;
	const char *words[6];
	char input_path[PATH_MAX_TEST];
	char output_path[PATH_MAX_TEST];

	/* arm64: offset 1 and offset 2 must fail. */
	work_write("align_b1.s", "\t.text\n\t.byte 1\n\tnop\n");
	work_write("align_b2.s", "\t.text\n\t.short 1\n\tnop\n");
	work_write("align_ok.s", "\t.text\n\t.byte 1\n\t.balign 4, 0\n\tnop\n");
	work_path(output_path, sizeof(output_path), "align_out.o");

	work_path(input_path, sizeof(input_path), "align_b1.s");
	words[0] = "--target=arm64";
	words[1] = "-o";
	words[2] = output_path;
	words[3] = input_path;
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "not aligned to 4 bytes"));
	zc_buf_free(&result.messages);

	work_path(input_path, sizeof(input_path), "align_b2.s");
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "not aligned to 4 bytes"));
	zc_buf_free(&result.messages);

	/* riscv64 with compressed instructions: offset 1 fails, offset 2 succeeds (Guard 2). */
	words[0] = "--target=riscv64";
	work_path(input_path, sizeof(input_path), "align_b1.s");
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 1);
	CHECK(has_message(&result, "not aligned to 2 bytes"));
	zc_buf_free(&result.messages);

	work_path(input_path, sizeof(input_path), "align_b2.s");
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	/* Guard 1: data followed by .balign 4 succeeds on both arm64 and riscv64. */
	work_path(input_path, sizeof(input_path), "align_ok.s");
	words[0] = "--target=arm64";
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	words[0] = "--target=riscv64";
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	/* Guard 3: x86_64 allows instructions at offset 1. */
	words[0] = "--target=x86_64";
	work_path(input_path, sizeof(input_path), "align_b1.s");
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);
}

/*
 * Tests --target triples and @file response files in as_main, with negative guards.
 */
static void
test_triple_and_response_file(void)
{
	struct run_result result;
	const char *words[5];
	char input_path[PATH_MAX_TEST];
	char output_path[PATH_MAX_TEST];
	char rsp_path[PATH_MAX_TEST];
	char self_rsp[PATH_MAX_TEST];
	char at_arg[PATH_MAX_TEST + 4];
	char content[PATH_MAX_TEST * 3];

	/* Accepts triples such as x86_64-unknown-zedbsd and aarch64-unknown-zedbsd. */
	work_write("triple_x64.s", "\t.text\n\tnop\n");
	work_path(input_path, sizeof(input_path), "triple_x64.s");
	work_path(output_path, sizeof(output_path), "triple_out.o");
	words[0] = "--target=x86_64-unknown-zedbsd";
	words[1] = "-o";
	words[2] = output_path;
	words[3] = input_path;
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	words[0] = "--target";
	words[1] = "aarch64-unknown-zedbsd";
	words[2] = "-o";
	words[3] = output_path;
	words[4] = input_path;
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	/* Guard 1: unknown triple fails with status 2. */
	words[0] = "--target=bogus-unknown-zedbsd";
	words[1] = "-o";
	words[2] = output_path;
	words[3] = input_path;
	run_as(words, 4, NULL, &result);
	CHECK_I64(result.status, 2);
	CHECK(has_message(&result, "unknown target"));
	zc_buf_free(&result.messages);

	/* @file response file supplies options and operands. */
	work_path(rsp_path, sizeof(rsp_path), "args.rsp");
	sprintf(content, "--target=x86_64-unknown-zedbsd -o %s %s\n", output_path, input_path);
	work_write("args.rsp", content);
	sprintf(at_arg, "@%s", rsp_path);
	words[0] = at_arg;
	run_as(words, 1, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	/* Guard 2: @nonexistent stays literal operand and fails as unreadable input (status 1). */
	words[0] = "@/nonexistent-zcc-response-file.rsp";
	run_as(words, 1, NULL, &result);
	CHECK_I64(result.status, 1);
	zc_buf_free(&result.messages);

	/* Guard 3: self-referential @file fails cleanly with status 2. */
	work_path(self_rsp, sizeof(self_rsp), "self.rsp");
	sprintf(content, "@%s\n", self_rsp);
	work_write("self.rsp", content);
	sprintf(at_arg, "@%s", self_rsp);
	words[0] = at_arg;
	run_as(words, 1, NULL, &result);
	CHECK_I64(result.status, 2);
	zc_buf_free(&result.messages);
}

/* Checks -I dir / -Idir for .include and .incbin, and --32 target checks. */
static void
test_include_dirs_and_32(void)
{
	char dir1[PATH_MAX_TEST];
	char dir2[PATH_MAX_TEST];
	char inc1[PATH_MAX_TEST];
	char inc2[PATH_MAX_TEST];
	char bin2[PATH_MAX_TEST];
	char src[PATH_MAX_TEST];
	char out[PATH_MAX_TEST];
	char flag_attached[PATH_MAX_TEST + 4];
	struct run_result result;
	struct zc_obj obj;
	const struct zc_obj_section *data;
	const char *words[10];
	FILE *file;
	int status;

	work_setup();
	work_path(dir1, sizeof(dir1), "inc1");
	work_path(dir2, sizeof(dir2), "inc2");
	mkdir(dir1, 0755);
	mkdir(dir2, 0755);
	work_path(inc1, sizeof(inc1), "inc1/first.inc");
	work_path(inc2, sizeof(inc2), "inc2/second.inc");
	work_path(bin2, sizeof(bin2), "inc2/blob.bin");
	work_path(src, sizeof(src), "main.s");
	work_path(out, sizeof(out), "out.o");

	file = fopen(inc1, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		fputs("\t.byte 0x11\n", file);
		fclose(file);
	}
	file = fopen(inc2, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		fputs("\t.byte 0x22\n", file);
		fclose(file);
	}
	file = fopen(bin2, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		fputs("\x33\x44", file);
		fclose(file);
	}
	work_write("main.s",
		   "\t.data\n"
		   "\t.include \"first.inc\"\n"
		   "\t.include \"second.inc\"\n"
		   "\t.incbin \"blob.bin\"\n");

	/* Finds .include and .incbin from both -I dir and -Idir, including the 2nd directory. */
	sprintf(flag_attached, "-I%s", dir2);
	words[0] = "-I";
	words[1] = dir1;
	words[2] = flag_attached;
	words[3] = "-o";
	words[4] = out;
	words[5] = src;
	run_as(words, 6, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	status = read_object("out.o", &obj);
	CHECK_I64(status, 0);
	if (status == 0) {
		data = zc_obj_section_at(&obj, 2);
		CHECK_U64(data->data.length, 4);
		if (data->data.length == 4) {
			CHECK_U64(data->data.data[0], 0x11);
			CHECK_U64(data->data.data[1], 0x22);
			CHECK_U64(data->data.data[2], 0x33);
			CHECK_U64(data->data.data[3], 0x44);
		}
		zc_obj_free(&obj);
	}

	/* Missing argument to -I is a usage error. */
	words[0] = "-I";
	run_as(words, 1, NULL, &result);
	CHECK_I64(result.status, 2);
	CHECK(has_message(&result, "option -I needs an argument"));
	zc_buf_free(&result.messages);

	/* --32 is accepted for i386 and refused on default x86_64 and arm64. */
	work_write("i386.s", "\t.text\n\tnop\n");
	work_path(src, sizeof(src), "i386.s");
	words[0] = "--target=i386";
	words[1] = "--32";
	words[2] = "-o";
	words[3] = out;
	words[4] = src;
	run_as(words, 5, NULL, &result);
	CHECK_I64(result.status, 0);
	zc_buf_free(&result.messages);

	words[0] = "--32";
	words[1] = src;
	run_as(words, 2, NULL, &result);
	CHECK_I64(result.status, 2);
	CHECK(has_message(&result, "option --32 needs the i386 target"));
	zc_buf_free(&result.messages);

	words[0] = "--target=arm64";
	words[1] = "--32";
	words[2] = src;
	run_as(words, 3, NULL, &result);
	CHECK_I64(result.status, 2);
	CHECK(has_message(&result, "option --32 needs the i386 target"));
	zc_buf_free(&result.messages);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_main_output_default_aout();
	test_main_output_option();
	test_main_stdin();
	test_main_multiple_inputs_line_markers();
	test_main_bad_option_status_2();
	test_main_error_status_1_no_output();
	test_main_target_option();
	test_instruction_alignment();
	test_triple_and_response_file();
	test_include_dirs_and_32();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_main");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
