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

/* The size of the buffers that hold a diagnostic text or the output of a program. */
#define TEXT_MAX 8192

/* How many objects one link in these tests takes at most. */
#define OBJECT_MAX 8

/* The page size of the three targets. */
#define PAGE 0x1000U

/* The most one test link keeps in memory of the image it wrote, in bytes. */
#define IMAGE_MAX 0x20000U

/*
 * The relocation part of x86_64 as the linker's context sees it.
 *
 * lk_ctx_init asks for the target's relocation part, which is written by
 * another part of the linker; the layout never calls its scan or apply, so
 * the tests give a table of the right shape with none, and define
 * lk_target_ops_for themselves.
 */
static const struct lk_target_ops test_ops = {
	&zc_target_x86_64,
	NULL,
	NULL,
	16,
	NULL,
	8,
	6,
	7,
	1,
	18,
	16,
	17,
	0,
	0xcc
};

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

/* The relocation part the context asks for: x86_64 only. */
const struct lk_target_ops *
lk_target_ops_for(
	enum zc_arch arch)
{
	/* Only the target the tests link for has a part. */
	if (arch == ZC_ARCH_X86_64)
		return &test_ops;

	/* No other target. */
	return NULL;
}

/* Stands in for the relocation scan, which another part of the linker provides. */
int
lk_scan_relocations(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* Nothing to scan: the inputs of these tests have no relocations. */
	return 0;
}

/* Stands in for the relocation application. */
int
lk_apply_relocations(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* Nothing to apply. */
	return 0;
}

/* Stands in for the sizing of the GOT and PLT. */
void
lk_got_prepare(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);
}

/* Stands in for the filling of a static GOT. */
void
lk_got_fill_static(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);
}

/* Stands in for the sizing of the dynamic sections. */
int
lk_dynamic_prepare(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* Nothing to size. */
	return 0;
}

/* Stands in for the filling of the dynamic sections. */
int
lk_dynamic_finish(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* Nothing to fill. */
	return 0;
}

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

/* Makes an empty object for x86_64. */
static struct zc_obj *
new_object(void)
{
	struct zc_obj *object;

	/* The object, for the target of the link. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_x86_64);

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

	/* The header of the file: type, machine, entry, phoff, counts. */
	CHECK_U64(image_u(&fixture, 16, 2), ZC_ET_EXEC);
	CHECK_U64(image_u(&fixture, 18, 2), ZC_EM_X86_64);
	CHECK_U64(image_u(&fixture, 24, 8), 0x401000);
	CHECK_U64(image_u(&fixture, 32, 8), 64);
	CHECK_U64(image_u(&fixture, 54, 2), 56);
	CHECK_U64(image_u(&fixture, 56, 2), 5);
	CHECK_U64(image_u(&fixture, 58, 2), 64);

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
	uint32_t text;
	int status;

	/*
	 * The standard object laid out as in the first test: .text 0x401000 - 0x401010,
	 * .data 0x402000 - 0x402008, .bss 0x402008 - 0x402028, ELF header at 0x400000.
	 * __ehdr_start is the base; _etext, etext and __etext the end of the code;
	 * _edata and edata the end of the contents of the data; __bss_start the start
	 * of .bss; _end and end the end of the memory.  With no start-up function
	 * arrays, each pair is at the start of the data, 0x402000, with length 0, and
	 * so is the GOT's name (no GOT is made here).
	 */
	object = standard_object();
	add_reference(object, "__ehdr_start");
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

	/* The run-time search path: the first sets it, the second is joined to it with a colon in a new string the test frees (a third would leave the second behind). */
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
	free((void *)options.runpath);
	options.runpath = NULL;

	/* The other two spellings of the same option, joined in the same way. */
	words[0] = "-rpath=c";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	CHECK_STR(options.runpath, "c");
	words[0] = "-R";
	words[1] = "d";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), 0);
	CHECK_U64(index, 2);
	CHECK_STR(options.runpath, "c:d");
	free((void *)options.runpath);
	options.runpath = NULL;

	/* The switches. */
	words[0] = "--no-relax";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.no_relax, 1);
	words[0] = "-E";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.export_dynamic, 1);
	options.export_dynamic = 0;
	words[0] = "--export-dynamic";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.export_dynamic, 1);
	words[0] = "-Bsymbolic-functions";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.symbolic_functions, 1);
	CHECK_U64(options.symbolic, 0);
	words[0] = "-Bsymbolic";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(options.symbolic, 1);

	/* Words that are accepted and change nothing, with the value they may take. */
	words[0] = "--gc-sections";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
	words[0] = "--no-gc-sections";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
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
	CHECK(options.runpath == NULL);
	words[0] = "-rpath-link=/some/dir";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), 0);
	CHECK_U64(index, 1);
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

	/* A linker script or a version script is refused, and the index stays. */
	words[0] = "-T";
	words[1] = "x.ld";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 2, &index), -1);
	CHECK_U64(index, 0);
	words[0] = "--version-script=x.map";
	CHECK_I64(parse_one(&options, &inputs, &diag, words, 1, &index), -1);
	CHECK_U64(index, 0);
	CHECK_U64(diag.error_count, 2);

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
	CHECK_U64(diag.error_count, 6);

	/* The messages. */
	fflush(log);
	rewind(log);
	status = (int)fread(text, 1, sizeof(text) - 1U, log);
	text[status] = '\0';
	CHECK(contains(text, "ld: error: the linker option `-T' is not supported"));
	CHECK(contains(text, "the linker option `--version-script=x.map' is not supported"));
	CHECK(contains(text, "unknown linker option `--frobnicate'"));
	CHECK(contains(text, "option `-soname' needs a value"));
	CHECK(contains(text, "option -z needs a keyword"));
	CHECK(contains(text, "unknown -z keyword `bogus'"));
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

/* Checks the ld program's exit statuses: 2 for a usage error, 1 for a link that fails, and that a failed link leaves no output. */
static void
test_ld_program_usage(void)
{
	const char *directory;
	char arguments[512];
	char output[256];
	FILE *file;

	/* No arguments, or no input, is a usage error. */
	CHECK_I64(run_ld(""), 2);
	CHECK_I64(run_ld("-static"), 2);
	CHECK_I64(run_ld("-o /dev/null"), 2);

	/* An unknown target or emulation, a linker script, an option missing its value, and an unknown option are usage errors. */
	CHECK_I64(run_ld("--target=bogus a.o"), 2);
	CHECK_I64(run_ld("-m bogus a.o"), 2);
	CHECK_I64(run_ld("-T x.ld a.o"), 2);
	CHECK_I64(run_ld("a.o -o"), 2);
	CHECK_I64(run_ld("--frobnicate a.o"), 2);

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
	add_section(object, ".data.rel.ro.local", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x40);
	add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 0x50);
	add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 16, 0);
	add_global(object, "_start", ZC_STT_FUNC, text, 0);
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

	/* The protected sections are marked, the ordinary ones are not. */
	CHECK_U64(output_named(&fixture, ".init_array")->relro, 1);
	CHECK_U64(output_named(&fixture, ".data.rel.ro")->relro, 1);
	CHECK_U64(output_named(&fixture, ".data")->relro, 0);
	CHECK_U64(output_named(&fixture, ".text")->relro, 0);
	CHECK_U64(image_u(&fixture, 16, 2), ZC_ET_DYN);
	stop(&fixture);
	free_object(object);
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

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_layout");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
