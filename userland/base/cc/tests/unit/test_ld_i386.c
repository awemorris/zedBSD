/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the i386 relocations of the linker in a static executable: the global offset table, every
 * thread-local model (rewritten to local-exec) and a static link of a program with the library of the platform.
 *
 * The objects are made in memory, so the bytes around each field are the ones the test chooses.  The expected bytes
 * are worked out by hand from the psABI formulas and the instruction forms of [SDM2]: the layout facts they depend
 * on (where .got and the thread-local template are) are read back from the output file's headers.  The thread-local
 * template is made of an 8-byte .tdata and a 4-byte .tbss, both aligned to 4, so the template is 12 bytes long, the
 * thread pointer is at its end (variant II) and a symbol's offset from the thread pointer is its distance from that
 * end: tv0 -12, tv4 -8, tb0 -4.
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

/* The most bytes of an output file or a diagnostic these tests keep. */
#define FILE_MAX 0x40000U

/* The address of the first byte of .text in a static link: the target's base and one page. */
#define TEXT_ADDRESS 0x401000UL

/* The file offset of .text in the output. */
#define TEXT_OFFSET 0x1000U

/*
 * The thread-local template of the test objects: .tdata (8 bytes) and .tbss (4 bytes) put the thread pointer 12
 * bytes after the template's start.  tv0, tv4 and tb0 are at 0, 4 and 8 of it.
 */
#define TEMPLATE_SIZE 12

/*
 * One test object: .text, a thread-local .tdata and .tbss, and the symbols the relocations name.
 */
struct test_object {
	struct zc_obj *object;
	uint32_t text;
	uint32_t start;		/* _start, the first byte of .text */
	uint32_t abs_a;		/* an absolute symbol, 0x12345678 */
	uint32_t abs_b;		/* an absolute symbol, 0x500000 */
	uint32_t tv0;		/* a thread-local symbol at the start of .tdata */
	uint32_t tv4;		/* a thread-local symbol 4 bytes into .tdata */
	uint32_t tb0;		/* a thread-local symbol at the start of .tbss */
	uint32_t section_symbol;	/* the symbol of the section .tdata */
	uint32_t get_addr;	/* the undefined ___tls_get_addr */
	uint32_t get_addr_stack;	/* the undefined __tls_get_addr */
	uint32_t other_function;	/* the undefined other_function */
};

/*
 * The facts of an output file the expectations need: where the sections and the template are.
 */
struct output_facts {
	unsigned char bytes[FILE_MAX];
	size_t length;
	uint64_t text_address;
	uint64_t text_offset;
	uint64_t got_address;
	uint64_t got_size;
	uint64_t got_offset;
	uint64_t tdata_address;
	uint64_t tbss_address;
	uint64_t tls_address;
	uint64_t tls_memory_size;
	uint64_t tls_align;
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
	sprintf(path, "%s/zcc-ldi386-%lu-%s", directory, (unsigned long)getpid(), tag);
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

/* Reads a little-endian 32-bit word. */
static uint32_t
get32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* Least significant byte first. */
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;
	return value;
}

/* Reads a little-endian 16-bit word. */
static uint32_t
get16(
	const unsigned char *bytes)
{
	/* Least significant byte first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);
}

/*
 * Reads the section and program headers of an ELF32 little-endian file into facts.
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
	uint32_t section_count;
	uint32_t section_size;
	uint32_t string_index;
	uint32_t program_offset;
	uint32_t program_count;
	uint32_t program_size;
	uint32_t index;

	/* The tables of the headers. */
	bytes = facts->bytes;
	facts->text_address = 0;
	facts->text_offset = 0;
	facts->got_address = 0;
	facts->got_size = 0;
	facts->got_offset = 0;
	facts->tdata_address = 0;
	facts->tbss_address = 0;
	facts->tls_address = 0;
	facts->tls_memory_size = 0;
	facts->tls_align = 0;
	CHECK(facts->length > 52U);
	if (facts->length <= 52U)
		return;
	program_offset = get32(bytes + 28);
	section_offset = get32(bytes + 32);
	program_size = get16(bytes + 42);
	program_count = get16(bytes + 44);
	section_size = get16(bytes + 46);
	section_count = get16(bytes + 48);
	string_index = get16(bytes + 50);
	CHECK(section_offset + section_count * section_size <= facts->length);
	if (section_offset + section_count * section_size > facts->length)
		return;

	/* The names of the sections. */
	header = bytes + section_offset + string_index * section_size;
	names = bytes + get32(header + 16);

	/* The sections the expectations need. */
	for (index = 1;
	     index < section_count;
	     index++) {
		header = bytes + section_offset + index * section_size;
		name = (const char *)names + get32(header);
		if (strcmp(name, ".text") == 0) {
			facts->text_address = get32(header + 12);
			facts->text_offset = get32(header + 16);
		}
		if (strcmp(name, ".got") == 0) {
			facts->got_address = get32(header + 12);
			facts->got_offset = get32(header + 16);
			facts->got_size = get32(header + 20);
		}
		if (strcmp(name, ".tdata") == 0)
			facts->tdata_address = get32(header + 12);
		if (strcmp(name, ".tbss") == 0)
			facts->tbss_address = get32(header + 12);
	}

	/* The thread-local segment. */
	for (index = 0;
	     index < program_count;
	     index++) {
		header = bytes + program_offset + index * program_size;
		if (get32(header) != ZC_PT_TLS)
			continue;
		facts->tls_address = get32(header + 8);
		facts->tls_memory_size = get32(header + 20);
		facts->tls_align = get32(header + 28);
	}
}

/*
 * Makes the test object: .text filled with 0xaa (and then with the bytes the test gives), a thread-local .tdata
 * and .tbss, and the symbols the relocations name.
 */
static void
make_object(
	struct test_object *test,
	const unsigned char *text,
	size_t size)
{
	struct zc_obj_section *section;
	uint32_t tdata;
	uint32_t tbss;
	size_t position;

	/* The code section, with the bytes the sequences are written in. */
	test->object = zc_xmalloc(sizeof(*test->object));
	zc_obj_init(test->object, &zc_target_i386);
	test->text = zc_obj_add_section(test->object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(test->object, test->text);
	section->size = size;
	for (position = 0;
	     position < size;
	     position++)
		zc_buf_putc(&section->data, text[position]);

	/* The template: 8 initialized bytes and 4 zero-filled ones. */
	tdata = zc_obj_add_section(test->object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 0);
	section = zc_obj_section_at(test->object, tdata);
	section->size = 8;
	for (position = 0;
	     position < 8U;
	     position++)
		zc_buf_putc(&section->data, 0x11);
	tbss = zc_obj_add_section(test->object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 0);
	section = zc_obj_section_at(test->object, tbss);
	section->size = 4;

	/* The symbols. */
	test->start = zc_obj_add_symbol(test->object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, test->text, 0, 4);
	test->abs_a = zc_obj_add_symbol(test->object, "abs_a", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x12345678UL, 0);
	test->abs_b = zc_obj_add_symbol(test->object, "abs_b", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x500000UL, 0);
	test->tv0 = zc_obj_add_symbol(test->object, "tv0", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 0, 4);
	test->tv4 = zc_obj_add_symbol(test->object, "tv4", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 4, 4);
	test->tb0 = zc_obj_add_symbol(test->object, "tb0", ZC_STB_GLOBAL, ZC_STT_TLS, tbss, 0, 4);
	test->section_symbol = zc_obj_add_symbol(test->object, "", ZC_STB_LOCAL, ZC_STT_SECTION, tdata, 0, 0);
	test->get_addr = zc_obj_add_symbol(test->object, "___tls_get_addr", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	test->get_addr_stack = zc_obj_add_symbol(test->object, "__tls_get_addr", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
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
	lk_options_init(&options, &zc_target_i386);
	options.kind = kind;
	file_path(output, sizeof(output), "out");
	options.output = output;
	memset(&input, 0, sizeof(input));
	input.object = test->object;
	input.name = "in-memory.o";

	/* The link, with its diagnostics kept. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ld_i386", log);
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
	/* 12 bytes aligned to 4, and .tdata then .tbss in order. */
	CHECK_U64(facts->tls_memory_size, TEMPLATE_SIZE);
	CHECK_U64(facts->tls_align, 4);
	CHECK_U64(facts->tls_address % 4U, 0);
	CHECK_U64(facts->tls_address, facts->tdata_address);
	CHECK_U64(facts->tbss_address, facts->tdata_address + 8U);
}

/*
 * The global offset table: GOT32 (the offset of the symbol's slot, one slot per symbol), GOTOFF and GOTPC.
 *
 * Worked by hand (T the address of .text, GOT the start of .got, slots 0 and 1 hold 0x12345678 and 0x500000):
 *   0  R_386_GOT32  abs_a + 0   = slot 0 - GOT         = 0
 *   4  R_386_GOT32  abs_b + 0   = slot 1 - GOT         = 4
 *   8  R_386_GOT32  abs_a + 4   = 0 + 4                = 4
 *  12  R_386_GOTOFF _start + 8  = T + 8 - GOT
 *  16  R_386_GOTPC  _start + 2  = GOT + 2 - (T + 16)
 *  20  R_386_GOTOFF abs_a - 4   = 0x12345678 - 4 - GOT, modulo 2^32
 */
static void
test_got(void)
{
	struct test_object test;
	struct output_facts *facts;
	unsigned char text[24];
	const unsigned char *code;
	uint32_t got;

	/* The object, with the relocations the table above lists. */
	memset(text, 0xaa, sizeof(text));
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_GOT32, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_386_GOT32, test.abs_b, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_GOT32, test.abs_a, 4);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_386_GOTOFF, test.start, 8);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_386_GOTPC, test.start, 2);
	zc_obj_add_reloc(test.object, test.text, 20, ZC_R_386_GOTOFF, test.abs_a, -4);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The table has the two slots and sits above the text. */
	CHECK_U64(facts->got_size, 8);
	CHECK(facts->got_address > TEXT_ADDRESS);
	CHECK_U64(facts->got_address % 4U, 0);
	got = (uint32_t)facts->got_address;

	/* Each field is as worked out. */
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get32(code + 0), 0);
	CHECK_U64(get32(code + 4), 4);
	CHECK_U64(get32(code + 8), 4);
	CHECK_U64(get32(code + 12), (uint32_t)(TEXT_ADDRESS + 8U - got));
	CHECK_U64(get32(code + 16), (uint32_t)(got + 2U - (TEXT_ADDRESS + 16U)));
	CHECK_U64(get32(code + 20), (uint32_t)(0x12345678UL - 4U - got));

	/* The slots hold the symbols' addresses. */
	CHECK(facts->got_offset + 8U <= facts->length);
	CHECK_U64(get32(facts->bytes + facts->got_offset), 0x12345678UL);
	CHECK_U64(get32(facts->bytes + facts->got_offset + 4U), 0x500000UL);

	free(facts);
	free_object(&test);
}

/* R_386_GOT32X with a base register computes G + A - GOT; without one (ModRM 0x05) computes G + A in static and fails in PIC. */
static void
test_got32x(void)
{
	struct test_object test;
	struct output_facts *facts;
	struct lk_options options;
	struct lk_input input;
	struct zc_diag diag;
	unsigned char text[20];
	const unsigned char *code;
	char output_path[256];
	FILE *sink;
	uint32_t got;
	int status;

	/* Bytes: [0..5] mov abs_a@GOT(%eax),%eax (8b 80 disp32); [6..11] mov abs_b@GOT,%eax (8b 05 disp32); [12..17] R_386_GOT32 with 0x05 preceding byte. */
	memset(text, 0x90, sizeof(text));
	text[0] = 0x8b;
	text[1] = 0x80;
	text[6] = 0x8b;
	text[7] = 0x05;
	text[12] = 0x8b;
	text[13] = 0x05;
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_386_GOT32X, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_GOT32X, test.abs_b, 0);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_386_GOT32, test.abs_a, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* Verifies GOT32X with base (offset 0), GOT32X without base (GOT + 4), and Guard 3: GOT32 still uses G - GOT even after 0x05. */
	got = (uint32_t)facts->got_address;
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get32(code + 2), 0);
	CHECK_U64(get32(code + 8), got + 4U);
	CHECK_U64(get32(code + 14), 0);
	free(facts);
	free_object(&test);

	/* Guard 1: R_386_GOT32X without a base register must fail in PIE. */
	memset(text, 0x90, sizeof(text));
	text[0] = 0x8b;
	text[1] = 0x05;
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_386_GOT32X, test.abs_a, 0);
	sink = tmpfile();
	CHECK(sink != NULL);
	zc_diag_init(&diag, "ld", sink);
	lk_options_init(&options, &zc_target_i386);
	options.kind = LK_OUTPUT_PIE;
	sprintf(output_path, "%s/zcc-got32x-pic-%lu.elf", getenv("TMPDIR") ? getenv("TMPDIR") : ".", (unsigned long)getpid());
	options.output = output_path;
	memset(&input, 0, sizeof(input));
	input.object = test.object;
	input.name = "got32x.o";
	status = lk_link(&options, &input, 1, &diag);
	CHECK(status != 0);
	lk_options_free(&options);
	fclose(sink);
	remove(output_path);
	free_object(&test);

	/* Guard 2: R_386_GOT32X with symbol index 0 must fail. */
	memset(text, 0x90, sizeof(text));
	text[0] = 0x8b;
	text[1] = 0x80;
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_386_GOT32X, 0, 0);
	sink = tmpfile();
	CHECK(sink != NULL);
	zc_diag_init(&diag, "ld", sink);
	lk_options_init(&options, &zc_target_i386);
	options.kind = LK_OUTPUT_EXEC;
	options.output = output_path;
	memset(&input, 0, sizeof(input));
	input.object = test.object;
	input.name = "got32x-nosym.o";
	status = lk_link(&options, &input, 1, &diag);
	CHECK(status != 0);
	lk_options_free(&options);
	fclose(sink);
	remove(output_path);
	free_object(&test);
}

/* GOTOFF and GOTPC alone still make the table, an empty one: its start is the address they are computed from. */
static void
test_got_start(void)
{
	struct test_object test;
	struct output_facts *facts;
	unsigned char text[16];
	const unsigned char *code;

	/* A GOTPC and a GOTOFF, and no slot. */
	memset(text, 0xaa, sizeof(text));
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_GOTPC, test.start, 2);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_386_GOTOFF, test.start, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The table exists and is empty. */
	CHECK_U64(facts->got_size, 0);
	CHECK(facts->got_address > TEXT_ADDRESS);
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get32(code + 0), (uint32_t)(facts->got_address + 2U - TEXT_ADDRESS));
	CHECK_U64(get32(code + 4), (uint32_t)(TEXT_ADDRESS - facts->got_address));
	free(facts);
	free_object(&test);
}

/*
 * The local-exec types: R_386_TLS_LE (S - thread pointer + A), R_386_TLS_LE_32 (thread pointer - S + A) and
 * R_386_TLS_LDO_32 (S - thread pointer + A once the local-dynamic call is gone).
 *
 * Worked by hand with tv0 = -12, tv4 = -8, tb0 = -4 from the thread pointer:
 *   0  LE      tv0 + 0       = -12
 *   4  LE      tv4 + 8       = 0
 *   8  LE_32   tv4 + 0       = 8
 *  12  LE_32   tb0 + 4       = 8
 *  16  LDO_32  tb0 - 4       = -8
 *  20  LE      section .tdata + 4 = -8
 */
static void
test_local_exec(void)
{
	struct test_object test;
	struct output_facts *facts;
	unsigned char text[24];
	const unsigned char *code;

	/* The relocations of the table above. */
	memset(text, 0xaa, sizeof(text));
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_TLS_LE, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_386_TLS_LE, test.tv4, 8);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_TLS_LE_32, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_386_TLS_LE_32, test.tb0, 4);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_386_TLS_LDO_32, test.tb0, -4);
	zc_obj_add_reloc(test.object, test.text, 20, ZC_R_386_TLS_LE, test.section_symbol, 4);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	check_template(facts);

	/* Each field is as worked out, and no table was made. */
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get32(code + 0), 0xfffffff4UL);
	CHECK_U64(get32(code + 4), 0);
	CHECK_U64(get32(code + 8), 8);
	CHECK_U64(get32(code + 12), 8);
	CHECK_U64(get32(code + 16), 0xfffffff8UL);
	CHECK_U64(get32(code + 20), 0xfffffff8UL);
	CHECK_U64(facts->got_address, 0);
	free(facts);
	free_object(&test);
}

/*
 * The initial-exec types become an immediate when the instruction is a move, an add or a subtract of the slot.
 *
 * The offsets are the thread-local offsets of the previous test (the slot of an IE or a GOTIE would hold them; the
 * slot of an IE_32 holds the distance below the thread pointer, 8 and 4).  The forms (opcode, ModRM):
 *   0  a1 [IE tv0]                  mov eax, [abs]       -> b8 imm           imm = -12
 *   5  8b 0d [IE tv4]               mov ecx, [abs]       -> c7 c1 imm        imm = -8
 *  11  03 15 [IE tb0]               add edx, [abs]       -> 81 c2 imm        imm = -4
 *  17  8b 83 [GOTIE tv0]            mov eax, [ebx+disp]  -> c7 c0 imm        imm = -12
 *  23  8b 90 [GOTIE tv4]            mov edx, [eax+disp]  -> c7 c2 imm        imm = -8
 *  29  03 8b [GOTIE tv0]            add ecx, [ebx+disp]  -> 81 c1 imm        imm = -12
 *  35  2b 83 [IE_32 tv4]            sub eax, [ebx+disp]  -> 81 e8 imm        imm = 8
 *  41  8b 83 [IE_32 tb0]            mov eax, [ebx+disp]  -> c7 c0 imm        imm = 4
 */
static void
test_initial_exec_rewrite(void)
{
	static const unsigned char instructions[47] = {
		0xa1, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8b, 0x0d, 0xaa, 0xaa, 0xaa, 0xaa,
		0x03, 0x15, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8b, 0x83, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8b, 0x90, 0xaa, 0xaa, 0xaa, 0xaa,
		0x03, 0x8b, 0xaa, 0xaa, 0xaa, 0xaa,
		0x2b, 0x83, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8b, 0x83, 0xaa, 0xaa, 0xaa, 0xaa
	};
	static const unsigned char expected[47] = {
		0xb8, 0xf4, 0xff, 0xff, 0xff,
		0xc7, 0xc1, 0xf8, 0xff, 0xff, 0xff,
		0x81, 0xc2, 0xfc, 0xff, 0xff, 0xff,
		0xc7, 0xc0, 0xf4, 0xff, 0xff, 0xff,
		0xc7, 0xc2, 0xf8, 0xff, 0xff, 0xff,
		0x81, 0xc1, 0xf4, 0xff, 0xff, 0xff,
		0x81, 0xe8, 0x08, 0x00, 0x00, 0x00,
		0xc7, 0xc0, 0x04, 0x00, 0x00, 0x00
	};
	struct test_object test;
	struct output_facts *facts;

	/* The relocations at the fields of the table above. */
	make_object(&test, instructions, sizeof(instructions));
	zc_obj_add_reloc(test.object, test.text, 1, ZC_R_386_TLS_IE, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 7, ZC_R_386_TLS_IE, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 13, ZC_R_386_TLS_IE, test.tb0, 0);
	zc_obj_add_reloc(test.object, test.text, 19, ZC_R_386_TLS_GOTIE, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 25, ZC_R_386_TLS_GOTIE, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 31, ZC_R_386_TLS_GOTIE, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 37, ZC_R_386_TLS_IE_32, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 43, ZC_R_386_TLS_IE_32, test.tb0, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	check_template(facts);

	/* The instructions are rewritten in place, whole, and the table was not needed. */
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->got_address, 0);
	free(facts);
	free_object(&test);
}

/*
 * An initial-exec access of a form that does not become an immediate keeps a slot, which holds the offset.
 *
 *   0  8d 83 [GOTIE tv0]   lea eax, [ebx+disp]  -> field = slot 0 - GOT        (the table's start in ebx)
 *   6  8d 05 [IE tv4]      lea eax, [abs]       -> field = slot 1 (the absolute address of the slot)
 *  12  8b 83 [GOTIE tb0]   mov eax, [ebx+disp] -> rewritten to c7 c0 imm, no slot
 *  18  8b 84 [GOTIE tv4]   ModRM 84 announces a SIB byte, so the field is not the displacement -> slot 1 (shared with the IE of tv4)
 *  24  8b 85 [IE tb0]      mov eax, [ebp+disp] is not the absolute form of IE -> slot 2, by its absolute address
 * Slot 0 holds -12, slot 1 -8 and slot 2 -4, the offsets of tv0, tv4 and tb0.
 */
static void
test_initial_exec_slot(void)
{
	static const unsigned char instructions[30] = {
		0x8d, 0x83, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8d, 0x05, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8b, 0x83, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8b, 0x84, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8b, 0x85, 0xaa, 0xaa, 0xaa, 0xaa
	};
	struct test_object test;
	struct output_facts *facts;
	const unsigned char *code;

	/* The relocations at the fields of the table above. */
	make_object(&test, instructions, sizeof(instructions));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_386_TLS_GOTIE, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_TLS_IE, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_386_TLS_GOTIE, test.tb0, 0);
	zc_obj_add_reloc(test.object, test.text, 20, ZC_R_386_TLS_GOTIE, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 26, ZC_R_386_TLS_IE, test.tb0, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	check_template(facts);

	/* The table holds the three slots, with the offsets from the thread pointer. */
	CHECK_U64(facts->got_size, 12);
	CHECK(facts->got_offset + 12U <= facts->length);
	CHECK_U64(get32(facts->bytes + facts->got_offset), 0xfffffff4UL);
	CHECK_U64(get32(facts->bytes + facts->got_offset + 4U), 0xfffffff8UL);
	CHECK_U64(get32(facts->bytes + facts->got_offset + 8U), 0xfffffffcUL);

	/* The fields point at the slots. */
	code = facts->bytes + TEXT_OFFSET;
	CHECK_U64(get32(code + 2), 0);
	CHECK_U64(get32(code + 8), (uint32_t)(facts->got_address + 4U));
	CHECK_U64(code[0], 0x8d);
	CHECK_U64(code[1], 0x83);
	CHECK_U64(code[6], 0x8d);
	CHECK_U64(code[7], 0x05);

	/* The third one became an immediate: mov eax, -4. */
	CHECK_U64(code[12], 0xc7);
	CHECK_U64(code[13], 0xc0);
	CHECK_U64(get32(code + 14), 0xfffffffcUL);

	/* The two forms that only look like a load of the slot are left as they are, with fields that point at the slots. */
	CHECK_U64(code[18], 0x8b);
	CHECK_U64(code[19], 0x84);
	CHECK_U64(get32(code + 20), 4);
	CHECK_U64(code[24], 0x8b);
	CHECK_U64(code[25], 0x85);
	CHECK_U64(get32(code + 26), (uint32_t)(facts->got_address + 8U));
	free(facts);
	free_object(&test);
}

/*
 * The sequences the compiler writes for an executable's thread-local symbols, linked statically: the local-exec one keeps its bytes
 * and takes the symbol's offset in the field of the lea, and the initial-exec one, whose first move reads the symbol's word by its
 * absolute address, becomes a move of the offset as an immediate (the ModRM form 8B /r with mod 00 and r/m 101 becomes C7 /0 on a
 * register), leaving the move of the thread pointer and the add as they are.
 *
 * Worked by hand with tv0 = -12, tv4 = -8, tb0 = -4 from the thread pointer (the template is 12 bytes, aligned to 4, so the
 * thread pointer is 12 above its start, [TLS] 3 variant II):
 *    0  65 8b 05 0 0 0 0           movl %gs:0, %eax              unchanged
 *    7  8d 80 [LE tv0 + 0]         leal tv0@ntpoff(%eax), %eax   field -12
 *   13  65 8b 0d 0 0 0 0           movl %gs:0, %ecx              unchanged
 *   20  8d 89 [LE tb0 + 4]         leal tb0@ntpoff+4(%ecx), %ecx field -4 + 4 = 0
 *   26  8b 0d [IE tv4 + 0]         movl tv4@indntpoff, %ecx      -> c7 c1 imm   imm -8
 *   32  65 8b 15 0 0 0 0           movl %gs:0, %edx              unchanged
 *   39  01 ca                      addl %ecx, %edx               unchanged
 *   41  8b 05 [IE tb0 + 0]         movl tb0@indntpoff, %eax      -> c7 c0 imm   imm -4
 *   47  8b 15 [IE tv0 + 4]         movl tv0@indntpoff+4, %edx    -> c7 c2 imm   imm -12 + 4 = -8
 */
static void
test_our_exec_sequences(void)
{
	static const unsigned char instructions[53] = {
		0x65, 0x8b, 0x05, 0x00, 0x00, 0x00, 0x00,
		0x8d, 0x80, 0xaa, 0xaa, 0xaa, 0xaa,
		0x65, 0x8b, 0x0d, 0x00, 0x00, 0x00, 0x00,
		0x8d, 0x89, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8b, 0x0d, 0xaa, 0xaa, 0xaa, 0xaa,
		0x65, 0x8b, 0x15, 0x00, 0x00, 0x00, 0x00,
		0x01, 0xca,
		0x8b, 0x05, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8b, 0x15, 0xaa, 0xaa, 0xaa, 0xaa
	};
	static const unsigned char expected[53] = {
		0x65, 0x8b, 0x05, 0x00, 0x00, 0x00, 0x00,
		0x8d, 0x80, 0xf4, 0xff, 0xff, 0xff,
		0x65, 0x8b, 0x0d, 0x00, 0x00, 0x00, 0x00,
		0x8d, 0x89, 0x00, 0x00, 0x00, 0x00,
		0xc7, 0xc1, 0xf8, 0xff, 0xff, 0xff,
		0x65, 0x8b, 0x15, 0x00, 0x00, 0x00, 0x00,
		0x01, 0xca,
		0xc7, 0xc0, 0xfc, 0xff, 0xff, 0xff,
		0xc7, 0xc2, 0xf8, 0xff, 0xff, 0xff
	};
	struct test_object test;
	struct output_facts *facts;

	/* The relocations at the fields of the table above. */
	make_object(&test, instructions, sizeof(instructions));
	zc_obj_add_reloc(test.object, test.text, 9, ZC_R_386_TLS_LE, test.tv0, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_386_TLS_LE, test.tb0, 4);
	zc_obj_add_reloc(test.object, test.text, 28, ZC_R_386_TLS_IE, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 43, ZC_R_386_TLS_IE, test.tb0, 0);
	zc_obj_add_reloc(test.object, test.text, 49, ZC_R_386_TLS_IE, test.tv0, 4);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* The template is placed as the offsets above assume: .tdata then .tbss, 12 bytes, and the executable needs no table. */
	check_template(facts);
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->got_address, 0);
	free(facts);
	free_object(&test);
}

/*
 * The general-dynamic and local-dynamic sequences become local-exec.
 *
 *   0  8d 04 1d [GD tv4]  e8 [PLT32 ___tls_get_addr -4]       12 bytes, leal x@tlsgd(,%ebx,1), %eax and the call
 *  12  8d 83 [GD tb0]  e8 [PC32 __tls_get_addr -4]  90         12 bytes, the form with a base register and a nop
 *  24  8d 83 [LDM] e8 [PLT32 ___tls_get_addr -4]               11 bytes
 *  35  8d 90 [LDO_32 tv0]                                       6 bytes, leal x@dtpoff(%eax), %edx
 * The general-dynamic sequence becomes movl %gs:0, %eax; subl $distance, %eax (65 a1 00 00 00 00 81 e8 imm32), the
 * distance below the thread pointer being 8 for tv4 and 4 for tb0.  The local-dynamic one becomes
 * movl %gs:0, %eax; nop; leal 0(%esi,%eiz,1), %esi (65 a1 00 00 00 00 90 8d 74 26 00), and the offset of the
 * variable from it, in the field of the lea, is -12.
 */
static void
test_dynamic_sequences(void)
{
	static const unsigned char instructions[41] = {
		0x8d, 0x04, 0x1d, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8d, 0x83, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa, 0x90,
		0x8d, 0x83, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8d, 0x90, 0xaa, 0xaa, 0xaa, 0xaa
	};
	static const unsigned char expected[41] = {
		0x65, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x81, 0xe8, 0x08, 0x00, 0x00, 0x00,
		0x65, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x81, 0xe8, 0x04, 0x00, 0x00, 0x00,
		0x65, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x90, 0x8d, 0x74, 0x26, 0x00,
		0x8d, 0x90, 0xf4, 0xff, 0xff, 0xff
	};
	struct test_object test;
	struct output_facts *facts;

	/* The relocations of the fields, and of the calls, which the linker does not make. */
	make_object(&test, instructions, sizeof(instructions));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_PLT32, test.get_addr, -4);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_386_TLS_GD, test.tb0, 0);
	zc_obj_add_reloc(test.object, test.text, 19, ZC_R_386_PC32, test.get_addr_stack, -4);
	zc_obj_add_reloc(test.object, test.text, 26, ZC_R_386_TLS_LDM, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 31, ZC_R_386_PLT32, test.get_addr, -4);
	zc_obj_add_reloc(test.object, test.text, 37, ZC_R_386_TLS_LDO_32, test.tv0, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);
	check_template(facts);

	/* The sequences are as worked out, and the undefined ___tls_get_addr is no error, because its calls are gone. */
	CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	CHECK_U64(facts->got_address, 0);
	free(facts);
	free_object(&test);
}

/*
 * The thread-local relocations that are refused, and the ones that need a symbol the link does not have.
 *
 * Each case is one object with one problem; the link must fail with the message and no output.
 */
static void
test_tls_refused(void)
{
	static const unsigned char gd[12] = {
		0x8d, 0x04, 0x1d, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa
	};
	static const unsigned char gd_bad_lea[12] = {
		0x8d, 0x04, 0x25, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa
	};
	static const unsigned char gd_bad_call[12] = {
		0x8d, 0x04, 0x1d, 0xaa, 0xaa, 0xaa, 0xaa, 0xe9, 0xaa, 0xaa, 0xaa, 0xaa
	};
	static const unsigned char ldm[11] = {
		0x8d, 0x83, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa
	};
	static const unsigned char ldm_bad[11] = {
		0x8d, 0x84, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa
	};
	static const unsigned char ie_32_other[6] = {
		0x8d, 0x83, 0xaa, 0xaa, 0xaa, 0xaa
	};
	struct test_object test;

	/* A sequence whose call is not to the function that finds the block. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_PLT32, test.other_function, -4);
	link_refused(&test, "the call is not to ___tls_get_addr");
	free_object(&test);

	/* A sequence with no relocation on its call. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv4, 0);
	link_refused(&test, "the call has no relocation");
	free_object(&test);

	/* A sequence whose call has a relocation of another kind. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_32, test.get_addr, 0);
	link_refused(&test, "the call has a relocation of another kind");
	free_object(&test);

	/* A load of the address that is not the form the compilers write. */
	make_object(&test, gd_bad_lea, sizeof(gd_bad_lea));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_PLT32, test.get_addr, -4);
	link_refused(&test, "unrecognized TLS GD sequence");
	free_object(&test);

	/* A jump where the call is. */
	make_object(&test, gd_bad_call, sizeof(gd_bad_call));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv4, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_PLT32, test.get_addr, -4);
	link_refused(&test, "unrecognized TLS GD sequence");
	free_object(&test);

	/* A sequence with an addend on its field. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv4, 4);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_PLT32, test.get_addr, -4);
	link_refused(&test, "unexpected addend in TLS sequence");
	free_object(&test);

	/* A sequence that does not fit in the section: the call is cut off. */
	make_object(&test, gd, 10);
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv4, 0);
	link_refused(&test, "unrecognized TLS GD sequence");
	free_object(&test);

	/* A local-dynamic sequence that is not the form the compilers write. */
	make_object(&test, ldm_bad, sizeof(ldm_bad));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_386_TLS_LDM, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 7, ZC_R_386_PLT32, test.get_addr, -4);
	link_refused(&test, "unrecognized TLS LD sequence");
	free_object(&test);

	/* A local-dynamic sequence with an addend on its field. */
	make_object(&test, ldm, sizeof(ldm));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_386_TLS_LDM, 0, 4);
	zc_obj_add_reloc(test.object, test.text, 7, ZC_R_386_PLT32, test.get_addr, -4);
	link_refused(&test, "unexpected addend in TLS sequence");
	free_object(&test);

	/* A local-dynamic sequence whose call names another function. */
	make_object(&test, ldm, sizeof(ldm));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_386_TLS_LDM, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 7, ZC_R_386_PLT32, test.other_function, -4);
	link_refused(&test, "the call is not to ___tls_get_addr");
	free_object(&test);

	/* The positive offset has no slot, so an IE_32 of another instruction is refused. */
	make_object(&test, ie_32_other, sizeof(ie_32_other));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_386_TLS_IE_32, test.tv4, 0);
	link_refused(&test, "unrecognized instruction of R_386_TLS_IE_32");
	free_object(&test);

	/* A thread-local model against a symbol that is not thread-local, and an ordinary relocation against one that is. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_TLS_LE, test.abs_a, 0);
	link_refused(&test, "R_386_TLS_LE against the symbol `abs_a', which is not thread-local");
	free_object(&test);
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_32, test.tv0, 0);
	link_refused(&test, "R_386_32 against the thread-local symbol `tv0'");
	free_object(&test);

	/* A thread-local model with no symbol. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_TLS_LE, 0, 0);
	link_refused(&test, "R_386_TLS_LE needs a symbol");
	free_object(&test);
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_GOT32, 0, 0);
	link_refused(&test, "R_386_GOT32 needs a symbol");
	free_object(&test);

	/* A thread-local symbol that nothing defines. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_TLS_LE, test.other_function, 0);
	link_refused(&test, "the thread-local symbol `other_function' is not defined in this output");
	free_object(&test);

	/* The types of other forms of the models, which the toolchain does not make, and the descriptors. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_TLS_GD_32, test.tv0, 0);
	link_refused(&test, "R_386_TLS_GD_32");
	free_object(&test);
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_TLS_GOTDESC, test.tv0, 0);
	link_refused(&test, "R_386_TLS_GOTDESC");
	free_object(&test);
}

/* A relocation that only a dynamic linker writes names its type in the message. */
static void
test_dynamic_types_refused(void)
{
	static const unsigned char text[8] = { 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa };
	struct test_object test;

	/* The message of the arithmetic and the name of the type. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_GLOB_DAT, test.start, 0);
	link_refused(&test, "only by a dynamic linker (R_386_GLOB_DAT)");
	free_object(&test);

	/* A number nobody knows is written as a number. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, 99, test.start, 0);
	link_refused(&test, "relocation type is not handled (R_386_99)");
	free_object(&test);
}

/* R_386_NONE uses no symbol: an undefined name it refers to is no error. */
static void
test_none_uses_nothing(void)
{
	static const unsigned char text[8] = { 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa };
	struct test_object test;
	struct output_facts *facts;

	/* A NONE against the undefined other_function. */
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_NONE, test.other_function, 0);
	facts = zc_xmalloc(sizeof(*facts));
	link_ok(&test, facts);

	/* Nothing was written. */
	CHECK_U64(facts->bytes[TEXT_OFFSET], 0xaa);
	free(facts);
	free_object(&test);
}

/* Reads the value of a symbol of the output file's .symtab by name; 0 when there is none. */
static uint32_t
symbol_value(
	const struct output_facts *facts,
	const char *wanted)
{
	const unsigned char *bytes;
	const unsigned char *header;
	const unsigned char *symbols;
	const unsigned char *strings;
	const char *name;
	uint32_t section_offset;
	uint32_t section_count;
	uint32_t section_size;
	uint32_t index;
	uint32_t symbol_index;
	uint32_t symbol_count;
	uint32_t symbol_offset;
	uint32_t symbol_bytes;
	uint32_t string_offset;

	/* The section headers. */
	bytes = facts->bytes;
	section_offset = get32(bytes + 32);
	section_size = get16(bytes + 46);
	section_count = get16(bytes + 48);
	symbol_offset = 0;
	symbol_bytes = 0;
	string_offset = 0;

	/* The symbol table and its strings (the table's link is the strings' section). */
	for (index = 1;
	     index < section_count;
	     index++) {
		header = bytes + section_offset + index * section_size;
		if (get32(header + 4) != 2U)
			continue;
		symbol_offset = get32(header + 16);
		symbol_bytes = get32(header + 20);
		header = bytes + section_offset + get32(header + 24) * section_size;
		string_offset = get32(header + 16);
	}
	if (symbol_offset == 0 || symbol_offset + symbol_bytes > facts->length)
		return 0;

	/* The symbol named wanted. */
	symbols = bytes + symbol_offset;
	strings = bytes + string_offset;
	symbol_count = symbol_bytes / 16U;
	for (symbol_index = 1;
	     symbol_index < symbol_count;
	     symbol_index++) {
		name = (const char *)strings + get32(symbols + symbol_index * 16U);
		if (strcmp(name, wanted) == 0)
			return get32(symbols + symbol_index * 16U + 4U);
	}
	return 0;
}

/* Runs a command of a host program of the tools: the exit status, or -1 when it cannot be run. */
static int
run_tool(
	const char *tool,
	const char *arguments)
{
	const char *binary;
	char command[4200];
	int status;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return -1;
	CHECK(strlen(binary) + strlen(tool) + strlen(arguments) + 32U < sizeof(command));
	sprintf(command, "'%s/%s' %s > /dev/null 2>&1", binary, tool, arguments);
	status = system(command);
	if (status == -1)
		return -1;
	return (status >> 8) & 0xff;
}

/*
 * Assembles a thread-local sequence of the tools' own assembler and links it: the whole way from the source text
 * to the bytes.
 *
 * The expected bytes: leal x@tlsgd(,%ebx,1), %eax and call ___tls_get_addr@PLT (12 bytes) become the load of the
 * thread pointer and subl $4, %eax (x is the only word of the template, 4 below the thread pointer);
 * movl x@gotntpoff(%ebx), %ecx becomes movl $-4, %ecx (c7 c1 fc ff ff ff); movl %gs:x@ntpoff, %edx is a field of
 * -4 (65 8b 15 fc ff ff ff); leal x@dtpoff(%eax), %edx has the field -4 (8d 90 fc ff ff ff).
 */
static void
test_assembled_sequences(void)
{
	static const unsigned char expected[31] = {
		0x65, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x81, 0xe8, 0x04, 0x00, 0x00, 0x00,
		0xc7, 0xc1, 0xfc, 0xff, 0xff, 0xff,
		0x65, 0x8b, 0x15, 0xfc, 0xff, 0xff, 0xff,
		0x8d, 0x90, 0xfc, 0xff, 0xff, 0xff
	};
	static const char source[] =
		"\t.text\n\t.globl _start\n_start:\n"
		"\tleal x@tlsgd(,%ebx,1), %eax\n\tcall ___tls_get_addr@PLT\n"
		"\tmovl x@gotntpoff(%ebx), %ecx\n"
		"\tmovl %gs:x@ntpoff, %edx\n"
		"\tleal x@dtpoff(%eax), %edx\n"
		"\t.section .tdata,\"awT\",@progbits\n\t.globl x\n\t.type x,@object\nx:\t.long 1\n";
	struct output_facts *facts;
	char assembly[256];
	char object[256];
	char output[256];
	char arguments[1024];

	/* The files of the program. */
	file_path(assembly, sizeof(assembly), "tls.s");
	file_path(object, sizeof(object), "tls.o");
	file_path(output, sizeof(output), "tls.out");
	CHECK_I64(zc_file_write(assembly, source, strlen(source), 0644), 0);

	/* The assembler and the linker as programs. */
	sprintf(arguments, "--target=i386 '%s' -o '%s'", assembly, object);
	CHECK_I64(run_tool("as", arguments), 0);
	sprintf(arguments, "-m elf_i386 -static -o '%s' '%s'", output, object);
	CHECK_I64(run_tool("ld", arguments), 0);

	/* The bytes of the program. */
	facts = zc_xmalloc(sizeof(*facts));
	facts->length = read_file(output, facts->bytes);
	CHECK(facts->length > TEXT_OFFSET + sizeof(expected));
	if (facts->length > TEXT_OFFSET + sizeof(expected))
		CHECK_MEM(facts->bytes + TEXT_OFFSET, expected, sizeof(expected));
	free(facts);
	remove(output);
	remove(object);
	remove(assembly);
}

/* Runs a shell command and keeps what it prints (stdout and stderr) as a text; returns its exit status, or -1 when it cannot be run. */
static int
run_capture(
	const char *command,
	char *output,
	size_t size)
{
	FILE *pipe;
	size_t length;
	int status;

	/* The command's output, as much as fits. */
	pipe = popen(command, "r");
	CHECK(pipe != NULL);
	if (pipe == NULL)
		return -1;

	length = fread(output, 1, size - 1U, pipe);
	output[length] = 0;
	status = pclose(pipe);
	if (status == -1)
		return -1;

	return (status >> 8) & 0xff;
}

/*
 * Reads the relocation lines of an elfdump listing one after the other and counts the general-dynamic ones: each
 * R_386_TLS_GD must be followed at once by an R_386_PLT32 against the undefined ___tls_get_addr, 5 bytes on (the
 * call's field follows the 4-byte field of the lea), because the linker's rewriting of the sequence takes the call's
 * relocation from there.  Returns the number of pairs, or -1 when a general-dynamic relocation has no such partner.
 */
static int
count_general_dynamic_pairs(
	const char *listing)
{
	char line[256];
	char type[64];
	char name[64];
	const char *cursor;
	const char *end;
	size_t length;
	unsigned long offset;
	unsigned long gd_offset;
	int expecting;
	int pairs;

	pairs = 0;
	expecting = 0;
	gd_offset = 0;
	cursor = listing;
	while (*cursor != 0) {
		end = strchr(cursor, '\n');
		length = end != NULL ? (size_t)(end - cursor) : strlen(cursor);
		if (length >= sizeof(line))
			length = sizeof(line) - 1U;
		memcpy(line, cursor, length);
		line[length] = 0;
		cursor += length;
		if (*cursor == '\n')
			cursor++;

		/* Only the relocation lines: "reloc SECTION offset=0xN type=NAME(NUMBER) symbol="NAME"". */
		if (strncmp(line, "reloc ", 6) != 0)
			continue;

		offset = 0;
		type[0] = 0;
		name[0] = 0;
		if (sscanf(strstr(line, "offset="), "offset=0x%lx type=%63[^(]", &offset, type) != 2)
			continue;
		if (strstr(line, "symbol=\"") != NULL)
			sscanf(strstr(line, "symbol=\""), "symbol=\"%63[^\"]", name);

		/* The partner of a general-dynamic relocation is the next one. */
		if (expecting) {
			if (strcmp(type, "R_386_PLT32") != 0 || strcmp(name, "___tls_get_addr") != 0 || offset != gd_offset + 5UL)
				return -1;
			pairs++;
			expecting = 0;
			continue;
		}

		if (strcmp(type, "R_386_TLS_GD") == 0) {
			gd_offset = offset;
			expecting = 1;
		}
	}

	if (expecting)
		return -1;

	return pairs;
}

/* Finds the offset of the first relocation of the type against the symbol in an elfdump listing, or -1. */
static long
find_listed_relocation(
	const char *listing,
	const char *type_name,
	const char *symbol)
{
	char wanted[160];
	const char *cursor;
	const char *line_end;
	const char *at;
	unsigned long offset;

	sprintf(wanted, "type=%s(", type_name);
	cursor = listing;
	while (*cursor != 0) {
		line_end = strchr(cursor, '\n');
		if (line_end == NULL)
			line_end = cursor + strlen(cursor);

		/* The line is a relocation of the type, against the symbol named. */
		if (strncmp(cursor, "reloc ", 6) == 0) {
			at = strstr(cursor, wanted);
			if (at != NULL && at < line_end) {
				sprintf(wanted, "symbol=\"%s\"", symbol);
				if (strstr(cursor, wanted) != NULL && strstr(cursor, wanted) < line_end) {
					at = strstr(cursor, "offset=0x");
					offset = 0;
					sscanf(at, "offset=0x%lx", &offset);
					return (long)offset;
				}

				sprintf(wanted, "type=%s(", type_name);
			}
		}

		cursor = line_end;
		if (*cursor == '\n')
			cursor++;
	}

	return -1;
}

/* Tells whether the bytes hold the pattern anywhere. */
static int
contains_bytes(
	const unsigned char *bytes,
	size_t length,
	const unsigned char *pattern,
	size_t pattern_length)
{
	size_t position;

	for (position = 0;
	     position + pattern_length <= length;
	     position++) {
		if (memcmp(bytes + position, pattern, pattern_length) == 0)
			return 1;
	}

	return 0;
}

/*
 * The compiler's own general-dynamic sequences, from C source through the whole tool chain: the object of position-independent
 * code makes each access a pair of relocations the linker reads (R_386_TLS_GD, then the PLT32 of the undefined
 * ___tls_get_addr 5 bytes on), a static link rewrites the pair to local-exec, a link of a shared object gives each symbol a
 * pair of words in the table with R_386_TLS_DTPMOD32 and R_386_TLS_DTPOFF32 and the function a PLT slot, and an object made
 * for an executable has no general-dynamic relocation at all.
 *
 * The expected bytes: the template is a (4 bytes, .tdata) and b (16 bytes, .tbss), 20 bytes, so the thread pointer is 20
 * bytes past its start, a is at -20 and b at -16; the rewritten sequence is movl %gs:0, %eax (65 a1 00 00 00 00) and subl
 * $distance, %eax (81 e8 imm32): 0x14 for a, and 0x10 for b with the offset 8 into the object added after it (83 c0 08).
 */
static void
test_compiled_general_dynamic(void)
{
	static const unsigned char rewritten_a[12] = {
		0x65, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x81, 0xe8, 0x14, 0x00, 0x00, 0x00
	};
	static const unsigned char rewritten_b[15] = {
		0x65, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x81, 0xe8, 0x10, 0x00, 0x00, 0x00, 0x83, 0xc0, 0x08
	};
	static const char source[] =
		"_Thread_local int a = 3;\n_Thread_local int b[4];\n"
		"int get(void) { return a; }\nint *getb(void) { return &b[2]; }\n";
	const char *binary;
	char source_path[256];
	char object[256];
	char executable_object[256];
	char output[256];
	char command[2048];
	char listing[16384];
	struct output_facts *facts;
	long dtpmod;
	long dtpoff;
	int status;

	/* Without the tools there is nothing to run. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return;
	sprintf(command, "%s/elfdump", binary);
	status = access(command, X_OK);
	if (status != 0) {
		printf("  test_compiled_general_dynamic: elfdump is not built (run-host.sh builds it)\n");
		CHECK(status == 0);
		return;
	}

	file_path(source_path, sizeof(source_path), "gd.c");
	file_path(object, sizeof(object), "gd.o");
	file_path(executable_object, sizeof(executable_object), "gd-exec.o");
	file_path(output, sizeof(output), "gd.out");
	CHECK_I64(zc_file_write(source_path, source, strlen(source), 0644), 0);

	/* The object of position-independent code: two accesses, two pairs, and no other thread-local model. */
	sprintf(command, "'%s/cc' --target i386 --sysroot /nonexistent -std=c17 -c -fPIC '%s' -o '%s' 2>&1 && '%s/elfdump' -r '%s' 2>&1", binary, source_path, object, binary, object);
	status = run_capture(command, listing, sizeof(listing));
	CHECK_I64(status, 0);
	CHECK_I64(count_general_dynamic_pairs(listing), 2);
	CHECK(strstr(listing, "R_386_TLS_LE") == NULL);
	CHECK(strstr(listing, "R_386_TLS_IE") == NULL);

	/* A static link rewrites each pair to local-exec. */
	sprintf(command, "'%s/ld' -m elf_i386 -static -e get -o '%s' '%s' 2>&1", binary, output, object);
	status = run_capture(command, listing, sizeof(listing));
	CHECK_I64(status, 0);
	facts = zc_xmalloc(sizeof(*facts));
	facts->length = read_file(output, facts->bytes);
	CHECK(facts->length > TEXT_OFFSET + 96U);
	if (facts->length > TEXT_OFFSET + 96U) {
		CHECK(contains_bytes(facts->bytes + TEXT_OFFSET, 96U, rewritten_a, sizeof(rewritten_a)));
		CHECK(contains_bytes(facts->bytes + TEXT_OFFSET, 96U, rewritten_b, sizeof(rewritten_b)));
	}
	free(facts);
	remove(output);

	/* A link of a shared object: each symbol's pair of words is filled by the dynamic linker, and the lookup function is called through the PLT. */
	sprintf(command, "'%s/ld' -m elf_i386 -shared -o '%s' '%s' 2>&1 && '%s/elfdump' -r '%s' 2>&1", binary, output, object, binary, output);
	status = run_capture(command, listing, sizeof(listing));
	CHECK_I64(status, 0);
	dtpmod = find_listed_relocation(listing, "R_386_TLS_DTPMOD32", "a");
	dtpoff = find_listed_relocation(listing, "R_386_TLS_DTPOFF32", "a");
	CHECK(dtpmod > 0);
	CHECK_I64(dtpoff, dtpmod + 4);
	dtpmod = find_listed_relocation(listing, "R_386_TLS_DTPMOD32", "b");
	dtpoff = find_listed_relocation(listing, "R_386_TLS_DTPOFF32", "b");
	CHECK(dtpmod > 0);
	CHECK_I64(dtpoff, dtpmod + 4);
	CHECK(find_listed_relocation(listing, "R_386_JUMP_SLOT", "___tls_get_addr") > 0);
	remove(output);

	/* An object made for an executable has the offsets as constants and no lookup. */
	sprintf(command, "'%s/cc' --target i386 --sysroot /nonexistent -std=c17 -c '%s' -o '%s' 2>&1 && '%s/elfdump' -r '%s' 2>&1", binary, source_path, executable_object, binary, executable_object);
	status = run_capture(command, listing, sizeof(listing));
	CHECK_I64(status, 0);
	CHECK(strstr(listing, "R_386_TLS_GD") == NULL);
	CHECK(strstr(listing, "___tls_get_addr") == NULL);
	CHECK(find_listed_relocation(listing, "R_386_TLS_LE", "a") >= 0);

	/* Code for a shared object that is not position independent cannot name the pairs: it is refused, and no object is left. */
	sprintf(command, "'%s/cc' --target i386 --sysroot /nonexistent -std=c17 -c -shared -fno-pic '%s' -o '%s' 2>&1", binary, source_path, executable_object);
	remove(executable_object);
	status = run_capture(command, listing, sizeof(listing));
	CHECK(strstr(listing, "needs position-independent code") != NULL);
	CHECK(access(executable_object, F_OK) != 0);

	remove(object);
	remove(executable_object);
	remove(source_path);
}

/*
 * Links a program with the library of the platform, as the real programs are linked.
 *
 * The platform's sysroot is the main checkout's (its libc.a holds relocations of types 1, 2, 4 and 17: R_386_32,
 * PC32, PLT32 and TLS_LE); a build without it says so and does not count the link as done.  hello calls puts with
 * the address of a string:
 *   main:  68 <message>   pushl $message
 *          e8 <puts - (main + 10)>   call puts
 * The test checks the call lands on puts, the push holds an address inside .rodata that starts the string, and the
 * template and the entry point are those of a link with the C library.
 */
static void
test_hello_link(void)
{
	static const char source[] =
		"\t.text\n\t.globl main\n\t.type main,@function\nmain:\n"
		"\tpushl $message\n\tcall puts\n\taddl $4, %esp\n\txorl %eax, %eax\n\tret\n"
		"\t.size main, . - main\n\t.section .rodata\nmessage:\n\t.asciz \"hello, world\"\n";
	struct output_facts *facts;
	const char *sysroot;
	char library[512];
	char startup[512];
	char runtime[512];
	char assembly[256];
	char object[256];
	char output[256];
	char arguments[4096];
	uint32_t main_address;
	uint32_t puts_address;
	uint32_t message_address;
	uint32_t start_address;
	uint32_t main_offset;
	uint32_t message_offset;
	const unsigned char *code;

	/* The sysroot of the platform, from the environment or the tree's own build. */
	sysroot = getenv("ZCC_I386_SYSROOT");
	if (sysroot == NULL || sysroot[0] == '\0')
		sysroot = "build/pc9801ns/sysroot";
	sprintf(library, "%s/usr/lib/libc.a", sysroot);
	sprintf(startup, "%s/usr/lib/crt0.o", sysroot);
	sprintf(runtime, "%s/usr/lib/libzedbsd-compiler-rt.a", sysroot);
	if (access(library, R_OK) != 0 || access(startup, R_OK) != 0 || access(runtime, R_OK) != 0) {
		printf("test_ld_i386: hello link NOT DONE (no sysroot at %s)\n", sysroot);
		return;
	}

	/* The program's object. */
	file_path(assembly, sizeof(assembly), "hello.s");
	file_path(object, sizeof(object), "hello.o");
	file_path(output, sizeof(output), "hello.out");
	CHECK_I64(zc_file_write(assembly, source, strlen(source), 0644), 0);
	sprintf(arguments, "--target=i386 '%s' -o '%s'", assembly, object);
	CHECK_I64(run_tool("as", arguments), 0);

	/* The link with the start-up object and the libraries. */
	sprintf(arguments, "-m elf_i386 -static -o '%s' '%s' '%s' '%s' '%s'", output, startup, object, library, runtime);
	CHECK_I64(run_tool("ld", arguments), 0);
	facts = zc_xmalloc(sizeof(*facts));
	facts->length = read_file(output, facts->bytes);
	CHECK(facts->length > TEXT_OFFSET);
	if (facts->length > TEXT_OFFSET) {
		read_facts(facts);

		/* The file is an i386 executable whose entry point is the start-up code's _start, at the start of .text. */
		CHECK_U64(facts->bytes[4], 1);
		CHECK_U64(facts->bytes[16], 2);
		CHECK_U64(facts->bytes[18], 3);
		start_address = symbol_value(facts, "_start");
		CHECK(start_address != 0);
		CHECK_U64(get32(facts->bytes + 24), start_address);
		CHECK_U64(start_address, facts->text_address);

		/* The library has thread-local data, so the template exists. */
		CHECK(facts->tls_memory_size > 0);

		/* main's call lands on puts, and its push is the address of the string. */
		main_address = symbol_value(facts, "main");
		puts_address = symbol_value(facts, "puts");
		CHECK(main_address != 0);
		CHECK(puts_address != 0);
		main_offset = main_address - (uint32_t)facts->text_address + (uint32_t)facts->text_offset;
		CHECK(main_offset + 10U <= facts->length);
		if (main_offset + 10U <= facts->length) {
			code = facts->bytes + main_offset;
			CHECK_U64(code[0], 0x68);
			message_address = get32(code + 1);
			CHECK_U64(code[5], 0xe8);
			CHECK_U64(get32(code + 6), (uint32_t)(puts_address - (main_address + 10U)));

			/* The string is where the push says: in the file at the address's offset in the read-only segment (.rodata is in the first, which maps the file from its start). */
			message_offset = message_address - 0x400000U;
			CHECK(message_offset + 13U <= facts->length);
			if (message_offset + 13U <= facts->length)
				CHECK_STR((const char *)facts->bytes + message_offset, "hello, world");
		}
	}
	free(facts);
	remove(output);
	remove(object);
	remove(assembly);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_got();
	test_got32x();
	test_got_start();
	test_local_exec();
	test_initial_exec_rewrite();
	test_initial_exec_slot();
	test_our_exec_sequences();
	test_dynamic_sequences();
	test_tls_refused();
	test_dynamic_types_refused();
	test_none_uses_nothing();
	test_assembled_sequences();
	test_compiled_general_dynamic();
	test_hello_link();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_i386");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
