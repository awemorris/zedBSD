/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the target table, the ELF constants and codecs, the relocatable writer and the reader
 * (ELF32 and ELF64, both byte orders, REL and RELA, COMDAT groups).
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

static size_t make_version_image(unsigned char *image, int wide, int big, unsigned machine, size_t *version_header);
static int count_versioned(const unsigned char *image, size_t size, const struct zc_target *target);
static void test_read_versions(void);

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
	CHECK(zc_target_find("i486") == NULL);
	CHECK(zc_target_find("sparc") == NULL);
	CHECK(zc_target_find("") == NULL);
	CHECK(zc_target_find(NULL) == NULL);

	/* The lookup by ELF machine number. */
	CHECK(zc_target_for_machine(62) == &zc_target_x86_64);
	CHECK(zc_target_for_machine(183) == &zc_target_arm64);
	CHECK(zc_target_for_machine(243) == &zc_target_riscv64);
	CHECK(zc_target_for_machine(3) == &zc_target_i386);
	CHECK(zc_target_for_machine(0) == NULL);
	CHECK(zc_target_for_machine(2) == NULL);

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

/*
 * One field of a header: where it is in the file and how many bytes it takes.
 */
struct test_field {
	unsigned offset;
	unsigned size;
};

/*
 * The fields of the file header in the order of struct zc_elf_ehdr after the identification bytes (type,
 * machine, version, entry, phoff, shoff, flags, ehsize, phentsize, phnum, shentsize, shnum, shstrndx),
 * with the offsets of [GABI] Elf32_Ehdr and Elf64_Ehdr.
 */
static const struct test_field test_ehdr32_fields[13] = {
	{ 16, 2 }, { 18, 2 }, { 20, 4 }, { 24, 4 }, { 28, 4 }, { 32, 4 }, { 36, 4 },
	{ 40, 2 }, { 42, 2 }, { 44, 2 }, { 46, 2 }, { 48, 2 }, { 50, 2 }
};
static const struct test_field test_ehdr64_fields[13] = {
	{ 16, 2 }, { 18, 2 }, { 20, 4 }, { 24, 8 }, { 32, 8 }, { 40, 8 }, { 48, 4 },
	{ 52, 2 }, { 54, 2 }, { 56, 2 }, { 58, 2 }, { 60, 2 }, { 62, 2 }
};

/*
 * The fields of the section header in the order of struct zc_elf_shdr (name, type, flags, addr, offset,
 * size, link, info, addralign, entsize), with the offsets of [GABI] Elf32_Shdr and Elf64_Shdr.
 */
static const struct test_field test_shdr32_fields[10] = {
	{ 0, 4 }, { 4, 4 }, { 8, 4 }, { 12, 4 }, { 16, 4 }, { 20, 4 }, { 24, 4 }, { 28, 4 }, { 32, 4 }, { 36, 4 }
};
static const struct test_field test_shdr64_fields[10] = {
	{ 0, 4 }, { 4, 4 }, { 8, 8 }, { 16, 8 }, { 24, 8 }, { 32, 8 }, { 40, 4 }, { 44, 4 }, { 48, 8 }, { 56, 8 }
};

/*
 * The fields of the program header in the order of struct zc_elf_phdr (type, flags, offset, vaddr, paddr,
 * filesz, memsz, align), with the offsets of [GABI] Elf32_Phdr (flags after memsz) and Elf64_Phdr.
 */
static const struct test_field test_phdr32_fields[8] = {
	{ 0, 4 }, { 24, 4 }, { 4, 4 }, { 8, 4 }, { 12, 4 }, { 16, 4 }, { 20, 4 }, { 28, 4 }
};
static const struct test_field test_phdr64_fields[8] = {
	{ 0, 4 }, { 4, 4 }, { 8, 8 }, { 16, 8 }, { 24, 8 }, { 32, 8 }, { 40, 8 }, { 48, 8 }
};

/*
 * The fields of the symbol in the order of struct zc_elf_sym (name, info, other, shndx, value, size), with
 * the offsets of [GABI] Elf32_Sym (value and size before info) and Elf64_Sym.
 */
static const struct test_field test_sym32_fields[6] = {
	{ 0, 4 }, { 12, 1 }, { 13, 1 }, { 14, 2 }, { 4, 4 }, { 8, 4 }
};
static const struct test_field test_sym64_fields[6] = {
	{ 0, 4 }, { 4, 1 }, { 5, 1 }, { 6, 2 }, { 8, 8 }, { 16, 8 }
};

/* The four byte forms of an ELF file: ELF32 and ELF64, little and big endian. */
static const struct zc_elf_form test_forms[4] = {
	{ ZC_ELFCLASS32, 0 }, { ZC_ELFCLASS32, 1 }, { ZC_ELFCLASS64, 0 }, { ZC_ELFCLASS64, 1 }
};

/* Writes value in size bytes in the given byte order; the tests' own writer, apart from the codecs under test. */
static void
t_put_order(unsigned char *bytes, uint64_t value, unsigned size, int big_endian)
{
	unsigned index;

	/* Big endian puts the most significant byte first. */
	if (big_endian) {
		for (index = 0; index < size; index++)
			bytes[index] = (unsigned char)((value >> (8 * (size - 1 - index))) & 0xff);
		return;
	}

	/* Little endian puts it last. */
	t_put(bytes, value, size);
}

/* Fills the 13 values of a file header from the structure. */
static void
ehdr_values(const struct zc_elf_ehdr *ehdr, uint64_t *values)
{
	/* In the order of the structure. */
	values[0] = ehdr->type;
	values[1] = ehdr->machine;
	values[2] = ehdr->version;
	values[3] = ehdr->entry;
	values[4] = ehdr->phoff;
	values[5] = ehdr->shoff;
	values[6] = ehdr->flags;
	values[7] = ehdr->ehsize;
	values[8] = ehdr->phentsize;
	values[9] = ehdr->phnum;
	values[10] = ehdr->shentsize;
	values[11] = ehdr->shnum;
	values[12] = ehdr->shstrndx;
}

/* Fills the file header from its 13 values. */
static void
ehdr_from_values(struct zc_elf_ehdr *ehdr, const uint64_t *values)
{
	/* In the order of the structure. */
	ehdr->type = (uint16_t)values[0];
	ehdr->machine = (uint16_t)values[1];
	ehdr->version = (uint32_t)values[2];
	ehdr->entry = values[3];
	ehdr->phoff = values[4];
	ehdr->shoff = values[5];
	ehdr->flags = (uint32_t)values[6];
	ehdr->ehsize = (uint16_t)values[7];
	ehdr->phentsize = (uint16_t)values[8];
	ehdr->phnum = (uint16_t)values[9];
	ehdr->shentsize = (uint16_t)values[10];
	ehdr->shnum = (uint16_t)values[11];
	ehdr->shstrndx = (uint16_t)values[12];
}

/* Fills the 10 values of a section header from the structure. */
static void
shdr_values(const struct zc_elf_shdr *shdr, uint64_t *values)
{
	/* In the order of the structure. */
	values[0] = shdr->name;
	values[1] = shdr->type;
	values[2] = shdr->flags;
	values[3] = shdr->addr;
	values[4] = shdr->offset;
	values[5] = shdr->size;
	values[6] = shdr->link;
	values[7] = shdr->info;
	values[8] = shdr->addralign;
	values[9] = shdr->entsize;
}

/* Fills the section header from its 10 values. */
static void
shdr_from_values(struct zc_elf_shdr *shdr, const uint64_t *values)
{
	/* In the order of the structure. */
	shdr->name = (uint32_t)values[0];
	shdr->type = (uint32_t)values[1];
	shdr->flags = values[2];
	shdr->addr = values[3];
	shdr->offset = values[4];
	shdr->size = values[5];
	shdr->link = (uint32_t)values[6];
	shdr->info = (uint32_t)values[7];
	shdr->addralign = values[8];
	shdr->entsize = values[9];
}

/* Fills the 8 values of a program header from the structure. */
static void
phdr_values(const struct zc_elf_phdr *phdr, uint64_t *values)
{
	/* In the order of the structure. */
	values[0] = phdr->type;
	values[1] = phdr->flags;
	values[2] = phdr->offset;
	values[3] = phdr->vaddr;
	values[4] = phdr->paddr;
	values[5] = phdr->filesz;
	values[6] = phdr->memsz;
	values[7] = phdr->align;
}

/* Fills the program header from its 8 values. */
static void
phdr_from_values(struct zc_elf_phdr *phdr, const uint64_t *values)
{
	/* In the order of the structure. */
	phdr->type = (uint32_t)values[0];
	phdr->flags = (uint32_t)values[1];
	phdr->offset = values[2];
	phdr->vaddr = values[3];
	phdr->paddr = values[4];
	phdr->filesz = values[5];
	phdr->memsz = values[6];
	phdr->align = values[7];
}

/* Fills the 6 values of a symbol from the structure. */
static void
sym_values(const struct zc_elf_sym *sym, uint64_t *values)
{
	/* In the order of the structure. */
	values[0] = sym->name;
	values[1] = sym->info;
	values[2] = sym->other;
	values[3] = sym->shndx;
	values[4] = sym->value;
	values[5] = sym->size;
}

/* Fills the symbol from its 6 values. */
static void
sym_from_values(struct zc_elf_sym *sym, const uint64_t *values)
{
	/* In the order of the structure. */
	sym->name = (uint32_t)values[0];
	sym->info = (unsigned char)values[1];
	sym->other = (unsigned char)values[2];
	sym->shndx = (uint16_t)values[3];
	sym->value = values[4];
	sym->size = values[5];
}

/*
 * Checks one header kind in one byte form: an image is built from random field values at the offsets of
 * the table, decoded, and encoded again.
 *
 * kind: 0 file header, 1 section header, 2 program header, 3 symbol.  The decode must give the values, the
 * encode of the decoded structure must give the image again and write nothing past the header's size.
 */
static void
check_header_form(unsigned kind, const struct zc_elf_form *form)
{
	const struct test_field *fields;
	unsigned count;
	unsigned header_size;
	uint64_t expected[13];
	uint64_t actual[13];
	unsigned char image[96];
	unsigned char written[96];
	struct zc_elf_ehdr ehdr;
	struct zc_elf_shdr shdr;
	struct zc_elf_phdr phdr;
	struct zc_elf_sym sym;
	unsigned is_32;
	unsigned index;
	unsigned width;
	unsigned long round;

	/* The table, count and size of this kind in this class. */
	is_32 = (form->elf_class == ZC_ELFCLASS32);
	fields = NULL;
	count = 0;
	header_size = 0;
	if (kind == 0) {
		fields = test_ehdr64_fields;
		if (is_32)
			fields = test_ehdr32_fields;
		count = 13;
		header_size = zc_elf_ehdr_size(form);
	} else if (kind == 1) {
		fields = test_shdr64_fields;
		if (is_32)
			fields = test_shdr32_fields;
		count = 10;
		header_size = zc_elf_shdr_size(form);
	} else if (kind == 2) {
		fields = test_phdr64_fields;
		if (is_32)
			fields = test_phdr32_fields;
		count = 8;
		header_size = zc_elf_phdr_size(form);
	} else {
		fields = test_sym64_fields;
		if (is_32)
			fields = test_sym32_fields;
		count = 6;
		header_size = zc_elf_sym_size(form);
	}

	/* Several images of distinct random values: every field takes the random bytes of its own width. */
	for (round = 0; round < 50; round++) {
		memset(image, 0xee, sizeof(image));
		for (index = 0; index < 16; index++)
			image[index] = (unsigned char)(0xa0 + index);
		for (index = 0; index < count; index++) {
			width = fields[index].size;
			expected[index] = random_next();
			if (width < 8)
				expected[index] = expected[index] & (((uint64_t)1 << (8 * width)) - 1);
			t_put_order(image + fields[index].offset, expected[index], width, form->big_endian);
		}

		/* The decode reads every field from its offset in the form's byte order. */
		memset(actual, 0, sizeof(actual));
		if (kind == 0) {
			zc_elf_get_ehdr_form(form, image, &ehdr);
			CHECK_MEM(ehdr.ident, image, 16);
			ehdr_values(&ehdr, actual);
		} else if (kind == 1) {
			zc_elf_get_shdr_form(form, image, &shdr);
			shdr_values(&shdr, actual);
		} else if (kind == 2) {
			zc_elf_get_phdr_form(form, image, &phdr);
			phdr_values(&phdr, actual);
		} else {
			zc_elf_get_sym_form(form, image, &sym);
			sym_values(&sym, actual);
		}
		for (index = 0; index < count; index++)
			CHECK_U64(actual[index], expected[index]);

		/* The encode of the values gives the image again, and nothing past the header. */
		memset(written, 0xee, sizeof(written));
		for (index = 0; index < 16; index++)
			written[index] = (unsigned char)(0xa0 + index);
		if (kind == 0) {
			ehdr_from_values(&ehdr, expected);
			zc_elf_put_ehdr_form(form, written, &ehdr);
		} else if (kind == 1) {
			shdr_from_values(&shdr, expected);
			zc_elf_put_shdr_form(form, written, &shdr);
		} else if (kind == 2) {
			phdr_from_values(&phdr, expected);
			zc_elf_put_phdr_form(form, written, &phdr);
		} else {
			sym_from_values(&sym, expected);
			zc_elf_put_sym_form(form, written, &sym);
		}
		CHECK_MEM(written, image, sizeof(image));
	}
	CHECK_U64(written[header_size], 0xee);
}

/* Checks the sizes in a file of every structure in each of the four forms, from the [GABI] declarations. */
static void
test_form_sizes(void)
{
	static const unsigned ehdr_size[4] = { 52, 52, 64, 64 };
	static const unsigned shdr_size[4] = { 40, 40, 64, 64 };
	static const unsigned phdr_size[4] = { 32, 32, 56, 56 };
	static const unsigned sym_size[4] = { 16, 16, 24, 24 };
	static const unsigned rel_size[4] = { 8, 8, 16, 16 };
	static const unsigned rela_size[4] = { 12, 12, 24, 24 };
	static const unsigned dyn_size[4] = { 8, 8, 16, 16 };
	struct zc_elf_form form;
	unsigned index;

	/* Every form. */
	for (index = 0; index < 4; index++) {
		CHECK_U64(zc_elf_ehdr_size(&test_forms[index]), ehdr_size[index]);
		CHECK_U64(zc_elf_shdr_size(&test_forms[index]), shdr_size[index]);
		CHECK_U64(zc_elf_phdr_size(&test_forms[index]), phdr_size[index]);
		CHECK_U64(zc_elf_sym_size(&test_forms[index]), sym_size[index]);
		CHECK_U64(zc_elf_rel_size(&test_forms[index], 0), rel_size[index]);
		CHECK_U64(zc_elf_rel_size(&test_forms[index], 1), rela_size[index]);
		CHECK_U64(zc_elf_dyn_size(&test_forms[index]), dyn_size[index]);
	}

	/* The form of each target comes from its table. */
	zc_elf_form_of(&zc_target_x86_64, &form);
	CHECK_U64(form.elf_class, ZC_ELFCLASS64);
	CHECK(form.big_endian == 0);
	zc_elf_form_of(&zc_target_i386, &form);
	CHECK_U64(form.elf_class, ZC_ELFCLASS32);
	CHECK(form.big_endian == 0);
	zc_elf_form_of(&zc_target_ppc32, &form);
	CHECK_U64(form.elf_class, ZC_ELFCLASS32);
	CHECK(form.big_endian == 1);
	zc_elf_form_of(&zc_target_ppc64, &form);
	CHECK_U64(form.elf_class, ZC_ELFCLASS64);
	CHECK(form.big_endian == 1);
	zc_elf_form_of(&zc_target_m68k, &form);
	CHECK_U64(form.elf_class, ZC_ELFCLASS32);
	CHECK(form.big_endian == 1);
}

/* Checks that the file, section, program and symbol codecs of all four forms read and write each field where [GABI] puts it. */
static void
test_form_headers(void)
{
	/* An ELF32 big-endian PowerPC relocatable file header, byte by byte as a linker writes it. */
	static const unsigned char ppc_header[52] = {
		0x7f, 'E', 'L', 'F', 0x01, 0x02, 0x01, 0x00, 0, 0, 0, 0, 0, 0, 0, 0,
		0x00, 0x01,
		0x00, 0x14,
		0x00, 0x00, 0x00, 0x01,
		0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x01, 0x00,
		0x00, 0x00, 0x00, 0x00,
		0x00, 0x34,
		0x00, 0x00,
		0x00, 0x00,
		0x00, 0x28,
		0x00, 0x05,
		0x00, 0x04
	};
	/* An ELF32 little-endian Intel386 relocatable file header. */
	static const unsigned char i386_header[52] = {
		0x7f, 'E', 'L', 'F', 0x01, 0x01, 0x01, 0x00, 0, 0, 0, 0, 0, 0, 0, 0,
		0x01, 0x00,
		0x03, 0x00,
		0x01, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00,
		0x00, 0x01, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00,
		0x34, 0x00,
		0x00, 0x00,
		0x00, 0x00,
		0x28, 0x00,
		0x05, 0x00,
		0x04, 0x00
	};
	unsigned char bytes[64];
	struct zc_elf_ehdr ehdr;
	unsigned kind;
	unsigned index;

	/* The PowerPC header: machine 20, section header table at 0x100, five sections, the names in the last of them. */
	zc_elf_get_ehdr_form(&test_forms[1], ppc_header, &ehdr);
	CHECK_U64(ehdr.type, ZC_ET_REL);
	CHECK_U64(ehdr.machine, ZC_EM_PPC);
	CHECK_U64(ehdr.version, 1);
	CHECK_U64(ehdr.shoff, 0x100);
	CHECK_U64(ehdr.ehsize, 52);
	CHECK_U64(ehdr.shentsize, 40);
	CHECK_U64(ehdr.shnum, 5);
	CHECK_U64(ehdr.shstrndx, 4);
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_ehdr_form(&test_forms[1], bytes, &ehdr);
	CHECK_MEM(bytes, ppc_header, 52);
	CHECK_U64(bytes[52], 0xee);

	/* The Intel386 header: the same values, little endian. */
	zc_elf_get_ehdr_form(&test_forms[0], i386_header, &ehdr);
	CHECK_U64(ehdr.type, ZC_ET_REL);
	CHECK_U64(ehdr.machine, ZC_EM_386);
	CHECK_U64(ehdr.shoff, 0x100);
	CHECK_U64(ehdr.shnum, 5);
	CHECK_U64(ehdr.shstrndx, 4);
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_ehdr_form(&test_forms[0], bytes, &ehdr);
	CHECK_MEM(bytes, i386_header, 52);
	CHECK_U64(bytes[52], 0xee);

	/* Every kind in every form. */
	random_seed();
	for (kind = 0; kind < 4; kind++) {
		for (index = 0; index < 4; index++)
			check_header_form(kind, &test_forms[index]);
	}
}

/* Checks the REL and RELA entries of all four forms against entries written out by hand. */
static void
test_form_relocs(void)
{
	/* ELF32 little endian: offset 0x14131211, r_info 0x0a0b0c0d (symbol 0x0a0b0c, type 0x0d), addend -2. */
	static const unsigned char rela32_le[12] = {
		0x11, 0x12, 0x13, 0x14, 0x0d, 0x0c, 0x0b, 0x0a, 0xfe, 0xff, 0xff, 0xff
	};
	/* ELF32 big endian: offset 0x11121314, the same r_info and addend. */
	static const unsigned char rela32_be[12] = {
		0x11, 0x12, 0x13, 0x14, 0x0a, 0x0b, 0x0c, 0x0d, 0xff, 0xff, 0xff, 0xfe
	};
	/* ELF64 little endian: offset 0x1817161514131211, symbol 0x0a0b0c0d, type 0x01020304, addend -2. */
	static const unsigned char rela64_le[24] = {
		0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
		0x04, 0x03, 0x02, 0x01, 0x0d, 0x0c, 0x0b, 0x0a,
		0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
	};
	/* ELF64 big endian: offset 0x1112131415161718, the same symbol, type and addend. */
	static const unsigned char rela64_be[24] = {
		0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
		0x0a, 0x0b, 0x0c, 0x0d, 0x01, 0x02, 0x03, 0x04,
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe
	};
	unsigned char bytes[32];
	struct zc_obj_reloc reloc;

	/* ELF32 little endian RELA. */
	memset(&reloc, 0x55, sizeof(reloc));
	zc_elf_get_rel_form(&test_forms[0], rela32_le, 1, &reloc);
	CHECK_U64(reloc.offset, 0x14131211UL);
	CHECK_U64(reloc.symbol, 0x0a0b0cUL);
	CHECK_U64(reloc.type, 0x0d);
	CHECK_I64(reloc.addend, -2);
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_rel_form(&test_forms[0], bytes, 1, &reloc);
	CHECK_MEM(bytes, rela32_le, 12);
	CHECK_U64(bytes[12], 0xee);

	/* The same entry read as REL: the addend is not in the entry, so 0, and only 8 bytes are written. */
	memset(&reloc, 0x55, sizeof(reloc));
	zc_elf_get_rel_form(&test_forms[0], rela32_le, 0, &reloc);
	CHECK_U64(reloc.offset, 0x14131211UL);
	CHECK_U64(reloc.symbol, 0x0a0b0cUL);
	CHECK_U64(reloc.type, 0x0d);
	CHECK_I64(reloc.addend, 0);
	reloc.addend = -2;
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_rel_form(&test_forms[0], bytes, 0, &reloc);
	CHECK_MEM(bytes, rela32_le, 8);
	CHECK_U64(bytes[8], 0xee);

	/* ELF32 big endian RELA. */
	memset(&reloc, 0x55, sizeof(reloc));
	zc_elf_get_rel_form(&test_forms[1], rela32_be, 1, &reloc);
	CHECK_U64(reloc.offset, 0x11121314UL);
	CHECK_U64(reloc.symbol, 0x0a0b0cUL);
	CHECK_U64(reloc.type, 0x0d);
	CHECK_I64(reloc.addend, -2);
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_rel_form(&test_forms[1], bytes, 1, &reloc);
	CHECK_MEM(bytes, rela32_be, 12);
	CHECK_U64(bytes[12], 0xee);

	/* ELF32 big endian REL. */
	zc_elf_get_rel_form(&test_forms[1], rela32_be, 0, &reloc);
	CHECK_U64(reloc.symbol, 0x0a0b0cUL);
	CHECK_U64(reloc.type, 0x0d);
	CHECK_I64(reloc.addend, 0);

	/* A type with the high bit set is the whole low byte of r_info: bytes e0 0c 0b 0a read little endian are 0x0a0b0ce0. */
	memset(bytes, 0, sizeof(bytes));
	bytes[4] = 0xe0;
	bytes[5] = 0x0c;
	bytes[6] = 0x0b;
	bytes[7] = 0x0a;
	zc_elf_get_rel_form(&test_forms[0], bytes, 0, &reloc);
	CHECK_U64(reloc.symbol, 0x0a0b0cUL);
	CHECK_U64(reloc.type, 0xe0);
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_rel_form(&test_forms[0], bytes, 0, &reloc);
	CHECK(bytes[4] == 0xe0);
	CHECK(bytes[5] == 0x0c);
	CHECK(bytes[6] == 0x0b);
	CHECK(bytes[7] == 0x0a);

	/* An addend that does not fit a signed word is written as its low 32 bits and read back sign-extended. */
	reloc.addend = (int64_t)2147483647L + 1;
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_rel_form(&test_forms[1], bytes, 1, &reloc);
	CHECK(bytes[8] == 0x80);
	CHECK(bytes[9] == 0x00);
	CHECK(bytes[10] == 0x00);
	CHECK(bytes[11] == 0x00);
	zc_elf_get_rel_form(&test_forms[1], bytes, 1, &reloc);
	CHECK_I64(reloc.addend, -2147483647L - 1);

	/* ELF64 little endian RELA, the layout the existing codec reads. */
	memset(&reloc, 0x55, sizeof(reloc));
	zc_elf_get_rel_form(&test_forms[2], rela64_le, 1, &reloc);
	CHECK_U64(reloc.offset, make_u64(0x18171615UL, 0x14131211UL));
	CHECK_U64(reloc.symbol, 0x0a0b0c0dUL);
	CHECK_U64(reloc.type, 0x01020304UL);
	CHECK_I64(reloc.addend, -2);
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_rel_form(&test_forms[2], bytes, 1, &reloc);
	CHECK_MEM(bytes, rela64_le, 24);
	CHECK_U64(bytes[24], 0xee);

	/* ELF64 little endian REL: 16 bytes. */
	zc_elf_get_rel_form(&test_forms[2], rela64_le, 0, &reloc);
	CHECK_U64(reloc.symbol, 0x0a0b0c0dUL);
	CHECK_I64(reloc.addend, 0);
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_rel_form(&test_forms[2], bytes, 0, &reloc);
	CHECK_MEM(bytes, rela64_le, 16);
	CHECK_U64(bytes[16], 0xee);

	/* ELF64 big endian RELA. */
	memset(&reloc, 0x55, sizeof(reloc));
	zc_elf_get_rel_form(&test_forms[3], rela64_be, 1, &reloc);
	CHECK_U64(reloc.offset, make_u64(0x11121314UL, 0x15161718UL));
	CHECK_U64(reloc.symbol, 0x0a0b0c0dUL);
	CHECK_U64(reloc.type, 0x01020304UL);
	CHECK_I64(reloc.addend, -2);
	memset(bytes, 0xee, sizeof(bytes));
	zc_elf_put_rel_form(&test_forms[3], bytes, 1, &reloc);
	CHECK_MEM(bytes, rela64_be, 24);
	CHECK_U64(bytes[24], 0xee);
}

/* Checks the dynamic entries of all four forms against entries written out by hand. */
static void
test_form_dyn(void)
{
	/* The tag -2 and the value 0x01020304 (ELF32) or 0x0102030405060708 (ELF64), in each byte order. */
	static const unsigned char dyn32_le[8] = { 0xfe, 0xff, 0xff, 0xff, 0x04, 0x03, 0x02, 0x01 };
	static const unsigned char dyn32_be[8] = { 0xff, 0xff, 0xff, 0xfe, 0x01, 0x02, 0x03, 0x04 };
	static const unsigned char dyn64_le[16] = {
		0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01
	};
	static const unsigned char dyn64_be[16] = {
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08
	};
	const unsigned char *images[4];
	uint64_t values[4];
	unsigned char bytes[24];
	unsigned index;

	/* The images and the values the forms must read, in test_forms order. */
	images[0] = dyn32_le;
	images[1] = dyn32_be;
	images[2] = dyn64_le;
	images[3] = dyn64_be;
	values[0] = 0x01020304UL;
	values[1] = 0x01020304UL;
	values[2] = make_u64(0x01020304UL, 0x05060708UL);
	values[3] = make_u64(0x01020304UL, 0x05060708UL);

	/* The tag is sign-extended and the value is not; the writer gives the image back. */
	for (index = 0; index < 4; index++) {
		CHECK_I64((int64_t)zc_elf_get_dyn_word(&test_forms[index], images[index], 0), -2);
		CHECK_U64(zc_elf_get_dyn_word(&test_forms[index], images[index], 1), values[index]);
		memset(bytes, 0xee, sizeof(bytes));
		zc_elf_put_dyn(&test_forms[index], bytes, -2, values[index]);
		CHECK_MEM(bytes, images[index], zc_elf_dyn_size(&test_forms[index]));
		CHECK_U64(bytes[zc_elf_dyn_size(&test_forms[index])], 0xee);
	}
}

/* Checks the width of the field a REL relocation patches and whether the addend there is signed, per [I386ABI]. */
static void
test_rel_field(void)
{
	/* The word relocations of the Intel386. */
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_32), 4);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_PC32), 4);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_GOT32), 4);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_GOT32X), 4);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_PLT32), 4);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_GOTOFF), 4);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_GOTPC), 4);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_TLS_LE_32), 4);

	/* The half-word and byte relocations. */
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_16), 2);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_PC16), 2);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_8), 1);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_PC8), 1);

	/* No field: NONE, COPY, the TLS markers and a number the table does not have. */
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_NONE), 0);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_COPY), 0);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_TLS_GD_PUSH), 0);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_TLS_GD_CALL), 0);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, ZC_R_386_TLS_DESC_CALL), 0);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_386, 200), 0);

	/* Other machines have no REL objects: type 1 is a word for the Intel386 and nothing elsewhere. */
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_X86_64, 1), 0);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_PPC, ZC_R_PPC_ADDR32), 0);
	CHECK_U64(zc_elf_rel_field_size(ZC_EM_68K, 1), 0);

	/* Signed addends: the relative types. */
	CHECK(zc_elf_rel_field_signed(ZC_EM_386, ZC_R_386_PC32) == 1);
	CHECK(zc_elf_rel_field_signed(ZC_EM_386, ZC_R_386_PLT32) == 1);
	CHECK(zc_elf_rel_field_signed(ZC_EM_386, ZC_R_386_GOTPC) == 1);
	CHECK(zc_elf_rel_field_signed(ZC_EM_386, ZC_R_386_PC16) == 1);
	CHECK(zc_elf_rel_field_signed(ZC_EM_386, ZC_R_386_PC8) == 1);

	/* Absolute types and the other machines are not. */
	CHECK(zc_elf_rel_field_signed(ZC_EM_386, ZC_R_386_32) == 0);
	CHECK(zc_elf_rel_field_signed(ZC_EM_386, ZC_R_386_16) == 0);
	CHECK(zc_elf_rel_field_signed(ZC_EM_386, ZC_R_386_8) == 0);
	CHECK(zc_elf_rel_field_signed(ZC_EM_386, ZC_R_386_NONE) == 0);
	CHECK(zc_elf_rel_field_signed(ZC_EM_PPC, ZC_R_PPC_ADDR32) == 0);
	CHECK(zc_elf_rel_field_signed(ZC_EM_X86_64, ZC_R_X86_64_PC32) == 0);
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

	/* The OS ABI byte is 0 for the object as it is, and names the GNU ABI once one section is retained. */
	CHECK_U64(out.data[ZC_EI_OSABI], 0);
	zc_obj_section_at(&obj, 1)->flags |= ZC_SHF_GNU_RETAIN;
	zc_buf_init(&again);
	status = zc_elf_write_rel(&obj, &again, &diag);
	CHECK(status == 0);
	CHECK_U64(again.data[ZC_EI_OSABI], ZC_ELFOSABI_GNU);
	zc_buf_free(&again);
	zc_obj_section_at(&obj, 1)->flags &= ~(uint64_t)ZC_SHF_GNU_RETAIN;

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

	/* A group without a signature symbol is one the writer cannot write. */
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
	reject_minimal(4, 1, 1, "does not match the CPU");
	reject_minimal(4, 3, 1, "unsupported ELF class");
	reject_minimal(5, 0, 1, "unsupported ELF byte order");
	reject_minimal(5, 3, 1, "unsupported ELF byte order");
	reject_minimal(5, 2, 1, "version");
	reject_minimal(6, 0, 1, "version");
	reject_minimal(20, 2, 4, "version");

	/* The type: an executable is not input to a link, and other types are not objects. */
	reject_minimal(16, ZC_ET_EXEC, 2, "executable");
	reject_minimal(16, 4, 2, "file type");

	/* The machine: one the tools do not know, and one that is not the expected target. */
	reject_minimal(18, 2, 2, "machine");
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

/* Appends count bytes of value to buf. */
static void
fill_data(struct zc_buf *buf, unsigned char value, unsigned count)
{
	unsigned index;

	/* One byte at a time: the tests' sections are a few bytes long. */
	for (index = 0; index < count; index++)
		zc_buf_putc(buf, value);
}

/* The size of the ELF32 images test_write_elf32 expects, computed by hand in the two expected-image functions. */
#define TEST_ELF32_SIZE	480

/* Writes value in size bytes, big endian when big is not 0; the tests' own writer for the files of every form. */
static void
t_putx(unsigned char *bytes, uint64_t value, unsigned size, int big)
{
	unsigned index;

	/* The least significant byte is first in a little-endian file and last in a big-endian one. */
	for (index = 0; index < size; index++) {
		if (big != 0)
			bytes[size - 1 - index] = (unsigned char)((value >> (8 * index)) & 0xff);
		else
			bytes[index] = (unsigned char)((value >> (8 * index)) & 0xff);
	}
}

/* Reads a value of size bytes, big endian when big is not 0; the tests' own reader for the files of every form. */
static uint64_t
t_getx(const unsigned char *bytes, unsigned size, int big)
{
	uint64_t value;
	unsigned index;

	/* Takes the bytes from the most significant one. */
	value = 0;
	for (index = 0; index < size; index++) {
		if (big != 0)
			value = (value << 8) | bytes[index];
		else
			value = (value << 8) | bytes[size - 1 - index];
	}

	/* Succeeded: the value. */
	return value;
}

/* Writes an ELF32 section header: name, type, flags, offset, size, link, info, alignment and entry size (addr is 0). */
static void
put_shdr32(unsigned char *header, int big, uint32_t name, uint32_t type, uint32_t flags, uint32_t offset, uint32_t size, uint32_t link, uint32_t info, uint32_t align, uint32_t entsize)
{
	/* The fields in the order of the Elf32_Shdr declaration, 4 bytes each. */
	t_putx(header + 0, name, 4, big);
	t_putx(header + 4, type, 4, big);
	t_putx(header + 8, flags, 4, big);
	t_putx(header + 16, offset, 4, big);
	t_putx(header + 20, size, 4, big);
	t_putx(header + 24, link, 4, big);
	t_putx(header + 28, info, 4, big);
	t_putx(header + 32, align, 4, big);
	t_putx(header + 36, entsize, 4, big);
}

/* Writes an ELF32 symbol: name, value, size, info, shndx (other is 0). */
static void
put_sym32(unsigned char *entry, int big, uint32_t name, uint32_t value, uint32_t size, unsigned info, unsigned shndx)
{
	/* The fields in the order of the Elf32_Sym declaration. */
	t_putx(entry + 0, name, 4, big);
	t_putx(entry + 4, value, 4, big);
	t_putx(entry + 8, size, 4, big);
	entry[12] = (unsigned char)info;
	t_putx(entry + 14, shndx, 2, big);
}

/* Writes the file header of the 480-byte images: ELF32, version 1, ET_REL, seven sections, header table at 200. */
static void
put_ehdr32(unsigned char *image, int big, unsigned machine, uint32_t flags)
{
	/* The identification: class 1, then the byte order, then version 1. */
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = 1;
	image[5] = (unsigned char)(big != 0 ? 2 : 1);
	image[6] = 1;

	/* The fields in the order of the Elf32_Ehdr declaration. */
	t_putx(image + 16, 1, 2, big);
	t_putx(image + 18, machine, 2, big);
	t_putx(image + 20, 1, 4, big);
	t_putx(image + 32, 200, 4, big);
	t_putx(image + 36, flags, 4, big);
	t_putx(image + 40, 52, 2, big);
	t_putx(image + 46, 40, 2, big);
	t_putx(image + 48, 7, 2, big);
	t_putx(image + 50, 6, 2, big);
}

/*
 * Writes the image the writer must make of make_i386_object, field by field:
 * header 52 bytes; .text (align 16) at 64, 8 bytes with the two addends
 * patched in; .rel.text (SHT_REL, align 4, 2 entries of 8) at 72; the empty
 * .note.GNU-stack at 88; .symtab (align 4, three 16-byte entries) at 88;
 * .strtab at 136; .shstrtab (59 bytes) at 141; the header table at 200,
 * seven 40-byte entries; 480 bytes in all.
 */
static void
i386_expected(unsigned char *image)
{
	static const char section_names[] = "\0.text\0.rel.text\0.note.GNU-stack\0.symtab\0.strtab\0.shstrtab";
	unsigned char *header;

	/* Starts from zeros, and fills in the file header: EM_386, no flags. */
	memset(image, 0, TEST_ELF32_SIZE);
	put_ehdr32(image, 0, 3, 0);

	/* .text: the 0x90 bytes with R_386_32's addend 0x10 at 0 and R_386_PC32's -4 at 4, little endian. */
	memset(image + 64, 0x90, 8);
	image[64] = 0x10;
	image[65] = 0;
	image[66] = 0;
	image[67] = 0;
	image[68] = 0xfc;
	image[69] = 0xff;
	image[70] = 0xff;
	image[71] = 0xff;

	/* .rel.text: offset 0 with r_info = symbol 2 << 8 | type 1, and offset 4 with symbol 2 and type 2. */
	t_putx(image + 72, 0, 4, 0);
	t_putx(image + 76, 0x201, 4, 0);
	t_putx(image + 80, 4, 4, 0);
	t_putx(image + 84, 0x202, 4, 0);

	/* .symtab: the null symbol, then f (global function in the first section, size 8) and g (undefined global). */
	put_sym32(image + 88 + 16, 0, 1, 0, 8, 0x12, 1);
	put_sym32(image + 88 + 32, 0, 3, 0, 0, 0x10, 0);

	/* .strtab and .shstrtab. */
	memcpy(image + 136, "\0f\0g", 5);
	memcpy(image + 141, section_names, sizeof(section_names));

	/* The headers: .text, .rel.text (INFO_LINK, link .symtab 4, info .text 1), the stack note, .symtab (link 5, first non-local 1), .strtab, .shstrtab. */
	header = image + 200;
	put_shdr32(header + 40 * 1, 0, 1, 1, 6, 64, 8, 0, 0, 16, 0);
	put_shdr32(header + 40 * 2, 0, 7, 9, 0x40, 72, 16, 4, 1, 4, 8);
	put_shdr32(header + 40 * 3, 0, 17, 1, 0, 88, 0, 0, 0, 1, 0);
	put_shdr32(header + 40 * 4, 0, 33, 2, 0, 88, 48, 5, 1, 4, 16);
	put_shdr32(header + 40 * 5, 0, 41, 3, 0, 136, 5, 0, 0, 1, 0);
	put_shdr32(header + 40 * 6, 0, 49, 3, 0, 141, 59, 0, 0, 1, 0);
}

/* Fills obj with the i386 object i386_expected is written from. */
static void
make_i386_object(struct zc_obj *obj)
{
	struct zc_obj_section *text;
	uint32_t section;
	uint32_t undefined;

	/* An 8-byte .text of 0x90, a global function and an undefined global, in that order. */
	zc_obj_init(obj, &zc_target_i386);
	section = zc_obj_add_section(obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	text = zc_obj_section_at(obj, section);
	fill_data(&text->data, 0x90, 8);
	text->size = 8;
	zc_obj_add_symbol(obj, "f", ZC_STB_GLOBAL, ZC_STT_FUNC, section, 0, 8);
	undefined = zc_obj_add_symbol(obj, "g", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);

	/* A 32-bit absolute relocation with addend 0x10 and a PC-relative one with addend -4. */
	zc_obj_add_reloc(obj, section, 0, ZC_R_386_32, undefined, 0x10);
	zc_obj_add_reloc(obj, section, 4, ZC_R_386_PC32, undefined, -4);
}

/*
 * Writes the image the writer must make of make_ppc32_object: the same
 * layout as i386_expected but big endian and RELA: .text (align 4) at 52,
 * .rela.text (align 4, 2 entries of 12) at 60, the empty stack note and
 * .symtab at 84, .strtab at 132, .shstrtab (60 bytes) at 137, the header
 * table at 200; 480 bytes in all.
 */
static void
ppc32_expected(unsigned char *image)
{
	static const char section_names[] = "\0.text\0.rela.text\0.note.GNU-stack\0.symtab\0.strtab\0.shstrtab";
	unsigned char *header;

	/* Starts from zeros, and fills in the file header: EM_PPC, flags 0x12345678 as the object sets them. */
	memset(image, 0, TEST_ELF32_SIZE);
	put_ehdr32(image, 1, 20, 0x12345678UL);

	/* .text is unchanged: a RELA target keeps addends in its entries. */
	memset(image + 52, 0x90, 8);

	/* .rela.text: offset 0, symbol 2 << 8 | type 10 (REL24), addend -4; offset 4, symbol 2 << 8 | type 1 (ADDR32), addend 0x10. */
	t_putx(image + 60, 0, 4, 1);
	t_putx(image + 64, 0x20a, 4, 1);
	t_putx(image + 68, 0xfffffffcUL, 4, 1);
	t_putx(image + 72, 4, 4, 1);
	t_putx(image + 76, 0x201, 4, 1);
	t_putx(image + 80, 0x10, 4, 1);

	/* .symtab, .strtab and .shstrtab as in the i386 image, at their places. */
	put_sym32(image + 84 + 16, 1, 1, 0, 8, 0x12, 1);
	put_sym32(image + 84 + 32, 1, 3, 0, 0, 0x10, 0);
	memcpy(image + 132, "\0f\0g", 5);
	memcpy(image + 137, section_names, sizeof(section_names));

	/* The headers: .rela.text is SHT_RELA (4) with entry size 12. */
	header = image + 200;
	put_shdr32(header + 40 * 1, 1, 1, 1, 6, 52, 8, 0, 0, 4, 0);
	put_shdr32(header + 40 * 2, 1, 7, 4, 0x40, 60, 24, 4, 1, 4, 12);
	put_shdr32(header + 40 * 3, 1, 18, 1, 0, 84, 0, 0, 0, 1, 0);
	put_shdr32(header + 40 * 4, 1, 34, 2, 0, 84, 48, 5, 1, 4, 16);
	put_shdr32(header + 40 * 5, 1, 42, 3, 0, 132, 5, 0, 0, 1, 0);
	put_shdr32(header + 40 * 6, 1, 50, 3, 0, 137, 60, 0, 0, 1, 0);
}

/* Fills obj with the ppc32 object ppc32_expected is written from. */
static void
make_ppc32_object(struct zc_obj *obj)
{
	struct zc_obj_section *text;
	uint32_t section;
	uint32_t undefined;

	/* An 8-byte .text of 0x90, a global function and an undefined global, and the flags the image carries. */
	zc_obj_init(obj, &zc_target_ppc32);
	obj->elf_flags = 0x12345678UL;
	section = zc_obj_add_section(obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 0);
	text = zc_obj_section_at(obj, section);
	fill_data(&text->data, 0x90, 8);
	text->size = 8;
	zc_obj_add_symbol(obj, "f", ZC_STB_GLOBAL, ZC_STT_FUNC, section, 0, 8);
	undefined = zc_obj_add_symbol(obj, "g", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);

	/* A 24-bit branch with addend -4 and a 32-bit absolute with addend 0x10. */
	zc_obj_add_reloc(obj, section, 0, ZC_R_PPC_REL24, undefined, -4);
	zc_obj_add_reloc(obj, section, 4, ZC_R_PPC_ADDR32, undefined, 0x10);
}

/* Checks the ELF32 writer byte for byte: little endian REL for i386, big endian RELA for ppc32. */
static void
test_write_elf32(void)
{
	unsigned char expected[TEST_ELF32_SIZE];
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_buf out;
	const struct zc_obj_section *text;
	struct zc_obj_section *plain;
	int status;

	/* The i386 object: the image is the hand-made one. */
	zc_diag_init(&diag, "test", stderr);
	make_i386_object(&obj);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	i386_expected(expected);
	CHECK_U64(out.length, TEST_ELF32_SIZE);
	if (out.length == TEST_ELF32_SIZE)
		CHECK_MEM(out.data, expected, TEST_ELF32_SIZE);

	/* The object's own contents are not changed: the addends went into a copy. */
	text = zc_obj_section_at(&obj, 1);
	CHECK_U64(text->data.length, 8);
	CHECK_MEM(text->data.data, "\x90\x90\x90\x90\x90\x90\x90\x90", 8);

	/* A second write gives the same bytes. */
	zc_buf_free(&out);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(out.length, TEST_ELF32_SIZE);
	if (out.length == TEST_ELF32_SIZE)
		CHECK_MEM(out.data, expected, TEST_ELF32_SIZE);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/*
	 * An object with a one-byte .text and no symbols or relocations: the header
	 * table of a 32-bit file is on a 4-byte boundary.  The layout: header 52; .text
	 * and the empty stack note at 52 and 53; .symtab (the null symbol, 16 bytes,
	 * align 4) at 56; .strtab (1 byte) at 72; .shstrtab (49 bytes) at 73; the table
	 * at 124, six 40-byte entries; 364 bytes in all.
	 */
	zc_obj_init(&obj, &zc_target_i386);
	zc_obj_add_section(&obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 0);
	plain = zc_obj_section_at(&obj, 1);
	fill_data(&plain->data, 0xc3, 1);
	plain->size = 1;
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(out.length, 364);
	if (out.length == 364) {
		CHECK_U64(t_getx(out.data + 32, 4, 0), 124);
		CHECK_U64(t_getx(out.data + 48, 2, 0), 6);
		CHECK_U64(t_getx(out.data + 124 + 40 * 3 + 16, 4, 0), 56);
		CHECK_U64(t_getx(out.data + 124 + 40 * 3 + 20, 4, 0), 16);
		CHECK_U64(t_getx(out.data + 124 + 40 * 4 + 16, 4, 0), 72);
		CHECK_U64(t_getx(out.data + 124 + 40 * 5 + 16, 4, 0), 73);
		CHECK_U64(t_getx(out.data + 124 + 40 * 5 + 20, 4, 0), 49);
	}
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/* The ppc32 object: big endian, RELA with 12-byte entries. */
	make_ppc32_object(&obj);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	ppc32_expected(expected);
	CHECK_U64(out.length, TEST_ELF32_SIZE);
	if (out.length == TEST_ELF32_SIZE)
		CHECK_MEM(out.data, expected, TEST_ELF32_SIZE);
	zc_buf_free(&out);
	zc_obj_free(&obj);
}

/* Checks an ELF64 big-endian object (ppc64): header, one RELA entry and one symbol, from the layout worked out by hand. */
static void
test_write_elf64_msb(void)
{
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_obj_section *text;
	struct zc_buf out;
	const unsigned char *image;
	uint32_t section;
	uint32_t undefined;
	int status;

	/*
	 * A 4-byte .text (align 4) and the undefined global g.  The layout: header 64;
	 * .text at 64; .rela.text (align 8, 24 bytes) at 72; the empty stack note and
	 * .symtab (two 24-byte entries) at 96; .strtab (3 bytes) at 144; .shstrtab (60
	 * bytes) at 147; the header table at 208, seven 64-byte entries; 656 in all.
	 */
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, &zc_target_ppc64);
	section = zc_obj_add_section(&obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 0);
	text = zc_obj_section_at(&obj, section);
	fill_data(&text->data, 0x60, 4);
	text->size = 4;
	undefined = zc_obj_add_symbol(&obj, "g", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 8, 8);
	zc_obj_add_reloc(&obj, section, 0, ZC_R_PPC64_REL24, undefined, -4);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	CHECK_U64(out.length, 656);
	if (out.length != 656) {
		zc_buf_free(&out);
		zc_obj_free(&obj);
		return;
	}
	image = out.data;

	/* The identification: ELF64, big endian; EM_PPC64; the flags of the target (ABI version 2); the table's place and size. */
	CHECK_MEM(image, "\x7f" "ELF\x02\x02\x01", 7);
	CHECK_U64(t_getx(image + 16, 2, 1), ZC_ET_REL);
	CHECK_U64(t_getx(image + 18, 2, 1), 21);
	CHECK_U64(t_getx(image + 20, 4, 1), 1);
	CHECK_U64(t_getx(image + 40, 8, 1), 208);
	CHECK_U64(t_getx(image + 48, 4, 1), 2);
	CHECK_U64(t_getx(image + 52, 2, 1), 64);
	CHECK_U64(t_getx(image + 58, 2, 1), 64);
	CHECK_U64(t_getx(image + 60, 2, 1), 7);
	CHECK_U64(t_getx(image + 62, 2, 1), 6);

	/* The one RELA entry: offset 0, r_info = symbol 1 << 32 | 10, addend -4, each 8 bytes big endian. */
	CHECK_U64(t_getx(image + 72, 8, 1), 0);
	CHECK_U64(t_getx(image + 80, 8, 1), ((uint64_t)1 << 32) | 10);
	CHECK_U64(t_getx(image + 88, 8, 1), UINT64_MAX - 3);

	/* The symbol g: name 1, info 0x10, undefined, value 8, size 8. */
	CHECK_U64(t_getx(image + 120, 4, 1), 1);
	CHECK_U64(image[124], 0x10);
	CHECK_U64(t_getx(image + 126, 2, 1), 0);
	CHECK_U64(t_getx(image + 128, 8, 1), 8);
	CHECK_U64(t_getx(image + 136, 8, 1), 8);

	/* The .rela.text header (index 2): type 4, entry size 24, align 8, link 4, info 1. */
	CHECK_U64(t_getx(image + 208 + 64 * 2 + 4, 4, 1), 4);
	CHECK_U64(t_getx(image + 208 + 64 * 2 + 24, 8, 1), 72);
	CHECK_U64(t_getx(image + 208 + 64 * 2 + 32, 8, 1), 24);
	CHECK_U64(t_getx(image + 208 + 64 * 2 + 40, 4, 1), 4);
	CHECK_U64(t_getx(image + 208 + 64 * 2 + 44, 4, 1), 1);
	CHECK_U64(t_getx(image + 208 + 64 * 2 + 48, 8, 1), 8);
	CHECK_U64(t_getx(image + 208 + 64 * 2 + 56, 8, 1), 24);
	zc_buf_free(&out);
	zc_obj_free(&obj);
}

/* Makes the object of a COMDAT group for target: .group (1), .text.a (2) with a relocation, .text.b (3), signed by the global sig in .text.a, then a local symbol. */
static void
make_group_object(struct zc_obj *obj, const struct zc_target *target)
{
	struct zc_obj_section *section;
	uint32_t group;
	uint32_t text_a;
	uint32_t text_b;
	uint32_t signature;

	/* The group section first, so that it is the first section; its signature is symbol 1. */
	zc_obj_init(obj, target);
	group = zc_obj_add_section(obj, ".group", ZC_SHT_GROUP, 0, 4, 4);
	text_a = zc_obj_add_section(obj, ".text.a", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 0);
	text_b = zc_obj_add_section(obj, ".text.b", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 0);
	signature = zc_obj_add_symbol(obj, "sig", ZC_STB_GLOBAL, ZC_STT_FUNC, text_a, 0, 4);
	zc_obj_section_at(obj, group)->info = signature;

	/* A local symbol after it: the writer puts locals first, so the signature is symbol 2 in the file. */
	zc_obj_add_symbol(obj, "loc", ZC_STB_LOCAL, ZC_STT_NOTYPE, text_b, 0, 0);

	/* Both members hold 4 bytes and belong to the group; .text.a has one relocation. */
	section = zc_obj_section_at(obj, text_a);
	fill_data(&section->data, 0x90, 4);
	section->size = 4;
	section->group = group;
	section = zc_obj_section_at(obj, text_b);
	fill_data(&section->data, 0x90, 4);
	section->size = 4;
	section->group = group;
	zc_obj_add_reloc(obj, text_a, 0, (target->rel_objects != 0) ? ZC_R_386_PC32 : ZC_R_PPC_ADDR32, signature, 0);
}

/*
 * Checks the group the writer makes for one target.  The sections are .group 1, .text.a 2,
 * .text.b 3, the relocation section of .text.a 4, the stack note 5, .symtab 6; the group's
 * words are the COMDAT flag 1 and the members 2, 3 and 4.
 */
static void
check_group_write(const struct zc_target *target)
{
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_obj read_back;
	struct zc_buf out;
	const struct zc_obj_section *section;
	const unsigned char *image;
	const unsigned char *header;
	size_t offset;
	unsigned shdr_size;
	int big;
	int status;

	/* Writes the object. */
	big = target->big_endian;
	shdr_size = 40;
	zc_diag_init(&diag, "test", stderr);
	make_group_object(&obj, target);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	image = out.data;
	CHECK_U64(t_getx(image + 48, 2, big), 9);
	header = image + t_getx(image + 32, 4, big);

	/* The group section: type GROUP, no flags, link .symtab (6), info the signature's number in the file (2: the local comes first), align 4, entry size 4, 16 bytes. */
	CHECK_U64(t_getx(header + shdr_size * 1 + 4, 4, big), ZC_SHT_GROUP);
	CHECK_U64(t_getx(header + shdr_size * 1 + 8, 4, big), 0);
	CHECK_U64(t_getx(header + shdr_size * 1 + 20, 4, big), 16);
	CHECK_U64(t_getx(header + shdr_size * 1 + 24, 4, big), 6);
	CHECK_U64(t_getx(header + shdr_size * 1 + 28, 4, big), 2);
	CHECK_U64(t_getx(header + shdr_size * 1 + 32, 4, big), 4);
	CHECK_U64(t_getx(header + shdr_size * 1 + 36, 4, big), 4);

	/* Its words: COMDAT, the two members, then the relocation section of the first. */
	offset = (size_t)t_getx(header + shdr_size * 1 + 16, 4, big);
	CHECK_U64(t_getx(image + offset, 4, big), ZC_GRP_COMDAT);
	CHECK_U64(t_getx(image + offset + 4, 4, big), 2);
	CHECK_U64(t_getx(image + offset + 8, 4, big), 3);
	CHECK_U64(t_getx(image + offset + 12, 4, big), 4);

	/* The members carry SHF_GROUP, and so does the relocation section; the group section does not. */
	CHECK_U64(t_getx(header + shdr_size * 2 + 8, 4, big), ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP);
	CHECK_U64(t_getx(header + shdr_size * 3 + 8, 4, big), ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP);
	CHECK_U64(t_getx(header + shdr_size * 4 + 8, 4, big), ZC_SHF_INFO_LINK | ZC_SHF_GROUP);
	CHECK_U64(t_getx(header + shdr_size * 5 + 8, 4, big), 0);

	/* The reader gives the same group back: members 2, 3 and the fourth section (the relocation one) point at the first section; the signature is symbol 2 (the local is first). */
	zc_obj_init(&read_back, NULL);
	status = zc_elf_read(image, out.length, "group.o", target, &read_back, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	CHECK_U64(zc_obj_section_at(&read_back, 1)->type, ZC_SHT_GROUP);
	CHECK_U64(zc_obj_section_at(&read_back, 1)->info, 2);
	CHECK_U64(zc_obj_section_at(&read_back, 1)->group, ZC_OBJ_NONE);
	section = zc_obj_section_at(&read_back, 2);
	CHECK_U64(section->group, 1);
	CHECK_U64(section->relocs.count, 1);
	CHECK_U64(zc_obj_section_at(&read_back, 3)->group, 1);
	CHECK_U64(zc_obj_section_at(&read_back, 4)->group, 1);
	CHECK_U64(zc_obj_section_at(&read_back, 5)->group, ZC_OBJ_NONE);
	CHECK_STR(zc_obj_symbol_at(&read_back, 1)->name, "loc");
	CHECK_STR(zc_obj_symbol_at(&read_back, 2)->name, "sig");
	zc_obj_free(&read_back);
	zc_buf_free(&out);
	zc_obj_free(&obj);
}

/* Checks the COMDAT group on a little-endian REL target and a big-endian RELA one. */
static void
test_write_group(void)
{
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_buf out;
	FILE *stream;
	int status;

	/* The group is written for i386 (ELF32, REL) and ppc32 (ELF32, MSB, RELA). */
	check_group_write(&zc_target_i386);
	check_group_write(&zc_target_ppc32);

	/* The refusals go to a scratch file nobody reads. */
	stream = tmpfile();
	CHECK(stream != NULL);

	/* A section whose group is not a group section is refused. */
	zc_diag_init(&diag, "test", stream);
	make_group_object(&obj, &zc_target_i386);
	zc_obj_section_at(&obj, 3)->group = 2;
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/* A group whose signature is a symbol the object does not have (the symbols are 0 to 2) is refused. */
	zc_diag_init(&diag, "test", stream);
	make_group_object(&obj, &zc_target_i386);
	zc_obj_section_at(&obj, 1)->info = 3;
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/* A group in a group is refused, and so is a group that does not exist. */
	zc_diag_init(&diag, "test", stream);
	make_group_object(&obj, &zc_target_i386);
	zc_obj_section_at(&obj, 1)->group = 1;
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	zc_obj_free(&obj);
	zc_diag_init(&diag, "test", stream);
	make_group_object(&obj, &zc_target_i386);
	zc_obj_section_at(&obj, 2)->group = 9;
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	zc_obj_free(&obj);
	fclose(stream);
}

/* Writes an object of target with one 8-byte .text and one relocation of type at offset with addend; returns the writer's status. */
static int
write_one_reloc(const struct zc_target *target, uint32_t type, uint64_t offset, int64_t addend)
{
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_obj_section *text;
	struct zc_buf out;
	FILE *stream;
	uint32_t section;
	uint32_t undefined;
	int status;

	/* The refusal goes to a scratch file nobody reads. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	zc_obj_init(&obj, target);
	section = zc_obj_add_section(&obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 4, 0);
	text = zc_obj_section_at(&obj, section);
	fill_data(&text->data, 0, 8);
	text->size = 8;
	undefined = zc_obj_add_symbol(&obj, "g", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(&obj, section, offset, type, undefined, addend);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	if (status != 0)
		CHECK_U64(diag.error_count, 1);
	else
		CHECK_U64(diag.error_count, 0);
	zc_buf_free(&out);
	zc_obj_free(&obj);
	fclose(stream);

	/* Succeeded: the status. */
	return status;
}

/* Checks what the writer refuses of a 32-bit file: addends that do not fit, fields outside the contents, values over 32 bits. */
static void
test_write_elf32_errors(void)
{
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_obj_section *section;
	struct zc_buf out;
	FILE *stream;
	uint32_t index;
	int status;

	/* A REL type with no field takes only the addend 0: R_386_NONE. */
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_NONE, 0, 0) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_NONE, 0, 1) == -1);
	CHECK(write_one_reloc(&zc_target_i386, 200, 0, 0) == 0);
	CHECK(write_one_reloc(&zc_target_i386, 200, 0, 1) == -1);

	/* A PC-relative 4-byte field is signed: the largest is 0x7fffffff and the smallest -0x80000000. */
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC32, 0, 0x7fffffffL) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC32, 0, 0x80000000UL) == -1);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC32, 0, -0x7fffffffL - 1) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC32, 0, -0x7fffffffL - 2) == -1);

	/* An absolute 4-byte field takes up to 0xffffffff as well. */
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_32, 0, 0xffffffffUL) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_32, 0, (int64_t)make_u64(1, 0)) == -1);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_32, 0, -0x7fffffffL - 1) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_32, 0, -0x7fffffffL - 2) == -1);

	/* The 2- and 1-byte fields: 16 and 8 take up to 0xffff and 0xff, the PC-relative ones the signed ranges. */
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_16, 0, 0xffff) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_16, 0, 0x10000L) == -1);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC16, 0, 32767) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC16, 0, 32768L) == -1);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_8, 0, 255) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_8, 0, 256) == -1);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC8, 0, -128) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC8, 0, -129) == -1);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC8, 0, 127) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_PC8, 0, 128) == -1);

	/* The field must lie inside the 8 bytes of contents: a 4-byte field at 4 does, at 5 it does not. */
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_32, 4, 0) == 0);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_32, 5, 0) == -1);
	CHECK(write_one_reloc(&zc_target_i386, ZC_R_386_8, 7, 0) == 0);

	/* A RELA entry of a 32-bit file holds a signed 32-bit addend and an 8-bit type. */
	CHECK(write_one_reloc(&zc_target_ppc32, ZC_R_PPC_ADDR32, 0, 0x7fffffffL) == 0);
	CHECK(write_one_reloc(&zc_target_ppc32, ZC_R_PPC_ADDR32, 0, 0x80000000UL) == -1);
	CHECK(write_one_reloc(&zc_target_ppc32, ZC_R_PPC_ADDR32, 0, -0x7fffffffL - 1) == 0);
	CHECK(write_one_reloc(&zc_target_ppc32, ZC_R_PPC_ADDR32, 0, -0x7fffffffL - 2) == -1);
	CHECK(write_one_reloc(&zc_target_ppc32, 255, 0, 0) == 0);
	CHECK(write_one_reloc(&zc_target_ppc32, 256, 0, 0) == -1);

	/* The same addend in a 64-bit file is not refused. */
	CHECK(write_one_reloc(&zc_target_ppc64, ZC_R_PPC64_ADDR64, 0, (int64_t)make_u64(1, 0)) == 0);

	/* A section or a symbol that does not fit 32 bits is refused. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test", stream);
	zc_obj_init(&obj, &zc_target_i386);
	index = zc_obj_add_section(&obj, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 0);
	section = zc_obj_section_at(&obj, index);
	section->size = 0xffffffffUL;
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	zc_buf_free(&out);
	section->size = make_u64(1, 0);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 1);
	zc_buf_free(&out);
	section->size = 16;
	zc_obj_add_symbol(&obj, "big", ZC_STB_GLOBAL, ZC_STT_OBJECT, index, make_u64(1, 0), 4);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 2);
	zc_buf_free(&out);
	zc_obj_symbol_at(&obj, 1)->value = 0;
	zc_obj_symbol_at(&obj, 1)->size = make_u64(1, 0);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == -1);
	CHECK_U64(diag.error_count, 3);
	zc_buf_free(&out);
	zc_obj_free(&obj);
	fclose(stream);

	/* A 64-bit file holds the same values. */
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, &zc_target_x86_64);
	index = zc_obj_add_section(&obj, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 0);
	zc_obj_section_at(&obj, index)->size = make_u64(1, 0);
	zc_obj_add_symbol(&obj, "big", ZC_STB_GLOBAL, ZC_STT_OBJECT, index, make_u64(1, 0), make_u64(2, 0));
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);
	zc_buf_free(&out);
	zc_obj_free(&obj);
}

/* Reads image with diagnostics to a scratch file and returns the status and the error count in *errors. */
static int
read_status(const unsigned char *image, size_t size, const struct zc_target *expected, unsigned long *errors)
{
	FILE *stream;
	int status;

	/* The messages are not wanted here. */
	stream = tmpfile();
	CHECK(stream != NULL);
	status = read_with(image, size, expected, stream, errors);
	fclose(stream);

	/* Succeeded: the status. */
	return status;
}

/* Checks the reader on the hand-made ELF32 images: the objects, the addends it takes from the contents, and what it refuses. */
static void
test_read_elf32(void)
{
	unsigned char image[TEST_ELF32_SIZE];
	struct zc_diag diag;
	struct zc_obj obj;
	const struct zc_obj_section *text;
	const struct zc_obj_symbol *symbol;
	const struct zc_obj_reloc *reloc;
	unsigned long errors;
	int status;

	/* The i386 image: .text of 0x10 and -4 patched in; the reader takes the addends from the contents. */
	i386_expected(image);
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(image, TEST_ELF32_SIZE, "i386.o", &zc_target_i386, &obj, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	CHECK(obj.target == &zc_target_i386);
	CHECK_U64(obj.sections.count, 7);
	CHECK_U64(obj.symbols.count, 3);
	text = zc_obj_section_at(&obj, 1);
	CHECK_STR(text->name, ".text");
	CHECK_U64(text->size, 8);
	CHECK_U64(text->relocs.count, 2);
	reloc = zc_vec_at(&text->relocs, 0);
	CHECK_U64(reloc->offset, 0);
	CHECK_U64(reloc->type, ZC_R_386_32);
	CHECK_U64(reloc->symbol, 2);
	CHECK_I64(reloc->addend, 0x10);
	reloc = zc_vec_at(&text->relocs, 1);
	CHECK_U64(reloc->offset, 4);
	CHECK_U64(reloc->type, ZC_R_386_PC32);
	CHECK_I64(reloc->addend, -4);
	symbol = zc_obj_symbol_at(&obj, 1);
	CHECK_STR(symbol->name, "f");
	CHECK_U64(symbol->size, 8);
	CHECK_U64(symbol->type, ZC_STT_FUNC);
	zc_obj_free(&obj);

	/* The ppc32 image, big endian with RELA entries: the addends are in the entries. */
	ppc32_expected(image);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(image, TEST_ELF32_SIZE, "ppc32.o", &zc_target_ppc32, &obj, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	CHECK(obj.target == &zc_target_ppc32);
	CHECK_U64(obj.elf_flags, 0x12345678UL);
	text = zc_obj_section_at(&obj, 1);
	CHECK_U64(text->relocs.count, 2);
	reloc = zc_vec_at(&text->relocs, 0);
	CHECK_U64(reloc->type, ZC_R_PPC_REL24);
	CHECK_U64(reloc->symbol, 2);
	CHECK_I64(reloc->addend, -4);
	reloc = zc_vec_at(&text->relocs, 1);
	CHECK_U64(reloc->offset, 4);
	CHECK_U64(reloc->type, ZC_R_PPC_ADDR32);
	CHECK_I64(reloc->addend, 0x10);
	symbol = zc_obj_symbol_at(&obj, 2);
	CHECK_STR(symbol->name, "g");
	CHECK_U64(symbol->section, ZC_OBJ_UNDEF);
	zc_obj_free(&obj);

	/* A file for another CPU than the one asked for, and one whose form is not its CPU's. */
	i386_expected(image);
	expect_reject(image, TEST_ELF32_SIZE, &zc_target_ppc32, "different CPU");
	image[4] = 2;
	expect_reject(image, TEST_ELF32_SIZE, &zc_target_i386, "does not match the CPU");
	i386_expected(image);
	t_put(image + 18, 62, 2);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "does not match the CPU");
	i386_expected(image);
	t_put(image + 18, 20, 2);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "does not match the CPU");
	i386_expected(image);
	image[5] = 3;
	expect_reject(image, TEST_ELF32_SIZE, NULL, "byte order");

	/* A file too short for its header: the identification is 16 bytes, an ELF32 header 52. */
	i386_expected(image);
	expect_reject(image, 15, NULL, "too short");
	expect_reject(image, 51, NULL, "too short");
	image[1] = 'X';
	expect_reject(image, 12, NULL, "too short");
	expect_reject(image, 16, NULL, "not an ELF file");

	/* The section header size must be 40. */
	i386_expected(image);
	t_put(image + 46, 64, 2);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "header size");

	/* The relocation form must be the CPU's: a RELA section in an i386 file, a REL one in a ppc32 file. */
	i386_expected(image);
	t_put(image + 200 + 40 * 2 + 4, ZC_SHT_RELA, 4);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "RELA relocations");
	ppc32_expected(image);
	t_putx(image + 200 + 40 * 2 + 4, ZC_SHT_REL, 4, 1);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "REL relocations");

	/* The entry size of the relocation section, the symbol table and a symbol's section. */
	i386_expected(image);
	t_put(image + 200 + 40 * 2 + 36, 12, 4);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "malformed");
	i386_expected(image);
	t_put(image + 200 + 40 * 4 + 36, 24, 4);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "malformed");
	i386_expected(image);
	t_put(image + 88 + 16 + 14, 9, 2);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "does not exist");

	/* A REL entry whose place is outside its section: offset 5 + 4 bytes > 8, and an offset far out. */
	i386_expected(image);
	t_put(image + 72, 5, 4);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "outside its section");
	i386_expected(image);
	t_put(image + 72, 0xfffffffeUL, 4);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "outside its section");

	/* A REL entry of a type that has no field is refused, except R_386_NONE, whose addend is 0. */
	i386_expected(image);
	image[76] = 0x30;
	expect_reject(image, TEST_ELF32_SIZE, NULL, "no field");
	i386_expected(image);
	image[76] = 0;
	status = read_status(image, TEST_ELF32_SIZE, NULL, &errors);
	CHECK(status == 0);
	CHECK_U64(errors, 0);

	/* A relocation section that applies to a relocation section has no contents to patch. */
	i386_expected(image);
	t_put(image + 200 + 40 * 2 + 28, 2, 4);
	expect_reject(image, TEST_ELF32_SIZE, NULL, "without contents");

	/* A relocation naming a symbol past the table. */
	i386_expected(image);
	image[77] = 9;
	expect_reject(image, TEST_ELF32_SIZE, NULL, "does not exist");
}

/* Writes an object, reads it back and checks the addends of every width (i386, REL). */
static void
test_roundtrip_rel(void)
{
	static const struct {
		uint32_t type;
		uint64_t offset;
		int64_t written;
		int64_t read;
		unsigned width;
	} cases[7] = {
		{ ZC_R_386_32, 0, 0xfffffffcL, -4, 4 },
		{ ZC_R_386_PC32, 4, -4, -4, 4 },
		{ ZC_R_386_16, 8, 0xfffe, 0xfffe, 2 },
		{ ZC_R_386_PC16, 10, -2, -2, 2 },
		{ ZC_R_386_8, 12, 0xfe, 0xfe, 1 },
		{ ZC_R_386_PC8, 13, -3, -3, 1 },
		{ ZC_R_386_NONE, 14, 0, 0, 0 }
	};
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_obj read_back;
	struct zc_obj_section *text;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	struct zc_buf out;
	uint32_t undefined;
	unsigned index;
	int status;

	/* A 16-byte .text at file offset 64 and an undefined symbol, with one relocation of each width. */
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, &zc_target_i386);
	zc_obj_add_section(&obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 16, 0);
	text = zc_obj_section_at(&obj, 1);
	fill_data(&text->data, 0, 16);
	text->size = 16;
	undefined = zc_obj_add_symbol(&obj, "g", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	for (index = 0; index < 7; index++)
		zc_obj_add_reloc(&obj, 1, cases[index].offset, cases[index].type, undefined, cases[index].written);
	zc_buf_init(&out);
	status = zc_elf_write_rel(&obj, &out, &diag);
	CHECK(status == 0);

	/* The bytes in the file are the addends, little endian: fc ff ff ff, fc ff ff ff, fe ff, fe ff, fe, fd. */
	CHECK_MEM(out.data + 64, "\xfc\xff\xff\xff\xfc\xff\xff\xff\xfe\xff\xfe\xff\xfe\xfd\x00\x00", 16);

	/* The reader takes them back: sign-extended for the 4-byte fields and the PC-relative narrow ones, not for the others. */
	zc_obj_init(&read_back, NULL);
	status = zc_elf_read(out.data, out.length, "rel.o", &zc_target_i386, &read_back, &diag);
	CHECK(status == 0);
	CHECK_U64(diag.error_count, 0);
	section = zc_obj_section_at(&read_back, 2);
	CHECK_U64(section->type, ZC_SHT_REL);
	CHECK_U64(section->size, 56);
	CHECK_U64(section->data.length, 0);
	section = zc_obj_section_at(&read_back, 1);
	CHECK_U64(section->relocs.count, 7);
	for (index = 0; index < 7; index++) {
		reloc = zc_vec_at(&section->relocs, index);
		CHECK_U64(reloc->offset, cases[index].offset);
		CHECK_U64(reloc->type, cases[index].type);
		CHECK_U64(reloc->symbol, 1);
		CHECK_I64(reloc->addend, cases[index].read);
	}
	zc_obj_free(&read_back);
	zc_buf_free(&out);
	zc_obj_free(&obj);
}

/*
 * Builds a 32-bit shared object image for a CPU of the byte order: three
 * dynamic symbols and the soname "libc.so" as the 64-bit one has: .dynsym
 * (4 entries of 16) at 52, .dynstr (28 bytes) at 116, .dynamic (3 entries of
 * 8) at 144, .shstrtab (36 bytes) at 168, the header table at 204, five
 * 40-byte entries; 404 bytes in all.
 */
static size_t
make_shared_image32(unsigned char *image, int big, unsigned machine)
{
	static const unsigned char dynstr[28] = {
		0,
		'l', 'i', 'b', 'c', '.', 's', 'o', 0,
		'p', 'u', 't', 's', 0,
		's', 't', 'd', 'o', 'u', 't', 0,
		'a', 'b', 'o', 'r', 't', 0
	};
	static const char section_names[] = "\0.dynsym\0.dynstr\0.dynamic\0.shstrtab";
	unsigned char *header;

	/* The file header, then ET_DYN and the five sections of this image. */
	memset(image, 0, 404);
	put_ehdr32(image, big, machine, 0);
	t_putx(image + 16, ZC_ET_DYN, 2, big);
	t_putx(image + 32, 204, 4, big);
	t_putx(image + 48, 5, 2, big);
	t_putx(image + 50, 4, 2, big);

	/* The dynamic symbols: puts (function, defined), stdout (object, defined) and abort (undefined). */
	put_sym32(image + 52 + 16, big, 9, 0x1000, 8, 0x12, 1);
	put_sym32(image + 52 + 32, big, 14, 0x2000, 8, 0x11, 1);
	put_sym32(image + 52 + 48, big, 21, 0, 0, 0x10, 0);
	memcpy(image + 116, dynstr, 28);

	/* The dynamic entries: DT_NEEDED (to be skipped), DT_SONAME at offset 1 of .dynstr, and the end mark. */
	t_putx(image + 144, 1, 4, big);
	t_putx(image + 148, 9, 4, big);
	t_putx(image + 152, 14, 4, big);
	t_putx(image + 156, 1, 4, big);
	memcpy(image + 168, section_names, sizeof(section_names));

	/* The headers: .dynsym (DYNSYM, link .dynstr 2, info 1), .dynstr, .dynamic (link 2), .shstrtab. */
	header = image + 204;
	put_shdr32(header + 40 * 1, big, 1, ZC_SHT_DYNSYM, ZC_SHF_ALLOC, 52, 64, 2, 1, 4, 16);
	put_shdr32(header + 40 * 2, big, 9, ZC_SHT_STRTAB, ZC_SHF_ALLOC, 116, 28, 0, 0, 1, 0);
	put_shdr32(header + 40 * 3, big, 17, ZC_SHT_DYNAMIC, ZC_SHF_ALLOC | ZC_SHF_WRITE, 144, 24, 2, 0, 4, 8);
	put_shdr32(header + 40 * 4, big, 26, ZC_SHT_STRTAB, 0, 168, 36, 0, 0, 1, 0);

	/* Succeeded: the size of the image. */
	return 404;
}

/* Checks the dynamic symbols and soname of 32-bit shared objects of both byte orders. */
static void
test_read_shared32(void)
{
	unsigned char image[TEST_IMAGE_MAX];
	struct zc_diag diag;
	struct zc_obj obj;
	const struct zc_obj_symbol *symbol;
	int big;
	int status;

	/* i386 (little endian) and ppc32 (big endian) read alike. */
	for (big = 0; big < 2; big++) {
		make_shared_image32(image, big, big != 0 ? 20 : 3);
		zc_diag_init(&diag, "test", stderr);
		zc_obj_init(&obj, NULL);
		status = zc_elf_read(image, 404, "libc.so", big != 0 ? &zc_target_ppc32 : &zc_target_i386, &obj, &diag);
		CHECK(status == 0);
		CHECK_U64(diag.error_count, 0);
		CHECK_U64(obj.elf_type, ZC_ET_DYN);
		CHECK_STR(obj.soname, "libc.so");
		CHECK_U64(obj.symbols.count, 4);
		symbol = zc_obj_symbol_at(&obj, 1);
		CHECK_STR(symbol->name, "puts");
		CHECK_U64(symbol->type, ZC_STT_FUNC);
		CHECK_U64(symbol->value, 0x1000);
		CHECK_U64(symbol->size, 8);
		symbol = zc_obj_symbol_at(&obj, 2);
		CHECK_STR(symbol->name, "stdout");
		CHECK_U64(symbol->type, ZC_STT_OBJECT);
		CHECK_U64(symbol->value, 0x2000);
		symbol = zc_obj_symbol_at(&obj, 3);
		CHECK_STR(symbol->name, "abort");
		CHECK_U64(symbol->section, ZC_OBJ_UNDEF);
		zc_obj_free(&obj);
	}

	/* A symbol entry size of 24 (the 64-bit one) and a dynamic entry size of 16 are refused. */
	make_shared_image32(image, 0, 3);
	t_put(image + 204 + 40 * 1 + 36, 24, 4);
	expect_reject(image, 404, NULL, "malformed");
	make_shared_image32(image, 0, 3);
	t_put(image + 204 + 40 * 3 + 36, 16, 4);
	expect_reject(image, 404, NULL, "malformed");

	/* A soname outside the string table is refused. */
	make_shared_image32(image, 1, 20);
	t_putx(image + 156, 1000, 4, 1);
	expect_reject(image, 404, NULL, "outside the string table");
}

/*
 * Builds a shared object image with a table of version numbers, of either class and byte order, and returns its size.
 * .dynsym holds the null symbol, `a' (defined, number 2) and the undefined `b' to `g' (numbers 2, 1, 0, 0x8002, 0x8001
 * and 3); then come .dynstr, .gnu.version (2 bytes a symbol), .shstrtab and the header table.  *version_header is where
 * the header of .gnu.version starts.
 */
static size_t
make_version_image(unsigned char *image, int wide, int big, unsigned machine, size_t *version_header)
{
	static const unsigned char dynstr[15] = { 0, 'a', 0, 'b', 0, 'c', 0, 'd', 0, 'e', 0, 'f', 0, 'g', 0 };
	static const unsigned numbers[8] = { 0, 2, 2, 1, 0, 0x8002, 0x8001, 3 };
	static const char section_names[] = "\0.dynsym\0.dynstr\0.gnu.version\0.shstrtab";
	static const uint32_t types[5] = { ZC_SHT_NULL, ZC_SHT_DYNSYM, ZC_SHT_STRTAB, ZC_SHT_GNU_VERSYM, ZC_SHT_STRTAB };
	static const uint32_t names[5] = { 0, 1, 9, 17, 30 };
	static const uint32_t links[5] = { 0, 2, 0, 1, 0 };
	uint64_t offsets[5];
	uint64_t sizes[5];
	uint64_t entry_sizes[5];
	unsigned char *entry;
	unsigned char *header;
	size_t symbol_size;
	size_t header_size;
	size_t table;
	unsigned index;
	unsigned shndx;

	/* The layout: the contents one after another from 64, then the header table on an 8-byte boundary. */
	symbol_size = wide != 0 ? 24U : 16U;
	header_size = wide != 0 ? 64U : 40U;
	offsets[0] = 0;
	sizes[0] = 0;
	offsets[1] = 64;
	sizes[1] = 8U * symbol_size;
	offsets[2] = offsets[1] + sizes[1];
	sizes[2] = sizeof(dynstr);
	offsets[3] = (offsets[2] + sizes[2] + 1U) & ~(uint64_t)1U;
	sizes[3] = 16;
	offsets[4] = offsets[3] + sizes[3];
	sizes[4] = sizeof(section_names);
	table = (size_t)((offsets[4] + sizes[4] + 7U) & ~(uint64_t)7U);
	memset(entry_sizes, 0, sizeof(entry_sizes));
	entry_sizes[1] = symbol_size;
	entry_sizes[3] = 2;

	/* The identification, the type, the machine, the version and where the section header table is. */
	memset(image, 0, TEST_IMAGE_MAX);
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = (unsigned char)(wide != 0 ? 2 : 1);
	image[5] = (unsigned char)(big != 0 ? 2 : 1);
	image[6] = 1;
	t_putx(image + 16, ZC_ET_DYN, 2, big);
	t_putx(image + 18, machine, 2, big);
	t_putx(image + 20, 1, 4, big);
	if (wide != 0) {
		t_putx(image + 40, table, 8, big);
		t_putx(image + 58, 64, 2, big);
		t_putx(image + 60, 5, 2, big);
		t_putx(image + 62, 4, 2, big);
	} else {
		t_putx(image + 32, table, 4, big);
		t_putx(image + 46, 40, 2, big);
		t_putx(image + 48, 5, 2, big);
		t_putx(image + 50, 4, 2, big);
	}

	/* The dynamic symbols, `a' in the absolute section and the others undefined, and their version numbers. */
	memcpy(image + offsets[2], dynstr, sizeof(dynstr));
	for (index = 1; index < 8; index++) {
		entry = image + offsets[1] + index * symbol_size;
		shndx = index == 1 ? ZC_SHN_ABS : ZC_SHN_UNDEF;
		if (wide != 0) {
			t_putx(entry + 0, 2U * index - 1U, 4, big);
			entry[4] = 0x10;
			t_putx(entry + 6, shndx, 2, big);
		} else {
			put_sym32(entry, big, 2U * index - 1U, 0, 0, 0x10, shndx);
		}
	}
	for (index = 0; index < 8; index++)
		t_putx(image + offsets[3] + 2U * index, numbers[index], 2, big);
	memcpy(image + offsets[4], section_names, sizeof(section_names));

	/* The section headers: .dynsym (link .dynstr), .dynstr, .gnu.version (link .dynsym) and .shstrtab. */
	for (index = 1; index < 5; index++) {
		header = image + table + index * header_size;
		if (wide != 0) {
			t_putx(header + 0, names[index], 4, big);
			t_putx(header + 4, types[index], 4, big);
			t_putx(header + 24, offsets[index], 8, big);
			t_putx(header + 32, sizes[index], 8, big);
			t_putx(header + 40, links[index], 4, big);
			t_putx(header + 56, entry_sizes[index], 8, big);
		} else {
			put_shdr32(header, big, names[index], types[index], 0, (uint32_t)offsets[index], (uint32_t)sizes[index], links[index], 0, 1, (uint32_t)entry_sizes[index]);
		}
	}

	/* Succeeded: the size of the image. */
	*version_header = table + 3U * header_size;
	return table + 5U * header_size;
}

/* Returns how many symbols of the image of version numbers are marked as asking for one, or -1 when it cannot be read. */
static int
count_versioned(const unsigned char *image, size_t size, const struct zc_target *target)
{
	struct zc_diag diag;
	struct zc_obj obj;
	const struct zc_obj_symbol *symbol;
	uint32_t index;
	int marked;
	int status;

	/* Reads the image. */
	zc_diag_init(&diag, "test", stderr);
	zc_obj_init(&obj, NULL);
	status = zc_elf_read(image, size, "libv.so", target, &obj, &diag);
	CHECK(status == 0);
	marked = -1;
	if (status == 0) {
		/* Counts the marks of the eight symbols. */
		CHECK_U64(obj.symbols.count, 8);
		marked = 0;
		for (index = 0; index < (uint32_t)obj.symbols.count; index++) {
			symbol = zc_obj_symbol_at(&obj, index);
			marked += symbol->versioned;
		}
	}
	zc_obj_free(&obj);

	/* Succeeded: the count. */
	return marked;
}

/*
 * Checks that an undefined name of a shared object that asks for a version is marked, in either class and byte order,
 * and that a table of version numbers that cannot be used marks nothing.
 */
static void
test_read_versions(void)
{
	static const struct {
		const struct zc_target *target;
		int wide;
		int big;
		unsigned machine;
	} forms[] = {
		{ &zc_target_x86_64, 1, 0, ZC_EM_X86_64 },
		{ &zc_target_i386, 0, 0, ZC_EM_386 },
		{ &zc_target_ppc64, 1, 1, ZC_EM_PPC64 },
		{ &zc_target_ppc32, 0, 1, ZC_EM_PPC },
		{ &zc_target_m68k, 0, 1, ZC_EM_68K }
	};
	/* The null symbol, the defined `a', then `b' to `g': only the numbers past global mark an undefined name. */
	static const int expected[8] = { 0, 0, 1, 0, 0, 1, 0, 1 };
	unsigned char image[TEST_IMAGE_MAX];
	struct zc_diag diag;
	struct zc_obj obj;
	const struct zc_obj_symbol *symbol;
	size_t version_header;
	size_t size;
	unsigned form;
	unsigned index;
	unsigned size_at;
	unsigned offset_at;
	unsigned link_at;
	unsigned width;
	int marked;
	int status;

	for (form = 0; form < sizeof(forms) / sizeof(forms[0]); form++) {
		/* A whole table marks b, e and g. */
		size = make_version_image(image, forms[form].wide, forms[form].big, forms[form].machine, &version_header);
		zc_diag_init(&diag, "test", stderr);
		zc_obj_init(&obj, NULL);
		status = zc_elf_read(image, size, "libv.so", forms[form].target, &obj, &diag);
		CHECK(status == 0);
		CHECK_U64(diag.error_count, 0);
		CHECK_U64(obj.symbols.count, 8);
		for (index = 0; status == 0 && index < 8; index++) {
			symbol = zc_obj_symbol_at(&obj, index);
			CHECK_I64(symbol->versioned, expected[index]);
		}
		zc_obj_free(&obj);

		/* Where the fields of the header of .gnu.version are, and how wide the offset and the size are. */
		offset_at = forms[form].wide != 0 ? 24U : 16U;
		size_at = forms[form].wide != 0 ? 32U : 20U;
		link_at = forms[form].wide != 0 ? 40U : 24U;
		width = forms[form].wide != 0 ? 8U : 4U;

		/* A table one entry short, or a byte short, marks nothing, and nothing past it is read. */
		t_putx(image + version_header + size_at, 14, width, forms[form].big);
		marked = count_versioned(image, size, forms[form].target);
		CHECK_I64(marked, 0);
		t_putx(image + version_header + size_at, 15, width, forms[form].big);
		marked = count_versioned(image, size, forms[form].target);
		CHECK_I64(marked, 0);

		/* A table of another section, or of no section, is not this symbol table's. */
		size = make_version_image(image, forms[form].wide, forms[form].big, forms[form].machine, &version_header);
		t_putx(image + version_header + link_at, 2, 4, forms[form].big);
		marked = count_versioned(image, size, forms[form].target);
		CHECK_I64(marked, 0);
		t_putx(image + version_header + link_at, 999, 4, forms[form].big);
		marked = count_versioned(image, size, forms[form].target);
		CHECK_I64(marked, 0);

		/* A section of another type is not a table of version numbers. */
		size = make_version_image(image, forms[form].wide, forms[form].big, forms[form].machine, &version_header);
		t_putx(image + version_header + 4, ZC_SHT_PROGBITS, 4, forms[form].big);
		marked = count_versioned(image, size, forms[form].target);
		CHECK_I64(marked, 0);

		/* A table outside the file is refused, as any section is. */
		size = make_version_image(image, forms[form].wide, forms[form].big, forms[form].machine, &version_header);
		t_putx(image + version_header + offset_at, 100000, width, forms[form].big);
		expect_reject(image, size, forms[form].target, "outside the file");
	}
}

/* Makes a ppc32 image with a group, for the fuzz test. */
static size_t
make_group_image_ppc32(unsigned char *image)
{
	struct zc_diag diag;
	struct zc_obj obj;
	struct zc_buf out;
	size_t size;

	/* The writer's image of the group object, copied out. */
	zc_diag_init(&diag, "test", stderr);
	make_group_object(&obj, &zc_target_ppc32);
	zc_buf_init(&out);
	CHECK(zc_elf_write_rel(&obj, &out, &diag) == 0);
	CHECK(out.length <= TEST_IMAGE_MAX);
	size = out.length;
	memcpy(image, out.data, size);
	zc_buf_free(&out);
	zc_obj_free(&obj);

	/* Succeeded: the size. */
	return size;
}

/* Checks that damaged ELF32 files never crash the reader: 10000 damaged copies of each image. */
static void
test_read_fuzz_elf32(void)
{
	unsigned char image[TEST_IMAGE_MAX];
	size_t size;

	/* The i386 REL image, the ppc32 RELA image and the group images of both byte orders. */
	random_seed();
	i386_expected(image);
	fuzz_image(image, TEST_ELF32_SIZE, 10000);
	ppc32_expected(image);
	fuzz_image(image, TEST_ELF32_SIZE, 10000);
	size = make_group_image_ppc32(image);
	fuzz_image(image, size, 10000);
	size = make_shared_image32(image, 1, 20);
	fuzz_image(image, size, 10000);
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
	test_form_sizes();
	test_form_headers();
	test_form_relocs();
	test_form_dyn();
	test_rel_field();
	test_write_minimal();
	test_write_symbol_order();
	test_write_errors();
	test_roundtrip();
	test_read_rejects();
	test_read_group();
	test_read_shared();
	test_read_fuzz();
	test_write_elf32();
	test_write_elf64_msb();
	test_write_group();
	test_write_elf32_errors();
	test_read_elf32();
	test_roundtrip_rel();
	test_read_shared32();
	test_read_versions();
	test_read_fuzz_elf32();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_elf");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
