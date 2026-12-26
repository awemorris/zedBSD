/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 relocations of the linker.
 *
 * The expected values come from the formulas of [AAELF64] 5.7 (S + A - P,
 * Page(S + A) - Page(P), G(GDAT(S)), TPREL(S + A) and the rest of the
 * tables, with the overflow checks they state), from the instruction
 * encodings (the immediate fields of B, BL, B.cond, TBZ, ADR, ADRP, ADD and
 * LDR, worked out by hand for each case below), and from the thread-local
 * layout of the tree's loader (variant I, include/uapi/tls.h: a gap of 16
 * bytes, padding, then the block).  The inputs are objects built through the
 * object model, so that every relocation type and addend is the one named.
 * A link runs lk_link and the output file is read back by the small
 * independent reader below (its own section, symbol, relocation and program
 * header readers, which share nothing with the linker's output code).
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
#include "ld/ld.h"

/* The relocation part of arm64 is part of this program, so that its helper functions can be called directly; the table it defines is the one the linker uses. */
#include "arm64/a64_reloc.c"

/* The size of the buffers that hold a diagnostic text. */
#define TEXT_MAX 8192

/* The page size of arm64. */
#define PAGE 0x1000U

/* The instruction words the cases start from: every register field is x0 (or w0) unless the case says so. */
#define NOP		0xD503201FUL
#define WORD_BL		0x94000000UL
#define WORD_B		0x14000000UL
#define WORD_BCOND	0x54000000UL
#define WORD_TBZ	0x36000000UL
#define WORD_LDR_LIT	0x58000000UL
#define WORD_ADR	0x10000000UL
#define WORD_ADRP	0x90000000UL
#define WORD_ADD	0x91000000UL
#define WORD_ADD_SH12	0x91400000UL
#define WORD_LDRB	0x39400000UL
#define WORD_LDRH	0x79400000UL
#define WORD_LDRW	0xB9400000UL
#define WORD_LDRX	0xF9400000UL
#define WORD_LDRQ	0x3DC00000UL

/* The dynamic relocation numbers of arm64 the outputs use. */
#define R_ABS64		257U
#define R_GLOB_DAT	1025U
#define R_JUMP_SLOT	1026U
#define R_RELATIVE	1027U
#define R_TPREL64	1030U

/* The output file of the links of this program (one at a time). */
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

/*
 * What one relocation entry of an output says.
 */
struct rela_view {
	uint64_t offset;
	uint32_t type;
	uint32_t symbol;
	int64_t addend;
};

/*
 * What the PT_TLS program header of an output says.
 */
struct tls_view {
	uint64_t vaddr;
	uint64_t memsz;
	uint64_t align;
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

/* Starts an empty arm64 object. */
static struct zc_obj *
new_object(void)
{
	struct zc_obj *object;

	/* An empty object for the target. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_arm64);
	return object;
}

/* Frees an object made by new_object. */
static void
free_object(
	struct zc_obj *object)
{
	/* The tables first, then the structure the test allocated. */
	zc_obj_free(object);
	free(object);
}

/* Adds a section with the given bytes and returns its index. */
static uint32_t
add_section(
	struct zc_obj *object,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	const unsigned char *bytes,
	size_t size)
{
	struct zc_obj_section *section;
	uint32_t index;

	/* The section, empty. */
	index = zc_obj_add_section(object, name, type, flags, align, 0);
	section = zc_obj_section_at(object, index);

	/* Its contents; a section without file bytes only has a size. */
	if (type == ZC_SHT_NOBITS) {
		section->size = size;
		return index;
	}
	zc_buf_append(&section->data, bytes, size);
	section->size = size;
	return index;
}

/* Adds an executable section of instruction words (written least significant byte first) and returns its index. */
static uint32_t
add_code(
	struct zc_obj *object,
	const uint32_t *words,
	size_t count)
{
	unsigned char bytes[256];
	size_t index;

	/* Each word as four bytes. */
	CHECK(count * 4U <= sizeof(bytes));
	for (index = 0; index < count; index++)
		zc_put_le(bytes + index * 4U, words[index], 4);

	/* The section the linker puts at the start of the program's code. */
	return add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, bytes, count * 4U);
}

/* Adds a symbol and returns its index. */
static uint32_t
add_symbol(
	struct zc_obj *object,
	const char *name,
	unsigned binding,
	unsigned type,
	uint32_t section,
	uint64_t value)
{
	/* The symbol, with default visibility. */
	return zc_obj_add_symbol(object, name, binding, type, section, value, 0);
}

/* Adds a relocation of the section against the symbol. */
static void
add_reloc(
	struct zc_obj *object,
	uint32_t section,
	uint64_t offset,
	uint32_t type,
	uint32_t symbol,
	int64_t addend)
{
	/* The relocation, in the order it is added. */
	zc_obj_add_reloc(object, section, offset, type, symbol, addend);
}

/* Links the objects (named a.o, b.o, ...) as a kind of output into the output file and reads the file back. */
static void
link_objects(
	struct linked *result,
	enum lk_output_kind kind,
	struct zc_obj **objects,
	size_t count)
{
	struct lk_input inputs[4];
	struct zc_diag diag;
	struct lk_options options;
	FILE *log;
	FILE *file;
	long length;
	size_t index;

	/* One in-memory input for each object. */
	CHECK(count <= 4);
	memset(inputs, 0, sizeof(inputs));
	for (index = 0; index < count; index++) {
		inputs[index].object = objects[index];
		inputs[index].name = "a.o";
	}
	if (count > 1)
		inputs[1].name = "b.o";

	/* The kind of output in the test's output file; a shared object has no entry. */
	lk_options_init(&options, &zc_target_arm64);
	options.kind = kind;
	options.output = output_path;
	if (kind == LK_OUTPUT_SHARED)
		options.entry = NULL;

	/* No leftover from an earlier link can be mistaken for this one's output. */
	remove(output_path);

	/* Runs the link. */
	memset(result, 0, sizeof(*result));
	log = open_log(&diag);
	result->status = lk_link(&options, inputs, count, &diag);
	read_log(log, result->message, sizeof(result->message));
	fclose(log);
	if (result->status != 0 && getenv("LDA64_VERBOSE") != NULL)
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

/* Links one object as a kind of output. */
static void
link_one(
	struct linked *result,
	enum lk_output_kind kind,
	struct zc_obj *object)
{
	/* The object alone. */
	link_objects(result, kind, &object, 1);
}

/* Frees what link_objects read. */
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

/* Reads the 32-bit field at an address of the output. */
static uint32_t
field32(
	const struct linked *result,
	uint64_t address)
{
	/* The bytes of the section that holds the address. */
	return (uint32_t)le(bytes_at(result, address), 4);
}

/* Reads the 64-bit word at an address of the output. */
static uint64_t
field64(
	const struct linked *result,
	uint64_t address)
{
	/* The bytes of the section that holds the address. */
	return le(bytes_at(result, address), 8);
}

/* Reads the index-th relocation entry of a relocation section of the output. */
static struct rela_view
rela_at(
	const struct linked *result,
	const char *name,
	unsigned index)
{
	struct section_view section;
	struct rela_view view;
	const unsigned char *entry;
	uint64_t info;

	/* Each entry is 24 bytes: offset, info (symbol in the upper half) and addend. */
	section = need_section(result, name);
	CHECK((uint64_t)(index + 1U) * 24U <= section.size);
	entry = result->bytes + section.offset + (uint64_t)index * 24U;
	info = le(entry + 8, 8);
	view.offset = le(entry, 8);
	view.type = (uint32_t)(info & 0xffffffffU);
	view.symbol = (uint32_t)(info >> 32);
	view.addend = (int64_t)le(entry + 16, 8);
	return view;
}

/* Reads the value of a dynamic tag of the output, or 0 when it has none. */
static uint64_t
dynamic_value(
	const struct linked *result,
	int64_t tag)
{
	struct section_view section;
	const unsigned char *entry;
	uint64_t position;

	/* Each entry is 16 bytes: tag, value; the list ends with a tag of 0. */
	section = need_section(result, ".dynamic");
	for (position = 0; position + 16U <= section.size; position += 16U) {
		entry = result->bytes + section.offset + position;
		if ((int64_t)le(entry, 8) == tag)
			return le(entry + 8, 8);
	}

	/* The tag is not there. */
	return 0;
}

/* Reads the PT_TLS program header of the output. */
static struct tls_view
tls_header(
	const struct linked *result)
{
	struct tls_view view;
	const unsigned char *header;
	uint64_t table;
	unsigned size;
	unsigned count;
	unsigned index;

	/* e_phoff at 0x20, e_phentsize at 0x36, e_phnum at 0x38. */
	memset(&view, 0, sizeof(view));
	table = le(result->bytes + 0x20, 8);
	size = (unsigned)le(result->bytes + 0x36, 2);
	count = (unsigned)le(result->bytes + 0x38, 2);

	/* Each header: type (4), flags (4), offset, vaddr, paddr, filesz, memsz, align. */
	for (index = 0; index < count; index++) {
		header = result->bytes + table + (uint64_t)index * size;
		if (le(header, 4) != ZC_PT_TLS)
			continue;
		view.vaddr = le(header + 0x10, 8);
		view.memsz = le(header + 0x28, 8);
		view.align = le(header + 0x30, 8);
		return view;
	}

	/* The test linked a TLS segment and it must be there. */
	CHECK(0);
	return view;
}

/*
 * The offset of a thread-local address from the thread pointer for variant I,
 * worked out the way the loader places the block: a gap of 16 bytes above the
 * thread pointer, padding that keeps the block's start at the segment's
 * address modulo its alignment, then the block.
 */
static uint64_t
expected_tprel(
	const struct tls_view *tls,
	uint64_t address)
{
	uint64_t align;
	uint64_t block;

	/* The start of the block above the thread pointer. */
	align = tls->align;
	if (align == 0)
		align = 1;
	block = 16U + ((tls->vaddr - 16U) & (align - 1U));

	/* The address's own offset in the block follows. */
	return block + (address - tls->vaddr);
}

/*
 * The instruction word of an adrp of a page distance, worked out from the
 * encoding: the distance counted in pages is a 21-bit number, its low two
 * bits are in bits 30:29 and the other 19 in bits 23:5.
 */
static uint32_t
expected_adrp(
	uint32_t base,
	int64_t distance)
{
	uint32_t pages;

	/* The page count in 21 bits. */
	pages = (uint32_t)(((uint64_t)distance >> 12) & 0x1fffffU);

	/* The two fields. */
	return base | ((pages & 3U) << 29) | ((pages >> 2) << 5);
}

/* The 4 KiB page of an address, written again for the expectations. */
static uint64_t
page_of(
	uint64_t address)
{
	/* The low 12 bits are the offset in the page. */
	return address & ~(uint64_t)0xfffU;
}

/* What the symbol of a case is, relative to the place. */
enum site_base {
	BASE_ABSOLUTE,		/* S = delta */
	BASE_PLACE,		/* S = P + delta */
	BASE_PAGE,		/* S = Page(P) + delta */
	BASE_WEAK		/* S is a weak name nothing defines */
};

/*
 * One relocation of one field and what the link must make of it.
 */
struct site_case {
	uint32_t type;
	uint32_t word;			/* the instruction the field starts as (width 4); data starts as 0 */
	unsigned width;			/* 2, 4 or 8 bytes */
	unsigned offset;		/* of the place in .text; a multiple of 4 */
	enum site_base base;
	int64_t delta;
	int64_t addend;
	uint64_t expected;		/* the field after the link */
	const char *error;		/* NULL: the link works; else a text the diagnostic contains */
};

/* Makes the text of a case: nops, and the field of the case. */
static struct zc_obj *
site_object(
	const struct site_case *site,
	int with_reloc,
	uint64_t target_value)
{
	struct zc_obj *object;
	uint32_t words[32];
	uint32_t text;
	uint32_t target;
	unsigned count;
	unsigned index;

	/* The words before the field are nops, and two words hold the widest field. */
	count = site->offset / 4U + 2U;
	CHECK(count <= 32U);
	for (index = 0; index < count; index++)
		words[index] = (uint32_t)NOP;
	words[site->offset / 4U] = 0;
	words[site->offset / 4U + 1U] = 0;
	if (site->width == 4)
		words[site->offset / 4U] = site->word;
	object = new_object();
	text = add_code(object, words, count);

	/* The entry symbol is the first word. */
	add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_NOTYPE, text, 0);
	if (with_reloc == 0)
		return object;

	/* The symbol of the relocation: an absolute value, or a weak name with no definition. */
	if (site->base == BASE_WEAK)
		target = add_symbol(object, "target", ZC_STB_WEAK, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0);
	else
		target = add_symbol(object, "target", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, target_value);

	/* The relocation. */
	add_reloc(object, text, site->offset, site->type, target, site->addend);
	return object;
}

/* Links a case as a static executable and reads the field: the link's status. */
static int
link_site(
	const struct site_case *site,
	uint64_t *field,
	char *message,
	size_t size)
{
	struct zc_obj *object;
	struct linked result;
	uint64_t place;
	uint64_t target_value;
	int status;

	/* A symbol relative to the place needs the place, which the first link tells. */
	place = 0;
	if (site->base == BASE_PLACE || site->base == BASE_PAGE) {
		object = site_object(site, 0, 0);
		link_one(&result, LK_OUTPUT_EXEC, object);
		CHECK_I64(result.status, 0);
		if (result.status != 0) {
			free_object(object);
			return -1;
		}
		place = need_symbol(&result, "_start") + site->offset;
		release(&result);
		free_object(object);
	}

	/* The value of the symbol. */
	target_value = (uint64_t)site->delta;
	if (site->base == BASE_PLACE)
		target_value = place + (uint64_t)site->delta;
	if (site->base == BASE_PAGE)
		target_value = page_of(place) + (uint64_t)site->delta;

	/* The link with the relocation. */
	object = site_object(site, 1, target_value);
	link_one(&result, LK_OUTPUT_EXEC, object);
	status = result.status;
	snprintf(message, size, "%s", result.message);
	if (status == 0) {
		place = need_symbol(&result, "_start") + site->offset;
		*field = le(bytes_at(&result, place), site->width);
	}
	release(&result);
	free_object(object);

	/* What the link made. */
	return status;
}

/* Runs the cases and checks the field or the diagnostic of each. */
static void
run_site_cases(
	const struct site_case *cases,
	size_t count)
{
	char message[TEXT_MAX];
	uint64_t field;
	size_t index;
	int status;

	/* Each case is its own link. */
	for (index = 0; index < count; index++) {
		field = 0;
		message[0] = '\0';
		status = link_site(&cases[index], &field, message, sizeof(message));
		if (cases[index].error == NULL) {
			if (status != 0 || field != cases[index].expected)
				fprintf(stderr, "site case %lu (type %lu): status %d, field 0x%lx, message: %s\n", (unsigned long)index, (unsigned long)cases[index].type, status, (unsigned long)field, message);
			CHECK_I64(status, 0);
			CHECK_U64(field, cases[index].expected);
			continue;
		}

		/* A refused case names what went wrong. */
		if (status == 0 || contains(message, cases[index].error) == 0)
			fprintf(stderr, "site case %lu (type %lu): status %d, message: %s\n", (unsigned long)index, (unsigned long)cases[index].type, status, message);
		CHECK_I64(status, -1);
		CHECK(contains(message, cases[index].error));
	}
}

/*
 * R_AARCH64_ABS64, ABS32, ABS16, PREL64, PREL32 and PREL16 ([AAELF64] 5.7.5).
 *
 * ABS64 is S + A with no check.  ABS32 checks -2^31 <= X < 2^32 and ABS16
 * -2^15 <= X < 2^16, so that a narrow signed or unsigned value is made from
 * the 64-bit result.  PREL64 is S + A - P with no check; PREL32 and PREL16
 * check the signed range of their width.  The symbols are absolute values
 * (placed relative to the place for the PREL kinds), so that every edge is
 * exact.  The field starts as 0, so each result shows what was written.
 */
static void
test_ld_a64_abs_prel(void)
{
	static const struct site_case cases[] = {
		/* ABS64: S + A = 0x1122334455667788 + 0x10. */
		{ ZC_R_AARCH64_ABS64, 0, 8, 8, BASE_ABSOLUTE, 0x1122334455667788L, 0x10, 0x1122334455667798UL, NULL },
		/* ABS32: the largest unsigned value, one past it, the smallest signed value, one below it. */
		{ ZC_R_AARCH64_ABS32, 0, 4, 8, BASE_ABSOLUTE, 0xfffffff0L, 0xf, 0xffffffffUL, NULL },
		{ ZC_R_AARCH64_ABS32, 0, 4, 8, BASE_ABSOLUTE, 0xffffffffL, 1, 0, "out of range" },
		{ ZC_R_AARCH64_ABS32, 0, 4, 8, BASE_ABSOLUTE, 0, -0x80000000L, 0x80000000UL, NULL },
		{ ZC_R_AARCH64_ABS32, 0, 4, 8, BASE_ABSOLUTE, 0, -0x80000001L, 0, "out of range" },
		/* ABS16: 0xffff, 0x10000, -0x8000, -0x8001. */
		{ ZC_R_AARCH64_ABS16, 0, 2, 8, BASE_ABSOLUTE, 0xffffL, 0, 0xffffUL, NULL },
		{ ZC_R_AARCH64_ABS16, 0, 2, 8, BASE_ABSOLUTE, 0x10000L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_ABS16, 0, 2, 8, BASE_ABSOLUTE, 0, -0x8000L, 0x8000UL, NULL },
		{ ZC_R_AARCH64_ABS16, 0, 2, 8, BASE_ABSOLUTE, 0, -0x8001L, 0, "out of range" },
		/* PREL64: S + A - P = 0x123456789 - 1. */
		{ ZC_R_AARCH64_PREL64, 0, 8, 8, BASE_PLACE, 0x123456789L, -1, 0x123456788UL, NULL },
		/* PREL32: 2^31 - 1, 2^31, -2^31, -2^31 - 1, and an addend of -4 on 0x100. */
		{ ZC_R_AARCH64_PREL32, 0, 4, 8, BASE_PLACE, 0x7fffffffL, 0, 0x7fffffffUL, NULL },
		{ ZC_R_AARCH64_PREL32, 0, 4, 8, BASE_PLACE, 0x80000000L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_PREL32, 0, 4, 8, BASE_PLACE, -0x80000000L, 0, 0x80000000UL, NULL },
		{ ZC_R_AARCH64_PREL32, 0, 4, 8, BASE_PLACE, -0x80000001L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_PREL32, 0, 4, 8, BASE_PLACE, 0x100L, -4, 0xfcUL, NULL },
		/* PREL16: 2^15 - 1, 2^15, -2^15, -2^15 - 1. */
		{ ZC_R_AARCH64_PREL16, 0, 2, 8, BASE_PLACE, 0x7fffL, 0, 0x7fffUL, NULL },
		{ ZC_R_AARCH64_PREL16, 0, 2, 8, BASE_PLACE, 0x8000L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_PREL16, 0, 2, 8, BASE_PLACE, -0x8000L, 0, 0x8000UL, NULL },
		{ ZC_R_AARCH64_PREL16, 0, 2, 8, BASE_PLACE, -0x8001L, 0, 0, "out of range" }
	};

	/* Each case is its own link. */
	run_site_cases(cases, ZC_COUNTOF(cases));
}

/*
 * The branch and address relocations of [AAELF64] 5.7.6, with the ranges
 * their checks state (the distance in bytes, a multiple of 4 for a branch):
 *
 *   CALL26 and JUMP26 (S + A - P, imm26 in bits 25:0): -2^27 <= X < 2^27.
 *   CONDBR19 (imm19 in bits 23:5): -2^20 <= X < 2^20.
 *   TSTBR14 (imm14 in bits 18:5): -2^15 <= X < 2^15.
 *   LD_PREL_LO19 (load literal, imm19 in bits 23:5): -2^20 <= X < 2^20.
 *   ADR_PREL_LO21 (immlo in bits 30:29, immhi in bits 23:5): -2^20 <= X < 2^20.
 *
 * A call to a name nothing defines (weak) is a jump to the next
 * instruction ([AAELF64] 5.7.7), so its field is 1.
 */
static void
test_ld_a64_branch_ranges(void)
{
	static const struct site_case cases[] = {
		/* BL: +2^27 - 4 is imm26 0x1ffffff; +2^27 is out; -2^27 is imm26 0x2000000; one word below is out; +8 is 2. */
		{ ZC_R_AARCH64_CALL26, WORD_BL, 4, 0, BASE_PLACE, 0x7fffffcL, 0, 0x95ffffffUL, NULL },
		{ ZC_R_AARCH64_CALL26, WORD_BL, 4, 0, BASE_PLACE, 0x8000000L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_CALL26, WORD_BL, 4, 0, BASE_PLACE, -0x8000000L, 0, 0x96000000UL, NULL },
		{ ZC_R_AARCH64_CALL26, WORD_BL, 4, 0, BASE_PLACE, -0x8000004L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_CALL26, WORD_BL, 4, 0, BASE_PLACE, 8, 0, 0x94000002UL, NULL },
		/* A distance that is not a multiple of 4 cannot be the distance of two instructions. */
		{ ZC_R_AARCH64_CALL26, WORD_BL, 4, 0, BASE_PLACE, 6, 0, 0, "multiple of 4" },
		/* The addend is part of the distance: 0x100 - 0x100. */
		{ ZC_R_AARCH64_CALL26, WORD_BL, 4, 0, BASE_PLACE, 0x100, -0x100, 0x94000000UL, NULL },
		/* A tail call: +4 is imm26 1 and -4 is imm26 0x3ffffff. */
		{ ZC_R_AARCH64_JUMP26, WORD_B, 4, 0, BASE_PLACE, 4, 0, 0x14000001UL, NULL },
		{ ZC_R_AARCH64_JUMP26, WORD_B, 4, 0, BASE_PLACE, -4, 0, 0x17ffffffUL, NULL },
		{ ZC_R_AARCH64_JUMP26, WORD_B, 4, 0, BASE_PLACE, 0x8000000L, 0, 0, "out of range" },
		/* B.cond: +2^20 - 4 is imm19 0x3ffff (0x7fffe0 in place); +2^20 is out; -2^20 is imm19 0x40000 (0x800000); one word below is out; +8 is 2. */
		{ ZC_R_AARCH64_CONDBR19, WORD_BCOND, 4, 0, BASE_PLACE, 0xffffcL, 0, 0x547fffe0UL, NULL },
		{ ZC_R_AARCH64_CONDBR19, WORD_BCOND, 4, 0, BASE_PLACE, 0x100000L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_CONDBR19, WORD_BCOND, 4, 0, BASE_PLACE, -0x100000L, 0, 0x54800000UL, NULL },
		{ ZC_R_AARCH64_CONDBR19, WORD_BCOND, 4, 0, BASE_PLACE, -0x100004L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_CONDBR19, WORD_BCOND, 4, 0, BASE_PLACE, 8, 0, 0x54000040UL, NULL },
		/* TBZ: +2^15 - 4 is imm14 0x1fff (0x3ffe0 in place); +2^15 is out; -2^15 is imm14 0x2000 (0x40000); one word below is out; +4 is 1. */
		{ ZC_R_AARCH64_TSTBR14, WORD_TBZ, 4, 0, BASE_PLACE, 0x7ffcL, 0, 0x3603ffe0UL, NULL },
		{ ZC_R_AARCH64_TSTBR14, WORD_TBZ, 4, 0, BASE_PLACE, 0x8000L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_TSTBR14, WORD_TBZ, 4, 0, BASE_PLACE, -0x8000L, 0, 0x36040000UL, NULL },
		{ ZC_R_AARCH64_TSTBR14, WORD_TBZ, 4, 0, BASE_PLACE, -0x8004L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_TSTBR14, WORD_TBZ, 4, 0, BASE_PLACE, 4, 0, 0x36000020UL, NULL },
		/* LDR (literal): the same field as B.cond, and the literal is a word apart from the load. */
		{ ZC_R_AARCH64_LD_PREL_LO19, WORD_LDR_LIT, 4, 0, BASE_PLACE, 0xffffcL, 0, 0x587fffe0UL, NULL },
		{ ZC_R_AARCH64_LD_PREL_LO19, WORD_LDR_LIT, 4, 0, BASE_PLACE, 0x100000L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_LD_PREL_LO19, WORD_LDR_LIT, 4, 0, BASE_PLACE, -0x100000L, 0, 0x58800000UL, NULL },
		{ ZC_R_AARCH64_LD_PREL_LO19, WORD_LDR_LIT, 4, 0, BASE_PLACE, -0x100004L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_LD_PREL_LO19, WORD_LDR_LIT, 4, 0, BASE_PLACE, 8, 0, 0x58000040UL, NULL },
		{ ZC_R_AARCH64_LD_PREL_LO19, WORD_LDR_LIT, 4, 0, BASE_PLACE, 0x100, -0xf8, 0x58000040UL, NULL },
		{ ZC_R_AARCH64_LD_PREL_LO19, WORD_LDR_LIT, 4, 0, BASE_PLACE, 6, 0, 0, "multiple of 4" },
		/* ADR: +2^20 - 1 is immlo 3 and immhi 0x3ffff; +2^20 is out; -2^20 is immhi 0x40000; one byte below is out; +5 is immlo 1 and immhi 1. */
		{ ZC_R_AARCH64_ADR_PREL_LO21, WORD_ADR, 4, 0, BASE_PLACE, 0xfffffL, 0, 0x707fffe0UL, NULL },
		{ ZC_R_AARCH64_ADR_PREL_LO21, WORD_ADR, 4, 0, BASE_PLACE, 0x100000L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_ADR_PREL_LO21, WORD_ADR, 4, 0, BASE_PLACE, -0x100000L, 0, 0x10800000UL, NULL },
		{ ZC_R_AARCH64_ADR_PREL_LO21, WORD_ADR, 4, 0, BASE_PLACE, -0x100001L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_ADR_PREL_LO21, WORD_ADR, 4, 0, BASE_PLACE, 5, 0, 0x30000020UL, NULL },
		/* A weak name with no definition: the call goes to the next instruction, whatever the addend; a conditional branch has no such rule and the address 0 is out of its range. */
		{ ZC_R_AARCH64_CALL26, WORD_BL, 4, 4, BASE_WEAK, 0, 0, 0x94000001UL, NULL },
		{ ZC_R_AARCH64_CALL26, WORD_BL, 4, 4, BASE_WEAK, 0, 8, 0x94000001UL, NULL },
		{ ZC_R_AARCH64_JUMP26, WORD_B, 4, 4, BASE_WEAK, 0, 0, 0x14000001UL, NULL },
		{ ZC_R_AARCH64_CONDBR19, WORD_BCOND, 4, 4, BASE_WEAK, 0, 0, 0, "out of range" }
	};

	/* Each case is its own link. */
	run_site_cases(cases, ZC_COUNTOF(cases));
}

/*
 * R_AARCH64_ADR_PREL_PG_HI21 and its _NC form: Page(S + A) - Page(P), the
 * 21-bit page count in immlo (bits 30:29) and immhi (bits 23:5).
 *
 * The place is 0x24 into the code, so it is not at the start of a page, and
 * the symbol is placed relative to the page of the place.  The checked kind
 * allows -2^32 <= X < 2^32; the _NC kind keeps the low 21 bits of X >> 12.
 */
static void
test_ld_a64_adrp_pages(void)
{
	static const struct site_case cases[] = {
		/* The same page: 0. */
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21, WORD_ADRP, 4, 0x24, BASE_PAGE, 0, 0, 0x90000000UL, NULL },
		/* The next page: one page is immlo 1; the last byte of the next page is still the next page. */
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21, WORD_ADRP, 4, 0x24, BASE_PAGE, 0x1000, 0, 0xb0000000UL, NULL },
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21, WORD_ADRP, 4, 0x24, BASE_PAGE, 0x1fff, 0, 0xb0000000UL, NULL },
		/* The page before: -1 is all ones, immlo 3 and immhi 0x7ffff. */
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21, WORD_ADRP, 4, 0x24, BASE_PAGE, -1, 0, 0xf0ffffe0UL, NULL },
		/* The addend moves the address across a page: Page(Page(P) + 0xff0 + 0x20) is one page on. */
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21, WORD_ADRP, 4, 0x24, BASE_PAGE, 0xff0, 0x20, 0xb0000000UL, NULL },
		/* The edges of the 21-bit page count: 2^32 - 4096 (count 0xfffff) and -2^32 (count -2^20) work, one more page either way is out. */
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21, WORD_ADRP, 4, 0x24, BASE_PAGE, 0xfffff000L, 0, 0xf07fffe0UL, NULL },
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21, WORD_ADRP, 4, 0x24, BASE_PAGE, 0x100000000L, 0, 0, "out of range" },
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21, WORD_ADRP, 4, 0x24, BASE_PAGE, -0x100000000L, 0, 0x90800000UL, NULL },
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21, WORD_ADRP, 4, 0x24, BASE_PAGE, -0x100001000L, 0, 0, "out of range" },
		/* The _NC kind has no check: 2^32 keeps the low 21 bits of 2^20 (0x100000), and -2^32 - 4096 keeps those of -(2^20 + 1) (0xfffff). */
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21_NC, WORD_ADRP, 4, 0x24, BASE_PAGE, 0x100000000L, 0, 0x90800000UL, NULL },
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21_NC, WORD_ADRP, 4, 0x24, BASE_PAGE, -0x100001000L, 0, 0xf07fffe0UL, NULL },
		{ ZC_R_AARCH64_ADR_PREL_PG_HI21_NC, WORD_ADRP, 4, 0x24, BASE_PAGE, 0x1000, 0, 0xb0000000UL, NULL }
	};

	/* Each case is its own link. */
	run_site_cases(cases, ZC_COUNTOF(cases));
}

/*
 * The low 12 bits of an address in an add or a load and store
 * ([AAELF64] 5.7.6): R_AARCH64_ADD_ABS_LO12_NC takes bits 11:0 of S + A, and
 * the LDST kinds take bits 11:n for an access of 2^n bytes (the offset is in
 * units of the access), so the address must be a multiple of the access.
 *
 * The expectations are the immediate (in bits 21:10) for each address:
 * 0xabc is 0x2af000 (add and byte), 0x55e000 / 4 ... worked out per line.
 */
static void
test_ld_a64_lo12_scales(void)
{
	static const struct site_case cases[] = {
		/* add and ldrb take the byte offset 0xabc: 0xabc << 10 = 0x2af000. */
		{ ZC_R_AARCH64_ADD_ABS_LO12_NC, WORD_ADD, 4, 4, BASE_ABSOLUTE, 0x12345abcL, 0, 0x912af000UL, NULL },
		{ ZC_R_AARCH64_ADD_ABS_LO12_NC, WORD_ADD, 4, 4, BASE_ABSOLUTE, 0x12345abdL, 0, 0x912af400UL, NULL },
		{ ZC_R_AARCH64_LDST8_ABS_LO12_NC, WORD_LDRB, 4, 4, BASE_ABSOLUTE, 0x12345abcL, 0, 0x396af000UL, NULL },
		/* ldrh counts halfwords: 0xabc / 2 = 0x55e, << 10 = 0x157800; an odd address is refused. */
		{ ZC_R_AARCH64_LDST16_ABS_LO12_NC, WORD_LDRH, 4, 4, BASE_ABSOLUTE, 0x12345abcL, 0, 0x79557800UL, NULL },
		{ ZC_R_AARCH64_LDST16_ABS_LO12_NC, WORD_LDRH, 4, 4, BASE_ABSOLUTE, 0x12345abdL, 0, 0, "multiple of the access size" },
		/* ldr w counts words: 0xabc / 4 = 0x2af, << 10 = 0xabc00; 0xabe is refused. */
		{ ZC_R_AARCH64_LDST32_ABS_LO12_NC, WORD_LDRW, 4, 4, BASE_ABSOLUTE, 0x12345abcL, 0, 0xb94abc00UL, NULL },
		{ ZC_R_AARCH64_LDST32_ABS_LO12_NC, WORD_LDRW, 4, 4, BASE_ABSOLUTE, 0x12345abeL, 0, 0, "multiple of the access size" },
		/* ldr x counts doublewords: 0xab8 / 8 = 0x157, << 10 = 0x55c00; 0xabc is refused. */
		{ ZC_R_AARCH64_LDST64_ABS_LO12_NC, WORD_LDRX, 4, 4, BASE_ABSOLUTE, 0x12345ab8L, 0, 0xf9455c00UL, NULL },
		{ ZC_R_AARCH64_LDST64_ABS_LO12_NC, WORD_LDRX, 4, 4, BASE_ABSOLUTE, 0x12345abcL, 0, 0, "multiple of the access size" },
		/* ldr q counts quadwords: 0xab0 / 16 = 0xab, << 10 = 0x2ac00; 0xab8 is refused. */
		{ ZC_R_AARCH64_LDST128_ABS_LO12_NC, WORD_LDRQ, 4, 4, BASE_ABSOLUTE, 0x12345ab0L, 0, 0x3dc2ac00UL, NULL },
		{ ZC_R_AARCH64_LDST128_ABS_LO12_NC, WORD_LDRQ, 4, 4, BASE_ABSOLUTE, 0x12345ab8L, 0, 0, "multiple of the access size" },
		/* The addend is added before the low bits are taken: 0xff8 + 8 is 0x1000, whose low 12 bits are 0; 0x...ff0 + 0x18 ends in 0x008, one doubleword. */
		{ ZC_R_AARCH64_LDST64_ABS_LO12_NC, WORD_LDRX, 4, 4, BASE_ABSOLUTE, 0xff8, 8, 0xf9400000UL, NULL },
		{ ZC_R_AARCH64_LDST64_ABS_LO12_NC, WORD_LDRX, 4, 4, BASE_ABSOLUTE, 0x12345ff0L, 0x18, 0xf9400400UL, NULL },
		/* The top of the page and the start of the next: 0xfff << 10 = 0x3ffc00, and 0x1000 has no offset. */
		{ ZC_R_AARCH64_ADD_ABS_LO12_NC, WORD_ADD, 4, 4, BASE_ABSOLUTE, 0xfff, 0, 0x913ffc00UL, NULL },
		{ ZC_R_AARCH64_ADD_ABS_LO12_NC, WORD_ADD, 4, 4, BASE_ABSOLUTE, 0x1000, 0, 0x91000000UL, NULL }
	};

	/* Each case is its own link. */
	run_site_cases(cases, ZC_COUNTOF(cases));
}

/* Makes the code of a program: the given words in .text, and the entry symbol at its start. */
static uint32_t
make_text(
	struct zc_obj *object,
	const uint32_t *words,
	size_t count)
{
	uint32_t text;

	/* The section and its entry symbol. */
	text = add_code(object, words, count);
	add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_NOTYPE, text, 0);
	return text;
}

/* Makes a 32-byte .data with the global symbols g (at 0) and h (at 8); the bytes from 16 on are room for two pointers. */
static uint32_t
make_data(
	struct zc_obj *object,
	uint32_t *g,
	uint32_t *h)
{
	unsigned char bytes[32];
	uint32_t data;

	/* Zero contents the relocations may write into. */
	memset(bytes, 0, sizeof(bytes));
	data = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, bytes, sizeof(bytes));
	*g = add_symbol(object, "g", ZC_STB_GLOBAL, ZC_STT_OBJECT, data, 0);
	*h = add_symbol(object, "h", ZC_STB_GLOBAL, ZC_STT_OBJECT, data, 8);
	return data;
}

/*
 * R_AARCH64_ADR_GOT_PAGE and R_AARCH64_LD64_GOT_LO12_NC in a static
 * executable ([AAELF64] 5.7.6).
 *
 * The page kind is Page(G(GDAT(S))) - Page(P) and the load kind is the
 * address of the slot, G(GDAT(S)), in 8-byte units.  Each symbol has one
 * slot of 8 bytes in .got that holds the symbol's address, in the order the
 * symbols are first named, and every use of a symbol shares its slot.  A
 * GOT reference has no addend.
 */
static void
test_ld_a64_got_static(void)
{
	static const uint32_t words[6] = {
		0x90000000UL, 0xf9400000UL, 0x90000001UL, 0xf9400021UL, 0x90000002UL, 0xf9400042UL
	};
	struct zc_obj *object;
	struct linked result;
	struct section_view got;
	uint32_t text;
	uint32_t g;
	uint32_t h;
	uint64_t start;
	uint64_t slot;
	uint64_t place;
	unsigned index;

	/* Three uses: g, h, g again (the third shares the first slot). */
	object = new_object();
	text = make_text(object, words, 6);
	make_data(object, &g, &h);
	add_reloc(object, text, 0, ZC_R_AARCH64_ADR_GOT_PAGE, g, 0);
	add_reloc(object, text, 4, ZC_R_AARCH64_LD64_GOT_LO12_NC, g, 0);
	add_reloc(object, text, 8, ZC_R_AARCH64_ADR_GOT_PAGE, h, 0);
	add_reloc(object, text, 12, ZC_R_AARCH64_LD64_GOT_LO12_NC, h, 0);
	add_reloc(object, text, 16, ZC_R_AARCH64_ADR_GOT_PAGE, g, 0);
	add_reloc(object, text, 20, ZC_R_AARCH64_LD64_GOT_LO12_NC, g, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		/* Two slots: g's then h's, each holding the symbol's address. */
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 16);
		CHECK_U64(field64(&result, got.address), need_symbol(&result, "g"));
		CHECK_U64(field64(&result, got.address + 8U), need_symbol(&result, "h"));

		/* The page of the slot less the page of the place, and the slot's offset in its page in 8-byte units (bits 21:10). */
		start = need_symbol(&result, "_start");
		for (index = 0; index < 3; index++) {
			slot = got.address;
			if (index == 1)
				slot = got.address + 8U;
			place = start + index * 8U;
			CHECK_U64(field32(&result, place), expected_adrp(words[index * 2U], (int64_t)(page_of(slot) - page_of(place))));
			CHECK_U64(field32(&result, place + 4U), words[index * 2U + 1U] | ((uint32_t)((slot & 0xfffU) >> 3) << 10));
		}
	}
	release(&result);
	free_object(object);

	/* A GOT reference with an addend is refused. */
	object = new_object();
	text = make_text(object, words, 2);
	make_data(object, &g, &h);
	add_reloc(object, text, 0, ZC_R_AARCH64_ADR_GOT_PAGE, g, 8);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "GOT reference with addend"));
	release(&result);
	free_object(object);

	/* A negative addend is refused as well. */
	object = new_object();
	text = make_text(object, words, 2);
	make_data(object, &g, &h);
	add_reloc(object, text, 4, ZC_R_AARCH64_LD64_GOT_LO12_NC, g, -8);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "GOT reference with addend"));
	release(&result);
	free_object(object);
}

/*
 * The GOT in a shared object and in a position-independent executable.
 *
 * In a shared object a global of default visibility may be replaced by
 * another module, so its slot is filled by the loader (GLOB_DAT, 1025, the
 * slot starts as 0) and a pointer to it is an ABS64 run-time relocation
 * (257, the addend, the place starts as 0).  The pointers are at .data + 16 and +24.  A hidden symbol binds here, so
 * its slot and pointer are RELATIVE (1027, the addend is the address, and
 * the place holds the address too, the loader adding the load base).  In an
 * executable every definition binds here, so all four are RELATIVE.  The
 * relocation table lists RELATIVE entries first, each group by address.
 */
static void
test_ld_a64_got_dynamic(void)
{
	static const uint32_t words[5] = {
		0x90000000UL, 0xf9400000UL, 0x90000001UL, 0xf9400021UL, 0xd65f03c0UL
	};
	struct zc_obj *object;
	struct linked result;
	struct section_view got;
	struct section_view data;
	struct rela_view entry;
	uint32_t text;
	uint32_t data_index;
	uint32_t g;
	uint32_t h;
	uint32_t g_symbol;
	uint64_t start;
	uint64_t g_address;
	uint64_t h_address;
	unsigned index;
	enum lk_output_kind kind;

	/* Both kinds of output link the same object: pointers to g + 8 and h + 4 and GOT loads of both. */
	for (index = 0; index < 2; index++) {
		kind = LK_OUTPUT_SHARED;
		if (index == 1)
			kind = LK_OUTPUT_PIE;
		object = new_object();
		text = make_text(object, words, 5);
		data_index = make_data(object, &g, &h);
		zc_obj_symbol_at(object, h)->visibility = ZC_STV_HIDDEN;
		add_reloc(object, text, 0, ZC_R_AARCH64_ADR_GOT_PAGE, g, 0);
		add_reloc(object, text, 4, ZC_R_AARCH64_LD64_GOT_LO12_NC, g, 0);
		add_reloc(object, text, 8, ZC_R_AARCH64_ADR_GOT_PAGE, h, 0);
		add_reloc(object, text, 12, ZC_R_AARCH64_LD64_GOT_LO12_NC, h, 0);
		add_reloc(object, data_index, 16, ZC_R_AARCH64_ABS64, g, 8);
		add_reloc(object, data_index, 24, ZC_R_AARCH64_ABS64, h, 4);
		link_one(&result, kind, object);
		CHECK_I64(result.status, 0);
		if (result.status != 0) {
			fprintf(stderr, "link failed: %s\n", result.message);
			release(&result);
			free_object(object);
			continue;
		}

		/* The addresses of the symbols, the slots and the pointers. */
		got = need_section(&result, ".got");
		data = need_section(&result, ".data");
		g_address = need_symbol(&result, "g");
		h_address = need_symbol(&result, "h");
		start = need_symbol(&result, "_start");
		CHECK_U64(got.size, 16);
		CHECK_U64(data.size, 32);

		/* The loads reach the slots: the page of the slot less the page of the place, and its offset in its page in 8-byte units. */
		CHECK_U64(field32(&result, start), expected_adrp(0x90000000UL, (int64_t)(page_of(got.address) - page_of(start))));
		CHECK_U64(field32(&result, start + 4U), 0xf9400000UL | ((uint32_t)((got.address & 0xfffU) >> 3) << 10));
		CHECK_U64(field32(&result, start + 8U), expected_adrp(0x90000001UL, (int64_t)(page_of(got.address + 8U) - page_of(start + 8U))));
		CHECK_U64(field32(&result, start + 12U), 0xf9400021UL | ((uint32_t)(((got.address + 8U) & 0xfffU) >> 3) << 10));
		CHECK_U64(need_section(&result, ".rela.dyn").size, 4U * 24U);

		/* A shared object: g is found at run time (GLOB_DAT, ABS64) and h binds here (RELATIVE). */
		if (kind == LK_OUTPUT_SHARED) {
			/* RELATIVE first, by address: the slot of h (.got is before .data), then the pointer to h. */
			entry = rela_at(&result, ".rela.dyn", 0);
			CHECK_U64(entry.offset, got.address + 8U);
			CHECK_U64(entry.type, R_RELATIVE);
			CHECK_U64(entry.symbol, 0);
			CHECK_U64(entry.addend, h_address);
			entry = rela_at(&result, ".rela.dyn", 1);
			CHECK_U64(entry.offset, data.address + 24U);
			CHECK_U64(entry.type, R_RELATIVE);
			CHECK_U64(entry.symbol, 0);
			CHECK_U64(entry.addend, h_address + 4U);

			/* Then the others, by address: the slot of g and the pointer to g, both against g's symbol. */
			entry = rela_at(&result, ".rela.dyn", 2);
			CHECK_U64(entry.offset, got.address);
			CHECK_U64(entry.type, R_GLOB_DAT);
			CHECK(entry.symbol != 0);
			CHECK_U64(entry.addend, 0);
			g_symbol = entry.symbol;
			entry = rela_at(&result, ".rela.dyn", 3);
			CHECK_U64(entry.offset, data.address + 16U);
			CHECK_U64(entry.type, R_ABS64);
			CHECK_U64(entry.symbol, g_symbol);
			CHECK_U64(entry.addend, 8);

			/* The slot of g and its pointer start as 0, the slot of h and the pointer to h hold the address. */
			CHECK_U64(field64(&result, got.address), 0);
			CHECK_U64(field64(&result, got.address + 8U), h_address);
			CHECK_U64(field64(&result, data.address + 16U), 0);
			CHECK_U64(field64(&result, data.address + 24U), h_address + 4U);
		}

		/* An executable: all four are RELATIVE, by address, and every place holds the address. */
		if (kind == LK_OUTPUT_PIE) {
			entry = rela_at(&result, ".rela.dyn", 0);
			CHECK_U64(entry.offset, got.address);
			CHECK_U64(entry.type, R_RELATIVE);
			CHECK_U64(entry.addend, g_address);
			entry = rela_at(&result, ".rela.dyn", 1);
			CHECK_U64(entry.offset, got.address + 8U);
			CHECK_U64(entry.type, R_RELATIVE);
			CHECK_U64(entry.addend, h_address);
			entry = rela_at(&result, ".rela.dyn", 2);
			CHECK_U64(entry.offset, data.address + 16U);
			CHECK_U64(entry.type, R_RELATIVE);
			CHECK_U64(entry.addend, g_address + 8U);
			entry = rela_at(&result, ".rela.dyn", 3);
			CHECK_U64(entry.offset, data.address + 24U);
			CHECK_U64(entry.type, R_RELATIVE);
			CHECK_U64(entry.addend, h_address + 4U);
			CHECK_U64(field64(&result, got.address), g_address);
			CHECK_U64(field64(&result, got.address + 8U), h_address);
			CHECK_U64(field64(&result, data.address + 16U), g_address + 8U);
			CHECK_U64(field64(&result, data.address + 24U), h_address + 4U);
		}
		release(&result);
		free_object(object);
	}
}

/*
 * The PLT entry of arm64: adrp x16, Page(slot); ldr x17, [x16, #slot & 0xfff];
 * br x17; nop (16 bytes).
 *
 * adrp x16 is 0x90000010 with the page distance in immlo (bits 30:29, the low
 * two bits of the 21-bit page count) and immhi (bits 23:5).  ldr x17,
 * [x16] is 0xf9400211 with the slot's offset in its page in 8-byte units in
 * bits 21:10.  br x17 is 0xd61f0220 and nop 0xd503201f.
 *
 * Entry 0x10000 and slot 0x20008: the page distance of 0x10000 is 16 pages,
 * immhi 4, so adrp is 0x90000090, and the offset 8 is one unit, so ldr is
 * 0xf9400611.  Entry 0x30000 and slot 0x20ff8: -16 pages is the 21-bit
 * number 0x1ffff0 (immlo 0, immhi 0x7fffc, 0xffff80 in place), 0x90ffff90;
 * 0xff8 is 0x1ff units, 0x1ff << 10 is 0x7fc00, 0xf947fe11.  Entry 0x10ff0
 * and slot 0x11008: the next page is immlo 1, 0xb0000010; 0xf9400611.
 */
static void
test_ld_a64_plt_entry_bytes(void)
{
	static const struct {
		uint64_t entry;
		uint64_t slot;
		uint32_t words[4];
	} cases[] = {
		{ 0x10000, 0x20008, { 0x90000090UL, 0xf9400611UL, 0xd61f0220UL, 0xd503201fUL } },
		{ 0x30000, 0x20ff8, { 0x90ffff90UL, 0xf947fe11UL, 0xd61f0220UL, 0xd503201fUL } },
		{ 0x10ff0, 0x11008, { 0xb0000010UL, 0xf9400611UL, 0xd61f0220UL, 0xd503201fUL } }
	};
	unsigned char bytes[20];
	unsigned char expected[16];
	size_t index;
	unsigned word;

	/* The table says an entry is 16 bytes. */
	CHECK_U64(a64_lk_target_ops.plt_entry_size, 16);

	/* Each case. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		memset(bytes, 0xee, sizeof(bytes));
		a64_lk_target_ops.write_plt_entry(bytes, cases[index].entry, cases[index].slot);
		for (word = 0; word < 4; word++) {
			expected[word * 4U] = (unsigned char)(cases[index].words[word] & 0xffU);
			expected[word * 4U + 1U] = (unsigned char)((cases[index].words[word] >> 8) & 0xffU);
			expected[word * 4U + 2U] = (unsigned char)((cases[index].words[word] >> 16) & 0xffU);
			expected[word * 4U + 3U] = (unsigned char)((cases[index].words[word] >> 24) & 0xffU);
		}
		CHECK_MEM(bytes, expected, 16);

		/* Nothing beyond the entry is written. */
		CHECK_U64(bytes[16], 0xee);
		CHECK_U64(bytes[19], 0xee);
	}
}

/*
 * Calls to names found at run time go through the PLT in a shared object: a
 * call to a function the shared object defines with default visibility (it
 * may be replaced) and a call to a name nothing defines each get an entry of
 * .plt and a slot of .got filled by a JUMP_SLOT relocation (1026, the slot
 * starts as 0).  The branch is the entry less the place; a second call
 * shares the entry, and a tail call goes the same way.
 */
static void
test_ld_a64_call_via_plt(void)
{
	static const uint32_t words[5] = {
		0x94000000UL, 0x14000000UL, 0x94000000UL, 0x94000000UL, 0xd65f03c0UL
	};
	struct zc_obj *object;
	struct linked result;
	struct section_view plt;
	struct rela_view first;
	struct rela_view second;
	uint32_t text;
	uint32_t f;
	uint32_t ext;
	uint64_t start;
	uint64_t entry;
	uint32_t offset_units;

	/* f is at the start of the code; its calls are at 0, 4 and 12 and the call to ext at 8. */
	object = new_object();
	text = add_code(object, words, 5);
	f = add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0);
	ext = add_symbol(object, "ext", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0);
	add_reloc(object, text, 0, ZC_R_AARCH64_CALL26, f, 0);
	add_reloc(object, text, 4, ZC_R_AARCH64_JUMP26, f, 0);
	add_reloc(object, text, 8, ZC_R_AARCH64_CALL26, ext, 0);
	add_reloc(object, text, 12, ZC_R_AARCH64_CALL26, f, 0);
	link_one(&result, LK_OUTPUT_SHARED, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		/* Two entries of 16 bytes, in the order the names were first called, and two JUMP_SLOT relocations at their slots. */
		plt = need_section(&result, ".plt");
		CHECK_U64(plt.size, 32);
		CHECK_U64(need_section(&result, ".rela.plt").size, 48);
		first = rela_at(&result, ".rela.plt", 0);
		second = rela_at(&result, ".rela.plt", 1);
		CHECK_U64(first.type, R_JUMP_SLOT);
		CHECK_U64(second.type, R_JUMP_SLOT);
		CHECK_U64(first.addend, 0);
		CHECK_U64(second.addend, 0);
		CHECK(first.symbol != 0);
		CHECK(second.symbol != 0);
		CHECK(first.symbol != second.symbol);
		CHECK_U64(second.offset, first.offset + 8U);
		CHECK_U64(field64(&result, first.offset), 0);
		CHECK_U64(field64(&result, second.offset), 0);

		/* The branches: (entry - place) / 4 in the 26 bits. */
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), 0x94000000UL | (uint32_t)(((plt.address - start) >> 2) & 0x3ffffffU));
		CHECK_U64(field32(&result, start + 4U), 0x14000000UL | (uint32_t)(((plt.address - (start + 4U)) >> 2) & 0x3ffffffU));
		CHECK_U64(field32(&result, start + 8U), 0x94000000UL | (uint32_t)(((plt.address + 16U - (start + 8U)) >> 2) & 0x3ffffffU));
		CHECK_U64(field32(&result, start + 12U), 0x94000000UL | (uint32_t)(((plt.address - (start + 12U)) >> 2) & 0x3ffffffU));

		/* The first entry reaches the first slot: adrp x16 of the slot's page, ldr x17 of its offset, br x17, nop. */
		entry = plt.address;
		CHECK_U64(field32(&result, entry), expected_adrp(0x90000010UL, (int64_t)(page_of(first.offset) - page_of(entry))));
		offset_units = (uint32_t)((first.offset & 0xfffU) >> 3);
		CHECK_U64(field32(&result, entry + 4U), 0xf9400211UL | (offset_units << 10));
		CHECK_U64(field32(&result, entry + 8U), 0xd61f0220UL);
		CHECK_U64(field32(&result, entry + 12U), 0xd503201fUL);

		/* The second reaches the second slot. */
		entry = plt.address + 16U;
		CHECK_U64(field32(&result, entry), expected_adrp(0x90000010UL, (int64_t)(page_of(second.offset) - page_of(entry))));
		offset_units = (uint32_t)((second.offset & 0xfffU) >> 3);
		CHECK_U64(field32(&result, entry + 4U), 0xf9400211UL | (offset_units << 10));
		CHECK_U64(field32(&result, entry + 8U), 0xd61f0220UL);
		CHECK_U64(field32(&result, entry + 12U), 0xd503201fUL);
	}
	release(&result);
	free_object(object);
}

/* Adds a thread-local section of zeros of the given alignment and size, and returns its index. */
static uint32_t
make_tdata(
	struct zc_obj *object,
	uint64_t align,
	size_t size)
{
	unsigned char *bytes;
	uint32_t section;

	/* The contents the loader copies into each thread's block. */
	bytes = zc_xmalloc(size);
	memset(bytes, 0, size);
	section = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, align, bytes, size);
	free(bytes);
	return section;
}

/* The address of a thread-local symbol of an output: its value is the offset in the TLS segment. */
static uint64_t
tls_address_of(
	const struct linked *result,
	const char *name)
{
	struct tls_view tls;

	/* The segment's address and the symbol's offset in it. */
	tls = tls_header(result);
	return tls.vaddr + need_symbol(result, name);
}

/*
 * The offset of a thread-local variable from the thread pointer in a static
 * executable (variant I): the block is placed above a gap of 16 bytes and
 * the padding that keeps its start at the segment's address modulo its
 * alignment, so with a segment address that is a multiple of an alignment of
 * 64 the block starts 64 above the thread pointer and with an alignment of
 * 8 or 16 it starts 16 above it.  The variable v1 is 8 into the block.
 */
static void
test_ld_a64_tprel_formula(void)
{
	static const uint32_t words[1] = { 0x91000000UL };
	static const uint64_t aligns[3] = { 8, 16, 64 };
	static const uint64_t starts[3] = { 16, 16, 64 };
	struct zc_obj *object;
	struct linked result;
	struct tls_view tls;
	uint32_t text;
	uint32_t tdata;
	uint32_t v1;
	uint64_t tprel;
	uint64_t start;
	unsigned index;

	/* Each alignment is its own program: add x0, x0, #:tprel_lo12_nc:v1. */
	for (index = 0; index < 3; index++) {
		object = new_object();
		text = make_text(object, words, 1);
		tdata = make_tdata(object, aligns[index], 16);
		v1 = add_symbol(object, "v1", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
		add_reloc(object, text, 0, ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, v1, 0);
		link_one(&result, LK_OUTPUT_EXEC, object);
		CHECK_I64(result.status, 0);
		if (result.status == 0) {
			tls = tls_header(&result);
			CHECK_U64(tls.align, aligns[index]);
			CHECK_U64(tls.memsz, 16);
			CHECK_U64(need_symbol(&result, "v1"), 8);

			/* The formula, and the numbers the alignments give: the block starts 16, 16 or 64 above the pointer, and v1 is 8 further. */
			tprel = expected_tprel(&tls, tls_address_of(&result, "v1"));
			CHECK_U64(tprel, starts[index] + 8U);
			if (aligns[index] == 64)
				CHECK_U64(tls.vaddr % 64U, 0);
			start = need_symbol(&result, "_start");
			CHECK_U64(field32(&result, start), 0x91000000UL | ((uint32_t)(tprel & 0xfffU) << 10));
		}
		release(&result);
		free_object(object);
	}
}

/*
 * The kinds of local-exec relocation of the tests below: the type, the
 * instruction it starts from, and the instruction after the link for a
 * variable whose TPREL is 24 and (0 when the kind checks the range and
 * cannot hold it) for one whose TPREL is 0x1240.
 *
 * v is 8 into a block that starts 16 above the thread pointer, so its TPREL
 * is 24; vbig is 0x1230 into a larger block, its TPREL 0x1240 (HI12 is 1, the
 * low 12 bits 0x240).  [AAELF64] 5.7.11.4: TPREL(S + A) in the field of an add
 * (bits 11:0, or bits 23:12 for HI12) or of a load and store (bits 11:n for
 * an access of 2^n bytes); the kinds without _NC check 0 <= X < 2^12 (HI12
 * checks 0 <= X < 2^24) and the _NC kinds cut the bits and check nothing
 * but, for a load and store, that the offset is a multiple of the access.
 */
static const struct {
	uint32_t type;
	uint32_t word;
	uint32_t small;
	uint32_t big;
} le_kinds[11] = {
	/* HI12: add x0, x1, #0, lsl #12; 24 >> 12 is 0 and 0x1240 >> 12 is 1 (bit 10). */
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, 0x91400020UL, 0x91400020UL, 0x91400420UL },
	/* add: 24 << 10 is 0x6000 and 0x240 << 10 is 0x90000. */
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12, 0x91000000UL, 0x91006000UL, 0 },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, 0x91000000UL, 0x91006000UL, 0x91090000UL },
	/* ldrb: the same offsets. */
	{ ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12, 0x39400000UL, 0x39406000UL, 0 },
	{ ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC, 0x39400000UL, 0x39406000UL, 0x39490000UL },
	/* ldrh: 12 << 10 is 0x3000 and 0x120 << 10 is 0x48000. */
	{ ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12, 0x79400000UL, 0x79403000UL, 0 },
	{ ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC, 0x79400000UL, 0x79403000UL, 0x79448000UL },
	/* ldr w: 6 << 10 is 0x1800 and 0x90 << 10 is 0x24000. */
	{ ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12, 0xb9400000UL, 0xb9401800UL, 0 },
	{ ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC, 0xb9400000UL, 0xb9401800UL, 0xb9424000UL },
	/* ldr x: 3 << 10 is 0xc00 and 0x48 << 10 is 0x12000. */
	{ ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12, 0xf9400000UL, 0xf9400c00UL, 0 },
	{ ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC, 0xf9400000UL, 0xf9400c00UL, 0xf9412000UL }
};

/*
 * Links a program whose code is the instructions of le_kinds, each with its
 * relocation against v (a thread-local symbol offset bytes into a block of
 * size bytes); only the kinds that can hold the big offset when big is not 0.
 */
static void
link_le_kinds(
	struct linked *result,
	enum lk_output_kind kind,
	size_t size,
	uint64_t offset,
	int big)
{
	struct zc_obj *object;
	uint32_t words[11];
	uint32_t text;
	uint32_t tdata;
	uint32_t symbol;
	unsigned index;

	/* The code, the block and the symbol. */
	for (index = 0; index < 11; index++)
		words[index] = le_kinds[index].word;
	object = new_object();
	text = make_text(object, words, 11);
	tdata = make_tdata(object, 16, size);
	symbol = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, offset);

	/* One relocation for each kind that holds the offset. */
	for (index = 0; index < 11; index++) {
		if (big != 0 && le_kinds[index].big == 0)
			continue;
		add_reloc(object, text, index * 4U, le_kinds[index].type, symbol, 0);
	}
	link_one(result, kind, object);
	free_object(object);
}

/* Links one local-exec relocation of a type and addend against a thread-local symbol v, offset bytes into a block of 0x2000 bytes. */
static void
link_le_one(
	struct linked *result,
	enum lk_output_kind kind,
	uint32_t type,
	uint32_t word,
	uint64_t offset,
	int64_t addend)
{
	struct zc_obj *object;
	uint32_t words[1];
	uint32_t text;
	uint32_t tdata;
	uint32_t symbol;

	/* One instruction and one relocation. */
	words[0] = word;
	object = new_object();
	text = make_text(object, words, 1);
	tdata = make_tdata(object, 16, 0x2000);
	symbol = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, offset);
	add_reloc(object, text, 0, type, symbol, addend);
	link_one(result, kind, object);
	free_object(object);
}

/*
 * The local-exec kinds ([AAELF64] 5.7.11.4), in a static executable and in a
 * position-independent one (the same offsets), with a small and a big
 * offset, and what they refuse: a checked kind that cannot hold the offset,
 * an offset that is not a multiple of the access, one that is past 2^24, a
 * symbol that is not thread-local, a shared object (the block is placed at
 * run time) and a thread-local symbol used by an ordinary relocation.
 */
static void
test_ld_a64_tls_le_hi_lo(void)
{
	struct linked result;
	uint64_t start;
	unsigned index;
	unsigned variant;

	/* A small block, in a static and a position-independent executable, then a big block with the kinds that can hold the offset. */
	for (variant = 0; variant < 3; variant++) {
		if (variant == 0)
			link_le_kinds(&result, LK_OUTPUT_EXEC, 16, 8, 0);
		if (variant == 1)
			link_le_kinds(&result, LK_OUTPUT_PIE, 16, 8, 0);
		if (variant == 2)
			link_le_kinds(&result, LK_OUTPUT_EXEC, 0x2000, 0x1230, 1);
		CHECK_I64(result.status, 0);
		if (result.status == 0) {
			start = need_symbol(&result, "_start");
			for (index = 0; index < 11; index++) {
				if (variant == 2 && le_kinds[index].big == 0)
					continue;
				if (variant == 2)
					CHECK_U64(field32(&result, start + index * 4U), le_kinds[index].big);
				else
					CHECK_U64(field32(&result, start + index * 4U), le_kinds[index].small);
			}
		}
		release(&result);
	}

	/* The checked kinds cannot hold 0x1240, and an offset that is not a multiple of the access (0x1244) is refused by the scaled kinds. */
	link_le_one(&result, LK_OUTPUT_EXEC, ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12, 0x91000000UL, 0x1230, 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "does not fit in 12 bits"));
	release(&result);
	link_le_one(&result, LK_OUTPUT_EXEC, ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12, 0xf9400000UL, 0x1230, 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "does not fit in 12 bits"));
	release(&result);
	link_le_one(&result, LK_OUTPUT_EXEC, ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12, 0x39400000UL, 0x1230, 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "does not fit in 12 bits"));
	release(&result);
	link_le_one(&result, LK_OUTPUT_EXEC, ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12, 0x79400000UL, 0x1230, 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "does not fit in 12 bits"));
	release(&result);
	link_le_one(&result, LK_OUTPUT_EXEC, ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12, 0xb9400000UL, 0x1230, 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "does not fit in 12 bits"));
	release(&result);
	link_le_one(&result, LK_OUTPUT_EXEC, ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC, 0xf9400000UL, 0x1234, 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "multiple of the access size"));
	release(&result);

	/* HI12 holds 24 bits: an addend of 2^24 is out, and 2^24 - 0x1000 (TPREL 16 + 2^24 - 0x1000 + 8 is under 2^24 only when the sum is) is in. */
	link_le_one(&result, LK_OUTPUT_EXEC, ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, 0x91400020UL, 8, 0x1000000);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "does not fit in 24 bits"));
	release(&result);
	link_le_one(&result, LK_OUTPUT_EXEC, ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, 0x91400020UL, 8, 0xfff000);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		/* TPREL is 16 + 8 + 0xfff000 = 0xfff018: HI12 is 0xfff, in bits 21:10 (0xfff << 10 = 0x3ffc00). */
		CHECK_U64(field32(&result, need_symbol(&result, "_start")), 0x91400020UL | 0x3ffc00UL);
	}
	release(&result);

	/* A negative TPREL cannot be held by a checked kind. */
	link_le_one(&result, LK_OUTPUT_EXEC, ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12, 0x91000000UL, 8, -100);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "does not fit in 12 bits"));
	release(&result);

	/* A shared object places its block at run time, so no fixed offset exists. */
	link_le_one(&result, LK_OUTPUT_SHARED, ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, 0x91000000UL, 8, 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "local-exec TLS in a shared object"));
	release(&result);
}

/*
 * The kinds that name a thread-local symbol and the ones that do not keep
 * apart: a thread-local relocation against an ordinary symbol, and an
 * ordinary relocation against a thread-local symbol, are refused.
 */
static void
test_ld_a64_tls_symbol_kinds(void)
{
	static const uint32_t words[1] = { 0x91000000UL };
	struct zc_obj *object;
	struct linked result;
	uint32_t text;
	uint32_t tdata;
	uint32_t ordinary;
	uint32_t thread_local;

	/* A local-exec relocation against the entry symbol, which is not thread-local. */
	object = new_object();
	text = make_text(object, words, 1);
	ordinary = zc_obj_find_symbol(object, "_start");
	add_reloc(object, text, 0, ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, ordinary, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_AARCH64_TLSLE_ADD_TPREL_LO12_NC against the symbol `_start', which is not thread-local"));
	release(&result);
	free_object(object);

	/* An absolute value of a thread-local symbol's address cannot be a pointer, and nor can its page. */
	object = new_object();
	text = make_text(object, words, 1);
	tdata = make_tdata(object, 16, 16);
	thread_local = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 0);
	add_reloc(object, text, 0, ZC_R_AARCH64_ADD_ABS_LO12_NC, thread_local, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_AARCH64_ADD_ABS_LO12_NC against the thread-local symbol `v'"));
	release(&result);
	free_object(object);
}

/*
 * The initial-exec kinds in a static executable: R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21
 * is Page(G(GTPREL(S))) - Page(P) and R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC the
 * slot's offset in its page in 8-byte units.  The code is not rewritten; the
 * slot holds the offset from the thread pointer as a constant, here 24 (the
 * block starts 16 above the pointer and v is 8 into it), and the kind has no
 * addend.
 */
static void
test_ld_a64_tls_ie_static_constant(void)
{
	static const uint32_t words[2] = { 0x90000000UL, 0xf9400000UL };
	struct zc_obj *object;
	struct linked result;
	struct section_view got;
	uint32_t text;
	uint32_t tdata;
	uint32_t v;
	uint64_t start;

	/* adrp x0, :gottprel:v; ldr x0, [x0, :gottprel_lo12:v]. */
	object = new_object();
	text = make_text(object, words, 2);
	tdata = make_tdata(object, 16, 16);
	v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
	add_reloc(object, text, 0, ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, v, 0);
	add_reloc(object, text, 4, ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, v, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 8);
		CHECK_U64(field64(&result, got.address), 24);
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), expected_adrp(0x90000000UL, (int64_t)(page_of(got.address) - page_of(start))));
		CHECK_U64(field32(&result, start + 4U), 0xf9400000UL | ((uint32_t)((got.address & 0xfffU) >> 3) << 10));
	}
	release(&result);
	free_object(object);

	/* An addend has no place in a slot. */
	object = new_object();
	text = make_text(object, words, 2);
	tdata = make_tdata(object, 16, 16);
	v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
	add_reloc(object, text, 0, ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, v, 8);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "with an addend"));
	release(&result);
	free_object(object);
}

/*
 * The initial-exec kinds in a shared object and in a position-independent
 * executable.  An executable knows its block's offset, so a slot is a
 * constant (24 for v, 8 into a block that starts 16 above the thread
 * pointer; 28 for w, 12 into it) and no run-time relocation is made.  A
 * shared object's block is placed by the loader when it starts: the slot of
 * a variable another module may replace (v, default visibility) is a
 * TLS_TPREL64 relocation against the variable's symbol (1030, addend 0) and
 * the slot of one that binds here (w, hidden) is a TLS_TPREL64 with no
 * symbol whose addend is the variable's offset in the block (12); the
 * shared object is marked DF_STATIC_TLS (0x10) in its flags.
 */
static void
test_ld_a64_tls_ie_dynamic_tprel64(void)
{
	static const uint32_t words[4] = { 0x90000000UL, 0xf9400000UL, 0x90000001UL, 0xf9400021UL };
	struct zc_obj *object;
	struct linked result;
	struct section_view got;
	struct rela_view entry;
	uint32_t text;
	uint32_t tdata;
	uint32_t v;
	uint32_t w;
	uint64_t start;
	unsigned index;
	enum lk_output_kind kind;

	/* The same program as a shared object and as an executable. */
	for (index = 0; index < 2; index++) {
		kind = LK_OUTPUT_SHARED;
		if (index == 1)
			kind = LK_OUTPUT_PIE;
		object = new_object();
		text = make_text(object, words, 4);
		tdata = make_tdata(object, 16, 16);
		v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
		w = add_symbol(object, "w", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 12);
		zc_obj_symbol_at(object, w)->visibility = ZC_STV_HIDDEN;
		add_reloc(object, text, 0, ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, v, 0);
		add_reloc(object, text, 4, ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, v, 0);
		add_reloc(object, text, 8, ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, w, 0);
		add_reloc(object, text, 12, ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, w, 0);
		link_one(&result, kind, object);
		CHECK_I64(result.status, 0);
		if (result.status != 0) {
			fprintf(stderr, "link failed: %s\n", result.message);
			release(&result);
			free_object(object);
			continue;
		}

		/* The code reaches the two slots either way: v's, then w's. */
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 16);
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), expected_adrp(0x90000000UL, (int64_t)(page_of(got.address) - page_of(start))));
		CHECK_U64(field32(&result, start + 4U), 0xf9400000UL | ((uint32_t)((got.address & 0xfffU) >> 3) << 10));
		CHECK_U64(field32(&result, start + 8U), expected_adrp(0x90000001UL, (int64_t)(page_of(got.address + 8U) - page_of(start + 8U))));
		CHECK_U64(field32(&result, start + 12U), 0xf9400021UL | ((uint32_t)(((got.address + 8U) & 0xfffU) >> 3) << 10));

		/* A shared object: two TLS_TPREL64, v's against its symbol and w's with no symbol and the offset 12 as the addend; and the flag. */
		if (kind == LK_OUTPUT_SHARED) {
			CHECK_U64(need_section(&result, ".rela.dyn").size, 48);
			entry = rela_at(&result, ".rela.dyn", 0);
			CHECK_U64(entry.offset, got.address);
			CHECK_U64(entry.type, R_TPREL64);
			CHECK(entry.symbol != 0);
			CHECK_U64(entry.addend, 0);
			entry = rela_at(&result, ".rela.dyn", 1);
			CHECK_U64(entry.offset, got.address + 8U);
			CHECK_U64(entry.type, R_TPREL64);
			CHECK_U64(entry.symbol, 0);
			CHECK_U64(entry.addend, 12);
			CHECK_U64(dynamic_value(&result, ZC_DT_FLAGS) & ZC_DF_STATIC_TLS, ZC_DF_STATIC_TLS);
		}

		/* An executable: the constants, and nothing for the loader. */
		if (kind == LK_OUTPUT_PIE) {
			CHECK_U64(dynamic_value(&result, ZC_DT_FLAGS) & ZC_DF_STATIC_TLS, 0);
			CHECK_U64(field64(&result, got.address), 24);
			CHECK_U64(field64(&result, got.address + 8U), 28);
			CHECK_U64(find_section(&result, ".rela.dyn", &got), 0);
		}
		release(&result);
		free_object(object);
	}
}

/*
 * A relocation number the linker does not handle is refused with its name,
 * or with its number when the table of names has none: the MOVW groups,
 * the copy and indirect relocations, 32-bit PLT, a number no
 * ABI uses, and the general-dynamic TLS kinds that are not the whole sequence
 * of the compiler (a lone adrp, a lone add).
 */
static void
test_ld_a64_unknown_type_error(void)
{
	static const struct {
		uint32_t type;
		int thread_local;
		const char *text;
	} cases[] = {
		{ 0x1234, 0, "unsupported relocation R_AARCH64_4660" },
		{ ZC_R_AARCH64_MOVW_UABS_G0, 0, "unsupported relocation R_AARCH64_263" },
		{ 314, 0, "unsupported relocation R_AARCH64_314" },
		{ ZC_R_AARCH64_COPY, 0, "unsupported relocation R_AARCH64_COPY" },
		{ ZC_R_AARCH64_IRELATIVE, 0, "unsupported relocation R_AARCH64_IRELATIVE" },
		{ ZC_R_AARCH64_TLSGD_ADR_PAGE21, 1, "unrecognized TLS GD sequence: it does not fit in the section" },
		{ ZC_R_AARCH64_TLSGD_ADD_LO12_NC, 1, "unrecognized TLS GD sequence: the add has no adrp" },
		{ ZC_R_AARCH64_TLSLE_MOVW_TPREL_G2, 1, "unsupported relocation R_AARCH64_544" },
		{ ZC_R_AARCH64_TLSLE_MOVW_TPREL_G1, 1, "unsupported relocation R_AARCH64_545" },
		{ ZC_R_AARCH64_TLSLE_MOVW_TPREL_G1_NC, 1, "unsupported relocation R_AARCH64_546" },
		{ ZC_R_AARCH64_TLSLE_MOVW_TPREL_G0, 1, "unsupported relocation R_AARCH64_547" },
		{ ZC_R_AARCH64_TLSLE_MOVW_TPREL_G0_NC, 1, "unsupported relocation R_AARCH64_548" },
		{ ZC_R_AARCH64_TLSGD_ADR_PREL21, 1, "unsupported relocation R_AARCH64_TLSGD_ADR_PREL21" },
		{ ZC_R_AARCH64_TLSIE_LD_GOTTPREL_PREL19, 1, "unsupported relocation R_AARCH64_TLSIE_LD_GOTTPREL_PREL19" }
	};
	static const uint32_t words[1] = { NOP };
	struct zc_obj *object;
	struct linked result;
	uint32_t text;
	uint32_t tdata;
	uint32_t symbol;
	size_t index;

	/* Each number is its own link. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		object = new_object();
		text = make_text(object, words, 1);
		tdata = make_tdata(object, 16, 16);
		if (cases[index].thread_local != 0)
			symbol = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 0);
		else
			symbol = zc_obj_find_symbol(object, "_start");
		add_reloc(object, text, 0, cases[index].type, symbol, 0);
		link_one(&result, LK_OUTPUT_EXEC, object);
		CHECK_I64(result.status, -1);
		CHECK(contains(result.message, cases[index].text));
		release(&result);
		free_object(object);
	}
}

/*
 * The TLS descriptor kinds of the tiny and large code models (560, 561 and 565 to 568) are refused: the compilers of
 * the tree do not make them.  The four of the small model are linked (see the descriptor tests below).
 */
static void
test_ld_a64_tlsdesc_rejected(void)
{
	static const uint32_t words[1] = { NOP };
	static const uint32_t types[6] = { 560, 561, 565, 566, 567, 568 };
	struct zc_obj *object;
	struct linked result;
	uint32_t text;
	uint32_t tdata;
	uint32_t symbol;
	unsigned index;

	/* Each of the numbers, against a thread-local symbol. */
	for (index = 0; index < 6; index++) {
		object = new_object();
		text = make_text(object, words, 1);
		tdata = make_tdata(object, 16, 16);
		symbol = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 0);
		add_reloc(object, text, 0, types[index], symbol, 0);
		link_one(&result, LK_OUTPUT_EXEC, object);
		CHECK_I64(result.status, -1);
		CHECK(contains(result.message, "TLS descriptors are not supported"));
		release(&result);
		free_object(object);
	}

	/* The first of them gets its number as a name, and 570 next to the run does not belong to it. */
	object = new_object();
	text = make_text(object, words, 1);
	tdata = make_tdata(object, 16, 16);
	symbol = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 0);
	add_reloc(object, text, 0, 560, symbol, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK(contains(result.message, "(R_AARCH64_560)"));
	release(&result);
	free_object(object);
	object = new_object();
	text = make_text(object, words, 1);
	symbol = zc_obj_find_symbol(object, "_start");
	add_reloc(object, text, 0, 570, symbol, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK(contains(result.message, "unsupported relocation R_AARCH64_570"));
	release(&result);
	free_object(object);
}

/*
 * The instruction words of the general-dynamic sequence the compiler writes (adrp x0; add x0, x0, #0; bl; nop) and the
 * words the linker puts in their place, worked out from the encodings: movz x0, #imm16, lsl #16 is 0xD2A00000 with the
 * immediate in bits 20:5; movk x0, #imm16 is 0xF2800000 with the immediate in bits 20:5; mrs x1, tpidr_el0 is
 * 0xD53BD041; add x0, x1, x0 is 0x8B000020.
 */
#define GD_ADRP		0x90000000UL
#define GD_ADD		0x91000000UL
#define GD_BL		0x94000000UL
#define GD_MOVZ_LSL16	0xD2A00000UL
#define GD_MOVK		0xF2800000UL
#define GD_MRS		0xD53BD041UL
#define GD_ADD_REG	0x8B000020UL

/* Returns the relocation of a section by its position, to be changed by a case. */
static struct zc_obj_reloc *
relocation_of(
	struct zc_obj *object,
	uint32_t section,
	size_t index)
{
	/* The section's relocations, in the order they were added. */
	return zc_vec_at(&zc_obj_section_at(object, section)->relocs, index);
}

/* Makes the program of a general-dynamic access to the thread-local v and returns the text section; v is at offset 8 of a block of the given size. */
static uint32_t
make_gd_program(
	struct zc_obj *object,
	uint64_t tdata_size,
	uint64_t v_offset,
	unsigned binding_visibility,
	uint32_t *symbol_out)
{
	static const uint32_t words[4] = { GD_ADRP, GD_ADD, GD_BL, NOP };
	uint32_t text;
	uint32_t tdata;
	uint32_t v;
	uint32_t callee;

	/* The sequence, v, and the call's target which nothing defines. */
	text = make_text(object, words, 4);
	tdata = make_tdata(object, 16, (size_t)tdata_size);
	v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, v_offset);
	zc_obj_symbol_at(object, v)->visibility = binding_visibility;
	callee = add_symbol(object, "__tls_get_addr", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0);
	add_reloc(object, text, 0, ZC_R_AARCH64_TLSGD_ADR_PAGE21, v, 0);
	add_reloc(object, text, 4, ZC_R_AARCH64_TLSGD_ADD_LO12_NC, v, 0);
	add_reloc(object, text, 8, ZC_R_AARCH64_CALL26, callee, 0);
	*symbol_out = v;
	return text;
}

/*
 * The general-dynamic sequence in a static executable becomes local-exec ([AAELF64] 2026Q3, "Thread-Local Storage"):
 *   movz x0, #(tprel >> 16), lsl #16; movk x0, #(tprel & 0xFFFF); mrs x1, tpidr_el0; add x0, x1, x0
 * with tprel the offset from the thread pointer of variant I: a gap of 16 and the padding of a block aligned to 16, so
 * the variable at offset 8 is 24 (words 0xD2A00000 and 0xF2800000 | 24 << 5 = 0xF2800300) and one at offset 0x10010 of
 * a block of 0x20000 is 0x10020 (the upper half 1: 0xD2A00020; the lower 0x20: 0xF2800400).  The call to
 * __tls_get_addr, which nothing defines, is not a reference and the executable has no GOT.  A sequence that is not the
 * compiler's, a call to another function and an addend are refused.
 */
static void
test_ld_a64_tls_gd_relax_le(void)
{
	static const struct {
		uint64_t size;
		uint64_t offset;
		uint32_t movz;
		uint32_t movk;
	} cases[2] = {
		{ 16, 8, 0xD2A00000UL, 0xF2800300UL },
		{ 0x20000, 0x10010, 0xD2A00020UL, 0xF2800400UL }
	};
	struct zc_obj *object;
	struct linked result;
	struct section_view section;
	uint32_t text;
	uint32_t tdata;
	uint32_t v;
	uint32_t other;
	uint64_t start;
	unsigned index;

	/* Both offsets, as a static executable. */
	for (index = 0; index < 2; index++) {
		object = new_object();
		make_gd_program(object, cases[index].size, cases[index].offset, ZC_STV_DEFAULT, &v);
		link_one(&result, LK_OUTPUT_EXEC, object);
		CHECK_I64(result.status, 0);
		if (result.status == 0) {
			start = need_symbol(&result, "_start");
			CHECK_U64(field32(&result, start), cases[index].movz);
			CHECK_U64(field32(&result, start + 4U), cases[index].movk);
			CHECK_U64(field32(&result, start + 8U), GD_MRS);
			CHECK_U64(field32(&result, start + 12U), GD_ADD_REG);
			CHECK(find_section(&result, ".got", &section) == 0);
		} else {
			fprintf(stderr, "link failed: %s\n", result.message);
		}
		release(&result);
		free_object(object);
	}

	/* A position-independent executable that defines the symbol relaxes it the same way, and makes no run-time relocation. */
	object = new_object();
	make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	link_one(&result, LK_OUTPUT_PIE, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), 0xD2A00000UL);
		CHECK_U64(field32(&result, start + 4U), 0xF2800300UL);
		CHECK_U64(field32(&result, start + 8U), GD_MRS);
		CHECK_U64(field32(&result, start + 12U), GD_ADD_REG);
		CHECK(find_section(&result, ".rela.dyn", &section) == 0);
	}
	release(&result);
	free_object(object);

	/* A sequence whose fourth word is not a nop is not the compiler's. */
	object = new_object();
	text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	zc_put_le(zc_obj_section_at(object, text)->data.data + 12, 0xD65F03C0UL, 4);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "a.o(.text+0x0): unrecognized TLS GD sequence\n"));
	release(&result);
	free_object(object);

	/* A call to another function is refused. */
	object = new_object();
	text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	other = add_symbol(object, "other", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0);
	relocation_of(object, text, 2)->symbol = other;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "is not to __tls_get_addr"));
	release(&result);
	free_object(object);

	/* The add without the adrp before it is not a sequence. */
	object = new_object();
	text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	relocation_of(object, text, 0)->type = ZC_R_AARCH64_NONE;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "the add has no adrp"));
	release(&result);
	free_object(object);

	/* The slot of a symbol has no room for an addend. */
	object = new_object();
	text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	relocation_of(object, text, 0)->addend = 8;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "with an addend"));
	release(&result);
	free_object(object);

	/* Each of the first three words must be the compiler's: adrp x1, add x0, x0, #0, lsl #12 and a plain branch are not. */
	for (index = 0; index < 3; index++) {
		static const uint32_t wrong[3] = { 0x90000001UL, 0x91400000UL, 0x14000000UL };

		object = new_object();
		text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
		zc_put_le(zc_obj_section_at(object, text)->data.data + 4U * index, wrong[index], 4);
		link_one(&result, LK_OUTPUT_EXEC, object);
		CHECK_I64(result.status, -1);
		CHECK(contains(result.message, "a.o(.text+0x0): unrecognized TLS GD sequence\n"));
		release(&result);
		free_object(object);
	}

	/* A section that ends in the middle of the last word does not hold the sequence. */
	object = new_object();
	{
		unsigned char bytes[15];

		memset(bytes, 0, sizeof(bytes));
		zc_put_le(bytes, GD_ADRP, 4);
		zc_put_le(bytes + 4, GD_ADD, 4);
		zc_put_le(bytes + 8, GD_BL, 4);
		text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, bytes, sizeof(bytes));
	}
	add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_NOTYPE, text, 0);
	tdata = make_tdata(object, 16, 16);
	v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
	other = add_symbol(object, "__tls_get_addr", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0);
	add_reloc(object, text, 0, ZC_R_AARCH64_TLSGD_ADR_PAGE21, v, 0);
	add_reloc(object, text, 4, ZC_R_AARCH64_TLSGD_ADD_LO12_NC, v, 0);
	add_reloc(object, text, 8, ZC_R_AARCH64_CALL26, other, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "does not fit in the section"));
	release(&result);
	free_object(object);

	/* The add must have a relocation of its own kind against the same symbol, and the call one of the call kind. */
	object = new_object();
	text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	other = add_symbol(object, "w", ZC_STB_GLOBAL, ZC_STT_TLS, zc_obj_symbol_at(object, v)->section, 0);
	relocation_of(object, text, 1)->symbol = other;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "the add has no matching relocation"));
	release(&result);
	free_object(object);

	object = new_object();
	text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	relocation_of(object, text, 1)->type = ZC_R_AARCH64_NONE;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "the add has no matching relocation"));
	release(&result);
	free_object(object);

	object = new_object();
	text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	relocation_of(object, text, 1)->offset = 100;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "the add has no matching relocation"));
	release(&result);
	free_object(object);

	object = new_object();
	text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	relocation_of(object, text, 2)->type = ZC_R_AARCH64_JUMP26;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "the call has no relocation of its own kind"));
	release(&result);
	free_object(object);

	/* A static executable cannot reach a thread-local name nothing defines. */
	object = new_object();
	text = make_gd_program(object, 16, 8, ZC_STV_DEFAULT, &v);
	zc_obj_symbol_at(object, v)->section = ZC_OBJ_UNDEF;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "is not defined in this output"));
	release(&result);
	free_object(object);

	/*
	 * The word builders with registers and fields that differ from the case above, worked out from the encodings:
	 * movz x2, #0xABCD, lsl #32 = 0xD2800000 | 2 << 21 | 0xABCD << 5 | 2 = 0xD2D579A2;
	 * movk x3, #0x1234, lsl #16 = 0xF2800000 | 1 << 21 | 0x1234 << 5 | 3 = 0xF2A24683;
	 * mrs x5, tpidr_el0 = 0xD53BD045; add x3, x4, x5 = 0x8B000000 | 5 << 16 | 4 << 5 | 3 = 0x8B050083;
	 * adrp x7 of 0x12345 pages: immlo 1 (bits 30:29) and immhi 0x48D1 (bits 23:5) = 0xB0091A27, and of -1 page: all
	 * ones, 0xF0FFFFE0; ldr x9, [x8, #0x7F8]: imm12 0xFF in bits 21:10 = 0xF943FD09.
	 */
	CHECK_U64(a64_word_movz(2, 0xABCD, 32), 0xD2D579A2UL);
	CHECK_U64(a64_word_movk(3, 0x1234, 16), 0xF2A24683UL);
	CHECK_U64(a64_word_mrs_tpidr(5), 0xD53BD045UL);
	CHECK_U64(a64_word_add_reg(3, 4, 5), 0x8B050083UL);
	CHECK_U64(a64_word_adrp(7, 0x12345000), 0xB0091A27UL);
	CHECK_U64(a64_word_adrp(0, -0x1000), 0xF0FFFFE0UL);
	CHECK_U64(a64_word_ldr_x_imm(9, 8, 0x7F8), 0xF943FD09UL);
}

/*
 * Links a position-independent executable made of one object and a shared library kept in a file.
 */
static void
link_pie_with_library(
	struct linked *result,
	struct zc_obj *object,
	const char *library)
{
	struct lk_input inputs[2];
	struct zc_diag diag;
	struct lk_options options;
	FILE *log;
	FILE *file;
	long length;

	/* The object, then the library by its path. */
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = object;
	inputs[0].name = "a.o";
	inputs[1].path = library;
	lk_options_init(&options, &zc_target_arm64);
	options.kind = LK_OUTPUT_PIE;
	options.output = output_path;
	remove(output_path);

	/* Runs the link. */
	memset(result, 0, sizeof(*result));
	log = open_log(&diag);
	result->status = lk_link(&options, inputs, 2, &diag);
	read_log(log, result->message, sizeof(result->message));
	fclose(log);
	if (result->status != 0)
		return;

	/* Reads the output back. */
	file = fopen(output_path, "rb");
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

/*
 * The general-dynamic sequence of a symbol of a shared library, in a position-independent executable, becomes
 * initial-exec ([AAELF64] 2026Q3, "Thread-Local Storage"):
 *   adrp x0, Page(slot); ldr x0, [x0, #(slot & 0xFFF)]; mrs x1, tpidr_el0; add x0, x1, x0
 * where the slot, 8 bytes in .got, is filled by the loader with a TLS_TPREL64 relocation (1030) against the symbol.
 * The adrp is 0x90000000 with the page distance from the first word (a 21-bit count of pages, low two bits in 30:29
 * and the rest in 23:5) and the ldr is 0xF9400000 with the slot's offset in its page in units of 8 in bits 21:10.
 */
static void
test_ld_a64_tls_gd_relax_ie(void)
{
	char library[300];
	struct zc_obj *object;
	struct lk_input input;
	struct zc_diag diag;
	struct lk_options options;
	struct linked result;
	struct section_view got;
	struct rela_view entry;
	FILE *log;
	uint32_t text;
	uint32_t tdata;
	uint32_t v;
	uint32_t callee;
	uint64_t start;
	int status;
	static const uint32_t words[4] = { GD_ADRP, GD_ADD, GD_BL, NOP };

	/* A shared library that defines the thread-local v, kept in a file. */
	sprintf(library, "%s.so", output_path);
	object = new_object();
	add_code(object, words, 1);
	tdata = make_tdata(object, 16, 16);
	add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
	memset(&input, 0, sizeof(input));
	input.object = object;
	input.name = "lib.o";
	lk_options_init(&options, &zc_target_arm64);
	options.kind = LK_OUTPUT_SHARED;
	options.output = library;
	options.entry = NULL;
	log = open_log(&diag);
	status = lk_link(&options, &input, 1, &diag);
	fclose(log);
	free_object(object);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* An executable that reaches v by the general-dynamic sequence. */
	object = new_object();
	text = make_text(object, words, 4);
	v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, ZC_OBJ_UNDEF, 0);
	callee = add_symbol(object, "__tls_get_addr", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0);
	add_reloc(object, text, 0, ZC_R_AARCH64_TLSGD_ADR_PAGE21, v, 0);
	add_reloc(object, text, 4, ZC_R_AARCH64_TLSGD_ADD_LO12_NC, v, 0);
	add_reloc(object, text, 8, ZC_R_AARCH64_CALL26, callee, 0);
	link_pie_with_library(&result, object, library);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 8);
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), expected_adrp(GD_ADRP, (int64_t)(page_of(got.address) - page_of(start))));
		CHECK_U64(field32(&result, start + 4U), 0xF9400000UL | ((uint32_t)((got.address & 0xfffU) >> 3) << 10));
		CHECK_U64(field32(&result, start + 8U), GD_MRS);
		CHECK_U64(field32(&result, start + 12U), GD_ADD_REG);

		/* The loader writes the slot: one TLS_TPREL64 against v with no addend. */
		entry = rela_at(&result, ".rela.dyn", 0);
		CHECK_U64(need_section(&result, ".rela.dyn").size, 24);
		CHECK_U64(entry.offset, got.address);
		CHECK_U64(entry.type, R_TPREL64);
		CHECK(entry.symbol != 0);
		CHECK_U64(entry.addend, 0);
	} else {
		fprintf(stderr, "link failed: %s\n", result.message);
	}
	release(&result);
	free_object(object);
	remove(library);
}

/*
 * The general-dynamic sequence in a shared object stays, and reads a pair of slots (the module and the offset) of
 * 16 bytes in .got: adrp x0 of the page of the pair, add x0, x0, #(pair & 0xFFF) (0x91000000 with the offset in bits
 * 21:10) and a bl to the PLT entry of __tls_get_addr.  A default-visibility symbol (v) may be replaced, so the
 * loader fills its pair with a TLS_DTPMOD64 (1028) and a TLS_DTPREL64 (1029) against the symbol; a hidden one (w) binds
 * here, its module id is a TLS_DTPMOD64 with no symbol and its offset in the block (12) is stored in the slot.  The
 * slots are made in the order the relocations are read: the pair of v (0 and 8), the PLT entry's slot (16), then the
 * pair of w (24 and 32).
 */
static void
test_ld_a64_tls_gd_shared(void)
{
	static const uint32_t words[8] = { GD_ADRP, GD_ADD, GD_BL, NOP, GD_ADRP, GD_ADD, GD_BL, NOP };
	struct zc_obj *object;
	struct linked result;
	struct section_view got;
	struct section_view plt;
	struct rela_view entry;
	uint32_t text;
	uint32_t tdata;
	uint32_t v;
	uint32_t w;
	uint32_t callee;
	uint64_t start;

	object = new_object();
	text = make_text(object, words, 8);
	tdata = make_tdata(object, 16, 16);
	v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
	w = add_symbol(object, "w", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 12);
	zc_obj_symbol_at(object, w)->visibility = ZC_STV_HIDDEN;
	callee = add_symbol(object, "__tls_get_addr", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0);
	add_reloc(object, text, 0, ZC_R_AARCH64_TLSGD_ADR_PAGE21, v, 0);
	add_reloc(object, text, 4, ZC_R_AARCH64_TLSGD_ADD_LO12_NC, v, 0);
	add_reloc(object, text, 8, ZC_R_AARCH64_CALL26, callee, 0);
	add_reloc(object, text, 16, ZC_R_AARCH64_TLSGD_ADR_PAGE21, w, 0);
	add_reloc(object, text, 20, ZC_R_AARCH64_TLSGD_ADD_LO12_NC, w, 0);
	add_reloc(object, text, 24, ZC_R_AARCH64_CALL26, callee, 0);
	link_one(&result, LK_OUTPUT_SHARED, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		plt = need_section(&result, ".plt");
		CHECK_U64(got.size, 32 + 8U);
		start = need_symbol(&result, "_start");

		/* The first sequence reads the pair at the start of .got and calls the one PLT entry (the second sequence calls the same). */
		CHECK_U64(field32(&result, start), expected_adrp(GD_ADRP, (int64_t)(page_of(got.address) - page_of(start))));
		CHECK_U64(field32(&result, start + 4U), GD_ADD | ((uint32_t)(got.address & 0xfffU) << 10));
		CHECK_U64(field32(&result, start + 8U), GD_BL | (uint32_t)(((plt.address - (start + 8U)) >> 2) & 0x3ffffffU));
		CHECK_U64(field32(&result, start + 12U), NOP);

		/* The second sequence reads its pair after the slot the PLT entry took between them (the slots are made in the order the relocations are read): 24 bytes on. */
		CHECK_U64(field32(&result, start + 16U), expected_adrp(GD_ADRP, (int64_t)(page_of(got.address + 24U) - page_of(start + 16U))));
		CHECK_U64(field32(&result, start + 20U), GD_ADD | ((uint32_t)((got.address + 24U) & 0xfffU) << 10));
		CHECK_U64(field32(&result, start + 24U), GD_BL | (uint32_t)(((plt.address - (start + 24U)) >> 2) & 0x3ffffffU));
		CHECK_U64(field32(&result, start + 28U), NOP);

		/* The loader's work: v's pair is two relocations against v, w's module id one with no symbol. */
		entry = rela_at(&result, ".rela.dyn", 0);
		CHECK_U64(entry.offset, got.address);
		CHECK_U64(entry.type, 1028);
		CHECK(entry.symbol != 0);
		entry = rela_at(&result, ".rela.dyn", 1);
		CHECK_U64(entry.offset, got.address + 8U);
		CHECK_U64(entry.type, 1029);
		CHECK(entry.symbol != 0);
		CHECK_U64(field64(&result, got.address + 8U), 0);
		entry = rela_at(&result, ".rela.dyn", 2);
		CHECK_U64(entry.offset, got.address + 24U);
		CHECK_U64(entry.type, 1028);
		CHECK_U64(entry.symbol, 0);

		/* w's offset in the block of the segment is 12. */
		CHECK_U64(field64(&result, got.address + 32U), 12);
	} else {
		fprintf(stderr, "link failed: %s\n", result.message);
	}
	release(&result);
	free_object(object);
}

/*
 * The instruction words of the descriptor sequence the compiler writes (adrp x0; ldr x1, [x0]; add x0, x0, #0;
 * blr x1) and the words that replace the first two in an executable (the last two become nop).
 */
#define DESC_LDR	0xF9400001UL
#define DESC_ADD	0x91000000UL
#define DESC_BLR	0xD63F0020UL

/* The same sequence with the descriptor's function in x2 (ldr x2, [x0]; blr x2), as GCC writes it. */
#define DESC_LDR_X2	0xF9400002UL
#define DESC_BLR_X2	0xD63F0040UL

/* Makes the descriptor program of one thread-local variable and returns the text section; the symbol is v at the given offset of the block. */
static uint32_t
make_desc_program(
	struct zc_obj *object,
	uint64_t tdata_size,
	uint64_t v_offset,
	uint32_t *symbol_out)
{
	static const uint32_t words[4] = { GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR };
	uint32_t text;
	uint32_t tdata;
	uint32_t v;

	/* The sequence and v, with the four relocations of the small code model. */
	text = make_text(object, words, 4);
	tdata = make_tdata(object, 16, (size_t)tdata_size);
	v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, v_offset);
	add_reloc(object, text, 0, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 0);
	add_reloc(object, text, 4, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 0);
	add_reloc(object, text, 8, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 0);
	add_reloc(object, text, 12, ZC_R_AARCH64_TLSDESC_CALL, v, 0);
	*symbol_out = v;
	return text;
}

/*
 * The descriptor sequence in a shared object stays, and reads a descriptor of two words (16 bytes in .got) that the
 * loader fills: adrp x0 of the page of the descriptor, ldr x1 with its offset in its page in units of 8 (bits 21:10),
 * add x0 with the offset itself (bits 21:10) and the blr as it was.  A default-visibility symbol (v) may be replaced,
 * so the loader's TLSDESC (1031) names it, with no addend; a hidden one (w) binds here, so its TLSDESC has no symbol
 * and the addend is its offset in the block (12).  Each variable has one descriptor, whatever the number of uses.
 */
static void
test_ld_a64_tlsdesc_shared(void)
{
	static const uint32_t words[8] = { GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR, GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR };
	struct zc_obj *object;
	struct linked result;
	struct section_view got;
	struct rela_view entry;
	uint32_t text;
	uint32_t tdata;
	uint32_t v;
	uint32_t w;
	uint64_t start;
	uint64_t place;
	uint64_t slot;
	unsigned index;
	unsigned count;

	object = new_object();
	text = make_text(object, words, 8);
	tdata = make_tdata(object, 16, 16);
	v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
	w = add_symbol(object, "w", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 12);
	zc_obj_symbol_at(object, w)->visibility = ZC_STV_HIDDEN;
	add_reloc(object, text, 0, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 0);
	add_reloc(object, text, 4, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 0);
	add_reloc(object, text, 8, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 0);
	add_reloc(object, text, 12, ZC_R_AARCH64_TLSDESC_CALL, v, 0);
	add_reloc(object, text, 16, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, w, 0);
	add_reloc(object, text, 20, ZC_R_AARCH64_TLSDESC_LD64_LO12, w, 0);
	add_reloc(object, text, 24, ZC_R_AARCH64_TLSDESC_ADD_LO12, w, 0);
	add_reloc(object, text, 28, ZC_R_AARCH64_TLSDESC_CALL, w, 0);
	link_one(&result, LK_OUTPUT_SHARED, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 32);
		start = need_symbol(&result, "_start");

		/* The descriptors are made in the order the relocations are read: v's at the start of .got, w's 16 bytes on. */
		for (index = 0; index < 2; index++) {
			place = start + 16U * index;
			slot = got.address + 16U * index;
			CHECK_U64(field32(&result, place), expected_adrp(GD_ADRP, (int64_t)(page_of(slot) - page_of(place))));
			CHECK_U64(field32(&result, place + 4U), 0xF9400001UL | ((uint32_t)((slot & 0xfffU) >> 3) << 10));
			CHECK_U64(field32(&result, place + 8U), DESC_ADD | ((uint32_t)(slot & 0xfffU) << 10));
			CHECK_U64(field32(&result, place + 12U), DESC_BLR);
		}

		/* Two TLSDESC entries, found by their place rather than by their order. */
		count = (unsigned)(need_section(&result, ".rela.dyn").size / 24U);
		CHECK_U64(count, 2);
		for (index = 0; index < count; index++) {
			entry = rela_at(&result, ".rela.dyn", index);
			CHECK_U64(entry.type, 1031);
			if (entry.offset == got.address) {
				CHECK(entry.symbol != 0);
				CHECK_U64(entry.addend, 0);
			} else {
				CHECK_U64(entry.offset, got.address + 16U);
				CHECK_U64(entry.symbol, 0);
				CHECK_U64(entry.addend, 12);
			}
		}
	} else {
		fprintf(stderr, "link failed: %s\n", result.message);
	}
	release(&result);
	free_object(object);
}

/*
 * The descriptor sequence in a static executable becomes local-exec, word for word:
 *   movz x0, #(tprel >> 16), lsl #16; movk x0, #(tprel & 0xFFFF); nop; nop
 * with the offsets of the general-dynamic case (24 for a variable at 8 of a block of 16; 0x10020 for one at 0x10010
 * of a block of 0x20000).  The executable has no GOT.  An addend is refused.
 */
static void
test_ld_a64_tlsdesc_relax_le(void)
{
	static const struct {
		uint64_t size;
		uint64_t offset;
		uint32_t movz;
		uint32_t movk;
	} cases[2] = {
		{ 16, 8, 0xD2A00000UL, 0xF2800300UL },
		{ 0x20000, 0x10010, 0xD2A00020UL, 0xF2800400UL }
	};
	struct zc_obj *object;
	struct linked result;
	struct section_view section;
	uint32_t text;
	uint32_t v;
	uint64_t start;
	unsigned index;

	/* Both offsets, as a static executable. */
	for (index = 0; index < 2; index++) {
		object = new_object();
		make_desc_program(object, cases[index].size, cases[index].offset, &v);
		link_one(&result, LK_OUTPUT_EXEC, object);
		CHECK_I64(result.status, 0);
		if (result.status == 0) {
			start = need_symbol(&result, "_start");
			CHECK_U64(field32(&result, start), cases[index].movz);
			CHECK_U64(field32(&result, start + 4U), cases[index].movk);
			CHECK_U64(field32(&result, start + 8U), NOP);
			CHECK_U64(field32(&result, start + 12U), NOP);
			CHECK(find_section(&result, ".got", &section) == 0);
		} else {
			fprintf(stderr, "link failed: %s\n", result.message);
		}
		release(&result);
		free_object(object);
	}

	/* An addend shifts the local-exec offset by that amount (positive and negative). */
	object = new_object();
	text = make_desc_program(object, 16, 8, &v);
	relocation_of(object, text, 0)->addend = 4;
	relocation_of(object, text, 1)->addend = 4;
	relocation_of(object, text, 2)->addend = 4;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), 0xD2A00000UL);
		CHECK_U64(field32(&result, start + 4U), 0xF2800380UL);
		CHECK_U64(field32(&result, start + 8U), NOP);
		CHECK_U64(field32(&result, start + 12U), NOP);
		CHECK(find_section(&result, ".got", &section) == 0);
	} else {
		fprintf(stderr, "link failed: %s\n", result.message);
	}
	release(&result);
	free_object(object);

	object = new_object();
	text = make_desc_program(object, 16, 8, &v);
	relocation_of(object, text, 0)->addend = -4;
	relocation_of(object, text, 1)->addend = -4;
	relocation_of(object, text, 2)->addend = -4;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), 0xD2A00000UL);
		CHECK_U64(field32(&result, start + 4U), 0xF2800280UL);
		CHECK_U64(field32(&result, start + 8U), NOP);
		CHECK_U64(field32(&result, start + 12U), NOP);
	} else {
		fprintf(stderr, "link failed: %s\n", result.message);
	}
	release(&result);
	free_object(object);

	/* An addend that pushes the offset below zero is refused. */
	object = new_object();
	text = make_desc_program(object, 16, 8, &v);
	relocation_of(object, text, 0)->addend = -1000;
	relocation_of(object, text, 1)->addend = -1000;
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "does not fit in 32 bits"));
	release(&result);
	free_object(object);
}

/*
 * The descriptor sequence of a symbol of a shared library, in a position-independent executable, becomes
 * initial-exec: adrp x0, Page(slot); ldr x0, [x0, #(slot & 0xFFF)]; nop; nop.  The slot, 8 bytes in .got, is filled
 * by the loader with a TLS_TPREL64 relocation (1030) against the symbol, and the executable keeps no descriptor.
 * The ldr loads x0 whichever register the compiler's ldr and blr used (x1, or x2 as GCC writes it).
 */
static void
test_ld_a64_tlsdesc_relax_ie(void)
{
	char library[300];
	struct zc_obj *object;
	struct lk_input input;
	struct zc_diag diag;
	struct lk_options options;
	struct linked result;
	struct section_view got;
	struct rela_view entry;
	FILE *log;
	uint32_t text;
	uint32_t tdata;
	uint32_t v;
	uint64_t start;
	unsigned form;
	int status;
	static const uint32_t words[2][4] = {
		{ GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR },
		{ GD_ADRP, DESC_LDR_X2, DESC_ADD, DESC_BLR_X2 }
	};

	/* A shared library that defines the thread-local v, kept in a file. */
	sprintf(library, "%s.so", output_path);
	object = new_object();
	add_code(object, words[0], 1);
	tdata = make_tdata(object, 16, 16);
	add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
	memset(&input, 0, sizeof(input));
	input.object = object;
	input.name = "lib.o";
	lk_options_init(&options, &zc_target_arm64);
	options.kind = LK_OUTPUT_SHARED;
	options.output = library;
	options.entry = NULL;
	log = open_log(&diag);
	status = lk_link(&options, &input, 1, &diag);
	fclose(log);
	free_object(object);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* An executable that reaches v by the descriptor sequence, in each register shape. */
	for (form = 0; form < 2; form++) {
		object = new_object();
		text = make_text(object, words[form], 4);
		v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, ZC_OBJ_UNDEF, 0);
		add_reloc(object, text, 0, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 0);
		add_reloc(object, text, 4, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 0);
		add_reloc(object, text, 8, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 0);
		add_reloc(object, text, 12, ZC_R_AARCH64_TLSDESC_CALL, v, 0);
		link_pie_with_library(&result, object, library);
		CHECK_I64(result.status, 0);
		if (result.status == 0) {
			got = need_section(&result, ".got");
			CHECK_U64(got.size, 8);
			start = need_symbol(&result, "_start");
			CHECK_U64(field32(&result, start), expected_adrp(GD_ADRP, (int64_t)(page_of(got.address) - page_of(start))));
			CHECK_U64(field32(&result, start + 4U), 0xF9400000UL | ((uint32_t)((got.address & 0xfffU) >> 3) << 10));
			CHECK_U64(field32(&result, start + 8U), NOP);
			CHECK_U64(field32(&result, start + 12U), NOP);

			/* The loader writes the slot: one TLS_TPREL64 against v with no addend. */
			entry = rela_at(&result, ".rela.dyn", 0);
			CHECK_U64(need_section(&result, ".rela.dyn").size, 24);
			CHECK_U64(entry.offset, got.address);
			CHECK_U64(entry.type, R_TPREL64);
			CHECK(entry.symbol != 0);
			CHECK_U64(entry.addend, 0);
		} else {
			fprintf(stderr, "link failed: %s\n", result.message);
		}
		release(&result);
		free_object(object);
	}
	/* PIE accessing v and v+4 from a shared library gets two distinct IE slots with addends 0 and 4. */
	{
		static const uint32_t pair_words[8] = {
			GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR,
			GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR
		};

		object = new_object();
		text = make_text(object, pair_words, 8);
		v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, ZC_OBJ_UNDEF, 0);
		add_reloc(object, text, 0, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 0);
		add_reloc(object, text, 4, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 0);
		add_reloc(object, text, 8, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 0);
		add_reloc(object, text, 12, ZC_R_AARCH64_TLSDESC_CALL, v, 0);
		add_reloc(object, text, 16, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 4);
		add_reloc(object, text, 20, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 4);
		add_reloc(object, text, 24, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 4);
		add_reloc(object, text, 28, ZC_R_AARCH64_TLSDESC_CALL, v, 0);
		link_pie_with_library(&result, object, library);
		CHECK_I64(result.status, 0);
		if (result.status == 0) {
			got = need_section(&result, ".got");
			CHECK_U64(got.size, 16);
			start = need_symbol(&result, "_start");
			CHECK_U64(field32(&result, start + 4U), 0xF9400000UL | ((uint32_t)((got.address & 0xfffU) >> 3) << 10));
			CHECK_U64(field32(&result, start + 20U), 0xF9400000UL | ((uint32_t)(((got.address + 8U) & 0xfffU) >> 3) << 10));
			CHECK_U64(need_section(&result, ".rela.dyn").size, 48);
			entry = rela_at(&result, ".rela.dyn", 0);
			CHECK_U64(entry.type, R_TPREL64);
			CHECK_U64(entry.addend, entry.offset == got.address ? 0 : 4);
			entry = rela_at(&result, ".rela.dyn", 1);
			CHECK_U64(entry.type, R_TPREL64);
			CHECK_U64(entry.addend, entry.offset == got.address ? 0 : 4);
		} else {
			fprintf(stderr, "link failed: %s\n", result.message);
		}
		release(&result);
		free_object(object);
	}
	remove(library);
}

/*
 * A shared object with the descriptor sequence in x2 (as GCC writes it), used twice for v, and the general-dynamic
 * sequence for v as well.  The ldr keeps x2 and the blr stays; both descriptor sequences read the one descriptor of v
 * (16 bytes at the start of .got), and the general-dynamic pair is a slot pair of its own (16 bytes on), before the
 * slot of the PLT entry of __tls_get_addr (32 bytes on).  The loader gets one TLSDESC (1031) and the pair's
 * TLS_DTPMOD64 (1028) and TLS_DTPREL64 (1029).  An addend on any word of the sequence is refused.
 */
static void
test_ld_a64_tlsdesc_shared_uses(void)
{
	static const uint32_t words[12] = {
		GD_ADRP, DESC_LDR_X2, DESC_ADD, DESC_BLR_X2,
		GD_ADRP, DESC_LDR_X2, DESC_ADD, DESC_BLR_X2,
		GD_ADRP, GD_ADD, GD_BL, NOP
	};
	struct zc_obj *object;
	struct linked result;
	struct section_view got;
	struct rela_view entry;
	uint32_t text;
	uint32_t tdata;
	uint32_t v;
	uint32_t callee;
	uint64_t start;
	uint64_t place;
	unsigned index;

	object = new_object();
	text = make_text(object, words, 12);
	tdata = make_tdata(object, 16, 16);
	v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 8);
	callee = add_symbol(object, "__tls_get_addr", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0);
	for (index = 0; index < 2; index++) {
		add_reloc(object, text, 16U * index, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 0);
		add_reloc(object, text, 16U * index + 4U, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 0);
		add_reloc(object, text, 16U * index + 8U, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 0);
		add_reloc(object, text, 16U * index + 12U, ZC_R_AARCH64_TLSDESC_CALL, v, 0);
	}
	add_reloc(object, text, 32, ZC_R_AARCH64_TLSGD_ADR_PAGE21, v, 0);
	add_reloc(object, text, 36, ZC_R_AARCH64_TLSGD_ADD_LO12_NC, v, 0);
	add_reloc(object, text, 40, ZC_R_AARCH64_CALL26, callee, 0);
	link_one(&result, LK_OUTPUT_SHARED, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 40);
		start = need_symbol(&result, "_start");

		/* Both descriptor sequences read the descriptor at the start of .got, with x2 kept. */
		for (index = 0; index < 2; index++) {
			place = start + 16U * index;
			CHECK_U64(field32(&result, place), expected_adrp(GD_ADRP, (int64_t)(page_of(got.address) - page_of(place))));
			CHECK_U64(field32(&result, place + 4U), DESC_LDR_X2 | ((uint32_t)((got.address & 0xfffU) >> 3) << 10));
			CHECK_U64(field32(&result, place + 8U), DESC_ADD | ((uint32_t)(got.address & 0xfffU) << 10));
			CHECK_U64(field32(&result, place + 12U), DESC_BLR_X2);
		}

		/* The general-dynamic sequence reads its own pair. */
		CHECK_U64(field32(&result, start + 32U), expected_adrp(GD_ADRP, (int64_t)(page_of(got.address + 16U) - page_of(start + 32U))));
		CHECK_U64(field32(&result, start + 36U), GD_ADD | ((uint32_t)((got.address + 16U) & 0xfffU) << 10));

		/* One descriptor and one pair for the loader, found by their place. */
		CHECK_U64(need_section(&result, ".rela.dyn").size / 24U, 3);
		for (index = 0; index < 3; index++) {
			entry = rela_at(&result, ".rela.dyn", index);
			CHECK(entry.symbol != 0);
			if (entry.offset == got.address)
				CHECK_U64(entry.type, 1031);
			else if (entry.offset == got.address + 16U)
				CHECK_U64(entry.type, 1028);
			else
				CHECK_U64(entry.type, 1029);
		}
	} else {
		fprintf(stderr, "link failed: %s\n", result.message);
	}
	release(&result);
	free_object(object);

	/* In a shared object, distinct addends get distinct 16-byte descriptors and duplicate addends share one. */
	{
		static const uint32_t addend_words[16] = {
			GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR,
			GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR,
			GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR,
			GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR
		};
		uint32_t w;
		uint64_t slot0;
		uint64_t slot1;
		uint64_t slot2;

		object = new_object();
		text = make_text(object, addend_words, 16);
		tdata = make_tdata(object, 32, 16);
		v = add_symbol(object, "v", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 0);
		w = add_symbol(object, "w", ZC_STB_LOCAL, ZC_STT_TLS, tdata, 12);
		/* Sequence 0: v + 0 */
		add_reloc(object, text, 0, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 0);
		add_reloc(object, text, 4, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 0);
		add_reloc(object, text, 8, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 0);
		add_reloc(object, text, 12, ZC_R_AARCH64_TLSDESC_CALL, v, 0);
		/* Sequence 1: v + 4 */
		add_reloc(object, text, 16, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 4);
		add_reloc(object, text, 20, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 4);
		add_reloc(object, text, 24, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 4);
		add_reloc(object, text, 28, ZC_R_AARCH64_TLSDESC_CALL, v, 0);
		/* Sequence 2: v + 4 again (must share sequence 1's descriptor) */
		add_reloc(object, text, 32, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 4);
		add_reloc(object, text, 36, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 4);
		add_reloc(object, text, 40, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 4);
		add_reloc(object, text, 44, ZC_R_AARCH64_TLSDESC_CALL, v, 4);
		/* Sequence 3: local w + 4 */
		add_reloc(object, text, 48, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, w, 4);
		add_reloc(object, text, 52, ZC_R_AARCH64_TLSDESC_LD64_LO12, w, 4);
		add_reloc(object, text, 56, ZC_R_AARCH64_TLSDESC_ADD_LO12, w, 4);
		add_reloc(object, text, 60, ZC_R_AARCH64_TLSDESC_CALL, w, 0);
		link_one(&result, LK_OUTPUT_SHARED, object);
		CHECK_I64(result.status, 0);
		if (result.status == 0) {
			got = need_section(&result, ".got");
			CHECK_U64(got.size, 48);
			start = need_symbol(&result, "_start");
			slot0 = got.address;
			slot1 = got.address + 16U;
			slot2 = got.address + 32U;
			CHECK_U64(field32(&result, start + 4U), 0xF9400001UL | ((uint32_t)((slot0 & 0xfffU) >> 3) << 10));
			CHECK_U64(field32(&result, start + 20U), 0xF9400001UL | ((uint32_t)((slot1 & 0xfffU) >> 3) << 10));
			CHECK_U64(field32(&result, start + 36U), 0xF9400001UL | ((uint32_t)((slot1 & 0xfffU) >> 3) << 10));
			CHECK_U64(field32(&result, start + 52U), 0xF9400001UL | ((uint32_t)((slot2 & 0xfffU) >> 3) << 10));
			CHECK_U64(need_section(&result, ".rela.dyn").size / 24U, 3);
			for (index = 0; index < 3; index++) {
				entry = rela_at(&result, ".rela.dyn", index);
				CHECK_U64(entry.type, 1031);
				if (entry.offset == slot0) {
					CHECK(entry.symbol != 0);
					CHECK_U64(entry.addend, 0);
				} else if (entry.offset == slot1) {
					CHECK(entry.symbol != 0);
					CHECK_U64(entry.addend, 4);
				} else {
					CHECK_U64(entry.offset, slot2);
					CHECK_U64(entry.symbol, 0);
					CHECK_U64(entry.addend, 16);
				}
			}
		} else {
			fprintf(stderr, "link failed: %s\n", result.message);
		}
		release(&result);
		free_object(object);
	}
}

/*
 * A position-independent executable rewrites the sequence of a symbol it defines to local-exec, as a static one does
 * (movz, movk, nop, nop; offset 24), with no GOT.  A thread-local name nothing defines (a weak reference) cannot be
 * linked: the message comes once for the symbol, whether its sequences start with the adrp or (written by hand)
 * have none.
 */
static void
test_ld_a64_tlsdesc_exec_cases(void)
{
	static const uint32_t words[8] = { GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR, GD_ADRP, DESC_LDR, DESC_ADD, DESC_BLR };
	static const char message[] = "the thread-local symbol `v' is not defined in this output";
	struct zc_obj *object;
	struct linked result;
	struct section_view section;
	const char *found;
	uint32_t text;
	uint32_t v;
	uint64_t start;
	unsigned form;
	unsigned index;

	/* A variable the executable defines. */
	object = new_object();
	make_desc_program(object, 16, 8, &v);
	link_one(&result, LK_OUTPUT_PIE, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), 0xD2A00000UL);
		CHECK_U64(field32(&result, start + 4U), 0xF2800300UL);
		CHECK_U64(field32(&result, start + 8U), NOP);
		CHECK_U64(field32(&result, start + 12U), NOP);
		CHECK(find_section(&result, ".got", &section) == 0);
	} else {
		fprintf(stderr, "link failed: %s\n", result.message);
	}
	release(&result);
	free_object(object);

	/* A weak reference nothing defines, used twice: with the adrp (form 0), and without it (form 1). */
	for (form = 0; form < 2; form++) {
		object = new_object();
		text = make_text(object, words, 8);
		v = add_symbol(object, "v", ZC_STB_WEAK, ZC_STT_TLS, ZC_OBJ_UNDEF, 0);
		for (index = 0; index < 2; index++) {
			if (form == 0)
				add_reloc(object, text, 16U * index, ZC_R_AARCH64_TLSDESC_ADR_PAGE21, v, 0);
			add_reloc(object, text, 16U * index + 4U, ZC_R_AARCH64_TLSDESC_LD64_LO12, v, 0);
			add_reloc(object, text, 16U * index + 8U, ZC_R_AARCH64_TLSDESC_ADD_LO12, v, 0);
			add_reloc(object, text, 16U * index + 12U, ZC_R_AARCH64_TLSDESC_CALL, v, 0);
		}
		link_one(&result, LK_OUTPUT_EXEC, object);
		CHECK_I64(result.status, -1);
		found = strstr(result.message, message);
		CHECK(found != NULL);
		if (found != NULL)
			CHECK(strstr(found + 1, message) == NULL);
		release(&result);
		free_object(object);
	}
}

/*
 * What a position-independent output refuses.
 *
 * A pointer of 32 or 16 bits to an address that moves cannot be written (no
 * run-time relocation holds it); a pointer in a read-only section would need
 * the loader to write the text; and in a shared object the kinds that need
 * the address of a name another module may replace now (a displacement, a
 * page, the low bits) have no copy relocation to fall back on.  Pointers to
 * an absolute value are plain numbers and are written as they are.
 */
static void
test_ld_a64_pic_refusals(void)
{
	static const struct {
		enum lk_output_kind kind;
		uint32_t type;
		int in_text;		/* the relocation is in .text (offset 4), else in a data section */
		int read_only;		/* the data section is not writable */
		int absolute;		/* the symbol is an absolute value (0x1000), else the entry symbol */
		const char *error;	/* NULL: the link works and the field is the symbol's value (0x1000) */
	} cases[] = {
		{ LK_OUTPUT_PIE, ZC_R_AARCH64_ABS32, 0, 0, 0, "R_AARCH64_ABS32 cannot be used in a position-independent output; recompile with -fPIC" },
		{ LK_OUTPUT_PIE, ZC_R_AARCH64_ABS16, 0, 0, 0, "R_AARCH64_ABS16 cannot be used in a position-independent output" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_ABS32, 0, 0, 0, "cannot be used in a position-independent output" },
		{ LK_OUTPUT_PIE, ZC_R_AARCH64_ABS32, 0, 0, 1, NULL },
		{ LK_OUTPUT_PIE, ZC_R_AARCH64_ABS64, 0, 1, 0, "R_AARCH64_ABS64 against `_start' in a read-only section would need a text relocation" },
		{ LK_OUTPUT_PIE, ZC_R_AARCH64_ABS64, 0, 1, 1, NULL },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_CONDBR19, 1, 0, 0, "R_AARCH64_CONDBR19 against the run-time symbol `_start'; recompile with -fPIC" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_TSTBR14, 1, 0, 0, "R_AARCH64_TSTBR14 against the run-time symbol `_start'" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_LD_PREL_LO19, 1, 0, 0, "R_AARCH64_LD_PREL_LO19 against the run-time symbol `_start'" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_ADR_PREL_LO21, 1, 0, 0, "R_AARCH64_ADR_PREL_LO21 against the run-time symbol `_start'" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_ADR_PREL_PG_HI21, 1, 0, 0, "R_AARCH64_ADR_PREL_PG_HI21 against the run-time symbol `_start'" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_ADR_PREL_PG_HI21_NC, 1, 0, 0, "R_AARCH64_ADR_PREL_PG_HI21_NC against the run-time symbol `_start'" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_ADD_ABS_LO12_NC, 1, 0, 0, "R_AARCH64_ADD_ABS_LO12_NC against the run-time symbol `_start'" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_LDST64_ABS_LO12_NC, 1, 0, 0, "R_AARCH64_LDST64_ABS_LO12_NC against the run-time symbol `_start'" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_PREL32, 0, 0, 0, "R_AARCH64_PREL32 against the run-time symbol `_start'" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_PREL64, 0, 0, 0, "R_AARCH64_PREL64 against the run-time symbol `_start'" },
		{ LK_OUTPUT_SHARED, ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, 1, 0, 0, "which is not thread-local" }
	};
	static const uint32_t words[3] = { NOP, NOP, NOP };
	unsigned char bytes[16];
	struct zc_obj *object;
	struct linked result;
	struct section_view data;
	uint32_t text;
	uint32_t section;
	uint32_t symbol;
	uint64_t flags;
	const char *section_name;
	size_t index;

	/* Each case is its own link. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		object = new_object();
		text = make_text(object, words, 3);
		memset(bytes, 0, sizeof(bytes));
		flags = ZC_SHF_ALLOC | ZC_SHF_WRITE;
		section_name = ".data";
		if (cases[index].read_only != 0) {
			flags = ZC_SHF_ALLOC;
			section_name = ".rodata";
		}
		section = add_section(object, section_name, ZC_SHT_PROGBITS, flags, 8, bytes, sizeof(bytes));
		if (cases[index].absolute != 0)
			symbol = add_symbol(object, "target", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x1000);
		else
			symbol = zc_obj_find_symbol(object, "_start");
		if (cases[index].in_text != 0)
			add_reloc(object, text, 4, cases[index].type, symbol, 0);
		else
			add_reloc(object, section, 0, cases[index].type, symbol, 0);
		link_one(&result, cases[index].kind, object);
		if (cases[index].error != NULL) {
			if (result.status == 0 || contains(result.message, cases[index].error) == 0)
				fprintf(stderr, "pic case %lu: status %d, message: %s\n", (unsigned long)index, result.status, result.message);
			CHECK_I64(result.status, -1);
			CHECK(contains(result.message, cases[index].error));
		} else {
			CHECK_I64(result.status, 0);
			if (result.status == 0) {
				data = need_section(&result, section_name);
				if (cases[index].type == ZC_R_AARCH64_ABS32)
					CHECK_U64(field32(&result, data.address), 0x1000);
				else
					CHECK_U64(field64(&result, data.address), 0x1000);
			}
		}
		release(&result);
		free_object(object);
	}
}

/*
 * The edges of a field and of a relocation: a relocation that does nothing
 * (R_AARCH64_NONE) leaves its bytes alone and needs no symbol, an instruction
 * or a data field that does not fit in its section is refused, and a kind that
 * reads a slot of its symbol has to have one.
 */
static void
test_ld_a64_edge_cases(void)
{
	static const uint32_t words[2] = { 0x12345678UL, 0x9abcdef0UL };
	struct zc_obj *object;
	struct linked result;
	struct rela_view entry;
	struct section_view section;
	uint32_t text;
	uint32_t data;
	uint32_t symbol;
	uint32_t g;
	uint32_t h;
	uint64_t start;

	/* NONE against the entry symbol, and one with no symbol at all, change nothing. */
	object = new_object();
	text = make_text(object, words, 2);
	symbol = zc_obj_find_symbol(object, "_start");
	add_reloc(object, text, 0, ZC_R_AARCH64_NONE, symbol, 0x1000);
	add_reloc(object, text, 4, ZC_R_AARCH64_NONE, 0, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), 0x12345678UL);
		CHECK_U64(field32(&result, start + 4U), 0x9abcdef0UL);
	}
	release(&result);
	free_object(object);

	/* A pointer to the start of the headers, which the linker defines, moves with the load address: in a position-independent executable it is RELATIVE. */
	object = new_object();
	text = make_text(object, words, 2);
	symbol = add_symbol(object, "__ehdr_start", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0);
	make_data(object, &g, &h);
	add_reloc(object, 2, 16, ZC_R_AARCH64_ABS64, symbol, 0x10);
	link_one(&result, LK_OUTPUT_PIE, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		CHECK_U64(need_section(&result, ".rela.dyn").size, 24);
		entry = rela_at(&result, ".rela.dyn", 0);
		CHECK_U64(entry.offset, need_section(&result, ".data").address + 16U);
		CHECK_U64(entry.type, R_RELATIVE);
		CHECK_U64(entry.symbol, 0);
		CHECK_U64(entry.addend, need_symbol(&result, "__ehdr_start") + 0x10U);
	}
	release(&result);
	free_object(object);

	/* A pointer with no symbol is the addend: S is 0. */
	object = new_object();
	text = make_text(object, words, 2);
	add_reloc(object, text, 0, ZC_R_AARCH64_ABS64, 0, 0x2468);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0)
		CHECK_U64(field64(&result, need_symbol(&result, "_start")), 0x2468);
	release(&result);
	free_object(object);

	/* A pointer with no symbol in a position-independent executable is a plain number too, and the loader has nothing to do for it. */
	object = new_object();
	text = make_text(object, words, 2);
	data = make_data(object, &g, &h);
	add_reloc(object, data, 16, ZC_R_AARCH64_ABS64, 0, 0x2468);
	link_one(&result, LK_OUTPUT_PIE, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		CHECK_U64(field64(&result, need_section(&result, ".data").address + 16U), 0x2468);
		CHECK_U64(find_section(&result, ".rela.dyn", &section), 0);
	}
	release(&result);
	free_object(object);

	/* A displacement and a call with no symbol are the addend less the place: S is 0. */
	object = new_object();
	text = make_text(object, words, 2);
	add_reloc(object, text, 0, ZC_R_AARCH64_PREL64, 0, 0x401000);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		start = need_symbol(&result, "_start");
		CHECK_U64(field64(&result, start), 0x401000U - start);
	}
	release(&result);
	free_object(object);
	object = new_object();
	text = make_text(object, words, 2);
	add_reloc(object, text, 0, ZC_R_AARCH64_CALL26, 0, 0x401000);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		start = need_symbol(&result, "_start");
		CHECK_U64(field32(&result, start), (0x12345678UL & ~0x3ffffffUL) | (uint32_t)(((0x401000U - start) >> 2) & 0x3ffffffU));
	}
	release(&result);
	free_object(object);

	/* A kind that reads a slot of its symbol needs one. */
	object = new_object();
	text = make_text(object, words, 2);
	add_reloc(object, text, 0, ZC_R_AARCH64_ADR_GOT_PAGE, 0, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_AARCH64_ADR_GOT_PAGE needs a symbol"));
	release(&result);
	free_object(object);

	/* An instruction field that runs past the end of the section: 4 bytes at offset 6 of 8. */
	object = new_object();
	text = make_text(object, words, 2);
	symbol = zc_obj_find_symbol(object, "_start");
	add_reloc(object, text, 6, ZC_R_AARCH64_CALL26, symbol, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "the instruction of R_AARCH64_CALL26 extends past the end of the section"));
	release(&result);
	free_object(object);

	/* A data field that runs past the end: 8 bytes at offset 4 of 8, and 2 bytes at offset 7. */
	object = new_object();
	text = make_text(object, words, 2);
	symbol = zc_obj_find_symbol(object, "_start");
	add_reloc(object, text, 4, ZC_R_AARCH64_ABS64, symbol, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "the 8-byte field of R_AARCH64_ABS64 extends past the end of the section"));
	release(&result);
	free_object(object);
	object = new_object();
	text = make_text(object, words, 2);
	symbol = zc_obj_find_symbol(object, "_start");
	add_reloc(object, text, 7, ZC_R_AARCH64_ABS16, symbol, 0);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "the 2-byte field of R_AARCH64_ABS16 extends past the end of the section"));
	release(&result);
	free_object(object);

	/* The last whole field is fine: 4 bytes at offset 4 of 8, and 2 bytes at offset 6. */
	object = new_object();
	text = make_text(object, words, 2);
	symbol = zc_obj_find_symbol(object, "_start");
	add_reloc(object, text, 4, ZC_R_AARCH64_ABS32, symbol, 0);
	add_reloc(object, text, 6, ZC_R_AARCH64_ABS16, 0, 0x55);
	link_one(&result, LK_OUTPUT_EXEC, object);
	CHECK_I64(result.status, 0);
	release(&result);
	free_object(object);
}

/*
 * The helpers of the relocation part, and the numbers of its table.
 *
 * [AAELF64] numbers the dynamic relocations RELATIVE 1027, GLOB_DAT 1025,
 * JUMP_SLOT 1026, ABS64 257 and TLS_TPREL64 1030; 1028 and 1029 are the
 * module and offset of the platform (the tree's loader).
 */
static void
test_ld_a64_ops_and_helpers(void)
{
	static const uint32_t pc_relative[8] = { 260, 261, 262, 283, 282, 280, 279, 274 };
	static const uint32_t not_pc_relative[6] = { 257, 275, 276, 277, 311, 549 };
	static const uint32_t tls[5] = { 513, 541, 549, 559, 562 };
	static const uint32_t not_tls[5] = { 0, 257, 283, 311, 570 };
	unsigned index;

	/* The table of the target. */
	CHECK(a64_lk_target_ops.target == &zc_target_arm64);
	CHECK(a64_lk_target_ops.scan == a64_lk_scan);
	CHECK(a64_lk_target_ops.apply == a64_lk_apply);
	CHECK(a64_lk_target_ops.write_plt_entry == a64_lk_write_plt_entry);
	CHECK_U64(a64_lk_target_ops.plt_entry_size, 16);
	CHECK_U64(a64_lk_target_ops.dyn_relative, 1027);
	CHECK_U64(a64_lk_target_ops.dyn_glob_dat, 1025);
	CHECK_U64(a64_lk_target_ops.dyn_jump_slot, 1026);
	CHECK_U64(a64_lk_target_ops.dyn_abs64, 257);
	CHECK_U64(a64_lk_target_ops.dyn_tpoff64, 1030);
	CHECK_U64(a64_lk_target_ops.dyn_dtpmod64, 1028);
	CHECK_U64(a64_lk_target_ops.dyn_dtpoff64, 1029);
	CHECK_I64(a64_lk_target_ops.tls_dtv_bias, 0);
	CHECK_U64(a64_lk_target_ops.text_fill, 0);

	/* The page of an address. */
	CHECK_U64(a64_page(0x12345678UL), 0x12345000UL);
	CHECK_U64(a64_page(0xfff), 0);
	CHECK_U64(a64_page(0x1000), 0x1000);
	CHECK_U64(a64_page(0xffffffffffffffffUL), 0xfffffffffffff000UL);

	/* The names: known numbers and an unknown one. */
	CHECK_STR(a64_reloc_name(0), "R_AARCH64_NONE");
	CHECK_STR(a64_reloc_name(283), "R_AARCH64_CALL26");
	CHECK_STR(a64_reloc_name(1030), "R_AARCH64_TLS_TPREL64");
	CHECK_STR(a64_reloc_name(4660), "R_AARCH64_4660");

	/* The kinds that read a GOT slot. */
	CHECK_I64(a64_reloc_needs_got(311), 1);
	CHECK_I64(a64_reloc_needs_got(312), 1);
	CHECK_I64(a64_reloc_needs_got(275), 0);
	CHECK_I64(a64_reloc_needs_got(541), 0);

	/* The displacements from the place, and what is not one. */
	for (index = 0; index < 8; index++)
		CHECK_I64(a64_reloc_is_pc_relative(pc_relative[index]), 1);
	for (index = 0; index < 6; index++)
		CHECK_I64(a64_reloc_is_pc_relative(not_pc_relative[index]), 0);

	/* The thread-local models, and what is not one. */
	for (index = 0; index < 5; index++) {
		CHECK_I64(a64_reloc_is_tls(tls[index]), 1);
		CHECK_I64(a64_reloc_is_tls(not_tls[index]), 0);
	}

	/* The run of descriptor kinds. */
	CHECK_I64(a64_reloc_is_tls_descriptor(559), 0);
	CHECK_I64(a64_reloc_is_tls_descriptor(560), 1);
	CHECK_I64(a64_reloc_is_tls_descriptor(569), 1);
	CHECK_I64(a64_reloc_is_tls_descriptor(570), 0);

	/* A thread-local offset that fits its field is accepted without the context (it is only used to report). */
	CHECK_I64(a64_check_tprel(NULL, NULL, 0, 12), 0);
	CHECK_I64(a64_check_tprel(NULL, NULL, 4095, 12), 0);
	CHECK_I64(a64_check_tprel(NULL, NULL, 0xffffff, 24), 0);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	const char *directory;
	int status;

	/* The output file of the links. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(output_path, "%s/zcc-lda64-%lu.out", directory, (unsigned long)getpid());

	/* Runs the tests in the order they are written. */
	test_ld_a64_abs_prel();
	test_ld_a64_branch_ranges();
	test_ld_a64_adrp_pages();
	test_ld_a64_lo12_scales();
	test_ld_a64_got_static();
	test_ld_a64_got_dynamic();
	test_ld_a64_plt_entry_bytes();
	test_ld_a64_call_via_plt();
	test_ld_a64_tprel_formula();
	test_ld_a64_tls_le_hi_lo();
	test_ld_a64_tls_symbol_kinds();
	test_ld_a64_tls_ie_static_constant();
	test_ld_a64_tls_ie_dynamic_tprel64();
	test_ld_a64_unknown_type_error();
	test_ld_a64_tlsdesc_rejected();
	test_ld_a64_pic_refusals();
	test_ld_a64_edge_cases();
	test_ld_a64_ops_and_helpers();
	test_ld_a64_tls_gd_relax_le();
	test_ld_a64_tls_gd_relax_ie();
	test_ld_a64_tls_gd_shared();
	test_ld_a64_tlsdesc_shared();
	test_ld_a64_tlsdesc_relax_le();
	test_ld_a64_tlsdesc_relax_ie();
	test_ld_a64_tlsdesc_shared_uses();
	test_ld_a64_tlsdesc_exec_cases();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_a64");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
