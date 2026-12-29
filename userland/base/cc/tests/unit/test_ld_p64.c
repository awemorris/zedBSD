/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the 64-bit PowerPC relocations of the linker in a static executable: the TOC-relative and
 * global-offset-table types, the local entry point of a branch, the thread-local offsets, the three thread-local
 * sequences rewritten to local-exec, and a small program made by the assembler and linked by the tools.
 *
 * The objects are made in memory, so the bytes around each field are the ones the test chooses.  The expected
 * words are worked out by hand from the ABI formulas ([ELFV2] 3.5) and the instruction forms of the Power ISA, with the
 * layout facts they depend on (where .got, .data and the thread-local template are) read back from the output file's
 * headers.  The TOC base .TOC. is 0x8000 bytes into .got.  The thread-local template is a 16-byte .tdata and a
 * 0x20000-byte .tbss, both aligned to 16, and the thread pointer is 0x7000 bytes past its start (variant I), so a
 * symbol's offset from the thread pointer is its place in the template less 0x7000: tv0 -0x7000, tv8 -0x6ff8,
 * tb0 -0x6ff0 and tbfar (0x10000 into .tbss) +0x9010.  The base the local-dynamic rewrite leaves is 0x1000
 * above the thread pointer.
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
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"

/* A 64-bit number from its two halves (C90 has no 64-bit constants). */
#define Q(high, low)	((((uint64_t)(high)) << 32) | (uint64_t)(low))

/* The most bytes of an output file or a diagnostic these tests keep. */
#define FILE_MAX 0x40000U

/* The address of the first byte of .text in a static link: the target's base and one page. */
#define TEXT_ADDRESS Q(1, 0x00401000UL)

/* The file offset of .text in the output. */
#define TEXT_OFFSET 0x1000U

/* The bytes of the .text of the test objects: room for every sequence the tests lay out. */
#define TEXT_SIZE 0x200U

/* The size of the thread-local .tbss, and the offset of tbfar in it. */
#define TBSS_SIZE 0x20000U
#define TBFAR 0x10000U

/*
 * One test object: .text, a .data, a thread-local .tdata and .tbss, and the symbols the relocations name.
 */
struct test_object {
	struct zc_obj *object;
	uint32_t text;
	uint32_t data;
	uint32_t tdata;
	uint32_t tbss;
	uint32_t start;		/* _start, the first byte of .text */
	uint32_t abs_a;		/* an absolute symbol, 0x12345678 */
	uint32_t abs_odd;	/* an absolute symbol, 0x12345679 */
	uint32_t abs_big;	/* an absolute symbol, 0x7fff0000 */
	uint32_t dv;		/* the first 8 bytes of .data */
	uint32_t tv0;		/* a thread-local symbol at the start of .tdata */
	uint32_t tv8;		/* a thread-local symbol 8 bytes into .tdata */
	uint32_t tb0;		/* a thread-local symbol at the start of .tbss */
	uint32_t tbfar;		/* a thread-local symbol 0x10000 bytes into .tbss */
	uint32_t tsec;		/* the symbol of the section .tdata */
	uint32_t ext_tls;	/* an undefined thread-local symbol */
	uint32_t toc;		/* the undefined .TOC., 0 until add_toc_symbol (a symbol table that names it makes the table) */
	uint32_t get_addr;	/* the undefined __tls_get_addr */
	uint32_t other_function;	/* the undefined other_function */
};

/*
 * The facts of an output file the expectations need: where the sections and the template are.
 */
struct output_facts {
	unsigned char bytes[FILE_MAX];
	size_t length;
	uint64_t text_address;
	uint64_t got_address;
	uint64_t got_size;
	uint64_t got_offset;
	uint64_t data_address;
	uint64_t tdata_address;
	uint64_t tbss_address;
	uint64_t tls_address;
	uint64_t tls_memory_size;
	uint64_t tls_align;
	int has_got;
};

/* The name a test file gets: a directory the host allows, the process and the tag. */
static void
file_path(
	char *path,
	size_t size,
	const char *tag)
{
	const char *directory;

	/* The temporary directory of the test run. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	CHECK(strlen(directory) + strlen(tag) + 40U < size);
	sprintf(path, "%s/zcc-ldp64-%lu-%s", directory, (unsigned long)getpid(), tag);
}

/* Reads a whole file into bytes (FILE_MAX at most); returns its length, or 0. */
static size_t
read_file(
	const char *path,
	unsigned char *bytes)
{
	FILE *file;
	size_t length;

	/* The file, or nothing when it is not there. */
	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	length = fread(bytes, 1, FILE_MAX, file);
	fclose(file);
	return length;
}

/* Reads what a diagnostic file holds into text. */
static void
diag_text(
	FILE *log,
	char *text,
	size_t size)
{
	size_t length;

	/* From the start to the end. */
	fflush(log);
	rewind(log);
	length = fread(text, 1, size - 1U, log);
	text[length] = '\0';
}

/* Reads a big-endian number of size bytes. */
static uint64_t
get_be(
	const unsigned char *bytes,
	unsigned size)
{
	uint64_t value;
	unsigned index;

	/* Most significant byte first. */
	value = 0;
	for (index = 0; index < size; index++)
		value = (value << 8) | (uint64_t)bytes[index];
	return value;
}

/* Reads a big-endian 32-bit word. */
static uint32_t
get32(
	const unsigned char *bytes)
{
	return (uint32_t)get_be(bytes, 4);
}

/* Reads a big-endian 16-bit half-word. */
static uint32_t
get16(
	const unsigned char *bytes)
{
	return (uint32_t)get_be(bytes, 2);
}

/* Writes a big-endian 32-bit word. */
static void
put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* Most significant byte first. */
	bytes[0] = (unsigned char)(value >> 24);
	bytes[1] = (unsigned char)(value >> 16);
	bytes[2] = (unsigned char)(value >> 8);
	bytes[3] = (unsigned char)value;
}

/*
 * The high half the adjusted way: the half that, added as a signed number shifted by 16 to the sign-extended low
 * half, gives back the value.  Worked here from the definition (add 0x8000, take bits 16 to 31) apart from the code under test.
 */
static uint32_t
ha16(
	uint64_t value)
{
	return (uint32_t)(((value + 0x8000U) >> 16) & 0xffffU);
}

/* The low half of a value: bits 0 to 15. */
static uint32_t
lo16(
	uint64_t value)
{
	return (uint32_t)(value & 0xffffU);
}

/*
 * Reads the section and program headers of an ELF64 big-endian file into facts.
 *
 * A section that is not in the file leaves its facts 0.
 */
static void
read_facts(
	struct output_facts *facts)
{
	const unsigned char *bytes;
	const unsigned char *header;
	const unsigned char *names;
	const char *name;
	uint64_t section_offset;
	uint64_t program_offset;
	uint32_t section_count;
	uint32_t section_size;
	uint32_t program_count;
	uint32_t program_size;
	uint32_t string_index;
	uint32_t index;

	/* The tables of the headers. */
	bytes = facts->bytes;
	facts->text_address = 0;
	facts->got_address = 0;
	facts->got_size = 0;
	facts->got_offset = 0;
	facts->data_address = 0;
	facts->tdata_address = 0;
	facts->tbss_address = 0;
	facts->tls_address = 0;
	facts->tls_memory_size = 0;
	facts->tls_align = 0;
	facts->has_got = 0;
	CHECK(facts->length > 64U);
	if (facts->length <= 64U)
		return;
	program_offset = get_be(bytes + 32, 8);
	section_offset = get_be(bytes + 40, 8);
	program_size = get16(bytes + 54);
	program_count = get16(bytes + 56);
	section_size = get16(bytes + 58);
	section_count = get16(bytes + 60);
	string_index = get16(bytes + 62);
	CHECK(section_offset + (uint64_t)section_count * section_size <= facts->length);
	if (section_offset + (uint64_t)section_count * section_size > facts->length)
		return;

	/* The names of the sections. */
	header = bytes + section_offset + (uint64_t)string_index * section_size;
	names = bytes + get_be(header + 24, 8);

	/* The sections the expectations need. */
	for (index = 1; index < section_count; index++) {
		header = bytes + section_offset + (uint64_t)index * section_size;
		name = (const char *)names + get32(header);
		if (strcmp(name, ".text") == 0)
			facts->text_address = get_be(header + 16, 8);
		if (strcmp(name, ".got") == 0) {
			facts->has_got = 1;
			facts->got_address = get_be(header + 16, 8);
			facts->got_offset = get_be(header + 24, 8);
			facts->got_size = get_be(header + 32, 8);
		}
		if (strcmp(name, ".data") == 0)
			facts->data_address = get_be(header + 16, 8);
		if (strcmp(name, ".tdata") == 0)
			facts->tdata_address = get_be(header + 16, 8);
		if (strcmp(name, ".tbss") == 0)
			facts->tbss_address = get_be(header + 16, 8);
	}

	/* The thread-local segment. */
	for (index = 0; index < program_count; index++) {
		header = bytes + program_offset + (uint64_t)index * program_size;
		if (get32(header) != ZC_PT_TLS)
			continue;
		facts->tls_address = get_be(header + 16, 8);
		facts->tls_memory_size = get_be(header + 40, 8);
		facts->tls_align = get_be(header + 48, 8);
	}
}

/*
 * Makes the test object: .text with the bytes the test gives (and 0 after them), a .data, a thread-local
 * .tdata and .tbss, and the symbols the relocations name.
 */
static void
make_object(
	struct test_object *test,
	const unsigned char *text,
	size_t size)
{
	struct zc_obj_section *section;
	size_t position;

	/* The code section: TEXT_SIZE bytes, the first ones from the test. */
	CHECK(size <= TEXT_SIZE);
	test->object = zc_xmalloc(sizeof(*test->object));
	zc_obj_init(test->object, &zc_target_ppc64);
	test->text = zc_obj_add_section(test->object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(test->object, test->text);
	section->size = TEXT_SIZE;
	for (position = 0; position < TEXT_SIZE; position++) {
		if (position < size)
			zc_buf_putc(&section->data, text[position]);
		else
			zc_buf_putc(&section->data, 0);
	}

	/* The data: 32 zero bytes. */
	test->data = zc_obj_add_section(test->object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0);
	section = zc_obj_section_at(test->object, test->data);
	section->size = 32;
	for (position = 0; position < 32U; position++)
		zc_buf_putc(&section->data, 0);

	/* The template: 16 initialized bytes and a large zero-filled part. */
	test->tdata = zc_obj_add_section(test->object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 16, 0);
	section = zc_obj_section_at(test->object, test->tdata);
	section->size = 16;
	for (position = 0; position < 16U; position++)
		zc_buf_putc(&section->data, 0x11);
	test->tbss = zc_obj_add_section(test->object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 16, 0);
	section = zc_obj_section_at(test->object, test->tbss);
	section->size = TBSS_SIZE;

	/* The symbols. */
	test->start = zc_obj_add_symbol(test->object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, test->text, 0, 4);
	test->abs_a = zc_obj_add_symbol(test->object, "abs_a", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x12345678UL, 0);
	test->abs_odd = zc_obj_add_symbol(test->object, "abs_odd", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x12345679UL, 0);
	test->abs_big = zc_obj_add_symbol(test->object, "abs_big", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x7fff0000UL, 0);
	test->dv = zc_obj_add_symbol(test->object, "dv", ZC_STB_GLOBAL, ZC_STT_OBJECT, test->data, 0, 8);
	test->tv0 = zc_obj_add_symbol(test->object, "tv0", ZC_STB_GLOBAL, ZC_STT_TLS, test->tdata, 0, 8);
	test->tv8 = zc_obj_add_symbol(test->object, "tv8", ZC_STB_GLOBAL, ZC_STT_TLS, test->tdata, 8, 8);
	test->tb0 = zc_obj_add_symbol(test->object, "tb0", ZC_STB_GLOBAL, ZC_STT_TLS, test->tbss, 0, 8);
	test->tbfar = zc_obj_add_symbol(test->object, "tbfar", ZC_STB_GLOBAL, ZC_STT_TLS, test->tbss, TBFAR, 8);
	test->tsec = zc_obj_add_symbol(test->object, "", ZC_STB_LOCAL, ZC_STT_SECTION, test->tdata, 0, 0);
	test->ext_tls = zc_obj_add_symbol(test->object, "ext_tls", ZC_STB_GLOBAL, ZC_STT_TLS, ZC_OBJ_UNDEF, 0, 0);
	test->get_addr = zc_obj_add_symbol(test->object, "__tls_get_addr", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	test->other_function = zc_obj_add_symbol(test->object, "other_function", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
}

/*
 * Adds the undefined .TOC. to the object's symbols.
 *
 * It is not there from the start: the linker defines it, and so makes .got, as soon as a symbol table names it.
 */
static void
add_toc_symbol(
	struct test_object *test)
{
	/* The name the start-up code refers to. */
	test->toc = zc_obj_add_symbol(test->object, ".TOC.", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
}

/* Frees a test object. */
static void
free_object(
	struct test_object *test)
{
	/* The object and the memory made for it. */
	zc_obj_free(test->object);
	free(test->object);
	test->object = NULL;
}

/*
 * Links the test object as a static executable.
 *
 * Returns lk_link's status; the output (if any) is read into facts, the diagnostics into text.
 */
static int
link_object(
	struct test_object *test,
	enum lk_output_kind kind,
	struct output_facts *facts,
	char *text,
	size_t text_size)
{
	struct lk_options options;
	struct lk_input input;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	int status;

	/* The real relocation part of the target: no override. */
	lk_options_init(&options, &zc_target_ppc64);
	options.kind = kind;
	file_path(output, sizeof(output), "out");
	options.output = output;
	memset(&input, 0, sizeof(input));
	input.object = test->object;
	input.name = "in-memory.o";

	/* The link, with its diagnostics kept. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ld_p64", log);
	status = lk_link(&options, &input, 1, &diag);
	diag_text(log, text, text_size);
	fclose(log);

	/* The output, when there is one. */
	facts->length = read_file(output, facts->bytes);
	if (facts->length != 0)
		read_facts(facts);
	remove(output);
	return status;
}

/* Links the test object and checks that it succeeds with no diagnostic. */
static void
link_ok(
	struct test_object *test,
	struct output_facts *facts)
{
	char text[1024];
	int status;

	/* The link is clean and makes a file. */
	status = link_object(test, LK_OUTPUT_EXEC, facts, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "");
	CHECK(facts->length > TEXT_OFFSET);
	CHECK_U64(facts->text_address, TEXT_ADDRESS);
}

/* Links the test object and checks that the link fails with the message and leaves no output. */
static void
link_refused(
	struct test_object *test,
	const char *message)
{
	struct output_facts *facts;
	char text[1024];
	int status;

	/* The facts are large, so they are on the heap. */
	facts = zc_xmalloc(sizeof(*facts));

	/* The link fails with the diagnostic and leaves no output. */
	status = link_object(test, LK_OUTPUT_EXEC, facts, text, sizeof(text));
	CHECK_I64(status, -1);
	CHECK_U64(facts->length, 0);
	CHECK(strstr(text, message) != NULL);
	if (strstr(text, message) == NULL)
		printf("expected \"%s\" in: %s\n", message, text);
	free(facts);
}

/* Checks the template facts of a link of the test objects, which the hand-worked offsets rely on. */
static void
check_template(
	const struct output_facts *facts)
{
	/* 16 + 0x20000 bytes aligned to 16, .tdata then .tbss in order. */
	CHECK_U64(facts->tls_memory_size, 16U + TBSS_SIZE);
	CHECK_U64(facts->tls_align, 16);
	CHECK_U64(facts->tls_address % 16U, 0);
	CHECK_U64(facts->tls_address, facts->tdata_address);
	CHECK_U64(facts->tbss_address, facts->tdata_address + 16U);
}

/*
 * The TOC-relative types and the global offset table.
 *
 * Worked by hand (D the address of dv, T = .TOC. = the start of .got + 0x8000, slots 0 and 1 of .got hold D and
 * 0x12345678, so their distances from T are -0x8000 and -0x7ff8; P the place, the text address plus the offset):
 *    2  TOC16_HA     dv + 0      = ha(D - T)
 *    6  TOC16_LO     dv + 0      = lo(D - T)
 *   10  TOC16_LO_DS  dv + 8      = lo(D + 8 - T), low two bits 0
 *   14  TOC16        dv + 0      = D - T (a signed 16-bit number)
 *   18  TOC16_DS     dv + 8      = D + 8 - T
 *   22  TOC16_HI     dv + 0      = hi(D - T)
 *   24  TOC          .TOC. + 0x10 (a doubleword, no symbol)
 *   34  REL16_HA     .TOC. + 2   = ha(T + 2 - P)
 *   38  REL16_LO     .TOC. + 6   = lo(T + 6 - P)
 *   42  GOT16_HA     dv          = ha(slot 0 - T) = ha(-0x8000) = 0
 *   46  GOT16_LO_DS  dv          = lo(-0x8000) = 0x8000
 *   50  GOT16_HA     abs_a       = ha(-0x7ff8) = 0
 *   54  GOT16_LO     abs_a       = lo(-0x7ff8) = 0x8008
 *   58  GOT16        abs_a       = -0x7ff8 = 0x8008
 *   62  GOT16_DS     dv          = -0x8000 = 0x8000
 */
static void
test_toc(void)
{
	struct test_object test;
	struct output_facts *facts;
	const unsigned char *code;
	uint64_t toc;
	uint64_t data;
	uint64_t place;

	/* The relocations of the table above. */
	make_object(&test, NULL, 0);
	add_toc_symbol(&test);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_TOC16_HA, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_TOC16_LO, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC64_TOC16_LO_DS, test.dv, 8);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_PPC64_TOC16, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 18, ZC_R_PPC64_TOC16_DS, test.dv, 8);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC64_TOC16_HI, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 24, ZC_R_PPC64_TOC, 0, 0x10);
	zc_obj_add_reloc(test.object, test.text, 34, ZC_R_PPC64_REL16_HA, test.toc, 2);
	zc_obj_add_reloc(test.object, test.text, 38, ZC_R_PPC64_REL16_LO, test.toc, 6);
	zc_obj_add_reloc(test.object, test.text, 42, ZC_R_PPC64_GOT16_HA, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 46, ZC_R_PPC64_GOT16_LO_DS, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 50, ZC_R_PPC64_GOT16_HA, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 54, ZC_R_PPC64_GOT16_LO, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 58, ZC_R_PPC64_GOT16, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 62, ZC_R_PPC64_GOT16_DS, test.dv, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The table has the two slots, and the TOC base is 0x8000 into it. */
	CHECK_U64(facts->has_got, 1);
	CHECK_U64(facts->got_size, 16);
	CHECK_U64(facts->got_address % 8U, 0);
	toc = facts->got_address + 0x8000U;
	data = facts->data_address;
	CHECK(data >= facts->got_address + 16U);
	CHECK((int64_t)(data - toc) >= -32768);
	CHECK((int64_t)(data - toc) <= 32767);

	/* Each field is as worked out. */
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get16(code + 2), ha16(data - toc));
	CHECK_U64(get16(code + 6), lo16(data - toc));
	CHECK_U64(get16(code + 10), lo16(data + 8U - toc) & 0xfffcU);
	CHECK_U64(get16(code + 14), lo16(data - toc));
	CHECK_U64(get16(code + 18), lo16(data + 8U - toc) & 0xfffcU);
	CHECK_U64(get16(code + 22), (uint32_t)(((data - toc) >> 16) & 0xffffU));
	CHECK_U64(get_be(code + 24, 8), toc + 0x10U);
	place = TEXT_ADDRESS + 34U;
	CHECK_U64(get16(code + 34), ha16(toc + 2U - place));
	place = TEXT_ADDRESS + 38U;
	CHECK_U64(get16(code + 38), lo16(toc + 6U - place));
	CHECK_U64(get16(code + 42), 0);
	CHECK_U64(get16(code + 46), 0x8000);
	CHECK_U64(get16(code + 50), 0);
	CHECK_U64(get16(code + 54), 0x8008);
	CHECK_U64(get16(code + 58), 0x8008);
	CHECK_U64(get16(code + 62), 0x8000);

	/* The slots hold the symbols' addresses. */
	CHECK(facts->got_offset + 16U <= facts->length);
	CHECK_U64(get_be(facts->bytes + facts->got_offset, 8), data);
	CHECK_U64(get_be(facts->bytes + facts->got_offset + 8U, 8), 0x12345678UL);

	free(facts);
	free_object(&test);
}

/*
 * The TOC base alone: .TOC. makes the table, with its one word and no slot, and its address is the start of .got + 0x8000.
 *
 * A REL16_HA and a REL16_LO of .TOC. at the start of the text, as the start-up code writes them (addend 2 and 6 from
 * the label at 0, which stands for the address of the instruction before the field; here the place is the field).
 */
static void
test_toc_base(void)
{
	struct test_object test;
	struct output_facts *facts;
	const unsigned char *code;
	uint64_t toc;

	/* A pair of relocations and nothing that needs a slot. */
	make_object(&test, NULL, 0);
	add_toc_symbol(&test);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_REL16_HA, test.toc, 2);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_REL16_LO, test.toc, 6);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The table exists with its one word (no slot is reserved), aligned; the fields count from its start + 0x8000. */
	CHECK_U64(facts->has_got, 1);
	CHECK_U64(facts->got_size, 8);
	CHECK_U64(facts->got_address % 8U, 0);
	CHECK_U64(get_be(facts->bytes + facts->got_offset, 8), 0);
	CHECK(facts->got_address > TEXT_ADDRESS);
	toc = facts->got_address + 0x8000U;
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get16(code + 2), ha16(toc + 2U - (TEXT_ADDRESS + 2U)));
	CHECK_U64(get16(code + 6), lo16(toc + 6U - (TEXT_ADDRESS + 6U)));
	free(facts);
	free_object(&test);
}

/* An object that needs neither the TOC nor the table makes no .got. */
static void
test_no_table(void)
{
	struct test_object test;
	struct output_facts *facts;

	/* One ordinary relocation. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_ADDR64, test.start, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	CHECK_U64(facts->has_got, 0);
	CHECK_U64(get_be(facts->bytes + TEXT_OFFSET + 8U, 8), TEXT_ADDRESS);
	free(facts);
	free_object(&test);
}

/* The TOC and table types that cannot be made are refused with the reason. */
static void
test_toc_refused(void)
{
	struct test_object test;

	/* TOC16 reaches 0x8000 each way; abs_big is 0x7fff0000 away. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_TOC16, test.abs_big, 0);
	link_refused(&test, "does not fit the field");
	free_object(&test);

	/* A DS field takes a multiple of 4: abs_odd - T is not one. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_TOC16_LO_DS, test.abs_odd, 0);
	link_refused(&test, "not a multiple of 4");
	free_object(&test);

	/* A GOT type with an addend: the slot holds the symbol's address and no other. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_GOT16_HA, test.dv, 8);
	link_refused(&test, "with an addend is not supported");
	free_object(&test);

	/* A GOT type with no symbol. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_GOT16_HA, 0, 0);
	link_refused(&test, "needs a symbol");
	free_object(&test);
}

/*
 * The TOC base is the 64-bit PowerPC ABI's: a name .TOC. in another CPU's link is an ordinary undefined symbol.
 */
static void
test_toc_other_cpu(void)
{
	struct zc_obj *object;
	struct zc_obj_section *section;
	struct lk_options options;
	struct lk_input input;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	char text[1024];
	uint32_t code;
	uint32_t symbol;
	uint32_t toc;
	size_t position;
	int status;

	/* A 16-byte text with _start and a 64-bit absolute reference to .TOC. at 8. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_x86_64);
	code = zc_obj_add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(object, code);
	section->size = 16;
	for (position = 0; position < 16U; position++)
		zc_buf_putc(&section->data, 0);
	symbol = zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, code, 0, 4);
	ZC_UNUSED_PARAMETER(symbol);
	toc = zc_obj_add_symbol(object, ".TOC.", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(object, code, 8, ZC_R_X86_64_64, toc, 0);

	/* The link fails: nothing defines the name. */
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = LK_OUTPUT_EXEC;
	file_path(output, sizeof(output), "other");
	options.output = output;
	memset(&input, 0, sizeof(input));
	input.object = object;
	input.name = "in-memory.o";
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ld_p64", log);
	status = lk_link(&options, &input, 1, &diag);
	diag_text(log, text, sizeof(text));
	fclose(log);
	CHECK_I64(status, -1);
	CHECK(strstr(text, "undefined reference to `.TOC.'") != NULL);
	remove(output);
	zc_obj_free(object);
	free(object);
}

/*
 * The local entry point: a branch goes to the symbol plus the offset its st_other says.
 *
 * The functions are at 0x100 + 0x20 * k, each with a different st_other (the three high bits give the offset:
 * 2 is 4, 3 is 8, 4 is 16, 5 is 32, 6 is 64, 0 and 1 are 0):
 *   f0 other 0x00 -> +0     f1 other 0x20 -> +0    f4 other 0x40 -> +4     f8 other 0x60 -> +8
 *   f16 other 0x80 -> +16   f32 other 0xa0 -> +32  f64 other 0xc0 -> +64   fh other 0x62 (hidden) -> +8
 * A bl at offset 4 * k of the text is 0x48000001 and its field is S + local entry + A - P (a multiple of 4).
 * The section's own symbol and a function in the middle of the text do not get one.
 */
static void
test_local_entry(void)
{
	static const struct {
		const char *name;
		unsigned char other;
		uint32_t extra;
	} functions[8] = {
		{ "f0", 0x00, 0 }, { "f1", 0x20, 0 }, { "f4", 0x40, 4 }, { "f8", 0x60, 8 },
		{ "f16", 0x80, 16 }, { "f32", 0xa0, 32 }, { "f64", 0xc0, 64 }, { "fh", 0x62, 8 }
	};
	struct test_object test;
	struct output_facts *facts;
	unsigned char text[64];
	const unsigned char *code;
	struct zc_obj_symbol *symbol;
	uint32_t index;
	uint32_t found;
	uint64_t place;
	uint64_t target;
	uint32_t expected;
	char diag_text_buf[1024];
	struct zc_obj reread;
	struct zc_diag rdiag;
	const struct zc_obj_section *rtext;
	const struct zc_obj_reloc *rreloc;
	const struct zc_obj_symbol *rsym;
	int rstatus;

	/* The calls: one bl at 4 * k, to the function k, and two more at 32 and 36. */
	memset(text, 0, sizeof(text));
	for (index = 0; index < 10U; index++)
		put32(text + 4U * index, 0x48000001UL);
	make_object(&test, text, sizeof(text));
	for (index = 0; index < 8U; index++) {
		found = zc_obj_add_symbol(test.object, functions[index].name, ZC_STB_GLOBAL, ZC_STT_FUNC, test.text, 0x100U + 0x20U * index, 0x20);
		symbol = zc_obj_symbol_at(test.object, found);
		symbol->other = functions[index].other;
		zc_obj_add_reloc(test.object, test.text, 4U * index, ZC_R_PPC64_REL24, found, 0);
	}

	/* A call to a local function with the offset 8 and the addend 4, and one to the section's own symbol with the addend 0x40. */
	found = zc_obj_add_symbol(test.object, "g8", ZC_STB_LOCAL, ZC_STT_FUNC, test.text, 0x1e0U, 0x20);
	symbol = zc_obj_symbol_at(test.object, found);
	symbol->other = 0x60;
	zc_obj_add_reloc(test.object, test.text, 32, ZC_R_PPC64_REL24, found, 4);
	found = zc_obj_add_symbol(test.object, "", ZC_STB_LOCAL, ZC_STT_SECTION, test.text, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 36, ZC_R_PPC64_REL24, found, 0x40);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	code = facts->bytes + TEXT_OFFSET;

	/* Each field: the function's place, plus its offset, less the place of the branch. */
	for (index = 0; index < 8U; index++) {
		place = TEXT_ADDRESS + 4U * index;
		target = TEXT_ADDRESS + 0x100U + 0x20U * index + functions[index].extra;
		expected = 0x48000001UL | (uint32_t)((target - place) & 0x03fffffcU);
		CHECK_U64(get32(code + 4U * index), expected);
	}

	/* A local function with the offset 8 plus the addend 4: 0x1e0 + 8 + 4 from the branch at 32. */
	expected = 0x48000001UL | (uint32_t)((0x1e0U + 8U + 4U - 32U) & 0x03fffffcU);
	CHECK_U64(get32(code + 32), expected);

	/* The section's symbol is the text's start: no offset, only the addend 0x40. */
	expected = 0x48000001UL | (uint32_t)((0x40U - 36U) & 0x03fffffcU);
	CHECK_U64(get32(code + 36), expected);
	free(facts);
	free_object(&test);

	/* The reserved value 7 is refused. */
	memset(text, 0, sizeof(text));
	put32(text, 0x48000001UL);
	make_object(&test, text, sizeof(text));
	found = zc_obj_add_symbol(test.object, "f7", ZC_STB_GLOBAL, ZC_STT_FUNC, test.text, 0x100, 0x20);
	symbol = zc_obj_symbol_at(test.object, found);
	symbol->other = 0xe0;
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_REL24, found, 0);
	link_refused(&test, "reserved local entry point offset");
	free_object(&test);

	/* The call to a symbol from another input has the offset too: here an undefined one has none and is simply undefined. */
	memset(text, 0, sizeof(text));
	put32(text, 0x48000001UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_REL24, test.other_function, 0);
	link_refused(&test, "other_function");
	free_object(&test);

	/* REL14 conditional branches also target the callee's local entry point. */
	memset(text, 0, sizeof(text));
	put32(text, 0x41820000UL);
	put32(text + 4, 0x41820000UL);
	make_object(&test, text, sizeof(text));
	found = zc_obj_add_symbol(test.object, "cond8", ZC_STB_LOCAL, ZC_STT_FUNC, test.text, 0x100U, 0x20);
	symbol = zc_obj_symbol_at(test.object, found);
	symbol->other = 0x60;
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_REL14, found, 0);
	found = zc_obj_add_symbol(test.object, "cond0", ZC_STB_LOCAL, ZC_STT_FUNC, test.text, 0x140U, 0x20);
	symbol = zc_obj_symbol_at(test.object, found);
	symbol->other = 0x20;
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC64_REL14, found, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	code = facts->bytes + TEXT_OFFSET;
	expected = 0x41820000UL | (uint32_t)((0x100U + 8U) & 0x0000fffcU);
	CHECK_U64(get32(code), expected);
	expected = 0x41820000UL | (uint32_t)((0x140U - 4U) & 0x0000fffcU);
	CHECK_U64(get32(code + 4), expected);
	free(facts);
	free_object(&test);

	/* Reserved local entry value 7 is also refused for REL14. */
	memset(text, 0, sizeof(text));
	put32(text, 0x41820000UL);
	make_object(&test, text, sizeof(text));
	found = zc_obj_add_symbol(test.object, "c7", ZC_STB_GLOBAL, ZC_STT_FUNC, test.text, 0x100, 0x20);
	symbol = zc_obj_symbol_at(test.object, found);
	symbol->other = 0xe0;
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_REL14, found, 0);
	link_refused(&test, "reserved local entry point offset");
	free_object(&test);

	/* Relocatable link (ld -r) preserves local symbol names, st_other and named REL24 relocations. */
	memset(text, 0, sizeof(text));
	put32(text, 0x48000001UL);
	make_object(&test, text, sizeof(text));
	found = zc_obj_add_symbol(test.object, "locfn", ZC_STB_LOCAL, ZC_STT_FUNC, test.text, 0x80U, 0x20);
	symbol = zc_obj_symbol_at(test.object, found);
	symbol->other = 0x60;
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_REL24, found, 0);
	facts = zc_xmalloc(sizeof(*facts));
	rstatus = link_object(&test, LK_OUTPUT_RELOCATABLE, facts, diag_text_buf, sizeof(diag_text_buf));
	CHECK_I64(rstatus, 0);
	CHECK_STR(diag_text_buf, "");
	zc_diag_init(&rdiag, "test_ld_p64", NULL);
	zc_obj_init(&reread, &zc_target_ppc64);
	CHECK_I64(zc_elf_read(facts->bytes, facts->length, "r.o", &zc_target_ppc64, &reread, &rdiag), 0);
	rtext = zc_obj_section_at(&reread, zc_obj_find_section(&reread, ".text"));
	CHECK_U64(rtext->relocs.count, 1);
	rreloc = zc_vec_at(&rtext->relocs, 0);
	CHECK_U64(rreloc->type, ZC_R_PPC64_REL24);
	CHECK_I64(rreloc->addend, 0);
	rsym = zc_obj_symbol_at(&reread, rreloc->symbol);
	CHECK_STR(rsym->name, "locfn");
	CHECK_U64(rsym->binding, ZC_STB_LOCAL);
	CHECK_U64(rsym->other, 0x60);
	zc_obj_free(&reread);
	free(facts);
	free_object(&test);
}

/*
 * The thread-local offsets, written as they are into the half-words of the plain types.
 *
 * Worked by hand with the thread pointer offsets tv0 -0x7000, tv8 -0x6ff8, tbfar +0x9010 (and the base of the
 * dynamic offsets 0x1000 above the pointer, so DTPREL = TPREL - 0x1000):
 *    0  TPREL16          tv0 + 0       = -0x7000     = 0x9000
 *    2  TPREL16_LO       tbfar         = 0x9010
 *    4  TPREL16_HA       tbfar         = ha(0x9010) = 1
 *    6  TPREL16_HI       tbfar         = 0
 *    8  TPREL16_DS       tv0           = 0x9000 (low bits 0)
 *   10  TPREL16_LO_DS    tbfar         = 0x9010
 *   12  TPREL16_HIGHER   tv0           = bits 32..47 of 0xffffffffffff9000 = 0xffff
 *   14  TPREL16_HIGHERA  tv0           = bits 32..47 of 0x0000000000001000 = 0
 *   16  TPREL16_HIGHEST  tv0           = 0xffff
 *   18  TPREL16_HIGHESTA tv0           = 0
 *   20  DTPREL16         tv0           = -0x8000     = 0x8000
 *   22  DTPREL16_LO      tbfar         = 0x8010
 *   24  DTPREL16_HA      tbfar         = ha(0x8010) = 1
 *   26  DTPREL16_HI      tbfar         = 0
 *   28  DTPREL16_DS      tv0           = 0x8000
 *   30  DTPREL16_LO_DS   tbfar         = 0x8010
 *   32  TPREL16_LO       tv8 + 4       = -0x6ff4     = 0x900c
 *   34  TPREL16          section .tdata + 8 = -0x6ff8 = 0x9008
 *   36  TPREL16_HA       tb0 + 0x10    = -0x6fe0     = ha 0
 *   38  TPREL16_HA       tbfar + 0xeff0 = 0x18000   = ha 2
 *   40  DTPREL16_HA      tbfar + 0xeff0 = 0x17000   = ha 1 (the high halves of the two differ here)
 */
static void
test_tls_offsets(void)
{
	struct test_object test;
	struct output_facts *facts;
	const unsigned char *code;

	/* The relocations of the table above. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_TPREL16, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_TPREL16_LO, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC64_TPREL16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_TPREL16_HI, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TPREL16_DS, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC64_TPREL16_LO_DS, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC64_TPREL16_HIGHER, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_PPC64_TPREL16_HIGHERA, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_PPC64_TPREL16_HIGHEST, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 18, ZC_R_PPC64_TPREL16_HIGHESTA, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 20, ZC_R_PPC64_DTPREL16, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC64_DTPREL16_LO, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 24, ZC_R_PPC64_DTPREL16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 26, ZC_R_PPC64_DTPREL16_HI, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 28, ZC_R_PPC64_DTPREL16_DS, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 30, ZC_R_PPC64_DTPREL16_LO_DS, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 32, ZC_R_PPC64_TPREL16_LO, test.tv8, 4);
	zc_obj_add_reloc(test.object, test.text, 34, ZC_R_PPC64_TPREL16, test.tsec, 8);
	zc_obj_add_reloc(test.object, test.text, 36, ZC_R_PPC64_TPREL16_HA, test.tb0, 0x10);
	zc_obj_add_reloc(test.object, test.text, 38, ZC_R_PPC64_TPREL16_HA, test.tbfar, 0xeff0);
	zc_obj_add_reloc(test.object, test.text, 40, ZC_R_PPC64_DTPREL16_HA, test.tbfar, 0xeff0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	check_template(facts);

	/* Each half-word is as worked out, and no table was made. */
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get16(code + 0), 0x9000);
	CHECK_U64(get16(code + 2), 0x9010);
	CHECK_U64(get16(code + 4), 1);
	CHECK_U64(get16(code + 6), 0);
	CHECK_U64(get16(code + 8), 0x9000);
	CHECK_U64(get16(code + 10), 0x9010);
	CHECK_U64(get16(code + 12), 0xffff);
	CHECK_U64(get16(code + 14), 0);
	CHECK_U64(get16(code + 16), 0xffff);
	CHECK_U64(get16(code + 18), 0);
	CHECK_U64(get16(code + 20), 0x8000);
	CHECK_U64(get16(code + 22), 0x8010);
	CHECK_U64(get16(code + 24), 1);
	CHECK_U64(get16(code + 26), 0);
	CHECK_U64(get16(code + 28), 0x8000);
	CHECK_U64(get16(code + 30), 0x8010);
	CHECK_U64(get16(code + 32), 0x900c);
	CHECK_U64(get16(code + 34), 0x9008);
	CHECK_U64(get16(code + 36), 0);
	CHECK_U64(get16(code + 38), 2);
	CHECK_U64(get16(code + 40), 1);
	CHECK_U64(facts->has_got, 0);
	free(facts);
	free_object(&test);
}

/* The offset types that cannot be made, and the thread-local symbols' rules. */
static void
test_tls_refused(void)
{
	struct test_object test;

	/* A signed 16-bit field cannot hold +0x9010. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_TPREL16, test.tbfar, 0);
	link_refused(&test, "does not fit the field");
	free_object(&test);

	/* A DS field cannot hold an offset that is not a multiple of 4: tv0 + 2 is -0x6ffe. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_TPREL16_LO_DS, test.tv0, 2);
	link_refused(&test, "not a multiple of 4");
	free_object(&test);

	/* A thread-local relocation against an ordinary symbol, and an ordinary one against a thread-local symbol. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_TPREL16_HA, test.dv, 0);
	link_refused(&test, "which is not thread-local");
	free_object(&test);
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_ADDR64, test.tv0, 0);
	link_refused(&test, "against the thread-local symbol `tv0'");
	free_object(&test);

	/* A thread-local symbol that this output does not define. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_TPREL16_HA, test.ext_tls, 0);
	link_refused(&test, "not defined in this output");
	free_object(&test);

	/* A half-word at the last byte of the section. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 1U, ZC_R_PPC64_TPREL16_HA, test.tv0, 0);
	link_refused(&test, "extends past the end");
	free_object(&test);

	/* The types that only a dynamic linker or a larger code model makes. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_DTPMOD64, test.tv0, 0);
	link_refused(&test, "thread-local relocation is not computed here");
	free_object(&test);
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC64_GOT_TLSGD16, test.tv0, 0);
	link_refused(&test, "thread-local relocation is not computed here");
	free_object(&test);
}

/*
 * The general-dynamic sequence becomes local-exec.
 *
 * Two sequences for tbfar (offset +0x9010, so the high half is 1 and the low half 0x9010), the second in the form
 * the compiler writes it when it moves work between the instructions (the high half goes to r4 and the low half
 * reads r4):
 *    0  3c 62 00 00   addis 3, 2, 0     [GOT_TLSGD16_HA tbfar at 2]
 *    4  38 63 00 00   addi 3, 3, 0      [GOT_TLSGD16_LO tbfar at 6]
 *    8  48 00 00 01   bl                [TLSGD tbfar at 8, REL24 __tls_get_addr at 8]
 *   12  60 00 00 00   nop
 *   16  3c 82 00 00   addis 4, 2, 0     [GOT_TLSGD16_HA tbfar at 18]
 *   20  38 64 00 00   addi 3, 4, 0      [GOT_TLSGD16_LO tbfar at 22]
 *   24  48 00 00 01   bl                [TLSGD tbfar at 24, REL24 __tls_get_addr at 24]
 *   28  60 00 00 00   nop
 * Each becomes nop; addis 3, 13, 1; nop; addi 3, 3, 0x9010 (3c 6d 00 01, 38 63 90 10).
 */
static void
test_general_dynamic(void)
{
	static const unsigned char expected[32] = {
		0x60, 0x00, 0x00, 0x00, 0x3c, 0x6d, 0x00, 0x01, 0x60, 0x00, 0x00, 0x00, 0x38, 0x63, 0x90, 0x10,
		0x60, 0x00, 0x00, 0x00, 0x3c, 0x6d, 0x00, 0x01, 0x60, 0x00, 0x00, 0x00, 0x38, 0x63, 0x90, 0x10
	};
	unsigned char text[32];
	struct test_object test;
	struct output_facts *facts;

	/* The two sequences and the relocations at their fields, each call's pair in the order the assemblers write them. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x3c620000UL);
	put32(text + 4, 0x38630000UL);
	put32(text + 8, 0x48000001UL);
	put32(text + 12, 0x60000000UL);
	put32(text + 16, 0x3c820000UL);
	put32(text + 20, 0x38640000UL);
	put32(text + 24, 0x48000001UL);
	put32(text + 28, 0x60000000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_GOT_TLSGD16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_GOT_TLSGD16_LO, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLSGD, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_REL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 18, ZC_R_PPC64_GOT_TLSGD16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC64_GOT_TLSGD16_LO, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 24, ZC_R_PPC64_TLSGD, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 24, ZC_R_PPC64_REL24, test.get_addr, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	check_template(facts);

	/* The instructions are rewritten in place, __tls_get_addr is not needed, and no table was made. */
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->has_got, 0);
	free(facts);
	free_object(&test);
}

/*
 * The relocations of the call in the other order (the call's first) make the same output.
 */
static void
test_general_dynamic_reversed(void)
{
	static const unsigned char expected[16] = {
		0x60, 0x00, 0x00, 0x00, 0x3c, 0x6d, 0x00, 0x00, 0x60, 0x00, 0x00, 0x00, 0x38, 0x63, 0x90, 0x00
	};
	unsigned char text[16];
	struct test_object test;
	struct output_facts *facts;

	/* The sequence for tv0 (offset -0x7000: the high half is ha(-0x7000) = 0 and the low half 0x9000). */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x3c620000UL);
	put32(text + 4, 0x38630000UL);
	put32(text + 8, 0x48000001UL);
	put32(text + 12, 0x60000000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_GOT_TLSGD16_HA, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_GOT_TLSGD16_LO, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_REL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLSGD, test.tv0, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	free(facts);
	free_object(&test);
}

/*
 * A general-dynamic sequence that ends exactly at the end of the section is whole: the call is the second to last
 * word and its nop the last (the section is TEXT_SIZE bytes, the call at TEXT_SIZE - 8).
 */
static void
test_general_dynamic_at_end(void)
{
	unsigned char text[TEXT_SIZE];
	struct test_object test;
	struct output_facts *facts;
	const unsigned char *code;

	/* The call and its nop at the end, and the two instructions before them anywhere. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x3c620000UL);
	put32(text + 4, 0x38630000UL);
	put32(text + TEXT_SIZE - 8U, 0x48000001UL);
	put32(text + TEXT_SIZE - 4U, 0x60000000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_GOT_TLSGD16_HA, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_GOT_TLSGD16_LO, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 8U, ZC_R_PPC64_TLSGD, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 8U, ZC_R_PPC64_REL24, test.get_addr, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The first two words are the nop and addis r3, r13, 0, the last two the nop and addi r3, r3, 0x9000. */
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get32(code + 0), 0x60000000UL);
	CHECK_U64(get32(code + 4), 0x3c6d0000UL);
	CHECK_U64(get32(code + TEXT_SIZE - 8U), 0x60000000UL);
	CHECK_U64(get32(code + TEXT_SIZE - 4U), 0x38639000UL);
	free(facts);
	free_object(&test);
}

/*
 * The local-dynamic sequence becomes local-exec, with the offsets counted from the base 0x1000 above the pointer.
 *
 *    0  3c 62 00 00   addis 3, 2, 0     [GOT_TLSLD16_HA tv0 at 2]
 *    4  38 63 00 00   addi 3, 3, 0      [GOT_TLSLD16_LO tv0 at 6]
 *    8  48 00 00 01   bl                [TLSLD tv0 at 8, REL24 __tls_get_addr at 8]
 *   12  60 00 00 00   nop
 *   16  3c 63 00 00   addis 3, 3, 0     [DTPREL16_HA tbfar at 18]
 *   20  38 63 00 00   addi 3, 3, 0      [DTPREL16_LO tbfar at 22]
 * becomes nop; addis 3, 13, 0; nop; addi 3, 3, 0x1000; then the two halves of tbfar's dynamic offset 0x8010, 1 and
 * 0x8010: 0x1000 + 0x10000 - 0x7ff0 = 0x9010, the offset of tbfar from the pointer.
 */
static void
test_local_dynamic(void)
{
	static const unsigned char expected[24] = {
		0x60, 0x00, 0x00, 0x00, 0x3c, 0x6d, 0x00, 0x00, 0x60, 0x00, 0x00, 0x00, 0x38, 0x63, 0x10, 0x00,
		0x3c, 0x63, 0x00, 0x01, 0x38, 0x63, 0x80, 0x10
	};
	unsigned char text[24];
	struct test_object test;
	struct output_facts *facts;

	/* The sequence and the two halves after it. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x3c620000UL);
	put32(text + 4, 0x38630000UL);
	put32(text + 8, 0x48000001UL);
	put32(text + 12, 0x60000000UL);
	put32(text + 16, 0x3c630000UL);
	put32(text + 20, 0x38630000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_GOT_TLSLD16_HA, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_GOT_TLSLD16_LO, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLSLD, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_REL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 18, ZC_R_PPC64_DTPREL16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC64_DTPREL16_LO, test.tbfar, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	check_template(facts);
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->has_got, 0);
	free(facts);
	free_object(&test);
}

/*
 * The initial-exec sequence becomes local-exec.
 *
 *    0  3d 22 00 00   addis 9, 2, 0     [GOT_TPREL16_HA tbfar at 2]
 *    4  e9 29 00 00   ld 9, 0(9)        [GOT_TPREL16_LO_DS tbfar at 6]
 *    8  7c 69 6a 14   add 3, 9, 13      [TLS tbfar at 8]
 * becomes nop; addis 9, 13, 1 (3d 2d 00 01); addi 3, 9, 0x9010 (38 69 90 10).
 */
static void
test_initial_exec(void)
{
	static const unsigned char expected[12] = {
		0x60, 0x00, 0x00, 0x00, 0x3d, 0x2d, 0x00, 0x01, 0x38, 0x69, 0x90, 0x10
	};
	unsigned char text[12];
	struct test_object test;
	struct output_facts *facts;

	/* The sequence. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x3d220000UL);
	put32(text + 4, 0xe9290000UL);
	put32(text + 8, 0x7c696a14UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_GOT_TPREL16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_GOT_TPREL16_LO_DS, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLS, test.tbfar, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	check_template(facts);
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->has_got, 0);
	free(facts);
	free_object(&test);
}

/*
 * The instruction after "x@tls" in the initial-exec sequence is an add, or an indexed load or store whose index is
 * the thread pointer; it becomes the same operation with the low half of the offset (tbfar, 0x9010) as its
 * displacement, the data register and the base kept.  The words are the encodings of the assembler
 * (llvm-mc, powerpc64) of the instructions named, with r4 the data register, r9 the base and r13 the index.
 */
static void
test_initial_exec_forms(void)
{
	static const struct {
		uint32_t before;
		uint32_t after;
		int is_ds;
	} forms[15] = {
		{ 0x7c896a14UL, 0x38899010UL, 0 },	/* add 4, 9, 13 -> addi 4, 9, 0x9010 */
		{ 0x7c8968aeUL, 0x88899010UL, 0 },	/* lbzx -> lbz */
		{ 0x7c896a2eUL, 0xa0899010UL, 0 },	/* lhzx -> lhz */
		{ 0x7c89682eUL, 0x80899010UL, 0 },	/* lwzx -> lwz */
		{ 0x7c896aaeUL, 0xa8899010UL, 0 },	/* lhax -> lha */
		{ 0x7c8969aeUL, 0x98899010UL, 0 },	/* stbx -> stb */
		{ 0x7c896b2eUL, 0xb0899010UL, 0 },	/* sthx -> sth */
		{ 0x7c89692eUL, 0x90899010UL, 0 },	/* stwx -> stw */
		{ 0x7c896c2eUL, 0xc0899010UL, 0 },	/* lfsx -> lfs */
		{ 0x7c896caeUL, 0xc8899010UL, 0 },	/* lfdx -> lfd */
		{ 0x7c896d2eUL, 0xd0899010UL, 0 },	/* stfsx -> stfs */
		{ 0x7c896daeUL, 0xd8899010UL, 0 },	/* stfdx -> stfd */
		{ 0x7c896aaaUL, 0xe8899012UL, 1 },	/* lwax -> lwa (the DS form keeps the extended opcode 2) */
		{ 0x7c89682aUL, 0xe8899010UL, 1 },	/* ldx -> ld */
		{ 0x7c89692aUL, 0xf8899010UL, 1 }	/* stdx -> std */
	};
	unsigned char text[60];
	struct test_object test;
	struct output_facts *facts;
	unsigned index;

	/* One instruction per form, each with its own TLS relocation. */
	memset(text, 0, sizeof(text));
	for (index = 0; index < 15U; index++)
		put32(text + 4U * index, forms[index].before);
	make_object(&test, text, sizeof(text));
	for (index = 0; index < 15U; index++)
		zc_obj_add_reloc(test.object, test.text, 4U * index, ZC_R_PPC64_TLS, test.tbfar, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	for (index = 0; index < 15U; index++)
		CHECK_U64(get32(facts->bytes + TEXT_OFFSET + 4U * index), forms[index].after);
	free(facts);
	free_object(&test);
}

/* The sequences that are not the compilers' are refused with the reason, and the sequences' symbols are checked. */
static void
test_sequences_refused(void)
{
	unsigned char text[32];
	struct test_object test;

	/* The first instruction of the sequence is not an addis from r2: here lis 3, 0 (addis 3, 0, 0). */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x3c600000UL);
	put32(text + 4, 0x38630000UL);
	put32(text + 8, 0x48000001UL);
	put32(text + 12, 0x60000000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC64_GOT_TLSGD16_HA, test.tbfar, 0);
	link_refused(&test, "is not addis");
	free_object(&test);

	/* The second is not an addi into r3: here addi 4, 3, 0. */
	put32(text + 0, 0x3c620000UL);
	put32(text + 4, 0x38830000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_GOT_TLSGD16_LO, test.tbfar, 0);
	link_refused(&test, "is not addi %r3");
	free_object(&test);

	/* The word after the call is not a nop. */
	put32(text + 4, 0x38630000UL);
	put32(text + 12, 0x38630000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLSGD, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_REL24, test.get_addr, 0);
	link_refused(&test, "no nop after the call");
	free_object(&test);

	/* The call is to another function. */
	put32(text + 12, 0x60000000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLSGD, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_REL24, test.other_function, 0);
	link_refused(&test, "the call is not to __tls_get_addr");
	free_object(&test);

	/* The call has no relocation of its own. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLSGD, test.tbfar, 0);
	link_refused(&test, "the call has no relocation");
	free_object(&test);

	/* The marker has an addend. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLSGD, test.tbfar, 4);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_REL24, test.get_addr, 0);
	link_refused(&test, "unexpected addend");
	free_object(&test);

	/* The call and the nop after it do not fit the section. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 4U, ZC_R_PPC64_TLSGD, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 4U, ZC_R_PPC64_REL24, test.get_addr, 0);
	link_refused(&test, "does not fit in the section");
	free_object(&test);

	/* The call is not word aligned (the form of the position-independent code model). */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 9, ZC_R_PPC64_TLSGD, test.tbfar, 0);
	link_refused(&test, "not word aligned");
	free_object(&test);

	/* The marker's symbol is not thread-local, and a symbol of another output is not defined here. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLSGD, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_REL24, test.get_addr, 0);
	link_refused(&test, "which is not thread-local");
	free_object(&test);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLSGD, test.ext_tls, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_REL24, test.get_addr, 0);
	link_refused(&test, "not defined in this output");
	free_object(&test);

	/* The load of the slot in an initial-exec sequence is not an ld: here lwz 9, 0(9). */
	put32(text + 4, 0x81290000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC64_GOT_TPREL16_LO_DS, test.tbfar, 0);
	link_refused(&test, "is not ld");
	free_object(&test);

	/* The instruction after x@tls is neither an add nor an indexed load or store: here lwzux 3, 9, 13 (extended opcode 55). */
	put32(text + 8, 0x7c69686eUL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC64_TLS, test.tbfar, 0);
	link_refused(&test, "unrecognized instruction for the initial-exec");
	free_object(&test);

	/* The instruction is not word aligned. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 9, ZC_R_PPC64_TLS, test.tbfar, 0);
	link_refused(&test, "not word aligned");
	free_object(&test);
}

/*
 * A program made by the tools: the start-up code finds the TOC from its own address as the tree's does, calls a
 * function with a local entry point, and the linker checks every field.
 *
 * The source, where the code starts at 0x100401000:
 *    0  bcl 20, 31, 1f
 *    4  1: mflr 2
 *    8  addis 2, 2, (.TOC.-1b)@ha     the field at 10, addend 6 from the label's place... the assembler puts the
 *   12  addi 2, 2, (.TOC.-1b)@l        distance label to field into the addend: 6 and 10
 *   16  bl callee                      the callee has a local entry point 8 bytes in: its field is callee + 8 - place
 *   20  nop
 *   24  b .                            (a branch to itself, the end of the program)
 *   32  callee: (aligned to 16)  addis 2, 12, 0 ; addi 2, 2, 0 ; blr
 */
static void
test_program(void)
{
	static const char source[] =
		"\t.abiversion 2\n"
		"\t.text\n"
		"\t.globl _start\n"
		"\t.type _start, @function\n"
		"_start:\n"
		"\tbcl 20, 31, 1f\n"
		"1:\tmflr %r2\n"
		"\taddis %r2, %r2, (.TOC.-1b)@ha\n"
		"\taddi %r2, %r2, (.TOC.-1b)@l\n"
		"\tbl callee\n"
		"\tnop\n"
		"2:\tb 2b\n"
		"\t.balign 16\n"
		"\t.globl callee\n"
		"\t.type callee, @function\n"
		"callee:\n"
		"\taddis %r2, %r12, 0\n"
		"\taddi %r2, %r2, 0\n"
		"\t.localentry callee, 8\n"
		"\tblr\n";
	char assembly[256];
	char object[256];
	char output[256];
	char arguments[1024];
	const char *binary;
	char command[2048];
	struct output_facts *facts;
	const unsigned char *code;
	uint64_t toc;
	uint64_t label;
	int status;

	/* The assembler makes the object, and the linker the static executable. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;
	file_path(assembly, sizeof(assembly), "prog.s");
	file_path(object, sizeof(object), "prog.o");
	file_path(output, sizeof(output), "prog.out");
	status = zc_file_write(assembly, source, strlen(source), 0644);
	CHECK_I64(status, 0);
	sprintf(arguments, "--target=ppc64 '%s' -o '%s'", assembly, object);
	CHECK(strlen(binary) + strlen(arguments) + 32U < sizeof(command));
	sprintf(command, "'%s/as' %s > /dev/null 2>&1", binary, arguments);
	status = system(command);
	CHECK_I64(status, 0);
	sprintf(arguments, "-m elf64ppc -static -o '%s' '%s'", output, object);
	sprintf(command, "'%s/ld' %s > /dev/null 2>&1", binary, arguments);
	status = system(command);
	CHECK_I64(status, 0);

	/* The facts of the output. */
	facts = zc_xmalloc(sizeof(*facts));
	facts->length = read_file(output, facts->bytes);
	CHECK(facts->length > TEXT_OFFSET + 48U);
	if (facts->length > TEXT_OFFSET + 48U) {
		read_facts(facts);
		CHECK_U64(facts->text_address, TEXT_ADDRESS);
		CHECK_U64(facts->has_got, 1);
		toc = facts->got_address + 0x8000U;
		label = TEXT_ADDRESS + 4U;
		code = facts->bytes + TEXT_OFFSET;

		/* The start-up code's own words stay (bcl, mflr), and the two halves count from the label to the TOC base. */
		CHECK_U64(get32(code + 0), 0x429f0005UL);
		CHECK_U64(get32(code + 4), 0x7c4802a6UL);
		CHECK_U64(get32(code + 8), 0x3c420000UL | ha16(toc - label));
		CHECK_U64(get32(code + 12), 0x38420000UL | lo16(toc - label));

		/* The call goes to the callee's local entry point, 8 bytes past its address (0x20 into the text). */
		CHECK_U64(get32(code + 16), 0x48000001UL | (uint32_t)((0x20U + 8U - 16U) & 0x03fffffcU));
		CHECK_U64(get32(code + 20), 0x60000000UL);
		CHECK_U64(get32(code + 24), 0x48000000UL);
	}
	free(facts);
	remove(assembly);
	remove(object);
	remove(output);
}

/*
 * Compiles IR text to an object of the 64-bit target: the instruction selection makes assembly text, and the
 * assembler makes the object.  shared is what the driver tells the module for code that may go into a shared object.
 */
static void
compile_ir_object(
	const char *ir_text,
	int shared,
	struct zc_obj *object)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf assembly;
	int status;

	/* Reads the module. */
	zc_diag_init(&diag, "test_ld_p64", NULL);
	ir_module_init(&module, &zc_target_ppc64, &diag);
	status = ir_parse(ir_text, strlen(ir_text), "case.ir", &module);
	CHECK_I64(status, 0);

	/* Compiles it to assembly text and assembles that. */
	zc_buf_init(&assembly);
	zc_obj_init(object, &zc_target_ppc64);
	if (status == 0) {
		module.may_be_shared = shared;
		status = cg_compile(&module, 0, &assembly, &diag);
		CHECK_I64(status, 0);
	}

	if (status == 0) {
		status = as_assemble("case.s", (const char *)assembly.data, assembly.length, &zc_target_ppc64, object, &diag);
		CHECK_I64(status, 0);
	}

	zc_buf_free(&assembly);
	ir_module_free(&module);
}

/*
 * Links one or two objects as a static executable: the linker's status, with the output read into facts and the
 * diagnostics into text.  second may be NULL.
 */
static int
link_two_objects(
	struct zc_obj *first,
	struct zc_obj *second,
	struct output_facts *facts,
	char *text,
	size_t text_size)
{
	struct lk_options options;
	struct lk_input inputs[2];
	struct zc_diag diag;
	FILE *log;
	char output[256];
	size_t count;
	int status;

	/* The real relocation part of the target, the executable kind. */
	lk_options_init(&options, &zc_target_ppc64);
	options.kind = LK_OUTPUT_EXEC;
	file_path(output, sizeof(output), "isel-out");
	options.output = output;
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = first;
	inputs[0].name = "first.o";
	count = 1;
	if (second != NULL) {
		inputs[1].object = second;
		inputs[1].name = "second.o";
		count = 2;
	}

	/* The link, with its diagnostics kept. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ld_p64", log);
	status = lk_link(&options, inputs, count, &diag);
	diag_text(log, text, text_size);
	fclose(log);

	/* The output, when there is one. */
	facts->length = read_file(output, facts->bytes);
	if (facts->length != 0)
		read_facts(facts);

	remove(output);
	return status;
}

/* The register a word of an instruction names in its first field (RT or RS). */
static uint32_t
field_rt(
	uint32_t word)
{
	return (word >> 21) & 31U;
}

/* The register a word of an instruction names in its second field (RA). */
static uint32_t
field_ra(
	uint32_t word)
{
	return (word >> 16) & 31U;
}

/* The word of addis rt, ra, immediate and of addi rt, ra, immediate with the register fields left out. */
#define ADDIS_WORD(ra, immediate)	(0x3c000000UL | ((uint32_t)(ra) << 16) | (uint32_t)(immediate))
#define ADDI_WORD(ra, immediate)	(0x38000000UL | ((uint32_t)(ra) << 16) | (uint32_t)(immediate))

/* The instruction word of nop (ori 0, 0, 0), which the linker's rewrite leaves where it removes an instruction. */
#define NOP		0x60000000UL

/* The registers the sequences name: the thread pointer r13 and r3, in which the dynamic model finds the address. */
#define THREAD_POINTER	13U
#define R3		3U

/*
 * The modules of the sequence tests: a 0xf000-byte pad before the variable, so that the variable is 0xf000 into the
 * template, which is 0x8000 from the thread pointer, where the sign of the low half and the adjustment of the high
 * half both show.  The function _start returns the address of the variable plus 8.
 */
static const char link_pad_and_variable[] =
	"object $pad size 61440 align 16 global tls zero\n"
	"object $t size 16 align 16 global tls zero\n";
static const char link_function_local[] =
	"func $_start global () -> i64 {\n"
	"b0:\n"
	"  v1 = globaladdr $t+8\n"
	"  ret v1\n"
	"}\n";
static const char link_function_external[] =
	"declare object $t tls\n"
	"func $_start global () -> i64 {\n"
	"b0:\n"
	"  v1 = globaladdr $t+8\n"
	"  ret v1\n"
	"}\n";

/*
 * Compiles a function for one model and links it, then returns the words of its code.
 *
 * external makes the variable another object's, so that the compiled function uses the initial-exec sequence (the
 * other object holds the pad and the variable); shared makes it the general-dynamic sequence.
 */
static struct output_facts *
link_isel_function(
	int external,
	int shared)
{
	struct zc_obj first;
	struct zc_obj second;
	struct output_facts *facts;
	char ir_text[1024];
	char text[1024];
	int status;

	/* The function, and the pad and variable in the same module or in another. */
	if (external) {
		compile_ir_object(link_function_external, shared, &first);
		compile_ir_object(link_pad_and_variable, 0, &second);
	} else {
		strcpy(ir_text, link_pad_and_variable);
		strcat(ir_text, link_function_local);
		compile_ir_object(ir_text, shared, &first);
	}

	/* The link is clean and makes a file with the code at the start of the text. */
	facts = zc_xmalloc(sizeof(*facts));
	status = link_two_objects(&first, external ? &second : NULL, facts, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "");
	CHECK(facts->length > TEXT_OFFSET + 64U);
	CHECK_U64(facts->text_address, TEXT_ADDRESS);
	zc_obj_free(&first);
	if (external)
		zc_obj_free(&second);

	return facts;
}

/*
 * The sequences the instruction selection makes, linked as a static executable: local-exec is left as it is with the
 * value of the offset filled in, and general-dynamic and initial-exec are rewritten to local-exec.
 *
 * The variable is 0xf000 into the template, so its offset from the thread pointer is 0xf000 - 0x7000 = 0x8000 ([ELFV2]
 * 3.7.4 and the bias of this system's thread pointer), and the function adds 8 to the address.  The halves are worked
 * out from the definition: high 1 (0x8000 adjusted), low 0x8000 (negative as a half, so the high half is raised).
 *
 * Local-exec, after the 8 bytes of the entry that sets r2: addis rd, r13, 1; addi rd, rd, 0x8008 (the addend is part
 * of the value: 0x8008 has high half 1 and low half 0x8008).
 * Initial-exec: nop (the addis of the table's address); addis rt, r13, 1 (the load, rewritten); addi rd, rt, 0x8000 (the
 * add of r13, rewritten); addi rd, rd, 8.
 * General-dynamic: nop (addis r3, r2); addis r3, r13, 1 (the addi); nop (the call); addi r3, r3, 0x8000 (the nop after
 * the call), then mr rd, r3 and addi rd, rd, 8, with no call left.
 */
static void
test_isel_static_link(void)
{
	struct output_facts *facts;
	const unsigned char *code;
	uint32_t words[64];
	uint32_t word_count;
	uint32_t index;
	uint32_t found;
	uint32_t next;
	uint32_t matches;
	uint32_t destination;
	uint32_t table;
	uint64_t offset;

	/* The offset of the variable from the thread pointer, and its two halves, worked from the definitions. */
	offset = 0xf000U - 0x7000U;
	CHECK_U64(ha16(offset), 1);
	CHECK_U64(lo16(offset), 0x8000U);
	CHECK_U64(ha16(offset + 8U), 1);
	CHECK_U64(lo16(offset + 8U), 0x8008U);

	/* Local-exec: the two instructions of the function, with the high half and the low half of the offset plus the addend. */
	facts = link_isel_function(0, 0);
	code = facts->bytes + TEXT_OFFSET;
	for (index = 0; index < 64U; index++)
		words[index] = get32(code + 4U * index);

	CHECK_U64(words[2] & 0xfc1fffffUL, ADDIS_WORD(THREAD_POINTER, ha16(offset + 8U)));
	destination = field_rt(words[2]);
	CHECK_U64(words[3], ADDI_WORD(destination, lo16(offset + 8U)) | (destination << 21));
	free(facts);

	/* Initial-exec: the word of the table is not read, the thread pointer is added by the high half and the low half. */
	facts = link_isel_function(1, 0);
	code = facts->bytes + TEXT_OFFSET;
	for (index = 0; index < 64U; index++)
		words[index] = get32(code + 4U * index);

	CHECK_U64(words[2], NOP);
	CHECK_U64(words[3] & 0xfc1fffffUL, ADDIS_WORD(THREAD_POINTER, ha16(offset)));
	table = field_rt(words[3]);
	CHECK_U64(words[4] & 0xfc00ffffUL, ADDI_WORD(0, lo16(offset)));
	CHECK_U64(field_ra(words[4]), table);
	destination = field_rt(words[4]);
	CHECK_U64(words[5], ADDI_WORD(destination, 8) | (destination << 21));
	free(facts);

	/* General-dynamic: the four words of the sequence are rewritten and no call is left in the function. */
	facts = link_isel_function(0, 1);
	code = facts->bytes + TEXT_OFFSET;
	word_count = 64U;
	for (index = 0; index < word_count; index++)
		words[index] = get32(code + 4U * index);

	matches = 0;
	found = 0;
	for (index = 0; index + 4U <= word_count; index++) {
		if (words[index] != NOP)
			continue;

		if (words[index + 1] != (ADDIS_WORD(THREAD_POINTER, ha16(offset)) | (R3 << 21)))
			continue;

		if (words[index + 2] != NOP)
			continue;

		if (words[index + 3] != (ADDI_WORD(R3, lo16(offset)) | (R3 << 21)))
			continue;

		matches++;
		found = index;
	}

	CHECK_U64(matches, 1);
	if (matches == 1) {
		/* The offset is added to r3 in place, or the result is first copied from r3 into another register and the offset added there. */
		destination = R3;
		next = found + 4U;
		if (words[next] != (ADDI_WORD(R3, 8) | (R3 << 21))) {
			CHECK_U64(words[next] & 0xffe0ffffUL, 0x7c601b78UL);
			destination = field_ra(words[next]);
			next++;
			CHECK_U64(words[next], ADDI_WORD(destination, 8) | (destination << 21));
		}
	}

	/* No word of the function is a call (a branch with the link bit). */
	for (index = 0; index < word_count; index++) {
		if ((words[index] >> 26) == 18U)
			CHECK_U64(words[index] & 1U, 0);
	}

	free(facts);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_toc();
	test_toc_base();
	test_no_table();
	test_toc_refused();
	test_toc_other_cpu();
	test_local_entry();
	test_tls_offsets();
	test_tls_refused();
	test_general_dynamic();
	test_general_dynamic_reversed();
	test_general_dynamic_at_end();
	test_local_dynamic();
	test_initial_exec();
	test_initial_exec_forms();
	test_sequences_refused();
	test_program();
	test_isel_static_link();

	/* The summary line the runner reads. */
	status = check_report("test_ld_p64");
	return status;
}
