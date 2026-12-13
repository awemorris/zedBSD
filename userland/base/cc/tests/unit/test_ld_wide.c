/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker core's 32-bit, big-endian and REL paths.
 *
 * The test target of lk_fake32.c supplies the relocation part (the linker has
 * no relocation part for the added CPUs yet): each case copies it and names
 * the real target (i386, ppc32, m68k or ppc64) whose output form, pointer size,
 * byte order and TLS placement the link must follow.  The inputs are objects
 * built through the object model, written as ELF files for i386 (Elf32_Rel,
 * little endian) and ppc32 (Elf32_Rela, big endian), and lent in memory for
 * m68k and ppc64 (Elf64, big endian).
 *
 * The expected bytes are worked out by hand from [GABI] "ELF Header", "Program
 * Header" and "Section Header" (Elf32 and Elf64 field positions), from the
 * placement rules of the layout (header size, page alignment, order of the
 * sections), and from the thread pointer's place relative to the static block
 * (include/uapi/tls.h: variant II below the thread pointer for i386; variant I
 * with the thread pointer 0x7000 bytes past the block for ppc and m68k).  The
 * working is in the comment above each table.  Every linked file is also read
 * by the independent elfdump tool.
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
#define FILE_MAX 0x4000U
#define TEXT_MAX 8192U

/* Section indexes of the test object. */
#define S_TEXT 1U
#define S_RODATA 2U
#define S_DATA 3U
#define S_TDATA 4U
#define S_TBSS 5U
#define S_BSS 6U

/* The size of .text of the test object. */
#define TEXT_SIZE 40U

/*
 * What one target's link of the test object must produce.
 */
struct wide_case {
	const char *name;
	const struct zc_target *target;
	int as_file;			/* 1: the object goes through an ELF file; 0: in memory */
	int with_rel26;			/* the object has the REL26 relocation (a REL object cannot say it) */
	const unsigned char *headers;	/* the ELF header and the program headers, whole */
	size_t headers_size;
	const unsigned char *text;	/* .text, TEXT_SIZE bytes, at file offset 0x1000 */
	const unsigned char *data;	/* .data, 16 bytes */
	size_t data_offset;
	const unsigned char *got;	/* .got at file offset 0x2008 */
	unsigned got_size;
	size_t rodata_offset;		/* .rodata, 8 bytes of 0xbb */
	size_t file_size;
	const char *const *dump;	/* lines elfdump must print */
};

/* The name a test object file gets: a directory the host allows, the process and the case. */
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
	sprintf(path, "%s/zcc-ldwide-%lu-%s", directory, (unsigned long)getpid(), tag);
}

/* Adds a section of size bytes, all fill, to the object; NOBITS has no bytes. */
static uint32_t
add_section(
	struct zc_obj *object,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	uint64_t size,
	int fill)
{
	struct zc_obj_section *section;
	uint32_t index;
	uint64_t position;

	/* The section and its bytes. */
	index = zc_obj_add_section(object, name, type, flags, align, 0);
	section = zc_obj_section_at(object, index);
	section->size = size;
	if (type == ZC_SHT_NOBITS)
		return index;
	for (position = 0; position < size; position++)
		zc_buf_putc(&section->data, fill);
	return index;
}

/*
 * Makes the test object for target: .text (40 bytes of 0xaa, the word at 32 is 0x48000001),
 * .rodata (8 of 0xbb), .data (16 of 0xcc), .tdata (8 of 0xdd), .tbss (16), .bss (16),
 * the symbols _start, datum, tvar, bvar, rovar, low (absolute 0x10) and hi (absolute 0x1234),
 * and the relocations the cases' tables list.
 */
static struct zc_obj *
make_object(
	const struct zc_target *target,
	int with_rel26)
{
	struct zc_obj *object;
	struct zc_obj_section *text;
	uint32_t text_index;
	uint32_t data_index;
	uint32_t start;
	uint32_t datum;
	uint32_t tvar;
	uint32_t bvar;
	uint32_t rovar;
	uint32_t low;
	uint32_t hi;
	uint32_t rodata_index;
	uint32_t tdata_index;
	uint32_t bss_index;

	/* The sections, in the order the S_ names say. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, target);
	text_index = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, TEXT_SIZE, 0xaa);
	rodata_index = add_section(object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 4, 8, 0xbb);
	data_index = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 16, 0xcc);
	tdata_index = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 8, 0xdd);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, 16, 0);
	bss_index = add_section(object, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 16, 0);
	CHECK_U64(text_index, S_TEXT);
	CHECK_U64(rodata_index, S_RODATA);
	CHECK_U64(data_index, S_DATA);
	CHECK_U64(tdata_index, S_TDATA);
	CHECK_U64(bss_index, S_BSS);

	/* The word at 32 is a branch instruction whose displacement field the REL26 relocation fills. */
	text = zc_obj_section_at(object, text_index);
	zc_put_endian(text->data.data + 32, 0x48000001UL, 4, target->big_endian);

	/* The symbols. */
	start = zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text_index, 0, 4);
	datum = zc_obj_add_symbol(object, "datum", ZC_STB_GLOBAL, ZC_STT_OBJECT, data_index, 4, 4);
	tvar = zc_obj_add_symbol(object, "tvar", ZC_STB_GLOBAL, ZC_STT_TLS, tdata_index, 4, 4);
	bvar = zc_obj_add_symbol(object, "bvar", ZC_STB_GLOBAL, ZC_STT_OBJECT, bss_index, 8, 4);
	rovar = zc_obj_add_symbol(object, "rovar", ZC_STB_GLOBAL, ZC_STT_OBJECT, rodata_index, 2, 4);
	low = zc_obj_add_symbol(object, "low", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x10, 0);
	hi = zc_obj_add_symbol(object, "high", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x1234, 0);

	/* The relocations of .text, at offsets the pointer-sized words do not overlap. */
	zc_obj_add_reloc(object, text_index, 0, LK_FAKE32_R_ABS, datum, 8);
	zc_obj_add_reloc(object, text_index, 8, LK_FAKE32_R_PCREL32, rovar, 4);
	zc_obj_add_reloc(object, text_index, 16, LK_FAKE32_R_GOT, datum, 0);
	zc_obj_add_reloc(object, text_index, 24, LK_FAKE32_R_TPOFF, tvar, 0);
	zc_obj_add_reloc(object, text_index, 28, LK_FAKE32_R_ABS16, low, -0x20);
	zc_obj_add_reloc(object, text_index, 30, LK_FAKE32_R_ABS16, hi, 1);
	if (with_rel26 != 0)
		zc_obj_add_reloc(object, text_index, 32, LK_FAKE32_R_REL26, start, 0x40);

	/* Two pointer-sized words of .data. */
	zc_obj_add_reloc(object, data_index, 0, LK_FAKE32_R_ABS, start, 0);
	zc_obj_add_reloc(object, data_index, 8, LK_FAKE32_R_ABS, bvar, 0);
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
/* ---- i386 ---- */
static const unsigned char i386_headers[244] = {
	0x7f, 0x45, 0x4c, 0x46, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
	0x00, 0x10, 0x40, 0x00, 0x34, 0x00, 0x00, 0x00, 0x0c, 0x21, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x34, 0x00, 0x20, 0x00, 0x06, 0x00, 0x28, 0x00,
	0x0b, 0x00, 0x0a, 0x00, 0x06, 0x00, 0x00, 0x00, 0x34, 0x00, 0x00, 0x00,
	0x34, 0x00, 0x40, 0x00, 0x34, 0x00, 0x40, 0x00, 0xc0, 0x00, 0x00, 0x00,
	0xc0, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
	0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00,
	0x00, 0x00, 0x40, 0x00, 0xfc, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x00, 0x00,
	0x04, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
	0x00, 0x10, 0x00, 0x00, 0x00, 0x10, 0x40, 0x00, 0x00, 0x10, 0x40, 0x00,
	0x28, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
	0x00, 0x10, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00,
	0x00, 0x20, 0x40, 0x00, 0x00, 0x20, 0x40, 0x00, 0x1c, 0x00, 0x00, 0x00,
	0x30, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00,
	0x07, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x20, 0x40, 0x00,
	0x00, 0x20, 0x40, 0x00, 0x08, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00,
	0x04, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x51, 0xe5, 0x74, 0x64,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x06, 0x00, 0x00, 0x00,
	0x10, 0x00, 0x00, 0x00
};

static const unsigned char i386_text[40] = {
	0x18, 0x20, 0x40, 0x00, 0xaa, 0xaa, 0xaa, 0xaa, 0xf2, 0xf0, 0xff, 0xff,
	0xaa, 0xaa, 0xaa, 0xaa, 0x08, 0x20, 0x40, 0x00, 0xaa, 0xaa, 0xaa, 0xaa,
	0xec, 0xff, 0xff, 0xff, 0xf0, 0xff, 0x35, 0x12, 0x01, 0x00, 0x00, 0x48,
	0xaa, 0xaa, 0xaa, 0xaa
};

static const unsigned char i386_data[16] = {
	0x00, 0x10, 0x40, 0x00, 0xcc, 0xcc, 0xcc, 0xcc, 0x28, 0x20, 0x40, 0x00,
	0xcc, 0xcc, 0xcc, 0xcc
};

static const unsigned char i386_got[4] = {
	0x10, 0x20, 0x40, 0x00
};

static const char *const i386_dump[] = {
	"header class=32 data=lsb version=1 type=EXEC machine=3 entry=0x401000 flags=0x0 phnum=6 shnum=11 shstrndx=10",
	" .rodata type=PROGBITS flags=A addr=0x4000f4 size=0x8 align=4 link=0 info=0 entsize=0",
	" .text type=PROGBITS flags=AX addr=0x401000 size=0x28 align=16 link=0 info=0 entsize=0",
	" .tdata type=PROGBITS flags=WAT addr=0x402000 size=0x8 align=4 link=0 info=0 entsize=0",
	" .tbss type=NOBITS flags=WAT addr=0x402008 size=0x10 align=8 link=0 info=0 entsize=0",
	" .got type=PROGBITS flags=WA addr=0x402008 size=0x4 align=4 link=0 info=0 entsize=0",
	" .data type=PROGBITS flags=WA addr=0x40200c size=0x10 align=4 link=0 info=0 entsize=0",
	" .bss type=NOBITS flags=WA addr=0x402020 size=0x10 align=8 link=0 info=0 entsize=0",
	" .symtab type=SYMTAB flags=0 addr=0x0 size=0x80 align=4 link=9 info=1 entsize=16",
	" .strtab type=STRTAB flags=0 addr=0x0 size=0x27 align=1 link=0 info=0 entsize=0",
	" .shstrtab type=STRTAB flags=0 addr=0x0 size=0x46 align=1 link=0 info=0 entsize=0",
	"symbol 1 \"_start\" value=0x401000 size=4 bind=GLOBAL type=FUNC vis=DEFAULT shndx=2",
	"symbol 2 \"datum\" value=0x402010 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=6",
	"symbol 3 \"tvar\" value=0x4 size=4 bind=GLOBAL type=TLS vis=DEFAULT shndx=3",
	"symbol 4 \"bvar\" value=0x402028 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=7",
	"symbol 5 \"rovar\" value=0x4000f6 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=1",
	"symbol 6 \"low\" value=0x10 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=ABS",
	"symbol 7 \"high\" value=0x1234 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=ABS",
	"segment PHDR offset=0x34 vaddr=0x400034 paddr=0x400034 filesz=0xc0 memsz=0xc0 flags=R align=0x4",
	"segment LOAD offset=0x0 vaddr=0x400000 paddr=0x400000 filesz=0xfc memsz=0xfc flags=R align=0x1000",
	"segment LOAD offset=0x1000 vaddr=0x401000 paddr=0x401000 filesz=0x28 memsz=0x28 flags=RX align=0x1000",
	"segment LOAD offset=0x2000 vaddr=0x402000 paddr=0x402000 filesz=0x1c memsz=0x30 flags=RW align=0x1000",
	"segment TLS offset=0x2000 vaddr=0x402000 paddr=0x402000 filesz=0x8 memsz=0x18 flags=R align=0x8",
	"segment 0x6474e551 offset=0x0 vaddr=0x0 paddr=0x0 filesz=0x0 memsz=0x100000 flags=RW align=0x10",
	NULL
};

/* The layout of this case, worked out by hand: base 0x400000; .rodata 0x4000f4; .text 0x401000; .tdata 0x402000; .tbss 0x402008 (over .got); .got 0x402008; .data 0x40200c; .bss 0x402020 to 0x402030; the symbol table at file offset 0x201c, the section headers at 0x210c, the file ends at 0x22c4. */
/* Symbols: _start 0x401000, bvar 0x402028, datum 0x402010, hi 0x1234, low 0x10, rovar 0x4000f6, tvar 0x402004; the local-exec offset of tvar is -20 (written 0xffffffec). */
/* ---- ppc32 ---- */
static const unsigned char ppc32_headers[244] = {
	0x7f, 0x45, 0x4c, 0x46, 0x01, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x14, 0x00, 0x00, 0x00, 0x01,
	0x40, 0x40, 0x10, 0x00, 0x00, 0x00, 0x00, 0x34, 0x00, 0x00, 0x21, 0x0c,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x34, 0x00, 0x20, 0x00, 0x06, 0x00, 0x28,
	0x00, 0x0b, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x34,
	0x40, 0x40, 0x00, 0x34, 0x40, 0x40, 0x00, 0x34, 0x00, 0x00, 0x00, 0xc0,
	0x00, 0x00, 0x00, 0xc0, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x40, 0x40, 0x00, 0x00,
	0x40, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x00, 0x00, 0xfc,
	0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x10, 0x00, 0x40, 0x40, 0x10, 0x00, 0x40, 0x40, 0x10, 0x00,
	0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x05,
	0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x20, 0x00,
	0x40, 0x40, 0x20, 0x00, 0x40, 0x40, 0x20, 0x00, 0x00, 0x00, 0x00, 0x1c,
	0x00, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x10, 0x00,
	0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x20, 0x00, 0x40, 0x40, 0x20, 0x00,
	0x40, 0x40, 0x20, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x18,
	0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x08, 0x64, 0x74, 0xe5, 0x51,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06,
	0x00, 0x00, 0x00, 0x10
};

static const unsigned char ppc32_text[40] = {
	0x40, 0x40, 0x20, 0x18, 0xaa, 0xaa, 0xaa, 0xaa, 0xff, 0xff, 0xf0, 0xf2,
	0xaa, 0xaa, 0xaa, 0xaa, 0x40, 0x40, 0x20, 0x08, 0xaa, 0xaa, 0xaa, 0xaa,
	0xff, 0xff, 0x90, 0x04, 0xff, 0xf0, 0x12, 0x35, 0x48, 0x00, 0x00, 0x21,
	0xaa, 0xaa, 0xaa, 0xaa
};

static const unsigned char ppc32_data[16] = {
	0x40, 0x40, 0x10, 0x00, 0xcc, 0xcc, 0xcc, 0xcc, 0x40, 0x40, 0x20, 0x28,
	0xcc, 0xcc, 0xcc, 0xcc
};

static const unsigned char ppc32_got[4] = {
	0x40, 0x40, 0x20, 0x10
};

static const char *const ppc32_dump[] = {
	"header class=32 data=msb version=1 type=EXEC machine=20 entry=0x40401000 flags=0x0 phnum=6 shnum=11 shstrndx=10",
	" .rodata type=PROGBITS flags=A addr=0x404000f4 size=0x8 align=4 link=0 info=0 entsize=0",
	" .text type=PROGBITS flags=AX addr=0x40401000 size=0x28 align=16 link=0 info=0 entsize=0",
	" .tdata type=PROGBITS flags=WAT addr=0x40402000 size=0x8 align=4 link=0 info=0 entsize=0",
	" .tbss type=NOBITS flags=WAT addr=0x40402008 size=0x10 align=8 link=0 info=0 entsize=0",
	" .got type=PROGBITS flags=WA addr=0x40402008 size=0x4 align=4 link=0 info=0 entsize=0",
	" .data type=PROGBITS flags=WA addr=0x4040200c size=0x10 align=4 link=0 info=0 entsize=0",
	" .bss type=NOBITS flags=WA addr=0x40402020 size=0x10 align=8 link=0 info=0 entsize=0",
	" .symtab type=SYMTAB flags=0 addr=0x0 size=0x80 align=4 link=9 info=1 entsize=16",
	" .strtab type=STRTAB flags=0 addr=0x0 size=0x27 align=1 link=0 info=0 entsize=0",
	" .shstrtab type=STRTAB flags=0 addr=0x0 size=0x46 align=1 link=0 info=0 entsize=0",
	"symbol 1 \"_start\" value=0x40401000 size=4 bind=GLOBAL type=FUNC vis=DEFAULT shndx=2",
	"symbol 2 \"datum\" value=0x40402010 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=6",
	"symbol 3 \"tvar\" value=0x4 size=4 bind=GLOBAL type=TLS vis=DEFAULT shndx=3",
	"symbol 4 \"bvar\" value=0x40402028 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=7",
	"symbol 5 \"rovar\" value=0x404000f6 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=1",
	"symbol 6 \"low\" value=0x10 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=ABS",
	"symbol 7 \"high\" value=0x1234 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=ABS",
	"segment PHDR offset=0x34 vaddr=0x40400034 paddr=0x40400034 filesz=0xc0 memsz=0xc0 flags=R align=0x4",
	"segment LOAD offset=0x0 vaddr=0x40400000 paddr=0x40400000 filesz=0xfc memsz=0xfc flags=R align=0x1000",
	"segment LOAD offset=0x1000 vaddr=0x40401000 paddr=0x40401000 filesz=0x28 memsz=0x28 flags=RX align=0x1000",
	"segment LOAD offset=0x2000 vaddr=0x40402000 paddr=0x40402000 filesz=0x1c memsz=0x30 flags=RW align=0x1000",
	"segment TLS offset=0x2000 vaddr=0x40402000 paddr=0x40402000 filesz=0x8 memsz=0x18 flags=R align=0x8",
	"segment 0x6474e551 offset=0x0 vaddr=0x0 paddr=0x0 filesz=0x0 memsz=0x100000 flags=RW align=0x10",
	NULL
};

/* The layout of this case, worked out by hand: base 0x40400000; .rodata 0x404000f4; .text 0x40401000; .tdata 0x40402000; .tbss 0x40402008 (over .got); .got 0x40402008; .data 0x4040200c; .bss 0x40402020 to 0x40402030; the symbol table at file offset 0x201c, the section headers at 0x210c, the file ends at 0x22c4. */
/* Symbols: _start 0x40401000, bvar 0x40402028, datum 0x40402010, hi 0x1234, low 0x10, rovar 0x404000f6, tvar 0x40402004; the local-exec offset of tvar is -28668 (written 0xffff9004). */
/* ---- m68k ---- */
static const unsigned char m68k_headers[244] = {
	0x7f, 0x45, 0x4c, 0x46, 0x01, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01,
	0x40, 0x40, 0x10, 0x00, 0x00, 0x00, 0x00, 0x34, 0x00, 0x00, 0x21, 0x0c,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x34, 0x00, 0x20, 0x00, 0x06, 0x00, 0x28,
	0x00, 0x0b, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x34,
	0x40, 0x40, 0x00, 0x34, 0x40, 0x40, 0x00, 0x34, 0x00, 0x00, 0x00, 0xc0,
	0x00, 0x00, 0x00, 0xc0, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x40, 0x40, 0x00, 0x00,
	0x40, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x00, 0x00, 0xfc,
	0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x10, 0x00, 0x40, 0x40, 0x10, 0x00, 0x40, 0x40, 0x10, 0x00,
	0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x05,
	0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x20, 0x00,
	0x40, 0x40, 0x20, 0x00, 0x40, 0x40, 0x20, 0x00, 0x00, 0x00, 0x00, 0x1c,
	0x00, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x10, 0x00,
	0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x20, 0x00, 0x40, 0x40, 0x20, 0x00,
	0x40, 0x40, 0x20, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x18,
	0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x08, 0x64, 0x74, 0xe5, 0x51,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06,
	0x00, 0x00, 0x00, 0x10
};

static const unsigned char m68k_text[40] = {
	0x40, 0x40, 0x20, 0x18, 0xaa, 0xaa, 0xaa, 0xaa, 0xff, 0xff, 0xf0, 0xf2,
	0xaa, 0xaa, 0xaa, 0xaa, 0x40, 0x40, 0x20, 0x08, 0xaa, 0xaa, 0xaa, 0xaa,
	0xff, 0xff, 0x90, 0x04, 0xff, 0xf0, 0x12, 0x35, 0x48, 0x00, 0x00, 0x21,
	0xaa, 0xaa, 0xaa, 0xaa
};

static const unsigned char m68k_data[16] = {
	0x40, 0x40, 0x10, 0x00, 0xcc, 0xcc, 0xcc, 0xcc, 0x40, 0x40, 0x20, 0x28,
	0xcc, 0xcc, 0xcc, 0xcc
};

static const unsigned char m68k_got[4] = {
	0x40, 0x40, 0x20, 0x10
};

static const char *const m68k_dump[] = {
	"header class=32 data=msb version=1 type=EXEC machine=4 entry=0x40401000 flags=0x0 phnum=6 shnum=11 shstrndx=10",
	" .rodata type=PROGBITS flags=A addr=0x404000f4 size=0x8 align=4 link=0 info=0 entsize=0",
	" .text type=PROGBITS flags=AX addr=0x40401000 size=0x28 align=16 link=0 info=0 entsize=0",
	" .tdata type=PROGBITS flags=WAT addr=0x40402000 size=0x8 align=4 link=0 info=0 entsize=0",
	" .tbss type=NOBITS flags=WAT addr=0x40402008 size=0x10 align=8 link=0 info=0 entsize=0",
	" .got type=PROGBITS flags=WA addr=0x40402008 size=0x4 align=4 link=0 info=0 entsize=0",
	" .data type=PROGBITS flags=WA addr=0x4040200c size=0x10 align=4 link=0 info=0 entsize=0",
	" .bss type=NOBITS flags=WA addr=0x40402020 size=0x10 align=8 link=0 info=0 entsize=0",
	" .symtab type=SYMTAB flags=0 addr=0x0 size=0x80 align=4 link=9 info=1 entsize=16",
	" .strtab type=STRTAB flags=0 addr=0x0 size=0x27 align=1 link=0 info=0 entsize=0",
	" .shstrtab type=STRTAB flags=0 addr=0x0 size=0x46 align=1 link=0 info=0 entsize=0",
	"symbol 1 \"_start\" value=0x40401000 size=4 bind=GLOBAL type=FUNC vis=DEFAULT shndx=2",
	"symbol 2 \"datum\" value=0x40402010 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=6",
	"symbol 3 \"tvar\" value=0x4 size=4 bind=GLOBAL type=TLS vis=DEFAULT shndx=3",
	"symbol 4 \"bvar\" value=0x40402028 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=7",
	"symbol 5 \"rovar\" value=0x404000f6 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=1",
	"symbol 6 \"low\" value=0x10 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=ABS",
	"symbol 7 \"high\" value=0x1234 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=ABS",
	"segment PHDR offset=0x34 vaddr=0x40400034 paddr=0x40400034 filesz=0xc0 memsz=0xc0 flags=R align=0x4",
	"segment LOAD offset=0x0 vaddr=0x40400000 paddr=0x40400000 filesz=0xfc memsz=0xfc flags=R align=0x1000",
	"segment LOAD offset=0x1000 vaddr=0x40401000 paddr=0x40401000 filesz=0x28 memsz=0x28 flags=RX align=0x1000",
	"segment LOAD offset=0x2000 vaddr=0x40402000 paddr=0x40402000 filesz=0x1c memsz=0x30 flags=RW align=0x1000",
	"segment TLS offset=0x2000 vaddr=0x40402000 paddr=0x40402000 filesz=0x8 memsz=0x18 flags=R align=0x8",
	"segment 0x6474e551 offset=0x0 vaddr=0x0 paddr=0x0 filesz=0x0 memsz=0x100000 flags=RW align=0x10",
	NULL
};

/* The layout of this case, worked out by hand: base 0x40400000; .rodata 0x404000f4; .text 0x40401000; .tdata 0x40402000; .tbss 0x40402008 (over .got); .got 0x40402008; .data 0x4040200c; .bss 0x40402020 to 0x40402030; the symbol table at file offset 0x201c, the section headers at 0x210c, the file ends at 0x22c4. */
/* Symbols: _start 0x40401000, bvar 0x40402028, datum 0x40402010, hi 0x1234, low 0x10, rovar 0x404000f6, tvar 0x40402004; the local-exec offset of tvar is -28668 (written 0xffff9004). */
/* ---- ppc64 ---- */
static const unsigned char ppc64_headers[400] = {
	0x7f, 0x45, 0x4c, 0x46, 0x02, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x15, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x50,
	0x00, 0x00, 0x00, 0x02, 0x00, 0x40, 0x00, 0x38, 0x00, 0x06, 0x00, 0x40,
	0x00, 0x0b, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x04,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x40, 0x00, 0x40, 0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x00, 0x40,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x50, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x01, 0x98, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x98,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x40, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x28,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x06,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x40, 0x20, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x20, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
	0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x20, 0x00,
	0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x64, 0x74, 0xe5, 0x51,
	0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x10
};

static const unsigned char ppc64_text[40] = {
	0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x20, 0x1c, 0xff, 0xff, 0xf1, 0x8e,
	0xaa, 0xaa, 0xaa, 0xaa, 0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x20, 0x08,
	0xff, 0xff, 0x90, 0x04, 0xff, 0xf0, 0x12, 0x35, 0x48, 0x00, 0x00, 0x21,
	0xaa, 0xaa, 0xaa, 0xaa
};

static const unsigned char ppc64_data[16] = {
	0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x40, 0x20, 0x28
};

static const unsigned char ppc64_got[8] = {
	0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x20, 0x14
};

static const char *const ppc64_dump[] = {
	"header class=64 data=msb version=1 type=EXEC machine=21 entry=0x100401000 flags=0x2 phnum=6 shnum=11 shstrndx=10",
	" .rodata type=PROGBITS flags=A addr=0x100400190 size=0x8 align=4 link=0 info=0 entsize=0",
	" .text type=PROGBITS flags=AX addr=0x100401000 size=0x28 align=16 link=0 info=0 entsize=0",
	" .tdata type=PROGBITS flags=WAT addr=0x100402000 size=0x8 align=4 link=0 info=0 entsize=0",
	" .tbss type=NOBITS flags=WAT addr=0x100402008 size=0x10 align=8 link=0 info=0 entsize=0",
	" .got type=PROGBITS flags=WA addr=0x100402008 size=0x8 align=8 link=0 info=0 entsize=0",
	" .data type=PROGBITS flags=WA addr=0x100402010 size=0x10 align=4 link=0 info=0 entsize=0",
	" .bss type=NOBITS flags=WA addr=0x100402020 size=0x10 align=8 link=0 info=0 entsize=0",
	" .symtab type=SYMTAB flags=0 addr=0x0 size=0xc0 align=8 link=9 info=1 entsize=24",
	" .strtab type=STRTAB flags=0 addr=0x0 size=0x27 align=1 link=0 info=0 entsize=0",
	" .shstrtab type=STRTAB flags=0 addr=0x0 size=0x46 align=1 link=0 info=0 entsize=0",
	"symbol 1 \"_start\" value=0x100401000 size=4 bind=GLOBAL type=FUNC vis=DEFAULT shndx=2",
	"symbol 2 \"datum\" value=0x100402014 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=6",
	"symbol 3 \"tvar\" value=0x4 size=4 bind=GLOBAL type=TLS vis=DEFAULT shndx=3",
	"symbol 4 \"bvar\" value=0x100402028 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=7",
	"symbol 5 \"rovar\" value=0x100400192 size=4 bind=GLOBAL type=OBJECT vis=DEFAULT shndx=1",
	"symbol 6 \"low\" value=0x10 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=ABS",
	"symbol 7 \"high\" value=0x1234 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=ABS",
	"segment PHDR offset=0x40 vaddr=0x100400040 paddr=0x100400040 filesz=0x150 memsz=0x150 flags=R align=0x8",
	"segment LOAD offset=0x0 vaddr=0x100400000 paddr=0x100400000 filesz=0x198 memsz=0x198 flags=R align=0x1000",
	"segment LOAD offset=0x1000 vaddr=0x100401000 paddr=0x100401000 filesz=0x28 memsz=0x28 flags=RX align=0x1000",
	"segment LOAD offset=0x2000 vaddr=0x100402000 paddr=0x100402000 filesz=0x20 memsz=0x30 flags=RW align=0x1000",
	"segment TLS offset=0x2000 vaddr=0x100402000 paddr=0x100402000 filesz=0x8 memsz=0x18 flags=R align=0x8",
	"segment 0x6474e551 offset=0x0 vaddr=0x0 paddr=0x0 filesz=0x0 memsz=0x100000 flags=RW align=0x10",
	NULL
};

/* The layout of this case, worked out by hand: base 0x100400000; .rodata 0x100400190; .text 0x100401000; .tdata 0x100402000; .tbss 0x100402008 (over .got); .got 0x100402008; .data 0x100402010; .bss 0x100402020 to 0x100402030; the symbol table at file offset 0x2020, the section headers at 0x2150, the file ends at 0x2410. */
/* Symbols: _start 0x100401000, bvar 0x100402028, datum 0x100402014, hi 0x1234, low 0x10, rovar 0x100400192, tvar 0x100402004; the local-exec offset of tvar is -28668 (written 0xffff9004). */
static const struct wide_case wide_cases[4] = {
	{ "i386", &zc_target_i386, 1, 0, i386_headers, sizeof(i386_headers), i386_text, i386_data, 0x200c, i386_got, 4, 0xf4, 0x22c4, i386_dump },
	{ "ppc32", &zc_target_ppc32, 1, 1, ppc32_headers, sizeof(ppc32_headers), ppc32_text, ppc32_data, 0x200c, ppc32_got, 4, 0xf4, 0x22c4, ppc32_dump },
	{ "m68k", &zc_target_m68k, 0, 1, m68k_headers, sizeof(m68k_headers), m68k_text, m68k_data, 0x200c, m68k_got, 4, 0xf4, 0x22c4, m68k_dump },
	{ "ppc64", &zc_target_ppc64, 0, 1, ppc64_headers, sizeof(ppc64_headers), ppc64_text, ppc64_data, 0x2010, ppc64_got, 8, 0x190, 0x2410, ppc64_dump },
};

/*
 * Links the objects for target with the test target's relocation part; they are written to ELF files
 * and linked by path when as_file is set, else lent in memory.  Returns lk_link's status.
 */
static int
link_objects(
	const struct zc_target *target,
	struct zc_obj **objects,
	size_t count,
	int as_file,
	const char *tag,
	const char *output,
	struct zc_diag *diag)
{
	struct lk_target_ops ops;
	struct lk_options options;
	struct lk_input inputs[4];
	char paths[4][256];
	char name[64];
	struct zc_buf bytes;
	size_t index;
	int status;

	/* The fake relocation part, for the real target. */
	CHECK(count <= 4U);
	ops = lk_fake32_ops;
	ops.target = target;
	lk_options_init(&options, target);
	options.kind = LK_OUTPUT_EXEC;
	options.output = output;
	options.ops = &ops;

	/* The inputs: files the test writes, or the objects themselves. */
	memset(inputs, 0, sizeof(inputs));
	for (index = 0; index < count; index++) {
		if (as_file != 0) {
			sprintf(name, "%s-%lu.o", tag, (unsigned long)index);
			object_path(paths[index], sizeof(paths[index]), name);
			zc_buf_init(&bytes);
			status = zc_elf_write_rel(objects[index], &bytes, diag);
			CHECK_I64(status, 0);
			status = zc_file_write(paths[index], bytes.data, bytes.length, 0644);
			CHECK_I64(status, 0);
			zc_buf_free(&bytes);
			inputs[index].path = paths[index];
		} else {
			inputs[index].object = objects[index];
			inputs[index].name = "in-memory.o";
		}
	}

	/* The link. */
	status = lk_link(&options, inputs, count, diag);

	/* The files this call made are not needed again. */
	for (index = 0; index < count && as_file != 0; index++)
		remove(paths[index]);
	return status;
}

/* Checks that a file's bytes between from and to (the end not included) are all zero. */
static void
check_zero(
	const unsigned char *bytes,
	size_t from,
	size_t to)
{
	size_t position;
	int all_zero;

	/* One check for the whole range. */
	all_zero = 1;
	for (position = from; position < to; position++) {
		if (bytes[position] != 0)
			all_zero = 0;
	}
	CHECK(all_zero != 0);
}

/* Checks that every byte of a range is value. */
static void
check_fill(
	const unsigned char *bytes,
	size_t from,
	size_t to,
	unsigned char value)
{
	size_t position;
	int all;

	/* One check for the whole range. */
	all = 1;
	for (position = from; position < to; position++) {
		if (bytes[position] != value)
			all = 0;
	}
	CHECK(all != 0);
}

/* Checks that every line of a NULL-ended list is in the text. */
static void
check_lines(
	const char *text,
	const char *const *lines)
{
	size_t index;

	/* Each line on its own, so a failure names the line. */
	for (index = 0; lines[index] != NULL; index++) {
		CHECK(strstr(text, lines[index]) != NULL);
		if (strstr(text, lines[index]) == NULL)
			printf("missing line: %s\n", lines[index]);
	}
}

/* Links the test object for one case and checks the output file byte by byte, then reads it with elfdump. */
static void
run_case(
	const struct wide_case *wide)
{
	struct zc_obj *objects[1];
	struct zc_diag diag;
	FILE *log;
	char output[256];
	char text[TEXT_MAX];
	char dump[TEXT_MAX * 4];
	char tag[64];
	unsigned char bytes[FILE_MAX];
	size_t length;
	int status;

	/* The link, with the diagnostics captured. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	sprintf(tag, "%s-out", wide->name);
	object_path(output, sizeof(output), tag);
	objects[0] = make_object(wide->target, wide->with_rel26);
	status = link_objects(wide->target, objects, 1, wide->as_file, wide->name, output, &diag);
	CHECK_I64(status, 0);
	diag_text(log, text, sizeof(text));
	CHECK_STR(text, "");
	free_object(objects[0]);

	/* The whole file is as long as the table says. */
	length = read_file(output, bytes);
	CHECK_U64(length, wide->file_size);
	if (length != wide->file_size) {
		remove(output);
		fclose(log);
		return;
	}

	/* The ELF header and the program headers, every byte. */
	CHECK_MEM(bytes, wide->headers, wide->headers_size);

	/* The gap after them, .rodata (0xbb), the gap to .text. */
	check_zero(bytes, wide->headers_size, wide->rodata_offset);
	check_fill(bytes, wide->rodata_offset, wide->rodata_offset + 8U, 0xbb);
	check_zero(bytes, wide->rodata_offset + 8U, 0x1000U);

	/* .text with its relocated words, then the gap to .tdata. */
	CHECK_MEM(bytes + 0x1000U, wide->text, TEXT_SIZE);
	check_zero(bytes, 0x1000U + TEXT_SIZE, 0x2000U);

	/* .tdata, the GOT slot (the symbol's address), .data. */
	check_fill(bytes, 0x2000U, 0x2008U, 0xdd);
	CHECK_MEM(bytes + 0x2008U, wide->got, wide->got_size);
	CHECK_MEM(bytes + wide->data_offset, wide->data, 16U);
	check_zero(bytes, 0x2008U + wide->got_size, wide->data_offset);

	/* The elfdump tool reads the same sections, symbols and segments. */
	status = run_elfdump("-h -S -s -l", output, dump, sizeof(dump));
	CHECK_I64(status, 0);
	check_lines(dump, wide->dump);

	/* The output file is not needed again. */
	remove(output);
	fclose(log);
}

/* Links the four targets' test object. */
static void
test_wide_links(void)
{
	size_t index;

	/* One case after the other: i386 (REL, little endian), ppc32 (RELA, big endian), m68k and ppc64 in memory. */
	for (index = 0; index < sizeof(wide_cases) / sizeof(wide_cases[0]); index++)
		run_case(&wide_cases[index]);
}

/* Links a group of COMDAT sections from two objects; the second object's copy must be dropped. */
static void
comdat_link(
	const struct zc_target *target,
	int as_file,
	const char *tag)
{
	struct zc_obj *objects[2];
	struct zc_obj_section *group;
	struct zc_obj_section *member;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	char text[TEXT_MAX];
	char dump[TEXT_MAX];
	unsigned char bytes[FILE_MAX];
	size_t length;
	uint32_t member_index;
	uint32_t group_index;
	uint32_t signature;
	uint32_t start;
	int status;
	int which;

	/* Two objects, each with .text (the entry), .text.f in a COMDAT group named f with its own fill. */
	for (which = 0; which < 2; which++) {
		objects[which] = zc_xmalloc(sizeof(**objects));
		zc_obj_init(objects[which], target);
		add_section(objects[which], ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 4, 0x11);
		member_index = add_section(objects[which], ".text.f", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP, 4, 8, which == 0 ? 0x21 : 0x22);
		start = zc_obj_add_symbol(objects[which], "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, 1, 0, 4);
		ZC_UNUSED_PARAMETER(start);
		signature = zc_obj_add_symbol(objects[which], "f", ZC_STB_WEAK, ZC_STT_FUNC, member_index, 0, 8);

		/* The group's contents are what the assembler makes: the flag word and the member's number, in the target's byte order. */
		group_index = zc_obj_add_section(objects[which], ".group", ZC_SHT_GROUP, 0, 4, 4);
		group = zc_obj_section_at(objects[which], group_index);
		group->info = signature;
		zc_buf_put_endian(&group->data, ZC_GRP_COMDAT, 4, target->big_endian);
		zc_buf_put_endian(&group->data, member_index, 4, target->big_endian);
		group->size = group->data.length;
		member = zc_obj_section_at(objects[which], member_index);
		member->group = group_index;
	}

	/* The first object is the entry's; the second repeats _start, so make it a different name there. */
	zc_obj_symbol_at(objects[1], 1)->name = "other";

	/* The link. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	object_path(output, sizeof(output), tag);
	status = link_objects(target, objects, 2, as_file, tag, output, &diag);
	diag_text(log, text, sizeof(text));
	CHECK_STR(text, "");
	CHECK_I64(status, 0);
	length = read_file(output, bytes);
	CHECK(length != 0);

	/* The kept copy is the first object's: .text is the two objects' 4 bytes of 0x11 and the one 8-byte copy of 0x21, nothing of 0x22. */
	status = run_elfdump("-S", output, dump, sizeof(dump));
	CHECK_I64(status, 0);
	CHECK(strstr(dump, " .text type=PROGBITS flags=AX ") != NULL);
	CHECK(strstr(dump, " size=0x10 align=4 ") != NULL);
	status = run_elfdump("-x .text", output, dump, sizeof(dump));
	CHECK_I64(status, 0);
	CHECK(strstr(dump, "11 11 11 11 21 21 21 21 21 21 21 21 11 11 11 11") != NULL);
	remove(output);
	fclose(log);
	free_object(objects[0]);
	free_object(objects[1]);
}

/* The COMDAT test on both byte orders, with the objects lent and with the objects as files. */
static void
test_comdat_both_orders(void)
{
	/* Little endian (flag word 01 00 00 00) and big endian (00 00 00 01). */
	comdat_link(&zc_target_i386, 0, "comdat-i386-mem");
	comdat_link(&zc_target_ppc32, 0, "comdat-ppc32-mem");
	comdat_link(&zc_target_ppc32, 1, "comdat-ppc32-file");
	comdat_link(&zc_target_ppc64, 0, "comdat-ppc64-mem");
}

/* Makes an object with .text of size bytes (the bytes of the first word are first, in the target's byte order, then 0) and the entry symbol. */
static struct zc_obj *
small_object(
	const struct zc_target *target,
	uint64_t size,
	uint32_t first)
{
	struct zc_obj *object;
	struct zc_obj_section *text;
	uint32_t index;

	/* One section, one symbol. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, target);
	index = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, size, 0);
	text = zc_obj_section_at(object, index);
	zc_put_endian(text->data.data, first, 4, target->big_endian);
	zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, index, 0, 4);
	return object;
}

/*
 * Links one small object with one relocation of type at offset 0 against symbol sym ("_start", or the absolute symbol
 * "abs" of value abs_value); returns lk_link's status with the diagnostics in text and the output's .text at 0x1000 in word.
 */
static int
link_with_reloc(
	const struct zc_target *target,
	uint32_t type,
	int against_abs,
	uint64_t abs_value,
	int64_t addend,
	char *text,
	size_t text_size,
	unsigned char *word)
{
	struct zc_obj *objects[1];
	struct zc_diag diag;
	FILE *log;
	char output[256];
	unsigned char bytes[FILE_MAX];
	size_t length;
	uint32_t symbol;
	int status;

	/* The object: a relocation at offset 0 of .text. */
	objects[0] = small_object(target, 8, 0x48000001UL);
	symbol = 1;
	if (against_abs != 0)
		symbol = zc_obj_add_symbol(objects[0], "abs", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, abs_value, 0);
	zc_obj_add_reloc(objects[0], 1, 0, type, symbol, addend);

	/* The link. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	object_path(output, sizeof(output), "reloc-out");
	status = link_objects(target, objects, 1, 0, "reloc", output, &diag);
	diag_text(log, text, text_size);
	memset(word, 0, 4);
	if (status == 0) {
		length = read_file(output, bytes);
		CHECK(length > 0x1004U);
		memcpy(word, bytes + 0x1000U, 4);
		remove(output);
	}
	fclose(log);
	free_object(objects[0]);
	return status;
}

/* The 26-bit and 16-bit fields: the ends of their ranges, a misaligned displacement, and what the other bits keep. */
static void
test_field_ranges(void)
{
	static const unsigned char rel26_max[4] = { 0x49, 0xff, 0xff, 0xfd };
	static const unsigned char rel26_min[4] = { 0x4a, 0x00, 0x00, 0x01 };
	char text[TEXT_MAX];
	unsigned char word[4];
	int status;

	/* REL26 on big-endian ppc32: S + A - P = A here (the target is the place). 0x1fffffc is the largest displacement, -0x2000000 the smallest. */
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_REL26, 0, 0, 0x1fffffc, text, sizeof(text), word);
	CHECK_I64(status, 0);
	CHECK_MEM(word, rel26_max, 4);
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_REL26, 0, 0, -0x2000000, text, sizeof(text), word);
	CHECK_I64(status, 0);
	CHECK_MEM(word, rel26_min, 4);

	/* One past either end is out of range; a displacement that is not a multiple of 4 is refused; the file is not written. */
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_REL26, 0, 0, 0x2000000, text, sizeof(text), word);
	CHECK_I64(status, -1);
	CHECK(strstr(text, "does not fit in 26 bits") != NULL);
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_REL26, 0, 0, -0x2000004, text, sizeof(text), word);
	CHECK_I64(status, -1);
	CHECK(strstr(text, "does not fit in 26 bits") != NULL);
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_REL26, 0, 0, 2, text, sizeof(text), word);
	CHECK_I64(status, -1);
	CHECK(strstr(text, "not a multiple of 4") != NULL);

	/* ABS16: 0xffff and -0x8000 fit (the 16-bit big-endian word is the first two bytes; the rest of the word keeps its bytes of the object, 0). */
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_ABS16, 1, 0, 0xffff, text, sizeof(text), word);
	CHECK_I64(status, 0);
	CHECK(word[0] == 0xff && word[1] == 0xff);
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_ABS16, 1, 0, -0x8000, text, sizeof(text), word);
	CHECK_I64(status, 0);
	CHECK(word[0] == 0x80 && word[1] == 0x00);
	CHECK(word[2] == 0x00 && word[3] == 0x01);
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_ABS16, 1, 0, 0x10000, text, sizeof(text), word);
	CHECK_I64(status, -1);
	CHECK(strstr(text, "does not fit in 16 bits") != NULL);
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_ABS16, 1, 0, -0x8001, text, sizeof(text), word);
	CHECK_I64(status, -1);
	CHECK(strstr(text, "does not fit in 16 bits") != NULL);

	/* The same 16-bit field in a little-endian output. */
	status = link_with_reloc(&zc_target_i386, LK_FAKE32_R_ABS16, 1, 0, 0x1234, text, sizeof(text), word);
	CHECK_I64(status, 0);
	CHECK(word[0] == 0x34 && word[1] == 0x12);
	CHECK(word[2] == 0x00 && word[3] == 0x48);

	/* A symbol of the output does not fit 16 bits. */
	status = link_with_reloc(&zc_target_ppc32, LK_FAKE32_R_ABS16, 0, 0, 0, text, sizeof(text), word);
	CHECK_I64(status, -1);
	CHECK(strstr(text, "does not fit in 16 bits") != NULL);

	/* A relocation type the target does not have is named. */
	status = link_with_reloc(&zc_target_ppc32, 77, 0, 0, 0, text, sizeof(text), word);
	CHECK_I64(status, -1);
	CHECK(strstr(text, "unknown relocation type 77") != NULL);
}

/* An output of a 32-bit target may not reach address 4 GiB: 0xffffffff is the last byte it may hold. */
static void
test_address_limit(void)
{
	struct zc_target high;
	struct zc_obj *objects[1];
	struct zc_diag diag;
	FILE *log;
	char output[256];
	char text[TEXT_MAX];
	unsigned char bytes[FILE_MAX];
	size_t length;
	int status;

	/* An i386 whose static base puts the executable part at 0xfffff000: .text of 0xfff bytes ends at 0xffffffff. */
	high = zc_target_i386;
	high.static_base = 0xffffe000UL;
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	object_path(output, sizeof(output), "limit-out");
	objects[0] = small_object(&high, 0xfffU, 0);
	status = link_objects(&high, objects, 1, 0, "limit", output, &diag);
	diag_text(log, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "");
	length = read_file(output, bytes);
	CHECK(length > 0x1000U);
	if (length > 0x1000U) {
		/* The entry point is the start of .text, 0xfffff000, little endian, at byte 24 of the header. */
		CHECK(bytes[24] == 0x00 && bytes[25] == 0xf0 && bytes[26] == 0xff && bytes[27] == 0xff);
	}
	remove(output);
	free_object(objects[0]);
	fclose(log);

	/* One byte more ends at 0x100000000, which no 32-bit field holds. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	objects[0] = small_object(&high, 0x1000U, 0);
	status = link_objects(&high, objects, 1, 0, "limit", output, &diag);
	diag_text(log, text, sizeof(text));
	CHECK_I64(status, -1);
	CHECK(strstr(text, "above the 4 GiB of a 32-bit output") != NULL);
	CHECK(read_file(output, bytes) == 0);
	free_object(objects[0]);
	fclose(log);

	/* The same object in a 64-bit big-endian output has no such limit: ppc64 at its own base. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	objects[0] = small_object(&zc_target_ppc64, 0x1000U, 0);
	status = link_objects(&zc_target_ppc64, objects, 1, 0, "limit", output, &diag);
	diag_text(log, text, sizeof(text));
	CHECK_I64(status, 0);
	remove(output);
	free_object(objects[0]);
	fclose(log);
}

/* An object whose form does not fit the target is refused, from a file and from memory. */
static void
test_form_mismatch(void)
{
	struct zc_obj *objects[1];
	struct zc_diag diag;
	FILE *log;
	char output[256];
	char text[TEXT_MAX];
	unsigned char bytes[FILE_MAX];
	int status;

	/* A ppc64 file (Elf64, big endian) linked for ppc32 (Elf32, big endian). */
	object_path(output, sizeof(output), "mismatch-out");
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	objects[0] = small_object(&zc_target_ppc64, 8, 0);
	status = link_objects(&zc_target_ppc32, objects, 1, 1, "mismatch", output, &diag);
	diag_text(log, text, sizeof(text));
	CHECK_I64(status, -1);
	CHECK(strstr(text, "different CPU than the target") != NULL);
	CHECK(read_file(output, bytes) == 0);
	free_object(objects[0]);
	fclose(log);

	/* An i386 file (Elf32, little endian) linked for ppc32 (big endian). */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	objects[0] = small_object(&zc_target_i386, 8, 0);
	status = link_objects(&zc_target_ppc32, objects, 1, 1, "mismatch", output, &diag);
	diag_text(log, text, sizeof(text));
	CHECK_I64(status, -1);
	CHECK(strstr(text, "different CPU than the target") != NULL);
	free_object(objects[0]);
	fclose(log);

	/* An object lent in memory for another machine. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	objects[0] = small_object(&zc_target_ppc64, 8, 0);
	status = link_objects(&zc_target_ppc32, objects, 1, 0, "mismatch", output, &diag);
	diag_text(log, text, sizeof(text));
	CHECK_I64(status, -1);
	CHECK(strstr(text, "different CPU than the target") != NULL);
	free_object(objects[0]);
	fclose(log);
}

/* The test target's PLT entry: the GOT slot's address and the entry's address, 4 bytes each, big endian. */
static void
test_plt_entry(void)
{
	static const unsigned char expected[8] = { 0x40, 0x40, 0x20, 0x08, 0x40, 0x40, 0x10, 0x10 };
	unsigned char entry[8];

	/* The entry for a slot at 0x40402008 and an entry at 0x40401010. */
	memset(entry, 0, sizeof(entry));
	lk_fake32_ops.write_plt_entry(entry, 0x40401010UL, 0x40402008UL);
	CHECK_MEM(entry, expected, 8);
	CHECK_U64(lk_fake32_ops.plt_entry_size, 8);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_wide_links();
	test_comdat_both_orders();
	test_field_ranges();
	test_address_limit();
	test_form_mismatch();
	test_plt_entry();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_wide");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
