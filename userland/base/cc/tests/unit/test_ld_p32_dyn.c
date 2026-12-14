/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the 32-bit PowerPC relocations of the linker in a position-independent executable and a shared
 * object: the call stub of the procedure linkage table (the Secure PLT of [PPC32ABI] 5.2.5.2, whose slot is a
 * word of the global offset table), the slots of the table, the run-time relocations (R_PPC_RELATIVE,
 * R_PPC_ADDR32, R_PPC_GLOB_DAT, R_PPC_JMP_SLOT, R_PPC_DTPMOD32 and R_PPC_DTPREL32), and the thread-local models
 * that stay dynamic.
 *
 * The objects are made in memory, so the bytes around each field are the ones the test chooses.  The expected
 * values are worked out by hand from the ABI formulas ([PPC32ABI] 4.13 and 4.15) and the instruction forms of
 * the Power ISA; the addresses they depend on (the sections') are read back from the output file's headers.
 * Slots of the table are four bytes each from the start of .got, in the order the relocations are scanned.  The
 * relocation tables are RELA (12 bytes: the place, the symbol and type, the addend).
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

/* The types of dynamic relocations the loader processes on ppc32 (R_PPC_TPREL32 73 is not one of them). */
#define R_ADDR32	1U
#define R_GLOB_DAT	20U
#define R_JMP_SLOT	21U
#define R_RELATIVE	22U
#define R_DTPMOD32	68U
#define R_DTPREL32	78U

/* The size of one entry of the procedure linkage table and of one slot of the table. */
#define PLT_SIZE	16U
#define SLOT_SIZE	4U

/* The size of the .text of the test objects, and the offset of the hidden function in it. */
#define TEXT_SIZE	0x100U
#define HIDDEN_FUNCTION_OFFSET	0x20U

/* The words the sequences are made of: bl, and the branch word with every field bit 0 and the others as the filler 0xaa. */
#define BL		0x48000001UL
#define BRANCH_FILLER	0xa8000002UL

/* A branch displacement: the bits 2 to 25 of a word. */
#define LOW24		0x03fffffcUL

/*
 * One test object: .text, a writable .data, a read-only .rodata, a thread-local .tdata and .tbss, and the symbols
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
	uint32_t address;
	uint32_t offset;
	uint32_t size;
};

/* One dynamic relocation read from a table. */
struct relocation {
	uint32_t offset;
	uint32_t type;
	uint32_t symbol;
	uint32_t addend;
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
	sprintf(path, "%s/zcc-ldp32dyn-%lu-%s", directory, (unsigned long)getpid(), tag);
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

/* Reads a big-endian 16-bit half-word. */
static uint32_t
get16(
	const unsigned char *bytes)
{
	return ((uint32_t)bytes[0] << 8) | (uint32_t)bytes[1];
}

/*
 * The high half the adjusted way, worked here from the definition (add 0x8000, take bits 16 to 31) apart from the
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

/* Finds a section of an ELF32 big-endian file by name; found is 0 when there is none. */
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

	/* The section named wanted (an Elf32_Shdr has the address at 12, the offset at 16 and the size at 20). */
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

/* Reads the entries of a table of RELA relocations (12 bytes: the place, the symbol and type, the addend); returns how many. */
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
	CHECK_U64(table.size % 12U, 0);
	count = table.size / 12U;
	CHECK(count <= RELOC_MAX);
	if (count > RELOC_MAX)
		count = RELOC_MAX;

	/* The place, the info word that holds the symbol above the low byte (the type), and the addend. */
	for (index = 0;
	     index < count;
	     index++) {
		entry = out->bytes + table.offset + index * 12U;
		info = get32(entry + 4);
		list[index].offset = get32(entry);
		list[index].type = info & 0xffU;
		list[index].symbol = info >> 8;
		list[index].addend = get32(entry + 8);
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
 * Makes the test object: .text of TEXT_SIZE bytes (the bytes the test gives, 0xaa after), a writable .data of 32
 * bytes, a read-only .rodata of 4 bytes, a thread-local .tdata of 8 bytes and .tbss of 4, and the symbols.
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

	/* The code section: the bytes of the test, then 0xaa. */
	test->object = zc_xmalloc(sizeof(*test->object));
	zc_obj_init(test->object, &zc_target_ppc32);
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
	section->size = 32;
	for (position = 0;
	     position < 32U;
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
	zc_obj_symbol_at(test->object, test->tv_hid)->visibility = ZC_STV_HIDDEN;
	test->tb_hid = zc_obj_add_symbol(test->object, "tb_hid", ZC_STB_GLOBAL, ZC_STT_TLS, tbss, 0, 4);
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
	zc_diag_init(&diag, "test_ld_p32_dyn", log);
	status = lk_link(&options, &input, 1, &diag);
	diag_text(log, text, text_size);
	fclose(log);

	/* The output, when there is one. */
	out->length = read_file(output, out->bytes);
	remove(output);
	return status;
}

/* Links the test object and checks that it succeeds with no diagnostic. */
static void
link_ok(
	struct test_object *test,
	enum lk_output_kind kind,
	struct output *out)
{
	char text[1024];
	int status;

	/* The link is clean and makes a file. */
	status = link_object(test, kind, out, text, sizeof(text));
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
 * The call stub of the procedure linkage table, written for slots at several distances from the start of the table.
 *
 * Worked by hand from [PPC32ABI] 5.2.5.2: a distance d below 0x8000 is lwz r11,d(r30) (0x817e0000 | d), mtctr r11
 * (0x7d6903a6), bctr (0x4e800420) and a trap (tw 31,0,0: 0x7fe00008); a longer one is addis r11,r30,#ha(d)
 * (0x3d7e0000 | ha), lwz r11,#lo(d)(r11) (0x816b0000 | lo), mtctr r11 and bctr.  The distances:
 *     0       short, d = 0
 *     8       short
 *  0x7ffc     short, the largest slot a signed 16-bit displacement reaches
 *  0x8000     long: ha = (0x8000 + 0x8000) >> 16 = 1, lo = 0x8000
 *  0x12344    long: ha = (0x12344 + 0x8000) >> 16 = 1, lo = 0x2344
 *  0x1c000    long: ha = (0x1c000 + 0x8000) >> 16 = 2, lo = 0xc000
 */
static void
test_call_stub(void)
{
	static const struct {
		uint32_t distance;
		uint32_t words[4];
	} cases[] = {
		{ 0x0, { 0x817e0000UL, 0x7d6903a6UL, 0x4e800420UL, 0x7fe00008UL } },
		{ 0x8, { 0x817e0008UL, 0x7d6903a6UL, 0x4e800420UL, 0x7fe00008UL } },
		{ 0x7ffc, { 0x817e7ffcUL, 0x7d6903a6UL, 0x4e800420UL, 0x7fe00008UL } },
		{ 0x8000, { 0x3d7e0001UL, 0x816b8000UL, 0x7d6903a6UL, 0x4e800420UL } },
		{ 0x12344, { 0x3d7e0001UL, 0x816b2344UL, 0x7d6903a6UL, 0x4e800420UL } },
		{ 0x1c000, { 0x3d7e0002UL, 0x816bc000UL, 0x7d6903a6UL, 0x4e800420UL } }
	};
	struct lk_ctx ctx;
	struct lk_output_section got;
	unsigned char stub[PLT_SIZE];
	unsigned number;
	unsigned word;

	/* The table starts at 0x20000, which only the stub's distance depends on. */
	memset(&ctx, 0, sizeof(ctx));
	memset(&got, 0, sizeof(got));
	got.address = 0x20000UL;
	ctx.s_got = &got;
	CHECK_U64(lk_target_ops_for(ZC_ARCH_PPC32)->stub_size, PLT_SIZE);
	for (number = 0;
	     number < sizeof(cases) / sizeof(cases[0]);
	     number++) {
		memset(stub, 0xee, sizeof(stub));
		lk_target_ops_for(ZC_ARCH_PPC32)->write_call_stub(&ctx, stub, 0x1000UL, 0x20000UL + cases[number].distance);
		for (word = 0;
		     word < 4U;
		     word++) {
			CHECK_U64(get32(stub + 4U * word), cases[number].words[word]);
			if (get32(stub + 4U * word) != cases[number].words[word])
				printf("  distance 0x%lx word %u\n", (unsigned long)cases[number].distance, word);
		}
	}
}

/*
 * A shared object: the PLT stub, the slots of the table, the data words and the run-time relocations of each.
 *
 * Worked by hand (T the start of .text, P of .plt, G of .got, D of .data; slots are four bytes from G in the order
 * the relocations are scanned: 0 the PLT slot of ext_function, 1 ext_data, 2 pub_data).  A branch word keeps its
 * other bits: 0xaaaaaaaa gives 0xa8000002 with the displacement in bits 2 to 25:
 *    0  PLTREL24     ext_function    = P - T                  the stub is the first entry of the PLT
 *    4  REL24        hid_function    = (T + 0x20) - (T + 4) = 0x1c, bound here, no PLT
 *    8  PLTREL24     hid_function    = (T + 0x20) - (T + 8) = 0x18, bound here: a direct branch
 *   12  REL16_HA     GOT + 6         = ha(G + 6 - (T + 12))
 *   14  REL16_LO     GOT + 10        = lo(G + 10 - (T + 14))
 *   16  GOT16        ext_data        = slot 1 - G = 4
 *   18  GOT16_LO     pub_data        = lo(slot 2 - G) = 8
 *   20  GOT16_HA     pub_data        = ha(8) = 0
 *   22  GOT16_HI     pub_data        = hi(8) = 0
 * The words of .data: at 0 hid_data + 4 (RELATIVE: the word is the address D + 4), at 4 ext_data + 8 (R_PPC_ADDR32
 * against the name: the word is 0 and the addend 8), at 8 abs_a (an absolute value, 0x1234, no relocation), at 12
 * pub_data (a name another module may replace in a shared object: R_PPC_ADDR32 against it, addend 0).
 * The PLT stub is lwz r11,0(r30); mtctr r11; bctr; trap.  The dynamic relocation table holds RELATIVE at D (addend
 * D + 4), ADDR32 at D + 4 (addend 8) and D + 12, GLOB_DAT at slot 1 and slot 2; the PLT's table JMP_SLOT at slot 0.
 */
static void
test_shared(void)
{
	static const unsigned char plt_entry[PLT_SIZE] = {
		0x81, 0x7e, 0x00, 0x00, 0x7d, 0x69, 0x03, 0xa6, 0x4e, 0x80, 0x04, 0x20, 0x7f, 0xe0, 0x00, 0x08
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
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_PLTREL24, test.ext_function, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_REL24, test.hid_function, 0);
	zc_obj_add_reloc(test.object, test.text, 8, ZC_R_PPC_PLTREL24, test.hid_function, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_REL16_HA, test.got, 6);
	zc_obj_add_reloc(test.object, test.text, 14, ZC_R_PPC_REL16_LO, test.got, 10);
	zc_obj_add_reloc(test.object, test.text, 16, ZC_R_PPC_GOT16, test.ext_data, 0);
	zc_obj_add_reloc(test.object, test.text, 18, ZC_R_PPC_GOT16_LO, test.pub_data, 0);
	zc_obj_add_reloc(test.object, test.text, 20, ZC_R_PPC_GOT16_HA, test.pub_data, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC_GOT16_HI, test.pub_data, 0);
	zc_obj_add_reloc(test.object, test.data, 0, ZC_R_PPC_ADDR32, test.hid_data, 4);
	zc_obj_add_reloc(test.object, test.data, 4, ZC_R_PPC_ADDR32, test.ext_data, 8);
	zc_obj_add_reloc(test.object, test.data, 8, ZC_R_PPC_ADDR32, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.data, 12, ZC_R_PPC_ADDR32, test.pub_data, 0);
	out = zc_xmalloc(sizeof(*out));
	link_ok(&test, LK_OUTPUT_SHARED, out);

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
	CHECK_U64(get32(code + 0), BRANCH_FILLER | ((plt.address - text.address) & LOW24));
	CHECK_U64(get32(code + 4), BRANCH_FILLER | 0x1cU);
	CHECK_U64(get32(code + 8), BRANCH_FILLER | 0x18U);
	CHECK_U64(get16(code + 12), ha16(got.address + 6U - (text.address + 12U)));
	CHECK_U64(get16(code + 14), lo16(got.address + 10U - (text.address + 14U)));
	CHECK_U64(get16(code + 16), 4);
	CHECK_U64(get16(code + 18), 8);
	CHECK_U64(get16(code + 20), 0);
	CHECK_U64(get16(code + 22), 0);

	/* The PLT stub loads slot 0, the first word of the table, and jumps. */
	CHECK_MEM(out->bytes + plt.offset, plt_entry, sizeof(plt_entry));

	/* The words of .data. */
	words = out->bytes + data.offset;
	CHECK_U64(get32(words + 0), data.address + 4U);
	CHECK_U64(get32(words + 4), 0);
	CHECK_U64(get32(words + 8), 0x1234);
	CHECK_U64(get32(words + 12), 0);

	/* The slots start as zero: the loader fills them. */
	CHECK_U64(get32(out->bytes + got.offset), 0);
	CHECK_U64(get32(out->bytes + got.offset + 4U), 0);
	CHECK_U64(get32(out->bytes + got.offset + 8U), 0);

	/* The table of the run-time relocations. */
	dyn_count = read_relocations(out, ".rela.dyn", dyn);
	CHECK_U64(dyn_count, 5);
	CHECK_U64(count_type(dyn, dyn_count, R_RELATIVE), 1);
	CHECK_U64(count_type(dyn, dyn_count, R_ADDR32), 2);
	CHECK_U64(count_type(dyn, dyn_count, R_GLOB_DAT), 2);
	CHECK_U64(count_type(dyn, dyn_count, 73), 0);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, data.address);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_U64(found->symbol, 0);
		CHECK_U64(found->addend, data.address + 4U);
	}
	found = find_relocation(dyn, dyn_count, R_ADDR32, data.address + 4U);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext_data");
		CHECK_U64(found->addend, 8);
	}
	found = find_relocation(dyn, dyn_count, R_ADDR32, data.address + 12U);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "pub_data");
		CHECK_U64(found->addend, 0);
	}
	found = find_relocation(dyn, dyn_count, R_GLOB_DAT, slot1);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "ext_data");
	found = find_relocation(dyn, dyn_count, R_GLOB_DAT, slot2);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "pub_data");

	/* The PLT's table: one JMP_SLOT, at slot 0, against ext_function. */
	jump_count = read_relocations(out, ".rela.plt", jump);
	CHECK_U64(jump_count, 1);
	found = find_relocation(jump, jump_count, R_JMP_SLOT, got.address);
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
 * Worked by hand: the words at 0, 4 and 12 and the slot of pub_data are R_PPC_RELATIVE (the word holds the address, the
 * loader adds the base), the absolute word has none, and a call to a function bound here is a direct branch.
 *   0  ADDR32   hid_data + 4  -> word D + 4            RELATIVE
 *   4  ADDR32   pub_data + 0  -> word D + 4            RELATIVE
 *   8  ADDR32   abs_a         -> 0x1234                none
 *  12  ADDR32   hid_data + 8  -> word D + 8            RELATIVE
 * and text 2: GOT16 pub_data = slot 0 - G = 0, whose slot holds D + 4 with a RELATIVE relocation; text 4: PLTREL24
 * hid_function = 0x20 - 4 = 0x1c (a PIE has no PLT for a name it defines); text 8: PLTREL24 pub_data = a function-less
 * object here, skipped; text 8: ADDR16_LO abs_a = 0x1234 (an absolute value needs no relocation in any output).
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
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT16, test.pub_data, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_PLTREL24, test.hid_function, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_ADDR16_LO, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.data, 0, ZC_R_PPC_ADDR32, test.hid_data, 4);
	zc_obj_add_reloc(test.object, test.data, 4, ZC_R_PPC_ADDR32, test.pub_data, 0);
	zc_obj_add_reloc(test.object, test.data, 8, ZC_R_PPC_ADDR32, test.abs_a, 0);
	zc_obj_add_reloc(test.object, test.data, 12, ZC_R_PPC_ADDR32, test.hid_data, 8);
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
	CHECK_U64(get16(out->bytes + text.offset + 2), 0);
	CHECK_U64(get32(out->bytes + text.offset + 4), BRANCH_FILLER | 0x1cU);
	CHECK_U64(get16(out->bytes + text.offset + 10), 0x1234);
	words = out->bytes + data.offset;
	CHECK_U64(get32(words + 0), data.address + 4U);
	CHECK_U64(get32(words + 4), data.address + 4U);
	CHECK_U64(get32(words + 8), 0x1234);
	CHECK_U64(get32(words + 12), data.address + 8U);
	CHECK_U64(get32(out->bytes + got.offset), data.address + 4U);

	/* Four RELATIVE words and the slot, no relocation against a name, and no thread-pointer offset. */
	dyn_count = read_relocations(out, ".rela.dyn", dyn);
	CHECK_U64(dyn_count, 4);
	CHECK_U64(count_type(dyn, dyn_count, R_RELATIVE), 4);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, got.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->addend, data.address + 4U);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, data.address);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->addend, data.address + 4U);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, data.address + 4U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->addend, data.address + 4U);
	found = find_relocation(dyn, dyn_count, R_RELATIVE, data.address + 12U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->addend, data.address + 8U);
	CHECK(find_relocation(dyn, dyn_count, R_RELATIVE, data.address + 8U) == NULL);

	free(out);
	free_object(&test);
}

/*
 * The general-dynamic and local-dynamic models of a shared object: the sequences stay, with the run-time relocations
 * of their slots.
 *
 *    2  GOT_TLSGD16     tv_pub      addi r3, r30, x@got@tlsgd  (the half-word of the instruction at 0)
 *    4  TLSGD marker    tv_pub  and  PLTREL24 __tls_get_addr       bl __tls_get_addr(x@tlsgd)
 *   10  GOT_TLSGD16     tv_hid      the instruction at 8
 *   12  TLSGD marker    tv_hid  and  REL24 __tls_get_addr          the call
 *   18  GOT_TLSGD16_HA  tv_hid      addis r3, r30, x@got@tlsgd@ha  (at 16)
 *   22  GOT_TLSGD16_LO  tv_hid      addi r3, r3, x@got@tlsgd@l     (at 20)
 *   26  GOT_TLSLD16     (no symbol) addi r3, r30, x@got@tlsld  (at 24)
 *   28  TLSLD marker    (no symbol) and  PLTREL24 __tls_get_addr
 *   34  DTPREL16        tb_hid      addi r5, r3, x@dtprel      (at 32)
 *   38  DTPREL16_HA     tb_hid      addis r5, r3, x@dtprel@ha  (at 36)
 *   42  DTPREL16_LO     tb_hid      addi r5, r5, x@dtprel@l    (at 40)
 * Slots (four bytes from G, in the order the relocations are scanned): 0 and 1 the pair of tv_pub (a name another
 * module may replace: DTPMOD32 and DTPREL32 against it), 2 the PLT slot of __tls_get_addr (JMP_SLOT), 3 and 4 the pair
 * of tv_hid (bound here: DTPMOD32 for this module in slot 3, and in slot 4 the constant offset of tv_hid in the block
 * less the bias 0x8000: 4 - 0x8000 = 0xffff8004), 5 and 6 the module's own pair (DTPMOD32 in slot 5, 0 in slot 6).  The
 * fields are the distances of the pairs from G: 0, 12 and 20 (0x14).  tb_hid follows .tdata's 8 bytes, so its offset in
 * the block is 8 and a DTPREL16 field is 8 - 0x8000 = 0x8008 (ha: (0xffff8008 + 0x8000) >> 16 = 0).  The calls are
 * to the one PLT stub P: the branch words keep 0x48000001 and take the displacement P - (T + 4), P - (T + 12) and
 * P - (T + 28).
 */
static void
test_shared_tls(void)
{
	unsigned char text[48];
	struct test_object test;
	struct output *out;
	struct section textsec;
	struct section plt;
	struct section got;
	struct relocation dyn[RELOC_MAX];
	struct relocation jump[RELOC_MAX];
	const struct relocation *found;
	const unsigned char *code;
	unsigned dyn_count;
	unsigned jump_count;
	unsigned position;

	/* The instructions: the branches are bl, the others the filler 0xaa. */
	memset(text, 0xaa, sizeof(text));
	for (position = 4;
	     position <= 28U;
	     position += 8U) {
		text[position] = 0x48;
		text[position + 1] = 0x00;
		text[position + 2] = 0x00;
		text[position + 3] = 0x01;
	}
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSGD16, test.tv_pub, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv_pub, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_PLTREL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_GOT_TLSGD16, test.tv_hid, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_REL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_TLSGD, test.tv_hid, 0);
	zc_obj_add_reloc(test.object, test.text, 18, ZC_R_PPC_GOT_TLSGD16_HA, test.tv_hid, 0);
	zc_obj_add_reloc(test.object, test.text, 22, ZC_R_PPC_GOT_TLSGD16_LO, test.tv_hid, 0);
	zc_obj_add_reloc(test.object, test.text, 26, ZC_R_PPC_GOT_TLSLD16, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 28, ZC_R_PPC_TLSLD, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 28, ZC_R_PPC_PLTREL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 34, ZC_R_PPC_DTPREL16, test.tb_hid, 0);
	zc_obj_add_reloc(test.object, test.text, 38, ZC_R_PPC_DTPREL16_HA, test.tb_hid, 0);
	zc_obj_add_reloc(test.object, test.text, 42, ZC_R_PPC_DTPREL16_LO, test.tb_hid, 0);
	out = zc_xmalloc(sizeof(*out));
	link_ok(&test, LK_OUTPUT_SHARED, out);

	/* The sections. */
	textsec = find_section(out, ".text");
	plt = find_section(out, ".plt");
	got = find_section(out, ".got");
	CHECK(textsec.found && plt.found && got.found);
	CHECK_U64(plt.size, PLT_SIZE);
	CHECK_U64(got.size, 7U * SLOT_SIZE);

	/* The fields of the text: the pairs' distances from the table, the calls to the stub, the offsets in the block. */
	code = out->bytes + textsec.offset;
	CHECK_U64(get16(code + 2), 0);
	CHECK_U64(get16(code + 10), 12);
	CHECK_U64(get16(code + 18), 0);
	CHECK_U64(get16(code + 22), 12);
	CHECK_U64(get16(code + 26), 20);
	CHECK_U64(get32(code + 4), BL | ((plt.address - (textsec.address + 4U)) & LOW24));
	CHECK_U64(get32(code + 12), BL | ((plt.address - (textsec.address + 12U)) & LOW24));
	CHECK_U64(get32(code + 28), BL | ((plt.address - (textsec.address + 28U)) & LOW24));
	CHECK_U64(get16(code + 34), 0x8008);
	CHECK_U64(get16(code + 38), 0);
	CHECK_U64(get16(code + 42), 0x8008);

	/* The slots: the constant offset of tv_hid in slot 4, and nothing else the file fills. */
	CHECK_U64(get32(out->bytes + got.offset + 0U), 0);
	CHECK_U64(get32(out->bytes + got.offset + 4U), 0);
	CHECK_U64(get32(out->bytes + got.offset + 12U), 0);
	CHECK_U64(get32(out->bytes + got.offset + 16U), 0xffff8004UL);
	CHECK_U64(get32(out->bytes + got.offset + 20U), 0);
	CHECK_U64(get32(out->bytes + got.offset + 24U), 0);

	/* The table of the run-time relocations: three module numbers, and the offset of tv_pub against the name. */
	dyn_count = read_relocations(out, ".rela.dyn", dyn);
	CHECK_U64(dyn_count, 4);
	CHECK_U64(count_type(dyn, dyn_count, R_DTPMOD32), 3);
	CHECK_U64(count_type(dyn, dyn_count, R_DTPREL32), 1);
	CHECK_U64(count_type(dyn, dyn_count, 73), 0);
	found = find_relocation(dyn, dyn_count, R_DTPMOD32, got.address + 0U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "tv_pub");
	found = find_relocation(dyn, dyn_count, R_DTPREL32, got.address + 4U);
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "tv_pub");
		CHECK_U64(found->addend, 0);
	}
	found = find_relocation(dyn, dyn_count, R_DTPMOD32, got.address + 12U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->symbol, 0);
	found = find_relocation(dyn, dyn_count, R_DTPMOD32, got.address + 20U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->symbol, 0);
	CHECK(find_relocation(dyn, dyn_count, R_DTPREL32, got.address + 16U) == NULL);

	/* The PLT's table: one JMP_SLOT, at slot 2, against __tls_get_addr. */
	jump_count = read_relocations(out, ".rela.plt", jump);
	CHECK_U64(jump_count, 1);
	found = find_relocation(jump, jump_count, R_JMP_SLOT, got.address + 8U);
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_STR(dynamic_symbol_name(out, found->symbol), "__tls_get_addr");

	free(out);
	free_object(&test);
}

/*
 * The general-dynamic and local-dynamic sequences of a position-independent executable that define their symbol:
 * they are rewritten to local-exec as in a static link, and neither a slot nor a call remains.
 *
 * Worked by hand (a symbol's offset from the thread pointer is its place in the template less 0x7000, and tv_pub is at
 * the start of the template, so -0x7000 = 0xffff9000: ha 0, lo 0x9000; the base the local-dynamic rewrite leaves is
 * 0x1000 above the thread pointer):
 *    0  GOT_TLSGD16 tv_pub at 2   addi r3, r30, x@got@tlsgd -> addis r3, r2, x@tprel@ha     = 0x3c620000 | 0
 *    4  TLSGD       tv_pub        bl __tls_get_addr          -> addi r3, r3, x@tprel@l       = 0x38630000 | 0x9000
 *    8  GOT_TLSLD16 at 10         addi r3, r30, x@got@tlsld  -> addis r3, r2, 0              = 0x3c620000
 *   12  TLSLD                     bl __tls_get_addr          -> addi r3, r3, 0x1000          = 0x38631000
 * The calls' own relocations (PLTREL24 and REL24 at 4 and 12) are not made, so __tls_get_addr needs no definition.
 */
static void
test_pie_tls(void)
{
	unsigned char text[16];
	struct test_object test;
	struct output *out;
	struct section textsec;
	const unsigned char *code;
	char log_text[1024];
	unsigned position;
	int status;

	/* The instructions: addi r3, r30, 0 and bl. */
	for (position = 0;
	     position < sizeof(text);
	     position += 4U) {
		if ((position & 4U) == 0) {
			text[position] = 0x38;
			text[position + 1] = 0x7e;
		} else {
			text[position] = 0x48;
			text[position + 1] = 0x00;
		}
		text[position + 2] = 0x00;
		text[position + 3] = (position & 4U) == 0 ? 0x00 : 0x01;
	}
	make_object(&test, text, sizeof(text));
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSGD16, test.tv_pub, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_TLSGD, test.tv_pub, 0);
	zc_obj_add_reloc(test.object, test.text, 4, ZC_R_PPC_PLTREL24, test.get_addr, 0);
	zc_obj_add_reloc(test.object, test.text, 10, ZC_R_PPC_GOT_TLSLD16, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_TLSLD, 0, 0);
	zc_obj_add_reloc(test.object, test.text, 12, ZC_R_PPC_REL24, test.get_addr, 0);
	out = zc_xmalloc(sizeof(*out));
	status = link_object(&test, LK_OUTPUT_PIE, out, log_text, sizeof(log_text));
	CHECK_I64(status, 0);
	CHECK_STR(log_text, "");
	CHECK(out->length > 0x200U);

	/* The rewritten words, and no slot or stub for a call that is gone. */
	textsec = find_section(out, ".text");
	CHECK(textsec.found);
	code = out->bytes + textsec.offset;
	CHECK_U64(get32(code + 0), 0x3c620000UL);
	CHECK_U64(get32(code + 4), 0x38639000UL);
	CHECK_U64(get32(code + 8), 0x3c620000UL);
	CHECK_U64(get32(code + 12), 0x38631000UL);
	CHECK(!find_section(out, ".plt").found);

	free(out);
	free_object(&test);
}

/*
 * What a position-independent output cannot hold is refused with the reason: a call with the .got2 addend, a
 * place-relative reference to a name found at run time, the halves of an address, a word that would need a text
 * relocation, an initial-exec access, a local-exec offset, and a thread-local relocation with an addend.
 */
static void
test_refused(void)
{
	struct test_object test;

	/* The large model of -fPIC: PLTREL24 with the addend 0x8000, which r30 would have to account for. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_PLTREL24, test.ext_function, 0x8000);
	link_refused(&test, LK_OUTPUT_SHARED, "the .got2 model");
	free_object(&test);

	/* The same addend on a call to a name bound here: the output has no .got2 for it either. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_PLTREL24, test.hid_function, 0x8000);
	link_refused(&test, LK_OUTPUT_PIE, "the .got2 model");
	free_object(&test);

	/* A branch that did not say the table's pointer is in r30 cannot go through the table. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_REL24, test.ext_function, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "run-time symbol `ext_function'");
	free_object(&test);

	/* A place-relative word against a name another module may replace. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 0, ZC_R_PPC_REL32, test.pub_data, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "run-time symbol `pub_data'");
	free_object(&test);

	/* The halves of an address cannot be given to the loader. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_ADDR16_HA, test.hid_data, 0);
	link_refused(&test, LK_OUTPUT_PIE, "absolute 16-bit relocation");
	free_object(&test);

	/* A read-only word that the loader would have to patch. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.rodata, 0, ZC_R_PPC_ADDR32, test.ext_data, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "text relocation");
	free_object(&test);

	/* The initial-exec model needs R_PPC_TPREL32, which the loader does not process. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TPREL16, test.tv_pub, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "R_PPC_TPREL32");
	free_object(&test);

	/* A local-exec offset in a shared object: the block's place is not known. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_TPREL16, test.tv_hid, 0);
	link_refused(&test, LK_OUTPUT_SHARED, "not defined in this output");
	free_object(&test);

	/* A thread-local relocation with an addend that the slots cannot carry. */
	make_object(&test, NULL, 0);
	zc_obj_add_reloc(test.object, test.text, 2, ZC_R_PPC_GOT_TLSGD16, test.tv_pub, 4);
	link_refused(&test, LK_OUTPUT_SHARED, "with an addend");
	free_object(&test);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_call_stub();
	test_shared();
	test_pie_local();
	test_shared_tls();
	test_pie_tls();
	test_refused();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_p32_dyn");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
