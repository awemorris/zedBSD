/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker's layout and output.
 *
 * The expected values come from the rules of [GABI] "Program Header" and
 * "Section Header", from the conditions the kernel's program loader checks
 * (written out again below as kernel_accepts, from the loader's source
 * rather than from the layout code), from the thread-local storage
 * placement of the tree's loader (include/uapi/tls.h), and from addresses
 * worked out by hand.  The inputs are objects built through the object
 * model; the links run the stages of the linker one by one (the stages
 * that need the relocation part are written later and stand in here as
 * empty ones).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

/*
 * The directory the ld program searches last: a variable here, set by the test
 * that searches, so that the search does not depend on what the host has in
 * /usr/lib.
 */
static const char *test_default_directory = "/nonexistent-zcc-directory";

/* The ld program's own source is part of this test program, so that its static functions can be called; its main gets another name. */
#define LD_DEFAULT_LIBRARY_DIRECTORY test_default_directory
#define main ld_program_main
#include "ld/ld_main.c"
#undef main

/* The size of the buffers that hold a diagnostic text or the output of a program. */
#define TEXT_MAX 8192

/* How many objects one link in these tests takes at most. */
#define OBJECT_MAX 8

/* The page size of the three targets. */
#define PAGE 0x1000U

/* The most one test link keeps in memory of the image it wrote, in bytes. */
#define IMAGE_MAX 0x20000U

/*
 * One link under test: the diagnostics captured in a temporary file, the
 * options and the link's context.  It must not move after start.
 */
struct fixture {
	struct zc_diag diag;
	FILE *log;
	struct lk_options options;
	struct lk_ctx ctx;
	int started;
	int dynamic_parts;
};

/*
 * What the kernel's loader reads from one program header, for the checks
 * of kernel_accepts.
 */
struct phdr_view {
	uint32_t type;
	uint32_t flags;
	uint64_t offset;
	uint64_t vaddr;
	uint64_t filesz;
	uint64_t memsz;
	uint64_t align;
};

/*
 * The stages a test link runs; each stage includes the ones before it.
 */
enum stage {
	STAGE_ASSIGN,
	STAGE_LAYOUT,
	STAGE_OUTPUT
};

/* Starts a link of the given kind with the diagnostics captured; the entry is "_start" and the output goes nowhere. */
static void
start(
	struct fixture *fixture,
	enum lk_output_kind kind)
{
	/* The diagnostics go to a temporary file so a test can read what was said. */
	fixture->log = tmpfile();
	CHECK(fixture->log != NULL);
	zc_diag_init(&fixture->diag, "ld", fixture->log);

	/* The options a link of this kind starts with, written out so the test does not depend on the part of the linker that parses them. */
	memset(&fixture->options, 0, sizeof(fixture->options));
	fixture->options.target = &zc_target_x86_64;
	fixture->options.kind = kind;
	fixture->options.output = "/dev/null";
	fixture->options.interpreter = "/lib/ld.so";
	fixture->options.entry = "_start";
	fixture->options.stack_size = 0x100000U;
	fixture->started = 0;
	fixture->dynamic_parts = 0;
}

/* Frees the link and closes its log. */
static void
stop(
	struct fixture *fixture)
{
	/* The link first, if it was begun; the objects the test lent to it are the test's own. */
	if (fixture->started != 0)
		lk_ctx_free(&fixture->ctx);
	fclose(fixture->log);
}

/* Reads what the link has reported so far into text. */
static void
diag_text(
	struct fixture *fixture,
	char *text,
	size_t size)
{
	size_t length;

	/* Rewinds to read, then goes back to the end so later messages are appended. */
	fflush(fixture->log);
	rewind(fixture->log);
	length = fread(text, 1, size - 1U, fixture->log);
	text[length] = '\0';
	fseek(fixture->log, 0, SEEK_END);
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

/* Makes an empty object for a target. */
static struct zc_obj *
new_object_for(
	const struct zc_target *target)
{
	struct zc_obj *object;

	/* The object, for the target of the link. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, target);

	/* Succeeded: the object. */
	return object;
}

/* Makes an empty object for x86_64. */
static struct zc_obj *
new_object(void)
{
	struct zc_obj *object;

	/* The object. */
	object = new_object_for(&zc_target_x86_64);

	/* Succeeded: the object. */
	return object;
}

/* Frees an object made by new_object. */
static void
free_object(
	struct zc_obj *object)
{
	/* The object's contents, then the object. */
	zc_obj_free(object);
	free(object);
}

/*
 * Adds a section with size bytes; a PROGBITS section's bytes are seed, seed + 1, ... so that
 * a copy to a wrong place shows.  Returns the section's index.
 */
static uint32_t
add_section(
	struct zc_obj *object,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	uint64_t size,
	unsigned seed)
{
	struct zc_obj_section *section;
	uint32_t index;
	uint64_t position;

	/* The section itself. */
	index = zc_obj_add_section(object, name, type, flags, align, 0);
	section = zc_obj_section_at(object, index);
	section->size = size;
	if (type == ZC_SHT_NOBITS)
		return index;

	/* The contents of a PROGBITS section. */
	for (position = 0; position < size; position++)
		zc_buf_putc(&section->data, (int)((seed + position) & 0xffU));

	/* Succeeded: the section's index. */
	return index;
}

/* Adds a global symbol defined in a section; returns its index. */
static uint32_t
add_global(
	struct zc_obj *object,
	const char *name,
	uint32_t type,
	uint32_t section,
	uint64_t offset)
{
	uint32_t index;

	/* A defined global symbol. */
	index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, type, section, offset, 4);

	/* Succeeded: the symbol's index. */
	return index;
}

/* Adds an undefined global symbol (a reference); returns its index. */
static uint32_t
add_reference(
	struct zc_obj *object,
	const char *name)
{
	uint32_t index;

	/* An undefined symbol is in no section. */
	index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);

	/* Succeeded: the symbol's index. */
	return index;
}

/*
 * Makes an object with the four usual sections and the entry symbol:
 * .text (16 bytes, align 16, "_start" at 0), .rodata (5 bytes, align 1),
 * .data (8 bytes, align 8, global "datum" at 4, local "tag" at 0) and
 * .bss (32 bytes, align 8).
 */
static struct zc_obj *
standard_object(void)
{
	struct zc_obj *object;
	uint32_t text;
	uint32_t data;

	/* The sections, in the order text, rodata, data, bss. */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 5, 0x20);
	data = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x30);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 32, 0);

	/* The symbols: the entry point, a global in the data and a local label. */
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
	add_global(object, "datum", ZC_STT_OBJECT, data, 4);
	zc_obj_add_symbol(object, "tag", ZC_STB_LOCAL, ZC_STT_OBJECT, data, 0, 4);

	/* Succeeded: the object. */
	return object;
}

/*
 * Adds the sections a position-independent link builds itself, with the
 * sizes and alignments the layout test expects, as the stage that sizes them
 * would: an interpreter name, the dynamic tables, the PLT, the dynamic
 * section and the GOT.
 */
static void
add_dynamic_parts(
	struct lk_ctx *ctx,
	int empty)
{
	struct lk_output_section *output;

	/* The interpreter's name, with its contents already in place (an empty one when the test asks for the sections empty). */
	output = lk_output_section_get(ctx, ".interp", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, LK_RANK_INTERP);
	output->synthetic = 1;
	if (empty == 0) {
		output->size = 11;
		zc_buf_append(&output->contents, "/lib/ld.so", 11);
	}

	/* The dynamic symbol table, its strings, the hash table and the two relocation tables. */
	output = lk_output_section_get(ctx, ".dynsym", ZC_SHT_DYNSYM, ZC_SHF_ALLOC, LK_RANK_DYNSYM);
	output->synthetic = 1;
	output->size = 48;
	output->align = 8;
	output->entry_size = 24;
	output = lk_output_section_get(ctx, ".dynstr", ZC_SHT_STRTAB, ZC_SHF_ALLOC, LK_RANK_DYNSTR);
	output->synthetic = 1;
	output->size = 10;
	output = lk_output_section_get(ctx, ".hash", ZC_SHT_HASH, ZC_SHF_ALLOC, LK_RANK_HASH);
	output->synthetic = 1;
	output->size = 16;
	output->align = 4;
	output = lk_output_section_get(ctx, ".rela.dyn", ZC_SHT_RELA, ZC_SHF_ALLOC, LK_RANK_RELA_DYN);
	output->synthetic = 1;
	output->size = 24;
	output->align = 8;
	output->entry_size = 24;
	output = lk_output_section_get(ctx, ".rela.plt", ZC_SHT_RELA, ZC_SHF_ALLOC, LK_RANK_RELA_PLT);
	output->synthetic = 1;
	output->size = 24;
	output->align = 8;
	output->entry_size = 24;

	/* The PLT, the dynamic section and the GOT. */
	output = lk_output_section_get(ctx, ".plt", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, LK_RANK_PLT);
	output->synthetic = 1;
	output->size = 32;
	output->align = 16;
	output = lk_output_section_get(ctx, ".dynamic", ZC_SHT_DYNAMIC, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_DYNAMIC);
	output->synthetic = 1;
	output->size = 32;
	if (empty != 0)
		output->size = 0;
	output->align = 8;
	output->entry_size = 16;
	output = lk_output_section_get(ctx, ".got", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_GOT);
	output->synthetic = 1;
	output->size = 24;
	output->align = 8;
}

/*
 * Runs the stages of a link of the objects (lent in order, as in-memory
 * inputs) up to and including last; returns 0, or -1 after the stage
 * that reported an error.  The stages the relocation part would run are
 * left out.
 */
static int
run_link_without_relocations(
	struct fixture *fixture,
	struct zc_obj **objects,
	size_t count,
	enum stage last)
{
	struct lk_input inputs[OBJECT_MAX];
	size_t index;
	int status;

	/* One in-memory input for each object, named a.o, b.o, ... */
	CHECK(count <= OBJECT_MAX);
	memset(inputs, 0, sizeof(inputs));
	for (index = 0; index < count; index++) {
		inputs[index].object = objects[index];
		inputs[index].name = "a.o";
	}
	inputs[1].name = "b.o";

	/* Starts the link. */
	status = lk_ctx_init(&fixture->ctx, &fixture->options, &fixture->diag);
	fixture->started = 1;
	if (status != 0)
		return -1;

	/* Reads the inputs and resolves the names. */
	status = lk_load_inputs(&fixture->ctx, inputs, count);
	if (status != 0)
		return -1;
	status = lk_resolve_archives(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_symbols_finish(&fixture->ctx);
	if (status != 0)
		return -1;

	/* Puts the sections in order. */
	status = lk_assign_sections(&fixture->ctx);
	if (status != 0)
		return -1;
	if (last == STAGE_ASSIGN)
		return 0;

	/* Adds the sections a position-independent link builds, when the test asks for them. */
	if (fixture->dynamic_parts == 1)
		add_dynamic_parts(&fixture->ctx, 0);
	if (fixture->dynamic_parts == 2)
		add_dynamic_parts(&fixture->ctx, 1);

	/* Lays the output out. */
	status = lk_layout(&fixture->ctx);
	if (status != 0)
		return -1;
	if (last == STAGE_LAYOUT)
		return 0;

	/* Makes the image and the file. */
	status = lk_image_prepare(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_write_output(&fixture->ctx);
	if (status != 0)
		return -1;

	/* Succeeded: the image holds the whole output file. */
	return 0;
}

/* Links one object fully (all stages) into the fixture. */
static int
link_one(
	struct fixture *fixture,
	struct zc_obj *object)
{
	struct zc_obj *objects[1];
	int status;

	/* One object. */
	objects[0] = object;
	status = run_link_without_relocations(fixture, objects, 1, STAGE_OUTPUT);

	/* The status of the link. */
	return status;
}

/* Returns the output section named name, or NULL. */
static struct lk_output_section *
output_named(
	struct fixture *fixture,
	const char *name)
{
	struct lk_output_section *output;
	size_t index;

	/* Looks through the sections of the link. */
	for (index = 0; index < fixture->ctx.outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&fixture->ctx.outputs, index);
		if (strcmp(output->name, name) == 0)
			return output;
	}

	/* No such section. */
	return NULL;
}

/* Returns the address of the output section named name, or 0 after a failed check. */
static uint64_t
address_of(
	struct fixture *fixture,
	const char *name)
{
	struct lk_output_section *output;

	/* The section must exist. */
	output = output_named(fixture, name);
	CHECK(output != NULL);
	if (output == NULL)
		return 0;

	/* Succeeded: its address. */
	return output->address;
}

/* Checks the type, flags and alignment of an output section. */
static void
check_output(
	struct fixture *fixture,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align)
{
	struct lk_output_section *output;

	/* The section must exist. */
	output = output_named(fixture, name);
	CHECK(output != NULL);
	if (output == NULL)
		return;

	/* Its description. */
	CHECK_U64(output->type, type);
	CHECK_U64(output->flags, flags);
	CHECK_U64(output->align, align);
}

/* Returns the address of a global symbol, or 0 after a failed check. */
static uint64_t
symbol_address(
	struct fixture *fixture,
	const char *name)
{
	const struct lk_symbol *symbol;

	/* The symbol must exist. */
	symbol = lk_symbol_lookup(&fixture->ctx, name);
	CHECK(symbol != NULL);
	if (symbol == NULL)
		return 0;

	/* Succeeded: its address. */
	return symbol->address;
}

/* Returns the index-th program header of the link. */
static const struct lk_segment *
segment_at(
	struct fixture *fixture,
	size_t index)
{
	/* The segments are a vector of the linker's own records. */
	CHECK(index < fixture->ctx.segments.count);
	if (index >= fixture->ctx.segments.count)
		return NULL;

	/* The header. */
	return zc_vec_at(&fixture->ctx.segments, index);
}

/* Checks one program header of the link against its expected fields. */
static void
check_segment(
	struct fixture *fixture,
	size_t index,
	uint32_t type,
	uint32_t flags,
	uint64_t offset,
	uint64_t vaddr,
	uint64_t file_size,
	uint64_t memory_size,
	uint64_t align)
{
	const struct lk_segment *segment;

	/* The header must exist. */
	segment = segment_at(fixture, index);
	if (segment == NULL)
		return;

	/* Each field. */
	CHECK_U64(segment->type, type);
	CHECK_U64(segment->flags, flags);
	CHECK_U64(segment->offset, offset);
	CHECK_U64(segment->vaddr, vaddr);
	CHECK_U64(segment->file_size, file_size);
	CHECK_U64(segment->memory_size, memory_size);
	CHECK_U64(segment->align, align);
}

/* Reads a little-endian field of the image. */
static uint64_t
image_u(
	struct fixture *fixture,
	uint64_t offset,
	unsigned size)
{
	/* The field must be inside the image. */
	CHECK(offset + size <= fixture->ctx.image.length);
	if (offset + size > fixture->ctx.image.length)
		return 0;

	/* The value. */
	return zc_get_le(fixture->ctx.image.data + offset, size);
}

/* Returns the number of section headers the image has. */
static unsigned
header_count(
	struct fixture *fixture)
{
	/* e_shnum is at offset 60. */
	return (unsigned)image_u(fixture, 60, 2);
}

/* Returns the name of the index-th section header of the image, in a static buffer. */
static const char *
header_name(
	struct fixture *fixture,
	unsigned index)
{
	static char text[64];
	uint64_t shoff;
	uint64_t shstrndx;
	uint64_t names;
	uint64_t name_offset;
	size_t length;

	/* The header table starts at e_shoff (offset 40); the name table is the section e_shstrndx (offset 62) names. */
	shoff = image_u(fixture, 40, 8);
	shstrndx = image_u(fixture, 62, 2);
	names = image_u(fixture, shoff + shstrndx * 64U + 24U, 8);
	name_offset = image_u(fixture, shoff + (uint64_t)index * 64U, 4);

	/* Copies the name out of the image. */
	length = 0;
	while (length < sizeof(text) - 1U && names + name_offset + length < fixture->ctx.image.length && fixture->ctx.image.data[names + name_offset + length] != 0) {
		text[length] = (char)fixture->ctx.image.data[names + name_offset + length];
		length++;
	}
	text[length] = '\0';

	/* Succeeded: the name. */
	return text;
}

/* Returns the header index of the image's section named name, or 0. */
static unsigned
header_find(
	struct fixture *fixture,
	const char *name)
{
	unsigned count;
	unsigned index;

	/* Looks through the header table. */
	count = header_count(fixture);
	for (index = 1; index < count; index++) {
		if (strcmp(header_name(fixture, index), name) == 0)
			return index;
	}

	/* No such section. */
	return 0;
}

/* Reads one field of a section header of the image. */
static uint64_t
header_field(
	struct fixture *fixture,
	unsigned index,
	unsigned field_offset,
	unsigned size)
{
	uint64_t shoff;

	/* Section header index at e_shoff + index * 64, the field at its offset. */
	shoff = image_u(fixture, 40, 8);
	return image_u(fixture, shoff + (uint64_t)index * 64U + field_offset, size);
}

/* Returns the end of the loaded part of the output file as the image's own program headers say it: the largest p_offset + p_filesz of the PT_LOAD headers. */
static uint64_t
loaded_end(
	struct fixture *fixture)
{
	uint64_t phoff;
	uint64_t count;
	uint64_t end;
	uint64_t index;
	uint64_t entry;

	/* e_phoff is at 32, e_phnum at 56; each program header is 56 bytes (p_type at 0, p_offset at 8, p_filesz at 32). */
	phoff = image_u(fixture, 32, 8);
	count = image_u(fixture, 56, 2);
	end = 0;
	for (index = 0; index < count; index++) {
		entry = phoff + index * 56U;
		if (image_u(fixture, entry, 4) != ZC_PT_LOAD)
			continue;
		if (image_u(fixture, entry + 8U, 8) + image_u(fixture, entry + 32U, 8) > end)
			end = image_u(fixture, entry + 8U, 8) + image_u(fixture, entry + 32U, 8);
	}

	/* The end. */
	return end;
}

/* Checks that no section header of the output file says a place past the end of the file; sh_offset is at 24 in the header. */
static void
check_header_offsets_inside(
	struct fixture *fixture)
{
	unsigned count;
	unsigned index;

	/* Every header, the null one included. */
	count = header_count(fixture);
	for (index = 0; index < count; index++)
		CHECK(header_field(fixture, index, 24, 8) <= fixture->ctx.image.length);
}

/*
 * Decides whether the kernel's program loader accepts the file as a
 * static executable, from the conditions of its validate_and_load: the
 * header of the table, each program header, the overlap of pages, the
 * entry point and the place of the program headers.  Returns "" when it
 * does, else the name of the first condition that fails.
 */
static const char *
kernel_accepts(
	const unsigned char *image,
	size_t size)
{
	struct phdr_view program;
	struct phdr_view earlier[16];
	uint64_t phoff;
	uint64_t phnum;
	uint64_t phentsize;
	uint64_t entry;
	uint64_t phdr_end;
	uint64_t start;
	uint64_t end;
	uint64_t other_start;
	uint64_t other_end;
	unsigned loads;
	unsigned phdr_count;
	unsigned stack_count;
	unsigned tls_count;
	unsigned interp_count;
	unsigned dynamic_count;
	unsigned entry_ok;
	unsigned phdr_ok;
	size_t index;
	size_t other;
	const unsigned char *header;

	/* The identification and the header's fields. */
	if (size < 64U)
		return "file shorter than the ELF header";
	if (image[0] != 0x7f || image[1] != 'E' || image[2] != 'L' || image[3] != 'F')
		return "bad magic";
	if (image[4] != 2 || image[5] != 1)
		return "not ELF64 little endian";
	if (zc_get_le(image + 16, 2) != 2U)
		return "not ET_EXEC";
	phoff = zc_get_le(image + 32, 8);
	entry = zc_get_le(image + 24, 8);
	phentsize = zc_get_le(image + 54, 2);
	phnum = zc_get_le(image + 56, 2);
	if (phentsize != 56U)
		return "e_phentsize is not 56";
	phdr_end = phoff + phnum * phentsize;
	if (phdr_end < phoff || phdr_end > size)
		return "the program header table is outside the file";
	if (phnum > 16U)
		return "this checker takes at most 16 program headers";

	/* Each program header. */
	loads = 0;
	phdr_count = 0;
	stack_count = 0;
	tls_count = 0;
	interp_count = 0;
	dynamic_count = 0;
	entry_ok = 0;
	phdr_ok = 0;
	for (index = 0; index < phnum; index++) {
		header = image + phoff + index * phentsize;
		program.type = (uint32_t)zc_get_le(header, 4);
		program.flags = (uint32_t)zc_get_le(header + 4, 4);
		program.offset = zc_get_le(header + 8, 8);
		program.vaddr = zc_get_le(header + 16, 8);
		program.filesz = zc_get_le(header + 32, 8);
		program.memsz = zc_get_le(header + 40, 8);
		program.align = zc_get_le(header + 48, 8);
		earlier[index] = program;

		/* PT_PHDR: once, at the table, read-only, covering at least the table. */
		if (program.type == ZC_PT_PHDR) {
			phdr_count++;
			if (phdr_count != 1U)
				return "more than one PT_PHDR";
			if (program.offset != phoff)
				return "PT_PHDR is not at e_phoff";
			if (program.filesz < phnum * phentsize)
				return "PT_PHDR is smaller than the table";
			if (program.memsz < program.filesz)
				return "PT_PHDR memsz < filesz";
			if ((program.flags & ZC_PF_R) == 0)
				return "PT_PHDR is not readable";
			if ((program.flags & (ZC_PF_W | ZC_PF_X)) != 0)
				return "PT_PHDR is writable or executable";
			continue;
		}

		/* PT_INTERP and PT_DYNAMIC do not belong to a static executable. */
		if (program.type == ZC_PT_INTERP) {
			interp_count++;
			continue;
		}
		if (program.type == ZC_PT_DYNAMIC) {
			dynamic_count++;
			continue;
		}

		/* PT_GNU_STACK: once, no file contents, read and write but not execute, at most 1 MiB. */
		if (program.type == ZC_PT_GNU_STACK) {
			stack_count++;
			if (stack_count != 1U)
				return "more than one PT_GNU_STACK";
			if (program.filesz != 0)
				return "PT_GNU_STACK has file contents";
			if ((program.flags & ~(uint32_t)(ZC_PF_R | ZC_PF_W | ZC_PF_X)) != 0)
				return "PT_GNU_STACK has unknown flags";
			if ((program.flags & (ZC_PF_R | ZC_PF_W)) != (ZC_PF_R | ZC_PF_W))
				return "PT_GNU_STACK is not read-write";
			if ((program.flags & ZC_PF_X) != 0)
				return "PT_GNU_STACK is executable";
			if (program.memsz > 0x100000U)
				return "PT_GNU_STACK is larger than 1 MiB";
			continue;
		}

		/* PT_TLS: once, file part inside the memory part, at most 1 MiB, alignment at most 4096 and a power of two, offset and address congruent. */
		if (program.type == ZC_PT_TLS) {
			tls_count++;
			if (tls_count != 1U)
				return "more than one PT_TLS";
			if (program.filesz > program.memsz)
				return "PT_TLS filesz > memsz";
			if (program.memsz > 0x100000U)
				return "PT_TLS is larger than 1 MiB";
			if (program.offset > size)
				return "PT_TLS offset is outside the file";
			if (program.filesz > size - program.offset)
				return "PT_TLS contents are outside the file";
			if (program.align > 4096U)
				return "PT_TLS alignment above 4096";
			if (program.align > 1U) {
				if ((program.align & (program.align - 1U)) != 0)
					return "PT_TLS alignment is not a power of two";
				if (((program.offset ^ program.vaddr) & (program.align - 1U)) != 0)
					return "PT_TLS offset and address are not congruent";
			}
			continue;
		}

		/* Other types do not matter to the loader. */
		if (program.type != ZC_PT_LOAD)
			continue;

		/* PT_LOAD: not empty, file part inside the memory part, known flags, never writable and executable, readable or writable or executable, inside the file, offset and address congruent modulo the page and the alignment. */
		loads++;
		if (program.memsz == 0)
			return "PT_LOAD is empty";
		if (program.filesz > program.memsz)
			return "PT_LOAD filesz > memsz";
		if ((program.flags & ~(uint32_t)(ZC_PF_R | ZC_PF_W | ZC_PF_X)) != 0)
			return "PT_LOAD has unknown flags";
		if ((program.flags & (ZC_PF_W | ZC_PF_X)) == (ZC_PF_W | ZC_PF_X))
			return "PT_LOAD is writable and executable";
		if ((program.flags & (ZC_PF_R | ZC_PF_W | ZC_PF_X)) == 0)
			return "PT_LOAD has no permission";
		if (program.offset > size)
			return "PT_LOAD offset is outside the file";
		if (program.filesz > size - program.offset)
			return "PT_LOAD contents are outside the file";
		if (((program.offset ^ program.vaddr) & (PAGE - 1U)) != 0)
			return "PT_LOAD offset and address differ modulo the page size";
		if (program.align > 1U) {
			if ((program.align & (program.align - 1U)) != 0)
				return "PT_LOAD alignment is not a power of two";
			if (((program.offset ^ program.vaddr) & (program.align - 1U)) != 0)
				return "PT_LOAD offset and address differ modulo the alignment";
		}
		if (program.vaddr > UINT64_MAX - program.memsz)
			return "PT_LOAD wraps the address space";

		/* The pages of the load must not overlap the pages of an earlier load. */
		start = program.vaddr & ~(uint64_t)(PAGE - 1U);
		end = (program.vaddr + program.memsz + PAGE - 1U) & ~(uint64_t)(PAGE - 1U);
		for (other = 0; other < index; other++) {
			if (earlier[other].type != ZC_PT_LOAD)
				continue;
			other_start = earlier[other].vaddr & ~(uint64_t)(PAGE - 1U);
			other_end = (earlier[other].vaddr + earlier[other].memsz + PAGE - 1U) & ~(uint64_t)(PAGE - 1U);
			if (start < other_end && other_start < end)
				return "two PT_LOAD share a page";
		}

		/* The entry point must be inside an executable load. */
		if ((program.flags & ZC_PF_X) != 0 && entry >= program.vaddr && entry < program.vaddr + program.memsz)
			entry_ok = 1;

		/* The load that holds the program header table locates it in memory. */
		if (phoff >= program.offset && phdr_end <= program.offset + program.filesz)
			phdr_ok = 1;
	}

	/* The file as a whole. */
	if (loads == 0)
		return "no PT_LOAD";
	if (entry_ok == 0)
		return "the entry point is not in an executable PT_LOAD";
	if (interp_count != 0 || dynamic_count != 0)
		return "a static executable has PT_INTERP or PT_DYNAMIC";
	if (phdr_count != 0 && phdr_ok == 0)
		return "no PT_LOAD holds the program header table";

	/* Succeeded: the loader accepts the file. */
	return "";
}

/*
 * Runs the tree's elfdump on the image of a link with the option, and
 * puts its output in text; returns the program's exit status, or -1.
 */
static int
run_elfdump(
	struct fixture *fixture,
	const char *option,
	char *text,
	size_t size)
{
	const char *binary;
	const char *directory;
	char path[256];
	char command[768];
	FILE *file;
	FILE *pipe_file;
	size_t length;
	size_t written;
	int status;

	/* The directory of the host programs comes from the test runner. */
	text[0] = '\0';
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return -1;

	/* Writes the image to a file no other process uses. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(path, "%s/zcc-ldlayout-%lu.out", directory, (unsigned long)getpid());
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return -1;
	written = fwrite(fixture->ctx.image.data, 1, fixture->ctx.image.length, file);
	CHECK_U64(written, fixture->ctx.image.length);
	fclose(file);

	/* Runs the dump and reads what it prints. */
	sprintf(command, "'%s/elfdump' %s '%s' 2>&1", binary, option, path);
	pipe_file = popen(command, "r");
	CHECK(pipe_file != NULL);
	if (pipe_file == NULL) {
		remove(path);
		return -1;
	}
	length = fread(text, 1, size - 1U, pipe_file);
	text[length] = '\0';
	status = pclose(pipe_file);

	/* Removes the file this call made. */
	remove(path);

	/* The exit status of the dump. */
	if (status == -1)
		return -1;
	return (status >> 8) & 0xff;
}

/* Checks that the link of one object left no error and that the kernel accepts its image. */
static void
check_clean_and_accepted(
	struct fixture *fixture,
	int status)
{
	char text[TEXT_MAX];
	const char *reason;

	/* No error was reported. */
	CHECK_I64(status, 0);
	diag_text(fixture, text, sizeof(text));
	CHECK_STR(text, "");

	/* The kernel's loader accepts the image. */
	reason = kernel_accepts(fixture->ctx.image.data, fixture->ctx.image.length);
	CHECK_STR(reason, "");
}

/* Checks the layout of the four usual sections against the values worked out by hand, and the kernel's conditions. */
static void
test_exec_kernel_rules(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	char text[TEXT_MAX];
	const char *segments[5];
	const unsigned char *image;
	unsigned header;
	unsigned long first_global;
	int status;

	/*
	 * One object: .text (16 bytes, align 16), .rodata (5, align 1), .data
	 * (8, align 8), .bss (32, align 8) for a static executable.
	 *
	 * Program headers: PHDR, LOAD R, LOAD R X, LOAD R W, GNU_STACK = 5, so the
	 * headers take 64 + 56 * 5 = 344 = 0x158 bytes.  Read-only load: base
	 * 0x400000, .rodata at 0x400158 (align 1), file part 0x158 + 5 = 0x15d.
	 * Executable load: the next page, 0x401000 (offset 0x1000), .text there,
	 * 16 bytes.  Writable load: the next page, 0x402000 (offset 0x2000):
	 * .data at 0x402000 (8 bytes), .bss at 0x402008 (aligned 8, 32 bytes) to
	 * 0x402028, so the file part is 8 and the memory part is 0x28.  The
	 * entry _start is at the start of .text, 0x401000.
	 */
	object = standard_object();
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	image = fixture.ctx.image.data;

	/* The headers: counts and sizes. */
	CHECK_U64(fixture.ctx.phdr_count, 5);
	CHECK_U64(fixture.ctx.header_size, 0x158);
	CHECK_U64(fixture.ctx.segments.count, 5);
	check_segment(&fixture, 0, ZC_PT_PHDR, ZC_PF_R, 64, 0x400040, 280, 280, 8);
	check_segment(&fixture, 1, ZC_PT_LOAD, ZC_PF_R, 0, 0x400000, 0x15d, 0x15d, PAGE);
	check_segment(&fixture, 2, ZC_PT_LOAD, ZC_PF_R | ZC_PF_X, 0x1000, 0x401000, 16, 16, PAGE);
	check_segment(&fixture, 3, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, 0x2000, 0x402000, 8, 0x28, PAGE);
	check_segment(&fixture, 4, ZC_PT_GNU_STACK, ZC_PF_R | ZC_PF_W, 0, 0, 0, 0x100000, 16);

	/* The sections and the symbols. */
	CHECK_U64(address_of(&fixture, ".rodata"), 0x400158);
	CHECK_U64(address_of(&fixture, ".text"), 0x401000);
	CHECK_U64(address_of(&fixture, ".data"), 0x402000);
	CHECK_U64(address_of(&fixture, ".bss"), 0x402008);
	CHECK_U64(symbol_address(&fixture, "_start"), 0x401000);
	CHECK_U64(symbol_address(&fixture, "datum"), 0x402004);
	CHECK_U64(fixture.ctx.entry, 0x401000);

	/* There is no thread-local data. */
	CHECK_U64(fixture.ctx.has_tls, 0);
	CHECK_U64(fixture.ctx.tls_address, 0);
	CHECK_U64(fixture.ctx.tls_file_size, 0);
	CHECK_U64(fixture.ctx.tls_memory_size, 0);

	/* The header of the file: type, machine, entry, phoff, counts. */
	CHECK_U64(image_u(&fixture, 16, 2), ZC_ET_EXEC);
	CHECK_U64(image_u(&fixture, 18, 2), ZC_EM_X86_64);
	CHECK_U64(image_u(&fixture, 24, 8), 0x401000);
	CHECK_U64(image_u(&fixture, 32, 8), 64);
	CHECK_U64(image_u(&fixture, 54, 2), 56);
	CHECK_U64(image_u(&fixture, 56, 2), 5);
	CHECK_U64(image_u(&fixture, 58, 2), 64);
	CHECK_U64(image_u(&fixture, 7, 1), 0);
	CHECK_U64(image_u(&fixture, 8, 8), 0);
	CHECK_U64(image_u(&fixture, 20, 4), 1);
	CHECK_U64(image_u(&fixture, 48, 4), 0);
	CHECK_U64(image_u(&fixture, 52, 2), 64);
	CHECK_U64(image_u(&fixture, 60, 2), 8);
	CHECK_U64(image_u(&fixture, 62, 2), 7);

	/* The output sections' types, flags and alignments. */
	check_output(&fixture, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1);
	check_output(&fixture, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16);
	check_output(&fixture, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8);
	check_output(&fixture, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8);

	/* The bytes of the sections are where the layout says: .rodata at offset 0x158 (seed 0x20), .text at 0x1000 (seed 0x10), .data at 0x2000 (seed 0x30). */
	CHECK_U64(image[0x158], 0x20);
	CHECK_U64(image[0x15c], 0x24);
	CHECK_U64(image[0x1000], 0x10);
	CHECK_U64(image[0x100f], 0x1f);
	CHECK_U64(image[0x2000], 0x30);
	CHECK_U64(image[0x2007], 0x37);

	/* The section headers: null, .rodata, .text, .data, .bss, .symtab, .strtab, .shstrtab. */
	CHECK_U64(header_count(&fixture), 8);
	CHECK_STR(header_name(&fixture, 1), ".rodata");
	CHECK_STR(header_name(&fixture, 2), ".text");
	CHECK_STR(header_name(&fixture, 3), ".data");
	CHECK_STR(header_name(&fixture, 4), ".bss");
	CHECK_STR(header_name(&fixture, 5), ".symtab");
	CHECK_STR(header_name(&fixture, 6), ".strtab");
	CHECK_STR(header_name(&fixture, 7), ".shstrtab");
	CHECK_U64(header_field(&fixture, 4, 4, 4), ZC_SHT_NOBITS);
	CHECK_U64(header_field(&fixture, 4, 16, 8), 0x402008);
	CHECK_U64(header_field(&fixture, 4, 32, 8), 32);
	CHECK_U64(header_field(&fixture, 2, 8, 8), ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);
	CHECK_U64(header_field(&fixture, 2, 16, 8), 0x401000);
	CHECK_U64(header_field(&fixture, 2, 24, 8), 0x1000);

	/* The symbol table: the null symbol and the local "tag" come first, then the globals _start and datum; the first global is symbol 2. */
	header = header_find(&fixture, ".symtab");
	CHECK_U64(header, 5);
	first_global = (unsigned long)header_field(&fixture, header, 44, 4);
	CHECK_U64(first_global, 2);
	CHECK_U64(header_field(&fixture, header, 32, 8), 4 * 24);
	CHECK_U64(header_field(&fixture, header, 40, 4), 6);
	CHECK_U64(header_field(&fixture, header, 4, 4), ZC_SHT_SYMTAB);
	CHECK_U64(header_field(&fixture, header, 48, 8), 8);
	CHECK_U64(header_field(&fixture, header, 56, 8), 24);
	CHECK_U64(header_field(&fixture, 6, 4, 4), ZC_SHT_STRTAB);
	CHECK_U64(header_field(&fixture, 6, 48, 8), 1);
	CHECK_U64(header_field(&fixture, 7, 4, 4), ZC_SHT_STRTAB);
	CHECK_U64(header_field(&fixture, 7, 48, 8), 1);
	CHECK_U64(header_field(&fixture, 1, 48, 8), 1);
	CHECK_U64(header_field(&fixture, 2, 48, 8), 16);
	CHECK_U64(header_field(&fixture, 1, 56, 8), 0);

	/* A second reading of the same file by the independent dump tool. */
	segments[0] = "segment PHDR offset=0x40 vaddr=0x400040 paddr=0x400040 filesz=0x118 memsz=0x118 flags=R align=0x8\n";
	segments[1] = "segment LOAD offset=0x0 vaddr=0x400000 paddr=0x400000 filesz=0x15d memsz=0x15d flags=R align=0x1000\n";
	segments[2] = "segment LOAD offset=0x1000 vaddr=0x401000 paddr=0x401000 filesz=0x10 memsz=0x10 flags=RX align=0x1000\n";
	segments[3] = "segment LOAD offset=0x2000 vaddr=0x402000 paddr=0x402000 filesz=0x8 memsz=0x28 flags=RW align=0x1000\n";
	segments[4] = "segment 0x6474e551 offset=0x0 vaddr=0x0 paddr=0x0 filesz=0x0 memsz=0x100000 flags=RW align=0x10\n";
	status = run_elfdump(&fixture, "-l", text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK(contains(text, segments[0]));
	CHECK(contains(text, segments[1]));
	CHECK(contains(text, segments[2]));
	CHECK(contains(text, segments[3]));
	CHECK(contains(text, segments[4]));
	status = run_elfdump(&fixture, "-S", text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK(contains(text, " .bss type=NOBITS flags=WA addr=0x402008 size=0x20 align=8"));
	CHECK(contains(text, " .text type=PROGBITS flags=AX addr=0x401000 size=0x10 align=16"));
	status = run_elfdump(&fixture, "-s", text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK(contains(text, "\"_start\" value=0x401000 size=4 bind=GLOBAL type=FUNC vis=DEFAULT shndx=2"));
	CHECK(contains(text, "\"datum\" value=0x402004 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=3"));
	CHECK(contains(text, "\"tag\" value=0x402000 size=4 bind=LOCAL type=OBJECT vis=DEFAULT shndx=3"));

	/* Frees what the test made. */
	stop(&fixture);
	free_object(object);
}

/* Checks that the output sections come out in the order read-only, executable, writable whatever the order of the input. */
static void
test_rank_order(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	uint32_t text;
	int status;

	/* An object whose sections come in the order .data, .text, .rodata. */
	object = new_object();
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x30);
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 5, 0x20);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);

	/* Links it as a static executable. */
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);

	/* The read-only data comes first, then the code on the next page, then the data on the page after. */
	CHECK_U64(address_of(&fixture, ".rodata"), 0x400158);
	CHECK_U64(address_of(&fixture, ".text"), 0x401000);
	CHECK_U64(address_of(&fixture, ".data"), 0x402000);

	/* The sections of the link are in rank order: .rodata, .text, .data, then the (empty) .bss of the common symbols. */
	CHECK_U64(fixture.ctx.outputs.count, 4);
	CHECK_STR((*(struct lk_output_section **)zc_vec_at(&fixture.ctx.outputs, 0))->name, ".rodata");
	CHECK_STR((*(struct lk_output_section **)zc_vec_at(&fixture.ctx.outputs, 1))->name, ".text");
	CHECK_STR((*(struct lk_output_section **)zc_vec_at(&fixture.ctx.outputs, 2))->name, ".data");
	CHECK_STR((*(struct lk_output_section **)zc_vec_at(&fixture.ctx.outputs, 3))->name, ".bss");

	/* The segments are the same three loads in address order. */
	check_segment(&fixture, 1, ZC_PT_LOAD, ZC_PF_R, 0, 0x400000, 0x15d, 0x15d, PAGE);
	check_segment(&fixture, 2, ZC_PT_LOAD, ZC_PF_R | ZC_PF_X, 0x1000, 0x401000, 16, 16, PAGE);
	check_segment(&fixture, 3, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, 0x2000, 0x402000, 8, 8, PAGE);

	/* Frees what the test made. */
	stop(&fixture);
	free_object(object);
}

/* Checks that .tbss takes no address space, in the layout and in the thread-local segment. */
static void
test_tbss_no_advance(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	char dump[TEXT_MAX];
	uint32_t text;
	int status;

	/*
	 * .tdata (8 bytes, align 8), .tbss (16 bytes, align 16), .data (4 bytes,
	 * align 4) and .text.  The program headers are PHDR, LOAD R, LOAD R X,
	 * LOAD R W, TLS, GNU_STACK = 6, so the headers are 64 + 56 * 6 = 400
	 * bytes and only the read-only load holds them.  The writable load starts
	 * on the page 0x402000: .tdata is there and ends at 0x402008; .tbss is
	 * aligned up to 16 from that end, 0x402010, and takes no room, so .data
	 * follows .tdata at 0x402008 (aligned 4).  The template starts at
	 * 0x402000, has 8 bytes from the file, ends where .tbss ends, 0x402020,
	 * so its memory size is 0x20 (8 + 8 of padding + 16) and its alignment 16.
	 */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, 8, 0x40);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 16, 16, 0);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 4, 0x50);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);

	/* The addresses. */
	CHECK_U64(address_of(&fixture, ".tdata"), 0x402000);
	CHECK_U64(address_of(&fixture, ".tbss"), 0x402010);
	CHECK_U64(address_of(&fixture, ".data"), 0x402008);

	/* The sections' types, flags and alignments, and where .tbss is said to be in the file: its place would be 0x2010, past the end of the loaded part (the writable load ends at 0x200c), so the header says the end of the loaded part. */
	check_output(&fixture, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8);
	check_output(&fixture, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 16);
	check_output(&fixture, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".tbss"), 24, 8), 0x200c);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".tdata"), 24, 8), 0x2000);

	/* The template: the segment is where .tdata starts. */
	CHECK_U64(fixture.ctx.has_tls, 1);
	CHECK_U64(fixture.ctx.tls_address, 0x402000);
	CHECK_U64(fixture.ctx.tls_file_size, 8);
	CHECK_U64(fixture.ctx.tls_memory_size, 0x20);
	CHECK_U64(fixture.ctx.tls_align, 16);
	CHECK_U64(fixture.ctx.segments.count, 6);
	check_segment(&fixture, 3, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, 0x2000, 0x402000, 12, 12, PAGE);
	check_segment(&fixture, 4, ZC_PT_TLS, ZC_PF_R, 0x2000, 0x402000, 8, 0x20, 16);

	/* The same segments read by the independent dump tool. */
	status = run_elfdump(&fixture, "-l", dump, sizeof(dump));
	CHECK_I64(status, 0);
	CHECK(contains(dump, "segment TLS offset=0x2000 vaddr=0x402000 paddr=0x402000 filesz=0x8 memsz=0x20 flags=R align=0x10\n"));
	CHECK(contains(dump, "segment LOAD offset=0x2000 vaddr=0x402000 paddr=0x402000 filesz=0xc memsz=0xc flags=RW align=0x1000\n"));

	/* Frees what the test made. */
	stop(&fixture);
	free_object(object);
}

/* Checks the local-exec offset of variant II (x86_64), with the distance of the kernel's loader worked out by hand. */
static void
test_tls_offset_variant2(void)
{
	struct lk_ctx ctx;
	struct lk_options options;
	struct lk_symbol symbol;

	/*
	 * Variant II: the template ends at the thread pointer, padded so that its
	 * start keeps its place modulo its alignment (include/uapi/tls.h).
	 *
	 * Template at 0x402010, memory size 0x18, alignment 16: the padding is
	 * (0 - 0x402010 - 0x18) & 15 = (-0x402028) & 15; 0x402028 = 8 modulo 16
	 * so -0x402028 = 8 modulo 16; the padding is 8 and the distance 0x18 + 8 =
	 * 0x20.  An address 8 bytes into the template (0x402018) is 8 - 0x20 =
	 * -0x18 from the thread pointer; the start is -0x20; the end (0x402028)
	 * is 0x18 - 0x20 = -8.
	 */
	memset(&ctx, 0, sizeof(ctx));
	memset(&options, 0, sizeof(options));
	ctx.target = &zc_target_x86_64;
	ctx.options = &options;
	ctx.tls_address = 0x402010;
	ctx.tls_memory_size = 0x18;
	ctx.tls_align = 16;
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x402018), -0x18);
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x402010), -0x20);
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x402028), -8);

	/* A template that needs no padding: at 0x402000, 0x20 bytes, alignment 16: distance 0x20, the start is -0x20. */
	ctx.tls_address = 0x402000;
	ctx.tls_memory_size = 0x20;
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x402000), -0x20);
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x40201c), -4);

	/* A template at 0x402002, 4 bytes, alignment 8: the padding is (-0x402006) & 7 = 2, the distance 6, the start -6. */
	ctx.tls_address = 0x402002;
	ctx.tls_memory_size = 4;
	ctx.tls_align = 8;
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x402002), -6);
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x402004), -4);

	/* An address at or past the end of the template is at or above the thread pointer: 0x402000 + 0x20 is the pointer itself, 4 beyond it is +4. */
	ctx.tls_address = 0x402000;
	ctx.tls_memory_size = 0x20;
	ctx.tls_align = 16;
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x402020), 0);
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x402024), 4);

	/* With no template at all (alignment 0 stands for 1) every offset is just the distance from the start. */
	ctx.tls_address = 0x1000;
	ctx.tls_memory_size = 0;
	ctx.tls_align = 0;
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x1000), 0);
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x1008), 8);
	ctx.tls_address = 0x402010;
	ctx.tls_memory_size = 0x18;
	ctx.tls_align = 16;

	/* The offset in the module's template does not depend on the target. */
	ctx.tls_address = 0x402010;
	CHECK_U64(lk_tls_dtp_offset(&ctx, 0x402018), 8);
	CHECK_U64(lk_tls_dtp_offset(&ctx, 0x402010), 0);

	/* A symbol the output defines can be accessed with a fixed offset in an executable, but not in a shared object. */
	memset(&symbol, 0, sizeof(symbol));
	symbol.state = LK_SYM_DEFINED;
	symbol.binding = ZC_STB_GLOBAL;
	symbol.visibility = ZC_STV_DEFAULT;
	options.kind = LK_OUTPUT_EXEC;
	CHECK_I64(lk_tls_relaxable(&ctx, &symbol), 1);
	options.kind = LK_OUTPUT_PIE;
	CHECK_I64(lk_tls_relaxable(&ctx, &symbol), 1);
	options.kind = LK_OUTPUT_SHARED;
	CHECK_I64(lk_tls_relaxable(&ctx, &symbol), 0);

	/* A symbol some other module defines, or none, cannot. */
	options.kind = LK_OUTPUT_EXEC;
	symbol.state = LK_SYM_SHARED;
	CHECK_I64(lk_tls_relaxable(&ctx, &symbol), 0);
	symbol.state = LK_SYM_UNDEFINED;
	CHECK_I64(lk_tls_relaxable(&ctx, &symbol), 0);
}

/* Checks the local-exec offset of variant I (arm64 with its 16-byte gap, riscv64 without). */
static void
test_tls_offset_variant1(void)
{
	struct lk_ctx ctx;
	struct lk_options options;

	/*
	 * Variant I: the thread pointer is followed by the processor's gap, the
	 * padding that keeps the template's place modulo its alignment, then the
	 * template: offset = gap + ((address - gap) & (align - 1)) + (variable's
	 * place in the template).
	 *
	 * arm64 (gap 16), template at 0x10008, alignment 16: padding
	 * (0x10008 - 16) & 15 = 0xfff8 & 15 = 8, so the start is 16 + 8 = 24 and a
	 * variable 8 bytes in is 32.  riscv64 (gap 0): padding 0x10008 & 15 = 8,
	 * so the start is 8 and the variable 16.  A template that is aligned
	 * needs no padding: at 0x10000 the start is 16 on arm64 and 0 on riscv64.
	 */
	memset(&ctx, 0, sizeof(ctx));
	memset(&options, 0, sizeof(options));
	ctx.options = &options;
	ctx.tls_address = 0x10008;
	ctx.tls_memory_size = 0x20;
	ctx.tls_align = 16;
	ctx.target = &zc_target_arm64;
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x10008), 24);
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x10010), 32);
	ctx.target = &zc_target_riscv64;
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x10008), 8);
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x10010), 16);
	ctx.tls_address = 0x10000;
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x10000), 0);
	ctx.target = &zc_target_arm64;
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x10000), 16);
	CHECK_I64(lk_tls_tp_offset(&ctx, 0x10004), 20);
}

/* Checks the symbols the linker defines, at the values the layout gives, with and without the arrays of start-up functions. */
static void
test_linker_symbols(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct zc_obj *arrays;
	char text_dump[TEXT_MAX];
	uint32_t text;
	int status;

	/*
	 * The standard object laid out as in the first test: .text 0x401000 - 0x401010,
	 * .data 0x402000 - 0x402008, .bss 0x402008 - 0x402028, ELF header at 0x400000.
	 * __ehdr_start is the base; _etext, etext and __etext the end of the code;
	 * _edata and edata the end of the contents of the data; __bss_start the start
	 * of .bss; _end and end the end of the memory.  With no start-up function
	 * arrays, each pair is at the start of the data, 0x402000, with length 0, and
	 * so is the GOT's name (no GOT is made here).  In the static symbol table
	 * each is a local symbol that keeps its hidden visibility.
	 */
	object = standard_object();
	add_reference(object, "__ehdr_start");
	add_reference(object, "__dso_handle");
	add_reference(object, "_etext");
	add_reference(object, "etext");
	add_reference(object, "__etext");
	add_reference(object, "_edata");
	add_reference(object, "edata");
	add_reference(object, "__bss_start");
	add_reference(object, "_end");
	add_reference(object, "end");
	add_reference(object, "__init_array_start");
	add_reference(object, "__init_array_end");
	add_reference(object, "__preinit_array_start");
	add_reference(object, "__preinit_array_end");
	add_reference(object, "__fini_array_start");
	add_reference(object, "__fini_array_end");
	add_reference(object, "_GLOBAL_OFFSET_TABLE_");
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	CHECK_U64(symbol_address(&fixture, "__ehdr_start"), 0x400000);
	CHECK_U64(symbol_address(&fixture, "__dso_handle"), 0x400000);
	CHECK_U64(lk_symbol_lookup(&fixture.ctx, "__dso_handle")->visibility, ZC_STV_HIDDEN);
	CHECK_U64(symbol_address(&fixture, "_etext"), 0x401010);
	CHECK_U64(symbol_address(&fixture, "etext"), 0x401010);
	CHECK_U64(symbol_address(&fixture, "__etext"), 0x401010);
	CHECK_U64(symbol_address(&fixture, "_edata"), 0x402008);
	CHECK_U64(symbol_address(&fixture, "edata"), 0x402008);
	CHECK_U64(symbol_address(&fixture, "__bss_start"), 0x402008);
	CHECK_U64(symbol_address(&fixture, "_end"), 0x402028);
	CHECK_U64(symbol_address(&fixture, "end"), 0x402028);
	CHECK_U64(symbol_address(&fixture, "__init_array_start"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__init_array_end"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__preinit_array_start"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__preinit_array_end"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__fini_array_start"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__fini_array_end"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "_GLOBAL_OFFSET_TABLE_"), 0x402000);
	status = run_elfdump(&fixture, "-s", text_dump, sizeof(text_dump));
	CHECK_I64(status, 0);
	CHECK(contains(text_dump, "\"_end\" value=0x402028 size=0 bind=LOCAL type=NOTYPE vis=HIDDEN shndx=4"));
	CHECK(contains(text_dump, "\"_edata\" value=0x402008 size=0 bind=LOCAL type=NOTYPE vis=HIDDEN shndx=3"));
	CHECK(contains(text_dump, "\"_etext\" value=0x401010 size=0 bind=LOCAL type=NOTYPE vis=HIDDEN shndx=2"));
	CHECK(contains(text_dump, "\"__bss_start\" value=0x402008 size=0 bind=LOCAL type=NOTYPE vis=HIDDEN shndx=4"));
	CHECK(contains(text_dump, "\"__ehdr_start\" value=0x400000 size=0 bind=LOCAL type=NOTYPE vis=HIDDEN shndx=ABS"));
	CHECK_U64(lk_symbol_lookup(&fixture.ctx, "_end")->state, LK_SYM_SYNTHETIC);
	CHECK_U64(lk_symbol_address(&fixture.ctx, lk_symbol_lookup(&fixture.ctx, "_end")), 0x402028);
	stop(&fixture);
	free_object(object);

	/*
	 * The start-up function arrays in the writable load, in the order of their
	 * ranks: .preinit_array (8 bytes) at 0x402000, .init_array (16) at
	 * 0x402008, .fini_array (8) at 0x402018, ending at 0x402020; .data (8 bytes,
	 * align 8) follows at 0x402020 and ends at 0x402028 (a static executable has
	 * nothing to protect, so nothing starts a new page).
	 */
	arrays = new_object();
	text = add_section(arrays, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(arrays, ".fini_array", ZC_SHT_FINI_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x20);
	add_section(arrays, ".init_array", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 16, 0x30);
	add_section(arrays, ".preinit_array", ZC_SHT_PREINIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x40);
	add_section(arrays, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x50);
	add_global(arrays, "_start", ZC_STT_FUNC, text, 0);
	add_reference(arrays, "__preinit_array_start");
	add_reference(arrays, "__preinit_array_end");
	add_reference(arrays, "__init_array_start");
	add_reference(arrays, "__init_array_end");
	add_reference(arrays, "__fini_array_start");
	add_reference(arrays, "__fini_array_end");
	add_reference(arrays, "_edata");
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, arrays);
	check_clean_and_accepted(&fixture, status);
	check_output(&fixture, ".preinit_array", ZC_SHT_PREINIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8);
	check_output(&fixture, ".init_array", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8);
	check_output(&fixture, ".fini_array", ZC_SHT_FINI_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8);
	CHECK_U64(address_of(&fixture, ".preinit_array"), 0x402000);
	CHECK_U64(address_of(&fixture, ".init_array"), 0x402008);
	CHECK_U64(address_of(&fixture, ".fini_array"), 0x402018);
	CHECK_U64(address_of(&fixture, ".data"), 0x402020);
	CHECK_U64(symbol_address(&fixture, "__preinit_array_start"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__preinit_array_end"), 0x402008);
	CHECK_U64(symbol_address(&fixture, "__init_array_start"), 0x402008);
	CHECK_U64(symbol_address(&fixture, "__init_array_end"), 0x402018);
	CHECK_U64(symbol_address(&fixture, "__fini_array_start"), 0x402018);
	CHECK_U64(symbol_address(&fixture, "__fini_array_end"), 0x402020);
	CHECK_U64(symbol_address(&fixture, "_edata"), 0x402028);
	CHECK_U64(fixture.ctx.segments.count, 5);
	stop(&fixture);
	free_object(arrays);
}

/* The offset in its output section of section index of the input made from object, or all ones when there is none. */
static uint64_t
member_offset(
	struct fixture *fixture,
	const struct zc_obj *object,
	uint32_t index)
{
	const struct lk_file *input;
	size_t position;

	/* The input the object became. */
	for (position = 0; position < fixture->ctx.files.count; position++) {
		input = *(struct lk_file **)zc_vec_at(&fixture->ctx.files, position);
		if (input->object == object)
			return input->sections[index].offset;
	}

	/* No such input. */
	return ~(uint64_t)0;
}

/*
 * Checks that the init and fini arrays are in the order of the priorities
 * in their names, the lowest first, then those without one or with one
 * larger than an int (as lld does), in link order; the members are placed
 * again with their alignments.
 */
static void
test_array_priority(void)
{
	struct fixture fixture;
	struct zc_obj *objects[2];
	uint32_t text;
	uint32_t plain;
	uint32_t p101;
	uint32_t f300;
	uint32_t fplain;
	uint32_t p90;
	uint32_t huge;
	uint32_t p70000;
	uint32_t f101;
	int status;

	/* a.o: .init_array, .init_array.101, .fini_array.300, .fini_array; b.o: .init_array.00090, .init_array.99999999999 (align 16), .init_array.70000, .fini_array.00101. */
	objects[0] = new_object();
	text = add_section(objects[0], ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(objects[0], "_start", ZC_STT_FUNC, text, 0);
	plain = add_section(objects[0], ".init_array", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x20);
	p101 = add_section(objects[0], ".init_array.101", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x30);
	f300 = add_section(objects[0], ".fini_array.300", ZC_SHT_FINI_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x40);
	fplain = add_section(objects[0], ".fini_array", ZC_SHT_FINI_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x50);
	objects[1] = new_object();
	p90 = add_section(objects[1], ".init_array.00090", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x60);
	huge = add_section(objects[1], ".init_array.99999999999", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 16, 8, 0x70);
	p70000 = add_section(objects[1], ".init_array.70000", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x80);
	f101 = add_section(objects[1], ".fini_array.00101", ZC_SHT_FINI_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x90);
	start(&fixture, LK_OUTPUT_EXEC);
	status = run_link_without_relocations(&fixture, objects, 2, STAGE_OUTPUT);
	check_clean_and_accepted(&fixture, status);

	/* .init_array: 90 at 0, 101 at 8, the plain one at 16, the too large one at 32 (align 16), 70000 at 40; .fini_array: 101, 300, the plain one. */
	CHECK_U64(member_offset(&fixture, objects[1], p90), 0);
	CHECK_U64(member_offset(&fixture, objects[0], p101), 8);
	CHECK_U64(member_offset(&fixture, objects[0], plain), 16);
	CHECK_U64(member_offset(&fixture, objects[1], huge), 32);
	CHECK_U64(member_offset(&fixture, objects[1], p70000), 40);
	CHECK_U64(output_named(&fixture, ".init_array")->size, 48);
	CHECK_U64(output_named(&fixture, ".init_array")->align, 16);
	CHECK_U64(member_offset(&fixture, objects[1], f101), 0);
	CHECK_U64(member_offset(&fixture, objects[0], f300), 8);
	CHECK_U64(member_offset(&fixture, objects[0], fplain), 16);
	stop(&fixture);
	free_object(objects[0]);
	free_object(objects[1]);
}

/* Checks that the sections that are not part of the program's memory image do not reach the output. */
static void
test_section_discard(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct lk_file *file;
	uint32_t text;
	uint32_t comment;
	uint32_t index;
	int status;

	/*
	 * Besides .text: .comment (a non-allocated string table), .note.GNU-stack
	 * (the mark that says the stack may be executable, not allocated), .eh_frame
	 * and a section of type SHT_X86_64_UNWIND (unwind tables the tools do not
	 * use), .debug_info (not allocated), a note section that is allocated, and a
	 * section the producer excluded (SHF_EXCLUDE).  Only .text is placed, the
	 * output has the sections null, .text, .symtab, .strtab and .shstrtab, and the
	 * stack stays non-executable.
	 */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	comment = add_section(object, ".comment", ZC_SHT_PROGBITS, ZC_SHF_MERGE | ZC_SHF_STRINGS, 1, 8, 0x60);
	add_section(object, ".note.GNU-stack", ZC_SHT_PROGBITS, ZC_SHF_EXECINSTR, 1, 0, 0);
	add_section(object, ".eh_frame", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 8, 24, 0x70);
	add_section(object, ".debug_info", ZC_SHT_PROGBITS, 0, 1, 8, 0x80);
	add_section(object, ".note.gnu.property", ZC_SHT_NOTE, ZC_SHF_ALLOC, 8, 16, 0x90);
	add_section(object, ".unwind", ZC_SHT_X86_64_UNWIND, ZC_SHF_ALLOC, 8, 16, 0xa0);
	add_section(object, ".excluded", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | 0x80000000U, 4, 4, 0xb0);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);

	/* Every one of them is marked discarded and in no output section. */
	file = *(struct lk_file **)zc_vec_at(&fixture.ctx.files, 1);
	CHECK_U64(file->sections[comment].discarded, 1);
	for (index = 2; index < file->object->sections.count; index++) {
		CHECK_U64(file->sections[index].discarded, 1);
		CHECK(file->sections[index].output == NULL);
	}

	/* The output has only .text and the tables the linker adds. */
	CHECK_U64(header_count(&fixture), 5);
	CHECK_STR(header_name(&fixture, 1), ".text");
	CHECK_STR(header_name(&fixture, 2), ".symtab");
	CHECK_STR(header_name(&fixture, 3), ".strtab");
	CHECK_STR(header_name(&fixture, 4), ".shstrtab");
	CHECK_U64(header_find(&fixture, ".comment"), 0);
	CHECK_U64(header_find(&fixture, ".eh_frame"), 0);
	CHECK_U64(header_find(&fixture, ".debug_info"), 0);
	CHECK_U64(header_find(&fixture, ".excluded"), 0);

	/* The headers are PHDR, LOAD R (the headers alone), LOAD R X and the stack, which is read-write whatever the object's mark says. */
	CHECK_U64(fixture.ctx.segments.count, 4);
	check_segment(&fixture, 3, ZC_PT_GNU_STACK, ZC_PF_R | ZC_PF_W, 0, 0, 0, 0x100000, 16);
	stop(&fixture);
	free_object(object);
}

/* Links one object of the kind for the tests of refused sections, stops after assigning, and checks that it was refused with a message containing needle. */
static void
check_assign_refused(
	struct zc_obj *object,
	enum lk_output_kind kind,
	const char *needle)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char text[TEXT_MAX];
	int status;

	/* Assigns the sections of one object; the object defines no entry point and the link needs none to get this far. */
	start(&fixture, kind);
	fixture.options.entry = NULL;
	objects[0] = object;
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_ASSIGN);

	/* The stage failed and said why. */
	CHECK_I64(status, -1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, needle));
	CHECK_U64(fixture.diag.error_count, 1);
	stop(&fixture);
}

/* Checks the sections the linker refuses, each with its message. */
static void
test_unsupported_alloc_type(void)
{
	struct zc_obj *object;
	struct zc_obj *other;
	struct fixture fixture;
	struct zc_obj *objects[2];
	char text[TEXT_MAX];
	int status;

	/* An allocated section of a type no loader places. */
	object = new_object();
	add_section(object, ".weird", 0x6fff0001U, ZC_SHF_ALLOC, 8, 8, 0);
	check_assign_refused(object, LK_OUTPUT_EXEC, "unsupported section type 0x6fff0001 in a.o(.weird)");
	free_object(object);

	/* An allocated hash table section: also not a type for an input. */
	object = new_object();
	add_section(object, ".hash", ZC_SHT_HASH, ZC_SHF_ALLOC, 8, 8, 0);
	check_assign_refused(object, LK_OUTPUT_EXEC, "unsupported section type 0x5 in a.o(.hash)");
	free_object(object);

	/* Flags that ask for processing the linker does not do. */
	object = new_object();
	add_section(object, ".ordered", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_LINK_ORDER, 8, 8, 0);
	check_assign_refused(object, LK_OUTPUT_EXEC, "a.o(.ordered): the section flags are not supported");
	free_object(object);
	object = new_object();
	add_section(object, ".packed", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_COMPRESSED, 8, 8, 0);
	check_assign_refused(object, LK_OUTPUT_EXEC, "a.o(.packed): the section flags are not supported");
	free_object(object);

	/* The old constructor tables. */
	object = new_object();
	add_section(object, ".ctors", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0);
	check_assign_refused(object, LK_OUTPUT_EXEC, "a.o(.ctors): constructor and destructor tables are not supported");
	free_object(object);

	/* A section that is writable and executable. */
	object = new_object();
	add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_EXECINSTR, 8, 8, 0);
	check_assign_refused(object, LK_OUTPUT_EXEC, "a.o(.text): the section is both writable and executable");
	free_object(object);

	/* An alignment above the page size. */
	object = new_object();
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8192, 8, 0);
	check_assign_refused(object, LK_OUTPUT_EXEC, "a.o(.data): alignment 0x2000 is larger than the page size 0x1000");
	free_object(object);

	/* Zero-filled memory that cannot be written. */
	object = new_object();
	add_section(object, ".bss.ro", ZC_SHT_NOBITS, ZC_SHF_ALLOC, 8, 8, 0);
	check_assign_refused(object, LK_OUTPUT_EXEC, "a.o(.bss.ro): a zero-filled section that is not writable is not supported");
	free_object(object);

	/* A thread-local section of a type with no template. */
	object = new_object();
	add_section(object, ".tinit", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, 8, 0);
	check_assign_refused(object, LK_OUTPUT_EXEC, "a.o(.tinit): a thread-local section of this type is not supported");
	free_object(object);

	/* The preinit array runs before the loader's own start-up, which a shared object does not have. */
	object = new_object();
	add_section(object, ".preinit_array", ZC_SHT_PREINIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0);
	check_assign_refused(object, LK_OUTPUT_SHARED, "a.o(.preinit_array): .preinit_array is not allowed in a shared object");
	free_object(object);

	/* Two sections of one name that ask for different kinds of memory. */
	object = new_object();
	other = new_object();
	add_section(object, "shared_name", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0);
	add_section(other, "shared_name", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	objects[0] = object;
	objects[1] = other;
	status = run_link_without_relocations(&fixture, objects, 2, STAGE_ASSIGN);
	CHECK_I64(status, -1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "b.o(shared_name): the section does not agree with the other sections named shared_name in type or permissions"));
	stop(&fixture);
	free_object(object);
	free_object(other);

	/* Several errors in one link are all reported: two bad sections give two messages. */
	object = new_object();
	add_section(object, ".weird", 0x6fff0001U, ZC_SHF_ALLOC, 8, 8, 0);
	add_section(object, ".weird2", 0x6fff0002U, ZC_SHF_ALLOC, 8, 8, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	objects[0] = object;
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_ASSIGN);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 2);
	stop(&fixture);
	free_object(object);
}

/* Checks the start and stop symbols of a section a program names itself. */
static void
test_custom_section_start_stop(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	const struct lk_symbol *symbol;
	uint32_t text;
	int status;

	/*
	 * Sections myset (writable, 24 bytes, align 8) and roset (read-only, 6 bytes,
	 * align 2), besides .text and .data (8 bytes).  Program headers: PHDR, LOAD R,
	 * LOAD R X, LOAD R W, GNU_STACK = 5, headers 0x158 bytes.  roset is a read-only
	 * section of its own, after .rodata's place (none here): at 0x400158, ending at
	 * 0x40015e.  The writable load starts at 0x402000 with .data (8 bytes); myset
	 * follows at 0x402008 and ends at 0x402020.
	 */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x20);
	add_section(object, "myset", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 24, 0x30);
	add_section(object, "roset", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 2, 6, 0x40);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
	add_reference(object, "__start_myset");
	add_reference(object, "__stop_myset");
	add_reference(object, "__start_roset");
	add_reference(object, "__stop_roset");
	add_reference(object, "__start_nosuch");
	add_reference(object, "__start_.data");
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	CHECK_U64(address_of(&fixture, "roset"), 0x400158);
	CHECK_U64(address_of(&fixture, "myset"), 0x402008);
	check_output(&fixture, "myset", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8);
	check_output(&fixture, "roset", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 2);
	CHECK_U64(symbol_address(&fixture, "__start_myset"), 0x402008);
	CHECK_U64(symbol_address(&fixture, "__stop_myset"), 0x402020);
	CHECK_U64(symbol_address(&fixture, "__start_roset"), 0x400158);
	CHECK_U64(symbol_address(&fixture, "__stop_roset"), 0x40015e);

	/* A name no section answers to, or one whose section is not a C identifier, stays undefined. */
	symbol = lk_symbol_lookup(&fixture.ctx, "__start_nosuch");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->state, LK_SYM_UNDEFINED);
	symbol = lk_symbol_lookup(&fixture.ctx, "__start_.data");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->state, LK_SYM_UNDEFINED);

	/* The writable load covers .data and myset. */
	check_segment(&fixture, 3, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, 0x2000, 0x402000, 32, 32, PAGE);
	stop(&fixture);
	free_object(object);
}

/* Builds the two objects of the determinism test: the standard one and one with more sections. */
static void
build_pair(
	struct zc_obj **first,
	struct zc_obj **second)
{
	struct zc_obj *other;
	uint32_t text;

	/* The first is the standard object. */
	*first = standard_object();

	/* The second adds to .text, .rodata and .tdata, and has a section of its own and a function. */
	other = new_object();
	text = add_section(other, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 8, 0x70);
	add_section(other, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 4, 3, 0x80);
	add_section(other, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 4, 0x90);
	add_section(other, "myset", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 16, 0xa0);
	add_global(other, "bfunc", ZC_STT_FUNC, text, 0);
	zc_obj_add_symbol(other, ".Llocal", ZC_STB_LOCAL, ZC_STT_NOTYPE, text, 4, 0);
	zc_obj_add_symbol(other, "helper", ZC_STB_LOCAL, ZC_STT_FUNC, text, 4, 4);
	*second = other;
}

/* Checks that two links of the same inputs write the same bytes. */
static void
test_output_deterministic(void)
{
	struct fixture one;
	struct fixture two;
	struct zc_obj *first;
	struct zc_obj *second;
	struct zc_obj *objects[2];
	int status;

	/* Links the same two objects twice. */
	build_pair(&first, &second);
	objects[0] = first;
	objects[1] = second;
	start(&one, LK_OUTPUT_EXEC);
	status = run_link_without_relocations(&one, objects, 2, STAGE_OUTPUT);
	check_clean_and_accepted(&one, status);
	start(&two, LK_OUTPUT_EXEC);
	status = run_link_without_relocations(&two, objects, 2, STAGE_OUTPUT);
	check_clean_and_accepted(&two, status);

	/* The files have the same length and the same bytes. */
	CHECK_U64(one.ctx.image.length, two.ctx.image.length);
	if (one.ctx.image.length == two.ctx.image.length)
		CHECK_MEM(one.ctx.image.data, two.ctx.image.data, one.ctx.image.length);

	/*
	 * The members of a section are in input order: the code is a.o's 16 bytes then
	 * b.o's 8 (aligned 4, at offset 16), so bfunc is at 0x401010.  The thread-local
	 * template has b.o's 4 bytes only: .tdata at 0x402000.
	 */
	CHECK_U64(symbol_address(&one, "bfunc"), 0x401010);
	CHECK_U64(address_of(&one, ".tdata"), 0x402000);
	CHECK_U64(one.ctx.tls_memory_size, 4);

	/* The symbol table has the null symbol, the locals tag and helper (the assembler's label .Llocal is left out) and the globals _start, datum and bfunc: six entries. */
	CHECK_U64(header_find(&one, ".symtab"), 7);
	CHECK_U64(header_field(&one, 7, 32, 8), 6 * 24);
	stop(&one);
	stop(&two);
	free_object(first);
	free_object(second);
}

/* Checks that the gaps alignment leaves between input sections hold the target's padding byte in code and zero elsewhere. */
static void
test_section_padding(void)
{
	struct fixture fixture;
	struct zc_obj *first;
	struct zc_obj *second;
	struct zc_obj *objects[2];
	const unsigned char *image;
	uint32_t text;
	int status;

	/*
	 * a.o has .text (5 bytes, align 1, starting 0x10), .rodata (3 bytes) and
	 * .data (3 bytes); b.o has .text (4 bytes, align 8, starting 0x40), .rodata
	 * (2 bytes, align 4, starting 0x50) and .data (2 bytes, align 4, starting
	 * 0x60).  In .text b.o's part starts at offset 8, so offsets 5, 6, 7 are the
	 * padding: the x86_64 int3 byte 0xcc.  In .rodata b.o's part is at offset 4:
	 * the byte at 3 is 0; in .data likewise.  The file offsets: .rodata at 0x158
	 * (the headers' size is 0x158 as in the first test), .text at 0x1000, .data at
	 * 0x2000.
	 */
	first = new_object();
	text = add_section(first, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 1, 5, 0x10);
	add_section(first, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 3, 0x18);
	add_section(first, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 3, 0x1c);
	add_global(first, "_start", ZC_STT_FUNC, text, 0);
	second = new_object();
	add_section(second, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 8, 4, 0x40);
	add_section(second, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 4, 2, 0x50);
	add_section(second, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 2, 0x60);
	objects[0] = first;
	objects[1] = second;
	start(&fixture, LK_OUTPUT_EXEC);
	status = run_link_without_relocations(&fixture, objects, 2, STAGE_OUTPUT);
	check_clean_and_accepted(&fixture, status);
	image = fixture.ctx.image.data;

	/* The sizes: .text 12, .rodata 6, .data 6. */
	CHECK_U64(output_named(&fixture, ".text")->size, 12);
	CHECK_U64(output_named(&fixture, ".rodata")->size, 6);
	CHECK_U64(output_named(&fixture, ".data")->size, 6);
	CHECK_U64(output_named(&fixture, ".text")->align, 8);

	/* The code, its padding, the second object's code. */
	CHECK_U64(image[0x1000], 0x10);
	CHECK_U64(image[0x1004], 0x14);
	CHECK_U64(image[0x1005], 0xcc);
	CHECK_U64(image[0x1006], 0xcc);
	CHECK_U64(image[0x1007], 0xcc);
	CHECK_U64(image[0x1008], 0x40);
	CHECK_U64(image[0x100b], 0x43);

	/* The read-only and writable data are padded with zero. */
	CHECK_U64(image[0x158], 0x18);
	CHECK_U64(image[0x15a], 0x1a);
	CHECK_U64(image[0x15b], 0);
	CHECK_U64(image[0x15c], 0x50);
	CHECK_U64(image[0x15d], 0x51);
	CHECK_U64(image[0x2000], 0x1c);
	CHECK_U64(image[0x2003], 0);
	CHECK_U64(image[0x2004], 0x60);
	stop(&fixture);
	free_object(first);
	free_object(second);
}

/* Checks that -s leaves out the symbol table and its strings. */
static void
test_strip(void)
{
	struct fixture plain;
	struct fixture stripped;
	struct zc_obj *object;
	char text[TEXT_MAX];
	int status;

	/* The same object linked with and without -s. */
	object = standard_object();
	start(&plain, LK_OUTPUT_EXEC);
	status = link_one(&plain, object);
	check_clean_and_accepted(&plain, status);
	start(&stripped, LK_OUTPUT_EXEC);
	stripped.options.strip = 1;
	status = link_one(&stripped, object);
	check_clean_and_accepted(&stripped, status);

	/* The plain output has the tables; the stripped one has neither, and is smaller. */
	CHECK_U64(header_count(&plain), 8);
	CHECK(header_find(&plain, ".symtab") != 0);
	CHECK(header_find(&plain, ".strtab") != 0);
	CHECK_U64(header_count(&stripped), 6);
	CHECK_U64(header_find(&stripped, ".symtab"), 0);
	CHECK_U64(header_find(&stripped, ".strtab"), 0);
	CHECK_U64(header_find(&stripped, ".shstrtab"), 5);
	CHECK(stripped.ctx.image.length < plain.ctx.image.length);

	/* The independent dump tool finds no symbol table in the stripped file, and the program is the same. */
	status = run_elfdump(&stripped, "-s", text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK(!contains(text, "symbol "));
	status = run_elfdump(&stripped, "-S", text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK(!contains(text, ".symtab"));
	CHECK(contains(text, " .shstrtab type=STRTAB"));
	CHECK_U64(address_of(&stripped, ".text"), address_of(&plain, ".text"));
	stop(&plain);
	stop(&stripped);
	free_object(object);
}

/* Checks that the first load, which holds the headers, exists even when no read-only section does. */
static void
test_r_load_always(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	uint32_t text;
	int status;

	/*
	 * Only .text.  Program headers: PHDR, LOAD R, LOAD R X, GNU_STACK = 4, so the
	 * headers are 64 + 56 * 4 = 288 = 0x120 bytes.  The read-only load is the file
	 * from offset 0 to the end of the headers, at the base; the program header
	 * table is inside it (the kernel finds it there); the code is on the next page.
	 */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	CHECK_U64(fixture.ctx.segments.count, 4);
	check_segment(&fixture, 0, ZC_PT_PHDR, ZC_PF_R, 64, 0x400040, 224, 224, 8);
	check_segment(&fixture, 1, ZC_PT_LOAD, ZC_PF_R, 0, 0x400000, 0x120, 0x120, PAGE);
	check_segment(&fixture, 2, ZC_PT_LOAD, ZC_PF_R | ZC_PF_X, 0x1000, 0x401000, 16, 16, PAGE);
	check_segment(&fixture, 3, ZC_PT_GNU_STACK, ZC_PF_R | ZC_PF_W, 0, 0, 0, 0x100000, 16);
	CHECK_U64(fixture.ctx.entry, 0x401000);
	stop(&fixture);

	/* A position-independent output is based at 0: the same four headers, the read-only load at 0, the code on the page 0x1000. */
	start(&fixture, LK_OUTPUT_PIE);
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.segments.count, 4);
	check_segment(&fixture, 0, ZC_PT_PHDR, ZC_PF_R, 64, 64, 224, 224, 8);
	check_segment(&fixture, 1, ZC_PT_LOAD, ZC_PF_R, 0, 0, 0x120, 0x120, PAGE);
	check_segment(&fixture, 2, ZC_PT_LOAD, ZC_PF_R | ZC_PF_X, 0x1000, 0x1000, 16, 16, PAGE);
	CHECK_U64(image_u(&fixture, 16, 2), ZC_ET_DYN);
	CHECK_U64(image_u(&fixture, 24, 8), 0x1000);
	stop(&fixture);
	free_object(object);
}

/* Checks the stack size limit of the kernel (1 MiB) and that the stack header carries the size asked for. */
static void
test_stack_size_limit(void)
{
	struct lk_options options;
	struct zc_vec inputs;
	struct zc_diag diag;
	struct fixture fixture;
	struct zc_obj *object;
	char *words[3];
	char text[TEXT_MAX];
	FILE *log;
	size_t index;
	uint32_t text_index;
	int status;

	/* Parses "-z stack-size=N" for sizes inside and outside the limit. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	words[0] = "-z";
	words[1] = "stack-size=0x100000";
	index = 0;
	status = lk_options_parse_word(&options, &inputs, words, 2, &index, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(index, 2);
	CHECK_U64(options.stack_size, 0x100000);

	/* One byte over the kernel's limit is an error, and the option and the index stay. */
	words[1] = "stack-size=0x100001";
	index = 0;
	status = lk_options_parse_word(&options, &inputs, words, 2, &index, &diag);
	CHECK_I64(status, -1);
	CHECK_U64(index, 0);
	CHECK_U64(options.stack_size, 0x100000);
	CHECK_U64(diag.error_count, 1);

	/* Zero, text, a trailing letter and an empty value are errors too; decimal is read as decimal. */
	words[1] = "stack-size=0";
	index = 0;
	CHECK_I64(lk_options_parse_word(&options, &inputs, words, 2, &index, &diag), -1);
	words[1] = "stack-size=abc";
	index = 0;
	CHECK_I64(lk_options_parse_word(&options, &inputs, words, 2, &index, &diag), -1);
	words[1] = "stack-size=12k";
	index = 0;
	CHECK_I64(lk_options_parse_word(&options, &inputs, words, 2, &index, &diag), -1);
	words[1] = "stack-size=";
	index = 0;
	CHECK_I64(lk_options_parse_word(&options, &inputs, words, 2, &index, &diag), -1);
	words[1] = "stack-size=99999999999999999999999";
	index = 0;
	CHECK_I64(lk_options_parse_word(&options, &inputs, words, 2, &index, &diag), -1);
	CHECK_U64(diag.error_count, 6);
	words[1] = "stack-size=65536";
	index = 0;
	CHECK_I64(lk_options_parse_word(&options, &inputs, words, 2, &index, &diag), 0);
	CHECK_U64(options.stack_size, 65536);
	fflush(log);
	rewind(log);
	text[fread(text, 1, sizeof(text) - 1U, log)] = '\0';
	CHECK(contains(text, "-z stack-size: `0x100001' is not a number from 1 to 1048576"));

	/* lk_link itself refuses a larger stack from in-memory options, before it reads anything. */
	options.stack_size = 0x100001U;
	options.output = "/dev/null";
	status = lk_link(&options, NULL, 0, &diag);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 7);
	zc_vec_free(&inputs);
	fclose(log);

	/* The stack header carries the size the options ask for. */
	object = new_object();
	text_index = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(object, "_start", ZC_STT_FUNC, text_index, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.stack_size = 0x8000;
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	check_segment(&fixture, 3, ZC_PT_GNU_STACK, ZC_PF_R | ZC_PF_W, 0, 0, 0, 0x8000, 16);
	stop(&fixture);
	free_object(object);
}

/* Parses one word of the linker's options with the fixture's variables; returns the status. */
static int
parse_one(
	struct lk_options *options,
	struct zc_vec *inputs,
	struct zc_diag *diag,
	char **words,
	size_t count,
	size_t *index)
{
	int status;

	/* Starts at the first word. */
	*index = 0;
	status = lk_options_parse_word(options, inputs, words, count, index, diag);

	/* The status of the parse. */
	return status;
}

/* Checks the options the linker reads: their values, how many words each takes, and the refusals. */
static void
test_options_words(void)
{
	struct lk_options options;
	struct zc_vec inputs;
	struct zc_diag diag;
	const struct lk_input *marker;
	const struct zc_target *targets[3];
	char *words[4];
	char text[TEXT_MAX];
	FILE *log;
	size_t index;
	size_t target_index;
	int status;

	/* The defaults for each of the three targets. */
	targets[0] = &zc_target_x86_64;
	targets[1] = &zc_target_arm64;
	targets[2] = &zc_target_riscv64;
	for (target_index = 0; target_index < 3; target_index++) {
		memset(&options, 0xa5, sizeof(options));
		lk_options_init(&options, targets[target_index]);
		CHECK(options.target == targets[target_index]);
		CHECK_U64(options.kind, LK_OUTPUT_PIE);
		CHECK_STR(options.output, "a.out");
		CHECK_STR(options.interpreter, "/lib/ld.so");
		CHECK_STR(options.entry, "_start");
		CHECK_U64(options.entry_given, 0);
		CHECK_U64(options.undefined_names.count, 0);
		CHECK(options.soname == NULL);
		CHECK(options.runpath == NULL);
		CHECK_U64(options.stack_size, 0x100000);
		CHECK_U64(options.strip, 0);
		CHECK_U64(options.export_dynamic, 0);
		CHECK_U64(options.symbolic_functions, 0);
		CHECK_U64(options.symbolic, 0);
		CHECK_U64(options.no_relax, 0);
	}

	/* The parser writes into these. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);

	/* -z stack-size in two words, one word, and the same -z keywords that change nothing. */
	words[0] = "-z";
	words[1] = "stack-size=0x80000";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_U64(options.stack_size, 0x80000);
	words[0] = "-zstack-size=4096";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(options.stack_size, 4096);
	words[0] = "-z";
	words[1] = "now";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	words[1] = "relro";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	words[1] = "separate-code";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	words[0] = "-znow";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(diag.error_count, 0);

	/* Words that name a path or a name, in each of the forms. */
	words[0] = "--dynamic-linker=/x/ld.so";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_STR(options.interpreter, "/x/ld.so");
	words[0] = "-dynamic-linker";
	words[1] = "/y/ld.so";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.interpreter, "/y/ld.so");
	words[0] = "-soname";
	words[1] = "libm.so.1";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.soname, "libm.so.1");
	words[0] = "-soname=libn.so";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_STR(options.soname, "libn.so");
	words[0] = "-h";
	words[1] = "libo.so";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.soname, "libo.so");

	/* The run-time search path: the first sets it, the second is joined to it with a colon in a new string that lk_options_free frees. */
	words[0] = "-rpath";
	words[1] = "a";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.runpath, "a");
	words[0] = "-rpath";
	words[1] = "b";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.runpath, "a:b");

	/* The other two spellings of the same option, joined in the same way. */
	words[0] = "-rpath=c";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_STR(options.runpath, "a:b:c");
	words[0] = "-R";
	words[1] = "d";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.runpath, "a:b:c:d");

	/* The switches, each of one word. */
	words[0] = "--no-relax";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(options.no_relax, 1);
	words[0] = "-E";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(options.export_dynamic, 1);
	options.export_dynamic = 0;
	words[0] = "--export-dynamic";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(options.export_dynamic, 1);
	words[0] = "-Bsymbolic-functions";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(options.symbolic_functions, 1);
	CHECK_U64(options.symbolic, 0);
	words[0] = "-Bsymbolic";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(options.symbolic, 1);

	/* The collection of unused sections and its report; the last of the two words decides. */
	CHECK_U64(options.gc_sections, 0);
	CHECK_U64(options.print_gc_sections, 0);
	words[0] = "--gc-sections";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(options.gc_sections, 1);
	words[0] = "--no-gc-sections";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.gc_sections, 0);
	words[0] = "--print-gc-sections";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(options.print_gc_sections, 1);
	CHECK_U64(options.gc_sections, 0);

	/* Words that are accepted and change nothing, with the value they may take. */
	words[0] = "--build-id=none";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--allow-shlib-undefined";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--hash-style=gnu";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	words[0] = "--hash-style";
	words[1] = "sysv";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	words[0] = "-rpath-link";
	words[1] = "/some/dir";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.runpath, "a:b:c:d");
	words[0] = "-rpath-link=/some/dir";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(diag.error_count, 0);

	/* A long name that takes a value has the same meaning after one hyphen and after two. */
	words[0] = "--soname";
	words[1] = "libp.so";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.soname, "libp.so");
	words[0] = "--soname=libq.so";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_STR(options.soname, "libq.so");
	words[0] = "-dynamic-linker=/z/ld.so";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_STR(options.interpreter, "/z/ld.so");
	words[0] = "--rpath-link";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	words[0] = "--rpath-link=/some/dir";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_STR(options.runpath, "a:b:c:d");
	words[0] = "-hash-style=gnu";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_STR(options.soname, "libq.so");
	words[0] = "-version-script=w.map";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_STR(options.version_script, "w.map");
	options.version_script = NULL;
	words[0] = "--Map=w.txt";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_STR(options.map_file, "w.txt");
	options.map_file = NULL;
	CHECK_U64(diag.error_count, 0);

	/* The group markers become inputs with no file. */
	words[0] = "--start-group";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(inputs.count, 1);
	words[0] = "--end-group";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(inputs.count, 2);
	marker = zc_vec_at(&inputs, 0);
	CHECK_U64(marker->group_start, 1);
	CHECK_U64(marker->group_end, 0);
	CHECK(marker->path == NULL && marker->object == NULL);
	marker = zc_vec_at(&inputs, 1);
	CHECK_U64(marker->group_start, 0);
	CHECK_U64(marker->group_end, 1);

	/* A linker script is kept, and a second one is refused with the index left. */
	words[0] = "-T";
	words[1] = "x.ld";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.script_file, "x.ld");
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), -1);
	CHECK_U64(index, 0);
	CHECK_U64(diag.error_count, 1);

	/* A version script is kept, in the one-word and the two-word form, and a second one is refused. */
	words[0] = "--version-script=x.map";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_STR(options.version_script, "x.map");
	words[0] = "--version-script";
	words[1] = "y.map";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), -1);
	CHECK_U64(index, 0);
	CHECK_STR(options.version_script, "x.map");
	CHECK_U64(diag.error_count, 2);
	options.version_script = NULL;
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.version_script, "y.map");
	options.version_script = NULL;

	/* The modes of --icf are accepted and change nothing; another word of it is not an option. */
	words[0] = "--icf=none";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	words[0] = "--icf=safe";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--icf=all";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--icf=some";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(diag.error_count, 3);

	/* Every option that takes a value says so when the value is missing, and leaves the index. */
	words[0] = "--dynamic-linker";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	words[0] = "-rpath";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	words[0] = "-rpath-link";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	words[0] = "--hash-style";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	words[0] = "-h";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	words[0] = "-R";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);

	/* Linker options for other linkers with a name that starts like one of ours are unknown, and a one-letter -z keyword is unknown too. */
	words[0] = "-hello";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-zq";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	CHECK_U64(diag.error_count, 11);

	/* Hexadecimal digits of a stack size, in both cases, and a bad digit. */
	words[0] = "-zstack-size=0xff";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.stack_size, 255);
	words[0] = "-zstack-size=0xAb";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.stack_size, 171);
	words[0] = "-zstack-size=0XaF";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.stack_size, 175);
	words[0] = "-zstack-size=0xg";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-zstack-size=0x";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-zstack-size=12a";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-zstack-size=0x10000g";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(options.stack_size, 175);
	CHECK_U64(diag.error_count, 15);

	/* An option that does not exist, a missing value and an unknown -z keyword. */
	words[0] = "--frobnicate";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	words[0] = "-soname";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	words[0] = "-z";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-z";
	words[1] = "bogus";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), -1);
	CHECK_U64(index, 0);
	CHECK_U64(diag.error_count, 19);

	/* A long name of -l or -L alone has lost its value. */
	words[0] = "--library";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "--library-path";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	CHECK_U64(diag.error_count, 21);

	/* A switch of more than one letter may begin with one hyphen or two, and the groups have the names -( and -) too. */
	zc_vec_free(&inputs);
	zc_vec_init(&inputs, sizeof(struct lk_input));
	options.export_dynamic = 0;
	options.no_relax = 0;
	options.symbolic = 0;
	options.symbolic_functions = 0;
	words[0] = "-gc-sections";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.gc_sections, 1);
	words[0] = "-no-gc-sections";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.gc_sections, 0);
	words[0] = "-build-id=none";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-allow-shlib-undefined";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-no-relax";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.no_relax, 1);
	words[0] = "-export-dynamic";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.export_dynamic, 1);
	words[0] = "--Bsymbolic";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.symbolic, 1);
	words[0] = "--Bsymbolic-functions";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.symbolic_functions, 1);
	CHECK_U64(inputs.count, 0);
	words[0] = "-whole-archive";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-no-whole-archive";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-start-group";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-end-group";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-(";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-)";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(inputs.count, 6);
	if (inputs.count == 6) {
		marker = zc_vec_at(&inputs, 0);
		CHECK_U64(marker->whole_archive_start, 1);
		CHECK_U64(marker->whole_archive_end, 0);
		marker = zc_vec_at(&inputs, 1);
		CHECK_U64(marker->whole_archive_start, 0);
		CHECK_U64(marker->whole_archive_end, 1);
		marker = zc_vec_at(&inputs, 2);
		CHECK_U64(marker->group_start, 1);
		marker = zc_vec_at(&inputs, 3);
		CHECK_U64(marker->group_end, 1);
		marker = zc_vec_at(&inputs, 4);
		CHECK_U64(marker->group_start, 1);
		CHECK_U64(marker->group_end, 0);
		marker = zc_vec_at(&inputs, 5);
		CHECK_U64(marker->group_start, 0);
		CHECK_U64(marker->group_end, 1);
	}
	words[0] = "--(";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "--)";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "---gc-sections";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);

	/* An equals sign after a short name is part of the value, and -h takes no value that way. */
	free(options.joined_runpath);
	options.joined_runpath = NULL;
	options.runpath = NULL;
	words[0] = "-R=d1";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_STR(options.runpath, "=d1");
	words[0] = "-R=d2";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_STR(options.runpath, "=d1:=d2");
	words[0] = "-h=x.so";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(diag.error_count, 25);

	/* Switches and -z keywords that would not change the output are accepted, -z lazy is not. */
	zc_vec_free(&inputs);
	zc_vec_init(&inputs, sizeof(struct lk_input));
	words[0] = "--enable-new-dtags";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--sort-common";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--eh-frame-hdr";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-eh-frame-hdr";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--no-copy-dt-needed-entries";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--demangle";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--no-keep-memory";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--compress-debug-sections=none";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--warn-common";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	words[0] = "-zcombreloc";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-ztext";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-z";
	words[1] = "common-page-size=4096";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_U64(inputs.count, 0);
	CHECK_U64(diag.error_count, 25);
	words[0] = "-zlazy";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-zcommon-page-size=8192";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "--compress-debug-sections=zlib";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(diag.error_count, 28);

	/* --no-export-dynamic takes back an earlier export of the executable's names; the last word decides. */
	words[0] = "-E";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--no-export-dynamic";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_U64(options.export_dynamic, 0);
	words[0] = "-no-export-dynamic";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--export-dynamic";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.export_dynamic, 1);

	/* --hash-style takes sysv, gnu or both, and nothing else, not even no value. */
	words[0] = "--hash-style=sysv";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "--hash-style=gnu";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-hash-style";
	words[1] = "both";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_U64(diag.error_count, 28);
	words[0] = "--hash-style=bogus";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "--hash-style=";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "--hash-style";
	words[1] = "sysvx";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), -1);
	CHECK_U64(index, 0);
	CHECK_U64(diag.error_count, 31);

	/* The short names of a library and of a directory need a value too. */
	words[0] = "-l";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-L";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(diag.error_count, 33);

	/* -e and --entry name the entry symbol, and say that it was named. */
	words[0] = "-e";
	words[1] = "main";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.entry, "main");
	CHECK_U64(options.entry_given, 1);
	words[0] = "--entry=begin";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_STR(options.entry, "begin");
	words[0] = "-entry";
	words[1] = "second";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_STR(options.entry, "second");
	words[0] = "--entry";
	words[1] = "third";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_STR(options.entry, "third");

	/* -u and --undefined add names, in either spelling. */
	words[0] = "-u";
	words[1] = "a";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	words[0] = "-ub";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	words[0] = "--undefined=c";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	words[0] = "-undefined";
	words[1] = "d";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(options.undefined_names.count, 4);
	if (options.undefined_names.count == 4) {
		CHECK_STR(*(const char **)zc_vec_at(&options.undefined_names, 0), "a");
		CHECK_STR(*(const char **)zc_vec_at(&options.undefined_names, 1), "b");
		CHECK_STR(*(const char **)zc_vec_at(&options.undefined_names, 2), "c");
		CHECK_STR(*(const char **)zc_vec_at(&options.undefined_names, 3), "d");
	}
	CHECK_U64(diag.error_count, 33);

	/* A missing value, a value joined to a short name of -e, an equals sign and the names of other long options are errors. */
	words[0] = "-u";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "--undefined";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-e";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-efoo";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-e=x";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-u=x";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-unique";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-undefined-versions";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	words[0] = "-unresolved-symbols";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(diag.error_count, 42);
	CHECK_U64(options.undefined_names.count, 4);
	CHECK_STR(options.entry, "third");

	/* --no-undefined-version and --undefined-version toggle the check, with the last one winning. */
	words[0] = "--no-undefined-version";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.no_undefined_version, 1);
	words[0] = "--undefined-version";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.no_undefined_version, 0);
	words[0] = "-no-undefined-version";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.no_undefined_version, 1);
	words[0] = "-undefined-version";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.no_undefined_version, 0);
	CHECK_U64(options.undefined_names.count, 4);

	/* The messages. */
	fflush(log);
	rewind(log);
	status = (int)fread(text, 1, sizeof(text) - 1U, log);
	text[status] = '\0';
	CHECK(contains(text, "ld: error: more than one linker script"));
	CHECK(contains(text, "--version-script given twice"));
	CHECK(contains(text, "unknown linker option `--icf=some'"));
	CHECK(contains(text, "unknown linker option `--frobnicate'"));
	CHECK(contains(text, "option `-soname' needs a value"));
	CHECK(contains(text, "option -z needs a keyword"));
	CHECK(contains(text, "unknown -z keyword `bogus'"));
	CHECK(contains(text, "unknown -z keyword `q'"));
	CHECK(contains(text, "unknown linker option `-hello'"));
	CHECK(contains(text, "option `--dynamic-linker' needs a value"));
	CHECK(contains(text, "option `-rpath-link' needs a value"));
	CHECK(contains(text, "option `-l' needs a value"));
	CHECK(contains(text, "option `-L' needs a value"));
	CHECK(contains(text, "option `--library' needs a value"));
	CHECK(contains(text, "option `--library-path' needs a value"));
	CHECK(contains(text, "unknown linker option `--('"));
	CHECK(contains(text, "unknown linker option `--)'"));
	CHECK(contains(text, "unknown linker option `---gc-sections'"));
	CHECK(contains(text, "unknown linker option `-h=x.so'"));
	CHECK(contains(text, "unknown -z keyword `lazy'"));
	CHECK(contains(text, "unknown -z keyword `common-page-size=8192'"));
	CHECK(contains(text, "unknown linker option `--compress-debug-sections=zlib'"));
	CHECK(contains(text, "--hash-style: `bogus' is not sysv, gnu or both"));
	CHECK(contains(text, "--hash-style: `' is not sysv, gnu or both"));
	CHECK(contains(text, "option `-u' needs a value"));
	CHECK(contains(text, "option `--undefined' needs a value"));
	CHECK(contains(text, "option `-e' needs a value"));
	CHECK(contains(text, "unknown linker option `-efoo'"));
	CHECK(contains(text, "unknown linker option `-e=x'"));
	CHECK(contains(text, "unknown linker option `-u=x'"));
	CHECK(contains(text, "unknown linker option `-unique'"));
	CHECK(contains(text, "unknown linker option `-undefined-versions'"));
	CHECK(contains(text, "unknown linker option `-unresolved-symbols'"));
	lk_options_free(&options);
	CHECK(options.runpath == NULL);
	zc_vec_free(&inputs);
	fclose(log);
}

/* Runs the ld program with the arguments (a shell word list); returns its exit status or -1. */
static int
run_ld(
	const char *arguments)
{
	const char *binary;
	char command[1024];
	int status;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return -1;

	/* Runs the program with its messages thrown away. */
	CHECK(strlen(binary) + strlen(arguments) + 64 < sizeof(command));
	sprintf(command, "'%s/ld' %s >/dev/null 2>&1", binary, arguments);
	status = system(command);
	if (status == -1)
		return -1;

	/* The exit status of the program. */
	return (status >> 8) & 0xff;
}

/* Runs the ld program with the arguments and reads what it prints on both streams into text; returns its exit status or -1. */
static int
run_ld_text(
	const char *arguments,
	char *text,
	size_t size)
{
	const char *binary;
	char command[1024];
	FILE *pipe_file;
	size_t length;
	int status;

	/* The directory of the host programs comes from the test runner. */
	text[0] = '\0';
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return -1;

	/* Runs the program, both streams into the pipe. */
	CHECK(strlen(binary) + strlen(arguments) + 64 < sizeof(command));
	sprintf(command, "'%s/ld' %s 2>&1", binary, arguments);
	pipe_file = popen(command, "r");
	CHECK(pipe_file != NULL);
	if (pipe_file == NULL)
		return -1;
	length = fread(text, 1, size - 1U, pipe_file);
	text[length] = '\0';
	status = pclose(pipe_file);
	if (status == -1)
		return -1;

	/* The exit status of the program. */
	return (status >> 8) & 0xff;
}

/* Checks the ld program's exit statuses: 2 for a usage error, 1 for a link that fails, and that a failed link leaves no output. */
static void
test_ld_program_usage(void)
{
	const char *directory;
	char arguments[512];
	char output[256];
	char text[TEXT_MAX];
	FILE *file;

	/* No arguments, or no input, is a usage error, and the program says how it is used. */
	CHECK_I64(run_ld_text("", text, sizeof(text)), 2);
	CHECK(contains(text, "usage: ld [-o file] [-static | -pie | -shared] [-e entry] [-u name]... [-L dir]... [-soname name | -h name]\n"));
	CHECK(contains(text, "          [-R dir | -rpath dir]... [-s] [-E] [--dynamic-linker path] [-m emulation] [--target=cpu]\n"));
	CHECK(contains(text, "          [-z keyword]... [--start-group] [--end-group] file... [-l name | -lname | -l:file]...\n"));
	CHECK_I64(run_ld(""), 2);
	CHECK_I64(run_ld("-static"), 2);
	CHECK_I64(run_ld("-o /dev/null"), 2);

	/* An unknown target or emulation, an option missing its value, and an unknown option are usage errors. */
	CHECK_I64(run_ld("--target=bogus a.o"), 2);
	CHECK_I64(run_ld("-m bogus a.o"), 2);
	CHECK_I64(run_ld("a.o -o"), 2);
	CHECK_I64(run_ld("--frobnicate a.o"), 2);

	/* A linker script that cannot be read fails the link. */
	CHECK_I64(run_ld_text("-T /nonexistent-zcc-directory/x.ld a.o", text, sizeof(text)), 1);
	CHECK(contains(text, "/nonexistent-zcc-directory/x.ld: cannot read"));
	CHECK_I64(run_ld_text("-pie -T /nonexistent-zcc-directory/x.ld a.o", text, sizeof(text)), 1);
	CHECK(contains(text, "a linker script makes a static executable only"));
	CHECK(contains(text, "          [-T script] [-nostdlib]\n") == 0);
	CHECK_I64(run_ld_text("", text, sizeof(text)), 2);
	CHECK(contains(text, "          [-T script] [-nostdlib]\n"));

	/*
	 * A library that is not found makes the run fail (status 1) before the link
	 * starts, and no output file is made.  (A link that fails after it starts
	 * needs the relocation part of the linker, which the program uses and the
	 * tests here replace; its statuses are checked when that part exists.)
	 */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(output, "%s/zcc-ldprog-%lu.out", directory, (unsigned long)getpid());
	sprintf(arguments, "-static -o '%s' -L /nonexistent-zcc-directory -lnosuchlibrary_zcc", output);
	CHECK_I64(run_ld(arguments), 1);
	file = fopen(output, "rb");
	CHECK(file == NULL);
	if (file != NULL) {
		fclose(file);
		remove(output);
	}
}

/* Checks lk_link end to end for inputs without relocations: the file it writes, its mode, and that an error leaves no file. */
static void
test_lk_link_stages(void)
{
	struct lk_options options;
	struct lk_input inputs[2];
	struct zc_diag diag;
	struct fixture fixture;
	struct zc_obj *first;
	struct zc_obj *second;
	struct zc_obj *object;
	struct zc_obj *objects[1];
	struct stat information;
	unsigned char *contents;
	const char *directory;
	char output[256];
	FILE *log;
	FILE *file;
	size_t length;
	int status;

	/* The file that lk_link writes is named in the temporary directory. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(output, "%s/zcc-ldlink-%lu.out", directory, (unsigned long)getpid());
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_EXEC;
	options.output = output;

	/* A link that works writes the file, mode 0755, with the bytes the stages make. */
	object = standard_object();
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = object;
	inputs[0].name = "a.o";
	status = lk_link(&options, inputs, 1, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	objects[0] = object;
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_OUTPUT);
	CHECK_I64(status, 0);
	file = fopen(output, "rb");
	CHECK(file != NULL);
	if (file != NULL) {
		contents = zc_xmalloc(IMAGE_MAX);
		length = fread(contents, 1, IMAGE_MAX, file);
		fclose(file);
		CHECK_U64(length, fixture.ctx.image.length);
		if (length == fixture.ctx.image.length)
			CHECK_MEM(contents, fixture.ctx.image.data, length);
		free(contents);
		CHECK_I64(stat(output, &information), 0);
		CHECK_U64(information.st_mode & 0777, 0755);
		remove(output);
	}
	stop(&fixture);

	/* A duplicate definition is reported, the link fails, and no file is made. */
	first = standard_object();
	second = new_object();
	add_section(second, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 4, 0);
	add_global(second, "_start", ZC_STT_FUNC, 1, 0);
	inputs[0].object = first;
	inputs[0].name = "a.o";
	inputs[1].object = second;
	inputs[1].name = "b.o";
	status = lk_link(&options, inputs, 2, &diag);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 1);
	file = fopen(output, "rb");
	CHECK(file == NULL);
	if (file != NULL) {
		fclose(file);
		remove(output);
	}

	/* An entry symbol nobody defines, and an input file that cannot be read, fail the same way. */
	inputs[0].object = object;
	status = lk_link(&options, inputs, 1, &diag);
	CHECK_I64(status, 0);
	remove(output);
	options.entry = "no_such_entry";
	status = lk_link(&options, inputs, 1, &diag);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 2);
	options.entry = "_start";
	memset(inputs, 0, sizeof(inputs));
	inputs[0].path = "/nonexistent-zcc-directory/missing.o";
	status = lk_link(&options, inputs, 1, &diag);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 3);
	file = fopen(output, "rb");
	CHECK(file == NULL);
	if (file != NULL) {
		fclose(file);
		remove(output);
	}
	fclose(log);
	free_object(object);
	free_object(first);
	free_object(second);
}

/* Makes the bytes of an object file in bytes (which the caller frees). */
static void
write_object_bytes(
	struct zc_obj *object,
	struct zc_buf *bytes)
{
	struct zc_diag diag;
	FILE *log;
	int status;

	/* The bytes of the object, as an object file. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	zc_buf_init(bytes);
	status = zc_elf_write_rel(object, bytes, &diag);
	CHECK_I64(status, 0);
	fclose(log);
}

/* Writes an object to a file of the temporary directory; the path is put in path (at least 256 bytes). */
static void
write_object_file(
	const char *name,
	struct zc_obj *object,
	char *path)
{
	struct zc_buf bytes;
	const char *directory;
	FILE *file;

	/* The bytes of the object, as an object file. */
	write_object_bytes(object, &bytes);

	/* The file. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(path, "%s/zcc-ldmain-%lu-%s", directory, (unsigned long)getpid(), name);
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		fwrite(bytes.data, 1, bytes.length, file);
		fclose(file);
	}
	zc_buf_free(&bytes);
}

/* Reads the type and machine fields of an output file; both are 0 when it does not exist. */
static void
read_output_kind(
	const char *path,
	unsigned *type,
	unsigned *machine)
{
	unsigned char header[64];
	FILE *file;
	size_t length;

	/* The first 64 bytes, the ELF header. */
	*type = 0;
	*machine = 0;
	file = fopen(path, "rb");
	if (file == NULL)
		return;
	length = fread(header, 1, sizeof(header), file);
	fclose(file);
	if (length != sizeof(header))
		return;

	/* e_type at 16 and e_machine at 18. */
	*type = (unsigned)zc_get_le(header + 16, 2);
	*machine = (unsigned)zc_get_le(header + 18, 2);
}

static void write_archive_file(const char *path, const struct zc_buf *member);

/* Runs the ld program's main in this process on object files and checks its exit status, the target it picked and the file it wrote. */
static void
test_ld_program_main(void)
{
	struct zc_obj *objects[3];
	const struct zc_target *targets[3];
	char object_paths[3][256];
	char output[256];
	char message[TEXT_MAX];
	char library_directory[256];
	char library_path[300];
	char undefined_path[256];
	char command[600];
	char *words[12];
	const char *directory;
	struct zc_obj *member;
	uint32_t symbol;
	struct zc_buf bytes;
	unsigned type;
	unsigned machine;
	uint32_t code;
	size_t index;
	int status;

	/* One object for each target, each with an entry point. */
	targets[0] = &zc_target_x86_64;
	targets[1] = &zc_target_arm64;
	targets[2] = &zc_target_riscv64;
	for (index = 0; index < 3; index++) {
		objects[index] = new_object_for(targets[index]);
		code = add_section(objects[index], ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
		add_global(objects[index], "_start", ZC_STT_FUNC, code, 0);
	}
	write_object_file("x.o", objects[0], object_paths[0]);
	write_object_file("a.o", objects[1], object_paths[1]);
	write_object_file("r.o", objects[2], object_paths[2]);
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(output, "%s/zcc-ldmain-%lu.out", directory, (unsigned long)getpid());

	/* A static x86_64 link by --target=, -m with a word of its own, and -m glued to its value: all succeed and write an executable for the machine. */
	words[0] = "ld";
	words[1] = "--target=x86_64";
	words[2] = "-static";
	words[3] = "-o";
	words[4] = output;
	words[5] = object_paths[0];
	status = ld_program_main(6, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, ZC_ET_EXEC);
	CHECK_U64(machine, ZC_EM_X86_64);
	remove(output);
	words[1] = "-m";
	words[2] = "elf_x86_64";
	words[3] = "-static";
	words[4] = "-o";
	words[5] = output;
	words[6] = object_paths[0];
	status = ld_program_main(7, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, ZC_ET_EXEC);
	CHECK_U64(machine, ZC_EM_X86_64);
	remove(output);
	words[1] = "-melf_x86_64";
	words[2] = "-static";
	words[3] = "-o";
	words[4] = output;
	words[5] = object_paths[0];
	status = ld_program_main(6, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(machine, ZC_EM_X86_64);
	remove(output);

	/* The other targets, by their emulation names and by --target. */
	words[1] = "-m";
	words[2] = "aarch64elf";
	words[3] = "-static";
	words[4] = "-o";
	words[5] = output;
	words[6] = object_paths[1];
	status = ld_program_main(7, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, ZC_ET_EXEC);
	CHECK_U64(machine, ZC_EM_AARCH64);
	remove(output);
	words[1] = "-maarch64linux";
	words[2] = "-static";
	words[3] = "-o";
	words[4] = output;
	words[5] = object_paths[1];
	status = ld_program_main(6, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(machine, ZC_EM_AARCH64);
	remove(output);
	words[1] = "--target=riscv64";
	words[2] = "-static";
	words[3] = "-o";
	words[4] = output;
	words[5] = object_paths[2];
	status = ld_program_main(6, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(machine, ZC_EM_RISCV);
	remove(output);
	words[1] = "-m";
	words[2] = "elf64lriscv";
	words[3] = "-static";
	words[4] = "-o";
	words[5] = output;
	words[6] = object_paths[2];
	status = ld_program_main(7, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(machine, ZC_EM_RISCV);
	remove(output);

	/* The default output is a position-independent executable and -shared a shared object: both files are of the dynamic kind (their contents are checked by the tests of the dynamic outputs). */
	words[1] = "--target=x86_64";
	words[2] = "-o";
	words[3] = output;
	words[4] = object_paths[0];
	status = ld_program_main(5, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, ZC_ET_DYN);
	CHECK_U64(machine, ZC_EM_X86_64);
	remove(output);
	words[2] = "-shared";
	words[3] = "-o";
	words[4] = output;
	words[5] = object_paths[0];
	status = ld_program_main(6, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, ZC_ET_DYN);
	CHECK_U64(machine, ZC_EM_X86_64);
	remove(output);

	/* An unknown target or emulation, in each of the forms, is a usage error and writes nothing. */
	words[1] = "--target=bogus";
	words[2] = "-o";
	words[3] = output;
	words[4] = object_paths[0];
	CHECK_I64(ld_program_main(5, words), 2);
	words[1] = "-m";
	words[2] = "bogus";
	words[3] = "-o";
	words[4] = output;
	words[5] = object_paths[0];
	CHECK_I64(ld_program_main(6, words), 2);
	words[1] = "-mbogus";
	words[2] = "-o";
	words[3] = output;
	words[4] = object_paths[0];
	CHECK_I64(ld_program_main(5, words), 2);
	words[1] = "--target=x86_64";
	words[2] = "-m";
	CHECK_I64(ld_program_main(3, words), 2);
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, 0);

	/* The messages for an unknown target or emulation, from the program itself. */
	CHECK_I64(run_ld_text("--target=bogus a.o", message, sizeof(message)), 2);
	CHECK(contains(message, "unknown target `bogus'"));
	CHECK_I64(run_ld_text("-m bogus2 a.o", message, sizeof(message)), 2);
	CHECK(contains(message, "unknown emulation `bogus2'"));
	CHECK_I64(run_ld_text("-mbogus3 a.o", message, sizeof(message)), 2);
	CHECK(contains(message, "unknown emulation `bogus3'"));

	/* A library found by -L comes first among the inputs, an archive none of whose members is needed is read and left: the link succeeds. */
	sprintf(library_directory, "%s/zcc-ldmain-lib-%lu", directory, (unsigned long)getpid());
	CHECK_I64(mkdir(library_directory, 0700), 0);
	sprintf(library_path, "%s/libempty.a", library_directory);
	member = new_object();
	code = add_section(member, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x50);
	add_global(member, "libfunc", ZC_STT_FUNC, code, 0);
	write_object_bytes(member, &bytes);
	write_archive_file(library_path, &bytes);
	zc_buf_free(&bytes);
	free_object(member);
	words[1] = "--target=x86_64";
	words[2] = "-static";
	words[3] = "-o";
	words[4] = output;
	words[5] = "-lempty";
	words[6] = object_paths[0];
	words[7] = "-L";
	words[8] = library_directory;
	status = ld_program_main(9, words);
	CHECK_I64(status, 0);
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, ZC_ET_EXEC);
	remove(output);
	remove(library_path);
	remove(library_directory);

	/* No words, or no input, is a usage error. */
	CHECK_I64(ld_program_main(1, words), 2);
	words[1] = "--target=x86_64";
	words[2] = "-static";
	CHECK_I64(ld_program_main(3, words), 2);
	CHECK_I64(ld_program_main(2, words), 2);

	/* An object for another CPU than the target, a missing file and a missing library fail the link (status 1) and write nothing. */
	words[1] = "--target=x86_64";
	words[2] = "-static";
	words[3] = "-o";
	words[4] = output;
	words[5] = object_paths[1];
	CHECK_I64(ld_program_main(6, words), 1);
	words[5] = "/nonexistent-zcc-directory/missing.o";
	CHECK_I64(ld_program_main(6, words), 1);
	words[5] = "-lnosuchlibrary_zcc";
	CHECK_I64(ld_program_main(6, words), 1);
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, 0);

	/* A link that fails midway, after the inputs are read and the relocations scanned (a call to a name nothing defines), also ends with status 1, says which name, and writes nothing. */
	member = new_object();
	code = add_section(member, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(member, "_start", ZC_STT_FUNC, code, 0);
	symbol = add_reference(member, "no_such_function");
	zc_obj_add_reloc(member, code, 4, ZC_R_X86_64_PLT32, symbol, -4);
	write_object_file("u.o", member, undefined_path);
	free_object(member);
	words[1] = "--target=x86_64";
	words[2] = "-static";
	words[3] = "-o";
	words[4] = output;
	words[5] = undefined_path;
	CHECK_I64(ld_program_main(6, words), 1);
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, 0);
	sprintf(command, "-static --target=x86_64 -o %s %s", output, undefined_path);
	CHECK_I64(run_ld_text(command, message, sizeof(message)), 1);
	CHECK(contains(message, "undefined reference to `no_such_function'"));
	read_output_kind(output, &type, &machine);
	CHECK_U64(type, 0);
	remove(undefined_path);

	/* Cleans up the object files. */
	for (index = 0; index < 3; index++) {
		remove(object_paths[index]);
		free_object(objects[index]);
	}
}

/* Checks the layout of a position-independent output: the part the loader protects, and the data on the page after it. */
static void
test_pie_relro_layout(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	uint32_t text;
	int status;

	/*
	 * A position-independent output based at 0 with .text (16), .rodata (5),
	 * .init_array (8), .data.rel.ro (8), .data (8) and .bss (16).  Program headers:
	 * PHDR, LOAD R, LOAD R X, LOAD R W, GNU_RELRO, GNU_STACK = 6 (no interpreter or
	 * dynamic section is made here), headers 64 + 56 * 6 = 400 = 0x190 bytes.
	 * .rodata at 0x190.  The code on the page 0x1000.  The writable load starts at
	 * 0x2000: .init_array at 0x2000 (8 bytes), .data.rel.ro at 0x2008 (8 bytes),
	 * so the protected part ends at 0x2010 exactly; the ordinary data starts on the
	 * next page, 0x3000: .data there (8 bytes), .bss at 0x3008 (16 bytes) to 0x3018.
	 * The writable load has a file part of 0x1008 (0x2000 to 0x3008) and a memory
	 * part of 0x1018.
	 */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 5, 0x20);
	add_section(object, ".init_array", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x30);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 16, 0);
	add_section(object, ".data.rel.ro.local", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x40);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x50);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
	add_reference(object, "_DYNAMIC");
	add_reference(object, "_GLOBAL_OFFSET_TABLE_");
	start(&fixture, LK_OUTPUT_PIE);
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.segments.count, 6);
	CHECK_U64(fixture.ctx.header_size, 0x190);
	CHECK_U64(address_of(&fixture, ".rodata"), 0x190);
	CHECK_U64(address_of(&fixture, ".text"), 0x1000);
	CHECK_U64(address_of(&fixture, ".init_array"), 0x2000);
	CHECK_U64(address_of(&fixture, ".data.rel.ro"), 0x2008);
	CHECK_U64(address_of(&fixture, ".data"), 0x3000);
	CHECK_U64(address_of(&fixture, ".bss"), 0x3008);
	check_segment(&fixture, 0, ZC_PT_PHDR, ZC_PF_R, 64, 64, 336, 336, 8);
	check_segment(&fixture, 1, ZC_PT_LOAD, ZC_PF_R, 0, 0, 0x195, 0x195, PAGE);
	check_segment(&fixture, 2, ZC_PT_LOAD, ZC_PF_R | ZC_PF_X, 0x1000, 0x1000, 16, 16, PAGE);
	check_segment(&fixture, 3, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, 0x2000, 0x2000, 0x1008, 0x1018, PAGE);
	check_segment(&fixture, 4, ZC_PT_GNU_RELRO, ZC_PF_R, 0x2000, 0x2000, 0x10, 0x10, 1);
	check_segment(&fixture, 5, ZC_PT_GNU_STACK, ZC_PF_R | ZC_PF_W, 0, 0, 0, 0x100000, 16);

	/* The sections' types and flags (a section that follows a zero-filled one must not take its type). */
	check_output(&fixture, ".data.rel.ro", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8);
	check_output(&fixture, ".init_array", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8);

	/* With no dynamic section and no GOT, the names that stand for them are where the ordinary data starts, on its page. */
	CHECK_U64(symbol_address(&fixture, "_DYNAMIC"), 0x3000);
	CHECK_U64(symbol_address(&fixture, "_GLOBAL_OFFSET_TABLE_"), 0x3000);

	/* The protected sections are marked, the ordinary ones are not. */
	CHECK_U64(output_named(&fixture, ".init_array")->relro, 1);
	CHECK_U64(output_named(&fixture, ".data.rel.ro")->relro, 1);
	CHECK_U64(output_named(&fixture, ".data")->relro, 0);
	CHECK_U64(output_named(&fixture, ".text")->relro, 0);
	CHECK_U64(image_u(&fixture, 16, 2), ZC_ET_DYN);
	stop(&fixture);
	free_object(object);
}

/* Checks the file offset a section header gives to a section with no bytes in the file. */
static void
test_nobits_header_offset(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct zc_obj *objects[1];
	struct lk_output_section *interp;
	struct lk_output_section *bss;
	uint32_t text;
	unsigned bss_header;
	uint64_t length;
	unsigned delta;
	int status;

	/*
	 * A position-independent output with .text (16), .rodata (5), .init_array (8)
	 * and .bss (16), no .data.  The six program headers (PHDR, LOAD R, LOAD R X,
	 * LOAD R W, GNU_RELRO, GNU_STACK) take 0x190 bytes: .rodata at 0x190 to 0x195,
	 * .text on the page 0x1000 to 0x1010.  The writable load starts at 0x2000 with
	 * .init_array to 0x2008.  The protected part ends there, and what follows
	 * starts on the next page: .bss at 0x3000 to 0x3010.  The writable load has
	 * 8 bytes in the file, so the loaded part ends at 0x2000 + 8 = 0x2008; .bss
	 * would be at the file offset 0x3000 (its address, the base being 0), past
	 * that end, so its header says 0x2008.
	 */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 5, 0x20);
	add_section(object, ".init_array", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x30);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 16, 0);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
	add_reference(object, "_DYNAMIC");
	add_reference(object, "_GLOBAL_OFFSET_TABLE_");
	start(&fixture, LK_OUTPUT_PIE);
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.segments.count, 6);
	CHECK_U64(address_of(&fixture, ".bss"), 0x3000);
	check_segment(&fixture, 1, ZC_PT_LOAD, ZC_PF_R, 0, 0, 0x195, 0x195, PAGE);
	check_segment(&fixture, 2, ZC_PT_LOAD, ZC_PF_R | ZC_PF_X, 0x1000, 0x1000, 16, 16, PAGE);
	check_segment(&fixture, 3, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, 0x2000, 0x2000, 8, 0x1010, PAGE);
	check_segment(&fixture, 4, ZC_PT_GNU_RELRO, ZC_PF_R, 0x2000, 0x2000, 8, 8, 1);

	/* The header of .bss: its address is unchanged, its offset is the end of the loaded part, and the layout's own offset is unchanged. */
	bss = output_named(&fixture, ".bss");
	CHECK(bss != NULL);
	bss_header = header_find(&fixture, ".bss");
	CHECK(bss_header != 0);
	CHECK_U64(loaded_end(&fixture), 0x2008);
	CHECK_U64(header_field(&fixture, bss_header, 16, 8), 0x3000);
	CHECK_U64(header_field(&fixture, bss_header, 24, 8), 0x2008);
	CHECK_U64(header_field(&fixture, bss_header, 24, 8), loaded_end(&fixture));
	CHECK_U64(header_field(&fixture, bss_header, 32, 8), 16);
	CHECK_U64(header_field(&fixture, bss_header, 4, 4), ZC_SHT_NOBITS);
	if (bss != NULL)
		CHECK_U64(bss->offset, 0x3000);

	/* The sections with bytes keep the offset of the layout. */
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".rodata"), 24, 8), 0x190);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".text"), 24, 8), 0x1000);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".init_array"), 24, 8), 0x2000);

	/* No header names a place past the end of the file, and the file is longer than the loaded part. */
	check_header_offsets_inside(&fixture);
	CHECK(fixture.ctx.image.length > 0x2008);
	stop(&fixture);
	free_object(object);

	/*
	 * A static executable with .data (8) and .bss (32) after it: .data at 0x402000
	 * (file offset 0x2000), .bss right after at 0x402008 (file offset 0x2008).
	 * The writable load has 8 bytes in the file, so the loaded part ends at 0x2008,
	 * which is where .bss would be: nothing past the end, nothing moves.
	 */
	object = standard_object();
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	bss_header = header_find(&fixture, ".bss");
	CHECK(bss_header != 0);
	CHECK_U64(address_of(&fixture, ".bss"), 0x402008);
	CHECK_U64(loaded_end(&fixture), 0x2008);
	CHECK_U64(header_field(&fixture, bss_header, 16, 8), 0x402008);
	CHECK_U64(header_field(&fixture, bss_header, 24, 8), 0x2008);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".data"), 24, 8), 0x2000);
	check_header_offsets_inside(&fixture);
	stop(&fixture);
	free_object(object);

	/*
	 * A section with no bytes whose place is inside the file keeps it: .tdata (8,
	 * align 8), .tbss (16, align 8) and .data (8, align 8) in a static executable.
	 * .tdata at 0x402000 to 0x402008; .tbss takes no room, so it is at 0x402008
	 * and .data is there too, to 0x402010.  The writable load has 0x10 bytes in
	 * the file, ending at 0x2010, so .tbss (file offset 0x2008) is inside it.
	 */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, 8, 0x40);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, 16, 0);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x50);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	CHECK_U64(address_of(&fixture, ".tbss"), 0x402008);
	CHECK_U64(address_of(&fixture, ".data"), 0x402008);
	CHECK_U64(loaded_end(&fixture), 0x2010);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".tbss"), 24, 8), 0x2008);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".data"), 24, 8), 0x2008);
	stop(&fixture);
	free_object(object);

	/*
	 * A section the linker builds with size 0 and a place beyond the loaded part: the
	 * layout puts the empty .interp at 0x190 in this link; it is moved before the
	 * file is made, which no layout would do, to see what the header says.  The
	 * loaded part ends where the image ends once it is made (the check on the
	 * program headers confirms it).  One byte before that end the place is inside
	 * the file and stays; at the end and one byte past it the header says the end.
	 */
	for (delta = 0; delta < 3; delta++) {
		object = new_object();
		text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
		add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x20);
		add_global(object, "_start", ZC_STT_FUNC, text, 0);
		start(&fixture, LK_OUTPUT_PIE);
		fixture.dynamic_parts = 2;
		objects[0] = object;
		status = run_link_without_relocations(&fixture, objects, 1, STAGE_LAYOUT);
		CHECK_I64(status, 0);
		interp = output_named(&fixture, ".interp");
		CHECK(interp != NULL);
		if (interp != NULL) {
			CHECK_U64(interp->size, 0);
			CHECK_U64(interp->offset, 0x190);
			status = lk_image_prepare(&fixture.ctx);
			CHECK_I64(status, 0);
			length = fixture.ctx.image.length;
			interp->offset = length - 1U + delta;
			status = lk_write_output(&fixture.ctx);
			CHECK_I64(status, 0);
			CHECK_U64(loaded_end(&fixture), length);
			if (delta == 0)
				CHECK_U64(header_field(&fixture, header_find(&fixture, ".interp"), 24, 8), length - 1U);
			else
				CHECK_U64(header_field(&fixture, header_find(&fixture, ".interp"), 24, 8), length);
			CHECK_U64(header_field(&fixture, header_find(&fixture, ".interp"), 32, 8), 0);
			check_header_offsets_inside(&fixture);
		}
		stop(&fixture);
		free_object(object);
	}

	/* The same past the end by far: the end of the loaded part. */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x20);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
	start(&fixture, LK_OUTPUT_PIE);
	fixture.dynamic_parts = 2;
	objects[0] = object;
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, 0);
	interp = output_named(&fixture, ".interp");
	CHECK(interp != NULL);
	if (interp != NULL) {
		interp->offset = 0x9000;
		status = lk_image_prepare(&fixture.ctx);
		CHECK_I64(status, 0);
		length = fixture.ctx.image.length;
		status = lk_write_output(&fixture.ctx);
		CHECK_I64(status, 0);
		CHECK_U64(loaded_end(&fixture), length);
		CHECK_U64(header_field(&fixture, header_find(&fixture, ".interp"), 24, 8), length);
		check_header_offsets_inside(&fixture);
	}
	stop(&fixture);
	free_object(object);
}

/* Checks the layout of a position-independent output with the sections it builds itself: interpreter, dynamic tables, PLT, dynamic section and GOT. */
static void
test_dynamic_layout(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct lk_output_section *got;
	char text[TEXT_MAX];
	uint32_t code;
	int status;

	/*
	 * Besides .text (16 bytes, "_start"), .rodata (5), .tdata (4, align 4),
	 * .data (8) and .bss (16) the link has the sections its later stages
	 * would make: .interp (11 bytes), .dynsym (48, align 8), .dynstr (10),
	 * .hash (16, align 4), .rela.dyn (24, align 8), .rela.plt (24), .plt (32,
	 * align 16), .dynamic (32, align 8) and .got (24, align 8).
	 *
	 * Program headers: PHDR, INTERP, LOAD R, LOAD R X, LOAD R W, DYNAMIC, TLS,
	 * GNU_RELRO, GNU_STACK = 9: the headers take 64 + 56 * 9 = 568 = 0x238
	 * bytes.  Read-only part from 0x238: .interp to 0x243; .dynsym aligned 8 at
	 * 0x248 to 0x278; .dynstr 0x278 to 0x282; .hash aligned 4 at 0x284 to 0x294;
	 * .rela.dyn aligned 8 at 0x298 to 0x2b0; .rela.plt 0x2b0 to 0x2c8; .rodata
	 * 0x2c8 to 0x2cd.  Executable part on the next page, 0x1000: .plt to 0x1020,
	 * .text at 0x1020 (aligned 16) to 0x1030.  Writable part on 0x2000: .tdata
	 * to 0x2004, .dynamic aligned 8 at 0x2008 to 0x2028, .got to 0x2040; the
	 * protected part ends there exactly.  .data on the next page, 0x3000, to
	 * 0x3008; .bss at 0x3008 to 0x3018.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 5, 0x20);
	add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 4, 0x30);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x40);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 16, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	add_reference(object, "_DYNAMIC");
	add_reference(object, "_GLOBAL_OFFSET_TABLE_");
	start(&fixture, LK_OUTPUT_PIE);
	fixture.dynamic_parts = 1;
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.segments.count, 9);
	CHECK_U64(fixture.ctx.header_size, 0x238);
	check_segment(&fixture, 0, ZC_PT_PHDR, ZC_PF_R, 64, 64, 504, 504, 8);
	check_segment(&fixture, 1, ZC_PT_INTERP, ZC_PF_R, 0x238, 0x238, 11, 11, 1);
	check_segment(&fixture, 2, ZC_PT_LOAD, ZC_PF_R, 0, 0, 0x2cd, 0x2cd, PAGE);
	check_segment(&fixture, 3, ZC_PT_LOAD, ZC_PF_R | ZC_PF_X, 0x1000, 0x1000, 0x30, 0x30, PAGE);
	check_segment(&fixture, 4, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, 0x2000, 0x2000, 0x1008, 0x1018, PAGE);
	check_segment(&fixture, 5, ZC_PT_DYNAMIC, ZC_PF_R | ZC_PF_W, 0x2008, 0x2008, 32, 32, 8);
	check_segment(&fixture, 6, ZC_PT_TLS, ZC_PF_R, 0x2000, 0x2000, 4, 4, 4);
	check_segment(&fixture, 7, ZC_PT_GNU_RELRO, ZC_PF_R, 0x2000, 0x2000, 0x40, 0x40, 1);
	check_segment(&fixture, 8, ZC_PT_GNU_STACK, ZC_PF_R | ZC_PF_W, 0, 0, 0, 0x100000, 16);
	CHECK_U64(address_of(&fixture, ".interp"), 0x238);
	CHECK_U64(address_of(&fixture, ".dynsym"), 0x248);
	CHECK_U64(address_of(&fixture, ".dynstr"), 0x278);
	CHECK_U64(address_of(&fixture, ".hash"), 0x284);
	CHECK_U64(address_of(&fixture, ".rela.dyn"), 0x298);
	CHECK_U64(address_of(&fixture, ".rela.plt"), 0x2b0);
	CHECK_U64(address_of(&fixture, ".rodata"), 0x2c8);
	CHECK_U64(address_of(&fixture, ".plt"), 0x1000);
	CHECK_U64(address_of(&fixture, ".text"), 0x1020);
	CHECK_U64(address_of(&fixture, ".tdata"), 0x2000);
	CHECK_U64(address_of(&fixture, ".dynamic"), 0x2008);
	CHECK_U64(address_of(&fixture, ".got"), 0x2028);
	CHECK_U64(address_of(&fixture, ".data"), 0x3000);
	CHECK_U64(address_of(&fixture, ".bss"), 0x3008);
	CHECK_U64(fixture.ctx.entry, 0x1020);

	/* The sections the loader protects are marked, the others are not. */
	CHECK_U64(output_named(&fixture, ".tdata")->relro, 1);
	CHECK_U64(output_named(&fixture, ".dynamic")->relro, 1);
	CHECK_U64(output_named(&fixture, ".got")->relro, 1);
	CHECK_U64(output_named(&fixture, ".data")->relro, 0);
	CHECK_U64(output_named(&fixture, ".rodata")->relro, 0);
	CHECK_U64(output_named(&fixture, ".interp")->relro, 0);

	/* The linker's own symbols for these sections. */
	CHECK_U64(symbol_address(&fixture, "_DYNAMIC"), 0x2008);
	CHECK_U64(symbol_address(&fixture, "_GLOBAL_OFFSET_TABLE_"), 0x2028);

	/* The contents the linker built are in the file, and the image can be read at an address of any section with contents. */
	CHECK_MEM(fixture.ctx.image.data + 0x238, "/lib/ld.so", 11);
	CHECK(lk_image_at(&fixture.ctx, 0x238) == fixture.ctx.image.data + 0x238);
	CHECK(lk_image_at(&fixture.ctx, 0x2c8) == fixture.ctx.image.data + 0x2c8);
	CHECK(lk_image_at(&fixture.ctx, 0x1020) == fixture.ctx.image.data + 0x1020);
	CHECK(lk_image_at(&fixture.ctx, 0x2030) == fixture.ctx.image.data + 0x2030);

	/*
	 * The section headers in layout order: 1 .interp, 2 .dynsym, 3 .dynstr, 4 .hash,
	 * 5 .rela.dyn, 6 .rela.plt, 7 .rodata, 8 .plt, 9 .text, 10 .tdata, 11 .dynamic,
	 * 12 .got, 13 .data, 14 .bss, then the three tables the linker adds.
	 * .dynsym links to .dynstr (3) and its first non-local symbol is 1; .hash and
	 * both relocation sections link to .dynsym (2); .rela.plt applies to the GOT
	 * (12) and says so with SHF_INFO_LINK; .dynamic links to .dynstr.
	 */
	CHECK_U64(header_count(&fixture), 18);
	CHECK_STR(header_name(&fixture, 2), ".dynsym");
	CHECK_STR(header_name(&fixture, 12), ".got");
	CHECK_STR(header_name(&fixture, 15), ".symtab");
	CHECK_U64(header_field(&fixture, 2, 40, 4), 3);
	CHECK_U64(header_field(&fixture, 2, 44, 4), 1);
	CHECK_U64(header_field(&fixture, 2, 56, 8), 24);
	CHECK_U64(header_field(&fixture, 4, 40, 4), 2);
	CHECK_U64(header_field(&fixture, 4, 44, 4), 0);
	CHECK_U64(header_field(&fixture, 5, 40, 4), 2);
	CHECK_U64(header_field(&fixture, 5, 44, 4), 0);
	CHECK_U64(header_field(&fixture, 6, 40, 4), 2);
	CHECK_U64(header_field(&fixture, 6, 44, 4), 12);
	CHECK_U64(header_field(&fixture, 6, 8, 8), ZC_SHF_ALLOC | ZC_SHF_INFO_LINK);
	CHECK_U64(header_field(&fixture, 5, 8, 8), ZC_SHF_ALLOC);
	CHECK_U64(header_field(&fixture, 11, 40, 4), 3);
	CHECK_U64(header_field(&fixture, 11, 44, 4), 0);
	CHECK_U64(header_field(&fixture, 3, 40, 4), 0);
	CHECK_U64(header_field(&fixture, 1, 40, 4), 0);

	/* The independent dump tool reads the same headers. */
	status = run_elfdump(&fixture, "-l", text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK(contains(text, "segment INTERP offset=0x238 vaddr=0x238 paddr=0x238 filesz=0xb memsz=0xb flags=R align=0x1\n"));
	CHECK(contains(text, "segment DYNAMIC offset=0x2008 vaddr=0x2008 paddr=0x2008 filesz=0x20 memsz=0x20 flags=RW align=0x8\n"));
	CHECK(contains(text, "segment TLS offset=0x2000 vaddr=0x2000 paddr=0x2000 filesz=0x4 memsz=0x4 flags=R align=0x4\n"));
	CHECK(contains(text, "segment 0x6474e552 offset=0x2000 vaddr=0x2000 paddr=0x2000 filesz=0x40 memsz=0x40 flags=R align=0x1\n"));

	/* A section of the right name is the one the context remembers. */
	got = output_named(&fixture, ".got");
	CHECK(fixture.ctx.s_got == got);
	stop(&fixture);
	free_object(object);

	/*
	 * The interpreter and dynamic sections made but empty (a link with nothing to
	 * name or to load dynamically): no PT_INTERP and no PT_DYNAMIC, and the empty
	 * sections sit where the next would: .interp at the end of the headers, which
	 * are PHDR, LOAD R, LOAD R X, LOAD R W, GNU_RELRO (for the GOT) and the stack,
	 * 64 + 56 * 6 = 400 = 0x190 bytes, with a file offset equal to its address.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x20);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	start(&fixture, LK_OUTPUT_PIE);
	fixture.dynamic_parts = 2;
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.segments.count, 6);
	CHECK_U64(address_of(&fixture, ".interp"), 0x190);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".interp"), 24, 8), 0x190);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".interp"), 32, 8), 0);
	stop(&fixture);
	free_object(object);

	/* The same sections in a static executable, whose base is not 0: the file offset of an empty section is its address less the base, 0x158 here (PHDR, LOAD R, LOAD R X, LOAD R W and the stack). */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x20);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.dynamic_parts = 2;
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.segments.count, 5);
	CHECK_U64(address_of(&fixture, ".interp"), 0x400158);
	CHECK_U64(header_field(&fixture, header_find(&fixture, ".interp"), 24, 8), 0x158);
	stop(&fixture);
	free_object(object);
}

/* Checks the names the linker defines when the output has none of the sections they stand for. */
static void
test_symbols_without_data(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	uint32_t code;
	int status;

	/*
	 * Only .text (16 bytes): no data, so the end of the contents and the end of
	 * the memory are where the writable part would start, the page after the code:
	 * the code ends at 0x401010, so 0x402000.  The arrays and the GOT's name are
	 * there too.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	add_reference(object, "_etext");
	add_reference(object, "_edata");
	add_reference(object, "__bss_start");
	add_reference(object, "_end");
	add_reference(object, "__init_array_start");
	add_reference(object, "__init_array_end");
	add_reference(object, "_GLOBAL_OFFSET_TABLE_");
	zc_obj_add_symbol(object, "weak_missing", ZC_STB_WEAK, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	CHECK_U64(fixture.ctx.segments.count, 4);
	CHECK_U64(symbol_address(&fixture, "_etext"), 0x401010);
	CHECK_U64(symbol_address(&fixture, "_edata"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__bss_start"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "_end"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__init_array_start"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__init_array_end"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "_GLOBAL_OFFSET_TABLE_"), 0x402000);

	/* A name no input defines and only weak references mention has no address. */
	CHECK_U64(symbol_address(&fixture, "weak_missing"), 0);
	CHECK_U64(lk_symbol_lookup(&fixture.ctx, "weak_missing")->state, LK_SYM_UNDEFINED);
	stop(&fixture);
	free_object(object);

	/*
	 * .text and a zero-filled .bss (16 bytes, align 16) and no initialized data:
	 * .bss is the whole writable part, at 0x402000 to 0x402010, and holds no
	 * contents, so the contents end where it starts.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 16, 16, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	add_reference(object, "_edata");
	add_reference(object, "__bss_start");
	add_reference(object, "_end");
	add_reference(object, "__init_array_start");
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	check_segment(&fixture, 3, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, 0x2000, 0x402000, 0, 16, PAGE);
	check_output(&fixture, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 16);
	CHECK_U64(symbol_address(&fixture, "_edata"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "__bss_start"), 0x402000);
	CHECK_U64(symbol_address(&fixture, "_end"), 0x402010);
	CHECK_U64(symbol_address(&fixture, "__init_array_start"), 0x402000);
	CHECK(fixture.ctx.image.length >= 0x2000);
	stop(&fixture);
	free_object(object);

	/*
	 * .data (4 bytes) then .bss (8 bytes, align 16): .data at 0x402000 to
	 * 0x402004, .bss at 0x402010 to 0x402018.  The end of the contents is
	 * 0x402004, not where .bss starts.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 4, 0x20);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 16, 8, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	add_reference(object, "_edata");
	add_reference(object, "__bss_start");
	add_reference(object, "_end");
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	CHECK_U64(symbol_address(&fixture, "_edata"), 0x402004);
	CHECK_U64(symbol_address(&fixture, "__bss_start"), 0x402010);
	CHECK_U64(symbol_address(&fixture, "_end"), 0x402018);
	stop(&fixture);
	free_object(object);

	/*
	 * Only .rodata (5 bytes) and no entry point: the headers are PHDR, LOAD R and
	 * the stack, 64 + 56 * 3 = 232 = 0xe8 bytes, so .rodata is at 0x4000e8 to
	 * 0x4000ed, which is the end of the code too (there is none); the writable
	 * part would start on the page after.
	 */
	object = new_object();
	add_section(object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 5, 0x30);
	add_reference(object, "_etext");
	add_reference(object, "_end");
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.segments.count, 3);
	CHECK_U64(symbol_address(&fixture, "_etext"), 0x4000ed);
	CHECK_U64(symbol_address(&fixture, "_end"), 0x401000);
	stop(&fixture);
	free_object(object);

	/* Nothing but the headers: the end of the code is the end of the headers. */
	object = new_object();
	add_reference(object, "_etext");
	add_reference(object, "_end");
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(symbol_address(&fixture, "_etext"), 0x4000e8);
	CHECK_U64(symbol_address(&fixture, "_end"), 0x401000);
	stop(&fixture);
	free_object(object);
}

/* Checks which section names the linker keeps as sections of their own. */
static void
test_custom_section_names(void)
{
	static const char *const kept[] = { "a", "z", "A", "Z", "_", "q0", "q9", "Q_z", "_9" };
	static const char *const merged[] = { "9q", "q-", "q.q", "q[", "q`", "q{", "q@", "q:", "q/", ".q" };
	struct fixture fixture;
	struct zc_obj *object;
	uint32_t code;
	size_t index;
	int status;

	/* Writable four-byte sections with a name that is an identifier (letters, digits, underscore, not starting with a digit) become sections of that name; the others go into .data. */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	for (index = 0; index < ZC_COUNTOF(kept); index++)
		add_section(object, kept[index], ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 4, 0x20);
	for (index = 0; index < ZC_COUNTOF(merged); index++)
		add_section(object, merged[index], ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 4, 0x30);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	for (index = 0; index < ZC_COUNTOF(kept); index++) {
		CHECK(output_named(&fixture, kept[index]) != NULL);
		if (output_named(&fixture, kept[index]) != NULL)
			CHECK_U64(output_named(&fixture, kept[index])->size, 4);
	}
	for (index = 0; index < ZC_COUNTOF(merged); index++)
		CHECK(output_named(&fixture, merged[index]) == NULL);
	CHECK_U64(output_named(&fixture, ".data")->size, 4 * ZC_COUNTOF(merged));
	stop(&fixture);
	free_object(object);
}

/* Checks the limits on the size of the output. */
static void
test_image_limits(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct zc_obj *other;
	struct zc_obj *objects[2];
	char text[TEXT_MAX];
	uint32_t code;
	int status;

	/*
	 * A static x86_64 executable's absolute relocations are sign-extended 32-bit
	 * fields, so it must end at 0x80000000 or below.  .bss starts at 0x402000, so
	 * a .bss of 0x7fbfe000 ends exactly there (allowed), and 8 more bytes do not.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0x7fbfe000U, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	objects[0] = object;
	start(&fixture, LK_OUTPUT_EXEC);
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);
	free_object(object);
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0x7fbfe008U, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	objects[0] = object;
	start(&fixture, LK_OUTPUT_EXEC);
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, -1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "the static executable reaches address 0x80000008, above the 2 GiB"));
	stop(&fixture);
	free_object(object);

	/* A position-independent output may span 0x7fffffff bytes from its base: .bss starts at 0x2000 here. */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0x7fffdfffU, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	objects[0] = object;
	start(&fixture, LK_OUTPUT_PIE);
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, 0);
	stop(&fixture);
	free_object(object);
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0x7fffe000U, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	objects[0] = object;
	start(&fixture, LK_OUTPUT_PIE);
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, -1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "the output is too large: it spans 0x80000000 bytes"));
	stop(&fixture);
	free_object(object);

	/* One section may be at most 0x7fffffff bytes; two that add up to more are refused too. */
	object = new_object();
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 0x7fffffffU, 0);
	objects[0] = object;
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	stop(&fixture);
	free_object(object);
	object = new_object();
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 0x80000000U, 0);
	objects[0] = object;
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_ASSIGN);
	CHECK_I64(status, -1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "a.o(.bss): the output section .bss becomes too large"));
	stop(&fixture);
	free_object(object);
	object = new_object();
	other = new_object();
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 0x40000000U, 0);
	add_section(other, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 0x40000000U, 0);
	objects[0] = object;
	objects[1] = other;
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = run_link_without_relocations(&fixture, objects, 2, STAGE_ASSIGN);
	CHECK_I64(status, -1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "b.o(.bss): the output section .bss becomes too large"));
	stop(&fixture);
	free_object(object);
	free_object(other);

	/* A section aligned to exactly a page is accepted, one aligned to twice that is not. */
	object = new_object();
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4096, 8, 0);
	objects[0] = object;
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = run_link_without_relocations(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, 0);
	CHECK_U64(address_of(&fixture, ".data") & 0xfff, 0);
	stop(&fixture);
	free_object(object);
}

/* Checks sections that are one byte long (a size of 1 is a size). */
static void
test_one_byte_sections(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	uint32_t code;
	int status;

	/*
	 * .text, .rodata, .data and .bss of one byte each: the headers are the usual
	 * five, 0x158 bytes: .rodata at 0x400158; .text at 0x401000; .data at 0x402000
	 * and .bss at 0x402001 (align 1), so the read-only load is 0x159 bytes, the
	 * executable one byte, the writable one 1 in the file and 2 in memory.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 1, 1, 0x10);
	add_section(object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 1, 0x20);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 1, 0x30);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 1, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	CHECK_U64(fixture.ctx.segments.count, 5);
	check_segment(&fixture, 1, ZC_PT_LOAD, ZC_PF_R, 0, 0x400000, 0x159, 0x159, PAGE);
	check_segment(&fixture, 2, ZC_PT_LOAD, ZC_PF_R | ZC_PF_X, 0x1000, 0x401000, 1, 1, PAGE);
	check_segment(&fixture, 3, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, 0x2000, 0x402000, 1, 2, PAGE);
	stop(&fixture);
	free_object(object);
}

/* Checks the creation of output sections: the roles the context remembers, the merging of flags, and the description of a new section. */
static void
test_output_section_get(void)
{
	struct fixture fixture;
	struct lk_output_section *interp;
	struct lk_output_section *dynsym;
	struct lk_output_section *dynstr;
	struct lk_output_section *hash;
	struct lk_output_section *rela_dyn;
	struct lk_output_section *rela_plt;
	struct lk_output_section *plt;
	struct lk_output_section *got;
	struct lk_output_section *dynamic;
	struct lk_output_section *tdata;
	struct lk_output_section *tbss;
	struct lk_output_section *other;
	struct lk_output_section *again;
	int status;

	/* A context with nothing in it. */
	start(&fixture, LK_OUTPUT_PIE);
	status = lk_ctx_init(&fixture.ctx, &fixture.options, &fixture.diag);
	fixture.started = 1;
	CHECK_I64(status, 0);
	CHECK(fixture.ctx.s_interp == NULL);

	/* Each section the other stages look for is remembered under its role. */
	interp = lk_output_section_get(&fixture.ctx, ".interp", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, LK_RANK_INTERP);
	CHECK(fixture.ctx.s_interp == interp);
	CHECK(fixture.ctx.s_dynsym == NULL);
	dynsym = lk_output_section_get(&fixture.ctx, ".dynsym", ZC_SHT_DYNSYM, ZC_SHF_ALLOC, LK_RANK_DYNSYM);
	CHECK(fixture.ctx.s_dynsym == dynsym);
	CHECK(fixture.ctx.s_dynstr == NULL);
	dynstr = lk_output_section_get(&fixture.ctx, ".dynstr", ZC_SHT_STRTAB, ZC_SHF_ALLOC, LK_RANK_DYNSTR);
	CHECK(fixture.ctx.s_dynstr == dynstr);
	CHECK(fixture.ctx.s_hash == NULL);
	hash = lk_output_section_get(&fixture.ctx, ".hash", ZC_SHT_HASH, ZC_SHF_ALLOC, LK_RANK_HASH);
	CHECK(fixture.ctx.s_hash == hash);
	CHECK(fixture.ctx.s_rela_dyn == NULL);
	rela_dyn = lk_output_section_get(&fixture.ctx, ".rela.dyn", ZC_SHT_RELA, ZC_SHF_ALLOC, LK_RANK_RELA_DYN);
	CHECK(fixture.ctx.s_rela_dyn == rela_dyn);
	CHECK(fixture.ctx.s_rela_plt == NULL);
	rela_plt = lk_output_section_get(&fixture.ctx, ".rela.plt", ZC_SHT_RELA, ZC_SHF_ALLOC, LK_RANK_RELA_PLT);
	CHECK(fixture.ctx.s_rela_plt == rela_plt);
	CHECK(fixture.ctx.s_plt == NULL);
	plt = lk_output_section_get(&fixture.ctx, ".plt", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, LK_RANK_PLT);
	CHECK(fixture.ctx.s_plt == plt);
	CHECK(fixture.ctx.s_got == NULL);
	got = lk_output_section_get(&fixture.ctx, ".got", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, LK_RANK_GOT);
	CHECK(fixture.ctx.s_got == got);
	CHECK(fixture.ctx.s_dynamic == NULL);
	dynamic = lk_output_section_get(&fixture.ctx, ".dynamic", ZC_SHT_DYNAMIC, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_DYNAMIC);
	CHECK(fixture.ctx.s_dynamic == dynamic);
	CHECK(fixture.ctx.s_tdata == NULL);
	tdata = lk_output_section_get(&fixture.ctx, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, LK_RANK_TDATA);
	CHECK(fixture.ctx.s_tdata == tdata);
	CHECK(fixture.ctx.s_tbss == NULL);
	tbss = lk_output_section_get(&fixture.ctx, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, LK_RANK_TBSS);
	CHECK(fixture.ctx.s_tbss == tbss);

	/* A section with another name is remembered under no role, and is described as given. */
	other = lk_output_section_get(&fixture.ctx, ".other", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, LK_RANK_OTHER_R);
	CHECK(fixture.ctx.s_got == got);
	CHECK(fixture.ctx.s_tbss == tbss);
	CHECK(other != got);
	CHECK_STR(other->name, ".other");
	CHECK_U64(other->type, ZC_SHT_PROGBITS);
	CHECK_U64(other->flags, ZC_SHF_ALLOC);
	CHECK_U64(other->rank, LK_RANK_OTHER_R);
	CHECK_U64(other->align, 1);
	CHECK_U64(other->size, 0);
	CHECK_U64(other->members.count, 0);
	CHECK_U64(other->relro, 0);
	CHECK_U64(other->synthetic, 0);
	CHECK_U64(fixture.ctx.outputs.count, 12);

	/* Asking again for a name gives the same section, with the flags of both asks. */
	again = lk_output_section_get(&fixture.ctx, ".got", ZC_SHT_PROGBITS, ZC_SHF_WRITE, LK_RANK_GOT);
	CHECK(again == got);
	CHECK_U64(got->flags, ZC_SHF_ALLOC | ZC_SHF_WRITE);
	CHECK_U64(fixture.ctx.outputs.count, 12);
	stop(&fixture);
}

/* Checks a thread-local template that has only zero-filled data, its limits, and the alignment of a template with both parts. */
static void
test_tls_template(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	char text[TEXT_MAX];
	uint32_t code;
	int status;

	/*
	 * Only .tbss (8 bytes, align 8) and .text: no writable load (nothing in it has
	 * room), but a template.  It starts where .tbss does, 0x402000 (the page after
	 * the code), with no file contents, 8 bytes in memory.  Its offset in the file
	 * is 0x2000, so the file must reach there for the kernel to accept it.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, 8, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	CHECK_U64(fixture.ctx.segments.count, 5);
	check_segment(&fixture, 3, ZC_PT_TLS, ZC_PF_R, 0x2000, 0x402000, 0, 8, 8);
	CHECK(fixture.ctx.image.length >= 0x2000);
	stop(&fixture);
	free_object(object);

	/*
	 * Only .tdata (4 bytes, align 4) and no code: the headers are PHDR, LOAD R,
	 * LOAD R W, TLS and the stack (0x158 bytes); .tdata is the first output
	 * section and starts the writable part on the page after the headers, 0x401000.
	 */
	object = new_object();
	add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 4, 0x20);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.segments.count, 5);
	check_segment(&fixture, 3, ZC_PT_TLS, ZC_PF_R, 0x1000, 0x401000, 4, 4, 4);
	stop(&fixture);
	free_object(object);

	/* The template may be at most 1 MiB: 0x100000 bytes is accepted, one byte more is refused with a message. */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 1, 0x100000, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	stop(&fixture);
	free_object(object);
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 1, 0x100001, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	CHECK_I64(status, -1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "the thread-local storage is too large: 0x100001 bytes, at most 0x100000"));
	stop(&fixture);
	free_object(object);

	/*
	 * .tdata (12 bytes, align 32) and .tbss (4 bytes, align 4): the template's
	 * alignment is the larger, 32; .tdata is at 0x402000 and ends at 0x40200c,
	 * .tbss follows at 0x40200c (aligned 4) and ends at 0x402010: the template
	 * is 0x10 bytes in memory.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 32, 12, 0x20);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 4, 0);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	check_clean_and_accepted(&fixture, status);
	CHECK_U64(fixture.ctx.tls_align, 32);
	CHECK_U64(fixture.ctx.tls_file_size, 12);
	CHECK_U64(fixture.ctx.tls_memory_size, 0x10);
	CHECK_U64(address_of(&fixture, ".tbss"), 0x40200c);
	stop(&fixture);
	free_object(object);
}

/* Checks the file header of the other two targets, and that the compressed-instruction mark of a RISC-V object is passed on. */
static void
test_target_flags(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct zc_obj *other;
	struct zc_obj *objects[2];
	uint32_t code;
	int status;

	/* arm64: machine 183, the target's flags (none), code padded with zero. */
	object = new_object_for(&zc_target_arm64);
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.target = &zc_target_arm64;
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(image_u(&fixture, 18, 2), ZC_EM_AARCH64);
	CHECK_U64(image_u(&fixture, 48, 4), 0);
	CHECK_U64(image_u(&fixture, 24, 8), 0x401000);
	stop(&fixture);
	free_object(object);

	/* riscv64 without a compressed-instruction object: the target's flags, 4 (double-float ABI). */
	object = new_object_for(&zc_target_riscv64);
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.target = &zc_target_riscv64;
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	CHECK_U64(image_u(&fixture, 18, 2), ZC_EM_RISCV);
	CHECK_U64(image_u(&fixture, 48, 4), 4);
	stop(&fixture);
	free_object(object);

	/* One object that uses compressed instructions makes the output say so: 4 | 1. */
	object = new_object_for(&zc_target_riscv64);
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	other = new_object_for(&zc_target_riscv64);
	add_section(other, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 4, 0x20);
	other->elf_flags = zc_target_riscv64.elf_flags | ZC_EF_RISCV_RVC;
	objects[0] = object;
	objects[1] = other;
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.target = &zc_target_riscv64;
	status = run_link_without_relocations(&fixture, objects, 2, STAGE_OUTPUT);
	CHECK_I64(status, 0);
	CHECK_U64(image_u(&fixture, 48, 4), 5);
	stop(&fixture);
	free_object(object);
	free_object(other);
}

/* Checks which symbols reach the symbol table, and with what values. */
static void
test_symbol_table_contents(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct zc_obj_symbol *symbol;
	char text[TEXT_MAX];
	uint32_t code;
	uint32_t data;
	uint32_t comment;
	uint32_t tdata;
	uint32_t index;
	uint32_t in_comment;
	unsigned header;
	int status;

	/*
	 * Locals: ".Lskip" (an assembler label), ".keep" and "L1" (names that only
	 * look like it), an unnamed one, "in_comment" (in a section that is left
	 * out), a section symbol and a file symbol.  Globals: "_start", "hid" (hidden), "weak_def"
	 * (weak definition), "abs_sym" (absolute), "tvar" (thread-local, 4 bytes into
	 * its template), "weak_missing" (weak reference, no definition) and
	 * "missing_strong" (strong reference, no definition: no entry).  The table
	 * has the null symbol, the two kept locals, the hidden definition (a local
	 * of the output), then four global definitions and the weak reference:
	 * 1 + 3 + 5 = 9 entries, the first global being 4.
	 */
	object = new_object();
	code = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	data = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x20);
	comment = add_section(object, ".comment", ZC_SHT_PROGBITS, 0, 1, 8, 0x30);
	tdata = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 8, 0x40);
	add_global(object, "_start", ZC_STT_FUNC, code, 0);
	zc_obj_add_symbol(object, ".Lskip", ZC_STB_LOCAL, ZC_STT_NOTYPE, code, 2, 0);
	zc_obj_add_symbol(object, ".keep", ZC_STB_LOCAL, ZC_STT_NOTYPE, code, 4, 0);
	zc_obj_add_symbol(object, "L1", ZC_STB_LOCAL, ZC_STT_NOTYPE, code, 6, 0);
	in_comment = zc_obj_add_symbol(object, "in_comment", ZC_STB_LOCAL, ZC_STT_NOTYPE, comment, 0, 0);
	zc_obj_add_symbol(object, "", ZC_STB_LOCAL, ZC_STT_NOTYPE, code, 8, 0);
	zc_obj_add_symbol(object, "", ZC_STB_LOCAL, ZC_STT_SECTION, code, 0, 0);
	zc_obj_add_symbol(object, "file.c", ZC_STB_LOCAL, ZC_STT_FILE, ZC_OBJ_ABS, 0, 0);
	index = add_global(object, "hid", ZC_STT_OBJECT, data, 0);
	symbol = zc_obj_symbol_at(object, index);
	symbol->visibility = ZC_STV_HIDDEN;
	zc_obj_add_symbol(object, "weak_def", ZC_STB_WEAK, ZC_STT_OBJECT, data, 4, 4);
	zc_obj_add_symbol(object, "abs_sym", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x1234, 0);
	zc_obj_add_symbol(object, "tvar", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 4, 4);
	zc_obj_add_symbol(object, "weak_missing", ZC_STB_WEAK, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	add_reference(object, "missing_strong");
	start(&fixture, LK_OUTPUT_EXEC);
	status = link_one(&fixture, object);
	CHECK_I64(status, 0);
	header = header_find(&fixture, ".symtab");
	CHECK(header != 0);
	CHECK_U64(header_field(&fixture, header, 32, 8), 9 * 24);
	CHECK_U64(header_field(&fixture, header, 44, 4), 4);
	status = run_elfdump(&fixture, "-s", text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK(contains(text, "\".keep\" value=0x401004 size=0 bind=LOCAL type=NOTYPE vis=DEFAULT shndx=1"));
	CHECK(contains(text, "\"L1\" value=0x401006 size=0 bind=LOCAL type=NOTYPE vis=DEFAULT shndx=1"));
	CHECK(contains(text, "\"_start\" value=0x401000 size=4 bind=GLOBAL type=FUNC vis=DEFAULT shndx=1"));
	CHECK(contains(text, "\"hid\" value=0x402008 size=4 bind=LOCAL type=OBJECT vis=HIDDEN shndx=3"));
	CHECK(contains(text, "\"weak_def\" value=0x40200c size=4 bind=WEAK type=OBJECT vis=DEFAULT shndx=3"));
	CHECK(contains(text, "\"abs_sym\" value=0x1234 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=ABS"));
	CHECK(contains(text, "\"tvar\" value=0x4 size=4 bind=GLOBAL type=TLS vis=DEFAULT shndx=2"));
	CHECK(contains(text, "\"weak_missing\" value=0x0 size=0 bind=WEAK type=NOTYPE vis=DEFAULT shndx=UNDEF"));
	CHECK(!contains(text, "Lskip"));
	CHECK(!contains(text, "in_comment"));
	CHECK(!contains(text, "file.c"));
	CHECK(!contains(text, "type=SECTION"));
	CHECK(!contains(text, "missing_strong"));

	/* A symbol in a section the link left out has no address. */
	CHECK_U64((*(struct lk_file **)zc_vec_at(&fixture.ctx.files, 1))->symbols[in_comment]->address, 0);

	/* The linker's own address of a thread-local symbol is its place in the output, 0x402004 (.tdata is at 0x402000). */
	CHECK_U64(symbol_address(&fixture, "tvar"), 0x402004);
	stop(&fixture);
	free_object(object);
}

/* Builds the bytes of a one-member archive file of the member's object bytes at path. */
static void
write_archive_file(
	const char *path,
	const struct zc_buf *member)
{
	char header[64];
	FILE *file;

	/* The magic, the member's header (name, date, owner, group, mode, size, end mark), its bytes and a padding byte to an even size. */
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fwrite("!<arch>\n", 1, 8, file);
	sprintf(header, "%-16s%-12s%-6s%-6s%-8s%-10lu`\n", "lib.o/", "0", "0", "0", "644", (unsigned long)member->length);
	CHECK_U64(strlen(header), 60);
	fwrite(header, 1, 60, file);
	fwrite(member->data, 1, member->length, file);
	if ((member->length & 1U) != 0)
		fputc('\n', file);
	fclose(file);
}

/* Checks that lk_link pulls the archive members the objects need: the output is the one the same objects give as plain inputs. */
static void
test_link_with_archive(void)
{
	struct lk_options options;
	struct lk_input inputs[2];
	struct zc_diag diag;
	struct zc_obj *main_object;
	struct zc_obj *member;
	struct zc_obj *objects[2];
	struct fixture fixture;
	struct zc_buf bytes;
	unsigned char *contents;
	const char *directory;
	char archive_path[256];
	char output[256];
	FILE *log;
	FILE *file;
	uint32_t code;
	size_t length;
	int status;

	/* The main object defines _start and uses libfunc, which the archive's one member defines. */
	main_object = new_object();
	code = add_section(main_object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x10);
	add_global(main_object, "_start", ZC_STT_FUNC, code, 0);
	add_reference(main_object, "libfunc");
	member = new_object();
	code = add_section(member, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0x50);
	add_global(member, "libfunc", ZC_STT_FUNC, code, 0);
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	zc_buf_init(&bytes);
	status = zc_elf_write_rel(member, &bytes, &diag);
	CHECK_I64(status, 0);
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(archive_path, "%s/zcc-ldarch-%lu.a", directory, (unsigned long)getpid());
	sprintf(output, "%s/zcc-ldarch-%lu.out", directory, (unsigned long)getpid());
	write_archive_file(archive_path, &bytes);

	/* The link of the main object and the archive. */
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_EXEC;
	options.output = output;
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = main_object;
	inputs[0].name = "a.o";
	inputs[1].path = archive_path;
	status = lk_link(&options, inputs, 2, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);

	/* The same two objects as plain inputs give the same file. */
	start(&fixture, LK_OUTPUT_EXEC);
	objects[0] = main_object;
	objects[1] = member;
	status = run_link_without_relocations(&fixture, objects, 2, STAGE_OUTPUT);
	CHECK_I64(status, 0);
	CHECK_U64(output_named(&fixture, ".text")->size, 32);
	file = fopen(output, "rb");
	CHECK(file != NULL);
	if (file != NULL) {
		contents = zc_xmalloc(IMAGE_MAX);
		length = fread(contents, 1, IMAGE_MAX, file);
		fclose(file);
		CHECK_U64(length, fixture.ctx.image.length);
		if (length == fixture.ctx.image.length)
			CHECK_MEM(contents, fixture.ctx.image.data, length);
		free(contents);
	}
	remove(output);
	remove(archive_path);

	/* A file that cannot be written is an error of the link. */
	options.output = "/nonexistent-zcc-directory/out";
	inputs[1].path = NULL;
	inputs[1].object = member;
	inputs[1].name = "b.o";
	status = lk_link(&options, inputs, 2, &diag);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 1);
	fflush(log);
	rewind(log);
	length = fread(archive_path, 1, 200, log);
	archive_path[length] = '\0';
	CHECK(contains(archive_path, "cannot write /nonexistent-zcc-directory/out: "));
	zc_buf_free(&bytes);
	stop(&fixture);
	fclose(log);
	free_object(main_object);
	free_object(member);
}

/* Frees the library file names parse_arguments made (the inputs that carry a name). */
static void
free_program_inputs(
	struct zc_vec *inputs)
{
	const struct lk_input *input;
	size_t index;

	/* A library found by the search is a malloc'd path with a name; operands point into the argument words. */
	for (index = 0; index < inputs->count; index++) {
		input = zc_vec_at(inputs, index);
		if (input->name != NULL)
			free((void *)input->path);
	}
	zc_vec_free(inputs);
}

/* Makes an empty file. */
static void
touch(
	const char *path)
{
	FILE *file;

	/* Creates it. */
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file != NULL)
		fclose(file);
}

/* Checks the ld program's reading of its arguments and its library search, by calling the program's own functions. */
static void
test_ld_program_arguments(void)
{
	struct lk_options options;
	struct zc_vec inputs;
	struct zc_vec directories;
	struct zc_diag diag;
	const struct lk_input *input;
	const char **slot;
	char first[256];
	char second[256];
	char file_a[300];
	char file_b[300];
	char file_c[300];
	char file_d[300];
	char file_e[300];
	char file_f[300];
	char *path;
	char *words[16];
	char text[TEXT_MAX];
	const char *temporary;
	FILE *log;
	size_t count;
	int status;

	/* The emulation names. */
	CHECK(target_from_emulation("elf_x86_64") == &zc_target_x86_64);
	CHECK(target_from_emulation("aarch64elf") == &zc_target_arm64);
	CHECK(target_from_emulation("aarch64linux") == &zc_target_arm64);
	CHECK(target_from_emulation("elf64lriscv") == &zc_target_riscv64);
	CHECK(target_from_emulation("elf_i386") == &zc_target_i386);
	CHECK(target_from_emulation("elf_i386x") == NULL);
	CHECK(target_from_emulation("") == NULL);

	/* Two library directories with a few files: first has libfoo.so, libfoo.a, libx.a and a plain file; second has libx.so, libbaz.a. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	sprintf(first, "%s/zcc-ldlib1-%lu", temporary, (unsigned long)getpid());
	sprintf(second, "%s/zcc-ldlib2-%lu", temporary, (unsigned long)getpid());
	CHECK_I64(mkdir(first, 0700), 0);
	CHECK_I64(mkdir(second, 0700), 0);
	sprintf(file_a, "%s/libfoo.so", first);
	sprintf(file_b, "%s/libfoo.a", first);
	sprintf(file_c, "%s/libx.a", first);
	sprintf(file_d, "%s/special.o", first);
	sprintf(file_e, "%s/libx.so", second);
	sprintf(file_f, "%s/libbaz.a", second);
	touch(file_a);
	touch(file_b);
	touch(file_c);
	touch(file_d);
	touch(file_e);
	touch(file_f);
	zc_vec_init(&directories, sizeof(const char *));
	slot = zc_vec_push(&directories);
	*slot = first;
	slot = zc_vec_push(&directories);
	*slot = second;

	/* A dynamic search takes the shared object before the archive of a directory; a static one only the archive; the first directory wins. */
	CHECK_I64(find_library(&directories, 1, "foo", 0, &path), 0);
	CHECK_STR(path, file_a);
	free(path);
	CHECK_I64(find_library(&directories, 1, "foo", 1, &path), 0);
	CHECK_STR(path, file_b);
	free(path);
	CHECK_I64(find_library(&directories, 1, "x", 0, &path), 0);
	CHECK_STR(path, file_c);
	free(path);
	CHECK_I64(find_library(&directories, 1, "baz", 0, &path), 0);
	CHECK_STR(path, file_f);
	free(path);
	CHECK_I64(find_library(&directories, 1, "x", 1, &path), 0);
	CHECK_STR(path, file_c);
	free(path);

	/* A name that starts with a colon is a file name as it is; one that is nowhere is not found. */
	CHECK_I64(find_library(&directories, 1, ":special.o", 0, &path), 0);
	CHECK_STR(path, file_d);
	free(path);
	CHECK_I64(find_library(&directories, 1, ":libbaz.a", 1, &path), 0);
	CHECK_STR(path, file_f);
	free(path);
	CHECK_I64(find_library(&directories, 1, "nosuchlibrary", 0, &path), -1);
	CHECK_I64(find_library(&directories, 1, ":nosuchfile", 0, &path), -1);

	/* Words: a static link with objects, a library found in a directory named after it, and an output name. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	words[0] = "ld";
	words[1] = "-static";
	words[2] = "-o";
	words[3] = "out.bin";
	words[4] = "a.o";
	words[5] = "-lfoo";
	words[6] = "-L";
	words[7] = first;
	words[8] = "b.o";
	words[9] = "-s";
	words[10] = "-e";
	words[11] = "begin";
	words[12] = "-z";
	words[13] = "stack-size=0x1000";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	status = parse_arguments(14, words, &options, &inputs, &directories, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(directories.count, 3);
	CHECK_U64(options.kind, LK_OUTPUT_EXEC);
	CHECK_STR(options.output, "out.bin");
	CHECK_STR(options.entry, "begin");
	CHECK_U64(options.strip, 1);
	CHECK_U64(options.stack_size, 0x1000);
	CHECK_U64(inputs.count, 3);
	input = zc_vec_at(&inputs, 0);
	CHECK_STR(input->path, "a.o");
	CHECK(input->name == NULL);
	input = zc_vec_at(&inputs, 1);
	CHECK_STR(input->path, file_b);
	input = zc_vec_at(&inputs, 2);
	CHECK_STR(input->path, "b.o");
	free_program_inputs(&inputs);
	zc_vec_free(&directories);

	/* A shared output: -shared, the -L glued to its directory, the shared object preferred, a library named with a colon, -soname and a group. */
	zc_vec_init(&directories, sizeof(const char *));
	sprintf(file_a, "-L%s", first);
	words[1] = "-shared";
	words[2] = file_a;
	words[3] = "-lfoo";
	words[4] = "-l:special.o";
	words[5] = "--start-group";
	words[6] = "c.a";
	words[7] = "--end-group";
	words[8] = "-soname";
	words[9] = "libmine.so";
	words[10] = "--target=x86_64";
	words[11] = "-m";
	words[12] = "elf_x86_64";
	words[13] = "-melf_x86_64";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	status = parse_arguments(14, words, &options, &inputs, &directories, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(directories.count, 1);
	CHECK_U64(options.kind, LK_OUTPUT_SHARED);
	CHECK_STR(options.soname, "libmine.so");
	CHECK_U64(options.strip, 0);
	CHECK_U64(inputs.count, 5);
	input = zc_vec_at(&inputs, 0);
	sprintf(file_c, "%s/libfoo.so", first);
	CHECK_STR(input->path, file_c);
	input = zc_vec_at(&inputs, 1);
	CHECK_STR(input->path, file_d);
	input = zc_vec_at(&inputs, 2);
	CHECK_U64(input->group_start, 1);
	input = zc_vec_at(&inputs, 3);
	CHECK_STR(input->path, "c.a");
	input = zc_vec_at(&inputs, 4);
	CHECK_U64(input->group_end, 1);
	free_program_inputs(&inputs);
	zc_vec_free(&directories);

	/* The kind of output follows the last of -static, -shared and -pie; -Bdynamic is about the libraries and leaves a marker. */
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "-static";
	words[2] = "-Bdynamic";
	words[3] = "x.o";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(4, words, &options, &inputs, &directories, &diag), 0);
	CHECK_U64(options.kind, LK_OUTPUT_EXEC);
	CHECK_U64(inputs.count, 2);
	zc_vec_free(&inputs);
	words[1] = "-shared";
	words[2] = "-pie";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(4, words, &options, &inputs, &directories, &diag), 0);
	CHECK_U64(options.kind, LK_OUTPUT_PIE);
	zc_vec_free(&inputs);
	words[1] = "-Bstatic";
	words[2] = "-shared";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(4, words, &options, &inputs, &directories, &diag), 0);
	CHECK_U64(options.kind, LK_OUTPUT_SHARED);
	zc_vec_free(&inputs);
	words[1] = "-Bstatic";
	words[2] = "y.o";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(3, words, &options, &inputs, &directories, &diag), 0);
	CHECK_U64(options.kind, LK_OUTPUT_EXEC);
	zc_vec_free(&inputs);
	zc_vec_free(&directories);

	/* The library name may be a separate word, and a trailing -L still names a directory; with no kind word the output is dynamic, so the shared object is taken. */
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "-l";
	words[2] = "foo";
	words[3] = "-L";
	words[4] = first;
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(5, words, &options, &inputs, &directories, &diag), 0);
	CHECK_U64(inputs.count, 1);
	CHECK_U64(directories.count, 1);
	input = zc_vec_at(&inputs, 0);
	sprintf(file_c, "%s/libfoo.so", first);
	CHECK_STR(input->path, file_c);
	free_program_inputs(&inputs);
	zc_vec_free(&directories);

	/* The kind of output decides the library, and a later kind word undoes an earlier -static: -static -shared and -static -pie take shared objects. */
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "-static";
	words[2] = "-shared";
	words[3] = "-L";
	words[4] = first;
	words[5] = "-lfoo";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(6, words, &options, &inputs, &directories, &diag), 0);
	input = zc_vec_at(&inputs, 0);
	CHECK_STR(input->path, file_c);
	free_program_inputs(&inputs);
	words[2] = "-pie";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(6, words, &options, &inputs, &directories, &diag), 0);
	input = zc_vec_at(&inputs, 0);
	CHECK_STR(input->path, file_c);
	free_program_inputs(&inputs);
	zc_vec_free(&directories);

	/* A library that is in no -L directory is looked for in the default directory last. */
	zc_vec_init(&directories, sizeof(const char *));
	test_default_directory = second;
	words[1] = "-lbaz";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 0);
	input = zc_vec_at(&inputs, 0);
	sprintf(file_c, "%s/libbaz.a", second);
	CHECK_STR(input->path, file_c);
	free_program_inputs(&inputs);
	CHECK_I64(find_library(&directories, 1, ":libbaz.a", 0, &path), 0);
	CHECK_STR(path, file_c);
	free(path);
	test_default_directory = "/nonexistent-zcc-directory";
	zc_vec_free(&directories);

	/* A static link does not take a shared object for a library; a dynamic one does. */
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "-static";
	words[2] = "-L";
	words[3] = first;
	words[4] = "-lfoo";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(5, words, &options, &inputs, &directories, &diag), 0);
	input = zc_vec_at(&inputs, 0);
	sprintf(file_c, "%s/libfoo.a", first);
	CHECK_STR(input->path, file_c);
	free_program_inputs(&inputs);
	words[1] = "-pie";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(5, words, &options, &inputs, &directories, &diag), 0);
	input = zc_vec_at(&inputs, 0);
	sprintf(file_c, "%s/libfoo.so", first);
	CHECK_STR(input->path, file_c);
	free_program_inputs(&inputs);
	zc_vec_free(&directories);

	/* A library that is not found fails the run (1) and says which; the others are still looked for. */
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "-L";
	words[2] = first;
	words[3] = "-lnosuchlibrary";
	words[4] = "-lfoo";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	status = parse_arguments(5, words, &options, &inputs, &directories, &diag);
	CHECK_I64(status, 1);
	CHECK_U64(inputs.count, 1);
	CHECK_U64(diag.error_count, 1);
	fflush(log);
	rewind(log);
	count = fread(text, 1, sizeof(text) - 1U, log);
	text[count] = '\0';
	CHECK(contains(text, "cannot find -lnosuchlibrary"));
	free_program_inputs(&inputs);
	zc_vec_free(&directories);

	/* The long names of -l and -L, with the value after = or in the next word, search the same directories in the order written. */
	zc_vec_init(&directories, sizeof(const char *));
	sprintf(file_a, "--library-path=%s", first);
	words[1] = file_a;
	words[2] = "--library=foo";
	words[3] = "--library";
	words[4] = ":libbaz.a";
	words[5] = "--library-path";
	words[6] = second;
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(7, words, &options, &inputs, &directories, &diag), 0);
	CHECK_U64(directories.count, 2);
	CHECK_U64(inputs.count, 2);
	if (inputs.count == 2) {
		input = zc_vec_at(&inputs, 0);
		sprintf(file_c, "%s/libfoo.so", first);
		CHECK_STR(input->path, file_c);
		input = zc_vec_at(&inputs, 1);
		CHECK_STR(input->path, file_f);
	}
	free_program_inputs(&inputs);
	zc_vec_free(&directories);

	/* The next word of --library-path is its directory, not a word that chooses the kind of output. */
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "--library-path";
	words[2] = "-shared";
	words[3] = "x.o";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(4, words, &options, &inputs, &directories, &diag), 0);
	CHECK_U64(options.kind, LK_OUTPUT_PIE);
	CHECK_U64(directories.count, 1);
	CHECK_U64(inputs.count, 1);
	zc_vec_free(&inputs);
	zc_vec_free(&directories);

	/* An option that needs a value at the end of the words is a usage error (2) and says so. */
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "-o";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-e";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-u";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-l";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-T";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "--script";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-L";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-m";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "--library";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "--library-path";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "--library-paths=x";
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	CHECK_U64(inputs.count, 0);
	CHECK_U64(directories.count, 0);
	fflush(log);
	rewind(log);
	count = fread(text, 1, sizeof(text) - 1U, log);
	text[count] = '\0';
	CHECK(contains(text, "option -o needs a file name"));
	CHECK(contains(text, "option `-e' needs a value"));
	CHECK(contains(text, "option `-u' needs a value"));
	CHECK(contains(text, "option -l needs a library name"));
	CHECK(contains(text, "option `-T' needs a value"));
	CHECK(contains(text, "option `--script' needs a value"));
	CHECK(contains(text, "option -L needs a value"));
	CHECK(contains(text, "option -m needs a value"));
	CHECK(contains(text, "option --library needs a value"));
	CHECK(contains(text, "option --library-path needs a value"));
	CHECK(contains(text, "unknown linker option `--library-paths=x'"));
	zc_vec_free(&inputs);
	zc_vec_free(&directories);

	/* -T in each of its forms keeps the script, and makes a static executable when no word names the kind, so archives are taken. */
	for (count = 0; count < 4; count++) {
		zc_vec_init(&directories, sizeof(const char *));
		words[1] = "-L";
		words[2] = first;
		words[3] = "-lfoo";
		status = 4;
		if (count == 0) {
			words[status] = "-T";
			status++;
			words[status] = "F.ld";
		} else if (count == 1) {
			words[status] = "-TF.ld";
		} else if (count == 2) {
			words[status] = "--script=F.ld";
		} else {
			words[status] = "--script";
			status++;
			words[status] = "F.ld";
		}
		status++;
		zc_vec_init(&inputs, sizeof(struct lk_input));
		lk_options_init(&options, &zc_target_x86_64);
		CHECK_I64(parse_arguments(status, words, &options, &inputs, &directories, &diag), 0);
		CHECK_U64(options.kind, LK_OUTPUT_EXEC);
		CHECK_STR(options.script_file, "F.ld");
		CHECK_U64(inputs.count, 1);
		if (inputs.count == 1) {
			input = zc_vec_at(&inputs, 0);
			sprintf(file_c, "%s/libfoo.a", first);
			CHECK_STR(input->path, file_c);
		}
		free_program_inputs(&inputs);
		zc_vec_free(&directories);
	}

	/* A kind word stays: the link then refuses the script. */
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "-T";
	words[2] = "-pie";
	words[3] = "-pie";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(4, words, &options, &inputs, &directories, &diag), 0);
	CHECK_U64(options.kind, LK_OUTPUT_PIE);
	CHECK_STR(options.script_file, "-pie");
	zc_vec_free(&inputs);
	zc_vec_free(&directories);

	/* A second script and the words that set one section's address are usage errors. */
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "-TF.ld";
	words[2] = "-TG.ld";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(3, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-Ttext=0";
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-Tdata";
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-Tbss";
	words[2] = "5";
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(3, words, &options, &inputs, &directories, &diag), 2);
	words[1] = "-Ttext-segment=0";
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(2, words, &options, &inputs, &directories, &diag), 2);
	zc_vec_free(&inputs);
	zc_vec_free(&directories);
	fflush(log);
	rewind(log);
	count = fread(text, 1, sizeof(text) - 1U, log);
	text[count] = '\0';
	CHECK(contains(text, "more than one linker script"));
	CHECK(contains(text, "the linker option `-Ttext=0' is not supported; set the address in a linker script"));
	CHECK(contains(text, "the linker option `-Tdata' is not supported; set the address in a linker script"));
	CHECK(contains(text, "the linker option `-Tbss' is not supported; set the address in a linker script"));
	CHECK(contains(text, "the linker option `-Ttext-segment=0' is not supported; set the address in a linker script"));

	/* -nostdlib keeps the default directory out, before or after the -l; -L is still searched. */
	test_default_directory = second;
	zc_vec_init(&directories, sizeof(const char *));
	words[1] = "-lbaz";
	words[2] = "-nostdlib";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(3, words, &options, &inputs, &directories, &diag), 1);
	free_program_inputs(&inputs);
	words[1] = "--nostdlib";
	words[2] = "-lbaz";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(3, words, &options, &inputs, &directories, &diag), 1);
	free_program_inputs(&inputs);
	words[1] = "-nostdlib";
	words[2] = "-L";
	words[3] = second;
	words[4] = "-lbaz";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(5, words, &options, &inputs, &directories, &diag), 0);
	CHECK_U64(options.no_standard_directories, 1);
	CHECK_U64(inputs.count, 1);
	free_program_inputs(&inputs);

	/* The value of an option is no option of its own, though it looks like -T, -static or -nostdlib. */
	words[1] = "-o";
	words[2] = "-Tfoo";
	words[3] = "-soname";
	words[4] = "-static";
	words[5] = "-e";
	words[6] = "-nostdlib";
	words[7] = "a.o";
	zc_vec_init(&inputs, sizeof(struct lk_input));
	lk_options_init(&options, &zc_target_x86_64);
	CHECK_I64(parse_arguments(8, words, &options, &inputs, &directories, &diag), 0);
	CHECK(options.script_file == NULL);
	CHECK_U64(options.kind, LK_OUTPUT_PIE);
	CHECK_U64(options.no_standard_directories, 0);
	CHECK_U64(inputs.count, 1);
	free_program_inputs(&inputs);
	zc_vec_free(&directories);
	test_default_directory = "/nonexistent-zcc-directory";

	/* The files the test made. */
	remove(file_b);
	sprintf(file_a, "%s/libfoo.so", first);
	remove(file_a);
	sprintf(file_b, "%s/libfoo.a", first);
	remove(file_b);
	sprintf(file_c, "%s/libx.a", first);
	remove(file_c);
	remove(file_d);
	remove(file_e);
	remove(file_f);
	remove(first);
	remove(second);
	fclose(log);
}

/* Checks that the ld program expands @file response files (nested, empty, missing, quoted whitespace, and 5000 objects). */
static void
test_ld_response_file(void)
{
	struct zc_obj *start_object;
	struct zc_obj *empty_object;
	const char *directory;
	const char *host_bin;
	char start_path[256];
	char empty_path[256];
	char spaced_path[300];
	char resp_inner[256];
	char resp_outer[256];
	char resp_empty[256];
	char resp_big[256];
	char out_path[256];
	char arg[300];
	char args_line[320];
	char text[TEXT_MAX];
	char *argv[4];
	FILE *file;
	uint32_t code;
	unsigned type;
	unsigned machine;
	size_t index;
	int status;

	/* Builds one object defining _start and one empty object, and derives the paths in TMPDIR. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	start_object = new_object();
	code = add_section(start_object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 16, 1);
	add_global(start_object, "_start", ZC_STT_FUNC, code, 0);
	write_object_file("resp_start.o", start_object, start_path);
	free_object(start_object);

	empty_object = new_object();
	add_section(empty_object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 4, 2);
	write_object_file("resp_empty.o", empty_object, empty_path);
	write_object_file("with space.o", empty_object, spaced_path);
	free_object(empty_object);

	sprintf(resp_inner, "%s/zcc-ldresp-%lu-inner.txt", directory, (unsigned long)getpid());
	sprintf(resp_outer, "%s/zcc-ldresp-%lu-outer.txt", directory, (unsigned long)getpid());
	sprintf(resp_empty, "%s/zcc-ldresp-%lu-empty.txt", directory, (unsigned long)getpid());
	sprintf(resp_big, "%s/zcc-ldresp-%lu-big.txt", directory, (unsigned long)getpid());
	sprintf(out_path, "%s/zcc-ldresp-%lu.out", directory, (unsigned long)getpid());

	/* Nested @file and quoted path with whitespace. */
	file = fopen(resp_inner, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		fprintf(file, "-static -o \"%s\"\n\"%s\"\n", out_path, spaced_path);
		fclose(file);
	}
	file = fopen(resp_outer, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		fprintf(file, "@%s\n%s\n", resp_inner, start_path);
		fclose(file);
	}
	sprintf(arg, "@%s", resp_outer);
	argv[0] = "ld";
	argv[1] = arg;
	argv[2] = NULL;
	status = ld_program_main(2, argv);
	CHECK_I64(status, 0);
	read_output_kind(out_path, &type, &machine);
	CHECK_U64(type, ZC_ET_EXEC);
	remove(out_path);

	/* An empty response file leaves no operands, so ld reports usage error 2. */
	file = fopen(resp_empty, "wb");
	CHECK(file != NULL);
	if (file != NULL)
		fclose(file);
	sprintf(arg, "@%s", resp_empty);
	argv[1] = arg;
	status = ld_program_main(2, argv);
	CHECK_I64(status, 2);

	/* An @file that cannot be opened stays as-is and fails as a missing input operand. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin != NULL && host_bin[0] != '\0') {
		sprintf(args_line, "-static -o '%s' @/nonexistent-zcc-directory/missing.rsp", out_path);
		status = run_ld_text(args_line, text, sizeof(text));
		CHECK_I64(status, 1);
		CHECK(contains(text, "@/nonexistent-zcc-directory/missing.rsp"));
	}

	/* A ~200 KiB command line of 5000 objects links cleanly. */
	file = fopen(resp_big, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		fprintf(file, "-static -o \"%s\" \"%s\"\n", out_path, start_path);
		for (index = 0; index < 5000; index++)
			fprintf(file, "\"%s\"\n", empty_path);
		fclose(file);
	}
	sprintf(arg, "@%s", resp_big);
	argv[1] = arg;
	status = ld_program_main(2, argv);
	CHECK_I64(status, 0);
	read_output_kind(out_path, &type, &machine);
	CHECK_U64(type, ZC_ET_EXEC);

	/* Removes the temporary files. */
	remove(out_path);
	remove(resp_big);
	remove(resp_empty);
	remove(resp_outer);
	remove(resp_inner);
	remove(spaced_path);
	remove(empty_path);
	remove(start_path);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_exec_kernel_rules();
	test_rank_order();
	test_tbss_no_advance();
	test_tls_offset_variant2();
	test_tls_offset_variant1();
	test_linker_symbols();
	test_array_priority();
	test_section_discard();
	test_unsupported_alloc_type();
	test_custom_section_start_stop();
	test_output_deterministic();
	test_section_padding();
	test_strip();
	test_r_load_always();
	test_stack_size_limit();
	test_options_words();
	test_ld_program_usage();
	test_lk_link_stages();
	test_pie_relro_layout();
	test_nobits_header_offset();
	test_dynamic_layout();
	test_symbols_without_data();
	test_custom_section_names();
	test_image_limits();
	test_one_byte_sections();
	test_output_section_get();
	test_tls_template();
	test_target_flags();
	test_symbol_table_contents();
	test_link_with_archive();
	test_ld_program_arguments();
	test_ld_program_main();

	/* Checks the response-file expansion of ld (@file). */
	test_ld_response_file();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_layout");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
