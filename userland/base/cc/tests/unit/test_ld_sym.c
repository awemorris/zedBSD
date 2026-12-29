/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker's inputs and symbol resolution.
 *
 * The expected values come from the rules of [GABI] "Symbol Table" (a strong
 * definition over a weak one, the first of equals kept, two strong
 * definitions an error, a tentative definition sharing the larger size and
 * alignment) and from the archive format of [GABI] chapter 7, worked out by
 * hand.  The inputs are built here: objects through the object model,
 * archive and shared-object bytes field by field.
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

/* How many temporary files a test keeps open at once. */
#define TEMP_SLOTS 4

/* The size of the buffers that hold an ELF image or a diagnostic text. */
#define TEXT_MAX 4096

/*
 * One link under test: the diagnostics captured in a temporary file, the
 * options and the link's context.  It must not move after start.
 */
struct fixture {
	struct zc_diag diag;
	FILE *log;
	struct lk_options options;
	struct lk_ctx ctx;
};

/*
 * Two objects loaded into one link in order, for the tests that compare
 * what two definitions of one name do.
 */
struct pair {
	struct fixture fixture;
	struct zc_obj *first;
	struct zc_obj *second;
	int second_status;
};

/*
 * The temporary files holding the archives and shared objects a test reads
 * by path; a slot is reused by the test that writes it again.
 */
static FILE *temp_files[TEMP_SLOTS];

/* Starts a link of the given kind with the diagnostics captured; the entry is "_start". */
static void
start(
	struct fixture *fixture,
	enum lk_output_kind kind)
{
	int status;

	/* The diagnostics go to a temporary file so a test can read what was said. */
	fixture->log = tmpfile();
	CHECK(fixture->log != NULL);
	zc_diag_init(&fixture->diag, "ld", fixture->log);

	/* The options a link of this kind starts with, written out so the test does not depend on the part of the linker that parses them. */
	memset(&fixture->options, 0, sizeof(fixture->options));
	fixture->options.target = &zc_target_x86_64;
	fixture->options.kind = kind;
	fixture->options.output = "a.out";
	fixture->options.interpreter = "/lib/ld.so";
	fixture->options.entry = "_start";
	fixture->options.stack_size = 0x100000U;

	/* Initializes the link. */
	status = lk_ctx_init(&fixture->ctx, &fixture->options, &fixture->diag);
	CHECK_I64(status, 0);
}

/* Frees the link and closes its log. */
static void
stop(
	struct fixture *fixture)
{
	/* The link first; the objects the test lent to it are the test's own. */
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

/* Tells whether text ends with suffix: 1 or 0. */
static int
ends_with(
	const char *text,
	const char *suffix)
{
	size_t text_length;
	size_t suffix_length;

	/* The suffix must fit, and be the last bytes. */
	text_length = strlen(text);
	suffix_length = strlen(suffix);
	if (suffix_length > text_length)
		return 0;
	if (strcmp(text + (text_length - suffix_length), suffix) != 0)
		return 0;

	/* It does. */
	return 1;
}

/* Returns the index-th file of the link (0 is the synthetic "<common>" file). */
static struct lk_file *
file_at(
	struct fixture *fixture,
	size_t index)
{
	struct lk_file **slot;

	/* The files are a vector of pointers in link order. */
	slot = zc_vec_at(&fixture->ctx.files, index);

	/* The file. */
	return *slot;
}

/* Returns the index-th archive of the link, in command order. */
static struct lk_archive *
archive_at(
	struct fixture *fixture,
	size_t index)
{
	struct lk_archive **slot;

	/* The archives are a vector of pointers in command order. */
	slot = zc_vec_at(&fixture->ctx.archives, index);

	/* The archive. */
	return *slot;
}

/* Makes an object with a 16-byte .text as its first section. */
static struct zc_obj *
new_object(void)
{
	static const unsigned char code[16] = {
		0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
		0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xc3
	};
	struct zc_obj *object;
	struct zc_obj_section *text;
	uint32_t index;

	/* The object, for the target of the link. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_x86_64);

	/* Section 1 is the code the definitions point into. */
	index = zc_obj_add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	CHECK_U64(index, 1);
	text = zc_obj_section_at(object, index);
	zc_buf_append(&text->data, code, sizeof(code));
	text->size = sizeof(code);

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

/* Adds a function symbol of 4 bytes at offset in .text; returns its index. */
static uint32_t
add_definition(
	struct zc_obj *object,
	const char *name,
	unsigned binding,
	uint64_t offset)
{
	uint32_t index;

	/* A defined symbol is in the first section. */
	index = zc_obj_add_symbol(object, name, binding, ZC_STT_FUNC, 1, offset, 4);

	/* Succeeded: the symbol's index. */
	return index;
}

/* Adds an undefined symbol; returns its index. */
static uint32_t
add_reference(
	struct zc_obj *object,
	const char *name,
	unsigned binding)
{
	uint32_t index;

	/* An undefined symbol is in no section. */
	index = zc_obj_add_symbol(object, name, binding, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);

	/* Succeeded: the symbol's index. */
	return index;
}

/* Adds a tentative (common) symbol of the given size and alignment; returns its index. */
static uint32_t
add_common(
	struct zc_obj *object,
	const char *name,
	uint64_t size,
	uint64_t alignment)
{
	uint32_t index;

	/* A common symbol's value is its alignment and its size is the size. */
	index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_OBJ_COMMON, alignment, size);

	/* Succeeded: the symbol's index. */
	return index;
}

/* Sets the visibility of one symbol. */
static void
set_visibility(
	struct zc_obj *object,
	uint32_t index,
	unsigned visibility)
{
	struct zc_obj_symbol *symbol;

	/* The visibility is a field of the symbol. */
	symbol = zc_obj_symbol_at(object, index);
	symbol->visibility = (unsigned char)visibility;
}

/* Lends one object to the link as an in-memory input; returns what lk_load_inputs returned. */
static int
load_memory(
	struct fixture *fixture,
	struct zc_obj *object,
	const char *name)
{
	struct lk_input input;
	int status;

	/* One in-memory object, with its name for messages. */
	input.path = NULL;
	input.object = object;
	input.name = name;
	input.group_start = 0;
	input.group_end = 0;

	/* Reads it. */
	status = lk_load_inputs(&fixture->ctx, &input, 1);

	/* The status. */
	return status;
}

/* Reads one file by path; returns what lk_load_inputs returned. */
static int
load_file(
	struct fixture *fixture,
	const char *path)
{
	struct lk_input input;
	int status;

	/* One file operand. */
	input.path = path;
	input.object = NULL;
	input.name = NULL;
	input.group_start = 0;
	input.group_end = 0;

	/* Reads it. */
	status = lk_load_inputs(&fixture->ctx, &input, 1);

	/* The status. */
	return status;
}

/* Starts a link and loads two objects as a.o then b.o, each with one symbol "f"; the second load's status is kept. */
static void
pair_start(
	struct pair *pair,
	enum lk_output_kind kind,
	unsigned first_binding,
	uint64_t first_offset,
	unsigned second_binding,
	uint64_t second_offset)
{
	int status;

	/* a.o and b.o each define f. */
	pair->first = new_object();
	add_definition(pair->first, "f", first_binding, first_offset);
	pair->second = new_object();
	add_definition(pair->second, "f", second_binding, second_offset);

	/* Loads a.o, then b.o: the order is the command order. */
	start(&pair->fixture, kind);
	status = load_memory(&pair->fixture, pair->first, "a.o");
	CHECK_I64(status, 0);
	pair->second_status = load_memory(&pair->fixture, pair->second, "b.o");
}

/* Frees what pair_start made. */
static void
pair_stop(
	struct pair *pair)
{
	/* The link, then the objects it only read. */
	stop(&pair->fixture);
	free_object(pair->first);
	free_object(pair->second);
}

/* Checks that a symbol is a definition in a section of the named file. */
static void
check_definition(
	const struct lk_symbol *symbol,
	const char *file_name,
	uint64_t value,
	unsigned binding)
{
	/* The symbol exists and is defined by the file. */
	CHECK(symbol != NULL);
	if (symbol == NULL)
		return;
	CHECK_U64(symbol->state, LK_SYM_DEFINED);
	CHECK_STR(symbol->file->name, file_name);
	CHECK_U64(symbol->value, value);
	CHECK_U64(symbol->binding, binding);
}

/* Makes the 60-byte header of an archive member and appends it, with the data and the pad byte. */
static void
archive_member(
	struct zc_buf *archive,
	const char *name_field,
	const void *data,
	size_t size)
{
	char header[80];
	size_t length;

	/* The fields in order: name 16, date 12, user 6, group 6, mode 8, size 10, end mark 2. */
	length = strlen(name_field);
	CHECK(length <= 16);
	memset(header, ' ', 60);
	memcpy(header, name_field, length);
	sprintf(header + 16, "%-12s%-6s%-6s%-8s%-10lu", "0", "0", "0", "100644", (unsigned long)size);
	header[58] = '`';
	header[59] = '\n';

	/* The header, the bytes, and a newline when the size is odd so the next header is on an even offset. */
	zc_buf_append(archive, header, 60);
	zc_buf_append(archive, data, size);
	if ((size & 1U) != 0)
		zc_buf_putc(archive, '\n');
}

/* Starts an archive: the magic. */
static void
archive_begin(
	struct zc_buf *archive)
{
	/* "!<arch>" and a newline. */
	zc_buf_append(archive, "!<arch>\n", 8);
}

/* Makes an object that defines up to two names and strongly refers to one (each may be NULL) and writes its ELF image. */
static void
member_image(
	struct zc_buf *image,
	const char *defined,
	const char *second_defined,
	const char *referenced)
{
	struct zc_obj *object;
	struct zc_diag diag;
	int status;

	/* The object, with the names it brings. */
	object = new_object();
	if (defined != NULL)
		add_definition(object, defined, ZC_STB_GLOBAL, 0);
	if (second_defined != NULL)
		add_definition(object, second_defined, ZC_STB_GLOBAL, 4);
	if (referenced != NULL)
		add_reference(object, referenced, ZC_STB_GLOBAL);

	/* A private function, which no other file can name and an archive's index must not list. */
	add_definition(object, "private_fn", ZC_STB_LOCAL, 8);

	/* Writes it as the ELF bytes of an archive member. */
	zc_diag_init(&diag, "ld-test", stderr);
	status = zc_elf_write_rel(object, image, &diag);
	CHECK_I64(status, 0);
	free_object(object);
}

/* Adds an archive member that is an object defining defined and referring to referenced, under the 16-byte name field. */
static void
archive_object(
	struct zc_buf *archive,
	const char *name_field,
	const char *defined,
	const char *referenced)
{
	struct zc_buf image;

	/* The member's bytes, then the member. */
	zc_buf_init(&image);
	member_image(&image, defined, NULL, referenced);
	archive_member(archive, name_field, image.data, image.length);
	zc_buf_free(&image);
}

/* Writes bytes into a temporary file kept in slot and puts its path in path (at least 64 bytes). */
static void
temp_path(
	unsigned slot,
	const void *data,
	size_t size,
	char *path)
{
	size_t written;
	int status;

	/* The file is made on first use and rewritten after that. */
	if (temp_files[slot] == NULL)
		temp_files[slot] = tmpfile();
	CHECK(temp_files[slot] != NULL);
	rewind(temp_files[slot]);
	written = fwrite(data, 1, size, temp_files[slot]);
	CHECK_U64(written, size);
	fflush(temp_files[slot]);

	/* A shorter rewrite must not leave the end of the longer one. */
	status = ftruncate(fileno(temp_files[slot]), (off_t)size);
	CHECK_I64(status, 0);

	/* The open file can be read by path through the descriptor, with no name of its own to remove. */
	sprintf(path, "/proc/self/fd/%d", fileno(temp_files[slot]));
}

/* Closes the temporary files. */
static void
temp_release(void)
{
	unsigned slot;

	/* Closing a temporary file made by tmpfile deletes it. */
	for (slot = 0; slot < TEMP_SLOTS; slot++) {
		if (temp_files[slot] != NULL)
			fclose(temp_files[slot]);
		temp_files[slot] = NULL;
	}
}

/* One section of a hand-made ELF image: the fields of its header and where its bytes come from. */
struct raw_section {
	const char *name;
	uint32_t type;
	uint64_t flags;
	uint32_t link;
	uint32_t info;
	uint64_t align;
	uint64_t entsize;
	const unsigned char *data;
	uint64_t size;
};

/* Writes value little endian in size bytes; the test's own writer, apart from the codecs under test. */
static void
put_le(
	unsigned char *bytes,
	uint64_t value,
	unsigned size)
{
	unsigned index;

	/* The least significant byte comes first. */
	for (index = 0; index < size; index++)
		bytes[index] = (unsigned char)((value >> (8U * index)) & 0xffU);
}

/* Makes one 24-byte symbol table entry. */
static void
put_symbol(
	unsigned char *entry,
	uint32_t name,
	unsigned info,
	unsigned other,
	unsigned shndx,
	uint64_t value,
	uint64_t size)
{
	/* The fields in the order of the Elf64_Sym declaration. */
	put_le(entry + 0, name, 4);
	entry[4] = (unsigned char)info;
	entry[5] = (unsigned char)other;
	put_le(entry + 6, shndx, 2);
	put_le(entry + 8, value, 8);
	put_le(entry + 16, size, 8);
}

/*
 * Builds an ELF64 shared object from hand-chosen sections and returns its
 * size.  sections[0] is the null section; a .shstrtab is added after the
 * last one.  Contents start at offset 64, each on an 8-byte boundary,
 * followed by the section header table.
 */
static size_t
build_shared(
	unsigned char *image,
	const struct raw_section *sections,
	unsigned count)
{
	unsigned char names[256];
	uint32_t name_offsets[8];
	uint64_t offsets[8];
	size_t names_length;
	size_t position;
	size_t table;
	size_t length;
	unsigned index;
	unsigned char *header;

	/* Starts from zeros, so every field not written below is 0. */
	memset(image, 0, TEXT_MAX);

	/* The section name table: a NUL, each name and its NUL, then ".shstrtab". */
	names[0] = 0;
	names_length = 1;
	name_offsets[0] = 0;
	for (index = 1; index < count; index++) {
		name_offsets[index] = (uint32_t)names_length;
		length = strlen(sections[index].name) + 1U;
		memcpy(names + names_length, sections[index].name, length);
		names_length += length;
	}
	name_offsets[count] = (uint32_t)names_length;
	memcpy(names + names_length, ".shstrtab", 10);
	names_length += 10U;

	/* The contents of each section, after the file header. */
	position = 64;
	offsets[0] = 0;
	for (index = 1; index < count; index++) {
		position = (position + 7U) & ~(size_t)7U;
		offsets[index] = position;
		memcpy(image + position, sections[index].data, (size_t)sections[index].size);
		position += (size_t)sections[index].size;
	}
	offsets[count] = position;
	memcpy(image + position, names, names_length);
	position += names_length;

	/* The header table, on an 8-byte boundary. */
	table = (position + 7U) & ~(size_t)7U;
	for (index = 1; index < count; index++) {
		header = image + table + (size_t)index * 64U;
		put_le(header + 0, name_offsets[index], 4);
		put_le(header + 4, sections[index].type, 4);
		put_le(header + 8, sections[index].flags, 8);
		put_le(header + 24, offsets[index], 8);
		put_le(header + 32, sections[index].size, 8);
		put_le(header + 40, sections[index].link, 4);
		put_le(header + 44, sections[index].info, 4);
		put_le(header + 48, sections[index].align, 8);
		put_le(header + 56, sections[index].entsize, 8);
	}
	header = image + table + (size_t)count * 64U;
	put_le(header + 0, name_offsets[count], 4);
	put_le(header + 4, ZC_SHT_STRTAB, 4);
	put_le(header + 24, offsets[count], 8);
	put_le(header + 32, names_length, 8);
	put_le(header + 48, 1, 8);

	/* The file header: ELF64, little endian, version 1, ET_DYN, x86-64. */
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = 2;
	image[5] = 1;
	image[6] = 1;
	put_le(image + 16, ZC_ET_DYN, 2);
	put_le(image + 18, ZC_EM_X86_64, 2);
	put_le(image + 20, 1, 4);
	put_le(image + 40, table, 8);
	put_le(image + 52, 64, 2);
	put_le(image + 58, 64, 2);
	put_le(image + 60, count + 1U, 2);
	put_le(image + 62, count, 2);

	/* Succeeded: the size of the image. */
	return table + ((size_t)count + 1U) * 64U;
}

/*
 * Makes a shared object image with five dynamic symbols: puts (function),
 * stdout (object), abort (undefined), hid (hidden function) and wk (weak
 * function).  With soname the dynamic section names "libc.so"; without it
 * the dynamic section holds only its end mark.
 */
static size_t
make_shared_image(
	unsigned char *image,
	int with_soname)
{
	static const unsigned char dynstr[34] = {
		0,
		'l', 'i', 'b', 'c', '.', 's', 'o', 0,
		'p', 'u', 't', 's', 0,
		's', 't', 'd', 'o', 'u', 't', 0,
		'a', 'b', 'o', 'r', 't', 0,
		'h', 'i', 'd', 0,
		'w', 'k', 0
	};
	unsigned char dynsym[144];
	unsigned char dynamic[32];
	struct raw_section sections[4];
	uint64_t dynamic_size;

	/* The symbols: puts, stdout, abort (undefined), hid (st_other 2 is hidden) and wk (weak). */
	memset(dynsym, 0, sizeof(dynsym));
	put_symbol(dynsym + 24, 9, 0x12, 0, 1, 0x1000, 8);
	put_symbol(dynsym + 48, 14, 0x11, 0, 1, 0x2000, 8);
	put_symbol(dynsym + 72, 21, 0x10, 0, 0, 0, 0);
	put_symbol(dynsym + 96, 27, 0x12, 2, 1, 0x1100, 4);
	put_symbol(dynsym + 120, 31, 0x22, 0, 1, 0x1200, 4);

	/* The dynamic section: DT_SONAME at offset 1 of .dynstr (tag 14) when asked, then the end mark. */
	memset(dynamic, 0, sizeof(dynamic));
	dynamic_size = 16;
	if (with_soname != 0) {
		put_le(dynamic + 0, 14, 8);
		put_le(dynamic + 8, 1, 8);
		dynamic_size = 32;
	}

	/* Index 1 is .dynsym, 2 .dynstr and 3 .dynamic. */
	memset(sections, 0, sizeof(sections));
	sections[1].name = ".dynsym";
	sections[1].type = ZC_SHT_DYNSYM;
	sections[1].flags = ZC_SHF_ALLOC;
	sections[1].link = 2;
	sections[1].info = 1;
	sections[1].align = 8;
	sections[1].entsize = 24;
	sections[1].data = dynsym;
	sections[1].size = sizeof(dynsym);
	sections[2].name = ".dynstr";
	sections[2].type = ZC_SHT_STRTAB;
	sections[2].flags = ZC_SHF_ALLOC;
	sections[2].align = 1;
	sections[2].data = dynstr;
	sections[2].size = sizeof(dynstr);
	sections[3].name = ".dynamic";
	sections[3].type = ZC_SHT_DYNAMIC;
	sections[3].flags = ZC_SHF_ALLOC | ZC_SHF_WRITE;
	sections[3].link = 2;
	sections[3].align = 8;
	sections[3].entsize = 16;
	sections[3].data = dynamic;
	sections[3].size = dynamic_size;

	/* Succeeded: the size of the image. */
	return build_shared(image, sections, 4);
}

/* Makes an object with a COMDAT group of one member section ".text.f" whose signature is the global function signature; other (or NULL) is a function in an ordinary .text. */
static struct zc_obj *
comdat_object(
	const char *signature,
	const char *other)
{
	struct zc_obj *object;
	struct zc_obj_section *member;
	struct zc_obj_section *group;
	uint32_t member_index;
	uint32_t group_index;
	uint32_t text_index;
	uint32_t symbol_index;

	/* The member section, flagged as a group member. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_x86_64);
	member_index = zc_obj_add_section(object, ".text.f", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP, 16, 0);
	member = zc_obj_section_at(object, member_index);
	zc_buf_put_le(&member->data, 0xc3, 1);
	member->size = 1;

	/* The signature is a global function in the member section: symbol 1. */
	symbol_index = zc_obj_add_symbol(object, signature, ZC_STB_GLOBAL, ZC_STT_FUNC, member_index, 0, 1);

	/* The group: the COMDAT flag word, then the member's section number; info names the signature symbol. */
	group_index = zc_obj_add_section(object, ".group", ZC_SHT_GROUP, 0, 4, 4);
	group = zc_obj_section_at(object, group_index);
	zc_buf_put_le(&group->data, ZC_GRP_COMDAT, 4);
	zc_buf_put_le(&group->data, member_index, 4);
	group->size = group->data.length;
	group->info = symbol_index;
	member = zc_obj_section_at(object, member_index);
	member->group = group_index;

	/* A function in ordinary code, which no group governs. */
	if (other != NULL) {
		text_index = zc_obj_add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
		member = zc_obj_section_at(object, text_index);
		zc_buf_put_le(&member->data, 0xc3, 1);
		member->size = 1;
		zc_obj_add_symbol(object, other, ZC_STB_GLOBAL, ZC_STT_FUNC, text_index, 0, 1);
	}

	/* Succeeded: the object. */
	return object;
}

/* Reads the archive in bytes with lk_ar_read; returns its status, the member count in *count and the errors it reported in *errors. */
static int
read_members(
	const unsigned char *bytes,
	size_t size,
	size_t *count,
	unsigned long *errors,
	FILE *log)
{
	struct zc_arena arena;
	struct zc_vec members;
	struct zc_diag diag;
	int status;

	/* A diagnostic sink, an arena for the names and an empty member list. */
	zc_diag_init(&diag, "ld", log);
	zc_arena_init(&arena, 0);
	zc_vec_init(&members, sizeof(struct lk_ar_member));

	/* Reads the members. */
	status = lk_ar_read(bytes, size, "test.a", &arena, &members, &diag);
	*count = members.count;
	*errors = diag.error_count;
	zc_vec_free(&members);
	zc_arena_free(&arena);

	/* The status. */
	return status;
}

/* Checks strong beats weak. */
static void
test_strong_beats_weak(void)
{
	struct pair pair;
	const struct lk_symbol *symbol;
	char text[TEXT_MAX];

	/* A weak definition at offset 0 in a.o, then a strong one at offset 4 in b.o: the strong one wins. */
	pair_start(&pair, LK_OUTPUT_EXEC, ZC_STB_WEAK, 0, ZC_STB_GLOBAL, 4);
	CHECK_I64(pair.second_status, 0);
	symbol = lk_symbol_lookup(&pair.fixture.ctx, "f");
	check_definition(symbol, "b.o", 4, ZC_STB_GLOBAL);
	CHECK_U64(symbol->type, ZC_STT_FUNC);
	CHECK_U64(symbol->size, 4);
	CHECK_U64(lk_symbol_is_undefined_weak(symbol), 0);
	CHECK_U64(symbol->section->index, 1);
	CHECK(symbol->section->file == symbol->file);
	CHECK_U64(pair.fixture.diag.error_count, 0);
	diag_text(&pair.fixture, text, sizeof(text));
	CHECK_STR(text, "");

	/* Both files' symbol tables point at the one shared record. */
	CHECK(symbol == file_at(&pair.fixture, 1)->symbols[1]);
	CHECK(symbol == file_at(&pair.fixture, 2)->symbols[1]);
	pair_stop(&pair);

	/* The same when the strong definition comes first: the weak one does not replace it. */
	pair_start(&pair, LK_OUTPUT_EXEC, ZC_STB_GLOBAL, 4, ZC_STB_WEAK, 0);
	CHECK_I64(pair.second_status, 0);
	symbol = lk_symbol_lookup(&pair.fixture.ctx, "f");
	check_definition(symbol, "a.o", 4, ZC_STB_GLOBAL);
	CHECK_U64(pair.fixture.diag.error_count, 0);
	pair_stop(&pair);
}

/* Checks weak first kept. */
static void
test_weak_first_kept(void)
{
	struct pair pair;
	const struct lk_symbol *symbol;

	/* Two weak definitions: the first file's stays, at offset 0. */
	pair_start(&pair, LK_OUTPUT_EXEC, ZC_STB_WEAK, 0, ZC_STB_WEAK, 8);
	CHECK_I64(pair.second_status, 0);
	symbol = lk_symbol_lookup(&pair.fixture.ctx, "f");
	check_definition(symbol, "a.o", 0, ZC_STB_WEAK);
	CHECK_U64(pair.fixture.diag.error_count, 0);
	pair_stop(&pair);

	/* With the offsets swapped the first file is still the one kept. */
	pair_start(&pair, LK_OUTPUT_EXEC, ZC_STB_WEAK, 8, ZC_STB_WEAK, 0);
	CHECK_I64(pair.second_status, 0);
	symbol = lk_symbol_lookup(&pair.fixture.ctx, "f");
	check_definition(symbol, "a.o", 8, ZC_STB_WEAK);
	CHECK_U64(pair.fixture.diag.error_count, 0);
	pair_stop(&pair);
}

/* Checks duplicate strong. */
static void
test_duplicate_strong(void)
{
	struct pair pair;
	struct zc_obj *third;
	const struct lk_symbol *symbol;
	char text[TEXT_MAX];
	int status;

	/* Two strong definitions: one error that names the symbol and both files. */
	pair_start(&pair, LK_OUTPUT_EXEC, ZC_STB_GLOBAL, 0, ZC_STB_GLOBAL, 4);
	CHECK_I64(pair.second_status, -1);
	CHECK_U64(pair.fixture.diag.error_count, 1);
	diag_text(&pair.fixture, text, sizeof(text));
	CHECK(contains(text, "multiple definition of `f'"));
	CHECK(contains(text, "a.o"));
	CHECK(contains(text, "b.o"));

	/* The first definition stays. */
	symbol = lk_symbol_lookup(&pair.fixture.ctx, "f");
	check_definition(symbol, "a.o", 0, ZC_STB_GLOBAL);

	/* A third strong definition is a second error. */
	third = new_object();
	add_definition(third, "f", ZC_STB_GLOBAL, 8);
	status = load_memory(&pair.fixture, third, "c.o");
	CHECK_I64(status, -1);
	CHECK_U64(pair.fixture.diag.error_count, 2);
	free_object(third);
	pair_stop(&pair);

	/* A weak definition after a strong one is no error; neither is a strong definition replacing a weak one. */
	pair_start(&pair, LK_OUTPUT_EXEC, ZC_STB_GLOBAL, 0, ZC_STB_WEAK, 4);
	CHECK_I64(pair.second_status, 0);
	CHECK_U64(pair.fixture.diag.error_count, 0);
	pair_stop(&pair);
	pair_start(&pair, LK_OUTPUT_EXEC, ZC_STB_WEAK, 0, ZC_STB_GLOBAL, 4);
	CHECK_I64(pair.second_status, 0);
	CHECK_U64(pair.fixture.diag.error_count, 0);
	pair_stop(&pair);
}

/* Checks common merge. */
static void
test_common_merge(void)
{
	struct fixture fixture;
	struct zc_obj *first;
	struct zc_obj *second;
	struct zc_obj *third;
	struct zc_obj *fourth;
	struct lk_symbol *x;
	struct lk_symbol *y;
	struct lk_symbol *z;
	struct lk_file *common_file;
	uint32_t index;
	int status;

	/* x is common in two files with different sizes and alignments; y and z come later. */
	first = new_object();
	add_common(first, "x", 4, 4);
	second = new_object();
	add_common(second, "x", 8, 8);
	third = new_object();
	add_common(third, "y", 1, 1);
	add_common(third, "z", 2, 16);
	fourth = new_object();
	add_common(fourth, "x", 2, 2);

	/* Loads them; the last one asks for less than the larger of the first two. */
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, first, "a.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, second, "b.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, third, "c.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, fourth, "e.o");
	CHECK_I64(status, 0);

	/* x is one common symbol with the larger size and the larger alignment. */
	x = lk_symbol_lookup(&fixture.ctx, "x");
	CHECK(x != NULL);
	CHECK_U64(x->state, LK_SYM_COMMON);
	CHECK_U64(x->size, 8);
	CHECK_U64(x->common_align, 8);

	/* Allocation puts them in the synthetic .bss in the order the names were seen: x at 0 (size 8), y at 8, z at 16 (alignment 16). */
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	y = lk_symbol_lookup(&fixture.ctx, "y");
	z = lk_symbol_lookup(&fixture.ctx, "z");
	common_file = file_at(&fixture, 0);
	CHECK_STR(common_file->name, "<common>");
	CHECK_U64(x->state, LK_SYM_DEFINED);
	CHECK(x->file == common_file);
	CHECK(x->section == &common_file->sections[1]);
	CHECK_U64(x->value, 0);
	CHECK_U64(y->state, LK_SYM_DEFINED);
	CHECK_U64(y->value, 8);
	CHECK_U64(z->state, LK_SYM_DEFINED);
	CHECK_U64(z->value, 16);
	CHECK_U64(x->type, ZC_STT_OBJECT);

	/* The .bss holds all three: 16 + 2 bytes, aligned to the largest alignment. */
	CHECK_STR(x->section->section->name, ".bss");
	CHECK_U64(x->section->section->type, ZC_SHT_NOBITS);
	CHECK_U64(x->section->section->size, 18);
	CHECK_U64(x->section->section->align, 16);
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);
	free_object(first);
	free_object(second);
	free_object(third);
	free_object(fourth);

	/* A weak common symbol met by a global one becomes global; the other order keeps it global. */
	first = new_object();
	index = add_common(first, "v", 4, 4);
	zc_obj_symbol_at(first, index)->binding = ZC_STB_WEAK;
	second = new_object();
	add_common(second, "v", 4, 4);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, first, "a.o");
	CHECK_I64(status, 0);
	x = lk_symbol_lookup(&fixture.ctx, "v");
	CHECK_U64(x->binding, ZC_STB_WEAK);
	status = load_memory(&fixture, second, "b.o");
	CHECK_I64(status, 0);
	CHECK_U64(x->binding, ZC_STB_GLOBAL);
	stop(&fixture);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, second, "b.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, first, "a.o");
	CHECK_I64(status, 0);
	x = lk_symbol_lookup(&fixture.ctx, "v");
	CHECK_U64(x->binding, ZC_STB_GLOBAL);
	stop(&fixture);
	free_object(first);
	free_object(second);

	/* An alignment that is not a power of two (a damaged in-memory object) is an error, not a crash. */
	first = new_object();
	add_common(first, "w", 4, 3);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, first, "d.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	stop(&fixture);
	free_object(first);
}

/* Checks common beats weak. */
static void
test_common_beats_weak(void)
{
	struct fixture fixture;
	struct zc_obj *weak_object;
	struct zc_obj *common_object;
	struct lk_symbol *symbol;
	int status;

	/* A weak definition, then a common symbol: the tentative definition takes its place. */
	weak_object = new_object();
	add_definition(weak_object, "f", ZC_STB_WEAK, 0);
	common_object = new_object();
	add_common(common_object, "f", 8, 8);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, weak_object, "a.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, common_object, "b.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "f");
	CHECK_U64(symbol->state, LK_SYM_COMMON);
	CHECK_U64(symbol->size, 8);
	CHECK_U64(symbol->common_align, 8);
	CHECK_STR(symbol->file->name, "b.o");
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);

	/* The other order: a weak definition does not replace a common symbol. */
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, common_object, "b.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, weak_object, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "f");
	CHECK_U64(symbol->state, LK_SYM_COMMON);
	CHECK_STR(symbol->file->name, "b.o");
	CHECK_U64(fixture.diag.error_count, 0);

	/* After allocation it is placed in the synthetic .bss. */
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(symbol->state, LK_SYM_DEFINED);
	CHECK_STR(symbol->file->name, "<common>");
	stop(&fixture);
	free_object(weak_object);
	free_object(common_object);
}

/* Checks strong beats common. */
static void
test_strong_beats_common(void)
{
	struct fixture fixture;
	struct zc_obj *common_object;
	struct zc_obj *strong_object;
	struct zc_obj *big_object;
	struct lk_symbol *symbol;
	char text[TEXT_MAX];
	int status;

	/* A common symbol of 4 bytes, a strong definition of 4 bytes and a common symbol of 64 bytes. */
	common_object = new_object();
	add_common(common_object, "x", 4, 4);
	strong_object = new_object();
	add_definition(strong_object, "x", ZC_STB_GLOBAL, 4);
	big_object = new_object();
	add_common(big_object, "x", 64, 8);

	/* Common first: the strong definition replaces it with no complaint. */
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, common_object, "a.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, strong_object, "b.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "x");
	check_definition(symbol, "b.o", 4, ZC_STB_GLOBAL);
	CHECK_U64(fixture.diag.error_count, 0);
	CHECK_U64(fixture.diag.warning_count, 0);
	stop(&fixture);

	/* Strong first: the common symbol does not replace it. */
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, strong_object, "b.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, common_object, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "x");
	check_definition(symbol, "b.o", 4, ZC_STB_GLOBAL);
	CHECK_U64(fixture.diag.error_count, 0);
	CHECK_U64(fixture.diag.warning_count, 0);
	stop(&fixture);

	/* A common symbol larger than the definition is a warning, and the definition still wins. */
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, strong_object, "b.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, big_object, "c.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "x");
	check_definition(symbol, "b.o", 4, ZC_STB_GLOBAL);
	CHECK_U64(fixture.diag.error_count, 0);
	CHECK_U64(fixture.diag.warning_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "larger than its definition"));
	stop(&fixture);

	/* The same in the other order. */
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, big_object, "c.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, strong_object, "b.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "x");
	check_definition(symbol, "b.o", 4, ZC_STB_GLOBAL);
	CHECK_U64(fixture.diag.error_count, 0);
	CHECK_U64(fixture.diag.warning_count, 1);
	stop(&fixture);

	/* A common symbol between two strong definitions does not hide that they are a duplicate. */
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, strong_object, "b.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, common_object, "a.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, strong_object, "d.o");
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	stop(&fixture);
	free_object(common_object);
	free_object(strong_object);
	free_object(big_object);
}

/* Checks undefined weak zero. */
static void
test_undefined_weak_zero(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct zc_obj *other;
	struct lk_symbol *symbol;
	int status;

	/* An object that refers to w only weakly, and defines the entry. */
	object = new_object();
	add_definition(object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(object, "w", ZC_STB_WEAK);
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);

	/* The symbol is undefined with only weak references: it resolves to 0. */
	symbol = lk_symbol_lookup(&fixture.ctx, "w");
	CHECK(symbol != NULL);
	CHECK_U64(symbol->state, LK_SYM_UNDEFINED);
	CHECK_U64(symbol->referenced_strongly, 0);
	CHECK_U64(symbol->binding, ZC_STB_WEAK);
	CHECK_U64(lk_symbol_is_undefined_weak(symbol), 1);

	/* No error whether or not a relocation uses it, and its address stays 0. */
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, 0);
	symbol->live_references = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(symbol->address, 0);
	CHECK_U64(fixture.diag.error_count, 0);

	/* A strong reference from another file turns it into a name that must be defined. */
	other = new_object();
	add_reference(other, "w", ZC_STB_GLOBAL);
	status = load_memory(&fixture, other, "b.o");
	CHECK_I64(status, 0);
	CHECK_U64(symbol->referenced_strongly, 1);
	CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
	CHECK_U64(lk_symbol_is_undefined_weak(symbol), 0);
	stop(&fixture);
	free_object(object);
	free_object(other);
}

/* Checks undefined strong error. */
static void
test_undefined_strong_error(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct lk_symbol *symbol;
	char text[TEXT_MAX];
	int status;

	/* An object that calls g (a strong undefined reference). */
	object = new_object();
	add_definition(object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(object, "g", ZC_STB_GLOBAL);

	/* In an executable, with one relocation that uses it, the missing definition is an error that names the symbol and the file. */
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "g");
	CHECK_U64(symbol->state, LK_SYM_UNDEFINED);
	CHECK_U64(symbol->referenced_strongly, 1);
	CHECK_U64(lk_symbol_is_undefined_weak(symbol), 0);
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 0);
	symbol->live_references = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "undefined reference to `g'"));
	CHECK(contains(text, "a.o"));
	stop(&fixture);

	/* The same in a position-independent executable. */
	start(&fixture, LK_OUTPUT_PIE);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "g");
	symbol->live_references = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	stop(&fixture);

	/* In a shared object it is an import, with no error, and the symbol table must have it. */
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "g");
	symbol->live_references = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.diag.error_count, 0);
	CHECK_U64(symbol->needs & LK_NEED_DYNSYM, LK_NEED_DYNSYM);
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 1);
	stop(&fixture);
	free_object(object);
}

/* Checks undefined consumed ok. */
static void
test_undefined_consumed_ok(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct lk_symbol *symbol;
	int status;

	/* A strong reference to __tls_get_addr, as a general-dynamic sequence leaves it. */
	object = new_object();
	add_definition(object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(object, "__tls_get_addr", ZC_STB_GLOBAL);
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);

	/* No relocation that the scan kept uses it (the sequence was rewritten), so it is not an error. */
	symbol = lk_symbol_lookup(&fixture.ctx, "__tls_get_addr");
	CHECK_U64(symbol->referenced_strongly, 1);
	CHECK_U64(symbol->live_references, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.diag.error_count, 0);

	/* With a live reference it is an error. */
	symbol->live_references = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	stop(&fixture);
	free_object(object);
}

/* Checks hidden undefined error. */
static void
test_hidden_undefined_error(void)
{
	unsigned char image[TEXT_MAX];
	struct fixture fixture;
	struct zc_obj *object;
	struct lk_symbol *symbol;
	char text[TEXT_MAX];
	char path[64];
	size_t size;
	uint32_t index;
	int status;

	/* A hidden undefined symbol in a shared object cannot be left to the loader. */
	object = new_object();
	index = add_reference(object, "h", ZC_STB_GLOBAL);
	set_visibility(object, index, ZC_STV_HIDDEN);
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "h");
	symbol->live_references = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "hidden symbol `h' is not defined"));
	stop(&fixture);
	free_object(object);

	/* So is a protected one (it would bind inside the object). */
	object = new_object();
	index = add_reference(object, "p", ZC_STB_GLOBAL);
	set_visibility(object, index, ZC_STV_PROTECTED);
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "p");
	symbol->live_references = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, -1);
	stop(&fixture);
	free_object(object);

	/* An internal one is treated as hidden. */
	object = new_object();
	index = add_reference(object, "i", ZC_STB_GLOBAL);
	set_visibility(object, index, ZC_STV_INTERNAL);
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "i");
	CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);
	symbol->live_references = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, -1);
	stop(&fixture);
	free_object(object);

	/* A hidden reference nothing uses is no error. */
	object = new_object();
	index = add_reference(object, "h", ZC_STB_GLOBAL);
	set_visibility(object, index, ZC_STV_HIDDEN);
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, 0);
	stop(&fixture);
	free_object(object);

	/* A shared object's definition does not satisfy a hidden undefined reference. */
	size = make_shared_image(image, 1);
	temp_path(0, image, size, path);
	object = new_object();
	index = add_reference(object, "puts", ZC_STB_GLOBAL);
	set_visibility(object, index, ZC_STV_HIDDEN);
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = load_file(&fixture, path);
	CHECK_I64(status, 0);
	lk_symbols_settle_needed(&fixture.ctx);
	symbol = lk_symbol_lookup(&fixture.ctx, "puts");
	CHECK_U64(symbol->state, LK_SYM_UNDEFINED);
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 0);
	symbol->live_references = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, -1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "hidden symbol `puts' is not defined"));
	stop(&fixture);
	remove(path);
	free_object(object);
}

/* Checks visibility merge. */
static void
test_visibility_merge(void)
{
	struct fixture fixture;
	struct zc_obj *definition;
	struct zc_obj *hidden_reference;
	struct zc_obj *protected_reference;
	struct zc_obj *internal_reference;
	struct lk_symbol *symbol;
	uint32_t index;
	int status;

	/* A definition with default visibility, and references with hidden, protected and internal visibility. */
	definition = new_object();
	add_definition(definition, "v", ZC_STB_GLOBAL, 0);
	add_definition(definition, "u", ZC_STB_GLOBAL, 4);
	add_definition(definition, "t", ZC_STB_GLOBAL, 8);
	zc_obj_add_symbol(definition, "o", ZC_STB_GLOBAL, ZC_STT_OBJECT, 1, 12, 4);
	hidden_reference = new_object();
	index = add_reference(hidden_reference, "v", ZC_STB_GLOBAL);
	set_visibility(hidden_reference, index, ZC_STV_HIDDEN);
	protected_reference = new_object();
	index = add_reference(protected_reference, "u", ZC_STB_GLOBAL);
	set_visibility(protected_reference, index, ZC_STV_PROTECTED);
	internal_reference = new_object();
	index = add_reference(internal_reference, "t", ZC_STB_GLOBAL);
	set_visibility(internal_reference, index, ZC_STV_INTERNAL);

	/* The most constraining visibility of every mention is kept: hidden over default, protected over default, internal as hidden. */
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, definition, "a.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, hidden_reference, "b.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, protected_reference, "c.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, internal_reference, "d.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "v");
	CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);
	symbol = lk_symbol_lookup(&fixture.ctx, "u");
	CHECK_U64(symbol->visibility, ZC_STV_PROTECTED);
	symbol = lk_symbol_lookup(&fixture.ctx, "t");
	CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);

	/* In a shared object a hidden or protected definition binds locally; another module cannot replace it. */
	symbol = lk_symbol_lookup(&fixture.ctx, "v");
	CHECK_U64(lk_symbol_is_preemptible(&fixture.ctx, symbol), 0);
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 0);
	CHECK_U64(lk_symbol_is_local_definition(&fixture.ctx, symbol), 1);
	symbol = lk_symbol_lookup(&fixture.ctx, "u");
	CHECK_U64(lk_symbol_is_preemptible(&fixture.ctx, symbol), 0);
	CHECK_U64(lk_symbol_is_local_definition(&fixture.ctx, symbol), 1);
	stop(&fixture);

	/* The order of the mentions does not matter: the references first, the definition last. */
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, internal_reference, "d.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, hidden_reference, "b.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, protected_reference, "c.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, definition, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "v");
	CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);
	symbol = lk_symbol_lookup(&fixture.ctx, "u");
	CHECK_U64(symbol->visibility, ZC_STV_PROTECTED);
	symbol = lk_symbol_lookup(&fixture.ctx, "t");
	CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);
	stop(&fixture);

	/* A default definition in a shared object can be replaced at run time: it is preemptible and dynamic. */
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, definition, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "v");
	CHECK_U64(symbol->visibility, ZC_STV_DEFAULT);
	CHECK_U64(lk_symbol_is_preemptible(&fixture.ctx, symbol), 1);
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 1);
	CHECK_U64(lk_symbol_is_local_definition(&fixture.ctx, symbol), 0);
	CHECK_U64(lk_symbol_is_function(symbol), 1);

	/* -Bsymbolic-functions binds the functions, -Bsymbolic every symbol. */
	fixture.options.symbolic_functions = 1;
	CHECK_U64(lk_symbol_is_preemptible(&fixture.ctx, symbol), 0);
	CHECK_U64(lk_symbol_is_local_definition(&fixture.ctx, symbol), 1);
	symbol = lk_symbol_lookup(&fixture.ctx, "o");
	CHECK_U64(lk_symbol_is_function(symbol), 0);
	CHECK_U64(lk_symbol_is_preemptible(&fixture.ctx, symbol), 1);
	fixture.options.symbolic_functions = 0;
	fixture.options.symbolic = 1;
	CHECK_U64(lk_symbol_is_preemptible(&fixture.ctx, symbol), 0);
	stop(&fixture);

	/* An executable's own definitions are bound when it is linked, in a PIE and in a static executable. */
	start(&fixture, LK_OUTPUT_PIE);
	status = load_memory(&fixture, definition, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "v");
	CHECK_U64(lk_symbol_is_preemptible(&fixture.ctx, symbol), 0);
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 0);
	CHECK_U64(lk_symbol_is_local_definition(&fixture.ctx, symbol), 1);

	/* Its definitions are exported only on request (-E): by default none of them needs the dynamic symbol table. */
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(symbol->needs & LK_NEED_DYNSYM, 0);
	fixture.options.export_dynamic = 1;
	status = lk_symbols_check_undefined(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(symbol->needs & LK_NEED_DYNSYM, LK_NEED_DYNSYM);
	stop(&fixture);
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_memory(&fixture, definition, "a.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "v");
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 0);
	stop(&fixture);
	free_object(definition);
	free_object(hidden_reference);
	free_object(protected_reference);
	free_object(internal_reference);
}

/* Checks archive pull. */
static void
test_archive_pull(void)
{
	struct fixture fixture;
	struct zc_obj *main_object;
	struct zc_buf archive;
	struct lk_input inputs[2];
	struct lk_archive *loaded_archive;
	const struct lk_symbol *symbol;
	char path[64];
	int status;

	/* main.o refers to f; lib.a holds m1.o (defines g), m3.o (defines h, wanted by nobody) and m2.o (defines f, refers to g), in this order. */
	main_object = new_object();
	add_definition(main_object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(main_object, "f", ZC_STB_GLOBAL);
	zc_buf_init(&archive);
	archive_begin(&archive);
	archive_object(&archive, "m1.o/", "g", NULL);
	archive_object(&archive, "m3.o/", "h", NULL);
	archive_object(&archive, "m2.o/", "f", "g");
	temp_path(0, archive.data, archive.length, path);

	/* Reads main.o then lib.a, and loads the members that are needed. */
	start(&fixture, LK_OUTPUT_EXEC);
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = main_object;
	inputs[0].name = "main.o";
	inputs[1].path = path;
	status = lk_load_inputs(&fixture.ctx, inputs, 2);
	CHECK_I64(status, 0);
	status = lk_resolve_archives(&fixture.ctx);
	CHECK_I64(status, 0);

	/* m2.o is loaded for f, which refers to g, so m1.o comes in a second round: main.o, m2.o, m1.o after the synthetic file. */
	CHECK_U64(fixture.ctx.files.count, 4);
	CHECK_STR(file_at(&fixture, 1)->name, "main.o");
	CHECK(ends_with(file_at(&fixture, 2)->name, "(m2.o)"));
	CHECK(ends_with(file_at(&fixture, 3)->name, "(m1.o)"));
	CHECK_U64(file_at(&fixture, 2)->owned, 1);
	CHECK_U64(file_at(&fixture, 1)->owned, 0);
	CHECK_U64(file_at(&fixture, 0)->order, 0);
	CHECK_U64(file_at(&fixture, 1)->order, 1);
	CHECK_U64(file_at(&fixture, 2)->order, 2);
	CHECK_U64(file_at(&fixture, 3)->order, 3);
	symbol = lk_symbol_lookup(&fixture.ctx, "f");
	CHECK_U64(symbol->state, LK_SYM_DEFINED);
	CHECK(symbol->file == file_at(&fixture, 2));
	symbol = lk_symbol_lookup(&fixture.ctx, "g");
	CHECK_U64(symbol->state, LK_SYM_DEFINED);
	CHECK(symbol->file == file_at(&fixture, 3));

	/* m3.o defines nothing that is needed: it stays unloaded, with its object still held by the archive. */
	CHECK(lk_symbol_lookup(&fixture.ctx, "h") == NULL);
	CHECK_U64(fixture.ctx.archives.count, 1);
	loaded_archive = archive_at(&fixture, 0);
	CHECK_U64(loaded_archive->member_count, 3);
	CHECK_U64(loaded_archive->members[0].loaded, 1);
	CHECK(loaded_archive->members[0].object == NULL);
	CHECK_U64(loaded_archive->members[1].loaded, 0);
	CHECK(loaded_archive->members[1].object != NULL);
	CHECK(ends_with(loaded_archive->members[1].name, "(m3.o)"));
	CHECK_U64(loaded_archive->members[2].loaded, 1);
	CHECK_U64(fixture.diag.error_count, 0);

	/* Nothing is left undefined, so a second pass loads nothing. */
	status = lk_resolve_archives(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.files.count, 4);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	stop(&fixture);
	free_object(main_object);
	zc_buf_free(&archive);
	temp_release();
}

/* Checks archive group loop. */
static void
test_archive_group_loop(void)
{
	struct fixture fixture;
	struct zc_obj *main_object;
	struct zc_buf first_archive;
	struct zc_buf second_archive;
	struct lk_input inputs[6];
	const struct lk_symbol *symbol;
	char first_path[64];
	char second_path[64];
	int round;
	int status;

	/* main.o refers to a1.  a.a holds A1 (defines a1, refers to b1) and A2 (defines a2); b.a holds B1 (defines b1, refers to a2). */
	main_object = new_object();
	add_definition(main_object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(main_object, "a1", ZC_STB_GLOBAL);
	zc_buf_init(&first_archive);
	archive_begin(&first_archive);
	archive_object(&first_archive, "A1.o/", "a1", "b1");
	archive_object(&first_archive, "A2.o/", "a2", NULL);
	zc_buf_init(&second_archive);
	archive_begin(&second_archive);
	archive_object(&second_archive, "B1.o/", "b1", "a2");
	temp_path(0, first_archive.data, first_archive.length, first_path);
	temp_path(1, second_archive.data, second_archive.length, second_path);

	/* A single left-to-right pass would leave a2 undefined (A2 comes before B1 asks for it); the repeated pass finds it, whichever archive is named first. */
	for (round = 0; round < 2; round++) {
		start(&fixture, LK_OUTPUT_EXEC);
		memset(inputs, 0, sizeof(inputs));
		inputs[0].object = main_object;
		inputs[0].name = "main.o";

		/* The archives, in the order of this round, between group markers, which change nothing. */
		inputs[1].group_start = 1;
		if (round == 0) {
			inputs[2].path = first_path;
			inputs[3].path = second_path;
		} else {
			inputs[2].path = second_path;
			inputs[3].path = first_path;
		}
		inputs[4].group_end = 1;
		status = lk_load_inputs(&fixture.ctx, inputs, 5);
		CHECK_I64(status, 0);
		CHECK_U64(fixture.ctx.archives.count, 2);
		status = lk_resolve_archives(&fixture.ctx);
		CHECK_I64(status, 0);

		/* Everything is defined: A1 first, then B1 (asked for by A1), then A2 (asked for by B1). */
		CHECK_U64(fixture.ctx.files.count, 5);
		CHECK_STR(file_at(&fixture, 1)->name, "main.o");
		CHECK(ends_with(file_at(&fixture, 2)->name, "(A1.o)"));
		CHECK(ends_with(file_at(&fixture, 3)->name, "(B1.o)"));
		symbol = lk_symbol_lookup(&fixture.ctx, "a2");
		CHECK_U64(symbol->state, LK_SYM_DEFINED);
		CHECK(ends_with(symbol->file->name, "(A2.o)"));
		CHECK_U64(fixture.diag.error_count, 0);
		stop(&fixture);
	}
	free_object(main_object);
	zc_buf_free(&first_archive);
	zc_buf_free(&second_archive);
	temp_release();
}

/* Checks that one archive is searched until it gives nothing more before the next one is. */
static void
test_archive_searched_to_end(void)
{
	struct fixture fixture;
	struct zc_obj *main_object;
	struct zc_buf first_archive;
	struct zc_buf second_archive;
	struct lk_input inputs[3];
	struct lk_archive *later_archive;
	const struct lk_symbol *symbol;
	char first_path[64];
	char second_path[64];
	int status;

	/* main.o refers to a.  p.a holds P0 (defines f) before P1 (defines a, refers to f); q.a holds Q (defines f). */
	main_object = new_object();
	add_definition(main_object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(main_object, "a", ZC_STB_GLOBAL);
	zc_buf_init(&first_archive);
	archive_begin(&first_archive);
	archive_object(&first_archive, "P0.o/", "f", NULL);
	archive_object(&first_archive, "P1.o/", "a", "f");
	zc_buf_init(&second_archive);
	archive_begin(&second_archive);
	archive_object(&second_archive, "Q.o/", "f", NULL);
	temp_path(0, first_archive.data, first_archive.length, first_path);
	temp_path(1, second_archive.data, second_archive.length, second_path);

	/* Loads main.o and the two archives, in that order. */
	start(&fixture, LK_OUTPUT_EXEC);
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = main_object;
	inputs[0].name = "main.o";
	inputs[1].path = first_path;
	inputs[2].path = second_path;
	status = lk_load_inputs(&fixture.ctx, inputs, 3);
	CHECK_I64(status, 0);
	status = lk_resolve_archives(&fixture.ctx);
	CHECK_I64(status, 0);

	/* P1 is loaded for a, then P0 of the same archive for f, although it stands before P1; q.a is not needed. */
	CHECK_U64(fixture.ctx.files.count, 4);
	CHECK_STR(file_at(&fixture, 1)->name, "main.o");
	CHECK(ends_with(file_at(&fixture, 2)->name, "(P1.o)"));
	CHECK(ends_with(file_at(&fixture, 3)->name, "(P0.o)"));
	symbol = lk_symbol_lookup(&fixture.ctx, "f");
	CHECK_U64(symbol->state, LK_SYM_DEFINED);
	CHECK(ends_with(symbol->file->name, "(P0.o)"));
	later_archive = archive_at(&fixture, 1);
	CHECK_U64(later_archive->members[0].loaded, 0);
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);
	free_object(main_object);
	zc_buf_free(&first_archive);
	zc_buf_free(&second_archive);
	temp_release();
}

/* Checks archive weak no pull. */
static void
test_archive_weak_no_pull(void)
{
	struct fixture fixture;
	struct zc_obj *main_object;
	struct zc_buf archive;
	struct lk_input inputs[2];
	struct lk_archive *loaded_archive;
	const struct lk_symbol *symbol;
	char path[64];
	int status;

	/* main.o defines d, refers to s strongly and to w weakly.  lib.a holds a member for each of w, s and d. */
	main_object = new_object();
	add_definition(main_object, "_start", ZC_STB_GLOBAL, 0);
	add_definition(main_object, "d", ZC_STB_GLOBAL, 4);
	add_reference(main_object, "s", ZC_STB_GLOBAL);
	add_reference(main_object, "w", ZC_STB_WEAK);
	zc_buf_init(&archive);
	archive_begin(&archive);
	archive_object(&archive, "mw.o/", "w", NULL);
	archive_object(&archive, "ms.o/", "s", NULL);
	archive_object(&archive, "md.o/", "d", NULL);
	temp_path(0, archive.data, archive.length, path);

	/* Loads. */
	start(&fixture, LK_OUTPUT_EXEC);
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = main_object;
	inputs[0].name = "main.o";
	inputs[1].path = path;
	status = lk_load_inputs(&fixture.ctx, inputs, 2);
	CHECK_I64(status, 0);
	status = lk_resolve_archives(&fixture.ctx);
	CHECK_I64(status, 0);

	/* Only the member for the strong reference is loaded: a weak reference does not pull, and a name main.o defines already does not either (no duplicate). */
	loaded_archive = archive_at(&fixture, 0);
	CHECK_U64(loaded_archive->members[0].loaded, 0);
	CHECK_U64(loaded_archive->members[1].loaded, 1);
	CHECK_U64(loaded_archive->members[2].loaded, 0);
	CHECK_U64(fixture.ctx.files.count, 3);
	CHECK_U64(fixture.diag.error_count, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "w");
	CHECK_U64(symbol->state, LK_SYM_UNDEFINED);
	CHECK_U64(lk_symbol_is_undefined_weak(symbol), 1);
	symbol = lk_symbol_lookup(&fixture.ctx, "s");
	CHECK_U64(symbol->state, LK_SYM_DEFINED);
	symbol = lk_symbol_lookup(&fixture.ctx, "d");
	CHECK_STR(symbol->file->name, "main.o");
	stop(&fixture);
	free_object(main_object);
	zc_buf_free(&archive);
	temp_release();
}

/* The names of the command line, and the entry symbol, take members of archives; a relocatable output takes the default entry's only when it was named. */
static void
test_archive_option_names(void)
{
	static const struct {
		enum lk_output_kind kind;
		int entry_given;
		int start_loaded;	/* whether the member that defines _start is taken */
	} cases[] = {
		{ LK_OUTPUT_EXEC, 0, 1 },
		{ LK_OUTPUT_RELOCATABLE, 0, 0 },
		{ LK_OUTPUT_RELOCATABLE, 1, 1 },
		{ LK_OUTPUT_SHARED, 0, 0 }
	};
	struct fixture fixture;
	struct zc_obj *main_object;
	struct zc_buf archive;
	struct lk_input inputs[2];
	struct lk_archive *loaded_archive;
	const struct lk_symbol *symbol;
	const char **slot;
	char path[64];
	size_t index;
	int status;

	/* lib.a: a member for u, one for _start and one that nothing asks for. */
	zc_buf_init(&archive);
	archive_begin(&archive);
	archive_object(&archive, "mu.o/", "u", NULL);
	archive_object(&archive, "ms.o/", "_start", NULL);
	archive_object(&archive, "mn.o/", "n", NULL);
	temp_path(0, archive.data, archive.length, path);
	main_object = new_object();
	add_definition(main_object, "x", ZC_STB_GLOBAL, 0);

	/* Each kind of output, with the -u name u. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		start(&fixture, cases[index].kind);
		fixture.options.entry_given = cases[index].entry_given;
		zc_vec_init(&fixture.options.undefined_names, sizeof(const char *));
		slot = zc_vec_push(&fixture.options.undefined_names);
		*slot = "u";
		memset(inputs, 0, sizeof(inputs));
		inputs[0].object = main_object;
		inputs[0].name = "main.o";
		inputs[1].path = path;
		status = lk_load_inputs(&fixture.ctx, inputs, 2);
		CHECK_I64(status, 0);
		status = lk_resolve_archives(&fixture.ctx);
		CHECK_I64(status, 0);

		/* The member for u is taken, the one for _start as the case says, the last one never. */
		loaded_archive = archive_at(&fixture, 0);
		CHECK_U64(loaded_archive->members[0].loaded, 1);
		CHECK_U64(loaded_archive->members[1].loaded, cases[index].start_loaded);
		CHECK_U64(loaded_archive->members[2].loaded, 0);
		symbol = lk_symbol_lookup(&fixture.ctx, "u");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->state, LK_SYM_DEFINED);
		CHECK_U64(fixture.diag.error_count, 0);
		zc_vec_free(&fixture.options.undefined_names);
		stop(&fixture);
	}
	free_object(main_object);
	zc_buf_free(&archive);
	temp_release();
}

/* Checks archive first member wins. */
static void
test_archive_first_member_wins(void)
{
	struct fixture fixture;
	struct zc_obj *main_object;
	struct zc_obj *second_main;
	struct zc_buf archive;
	struct zc_buf image;
	struct lk_input inputs[2];
	struct lk_archive *loaded_archive;
	const struct lk_symbol *symbol;
	char text[TEXT_MAX];
	char path[64];
	int status;

	/* lib.a: m1.o defines d, m2.o defines d and e. */
	zc_buf_init(&archive);
	archive_begin(&archive);
	archive_object(&archive, "m1.o/", "d", NULL);
	zc_buf_init(&image);
	member_image(&image, "d", "e", "undefined_in_m2");
	archive_member(&archive, "m2.o/", image.data, image.length);
	temp_path(0, archive.data, archive.length, path);

	/* main.o refers to d. */
	main_object = new_object();
	add_definition(main_object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(main_object, "d", ZC_STB_GLOBAL);
	start(&fixture, LK_OUTPUT_EXEC);
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = main_object;
	inputs[0].name = "main.o";
	inputs[1].path = path;
	status = lk_load_inputs(&fixture.ctx, inputs, 2);
	CHECK_I64(status, 0);

	/* The index names the first member for d and the only one for e. */
	loaded_archive = archive_at(&fixture, 0);
	CHECK(zc_hash_get(&loaded_archive->index, "d", 1) == (void *)(size_t)1);
	CHECK(zc_hash_get(&loaded_archive->index, "e", 1) == (void *)(size_t)2);
	CHECK_U64(zc_hash_count(&loaded_archive->index), 2);
	CHECK(zc_hash_get(&loaded_archive->index, "undefined_in_m2", 15) == NULL);
	CHECK(zc_hash_get(&loaded_archive->index, "private_fn", 10) == NULL);

	/* d loads m1.o only, with no duplicate error from m2.o. */
	status = lk_resolve_archives(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.files.count, 3);
	symbol = lk_symbol_lookup(&fixture.ctx, "d");
	CHECK(ends_with(symbol->file->name, "(m1.o)"));
	CHECK_U64(loaded_archive->members[0].loaded, 1);
	CHECK_U64(loaded_archive->members[1].loaded, 0);
	CHECK_U64(fixture.diag.error_count, 0);

	/* A later reference to e loads m2.o, which defines d a second time: that is a real duplicate and is reported. */
	second_main = new_object();
	add_reference(second_main, "e", ZC_STB_GLOBAL);
	status = load_memory(&fixture, second_main, "other.o");
	CHECK_I64(status, 0);
	status = lk_resolve_archives(&fixture.ctx);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "multiple definition of `d'"));
	stop(&fixture);
	free_object(main_object);
	free_object(second_main);
	zc_buf_free(&image);
	zc_buf_free(&archive);
	temp_release();
}

/* Checks comdat dedupe. */
static void
test_comdat_dedupe(void)
{
	struct fixture fixture;
	struct zc_obj *first;
	struct zc_obj *second;
	struct zc_obj *third;
	struct zc_obj *damaged;
	struct zc_obj_section *group;
	const struct lk_symbol *symbol;
	int status;

	/* Two objects bring the same COMDAT group (signature f); the second also has an ordinary function bx; a third has another signature g. */
	first = comdat_object("f", NULL);
	second = comdat_object("f", "bx");
	third = comdat_object("g", NULL);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, first, "a.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, second, "b.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, third, "c.o");
	CHECK_I64(status, 0);

	/* The first group is kept and the second dropped, with no duplicate error; the ordinary section of b.o and the other signature stay. */
	CHECK_U64(fixture.diag.error_count, 0);
	CHECK_U64(file_at(&fixture, 1)->sections[1].discarded, 0);
	CHECK_U64(file_at(&fixture, 2)->sections[1].discarded, 1);
	CHECK_U64(file_at(&fixture, 2)->sections[2].discarded, 1);
	CHECK_U64(file_at(&fixture, 2)->sections[3].discarded, 0);
	CHECK_U64(file_at(&fixture, 3)->sections[1].discarded, 0);

	/* f is the first file's definition, in its group member; both files' tables name the one record. */
	symbol = lk_symbol_lookup(&fixture.ctx, "f");
	check_definition(symbol, "a.o", 0, ZC_STB_GLOBAL);
	CHECK_U64(symbol->section->index, 1);
	CHECK(symbol == file_at(&fixture, 2)->symbols[1]);

	/* The dropped copy is not a use of the name: it adds no reference that must be satisfied. */
	CHECK_U64(symbol->referenced_strongly, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "bx");
	check_definition(symbol, "b.o", 0, ZC_STB_GLOBAL);
	symbol = lk_symbol_lookup(&fixture.ctx, "g");
	check_definition(symbol, "c.o", 0, ZC_STB_GLOBAL);
	stop(&fixture);
	free_object(first);
	free_object(second);
	free_object(third);

	/* A group that is not COMDAT (flags 0) is kept in every file even with the same signature name; the second signature here is weak, so there is no duplicate. */
	first = comdat_object("f", NULL);
	group = zc_obj_section_at(first, 2);
	zc_buf_patch_le(&group->data, 0, 0, 4);
	second = comdat_object("f", NULL);
	group = zc_obj_section_at(second, 2);
	zc_buf_patch_le(&group->data, 0, 0, 4);
	zc_obj_symbol_at(second, 1)->binding = ZC_STB_WEAK;
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, first, "a.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, second, "b.o");
	CHECK_I64(status, 0);
	CHECK_U64(file_at(&fixture, 1)->sections[1].discarded, 0);
	CHECK_U64(file_at(&fixture, 2)->sections[1].discarded, 0);
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);
	free_object(first);
	free_object(second);

	/* A group with no flags word, and one whose signature symbol does not exist, are errors, not crashes. */
	damaged = comdat_object("f", NULL);
	group = zc_obj_section_at(damaged, 2);
	group->data.length = 2;
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_memory(&fixture, damaged, "d.o");
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	stop(&fixture);
	free_object(damaged);
	damaged = comdat_object("f", NULL);
	group = zc_obj_section_at(damaged, 2);
	group->info = 99;
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_memory(&fixture, damaged, "d.o");
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	stop(&fixture);
	free_object(damaged);
}

/* Makes an object with a COMDAT group signed by the section symbol of its member, which has the name section; function is the function in it. */
static struct zc_obj *
section_signed_object(
	const char *section,
	const char *function)
{
	struct zc_obj *object;
	uint32_t symbol;

	/* The group of the other tests, with the member's name changed and a section symbol, which has no name of its own, as the signature. */
	object = comdat_object(function, NULL);
	zc_obj_section_at(object, 1)->name = section;
	symbol = zc_obj_add_symbol(object, "", ZC_STB_LOCAL, ZC_STT_SECTION, 1, 0, 0);
	zc_obj_section_at(object, 2)->info = symbol;

	/* The object. */
	return object;
}

/* Checks that a group signed by a section symbol is known by the name of the section. */
static void
test_comdat_section_signature(void)
{
	static const struct {
		const char *signature;	/* the member's section, whose symbol signs the group */
		const char *function;
		unsigned dropped;
	} cases[] = {
		{ ".text.f", "f", 0 },
		{ ".text.g", "g", 0 },
		{ ".text.f", "f", 1 },
		{ ".text.g", "g", 1 }
	};
	struct zc_obj *objects[5];
	struct fixture fixture;
	size_t index;
	int status;

	/* Two groups of different sections are two groups; the same two again are copies. */
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	for (index = 0; index < 4; index++) {
		objects[index] = section_signed_object(cases[index].signature, cases[index].function);
		status = load_memory(&fixture, objects[index], "a.o");
		CHECK_I64(status, 0);
		CHECK_U64(file_at(&fixture, (unsigned)index + 1U)->sections[1].discarded, cases[index].dropped);
		CHECK_U64(file_at(&fixture, (unsigned)index + 1U)->sections[2].discarded, cases[index].dropped);
	}

	/* A symbol that has the section's name signs the same group. */
	objects[4] = comdat_object(".text.f", NULL);
	status = load_memory(&fixture, objects[4], "b.o");
	CHECK_I64(status, 0);
	CHECK_U64(file_at(&fixture, 5)->sections[1].discarded, 1);

	/* Both functions have their definition. */
	CHECK_U64(fixture.diag.error_count, 0);
	check_definition(lk_symbol_lookup(&fixture.ctx, "f"), "a.o", 0, ZC_STB_GLOBAL);
	check_definition(lk_symbol_lookup(&fixture.ctx, "g"), "a.o", 0, ZC_STB_GLOBAL);
	stop(&fixture);
	for (index = 0; index < 5; index++)
		free_object(objects[index]);
}

/* Checks archive gnu long names. */
static void
test_archive_gnu_long_names(void)
{
	struct fixture fixture;
	struct zc_obj *main_object;
	struct zc_buf archive;
	struct zc_buf names;
	struct zc_buf image_f;
	struct zc_buf image_g;
	struct zc_buf image_h;
	struct zc_arena arena;
	struct zc_vec members;
	struct zc_diag diag;
	struct lk_input inputs[2];
	const struct lk_ar_member *member;
	const struct lk_symbol *symbol;
	char second_field[20];
	char path[64];
	size_t second_offset;
	int status;

	/* The table of long names: two names, each ended by "/" and a newline; the second starts after the first. */
	zc_buf_init(&names);
	zc_buf_puts(&names, "very_long_member_name.o/\n");
	second_offset = names.length;
	zc_buf_puts(&names, "second_long_name.o/\n");
	sprintf(second_field, "/%lu", (unsigned long)second_offset);

	/* The archive: the symbol table "/" (skipped), the table "//", the member "/0", the member "/<offset>", a "/SYM64/" table (skipped) and a member with a short name. */
	zc_buf_init(&image_f);
	member_image(&image_f, "f", NULL, NULL);
	zc_buf_init(&image_g);
	member_image(&image_g, "g", NULL, NULL);
	zc_buf_init(&image_h);
	member_image(&image_h, "h", NULL, NULL);
	zc_buf_init(&archive);
	archive_begin(&archive);
	archive_member(&archive, "/", "ABCDEFGH", 8);
	archive_member(&archive, "//", names.data, names.length);
	archive_member(&archive, "/0", image_f.data, image_f.length);
	archive_member(&archive, second_field, image_g.data, image_g.length);
	archive_member(&archive, "/SYM64/", "12345678", 8);
	archive_member(&archive, "plain.o/", image_h.data, image_h.length);

	/* The reader skips the two tables and the 64-bit table, resolves the long names, and gives each member's bytes inside the archive. */
	zc_diag_init(&diag, "ld", stderr);
	zc_arena_init(&arena, 0);
	zc_vec_init(&members, sizeof(struct lk_ar_member));
	status = lk_ar_read(archive.data, archive.length, "gnu.a", &arena, &members, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(members.count, 3);
	member = zc_vec_at(&members, 0);
	CHECK_STR(member->name, "very_long_member_name.o");
	CHECK_U64(member->size, image_f.length);
	CHECK_MEM(member->data, image_f.data, image_f.length);
	CHECK(member->data >= archive.data && member->data + member->size <= archive.data + archive.length);
	member = zc_vec_at(&members, 1);
	CHECK_STR(member->name, "second_long_name.o");
	CHECK_U64(member->size, image_g.length);
	CHECK_MEM(member->data, image_g.data, image_g.length);
	member = zc_vec_at(&members, 2);
	CHECK_STR(member->name, "plain.o");
	CHECK_U64(member->size, image_h.length);
	zc_vec_free(&members);
	zc_arena_free(&arena);

	/* Loaded for a link, the member named "/0" is read as an object and its definition satisfies the reference. */
	main_object = new_object();
	add_definition(main_object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(main_object, "f", ZC_STB_GLOBAL);
	add_reference(main_object, "g", ZC_STB_GLOBAL);
	temp_path(0, archive.data, archive.length, path);
	start(&fixture, LK_OUTPUT_EXEC);
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = main_object;
	inputs[0].name = "main.o";
	inputs[1].path = path;
	status = lk_load_inputs(&fixture.ctx, inputs, 2);
	CHECK_I64(status, 0);
	status = lk_resolve_archives(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.files.count, 4);
	symbol = lk_symbol_lookup(&fixture.ctx, "f");
	CHECK_U64(symbol->state, LK_SYM_DEFINED);
	CHECK(ends_with(symbol->file->name, "(very_long_member_name.o)"));
	symbol = lk_symbol_lookup(&fixture.ctx, "g");
	CHECK_U64(symbol->state, LK_SYM_DEFINED);
	CHECK(ends_with(symbol->file->name, "(second_long_name.o)"));
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);
	free_object(main_object);
	zc_buf_free(&archive);
	zc_buf_free(&names);
	zc_buf_free(&image_f);
	zc_buf_free(&image_g);
	zc_buf_free(&image_h);
	temp_release();
}

/* Checks archive bsd long names. */
static void
test_archive_bsd_long_names(void)
{
	struct fixture fixture;
	struct zc_obj *main_object;
	struct zc_buf archive;
	struct zc_buf image;
	struct zc_buf stored;
	struct zc_arena arena;
	struct zc_vec members;
	struct zc_diag diag;
	struct lk_input inputs[2];
	const struct lk_ar_member *member;
	const struct lk_symbol *symbol;
	char path[64];
	size_t first_size;
	size_t second_size;
	int status;

	/* The archive of the tree's own ar: the BSD symbol tables in both of their names (skipped), a member whose 20-byte name is the first bytes of its data ("#1/20"), one whose name is padded with NULs ("#1/12"), and a short name. */
	zc_buf_init(&archive);
	archive_begin(&archive);
	archive_member(&archive, "__.SYMDEF", "01234567", 8);
	archive_member(&archive, "__.SYMDEF SORTED", "89abcdef", 8);
	archive_member(&archive, "#1/20", "__.SYMDEF SORTED\0\0\0\0", 20);
	zc_buf_init(&image);
	member_image(&image, "f", NULL, NULL);
	zc_buf_init(&stored);
	zc_buf_append(&stored, "a_long_member_name.o", 20);
	zc_buf_append(&stored, image.data, image.length);
	first_size = image.length;
	archive_member(&archive, "#1/20", stored.data, stored.length);
	zc_buf_reset(&stored);
	zc_buf_reset(&image);
	member_image(&image, "g", NULL, NULL);
	zc_buf_append(&stored, "padded.o\0\0\0\0", 12);
	zc_buf_append(&stored, image.data, image.length);
	second_size = image.length;
	archive_member(&archive, "#1/12", stored.data, stored.length);
	zc_buf_reset(&stored);
	zc_buf_reset(&image);
	member_image(&image, "h", NULL, NULL);
	archive_member(&archive, "plain.o/", image.data, image.length);

	/* The reader skips the two BSD tables, takes the name from the front of the data, and leaves the object bytes. */
	zc_diag_init(&diag, "ld", stderr);
	zc_arena_init(&arena, 0);
	zc_vec_init(&members, sizeof(struct lk_ar_member));
	status = lk_ar_read(archive.data, archive.length, "bsd.a", &arena, &members, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(members.count, 3);
	member = zc_vec_at(&members, 0);
	CHECK_STR(member->name, "a_long_member_name.o");
	CHECK_U64(member->size, first_size);
	CHECK_U64(member->data[0], 0x7f);
	CHECK_U64(member->data[1], 'E');
	member = zc_vec_at(&members, 1);
	CHECK_STR(member->name, "padded.o");
	CHECK_U64(member->size, second_size);
	CHECK_U64(member->data[1], 'E');
	member = zc_vec_at(&members, 2);
	CHECK_STR(member->name, "plain.o");
	zc_vec_free(&members);
	zc_arena_free(&arena);

	/* Loaded for a link, each member is read as an object and satisfies its reference. */
	main_object = new_object();
	add_definition(main_object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(main_object, "f", ZC_STB_GLOBAL);
	add_reference(main_object, "g", ZC_STB_GLOBAL);
	add_reference(main_object, "h", ZC_STB_GLOBAL);
	temp_path(0, archive.data, archive.length, path);
	start(&fixture, LK_OUTPUT_EXEC);
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = main_object;
	inputs[0].name = "main.o";
	inputs[1].path = path;
	status = lk_load_inputs(&fixture.ctx, inputs, 2);
	CHECK_I64(status, 0);
	status = lk_resolve_archives(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.files.count, 5);
	symbol = lk_symbol_lookup(&fixture.ctx, "f");
	CHECK(ends_with(symbol->file->name, "(a_long_member_name.o)"));
	symbol = lk_symbol_lookup(&fixture.ctx, "g");
	CHECK(ends_with(symbol->file->name, "(padded.o)"));
	symbol = lk_symbol_lookup(&fixture.ctx, "h");
	CHECK(ends_with(symbol->file->name, "(plain.o)"));
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);
	free_object(main_object);
	zc_buf_free(&archive);
	zc_buf_free(&image);
	zc_buf_free(&stored);
	temp_release();
}

/* Checks shared satisfies. */
static void
test_shared_satisfies(void)
{
	unsigned char image[TEXT_MAX];
	struct fixture fixture;
	struct zc_obj *main_object;
	struct zc_obj *weak_object;
	struct lk_symbol *symbol;
	char path[64];
	char other_path[64];
	size_t size;
	size_t files_before;
	int status;
	int round;

	/* main.o defines the entry and refers to puts; the shared object defines puts, stdout, a hidden function and a weak one, and has abort undefined. */
	size = make_shared_image(image, 1);
	temp_path(0, image, size, path);
	main_object = new_object();
	add_definition(main_object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(main_object, "puts", ZC_STB_GLOBAL);

	/* In either order the reference is satisfied by the shared object. */
	for (round = 0; round < 2; round++) {
		start(&fixture, LK_OUTPUT_PIE);
		if (round == 0) {
			status = load_memory(&fixture, main_object, "main.o");
			CHECK_I64(status, 0);
			status = load_file(&fixture, path);
			CHECK_I64(status, 0);
		} else {
			status = load_file(&fixture, path);
			CHECK_I64(status, 0);
			status = load_memory(&fixture, main_object, "main.o");
			CHECK_I64(status, 0);
		}

		/* puts is defined by the shared object: state SHARED, its type, size and value. */
		symbol = lk_symbol_lookup(&fixture.ctx, "puts");
		CHECK(symbol != NULL);
		CHECK_U64(symbol->state, LK_SYM_SHARED);
		CHECK_U64(symbol->file->kind, LK_FILE_SHARED);
		CHECK_STR(symbol->file->soname, "libc.so");
		CHECK_U64(symbol->type, ZC_STT_FUNC);
		CHECK_U64(symbol->size, 8);
		CHECK_U64(symbol->value, 0x1000);
		CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
		CHECK_U64(symbol->referenced_strongly, 1);
		CHECK_U64(symbol->referenced_by_shared, 1);
		CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 1);
		CHECK_U64(lk_symbol_is_local_definition(&fixture.ctx, symbol), 0);

		/* The other visible names: stdout is an object, abort is mentioned but undefined, the weak one keeps its binding; the hidden one is not visible at all. */
		symbol = lk_symbol_lookup(&fixture.ctx, "stdout");
		CHECK_U64(symbol->state, LK_SYM_SHARED);
		CHECK_U64(symbol->type, ZC_STT_OBJECT);
		symbol = lk_symbol_lookup(&fixture.ctx, "abort");
		CHECK_U64(symbol->state, LK_SYM_UNDEFINED);
		CHECK_U64(symbol->referenced_by_shared, 1);
		CHECK_U64(symbol->referenced_strongly, 0);
		CHECK_U64(symbol->wanted_by_shared, 1);
		symbol = lk_symbol_lookup(&fixture.ctx, "wk");
		CHECK_U64(symbol->state, LK_SYM_SHARED);
		CHECK_U64(symbol->binding, ZC_STB_WEAK);
		CHECK(lk_symbol_lookup(&fixture.ctx, "hid") == NULL);
		CHECK_U64(fixture.diag.error_count, 0);

		/* Nothing is undefined that the output needs; the imports the output uses must be in the dynamic symbol table. */
		symbol = lk_symbol_lookup(&fixture.ctx, "puts");
		symbol->live_references = 1;
		status = lk_symbols_check_undefined(&fixture.ctx);
		CHECK_I64(status, 0);
		CHECK_U64(symbol->needs & LK_NEED_DYNSYM, LK_NEED_DYNSYM);
		symbol = lk_symbol_lookup(&fixture.ctx, "stdout");
		CHECK_U64(symbol->needs & LK_NEED_DYNSYM, 0);
		stop(&fixture);
	}

	/* A second shared object with the same soname is the same library: dropped, with no error. */
	size = make_shared_image(image, 1);
	temp_path(1, image, size, other_path);
	start(&fixture, LK_OUTPUT_PIE);
	status = load_file(&fixture, path);
	CHECK_I64(status, 0);
	files_before = fixture.ctx.files.count;
	status = load_file(&fixture, other_path);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.files.count, files_before);
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);

	/* A shared object cannot go into a static executable. */
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	CHECK_U64(fixture.ctx.files.count, 1);
	stop(&fixture);

	/* An undefined weak reference is resolved to 0 in a PIE, and left to the loader in a shared object. */
	weak_object = new_object();
	add_reference(weak_object, "optional", ZC_STB_WEAK);
	start(&fixture, LK_OUTPUT_PIE);
	status = load_memory(&fixture, weak_object, "w.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "optional");
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 0);
	stop(&fixture);
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_memory(&fixture, weak_object, "w.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "optional");
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 1);
	stop(&fixture);
	free_object(weak_object);
	free_object(main_object);
	temp_release();
}

/* Checks read shared. */
static void
test_read_shared(void)
{
	unsigned char image[TEXT_MAX];
	struct fixture fixture;
	const struct lk_file *file;
	char path[64];
	size_t size;
	int status;

	/* A shared object with a name: the file keeps its dynamic symbols and its soname, and has no sections of its own. */
	size = make_shared_image(image, 1);
	temp_path(0, image, size, path);
	start(&fixture, LK_OUTPUT_PIE);
	status = load_file(&fixture, path);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.files.count, 2);
	file = file_at(&fixture, 1);
	CHECK_U64(file->kind, LK_FILE_SHARED);
	CHECK_U64(file->owned, 1);
	CHECK_STR(file->name, path);
	CHECK_STR(file->soname, "libc.so");
	CHECK_U64(file->object->elf_type, ZC_ET_DYN);
	CHECK_U64(file->object->symbols.count, 6);
	CHECK(file->sections == NULL);
	CHECK(file->symbols[0] == NULL);

	/* The table of symbols: puts, stdout and abort are visible, the hidden function is skipped (its slot stays empty), the weak one is visible. */
	CHECK(file->symbols[1] != NULL);
	CHECK_STR(file->symbols[1]->name, "puts");
	CHECK(file->symbols[2] != NULL);
	CHECK(file->symbols[3] != NULL);
	CHECK(file->symbols[4] == NULL);
	CHECK(file->symbols[5] != NULL);
	stop(&fixture);

	/* Without a name in its dynamic section the shared object is known by its file name. */
	size = make_shared_image(image, 0);
	temp_path(1, image, size, path);
	start(&fixture, LK_OUTPUT_SHARED);
	status = load_file(&fixture, path);
	CHECK_I64(status, 0);
	file = file_at(&fixture, 1);
	CHECK_STR(file->soname, zc_path_basename(path));
	stop(&fixture);

	/* A shared object cut short is an error, and the link still frees what it has. */
	size = make_shared_image(image, 1);
	temp_path(2, image, size - 100U, path);
	start(&fixture, LK_OUTPUT_PIE);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK(fixture.diag.error_count >= 1);
	CHECK_U64(fixture.ctx.files.count, 1);
	stop(&fixture);
	temp_release();
}

/* Checks object beats shared. */
static void
test_object_beats_shared(void)
{
	unsigned char image[TEXT_MAX];
	struct fixture fixture;
	struct zc_obj *strong_object;
	struct zc_obj *weak_object;
	struct zc_obj *common_object;
	struct lk_symbol *symbol;
	char path[64];
	size_t size;
	int status;
	int round;

	/* The shared object defines puts; an object defines it too. */
	size = make_shared_image(image, 1);
	temp_path(0, image, size, path);
	strong_object = new_object();
	add_definition(strong_object, "puts", ZC_STB_GLOBAL, 4);
	weak_object = new_object();
	add_definition(weak_object, "puts", ZC_STB_WEAK, 8);
	common_object = new_object();
	add_common(common_object, "puts", 8, 8);

	/* A strong definition wins whichever of the two comes first, and the name is still exported to the shared object. */
	for (round = 0; round < 2; round++) {
		start(&fixture, LK_OUTPUT_PIE);
		if (round == 0) {
			status = load_file(&fixture, path);
			CHECK_I64(status, 0);
			status = load_memory(&fixture, strong_object, "a.o");
			CHECK_I64(status, 0);
		} else {
			status = load_memory(&fixture, strong_object, "a.o");
			CHECK_I64(status, 0);
			status = load_file(&fixture, path);
			CHECK_I64(status, 0);
		}
		symbol = lk_symbol_lookup(&fixture.ctx, "puts");
		check_definition(symbol, "a.o", 4, ZC_STB_GLOBAL);
		CHECK_U64(symbol->referenced_by_shared, 1);
		CHECK_U64(fixture.diag.error_count, 0);

		/* The executable's definition is what other modules find first: it is exported. */
		status = lk_symbols_check_undefined(&fixture.ctx);
		CHECK_I64(status, 0);
		CHECK_U64(symbol->needs & LK_NEED_DYNSYM, LK_NEED_DYNSYM);
		stop(&fixture);
	}

	/* A weak definition in an object also takes the name from the shared object, and a common symbol does too. */
	start(&fixture, LK_OUTPUT_PIE);
	status = load_file(&fixture, path);
	CHECK_I64(status, 0);
	status = load_memory(&fixture, weak_object, "w.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "puts");
	check_definition(symbol, "w.o", 8, ZC_STB_WEAK);
	stop(&fixture);
	start(&fixture, LK_OUTPUT_PIE);
	status = load_file(&fixture, path);
	CHECK_I64(status, 0);
	status = load_memory(&fixture, common_object, "c.o");
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "puts");
	CHECK_U64(symbol->state, LK_SYM_COMMON);
	CHECK_STR(symbol->file->name, "c.o");
	stop(&fixture);

	/* An object's definition is not replaced by a shared object read after it. */
	start(&fixture, LK_OUTPUT_PIE);
	status = load_memory(&fixture, weak_object, "w.o");
	CHECK_I64(status, 0);
	status = load_file(&fixture, path);
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "puts");
	check_definition(symbol, "w.o", 8, ZC_STB_WEAK);
	stop(&fixture);
	free_object(strong_object);
	free_object(weak_object);
	free_object(common_object);
	temp_release();
}

/* Checks bad archive. */
static void
test_bad_archive(void)
{
	struct zc_buf archive;
	struct zc_buf names;
	struct zc_buf image;
	struct zc_obj *object;
	struct zc_diag diag;
	struct fixture fixture;
	unsigned char shared_image[TEXT_MAX];
	unsigned char *bytes;
	unsigned char *copy;
	FILE *quiet;
	char text[TEXT_MAX];
	char path[64];
	static const unsigned char values[8] = { 0x00, 0x20, 0x30, 0x39, 0x2f, 0x60, 0xff, 0x0a };
	size_t size;
	size_t count;
	size_t position;
	size_t cut;
	size_t value_index;
	unsigned long errors;
	unsigned long accepted;
	unsigned long rejected;
	int status;

	/* A good archive: the symbol table, the table of long names with one name, a member named "/0" and one with a short name. */
	zc_buf_init(&names);
	zc_buf_puts(&names, "long_member_name.o/\n");
	zc_buf_init(&image);
	member_image(&image, "f", NULL, NULL);
	zc_buf_init(&archive);
	archive_begin(&archive);
	archive_member(&archive, "/", "ABCDEFGH", 8);
	archive_member(&archive, "//", names.data, names.length);
	archive_member(&archive, "/0", image.data, image.length);
	archive_member(&archive, "m.o/", image.data, image.length);
	size = archive.length;
	quiet = tmpfile();
	CHECK(quiet != NULL);
	status = read_members(archive.data, size, &count, &errors, quiet);
	CHECK_I64(status, 0);
	CHECK_U64(count, 2);
	CHECK_U64(errors, 0);

	/* The end mark of the first header is wrong ("`\n" is expected at bytes 58 and 59 of a header). */
	copy = zc_xmalloc(size);
	memcpy(copy, archive.data, size);
	copy[8 + 58] = 'x';
	status = read_members(copy, size, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	copy[8 + 58] = '`';
	copy[8 + 59] = ' ';
	status = read_members(copy, size, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);

	/* The magic is wrong, or missing; a header is cut short. */
	memcpy(copy, archive.data, size);
	copy[7] = ' ';
	status = read_members(copy, size, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	status = read_members(archive.data, 7, &count, &errors, quiet);
	CHECK_I64(status, -1);
	status = read_members(archive.data, 0, &count, &errors, quiet);
	CHECK_I64(status, -1);
	status = read_members(archive.data, 8 + 59, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);

	/* A size that runs past the end, and a size that is not a number. */
	memcpy(copy, archive.data, size);
	memcpy(copy + 8 + 48, "999999    ", 10);
	status = read_members(copy, size, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	memcpy(copy + 8 + 48, "12a45     ", 10);
	status = read_members(copy, size, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	memcpy(copy + 8 + 48, "          ", 10);
	status = read_members(copy, size, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);

	/* A member the last of which is cut in the middle of its bytes. */
	status = read_members(archive.data, size - 5U, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);

	/* A long name with no table, one past the end of the table, and a name length longer than the member. */
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "/0", image.data, image.length);
	status = read_members(archive.data, archive.length, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "//", names.data, names.length);
	archive_member(&archive, "/9999", image.data, image.length);
	status = read_members(archive.data, archive.length, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "#1/99", "short", 5);
	status = read_members(archive.data, archive.length, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);

	/* Two tables of long names, and a name that is not a name. */
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "//", names.data, names.length);
	archive_member(&archive, "//", names.data, names.length);
	status = read_members(archive.data, archive.length, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "/x", image.data, image.length);
	status = read_members(archive.data, archive.length, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);

	/* A name that is only blanks. */
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "", image.data, image.length);
	status = read_members(archive.data, archive.length, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);

	/* A size field that is all blanks is not a size, and neither is one with letters after the digits; the member has no bytes to be taken for the next header. */
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "m.o/", "", 0);
	memcpy(archive.data + 8 + 48, "          ", 10);
	status = read_members(archive.data, archive.length, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "m.o/", "abc", 3);
	memcpy(archive.data + 8 + 48, "3x        ", 10);
	status = read_members(archive.data, archive.length, &count, &errors, quiet);
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);

	/* An empty archive (the magic only) has no members and is fine. */
	zc_buf_reset(&archive);
	archive_begin(&archive);
	status = read_members(archive.data, archive.length, &count, &errors, quiet);
	CHECK_I64(status, 0);
	CHECK_U64(count, 0);

	/* The same damage through a link: the file is an error, the link survives, and the reader's message names the file. */
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "m.o/", image.data, image.length);
	archive.data[8 + 58] = 'x';
	temp_path(0, archive.data, archive.length, path);
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, path));
	CHECK(contains(text, "damaged"));
	CHECK_U64(fixture.ctx.archives.count, 0);
	status = lk_resolve_archives(&fixture.ctx);
	CHECK_I64(status, 0);
	stop(&fixture);

	/* A member that starts like an ELF file but is not one the reader accepts (class 32 bit): the member's reader reports it with the member's name, and the link frees the half-read archive. */
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_object(&archive, "ok.o/", "f", NULL);
	copy = zc_xrealloc(copy, archive.length, 1);
	memcpy(copy, archive.data, archive.length);
	position = 8 + 60 + 4;
	copy[position] = 1;
	temp_path(0, copy, archive.length, path);
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "(ok.o)"));
	stop(&fixture);

	/* A member that is a shared object cannot be linked in. */
	size = make_shared_image(shared_image, 1);
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "lib.so/", shared_image, size);
	temp_path(0, archive.data, archive.length, path);
	start(&fixture, LK_OUTPUT_PIE);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "not a relocatable object"));
	stop(&fixture);

	/* A member that is not ELF is skipped, and does not define anything. */
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "notes.txt/", "hello", 5);
	temp_path(0, archive.data, archive.length, path);
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_file(&fixture, path);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.diag.error_count, 0);
	CHECK_U64(archive_at(&fixture, 0)->member_count, 1);
	CHECK(archive_at(&fixture, 0)->members[0].object == NULL);
	stop(&fixture);

	/* Every single byte of a good archive set to eight other values, and every cut of it: the reader ends, never reads outside the bytes (the sanitizers watch), and reports at most one error. */
	zc_buf_reset(&archive);
	archive_begin(&archive);
	archive_member(&archive, "/", "ABCDEFGH", 8);
	archive_member(&archive, "//", names.data, names.length);
	archive_member(&archive, "/0", "abcdefg", 7);
	archive_member(&archive, "#1/9", "name.o.xxxabcd", 14);
	archive_member(&archive, "m.o/", "xyz", 3);
	size = archive.length;
	copy = zc_xrealloc(copy, size, 1);
	accepted = 0;
	rejected = 0;
	for (position = 0; position < size; position++) {
		for (value_index = 0; value_index < sizeof(values); value_index++) {
			memcpy(copy, archive.data, size);
			copy[position] = values[value_index];
			status = read_members(copy, size, &count, &errors, quiet);
			if (status == 0) {
				accepted++;
				CHECK_U64(errors, 0);
			} else {
				rejected++;
				CHECK_U64(errors, 1);
			}
		}
	}
	CHECK(accepted > 100);
	CHECK(rejected > 100);
	for (cut = 0; cut <= size; cut++) {
		bytes = zc_xmalloc(cut);
		memcpy(bytes, archive.data, cut);
		status = read_members(bytes, cut, &count, &errors, quiet);
		if (status != 0)
			CHECK_U64(errors, 1);
		free(bytes);
	}

	/* Other bad inputs of a link: a file that does not exist, a file that is not an object, and an object for another CPU. */
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_file(&fixture, "/nonexistent/zcc-test-file.o");
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "cannot read"));
	temp_path(1, "just text, not an object\n", 25, path);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 2);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "file format not recognized"));
	temp_path(1, "", 0, path);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 3);

	/* A file that starts like an archive or an ELF file but is not (the last magic byte differs): not recognized, whatever else it says. */
	stop(&fixture);
	start(&fixture, LK_OUTPUT_EXEC);
	temp_path(1, "!<arch>?0123456789012345678901234567890123456789012345678901234567890123456789", 77, path);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "file format not recognized"));
	stop(&fixture);
	start(&fixture, LK_OUTPUT_EXEC);
	temp_path(1, "\177ELX0123456789", 15, path);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "file format not recognized"));
	stop(&fixture);
	start(&fixture, LK_OUTPUT_EXEC);

	/* An object with an indirect function symbol is refused (the run-time loader has no way to resolve it). */
	object = new_object();
	zc_obj_add_symbol(object, "ifunc", ZC_STB_GLOBAL, ZC_STT_LOOS, 1, 0, 4);
	status = load_memory(&fixture, object, "ifunc.o");
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "unsupported symbol type IFUNC"));
	free_object(object);

	/* An in-memory object for another CPU, and an object file for another CPU read by path. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_arm64);
	status = load_memory(&fixture, object, "arm.o");
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 2);
	zc_buf_reset(&image);
	zc_diag_init(&diag, "ld-test", stderr);
	status = zc_elf_write_rel(object, &image, &diag);
	CHECK_I64(status, 0);
	temp_path(1, image.data, image.length, path);
	status = load_file(&fixture, path);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 3);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "different CPU"));
	stop(&fixture);
	free_object(object);
	fclose(quiet);
	free(copy);
	zc_buf_free(&archive);
	zc_buf_free(&names);
	zc_buf_free(&image);
	temp_release();
}

/* Checks entry missing. */
static void
test_entry_missing(void)
{
	struct fixture fixture;
	struct zc_obj *object;
	struct zc_obj *section_object;
	struct zc_obj_section *section;
	struct lk_symbol *symbol;
	char text[TEXT_MAX];
	uint32_t index;
	int status;

	/* An executable without _start: an error that names the entry symbol. */
	object = new_object();
	add_definition(object, "main", ZC_STB_GLOBAL, 0);
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, -1);
	CHECK_U64(fixture.diag.error_count, 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(contains(text, "entry symbol `_start' not defined"));
	stop(&fixture);

	/* The same in a position-independent executable; another entry name is checked the same way. */
	start(&fixture, LK_OUTPUT_PIE);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, -1);
	stop(&fixture);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = "main";
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);

	/* A shared object, or a link without an entry name, needs no entry. */
	start(&fixture, LK_OUTPUT_SHARED);
	fixture.options.entry = "_start";
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	stop(&fixture);
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = NULL;
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	stop(&fixture);
	free_object(object);

	/* The linker defines the symbols an input refers to and none defines: the names the start-up code and the libc use. */
	object = new_object();
	add_definition(object, "_start", ZC_STB_GLOBAL, 0);
	add_reference(object, "_end", ZC_STB_GLOBAL);
	add_reference(object, "__bss_start", ZC_STB_GLOBAL);
	add_reference(object, "_GLOBAL_OFFSET_TABLE_", ZC_STB_GLOBAL);
	add_reference(object, "_DYNAMIC", ZC_STB_WEAK);
	add_reference(object, "__init_array_start", ZC_STB_GLOBAL);
	add_reference(object, "__start_mysec", ZC_STB_GLOBAL);
	add_reference(object, "__stop_mysec", ZC_STB_GLOBAL);
	add_reference(object, "__start_nosuch", ZC_STB_GLOBAL);
	add_reference(object, "__stop_bad-name", ZC_STB_GLOBAL);
	section_object = new_object();
	index = zc_obj_add_section(section_object, "mysec", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0);
	section = zc_obj_section_at(section_object, index);
	zc_buf_put_le(&section->data, 1, 8);
	section->size = 8;
	index = zc_obj_add_section(section_object, "bad-name", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0);
	section = zc_obj_section_at(section_object, index);
	zc_buf_put_le(&section->data, 1, 8);
	section->size = 8;
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = load_memory(&fixture, section_object, "s.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);

	/* The ones the linker defines are synthetic, hidden and global; the name of the GOT also asks for the table. */
	symbol = lk_symbol_lookup(&fixture.ctx, "_end");
	CHECK_U64(symbol->state, LK_SYM_SYNTHETIC);
	CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);
	CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
	symbol = lk_symbol_lookup(&fixture.ctx, "__bss_start");
	CHECK_U64(symbol->state, LK_SYM_SYNTHETIC);
	symbol = lk_symbol_lookup(&fixture.ctx, "__init_array_start");
	CHECK_U64(symbol->state, LK_SYM_SYNTHETIC);
	symbol = lk_symbol_lookup(&fixture.ctx, "_GLOBAL_OFFSET_TABLE_");
	CHECK_U64(symbol->state, LK_SYM_SYNTHETIC);
	CHECK_U64(fixture.ctx.got_referenced, 1);
	CHECK_U64(lk_symbol_is_local_definition(&fixture.ctx, symbol), 1);
	CHECK_U64(lk_symbol_is_dynamic(&fixture.ctx, symbol), 0);

	/* The base address is the target's for a static executable. */
	CHECK_U64(fixture.ctx.base, 0x400000);

	/* A static executable has no dynamic section: a weak reference stays undefined, to be 0. */
	symbol = lk_symbol_lookup(&fixture.ctx, "_DYNAMIC");
	CHECK_U64(symbol->state, LK_SYM_UNDEFINED);

	/* The ends of a section are defined only for a section that exists, and only for a name that is a C identifier (the section "bad-name" exists but is not one). */
	symbol = lk_symbol_lookup(&fixture.ctx, "__start_mysec");
	CHECK_U64(symbol->state, LK_SYM_SYNTHETIC);
	symbol = lk_symbol_lookup(&fixture.ctx, "__stop_mysec");
	CHECK_U64(symbol->state, LK_SYM_SYNTHETIC);
	symbol = lk_symbol_lookup(&fixture.ctx, "__start_nosuch");
	CHECK_U64(symbol->state, LK_SYM_UNDEFINED);
	symbol = lk_symbol_lookup(&fixture.ctx, "__stop_bad-name");
	CHECK_U64(symbol->state, LK_SYM_UNDEFINED);
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);

	/* In a position-independent executable _DYNAMIC is defined too, and the base address is 0. */
	start(&fixture, LK_OUTPUT_PIE);
	CHECK_U64(fixture.ctx.base, 0);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "_DYNAMIC");
	CHECK_U64(symbol->state, LK_SYM_SYNTHETIC);
	stop(&fixture);

	/* A name the linker defines can be the entry. */
	start(&fixture, LK_OUTPUT_EXEC);
	fixture.options.entry = "_end";
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.diag.error_count, 0);
	stop(&fixture);

	/* A name an input defines is never replaced by the linker's definition. */
	free_object(object);
	object = new_object();
	add_definition(object, "_start", ZC_STB_GLOBAL, 0);
	add_definition(object, "_end", ZC_STB_GLOBAL, 4);
	start(&fixture, LK_OUTPUT_EXEC);
	status = load_memory(&fixture, object, "a.o");
	CHECK_I64(status, 0);
	status = lk_symbols_finish(&fixture.ctx);
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "_end");
	check_definition(symbol, "a.o", 4, ZC_STB_GLOBAL);
	stop(&fixture);
	free_object(object);
	free_object(section_object);
}

/* Checks the defaults lk_options_init gives each target, over a buffer that holds other bytes before. */
static void
test_options_init(void)
{
	static const struct zc_target *const targets[3] = { &zc_target_x86_64, &zc_target_arm64, &zc_target_riscv64 };
	struct lk_options options;
	size_t index;

	/* Every field is set whatever the buffer held, for each of the three targets. */
	for (index = 0; index < 3; index++) {
		memset(&options, 0xa5, sizeof(options));
		lk_options_init(&options, targets[index]);
		CHECK(options.target == targets[index]);

		/* A position-independent executable named a.out that asks for the target's loader and starts at _start. */
		CHECK_U64(options.kind, LK_OUTPUT_PIE);
		CHECK_STR(options.output, "a.out");
		CHECK_STR(options.interpreter, "/lib/ld.so");
		CHECK(options.interpreter == targets[index]->dynamic_linker);
		CHECK_STR(options.entry, "_start");

		/* No soname, no run path, and the 1 MiB stack the kernel's loader allows at most. */
		CHECK(options.soname == NULL);
		CHECK(options.runpath == NULL);
		CHECK_U64(options.stack_size, 0x100000U);

		/* Every switch is off. */
		CHECK_I64(options.strip, 0);
		CHECK_I64(options.export_dynamic, 0);
		CHECK_I64(options.symbolic_functions, 0);
		CHECK_I64(options.symbolic, 0);
		CHECK_I64(options.no_relax, 0);
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_strong_beats_weak();
	test_weak_first_kept();
	test_duplicate_strong();
	test_common_merge();
	test_common_beats_weak();
	test_strong_beats_common();
	test_undefined_weak_zero();
	test_undefined_strong_error();
	test_undefined_consumed_ok();
	test_hidden_undefined_error();
	test_visibility_merge();
	test_archive_pull();
	test_archive_group_loop();
	test_archive_searched_to_end();
	test_archive_weak_no_pull();
	test_archive_option_names();
	test_archive_first_member_wins();
	test_comdat_dedupe();
	test_comdat_section_signature();
	test_archive_gnu_long_names();
	test_archive_bsd_long_names();
	test_shared_satisfies();
	test_read_shared();
	test_object_beats_shared();
	test_bad_archive();
	test_entry_missing();
	test_options_init();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_sym");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
