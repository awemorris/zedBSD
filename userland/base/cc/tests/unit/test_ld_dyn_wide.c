/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker core's dynamic output for the 32-bit and big-endian targets.
 *
 * The test target of lk_fake32.c supplies the relocation part; each case copies it and names the real
 * target whose output form the link must follow: i386 (Elf32, little endian, REL), ppc32 (Elf32, big
 * endian, RELA) and ppc64 (Elf64, big endian, RELA).  One object is linked into a shared object and the
 * file is checked against the generic ABI: the sizes of the entries (Elf32_Sym 16, Elf32_Rel 8,
 * Elf32_Rela 12, Elf32_Dyn 8; Elf64: 24, 24, 16), the byte order of every field and of the words of
 * the hash table, the dynamic tags (DT_REL, DT_RELSZ, DT_RELENT, DT_JMPREL, DT_PLTRELSZ, DT_PLTREL
 * for REL; the RELA tags otherwise), and, for a REL target, the addend that lives in the word the
 * relocation patches.  The expected values are worked out by hand from [GABI] "Dynamic Linking"
 * (Dynamic Section, Hash Table, Symbol Table, Relocation Entries) with the layout rule of the
 * linker (read-only sections first, then the writable ones, each at its alignment); the working is
 * in the comments above each table.  Every file is also read by the independent elfdump tool.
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
#include "tests/unit/lk_fake32.h"

/* The most bytes of an output file or a diagnostic these tests keep. */
#define FILE_MAX 0x8000U
#define TEXT_MAX 8192U

/* Section indexes of the test object. */
#define S_TEXT 1U
#define S_DATA 2U

/* The name a test output file gets: a directory the host allows, the process and the case. */
static void
object_path(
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
	sprintf(path, "%s/zcc-lddynw-%lu-%s", directory, (unsigned long)getpid(), tag);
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

	/* From the start to the end, then back at the end for more. */
	fflush(log);
	rewind(log);
	length = fread(text, 1, size - 1U, log);
	text[length] = '\0';
	fseek(log, 0, SEEK_END);
}

/* Runs elfdump with the option on a file and reads what it prints into text; returns its exit status or -1. */
static int
run_elfdump(
	const char *option,
	const char *path,
	char *text,
	size_t size)
{
	const char *binary;
	char command[768];
	FILE *pipe_file;
	size_t length;
	int status;

	/* The directory of the host programs comes from the test runner. */
	text[0] = '\0';
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return -1;
	CHECK(strlen(binary) + strlen(path) + 64U < sizeof(command));
	sprintf(command, "'%s/elfdump' %s '%s' 2>&1", binary, option, path);
	pipe_file = popen(command, "r");
	CHECK(pipe_file != NULL);
	if (pipe_file == NULL)
		return -1;
	length = fread(text, 1, size - 1U, pipe_file);
	text[length] = '\0';
	status = pclose(pipe_file);
	if (status == -1)
		return -1;
	return (status >> 8) & 0xff;
}

/* Adds a section of size bytes, all fill, to the object. */
static uint32_t
add_section(
	struct zc_obj *object,
	const char *name,
	uint64_t flags,
	uint64_t align,
	uint64_t size,
	int fill)
{
	struct zc_obj_section *section;
	uint32_t index;
	uint64_t position;

	/* The section and its bytes. */
	index = zc_obj_add_section(object, name, ZC_SHT_PROGBITS, flags, align, 0);
	section = zc_obj_section_at(object, index);
	section->size = size;
	for (position = 0; position < size; position++)
		zc_buf_putc(&section->data, fill);
	return index;
}

/*
 * Makes the test object for target; w is the target's pointer size, 4 or 8.  .text is 32 bytes of 0xaa
 * and .data is 4 * w bytes of 0xcc; the symbols are fn (text 0), ext (undefined function), datum
 * (data 2 * w, global) and hidden (data w, hidden visibility); the relocations are
 *   .text +0      PLT      ext           a call through the PLT
 *   .text +8      GOT      datum         the address of datum's GOT slot (a name found at run time)
 *   .text +8+w    GOT      hidden        the address of hidden's GOT slot (a definition here)
 *   .text +24+w   PCREL32  hidden + 4    a plain place-relative word (at 28 when w is 4)
 *   .data +0      ABS      ext + 0x10    a word the loader writes from a name
 *   .data +w      ABS      hidden + 8    a word the loader adds the load address to
 *   .data +3 * w  ABS      datum         a word the loader writes from a name, addend 0
 */
static struct zc_obj *
make_object(
	const struct zc_target *target)
{
	struct zc_obj *object;
	struct zc_obj_symbol *symbol;
	unsigned w;
	uint32_t text_index;
	uint32_t data_index;
	uint32_t fn;
	uint32_t ext;
	uint32_t datum;
	uint32_t hidden;

	/* The sections, in the order the S_ names say. */
	w = target->size[ZC_CT_POINTER];
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, target);
	text_index = add_section(object, ".text", ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 32 + 2U * (w - 4U), 0xaa);
	data_index = add_section(object, ".data", ZC_SHF_ALLOC | ZC_SHF_WRITE, w, 4U * w, 0xcc);
	CHECK_U64(text_index, S_TEXT);
	CHECK_U64(data_index, S_DATA);

	/* The symbols, in the order the table of the output lists them. */
	fn = zc_obj_add_symbol(object, "fn", ZC_STB_GLOBAL, ZC_STT_FUNC, text_index, 0, 32);
	ext = zc_obj_add_symbol(object, "ext", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
	datum = zc_obj_add_symbol(object, "datum", ZC_STB_GLOBAL, ZC_STT_OBJECT, data_index, 2U * w, 4);
	hidden = zc_obj_add_symbol(object, "hidden", ZC_STB_GLOBAL, ZC_STT_OBJECT, data_index, w, 4);
	symbol = zc_obj_symbol_at(object, hidden);
	symbol->visibility = ZC_STV_HIDDEN;
	symbol->other = ZC_STV_HIDDEN;
	(void)fn;

	/* The relocations. */
	zc_obj_add_reloc(object, text_index, 0, LK_FAKE32_R_PLT, ext, 0);
	zc_obj_add_reloc(object, text_index, 8, LK_FAKE32_R_GOT, datum, 0);
	zc_obj_add_reloc(object, text_index, 8U + w, LK_FAKE32_R_GOT, hidden, 0);
	zc_obj_add_reloc(object, text_index, 24U + w, LK_FAKE32_R_PCREL32, hidden, 4);
	zc_obj_add_reloc(object, data_index, 0, LK_FAKE32_R_ABS, ext, 0x10);
	zc_obj_add_reloc(object, data_index, w, LK_FAKE32_R_ABS, hidden, 8);
	zc_obj_add_reloc(object, data_index, 3U * w, LK_FAKE32_R_ABS, datum, 0);
	return object;
}

/* Frees an object made by make_object. */
static void
free_object(
	struct zc_obj *object)
{
	zc_obj_free(object);
	free(object);
}

/* Links the object for target into a shared object with the test target's relocation part. Returns lk_link's status. */
static int
link_shared(
	const struct zc_target *target,
	struct zc_obj *object,
	enum lk_output_kind kind,
	const char *output,
	struct zc_diag *diag)
{
	struct lk_target_ops ops;
	struct lk_options options;
	struct lk_input input;

	/* The fake relocation part, for the real target. */
	ops = lk_fake32_ops;
	ops.target = target;
	lk_options_init(&options, target);
	options.kind = kind;
	options.output = output;
	options.soname = "libw.so";
	options.ops = &ops;

	/* The one input, lent in memory. */
	memset(&input, 0, sizeof(input));
	input.object = object;
	input.name = "in-memory.o";
	return lk_link(&options, &input, 1, diag);
}

/* The generic ABI's dynamic tags the tests expect. */
#define T_NULL		0
#define T_PLTRELSZ	2
#define T_HASH		4
#define T_STRTAB	5
#define T_SYMTAB	6
#define T_RELA		7
#define T_RELASZ	8
#define T_RELAENT	9
#define T_STRSZ		10
#define T_SYMENT	11
#define T_SONAME	14
#define T_REL		17
#define T_RELSZ		18
#define T_RELENT	19
#define T_PLTREL	20
#define T_JMPREL	23
#define T_FLAGS		30

/* The relocation numbers of lk_fake32_ops (the Intel386's). */
#define N_RELATIVE	8U
#define N_GLOB_DAT	6U
#define N_JUMP_SLOT	7U
#define N_ABS		1U
#define N_TPOFF		14U

/* The symbols of the test object in .dynsym: 1 fn, 2 ext, 3 datum. */
#define SYM_EXT		2U
#define SYM_DATUM	3U

/*
 * The form of one target's output: the sizes the generic ABI gives the entries of that class.
 */
struct form {
	const char *name;
	const struct zc_target *target;
	unsigned w;		/* a pointer: 4 or 8 */
	int big;		/* byte order */
	int rel;		/* the dynamic relocations have no addend field */
	unsigned sym;		/* Elf32_Sym 16, Elf64_Sym 24 */
	unsigned reloc;		/* Elf32_Rel 8, Elf32_Rela 12, Elf64_Rela 24 */
	unsigned dyn;		/* Elf32_Dyn 8, Elf64_Dyn 16 */
	unsigned align;		/* the tables' alignment: a word of the class */
	unsigned headers;	/* the Elf header and six program headers: 52 + 6 * 32, 64 + 6 * 56 */
	const char *header_line;	/* the line elfdump prints for the Elf header */
};

static const struct form forms[3] = {
	{ "i386", &zc_target_i386, 4, 0, 1, 16, 8, 8, 4, 244, "header class=32 data=lsb version=1 type=DYN machine=3 " },
	{ "ppc32", &zc_target_ppc32, 4, 1, 0, 16, 12, 8, 4, 244, "header class=32 data=msb version=1 type=DYN machine=20 " },
	{ "ppc64", &zc_target_ppc64, 8, 1, 0, 24, 24, 16, 8, 400, "header class=64 data=msb version=1 type=DYN machine=21 " }
};

/* Writes value in size bytes in the byte order: the tests' own writer, independent of the linker's. */
static void
put(
	unsigned char *bytes,
	uint64_t value,
	unsigned size,
	int big)
{
	unsigned index;

	/* One byte after the other, the low byte first or last. */
	for (index = 0; index < size; index++) {
		if (big != 0)
			bytes[size - 1U - index] = (unsigned char)(value >> (8U * index));
		else
			bytes[index] = (unsigned char)(value >> (8U * index));
	}
}

/* Rounds value up to a multiple of align. */
static uint64_t
round_up(
	uint64_t value,
	unsigned align)
{
	/* The next multiple. */
	return (value + align - 1U) / align * align;
}

/* One dynamic symbol of the expected table: name offset, value, size, info byte, section index. */
static void
expect_symbol(
	const struct form *form,
	unsigned char *entry,
	uint32_t name,
	uint64_t value,
	uint64_t size,
	unsigned info,
	unsigned section)
{
	/* The Elf32_Sym order is name, value, size, info, other, shndx; the Elf64_Sym order is name, info, other, shndx, value, size. */
	memset(entry, 0, form->sym);
	put(entry, name, 4, form->big);
	if (form->w == 4) {
		put(entry + 4, value, 4, form->big);
		put(entry + 8, size, 4, form->big);
		entry[12] = (unsigned char)info;
		put(entry + 14, section, 2, form->big);
	} else {
		entry[4] = (unsigned char)info;
		put(entry + 6, section, 2, form->big);
		put(entry + 8, value, 8, form->big);
		put(entry + 16, size, 8, form->big);
	}
}

/* One relocation entry: offset, then symbol and type in one word, then the addend when the entry has one. */
static void
expect_reloc(
	const struct form *form,
	unsigned char *entry,
	uint64_t offset,
	uint32_t symbol,
	uint32_t type,
	int64_t addend)
{
	/* Elf32: r_info = symbol << 8 | type; Elf64: symbol << 32 | type. */
	put(entry, offset, form->w, form->big);
	if (form->w == 4)
		put(entry + 4, ((uint64_t)symbol << 8) | type, 4, form->big);
	else
		put(entry + 8, ((uint64_t)symbol << 32) | type, 8, form->big);
	if (form->rel == 0)
		put(entry + 2U * form->w, (uint64_t)addend, form->w, form->big);
}

/* One dynamic entry: a tag and a value of a pointer's size each. */
static void
expect_dyn(
	const struct form *form,
	unsigned char *entry,
	int64_t tag,
	uint64_t value)
{
	/* Two words. */
	put(entry, (uint64_t)tag, form->w, form->big);
	put(entry + form->w, value, form->w, form->big);
}

/* Checks that the file holds the expected bytes at an offset (the file's offsets and the addresses are the same in these outputs). */
static void
check_bytes_at(
	const unsigned char *file,
	size_t length,
	uint64_t offset,
	const unsigned char *expected,
	size_t size)
{
	/* The range must be inside the file. */
	CHECK(offset + size <= length);
	if (offset + size > length)
		return;
	CHECK_MEM(file + offset, expected, size);
}

/* Checks that a "reloc" line of a table has the offset, the number and the symbol, and the addend when the table has one. */
static void
check_reloc_line(
	const char *dump,
	const char *table,
	uint64_t offset,
	uint32_t number,
	const char *symbol,
	int has_addend,
	long addend)
{
	char prefix[96];
	char tail[96];
	const char *line;
	const char *end;
	char text[256];
	size_t length;

	/* The line starts with the table's name and the offset; the type's name depends on the machine, so only its number is checked. */
	sprintf(prefix, "reloc %s offset=0x%lx type=", table, (unsigned long)offset);
	line = strstr(dump, prefix);
	CHECK(line != NULL);
	if (line == NULL) {
		printf("missing reloc line: %s\n", prefix);
		return;
	}
	end = strchr(line, '\n');
	length = (size_t)(end - line);
	CHECK(length < sizeof(text));
	memcpy(text, line, length);
	text[length] = '\0';
	if (has_addend != 0)
		sprintf(tail, "(%lu) symbol=\"%s\" addend=%ld", (unsigned long)number, symbol, addend);
	else
		sprintf(tail, "(%lu) symbol=\"%s\"", (unsigned long)number, symbol);
	CHECK(strstr(text, tail) != NULL);
	if (strstr(text, tail) == NULL)
		printf("line: %s\nwanted: %s\n", text, tail);
	if (has_addend == 0)
		CHECK(strstr(text, " addend=") == NULL);
}

/* Checks that the dump has the line. */
static void
check_line(
	const char *dump,
	const char *line)
{
	/* One check for each line, so that a failure names it. */
	CHECK(strstr(dump, line) != NULL);
	if (strstr(dump, line) == NULL)
		printf("missing line: %s\n", line);
}

/*
 * Links the test object as a shared object for one form and checks every table.
 *
 * The layout worked out by hand: the read-only part starts with the Elf header and the six program
 * headers (H bytes), then .dynsym (4 entries: the null symbol, fn, ext, datum; hidden is not exported),
 * .dynstr (the empty name 1 byte, "libw.so" 8, "fn" 3, "ext" 4, "datum" 6: 22 bytes), .hash (2 + 3 buckets
 * + 4 chains words of 4 bytes: 36 bytes; 3 buckets because the smallest count not under half of the 4
 * symbols is 3) at the table alignment, .rel.dyn or .rela.dyn (5 entries), and the relocation table of
 * the PLT (1 entry).  The executable part starts on the next page: .plt (one 8-byte entry) at 0x1000 and
 * .text, 16-aligned, at 0x1010.  The writable part starts on the next page, 0x2000: .dynamic (14 entries:
 * SONAME, HASH, STRTAB, SYMTAB, STRSZ, SYMENT, the three relocation tags, the three PLT tags, FLAGS,
 * NULL), then .got (three slots), and .data on the page after the protected part, 0x3000.
 */
static void
run_form(
	const struct form *form)
{
	struct zc_obj *object;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	char text[TEXT_MAX];
	char dump[TEXT_MAX * 4];
	char line[320];
	unsigned char bytes[FILE_MAX];
	unsigned char expected[1024];
	unsigned char *entry;
	uint64_t dynsym, dynstr, hash, reldyn, relplt, plt, code, dynamic, got, data;
	uint64_t slot_plt, slot_datum, slot_hidden, hidden, datum;
	size_t length;
	unsigned w, index;
	int status;
	const char *rel_name;
	const char *plt_name;
	const char *rel_type;

	/* The link, with the diagnostics captured. */
	w = form->w;
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	object_path(output, sizeof(output), form->name);
	object = make_object(form->target);
	status = link_shared(form->target, object, LK_OUTPUT_SHARED, output, &diag);
	CHECK_I64(status, 0);
	diag_text(log, text, sizeof(text));
	CHECK_STR(text, "");
	free_object(object);
	length = read_file(output, bytes);

	/* The addresses of the sections (the working is above). */
	dynsym = form->headers;
	dynstr = dynsym + 4U * form->sym;
	hash = round_up(dynstr + 22U, form->align);
	reldyn = round_up(hash + 36U, form->align);
	relplt = reldyn + 5U * form->reloc;
	plt = 0x1000U;
	code = 0x1010U;
	dynamic = 0x2000U;
	got = dynamic + 14U * form->dyn;
	data = 0x3000U;
	slot_plt = got;
	slot_datum = got + w;
	slot_hidden = got + 2U * w;
	hidden = data + w;
	datum = data + 2U * w;
	CHECK(length > data + 4U * w);
	if (length <= data + 4U * w) {
		remove(output);
		fclose(log);
		return;
	}

	/* .dynsym: the null entry, then fn (global function in .text, section header 7), ext (undefined), datum (global object in .data, section header 10); the names are at offsets 9, 12 and 16 of .dynstr. */
	memset(expected, 0, sizeof(expected));
	expect_symbol(form, expected + form->sym, 9, code, 32, 0x12, 7);
	expect_symbol(form, expected + 2U * form->sym, 12, 0, 0, 0x12, 0);
	expect_symbol(form, expected + 3U * form->sym, 16, datum, 4, 0x11, 10);
	check_bytes_at(bytes, length, dynsym, expected, 4U * form->sym);

	/* .dynstr. */
	memcpy(expected, "\0libw.so\0fn\0ext\0datum\0", 22);
	check_bytes_at(bytes, length, dynstr, expected, 22);

	/*
	 * .hash: the ELF hash of "fn" is 0x6ce (0x66 << 4 plus 0x6e), 1742, which is 2 modulo 3; of "ext" 0x6cf4, 27892, 1 modulo 3;
	 * of "datum" 0x6a8bbd, 6982589, 2 modulo 3.  So bucket 1 holds ext (2), bucket 2 holds fn (1) and the chain of fn leads to datum (3).
	 */
	memset(expected, 0, 36);
	put(expected, 3, 4, form->big);
	put(expected + 4, 4, 4, form->big);
	put(expected + 8 + 4, 2, 4, form->big);
	put(expected + 8 + 8, 1, 4, form->big);
	put(expected + 20 + 4, 3, 4, form->big);
	check_bytes_at(bytes, length, hash, expected, 36);

	/*
	 * The relocations of the data words and the GOT slots, the RELATIVE ones first and each class by address: the slot of hidden (RELATIVE,
	 * its value is the address of hidden), the word at .data + w (RELATIVE, the address of hidden + 8), the slot of datum (GLOB_DAT),
	 * the word at .data + 0 (the address of ext, addend 0x10) and the word at .data + 3w (the address of datum).
	 */
	memset(expected, 0, sizeof(expected));
	expect_reloc(form, expected + 0U * form->reloc, slot_hidden, 0, N_RELATIVE, (int64_t)hidden);
	expect_reloc(form, expected + 1U * form->reloc, data + w, 0, N_RELATIVE, (int64_t)hidden + 8);
	expect_reloc(form, expected + 2U * form->reloc, slot_datum, SYM_DATUM, N_GLOB_DAT, 0);
	expect_reloc(form, expected + 3U * form->reloc, data, SYM_EXT, N_ABS, 0x10);
	expect_reloc(form, expected + 4U * form->reloc, data + 3U * w, SYM_DATUM, N_ABS, 0);
	check_bytes_at(bytes, length, reldyn, expected, 5U * form->reloc);

	/* The relocation of the PLT's slot: JUMP_SLOT at the first GOT slot, for ext, no addend. */
	memset(expected, 0, sizeof(expected));
	expect_reloc(form, expected, slot_plt, SYM_EXT, N_JUMP_SLOT, 0);
	check_bytes_at(bytes, length, relplt, expected, form->reloc);

	/* .dynamic. */
	entry = expected;
	memset(expected, 0, sizeof(expected));
	expect_dyn(form, entry, T_SONAME, 1);
	entry += form->dyn;
	expect_dyn(form, entry, T_HASH, hash);
	entry += form->dyn;
	expect_dyn(form, entry, T_STRTAB, dynstr);
	entry += form->dyn;
	expect_dyn(form, entry, T_SYMTAB, dynsym);
	entry += form->dyn;
	expect_dyn(form, entry, T_STRSZ, 22);
	entry += form->dyn;
	expect_dyn(form, entry, T_SYMENT, form->sym);
	entry += form->dyn;
	expect_dyn(form, entry, (form->rel != 0) ? T_REL : T_RELA, reldyn);
	entry += form->dyn;
	expect_dyn(form, entry, (form->rel != 0) ? T_RELSZ : T_RELASZ, 5U * form->reloc);
	entry += form->dyn;
	expect_dyn(form, entry, (form->rel != 0) ? T_RELENT : T_RELAENT, form->reloc);
	entry += form->dyn;
	expect_dyn(form, entry, T_JMPREL, relplt);
	entry += form->dyn;
	expect_dyn(form, entry, T_PLTRELSZ, form->reloc);
	entry += form->dyn;
	expect_dyn(form, entry, T_PLTREL, (form->rel != 0) ? T_REL : T_RELA);
	entry += form->dyn;
	expect_dyn(form, entry, T_FLAGS, 8);
	entry += form->dyn;
	expect_dyn(form, entry, T_NULL, 0);
	check_bytes_at(bytes, length, dynamic, expected, 14U * form->dyn);

	/* The PLT entry of the test target: the address of the GOT slot, then its own address, 4-byte big-endian words. */
	memset(expected, 0, 8);
	put(expected, slot_plt, 4, 1);
	put(expected + 4, plt, 4, 1);
	check_bytes_at(bytes, length, plt, expected, 8);

	/*
	 * .text: the call at 0 is S + A - P with S the PLT entry, 0x1000 - 0x1010 = -16; the GOT words at 8 and 8 + w are the addresses of the slots
	 * of datum and hidden; the place-relative word at 24 + w is hidden + 4 - (0x1010 + 24 + w) = 0x1fdc; the rest is the fill 0xaa.
	 */
	memset(expected, 0xaa, sizeof(expected));
	put(expected, (uint64_t)(int64_t)-16, 4, form->big);
	put(expected + 8, slot_datum, w, form->big);
	put(expected + 8 + w, slot_hidden, w, form->big);
	put(expected + 24 + w, 0x1fdc, 4, form->big);
	check_bytes_at(bytes, length, code, expected, 32U + 2U * (w - 4U));

	/*
	 * .got: the PLT's slot is 0 and so is datum's (the loader writes them); hidden's slot holds the address of hidden, which the loader also
	 * adds the load address to (a REL entry has no addend, so the slot is where the addend lives).
	 */
	memset(expected, 0, sizeof(expected));
	put(expected + 2U * w, hidden, w, form->big);
	check_bytes_at(bytes, length, got, expected, 3U * w);

	/*
	 * .data: the word at 0 holds the addend 0x10 in a REL output (it is where the addend lives) and 0 otherwise; the word at w is the address of
	 * hidden + 8 in both; the space of datum (4 bytes, then padding to w) is fill 0xcc; the word at 3w is 0.
	 */
	memset(expected, 0xcc, sizeof(expected));
	put(expected, (form->rel != 0) ? 0x10U : 0U, w, form->big);
	put(expected + w, hidden + 8U, w, form->big);
	memset(expected + 3U * w, 0, w);
	check_bytes_at(bytes, length, data, expected, 4U * w);

	/* The independent reader's view: the header, the sections with their links, the symbols, the relocations and the tags. */
	status = run_elfdump("", output, dump, sizeof(dump));
	CHECK_I64(status, 0);
	check_line(dump, form->header_line);
	rel_name = (form->rel != 0) ? ".rel.dyn" : ".rela.dyn";
	plt_name = (form->rel != 0) ? ".rel.plt" : ".rela.plt";
	rel_type = (form->rel != 0) ? "REL" : "RELA";
	sprintf(line, " .dynsym type=DYNSYM flags=A addr=0x%lx size=0x%lx align=%u link=2 info=1 entsize=%u", (unsigned long)dynsym, (unsigned long)(4U * form->sym), form->align, form->sym);
	check_line(dump, line);
	sprintf(line, " .hash type=HASH flags=A addr=0x%lx size=0x24 align=%u link=1 info=0 entsize=4", (unsigned long)hash, form->align);
	check_line(dump, line);
	sprintf(line, " %s type=%s flags=A addr=0x%lx size=0x%lx align=%u link=1 info=0 entsize=%u", rel_name, rel_type, (unsigned long)reldyn, (unsigned long)(5U * form->reloc), form->align, form->reloc);
	check_line(dump, line);
	sprintf(line, " %s type=%s flags=AI addr=0x%lx size=0x%lx align=%u link=1 info=9 entsize=%u", plt_name, rel_type, (unsigned long)relplt, (unsigned long)form->reloc, form->align, form->reloc);
	check_line(dump, line);
	sprintf(line, " .dynamic type=DYNAMIC flags=WA addr=0x%lx size=0x%lx align=%u link=2 info=0 entsize=%u", (unsigned long)dynamic, (unsigned long)(14U * form->dyn), form->align, form->dyn);
	check_line(dump, line);
	sprintf(line, " .got type=PROGBITS flags=WA addr=0x%lx size=0x%lx align=%u link=0 info=0 entsize=0", (unsigned long)got, (unsigned long)(3U * w), w);
	check_line(dump, line);
	sprintf(line, "dynsym 1 \"fn\" value=0x%lx size=32 bind=GLOBAL type=FUNC vis=DEFAULT shndx=7", (unsigned long)code);
	check_line(dump, line);
	check_line(dump, "dynsym 2 \"ext\" value=0x0 size=0 bind=GLOBAL type=FUNC vis=DEFAULT shndx=UNDEF");
	sprintf(line, "dynsym 3 \"datum\" value=0x%lx size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=10", (unsigned long)datum);
	check_line(dump, line);
	check_reloc_line(dump, rel_name, slot_hidden, N_RELATIVE, "", (form->rel == 0), (long)hidden);
	check_reloc_line(dump, rel_name, data + w, N_RELATIVE, "", (form->rel == 0), (long)(hidden + 8U));
	check_reloc_line(dump, rel_name, slot_datum, N_GLOB_DAT, "datum", (form->rel == 0), 0);
	check_reloc_line(dump, rel_name, data, N_ABS, "ext", (form->rel == 0), 0x10);
	check_reloc_line(dump, rel_name, data + 3U * w, N_ABS, "datum", (form->rel == 0), 0);
	check_reloc_line(dump, plt_name, slot_plt, N_JUMP_SLOT, "ext", (form->rel == 0), 0);
	check_line(dump, "dynamic SONAME \"libw.so\"");
	sprintf(line, "dynamic %s 0x%lx", (form->rel != 0) ? "REL" : "RELA", (unsigned long)reldyn);
	check_line(dump, line);
	sprintf(line, "dynamic %s 0x%lx", (form->rel != 0) ? "RELSZ" : "RELASZ", (unsigned long)(5U * form->reloc));
	check_line(dump, line);
	sprintf(line, "dynamic %s 0x%x", (form->rel != 0) ? "RELENT" : "RELAENT", form->reloc);
	check_line(dump, line);
	sprintf(line, "dynamic JMPREL 0x%lx", (unsigned long)relplt);
	check_line(dump, line);
	sprintf(line, "dynamic PLTREL 0x%x", (form->rel != 0) ? T_REL : T_RELA);
	check_line(dump, line);
	check_line(dump, "hash nbucket=3 nchain=4");
	sprintf(line, "segment DYNAMIC offset=0x%lx vaddr=0x%lx paddr=0x%lx filesz=0x%lx memsz=0x%lx flags=RW align=0x%x", (unsigned long)dynamic, (unsigned long)dynamic, (unsigned long)dynamic, (unsigned long)(14U * form->dyn), (unsigned long)(14U * form->dyn), form->align);
	check_line(dump, line);
	(void)index;
	remove(output);
	fclose(log);
}

/*
 * Makes an object with a thread-local variable: .text (16 bytes of 0xaa), .tdata (8 bytes of 0xdd), the global fn
 * (text 0) and the hidden thread-local tvar (tdata 4), and the relocation of the initial-exec slot of tvar at .text + 0.
 */
static struct zc_obj *
make_tls_object(
	const struct zc_target *target)
{
	struct zc_obj *object;
	struct zc_obj_symbol *symbol;
	uint32_t text_index;
	uint32_t tdata_index;
	uint32_t tvar;

	/* The sections and the symbols. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, target);
	text_index = add_section(object, ".text", ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 16, 0xaa);
	tdata_index = add_section(object, ".tdata", ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 8, 0xdd);
	zc_obj_add_symbol(object, "fn", ZC_STB_GLOBAL, ZC_STT_FUNC, text_index, 0, 16);
	tvar = zc_obj_add_symbol(object, "tvar", ZC_STB_GLOBAL, ZC_STT_TLS, tdata_index, 4, 4);
	symbol = zc_obj_symbol_at(object, tvar);
	symbol->visibility = ZC_STV_HIDDEN;
	symbol->other = ZC_STV_HIDDEN;
	zc_obj_add_reloc(object, text_index, 0, LK_FAKE32_R_TLS_IE, tvar, 0);
	return object;
}

/*
 * A shared object whose code reads the thread-pointer offset of its own variable through a GOT slot: the loader must
 * place the block at load time (DF_STATIC_TLS), and the slot gets a TPOFF relocation whose addend, the offset of
 * tvar in the block (4), is the slot's content in a REL output and the entry's addend in a RELA one.
 *
 * The layout by hand: the Elf header and seven program headers (the thread-local segment is the seventh) take
 * 52 + 7 * 32 = 276 bytes; .dynsym (fn and the null symbol, 32 bytes) is at 276, .dynstr (1 + 8 + 3 = 12 bytes) at 308, .hash
 * (one bucket: 2 + 1 + 2 words, 20 bytes) at 320, the one relocation at 340; the writable part at 0x2000 is .tdata
 * (8 bytes), .dynamic (11 entries: SONAME, HASH, STRTAB, SYMTAB, STRSZ, SYMENT, the three relocation tags, FLAGS,
 * NULL) at 0x2008, .got (one slot) after it.
 */
static void
run_tls(
	const struct form *form)
{
	struct zc_obj *object;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	char text[TEXT_MAX];
	char dump[TEXT_MAX * 4];
	char line[320];
	unsigned char bytes[FILE_MAX];
	unsigned char expected[64];
	struct lk_target_ops ops;
	struct lk_options options;
	struct lk_input input;
	uint64_t reldyn, dynamic, got;
	size_t length;
	int status;
	const char *rel_name;

	/* The link, with the diagnostics captured. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	sprintf(line, "%s-tls", form->name);
	object_path(output, sizeof(output), line);
	object = make_tls_object(form->target);
	ops = lk_fake32_ops;
	ops.target = form->target;
	lk_options_init(&options, form->target);
	options.kind = LK_OUTPUT_SHARED;
	options.output = output;
	options.soname = "libw.so";
	options.ops = &ops;
	memset(&input, 0, sizeof(input));
	input.object = object;
	input.name = "in-memory.o";
	status = lk_link(&options, &input, 1, &diag);
	CHECK_I64(status, 0);
	diag_text(log, text, sizeof(text));
	CHECK_STR(text, "");
	free_object(object);
	length = read_file(output, bytes);
	reldyn = 340;
	dynamic = 0x2008U;
	got = dynamic + 11U * form->dyn;
	CHECK(length > got + 4U);
	if (length <= got + 4U) {
		remove(output);
		fclose(log);
		return;
	}

	/* The relocation: the slot (the first and only one), type TPOFF, no symbol (the variable binds here), the addend 4 when the entry has one. */
	memset(expected, 0, sizeof(expected));
	expect_reloc(form, expected, got, 0, N_TPOFF, 4);
	check_bytes_at(bytes, length, reldyn, expected, form->reloc);

	/* The slot holds 4 where the entry has no addend and 0 otherwise. */
	memset(expected, 0, sizeof(expected));
	put(expected, (form->rel != 0) ? 4U : 0U, 4, form->big);
	check_bytes_at(bytes, length, got, expected, 4);

	/* The code's word is the address of the slot. */
	memset(expected, 0, sizeof(expected));
	put(expected, got, 4, form->big);
	check_bytes_at(bytes, length, 0x1000U, expected, 4);

	/* The tags: the flags word has DF_BIND_NOW (8) and DF_STATIC_TLS (0x10), and the PLT tags are absent. */
	status = run_elfdump("", output, dump, sizeof(dump));
	CHECK_I64(status, 0);
	check_line(dump, "dynamic FLAGS 0x18");
	CHECK(strstr(dump, "dynamic JMPREL") == NULL);
	rel_name = (form->rel != 0) ? ".rel.dyn" : ".rela.dyn";
	check_reloc_line(dump, rel_name, got, N_TPOFF, "", (form->rel == 0), 4);
	sprintf(line, " .got type=PROGBITS flags=WA addr=0x%lx size=0x4 align=4 link=0 info=0 entsize=0", (unsigned long)got);
	check_line(dump, line);
	check_line(dump, "segment TLS ");
	remove(output);
	fclose(log);
}

/* Links the test object for each form. */
static void
test_forms(void)
{
	unsigned index;

	/* i386 (Elf32, little endian, REL), ppc32 (Elf32, big endian, RELA) and ppc64 (Elf64, big endian, RELA). */
	for (index = 0; index < 3; index++)
		run_form(&forms[index]);

	/* The thread-local slot of the two 32-bit forms. */
	run_tls(&forms[0]);
	run_tls(&forms[1]);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_forms();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_dyn_wide");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
