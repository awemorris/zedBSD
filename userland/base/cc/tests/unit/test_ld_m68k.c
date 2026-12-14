/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the m68k relocations of the linker in a static executable, through the linker's core: the
 * symbols of several sections and several objects, a local symbol, a section symbol, a weak undefined symbol, the
 * relocation that does nothing, the refusal of a thread-local symbol and an undefined one, and the link of the
 * tree's crt0-m68k.S with an object that defines the three functions it calls.
 *
 * The objects are made in memory (and crt0 is preprocessed and assembled), so the bytes around each field are the
 * ones the test chooses.  The expected values are worked out by hand from the formulas S + A and S + A - P and
 * from the facts read back from the output's section headers (where .text, .data and .bss are); every field is
 * big endian.  The static base of the target is 0x40400000 and .text is one page above it.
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
#include "cpp/pp.h"
#include "ld/ld.h"

/* The most bytes of an output file or a diagnostic these tests keep. */
#define FILE_MAX 0x8000U

/* The address of the first byte of .text in a static link: the target's base and one page. */
#define TEXT_ADDRESS 0x40401000UL

/* The size of the .text, the .data and the .bss of the first test object. */
#define TEXT_SIZE 24U
#define DATA_SIZE 16U
#define BSS_SIZE 16U

/*
 * The facts of an output file the expectations need: where the sections are and the entry point.
 */
struct output_facts {
	unsigned char bytes[FILE_MAX];
	size_t length;
	uint32_t entry;
	uint32_t text_address;
	uint32_t text_offset;
	uint32_t text_size;
	uint32_t data_address;
	uint32_t data_offset;
	uint32_t bss_address;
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
	sprintf(path, "%s/zcc-ldm68k-%lu-%s", directory, (unsigned long)getpid(), tag);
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

/* Reads a big-endian 32-bit word. */
static uint32_t
get32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* Most significant byte first. */
	value = (uint32_t)bytes[0] << 24;
	value |= (uint32_t)bytes[1] << 16;
	value |= (uint32_t)bytes[2] << 8;
	value |= (uint32_t)bytes[3];
	return value;
}

/* Reads a big-endian 16-bit word. */
static uint32_t
get16(
	const unsigned char *bytes)
{
	/* Most significant byte first. */
	return ((uint32_t)bytes[0] << 8) | (uint32_t)bytes[1];
}

/*
 * Reads the entry point and the section headers of an ELF32 big-endian file into facts.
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
	uint32_t index;

	/* The tables of the headers. */
	bytes = facts->bytes;
	facts->entry = 0;
	facts->text_address = 0;
	facts->text_offset = 0;
	facts->text_size = 0;
	facts->data_address = 0;
	facts->data_offset = 0;
	facts->bss_address = 0;
	CHECK(facts->length > 52U);
	if (facts->length <= 52U)
		return;
	facts->entry = get32(bytes + 24);
	section_offset = get32(bytes + 32);
	section_size = get16(bytes + 46);
	section_count = get16(bytes + 48);
	string_index = get16(bytes + 50);
	CHECK(section_offset + section_count * section_size <= facts->length);
	if (section_offset + section_count * section_size > facts->length)
		return;

	/* The names of the sections. */
	header = bytes + section_offset + string_index * section_size;
	names = bytes + get32(header + 16);

	/* The sections the expectations need (a section header is name, type, flags, address, offset, size). */
	for (index = 1;
	     index < section_count;
	     index++) {
		header = bytes + section_offset + index * section_size;
		name = (const char *)names + get32(header);
		if (strcmp(name, ".text") == 0) {
			facts->text_address = get32(header + 12);
			facts->text_offset = get32(header + 16);
			facts->text_size = get32(header + 20);
		}
		if (strcmp(name, ".data") == 0) {
			facts->data_address = get32(header + 12);
			facts->data_offset = get32(header + 16);
		}
		if (strcmp(name, ".bss") == 0)
			facts->bss_address = get32(header + 12);
	}
}

/* Adds a section of the size to the object, filled with the byte (a NOBITS section holds nothing). */
static uint32_t
add_section(
	struct zc_obj *object,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	uint64_t size,
	unsigned char fill)
{
	struct zc_obj_section *section;
	uint32_t index;
	uint64_t position;

	/* The section, with the bytes the relocations are written over. */
	index = zc_obj_add_section(object, name, type, flags, align, 0);
	section = zc_obj_section_at(object, index);
	section->size = size;
	if (type != ZC_SHT_NOBITS) {
		for (position = 0;
		     position < size;
		     position++)
			zc_buf_putc(&section->data, fill);
	}
	return index;
}

/* Makes an empty m68k object. */
static struct zc_obj *
new_object(void)
{
	struct zc_obj *object;

	/* The object is on the heap. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_m68k);
	return object;
}

/* Frees an object made by new_object. */
static void
free_object(
	struct zc_obj *object)
{
	/* The object and the memory made for it. */
	zc_obj_free(object);
	free(object);
}

/*
 * Links the objects as a static executable.
 *
 * Returns lk_link's status; the output (if any) is read into facts, the diagnostics into text.
 */
static int
link_objects(
	struct zc_obj **objects,
	unsigned count,
	struct output_facts *facts,
	char *text,
	size_t text_size)
{
	struct lk_options options;
	struct lk_input inputs[2];
	struct zc_diag diag;
	FILE *log;
	char output[256];
	unsigned index;
	int status;

	/* The real relocation part of the target: no override. */
	CHECK(count <= 2U);
	lk_options_init(&options, &zc_target_m68k);
	options.kind = LK_OUTPUT_EXEC;
	file_path(output, sizeof(output), "out");
	options.output = output;
	memset(inputs, 0, sizeof(inputs));
	for (index = 0;
	     index < count;
	     index++) {
		inputs[index].object = objects[index];
		inputs[index].name = index == 0 ? "first.o" : "second.o";
	}

	/* The link, with its diagnostics kept. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ld_m68k", log);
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

/* Links one object and checks that the link fails with the message and leaves no output. */
static void
link_refused(
	struct zc_obj *object,
	const char *message)
{
	struct output_facts *facts;
	struct zc_obj *objects[1];
	char text[1024];
	int status;

	/* The facts are large, so they are on the heap. */
	facts = zc_xmalloc(sizeof(*facts));
	objects[0] = object;

	/* The link fails with the diagnostic and leaves no output. */
	status = link_objects(objects, 1, facts, text, sizeof(text));
	CHECK_I64(status, -1);
	CHECK_U64(facts->length, 0);
	CHECK(strstr(text, message) != NULL);
	if (strstr(text, message) == NULL)
		printf("expected \"%s\" in: %s\n", message, text);
	free(facts);
}

/* Checks that the 32-bit field at the position of the bytes holds the value. */
static void
check_word(
	const unsigned char *bytes,
	uint32_t expected)
{
	/* Four bytes, most significant first. */
	CHECK_U64(get32(bytes), expected);
}

/*
 * Two objects with sections of their own: .text, .data and .bss, a local symbol, a section symbol, a weak
 * undefined symbol and a relocation that does nothing against a name nobody defines.
 *
 * The first object is 24 bytes of .text, 16 of .data and 16 of .bss; the second is 8 bytes of .text, which comes
 * after the first's at T + 24 (T the address of .text, D that of .data, B that of .bss).  Worked by hand:
 *   first .text
 *     0  R_68K_32    data_global + 0   = D + 4          (data_global is at 4 of the first .data)
 *     4  R_68K_PC32  second_fn - 4     = (T + 28) - 4 - (T + 4)       = 20
 *     8  R_68K_32    local_data + 2    = D + 2          (local_data is a local symbol at 0 of .data)
 *    12  R_68K_32    .data + 8         = D + 8          (the section symbol)
 *    16  R_68K_32    weak_missing + 16 = 0 + 16 = 16    (an undefined weak symbol is 0)
 *    20  R_68K_NONE  nowhere           = nothing written, and nowhere needs no definition
 *   first .data
 *     0  R_68K_32    _start            = T
 *     4  R_68K_32    second_fn + 2     = T + 28 + 2     (second_fn is at 4 of the second .text)
 *     8  R_68K_PC32  _start            = T - (D + 8)
 *    12  R_68K_32    bss_global        = B + 4          (bss_global is at 4 of .bss)
 *   second .text
 *     0  R_68K_PC32  _start            = T - (T + 24)   = -24
 */
static void
test_sections(void)
{
	struct output_facts *facts;
	struct zc_obj *first;
	struct zc_obj *second;
	struct zc_obj *objects[2];
	const unsigned char *text;
	const unsigned char *data;
	char message[1024];
	uint32_t first_text;
	uint32_t first_data;
	uint32_t first_bss;
	uint32_t second_text;
	uint32_t start;
	uint32_t data_global;
	uint32_t local_data;
	uint32_t data_section;
	uint32_t bss_global;
	uint32_t weak_missing;
	uint32_t nowhere;
	uint32_t second_fn;
	uint32_t second_start;
	uint32_t text_address;
	uint32_t data_address;
	uint32_t bss_address;
	int status;

	/* The first object: its three sections and the symbols the relocations name. */
	first = new_object();
	first_text = add_section(first, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, TEXT_SIZE, 0xaa);
	first_data = add_section(first, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, DATA_SIZE, 0x55);
	first_bss = add_section(first, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, BSS_SIZE, 0);
	start = zc_obj_add_symbol(first, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, first_text, 0, 4);
	data_global = zc_obj_add_symbol(first, "data_global", ZC_STB_GLOBAL, ZC_STT_OBJECT, first_data, 4, 4);
	local_data = zc_obj_add_symbol(first, "local_data", ZC_STB_LOCAL, ZC_STT_OBJECT, first_data, 0, 4);
	data_section = zc_obj_add_symbol(first, "", ZC_STB_LOCAL, ZC_STT_SECTION, first_data, 0, 0);
	bss_global = zc_obj_add_symbol(first, "bss_global", ZC_STB_GLOBAL, ZC_STT_OBJECT, first_bss, 4, 4);
	weak_missing = zc_obj_add_symbol(first, "weak_missing", ZC_STB_WEAK, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	nowhere = zc_obj_add_symbol(first, "nowhere", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	second_fn = zc_obj_add_symbol(first, "second_fn", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(first, first_text, 0, ZC_R_68K_32, data_global, 0);
	zc_obj_add_reloc(first, first_text, 4, ZC_R_68K_PC32, second_fn, -4);
	zc_obj_add_reloc(first, first_text, 8, ZC_R_68K_32, local_data, 2);
	zc_obj_add_reloc(first, first_text, 12, ZC_R_68K_32, data_section, 8);
	zc_obj_add_reloc(first, first_text, 16, ZC_R_68K_32, weak_missing, 16);
	zc_obj_add_reloc(first, first_text, 20, ZC_R_68K_NONE, nowhere, 0);
	zc_obj_add_reloc(first, first_data, 0, ZC_R_68K_32, start, 0);
	zc_obj_add_reloc(first, first_data, 4, ZC_R_68K_32, second_fn, 2);
	zc_obj_add_reloc(first, first_data, 8, ZC_R_68K_PC32, start, 0);
	zc_obj_add_reloc(first, first_data, 12, ZC_R_68K_32, bss_global, 0);

	/* The second object: 8 bytes of .text with second_fn at 4, and a reference to _start. */
	second = new_object();
	second_text = add_section(second, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 8, 0xbb);
	zc_obj_add_symbol(second, "second_fn", ZC_STB_GLOBAL, ZC_STT_FUNC, second_text, 4, 4);
	second_start = zc_obj_add_symbol(second, "_start", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(second, second_text, 0, ZC_R_68K_PC32, second_start, 0);

	/* The link is clean and makes a file whose entry is the start of the first .text. */
	facts = zc_xmalloc(sizeof(*facts));
	objects[0] = first;
	objects[1] = second;
	status = link_objects(objects, 2, facts, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_STR(message, "");
	CHECK(facts->length > 0x1000U);
	CHECK_U64(facts->text_address, TEXT_ADDRESS);
	CHECK_U64(facts->entry, TEXT_ADDRESS);
	CHECK_U64(facts->text_size, TEXT_SIZE + 8U);
	CHECK(facts->data_address >= TEXT_ADDRESS + TEXT_SIZE + 8U);
	CHECK_U64(facts->data_address % 4U, 0);
	CHECK(facts->bss_address >= facts->data_address + DATA_SIZE);
	CHECK_U64(facts->bss_address % 4U, 0);
	if (status == 0 && facts->length > 0x1000U && facts->data_offset + DATA_SIZE <= facts->length) {
		text_address = facts->text_address;
		data_address = facts->data_address;
		bss_address = facts->bss_address;
		text = facts->bytes + facts->text_offset;
		data = facts->bytes + facts->data_offset;

		/* The first .text. */
		check_word(text + 0, data_address + 4U);
		check_word(text + 4, 20U);
		check_word(text + 8, data_address + 2U);
		check_word(text + 12, data_address + 8U);
		check_word(text + 16, 16U);
		check_word(text + 20, 0xaaaaaaaaU);

		/* The first .data. */
		check_word(data + 0, text_address);
		check_word(data + 4, text_address + 28U + 2U);
		check_word(data + 8, text_address - (data_address + 8U));
		check_word(data + 12, bss_address + 4U);

		/* The second .text, after the first's: the relocation at its start, and the bytes it left alone. */
		check_word(text + TEXT_SIZE + 0, 0xffffffe8U);
		check_word(text + TEXT_SIZE + 4, 0xbbbbbbbbU);
	}
	free(facts);
	free_object(first);
	free_object(second);
}

/* The refusals of the linker's core and of the m68k part for names and sections. */
static void
test_refusals(void)
{
	struct zc_obj *object;
	uint32_t text;
	uint32_t tdata;
	uint32_t data;
	uint32_t start;
	uint32_t missing;
	uint32_t tls_symbol;
	uint32_t tls_section;
	struct output_facts *facts;
	struct zc_obj *objects[1];
	char message[1024];
	int status;

	/* A strong reference to a name nobody defines is an error. */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 8, 0xaa);
	zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0, 4);
	missing = zc_obj_add_symbol(object, "missing", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(object, text, 0, ZC_R_68K_32, missing, 0);
	link_refused(object, "missing");
	free_object(object);

	/* An absolute address of a thread-local symbol is not an address: refused, for the symbol and for its section's symbol. */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 8, 0xaa);
	tdata = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 8, 0x11);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 4, 0);
	zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0, 4);
	tls_symbol = zc_obj_add_symbol(object, "tls_value", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 4, 4);
	zc_obj_add_reloc(object, text, 0, ZC_R_68K_32, tls_symbol, 0);
	link_refused(object, "thread-local symbol `tls_value'");
	free_object(object);

	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 8, 0xaa);
	tdata = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 8, 0x11);
	zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0, 4);
	tls_section = zc_obj_add_symbol(object, ".tdata", ZC_STB_LOCAL, ZC_STT_SECTION, tdata, 0, 0);
	zc_obj_add_reloc(object, text, 4, ZC_R_68K_PC32, tls_section, 0);
	link_refused(object, "against the thread-local symbol");
	free_object(object);

	/* A symbol of the thread-local type is refused wherever it is defined, even in an ordinary section. */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 8, 0xaa);
	data = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 8, 0x55);
	zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0, 4);
	tls_symbol = zc_obj_add_symbol(object, "odd_tls", ZC_STB_GLOBAL, ZC_STT_TLS, data, 0, 4);
	zc_obj_add_reloc(object, text, 0, ZC_R_68K_32, tls_symbol, 0);
	link_refused(object, "thread-local symbol `odd_tls'");
	free_object(object);

	/* The local-exec offset is of a thread-local symbol only: an ordinary symbol is refused, and the message says which type. */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 8, 0xaa);
	start = zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0, 4);
	zc_obj_add_reloc(object, text, 0, ZC_R_68K_TLS_LE32, start, 0);
	link_refused(object, "relocation type 37 against the symbol `_start' that is not thread-local");
	free_object(object);

	/* The other thread-local types of the psABI are not handled even against an ordinary symbol, and say which type. */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 8, 0xaa);
	start = zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0, 4);
	zc_obj_add_reloc(object, text, 0, ZC_R_68K_TLS_LE16, start, 0);
	link_refused(object, "relocation type is not handled (type 38)");
	free_object(object);

	/* A relocation that does nothing is no use of the thread-local symbol it names: the link succeeds. */
	object = new_object();
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 8, 0xaa);
	tdata = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 8, 0x11);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 4, 0);
	zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0, 4);
	tls_symbol = zc_obj_add_symbol(object, "tls_value", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 4, 4);
	zc_obj_add_reloc(object, text, 0, ZC_R_68K_NONE, tls_symbol, 0);
	facts = zc_xmalloc(sizeof(*facts));
	objects[0] = object;
	status = link_objects(objects, 1, facts, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_STR(message, "");
	CHECK(facts->length > 0x1000U);
	if (facts->length > 0x1000U)
		check_word(facts->bytes + facts->text_offset, 0xaaaaaaaaU);
	free(facts);
	free_object(object);
}

/*
 * The local-exec offset of thread-local symbols (R_68K_TLS_LE32), against include/uapi/tls.h and the m68k TLS ABI.
 *
 * The first thread's block starts 0x7000 below the thread pointer, so the value of S + A is the symbol's distance from
 * the block's start (its place in the thread-local segment, which is aligned here, so no padding) less 0x7000.  The
 * object has 8 bytes of .tdata and 4 of .tbss, which follows at 8; the values are worked by hand:
 *   .text
 *     0  tdata_first + 0   = 0 - 0x7000       = 0xffff9000
 *     4  tdata_second + 0  = 4 - 0x7000       = 0xffff9004
 *     8  tdata_second + 4  = 4 + 4 - 0x7000   = 0xffff9008
 *    12  tbss_first + 0    = 8 - 0x7000       = 0xffff9008
 *    16  tbss_first + 2    = 8 + 2 - 0x7000   = 0xffff900a
 *    20  .tdata + 4        = 0 + 4 - 0x7000   = 0xffff9004    (the section's own symbol)
 *    24  tdata_second - 8  = 4 - 8 - 0x7000   = 0xffff8ffc    (a negative addend)
 */
static void
test_tls_local_exec(void)
{
	struct zc_obj *object;
	struct output_facts *facts;
	struct zc_obj *objects[1];
	const unsigned char *text;
	char message[1024];
	uint32_t text_section;
	uint32_t tdata;
	uint32_t tbss;
	uint32_t tdata_first;
	uint32_t tdata_second;
	uint32_t tbss_first;
	uint32_t tdata_section;
	int status;

	/* The object: the code, the two thread-local sections and the symbols the offsets name. */
	object = new_object();
	text_section = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 28, 0xaa);
	tdata = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 8, 0x11);
	tbss = add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 4, 0);
	zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text_section, 0, 4);
	tdata_first = zc_obj_add_symbol(object, "tdata_first", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 0, 4);
	tdata_second = zc_obj_add_symbol(object, "tdata_second", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 4, 4);
	tbss_first = zc_obj_add_symbol(object, "tbss_first", ZC_STB_GLOBAL, ZC_STT_TLS, tbss, 0, 4);
	tdata_section = zc_obj_add_symbol(object, ".tdata", ZC_STB_LOCAL, ZC_STT_SECTION, tdata, 0, 0);
	zc_obj_add_reloc(object, text_section, 0, ZC_R_68K_TLS_LE32, tdata_first, 0);
	zc_obj_add_reloc(object, text_section, 4, ZC_R_68K_TLS_LE32, tdata_second, 0);
	zc_obj_add_reloc(object, text_section, 8, ZC_R_68K_TLS_LE32, tdata_second, 4);
	zc_obj_add_reloc(object, text_section, 12, ZC_R_68K_TLS_LE32, tbss_first, 0);
	zc_obj_add_reloc(object, text_section, 16, ZC_R_68K_TLS_LE32, tbss_first, 2);
	zc_obj_add_reloc(object, text_section, 20, ZC_R_68K_TLS_LE32, tdata_section, 4);
	zc_obj_add_reloc(object, text_section, 24, ZC_R_68K_TLS_LE32, tdata_second, -8);

	/* The link is clean. */
	facts = zc_xmalloc(sizeof(*facts));
	objects[0] = object;
	status = link_objects(objects, 1, facts, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_STR(message, "");
	CHECK(facts->length > 0x1000U);

	/* Each field holds its distance from the thread pointer, big endian. */
	if (status == 0 && facts->length > 0x1000U) {
		text = facts->bytes + facts->text_offset;
		check_word(text + 0, 0xffff9000U);
		check_word(text + 4, 0xffff9004U);
		check_word(text + 8, 0xffff9008U);
		check_word(text + 12, 0xffff9008U);
		check_word(text + 16, 0xffff900aU);
		check_word(text + 20, 0xffff9004U);
		check_word(text + 24, 0xffff8ffcU);
	}
	free(facts);
	free_object(object);
}

/*
 * Preprocesses and assembles the tree's crt0-m68k.S the way the tree's build does and returns the object.
 */
static struct zc_obj *
assemble_crt0(void)
{
	struct pp_options options;
	struct pp_define define;
	struct pp_state *pp;
	struct zc_diag diag;
	struct zc_buf text;
	struct zc_obj *object;
	char *directory;
	char *root;
	char *path;
	char *include_directory;
	const char **entry;
	int status;

	/* The tree's root is five directories above this test's directory. */
	directory = zc_path_dirname(__FILE__);
	root = zc_path_join(directory, "../../../../..");
	path = zc_path_join(root, "src/libc/crt/crt0-m68k.S");
	include_directory = zc_path_join(root, "include");
	free(directory);

	/* The preprocessor is set up as the build's flags say: the tree's include directory, the one macro, no host headers. */
	zc_diag_init(&diag, "test_ld_m68k", stderr);
	pp_options_init(&options, &zc_target_m68k);
	options.assembler = 1;
	options.no_standard_includes = 1;
	entry = zc_vec_push(&options.include_dirs);
	*entry = include_directory;
	define.undefine = 0;
	define.text = "HAL_ARCH_M68K";
	*(struct pp_define *)zc_vec_push(&options.defines) = define;

	/* Preprocesses the file into one text with its line markers. */
	zc_buf_init(&text);
	pp = pp_open(&options, path, &diag);
	CHECK(pp != NULL);
	status = -1;
	if (pp != NULL) {
		status = pp_write_text(pp, 1, &text);
		pp_close(pp);
	}
	CHECK_I64(status, 0);
	pp_options_free(&options);
	free(include_directory);
	free(path);
	free(root);
	if (status != 0) {
		zc_buf_free(&text);
		return NULL;
	}

	/* Assembles the text for m68k. */
	object = new_object();
	status = as_assemble("crt0-m68k.S", (const char *)text.data, text.length, &zc_target_m68k, object, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);
	zc_buf_free(&text);
	if (status != 0) {
		free_object(object);
		return NULL;
	}
	return object;
}

/*
 * The tree's crt0 linked with the three functions it calls.
 *
 * crt0's .text is 108 bytes (the three functions are 54, 40 and 14 bytes, worked out from the instructions), so
 * the second object's 12-byte .text of 4-byte functions is at T + 108 (108 is a multiple of 4): __libc_init at
 * T + 108, main at T + 112, exit at T + 116.  crt0's three jsr instructions (4EB9 and an absolute address)
 * are at 18, 34 and 46 of _start, so their fields are at 20, 36 and 48 and hold those addresses.
 */
static void
test_crt0(void)
{
	struct output_facts *facts;
	struct zc_obj *crt0;
	struct zc_obj *functions;
	struct zc_obj *objects[2];
	const unsigned char *text;
	char message[1024];
	uint32_t text_index;
	int status;

	/* The three functions: rts and a nop each. */
	crt0 = assemble_crt0();
	CHECK(crt0 != NULL);
	if (crt0 == NULL)
		return;
	functions = new_object();
	text_index = add_section(functions, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 12, 0x4e);
	zc_obj_add_symbol(functions, "__libc_init", ZC_STB_GLOBAL, ZC_STT_FUNC, text_index, 0, 4);
	zc_obj_add_symbol(functions, "main", ZC_STB_GLOBAL, ZC_STT_FUNC, text_index, 4, 4);
	zc_obj_add_symbol(functions, "exit", ZC_STB_GLOBAL, ZC_STT_FUNC, text_index, 8, 4);

	/* The link is clean, enters at crt0's _start and fills the fields. */
	facts = zc_xmalloc(sizeof(*facts));
	objects[0] = crt0;
	objects[1] = functions;
	status = link_objects(objects, 2, facts, message, sizeof(message));
	CHECK_I64(status, 0);
	CHECK_STR(message, "");
	CHECK(facts->length > 0x1000U);
	CHECK_U64(facts->text_address, TEXT_ADDRESS);
	CHECK_U64(facts->entry, TEXT_ADDRESS);
	CHECK_U64(facts->text_size, 108U + 12U);
	if (status == 0 && facts->length > 0x1000U && facts->text_offset + 120U <= facts->length) {
		text = facts->bytes + facts->text_offset;

		/* The opcodes of the three jsr instructions stay, and the fields hold the addresses. */
		CHECK_U64(get16(text + 18), 0x4eb9U);
		CHECK_U64(get16(text + 34), 0x4eb9U);
		CHECK_U64(get16(text + 46), 0x4eb9U);
		check_word(text + 20, TEXT_ADDRESS + 108U);
		check_word(text + 36, TEXT_ADDRESS + 112U);
		check_word(text + 48, TEXT_ADDRESS + 116U);

		/* The end of _start is its own branch, bra.s to itself (60FE), and the functions are as they were. */
		CHECK_U64(get16(text + 52), 0x60feU);
		check_word(text + 108, 0x4e4e4e4eU);
	}
	free(facts);
	free_object(crt0);
	free_object(functions);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_sections();
	test_refusals();
	test_tls_local_exec();
	test_crt0();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_m68k");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
