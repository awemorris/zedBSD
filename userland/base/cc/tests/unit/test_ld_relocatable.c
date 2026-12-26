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
 * What -s leaves out of a relocatable output is what GNU ld leaves out: the
 * debugging sections and the local symbols that no relocation names.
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

/* Two objects with one of each kind of thing that -s keeps in a relocatable output or leaves out of it; this is the first one, whose first word of the data gets a relocation against kept_local. */
#define STRIP_SOURCE \
	"\t.file \"strip.c\"\n" \
	"\t.text\n\t.globl fn\nfn:\tnop\nunused_local:\tnop\nkept_local:\tnop\n" \
	"\t.weak weakdef\nweakdef:\tnop\n" \
	"\t.data\n\t.p2align 3\n\t.quad 0\n\t.quad outside\n\t.weak maybe\n\t.quad maybe\n" \
	"\t.comm shared,8,8\n" \
	"\t.section .debug_info,\"\",@progbits\n\t.quad fn\n\t.quad outside\n\t.quad 0\ndebug_local:\t.long 1\n" \
	"\t.section .debug_macro,\"G\",@progbits,macros,comdat\n\t.weak macros\nmacros:\t.long 5\n" \
	"\t.section .text.inl,\"axG\",@progbits,inl,comdat\n\t.weak inl\ninl:\tnop\n" \
	"\t.section .debug_types,\"G\",@progbits,inl,comdat\n\t.long 6\n"

/* The second one. */
#define STRIP_SECOND \
	"\t.text\n\t.globl other\nother:\tnop\nother_local:\tnop\n" \
	"\t.section .debug_info,\"\",@progbits\n\t.long 2\n" \
	"\t.section .zdebug_line,\"\",@progbits\n\t.long 1\n" \
	"\t.section .line,\"\",@progbits\n\t.long 1\n" \
	"\t.section .stab,\"\",@progbits\n\t.long 1\n" \
	"\t.section .stabstr,\"\",@progbits\n\t.long 1\n" \
	"\t.section .debug_table,\"a\",@progbits\n\t.long 1\n" \
	"\t.section .note.place,\"\",@progbits\n\t.long 1\n"

/* A pair of RISC-V instructions, of which the second one's relocation names the label of the first. */
#define STRIP_PAIR_RISCV \
	"\t.text\n\t.globl pair\npair:\n" \
	".Lupper:\tauipc a0, %pcrel_hi(target)\n\taddi a0, a0, %pcrel_lo(.Lupper)\n\tret\n" \
	".Lother:\tret\n"

static void check_symbol(const struct zc_obj *obj, const char *name, int expected);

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

/* Assembles a text for a target; the text must be accepted. */
static struct zc_obj *
assemble_for(
	const struct zc_target *target,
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
	zc_obj_init(object, target);
	status = as_assemble("test.s", text, strlen(text), target, object, &diag);
	read_log(log, message, sizeof(message));
	if (status != 0)
		fprintf(stderr, "assembly of the test text failed:\n%s\n", message);
	CHECK_I64(status, 0);
	fclose(log);

	/* The object. */
	return object;
}

/* Assembles a text for x86_64; the text must be accepted. */
static struct zc_obj *
assemble(
	const char *text)
{
	/* The default target of the tests. */
	return assemble_for(&zc_target_x86_64, text);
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

/* Reads the ELF file at path, which is for a target, into obj (initialized here); returns 0, or -1 when there is no file or it does not read. */
static int
read_object_for(
	const struct zc_target *target,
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
	status = zc_elf_read(bytes, size, path, target, obj, &diag);
	free(bytes);

	/* The result. */
	return status;
}

/* Reads the x86_64 ELF file at path into obj (initialized here); returns 0, or -1 when there is no file or it does not read. */
static int
read_object(
	const char *path,
	struct zc_obj *obj)
{
	/* The default target of the tests. */
	return read_object_for(&zc_target_x86_64, path, obj);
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

/* Links a list of objects of a target as a relocatable output, with or without -s, into output_path: returns lk_link's status and the diagnostics. */
static int
link_with_strip(
	const struct zc_target *target,
	int strip,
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
	lk_options_init(&options, target);
	options.kind = LK_OUTPUT_RELOCATABLE;
	options.output = output_path;
	options.strip = strip;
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

/* Links a list of objects of a target as a relocatable output into output_path: returns lk_link's status and the diagnostics. */
static int
link_relocatable_for(
	const struct zc_target *target,
	struct zc_obj **objects,
	size_t count,
	char *message,
	size_t message_size)
{
	/* Everything of the inputs is kept. */
	return link_with_strip(target, 0, objects, count, message, message_size);
}

/* Links a list of x86_64 objects as a relocatable output into output_path: returns lk_link's status and the diagnostics. */
static int
link_relocatable(
	struct zc_obj **objects,
	size_t count,
	char *message,
	size_t message_size)
{
	/* The default target of the tests. */
	return link_relocatable_for(&zc_target_x86_64, objects, count, message, message_size);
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

/* A local symbol of each object after the first keeps its distance from the place its section got. */
static void
test_local_values(void)
{
	static const char *const names[] = { "one", "two", "three" };
	static const uint64_t values[] = { 1, 16 + 2, 32 + 3 };
	struct zc_obj *objects[3];
	struct zc_obj joined;
	const struct zc_obj_symbol *symbol;
	char message[TEXT_MAX];
	size_t index;
	uint32_t found;
	int status;

	/* Each object has five bytes at an alignment of 16, so the sections begin at 0, 16 and 32; the names are 1, 2 and 3 bytes into them. */
	objects[0] = assemble("\t.data\n\t.p2align 4\n\t.byte 0\none:\t.byte 1,1,1,1\n");
	objects[1] = assemble("\t.data\n\t.p2align 4\n\t.byte 0,0\ntwo:\t.byte 2,2,2\n");
	objects[2] = assemble("\t.data\n\t.p2align 4\n\t.byte 0,0,0\nthree:\t.byte 3,3\n");
	status = link_relocatable(objects, 3, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_I64(read_object(output_path, &joined), 0);
	for (index = 0; index < 3; index++) {
		found = zc_obj_find_symbol(&joined, names[index]);
		CHECK(found != ZC_OBJ_NONE);
		if (found == ZC_OBJ_NONE)
			continue;
		symbol = zc_obj_symbol_at(&joined, found);
		CHECK_U64(symbol->binding, ZC_STB_LOCAL);
		CHECK_U64(symbol->value, values[index]);
	}

	/* Frees the objects and the file. */
	zc_obj_free(&joined);
	remove(output_path);
	for (index = 0; index < 3; index++)
		release_object(objects[index]);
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

/* A name that only the dropped copy of a group defines is undefined in the output, with the binding of the definition. */
static void
test_comdat_missing_name(void)
{
	struct zc_obj *objects[2];
	struct zc_obj joined;
	const struct zc_obj_symbol *symbol;
	char message[TEXT_MAX];
	uint32_t strong;
	uint32_t weak;
	int status;

	/* The first copy, which is kept, has neither name. */
	objects[0] = assemble(COMDAT_FIRST);
	objects[1] = assemble("\t.text\n\t.globl second\nsecond:\tcall strong\n\tcall weak\n\tret\n"
			      "\t.section .text.inl,\"axG\",@progbits,inl,comdat\n\t.weak inl\ninl:\tret\n"
			      "\t.globl strong\n\t.hidden strong\nstrong:\tret\n\t.weak weak\nweak:\tret\n");
	status = link_relocatable(objects, 2, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_I64(read_object(output_path, &joined), 0);
	strong = zc_obj_find_symbol(&joined, "strong");
	weak = zc_obj_find_symbol(&joined, "weak");
	CHECK(strong != ZC_OBJ_NONE);
	CHECK(weak != ZC_OBJ_NONE);
	if (strong != ZC_OBJ_NONE && weak != ZC_OBJ_NONE) {
		symbol = zc_obj_symbol_at(&joined, strong);
		CHECK_U64(symbol->section, ZC_OBJ_UNDEF);
		CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
		CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);
		symbol = zc_obj_symbol_at(&joined, weak);
		CHECK_U64(symbol->section, ZC_OBJ_UNDEF);
		CHECK_U64(symbol->binding, ZC_STB_WEAK);
	}

	/* Frees the objects and the file. */
	zc_obj_free(&joined);
	remove(output_path);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* Checks that the symbol name, which is nothing but the signature of a group, is a local symbol of the section of that group. */
static void
check_signature_local(
	const struct zc_obj *object,
	const char *name)
{
	const struct zc_obj_section *section;
	const struct zc_obj_symbol *symbol;
	uint32_t signature;

	/* The symbol. */
	signature = zc_obj_find_symbol(object, name);
	CHECK(signature != ZC_OBJ_NONE);
	if (signature == ZC_OBJ_NONE)
		return;
	symbol = zc_obj_symbol_at(object, signature);
	CHECK_U64(symbol->binding, ZC_STB_LOCAL);

	/* Its section, which is the group it signs. */
	CHECK(symbol->section != ZC_OBJ_UNDEF && symbol->section < object->sections.count);
	if (symbol->section == ZC_OBJ_UNDEF || symbol->section >= object->sections.count)
		return;
	section = zc_obj_section_at(object, symbol->section);
	CHECK_U64(section->type, ZC_SHT_GROUP);
	CHECK_U64(section->info, signature);
}

/* Checks that an object has exactly count groups, that each is signed by a local symbol of its own section, and that a group signed name holds the one section member, whose first byte is value. */
static void
check_local_groups(
	const struct zc_obj *obj,
	unsigned count,
	const char *name,
	const char *member,
	unsigned value)
{
	const struct zc_obj_section *section;
	const struct zc_obj_section *held;
	const struct zc_obj_symbol *symbol;
	uint32_t index;
	uint32_t member_index;
	unsigned groups;
	unsigned named;
	unsigned members;

	/* Each group of the object. */
	groups = 0;
	named = 0;
	members = 0;
	for (index = 1; index < obj->sections.count; index++) {
		section = zc_obj_section_at(obj, index);
		if (section->type != ZC_SHT_GROUP)
			continue;
		groups++;
		symbol = zc_obj_symbol_at(obj, section->info);
		CHECK_U64(symbol->binding, ZC_STB_LOCAL);
		CHECK_U64(symbol->section, index);
		CHECK_U64(symbol->value, 0);
		if (strcmp(symbol->name, name) != 0)
			continue;

		/* The members of the one that is looked for. */
		named++;
		for (member_index = 1; member_index < obj->sections.count; member_index++) {
			held = zc_obj_section_at(obj, member_index);
			if (held->group != index || held->type == ZC_SHT_RELA)
				continue;
			members++;
			CHECK_STR(held->name, member);
			CHECK_U64(held->data.length, 1);
			if (held->data.length != 0)
				CHECK_U64(held->data.data[0], value);
		}
	}
	CHECK_U64(groups, count);
	CHECK_U64(named, 1);
	CHECK_U64(members, 1);
}

/* A group that is signed by a local symbol of the group section, as compilers sign the groups of debugging information, is kept once and keeps its signature. */
static void
test_local_signature(void)
{
	static const struct zc_target *const targets[] = { &zc_target_x86_64, &zc_target_arm64, &zc_target_riscv64 };
	const struct zc_target *target;
	struct zc_obj *objects[3];
	struct zc_obj joined;
	char message[TEXT_MAX];
	size_t index;
	int status;

	/* The two objects have a group of each kind: one that both have, whose contents tell the copies apart, and one of their own. */
	for (index = 0; index < sizeof(targets) / sizeof(targets[0]); index++) {
		target = targets[index];
		objects[0] = assemble_for(target,
					  "\t.section .debug_both,\"G\",@progbits,wm.both,comdat\n\t.byte 1\n"
					  "\t.section .debug_first,\"G\",@progbits,wm.first,comdat\n\t.byte 2\n"
					  "\t.section .note.both,\"G\",@progbits,note.both,comdat\n\t.byte 3\n");
		check_signature_local(objects[0], "wm.both");
		check_signature_local(objects[0], "wm.first");
		check_signature_local(objects[0], "note.both");
		objects[1] = assemble_for(target,
					  "\t.section .debug_second,\"G\",@progbits,wm.second,comdat\n\t.byte 4\n"
					  "\t.section .debug_both,\"G\",@progbits,wm.both,comdat\n\t.byte 5\n"
					  "\t.section .note.both,\"G\",@progbits,note.both,comdat\n\t.byte 6\n");
		check_signature_local(objects[1], "wm.second");
		check_signature_local(objects[1], "wm.both");
		check_signature_local(objects[1], "note.both");

		/* Joined, there are four groups; the ones that both have are the first object's. */
		status = link_relocatable_for(target, objects, 2, message, sizeof(message));
		if (status != 0)
			fprintf(stderr, "%s: %s", target->name, message);
		CHECK_I64(status, 0);
		if (status == 0) {
			CHECK_I64(read_object_for(target, output_path, &joined), 0);
			check_local_groups(&joined, 4, "wm.both", ".debug_both", 1);
			check_local_groups(&joined, 4, "wm.first", ".debug_first", 2);
			check_local_groups(&joined, 4, "wm.second", ".debug_second", 4);
			check_local_groups(&joined, 4, "note.both", ".note.both", 3);

			/* Joined once more after an object that has two of the groups, the output loses its copies of them. */
			objects[2] = objects[0];
			objects[0] = objects[1];
			objects[1] = &joined;
			status = link_relocatable_for(target, objects, 2, message, sizeof(message));
			CHECK_I64(status, 0);
			objects[1] = objects[0];
			objects[0] = objects[2];
			zc_obj_free(&joined);
			if (status == 0) {
				CHECK_I64(read_object_for(target, output_path, &joined), 0);
				check_local_groups(&joined, 4, "wm.both", ".debug_both", 5);
				check_local_groups(&joined, 4, "wm.first", ".debug_first", 2);
				check_local_groups(&joined, 4, "wm.second", ".debug_second", 4);
				check_local_groups(&joined, 4, "note.both", ".note.both", 6);
				zc_obj_free(&joined);
			}
		}

		/* -s drops the groups of debugging information with their signatures, and keeps the signature of the other one, which nothing else names. */
		status = link_with_strip(target, 1, objects, 2, message, sizeof(message));
		CHECK_I64(status, 0);
		if (status == 0) {
			CHECK_I64(read_object_for(target, output_path, &joined), 0);
			check_local_groups(&joined, 1, "note.both", ".note.both", 3);
			check_symbol(&joined, "wm.both", 0);
			check_symbol(&joined, "wm.first", 0);
			check_symbol(&joined, "wm.second", 0);
			zc_obj_free(&joined);
		}

		/* Releases the objects. */
		remove(output_path);
		release_object(objects[0]);
		release_object(objects[1]);
	}
}

/* Checks whether a section is in an object. */
static void
check_section(
	const struct zc_obj *obj,
	const char *name,
	int expected)
{
	int found;

	/* Says which one is wrong. */
	found = 0;
	if (zc_obj_find_section(obj, name) != ZC_OBJ_NONE)
		found = 1;
	if (found != expected)
		fprintf(stderr, "%s: the section %s\n", obj->target->name, name);
	CHECK_I64(found, expected);
}

/* Checks whether a symbol is in an object. */
static void
check_symbol(
	const struct zc_obj *obj,
	const char *name,
	int expected)
{
	int found;

	/* Says which one is wrong. */
	found = 0;
	if (zc_obj_find_symbol(obj, name) != ZC_OBJ_NONE)
		found = 1;
	if (found != expected)
		fprintf(stderr, "%s: the symbol %s\n", obj->target->name, name);
	CHECK_I64(found, expected);
}

/* Links the objects that have one of each kind for one target, with or without -s, and checks what the output holds. */
static void
check_strip(
	const struct zc_target *target,
	uint32_t word_type,
	int strip)
{
	struct zc_obj *objects[2];
	struct zc_obj joined;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	char message[TEXT_MAX];
	uint32_t local;
	uint32_t data;
	uint32_t debug;
	uint32_t index;
	unsigned groups;
	int kept;
	int status;

	/* The first word of the data gets its relocation, which names a local symbol. */
	objects[0] = assemble_for(target, STRIP_SOURCE);
	local = zc_obj_find_symbol(objects[0], "kept_local");
	data = zc_obj_find_section(objects[0], ".data");
	CHECK(local != ZC_OBJ_NONE && data != ZC_OBJ_NONE);
	zc_obj_add_reloc(objects[0], data, 0, word_type, local, 0);

	/* The one of .debug_info names a local symbol that nothing else does: it has to go with the section. */
	local = zc_obj_find_symbol(objects[0], "unused_local");
	debug = zc_obj_find_section(objects[0], ".debug_info");
	CHECK(local != ZC_OBJ_NONE && debug != ZC_OBJ_NONE);
	zc_obj_add_reloc(objects[0], debug, 16, word_type, local, 0);
	objects[1] = assemble_for(target, STRIP_SECOND);
	status = link_with_strip(target, strip, objects, 2, message, sizeof(message));
	if (status != 0)
		fprintf(stderr, "%s: %s", target->name, message);
	CHECK_I64(status, 0);
	CHECK_I64(read_object_for(target, output_path, &joined), 0);
	CHECK_U64(joined.elf_type, ZC_ET_REL);

	/* The sections for the debugger are there only without -s. */
	kept = 1;
	if (strip != 0)
		kept = 0;
	check_section(&joined, ".debug_info", kept);
	check_section(&joined, ".zdebug_line", kept);
	check_section(&joined, ".line", kept);
	check_section(&joined, ".stab", kept);
	check_section(&joined, ".stabstr", kept);
	check_section(&joined, ".debug_macro", kept);
	check_section(&joined, ".debug_types", kept);

	/* A section with a place in memory stays whatever its name is, and so does one that is not for the debugger. */
	check_section(&joined, ".debug_table", 1);
	check_section(&joined, ".note.place", 1);
	check_section(&joined, ".text.inl", 1);

	/* The group that held only debugging information goes with it; the other one keeps its function. */
	groups = 0;
	for (index = 1; index < joined.sections.count; index++) {
		section = zc_obj_section_at(&joined, index);
		if (section->type == ZC_SHT_GROUP)
			groups++;
	}
	CHECK_U64(groups, strip != 0 ? 1U : 2U);

	/* The local symbols nothing names are there only without -s, and so is a name that a debugging section defines. */
	check_symbol(&joined, "strip.c", kept);
	check_symbol(&joined, "unused_local", kept);
	check_symbol(&joined, "other_local", kept);
	check_symbol(&joined, "debug_local", kept);
	check_symbol(&joined, "macros", kept);

	/* The names a later link can use stay. */
	check_symbol(&joined, "fn", 1);
	check_symbol(&joined, "other", 1);
	check_symbol(&joined, "weakdef", 1);
	check_symbol(&joined, "outside", 1);
	check_symbol(&joined, "maybe", 1);
	check_symbol(&joined, "shared", 1);
	check_symbol(&joined, "inl", 1);

	/* The local symbol of the relocation stays, and the relocation still names it. */
	check_symbol(&joined, "kept_local", 1);
	section = zc_obj_section_at(&joined, zc_obj_find_section(&joined, ".data"));
	CHECK_U64(section->relocs.count, 3);
	kept = 0;
	for (index = 0; index < section->relocs.count; index++) {
		reloc = zc_vec_at(&section->relocs, index);
		symbol = zc_obj_symbol_at(&joined, reloc->symbol);
		if (reloc->offset == 0 && reloc->type == word_type && strcmp(symbol->name, "kept_local") == 0)
			kept = 1;
	}
	CHECK_I64(kept, 1);

	/* Releases the objects. */
	zc_obj_free(&joined);
	remove(output_path);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* -s leaves the debugging sections and the local symbols nothing names out of a relocatable output, and the output is still an input of a link. */
static void
test_strip(void)
{
	struct zc_obj *objects[2];
	struct zc_obj *start;
	struct zc_obj joined;
	struct lk_input inputs[2];
	struct lk_options options;
	struct zc_diag diag;
	char message[TEXT_MAX];
	FILE *log;
	int status;
	int value;

	/* What stays and what goes, on each target; without -s everything stays. */
	check_strip(&zc_target_x86_64, ZC_R_X86_64_64, 0);
	check_strip(&zc_target_x86_64, ZC_R_X86_64_64, 1);
	check_strip(&zc_target_arm64, ZC_R_AARCH64_ABS64, 0);
	check_strip(&zc_target_arm64, ZC_R_AARCH64_ABS64, 1);
	check_strip(&zc_target_riscv64, ZC_R_RISCV_64, 0);
	check_strip(&zc_target_riscv64, ZC_R_RISCV_64, 1);

	/* The label that ties two RISC-V instructions together is named by a relocation. */
	objects[0] = assemble_for(&zc_target_riscv64, STRIP_PAIR_RISCV);
	status = link_with_strip(&zc_target_riscv64, 1, objects, 1, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_I64(read_object_for(&zc_target_riscv64, output_path, &joined), 0);
	check_symbol(&joined, ".Lupper", 1);
	check_symbol(&joined, ".Lother", 0);
	zc_obj_free(&joined);
	release_object(objects[0]);

	/* A program made from a stripped output runs like the one made from the whole output. */
	objects[0] = assemble(OBJECT_B);
	objects[1] = assemble(OBJECT_A);
	status = link_with_strip(&zc_target_x86_64, 1, objects, 2, message, sizeof(message));
	CHECK_I64(status, 0);
	start = assemble(OBJECT_START);
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_EXEC;
	options.output = second_path;
	memset(inputs, 0, sizeof(inputs));
	inputs[0].path = output_path;
	set_object(&inputs[1], start, "start.o");
	log = open_log(&diag);
	remove(second_path);
	status = lk_link(&options, inputs, 2, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	lk_options_free(&options);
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

/* A function and a non-alloc section that holds the address of a place in the COMDAT group's section; the label is one byte into the group. */
#define COMDAT_NOTE_X86 \
	"\t.text\n\t.globl second\nsecond:\tcall inl\n\tret\n" \
	"\t.section .text.inl,\"axG\",@progbits,inl,comdat\n\t.weak inl\ninl:\tnop\n.Lplace:\tret\n" \
	"\t.section .note.place,\"\",@progbits\n\t.quad .Lplace\n"
#define COMDAT_NOTE_I386 \
	"\t.text\n\t.globl second\nsecond:\tcall inl\n\tret\n" \
	"\t.section .text.inl,\"axG\",@progbits,inl,comdat\n\t.weak inl\ninl:\tnop\n.Lplace:\tret\n" \
	"\t.section .note.place,\"\",@progbits\n\t.long .Lplace\n"

/* Tells whether a relocation of the section is against a section symbol of the object: 1 or 0. */
static int
has_section_symbol_reloc(
	const struct zc_obj *obj,
	const char *name)
{
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	uint32_t index;

	/* The section's first relocation names a symbol of the section type. */
	index = zc_obj_find_section(obj, name);
	if (index == ZC_OBJ_NONE)
		return 0;
	section = zc_obj_section_at(obj, index);
	if (section->relocs.count != 1)
		return 0;
	reloc = zc_vec_at(&section->relocs, 0);
	if (zc_obj_symbol_at(obj, reloc->symbol)->type != ZC_STT_SECTION)
		return 0;

	/* It does. */
	return 1;
}

/* A relocation against a section a COMDAT group dropped becomes one that does nothing, instead of an error (RELA). */
static void
test_dropped_section_rela(void)
{
	struct zc_obj *objects[2];
	struct zc_obj joined;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	char message[TEXT_MAX];
	uint32_t index;
	int status;

	/* The first object keeps the group; the second's copy is dropped, and its note names a place in the copy. */
	objects[0] = assemble(COMDAT_FIRST);
	objects[1] = assemble(COMDAT_NOTE_X86);
	CHECK(has_section_symbol_reloc(objects[1], ".note.place"));
	status = link_relocatable(objects, 2, message, sizeof(message));
	if (status != 0)
		fprintf(stderr, "link of a dropped section's relocation failed:\n%s\n", message);
	CHECK_I64(status, 0);
	CHECK_I64(read_object(output_path, &joined), 0);

	/* The note has one relocation, of the type that does nothing, against no symbol, with no addend; the function's call is still a call to inl. */
	index = zc_obj_find_section(&joined, ".note.place");
	CHECK(index != ZC_OBJ_NONE);
	if (index != ZC_OBJ_NONE) {
		section = zc_obj_section_at(&joined, index);
		CHECK_U64(section->size, 8);
		CHECK_U64(section->relocs.count, 1);
		if (section->relocs.count == 1) {
			reloc = zc_vec_at(&section->relocs, 0);
			CHECK_U64(reloc->type, ZC_R_X86_64_NONE);
			CHECK_U64(reloc->symbol, 0);
			CHECK_I64(reloc->addend, 0);
		}
	}
	CHECK_U64(count_relocations(&joined), 3);
	zc_obj_free(&joined);
	remove(output_path);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* The same for a REL target: the field the relocation patched, which holds the addend, is zero in the output. */
static void
test_dropped_section_rel(void)
{
	char input_path[300];
	struct zc_obj *objects[2];
	struct zc_obj joined;
	struct zc_obj back;
	struct lk_input inputs[2];
	struct lk_options options;
	struct zc_diag diag;
	struct zc_buf image;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	char message[TEXT_MAX];
	FILE *log;
	FILE *file;
	uint32_t index;
	unsigned position;
	int status;

	/* The second object is written to a file, where the place's offset (1) is in the note's contents as a REL entry keeps it. */
	objects[0] = assemble_for(&zc_target_i386, COMDAT_FIRST);
	objects[1] = assemble_for(&zc_target_i386, COMDAT_NOTE_I386);
	sprintf(input_path, "%s.in", output_path);
	zc_diag_init(&diag, "ld-test", stderr);
	zc_buf_init(&image);
	CHECK_I64(zc_elf_write_rel(objects[1], &image, &diag), 0);
	file = fopen(input_path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fwrite(image.data, 1, image.length, file);
	fclose(file);
	zc_buf_free(&image);
	CHECK_I64(read_object_for(&zc_target_i386, input_path, &back), 0);
	index = zc_obj_find_section(&back, ".note.place");
	CHECK(index != ZC_OBJ_NONE);
	if (index != ZC_OBJ_NONE)
		CHECK_U64(zc_obj_section_at(&back, index)->data.data[0], 1);
	zc_obj_free(&back);

	/* Links the first object and the file. */
	lk_options_init(&options, &zc_target_i386);
	options.kind = LK_OUTPUT_RELOCATABLE;
	options.output = output_path;
	set_object(&inputs[0], objects[0], "first.o");
	memset(&inputs[1], 0, sizeof(inputs[1]));
	inputs[1].path = input_path;
	log = open_log(&diag);
	remove(output_path);
	status = lk_link(&options, inputs, 2, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	lk_options_free(&options);
	if (status != 0)
		fprintf(stderr, "link of a dropped section's relocation (REL) failed:\n%s\n", message);
	CHECK_I64(status, 0);
	CHECK_I64(read_object_for(&zc_target_i386, output_path, &joined), 0);

	/* The note's field is zero and its one relocation does nothing. */
	index = zc_obj_find_section(&joined, ".note.place");
	CHECK(index != ZC_OBJ_NONE);
	if (index != ZC_OBJ_NONE) {
		section = zc_obj_section_at(&joined, index);
		CHECK_U64(section->size, 4);
		for (position = 0; position < 4 && position < section->data.length; position++)
			CHECK_U64(section->data.data[position], 0);
		CHECK_U64(section->relocs.count, 1);
		if (section->relocs.count == 1) {
			reloc = zc_vec_at(&section->relocs, 0);
			CHECK_U64(reloc->type, ZC_R_386_NONE);
			CHECK_U64(reloc->symbol, 0);
			CHECK_I64(reloc->addend, 0);
		}
	}
	zc_obj_free(&joined);
	remove(output_path);
	remove(input_path);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* Makes a RISC-V object with an attributes section and a GNU attributes section of the lengths given; their contents are a byte of each. */
static struct zc_obj *
make_attributes_object(
	unsigned char proc_fill,
	size_t proc_size,
	unsigned char gnu_fill,
	size_t gnu_size)
{
	struct zc_obj *object;
	struct zc_obj_section *section;
	uint32_t index;
	size_t position;

	/* One section of each kind, with contents that tell which object they came from. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_riscv64);
	index = zc_obj_add_section(object, ".riscv.attributes", 0x70000003U, 0, 1, 0);
	section = zc_obj_section_at(object, index);
	for (position = 0; position < proc_size; position++)
		zc_buf_putc(&section->data, proc_fill);
	section->size = proc_size;
	index = zc_obj_add_section(object, ".gnu.attributes", 0x6ffffff5U, 0, 1, 0);
	section = zc_obj_section_at(object, index);
	for (position = 0; position < gnu_size; position++)
		zc_buf_putc(&section->data, gnu_fill);
	section->size = gnu_size;

	/* The object. */
	return object;
}

/* The attributes sections of two inputs are not joined: the first input's stay. */
static void
test_attributes(void)
{
	struct zc_obj *objects[2];
	struct zc_obj joined;
	const struct zc_obj_section *section;
	char message[TEXT_MAX];
	uint32_t index;
	unsigned count;
	int status;

	/* The first object's sections hold 11 and 5 bytes of 'a' and 'g'; the second's hold 7 and 3 of 'b' and 'h'. */
	objects[0] = make_attributes_object('a', 11, 'g', 5);
	objects[1] = make_attributes_object('b', 7, 'h', 3);
	status = link_relocatable_for(&zc_target_riscv64, objects, 2, message, sizeof(message));
	if (status != 0)
		fprintf(stderr, "link of attributes sections failed:\n%s\n", message);
	CHECK_I64(status, 0);
	CHECK_I64(read_object_for(&zc_target_riscv64, output_path, &joined), 0);

	/* One of each, with the first object's contents only. */
	count = 0;
	for (index = 1; index < joined.sections.count; index++) {
		section = zc_obj_section_at(&joined, index);
		if (strcmp(section->name, ".riscv.attributes") == 0) {
			count++;
			CHECK_U64(section->size, 11);
			CHECK_U64(section->data.data[0], 'a');
			CHECK_U64(section->data.data[10], 'a');
		}
		if (strcmp(section->name, ".gnu.attributes") == 0) {
			count++;
			CHECK_U64(section->size, 5);
			CHECK_U64(section->data.data[4], 'g');
		}
	}
	CHECK_U64(count, 2);
	zc_obj_free(&joined);
	remove(output_path);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* Makes an x86_64 object with a function section and a section ordered by its link to it, which holds an address in the function section. */
static struct zc_obj *
make_link_order_object(void)
{
	struct zc_obj *object;
	struct zc_obj_section *section;
	uint32_t text;
	uint32_t order;
	uint32_t symbol;

	/* A one-byte function, and eight bytes ordered by it, with the relocation that names it. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_x86_64);
	text = zc_obj_add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 1, 0);
	section = zc_obj_section_at(object, text);
	zc_buf_putc(&section->data, 0xc3);
	section->size = 1;
	order = zc_obj_add_section(object, "__patchable_function_entries", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_LINK_ORDER, 8, 0);
	section = zc_obj_section_at(object, order);
	zc_buf_zero(&section->data, 8);
	section->size = 8;
	section->link = text;
	symbol = zc_obj_add_symbol(object, "", ZC_STB_LOCAL, ZC_STT_SECTION, text, 0, 0);
	zc_obj_add_reloc(object, order, 0, ZC_R_X86_64_64, symbol, 0);

	/* The object. */
	return object;
}

/* A section ordered by its link is not joined with the others of its name, and its link is the output section of its function section. */
static void
test_link_order(void)
{
	struct zc_obj *objects[2];
	struct zc_obj joined;
	const struct zc_obj_section *section;
	char message[TEXT_MAX];
	uint32_t index;
	uint32_t text;
	unsigned count;
	int status;

	/* Two objects, each with a function section and its ordered section. */
	objects[0] = make_link_order_object();
	objects[1] = make_link_order_object();
	status = link_relocatable(objects, 2, message, sizeof(message));
	if (status != 0)
		fprintf(stderr, "link of sections ordered by their link failed:\n%s\n", message);
	CHECK_I64(status, 0);
	CHECK_I64(read_object(output_path, &joined), 0);

	/* The function sections are one (two bytes); the ordered sections are two, of eight bytes each, both linked to it. */
	text = zc_obj_find_section(&joined, ".text");
	CHECK(text != ZC_OBJ_NONE);
	CHECK_U64(section_size(&joined, ".text"), 2);
	count = 0;
	for (index = 1; index < joined.sections.count; index++) {
		section = zc_obj_section_at(&joined, index);
		if (strcmp(section->name, "__patchable_function_entries") != 0)
			continue;
		count++;
		CHECK_U64(section->size, 8);
		CHECK((section->flags & ZC_SHF_LINK_ORDER) != 0);
		CHECK_U64(section->link, text);
		CHECK_U64(section->relocs.count, 1);
	}
	CHECK_U64(count, 2);
	zc_obj_free(&joined);
	remove(output_path);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* A retained section and one that is not, of one name, stay two sections in the output of -r, each joined with its own kind. */
static void
test_retain_same_name(void)
{
	struct zc_obj *objects[2];
	struct zc_obj joined;
	const struct zc_obj_section *section;
	char message[TEXT_MAX];
	uint32_t index;
	unsigned retained;
	unsigned plain;
	int status;
	int different;

	/* Each object has both kinds of the section foo. */
	objects[0] = assemble("\t.section foo,\"aw\"\n\t.byte 1\n\t.section foo,\"awR\"\n\t.byte 2\n");
	objects[1] = assemble("\t.section foo,\"awR\"\n\t.byte 3\n\t.section foo,\"aw\"\n\t.byte 4\n");
	status = link_relocatable(objects, 2, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_I64(read_object(output_path, &joined), 0);

	/* The output has one foo of each kind, with two bytes. */
	retained = 0;
	plain = 0;
	for (index = 1; index < joined.sections.count; index++) {
		section = zc_obj_section_at(&joined, index);
		different = strcmp(section->name, "foo");
		if (different != 0)
			continue;
		CHECK_U64(section->size, 2);
		if ((section->flags & ZC_SHF_GNU_RETAIN) != 0)
			retained++;
		else
			plain++;
	}
	CHECK_U64(retained, 1);
	CHECK_U64(plain, 1);
	zc_obj_free(&joined);
	release_object(objects[0]);
	release_object(objects[1]);
}

/* Returns the OS ABI byte of an ELF file, or -1. */
static int
osabi_of(
	const char *path)
{
	unsigned char *bytes;
	size_t size;
	int value;

	/* The byte is in the identification, which every ELF file has. */
	bytes = read_file(path, &size);
	if (bytes == NULL)
		return -1;
	value = -1;
	if (size > ZC_EI_OSABI)
		value = bytes[ZC_EI_OSABI];
	free(bytes);
	return value;
}

/* Reports whether a file holds the text somewhere. */
static int
file_has(
	const char *path,
	const char *text)
{
	unsigned char *bytes;
	size_t size;
	size_t length;
	size_t at;
	int different;

	/* Compares at every place of the file. */
	bytes = read_file(path, &size);
	if (bytes == NULL)
		return -1;
	length = strlen(text);
	for (at = 0; at + length <= size; at++) {
		different = memcmp(bytes + at, text, length);
		if (different == 0) {
			free(bytes);
			return 1;
		}
	}
	free(bytes);
	return 0;
}

/* The output of -r names the GNU OS ABI only when it has a retained section, a program made from it never does, and GNU ld keeps the section. */
static void
test_retain_osabi(void)
{
	struct zc_obj *objects[1];
	const char *binary;
	char message[TEXT_MAX];
	char command[1024];
	int status;

	/* Without a retained section the byte is 0. */
	objects[0] = assemble("\t.globl _start\n_start:\tret\n\t.section plain,\"a\"\n\t.ascii \"marker-plain\"\n");
	status = link_relocatable(objects, 1, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_I64(osabi_of(output_path), 0);
	release_object(objects[0]);

	/* With one it is ELFOSABI_GNU. */
	objects[0] = assemble("\t.globl _start\n_start:\tret\n\t.section plain,\"a\"\n\t.ascii \"marker-plain\"\n\t.section kept,\"aR\"\n\t.ascii \"marker-kept\"\n");
	status = link_relocatable(objects, 1, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_I64(osabi_of(output_path), ZC_ELFOSABI_GNU);
	release_object(objects[0]);

	/* A program linked from it by this ld has the byte 0, and keeps the retained section only. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary != NULL) {
		CHECK(strlen(binary) + strlen(second_path) + strlen(output_path) + 64 < sizeof(command));
		sprintf(command, "'%s/ld' -e _start --gc-sections -o '%s' '%s'", binary, second_path, output_path);
		status = system(command);
		CHECK_I64(status, 0);
		CHECK_I64(osabi_of(second_path), 0);
		CHECK_I64(file_has(second_path, "marker-kept"), 1);
		CHECK_I64(file_has(second_path, "marker-plain"), 0);
		remove(second_path);
	}

	/* GNU ld, where the host has one for this target, reads the flag because of the byte. */
	status = system("ld -V 2>/dev/null | grep GNU >/dev/null && ld -V | grep elf_x86_64 >/dev/null");
	if (status == 0) {
		sprintf(command, "ld -m elf_x86_64 -e _start --gc-sections -o '%s' '%s'", second_path, output_path);
		status = system(command);
		CHECK_I64(status, 0);
		CHECK_I64(file_has(second_path, "marker-kept"), 1);
		CHECK_I64(file_has(second_path, "marker-plain"), 0);
		remove(second_path);
	}
	remove(output_path);
}

/* -Map with -r is an error, and no file is written. */
static void
test_map_with_relocatable(void)
{
	struct lk_input inputs[1];
	struct lk_options options;
	struct zc_diag diag;
	struct zc_obj *object;
	char message[TEXT_MAX];
	FILE *log;
	FILE *file;
	int status;

	/* One object, a relocatable output and a map file. */
	object = assemble(OBJECT_B);
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_RELOCATABLE;
	options.output = output_path;
	options.map_file = map_path;
	set_object(&inputs[0], object, "b.o");
	log = open_log(&diag);
	remove(output_path);
	remove(map_path);
	status = lk_link(&options, inputs, 1, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	lk_options_free(&options);

	/* The link is refused with a message that names the option; neither file is made. */
	CHECK_I64(status, -1);
	CHECK(contains(message, "-Map"));
	file = fopen(output_path, "rb");
	CHECK(file == NULL);
	if (file != NULL)
		fclose(file);
	file = fopen(map_path, "rb");
	CHECK(file == NULL);
	if (file != NULL)
		fclose(file);
	release_object(object);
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

/* Assembles an x86_64 object and marks its sections of one name as compressed; the linker does not look into the contents. */
static struct zc_obj *
assemble_compressed(
	const char *text,
	const char *name)
{
	struct zc_obj *object;
	uint32_t index;

	/* The object, and the flag. */
	object = assemble(text);
	index = zc_obj_find_section(object, name);
	CHECK(index != ZC_OBJ_NONE);
	if (index != ZC_OBJ_NONE)
		zc_obj_section_at(object, index)->flags |= ZC_SHF_COMPRESSED;

	/* The object. */
	return object;
}

/* Compressed sections are not joined, and not given relocations: one alone stays as it is, and -s leaves them out. */
static void
test_compressed(void)
{
	static const struct {
		const char *first;
		const char *second;
		const char *name;	/* the section */
		int flagged;		/* 1 when the flag marks it, 0 when only its name does */
		int joined;		/* 1 when the link works without -s */
		const char *refused;	/* what the message says otherwise */
	} cases[] = {
		{ "\t.section .debug_str,\"\",@progbits\n\t.ascii \"abc\"\n", "\t.text\n\tnop\n", ".debug_str", 1, 1, "" },
		{ "\t.section .debug_str,\"\",@progbits\n\t.ascii \"abc\"\n", "\t.section .debug_str,\"\",@progbits\n\t.ascii \"de\"\n", ".debug_str", 1, 0, "in.o(.debug_str): a compressed section" },
		{ "\t.section .debug_info,\"\",@progbits\n\t.long there\n", "\t.text\n\tnop\n", ".debug_info", 1, 0, "in.o(.debug_info): a compressed section" },
		{ "\t.section .zdebug_str,\"\",@progbits\n\t.ascii \"abc\"\n", "\t.section .zdebug_str,\"\",@progbits\n\t.ascii \"de\"\n", ".zdebug_str", 0, 0, "in.o(.zdebug_str): a compressed section" }
	};
	struct zc_obj *objects[2];
	struct zc_obj joined;
	const struct zc_obj_section *section;
	char message[TEXT_MAX];
	FILE *file;
	size_t index;
	uint32_t found;
	int status;

	/* Each pair of objects. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		if (cases[index].flagged != 0) {
			objects[0] = assemble_compressed(cases[index].first, cases[index].name);
		} else {
			objects[0] = assemble(cases[index].first);
		}
		if (cases[index].flagged != 0 && strstr(cases[index].second, cases[index].name) != NULL) {
			objects[1] = assemble_compressed(cases[index].second, cases[index].name);
		} else {
			objects[1] = assemble(cases[index].second);
		}

		/* Kept with its flag and its three bytes, or refused with one message and no output. */
		status = link_relocatable(objects, 2, message, sizeof(message));
		if (cases[index].joined != 0) {
			CHECK_I64(status, 0);
			CHECK_STR(message, "");
			CHECK_I64(read_object(output_path, &joined), 0);
			found = zc_obj_find_section(&joined, cases[index].name);
			CHECK(found != ZC_OBJ_NONE);
			if (found != ZC_OBJ_NONE) {
				section = zc_obj_section_at(&joined, found);
				CHECK((section->flags & ZC_SHF_COMPRESSED) != 0);
				CHECK_U64(section->size, 3);
			}
			zc_obj_free(&joined);
		} else {
			CHECK_I64(status, -1);
			CHECK(strstr(message, cases[index].refused) != NULL);
			CHECK(strstr(message, "a compressed section") != NULL);
			CHECK(strchr(message, '\n') == message + strlen(message) - 1U);
			file = fopen(output_path, "rb");
			CHECK(file == NULL);
			if (file != NULL)
				fclose(file);
		}

		/* The debugging information is left out before anything is joined. */
		status = link_with_strip(&zc_target_x86_64, 1, objects, 2, message, sizeof(message));
		CHECK_I64(status, 0);
		CHECK_STR(message, "");
		remove(output_path);
		release_object(objects[0]);
		release_object(objects[1]);
	}
}

/* In an object whose addends are in the contents, the ones of a compressed section are not looked for: the object is read, and the relocation keeps its place. */
static void
test_compressed_rel(void)
{
	struct zc_obj *object;
	struct zc_obj back;
	struct zc_buf image;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	unsigned char *header;
	uint64_t table;
	uint32_t index;
	FILE *log;
	int status;

	/* An i386 object with a relocation at the place 8 of a section of 12 bytes. */
	object = assemble_for(&zc_target_i386, "\t.section .debug_info,\"\",@progbits\n\t.long 1\n\t.long 2\n\t.long there+7\n");
	log = open_log(&diag);
	zc_buf_init(&image);
	CHECK_I64(zc_elf_write_rel(object, &image, &diag), 0);
	release_object(object);
	zc_obj_init(&back, NULL);
	status = zc_elf_read(image.data, image.length, "i.o", &zc_target_i386, &back, &diag);
	CHECK_I64(status, 0);
	index = zc_obj_find_section(&back, ".debug_info");
	CHECK(index != ZC_OBJ_NONE);
	zc_obj_free(&back);

	/* In the file it becomes a compressed section of 6 bytes.  The section headers are at e_shoff (0x20), 40 bytes each, with the flags at 8 and the size at 20. */
	if (index != ZC_OBJ_NONE) {
		table = zc_get_le(image.data + 0x20, 4);
		header = image.data + table + (size_t)index * 40U;
		zc_put_le(header + 8, ZC_SHF_COMPRESSED, 4);
		zc_put_le(header + 20, 6, 4);
		zc_obj_init(&back, NULL);
		status = zc_elf_read(image.data, image.length, "i.o", &zc_target_i386, &back, &diag);
		CHECK_I64(status, 0);
		if (status == 0) {
			section = zc_obj_section_at(&back, index);
			CHECK_U64(section->relocs.count, 1);
			reloc = zc_vec_at(&section->relocs, 0);
			CHECK_U64(reloc->offset, 8);
			CHECK_I64(reloc->addend, 0);
		}
		zc_obj_free(&back);

		/* Without the flag the place is outside the section, which is an error. */
		zc_put_le(header + 8, 0, 4);
		zc_obj_init(&back, NULL);
		status = zc_elf_read(image.data, image.length, "i.o", &zc_target_i386, &back, &diag);
		CHECK_I64(status, -1);
		zc_obj_free(&back);
	}

	/* Frees the file's bytes. */
	fclose(log);
	zc_buf_free(&image);
}

/* Tests zlib inflate (stored, fixed, dynamic, and corrupt inputs) and ELF section expansion. */
static void
test_inflate_and_expand(void)
{
	/* Stored block: "hello stored block" (18 bytes). */
	static const unsigned char z_stored[] = {
		0x78, 0x01, 0x01, 0x12, 0x00, 0xed, 0xff,
		0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x20, 0x73, 0x74, 0x6f,
		0x72, 0x65, 0x64, 0x20, 0x62, 0x6c, 0x6f, 0x63, 0x6b,
		0x42, 0x51, 0x06, 0xf1
	};
	/* Fixed Huffman block with back-reference: "abcabcabcabc" (12 bytes). */
	static const unsigned char z_fixed[] = {
		0x78, 0x9c, 0x4b, 0x4c, 0x4a, 0x4e, 0x84, 0x21, 0x00,
		0x1d, 0xe0, 0x04, 0x99
	};
	/* Dynamic Huffman block (265 bytes). */
	static const unsigned char z_dynamic[] = {
		0x78, 0x9c, 0xcd, 0xce, 0xb7, 0x11, 0x80, 0x30, 0x14, 0x03, 0xd0, 0x55,
		0x34, 0x02, 0x39, 0x8c, 0x43, 0x30, 0x19, 0x3e, 0x18, 0x9b, 0x34, 0x3d,
		0xa8, 0xa2, 0x61, 0x00, 0x5e, 0xa5, 0x3b, 0xa9, 0x90, 0x69, 0x14, 0x16,
		0xdb, 0x16, 0x3d, 0x72, 0x2d, 0xfb, 0x84, 0x4a, 0x0e, 0x74, 0x76, 0x9c,
		0x57, 0xc8, 0xa6, 0x34, 0xcc, 0x53, 0x0f, 0xd9, 0x75, 0xa2, 0x94, 0x1a,
		0x8e, 0xeb, 0xf9, 0x41, 0x18, 0xc5, 0x49, 0x0a, 0x45, 0x86, 0x32, 0x12,
		0x6a, 0x69, 0xa2, 0x95, 0x1a, 0xd2, 0xf4, 0x93, 0xf1, 0x7b, 0xff, 0x2b,
		0xdd, 0x43, 0x3b, 0x64, 0x72
	};
	/* Fixed Huffman block with out-of-range distance (dist=2 when only 1 literal emitted). */
	static const unsigned char z_bad_dist[] = {
		0x78, 0x9c, 0x4b, 0x04, 0x11, 0x00, 0x00, 0x00, 0x00, 0x01
	};
	/* Reserved block type BTYPE=3. */
	static const unsigned char z_bad_btype[] = {
		0x78, 0x9c, 0x07, 0x00, 0x00, 0x00, 0x01
	};
	struct zc_buf out;
	struct zc_obj obj;
	struct zc_diag diag;
	struct zc_obj_section *sec;
	unsigned char mut[128];
	unsigned char chdr[24];
	FILE *log;
	size_t prefix;
	uint32_t s_zlib;
	uint32_t s_zstd;
	uint32_t s_huge;
	int status;

	zc_buf_init(&out);

	/* 1. Stored block. */
	status = zc_inflate_zlib(z_stored, sizeof(z_stored), 18U, &out);
	CHECK_I64(status, 0);
	CHECK_U64(out.length, 18U);
	CHECK(memcmp(out.data, "hello stored block", 18U) == 0);

	/* 2. Fixed Huffman block. */
	status = zc_inflate_zlib(z_fixed, sizeof(z_fixed), 12U, &out);
	CHECK_I64(status, 0);
	CHECK_U64(out.length, 12U);
	CHECK(memcmp(out.data, "abcabcabcabc", 12U) == 0);

	/* 3. Dynamic Huffman block. */
	status = zc_inflate_zlib(z_dynamic, sizeof(z_dynamic), 265U, &out);
	CHECK_I64(status, 0);
	CHECK_U64(out.length, 265U);
	CHECK(memcmp(out.data, "the quick brown fox jumps over the lazy dog 0123456789 ", 55U) == 0);

	/* 4. Corrupt inputs: truncated at every prefix. */
	for (prefix = 0; prefix < sizeof(z_fixed); prefix++) {
		status = zc_inflate_zlib(z_fixed, prefix, 12U, &out);
		CHECK_I64(status, -1);
	}

	/* 5. Trailing garbage byte before Adler-32. */
	memcpy(mut, z_fixed, sizeof(z_fixed) - 4U);
	mut[sizeof(z_fixed) - 4U] = 0x00;
	memcpy(mut + sizeof(z_fixed) - 3U, z_fixed + sizeof(z_fixed) - 4U, 4U);
	CHECK_I64(zc_inflate_zlib(mut, sizeof(z_fixed) + 1U, 12U, &out), -1);

	/* 6. Size mismatch and huge expected_size. */
	CHECK_I64(zc_inflate_zlib(z_fixed, sizeof(z_fixed), 11U, &out), -1);
	CHECK_I64(zc_inflate_zlib(z_fixed, sizeof(z_fixed), 13U, &out), -1);
	CHECK_I64(zc_inflate_zlib(z_fixed, sizeof(z_fixed), (size_t)ZC_INFLATE_MAX_SIZE + 1U, &out), -1);

	/* 7. Out-of-range distance and reserved BTYPE=3. */
	CHECK_I64(zc_inflate_zlib(z_bad_dist, sizeof(z_bad_dist), 4U, &out), -1);
	CHECK_I64(zc_inflate_zlib(z_bad_btype, sizeof(z_bad_btype), 0U, &out), -1);

	/* 8. Bad header checksum, FDICT bit, and bad Adler-32 trailer. */
	memcpy(mut, z_fixed, sizeof(z_fixed));
	mut[1] ^= 0x01;
	CHECK_I64(zc_inflate_zlib(mut, sizeof(z_fixed), 12U, &out), -1);
	memcpy(mut, z_fixed, sizeof(z_fixed));
	mut[0] = 0x78;
	mut[1] = 0xbb;
	CHECK_I64(zc_inflate_zlib(mut, sizeof(z_fixed), 12U, &out), -1);
	memcpy(mut, z_fixed, sizeof(z_fixed));
	mut[sizeof(z_fixed) - 1U] ^= 0xff;
	CHECK_I64(zc_inflate_zlib(mut, sizeof(z_fixed), 12U, &out), -1);

	zc_buf_free(&out);

	/* 9. zc_elf_expand: expands ZLIB section, leaves ZSTD section untouched. */
	log = open_log(&diag);
	zc_obj_init(&obj, &zc_target_x86_64);
	s_zlib = zc_obj_add_section(&obj, ".debug_str", ZC_SHT_PROGBITS, ZC_SHF_COMPRESSED, 1, 0);
	memset(chdr, 0, sizeof(chdr));
	zc_put_le(chdr + 0, ZC_ELFCOMPRESS_ZLIB, 4);
	zc_put_le(chdr + 8, 12, 8);
	zc_put_le(chdr + 16, 4, 8);
	sec = zc_obj_section_at(&obj, s_zlib);
	zc_buf_append(&sec->data, chdr, sizeof(chdr));
	zc_buf_append(&sec->data, z_fixed, sizeof(z_fixed));
	sec->size = sec->data.length;

	s_zstd = zc_obj_add_section(&obj, ".debug_other", ZC_SHT_PROGBITS, ZC_SHF_COMPRESSED, 1, 0);
	memset(chdr, 0, sizeof(chdr));
	zc_put_le(chdr + 0, ZC_ELFCOMPRESS_ZSTD, 4);
	zc_put_le(chdr + 8, 12, 8);
	zc_put_le(chdr + 16, 1, 8);
	sec = zc_obj_section_at(&obj, s_zstd);
	zc_buf_append(&sec->data, chdr, sizeof(chdr));
	sec->size = sec->data.length;

	CHECK_I64(zc_elf_expand(&obj, "exp.o", &diag), 0);
	sec = zc_obj_section_at(&obj, s_zlib);
	CHECK_U64(sec->flags & ZC_SHF_COMPRESSED, 0);
	CHECK_U64(sec->align, 4);
	CHECK_U64(sec->size, 12);
	CHECK(memcmp(sec->data.data, "abcabcabcabc", 12U) == 0);
	/* Guard: ZSTD section stays compressed. */
	sec = zc_obj_section_at(&obj, s_zstd);
	CHECK((sec->flags & ZC_SHF_COMPRESSED) != 0);
	zc_obj_free(&obj);

	/* 10. zc_elf_expand: huge ch_size fails cleanly without crashing. */
	zc_obj_init(&obj, &zc_target_x86_64);
	s_huge = zc_obj_add_section(&obj, ".debug_huge", ZC_SHT_PROGBITS, ZC_SHF_COMPRESSED, 1, 0);
	memset(chdr, 0, sizeof(chdr));
	zc_put_le(chdr + 0, ZC_ELFCOMPRESS_ZLIB, 4);
	zc_put_le(chdr + 8, UINT64_C(0xffffffffffffffff), 8);
	zc_put_le(chdr + 16, 1, 8);
	sec = zc_obj_section_at(&obj, s_huge);
	zc_buf_append(&sec->data, chdr, sizeof(chdr));
	zc_buf_append(&sec->data, z_fixed, sizeof(z_fixed));
	sec->size = sec->data.length;
	CHECK_I64(zc_elf_expand(&obj, "huge.o", &diag), -1);
	zc_obj_free(&obj);

	/* 11. zc_elf_expand: a ch_addralign that is not a power of two is refused. */
	zc_obj_init(&obj, &zc_target_x86_64);
	s_zlib = zc_obj_add_section(&obj, ".debug_align", ZC_SHT_PROGBITS, ZC_SHF_COMPRESSED, 1, 0);
	memset(chdr, 0, sizeof(chdr));
	zc_put_le(chdr + 0, ZC_ELFCOMPRESS_ZLIB, 4);
	zc_put_le(chdr + 8, 12, 8);
	zc_put_le(chdr + 16, 3, 8);
	sec = zc_obj_section_at(&obj, s_zlib);
	zc_buf_append(&sec->data, chdr, sizeof(chdr));
	zc_buf_append(&sec->data, z_fixed, sizeof(z_fixed));
	sec->size = sec->data.length;
	CHECK_I64(zc_elf_expand(&obj, "align.o", &diag), -1);
	zc_obj_free(&obj);

	fclose(log);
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
	test_local_values();
	test_comdat();
	test_comdat_missing_name();
	test_local_signature();
	test_strip();
	test_dropped_section_rela();
	test_dropped_section_rel();
	test_attributes();
	test_link_order();
	test_retain_same_name();
	test_retain_osabi();
	test_compressed();
	test_compressed_rel();
	test_inflate_and_expand();
	test_map_with_relocatable();
	test_whole_archive();
	test_export_list();
	test_interpose();
	test_map();
	test_options();

	/* The summary line the runner reads. */
	status = check_report("test_ld_relocatable");
	return status;
}
