/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of dynamic linking: position-independent executables and shared objects.
 *
 * Each test assembles its inputs with the tree's assembler, links them with lk_link into a
 * file and reads the file back with the small reader below, which shares no code with the
 * linker's output writer.  The expected values are worked out from the gABI (the dynamic
 * section, the hash table, the symbol table and the program headers) and the psABI
 * (relocation types, the GOT and the PLT entry), from the entry sizes the loader needs (24
 * bytes for a symbol and a relocation, 16 for a dynamic entry), and from the layout rules
 * of the linker's design: a section is placed at the address its part and alignment give,
 * so each expected address is the address of a section of the output plus the offset the
 * assembly text gives the label in it.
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
#include "ld/ld.h"

/* The size of the buffers that hold a diagnostic text or a hand-made image. */
#define TEXT_MAX 8192

/* The page size of x86_64. */
#define PAGE 0x1000U

/* The sizes of the entries of the dynamic tables. */
#define SYM_SIZE	24U
#define RELA_SIZE	24U
#define DYN_SIZE	16U

/* The relocation types of x86_64 the dynamic outputs use. */
#define R_64		1U
#define R_GLOB_DAT	6U
#define R_JUMP_SLOT	7U
#define R_RELATIVE	8U
#define R_DTPMOD64	16U
#define R_DTPOFF64	17U
#define R_TPOFF64	18U

/* The dynamic table's tags. */
#define T_NULL		0
#define T_NEEDED	1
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
#define T_PLTREL	20
#define T_DEBUG		21
#define T_JMPREL	23
#define T_INIT_ARRAY	25
#define T_FINI_ARRAY	26
#define T_INIT_ARRAYSZ	27
#define T_FINI_ARRAYSZ	28
#define T_PREINIT_ARRAY	32
#define T_PREINIT_ARRAYSZ	33
#define T_RUNPATH	29
#define T_FLAGS		30

/* The program header types the reader looks for. */
#define P_LOAD		1U
#define P_DYNAMIC	2U
#define P_INTERP	3U
#define P_PHDR		6U
#define P_TLS		7U
#define P_RELRO		0x6474e552U
#define P_STACK		0x6474e551U

/*
 * The result of one link: its status, the diagnostics and the output file as written (NULL
 * when the link failed).
 */
struct linked {
	int status;
	unsigned char *bytes;
	size_t size;
	char message[TEXT_MAX];
};

/*
 * How one link is asked to go.
 */
struct build {
	enum lk_output_kind kind;
	const char *soname;
	const char *runpath;
	int export_dynamic;
	int symbolic_functions;
};

/*
 * What the section header of one output section says.
 */
struct section_view {
	unsigned index;
	uint32_t type;
	uint32_t link;
	uint32_t info;
	uint64_t flags;
	uint64_t address;
	uint64_t offset;
	uint64_t size;
	uint64_t align;
	uint64_t entsize;
};

/*
 * What a program header says.
 */
struct segment_view {
	uint32_t type;
	uint32_t flags;
	uint64_t offset;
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
	unsigned other;
	unsigned shndx;
	uint64_t value;
	uint64_t size;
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
	unsigned other;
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
 * The output file of the links of this program (one at a time) and the directory for the shared objects it makes.
 */
static char output_path[256];
static char shared_path[256];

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

/* Writes a little-endian number of size bytes. */
static void
put_le(
	unsigned char *bytes,
	uint64_t value,
	unsigned size)
{
	unsigned index;

	/* The least significant byte comes first. */
	for (index = 0; index < size; index++)
		bytes[index] = (unsigned char)((value >> (8U * index)) & 0xffU);
}

/* The gABI's hash function, written again here so that the table checks do not use the linker's own. */
static uint32_t
reference_hash(
	const char *name)
{
	const unsigned char *letter;
	uint32_t hash;
	uint32_t high;

	/* Each byte is shifted in four bits at a time and the top four bits are folded back. */
	hash = 0;
	for (letter = (const unsigned char *)name; *letter != 0; letter++) {
		hash = (hash << 4) + *letter;
		high = hash & 0xf0000000U;
		if (high != 0)
			hash ^= high >> 24;
		hash &= ~high;
	}

	/* The hash. */
	return hash;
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

/* Reads what a sink has collected into text. */
static void
read_log(
	FILE *log,
	char *text,
	size_t size)
{
	size_t length;

	/* Rewinds to read. */
	fflush(log);
	rewind(log);
	length = fread(text, 1, size - 1U, log);
	text[length] = '\0';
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

/* Frees an object made by assemble. */
static void
free_object(
	struct zc_obj *object)
{
	/* The tables first, then the structure the test allocated. */
	zc_obj_free(object);
	free(object);
}

/* Assembles a text for x86_64; the text must be accepted. */
static struct zc_obj *
assemble(
	const char *text)
{
	struct zc_diag diag;
	struct zc_obj *object;
	char message[TEXT_MAX];
	FILE *log;
	int status;

	/* An empty object for the target, filled by the assembler. */
	log = open_log(&diag);
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_x86_64);
	status = as_assemble("test.s", text, strlen(text), &zc_target_x86_64, object, &diag);
	read_log(log, message, sizeof(message));
	if (status != 0)
		fprintf(stderr, "assembly of the test text failed:\n%s\n", message);
	CHECK_I64(status, 0);
	fclose(log);

	/* The object. */
	return object;
}

/* Makes the symbol of an assembled object absolute with a value. */
static void
make_absolute(
	struct zc_obj *object,
	const char *name,
	uint64_t value)
{
	struct zc_obj_symbol *symbol;
	uint32_t index;

	/* The symbol the assembler made for the name. */
	index = zc_obj_find_symbol(object, name);
	CHECK(index != ZC_OBJ_NONE);
	symbol = zc_obj_symbol_at(object, index);

	/* It is defined, in no section, with the value. */
	symbol->section = ZC_OBJ_ABS;
	symbol->value = value;
}

/* Writes the bytes of a hand-made file into the shared object path of the test. */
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
 * Builds an ELF64 shared object from hand-chosen sections and returns its size.  sections[0]
 * is the null section; a .shstrtab is added after the last one.  Contents start at offset 64,
 * each on an 8-byte boundary, followed by the section header table.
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

	/* The file header: ELF64, little endian, version 1, ET_DYN, x86-64. */
	image[0] = 0x7f;
	image[1] = 'E';
	image[2] = 'L';
	image[3] = 'F';
	image[4] = 2;
	image[5] = 1;
	image[6] = 1;
	put_le(image + 16, ZC_ET_DYN, 2);
	put_le(image + 18, ZC_EM_X86_64, 2);
	put_le(image + 20, 1, 4);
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
		entry[5] = (unsigned char)symbols[index].other;
		put_le(entry + 6, symbols[index].shndx, 2);
		put_le(entry + 8, symbols[index].value, 8);
		put_le(entry + 16, symbols[index].size, 8);
		strcpy((char *)dynstr + length, symbols[index].name);
		length += strlen(symbols[index].name) + 1U;
	}

	/* The dynamic section: DT_SONAME at offset 1, then the end mark. */
	memset(dynamic, 0, sizeof(dynamic));
	put_le(dynamic + 0, T_SONAME, 8);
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

/* Links in-memory objects and an optional shared object file as the build asks and reads the output back. */
static void
run_link(
	struct linked *result,
	const struct build *build,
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

	/* The options of the build; a shared object has no entry. */
	lk_options_init(&options, &zc_target_x86_64);
	options.kind = build->kind;
	options.output = output_path;
	options.soname = build->soname;
	options.runpath = build->runpath;
	options.export_dynamic = build->export_dynamic;
	options.symbolic_functions = build->symbolic_functions;
	if (build->kind == LK_OUTPUT_SHARED)
		options.entry = NULL;

	/* The objects in the order given, then the shared object. */
	CHECK(count < 3);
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
	if (result->status != 0 && getenv("LDDYN_VERBOSE") != NULL)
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

/* Assembles one text and links it alone, or with the shared object. */
static void
link_text(
	struct linked *result,
	const struct build *build,
	const char *text,
	int with_shared)
{
	struct zc_obj *object;

	/* The object. */
	object = assemble(text);
	run_link(result, build, &object, 1, with_shared);
	free_object(object);
}

/* Frees what run_link read. */
static void
release(
	struct linked *result)
{
	/* The bytes of the output file, if there were any. */
	free(result->bytes);
	result->bytes = NULL;
}

/* The ELF header's e_type of the output. */
static unsigned
file_type(
	const struct linked *result)
{
	/* e_type is at 16. */
	return (unsigned)le(result->bytes + 16, 2);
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

	/* e_shoff at 0x28, e_shnum at 0x3c, e_shstrndx at 0x3e; each header is 64 bytes. */
	table = le(result->bytes + 0x28, 8);
	count = (unsigned)le(result->bytes + 0x3c, 2);
	names_index = (unsigned)le(result->bytes + 0x3e, 2);
	CHECK(table + (uint64_t)count * 64U <= result->size);
	names = result->bytes + le(result->bytes + table + (uint64_t)names_index * 64U + 0x18, 8);

	/* Looks at each section's name. */
	for (index = 1; index < count; index++) {
		header = result->bytes + table + (uint64_t)index * 64U;
		if (strcmp((const char *)names + le(header, 4), name) != 0)
			continue;
		view->index = index;
		view->type = (uint32_t)le(header + 4, 4);
		view->flags = le(header + 8, 8);
		view->address = le(header + 0x10, 8);
		view->offset = le(header + 0x18, 8);
		view->size = le(header + 0x20, 8);
		view->link = (uint32_t)le(header + 0x28, 4);
		view->info = (uint32_t)le(header + 0x2c, 4);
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

/* Returns the header number of a section, 0 when the output has none of that name. */
static unsigned
section_number(
	const struct linked *result,
	const char *name)
{
	struct section_view view;

	/* The number is the index in the header table. */
	memset(&view, 0, sizeof(view));
	if (find_section(result, name, &view) == 0)
		return 0;
	return view.index;
}

/* Finds the nth program header of a type: 1 when found. */
static int
find_segment(
	const struct linked *result,
	uint32_t type,
	unsigned nth,
	struct segment_view *view)
{
	const unsigned char *header;
	uint64_t table;
	unsigned count;
	unsigned index;
	unsigned seen;

	/* e_phoff at 0x20, e_phnum at 0x38; each header is 56 bytes. */
	table = le(result->bytes + 0x20, 8);
	count = (unsigned)le(result->bytes + 0x38, 2);
	CHECK(table + (uint64_t)count * 56U <= result->size);
	seen = 0;
	for (index = 0; index < count; index++) {
		header = result->bytes + table + (uint64_t)index * 56U;
		if ((uint32_t)le(header, 4) != type)
			continue;
		if (seen != nth) {
			seen++;
			continue;
		}
		view->type = type;
		view->flags = (uint32_t)le(header + 4, 4);
		view->offset = le(header + 8, 8);
		view->vaddr = le(header + 16, 8);
		view->filesz = le(header + 32, 8);
		view->memsz = le(header + 40, 8);
		view->align = le(header + 48, 8);
		return 1;
	}

	/* No such program header. */
	return 0;
}

/* Looks up a program header that must exist. */
static struct segment_view
need_segment(
	const struct linked *result,
	uint32_t type,
	unsigned nth)
{
	struct segment_view view;
	int found;

	/* The program header. */
	memset(&view, 0, sizeof(view));
	found = find_segment(result, type, nth, &view);
	CHECK(found == 1);

	/* Its fields. */
	return view;
}

/* Counts the program headers of a type. */
static unsigned
segment_count(
	const struct linked *result,
	uint32_t type)
{
	struct segment_view view;
	unsigned count;

	/* Asks for each in turn until there is none. */
	count = 0;
	while (find_segment(result, type, count, &view) != 0)
		count++;

	/* The number. */
	return count;
}

/* Returns the bytes of the output that show at an address of an allocated section with contents; the address must be inside one. */
static const unsigned char *
bytes_at(
	const struct linked *result,
	uint64_t address)
{
	const unsigned char *header;
	uint64_t table;
	uint64_t section_address;
	uint64_t section_size;
	unsigned count;
	unsigned index;

	/* Looks for an allocated section that holds the address. */
	table = le(result->bytes + 0x28, 8);
	count = (unsigned)le(result->bytes + 0x3c, 2);
	for (index = 1; index < count; index++) {
		header = result->bytes + table + (uint64_t)index * 64U;
		if ((le(header + 8, 8) & 2U) == 0)
			continue;
		if (le(header + 4, 4) == 8U)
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

/* Returns the number of entries of .dynsym. */
static unsigned
dynsym_count(
	const struct linked *result)
{
	struct section_view dynsym;

	/* The table's size over the entry size. */
	dynsym = need_section(result, ".dynsym");
	CHECK_U64(dynsym.size % SYM_SIZE, 0);
	return (unsigned)(dynsym.size / SYM_SIZE);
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
	view->other = entry[5];
	view->shndx = (unsigned)le(entry + 6, 2);
	view->value = le(entry + 8, 8);
	view->size = le(entry + 16, 8);
}

/* Finds a name in .dynsym and returns its index, or 0 when the table has no such name. */
static unsigned
dynsym_find(
	const struct linked *result,
	const char *name,
	struct symbol_view *view)
{
	struct section_view dynstr;
	unsigned count;
	unsigned index;

	/* Looks at each entry after the null one. */
	dynstr = need_section(result, ".dynstr");
	count = dynsym_count(result);
	for (index = 1; index < count; index++) {
		dynsym_entry(result, index, view);
		if (strcmp(string_at(result, &dynstr, view->name), name) == 0)
			return index;
	}

	/* No such name. */
	return 0;
}

/* Returns the number of entries of a relocation section, 0 when the output has no such section. */
static unsigned
rela_count(
	const struct linked *result,
	const char *name)
{
	struct section_view section;

	/* The size over the entry size. */
	if (find_section(result, name, &section) == 0)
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

/* Returns the number of entries of .dynamic. */
static unsigned
dynamic_count(
	const struct linked *result)
{
	struct section_view dynamic;

	/* The size over the entry size. */
	dynamic = need_section(result, ".dynamic");
	CHECK_U64(dynamic.size % DYN_SIZE, 0);
	return (unsigned)(dynamic.size / DYN_SIZE);
}

/* Reads one entry of .dynamic. */
static void
dynamic_entry(
	const struct linked *result,
	unsigned index,
	int64_t *tag,
	uint64_t *value)
{
	struct section_view dynamic;
	const unsigned char *entry;

	/* The tag, then its value or address. */
	dynamic = need_section(result, ".dynamic");
	CHECK((uint64_t)(index + 1U) * DYN_SIZE <= dynamic.size);
	entry = result->bytes + dynamic.offset + (uint64_t)index * DYN_SIZE;
	*tag = (int64_t)le(entry, 8);
	*value = le(entry + 8, 8);
}

/* Returns the value of the first dynamic entry with a tag: 1 when there is one. */
static int
dynamic_find(
	const struct linked *result,
	int64_t tag,
	uint64_t *value)
{
	unsigned count;
	unsigned index;
	int64_t entry_tag;
	uint64_t entry_value;

	/* Looks at each entry. */
	count = dynamic_count(result);
	for (index = 0; index < count; index++) {
		dynamic_entry(result, index, &entry_tag, &entry_value);
		if (entry_tag != tag)
			continue;
		*value = entry_value;
		return 1;
	}

	/* No such tag. */
	return 0;
}

/* Checks the bytes at an address of the output against a list of bytes. */
static void
check_bytes(
	const struct linked *result,
	uint64_t address,
	const unsigned char *expected,
	size_t count)
{
	/* Compares with what the section holds there. */
	CHECK_MEM(bytes_at(result, address), expected, count);
}

/* Returns a power-of-two round up of value to align. */
static uint64_t
round_up(
	uint64_t value,
	uint64_t align)
{
	/* The next multiple of the alignment. */
	return (value + align - 1U) & ~(align - 1U);
}

/* Counts the number of names of .dynsym (not the null one) and checks the hash table can find each of them. */
static void
check_hash_finds_all(
	const struct linked *result)
{
	struct section_view hash;
	struct section_view dynstr;
	struct symbol_view symbol;
	const unsigned char *table;
	uint32_t nbucket;
	uint32_t nchain;
	uint32_t index;
	uint32_t found;
	uint32_t steps;
	unsigned position;

	/* The table's two counts. */
	hash = need_section(result, ".hash");
	dynstr = need_section(result, ".dynstr");
	table = result->bytes + hash.offset;
	nbucket = (uint32_t)le(table, 4);
	nchain = (uint32_t)le(table + 4, 4);
	CHECK_U64(hash.size, (uint64_t)(2U + nbucket + nchain) * 4U);
	CHECK_U64(nchain, dynsym_count(result));

	/* A walk from the bucket of each name reaches the name's own entry. */
	for (position = 1; position < nchain; position++) {
		dynsym_entry(result, position, &symbol);
		index = (uint32_t)le(table + 8 + 4U * (reference_hash(string_at(result, &dynstr, symbol.name)) % nbucket), 4);
		found = 0;
		steps = 0;
		while (index != 0 && steps <= nchain) {
			if (index == position)
				found = 1;
			index = (uint32_t)le(table + 8 + 4U * nbucket + 4U * index, 4);
			steps++;
		}
		CHECK_U64(found, 1);
	}
}

/*
 * The assembly of the cases: a position-independent executable starts at _start in .text.
 */
#define START_TEXT "\t.text\n\t.globl _start\n_start:\t"

/* A thread-local template whose symbol t is at offset 8 (a zero word, then t). */
#define TDATA8 "\t.section .tdata,\"awT\",@progbits\n\t.p2align 3\n\t.quad 0\n\t.globl t\n\t.type t,@tls_object\nt:\t.long 5\n"

/* The dynamic symbols of the hand-made C library: puts, stdout and malloc. */
static const struct shared_symbol libc_symbols[] = {
	{ "puts", 0x12, 0, 1, 0x1000, 8 },
	{ "stdout", 0x11, 0, 2, 0x2000, 8 },
	{ "malloc", 0x12, 0, 1, 0x1100, 8 }
};

/* The build of a position-independent executable. */
static struct build
pie_build(void)
{
	struct build build;

	/* Defaults, an executable. */
	memset(&build, 0, sizeof(build));
	build.kind = LK_OUTPUT_PIE;
	return build;
}

/* The build of a shared object named libx.so. */
static struct build
shared_build(void)
{
	struct build build;

	/* A shared object with a name. */
	memset(&build, 0, sizeof(build));
	build.kind = LK_OUTPUT_SHARED;
	build.soname = "libx.so";
	return build;
}

/*
 * The System V hash of a name (gABI "Hash Table"): h = (h << 4) + c for each byte c, then the
 * top four bits g = h & 0xf0000000 are folded: h ^= g >> 24, h &= ~g.
 *
 * "a": 0x61.  "ab": 0x61 * 16 + 0x62 = 0x672.  "main": 0x6d, 0x6d0 + 0x61 = 0x731, 0x7310 +
 * 0x69 = 0x7379, 0x73790 + 0x6e = 0x737fe.  "printf": p = 0x70, 0x700 + 0x72 = 0x772, 0x7720 +
 * 0x69 = 0x7789, 0x77890 + 0x6e = 0x778fe, 0x778fe0 + 0x74 = 0x779054, 0x7790540 + 0x66 =
 * 0x77905a6 (no letter reaches the top four bits).  "abcdefgh": 0x61, 0x672, 0x6783, 0x67894,
 * 0x6789a5, 0x6789ab6; g: 0x6789ab60 + 0x67 = 0x6789abc7, whose top four bits are 0x6 (g =
 * 0x60000000), so h ^= 0x60 gives 0x6789aba7 and clearing g gives 0x0789aba7; h: 0x789aba70 +
 * 0x68 = 0x789abad8, g = 0x70000000, h ^= 0x70 gives 0x789abaa8, and clearing g gives
 * 0x089abaa8.
 */
static void
test_sysv_hash(void)
{
	/* The empty name hashes to 0. */
	CHECK_U64(lk_sysv_hash(""), 0);

	/* Names whose letters never reach the top four bits. */
	CHECK_U64(lk_sysv_hash("a"), 0x61);
	CHECK_U64(lk_sysv_hash("ab"), 0x672);
	CHECK_U64(lk_sysv_hash("main"), 0x737fe);
	CHECK_U64(lk_sysv_hash("printf"), 0x77905a6);

	/* A name whose seventh and eighth letters fold the top four bits. */
	CHECK_U64(lk_sysv_hash("abcdefgh"), 0x89abaa8);
}

/*
 * The hash table of .dynsym with the null symbol and two names.
 *
 * The count of buckets is the smallest of the listed counts that is not under half the
 * number of symbols: 3 / 2 = 1, so one bucket.  bucket[0] is the first name's index (1) and
 * the chain goes on to 2: chain = {0, 2, 0}.  Thirty-five names (36 with the null one) need
 * at least 18 buckets, which is 37.
 */
static void
test_hash_table_layout(void)
{
	struct linked result;
	struct build build;
	struct section_view hash;
	struct symbol_view symbol;
	struct section_view dynstr;
	char text[TEXT_MAX];
	char line[64];
	const unsigned char *table;
	unsigned index;

	/* Two exported functions, a and ab, in a shared object. */
	build = shared_build();
	link_text(&result, &build, "\t.text\n\t.globl a\n\t.type a,@function\na:\tret\n\t.globl ab\n\t.type ab,@function\nab:\tret\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		hash = need_section(&result, ".hash");
		dynstr = need_section(&result, ".dynstr");
		CHECK_U64(hash.type, ZC_SHT_HASH);
		CHECK_U64(hash.flags, ZC_SHF_ALLOC);
		CHECK_U64(dynsym_count(&result), 3);

		/* The names are in the order of the object. */
		dynsym_entry(&result, 1, &symbol);
		CHECK_STR(string_at(&result, &dynstr, symbol.name), "a");
		dynsym_entry(&result, 2, &symbol);
		CHECK_STR(string_at(&result, &dynstr, symbol.name), "ab");

		/* nbucket 1, nchain 3, bucket {1}, chain {0, 2, 0}: 20 bytes. */
		CHECK_U64(hash.size, 24);
		table = result.bytes + hash.offset;
		CHECK_U64(le(table, 4), 1);
		CHECK_U64(le(table + 4, 4), 3);
		CHECK_U64(le(table + 8, 4), 1);
		CHECK_U64(le(table + 12, 4), 0);
		CHECK_U64(le(table + 16, 4), 2);
		CHECK_U64(le(table + 20, 4), 0);
	}
	release(&result);

	/* Thirty-five exported functions: 36 entries with the null one, so at least 18 buckets, which is 37; every name can be found through the table. */
	text[0] = '\0';
	strcat(text, "\t.text\n");
	for (index = 0; index < 35; index++) {
		sprintf(line, "\t.globl fn%u\n\t.type fn%u,@function\nfn%u:\tret\n", index, index, index);
		strcat(text, line);
	}
	link_text(&result, &build, text, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		hash = need_section(&result, ".hash");
		table = result.bytes + hash.offset;
		CHECK_U64(le(table, 4), 37);
		CHECK_U64(le(table + 4, 4), 36);
		check_hash_finds_all(&result);
	}
	release(&result);
}

/*
 * A GOT slot of a definition in a position-independent executable: its word is the address
 * and the loader adds the load address with R_X86_64_RELATIVE (offset the slot, no symbol,
 * addend the address).  addq x@GOTPCREL(%rip), %rax (48 03 05 d32) is not a load, so it
 * keeps its slot; the field is G + GOT + A - P with A = -4 and P the field's address.
 */
static void
test_pie_got_relative(void)
{
	struct linked result;
	struct build build;
	struct section_view text;
	struct section_view got;
	struct section_view data;
	struct rela_view rela;

	/* x is the only thing in .data, so its address is the section's. */
	build = pie_build();
	link_text(&result, &build, START_TEXT "addq x@GOTPCREL(%rip), %rax\n\t.data\n\t.p2align 3\n\t.globl x\nx:\t.quad 7\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		data = need_section(&result, ".data");
		CHECK_U64(file_type(&result), ZC_ET_DYN);
		CHECK_U64(got.size, 8);
		CHECK_U64(got.flags, ZC_SHF_WRITE | ZC_SHF_ALLOC);

		/* One relocation: RELATIVE at the slot with the address of x as its addend; the slot holds that address too. */
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_RELATIVE);
		CHECK_U64(rela.symbol, 0);
		CHECK_I64(rela.addend, (int64_t)data.address);
		CHECK_U64(word_at(&result, got.address, 8), data.address);

		/* The field at text + 3 points at the slot: slot - 4 - (text + 3). */
		CHECK_U64(word_at(&result, text.address + 3U, 4), (uint32_t)(got.address - 4U - (text.address + 3U)));

		/* The data itself is untouched, and the table of PLT relocations does not exist. */
		CHECK_U64(word_at(&result, data.address, 8), 7);
		CHECK_U64(rela_count(&result, ".rela.plt"), 0);
		CHECK_U64(section_number(&result, ".plt"), 0);
	}
	release(&result);
}

/*
 * A GOT slot of a name found at run time holds 0 and gets R_X86_64_GLOB_DAT against the name
 * in .dynsym; the load of the slot is not rewritten to a lea.  movq stdout@GOTPCREL(%rip),
 * %rax is 48 8b 05 d32 (the opcode is at offset 1, the field at 3).
 */
static void
test_pie_glob_dat(void)
{
	struct linked result;
	struct build build;
	struct section_view text;
	struct section_view got;
	struct section_view dynstr;
	struct symbol_view symbol;
	struct rela_view rela;
	unsigned index;
	uint64_t value;

	/* A position-independent executable that loads the address of stdout, which libc.so defines. */
	make_shared("libc.so", libc_symbols, 3);
	build = pie_build();
	link_text(&result, &build, START_TEXT "movq stdout@GOTPCREL(%rip), %rax\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		dynstr = need_section(&result, ".dynstr");
		CHECK_U64(got.size, 8);

		/* stdout is in .dynsym as an undefined data object (type OBJECT 1, binding GLOBAL 1). */
		index = dynsym_find(&result, "stdout", &symbol);
		CHECK(index != 0);
		CHECK_U64(symbol.shndx, 0);
		CHECK_U64(symbol.info, 0x11);
		CHECK_U64(symbol.value, 0);
		CHECK_U64(symbol.size, 0);
		CHECK_U64(symbol.other, 0);
		CHECK_STR(string_at(&result, &dynstr, symbol.name), "stdout");

		/* One GLOB_DAT at the slot against stdout, and the slot holds 0. */
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_GLOB_DAT);
		CHECK_U64(rela.symbol, index);
		CHECK_I64(rela.addend, 0);
		CHECK_U64(word_at(&result, got.address, 8), 0);

		/* The load stays a load (8b), and its field points at the slot. */
		CHECK_U64(word_at(&result, text.address + 1U, 1), 0x8b);
		CHECK_U64(word_at(&result, text.address + 3U, 4), (uint32_t)(got.address - 4U - (text.address + 3U)));

		/* The needed library is named in the dynamic table. */
		CHECK(dynamic_find(&result, T_NEEDED, &value) != 0);
		CHECK_STR(string_at(&result, &dynstr, value), "libc.so");
	}
	release(&result);

	/* In a shared object a global definition may be replaced, so its slot is looked up by name too: GLOB_DAT against gx. */
	build = shared_build();
	link_text(&result, &build, "\t.text\n\t.globl gx\n\t.type gx,@function\ngx:\tmovq gx@GOTPCREL(%rip), %rax\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		index = dynsym_find(&result, "gx", &symbol);
		CHECK(index != 0);
		CHECK(symbol.shndx == section_number(&result, ".text"));
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_GLOB_DAT);
		CHECK_U64(rela.symbol, index);
		CHECK_U64(word_at(&result, got.address, 8), 0);
	}
	release(&result);
}

/*
 * A call through the PLT.  The entry is ff 25 d32 (jmp *d32(%rip), FF /4 with ModRM 25 =
 * RIP-relative) and ten 0xcc: d32 = slot - (entry + 6), the 6 bytes of the jump itself.  The
 * slot holds 0, .rela.plt has JUMP_SLOT at the slot against the name with addend 0, and the
 * dynamic table tells where: DT_JMPREL, DT_PLTRELSZ = 24, DT_PLTREL = DT_RELA (7).  The call
 * (e8 d32, field at 1, A = -4) goes to the entry: entry - 4 - (text + 1).
 */
static void
check_plt_call(
	const struct linked *result,
	int imports_from_library)
{
	struct section_view text;
	struct section_view plt;
	struct section_view got;
	struct section_view relaplt;
	struct symbol_view symbol;
	struct rela_view rela;
	unsigned char entry[16];
	unsigned index;
	uint64_t value;

	/* One entry of 16 bytes, in a section that is executable and not writable. */
	text = need_section(result, ".text");
	plt = need_section(result, ".plt");
	got = need_section(result, ".got");
	relaplt = need_section(result, ".rela.plt");
	CHECK_U64(plt.size, 16);
	CHECK_U64(plt.align, 16);
	CHECK_U64(plt.flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);
	CHECK_U64(got.size, 8);

	/* The entry's bytes. */
	entry[0] = 0xff;
	entry[1] = 0x25;
	put_le(entry + 2, (uint32_t)(got.address - (plt.address + 6U)), 4);
	memset(entry + 6, 0xcc, 10);
	check_bytes(result, plt.address, entry, 16);

	/* The slot holds 0 and the relocation names puts. */
	index = dynsym_find(result, "puts", &symbol);
	CHECK(index != 0);
	CHECK_U64(symbol.shndx, 0);
	CHECK_U64(word_at(result, got.address, 8), 0);
	CHECK_U64(rela_count(result, ".rela.plt"), 1);
	rela_entry(result, ".rela.plt", 0, &rela);
	CHECK_U64(rela.offset, got.address);
	CHECK_U64(rela.type, R_JUMP_SLOT);
	CHECK_U64(rela.symbol, index);
	CHECK_I64(rela.addend, 0);

	/* The section links: its symbols are in .dynsym and it applies to .got, with the flag that says so. */
	CHECK_U64(relaplt.align, 8);
	CHECK_U64(relaplt.entsize, RELA_SIZE);
	CHECK_U64(relaplt.link, section_number(result, ".dynsym"));
	CHECK_U64(relaplt.info, got.index);
	CHECK((relaplt.flags & ZC_SHF_INFO_LINK) != 0);

	/* No relocation in .rela.dyn, so no DT_RELA either. */
	CHECK_U64(rela_count(result, ".rela.dyn"), 0);
	CHECK(dynamic_find(result, T_RELA, &value) == 0);

	/* The dynamic table points at the PLT's relocations. */
	CHECK(dynamic_find(result, T_JMPREL, &value) != 0);
	CHECK_U64(value, relaplt.address);
	CHECK(dynamic_find(result, T_PLTRELSZ, &value) != 0);
	CHECK_U64(value, 24);
	CHECK(dynamic_find(result, T_PLTREL, &value) != 0);
	CHECK_U64(value, 7);

	/* The call goes to the entry. */
	CHECK_U64(word_at(result, text.address, 1), 0xe8);
	CHECK_U64(word_at(result, text.address + 1U, 4), (uint32_t)(plt.address - 4U - (text.address + 1U)));
	if (imports_from_library != 0)
		CHECK_U64(symbol.info, 0x12);
}

/* Checks the PLT of a shared object and of a position-independent executable that call puts. */
static void
test_plt_jump_slot(void)
{
	struct linked result;
	struct build build;
	struct section_view text;
	struct section_view plt;
	struct section_view got;
	struct symbol_view symbol;
	struct rela_view rela;
	unsigned char entry[16];
	uint64_t value;
	unsigned index;

	/* A shared object calls puts, which nothing in it defines. */
	build = shared_build();
	link_text(&result, &build, "\t.text\n\t.globl f\n\t.type f,@function\nf:\tcall puts@PLT\n\tret\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0)
		check_plt_call(&result, 0);
	release(&result);

	/* A position-independent executable calls puts of libc.so. */
	make_shared("libc.so", libc_symbols, 3);
	build = pie_build();
	link_text(&result, &build, START_TEXT "call puts@PLT\n\tret\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0)
		check_plt_call(&result, 1);
	release(&result);

	/*
	 * Two calls: the second name has the second entry (16 bytes on) that jumps through the second slot, and the second relocation of .rela.plt is at the second slot.
	 */
	link_text(&result, &build, START_TEXT "call puts@PLT\n\tcall malloc@PLT\n\tret\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		plt = need_section(&result, ".plt");
		got = need_section(&result, ".got");
		CHECK_U64(plt.size, 32);
		CHECK_U64(got.size, 16);
		entry[0] = 0xff;
		entry[1] = 0x25;
		put_le(entry + 2, (uint32_t)(got.address + 8U - (plt.address + 16U + 6U)), 4);
		memset(entry + 6, 0xcc, 10);
		check_bytes(&result, plt.address + 16U, entry, 16);
		CHECK_U64(rela_count(&result, ".rela.plt"), 2);
		index = dynsym_find(&result, "malloc", &symbol);
		CHECK(index != 0);
		rela_entry(&result, ".rela.plt", 1, &rela);
		CHECK_U64(rela.offset, got.address + 8U);
		CHECK_U64(rela.type, R_JUMP_SLOT);
		CHECK_U64(rela.symbol, index);
		index = dynsym_find(&result, "puts", &symbol);
		rela_entry(&result, ".rela.plt", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.symbol, index);
		CHECK_U64(word_at(&result, text.address + 6U, 4), (uint32_t)(plt.address + 16U - 4U - (text.address + 6U)));
		CHECK(dynamic_find(&result, T_PLTRELSZ, &value) != 0);
		CHECK_U64(value, 48);
	}
	release(&result);
}

/*
 * The address of a name found at run time taken place-relative and not as a call needs a
 * copy relocation, which the loader does not have: the link fails and writes no file.
 */
static void
test_pc32_shared_data_error(void)
{
	struct linked result;
	struct build build;

	/* In a shared object, leaq stdout(%rip). */
	build = shared_build();
	link_text(&result, &build, "\t.text\n\t.globl f\nf:\tleaq stdout(%rip), %rax\n", 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_X86_64_PC32 against the shared symbol `stdout'"));
	CHECK(result.bytes == NULL);
	release(&result);

	/* In a position-independent executable with libc.so defining stdout, the same. */
	make_shared("libc.so", libc_symbols, 3);
	build = pie_build();
	link_text(&result, &build, START_TEXT "leaq stdout(%rip), %rax\n", 1);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_X86_64_PC32 against the shared symbol `stdout'"));
	release(&result);
}

/* The words of .data of the mixed-order link: r is a pointer to x (relative), s one to puts (symbolic). */
#define MIXED_PATTERN "srrssrsssrrsr"

/*
 * Links thirteen data words in the order of MIXED_PATTERN and checks the table lists the
 * relative relocations first and the symbolic ones after, each group in the order of the
 * addresses (the order the words are at).
 */
static void
check_mixed_order(
	const struct build *build)
{
	static const char pattern[] = MIXED_PATTERN;
	struct linked result;
	struct section_view data;
	struct rela_view rela;
	char text[TEXT_MAX];
	unsigned position;
	unsigned next;

	/* The assembly: one word for each letter of the pattern. */
	strcpy(text, START_TEXT "ret\n\t.data\n\t.p2align 3\n\t.globl x\nx:\n");
	for (position = 0; position < 13; position++) {
		if (pattern[position] == 'r')
			strcat(text, "\t.quad x\n");
		else
			strcat(text, "\t.quad puts\n");
	}
	link_text(&result, build, text, 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		data = need_section(&result, ".data");
		CHECK_U64(rela_count(&result, ".rela.dyn"), 13);

		/* The relative words, then the symbolic ones. */
		next = 0;
		for (position = 0; position < 13; position++) {
			if (pattern[position] != 'r')
				continue;
			rela_entry(&result, ".rela.dyn", next, &rela);
			CHECK_U64(rela.offset, data.address + 8U * position);
			CHECK_U64(rela.type, R_RELATIVE);
			next++;
		}
		for (position = 0; position < 13; position++) {
			if (pattern[position] == 'r')
				continue;
			rela_entry(&result, ".rela.dyn", next, &rela);
			CHECK_U64(rela.offset, data.address + 8U * position);
			CHECK_U64(rela.type, R_64);
			next++;
		}
	}
	release(&result);
}

/*
 * Absolute pointers in data: R_X86_64_RELATIVE (the loader adds the load address to the
 * addend) for a definition of this output, R_X86_64_64 against the name for a name found at
 * run time; the table lists the relative entries first.  Here puts (the first word p) is
 * from libc.so and x (the second word q) is a definition at p + 16, so the table is
 * [RELATIVE q x][64 p puts].  A pointer in a read-only section would need a relocation in
 * the text, so it is an error.
 */
static void
test_abs64_data(void)
{
	struct linked result;
	struct build build;
	struct section_view data;
	struct section_view init_array;
	struct symbol_view symbol;
	struct rela_view rela;
	unsigned index;

	/* The first word names puts, the second x. */
	make_shared("libc.so", libc_symbols, 3);
	build = pie_build();
	link_text(&result, &build, START_TEXT "ret\n\t.data\n\t.p2align 3\np:\t.quad puts\nq:\t.quad x\n\t.globl x\nx:\t.quad 9\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		data = need_section(&result, ".data");
		index = dynsym_find(&result, "puts", &symbol);
		CHECK(index != 0);
		CHECK_U64(rela_count(&result, ".rela.dyn"), 2);

		/* The relative one first although it is at the higher address. */
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, data.address + 8U);
		CHECK_U64(rela.type, R_RELATIVE);
		CHECK_U64(rela.symbol, 0);
		CHECK_I64(rela.addend, (int64_t)(data.address + 16U));
		rela_entry(&result, ".rela.dyn", 1, &rela);
		CHECK_U64(rela.offset, data.address);
		CHECK_U64(rela.type, R_64);
		CHECK_U64(rela.symbol, index);
		CHECK_I64(rela.addend, 0);

		/* The words: 0 for the name the loader looks up, the address for the one it relocates. */
		CHECK_U64(word_at(&result, data.address, 8), 0);
		CHECK_U64(word_at(&result, data.address + 8U, 8), data.address + 16U);
		CHECK_U64(word_at(&result, data.address + 16U, 8), 9);
	}
	release(&result);

	/*
	 * The order of the table depends on addresses, not on the order the words were scanned:
	 * .init_array is placed before .data, so its word (against malloc) comes before the
	 * word of .data that was scanned first (against puts), and both symbolic ones follow the relative one.
	 */
	link_text(&result, &build, START_TEXT "ret\n\t.data\n\t.p2align 3\n\t.globl x\nx:\t.quad x\n\t.quad puts\n\t.section .init_array,\"aw\",@init_array\n\t.p2align 3\n\t.quad malloc\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		data = need_section(&result, ".data");
		init_array = need_section(&result, ".init_array");
		CHECK(init_array.address < data.address);
		CHECK_U64(rela_count(&result, ".rela.dyn"), 3);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, data.address);
		CHECK_U64(rela.type, R_RELATIVE);
		CHECK_I64(rela.addend, (int64_t)data.address);
		rela_entry(&result, ".rela.dyn", 1, &rela);
		CHECK_U64(rela.offset, init_array.address);
		CHECK_U64(rela.type, R_64);
		CHECK_U64(rela.symbol, dynsym_find(&result, "malloc", &symbol));
		rela_entry(&result, ".rela.dyn", 2, &rela);
		CHECK_U64(rela.offset, data.address + 8U);
		CHECK_U64(rela.type, R_64);
		CHECK_U64(rela.symbol, dynsym_find(&result, "puts", &symbol));
	}
	release(&result);

	/* Thirteen words in a mixed order: all the relative ones first, then the symbolic ones, each group by address. */
	check_mixed_order(&build);

	/* A pointer in .rodata. */
	link_text(&result, &build, START_TEXT "ret\n\t.section .rodata\n\t.quad _start\n", 1);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "would need a text relocation"));
	release(&result);
}

/*
 * A 32-bit absolute address cannot be held by an output that moves.  movl $_start, %eax is
 * b8 d32 with R_X86_64_32.
 */
static void
test_32_in_pie_error(void)
{
	struct linked result;
	struct build build;

	/* In a position-independent executable and in a shared object. */
	build = pie_build();
	link_text(&result, &build, START_TEXT "movl $_start, %eax\n", 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "R_X86_64_32 cannot be used in a position-independent output"));
	release(&result);
	build = shared_build();
	link_text(&result, &build, "\t.text\n\t.globl f\nf:\tmovl $f, %eax\n", 0);
	CHECK_I64(result.status, -1);
	CHECK(contains(result.message, "cannot be used in a position-independent output"));
	release(&result);
}

/*
 * The tags of the dynamic table, in the order of the table: the needed objects, the symbol
 * table with its strings and hash, the relocations of the data and of the PLT, the arrays of
 * start-up functions, the flags and the end.
 *
 * .dynstr is the empty name, then each name once in the order of the table: "libc.so" at 1
 * (8 bytes with its terminator), "puts" at 9, 14 bytes in all.  With an executable that has
 * a PLT call, a relative pointer in .data and a relative word in each of .preinit_array,
 * .init_array and .fini_array the tags are NEEDED, HASH, STRTAB, SYMTAB, STRSZ, SYMENT, RELA,
 * RELASZ, RELAENT, JMPREL, PLTRELSZ, PLTREL, PREINIT_ARRAY, PREINIT_ARRAYSZ, INIT_ARRAY,
 * INIT_ARRAYSZ, FINI_ARRAY, FINI_ARRAYSZ, FLAGS, DEBUG, NULL: 21 entries, 336 bytes.  A shared
 * object has SONAME at 1 ("libx.so", 8 bytes) and RUNPATH at 9 ("/opt/lib", 9 bytes), then
 * the symbol name "f" at 18, 20 bytes of strings, and no DEBUG.
 */
static void
test_dynamic_tags(void)
{
	static const int64_t pie_tags[21] = {
		T_NEEDED, T_HASH, T_STRTAB, T_SYMTAB, T_STRSZ, T_SYMENT, T_RELA, T_RELASZ, T_RELAENT,
		T_JMPREL, T_PLTRELSZ, T_PLTREL, T_PREINIT_ARRAY, T_PREINIT_ARRAYSZ, T_INIT_ARRAY,
		T_INIT_ARRAYSZ, T_FINI_ARRAY, T_FINI_ARRAYSZ, T_FLAGS, T_DEBUG, T_NULL
	};
	static const int64_t shared_tags[9] = {
		T_SONAME, T_RUNPATH, T_HASH, T_STRTAB, T_SYMTAB, T_STRSZ, T_SYMENT, T_FLAGS, T_NULL
	};
	struct linked result;
	struct build build;
	struct section_view dynamic;
	struct section_view hash;
	struct section_view dynstr;
	struct section_view dynsym;
	struct section_view rela;
	struct section_view relaplt;
	struct section_view init_array;
	struct section_view preinit_array;
	struct section_view fini_array;
	struct symbol_view symbol;
	int64_t tag;
	uint64_t value;
	unsigned index;

	/* A position-independent executable with every group of tags. */
	make_shared("libc.so", libc_symbols, 3);
	build = pie_build();
	link_text(&result, &build, "\t.section .preinit_array,\"aw\",@preinit_array\n\t.p2align 3\n\t.quad _start\n\t.section .init_array,\"aw\",@init_array\n\t.p2align 3\n\t.quad _start\n\t.section .fini_array,\"aw\",@fini_array\n\t.p2align 3\n\t.quad _start\n" START_TEXT "call puts@PLT\n\tret\n\t.data\n\t.p2align 3\nx:\t.quad _start\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		dynamic = need_section(&result, ".dynamic");
		hash = need_section(&result, ".hash");
		dynstr = need_section(&result, ".dynstr");
		dynsym = need_section(&result, ".dynsym");
		rela = need_section(&result, ".rela.dyn");
		relaplt = need_section(&result, ".rela.plt");
		init_array = need_section(&result, ".init_array");
		preinit_array = need_section(&result, ".preinit_array");
		fini_array = need_section(&result, ".fini_array");
		CHECK_U64(dynamic.type, ZC_SHT_DYNAMIC);
		CHECK_U64(dynamic.flags, ZC_SHF_WRITE | ZC_SHF_ALLOC);
		CHECK_U64(dynamic.entsize, DYN_SIZE);
		CHECK_U64(dynamic_count(&result), 21);
		for (index = 0; index < 21; index++) {
			dynamic_entry(&result, index, &tag, &value);
			CHECK_I64(tag, pie_tags[index]);
		}

		/* The values: strings by offset, tables by address. */
		CHECK_U64(dynstr.size, 14);
		CHECK_STR(string_at(&result, &dynstr, 1), "libc.so");
		CHECK_STR(string_at(&result, &dynstr, 9), "puts");
		CHECK(dynsym_find(&result, "puts", &symbol) != 0);
		CHECK_U64(symbol.name, 9);
		dynamic_entry(&result, 0, &tag, &value);
		CHECK_U64(value, 1);
		dynamic_entry(&result, 1, &tag, &value);
		CHECK_U64(value, hash.address);
		dynamic_entry(&result, 2, &tag, &value);
		CHECK_U64(value, dynstr.address);
		dynamic_entry(&result, 3, &tag, &value);
		CHECK_U64(value, dynsym.address);
		dynamic_entry(&result, 4, &tag, &value);
		CHECK_U64(value, 14);
		dynamic_entry(&result, 5, &tag, &value);
		CHECK_U64(value, 24);
		dynamic_entry(&result, 6, &tag, &value);
		CHECK_U64(value, rela.address);
		dynamic_entry(&result, 7, &tag, &value);
		CHECK_U64(value, 96);
		CHECK_U64(rela.size, 96);
		dynamic_entry(&result, 8, &tag, &value);
		CHECK_U64(value, 24);
		dynamic_entry(&result, 9, &tag, &value);
		CHECK_U64(value, relaplt.address);
		dynamic_entry(&result, 10, &tag, &value);
		CHECK_U64(value, 24);
		dynamic_entry(&result, 11, &tag, &value);
		CHECK_U64(value, 7);
		dynamic_entry(&result, 12, &tag, &value);
		CHECK_U64(value, preinit_array.address);
		dynamic_entry(&result, 13, &tag, &value);
		CHECK_U64(value, 8);
		dynamic_entry(&result, 14, &tag, &value);
		CHECK_U64(value, init_array.address);
		dynamic_entry(&result, 15, &tag, &value);
		CHECK_U64(value, 8);
		dynamic_entry(&result, 16, &tag, &value);
		CHECK_U64(value, fini_array.address);
		dynamic_entry(&result, 17, &tag, &value);
		CHECK_U64(value, 8);

		/* Every name is bound at load time and the debugger's word is 0; the table ends with the null tag. */
		dynamic_entry(&result, 18, &tag, &value);
		CHECK_U64(value, 8);
		dynamic_entry(&result, 19, &tag, &value);
		CHECK_U64(value, 0);
		dynamic_entry(&result, 20, &tag, &value);
		CHECK_U64(value, 0);
	}
	release(&result);

	/* A shared object without a name has no DT_SONAME, and an executable never has one even when a name is given. */
	build = shared_build();
	build.soname = NULL;
	link_text(&result, &build, "\t.text\n\t.globl f\n\t.type f,@function\nf:\tret\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		dynstr = need_section(&result, ".dynstr");
		CHECK(dynamic_find(&result, T_SONAME, &value) == 0);
		CHECK_U64(dynamic_count(&result), 7);
		CHECK_U64(dynstr.size, 3);
		CHECK(dynsym_find(&result, "f", &symbol) != 0);
		CHECK_U64(symbol.name, 1);
	}
	release(&result);
	build = pie_build();
	build.soname = "libignored.so";
	link_text(&result, &build, START_TEXT "ret\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		CHECK(dynamic_find(&result, T_SONAME, &value) == 0);
		CHECK_U64(need_section(&result, ".dynstr").size, 1);
	}
	release(&result);

	/* A shared object with a name and a search path. */
	build = shared_build();
	build.runpath = "/opt/lib";
	link_text(&result, &build, "\t.text\n\t.globl f\n\t.type f,@function\nf:\tret\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		dynstr = need_section(&result, ".dynstr");
		CHECK_U64(dynamic_count(&result), 9);
		for (index = 0; index < 9; index++) {
			dynamic_entry(&result, index, &tag, &value);
			CHECK_I64(tag, shared_tags[index]);
		}
		CHECK_U64(dynstr.size, 20);
		CHECK_STR(string_at(&result, &dynstr, 1), "libx.so");
		CHECK_STR(string_at(&result, &dynstr, 9), "/opt/lib");
		CHECK_STR(string_at(&result, &dynstr, 18), "f");
		dynamic_entry(&result, 0, &tag, &value);
		CHECK_U64(value, 1);
		dynamic_entry(&result, 1, &tag, &value);
		CHECK_U64(value, 9);
		CHECK(dynsym_find(&result, "f", &symbol) != 0);
		CHECK_U64(symbol.name, 18);

		/* No relocation tables and no PLT, and the flags are only bind-now. */
		CHECK_U64(section_number(&result, ".rela.dyn"), 0);
		CHECK_U64(section_number(&result, ".rela.plt"), 0);
		CHECK(dynamic_find(&result, T_FLAGS, &value) != 0);
		CHECK_U64(value, 8);
	}
	release(&result);
}

/*
 * The program headers and the sections of a position-independent executable with a GOT.
 *
 * PT_INTERP holds "/lib/ld.so" and its terminator (11 bytes) at .interp; PT_PHDR is at offset
 * 64 and covers the 8 program headers (448 bytes); PT_DYNAMIC is .dynamic and writable;
 * PT_GNU_RELRO starts where the writable load starts, which is where .dynamic is, and ends
 * exactly at the end of .got (the last section the loader makes read-only), not at a page;
 * and PT_GNU_STACK is 0x100000 bytes, readable and writable.  .dynsym's strings are
 * .dynstr and its first non-local symbol is 1; the hash table and the relocation tables
 * name .dynsym; .dynamic names .dynstr.
 */
#define GOT_TEXT START_TEXT "addq gx@GOTPCREL(%rip), %rax\n\t.data\n\t.p2align 3\n\t.globl gx\ngx:\t.quad 1\n"

static void
test_interp_and_phdrs(void)
{
	static const unsigned char interpreter[11] = { '/', 'l', 'i', 'b', '/', 'l', 'd', '.', 's', 'o', 0 };
	struct linked result;
	struct build build;
	struct section_view interp;
	struct section_view dynamic;
	struct section_view dynsym;
	struct section_view dynstr;
	struct section_view got;
	struct section_view text;
	struct section_view relative;
	struct segment_view segment;
	struct segment_view write_load;
	uint64_t entry;

	/* A position-independent executable that uses one GOT slot. */
	build = pie_build();
	link_text(&result, &build, GOT_TEXT, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		interp = need_section(&result, ".interp");
		dynamic = need_section(&result, ".dynamic");
		dynsym = need_section(&result, ".dynsym");
		dynstr = need_section(&result, ".dynstr");
		got = need_section(&result, ".got");
		text = need_section(&result, ".text");
		relative = need_section(&result, ".rela.dyn");
		CHECK_U64(le(result.bytes + 0x38, 2), 8);

		/* The interpreter. */
		CHECK_U64(segment_count(&result, P_INTERP), 1);
		segment = need_segment(&result, P_INTERP, 0);
		CHECK_U64(segment.vaddr, interp.address);
		CHECK_U64(segment.offset, interp.offset);
		CHECK_U64(segment.filesz, 11);
		CHECK_U64(segment.memsz, 11);
		CHECK_U64(segment.flags, ZC_PF_R);
		CHECK_MEM(result.bytes + segment.offset, interpreter, 11);

		/* The program headers themselves. */
		segment = need_segment(&result, P_PHDR, 0);
		CHECK_U64(segment.offset, 64);
		CHECK_U64(segment.vaddr, 64);
		CHECK_U64(segment.filesz, 8U * 56U);
		CHECK_U64(segment.flags, ZC_PF_R);

		/* The first load holds the file header and the read-only sections; the entry is in the executable one. */
		segment = need_segment(&result, P_LOAD, 0);
		CHECK_U64(segment.offset, 0);
		CHECK_U64(segment.vaddr, 0);
		CHECK_U64(segment.flags, ZC_PF_R);
		segment = need_segment(&result, P_LOAD, 1);
		CHECK_U64(segment.flags, ZC_PF_R | ZC_PF_X);
		entry = le(result.bytes + 0x18, 8);
		CHECK_U64(entry, text.address);
		CHECK(entry >= segment.vaddr && entry < segment.vaddr + segment.memsz);

		/* The dynamic table. */
		CHECK_U64(segment_count(&result, P_DYNAMIC), 1);
		segment = need_segment(&result, P_DYNAMIC, 0);
		CHECK_U64(segment.vaddr, dynamic.address);
		CHECK_U64(segment.filesz, dynamic.size);
		CHECK_U64(segment.memsz, dynamic.size);
		CHECK_U64(segment.flags, ZC_PF_R | ZC_PF_W);

		/* The part the loader makes read-only: from the start of the writable load to the exact end of .got. */
		write_load = need_segment(&result, P_LOAD, 2);
		CHECK_U64(write_load.flags, ZC_PF_R | ZC_PF_W);
		CHECK_U64(write_load.vaddr, dynamic.address);
		CHECK_U64(segment_count(&result, P_RELRO), 1);
		segment = need_segment(&result, P_RELRO, 0);
		CHECK_U64(segment.vaddr, write_load.vaddr);
		CHECK_U64(segment.memsz, got.address + got.size - write_load.vaddr);
		CHECK_U64(segment.filesz, segment.memsz);
		CHECK(segment.memsz % PAGE != 0);
		CHECK(segment.vaddr + segment.memsz <= write_load.vaddr + write_load.memsz);

		/* The stack. */
		segment = need_segment(&result, P_STACK, 0);
		CHECK_U64(segment.memsz, 0x100000);
		CHECK_U64(segment.filesz, 0);
		CHECK_U64(segment.flags, ZC_PF_R | ZC_PF_W);
		CHECK_U64(segment_count(&result, P_TLS), 0);

		/* The kinds, flags, alignments and entry sizes of the sections the linker builds. */
		CHECK_U64(interp.type, ZC_SHT_PROGBITS);
		CHECK_U64(interp.flags, ZC_SHF_ALLOC);
		CHECK_U64(interp.align, 1);
		CHECK_U64(interp.entsize, 0);
		CHECK_U64(dynstr.type, ZC_SHT_STRTAB);
		CHECK_U64(dynstr.flags, ZC_SHF_ALLOC);
		CHECK_U64(dynstr.align, 1);
		CHECK_U64(dynstr.entsize, 0);
		CHECK_U64(dynsym.flags, ZC_SHF_ALLOC);
		CHECK_U64(dynsym.align, 8);
		CHECK_U64(need_section(&result, ".hash").flags, ZC_SHF_ALLOC);
		CHECK_U64(need_section(&result, ".hash").align, 8);
		CHECK_U64(need_section(&result, ".hash").entsize, 4);
		CHECK_U64(relative.flags, ZC_SHF_ALLOC);
		CHECK_U64(relative.align, 8);
		CHECK_U64(relative.entsize, RELA_SIZE);
		CHECK_U64(dynamic.align, 8);
		CHECK_U64(got.align, 8);

		/* The links between the sections. */
		CHECK_U64(dynsym.type, ZC_SHT_DYNSYM);
		CHECK_U64(dynsym.link, dynstr.index);
		CHECK_U64(dynsym.info, 1);
		CHECK_U64(dynsym.entsize, SYM_SIZE);
		CHECK_U64(need_section(&result, ".hash").link, dynsym.index);
		CHECK_U64(relative.link, dynsym.index);
		CHECK_U64(relative.type, ZC_SHT_RELA);
		CHECK_U64(dynamic.link, dynstr.index);

		/* gx is not exported (nothing asked for it), so only the null symbol is in .dynsym. */
		CHECK_U64(dynsym_count(&result), 1);
	}
	release(&result);

	/* A shared object has none of the interpreter's. */
	build = shared_build();
	link_text(&result, &build, "\t.text\n\t.globl f\nf:\tret\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		CHECK_U64(segment_count(&result, P_INTERP), 0);
		CHECK_U64(segment_count(&result, P_PHDR), 0);
		CHECK_U64(segment_count(&result, P_DYNAMIC), 1);
		CHECK_U64(segment_count(&result, P_RELRO), 1);
		CHECK_U64(section_number(&result, ".interp"), 0);
	}
	release(&result);
}

/*
 * The data after the part the loader makes read-only starts on a page of its own: the
 * loader protects whole pages, so .data must not share the last page of the read-only part.
 * The address is the end of .got rounded up to a page, and the file offset keeps the same
 * place in the page.
 */
static void
test_relro_page_end(void)
{
	struct linked result;
	struct build build;
	struct section_view got;
	struct section_view data;
	struct segment_view write_load;
	uint64_t relro_end;

	/* A position-independent executable with a GOT slot and data. */
	build = pie_build();
	link_text(&result, &build, GOT_TEXT, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		data = need_section(&result, ".data");
		relro_end = got.address + got.size;
		CHECK(relro_end % PAGE != 0);
		CHECK_U64(data.address, round_up(relro_end, PAGE));
		CHECK(data.address / PAGE > (relro_end - 1U) / PAGE);
		CHECK_U64(data.offset % PAGE, data.address % PAGE);

		/* The writable load covers both. */
		write_load = need_segment(&result, P_LOAD, 2);
		CHECK(write_load.vaddr <= got.address);
		CHECK(write_load.vaddr + write_load.memsz >= data.address + data.size);
	}
	release(&result);
}

/*
 * A name that is not there to be found (an undefined weak one) and a plain number (an
 * absolute symbol) have a GOT slot with no relocation: the loader would add the load address
 * to it with RELATIVE and make 0 become a nonzero address, and a number would move.  The
 * load of a slot is not rewritten to a lea either (the lea would give a value relative to
 * the place, which differs from 0 and from the number).
 *
 * movq w@GOTPCREL(%rip), %rax is 48 8b 05 d32 (7 bytes, field at 3) and the second
 * instruction starts at 7 (opcode at 8, field at 10).
 */
static void
test_pie_got_weak_and_abs(void)
{
	struct linked result;
	struct build build;
	struct section_view text;
	struct section_view got;
	struct zc_obj *object;
	uint64_t value;

	/* One weak undefined name w and one absolute symbol a with the value 0x1234. */
	object = assemble(START_TEXT "movq w@GOTPCREL(%rip), %rax\n\tmovq a@GOTPCREL(%rip), %rbx\n\t.weak w\n");
	make_absolute(object, "a", 0x1234);
	build = pie_build();
	run_link(&result, &build, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 16);

		/* The first slot is w's and holds 0; the second is a's and holds the number. */
		CHECK_U64(word_at(&result, got.address, 8), 0);
		CHECK_U64(word_at(&result, got.address + 8U, 8), 0x1234);

		/* Nothing for the loader to do: no relocation tables, no names to find. */
		CHECK_U64(section_number(&result, ".rela.dyn"), 0);
		CHECK_U64(section_number(&result, ".rela.plt"), 0);
		CHECK(dynamic_find(&result, T_RELA, &value) == 0);
		CHECK_U64(dynsym_count(&result), 1);

		/* Both loads are still loads, and their fields point at the slots. */
		CHECK_U64(word_at(&result, text.address + 1U, 1), 0x8b);
		CHECK_U64(word_at(&result, text.address + 8U, 1), 0x8b);
		CHECK_U64(word_at(&result, text.address + 3U, 4), (uint32_t)(got.address - 4U - (text.address + 3U)));
		CHECK_U64(word_at(&result, text.address + 10U, 4), (uint32_t)(got.address + 8U - 4U - (text.address + 10U)));
	}
	release(&result);
}

/*
 * The value of a thread-local symbol of .dynsym is its offset in the template, not an
 * address: the loader adds it to the start of the module's block.  .tdata is 12 bytes
 * (a zero word, then t at 8) and starts the template; .tbss follows at the next multiple
 * of its alignment 8: 16, so u is at 16 and the template is 24 bytes, 12 of them in the
 * file.  The symbol type is TLS (6) and the sections are .tdata and .tbss.
 */
static void
test_tls_symbol_value(void)
{
	struct linked result;
	struct build build;
	struct section_view tdata;
	struct section_view tbss;
	struct segment_view segment;
	struct symbol_view symbol;

	/* A shared object exporting two thread-local symbols. */
	build = shared_build();
	link_text(&result, &build, "\t.text\n\t.globl f\nf:\tret\n" TDATA8 "\t.section .tbss,\"awT\",@nobits\n\t.p2align 3\n\t.globl u\n\t.type u,@tls_object\nu:\t.zero 8\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		tdata = need_section(&result, ".tdata");
		tbss = need_section(&result, ".tbss");
		CHECK_U64(tdata.size, 12);
		CHECK_U64(tbss.size, 8);
		CHECK_U64(tbss.address, tdata.address + 16U);

		/* The template. */
		segment = need_segment(&result, P_TLS, 0);
		CHECK_U64(segment.vaddr, tdata.address);
		CHECK_U64(segment.filesz, 12);
		CHECK_U64(segment.memsz, 24);
		CHECK_U64(segment.align, 8);

		/* The symbols. */
		CHECK(dynsym_find(&result, "t", &symbol) != 0);
		CHECK_U64(symbol.info, 0x16);
		CHECK_U64(symbol.value, 8);
		CHECK_U64(symbol.shndx, tdata.index);
		CHECK(dynsym_find(&result, "u", &symbol) != 0);
		CHECK_U64(symbol.info, 0x16);
		CHECK_U64(symbol.value, 16);
		CHECK_U64(symbol.shndx, tbss.index);
	}
	release(&result);
}

/*
 * What a position-independent executable exports.  A name that a shared object also lists
 * (it defines it or lists it as undefined) is exported when the executable defines it,
 * because the loader looks in the executable first: malloc, which libc.so defines too, and
 * environ, which libc.so only uses.  Other names (the entry, local_only) stay inside unless
 * everything is asked for (-E).
 */
static void
test_exports_for_shared_refs(void)
{
	static const struct shared_symbol library[2] = {
		{ "malloc", 0x12, 0, 1, 0x1100, 8 },
		{ "environ", 0x11, 0, 0, 0, 0 }
	};
	static const char text[] = START_TEXT "ret\n\t.globl malloc\n\t.type malloc,@function\nmalloc:\tret\n\t.data\n\t.p2align 3\n\t.globl environ\nenviron:\t.quad 0\n\t.globl local_only\nlocal_only:\t.quad 1\n";
	struct linked result;
	struct build build;
	struct section_view text_section;
	struct section_view data;
	struct symbol_view symbol;

	/* Only the two names the library knows. */
	make_shared("libc.so", library, 2);
	build = pie_build();
	link_text(&result, &build, text, 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text_section = need_section(&result, ".text");
		data = need_section(&result, ".data");
		CHECK_U64(dynsym_count(&result), 3);

		/* malloc is a function in .text after the entry's one byte; environ is the start of .data. */
		CHECK(dynsym_find(&result, "malloc", &symbol) != 0);
		CHECK_U64(symbol.info, 0x12);
		CHECK_U64(symbol.shndx, text_section.index);
		CHECK_U64(symbol.value, text_section.address + 1U);
		CHECK(dynsym_find(&result, "environ", &symbol) != 0);
		CHECK_U64(symbol.info, 0x10);
		CHECK_U64(symbol.shndx, data.index);
		CHECK_U64(symbol.value, data.address);
		CHECK(dynsym_find(&result, "local_only", &symbol) == 0);
		CHECK(dynsym_find(&result, "_start", &symbol) == 0);
	}
	release(&result);

	/* With everything exported the other two are there as well. */
	build.export_dynamic = 1;
	link_text(&result, &build, text, 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text_section = need_section(&result, ".text");
		CHECK_U64(dynsym_count(&result), 5);
		CHECK(dynsym_find(&result, "local_only", &symbol) != 0);
		CHECK_U64(symbol.value, need_section(&result, ".data").address + 8U);
		CHECK(dynsym_find(&result, "_start", &symbol) != 0);
		CHECK_U64(symbol.value, text_section.address);
		CHECK(dynsym_find(&result, "malloc", &symbol) != 0);
		CHECK(dynsym_find(&result, "environ", &symbol) != 0);
	}
	release(&result);
}

/*
 * A shared object with a name: its default-visibility global is exported and its hidden one
 * is not (and a protected one is, as protected); DT_SONAME names it; it has no interpreter.  A call of f to itself goes through the
 * PLT because another module may replace f (at the entry: entry - 4 - (text + 1)), unless
 * the functions are bound to themselves (-Bsymbolic-functions), when it is the plain
 * f - 4 - (text + 1) = -5.
 */
static void
test_shared_output(void)
{
	static const char text[] = "\t.text\n\t.globl f\n\t.type f,@function\nf:\tcall f@PLT\n\tret\n\t.globl g\n\t.hidden g\n\t.type g,@function\ng:\tret\n\t.globl p\n\t.protected p\n\t.type p,@function\np:\tret\n\t.size p, 1\n";
	struct linked result;
	struct build build;
	struct section_view code;
	struct section_view plt;
	struct section_view dynstr;
	struct symbol_view symbol;
	struct rela_view rela;
	uint64_t value;

	/* The exports and the name. */
	build = shared_build();
	link_text(&result, &build, text, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		code = need_section(&result, ".text");
		plt = need_section(&result, ".plt");
		dynstr = need_section(&result, ".dynstr");
		CHECK_U64(file_type(&result), ZC_ET_DYN);
		CHECK_U64(segment_count(&result, P_INTERP), 0);
		CHECK_U64(dynsym_count(&result), 3);
		CHECK(dynsym_find(&result, "f", &symbol) != 0);
		CHECK_U64(symbol.info, 0x12);
		CHECK_U64(symbol.other, 0);
		CHECK_U64(symbol.value, code.address);
		CHECK_U64(symbol.shndx, code.index);
		CHECK(dynsym_find(&result, "g", &symbol) == 0);

		/* A protected name is exported too, with its visibility (3) kept; it is at offset 7 (the call and a ret, then g's ret). */
		CHECK(dynsym_find(&result, "p", &symbol) != 0);
		CHECK_U64(symbol.info, 0x12);
		CHECK_U64(symbol.other, 3);
		CHECK_U64(symbol.value, code.address + 7U);
		CHECK_U64(symbol.size, 1);
		CHECK(dynamic_find(&result, T_SONAME, &value) != 0);
		CHECK_STR(string_at(&result, &dynstr, value), "libx.so");
		CHECK(dynamic_find(&result, T_DEBUG, &value) == 0);

		/* f's own call goes to its PLT entry, which jumps through a slot the loader fills with f. */
		CHECK_U64(plt.size, 16);
		CHECK_U64(word_at(&result, code.address + 1U, 4), (uint32_t)(plt.address - 4U - (code.address + 1U)));
		CHECK_U64(rela_count(&result, ".rela.plt"), 1);
		rela_entry(&result, ".rela.plt", 0, &rela);
		CHECK_U64(rela.type, R_JUMP_SLOT);
		CHECK_U64(rela.symbol, 1);
	}
	release(&result);

	/* Bound to itself: a direct call and no PLT at all. */
	build.symbolic_functions = 1;
	link_text(&result, &build, text, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		code = need_section(&result, ".text");
		CHECK_U64(section_number(&result, ".plt"), 0);
		CHECK_U64(section_number(&result, ".rela.plt"), 0);
		CHECK_U64(word_at(&result, code.address + 1U, 4), 0xfffffffbU);
		CHECK(dynsym_find(&result, "f", &symbol) != 0);
	}
	release(&result);
}

/* The general-dynamic sequence of a shared object's function f for the thread-local t. */
#define GD_SEQUENCE "\t.text\n\t.globl f\nf:\t.byte 0x66\n\tleaq t@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n\tret\n"

/*
 * General-dynamic thread-local access in a shared object keeps its sequence: the
 * instruction bytes are unchanged and the fields point at slots the loader fills.  The
 * sequence is 66 | 48 8d 3d d32 | 66 66 48 e8 d32 (16 bytes: the first field at 4, the call's
 * at 12).  Scanning order gives .got three slots: 0 module and 1 offset of t, 2 the PLT
 * slot of __tls_get_addr.  The loader fills the module slot (DTPMOD64) and the offset slot
 * (DTPOFF64) against t, and the PLT slot with JUMP_SLOT.  A hidden t binds here: its module
 * slot is the module's own (symbol 0) and the offset slot holds the offset 8 and needs no
 * relocation.
 */
static void
test_shared_tls_gd(void)
{
	static const unsigned char head[4] = { 0x66, 0x48, 0x8d, 0x3d };
	static const unsigned char middle[4] = { 0x66, 0x66, 0x48, 0xe8 };
	struct linked result;
	struct build build;
	struct section_view text;
	struct section_view got;
	struct section_view plt;
	struct symbol_view symbol;
	struct rela_view rela;
	unsigned t_index;
	unsigned get_index;

	/* A preemptible t. */
	build = shared_build();
	link_text(&result, &build, GD_SEQUENCE TDATA8, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		plt = need_section(&result, ".plt");
		CHECK_U64(got.size, 24);
		check_bytes(&result, text.address, head, 4);
		check_bytes(&result, text.address + 8U, middle, 4);
		CHECK_U64(word_at(&result, text.address + 4U, 4), (uint32_t)(got.address - 4U - (text.address + 4U)));
		CHECK_U64(word_at(&result, text.address + 12U, 4), (uint32_t)(plt.address - 4U - (text.address + 12U)));

		/* t and __tls_get_addr are in .dynsym. */
		t_index = dynsym_find(&result, "t", &symbol);
		CHECK(t_index != 0);
		get_index = dynsym_find(&result, "__tls_get_addr", &symbol);
		CHECK(get_index != 0);
		CHECK_U64(symbol.shndx, 0);

		/* The pair, sorted by address, and the PLT slot's own relocation. */
		CHECK_U64(rela_count(&result, ".rela.dyn"), 2);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_DTPMOD64);
		CHECK_U64(rela.symbol, t_index);
		CHECK_I64(rela.addend, 0);
		rela_entry(&result, ".rela.dyn", 1, &rela);
		CHECK_U64(rela.offset, got.address + 8U);
		CHECK_U64(rela.type, R_DTPOFF64);
		CHECK_U64(rela.symbol, t_index);
		CHECK_U64(rela_count(&result, ".rela.plt"), 1);
		rela_entry(&result, ".rela.plt", 0, &rela);
		CHECK_U64(rela.offset, got.address + 16U);
		CHECK_U64(rela.type, R_JUMP_SLOT);
		CHECK_U64(rela.symbol, get_index);
		CHECK_U64(word_at(&result, got.address, 8), 0);
		CHECK_U64(word_at(&result, got.address + 8U, 8), 0);
		CHECK_U64(word_at(&result, got.address + 16U, 8), 0);
	}
	release(&result);

	/* A hidden t. */
	link_text(&result, &build, GD_SEQUENCE "\t.hidden t\n" TDATA8, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		CHECK_U64(dynsym_count(&result), 3);
		CHECK(dynsym_find(&result, "f", &symbol) != 0);
		CHECK(dynsym_find(&result, "__tls_get_addr", &symbol) != 0);
		CHECK(dynsym_find(&result, "t", &symbol) == 0);
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_DTPMOD64);
		CHECK_U64(rela.symbol, 0);
		CHECK_U64(word_at(&result, got.address, 8), 0);
		CHECK_U64(word_at(&result, got.address + 8U, 8), 8);
	}
	release(&result);
}

/* The initial-exec load of a shared object's function f for the thread-local t. */
#define IE_LOAD "\t.text\n\t.globl f\nf:\tmovq t@gottpoff(%rip), %rax\n\tret\n"

/*
 * Initial-exec thread-local access in a shared object reads the offset from a slot the
 * loader fills at load time (TPOFF64), which needs the module's block in the static
 * thread-local area: DF_STATIC_TLS (0x10) in DT_FLAGS beside DF_BIND_NOW (8).  For a
 * preemptible t the relocation names t; for a hidden t it names nothing and its addend is
 * t's offset in the template, 8.  movq t@gottpoff(%rip), %rax is 48 8b 05 d32 (field at 3).
 */
static void
test_shared_tls_ie_static_flag(void)
{
	struct linked result;
	struct build build;
	struct section_view text;
	struct section_view got;
	struct symbol_view symbol;
	struct rela_view rela;
	unsigned t_index;
	uint64_t value;

	/* A preemptible t. */
	build = shared_build();
	link_text(&result, &build, IE_LOAD TDATA8, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 8);
		t_index = dynsym_find(&result, "t", &symbol);
		CHECK(t_index != 0);
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_TPOFF64);
		CHECK_U64(rela.symbol, t_index);
		CHECK_I64(rela.addend, 0);
		CHECK_U64(word_at(&result, got.address, 8), 0);
		CHECK_U64(word_at(&result, text.address + 3U, 4), (uint32_t)(got.address - 4U - (text.address + 3U)));
		CHECK(dynamic_find(&result, T_FLAGS, &value) != 0);
		CHECK_U64(value, 0x18);
	}
	release(&result);

	/* A hidden t. */
	link_text(&result, &build, IE_LOAD "\t.hidden t\n" TDATA8, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		CHECK_U64(dynsym_count(&result), 2);
		CHECK(dynsym_find(&result, "f", &symbol) != 0);
		CHECK(dynsym_find(&result, "t", &symbol) == 0);
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_TPOFF64);
		CHECK_U64(rela.symbol, 0);
		CHECK_I64(rela.addend, 8);
		CHECK(dynamic_find(&result, T_FLAGS, &value) != 0);
		CHECK_U64(value, 0x18);
	}
	release(&result);
}

/*
 * General-dynamic access from an executable to a thread-local symbol of a shared object is
 * rewritten to initial-exec: the 16-byte sequence becomes movq %fs:0, %rax (64 48 8b 04 25
 * 00 00 00 00) and addq t@gottpoff(%rip), %rax (48 03 05 d32), where d32 = slot - (start +
 * 16) is relative to the end of the sequence.  The slot holds TPOFF64 against t, and the
 * call to __tls_get_addr is gone, so that name is not imported.
 */
static void
test_pie_tls_gd_shared_symbol(void)
{
	static const struct shared_symbol library[1] = {
		{ "t", 0x16, 0, 1, 0, 4 }
	};
	static const unsigned char first[12] = { 0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0, 0x48, 0x03, 0x05 };
	struct linked result;
	struct build build;
	struct section_view text;
	struct section_view got;
	struct symbol_view symbol;
	struct rela_view rela;
	unsigned t_index;
	uint64_t value;

	/* A program whose general-dynamic access names t of the library. */
	make_shared("libt.so", library, 1);
	build = pie_build();
	link_text(&result, &build, START_TEXT ".byte 0x66\n\tleaq t@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n\tret\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		CHECK_U64(got.size, 8);
		check_bytes(&result, text.address, first, 12);
		CHECK_U64(word_at(&result, text.address + 12U, 4), (uint32_t)(got.address - (text.address + 16U)));
		CHECK_U64(word_at(&result, text.address + 16U, 1), 0xc3);

		/* The relocation of the slot and the imports. */
		t_index = dynsym_find(&result, "t", &symbol);
		CHECK(t_index != 0);
		CHECK_U64(symbol.info, 0x16);
		CHECK_U64(symbol.shndx, 0);
		CHECK(dynsym_find(&result, "__tls_get_addr", &symbol) == 0);
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_TPOFF64);
		CHECK_U64(rela.symbol, t_index);
		CHECK_I64(rela.addend, 0);
		CHECK_U64(word_at(&result, got.address, 8), 0);
		CHECK_U64(section_number(&result, ".plt"), 0);

		/* An executable does not set the shared object's flag for the static block. */
		CHECK(dynamic_find(&result, T_FLAGS, &value) != 0);
		CHECK_U64(value, 8);
	}
	release(&result);
}


/*
 * An initial-exec load that cannot be rewritten (movl, not a movq load or an add) keeps its
 * slot even for a thread-local symbol of the executable itself; the slot then holds the
 * constant offset from the thread pointer and the loader has nothing to do.  The offset is
 * the loader's layout for the executable's template (variant II: the template ends at the thread
 * pointer, its start padded so that its place modulo the alignment is kept): distance = size
 * + ((0 - start - size) & (align - 1)) and the offset of t is (t's place in the template) -
 * distance.  movl t@gottpoff(%rip), %eax is 8b 05 d32 (field at 2).
 */
static void
test_pie_tls_ie_constant(void)
{
	struct linked result;
	struct build build;
	struct section_view text;
	struct section_view got;
	struct segment_view tls;
	uint64_t distance;
	uint64_t expected;

	/* A program with its own thread-local t at 8 in a 12-byte template. */
	build = pie_build();
	link_text(&result, &build, START_TEXT "movl t@gottpoff(%rip), %eax\n\tret\n" TDATA8, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		tls = need_segment(&result, P_TLS, 0);
		CHECK_U64(tls.memsz, 12);
		CHECK_U64(tls.align, 8);
		distance = tls.memsz + ((0U - tls.vaddr - tls.memsz) & (tls.align - 1U));
		expected = 8U - distance;
		CHECK_U64(got.size, 8);
		CHECK_U64(word_at(&result, got.address, 8), expected);
		CHECK_U64(word_at(&result, text.address + 2U, 4), (uint32_t)(got.address - 4U - (text.address + 2U)));
		CHECK_U64(section_number(&result, ".rela.dyn"), 0);
	}
	release(&result);
}

/*
 * The local-dynamic model in a shared object asks the loader for the module's own number:
 * the pair of slots has DTPMOD64 with no symbol at the first and nothing at the second (0,
 * no relocation); the offset of the block's symbol is fixed here: leaq t@dtpoff(%rax), %rcx
 * (48 8d 88 d32, the field at 15) holds 8, t's offset in the template.  The code is leaq
 * t@tlsld(%rip), %rdi (48 8d 3d d32, field at 3), call __tls_get_addr@PLT (e8 d32 at 7, the
 * field at 8), and the leaq at 12.  The slots are the pair (0, 1) and the PLT slot 2.
 */
static void
test_shared_tls_ld(void)
{
	struct linked result;
	struct build build;
	struct section_view text;
	struct section_view got;
	struct section_view plt;
	struct rela_view rela;

	/* A hidden t, so that the offset is a link-time constant. */
	build = shared_build();
	link_text(&result, &build, "\t.text\n\t.globl f\nf:\tleaq t@tlsld(%rip), %rdi\n\tcall __tls_get_addr@PLT\n\tleaq t@dtpoff(%rax), %rcx\n\tret\n\t.hidden t\n" TDATA8, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		text = need_section(&result, ".text");
		got = need_section(&result, ".got");
		plt = need_section(&result, ".plt");
		CHECK_U64(got.size, 24);
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_DTPMOD64);
		CHECK_U64(rela.symbol, 0);
		CHECK_I64(rela.addend, 0);
		CHECK_U64(word_at(&result, got.address, 8), 0);
		CHECK_U64(word_at(&result, got.address + 8U, 8), 0);
		CHECK_U64(word_at(&result, text.address + 3U, 4), (uint32_t)(got.address - 4U - (text.address + 3U)));
		CHECK_U64(word_at(&result, text.address + 8U, 4), (uint32_t)(plt.address - 4U - (text.address + 8U)));
		CHECK_U64(word_at(&result, text.address + 15U, 4), 8);
		CHECK_U64(rela_count(&result, ".rela.plt"), 1);
	}
	release(&result);
}

/*
 * The section numbers of .dynsym are the header numbers of the output file.  An output section
 * with nothing in it has no header, so a name defined in one is a plain value (absolute), and
 * the others are counted without it; an absolute symbol is absolute and keeps its value.  The
 * empty one here is .rodata, which comes before .data in the layout.
 */
static void
test_dynsym_section_numbers(void)
{
	struct linked result;
	struct build build;
	struct zc_obj *object;
	struct symbol_view symbol;
	struct section_view data;

	/* Everything is exported (-E): a name in the empty .rodata, an absolute one and one in .data. */
	object = assemble(START_TEXT "ret\n\t.section .rodata\n\t.globl marker\nmarker:\n\t.globl absv\n\t.data\n\t.p2align 3\n\t.globl dat\ndat:\t.quad 1\n");
	make_absolute(object, "absv", 0x77);
	build = pie_build();
	build.export_dynamic = 1;
	run_link(&result, &build, &object, 1, 0);
	free_object(object);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		data = need_section(&result, ".data");
		CHECK_U64(section_number(&result, ".rodata"), 0);
		CHECK(dynsym_find(&result, "marker", &symbol) != 0);
		CHECK_U64(symbol.shndx, ZC_SHN_ABS);
		CHECK(dynsym_find(&result, "absv", &symbol) != 0);
		CHECK_U64(symbol.shndx, ZC_SHN_ABS);
		CHECK_U64(symbol.value, 0x77);
		CHECK(dynsym_find(&result, "dat", &symbol) != 0);
		CHECK_U64(symbol.shndx, data.index);
		CHECK_U64(symbol.value, data.address);
	}
	release(&result);

	/* A GOT that holds no slot (only its start is used) is still a section of the file, with a header number of its own: the later sections' numbers count it. */
	build = pie_build();
	build.export_dynamic = 1;
	link_text(&result, &build, START_TEXT "leaq _GLOBAL_OFFSET_TABLE_(%rip), %rax\n\t.data\n\t.p2align 3\n\t.globl dat\ndat:\t.quad 1\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		data = need_section(&result, ".data");
		CHECK_U64(need_section(&result, ".got").size, 0);
		CHECK(dynsym_find(&result, "dat", &symbol) != 0);
		CHECK_U64(symbol.shndx, data.index);
	}
	release(&result);
}

/*
 * A symbol the linker defines that has no section of its own, the start of the headers
 * (__ehdr_start), is where the output is loaded, so a pointer to it or a slot for it is
 * relocated: RELATIVE with the addend 0 (the output's own start is 0) both for the data
 * word and for the slot, and the table lists them by address (the slot's, in .got, comes
 * before .data).  addq __ehdr_start@GOTPCREL(%rip), %rax keeps its slot.
 */
static void
test_pie_headers_symbol(void)
{
	struct linked result;
	struct build build;
	struct section_view got;
	struct section_view data;
	struct rela_view rela;

	/* The slot and the data word. */
	build = pie_build();
	link_text(&result, &build, START_TEXT "addq __ehdr_start@GOTPCREL(%rip), %rax\n\t.data\n\t.p2align 3\n\t.quad __ehdr_start\n", 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		got = need_section(&result, ".got");
		data = need_section(&result, ".data");
		CHECK_U64(rela_count(&result, ".rela.dyn"), 2);
		rela_entry(&result, ".rela.dyn", 0, &rela);
		CHECK_U64(rela.offset, got.address);
		CHECK_U64(rela.type, R_RELATIVE);
		CHECK_U64(rela.symbol, 0);
		CHECK_I64(rela.addend, 0);
		rela_entry(&result, ".rela.dyn", 1, &rela);
		CHECK_U64(rela.offset, data.address);
		CHECK_U64(rela.type, R_RELATIVE);
		CHECK_I64(rela.addend, 0);
		CHECK_U64(word_at(&result, got.address, 8), 0);
		CHECK_U64(word_at(&result, data.address, 8), 0);
	}
	release(&result);
}

/* Reads a whole text file into a buffer, for the checker's report. */
static void
read_text(
	const char *path,
	char *text,
	size_t size)
{
	FILE *file;
	size_t length;

	/* An empty text when the file is not there. */
	text[0] = '\0';
	file = fopen(path, "rb");
	if (file == NULL)
		return;
	length = fread(text, 1, size - 1U, file);
	text[length] = '\0';
	fclose(file);
}

/* Runs the tree's checker of dynamic ELF files over bytes with the extra arguments: 0 when it accepts them. */
static int
run_checker(
	const unsigned char *bytes,
	size_t size,
	const char *arguments)
{
	char script[512];
	char input[300];
	char report[300];
	char command[1400];
	char text[1024];
	const char *marker;
	int status;

	/* The checker's place in the tree, found from this file's own path. */
	marker = strstr(__FILE__, "/userland/base/cc/tests/unit/");
	CHECK(marker != NULL);
	if (marker == NULL)
		return -1;
	sprintf(script, "%.*s/mk/tools/check-dynamic-elf.py", (int)(marker - __FILE__), __FILE__);

	/* The file to check and where the checker's report goes. */
	sprintf(input, "%s.chk", output_path);
	sprintf(report, "%s.rpt", output_path);
	write_file(input, bytes, size);
	sprintf(command, "/usr/bin/python3 -I %s --machine x86_64 %s %s > %s 2>&1", script, arguments, input, report);
	status = system(command);
	read_text(report, text, sizeof(text));
	if (status != 0)
		fprintf(stderr, "checker: %s\n", text);
	remove(input);
	remove(report);

	/* The status the shell gave. */
	return status;
}

/*
 * The outputs pass the tree's checker of dynamic ELF files: a position-independent program
 * that needs libc.so (a PLT call, a GOT load, relative and symbolic pointers), and a shared
 * library named libx.so with general-dynamic thread-local access, and a program whose
 * general-dynamic access to a thread-local name of libc.so became initial-exec (TPOFF64).
 */
static void
test_check_dynamic_elf(void)
{
	static const struct shared_symbol tls_library[2] = {
		{ "puts", 0x12, 0, 1, 0x1000, 8 },
		{ "t", 0x16, 0, 1, 0, 4 }
	};
	struct linked result;
	struct build build;

	/* The program. */
	make_shared("libc.so", libc_symbols, 3);
	build = pie_build();
	link_text(&result, &build, START_TEXT "call puts@PLT\n\tmovq stdout@GOTPCREL(%rip), %rax\n\tret\n\t.data\n\t.p2align 3\nx:\t.quad _start\n\t.quad puts\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0)
		CHECK_I64(run_checker(result.bytes, result.size, "--role program"), 0);
	release(&result);

	/* A program with zero-filled data and no initialized data: the protected part of the writable load ends on a page, so .bss starts on the next page, past the end of the loaded part; the checker rejects a section header that says a place past the end of the file. */
	make_shared("libc.so", libc_symbols, 3);
	build = pie_build();
	link_text(&result, &build, START_TEXT "call puts@PLT\n\tret\n\t.bss\n\t.p2align 3\n\t.zero 16\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0)
		CHECK_I64(run_checker(result.bytes, result.size, "--role program"), 0);
	release(&result);

	/* A program that reaches a thread-local symbol of libc.so with the general-dynamic sequence, which is rewritten to initial-exec: its slot has TPOFF64. */
	make_shared("libc.so", tls_library, 2);
	build = pie_build();
	link_text(&result, &build, START_TEXT ".byte 0x66\n\tleaq t@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n\tcall puts@PLT\n\tret\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status == 0) {
		CHECK_U64(rela_count(&result, ".rela.dyn"), 1);
		CHECK_I64(run_checker(result.bytes, result.size, "--role program"), 0);
	}
	release(&result);

	/* The library. */
	build = shared_build();
	link_text(&result, &build, "\t.text\n\t.globl f\n\t.type f,@function\nf:\tcall puts@PLT\n\tmovq gx@GOTPCREL(%rip), %rax\n\t.byte 0x66\n\tleaq t@tlsgd(%rip), %rdi\n\t.byte 0x66, 0x66, 0x48\n\tcall __tls_get_addr@PLT\n\tret\n\t.data\n\t.p2align 3\n\t.globl gx\ngx:\t.quad f\n" TDATA8, 0);
	CHECK_I64(result.status, 0);
	if (result.status == 0)
		CHECK_I64(run_checker(result.bytes, result.size, "--role shared-library --soname libx.so"), 0);
	release(&result);
}

/*
 * A section with no bytes in the file has its place inside the file in its header, even when
 * the layout puts it past the end of the loaded part.  A program with a call through the PLT
 * (so a GOT) and a .bss, and no initialized data: the writable load starts on a page and the
 * protected part (the dynamic section and the GOT) ends inside it; .bss is on the next page,
 * which is past the end of the loaded part, so its header names the end of the loaded part
 * (the largest p_offset + p_filesz of the loads) and keeps its address.
 */
static void
test_nobits_offset_in_file(void)
{
	struct linked result;
	struct build build;
	struct section_view bss;
	struct section_view got;
	struct segment_view load;
	uint64_t end;
	unsigned count;
	unsigned index;

	/* The link. */
	make_shared("libc.so", libc_symbols, 3);
	build = pie_build();
	link_text(&result, &build, START_TEXT "call puts@PLT\n\tret\n\t.bss\n\t.p2align 3\n\t.zero 16\n", 1);
	CHECK_I64(result.status, 0);
	if (result.status != 0) {
		release(&result);
		return;
	}

	/* The end of the loaded part from the program headers. */
	end = 0;
	count = segment_count(&result, P_LOAD);
	for (index = 0; index < count; index++) {
		load = need_segment(&result, P_LOAD, index);
		if (load.offset + load.filesz > end)
			end = load.offset + load.filesz;
	}

	/* The .bss starts on a page after the protected part, and past the end of the loaded part. */
	bss = need_section(&result, ".bss");
	got = need_section(&result, ".got");
	CHECK_U64(bss.type, ZC_SHT_NOBITS);
	CHECK_U64(bss.size, 16);
	CHECK_U64(bss.address, round_up(got.address + got.size, PAGE));
	CHECK(bss.address > end);

	/* Its header says the end of the loaded part, which is inside the file; the address is the layout's. */
	CHECK_U64(bss.offset, end);
	CHECK(bss.offset <= result.size);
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
	sprintf(output_path, "%s/zcc-lddyn-%lu.out", directory, (unsigned long)getpid());
	sprintf(shared_path, "%s/zcc-lddyn-%lu.so", directory, (unsigned long)getpid());

	/* Runs the tests in the order they are written. */
	test_sysv_hash();
	test_hash_table_layout();
	test_pie_got_relative();
	test_pie_glob_dat();
	test_plt_jump_slot();
	test_pc32_shared_data_error();
	test_abs64_data();
	test_32_in_pie_error();
	test_dynamic_tags();
	test_interp_and_phdrs();
	test_relro_page_end();
	test_pie_got_weak_and_abs();
	test_tls_symbol_value();
	test_exports_for_shared_refs();
	test_shared_output();
	test_shared_tls_gd();
	test_shared_tls_ie_static_flag();
	test_pie_tls_gd_shared_symbol();
	test_pie_tls_ie_constant();
	test_shared_tls_ld();
	test_pie_headers_symbol();
	test_dynsym_section_numbers();
	test_check_dynamic_elf();
	test_nobits_offset_in_file();

	/* The shared object file the tests made is no longer needed. */
	remove(shared_path);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_dyn");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
