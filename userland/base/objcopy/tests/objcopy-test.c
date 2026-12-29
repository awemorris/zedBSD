/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the conversion parts of the objcopy command.
 *
 * usage: objcopy-test FIXTURE-DIRECTORY
 *        objcopy-test --check FILE
 *
 * The directory holds the assembled fixtures.  Every expected value below is
 * written by hand from the fixture sources (the .s files of tests/fixtures) or from the
 * bytes the test lays out itself; none of them is copied from the output of
 * the code under test.  The last line printed is "checks N".
 *
 * With --check the program only tests that FILE is an ELF file whose section
 * links, section infos, symbols and relocations all point at things that
 * exist, and exits with 0 when it is.
 */

#include "userland/base/objcopy/objcopy.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many checks have been made so far. */
static unsigned long check_count;

/* How many checks have failed so far. */
static unsigned long failure_count;

/*
 * The state of the random number generator of the random test.  It starts at
 * a fixed value, so every run damages the same bytes.
 */
static unsigned long random_state = 88172645UL;

/*
 * One section of a file the test lays out by hand.
 */
struct spec_section {
	const char *name;
	uint32_t type;
	uint64_t flags;
	uint64_t addr;
	const unsigned char *data;
	uint64_t size;
	uint32_t link, info;
	uint64_t entsize;
};

/*
 * One loadable segment of a file the test lays out by hand.  It covers the
 * whole contents of one section, which is named by its position in the list
 * of the specification's sections (the first is 0).
 */
struct spec_segment {
	size_t section;
	uint64_t vaddr, paddr;
};

static void check(int condition, const char *what);
static unsigned long next_random(void);
static void store16(unsigned char *buffer, size_t offset, uint16_t value, int big_endian);
static void store32(unsigned char *buffer, size_t offset, uint32_t value, int big_endian);
static void store64(unsigned char *buffer, size_t offset, uint64_t value, int big_endian);
static uint32_t load32(const unsigned char *buffer, size_t offset, int big_endian);
static unsigned char *read_file(const char *directory, const char *name, size_t *size);
static size_t build_elf(unsigned char *image, int is64, int big_endian, int type, const struct spec_section *sections, size_t section_count, const struct spec_segment *segments, size_t segment_count);
static size_t find_section(const struct elf_file *file, const char *name);
static int consistent(const struct elf_file *file);
static const char *symbol_name(const struct elf_file *file, size_t table, size_t index);
static size_t find_symbol(const struct elf_file *file, size_t table, const char *name);
static int run_rewrite(const unsigned char *image, size_t size, const struct objcopy_options *options, unsigned char **out, size_t *out_size, char *message, size_t message_size);
static int run_binary(const unsigned char *image, size_t size, const struct objcopy_options *options, unsigned char **out, size_t *out_size, char *message, size_t message_size);
static int run_elf32(const unsigned char *image, size_t size, const struct objcopy_options *options, unsigned char **out, size_t *out_size, char *message, size_t message_size);
static uint16_t load16(const unsigned char *buffer, size_t offset, int big_endian);
static void options_clear(struct objcopy_options *options, char *message, size_t message_size);
static void test_binary_fixture(const char *directory);
static void test_binary_handmade(void);
static void test_rename(const char *directory);
static void test_sections(const char *directory);
static void test_debug(const char *directory);
static void test_executable(const char *directory);
static void test_big32(void);
static void test_loaded(void);
static void test_group(void);
static void test_elf32_powerpc(void);
static void test_random(const char *directory);

/*
 * Runs every test and prints the number of checks.
 */
int
main(
	int argc,
	char **argv)
{
	struct elf_file file;
	unsigned char *data;
	size_t size;
	int error;
	int ok;

	/* The checking mode used by the shell part of the tests. */
	if (argc == 3 && strcmp(argv[1], "--check") == 0) {
		data = read_file(NULL, argv[2], &size);
		if (data == NULL)
			return 2;
		error = elf_file_open(data, size, &file);
		if (error != 0) {
			free(data);
			return 1;
		}
		ok = consistent(&file);
		elf_file_close(&file);
		free(data);
		if (!ok)
			return 1;
		return 0;
	}

	/* Refuses a call without the fixture directory. */
	if (argc != 2) {
		fprintf(stderr, "usage: objcopy-test FIXTURE-DIRECTORY\n");
		return 2;
	}

	/* Runs every test. */
	test_binary_fixture(argv[1]);
	test_binary_handmade();
	test_rename(argv[1]);
	test_sections(argv[1]);
	test_debug(argv[1]);
	test_executable(argv[1]);
	test_big32();
	test_loaded();
	test_group();
	test_elf32_powerpc();
	test_random(argv[1]);

	/* Reports the failures, if any. */
	if (failure_count != 0) {
		printf("%lu of %lu checks failed\n", failure_count, check_count);
		return 1;
	}

	/* Succeeded: reports how many checks were made. */
	printf("checks %lu\n", check_count);
	return 0;
}

/* Counts one check and reports it when it fails. */
static void
check(
	int condition,
	const char *what)
{
	/* Counts the check. */
	check_count++;

	/* Reports a check that failed. */
	if (!condition) {
		failure_count++;
		printf("FAIL: %s\n", what);
	}
}

/* Returns the next number of a fixed pseudo-random sequence. */
static unsigned long
next_random(
	void)
{
	/* An xorshift step; the sequence never reaches zero. */
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	random_state &= 0xffffffffUL;
	return random_state;
}

/* Stores a 16-bit value at an offset in the given byte order. */
static void
store16(
	unsigned char *buffer,
	size_t offset,
	uint16_t value,
	int big_endian)
{
	/* Stores the two bytes, most significant first for big endian. */
	if (big_endian) {
		buffer[offset] = (unsigned char)(value >> 8);
		buffer[offset + 1] = (unsigned char)(value & 0xff);
	} else {
		buffer[offset] = (unsigned char)(value & 0xff);
		buffer[offset + 1] = (unsigned char)(value >> 8);
	}
}

/* Stores a 32-bit value at an offset in the given byte order. */
static void
store32(
	unsigned char *buffer,
	size_t offset,
	uint32_t value,
	int big_endian)
{
	/* Stores the two halves in the order of the byte order. */
	if (big_endian) {
		store16(buffer, offset, (uint16_t)(value >> 16), 1);
		store16(buffer, offset + 2, (uint16_t)(value & 0xffff), 1);
	} else {
		store16(buffer, offset, (uint16_t)(value & 0xffff), 0);
		store16(buffer, offset + 2, (uint16_t)(value >> 16), 0);
	}
}

/* Stores a 64-bit value at an offset in the given byte order. */
static void
store64(
	unsigned char *buffer,
	size_t offset,
	uint64_t value,
	int big_endian)
{
	/* Stores the two halves in the order of the byte order. */
	if (big_endian) {
		store32(buffer, offset, (uint32_t)(value >> 32), 1);
		store32(buffer, offset + 4, (uint32_t)(value & 0xffffffffU), 1);
	} else {
		store32(buffer, offset, (uint32_t)(value & 0xffffffffU), 0);
		store32(buffer, offset + 4, (uint32_t)(value >> 32), 0);
	}
}

/* Loads a 32-bit value from an offset in the given byte order. */
static uint32_t
load32(
	const unsigned char *buffer,
	size_t offset,
	int big_endian)
{
	/* The first byte is the high one in a big endian file. */
	if (big_endian) {
		return ((uint32_t)buffer[offset] << 24) | ((uint32_t)buffer[offset + 1] << 16) |
		       ((uint32_t)buffer[offset + 2] << 8) | buffer[offset + 3];
	}

	/* The first byte is the low one in a little endian file. */
	return ((uint32_t)buffer[offset + 3] << 24) | ((uint32_t)buffer[offset + 2] << 16) |
	       ((uint32_t)buffer[offset + 1] << 8) | buffer[offset];
}

/* Reads a whole file of the fixture directory into a new buffer. */
static unsigned char *
read_file(
	const char *directory,
	const char *name,
	size_t *size)
{
	char path[1024];
	FILE *stream;
	unsigned char *data;
	long length;
	size_t done;

	/* Makes the path; no directory means the name is the whole path. */
	if (directory == NULL)
		snprintf(path, sizeof(path), "%s", name);
	else
		snprintf(path, sizeof(path), "%s/%s", directory, name);

	/* Opens the file and finds its length. */
	stream = fopen(path, "rb");
	if (stream == NULL)
		return NULL;
	fseek(stream, 0, SEEK_END);
	length = ftell(stream);
	fseek(stream, 0, SEEK_SET);

	/* Reads the contents. */
	data = malloc((size_t)length + 1U);
	if (data == NULL) {
		fclose(stream);
		return NULL;
	}
	done = fread(data, 1, (size_t)length, stream);
	fclose(stream);
	if (done != (size_t)length) {
		free(data);
		return NULL;
	}

	/* Hands the contents to the caller. */
	*size = (size_t)length;
	return data;
}

/*
 * Lays out an ELF file from a specification.
 *
 * The header and the program headers come first, then the contents of each
 * section one after another, then the section name table (the last section),
 * then the section header table.  A SHT_NOBITS section takes no bytes.  Every
 * section but the null section and the name table comes from the
 * specification, in order, so the specification's section i is section i + 1
 * of the file.  Returns the size of the file.
 */
static size_t
build_elf(
	unsigned char *image,
	int is64,
	int big_endian,
	int type,
	const struct spec_section *sections,
	size_t section_count,
	const struct spec_segment *segments,
	size_t segment_count)
{
	size_t header_size;
	size_t phdr_size;
	size_t shdr_size;
	size_t running;
	size_t names_size;
	size_t names_offset;
	size_t table_offset;
	size_t index;
	size_t base;
	size_t *offsets;
	size_t *name_offsets;
	size_t total;
	const char *shstrtab_name;

	/* The sizes of the structures of the two classes. */
	header_size = 52;
	phdr_size = 32;
	shdr_size = 40;
	if (is64) {
		header_size = 64;
		phdr_size = 56;
		shdr_size = 64;
	}

	/* The offsets of the sections' contents. */
	offsets = calloc(section_count + 2U, sizeof(*offsets));
	name_offsets = calloc(section_count + 2U, sizeof(*name_offsets));
	running = header_size + segment_count * phdr_size;
	for (index = 0;
	     index < section_count;
	     index++) {
		offsets[index] = running;
		if (sections[index].type != 8)
			running += (size_t)sections[index].size;
	}

	/* The names, one after another after the empty name. */
	shstrtab_name = ".shstrtab";
	names_size = 1;
	for (index = 0;
	     index < section_count;
	     index++) {
		name_offsets[index] = names_size;
		names_size += strlen(sections[index].name) + 1U;
	}
	name_offsets[section_count] = names_size;
	names_size += strlen(shstrtab_name) + 1U;
	names_offset = running;
	running += names_size;
	table_offset = (running + 7U) / 8U * 8U;
	total = table_offset + (section_count + 2U) * shdr_size;
	memset(image, 0, total);

	/* The ELF header. */
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = is64 ? 2 : 1;
	image[5] = big_endian ? 2 : 1;
	image[6] = 1;
	store16(image, 16, (uint16_t)type, big_endian);
	store16(image, 18, (uint16_t)(is64 ? 62 : 20), big_endian);
	store32(image, 20, 1, big_endian);
	if (is64) {
		store64(image, 32, segment_count != 0 ? header_size : 0, big_endian);
		store64(image, 40, table_offset, big_endian);
		store16(image, 52, 64, big_endian);
		store16(image, 54, 56, big_endian);
		store16(image, 56, (uint16_t)segment_count, big_endian);
		store16(image, 58, 64, big_endian);
		store16(image, 60, (uint16_t)(section_count + 2U), big_endian);
		store16(image, 62, (uint16_t)(section_count + 1U), big_endian);
	} else {
		store32(image, 28, segment_count != 0 ? (uint32_t)header_size : 0, big_endian);
		store32(image, 32, (uint32_t)table_offset, big_endian);
		store16(image, 40, 52, big_endian);
		store16(image, 42, 32, big_endian);
		store16(image, 44, (uint16_t)segment_count, big_endian);
		store16(image, 46, 40, big_endian);
		store16(image, 48, (uint16_t)(section_count + 2U), big_endian);
		store16(image, 50, (uint16_t)(section_count + 1U), big_endian);
	}

	/* The program headers. */
	for (index = 0;
	     index < segment_count;
	     index++) {
		const struct spec_section *section;
		size_t section_offset;

		section = &sections[segments[index].section];
		section_offset = offsets[segments[index].section];
		base = header_size + index * phdr_size;
		if (is64) {
			store32(image, base, 1, big_endian);
			store32(image, base + 4, 5, big_endian);
			store64(image, base + 8, section_offset, big_endian);
			store64(image, base + 16, segments[index].vaddr, big_endian);
			store64(image, base + 24, segments[index].paddr, big_endian);
			store64(image, base + 32, section->size, big_endian);
			store64(image, base + 40, section->size, big_endian);
			store64(image, base + 48, 1, big_endian);
		} else {
			store32(image, base, 1, big_endian);
			store32(image, base + 4, (uint32_t)section_offset, big_endian);
			store32(image, base + 8, (uint32_t)segments[index].vaddr, big_endian);
			store32(image, base + 12, (uint32_t)segments[index].paddr, big_endian);
			store32(image, base + 16, (uint32_t)section->size, big_endian);
			store32(image, base + 20, (uint32_t)section->size, big_endian);
			store32(image, base + 24, 5, big_endian);
			store32(image, base + 28, 1, big_endian);
		}
	}

	/* The contents of the sections, and the name table. */
	for (index = 0;
	     index < section_count;
	     index++) {
		if (sections[index].type == 8 || sections[index].size == 0)
			continue;
		memcpy(image + offsets[index], sections[index].data, (size_t)sections[index].size);
	}
	for (index = 0;
	     index < section_count;
	     index++)
		memcpy(image + names_offset + name_offsets[index], sections[index].name, strlen(sections[index].name));
	memcpy(image + names_offset + name_offsets[section_count], shstrtab_name, strlen(shstrtab_name));

	/* The section headers: the null section is all zeros. */
	for (index = 0;
	     index < section_count + 1U;
	     index++) {
		const struct spec_section *section;
		uint32_t name;
		uint32_t section_type;
		uint64_t flags;
		uint64_t addr;
		uint64_t offset;
		uint64_t size;
		uint32_t link;
		uint32_t info;
		uint64_t entsize;
		uint64_t align;

		/* The names section is described here; the others come from the specification. */
		if (index == section_count) {
			name = (uint32_t)name_offsets[section_count];
			section_type = 3;
			flags = 0;
			addr = 0;
			offset = names_offset;
			size = names_size;
			link = 0;
			info = 0;
			entsize = 0;
		} else {
			section = &sections[index];
			name = (uint32_t)name_offsets[index];
			section_type = section->type;
			flags = section->flags;
			addr = section->addr;
			offset = offsets[index];
			size = section->size;
			link = section->link;
			info = section->info;
			entsize = section->entsize;
		}
		align = 1;
		base = table_offset + (index + 1U) * shdr_size;
		if (is64) {
			store32(image, base, name, big_endian);
			store32(image, base + 4, section_type, big_endian);
			store64(image, base + 8, flags, big_endian);
			store64(image, base + 16, addr, big_endian);
			store64(image, base + 24, offset, big_endian);
			store64(image, base + 32, size, big_endian);
			store32(image, base + 40, link, big_endian);
			store32(image, base + 44, info, big_endian);
			store64(image, base + 48, align, big_endian);
			store64(image, base + 56, entsize, big_endian);
		} else {
			store32(image, base, name, big_endian);
			store32(image, base + 4, section_type, big_endian);
			store32(image, base + 8, (uint32_t)flags, big_endian);
			store32(image, base + 12, (uint32_t)addr, big_endian);
			store32(image, base + 16, (uint32_t)offset, big_endian);
			store32(image, base + 20, (uint32_t)size, big_endian);
			store32(image, base + 24, link, big_endian);
			store32(image, base + 28, info, big_endian);
			store32(image, base + 32, (uint32_t)align, big_endian);
			store32(image, base + 36, (uint32_t)entsize, big_endian);
		}
	}

	/* The file is laid out. */
	free(offsets);
	free(name_offsets);
	return total;
}

/* Finds a section by name; returns (size_t)-1 when there is none. */
static size_t
find_section(
	const struct elf_file *file,
	const char *name)
{
	size_t index;

	/* Looks at every section's name. */
	for (index = 1;
	     index < file->section_count;
	     index++) {
		if (strcmp(elf_file_section_name(file, index), name) == 0)
			return index;
	}

	/* No such section. */
	return (size_t)-1;
}

/* Returns the name of a symbol of a symbol table, or NULL. */
static const char *
symbol_name(
	const struct elf_file *file,
	size_t table,
	size_t index)
{
	struct elf_file_symbol symbol;

	/* Reads the symbol and its name. */
	if (elf_file_symbol(file, table, index, &symbol) != 0)
		return NULL;
	if (symbol.name == 0)
		return "";
	return elf_file_string(file, file->sections[table].link, symbol.name);
}

/* Finds a symbol of a table by name; returns (size_t)-1 when there is none. */
static size_t
find_symbol(
	const struct elf_file *file,
	size_t table,
	const char *name)
{
	size_t count;
	size_t index;
	const char *found;

	/* Looks at every symbol's name. */
	count = elf_file_entry_count(file, table);
	for (index = 0;
	     index < count;
	     index++) {
		found = symbol_name(file, table, index);
		if (found != NULL && strcmp(found, name) == 0)
			return index;
	}

	/* No such symbol. */
	return (size_t)-1;
}

/*
 * Tells whether every number in the section headers, symbols and
 * relocations of a file points at something that exists.
 */
static int
consistent(
	const struct elf_file *file)
{
	const struct elf_file_section *section;
	struct elf_file_symbol symbol;
	struct elf_file_relocation relocation;
	size_t index;
	size_t entry;
	size_t count;
	size_t symbol_count;

	/* The section name table must be a string table. */
	if (file->section_count == 0)
		return 1;
	if (file->header.shstrndx >= file->section_count)
		return 0;
	if (file->sections[file->header.shstrndx].type != ELF_FILE_SHT_STRTAB)
		return 0;

	/* Looks at every section. */
	for (index = 1;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];
		if (section->link >= file->section_count)
			return 0;
		if ((section->type == ELF_FILE_SHT_REL || section->type == ELF_FILE_SHT_RELA) && section->info >= file->section_count)
			return 0;

		/* A symbol table: its strings, its first non-local symbol and every symbol. */
		if (section->type == ELF_FILE_SHT_SYMTAB || section->type == ELF_FILE_SHT_DYNSYM) {
			if (file->sections[section->link].type != ELF_FILE_SHT_STRTAB)
				return 0;
			count = elf_file_entry_count(file, index);
			if (section->info > count)
				return 0;
			for (entry = 0;
			     entry < count;
			     entry++) {
				if (elf_file_symbol(file, index, entry, &symbol) != 0)
					return 0;
				if (symbol.shndx != 0 && symbol.shndx < ELF_FILE_SHN_LORESERVE && symbol.shndx >= file->section_count)
					return 0;
				if (symbol_name(file, index, entry) == NULL)
					return 0;

				/* Every symbol before the first non-local one is local. */
				if (entry < section->info && entry != 0 && symbol.bind != ELF_FILE_STB_LOCAL)
					return 0;
			}
		}

		/* A relocation table: its symbol table and every symbol it names. */
		if (section->type == ELF_FILE_SHT_REL || section->type == ELF_FILE_SHT_RELA) {
			if (file->sections[section->link].type != ELF_FILE_SHT_SYMTAB && file->sections[section->link].type != ELF_FILE_SHT_DYNSYM)
				return 0;
			symbol_count = elf_file_entry_count(file, section->link);
			count = elf_file_entry_count(file, index);
			for (entry = 0;
			     entry < count;
			     entry++) {
				if (elf_file_relocation(file, index, entry, &relocation) != 0)
					return 0;
				if (relocation.symbol >= symbol_count)
					return 0;
			}
		}
	}

	/* Everything points at something. */
	return 1;
}

/* Clears the options and points them at a message buffer. */
static void
options_clear(
	struct objcopy_options *options,
	char *message,
	size_t message_size)
{
	/* No work asked for. */
	memset(options, 0, sizeof(*options));
	options->message = message;
	options->message_size = message_size;
	message[0] = '\0';
}

/* Opens an image and runs the ELF rewrite on it. */
static int
run_rewrite(
	const unsigned char *image,
	size_t size,
	const struct objcopy_options *options,
	unsigned char **out,
	size_t *out_size,
	char *message,
	size_t message_size)
{
	struct elf_file file;
	int error;

	/* Opens the file; the tests only give it files that open. */
	(void)message;
	(void)message_size;
	error = elf_file_open(image, size, &file);
	if (error != 0)
		return error;

	/* Rewrites it. */
	error = objcopy_rewrite_elf(&file, options, out, out_size);
	elf_file_close(&file);
	return error;
}

/* Opens an image and runs the binary output on it. */
static int
run_binary(
	const unsigned char *image,
	size_t size,
	const struct objcopy_options *options,
	unsigned char **out,
	size_t *out_size,
	char *message,
	size_t message_size)
{
	struct elf_file file;
	int error;

	/* Opens the file; the tests only give it files that open. */
	(void)message;
	(void)message_size;
	error = elf_file_open(image, size, &file);
	if (error != 0)
		return error;

	/* Makes the image. */
	error = objcopy_write_binary(&file, options, out, out_size);
	elf_file_close(&file);
	return error;
}

/* Tests -O binary on a linked executable with one section. */
static void
test_binary_fixture(
	const char *directory)
{
	struct objcopy_options options;
	char message[256];
	unsigned char *data;
	unsigned char *out;
	size_t size;
	size_t out_size;
	int error;

	/* The fixture holds .text with the two bytes 0x90 0xc3, linked statically. */
	data = read_file(directory, "binary.exe", &size);
	check(data != NULL, "fixture binary.exe is readable");
	if (data == NULL)
		return;

	/* The image is just those two bytes. */
	options_clear(&options, message, sizeof(message));
	options.output_format = "binary";
	error = run_binary(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "binary image of the one-section executable");
	if (error == 0) {
		check(out_size == 2, "binary image is two bytes");
		check(out_size == 2 && out[0] == 0x90 && out[1] == 0xc3, "binary image is 90 c3");
		free(out);
	}
	free(data);
}

/* Tests -O binary on files laid out by hand. */
static void
test_binary_handmade(void)
{
	static unsigned char image[4096];
	static const unsigned char first[4] = { 0x11, 0x22, 0x33, 0x44 };
	static const unsigned char second[4] = { 0xaa, 0xbb, 0xcc, 0xdd };
	static const unsigned char comment[3] = { 'x', 'y', 0 };
	struct objcopy_options options;
	struct spec_section sections[4];
	struct spec_segment segments[2];
	char message[256];
	const char *only[1];
	const char *removed[1];
	unsigned char *out;
	size_t size;
	size_t out_size;
	size_t index;
	int error;
	int expected_ok;

	/* Two allocated sections with load addresses 0x1000 and 0x1010. */
	memset(sections, 0, sizeof(sections));
	sections[0].name = ".first";
	sections[0].type = 1;
	sections[0].flags = 2;
	sections[0].addr = 0x1000;
	sections[0].data = first;
	sections[0].size = 4;
	sections[1].name = ".second";
	sections[1].type = 1;
	sections[1].flags = 2;
	sections[1].addr = 0x1010;
	sections[1].data = second;
	sections[1].size = 4;
	segments[0].section = 0;
	segments[0].vaddr = 0x1000;
	segments[0].paddr = 0x1000;
	segments[1].section = 1;
	segments[1].vaddr = 0x1010;
	segments[1].paddr = 0x1010;
	size = build_elf(image, 1, 0, 2, sections, 2, segments, 2);

	/* The image is 20 bytes: the first, twelve zero bytes, the second. */
	options_clear(&options, message, sizeof(message));
	options.output_format = "binary";
	error = run_binary(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "binary image with a gap");
	if (error == 0) {
		check(out_size == 20, "gap image is 20 bytes");
		expected_ok = out_size == 20;
		for (index = 0;
		     expected_ok && index < 20;
		     index++) {
			if (index < 4 && out[index] != first[index])
				expected_ok = 0;
			if (index >= 4 && index < 16 && out[index] != 0)
				expected_ok = 0;
			if (index >= 16 && out[index] != second[index - 16])
				expected_ok = 0;
		}
		check(expected_ok, "gap image bytes are first, zeros, second");
		free(out);
	}

	/* With -j .second only that section is taken, and byte 0 is its first byte. */
	only[0] = ".second";
	options.only.names = only;
	options.only.count = 1;
	error = run_binary(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "binary image with -j");
	if (error == 0) {
		check(out_size == 4, "-j image is 4 bytes");
		check(out_size == 4 && memcmp(out, second, 4) == 0, "-j image is aa bb cc dd");
		free(out);
	}

	/* With -R .second the first section alone remains. */
	options.only.count = 0;
	removed[0] = ".second";
	options.remove.names = removed;
	options.remove.count = 1;
	error = run_binary(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "binary image with -R");
	if (error == 0) {
		check(out_size == 4 && memcmp(out, first, 4) == 0, "-R image is 11 22 33 44");
		free(out);
	}

	/* A name that matches nothing leaves no section: the image is empty. */
	options.remove.count = 0;
	only[0] = ".nothing";
	options.only.count = 1;
	error = run_binary(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0 && out_size == 0, "binary image with no section is empty");
	if (error == 0)
		free(out);

	/* The load address differs from the virtual address: .high is listed first but loads last. */
	memset(sections, 0, sizeof(sections));
	sections[0].name = ".high";
	sections[0].type = 1;
	sections[0].flags = 2;
	sections[0].addr = 0xffffffff80100010ULL;
	sections[0].data = second;
	sections[0].size = 4;
	sections[1].name = ".low";
	sections[1].type = 1;
	sections[1].flags = 2;
	sections[1].addr = 0xffffffff80100000ULL;
	sections[1].data = first;
	sections[1].size = 4;
	segments[0].section = 0;
	segments[0].vaddr = 0xffffffff80100010ULL;
	segments[0].paddr = 0x100020;
	segments[1].section = 1;
	segments[1].vaddr = 0xffffffff80100000ULL;
	segments[1].paddr = 0x100000;
	size = build_elf(image, 1, 0, 2, sections, 2, segments, 2);
	options_clear(&options, message, sizeof(message));
	options.output_format = "binary";
	error = run_binary(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "binary image with load address different from virtual address");
	if (error == 0) {
		check(out_size == 0x24, "paddr image is 0x24 bytes");
		check(out_size == 0x24 && memcmp(out, first, 4) == 0, "paddr image starts with .low");
		check(out_size == 0x24 && memcmp(out + 0x20, second, 4) == 0, "paddr image has .high at 0x20");
		expected_ok = out_size == 0x24;
		for (index = 4;
		     expected_ok && index < 0x20;
		     index++) {
			if (out[index] != 0)
				expected_ok = 0;
		}
		check(expected_ok, "paddr image gap is zero");
		free(out);
	}

	/* Sections without bytes or without memory are left out. */
	memset(sections, 0, sizeof(sections));
	sections[0].name = ".text";
	sections[0].type = 1;
	sections[0].flags = 6;
	sections[0].addr = 0x2000;
	sections[0].data = first;
	sections[0].size = 4;
	sections[1].name = ".bss";
	sections[1].type = 8;
	sections[1].flags = 3;
	sections[1].addr = 0x3000;
	sections[1].size = 0x100;
	sections[2].name = ".comment";
	sections[2].type = 1;
	sections[2].data = comment;
	sections[2].size = 3;
	segments[0].section = 0;
	segments[0].vaddr = 0x2000;
	segments[0].paddr = 0x2000;
	size = build_elf(image, 1, 0, 2, sections, 3, segments, 1);
	error = run_binary(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "binary image of text, bss and comment");
	if (error == 0) {
		check(out_size == 4 && memcmp(out, first, 4) == 0, "only .text is in the image");
		free(out);
	}

	/* Sections more than 1 GiB apart cannot make an image. */
	memset(sections, 0, sizeof(sections));
	sections[0].name = ".a";
	sections[0].type = 1;
	sections[0].flags = 2;
	sections[0].addr = 0;
	sections[0].data = first;
	sections[0].size = 4;
	sections[1].name = ".b";
	sections[1].type = 1;
	sections[1].flags = 2;
	sections[1].addr = 0x50000000;
	sections[1].data = second;
	sections[1].size = 4;
	segments[0].section = 0;
	segments[0].vaddr = 0;
	segments[0].paddr = 0;
	segments[1].section = 1;
	segments[1].vaddr = 0x50000000;
	segments[1].paddr = 0x50000000;
	size = build_elf(image, 1, 0, 2, sections, 2, segments, 2);
	error = run_binary(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "sections 1 GiB apart are refused");
	check(strcmp(message, "binary image would be larger than 1 GiB") == 0, "the 1 GiB refusal says so");
}

/* Tests renaming on the fixture with three global functions and a table. */
static void
test_rename(
	const char *directory)
{
	struct objcopy_options options;
	struct elf_file before;
	struct elf_file after;
	struct elf_file_symbol old_symbol;
	struct elf_file_symbol new_symbol;
	struct elf_file_relocation relocation;
	char message[256];
	const char *old_names[3];
	const char *new_names[3];
	unsigned char *data;
	unsigned char *out;
	size_t size;
	size_t out_size;
	size_t table;
	size_t old_table;
	size_t found;
	size_t old_found;
	size_t rela;
	size_t text;
	size_t index;
	int error;

	/* Reads the fixture: f, h and k are functions of .text, table is data. */
	data = read_file(directory, "rename.o", &size);
	check(data != NULL, "fixture rename.o is readable");
	if (data == NULL)
		return;

	/* Renames f to g. */
	options_clear(&options, message, sizeof(message));
	old_names[0] = "f";
	new_names[0] = "g";
	options.renames.old_names = old_names;
	options.renames.new_names = new_names;
	options.renames.count = 1;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "rename f to g");
	if (error == 0) {
		error = elf_file_open(out, out_size, &after);
		check(error == 0, "renamed file opens");
		error = elf_file_open(data, size, &before);
		if (error == 0) {
			table = find_section(&after, ".symtab");
			old_table = find_section(&before, ".symtab");
			check(table != (size_t)-1, "renamed file has .symtab");
			check(consistent(&after), "renamed file is consistent");
			check(find_symbol(&after, table, "f") == (size_t)-1, "no symbol f remains");
			found = find_symbol(&after, table, "g");
			check(found != (size_t)-1, "symbol g exists");
			old_found = find_symbol(&before, old_table, "f");
			if (found != (size_t)-1 && old_found != (size_t)-1) {
				elf_file_symbol(&before, old_table, old_found, &old_symbol);
				elf_file_symbol(&after, table, found, &new_symbol);
				check(new_symbol.value == old_symbol.value && new_symbol.size == old_symbol.size, "g has the value and size of f");
				check(new_symbol.shndx == old_symbol.shndx && new_symbol.bind == old_symbol.bind && new_symbol.type == old_symbol.type, "g has the section, binding and type of f");
			}
			check(find_symbol(&after, table, "h") != (size_t)-1 && find_symbol(&after, table, "k") != (size_t)-1 && find_symbol(&after, table, "table") != (size_t)-1, "other symbols remain");

			/* The first relocation of .rela.data named f and now names g. */
			rela = find_section(&after, ".rela.data");
			check(rela != (size_t)-1, "renamed file has .rela.data");
			if (rela != (size_t)-1) {
				elf_file_relocation(&after, rela, 0, &relocation);
				check(strcmp(symbol_name(&after, table, relocation.symbol), "g") == 0, "relocation 0 names g");
				elf_file_relocation(&after, rela, 1, &relocation);
				check(strcmp(symbol_name(&after, table, relocation.symbol), "h") == 0, "relocation 1 names h");
				elf_file_relocation(&after, rela, 2, &relocation);
				check(strcmp(symbol_name(&after, table, relocation.symbol), "k") == 0, "relocation 2 names k");
			}

			/* The contents of the other sections did not change. */
			text = find_section(&after, ".text");
			index = find_section(&before, ".text");
			check(text != (size_t)-1 && index != (size_t)-1 && after.sections[text].size == before.sections[index].size && memcmp(out + after.sections[text].offset, data + before.sections[index].offset, (size_t)before.sections[index].size) == 0, ".text is unchanged");
			elf_file_close(&before);
		}
		elf_file_close(&after);
		free(out);
	}

	/* Renames three symbols at once, one to a shorter name and one to a longer name. */
	old_names[0] = "f";
	new_names[0] = "alpha_longer_name";
	old_names[1] = "h";
	new_names[1] = "b";
	old_names[2] = "k";
	new_names[2] = "c";
	options.renames.count = 3;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "rename three symbols");
	if (error == 0) {
		error = elf_file_open(out, out_size, &after);
		if (error == 0) {
			table = find_section(&after, ".symtab");
			check(consistent(&after), "three-rename file is consistent");
			check(find_symbol(&after, table, "alpha_longer_name") != (size_t)-1, "alpha_longer_name exists");
			check(find_symbol(&after, table, "b") != (size_t)-1, "b exists");
			check(find_symbol(&after, table, "c") != (size_t)-1, "c exists");
			check(find_symbol(&after, table, "f") == (size_t)-1 && find_symbol(&after, table, "h") == (size_t)-1 && find_symbol(&after, table, "k") == (size_t)-1, "the old names are gone");
			elf_file_close(&after);
		}
		free(out);
	}

	/* A rename that matches nothing leaves the file as it was. */
	old_names[0] = "nothing";
	new_names[0] = "something";
	options.renames.count = 1;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0 && out_size == size && memcmp(out, data, size) == 0, "a rename that matches nothing copies the file");
	if (error == 0)
		free(out);

	/* No options at all copy the file too. */
	options.renames.count = 0;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0 && out_size == size && memcmp(out, data, size) == 0, "no options copy the file");
	if (error == 0)
		free(out);
	free(data);
}

/* Tests -R and -j on the fixture that has .comment between .text and .data. */
static void
test_sections(
	const char *directory)
{
	struct objcopy_options options;
	struct elf_file file;
	struct elf_file_relocation relocation;
	struct elf_file_symbol symbol;
	char message[256];
	const char *removed[1];
	const char *only[1];
	unsigned char *data;
	unsigned char *out;
	size_t size;
	size_t out_size;
	size_t table;
	size_t rela;
	size_t data_section;
	size_t found;
	size_t index;
	size_t count;
	size_t locals;
	int error;

	/* The fixture's sections: .text .data .bss .comment .extra .rela.data .note.GNU-stack .symtab .strtab .shstrtab. */
	data = read_file(directory, "sections.o", &size);
	check(data != NULL, "fixture sections.o is readable");
	if (data == NULL)
		return;

	/* Removes .comment: the later sections move down by one. */
	options_clear(&options, message, sizeof(message));
	removed[0] = ".comment";
	options.remove.names = removed;
	options.remove.count = 1;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "remove .comment");
	if (error == 0) {
		error = elf_file_open(out, out_size, &file);
		check(error == 0, ".comment-less file opens");
		if (error == 0) {
			check(file.section_count == 10, "the file has 10 sections after removal");
			check(find_section(&file, ".comment") == (size_t)-1, ".comment is gone");
			check(consistent(&file), ".comment-less file is consistent");
			table = find_section(&file, ".symtab");
			rela = find_section(&file, ".rela.data");
			data_section = find_section(&file, ".data");
			check(table != (size_t)-1 && rela != (size_t)-1 && data_section != (size_t)-1, "the symbol table, relocations and data remain");
			if (table != (size_t)-1 && rela != (size_t)-1 && data_section != (size_t)-1) {
				check(file.sections[table].link == find_section(&file, ".strtab"), "the symbol table links to .strtab");
				check(file.sections[rela].link == table, ".rela.data links to the symbol table");
				check(file.sections[rela].info == data_section, ".rela.data applies to .data");
				check(elf_file_entry_count(&file, table) == 8, "the section symbol of .comment was dropped");

				/* d is in .data, f in .text. */
				found = find_symbol(&file, table, "d");
				check(found != (size_t)-1, "symbol d exists");
				if (found != (size_t)-1) {
					elf_file_symbol(&file, table, found, &symbol);
					check(symbol.shndx == data_section, "d is in .data");
				}
				found = find_symbol(&file, table, "f");
				if (found != (size_t)-1) {
					elf_file_symbol(&file, table, found, &symbol);
					check(symbol.shndx == find_section(&file, ".text"), "f is in .text");
				}

				/* e is in .extra, which moved from section 5 to section 4. */
				found = find_symbol(&file, table, "e");
				check(found != (size_t)-1, "symbol e exists");
				if (found != (size_t)-1) {
					elf_file_symbol(&file, table, found, &symbol);
					check(symbol.shndx == find_section(&file, ".extra") && symbol.shndx == 4, "e is in .extra, now section 4");
				}

				/* The relocation names f. */
				elf_file_relocation(&file, rela, 0, &relocation);
				check(strcmp(symbol_name(&file, table, relocation.symbol), "f") == 0, "the relocation still names f");

				/* The first global symbol is symbol 5: null, four section symbols, then f, d and e. */
				count = elf_file_entry_count(&file, table);
				locals = 0;
				for (index = 0;
				     index < count;
				     index++) {
					elf_file_symbol(&file, table, index, &symbol);
					if (symbol.bind == ELF_FILE_STB_LOCAL)
						locals++;
				}
				check(file.sections[table].info == locals && locals == 5, "the symbol table info is the number of local symbols");
			}
			elf_file_close(&file);
		}
		free(out);
	}

	/* Removing .data fails because the symbol d is in it. */
	options_clear(&options, message, sizeof(message));
	removed[0] = ".data";
	options.remove.names = removed;
	options.remove.count = 1;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "removing .data is refused");
	check(strcmp(message, "cannot remove '.data': symbols refer to it") == 0, "the refusal names .data and the symbols");

	/* Removing .text fails because the symbol f is in it. */
	removed[0] = ".text";
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "removing .text is refused");

	/* Removing the symbol table is refused while a relocation section uses it. */
	removed[0] = ".symtab";
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "removing .symtab is refused");
	check(strcmp(message, "cannot remove '.symtab': section '.rela.data' refers to it") == 0, "the refusal names .symtab and the relocation section");

	/* The section name table cannot go. */
	removed[0] = ".shstrtab";
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "removing .shstrtab is refused");

	/* An only list on an object file would silently lose its relocations, so it is refused. */
	options_clear(&options, message, sizeof(message));
	only[0] = ".text";
	options.only.names = only;
	options.only.count = 1;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "-j on an object file is refused");
	free(data);
}

/* Tests -g on the fixture that has a .debug_info section with a relocation. */
static void
test_debug(
	const char *directory)
{
	struct objcopy_options options;
	struct elf_file file;
	char message[256];
	unsigned char *data;
	unsigned char *out;
	size_t size;
	size_t out_size;
	size_t table;
	int error;

	/* The fixture has .debug_info, .rela.debug_info and .rela.data. */
	data = read_file(directory, "debug.o", &size);
	check(data != NULL, "fixture debug.o is readable");
	if (data == NULL)
		return;
	error = elf_file_open(data, size, &file);
	check(error == 0, "debug.o opens");
	if (error == 0) {
		check(find_section(&file, ".debug_info") != (size_t)-1, "the fixture has .debug_info");
		check(find_section(&file, ".rela.debug_info") != (size_t)-1, "the fixture has .rela.debug_info");
		elf_file_close(&file);
	}

	/* Strips the debugging sections. */
	options_clear(&options, message, sizeof(message));
	options.strip_debug = 1;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "strip the debugging sections");
	if (error == 0) {
		error = elf_file_open(out, out_size, &file);
		check(error == 0, "stripped file opens");
		if (error == 0) {
			check(find_section(&file, ".debug_info") == (size_t)-1, ".debug_info is gone");
			check(find_section(&file, ".rela.debug_info") == (size_t)-1, ".rela.debug_info is gone");
			check(find_section(&file, ".rela.data") != (size_t)-1, ".rela.data remains");
			check(find_section(&file, ".text") != (size_t)-1 && find_section(&file, ".data") != (size_t)-1, ".text and .data remain");
			check(consistent(&file), "stripped file is consistent");
			table = find_section(&file, ".symtab");
			check(table != (size_t)-1 && find_symbol(&file, table, "f") != (size_t)-1 && find_symbol(&file, table, "d") != (size_t)-1, "stripped file keeps its symbols");
			elf_file_close(&file);
		}
		free(out);
	}
	free(data);
}

/* Tests the rewrite of a linked executable, whose loaded part has to stay where it is. */
static void
test_executable(
	const char *directory)
{
	struct objcopy_options options;
	struct elf_file before;
	struct elf_file after;
	char message[256];
	const char *old_names[1];
	const char *new_names[1];
	const char *only[1];
	unsigned char *data;
	unsigned char *out;
	size_t size;
	size_t out_size;
	size_t text_before;
	size_t text_after;
	size_t table;
	int error;

	/* The fixture is the one-section executable with the symbol _start. */
	data = read_file(directory, "binary.exe", &size);
	check(data != NULL, "fixture binary.exe is readable for the rewrite");
	if (data == NULL)
		return;

	/* A longer name for the entry symbol grows the strings, which then move. */
	options_clear(&options, message, sizeof(message));
	old_names[0] = "_start";
	new_names[0] = "_start_with_a_longer_name";
	options.renames.old_names = old_names;
	options.renames.new_names = new_names;
	options.renames.count = 1;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "rename in an executable");
	if (error == 0) {
		elf_file_open(data, size, &before);
		error = elf_file_open(out, out_size, &after);
		check(error == 0, "renamed executable opens");
		if (error == 0) {
			text_before = find_section(&before, ".text");
			text_after = find_section(&after, ".text");
			check(text_after != (size_t)-1 && after.sections[text_after].offset == before.sections[text_before].offset, ".text keeps its file offset");
			check(after.sections[text_after].addr == before.sections[text_before].addr, ".text keeps its address");
			check(after.segment_count == before.segment_count, "the program headers are all there");
			check(memcmp(out + after.header.phoff, data + before.header.phoff, (size_t)before.header.phnum * before.header.phentsize) == 0, "the program headers are unchanged");
			check(after.header.entry == before.header.entry, "the entry point is unchanged");
			table = find_section(&after, ".symtab");
			check(table != (size_t)-1 && find_symbol(&after, table, "_start_with_a_longer_name") != (size_t)-1, "the renamed symbol exists");
			check(consistent(&after), "renamed executable is consistent");
			elf_file_close(&after);
		}
		elf_file_close(&before);
		free(out);
	}

	/* -S takes the symbol table away from an executable. */
	options_clear(&options, message, sizeof(message));
	options.strip_all = 1;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "strip an executable");
	if (error == 0) {
		error = elf_file_open(out, out_size, &after);
		check(error == 0, "stripped executable opens");
		if (error == 0) {
			check(find_section(&after, ".symtab") == (size_t)-1, "the stripped executable has no .symtab");
			check(find_section(&after, ".text") != (size_t)-1, "the stripped executable has .text");
			elf_file_close(&after);
		}
		free(out);
	}

	/* Keeping only .text drops the symbol table of the executable and nothing that is loaded. */
	options_clear(&options, message, sizeof(message));
	only[0] = ".text";
	options.only.names = only;
	options.only.count = 1;
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "keep only .text of an executable");
	if (error == 0) {
		error = elf_file_open(out, out_size, &after);
		check(error == 0, "only-.text executable opens");
		if (error == 0) {
			check(after.section_count == 3, "only-.text executable has the null section, .text and the names");
			check(find_section(&after, ".text") == 1 && find_section(&after, ".symtab") == (size_t)-1, "only-.text executable has .text and no .symtab");
			check(consistent(&after), "only-.text executable is consistent");
			elf_file_close(&after);
		}
		free(out);
	}

	/* No options copy it whole. */
	options_clear(&options, message, sizeof(message));
	error = run_rewrite(data, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0 && out_size == size && memcmp(out, data, size) == 0, "no options copy the executable");
	if (error == 0)
		free(out);
	free(data);
}

/* Tests the rewrite of a 32-bit big endian file, which exercises every field width and byte order. */
static void
test_big32(void)
{
	static unsigned char image[4096];
	static unsigned char text[4] = { 1, 2, 3, 4 };
	static unsigned char comment[4] = { 'c', 'm', 't', 0 };
	static unsigned char data_bytes[8] = { 9, 9, 9, 9, 9, 9, 9, 9 };
	static unsigned char strings[8] = { 0, 's', 0, 0, 0, 0, 0, 0 };
	unsigned char symbols[48];
	unsigned char relocations[8];
	struct spec_section sections[6];
	struct objcopy_options options;
	struct elf_file file;
	struct elf_file_symbol symbol;
	struct elf_file_relocation relocation;
	char message[256];
	const char *removed[1];
	const char *old_names[1];
	const char *new_names[1];
	unsigned char *out;
	size_t size;
	size_t out_size;
	size_t table;
	size_t rel;
	size_t found;
	int error;

	/* The symbols: null, the section symbol of .comment, and the global function s in .text. */
	memset(symbols, 0, sizeof(symbols));
	store32(symbols, 16 + 0, 0, 1);
	symbols[16 + 12] = 3;			/* STB_LOCAL, STT_SECTION */
	store16(symbols, 16 + 14, 2, 1);	/* in .comment */
	store32(symbols, 32 + 0, 1, 1);		/* name "s" */
	symbols[32 + 12] = 0x12;		/* STB_GLOBAL, STT_FUNC */
	store16(symbols, 32 + 14, 1, 1);	/* in .text */

	/* One REL entry at offset 0 naming symbol 2, relocation type 1. */
	store32(relocations, 0, 0, 1);
	store32(relocations, 4, (2U << 8) | 1U, 1);

	/* The file: .text .comment .data .rel.data .symtab .strtab. */
	memset(sections, 0, sizeof(sections));
	sections[0].name = ".text";
	sections[0].type = 1;
	sections[0].flags = 6;
	sections[0].data = text;
	sections[0].size = 4;
	sections[1].name = ".comment";
	sections[1].type = 1;
	sections[1].data = comment;
	sections[1].size = 4;
	sections[2].name = ".data";
	sections[2].type = 1;
	sections[2].flags = 3;
	sections[2].data = data_bytes;
	sections[2].size = 8;
	sections[3].name = ".rel.data";
	sections[3].type = 9;
	sections[3].flags = 0x40;
	sections[3].data = relocations;
	sections[3].size = 8;
	sections[3].link = 5;
	sections[3].info = 3;
	sections[3].entsize = 8;
	sections[4].name = ".symtab";
	sections[4].type = 2;
	sections[4].data = symbols;
	sections[4].size = 48;
	sections[4].link = 6;
	sections[4].info = 2;
	sections[4].entsize = 16;
	sections[5].name = ".strtab";
	sections[5].type = 3;
	sections[5].data = strings;
	sections[5].size = 8;
	size = build_elf(image, 0, 1, 1, sections, 6, NULL, 0);

	/* A relocation that names a symbol the table does not have is refused when symbols are dropped. */
	store32(relocations, 4, (9U << 8) | 1U, 1);
	size = build_elf(image, 0, 1, 1, sections, 6, NULL, 0);
	options_clear(&options, message, sizeof(message));
	removed[0] = ".comment";
	options.remove.names = removed;
	options.remove.count = 1;
	error = run_rewrite(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "a relocation naming a missing symbol is refused");
	store32(relocations, 4, (2U << 8) | 1U, 1);
	size = build_elf(image, 0, 1, 1, sections, 6, NULL, 0);

	/* Removes .comment and renames s: the symbol numbers, section numbers and strings all change. */
	options_clear(&options, message, sizeof(message));
	removed[0] = ".comment";
	options.remove.names = removed;
	options.remove.count = 1;
	old_names[0] = "s";
	new_names[0] = "start";
	options.renames.old_names = old_names;
	options.renames.new_names = new_names;
	options.renames.count = 1;
	error = run_rewrite(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "rewrite of a 32-bit big endian file");
	if (error == 0) {
		error = elf_file_open(out, out_size, &file);
		check(error == 0, "the rewritten big endian file opens");
		if (error == 0) {
			check(file.section_count == 7 && file.big_endian && !file.is64, "7 sections, ELF32, big endian");
			check(consistent(&file), "the big endian file is consistent");
			table = find_section(&file, ".symtab");
			rel = find_section(&file, ".rel.data");
			check(table == 4 && rel == 3, ".symtab is section 4 and .rel.data section 3");
			if (table == 4 && rel == 3) {
				check(elf_file_entry_count(&file, table) == 2, "the symbol table has 2 symbols");
				check(file.sections[table].info == 1, "the first global symbol is symbol 1");
				found = find_symbol(&file, table, "start");
				check(found == 1, "start is symbol 1");
				elf_file_symbol(&file, table, 1, &symbol);
				check(symbol.shndx == 1 && symbol.type == ELF_FILE_STT_FUNC && symbol.bind == ELF_FILE_STB_GLOBAL, "start is a global function in section 1");
				elf_file_relocation(&file, rel, 0, &relocation);
				check(relocation.symbol == 1 && relocation.type == 1, "the relocation names symbol 1, type 1");
				check(file.sections[rel].link == 4 && file.sections[rel].info == 2, ".rel.data links to 4 and applies to 2");
				check(file.sections[table].link == 5, ".symtab links to .strtab, section 5");
				check(load32(out, (size_t)file.sections[2].offset, 1) == 0x09090909U, ".data keeps its bytes");
			}
			elf_file_close(&file);
		}
		free(out);
	}
}

/* Tests that a section the program headers map cannot be removed from a linked file. */
static void
test_loaded(void)
{
	static unsigned char image[4096];
	static const unsigned char text[4] = { 1, 2, 3, 4 };
	static const unsigned char data_bytes[4] = { 5, 6, 7, 8 };
	static const unsigned char comment[2] = { 'c', 0 };
	struct spec_section sections[3];
	struct spec_segment segments[2];
	struct objcopy_options options;
	struct elf_file file;
	char message[256];
	const char *removed[1];
	const char *only[1];
	unsigned char *out;
	size_t size;
	size_t out_size;
	int type;
	int error;

	/* An executable and then a shared object, each with loaded .text and .data and a .comment. */
	for (type = 2;
	     type <= 3;
	     type++) {
		memset(sections, 0, sizeof(sections));
		sections[0].name = ".text";
		sections[0].type = 1;
		sections[0].flags = 6;
		sections[0].addr = 0x1000;
		sections[0].data = text;
		sections[0].size = 4;
		sections[1].name = ".data";
		sections[1].type = 1;
		sections[1].flags = 3;
		sections[1].addr = 0x2000;
		sections[1].data = data_bytes;
		sections[1].size = 4;
		sections[2].name = ".comment";
		sections[2].type = 1;
		sections[2].data = comment;
		sections[2].size = 2;
		segments[0].section = 0;
		segments[0].vaddr = 0x1000;
		segments[0].paddr = 0x1000;
		segments[1].section = 1;
		segments[1].vaddr = 0x2000;
		segments[1].paddr = 0x2000;
		size = build_elf(image, 1, 0, type, sections, 3, segments, 2);

		/* Removing the loaded .data is refused. */
		options_clear(&options, message, sizeof(message));
		removed[0] = ".data";
		options.remove.names = removed;
		options.remove.count = 1;
		error = run_rewrite(image, size, &options, &out, &out_size, message, sizeof(message));
		check(error == EINVAL, "-R of a loaded section is refused");
		check(strcmp(message, "cannot remove '.data': section is loaded") == 0, "the refusal says the section is loaded");

		/* An only list that leaves out a loaded section is refused. */
		options_clear(&options, message, sizeof(message));
		only[0] = ".text";
		options.only.names = only;
		options.only.count = 1;
		error = run_rewrite(image, size, &options, &out, &out_size, message, sizeof(message));
		check(error == EINVAL, "-j that leaves out a loaded section is refused");

		/* Removing the section that is not loaded works, and the loaded ones keep their place. */
		options_clear(&options, message, sizeof(message));
		removed[0] = ".comment";
		options.remove.names = removed;
		options.remove.count = 1;
		error = run_rewrite(image, size, &options, &out, &out_size, message, sizeof(message));
		check(error == 0, "-R of a section that is not loaded works");
		if (error == 0) {
			error = elf_file_open(out, out_size, &file);
			check(error == 0 && find_section(&file, ".comment") == (size_t)-1 && find_section(&file, ".data") == 2, ".comment is gone and .data remains");
			if (error == 0)
				elf_file_close(&file);
			free(out);
		}
	}
}

/* Tests that a section group follows the renumbering of sections and symbols. */
static void
test_group(void)
{
	static unsigned char image[4096];
	static unsigned char comment[2] = { 'c', 0 };
	static unsigned char text[2] = { 0x90, 0xc3 };
	static unsigned char strings[8] = { 0, 's', 'i', 'g', 0, 0, 0, 0 };
	unsigned char group[8];
	unsigned char symbols[72];
	struct spec_section sections[5];
	struct objcopy_options options;
	struct elf_file file;
	char message[256];
	const char *removed[1];
	unsigned char *out;
	size_t size;
	size_t out_size;
	size_t grp;
	int error;

	/* The group: flags COMDAT (1) and the member .text, which is section 2. */
	store32(group, 0, 1, 0);
	store32(group, 4, 2, 0);

	/* The symbols: null, the section symbol of .comment, and the signature sig in .text. */
	memset(symbols, 0, sizeof(symbols));
	symbols[24 + 4] = 3;			/* STB_LOCAL, STT_SECTION */
	store16(symbols, 24 + 6, 1, 0);	/* in .comment */
	store32(symbols, 48 + 0, 1, 0);		/* name "sig" */
	symbols[48 + 4] = 0x12;
	store16(symbols, 48 + 6, 2, 0);

	/* The file: .comment .text .group .symtab .strtab. */
	memset(sections, 0, sizeof(sections));
	sections[0].name = ".comment";
	sections[0].type = 1;
	sections[0].data = comment;
	sections[0].size = 2;
	sections[1].name = ".text";
	sections[1].type = 1;
	sections[1].flags = 6;
	sections[1].data = text;
	sections[1].size = 2;
	sections[2].name = ".group";
	sections[2].type = 17;
	sections[2].data = group;
	sections[2].size = 8;
	sections[2].link = 4;
	sections[2].info = 2;
	sections[2].entsize = 4;
	sections[3].name = ".symtab";
	sections[3].type = 2;
	sections[3].data = symbols;
	sections[3].size = 72;
	sections[3].link = 5;
	sections[3].info = 2;
	sections[3].entsize = 24;
	sections[4].name = ".strtab";
	sections[4].type = 3;
	sections[4].data = strings;
	sections[4].size = 8;
	size = build_elf(image, 1, 0, 1, sections, 5, NULL, 0);

	/* Removes .comment: .text becomes section 1, and the signature symbol 1. */
	options_clear(&options, message, sizeof(message));
	removed[0] = ".comment";
	options.remove.names = removed;
	options.remove.count = 1;
	error = run_rewrite(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "rewrite of a file with a group");
	if (error == 0) {
		error = elf_file_open(out, out_size, &file);
		check(error == 0, "the file with a group opens");
		if (error == 0) {
			grp = find_section(&file, ".group");
			check(grp == 2, ".group is section 2");
			if (grp == 2) {
				check(load32(out, (size_t)file.sections[grp].offset, 0) == 1, "the group flags are unchanged");
				check(load32(out, (size_t)file.sections[grp].offset + 4U, 0) == 1, "the group member is now section 1");
				check(file.sections[grp].info == 1, "the group signature is now symbol 1");
				check(file.sections[grp].link == 3, "the group links to the symbol table, section 3");
			}
			check(consistent(&file), "the file with a group is consistent");
			elf_file_close(&file);
		}
		free(out);
	}

	/* Removing a member of the group is refused. */
	removed[0] = ".text";
	error = run_rewrite(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "removing a group member is refused");
}

/* Damages the fixtures at random places and rewrites them: nothing may crash. */
static void
test_random(
	const char *directory)
{
	static const char *names[3] = { "sections.o", "rename.o", "binary.exe" };
	struct objcopy_options options;
	struct elf_file file;
	char message[256];
	const char *removed[1];
	const char *old_names[1];
	const char *new_names[1];
	unsigned char *data;
	unsigned char *copy;
	unsigned char *out;
	size_t size;
	size_t out_size;
	size_t which;
	size_t round;
	size_t position;
	size_t flips;
	int error;
	int opened;

	/* Damages each fixture a few hundred times. */
	opened = 0;
	for (which = 0;
	     which < 3;
	     which++) {
		data = read_file(directory, names[which], &size);
		if (data == NULL)
			continue;
		copy = malloc(size);
		for (round = 0;
		     round < 400;
		     round++) {
			memcpy(copy, data, size);
			flips = 1 + next_random() % 4;
			while (flips > 0) {
				/* The headers and tables are damaged more often than the contents. */
				position = next_random() % size;
				if (next_random() % 2 == 0)
					position = next_random() % 200;
				copy[position % size] = (unsigned char)next_random();
				flips--;
			}
			error = elf_file_open(copy, size, &file);
			if (error != 0)
				continue;
			opened++;
			options_clear(&options, message, sizeof(message));
			removed[0] = ".comment";
			old_names[0] = "f";
			new_names[0] = "a_much_longer_name";
			options.remove.names = removed;
			options.remove.count = 1;
			options.renames.old_names = old_names;
			options.renames.new_names = new_names;
			options.renames.count = 1;
			options.strip_debug = 1;
			options.strip_all = (round % 3) == 0;
			error = objcopy_rewrite_elf(&file, &options, &out, &out_size);
			if (error == 0)
				free(out);
			options.output_format = "binary";
			error = objcopy_write_binary(&file, &options, &out, &out_size);
			if (error == 0)
				free(out);
			elf_file_close(&file);
		}
		free(copy);
		free(data);
	}

	/* The test only means something when many damaged files still opened. */
	check(opened > 100, "many damaged files open and are rewritten without a crash");
}

/* Loads a 16-bit value from an offset in the given byte order. */
static uint16_t
load16(
	const unsigned char *buffer,
	size_t offset,
	int big_endian)
{
	if (big_endian)
		return (uint16_t)(((uint16_t)buffer[offset] << 8) | buffer[offset + 1]);

	return (uint16_t)(((uint16_t)buffer[offset + 1] << 8) | buffer[offset]);
}

/* Opens an ELF image in memory and runs objcopy_write_elf32 on it. */
static int
run_elf32(
	const unsigned char *image,
	size_t size,
	const struct objcopy_options *options,
	unsigned char **out,
	size_t *out_size,
	char *message,
	size_t message_size)
{
	struct elf_file file;
	int error;

	message[0] = '\0';
	error = elf_file_open(image, size, &file);
	if (error != 0) {
		snprintf(message, message_size, "not a valid ELF file");
		return error;
	}

	error = objcopy_write_elf32(&file, options, out, out_size);
	elf_file_close(&file);
	return error;
}

/* Tests -O elf32-powerpc on a hand-built ELF64, all refusal cases, and corrupt inputs. */
static void
test_elf32_powerpc(
	void)
{
	static unsigned char image[4096];
	static const unsigned char text_bytes[8] = { 0x38, 0x60, 0x00, 0x2a, 0x4e, 0x80, 0x00, 0x20 };
	static const unsigned char strtab_bytes[8] = { 0, '_', 's', 't', 'a', 'r', 't', 0 };
	unsigned char symtab_bytes[48];
	unsigned char extra[24];
	struct spec_section sections[3];
	struct spec_segment segments[1];
	struct objcopy_options options;
	struct elf_file out_file;
	struct elf_file_symbol sym;
	char message[256];
	unsigned char *out;
	size_t size;
	size_t out_size;
	size_t text_idx;
	size_t symtab_idx;
	size_t strtab_idx;
	size_t shstrtab_idx;
	uint32_t shoff;
	uint32_t sym_off;
	uint64_t shoff_val;
	int error;

	/* Builds a hand-crafted big-endian PPC64 ET_EXEC with 1 PT_LOAD, 8-byte .text, and 2 symbols. */
	/* build_elf places section 0 at offset 64 + 56 = 0x78; align vaddr/paddr mod 0x1000 to 0x78. */
	memset(symtab_bytes, 0, sizeof(symtab_bytes));
	store32(symtab_bytes, 24 + 0, 1, 1);		/* st_name "_start" */
	symtab_bytes[24 + 4] = 0x12;			/* STB_GLOBAL | STT_FUNC */
	symtab_bytes[24 + 5] = 0x02;			/* STV_HIDDEN */
	store16(symtab_bytes, 24 + 6, 1, 1);		/* st_shndx .text (section 1) */
	store64(symtab_bytes, 24 + 8, 0x01000078ULL, 1);
	store64(symtab_bytes, 24 + 16, 8ULL, 1);

	memset(sections, 0, sizeof(sections));
	sections[0].name = ".text";
	sections[0].type = ELF_FILE_SHT_PROGBITS;
	sections[0].flags = ELF_FILE_SHF_ALLOC | ELF_FILE_SHF_EXECINSTR;
	sections[0].addr = 0x01000078ULL;
	sections[0].data = text_bytes;
	sections[0].size = 8;
	sections[1].name = ".symtab";
	sections[1].type = ELF_FILE_SHT_SYMTAB;
	sections[1].data = symtab_bytes;
	sections[1].size = 48;
	sections[1].link = 3;				/* .strtab is section 3 */
	sections[1].info = 1;				/* 1 local symbol (null) */
	sections[1].entsize = 24;
	sections[2].name = ".strtab";
	sections[2].type = ELF_FILE_SHT_STRTAB;
	sections[2].data = strtab_bytes;
	sections[2].size = 8;

	segments[0].section = 0;
	segments[0].vaddr = 0x01000078ULL;
	segments[0].paddr = 0x01000078ULL;

	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	/* Sets PPC64 machine, e_flags=2, entry, OSABI/ABIVERSION, and non-trivial p_align=0x1000. */
	image[7] = 3;
	image[8] = 1;
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	store64(image, 24, 0x0100007cULL, 1);
	store32(image, 48, 2U, 1);
	store64(image, 64 + 48, 0x1000ULL, 1);

	options_clear(&options, message, sizeof(message));
	options.output_format = "elf32-powerpc";
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == 0, "elf32-powerpc converts valid PPC64 executable");
	if (error == 0) {
		/* Checks every ELF32 header field directly on raw bytes. */
		check(out_size >= 52U, "ELF32 output holds header");
		check(out[0] == 0x7f && out[1] == 'E' && out[2] == 'L' && out[3] == 'F', "ELF magic preserved");
		check(out[4] == ELF_FILE_CLASS32, "e_ident[EI_CLASS] is ELFCLASS32");
		check(out[5] == ELF_FILE_DATA2MSB, "e_ident[EI_DATA] is ELFDATA2MSB");
		check(out[6] == 1, "e_ident[EI_VERSION] is EV_CURRENT");
		check(out[7] == 3 && out[8] == 1, "osabi and abiversion preserved");
		check(load16(out, 16, 1) == ELF_FILE_ET_EXEC, "e_type is ET_EXEC");
		check(load16(out, 18, 1) == ELF_FILE_EM_PPC, "e_machine is EM_PPC");
		check(load32(out, 20, 1) == 1U, "e_version is 1");
		check(load32(out, 24, 1) == 0x0100007cU, "e_entry converted to 32-bit");
		check(load32(out, 28, 1) == 52U, "e_phoff is 52");
		shoff = load32(out, 32, 1);
		check(shoff + 5U * 40U == out_size, "e_shoff + 5*40 equals output size");
		check(load32(out, 36, 1) == 0U, "e_flags is 0");
		check(load16(out, 40, 1) == 52U, "e_ehsize is 52");
		check(load16(out, 42, 1) == 32U, "e_phentsize is 32");
		check(load16(out, 44, 1) == 1U, "e_phnum is 1");
		check(load16(out, 46, 1) == 40U, "e_shentsize is 40");
		check(load16(out, 48, 1) == 5U, "e_shnum is 5");
		check(load16(out, 50, 1) == 4U, "e_shstrndx is 4");

		/* Checks Elf32_Phdr[0] fields and alignment preservation. */
		check(load32(out, 52 + 0, 1) == ELF_FILE_PT_LOAD, "p_type is PT_LOAD");
		check(load32(out, 52 + 8, 1) == 0x01000078U, "p_vaddr is 0x01000078");
		check(load32(out, 52 + 12, 1) == 0x01000078U, "p_paddr is 0x01000078");
		check(load32(out, 52 + 16, 1) == 8U, "p_filesz is 8");
		check(load32(out, 52 + 20, 1) == 8U, "p_memsz is 8");
		check(load32(out, 52 + 24, 1) == 5U, "p_flags is PF_R|PF_X");
		check(load32(out, 52 + 28, 1) == 0x1000U, "p_align 0x1000 preserved");
		check((load32(out, 52 + 4, 1) % 0x1000U) == (load32(out, 52 + 8, 1) % 0x1000U),
		      "p_offset matches p_vaddr modulo p_align");

		/* Opens through elf_file_open and verifies sections, .text bytes, and Elf32_Sym layout. */
		error = elf_file_open(out, out_size, &out_file);
		check(error == 0, "ELF32 output opens cleanly");
		if (error == 0) {
			check(consistent(&out_file), "ELF32 output is consistent");
			text_idx = find_section(&out_file, ".text");
			symtab_idx = find_section(&out_file, ".symtab");
			strtab_idx = find_section(&out_file, ".strtab");
			shstrtab_idx = find_section(&out_file, ".shstrtab");
			check(text_idx == 1 && symtab_idx == 2 && strtab_idx == 3 && shstrtab_idx == 4,
			      "section order preserved");
			check(out_file.sections[text_idx].size == 8U &&
			      memcmp(out + out_file.sections[text_idx].offset, text_bytes, 8U) == 0,
			      ".text bytes preserved");
			check(out_file.sections[symtab_idx].entsize == 16U &&
			      out_file.sections[symtab_idx].size == 32U &&
			      out_file.sections[symtab_idx].link == 3U &&
			      out_file.sections[symtab_idx].info == 1U,
			      ".symtab header converted to 32-bit");

			/* Checks raw Elf32_Sym field order at entry 1 (st_name, st_value, st_size, st_info, st_other, st_shndx). */
			sym_off = (uint32_t)out_file.sections[symtab_idx].offset + 16U;
			check(load32(out, sym_off + 0, 1) == 1U, "Elf32_Sym st_name");
			check(load32(out, sym_off + 4, 1) == 0x01000078U, "Elf32_Sym st_value");
			check(load32(out, sym_off + 8, 1) == 8U, "Elf32_Sym st_size");
			check(out[sym_off + 12] == 0x12, "Elf32_Sym st_info");
			check(out[sym_off + 13] == 0x02, "Elf32_Sym st_other");
			check(load16(out, sym_off + 14, 1) == 1U, "Elf32_Sym st_shndx");

			error = elf_file_symbol(&out_file, symtab_idx, 1, &sym);
			check(error == 0 &&
			      strcmp(symbol_name(&out_file, symtab_idx, 1), "_start") == 0 &&
			      sym.value == 0x01000078ULL &&
			      sym.size == 8ULL &&
			      sym.visibility == ELF_FILE_STV_HIDDEN &&
			      sym.shndx == 1U,
			      "symbol decoded via elf_file_symbol");
			elf_file_close(&out_file);
		}
		free(out);
	}

	/* Refuses wrong class, endianness, machine, and type. */
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	image[4] = ELF_FILE_CLASS32;
	/* A raw ELF32 header is invalid for elf_file_open at 64-byte layout; build a real ELF32 to test class rejection. */
	size = build_elf(image, 0, 1, ELF_FILE_ET_EXEC, sections, 1, segments, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "-O elf32-powerpc needs a big-endian PowerPC64 executable") == 0,
	      "ELF32 input refused");

	size = build_elf(image, 1, 0, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 0);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "-O elf32-powerpc needs a big-endian PowerPC64 executable") == 0,
	      "little-endian PPC64 input refused");

	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_X86_64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "-O elf32-powerpc needs a big-endian PowerPC64 executable") == 0,
	      "wrong machine refused");

	size = build_elf(image, 1, 1, ELF_FILE_ET_DYN, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "-O elf32-powerpc needs a big-endian PowerPC64 executable") == 0,
	      "ET_DYN refused");

	size = build_elf(image, 1, 1, ELF_FILE_ET_REL, sections, 3, NULL, 0);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "-O elf32-powerpc needs a big-endian PowerPC64 executable") == 0,
	      "ET_REL refused");

	/* Refuses values >= 2^32 in entry, segment, section, and symbol fields. */
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	store64(image, 24, 0x100000000ULL, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "value does not fit in ELF32") == 0,
	      "64-bit e_entry refused");

	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	store64(image, 64 + 16, 0x100000000ULL, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "value does not fit in ELF32") == 0,
	      "64-bit p_vaddr refused");

	sections[0].addr = 0x100000000ULL;
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "value does not fit in ELF32") == 0,
	      "64-bit sh_addr refused");
	sections[0].addr = 0x01000000ULL;

	store64(symtab_bytes, 24 + 8, 0x100000000ULL, 1);
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "value does not fit in ELF32") == 0,
	      "64-bit st_value refused");
	store64(symtab_bytes, 24 + 8, 0x01000000ULL, 1);

	store64(symtab_bytes, 24 + 16, 0x100000000ULL, 1);
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL && strcmp(message, "value does not fit in ELF32") == 0,
	      "64-bit st_size refused");
	store64(symtab_bytes, 24 + 16, 8ULL, 1);

	/* Refuses SHT_REL, SHT_RELA, and SHT_DYNAMIC sections. */
	memset(extra, 0, sizeof(extra));
	sections[1].name = ".rela.text";
	sections[1].type = ELF_FILE_SHT_RELA;
	sections[1].data = extra;
	sections[1].size = 24;
	sections[1].entsize = 24;
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 2, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "SHT_RELA refused");

	sections[1].name = ".rel.text";
	sections[1].type = ELF_FILE_SHT_REL;
	sections[1].size = 16;
	sections[1].entsize = 16;
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 2, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "SHT_REL refused");

	sections[1].name = ".dynamic";
	sections[1].type = ELF_FILE_SHT_DYNAMIC;
	sections[1].size = 16;
	sections[1].entsize = 16;
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 2, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "SHT_DYNAMIC refused");

	/* Restore .symtab for corrupt header tests. */
	sections[1].name = ".symtab";
	sections[1].type = ELF_FILE_SHT_SYMTAB;
	sections[1].data = symtab_bytes;
	sections[1].size = 48;
	sections[1].link = 3;
	sections[1].info = 1;
	sections[1].entsize = 24;

	/* Corrupt headers: wrong symtab entsize, wrong e_ehsize, wrong e_phentsize, wrong e_shentsize, count > 65535, table out of bounds. */
	sections[1].entsize = 32;
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "wrong .symtab entsize refused");
	sections[1].entsize = 24;

	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	store16(image, 52, 60, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "wrong e_ehsize refused");

	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	store16(image, 54, 60, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "wrong e_phentsize refused");

	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	store16(image, 58, 72, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "wrong e_shentsize refused");

	/* e_shnum = 0 with section[0].sh_size = 65536 (> 65535) and table truncated -> refused. */
	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	store16(image, 60, 0, 1);
	shoff_val = ((uint64_t)load32(image, 40, 1) << 32) | load32(image, 44, 1);
	store64(image, (size_t)shoff_val + 32U, 65536ULL, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "section count > 65535 refused");

	size = build_elf(image, 1, 1, ELF_FILE_ET_EXEC, sections, 3, segments, 1);
	store16(image, 18, ELF_FILE_EM_PPC64, 1);
	store64(image, 40, size + 64U, 1);
	error = run_elf32(image, size, &options, &out, &out_size, message, sizeof(message));
	check(error == EINVAL, "e_shoff outside file refused");
}
