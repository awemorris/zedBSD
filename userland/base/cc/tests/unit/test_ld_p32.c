/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the 32-bit PowerPC relocations of the linker in a static executable: the types the core
 * computes, the types that read the symbol's slot in the global offset table, the thread-local offsets, and the
 * three thread-local sequences rewritten to local-exec.
 *
 * The objects are made in memory, so the bytes around each field are the ones the test chooses.  The expected
 * words are worked out by hand from the ABI formulas ([PPC32ABI] 4.13 and 4.15) and the instruction forms of the
 * Power ISA, with the layout facts they depend on (where .got, .data and the thread-local template are) read back
 * from the output file's headers.  The thread-local template is a 16-byte .tdata and a 0x20000-byte .tbss, both
 * aligned to 16, and the thread pointer is 0x7000 bytes past its start (variant I), so a symbol's offset from the
 * thread pointer is its place in the template less 0x7000: tv0 -0x7000, tv8 -0x6ff8, tb0 -0x6ff0 and tbfar (0x10000
 * into .tbss) +0x9010.  The base the local-dynamic rewrite leaves is 0x1000 above the thread pointer.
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

/* The most bytes of an output file or a diagnostic these tests keep. */
#define FILE_MAX 0x40000U

/* The address of the first byte of .text in a static link: the target's base and one page. */
#define TEXT_ADDRESS 0x40401000UL

/* The file offset of .text in the output. */
#define TEXT_OFFSET 0x1000U

/* The bytes of the .text of the test objects: room for every sequence the tests lay out. */
#define TEXT_SIZE 0x200U

/* The size of the thread-local .tbss, and the offset of tbfar in it. */
#define TBSS_SIZE 0x20000U
#define TBFAR 0x10000U

/* The instruction words the sequences are made of. */
#define NOP 0x60000000UL
#define BL 0x48000001UL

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
	uint32_t abs_7fff;	/* an absolute symbol, 0x00007fff */
	uint32_t abs_8000;	/* an absolute symbol, 0x00008000 */
	uint32_t dv;		/* the first 8 bytes of .data */
	uint32_t tv0;		/* a thread-local symbol at the start of .tdata */
	uint32_t tv8;		/* a thread-local symbol 8 bytes into .tdata */
	uint32_t tb0;		/* a thread-local symbol at the start of .tbss */
	uint32_t tbfar;		/* a thread-local symbol 0x10000 bytes into .tbss */
	uint32_t tsec;		/* the symbol of the section .tdata */
	uint32_t ext_tls;	/* an undefined thread-local symbol */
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
	sprintf(path, "%s/zcc-ldp32-%lu-%s", directory, (unsigned long)getpid(), tag);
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
static uint32_t
get_be(
	const unsigned char *bytes,
	unsigned size)
{
	uint32_t value;
	unsigned index;

	/* Most significant byte first. */
	value = 0;
	for (index = 0; index < size; index++)
		value = (value << 8) | (uint32_t)bytes[index];
	return value;
}

/* Reads a big-endian 32-bit word. */
static uint32_t
get32(
	const unsigned char *bytes)
{
	return get_be(bytes, 4);
}

/* Reads a big-endian 16-bit half-word. */
static uint32_t
get16(
	const unsigned char *bytes)
{
	return get_be(bytes, 2);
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
 * half, gives back the value.  Worked here from the definition (add 0x8000, take bits 16 to 31) apart from the
 * code under test.
 */
static uint32_t
ha16(
	uint32_t value)
{
	return ((value + 0x8000UL) >> 16) & 0xffffU;
}

/* The low half of a value: bits 0 to 15. */
static uint32_t
lo16(
	uint32_t value)
{
	return value & 0xffffU;
}

/*
 * Reads the section and program headers of an ELF32 big-endian file into facts.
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
	uint32_t section_offset;
	uint32_t program_offset;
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
	CHECK(facts->length > 52U);
	if (facts->length <= 52U)
		return;
	program_offset = get_be(bytes + 28, 4);
	section_offset = get_be(bytes + 32, 4);
	program_size = get16(bytes + 42);
	program_count = get16(bytes + 44);
	section_size = get16(bytes + 46);
	section_count = get16(bytes + 48);
	string_index = get16(bytes + 50);
	CHECK((uint64_t)section_offset + (uint64_t)section_count * section_size <= facts->length);
	if ((uint64_t)section_offset + (uint64_t)section_count * section_size > facts->length)
		return;

	/* The names of the sections. */
	header = bytes + section_offset + (uint64_t)string_index * section_size;
	names = bytes + get_be(header + 16, 4);

	/* The sections the expectations need (an Elf32_Shdr has the address at 12, the offset at 16 and the size at 20). */
	for (index = 1; index < section_count; index++) {
		header = bytes + section_offset + (uint64_t)index * section_size;
		name = (const char *)names + get32(header);
		if (strcmp(name, ".text") == 0)
			facts->text_address = get_be(header + 12, 4);
		if (strcmp(name, ".got") == 0) {
			facts->has_got = 1;
			facts->got_address = get_be(header + 12, 4);
			facts->got_offset = get_be(header + 16, 4);
			facts->got_size = get_be(header + 20, 4);
		}
		if (strcmp(name, ".data") == 0)
			facts->data_address = get_be(header + 12, 4);
		if (strcmp(name, ".tdata") == 0)
			facts->tdata_address = get_be(header + 12, 4);
		if (strcmp(name, ".tbss") == 0)
			facts->tbss_address = get_be(header + 12, 4);
	}

	/* The thread-local segment (an Elf32_Phdr has the address at 8, the memory size at 20 and the alignment at 28). */
	for (index = 0; index < program_count; index++) {
		header = bytes + program_offset + (uint64_t)index * program_size;
		if (get32(header) != ZC_PT_TLS)
			continue;
		facts->tls_address = get_be(header + 8, 4);
		facts->tls_memory_size = get_be(header + 20, 4);
		facts->tls_align = get_be(header + 28, 4);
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
	zc_obj_init(test->object, &zc_target_ppc32);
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
	test->abs_7fff = zc_obj_add_symbol(test->object, "abs_7fff", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x7fffUL, 0);
	test->abs_8000 = zc_obj_add_symbol(test->object, "abs_8000", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x8000UL, 0);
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
 * Links the test object as an executable of the kind given.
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
	lk_options_init(&options, &zc_target_ppc32);
	options.kind = kind;
	file_path(output, sizeof(output), "out");
	options.output = output;
	memset(&input, 0, sizeof(input));
	input.object = test->object;
	input.name = "in-memory.o";

	/* The link, with its diagnostics kept. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ld_p32", log);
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

/* Links the test object and checks that it succeeds. */
static void
link_succeeds(
	struct test_object *test)
{
	struct output_facts *facts;

	/* The facts are large, so they are on the heap. */
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(test, facts);
	free(facts);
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
 * The types the core computes, with the values on both sides of the carry of the high half.
 *
 * Worked by hand (abs_7fff 0x7fff, abs_8000 0x8000, abs_a 0x12345678, _start the text's address T; a field's place is
 * T plus its offset, and every word starts as 0xaaaaaaaa):
 *    0  ADDR32       abs_a + 0x10      = 0x12345688
 *    4  ADDR16_LO    abs_7fff          = 0x7fff
 *    6  ADDR16_HA    abs_7fff          = (0x7fff + 0x8000) >> 16 = 0
 *    8  ADDR16_LO    abs_8000          = 0x8000
 *   10  ADDR16_HA    abs_8000          = 0x10000 >> 16 = 1
 *   12  ADDR16_HI    abs_a             = 0x1234
 *   14  ADDR16_HA    abs_a             = (0x12345678 + 0x8000) >> 16 = 0x1234 (the low half is below 0x8000)
 *   16  ADDR16       abs_7fff          = 0x7fff
 *   20  REL32        _start + 8        = T + 8 - (T + 20) = -12
 *   24  REL24        _start            = -24; the word keeps its other bits: 0xa8000002 | 0x03ffffe8 = 0xabffffea
 *   28  PLTREL24     _start            = -28 (a static link has no PLT): 0xa8000002 | 0x03ffffe4 = 0xabffffe6
 *   32  REL14        _start            = -32; the word keeps 0xaaaa0002: 0xaaaa0002 | 0xffe0 = 0xaaaaffe2
 *   36  REL16_HA     _start + 0x8000   = 0x8000 - 36 = 0x7fdc, ha 0
 *   38  REL16_LO     _start + 0x8000   = 0x8000 - 38 = 0x7fda
 *  TEXT_SIZE - 2  ADDR16_LO  abs_7fff  = 0x7fff (the last two bytes of the section)
 */
static void
test_types(void)
{
	struct test_object test;
	struct output_facts *facts;
	unsigned char text[48];
	const unsigned char *code;

	/* Words whose other bits are 0xaa, so a field written over the wrong bits shows. */
	memset(text, 0xaa, sizeof(text));
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_ADDR32, test.abs_a, 0x10);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_ADDR16_LO, test.abs_7fff, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC_ADDR16_HA, test.abs_7fff, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC_ADDR16_LO, test.abs_8000, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_ADDR16_HA, test.abs_8000, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_ADDR16_HI, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_PPC_ADDR16_HA, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_PPC_ADDR16, test.abs_7fff, 0);
	zc_obj_add_reloc(test.object, test.text, 20, ZC_R_PPC_REL32, test.start, 8);
	zc_obj_add_reloc(test.object, test.text, 24, ZC_R_PPC_REL24, test.start, 0);
	zc_obj_add_reloc(test.object, test.text, 28, ZC_R_PPC_PLTREL24, test.start, 0);
	zc_obj_add_reloc(test.object, test.text, 32, ZC_R_PPC_REL14, test.start, 0);
	zc_obj_add_reloc(test.object, test.text, 36, ZC_R_PPC_REL16_HA, test.start, 0x8000);
	zc_obj_add_reloc(test.object, test.text, 38, ZC_R_PPC_REL16_LO, test.start, 0x8000);
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 2U, ZC_R_PPC_ADDR16_LO, test.abs_7fff, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	code = facts->bytes + TEXT_OFFSET;

	/* Each field is as worked out. */
	CHECK_U64(get32(code + 0), 0x12345688UL);
	CHECK_U64(get16(code + 4), 0x7fff);
	CHECK_U64(get16(code + 6), 0);
	CHECK_U64(get16(code + 8), 0x8000);
	CHECK_U64(get16(code + 10), 1);
	CHECK_U64(get16(code + 12), 0x1234);
	CHECK_U64(get16(code + 14), 0x1234);
	CHECK_U64(get16(code + 16), 0x7fff);
	CHECK_U64(get32(code + 20), (uint32_t)(0U - 12U));

	/* A branch keeps the opcode and the link bit, and writes only its own field. */
	CHECK_U64(get32(code + 24), 0xabffffeaUL);
	CHECK_U64(get32(code + 28), 0xabffffe6UL);
	CHECK_U64(get32(code + 32), 0xaaaaffe2UL);

	/* The distance of a PC-relative half-word, in its high and low halves. */
	CHECK_U64(get16(code + 36), 0);
	CHECK_U64(get16(code + 38), 0x7fda);

	/* A half-word in the last two bytes of the section is inside it. */
	CHECK_U64(get16(code + TEXT_SIZE - 2U), 0x7fff);
	CHECK_U64(facts->has_got, 0);
	free(facts);
	free_object(&test);
}

/*
 * The types that read the symbol's slot in the global offset table.
 *
 * Worked by hand (the slots of .got are 4 bytes, dv's first and abs_a's second; the field is the slot's offset from
 * the start of .got, which is _GLOBAL_OFFSET_TABLE_):
 *    0  GOT16       dv       = 0
 *    2  GOT16_LO    abs_a    = 4
 *    4  GOT16_HA    abs_a    = ha(4) = 0
 *    6  GOT16_HI    abs_a    = 0
 *    8  GOT16       dv       = 0      (the second use of the same slot)
 *   10  ADDR16_LO  _GLOBAL_OFFSET_TABLE_ = lo(G)    (G the address of .got)
 *   12  ADDR16_HA  _GLOBAL_OFFSET_TABLE_ = ha(G)
 *   14  GOT16_HA   _start   = ha(8) = 0     (the symbol's own slot, the third: it is used by no other type)
 *   16  GOT16_HI   abs_7fff = 0             (the fourth slot, 12)
 * The slots hold the symbols' addresses.
 */
static void
test_got(void)
{
	struct test_object test;
	struct output_facts *facts;
	const unsigned char *code;
	uint32_t table;

	/* The relocations of the table above. */
	make_object(&test, NULL, 0);
	table = zc_obj_add_symbol(test.object, "_GLOBAL_OFFSET_TABLE_", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_GOT16, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT16_LO, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_GOT16_HA, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC_GOT16_HI, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC_GOT16, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_ADDR16_LO, table, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_ADDR16_HA, table, 0);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_PPC_GOT16_HA, test.start, 0);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_PPC_GOT16_HI, test.abs_7fff, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The table has the four slots (one for dv used twice), aligned to its slot size. */
	CHECK_U64(facts->has_got, 1);
	CHECK_U64(facts->got_size, 16);
	CHECK_U64(facts->got_address % 4U, 0);

	/* Each field is as worked out. */
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get16(code + 0), 0);
	CHECK_U64(get16(code + 2), 4);
	CHECK_U64(get16(code + 4), 0);
	CHECK_U64(get16(code + 6), 0);
	CHECK_U64(get16(code + 8), 0);
	CHECK_U64(get16(code + 10), lo16((uint32_t)facts->got_address));
	CHECK_U64(get16(code + 12), ha16((uint32_t)facts->got_address));
	CHECK_U64(get16(code + 14), 0);
	CHECK_U64(get16(code + 16), 0);

	/* The slots hold the symbols' addresses. */
	CHECK(facts->got_offset + 16U <= facts->length);
	CHECK_U64(get32(facts->bytes + facts->got_offset), facts->data_address);
	CHECK_U64(get32(facts->bytes + facts->got_offset + 4U), 0x12345678UL);
	CHECK_U64(get32(facts->bytes + facts->got_offset + 8U), TEXT_ADDRESS);
	CHECK_U64(get32(facts->bytes + facts->got_offset + 12U), 0x7fffUL);
	free(facts);
	free_object(&test);
}

/* An object that needs no table makes no .got; the types that cannot be made are refused with the reason. */
static void
test_got_refused(void)
{
	struct test_object test;
	struct output_facts *facts;

	/* One ordinary relocation makes no .got. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC_ADDR32, test.start, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	CHECK_U64(facts->has_got, 0);
	CHECK_U64(get32(facts->bytes + TEXT_OFFSET + 8U), TEXT_ADDRESS);
	free(facts);
	free_object(&test);

	/* A GOT type with an addend: the slot holds the symbol's address and no other. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT16, test.dv, 8);
	link_refused(&test, "with an addend is not supported");
	free_object(&test);

	/* A GOT type with no symbol. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT16, 0, 0);
	link_refused(&test, "needs a symbol");
	free_object(&test);

	/* A branch that cannot reach, and a half-word past the end of the section. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_REL24, test.abs_a, 0);
	link_refused(&test, "out of range");
	free_object(&test);
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 1U, ZC_R_PPC_ADDR16_LO, test.abs_a, 0);
	link_refused(&test, "extends past the end");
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
 *    8  DTPREL16         tv0           = -0x8000     = 0x8000
 *   10  DTPREL16_LO      tbfar         = 0x8010
 *   12  DTPREL16_HA      tbfar         = ha(0x8010) = 1
 *   14  DTPREL16_HI      tbfar         = 0
 *   16  TPREL16_LO       tv8 + 4       = -0x6ff4     = 0x900c
 *   18  TPREL16          section .tdata + 8 = -0x6ff8 = 0x9008
 *   20  TPREL16_HA       tb0 + 0x10    = -0x6fe0     = ha 0
 *   22  TPREL16_HA       tbfar + 0xeff0 = 0x18000   = ha 2
 *   24  DTPREL16_HA      tbfar + 0xeff0 = 0x17000   = ha 1 (the high halves of the two differ here)
 */
static void
test_tls_offsets(void)
{
	struct test_object test;
	struct output_facts *facts;
	const unsigned char *code;

	/* The relocations of the table above. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TPREL16, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_TPREL16_LO, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TPREL16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_PPC_TPREL16_HI, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC_DTPREL16, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_DTPREL16_LO, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_DTPREL16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_PPC_DTPREL16_HI, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_PPC_TPREL16_LO, test.tv8, 4);
	zc_obj_add_reloc(test.object, test.text, 18, ZC_R_PPC_TPREL16, test.tsec, 8);
	zc_obj_add_reloc(test.object, test.text, 20, ZC_R_PPC_TPREL16_HA, test.tb0, 0x10);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC_TPREL16_HA, test.tbfar, 0xeff0);
	zc_obj_add_reloc(test.object, test.text, 24, ZC_R_PPC_DTPREL16_HA, test.tbfar, 0xeff0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	check_template(facts);

	/* Each half-word is as worked out, and no table was made. */
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get16(code + 0), 0x9000);
	CHECK_U64(get16(code + 2), 0x9010);
	CHECK_U64(get16(code + 4), 1);
	CHECK_U64(get16(code + 6), 0);
	CHECK_U64(get16(code + 8), 0x8000);
	CHECK_U64(get16(code + 10), 0x8010);
	CHECK_U64(get16(code + 12), 1);
	CHECK_U64(get16(code + 14), 0);
	CHECK_U64(get16(code + 16), 0x900c);
	CHECK_U64(get16(code + 18), 0x9008);
	CHECK_U64(get16(code + 20), 0);
	CHECK_U64(get16(code + 22), 2);
	CHECK_U64(get16(code + 24), 1);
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
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TPREL16, test.tbfar, 0);
	link_refused(&test, "does not fit the field");
	free_object(&test);

	/* The dynamic offset of tbfar, +0x8010, does not fit either. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_DTPREL16, test.tbfar, 0);
	link_refused(&test, "does not fit the field");
	free_object(&test);

	/* A thread-local relocation against an ordinary symbol, and an ordinary one against a thread-local symbol. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TPREL16_HA, test.dv, 0);
	link_refused(&test, "which is not thread-local");
	free_object(&test);
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_ADDR32, test.tv0, 0);
	link_refused(&test, "against the thread-local symbol `tv0'");
	free_object(&test);

	/* A thread-local symbol that this output does not define. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TPREL16_HA, test.ext_tls, 0);
	link_refused(&test, "not defined in this output");
	free_object(&test);

	/* A thread-local relocation with no symbol. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TPREL16_HA, 0, 0);
	link_refused(&test, "thread-local relocation needs a symbol");
	free_object(&test);

	/* A half-word at the last byte of the section. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 1U, ZC_R_PPC_TPREL16_HA, test.tv0, 0);
	link_refused(&test, "extends past the end");
	free_object(&test);

	/* The types that only a dynamic linker makes, and the halves that no sequence uses. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_DTPMOD32, test.tv0, 0);
	link_refused(&test, "only by a dynamic linker");
	free_object(&test);
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TPREL32, test.tv0, 0);
	link_refused(&test, "thread-local relocation is not computed here");
	free_object(&test);
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSGD16_HI, test.tv0, 0);
	link_refused(&test, "thread-local relocation is not computed here");
	free_object(&test);
}

/*
 * The general-dynamic sequence becomes local-exec.
 *
 * Three sequences for tbfar (offset +0x9010, so the high half is 1 and the low half 0x9010) and one for tv8 (offset
 * -0x6ff8: the high half 0, the low half 0x9008), the forms the compiler writes:
 *    0  38 7f 00 00   addi 3, 31, 0     [GOT_TLSGD16 tv8 at 2]               small GOT
 *    4  48 00 00 01   bl                [TLSGD tv8 at 4, PLTREL24 __tls_get_addr at 4]
 *    8  3d 3e 00 00   addis 9, 30, 0    [GOT_TLSGD16_HA tbfar at 10]         large GOT
 *   12  38 69 00 00   addi 3, 9, 0      [GOT_TLSGD16_LO tbfar at 14]
 *   16  48 00 00 01   bl                [REL24 __tls_get_addr at 16, TLSGD tbfar at 16] (the pair the other way round)
 *   20  38 7f 00 00   addi 3, 31, 0     [GOT_TLSGD16 tbfar at 22]
 *   24  48 00 00 01   bl                [TLSGD tbfar at 24, REL24 __tls_get_addr at 24]
 * The first becomes addis 3, 2, 0 (3c 62 00 00); addi 3, 3, 0x9008 (38 63 90 08).  The others: nop (60 00 00 00);
 * addis 3, 2, 1 (3c 62 00 01); addi 3, 3, 0x9010 (38 63 90 10).  The call's relocation is not made, so there is no
 * reference to __tls_get_addr and no table.
 */
static void
test_general_dynamic(void)
{
	static const unsigned char expected[28] = {
		0x3c, 0x62, 0x00, 0x00, 0x38, 0x63, 0x90, 0x08,
		0x60, 0x00, 0x00, 0x00, 0x3c, 0x62, 0x00, 0x01, 0x38, 0x63, 0x90, 0x10,
		0x3c, 0x62, 0x00, 0x01, 0x38, 0x63, 0x90, 0x10
	};
	unsigned char text[28];
	struct test_object test;
	struct output_facts *facts;

	/* The sequences and the relocations at their fields. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x387f0000UL);
	put32(text + 4, BL);
	put32(text + 8, 0x3d3e0000UL);
	put32(text + 12, 0x38690000UL);
	put32(text + 16, BL);
	put32(text + 20, 0x387f0000UL);
	put32(text + 24, BL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSGD16, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_PLTREL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_GOT_TLSGD16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_PPC_GOT_TLSGD16_LO, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_PPC_REL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_PPC_TLSGD, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC_GOT_TLSGD16, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 24, ZC_R_PPC_TLSGD, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 24, ZC_R_PPC_REL24, test.get_addr, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The words are as worked out, and nothing reserved a table. */
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->has_got, 0);
	free(facts);
	free_object(&test);
}

/*
 * The local-dynamic sequence becomes local-exec, and the offsets after it count from the base it leaves.
 *
 * The base r3 is the thread pointer + 0x1000, so the DTPREL halves are the thread pointer offsets less 0x1000:
 *    0  38 7f 00 00   addi 3, 31, 0     [GOT_TLSLD16 tsec at 2]    -> addis 3, 2, 0   (3c 62 00 00)
 *    4  48 00 00 01   bl                [TLSLD tsec at 4, PLTREL24 __tls_get_addr at 4]  -> addi 3, 3, 0x1000 (38 63 10 00)
 *    8  3c 63 00 00   addis 3, 3, 0     [DTPREL16_HA tv8 at 10]   tv8 is -0x6ff8, DTPREL -0x7ff8: ha 0
 *   12  38 63 00 00   addi 3, 3, 0      [DTPREL16_LO tv8 at 14]   lo 0x8008
 *   16  80 03 00 00   lwz 0, 0(3)       [DTPREL16 tv0 at 18]      -0x8000 = 0x8000
 *   20  3d 3e 00 00   addis 9, 30, 0    [GOT_TLSLD16_HA tsec at 22]  -> nop
 *   24  38 69 00 00   addi 3, 9, 0      [GOT_TLSLD16_LO tsec at 26]  -> addis 3, 2, 0
 *   28  48 00 00 01   bl                [REL24 __tls_get_addr at 28, TLSLD tsec at 28]   -> addi 3, 3, 0x1000
 */
static void
test_local_dynamic(void)
{
	static const unsigned char expected[32] = {
		0x3c, 0x62, 0x00, 0x00, 0x38, 0x63, 0x10, 0x00,
		0x3c, 0x63, 0x00, 0x00, 0x38, 0x63, 0x80, 0x08,
		0x80, 0x03, 0x80, 0x00,
		0x60, 0x00, 0x00, 0x00, 0x3c, 0x62, 0x00, 0x00, 0x38, 0x63, 0x10, 0x00
	};
	unsigned char text[32];
	struct test_object test;
	struct output_facts *facts;

	/* The sequences and the relocations at their fields. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x387f0000UL);
	put32(text + 4, BL);
	put32(text + 8, 0x3c630000UL);
	put32(text + 12, 0x38630000UL);
	put32(text + 16, 0x80030000UL);
	put32(text + 20, 0x3d3e0000UL);
	put32(text + 24, 0x38690000UL);
	put32(text + 28, BL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSLD16, test.tsec, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSLD, test.tsec, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_PLTREL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_DTPREL16_HA, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_PPC_DTPREL16_LO, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 18, ZC_R_PPC_DTPREL16, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC_GOT_TLSLD16_HA, test.tsec, 0);
	zc_obj_add_reloc(test.object, test.text, 26, ZC_R_PPC_GOT_TLSLD16_LO, test.tsec, 0);
	zc_obj_add_reloc(test.object, test.text, 28, ZC_R_PPC_REL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 28, ZC_R_PPC_TLSLD, test.tsec, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The words are as worked out. */
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->has_got, 0);
	free(facts);
	free_object(&test);
}

/*
 * The local-dynamic group names the module, so its relocations need no thread-local symbol: one has none at all and
 * one names an ordinary symbol.
 *    0  38 7f 00 00   addi 3, 31, 0     [GOT_TLSLD16 none at 2]   -> addis 3, 2, 0   (3c 62 00 00)
 *    4  48 00 00 01   bl                [TLSLD none at 4, PLTREL24 __tls_get_addr at 4]  -> addi 3, 3, 0x1000 (38 63 10 00)
 *    8  38 7f 00 00   addi 3, 31, 0     [GOT_TLSLD16 dv at 10]    -> addis 3, 2, 0
 *   12  48 00 00 01   bl                [TLSLD dv at 12, PLTREL24 __tls_get_addr at 12]  -> addi 3, 3, 0x1000
 */
static void
test_local_dynamic_module(void)
{
	static const unsigned char expected[16] = {
		0x3c, 0x62, 0x00, 0x00, 0x38, 0x63, 0x10, 0x00, 0x3c, 0x62, 0x00, 0x00, 0x38, 0x63, 0x10, 0x00
	};
	unsigned char text[16];
	struct test_object test;
	struct output_facts *facts;

	/* The two sequences. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x387f0000UL);
	put32(text + 4, BL);
	put32(text + 8, 0x387f0000UL);
	put32(text + 12, BL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSLD16, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSLD, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_PLTREL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_GOT_TLSLD16, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_TLSLD, test.dv, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_PLTREL24, test.get_addr, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The words are as worked out. */
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	free(facts);
	free_object(&test);
}

/*
 * The initial-exec sequence becomes local-exec: the load of the slot becomes addis rt, 2, x@tprel@ha and the add of
 * the thread pointer becomes addi rt, ra, x@tprel@l, for tbfar (+0x9010: ha 1, lo 0x9010).
 *    0  81 3f 00 00   lwz 9, 0(31)      [GOT_TPREL16 tbfar at 2]   -> addis 9, 2, 1       (3d 22 00 01)
 *    4  7d 29 12 14   add 9, 9, 2       [TLS tbfar at 4]           -> addi 9, 9, 0x9010   (39 29 90 10)
 *    8  3d 3e 00 00   addis 9, 30, 0    [GOT_TPREL16_HA tbfar at 10] -> nop
 *   12  81 29 00 00   lwz 9, 0(9)       [GOT_TPREL16_LO tbfar at 14] -> addis 9, 2, 1
 *   16  7d 29 12 14   add 9, 9, 2       [TLS tbfar at 16]          -> addi 9, 9, 0x9010
 *   20  80 7f 00 00   lwz 3, 0(31)      [GOT_TPREL16 tv8 at 22]    -> addis 3, 2, 0       (3c 62 00 00)
 *   24  7c 63 12 14   add 3, 3, 2       [TLS tv8 at 24]            -> addi 3, 3, 0x9008   (38 63 90 08)
 * The slot is not made: there is no table.
 */
static void
test_initial_exec(void)
{
	static const unsigned char expected[28] = {
		0x3d, 0x22, 0x00, 0x01, 0x39, 0x29, 0x90, 0x10,
		0x60, 0x00, 0x00, 0x00, 0x3d, 0x22, 0x00, 0x01, 0x39, 0x29, 0x90, 0x10,
		0x3c, 0x62, 0x00, 0x00, 0x38, 0x63, 0x90, 0x08
	};
	unsigned char text[28];
	struct test_object test;
	struct output_facts *facts;

	/* The sequences and the relocations at their fields. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x813f0000UL);
	put32(text + 4, 0x7d291214UL);
	put32(text + 8, 0x3d3e0000UL);
	put32(text + 12, 0x81290000UL);
	put32(text + 16, 0x7d291214UL);
	put32(text + 20, 0x807f0000UL);
	put32(text + 24, 0x7c631214UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TPREL16, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLS, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_GOT_TPREL16_HA, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_PPC_GOT_TPREL16_LO, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_PPC_TLS, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC_GOT_TPREL16, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 24, ZC_R_PPC_TLS, test.tv8, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The words are as worked out, and no slot was made. */
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->has_got, 0);
	free(facts);
	free_object(&test);
}

/*
 * The indexed loads and stores that stand for the add of the thread pointer become the same operation on a
 * displacement.
 *
 * The indexed word is (31 << 26) | (RT << 21) | (RA << 16) | (2 << 11) | (XO << 1), with RT 10 and RA 9 here, so
 * 0x7d491000 + (XO << 1); the displacement form keeps RT and RA and has the primary opcode of the same operation
 * ([PEM32] the instruction forms), so the word is (opcode << 26) | 0x01490000 | the low half of tv8's offset
 * (-0x6ff8: 0x9008):
 *   lbzx  XO 87   0x7d4910ae -> lbz  34   0x89499008      stbx  XO 215  0x7d4911ae -> stb  38   0x99499008
 *   lhzx  XO 279  0x7d49122e -> lhz  40   0xa1499008      sthx  XO 407  0x7d49132e -> sth  44   0xb1499008
 *   lwzx  XO 23   0x7d49102e -> lwz  32   0x81499008      stwx  XO 151  0x7d49112e -> stw  36   0x91499008
 *   lhax  XO 343  0x7d4912ae -> lha  42   0xa9499008      add   XO 266  0x7d491214 -> addi 14   0x39499008
 *   lfsx  XO 535  0x7d49142e -> lfs  48   0xc1499008      stfsx XO 663  0x7d49152e -> stfs 52   0xd1499008
 *   lfdx  XO 599  0x7d4914ae -> lfd  50   0xc9499008      stfdx XO 727  0x7d4915ae -> stfd 54   0xd9499008
 */
static void
test_initial_exec_forms(void)
{
	static const uint32_t indexed[12] = {
		0x7d4910aeUL, 0x7d49122eUL, 0x7d49102eUL, 0x7d4912aeUL, 0x7d4911aeUL, 0x7d49132eUL,
		0x7d49112eUL, 0x7d491214UL, 0x7d49142eUL, 0x7d4914aeUL, 0x7d49152eUL, 0x7d4915aeUL
	};
	static const uint32_t displaced[12] = {
		0x89499008UL, 0xa1499008UL, 0x81499008UL, 0xa9499008UL, 0x99499008UL, 0xb1499008UL,
		0x91499008UL, 0x39499008UL, 0xc1499008UL, 0xc9499008UL, 0xd1499008UL, 0xd9499008UL
	};
	unsigned char text[48];
	struct test_object test;
	struct output_facts *facts;
	unsigned index;

	/* Each instruction with its marker relocation. */
	memset(text, 0, sizeof(text));
	for (index = 0; index < 12U; index++)
		put32(text + 4U * index, indexed[index]);
	make_object(&test, text, sizeof(text));
	for (index = 0; index < 12U; index++)
		zc_obj_add_reloc(test.object, test.text, 4U * index, ZC_R_PPC_TLS, test.tv8, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* Each word is the displacement form. */
	for (index = 0; index < 12U; index++)
		CHECK_U64(get32(facts->bytes + TEXT_OFFSET + 4U * index), displaced[index]);
	free(facts);
	free_object(&test);
}

/*
 * A call that comes right after a sequence's marker is an ordinary call: only the relocation at the marker's own
 * offset is the sequence's.
 *    0  38 7f 00 00   addi 3, 31, 0     [GOT_TLSGD16 tv8 at 2]
 *    4  48 00 00 01   bl                [PLTREL24 __tls_get_addr at 4, TLSGD tv8 at 4]
 *    8  48 00 00 01   bl                [REL24 _start at 8]   the distance is -8: 0x48000001 | 0x03fffff8 = 0x4bfffff9
 */
static void
test_neighbour_call(void)
{
	unsigned char text[12];
	struct test_object test;
	struct output_facts *facts;
	const unsigned char *code;

	/* The sequence with its pair of relocations the other way round, and the call after it. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x387f0000UL);
	put32(text + 4, BL);
	put32(text + 8, BL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSGD16, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_PLTREL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC_REL24, test.start, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The sequence is rewritten and the call after it is made. */
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get32(code + 0), 0x3c620000UL);
	CHECK_U64(get32(code + 4), 0x38639008UL);
	CHECK_U64(get32(code + 8), 0x4bfffff9UL);
	free(facts);
	free_object(&test);
}

/*
 * The sequences the compiler writes for position-independent code, with the registers it uses (the table's pointer is
 * r30), become local-exec in a static link.
 *    0  80 9e 00 00   lwz 4, 0(30)      [GOT_TPREL16 tv8 at 2]     -> addis 4, 2, 0       (3c 82 00 00)
 *    4  7c a4 12 14   add 5, 4, 2       [TLS tv8 at 4]             -> addi 5, 4, 0x9008   (38 a4 90 08)
 *    8  38 7e 00 00   addi 3, 30, 0     [GOT_TLSGD16 tbfar at 10]  -> addis 3, 2, 1       (3c 62 00 01)
 *   12  48 00 00 01   bl                [TLSGD tbfar at 12, PLTREL24 __tls_get_addr at 12]  -> addi 3, 3, 0x9010  (38 63 90 10)
 * The marker is before the call's own relocation here, as the assembler writes them.  The slot, the pair of words and
 * the call are not made: there is no table, and __tls_get_addr needs no definition.
 */
static void
test_compiler_sequences(void)
{
	static const unsigned char expected[16] = {
		0x3c, 0x82, 0x00, 0x00, 0x38, 0xa4, 0x90, 0x08,
		0x3c, 0x62, 0x00, 0x01, 0x38, 0x63, 0x90, 0x10
	};
	unsigned char text[16];
	struct test_object test;
	struct output_facts *facts;

	/* The sequences and the relocations at their fields. */
	memset(text, 0, sizeof(text));
	put32(text + 0, 0x809e0000UL);
	put32(text + 4, 0x7ca41214UL);
	put32(text + 8, 0x387e0000UL);
	put32(text + 12, BL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TPREL16, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLS, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_GOT_TLSGD16, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_TLSGD, test.tbfar, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_PLTREL24, test.get_addr, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The words are as worked out, and no table was made. */
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->has_got, 0);
	free(facts);
	free_object(&test);
}

/*
 * The sequences the compiler does not write are refused with the reason, and a sequence that does not fit in its
 * section.
 */
static void
test_sequences_refused(void)
{
	unsigned char text[16];
	struct test_object test;

	/* The first instruction of a general-dynamic sequence must be addi 3: here it is a nop. */
	memset(text, 0, sizeof(text));
	put32(text + 0, NOP);
	put32(text + 4, BL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSGD16, test.tv8, 0);
	link_refused(&test, "the instruction is not addi %r3");
	free_object(&test);

	/* The high half must be an addis. */
	put32(text + 0, 0x387f0000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSGD16_HA, test.tv8, 0);
	link_refused(&test, "the instruction is not addis");
	free_object(&test);

	/* The marker must sit on a bl. */
	put32(text + 4, NOP);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_REL24, test.get_addr, 0);
	link_refused(&test, "the instruction is not bl");
	free_object(&test);

	/* An absolute branch (the AA bit) is not the call. */
	put32(text + 4, 0x48000003UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_REL24, test.get_addr, 0);
	link_refused(&test, "the instruction is not bl");
	free_object(&test);
	put32(text + 4, BL);

	/* A call whose relocation has no symbol is not to __tls_get_addr. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_REL24, 0, 0);
	link_refused(&test, "the call is not to __tls_get_addr");
	free_object(&test);

	/* A section that ends in the middle of the call's word: 6 bytes, the call at 4. */
	make_object(&test, text, sizeof(text));
	zc_obj_section_at(test.object, test.text)->size = 6;
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_REL24, test.get_addr, 0);
	link_refused(&test, "it does not fit in the section");
	free_object(&test);

	/* The call must be to __tls_get_addr, and must have a relocation. */
	put32(text + 4, BL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv8, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_REL24, test.other_function, 0);
	link_refused(&test, "the call is not to __tls_get_addr");
	free_object(&test);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv8, 0);
	link_refused(&test, "the call has no relocation");
	free_object(&test);

	/* The marker has no addend. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv8, 4);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_REL24, test.get_addr, 0);
	link_refused(&test, "unexpected addend");
	free_object(&test);

	/* The call must sit on a word, and the core refuses a place outside the section. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 2U, ZC_R_PPC_TLSGD, test.tv8, 0);
	link_refused(&test, "not word aligned");
	free_object(&test);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE, ZC_R_PPC_TLSGD, test.tv8, 0);
	link_refused(&test, "outside the section");
	free_object(&test);

	/* The instruction before a half-word field lies in the section: a field at the start has none, one at the last byte is cut off. */
	put32(text + 0, 0x387f0000UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_GOT_TLSGD16, test.tv8, 0);
	link_refused(&test, "it does not fit in the section");
	free_object(&test);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, TEXT_SIZE - 1U, ZC_R_PPC_GOT_TLSGD16, test.tv8, 0);
	link_refused(&test, "it does not fit in the section");
	free_object(&test);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 1, ZC_R_PPC_GOT_TPREL16_HA, test.tv8, 0);
	link_refused(&test, "it does not fit in the section");
	free_object(&test);

	/* The instruction of the use sits on a word. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_TLS, test.tv8, 0);
	link_refused(&test, "not word aligned");
	free_object(&test);

	/* The load of the initial-exec sequence must be an lwz. */
	put32(text + 0, NOP);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TPREL16, test.tv8, 0);
	link_refused(&test, "the instruction is not lwz");
	free_object(&test);

	/* The use must be an add or an indexed load or store with r2 as the index and no record bit. */
	put32(text + 0, 0x7d291214UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TLS, test.tv8, 0);
	link_succeeds(&test);
	free_object(&test);
	put32(text + 0, 0x7d291314UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TLS, test.tv8, 0);
	link_refused(&test, "unrecognized instruction for the initial-exec");
	free_object(&test);
	put32(text + 0, 0x7d291215UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TLS, test.tv8, 0);
	link_refused(&test, "unrecognized instruction for the initial-exec");
	free_object(&test);
	put32(text + 0, 0x7d291a14UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TLS, test.tv8, 0);
	link_refused(&test, "unrecognized instruction for the initial-exec");
	free_object(&test);
	put32(text + 0, 0x7d2910ecUL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TLS, test.tv8, 0);
	link_refused(&test, "unrecognized instruction for the initial-exec");
	free_object(&test);

	/* A sequence against a symbol that is not thread-local, or one this output does not define. */
	put32(text + 0, 0x7d291214UL);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TLS, test.dv, 0);
	link_refused(&test, "which is not thread-local");
	free_object(&test);
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_TLS, test.ext_tls, 0);
	link_refused(&test, "not defined in this output");
	free_object(&test);
}

/*
 * Compiles IR text to an object of the 32-bit target: the instruction selection makes assembly text, and the
 * assembler makes the object.
 */
static void
compile_ir_object(
	const char *ir_text,
	struct zc_obj *object)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf assembly;
	int status;

	/* Reads the module. */
	zc_diag_init(&diag, "test_ld_p32", NULL);
	ir_module_init(&module, &zc_target_ppc32, &diag);
	status = ir_parse(ir_text, strlen(ir_text), "case.ir", &module);
	CHECK_I64(status, 0);

	/* Compiles it to assembly text and assembles that. */
	zc_buf_init(&assembly);
	zc_obj_init(object, &zc_target_ppc32);
	if (status == 0) {
		status = cg_compile(&module, 0, &assembly, &diag);
		CHECK_I64(status, 0);
	}

	if (status == 0) {
		status = as_assemble("case.s", (const char *)assembly.data, assembly.length, &zc_target_ppc32, object, &diag);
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
	lk_options_init(&options, &zc_target_ppc32);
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
	zc_diag_init(&diag, "test_ld_p32", log);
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

/*
 * The thread-local access the instruction selection makes, linked as a static executable: the two halves of the
 * offset from the thread pointer r2, for a variable this object defines and for one another object defines.
 *
 * A 0xf000-byte pad comes before the variable, so the variable is 0xf000 into the template and its offset from the
 * thread pointer is 0xf000 - 0x7000 = 0x8000 (the bias of this system's thread pointer); the function adds 8, so the
 * value is 0x8008, whose high half is 1 (adjusted for the sign of the low half) and whose low half is 0x8008.  The
 * words are addis rd, r2, 1 and addi rd, rd, 0x8008.
 */
static void
test_isel_static_link(void)
{
	static const char pad_and_variable[] =
		"object $pad size 61440 align 16 global tls zero\n"
		"object $t size 16 align 16 global tls zero\n";
	static const char function_local[] =
		"func $_start global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $t+8\n"
		"  ret v1\n"
		"}\n";
	static const char function_external[] =
		"declare object $t tls\n"
		"func $_start global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $t+8\n"
		"  ret v1\n"
		"}\n";
	struct zc_obj first;
	struct zc_obj second;
	struct output_facts *facts;
	const unsigned char *code;
	char ir_text[1024];
	char text[1024];
	uint32_t words[32];
	uint32_t index;
	uint32_t matches;
	uint32_t destination;
	uint64_t offset;
	unsigned external;
	int status;

	/* The offset of the variable from the thread pointer plus the addend, and its halves, worked from the definitions. */
	offset = 0xf000U - 0x7000U + 8U;
	CHECK_U64(ha16(offset), 1);
	CHECK_U64(lo16(offset), 0x8008U);

	/* The variable is in the same object, then in another. */
	for (external = 0;
	     external < 2;
	     external++) {
		if (external) {
			compile_ir_object(function_external, &first);
			compile_ir_object(pad_and_variable, &second);
		} else {
			strcpy(ir_text, pad_and_variable);
			strcat(ir_text, function_local);
			compile_ir_object(ir_text, &first);
		}

		/* The link is clean and makes a file with the code at the start of the text. */
		facts = zc_xmalloc(sizeof(*facts));
		status = link_two_objects(&first, external ? &second : NULL, facts, text, sizeof(text));
		CHECK_I64(status, 0);
		CHECK_STR(text, "");
		CHECK(facts->length > TEXT_OFFSET + 64U);
		CHECK_U64(facts->text_address, TEXT_ADDRESS);
		code = facts->bytes + TEXT_OFFSET;
		for (index = 0; index < 32U; index++)
			words[index] = get32(code + 4U * index);

		/* Finds the high half added to r2, and checks the low half after it. */
		matches = 0;
		for (index = 0; index + 2U <= 32U; index++) {
			if ((words[index] & 0xfc1fffffUL) != (0x3c000000UL | (2UL << 16) | ha16(offset)))
				continue;

			matches++;
			destination = (words[index] >> 21) & 31U;
			CHECK_U64(words[index + 1], 0x38000000UL | ((uint32_t)destination << 21) | ((uint32_t)destination << 16) | lo16(offset));
		}

		CHECK_U64(matches, 1);
		free(facts);
		zc_obj_free(&first);
		if (external)
			zc_obj_free(&second);
	}
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_types();
	test_got();
	test_got_refused();
	test_tls_offsets();
	test_tls_refused();
	test_general_dynamic();
	test_local_dynamic();
	test_local_dynamic_module();
	test_initial_exec();
	test_initial_exec_forms();
	test_neighbour_call();
	test_compiler_sequences();
	test_sequences_refused();
	test_isel_static_link();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_p32");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
