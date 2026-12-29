/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the riscv64 relocations of the linker.
 *
 * The expected values come from the formulas of [RVPSABI] v1.0 (Table 9 and
 * the sections on absolute addresses, pc-relative symbol addresses, the PLT
 * and thread-local storage), from the instruction formats of [RVISA]
 * 20240411 (U, I, S, B, J and the compressed CB and CJ formats), and from
 * the thread-local layout of the tree's loader (include/uapi/tls.h), worked
 * out by hand for each case.  The inputs are built through the object
 * model, with the instruction words written by hand.  Most cases keep the
 * target in the same section as the place, so the distance does not depend
 * on where the linker puts the section and the expected instruction word is
 * a constant; the others read the addresses the linker chose from the
 * output file with the small independent reader below (its own section,
 * symbol, program header and relocation readers, which share nothing with
 * the linker's output code), and check that the instructions, taken apart
 * by the independent decoder, reach the address the relocation names.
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
#include "tests/rvdec.h"
#include "riscv64/rv.h"

/* The relocation part of riscv64 is part of this program, so that its helper functions can be called directly; the table it defines is the one the linker uses. */
#include "riscv64/rv_reloc.c"

/* The size of the buffers that hold a diagnostic text. */
#define TEXT_MAX 8192

/* The size of the small code section of most cases, and of the big one of the far jumps (a little over 1 MiB). */
#define TEXT_SMALL	0x2000U
#define TEXT_BIG	0x101000U

/* The sizes of the entries of the dynamic tables. */
#define SYM_SIZE	24U
#define RELA_SIZE	24U
#define DYN_SIZE	16U

/* The relocation types of riscv64 the dynamic outputs use. */
#define R_64		2U
#define R_RELATIVE	3U
#define R_JUMP_SLOT	5U
#define R_DTPMOD64	7U
#define R_DTPREL64	9U
#define R_TPREL64	11U

/* The dynamic table tags the tests read. */
#define T_FLAGS		30
#define DF_STATIC_TLS	0x10U

/* The instruction words of the sites, from the formats of [RVISA]: each is written out as the sum of its fields. */
#define W_NOP		0x00000013U	/* addi x0, x0, 0 */
#define W_BEQ		0x00B50063U	/* beq a0, a1, 0: rs2 11 << 20, rs1 10 << 15, opcode 0x63 */
#define W_JAL		0x000000EFU	/* jal ra, 0: rd 1 << 7, opcode 0x6f */
#define W_AUIPC_RA	0x00000097U	/* auipc ra, 0 */
#define W_JALR_RA	0x000080E7U	/* jalr ra, 0(ra): rs1 1 << 15, rd 1 << 7, opcode 0x67 */
#define W_AUIPC_A0	0x00000517U	/* auipc a0, 0: rd 10 << 7, opcode 0x17 */
#define W_LW_A0		0x00052503U	/* lw a0, 0(a0): funct3 2 << 12, rs1 10 << 15, rd 10 << 7, opcode 0x03 */
#define W_LD_A0		0x00053503U	/* ld a0, 0(a0): funct3 3 */
#define W_SW_A1_A0	0x00B52023U	/* sw a1, 0(a0): rs2 11 << 20, funct3 2 << 12, rs1 10 << 15, opcode 0x23 */
#define W_ADDI_A0	0x00050513U	/* addi a0, a0, 0 */
#define W_LUI_A0	0x00000537U	/* lui a0, 0 */
#define W_LUI_A5	0x000007B7U	/* lui a5, 0: rd 15 << 7, opcode 0x37 */
#define W_ADD_A5_TP	0x004787B3U	/* add a5, a5, tp: rs2 4 << 20, rs1 15 << 15, rd 15 << 7, opcode 0x33 */
#define W_AUIPC_A5	0x00000797U	/* auipc a5, 0: rd 15 << 7, opcode 0x17 */
#define W_LD_A5		0x0007B783U	/* ld a5, 0(a5): funct3 3 << 12, rs1 15 << 15, rd 15 << 7, opcode 0x03 */
#define W_LW_T0_A5	0x0007A283U	/* lw t0, 0(a5) */
#define W_SW_T0_A5	0x0057A023U	/* sw t0, 0(a5) */
#define H_C_BEQZ	0xC101U		/* c.beqz a0, 0: funct3 110, rs1' 2 << 7, opcode 01 */
#define H_C_J		0xA001U		/* c.j 0: funct3 101, opcode 01 */

/*
 * The output file of the links of this program (one at a time) and the shared object file some of them read.
 */
static char output_path[256];
static char shared_path[256];

/*
 * The result of one link: its status, the diagnostics and the output file
 * as written (NULL when the link failed).
 */
struct linked {
	int status;
	unsigned char *bytes;
	size_t size;
	char message[TEXT_MAX];
};

/*
 * What the section header of one output section says.
 */
struct section_view {
	unsigned index;
	uint32_t type;
	uint64_t flags;
	uint64_t address;
	uint64_t offset;
	uint64_t size;
	uint64_t align;
	uint64_t entsize;
};

/*
 * What one program header says.
 */
struct segment_view {
	uint32_t type;
	uint64_t vaddr;
	uint64_t filesz;
	uint64_t memsz;
	uint64_t align;
};

/*
 * What one entry of .dynsym says.
 */
struct symbol_view {
	uint32_t name;
	unsigned info;
	unsigned shndx;
};

/*
 * What one relocation entry says.
 */
struct rela_view {
	uint64_t offset;
	uint32_t type;
	uint32_t symbol;
	int64_t addend;
};

/*
 * One symbol of a hand-made shared object.
 */
struct shared_symbol {
	const char *name;
	unsigned info;
	unsigned shndx;
	uint64_t value;
	uint64_t size;
};

/*
 * One section of a hand-made ELF image.
 */
struct raw_section {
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

/*
 * One relocation applied alone: where it is, what it names and the bytes around it.
 *
 * The code section has the entry symbol at 0, a nop there, and the words of the site
 * (width 2 is one halfword, 4 one word, 8 two words).  The target is an offset in the code
 * section, or an absolute value.
 */
struct single {
	uint32_t type;
	size_t text_size;
	uint64_t site;
	unsigned width;
	uint32_t word0;
	uint32_t word1;
	uint64_t target;
	int absolute;
	int64_t addend;
};

/*
 * The code and data buffers the objects of the tests are built from; they are filled again for each object.
 */
static unsigned char text_buffer[TEXT_BIG];
static unsigned char data_buffer[0x1000];

/* Reads a little-endian number of size bytes; the reader's own, not the tools'. */
static uint64_t
le(
	const unsigned char *bytes,
	unsigned size)
{
	uint64_t value;
	unsigned index;

	/* The last byte is the most significant. */
	value = 0;
	for (index = size; index > 0; index--)
		value = (value << 8) | bytes[index - 1U];

	/* The number. */
	return value;
}

/* Writes a little-endian number of size bytes; the test's own. */
static void
put_le(
	unsigned char *bytes,
	uint64_t value,
	unsigned size)
{
	unsigned index;

	/* The least significant byte first. */
	for (index = 0; index < size; index++)
		bytes[index] = (unsigned char)((value >> (8U * index)) & 0xffU);
}

/* Starts a diagnostic sink in a temporary file. */
static FILE *
open_log(
	struct zc_diag *diag)
{
	FILE *log;

	/* The diagnostics go to a file so a test can read what was said. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(diag, "ld", log);

	/* The file. */
	return log;
}

/* Reads what a sink has collected into text, and leaves the sink at its end. */
static void
read_log(
	FILE *log,
	char *text,
	size_t size)
{
	size_t length;

	/* Rewinds to read, then goes back to the end so later messages are appended. */
	fflush(log);
	rewind(log);
	length = fread(text, 1, size - 1U, log);
	text[length] = '\0';
	fseek(log, 0, SEEK_END);
}

/* Tells whether text contains needle: 1 or 0. */
static int
contains(
	const char *text,
	const char *needle)
{
	/* The first position of the needle, if any. */
	if (strstr(text, needle) == NULL)
		return 0;

	/* Found. */
	return 1;
}

/* Counts the non-overlapping occurrences of needle in text. */
static unsigned
count_of(
	const char *text,
	const char *needle)
{
	const char *position;
	unsigned count;

	/* Each search starts after the occurrence before. */
	count = 0;
	position = strstr(text, needle);
	while (position != NULL) {
		count++;
		position = strstr(position + strlen(needle), needle);
	}

	/* The count. */
	return count;
}

/* Frees an object made by new_object. */
static void
free_object(
	struct zc_obj *object)
{
	/* The tables first, then the structure the test allocated. */
	zc_obj_free(object);
	free(object);
}

/* Makes an empty riscv64 object. */
static struct zc_obj *
new_object(void)
{
	struct zc_obj *object;

	/* The object model with the null section and symbol. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_riscv64);

	/* The object. */
	return object;
}

/* Adds a section with contents (none for NOBITS) and returns its index. */
static uint32_t
add_section(
	struct zc_obj *object,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	const unsigned char *bytes,
	size_t size)
{
	struct zc_obj_section *section;
	uint32_t index;

	/* The section's own record. */
	index = zc_obj_add_section(object, name, type, flags, align, 0);
	section = zc_obj_section_at(object, index);

	/* The contents, and the size a NOBITS section has without them. */
	if (type != ZC_SHT_NOBITS)
		zc_buf_append(&section->data, bytes, size);
	section->size = size;

	/* The section's number. */
	return index;
}

/* Adds the code section of size bytes, with a nop and the entry symbol at 0; the words of the site are in text_buffer. */
static uint32_t
add_text(
	struct zc_obj *object,
	size_t size)
{
	uint32_t text;

	/* The entry symbol names the nop. */
	put_le(text_buffer, W_NOP, 4);
	text = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, text_buffer, size);
	zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 0, 4);

	/* The section's number. */
	return text;
}

/* Adds a global symbol in a section and returns its index. */
static uint32_t
add_global(
	struct zc_obj *object,
	const char *name,
	unsigned type,
	uint32_t section,
	uint64_t value)
{
	uint32_t index;

	/* The symbol, with default visibility. */
	index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, type, section, value, 4);

	/* The symbol's index. */
	return index;
}

/* Adds a local label in a section and returns its index. */
static uint32_t
add_label(
	struct zc_obj *object,
	const char *name,
	uint32_t section,
	uint64_t value)
{
	uint32_t index;

	/* The symbol, local and without a type. */
	index = zc_obj_add_symbol(object, name, ZC_STB_LOCAL, ZC_STT_NOTYPE, section, value, 0);

	/* The symbol's index. */
	return index;
}

/* Adds an absolute symbol and returns its index. */
static uint32_t
add_absolute(
	struct zc_obj *object,
	const char *name,
	uint64_t value)
{
	uint32_t index;

	/* The symbol is defined in no section. */
	index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, value, 0);

	/* The symbol's index. */
	return index;
}

/* Makes a symbol hidden, so that it binds in a shared object. */
static void
make_hidden(
	struct zc_obj *object,
	uint32_t symbol)
{
	struct zc_obj_symbol *entry;

	/* The visibility is a field of the symbol. */
	entry = zc_obj_symbol_at(object, symbol);
	entry->visibility = ZC_STV_HIDDEN;
}

/* Writes the file of a hand-made shared object into the shared object path of the test. */
static void
write_file(
	const char *path,
	const unsigned char *bytes,
	size_t size)
{
	FILE *file;

	/* The whole file in one write. */
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	CHECK_U64(fwrite(bytes, 1, size, file), size);
	fclose(file);
}

/*
 * Builds an ELF64 shared object for riscv64 from hand-chosen sections and returns its size.
 * sections[0] is the null section; a .shstrtab is added after the last one.  Contents start
 * at offset 64, each on an 8-byte boundary, followed by the section header table.
 */
static size_t
build_shared(
	unsigned char *image,
	const struct raw_section *sections,
	unsigned count)
{
	unsigned char names[256];
	uint32_t name_offsets[8];
	uint64_t offsets[8];
	size_t names_length;
	size_t position;
	size_t table;
	size_t length;
	unsigned index;
	unsigned char *header;

	/* Starts from zeros, so every field not written below is 0. */
	memset(image, 0, TEXT_MAX);

	/* The section name table: a NUL, each name and its NUL, then ".shstrtab". */
	names[0] = 0;
	names_length = 1;
	name_offsets[0] = 0;
	for (index = 1; index < count; index++) {
		name_offsets[index] = (uint32_t)names_length;
		length = strlen(sections[index].name) + 1U;
		memcpy(names + names_length, sections[index].name, length);
		names_length += length;
	}
	name_offsets[count] = (uint32_t)names_length;
	memcpy(names + names_length, ".shstrtab", 10);
	names_length += 10U;

	/* The contents of each section, after the file header. */
	position = 64;
	offsets[0] = 0;
	for (index = 1; index < count; index++) {
		position = (position + 7U) & ~(size_t)7U;
		offsets[index] = position;
		memcpy(image + position, sections[index].data, (size_t)sections[index].size);
		position += (size_t)sections[index].size;
	}
	offsets[count] = position;
	memcpy(image + position, names, names_length);
	position += names_length;

	/* The header table, on an 8-byte boundary. */
	table = (position + 7U) & ~(size_t)7U;
	for (index = 1; index < count; index++) {
		header = image + table + (size_t)index * 64U;
		put_le(header + 0, name_offsets[index], 4);
		put_le(header + 4, sections[index].type, 4);
		put_le(header + 8, sections[index].flags, 8);
		put_le(header + 24, offsets[index], 8);
		put_le(header + 32, sections[index].size, 8);
		put_le(header + 40, sections[index].link, 4);
		put_le(header + 44, sections[index].info, 4);
		put_le(header + 48, sections[index].align, 8);
		put_le(header + 56, sections[index].entsize, 8);
	}
	header = image + table + (size_t)count * 64U;
	put_le(header + 0, name_offsets[count], 4);
	put_le(header + 4, ZC_SHT_STRTAB, 4);
	put_le(header + 24, offsets[count], 8);
	put_le(header + 32, names_length, 8);
	put_le(header + 48, 1, 8);

	/* The file header: ELF64, little endian, version 1, ET_DYN, RISC-V with the double-float ABI. */
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = 2;
	image[5] = 1;
	image[6] = 1;
	put_le(image + 16, ZC_ET_DYN, 2);
	put_le(image + 18, ZC_EM_RISCV, 2);
	put_le(image + 20, 1, 4);
	put_le(image + 36, ZC_EF_RISCV_FLOAT_ABI_DOUBLE, 4);
	put_le(image + 40, table, 8);
	put_le(image + 52, 64, 2);
	put_le(image + 58, 64, 2);
	put_le(image + 60, count + 1U, 2);
	put_le(image + 62, count, 2);

	/* Succeeded: the size of the image. */
	return table + ((size_t)count + 1U) * 64U;
}

/* Writes a shared object with the soname and the dynamic symbols into the shared object path; the file is the input of the links that name it. */
static void
make_shared(
	const char *soname,
	const struct shared_symbol *symbols,
	unsigned count)
{
	unsigned char image[TEXT_MAX];
	unsigned char dynstr[512];
	unsigned char dynsym[24 * 16];
	unsigned char dynamic[32];
	struct raw_section sections[4];
	size_t length;
	size_t size;
	unsigned index;
	unsigned char *entry;

	/* The strings: the soname, then each symbol's name. */
	CHECK(count < 16);
	memset(dynstr, 0, sizeof(dynstr));
	length = 1;
	strcpy((char *)dynstr + length, soname);
	length += strlen(soname) + 1U;
	memset(dynsym, 0, sizeof(dynsym));
	for (index = 0; index < count; index++) {
		entry = dynsym + (index + 1U) * 24U;
		put_le(entry + 0, length, 4);
		entry[4] = (unsigned char)symbols[index].info;
		put_le(entry + 6, symbols[index].shndx, 2);
		put_le(entry + 8, symbols[index].value, 8);
		put_le(entry + 16, symbols[index].size, 8);
		strcpy((char *)dynstr + length, symbols[index].name);
		length += strlen(symbols[index].name) + 1U;
	}

	/* The dynamic section: DT_SONAME at offset 1, then the end mark. */
	memset(dynamic, 0, sizeof(dynamic));
	put_le(dynamic + 0, 14, 8);
	put_le(dynamic + 8, 1, 8);

	/* Index 1 is .dynsym, 2 .dynstr and 3 .dynamic. */
	memset(sections, 0, sizeof(sections));
	sections[1].name = ".dynsym";
	sections[1].type = ZC_SHT_DYNSYM;
	sections[1].flags = ZC_SHF_ALLOC;
	sections[1].link = 2;
	sections[1].info = 1;
	sections[1].align = 8;
	sections[1].entsize = 24;
	sections[1].data = dynsym;
	sections[1].size = (uint64_t)(count + 1U) * 24U;
	sections[2].name = ".dynstr";
	sections[2].type = ZC_SHT_STRTAB;
	sections[2].flags = ZC_SHF_ALLOC;
	sections[2].align = 1;
	sections[2].data = dynstr;
	sections[2].size = length;
	sections[3].name = ".dynamic";
	sections[3].type = ZC_SHT_DYNAMIC;
	sections[3].flags = ZC_SHF_ALLOC | ZC_SHF_WRITE;
	sections[3].link = 2;
	sections[3].align = 8;
	sections[3].entsize = 16;
	sections[3].data = dynamic;
	sections[3].size = 32;

	/* The file. */
	size = build_shared(image, sections, 4);
	write_file(shared_path, image, size);
}

/* Links in-memory objects and an optional shared object file as the kind asks and reads the output back. */
static void
link_inputs(
	struct linked *result,
	enum lk_output_kind kind,
	struct zc_obj **objects,
	size_t count,
	int with_shared)
{
	struct lk_input inputs[4];
	struct zc_diag diag;
	struct lk_options options;
	FILE *log;
	FILE *file;
	long length;
	size_t index;
	size_t total;

	/* The options of the link; a shared object has no entry. */
	lk_options_init(&options, &zc_target_riscv64);
	options.kind = kind;
	options.output = output_path;
	if (kind == LK_OUTPUT_SHARED)
		options.entry = NULL;

	/* The objects in the order given, then the shared object. */
	CHECK(count < 4);
	memset(inputs, 0, sizeof(inputs));
	for (index = 0; index < count; index++) {
		inputs[index].object = objects[index];
		inputs[index].name = "a.o";
	}
	total = count;
	if (with_shared != 0) {
		inputs[total].path = shared_path;
		total++;
	}

	/* No leftover from an earlier link can be mistaken for this one's output. */
	remove(output_path);

	/* Runs the link. */
	memset(result, 0, sizeof(*result));
	log = open_log(&diag);
	result->status = lk_link(&options, inputs, total, &diag);
	read_log(log, result->message, sizeof(result->message));
	fclose(log);
	if (result->status != 0 && getenv("LDRV_VERBOSE") != NULL)
		fprintf(stderr, "link failed: %s\n", result->message);

	/* A link that failed wrote nothing. */
	file = fopen(output_path, "rb");
	if (result->status != 0) {
		CHECK(file == NULL);
		if (file != NULL)
			fclose(file);
		return;
	}

	/* A link that worked wrote the file; read it. */
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	fseek(file, 0, SEEK_SET);
	result->size = (size_t)length;
	result->bytes = zc_xmalloc(result->size);
	CHECK_U64(fread(result->bytes, 1, result->size, file), result->size);
	fclose(file);
	remove(output_path);
}

/* Links one object as a static executable. */
static void
link_static(
	struct linked *result,
	struct zc_obj *object)
{
	/* The object is the only input. */
	link_inputs(result, LK_OUTPUT_EXEC, &object, 1, 0);
}

/* Frees what link_inputs read. */
static void
release(
	struct linked *result)
{
	/* The bytes of the output file, if there were any. */
	free(result->bytes);
	result->bytes = NULL;
}

/* Finds an output section by name through the section header table: 1 when found. */
static int
find_section(
	const struct linked *result,
	const char *name,
	struct section_view *view)
{
	const unsigned char *header;
	const unsigned char *names;
	uint64_t table;
	unsigned count;
	unsigned names_index;
	unsigned index;
	int difference;

	/* e_shoff at 0x28, e_shnum at 0x3c, e_shstrndx at 0x3e; each header is 64 bytes. */
	table = le(result->bytes + 0x28, 8);
	count = (unsigned)le(result->bytes + 0x3c, 2);
	names_index = (unsigned)le(result->bytes + 0x3e, 2);
	CHECK(table + (uint64_t)count * 64U <= result->size);
	names = result->bytes + le(result->bytes + table + (uint64_t)names_index * 64U + 0x18, 8);

	/* Looks at each section's name. */
	for (index = 1; index < count; index++) {
		header = result->bytes + table + (uint64_t)index * 64U;
		difference = strcmp((const char *)names + le(header, 4), name);
		if (difference != 0)
			continue;
		view->index = index;
		view->type = (uint32_t)le(header + 4, 4);
		view->flags = le(header + 8, 8);
		view->address = le(header + 0x10, 8);
		view->offset = le(header + 0x18, 8);
		view->size = le(header + 0x20, 8);
		view->align = le(header + 0x30, 8);
		view->entsize = le(header + 0x38, 8);
		return 1;
	}

	/* No section of that name. */
	return 0;
}

/* Looks up a section that must exist. */
static struct section_view
need_section(
	const struct linked *result,
	const char *name)
{
	struct section_view view;
	int found;

	/* The section. */
	memset(&view, 0, sizeof(view));
	found = find_section(result, name, &view);
	CHECK(found == 1);

	/* Its header. */
	return view;
}

/* Finds a program header of a type: 1 when found. */
static int
find_segment(
	const struct linked *result,
	uint32_t type,
	struct segment_view *view)
{
	const unsigned char *header;
	uint64_t table;
	uint32_t header_type;
	unsigned count;
	unsigned index;

	/* e_phoff at 0x20, e_phnum at 0x38; each header is 56 bytes. */
	table = le(result->bytes + 0x20, 8);
	count = (unsigned)le(result->bytes + 0x38, 2);
	CHECK(table + (uint64_t)count * 56U <= result->size);

	/* Looks at each header's type. */
	for (index = 0; index < count; index++) {
		header = result->bytes + table + (uint64_t)index * 56U;
		header_type = (uint32_t)le(header, 4);
		if (header_type != type)
			continue;
		view->type = type;
		view->vaddr = le(header + 0x10, 8);
		view->filesz = le(header + 0x20, 8);
		view->memsz = le(header + 0x28, 8);
		view->align = le(header + 0x30, 8);
		return 1;
	}

	/* No such program header. */
	return 0;
}

/* Finds a symbol of the output's .symtab by name: 1 when found. */
static int
find_symbol(
	const struct linked *result,
	const char *name,
	uint64_t *value)
{
	struct section_view symtab;
	struct section_view strtab;
	const unsigned char *entry;
	const char *names;
	uint64_t position;
	int difference;
	int found;

	/* The table and its strings. */
	found = find_section(result, ".symtab", &symtab);
	if (found == 0)
		return 0;
	found = find_section(result, ".strtab", &strtab);
	if (found == 0)
		return 0;
	names = (const char *)result->bytes + strtab.offset;

	/* Each entry is 24 bytes: name (4), info, other, shndx (2), value (8), size (8). */
	for (position = 24; position < symtab.size; position += 24) {
		entry = result->bytes + symtab.offset + position;
		difference = strcmp(names + le(entry, 4), name);
		if (difference != 0)
			continue;
		*value = le(entry + 8, 8);
		return 1;
	}

	/* No such symbol. */
	return 0;
}

/* Looks up a symbol that must exist. */
static uint64_t
need_symbol(
	const struct linked *result,
	const char *name)
{
	uint64_t value;
	int found;

	/* The symbol's value (its address in an executable). */
	value = 0;
	found = find_symbol(result, name, &value);
	CHECK(found == 1);

	/* The address. */
	return value;
}

/* Returns the output file's bytes that show at an address of an allocated section with contents; the address must be inside one. */
static const unsigned char *
bytes_at(
	const struct linked *result,
	uint64_t address)
{
	const unsigned char *header;
	uint64_t table;
	uint64_t section_address;
	uint64_t section_size;
	uint64_t section_flags;
	uint64_t section_type;
	unsigned count;
	unsigned index;

	/* Looks for an allocated section that holds the address. */
	table = le(result->bytes + 0x28, 8);
	count = (unsigned)le(result->bytes + 0x3c, 2);
	for (index = 1; index < count; index++) {
		header = result->bytes + table + (uint64_t)index * 64U;
		section_flags = le(header + 8, 8);
		section_type = le(header + 4, 4);
		if ((section_flags & 2U) == 0)
			continue;
		if (section_type == 8U)
			continue;
		section_address = le(header + 0x10, 8);
		section_size = le(header + 0x20, 8);
		if (address < section_address || address - section_address >= section_size)
			continue;

		/* The offset in the file follows the offset in the section. */
		return result->bytes + le(header + 0x18, 8) + (address - section_address);
	}

	/* The test asked for an address that has no bytes. */
	CHECK(0);
	return result->bytes;
}

/* Reads the little-endian word of size bytes at an address of the output. */
static uint64_t
word_at(
	const struct linked *result,
	uint64_t address,
	unsigned size)
{
	/* The bytes of the section that holds the address. */
	return le(bytes_at(result, address), size);
}

/* Returns the string at an offset of a string table section. */
static const char *
string_at(
	const struct linked *result,
	const struct section_view *table,
	uint64_t offset)
{
	/* The offset must be inside the table. */
	CHECK(offset < table->size);
	return (const char *)result->bytes + table->offset + offset;
}

/* Reads one entry of .dynsym. */
static void
dynsym_entry(
	const struct linked *result,
	unsigned index,
	struct symbol_view *view)
{
	struct section_view dynsym;
	const unsigned char *entry;

	/* The entry's fields in the order of the gABI's symbol table entry. */
	dynsym = need_section(result, ".dynsym");
	CHECK((uint64_t)(index + 1U) * SYM_SIZE <= dynsym.size);
	entry = result->bytes + dynsym.offset + (uint64_t)index * SYM_SIZE;
	view->name = (uint32_t)le(entry, 4);
	view->info = entry[4];
	view->shndx = (unsigned)le(entry + 6, 2);
}

/* Returns the name of the dynamic symbol at an index. */
static const char *
dynsym_name(
	const struct linked *result,
	unsigned index)
{
	struct section_view dynstr;
	struct symbol_view view;

	/* The entry names itself in .dynstr. */
	dynstr = need_section(result, ".dynstr");
	dynsym_entry(result, index, &view);

	/* The name. */
	return string_at(result, &dynstr, view.name);
}

/* Returns the number of entries of a relocation section, 0 when the output has no such section. */
static unsigned
rela_count(
	const struct linked *result,
	const char *name)
{
	struct section_view section;
	int found;

	/* The size over the entry size. */
	found = find_section(result, name, &section);
	if (found == 0)
		return 0;
	CHECK_U64(section.size % RELA_SIZE, 0);
	CHECK_U64(section.entsize, RELA_SIZE);
	return (unsigned)(section.size / RELA_SIZE);
}

/* Reads one entry of a relocation section. */
static void
rela_entry(
	const struct linked *result,
	const char *name,
	unsigned index,
	struct rela_view *view)
{
	struct section_view section;
	const unsigned char *entry;
	uint64_t info;

	/* r_offset, r_info (symbol in the upper half, type in the lower) and r_addend. */
	section = need_section(result, name);
	CHECK((uint64_t)(index + 1U) * RELA_SIZE <= section.size);
	entry = result->bytes + section.offset + (uint64_t)index * RELA_SIZE;
	info = le(entry + 8, 8);
	view->offset = le(entry, 8);
	view->type = (uint32_t)(info & 0xffffffffU);
	view->symbol = (uint32_t)(info >> 32);
	view->addend = (int64_t)le(entry + 16, 8);
}

/* Finds the relocation of a relocation section that applies at an address: 1 when found. */
static int
rela_at(
	const struct linked *result,
	const char *name,
	uint64_t address,
	struct rela_view *view)
{
	unsigned count;
	unsigned index;

	/* Looks at each entry's place. */
	count = rela_count(result, name);
	for (index = 0; index < count; index++) {
		rela_entry(result, name, index, view);
		if (view->offset == address)
			return 1;
	}

	/* No relocation there. */
	return 0;
}

/* Returns the value of the first dynamic entry with a tag: 1 when there is one. */
static int
dynamic_find(
	const struct linked *result,
	int64_t tag,
	uint64_t *value)
{
	struct section_view dynamic;
	const unsigned char *entry;
	int64_t entry_tag;
	unsigned count;
	unsigned index;

	/* Each entry is a tag and a value of 8 bytes each. */
	dynamic = need_section(result, ".dynamic");
	count = (unsigned)(dynamic.size / DYN_SIZE);
	for (index = 0; index < count; index++) {
		entry = result->bytes + dynamic.offset + (uint64_t)index * DYN_SIZE;
		entry_tag = (int64_t)le(entry, 8);
		if (entry_tag != tag)
			continue;
		*value = le(entry + 8, 8);
		return 1;
	}

	/* No such tag. */
	return 0;
}

/* Takes apart one instruction word with the independent decoder; the word must be a real instruction. */
static void
decode_word(
	uint32_t word,
	struct rvdec_inst *inst)
{
	int status;

	/* The decoder knows every instruction the tests write. */
	status = rvdec_decode(word, inst);
	CHECK_I64(status, 0);
}

/* The value an auipc or lui puts in the register above the low 12 bits: imm20 << 12 as a signed 32-bit number. */
static int64_t
upper_value(
	uint32_t word)
{
	struct rvdec_inst inst;
	uint32_t imm20;

	/* The immediate is the second operand. */
	memset(&inst, 0, sizeof(inst));
	decode_word(word, &inst);
	imm20 = (uint32_t)inst.op[1].expr.value;

	/* The upper 20 bits, sign-extended from bit 31. */
	return (int64_t)(int32_t)(imm20 << 12);
}

/* The signed 12-bit offset of an I-type or S-type instruction (addi, a load, jalr, a store). */
static int64_t
lower_value(
	uint32_t word)
{
	struct rvdec_inst inst;

	/* An add-immediate has the immediate third; a load, a store and jalr have it in their memory operand. */
	memset(&inst, 0, sizeof(inst));
	decode_word(word, &inst);
	if (inst.operand_count == 3)
		return inst.op[2].expr.value;

	/* The memory operand's offset. */
	return inst.op[1].expr.value;
}

/* The address an auipc-like pair reaches from the auipc's place: place + upper + lower. */
static uint64_t
pair_target(
	uint64_t place,
	uint32_t first,
	uint32_t second)
{
	int64_t upper;
	int64_t lower;

	/* The two parts the decoder reads. */
	upper = upper_value(first);
	lower = lower_value(second);

	/* The address. */
	return place + (uint64_t)upper + (uint64_t)lower;
}

/* The upper part of a 32-bit split value, floor((value + 0x800) / 4096); a different arithmetic from the linker's: a bias that keeps the numerator positive. */
static int64_t
reference_hi(
	int64_t value)
{
	int64_t biased;

	/* 2^40 keeps value + 0x800 positive for every value the tests use; the shift is exact then. */
	biased = value + 0x800 + (((int64_t)1) << 40);

	/* The upper part: the quotient less the bias's share (2^40 / 2^12 = 2^28). */
	return (biased >> 12) - (((int64_t)1) << 28);
}

/* The lower part of a split value: what the upper part leaves. */
static int64_t
reference_lo(
	int64_t value)
{
	/* From -2048 to 2047. */
	return value - reference_hi(value) * 4096;
}

/*
 * Spreads the bits of a number into the bit positions a format names: the
 * destination bits top, top - 1, ... take bit sources[0], sources[1], ... of
 * value.  The tables below are the field lists of [RVISA] written as lists
 * (imm[12|10:5] and so on), so this builds an immediate field from the
 * manual's own notation.
 */
static uint32_t
spread(
	uint32_t value,
	const int *sources,
	unsigned count,
	unsigned top)
{
	uint32_t result;
	unsigned index;

	/* One destination bit for each source bit named. */
	result = 0;
	for (index = 0; index < count; index++) {
		if (((value >> sources[index]) & 1U) != 0)
			result |= (uint32_t)1 << (top - index);
	}

	/* The bits placed. */
	return result;
}

/* The words a PLT entry holds, written from the instruction formats: auipc t3, hi; ld t3, lo(t3); jalr t1, 0(t3); nop. */
static void
reference_plt(
	uint64_t entry_address,
	uint64_t slot_address,
	uint32_t *words)
{
	int64_t distance;
	uint32_t hi;
	uint32_t lo;

	/* The slot's distance from the entry, split in two parts. */
	distance = (int64_t)(slot_address - entry_address);
	hi = (uint32_t)((uint64_t)reference_hi(distance) & 0xfffffU);
	lo = (uint32_t)((uint64_t)reference_lo(distance) & 0xfffU);

	/* auipc t3: rd 28 << 7, opcode 0x17; ld t3: funct3 3 << 12, rs1 28 << 15, rd 28 << 7, opcode 0x03; jalr t1: rs1 28 << 15, rd 6 << 7, opcode 0x67. */
	words[0] = (hi << 12) | (28U << 7) | 0x17U;
	words[1] = (lo << 20) | (28U << 15) | (3U << 12) | (28U << 7) | 0x03U;
	words[2] = (28U << 15) | (6U << 7) | 0x67U;
	words[3] = W_NOP;
}

/* Links an object that holds one relocation, as the description says, and reports the status. */
static int
link_single(
	struct linked *result,
	const struct single *spec)
{
	struct zc_obj *object;
	uint32_t text;
	uint32_t target;

	/* The code section: the nop, the site's words and the target symbol. */
	CHECK(spec->text_size <= TEXT_BIG);
	memset(text_buffer, 0, spec->text_size);
	object = new_object();
	if (spec->width == 2) {
		put_le(text_buffer + spec->site, spec->word0, 2);
	} else {
		put_le(text_buffer + spec->site, spec->word0, 4);
		if (spec->width == 8)
			put_le(text_buffer + spec->site + 4, spec->word1, 4);
	}
	text = add_text(object, spec->text_size);
	if (spec->absolute != 0)
		target = add_absolute(object, "target", spec->target);
	else
		target = add_global(object, "target", ZC_STT_FUNC, text, spec->target);

	/* The relocation at the site. */
	zc_obj_add_reloc(object, text, spec->site, spec->type, target, spec->addend);

	/* The link, as a static executable. */
	link_static(result, object);
	free_object(object);

	/* The status. */
	return result->status;
}

/*
 * R_RISCV_BRANCH and R_RISCV_JAL: S + A - P in the B and J formats ([RVPSABI] Table 9; [RVISA]
 * 20240411, B-type: imm[12|10:5] in bits 31 to 25, imm[4:1|11] in bits 11 to 7, J-type:
 * imm[20|10:1|11|19:12] in bits 31 to 12).
 *
 * The target is in the code section, so the distance is the difference of two offsets and each
 * expected word is a constant worked out from the bit placement.  The offsets of the immediates
 * are shown in each case: +0x200 puts bit 9 in imm[10:5] (0x10 << 25 = 0x20000000), -8 is
 * 1_1111_1111_1000 (imm[12], imm[11], imm[10:5] all 1, imm[4:1] = 1100), and so on.
 */
static void
test_ldrv_branch_jal(void)
{
	static const struct {
		uint32_t type;
		uint32_t word;
		uint64_t site;
		uint64_t target;
		int64_t addend;
		uint32_t expected;
	} cases[] = {
		/* beq at 0x10 to 0x210 (+0x200): imm[10:5] = 0x10 -> 0x20000000. */
		{ ZC_R_RISCV_BRANCH, W_BEQ, 0x10, 0x210, 0, 0x20B50063U },
		/* beq at 8 to 0 (-8): imm[12] 0x80000000, imm[10:5] 0x7e000000, imm[4:1] 0xc << 8, imm[11] 0x80. */
		{ ZC_R_RISCV_BRANCH, W_BEQ, 0x8, 0x0, 0, 0xFEB50CE3U },
		/* The largest forward distance, +4094: imm[11] 0x80, imm[10:5] 0x7e000000, imm[4:1] 0xf << 8. */
		{ ZC_R_RISCV_BRANCH, W_BEQ, 0x20, 0x101E, 0, 0x7EB50FE3U },
		/* The largest backward distance, -4096: only imm[12]. */
		{ ZC_R_RISCV_BRANCH, W_BEQ, 0x1100, 0x100, 0, 0x80B50063U },
		/* The addend counts: S + 0x20 - 0x30 = -0x10: imm[12], imm[11], imm[10:5] set, imm[4:1] = 1000. */
		{ ZC_R_RISCV_BRANCH, W_BEQ, 0x30, 0x0, 0x20, 0xFEB508E3U },
		/* +2: imm[1] is imm[4:1] bit 0, bit 8. */
		{ ZC_R_RISCV_BRANCH, W_BEQ, 0x40, 0x42, 0, 0x00B50163U },
		/* +0x800: imm[11] is bit 7. */
		{ ZC_R_RISCV_BRANCH, W_BEQ, 0x40, 0x840, 0, 0x00B500E3U },
		/* jal at 0x40 to 0x840 (+0x800): imm[11] is bit 20. */
		{ ZC_R_RISCV_JAL, W_JAL, 0x40, 0x840, 0, 0x001000EFU },
		/* jal at 4 to 0 (-4): imm[20], imm[10:1] = 0x3fe, imm[11], imm[19:12] = 0xff. */
		{ ZC_R_RISCV_JAL, W_JAL, 0x4, 0x0, 0, 0xFFDFF0EFU },
		/* +2: imm[1] is bit 21. */
		{ ZC_R_RISCV_JAL, W_JAL, 0x40, 0x42, 0, 0x002000EFU },
		/* +0x1000: imm[12] is bit 12. */
		{ ZC_R_RISCV_JAL, W_JAL, 0x40, 0x1040, 0, 0x000010EFU },
		/* The addend counts: S + 0x100 - 0x40 = +0xc0, so imm[10:1] = 0x60, which is 0x60 << 21. */
		{ ZC_R_RISCV_JAL, W_JAL, 0x40, 0x0, 0x100, 0x0C0000EFU }
	};
	static const int b_upper[7] = { 12, 10, 9, 8, 7, 6, 5 };
	static const int b_lower[5] = { 4, 3, 2, 1, 11 };
	static const int j_fields[20] = { 20, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 11, 19, 18, 17, 16, 15, 14, 13, 12 };
	struct linked result;
	struct single spec;
	struct section_view text;
	struct rvdec_inst inst;
	size_t index;
	uint32_t word;
	uint32_t expected;
	int64_t offset;
	int status;

	/* Each case is a link of one object with one relocation. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		memset(&spec, 0, sizeof(spec));
		spec.type = cases[index].type;
		spec.text_size = TEXT_SMALL;
		spec.site = cases[index].site;
		spec.width = 4;
		spec.word0 = cases[index].word;
		spec.target = cases[index].target;
		spec.addend = cases[index].addend;
		status = link_single(&result, &spec);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;
		text = need_section(&result, ".text");
		word = (uint32_t)word_at(&result, text.address + cases[index].site, 4);
		CHECK_U64(word, cases[index].expected);
		release(&result);
	}

	/* The far jumps need a code section a little over 1 MiB: the largest forward and backward distances. */
	memset(&spec, 0, sizeof(spec));
	spec.type = ZC_R_RISCV_JAL;
	spec.text_size = TEXT_BIG;
	spec.width = 4;
	spec.word0 = W_JAL;

	/* +0xffffe: imm[20] 0, imm[10:1] all 1 (0x3ff << 21), imm[11] bit 20, imm[19:12] all 1: 0x7ffff0ef. */
	spec.site = 0x10;
	spec.target = 0x10 + 0xFFFFE;
	status = link_single(&result, &spec);
	CHECK_I64(status, 0);
	if (status == 0) {
		text = need_section(&result, ".text");
		CHECK_U64(word_at(&result, text.address + 0x10, 4), 0x7FFFF0EFU);
		release(&result);
	}

	/* -0x100000: only imm[20], bit 31. */
	spec.site = 0x100010;
	spec.target = 0x10;
	status = link_single(&result, &spec);
	CHECK_I64(status, 0);
	if (status == 0) {
		text = need_section(&result, ".text");
		CHECK_U64(word_at(&result, text.address + 0x100010, 4), 0x800000EFU);
		release(&result);
	}

	/* One more than the largest forward distance (even, but out of the 21 bits) and one beyond the smallest are errors, with no file. */
	spec.site = 0x10;
	spec.target = 0x10 + 0x100000;
	status = link_single(&result, &spec);
	CHECK_I64(status, -1);
	CHECK(contains(result.message, "out of range"));
	CHECK(contains(result.message, "(.text+0x10)"));
	spec.site = 0x100010;
	spec.target = 0xE;
	status = link_single(&result, &spec);
	CHECK_I64(status, -1);
	CHECK(contains(result.message, "out of range"));

	/* The branch has 13 bits: +4096 and -4098 are errors, and so is an odd distance. */
	memset(&spec, 0, sizeof(spec));
	spec.type = ZC_R_RISCV_BRANCH;
	spec.text_size = TEXT_SMALL;
	spec.width = 4;
	spec.word0 = W_BEQ;
	spec.site = 0x20;
	spec.target = 0x20 + 4096;
	status = link_single(&result, &spec);
	CHECK_I64(status, -1);
	CHECK(contains(result.message, "out of range"));
	spec.site = 0x1100;
	spec.target = 0x1100 - 4098;
	status = link_single(&result, &spec);
	CHECK_I64(status, -1);
	CHECK(contains(result.message, "out of range"));
	spec.site = 0x20;
	spec.target = 0x101;
	status = link_single(&result, &spec);
	CHECK_I64(status, -1);
	CHECK(contains(result.message, "out of range"));

	/* The helpers, over every distance the formats can hold: the word keeps its own fields and the independent decoder reads the distance back. */
	for (offset = -4096; offset <= 4094; offset += 2) {
		word = W_BEQ;
		status = rv_put_b(&word, offset);
		CHECK_I64(status, 0);
		expected = W_BEQ | spread((uint32_t)offset, b_upper, 7, 31) | spread((uint32_t)offset, b_lower, 5, 11);
		CHECK_U64(word, expected);
		decode_word(word, &inst);
		CHECK_I64(inst.op[2].expr.value, offset);
	}

	/* Every even jump distance from -1 MiB to 1 MiB - 2, and the decoder reads each back. */
	for (offset = -1048576; offset <= 1048574; offset += 2) {
		word = W_JAL;
		status = rv_put_j(&word, offset);
		CHECK_I64(status, 0);
		expected = W_JAL | spread((uint32_t)offset, j_fields, 20, 31);
		CHECK_U64(word, expected);
		decode_word(word, &inst);
		CHECK_I64(inst.op[1].expr.value, offset);
	}

	/* A distance outside the range or odd is refused, and leaves the word alone. */
	word = 0x12345678U;
	status = rv_put_b(&word, 4096);
	CHECK_I64(status, -1);
	status = rv_put_b(&word, -4098);
	CHECK_I64(status, -1);
	status = rv_put_b(&word, 3);
	CHECK_I64(status, -1);
	status = rv_put_j(&word, 1048576);
	CHECK_I64(status, -1);
	status = rv_put_j(&word, -1048578);
	CHECK_I64(status, -1);
	status = rv_put_j(&word, 5);
	CHECK_I64(status, -1);
	CHECK_U64(word, 0x12345678U);
}

/*
 * R_RISCV_RVC_BRANCH and R_RISCV_RVC_JUMP: S + A - P in the compressed CB and CJ formats
 * ([RVISA] 20240411, "Compressed Instruction Formats": CB offset[8|4:3] in bits 12 to 10 and
 * offset[7:6|2:1|5] in bits 6 to 2, CJ offset[11|4|9:8|10|6|7|3:1|5] in bits 12 to 2).
 *
 * The halfwords are written by hand: c.beqz a0, 0 is funct3 110, rs1' 2 << 7 and opcode 01 (0xc101),
 * c.j 0 is funct3 101 and opcode 01 (0xa001).  c.j +8 sets offset[3], which is bit 5 (0x20), so
 * 0xa021; c.j -2 sets every offset bit, which is bits 12 to 2 (0x1ffc), so 0xbffd; c.beqz +8
 * sets offset[3], which is bit 10 (0x400), so 0xc501; c.beqz -2 sets offset[8] (0x1000),
 * offset[4:3] (0xc00), offset[7:6] (0x60), offset[2:1] (0x18) and offset[5] (0x4), so 0xdd7d.
 */
static void
test_ldrv_rvc_branch_jump(void)
{
	static const struct {
		uint32_t type;
		uint32_t half;
		uint64_t site;
		uint64_t target;
		int64_t addend;
		uint32_t expected;
	} cases[] = {
		{ ZC_R_RISCV_RVC_BRANCH, H_C_BEQZ, 0x10, 0x18, 0, 0xC501U },
		{ ZC_R_RISCV_RVC_BRANCH, H_C_BEQZ, 0x20, 0x1E, 0, 0xDD7DU },
		/* +254: offset[7:6] 0x60, offset[5] 0x4, offset[4:3] 0xc00, offset[2:1] 0x18. */
		{ ZC_R_RISCV_RVC_BRANCH, H_C_BEQZ, 0x20, 0x11E, 0, 0xCD7DU },
		/* -256: only offset[8]. */
		{ ZC_R_RISCV_RVC_BRANCH, H_C_BEQZ, 0x120, 0x20, 0, 0xD101U },
		/* The addend counts: 0x20 + 0x10 - 0x20 = +0x10, offset[4] is bit 11. */
		{ ZC_R_RISCV_RVC_BRANCH, H_C_BEQZ, 0x20, 0x20, 0x10, 0xC901U },
		{ ZC_R_RISCV_RVC_JUMP, H_C_J, 0x10, 0x18, 0, 0xA021U },
		{ ZC_R_RISCV_RVC_JUMP, H_C_J, 0x20, 0x1E, 0, 0xBFFDU },
		/* +2046: every offset bit but offset[11] and offset[0]: bits 11 to 2 = 0xffc. */
		{ ZC_R_RISCV_RVC_JUMP, H_C_J, 0x10, 0x80E, 0, 0xAFFDU },
		/* -2048: only offset[11], bit 12. */
		{ ZC_R_RISCV_RVC_JUMP, H_C_J, 0x810, 0x10, 0, 0xB001U }
	};
	static const struct {
		uint32_t type;
		uint32_t half;
		uint64_t site;
		uint64_t target;
	} bad[] = {
		/* +256 and -258 do not fit 9 signed bits; +2048 and -2050 do not fit 12. */
		{ ZC_R_RISCV_RVC_BRANCH, H_C_BEQZ, 0x20, 0x120 },
		{ ZC_R_RISCV_RVC_BRANCH, H_C_BEQZ, 0x120, 0x1E },
		{ ZC_R_RISCV_RVC_JUMP, H_C_J, 0x10, 0x810 },
		{ ZC_R_RISCV_RVC_JUMP, H_C_J, 0x812, 0x10 },
		/* An odd distance cannot be made by a compressed instruction. */
		{ ZC_R_RISCV_RVC_BRANCH, H_C_BEQZ, 0x20, 0x41 },
		{ ZC_R_RISCV_RVC_JUMP, H_C_J, 0x20, 0x41 }
	};
	static const int cb_upper[3] = { 8, 4, 3 };
	static const int cb_lower[5] = { 7, 6, 2, 1, 5 };
	static const int cj_fields[11] = { 11, 4, 9, 8, 10, 6, 7, 3, 2, 1, 5 };
	struct linked result;
	struct single spec;
	struct section_view text;
	size_t index;
	uint16_t half;
	uint32_t expected;
	int64_t offset;
	int status;

	/* Each case is a link of one object with one relocation. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		memset(&spec, 0, sizeof(spec));
		spec.type = cases[index].type;
		spec.text_size = TEXT_SMALL;
		spec.site = cases[index].site;
		spec.width = 2;
		spec.word0 = cases[index].half;
		spec.target = cases[index].target;
		spec.addend = cases[index].addend;
		status = link_single(&result, &spec);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;
		text = need_section(&result, ".text");
		CHECK_U64(word_at(&result, text.address + cases[index].site, 2), cases[index].expected);
		release(&result);
	}

	/* A distance that does not fit, or is odd, is an error and writes no file. */
	for (index = 0;
	     index < ZC_COUNTOF(bad);
	     index++) {
		memset(&spec, 0, sizeof(spec));
		spec.type = bad[index].type;
		spec.text_size = TEXT_SMALL;
		spec.site = bad[index].site;
		spec.width = 2;
		spec.word0 = bad[index].half;
		spec.target = bad[index].target;
		status = link_single(&result, &spec);
		CHECK_I64(status, -1);
		CHECK(contains(result.message, "out of range"));
	}

	/* The helpers, over every distance the formats hold: the halfword keeps its own fields and takes the offset's bits where the manual's list puts them. */
	for (offset = -256; offset <= 254; offset += 2) {
		half = H_C_BEQZ;
		status = rv_put_cb(&half, offset);
		CHECK_I64(status, 0);
		expected = H_C_BEQZ | spread((uint32_t)offset, cb_upper, 3, 12) | spread((uint32_t)offset, cb_lower, 5, 6);
		CHECK_U64(half, expected);
	}
	for (offset = -2048; offset <= 2046; offset += 2) {
		half = H_C_J;
		status = rv_put_cj(&half, offset);
		CHECK_I64(status, 0);
		expected = H_C_J | spread((uint32_t)offset, cj_fields, 11, 12);
		CHECK_U64(half, expected);
	}

	/* A refused offset leaves the halfword alone. */
	half = 0x1234;
	status = rv_put_cb(&half, 256);
	CHECK_I64(status, -1);
	status = rv_put_cb(&half, -258);
	CHECK_I64(status, -1);
	status = rv_put_cb(&half, 7);
	CHECK_I64(status, -1);
	status = rv_put_cj(&half, 2048);
	CHECK_I64(status, -1);
	status = rv_put_cj(&half, -2050);
	CHECK_I64(status, -1);
	status = rv_put_cj(&half, 9);
	CHECK_I64(status, -1);
	CHECK_U64(half, 0x1234);
}

/*
 * R_RISCV_CALL_PLT and R_RISCV_CALL in a static link: S + A - P into an auipc and the jalr after it.
 *
 * The upper part is (V + 0x800) >> 12 and the lower part V less the upper part shifted back
 * ([RVPSABI] 8.4.4).  For V = 0x12345 the upper part is 0x12 (0x12345 + 0x800 = 0x12b45) and the
 * lower part 0x345; V = 0x7ff and 0x800 are the edge of the carry (0, 0x7ff and 1, -0x800), and
 * V = -0x801 gives upper -1 (0xfffff) and lower 0x7ff.  The auipc is 0x97 with the upper part
 * in bits 31 to 12; the jalr is 0x80e7 with the lower part in bits 31 to 20.
 */
static void
test_ldrv_call_plt_static(void)
{
	static const struct {
		uint32_t type;
		uint64_t site;
		uint64_t target;
		int64_t addend;
		uint32_t auipc;
		uint32_t jalr;
	} cases[] = {
		{ ZC_R_RISCV_CALL_PLT, 0x10, 0x12355, 0, 0x00012097U, 0x345080E7U },
		/* The deprecated CALL is the same pair. */
		{ ZC_R_RISCV_CALL, 0x10, 0x12355, 0, 0x00012097U, 0x345080E7U },
		/* 0x7ff: no carry. */
		{ ZC_R_RISCV_CALL_PLT, 0x10, 0x80F, 0, 0x00000097U, 0x7FF080E7U },
		/* 0x800: the carry goes to the auipc and the lower part is -0x800 (0x800 as 12 bits). */
		{ ZC_R_RISCV_CALL_PLT, 0x10, 0x810, 0, 0x00001097U, 0x800080E7U },
		/* -0x800: upper 0, lower -0x800. */
		{ ZC_R_RISCV_CALL_PLT, 0x1000, 0x800, 0, 0x00000097U, 0x800080E7U },
		/* -0x801: upper -1, lower 0x7ff. */
		{ ZC_R_RISCV_CALL_PLT, 0x1000, 0x7FF, 0, 0xFFFFF097U, 0x7FF080E7U },
		/* The addend counts: 0x100 + 0x20 - 0x10 = 0x110. */
		{ ZC_R_RISCV_CALL_PLT, 0x10, 0x100, 0x20, 0x00000097U, 0x110080E7U }
	};
	struct linked result;
	struct single spec;
	struct section_view text;
	struct section_view other;
	size_t index;
	uint32_t hi20;
	int32_t lo12;
	int status;

	/* Each case is a link of one object with one pair of instructions. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		memset(&spec, 0, sizeof(spec));
		spec.type = cases[index].type;
		spec.text_size = 0x20000;
		spec.site = cases[index].site;
		spec.width = 8;
		spec.word0 = W_AUIPC_RA;
		spec.word1 = W_JALR_RA;
		spec.target = cases[index].target;
		spec.addend = cases[index].addend;
		status = link_single(&result, &spec);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;
		text = need_section(&result, ".text");
		CHECK_U64(word_at(&result, text.address + cases[index].site, 4), cases[index].auipc);
		CHECK_U64(word_at(&result, text.address + cases[index].site + 4U, 4), cases[index].jalr);

		/* A static link calls the function itself: there is no PLT and no GOT. */
		CHECK(find_section(&result, ".plt", &other) == 0);
		CHECK(find_section(&result, ".got", &other) == 0);
		release(&result);
	}

	/* A target farther than 2 GiB (the absolute value 4 GiB, from an address near 4 MiB) cannot be reached by the pair. */
	memset(&spec, 0, sizeof(spec));
	spec.type = ZC_R_RISCV_CALL_PLT;
	spec.text_size = 0x100;
	spec.site = 0x10;
	spec.width = 8;
	spec.word0 = W_AUIPC_RA;
	spec.word1 = W_JALR_RA;
	spec.target = ((uint64_t)1) << 32;
	spec.absolute = 1;
	status = link_single(&result, &spec);
	CHECK_I64(status, -1);
	CHECK(contains(result.message, "out of range"));
	CHECK(contains(result.message, "R_RISCV_CALL_PLT"));

	/* The helper that splits a value, at the edges of the 32 bits it can hold. */
	status = rv_split_hi_lo((int64_t)0x7FFFF7FF, &hi20, &lo12);
	CHECK_I64(status, 0);
	CHECK_U64(hi20, 0x7FFFF);
	CHECK_I64(lo12, 0x7FF);
	status = rv_split_hi_lo((int64_t)0x7FFFF800, &hi20, &lo12);
	CHECK_I64(status, -1);
	status = rv_split_hi_lo(-(((int64_t)1) << 31) - 0x800, &hi20, &lo12);
	CHECK_I64(status, 0);
	CHECK_U64(hi20, 0x80000);
	CHECK_I64(lo12, -0x800);
	status = rv_split_hi_lo(-(((int64_t)1) << 31), &hi20, &lo12);
	CHECK_I64(status, 0);
	CHECK_U64(hi20, 0x80000);
	CHECK_I64(lo12, 0);
	status = rv_split_hi_lo(-(((int64_t)1) << 31) - 0x801, &hi20, &lo12);
	CHECK_I64(status, -1);
	status = rv_split_hi_lo(-1, &hi20, &lo12);
	CHECK_I64(status, 0);
	CHECK_U64(hi20, 0);
	CHECK_I64(lo12, -1);
}

/*
 * R_RISCV_CALL_PLT in a shared object, against functions another module may replace: the call
 * goes to the symbol's PLT entry (L + A - P), the entry is auipc t3, hi; ld t3, lo(t3);
 * jalr t1, 0(t3); nop, and the slot it loads has a JUMP_SLOT relocation.
 *
 * A hand-worked entry: at 0x11000 with the slot at 0x13008 the distance is 0x2008, the upper part
 * (0x2008 + 0x800) >> 12 is 2 and the lower part is 8, so the words are 0x00002e17 (auipc t3:
 * 2 << 12, rd 28 << 7 = 0xe00, opcode 0x17), 0x008e3e03 (ld t3, 8(t3): 8 << 20, rs1 28 << 15 =
 * 0xe0000, funct3 3 << 12, rd 0xe00, opcode 3), 0x000e0367 (jalr t1, 0(t3): rs1 0xe0000,
 * rd 6 << 7 = 0x300, opcode 0x67) and the nop.
 */
static void
test_ldrv_call_plt_dynamic(void)
{
	static const struct {
		uint64_t entry;
		uint64_t slot;
		uint32_t words[4];
	} entries[] = {
		/* The distance of the example above. */
		{ 0x11000, 0x13008, { 0x00002E17U, 0x008E3E03U, 0x000E0367U, 0x00000013U } },
		/* A slot below the entry: -0x2008, upper -2 (0xffffe), lower -8 (0xff8). */
		{ 0x13000, 0x10FF8, { 0xFFFFEE17U, 0xFF8E3E03U, 0x000E0367U, 0x00000013U } },
		/* 0x7ff: no carry; 0x800: the carry and a lower part of -0x800. */
		{ 0x20000, 0x207FF, { 0x00000E17U, 0x7FFE3E03U, 0x000E0367U, 0x00000013U } },
		{ 0x20000, 0x20800, { 0x00001E17U, 0x800E3E03U, 0x000E0367U, 0x00000013U } }
	};
	struct linked result;
	struct zc_obj *object;
	struct section_view text;
	struct section_view plt;
	struct section_view got;
	struct rela_view rela;
	unsigned char entry_bytes[16];
	uint32_t reference[4];
	uint32_t text_index;
	uint32_t function;
	uint32_t hidden;
	uint32_t words[2];
	uint64_t place;
	uint64_t entry_address;
	size_t index;
	unsigned slot_index;
	int status;

	/* The table the linker reads: the numbers of [RVPSABI] Table 9 (RELATIVE 3, 64 2, JUMP_SLOT 5, TLS_DTPMOD64 7, TLS_DTPREL64 9, TLS_TPREL64 11, no GLOB_DAT so a slot takes 64), the 16-byte entry, the 0x800 bias of the DTP offset and zero padding of code. */
	CHECK(rv_lk_target_ops.target == &zc_target_riscv64);
	CHECK(rv_lk_target_ops.scan != NULL);
	CHECK(rv_lk_target_ops.apply != NULL);
	CHECK(rv_lk_target_ops.write_plt_entry != NULL);
	CHECK_U64(rv_lk_target_ops.plt_entry_size, 16);
	CHECK_U64(rv_lk_target_ops.dyn_relative, 3);
	CHECK_U64(rv_lk_target_ops.dyn_glob_dat, 2);
	CHECK_U64(rv_lk_target_ops.dyn_jump_slot, 5);
	CHECK_U64(rv_lk_target_ops.dyn_abs64, 2);
	CHECK_U64(rv_lk_target_ops.dyn_tpoff64, 11);
	CHECK_U64(rv_lk_target_ops.dyn_dtpmod64, 7);
	CHECK_U64(rv_lk_target_ops.dyn_dtpoff64, 9);
	CHECK_I64(rv_lk_target_ops.tls_dtv_bias, 0x800);
	CHECK_U64(rv_lk_target_ops.text_fill, 0);
	CHECK(lk_target_ops_for(ZC_ARCH_RISCV64) == &rv_lk_target_ops);

	/* The entries from the formats, byte by byte. */
	for (index = 0;
	     index < ZC_COUNTOF(entries);
	     index++) {
		memset(entry_bytes, 0xAA, sizeof(entry_bytes));
		rv_write_plt_entry(entry_bytes, entries[index].entry, entries[index].slot);
		CHECK_U64(le(entry_bytes, 4), entries[index].words[0]);
		CHECK_U64(le(entry_bytes + 4, 4), entries[index].words[1]);
		CHECK_U64(le(entry_bytes + 8, 4), entries[index].words[2]);
		CHECK_U64(le(entry_bytes + 12, 4), entries[index].words[3]);
	}

	/* A shared object that calls f and g (both may be replaced by another module) and h (hidden, so it binds here). */
	memset(text_buffer, 0, TEXT_SMALL);
	put_le(text_buffer + 0x10, W_AUIPC_RA, 4);
	put_le(text_buffer + 0x14, W_JALR_RA, 4);
	put_le(text_buffer + 0x20, W_AUIPC_RA, 4);
	put_le(text_buffer + 0x24, W_JALR_RA, 4);
	put_le(text_buffer + 0x30, W_AUIPC_RA, 4);
	put_le(text_buffer + 0x34, W_JALR_RA, 4);
	object = new_object();
	text_index = add_text(object, 0x100);
	function = add_global(object, "f", ZC_STT_FUNC, text_index, 0x80);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_CALL_PLT, function, 0);
	function = add_global(object, "g", ZC_STT_FUNC, text_index, 0x88);
	zc_obj_add_reloc(object, text_index, 0x20, ZC_R_RISCV_CALL_PLT, function, 0);
	hidden = add_global(object, "h", ZC_STT_FUNC, text_index, 0x90);
	make_hidden(object, hidden);
	zc_obj_add_reloc(object, text_index, 0x30, ZC_R_RISCV_CALL_PLT, hidden, 0);
	link_inputs(&result, LK_OUTPUT_SHARED, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status != 0)
		return;

	/* Two entries of 16 bytes, aligned to 16, and the two slots in .got. */
	text = need_section(&result, ".text");
	plt = need_section(&result, ".plt");
	got = need_section(&result, ".got");
	CHECK_U64(plt.size, 32);
	CHECK_U64(plt.address % 16, 0);
	CHECK_U64(got.size, 16);
	CHECK_U64(rela_count(&result, ".rela.plt"), 2);

	/* Each entry loads the slot its JUMP_SLOT relocation fills, and the relocation names the function. */
	for (slot_index = 0; slot_index < 2; slot_index++) {
		rela_entry(&result, ".rela.plt", slot_index, &rela);
		CHECK_U64(rela.type, R_JUMP_SLOT);
		CHECK_I64(rela.addend, 0);
		CHECK_STR(dynsym_name(&result, rela.symbol), (slot_index == 0) ? "f" : "g");
		CHECK(rela.offset >= got.address);
		CHECK(rela.offset < got.address + got.size);
		CHECK_U64(word_at(&result, rela.offset, 8), 0);

		/* The four words are the ones the formats make for this entry and slot. */
		entry_address = plt.address + 16U * slot_index;
		reference_plt(entry_address, rela.offset, reference);
		CHECK_U64(word_at(&result, entry_address, 4), reference[0]);
		CHECK_U64(word_at(&result, entry_address + 4U, 4), reference[1]);
		CHECK_U64(word_at(&result, entry_address + 8U, 4), reference[2]);
		CHECK_U64(word_at(&result, entry_address + 12U, 4), reference[3]);
	}

	/* The call of f reaches the first entry and the call of g the second: place + upper + lower. */
	for (slot_index = 0; slot_index < 2; slot_index++) {
		place = text.address + 0x10U + 0x10U * slot_index;
		words[0] = (uint32_t)word_at(&result, place, 4);
		words[1] = (uint32_t)word_at(&result, place + 4U, 4);
		CHECK_U64(pair_target(place, words[0], words[1]), plt.address + 16U * slot_index);
	}

	/* The call of h binds here: the pair reaches h itself. */
	place = text.address + 0x30U;
	words[0] = (uint32_t)word_at(&result, place, 4);
	words[1] = (uint32_t)word_at(&result, place + 4U, 4);
	CHECK_U64(pair_target(place, words[0], words[1]), need_symbol(&result, "h"));
	release(&result);

	/* A branch or a pc-relative pair against a name another module may replace cannot be fixed at link time. */
	memset(text_buffer, 0, TEXT_SMALL);
	put_le(text_buffer + 0x10, W_BEQ, 4);
	object = new_object();
	text_index = add_text(object, 0x100);
	function = add_global(object, "f", ZC_STT_FUNC, text_index, 0x80);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_BRANCH, function, 0);
	link_inputs(&result, LK_OUTPUT_SHARED, &object, 1, 0);
	free_object(object);
	status = result.status;
	CHECK_I64(status, -1);
	CHECK(contains(result.message, "R_RISCV_BRANCH against `f', which is found at run time"));
	memset(text_buffer, 0, TEXT_SMALL);
	put_le(text_buffer + 0x10, W_AUIPC_A0, 4);
	object = new_object();
	text_index = add_text(object, 0x100);
	function = add_global(object, "f", ZC_STT_FUNC, text_index, 0x80);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_PCREL_HI20, function, 0);
	link_inputs(&result, LK_OUTPUT_SHARED, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_RISCV_PCREL_HI20 against `f', which is found at run time"));
}

/*
 * R_RISCV_PCREL_HI20 with R_RISCV_PCREL_LO12_I and _S: the high part is (S + A - P + 0x800) >> 12 at
 * the auipc, and each low part names the auipc's label and holds S + A - P (the high part's
 * value) less the upper part shifted back ([RVPSABI] 8.4.9).
 *
 * Three groups of auipc a0; lw a0, 0(a0); sw a1, 0(a0) sit in the code section, each with its target
 * in the same section, at the distances that decide the carry: +0x7ff (upper 0, lower 0x7ff),
 * +0x800 (upper 1, lower -0x800) and -0x801 (upper -1, lower 0x7ff).  The words are the sum of
 * the fields: the lw is 0x52503 with the lower part in bits 31 to 20; the sw is 0xb52023 with
 * lower[11:5] in bits 31 to 25 and lower[4:0] in bits 11 to 7 (0x7ff: 0x7e000000 + 0xf80;
 * -0x800 as 12 bits is 0x800: 0x80000000 and no low bits).
 */
static void
test_ldrv_pcrel_pair(void)
{
	static const struct {
		uint64_t site;
		uint64_t target;
		int64_t addend;
		uint32_t auipc;
		uint32_t lw;
		uint32_t sw;
	} groups[] = {
		{ 0x010, 0x80F, 0, 0x00000517U, 0x7FF52503U, 0x7EB52FA3U },
		{ 0x030, 0x830, 0, 0x00001517U, 0x80052503U, 0x80B52023U },
		{ 0x1000, 0x7FF, 0, 0xFFFFF517U, 0x7FF52503U, 0x7EB52FA3U },
		/* The addend counts: 0x100 + 4 - 0x50 = 0xb4, so the lower part 0xb4 goes in the lw's bits 31 to 20 (0x0b400000) and the sw's imm[11:5] = 5 in bits 31 to 25 (0x0a000000) and imm[4:0] = 0x14 in bits 11 to 7 (0xa00). */
		{ 0x050, 0x100, 4, 0x00000517U, 0x0B452503U, 0x0AB52A23U }
	};
	struct linked result;
	struct zc_obj *object;
	struct section_view text;
	struct section_view data;
	uint32_t text_index;
	uint32_t data_index;
	uint32_t symbol;
	uint32_t label;
	uint32_t first;
	uint32_t second;
	uint64_t place;
	size_t index;
	unsigned char *code;
	char name[32];

	/* One object: the code section with the groups, and a data section with a symbol that a group in another section reaches. */
	code = text_buffer;
	memset(text_buffer, 0, TEXT_SMALL);
	for (index = 0;
	     index < ZC_COUNTOF(groups);
	     index++) {
		put_le(code + groups[index].site, W_AUIPC_A0, 4);
		put_le(code + groups[index].site + 4U, W_LW_A0, 4);
		put_le(code + groups[index].site + 8U, W_SW_A1_A0, 4);
	}

	/* A group whose low parts come before its high part in the relocation list, so the order does not matter. */
	put_le(code + 0x70, W_AUIPC_A0, 4);
	put_le(code + 0x74, W_LD_A0, 4);

	/* A group that reaches a data symbol of another section. */
	put_le(code + 0x90, W_AUIPC_A0, 4);
	put_le(code + 0x94, W_LW_A0, 4);
	memset(data_buffer, 0, sizeof(data_buffer));
	object = new_object();
	text_index = add_text(object, TEXT_SMALL);
	data_index = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, data_buffer, 0x40);
	for (index = 0;
	     index < ZC_COUNTOF(groups);
	     index++) {
		sprintf(name, "target%u", (unsigned)index);
		symbol = add_global(object, name, ZC_STT_OBJECT, text_index, groups[index].target);
		label = add_label(object, "label", text_index, groups[index].site);
		zc_obj_add_reloc(object, text_index, groups[index].site, ZC_R_RISCV_PCREL_HI20, symbol, groups[index].addend);
		zc_obj_add_reloc(object, text_index, groups[index].site + 4U, ZC_R_RISCV_PCREL_LO12_I, label, 0);
		zc_obj_add_reloc(object, text_index, groups[index].site + 8U, ZC_R_RISCV_PCREL_LO12_S, label, 0);
	}
	symbol = add_global(object, "later", ZC_STT_OBJECT, text_index, 0x200);
	label = add_label(object, "label_later", text_index, 0x70);
	zc_obj_add_reloc(object, text_index, 0x74, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	zc_obj_add_reloc(object, text_index, 0x70, ZC_R_RISCV_PCREL_HI20, symbol, 0);
	symbol = add_global(object, "variable", ZC_STT_OBJECT, data_index, 0x10);
	label = add_label(object, "label_data", text_index, 0x90);
	zc_obj_add_reloc(object, text_index, 0x90, ZC_R_RISCV_PCREL_HI20, symbol, 0);
	zc_obj_add_reloc(object, text_index, 0x94, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status != 0)
		return;

	/* The three groups and the one with an addend are the constant words worked out above. */
	text = need_section(&result, ".text");
	for (index = 0;
	     index < ZC_COUNTOF(groups);
	     index++) {
		place = text.address + groups[index].site;
		CHECK_U64(word_at(&result, place, 4), groups[index].auipc);
		CHECK_U64(word_at(&result, place + 4U, 4), groups[index].lw);
		CHECK_U64(word_at(&result, place + 8U, 4), groups[index].sw);
	}

	/* The group with the lower part first reaches the symbol "later": 0x200 - 0x70 = 0x190, upper 0, lower 0x190 in the ld's bits 31 to 20. */
	place = text.address + 0x70U;
	CHECK_U64(word_at(&result, place, 4), 0x00000517U);
	CHECK_U64(word_at(&result, place + 4U, 4), 0x19053503U);

	/* The group that reaches the data symbol: the instructions, taken apart, land on its address. */
	data = need_section(&result, ".data");
	place = text.address + 0x90U;
	first = (uint32_t)word_at(&result, place, 4);
	second = (uint32_t)word_at(&result, place + 4U, 4);
	CHECK_U64(pair_target(place, first, second), data.address + 0x10U);
	CHECK_U64(pair_target(place, first, second), need_symbol(&result, "variable"));
	release(&result);
}

/*
 * R_RISCV_PCREL_LO12 names the auipc that holds its high part by a label in the same section
 * ([RVPSABI] 8.4.9): a label with no relocation of a high kind at it, a label in another section
 * and a low part with an addend all have no valid partner.  A hint (R_RISCV_RELAX) at the auipc,
 * even before the high part in the list, is not the partner and does not hide it.
 */
static void
test_ldrv_pcrel_lo_without_hi(void)
{
	struct linked result;
	struct zc_obj *object;
	uint32_t text_index;
	uint32_t other_index;
	uint32_t target;
	uint32_t label;
	uint32_t absolute;
	uint64_t place;
	struct section_view text;

	/* The label names an instruction that has no relocation at all. */
	memset(text_buffer, 0, TEXT_SMALL);
	put_le(text_buffer + 0x10, W_AUIPC_A0, 4);
	put_le(text_buffer + 0x14, W_LW_A0, 4);
	object = new_object();
	text_index = add_text(object, 0x100);
	label = add_label(object, "label", text_index, 0x10);
	zc_obj_add_reloc(object, text_index, 0x14, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "pcrel_lo without matching %pcrel_hi at offset 0x10"));
	CHECK(contains(result.message, "(.text+0x14)"));

	/* The label names an instruction whose relocation is not a pc-relative high part (an absolute lui). */
	object = new_object();
	text_index = add_text(object, 0x100);
	label = add_label(object, "label", text_index, 0x10);
	absolute = add_absolute(object, "value", 0x1000);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_HI20, absolute, 0);
	zc_obj_add_reloc(object, text_index, 0x14, ZC_R_RISCV_PCREL_LO12_S, label, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "pcrel_lo without matching %pcrel_hi at offset 0x10"));

	/* The label is in another section than the low part. */
	object = new_object();
	text_index = add_text(object, 0x100);
	other_index = add_section(object, ".text.more", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, text_buffer, 0x20);
	target = add_global(object, "target", ZC_STT_FUNC, text_index, 0x80);
	label = add_label(object, "label", other_index, 0x10);
	zc_obj_add_reloc(object, other_index, 0x10, ZC_R_RISCV_PCREL_HI20, target, 0);
	zc_obj_add_reloc(object, text_index, 0x14, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "pcrel_lo without matching %pcrel_hi: the label is not in the same section"));

	/* The psABI makes the addend of the low part 0. */
	object = new_object();
	text_index = add_text(object, 0x100);
	target = add_global(object, "target", ZC_STT_FUNC, text_index, 0x80);
	label = add_label(object, "label", text_index, 0x10);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_PCREL_HI20, target, 0);
	zc_obj_add_reloc(object, text_index, 0x14, ZC_R_RISCV_PCREL_LO12_I, label, 4);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_RISCV_PCREL_LO12_I with a nonzero addend"));

	/* A hint at the auipc, written before the high part, does not stop the low part from finding it. */
	object = new_object();
	text_index = add_text(object, 0x100);
	target = add_global(object, "target", ZC_STT_OBJECT, text_index, 0x80);
	label = add_label(object, "label", text_index, 0x10);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_RELAX, 0, 0);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_PCREL_HI20, target, 0);
	zc_obj_add_reloc(object, text_index, 0x14, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	zc_obj_add_reloc(object, text_index, 0x14, ZC_R_RISCV_RELAX, 0, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		place = text.address + 0x10U;
		CHECK_U64(pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4)), need_symbol(&result, "target"));
		release(&result);
	}
}

/* Builds an object with GOT loads of x and y (data symbols), and of an imported ext when asked: auipc a0 with GOT_HI20, ld a0 with PCREL_LO12_I against the auipc's label. */
static struct zc_obj *
make_got_object(
	int external,
	int hide_y)
{
	struct zc_obj *object;
	uint32_t text_index;
	uint32_t data_index;
	uint32_t symbol;
	uint32_t label;
	uint32_t group;
	uint64_t site;
	static const char *const names[3] = { "x", "y", "ext_obj" };

	/* The code: a pair for each symbol at 0x10, 0x20 and 0x30. */
	memset(text_buffer, 0, TEXT_SMALL);
	for (group = 0; group < 3; group++) {
		put_le(text_buffer + 0x10U + 0x10U * group, W_AUIPC_A0, 4);
		put_le(text_buffer + 0x14U + 0x10U * group, W_LD_A0, 4);
	}
	memset(data_buffer, 0, sizeof(data_buffer));
	object = new_object();
	text_index = add_text(object, 0x100);
	data_index = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, data_buffer, 0x20);

	/* The symbols: x and y are defined in the data section, and ext_obj is left to the shared object. */
	for (group = 0; group < 3; group++) {
		if (group == 2 && external == 0)
			break;
		if (group == 2)
			symbol = add_global(object, names[group], ZC_STT_OBJECT, ZC_OBJ_UNDEF, 0);
		else
			symbol = add_global(object, names[group], ZC_STT_OBJECT, data_index, 8U * group);
		if (group == 1 && hide_y != 0)
			make_hidden(object, symbol);
		site = 0x10U + 0x10U * group;
		label = add_label(object, "label", text_index, site);
		zc_obj_add_reloc(object, text_index, site, ZC_R_RISCV_GOT_HI20, symbol, 0);
		zc_obj_add_reloc(object, text_index, site + 4U, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	}

	/* The object. */
	return object;
}

/*
 * R_RISCV_GOT_HI20 (with the pc-relative low part): the pair reaches the symbol's GOT slot,
 * G + GOT + A - P.  The slot holds the symbol's address in a static link, a RELATIVE relocation
 * of the address for a definition that binds here, and an R_RISCV_64 relocation against the
 * symbol (the psABI has no GLOB_DAT; the slot starts as 0) for a name found at run time.
 */
static void
test_ldrv_got_static_and_pie(void)
{
	static const struct shared_symbol library[1] = {
		{ "ext_obj", 0x11, 2, 0x2000, 8 }
	};
	struct linked result;
	struct zc_obj *objects[1];
	struct section_view text;
	struct section_view got;
	struct rela_view rela;
	uint64_t place;
	uint64_t slot;
	uint64_t address;
	uint32_t first;
	uint32_t second;
	unsigned group;
	int found;
	static const char *const names[3] = { "x", "y", "ext_obj" };

	/* A static executable: two slots, filled with the addresses; the pairs reach them, and no dynamic relocation exists. */
	objects[0] = make_got_object(0, 0);
	link_static(&result, objects[0]);
	free_object(objects[0]);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 16);
		for (group = 0; group < 2; group++) {
			place = text.address + 0x10U + 0x10U * group;
			first = (uint32_t)word_at(&result, place, 4);
			second = (uint32_t)word_at(&result, place + 4U, 4);
			slot = pair_target(place, first, second);
			CHECK_U64(slot, got.address + 8U * group);
			CHECK_U64(word_at(&result, slot, 8), need_symbol(&result, names[group]));
		}
		CHECK_U64(rela_count(&result, ".rela.dyn"), 0);
		release(&result);
	}

	/* A position-independent executable: x and y bind here, so each slot holds the address and a RELATIVE relocation adds the load address; ext_obj comes from the shared object, so its slot starts as 0 and an R_RISCV_64 relocation against it fills it. */
	make_shared("libext.so", library, 1);
	objects[0] = make_got_object(1, 0);
	link_inputs(&result, LK_OUTPUT_PIE, objects, 1, 1);
	free_object(objects[0]);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 24);
		for (group = 0; group < 3; group++) {
			place = text.address + 0x10U + 0x10U * group;
			first = (uint32_t)word_at(&result, place, 4);
			second = (uint32_t)word_at(&result, place + 4U, 4);
			slot = pair_target(place, first, second);
			CHECK_U64(slot, got.address + 8U * group);
			found = rela_at(&result, ".rela.dyn", slot, &rela);
			CHECK(found != 0);
			if (found == 0)
				continue;
			if (group < 2) {
				address = need_symbol(&result, names[group]);
				CHECK_U64(rela.type, R_RELATIVE);
				CHECK_U64(rela.symbol, 0);
				CHECK_I64(rela.addend, (int64_t)address);
				CHECK_U64(word_at(&result, slot, 8), address);
			} else {
				CHECK_U64(rela.type, R_64);
				CHECK_STR(dynsym_name(&result, rela.symbol), "ext_obj");
				CHECK_I64(rela.addend, 0);
				CHECK_U64(word_at(&result, slot, 8), 0);
			}
		}
		CHECK_U64(rela_count(&result, ".rela.dyn"), 3);
		release(&result);
	}

	/* A shared object: x may be replaced by another module, so its slot is filled by name; y is hidden and binds here. */
	objects[0] = make_got_object(0, 1);
	link_inputs(&result, LK_OUTPUT_SHARED, objects, 1, 0);
	free_object(objects[0]);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 16);
		place = text.address + 0x10U;
		slot = pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4));
		CHECK_U64(slot, got.address);
		CHECK(rela_at(&result, ".rela.dyn", slot, &rela) != 0);
		CHECK_U64(rela.type, R_64);
		CHECK_STR(dynsym_name(&result, rela.symbol), "x");
		CHECK_I64(rela.addend, 0);
		CHECK_U64(word_at(&result, slot, 8), 0);
		place = text.address + 0x20U;
		slot = pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4));
		CHECK_U64(slot, got.address + 8U);
		CHECK(rela_at(&result, ".rela.dyn", slot, &rela) != 0);
		CHECK_U64(rela.type, R_RELATIVE);
		CHECK_U64(rela.symbol, 0);
		CHECK_I64(rela.addend, (int64_t)need_symbol(&result, "y"));
		release(&result);
	}
}

/*
 * R_RISCV_HI20 with R_RISCV_LO12_I and _S: the absolute address S + A of a static executable,
 * split as HI20 = (V + 0x800) >> 12 in the lui and LO12 = V less the upper part shifted back in
 * the addi or the sw ([RVPSABI] 8.4.4).  The symbols are absolute so each word is a constant.
 *
 * V = 0x12345800: HI20 = 0x12346 and LO12 = -0x800 (0x800 as 12 bits).  The lui is 0x537 with
 * the upper part in bits 31 to 12, the addi 0x50513 with the lower part in bits 31 to 20, and
 * the sw 0xb52023 with lower[11:5] in bits 31 to 25 and lower[4:0] in bits 11 to 7.
 */
static void
test_ldrv_abs_hi_lo_static(void)
{
	static const struct {
		uint64_t value;
		int64_t addend;
		uint32_t lui;
		uint32_t addi;
		uint32_t sw;
	} cases[] = {
		/* The carry: upper 0x12346, lower -0x800. */
		{ 0x12345800U, 0, 0x12346537U, 0x80050513U, 0x80B52023U },
		/* No carry at 0x7ff. */
		{ 0x7FFU, 0, 0x00000537U, 0x7FF50513U, 0x7EB52FA3U },
		/* The carry at 0x800. */
		{ 0x800U, 0, 0x00001537U, 0x80050513U, 0x80B52023U },
		/* The largest value: upper 0x7ffff, lower 0x7ff. */
		{ 0x7FFFF7FFU, 0, 0x7FFFF537U, 0x7FF50513U, 0x7EB52FA3U },
		/* -1: upper 0, lower -1 (0xfff as 12 bits: addi bits 31 to 20, sw imm[11:5] 0x7f, imm[4:0] 0x1f). */
		{ 0xFFFFFFFFFFFFFFFFU, 0, 0x00000537U, 0xFFF50513U, 0xFEB52FA3U },
		/* The addend counts: the symbol is 0x12345000 and the addend 0x800. */
		{ 0x12345800U, 0x800, 0x12346537U, 0x80050513U, 0x80B52023U }
	};
	static const uint64_t bad[] = {
		/* 0x7ffff800 needs an upper part of 0x80000, which does not fit 20 signed bits. */
		0x7FFFF800U,
		/* One below -2^31 - 0x800. */
		0xFFFFFFFF7FFFF7FFU
	};
	struct linked result;
	struct zc_obj *object;
	struct section_view text;
	struct section_view data;
	uint32_t text_index;
	uint32_t data_index;
	uint32_t symbol;
	uint64_t site;
	uint64_t address;
	uint64_t place;
	uint32_t first;
	uint32_t second;
	size_t index;
	char name[32];

	/* One object with a lui, an addi and a sw for each value, each against its own absolute symbol. */
	memset(text_buffer, 0, TEXT_SMALL);
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		site = 0x10U + 0x10U * index;
		put_le(text_buffer + site, W_LUI_A0, 4);
		put_le(text_buffer + site + 4U, W_ADDI_A0, 4);
		put_le(text_buffer + site + 8U, W_SW_A1_A0, 4);
	}
	put_le(text_buffer + 0x100, W_LUI_A0, 4);
	put_le(text_buffer + 0x104, W_ADDI_A0, 4);
	memset(data_buffer, 0, sizeof(data_buffer));
	object = new_object();
	text_index = add_text(object, 0x200);
	data_index = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, data_buffer, 0x20);
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		sprintf(name, "value%u", (unsigned)index);
		symbol = add_absolute(object, name, cases[index].value - (uint64_t)cases[index].addend);
		site = 0x10U + 0x10U * index;
		zc_obj_add_reloc(object, text_index, site, ZC_R_RISCV_HI20, symbol, cases[index].addend);
		zc_obj_add_reloc(object, text_index, site + 4U, ZC_R_RISCV_LO12_I, symbol, cases[index].addend);
		zc_obj_add_reloc(object, text_index, site + 8U, ZC_R_RISCV_LO12_S, symbol, cases[index].addend);
	}

	/* An address of the output too: the pair, taken apart, makes the address of the data symbol. */
	symbol = add_global(object, "variable", ZC_STT_OBJECT, data_index, 0x18);
	zc_obj_add_reloc(object, text_index, 0x100, ZC_R_RISCV_HI20, symbol, 0);
	zc_obj_add_reloc(object, text_index, 0x104, ZC_R_RISCV_LO12_I, symbol, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		for (index = 0;
		     index < ZC_COUNTOF(cases);
		     index++) {
			place = text.address + 0x10U + 0x10U * index;
			CHECK_U64(word_at(&result, place, 4), cases[index].lui);
			CHECK_U64(word_at(&result, place + 4U, 4), cases[index].addi);
			CHECK_U64(word_at(&result, place + 8U, 4), cases[index].sw);
		}

		/* lui puts upper << 12 in the register and the addi adds the lower part: the sum is the address. */
		data = need_section(&result, ".data");
		place = text.address + 0x100U;
		first = (uint32_t)word_at(&result, place, 4);
		second = (uint32_t)word_at(&result, place + 4U, 4);
		address = (uint64_t)upper_value(first) + (uint64_t)lower_value(second);
		CHECK_U64(address, data.address + 0x18U);
		release(&result);
	}

	/* A value the pair cannot make is an error. */
	for (index = 0;
	     index < ZC_COUNTOF(bad);
	     index++) {
		memset(text_buffer, 0, TEXT_SMALL);
		put_le(text_buffer + 0x10, W_LUI_A0, 4);
		object = new_object();
		text_index = add_text(object, 0x100);
		symbol = add_absolute(object, "value", bad[index]);
		zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_HI20, symbol, 0);
		link_static(&result, object);
		free_object(object);
		CHECK_I64(result.status, -1);
		CHECK(contains(result.message, "out of range"));
	}

	/* A position-independent output cannot hold an absolute address of code, in any of the three kinds. */
	for (index = 0;
	     index < 3;
	     index++) {
		memset(text_buffer, 0, TEXT_SMALL);
		put_le(text_buffer + 0x10, W_LUI_A0, 4);
		object = new_object();
		text_index = add_text(object, 0x100);
		symbol = add_global(object, "variable", ZC_STT_OBJECT, text_index, 0x80);
		zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_HI20 + (uint32_t)index, symbol, 0);
		link_inputs(&result, LK_OUTPUT_PIE, &object, 1, 0);
		free_object(object);
		CHECK_I64(result.status, -1);
		CHECK(contains(result.message, "cannot be used in a position-independent output"));
	}
}

/* Builds an object whose data section holds R_RISCV_64 words: at 0 the address of y plus 8, at 8 (when asked) the address of ext plus 4, at 0x10 an absolute 0x1234 plus 1, at 0x18 no symbol and an addend of 0x100 and at 0x28 an undefined weak symbol plus 7; y is defined at 0x20. */
static struct zc_obj *
make_word_object(
	int external)
{
	struct zc_obj *object;
	uint32_t data_index;
	uint32_t symbol;

	/* The sections: a code section with the entry symbol and the data, which starts as a pattern so that a word the linker leaves alone, or writes too far, shows. */
	memset(data_buffer, 0xEE, sizeof(data_buffer));
	memset(text_buffer, 0, TEXT_SMALL);
	object = new_object();
	add_text(object, 0x100);
	data_index = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, data_buffer, 0x40);

	/* The words. */
	symbol = add_global(object, "y", ZC_STT_OBJECT, data_index, 0x20);
	zc_obj_add_reloc(object, data_index, 0x0, ZC_R_RISCV_64, symbol, 8);
	if (external != 0) {
		symbol = add_global(object, "ext", ZC_STT_OBJECT, ZC_OBJ_UNDEF, 0);
		zc_obj_add_reloc(object, data_index, 0x8, ZC_R_RISCV_64, symbol, 4);
	}
	symbol = add_absolute(object, "ab", 0x1234);
	zc_obj_add_reloc(object, data_index, 0x10, ZC_R_RISCV_64, symbol, 1);
	zc_obj_add_reloc(object, data_index, 0x18, ZC_R_RISCV_64, 0, 0x100);
	symbol = zc_obj_add_symbol(object, "wk", ZC_STB_WEAK, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(object, data_index, 0x28, ZC_R_RISCV_64, symbol, 7);

	/* The object. */
	return object;
}

/*
 * R_RISCV_64: S + A in a data word.  A static link writes it; a position-independent output
 * writes it and asks the loader to add the load address with R_RISCV_RELATIVE (addend S + A,
 * no symbol) for a definition that binds here, or to look the name up with R_RISCV_64 against
 * the symbol (addend A, the word starting as 0).  An absolute value and a word with no symbol
 * need nothing.
 */
static void
test_ldrv_data_64_pie(void)
{
	static const struct shared_symbol library[1] = {
		{ "ext", 0x11, 2, 0x2000, 8 }
	};
	struct linked result;
	struct zc_obj *object;
	struct section_view data;
	struct rela_view rela;
	uint32_t data_index;
	uint32_t symbol;
	uint64_t y;
	int found;

	/* A static executable: the words hold the addresses and there is no dynamic relocation. */
	object = make_word_object(0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		data = need_section(&result, ".data");
		y = need_symbol(&result, "y");
		CHECK_U64(y, data.address + 0x20U);
		CHECK_U64(word_at(&result, data.address, 8), y + 8U);
		CHECK_U64(word_at(&result, data.address + 0x10U, 8), 0x1235);
		CHECK_U64(word_at(&result, data.address + 0x18U, 8), 0x100);
		CHECK_U64(word_at(&result, data.address + 0x28U, 8), 7);
		CHECK_U64(rela_count(&result, ".rela.dyn"), 0);

		/* The words the relocations do not name stay as they were, so no relocation wrote past its field. */
		CHECK_U64(word_at(&result, data.address + 8U, 8), 0xEEEEEEEEEEEEEEEEU);
		CHECK_U64(word_at(&result, data.address + 0x20U, 8), 0xEEEEEEEEEEEEEEEEU);
		CHECK_U64(word_at(&result, data.address + 0x30U, 8), 0xEEEEEEEEEEEEEEEEU);
		release(&result);
	}

	/* A position-independent executable that imports ext. */
	make_shared("libext.so", library, 1);
	object = make_word_object(1);
	link_inputs(&result, LK_OUTPUT_PIE, &object, 1, 1);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		data = need_section(&result, ".data");
		y = need_symbol(&result, "y");

		/* Only the word that depends on the load address and the two whose names the loader looks up have relocations. */
		CHECK_U64(rela_count(&result, ".rela.dyn"), 3);

		/* y binds here: RELATIVE with the link-time value as the addend, and the word holds the same value. */
		found = rela_at(&result, ".rela.dyn", data.address, &rela);
		CHECK(found != 0);
		CHECK_U64(rela.type, R_RELATIVE);
		CHECK_U64(rela.symbol, 0);
		CHECK_I64(rela.addend, (int64_t)(y + 8U));
		CHECK_U64(word_at(&result, data.address, 8), y + 8U);

		/* ext is found at run time: R_RISCV_64 against it with the addend, and the word starts as 0. */
		found = rela_at(&result, ".rela.dyn", data.address + 8U, &rela);
		CHECK(found != 0);
		CHECK_U64(rela.type, R_64);
		CHECK_STR(dynsym_name(&result, rela.symbol), "ext");
		CHECK_I64(rela.addend, 4);
		CHECK_U64(word_at(&result, data.address + 8U, 8), 0);

		/* The undefined weak name may be in another object of the program, so it is left to the loader too. */
		found = rela_at(&result, ".rela.dyn", data.address + 0x28U, &rela);
		CHECK(found != 0);
		CHECK_U64(rela.type, R_64);
		CHECK_STR(dynsym_name(&result, rela.symbol), "wk");
		CHECK_I64(rela.addend, 7);
		CHECK_U64(word_at(&result, data.address + 0x28U, 8), 0);

		/* The absolute value and the word without a symbol are written as they are: neither has a relocation. */
		CHECK_U64(word_at(&result, data.address + 0x10U, 8), 0x1235);
		CHECK_U64(word_at(&result, data.address + 0x18U, 8), 0x100);
		release(&result);
	}

	/* An executable without a shared object among the inputs: the undefined weak name is 0, and its word has no relocation. */
	object = make_word_object(0);
	link_inputs(&result, LK_OUTPUT_PIE, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		data = need_section(&result, ".data");
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		CHECK_U64(word_at(&result, data.address + 0x28U, 8), 7);
		release(&result);
	}

	/* A shared object: y may be replaced by another module, so the loader looks it up by name. */
	object = make_word_object(0);
	link_inputs(&result, LK_OUTPUT_SHARED, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		data = need_section(&result, ".data");
		CHECK_U64(rela_count(&result, ".rela.dyn"), 2);
		found = rela_at(&result, ".rela.dyn", data.address, &rela);
		CHECK(found != 0);
		CHECK_U64(rela.type, R_64);
		CHECK_STR(dynsym_name(&result, rela.symbol), "y");
		CHECK_I64(rela.addend, 8);
		CHECK_U64(word_at(&result, data.address, 8), 0);

		/* In a shared object every undefined name is left to the loader, the weak one too. */
		found = rela_at(&result, ".rela.dyn", data.address + 0x28U, &rela);
		CHECK(found != 0);
		CHECK_U64(rela.type, R_64);
		CHECK_STR(dynsym_name(&result, rela.symbol), "wk");
		CHECK_I64(rela.addend, 7);
		CHECK_U64(word_at(&result, data.address + 0x28U, 8), 0);
		release(&result);
	}

	/* A 32-bit absolute address cannot be a run-time relocation: an error in a position-independent output. */
	memset(data_buffer, 0, sizeof(data_buffer));
	memset(text_buffer, 0, TEXT_SMALL);
	object = new_object();
	add_text(object, 0x100);
	data_index = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, data_buffer, 0x40);
	symbol = add_global(object, "y", ZC_STT_OBJECT, data_index, 0x20);
	zc_obj_add_reloc(object, data_index, 0x0, ZC_R_RISCV_32, symbol, 0);
	link_inputs(&result, LK_OUTPUT_PIE, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_RISCV_32 cannot be used in a position-independent output"));

	/* A word in a read-only section that the loader would have to change is an error. */
	object = new_object();
	add_text(object, 0x100);
	data_index = add_section(object, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 8, data_buffer, 0x40);
	symbol = add_global(object, "y", ZC_STT_OBJECT, data_index, 0x20);
	zc_obj_add_reloc(object, data_index, 0x0, ZC_R_RISCV_64, symbol, 0);
	link_inputs(&result, LK_OUTPUT_PIE, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "would need a text relocation"));
}

/*
 * R_RISCV_32, the label-difference pairs ADDn and SUBn (V + S + A and V - S - A, V being the value
 * already in the field), SET6, SUB6, SET8, SET16, SET32 and R_RISCV_32_PCREL ([RVPSABI] Table 9).
 *
 * The labels la at 0x20, lb at 0x1254 and lc at 0x9e of the code section make differences that do
 * not depend on the layout: lb - la = 0x1234 and lc - la = 0x7e.  An ADD against one label and a
 * SUB against another at the same place leave the difference.  The widths wrap: ADD8 of 0xff to
 * 0x02 is 0x01.  SET6 and SUB6 touch only the low 6 bits of the byte: 0x80 with the low bits
 * of lc - la (0x7e & 0x3f = 0x3e) is 0xbe, and (5 - 16) & 0x3f = 0x35.
 */
static void
test_ldrv_add_sub_set(void)
{
	static const struct {
		uint32_t type;
		uint64_t offset;
		const char *symbol;
		int64_t addend;
	} relocs[] = {
		{ ZC_R_RISCV_ADD64, 0x00, "lb", 0 },
		{ ZC_R_RISCV_SUB64, 0x00, "la", 0 },
		{ ZC_R_RISCV_ADD32, 0x08, "lb", 0 },
		{ ZC_R_RISCV_SUB32, 0x08, "la", 0 },
		{ ZC_R_RISCV_ADD16, 0x0C, "lb", 0 },
		{ ZC_R_RISCV_SUB16, 0x0C, "la", 0 },
		{ ZC_R_RISCV_ADD8, 0x0E, "lc", 0 },
		{ ZC_R_RISCV_SUB8, 0x0E, "la", 0 },
		{ ZC_R_RISCV_SET6, 0x10, "lc", 0 },
		{ ZC_R_RISCV_SUB6, 0x10, "la", 0 },
		{ ZC_R_RISCV_SET8, 0x11, "ab1", 1 },
		{ ZC_R_RISCV_SET16, 0x12, "ab2", 0 },
		{ ZC_R_RISCV_SET32, 0x14, "ab3", 0 },
		{ ZC_R_RISCV_32, 0x18, "ab4", 0 },
		{ ZC_R_RISCV_32, 0x1C, "ab5", 0 },
		{ ZC_R_RISCV_ADD32, 0x20, "ab6", 5 },
		{ ZC_R_RISCV_SUB32, 0x24, "ab7", 1 },
		{ ZC_R_RISCV_SUB6, 0x28, "ab8", 0 },
		{ ZC_R_RISCV_SET6, 0x29, "ab9", 0 },
		{ ZC_R_RISCV_ADD8, 0x2A, "abA", 0 },
		{ ZC_R_RISCV_SUB8, 0x2B, "abB", 0 },
		{ ZC_R_RISCV_ADD16, 0x2C, "abC", 0 },
		{ ZC_R_RISCV_ADD64, 0x30, "abD", 0 },
		{ ZC_R_RISCV_32, 0x38, "abE", 0 },
		{ ZC_R_RISCV_SUB6, 0x40, "abF", 0 },
		{ ZC_R_RISCV_SET6, 0x41, "abG", 0 }
	};
	static const struct {
		const char *name;
		uint64_t value;
	} absolutes[] = {
		{ "ab1", 0x1FF },
		{ "ab2", 0x12345 },
		{ "ab3", 0x123456789 },
		{ "ab4", 0xFFFFFFFFU },
		{ "ab5", 0xFFFFFFFFFFFFFFFF },
		{ "ab6", 0x2000 },
		{ "ab7", 0x1000 },
		{ "ab8", 0x10 },
		{ "ab9", 0x7F },
		{ "abA", 0xFF },
		{ "abB", 0x03 },
		{ "abC", 0x02 },
		{ "abD", 0x100000000 },
		{ "abE", 0xFFFFFFFF80000000U },
		{ "abF", 0x01 },
		{ "abG", 0x02 }
	};
	struct linked result;
	struct zc_obj *object;
	struct section_view text;
	struct section_view data;
	uint32_t text_index;
	uint32_t data_index;
	uint32_t symbol;
	uint64_t la;
	size_t index;

	/* The initial contents of the fields, as the assembler would leave them (zeros, or the part the relocations add to). */
	memset(data_buffer, 0, sizeof(data_buffer));
	data_buffer[0x10] = 0x80;
	put_le(data_buffer + 0x20, 0x100, 4);
	put_le(data_buffer + 0x24, 0x2105, 4);
	data_buffer[0x28] = 0x05;
	data_buffer[0x29] = 0x40;
	data_buffer[0x2A] = 0x02;
	data_buffer[0x2B] = 0x01;
	put_le(data_buffer + 0x2C, 0xFFFF, 2);
	put_le(data_buffer + 0x30, 0x10, 8);
	data_buffer[0x40] = 0x05;
	data_buffer[0x41] = 0x41;

	/* The code section: labels, and two words that hold a difference from their own place. */
	memset(text_buffer, 0, TEXT_SMALL);
	object = new_object();
	text_index = add_text(object, 0x1300);
	data_index = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, data_buffer, 0x80);
	add_global(object, "la", ZC_STT_FUNC, text_index, 0x20);
	add_global(object, "lb", ZC_STT_FUNC, text_index, 0x1254);
	add_global(object, "lc", ZC_STT_FUNC, text_index, 0x9E);
	for (index = 0;
	     index < ZC_COUNTOF(absolutes);
	     index++)
		add_absolute(object, absolutes[index].name, absolutes[index].value);
	for (index = 0;
	     index < ZC_COUNTOF(relocs);
	     index++) {
		symbol = zc_obj_find_symbol(object, relocs[index].symbol);
		CHECK(symbol != ZC_OBJ_NONE);
		zc_obj_add_reloc(object, data_index, relocs[index].offset, relocs[index].type, symbol, relocs[index].addend);
	}
	symbol = zc_obj_find_symbol(object, "la");
	zc_obj_add_reloc(object, text_index, 0x60, ZC_R_RISCV_32_PCREL, symbol, 0);
	symbol = zc_obj_find_symbol(object, "lb");
	zc_obj_add_reloc(object, text_index, 0x64, ZC_R_RISCV_32_PCREL, symbol, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		data = need_section(&result, ".data");
		la = need_symbol(&result, "la");
		CHECK_U64(la, text.address + 0x20U);

		/* The three label differences of widths 64, 32, 16 and 8 bits. */
		CHECK_U64(word_at(&result, data.address + 0x00U, 8), 0x1234);
		CHECK_U64(word_at(&result, data.address + 0x08U, 4), 0x1234);
		CHECK_U64(word_at(&result, data.address + 0x0CU, 2), 0x1234);
		CHECK_U64(word_at(&result, data.address + 0x0EU, 1), 0x7E);

		/* A 6-bit pair leaves the two upper bits of the byte. */
		CHECK_U64(word_at(&result, data.address + 0x10U, 1), 0xBE);

		/* The SET kinds truncate to their width; 32 takes any value that is a 32-bit signed or unsigned number. */
		CHECK_U64(word_at(&result, data.address + 0x11U, 1), 0x00);
		CHECK_U64(word_at(&result, data.address + 0x12U, 2), 0x2345);
		CHECK_U64(word_at(&result, data.address + 0x14U, 4), 0x23456789U);
		CHECK_U64(word_at(&result, data.address + 0x18U, 4), 0xFFFFFFFFU);
		CHECK_U64(word_at(&result, data.address + 0x1CU, 4), 0xFFFFFFFFU);

		/* V + S + A and V - S - A with the addends, and the wrap-around of each width. */
		CHECK_U64(word_at(&result, data.address + 0x20U, 4), 0x2105);
		CHECK_U64(word_at(&result, data.address + 0x24U, 4), 0x1104);
		CHECK_U64(word_at(&result, data.address + 0x28U, 1), 0x35);
		CHECK_U64(word_at(&result, data.address + 0x29U, 1), 0x7F);
		CHECK_U64(word_at(&result, data.address + 0x2AU, 1), 0x01);
		CHECK_U64(word_at(&result, data.address + 0x2BU, 1), 0xFE);
		CHECK_U64(word_at(&result, data.address + 0x2CU, 2), 0x0001);
		CHECK_U64(word_at(&result, data.address + 0x30U, 8), 0x100000010);

		/* -2^31 is the smallest 32-bit signed number and fits. */
		CHECK_U64(word_at(&result, data.address + 0x38U, 4), 0x80000000U);

		/* The bits above the 6 stay, and the 6 are only what the arithmetic makes: 5 - 1 = 4 (bit 0 clear although it was set), and 0x41 set to 2 is 0x42. */
		CHECK_U64(word_at(&result, data.address + 0x40U, 1), 0x04);
		CHECK_U64(word_at(&result, data.address + 0x41U, 1), 0x42);

		/* S + A - P for the words in the code section: la - 0x60 = -0x40 and lb - 0x64 = 0x11f0. */
		CHECK_U64(word_at(&result, text.address + 0x60U, 4), 0xFFFFFFC0U);
		CHECK_U64(word_at(&result, text.address + 0x64U, 4), 0x000011F0U);
		release(&result);
	}

	/* A 32-bit word that holds neither a signed nor an unsigned 32-bit number, a distance of 32_PCREL beyond 32 signed bits: errors. */
	memset(data_buffer, 0, sizeof(data_buffer));
	object = new_object();
	text_index = add_text(object, 0x100);
	data_index = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, data_buffer, 0x80);
	symbol = add_absolute(object, "big", 0x100000000);
	zc_obj_add_reloc(object, data_index, 0, ZC_R_RISCV_32, symbol, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_RISCV_32 against `big' out of range"));
	object = new_object();
	text_index = add_text(object, 0x100);
	data_index = add_section(object, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, data_buffer, 0x80);
	symbol = add_absolute(object, "small", 0xFFFFFFFF7FFFFFFF);
	zc_obj_add_reloc(object, data_index, 0, ZC_R_RISCV_32, symbol, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "out of range"));
	object = new_object();
	text_index = add_text(object, 0x100);
	symbol = add_absolute(object, "big", 0x100000000);
	zc_obj_add_reloc(object, text_index, 0x40, ZC_R_RISCV_32_PCREL, symbol, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "out of range"));

	/* A distance of more than 2^30 (the symbol at 0x7ff00000 from near 4 MiB) is still a 32-bit signed number; one of 2^31 or more (0x80500000) is not. */
	memset(text_buffer, 0, TEXT_SMALL);
	object = new_object();
	text_index = add_text(object, 0x100);
	symbol = add_absolute(object, "far", 0x7FF00000);
	zc_obj_add_reloc(object, text_index, 0x40, ZC_R_RISCV_32_PCREL, symbol, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		CHECK_U64(word_at(&result, text.address + 0x40U, 4), (uint32_t)(0x7FF00000U - (text.address + 0x40U)));
		release(&result);
	}
	object = new_object();
	text_index = add_text(object, 0x100);
	symbol = add_absolute(object, "farther", 0x80500000U);
	zc_obj_add_reloc(object, text_index, 0x40, ZC_R_RISCV_32_PCREL, symbol, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "out of range"));
}

/* Builds an object for the local-exec cases: a lui, an add and a load and a store through tp at 0x10 (against tv, addend 0) and at 0x30 (addend 0x7f8); tv is the thread-local symbol at 8 of .tdata (8-aligned), and .tbss is 64-aligned so that the template's start is not a multiple of its alignment. */
static struct zc_obj *
make_local_exec_object(
	uint32_t tls_type,
	int use_tls_symbol)
{
	struct zc_obj *object;
	uint32_t text_index;
	uint32_t tdata_index;
	uint32_t symbol;
	int64_t addend;
	unsigned set;
	uint64_t site;

	/* The code: lui, add, lw and sw for the two sets. */
	memset(text_buffer, 0, TEXT_SMALL);
	for (set = 0; set < 2; set++) {
		site = 0x10U + 0x20U * set;
		put_le(text_buffer + site, W_LUI_A5, 4);
		put_le(text_buffer + site + 4U, W_ADD_A5_TP, 4);
		put_le(text_buffer + site + 8U, W_LW_T0_A5, 4);
		put_le(text_buffer + site + 12U, W_SW_T0_A5, 4);
	}
	memset(data_buffer, 0, sizeof(data_buffer));
	object = new_object();
	text_index = add_text(object, 0x128);
	tdata_index = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, data_buffer, 0x10);
	add_section(object, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 64, NULL, 0x40);

	/* The thread-local symbol, or an ordinary one when the case asks for the mistake. */
	if (use_tls_symbol != 0)
		symbol = zc_obj_add_symbol(object, "tv", ZC_STB_GLOBAL, ZC_STT_TLS, tdata_index, 8, 4);
	else
		symbol = zc_obj_add_symbol(object, "tv", ZC_STB_GLOBAL, ZC_STT_OBJECT, text_index, 0x80, 4);
	for (set = 0; set < 2; set++) {
		site = 0x10U + 0x20U * set;
		addend = 0;
		if (set == 1)
			addend = 0x7F8;
		zc_obj_add_reloc(object, text_index, site, tls_type, symbol, addend);
		zc_obj_add_reloc(object, text_index, site + 4U, ZC_R_RISCV_TPREL_ADD, symbol, addend);
		zc_obj_add_reloc(object, text_index, site + 8U, ZC_R_RISCV_TPREL_LO12_I, symbol, addend);
		zc_obj_add_reloc(object, text_index, site + 12U, ZC_R_RISCV_TPREL_LO12_S, symbol, addend);
	}

	/* The object. */
	return object;
}

/*
 * R_RISCV_TPREL_HI20, _LO12_I, _LO12_S and _ADD: the local-exec model.  The value is the offset from
 * the thread pointer plus the addend; the add is a marker and is left alone.  The tree's
 * loader puts the first byte of the template at tp plus (p_vaddr mod p_align) (variant I, no gap),
 * so for a symbol x bytes into the template the offset is
 * (p_vaddr mod p_align) + x: with .tdata at 0x12010 and a 16-byte alignment, a symbol at
 * 0x12018 is at 0 + 8 = 8, and with .tdata at 0x12018 and a 64-byte alignment it is 24 + 8 = 32.
 * The program header of the output gives p_vaddr and p_align.
 */
static void
test_ldrv_tls_le(void)
{
	static const struct shared_symbol library[1] = {
		{ "tw", 0x16, 1, 0, 4 }
	};
	struct linked result;
	struct zc_obj *object;
	struct segment_view tls;
	struct section_view text;
	struct section_view tdata;
	uint32_t text_index;
	uint32_t symbol;
	uint64_t padding;
	uint64_t place;
	uint64_t offset;
	uint32_t lui;
	uint32_t lw;
	uint32_t sw;
	uint32_t add;
	int64_t value;
	unsigned set;
	unsigned kind;
	enum lk_output_kind kinds[2];
	static struct lk_ctx context;
	struct lk_input_section isection;
	struct zc_obj_section osection;
	struct zc_obj_reloc reloc;
	struct lk_reloc_site site;
	unsigned char field[4];
	int status;

	/* A static executable and a position-independent executable put the template at a fixed offset from tp. */
	kinds[0] = LK_OUTPUT_EXEC;
	kinds[1] = LK_OUTPUT_PIE;
	for (kind = 0; kind < 2; kind++) {
		object = make_local_exec_object(ZC_R_RISCV_TPREL_HI20, 1);
		link_inputs(&result, kinds[kind], &object, 1, 0);
		free_object(object);
		CHECK_I64(result.status, 0);
		if (result.status != 0)
			continue;
		text = need_section(&result, ".text");
		tdata = need_section(&result, ".tdata");
		CHECK(find_segment(&result, ZC_PT_TLS, &tls) != 0);
		CHECK_U64(tls.align, 64);
		CHECK_U64(tls.vaddr, tdata.address);

		/* The linker puts the template at the start of its own page, so the padding is 0 here; the case with a padding follows below. */
		padding = tls.vaddr & (tls.align - 1U);

		/* Both sets: the offset is padding + 8 + addend. */
		for (set = 0; set < 2; set++) {
			place = text.address + 0x10U + 0x20U * set;
			lui = (uint32_t)word_at(&result, place, 4);
			add = (uint32_t)word_at(&result, place + 4U, 4);
			lw = (uint32_t)word_at(&result, place + 8U, 4);
			sw = (uint32_t)word_at(&result, place + 12U, 4);
			offset = padding + 8U + ((set == 0) ? 0U : 0x7F8U);

			/* The marker is untouched, and the registers of the other words stay. */
			CHECK_U64(add, W_ADD_A5_TP);
			CHECK_U64(lui & 0xFFFU, W_LUI_A5);
			CHECK_U64(lw & 0xFFFFFU, W_LW_T0_A5);
			CHECK_U64(sw & 0x01FFF07FU, W_SW_T0_A5);

			/* The offset the instructions make: the lui's upper part plus the lower part of the load and the store. */
			value = upper_value(lui) + lower_value(lw);
			CHECK_I64(value, (int64_t)offset);
			CHECK_I64(upper_value(lui) + lower_value(sw), (int64_t)offset);
		}

		/* The first set has no carry; the second makes the offset 0x800 and more, so the upper part is 1. */
		CHECK_U64(word_at(&result, text.address + 0x10U, 4), W_LUI_A5);
		CHECK_U64(word_at(&result, text.address + 0x30U, 4), W_LUI_A5 | 0x1000U);
		release(&result);
	}

	/*
	 * A template that does not start on its alignment: .tdata at 0x12018 with a 64-byte alignment puts
	 * the first byte at tp + 0x18 (0x12018 & 63), so a symbol at 0x12020 is at 0x18 + 8 = 32.  The
	 * relocations are applied to a context made by hand.
	 */
	memset(&context, 0, sizeof(context));
	context.target = &zc_target_riscv64;
	context.tls_address = 0x12018;
	context.tls_align = 64;
	CHECK_I64(lk_tls_tp_offset(&context, 0x12020), 32);
	for (set = 0; set < 3; set++) {
		memset(&osection, 0, sizeof(osection));
		osection.size = 0x100;
		memset(&isection, 0, sizeof(isection));
		isection.section = &osection;
		memset(&reloc, 0, sizeof(reloc));
		memset(&site, 0, sizeof(site));
		site.section = &isection;
		site.reloc = &reloc;
		site.value = 0x12020;
		site.bytes = field;

		/* The addend 0x7e0 makes the offset 0x800: the upper part 1 and the lower part -0x800 (0x800 as 12 bits); it would be 0x7e8 and no carry from the symbol's offset in the template (8) alone. */
		reloc.addend = (set == 2) ? 0x7E0 : 0;
		put_le(field, W_LUI_A5, 4);
		reloc.type = ZC_R_RISCV_TPREL_HI20;
		status = rv_reloc_apply(&context, &site);
		CHECK_I64(status, 0);
		CHECK_U64(le(field, 4), (set == 2) ? 0x000017B7U : 0x000007B7U);
		put_le(field, W_LW_T0_A5, 4);
		reloc.type = ZC_R_RISCV_TPREL_LO12_I;
		status = rv_reloc_apply(&context, &site);
		CHECK_I64(status, 0);
		CHECK_U64(le(field, 4), (set == 2) ? 0x8007A283U : 0x0207A283U);
		put_le(field, W_SW_T0_A5, 4);
		reloc.type = ZC_R_RISCV_TPREL_LO12_S;
		status = rv_reloc_apply(&context, &site);
		CHECK_I64(status, 0);
		CHECK_U64(le(field, 4), (set == 2) ? 0x8057A023U : 0x0257A023U);
	}

	/* A local-exec relocation against an ordinary symbol is an error. */
	object = make_local_exec_object(ZC_R_RISCV_TPREL_HI20, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_RISCV_TPREL_HI20 against the symbol `tv', which is not thread-local"));

	/* A thread-local symbol of a shared object has no offset known at link time: an error in a position-independent executable. */
	make_shared("libtw.so", library, 1);
	memset(text_buffer, 0, TEXT_SMALL);
	put_le(text_buffer + 0x10, W_LUI_A5, 4);
	object = new_object();
	text_index = add_text(object, 0x100);
	symbol = zc_obj_add_symbol(object, "tw", ZC_STB_GLOBAL, ZC_STT_TLS, ZC_OBJ_UNDEF, 0, 0);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_TPREL_HI20, symbol, 0);
	link_inputs(&result, LK_OUTPUT_PIE, &object, 1, 1);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_RISCV_TPREL_HI20 against `tw', which is found at run time"));

	/* A shared object cannot use it: the template's place from tp is only fixed in an executable. */
	object = make_local_exec_object(ZC_R_RISCV_TPREL_HI20, 1);
	link_inputs(&result, LK_OUTPUT_SHARED, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "local-exec TLS in a shared object"));

	/* An ordinary relocation against a thread-local symbol is an error: its address is not a place in memory. */
	object = make_local_exec_object(ZC_R_RISCV_32, 1);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "against the thread-local symbol `tv'"));
}

/* Builds an object for the initial-exec cases: an auipc and an ld through tp's slot at 0x10 (against tv, a thread-local symbol at 0 of .tdata, hidden when asked) and, when asked, at 0x20 (against tw, a symbol of the shared object). */
static struct zc_obj *
make_initial_exec_object(
	int external,
	int hide_tv)
{
	struct zc_obj *object;
	uint32_t text_index;
	uint32_t tdata_index;
	uint32_t symbol;
	uint32_t label;
	unsigned group;

	/* The code: an auipc and an ld for each symbol. */
	memset(text_buffer, 0, TEXT_SMALL);
	for (group = 0; group < 2; group++) {
		put_le(text_buffer + 0x10U + 0x10U * group, W_AUIPC_A5, 4);
		put_le(text_buffer + 0x14U + 0x10U * group, W_LD_A5, 4);
	}
	memset(data_buffer, 0, sizeof(data_buffer));
	object = new_object();
	text_index = add_text(object, 0x100);
	tdata_index = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, data_buffer, 0x10);

	/* The first pair is for tv, with its slot. */
	symbol = zc_obj_add_symbol(object, "tv", ZC_STB_GLOBAL, ZC_STT_TLS, tdata_index, 8, 4);
	if (hide_tv != 0)
		make_hidden(object, symbol);
	label = add_label(object, "label", text_index, 0x10);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_TLS_GOT_HI20, symbol, 0);
	zc_obj_add_reloc(object, text_index, 0x14, ZC_R_RISCV_PCREL_LO12_I, label, 0);

	/* The second pair is for tw of the shared object. */
	if (external != 0) {
		symbol = zc_obj_add_symbol(object, "tw", ZC_STB_GLOBAL, ZC_STT_TLS, ZC_OBJ_UNDEF, 0, 0);
		label = add_label(object, "label2", text_index, 0x20);
		zc_obj_add_reloc(object, text_index, 0x20, ZC_R_RISCV_TLS_GOT_HI20, symbol, 0);
		zc_obj_add_reloc(object, text_index, 0x24, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	}

	/* The object. */
	return object;
}

/*
 * R_RISCV_TLS_GOT_HI20 (with the pc-relative low part): the initial-exec model.  The pair reaches
 * a GOT slot that holds the offset from the thread pointer.  In an executable the offset of the
 * program's own symbol is a constant ((p_vaddr mod p_align) + 8 for tv, 8 bytes into the
 * template) that is written into the slot; for a symbol of the shared object the slot starts as 0
 * and an R_RISCV_TLS_TPREL64 relocation against the symbol fills it.  In a shared object the
 * slot is filled by the loader (TPREL64 with the symbol, or with no symbol and the offset
 * inside the template as the addend for a symbol that binds here) and the object is marked for a
 * static template (DF_STATIC_TLS).
 */
static void
test_ldrv_tls_ie_static_and_dynamic(void)
{
	static const struct shared_symbol library[1] = {
		{ "tw", 0x16, 1, 0, 4 }
	};
	struct linked result;
	struct zc_obj *object;
	struct section_view text;
	struct section_view got;
	struct segment_view tls;
	struct rela_view rela;
	uint64_t place;
	uint64_t slot;
	uint64_t flags;
	uint64_t offset;
	int found;

	/* A static executable: the slot holds the constant offset, and nothing is left to the loader. */
	object = make_initial_exec_object(0, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		CHECK(find_segment(&result, ZC_PT_TLS, &tls) != 0);
		CHECK_U64(got.size, 8);
		place = text.address + 0x10U;
		slot = pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4));
		CHECK_U64(slot, got.address);
		offset = (tls.vaddr & (tls.align - 1U)) + 8U;
		CHECK_U64(word_at(&result, slot, 8), offset);
		CHECK_U64(rela_count(&result, ".rela.dyn"), 0);

		/* The words keep the registers: auipc a5 and ld a5, 0(a5). */
		CHECK_U64(word_at(&result, place, 4) & 0xFFFU, 0x797);
		CHECK_U64(word_at(&result, place + 4U, 4) & 0xFFFFFU, W_LD_A5);
		release(&result);
	}

	/* A position-independent executable: the own symbol's slot holds the constant, tw's slot is for the loader. */
	make_shared("libtw.so", library, 1);
	object = make_initial_exec_object(1, 0);
	link_inputs(&result, LK_OUTPUT_PIE, &object, 1, 1);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		CHECK(find_segment(&result, ZC_PT_TLS, &tls) != 0);
		CHECK_U64(got.size, 16);
		place = text.address + 0x10U;
		slot = pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4));
		CHECK_U64(slot, got.address);
		offset = (tls.vaddr & (tls.align - 1U)) + 8U;
		CHECK_U64(word_at(&result, slot, 8), offset);
		found = rela_at(&result, ".rela.dyn", slot, &rela);
		CHECK_I64(found, 0);
		place = text.address + 0x20U;
		slot = pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4));
		CHECK_U64(slot, got.address + 8U);
		found = rela_at(&result, ".rela.dyn", slot, &rela);
		CHECK_I64(found, 1);
		CHECK_U64(rela.type, R_TPREL64);
		CHECK_STR(dynsym_name(&result, rela.symbol), "tw");
		CHECK_I64(rela.addend, 0);
		CHECK_U64(word_at(&result, slot, 8), 0);

		/* An executable's block is placed by the program loader, so the flag for a static template is not set. */
		CHECK(dynamic_find(&result, T_FLAGS, &flags) != 0);
		CHECK_U64(flags & DF_STATIC_TLS, 0);
		release(&result);
	}

	/* A shared object with tv hidden: the loader fills the slot (TPREL64, no symbol, the offset inside the template, 8, as the addend) and the template is static. */
	object = make_initial_exec_object(0, 1);
	link_inputs(&result, LK_OUTPUT_SHARED, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		place = text.address + 0x10U;
		slot = pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4));
		CHECK_U64(slot, got.address);
		found = rela_at(&result, ".rela.dyn", slot, &rela);
		CHECK_I64(found, 1);
		CHECK_U64(rela.type, R_TPREL64);
		CHECK_U64(rela.symbol, 0);
		CHECK_I64(rela.addend, 8);
		CHECK(dynamic_find(&result, T_FLAGS, &flags) != 0);
		CHECK_U64(flags & DF_STATIC_TLS, DF_STATIC_TLS);
		release(&result);
	}

	/* A shared object with tv visible: another module may replace it, so the relocation names it. */
	object = make_initial_exec_object(0, 0);
	link_inputs(&result, LK_OUTPUT_SHARED, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		found = rela_at(&result, ".rela.dyn", got.address, &rela);
		CHECK_I64(found, 1);
		CHECK_U64(rela.type, R_TPREL64);
		CHECK_STR(dynsym_name(&result, rela.symbol), "tv");
		CHECK_I64(rela.addend, 0);
		CHECK(dynamic_find(&result, T_FLAGS, &flags) != 0);
		CHECK_U64(flags & DF_STATIC_TLS, DF_STATIC_TLS);
		release(&result);
	}
}

/*
 * R_RISCV_TLS_GD_HI20 (auipc a0, then addi a0, a0, lo with PCREL_LO12_I, then a call of
 * __tls_get_addr through the PLT): the general-dynamic model in a shared object.  The pair reaches
 * the first of two GOT slots (the module number, then the offset in the module's block).
 *
 * A symbol another module may replace gets R_RISCV_TLS_DTPMOD64 and R_RISCV_TLS_DTPREL64
 * relocations against it (the slots start as 0; the loader subtracts the 0x800 bias of the
 * DTP offset itself).  A hidden symbol binds here: DTPMOD64 with no symbol fills the first slot, and
 * the second holds the offset in the module's block less 0x800 ([RVPSABI] "Thread Local Storage"):
 * 8 - 0x800 = -0x7f8 for the symbol 8 bytes into .tdata, 0xfffffffffffff808 as 64 bits.
 */
static void
test_ldrv_tls_gd_dynamic_local_and_preemptible(void)
{
	struct linked result;
	struct zc_obj *object;
	struct section_view text;
	struct section_view got;
	struct section_view plt;
	struct rela_view rela;
	uint32_t text_index;
	uint32_t tdata_index;
	uint32_t symbol;
	uint32_t label;
	uint32_t call;
	uint64_t place;
	uint64_t slot;
	int found;

	/* Two groups at 0x10 (against tl, which may be replaced) and 0x30 (against th, hidden): the auipc, the addi and the call. */
	memset(text_buffer, 0, TEXT_SMALL);
	put_le(text_buffer + 0x10, W_AUIPC_A0, 4);
	put_le(text_buffer + 0x14, W_ADDI_A0, 4);
	put_le(text_buffer + 0x18, W_AUIPC_RA, 4);
	put_le(text_buffer + 0x1C, W_JALR_RA, 4);
	put_le(text_buffer + 0x30, W_AUIPC_A0, 4);
	put_le(text_buffer + 0x34, W_ADDI_A0, 4);
	put_le(text_buffer + 0x38, W_AUIPC_RA, 4);
	put_le(text_buffer + 0x3C, W_JALR_RA, 4);
	memset(data_buffer, 0, sizeof(data_buffer));
	object = new_object();
	text_index = add_text(object, 0x100);
	tdata_index = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, data_buffer, 0x10);
	call = add_global(object, "__tls_get_addr", ZC_STT_FUNC, ZC_OBJ_UNDEF, 0);
	symbol = zc_obj_add_symbol(object, "tl", ZC_STB_GLOBAL, ZC_STT_TLS, tdata_index, 0, 4);
	label = add_label(object, "label1", text_index, 0x10);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_TLS_GD_HI20, symbol, 0);
	zc_obj_add_reloc(object, text_index, 0x14, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	zc_obj_add_reloc(object, text_index, 0x18, ZC_R_RISCV_CALL_PLT, call, 0);
	symbol = zc_obj_add_symbol(object, "th", ZC_STB_GLOBAL, ZC_STT_TLS, tdata_index, 8, 4);
	make_hidden(object, symbol);
	label = add_label(object, "label2", text_index, 0x30);
	zc_obj_add_reloc(object, text_index, 0x30, ZC_R_RISCV_TLS_GD_HI20, symbol, 0);
	zc_obj_add_reloc(object, text_index, 0x34, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	zc_obj_add_reloc(object, text_index, 0x38, ZC_R_RISCV_CALL_PLT, call, 0);
	link_inputs(&result, LK_OUTPUT_SHARED, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status != 0)
		return;
	text = need_section(&result, ".text");
	got = need_section(&result, ".got");
	plt = need_section(&result, ".plt");

	/* Two pairs of slots, and one PLT entry for __tls_get_addr that both calls use. */
	CHECK_U64(got.size, 8U * 4U + 8U);
	CHECK_U64(plt.size, 16);

	/* The pair against tl reaches the first slot; DTPMOD64 and DTPREL64 name tl. */
	place = text.address + 0x10U;
	slot = pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4));
	found = rela_at(&result, ".rela.dyn", slot, &rela);
	CHECK_I64(found, 1);
	CHECK_U64(rela.type, R_DTPMOD64);
	CHECK_STR(dynsym_name(&result, rela.symbol), "tl");
	CHECK_U64(word_at(&result, slot, 8), 0);
	found = rela_at(&result, ".rela.dyn", slot + 8U, &rela);
	CHECK_I64(found, 1);
	CHECK_U64(rela.type, R_DTPREL64);
	CHECK_STR(dynsym_name(&result, rela.symbol), "tl");
	CHECK_I64(rela.addend, 0);
	CHECK_U64(word_at(&result, slot + 8U, 8), 0);
	CHECK(slot >= got.address);
	CHECK(slot + 16U <= got.address + got.size);

	/* The pair against th reaches another pair of slots: DTPMOD64 with no symbol, and the offset less 0x800 stored in the second slot, which has no relocation. */
	place = text.address + 0x30U;
	slot = pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4));
	CHECK(slot >= got.address);
	CHECK(slot + 16U <= got.address + got.size);
	found = rela_at(&result, ".rela.dyn", slot, &rela);
	CHECK_I64(found, 1);
	CHECK_U64(rela.type, R_DTPMOD64);
	CHECK_U64(rela.symbol, 0);
	found = rela_at(&result, ".rela.dyn", slot + 8U, &rela);
	CHECK_I64(found, 0);
	CHECK_U64(word_at(&result, slot + 8U, 8), 0xFFFFFFFFFFFFF808U);
	CHECK_U64(word_at(&result, slot, 8), 0);

	/* The call of __tls_get_addr goes through its PLT entry, which has a JUMP_SLOT relocation against the name. */
	CHECK_U64(rela_count(&result, ".rela.plt"), 1);
	rela_entry(&result, ".rela.plt", 0, &rela);
	CHECK_U64(rela.type, R_JUMP_SLOT);
	CHECK_STR(dynsym_name(&result, rela.symbol), "__tls_get_addr");
	place = text.address + 0x18U;
	CHECK_U64(pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4)), plt.address);
	place = text.address + 0x38U;
	CHECK_U64(pair_target(place, (uint32_t)word_at(&result, place, 4), (uint32_t)word_at(&result, place + 4U, 4)), plt.address);
	release(&result);
}

/*
 * R_RISCV_TLS_GD_HI20 in a static link: the library of the tree has no __tls_get_addr and the psABI
 * defines no rewriting of the sequence, so the link is refused with a message that says why.
 */
static void
test_ldrv_tls_gd_static_error(void)
{
	struct linked result;
	struct zc_obj *object;
	uint32_t text_index;
	uint32_t tdata_index;
	uint32_t symbol;
	uint32_t label;

	/* An auipc and an addi against a thread-local symbol of the program. */
	memset(text_buffer, 0, TEXT_SMALL);
	put_le(text_buffer + 0x10, W_AUIPC_A0, 4);
	put_le(text_buffer + 0x14, W_ADDI_A0, 4);
	memset(data_buffer, 0, sizeof(data_buffer));
	object = new_object();
	text_index = add_text(object, 0x100);
	tdata_index = add_section(object, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 8, data_buffer, 0x10);
	symbol = zc_obj_add_symbol(object, "tl", ZC_STB_GLOBAL, ZC_STT_TLS, tdata_index, 0, 4);
	label = add_label(object, "label", text_index, 0x10);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_TLS_GD_HI20, symbol, 0);
	zc_obj_add_reloc(object, text_index, 0x14, ZC_R_RISCV_PCREL_LO12_I, label, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "general-dynamic TLS in a static link (R_RISCV_TLS_GD_HI20 against `tl')"));
	CHECK(contains(result.message, "(.text+0x10)"));
}

/*
 * R_RISCV_ALIGN marks padding that only a linker that shortens it can make right, which this one
 * does not do, so it is refused and the message says how to build the input.  R_RISCV_RELAX asks
 * for an optimization and is skipped: the pair it sits next to is linked as it is, and so is a
 * relocation of type NONE.
 */
static void
test_ldrv_align_error(void)
{
	struct linked result;
	struct zc_obj *object;
	struct section_view text;
	uint32_t text_index;
	uint32_t target;
	uint32_t nowhere;

	/* An alignment relocation at the start of padding is an error. */
	memset(text_buffer, 0, TEXT_SMALL);
	object = new_object();
	text_index = add_text(object, 0x100);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_ALIGN, 0, 4);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "input assembled with linker relaxation (R_RISCV_ALIGN); rebuild it with -mno-relax"));
	CHECK(contains(result.message, "(.text+0x10)"));

	/* A call pair with a hint and a NONE next to it: the same words as without them (V = 0x12345: upper 0x12, lower 0x345). */
	memset(text_buffer, 0, 0x20000);
	put_le(text_buffer + 0x10, W_AUIPC_RA, 4);
	put_le(text_buffer + 0x14, W_JALR_RA, 4);
	object = new_object();
	text_index = add_text(object, 0x20000);
	target = add_global(object, "target", ZC_STT_FUNC, text_index, 0x12355);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_CALL_PLT, target, 0);
	zc_obj_add_reloc(object, text_index, 0x10, ZC_R_RISCV_RELAX, 0, 0);
	zc_obj_add_reloc(object, text_index, 0x20, ZC_R_RISCV_NONE, target, 0);
	zc_obj_add_reloc(object, text_index, 0x24, ZC_R_RISCV_RELAX, target, 0);

	/* A hint or a NONE against a name nothing defines is no use of the name: it is not reported as undefined. */
	nowhere = add_global(object, "nowhere", ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0);
	zc_obj_add_reloc(object, text_index, 0x28, ZC_R_RISCV_RELAX, nowhere, 0);
	zc_obj_add_reloc(object, text_index, 0x2C, ZC_R_RISCV_NONE, nowhere, 0);
	link_static(&result, object);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		CHECK_U64(word_at(&result, text.address + 0x10U, 4), 0x00012097U);
		CHECK_U64(word_at(&result, text.address + 0x14U, 4), 0x345080E7U);
		release(&result);
	}
}

/* Builds an object with the given e_flags whose relocation is in the section named: a jal to a label of the same section. */
static struct zc_obj *
make_flags_object(
	uint32_t e_flags,
	int with_entry,
	int reloc_in_second_section,
	int debug_first)
{
	struct zc_obj *object;
	uint32_t text_index;
	uint32_t second_index;
	uint32_t debug_index;
	uint32_t label;
	uint32_t relocated;

	/* The code: a nop, and two jals to the word after each. */
	memset(text_buffer, 0, TEXT_SMALL);
	put_le(text_buffer + 0x10, W_JAL, 4);
	put_le(text_buffer + 0x20, W_JAL, 4);
	object = new_object();
	object->elf_flags = e_flags;

	/* A section the output leaves out (not allocated) that has a relocation too, ahead of the code. */
	if (debug_first != 0) {
		debug_index = add_section(object, ".debug_info", ZC_SHT_PROGBITS, 0, 1, text_buffer, 0x40);
		label = add_label(object, "debug_label", debug_index, 0x20);
		zc_obj_add_reloc(object, debug_index, 0x10, ZC_R_RISCV_32, label, 0);
	}
	if (with_entry != 0) {
		text_index = add_text(object, 0x40);
	} else {
		put_le(text_buffer, W_NOP, 4);
		text_index = add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, text_buffer, 0x40);
	}

	/* The relocation, in the code section or in a second one that follows it. */
	relocated = text_index;
	if (reloc_in_second_section != 0) {
		second_index = add_section(object, ".text.more", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, text_buffer, 0x40);
		relocated = second_index;
	}
	label = add_label(object, "label", relocated, 0x14);
	zc_obj_add_reloc(object, relocated, 0x10, ZC_R_RISCV_JAL, label, 0);
	label = add_label(object, "label2", relocated, 0x24);
	zc_obj_add_reloc(object, relocated, 0x20, ZC_R_RISCV_JAL, label, 0);

	/* The object. */
	return object;
}

/*
 * The e_flags of the inputs: every object must have the floating-point ABI of the first one (bits 1
 * and 2 = 0 soft, 2 single, 4 double, 6 quad), which the output's e_flags get, and the embedded
 * register set (RVE, 0x8) is refused ([RVPSABI] "File Header").  The compressed bit (0x1) of any
 * input is carried to the output.  The RVE check is made on the first relocation of an input,
 * wherever it is in the input; the ABI of an object with no relocation is checked too.
 */
static void
test_ldrv_flags(void)
{
	static const struct {
		uint32_t flags;
		uint32_t output;
	} alone[] = {
		/* Soft float: the output has no floating-point ABI. */
		{ 0x0, 0x0 },
		/* Soft float with compressed instructions. */
		{ 0x1, 0x1 },
		/* Single, double and quad. */
		{ 0x2, 0x2 },
		{ 0x4, 0x4 },
		{ 0x6, 0x6 }
	};
	static const struct {
		uint32_t first;
		uint32_t second;
		const char *message;
	} mixed[] = {
		{ 0x4, 0x0, "can't link soft-float modules with double-float modules (e_flags 0x0)" },
		{ 0x0, 0x4, "can't link double-float modules with soft-float modules (e_flags 0x4)" },
		{ 0x4, 0x2, "can't link single-float modules with double-float modules (e_flags 0x2)" },
		{ 0x6, 0x4, "can't link double-float modules with quad-float modules (e_flags 0x4)" }
	};
	struct linked result;
	struct zc_obj *objects[2];
	uint32_t text_index;
	size_t index;

	/* An input alone gives the output its ABI. */
	for (index = 0;
	     index < ZC_COUNTOF(alone);
	     index++) {
		objects[0] = make_flags_object(alone[index].flags, 1, 0, 0);
		link_static(&result, objects[0]);
		free_object(objects[0]);
		CHECK_I64(result.status, 0);
		if (result.status == 0) {
			CHECK_U64(le(result.bytes + 0x30, 4), alone[index].output);
			release(&result);
		}
	}

	/* Two ABIs are an error that names the object which differs from the first one. */
	for (index = 0;
	     index < ZC_COUNTOF(mixed);
	     index++) {
		objects[0] = make_flags_object(mixed[index].first, 1, 0, 0);
		objects[1] = make_flags_object(mixed[index].second, 0, 0, 0);
		link_inputs(&result, LK_OUTPUT_EXEC, objects, 2, 0);
		free_object(objects[0]);
		free_object(objects[1]);
		CHECK_I64(result.status, -1);
		CHECK(contains(result.message, mixed[index].message));
		CHECK(contains(result.message, "a.o"));
		CHECK_U64(count_of(result.message, "can't link"), 1);
	}

	/* An object without a relocation is held to the ABI as well. */
	objects[0] = make_flags_object(0x4, 1, 0, 0);
	objects[1] = new_object();
	objects[1]->elf_flags = 0x0;
	put_le(text_buffer, W_NOP, 4);
	text_index = add_section(objects[1], ".text.plain", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, text_buffer, 0x40);
	CHECK(text_index != 0);
	link_inputs(&result, LK_OUTPUT_EXEC, objects, 2, 0);
	free_object(objects[0]);
	free_object(objects[1]);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "can't link soft-float modules with double-float modules"));

	/* A relocatable output of soft-float objects keeps their ABI. */
	objects[0] = make_flags_object(0x0, 1, 0, 0);
	link_inputs(&result, LK_OUTPUT_RELOCATABLE, objects, 1, 0);
	free_object(objects[0]);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		CHECK_U64(le(result.bytes + 0x30, 4), 0x0);
		release(&result);
	}

	/* The embedded register set is refused once for the object, at its first relocation. */
	objects[0] = make_flags_object(0xC, 1, 0, 0);
	link_static(&result, objects[0]);
	free_object(objects[0]);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "RV64E"));
	CHECK(contains(result.message, "a.o(.text+0x10)"));
	CHECK_U64(count_of(result.message, "RV64E"), 1);

	/* A relocation of a section the output leaves out comes first in the object, and does not take the place of the first: the flags are still checked. */
	objects[0] = make_flags_object(0xC, 1, 0, 1);
	link_static(&result, objects[0]);
	free_object(objects[0]);
	CHECK_I64(result.status, -1);
	CHECK_U64(count_of(result.message, "RV64E"), 1);

	/* The relocation in a second section of the input is checked as well. */
	objects[0] = make_flags_object(0xC, 1, 1, 0);
	link_static(&result, objects[0]);
	free_object(objects[0]);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "a.o(.text.more+0x10)"));

	/* No input uses compressed instructions: the output says so. */
	objects[0] = make_flags_object(0x4, 1, 0, 0);
	link_static(&result, objects[0]);
	free_object(objects[0]);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		CHECK_U64(le(result.bytes + 0x30, 4), 0x4);
		release(&result);
	}

	/* One of the two uses them: the flag is the or of the inputs'. */
	objects[0] = make_flags_object(0x4, 1, 0, 0);
	objects[1] = make_flags_object(0x5, 0, 0, 0);
	link_inputs(&result, LK_OUTPUT_EXEC, objects, 2, 0);
	free_object(objects[0]);
	free_object(objects[1]);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		CHECK_U64(le(result.bytes + 0x30, 4), 0x5);
		release(&result);
	}

	/* The flag of the first input alone is carried too. */
	objects[0] = make_flags_object(0x5, 1, 0, 0);
	objects[1] = make_flags_object(0x4, 0, 0, 0);
	link_inputs(&result, LK_OUTPUT_EXEC, objects, 2, 0);
	free_object(objects[0]);
	free_object(objects[1]);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		CHECK_U64(le(result.bytes + 0x30, 4), 0x5);
		release(&result);
	}
}

/*
 * A relocation number the table of the psABI does not give, or that a program of this tree
 * never needs (a number in a gap, the copy and the irelative of the loader, the compressed lui, the
 * ULEB128 pair of debugging information), is refused with a message that names it.
 */
static void
test_ldrv_unknown_type(void)
{
	static const struct {
		uint32_t type;
		const char *message;
	} cases[] = {
		{ 99, "unsupported riscv64 relocation R_RISCV_99" },
		{ 41, "unsupported riscv64 relocation R_RISCV_41" },
		{ ZC_R_RISCV_IRELATIVE, "unsupported riscv64 relocation R_RISCV_IRELATIVE" },
		{ ZC_R_RISCV_COPY, "unsupported riscv64 relocation R_RISCV_COPY" },
		{ ZC_R_RISCV_RVC_LUI, "unsupported riscv64 relocation R_RISCV_RVC_LUI" },
		{ ZC_R_RISCV_TLS_DTPMOD64, "unsupported riscv64 relocation R_RISCV_TLS_DTPMOD64" },
		{ 60, "unsupported relocation R_RISCV_SET_ULEB128 in a section the output keeps" },
		{ 61, "unsupported relocation R_RISCV_SUB_ULEB128 in a section the output keeps" }
	};
	struct single spec;
	struct linked result;
	size_t index;
	int status;

	/* Each is a link of one object with one relocation of that number. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		memset(&spec, 0, sizeof(spec));
		spec.type = cases[index].type;
		spec.text_size = TEXT_SMALL;
		spec.site = 0x10;
		spec.width = 4;
		spec.word0 = W_NOP;
		spec.target = 0x40;
		status = link_single(&result, &spec);
		CHECK_I64(status, -1);
		CHECK(contains(result.message, cases[index].message));
		CHECK(contains(result.message, "(.text+0x10)"));
	}
}

/*
 * The field of a relocation must lie inside its section: the objects are not trusted, and a
 * relocation placed at the last bytes of a section would write into the next section.  Each
 * case puts a relocation too close to the end of a 0x20-byte section for its field (the pair of a
 * call needs 8 bytes, a branch or a word 4, a 64-bit word 8, a halfword 2), and the same kind
 * at the last place that fits is linked.
 */
static void
test_ldrv_field_bounds(void)
{
	static const struct {
		uint32_t type;
		unsigned width;
		uint64_t last_fit;
		uint64_t first_miss;
		int absolute;
	} cases[] = {
		{ ZC_R_RISCV_CALL_PLT, 8, 0x18, 0x19, 0 },
		{ ZC_R_RISCV_BRANCH, 4, 0x1C, 0x1D, 0 },
		{ ZC_R_RISCV_JAL, 4, 0x1C, 0x1D, 0 },
		{ ZC_R_RISCV_RVC_BRANCH, 2, 0x1E, 0x1F, 0 },
		{ ZC_R_RISCV_RVC_JUMP, 2, 0x1E, 0x1F, 0 },
		{ ZC_R_RISCV_PCREL_HI20, 4, 0x1C, 0x1D, 0 },
		{ ZC_R_RISCV_HI20, 4, 0x1C, 0x1D, 1 },
		{ ZC_R_RISCV_LO12_I, 4, 0x1C, 0x1D, 1 },
		{ ZC_R_RISCV_LO12_S, 4, 0x1C, 0x1D, 1 },
		{ ZC_R_RISCV_32, 4, 0x1C, 0x1D, 1 },
		{ ZC_R_RISCV_64, 8, 0x18, 0x19, 1 },
		{ ZC_R_RISCV_ADD16, 2, 0x1E, 0x1F, 1 },
		{ ZC_R_RISCV_SUB32, 4, 0x1C, 0x1D, 1 },
		{ ZC_R_RISCV_ADD64, 8, 0x18, 0x19, 1 },
		{ ZC_R_RISCV_SET8, 1, 0x1F, 0x20, 1 },
		{ ZC_R_RISCV_32_PCREL, 4, 0x1C, 0x1D, 0 }
	};
	struct linked result;
	struct single spec;
	size_t index;
	int status;

	/* Each case is two links of one object with one relocation: at the last place that fits, and past it. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		memset(&spec, 0, sizeof(spec));
		spec.type = cases[index].type;
		spec.text_size = 0x20;
		spec.width = cases[index].width;
		spec.word0 = W_NOP;
		if (cases[index].width == 1)
			spec.width = 4;
		if (cases[index].width == 2)
			spec.word0 = H_C_J;
		spec.target = 0x4;
		spec.absolute = cases[index].absolute;
		if (cases[index].absolute != 0)
			spec.target = 0x10;

		/* The last place that fits. */
		spec.site = cases[index].last_fit;
		status = link_single(&result, &spec);
		CHECK_I64(status, 0);
		if (status == 0)
			release(&result);

		/* One place later: the field would pass the end of the section. */
		if (cases[index].first_miss < 0x20) {
			spec.site = cases[index].first_miss;
			status = link_single(&result, &spec);
			CHECK_I64(status, -1);
			CHECK(contains(result.message, "extends past the end of the section"));
		}
	}
}

/*
 * Two 2-byte aligned .text objects place the second at offset +2 (not a multiple of 4);
 * BRANCH, JAL, CALL_PLT, PCREL_HI20 and PCREL_LO12_I must all resolve at 2-byte addresses
 * and EF_RISCV_RVC must propagate to the linked executable header.
 */
static void
test_ldrv_two_byte_aligned(void)
{
	struct zc_obj *objects[2];
	struct linked result;
	struct section_view text;
	struct section_view data;
	struct rvdec_inst inst;
	unsigned char first_bytes[2];
	unsigned char second_bytes[24];
	unsigned char data_bytes[4];
	uint32_t sec0;
	uint32_t sec1;
	uint32_t dsec1;
	uint32_t sym_target;
	uint32_t sym_data;
	uint32_t sym_hi;
	uint64_t second_addr;
	uint64_t target_addr;
	uint64_t data_addr;
	uint32_t word;
	int64_t distance;
	int64_t hi;
	int64_t lo;

	/* First object: 2 bytes of c.nop, align 2, EF_RISCV_RVC set. */
	objects[0] = new_object();
	objects[0]->elf_flags |= ZC_EF_RISCV_RVC;
	put_le(first_bytes, 0x0001U, 2);
	sec0 = add_section(objects[0], ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 2, first_bytes, 2);
	zc_obj_add_symbol(objects[0], "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, sec0, 0, 2);

	/* Second object: align 2, relocations at offsets 0, 4, 8, 16, 20 -> all land on 4k+2 in output. */
	objects[1] = new_object();
	memset(second_bytes, 0, sizeof(second_bytes));
	put_le(second_bytes + 0, W_BEQ, 4);
	put_le(second_bytes + 4, W_JAL, 4);
	put_le(second_bytes + 8, W_AUIPC_RA, 4);
	put_le(second_bytes + 12, W_JALR_RA, 4);
	put_le(second_bytes + 16, W_AUIPC_A0, 4);
	put_le(second_bytes + 20, W_ADDI_A0, 4);
	sec1 = add_section(objects[1], ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 2, second_bytes, sizeof(second_bytes));
	memset(data_bytes, 0, sizeof(data_bytes));
	dsec1 = add_section(objects[1], ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, data_bytes, sizeof(data_bytes));
	sym_target = add_global(objects[0], "target_fn", ZC_STT_FUNC, sec0, 0);
	sym_target = zc_obj_add_symbol(objects[1], "target_fn", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
	sym_data = add_global(objects[1], "gvar", ZC_STT_OBJECT, dsec1, 0);
	sym_hi = add_label(objects[1], ".Lp_two", sec1, 16);
	zc_obj_add_reloc(objects[1], sec1, 0, ZC_R_RISCV_BRANCH, sym_target, 0);
	zc_obj_add_reloc(objects[1], sec1, 4, ZC_R_RISCV_JAL, sym_target, 0);
	zc_obj_add_reloc(objects[1], sec1, 8, ZC_R_RISCV_CALL_PLT, sym_target, 0);
	zc_obj_add_reloc(objects[1], sec1, 16, ZC_R_RISCV_PCREL_HI20, sym_data, 0);
	zc_obj_add_reloc(objects[1], sec1, 20, ZC_R_RISCV_PCREL_LO12_I, sym_hi, 0);

	link_inputs(&result, LK_OUTPUT_EXEC, objects, 2, 0);
	free_object(objects[0]);
	free_object(objects[1]);
	CHECK_I64(result.status, 0);
	if (result.status != 0)
		return;

	/* Verifies EF_RISCV_RVC in ELF e_flags (offset 0x30) and 2-byte aligned placement. */
	CHECK((le(result.bytes + 0x30, 4) & ZC_EF_RISCV_RVC) != 0);
	text = need_section(&result, ".text");
	data = need_section(&result, ".data");
	target_addr = text.address;
	second_addr = text.address + 2U;
	data_addr = data.address;
	CHECK_U64(second_addr & 3U, 2U);

	/* Verifies BRANCH at +2 and JAL at +6 point back to target_addr. */
	word = (uint32_t)word_at(&result, second_addr + 0U, 4);
	CHECK_I64(rvdec_decode(word, &inst), 0);
	CHECK_STR(inst.mnemonic, "beq");
	CHECK_I64(inst.op[2].expr.value, (int64_t)target_addr - (int64_t)(second_addr + 0U));

	word = (uint32_t)word_at(&result, second_addr + 4U, 4);
	CHECK_I64(rvdec_decode(word, &inst), 0);
	CHECK_STR(inst.mnemonic, "jal");
	CHECK_I64(inst.op[1].expr.value, (int64_t)target_addr - (int64_t)(second_addr + 4U));

	/* Verifies CALL_PLT at +10 and PCREL pair at +18/+22. */
	distance = (int64_t)target_addr - (int64_t)(second_addr + 8U);
	hi = reference_hi(distance);
	lo = reference_lo(distance);
	word = (uint32_t)word_at(&result, second_addr + 8U, 4);
	CHECK_I64(rvdec_decode(word, &inst), 0);
	CHECK_U64(inst.op[1].expr.value, (uint64_t)(hi & 0xFFFFFU));
	word = (uint32_t)word_at(&result, second_addr + 12U, 4);
	CHECK_I64(rvdec_decode(word, &inst), 0);
	CHECK_I64(inst.op[1].expr.value, lo);

	distance = (int64_t)data_addr - (int64_t)(second_addr + 16U);
	hi = reference_hi(distance);
	lo = reference_lo(distance);
	word = (uint32_t)word_at(&result, second_addr + 16U, 4);
	CHECK_I64(rvdec_decode(word, &inst), 0);
	CHECK_U64(inst.op[1].expr.value, (uint64_t)(hi & 0xFFFFFU));
	word = (uint32_t)word_at(&result, second_addr + 20U, 4);
	CHECK_I64(rvdec_decode(word, &inst), 0);
	CHECK_I64(inst.op[2].expr.value, lo);

	release(&result);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	const char *directory;
	int status;

	/* The files of the tests are in the temporary directory and named after the process. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	sprintf(output_path, "%s/zcc-ldrv-%lu.out", directory, (unsigned long)getpid());
	sprintf(shared_path, "%s/zcc-ldrv-%lu.so", directory, (unsigned long)getpid());

	/* Runs the tests in the order they are written. */
	test_ldrv_branch_jal();
	test_ldrv_rvc_branch_jump();
	test_ldrv_call_plt_static();
	test_ldrv_call_plt_dynamic();
	test_ldrv_pcrel_pair();
	test_ldrv_pcrel_lo_without_hi();
	test_ldrv_got_static_and_pie();
	test_ldrv_abs_hi_lo_static();
	test_ldrv_data_64_pie();
	test_ldrv_add_sub_set();
	test_ldrv_tls_le();
	test_ldrv_tls_ie_static_and_dynamic();
	test_ldrv_tls_gd_dynamic_local_and_preemptible();
	test_ldrv_tls_gd_static_error();
	test_ldrv_align_error();
	test_ldrv_flags();
	test_ldrv_unknown_type();
	test_ldrv_field_bounds();
	test_ldrv_two_byte_aligned();

	/* The shared object file the tests made is no longer needed. */
	remove(shared_path);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_rv");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
