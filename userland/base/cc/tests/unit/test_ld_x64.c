/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 relocations of the linker.
 *
 * The expected values come from the formulas of [X64] 4.4 (S + A - P, G + GOT
 * + A - P, and the rest of the table), from the byte forms of the
 * instructions in [SDM2], and from the thread-local layout of the tree's
 * loader (include/uapi/tls.h), worked out by hand for each case.  The
 * inputs are assembled by the tree's assembler from text, or built through
 * the object model when a case needs a relocation the assembler does not
 * write.  A static link runs lk_link and the output file is read back by
 * the small independent reader below (its own section, symbol and program
 * header readers, which share nothing with the linker's output code); a
 * position-independent link runs the stages of the linker one by one up to
 * the application of the relocations and looks at the image and the
 * dynamic relocations the stages made.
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

/* The relocation part of x86_64 is part of this program, so that its helper functions can be called directly; the table it defines is the one the linker uses. */
#include "x86_64/x64_reloc.c"

/* The size of the buffers that hold a diagnostic text. */
#define TEXT_MAX 8192

/* The page size of x86_64. */
#define PAGE 0x1000U

/* The edges of the 32-bit fields, as signed 64-bit numbers. */
#define TWO_31	((int64_t)1 << 31)
#define TWO_32	((int64_t)1 << 32)

/* The program header types the reader looks at. */
#define PT_LOAD_TYPE		1U
#define PT_PHDR_TYPE		6U
#define PT_TLS_TYPE		7U
#define PT_GNU_STACK_TYPE	0x6474e551U

/*
 * The output file of the static links of this program (one at a time).
 */
static char output_path[256];

/*
 * The result of one link: its status, the diagnostics and the output file
 * as written (NULL when the link failed).
 */
struct linked {
	int status;
	unsigned char *bytes;
	size_t size;
	char message[TEXT_MAX];
};

/*
 * What the section header of one output section says.
 */
struct section_view {
	uint32_t type;
	uint64_t flags;
	uint64_t address;
	uint64_t offset;
	uint64_t size;
};

/* Reads a little-endian number of size bytes; the reader's own, not the tools'. */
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

/* Reads what a sink has collected into text, and leaves the sink at its end. */
static void
read_log(
	FILE *log,
	char *text,
	size_t size)
{
	size_t length;

	/* Rewinds to read, then goes back to the end so later messages are appended. */
	fflush(log);
	rewind(log);
	length = fread(text, 1, size - 1U, log);
	text[length] = '\0';
	fseek(log, 0, SEEK_END);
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

/* Frees an object made by assemble or new_object. */
static void
free_object(
	struct zc_obj *object)
{
	/* The tables first, then the structure the test allocated. */
	zc_obj_free(object);
	free(object);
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

/* Changes the addend of one relocation of a section of an assembled object. */
static void
set_addend(
	struct zc_obj *object,
	const char *section_name,
	size_t index,
	int64_t addend)
{
	struct zc_obj_section *section;
	struct zc_obj_reloc *reloc;
	uint32_t section_index;

	/* The relocation as the assembler wrote it. */
	section_index = zc_obj_find_section(object, section_name);
	CHECK(section_index != ZC_OBJ_NONE);
	section = zc_obj_section_at(object, section_index);
	CHECK(index < section->relocs.count);
	reloc = zc_vec_at(&section->relocs, index);

	/* The new addend. */
	reloc->addend = addend;
}

/* Changes the type of one relocation of a section of an assembled object. */
static void
set_type(
	struct zc_obj *object,
	const char *section_name,
	size_t index,
	uint32_t type)
{
	struct zc_obj_section *section;
	struct zc_obj_reloc *reloc;
	uint32_t section_index;

	/* The relocation as the assembler wrote it. */
	section_index = zc_obj_find_section(object, section_name);
	CHECK(section_index != ZC_OBJ_NONE);
	section = zc_obj_section_at(object, section_index);
	CHECK(index < section->relocs.count);
	reloc = zc_vec_at(&section->relocs, index);

	/* The new type. */
	reloc->type = type;
}

/* Adds a relocation to an assembled object, against the named symbol (made undefined when the object has none). */
static void
add_reloc(
	struct zc_obj *object,
	const char *section_name,
	uint64_t offset,
	uint32_t type,
	const char *symbol_name,
	int64_t addend)
{
	uint32_t section_index;
	uint32_t symbol_index;

	/* The section and the symbol by name. */
	section_index = zc_obj_find_section(object, section_name);
	CHECK(section_index != ZC_OBJ_NONE);
	symbol_index = zc_obj_find_symbol(object, symbol_name);
	if (symbol_index == ZC_OBJ_NONE)
		symbol_index = zc_obj_add_symbol(object, symbol_name, ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);

	/* The relocation. */
	zc_obj_add_reloc(object, section_index, offset, type, symbol_index, addend);
}

/* Links the inputs as a static executable into the output file and reads the file back. */
static void
link_inputs(
	struct linked *result,
	const struct lk_input *inputs,
	size_t count,
	int no_relax)
{
	struct zc_diag diag;
	struct lk_options options;
	FILE *log;
	FILE *file;
	long length;

	/* A static executable in the test's output file. */
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_EXEC;
	options.output = output_path;
	options.no_relax = no_relax;

	/* No leftover from an earlier link can be mistaken for this one's output. */
	remove(output_path);

	/* Runs the link. */
	memset(result, 0, sizeof(*result));
	log = open_log(&diag);
	result->status = lk_link(&options, inputs, count, &diag);
	read_log(log, result->message, sizeof(result->message));
	fclose(log);
	if (result->status != 0 && getenv("LDX64_VERBOSE") != NULL)
		fprintf(stderr, "link failed: %s\n", result->message);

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

/* Links in-memory objects (named a.o, b.o, ...) as a static executable. */
static void
link_objects(
	struct linked *result,
	struct zc_obj **objects,
	size_t count,
	int no_relax)
{
	struct lk_input inputs[8];
	size_t index;

	/* One in-memory input for each object. */
	CHECK(count <= 8);
	memset(inputs, 0, sizeof(inputs));
	for (index = 0; index < count; index++) {
		inputs[index].object = objects[index];
		inputs[index].name = "a.o";
	}
	if (count > 1)
		inputs[1].name = "b.o";

	/* The link. */
	link_inputs(result, inputs, count, no_relax);
}

/* Assembles one text and links it alone as a static executable. */
static void
link_text(
	struct linked *result,
	const char *text)
{
	struct zc_obj *object;

	/* The object. */
	object = assemble(text);
	link_objects(result, &object, 1, 0);
	free_object(object);
}

/* Frees what link_inputs read. */
static void
release(
	struct linked *result)
{
	/* The bytes of the output file, if there were any. */
	free(result->bytes);
	result->bytes = NULL;
}

/* Finds an output section by name through the section header table: 1 when found. */
static int
find_section(
	const struct linked *result,
	const char *name,
	struct section_view *view)
{
	const unsigned char *header;
	const unsigned char *names;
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
		if (strcmp((const char *)names + le(header, 4), name) != 0)
			continue;
		view->type = (uint32_t)le(header + 4, 4);
		view->flags = le(header + 8, 8);
		view->address = le(header + 0x10, 8);
		view->offset = le(header + 0x18, 8);
		view->size = le(header + 0x20, 8);
		return 1;
	}

	/* No section of that name. */
	return 0;
}

/* Finds a symbol of the output's .symtab by name: 1 when found. */
static int
find_symbol(
	const struct linked *result,
	const char *name,
	uint64_t *value)
{
	struct section_view symtab;
	struct section_view strtab;
	const unsigned char *entry;
	const char *names;
	uint64_t position;

	/* The table and its strings. */
	if (find_section(result, ".symtab", &symtab) == 0)
		return 0;
	if (find_section(result, ".strtab", &strtab) == 0)
		return 0;
	names = (const char *)result->bytes + strtab.offset;

	/* Each entry is 24 bytes: name (4), info, other, shndx (2), value (8), size (8). */
	for (position = 24; position < symtab.size; position += 24) {
		entry = result->bytes + symtab.offset + position;
		if (strcmp(names + le(entry, 4), name) != 0)
			continue;
		*value = le(entry + 8, 8);
		return 1;
	}

	/* No such symbol. */
	return 0;
}

/* Returns the output file's bytes that show at an address of an allocated section with contents; the address must be inside one. */
static const unsigned char *
bytes_at(
	const struct linked *result,
	uint64_t address)
{
	const unsigned char *header;
	uint64_t table;
	uint64_t section_address;
	uint64_t section_size;
	unsigned count;
	unsigned index;

	/* Looks for an allocated section that holds the address. */
	table = le(result->bytes + 0x28, 8);
	count = (unsigned)le(result->bytes + 0x3c, 2);
	for (index = 1; index < count; index++) {
		header = result->bytes + table + (uint64_t)index * 64U;
		if ((le(header + 8, 8) & 2U) == 0)
			continue;
		if (le(header + 4, 4) == 8U)
			continue;
		section_address = le(header + 0x10, 8);
		section_size = le(header + 0x20, 8);
		if (address < section_address || address - section_address >= section_size)
			continue;

		/* The offset in the file follows the offset in the section. */
		return result->bytes + le(header + 0x18, 8) + (address - section_address);
	}

	/* The test asked for an address that has no bytes. */
	CHECK(0);
	return result->bytes;
}

/* Looks up a section that must exist. */
static struct section_view
need_section(
	const struct linked *result,
	const char *name)
{
	struct section_view view;
	int found;

	/* The section. */
	memset(&view, 0, sizeof(view));
	found = find_section(result, name, &view);
	CHECK(found == 1);

	/* Its header. */
	return view;
}

/* Looks up a symbol that must exist. */
static uint64_t
need_symbol(
	const struct linked *result,
	const char *name)
{
	uint64_t value;
	int found;

	/* The symbol's value (its address in an executable). */
	value = 0;
	found = find_symbol(result, name, &value);
	CHECK(found == 1);

	/* The address. */
	return value;
}

/* Reads the 32-bit field at an address of the output. */
static uint32_t
field32(
	const struct linked *result,
	uint64_t address)
{
	/* The bytes of the section that holds the address. */
	return (uint32_t)le(bytes_at(result, address), 4);
}

/* Checks the bytes at an address of the output against a list of bytes. */
static void
check_bytes(
	const struct linked *result,
	uint64_t address,
	const unsigned char *expected,
	size_t count)
{
	size_t index;

	/* One byte at a time, so a section boundary inside the range is found. */
	for (index = 0; index < count; index++)
		CHECK_U64(*bytes_at(result, address + index), expected[index]);
}

/* The text every static test starts with: the entry symbol. */
#define START_TEXT "\t.text\n\t.globl _start\n_start:\n"

/*
 * R_X86_64_PC32: S + A - P (psABI 4.4).
 *
 * The first field is the displacement of leaq x(%rip) at .text+3, whose
 * addend is -4 because the displacement is relative to the end of the
 * instruction: x - (field address + 4).  The second is `.long x - .` at
 * .text+7 (addend 0): x - (field address).
 */
static void
test_pc32(void)
{
	struct linked result;
	struct section_view text;
	uint64_t x;

	/* A data label referenced twice from the code. */
	link_text(&result, START_TEXT "\tleaq x(%rip), %rax\n\t.long x - .\n\t.data\nx:\t.quad 1\n");
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	x = need_symbol(&result, "x");

	/* leaq is 48 8d 05 d32: the field is at offset 3. */
	CHECK_U64(*bytes_at(&result, text.address), 0x48);
	CHECK_U64(*bytes_at(&result, text.address + 1), 0x8d);
	CHECK_U64(*bytes_at(&result, text.address + 2), 0x05);
	CHECK_U64(field32(&result, text.address + 3), (uint32_t)(x - (text.address + 3U + 4U)));

	/* The .long follows the instruction. */
	CHECK_U64(field32(&result, text.address + 7), (uint32_t)(x - (text.address + 7U)));
	release(&result);
}

/*
 * R_X86_64_PLT32 against a function in the output: S + A - P (a static
 * link needs no PLT: the function is called directly).
 */
static void
test_plt32_local(void)
{
	struct linked result;
	struct zc_obj *objects[2];
	struct section_view text;
	struct section_view got;
	uint64_t f;

	/* One object calls f, another defines it. */
	objects[0] = assemble(START_TEXT "\tcall f\n\tret\n");
	objects[1] = assemble("\t.text\n\t.globl f\n\t.type f, @function\nf:\tret\n");
	link_objects(&result, objects, 2, 0);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		text = need_section(&result, ".text");
		f = need_symbol(&result, "f");

		/* call is e8 d32 with the field at offset 1: f - (field address + 4). */
		CHECK_U64(*bytes_at(&result, text.address), 0xe8);
		CHECK_U64(field32(&result, text.address + 1), (uint32_t)(f - (text.address + 1U + 4U)));

		/* No PLT and no GOT in a static executable. */
		CHECK(find_section(&result, ".got", &got) == 0);
		CHECK(find_section(&result, ".plt", &got) == 0);
		release(&result);
	}
	free_object(objects[0]);
	free_object(objects[1]);
}

/*
 * R_X86_64_PLT32 against the symbol of a section, as the assembler writes a
 * call to a label of another section: the address of the section plus the
 * label's offset, less the field's place and 4.
 */
static void
test_plt32_against_section_symbol(void)
{
	struct linked result;
	struct section_view text;
	uint64_t g;

	/* g is the label of another executable section, eight bytes in. */
	link_text(&result, START_TEXT "\tcall g\n\tret\n\t.section .text.more,\"ax\",@progbits\n\t.zero 8\ng:\tret\n");
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	g = need_symbol(&result, "g");
	CHECK_U64(field32(&result, text.address + 1), (uint32_t)(g - (text.address + 1U + 4U)));
	release(&result);
}

/*
 * R_X86_64_64: S + A, eight bytes, with a positive and a negative addend.
 */
static void
test_abs64(void)
{
	struct linked result;
	struct section_view data;
	uint64_t x;

	/* Data that holds the address of a code label plus 3 and minus 2. */
	link_text(&result, START_TEXT "x:\tret\n\t.data\n\t.quad x+3\n\t.quad x-2\n");
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	data = need_section(&result, ".data");
	x = need_symbol(&result, "x");
	CHECK_U64(le(bytes_at(&result, data.address), 8), x + 3U);
	CHECK_U64(le(bytes_at(&result, data.address + 8), 8), x - 2U);
	release(&result);
}

/*
 * Links a one-relocation text so that the relocation's value S + A is value.
 *
 * The first relocation of the text's .text section is the one whose value is
 * set: S is the address of the section's symbol (a probe link finds it), so
 * the addend is value - S.  The relocation's type is changed to type.  The
 * status of the link is returned.
 */
static int
link_with_value(
	const char *text,
	uint32_t type,
	int64_t value,
	struct linked *result)
{
	struct linked probe;
	struct zc_obj *object;
	struct section_view code;

	/* Where .text is, from a link that works with the relocation as the assembler wrote it. */
	link_text(&probe, text);
	CHECK_I64(probe.status, 0);
	if (probe.bytes == NULL)
		return -1;
	code = need_section(&probe, ".text");
	release(&probe);

	/* The object again, with the relocation of the given type and an addend that makes S + A the value. */
	object = assemble(text);
	set_type(object, ".text", 0, type);
	set_addend(object, ".text", 0, value - (int64_t)code.address);
	link_objects(result, &object, 1, 0);
	free_object(object);

	/* The status. */
	return result->status;
}

/*
 * R_X86_64_32S: S + A must be in -2^31 .. 2^31 - 1 (sign-extended to 64 bits).
 *
 * The values are put at the edges: both ends are written as 32 bits, the
 * values just beyond are errors.
 */
static void
test_32s_range(void)
{
	static const char *const text = START_TEXT "\tmovq $x, %rax\n\tret\nx:\tnop\n";
	struct linked result;
	struct section_view code;
	uint64_t x;

	/* The code's own address is in range: the field holds x. */
	link_text(&result, text);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	code = need_section(&result, ".text");
	x = need_symbol(&result, "x");

	/* movq $imm32, %rax is 48 c7 c0 imm32: the field is at offset 3. */
	CHECK_U64(field32(&result, code.address + 3), (uint32_t)x);
	release(&result);

	/* The largest value that fits. */
	CHECK_I64(link_with_value(text, ZC_R_X86_64_32S, (TWO_31 - 1), &result), 0);
	if (result.bytes != NULL) {
		CHECK_U64(field32(&result, code.address + 3), 0x7fffffffU);
		release(&result);
	}

	/* The smallest value that fits. */
	CHECK_I64(link_with_value(text, ZC_R_X86_64_32S, (-TWO_31), &result), 0);
	if (result.bytes != NULL) {
		CHECK_U64(field32(&result, code.address + 3), 0x80000000U);
		release(&result);
	}

	/* One more than the largest, and one less than the smallest, do not fit: an error and no file. */
	CHECK_I64(link_with_value(text, ZC_R_X86_64_32S, TWO_31, &result), -1);
	CHECK(contains(result.message, "out of range"));
	CHECK(contains(result.message, "(.text+0x3)"));
	CHECK_I64(link_with_value(text, ZC_R_X86_64_32S, (-TWO_31 - 1), &result), -1);
	CHECK(contains(result.message, "out of range"));
}

/*
 * R_X86_64_32: S + A must be in 0 .. 2^32 - 1 (zero-extended).
 */
static void
test_32_range(void)
{
	static const char *const text = START_TEXT "\tmovl $x, %eax\n\tret\nx:\tnop\n";
	struct linked result;
	struct section_view code;
	uint64_t x;

	/* The code's own address is in range. */
	link_text(&result, text);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	code = need_section(&result, ".text");
	x = need_symbol(&result, "x");

	/* movl $imm32, %eax is b8 imm32: the field is at offset 1. */
	CHECK_U64(*bytes_at(&result, code.address), 0xb8);
	CHECK_U64(field32(&result, code.address + 1), (uint32_t)x);
	release(&result);

	/* The edges: 0 and 2^32 - 1 fit. */
	CHECK_I64(link_with_value(text, ZC_R_X86_64_32, 0, &result), 0);
	if (result.bytes != NULL) {
		CHECK_U64(field32(&result, code.address + 1), 0);
		release(&result);
	}
	CHECK_I64(link_with_value(text, ZC_R_X86_64_32, (TWO_32 - 1), &result), 0);
	if (result.bytes != NULL) {
		CHECK_U64(field32(&result, code.address + 1), 0xffffffffU);
		release(&result);
	}

	/* 2^32 and -1 do not: the value is zero-extended, not sign-extended. */
	CHECK_I64(link_with_value(text, ZC_R_X86_64_32, TWO_32, &result), -1);
	CHECK(contains(result.message, "out of range"));
	CHECK_I64(link_with_value(text, ZC_R_X86_64_32, -1, &result), -1);
	CHECK(contains(result.message, "out of range"));
}

/*
 * R_X86_64_GOTPCREL that cannot be relaxed: G + GOT + A - P.
 *
 * `addq gx@GOTPCREL(%rip), %rax` (48 03 05, field at 3) is not a load, and
 * `movl gx@GOTPCREL(%rip), %eax` (8b 05, field at 9) is the plain
 * R_X86_64_GOTPCREL kind that never relaxes: both stay and share one slot of
 * .got that holds gx's address.
 */
static void
test_gotpcrel_static_slot(void)
{
	struct linked result;
	struct section_view text;
	struct section_view got;
	uint64_t gx;
	uint64_t slot;

	/* gx is a global of the data; the two instructions are in the code. */
	link_text(&result, START_TEXT "\taddq gx@GOTPCREL(%rip), %rax\n\tmovl gx@GOTPCREL(%rip), %eax\n\t.data\n\t.globl gx\ngx:\t.quad 7\n");
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	got = need_section(&result, ".got");
	gx = need_symbol(&result, "gx");

	/* One slot of 8 bytes in a writable, allocated section; it holds the symbol's address. */
	CHECK_U64(got.size, 8);
	CHECK_U64(got.type, 1);
	CHECK_U64(got.flags, 3);
	slot = got.address;
	CHECK_U64(le(bytes_at(&result, slot), 8), gx);

	/* The instructions are as written; each field is the slot less the end of its instruction. */
	CHECK_U64(*bytes_at(&result, text.address), 0x48);
	CHECK_U64(*bytes_at(&result, text.address + 1), 0x03);
	CHECK_U64(field32(&result, text.address + 3), (uint32_t)(slot - (text.address + 3U + 4U)));
	CHECK_U64(*bytes_at(&result, text.address + 7), 0x8b);
	CHECK_U64(field32(&result, text.address + 9), (uint32_t)(slot - (text.address + 9U + 4U)));
	release(&result);
}

/*
 * R_X86_64_REX_GOTPCRELX of a load from a symbol of the output: the load
 * becomes a lea of the symbol (8b -> 8d) with field S + A - P and no slot.
 */
static void
test_rex_gotpcrelx_relax(void)
{
	static const unsigned char lea_first[3] = { 0x48, 0x8d, 0x05 };
	static const unsigned char lea_second[3] = { 0x48, 0x8d, 0x1d };
	struct linked result;
	struct section_view text;
	struct section_view got;
	uint64_t gx;
	uint64_t lx;

	/* A global and a local of the data, loaded through the GOT into rax and rbx. */
	link_text(&result, START_TEXT "\tmovq gx@GOTPCREL(%rip), %rax\n\tmovq lx@GOTPCREL(%rip), %rbx\n\t.data\n\t.globl gx\ngx:\t.quad 7\nlx:\t.quad 8\n");
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	gx = need_symbol(&result, "gx");
	lx = need_symbol(&result, "lx");

	/* lea with the same ModRM byte: rax is 05, rbx is 1d (reg field 3). */
	check_bytes(&result, text.address, lea_first, 3);
	CHECK_U64(field32(&result, text.address + 3), (uint32_t)(gx - (text.address + 3U + 4U)));
	check_bytes(&result, text.address + 7, lea_second, 3);
	CHECK_U64(field32(&result, text.address + 10), (uint32_t)(lx - (text.address + 10U + 4U)));

	/* No slot was made. */
	CHECK(find_section(&result, ".got", &got) == 0);
	release(&result);
}

/*
 * The option that keeps every GOT load: the same text as the relaxed one
 * keeps its mov and gets a slot.
 */
static void
test_gotpcrelx_no_relax_option(void)
{
	static const unsigned char mov[3] = { 0x48, 0x8b, 0x05 };
	struct zc_obj *object;
	struct linked result;
	struct section_view text;
	struct section_view got;
	uint64_t gx;

	/* The relaxable load, linked with no_relax. */
	object = assemble(START_TEXT "\tmovq gx@GOTPCREL(%rip), %rax\n\t.data\n\t.globl gx\ngx:\t.quad 7\n");
	link_objects(&result, &object, 1, 1);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	got = need_section(&result, ".got");
	gx = need_symbol(&result, "gx");

	/* The mov stays, the slot holds gx and the field reaches the slot. */
	check_bytes(&result, text.address, mov, 3);
	CHECK_U64(got.size, 8);
	CHECK_U64(le(bytes_at(&result, got.address), 8), gx);
	CHECK_U64(field32(&result, text.address + 3), (uint32_t)(got.address - (text.address + 3U + 4U)));
	release(&result);
}

/*
 * The cases in which a GOTPCRELX load is not relaxed even without the
 * option: an instruction that is not a mov, and a symbol with no
 * definition (an undefined weak symbol, whose slot holds 0).
 */
static void
test_gotpcrelx_not_relaxed(void)
{
	struct zc_obj *object;
	struct linked result;
	struct section_view text;
	struct section_view got;
	uint64_t gx;

	/* An addq that was given the relaxable kind: its opcode is 03, not 8b. */
	object = assemble(START_TEXT "\taddq gx@GOTPCREL(%rip), %rax\n\t.data\n\t.globl gx\ngx:\t.quad 7\n");
	set_type(object, ".text", 0, ZC_R_X86_64_REX_GOTPCRELX);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		gx = need_symbol(&result, "gx");
		CHECK_U64(*bytes_at(&result, text.address + 1), 0x03);
		CHECK_U64(got.size, 8);
		CHECK_U64(le(bytes_at(&result, got.address), 8), gx);
		release(&result);
	}

	/* A load of a weak symbol nothing defines: the slot holds 0, which is the symbol's value. */
	link_text(&result, START_TEXT "\t.weak w\n\tmovq w@GOTPCREL(%rip), %rax\n");
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		CHECK_U64(*bytes_at(&result, text.address + 1), 0x8b);
		CHECK_U64(got.size, 8);
		CHECK_U64(le(bytes_at(&result, got.address), 8), 0);
		CHECK_U64(field32(&result, text.address + 3), (uint32_t)(got.address - (text.address + 3U + 4U)));
		release(&result);
	}
}

/* A thread-local block of 8 bytes, aligned to 8, with the global y at offset 4. */
#define TDATA8 "\t.section .tdata,\"awT\",@progbits\n\t.p2align 3\n\t.long 0\n\t.globl y\ny:\t.long 5\n"

/*
 * Local-exec thread-local access (R_X86_64_TPOFF32): the offset of the symbol
 * from the thread pointer, which is below it in variant II.
 *
 * The block is placed so that it ends at the thread pointer, padded so its
 * start keeps its alignment: distance = memsz + ((-start - memsz) & (align -
 * 1)), and the offset of a symbol at byte k of the block is k - distance.
 * Start is a multiple of 8 here (the page-aligned writable part, then a
 * section aligned to 8), so (-start - memsz) & 7 is (-memsz) & 7.
 *   - 8 bytes of .tdata: padding 0, distance 8, y (k = 4): -4.
 *   - 12 bytes of .tdata: padding 4, distance 16, y (k = 4): -12.
 *   - 8 bytes of .tdata and 8 of .tbss: padding 0, distance 16, y: -12 and
 *     z (the start of .tbss, k = 8): -8.
 */
static void
test_tls_le(void)
{
	struct linked result;
	struct section_view text;
	struct section_view tdata;

	/* movq %fs:0, %rax is 9 bytes; leaq y@tpoff(%rax), %rax is 48 8d 80 d32, its field at 12. */
	link_text(&result, START_TEXT "\tmovq %fs:0, %rax\n\tleaq y@tpoff(%rax), %rax\n" TDATA8);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		text = need_section(&result, ".text");
		tdata = need_section(&result, ".tdata");
		CHECK_U64(tdata.address % 8, 0);
		CHECK_U64(field32(&result, text.address + 12), 0xfffffffcU);
		release(&result);
	}

	/* The same with 12 bytes of data, so the block is padded. */
	link_text(&result, START_TEXT "\tmovq %fs:0, %rax\n\tleaq y@tpoff(%rax), %rax\n"
		"\t.section .tdata,\"awT\",@progbits\n\t.p2align 3\n\t.long 0\n\t.globl y\ny:\t.long 5\n\t.long 6\n");
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		text = need_section(&result, ".text");
		tdata = need_section(&result, ".tdata");
		CHECK_U64(tdata.address % 8, 0);
		CHECK_U64(tdata.size, 12);
		CHECK_U64(field32(&result, text.address + 12), 0xfffffff4U);
		release(&result);
	}

	/* A symbol in .tbss, which follows the data in the block. */
	link_text(&result, START_TEXT "\tmovq %fs:0, %rax\n\tleaq y@tpoff(%rax), %rbx\n\tleaq z@tpoff(%rax), %rcx\n" TDATA8
		"\t.section .tbss,\"awT\",@nobits\n\t.globl z\nz:\t.zero 8\n");
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		text = need_section(&result, ".text");
		CHECK_U64(field32(&result, text.address + 12), 0xfffffff4U);
		CHECK_U64(field32(&result, text.address + 19), 0xfffffff8U);
		release(&result);
	}
}

/*
 * Initial-exec to local-exec of a load: movq y@gottpoff(%rip), %reg
 * (REX 8b ModRM) becomes movq $tpoff, %reg (REX' c7 ModRM', imm32).
 *
 * For %rcx the bytes 48 8b 0d become 48 c7 c1 (c7 /0, mod 11, r/m = 1).
 * For %r9 the prefix 4c (REX.W + REX.R, the register's high bit in the reg
 * field) becomes 49 (REX.W + REX.B, the same bit in the r/m field), and the
 * ModRM byte 0d (reg = 1) becomes c1: 49 c7 c1 is movq $imm, %r9.  The
 * offset of y is -4 (see test_tls_le).
 */
static void
test_tls_ie_to_le_mov(void)
{
	static const unsigned char expected[14] = {
		0x48, 0xc7, 0xc1, 0xfc, 0xff, 0xff, 0xff,
		0x49, 0xc7, 0xc1, 0xfc, 0xff, 0xff, 0xff
	};
	struct linked result;
	struct section_view text;
	struct section_view got;

	/* Two loads of the same variable into rcx and r9. */
	link_text(&result, START_TEXT "\tmovq y@gottpoff(%rip), %rcx\n\tmovq y@gottpoff(%rip), %r9\n" TDATA8);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	check_bytes(&result, text.address, expected, sizeof(expected));

	/* No slot: the offset is in the instruction. */
	CHECK(find_section(&result, ".got", &got) == 0);
	release(&result);
}

/*
 * Initial-exec to local-exec of an add: addq y@gottpoff(%rip), %rax
 * (48 03 05) becomes addq $tpoff, %rax (48 81 c0 imm32: 81 /0, mod 11, r/m 0).
 */
static void
test_tls_ie_to_le_add(void)
{
	static const unsigned char expected[7] = { 0x48, 0x81, 0xc0, 0xfc, 0xff, 0xff, 0xff };
	struct linked result;
	struct section_view text;

	/* The add form. */
	link_text(&result, START_TEXT "\taddq y@gottpoff(%rip), %rax\n" TDATA8);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	check_bytes(&result, text.address, expected, sizeof(expected));
	release(&result);
}

/*
 * An initial-exec access in a form that cannot be rewritten (a 32-bit
 * load): the access stays and a slot of .got holds the offset from the
 * thread pointer, a constant in a static executable.
 */
static void
test_tls_ie_slot_static(void)
{
	struct linked result;
	struct section_view text;
	struct section_view got;

	/* movl y@gottpoff(%rip), %eax is 8b 05 d32, the field at 2. */
	link_text(&result, START_TEXT "\tmovl y@gottpoff(%rip), %eax\n" TDATA8);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	got = need_section(&result, ".got");

	/* The slot holds -4 as a 64-bit number, and the field reaches it. */
	CHECK_U64(got.size, 8);
	CHECK_U64(le(bytes_at(&result, got.address), 8), (uint64_t)-4);
	CHECK_U64(*bytes_at(&result, text.address), 0x8b);
	CHECK_U64(field32(&result, text.address + 2), (uint32_t)(got.address - (text.address + 2U + 4U)));
	release(&result);
}

/*
 * General-dynamic to local-exec (psABI 10.3): the 16 bytes
 *   66 48 8d 3d d32       data16 leaq y@tlsgd(%rip), %rdi
 *   66 66 48 e8 d32       data16 data16 rex.W call __tls_get_addr@PLT
 * become
 *   64 48 8b 04 25 00000000   movq %fs:0, %rax
 *   48 8d 80 tpoff32          leaq tpoff(%rax), %rax
 * with tpoff = -4 (see test_tls_le).  The call's relocation is dropped, so
 * __tls_get_addr, which nothing defines, is not an undefined reference.
 */
static void
test_tls_gd_to_le(void)
{
	static const unsigned char expected[17] = {
		0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
		0x48, 0x8d, 0x80, 0xfc, 0xff, 0xff, 0xff,
		0xc3
	};
	struct linked result;
	struct section_view text;
	struct section_view got;

	/* The sequence the compiler writes, then a ret. */
	link_text(&result, START_TEXT "\t.byte 0x66\n\tleaq y@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n\tret\n" TDATA8);
	CHECK_I64(result.status, 0);
	CHECK(!contains(result.message, "undefined"));
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	check_bytes(&result, text.address, expected, sizeof(expected));
	CHECK(find_section(&result, ".got", &got) == 0);
	release(&result);
}

/*
 * Local-dynamic to local-exec: the 12 bytes
 *   48 8d 3d d32   leaq y@tlsld(%rip), %rdi
 *   e8 d32         call __tls_get_addr@PLT
 * become 66 66 66 64 48 8b 04 25 00000000 (three data16 prefixes and the
 * load of the thread pointer), and the following leaq y@dtpoff(%rax), %rcx
 * (48 8d 88 d32, R_X86_64_DTPOFF32) gets the offset from the thread pointer,
 * -4.
 */
static void
test_tls_ld_to_le(void)
{
	static const unsigned char expected[19] = {
		0x66, 0x66, 0x66, 0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
		0x48, 0x8d, 0x88, 0xfc, 0xff, 0xff, 0xff
	};
	struct linked result;
	struct section_view text;

	/* One local-dynamic sequence and one use of the module's block. */
	link_text(&result, START_TEXT "\tleaq y@tlsld(%rip), %rdi\n\tcall __tls_get_addr@PLT\n\tleaq y@dtpoff(%rax), %rcx\n" TDATA8);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	check_bytes(&result, text.address, expected, sizeof(expected));
	release(&result);
}

/* Links a text whose general-dynamic sequence is wrong and checks that the link says so. */
static void
check_bad_gd(
	const char *text,
	const char *message)
{
	struct linked result;

	/* The link fails, the message says which sequence, and no file is made. */
	link_text(&result, text);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, message));
	CHECK(result.bytes == NULL);
}

/*
 * A general-dynamic sequence that is not the one the compiler writes: a
 * wrong prefix byte, a call to another function, no room for the whole
 * sequence, and an addend that is not -4 (the sequence's own 4).
 */
static void
test_bad_gd_sequence(void)
{
	struct zc_obj *object;
	struct linked result;

	/* A first byte of 67 instead of 66. */
	check_bad_gd(START_TEXT "\t.byte 0x67\n\tleaq y@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n" TDATA8, "unrecognized TLS GD sequence");

	/* A rex prefix that is not REX.W before the call. */
	check_bad_gd(START_TEXT "\t.byte 0x66\n\tleaq y@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x40\n\tcall __tls_get_addr@PLT\n" TDATA8, "unrecognized TLS GD sequence");

	/* The call goes to another function. */
	check_bad_gd(START_TEXT "\t.byte 0x66\n\tleaq y@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall other@PLT\n" TDATA8, "is not to __tls_get_addr");

	/* The sequence ends the section too early: the call is missing. */
	check_bad_gd(START_TEXT "\t.byte 0x66\n\tleaq y@tlsgd(%rip), %rdi\n" TDATA8, "does not fit");

	/* The local-dynamic form with a wrong lea. */
	check_bad_gd(START_TEXT "\tleaq y@tlsld(%rip), %rsi\n\tcall __tls_get_addr@PLT\n" TDATA8, "unrecognized TLS LD sequence");

	/* An addend other than -4 in a rewritten sequence. */
	object = assemble(START_TEXT "\t.byte 0x66\n\tleaq y@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n" TDATA8);
	set_addend(object, ".text", 0, 0);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "unexpected addend in TLS sequence"));
}

/*
 * A relocation number the linker does not accept: it is an error that names
 * the relocation, in the file and the place.
 */
static void
test_unsupported_reloc(void)
{
	static const struct {
		uint32_t type;
		const char *name;
	} cases[] = {
		{ ZC_R_X86_64_GOT32, "R_X86_64_GOT32" },
		{ ZC_R_X86_64_COPY, "R_X86_64_COPY" },
		{ ZC_R_X86_64_GLOB_DAT, "R_X86_64_GLOB_DAT" },
		{ ZC_R_X86_64_JUMP_SLOT, "R_X86_64_JUMP_SLOT" },
		{ ZC_R_X86_64_RELATIVE, "R_X86_64_RELATIVE" },
		{ ZC_R_X86_64_DTPMOD64, "R_X86_64_DTPMOD64" },
		{ ZC_R_X86_64_TPOFF64, "R_X86_64_TPOFF64" },
		{ ZC_R_X86_64_IRELATIVE, "R_X86_64_37" },
		{ 99, "R_X86_64_99" }
	};
	struct zc_obj *object;
	struct linked result;
	size_t index;

	/* Each case is a data word with a relocation of that number. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		object = assemble(START_TEXT "\tret\n\t.data\n\t.quad 0\n");
		add_reloc(object, ".data", 0, cases[index].type, "_start", 0);
		link_objects(&result, &object, 1, 0);
		free_object(object);
		CHECK_I64(result.status, -1);
		CHECK(contains(result.message, "unsupported relocation "));
		CHECK(contains(result.message, cases[index].name));
		CHECK(contains(result.message, "a.o(.data+0x0)"));
	}

	/* R_X86_64_NONE is accepted and does nothing. */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.quad 0x1122\n");
	add_reloc(object, ".data", 0, ZC_R_X86_64_NONE, "_start", 5);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		CHECK_U64(le(bytes_at(&result, need_section(&result, ".data").address), 8), 0x1122);
		release(&result);
	}

	/* The two kinds for TLS descriptors, which no compiler of the tree makes. */
	object = assemble(START_TEXT "\tret\n" TDATA8);
	add_reloc(object, ".text", 0, ZC_R_X86_64_GOTPC32_TLSDESC, "y", -4);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "TLS descriptors are not supported"));
}

/*
 * A weak symbol that nothing defines is 0: S = 0, so a PC-relative field
 * holds A - P, which is in range while P is a small address; an absolute
 * word holds A.
 */
static void
test_undefined_weak_pc32(void)
{
	struct linked result;
	struct section_view text;
	struct section_view data;

	/* leaq w(%rip) (field at 3, A = -4), call w (field at 8, A = -4) and an absolute word. */
	link_text(&result, START_TEXT "\t.weak w\n\tleaq w(%rip), %rax\n\tcall w\n\t.data\n\t.quad w+5\n");
	CHECK_I64(result.status, 0);
	CHECK(!contains(result.message, "undefined"));
	if (result.bytes == NULL)
		return;
	text = need_section(&result, ".text");
	data = need_section(&result, ".data");
	CHECK_U64(field32(&result, text.address + 3), (uint32_t)(0U - (text.address + 3U + 4U)));
	CHECK_U64(field32(&result, text.address + 8), (uint32_t)(0U - (text.address + 8U + 4U)));
	CHECK_U64(le(bytes_at(&result, data.address), 8), 5);
	release(&result);
}

/*
 * A strong reference to a name nothing defines is an error of the link, and
 * a name that is only listed (no relocation uses it) is not.
 */
static void
test_undefined_reference(void)
{
	struct zc_obj *object;
	struct linked result;

	/* A call to foo: one error, the file named, no output. */
	link_text(&result, START_TEXT "\tcall foo\n");
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "undefined reference to `foo'"));
	CHECK(contains(result.message, "a.o"));
	CHECK(result.bytes == NULL);

	/* An undefined symbol in the symbol table that no relocation uses. */
	object = assemble(START_TEXT "\tret\n");
	add_reloc(object, ".text", 0, ZC_R_X86_64_NONE, "listed_only", 0);
	zc_obj_add_symbol(object, "alone", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	release(&result);
}

/* Adds an absolute symbol with a value to an object; the symbol's index. */
static uint32_t
add_absolute(
	struct zc_obj *object,
	const char *name,
	uint64_t value)
{
	uint32_t index;

	/* A global symbol of the absolute section. */
	index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, value, 0);

	/* The symbol's index. */
	return index;
}

/*
 * The 16-bit, 8-bit and place-relative 16-, 8- and 64-bit kinds.
 *
 * The data holds the places.  R_X86_64_16 and R_X86_64_8 are zero-extended
 * checks of S + A (0 .. 65535 and 0 .. 255); the PC kinds are signed checks
 * of S + A - P (-32768 .. 32767, -128 .. 127); PC64 has none.
 */
static void
test_small_kinds(void)
{
	struct zc_obj *object;
	struct linked result;
	struct section_view data;
	uint64_t near_address;
	uint64_t far_address;

	/* Places in the data: a 16-bit word at 0, a byte at 2, near is at 8, then PC places at 4, 5 and 16, and a 64-bit place in the code. */
	object = assemble(START_TEXT "\t.zero 8\nfar:\tret\n\t.data\n\t.zero 8\n\t.globl near\nnear:\t.zero 16\n");
	add_absolute(object, "abs1", 0x1234);
	add_absolute(object, "abs2", 0x7f);
	add_reloc(object, ".data", 0, ZC_R_X86_64_16, "abs1", 0);
	add_reloc(object, ".data", 2, ZC_R_X86_64_8, "abs2", 0);
	add_reloc(object, ".data", 4, ZC_R_X86_64_PC8, "near", 0);
	add_reloc(object, ".data", 5, ZC_R_X86_64_PC8, "near", 0);
	add_reloc(object, ".data", 16, ZC_R_X86_64_PC16, "far", 0);
	add_reloc(object, ".text", 1, ZC_R_X86_64_PC64, "near", 3);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	data = need_section(&result, ".data");
	near_address = need_symbol(&result, "near");
	far_address = need_symbol(&result, "far");

	/* The words and bytes of the absolute kinds, little endian. */
	CHECK_U64(*bytes_at(&result, data.address), 0x34);
	CHECK_U64(*bytes_at(&result, data.address + 1), 0x12);
	CHECK_U64(*bytes_at(&result, data.address + 2), 0x7f);

	/* near is 8 bytes into the data: the byte at 4 is 4 away, the byte at 5 is 3 away. */
	CHECK_U64(near_address, data.address + 8);
	CHECK_U64(*bytes_at(&result, data.address + 4), 4);
	CHECK_U64(*bytes_at(&result, data.address + 5), 3);

	/* The code is below the data by about a page: the 16-bit distance is negative and fits. */
	CHECK_U64(le(bytes_at(&result, data.address + 16), 2), (uint16_t)(far_address - (data.address + 16U)));

	/* The 64-bit place-relative word, with an addend of 3, at .text+1. */
	CHECK_U64(le(bytes_at(&result, need_section(&result, ".text").address + 1), 8), near_address + 3U - (need_section(&result, ".text").address + 1U));
	release(&result);
}

/* Links a data word with one relocation of the given kind against the absolute symbol value (made in the object) and an addend; the status. */
static int
link_small(
	uint32_t type,
	uint64_t value,
	int64_t addend,
	struct linked *result)
{
	struct zc_obj *object;

	/* A word of data to be relocated. */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.zero 8\n");
	add_absolute(object, "value", value);
	add_reloc(object, ".data", 0, type, "value", addend);
	link_objects(result, &object, 1, 0);
	free_object(object);

	/* The status. */
	return result->status;
}

/*
 * The edges of the small kinds: 65535 and 256 are the first values that
 * do not fit R_X86_64_16 and R_X86_64_8, and a negative sum never fits an
 * unsigned kind.
 */
static void
test_small_kind_ranges(void)
{
	struct linked result;

	/* The 16-bit kind: 65535 fits, 65536 does not, -1 does not. */
	CHECK_I64(link_small(ZC_R_X86_64_16, 0xffff, 0, &result), 0);
	release(&result);
	CHECK_I64(link_small(ZC_R_X86_64_16, 0x10000, 0, &result), -1);
	CHECK(contains(result.message, "out of range"));
	CHECK_I64(link_small(ZC_R_X86_64_16, 0x10, -17, &result), -1);

	/* The 8-bit kind. */
	CHECK_I64(link_small(ZC_R_X86_64_8, 0xff, 0, &result), 0);
	release(&result);
	CHECK_I64(link_small(ZC_R_X86_64_8, 0x100, 0, &result), -1);
	CHECK(contains(result.message, "out of range"));
}

/*
 * The signed 8-bit place-relative kind at its edges: the byte at .data+0
 * with near at .data+8 is a distance of 8 plus the addend.
 */
static void
test_pc8_range(void)
{
	struct zc_obj *object;
	struct linked result;
	struct section_view data;
	int64_t addends[4];
	int expected_ok[4];
	size_t index;

	/* 127 and -128 fit, 128 and -129 do not. */
	addends[0] = 127 - 8;
	addends[1] = 128 - 8;
	addends[2] = -128 - 8;
	addends[3] = -129 - 8;
	expected_ok[0] = 1;
	expected_ok[1] = 0;
	expected_ok[2] = 1;
	expected_ok[3] = 0;
	for (index = 0; index < 4; index++) {
		object = assemble(START_TEXT "\tret\n\t.data\n\t.zero 8\n\t.globl near\nnear:\t.zero 8\n");
		add_reloc(object, ".data", 0, ZC_R_X86_64_PC8, "near", addends[index]);
		link_objects(&result, &object, 1, 0);
		free_object(object);
		if (expected_ok[index] != 0) {
			CHECK_I64(result.status, 0);
			if (result.bytes != NULL) {
				data = need_section(&result, ".data");
				if (index == 0)
					CHECK_U64(*bytes_at(&result, data.address), 0x7f);
				else
					CHECK_U64(*bytes_at(&result, data.address), 0x80);
				release(&result);
			}
		} else {
			CHECK_I64(result.status, -1);
			CHECK(contains(result.message, "out of range"));
		}
	}
}

/*
 * R_X86_64_GOTOFF64 (S + A - GOT) and R_X86_64_GOTPC32 (GOT + A - P): either
 * one makes the GOT exist, empty if nothing else needs a slot, and
 * _GLOBAL_OFFSET_TABLE_ is its start.
 */
static void
test_got_relative(void)
{
	struct zc_obj *object;
	struct linked result;
	struct section_view data;
	struct section_view got;
	uint64_t gx;

	/* A word of GOTOFF64 against gx with an addend of 3, and a GOTPC32 word at +8 against the table's own symbol. */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.globl gx\ngx:\t.zero 16\n");
	add_reloc(object, ".data", 0, ZC_R_X86_64_GOTOFF64, "gx", 3);
	add_reloc(object, ".data", 8, ZC_R_X86_64_GOTPC32, "_GLOBAL_OFFSET_TABLE_", 2);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;
	data = need_section(&result, ".data");
	got = need_section(&result, ".got");
	gx = need_symbol(&result, "gx");
	CHECK_U64(got.size, 0);
	CHECK_U64(need_symbol(&result, "_GLOBAL_OFFSET_TABLE_"), got.address);

	/* S + A - GOT, in 64 bits, and GOT + A - P in 32. */
	CHECK_U64(le(bytes_at(&result, data.address), 8), gx + 3U - got.address);
	CHECK_U64(field32(&result, data.address + 8), (uint32_t)(got.address + 2U - (data.address + 8U)));
	release(&result);
}

/*
 * Thread-local relocation rules: an offset of a thread-local symbol in a
 * 32-bit or 64-bit word (R_X86_64_DTPOFF32 and 64 in an executable are the
 * offset from the thread pointer), and the symbols and relocations that do
 * not belong together.
 */
static void
test_tls_kinds(void)
{
	struct zc_obj *object;
	struct linked result;
	struct section_view data;

	/* DTPOFF64 and DTPOFF32 of y in data: -4 (see test_tls_le), with an addend. */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.zero 16\n" TDATA8);
	add_reloc(object, ".data", 0, ZC_R_X86_64_DTPOFF64, "y", 0);
	add_reloc(object, ".data", 8, ZC_R_X86_64_DTPOFF32, "y", 2);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		data = need_section(&result, ".data");
		CHECK_U64(le(bytes_at(&result, data.address), 8), (uint64_t)-4);
		CHECK_U64(field32(&result, data.address + 8), (uint32_t)-2);
		release(&result);
	}

	/* An ordinary relocation against a thread-local symbol is an error. */
	link_text(&result, START_TEXT "\tret\n\t.data\n\t.quad y\n" TDATA8);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "thread-local symbol `y'"));
	CHECK(contains(result.message, "R_X86_64_64"));

	/* A thread-local model against a symbol that is not thread-local is an error. */
	link_text(&result, START_TEXT "\tmovq gx@gottpoff(%rip), %rax\n\t.data\n\t.globl gx\ngx:\t.quad 1\n");
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "not thread-local"));
	CHECK(contains(result.message, "R_X86_64_GOTTPOFF"));

	/* A thread-local model with no symbol at all. */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.quad 0\n");
	zc_obj_add_reloc(object, zc_obj_find_section(object, ".data"), 0, ZC_R_X86_64_TPOFF32, 0, 0);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "needs a symbol"));
}

/*
 * The linker's stages run by hand, for the tests that look inside the
 * context: the diagnostics captured, the options and the context.  It must
 * not move after session_start.
 */
struct session {
	struct zc_diag diag;
	FILE *log;
	struct lk_options options;
	struct lk_ctx ctx;
	int started;
	int last_status;			/* what the stage that failed returned, or 0 */
	int skip_undefined_check;		/* leave out the check for undefined names (a test of a dynamic symbol in an executable) */
	void (*after_scan)(struct session *);	/* called after the scan, before the GOT is sized, or NULL */
};

/* How far session_run goes. */
enum stop {
	STOP_SCAN,
	STOP_IMAGE,
	STOP_APPLY
};

/* Starts a session for a kind of output; a shared object has no entry. */
static void
session_start(
	struct session *session,
	enum lk_output_kind kind)
{
	/* The diagnostics go to a temporary file so a test can read what was said. */
	session->log = open_log(&session->diag);

	/* The defaults of the kind, with the output nowhere. */
	lk_options_init(&session->options, &zc_target_x86_64);
	session->options.kind = kind;
	session->options.output = "/dev/null";
	if (kind == LK_OUTPUT_SHARED)
		session->options.entry = NULL;
	session->started = 0;
	session->last_status = 0;
	session->skip_undefined_check = 0;
	session->after_scan = NULL;
}

/* Frees the session. */
static void
session_stop(
	struct session *session)
{
	/* The context first, if it was begun; the objects belong to the test. */
	if (session->started != 0)
		lk_ctx_free(&session->ctx);
	fclose(session->log);
}

/* Runs the stages of lk_link up to the one asked for, without the sections a dynamic output builds itself; -1 after the first stage that reported an error (what that stage returned is in last_status). */
static int
session_run(
	struct session *session,
	struct zc_obj **objects,
	size_t count,
	enum stop stop)
{
	struct lk_input inputs[8];
	size_t index;
	int status;

	/* One in-memory input for each object. */
	CHECK(count <= 8);
	memset(inputs, 0, sizeof(inputs));
	for (index = 0; index < count; index++) {
		inputs[index].object = objects[index];
		inputs[index].name = "a.o";
	}
	if (count > 1)
		inputs[1].name = "b.o";

	/* Starts the link and reads the inputs. */
	status = lk_ctx_init(&session->ctx, &session->options, &session->diag);
	session->started = 1;
	if (status != 0) {
		session->last_status = status;
		return -1;
	}
	status = lk_load_inputs(&session->ctx, inputs, count);
	if (status != 0) {
		session->last_status = status;
		return -1;
	}
	status = lk_resolve_archives(&session->ctx);
	if (status != 0) {
		session->last_status = status;
		return -1;
	}
	status = lk_symbols_finish(&session->ctx);
	if (status != 0) {
		session->last_status = status;
		return -1;
	}

	/* Sections and the scan. */
	status = lk_assign_sections(&session->ctx);
	if (status != 0) {
		session->last_status = status;
		return -1;
	}
	status = lk_scan_relocations(&session->ctx);
	if (status != 0) {
		session->last_status = status;
		return -1;
	}
	if (session->skip_undefined_check == 0) {
		status = lk_symbols_check_undefined(&session->ctx);
		if (status != 0) {
			session->last_status = status;
			return -1;
		}
	}
	if (session->after_scan != NULL)
		session->after_scan(session);
	if (stop == STOP_SCAN)
		return 0;

	/* The GOT and PLT sizes, the layout and the image. */
	lk_got_prepare(&session->ctx);
	status = lk_layout(&session->ctx);
	if (status != 0) {
		session->last_status = status;
		return -1;
	}
	status = lk_image_prepare(&session->ctx);
	if (status != 0) {
		session->last_status = status;
		return -1;
	}
	if (stop == STOP_IMAGE)
		return 0;

	/* The relocations. */
	status = lk_apply_relocations(&session->ctx);
	if (status != 0) {
		session->last_status = status;
		return -1;
	}
	if (session->options.kind == LK_OUTPUT_EXEC)
		lk_got_fill_static(&session->ctx);

	/* Succeeded. */
	return 0;
}

/* Runs the stages and checks that none reported an error, showing the message of the one that did. */
static void
must_run(
	struct session *session,
	struct zc_obj **objects,
	size_t count,
	enum stop stop)
{
	char message[TEXT_MAX];
	int status;

	/* The stages. */
	status = session_run(session, objects, count, stop);
	if (status != 0) {
		read_log(session->log, message, sizeof(message));
		fprintf(stderr, "the stages failed: %s\n", message);
	}
	CHECK_I64(status, 0);
}

/* Reads what the session has reported so far into text. */
static void
session_message(
	struct session *session,
	char *text,
	size_t size)
{
	/* The log's content. */
	read_log(session->log, text, size);
}

/* Finds an output section of the context by name, or NULL. */
static struct lk_output_section *
output_named(
	struct session *session,
	const char *name)
{
	struct lk_output_section *output;
	size_t index;

	/* Looks at each output section. */
	for (index = 0; index < session->ctx.outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&session->ctx.outputs, index);
		if (strcmp(output->name, name) == 0)
			return output;
	}

	/* No such section. */
	return NULL;
}

/* Reads the 32-bit field at an address of the context's image. */
static uint32_t
image32(
	struct session *session,
	uint64_t address)
{
	/* The image's bytes at the address. */
	return (uint32_t)le(lk_image_at(&session->ctx, address), 4);
}

/* Reads the 64-bit word at an address of the context's image. */
static uint64_t
image64(
	struct session *session,
	uint64_t address)
{
	/* The image's bytes at the address. */
	return le(lk_image_at(&session->ctx, address), 8);
}

/* Returns the n-th dynamic relocation the apply pass made. */
static const struct lk_dyn_reloc *
dyn_reloc(
	struct session *session,
	size_t index)
{
	/* The table is in the order the sites were visited. */
	CHECK(index < session->ctx.dyn_relocs.count);
	return zc_vec_at(&session->ctx.dyn_relocs, index);
}

/* Returns the address of a global symbol after layout. */
static uint64_t
global_address(
	struct session *session,
	const char *name)
{
	const struct lk_symbol *symbol;

	/* The linker's own table of names. */
	symbol = lk_symbol_lookup(&session->ctx, name);
	CHECK(symbol != NULL);
	if (symbol == NULL)
		return 0;

	/* The address layout gave it. */
	return lk_symbol_address(&session->ctx, symbol);
}

/*
 * Absolute data relocations of a shared object and of a PIE.
 *
 * In a shared object a default-visibility global may be replaced by another
 * module, so a pointer to it is a run-time relocation against the symbol (R_X86_64_64,
 * addend A, the word holds 0), and so is a pointer to a name nothing here
 * defines.  In a PIE the definition is its own: the loader adds the base,
 * R_X86_64_RELATIVE with the addend S + A, and the word already holds S + A.
 */
static void
test_pic_abs64(void)
{
	struct zc_obj *object;
	struct session session;
	const struct lk_dyn_reloc *reloc;
	uint64_t place;
	uint64_t f;

	/* A shared object: a pointer to f plus 3, and a pointer to ext. */
	object = assemble("\t.text\n\t.globl f\nf:\tret\n\t.data\n\t.p2align 3\n\t.globl p\np:\t.quad f+3\n\t.quad ext\n");
	session_start(&session, LK_OUTPUT_SHARED);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		place = global_address(&session, "p");
		CHECK_U64(session.ctx.dyn_relocs.count, 2);
		reloc = dyn_reloc(&session, 0);
		CHECK_U64(reloc->address, place);
		CHECK_U64(reloc->type, ZC_R_X86_64_64);
		CHECK_STR(reloc->symbol->name, "f");
		CHECK_I64(reloc->addend, 3);
		reloc = dyn_reloc(&session, 1);
		CHECK_U64(reloc->address, place + 8);
		CHECK_U64(reloc->type, ZC_R_X86_64_64);
		CHECK_STR(reloc->symbol->name, "ext");
		CHECK_I64(reloc->addend, 0);

		/* The words start as 0, for the loader to fill. */
		CHECK_U64(image64(&session, place), 0);
		CHECK_U64(image64(&session, place + 8), 0);
		CHECK_U64(session.ctx.dyn_reserved, 2);
	}
	session_stop(&session);
	free_object(object);

	/* A PIE: both words are the executable's own, with the base 0. */
	object = assemble("\t.text\n\t.globl _start\n_start:\tret\n\t.data\n\t.p2align 3\n\t.globl p\np:\t.quad _start+3\n");
	session_start(&session, LK_OUTPUT_PIE);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		place = global_address(&session, "p");
		f = global_address(&session, "_start");
		CHECK_U64(session.ctx.dyn_relocs.count, 1);
		reloc = dyn_reloc(&session, 0);
		CHECK_U64(reloc->address, place);
		CHECK_U64(reloc->type, ZC_R_X86_64_RELATIVE);
		CHECK(reloc->symbol == NULL);
		CHECK_U64(reloc->addend, f + 3U);
		CHECK_U64(image64(&session, place), f + 3U);
	}
	session_stop(&session);
	free_object(object);
}

/* Runs a text through the stages of a kind of output up to the apply and reports the message of the first error ("" when none). */
static int
pic_error(
	enum lk_output_kind kind,
	const char *text,
	char *message,
	size_t size)
{
	struct zc_obj *object;
	struct session session;
	int status;

	/* The stages. */
	object = assemble(text);
	session_start(&session, kind);
	status = session_run(&session, &object, 1, STOP_APPLY);
	session_message(&session, message, size);
	session_stop(&session);
	free_object(object);

	/* The status. */
	return status;
}

/*
 * What a position-independent output refuses: the 32-bit absolute kinds
 * (R_X86_64_32 and 32S cannot hold an address that moves), an absolute
 * pointer in a read-only section (it would need a relocation in the text),
 * the address of a run-time symbol taken place-relative (no copy
 * relocation), and local-exec thread-local access in a shared object.
 */
static void
test_pic_refusals(void)
{
	char message[TEXT_MAX];

	/* An absolute 32-bit immediate. */
	CHECK_I64(pic_error(LK_OUTPUT_PIE, "\t.text\n\t.globl _start\n_start:\tmovl $_start, %eax\n", message, sizeof(message)), -1);
	CHECK(contains(message, "R_X86_64_32 cannot be used in a position-independent output; recompile with -fPIC"));
	CHECK_I64(pic_error(LK_OUTPUT_SHARED, "\t.text\n\tmovq $f, %rax\nf:\tret\n", message, sizeof(message)), -1);
	CHECK(contains(message, "R_X86_64_32S cannot be used in a position-independent output"));

	/* A pointer in a read-only section. */
	CHECK_I64(pic_error(LK_OUTPUT_PIE, "\t.text\n\t.globl _start\n_start:\tret\n\t.section .rodata\n\t.quad _start\n", message, sizeof(message)), -1);
	CHECK(contains(message, "would need a text relocation"));

	/* The address of a name found at run time, place-relative and not as a call. */
	CHECK_I64(pic_error(LK_OUTPUT_SHARED, "\t.text\n\tleaq ext(%rip), %rax\n", message, sizeof(message)), -1);
	CHECK(contains(message, "R_X86_64_PC32 against the shared symbol `ext'; recompile with -fPIC"));

	/* A fixed offset from the thread pointer in a shared object. */
	CHECK_I64(pic_error(LK_OUTPUT_SHARED, "\t.text\n\tmovq %fs:0, %rax\n\tleaq y@tpoff(%rax), %rax\n" TDATA8, message, sizeof(message)), -1);
	CHECK(contains(message, "local-exec TLS in a shared object"));
}

/*
 * Calls through the PLT in a shared object: a call to a name found at run
 * time, and a call to a default-visibility definition (which another
 * module may replace), each get an entry of .plt and a slot of .got; the
 * field is the entry less the end of the call.  A second call shares the
 * entry.  The call with the plain PC32 kind goes the same way.
 */
static void
test_pic_plt(void)
{
	struct zc_obj *object;
	struct session session;
	struct lk_output_section *plt;
	struct lk_output_section *got;
	const struct lk_got_entry *entry;

	/* Two calls to ext (one with the PC32 kind), one to f which the shared object defines. */
	object = assemble("\t.text\n\t.globl f\n\t.type f, @function\nf:\tcall ext\n\tcall ext\n\tcall f\n\tret\n");
	set_type(object, ".text", 2, ZC_R_X86_64_PC32);
	session_start(&session, LK_OUTPUT_SHARED);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		plt = output_named(&session, ".plt");
		got = output_named(&session, ".got");
		CHECK(plt != NULL && got != NULL);
		if (plt != NULL && got != NULL) {
			/* Two entries of 16 bytes and two slots, in the order the names were first called. */
			CHECK_U64(plt->size, 32);
			CHECK_U64(got->size, 16);
			CHECK_U64(plt->flags, 6);
			CHECK_U64(plt->align, 16);
			CHECK_U64(session.ctx.plt.count, 2);
			entry = zc_vec_at(&session.ctx.got, 0);
			CHECK_U64(entry->kind, LK_GOT_PLT);
			CHECK_STR(entry->symbol->name, "ext");

			/* f is at the start of the code: the calls are at f+0, f+5 and f+10, fields at +1, +6, +11. */
			CHECK_U64(image32(&session, global_address(&session, "f") + 1), (uint32_t)(plt->address - (global_address(&session, "f") + 1U + 4U)));
			CHECK_U64(image32(&session, global_address(&session, "f") + 6), (uint32_t)(plt->address - (global_address(&session, "f") + 6U + 4U)));
			CHECK_U64(image32(&session, global_address(&session, "f") + 11), (uint32_t)(plt->address + 16U - (global_address(&session, "f") + 11U + 4U)));
		}
	}
	session_stop(&session);
	free_object(object);
}

/*
 * GOT slots in a shared object and a PIE: a load of a name found at run
 * time keeps its mov and takes a slot; a load of a definition the output
 * binds is relaxed in a PIE and not for an absolute symbol (a lea would
 * give a value that moves with the base, which the symbol does not).
 */
static void
test_pic_got_slot(void)
{
	struct zc_obj *object;
	struct session session;
	struct lk_output_section *got;
	struct lk_output_section *text;
	uint32_t symbol_index;
	struct zc_obj_symbol *symbol;

	/* A shared object: the load of ext. */
	object = assemble("\t.text\n\tmovq ext@GOTPCREL(%rip), %rax\n");
	session_start(&session, LK_OUTPUT_SHARED);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		got = output_named(&session, ".got");
		text = output_named(&session, ".text");
		CHECK(got != NULL && text != NULL);
		if (got != NULL && text != NULL) {
			CHECK_U64(got->size, 8);
			CHECK_U64(image32(&session, text->address + 3), (uint32_t)(got->address - (text->address + 3U + 4U)));
			CHECK_U64(*lk_image_at(&session.ctx, text->address + 1), 0x8b);
		}
	}
	session_stop(&session);
	free_object(object);

	/* A PIE: the load of its own definition becomes a lea, and no slot is made. */
	object = assemble("\t.text\n\t.globl _start\n_start:\tmovq gx@GOTPCREL(%rip), %rax\n\t.data\n\t.globl gx\ngx:\t.quad 1\n");
	session_start(&session, LK_OUTPUT_PIE);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		text = output_named(&session, ".text");
		CHECK(text != NULL);
		CHECK(output_named(&session, ".got") == NULL);
		if (text != NULL) {
			CHECK_U64(*lk_image_at(&session.ctx, text->address + 1), 0x8d);
			CHECK_U64(image32(&session, text->address + 3), (uint32_t)(global_address(&session, "gx") - (text->address + 3U + 4U)));
		}
	}
	session_stop(&session);
	free_object(object);

	/* A PIE: the load of an absolute symbol keeps its mov and takes a slot. */
	object = assemble("\t.text\n\t.globl _start\n_start:\tmovq absolute@GOTPCREL(%rip), %rax\n");
	symbol_index = zc_obj_find_symbol(object, "absolute");
	CHECK(symbol_index != ZC_OBJ_NONE);
	symbol = zc_obj_symbol_at(object, symbol_index);
	symbol->section = ZC_OBJ_ABS;
	symbol->value = 0x1234;
	session_start(&session, LK_OUTPUT_PIE);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		text = output_named(&session, ".text");
		got = output_named(&session, ".got");
		CHECK(text != NULL && got != NULL);
		if (text != NULL && got != NULL) {
			CHECK_U64(got->size, 8);
			CHECK_U64(*lk_image_at(&session.ctx, text->address + 1), 0x8b);
		}
	}
	session_stop(&session);
	free_object(object);
}

/*
 * Thread-local models in a shared object keep their sequences and use the
 * slots the loader fills: a pair for general-dynamic (module, offset), the
 * module's own pair for local-dynamic (its dtpoff is the offset in the
 * block, here 4), one slot for initial-exec (which asks the loader to place
 * the block at start-up).
 */
static void
test_pic_tls_shared(void)
{
	static const unsigned char gd[8] = { 0x66, 0x48, 0x8d, 0x3d, 0x00, 0x00, 0x00, 0x00 };
	struct zc_obj *object;
	struct session session;
	struct lk_output_section *got;
	struct lk_output_section *text;
	struct lk_output_section *tdata;
	const struct lk_got_entry *entry;

	/* General-dynamic: the sequence stays, the lea reaches the pair at the start of .got; the call goes through the PLT slot after it. */
	object = assemble("\t.text\n\t.byte 0x66\n\tleaq y@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n" TDATA8);
	session_start(&session, LK_OUTPUT_SHARED);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		got = output_named(&session, ".got");
		text = output_named(&session, ".text");
		CHECK(got != NULL && text != NULL);
		if (got != NULL && text != NULL) {
			CHECK_U64(got->size, 24);
			entry = zc_vec_at(&session.ctx.got, 0);
			CHECK_U64(entry->kind, LK_GOT_TLS_MODULE);
			entry = zc_vec_at(&session.ctx.got, 1);
			CHECK_U64(entry->kind, LK_GOT_TLS_DTPOFF);
			entry = zc_vec_at(&session.ctx.got, 2);
			CHECK_U64(entry->kind, LK_GOT_PLT);
			CHECK_MEM(lk_image_at(&session.ctx, text->address), gd, 4);
			CHECK_U64(image32(&session, text->address + 4), (uint32_t)(got->address - (text->address + 4U + 4U)));
			CHECK_U64(image32(&session, text->address + 12), (uint32_t)(output_named(&session, ".plt")->address - (text->address + 12U + 4U)));
		}
	}
	session_stop(&session);
	free_object(object);

	/* Local-dynamic: one pair of the module's own, and the offset of y in the block (4) in the dtpoff. */
	object = assemble("\t.text\n\tleaq y@tlsld(%rip), %rdi\n\tcall __tls_get_addr@PLT\n\tleaq y@dtpoff(%rax), %rcx\n\t.hidden y\n" TDATA8);
	session_start(&session, LK_OUTPUT_SHARED);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		got = output_named(&session, ".got");
		text = output_named(&session, ".text");
		CHECK(got != NULL && text != NULL);
		if (got != NULL && text != NULL) {
			entry = zc_vec_at(&session.ctx.got, 0);
			CHECK_U64(entry->kind, LK_GOT_TLS_LD_MODULE);
			entry = zc_vec_at(&session.ctx.got, 1);
			CHECK_U64(entry->kind, LK_GOT_ZERO);
			CHECK_U64(image32(&session, text->address + 3), (uint32_t)(got->address - (text->address + 3U + 4U)));
			CHECK_U64(image32(&session, text->address + 15), 4);
		}
	}
	session_stop(&session);
	free_object(object);

	/* Initial-exec: a slot, and the flag that makes the loader keep the block static. */
	object = assemble("\t.text\n\tmovq y@gottpoff(%rip), %rax\n" TDATA8);
	session_start(&session, LK_OUTPUT_SHARED);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		got = output_named(&session, ".got");
		text = output_named(&session, ".text");
		tdata = output_named(&session, ".tdata");
		CHECK(got != NULL && text != NULL && tdata != NULL);
		if (got != NULL && text != NULL) {
			CHECK_U64(got->size, 8);
			entry = zc_vec_at(&session.ctx.got, 0);
			CHECK_U64(entry->kind, LK_GOT_TLS_TPOFF);
			CHECK_U64(image32(&session, text->address + 3), (uint32_t)(got->address - (text->address + 3U + 4U)));
			CHECK_U64(session.ctx.dt_flags & ZC_DF_STATIC_TLS, ZC_DF_STATIC_TLS);
		}
	}
	session_stop(&session);
	free_object(object);
}

/*
 * A PIE binds a thread-local variable of its own at a fixed offset like a
 * static executable: general-dynamic, local-dynamic and initial-exec are
 * rewritten to local-exec, and no slot is made.
 */
static void
test_pic_tls_pie(void)
{
	static const unsigned char expected[16] = {
		0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
		0x48, 0x8d, 0x80, 0xfc, 0xff, 0xff, 0xff
	};
	struct zc_obj *object;
	struct session session;
	struct lk_output_section *text;
	struct lk_output_section *tdata;

	/* The general-dynamic sequence of y, a variable of the PIE itself. */
	object = assemble("\t.text\n\t.globl _start\n_start:\t.byte 0x66\n\tleaq y@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n" TDATA8);
	session_start(&session, LK_OUTPUT_PIE);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.diag.error_count == 0) {
		text = output_named(&session, ".text");
		tdata = output_named(&session, ".tdata");
		CHECK(text != NULL && tdata != NULL);
		if (text != NULL && tdata != NULL) {
			CHECK_U64(tdata->address % 8, 0);
			CHECK_MEM(lk_image_at(&session.ctx, text->address), expected, sizeof(expected));
		}
		CHECK(output_named(&session, ".got") == NULL);
	}
	session_stop(&session);
	free_object(object);
}

/*
 * The two places that make a link need a symbol: a relocation with no
 * symbol (number 0) is relative to nothing, so an absolute word is the
 * addend and a place-relative one the addend less the place; a GOT or
 * thread-local kind needs a symbol and says so.
 */
static void
test_no_symbol(void)
{
	struct zc_obj *object;
	struct linked result;
	struct section_view data;
	struct section_view text;
	uint32_t section;

	/* An absolute word 0x1234 and a PC32 of -0x100 + the place. */
	object = assemble(START_TEXT "\tret\n\t.zero 4\n\t.data\n\t.quad 0\n");
	section = zc_obj_find_section(object, ".data");
	zc_obj_add_reloc(object, section, 0, ZC_R_X86_64_64, 0, 0x1234);
	section = zc_obj_find_section(object, ".text");
	zc_obj_add_reloc(object, section, 1, ZC_R_X86_64_PC32, 0, -0x100);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL) {
		data = need_section(&result, ".data");
		text = need_section(&result, ".text");
		CHECK_U64(le(bytes_at(&result, data.address), 8), 0x1234);
		CHECK_U64(field32(&result, text.address + 1), (uint32_t)(0U - 0x100U - (text.address + 1U)));
		release(&result);
	}

	/* A GOT kind with no symbol. */
	object = assemble(START_TEXT "\tret\n\t.zero 4\n");
	section = zc_obj_find_section(object, ".text");
	zc_obj_add_reloc(object, section, 1, ZC_R_X86_64_GOTPCREL, 0, -4);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_X86_64_GOTPCREL needs a symbol"));
}

/*
 * A relocation in the middle of nowhere: an offset past the end of its
 * section is an error that names the place; a field that starts inside the
 * section but does not end in it is one too.
 */
static void
test_reloc_outside_section(void)
{
	struct zc_obj *object;
	struct linked result;

	/* Offset 3 of a 4-byte section holds a 4-byte field: not all of it is inside. */
	object = assemble(START_TEXT "\tret\n\t.zero 3\n");
	add_reloc(object, ".text", 3, ZC_R_X86_64_PC32, "_start", 0);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "extends past the end of the section"));

	/* Offset 4 is outside. */
	object = assemble(START_TEXT "\tret\n\t.zero 3\n");
	add_reloc(object, ".text", 4, ZC_R_X86_64_PC32, "_start", 0);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "relocation offset is outside the section"));
	CHECK(contains(result.message, "a.o(.text+0x4)"));

	/* A relocation of a section nothing keeps is not looked at: a relocation of the debug section. */
	object = assemble(START_TEXT "\tret\n\t.section .debug_info,\"\",@progbits\n\t.zero 4\n");
	add_reloc(object, ".debug_info", 100, ZC_R_X86_64_64, "nothing_defines_this", 0);
	link_objects(&result, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	release(&result);
}

/*
 * A reference to a symbol of a section the output does not keep is an
 * error, whereas a reference to a section it keeps is fine.
 */
static void
test_discarded_target(void)
{
	struct linked result;

	/* The .eh_frame section is discarded, so a pointer to a label in it has no place. */
	link_text(&result, START_TEXT "\tret\n\t.section .eh_frame,\"a\",@progbits\nframe:\t.quad 0\n\t.data\n\t.quad frame\n");
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "reference to discarded section"));
	CHECK(contains(result.message, "a.o(.data+0x0)"));
}

/*
 * Builds the pieces a direct call of a relocation function needs: a section
 * of size bytes whose relocation (type) is at offset, with buffer as its
 * contents; the site's bytes point at the field.
 */
static void
fake_site(
	struct lk_reloc_site *site,
	struct lk_input_section *input,
	struct zc_obj_section *section,
	struct zc_obj_reloc *reloc,
	unsigned char *buffer,
	size_t size,
	uint64_t offset)
{
	/* The section is as big as the buffer says; nothing else of it is looked at. */
	memset(site, 0, sizeof(*site));
	memset(input, 0, sizeof(*input));
	memset(section, 0, sizeof(*section));
	memset(reloc, 0, sizeof(*reloc));
	section->size = size;
	input->section = section;
	reloc->offset = offset;
	site->section = input;
	site->reloc = reloc;
	site->bytes = buffer + offset;
}

/*
 * The byte forms and tests of the instruction rewrites, called directly
 * (this program includes the source of the x86_64 relocation part).
 *
 * Expected bytes are written from the instruction encodings: the PLT entry
 * is FF 25 rel32 (jmp *rel32(%rip), relative to the end of the 6 bytes)
 * and ten int3; the thread-pointer load is 64 48 8b 04 25 00000000; the
 * general-dynamic rewrite to initial-exec ends with 48 03 05 rel32
 * (addq rel32(%rip), %rax).
 */
static void
test_x64_helpers(void)
{
	static const unsigned char plt_forward[16] = {
		0xff, 0x25, 0xfa, 0x1f, 0x00, 0x00,
		0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc
	};
	static const unsigned char plt_backward[16] = {
		0xff, 0x25, 0xfa, 0xf7, 0xff, 0xff,
		0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc
	};
	static const unsigned char gd_to_ie[16] = {
		0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
		0x48, 0x03, 0x05, 0xf0, 0xff, 0xff, 0xff
	};
	static const unsigned char gd_to_le[16] = {
		0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
		0x48, 0x8d, 0x80, 0x78, 0x56, 0x34, 0x12
	};
	static const unsigned char ld_to_le[13] = {
		0x66, 0x66, 0x66, 0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
		0xaa
	};
	static const unsigned char ie_mov_low[7] = { 0x48, 0xc7, 0xc2, 0x00, 0x00, 0x00, 0x80 };
	static const unsigned char ie_add_high[7] = { 0x49, 0x81, 0xc3, 0xff, 0xff, 0xff, 0xff };
	unsigned char buffer[16];
	unsigned char field[7];

	/* The PLT entry, with a slot after and before the entry. */
	x64_lk_write_plt_entry(buffer, 0x1000, 0x3000);
	CHECK_MEM(buffer, plt_forward, 16);
	x64_lk_write_plt_entry(buffer, 0x1000, 0x800);
	CHECK_MEM(buffer, plt_backward, 16);

	/* The names of the relocations, and of one the table does not have. */
	CHECK_STR(x64_reloc_name(ZC_R_X86_64_NONE), "R_X86_64_NONE");
	CHECK_STR(x64_reloc_name(ZC_R_X86_64_PC32), "R_X86_64_PC32");
	CHECK_STR(x64_reloc_name(ZC_R_X86_64_REX_GOTPCRELX), "R_X86_64_REX_GOTPCRELX");
	CHECK_STR(x64_reloc_name(ZC_R_X86_64_TLSGD), "R_X86_64_TLSGD");
	CHECK_STR(x64_reloc_name(99), "R_X86_64_99");

	/* The three rewrites of sequences, with the bytes outside them left as they were. */
	memset(buffer, 0xaa, sizeof(buffer));
	x64_rewrite_gd_to_ie(buffer, -0x10);
	CHECK_MEM(buffer, gd_to_ie, 16);
	memset(buffer, 0xaa, sizeof(buffer));
	x64_rewrite_gd_to_le(buffer, 0x12345678);
	CHECK_MEM(buffer, gd_to_le, 16);
	memset(buffer, 0xaa, sizeof(buffer));
	x64_rewrite_ld_to_le(buffer);
	CHECK_MEM(buffer, ld_to_le, 13);

	/* The initial-exec rewrite with the highest registers: movq y@gottpoff(%rip), %rdx is 48 8b 15, an add into %r11 is 4c 03 1d. */
	field[0] = 0x48;
	field[1] = 0x8b;
	field[2] = 0x15;
	x64_rewrite_ie_to_le(field + 3, 0, (int32_t)0x80000000U);
	CHECK_MEM(field, ie_mov_low, 7);
	field[0] = 0x4c;
	field[1] = 0x03;
	field[2] = 0x1d;
	x64_rewrite_ie_to_le(field + 3, 1, -1);
	CHECK_MEM(field, ie_add_high, 7);
}

/*
 * The decisions on the bytes before a field, called directly: whether the
 * instruction before it is an initial-exec load or add the linker can turn
 * into an immediate form, and whether it is a call or a jump.
 */
static void
test_x64_instruction_forms(void)
{
	struct lk_reloc_site site;
	struct lk_input_section input;
	struct zc_obj_section section;
	struct zc_obj_reloc reloc;
	unsigned char buffer[16];
	int is_add;

	/* movq x@gottpoff(%rip), %rax: REX.W, 8b, ModRM 05. */
	memset(buffer, 0, sizeof(buffer));
	buffer[0] = 0x48;
	buffer[1] = 0x8b;
	buffer[2] = 0x05;
	fake_site(&site, &input, &section, &reloc, buffer, 7, 3);
	is_add = 7;
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 1);
	CHECK_I64(is_add, 0);

	/* The same with REX.W and REX.R (a register from r8 to r15). */
	buffer[0] = 0x4c;
	is_add = 7;
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 1);
	CHECK_I64(is_add, 0);

	/* An add: opcode 03, whatever the register. */
	buffer[1] = 0x03;
	buffer[2] = 0x0d;
	is_add = 7;
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 1);
	CHECK_I64(is_add, 1);

	/* A prefix with REX.X or without REX.W, a store, a base register or a displacement form are not the instructions the rewrite knows. */
	buffer[0] = 0x44;
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 0);
	buffer[0] = 0x49;
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 0);
	buffer[0] = 0x48;
	buffer[1] = 0x89;
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 0);
	buffer[1] = 0x8b;
	buffer[2] = 0x45;
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 0);
	buffer[2] = 0x85;
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 0);
	buffer[2] = 0x04;
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 0);

	/* Fewer than three bytes before the field, or no room for the field itself. */
	buffer[2] = 0x05;
	fake_site(&site, &input, &section, &reloc, buffer, 6, 2);
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 0);
	fake_site(&site, &input, &section, &reloc, buffer, 6, 3);
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 0);
	fake_site(&site, &input, &section, &reloc, buffer, 7, 3);
	CHECK_I64(x64_ie_rewritable(&site, &is_add), 1);

	/* Calls and jumps: e8 and e9 before a field with four bytes after it. */
	buffer[0] = 0xe8;
	fake_site(&site, &input, &section, &reloc, buffer, 5, 1);
	CHECK_I64(x64_is_call_opcode(&site), 1);
	buffer[0] = 0xe9;
	CHECK_I64(x64_is_call_opcode(&site), 1);
	buffer[0] = 0xea;
	CHECK_I64(x64_is_call_opcode(&site), 0);
	buffer[0] = 0xe7;
	CHECK_I64(x64_is_call_opcode(&site), 0);
	buffer[0] = 0xe8;
	fake_site(&site, &input, &section, &reloc, buffer, 4, 1);
	CHECK_I64(x64_is_call_opcode(&site), 0);
	fake_site(&site, &input, &section, &reloc, buffer, 5, 0);
	CHECK_I64(x64_is_call_opcode(&site), 0);

	/* The bounds of the bytes before and after a field, to the byte. */
	fake_site(&site, &input, &section, &reloc, buffer, 10, 4);
	CHECK_I64(x64_field_in_section(NULL, &site, 4, 6), 1);
	CHECK_I64(x64_field_in_section(NULL, &site, 5, 6), 0);
	CHECK_I64(x64_field_in_section(NULL, &site, 4, 7), 0);
	CHECK_I64(x64_field_in_section(NULL, &site, 0, 6), 1);
	CHECK_I64(x64_field_in_section(NULL, &site, 4, 0), 1);
	fake_site(&site, &input, &section, &reloc, buffer, 3, 4);
	CHECK_I64(x64_field_in_section(NULL, &site, 0, 0), 0);
}

/*
 * The services the relocation parts call, with a context that has read an
 * object: the GOT, PLT and TLS slots (made once, numbered in the order they
 * are asked for), the dynamic relocation table, the paired-relocation
 * helpers, the range checks and the error text.
 */
static void
test_reloc_services(void)
{
	struct zc_obj *object;
	struct session session;
	struct lk_symbol *a;
	struct lk_symbol *b;
	struct lk_file *file;
	struct lk_input_section *text;
	struct lk_reloc_site *site;
	const struct zc_obj_reloc *found;
	const struct lk_got_entry *entry;
	const struct lk_plt_entry *plt_entry;
	const struct lk_dyn_reloc *dyn;
	uint32_t index;
	char message[TEXT_MAX];
	unsigned long errors;

	/* An object with two globals, a call and a data pointer (relocations at .text+1 and .data+0), and a debug section with a relocation. */
	object = assemble("\t.text\n\t.globl a\n\t.globl b\na:\tcall b\n\tret\nb:\tret\n\t.data\n\t.quad a\n\t.section .debug_info,\"\",@progbits\n\t.zero 8\n");
	add_reloc(object, ".debug_info", 0, ZC_R_X86_64_64, "a", 0);
	object->elf_flags = 0x21;
	session_start(&session, LK_OUTPUT_EXEC);
	session.options.entry = "a";
	must_run(&session, &object, 1, STOP_SCAN);
	a = lk_symbol_lookup(&session.ctx, "a");
	b = lk_symbol_lookup(&session.ctx, "b");
	CHECK(a != NULL && b != NULL);
	if (a == NULL || b == NULL) {
		session_stop(&session);
		free_object(object);
		return;
	}

	/* The output kinds as the CPU parts ask. */
	CHECK_I64(lk_output_is_pic(&session.ctx), 0);
	CHECK_I64(lk_output_is_shared(&session.ctx), 0);
	session.options.kind = LK_OUTPUT_PIE;
	CHECK_I64(lk_output_is_pic(&session.ctx), 1);
	CHECK_I64(lk_output_is_shared(&session.ctx), 0);
	session.options.kind = LK_OUTPUT_SHARED;
	CHECK_I64(lk_output_is_pic(&session.ctx), 1);
	CHECK_I64(lk_output_is_shared(&session.ctx), 1);
	session.options.kind = LK_OUTPUT_EXEC;

	/* Names. */
	CHECK_STR(lk_symbol_name(a), "a");
	CHECK_STR(lk_symbol_name(NULL), "");

	/* No slot yet. */
	CHECK_U64(lk_symbol_got_index(a), LK_NONE);
	CHECK_U64(lk_symbol_plt_index(a), LK_NONE);
	CHECK_U64(lk_symbol_tls_gd_index(a), LK_NONE);
	CHECK_U64(lk_symbol_tls_ie_index(a), LK_NONE);
	CHECK_I64(lk_has_plt_entry(a), 0);
	CHECK_U64(session.ctx.got.count, 0);

	/* An address slot: made once, numbered from 0, and the table is marked as used. */
	CHECK_U64(lk_got_slot(&session.ctx, a), 0);
	CHECK_U64(lk_got_slot(&session.ctx, a), 0);
	CHECK_U64(lk_got_slot(&session.ctx, b), 1);
	CHECK_U64(lk_symbol_got_index(a), 0);
	CHECK_U64(lk_symbol_got_index(b), 1);
	CHECK_U64(session.ctx.got.count, 2);
	entry = zc_vec_at(&session.ctx.got, 1);
	CHECK_U64(entry->kind, LK_GOT_ADDRESS);
	CHECK(entry->symbol == b);
	CHECK_U64(a->needs & LK_NEED_GOT, LK_NEED_GOT);
	CHECK_I64(session.ctx.got_referenced, 1);

	/* A PLT entry has a slot of its own, after the ones made so far; both are made once. */
	CHECK_U64(lk_plt_entry(&session.ctx, a), 0);
	CHECK_U64(lk_plt_entry(&session.ctx, a), 0);
	CHECK_I64(lk_has_plt_entry(a), 1);
	CHECK_I64(lk_has_plt_entry(b), 0);
	CHECK_U64(lk_symbol_plt_index(a), 0);
	CHECK_U64(session.ctx.plt.count, 1);
	plt_entry = zc_vec_at(&session.ctx.plt, 0);
	CHECK(plt_entry->symbol == a);
	CHECK_U64(plt_entry->got_index, 2);
	entry = zc_vec_at(&session.ctx.got, 2);
	CHECK_U64(entry->kind, LK_GOT_PLT);
	CHECK(entry->symbol == a);
	CHECK_U64(a->needs & (LK_NEED_PLT | LK_NEED_DYNSYM), LK_NEED_PLT | LK_NEED_DYNSYM);

	/* A pair of slots for general-dynamic, an initial-exec slot, and the module's own pair. */
	CHECK_U64(lk_tls_gd_slots(&session.ctx, b), 3);
	CHECK_U64(lk_tls_gd_slots(&session.ctx, b), 3);
	CHECK_U64(lk_symbol_tls_gd_index(b), 3);
	entry = zc_vec_at(&session.ctx.got, 3);
	CHECK_U64(entry->kind, LK_GOT_TLS_MODULE);
	entry = zc_vec_at(&session.ctx.got, 4);
	CHECK_U64(entry->kind, LK_GOT_TLS_DTPOFF);
	CHECK(entry->symbol == b);
	CHECK_U64(b->needs & LK_NEED_TLS_GD, LK_NEED_TLS_GD);
	CHECK_U64(lk_tls_ie_slot(&session.ctx, a), 5);
	CHECK_U64(lk_tls_ie_slot(&session.ctx, a), 5);
	CHECK_U64(lk_symbol_tls_ie_index(a), 5);
	entry = zc_vec_at(&session.ctx.got, 5);
	CHECK_U64(entry->kind, LK_GOT_TLS_TPOFF);
	CHECK_U64(a->needs & LK_NEED_TLS_IE, LK_NEED_TLS_IE);
	CHECK_U64(session.ctx.tls_ld_index, LK_NONE);
	CHECK_U64(lk_tls_ld_slots(&session.ctx), 6);
	CHECK_U64(lk_tls_ld_slots(&session.ctx), 6);
	CHECK_U64(session.ctx.tls_ld_index, 6);
	entry = zc_vec_at(&session.ctx.got, 6);
	CHECK_U64(entry->kind, LK_GOT_TLS_LD_MODULE);
	CHECK(entry->symbol == NULL);
	entry = zc_vec_at(&session.ctx.got, 7);
	CHECK_U64(entry->kind, LK_GOT_ZERO);
	CHECK_U64(session.ctx.got.count, 8);

	/* The dynamic relocation table: the room is counted, a relocation is kept as given (a symbol must have been marked for the dynamic table: a was, by its PLT entry). */
	CHECK_U64(session.ctx.dyn_reserved, 0);
	lk_reserve_dynamic(&session.ctx, 3);
	lk_reserve_dynamic(&session.ctx, 4);
	CHECK_U64(session.ctx.dyn_reserved, 7);
	CHECK_I64(lk_emit_dynamic(&session.ctx, 0x1000, 8, NULL, -5), 0);
	CHECK_I64(lk_emit_dynamic(&session.ctx, 0x2000, 6, a, 9), 0);
	CHECK_U64(session.ctx.dyn_relocs.count, 2);
	dyn = zc_vec_at(&session.ctx.dyn_relocs, 0);
	CHECK_U64(dyn->address, 0x1000);
	CHECK_U64(dyn->type, 8);
	CHECK(dyn->symbol == NULL);
	CHECK_I64(dyn->addend, -5);
	dyn = zc_vec_at(&session.ctx.dyn_relocs, 1);
	CHECK_U64(dyn->address, 0x2000);
	CHECK_U64(dyn->type, 6);
	CHECK(dyn->symbol == a);
	CHECK_I64(dyn->addend, 9);

	/* The flag a shared object sets when its thread-local block is static. */
	CHECK_U64(session.ctx.dt_flags & ZC_DF_STATIC_TLS, 0);
	lk_mark_static_tls(&session.ctx);
	CHECK_U64(session.ctx.dt_flags & ZC_DF_STATIC_TLS, ZC_DF_STATIC_TLS);

	/* The input section of the code (file 0 is the one for common symbols, file 1 the object). */
	file = *(struct lk_file **)zc_vec_at(&session.ctx.files, 1);
	index = zc_obj_find_section(object, ".text");
	text = &file->sections[index];
	CHECK_U64(lk_section_size(text), 7);
	CHECK_I64(lk_section_is_writable(text), 0);
	CHECK_I64(lk_section_is_writable(&file->sections[zc_obj_find_section(object, ".data")]), 1);
	CHECK_U64(lk_input_elf_flags(text), 0x21);

	/* The relocation at an offset: the call's, at 1; none at 0, 2 or 5. */
	found = lk_reloc_at(text, 1, &index);
	CHECK(found != NULL);
	CHECK_U64(index, 0);
	CHECK_U64(found->type, ZC_R_X86_64_PLT32);
	CHECK(lk_reloc_at(text, 0, &index) == NULL);
	CHECK(lk_reloc_at(text, 2, &index) == NULL);
	CHECK(lk_reloc_at(text, 5, NULL) == NULL);
	CHECK(lk_reloc_at(text, 1, NULL) == found);

	/* Consuming marks only that relocation, and may be repeated. */
	CHECK(text->consumed == NULL);
	lk_reloc_consume(&session.ctx, text, 0);
	CHECK(text->consumed != NULL);
	CHECK_U64(text->consumed[0], 1);
	lk_reloc_consume(&session.ctx, text, 0);
	CHECK_U64(text->consumed[0], 1);
	session_stop(&session);

	/* Sites need the layout; the errors and the range checks need a site. */
	session_start(&session, LK_OUTPUT_EXEC);
	session.options.entry = "a";
	must_run(&session, &object, 1, STOP_IMAGE);
	file = *(struct lk_file **)zc_vec_at(&session.ctx.files, 1);
	text = &file->sections[zc_obj_find_section(object, ".text")];
	site = lk_reloc_site_at(&session.ctx, text, 0);
	CHECK(site != NULL);
	if (site != NULL) {
		/* The place of the field, the value of the symbol and the image's bytes there. */
		CHECK_U64(site->place, output_named(&session, ".text")->address + text->offset + 1U);
		CHECK_U64(site->value, global_address(&session, "b"));
		CHECK(site->bytes == lk_image_at(&session.ctx, site->place));
		CHECK_U64(site->reloc_index, 0);
		CHECK_U64(site->reloc->type, ZC_R_X86_64_PLT32);
		CHECK_STR(site->symbol->name, "b");
		CHECK(site->section == text);

		/* The message names the file, the section and the offset; it is an error of the link and returns -1. */
		errors = session.diag.error_count;
		CHECK_I64(lk_reloc_error(&session.ctx, site, "bad value %d in %s", 5, "x"), -1);
		CHECK_U64(session.diag.error_count, errors + 1);
		session_message(&session, message, sizeof(message));
		CHECK(contains(message, "a.o(.text+0x1): bad value 5 in x"));

		/* A signed field of 8 bits holds -128 .. 127. */
		CHECK_I64(lk_check_signed(&session.ctx, site, 127, 8), 0);
		CHECK_I64(lk_check_signed(&session.ctx, site, -128, 8), 0);
		CHECK_U64(session.diag.error_count, errors + 1);
		CHECK_I64(lk_check_signed(&session.ctx, site, 128, 8), -1);
		CHECK_I64(lk_check_signed(&session.ctx, site, -129, 8), -1);
		CHECK_U64(session.diag.error_count, errors + 3);
		session_message(&session, message, sizeof(message));
		CHECK(contains(message, "out of range"));
		CHECK(contains(message, "does not fit in 8 bits"));
		CHECK(contains(message, "against `b'"));

		/* A signed field of 32 bits, and one wide as a word that nothing overflows. */
		CHECK_I64(lk_check_signed(&session.ctx, site, 0x7fffffff, 32), 0);
		CHECK_I64(lk_check_signed(&session.ctx, site, -TWO_31, 32), 0);
		CHECK_I64(lk_check_signed(&session.ctx, site, TWO_31, 32), -1);
		CHECK_I64(lk_check_signed(&session.ctx, site, -TWO_31 - 1, 32), -1);
		CHECK_I64(lk_check_signed(&session.ctx, site, TWO_32, 64), 0);

		/* An unsigned field of 8 bits holds 0 .. 255. */
		CHECK_I64(lk_check_unsigned(&session.ctx, site, 0, 8), 0);
		CHECK_I64(lk_check_unsigned(&session.ctx, site, 255, 8), 0);
		CHECK_I64(lk_check_unsigned(&session.ctx, site, 256, 8), -1);
		CHECK_I64(lk_check_unsigned(&session.ctx, site, (uint64_t)TWO_32 - 1U, 32), 0);
		CHECK_I64(lk_check_unsigned(&session.ctx, site, (uint64_t)TWO_32, 32), -1);
		CHECK_I64(lk_check_unsigned(&session.ctx, site, (uint64_t)TWO_32, 64), 0);
	}

	/* A number past the section's relocations, and a section of no output, have no site. */
	CHECK(lk_reloc_site_at(&session.ctx, text, 1) == NULL);
	CHECK(lk_reloc_site_at(&session.ctx, &file->sections[zc_obj_find_section(object, ".debug_info")], 0) == NULL);
	session_stop(&session);
	free_object(object);
}

/*
 * The sizes of .got and .plt a link makes of the slots: 8 bytes a slot and
 * the entry size of the target a PLT entry, and no section when nothing
 * asks for one.
 */
static void
test_got_prepare(void)
{
	struct zc_obj *object;
	struct session session;
	struct lk_output_section *section;

	/* Nothing asks for a GOT: no section. */
	object = assemble(START_TEXT "\tret\n");
	session_start(&session, LK_OUTPUT_EXEC);
	must_run(&session, &object, 1, STOP_IMAGE);
	CHECK(output_named(&session, ".got") == NULL);
	CHECK(output_named(&session, ".plt") == NULL);
	session_stop(&session);
	free_object(object);

	/* A reference to the table's name (no slot) makes an empty one. */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.quad 0\n");
	add_reloc(object, ".data", 0, ZC_R_X86_64_GOTPC32, "_GLOBAL_OFFSET_TABLE_", 0);
	session_start(&session, LK_OUTPUT_EXEC);
	must_run(&session, &object, 1, STOP_IMAGE);
	section = output_named(&session, ".got");
	CHECK(section != NULL);
	if (section != NULL) {
		CHECK_U64(section->size, 0);
		CHECK_U64(section->align, 8);
		CHECK_U64(section->type, ZC_SHT_PROGBITS);
		CHECK_U64(section->flags, ZC_SHF_WRITE | ZC_SHF_ALLOC);
		CHECK_I64(section->synthetic, 1);
		CHECK_U64(section->rank, LK_RANK_GOT);
	}
	session_stop(&session);
	free_object(object);

	/* Three slots and two PLT entries. */
	object = assemble("\t.text\n\t.globl f\nf:\tcall e1\n\tcall e2\n\tmovq e1@GOTPCREL(%rip), %rax\n\tmovq e2@GOTPCREL(%rip), %rax\n\tmovq f@GOTPCREL(%rip), %rax\n");
	session_start(&session, LK_OUTPUT_SHARED);
	must_run(&session, &object, 1, STOP_IMAGE);
	section = output_named(&session, ".got");
	CHECK(section != NULL);
	if (section != NULL) {
		CHECK_U64(section->size, 8U * session.ctx.got.count);
		CHECK_U64(session.ctx.got.count, 5);
	}
	section = output_named(&session, ".plt");
	CHECK(section != NULL);
	if (section != NULL) {
		CHECK_U64(section->size, 32);
		CHECK_U64(section->align, 16);
		CHECK_U64(section->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);
		CHECK_U64(section->rank, LK_RANK_PLT);
		CHECK_I64(section->synthetic, 1);
	}
	session_stop(&session);
	free_object(object);
}

/*
 * A static link of the tree's own start-up code and C library: hello world.
 *
 * The inputs are the sysroot's crt0.o, a main that calls puts, and libc.a,
 * libm.a and the two compiler runtime libraries; the sysroot is the one of
 * the main build (ZCC_SYSROOT, else build/x86_64/sysroot/usr/lib below the
 * current directory) and the test says so and passes nothing when it is not
 * there.  The output must satisfy the conditions the kernel's loader
 * checks, enter at _start, and leave no name undefined.
 */
static void
test_static_hello_libc(void)
{
	static const char *const files[] = { "crt0.o", "libc.a", "libm.a", "libzedbsd-compiler-rt.a", "libclang_rt.builtins.a" };
	char paths[5][512];
	struct lk_input inputs[6];
	struct zc_obj *object;
	struct linked result;
	const char *sysroot;
	FILE *probe;
	size_t index;
	uint64_t start;
	uint64_t entry;
	uint64_t table;
	unsigned count;
	unsigned load_count;
	unsigned stack_count;
	unsigned executable_entry;
	unsigned undefined;
	struct section_view symtab;
	const unsigned char *header;
	uint64_t position;
	uint64_t flags;
	uint64_t offset;
	uint64_t vaddr;
	uint64_t filesz;
	uint64_t memsz;
	uint64_t align;
	uint32_t type;

	/* The sysroot's library directory. */
	sysroot = getenv("ZCC_SYSROOT");
	if (sysroot == NULL || sysroot[0] == '\0')
		sysroot = "build/x86_64/sysroot/usr/lib";
	for (index = 0; index < 5; index++)
		sprintf(paths[index], "%s/%s", sysroot, files[index]);
	probe = fopen(paths[0], "rb");
	if (probe == NULL) {
		printf("SKIP test_static_hello_libc: no sysroot at %s\n", sysroot);
		return;
	}
	fclose(probe);
	probe = fopen(paths[1], "rb");
	if (probe == NULL) {
		printf("SKIP test_static_hello_libc: no libc.a at %s\n", sysroot);
		return;
	}
	fclose(probe);

	/* The program: main calls puts("hello"). */
	object = assemble("\t.text\n\t.globl main\nmain:\tpushq %rbp\n\tmovq %rsp, %rbp\n\tleaq msg(%rip), %rdi\n\tcall puts@PLT\n\txorl %eax, %eax\n\tpopq %rbp\n\tret\n\t.section .rodata\nmsg:\t.asciz \"hello\"\n");
	memset(inputs, 0, sizeof(inputs));
	inputs[0].path = paths[0];
	inputs[1].object = object;
	inputs[1].name = "hello.o";
	for (index = 1; index < 5; index++)
		inputs[index + 1].path = paths[index];
	link_inputs(&result, inputs, 6, 0);
	free_object(object);
	if (result.status != 0)
		fprintf(stderr, "hello link failed:\n%s\n", result.message);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL)
		return;

	/* An executable of x86_64 that enters at _start. */
	CHECK_U64(le(result.bytes + 0x10, 2), 2);
	CHECK_U64(le(result.bytes + 0x12, 2), 62);
	entry = le(result.bytes + 0x18, 8);
	start = need_symbol(&result, "_start");
	CHECK_U64(entry, start);
	CHECK(find_symbol(&result, "puts", &start) == 1);
	CHECK(find_symbol(&result, "main", &start) == 1);

	/* The program headers, by the loader's conditions: at most 32, 56 bytes each. */
	table = le(result.bytes + 0x20, 8);
	count = (unsigned)le(result.bytes + 0x38, 2);
	CHECK_U64(le(result.bytes + 0x36, 2), 56);
	CHECK(count >= 1 && count <= 32);
	load_count = 0;
	stack_count = 0;
	executable_entry = 0;
	for (index = 0; index < count; index++) {
		header = result.bytes + table + (uint64_t)index * 56U;
		type = (uint32_t)le(header, 4);
		flags = le(header + 4, 4);
		offset = le(header + 8, 8);
		vaddr = le(header + 16, 8);
		filesz = le(header + 32, 8);
		memsz = le(header + 40, 8);
		align = le(header + 48, 8);
		if (type == PT_LOAD_TYPE) {
			load_count++;
			CHECK(memsz != 0);
			CHECK(filesz <= memsz);
			CHECK_U64(flags & ~7U, 0);
			CHECK(!((flags & 2U) != 0 && (flags & 1U) != 0));
			CHECK(offset + filesz <= result.size);
			CHECK(align != 0 && (align & (align - 1U)) == 0);
			CHECK_U64((offset ^ vaddr) & (align - 1U), 0);
			if ((flags & 1U) != 0 && entry >= vaddr && entry < vaddr + memsz)
				executable_entry = 1;
		}
		if (type == PT_GNU_STACK_TYPE) {
			stack_count++;
			CHECK_U64(flags & 1U, 0);
			CHECK_U64(filesz, 0);
			CHECK(memsz <= 0x100000U);
		}
		if (type == PT_TLS_TYPE) {
			CHECK(filesz <= memsz);
			CHECK(memsz <= 0x100000U);
			CHECK(align <= 4096U && (align & (align - 1U)) == 0);
		}
	}
	CHECK(load_count >= 2);
	CHECK_U64(stack_count, 1);
	CHECK_U64(executable_entry, 1);

	/* No name is left undefined (a weak one may stay, as 0). */
	symtab = need_section(&result, ".symtab");
	undefined = 0;
	for (position = 24; position < symtab.size; position += 24) {
		header = result.bytes + symtab.offset + position;
		if (le(header + 6, 2) != 0)
			continue;
		if ((le(header + 4, 1) >> 4) == 2)
			continue;
		undefined++;
	}
	CHECK_U64(undefined, 0);
	release(&result);
}

/*
 * A small made-up input for the tests that call the relocation functions
 * of the x86_64 part directly: one file with four symbols and one section of
 * bytes with relocations, and a context with only the options, the
 * diagnostics and the target's table set.
 */
#define WORLD_BYTES 32

struct world {
	struct zc_diag diag;
	FILE *log;
	struct lk_options options;
	struct lk_ctx ctx;
	struct lk_file file;
	struct lk_symbol symbols[4];
	struct lk_symbol *pointers[5];
	struct zc_obj_section section;
	struct lk_input_section input;
	struct lk_reloc_site site;
	unsigned char bytes[WORLD_BYTES];
};

/* Starts a world whose section is size bytes of 0x11, 0x22, ... (never 0, so a byte a check forgot to compare shows). */
static void
world_start(
	struct world *world,
	size_t size)
{
	size_t index;

	/* Everything starts as zero. */
	memset(world, 0, sizeof(*world));
	world->log = open_log(&world->diag);
	lk_options_init(&world->options, &zc_target_x86_64);
	world->options.kind = LK_OUTPUT_EXEC;
	world->ctx.options = &world->options;
	world->ctx.target = &zc_target_x86_64;
	world->ctx.ops = &x64_lk_target_ops;
	world->ctx.diag = &world->diag;

	/* The file, its symbols (number 1 is __tls_get_addr, 2 another function, 3 a data label, 4 a thread-local variable) and the section. */
	world->file.kind = LK_FILE_OBJECT;
	world->file.name = "t.o";
	world->file.symbols = world->pointers;
	world->pointers[0] = NULL;
	for (index = 0; index < 4; index++) {
		world->pointers[index + 1] = &world->symbols[index];
		world->symbols[index].state = LK_SYM_DEFINED;
		world->symbols[index].got_index = LK_NONE;
		world->symbols[index].plt_index = LK_NONE;
		world->symbols[index].tls_gd_index = LK_NONE;
		world->symbols[index].tls_ie_index = LK_NONE;
	}
	world->symbols[0].name = "__tls_get_addr";
	world->symbols[1].name = "other";
	world->symbols[2].name = "local_data";
	world->symbols[3].name = "tls_var";
	world->symbols[3].type = ZC_STT_TLS;
	world->section.name = ".text";
	world->section.size = size;
	zc_vec_init(&world->section.relocs, sizeof(struct zc_obj_reloc));
	world->input.file = &world->file;
	world->input.section = &world->section;
	for (index = 0; index < WORLD_BYTES; index++)
		world->bytes[index] = (unsigned char)(0x11 * ((index % 15) + 1));
}

/* Frees a world. */
static void
world_stop(
	struct world *world)
{
	/* The relocations and the log; the rest is in the structure. */
	zc_vec_free(&world->section.relocs);
	fclose(world->log);
}

/* Adds a relocation to the world's section. */
static void
world_reloc(
	struct world *world,
	uint64_t offset,
	uint32_t type,
	uint32_t symbol,
	int64_t addend)
{
	struct zc_obj_reloc *reloc;

	/* The relocation as an object holds it. */
	reloc = zc_vec_push(&world->section.relocs);
	reloc->offset = offset;
	reloc->type = type;
	reloc->symbol = symbol;
	reloc->addend = addend;
}

/* Makes the world's site for a relocation; its bytes are the world's bytes at the relocation's offset. */
static struct lk_reloc_site *
world_site(
	struct world *world,
	uint32_t reloc_index)
{
	const struct zc_obj_reloc *reloc;

	/* The site's fields. */
	reloc = zc_vec_at(&world->section.relocs, reloc_index);
	memset(&world->site, 0, sizeof(world->site));
	world->site.section = &world->input;
	world->site.reloc = reloc;
	world->site.reloc_index = reloc_index;
	world->site.symbol = world->pointers[reloc->symbol];
	world->site.bytes = world->bytes + reloc->offset;

	/* The site. */
	return &world->site;
}

/* Reads what a world's diagnostics hold. */
static void
world_message(
	struct world *world,
	char *text,
	size_t size)
{
	/* The log's content. */
	read_log(world->log, text, size);
}

/* Sets the sequence bytes of a world: the given bytes at the start, the rest as world_start made it. */
static void
world_bytes(
	struct world *world,
	const unsigned char *bytes,
	size_t count)
{
	/* Copies the pattern. */
	memcpy(world->bytes, bytes, count);
}

/*
 * The checks of the thread-local sequences, called on a made-up input so
 * each byte of the pattern, the position of the call and the call's
 * relocation can be changed one at a time.
 *
 * The general-dynamic sequence is the 16 bytes 66 48 8d 3d d32 66 66 48 e8
 * d32, the relocation of the lea's field at 4 and of the call's field at 12;
 * the local-dynamic one is the 12 bytes 48 8d 3d d32 e8 d32, fields at 3 and 8.
 */
static void
test_tls_sequence_checks(void)
{
	static const unsigned char gd[16] = {
		0x66, 0x48, 0x8d, 0x3d, 0xa1, 0xa2, 0xa3, 0xa4,
		0x66, 0x66, 0x48, 0xe8, 0xb1, 0xb2, 0xb3, 0xb4
	};
	static const unsigned char ld[12] = {
		0x48, 0x8d, 0x3d, 0xa1, 0xa2, 0xa3, 0xa4,
		0xe8, 0xb1, 0xb2, 0xb3, 0xb4
	};
	static const unsigned gd_pattern[8] = { 0, 1, 2, 3, 8, 9, 10, 11 };
	static const unsigned ld_pattern[4] = { 0, 1, 2, 7 };
	struct world world;
	struct lk_reloc_site *site;
	char message[TEXT_MAX];
	unsigned char saved;
	uint32_t call_index;
	size_t index;

	/* A good general-dynamic sequence: the call's relocation is found and its number returned. */
	world_start(&world, 16);
	world_bytes(&world, gd, sizeof(gd));
	world_reloc(&world, 4, ZC_R_X86_64_TLSGD, 4, -4);
	world_reloc(&world, 12, ZC_R_X86_64_PLT32, 1, -4);
	site = world_site(&world, 0);
	call_index = 77;
	CHECK_I64(x64_gd_sequence(&world.ctx, site, &call_index), 0);
	CHECK_U64(call_index, 1);
	CHECK_U64(world.diag.error_count, 0);

	/* Any of the eight fixed bytes changed: -1 and a message. */
	for (index = 0; index < 8; index++) {
		saved = world.bytes[gd_pattern[index]];
		world.bytes[gd_pattern[index]] = (unsigned char)(saved ^ 0x01);
		CHECK_I64(x64_gd_sequence(&world.ctx, site, &call_index), -1);
		world.bytes[gd_pattern[index]] = saved;
	}
	CHECK_U64(world.diag.error_count, 8);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "t.o(.text+0x4): unrecognized TLS GD sequence"));
	CHECK_I64(x64_gd_sequence(&world.ctx, site, &call_index), 0);
	world_stop(&world);

	/* The call's relocation may be PC32, must exist, must be a call kind and against __tls_get_addr. */
	world_start(&world, 16);
	world_bytes(&world, gd, sizeof(gd));
	world_reloc(&world, 4, ZC_R_X86_64_TLSGD, 4, -4);
	world_reloc(&world, 12, ZC_R_X86_64_PC32, 1, -4);
	CHECK_I64(x64_gd_sequence(&world.ctx, world_site(&world, 0), &call_index), 0);
	world_stop(&world);
	world_start(&world, 16);
	world_bytes(&world, gd, sizeof(gd));
	world_reloc(&world, 4, ZC_R_X86_64_TLSGD, 4, -4);
	CHECK_I64(x64_gd_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "the call has no relocation"));
	world_stop(&world);
	world_start(&world, 16);
	world_bytes(&world, gd, sizeof(gd));
	world_reloc(&world, 4, ZC_R_X86_64_TLSGD, 4, -4);
	world_reloc(&world, 12, ZC_R_X86_64_GOTPCREL, 1, -4);
	CHECK_I64(x64_gd_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "the call has a relocation of another kind"));
	world_stop(&world);
	world_start(&world, 16);
	world_bytes(&world, gd, sizeof(gd));
	world_reloc(&world, 4, ZC_R_X86_64_TLSGD, 4, -4);
	world_reloc(&world, 12, ZC_R_X86_64_PLT32, 2, -4);
	CHECK_I64(x64_gd_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "the call is not to __tls_get_addr"));
	world_stop(&world);
	world_start(&world, 16);
	world_bytes(&world, gd, sizeof(gd));
	world_reloc(&world, 4, ZC_R_X86_64_TLSGD, 4, -4);
	world_reloc(&world, 12, ZC_R_X86_64_PLT32, 0, -4);
	CHECK_I64(x64_gd_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "the call is not to __tls_get_addr"));
	world_stop(&world);

	/* The 16 bytes must be inside the section: one byte short is an error, the exact size is not; the field must have 4 bytes before it. */
	world_start(&world, 15);
	world_bytes(&world, gd, sizeof(gd));
	world_reloc(&world, 4, ZC_R_X86_64_TLSGD, 4, -4);
	world_reloc(&world, 12, ZC_R_X86_64_PLT32, 1, -4);
	CHECK_I64(x64_gd_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "does not fit in the section"));
	world_stop(&world);
	world_start(&world, 16);
	world_bytes(&world, gd, sizeof(gd));
	world_reloc(&world, 3, ZC_R_X86_64_TLSGD, 4, -4);
	CHECK_I64(x64_gd_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "does not fit in the section"));
	world_stop(&world);

	/* A good local-dynamic sequence, and each fixed byte changed. */
	world_start(&world, 12);
	world_bytes(&world, ld, sizeof(ld));
	world_reloc(&world, 3, ZC_R_X86_64_TLSLD, 4, -4);
	world_reloc(&world, 8, ZC_R_X86_64_PLT32, 1, -4);
	site = world_site(&world, 0);
	call_index = 77;
	CHECK_I64(x64_ld_sequence(&world.ctx, site, &call_index), 0);
	CHECK_U64(call_index, 1);
	for (index = 0; index < 4; index++) {
		saved = world.bytes[ld_pattern[index]];
		world.bytes[ld_pattern[index]] = (unsigned char)(saved ^ 0x01);
		CHECK_I64(x64_ld_sequence(&world.ctx, site, &call_index), -1);
		world.bytes[ld_pattern[index]] = saved;
	}
	CHECK_U64(world.diag.error_count, 4);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "t.o(.text+0x3): unrecognized TLS LD sequence"));
	world_stop(&world);

	/* The local-dynamic call's relocation: kinds, name, presence; and the section's size and the position. */
	world_start(&world, 12);
	world_bytes(&world, ld, sizeof(ld));
	world_reloc(&world, 3, ZC_R_X86_64_TLSLD, 4, -4);
	world_reloc(&world, 8, ZC_R_X86_64_PC32, 1, -4);
	CHECK_I64(x64_ld_sequence(&world.ctx, world_site(&world, 0), &call_index), 0);
	world_stop(&world);
	world_start(&world, 12);
	world_bytes(&world, ld, sizeof(ld));
	world_reloc(&world, 3, ZC_R_X86_64_TLSLD, 4, -4);
	CHECK_I64(x64_ld_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "the call has no relocation"));
	world_stop(&world);
	world_start(&world, 12);
	world_bytes(&world, ld, sizeof(ld));
	world_reloc(&world, 3, ZC_R_X86_64_TLSLD, 4, -4);
	world_reloc(&world, 8, ZC_R_X86_64_GOTPCREL, 1, -4);
	CHECK_I64(x64_ld_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "the call has a relocation of another kind"));
	world_stop(&world);
	world_start(&world, 12);
	world_bytes(&world, ld, sizeof(ld));
	world_reloc(&world, 3, ZC_R_X86_64_TLSLD, 4, -4);
	world_reloc(&world, 8, ZC_R_X86_64_PLT32, 2, -4);
	CHECK_I64(x64_ld_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "the call is not to __tls_get_addr"));
	world_stop(&world);
	world_start(&world, 12);
	world_bytes(&world, ld, sizeof(ld));
	world_reloc(&world, 3, ZC_R_X86_64_TLSLD, 4, -4);
	world_reloc(&world, 8, ZC_R_X86_64_PLT32, 0, -4);
	CHECK_I64(x64_ld_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "the call is not to __tls_get_addr"));
	world_stop(&world);
	world_start(&world, 11);
	world_bytes(&world, ld, sizeof(ld));
	world_reloc(&world, 3, ZC_R_X86_64_TLSLD, 4, -4);
	world_reloc(&world, 8, ZC_R_X86_64_PLT32, 1, -4);
	CHECK_I64(x64_ld_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "does not fit in the section"));
	world_stop(&world);
	world_start(&world, 12);
	world_bytes(&world, ld, sizeof(ld));
	world_reloc(&world, 2, ZC_R_X86_64_TLSLD, 4, -4);
	CHECK_I64(x64_ld_sequence(&world.ctx, world_site(&world, 0), &call_index), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "does not fit in the section"));
	world_stop(&world);
}

/* Fills the world's bytes at offset with a RIP-relative load's opcode and ModRM byte, the two bytes before a field at offset + 2. */
static void
world_load(
	struct world *world,
	unsigned opcode,
	unsigned modrm)
{
	/* The two bytes before the field at offset 2. */
	world->bytes[0] = (unsigned char)opcode;
	world->bytes[1] = (unsigned char)modrm;
}

/* Returns what x64_gotpcrelx_relaxable says of a field at offset 2 of a section of size bytes, for a relocation of a type against a symbol. */
static int
world_relaxable(
	struct world *world,
	uint32_t type,
	uint32_t symbol)
{
	int answer;

	/* A relocation at offset 2 of the world's section. */
	world_reloc(world, 2, type, symbol, -4);
	answer = x64_gotpcrelx_relaxable(&world->ctx, world_site(world, (uint32_t)(world->section.relocs.count - 1U)));

	/* The answer. */
	return answer;
}

/*
 * The decision to turn a GOT load into a lea, on a made-up input: the kind
 * of the relocation, the option, the symbol (defined here, not defined,
 * absolute in a position-independent output) and the bytes before the
 * field (8b is the opcode of mov, and any ModRM byte with mod 00 and r/m
 * 101 is the RIP-relative form).
 */
static void
test_gotpcrelx_decision(void)
{
	struct world world;
	unsigned modrm;

	/* The load of a defined symbol, in each of the ModRM bytes for the 16 registers' low eight (reg 0 .. 7, mod 00, r/m 101). */
	world_start(&world, 6);
	for (modrm = 0x05; modrm <= 0x3d; modrm += 8) {
		world_load(&world, 0x8b, modrm);
		CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 1);
	}
	world_load(&world, 0x8b, 0x05);
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_GOTPCRELX, 3), 1);

	/* The plain kind never relaxes. */
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_GOTPCREL, 3), 0);

	/* The bytes that are not that load: another opcode, a ModRM with a displacement or a base register. */
	world_load(&world, 0x8d, 0x05);
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 0);
	world_load(&world, 0x8b, 0x45);
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 0);
	world_load(&world, 0x8b, 0x85);
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 0);
	world_load(&world, 0x8b, 0x04);
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 0);
	world_load(&world, 0x8b, 0x06);
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 0);

	/* A symbol that is not defined, and no symbol. */
	world_load(&world, 0x8b, 0x05);
	world.symbols[2].state = LK_SYM_UNDEFINED;
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 0);
	world.symbols[2].state = LK_SYM_DEFINED;
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 0), 0);
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 1);

	/* The option that keeps every load. */
	world.options.no_relax = 1;
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 0);
	world.options.no_relax = 0;
	world_stop(&world);

	/* The bytes must be in the section: a field at 2 with 4 bytes after it needs a section of 6; at 1 there are not 2 bytes before. */
	world_start(&world, 5);
	world_load(&world, 0x8b, 0x05);
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 0);
	world_stop(&world);
	world_start(&world, 6);
	world_load(&world, 0x8b, 0x05);
	world_reloc(&world, 1, ZC_R_X86_64_REX_GOTPCRELX, 3, -4);
	CHECK_I64(x64_gotpcrelx_relaxable(&world.ctx, world_site(&world, 0)), 0);
	world_stop(&world);

	/* A PIE moves, and an absolute value does not move with it: the load of a section's symbol relaxes, of an absolute symbol does not. */
	world_start(&world, 6);
	world.options.kind = LK_OUTPUT_PIE;
	world.symbols[2].section = &world.input;
	world_load(&world, 0x8b, 0x05);
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 1);
	world.symbols[2].section = NULL;
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 0);
	world.options.kind = LK_OUTPUT_EXEC;
	CHECK_I64(world_relaxable(&world, ZC_R_X86_64_REX_GOTPCRELX, 3), 1);
	world_stop(&world);
}

/*
 * Small decisions of the x86_64 part, called directly: the writes of a
 * field with their checks and their sizes, which symbols are absolute, which
 * relocations are thread-local, the symbol the relocation must have, and
 * the offsets a thread-local relocation holds.
 */
static void
test_x64_decisions(void)
{
	struct world world;
	struct lk_reloc_site *site;
	struct lk_target_ops ops;
	char message[TEXT_MAX];
	uint64_t offset;

	/* Writes: each size lands little endian in the world's bytes, and the bytes after the field are not touched. */
	world_start(&world, 16);
	world_reloc(&world, 4, ZC_R_X86_64_PC32, 3, 0);
	site = world_site(&world, 0);
	CHECK_I64(x64_write_field(&world.ctx, site, 0x0807060504030201U, 8, 0), 0);
	CHECK_U64(le(world.bytes + 4, 8), 0x0807060504030201U);
	CHECK_U64(world.bytes[3], 0x44);
	CHECK_U64(world.bytes[12], 0xdd);
	CHECK_I64(x64_write_field(&world.ctx, site, 0x1122334455667788U, 4, 0), 0);
	CHECK_U64(le(world.bytes + 4, 4), 0x55667788U);
	CHECK_U64(world.bytes[8], 0x05);
	CHECK_I64(x64_write_field(&world.ctx, site, 0xaabbU, 2, 0), 0);
	CHECK_U64(le(world.bytes + 4, 2), 0xaabbU);
	CHECK_U64(world.bytes[6], 0x66);
	CHECK_I64(x64_write_field(&world.ctx, site, 0x5cU, 1, 0), 0);
	CHECK_U64(world.bytes[4], 0x5c);
	CHECK_U64(world.bytes[5], 0xaa);

	/* The checks: signed ranges of each size and unsigned ones. */
	CHECK_I64(x64_write_field(&world.ctx, site, 127, 1, 1), 0);
	CHECK_I64(x64_write_field(&world.ctx, site, (uint64_t)-128, 1, 1), 0);
	CHECK_I64(x64_write_field(&world.ctx, site, 128, 1, 1), -1);
	CHECK_I64(x64_write_field(&world.ctx, site, 255, 1, 2), 0);
	CHECK_I64(x64_write_field(&world.ctx, site, 256, 1, 2), -1);
	CHECK_I64(x64_write_field(&world.ctx, site, 32767, 2, 1), 0);
	CHECK_I64(x64_write_field(&world.ctx, site, 32768, 2, 1), -1);
	CHECK_I64(x64_write_field(&world.ctx, site, 65535, 2, 2), 0);
	CHECK_I64(x64_write_field(&world.ctx, site, 65536, 2, 2), -1);
	CHECK_I64(x64_write_field(&world.ctx, site, (uint64_t)TWO_31 - 1U, 4, 1), 0);
	CHECK_I64(x64_write_field(&world.ctx, site, (uint64_t)TWO_31, 4, 1), -1);
	CHECK_I64(x64_write_field(&world.ctx, site, (uint64_t)TWO_32 - 1U, 4, 2), 0);
	CHECK_I64(x64_write_field(&world.ctx, site, (uint64_t)TWO_32, 4, 2), -1);
	CHECK_I64(x64_write_field(&world.ctx, site, (uint64_t)-1, 8, 1), 0);
	CHECK_I64(x64_write_field(&world.ctx, site, (uint64_t)-1, 8, 2), 0);
	world_stop(&world);

	/* A field that is not wholly in the section is refused whatever the value: 4 bytes at offset 13 of 16. */
	world_start(&world, 16);
	world_reloc(&world, 13, ZC_R_X86_64_PC32, 3, 0);
	CHECK_I64(x64_write_field(&world.ctx, world_site(&world, 0), 0, 4, 0), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "the 4-byte field of R_X86_64_PC32 extends past the end of the section"));
	world_stop(&world);

	/* Absolute symbols: defined with no section.  The linker's own symbol with no section (the start of the headers) is a place in the image, so it moves with the load address and is not absolute. */
	world_start(&world, 16);
	world.symbols[0].state = LK_SYM_DEFINED;
	world.symbols[0].section = NULL;
	CHECK_I64(x64_is_absolute_symbol(&world.symbols[0]), 1);
	world.symbols[0].section = &world.input;
	CHECK_I64(x64_is_absolute_symbol(&world.symbols[0]), 0);
	world.symbols[0].state = LK_SYM_SYNTHETIC;
	world.symbols[0].synthetic_section = NULL;
	CHECK_I64(x64_is_absolute_symbol(&world.symbols[0]), 0);
	world.symbols[0].synthetic_section = (struct lk_output_section *)&world;
	CHECK_I64(x64_is_absolute_symbol(&world.symbols[0]), 0);
	world.symbols[0].state = LK_SYM_UNDEFINED;
	world.symbols[0].section = NULL;
	CHECK_I64(x64_is_absolute_symbol(&world.symbols[0]), 0);
	world.symbols[0].state = LK_SYM_SHARED;
	CHECK_I64(x64_is_absolute_symbol(&world.symbols[0]), 0);

	/* The relocation must have a symbol where the kind computes from one. */
	world_reloc(&world, 0, ZC_R_X86_64_GOTPCREL, 0, 0);
	world_reloc(&world, 0, ZC_R_X86_64_GOTPCREL, 3, 0);
	CHECK_I64(x64_needs_symbol(&world.ctx, world_site(&world, 0)), -1);
	world_message(&world, message, sizeof(message));
	CHECK(contains(message, "R_X86_64_GOTPCREL needs a symbol"));
	CHECK_I64(x64_needs_symbol(&world.ctx, world_site(&world, 1)), 0);
	world_stop(&world);

	/* Which kinds are thread-local models. */
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_TLSGD), 1);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_TLSLD), 1);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_DTPOFF32), 1);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_DTPOFF64), 1);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_GOTTPOFF), 1);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_TPOFF32), 1);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_GOTPC32_TLSDESC), 1);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_TLSDESC_CALL), 1);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_NONE), 0);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_64), 0);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_PC32), 0);
	CHECK_I64(x64_is_tls_relocation(ZC_R_X86_64_GOTPCREL), 0);

	/* Thread-local symbols and relocations that do not belong together, by the symbol's type and by its section's flag. */
	world_start(&world, 16);
	world_reloc(&world, 0, ZC_R_X86_64_64, 2, 0);
	world_reloc(&world, 0, ZC_R_X86_64_TPOFF32, 2, 0);
	world_reloc(&world, 0, ZC_R_X86_64_TLSLD, 2, 0);
	world_reloc(&world, 0, ZC_R_X86_64_NONE, 2, 0);
	world_reloc(&world, 0, ZC_R_X86_64_64, 0, 0);

	/* An ordinary symbol: the ordinary kinds are fine, the model kinds are not, except local-dynamic and "none". */
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 0)), 0);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 1)), -1);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 2)), 0);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 3)), 0);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 4)), 0);

	/* A symbol of the thread-local type: the model kinds are fine, the ordinary ones are not, and the "none" kind and local-dynamic are. */
	world.symbols[1].type = ZC_STT_TLS;
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 0)), -1);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 1)), 0);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 2)), 0);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 3)), 0);

	/* A section's own symbol in a thread-local section counts too; a symbol with no definition says nothing. */
	world.symbols[1].type = ZC_STT_SECTION;
	world.symbols[1].section = &world.input;
	world.section.flags = ZC_SHF_ALLOC;
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 0)), 0);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 1)), -1);
	world.section.flags = ZC_SHF_ALLOC | ZC_SHF_TLS;
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 0)), -1);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 1)), 0);
	world.symbols[1].state = LK_SYM_UNDEFINED;
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 0)), 0);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 1)), 0);
	CHECK_I64(x64_check_thread_local(&world.ctx, world_site(&world, 4)), 0);
	world_stop(&world);

	/* The offset a DTPOFF relocation holds.  The block starts at 0x1000, is 8 bytes of alignment 8: the offset from the thread pointer of the byte at 0x1004 is 4 - 8 = -4, in the module's block 4. */
	world_start(&world, 16);
	world.ctx.tls_address = 0x1000;
	world.ctx.tls_memory_size = 8;
	world.ctx.tls_align = 8;
	world_reloc(&world, 0, ZC_R_X86_64_DTPOFF32, 4, 2);
	site = world_site(&world, 0);
	site->value = 0x1004;
	offset = x64_tls_offset(&world.ctx, site);
	CHECK_U64(offset, (uint64_t)-2);

	/* A shared object counts from the start of its block and takes the target's bias off. */
	world.options.kind = LK_OUTPUT_SHARED;
	offset = x64_tls_offset(&world.ctx, site);
	CHECK_U64(offset, 6);
	ops = x64_lk_target_ops;
	ops.tls_dtv_bias = 0x10;
	world.ctx.ops = &ops;
	offset = x64_tls_offset(&world.ctx, site);
	CHECK_U64(offset, (uint64_t)6 - 0x10U);
	world_stop(&world);
}

/*
 * What each stage returns when a relocation is refused: the scan and the
 * apply return -1 (they are tested here through the stages, not through the
 * count of diagnostics lk_link looks at).
 */
static void
test_stage_statuses(void)
{
	struct zc_obj *object;
	struct session session;
	char message[TEXT_MAX];

	/* A refused relocation number, found in the scan. */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.quad 0\n");
	add_reloc(object, ".data", 0, ZC_R_X86_64_GOT32, "_start", 0);
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	CHECK_U64(session.diag.error_count, 1);
	session_stop(&session);
	free_object(object);

	/* A thread-local variable used by an ordinary relocation: found in the scan, before the other checks of the kind. */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.quad y\n" TDATA8);
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_stop(&session);
	free_object(object);

	/* A GOT kind with no symbol: GOTOFF64 and a TLS model. */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.quad 0\n\t.quad 0\n");
	zc_obj_add_reloc(object, zc_obj_find_section(object, ".data"), 0, ZC_R_X86_64_GOTOFF64, 0, 0);
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_message(&session, message, sizeof(message));
	CHECK(contains(message, "R_X86_64_GOTOFF64 needs a symbol"));
	session_stop(&session);
	free_object(object);
	object = assemble(START_TEXT "\tret\n\t.data\n\t.quad 0\n");
	zc_obj_add_reloc(object, zc_obj_find_section(object, ".data"), 0, ZC_R_X86_64_GOTTPOFF, 0, 0);
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_stop(&session);
	free_object(object);

	/* A TLS model on a symbol that this output does not define (a weak one nothing defines). */
	object = assemble(START_TEXT "\t.weak w\n\t.byte 0x66\n\tleaq w@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n");
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_message(&session, message, sizeof(message));
	CHECK(contains(message, "the thread-local symbol `w' is not defined in this output"));
	session_stop(&session);
	free_object(object);

	/* A bad general-dynamic and local-dynamic sequence. */
	object = assemble(START_TEXT "\t.byte 0x67\n\tleaq y@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n" TDATA8);
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_stop(&session);
	free_object(object);
	object = assemble(START_TEXT "\tleaq y@tlsld(%rip), %rsi\n\tcall __tls_get_addr@PLT\n" TDATA8);
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_stop(&session);
	free_object(object);

	/* A DTPOFF against a symbol the output does not define, and a local-exec offset against one found at run time (here an undefined one in a PIE, which is dynamic). */
	object = assemble(START_TEXT "\tret\n\t.data\n\t.quad 0\n");
	add_reloc(object, ".data", 0, ZC_R_X86_64_DTPOFF64, "nowhere", 0);
	session_start(&session, LK_OUTPUT_EXEC);
	session.skip_undefined_check = 1;
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_stop(&session);
	free_object(object);
	object = assemble(START_TEXT "\tret\n\t.data\n\t.quad 0\n");
	add_reloc(object, ".data", 0, ZC_R_X86_64_TPOFF32, "nowhere", 0);
	session_start(&session, LK_OUTPUT_PIE);
	session.skip_undefined_check = 1;
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_message(&session, message, sizeof(message));
	CHECK(contains(message, "which is found at run time"));
	session_stop(&session);
	free_object(object);

	/* The same GOTOFF64 relocation against a name found at run time (in a shared object, an undefined one). */
	object = assemble("\t.text\n\tret\n\t.data\n\t.quad 0\n");
	add_reloc(object, ".data", 0, ZC_R_X86_64_GOTOFF64, "ext", 0);
	session_start(&session, LK_OUTPUT_SHARED);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_message(&session, message, sizeof(message));
	CHECK(contains(message, "R_X86_64_GOTOFF64 against the run-time symbol `ext'; recompile with -fPIC"));
	session_stop(&session);
	free_object(object);

	/* A value that does not fit, found in the apply, which returns -1 too. */
	object = assemble(START_TEXT "\tmovl $x, %eax\n\tret\nx:\tnop\n");
	set_addend(object, ".text", 0, -0x600000);
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	CHECK_U64(session.diag.error_count, 1);
	session_stop(&session);
	free_object(object);

	/* A relocation to a symbol of a section nothing keeps: found in the scan (a debug section and a discarded one). */
	object = assemble(START_TEXT "\tret\n\t.section .debug_info,\"\",@progbits\ndbg:\t.quad 0\n\t.data\n\t.quad dbg\n");
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_SCAN), -1);
	CHECK_I64(session.last_status, -1);
	session_message(&session, message, sizeof(message));
	CHECK(contains(message, "reference to discarded section"));
	session_stop(&session);
	free_object(object);
	object = assemble(START_TEXT "\tret\n\t.section .eh_frame,\"a\",@progbits\nframe:\t.quad 0\n\t.data\n\t.quad frame\n");
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_SCAN), -1);
	CHECK_I64(session.last_status, -1);
	CHECK_U64(session.diag.error_count, 1);
	session_stop(&session);
	free_object(object);

	/* The plain PC32 kind on a call to a name found at run time that is not known to be a function: the PLT cannot be used, as with the address taken. */
	object = assemble("\t.text\n\tcall ext\n");
	set_type(object, ".text", 0, ZC_R_X86_64_PC32);
	session_start(&session, LK_OUTPUT_SHARED);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_message(&session, message, sizeof(message));
	CHECK(contains(message, "R_X86_64_PC32 against the shared symbol `ext'"));
	session_stop(&session);
	free_object(object);

	/* An initial-exec load that is rewritten to local-exec needs the usual addend of -4, as the general-dynamic sequence does. */
	object = assemble(START_TEXT "\tmovq y@gottpoff(%rip), %rcx\n" TDATA8);
	set_addend(object, ".text", 0, 0);
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_message(&session, message, sizeof(message));
	CHECK(contains(message, "unexpected addend in TLS sequence"));
	session_stop(&session);
	free_object(object);

	/* A weak thread-local name nothing defines, used by a PIE: it is not a name found at run time (a weak reference), so the sequence cannot be rewritten to either local-exec or initial-exec. */
	object = assemble("\t.text\n\t.globl _start\n_start:\t.weak w\n\t.byte 0x66\n\tleaq w@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n");
	session_start(&session, LK_OUTPUT_PIE);
	CHECK_I64(session_run(&session, &object, 1, STOP_APPLY), -1);
	CHECK_I64(session.last_status, -1);
	session_message(&session, message, sizeof(message));
	CHECK(contains(message, "the thread-local symbol `w' is not defined in this output"));
	session_stop(&session);
	free_object(object);

	/* A relocation outside its section: found in the scan too. */
	object = assemble(START_TEXT "\tret\n\t.zero 3\n");
	add_reloc(object, ".text", 40, ZC_R_X86_64_PC32, "_start", 0);
	session_start(&session, LK_OUTPUT_EXEC);
	CHECK_I64(session_run(&session, &object, 1, STOP_SCAN), -1);
	CHECK_I64(session.last_status, -1);
	session_stop(&session);
	free_object(object);
}

/*
 * The marks a slot leaves on a symbol: a name found at run time (an
 * undefined one in a shared object) must be in the dynamic symbol table, a
 * definition bound here need not be.
 */
static void
test_dynsym_marks(void)
{
	struct zc_obj *object;
	struct session session;
	struct lk_symbol *ext;
	struct lk_symbol *own;

	/* ext is undefined and own is hidden. */
	object = assemble("\t.text\n\t.globl own\n\t.hidden own\nown:\tcall ext\n\tret\n");
	session_start(&session, LK_OUTPUT_SHARED);
	must_run(&session, &object, 1, STOP_SCAN);
	ext = lk_symbol_lookup(&session.ctx, "ext");
	own = lk_symbol_lookup(&session.ctx, "own");
	CHECK(ext != NULL && own != NULL);
	if (ext != NULL && own != NULL) {
		/* A PLT entry: always in the table (the name is the entry's reason to exist). */
		own->needs = 0;
		ext->needs = 0;
		lk_got_slot(&session.ctx, ext);
		lk_got_slot(&session.ctx, own);
		CHECK_U64(ext->needs & LK_NEED_DYNSYM, LK_NEED_DYNSYM);
		CHECK_U64(own->needs & LK_NEED_DYNSYM, 0);
		CHECK_U64(own->needs & LK_NEED_GOT, LK_NEED_GOT);
		ext->needs = 0;
		own->needs = 0;
		lk_tls_gd_slots(&session.ctx, ext);
		lk_tls_gd_slots(&session.ctx, own);
		CHECK_U64(ext->needs & LK_NEED_DYNSYM, LK_NEED_DYNSYM);
		CHECK_U64(own->needs & LK_NEED_DYNSYM, 0);
		CHECK_U64(own->needs & LK_NEED_TLS_GD, LK_NEED_TLS_GD);
		ext->needs = 0;
		own->needs = 0;
		lk_tls_ie_slot(&session.ctx, ext);
		lk_tls_ie_slot(&session.ctx, own);
		CHECK_U64(ext->needs & LK_NEED_DYNSYM, LK_NEED_DYNSYM);
		CHECK_U64(own->needs & LK_NEED_DYNSYM, 0);
		CHECK_U64(own->needs & LK_NEED_TLS_IE, LK_NEED_TLS_IE);
	}
	session_stop(&session);
	free_object(object);
}

/*
 * A position-independent executable that uses a thread-local variable it
 * does not define (found at run time): general-dynamic becomes an
 * initial-exec load from a slot, the call's relocation is dropped, and the
 * add's displacement is the distance from the end of the 16 bytes to the
 * slot.  Local-exec is refused, and so is the local-exec offset of a
 * name found at run time.
 */
static void
test_pic_tls_run_time_symbol(void)
{
	static const unsigned char head[12] = {
		0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00,
		0x48, 0x03, 0x05
	};
	struct zc_obj *object;
	struct session session;
	struct lk_output_section *got;
	struct lk_output_section *text;
	const struct lk_got_entry *entry;
	struct lk_symbol *ext;

	/* The variable is not in the object: the name is found at run time, whatever the object says of its type. */
	object = assemble("\t.text\n\t.globl _start\n_start:\t.byte 0x66\n\tleaq ext@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n");
	session_start(&session, LK_OUTPUT_PIE);
	session.skip_undefined_check = 1;
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.last_status == 0) {
		got = output_named(&session, ".got");
		text = output_named(&session, ".text");
		ext = lk_symbol_lookup(&session.ctx, "ext");
		CHECK(got != NULL && text != NULL && ext != NULL);
		if (got != NULL && text != NULL && ext != NULL) {
			/* One slot for the symbol's offset from the thread pointer; the call's relocation was consumed, so __tls_get_addr has no use. */
			CHECK_U64(got->size, 8);
			entry = zc_vec_at(&session.ctx.got, 0);
			CHECK_U64(entry->kind, LK_GOT_TLS_TPOFF);
			CHECK(entry->symbol == ext);
			CHECK_U64(lk_symbol_tls_ie_index(ext), 0);
			CHECK_U64(lk_symbol_tls_gd_index(ext), LK_NONE);
			CHECK_U64(lk_symbol_lookup(&session.ctx, "__tls_get_addr")->live_references, 0);
			CHECK_U64(session.ctx.plt.count, 0);

			/* The 16 bytes: the thread pointer load, then addq slot(%rip), %rax with the distance from the end (start + 16) to the slot. */
			CHECK_MEM(lk_image_at(&session.ctx, text->address), head, sizeof(head));
			CHECK_U64(image32(&session, text->address + 12), (uint32_t)(got->address - (text->address + 16U)));
		}
	}
	session_stop(&session);
	free_object(object);
}

/*
 * Absolute data words in a position-independent output that need no run-time
 * relocation: a word with no symbol (the addend), a word that is the
 * address of an absolute symbol, and a word that is a weak name nothing
 * defines (0 plus the addend) are written as they are and no relocation is made.
 */
static void
test_pic_abs64_plain(void)
{
	struct zc_obj *object;
	struct session session;
	uint32_t section;
	uint32_t symbol;
	uint64_t place;

	/* Three words: no symbol with an addend of 0x1234, the absolute symbol (value 0x77) plus 3, the weak name plus 5. */
	object = assemble("\t.text\n\t.globl _start\n_start:\tret\n\t.data\n\t.p2align 3\n\t.globl p\np:\t.quad 0\n\t.quad 0\n\t.quad 0\n");
	section = zc_obj_find_section(object, ".data");
	zc_obj_add_reloc(object, section, 0, ZC_R_X86_64_64, 0, 0x1234);
	symbol = zc_obj_add_symbol(object, "absolute", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x77, 0);
	zc_obj_add_reloc(object, section, 8, ZC_R_X86_64_64, symbol, 3);
	symbol = zc_obj_add_symbol(object, "weakname", ZC_STB_WEAK, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(object, section, 16, ZC_R_X86_64_64, symbol, 5);
	session_start(&session, LK_OUTPUT_PIE);
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.last_status == 0) {
		place = global_address(&session, "p");
		CHECK_U64(session.ctx.dyn_relocs.count, 0);
		CHECK_U64(session.ctx.dyn_reserved, 0);
		CHECK_U64(image64(&session, place), 0x1234);
		CHECK_U64(image64(&session, place + 8), 0x7a);
		CHECK_U64(image64(&session, place + 16), 5);
	}
	session_stop(&session);
	free_object(object);
}

/* Adds the slots of the fill test before the GOT is sized. */
static void
add_fill_slots(
	struct session *session)
{
	struct lk_got_entry *entry;

	/* An address slot of a, a zero word, a thread-pointer offset slot of the variable y. */
	entry = zc_vec_push(&session->ctx.got);
	entry->kind = LK_GOT_ADDRESS;
	entry->symbol = lk_symbol_lookup(&session->ctx, "a");
	entry = zc_vec_push(&session->ctx.got);
	entry->kind = LK_GOT_ZERO;
	entry->symbol = NULL;
	entry = zc_vec_push(&session->ctx.got);
	entry->kind = LK_GOT_TLS_TPOFF;
	entry->symbol = lk_symbol_lookup(&session->ctx, "y");
	session->ctx.got_referenced = 1;
}

/*
 * A GOT slot filled by the static fill from each kind it knows: an
 * address, a thread-pointer offset (a constant), and a zero word; and the
 * kinds a static link never makes are internal errors that are not tested
 * here.
 */
static void
test_got_fill_static(void)
{
	struct zc_obj *object;
	struct session session;
	struct lk_output_section *got;

	/* The slots are 8 bytes each; the first holds a's address, the second 0, the third -4 (y is at offset 4 of an 8-byte block). */
	object = assemble("\t.text\n\t.globl _start\n\t.globl a\n_start:\na:\tret\n" TDATA8);
	session_start(&session, LK_OUTPUT_EXEC);
	session.after_scan = add_fill_slots;
	must_run(&session, &object, 1, STOP_APPLY);
	if (session.last_status == 0) {
		got = output_named(&session, ".got");
		CHECK(got != NULL);
		if (got != NULL) {
			CHECK_U64(got->size, 24);
			CHECK_U64(image64(&session, got->address), global_address(&session, "a"));
			CHECK_U64(image64(&session, got->address + 8), 0);
			CHECK_U64(image64(&session, got->address + 16), (uint64_t)-4);
		}
	}
	session_stop(&session);
	free_object(object);
}

/*
 * A relocation against a symbol that lies in a section the output does not
 * keep and that is not discarded for a reason of its own (a debug section)
 * is refused as one into a discarded section is.
 */
static void
test_non_allocated_target(void)
{
	struct linked result;

	/* The label is in a debug section: no address. */
	link_text(&result, START_TEXT "\tret\n\t.section .debug_info,\"\",@progbits\ndbg:\t.quad 0\n\t.data\n\t.quad dbg\n");
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "reference to discarded section"));
	CHECK(contains(result.message, "a.o(.data+0x0)"));
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	const char *directory;
	int status;

	/* The output file of the static links. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(output_path, "%s/zcc-ldx64-%lu.out", directory, (unsigned long)getpid());

	/* Runs the tests in the order they are written. */
	test_pc32();
	test_plt32_local();
	test_plt32_against_section_symbol();
	test_abs64();
	test_32s_range();
	test_32_range();
	test_gotpcrel_static_slot();
	test_rex_gotpcrelx_relax();
	test_gotpcrelx_no_relax_option();
	test_gotpcrelx_not_relaxed();
	test_tls_le();
	test_tls_ie_to_le_mov();
	test_tls_ie_to_le_add();
	test_tls_ie_slot_static();
	test_tls_gd_to_le();
	test_tls_ld_to_le();
	test_bad_gd_sequence();
	test_unsupported_reloc();
	test_undefined_weak_pc32();
	test_undefined_reference();
	test_small_kinds();
	test_small_kind_ranges();
	test_pc8_range();
	test_got_relative();
	test_tls_kinds();
	test_pic_abs64();
	test_pic_refusals();
	test_pic_plt();
	test_pic_got_slot();
	test_pic_tls_shared();
	test_pic_tls_pie();
	test_no_symbol();
	test_reloc_outside_section();
	test_discarded_target();
	test_x64_helpers();
	test_x64_instruction_forms();
	test_reloc_services();
	test_got_prepare();
	test_tls_sequence_checks();
	test_gotpcrelx_decision();
	test_x64_decisions();
	test_stage_statuses();
	test_dynsym_marks();
	test_pic_tls_run_time_symbol();
	test_pic_abs64_plain();
	test_got_fill_static();
	test_non_allocated_target();
	test_static_hello_libc();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_x64");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
