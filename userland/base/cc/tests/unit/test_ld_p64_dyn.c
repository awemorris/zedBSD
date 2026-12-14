/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the 64-bit PowerPC relocations of the linker in a position-independent executable and a shared
 * object: the call stubs of the procedure linkage table and the nop after a call that becomes the restore of the TOC
 * pointer, the global offset table, the run-time relocations (R_PPC64_RELATIVE, ADDR64, GLOB_DAT, JMP_SLOT, DTPMOD64
 * and DTPREL64), the thread-local models that stay dynamic, and the refusals.
 *
 * The objects are made in memory, so the bytes around each field are the ones the test chooses.  The expected words
 * are worked out by hand from [ELFV2] 3.5 (the relocation formulas), 2.3.6 and 4.2.5.3 (the call stub) and the
 * instruction forms of the Power ISA; the addresses they depend on (the sections') are read back from the output
 * file's headers.  The slots of the table are 8 bytes each from the start of .got, made in the order the relocations
 * are scanned, and the TOC base is 0x8000 bytes into .got, so slot n lies at n * 8 - 0x8000 from it: the high half
 * of the offset is 0 and the low half 0x8000 + n * 8 for every slot a test makes.  A call stub is therefore
 *
 *	f8410018	std	r2, 24(r1)
 *	3d820000	addis	r12, r2, 0
 *	e98c8000+8n	ld	r12, 0x8000+8n(r12)
 *	7d8903a6	mtctr	r12
 *	4e800420	bctr
 *	00000000	(padding)
 *
 * with n the number of the stub's slot.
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

/* A 64-bit number from its two halves (C90 has no 64-bit constants). */
#define Q(high, low)	((((uint64_t)(high)) << 32) | (uint64_t)(low))

/* The most bytes of an output file or a diagnostic these tests keep. */
#define FILE_MAX 0x40000U

/* The most dynamic relocations of one table these tests read. */
#define RELOC_MAX 32U

/* The types of dynamic relocations the loader processes on 64-bit PowerPC (R_PPC64_TPREL64 is never made). */
#define R_GLOB_DAT	20U
#define R_JMP_SLOT	21U
#define R_RELATIVE	22U
#define R_ADDR64	38U
#define R_DTPMOD64	68U
#define R_DTPREL64	78U

/* The size of one call stub and of one slot of the table. */
#define STUB_SIZE	24U
#define SLOT_SIZE	8U

/* The distance of the TOC base from the start of .got. */
#define TOC_OFFSET	0x8000U

/* The length of the text of the test objects, and the places of the functions in it. */
#define TEXT_SIZE	0x200U
#define HID_FUNCTION	0x100U
#define CALLEE		0x110U

/* The words of the instructions the tests lay out. */
#define NOP		0x60000000UL
#define BL		0x48000001UL
#define LD_R2_24_R1	0xe8410018UL

/* The symbols a relocation of a test names. */
enum which_symbol {
	S_NONE,
	S_EXT_FUNCTION,
	S_EXT_FUNCTION2,
	S_EXT_DATA,
	S_HID_FUNCTION,
	S_HID_DATA,
	S_PUB_DATA,
	S_ABS_A,
	S_TV_PUB,
	S_TV_HID,
	S_TB_HID,
	S_EXT_TLS,
	S_GET_ADDR,
	S_CALLEE,
	S_TOC
};

/*
 * One test object: .text, a writable .data, a read-only .rodata, a thread-local .tdata and .tbss, and the symbols the
 * relocations name.
 */
struct test_object {
	struct zc_obj *object;
	uint32_t text;
	uint32_t data;
	uint32_t rodata;
	uint32_t tdata;
	uint32_t tbss;
	uint32_t start;			/* _start, the first byte of .text */
	uint32_t hid_function;		/* a hidden function at HID_FUNCTION in .text */
	uint32_t callee;		/* a hidden function at CALLEE in .text whose local entry point is 8 bytes in */
	uint32_t hid_data;		/* a hidden object at the start of .data */
	uint32_t pub_data;		/* a global object of default visibility at .data + 8 */
	uint32_t abs_a;			/* an absolute symbol, 0x1234 */
	uint32_t ext_function;		/* undefined function */
	uint32_t ext_function2;		/* another undefined function */
	uint32_t ext_data;		/* undefined object */
	uint32_t ext_tls;		/* undefined thread-local symbol */
	uint32_t toc;			/* the undefined .TOC. */
	uint32_t tv_pub;		/* a global thread-local symbol of default visibility at the start of .tdata */
	uint32_t tv_hid;		/* a hidden thread-local symbol 8 bytes into .tdata */
	uint32_t tb_hid;		/* a hidden thread-local symbol at the start of .tbss */
	uint32_t get_addr;		/* the undefined __tls_get_addr */
};

/* The output file as bytes. */
struct output {
	unsigned char bytes[FILE_MAX];
	size_t length;
};

/* Where a section of an output file is, in memory and in the file. */
struct section {
	int found;
	uint64_t address;
	uint64_t offset;
	uint64_t size;
};

/* One dynamic relocation read from a table. */
struct relocation {
	uint64_t offset;
	uint32_t type;
	uint32_t symbol;
	int64_t addend;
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
	sprintf(path, "%s/zcc-ldp64dyn-%lu-%s", directory, (unsigned long)getpid(), tag);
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
 * half, gives back the value.  Worked here from the definition (add 0x8000, take bits 16 to 31) apart from the code
 * under test.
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
 * The word of a branch-and-link from a place to a target: the opcode 18 with the link bit, and the distance (a multiple
 * of 4, in two's complement) in bits 2 to 25.
 */
static uint32_t
branch_word(
	uint64_t from,
	uint64_t to)
{
	return (uint32_t)(BL | ((to - from) & 0x03fffffcUL));
}

/* Finds a section of an ELF64 big-endian file by name; found is 0 when there is none. */
static struct section
find_section(
	const struct output *out,
	const char *wanted)
{
	struct section result;
	const unsigned char *bytes;
	const unsigned char *header;
	const unsigned char *names;
	const char *name;
	uint64_t section_offset;
	uint32_t section_count;
	uint32_t section_size;
	uint32_t string_index;
	uint32_t index;

	/* The tables of the headers. */
	memset(&result, 0, sizeof(result));
	bytes = out->bytes;
	CHECK(out->length > 64U);
	if (out->length <= 64U)
		return result;
	section_offset = get_be(bytes + 40, 8);
	section_size = get16(bytes + 58);
	section_count = get16(bytes + 60);
	string_index = get16(bytes + 62);
	CHECK(section_offset + (uint64_t)section_count * section_size <= out->length);
	if (section_offset + (uint64_t)section_count * section_size > out->length)
		return result;

	/* The names of the sections. */
	header = bytes + section_offset + (uint64_t)string_index * section_size;
	names = bytes + get_be(header + 24, 8);

	/* The section named wanted. */
	for (index = 1; index < section_count; index++) {
		header = bytes + section_offset + (uint64_t)index * section_size;
		name = (const char *)names + get32(header);
		if (strcmp(name, wanted) != 0)
			continue;
		result.found = 1;
		result.address = get_be(header + 16, 8);
		result.offset = get_be(header + 24, 8);
		result.size = get_be(header + 32, 8);
		return result;
	}
	return result;
}

/* Finds the start of the thread-local segment in the memory image; 0 when there is none. */
static uint64_t
tls_start(
	const struct output *out)
{
	const unsigned char *bytes;
	const unsigned char *header;
	uint64_t program_offset;
	uint32_t program_size;
	uint32_t program_count;
	uint32_t index;

	/* The program headers. */
	bytes = out->bytes;
	program_offset = get_be(bytes + 32, 8);
	program_size = get16(bytes + 54);
	program_count = get16(bytes + 56);
	for (index = 0; index < program_count; index++) {
		header = bytes + program_offset + (uint64_t)index * program_size;
		if (get32(header) == ZC_PT_TLS)
			return get_be(header + 16, 8);
	}
	return 0;
}

/* Returns the name of the dynamic symbol with an index, or "?" when the file has no such symbol. */
static const char *
dynamic_symbol_name(
	const struct output *out,
	uint32_t index)
{
	struct section dynsym;
	struct section dynstr;

	/* The symbol table has 24-byte entries and the name is an offset into the strings. */
	dynsym = find_section(out, ".dynsym");
	dynstr = find_section(out, ".dynstr");
	if (dynsym.found == 0 || dynstr.found == 0)
		return "?";
	if ((uint64_t)(index + 1U) * 24U > dynsym.size)
		return "?";
	return (const char *)out->bytes + dynstr.offset + get32(out->bytes + dynsym.offset + (uint64_t)index * 24U);
}

/* Tells whether the dynamic string table holds a string: 1 or 0. */
static int
dynamic_string_present(
	const struct output *out,
	const char *wanted)
{
	struct section dynstr;
	size_t length;
	uint64_t position;

	/* The strings are separated by zero bytes; the wanted one is whole. */
	dynstr = find_section(out, ".dynstr");
	if (dynstr.found == 0)
		return 0;
	length = strlen(wanted);
	for (position = 1; position + length < dynstr.size; position++) {
		if (out->bytes[dynstr.offset + position - 1U] != 0)
			continue;
		if (memcmp(out->bytes + dynstr.offset + position, wanted, length + 1U) == 0)
			return 1;
	}
	return 0;
}

/* Reads the entries of a table of RELA relocations (24 bytes: the place, the symbol and type, the addend); returns how many. */
static unsigned
read_relocations(
	const struct output *out,
	const char *name,
	struct relocation *list)
{
	struct section table;
	const unsigned char *entry;
	uint64_t info;
	unsigned count;
	unsigned index;

	/* A table that the file does not have is empty. */
	table = find_section(out, name);
	if (table.found == 0)
		return 0;
	CHECK_U64(table.size % 24U, 0);
	count = (unsigned)(table.size / 24U);
	CHECK(count <= RELOC_MAX);
	if (count > RELOC_MAX)
		count = RELOC_MAX;

	/* The place; the info word holds the symbol above the low 32 bits, which are the type. */
	for (index = 0; index < count; index++) {
		entry = out->bytes + table.offset + (uint64_t)index * 24U;
		info = get_be(entry + 8, 8);
		list[index].offset = get_be(entry, 8);
		list[index].type = (uint32_t)(info & 0xffffffffU);
		list[index].symbol = (uint32_t)(info >> 32);
		list[index].addend = (int64_t)get_be(entry + 16, 8);
	}
	return count;
}

/* Finds the relocation of a type at a place; NULL when there is none. */
static const struct relocation *
find_relocation(
	const struct relocation *list,
	unsigned count,
	uint32_t type,
	uint64_t offset)
{
	unsigned index;

	/* One at a time. */
	for (index = 0; index < count; index++) {
		if (list[index].type == type && list[index].offset == offset)
			return &list[index];
	}
	return NULL;
}

/*
 * Makes the test object: .text of TEXT_SIZE bytes (the bytes the test gives, 0 after them), a writable .data of 0x40
 * bytes, a read-only .rodata of 16 bytes, a thread-local .tdata of 16 bytes and .tbss of 16, and the symbols.
 */
static void
make_object(
	struct test_object *test,
	const unsigned char *text)
{
	struct zc_obj_section *section;
	size_t position;

	/* The code section: the bytes of the test (zeros when none). */
	test->object = zc_xmalloc(sizeof(*test->object));
	zc_obj_init(test->object, &zc_target_ppc64);
	test->text = zc_obj_add_section(test->object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(test->object, test->text);
	section->size = TEXT_SIZE;
	for (position = 0; position < TEXT_SIZE; position++)
		zc_buf_putc(&section->data, text != NULL ? text[position] : 0);

	/* The data sections. */
	test->data = zc_obj_add_section(test->object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0);
	section = zc_obj_section_at(test->object, test->data);
	section->size = 0x40;
	for (position = 0; position < 0x40U; position++)
		zc_buf_putc(&section->data, 0);
	test->rodata = zc_obj_add_section(test->object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 8, 0);
	section = zc_obj_section_at(test->object, test->rodata);
	section->size = 16;
	for (position = 0; position < 16U; position++)
		zc_buf_putc(&section->data, 0x66);

	/* The template: 16 initialized bytes and 16 zero-filled ones. */
	test->tdata = zc_obj_add_section(test->object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 16, 0);
	section = zc_obj_section_at(test->object, test->tdata);
	section->size = 16;
	for (position = 0; position < 16U; position++)
		zc_buf_putc(&section->data, 0x11);
	test->tbss = zc_obj_add_section(test->object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 16, 0);
	section = zc_obj_section_at(test->object, test->tbss);
	section->size = 16;

	/* The symbols; the hidden ones bind in the output. */
	test->start = zc_obj_add_symbol(test->object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, test->text, 0, 4);
	test->hid_function = zc_obj_add_symbol(test->object, "hid_function", ZC_STB_GLOBAL, ZC_STT_FUNC, test->text, HID_FUNCTION, 4);
	zc_obj_symbol_at(test->object, test->hid_function)->visibility = ZC_STV_HIDDEN;
	test->callee = zc_obj_add_symbol(test->object, "callee", ZC_STB_GLOBAL, ZC_STT_FUNC, test->text, CALLEE, 4);
	zc_obj_symbol_at(test->object, test->callee)->visibility = ZC_STV_HIDDEN;
	zc_obj_symbol_at(test->object, test->callee)->other = 0x60;
	test->hid_data = zc_obj_add_symbol(test->object, "hid_data", ZC_STB_GLOBAL, ZC_STT_OBJECT, test->data, 0, 8);
	zc_obj_symbol_at(test->object, test->hid_data)->visibility = ZC_STV_HIDDEN;
	test->pub_data = zc_obj_add_symbol(test->object, "pub_data", ZC_STB_GLOBAL, ZC_STT_OBJECT, test->data, 8, 8);
	test->abs_a = zc_obj_add_symbol(test->object, "abs_a", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x1234UL, 0);
	test->ext_function = zc_obj_add_symbol(test->object, "ext_function", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
	test->ext_function2 = zc_obj_add_symbol(test->object, "ext_function2", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
	test->ext_data = zc_obj_add_symbol(test->object, "ext_data", ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_OBJ_UNDEF, 0, 0);
	test->ext_tls = zc_obj_add_symbol(test->object, "ext_tls", ZC_STB_GLOBAL, ZC_STT_TLS, ZC_OBJ_UNDEF, 0, 0);
	test->toc = zc_obj_add_symbol(test->object, ".TOC.", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	test->tv_pub = zc_obj_add_symbol(test->object, "tv_pub", ZC_STB_GLOBAL, ZC_STT_TLS, test->tdata, 0, 8);
	test->tv_hid = zc_obj_add_symbol(test->object, "tv_hid", ZC_STB_GLOBAL, ZC_STT_TLS, test->tdata, 8, 8);
	zc_obj_symbol_at(test->object, test->tv_hid)->visibility = ZC_STV_HIDDEN;
	test->tb_hid = zc_obj_add_symbol(test->object, "tb_hid", ZC_STB_GLOBAL, ZC_STT_TLS, test->tbss, 0, 8);
	zc_obj_symbol_at(test->object, test->tb_hid)->visibility = ZC_STV_HIDDEN;
	test->get_addr = zc_obj_add_symbol(test->object, "__tls_get_addr", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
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

/* Returns the index of a symbol of the test object by its selector. */
static uint32_t
symbol_of(
	const struct test_object *test,
	enum which_symbol which)
{
	/* The selectors are the names of the fields. */
	switch (which) {
	case S_NONE:
		return 0;
	case S_EXT_FUNCTION:
		return test->ext_function;
	case S_EXT_FUNCTION2:
		return test->ext_function2;
	case S_EXT_DATA:
		return test->ext_data;
	case S_HID_FUNCTION:
		return test->hid_function;
	case S_HID_DATA:
		return test->hid_data;
	case S_PUB_DATA:
		return test->pub_data;
	case S_ABS_A:
		return test->abs_a;
	case S_TV_PUB:
		return test->tv_pub;
	case S_TV_HID:
		return test->tv_hid;
	case S_TB_HID:
		return test->tb_hid;
	case S_EXT_TLS:
		return test->ext_tls;
	case S_GET_ADDR:
		return test->get_addr;
	case S_CALLEE:
		return test->callee;
	case S_TOC:
		return test->toc;
	}
	return 0;
}

/* Adds a relocation to a section of the test object, naming the symbol by its selector. */
static void
add_reloc(
	struct test_object *test,
	uint32_t section,
	uint64_t offset,
	uint32_t type,
	enum which_symbol which,
	int64_t addend)
{
	/* The symbol's index in the object. */
	zc_obj_add_reloc(test->object, section, offset, type, symbol_of(test, which), addend);
}

/*
 * Links the test object (and, when library is not NULL, a shared object after it) as a position-independent
 * executable or a shared object.
 *
 * Returns lk_link's status; the output (if any) is read into out, the diagnostics into text.  soname, when not
 * NULL, names a shared output.
 */
static int
link_object(
	struct test_object *test,
	const char *library,
	enum lk_output_kind kind,
	const char *soname,
	const char *output,
	struct output *out,
	char *text,
	size_t text_size)
{
	struct lk_options options;
	struct lk_input inputs[2];
	struct zc_diag diag;
	FILE *log;
	size_t count;
	int status;

	/* The real relocation part of the target: no override. */
	lk_options_init(&options, &zc_target_ppc64);
	options.kind = kind;
	options.output = output;
	options.soname = soname;
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = test->object;
	inputs[0].name = "in-memory.o";
	count = 1;
	if (library != NULL) {
		inputs[1].path = library;
		count = 2;
	}

	/* The link, with its diagnostics kept. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ld_p64_dyn", log);
	status = lk_link(&options, inputs, count, &diag);
	diag_text(log, text, text_size);
	fclose(log);

	/* The output, when there is one. */
	if (out != NULL)
		out->length = read_file(output, out->bytes);
	return status;
}

/* Links the test object alone as a position-independent executable or shared object and checks that it succeeds with no diagnostic. */
static void
link_ok(
	struct test_object *test,
	enum lk_output_kind kind,
	struct output *out)
{
	char text[1024];
	char output[256];
	int status;

	/* The link is clean and makes a file. */
	file_path(output, sizeof(output), "out");
	status = link_object(test, NULL, kind, NULL, output, out, text, sizeof(text));
	remove(output);
	CHECK_I64(status, 0);
	CHECK_STR(text, "");
	CHECK(out->length > 0x200U);
}

/*
 * Makes a test object with one relocation, links it as the kind of output and checks that the link fails with the
 * message and leaves no output.
 *
 * section: 0 .text, 1 .data, 2 .rodata.  code is the text, or NULL.
 */
static void
refuse(
	enum lk_output_kind kind,
	const unsigned char *code,
	unsigned section,
	uint64_t offset,
	uint32_t type,
	enum which_symbol which,
	int64_t addend,
	const char *message)
{
	struct test_object test;
	struct output *out;
	char text[1024];
	char output[256];
	uint32_t section_index;
	int status;

	/* One relocation against the symbol the case names. */
	make_object(&test, code);
	section_index = test.text;
	if (section == 1)
		section_index = test.data;
	if (section == 2)
		section_index = test.rodata;
	add_reloc(&test, section_index, offset, type, which, addend);

	/* The link fails with the diagnostic and leaves no output (the output is large, so it is on the heap). */
	out = zc_xmalloc(sizeof(*out));
	file_path(output, sizeof(output), "refused");
	status = link_object(&test, NULL, kind, NULL, output, out, text, sizeof(text));
	remove(output);
	CHECK_I64(status, -1);
	CHECK_U64(out->length, 0);
	CHECK(strstr(text, message) != NULL);
	if (strstr(text, message) == NULL)
		printf("expected \"%s\" in: %s\n", message, text);
	free(out);
	free_object(&test);
}

/* Checks the words of one call stub: the stub at address in the output file, for the slot with the given number. */
static void
check_stub(
	const struct output *out,
	const struct section *plt,
	unsigned stub,
	unsigned slot)
{
	const unsigned char *bytes;

	/* The six words, with the slot's low half in the load. */
	bytes = out->bytes + plt->offset + (uint64_t)stub * STUB_SIZE;
	CHECK_U64(get32(bytes + 0), 0xf8410018UL);
	CHECK_U64(get32(bytes + 4), 0x3d820000UL);
	CHECK_U64(get32(bytes + 8), 0xe98c8000UL + (uint32_t)slot * SLOT_SIZE);
	CHECK_U64(get32(bytes + 12), 0x7d8903a6UL);
	CHECK_U64(get32(bytes + 16), 0x4e800420UL);
	CHECK_U64(get32(bytes + 20), 0);
}

/*
 * A shared object: the call stubs, the slots of the table, the data words and the run-time relocations of each.
 *
 * Worked by hand (T the start of .text, P of .plt, G of .got, D of .data, B = G + 0x8000 the TOC base; the slots are
 * made in the order the relocations are scanned: 0 the stub of ext_function, 1 the stub of ext_function2, 2 ext_data,
 * 3 pub_data, 4 hid_data):
 *   0x00  REL24 ext_function  the first stub: the branch to P + 0, and the nop after it becomes ld r2, 24(r1)
 *   0x08  REL24 ext_function  the same stub
 *   0x10  REL24 ext_function2 the second stub, P + 24
 *   0x20  REL24 hid_function  bound here: T + 0x100, no stub, the nop stays
 *   0x32  GOT16_HA ext_data   ha(slot 2 - B) = 0       0x36  GOT16_LO_DS  lo(slot 2 - B) = 0x8010
 *   0x3a  GOT16_HA pub_data   0                        0x3e  GOT16_LO     0x8018
 *   0x42  TOC16_HA hid_data   ha(D - B)                0x46  TOC16_LO     lo(D - B)
 *   0x4a  GOT16_HA hid_data   0                        0x4e  GOT16_LO_DS  0x8020
 *   0x52  REL16_HA .TOC.+2    ha(B + 2 - (T + 0x52))   0x56  REL16_LO .TOC.+6  lo(B + 6 - (T + 0x56))
 * The words of .data: at 0x10 hid_data + 4 (RELATIVE: the word is D + 4), at 0x18 ext_data + 8 (ADDR64 against the
 * name: the word is 0 and the entry has the addend 8), at 0x20 abs_a (an absolute value, 0x1234, no relocation), at
 * 0x28 pub_data (a name another module may replace in a shared object: ADDR64 against it), at 0x30 R_PPC64_TOC + 0x10
 * (RELATIVE: B + 0x10).
 * The table .rela.dyn holds RELATIVE at D + 0x10, D + 0x30 and slot 4, GLOB_DAT at slots 2 and 3, ADDR64 at D + 0x18
 * and D + 0x28; .rela.plt holds JMP_SLOT at slots 0 and 1.
 */
static void
test_shared(void)
{
	static const struct {
		unsigned offset;
		enum which_symbol which;
	} calls[] = {
		{ 0x00, S_EXT_FUNCTION },
		{ 0x08, S_EXT_FUNCTION },
		{ 0x10, S_EXT_FUNCTION2 }
	};
	struct test_object test;
	struct output *out;
	struct section text;
	struct section plt;
	struct section got;
	struct section data;
	struct relocation dyn[RELOC_MAX];
	struct relocation jump[RELOC_MAX];
	const struct relocation *found;
	const unsigned char *code;
	unsigned char bytes[TEXT_SIZE];
	uint64_t toc;
	uint64_t d;
	uint64_t slot;
	unsigned dyn_count;
	unsigned jump_count;
	unsigned index;

	/* The calls, each followed by the nop the compiler leaves. */
	memset(bytes, 0, sizeof(bytes));
	put32(bytes + 0x00, BL);
	put32(bytes + 0x04, NOP);
	put32(bytes + 0x08, BL);
	put32(bytes + 0x0c, NOP);
	put32(bytes + 0x10, BL);
	put32(bytes + 0x14, NOP);
	put32(bytes + 0x20, BL);
	put32(bytes + 0x24, NOP);
	make_object(&test, bytes);
	for (index = 0; index < 3U; index++)
		add_reloc(&test, test.text, calls[index].offset, ZC_R_PPC64_REL24, calls[index].which, 0);
	add_reloc(&test, test.text, 0x20, ZC_R_PPC64_REL24, S_HID_FUNCTION, 0);
	add_reloc(&test, test.text, 0x32, ZC_R_PPC64_GOT16_HA, S_EXT_DATA, 0);
	add_reloc(&test, test.text, 0x36, ZC_R_PPC64_GOT16_LO_DS, S_EXT_DATA, 0);
	add_reloc(&test, test.text, 0x3a, ZC_R_PPC64_GOT16_HA, S_PUB_DATA, 0);
	add_reloc(&test, test.text, 0x3e, ZC_R_PPC64_GOT16_LO, S_PUB_DATA, 0);
	add_reloc(&test, test.text, 0x42, ZC_R_PPC64_TOC16_HA, S_HID_DATA, 0);
	add_reloc(&test, test.text, 0x46, ZC_R_PPC64_TOC16_LO, S_HID_DATA, 0);
	add_reloc(&test, test.text, 0x4a, ZC_R_PPC64_GOT16_HA, S_HID_DATA, 0);
	add_reloc(&test, test.text, 0x4e, ZC_R_PPC64_GOT16_LO_DS, S_HID_DATA, 0);
	add_reloc(&test, test.text, 0x52, ZC_R_PPC64_REL16_HA, S_TOC, 2);
	add_reloc(&test, test.text, 0x56, ZC_R_PPC64_REL16_LO, S_TOC, 6);
	add_reloc(&test, test.data, 0x10, ZC_R_PPC64_ADDR64, S_HID_DATA, 4);
	add_reloc(&test, test.data, 0x18, ZC_R_PPC64_ADDR64, S_EXT_DATA, 8);
	add_reloc(&test, test.data, 0x20, ZC_R_PPC64_ADDR64, S_ABS_A, 0);
	add_reloc(&test, test.data, 0x28, ZC_R_PPC64_ADDR64, S_PUB_DATA, 0);
	add_reloc(&test, test.data, 0x30, ZC_R_PPC64_TOC, S_NONE, 0x10);
	out = zc_xmalloc(sizeof(*out));
	link_ok(&test, LK_OUTPUT_SHARED, out);

	/* The layout facts the expectations depend on. */
	text = find_section(out, ".text");
	plt = find_section(out, ".plt");
	got = find_section(out, ".got");
	data = find_section(out, ".data");
	CHECK_U64(text.found, 1);
	CHECK_U64(plt.found, 1);
	CHECK_U64(got.found, 1);
	CHECK_U64(data.found, 1);
	CHECK_U64(plt.size, 2U * STUB_SIZE);
	CHECK_U64(got.size, 5U * SLOT_SIZE);
	CHECK_U64(got.address % 8U, 0);
	toc = got.address + TOC_OFFSET;
	d = data.address;
	CHECK((int64_t)(d - toc) >= -32768);
	CHECK((int64_t)(d - toc) <= 32767);

	/* The stubs. */
	check_stub(out, &plt, 0, 0);
	check_stub(out, &plt, 1, 1);

	/* The calls: the first stub twice, the second stub once, and the nops are restores of the TOC pointer. */
	code = out->bytes + text.offset;
	CHECK_U64(get32(code + 0x00), branch_word(text.address + 0x00U, plt.address));
	CHECK_U64(get32(code + 0x04), LD_R2_24_R1);
	CHECK_U64(get32(code + 0x08), branch_word(text.address + 0x08U, plt.address));
	CHECK_U64(get32(code + 0x0c), LD_R2_24_R1);
	CHECK_U64(get32(code + 0x10), branch_word(text.address + 0x10U, plt.address + STUB_SIZE));
	CHECK_U64(get32(code + 0x14), LD_R2_24_R1);

	/* A name bound here is called directly and its nop stays. */
	CHECK_U64(get32(code + 0x20), branch_word(text.address + 0x20U, text.address + HID_FUNCTION));
	CHECK_U64(get32(code + 0x24), NOP);

	/* The halves that count from the TOC base. */
	slot = got.address + 2U * SLOT_SIZE;
	CHECK_U64(get16(code + 0x32), ha16(slot - toc));
	CHECK_U64(get16(code + 0x36), lo16(slot - toc));
	CHECK_U64(get16(code + 0x32), 0);
	CHECK_U64(get16(code + 0x36), 0x8010);
	CHECK_U64(get16(code + 0x3a), 0);
	CHECK_U64(get16(code + 0x3e), 0x8018);
	CHECK_U64(get16(code + 0x42), ha16(d - toc));
	CHECK_U64(get16(code + 0x46), lo16(d - toc));
	CHECK_U64(get16(code + 0x4a), 0);
	CHECK_U64(get16(code + 0x4e), 0x8020);
	CHECK_U64(get16(code + 0x52), ha16(toc + 2U - (text.address + 0x52U)));
	CHECK_U64(get16(code + 0x56), lo16(toc + 6U - (text.address + 0x56U)));

	/* The words of .data: the value the link made, and 0 where the loader looks the name up. */
	code = out->bytes + data.offset;
	CHECK_U64(get_be(code + 0x10, 8), d + 4U);
	CHECK_U64(get_be(code + 0x18, 8), 0);
	CHECK_U64(get_be(code + 0x20, 8), 0x1234UL);
	CHECK_U64(get_be(code + 0x28, 8), 0);
	CHECK_U64(get_be(code + 0x30, 8), toc + 0x10U);

	/* The slots: the address of a place of this output (the loader adds the base), 0 elsewhere. */
	code = out->bytes + got.offset;
	for (index = 0; index < 4U; index++)
		CHECK_U64(get_be(code + (uint64_t)index * SLOT_SIZE, 8), 0);
	CHECK_U64(get_be(code + 4U * SLOT_SIZE, 8), d);

	/* The dynamic relocations. */
	dyn_count = read_relocations(out, ".rela.dyn", dyn);
	jump_count = read_relocations(out, ".rela.plt", jump);
	CHECK_U64(dyn_count, 7);
	CHECK_U64(jump_count, 2);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, d + 0x10U);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_U64(found->symbol, 0);
		CHECK_U64((uint64_t)found->addend, d + 4U);
	}
	found = find_relocation(dyn, dyn_count, R_RELATIVE, d + 0x30U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64((uint64_t)found->addend, toc + 0x10U);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, got.address + 4U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64((uint64_t)found->addend, d);
	found = find_relocation(dyn, dyn_count, R_GLOB_DAT, got.address + 2U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext_data");
		CHECK_U64(found->addend, 0);
	}
	found = find_relocation(dyn, dyn_count, R_GLOB_DAT, got.address + 3U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "pub_data");
	found = find_relocation(dyn, dyn_count, R_ADDR64, d + 0x18U);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext_data");
		CHECK_U64(found->addend, 8);
	}
	found = find_relocation(dyn, dyn_count, R_ADDR64, d + 0x28U);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "pub_data");
		CHECK_U64(found->addend, 0);
	}
	found = find_relocation(jump, jump_count, R_JMP_SLOT, got.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext_function");
	found = find_relocation(jump, jump_count, R_JMP_SLOT, got.address + SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext_function2");

	free(out);
	free_object(&test);
}

/*
 * A position-independent executable that defines everything it names: no stub, no symbol in a relocation.
 *
 * Worked by hand (the names a PIE defines bind in it, even with default visibility):
 *   0x00  REL24 hid_function   T + 0x100, the nop after it stays
 *   0x10  REL24 callee         T + 0x110 + 8 (its local entry point, st_other 0x60 is 3, an offset of 8), the nop stays
 *   0x22  GOT16_HA pub_data    0                       0x26  GOT16_LO_DS  lo(slot 0 - B) = 0x8000
 *   0x32  TOC16_HA pub_data    ha(D + 8 - B)           0x36  TOC16_LO     lo(D + 8 - B)
 * The words of .data: at 0x10 pub_data (RELATIVE: D + 8), at 0x18 hid_data + 4 (RELATIVE: D + 4), at 0x20 abs_a (no
 * relocation).  The slot 0 holds pub_data's address D + 8 with a RELATIVE relocation.
 */
static void
test_pie_local(void)
{
	struct test_object test;
	struct output *out;
	struct section text;
	struct section got;
	struct section data;
	struct relocation dyn[RELOC_MAX];
	const struct relocation *found;
	const unsigned char *code;
	unsigned char bytes[TEXT_SIZE];
	uint64_t toc;
	uint64_t d;
	unsigned dyn_count;
	unsigned index;

	/* The calls to names of the program. */
	memset(bytes, 0, sizeof(bytes));
	put32(bytes + 0x00, BL);
	put32(bytes + 0x04, NOP);
	put32(bytes + 0x10, BL);
	put32(bytes + 0x14, NOP);
	make_object(&test, bytes);
	add_reloc(&test, test.text, 0x00, ZC_R_PPC64_REL24, S_HID_FUNCTION, 0);
	add_reloc(&test, test.text, 0x10, ZC_R_PPC64_REL24, S_CALLEE, 0);
	add_reloc(&test, test.text, 0x22, ZC_R_PPC64_GOT16_HA, S_PUB_DATA, 0);
	add_reloc(&test, test.text, 0x26, ZC_R_PPC64_GOT16_LO_DS, S_PUB_DATA, 0);
	add_reloc(&test, test.text, 0x32, ZC_R_PPC64_TOC16_HA, S_PUB_DATA, 0);
	add_reloc(&test, test.text, 0x36, ZC_R_PPC64_TOC16_LO, S_PUB_DATA, 0);
	add_reloc(&test, test.data, 0x10, ZC_R_PPC64_ADDR64, S_PUB_DATA, 0);
	add_reloc(&test, test.data, 0x18, ZC_R_PPC64_ADDR64, S_HID_DATA, 4);
	add_reloc(&test, test.data, 0x20, ZC_R_PPC64_ADDR64, S_ABS_A, 0);
	out = zc_xmalloc(sizeof(*out));
	link_ok(&test, LK_OUTPUT_PIE, out);

	/* No call stub and no table of the jumps: nothing is found at run time. */
	text = find_section(out, ".text");
	got = find_section(out, ".got");
	data = find_section(out, ".data");
	CHECK_U64(find_section(out, ".plt").found, 0);
	CHECK_U64(find_section(out, ".rela.plt").found, 0);
	CHECK_U64(got.found, 1);
	CHECK_U64(got.size, SLOT_SIZE);
	toc = got.address + TOC_OFFSET;
	d = data.address;
	CHECK((int64_t)(d - toc) >= -32768);
	CHECK((int64_t)(d - toc) <= 32767);

	/* The calls go straight to the functions, to the local entry point of the one that has it. */
	code = out->bytes + text.offset;
	CHECK_U64(get32(code + 0x00), branch_word(text.address + 0x00U, text.address + HID_FUNCTION));
	CHECK_U64(get32(code + 0x04), NOP);
	CHECK_U64(get32(code + 0x10), branch_word(text.address + 0x10U, text.address + CALLEE + 8U));
	CHECK_U64(get32(code + 0x14), NOP);
	CHECK_U64(get16(code + 0x22), 0);
	CHECK_U64(get16(code + 0x26), 0x8000);
	CHECK_U64(get16(code + 0x32), ha16(d + 8U - toc));
	CHECK_U64(get16(code + 0x36), lo16(d + 8U - toc));

	/* The words of .data and the slot, and their relocations: all RELATIVE with no symbol. */
	code = out->bytes + data.offset;
	CHECK_U64(get_be(code + 0x10, 8), d + 8U);
	CHECK_U64(get_be(code + 0x18, 8), d + 4U);
	CHECK_U64(get_be(code + 0x20, 8), 0x1234UL);
	CHECK_U64(get_be(out->bytes + got.offset, 8), d + 8U);
	dyn_count = read_relocations(out, ".rela.dyn", dyn);
	CHECK_U64(dyn_count, 3);
	for (index = 0; index < dyn_count; index++) {
		CHECK_U64(dyn[index].type, R_RELATIVE);
		CHECK_U64(dyn[index].symbol, 0);
	}
	found = find_relocation(dyn, dyn_count, R_RELATIVE, d + 0x10U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64((uint64_t)found->addend, d + 8U);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, d + 0x18U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64((uint64_t)found->addend, d + 4U);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, got.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64((uint64_t)found->addend, d + 8U);

	free(out);
	free_object(&test);
}

/*
 * The general-dynamic and local-dynamic models in a shared object: the sequence is kept, the halves name the pair of
 * slots, the call goes through a stub, and the pair is filled by the loader.
 *
 * Worked by hand (B the TOC base; the slots are made in the order the relocations are scanned: 0 and 1 the pair of
 * tv_pub, 2 the stub of __tls_get_addr, 3 and 4 the pair of tv_hid, 5 and 6 the pair of the module; the offset of
 * slot n from B is n * 8 - 0x8000, so the halves are ha 0 and lo 0x8000 + n * 8):
 *   0x02 GOT_TLSGD16_HA tv_pub 0      0x06 GOT_TLSGD16_LO 0x8000     0x08 TLSGD + REL24 __tls_get_addr
 *   0x22 GOT_TLSGD16_HA tv_hid 0      0x26 GOT_TLSGD16_LO 0x8018     0x28 TLSGD + REL24
 *   0x42 GOT_TLSLD16_HA 0             0x46 GOT_TLSLD16_LO 0x8028     0x48 TLSLD + REL24
 *   0x52 DTPREL16_HA tv_hid 0         0x56 DTPREL16_LO tv_hid        the offset of tv_hid in the template is 8, and the
 *   0x5a DTPREL16_HA tb_hid 0         0x5e DTPREL16_LO tb_hid        local-dynamic call returns the block's start plus
 *                                                                    0x8000, so the field counts from -0x8000:
 *                                                                    8 - 0x8000 = -0x7ff8 (ha 0, lo 0x8008) and
 *                                                                    16 - 0x8000 = -0x7ff0 (lo 0x8010) for tb_hid
 * The relocations: DTPMOD64 at slot 0 and DTPREL64 at slot 1 name tv_pub (a name another module may replace);
 * DTPMOD64 at slot 3 and at slot 5 name no symbol; slot 4 holds the offset 8 - 0x8000 and slot 6 is 0; JMP_SLOT at
 * slot 2 names __tls_get_addr.
 */
static void
test_shared_tls(void)
{
	struct test_object test;
	struct output *out;
	struct section text;
	struct section plt;
	struct section got;
	struct section tdata;
	struct relocation dyn[RELOC_MAX];
	struct relocation jump[RELOC_MAX];
	const struct relocation *found;
	const unsigned char *code;
	unsigned char bytes[TEXT_SIZE];
	uint64_t start;
	uint64_t expected;
	unsigned dyn_count;
	unsigned jump_count;
	unsigned call;

	/* The three sequences: the two halves, the call and the nop after it. */
	memset(bytes, 0, sizeof(bytes));
	put32(bytes + 0x08, BL);
	put32(bytes + 0x0c, NOP);
	put32(bytes + 0x28, BL);
	put32(bytes + 0x2c, NOP);
	put32(bytes + 0x48, BL);
	put32(bytes + 0x4c, NOP);
	make_object(&test, bytes);
	add_reloc(&test, test.text, 0x02, ZC_R_PPC64_GOT_TLSGD16_HA, S_TV_PUB, 0);
	add_reloc(&test, test.text, 0x06, ZC_R_PPC64_GOT_TLSGD16_LO, S_TV_PUB, 0);
	add_reloc(&test, test.text, 0x08, ZC_R_PPC64_TLSGD, S_TV_PUB, 0);
	add_reloc(&test, test.text, 0x08, ZC_R_PPC64_REL24, S_GET_ADDR, 0);
	add_reloc(&test, test.text, 0x22, ZC_R_PPC64_GOT_TLSGD16_HA, S_TV_HID, 0);
	add_reloc(&test, test.text, 0x26, ZC_R_PPC64_GOT_TLSGD16_LO, S_TV_HID, 0);
	add_reloc(&test, test.text, 0x28, ZC_R_PPC64_TLSGD, S_TV_HID, 0);
	add_reloc(&test, test.text, 0x28, ZC_R_PPC64_REL24, S_GET_ADDR, 0);
	add_reloc(&test, test.text, 0x42, ZC_R_PPC64_GOT_TLSLD16_HA, S_NONE, 0);
	add_reloc(&test, test.text, 0x46, ZC_R_PPC64_GOT_TLSLD16_LO, S_NONE, 0);
	add_reloc(&test, test.text, 0x48, ZC_R_PPC64_TLSLD, S_NONE, 0);
	add_reloc(&test, test.text, 0x48, ZC_R_PPC64_REL24, S_GET_ADDR, 0);
	add_reloc(&test, test.text, 0x52, ZC_R_PPC64_DTPREL16_HA, S_TV_HID, 0);
	add_reloc(&test, test.text, 0x56, ZC_R_PPC64_DTPREL16_LO, S_TV_HID, 0);
	add_reloc(&test, test.text, 0x5a, ZC_R_PPC64_DTPREL16_HA, S_TB_HID, 0);
	add_reloc(&test, test.text, 0x5e, ZC_R_PPC64_DTPREL16_LO, S_TB_HID, 0);
	out = zc_xmalloc(sizeof(*out));
	link_ok(&test, LK_OUTPUT_SHARED, out);

	/* The layout facts: the template starts at .tdata, with tv_hid 8 bytes in and tb_hid (the start of .tbss) 16. */
	text = find_section(out, ".text");
	plt = find_section(out, ".plt");
	got = find_section(out, ".got");
	tdata = find_section(out, ".tdata");
	start = tls_start(out);
	CHECK_U64(plt.found, 1);
	CHECK_U64(plt.size, STUB_SIZE);
	CHECK_U64(got.size, 7U * SLOT_SIZE);
	CHECK_U64(start, tdata.address);

	/* One stub for the three calls, in the slot 2. */
	check_stub(out, &plt, 0, 2);
	code = out->bytes + text.offset;
	for (call = 0; call < 3U; call++) {
		CHECK_U64(get32(code + 0x08U + call * 0x20U), branch_word(text.address + 0x08U + call * 0x20U, plt.address));
		CHECK_U64(get32(code + 0x0cU + call * 0x20U), LD_R2_24_R1);
	}

	/* The halves name the pairs of slots from the TOC base. */
	CHECK_U64(get16(code + 0x02), 0);
	CHECK_U64(get16(code + 0x06), 0x8000);
	CHECK_U64(get16(code + 0x22), 0);
	CHECK_U64(get16(code + 0x26), 0x8018);
	CHECK_U64(get16(code + 0x42), 0);
	CHECK_U64(get16(code + 0x46), 0x8028);

	/* The offsets of the local-dynamic model count from the biased block. */
	CHECK_U64(get16(code + 0x52), 0);
	CHECK_U64(get16(code + 0x56), 0x8008);
	CHECK_U64(get16(code + 0x5a), 0);
	CHECK_U64(get16(code + 0x5e), 0x8010);

	/* The slots: the offset in the template less the bias where the symbol binds here, 0 for the rest. */
	code = out->bytes + got.offset;
	expected = (uint64_t)(int64_t)(8 - 0x8000);
	CHECK_U64(get_be(code + 4U * SLOT_SIZE, 8), expected);
	CHECK_U64(get_be(code + 0U * SLOT_SIZE, 8), 0);
	CHECK_U64(get_be(code + 1U * SLOT_SIZE, 8), 0);
	CHECK_U64(get_be(code + 3U * SLOT_SIZE, 8), 0);
	CHECK_U64(get_be(code + 5U * SLOT_SIZE, 8), 0);
	CHECK_U64(get_be(code + 6U * SLOT_SIZE, 8), 0);

	/* The loader fills the module numbers and the offset of the name it looks up. */
	dyn_count = read_relocations(out, ".rela.dyn", dyn);
	jump_count = read_relocations(out, ".rela.plt", jump);
	CHECK_U64(dyn_count, 4);
	CHECK_U64(jump_count, 1);
	found = find_relocation(dyn, dyn_count, R_DTPMOD64, got.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "tv_pub");
	found = find_relocation(dyn, dyn_count, R_DTPREL64, got.address + SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "tv_pub");
		CHECK_U64(found->addend, 0);
	}
	found = find_relocation(dyn, dyn_count, R_DTPMOD64, got.address + 3U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->symbol, 0);
	found = find_relocation(dyn, dyn_count, R_DTPMOD64, got.address + 5U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->symbol, 0);
	found = find_relocation(jump, jump_count, R_JMP_SLOT, got.address + 2U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "__tls_get_addr");

	free(out);
	free_object(&test);
}

/*
 * A position-independent executable that calls into a shared object: the stubs and the relocations name the
 * library's symbols, and the library is a needed object.
 *
 * The library defines lib_function (a function at the start of its text), __tls_get_addr, lib_data and the
 * thread-local lib_tls, and is linked as a shared object first.  The executable's slots are made in the order the
 * relocations are scanned: 0 the stub of lib_function, 1 and 2 the pair of lib_tls, 3 the stub of __tls_get_addr, 4
 * lib_data.  Worked by hand:
 *   0x00 REL24 lib_function   the stub 0 (P + 0), the nop after it becomes ld r2, 24(r1)
 *   0x12 / 0x16 GOT_TLSGD16_HA / LO  lib_tls    0 and 0x8008     0x18 TLSGD + REL24 __tls_get_addr: the stub 1 (P + 24)
 *   0x22 GOT16_HA / 0x26 GOT16_LO_DS  lib_data  0 and 0x8020
 * and the word at .data + 0x10, ADDR64 lib_data + 8, is 0 with the loader's relocation naming lib_data.  The
 * relocations: JMP_SLOT at slots 0 and 3, DTPMOD64 at slot 1 and DTPREL64 at slot 2 (both name lib_tls), GLOB_DAT at
 * slot 4 and ADDR64 at .data + 0x10.
 */
static void
test_pie_library(void)
{
	struct test_object library_holder;
	struct test_object test;
	struct zc_obj *library;
	struct zc_obj_section *section;
	struct output *out;
	struct section text;
	struct section plt;
	struct section got;
	struct section data;
	struct relocation dyn[RELOC_MAX];
	struct relocation jump[RELOC_MAX];
	const struct relocation *found;
	const unsigned char *code;
	unsigned char bytes[TEXT_SIZE];
	char library_path[256];
	char output[256];
	char text_log[1024];
	unsigned dyn_count;
	unsigned jump_count;
	uint32_t library_text;
	uint32_t library_data;
	uint32_t library_tdata;
	uint32_t function;
	uint32_t lib_data;
	uint32_t lib_tls;
	size_t position;
	int status;

	/* The library: the symbols the executable names, defined with default visibility. */
	library = zc_xmalloc(sizeof(*library));
	zc_obj_init(library, &zc_target_ppc64);
	library_text = zc_obj_add_section(library, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(library, library_text);
	section->size = 0x100;
	for (position = 0; position < 0x100U; position++)
		zc_buf_putc(&section->data, 0);
	library_data = zc_obj_add_section(library, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 0);
	section = zc_obj_section_at(library, library_data);
	section->size = 0x40;
	for (position = 0; position < 0x40U; position++)
		zc_buf_putc(&section->data, 0);
	library_tdata = zc_obj_add_section(library, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 16, 0);
	section = zc_obj_section_at(library, library_tdata);
	section->size = 16;
	for (position = 0; position < 16U; position++)
		zc_buf_putc(&section->data, 0x11);
	zc_obj_add_symbol(library, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, library_text, 0, 8);
	zc_obj_add_symbol(library, "lib_function", ZC_STB_GLOBAL, ZC_STT_FUNC, library_text, 0x20, 8);
	zc_obj_add_symbol(library, "__tls_get_addr", ZC_STB_GLOBAL, ZC_STT_FUNC, library_text, 0x40, 8);
	zc_obj_add_symbol(library, "lib_data", ZC_STB_GLOBAL, ZC_STT_OBJECT, library_data, 0x20, 8);
	zc_obj_add_symbol(library, "lib_tls", ZC_STB_GLOBAL, ZC_STT_TLS, library_tdata, 0, 8);
	out = zc_xmalloc(sizeof(*out));
	file_path(library_path, sizeof(library_path), "libp64t.so");
	library_holder.object = library;
	status = link_object(&library_holder, NULL, LK_OUTPUT_SHARED, "libp64t.so", library_path, out, text_log, sizeof(text_log));
	CHECK_I64(status, 0);
	CHECK_STR(text_log, "");
	zc_obj_free(library);
	free(library);

	/* The executable: a call, a general-dynamic access, a GOT load and a pointer, all of the library's names. */
	memset(bytes, 0, sizeof(bytes));
	put32(bytes + 0x00, BL);
	put32(bytes + 0x04, NOP);
	put32(bytes + 0x18, BL);
	put32(bytes + 0x1c, NOP);
	make_object(&test, bytes);
	function = zc_obj_add_symbol(test.object, "lib_function", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
	lib_data = zc_obj_add_symbol(test.object, "lib_data", ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_OBJ_UNDEF, 0, 0);
	lib_tls = zc_obj_add_symbol(test.object, "lib_tls", ZC_STB_GLOBAL, ZC_STT_TLS, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 0x00, ZC_R_PPC64_REL24, function, 0);
	zc_obj_add_reloc(test.object, test.text, 0x12, ZC_R_PPC64_GOT_TLSGD16_HA, lib_tls, 0);
	zc_obj_add_reloc(test.object, test.text, 0x16, ZC_R_PPC64_GOT_TLSGD16_LO, lib_tls, 0);
	zc_obj_add_reloc(test.object, test.text, 0x18, ZC_R_PPC64_TLSGD, lib_tls, 0);
	add_reloc(&test, test.text, 0x18, ZC_R_PPC64_REL24, S_GET_ADDR, 0);
	zc_obj_add_reloc(test.object, test.text, 0x22, ZC_R_PPC64_GOT16_HA, lib_data, 0);
	zc_obj_add_reloc(test.object, test.text, 0x26, ZC_R_PPC64_GOT16_LO_DS, lib_data, 0);
	zc_obj_add_reloc(test.object, test.data, 0x10, ZC_R_PPC64_ADDR64, lib_data, 8);
	file_path(output, sizeof(output), "pie");
	status = link_object(&test, library_path, LK_OUTPUT_PIE, NULL, output, out, text_log, sizeof(text_log));
	remove(output);
	remove(library_path);
	CHECK_I64(status, 0);
	CHECK_STR(text_log, "");
	CHECK(out->length > 0x200U);
	if (out->length <= 0x200U) {
		free(out);
		free_object(&test);
		return;
	}

	/* The layout facts, and the library as a needed object. */
	text = find_section(out, ".text");
	plt = find_section(out, ".plt");
	got = find_section(out, ".got");
	data = find_section(out, ".data");
	CHECK_U64(plt.size, 2U * STUB_SIZE);
	CHECK_U64(got.size, 5U * SLOT_SIZE);
	CHECK_U64(dynamic_string_present(out, "libp64t.so"), 1);

	/* The stubs and the calls through them. */
	check_stub(out, &plt, 0, 0);
	check_stub(out, &plt, 1, 3);
	code = out->bytes + text.offset;
	CHECK_U64(get32(code + 0x00), branch_word(text.address + 0x00U, plt.address));
	CHECK_U64(get32(code + 0x04), LD_R2_24_R1);
	CHECK_U64(get32(code + 0x18), branch_word(text.address + 0x18U, plt.address + STUB_SIZE));
	CHECK_U64(get32(code + 0x1c), LD_R2_24_R1);

	/* The halves of the pair (slots 1 and 2) and of the slot of lib_data (4). */
	CHECK_U64(get16(code + 0x12), 0);
	CHECK_U64(get16(code + 0x16), 0x8008);
	CHECK_U64(get16(code + 0x22), 0);
	CHECK_U64(get16(code + 0x26), 0x8020);
	CHECK_U64(get_be(out->bytes + data.offset + 0x10U, 8), 0);

	/* Every one of the library's names is looked up by the loader. */
	dyn_count = read_relocations(out, ".rela.dyn", dyn);
	jump_count = read_relocations(out, ".rela.plt", jump);
	CHECK_U64(dyn_count, 4);
	CHECK_U64(jump_count, 2);
	found = find_relocation(jump, jump_count, R_JMP_SLOT, got.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "lib_function");
	found = find_relocation(jump, jump_count, R_JMP_SLOT, got.address + 3U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "__tls_get_addr");
	found = find_relocation(dyn, dyn_count, R_DTPMOD64, got.address + SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "lib_tls");
	found = find_relocation(dyn, dyn_count, R_DTPREL64, got.address + 2U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "lib_tls");
	found = find_relocation(dyn, dyn_count, R_GLOB_DAT, got.address + 4U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "lib_data");
	found = find_relocation(dyn, dyn_count, R_ADDR64, data.address + 0x10U);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "lib_data");
		CHECK_U64(found->addend, 8);
	}

	free(out);
	free_object(&test);
}

/* The relocations a position-independent output cannot make are refused with the reason. */
static void
test_refused(void)
{
	unsigned char call[TEXT_SIZE];
	unsigned char not_nop[TEXT_SIZE];

	/* A call and the nop after it, and a call followed by another instruction. */
	memset(call, 0, sizeof(call));
	put32(call + 0x00, BL);
	put32(call + 0x04, NOP);
	put32(call + TEXT_SIZE - 4U, BL);
	memset(not_nop, 0, sizeof(not_nop));
	put32(not_nop + 0x00, BL);
	put32(not_nop + 0x04, 0x60000001UL);

	/* A call to a name found at run time needs the nop after it for the restore of the TOC pointer, and has no addend. */
	refuse(LK_OUTPUT_SHARED, not_nop, 0, 0x00, ZC_R_PPC64_REL24, S_EXT_FUNCTION, 0, "is not followed by a nop");
	refuse(LK_OUTPUT_SHARED, call, 0, 0x00, ZC_R_PPC64_REL24, S_EXT_FUNCTION, 4, "has an addend");
	refuse(LK_OUTPUT_SHARED, call, 0, TEXT_SIZE - 4U, ZC_R_PPC64_REL24, S_EXT_FUNCTION, 0, "has no instruction after it");

	/* A displacement to a name found at run time has no value now: PC-relative and TOC-relative types. */
	refuse(LK_OUTPUT_SHARED, NULL, 0, 0x02, ZC_R_PPC64_TOC16_HA, S_PUB_DATA, 0, "against the run-time symbol `pub_data'");
	refuse(LK_OUTPUT_SHARED, NULL, 0, 0x02, ZC_R_PPC64_REL16_HA, S_EXT_DATA, 0, "against the run-time symbol `ext_data'");
	refuse(LK_OUTPUT_SHARED, NULL, 0, 0x00, ZC_R_PPC64_REL14, S_EXT_FUNCTION, 0, "against the run-time symbol `ext_function'");
	refuse(LK_OUTPUT_SHARED, NULL, 1, 0x00, ZC_R_PPC64_REL64, S_EXT_DATA, 0, "against the run-time symbol `ext_data'");

	/* A narrow absolute address cannot be relocated at run time. */
	refuse(LK_OUTPUT_SHARED, NULL, 1, 0x00, ZC_R_PPC64_ADDR32, S_PUB_DATA, 0, "cannot be used in a position-independent output");
	refuse(LK_OUTPUT_PIE, NULL, 0, 0x02, ZC_R_PPC64_ADDR16_HA, S_HID_DATA, 0, "cannot be used in a position-independent output");

	/* A pointer the loader writes needs a section it may write. */
	refuse(LK_OUTPUT_SHARED, NULL, 2, 0x00, ZC_R_PPC64_ADDR64, S_EXT_DATA, 0, "read-only section");
	refuse(LK_OUTPUT_PIE, NULL, 2, 0x00, ZC_R_PPC64_ADDR64, S_HID_DATA, 0, "read-only section");
	refuse(LK_OUTPUT_PIE, NULL, 2, 0x00, ZC_R_PPC64_TOC, S_NONE, 0, "read-only section");

	/* A pointer that reaches past the end of its section. */
	refuse(LK_OUTPUT_PIE, NULL, 1, 0x3c, ZC_R_PPC64_ADDR64, S_HID_DATA, 0, "extends past the end");

	/* The models that count from the thread pointer need the loader to place the block and to write TPREL64, which it does not. */
	refuse(LK_OUTPUT_SHARED, NULL, 0, 0x02, ZC_R_PPC64_TPREL16_HA, S_TV_HID, 0, "fixed offset from the thread pointer");
	refuse(LK_OUTPUT_PIE, NULL, 0, 0x02, ZC_R_PPC64_TPREL16_HA, S_TV_PUB, 0, "fixed offset from the thread pointer");
	refuse(LK_OUTPUT_SHARED, NULL, 0, 0x02, ZC_R_PPC64_GOT_TPREL16_HA, S_TV_PUB, 0, "fixed offset from the thread pointer");

	/* The local-dynamic offsets are for a name bound in this output. */
	refuse(LK_OUTPUT_SHARED, NULL, 0, 0x02, ZC_R_PPC64_DTPREL16_HA, S_EXT_TLS, 0, "is not bound in this output");
	refuse(LK_OUTPUT_SHARED, NULL, 0, 0x02, ZC_R_PPC64_DTPREL16_HA, S_TV_PUB, 0, "is not bound in this output");

	/* The pair of slots is the symbol's, so the general-dynamic relocation has no place for an addend. */
	refuse(LK_OUTPUT_SHARED, NULL, 0, 0x02, ZC_R_PPC64_GOT_TLSGD16_HA, S_TV_HID, 8, "has an addend");

	/* A GOT slot holds the symbol's own address (the check of the static link, kept). */
	refuse(LK_OUTPUT_SHARED, NULL, 0, 0x02, ZC_R_PPC64_GOT16_HA, S_EXT_DATA, 8, "with an addend is not supported");
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_shared();
	test_pie_local();
	test_shared_tls();
	test_pie_library();
	test_refused();

	/* The summary line the runner reads. */
	status = check_report("test_ld_p64_dyn");
	return status;
}
