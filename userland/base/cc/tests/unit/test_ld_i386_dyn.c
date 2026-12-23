/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the i386 relocations of the linker in a position-independent executable and a shared object: the
 * procedure linkage table entry, the global offset table, the run-time relocations (R_386_RELATIVE, R_386_32,
 * R_386_GLOB_DAT, R_386_JUMP_SLOT, R_386_TLS_DTPMOD32 and R_386_TLS_DTPOFF32), and the thread-local models that stay
 * dynamic.
 *
 * The objects are made in memory, so the bytes around each field are the ones the test chooses.  The expected values
 * are worked out by hand from the psABI formulas ([I386ABI] 3.3.1 Table 3.6, 4.4.1 and 4.4.3) and the instruction
 * forms of [SDM2]; the addresses they depend on (the sections') are read back from the output file's headers.  Slots
 * of the table are made in the order the relocations are scanned, four bytes each, from the start of .got.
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

/* The most dynamic relocations of one table these tests read. */
#define RELOC_MAX 32U

/* The types of dynamic relocations the loader processes on i386 (none other is made). */
#define R_NONE		0U
#define R_32		1U
#define R_GLOB_DAT	6U
#define R_JUMP_SLOT	7U
#define R_RELATIVE	8U
#define R_TPOFF		14U
#define R_DTPMOD32	35U
#define R_DTPOFF32	36U

/* The size of one entry of the procedure linkage table and of one slot of the table. */
#define PLT_SIZE	16U
#define SLOT_SIZE	4U

/* The offsets in the text of the test object, and the length of the text. */
#define TEXT_SIZE	64U
#define HIDDEN_FUNCTION_OFFSET	0x20U

/*
 * One test object: .text, a writable .data and a read-only .rodata, a thread-local .tdata and .tbss, and the symbols
 * the relocations name.
 */
struct test_object {
	struct zc_obj *object;
	uint32_t text;
	uint32_t data;
	uint32_t rodata;
	uint32_t start;			/* _start, the first byte of .text */
	uint32_t hid_function;		/* a hidden function in .text */
	uint32_t hid_data;		/* a hidden object at the start of .data */
	uint32_t pub_data;		/* a global object of default visibility at .data + 4 */
	uint32_t abs_a;			/* an absolute symbol, 0x1234 */
	uint32_t ext_function;		/* undefined function */
	uint32_t ext_data;		/* undefined object */
	uint32_t got;			/* the undefined _GLOBAL_OFFSET_TABLE_ */
	uint32_t tv_pub;		/* a global thread-local symbol of default visibility at the start of .tdata */
	uint32_t tv_hid;		/* a hidden thread-local symbol 4 bytes into .tdata */
	uint32_t tb_hid;		/* a hidden thread-local symbol at the start of .tbss */
	uint32_t get_addr;		/* the undefined ___tls_get_addr */
};

/* The output file as bytes. */
struct output {
	unsigned char bytes[FILE_MAX];
	size_t length;
};

/* Where a section of an output file is, in memory and in the file. */
struct section {
	int found;
	uint32_t address;
	uint32_t offset;
	uint32_t size;
};

/* One dynamic relocation read from a table. */
struct relocation {
	uint32_t offset;
	uint32_t type;
	uint32_t symbol;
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
	sprintf(path, "%s/zcc-ldi386dyn-%lu-%s", directory, (unsigned long)getpid(), tag);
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

/* Finds a section of an ELF32 little-endian file by name; found is 0 when there is none. */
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
	uint32_t section_offset;
	uint32_t section_count;
	uint32_t section_size;
	uint32_t string_index;
	uint32_t index;

	/* The tables of the headers. */
	memset(&result, 0, sizeof(result));
	bytes = out->bytes;
	CHECK(out->length > 52U);
	if (out->length <= 52U)
		return result;
	section_offset = get32(bytes + 32);
	section_size = get16(bytes + 46);
	section_count = get16(bytes + 48);
	string_index = get16(bytes + 50);
	CHECK(section_offset + section_count * section_size <= out->length);
	if (section_offset + section_count * section_size > out->length)
		return result;

	/* The names of the sections. */
	header = bytes + section_offset + string_index * section_size;
	names = bytes + get32(header + 16);

	/* The section named wanted. */
	for (index = 1;
	     index < section_count;
	     index++) {
		header = bytes + section_offset + index * section_size;
		name = (const char *)names + get32(header);
		if (strcmp(name, wanted) != 0)
			continue;
		result.found = 1;
		result.address = get32(header + 12);
		result.offset = get32(header + 16);
		result.size = get32(header + 20);
		return result;
	}
	return result;
}

/* Returns the name of the dynamic symbol with an index, or "?" when the file has no such symbol. */
static const char *
dynamic_symbol_name(
	const struct output *out,
	uint32_t index)
{
	struct section dynsym;
	struct section dynstr;

	/* The symbol table has 16-byte entries and the name is an offset into the strings. */
	dynsym = find_section(out, ".dynsym");
	dynstr = find_section(out, ".dynstr");
	if (dynsym.found == 0 || dynstr.found == 0)
		return "?";
	if ((index + 1U) * 16U > dynsym.size)
		return "?";
	return (const char *)out->bytes + dynstr.offset + get32(out->bytes + dynsym.offset + index * 16U);
}

/* Reads the entries of a table of REL relocations (8 bytes: the place and the symbol and type); returns how many. */
static unsigned
read_relocations(
	const struct output *out,
	const char *name,
	struct relocation *list)
{
	struct section table;
	const unsigned char *entry;
	uint32_t info;
	unsigned count;
	unsigned index;

	/* A table that the file does not have is empty. */
	table = find_section(out, name);
	if (table.found == 0)
		return 0;
	CHECK_U64(table.size % 8U, 0);
	count = table.size / 8U;
	CHECK(count <= RELOC_MAX);
	if (count > RELOC_MAX)
		count = RELOC_MAX;

	/* The place, and the info word holds the symbol above the low byte, which is the type. */
	for (index = 0;
	     index < count;
	     index++) {
		entry = out->bytes + table.offset + index * 8U;
		info = get32(entry + 4);
		list[index].offset = get32(entry);
		list[index].type = info & 0xffU;
		list[index].symbol = info >> 8;
	}
	return count;
}

/* Counts the relocations of a type in a table. */
static unsigned
count_type(
	const struct relocation *list,
	unsigned count,
	uint32_t type)
{
	unsigned found;
	unsigned index;

	/* One at a time. */
	found = 0;
	for (index = 0;
	     index < count;
	     index++) {
		if (list[index].type == type)
			found++;
	}
	return found;
}

/* Finds the relocation of a type at a place; NULL when there is none. */
static const struct relocation *
find_relocation(
	const struct relocation *list,
	unsigned count,
	uint32_t type,
	uint32_t offset)
{
	unsigned index;

	/* One at a time. */
	for (index = 0;
	     index < count;
	     index++) {
		if (list[index].type == type && list[index].offset == offset)
			return &list[index];
	}
	return NULL;
}

/*
 * Makes the test object: .text of TEXT_SIZE bytes (filled with the bytes the test gives, 0xaa after), a writable
 * .data of 16 bytes, a read-only .rodata of 4 bytes, a thread-local .tdata of 8 bytes and .tbss of 4, and the symbols.
 */
static void
make_object(
	struct test_object *test,
	const unsigned char *text,
	size_t size)
{
	struct zc_obj_section *section;
	struct zc_obj_symbol *symbol;
	uint32_t tdata;
	uint32_t tbss;
	size_t position;

	/* The code section: the bytes of the test, then 0xaa. */
	test->object = zc_xmalloc(sizeof(*test->object));
	zc_obj_init(test->object, &zc_target_i386);
	test->text = zc_obj_add_section(test->object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(test->object, test->text);
	section->size = TEXT_SIZE;
	for (position = 0;
	     position < TEXT_SIZE;
	     position++)
		zc_buf_putc(&section->data, position < size ? text[position] : 0xaa);

	/* The data sections. */
	test->data = zc_obj_add_section(test->object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 0);
	section = zc_obj_section_at(test->object, test->data);
	section->size = 16;
	for (position = 0;
	     position < 16U;
	     position++)
		zc_buf_putc(&section->data, 0x55);
	test->rodata = zc_obj_add_section(test->object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 4, 0);
	section = zc_obj_section_at(test->object, test->rodata);
	section->size = 4;
	for (position = 0;
	     position < 4U;
	     position++)
		zc_buf_putc(&section->data, 0x66);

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

	/* The symbols; the hidden ones bind in the output. */
	test->start = zc_obj_add_symbol(test->object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, test->text, 0, 4);
	test->hid_function = zc_obj_add_symbol(test->object, "hid_function", ZC_STB_GLOBAL, ZC_STT_FUNC, test->text, HIDDEN_FUNCTION_OFFSET, 4);
	zc_obj_symbol_at(test->object, test->hid_function)->visibility = ZC_STV_HIDDEN;
	test->hid_data = zc_obj_add_symbol(test->object, "hid_data", ZC_STB_GLOBAL, ZC_STT_OBJECT, test->data, 0, 4);
	zc_obj_symbol_at(test->object, test->hid_data)->visibility = ZC_STV_HIDDEN;
	test->pub_data = zc_obj_add_symbol(test->object, "pub_data", ZC_STB_GLOBAL, ZC_STT_OBJECT, test->data, 4, 4);
	test->abs_a = zc_obj_add_symbol(test->object, "abs_a", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x1234UL, 0);
	test->ext_function = zc_obj_add_symbol(test->object, "ext_function", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
	test->ext_data = zc_obj_add_symbol(test->object, "ext_data", ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_OBJ_UNDEF, 0, 0);
	test->got = zc_obj_add_symbol(test->object, "_GLOBAL_OFFSET_TABLE_", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	test->tv_pub = zc_obj_add_symbol(test->object, "tv_pub", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 0, 4);
	test->tv_hid = zc_obj_add_symbol(test->object, "tv_hid", ZC_STB_GLOBAL, ZC_STT_TLS, tdata, 4, 4);
	symbol = zc_obj_symbol_at(test->object, test->tv_hid);
	symbol->visibility = ZC_STV_HIDDEN;
	test->tb_hid = zc_obj_add_symbol(test->object, "tb_hid", ZC_STB_GLOBAL, ZC_STT_TLS, tbss, 0, 4);
	zc_obj_symbol_at(test->object, test->tb_hid)->visibility = ZC_STV_HIDDEN;
	test->get_addr = zc_obj_add_symbol(test->object, "___tls_get_addr", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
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
 * Links the test object as a position-independent executable or a shared object.
 *
 * Returns lk_link's status; the output (if any) is read into out, the diagnostics into text.
 */
static int
link_object(
	struct test_object *test,
	enum lk_output_kind kind,
	struct output *out,
	char *text,
	size_t text_size)
{
	struct lk_options options;
	struct lk_input input;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	int status;

	/* The real relocation part of the target: no override.  A program needs no start symbol of its own beyond _start. */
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
	zc_diag_init(&diag, "test_ld_i386_dyn", log);
	status = lk_link(&options, &input, 1, &diag);
	diag_text(log, text, text_size);
	fclose(log);

	/* The output, when there is one. */
	out->length = read_file(output, out->bytes);
	remove(output);
	return status;
}

/* Links the test object as a shared object and checks that it succeeds with no diagnostic. */
static void
link_shared_ok(
	struct test_object *test,
	struct output *out)
{
	char text[1024];
	int status;

	/* The link is clean and makes a file. */
	status = link_object(test, LK_OUTPUT_SHARED, out, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "");
	CHECK(out->length > 0x200U);
}

/* Links the test object and checks that the link fails with the message and leaves no output. */
static void
link_refused(
	struct test_object *test,
	enum lk_output_kind kind,
	const char *message)
{
	struct output *out;
	char text[1024];
	int status;

	/* The output is large, so it is on the heap. */
	out = zc_xmalloc(sizeof(*out));

	/* The link fails with the diagnostic and leaves no output. */
	status = link_object(test, kind, out, text, sizeof(text));
	CHECK_I64(status, -1);
	CHECK_U64(out->length, 0);
	CHECK(strstr(text, message) != NULL);
	if (strstr(text, message) == NULL)
		printf("expected \"%s\" in: %s\n", message, text);
	free(out);
}

/*
 * A shared object: the PLT entry, the slots of the table, the data words and the run-time relocations of each.
 *
 * Worked by hand (T the start of .text, P of .plt, G of .got, D of .data; slots are four bytes from G in the order
 * the relocations are scanned: 0 the PLT entry of ext_function, 1 ext_data, 2 pub_data):
 *    1  R_386_PLT32  ext_function - 4 = P + 0 - 4 - (T + 1)         the entry is the first of the PLT
 *    6  R_386_PC32   hid_function - 4 = (T + 0x20) - 4 - (T + 6)    = 22, bound here, no PLT
 *   11  R_386_GOTPC  GOT + 3         = G + 3 - (T + 11)
 *   16  R_386_GOTOFF hid_data + 0    = D - G
 *   22  R_386_GOT32  ext_data        = slot 1 - G = 4
 *   28  R_386_GOT32  pub_data        = slot 2 - G = 8
 *   34  R_386_GOTOFF hid_data + 8    = D + 8 - G
 * The words of .data: at 0 hid_data + 4 (RELATIVE: the word is the address D + 4), at 4 ext_data + 8 (R_386_32 against
 * the name: the word is the addend 8), at 8 abs_a (an absolute value, 0x1234, no relocation), at 12 pub_data (a name
 * another module may replace in a shared object: R_386_32 against it, the word is the addend 0).
 * The PLT entry is ff a3 and the distance of slot 0 from G (0), then ten int3.  The dynamic relocation table holds
 * RELATIVE at D, R_386_32 at D + 4 and D + 12, GLOB_DAT at slot 1 and slot 2; the PLT's table JUMP_SLOT at slot 0.
 */
static void
test_shared(void)
{
	static const unsigned char plt_entry[PLT_SIZE] = {
		0xff, 0xa3, 0x00, 0x00, 0x00, 0x00, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc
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
	const unsigned char *words;
	uint32_t slot1;
	uint32_t slot2;
	unsigned dyn_count;
	unsigned jump_count;

	/* The relocations of the table above. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 1, ZC_R_386_PLT32, test.ext_function, -4);
	zc_obj_add_reloc(test.object, test.text, 6, ZC_R_386_PC32, test.hid_function, -4);
	zc_obj_add_reloc(test.object, test.text, 11, ZC_R_386_GOTPC, test.got, 3);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_386_GOTOFF, test.hid_data, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_386_GOT32, test.ext_data, 0);
	zc_obj_add_reloc(test.object, test.text, 28, ZC_R_386_GOT32, test.pub_data, 0);
	zc_obj_add_reloc(test.object, test.text, 34, ZC_R_386_GOTOFF, test.hid_data, 8);
	zc_obj_add_reloc(test.object, test.data, 0, ZC_R_386_32, test.hid_data, 4);
	zc_obj_add_reloc(test.object, test.data, 4, ZC_R_386_32, test.ext_data, 8);
	zc_obj_add_reloc(test.object, test.data, 8, ZC_R_386_32, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.data, 12, ZC_R_386_32, test.pub_data, 0);
	out = zc_xmalloc(sizeof(*out));
	link_shared_ok(&test, out);

	/* The sections the expectations rest on. */
	text = find_section(out, ".text");
	plt = find_section(out, ".plt");
	got = find_section(out, ".got");
	data = find_section(out, ".data");
	CHECK(text.found && plt.found && got.found && data.found);
	CHECK_U64(plt.size, PLT_SIZE);
	CHECK_U64(got.size, 3U * SLOT_SIZE);
	CHECK_U64(got.address % 4U, 0);
	slot1 = got.address + SLOT_SIZE;
	slot2 = got.address + 2U * SLOT_SIZE;

	/* Each field of the text is as worked out. */
	code = out->bytes + text.offset;
	CHECK_U64(get32(code + 1), plt.address - 4U - (text.address + 1U));
	CHECK_U64(get32(code + 6), 22);
	CHECK_U64(get32(code + 11), got.address + 3U - (text.address + 11U));
	CHECK_U64(get32(code + 16), data.address - got.address);
	CHECK_U64(get32(code + 22), slot1 - got.address);
	CHECK_U64(get32(code + 28), slot2 - got.address);
	CHECK_U64(get32(code + 34), data.address + 8U - got.address);

	/* The PLT entry jumps through slot 0, named from the start of the table, and is padded with int3. */
	CHECK_MEM(out->bytes + plt.offset, plt_entry, sizeof(plt_entry));

	/* The words of .data: the address of hid_data plus 4 (to be moved by the base), the addends, the absolute value and the addend 0. */
	words = out->bytes + data.offset;
	CHECK_U64(get32(words + 0), data.address + 4U);
	CHECK_U64(get32(words + 4), 8);
	CHECK_U64(get32(words + 8), 0x1234);
	CHECK_U64(get32(words + 12), 0);

	/* The slots start as zero: the loader fills them. */
	CHECK_U64(get32(out->bytes + got.offset), 0);
	CHECK_U64(get32(out->bytes + got.offset + 4U), 0);
	CHECK_U64(get32(out->bytes + got.offset + 8U), 0);

	/* The table of the run-time relocations. */
	dyn_count = read_relocations(out, ".rel.dyn", dyn);
	CHECK_U64(dyn_count, 5);
	CHECK_U64(count_type(dyn, dyn_count, R_RELATIVE), 1);
	CHECK_U64(count_type(dyn, dyn_count, R_32), 2);
	CHECK_U64(count_type(dyn, dyn_count, R_GLOB_DAT), 2);
	CHECK_U64(count_type(dyn, dyn_count, R_TPOFF), 0);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, data.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->symbol, 0);
	found = find_relocation(dyn, dyn_count, R_32, data.address + 4U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext_data");
	found = find_relocation(dyn, dyn_count, R_32, data.address + 12U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "pub_data");
	found = find_relocation(dyn, dyn_count, R_GLOB_DAT, slot1);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext_data");
	found = find_relocation(dyn, dyn_count, R_GLOB_DAT, slot2);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "pub_data");

	/* The PLT's table: one JUMP_SLOT, at slot 0, against ext_function. */
	jump_count = read_relocations(out, ".rel.plt", jump);
	CHECK_U64(jump_count, 1);
	found = find_relocation(jump, jump_count, R_JUMP_SLOT, got.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext_function");

	free(out);
	free_object(&test);
}

/*
 * A position-independent executable whose only dynamic relocations are of its own addresses: the same data words as the
 * shared object, with every name defined here (nothing replaces a definition of an executable).
 *
 * Worked by hand: the words at 0 and 12 and the slot of pub_data are R_386_RELATIVE (the word holds the address, the
 * loader adds the base), the absolute word has none, and a call to a function bound here is a direct PC32.
 *   0  R_386_32   hid_data + 4  -> word D + 4            RELATIVE
 *   4  R_386_32   pub_data + 0  -> word D + 4            RELATIVE
 *   8  R_386_32   abs_a         -> 0x1234                none
 *  12  R_386_32   hid_data + 8  -> word D + 8            RELATIVE
 * and text 0: R_386_GOT32 pub_data = slot 0 - G = 0, whose slot holds D + 4 with a RELATIVE relocation; text 4:
 * R_386_PC32 hid_function - 4 = 0x20 - 4 - 4 = 24.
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
	const unsigned char *words;
	char log_text[1024];
	unsigned dyn_count;
	int status;

	/* The relocations of the table above. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_GOT32, test.pub_data, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_386_PC32, test.hid_function, -4);
	zc_obj_add_reloc(test.object, test.data, 0, ZC_R_386_32, test.hid_data, 4);
	zc_obj_add_reloc(test.object, test.data, 4, ZC_R_386_32, test.pub_data, 0);
	zc_obj_add_reloc(test.object, test.data, 8, ZC_R_386_32, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.data, 12, ZC_R_386_32, test.hid_data, 8);
	out = zc_xmalloc(sizeof(*out));
	status = link_object(&test, LK_OUTPUT_PIE, out, log_text, sizeof(log_text));
	CHECK_I64(status, 0);
	CHECK_STR(log_text, "");
	CHECK(out->length > 0x200U);

	/* The sections. */
	text = find_section(out, ".text");
	got = find_section(out, ".got");
	data = find_section(out, ".data");
	CHECK(text.found && got.found && data.found);
	CHECK_U64(got.size, SLOT_SIZE);
	CHECK(!find_section(out, ".plt").found);

	/* The fields. */
	CHECK_U64(get32(out->bytes + text.offset + 0), 0);
	CHECK_U64(get32(out->bytes + text.offset + 4), 24);
	words = out->bytes + data.offset;
	CHECK_U64(get32(words + 0), data.address + 4U);
	CHECK_U64(get32(words + 4), data.address + 4U);
	CHECK_U64(get32(words + 8), 0x1234);
	CHECK_U64(get32(words + 12), data.address + 8U);
	CHECK_U64(get32(out->bytes + got.offset), data.address + 4U);

	/* Four RELATIVE words and the slot, no relocation against a name, and no thread-pointer offset. */
	dyn_count = read_relocations(out, ".rel.dyn", dyn);
	CHECK_U64(dyn_count, 4);
	CHECK_U64(count_type(dyn, dyn_count, R_RELATIVE), 4);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, got.address);
	CHECK(found != NULL);
	CHECK(find_relocation(dyn, dyn_count, R_RELATIVE, data.address) != NULL);
	CHECK(find_relocation(dyn, dyn_count, R_RELATIVE, data.address + 4U) != NULL);
	CHECK(find_relocation(dyn, dyn_count, R_RELATIVE, data.address + 12U) != NULL);
	CHECK(find_relocation(dyn, dyn_count, R_RELATIVE, data.address + 8U) == NULL);

	free(out);
	free_object(&test);
}

/*
 * The general-dynamic and local-dynamic models of a shared object: the sequences stay, with the run-time relocations
 * of their slots.
 *
 *   0  8d 04 1d [GD tv_pub]  e8 [PLT32 ___tls_get_addr -4]    leal x@tlsgd(,%ebx,1), %eax and the call (12 bytes)
 *  12  8d 83 [GD tv_hid]  e8 [PLT32 ___tls_get_addr -4] 90   the form with a base register and a nop (12 bytes)
 *  24  8d 83 [LDM] e8 [PLT32 ___tls_get_addr -4]             11 bytes
 *  35  8d 90 [LDO_32 tb_hid]                                  leal x@dtpoff(%eax), %edx
 * Slots (four bytes from G, in the order the relocations are scanned): 0 and 1 the pair of tv_pub (a name another
 * module may replace: DTPMOD32 and DTPOFF32 against it), 2 the PLT entry of ___tls_get_addr, 3 and 4 the pair of tv_hid
 * (bound here: DTPMOD32 for this module, and the offset 4 of tv_hid in the block, a constant), 5 and 6 the module's own
 * pair (DTPMOD32, 0).  The fields are the distances of the pairs from G: 0, 12 and 20.  tb_hid is 8 bytes into the block (after the 8 bytes
 * of .tdata), so the dtpoff field is 8.
 */
static void
test_shared_tls(void)
{
	static const unsigned char instructions[46] = {
		0x8d, 0x04, 0x1d, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8d, 0x83, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa, 0x90,
		0x8d, 0x83, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa,
		0x8d, 0x90, 0xaa, 0xaa, 0xaa, 0xaa
	};
	struct test_object test;
	struct output *out;
	struct section text;
	struct section plt;
	struct section got;
	struct relocation dyn[RELOC_MAX];
	struct relocation jump[RELOC_MAX];
	const struct relocation *found;
	const unsigned char *code;
	unsigned dyn_count;
	unsigned jump_count;

	/* The relocations of the fields, and of the calls, which the linker makes in a shared object. */
	make_object(&test, instructions, sizeof(instructions));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv_pub, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_PLT32, test.get_addr, -4);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_386_TLS_GD, test.tv_hid, 0);
	zc_obj_add_reloc(test.object, test.text, 19, ZC_R_386_PLT32, test.get_addr, -4);
	zc_obj_add_reloc(test.object, test.text, 26, ZC_R_386_TLS_LDM, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 31, ZC_R_386_PLT32, test.get_addr, -4);
	zc_obj_add_reloc(test.object, test.text, 37, ZC_R_386_TLS_LDO_32, test.tb_hid, 0);
	out = zc_xmalloc(sizeof(*out));
	link_shared_ok(&test, out);

	/* The sections. */
	text = find_section(out, ".text");
	plt = find_section(out, ".plt");
	got = find_section(out, ".got");
	CHECK(text.found && plt.found && got.found);
	CHECK_U64(plt.size, PLT_SIZE);
	CHECK_U64(got.size, 7U * SLOT_SIZE);

	/* The sequences stay (the bytes around the fields are untouched) and the fields are as worked out. */
	code = out->bytes + text.offset;
	CHECK_U64(code[0], 0x8d);
	CHECK_U64(code[1], 0x04);
	CHECK_U64(code[2], 0x1d);
	CHECK_U64(get32(code + 3), 0);
	CHECK_U64(code[7], 0xe8);
	CHECK_U64(get32(code + 8), plt.address - 4U - (text.address + 8U));
	CHECK_U64(code[12], 0x8d);
	CHECK_U64(code[13], 0x83);
	CHECK_U64(get32(code + 14), 12);
	CHECK_U64(code[18], 0xe8);
	CHECK_U64(get32(code + 19), plt.address - 4U - (text.address + 19U));
	CHECK_U64(code[23], 0x90);
	CHECK_U64(get32(code + 26), 20);
	CHECK_U64(get32(code + 31), plt.address - 4U - (text.address + 31U));
	CHECK_U64(code[35], 0x8d);
	CHECK_U64(code[36], 0x90);
	CHECK_U64(get32(code + 37), 8);

	/* The slots: DTPMOD32 and DTPOFF32 against tv_pub, DTPMOD32 for this module and the constant offset of tv_hid, the module's own pair. */
	dyn_count = read_relocations(out, ".rel.dyn", dyn);
	CHECK_U64(dyn_count, 4);
	CHECK_U64(count_type(dyn, dyn_count, R_DTPMOD32), 3);
	CHECK_U64(count_type(dyn, dyn_count, R_DTPOFF32), 1);
	CHECK_U64(count_type(dyn, dyn_count, R_TPOFF), 0);
	found = find_relocation(dyn, dyn_count, R_DTPMOD32, got.address + 0U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "tv_pub");
	found = find_relocation(dyn, dyn_count, R_DTPOFF32, got.address + 1U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "tv_pub");
	found = find_relocation(dyn, dyn_count, R_DTPMOD32, got.address + 3U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->symbol, 0);
	found = find_relocation(dyn, dyn_count, R_DTPMOD32, got.address + 5U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->symbol, 0);
	CHECK_U64(get32(out->bytes + got.offset + 4U * SLOT_SIZE), 4);
	CHECK_U64(get32(out->bytes + got.offset + 6U * SLOT_SIZE), 0);

	/* The PLT's table: ___tls_get_addr, once. */
	jump_count = read_relocations(out, ".rel.plt", jump);
	CHECK_U64(jump_count, 1);
	found = find_relocation(jump, jump_count, R_JUMP_SLOT, got.address + 2U * SLOT_SIZE);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "___tls_get_addr");

	free(out);
	free_object(&test);
}

/*
 * A position-independent executable keeps the local-exec form for its own thread-local symbols: no slot, no
 * R_386_TLS_* relocation, and the call of ___tls_get_addr is gone.
 *
 *   0  8d 04 1d [GD tv_hid] e8 [PLT32 ___tls_get_addr -4]   -> movl %gs:0, %eax; subl $8, %eax (tv_hid is 4 bytes into the 12-byte template, 8 below the thread pointer)
 */
static void
test_pie_tls(void)
{
	static const unsigned char instructions[12] = {
		0x8d, 0x04, 0x1d, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa
	};
	static const unsigned char expected[12] = {
		0x65, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x81, 0xe8, 0x08, 0x00, 0x00, 0x00
	};
	struct test_object test;
	struct output *out;
	struct section text;
	struct relocation dyn[RELOC_MAX];
	char log_text[1024];
	unsigned dyn_count;
	int status;

	/* The field and the call, which the linker removes. */
	make_object(&test, instructions, sizeof(instructions));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GD, test.tv_hid, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_386_PLT32, test.get_addr, -4);
	out = zc_xmalloc(sizeof(*out));
	status = link_object(&test, LK_OUTPUT_PIE, out, log_text, sizeof(log_text));
	CHECK_I64(status, 0);
	CHECK_STR(log_text, "");

	/* The sequence is rewritten, and nothing is left for the loader. */
	text = find_section(out, ".text");
	CHECK(text.found);
	CHECK_MEM(out->bytes + text.offset, expected, sizeof(expected));
	dyn_count = read_relocations(out, ".rel.dyn", dyn);
	CHECK_U64(dyn_count, 0);
	CHECK(!find_section(out, ".plt").found);

	free(out);
	free_object(&test);
}

/* The relocations a position-independent output refuses, and the thread-local ones the loader cannot place. */
static void
test_refused(void)
{
	static const unsigned char gd[12] = {
		0x8d, 0x04, 0x1d, 0xaa, 0xaa, 0xaa, 0xaa, 0xe8, 0xaa, 0xaa, 0xaa, 0xaa
	};
	struct test_object test;

	/* A PC-relative reference to a name found at run time: the PLT entry needs %ebx, which this code does not set up. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_PC32, test.ext_function, -4);
	link_refused(&test, LK_OUTPUT_SHARED, "R_386_PC32 against the run-time symbol `ext_function'");
	free_object(&test);

	/* The same for a name this object defines but another module may replace. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_PC32, test.pub_data, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "recompile with -fPIC");
	free_object(&test);

	/* A distance from the table to a name found at run time does not exist. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_386_GOTOFF, test.ext_data, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "R_386_GOTOFF against the run-time symbol `ext_data'");
	free_object(&test);

	/* An address in a read-only section needs a relocation the loader cannot make there. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.rodata, 0, ZC_R_386_32, test.hid_data, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "read-only section");
	free_object(&test);

	/* A 16-bit address in a position-independent output. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.data, 0, ZC_R_386_16, test.hid_data, 0);
	link_refused(&test, LK_OUTPUT_PIE, "position-independent output");
	free_object(&test);

	/* Initial-exec needs R_386_TLS_TPOFF, which the loader does not process: refused in a shared object, and in an executable for a name it does not define. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_GOTIE, test.tv_hid, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "initial-exec TLS");
	free_object(&test);

	/* Local-exec is a constant offset from the thread pointer, which a shared object's block does not have. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_LE, test.tv_hid, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "local-exec TLS in a shared object");
	free_object(&test);

	/* The offset in the block of a name another module may replace is not a constant. */
	make_object(&test, gd, sizeof(gd));
	zc_obj_add_reloc(test.object, test.text, 3, ZC_R_386_TLS_LDO_32, test.tv_pub, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "not defined in this output");
	free_object(&test);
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
 * Links a program with the library of the platform as a position-independent executable, as the real programs are.
 *
 * The platform's sysroot is the main checkout's (its crt1.o and libc.so, built as position-independent code); a build
 * without it says so and does not count the link as done.  hello is position-independent code as the compiler makes it:
 *   main:  pushl %ebx; call .L1; .L1: popl %ebx; addl $_GLOBAL_OFFSET_TABLE_+1, %ebx
 *          subl $8, %esp; leal message@GOTOFF(%ebx), %eax; movl %eax, (%esp); call puts@PLT
 * The test checks that the program passes mk/tools/check-dynamic-elf.py for i386, that the entry of puts in the PLT
 * jumps through the slot the JUMP_SLOT relocation fills (named from the start of the table, which is the base the code
 * keeps in %ebx), and that the call lands on that entry.
 */
static void
test_hello_link(void)
{
	static const char source[] =
		"\t.text\n\t.globl main\n\t.type main,@function\nmain:\n"
		"\tpushl %ebx\n\tcall .L1\n.L1:\n\tpopl %ebx\n\taddl $_GLOBAL_OFFSET_TABLE_+1, %ebx\n"
		"\tsubl $8, %esp\n\tleal message@GOTOFF(%ebx), %eax\n\tmovl %eax, (%esp)\n\tcall puts@PLT\n"
		"\taddl $8, %esp\n\txorl %eax, %eax\n\tpopl %ebx\n\tret\n"
		"\t.size main, . - main\n\t.section .rodata\nmessage:\n\t.asciz \"hello, world\"\n";
	struct output *out;
	struct section text;
	struct section plt;
	struct section got;
	struct section rodata;
	struct relocation jump[RELOC_MAX];
	const struct relocation *found;
	const unsigned char *code;
	const unsigned char *entry;
	const char *sysroot;
	char startup[512];
	char library[512];
	char assembly[256];
	char object[256];
	char output[256];
	char arguments[4096];
	unsigned jump_count;
	unsigned index;
	uint32_t puts_entry;
	uint32_t distance;
	int status;

	/* The sysroot of the platform, from the environment or the tree's own build. */
	sysroot = getenv("ZCC_I386_SYSROOT");
	if (sysroot == NULL || sysroot[0] == '\0')
		sysroot = "build/pc9801ns/sysroot";
	sprintf(startup, "%s/usr/lib/crt1.o", sysroot);
	sprintf(library, "%s/usr/lib/libc.so", sysroot);
	if (access(startup, R_OK) != 0 || access(library, R_OK) != 0) {
		printf("test_ld_i386_dyn: hello link NOT DONE (no sysroot at %s)\n", sysroot);
		return;
	}

	/* The program's object. */
	file_path(assembly, sizeof(assembly), "hello.s");
	file_path(object, sizeof(object), "hello.o");
	file_path(output, sizeof(output), "hello.out");
	CHECK_I64(zc_file_write(assembly, source, strlen(source), 0644), 0);
	sprintf(arguments, "--target=i386 '%s' -o '%s'", assembly, object);
	CHECK_I64(run_tool("as", arguments), 0);

	/* The link with the start-up object and the shared library. */
	sprintf(arguments, "-m elf_i386 -pie -o '%s' '%s' '%s' '%s'", output, startup, object, library);
	CHECK_I64(run_tool("ld", arguments), 0);
	out = zc_xmalloc(sizeof(*out));
	out->length = read_file(output, out->bytes);
	CHECK(out->length > 0x400U);
	if (out->length <= 0x400U) {
		free(out);
		return;
	}

	/* The output is a dynamic program for the i386 loader: the checker of the tree's tools accepts it. */
	status = system("/usr/bin/python3 --version > /dev/null 2>&1");
	if (status == 0) {
		sprintf(arguments, "/usr/bin/python3 mk/tools/check-dynamic-elf.py --machine i386 --role program '%s' > /dev/null 2>&1", output);
		CHECK_I64(system(arguments), 0);
	} else {
		printf("test_ld_i386_dyn: check-dynamic-elf NOT DONE (no /usr/bin/python3)\n");
	}

	/* The PLT has an entry for each name the program calls (__libc_init, exit and puts), in the order of the relocations that need them. */
	text = find_section(out, ".text");
	plt = find_section(out, ".plt");
	got = find_section(out, ".got");
	rodata = find_section(out, ".rodata");
	CHECK(text.found && plt.found && got.found && rodata.found);
	CHECK_U64(plt.size, 3U * PLT_SIZE);
	jump_count = read_relocations(out, ".rel.plt", jump);
	CHECK_U64(jump_count, 3);
	puts_entry = 0;
	for (index = 0;
	     index < jump_count;
	     index++) {
		/* Entry i jumps through the slot at its index: ff a3 and the slot's distance from the start of the table. */
		entry = out->bytes + plt.offset + index * PLT_SIZE;
		CHECK_U64(entry[0], 0xff);
		CHECK_U64(entry[1], 0xa3);
		distance = get32(entry + 2);
		CHECK_U64(got.address + distance, jump[index].offset);
		CHECK_U64(entry[6], 0xcc);
		CHECK_U64(entry[15], 0xcc);
		if (strcmp(dynamic_symbol_name(out, jump[index].symbol), "puts") == 0)
			puts_entry = plt.address + index * PLT_SIZE;
	}
	CHECK(puts_entry != 0);
	found = find_relocation(jump, jump_count, R_JUMP_SLOT, got.address + 2U * SLOT_SIZE);
	CHECK(found != NULL);

	/* hello's call lands on the entry of puts: main is after the start-up code, found by the call's opcode and its target. */
	code = out->bytes + text.offset;
	status = 0;
	for (index = 0;
	     index + 5U <= text.size;
	     index++) {
		if (code[index] == 0xe8 && get32(code + index + 1) == puts_entry - (text.address + index + 5U))
			status++;
	}
	CHECK_U64(status, 1);

	free(out);
	remove(output);
	remove(object);
	remove(assembly);
}


/*
 * Compiles a C program as position-independent code with the tools' own compiler and links it as a position-independent
 * executable with the platform's C library, the whole way from the C text to the bytes.
 *
 * The compiler puts the table's start in ebx with the sequence call .L; .L: popl %ebx; addl $_GLOBAL_OFFSET_TABLE_+1, %ebx
 * (e8 00 00 00 00 5b 81 c3 and a 32-bit field), so after the pop ebx is the address of the pop, and adding the field must
 * give the table's address: the test finds each such sequence and checks that.  The call of puts goes to the PLT, and
 * an exported variable is read through its slot.
 */
static void
test_compiled_hello(void)
{
	static const char source[] =
		"#include <stdio.h>\n"
		"int counter = 3;\n"
		"static int table[3] = { 1, 2, 3 };\n"
		"int main(void)\n{\n\tint i, sum = 0;\n\tfor (i = 0; i < 3; i++)\n\t\tsum += table[i];\n"
		"\tcounter += sum;\n\tputs(\"hello, world\");\n\treturn counter;\n}\n";
	struct output *out;
	struct section text;
	struct section plt;
	struct section got;
	const unsigned char *code;
	const char *sysroot;
	char startup[512];
	char library[512];
	char runtime[512];
	char program[256];
	char object[256];
	char output[256];
	char arguments[4096];
	unsigned sequences;
	unsigned plt_calls;
	uint32_t target;
	uint32_t index;

	/* The sysroot of the platform, from the environment or the tree's own build. */
	sysroot = getenv("ZCC_I386_SYSROOT");
	if (sysroot == NULL || sysroot[0] == '\0')
		sysroot = "build/pc9801ns/sysroot";
	sprintf(startup, "%s/usr/lib/crt1.o", sysroot);
	sprintf(library, "%s/usr/lib/libc.so", sysroot);
	sprintf(runtime, "%s/usr/lib/libzedbsd-compiler-rt.a", sysroot);
	if (access(startup, R_OK) != 0 || access(library, R_OK) != 0 || access(runtime, R_OK) != 0) {
		printf("test_ld_i386_dyn: compiled hello link NOT DONE (no sysroot at %s)\n", sysroot);
		return;
	}

	/* The program's source, compiled as position-independent code. */
	file_path(program, sizeof(program), "chello.c");
	file_path(object, sizeof(object), "chello.o");
	file_path(output, sizeof(output), "chello.out");
	CHECK_I64(zc_file_write(program, source, strlen(source), 0644), 0);
	sprintf(arguments, "-c -fPIC --target=i386 --sysroot='%s' '%s' -o '%s'", sysroot, program, object);
	CHECK_I64(run_tool("c89", arguments), 0);

	/* The object holds the sequence with the relocation's addend 3 in the field (1 from the assembler's expression, the distance of the add after the pop, and 2 from the field's place in the instruction), the form the usual spelling makes. */
	out = zc_xmalloc(sizeof(*out));
	out->length = read_file(object, out->bytes);
	CHECK(out->length > 0x100U);
	sequences = 0;
	for (index = 0;
	     index + 7U <= out->length;
	     index++) {
		if (out->bytes[index] == 0x5b && out->bytes[index + 1] == 0x81 && out->bytes[index + 2] == 0xc3 && get32(out->bytes + index + 3) == 3)
			sequences++;
	}

	CHECK(sequences >= 1);
	free(out);

	/* The link as a position-independent executable. */
	sprintf(arguments, "-m elf_i386 -pie -o '%s' '%s' '%s' '%s' '%s'", output, startup, object, library, runtime);
	CHECK_I64(run_tool("ld", arguments), 0);
	out = zc_xmalloc(sizeof(*out));
	out->length = read_file(output, out->bytes);
	CHECK(out->length > 0x400U);
	if (out->length <= 0x400U) {
		free(out);
		return;
	}

	/* The output is a dynamic program for the i386 loader. */
	if (system("/usr/bin/python3 --version > /dev/null 2>&1") == 0) {
		sprintf(arguments, "/usr/bin/python3 mk/tools/check-dynamic-elf.py --machine i386 --role program '%s' > /dev/null 2>&1", output);
		CHECK_I64(system(arguments), 0);
	}

	/* The sections the sequences are checked against. */
	text = find_section(out, ".text");
	plt = find_section(out, ".plt");
	got = find_section(out, ".got");
	CHECK(text.found && plt.found && got.found);
	code = out->bytes + text.offset;

	/* Each sequence that sets up the table's pointer, and each call that lands in the PLT. */
	sequences = 0;
	plt_calls = 0;
	for (index = 0;
	     index + 12U <= text.size;
	     index++) {
		if (code[index] == 0xe8 && get32(code + index + 1) == 0 && code[index + 5] == 0x5b && code[index + 6] == 0x81 && code[index + 7] == 0xc3) {
			/* ebx is the address after the call (the pop's), and the field is added to it. */
			CHECK_U64(text.address + index + 5U + get32(code + index + 8), got.address);
			sequences++;
		}

		if (code[index] == 0xe8) {
			target = text.address + index + 5U + get32(code + index + 1);
			if (target >= plt.address && target < plt.address + plt.size)
				plt_calls++;
		}
	}

	/* main sets the pointer up once, and so does the start-up code; main calls puts through the PLT. */
	CHECK(sequences >= 1);
	CHECK(plt_calls >= 1);

	free(out);
	remove(output);
	remove(object);
	remove(program);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_shared();
	test_pie_local();
	test_shared_tls();
	test_pie_tls();
	test_refused();
	test_hello_link();
	test_compiled_hello();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_i386_dyn");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
