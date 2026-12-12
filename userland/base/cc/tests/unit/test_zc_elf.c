/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the target table, the ELF constants and codecs, the relocatable writer and the reader.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

/* The size of the buffers the hand-built ELF images are made in. */
#define TEST_IMAGE_MAX	4096

/* The size of the image test_write_minimal expects, computed by hand in minimal_expected. */
#define TEST_MINIMAL_SIZE	712

/* Where the section header table of the minimal image is, and how far apart its entries are. */
#define TEST_MINIMAL_SHOFF	264

/*
 * The state of the tests' pseudo-random generator: xorshift64, with a fixed
 * seed so a run gives the same values on every host.
 */
static uint64_t test_random_state;

/*
 * One section of a hand-built ELF image: the header fields the tests choose
 * and where its contents come from.
 */
struct test_section {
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

/* The sizes and alignments of the C types of every target, in enum zc_ctype order, as the psABIs give them. */
static const unsigned expected_type_size[ZC_CT_COUNT] = { 1, 2, 4, 8, 8, 8, 4, 8, 16 };

/* Starts the generator from its fixed seed. */
static void
random_seed(void)
{
	/* The seed 0x9e3779b97f4a7c15, built from halves for ISO C90. */
	test_random_state = ((uint64_t)0x9e3779b9UL << 32) | (uint64_t)0x7f4a7c15UL;
}

/* Returns the next pseudo-random 64-bit value. */
static uint64_t
random_next(void)
{
	uint64_t value;

	/* One xorshift64 step with the shifts 13, 7 and 17. */
	value = test_random_state;
	value = value ^ (value << 13);
	value = value ^ (value >> 7);
	value = value ^ (value << 17);
	test_random_state = value;

	/* The new state is the value. */
	return value;
}

/* Joins two 32-bit halves into a 64-bit value; ISO C90 has no 64-bit constants. */
static uint64_t
make_u64(unsigned long high, unsigned long low)
{
	/* The high half goes in the upper 32 bits. */
	return ((uint64_t)high << 32) | (uint64_t)low;
}

/* Writes value little endian in size bytes; the tests' own writer, apart from the codecs under test. */
static void
t_put(unsigned char *bytes, uint64_t value, unsigned size)
{
	unsigned index;

	/* The least significant byte comes first. */
	for (index = 0; index < size; index++)
		bytes[index] = (unsigned char)((value >> (8 * index)) & 0xff);
}

/* Reads a little-endian value of size bytes; the tests' own reader. */
static uint64_t
t_get(const unsigned char *bytes, unsigned size)
{
	uint64_t value;
	unsigned index;

	/* The most significant byte is the last one. */
	value = 0;
	for (index = size; index > 0; index--)
		value = (value << 8) | bytes[index - 1];

	/* Succeeded: the value. */
	return value;
}

/* Makes one 24-byte symbol table entry. */
static void
make_symbol(unsigned char *entry, uint32_t name, unsigned info, unsigned other, unsigned shndx, uint64_t value, uint64_t size)
{
	/* The fields in the order of the Elf64_Sym declaration. */
	t_put(entry + 0, name, 4);
	entry[4] = (unsigned char)info;
	entry[5] = (unsigned char)other;
	t_put(entry + 6, shndx, 2);
	t_put(entry + 8, value, 8);
	t_put(entry + 16, size, 8);
}

/*
 * Builds an ELF64 image from hand-chosen sections and returns its size.
 *
 * sections[0] is the null section; a .shstrtab is added after the last one
 * and named by e_shstrndx.  The layout is the simplest one: contents from
 * offset 64, each on an 8-byte boundary, then the header table.
 */
static size_t
build_elf(unsigned char *image, unsigned type, unsigned machine, const struct test_section *sections, unsigned count)
{
	unsigned char names[512];
	uint32_t name_offsets[16];
	uint64_t offsets[16];
	size_t names_length;
	size_t position;
	size_t table;
	size_t length;
	unsigned index;
	unsigned char *header;

	/* Starts from an image of zeros, so every field not set below is 0. */
	memset(image, 0, TEST_IMAGE_MAX);

	/* Builds the section name table: a NUL, then each name and NUL, then ".shstrtab". */
	names[0] = 0;
	names_length = 1;
	name_offsets[0] = 0;
	for (index = 1; index < count; index++) {
		name_offsets[index] = (uint32_t)names_length;
		length = strlen(sections[index].name) + 1;
		memcpy(names + names_length, sections[index].name, length);
		names_length += length;
	}
	name_offsets[count] = (uint32_t)names_length;
	memcpy(names + names_length, ".shstrtab", 10);
	names_length += 10;

	/* Places the contents of each section after the file header. */
	position = 64;
	offsets[0] = 0;
	for (index = 1; index < count; index++) {
		if (sections[index].data != NULL && sections[index].size > 0) {
			position = (position + 7) & ~(size_t)7;
			offsets[index] = position;
			memcpy(image + position, sections[index].data, (size_t)sections[index].size);
			position += (size_t)sections[index].size;
		} else {
			offsets[index] = position;
		}
	}
	offsets[count] = position;
	memcpy(image + position, names, names_length);
	position += names_length;

	/* Puts the header table after the contents, on an 8-byte boundary. */
	table = (position + 7) & ~(size_t)7;
	for (index = 1; index < count; index++) {
		header = image + table + (size_t)index * 64;
		t_put(header + 0, name_offsets[index], 4);
		t_put(header + 4, sections[index].type, 4);
		t_put(header + 8, sections[index].flags, 8);
		t_put(header + 24, offsets[index], 8);
		t_put(header + 32, sections[index].size, 8);
		t_put(header + 40, sections[index].link, 4);
		t_put(header + 44, sections[index].info, 4);
		t_put(header + 48, sections[index].align, 8);
		t_put(header + 56, sections[index].entsize, 8);
	}
	header = image + table + (size_t)count * 64;
	t_put(header + 0, name_offsets[count], 4);
	t_put(header + 4, 3, 4);
	t_put(header + 24, offsets[count], 8);
	t_put(header + 32, names_length, 8);
	t_put(header + 48, 1, 8);

	/* Fills in the file header. */
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = 2;
	image[5] = 1;
	image[6] = 1;
	t_put(image + 16, type, 2);
	t_put(image + 18, machine, 2);
	t_put(image + 20, 1, 4);
	t_put(image + 40, table, 8);
	t_put(image + 52, 64, 2);
	t_put(image + 58, 64, 2);
	t_put(image + 60, count + 1, 2);
	t_put(image + 62, count, 2);

	/* Succeeded: the size of the image. */
	return table + ((size_t)count + 1) * 64;
}

/* Returns where the header of section index starts in an image. */
static size_t
header_at(const unsigned char *image, unsigned index)
{
	/* e_shoff is at byte 40 of the file header, and each header is 64 bytes. */
	return (size_t)t_get(image + 40, 8) + (size_t)index * 64;
}

/*
 * Writes the image test_write_minimal expects, field by field, from the
 * layout rules of the writer: header 64 bytes; .text (align 16) at 64;
 * .rela.text (align 8) at 72; the empty .note.GNU-stack at 96; .symtab
 * (align 8) at 96; .strtab at 192; .shstrtab at 201; the header table at
 * 264, seven 64-byte entries.
 */
static void
minimal_expected(unsigned char *image)
{
	unsigned char *header;
	static const char section_names[] = "\0.text\0.rela.text\0.note.GNU-stack\0.symtab\0.strtab\0.shstrtab";

	/* Starts from zeros: header 0, the padding and the unlisted fields are 0. */
	memset(image, 0, TEST_MINIMAL_SIZE);

	/* The file header: ELF64, little endian, version 1, ET_REL, EM_X86_64, no flags. */
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = 2;
	image[5] = 1;
	image[6] = 1;
	t_put(image + 16, 1, 2);
	t_put(image + 18, 62, 2);
	t_put(image + 20, 1, 4);
	t_put(image + 40, TEST_MINIMAL_SHOFF, 8);
	t_put(image + 52, 64, 2);
	t_put(image + 58, 64, 2);
	t_put(image + 60, 7, 2);
	t_put(image + 62, 6, 2);

	/* .text: 4 bytes, `ret` and three nops. */
	image[64] = 0xc3;
	image[65] = 0x90;
	image[66] = 0x90;
	image[67] = 0x90;

	/* .rela.text: offset 0, r_info = symbol 3 << 32 | type 4 (PLT32), addend -4. */
	t_put(image + 72, 0, 8);
	t_put(image + 80, ((uint64_t)3 << 32) | 4, 8);
	t_put(image + 88, (uint64_t)-4, 8);

	/* .symtab entry 1: the local .Lx, defined in the first section at offset 1, name at 1 in .strtab. */
	make_symbol(image + 96 + 24, 1, 0x00, 0, 1, 1, 0);

	/* .symtab entry 2: the global function f, in the first section, offset 0, size 1, name at 5. */
	make_symbol(image + 96 + 48, 5, 0x12, 0, 1, 0, 1);

	/* .symtab entry 3: the undefined global g, name at 7. */
	make_symbol(image + 96 + 72, 7, 0x10, 0, 0, 0, 0);

	/* .strtab: "\0.Lx\0f\0g\0", 9 bytes. */
	memcpy(image + 192, "\0.Lx\0f\0g", 9);

	/* .shstrtab: the section names after the first NUL, 60 bytes. */
	memcpy(image + 201, section_names, 60);

	/* Header 1, .text: name 1, PROGBITS, ALLOC|EXECINSTR, offset 64, size 4, align 16. */
	header = image + TEST_MINIMAL_SHOFF + 64 * 1;
	t_put(header + 0, 1, 4);
	t_put(header + 4, 1, 4);
	t_put(header + 8, 6, 8);
	t_put(header + 24, 64, 8);
	t_put(header + 32, 4, 8);
	t_put(header + 48, 16, 8);

	/* Header 2, .rela.text: name 7, RELA, INFO_LINK, offset 72, size 24, link 4 (.symtab), info 1 (.text), align 8, entsize 24. */
	header = image + TEST_MINIMAL_SHOFF + 64 * 2;
	t_put(header + 0, 7, 4);
	t_put(header + 4, 4, 4);
	t_put(header + 8, 0x40, 8);
	t_put(header + 24, 72, 8);
	t_put(header + 32, 24, 8);
	t_put(header + 40, 4, 4);
	t_put(header + 44, 1, 4);
	t_put(header + 48, 8, 8);
	t_put(header + 56, 24, 8);

	/* Header 3, .note.GNU-stack: name 18, PROGBITS, no flags, offset 96, size 0, align 1. */
	header = image + TEST_MINIMAL_SHOFF + 64 * 3;
	t_put(header + 0, 18, 4);
	t_put(header + 4, 1, 4);
	t_put(header + 24, 96, 8);
	t_put(header + 48, 1, 8);

	/* Header 4, .symtab: name 34, SYMTAB, offset 96, size 96, link 5 (.strtab), info 2 (first non-local), align 8, entsize 24. */
	header = image + TEST_MINIMAL_SHOFF + 64 * 4;
	t_put(header + 0, 34, 4);
	t_put(header + 4, 2, 4);
	t_put(header + 24, 96, 8);
	t_put(header + 32, 96, 8);
	t_put(header + 40, 5, 4);
	t_put(header + 44, 2, 4);
	t_put(header + 48, 8, 8);
	t_put(header + 56, 24, 8);

	/* Header 5, .strtab: name 42, STRTAB, offset 192, size 9, align 1. */
	header = image + TEST_MINIMAL_SHOFF + 64 * 5;
	t_put(header + 0, 42, 4);
	t_put(header + 4, 3, 4);
	t_put(header + 24, 192, 8);
	t_put(header + 32, 9, 8);
	t_put(header + 48, 1, 8);

	/* Header 6, .shstrtab: name 50, STRTAB, offset 201, size 60, align 1. */
	header = image + TEST_MINIMAL_SHOFF + 64 * 6;
	t_put(header + 0, 50, 4);
	t_put(header + 4, 3, 4);
	t_put(header + 24, 201, 8);
	t_put(header + 32, 60, 8);
	t_put(header + 48, 1, 8);
}

/* Fills obj with the object test_write_minimal writes. */
static void
make_minimal_object(struct zc_obj *obj)
{
	static const unsigned char code[4] = { 0xc3, 0x90, 0x90, 0x90 };
	struct zc_obj_section *text;
	uint32_t section;
	uint32_t undefined;

	/* A .text section with its four bytes of code. */
	zc_obj_init(obj, &zc_target_x86_64);
	section = zc_obj_add_section(obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	text = zc_obj_section_at(obj, section);
	zc_buf_append(&text->data, code, 4);
	text->size = 4;

	/* A local label, a global function and an undefined global. */
	zc_obj_add_symbol(obj, ".Lx", ZC_STB_LOCAL, ZC_STT_NOTYPE, section, 1, 0);
	zc_obj_add_symbol(obj, "f", ZC_STB_GLOBAL, ZC_STT_FUNC, section, 0, 1);
	undefined = zc_obj_add_symbol(obj, "g", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);

	/* A PLT32 relocation of the first four bytes against g. */
	zc_obj_add_reloc(obj, section, 0, ZC_R_X86_64_PLT32, undefined, -4);
}

/* Reads an image with diagnostics going to stream; returns the status and the number of errors reported. */
static int
read_with(const unsigned char *image, size_t size, const struct zc_target *expected, FILE *stream, unsigned long *errors)
{
	struct zc_diag diag;
	struct zc_obj obj;
	int status;

	/* Reads into a fresh object and frees it, as a caller does after a failure too. */
	zc_diag_init(&diag, "test", stream);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(image, size, "test.o", expected, &obj, &diag);
	zc_obj_free(&obj);

	/* Succeeded: the status, and how many errors the read reported. */
	*errors = diag.error_count;
	return status;
}

/* Expects the image to be rejected with one error that contains reason. */
static void
expect_reject(const unsigned char *image, size_t size, const struct zc_target *expected, const char *reason)
{
	char text[512];
	FILE *stream;
	unsigned long errors;
	size_t length;
	int status;

	/* Reads with diagnostics going to a scratch file, so the message can be read back. */
	stream = tmpfile();
	CHECK(stream != NULL);
	if (stream == NULL)
		return;
	status = read_with(image, size, expected, stream, &errors);

	/* Reads the message back. */
	rewind(stream);
	length = fread(text, 1, sizeof(text) - 1, stream);
	text[length] = '\0';
	fclose(stream);

	/* A rejection is a -1, with exactly one error that says why. */
	CHECK(status == -1);
	CHECK_U64(errors, 1);
	if (strstr(text, reason) == NULL)
		printf("reject test: wanted \"%s\" in \"%s\"\n", reason, text);
	CHECK(strstr(text, reason) != NULL);
}

/* Copies the minimal image, sets one field of it and expects the reader to reject it. */
static void
reject_minimal(unsigned long position, uint64_t value, unsigned size, const char *reason)
{
	unsigned char image[TEST_MINIMAL_SIZE];

	/* A damaged copy of the image that the writer test checks byte for byte. */
	minimal_expected(image);
	t_put(image + position, value, size);
	expect_reject(image, TEST_MINIMAL_SIZE, &zc_target_x86_64, reason);
}

/* Checks the types, signedness, formats and ELF values of the three targets, and the lookups. */
static void
test_target_table(void)
{
	const struct zc_target *table[3];
	static const char *const names[3] = { "x86_64", "arm64", "riscv64" };
	static const int char_signed[3] = { 1, 0, 0 };
	static const int wchar_signed[3] = { 1, 0, 1 };
	static const int formats[3] = { ZC_FP_X87_80, ZC_FP_BINARY128, ZC_FP_BINARY128 };
	static const unsigned machines[3] = { 62, 183, 243 };
	static const unsigned flags[3] = { 0, 0, 4 };
	unsigned index;
	unsigned type;
	const char *const *runtime;
	unsigned runtime_count;

	/* The three tables, in enum zc_arch order. */
	table[0] = &zc_target_x86_64;
	table[1] = &zc_target_arm64;
	table[2] = &zc_target_riscv64;

	/* Every value of the design's table, as the psABIs give them. */
	for (index = 0; index < 3; index++) {
		CHECK_U64(table[index]->arch, index);
		CHECK_STR(table[index]->name, names[index]);

		/* All three are LP64: the same sizes and alignments, with a 16-byte long double. */
		for (type = 0; type < ZC_CT_COUNT; type++) {
			CHECK_U64(table[index]->size[type], expected_type_size[type]);
			CHECK_U64(table[index]->align[type], expected_type_size[type]);
		}

		/* The signedness of char and wchar_t differs by CPU; wchar_t is an int on all of them. */
		CHECK(table[index]->char_is_signed == char_signed[index]);
		CHECK(table[index]->wchar_is_signed == wchar_signed[index]);
		CHECK_U64(table[index]->wchar_type, ZC_CT_INT);
		CHECK_U64(table[index]->long_double_format, formats[index]);
		CHECK_U64(table[index]->max_align, 16);

		/* The ELF machine number and the e_flags every object carries. */
		CHECK_U64(table[index]->elf_machine, machines[index]);
		CHECK_U64(table[index]->elf_flags, flags[index]);

		/* The memory layout of the executables the tools make. */
		CHECK_U64(table[index]->page_size, 4096);
		CHECK_U64(table[index]->static_base, 0x400000);
		CHECK_STR(table[index]->dynamic_linker, "/lib/ld.so");
	}

	/* The run-time functions: x86_64 needs only memcpy and memset, the others the binary128 helpers too. */
	runtime = zc_target_x86_64.runtime_functions;
	runtime_count = 0;
	while (runtime[runtime_count] != NULL)
		runtime_count++;
	CHECK_U64(runtime_count, 2);
	CHECK_STR(runtime[0], "memcpy");
	CHECK_STR(runtime[1], "memset");
	runtime = zc_target_arm64.runtime_functions;
	CHECK_STR(runtime[0], "memcpy");
	CHECK_STR(runtime[2], "__addtf3");
	CHECK(zc_target_arm64.runtime_functions == zc_target_riscv64.runtime_functions);

	/* The names the lookup accepts, with their aliases. */
	CHECK(zc_target_find("x86_64") == &zc_target_x86_64);
	CHECK(zc_target_find("amd64") == &zc_target_x86_64);
	CHECK(zc_target_find("arm64") == &zc_target_arm64);
	CHECK(zc_target_find("aarch64") == &zc_target_arm64);
	CHECK(zc_target_find("riscv64") == &zc_target_riscv64);

	/* Names it must not accept: other spellings, other case, other CPUs, nothing. */
	CHECK(zc_target_find("x86-64") == NULL);
	CHECK(zc_target_find("X86_64") == NULL);
	CHECK(zc_target_find("riscv") == NULL);
	CHECK(zc_target_find("i386") == NULL);
	CHECK(zc_target_find("") == NULL);
	CHECK(zc_target_find(NULL) == NULL);

	/* The lookup by ELF machine number. */
	CHECK(zc_target_for_machine(62) == &zc_target_x86_64);
	CHECK(zc_target_for_machine(183) == &zc_target_arm64);
	CHECK(zc_target_for_machine(243) == &zc_target_riscv64);
	CHECK(zc_target_for_machine(3) == NULL);
	CHECK(zc_target_for_machine(0) == NULL);

	/* The default target is the CPU this test program was built for. */
#if defined(__x86_64__)
	CHECK(zc_target_default() == &zc_target_x86_64);
#elif defined(__aarch64__)
	CHECK(zc_target_default() == &zc_target_arm64);
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 64)
	CHECK(zc_target_default() == &zc_target_riscv64);
#else
	CHECK(zc_target_default() == NULL);
#endif
}

/*
 * Checks the relocation numbers the run-time loader accepts.
 *
 * The numbers are the sets of mk/tools/check-dynamic-elf.py (which the
 * loader's accepted types follow), written here as plain numbers.
 */
static void
test_reloc_numbers_match_rtld_checker(void)
{
	/* x86_64: {0, 1, 6, 7, 8, 16, 17, 36}. */
	CHECK_U64(ZC_R_X86_64_NONE, 0);
	CHECK_U64(ZC_R_X86_64_64, 1);
	CHECK_U64(ZC_R_X86_64_GLOB_DAT, 6);
	CHECK_U64(ZC_R_X86_64_JUMP_SLOT, 7);
	CHECK_U64(ZC_R_X86_64_RELATIVE, 8);
	CHECK_U64(ZC_R_X86_64_DTPMOD64, 16);
	CHECK_U64(ZC_R_X86_64_DTPOFF64, 17);
	CHECK_U64(ZC_R_X86_64_TLSDESC, 36);

	/* AArch64: {0, 257, 1025, 1026, 1027, 1028, 1029, 1031}. */
	CHECK_U64(ZC_R_AARCH64_NONE, 0);
	CHECK_U64(ZC_R_AARCH64_ABS64, 257);
	CHECK_U64(ZC_R_AARCH64_GLOB_DAT, 1025);
	CHECK_U64(ZC_R_AARCH64_JUMP_SLOT, 1026);
	CHECK_U64(ZC_R_AARCH64_RELATIVE, 1027);
	CHECK_U64(ZC_R_AARCH64_TLS_DTPMOD64, 1028);
	CHECK_U64(ZC_R_AARCH64_TLS_DTPREL64, 1029);
	CHECK_U64(ZC_R_AARCH64_TLSDESC, 1031);

	/* RISC-V: {0, 2, 3, 5, 7, 9}. */
	CHECK_U64(ZC_R_RISCV_NONE, 0);
	CHECK_U64(ZC_R_RISCV_64, 2);
	CHECK_U64(ZC_R_RISCV_RELATIVE, 3);
	CHECK_U64(ZC_R_RISCV_JUMP_SLOT, 5);
	CHECK_U64(ZC_R_RISCV_TLS_DTPMOD64, 7);
	CHECK_U64(ZC_R_RISCV_TLS_DTPREL64, 9);

	/* The static relocations the code generators emit: the psABI tables' numbers. */
	CHECK_U64(ZC_R_X86_64_PC32, 2);
	CHECK_U64(ZC_R_X86_64_PLT32, 4);
	CHECK_U64(ZC_R_X86_64_GOTPCREL, 9);
	CHECK_U64(ZC_R_X86_64_32, 10);
	CHECK_U64(ZC_R_X86_64_32S, 11);
	CHECK_U64(ZC_R_X86_64_TLSGD, 19);
	CHECK_U64(ZC_R_X86_64_TLSLD, 20);
	CHECK_U64(ZC_R_X86_64_GOTTPOFF, 22);
	CHECK_U64(ZC_R_X86_64_TPOFF32, 23);
	CHECK_U64(ZC_R_X86_64_PC64, 24);
	CHECK_U64(ZC_R_X86_64_GOTPCRELX, 41);
	CHECK_U64(ZC_R_X86_64_REX_GOTPCRELX, 42);
	CHECK_U64(ZC_R_AARCH64_JUMP26, 282);
	CHECK_U64(ZC_R_AARCH64_CALL26, 283);
	CHECK_U64(ZC_R_AARCH64_ADR_PREL_PG_HI21, 275);
	CHECK_U64(ZC_R_AARCH64_ADD_ABS_LO12_NC, 277);
	CHECK_U64(ZC_R_AARCH64_LDST64_ABS_LO12_NC, 286);
	CHECK_U64(ZC_R_RISCV_BRANCH, 16);
	CHECK_U64(ZC_R_RISCV_JAL, 17);
	CHECK_U64(ZC_R_RISCV_CALL, 18);
	CHECK_U64(ZC_R_RISCV_PCREL_HI20, 23);
	CHECK_U64(ZC_R_RISCV_PCREL_LO12_I, 24);
	CHECK_U64(ZC_R_RISCV_RELAX, 51);

	/* The machine numbers and the struct sizes of the ELF header. */
	CHECK_U64(ZC_EM_X86_64, 62);
	CHECK_U64(ZC_EM_AARCH64, 183);
	CHECK_U64(ZC_EM_RISCV, 243);
	CHECK_U64(ZC_EHDR_SIZE, 64);
	CHECK_U64(ZC_PHDR_SIZE, 56);
	CHECK_U64(ZC_SHDR_SIZE, 64);
	CHECK_U64(ZC_SYM_SIZE, 24);
	CHECK_U64(ZC_RELA_SIZE, 24);
	CHECK_U64(ZC_DYN_SIZE, 16);
}

/* Checks that each codec reads and writes every field at its byte position, little endian. */
static void
test_field_codec(void)
{
	/* The header of a file: the ident bytes 0xa0..0xaf, then each field filled with distinct bytes. */
	static const unsigned char file_header[64] = {
		0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xab, 0xac, 0xad, 0xae, 0xaf,
		0x01, 0x02,
		0x03, 0x04,
		0x05, 0x06, 0x07, 0x08,
		0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
		0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28,
		0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38,
		0x49, 0x4a, 0x4b, 0x4c,
		0x51, 0x52,
		0x53, 0x54,
		0x55, 0x56,
		0x57, 0x58,
		0x59, 0x5a,
		0x5b, 0x5c
	};
	static const unsigned char section_header[64] = {
		0x01, 0x02, 0x03, 0x04,
		0x05, 0x06, 0x07, 0x08,
		0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
		0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28,
		0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38,
		0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
		0x49, 0x4a, 0x4b, 0x4c,
		0x4d, 0x4e, 0x4f, 0x50,
		0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
		0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78
	};
	static const unsigned char program_header[56] = {
		0x01, 0x02, 0x03, 0x04,
		0x05, 0x06, 0x07, 0x08,
		0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
		0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28,
		0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38,
		0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
		0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
		0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68
	};
	static const unsigned char symbol_entry[24] = {
		0x01, 0x02, 0x03, 0x04,
		0x05,
		0x06,
		0x07, 0x08,
		0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
		0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28
	};
	static const unsigned char rela_entry[24] = {
		0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
		0x04, 0x03, 0x02, 0x01, 0x0d, 0x0c, 0x0b, 0x0a,
		0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
	};
	unsigned char bytes[80];
	struct zc_elf_ehdr ehdr;
	struct zc_elf_shdr shdr;
	struct zc_elf_phdr phdr;
	struct zc_elf_sym sym;
	struct zc_obj_reloc reloc;
	unsigned index;

	/* Decodes the file header: each field from its own bytes. */
	zc_elf_get_ehdr(file_header, &ehdr);
	CHECK_MEM(ehdr.ident, file_header, 16);
	CHECK_U64(ehdr.type, 0x0201);
	CHECK_U64(ehdr.machine, 0x0403);
	CHECK_U64(ehdr.version, 0x08070605UL);
	CHECK_U64(ehdr.entry, make_u64(0x18171615UL, 0x14131211UL));
	CHECK_U64(ehdr.phoff, make_u64(0x28272625UL, 0x24232221UL));
	CHECK_U64(ehdr.shoff, make_u64(0x38373635UL, 0x34333231UL));
	CHECK_U64(ehdr.flags, 0x4c4b4a49UL);
	CHECK_U64(ehdr.ehsize, 0x5251);
	CHECK_U64(ehdr.phentsize, 0x5453);
	CHECK_U64(ehdr.phnum, 0x5655);
	CHECK_U64(ehdr.shentsize, 0x5857);
	CHECK_U64(ehdr.shnum, 0x5a59);
	CHECK_U64(ehdr.shstrndx, 0x5c5b);

	/* Encodes it back to the same bytes, and writes nothing past the 64. */
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_ehdr(bytes, &ehdr);
	CHECK_MEM(bytes, file_header, 64);
	for (index = 64; index < 80; index++)
		CHECK_U64(bytes[index], 0xee);

	/* The section header: the size field 0x1122334455667788 is at bytes 32 to 39, least significant first. */
	zc_elf_get_shdr(section_header, &shdr);
	CHECK_U64(shdr.name, 0x04030201UL);
	CHECK_U64(shdr.type, 0x08070605UL);
	CHECK_U64(shdr.flags, make_u64(0x18171615UL, 0x14131211UL));
	CHECK_U64(shdr.addr, make_u64(0x28272625UL, 0x24232221UL));
	CHECK_U64(shdr.offset, make_u64(0x38373635UL, 0x34333231UL));
	CHECK_U64(shdr.size, make_u64(0x11223344UL, 0x55667788UL));
	CHECK_U64(shdr.link, 0x4c4b4a49UL);
	CHECK_U64(shdr.info, 0x504f4e4dUL);
	CHECK_U64(shdr.addralign, make_u64(0x68676665UL, 0x64636261UL));
	CHECK_U64(shdr.entsize, make_u64(0x78777675UL, 0x74737271UL));
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_shdr(bytes, &shdr);
	CHECK_MEM(bytes, section_header, 64);
	for (index = 64; index < 80; index++)
		CHECK_U64(bytes[index], 0xee);

	/* The program header. */
	zc_elf_get_phdr(program_header, &phdr);
	CHECK_U64(phdr.type, 0x04030201UL);
	CHECK_U64(phdr.flags, 0x08070605UL);
	CHECK_U64(phdr.offset, make_u64(0x18171615UL, 0x14131211UL));
	CHECK_U64(phdr.vaddr, make_u64(0x28272625UL, 0x24232221UL));
	CHECK_U64(phdr.paddr, make_u64(0x38373635UL, 0x34333231UL));
	CHECK_U64(phdr.filesz, make_u64(0x48474645UL, 0x44434241UL));
	CHECK_U64(phdr.memsz, make_u64(0x58575655UL, 0x54535251UL));
	CHECK_U64(phdr.align, make_u64(0x68676665UL, 0x64636261UL));
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_phdr(bytes, &phdr);
	CHECK_MEM(bytes, program_header, 56);
	for (index = 56; index < 80; index++)
		CHECK_U64(bytes[index], 0xee);

	/* The symbol: info and other are single bytes, the section index two. */
	zc_elf_get_sym(symbol_entry, &sym);
	CHECK_U64(sym.name, 0x04030201UL);
	CHECK_U64(sym.info, 0x05);
	CHECK_U64(sym.other, 0x06);
	CHECK_U64(sym.shndx, 0x0807);
	CHECK_U64(sym.value, make_u64(0x18171615UL, 0x14131211UL));
	CHECK_U64(sym.size, make_u64(0x28272625UL, 0x24232221UL));
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_sym(bytes, &sym);
	CHECK_MEM(bytes, symbol_entry, 24);
	for (index = 24; index < 80; index++)
		CHECK_U64(bytes[index], 0xee);

	/* The relocation entry: r_info holds the symbol 0x0a0b0c0d above the type 0x01020304; the addend is -2. */
	zc_elf_get_rela(rela_entry, &reloc);
	CHECK_U64(reloc.offset, make_u64(0x18171615UL, 0x14131211UL));
	CHECK_U64(reloc.symbol, 0x0a0b0c0dUL);
	CHECK_U64(reloc.type, 0x01020304UL);
	CHECK_I64(reloc.addend, -2);
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_rela(bytes, &reloc);
	CHECK_MEM(bytes, rela_entry, 24);
	for (index = 24; index < 80; index++)
		CHECK_U64(bytes[index], 0xee);
}

/* Checks the object model: the null entries, the lookups and the copies of names. */
static void
check_object_model(void)
{
	struct zc_obj obj;
	struct zc_obj_section *section;
	struct zc_obj_symbol *symbol;
	char name[8];
	uint32_t text;
	uint32_t data;
	uint32_t again;
	uint32_t found;

	/* A new object holds the null section and the null symbol, and takes its flags from the target. */
	zc_obj_init(&obj, &zc_target_riscv64);
	CHECK(obj.target == &zc_target_riscv64);
	CHECK_U64(obj.elf_type, ZC_ET_REL);
	CHECK_U64(obj.elf_flags, 4);
	CHECK_U64(obj.sections.count, 1);
	CHECK_U64(obj.symbols.count, 1);
	section = zc_obj_section_at(&obj, 0);
	CHECK_U64(section->type, ZC_SHT_NULL);
	CHECK_STR(section->name, "");
	symbol = zc_obj_symbol_at(&obj, 0);
	CHECK_STR(symbol->name, "");
	CHECK_U64(symbol->section, ZC_OBJ_UNDEF);

	/* Sections get consecutive numbers; a name is copied, so changing the caller's text does not change it. */
	strcpy(name, ".text");
	text = zc_obj_add_section(&obj, name, ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 0, 0);
	strcpy(name, "xxxxx");
	data = zc_obj_add_section(&obj, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0);
	again = zc_obj_add_section(&obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 4, 0);
	CHECK_U64(text, 1);
	CHECK_U64(data, 2);
	CHECK_U64(again, 3);
	section = zc_obj_section_at(&obj, text);
	CHECK_STR(section->name, ".text");
	CHECK_U64(section->align, 1);
	CHECK_U64(section->group, ZC_OBJ_NONE);
	CHECK_U64(section->size, 0);
	CHECK_U64(section->relocs.count, 0);

	/* A lookup by name finds the first of equal names, and reports a missing one. */
	found = zc_obj_find_section(&obj, ".text");
	CHECK_U64(found, 1);
	found = zc_obj_find_section(&obj, ".data");
	CHECK_U64(found, 2);
	found = zc_obj_find_section(&obj, ".bss");
	CHECK_U64(found, ZC_OBJ_NONE);

	/* Symbols are numbered from 1; the lookup skips the null symbol and finds the first of equal names. */
	found = zc_obj_add_symbol(&obj, "main", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 16, 32);
	CHECK_U64(found, 1);
	found = zc_obj_add_symbol(&obj, "main", ZC_STB_LOCAL, ZC_STT_OBJECT, data, 0, 4);
	CHECK_U64(found, 2);
	symbol = zc_obj_symbol_at(&obj, 1);
	CHECK_STR(symbol->name, "main");
	CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
	CHECK_U64(symbol->type, ZC_STT_FUNC);
	CHECK_U64(symbol->visibility, ZC_STV_DEFAULT);
	CHECK_U64(symbol->section, text);
	CHECK_U64(symbol->value, 16);
	CHECK_U64(symbol->size, 32);
	found = zc_obj_find_symbol(&obj, "main");
	CHECK_U64(found, 1);
	found = zc_obj_find_symbol(&obj, "");
	CHECK_U64(found, ZC_OBJ_NONE);
	found = zc_obj_find_symbol(&obj, "other");
	CHECK_U64(found, ZC_OBJ_NONE);

	/* A relocation goes to the list of the section it applies to. */
	zc_obj_add_reloc(&obj, data, 8, ZC_R_RISCV_64, 1, 5);
	section = zc_obj_section_at(&obj, data);
	CHECK_U64(section->relocs.count, 1);
	CHECK_U64(((struct zc_obj_reloc *)zc_vec_at(&section->relocs, 0))->offset, 8);
	CHECK_U64(((struct zc_obj_reloc *)zc_vec_at(&section->relocs, 0))->type, ZC_R_RISCV_64);
	CHECK_U64(((struct zc_obj_reloc *)zc_vec_at(&section->relocs, 0))->symbol, 1);
	CHECK_I64(((struct zc_obj_reloc *)zc_vec_at(&section->relocs, 0))->addend, 5);

	/* An object without a target has no flags. */
	zc_obj_free(&obj);
	zc_obj_init(&obj, NULL);
	CHECK(obj.target == NULL);
	CHECK_U64(obj.elf_flags, 0);
	zc_obj_free(&obj);
}

/* Checks the writer on the smallest useful object, byte for byte, and its determinism. */
static void
test_write_minimal(void)
{
	unsigned char expected[TEST_MINIMAL_SIZE];
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_buf out;
	struct zc_buf again;
	int status;

	/* The object model first: the writer is only as good as the model it reads. */
	check_object_model();

	/* Writes the object and compares the whole image with the hand-made one. */
	zc_diag_init(&diag, "test", stderr);
	make_minimal_object(&obj);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	minimal_expected(expected);
	CHECK_U64(out.length, TEST_MINIMAL_SIZE);
	if (out.length == TEST_MINIMAL_SIZE)
		CHECK_MEM(out.data, expected, TEST_MINIMAL_SIZE);

	/* A second write of the same object gives the same bytes. */
	zc_buf_init(&again);
	status = zc_elf_write_rel(&obj, &again, &diag);
	CHECK(status == 0);
	CHECK(zc_buf_equal(&out, again.data, again.length) == 1);

	/* The image does not depend on what out already holds: the same bytes follow three bytes of prefix. */
	zc_buf_free(&again);
	zc_buf_init(&again);
	zc_buf_append(&again, "abc", 3);
	status = zc_elf_write_rel(&obj, &again, &diag);
	CHECK(status == 0);
	CHECK_U64(again.length, 3 + TEST_MINIMAL_SIZE);
	CHECK_MEM(again.data, "abc", 3);
	if (again.length == 3 + TEST_MINIMAL_SIZE)
		CHECK_MEM(again.data + 3, expected, TEST_MINIMAL_SIZE);

	/* Releases everything the test made. */
	zc_buf_free(&again);
	zc_buf_free(&out);
	zc_obj_free(&obj);
}

/* Fills obj with symbols of every kind added in a mixed order, one relocation against a global and one against a local. */
static void
make_mixed_object(struct zc_obj *obj)
{
	static const unsigned char code[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	struct zc_obj_section *text;
	struct zc_obj_symbol *symbol;
	uint32_t section;
	uint32_t weak;
	uint32_t local_two;

	/* A .text section of eight bytes. */
	zc_obj_init(obj, &zc_target_x86_64);
	section = zc_obj_add_section(obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	text = zc_obj_section_at(obj, section);
	zc_buf_append(&text->data, code, 8);
	text->size = 8;

	/* The symbols, global first, in an order the writer has to change. */
	zc_obj_add_symbol(obj, "g1", ZC_STB_GLOBAL, ZC_STT_FUNC, section, 0, 8);
	zc_obj_add_symbol(obj, "l1", ZC_STB_LOCAL, ZC_STT_NOTYPE, section, 2, 0);
	weak = zc_obj_add_symbol(obj, "w1", ZC_STB_WEAK, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	local_two = zc_obj_add_symbol(obj, "l2", ZC_STB_LOCAL, ZC_STT_OBJECT, section, 4, 4);
	zc_obj_add_symbol(obj, "u", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);

	/* A hidden symbol, to see its visibility survive. */
	symbol = zc_obj_symbol_at(obj, 1);
	symbol->visibility = ZC_STV_HIDDEN;

	/* Relocations against the weak symbol (old number 3) and the second local (old number 4). */
	zc_obj_add_reloc(obj, section, 0, ZC_R_X86_64_64, weak, 0);
	zc_obj_add_reloc(obj, section, 4, ZC_R_X86_64_PC32, local_two, -4);
}

/* Checks that the writer puts local symbols first and renumbers the relocations. */
static void
test_write_symbol_order(void)
{
	static const char *const expected_names[6] = { "", "l1", "l2", "g1", "w1", "u" };
	static const unsigned expected_binding[6] = { 0, 0, 0, 1, 2, 1 };
	unsigned char image[TEST_IMAGE_MAX];
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_buf out;
	size_t symtab_header;
	size_t strtab_header;
	size_t symtab_offset;
	size_t strtab_offset;
	size_t entry;
	size_t rela_header;
	size_t rela_offset;
	unsigned index;
	int status;

	/* Writes an object whose symbols are not in local-first order. */
	zc_diag_init(&diag, "test", stderr);
	make_mixed_object(&obj);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK(out.length <= TEST_IMAGE_MAX);
	memcpy(image, out.data, out.length);

	/* The sections are .text, .rela.text, .note.GNU-stack, .symtab, .strtab, .shstrtab after the null one. */
	CHECK_U64(t_get(image + 60, 2), 7);
	symtab_header = header_at(image, 4);
	strtab_header = header_at(image, 5);
	rela_header = header_at(image, 2);
	CHECK_U64(t_get(image + symtab_header + 4, 4), 2);
	CHECK_U64(t_get(image + strtab_header + 4, 4), 3);
	CHECK_U64(t_get(image + rela_header + 4, 4), 4);

	/* The symbol table holds six entries, and its sh_info is the number of the first non-local symbol. */
	CHECK_U64(t_get(image + symtab_header + 32, 8), 6 * 24);
	CHECK_U64(t_get(image + symtab_header + 44, 4), 3);
	CHECK_U64(t_get(image + symtab_header + 40, 4), 5);
	symtab_offset = (size_t)t_get(image + symtab_header + 24, 8);
	strtab_offset = (size_t)t_get(image + strtab_header + 24, 8);

	/* The symbols follow in the order: locals in the order added, then globals and weaks in the order added. */
	for (index = 0; index < 6; index++) {
		entry = symtab_offset + index * 24;
		CHECK_STR((const char *)(image + strtab_offset + t_get(image + entry, 4)), expected_names[index]);
		CHECK_U64(image[entry + 4] >> 4, expected_binding[index]);
	}

	/* The hidden symbol (g1, now number 3) keeps its visibility in st_other, and l1 stays default. */
	CHECK_U64(image[symtab_offset + 3 * 24 + 5] & 3, 2);
	CHECK_U64(image[symtab_offset + 1 * 24 + 5] & 3, 0);

	/* The relocations name w1 as number 4 and l2 as number 2, in the object's order, with their types and addends. */
	rela_offset = (size_t)t_get(image + rela_header + 24, 8);
	CHECK_U64(t_get(image + rela_header + 32, 8), 48);
	CHECK_U64(t_get(image + rela_offset, 8), 0);
	CHECK_U64(t_get(image + rela_offset + 8, 8) >> 32, 4);
	CHECK_U64(t_get(image + rela_offset + 8, 8) & 0xffffffffU, ZC_R_X86_64_64);
	CHECK_U64(t_get(image + rela_offset + 24, 8), 4);
	CHECK_U64(t_get(image + rela_offset + 32, 8) >> 32, 2);
	CHECK_U64(t_get(image + rela_offset + 32, 8) & 0xffffffffU, ZC_R_X86_64_PC32);
	CHECK_I64((int64_t)t_get(image + rela_offset + 40, 8), -4);

	/* Releases everything the test made. */
	zc_buf_free(&out);
	zc_obj_free(&obj);
}

/* Checks the objects the writer refuses, and the section count limit. */
static void
test_write_errors(void)
{
	static const unsigned char code[4] = { 0xc3, 0x90, 0x90, 0x90 };
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_obj_section *text;
	struct zc_buf out;
	FILE *stream;
	uint32_t section;
	unsigned count;
	int status;

	/* The messages of the refusals go to a scratch file nobody reads. */
	stream = tmpfile();
	CHECK(stream != NULL);

	/* A relocation at the end of its section is outside it. */
	zc_diag_init(&diag, "test", stream);
	zc_obj_init(&obj, &zc_target_x86_64);
	section = zc_obj_add_section(&obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 0);
	text = zc_obj_section_at(&obj, section);
	zc_buf_append(&text->data, code, 4);
	text->size = 4;
	zc_obj_add_symbol(&obj, "g", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(&obj, section, 3, ZC_R_X86_64_PC32, 1, 0);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	zc_obj_add_reloc(&obj, section, 4, ZC_R_X86_64_PC32, 1, 0);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/* A section that is a group is one the writer cannot write. */
	zc_diag_init(&diag, "test", stream);
	zc_obj_init(&obj, &zc_target_x86_64);
	zc_obj_add_section(&obj, ".group", ZC_SHT_GROUP, 0, 4, 4);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/* The writer makes the symbol table, the string tables and the relocation sections itself. */
	zc_diag_init(&diag, "test", stream);
	zc_obj_init(&obj, &zc_target_x86_64);
	zc_obj_add_section(&obj, ".symtab", ZC_SHT_SYMTAB, 0, 8, 24);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/* A symbol in a section the object does not have. */
	zc_diag_init(&diag, "test", stream);
	zc_obj_init(&obj, &zc_target_x86_64);
	zc_obj_add_section(&obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 0);
	zc_obj_add_symbol(&obj, "bad", ZC_STB_GLOBAL, ZC_STT_FUNC, 5, 0, 0);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/* Absolute and common symbols have no section and are fine. */
	zc_diag_init(&diag, "test", stream);
	zc_obj_init(&obj, &zc_target_x86_64);
	zc_obj_add_symbol(&obj, "abs", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x1234, 0);
	zc_obj_add_symbol(&obj, "common", ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_OBJ_COMMON, 8, 16);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/*
	 * The file header counts sections in 16 bits below 0xff00.  The written
	 * file has the object's sections plus the three tables and the stack
	 * note (4 more here), so 0xfefb sections still fit and 0xfefc do not.
	 */
	zc_diag_init(&diag, "test", stream);
	zc_obj_init(&obj, &zc_target_x86_64);
	for (count = 1; count < 0xfefb; count++)
		zc_obj_add_section(&obj, ".s", ZC_SHT_PROGBITS, 0, 1, 0);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	zc_buf_free(&out);
	zc_buf_init(&out);
	zc_obj_add_section(&obj, ".s", ZC_SHT_PROGBITS, 0, 1, 0);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/* Closes the scratch file. */
	fclose(stream);
}

/* Checks that what the writer writes, the reader reads back as the same object. */
static void
test_roundtrip(void)
{
	struct zc_diag diag;
	struct zc_obj original;
	struct zc_obj read_back;
	struct zc_buf out;
	const struct zc_obj_section *section;
	const struct zc_obj_symbol *symbol;
	const struct zc_obj_reloc *reloc;
	uint32_t index;
	int status;

	/* Writes the minimal object and reads it back for the same target. */
	zc_diag_init(&diag, "test", stderr);
	make_minimal_object(&original);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&original, &out, &diag);
	CHECK(status == 0);
	zc_obj_init(&read_back, NULL);
	status = zc_elf_read(out.data, out.length, "minimal.o", &zc_target_x86_64, &read_back, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);

	/* The header values. */
	CHECK(read_back.target == &zc_target_x86_64);
	CHECK_U64(read_back.elf_type, ZC_ET_REL);
	CHECK_U64(read_back.elf_flags, 0);
	CHECK(read_back.soname == NULL);

	/* The sections: the file's numbering, with the .text unchanged and the tables present without contents. */
	CHECK_U64(read_back.sections.count, 7);
	section = zc_obj_section_at(&read_back, 1);
	CHECK_STR(section->name, ".text");
	CHECK_U64(section->type, ZC_SHT_PROGBITS);
	CHECK_U64(section->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);
	CHECK_U64(section->align, 16);
	CHECK_U64(section->size, 4);
	CHECK_U64(section->data.length, 4);
	CHECK_MEM(section->data.data, "\xc3\x90\x90\x90", 4);
	section = zc_obj_section_at(&read_back, 2);
	CHECK_STR(section->name, ".rela.text");
	CHECK_U64(section->type, ZC_SHT_RELA);
	CHECK_U64(section->size, 24);
	CHECK_U64(section->data.length, 0);
	section = zc_obj_section_at(&read_back, 3);
	CHECK_STR(section->name, ".note.GNU-stack");
	CHECK_U64(section->size, 0);
	section = zc_obj_section_at(&read_back, 4);
	CHECK_U64(section->type, ZC_SHT_SYMTAB);
	CHECK_U64(section->data.length, 0);

	/* The symbols, in the new numbering (the locals come first, as they were added). */
	CHECK_U64(read_back.symbols.count, 4);
	symbol = zc_obj_symbol_at(&read_back, 1);
	CHECK_STR(symbol->name, ".Lx");
	CHECK_U64(symbol->binding, ZC_STB_LOCAL);
	CHECK_U64(symbol->type, ZC_STT_NOTYPE);
	CHECK_U64(symbol->section, 1);
	CHECK_U64(symbol->value, 1);
	symbol = zc_obj_symbol_at(&read_back, 2);
	CHECK_STR(symbol->name, "f");
	CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
	CHECK_U64(symbol->type, ZC_STT_FUNC);
	CHECK_U64(symbol->section, 1);
	CHECK_U64(symbol->value, 0);
	CHECK_U64(symbol->size, 1);
	symbol = zc_obj_symbol_at(&read_back, 3);
	CHECK_STR(symbol->name, "g");
	CHECK_U64(symbol->section, ZC_OBJ_UNDEF);

	/* The relocation on .text: offset, type, symbol and addend as written. */
	section = zc_obj_section_at(&read_back, 1);
	CHECK_U64(section->relocs.count, 1);
	reloc = zc_vec_at(&section->relocs, 0);
	CHECK_U64(reloc->offset, 0);
	CHECK_U64(reloc->type, ZC_R_X86_64_PLT32);
	CHECK_U64(reloc->symbol, 3);
	CHECK_I64(reloc->addend, -4);

	/* A reader for no particular target accepts it too. */
	zc_obj_free(&read_back);
	zc_obj_init(&read_back, NULL);
	status = zc_elf_read(out.data, out.length, "minimal.o", NULL, &read_back, &diag);
	CHECK(status == 0);
	zc_obj_free(&read_back);
	zc_buf_free(&out);
	zc_obj_free(&original);

	/* The mixed object: the relocation's symbol, found by name, is the one that was named before the renumbering. */
	make_mixed_object(&original);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&original, &out, &diag);
	CHECK(status == 0);
	zc_obj_init(&read_back, NULL);
	status = zc_elf_read(out.data, out.length, "mixed.o", &zc_target_x86_64, &read_back, &diag);
	CHECK(status == 0);
	section = zc_obj_section_at(&read_back, 1);
	CHECK_U64(section->relocs.count, 2);
	reloc = zc_vec_at(&section->relocs, 0);
	symbol = zc_obj_symbol_at(&read_back, reloc->symbol);
	CHECK_STR(symbol->name, "w1");
	CHECK_U64(symbol->binding, ZC_STB_WEAK);
	reloc = zc_vec_at(&section->relocs, 1);
	symbol = zc_obj_symbol_at(&read_back, reloc->symbol);
	CHECK_STR(symbol->name, "l2");
	CHECK_U64(symbol->section, 1);
	CHECK_U64(symbol->value, 4);
	CHECK_U64(symbol->size, 4);

	/* The hidden symbol keeps its visibility, and the others stay default. */
	index = zc_obj_find_symbol(&read_back, "l1");
	CHECK_U64(index, 1);
	symbol = zc_obj_symbol_at(&read_back, index);
	CHECK_U64(symbol->visibility, ZC_STV_DEFAULT);
	index = zc_obj_find_symbol(&read_back, "g1");
	symbol = zc_obj_symbol_at(&read_back, index);
	CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);
	zc_obj_free(&read_back);
	zc_buf_free(&out);
	zc_obj_free(&original);

	/* An object with bss, an absolute and a common symbol, a stack note of its own and RISC-V flags. */
	zc_obj_init(&original, &zc_target_riscv64);
	index = zc_obj_add_section(&original, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0);
	zc_obj_section_at(&original, index)->size = 64;
	zc_obj_add_section(&original, ".note.GNU-stack", ZC_SHT_PROGBITS, 0, 1, 0);
	zc_obj_add_symbol(&original, "abs", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x1234, 0);
	zc_obj_add_symbol(&original, "common", ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_OBJ_COMMON, 8, 16);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&original, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(t_get(out.data + 18, 2), 243);
	CHECK_U64(t_get(out.data + 48, 4), 4);
	CHECK_U64(t_get(out.data + 60, 2), 6);
	zc_obj_init(&read_back, NULL);
	status = zc_elf_read(out.data, out.length, "riscv.o", &zc_target_riscv64, &read_back, &diag);
	CHECK(status == 0);
	CHECK(read_back.target == &zc_target_riscv64);
	CHECK_U64(read_back.elf_flags, 4);
	section = zc_obj_section_at(&read_back, 1);
	CHECK_U64(section->type, ZC_SHT_NOBITS);
	CHECK_U64(section->size, 64);
	CHECK_U64(section->data.length, 0);
	symbol = zc_obj_symbol_at(&read_back, 1);
	CHECK_U64(symbol->section, ZC_OBJ_ABS);
	CHECK_U64(symbol->value, 0x1234);
	symbol = zc_obj_symbol_at(&read_back, 2);
	CHECK_U64(symbol->section, ZC_OBJ_COMMON);
	CHECK_U64(symbol->value, 8);
	CHECK_U64(symbol->size, 16);
	zc_obj_free(&read_back);
	zc_buf_free(&out);
	zc_obj_free(&original);
}

/* Makes a COMDAT group image: a group of two sections signed by a global symbol. */
static size_t
make_group_image(unsigned char *image)
{
	static const unsigned char group_words[12] = { 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0 };
	static const unsigned char code[4] = { 0xc3, 0x90, 0x90, 0x90 };
	static const unsigned char names[5] = { 0, 's', 'i', 'g', 0 };
	unsigned char symbols[48];
	struct test_section sections[6];

	/* The symbol table: the null symbol, then the global "sig" in the second section. */
	memset(symbols, 0, sizeof(symbols));
	make_symbol(symbols + 24, 1, 0x10, 0, 2, 0, 4);

	/* The group is index 1: flags COMDAT, members 2 and 3; its signature is symbol 1 of the symbol table at index 5. */
	memset(sections, 0, sizeof(sections));
	sections[1].name = ".group";
	sections[1].type = ZC_SHT_GROUP;
	sections[1].link = 5;
	sections[1].info = 1;
	sections[1].align = 4;
	sections[1].entsize = 4;
	sections[1].data = group_words;
	sections[1].size = 12;

	/* Sections 2 and 3 are the members, flagged as group members. */
	sections[2].name = ".text.a";
	sections[2].type = ZC_SHT_PROGBITS;
	sections[2].flags = ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP;
	sections[2].align = 16;
	sections[2].data = code;
	sections[2].size = 4;
	sections[3].name = ".text.b";
	sections[3].type = ZC_SHT_PROGBITS;
	sections[3].flags = ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP;
	sections[3].align = 16;
	sections[3].data = code;
	sections[3].size = 4;

	/* Index 4 is the string table, index 5 the symbol table. */
	sections[4].name = ".strtab";
	sections[4].type = ZC_SHT_STRTAB;
	sections[4].align = 1;
	sections[4].data = names;
	sections[4].size = 5;
	sections[5].name = ".symtab";
	sections[5].type = ZC_SHT_SYMTAB;
	sections[5].link = 4;
	sections[5].info = 1;
	sections[5].align = 8;
	sections[5].entsize = 24;
	sections[5].data = symbols;
	sections[5].size = 48;

	/* Succeeded: the size of the image. */
	return build_elf(image, ZC_ET_REL, ZC_EM_X86_64, sections, 6);
}

/* Makes a shared object image with three dynamic symbols and the soname "libc.so". */
static size_t
make_shared_image(unsigned char *image)
{
	static const unsigned char dynstr[28] = {
		0,
		'l', 'i', 'b', 'c', '.', 's', 'o', 0,
		'p', 'u', 't', 's', 0,
		's', 't', 'd', 'o', 'u', 't', 0,
		'a', 'b', 'o', 'r', 't', 0
	};
	unsigned char dynsym[96];
	unsigned char dynamic[48];
	struct test_section sections[4];

	/* The dynamic symbols: puts (function, defined), stdout (object, defined) and abort (undefined). */
	memset(dynsym, 0, sizeof(dynsym));
	make_symbol(dynsym + 24, 9, 0x12, 0, 1, 0x1000, 8);
	make_symbol(dynsym + 48, 14, 0x11, 0, 1, 0x2000, 8);
	make_symbol(dynsym + 72, 21, 0x10, 0, 0, 0, 0);

	/* The dynamic section: DT_NEEDED (to be skipped), DT_SONAME at offset 1 of .dynstr, and the end mark. */
	memset(dynamic, 0, sizeof(dynamic));
	t_put(dynamic + 0, 1, 8);
	t_put(dynamic + 8, 9, 8);
	t_put(dynamic + 16, 14, 8);
	t_put(dynamic + 24, 1, 8);

	/* Index 1 is .dynsym, index 2 .dynstr and index 3 .dynamic. */
	memset(sections, 0, sizeof(sections));
	sections[1].name = ".dynsym";
	sections[1].type = ZC_SHT_DYNSYM;
	sections[1].flags = ZC_SHF_ALLOC;
	sections[1].link = 2;
	sections[1].info = 1;
	sections[1].align = 8;
	sections[1].entsize = 24;
	sections[1].data = dynsym;
	sections[1].size = 96;
	sections[2].name = ".dynstr";
	sections[2].type = ZC_SHT_STRTAB;
	sections[2].flags = ZC_SHF_ALLOC;
	sections[2].align = 1;
	sections[2].data = dynstr;
	sections[2].size = 28;
	sections[3].name = ".dynamic";
	sections[3].type = ZC_SHT_DYNAMIC;
	sections[3].flags = ZC_SHF_ALLOC | ZC_SHF_WRITE;
	sections[3].link = 2;
	sections[3].align = 8;
	sections[3].entsize = 16;
	sections[3].data = dynamic;
	sections[3].size = 48;

	/* Succeeded: the size of the image. */
	return build_elf(image, ZC_ET_DYN, ZC_EM_X86_64, sections, 4);
}

/* Checks that damaged files are rejected with a reason and one error. */
static void
test_read_rejects(void)
{
	unsigned char image[TEST_MINIMAL_SIZE];
	unsigned char built[TEST_IMAGE_MAX];
	size_t size;
	size_t header;

	/* A file shorter than the 64-byte header. */
	minimal_expected(image);
	expect_reject(image, 63, &zc_target_x86_64, "too short");
	expect_reject(image, 0, NULL, "too short");

	/* The identification: magic, class, byte order, version. */
	reject_minimal(1, 'X', 1, "not an ELF file");
	reject_minimal(4, 1, 1, "not a 64-bit");
	reject_minimal(5, 2, 1, "little-endian");
	reject_minimal(6, 0, 1, "version");
	reject_minimal(20, 2, 4, "version");

	/* The type: an executable is not input to a link, and other types are not objects. */
	reject_minimal(16, ZC_ET_EXEC, 2, "executable");
	reject_minimal(16, 4, 2, "file type");

	/* The machine: one the tools do not know, and one that is not the expected target. */
	reject_minimal(18, 3, 2, "machine");
	expect_reject(image, TEST_MINIMAL_SIZE, &zc_target_arm64, "different CPU");

	/* The header table: entry size, position, count and name table index. */
	reject_minimal(58, 40, 2, "header size");
	reject_minimal(40, TEST_MINIMAL_SIZE - 64, 8, "outside the file");
	reject_minimal(40, UINT64_MAX - 7, 8, "outside the file");
	reject_minimal(60, 0, 2, "too many sections");
	reject_minimal(62, 7, 2, "name table index");
	reject_minimal(62, 0xffff, 2, "name table index");
	reject_minimal(62, 1, 2, "string table");

	/* No sections at all: no shoff either. */
	minimal_expected(image);
	t_put(image + 60, 0, 2);
	t_put(image + 40, 0, 8);
	expect_reject(image, TEST_MINIMAL_SIZE, &zc_target_x86_64, "no sections");

	/* Names: outside the name table, and a name the table ends before terminating. */
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 1 + 0, 1000, 4, "outside the name table");
	reject_minimal(260, 'x', 1, "outside the name table");

	/* Sections: contents outside the file, an alignment that is no power of two. */
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 1 + 32, 100000, 8, "outside the file");
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 1 + 48, 3, 8, "power of two");

	/* Symbols: a section that does not exist, the extended index, a name outside the table, a bad common alignment. */
	reject_minimal(96 + 24 + 6, 9, 2, "does not exist");
	reject_minimal(96 + 24 + 6, ZC_SHN_XINDEX, 2, "extended");
	reject_minimal(96 + 24 + 6, 0xff20, 2, "reserved");
	reject_minimal(96 + 48 + 0, 100, 4, "outside the string table");
	minimal_expected(image);
	t_put(image + 96 + 24 + 6, ZC_SHN_COMMON, 2);
	t_put(image + 96 + 24 + 8, 3, 8);
	expect_reject(image, TEST_MINIMAL_SIZE, &zc_target_x86_64, "power of two");

	/* The symbol table: its entry size and its size. */
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 4 + 56, 16, 8, "malformed");
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 4 + 32, 100, 8, "malformed");
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 3 + 4, ZC_SHT_SYMTAB, 4, "more than one symbol table");

	/* Relocations: a symbol out of range, the entry size, the kinds without addends, the links. */
	reject_minimal(72 + 12, 10, 4, "does not exist");
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 2 + 56, 16, 8, "malformed");
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 2 + 4, ZC_SHT_REL, 4, "REL relocations");
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 2 + 40, 1, 4, "symbol table");
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 2 + 44, 0, 4, "does not exist");
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 2 + 44, 2, 4, "without contents");
	reject_minimal(TEST_MINIMAL_SHOFF + 64 * 1 + 4, ZC_SHT_NOBITS, 4, "without contents");

	/* Groups: the flags, a member out of range, a member that is the group, the entry size, the size, the signature symbol. */
	size = make_group_image(built);
	header = header_at(built, 1);
	CHECK(size > 0);
	t_put(built + t_get(built + header + 24, 8), 2, 4);
	expect_reject(built, size, &zc_target_x86_64, "unsupported flags");
	size = make_group_image(built);
	t_put(built + t_get(built + header + 24, 8) + 8, 9, 4);
	expect_reject(built, size, &zc_target_x86_64, "not a section of the file");
	size = make_group_image(built);
	t_put(built + t_get(built + header + 24, 8) + 8, 1, 4);
	expect_reject(built, size, &zc_target_x86_64, "not a section of the file");
	size = make_group_image(built);
	t_put(built + header + 56, 8, 8);
	expect_reject(built, size, &zc_target_x86_64, "malformed");
	size = make_group_image(built);
	t_put(built + header + 32, 6, 8);
	expect_reject(built, size, &zc_target_x86_64, "malformed");
	size = make_group_image(built);
	t_put(built + header + 44, 5, 4);
	expect_reject(built, size, &zc_target_x86_64, "signature symbol");

	/* Shared objects: no dynamic symbol table, a soname outside the table, entries of the wrong size. */
	size = make_shared_image(built);
	header = header_at(built, 1);
	t_put(built + header + 4, ZC_SHT_PROGBITS, 4);
	expect_reject(built, size, &zc_target_x86_64, "no dynamic symbol table");
	size = make_shared_image(built);
	t_put(built + t_get(built + header_at(built, 3) + 24, 8) + 24, 1000, 8);
	expect_reject(built, size, &zc_target_x86_64, "outside the string table");
	size = make_shared_image(built);
	t_put(built + t_get(built + header_at(built, 3) + 24, 8) + 24, (uint64_t)1 << 32 | 1, 8);
	expect_reject(built, size, &zc_target_x86_64, "outside the string table");
	size = make_shared_image(built);
	t_put(built + header_at(built, 3) + 56, 8, 8);
	expect_reject(built, size, &zc_target_x86_64, "malformed");
	size = make_shared_image(built);
	t_put(built + header + 56, 16, 8);
	expect_reject(built, size, &zc_target_x86_64, "malformed");
	size = make_shared_image(built);
	t_put(built + t_get(built + header + 24, 8) + 24, 100, 4);
	expect_reject(built, size, &zc_target_x86_64, "outside the string table");
}

/* Checks that a group's members point at the group. */
static void
test_read_group(void)
{
	unsigned char image[TEST_IMAGE_MAX];
	struct zc_diag diag;
	struct zc_obj obj;
	const struct zc_obj_section *section;
	const struct zc_obj_symbol *symbol;
	size_t size;
	int status;

	/* Reads the image of a COMDAT group of two sections. */
	size = make_group_image(image);
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(image, size, "group.o", &zc_target_x86_64, &obj, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);

	/* The group section is kept with its contents; the members point at it; nothing else does. */
	CHECK_U64(obj.sections.count, 7);
	section = zc_obj_section_at(&obj, 1);
	CHECK_U64(section->type, ZC_SHT_GROUP);
	CHECK_U64(section->data.length, 12);
	CHECK_U64(section->group, ZC_OBJ_NONE);
	section = zc_obj_section_at(&obj, 2);
	CHECK_STR(section->name, ".text.a");
	CHECK_U64(section->group, 1);
	CHECK_U64(section->flags & ZC_SHF_GROUP, ZC_SHF_GROUP);
	section = zc_obj_section_at(&obj, 3);
	CHECK_U64(section->group, 1);
	section = zc_obj_section_at(&obj, 4);
	CHECK_U64(section->group, ZC_OBJ_NONE);

	/* The group's signature, the global symbol, is in the symbol table. */
	CHECK_U64(obj.symbols.count, 2);
	symbol = zc_obj_symbol_at(&obj, 1);
	CHECK_STR(symbol->name, "sig");
	CHECK_U64(symbol->section, 2);
	zc_obj_free(&obj);
}

/* Checks the dynamic symbols and soname of a shared object. */
static void
test_read_shared(void)
{
	unsigned char image[TEST_IMAGE_MAX];
	struct zc_diag diag;
	struct zc_obj obj;
	const struct zc_obj_symbol *symbol;
	size_t size;
	int status;

	/* Reads a shared object image. */
	size = make_shared_image(image);
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(image, size, "libc.so", &zc_target_x86_64, &obj, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	CHECK_U64(obj.elf_type, ZC_ET_DYN);
	CHECK(obj.target == &zc_target_x86_64);
	CHECK_STR(obj.soname, "libc.so");

	/* Only the null section is kept: a shared object contributes its symbols and name. */
	CHECK_U64(obj.sections.count, 1);

	/* The three dynamic symbols, defined ones in a nonzero section and the undefined one in none. */
	CHECK_U64(obj.symbols.count, 4);
	symbol = zc_obj_symbol_at(&obj, 1);
	CHECK_STR(symbol->name, "puts");
	CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
	CHECK_U64(symbol->type, ZC_STT_FUNC);
	CHECK(symbol->section != ZC_OBJ_UNDEF);
	CHECK_U64(symbol->value, 0x1000);
	CHECK_U64(symbol->size, 8);
	symbol = zc_obj_symbol_at(&obj, 2);
	CHECK_STR(symbol->name, "stdout");
	CHECK_U64(symbol->type, ZC_STT_OBJECT);
	CHECK(symbol->section != ZC_OBJ_UNDEF);
	CHECK_U64(symbol->value, 0x2000);
	symbol = zc_obj_symbol_at(&obj, 3);
	CHECK_STR(symbol->name, "abort");
	CHECK_U64(symbol->section, ZC_OBJ_UNDEF);
	zc_obj_free(&obj);

	/* Without a dynamic section there is no soname, and the symbols are still read. */
	size = make_shared_image(image);
	t_put(image + header_at(image, 3) + 4, ZC_SHT_PROGBITS, 4);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(image, size, "libc.so", NULL, &obj, &diag);
	CHECK(status == 0);
	CHECK(obj.soname == NULL);
	CHECK_U64(obj.symbols.count, 4);
	zc_obj_free(&obj);
}

/* Runs the reader on one damaged image per round and checks that it ends with 0 or -1, and one error for -1. */
static void
fuzz_image(const unsigned char *original, size_t size, unsigned rounds)
{
	unsigned char image[TEST_IMAGE_MAX];
	FILE *stream;
	unsigned long errors;
	unsigned round;
	unsigned changes;
	unsigned change;
	size_t length;
	int status;

	/* Diagnostics of every round go to one scratch file nobody reads. */
	stream = tmpfile();
	CHECK(stream != NULL);
	if (stream == NULL)
		return;

	/* Each round damages one to four bytes, and every sixth round also cuts the file short. */
	for (round = 0; round < rounds; round++) {
		memcpy(image, original, size);
		changes = 1 + (unsigned)(random_next() % 4);
		for (change = 0; change < changes; change++)
			image[random_next() % size] = (unsigned char)random_next();
		length = size;
		if (round % 6 == 5)
			length = (size_t)(random_next() % (size + 1));

		/* The read must end, with a status that is one of the two and, for a failure, one error. */
		status = read_with(image, length, NULL, stream, &errors);
		if (status == 0) {
			CHECK_U64(errors, 0);
		} else {
			CHECK(status == -1);
			CHECK_U64(errors, 1);
		}
	}
	fclose(stream);
}

/* Checks that damaged files never crash the reader. */
static void
test_read_fuzz(void)
{
	unsigned char image[TEST_IMAGE_MAX];
	unsigned char minimal[TEST_MINIMAL_SIZE];
	size_t size;

	/* Damages the image the writer test checks, 20000 times. */
	random_seed();
	minimal_expected(minimal);
	fuzz_image(minimal, TEST_MINIMAL_SIZE, 20000);

	/* Damages a group image and a shared object image, which reach the other readers. */
	size = make_group_image(image);
	fuzz_image(image, size, 5000);
	size = make_shared_image(image);
	fuzz_image(image, size, 5000);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_target_table();
	test_reloc_numbers_match_rtld_checker();
	test_field_codec();
	test_write_minimal();
	test_write_symbol_order();
	test_write_errors();
	test_roundtrip();
	test_read_rejects();
	test_read_group();
	test_read_shared();
	test_read_fuzz();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_elf");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
