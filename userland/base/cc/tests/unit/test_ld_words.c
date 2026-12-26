/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the words that say how libraries and missing names are treated: --as-needed
 * and --no-as-needed, -Bstatic and -Bdynamic, --push-state and --pop-state, --no-undefined, -z defs and -z undefs,
 * --fatal-warnings, -O with a level, -export-dynamic, and -rpath with its other name; of what -l finds for a
 * relocatable output; and of the names an executable leaves to the run-time loader.
 *
 * Each test gives a command line to the linker's own option reader and to lk_link, on
 * x86_64, arm64 and riscv64, with small objects and shared objects made here with the tree's
 * assembler and linker.  The output is read back with the small reader below, which shares
 * no code with the output writer.  The expected lists of needed objects and the bindings of
 * the imports are the ones that ld.lld 23 writes for the same command lines.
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

/* The size of the buffers that hold a text. */
#define TEXT_MAX 8192

/* The most words of one command line, and the longest file name. */
#define WORDS_MAX 24
#define PATH_MAX_HERE 512

/* The dynamic table's tags the reader looks for. */
#define T_NEEDED	1U
#define T_STRTAB	5U

/* The sizes of the entries of the dynamic tables of ELF64. */
#define SYM_SIZE	24U
#define DYN_SIZE	16U
#define RELA_SIZE	24U

/* The section types of the two symbol tables. */
#define SECTION_SYMTAB	2U
#define SECTION_DYNSYM	11U

/* What dynsym_info answers for a name that is not in the table. */
#define ABSENT		0xffffffffU

/*
 * One file the tests link: the word that names it on a command line of the
 * tests, and its assembly text, in which CALL stands for the target's call
 * instruction.
 */
struct fixture {
	const char *name;	/* "main.o", or "liba.so" */
	const char *text;
};

/*
 * What one link did: its status, how the options were read, the messages and the output.
 */
struct linked {
	int parsed;		/* 0 when every word was read */
	int status;		/* what lk_link returned; -1 when a word was refused */
	char message[TEXT_MAX];
	unsigned char *bytes;	/* the output, or NULL when none was written */
	size_t size;
	char needed[TEXT_MAX];	/* the needed objects in order, each followed by a space */
};

/*
 * The files the links use.  libuse.so uses b of libb.so and does not say that it needs it.
 * A file with "unique" in its name is read from the disk, with the binding of `once' changed to the unique one.
 */
static const struct fixture fixtures[] = {
	{ "main.o", ".text\n.globl _start\n_start:\nCALL a\nCALL d\n" },
	{ "weak.o", ".text\n.globl _start\n_start:\n.data\n.p2align 3\n.weak w\n.quad w\n" },
	{ "uses.o", ".text\n.globl _start\n_start:\nCALL u\n" },
	{ "one.o", ".text\n.globl f1\nf1:\nCALL gone\nCALL lost\n" },
	{ "two.o", ".text\n.globl f2\nf2:\nCALL gone\n" },
	{ "maybe.o", ".text\n.globl f3\nf3:\n.data\n.p2align 3\n.weak gone\n.quad gone\n" },
	{ "twice.o", ".text\n.globl f5\nf5:\n.data\n.p2align 3\n.weak gone\n.quad gone\n.quad rename_to_gone\n" },
	{ "local.o", ".text\n.globl f4\nf4:\nCALL __tls_get_addr\n" },
	{ "hidden.o", ".text\n.globl f12\nf12:\n.hidden __tls_get_addr\nCALL __tls_get_addr\n" },
	{ "strong.o", ".text\n.globl f6\nf6:\nCALL w\n" },
	{ "keep.o", ".text\n.globl _start\n_start:\nCALL k\n" },
	{ "far.o", ".text\n.globl f7\nf7:\n.weak farfn\nCALL farfn\n.data\n.p2align 3\n.weak faraway\n.quad faraway\n" },
	{ "secret.o", ".text\n.globl f8\nf8:\n.data\n.p2align 3\n.weak secret\n.hidden secret\n.quad secret\n"
	    ".weak guarded\n.protected guarded\n.quad guarded\n.weak perthread\n.type perthread,@tls_object\n.quad perthread\n" },
	{ "inside.o", ".text\n.globl f9\nf9:\n.weak secret\n.hidden secret\nCALL secret\n.weak buried\n.internal buried\nCALL buried\n"
	    ".weak guarded\n.protected guarded\nCALL guarded\n.data\n.p2align 3\n.quad secret\n.quad buried\n.quad guarded\n" },
	{ "needs.o", ".text\n.globl f10\nf10:\n.hidden secret\nCALL secret\n" },
	{ "needsp.o", ".text\n.globl f13\nf13:\n.protected guarded\nCALL guarded\n" },
	{ "needsi.o", ".text\n.globl f14\nf14:\n.internal buried\nCALL buried\n" },
	{ "plain.o", ".text\n.globl f15\nf15:\nCALL secret\n" },
	{ "unused.o", ".text\n.globl f16\nf16:\n.globl secret\n.hidden secret\n" },
	{ "kept.o", ".section .text.grp,\"axG\",@progbits,grp,comdat\n.weak grp\ngrp:\t.long 1\n" },
	{ "losth.o", ".section .text.grp,\"axG\",@progbits,grp,comdat\n.weak grp\ngrp:\t.long 1\n.globl secret\n.hidden secret\nsecret:\t.long 2\n"
	    ".text\n.globl f17\nf17:\nCALL secret\n" },
	{ "lostv.o", ".section .text.grp,\"axG\",@progbits,grp,comdat\n.weak grp\ngrp:\t.long 1\n.globl secret\nsecret:\t.long 2\n"
	    ".text\n.globl f18\nf18:\nCALL secret\n" },
	{ "lostw.o", ".section .text.grp,\"axG\",@progbits,grp,comdat\n.weak grp\ngrp:\t.long 1\n.weak secret\n.hidden secret\nsecret:\t.long 2\n"
	    ".text\n.globl f19\nf19:\nCALL secret\n" },
	{ "secretdef.o", ".text\n.globl secret\n.type secret,@function\nsecret:\n" },
	{ "lostu.o", ".section .text.grp,\"axG\",@progbits,grp,comdat\n.weak grp\ngrp:\t.long 1\n.globl secret\n.hidden secret\nsecret:\t.long 2\n" },
	{ "small.o", ".text\n.globl _start\n_start:\n.data\n.globl x\n.type x,@object\n.size x,4\nx:\t.long 1\n" },
	{ "large.o", ".comm x,16,8\n" },
	{ "useonce.o", ".text\n.globl f11\nf11:\n.data\n.p2align 3\n.quad once\n" },
	{ "plainonce.o", ".data\n.p2align 3\n.globl once\n.type once,@object\n.size once,8\nonce:\t.quad 4\n" },
	{ "weakonce.o", ".data\n.p2align 3\n.weak once\n.type once,@object\n.size once,8\nonce:\t.quad 5\n" },
	{ "unique1.o", ".section .data.once,\"awG\",@progbits,once,comdat\n.p2align 3\n.globl once\n.type once,@object\n.size once,8\n"
	    "once:\t.quad 1\n" },
	{ "unique2.o", ".section .data.once,\"awG\",@progbits,once,comdat\n.p2align 3\n.globl once\n.type once,@object\n.size once,8\n"
	    "once:\t.quad 2\n" },
	{ "unique3.o", ".data\n.p2align 3\n.globl once\n.type once,@object\n.size once,8\nonce:\t.quad 3\n" },
	{ "liba.so", ".text\n.globl a\n.type a,@function\na:\n" },
	{ "libb.so", ".text\n.globl b\n.type b,@function\nb:\n" },
	{ "libd.so", ".text\n.globl d\n.type d,@function\nd:\n" },
	{ "libw.so", ".text\n.globl w\n.type w,@function\nw:\n" },
	{ "libk.so", ".text\n.weak k\n.type k,@function\nk:\n" },
	{ "libsecret.so", ".text\n.globl secret\n.type secret,@function\nsecret:\n.globl buried\n.type buried,@function\nburied:\n"
	    ".globl guarded\n.type guarded,@function\nguarded:\n" },
	{ "libunique.so", ".data\n.p2align 3\n.globl once\n.type once,@object\n.size once,8\nonce:\t.quad 6\n" },
	{ "libuse.so", ".text\n.globl u\n.type u,@function\nu:\nCALL b\n" },
	{ "libwant.so", ".text\n.globl x\n.type x,@function\nx:\nCALL secret\n" },
	{ "libmaybe.so", ".text\n.globl y\n.type y,@function\ny:\n.data\n.p2align 3\n.weak secret\n.quad secret\n" },
	{ "libbar.so", ".text\n.globl bar\n.type bar,@function\nbar:\n" }
};

/* The directory of the files, and the target of the tests that run now. */
static char directory[256];
static const struct zc_target *target;

static unsigned symbol_info(const struct linked *result, unsigned type, const char *name, unsigned *section);
static void write_input_file(const char *name, const char *text);
static void test_archive_wants(void);
static void test_wrap(void);
static void test_hidden_referenced_by_shared(void);
static void mark_secret_versioned(const char *path);
static void make_versioned_ask(const char *binary);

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

/* Makes the full name of one of the files. */
static void
file_name(
	char *path,
	const char *name)
{
	/* The process number keeps two runs apart. */
	sprintf(path, "%s/zcc-ldwords-%lu-%s", directory, (unsigned long)getpid(), name);
}

/* Reads what a sink has collected into text. */
static void
read_log(
	FILE *log,
	char *text)
{
	size_t length;

	/* Rewinds to read. */
	fflush(log);
	rewind(log);
	length = fread(text, 1, TEXT_MAX - 1U, log);
	text[length] = '\0';
}

/* Assembles a fixture's text for the target, with each CALL made the target's instruction. */
static struct zc_obj *
assemble(
	const char *text)
{
	struct zc_diag diag;
	struct zc_obj *object;
	char body[TEXT_MAX];
	const char *call;
	const char *cursor;
	char *place;
	struct zc_obj_symbol *entry;
	size_t index;
	int status;

	/* The call instruction of the target. */
	call = "call";
	if (target == &zc_target_arm64)
		call = "bl";

	/* Copies the text. */
	place = body;
	for (cursor = text; *cursor != '\0'; cursor++) {
		if (strncmp(cursor, "CALL", 4) == 0) {
			strcpy(place, call);
			place += strlen(call);
			cursor += 3;
		} else {
			*place = *cursor;
			place++;
		}
	}
	*place = '\0';

	/* The object. */
	zc_diag_init(&diag, "as", stderr);
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, target);
	status = as_assemble("test.s", body, strlen(body), target, object, &diag);
	CHECK_I64(status, 0);

	/* An assembler has one entry for a name; a second one of the name `gone' is made here. */
	for (index = 1; index < object->symbols.count; index++) {
		entry = zc_obj_symbol_at(object, (uint32_t)index);
		if (strcmp(entry->name, "rename_to_gone") == 0)
			entry->name = "gone";
	}

	/* The object. */
	return object;
}

/* Gives `once' the binding of a unique name, in every symbol table of a file. */
static void
mark_unique(
	unsigned char *bytes)
{
	const unsigned char *header;
	const unsigned char *string_header;
	const char *strings;
	unsigned char *entry;
	uint64_t table;
	uint64_t offset;
	uint64_t size;
	uint64_t type;
	unsigned count;
	unsigned found;
	unsigned index;

	/* The tables are the sections of type 2 (SHT_SYMTAB) and 11 (SHT_DYNSYM); sh_link names their strings. */
	found = 0;
	table = le(bytes + 0x28, 8);
	count = (unsigned)le(bytes + 0x3c, 2);
	for (index = 1; index < count; index++) {
		header = bytes + table + (size_t)index * 64U;
		type = le(header + 4, 4);
		if (type != 2U && type != 11U)
			continue;
		string_header = bytes + table + (size_t)le(header + 0x28, 4) * 64U;
		strings = (const char *)bytes + le(string_header + 0x18, 8);

		/* The binding is the upper half of st_info. */
		size = le(header + 0x20, 8);
		for (offset = 0; offset < size; offset += SYM_SIZE) {
			entry = bytes + le(header + 0x18, 8) + offset;
			if (strcmp(strings + le(entry, 4), "once") != 0)
				continue;
			entry[4] = (unsigned char)((ZC_STB_GNU_UNIQUE << 4) | (entry[4] & 0xfU));
			found++;
		}
	}

	/* The file has the name. */
	CHECK(found != 0);
}

/* Changes the binding of `once' in a file on the disk. */
static void
mark_file_unique(
	const char *path)
{
	struct zc_buf image;
	int status;

	/* Reads the file, and writes it back. */
	zc_buf_init(&image);
	status = zc_file_read(path, &image);
	CHECK_I64(status, 0);
	if (status == 0) {
		mark_unique(image.data);
		status = zc_file_write(path, image.data, image.length, 0644);
		CHECK_I64(status, 0);
	}
	zc_buf_free(&image);
}

/* Writes the objects that are read from the disk. */
static void
make_unique_objects(void)
{
	struct zc_diag diag;
	struct zc_obj *object;
	struct zc_buf image;
	char path[PATH_MAX_HERE];
	size_t index;
	int status;

	/* Their names start with "unique". */
	zc_diag_init(&diag, "as", stderr);
	for (index = 0; index < sizeof(fixtures) / sizeof(fixtures[0]); index++) {
		if (strncmp(fixtures[index].name, "unique", 6) != 0)
			continue;
		object = assemble(fixtures[index].text);
		file_name(path, fixtures[index].name);
		zc_buf_init(&image);
		status = zc_elf_write_rel(object, &image, &diag);
		CHECK_I64(status, 0);
		status = zc_file_write(path, image.data, image.length, 0644);
		CHECK_I64(status, 0);
		mark_file_unique(path);
		zc_buf_free(&image);
		zc_obj_free(object);
		free(object);
	}
}

/* Makes the shared objects of the tests from their texts. */
static void
make_shared_objects(void)
{
	struct lk_options options;
	struct lk_input input;
	struct zc_diag diag;
	struct zc_obj *object;
	char path[PATH_MAX_HERE];
	size_t index;
	int status;

	/* Each one is linked by itself, under its own name. */
	for (index = 0; index < sizeof(fixtures) / sizeof(fixtures[0]); index++) {
		if (strstr(fixtures[index].name, ".so") == NULL)
			continue;
		object = assemble(fixtures[index].text);
		file_name(path, fixtures[index].name);
		lk_options_init(&options, target);
		options.kind = LK_OUTPUT_SHARED;
		options.entry = NULL;
		options.output = path;
		options.soname = fixtures[index].name;
		memset(&input, 0, sizeof(input));
		input.object = object;
		input.name = fixtures[index].name;
		zc_diag_init(&diag, "ld", stderr);
		status = lk_link(&options, &input, 1, &diag);
		CHECK_I64(status, 0);
		if (strstr(fixtures[index].name, "unique") != NULL)
			mark_file_unique(path);
		lk_options_free(&options);
		zc_obj_free(object);
		free(object);
	}
}

/* Removes the files of the fixtures again. */
static void
remove_fixture_files(void)
{
	char path[PATH_MAX_HERE];
	size_t index;

	/* The names are the ones make_shared_objects and make_unique_objects wrote. */
	for (index = 0; index < sizeof(fixtures) / sizeof(fixtures[0]); index++) {
		if (strstr(fixtures[index].name, ".so") == NULL && strncmp(fixtures[index].name, "unique", 6) != 0)
			continue;
		file_name(path, fixtures[index].name);
		remove(path);
	}
}

/* Returns the program header table's first entry of a type, or NULL. */
static const unsigned char *
find_segment(
	const struct linked *result,
	uint32_t type)
{
	const unsigned char *entry;
	unsigned count;
	unsigned index;

	/* e_phoff at 0x20 and e_phnum at 0x38; each header is 56 bytes. */
	count = (unsigned)le(result->bytes + 0x38, 2);
	for (index = 0; index < count; index++) {
		entry = result->bytes + le(result->bytes + 0x20, 8) + (size_t)index * 56U;
		if (le(entry, 4) == type)
			return entry;
	}

	/* None. */
	return NULL;
}

/* Lists the needed objects of an output into result->needed.  The addresses of the first segment are its file offsets. */
static void
read_needed(
	struct linked *result)
{
	const unsigned char *segment;
	const unsigned char *entry;
	const char *strings;
	uint64_t tag;
	size_t length;

	/* The dynamic table is the segment of type 2 (PT_DYNAMIC). */
	segment = find_segment(result, 2);
	CHECK(segment != NULL);
	if (segment == NULL)
		return;

	/* The string table comes first, then the names. */
	strings = NULL;
	for (entry = result->bytes + le(segment + 8, 8); le(entry, 8) != 0; entry += DYN_SIZE) {
		tag = le(entry, 8);
		if (tag == T_STRTAB)
			strings = (const char *)result->bytes + le(entry + 8, 8);
	}
	CHECK(strings != NULL);
	if (strings == NULL)
		return;
	for (entry = result->bytes + le(segment + 8, 8); le(entry, 8) != 0; entry += DYN_SIZE) {
		tag = le(entry, 8);
		if (tag != T_NEEDED)
			continue;
		length = strlen(result->needed);
		sprintf(result->needed + length, "%s ", strings + le(entry + 8, 8));
	}
}

/* Returns st_info of a name of .dynsym, or ABSENT; st_shndx goes to *section. */
static unsigned
dynsym_info(
	const struct linked *result,
	const char *name,
	unsigned *section)
{
	unsigned info;

	/* The table the run-time loader reads. */
	info = symbol_info(result, SECTION_DYNSYM, name, section);

	/* Reports the name's st_info, or ABSENT. */
	return info;
}

/* Returns the st_info of a name in the symbol table of a section type, with its section number, or ABSENT. */
static unsigned
symbol_info(
	const struct linked *result,
	unsigned type,
	const char *name,
	unsigned *section)
{
	const unsigned char *header;
	const unsigned char *string_header;
	const unsigned char *entry;
	const char *strings;
	uint64_t table;
	unsigned count;
	unsigned index;

	/* e_shoff at 0x28 and e_shnum at 0x3c; the table is the section of the type asked for. */
	*section = 0;
	table = le(result->bytes + 0x28, 8);
	count = (unsigned)le(result->bytes + 0x3c, 2);
	header = NULL;
	for (index = 1; index < count; index++) {
		header = result->bytes + table + (size_t)index * 64U;
		if (le(header + 4, 4) == type)
			break;
	}
	CHECK(index < count);
	if (index >= count)
		return ABSENT;

	/* The names are in the section its sh_link names. */
	string_header = result->bytes + table + (size_t)le(header + 0x28, 4) * 64U;
	strings = (const char *)result->bytes + le(string_header + 0x18, 8);
	count = (unsigned)(le(header + 0x20, 8) / SYM_SIZE);
	for (index = 1; index < count; index++) {
		entry = result->bytes + le(header + 0x18, 8) + (size_t)index * SYM_SIZE;
		if (strcmp(strings + le(entry, 4), name) != 0)
			continue;
		*section = (unsigned)le(entry + 6, 2);
		return entry[4];
	}

	/* No such name. */
	return ABSENT;
}

/* Counts the dynamic relocations that name a symbol of .dynsym. */
static unsigned
dynamic_relocations(
	const struct linked *result,
	const char *name)
{
	const unsigned char *header;
	const unsigned char *symbol_header;
	const unsigned char *string_header;
	const unsigned char *entry;
	const unsigned char *symbol;
	const char *strings;
	uint64_t table;
	uint64_t size;
	uint64_t offset;
	unsigned count;
	unsigned found;
	unsigned index;

	/* The relocation tables are the sections of type 4 (SHT_RELA); sh_link names their symbols, whose sh_link names the strings. */
	found = 0;
	table = le(result->bytes + 0x28, 8);
	count = (unsigned)le(result->bytes + 0x3c, 2);
	for (index = 1; index < count; index++) {
		header = result->bytes + table + (size_t)index * 64U;
		if (le(header + 4, 4) != 4U)
			continue;
		symbol_header = result->bytes + table + (size_t)le(header + 0x28, 4) * 64U;
		string_header = result->bytes + table + (size_t)le(symbol_header + 0x28, 4) * 64U;
		strings = (const char *)result->bytes + le(string_header + 0x18, 8);

		/* The symbol's index is the upper half of r_info. */
		size = le(header + 0x20, 8);
		for (offset = 0; offset < size; offset += RELA_SIZE) {
			entry = result->bytes + le(header + 0x18, 8) + offset;
			symbol = result->bytes + le(symbol_header + 0x18, 8) + (size_t)le(entry + 12, 4) * SYM_SIZE;
			if (strcmp(strings + le(symbol, 4), name) == 0)
				found++;
		}
	}

	/* How many there are. */
	return found;
}

/* Reads the output of a link that worked. */
static void
read_output(
	struct linked *result,
	const char *path)
{
	FILE *file;
	long length;

	/* A link that failed writes nothing. */
	file = fopen(path, "rb");
	if (result->status != 0) {
		CHECK(file == NULL);
		if (file != NULL)
			fclose(file);
		return;
	}

	/* The whole file. */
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
	remove(path);
}

/* Links as the command line in words (parted by single spaces) says; a word that is a fixture's name is an input, any other one is for the linker's option reader. */
static void
run(
	struct linked *result,
	enum lk_output_kind kind,
	const char *line)
{
	static char paths[WORDS_MAX][PATH_MAX_HERE];
	struct zc_obj *objects[WORDS_MAX];
	struct lk_options options;
	struct lk_input *input;
	struct zc_vec inputs;
	struct zc_diag diag;
	char output[PATH_MAX_HERE];
	char copy[TEXT_MAX];
	char *words[WORDS_MAX];
	char *cursor;
	FILE *log;
	size_t count;
	size_t object_count;
	size_t index;
	size_t fixture;
	int status;

	/* The words. */
	strcpy(copy, line);
	count = 0;
	for (cursor = strtok(copy, " "); cursor != NULL; cursor = strtok(NULL, " ")) {
		words[count] = cursor;
		count++;
	}

	/* The options start as the output's kind has them. */
	memset(result, 0, sizeof(*result));
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	file_name(output, "out");
	lk_options_init(&options, target);
	options.kind = kind;
	options.output = output;
	if (kind == LK_OUTPUT_SHARED)
		options.entry = NULL;

	/* Reads the words in order. */
	zc_vec_init(&inputs, sizeof(struct lk_input));
	object_count = 0;
	index = 0;
	while (index < count && result->parsed == 0) {
		for (fixture = 0; fixture < sizeof(fixtures) / sizeof(fixtures[0]); fixture++) {
			if (strcmp(fixtures[fixture].name, words[index]) == 0)
				break;
		}

		/* An option, with its argument. */
		if (fixture == sizeof(fixtures) / sizeof(fixtures[0])) {
			status = lk_options_parse_word(&options, &inputs, words, count, &index, &diag);
			if (status != 0)
				result->parsed = -1;
			continue;
		}

		/* A shared object is a file, and an object is in memory unless its name says that it is a file. */
		input = zc_vec_push(&inputs);
		if (strstr(words[index], ".so") != NULL || strncmp(words[index], "unique", 6) == 0) {
			file_name(paths[index], words[index]);
			input->path = paths[index];
		} else {
			objects[object_count] = assemble(fixtures[fixture].text);
			input->object = objects[object_count];
			input->name = fixtures[fixture].name;
			object_count++;
		}
		index++;
	}

	/* Links. */
	remove(output);
	result->status = -1;
	if (result->parsed == 0)
		result->status = lk_link(&options, inputs.items, inputs.count, &diag);
	read_log(log, result->message);
	fclose(log);
	read_output(result, output);
	if (result->bytes != NULL)
		read_needed(result);

	/* Frees what the link borrowed. */
	for (index = 0; index < object_count; index++) {
		zc_obj_free(objects[index]);
		free(objects[index]);
	}
	zc_vec_free(&inputs);
	lk_options_free(&options);
}

/* Frees the output a link left. */
static void
release(
	struct linked *result)
{
	/* The bytes, if there are any. */
	free(result->bytes);
	result->bytes = NULL;
}

/* Links and checks which objects the output needs. */
static void
check_needed(
	const char *line,
	const char *expected)
{
	struct linked result;

	/* An executable is linked, and the list read from it. */
	run(&result, LK_OUTPUT_PIE, line);
	CHECK_I64(result.status, 0);
	if (result.status != 0)
		fprintf(stderr, "%s: %s: %s", target->name, line, result.message);
	CHECK_STR(result.needed, expected);
	release(&result);
}

/* --as-needed drops the shared objects that give no name, wherever they stand, and keeps the order of the others. */
static void
test_as_needed(void)
{
	/* Without the word every one is needed. */
	check_needed("main.o liba.so libb.so libd.so", "liba.so libb.so libd.so ");

	/* With it only the ones whose names are used, before or after the object that uses them, under one dash or two. */
	check_needed("main.o --as-needed liba.so libb.so libd.so", "liba.so libd.so ");
	check_needed("--as-needed libd.so libb.so liba.so main.o", "libd.so liba.so ");
	check_needed("main.o -as-needed libb.so -no-as-needed liba.so libd.so libw.so", "liba.so libd.so libw.so ");

	/* An object named twice is needed when one of the two is outside the word, at the place of the first. */
	check_needed("main.o libb.so --as-needed liba.so libd.so libb.so", "libb.so liba.so libd.so ");
	check_needed("main.o --as-needed libb.so liba.so libd.so --no-as-needed libb.so", "libb.so liba.so libd.so ");

	/* An object that only another shared object uses is not recorded. */
	check_needed("uses.o --as-needed libuse.so libb.so", "libuse.so ");
}

/* --push-state and --pop-state bring the choice back, one inside another, and a --pop-state too many is an error. */
static void
test_states(void)
{
	struct linked result;

	/* The words between the two do not reach the inputs after them. */
	check_needed("main.o --push-state --as-needed libb.so --pop-state libw.so liba.so libd.so", "libw.so liba.so libd.so ");
	check_needed("main.o --as-needed --push-state --no-as-needed libb.so --pop-state libw.so liba.so libd.so", "libb.so liba.so libd.so ");
	check_needed("main.o --push-state --push-state --as-needed --pop-state libb.so --as-needed --pop-state liba.so libd.so", "libb.so liba.so libd.so ");

	/* A state that is never brought back is allowed. */
	check_needed("main.o --push-state --as-needed liba.so libb.so libd.so", "liba.so libd.so ");

	/* Nothing was kept. */
	run(&result, LK_OUTPUT_PIE, "main.o liba.so libd.so --pop-state");
	CHECK_I64(result.parsed, 0);
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "--pop-state without a --push-state") != NULL);
	release(&result);
}

/* The word -static means the whole output here, so it is refused between --push-state and --pop-state, where other linkers bring it back. */
static void
test_kind_in_state(void)
{
	static const struct {
		const char *arguments;
		int refused;
	} cases[] = {
		{ "--push-state -static --pop-state", 1 },
		{ "--push-state --push-state --pop-state -static --pop-state", 1 },
		{ "--push-state -static", 1 },
		{ "-static --push-state --pop-state", 0 },
		{ "--push-state --pop-state -static", 0 },
		{ "--push-state -Bstatic --pop-state", 0 },
		{ "-shared --push-state --as-needed -Bdynamic --pop-state", 0 },
		{ "--push-state -shared --pop-state", 0 }
	};
	const char *binary;
	char command[1024];
	char text[TEXT_MAX];
	FILE *pipe_file;
	size_t length;
	size_t index;
	int status;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;

	/* The input that is not there makes the other command lines fail in the link, with the status 1. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		CHECK(strlen(binary) + strlen(cases[index].arguments) + 64 < sizeof(command));
		sprintf(command, "'%s/ld' --target=%s %s nothing-here.o 2>&1", binary, target->name, cases[index].arguments);
		pipe_file = popen(command, "r");
		CHECK(pipe_file != NULL);
		if (pipe_file == NULL)
			return;
		length = fread(text, 1, sizeof(text) - 1U, pipe_file);
		text[length] = '\0';
		status = pclose(pipe_file);
		if (cases[index].refused != 0) {
			CHECK_I64((status >> 8) & 0xff, 2);
			CHECK(strstr(text, "after --push-state is not supported") != NULL);
		} else {
			CHECK_I64((status >> 8) & 0xff, 1);
			CHECK(strstr(text, "nothing-here.o: cannot read") != NULL);
		}
	}
}

/* Writes one of the assembled fixtures as the only member of an archive at path. */
static void
write_archive(
	const char *path,
	const char *text)
{
	struct zc_diag diag;
	struct zc_obj *object;
	struct zc_buf image;
	FILE *file;

	/* The member. */
	object = assemble(text);
	zc_diag_init(&diag, "as", stderr);
	zc_buf_init(&image);
	CHECK_I64(zc_elf_write_rel(object, &image, &diag), 0);

	/* The archive's first line, the member's header of 60 bytes, and the member padded to an even size. */
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		fprintf(file, "!<arch>\n%-16s%-12d%-6d%-6d%-8s%-10lu`\n", "member.o/", 0, 0, 0, "644", (unsigned long)image.length);
		CHECK_U64(fwrite(image.data, 1, image.length, file), image.length);
		if ((image.length & 1U) != 0)
			fputc('\n', file);
		fclose(file);
	}

	/* Frees the member. */
	zc_buf_free(&image);
	zc_obj_free(object);
	free(object);
}

/* Runs the ld program with the words for an output, keeps what it says in text, and returns its exit status.  A piped file, when not NULL, comes to it through a pipe on its standard input. */
static int
run_ld_piped(
	const char *binary,
	const char *piped,
	const char *arguments,
	const char *output,
	char *text)
{
	char command[4096];
	char feed[PATH_MAX_HERE + 16];
	FILE *pipe_file;
	size_t length;
	int status;

	/* The output of an earlier run must not be taken for this one's. */
	remove(output);
	feed[0] = '\0';
	if (piped != NULL)
		sprintf(feed, "cat '%s' | ", piped);
	CHECK(strlen(feed) + strlen(binary) + strlen(arguments) + strlen(output) + 64 < sizeof(command));
	sprintf(command, "%s'%s/ld' --target=%s %s -o '%s' 2>&1", feed, binary, target->name, arguments, output);
	pipe_file = popen(command, "r");
	CHECK(pipe_file != NULL);
	if (pipe_file == NULL)
		return -1;
	length = fread(text, 1, TEXT_MAX - 1U, pipe_file);
	text[length] = '\0';
	status = pclose(pipe_file);

	/* The exit status is above the low byte. */
	return (status >> 8) & 0xff;
}

/* Runs the ld program as run_ld_piped does, with nothing on its standard input. */
static int
run_ld(
	const char *binary,
	const char *arguments,
	const char *output,
	char *text)
{
	/* The way most tests run it. */
	return run_ld_piped(binary, NULL, arguments, output, text);
}

/* A shared object cannot stand after -Bstatic, by any of its names, until -Bdynamic or --pop-state. */
static void
test_archives_only(void)
{
	static const char *const refused[] = {
		"main.o -Bstatic liba.so -Bdynamic libd.so",
		"main.o --Bstatic liba.so libd.so",
		"main.o liba.so -dn libd.so",
		"main.o -non_shared liba.so libd.so",
		"main.o libd.so -Bdynamic -Bstatic liba.so",
		"main.o libd.so -Bstatic --push-state --pop-state liba.so",
		"main.o libd.so --push-state --push-state -Bstatic --push-state -Bdynamic --pop-state liba.so"
	};
	struct linked result;
	size_t index;

	/* An executable and a shared object both refuse it. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		run(&result, LK_OUTPUT_PIE, refused[index]);
		CHECK_I64(result.parsed, 0);
		CHECK_I64(result.status, -1);
		CHECK(strstr(result.message, "a shared object cannot stand after -Bstatic") != NULL);
		release(&result);
		run(&result, LK_OUTPUT_SHARED, refused[index]);
		CHECK_I64(result.status, -1);
		CHECK(strstr(result.message, "a shared object cannot stand after -Bstatic") != NULL);
		release(&result);
	}

	/* It may stand there again after the opposite word, and after the state before is back. */
	check_needed("main.o -Bstatic -Bdynamic liba.so libd.so", "liba.so libd.so ");
	check_needed("main.o -dn -dy liba.so libd.so", "liba.so libd.so ");
	check_needed("main.o -non_shared --call_shared liba.so libd.so", "liba.so libd.so ");
	check_needed("main.o --push-state -Bstatic --pop-state liba.so libd.so", "liba.so libd.so ");
	check_needed("main.o -Bstatic --push-state -Bdynamic liba.so libd.so --pop-state", "liba.so libd.so ");

	/* The other two choices are not touched. */
	check_needed("main.o --as-needed -Bstatic -Bdynamic libb.so liba.so libd.so", "liba.so libd.so ");
}

/* A relocatable output takes the archive of a library, wherever -r stands, and never its shared object. */
static void
test_library_of_relocatable(void)
{
	static const char *const lines[] = {
		"-r '%s' -L '%s' -lzccw%lu",
		"'%s' -L '%s' -lzccw%lu -r",
		"--relocatable '%s' -L '%s' -lzccw%lu",
		"-r -Bdynamic '%s' -L '%s' -lzccw%lu",
		"-Bdynamic -r '%s' -L '%s' -lzccw%lu",
		"-r '%s' -L '%s' --as-needed -lzccw%lu"
	};
	const char *binary;
	struct zc_diag diag;
	struct zc_obj *object;
	struct zc_obj joined;
	struct zc_buf image;
	char main_path[PATH_MAX_HERE];
	char shared_path[PATH_MAX_HERE];
	char archive_path[PATH_MAX_HERE];
	char output[PATH_MAX_HERE];
	char arguments[4096];
	char text[TEXT_MAX];
	uint32_t found;
	unsigned long process;
	size_t index;
	int status;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;

	/* An object that calls a, and a library that defines it in both forms. */
	process = (unsigned long)getpid();
	file_name(main_path, "lib-main.o");
	file_name(output, "lib-out");
	sprintf(shared_path, "%s/libzccw%lu.so", directory, process);
	sprintf(archive_path, "%s/libzccw%lu.a", directory, process);
	object = assemble(".text\n.globl _start\n_start:\nCALL a\n");
	zc_diag_init(&diag, "as", stderr);
	zc_buf_init(&image);
	CHECK_I64(zc_elf_write_rel(object, &image, &diag), 0);
	CHECK_I64(zc_file_write(main_path, image.data, image.length, 0644), 0);
	zc_buf_free(&image);
	zc_obj_free(object);
	free(object);
	write_archive(archive_path, ".text\n.globl a\n.type a,@function\na:\n");
	sprintf(arguments, "-shared --whole-archive '%s'", archive_path);
	CHECK_I64(run_ld(binary, arguments, shared_path, text), 0);

	/* The archive's member is joined, so its name is defined in the output. */
	for (index = 0; index < sizeof(lines) / sizeof(lines[0]); index++) {
		sprintf(arguments, lines[index], main_path, directory, process);
		status = run_ld(binary, arguments, output, text);
		CHECK_I64(status, 0);
		if (status != 0) {
			fprintf(stderr, "%s: %s: %s", target->name, arguments, text);
			continue;
		}
		zc_buf_init(&image);
		CHECK_I64(zc_file_read(output, &image), 0);
		zc_obj_init(&joined, NULL);
		CHECK_I64(zc_elf_read(image.data, image.length, output, target, &joined, &diag), 0);
		CHECK_U64(joined.elf_type, ZC_ET_REL);
		found = zc_obj_find_symbol(&joined, "a");
		CHECK(found != ZC_OBJ_NONE);
		if (found != ZC_OBJ_NONE)
			CHECK(zc_obj_symbol_at(&joined, found)->section != ZC_OBJ_UNDEF);
		zc_obj_free(&joined);
		zc_buf_free(&image);
	}

	/* An executable still takes the shared object, which leaves the name to the loader. */
	sprintf(arguments, "'%s' -L '%s' -lzccw%lu", main_path, directory, process);
	CHECK_I64(run_ld(binary, arguments, output, text), 0);
	zc_buf_init(&image);
	CHECK_I64(zc_file_read(output, &image), 0);
	zc_obj_init(&joined, NULL);
	CHECK_I64(zc_elf_read(image.data, image.length, output, target, &joined, &diag), 0);
	found = zc_obj_find_symbol(&joined, "a");
	CHECK(found != ZC_OBJ_NONE);
	if (found != ZC_OBJ_NONE)
		CHECK_U64(zc_obj_symbol_at(&joined, found)->section, ZC_OBJ_UNDEF);
	zc_obj_free(&joined);
	zc_buf_free(&image);

	/* A library that has only a shared object is not found, and the shared object named as a file is an error. */
	remove(archive_path);
	sprintf(arguments, "-r '%s' -L '%s' -lzccw%lu", main_path, directory, process);
	CHECK_I64(run_ld(binary, arguments, output, text), 1);
	CHECK(strstr(text, "cannot find -lzccw") != NULL);
	sprintf(arguments, "-r '%s' '%s'", main_path, shared_path);
	CHECK_I64(run_ld(binary, arguments, output, text), 1);
	CHECK(strstr(text, "cannot link a shared object into a relocatable output") != NULL);

	/* Removes the files. */
	remove(main_path);
	remove(shared_path);
	remove(output);
}

/* Writes an object and the archive and the shared object of a library x or y; the shared object is known as x.so or y.so. */
static void
write_library(
	const char *binary,
	const char *letter)
{
	char archive_path[PATH_MAX_HERE];
	char shared_path[PATH_MAX_HERE];
	char arguments[2048];
	char body[256];
	char text[TEXT_MAX];
	unsigned long process;
	int status;

	/* The archive defines one function, and the shared object is made of it. */
	process = (unsigned long)getpid();
	sprintf(archive_path, "%s/libzcc%s%lu.a", directory, letter, process);
	sprintf(shared_path, "%s/libzcc%s%lu.so", directory, letter, process);
	sprintf(body, ".text\n.globl %s\n.type %s,@function\n%s:\n", letter, letter, letter);
	write_archive(archive_path, body);
	sprintf(arguments, "-shared -soname %s.so --whole-archive '%s'", letter, archive_path);
	status = run_ld(binary, arguments, shared_path, text);
	CHECK_I64(status, 0);
}

/* Which file -l finds follows the last -Bstatic or -Bdynamic before it, and a line with -Bstatic only makes a static executable. */
static void
test_library_choice(void)
{
	static const struct {
		const char *words;	/* @m is the object and the directory, @x and @y are the libraries, @X the file of the shared object x, @a the files of both archives */
		unsigned type;		/* e_type: 1 (ET_REL), 2 (ET_EXEC) or 3 (ET_DYN) */
		const char *needed;
	} cases[] = {
		{ "@m @x @y", 3, "x.so y.so " },
		{ "@m -Bstatic @x -Bdynamic @y", 3, "y.so " },
		{ "@m @x -Bstatic @y", 3, "x.so " },
		{ "@m -dn @x -dy @y", 3, "y.so " },
		{ "@m -non_shared @x -call_shared @y", 3, "y.so " },
		{ "@m --Bstatic @x --Bdynamic @y", 3, "y.so " },
		{ "@m --push-state -Bstatic @x --pop-state @y", 3, "y.so " },
		{ "@m -Bstatic --push-state -Bdynamic @x --pop-state @y", 3, "x.so " },
		{ "-shared @m -Bstatic @x -Bdynamic @y", 3, "y.so " },
		{ "-pie @m -Bstatic @x @y", 3, "" },
		{ "-Bstatic @m @x @y -pie", 3, "" },
		{ "@m @x @y -Bstatic", 3, "x.so y.so " },
		{ "-Bstatic @m @x @y", 2, "" },
		{ "@m -Bstatic @x @y", 2, "" },
		{ "-static @m -Bdynamic @x @y", 2, "" },
		{ "@m -Bstatic --push-state -Bdynamic --push-state --pop-state --pop-state @x -Bdynamic @y", 3, "y.so " },
		{ "-shared @m -Bstatic @x @y", 3, "" },
		{ "-r @m -Bstatic @x @y", 1, "" },
		{ "@m @a", 3, "" },
		{ "@m @a -Bstatic", 2, "" },
		{ "@m @X -Bstatic @y", 3, "x.so " },
		{ "@m @X @a -Bstatic", 3, "x.so " },
		{ "@m -Bstatic --push-state -Bdynamic @X --pop-state @y", 3, "x.so " }
	};
	const char *binary;
	const char *cursor;
	struct linked result;
	struct zc_diag diag;
	struct zc_obj *object;
	struct zc_buf image;
	char main_path[PATH_MAX_HERE];
	char output[PATH_MAX_HERE];
	char path[PATH_MAX_HERE];
	char arguments[2048];
	char *place;
	unsigned long process;
	size_t index;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;

	/* An object that calls x and y, and the two libraries in both forms. */
	process = (unsigned long)getpid();
	file_name(main_path, "choice-main.o");
	file_name(output, "choice-out");
	object = assemble(".text\n.globl _start\n_start:\nCALL x\nCALL y\n");
	zc_diag_init(&diag, "as", stderr);
	zc_buf_init(&image);
	CHECK_I64(zc_elf_write_rel(object, &image, &diag), 0);
	CHECK_I64(zc_file_write(main_path, image.data, image.length, 0644), 0);
	zc_buf_free(&image);
	zc_obj_free(object);
	free(object);
	write_library(binary, "x");
	write_library(binary, "y");

	/* Each line. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		place = arguments;
		for (cursor = cases[index].words; *cursor != '\0'; cursor++) {
			if (*cursor != '@') {
				*place = *cursor;
				place++;
				continue;
			}
			cursor++;
			if (*cursor == 'm') {
				sprintf(place, "'%s' -L '%s'", main_path, directory);
			} else if (*cursor == 'X') {
				sprintf(place, "'%s/libzccx%lu.so'", directory, process);
			} else if (*cursor == 'a') {
				sprintf(place, "'%s/libzccx%lu.a' '%s/libzccy%lu.a'", directory, process, directory, process);
			} else {
				sprintf(place, "-lzcc%c%lu", *cursor, process);
			}
			place += strlen(place);
		}
		*place = '\0';

		/* The output says which files were taken. */
		memset(&result, 0, sizeof(result));
		result.status = run_ld(binary, arguments, output, result.message);
		CHECK_I64(result.status, 0);
		if (result.status != 0) {
			fprintf(stderr, "%s: %s: %s", target->name, cases[index].words, result.message);
			continue;
		}
		read_output(&result, output);
		if (result.bytes == NULL)
			continue;
		CHECK_U64(le(result.bytes + 0x10, 2), cases[index].type);
		if (cases[index].type == 3U) {
			read_needed(&result);
			CHECK_STR(result.needed, cases[index].needed);
		} else {
			CHECK(find_segment(&result, 2) == NULL);
		}
		release(&result);
	}

	/* A shared object named as a file after -Bstatic makes no executable that has a loader. */
	sprintf(arguments, "'%s' -L '%s' -Bstatic '%s/libzccx%lu.so' -lzccy%lu", main_path, directory, directory, process, process);
	CHECK_I64(run_ld(binary, arguments, output, result.message), 1);
	CHECK(strstr(result.message, "cannot link a shared object into a static executable") != NULL);

	/* An input that comes through a pipe can be read only once, so the choice of the kind leaves it to the link, before -Bstatic and after it. */
	sprintf(path, "%s/libzccx%lu.a", directory, process);
	sprintf(arguments, "'%s' /dev/stdin -L '%s' -Bstatic -lzccy%lu", main_path, directory, process);
	memset(&result, 0, sizeof(result));
	result.status = run_ld_piped(binary, path, arguments, output, result.message);
	CHECK_I64(result.status, 0);
	read_output(&result, output);
	if (result.bytes != NULL)
		CHECK_U64(le(result.bytes + 0x10, 2), 2);
	release(&result);
	sprintf(arguments, "'%s' -L '%s' -Bstatic /dev/stdin -lzccy%lu", main_path, directory, process);
	CHECK_I64(run_ld_piped(binary, path, arguments, output, result.message), 0);

	/* A shared object named with a colon is refused in the same place, and a library without an archive is not found. */
	sprintf(arguments, "'%s' -L '%s' -Bstatic -l:libzccx%lu.so -Bdynamic -lzccy%lu", main_path, directory, process, process);
	CHECK_I64(run_ld(binary, arguments, output, result.message), 1);
	CHECK(strstr(result.message, "a shared object cannot stand after -Bstatic") != NULL);
	sprintf(path, "%s/libzccx%lu.a", directory, process);
	remove(path);
	sprintf(arguments, "'%s' -L '%s' -Bstatic -lzccx%lu -Bdynamic -lzccy%lu", main_path, directory, process, process);
	CHECK_I64(run_ld(binary, arguments, output, result.message), 1);
	CHECK(strstr(result.message, "cannot find -lzccx") != NULL);

	/* Removes the files. */
	remove(main_path);
	sprintf(path, "%s/libzccx%lu.so", directory, process);
	remove(path);
	sprintf(path, "%s/libzccy%lu.so", directory, process);
	remove(path);
	sprintf(path, "%s/libzccy%lu.a", directory, process);
	remove(path);
}

/* A weak reference does not make a shared object needed, and stays a weak import when the object is dropped. */
static void
test_weak_reference(void)
{
	struct linked result;
	unsigned info;
	unsigned section;

	/* The object is dropped; the name is weak (binding 2) and undefined (st_shndx is 0). */
	run(&result, LK_OUTPUT_PIE, "weak.o --as-needed libw.so");
	CHECK_I64(result.status, 0);
	CHECK_STR(result.needed, "");
	if (result.bytes != NULL) {
		info = dynsym_info(&result, "w", &section);
		CHECK(info != ABSENT);
		CHECK_U64(info >> 4, ZC_STB_WEAK);
		CHECK_U64(section, 0);
	}
	release(&result);

	/* Named outside the word it is needed as before. */
	check_needed("weak.o libw.so", "libw.so ");
}

/* Links an executable or a shared object and checks an undefined name of its .dynsym: its binding, or ABSENT when the name must not be there. */
static void
check_import_of(
	enum lk_output_kind kind,
	const char *line,
	const char *name,
	unsigned binding)
{
	struct linked result;
	unsigned info;
	unsigned section;

	/* Links. */
	run(&result, kind, line);
	CHECK_I64(result.status, 0);
	if (result.bytes == NULL) {
		fprintf(stderr, "%s: %s: %s", target->name, line, result.message);
		return;
	}

	/* A name that is left out has no relocation for the loader; an import has one, and is undefined (st_shndx is 0). */
	info = dynsym_info(&result, name, &section);
	if (binding == ABSENT) {
		CHECK_U64(info, ABSENT);
		CHECK_U64(dynamic_relocations(&result, name), 0);
	} else {
		CHECK(info != ABSENT);
		CHECK_U64(info >> 4, binding);
		CHECK_U64(section, 0);
		CHECK(dynamic_relocations(&result, name) != 0);
	}
	release(&result);
}

/* Checks an undefined name of an executable's .dynsym. */
static void
check_import(
	const char *line,
	const char *name,
	unsigned binding)
{
	/* The kind of output most tests make. */
	check_import_of(LK_OUTPUT_PIE, line, name, binding);
}

/* An import has the binding of the references to it, whatever the binding of the definition. */
static void
test_import_binding(void)
{
	/* A name of a needed object with weak references only is weak: the program can start with an object that lacks it. */
	check_import("weak.o libw.so", "w", ZC_STB_WEAK);
	check_import("weak.o --as-needed libw.so", "w", ZC_STB_WEAK);

	/* One reference that is not weak makes it global, in either order. */
	check_needed("weak.o strong.o --as-needed libw.so", "libw.so ");
	check_import("weak.o strong.o --as-needed libw.so", "w", ZC_STB_GLOBAL);
	check_import("strong.o libw.so weak.o", "w", ZC_STB_GLOBAL);

	/* So it does for a definition that is weak. */
	check_import("keep.o libk.so", "k", ZC_STB_GLOBAL);
	check_import("keep.o --as-needed libk.so", "k", ZC_STB_GLOBAL);
}

/* A weak name that no input defines is left to the loader when a shared object is among the inputs, and is 0 without one. */
static void
test_undefined_weak(void)
{
	/* The data's pointer and the called function are both imports, also when the object is dropped. */
	check_import("small.o far.o liba.so", "faraway", ZC_STB_WEAK);
	check_import("small.o far.o liba.so", "farfn", ZC_STB_WEAK);
	check_import("small.o far.o --as-needed liba.so", "faraway", ZC_STB_WEAK);

	/* No other object can define it. */
	check_import("small.o far.o", "faraway", ABSENT);
	check_import("small.o far.o", "farfn", ABSENT);

	/* A name that is not visible to other modules is 0 in any case, and so is a thread-local one, which the loader would not take. */
	check_import("small.o secret.o liba.so", "secret", ABSENT);
	check_import("small.o secret.o liba.so", "guarded", ABSENT);
	check_import("small.o secret.o liba.so", "perthread", ABSENT);
}

/* A weak name that is not visible outside the output is 0 in a shared object and in an executable, even when a shared object among the inputs defines it; a reference that is not weak still needs a definition. */
static void
test_invisible_weak(void)
{
	static const char *const names[] = { "secret", "buried", "guarded" };
	struct linked result;
	size_t index;

	/* The three visibilities: no name for the loader and no relocation against it, with a definition elsewhere or without one. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		check_import_of(LK_OUTPUT_SHARED, "inside.o", names[index], ABSENT);
		check_import_of(LK_OUTPUT_SHARED, "inside.o liba.so", names[index], ABSENT);
		check_import_of(LK_OUTPUT_SHARED, "inside.o libsecret.so", names[index], ABSENT);
		check_import_of(LK_OUTPUT_SHARED, "libsecret.so inside.o", names[index], ABSENT);
		check_import("small.o inside.o libsecret.so", names[index], ABSENT);
		check_import("small.o inside.o --as-needed libsecret.so", names[index], ABSENT);
	}

	/* A shared object leaves a visible weak name to the loader as before. */
	check_import_of(LK_OUTPUT_SHARED, "far.o", "faraway", ZC_STB_WEAK);
	check_import_of(LK_OUTPUT_SHARED, "far.o", "farfn", ZC_STB_WEAK);

	/* The definition elsewhere does not make its object needed. */
	run(&result, LK_OUTPUT_SHARED, "inside.o --as-needed libsecret.so");
	CHECK_I64(result.status, 0);
	CHECK_STR(result.needed, "");
	release(&result);

	/* One reference that is not weak makes the missing definition an error. */
	run(&result, LK_OUTPUT_SHARED, "inside.o needs.o");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "hidden symbol `secret' is not defined") != NULL);
	release(&result);
}

/* A definition in a shared object does not satisfy a reference that is not weak to a name that is not visible outside the output. */
static void
test_invisible_strong(void)
{
	static const struct {
		const char *line;
		const char *object;	/* the object with the reference that is not weak */
		const char *name;
	} cases[] = {
		{ "small.o needs.o libsecret.so", "needs.o", "secret" },
		{ "libsecret.so small.o needs.o", "needs.o", "secret" },
		{ "small.o needsp.o libsecret.so", "needsp.o", "guarded" },
		{ "small.o needsi.o --as-needed libsecret.so", "needsi.o", "buried" },
		{ "small.o plain.o secret.o libsecret.so", "plain.o", "secret" },
		{ "small.o secret.o libsecret.so plain.o", "plain.o", "secret" }
	};
	struct linked result;
	char expected[128];
	size_t index;

	/* An executable and a shared object both miss the definition, whichever object asks for the visibility. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		run(&result, LK_OUTPUT_PIE, cases[index].line);
		CHECK_I64(result.status, -1);
		sprintf(expected, "%s: undefined reference to `%s'", cases[index].object, cases[index].name);
		CHECK(strstr(result.message, expected) != NULL);
		release(&result);
		run(&result, LK_OUTPUT_SHARED, cases[index].line);
		CHECK_I64(result.status, -1);
		sprintf(expected, "hidden symbol `%s' is not defined", cases[index].name);
		CHECK(strstr(result.message, expected) != NULL);
		release(&result);
	}

	/* A name that no relocation needs is no mistake, and no import. */
	check_import_of(LK_OUTPUT_SHARED, "unused.o libsecret.so", "secret", ABSENT);
	check_import("small.o unused.o libsecret.so", "secret", ABSENT);

	/* A visible name is found there as before. */
	check_import_of(LK_OUTPUT_SHARED, "plain.o libsecret.so", "secret", ZC_STB_GLOBAL);
	check_import("small.o plain.o libsecret.so", "secret", ZC_STB_GLOBAL);
}

/* An archive gives the definition of a name that is not visible outside the output, though a shared object has the name too. */
static void
test_invisible_archive(void)
{
	static const struct {
		const char *text;	/* the object that needs `secret' */
		const char *line;	/* the object, the shared object and the archive, as 1, 2 and 3 */
		unsigned defined;	/* 1 when the output has the archive's member */
	} cases[] = {
		{ ".text\n.globl _start\n_start:\n.hidden secret\nCALL secret\n", "123", 1 },
		{ ".text\n.globl _start\n_start:\n.hidden secret\nCALL secret\n", "132", 1 },
		{ ".text\n.globl _start\n_start:\n.protected secret\nCALL secret\n", "213", 1 },
		{ ".text\n.globl _start\n_start:\nCALL secret\n", "123", 0 },
		{ ".text\n.globl _start\n_start:\n.weak secret\n.hidden secret\nCALL secret\n", "123", 0 }
	};
	static const char *const kinds[] = { "-pie", "-shared" };
	const char *binary;
	const char *cursor;
	struct linked result;
	struct zc_diag diag;
	struct zc_obj *object;
	struct zc_buf image;
	char paths[3][PATH_MAX_HERE];
	char output[PATH_MAX_HERE];
	char arguments[2048];
	unsigned section;
	unsigned info;
	size_t index;
	size_t kind;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;

	/* The member has another name that is visible, which tells that it was taken. */
	file_name(paths[0], "invisible-main.o");
	file_name(paths[1], "libsecret.so");
	file_name(paths[2], "invisible.a");
	file_name(output, "invisible-out");
	write_archive(paths[2], ".text\n.globl secret\nsecret:\n.globl taken\ntaken:\n");
	zc_diag_init(&diag, "as", stderr);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		object = assemble(cases[index].text);
		zc_buf_init(&image);
		CHECK_I64(zc_elf_write_rel(object, &image, &diag), 0);
		CHECK_I64(zc_file_write(paths[0], image.data, image.length, 0644), 0);
		zc_buf_free(&image);
		zc_obj_free(object);
		free(object);

		/* An executable exports nothing by itself, so it is told to. */
		for (kind = 0; kind < 2; kind++) {
			sprintf(arguments, "%s -E", kinds[kind]);
			for (cursor = cases[index].line; *cursor != '\0'; cursor++)
				sprintf(arguments + strlen(arguments), " '%s'", paths[*cursor - '1']);
			memset(&result, 0, sizeof(result));
			result.status = run_ld(binary, arguments, output, result.message);
			CHECK_I64(result.status, 0);
			if (result.status != 0) {
				fprintf(stderr, "%s: %s: %s", target->name, arguments, result.message);
				continue;
			}
			read_output(&result, output);
			if (result.bytes == NULL)
				continue;
			info = dynsym_info(&result, "taken", &section);
			if (cases[index].defined != 0) {
				CHECK(info != ABSENT);
				CHECK(section != 0);
				CHECK_U64(dynamic_relocations(&result, "secret"), 0);
			} else {
				CHECK_U64(info, ABSENT);
			}
			release(&result);
		}
	}

	/* Removes the files. */
	remove(paths[0]);
	remove(paths[2]);
}

/*
 * Writes a file of the tests in their directory: an archive of one member for a name with ".a", the text itself for a
 * name with ".map", and an object for any other name.
 */
static void
write_input_file(
	const char *name,
	const char *text)
{
	struct zc_diag diag;
	struct zc_obj *object;
	struct zc_buf image;
	char path[PATH_MAX_HERE];
	const char *suffix;
	int status;

	/* Names the file in the directory of the tests. */
	file_name(path, name);

	/* An archive has the text's object as its only member. */
	suffix = strstr(name, ".a");
	if (suffix != NULL) {
		write_archive(path, text);
		return;
	}

	/* A version script is the text as it is. */
	suffix = strstr(name, ".map");
	if (suffix != NULL) {
		status = zc_file_write(path, text, strlen(text), 0644);
		CHECK_I64(status, 0);
		return;
	}

	/* Writes the object of the text. */
	object = assemble(text);
	zc_diag_init(&diag, "as", stderr);
	zc_buf_init(&image);
	status = zc_elf_write_rel(object, &image, &diag);
	CHECK_I64(status, 0);
	status = zc_file_write(path, image.data, image.length, 0644);
	CHECK_I64(status, 0);

	/* Frees the object. */
	zc_buf_free(&image);
	zc_obj_free(object);
	free(object);
}

/*
 * Of an archive and a shared object that both define a name, the one named first gives it: an archive is searched for
 * the strong references there are when a later shared object is read, and a reference that comes after the shared object
 * takes its definition.
 */
static void
test_library_order(void)
{
	/* The files, which the lines below name by one letter each: a small letter is an object, a capital an archive of one member, a digit a shared object. */
	static const struct {
		char letter;
		const char *name;
		const char *text;	/* NULL for a shared object, which make_shared_objects has made */
	} files[] = {
		{ 'm', "order-m.o", ".text\n.globl _start\n_start:\nCALL secret\n" },
		{ 's', "order-s.o", ".text\n.globl _start\n_start:\n" },
		{ 'g', "order-g.o", ".text\n.globl _start\n_start:\nCALL user\n" },
		{ 'w', "order-w.o", ".text\n.globl _start\n_start:\n.data\n.p2align 3\n.weak secret\n.quad secret\n" },
		{ 'r', "order-r.o", ".text\n.globl late\nlate:\nCALL secret\n" },
		{ 'd', "order-d.o", ".text\n.globl secret\n.type secret,@function\nsecret:\n" },
		{ 't', "order-t.o", ".text\n.globl taken\ntaken:\n" },
		{ 'k', "order-k.o", ".section .text.grp,\"axG\",@progbits,grp,comdat\n.weak grp\ngrp:\t.long 1\n" },
		{ 'l', "order-l.o", ".section .text.grp,\"axG\",@progbits,grp,comdat\n.weak grp\ngrp:\t.long 1\n.globl secret\nsecret:\t.long 2\n"
		    ".text\n.globl lost\nlost:\nCALL secret\n" },
		{ 'S', "order-S.a", ".text\n.globl secret\n.type secret,@function\nsecret:\n.globl taken\ntaken:\n" },
		{ 'U', "order-U.a", ".text\n.globl user\n.type user,@function\nuser:\nCALL secret\n" },
		{ '1', "libsecret.so", NULL },
		{ '2', "liba.so", NULL }
	};
	static const struct {
		const char *line;	/* the files by their letters; '+' is --as-needed */
		int status;		/* the exit status of ld */
		int defined;		/* 1 when the output has the archive's `secret', 0 when it imports the name */
		const char *expected;	/* the needed objects, or a part of what a failed link says */
	} cases[] = {
		{ "mS1", 0, 1, "libsecret.so " },
		{ "Sm1", 0, 1, "libsecret.so " },
		{ "gUS1", 0, 1, "libsecret.so " },
		{ "gSU1", 0, 1, "libsecret.so " },
		{ "wrS1", 0, 1, "libsecret.so " },
		{ "mS1S", 0, 1, "libsecret.so " },
		{ "S2m1", 0, 1, "liba.so libsecret.so " },
		{ "m2S1", 0, 1, "liba.so libsecret.so " },
		{ "m+S1", 0, 1, "" },
		{ "m2S", 0, 1, "liba.so " },
		{ "m1S", 0, 0, "libsecret.so " },
		{ "S1m", 0, 0, "libsecret.so " },
		{ "sS1r", 0, 0, "libsecret.so " },
		{ "gS1U", 0, 0, "libsecret.so " },
		{ "wS1", 0, 0, "libsecret.so " },
		{ "wS1r", 0, 0, "libsecret.so " },
		{ "m+1S", 0, 0, "libsecret.so " },
		{ "m1S1", 0, 0, "libsecret.so " },
		{ "mt1S", 0, 0, "libsecret.so " },
		{ "mS1d", 1, 0, "multiple definition of `secret'" },
		{ "mtS1", 1, 0, "multiple definition of `taken'" },
		{ "skl2S", 1, 0, "undefined reference to `secret'" }
	};
	static const char *const kinds[] = { "-pie", "-shared" };
	const char *binary;
	const char *cursor;
	const char *found;
	struct linked result;
	char path[PATH_MAX_HERE];
	char output[PATH_MAX_HERE];
	char arguments[2048];
	unsigned section;
	unsigned info;
	size_t index;
	size_t kind;
	size_t file;
	int defined;
	int differs;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;

	/* Writes the objects and the archives. */
	for (file = 0; file < sizeof(files) / sizeof(files[0]); file++) {
		/* A shared object is there already. */
		if (files[file].text == NULL)
			continue;

		/* An object, or an archive with the text as its only member. */
		write_input_file(files[file].name, files[file].text);
	}

	/* Links each line as an executable and as a shared object, with every name exported and every missing one an error. */
	file_name(output, "order-out");
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		for (kind = 0; kind < 2; kind++) {
			/* Puts the files of the line after the words of the kind. */
			sprintf(arguments, "%s -E -z defs", kinds[kind]);
			for (cursor = cases[index].line; *cursor != '\0'; cursor++) {
				/* The one word that stands between the files. */
				if (*cursor == '+') {
					strcat(arguments, " --as-needed");
					continue;
				}

				/* Finds the file of the letter. */
				for (file = 0; file < sizeof(files) / sizeof(files[0]); file++) {
					if (files[file].letter == *cursor)
						break;
				}
				CHECK(file < sizeof(files) / sizeof(files[0]));
				if (file == sizeof(files) / sizeof(files[0]))
					continue;
				file_name(path, files[file].name);
				sprintf(arguments + strlen(arguments), " '%s'", path);
			}

			/* Links, and keeps what ld says. */
			memset(&result, 0, sizeof(result));
			result.status = run_ld(binary, arguments, output, result.message);
			CHECK_I64(result.status, cases[index].status);
			if (result.status != cases[index].status) {
				fprintf(stderr, "%s: %s %s: %s", target->name, kinds[kind], cases[index].line, result.message);
				continue;
			}

			/* A link that fails says why. */
			if (cases[index].status != 0) {
				found = strstr(result.message, cases[index].expected);
				CHECK(found != NULL);
				continue;
			}

			/* Reads the needed objects and the dynamic symbol of the name from the output. */
			read_output(&result, output);
			if (result.bytes == NULL)
				continue;
			read_needed(&result);
			info = dynsym_info(&result, "secret", &section);
			CHECK(info != ABSENT);
			defined = 0;
			if (section != 0)
				defined = 1;

			/* The name is the archive's definition or an import, and the output needs the objects expected. */
			CHECK_I64(defined, cases[index].defined);
			CHECK_STR(result.needed, cases[index].expected);
			differs = strcmp(result.needed, cases[index].expected);
			if (differs != 0 || defined != cases[index].defined)
				fprintf(stderr, "%s: %s %s: defined %d, needed `%s'\n", target->name, kinds[kind], cases[index].line, defined, result.needed);
			release(&result);
		}
	}

	/* Removes the files made here; the shared objects stay for the other tests. */
	for (file = 0; file < sizeof(files) / sizeof(files[0]); file++) {
		if (files[file].text == NULL)
			continue;
		file_name(path, files[file].name);
		remove(path);
	}
}

/* Makes the undefined `secret' of a shared object's dynamic symbols ask for version 2, in its table of version numbers. */
static void
mark_secret_versioned(
	const char *path)
{
	struct zc_buf image;
	const unsigned char *header;
	const unsigned char *symbols;
	const unsigned char *string_header;
	const unsigned char *entry;
	const char *strings;
	unsigned char *bytes;
	uint64_t table;
	uint64_t offset;
	uint64_t type;
	uint64_t shndx;
	unsigned count;
	unsigned index;
	unsigned found;
	int status;
	int differs;

	/* Reads the whole file. */
	zc_buf_init(&image);
	status = zc_file_read(path, &image);
	CHECK_I64(status, 0);
	if (status != 0) {
		zc_buf_free(&image);
		return;
	}
	bytes = image.data;

	/* Finds the table of version numbers, the section of type SHT_GNU_versym; its sh_link names the dynamic symbols. */
	found = 0;
	table = le(bytes + 0x28, 8);
	count = (unsigned)le(bytes + 0x3c, 2);
	header = bytes;
	for (index = 1; index < count; index++) {
		header = bytes + table + (size_t)index * 64U;
		type = le(header + 4, 4);
		if (type == ZC_SHT_GNU_VERSYM)
			break;
	}
	CHECK(index < count);

	/* The dynamic symbols and their names. */
	symbols = bytes + table + (size_t)le(header + 0x28, 4) * 64U;
	string_header = bytes + table + (size_t)le(symbols + 0x28, 4) * 64U;
	strings = (const char *)bytes + le(string_header + 0x18, 8);

	/* The number of the undefined `secret' becomes 2, the first of a version. */
	for (offset = 0; offset < le(symbols + 0x20, 8); offset += SYM_SIZE) {
		entry = bytes + le(symbols + 0x18, 8) + offset;
		differs = strcmp(strings + le(entry, 4), "secret");
		shndx = le(entry + 6, 2);
		if (differs != 0 || shndx != 0)
			continue;
		bytes[le(header + 0x18, 8) + offset / SYM_SIZE * 2U] = 2;
		bytes[le(header + 0x18, 8) + offset / SYM_SIZE * 2U + 1U] = 0;
		found++;
	}
	CHECK_U64(found, 1);

	/* Writes the file back. */
	status = zc_file_write(path, image.data, image.length, 0644);
	CHECK_I64(status, 0);
	zc_buf_free(&image);
}

/*
 * Makes libasks.so: a shared object that refers to `secret' and asks for a version of it.  This linker writes no
 * version on a reference, so the number is set after the link, in the table a version script makes it write.
 */
static void
make_versioned_ask(
	const char *binary)
{
	char object[PATH_MAX_HERE];
	char map[PATH_MAX_HERE];
	char shared[PATH_MAX_HERE];
	char arguments[2048];
	char text[TEXT_MAX];
	int status;

	/* The object that calls the name, and the script that gives the output's own name a version. */
	write_input_file("rv.o", ".text\n.globl z\n.type z,@function\nz:\nCALL secret\n");
	write_input_file("rv.map", "RV1 { global: z; };\n");

	/* Links the shared object with the ld program, and marks its reference. */
	file_name(object, "rv.o");
	file_name(map, "rv.map");
	file_name(shared, "libasks.so");
	sprintf(arguments, "-shared -soname libasks.so --version-script '%s' '%s'", map, object);
	status = run_ld(binary, arguments, shared, text);
	CHECK_I64(status, 0);
	if (status == 0)
		mark_secret_versioned(shared);

	/* Removes the inputs; the shared object is removed with the test's files. */
	remove(object);
	remove(map);
}

/*
 * A reference that is not weak of a shared object to a name it does not define brings the member of an archive that
 * defines the name, unless it asks for a version of the name, and a weak one does not; the executable exports what was
 * brought, unless the definition is hidden.  So do the -u names and the entry symbol of the command line.
 */
static void
test_archive_wants(void)
{
	/* The files, by the words that name them below. */
	static const struct {
		const char *name;
		const char *text;	/* NULL for a shared object, which make_shared_objects or make_versioned_ask has made */
	} files[] = {
		{ "s.o", ".text\n.globl _start\n_start:\n" },
		{ "w.o", ".text\n.globl _start\n_start:\n.data\n.p2align 3\n.weak secret\n.quad secret\n" },
		{ "wh.o", ".text\n.globl _start\n_start:\n.data\n.p2align 3\n.weak secret\n.hidden secret\n.quad secret\n" },
		{ "v.o", ".data\n.p2align 3\n.weak secret\n.quad secret\n" },
		{ "d.o", ".text\n.globl secret\n.type secret,@function\nsecret:\n" },
		{ "H.a", ".text\n.globl secret\n.hidden secret\n.type secret,@function\nsecret:\n" },
		{ "C.a", ".comm secret,8,8\n" },
		{ "S.a", ".text\n.globl secret\n.type secret,@function\nsecret:\n" },
		{ "Z.a", ".text\n.globl secret\n.type secret,@function\nsecret:\nCALL lacking\n" },
		{ "SB.a", ".text\n.globl secret\n.type secret,@function\nsecret:\nCALL bar\n" },
		{ "P.a", ".text\n.globl secret\n.type secret,@function\nsecret:\nCALL helper\n" },
		{ "Q.a", ".text\n.globl helper\n.type helper,@function\nhelper:\n" },
		{ "n.o", ".text\n.globl other\nother:\n" },
		{ "E.a", ".text\n.globl _start\n_start:\n.globl secret\n.type secret,@function\nsecret:\n" },
		{ "T.a", ".text\n.globl _start\n_start:\nCALL secret\n" },
		{ "V.map", "{ local: secret; };\n" },
		{ "libwant.so", NULL },
		{ "libmaybe.so", NULL },
		{ "libsecret.so", NULL },
		{ "libbar.so", NULL },
		{ "libasks.so", NULL }
	};
	static const struct {
		const char *kinds;	/* "p" for -pie, "s" for -shared, or both */
		const char *words;
		int status;		/* the exit status of ld */
		int defined;		/* 1: .dynsym defines `secret'; 0: it imports it; -1: it does not have the name */
		const char *expected;	/* the needed objects, or a part of what a failed link says */
		const char *imported;	/* a name .dynsym has to import, or NULL */
		const char *linked;	/* a name .symtab has to define, or NULL */
	} cases[] = {
		{ "ps", "s.o libwant.so S.a", 0, 1, "libwant.so ", NULL, NULL },
		{ "ps", "s.o S.a libwant.so", 0, 1, "libwant.so ", NULL, NULL },
		{ "ps", "s.o libwant.so S.a libsecret.so", 0, 1, "libwant.so libsecret.so ", NULL, NULL },
		{ "ps", "s.o S.a libwant.so libsecret.so", 0, 1, "libwant.so libsecret.so ", NULL, NULL },
		{ "ps", "s.o libwant.so libsecret.so S.a", 0, -1, "libwant.so libsecret.so ", NULL, NULL },
		{ "ps", "s.o libmaybe.so S.a", 0, -1, "libmaybe.so ", NULL, NULL },
		{ "ps", "w.o libwant.so S.a", 0, 1, "libwant.so ", NULL, NULL },
		{ "ps", "w.o libmaybe.so S.a", 0, 0, "libmaybe.so ", NULL, NULL },
		{ "ps", "s.o --as-needed libwant.so S.a", 0, 1, "", NULL, NULL },
		{ "ps", "s.o --as-needed libsecret.so libwant.so", 0, -1, "", NULL, NULL },
		{ "ps", "s.o -z defs libwant.so", 0, -1, "libwant.so ", NULL, NULL },
		{ "ps", "s.o libwant.so S.a d.o", 0, 1, "libwant.so ", NULL, NULL },
		{ "ps", "s.o libwant.so S.a libsecret.so d.o", 1, 0, "multiple definition of `secret'", NULL, NULL },
		{ "ps", "s.o -z defs libwant.so Z.a", 1, 0, "undefined reference to `lacking'", NULL, NULL },
		{ "ps", "s.o libwant.so SB.a --as-needed libbar.so", 0, 1, "libwant.so libbar.so ", "bar", NULL },
		{ "ps", "s.o P.a libwant.so Q.a", 0, 1, "libwant.so ", NULL, NULL },
		{ "ps", "s.o libwant.so --whole-archive S.a --no-whole-archive S.a", 0, 1, "libwant.so ", NULL, NULL },
		{ "s", "s.o --version-script V.map libwant.so S.a", 0, -1, "libwant.so ", NULL, "secret" },
		{ "ps", "wh.o libsecret.so libwant.so S.a", 0, -1, "libsecret.so libwant.so ", NULL, "secret" },
		{ "ps", "s.o libwant.so H.a libsecret.so", 0, -1, "libwant.so libsecret.so ", NULL, "secret" },
		{ "ps", "s.o libwant.so C.a", 0, 1, "libwant.so ", NULL, NULL },
		{ "ps", "s.o libmaybe.so S.a libwant.so", 0, 1, "libmaybe.so libwant.so ", NULL, NULL },

		/* A reference that asks for a version takes no member; another one that asks for none does. */
		{ "ps", "s.o libasks.so S.a", 0, -1, "libasks.so ", NULL, NULL },
		{ "ps", "s.o libasks.so S.a libsecret.so", 0, -1, "libasks.so libsecret.so ", NULL, NULL },
		{ "ps", "s.o S.a libasks.so libsecret.so", 0, -1, "libasks.so libsecret.so ", NULL, NULL },
		{ "ps", "s.o libasks.so Z.a libsecret.so", 0, -1, "libasks.so libsecret.so ", NULL, NULL },
		{ "ps", "s.o libasks.so S.a libsecret.so d.o", 0, 1, "libasks.so libsecret.so ", NULL, NULL },
		{ "ps", "s.o libasks.so libwant.so S.a libsecret.so", 0, 1, "libasks.so libwant.so libsecret.so ", NULL, NULL },

		/* A -u name takes a member, keeps an --as-needed library and is no error when nothing defines it. */
		{ "ps", "-E s.o S.a", 0, -1, "", NULL, NULL },
		{ "ps", "-E -u secret s.o S.a", 0, 1, "", NULL, NULL },
		{ "ps", "-E -u secret -u secret s.o S.a", 0, 1, "", NULL, NULL },
		{ "ps", "-E s.o S.a -usecret", 0, 1, "", NULL, NULL },
		{ "ps", "-E --undefined=secret s.o S.a", 0, 1, "", NULL, NULL },
		{ "ps", "-E -u secret s.o S.a libsecret.so", 0, 1, "libsecret.so ", NULL, NULL },
		{ "ps", "-E -u secret s.o libsecret.so S.a", 0, -1, "libsecret.so ", NULL, NULL },
		{ "ps", "-E -u secret s.o --as-needed libsecret.so", 0, -1, "libsecret.so ", NULL, NULL },
		{ "ps", "-E -z defs -u secret s.o", 0, -1, "", NULL, NULL },
		{ "ps", "-E -z defs -u secret w.o", 1, 0, "undefined reference to `secret'", NULL, NULL },

		/* The error names the first object that refers to the name, not the library whose definition the object cannot use. */
		{ "p", "-u secret wh.o v.o libsecret.so", 1, 0, "wh.o: undefined reference to `secret'", NULL, NULL },

		/* The entry symbol takes a member; a shared object looks for the default one only when -e names it. */
		{ "p", "-E n.o E.a", 0, 1, "", NULL, "_start" },
		{ "s", "-E n.o E.a", 0, -1, "", NULL, NULL },
		{ "ps", "-E -e secret n.o S.a", 0, 1, "", NULL, NULL },
		{ "ps", "-E -e secret -e _start s.o S.a", 0, -1, "", NULL, NULL },
		{ "ps", "-E --entry=secret n.o S.a libsecret.so", 0, 1, "libsecret.so ", NULL, NULL },
		{ "p", "-E -e secret n.o libsecret.so S.a", 1, 0, "entry symbol `secret' not defined", NULL, NULL },
		{ "p", "-E n.o S.a", 1, 0, "entry symbol `_start' not defined", NULL, NULL }
	};
	static const char *const static_inputs[] = { "n.o", "T.a", "S.a" };
	const char *binary;
	const char *kind;
	const char *found;
	struct linked result;
	char path[PATH_MAX_HERE];
	char output[PATH_MAX_HERE];
	char words[TEXT_MAX];
	char arguments[2048];
	char *cursor;
	unsigned section;
	unsigned info;
	size_t index;
	size_t file;
	int defined;
	int differs;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;

	/* Writes the objects, the archives and the version script. */
	for (file = 0; file < sizeof(files) / sizeof(files[0]); file++) {
		/* A shared object is there already, or made below. */
		if (files[file].text == NULL)
			continue;

		/* The file of its name. */
		write_input_file(files[file].name, files[file].text);
	}

	/* The shared object whose reference asks for a version. */
	make_versioned_ask(binary);

	/* Links each line with the ld program, as the kinds of output it names. */
	file_name(output, "wants-out");
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		for (kind = cases[index].kinds; *kind != '\0'; kind++) {
			/* The word of the kind stands first. */
			if (*kind == 'p')
				strcpy(arguments, "-pie");
			else
				strcpy(arguments, "-shared");

			/* Puts each word after it, a file's name as the path of the file. */
			strcpy(words, cases[index].words);
			for (cursor = strtok(words, " "); cursor != NULL; cursor = strtok(NULL, " ")) {
				/* Finds the file the word names, if it names one. */
				for (file = 0; file < sizeof(files) / sizeof(files[0]); file++) {
					differs = strcmp(files[file].name, cursor);
					if (differs == 0)
						break;
				}

				/* Any other word is an option or its value. */
				if (file == sizeof(files) / sizeof(files[0])) {
					sprintf(arguments + strlen(arguments), " %s", cursor);
					continue;
				}

				/* A file is named by its path. */
				file_name(path, cursor);
				sprintf(arguments + strlen(arguments), " '%s'", path);
			}

			/* Links, and keeps what ld says. */
			memset(&result, 0, sizeof(result));
			result.status = run_ld(binary, arguments, output, result.message);
			CHECK_I64(result.status, cases[index].status);
			if (result.status != cases[index].status) {
				fprintf(stderr, "%s: %c %s: %s", target->name, *kind, cases[index].words, result.message);
				continue;
			}

			/* A link that fails says why. */
			if (cases[index].status != 0) {
				found = strstr(result.message, cases[index].expected);
				CHECK(found != NULL);
				continue;
			}

			/* Reads the needed objects and the dynamic symbol of the name from the output. */
			read_output(&result, output);
			if (result.bytes == NULL)
				continue;
			read_needed(&result);
			info = dynsym_info(&result, "secret", &section);
			defined = -1;
			if (info != ABSENT) {
				defined = 0;
				if (section != 0)
					defined = 1;
			}

			/* The name is the member's definition, an import or absent, and the output needs the objects expected. */
			CHECK_I64(defined, cases[index].defined);
			CHECK_STR(result.needed, cases[index].expected);
			differs = strcmp(result.needed, cases[index].expected);
			if (differs != 0 || defined != cases[index].defined)
				fprintf(stderr, "%s: %c %s: defined %d, needed `%s'\n", target->name, *kind, cases[index].words, defined, result.needed);

			/* A name the brought member refers to is imported. */
			if (cases[index].imported != NULL) {
				info = dynsym_info(&result, cases[index].imported, &section);
				CHECK(info != ABSENT);
				CHECK_U64(section, 0);
			}

			/* A member can be in the output although its name is not exported. */
			if (cases[index].linked != NULL) {
				info = symbol_info(&result, SECTION_SYMTAB, cases[index].linked, &section);
				CHECK(info != ABSENT);
				CHECK(section != 0);
			}

			/* Frees the output of this link. */
			release(&result);
		}
	}

	/* The default entry symbol of a static executable takes a member, which takes another one. */
	strcpy(arguments, "-static");
	for (index = 0; index < sizeof(static_inputs) / sizeof(static_inputs[0]); index++) {
		file_name(path, static_inputs[index]);
		sprintf(arguments + strlen(arguments), " '%s'", path);
	}
	memset(&result, 0, sizeof(result));
	result.status = run_ld(binary, arguments, output, result.message);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		read_output(&result, output);
		if (result.bytes != NULL) {
			info = symbol_info(&result, SECTION_SYMTAB, "_start", &section);
			CHECK(info != ABSENT);
			CHECK(section != 0);
			info = symbol_info(&result, SECTION_SYMTAB, "secret", &section);
			CHECK(info != ABSENT);
			CHECK(section != 0);
			release(&result);
		}
	}

	/* A relocatable output keeps a -u name that nothing defines as an undefined symbol. */
	file_name(path, "s.o");
	sprintf(arguments, "-r -u foo '%s'", path);
	memset(&result, 0, sizeof(result));
	result.status = run_ld(binary, arguments, output, result.message);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		read_output(&result, output);
		if (result.bytes != NULL) {
			info = symbol_info(&result, SECTION_SYMTAB, "foo", &section);
			CHECK(info != ABSENT);
			CHECK_U64(section, 0);
			release(&result);
		}
	}

	/* A -u name makes the weak import of a shared object a strong one. */
	file_name(path, "w.o");
	for (index = 0; index < 2; index++) {
		sprintf(arguments, "-shared %s'%s'", index == 0 ? "" : "-u secret ", path);
		memset(&result, 0, sizeof(result));
		result.status = run_ld(binary, arguments, output, result.message);
		CHECK_I64(result.status, 0);
		if (result.status != 0)
			continue;
		read_output(&result, output);
		if (result.bytes == NULL)
			continue;
		info = dynsym_info(&result, "secret", &section);
		CHECK(info != ABSENT);
		CHECK_U64(info >> 4, index == 0 ? ZC_STB_WEAK : ZC_STB_GLOBAL);
		release(&result);
	}

	/* Removes the files made here; the shared objects of make_shared_objects stay for the other tests. */
	for (file = 0; file < sizeof(files) / sizeof(files[0]); file++) {
		if (files[file].text == NULL)
			continue;
		file_name(path, files[file].name);
		remove(path);
	}
	file_name(path, "libasks.so");
	remove(path);
}

/* A strong name that only the dropped copy of a group defines is a name without a definition for the file that uses it. */
static void
test_dropped_definition(void)
{
	static const char *const hidden[] = {
		"small.o kept.o losth.o",
		"small.o kept.o losth.o libsecret.so",
		"libsecret.so small.o kept.o losth.o"
	};
	struct linked result;
	size_t index;

	/* Hidden, it is an error in any output, also when a shared object has the name. */
	for (index = 0; index < sizeof(hidden) / sizeof(hidden[0]); index++) {
		run(&result, LK_OUTPUT_PIE, hidden[index]);
		CHECK_I64(result.status, -1);
		CHECK(strstr(result.message, "losth.o: undefined reference to `secret'") != NULL);
		release(&result);
		run(&result, LK_OUTPUT_SHARED, hidden[index]);
		CHECK_I64(result.status, -1);
		CHECK(strstr(result.message, "hidden symbol `secret' is not defined") != NULL);
		release(&result);
	}
	run(&result, LK_OUTPUT_EXEC, "small.o kept.o lostv.o");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "lostv.o: undefined reference to `secret'") != NULL);
	release(&result);

	/* Visible, it is an import like any other: a shared object may leave it to the loader, and an executable needs an object that has it. */
	check_import_of(LK_OUTPUT_SHARED, "kept.o lostv.o", "secret", ZC_STB_GLOBAL);
	check_import("small.o kept.o lostv.o --as-needed libsecret.so", "secret", ZC_STB_GLOBAL);
	check_needed("small.o kept.o lostv.o --as-needed libsecret.so", "libsecret.so ");
	run(&result, LK_OUTPUT_PIE, "small.o kept.o lostv.o liba.so");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "lostv.o: undefined reference to `secret'") != NULL);
	release(&result);

	/* The visibility of a definition that was dropped holds for the name, so a strong reference elsewhere does not reach the shared object either. */
	check_import("small.o kept.o plain.o libsecret.so", "secret", ZC_STB_GLOBAL);
	run(&result, LK_OUTPUT_PIE, "small.o kept.o plain.o lostw.o libsecret.so");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "plain.o: undefined reference to `secret'") != NULL);
	release(&result);
	run(&result, LK_OUTPUT_SHARED, "kept.o plain.o lostw.o libsecret.so");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "hidden symbol `secret' is not defined") != NULL);
	release(&result);

	/* A weak name is 0 as before, and a name that no relocation needs is no mistake. */
	check_import_of(LK_OUTPUT_SHARED, "kept.o lostw.o", "secret", ABSENT);
	check_import("small.o kept.o lostw.o libsecret.so", "secret", ABSENT);
	check_import_of(LK_OUTPUT_SHARED, "kept.o lostu.o", "secret", ABSENT);

	/* When the copy that has the name is the kept one, or another object defines it, nothing is missing. */
	check_import_of(LK_OUTPUT_SHARED, "losth.o kept.o", "secret", ABSENT);
	check_needed("small.o kept.o losth.o secretdef.o --as-needed libsecret.so", "");
	check_needed("small.o secretdef.o kept.o losth.o --as-needed libsecret.so", "");
}

/* Writes the object of a fixture to a file at path. */
static void
write_fixture(
	const char *path,
	const char *name)
{
	struct zc_diag diag;
	struct zc_obj *object;
	struct zc_buf image;
	size_t index;

	/* The fixture. */
	index = 0;
	while (strcmp(fixtures[index].name, name) != 0)
		index++;

	/* Its object. */
	object = assemble(fixtures[index].text);
	zc_diag_init(&diag, "as", stderr);
	zc_buf_init(&image);
	CHECK_I64(zc_elf_write_rel(object, &image, &diag), 0);
	CHECK_I64(zc_file_write(path, image.data, image.length, 0644), 0);
	zc_buf_free(&image);
	zc_obj_free(object);
	free(object);
}

/* An archive does not give a definition that went with a dropped group; it gives one to a reference that is not weak. */
static void
test_dropped_archive(void)
{
	static const char *const names[] = { "small.o", "kept.o", "losth.o", "lostv.o", "plain.o" };
	static const struct {
		const char *line;	/* the objects by their place in names, and a for the archive */
		int status;
	} cases[] = {
		{ "012a", 1 },
		{ "0a12", 1 },
		{ "013a", 1 },
		{ "0124a", 0 },
		{ "0134a", 0 }
	};
	const char *binary;
	const char *cursor;
	char paths[5][PATH_MAX_HERE];
	char archive_path[PATH_MAX_HERE];
	char output[PATH_MAX_HERE];
	char name[64];
	char arguments[2048];
	char text[TEXT_MAX];
	size_t index;
	int status;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;

	/* The objects, and an archive with the name that the dropped copy had. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		sprintf(name, "dropped-%s", names[index]);
		file_name(paths[index], name);
		write_fixture(paths[index], names[index]);
	}
	file_name(archive_path, "dropped.a");
	file_name(output, "dropped-out");
	write_archive(archive_path, ".text\n.globl secret\n.type secret,@function\nsecret:\n");

	/* Each line, as a static executable. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		strcpy(arguments, "-static");
		for (cursor = cases[index].line; *cursor != '\0'; cursor++)
			sprintf(arguments + strlen(arguments), " '%s'", *cursor == 'a' ? archive_path : paths[*cursor - '0']);
		status = run_ld(binary, arguments, output, text);
		CHECK_I64(status, cases[index].status);
		if (cases[index].status != 0)
			CHECK(strstr(text, "undefined reference to `secret'") != NULL);
	}

	/* Removes the files. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++)
		remove(paths[index]);
	remove(archive_path);
	remove(output);
}

/* A unique name is as strong as a global one, and is written as one. */
static void
test_unique(void)
{
	static const char *const alone[] = {
		"small.o useonce.o unique1.o",
		"small.o useonce.o unique1.o unique2.o",
		"small.o useonce.o unique3.o",
		"small.o useonce.o unique3.o weakonce.o",
		"small.o useonce.o weakonce.o unique3.o"
	};
	static const char *const twice[] = {
		"small.o unique1.o unique3.o",
		"small.o unique3.o plainonce.o",
		"small.o plainonce.o unique3.o"
	};
	struct linked result;
	unsigned info;
	unsigned section;
	size_t index;

	/* One definition is left: the first of the same group, or the unique one beside a weak one. */
	for (index = 0; index < sizeof(alone) / sizeof(alone[0]); index++) {
		run(&result, LK_OUTPUT_SHARED, alone[index]);
		CHECK_I64(result.status, 0);
		if (result.bytes == NULL) {
			fprintf(stderr, "%s: %s: %s", target->name, alone[index], result.message);
			continue;
		}
		info = dynsym_info(&result, "once", &section);
		CHECK_U64(info, (ZC_STB_GLOBAL << 4) | ZC_STT_OBJECT);
		CHECK(section != 0);
		release(&result);
	}

	/* Two that no group makes one are an error, whatever the binding of the other. */
	for (index = 0; index < sizeof(twice) / sizeof(twice[0]); index++) {
		run(&result, LK_OUTPUT_PIE, twice[index]);
		CHECK_I64(result.status, -1);
		CHECK(strstr(result.message, "once") != NULL);
		CHECK(strstr(result.message, "binding") == NULL);
		release(&result);
	}

	/* A shared object satisfies a reference with one. */
	check_needed("small.o useonce.o --as-needed libunique.so", "libunique.so ");
	check_import_of(LK_OUTPUT_SHARED, "useonce.o libunique.so", "once", ZC_STB_GLOBAL);
}

/* The function that finds a thread-local variable is an import of an executable that has a loader, and an error in one that has none. */
static void
test_loader_name(void)
{
	struct linked result;

	/* The loader defines it, with a shared object among the inputs or without one. */
	check_import("small.o local.o", "__tls_get_addr", ZC_STB_GLOBAL);
	check_import("small.o local.o liba.so", "__tls_get_addr", ZC_STB_GLOBAL);

	/* A static executable has no loader. */
	run(&result, LK_OUTPUT_EXEC, "small.o local.o");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "undefined reference to `__tls_get_addr'") != NULL);
	release(&result);

	/* A reference that is not visible outside the output cannot be left to the loader, with a visible one beside it or not. */
	run(&result, LK_OUTPUT_PIE, "small.o hidden.o");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "hidden.o: undefined reference to `__tls_get_addr'") != NULL);
	release(&result);
	run(&result, LK_OUTPUT_PIE, "small.o local.o hidden.o liba.so");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "hidden.o: undefined reference to `__tls_get_addr'") != NULL);
	release(&result);
}

/* --no-undefined and -z defs make a shared object define what it uses; the last word decides. */
static void
test_no_undefined(void)
{
	static const char *const strict[] = {
		"one.o two.o --no-undefined",
		"one.o two.o -no-undefined",
		"one.o two.o -z defs",
		"one.o two.o -zdefs",
		"one.o two.o -z undefs -z defs",
		"one.o two.o -z defs --allow-shlib-undefined"
	};
	static const char *const lenient[] = {
		"one.o two.o",
		"one.o two.o -z undefs",
		"one.o two.o -z defs -z undefs",
		"one.o two.o --no-undefined -z undefs",
		"maybe.o --no-undefined",
		"local.o --no-undefined"
	};
	struct linked result;
	size_t index;

	/* Each object that uses a missing name is named with it. */
	for (index = 0; index < sizeof(strict) / sizeof(strict[0]); index++) {
		run(&result, LK_OUTPUT_SHARED, strict[index]);
		CHECK_I64(result.parsed, 0);
		CHECK_I64(result.status, -1);
		CHECK(strstr(result.message, "one.o: undefined reference to `gone'") != NULL);
		CHECK(strstr(result.message, "two.o: undefined reference to `gone'") != NULL);
		CHECK(strstr(result.message, "one.o: undefined reference to `lost'") != NULL);
		CHECK(strstr(result.message, "two.o: undefined reference to `lost'") == NULL);
		release(&result);
	}

	/* A name may be left to the loader without the word, when the reference is weak, and when the loader itself has it. */
	for (index = 0; index < sizeof(lenient) / sizeof(lenient[0]); index++) {
		run(&result, LK_OUTPUT_SHARED, lenient[index]);
		CHECK_I64(result.status, 0);
		release(&result);
	}

	/* An object with two entries for the name, the first of them weak, still needs it, in an executable too. */
	run(&result, LK_OUTPUT_SHARED, "twice.o --no-undefined");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "twice.o: undefined reference to `gone'") != NULL);
	release(&result);
	run(&result, LK_OUTPUT_PIE, "small.o twice.o");
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "twice.o: undefined reference to `gone'") != NULL);
	release(&result);

	/* A shared object that has the name satisfies it, and is needed for it. */
	run(&result, LK_OUTPUT_SHARED, "main.o --no-undefined --as-needed libb.so liba.so libd.so");
	CHECK_I64(result.status, 0);
	CHECK_STR(result.needed, "liba.so libd.so ");
	release(&result);

	/* An executable has to define its names whatever the word says, and a relocatable output never. */
	run(&result, LK_OUTPUT_PIE, "main.o liba.so -z undefs");
	CHECK_I64(result.parsed, 0);
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "main.o: undefined reference to `d'") != NULL);
	release(&result);
}

/* --fatal-warnings makes a warning of the link an error that leaves no output. */
static void
test_fatal_warnings(void)
{
	struct linked result;

	/* The common symbol that is larger than the definition is a warning. */
	run(&result, LK_OUTPUT_PIE, "small.o large.o");
	CHECK_I64(result.status, 0);
	CHECK(strstr(result.message, "warning: ") != NULL);
	release(&result);

	/* The same link fails under the word, and not when the opposite word follows. */
	run(&result, LK_OUTPUT_PIE, "small.o large.o --fatal-warnings");
	CHECK_I64(result.parsed, 0);
	CHECK_I64(result.status, -1);
	CHECK(strstr(result.message, "larger than its definition") != NULL);
	release(&result);
	run(&result, LK_OUTPUT_PIE, "small.o large.o --fatal-warnings --no-fatal-warnings");
	CHECK_I64(result.status, 0);
	release(&result);

	/* A link without a warning is not touched. */
	run(&result, LK_OUTPUT_PIE, "small.o --fatal-warnings");
	CHECK_I64(result.status, 0);
	release(&result);
}

/* Links twice and checks that the second command line, too, is read and gives the bytes of the first. */
static void
check_same(
	const char *line,
	const char *other_line)
{
	struct linked first;
	struct linked second;

	/* Both links work and write the same file. */
	run(&first, LK_OUTPUT_PIE, line);
	run(&second, LK_OUTPUT_PIE, other_line);
	CHECK_I64(first.status, 0);
	CHECK_I64(second.status, 0);
	CHECK_U64(second.size, first.size);
	if (first.bytes != NULL && second.bytes != NULL && first.size == second.size)
		CHECK(memcmp(first.bytes, second.bytes, first.size) == 0);
	release(&first);
	release(&second);
}

/* -O with a number changes nothing, -O with anything else is refused, and -export-dynamic is --export-dynamic. */
static void
test_level_and_export(void)
{
	static const char *const refused[] = { "small.o -Os", "small.o -O1x", "small.o -O", "small.o -O-1", "small.o --O1" };
	struct linked result;
	size_t index;
	unsigned section;

	/* Every level. */
	check_same("small.o", "small.o -O0");
	check_same("small.o", "-O1 small.o");
	check_same("small.o", "small.o -O3");
	check_same("small.o", "-O 2 small.o");

	/* A level that is not a number. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		run(&result, LK_OUTPUT_PIE, refused[index]);
		CHECK_I64(result.parsed, -1);
		release(&result);
	}

	/* The export of an executable's names. */
	check_same("small.o --export-dynamic", "small.o -export-dynamic");
	check_same("small.o --export-dynamic", "small.o -E");
	run(&result, LK_OUTPUT_PIE, "small.o -export-dynamic");
	CHECK_I64(result.status, 0);
	if (result.bytes != NULL)
		CHECK(dynsym_info(&result, "x", &section) != ABSENT);
	release(&result);
}

/* The directories of every -rpath and -R are joined in the order given, and the program frees what it made. */
static void
test_runpath(void)
{
	static const struct {
		const char *arguments;
		const char *runpath;
	} cases[] = {
		{ "-rpath /one", "/one" },
		{ "-rpath /one -R /two", "/one:/two" },
		{ "-R /one -rpath=/two -rpath /three", "/one:/two:/three" },
		{ "-R/one --rpath /two --rpath=/three -R/four", "/one:/two:/three:/four" }
	};
	struct lk_options options;
	struct zc_vec inputs;
	struct zc_diag diag;
	const char *binary;
	char copy[256];
	char arguments[2048];
	char main_path[PATH_MAX_HERE];
	char output[PATH_MAX_HERE];
	char text[TEXT_MAX];
	char *words[WORDS_MAX];
	char *cursor;
	struct zc_obj *object;
	struct zc_buf image;
	size_t count;
	size_t position;
	size_t index;
	int status;

	/* The option reader. */
	zc_diag_init(&diag, "ld", stderr);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		strcpy(copy, cases[index].arguments);
		count = 0;
		for (cursor = strtok(copy, " "); cursor != NULL; cursor = strtok(NULL, " ")) {
			words[count] = cursor;
			count++;
		}
		lk_options_init(&options, target);
		zc_vec_init(&inputs, sizeof(struct lk_input));
		position = 0;
		while (position < count) {
			status = lk_options_parse_word(&options, &inputs, words, count, &position, &diag);
			CHECK_I64(status, 0);
			if (status != 0)
				break;
		}
		CHECK_U64(position, count);
		CHECK_STR(options.runpath, cases[index].runpath);
		lk_options_free(&options);
		zc_vec_free(&inputs);
	}

	/* The program, which under a leak checker fails when a string is left. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;
	file_name(main_path, "runpath-main.o");
	file_name(output, "runpath-out");
	object = assemble(".text\n.globl _start\n_start:\n");
	zc_buf_init(&image);
	CHECK_I64(zc_elf_write_rel(object, &image, &diag), 0);
	CHECK_I64(zc_file_write(main_path, image.data, image.length, 0644), 0);
	zc_buf_free(&image);
	zc_obj_free(object);
	free(object);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		sprintf(arguments, "'%s' %s", main_path, cases[index].arguments);
		status = run_ld(binary, arguments, output, text);
		CHECK_I64(status, 0);
		CHECK_STR(text, "");
	}

	/* Removes the files. */
	remove(main_path);
	remove(output);
}

/* Returns st_value of a global symbol in .symtab, or 0 if not found. */
static uint64_t
symtab_value(
	const unsigned char *bytes,
	const char *name)
{
	const unsigned char *header;
	const unsigned char *string_header;
	const unsigned char *entry;
	const char *strings;
	uint64_t table;
	unsigned count;
	unsigned index;

	/* Finds .symtab (type 2). */
	table = le(bytes + 0x28, 8);
	count = (unsigned)le(bytes + 0x3c, 2);
	header = NULL;
	for (index = 1; index < count; index++) {
		header = bytes + table + (size_t)index * 64U;
		if (le(header + 4, 4) == SECTION_SYMTAB)
			break;
	}
	if (index >= count)
		return 0;

	/* Searches for the named global symbol. */
	string_header = bytes + table + (size_t)le(header + 0x28, 4) * 64U;
	strings = (const char *)bytes + le(string_header + 0x18, 8);
	count = (unsigned)(le(header + 0x20, 8) / SYM_SIZE);
	for (index = 1; index < count; index++) {
		entry = bytes + le(header + 0x18, 8) + (size_t)index * SYM_SIZE;
		if ((entry[4] >> 4) == 0)
			continue;
		if (strcmp(strings + le(entry, 4), name) == 0)
			return le(entry + 8, 8);
	}

	/* Not found. */
	return 0;
}

/* Reads a 64-bit little-endian word stored at a virtual address in the output ELF. */
static uint64_t
read_vaddr64(
	const unsigned char *bytes,
	uint64_t vaddr)
{
	const unsigned char *header;
	uint64_t table;
	uint64_t sh_addr;
	uint64_t sh_offset;
	uint64_t sh_size;
	unsigned count;
	unsigned index;

	/* Finds the section containing vaddr and reads the 8 bytes from its file image. */
	table = le(bytes + 0x28, 8);
	count = (unsigned)le(bytes + 0x3c, 2);
	for (index = 1; index < count; index++) {
		header = bytes + table + (size_t)index * 64U;
		if (le(header + 4, 4) == 8U)
			continue;
		sh_addr = le(header + 0x10, 8);
		sh_offset = le(header + 0x18, 8);
		sh_size = le(header + 0x20, 8);
		if (vaddr >= sh_addr && vaddr + 8U <= sh_addr + sh_size)
			return le(bytes + sh_offset + (vaddr - sh_addr), 8);
	}

	/* Address not covered by any allocated file section. */
	return 0;
}

/* Tests --wrap=SYMBOL and --wrap SYMBOL redirection and negative guard cases. */
static void
test_wrap(void)
{
	struct lk_options options;
	struct zc_vec inputs;
	struct zc_diag diag;
	struct zc_buf file_bytes;
	const char *binary;
	char *bad_empty[1];
	char *bad_missing[1];
	char def_path[PATH_MAX_HERE];
	char wrap_path[PATH_MAX_HERE];
	char caller_path[PATH_MAX_HERE];
	char loc_path[PATH_MAX_HERE];
	char output[PATH_MAX_HERE];
	char arguments[4096];
	char text[TEXT_MAX];
	uint64_t addr_foo;
	uint64_t addr_wrap_foo;
	uint64_t addr_other;
	uint64_t addr_real_other;
	uint64_t addr_loc_target;
	uint64_t ptr_caller;
	uint64_t ptr_wrap;
	uint64_t ptr_real;
	uint64_t ptr_same;
	uint64_t ptr_loc;
	uint64_t ptr_other;
	uint64_t ptr_real_other;
	FILE *sink;
	size_t position;
	int status;

	/* Rejects empty and missing --wrap arguments. */
	sink = tmpfile();
	CHECK(sink != NULL);
	zc_diag_init(&diag, "ld", sink);
	lk_options_init(&options, target);
	zc_vec_init(&inputs, sizeof(struct lk_input));
	bad_empty[0] = "--wrap=";
	position = 0;
	status = lk_options_parse_word(&options, &inputs, bad_empty, 1, &position, &diag);
	CHECK_I64(status, -1);
	bad_missing[0] = "--wrap";
	position = 0;
	status = lk_options_parse_word(&options, &inputs, bad_missing, 1, &position, &diag);
	CHECK_I64(status, -1);
	lk_options_free(&options);
	zc_vec_free(&inputs);
	fclose(sink);

	/* Builds four objects exercising positive wrap cases and three negative guard cases. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;
	file_name(def_path, "wrap-def.o");
	file_name(wrap_path, "wrap-impl.o");
	file_name(caller_path, "wrap-caller.o");
	file_name(loc_path, "wrap-loc.o");
	file_name(output, "wrap-out");

	/* def.o: defines global foo, other, __real_other, and a same-object reference to foo. */
	write_input_file("wrap-def.o",
		".data\n.p2align 3\n"
		".globl foo\nfoo:\t.quad 10\n"
		".globl other\nother:\t.quad 20\n"
		".globl __real_other\n__real_other:\t.quad 30\n"
		".globl ref_same\nref_same:\t.quad foo\n");

	/* wrap.o: defines __wrap_foo and references __real_foo, other, and __real_other. */
	write_input_file("wrap-impl.o",
		".data\n.p2align 3\n"
		".globl __wrap_foo\n__wrap_foo:\t.quad 11\n"
		".globl ref_real\nref_real:\t.quad __real_foo\n"
		".globl ref_other\nref_other:\t.quad other\n"
		".globl ref_real_other\nref_real_other:\t.quad __real_other\n");

	/* caller.o: entry _start, undefined reference to foo and direct reference to __wrap_foo. */
	write_input_file("wrap-caller.o",
		".text\n.globl _start\n_start:\n.long 0\n"
		".data\n.p2align 3\n"
		".globl ref_caller\nref_caller:\t.quad foo\n"
		".globl ref_wrap\nref_wrap:\t.quad __wrap_foo\n");

	/* loc.o: defines a file-local symbol named foo and references it; must not be wrapped. */
	write_input_file("wrap-loc.o",
		".data\n.p2align 3\n"
		".globl loc_target\nloc_target:\n"
		"foo:\t.quad 77\n"
		".globl ref_loc\nref_loc:\t.quad foo\n");

	/* Links with --wrap foo (two-word form) and -static. */
	sprintf(arguments, "-static --wrap foo '%s' '%s' '%s' '%s'", def_path, wrap_path, caller_path, loc_path);
	status = run_ld(binary, arguments, output, text);
	CHECK_I64(status, 0);
	CHECK_STR(text, "");

	/* Reads the linked binary and checks every resolved pointer. */
	zc_buf_init(&file_bytes);
	status = zc_file_read(output, &file_bytes);
	CHECK_I64(status, 0);
	if (status == 0) {
		addr_foo = symtab_value(file_bytes.data, "foo");
		addr_wrap_foo = symtab_value(file_bytes.data, "__wrap_foo");
		addr_other = symtab_value(file_bytes.data, "other");
		addr_real_other = symtab_value(file_bytes.data, "__real_other");
		addr_loc_target = symtab_value(file_bytes.data, "loc_target");
		CHECK(addr_foo != 0);
		CHECK(addr_wrap_foo != 0);
		CHECK(addr_foo != addr_wrap_foo);

		/* Undefined reference to foo -> __wrap_foo; __real_foo -> foo. */
		ptr_caller = read_vaddr64(file_bytes.data, symtab_value(file_bytes.data, "ref_caller"));
		ptr_wrap = read_vaddr64(file_bytes.data, symtab_value(file_bytes.data, "ref_wrap"));
		ptr_real = read_vaddr64(file_bytes.data, symtab_value(file_bytes.data, "ref_real"));
		CHECK_U64(ptr_caller, addr_wrap_foo);
		CHECK_U64(ptr_wrap, addr_wrap_foo);
		CHECK_U64(ptr_real, addr_foo);

		/* Guard 1: same-object reference to foo stays bound to foo. */
		ptr_same = read_vaddr64(file_bytes.data, symtab_value(file_bytes.data, "ref_same"));
		CHECK_U64(ptr_same, addr_foo);

		/* Guard 2: local symbol named foo is not wrapped. */
		ptr_loc = read_vaddr64(file_bytes.data, symtab_value(file_bytes.data, "ref_loc"));
		CHECK_U64(ptr_loc, addr_loc_target);

		/* Guard 3: non-wrapped symbols and __real_other are untouched. */
		ptr_other = read_vaddr64(file_bytes.data, symtab_value(file_bytes.data, "ref_other"));
		ptr_real_other = read_vaddr64(file_bytes.data, symtab_value(file_bytes.data, "ref_real_other"));
		CHECK_U64(ptr_other, addr_other);
		CHECK_U64(ptr_real_other, addr_real_other);
	}
	zc_buf_free(&file_bytes);

	/* Also checks the --wrap=foo single-word form. */
	sprintf(arguments, "-static --wrap=foo '%s' '%s' '%s' '%s'", def_path, wrap_path, caller_path, loc_path);
	status = run_ld(binary, arguments, output, text);
	CHECK_I64(status, 0);
	CHECK_STR(text, "");

	/* Cleans up the test files. */
	remove(def_path);
	remove(wrap_path);
	remove(caller_path);
	remove(loc_path);
	remove(output);
}

/* Tests that a PIE rejects a hidden definition referenced strongly by a needed shared object, with negative guards. */
static void
test_hidden_referenced_by_shared(void)
{
	const char *binary;
	char lib_strong_obj[PATH_MAX_HERE];
	char lib_strong_so[PATH_MAX_HERE];
	char lib_weak_obj[PATH_MAX_HERE];
	char lib_weak_so[PATH_MAX_HERE];
	char def_hidden_path[PATH_MAX_HERE];
	char def_protected_path[PATH_MAX_HERE];
	char use_obj_path[PATH_MAX_HERE];
	char main_unused_path[PATH_MAX_HERE];
	char output[PATH_MAX_HERE];
	char arguments[4096];
	char text[TEXT_MAX];
	int status;

	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;

	file_name(lib_strong_obj, "hds-lib-strong.o");
	file_name(lib_strong_so, "hds-lib-strong.so");
	file_name(lib_weak_obj, "hds-lib-weak.o");
	file_name(lib_weak_so, "hds-lib-weak.so");
	file_name(def_hidden_path, "hds-def-hidden.o");
	file_name(def_protected_path, "hds-def-protected.o");
	file_name(use_obj_path, "hds-use-obj.o");
	file_name(main_unused_path, "hds-main-unused.o");
	file_name(output, "hds-out");

	/* Shared library with a strong undefined reference to hsym. */
	write_input_file("hds-lib-strong.o",
		".text\n.globl lib_entry\nlib_entry:\nCALL hsym\n");
	sprintf(arguments, "-shared '%s'", lib_strong_obj);
	status = run_ld(binary, arguments, lib_strong_so, text);
	CHECK_I64(status, 0);

	/* Shared library with a weak undefined reference to hsym. */
	write_input_file("hds-lib-weak.o",
		".text\n.globl lib_weak_entry\nlib_weak_entry:\n.data\n.p2align 3\n.weak hsym\n.quad hsym\n");
	sprintf(arguments, "-shared '%s'", lib_weak_obj);
	status = run_ld(binary, arguments, lib_weak_so, text);
	CHECK_I64(status, 0);

	/* Object defining _start (calling lib_entry) and hidden hsym. */
	write_input_file("hds-def-hidden.o",
		".text\n.globl _start\n_start:\nCALL lib_entry\n"
		".globl hsym\n.hidden hsym\nhsym:\n.long 0\n");

	/* Object defining _start (calling lib_entry) and protected hsym. */
	write_input_file("hds-def-protected.o",
		".text\n.globl _start\n_start:\nCALL lib_entry\n"
		".globl hsym\n.protected hsym\nhsym:\n.long 0\n");

	/* Another object referencing hsym directly (same-output object reference). */
	write_input_file("hds-use-obj.o",
		".text\n.globl use_hsym\nuse_hsym:\nCALL hsym\n");

	/* Object defining _start (not calling lib_entry) and hidden hsym. */
	write_input_file("hds-main-unused.o",
		".text\n.globl _start\n_start:\n.long 0\n"
		".globl hsym\n.hidden hsym\nhsym:\n.long 0\n");

	/* Target case: PIE with hidden hsym and needed DSO strongly referencing hsym must fail. */
	sprintf(arguments, "-pie '%s' '%s'", def_hidden_path, lib_strong_so);
	status = run_ld(binary, arguments, output, text);
	CHECK(status != 0);
	CHECK(strstr(text, "hidden symbol `hsym'") != NULL);

	/* Guard 1: -shared with hidden hsym and DSO referencing hsym succeeds (matches GNU ld and lld). */
	sprintf(arguments, "-shared '%s' '%s'", def_hidden_path, lib_strong_so);
	status = run_ld(binary, arguments, output, text);
	CHECK_I64(status, 0);

	/* Guard 2: PIE with weak DSO reference, or --as-needed unneeded DSO, succeeds. */
	sprintf(arguments, "-pie '%s' '%s'", main_unused_path, lib_weak_so);
	status = run_ld(binary, arguments, output, text);
	CHECK_I64(status, 0);
	sprintf(arguments, "-pie '%s' --as-needed '%s'", main_unused_path, lib_strong_so);
	status = run_ld(binary, arguments, output, text);
	CHECK_I64(status, 0);

	/* Guard 3: PIE with protected hsym + DSO succeeds, and same-output object reference to hidden hsym succeeds. */
	sprintf(arguments, "-pie '%s' '%s'", def_protected_path, lib_strong_so);
	status = run_ld(binary, arguments, output, text);
	CHECK_I64(status, 0);
	sprintf(arguments, "-static '%s' '%s'", main_unused_path, use_obj_path);
	status = run_ld(binary, arguments, output, text);
	CHECK_I64(status, 0);

	/* Cleans up the test files. */
	remove(lib_strong_obj);
	remove(lib_strong_so);
	remove(lib_weak_obj);
	remove(lib_weak_so);
	remove(def_hidden_path);
	remove(def_protected_path);
	remove(use_obj_path);
	remove(main_unused_path);
	remove(output);
}

int
main(void)
{
	static const struct zc_target *const targets[] = { &zc_target_x86_64, &zc_target_arm64, &zc_target_riscv64 };
	const char *temporary;
	size_t index;
	int status;

	/* The files of the tests are in the temporary directory and named after the process. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	sprintf(directory, "%.200s", temporary);

	/* Runs the tests for each target. */
	for (index = 0; index < sizeof(targets) / sizeof(targets[0]); index++) {
		target = targets[index];
		make_shared_objects();
		make_unique_objects();
		test_as_needed();
		test_states();
		test_kind_in_state();
		test_archives_only();
		test_library_choice();
		test_library_of_relocatable();
		test_weak_reference();
		test_import_binding();
		test_undefined_weak();
		test_invisible_weak();
		test_invisible_strong();
		test_invisible_archive();
		test_library_order();
		test_archive_wants();
		test_dropped_definition();
		test_dropped_archive();
		test_unique();
		test_loader_name();
		test_no_undefined();
		test_fatal_warnings();
		test_level_and_export();
		test_runpath();
		test_wrap();
		test_hidden_referenced_by_shared();
		remove_fixture_files();
	}

	/* The summary line the runner reads. */
	status = check_report("test_ld_words");
	return status;
}
