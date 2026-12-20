/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the ELF file reader of userland/base/common.
 *
 * usage: elf_file-test FIXTURE-DIRECTORY
 *
 * The directory holds the assembled fixtures.  Every expected value below is
 * written by hand from the fixture source (tests/fixtures/elf_file-x64.s) or
 * from the bytes the test lays out itself; none of them is copied from the
 * output of the code under test.  The last line printed is "checks N".
 */

#include "userland/base/common/elf_file.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many checks have been made so far. */
static unsigned long check_count;

/* How many checks have failed so far. */
static unsigned long failure_count;

/*
 * The hand-laid ELF64 file the dynamic array, load address and extended
 * index tests read, and its size.  It is built once by build_model.
 */
static unsigned char model_image[1024];
static size_t model_size;

/*
 * The hand-laid ELF32 big endian file and its size.  It is built once by
 * build_big32.
 */
static unsigned char big32_image[512];
static size_t big32_size;

/*
 * One file the random test damages: its bytes and the part of it that holds
 * the section header table, which is damaged more often than the rest.
 */
struct damage_base {
	const unsigned char *image;
	size_t size;
	size_t header_size;
	size_t table_offset;
	size_t table_size;
};

/*
 * The state of the random number generator of the random test.  It starts at
 * a fixed value, so every run damages the same bytes.
 */
static unsigned long random_state = 2463534242UL;

static void check(int condition, const char *what);
static void put16(unsigned char *buffer, size_t offset, uint16_t value, int big_endian);
static void put32(unsigned char *buffer, size_t offset, uint32_t value, int big_endian);
static void put64(unsigned char *buffer, size_t offset, uint64_t value, int big_endian);
static unsigned char *read_file(const char *directory, const char *name, size_t *size);
static size_t find_section(const struct elf_file *file, const char *name);
static void build_model(void);
static void build_big32(void);
static int open_mutated(const unsigned char *image, size_t size, size_t offset, int width, uint64_t value, struct elf_file *file, unsigned char **copy);
static void exercise(const struct elf_file *file);
static unsigned long next_random(void);
static void test_object(const unsigned char *image, size_t size);
static void test_object_damage(const unsigned char *image, size_t size);
static void test_big32(void);
static void test_truncation(const unsigned char *image, size_t size);
static void test_model(void);
static void test_random(const unsigned char *object, size_t object_size);

/*
 * Runs every test and prints the number of checks.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned char *object;
	size_t object_size;

	/* Refuses a call without the fixture directory. */
	if (argc != 2) {
		fprintf(stderr, "usage: elf_file-test FIXTURE-DIRECTORY\n");
		return 2;
	}

	/* Reads the assembled x86_64 object and lays out the two hand-made files. */
	object = read_file(argv[1], "elf_file-x64.o", &object_size);
	if (object == NULL) {
		fprintf(stderr, "cannot read the fixture elf_file-x64.o\n");
		return 2;
	}
	build_model();
	build_big32();

	/* Runs every test. */
	test_object(object, object_size);
	test_object_damage(object, object_size);
	test_big32();
	test_truncation(object, object_size);
	test_truncation(big32_image, big32_size);
	test_model();
	test_random(object, object_size);
	free(object);

	/* Reports the failures, if any. */
	if (failure_count != 0) {
		printf("%lu of %lu checks failed\n", failure_count, check_count);
		return 1;
	}

	/* Succeeded: reports how many checks were made. */
	printf("checks %lu\n", check_count);
	return 0;
}

/*
 * Counts one check and reports it when it fails.
 */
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

/*
 * Stores a 16-bit value at an offset in the given byte order.
 */
static void
put16(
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

/*
 * Stores a 32-bit value at an offset in the given byte order.
 */
static void
put32(
	unsigned char *buffer,
	size_t offset,
	uint32_t value,
	int big_endian)
{
	/* Stores the two halves in the order of the byte order. */
	if (big_endian) {
		put16(buffer, offset, (uint16_t)(value >> 16), 1);
		put16(buffer, offset + 2, (uint16_t)(value & 0xffff), 1);
	} else {
		put16(buffer, offset, (uint16_t)(value & 0xffff), 0);
		put16(buffer, offset + 2, (uint16_t)(value >> 16), 0);
	}
}

/*
 * Stores a 64-bit value at an offset in the given byte order.
 */
static void
put64(
	unsigned char *buffer,
	size_t offset,
	uint64_t value,
	int big_endian)
{
	/* Stores the two halves in the order of the byte order. */
	if (big_endian) {
		put32(buffer, offset, (uint32_t)(value >> 32), 1);
		put32(buffer, offset + 4, (uint32_t)(value & 0xffffffff), 1);
	} else {
		put32(buffer, offset, (uint32_t)(value & 0xffffffff), 0);
		put32(buffer, offset + 4, (uint32_t)(value >> 32), 0);
	}
}

/*
 * Reads a whole file into a buffer of exactly its size.
 *
 * The exact size lets the address sanitizer see every read past the end.
 */
static unsigned char *
read_file(
	const char *directory,
	const char *name,
	size_t *size)
{
	char path[1024];
	FILE *stream;
	long length;
	unsigned char *buffer;
	size_t got;

	/* Builds the path of the file. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);

	/* Opens the file. */
	stream = fopen(path, "rb");
	if (stream == NULL)
		return NULL;

	/* Measures the file. */
	fseek(stream, 0, SEEK_END);
	length = ftell(stream);
	fseek(stream, 0, SEEK_SET);
	if (length <= 0) {
		fclose(stream);
		return NULL;
	}

	/* Reads the file into a buffer of exactly its size. */
	buffer = malloc((size_t)length);
	if (buffer == NULL) {
		fclose(stream);
		return NULL;
	}
	got = fread(buffer, 1, (size_t)length, stream);
	fclose(stream);
	if (got != (size_t)length) {
		free(buffer);
		return NULL;
	}

	/* Succeeded: the bytes of the file. */
	*size = (size_t)length;
	return buffer;
}

/*
 * Finds a section by name; returns (size_t)-1 when there is none.
 */
static size_t
find_section(
	const struct elf_file *file,
	const char *name)
{
	size_t i;
	int different;

	/* Compares the name of every section. */
	for (i = 0;
	     i < file->section_count;
	     i++) {
		different = strcmp(elf_file_section_name(file, i), name);
		if (different == 0)
			return i;
	}

	/* No section has the name. */
	return (size_t)-1;
}

/*
 * Lays out the hand-made ELF64 little endian file.
 *
 * Layout (offset: content): 0 ELF header; 64 and 120 two program headers
 * (PT_LOAD of the first 232 bytes at virtual 0x1000, physical 0x8000, memory
 * size 0x100, and PT_DYNAMIC); 176 the dynamic array (DT_NEEDED 1, DT_NULL,
 * DT_SONAME 5); 224 eight bytes of .text; 232 four bytes of .outside; 240
 * .symtab (a null symbol and "sym", whose section index is the escape
 * 0xffff); 288 .strtab; 296 .shndx (the extended indexes 0 and 0x1234); 304
 * .shstrtab; 360 seven section headers.
 */
static void
build_model(void)
{
	unsigned char *b;
	size_t section;
	size_t i;

	/* Starts from zero bytes. */
	b = model_image;
	memset(model_image, 0, sizeof(model_image));
	model_size = 808;

	/* Writes the identification and the ELF header. */
	memcpy(b, "\177ELF", 4);
	b[4] = ELF_FILE_CLASS64;
	b[5] = ELF_FILE_DATA2LSB;
	b[6] = 1;
	put16(b, 16, ELF_FILE_ET_DYN, 0);
	put16(b, 18, ELF_FILE_EM_X86_64, 0);
	put32(b, 20, 1, 0);
	put64(b, 24, 0x10e0, 0);
	put64(b, 32, 64, 0);
	put64(b, 40, 360, 0);
	put16(b, 52, 64, 0);
	put16(b, 54, 56, 0);
	put16(b, 56, 2, 0);
	put16(b, 58, 64, 0);
	put16(b, 60, 7, 0);
	put16(b, 62, 6, 0);

	/* Writes the PT_LOAD program header. */
	put32(b, 64, ELF_FILE_PT_LOAD, 0);
	put32(b, 68, ELF_FILE_PF_R | ELF_FILE_PF_X, 0);
	put64(b, 72, 0, 0);
	put64(b, 80, 0x1000, 0);
	put64(b, 88, 0x8000, 0);
	put64(b, 96, 232, 0);
	put64(b, 104, 0x100, 0);
	put64(b, 112, 0x1000, 0);

	/* Writes the PT_DYNAMIC program header. */
	put32(b, 120, ELF_FILE_PT_DYNAMIC, 0);
	put32(b, 124, ELF_FILE_PF_R, 0);
	put64(b, 128, 176, 0);
	put64(b, 136, 0x10b0, 0);
	put64(b, 144, 0x80b0, 0);
	put64(b, 152, 48, 0);
	put64(b, 160, 48, 0);
	put64(b, 168, 8, 0);

	/* Writes the dynamic array: DT_NEEDED 1, DT_NULL, DT_SONAME 5. */
	put64(b, 176, ELF_FILE_DT_NEEDED, 0);
	put64(b, 184, 1, 0);
	put64(b, 192, ELF_FILE_DT_NULL, 0);
	put64(b, 200, 0, 0);
	put64(b, 208, ELF_FILE_DT_SONAME, 0);
	put64(b, 216, 5, 0);

	/* Writes the contents of .text and .outside. */
	for (i = 0;
	     i < 8;
	     i++)
		b[224 + i] = (unsigned char)(i + 1);
	for (i = 0;
	     i < 4;
	     i++)
		b[232 + i] = (unsigned char)(0xa0 + i);

	/* Writes .symtab: the null symbol and "sym" (global object, hidden). */
	put32(b, 264, 1, 0);
	b[268] = (unsigned char)((ELF_FILE_STB_GLOBAL << 4) | ELF_FILE_STT_OBJECT);
	b[269] = ELF_FILE_STV_HIDDEN;
	put16(b, 270, ELF_FILE_SHN_XINDEX, 0);
	put64(b, 272, 0x10e0, 0);
	put64(b, 280, 8, 0);

	/* Writes .strtab ("\0sym\0"), .shndx and .shstrtab. */
	memcpy(b + 288, "\0sym\0", 5);
	put32(b, 300, 0x1234, 0);
	memcpy(b + 304, "\0.text\0.outside\0.symtab\0.strtab\0.shndx\0.shstrtab\0", 49);

	/* Writes section 1, .text. */
	section = 360 + 64;
	put32(b, section, 1, 0);
	put32(b, section + 4, ELF_FILE_SHT_PROGBITS, 0);
	put64(b, section + 8, ELF_FILE_SHF_ALLOC | ELF_FILE_SHF_EXECINSTR, 0);
	put64(b, section + 16, 0x10e0, 0);
	put64(b, section + 24, 224, 0);
	put64(b, section + 32, 8, 0);

	/* Writes section 2, .outside, an allocated section no segment holds. */
	section = 360 + 2 * 64;
	put32(b, section, 7, 0);
	put32(b, section + 4, ELF_FILE_SHT_PROGBITS, 0);
	put64(b, section + 8, ELF_FILE_SHF_ALLOC, 0);
	put64(b, section + 16, 0x2000, 0);
	put64(b, section + 24, 232, 0);
	put64(b, section + 32, 4, 0);

	/* Writes section 3, .symtab, linked to .strtab. */
	section = 360 + 3 * 64;
	put32(b, section, 16, 0);
	put32(b, section + 4, ELF_FILE_SHT_SYMTAB, 0);
	put64(b, section + 24, 240, 0);
	put64(b, section + 32, 48, 0);
	put32(b, section + 40, 4, 0);
	put32(b, section + 44, 1, 0);
	put64(b, section + 56, 24, 0);

	/* Writes section 4, .strtab. */
	section = 360 + 4 * 64;
	put32(b, section, 24, 0);
	put32(b, section + 4, ELF_FILE_SHT_STRTAB, 0);
	put64(b, section + 24, 288, 0);
	put64(b, section + 32, 5, 0);

	/* Writes section 5, .shndx, the extended indexes of .symtab. */
	section = 360 + 5 * 64;
	put32(b, section, 32, 0);
	put32(b, section + 4, ELF_FILE_SHT_SYMTAB_SHNDX, 0);
	put64(b, section + 24, 296, 0);
	put64(b, section + 32, 8, 0);
	put32(b, section + 40, 3, 0);
	put64(b, section + 56, 4, 0);

	/* Writes section 6, .shstrtab. */
	section = 360 + 6 * 64;
	put32(b, section, 39, 0);
	put32(b, section + 4, ELF_FILE_SHT_STRTAB, 0);
	put64(b, section + 24, 304, 0);
	put64(b, section + 32, 49, 0);
}

/*
 * Lays out the hand-made ELF32 big endian file.
 *
 * Layout (offset: content): 0 ELF header; 52 four bytes of .text; 56
 * .shstrtab ("\0.text\0.shstrtab\0.rela\0.dynamic\0"); 88 .rela, one
 * relocation with an addend; 100 .dynamic, two entries; 116 five section
 * headers.
 */
static void
build_big32(void)
{
	unsigned char *b;
	size_t section;

	/* Starts from zero bytes. */
	b = big32_image;
	memset(big32_image, 0, sizeof(big32_image));
	big32_size = 316;

	/* Writes the identification and the ELF header. */
	memcpy(b, "\177ELF", 4);
	b[4] = ELF_FILE_CLASS32;
	b[5] = ELF_FILE_DATA2MSB;
	b[6] = 1;
	put16(b, 16, ELF_FILE_ET_EXEC, 1);
	put16(b, 18, ELF_FILE_EM_PPC, 1);
	put32(b, 20, 1, 1);
	put32(b, 24, 0x100, 1);
	put32(b, 32, 116, 1);
	put32(b, 36, 0x01020304, 1);
	put16(b, 40, 52, 1);
	put16(b, 42, 32, 1);
	put16(b, 46, 40, 1);
	put16(b, 48, 5, 1);
	put16(b, 50, 2, 1);

	/* Writes the contents of .text and .shstrtab. */
	b[52] = 0xde;
	b[53] = 0xad;
	b[54] = 0xbe;
	b[55] = 0xef;
	memcpy(b + 56, "\0.text\0.shstrtab\0.rela\0.dynamic\0", 32);

	/* Writes .rela: offset 0x10, symbol 5, type 3, addend -2. */
	put32(b, 88, 0x10, 1);
	put32(b, 92, (5 << 8) | 3, 1);
	put32(b, 96, 0xfffffffe, 1);

	/* Writes .dynamic: tag -2 with value 9, then DT_NULL. */
	put32(b, 100, 0xfffffffe, 1);
	put32(b, 104, 9, 1);
	put32(b, 108, ELF_FILE_DT_NULL, 1);
	put32(b, 112, 0, 1);

	/* Writes section 1, .text. */
	section = 116 + 40;
	put32(b, section, 1, 1);
	put32(b, section + 4, ELF_FILE_SHT_PROGBITS, 1);
	put32(b, section + 8, ELF_FILE_SHF_ALLOC | ELF_FILE_SHF_EXECINSTR, 1);
	put32(b, section + 12, 0x100, 1);
	put32(b, section + 16, 52, 1);
	put32(b, section + 20, 4, 1);
	put32(b, section + 32, 4, 1);

	/* Writes section 2, .shstrtab. */
	section = 116 + 2 * 40;
	put32(b, section, 7, 1);
	put32(b, section + 4, ELF_FILE_SHT_STRTAB, 1);
	put32(b, section + 16, 56, 1);
	put32(b, section + 20, 32, 1);

	/* Writes section 3, .rela, applying to .text. */
	section = 116 + 3 * 40;
	put32(b, section, 17, 1);
	put32(b, section + 4, ELF_FILE_SHT_RELA, 1);
	put32(b, section + 16, 88, 1);
	put32(b, section + 20, 12, 1);
	put32(b, section + 28, 1, 1);
	put32(b, section + 36, 12, 1);

	/* Writes section 4, .dynamic. */
	section = 116 + 4 * 40;
	put32(b, section, 23, 1);
	put32(b, section + 4, ELF_FILE_SHT_DYNAMIC, 1);
	put32(b, section + 16, 100, 1);
	put32(b, section + 20, 16, 1);
	put32(b, section + 36, 8, 1);
}

/*
 * Opens a damaged copy of a file: width bytes (2, 4 or 8) at offset are
 * replaced by value, little endian.
 *
 * Returns what elf_file_open returned.  The copy is returned too: the open
 * file reads from it, so the caller frees it after closing the file.
 */
static int
open_mutated(
	const unsigned char *image,
	size_t size,
	size_t offset,
	int width,
	uint64_t value,
	struct elf_file *file,
	unsigned char **copy)
{
	int error;

	/* Copies the file into a buffer of exactly its size. */
	*copy = malloc(size);
	memcpy(*copy, image, size);

	/* Replaces the bytes. */
	if (width == 2)
		put16(*copy, offset, (uint16_t)value, 0);
	else if (width == 4)
		put32(*copy, offset, (uint32_t)value, 0);
	else
		put64(*copy, offset, value, 0);

	/* Opens the damaged copy. */
	error = elf_file_open(*copy, size, file);

	/* Succeeded: what the open reported. */
	return error;
}

/*
 * Calls every reading function on every part of an open file.
 *
 * It makes no check of its own; under the sanitizers it shows that no part of
 * a file that was accepted can be read out of range.
 */
static void
exercise(
	const struct elf_file *file)
{
	struct elf_file_symbol symbol;
	struct elf_file_relocation relocation;
	int64_t tag;
	uint64_t value;
	size_t count;
	size_t i;
	size_t j;
	const char *text;

	/* Visits every section. */
	for (i = 0;
	     i < file->section_count + 2;
	     i++) {
		text = elf_file_section_name(file, i);
		if (text == NULL)
			abort();
		(void)elf_file_section_load_address(file, i);
		count = elf_file_entry_count(file, i);

		/* Reads every entry of the section as a symbol, as a relocation. */
		for (j = 0;
		     j < count + 1 && j < 64;
		     j++) {
			if (elf_file_symbol(file, i, j, &symbol) == 0) {
				text = elf_file_string(file, file->sections[i].link, symbol.name);
				(void)text;
			}
			(void)elf_file_relocation(file, i, j, &relocation);
		}
		(void)elf_file_string(file, i, 0);
		(void)elf_file_string(file, i, file->sections[i < file->section_count ? i : 0].size);
	}

	/* Reads the dynamic array. */
	count = elf_file_dynamic_count(file);
	for (i = 0;
	     i < count + 1;
	     i++)
		(void)elf_file_dynamic(file, i, &tag, &value);
}

/*
 * Returns the next number of the random sequence.
 */
static unsigned long
next_random(void)
{
	/* Steps the xorshift generator within 32 bits. */
	random_state ^= (random_state << 13) & 0xffffffffUL;
	random_state ^= random_state >> 17;
	random_state ^= (random_state << 5) & 0xffffffffUL;

	/* Succeeded: the next number. */
	return random_state;
}

/*
 * Tests the x86_64 object assembled from tests/fixtures/elf_file-x64.s.
 *
 * The source has: .text holding "pushq %rbp" (55), a label L, "call g" (e8
 * and a 32-bit field) and "ret" (c3), so 7 bytes; the global function f
 * (offset 0, size 7); the local label L (offset 1); the undefined global g;
 * .data holding the quad 0x1122334455667788; and one relocation, in
 * .rela.text, for the field of the call at offset 2, an R_X86_64_PLT32 (4)
 * against g with addend -4.
 */
static void
test_object(
	const unsigned char *image,
	size_t size)
{
	struct elf_file file;
	struct elf_file_symbol symbol;
	struct elf_file_relocation relocation;
	size_t text;
	size_t data;
	size_t rela;
	size_t symtab;
	size_t strtab;
	size_t shstrtab;
	size_t i;
	size_t count;
	size_t f_index;
	size_t l_index;
	size_t g_index;
	const char *name;
	int64_t tag;
	uint64_t value;
	int error;
	int missing;
	static const unsigned char text_bytes[7] = { 0x55, 0xe8, 0, 0, 0, 0, 0xc3 };
	static const unsigned char data_bytes[8] = { 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11 };

	/* Opens the object. */
	error = elf_file_open(image, size, &file);
	check(error == 0, "the x86_64 object opens");
	if (error != 0)
		return;

	/* Checks the header: ELF64, little endian, relocatable, x86_64. */
	check(file.is64 == 1, "x86_64 object: class 64");
	check(file.big_endian == 0, "x86_64 object: little endian");
	check(file.header.type == ELF_FILE_ET_REL, "x86_64 object: type REL");
	check(file.header.machine == 62, "x86_64 object: machine 62");
	check(file.header.entry == 0, "x86_64 object: entry 0");
	check(file.segment_count == 0, "x86_64 object: no segments");

	/* Finds the sections the source makes. */
	text = find_section(&file, ".text");
	data = find_section(&file, ".data");
	rela = find_section(&file, ".rela.text");
	symtab = find_section(&file, ".symtab");
	strtab = find_section(&file, ".strtab");
	shstrtab = find_section(&file, ".shstrtab");
	check(text != (size_t)-1, "x86_64 object: has .text");
	check(data != (size_t)-1, "x86_64 object: has .data");
	check(rela != (size_t)-1, "x86_64 object: has .rela.text");
	check(symtab != (size_t)-1, "x86_64 object: has .symtab");
	check(strtab != (size_t)-1, "x86_64 object: has .strtab");
	check(shstrtab != (size_t)-1, "x86_64 object: has .shstrtab");
	check(file.section_count >= 7, "x86_64 object: at least 7 sections");
	check(strcmp(elf_file_section_name(&file, 0), "") == 0, "section 0 has no name");
	check(file.header.shstrndx == shstrtab, "x86_64 object: e_shstrndx is .shstrtab");
	missing = 0;
	if (text == (size_t)-1)
		missing = 1;
	if (data == (size_t)-1)
		missing = 1;
	if (rela == (size_t)-1)
		missing = 1;
	if (symtab == (size_t)-1)
		missing = 1;
	if (strtab == (size_t)-1)
		missing = 1;
	if (shstrtab == (size_t)-1)
		missing = 1;
	if (missing) {
		elf_file_close(&file);
		return;
	}

	/* Checks the contents of .text and .data. */
	check(file.sections[text].type == ELF_FILE_SHT_PROGBITS, ".text is PROGBITS");
	check((file.sections[text].flags & ELF_FILE_SHF_EXECINSTR) != 0, ".text is executable");
	check(file.sections[text].size == 7, ".text is 7 bytes");
	check(memcmp(image + file.sections[text].offset, text_bytes, 7) == 0, ".text bytes are 55 e8 00 00 00 00 c3");
	check(file.sections[data].size == 8, ".data is 8 bytes");
	check(memcmp(image + file.sections[data].offset, data_bytes, 8) == 0, ".data bytes are the little endian quad");
	check((file.sections[data].flags & ELF_FILE_SHF_WRITE) != 0, ".data is writable");

	/* Checks the symbols, found by name through the linked string table. */
	check(file.sections[symtab].link == strtab, ".symtab links to .strtab");
	count = elf_file_entry_count(&file, symtab);
	check(count >= 4, "the symbol table has at least 4 symbols");
	f_index = l_index = g_index = (size_t)-1;
	for (i = 0;
	     i < count;
	     i++) {
		error = elf_file_symbol(&file, symtab, i, &symbol);
		check(error == 0, "every symbol of the table reads");
		if (error != 0)
			continue;
		name = elf_file_string(&file, file.sections[symtab].link, symbol.name);
		if (name == NULL) {
			check(0, "every symbol name is inside .strtab");
			continue;
		}
		if (strcmp(name, "f") == 0)
			f_index = i;
		if (strcmp(name, "L") == 0)
			l_index = i;
		if (strcmp(name, "g") == 0)
			g_index = i;
	}
	check(f_index != (size_t)-1, "the symbol f is present");
	check(l_index != (size_t)-1, "the symbol L is present");
	check(g_index != (size_t)-1, "the symbol g is present");
	if (f_index != (size_t)-1) {
		elf_file_symbol(&file, symtab, f_index, &symbol);
		check(symbol.bind == ELF_FILE_STB_GLOBAL, "f is global");
		check(symbol.type == ELF_FILE_STT_FUNC, "f is a function");
		check(symbol.value == 0, "f is at offset 0");
		check(symbol.size == 7, "f is 7 bytes");
		check(symbol.shndx == text, "f is in .text");
		check(symbol.visibility == ELF_FILE_STV_DEFAULT, "f has default visibility");
	}
	if (l_index != (size_t)-1) {
		elf_file_symbol(&file, symtab, l_index, &symbol);
		check(symbol.bind == ELF_FILE_STB_LOCAL, "L is local");
		check(symbol.value == 1, "L is at offset 1");
		check(symbol.shndx == text, "L is in .text");
	}
	if (g_index != (size_t)-1) {
		elf_file_symbol(&file, symtab, g_index, &symbol);
		check(symbol.bind == ELF_FILE_STB_GLOBAL, "g is global");
		check(symbol.shndx == ELF_FILE_SHN_UNDEF, "g is undefined");
	}

	/* Checks the one relocation: PLT32 against g, addend -4, at offset 2. */
	check(file.sections[rela].type == ELF_FILE_SHT_RELA, ".rela.text is RELA");
	check(file.sections[rela].link == symtab, ".rela.text links to .symtab");
	check(file.sections[rela].info == text, ".rela.text applies to .text");
	check(elf_file_entry_count(&file, rela) == 1, ".rela.text has 1 entry");
	error = elf_file_relocation(&file, rela, 0, &relocation);
	check(error == 0, "the relocation reads");
	if (error == 0) {
		check(relocation.offset == 2, "the relocation is at offset 2");
		check(relocation.type == 4, "the relocation type is 4 (PLT32)");
		check(relocation.addend == -4, "the relocation addend is -4");
		check(relocation.has_addend == 1, "a RELA entry has an addend");
		check(relocation.symbol == g_index, "the relocation is against g");
	}
	check(elf_file_relocation(&file, rela, 1, &relocation) == EINVAL, "relocation 1 is out of range");
	check(elf_file_relocation(&file, symtab, 0, &relocation) == EINVAL, "a symbol table is no relocation table");
	check(elf_file_symbol(&file, text, 0, &symbol) == EINVAL, ".text is no symbol table");
	check(elf_file_symbol(&file, symtab, count, &symbol) == EINVAL, "the symbol past the end is refused");
	check(elf_file_symbol(&file, 1000, 0, &symbol) == EINVAL, "a symbol of a missing section is refused");

	/* Checks the parts an object does not have and the out-of-range answers. */
	check(elf_file_dynamic_count(&file) == 0, "an object has no dynamic array");
	check(elf_file_dynamic(&file, 0, &tag, &value) == EINVAL, "an object has no dynamic entry");
	check(strcmp(elf_file_section_name(&file, 1000), "") == 0, "a missing section has the name \"\"");
	check(elf_file_string(&file, 1000, 0) == NULL, "a string of a missing section is NULL");
	check(elf_file_string(&file, text, 0) == NULL, "a string in a non-string section is NULL");
	check(elf_file_string(&file, shstrtab, 100000) == NULL, "a string past the table is NULL");
	check(elf_file_string(&file, shstrtab, file.sections[shstrtab].size) == NULL, "a string at the end of the table is NULL");
	check(elf_file_entry_count(&file, 1000) == 0, "a missing section has no entries");
	check(elf_file_entry_count(&file, text) == 0, ".text has no entry size, so no entries");
	check(elf_file_section_load_address(&file, text) == 0, "an object section is loaded at its address, 0");
	check(elf_file_section_load_address(&file, 1000) == 0, "a missing section is loaded at 0");

	/* Closes the file, and again to show a second close is harmless. */
	elf_file_close(&file);
	check(file.sections == NULL && file.section_count == 0, "a closed file is empty");
	elf_file_close(&file);
}

/*
 * Tests that fields of the object moved out of range are refused.
 *
 * The positions are those of the ELF64 layout: the section header table
 * offset at 40 of the header, e_phoff at 32, e_shentsize 58, e_shnum 60,
 * e_shstrndx 62, e_phnum 56; in a section header, sh_offset at 24, sh_size at
 * 32 and sh_link at 40.
 */
static void
test_object_damage(
	const unsigned char *image,
	size_t size)
{
	struct elf_file file;
	struct elf_file_symbol symbol;
	unsigned char *copy;
	size_t shoff;
	size_t text;
	size_t symtab;
	size_t shstrtab;
	size_t last;
	int error;

	/* Reads where the section headers are, and which section is which. */
	error = elf_file_open(image, size, &file);
	if (error != 0) {
		check(0, "the object opens for the damage tests");
		return;
	}
	shoff = (size_t)file.header.shoff;
	text = find_section(&file, ".text");
	symtab = find_section(&file, ".symtab");
	shstrtab = find_section(&file, ".shstrtab");
	last = file.sections[shstrtab].offset + file.sections[shstrtab].size - 1;
	elf_file_close(&file);

	/* Moves the section header table out of the file. */
	error = open_mutated(image, size, 40, 8, size, &file, &copy);
	check(error == EINVAL, "e_shoff at the end of the file is refused");
	free(copy);
	error = open_mutated(image, size, 40, 8, (uint64_t)-1, &file, &copy);
	check(error == EINVAL, "e_shoff of 2^64-1 is refused");
	free(copy);
	error = open_mutated(image, size, 40, 8, size - 8, &file, &copy);
	check(error == EINVAL, "e_shoff with half a table in the file is refused");
	free(copy);

	/* Damages the counts and the entry size of the section header table. */
	error = open_mutated(image, size, 60, 2, 0xfff0, &file, &copy);
	check(error == EINVAL, "e_shnum of 0xfff0 is refused");
	free(copy);
	error = open_mutated(image, size, 58, 2, 10, &file, &copy);
	check(error == EINVAL, "e_shentsize of 10 is refused");
	free(copy);
	error = open_mutated(image, size, 62, 2, 100, &file, &copy);
	check(error == EINVAL, "e_shstrndx past the sections is refused");
	free(copy);
	error = open_mutated(image, size, 62, 2, 0xffff, &file, &copy);
	check(error == EINVAL || strcmp(elf_file_section_name(&file, 1), "") == 0, "e_shstrndx escape to a section 0 whose link is 0 gives no names");
	if (error == 0)
		elf_file_close(&file);
	free(copy);

	/* Moves the data of .text out of the file. */
	error = open_mutated(image, size, shoff + text * 64 + 32, 8, (uint64_t)-1, &file, &copy);
	check(error == EINVAL, "sh_size of 2^64-1 is refused");
	free(copy);
	error = open_mutated(image, size, shoff + text * 64 + 24, 8, size, &file, &copy);
	check(error == EINVAL, "sh_offset at the end of the file is refused");
	free(copy);
	error = open_mutated(image, size, shoff + text * 64 + 24, 8, (uint64_t)-1, &file, &copy);
	check(error == EINVAL, "sh_offset of 2^64-1 is refused");
	free(copy);

	/* Refuses program headers that have no table. */
	error = open_mutated(image, size, 56, 2, 1, &file, &copy);
	check(error == EINVAL, "e_phnum 1 with e_phoff 0 is refused");
	free(copy);

	/* A link to a section that does not exist opens, and finds no strings. */
	error = open_mutated(image, size, shoff + symtab * 64 + 40, 4, 0x7fffffff, &file, &copy);
	check(error == 0, "an sh_link out of range does not stop the open");
	if (error == 0) {
		check(elf_file_symbol(&file, symtab, 1, &symbol) == 0, "a symbol still reads");
		check(elf_file_string(&file, file.sections[symtab].link, symbol.name) == NULL, "its name is NULL");
		elf_file_close(&file);
	}
	free(copy);

	/* A name offset out of range gives the name "". */
	error = open_mutated(image, size, shoff + text * 64, 4, 0xffffff, &file, &copy);
	check(error == 0, "an sh_name out of range does not stop the open");
	if (error == 0) {
		check(strcmp(elf_file_section_name(&file, text), "") == 0, "its name is \"\"");
		elf_file_close(&file);
	}
	free(copy);

	/* A name table whose last string is not terminated gives the name "". */
	error = open_mutated(image, size, last, 2, 'x', &file, &copy);
	check(error == 0, "an unterminated name table opens");
	if (error == 0) {
		check(strcmp(elf_file_section_name(&file, shstrtab), "") == 0, "the unterminated name is \"\"");
		check(strcmp(elf_file_section_name(&file, text), ".text") == 0, "a terminated name still reads");
		elf_file_close(&file);
	}
	free(copy);
}

/*
 * Tests the hand-made ELF32 big endian file.
 *
 * Every expected value is read off the layout in build_big32.
 */
static void
test_big32(void)
{
	struct elf_file file;
	struct elf_file file2;
	struct elf_file_relocation relocation;
	unsigned char *copy;
	int64_t tag;
	uint64_t value;
	size_t text;
	int error;
	static const unsigned char text_bytes[4] = { 0xde, 0xad, 0xbe, 0xef };

	/* Opens the file. */
	error = elf_file_open(big32_image, big32_size, &file);
	check(error == 0, "the ELF32 big endian file opens");
	if (error != 0)
		return;

	/* Checks the header decoded from big endian. */
	check(file.is64 == 0, "ELF32: class 32");
	check(file.big_endian == 1, "ELF32: big endian");
	check(file.header.type == ELF_FILE_ET_EXEC, "ELF32: type EXEC");
	check(file.header.machine == 20, "ELF32: machine 20");
	check(file.header.version == 1, "ELF32: version 1");
	check(file.header.entry == 0x100, "ELF32: entry 0x100");
	check(file.header.flags == 0x01020304, "ELF32: flags 0x01020304");
	check(file.header.shoff == 116, "ELF32: shoff 116");
	check(file.header.shentsize == 40, "ELF32: shentsize 40");
	check(file.header.shnum == 5, "ELF32: shnum 5");
	check(file.header.shstrndx == 2, "ELF32: shstrndx 2");
	check(file.section_count == 5, "ELF32: 5 sections");
	check(file.segment_count == 0, "ELF32: no segments");

	/* Checks the sections decoded from big endian. */
	check(strcmp(elf_file_section_name(&file, 0), "") == 0, "ELF32: section 0 has no name");
	check(strcmp(elf_file_section_name(&file, 1), ".text") == 0, "ELF32: section 1 is .text");
	check(strcmp(elf_file_section_name(&file, 2), ".shstrtab") == 0, "ELF32: section 2 is .shstrtab");
	text = 1;
	check(file.sections[text].type == ELF_FILE_SHT_PROGBITS, "ELF32: .text is PROGBITS");
	check(file.sections[text].flags == (ELF_FILE_SHF_ALLOC | ELF_FILE_SHF_EXECINSTR), "ELF32: .text flags");
	check(file.sections[text].addr == 0x100, "ELF32: .text address");
	check(file.sections[text].offset == 52, "ELF32: .text offset");
	check(file.sections[text].size == 4, "ELF32: .text size");
	check(file.sections[text].addralign == 4, "ELF32: .text alignment");
	check(memcmp(big32_image + file.sections[text].offset, text_bytes, 4) == 0, "ELF32: .text bytes");
	check(elf_file_section_load_address(&file, text) == 0x100, "ELF32: no segment, load address is the address");

	/* Checks the relocation with an addend: the 32-bit info splits at 8. */
	check(strcmp(elf_file_section_name(&file, 3), ".rela") == 0, "ELF32: section 3 is .rela");
	check(elf_file_entry_count(&file, 3) == 1, "ELF32: .rela has 1 entry");
	error = elf_file_relocation(&file, 3, 0, &relocation);
	check(error == 0, "ELF32: the relocation reads");
	check(relocation.offset == 0x10, "ELF32: relocation offset");
	check(relocation.symbol == 5, "ELF32: relocation symbol is info >> 8");
	check(relocation.type == 3, "ELF32: relocation type is info & 0xff");
	check(relocation.addend == -2 && relocation.has_addend == 1, "ELF32: relocation addend -2");

	/* The same bytes as a REL table have no addend and 8-byte entries. */
	copy = malloc(big32_size);
	memcpy(copy, big32_image, big32_size);
	put32(copy, 116 + 3 * 40 + 4, ELF_FILE_SHT_REL, 1);
	put32(copy, 116 + 3 * 40 + 36, 8, 1);
	error = elf_file_open(copy, big32_size, &file2);
	check(error == 0, "ELF32: the REL variant opens");
	if (error == 0) {
		error = elf_file_relocation(&file2, 3, 0, &relocation);
		check(error == 0, "ELF32: the REL entry reads");
		check(relocation.symbol == 5 && relocation.type == 3, "ELF32: the REL entry splits the same way");
		check(relocation.has_addend == 0 && relocation.addend == 0, "ELF32: a REL entry has no addend");
		check(elf_file_entry_count(&file2, 3) == 1, "ELF32: 12 bytes of 8-byte entries is 1 entry");
		elf_file_close(&file2);
	}
	free(copy);

	/* Checks the dynamic section of a file without segments, signed tag. */
	check(elf_file_dynamic_count(&file) == 2, "ELF32: 2 dynamic entries, DT_NULL included");
	error = elf_file_dynamic(&file, 0, &tag, &value);
	check(error == 0 && tag == -2 && value == 9, "ELF32: dynamic entry 0 is tag -2, value 9");
	error = elf_file_dynamic(&file, 1, &tag, &value);
	check(error == 0 && tag == ELF_FILE_DT_NULL, "ELF32: dynamic entry 1 is DT_NULL");
	exercise(&file);
	elf_file_close(&file);
}

/*
 * Tests that every strict prefix of a file is refused.
 *
 * Both files have their section header table at the end, so a file cut
 * anywhere is missing part of it.  Each prefix is a buffer of exactly its
 * size, so the address sanitizer sees any read past the cut.
 */
static void
test_truncation(
	const unsigned char *image,
	size_t size)
{
	struct elf_file file;
	struct elf_file empty;
	unsigned char *copy;
	size_t length;
	size_t refused;
	size_t left_behind;
	int different;
	int error;

	/* Opens every strict prefix, from 1 byte to all but the last. */
	memset(&empty, 0, sizeof(empty));
	refused = 0;
	left_behind = 0;
	for (length = 1;
	     length < size;
	     length++) {
		copy = malloc(length);
		memcpy(copy, image, length);
		memset(&file, 0xa5, sizeof(file));
		error = elf_file_open(copy, length, &file);
		if (error == EINVAL)
			refused++;
		if (error != 0) {
			different = memcmp(&file, &empty, sizeof(file));
			if (different != 0)
				left_behind++;
		}
		if (error == 0)
			elf_file_close(&file);
		free(copy);
	}

	/* Every prefix must have been refused, and left file zeroed. */
	check(refused == size - 1, "every truncated file is refused with EINVAL");
	check(left_behind == 0, "a refused file is left zeroed");
}

/*
 * Tests the dynamic array, the load address and the escape values.
 *
 * Expected values are read off the layout in build_model.
 */
static void
test_model(void)
{
	struct elf_file file;
	struct elf_file_symbol symbol;
	unsigned char *copy;
	size_t text;
	size_t outside;
	size_t symtab;
	int64_t tag;
	uint64_t value;
	int error;

	/* Opens the file and checks the tables. */
	error = elf_file_open(model_image, model_size, &file);
	check(error == 0, "the model file opens");
	if (error != 0)
		return;
	check(file.section_count == 7, "model: 7 sections");
	check(file.segment_count == 2, "model: 2 segments");
	check(file.segments[0].type == ELF_FILE_PT_LOAD, "model: segment 0 is PT_LOAD");
	check(file.segments[0].vaddr == 0x1000, "model: PT_LOAD vaddr");
	check(file.segments[0].paddr == 0x8000, "model: PT_LOAD paddr");
	check(file.segments[0].memsz == 0x100, "model: PT_LOAD memsz");
	check(file.segments[0].flags == (ELF_FILE_PF_R | ELF_FILE_PF_X), "model: PT_LOAD flags");
	text = find_section(&file, ".text");
	outside = find_section(&file, ".outside");
	symtab = find_section(&file, ".symtab");
	check(text == 1 && outside == 2 && symtab == 3, "model: section names");

	/* Checks the dynamic array: the entries up to and including DT_NULL. */
	check(elf_file_dynamic_count(&file) == 2, "model: 2 dynamic entries, DT_NULL included");
	error = elf_file_dynamic(&file, 0, &tag, &value);
	check(error == 0 && tag == ELF_FILE_DT_NEEDED && value == 1, "model: entry 0 is DT_NEEDED 1");
	error = elf_file_dynamic(&file, 1, &tag, &value);
	check(error == 0 && tag == ELF_FILE_DT_NULL, "model: entry 1 is DT_NULL");
	check(elf_file_dynamic(&file, 2, &tag, &value) == EINVAL, "model: nothing after DT_NULL is an entry");

	/* Checks the load address: the physical address of the segment plus the
	 * distance into it; a section no segment holds keeps its address. */
	check(elf_file_section_load_address(&file, text) == 0x8000 + 0xe0, "model: .text load address is paddr + (addr - vaddr)");
	check(elf_file_section_load_address(&file, outside) == 0x2000, "model: .outside is held by no segment");
	check(elf_file_section_load_address(&file, symtab) == 0, "model: a section that is not allocated keeps its address");

	/* Checks the extended section index of "sym". */
	error = elf_file_symbol(&file, symtab, 1, &symbol);
	check(error == 0, "model: sym reads");
	check(strcmp(elf_file_string(&file, 4, symbol.name), "sym") == 0, "model: sym has its name");
	check(symbol.bind == ELF_FILE_STB_GLOBAL && symbol.type == ELF_FILE_STT_OBJECT, "model: sym is a global object");
	check(symbol.visibility == ELF_FILE_STV_HIDDEN, "model: sym is hidden");
	check(symbol.value == 0x10e0 && symbol.size == 8, "model: sym value and size");
	check(symbol.shndx == 0x1234, "model: sym section index is resolved through .shndx");
	elf_file_close(&file);

	/* Without the extended index table the escape stays as it is. */
	error = open_mutated(model_image, model_size, 360 + 5 * 64 + 4, 4, ELF_FILE_SHT_PROGBITS, &file, &copy);
	if (error == 0) {
		elf_file_symbol(&file, symtab, 1, &symbol);
		check(symbol.shndx == ELF_FILE_SHN_XINDEX, "model: no .shndx keeps the escape");
		elf_file_close(&file);
	} else {
		check(0, "model: the file without .shndx opens");
	}
	free(copy);

	/* A .shndx too short for the symbol is refused. */
	error = open_mutated(model_image, model_size, 360 + 5 * 64 + 32, 8, 4, &file, &copy);
	if (error == 0) {
		check(elf_file_symbol(&file, symtab, 1, &symbol) == EINVAL, "model: a short .shndx refuses the symbol");
		elf_file_close(&file);
	} else {
		check(0, "model: the file with a short .shndx opens");
	}
	free(copy);

	/* An extended index in the reserved range is kept as it is. */
	error = open_mutated(model_image, model_size, 300, 4, 0xfff1, &file, &copy);
	if (error == 0) {
		error = elf_file_symbol(&file, symtab, 1, &symbol);
		check(error == 0 && symbol.shndx == 0xfff1, "model: an extended index of 0xfff1 is kept whole");
		elf_file_close(&file);
	} else {
		check(0, "model: the file with a 0xfff1 .shndx entry opens");
	}
	free(copy);

	/* An extended index over 16 bits is kept as it is. */
	error = open_mutated(model_image, model_size, 300, 4, 0x10005, &file, &copy);
	if (error == 0) {
		error = elf_file_symbol(&file, symtab, 1, &symbol);
		check(error == 0 && symbol.shndx == 0x10005, "model: an extended index of 0x10005 is kept whole");
		elf_file_close(&file);
	} else {
		check(0, "model: the file with a wide .shndx entry opens");
	}
	free(copy);

	/* A .shndx linked to another table is not used for this one. */
	error = open_mutated(model_image, model_size, 360 + 5 * 64 + 40, 4, 1, &file, &copy);
	if (error == 0) {
		elf_file_symbol(&file, symtab, 1, &symbol);
		check(symbol.shndx == ELF_FILE_SHN_XINDEX, "model: a .shndx linked elsewhere keeps the escape");
		elf_file_close(&file);
	} else {
		check(0, "model: the file with a .shndx linked elsewhere opens");
	}
	free(copy);

	/* A section is held by a segment only when all of it is. */
	error = open_mutated(model_image, model_size, 360 + 64 + 32, 8, 0x20, &file, &copy);
	if (error == 0) {
		check(elf_file_section_load_address(&file, text) == 0x80e0, "model: a section ending at the end of the segment is held");
		elf_file_close(&file);
	} else {
		check(0, "model: the file with a 0x20-byte .text opens");
	}
	free(copy);
	error = open_mutated(model_image, model_size, 360 + 64 + 32, 8, 0x21, &file, &copy);
	if (error == 0) {
		check(elf_file_section_load_address(&file, text) == 0x10e0, "model: a section one byte past the segment is not held");
		elf_file_close(&file);
	} else {
		check(0, "model: the file with a 0x21-byte .text opens");
	}
	free(copy);

	/* A section starting past the end of the segment is not held. */
	copy = malloc(model_size);
	memcpy(copy, model_image, model_size);
	put64(copy, 360 + 64 + 16, 0x1101, 0);
	put64(copy, 360 + 64 + 32, 0, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: the file with an empty .text past the segment opens");
	if (error == 0) {
		check(elf_file_section_load_address(&file, text) == 0x1101, "model: an empty section past the segment is not held");
		elf_file_close(&file);
	}

	/* A section of size 0 at the end of the segment is not held. */
	memcpy(copy, model_image, model_size);
	put64(copy, 360 + 64 + 16, 0x1100, 0);
	put64(copy, 360 + 64 + 32, 0, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: the file with an empty .text at the segment end opens");
	if (error == 0) {
		check(elf_file_section_load_address(&file, text) == 0x1100, "model: an empty section at the segment end is not held");
		elf_file_close(&file);
	}

	/* A section of size 0 inside the segment is held. */
	memcpy(copy, model_image, model_size);
	put64(copy, 360 + 64 + 16, 0x10ff, 0);
	put64(copy, 360 + 64 + 32, 0, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: the file with an empty .text inside the segment opens");
	if (error == 0) {
		check(elf_file_section_load_address(&file, text) == 0x80ff, "model: an empty section inside the segment is held");
		elf_file_close(&file);
	}

	/* A section that is not allocated is not placed by the segments. */
	memcpy(copy, model_image, model_size);
	put64(copy, 360 + 3 * 64 + 16, 0x1010, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: the file with an addressed .symtab opens");
	if (error == 0) {
		check(elf_file_section_load_address(&file, symtab) == 0x1010, "model: a section without SHF_ALLOC keeps its address");
		elf_file_close(&file);
	}
	free(copy);

	/* e_shnum of 0 takes the count from section 0. */
	copy = malloc(model_size);
	memcpy(copy, model_image, model_size);
	put16(copy, 60, 0, 0);
	put64(copy, 360 + 32, 7, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: e_shnum 0 opens");
	if (error == 0) {
		check(file.section_count == 7, "model: e_shnum 0 takes the count from section 0");
		check(strcmp(elf_file_section_name(&file, 1), ".text") == 0, "model: names still read");
		elf_file_close(&file);
	}

	/* A count in section 0 the data cannot hold is refused. */
	put64(copy, 360 + 32, 100000, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == EINVAL, "model: a section count too large for the file is refused");
	put64(copy, 360 + 32, (uint64_t)-1, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == EINVAL, "model: a section count of 2^64-1 is refused");
	put64(copy, 360 + 32, ((uint64_t)1 << 58) + 7, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == EINVAL, "model: a section count whose table size wraps around is refused");

	/* e_shstrndx of SHN_XINDEX takes the index from the link of section 0. */
	memcpy(copy, model_image, model_size);
	put16(copy, 62, ELF_FILE_SHN_XINDEX, 0);
	put32(copy, 360 + 40, 6, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: e_shstrndx escape opens");
	if (error == 0) {
		check(strcmp(elf_file_section_name(&file, 1), ".text") == 0, "model: e_shstrndx escape finds the names");
		elf_file_close(&file);
	}
	put32(copy, 360 + 40, 7, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == EINVAL, "model: an escaped e_shstrndx past the sections is refused");

	/* e_phnum of PN_XNUM takes the count from the info of section 0. */
	memcpy(copy, model_image, model_size);
	put16(copy, 56, ELF_FILE_PN_XNUM, 0);
	put32(copy, 360 + 44, 2, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: e_phnum escape opens");
	if (error == 0) {
		check(file.segment_count == 2, "model: e_phnum escape finds 2 segments");
		elf_file_close(&file);
	}
	put32(copy, 360 + 44, 0xffffffff, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == EINVAL, "model: an escaped segment count too large is refused");

	/* A segment that reaches past the file is refused. */
	memcpy(copy, model_image, model_size);
	put64(copy, 96, 100000, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == EINVAL, "model: a segment past the end of the file is refused");

	/* Without a PT_DYNAMIC segment the SHT_DYNAMIC section is the array. */
	memcpy(copy, model_image, model_size);
	put32(copy, 120, ELF_FILE_PT_NOTE, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: the file without PT_DYNAMIC opens");
	if (error == 0) {
		check(elf_file_dynamic_count(&file) == 0, "model: no dynamic array without a segment or section");
		elf_file_close(&file);
	}
	put32(copy, 360 + 2 * 64 + 4, ELF_FILE_SHT_DYNAMIC, 0);
	put64(copy, 360 + 2 * 64 + 24, 176, 0);
	put64(copy, 360 + 2 * 64 + 32, 48, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: the file with a dynamic section opens");
	if (error == 0) {
		check(elf_file_dynamic_count(&file) == 2, "model: the dynamic section has 2 entries, DT_NULL included");
		error = elf_file_dynamic(&file, 0, &tag, &value);
		check(error == 0 && tag == ELF_FILE_DT_NEEDED && value == 1, "model: the dynamic section entry 0");
		elf_file_close(&file);
	}

	/* A dynamic array without DT_NULL has all the entries that fit. */
	memcpy(copy, model_image, model_size);
	put64(copy, 192, ELF_FILE_DT_SONAME, 0);
	error = elf_file_open(copy, model_size, &file);
	check(error == 0, "model: the file without DT_NULL opens");
	if (error == 0) {
		check(elf_file_dynamic_count(&file) == 3, "model: an array without DT_NULL has 3 entries");
		elf_file_close(&file);
	}
	free(copy);
}

/*
 * Damages bytes of three files at random and reads what still opens.
 *
 * The number generator starts from a fixed value, so every run makes the
 * same 10000 damaged files.  The test passes when it ends and the sanitizers
 * see no read out of range; whether a damaged file opens is not checked.
 */
static void
test_random(
	const unsigned char *object,
	size_t object_size)
{
	struct damage_base bases[3];
	struct damage_base *base;
	struct elf_file file;
	unsigned char *copy;
	unsigned long iteration;
	unsigned long changes;
	unsigned long change;
	unsigned long area;
	size_t position;
	unsigned long opened;
	int error;

	/* Describes the three files and where their section headers are. */
	bases[0].image = object;
	bases[0].size = object_size;
	bases[0].header_size = 64;
	bases[0].table_offset = 352;
	bases[0].table_size = 9 * 64;
	if (bases[0].table_offset + bases[0].table_size > object_size)
		bases[0].table_size = object_size - bases[0].table_offset;
	bases[1].image = big32_image;
	bases[1].size = big32_size;
	bases[1].header_size = 52;
	bases[1].table_offset = 116;
	bases[1].table_size = 5 * 40;
	bases[2].image = model_image;
	bases[2].size = model_size;
	bases[2].header_size = 64 + 112;
	bases[2].table_offset = 360;
	bases[2].table_size = 7 * 64;

	/* Damages and reads 10000 files. */
	opened = 0;
	for (iteration = 0;
	     iteration < 10000;
	     iteration++) {
		base = &bases[iteration % 3];
		copy = malloc(base->size);
		memcpy(copy, base->image, base->size);

		/* Replaces 1 to 8 bytes, half of them in a header or table. */
		changes = 1 + next_random() % 8;
		for (change = 0;
		     change < changes;
		     change++) {
			area = next_random() % 4;
			if (area == 0) {
				position = (size_t)(next_random() % base->size);
			} else if (area == 1) {
				position = (size_t)(next_random() % base->header_size);
			} else {
				position = base->table_offset + (size_t)(next_random() % base->table_size);
			}
			copy[position] = (unsigned char)(next_random() & 0xff);
		}

		/* Opens the damaged file and reads all of it if it opened. */
		error = elf_file_open(copy, base->size, &file);
		if (error == 0) {
			opened++;
			exercise(&file);
			elf_file_close(&file);
		}
		free(copy);
	}

	/* The damage must leave some files that open, or the test reads nothing. */
	check(opened > 100, "the random test reads files that still open");
}
