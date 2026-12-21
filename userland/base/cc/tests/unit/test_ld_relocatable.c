/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker's relocatable output (-r), --whole-archive,
 * --export-dynamic-symbol-list, -Map and -z max-page-size.
 *
 * The tests assemble small x86_64 objects with the tree's assembler, link
 * them with lk_link and read the output back.  The expected values come
 * from the rules of the format and of the options, not from the linker's
 * output: a relocatable output holds the inputs' sections of one name one
 * after the other, each at its own alignment, so its size is the sum of the
 * inputs' sizes with the padding that alignment asks for; it holds every
 * relocation of the inputs; a name defined by two inputs is an error; an
 * archive member that nothing needs is in the output only when the archive
 * was named after --whole-archive; a name is in the dynamic symbol table of
 * an executable only when a list of exports names it; a map names each
 * output section with the address and size its section header has; and the
 * page size of the x86_64 target is 4096.  One test links the relocatable
 * output into a program and runs it on an x86_64 Linux host: the program
 * exits with the value its data holds, which is right only when the
 * relocations of the joined sections were rewritten to the new places.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>

#if defined(__linux__) && defined(__x86_64__)
#include <sys/types.h>
#include <sys/wait.h>
#endif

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

/* The files of the tests, named after the process. */
static char output_path[256];
static char second_path[256];
static char list_path[256];
static char map_path[256];
static char archive_path[256];

/*
 * Object a: fa takes a count in %edi; at zero it returns the value of its own data word, otherwise it goes to fb with the count one less.
 */
#define OBJECT_A \
	"\t.text\n\t.p2align 4\n" \
	"\t.globl fa\n\t.type fa,@function\n" \
	"fa:\ttestl %edi, %edi\n\tjz .La\n\tsubl $1, %edi\n\tjmp fb\n" \
	".La:\tmovl .Lval(%rip), %eax\n\tret\n" \
	"\t.data\n\t.p2align 2\n.Lval:\t.long 35\n"

/*
 * Object b: fb goes back to fa; its own data word holds another number, and comes first in the output when b is the first input.
 */
#define OBJECT_B \
	"\t.text\n\t.p2align 4\n" \
	"\t.globl fb\n\t.type fb,@function\n" \
	"fb:\tjmp fa\n" \
	"\t.data\n\t.p2align 2\n\t.long 100\n"

/* A program that runs fa with a count of three and exits with what it returns. */
#define OBJECT_START \
	"\t.text\n\t.globl _start\n_start:\n" \
	"\tmovl $3, %edi\n\tcall fa\n\tmovl %eax, %edi\n\tmovl $60, %eax\n\tsyscall\n"

/* A function that returns, defined under a COMDAT group by every object that has it. */
#define COMDAT_FIRST \
	"\t.text\n\t.globl first\nfirst:\tcall inl\n\tret\n" \
	"\t.section .text.inl,\"axG\",@progbits,inl,comdat\n\t.weak inl\ninl:\tret\n"
#define COMDAT_SECOND \
	"\t.text\n\t.globl second\nsecond:\tcall inl\n\tret\n" \
	"\t.section .text.inl,\"axG\",@progbits,inl,comdat\n\t.weak inl\ninl:\tret\n"

/* Four functions that show the three rules of an export list. */
#define EXPORT_SOURCE \
	"\t.text\n\t.globl _start\n_start:\tret\n" \
	"\t.globl api_x\napi_x:\tret\n" \
	"\t.globl api_y\napi_y:\tret\n" \
	"\t.globl internal_z\ninternal_z:\tret\n"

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

/* Writes a text into a file. */
static void
write_text(
	const char *path,
	const char *text)
{
	FILE *file;

	/* The whole text in one write. */
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	CHECK_U64(fwrite(text, 1, strlen(text), file), strlen(text));
	fclose(file);
}

/* Reads a whole file into memory: the bytes (to free), or NULL when there is no such file. */
static unsigned char *
read_file(
	const char *path,
	size_t *size)
{
	unsigned char *bytes;
	FILE *file;
	long length;

	/* The file's length, then its bytes. */
	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	fseek(file, 0, SEEK_SET);
	*size = (size_t)length;
	bytes = zc_xmalloc(*size + 1U);
	CHECK_U64(fread(bytes, 1, *size, file), *size);
	fclose(file);

	/* The bytes. */
	return bytes;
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

/* Frees an assembled object. */
static void
release_object(
	struct zc_obj *object)
{
	/* The object's own memory, then the object. */
	zc_obj_free(object);
	free(object);
}

/* Sets the input to an object already in memory. */
static void
set_object(
	struct lk_input *input,
	struct zc_obj *object,
	const char *name)
{
	/* Only the object and its name; the rest stays zero. */
	memset(input, 0, sizeof(*input));
	input->object = object;
	input->name = name;
}

/* Reads the ELF file at path into obj (initialized here); returns 0, or -1 when there is no file or it does not read. */
static int
read_object(
	const char *path,
	struct zc_obj *obj)
{
	struct zc_diag diag;
	unsigned char *bytes;
	size_t size;
	int status;

	/* The file, then the tools' own reader. */
	bytes = read_file(path, &size);
	if (bytes == NULL)
		return -1;
	zc_diag_init(&diag, "reader", stderr);
	zc_obj_init(obj, NULL);
	status = zc_elf_read(bytes, size, path, &zc_target_x86_64, obj, &diag);
	free(bytes);

	/* The result. */
	return status;
}

/* The number of relocations in all the sections of an object. */
static size_t
count_relocations(
	const struct zc_obj *obj)
{
	const struct zc_obj_section *section;
	size_t total;
	uint32_t index;

	/* Each section's list. */
	total = 0;
	for (index = 1; index < obj->sections.count; index++) {
		section = zc_obj_section_at(obj, index);
		total += section->relocs.count;
	}

	/* The sum. */
	return total;
}

/* The size of the section named name in an object, or 0 when it has none. */
static uint64_t
section_size(
	const struct zc_obj *obj,
	const char *name)
{
	uint32_t index;

	/* The first section of the name. */
	index = zc_obj_find_section(obj, name);
	if (index == ZC_OBJ_NONE)
		return 0;

	/* Its size. */
	return zc_obj_section_at(obj, index)->size;
}

/* Rounds a size up to a multiple of align (a hand computation of the rule, not the linker's code). */
static uint64_t
round_up(
	uint64_t size,
	uint64_t align)
{
	/* The next multiple at or above the size. */
	return ((size + align - 1U) / align) * align;
}

/* Links a list of objects as a relocatable output into output_path: returns lk_link's status and the diagnostics. */
static int
link_relocatable(
	struct zc_obj **objects,
	size_t count,
	char *message,
	size_t message_size)
{
	struct lk_input inputs[4];
	struct lk_options options;
	struct zc_diag diag;
	FILE *log;
	size_t index;
	int status;

	/* The options say relocatable output; the objects are the inputs in order. */
	CHECK(count <= 4);
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_RELOCATABLE;
	options.output = output_path;
	for (index = 0; index < count; index++)
		set_object(&inputs[index], objects[index], "in.o");
	log = open_log(&diag);
	remove(output_path);
	status = lk_link(&options, inputs, count, &diag);
	read_log(log, message, message_size);
	fclose(log);
	lk_options_free(&options);

	/* The status. */
	return status;
}

/* Runs an executable on the host and returns its exit status, or -1 when it did not exit normally. */
static int
run_program(
	const char *path)
{
#if defined(__linux__) && defined(__x86_64__)
	pid_t child;
	int wait_status;

	/* The program runs in a child, which must not leave a core file if it crashes. */
	fflush(NULL);
	child = fork();
	if (child < 0)
		return -1;
	if (child == 0) {
		check_child_no_core();
		execl(path, path, (char *)NULL);
		_exit(127);
	}
	if (waitpid(child, &wait_status, 0) != child)
		return -1;
	if (!WIFEXITED(wait_status))
		return -1;

	/* The value the program gave to exit. */
	return WEXITSTATUS(wait_status);
#else
	/* Not an x86_64 Linux host: the program cannot run. */
	(void)path;
	return -2;
#endif
}

/* Two objects joined: sizes, relocations, symbols, and the program the output makes when it is linked and run. */
static void
test_join(void)
{
	struct zc_obj *objects[2];
	struct zc_obj *start;
	struct zc_obj joined;
	struct zc_obj *program_objects[1];
	struct lk_input inputs[2];
	struct lk_options options;
	struct zc_diag diag;
	const struct zc_obj_symbol *symbol;
	const struct zc_obj_section *section;
	char message[TEXT_MAX];
	FILE *log;
	uint64_t text_b;
	uint64_t text_a;
	uint32_t index;
	uint32_t text_index;
	size_t relocations;
	int status;
	int value;

	/* b comes first, so its data word is first in the output's data. */
	objects[0] = assemble(OBJECT_B);
	objects[1] = assemble(OBJECT_A);
	text_b = section_size(objects[0], ".text");
	text_a = section_size(objects[1], ".text");
	relocations = count_relocations(objects[0]) + count_relocations(objects[1]);
	CHECK(relocations >= 3);

	/* The link works and writes a relocatable file. */
	status = link_relocatable(objects, 2, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_I64(read_object(output_path, &joined), 0);
	CHECK_U64(joined.elf_type, ZC_ET_REL);

	/* Each section is as big as the inputs' sections with the padding of the 16-byte alignment (the text) and of the 4-byte alignment (the data). */
	CHECK_U64(section_size(&joined, ".text"), round_up(text_b, 16) + text_a);
	CHECK_U64(section_size(&joined, ".data"), 8);
	CHECK_U64(zc_obj_section_at(&joined, zc_obj_find_section(&joined, ".text"))->align, 16);

	/* Every relocation of the inputs is in the output. */
	CHECK_U64(count_relocations(&joined), relocations);

	/* The two functions are defined in the text, where their sections were put: fb first, fa after the padding. */
	text_index = zc_obj_find_section(&joined, ".text");
	index = zc_obj_find_symbol(&joined, "fb");
	CHECK(index != ZC_OBJ_NONE);
	if (index != ZC_OBJ_NONE) {
		symbol = zc_obj_symbol_at(&joined, index);
		CHECK_U64(symbol->section, text_index);
		CHECK_U64(symbol->value, 0);
		CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
	}
	index = zc_obj_find_symbol(&joined, "fa");
	CHECK(index != ZC_OBJ_NONE);
	if (index != ZC_OBJ_NONE) {
		symbol = zc_obj_symbol_at(&joined, index);
		CHECK_U64(symbol->section, text_index);
		CHECK_U64(symbol->value, round_up(text_b, 16));
	}

	/* No entry symbol was needed, and the output does not define any name the inputs did not. */
	CHECK(zc_obj_find_symbol(&joined, "_start") == ZC_OBJ_NONE);
	section = zc_obj_section_at(&joined, text_index);
	CHECK(section->relocs.count >= 2);
	zc_obj_free(&joined);

	/* The relocatable output and a start object make a static program; it runs on an x86_64 Linux host and exits with a's data word, 35, not b's, 100. */
	start = assemble(OBJECT_START);
	program_objects[0] = start;
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_EXEC;
	options.output = second_path;
	memset(inputs, 0, sizeof(inputs));
	inputs[0].path = output_path;
	set_object(&inputs[1], program_objects[0], "start.o");
	log = open_log(&diag);
	remove(second_path);
	status = lk_link(&options, inputs, 2, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	lk_options_free(&options);
	if (status != 0)
		fprintf(stderr, "link of the joined object failed:\n%s\n", message);
	CHECK_I64(status, 0);
	value = run_program(second_path);
	if (value != -2)
		CHECK_I64(value, 35);
	remove(second_path);
	remove(output_path);
	release_object(start);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* A name defined by two inputs is an error and no file is written. */
static void
test_duplicate(void)
{
	struct zc_obj *objects[2];
	char message[TEXT_MAX];
	FILE *file;
	int status;

	/* The same object twice defines fa twice. */
	objects[0] = assemble(OBJECT_A);
	objects[1] = assemble(OBJECT_A);
	status = link_relocatable(objects, 2, message, sizeof(message));
	CHECK_I64(status, -1);
	CHECK(contains(message, "fa"));
	file = fopen(output_path, "rb");
	CHECK(file == NULL);
	if (file != NULL)
		fclose(file);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* Two COMDAT groups of the same signature become one group with one section. */
static void
test_comdat(void)
{
	struct zc_obj *objects[2];
	struct zc_obj joined;
	const struct zc_obj_section *section;
	char message[TEXT_MAX];
	uint32_t index;
	unsigned groups;
	unsigned inline_sections;
	int status;

	/* Both objects call inl, which each defines in a group of its own. */
	objects[0] = assemble(COMDAT_FIRST);
	objects[1] = assemble(COMDAT_SECOND);
	status = link_relocatable(objects, 2, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_I64(read_object(output_path, &joined), 0);

	/* One group, one .text.inl in it; both callers are in the one .text, which has the calls' two relocations. */
	groups = 0;
	inline_sections = 0;
	for (index = 1; index < joined.sections.count; index++) {
		section = zc_obj_section_at(&joined, index);
		if (section->type == ZC_SHT_GROUP)
			groups++;
		if (strcmp(section->name, ".text.inl") == 0) {
			inline_sections++;
			CHECK(section->group != ZC_OBJ_NONE);
		}
	}
	CHECK_U64(groups, 1);
	CHECK_U64(inline_sections, 1);
	CHECK_U64(count_relocations(&joined), 2);
	CHECK(zc_obj_find_symbol(&joined, "inl") != ZC_OBJ_NONE);
	zc_obj_free(&joined);
	remove(output_path);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* Writes an archive of two members, the objects of OBJECT texts: "used" is defined by the first and "unused" by the second. */
static void
write_two_member_archive(
	const char *path)
{
	static const char *const texts[2] = {
		"\t.text\n\t.globl used\nused:\tret\n",
		"\t.text\n\t.globl unused\nunused:\tret\n"
	};
	static const char *const names[2] = { "used.o/", "unused.o/" };
	struct zc_diag diag;
	struct zc_obj *object;
	struct zc_buf image;
	char header[64];
	FILE *file;
	size_t index;
	int status;

	/* The magic, then each member's header (name, date, owner, group, mode, size, end mark) and bytes. */
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fwrite("!<arch>\n", 1, 8, file);
	for (index = 0; index < 2; index++) {
		object = assemble(texts[index]);
		zc_buf_init(&image);
		zc_diag_init(&diag, "ld-test", stderr);
		status = zc_elf_write_rel(object, &image, &diag);
		CHECK_I64(status, 0);
		sprintf(header, "%-16s%-12s%-6s%-6s%-8s%-10lu`\n", names[index], "0", "0", "0", "644", (unsigned long)image.length);
		CHECK_U64(strlen(header), 60);
		fwrite(header, 1, 60, file);
		fwrite(image.data, 1, image.length, file);
		if ((image.length & 1U) != 0)
			fputc('\n', file);
		zc_buf_free(&image);
		release_object(object);
	}
	fclose(file);
}

/* How the archive is named among the inputs. */
enum archive_mode {
	ARCHIVE_PLAIN,		/* as an ordinary operand */
	ARCHIVE_MARKERS,	/* between the words --whole-archive and --no-whole-archive, read as the ld program reads them */
	ARCHIVE_FLAG		/* with the input's own whole_archive set */
};

/* Links a main object that needs "used" with the archive in the mode, relocatable; reads the output into joined. */
static int
link_with_archive(
	enum archive_mode mode,
	struct zc_obj *joined)
{
	struct zc_obj *main_object;
	struct lk_input *input;
	struct lk_options options;
	struct zc_vec inputs;
	struct zc_diag diag;
	char message[TEXT_MAX];
	char *words[1];
	size_t index;
	FILE *log;
	int status;

	/* The options as the ld program makes them from "-r"; the inputs are the object and the archive, with the words between them when the mode asks. */
	lk_options_init(&options, &zc_target_x86_64);
	zc_vec_init(&inputs, sizeof(struct lk_input));
	log = open_log(&diag);
	words[0] = (char *)"-r";
	index = 0;
	CHECK_I64(lk_options_parse_word(&options, &inputs, words, 1, &index, &diag), 0);
	options.output = output_path;
	main_object = assemble("\t.text\n\t.globl main_fn\nmain_fn:\tcall used\n\tret\n");
	input = zc_vec_push(&inputs);
	set_object(input, main_object, "main.o");
	if (mode == ARCHIVE_MARKERS) {
		words[0] = (char *)"--whole-archive";
		index = 0;
		CHECK_I64(lk_options_parse_word(&options, &inputs, words, 1, &index, &diag), 0);
	}
	input = zc_vec_push(&inputs);
	memset(input, 0, sizeof(*input));
	input->path = archive_path;
	if (mode == ARCHIVE_FLAG)
		input->whole_archive = 1;
	if (mode == ARCHIVE_MARKERS) {
		words[0] = (char *)"--no-whole-archive";
		index = 0;
		CHECK_I64(lk_options_parse_word(&options, &inputs, words, 1, &index, &diag), 0);
	}

	/* Links and reads the output. */
	remove(output_path);
	status = lk_link(&options, inputs.items, inputs.count, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	if (status != 0)
		fprintf(stderr, "link with an archive failed:\n%s\n", message);
	zc_vec_free(&inputs);
	lk_options_free(&options);
	release_object(main_object);
	if (status != 0)
		return -1;
	return read_object(output_path, joined);
}

/* An archive is read for what is needed, or whole when it was named after --whole-archive. */
static void
test_whole_archive(void)
{
	struct zc_obj joined;
	enum archive_mode mode;
	int whole;

	/* The archive of the two members. */
	write_two_member_archive(archive_path);

	/* As an operand only the member that defines "used" is read; named after the word, or flagged, both are. */
	for (mode = ARCHIVE_PLAIN; mode <= ARCHIVE_FLAG; mode++) {
		whole = (mode != ARCHIVE_PLAIN);
		CHECK_I64(link_with_archive(mode, &joined), 0);
		CHECK(zc_obj_find_symbol(&joined, "main_fn") != ZC_OBJ_NONE);
		CHECK(zc_obj_find_symbol(&joined, "used") != ZC_OBJ_NONE);
		if (whole != 0)
			CHECK(zc_obj_find_symbol(&joined, "unused") != ZC_OBJ_NONE);
		else
			CHECK(zc_obj_find_symbol(&joined, "unused") == ZC_OBJ_NONE);
		zc_obj_free(&joined);
	}
	remove(output_path);
	remove(archive_path);
}

/* Links a PIE of the export source with the options the words give; reads the dynamic symbols of the output. */
static int
link_pie_with_words(
	char **words,
	size_t count,
	struct zc_obj *dynamic,
	char *message,
	size_t message_size)
{
	struct lk_input inputs[1];
	struct lk_options options;
	struct zc_vec words_inputs;
	struct zc_diag diag;
	struct zc_obj *object;
	size_t index;
	FILE *log;
	int status;

	/* The options a link of a PIE starts from, and the words read as the ld program reads them. */
	lk_options_init(&options, &zc_target_x86_64);
	options.output = output_path;
	zc_vec_init(&words_inputs, sizeof(struct lk_input));
	log = open_log(&diag);
	index = 0;
	status = 0;
	while (index < count && status == 0)
		status = lk_options_parse_word(&options, &words_inputs, words, count, &index, &diag);

	/* The one object. */
	object = assemble(EXPORT_SOURCE);
	set_object(&inputs[0], object, "a.o");
	if (status == 0) {
		remove(output_path);
		status = lk_link(&options, inputs, 1, &diag);
	}
	read_log(log, message, message_size);
	fclose(log);
	zc_vec_free(&words_inputs);
	lk_options_free(&options);
	release_object(object);
	if (status != 0)
		return -1;
	return read_object(output_path, dynamic);
}

/* A name of the list, a glob of it, is exported from an executable; the others are not. */
static void
test_export_list(void)
{
	char *words[2];
	char message[TEXT_MAX];
	struct zc_obj dynamic;
	char joined_word[400];

	/* The list: a comment, a blank line, a glob, and a name with blanks around it and a comment after it. */
	write_text(list_path, "# the interface\n\napi_*   # all of them\n   _nothing_  \n");

	/* Without a list the executable exports none of the three. */
	CHECK_I64(link_pie_with_words(words, 0, &dynamic, message, sizeof(message)), 0);
	CHECK(zc_obj_find_symbol(&dynamic, "api_x") == ZC_OBJ_NONE);
	CHECK(zc_obj_find_symbol(&dynamic, "internal_z") == ZC_OBJ_NONE);
	zc_obj_free(&dynamic);

	/* With the list as two words the api_ names are exported, the other one not. */
	words[0] = (char *)"--export-dynamic-symbol-list";
	words[1] = list_path;
	CHECK_I64(link_pie_with_words(words, 2, &dynamic, message, sizeof(message)), 0);
	CHECK(zc_obj_find_symbol(&dynamic, "api_x") != ZC_OBJ_NONE);
	CHECK(zc_obj_find_symbol(&dynamic, "api_y") != ZC_OBJ_NONE);
	CHECK(zc_obj_find_symbol(&dynamic, "internal_z") == ZC_OBJ_NONE);
	zc_obj_free(&dynamic);

	/* The form with an equals sign is the same. */
	sprintf(joined_word, "--export-dynamic-symbol-list=%s", list_path);
	words[0] = joined_word;
	CHECK_I64(link_pie_with_words(words, 1, &dynamic, message, sizeof(message)), 0);
	CHECK(zc_obj_find_symbol(&dynamic, "api_x") != ZC_OBJ_NONE);
	CHECK(zc_obj_find_symbol(&dynamic, "internal_z") == ZC_OBJ_NONE);
	zc_obj_free(&dynamic);

	/* The form with braces: names ended by semicolons, C comments, `#` comments, several names on a line. */
	write_text(list_path, "/* the interface\n   of the program */\n{\n\tapi_x; api_y;  # two names\n\t_nothing_;\n};\n");
	words[0] = (char *)"--export-dynamic-symbol-list";
	words[1] = list_path;
	CHECK_I64(link_pie_with_words(words, 2, &dynamic, message, sizeof(message)), 0);
	CHECK(zc_obj_find_symbol(&dynamic, "api_x") != ZC_OBJ_NONE);
	CHECK(zc_obj_find_symbol(&dynamic, "api_y") != ZC_OBJ_NONE);
	CHECK(zc_obj_find_symbol(&dynamic, "internal_z") == ZC_OBJ_NONE);
	zc_obj_free(&dynamic);

	/* A glob in the form with braces, on one line, after a comment that holds a brace and a star. */
	write_text(list_path, "/* { not a name; * */ { api_?; };");
	CHECK_I64(link_pie_with_words(words, 2, &dynamic, message, sizeof(message)), 0);
	CHECK(zc_obj_find_symbol(&dynamic, "api_x") != ZC_OBJ_NONE);
	CHECK(zc_obj_find_symbol(&dynamic, "api_y") != ZC_OBJ_NONE);
	CHECK(zc_obj_find_symbol(&dynamic, "internal_z") == ZC_OBJ_NONE);
	zc_obj_free(&dynamic);

	/* A list that cannot be read is an error. */
	words[0] = (char *)"--export-dynamic-symbol-list";
	words[1] = (char *)"/nonexistent-zcc-directory/list";
	CHECK_I64(link_pie_with_words(words, 2, &dynamic, message, sizeof(message)), -1);
	CHECK(contains(message, "cannot read"));
	remove(list_path);
	remove(output_path);
}

static uint64_t le(const unsigned char *bytes, unsigned size);
static int find_section_header(const unsigned char *bytes, const char *name, uint64_t *address, uint64_t *size, uint64_t *offset);

/* The path of the C library's list of replaceable functions, from the path of this source file; returns 0, or -1 when this source's path has no tree root. */
static int
interpose_list_path(
	char *path,
	size_t size)
{
	const char *marker;
	const char *source;
	size_t root;

	/* The tree's root is what comes before the directory of the compiler tools in this file's path. */
	source = __FILE__;
	marker = strstr(source, "/userland/base/cc/tests/unit/");
	if (marker == NULL)
		return -1;
	root = (size_t)(marker - source);
	if (root + 32U >= size)
		return -1;
	memcpy(path, source, root);
	strcpy(path + root, "/src/libc/interpose.list");

	/* The path. */
	return 0;
}

/* The program for the interposition tests: malloc is in the C library's list, helper is not; each is called, and also defined, in the one object. */
#define INTERPOSE_SOURCE \
	"\t.text\n" \
	"\t.globl malloc\n\t.type malloc,@function\nmalloc:\tret\n" \
	"\t.globl helper\n\t.type helper,@function\nhelper:\tret\n" \
	"\t.globl caller\n\t.type caller,@function\ncaller:\tcall malloc\n\tcall helper\n\tret\n"

/* The names the JUMP_SLOT relocations of a shared object link of INTERPOSE_SOURCE name: joined with spaces, each in a space of its own. */
static void
link_interpose(
	char **words,
	size_t count,
	char *names,
	size_t names_size,
	char *message,
	size_t message_size)
{
	struct lk_input inputs[1];
	struct lk_options options;
	struct zc_vec words_inputs;
	struct zc_diag diag;
	struct zc_obj *object;
	struct zc_obj dynamic;
	unsigned char *bytes;
	const unsigned char *entry;
	const struct zc_obj_symbol *symbol;
	size_t index;
	size_t file_size;
	size_t used;
	uint64_t offset;
	uint64_t size;
	uint64_t address;
	uint64_t info;
	uint64_t position;
	FILE *log;
	int status;

	/* A shared object link of the one object, with the words as the ld program reads them. */
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_SHARED;
	options.entry = NULL;
	options.output = output_path;
	zc_vec_init(&words_inputs, sizeof(struct lk_input));
	log = open_log(&diag);
	index = 0;
	status = 0;
	while (index < count && status == 0)
		status = lk_options_parse_word(&options, &words_inputs, words, count, &index, &diag);
	object = assemble(INTERPOSE_SOURCE);
	set_object(&inputs[0], object, "a.o");
	remove(output_path);
	if (status == 0)
		status = lk_link(&options, inputs, 1, &diag);
	read_log(log, message, message_size);
	fclose(log);
	zc_vec_free(&words_inputs);
	lk_options_free(&options);
	release_object(object);
	CHECK_I64(status, 0);
	names[0] = '\0';
	if (status != 0)
		return;

	/* The relocations of the procedure linkage table: 24-byte entries whose r_info holds the symbol in its high half and the type in its low half (R_X86_64_JUMP_SLOT is 7). */
	CHECK_I64(read_object(output_path, &dynamic), 0);
	bytes = read_file(output_path, &file_size);
	CHECK(bytes != NULL);
	if (bytes == NULL) {
		zc_obj_free(&dynamic);
		return;
	}
	used = 0;
	if (find_section_header(bytes, ".rela.plt", &address, &size, &offset) == 0) {
		for (position = 0; position + 24U <= size; position += 24U) {
			entry = bytes + offset + position;
			info = le(entry + 8, 8);
			CHECK_U64(info & 0xffffffffU, 7);
			symbol = zc_obj_symbol_at(&dynamic, (uint32_t)(info >> 32));
			used += (size_t)sprintf(names + used, " %s", symbol->name);
			CHECK(used + 64U < names_size);
		}
	}
	free(bytes);
	zc_obj_free(&dynamic);
}

/* A name of the C library's list is called through the table of the procedure linkage even under -Bsymbolic-functions and -Bsymbolic; a name not in it is called directly. */
static void
test_interpose(void)
{
	char list[300];
	char list_word[400];
	char names[512];
	char message[TEXT_MAX];
	char *words[3];
	size_t length;
	unsigned char *bytes;

	/* The list's text is the real one: it names malloc and free, and is in the form with braces. */
	CHECK_I64(interpose_list_path(list, sizeof(list)), 0);
	bytes = read_file(list, &length);
	CHECK(bytes != NULL);
	if (bytes == NULL)
		return;
	bytes[length] = '\0';
	CHECK(contains((const char *)bytes, "malloc;"));
	CHECK(contains((const char *)bytes, "free;"));
	free(bytes);
	sprintf(list_word, "--export-dynamic-symbol-list=%s", list);

	/* Without the list, -Bsymbolic-functions binds both calls inside the object: no entry of the procedure linkage table. */
	words[0] = (char *)"-Bsymbolic-functions";
	link_interpose(words, 1, names, sizeof(names), message, sizeof(message));
	CHECK_STR(names, "");

	/* With the list, malloc is called through the table and helper is not. */
	words[1] = list_word;
	link_interpose(words, 2, names, sizeof(names), message, sizeof(message));
	CHECK_STR(names, " malloc");

	/* The same under -Bsymbolic, which binds the data too. */
	words[0] = (char *)"-Bsymbolic";
	link_interpose(words, 2, names, sizeof(names), message, sizeof(message));
	CHECK_STR(names, " malloc");

	/* Without any of them both are called through the table. */
	link_interpose(words, 0, names, sizeof(names), message, sizeof(message));
	CHECK(contains(names, " malloc"));
	CHECK(contains(names, " helper"));
	remove(output_path);
}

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

/* Finds a section header of an ELF64 file by name, with the field offsets of the format: returns its address (sh_addr), size (sh_size) and file offset (sh_offset), or -1 when absent. */
static int
find_section_header(
	const unsigned char *bytes,
	const char *name,
	uint64_t *address,
	uint64_t *size,
	uint64_t *offset)
{
	const unsigned char *header;
	const unsigned char *names;
	uint64_t table;
	unsigned count;
	unsigned names_index;
	unsigned index;

	/* e_shoff at 0x28, e_shnum at 0x3c, e_shstrndx at 0x3e; each header is 64 bytes, its name at 0, sh_addr at 0x10, sh_offset at 0x18, sh_size at 0x20. */
	table = le(bytes + 0x28, 8);
	count = (unsigned)le(bytes + 0x3c, 2);
	names_index = (unsigned)le(bytes + 0x3e, 2);
	names = bytes + le(bytes + table + (uint64_t)names_index * 64U + 0x18, 8);
	for (index = 1; index < count; index++) {
		header = bytes + table + (uint64_t)index * 64U;
		if (strcmp((const char *)names + le(header, 4), name) == 0) {
			*address = le(header + 0x10, 8);
			*offset = le(header + 0x18, 8);
			*size = le(header + 0x20, 8);
			return 0;
		}
	}

	/* No section of that name. */
	return -1;
}

/* The map names each output section with its address and size, its input sections and their symbols. */
static void
test_map(void)
{
	struct lk_input inputs[1];
	struct lk_options options;
	struct zc_diag diag;
	struct zc_obj *object;
	unsigned char *bytes;
	unsigned char *map;
	char expected[256];
	char message[TEXT_MAX];
	uint64_t address;
	uint64_t size;
	uint64_t section_offset;
	size_t length;
	size_t map_length;
	FILE *log;
	int status;

	/* A static program of one object with two functions. */
	object = assemble("\t.text\n\t.globl _start\n_start:\tret\n\t.globl other_fn\nother_fn:\tret\n");
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_EXEC;
	options.output = output_path;
	options.map_file = map_path;
	set_object(&inputs[0], object, "a.o");
	log = open_log(&diag);
	remove(output_path);
	remove(map_path);
	status = lk_link(&options, inputs, 1, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	lk_options_free(&options);
	CHECK_I64(status, 0);

	/* The address and size of .text are those of its section header. */
	bytes = read_file(output_path, &length);
	map = read_file(map_path, &map_length);
	CHECK(bytes != NULL);
	CHECK(map != NULL);
	if (bytes != NULL && map != NULL) {
		map[map_length] = '\0';
		CHECK_I64(find_section_header(bytes, ".text", &address, &size, &section_offset), 0);
		CHECK_U64(size, 2);
		sprintf(expected, ".text 0x%016lx 0x%lx\n", (unsigned long)address, (unsigned long)size);
		CHECK(contains((const char *)map, expected));

		/* Under it the input section, then its two symbols at their addresses (the second a byte on). */
		sprintf(expected, "  a.o(.text) 0x%016lx 0x2\n", (unsigned long)address);
		CHECK(contains((const char *)map, expected));
		sprintf(expected, "    0x%016lx _start\n", (unsigned long)address);
		CHECK(contains((const char *)map, expected));
		sprintf(expected, "    0x%016lx other_fn\n", (unsigned long)address + 1UL);
		CHECK(contains((const char *)map, expected));
	}
	free(bytes);
	free(map);
	remove(output_path);
	remove(map_path);
	release_object(object);

	/* A map file that cannot be written is an error. */
	object = assemble("\t.text\n\t.globl _start\n_start:\tret\n");
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_EXEC;
	options.output = output_path;
	options.map_file = "/nonexistent-zcc-directory/map";
	set_object(&inputs[0], object, "a.o");
	log = open_log(&diag);
	status = lk_link(&options, inputs, 1, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	lk_options_free(&options);
	CHECK_I64(status, -1);
	CHECK(contains(message, "cannot write /nonexistent-zcc-directory/map"));
	remove(output_path);
	release_object(object);
}

/* Parses one linker option made of the words; returns the status and the diagnostics. */
static int
parse_words(
	struct lk_options *options,
	char **words,
	size_t count,
	char *message,
	size_t message_size)
{
	struct zc_vec inputs;
	struct zc_diag diag;
	size_t index;
	FILE *log;
	int status;

	/* The words are read one option at a time, as the ld program does. */
	zc_vec_init(&inputs, sizeof(struct lk_input));
	log = open_log(&diag);
	index = 0;
	status = 0;
	while (index < count && status == 0)
		status = lk_options_parse_word(options, &inputs, words, count, &index, &diag);
	read_log(log, message, message_size);
	fclose(log);
	zc_vec_free(&inputs);

	/* The status. */
	return status;
}

/* The page size the target has is the only one accepted; -r, --relocatable and -Map are read. */
static void
test_options(void)
{
	struct lk_options options;
	char message[TEXT_MAX];
	char *words[2];

	/* 4096 is the x86_64 page size: accepted in each way of writing it, and it changes nothing. */
	lk_options_init(&options, &zc_target_x86_64);
	words[0] = (char *)"-z";
	words[1] = (char *)"max-page-size=4096";
	CHECK_I64(parse_words(&options, words, 2, message, sizeof(message)), 0);
	words[0] = (char *)"-zmax-page-size=4096";
	CHECK_I64(parse_words(&options, words, 1, message, sizeof(message)), 0);
	words[0] = (char *)"-z";
	words[1] = (char *)"max-page-size=0x1000";
	CHECK_I64(parse_words(&options, words, 2, message, sizeof(message)), 0);
	CHECK_U64(options.kind, LK_OUTPUT_PIE);

	/* 8192 is not: an error that names the size the target has. */
	words[1] = (char *)"max-page-size=8192";
	CHECK_I64(parse_words(&options, words, 2, message, sizeof(message)), -1);
	CHECK(contains(message, "max-page-size must be 4096 on this target"));
	words[1] = (char *)"max-page-size=big";
	CHECK_I64(parse_words(&options, words, 2, message, sizeof(message)), -1);
	CHECK(contains(message, "max-page-size"));

	/* The words of the kind of output and of the map, in each of their forms. */
	words[0] = (char *)"-r";
	CHECK_I64(parse_words(&options, words, 1, message, sizeof(message)), 0);
	CHECK_U64(options.kind, LK_OUTPUT_RELOCATABLE);
	lk_options_init(&options, &zc_target_x86_64);
	words[0] = (char *)"--relocatable";
	CHECK_I64(parse_words(&options, words, 1, message, sizeof(message)), 0);
	CHECK_U64(options.kind, LK_OUTPUT_RELOCATABLE);
	words[0] = (char *)"-Map";
	words[1] = (char *)"a.map";
	CHECK_I64(parse_words(&options, words, 2, message, sizeof(message)), 0);
	CHECK_STR(options.map_file, "a.map");
	words[0] = (char *)"-Map=b.map";
	CHECK_I64(parse_words(&options, words, 1, message, sizeof(message)), 0);
	CHECK_STR(options.map_file, "b.map");
	words[0] = (char *)"--Map=c.map";
	CHECK_I64(parse_words(&options, words, 1, message, sizeof(message)), 0);
	CHECK_STR(options.map_file, "c.map");
	words[0] = (char *)"-Map";
	CHECK_I64(parse_words(&options, words, 1, message, sizeof(message)), -1);
	lk_options_free(&options);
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
	sprintf(output_path, "%s/zcc-ldrel-%lu.out", directory, (unsigned long)getpid());
	sprintf(second_path, "%s/zcc-ldrel-%lu.prog", directory, (unsigned long)getpid());
	sprintf(list_path, "%s/zcc-ldrel-%lu.list", directory, (unsigned long)getpid());
	sprintf(map_path, "%s/zcc-ldrel-%lu.map", directory, (unsigned long)getpid());
	sprintf(archive_path, "%s/zcc-ldrel-%lu.a", directory, (unsigned long)getpid());

	/* Runs the tests in the order they are written. */
	test_join();
	test_duplicate();
	test_comdat();
	test_whole_archive();
	test_export_list();
	test_interpose();
	test_map();
	test_options();

	/* The summary line the runner reads. */
	status = check_report("test_ld_relocatable");
	return status;
}
