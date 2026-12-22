/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the UEFI application output of the objcopy command.
 *
 * usage: pe-test FIXTURE-DIRECTORY
 *
 * The directory holds, for each name in the list below, the position
 * independent ELF file NAME.elf that the zedBSD compiler and linker made and
 * the PE file NAME.efi that objcopy made from it.  Two kinds of test are run:
 *
 *  - a load test: a small PE loader written here from the PE/COFF
 *    specification places the PE file in memory at several base addresses and
 *    applies its base relocations; the ELF file is placed in memory at the
 *    same addresses by the rules of the ELF specification, and every byte of
 *    the two images must be the same;
 *  - refusal tests: ELF files laid out by hand, each with one fault, must be
 *    refused with the sentence of the fault, and the same file without the
 *    fault must be accepted.
 *
 * Every expected value is written by hand from the specifications or from the
 * layout the test makes itself; none is copied from the output of the code
 * under test.  The last line printed is "checks N".
 */

#include "userland/base/objcopy/objcopy.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The layout of the ELF files made by hand.  Addresses are file offsets.
 *
 *   0x0000  ELF header, program headers
 *   0x1000  .text   (16 bytes, the entry point is its first byte)
 *   0x2000  .data   (64 bytes of pointers; relocations name places in them)
 *   0x2040  .dynamic (8 entries)
 *   0x20c0  .rela.dyn (up to 4 entries)
 *   0x2140  .bss    (no bytes in the file, 0x1ec0 in memory)
 *   0x4000  .extra  (8 bytes, only when asked)
 *   0x4700  section names
 *   0x4800  section headers
 */
#define HAND_FILE_SIZE 0x5000U
#define HAND_TEXT 0x1000U
#define HAND_DATA 0x2000U
#define HAND_DYNAMIC 0x2040U
#define HAND_RELA 0x20c0U
#define HAND_BSS 0x2140U
#define HAND_SECTIONS 0x4800U
#define HAND_STRINGS 0x4700U

/*
 * The ELF files the load test reads from the fixture directory, with the
 * format that made the PE file of each.
 */
struct load_case {
	const char *name;
	const char *format;
};

/*
 * What one hand-made file has in it: the fault the refusal test wants.
 */
struct hand_spec {
	unsigned type;			/* e_type */
	unsigned machine;		/* e_machine */
	uint64_t entry;
	unsigned text_flags;		/* p_flags of the code segment */
	unsigned data_flags;		/* p_flags of the data segment */
	int tls;			/* adds a PT_TLS segment */
	int needed;			/* adds a DT_NEEDED entry */
	int jmprel;			/* adds a non-empty DT_JMPREL */
	int relr;			/* adds DT_RELR */
	size_t reloc_count;
	uint64_t reloc_offset[4];
	uint32_t reloc_type[4];
	uint64_t reloc_addend[4];
	unsigned extra_flags;		/* p_flags of the segment of .extra, 0 for none */
	uint64_t extra_address;
	int extra_code;			/* marks .extra as executable code (SHF_EXECINSTR) */
	int rel;			/* adds DT_REL */
	uint64_t relaent;		/* DT_RELAENT, 0 for 24 */
	uint64_t relasz_extra;		/* added to DT_RELASZ */
	int no_load;			/* gives no PT_LOAD segment */
};

/* How many checks have been made so far. */
static unsigned long check_count;

/* How many checks have failed so far. */
static unsigned long failure_count;

/*
 * The base addresses at which the load test places the images: a low one, one
 * below 2 GiB with a high page number, and one that needs more than 32 bits.
 */
static const uint64_t load_bases[] = {
	0x00200000ULL,
	0x7ffd1000ULL,
	0x0000123456789000ULL
};

/* The fixtures of the load test. */
static const struct load_case load_cases[] = {
	{ "pie-x86_64", "efi-app-x86_64" },
	{ "pie-aarch64", "efi-app-aarch64" },
	{ "pie-riscv64", "efi-app-riscv64" },
	{ "norel-x86_64", "efi-app-x86_64" }
};

static void check(int condition, const char *what);
static unsigned char *read_file(const char *directory, const char *name, size_t *size);
static uint16_t le16(const unsigned char *bytes);
static uint32_t le32(const unsigned char *bytes);
static uint64_t le64(const unsigned char *bytes);
static void put16(unsigned char *bytes, uint16_t value);
static void put32(unsigned char *bytes, uint32_t value);
static void put64(unsigned char *bytes, uint64_t value);
static void load_test(const char *directory, const struct load_case *test);
static void hand_default(struct hand_spec *spec);
static void put_section(unsigned char *image, size_t index, uint32_t name, uint32_t type, uint64_t flags, uint64_t address, uint64_t size, uint64_t entsize);
static void put_segment(unsigned char *image, size_t index, uint32_t type, uint32_t flags, uint64_t address, uint64_t filesz, uint64_t memsz);
static size_t hand_build(unsigned char *image, const struct hand_spec *spec);
static void refusal(const struct hand_spec *spec, const char *format, int no_base, const char *sentence);
static void header_refusal(int is64, int big_endian, const char *sentence);
static void refusal_tests(void);

/* Records one check. */
static void
check(
	int condition,
	const char *what)
{
	/* Counts the check. */
	check_count++;

	/* Reports a failure. */
	if (!condition) {
		failure_count++;
		printf("FAIL: %s\n", what);
	}
}

/* Reads a file of the fixture directory into a new buffer. */
static unsigned char *
read_file(
	const char *directory,
	const char *name,
	size_t *size)
{
	char path[512];
	FILE *file;
	unsigned char *data;
	long length;
	size_t done;

	/* Opens the file. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("FAIL: cannot open %s\n", path);
		exit(1);
	}

	/* Finds its length. */
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	fseek(file, 0, SEEK_SET);
	if (length < 0) {
		printf("FAIL: cannot find the length of %s\n", path);
		exit(1);
	}

	/* Reads it. */
	data = malloc((size_t)length + 1U);
	if (data == NULL) {
		printf("FAIL: no memory for %s\n", path);
		exit(1);
	}
	done = fread(data, 1, (size_t)length, file);
	fclose(file);
	if (done != (size_t)length) {
		printf("FAIL: short read of %s\n", path);
		exit(1);
	}
	*size = (size_t)length;
	return data;
}

/* Reads a little endian 16-bit value. */
static uint16_t
le16(
	const unsigned char *bytes)
{
	/* The low byte comes first. */
	return (uint16_t)(bytes[0] | (bytes[1] << 8));
}

/* Reads a little endian 32-bit value. */
static uint32_t
le32(
	const unsigned char *bytes)
{
	/* The low half comes first. */
	return (uint32_t)le16(bytes) | ((uint32_t)le16(bytes + 2) << 16);
}

/* Reads a little endian 64-bit value. */
static uint64_t
le64(
	const unsigned char *bytes)
{
	/* The low half comes first. */
	return (uint64_t)le32(bytes) | ((uint64_t)le32(bytes + 4) << 32);
}

/* Stores a little endian 16-bit value. */
static void
put16(
	unsigned char *bytes,
	uint16_t value)
{
	/* The low byte comes first. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)(value >> 8);
}

/* Stores a little endian 32-bit value. */
static void
put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* The low half comes first. */
	put16(bytes, (uint16_t)(value & 0xffffU));
	put16(bytes + 2, (uint16_t)(value >> 16));
}

/* Stores a little endian 64-bit value. */
static void
put64(
	unsigned char *bytes,
	uint64_t value)
{
	/* The low half comes first. */
	put32(bytes, (uint32_t)(value & 0xffffffffU));
	put32(bytes + 4, (uint32_t)(value >> 32));
}

/*
 * Places the PE file and the ELF file of one fixture in memory at each base
 * and compares them.
 */
static void
load_test(
	const char *directory,
	const struct load_case *test)
{
	char name[160];
	unsigned char *pe;
	unsigned char *elf_data;
	unsigned char *memory;
	unsigned char *expected;
	size_t pe_size;
	size_t elf_size;
	struct elf_file elf;
	struct elf_file_relocation relocation;
	uint32_t pe_offset;
	uint32_t section_count;
	uint32_t optional_size;
	uint32_t optional;
	uint32_t table;
	uint32_t image_size;
	uint32_t headers_size;
	uint32_t entry;
	uint32_t virtual_address;
	uint32_t virtual_size;
	uint32_t raw_size;
	uint32_t raw_offset;
	uint32_t copy_size;
	uint32_t reloc_rva;
	uint32_t reloc_bytes;
	uint32_t compare_end;
	uint32_t position;
	uint32_t block_page;
	uint32_t block_size;
	uint32_t entry_position;
	uint16_t entry_value;
	uint64_t image_base;
	uint64_t base;
	uint64_t shift;
	uint64_t place;
	size_t index;
	size_t inner;
	size_t base_index;
	size_t count;
	int error;
	int same;

	/* Reads the two files. */
	snprintf(name, sizeof(name), "%s.efi", test->name);
	pe = read_file(directory, name, &pe_size);
	snprintf(name, sizeof(name), "%s.elf", test->name);
	elf_data = read_file(directory, name, &elf_size);
	error = elf_file_open(elf_data, elf_size, &elf);
	check(error == 0, "the ELF file of the load test opens");
	if (error != 0)
		return;

	/* Reads the headers of the PE file as the specification lays them out. */
	pe_offset = le32(pe + 0x3c);
	section_count = le16(pe + pe_offset + 6);
	optional_size = le16(pe + pe_offset + 20);
	optional = pe_offset + 24U;
	entry = le32(pe + optional + 16);
	image_base = le64(pe + optional + 24);
	image_size = le32(pe + optional + 56);
	headers_size = le32(pe + optional + 60);
	table = optional + optional_size;
	reloc_rva = le32(pe + optional + 112 + 5 * 8);
	reloc_bytes = le32(pe + optional + 112 + 5 * 8 + 4);

	/* The shift of the addresses is what moved the entry point. */
	shift = (uint64_t)entry - elf.header.entry;

	/* Tries each base address. */
	for (base_index = 0;
	     base_index < sizeof(load_bases) / sizeof(load_bases[0]);
	     base_index++) {
		base = load_bases[base_index];
		memory = calloc(1, image_size);
		expected = calloc(1, image_size);

		/* Loads the PE file: each section to its address, the rest zero. */
		for (index = 0;
		     index < section_count;
		     index++) {
			virtual_size = le32(pe + table + index * 40U + 8U);
			virtual_address = le32(pe + table + index * 40U + 12U);
			raw_size = le32(pe + table + index * 40U + 16U);
			raw_offset = le32(pe + table + index * 40U + 20U);
			copy_size = raw_size;
			if (virtual_size < copy_size)
				copy_size = virtual_size;
			if (copy_size != 0)
				memcpy(memory + virtual_address, pe + raw_offset, copy_size);
		}

		/* Applies the base relocations: each DIR64 entry adds the distance moved. */
		position = 0;
		while (position < reloc_bytes) {
			block_page = le32(pe + reloc_rva + position);
			block_size = le32(pe + reloc_rva + position + 4U);
			for (entry_position = position + 8U;
			     entry_position < position + block_size;
			     entry_position += 2U) {
				entry_value = le16(pe + reloc_rva + entry_position);
				if ((entry_value >> 12) != 10U)
					continue;
				place = (uint64_t)block_page + (entry_value & 0xfffU);
				put64(memory + place, le64(memory + place) + (base - image_base));
			}
			position += block_size;
		}

		/* Places the ELF file: the contents of every loaded section at its address and the shift. */
		for (index = 0;
		     index < elf.section_count;
		     index++) {
			if ((elf.sections[index].flags & ELF_FILE_SHF_ALLOC) == 0)
				continue;
			if (elf.sections[index].type == ELF_FILE_SHT_NOBITS)
				continue;
			memcpy(expected + elf.sections[index].addr + shift,
			       elf_data + elf.sections[index].offset,
			       (size_t)elf.sections[index].size);
		}

		/* Applies the relative relocations of the ELF file: the base, the shift and the addend. */
		for (index = 0;
		     index < elf.section_count;
		     index++) {
			if (elf.sections[index].type != ELF_FILE_SHT_RELA)
				continue;
			if ((elf.sections[index].flags & ELF_FILE_SHF_ALLOC) == 0)
				continue;
			count = elf_file_entry_count(&elf, index);
			for (inner = 0;
			     inner < count;
			     inner++) {
				error = elf_file_relocation(&elf, index, inner, &relocation);
				if (error != 0 || relocation.type == 0)
					continue;
				put64(expected + relocation.offset + shift, base + (uint64_t)relocation.addend + shift);
			}
		}

		/* Compares everything after the page of the headers, except the discardable relocation table. */
		compare_end = image_size;
		if (reloc_bytes != 0)
			compare_end = reloc_rva;
		same = memcmp(memory + headers_size, expected + headers_size, compare_end - headers_size) == 0;
		if (!same && getenv("PE_TEST_DEBUG") != NULL) {
			/* Shows where the images first differ, to help find the fault. */
			for (index = headers_size;
			     index < compare_end;
			     index++) {
				if (memory[index] != expected[index]) {
					printf("first difference at 0x%zx: pe %02x elf %02x\n", index, memory[index], expected[index]);
					break;
				}
			}
		}
		snprintf(name, sizeof(name), "%s: the image loaded from the PE file is the ELF image at base 0x%llx", test->name, (unsigned long long)base);
		check(same, name);
		free(memory);
		free(expected);
	}

	/* Releases the files. */
	elf_file_close(&elf);
	free(pe);
	free(elf_data);
}

/* Fills a hand-made file's specification with the file that has no fault. */
static void
hand_default(
	struct hand_spec *spec)
{
	/* A shared object for the x86_64 with one pointer to relocate and one entry that does nothing. */
	memset(spec, 0, sizeof(*spec));
	spec->type = ELF_FILE_ET_DYN;
	spec->machine = ELF_FILE_EM_X86_64;
	spec->entry = HAND_TEXT;
	spec->text_flags = ELF_FILE_PF_R | ELF_FILE_PF_X;
	spec->data_flags = ELF_FILE_PF_R | ELF_FILE_PF_W;
	spec->reloc_count = 2;
	spec->reloc_offset[0] = HAND_DATA;
	spec->reloc_type[0] = 8;
	spec->reloc_addend[0] = HAND_TEXT;
	spec->reloc_offset[1] = HAND_DATA + 8;
	spec->reloc_type[1] = 0;
}

/* Writes a section header whose contents are at the file offset equal to the address. */
static void
put_section(
	unsigned char *image,
	size_t index,
	uint32_t name,
	uint32_t type,
	uint64_t flags,
	uint64_t address,
	uint64_t size,
	uint64_t entsize)
{
	unsigned char *header;

	/* The header sits in the table by index. */
	header = image + HAND_SECTIONS + index * 64U;
	put32(header, name);
	put32(header + 4, type);
	put64(header + 8, flags);
	put64(header + 16, address);
	put64(header + 24, address);
	put64(header + 32, size);
	put64(header + 48, 8);
	put64(header + 56, entsize);
}

/* Writes a program header whose contents are at the file offset equal to the address. */
static void
put_segment(
	unsigned char *image,
	size_t index,
	uint32_t type,
	uint32_t flags,
	uint64_t address,
	uint64_t filesz,
	uint64_t memsz)
{
	unsigned char *header;

	/* The program headers follow the ELF header. */
	header = image + 64U + index * 56U;
	put32(header, type);
	put32(header + 4, flags);
	put64(header + 8, address);
	put64(header + 16, address);
	put64(header + 24, address);
	put64(header + 32, filesz);
	put64(header + 40, memsz);
	put64(header + 48, 0x1000);
}

/*
 * Lays out an ELF file by hand from a specification.
 *
 * Returns the size of the file; the buffer must have HAND_FILE_SIZE bytes.
 */
static size_t
hand_build(
	unsigned char *image,
	const struct hand_spec *spec)
{
	/* The section names, one after the other. */
	static const char names[] = "\0.text\0.data\0.dynamic\0.rela.dyn\0.bss\0.extra\0.shstrtab";
	unsigned char *dynamic;
	unsigned char *rela;
	size_t segments;
	size_t sections;
	size_t index;
	size_t dynamic_count;
	uint32_t load_type;
	uint64_t extra_section_flags;

	/* The flags of .extra: loaded, and code when asked. */
	extra_section_flags = ELF_FILE_SHF_ALLOC;
	if (spec->extra_code)
		extra_section_flags |= ELF_FILE_SHF_EXECINSTR;

	/* Starts with zeros. */
	memset(image, 0, HAND_FILE_SIZE);

	/* The code is a run of one-byte returns. */
	memset(image + HAND_TEXT, 0xc3, 16);

	/* The names of the sections. */
	memcpy(image + HAND_STRINGS, names, sizeof(names));

	/* The dynamic array. */
	dynamic = image + HAND_DYNAMIC;
	dynamic_count = 0;
	if (spec->needed) {
		put64(dynamic + dynamic_count * 16U, ELF_FILE_DT_NEEDED);
		put64(dynamic + dynamic_count * 16U + 8U, 1);
		dynamic_count++;
	}
	if (spec->jmprel) {
		put64(dynamic + dynamic_count * 16U, ELF_FILE_DT_JMPREL);
		put64(dynamic + dynamic_count * 16U + 8U, HAND_RELA);
		dynamic_count++;
		put64(dynamic + dynamic_count * 16U, ELF_FILE_DT_PLTRELSZ);
		put64(dynamic + dynamic_count * 16U + 8U, 24);
		dynamic_count++;
	}
	if (spec->relr) {
		put64(dynamic + dynamic_count * 16U, 36);
		put64(dynamic + dynamic_count * 16U + 8U, HAND_RELA);
		dynamic_count++;
	}
	if (spec->rel) {
		put64(dynamic + dynamic_count * 16U, ELF_FILE_DT_REL);
		put64(dynamic + dynamic_count * 16U + 8U, HAND_RELA);
		dynamic_count++;
	}
	put64(dynamic + dynamic_count * 16U, ELF_FILE_DT_RELA);
	put64(dynamic + dynamic_count * 16U + 8U, HAND_RELA);
	dynamic_count++;
	put64(dynamic + dynamic_count * 16U, ELF_FILE_DT_RELASZ);
	put64(dynamic + dynamic_count * 16U + 8U, spec->reloc_count * 24U + spec->relasz_extra);
	dynamic_count++;
	put64(dynamic + dynamic_count * 16U, ELF_FILE_DT_RELAENT);
	put64(dynamic + dynamic_count * 16U + 8U, spec->relaent != 0 ? spec->relaent : 24);
	dynamic_count++;

	/* The relocations. */
	rela = image + HAND_RELA;
	for (index = 0;
	     index < spec->reloc_count;
	     index++) {
		put64(rela + index * 24U, spec->reloc_offset[index]);
		put64(rela + index * 24U + 8U, spec->reloc_type[index]);
		put64(rela + index * 24U + 16U, spec->reloc_addend[index]);
	}

	/* The program headers: code, data, dynamic, and what the fault adds. */
	load_type = ELF_FILE_PT_LOAD;
	if (spec->no_load)
		load_type = ELF_FILE_PT_NOTE;
	segments = 0;
	put_segment(image, segments++, load_type, spec->text_flags, HAND_TEXT, 16, 16);
	put_segment(image, segments++, load_type, spec->data_flags, HAND_DATA, 0x140, 0x2000);
	put_segment(image, segments++, ELF_FILE_PT_DYNAMIC, ELF_FILE_PF_R | ELF_FILE_PF_W, HAND_DYNAMIC, 0x80, 0x80);
	if (spec->tls)
		put_segment(image, segments++, ELF_FILE_PT_TLS, ELF_FILE_PF_R, HAND_DATA, 8, 8);
	if (spec->extra_flags != 0)
		put_segment(image, segments++, load_type, spec->extra_flags, spec->extra_address, 8, 8);

	/* The section headers; the first is the empty one. */
	sections = 1;
	put_section(image, sections++, 1, ELF_FILE_SHT_PROGBITS, ELF_FILE_SHF_ALLOC | ELF_FILE_SHF_EXECINSTR, HAND_TEXT, 16, 0);
	put_section(image, sections++, 7, ELF_FILE_SHT_PROGBITS, ELF_FILE_SHF_ALLOC | ELF_FILE_SHF_WRITE, HAND_DATA, 64, 0);
	put_section(image, sections++, 13, ELF_FILE_SHT_DYNAMIC, ELF_FILE_SHF_ALLOC | ELF_FILE_SHF_WRITE, HAND_DYNAMIC, dynamic_count * 16U, 16);
	put_section(image, sections++, 22, ELF_FILE_SHT_RELA, ELF_FILE_SHF_ALLOC, HAND_RELA, spec->reloc_count * 24U, 24);
	put_section(image, sections++, 32, ELF_FILE_SHT_NOBITS, ELF_FILE_SHF_ALLOC | ELF_FILE_SHF_WRITE, HAND_BSS, 0x1ec0, 0);
	if (spec->extra_flags != 0)
		put_section(image, sections++, 37, ELF_FILE_SHT_PROGBITS, extra_section_flags, spec->extra_address, 8, 0);
	put_section(image, sections++, 44, ELF_FILE_SHT_STRTAB, 0, HAND_STRINGS, sizeof(names), 0);

	/* The section name table is not loaded: its address is 0. */
	put64(image + HAND_SECTIONS + (sections - 1U) * 64U + 16, 0);

	/* The ELF header. */
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = 2;
	image[5] = 1;
	image[6] = 1;
	put16(image + 16, (uint16_t)spec->type);
	put16(image + 18, (uint16_t)spec->machine);
	put32(image + 20, 1);
	put64(image + 24, spec->entry);
	put64(image + 32, 64);
	put64(image + 40, HAND_SECTIONS);
	put16(image + 52, 64);
	put16(image + 54, 56);
	put16(image + 56, (uint16_t)segments);
	put16(image + 58, 64);
	put16(image + 60, (uint16_t)sections);
	put16(image + 62, (uint16_t)(sections - 1U));

	/* The size of the file. */
	return HAND_SECTIONS + sections * 64U;
}

/*
 * Converts a hand-made file and tells whether it was refused with a sentence
 * that holds the given text; a NULL sentence means it must be accepted.
 */
static void
refusal(
	const struct hand_spec *spec,
	const char *format,
	int no_base,
	const char *sentence)
{
	static unsigned char image[HAND_FILE_SIZE];
	struct elf_file file;
	struct objcopy_options options;
	char message[256];
	char what[400];
	unsigned char *out;
	size_t out_size;
	size_t size;
	int error;

	/* Builds and opens the file. */
	size = hand_build(image, spec);
	error = elf_file_open(image, size, &file);
	check(error == 0, "the hand-made file opens");
	if (error != 0)
		return;

	/* Converts it. */
	memset(&options, 0, sizeof(options));
	options.output_format = format;
	options.no_base_relocations = no_base;
	options.message = message;
	options.message_size = sizeof(message);
	message[0] = '\0';
	out = NULL;
	out_size = 0;
	error = objcopy_write_efi(&file, &options, &out, &out_size);

	/* Accepted, or refused with the sentence. */
	if (sentence == NULL) {
		snprintf(what, sizeof(what), "the file with no fault is accepted (error %d: %s)", error, message);
		check(error == 0 && out != NULL && out_size != 0, what);
		free(out);
	} else {
		snprintf(what, sizeof(what), "refused with '%s' (error %d, message '%s')", sentence, error, message);
		check(error == EINVAL && out == NULL && strstr(message, sentence) != NULL, what);
	}
	elf_file_close(&file);
}

/*
 * Converts a file that is only an ELF header of the given class and byte
 * order, and tells whether it was refused with a sentence that holds the
 * given text.
 */
static void
header_refusal(
	int is64,
	int big_endian,
	const char *sentence)
{
	unsigned char image[64];
	struct elf_file file;
	struct objcopy_options options;
	char message[256];
	char what[400];
	unsigned char *out;
	size_t out_size;
	int error;

	/* The identification, a shared object for the x86_64, and no tables. */
	memset(image, 0, sizeof(image));
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = (unsigned char)(is64 ? 2 : 1);
	image[5] = (unsigned char)(big_endian ? 2 : 1);
	image[6] = 1;
	if (big_endian) {
		image[17] = (unsigned char)ELF_FILE_ET_DYN;
		image[19] = (unsigned char)ELF_FILE_EM_X86_64;
		image[23] = 1;
	} else {
		image[16] = (unsigned char)ELF_FILE_ET_DYN;
		image[18] = (unsigned char)ELF_FILE_EM_X86_64;
		image[20] = 1;
	}

	/* Opens the file. */
	error = elf_file_open(image, sizeof(image), &file);
	check(error == 0, "the header-only file opens");
	if (error != 0)
		return;

	/* Converts it, and it must be refused with the sentence. */
	memset(&options, 0, sizeof(options));
	options.output_format = "efi-app-x86_64";
	options.message = message;
	options.message_size = sizeof(message);
	message[0] = '\0';
	out = NULL;
	out_size = 0;
	error = objcopy_write_efi(&file, &options, &out, &out_size);
	snprintf(what, sizeof(what), "refused with '%s' (error %d, message '%s')", sentence, error, message);
	check(error == EINVAL && out == NULL && strstr(message, sentence) != NULL, what);
	free(out);
	elf_file_close(&file);
}

/* Runs the refusal tests: each condition of the input, one at a time. */
static void
refusal_tests(void)
{
	struct hand_spec spec;

	/* The file with no fault is accepted, also with the other machines and formats. */
	hand_default(&spec);
	refusal(&spec, "efi-app-x86_64", 0, NULL);
	spec.machine = ELF_FILE_EM_AARCH64;
	spec.reloc_type[0] = 1027;
	refusal(&spec, "efi-app-aarch64", 0, NULL);
	spec.machine = ELF_FILE_EM_RISCV;
	spec.reloc_type[0] = 3;
	refusal(&spec, "efi-app-riscv64", 0, NULL);

	/* The image that makes its own relocations is accepted when it starts at the right place. */
	hand_default(&spec);
	refusal(&spec, "efi-app-x86_64", 1, NULL);

	/* The image that makes its own relocations has no limit on the segments of one kind. */
	hand_default(&spec);
	spec.extra_flags = ELF_FILE_PF_R | ELF_FILE_PF_X;
	spec.extra_address = 0x4000;
	refusal(&spec, "efi-app-x86_64", 1, NULL);

	/* No relative relocation at all is accepted. */
	hand_default(&spec);
	spec.reloc_count = 0;
	refusal(&spec, "efi-app-x86_64", 0, NULL);

	/* A fixed-address executable. */
	hand_default(&spec);
	spec.type = ELF_FILE_ET_EXEC;
	refusal(&spec, "efi-app-x86_64", 0, "not a position-independent file (ET_DYN)");

	/* A machine other than the format's. */
	hand_default(&spec);
	spec.machine = ELF_FILE_EM_AARCH64;
	refusal(&spec, "efi-app-x86_64", 0, "machine does not match efi-app-x86_64");

	/* A segment that is writable and executable. */
	hand_default(&spec);
	spec.data_flags = ELF_FILE_PF_R | ELF_FILE_PF_W | ELF_FILE_PF_X;
	refusal(&spec, "efi-app-x86_64", 0, "segment is both writable and executable");

	/* Thread-local storage. */
	hand_default(&spec);
	spec.tls = 1;
	refusal(&spec, "efi-app-x86_64", 0, "thread-local storage is not supported");

	/* A needed shared object. */
	hand_default(&spec);
	spec.needed = 1;
	refusal(&spec, "efi-app-x86_64", 0, "needs a shared object (DT_NEEDED)");

	/* A global data relocation (R_X86_64_GLOB_DAT is 6). */
	hand_default(&spec);
	spec.reloc_type[0] = 6;
	refusal(&spec, "efi-app-x86_64", 0, "relocation of type 6 at 0x2000 cannot be made a base relocation");

	/* A jump slot relocation (R_X86_64_JUMP_SLOT is 7) given through DT_JMPREL. */
	hand_default(&spec);
	spec.jmprel = 1;
	refusal(&spec, "efi-app-x86_64", 0, "jump slot relocations (DT_JMPREL) are not supported");

	/* A jump slot relocation in the table of relocations itself. */
	hand_default(&spec);
	spec.reloc_type[0] = 7;
	refusal(&spec, "efi-app-x86_64", 0, "relocation of type 7 at 0x2000 cannot be made a base relocation");

	/* Packed relative relocations. */
	hand_default(&spec);
	spec.relr = 1;
	refusal(&spec, "efi-app-x86_64", 0, "packed relocations (DT_RELR) are not supported");

	/* The aarch64 relative type on the x86_64. */
	hand_default(&spec);
	spec.reloc_type[0] = 1027;
	refusal(&spec, "efi-app-x86_64", 0, "relocation of type 1027 at 0x2000 cannot be made a base relocation");

	/* Two relocations at one place. */
	hand_default(&spec);
	spec.reloc_offset[1] = HAND_DATA;
	spec.reloc_type[1] = 8;
	refusal(&spec, "efi-app-x86_64", 0, "two relocations at 0x2000");

	/* Two relocations whose eight bytes partly overlap. */
	hand_default(&spec);
	spec.reloc_offset[1] = HAND_DATA + 4;
	spec.reloc_type[1] = 8;
	refusal(&spec, "efi-app-x86_64", 0, "relocations at 0x2000 and 0x2004 overlap");

	/* Two relocations side by side, eight bytes apart, do not overlap. */
	hand_default(&spec);
	spec.reloc_offset[1] = HAND_DATA + 8;
	spec.reloc_type[1] = 8;
	refusal(&spec, "efi-app-x86_64", 0, NULL);

	/* Relocations without addends. */
	hand_default(&spec);
	spec.rel = 1;
	refusal(&spec, "efi-app-x86_64", 0, "relocations without addends (DT_REL) are not supported");

	/* An entry size of the relocation table other than 24. */
	hand_default(&spec);
	spec.relaent = 16;
	refusal(&spec, "efi-app-x86_64", 0, "relocation entry size is not 24");

	/* A size of the relocation table that is not a whole number of entries. */
	hand_default(&spec);
	spec.relasz_extra = 8;
	refusal(&spec, "efi-app-x86_64", 0, "relocation table size is not a multiple of 24");

	/* A size of the relocation table other than the size of its section. */
	hand_default(&spec);
	spec.relasz_extra = 24;
	refusal(&spec, "efi-app-x86_64", 0, "relocation sections do not match the dynamic table");

	/* No loadable segment. */
	hand_default(&spec);
	spec.no_load = 1;
	refusal(&spec, "efi-app-x86_64", 0, "no loadable segment");

	/* A 32-bit file, and a big endian file. */
	header_refusal(0, 0, "not a 64-bit little-endian ELF file");
	header_refusal(1, 1, "not a 64-bit little-endian ELF file");

	/* Code above the first writable page of an image that relocates itself. */
	hand_default(&spec);
	spec.extra_flags = ELF_FILE_PF_R | ELF_FILE_PF_X;
	spec.extra_address = 0x4000;
	spec.extra_code = 1;
	refusal(&spec, "efi-app-x86_64", 1, "executable section '.extra' is above the first writable page");

	/* A place outside the loaded data: past every section, and in the zero-filled data. */
	hand_default(&spec);
	spec.reloc_offset[0] = 0x5000;
	refusal(&spec, "efi-app-x86_64", 0, "relocation at 0x5000 is outside the loaded data");
	hand_default(&spec);
	spec.reloc_offset[0] = HAND_BSS;
	refusal(&spec, "efi-app-x86_64", 0, "relocation at 0x2140 is outside the loaded data");

	/* A place whose eight bytes run past the end of its section. */
	hand_default(&spec);
	spec.reloc_offset[0] = HAND_DATA + 60;
	refusal(&spec, "efi-app-x86_64", 0, "relocation at 0x203c is outside the loaded data");

	/* An entry point in the data. */
	hand_default(&spec);
	spec.entry = HAND_DATA;
	refusal(&spec, "efi-app-x86_64", 0, "entry point 0x2000 is not in executable code");

	/* A read-only section in the page of the code. */
	hand_default(&spec);
	spec.extra_flags = ELF_FILE_PF_R;
	spec.extra_address = HAND_TEXT + 0x800;
	refusal(&spec, "efi-app-x86_64", 0, "sections of different permissions share the page at 0x1000");

	/* A second segment of code. */
	hand_default(&spec);
	spec.extra_flags = ELF_FILE_PF_R | ELF_FILE_PF_X;
	spec.extra_address = 0x4000;
	refusal(&spec, "efi-app-x86_64", 0, "more than one loadable segment has the same permissions");

	/* A format that is not one of the three. */
	hand_default(&spec);
	refusal(&spec, "efi-app-m68k", 0, "unsupported output format");
}

/* Runs the tests. */
int
main(
	int argc,
	char **argv)
{
	size_t index;

	/* The fixture directory is needed. */
	if (argc != 2) {
		fprintf(stderr, "usage: pe-test FIXTURE-DIRECTORY\n");
		return 2;
	}

	/* Loads each fixture. */
	for (index = 0;
	     index < sizeof(load_cases) / sizeof(load_cases[0]);
	     index++)
		load_test(argv[1], &load_cases[index]);

	/* Refuses each fault. */
	refusal_tests();

	/* Reports. */
	printf("checks %lu\n", check_count);
	if (failure_count != 0) {
		printf("failures %lu\n", failure_count);
		return 1;
	}
	return 0;
}
