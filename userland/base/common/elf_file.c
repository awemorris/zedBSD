/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements a reader for ELF files held in memory.
 */

#include "userland/base/common/elf_file.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * The sizes in bytes of the structures of the two ELF classes.
 *
 * Values referenced: [GABI] the Elf32 and Elf64 structure declarations of
 * the ELF Header, Sections, Symbol Table, Relocation, Program Header and
 * Dynamic Section chapters.
 */
#define ELF32_HEADER_SIZE 52
#define ELF64_HEADER_SIZE 64
#define ELF32_SECTION_SIZE 40
#define ELF64_SECTION_SIZE 64
#define ELF32_SEGMENT_SIZE 32
#define ELF64_SEGMENT_SIZE 56
#define ELF32_SYMBOL_SIZE 16
#define ELF64_SYMBOL_SIZE 24
#define ELF32_REL_SIZE 8
#define ELF64_REL_SIZE 16
#define ELF32_RELA_SIZE 12
#define ELF64_RELA_SIZE 24
#define ELF32_DYNAMIC_SIZE 8
#define ELF64_DYNAMIC_SIZE 16

/* The size in bytes of an entry of the SHT_SYMTAB_SHNDX table. */
#define SYMTAB_SHNDX_SIZE 4

/* Marks a symbol table that has no SHT_SYMTAB_SHNDX section. */
#define SHNDX_NONE ((size_t)-1)

/* The size in bytes of the identification at the start of every ELF file. */
#define IDENT_SIZE 16

static uint16_t get16(const unsigned char *p, int big_endian);
static uint32_t get32(const unsigned char *p, int big_endian);
static uint64_t get64(const unsigned char *p, int big_endian);
static int64_t sign_extend32(uint32_t value);
static int64_t sign_extend64(uint64_t value);
static int range_ok(uint64_t offset, uint64_t length, size_t size);
static int read_header(const unsigned char *data, size_t size, struct elf_file *file);
static int read_sections(struct elf_file *file);
static void read_section(const struct elf_file *file, const unsigned char *entry, struct elf_file_section *section);
static int read_segments(struct elf_file *file);
static int read_shndx_sections(struct elf_file *file);
static void read_segment(const struct elf_file *file, const unsigned char *entry, struct elf_file_segment *segment);
static int section_names_index(const struct elf_file *file, size_t *index);
static const unsigned char *entry_pointer(const struct elf_file *file, size_t section, size_t index, uint64_t minimum);
static int dynamic_region(const struct elf_file *file, const unsigned char **base, uint64_t *length);
static size_t dynamic_entries(const struct elf_file *file, const unsigned char *base, uint64_t length);

/*
 * Opens an ELF file held in memory.
 *
 * Returns 0 and fills file, or an error number and leaves file zeroed.
 */
int
elf_file_open(
	const unsigned char *data,
	size_t size,
	struct elf_file *file)
{
	int error;
	size_t names_index;

	/* Starts from an empty file so every failure leaves nothing behind. */
	memset(file, 0, sizeof(*file));

	/* Decodes the identification and the ELF header. */
	error = read_header(data, size, file);
	if (error != 0) {
		elf_file_close(file);
		return error;
	}

	/* Decodes the section header table. */
	error = read_sections(file);
	if (error != 0) {
		elf_file_close(file);
		return error;
	}

	/* Decodes the program header table. */
	error = read_segments(file);
	if (error != 0) {
		elf_file_close(file);
		return error;
	}

	/* Records which section holds the extended indexes of each table. */
	error = read_shndx_sections(file);
	if (error != 0) {
		elf_file_close(file);
		return error;
	}

	/* Refuses a section name table that is not one of the sections. */
	if (file->section_count != 0) {
		error = section_names_index(file, &names_index);
		if (error != 0) {
			elf_file_close(file);
			return error;
		}
	}

	/* Succeeded: the file is open and every table lies inside the data. */
	return 0;
}

/*
 * Releases what elf_file_open allocated and zeroes file.
 */
void
elf_file_close(
	struct elf_file *file)
{
	/* Releases the section header table. */
	free(file->sections);

	/* Releases the program header table. */
	free(file->segments);

	/* Releases the table of extended index sections. */
	free(file->shndx_sections);

	/* Leaves a closed file that a second close can safely see. */
	memset(file, 0, sizeof(*file));
}

/*
 * Returns the name of a section, or "" when it cannot be read.
 */
const char *
elf_file_section_name(
	const struct elf_file *file,
	size_t index)
{
	size_t names_index;
	const char *name;
	int error;

	/* Gives no name to a section that does not exist. */
	if (index >= file->section_count)
		return "";

	/* Finds the string table the section names live in. */
	error = section_names_index(file, &names_index);
	if (error != 0)
		return "";

	/* Reads the name from that string table. */
	name = elf_file_string(file, names_index, file->sections[index].name);
	if (name == NULL)
		return "";

	/* Succeeded: the name of the section. */
	return name;
}

/*
 * Reads one symbol of a symbol table section.
 */
int
elf_file_symbol(
	const struct elf_file *file,
	size_t section,
	size_t index,
	struct elf_file_symbol *symbol)
{
	const unsigned char *entry;
	const unsigned char *shndx_entry;
	const struct elf_file_section *table;
	const struct elf_file_section *shndx_table;
	uint64_t minimum;
	unsigned char info;
	unsigned char other;
	size_t shndx_section;

	/* Refuses a section index outside the section table. */
	if (section >= file->section_count)
		return EINVAL;

	/* Refuses a section that is not a symbol table. */
	table = &file->sections[section];
	if (table->type != ELF_FILE_SHT_SYMTAB) {
		if (table->type != ELF_FILE_SHT_DYNSYM)
			return EINVAL;
	}

	/* Finds where the entry lies, or refuses an entry that does not exist. */
	minimum = ELF32_SYMBOL_SIZE;
	if (file->is64)
		minimum = ELF64_SYMBOL_SIZE;
	entry = entry_pointer(file, section, index, minimum);
	if (entry == NULL)
		return EINVAL;

	/* Decodes the fields of the entry at the positions of its class. */
	memset(symbol, 0, sizeof(*symbol));
	if (file->is64) {
		symbol->name = get32(entry, file->big_endian);
		info = entry[4];
		other = entry[5];
		symbol->shndx = get16(entry + 6, file->big_endian);
		symbol->value = get64(entry + 8, file->big_endian);
		symbol->size = get64(entry + 16, file->big_endian);
	} else {
		symbol->name = get32(entry, file->big_endian);
		symbol->value = get32(entry + 4, file->big_endian);
		symbol->size = get32(entry + 8, file->big_endian);
		info = entry[12];
		other = entry[13];
		symbol->shndx = get16(entry + 14, file->big_endian);
	}

	/* Splits the packed binding, type and visibility. */
	symbol->bind = (unsigned char)(info >> 4);
	symbol->type = (unsigned char)(info & 0xf);
	symbol->visibility = (unsigned char)(other & 0x3);

	/* Leaves a section index that fits in the field as it is. */
	if (symbol->shndx != ELF_FILE_SHN_XINDEX) {
		/* Succeeded: a symbol with an ordinary section index. */
		return 0;
	}

	/* Looks for the table of extended section indexes of this symbol table. */
	shndx_section = file->shndx_sections[section];

	/* Keeps the escape value when the file has no extended index table. */
	if (shndx_section == SHNDX_NONE) {
		/* Succeeded: the escape value is all the file says. */
		return 0;
	}

	/* Refuses an extended index table that has no entry for this symbol. */
	shndx_table = &file->sections[shndx_section];
	if (index >= shndx_table->size / SYMTAB_SHNDX_SIZE)
		return EINVAL;

	/* Reads the extended section index of this symbol. */
	shndx_entry = file->data + shndx_table->offset +
		      (uint64_t)index * SYMTAB_SHNDX_SIZE;
	symbol->shndx = get32(shndx_entry, file->big_endian);

	/* Succeeded: the symbol with its extended section index. */
	return 0;
}

/*
 * Reads one relocation of a relocation section.
 */
int
elf_file_relocation(
	const struct elf_file *file,
	size_t section,
	size_t index,
	struct elf_file_relocation *relocation)
{
	const unsigned char *entry;
	const struct elf_file_section *table;
	uint64_t minimum;
	uint64_t info;
	int has_addend;

	/* Refuses a section index outside the section table. */
	if (section >= file->section_count)
		return EINVAL;

	/* Refuses a section that is not a relocation table. */
	table = &file->sections[section];
	if (table->type != ELF_FILE_SHT_REL) {
		if (table->type != ELF_FILE_SHT_RELA)
			return EINVAL;
	}

	/* Chooses the entry size of the table's kind and class. */
	has_addend = table->type == ELF_FILE_SHT_RELA;
	if (file->is64 && has_addend)
		minimum = ELF64_RELA_SIZE;
	else if (file->is64)
		minimum = ELF64_REL_SIZE;
	else if (has_addend)
		minimum = ELF32_RELA_SIZE;
	else
		minimum = ELF32_REL_SIZE;

	/* Finds where the entry lies, or refuses an entry that does not exist. */
	entry = entry_pointer(file, section, index, minimum);
	if (entry == NULL)
		return EINVAL;

	/* Decodes the fields of the entry at the positions of its class. */
	memset(relocation, 0, sizeof(*relocation));
	relocation->has_addend = has_addend;
	if (file->is64) {
		relocation->offset = get64(entry, file->big_endian);
		info = get64(entry + 8, file->big_endian);
		relocation->type = (uint32_t)(info & 0xffffffff);
		relocation->symbol = (uint32_t)(info >> 32);
		if (has_addend) {
			relocation->addend =
			    sign_extend64(get64(entry + 16, file->big_endian));
		}
	} else {
		relocation->offset = get32(entry, file->big_endian);
		info = get32(entry + 4, file->big_endian);
		relocation->type = (uint32_t)(info & 0xff);
		relocation->symbol = (uint32_t)(info >> 8);
		if (has_addend) {
			relocation->addend =
			    sign_extend32(get32(entry + 8, file->big_endian));
		}
	}

	/* Succeeded: the relocation is decoded. */
	return 0;
}

/*
 * Reads one entry of the dynamic array.
 */
int
elf_file_dynamic(
	const struct elf_file *file,
	size_t index,
	int64_t *tag,
	uint64_t *value)
{
	const unsigned char *base;
	const unsigned char *entry;
	uint64_t length;
	size_t count;
	int found;

	/* Finds the dynamic array, or refuses a file that has none. */
	found = dynamic_region(file, &base, &length);
	if (!found)
		return EINVAL;

	/* Counts the entries up to and including the terminator. */
	count = dynamic_entries(file, base, length);

	/* Refuses an index past the last entry. */
	if (index >= count)
		return EINVAL;

	/* Decodes the entry at the positions of its class. */
	if (file->is64) {
		entry = base + (uint64_t)index * ELF64_DYNAMIC_SIZE;
		*tag = sign_extend64(get64(entry, file->big_endian));
		*value = get64(entry + 8, file->big_endian);
	} else {
		entry = base + (uint64_t)index * ELF32_DYNAMIC_SIZE;
		*tag = sign_extend32(get32(entry, file->big_endian));
		*value = get32(entry + 4, file->big_endian);
	}

	/* Succeeded: the entry is decoded. */
	return 0;
}

/*
 * Returns the string at an offset of a string table section.
 */
const char *
elf_file_string(
	const struct elf_file *file,
	size_t string_section,
	uint64_t offset)
{
	const struct elf_file_section *table;
	const unsigned char *start;
	const unsigned char *terminator;

	/* Refuses a section index outside the section table. */
	if (string_section >= file->section_count)
		return NULL;

	/* Refuses a section that is not a string table. */
	table = &file->sections[string_section];
	if (table->type != ELF_FILE_SHT_STRTAB)
		return NULL;

	/* Refuses an offset outside the string table. */
	if (offset >= table->size)
		return NULL;

	/* Looks for the end of the string without leaving the string table. */
	start = file->data + table->offset + offset;
	terminator = memchr(start, 0, (size_t)(table->size - offset));
	if (terminator == NULL)
		return NULL;

	/* Succeeded: the terminated string. */
	return (const char *)start;
}

/*
 * Returns the load address of a section.
 */
uint64_t
elf_file_section_load_address(
	const struct elf_file *file,
	size_t index)
{
	const struct elf_file_section *section;
	const struct elf_file_segment *segment;
	uint64_t distance;
	size_t i;

	/* Gives address 0 to a section that does not exist. */
	if (index >= file->section_count)
		return 0;
	section = &file->sections[index];

	/* A section that is not loaded has no segment to be placed by. */
	if ((section->flags & ELF_FILE_SHF_ALLOC) == 0)
		return section->addr;

	/* Looks for the first loadable segment that holds the whole section. */
	for (i = 0;
	     i < file->segment_count;
	     i++) {
		segment = &file->segments[i];
		if (segment->type != ELF_FILE_PT_LOAD)
			continue;
		if (section->addr < segment->vaddr)
			continue;
		distance = section->addr - segment->vaddr;
		if (distance > segment->memsz)
			continue;
		if (section->size > segment->memsz - distance)
			continue;

		/* A section of no size is not held at the end of a segment. */
		if (section->size == 0) {
			if (distance >= segment->memsz)
				continue;
		}

		/* Succeeded: the section lies at the same distance from p_paddr. */
		return segment->paddr + distance;
	}

	/* No segment holds the section, so its address is its load address. */
	return section->addr;
}

/*
 * Returns the number of entries of a section.
 */
size_t
elf_file_entry_count(
	const struct elf_file *file,
	size_t section)
{
	const struct elf_file_section *entry;
	uint64_t count;

	/* Counts no entries in a section that does not exist. */
	if (section >= file->section_count)
		return 0;

	/* Counts no entries in a section whose entries have no size. */
	entry = &file->sections[section];
	if (entry->entsize == 0)
		return 0;

	/* Divides the section size into whole entries. */
	count = entry->size / entry->entsize;

	/* Succeeded: the number of whole entries. */
	return (size_t)count;
}

/*
 * Returns the number of entries of the dynamic array, DT_NULL included.
 */
size_t
elf_file_dynamic_count(
	const struct elf_file *file)
{
	const unsigned char *base;
	uint64_t length;
	size_t count;
	int found;

	/* Counts no entries in a file that has no dynamic array. */
	found = dynamic_region(file, &base, &length);
	if (!found)
		return 0;

	/* Counts the entries up to and including the terminator. */
	count = dynamic_entries(file, base, length);

	/* Succeeded: the number of entries. */
	return count;
}

/*
 * Reads a 16-bit unsigned value in the byte order of the file.
 */
static uint16_t
get16(
	const unsigned char *p,
	int big_endian)
{
	uint16_t value;

	/* Puts the bytes together from the most significant one. */
	if (big_endian) {
		value = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
	} else {
		value = (uint16_t)(((uint16_t)p[1] << 8) | p[0]);
	}

	/* Succeeded: the value of the two bytes. */
	return value;
}

/*
 * Reads a 32-bit unsigned value in the byte order of the file.
 */
static uint32_t
get32(
	const unsigned char *p,
	int big_endian)
{
	uint32_t value;

	/* Puts the bytes together in the byte order of the file. */
	if (big_endian) {
		value = ((uint32_t)p[0] << 24) |
			((uint32_t)p[1] << 16) |
			((uint32_t)p[2] << 8) |
			(uint32_t)p[3];
	} else {
		value = ((uint32_t)p[3] << 24) |
			((uint32_t)p[2] << 16) |
			((uint32_t)p[1] << 8) |
			(uint32_t)p[0];
	}

	/* Succeeded: the value of the four bytes. */
	return value;
}

/*
 * Reads a 64-bit unsigned value in the byte order of the file.
 */
static uint64_t
get64(
	const unsigned char *p,
	int big_endian)
{
	uint64_t high;
	uint64_t low;
	uint64_t value;

	/* Reads the two 32-bit halves, most significant half first for MSB. */
	if (big_endian) {
		high = get32(p, 1);
		low = get32(p + 4, 1);
	} else {
		high = get32(p + 4, 0);
		low = get32(p, 0);
	}
	value = (high << 32) | low;

	/* Succeeded: the value of the eight bytes. */
	return value;
}

/*
 * Widens a 32-bit two's complement value to a signed 64-bit value.
 */
static int64_t
sign_extend32(
	uint32_t value)
{
	int64_t widened;

	/* Negates the magnitude without leaving the range of the type. */
	if ((value & 0x80000000u) != 0) {
		widened = -(int64_t)(0xffffffffu - value) - 1;
	} else {
		widened = (int64_t)value;
	}

	/* Succeeded: the signed value. */
	return widened;
}

/*
 * Reinterprets a 64-bit two's complement value as a signed value.
 */
static int64_t
sign_extend64(
	uint64_t value)
{
	int64_t signed_value;

	/* Negates the magnitude without leaving the range of the type. */
	if ((value >> 63) != 0) {
		signed_value = -(int64_t)(~value) - 1;
	} else {
		signed_value = (int64_t)value;
	}

	/* Succeeded: the signed value. */
	return signed_value;
}

/*
 * Tells whether a range of bytes lies inside a buffer of the given size.
 *
 * It is written so that offset + length never overflows.
 */
static int
range_ok(
	uint64_t offset,
	uint64_t length,
	size_t size)
{
	/* Refuses a range longer than the buffer. */
	if (length > (uint64_t)size)
		return 0;

	/* Refuses a range that starts too late to fit. */
	if (offset > (uint64_t)size - length)
		return 0;

	/* Succeeded: the range lies inside the buffer. */
	return 1;
}

/*
 * Decodes the identification and the ELF header into file.
 */
static int
read_header(
	const unsigned char *data,
	size_t size,
	struct elf_file *file)
{
	const unsigned char *h;
	struct elf_file_header *header;
	int magic;

	/* Refuses data too short to hold an identification. */
	if (data == NULL || size < IDENT_SIZE)
		return EINVAL;

	/* Refuses data that does not start with the ELF magic number. */
	magic = memcmp(data, "\177ELF", 4);
	if (magic != 0)
		return EINVAL;

	/* Refuses a class that is neither ELFCLASS32 nor ELFCLASS64. */
	if (data[4] != ELF_FILE_CLASS32) {
		if (data[4] != ELF_FILE_CLASS64)
			return EINVAL;
	}

	/* Refuses a byte order that is neither ELFDATA2LSB nor ELFDATA2MSB. */
	if (data[5] != ELF_FILE_DATA2LSB) {
		if (data[5] != ELF_FILE_DATA2MSB)
			return EINVAL;
	}
	file->data = data;
	file->size = size;
	file->is64 = data[4] == ELF_FILE_CLASS64;
	file->big_endian = data[5] == ELF_FILE_DATA2MSB;

	/* Refuses data too short to hold the whole ELF header of its class. */
	if (file->is64 && size < ELF64_HEADER_SIZE)
		return EINVAL;
	if (!file->is64 && size < ELF32_HEADER_SIZE)
		return EINVAL;

	/* Decodes the fields of the ELF header at the positions of its class. */
	h = data;
	header = &file->header;
	header->osabi = h[7];
	header->abiversion = h[8];
	header->type = get16(h + 16, file->big_endian);
	header->machine = get16(h + 18, file->big_endian);
	header->version = get32(h + 20, file->big_endian);
	if (file->is64) {
		header->entry = get64(h + 24, file->big_endian);
		header->phoff = get64(h + 32, file->big_endian);
		header->shoff = get64(h + 40, file->big_endian);
		header->flags = get32(h + 48, file->big_endian);
		header->ehsize = get16(h + 52, file->big_endian);
		header->phentsize = get16(h + 54, file->big_endian);
		header->phnum = get16(h + 56, file->big_endian);
		header->shentsize = get16(h + 58, file->big_endian);
		header->shnum = get16(h + 60, file->big_endian);
		header->shstrndx = get16(h + 62, file->big_endian);
	} else {
		header->entry = get32(h + 24, file->big_endian);
		header->phoff = get32(h + 28, file->big_endian);
		header->shoff = get32(h + 32, file->big_endian);
		header->flags = get32(h + 36, file->big_endian);
		header->ehsize = get16(h + 40, file->big_endian);
		header->phentsize = get16(h + 42, file->big_endian);
		header->phnum = get16(h + 44, file->big_endian);
		header->shentsize = get16(h + 46, file->big_endian);
		header->shnum = get16(h + 48, file->big_endian);
		header->shstrndx = get16(h + 50, file->big_endian);
	}

	/* Succeeded: the header is decoded. */
	return 0;
}

/*
 * Decodes the section header table and checks every section's data range.
 */
static int
read_sections(
	struct elf_file *file)
{
	struct elf_file_section first;
	const unsigned char *entry;
	uint64_t count;
	uint64_t entry_size;
	uint64_t minimum;
	size_t i;

	/* Finds the least size of a section header of this class. */
	minimum = ELF32_SECTION_SIZE;
	if (file->is64)
		minimum = ELF64_SECTION_SIZE;
	entry_size = file->header.shentsize;
	count = file->header.shnum;

	/* A file without a section header table has no sections. */
	if (file->header.shoff == 0) {
		/* Refuses a count that has no table to be counted in. */
		if (count != 0)
			return EINVAL;

		/* Succeeded: the file has no section header table. */
		return 0;
	}

	/* Refuses section headers too small to hold the fields. */
	if (entry_size < minimum)
		return EINVAL;

	/* Refuses a table whose first header is outside the data. */
	if (!range_ok(file->header.shoff, entry_size, file->size))
		return EINVAL;

	/* Takes the count from section 0 when the header's count is 0. */
	if (count == 0) {
		entry = file->data + file->header.shoff;
		read_section(file, entry, &first);
		count = first.size;
	}

	/* Refuses a table of more headers than the data could hold. */
	if (count > file->size / entry_size)
		return EINVAL;

	/* Refuses a table that does not lie inside the data. */
	if (!range_ok(file->header.shoff, count * entry_size, file->size))
		return EINVAL;

	/* Succeeds without a table when there are no sections. */
	if (count == 0)
		return 0;

	/* Allocates the section table. */
	if (count > (uint64_t)(SIZE_MAX / sizeof(*file->sections)))
		return ENOMEM;
	file->sections = calloc((size_t)count, sizeof(*file->sections));
	if (file->sections == NULL)
		return ENOMEM;
	file->section_count = (size_t)count;

	/* Decodes every section header and checks the range of its data. */
	for (i = 0;
	     i < file->section_count;
	     i++) {
		entry = file->data + file->header.shoff + (uint64_t)i * entry_size;
		read_section(file, entry, &file->sections[i]);

		/* A section with no data in the file has no range to check. */
		if (file->sections[i].type == ELF_FILE_SHT_NULL)
			continue;
		if (file->sections[i].type == ELF_FILE_SHT_NOBITS)
			continue;

		/* Refuses a section whose data lies outside the file. */
		if (!range_ok(file->sections[i].offset,
			      file->sections[i].size,
			      file->size))
			return EINVAL;
	}

	/* Succeeded: every section is decoded and lies inside the data. */
	return 0;
}

/*
 * Decodes one section header at the positions of the class of the file.
 */
static void
read_section(
	const struct elf_file *file,
	const unsigned char *entry,
	struct elf_file_section *section)
{
	/* Decodes the fields of the section header. */
	section->name = get32(entry, file->big_endian);
	section->type = get32(entry + 4, file->big_endian);
	if (file->is64) {
		section->flags = get64(entry + 8, file->big_endian);
		section->addr = get64(entry + 16, file->big_endian);
		section->offset = get64(entry + 24, file->big_endian);
		section->size = get64(entry + 32, file->big_endian);
		section->link = get32(entry + 40, file->big_endian);
		section->info = get32(entry + 44, file->big_endian);
		section->addralign = get64(entry + 48, file->big_endian);
		section->entsize = get64(entry + 56, file->big_endian);
	} else {
		section->flags = get32(entry + 8, file->big_endian);
		section->addr = get32(entry + 12, file->big_endian);
		section->offset = get32(entry + 16, file->big_endian);
		section->size = get32(entry + 20, file->big_endian);
		section->link = get32(entry + 24, file->big_endian);
		section->info = get32(entry + 28, file->big_endian);
		section->addralign = get32(entry + 32, file->big_endian);
		section->entsize = get32(entry + 36, file->big_endian);
	}
}

/*
 * Decodes the program header table and checks every segment's data range.
 */
static int
read_segments(
	struct elf_file *file)
{
	const unsigned char *entry;
	uint64_t count;
	uint64_t entry_size;
	uint64_t minimum;
	size_t i;

	/* Finds the least size of a program header of this class. */
	minimum = ELF32_SEGMENT_SIZE;
	if (file->is64)
		minimum = ELF64_SEGMENT_SIZE;
	entry_size = file->header.phentsize;
	count = file->header.phnum;

	/* Takes the count from section 0 when the header's count is PN_XNUM. */
	if (count == ELF_FILE_PN_XNUM) {
		/* Refuses a count that is kept in a section 0 that does not exist. */
		if (file->section_count == 0)
			return EINVAL;
		count = file->sections[0].info;
	}

	/* Succeeds without a table when there are no segments. */
	if (count == 0)
		return 0;

	/* Refuses program headers too small to hold the fields. */
	if (entry_size < minimum)
		return EINVAL;

	/* Refuses a count of headers that have no table. */
	if (file->header.phoff == 0)
		return EINVAL;

	/* Refuses a table of more headers than the data could hold. */
	if (count > file->size / entry_size)
		return EINVAL;

	/* Refuses a table that does not lie inside the data. */
	if (!range_ok(file->header.phoff, count * entry_size, file->size))
		return EINVAL;

	/* Allocates the segment table. */
	if (count > (uint64_t)(SIZE_MAX / sizeof(*file->segments)))
		return ENOMEM;
	file->segments = calloc((size_t)count, sizeof(*file->segments));
	if (file->segments == NULL)
		return ENOMEM;
	file->segment_count = (size_t)count;

	/* Decodes every program header and checks the range of its data. */
	for (i = 0;
	     i < file->segment_count;
	     i++) {
		entry = file->data + file->header.phoff + (uint64_t)i * entry_size;
		read_segment(file, entry, &file->segments[i]);

		/* A segment of no type is unused and has no range to check. */
		if (file->segments[i].type == ELF_FILE_PT_NULL)
			continue;

		/* Refuses a segment whose data lies outside the file. */
		if (!range_ok(file->segments[i].offset,
			      file->segments[i].filesz,
			      file->size))
			return EINVAL;
	}

	/* Succeeded: every segment is decoded and lies inside the data. */
	return 0;
}

/*
 * Records, for each section, the SHT_SYMTAB_SHNDX section that links to it.
 *
 * The first such section of a table is the one used.  A section that has
 * none gets SHNDX_NONE.
 */
static int
read_shndx_sections(
	struct elf_file *file)
{
	size_t link;
	size_t i;

	/* Succeeds without a table when there are no sections. */
	if (file->section_count == 0)
		return 0;

	/* Allocates one entry for every section. */
	if (file->section_count > SIZE_MAX / sizeof(*file->shndx_sections))
		return ENOMEM;
	file->shndx_sections = malloc(file->section_count * sizeof(*file->shndx_sections));
	if (file->shndx_sections == NULL)
		return ENOMEM;

	/* Starts with no extended index section for any table. */
	for (i = 0;
	     i < file->section_count;
	     i++)
		file->shndx_sections[i] = SHNDX_NONE;

	/* Gives each table the first extended index section that links to it. */
	for (i = 0;
	     i < file->section_count;
	     i++) {
		if (file->sections[i].type != ELF_FILE_SHT_SYMTAB_SHNDX)
			continue;

		/* Ignores a link that is not a section. */
		if (file->sections[i].link >= file->section_count)
			continue;
		link = file->sections[i].link;

		/* Keeps the first section found for the table. */
		if (file->shndx_sections[link] != SHNDX_NONE)
			continue;
		file->shndx_sections[link] = i;
	}

	/* Succeeded: every table knows its extended index section. */
	return 0;
}

/*
 * Decodes one program header at the positions of the class of the file.
 */
static void
read_segment(
	const struct elf_file *file,
	const unsigned char *entry,
	struct elf_file_segment *segment)
{
	/* Decodes the fields of the program header. */
	segment->type = get32(entry, file->big_endian);
	if (file->is64) {
		segment->flags = get32(entry + 4, file->big_endian);
		segment->offset = get64(entry + 8, file->big_endian);
		segment->vaddr = get64(entry + 16, file->big_endian);
		segment->paddr = get64(entry + 24, file->big_endian);
		segment->filesz = get64(entry + 32, file->big_endian);
		segment->memsz = get64(entry + 40, file->big_endian);
		segment->align = get64(entry + 48, file->big_endian);
	} else {
		segment->offset = get32(entry + 4, file->big_endian);
		segment->vaddr = get32(entry + 8, file->big_endian);
		segment->paddr = get32(entry + 12, file->big_endian);
		segment->filesz = get32(entry + 16, file->big_endian);
		segment->memsz = get32(entry + 20, file->big_endian);
		segment->flags = get32(entry + 24, file->big_endian);
		segment->align = get32(entry + 28, file->big_endian);
	}
}

/*
 * Finds the index of the section name string table.
 *
 * It is e_shstrndx, or the sh_link of section 0 when e_shstrndx is
 * SHN_XINDEX.  An index that is not a section is refused.
 */
static int
section_names_index(
	const struct elf_file *file,
	size_t *index)
{
	uint64_t found;

	/* Takes the index from section 0 when the header holds the escape. */
	found = file->header.shstrndx;
	if (found == ELF_FILE_SHN_XINDEX) {
		/* Refuses an escape that has no section 0 to be resolved by. */
		if (file->section_count == 0)
			return EINVAL;
		found = file->sections[0].link;
	}

	/* Refuses an index that is not one of the sections. */
	if (found >= file->section_count)
		return EINVAL;

	/* Succeeded: the index of the section name string table. */
	*index = (size_t)found;
	return 0;
}

/*
 * Finds the bytes of one entry of a section, or NULL.
 *
 * The entry size of the section must be at least the minimum, so every
 * field of the entry lies inside the section and so inside the data.
 */
static const unsigned char *
entry_pointer(
	const struct elf_file *file,
	size_t section,
	size_t index,
	uint64_t minimum)
{
	const struct elf_file_section *table;
	uint64_t count;
	uint64_t position;

	/* Refuses a section index outside the section table. */
	if (section >= file->section_count)
		return NULL;

	/* Refuses entries too small to hold the fields. */
	table = &file->sections[section];
	if (table->entsize < minimum)
		return NULL;

	/* Refuses an index past the last whole entry. */
	count = table->size / table->entsize;
	if ((uint64_t)index >= count)
		return NULL;

	/* Succeeded: the start of the entry. */
	position = table->offset + (uint64_t)index * table->entsize;
	return file->data + position;
}

/*
 * Finds the bytes of the dynamic array.
 *
 * It is the PT_DYNAMIC segment, or the SHT_DYNAMIC section when there is no
 * such segment.  Returns 1 and fills base and length, or 0 when there is
 * none.
 */
static int
dynamic_region(
	const struct elf_file *file,
	const unsigned char **base,
	uint64_t *length)
{
	size_t i;

	/* Looks for a dynamic segment first. */
	for (i = 0;
	     i < file->segment_count;
	     i++) {
		if (file->segments[i].type != ELF_FILE_PT_DYNAMIC)
			continue;
		*base = file->data + file->segments[i].offset;
		*length = file->segments[i].filesz;

		/* Succeeded: the dynamic segment is the array. */
		return 1;
	}

	/* Looks for a dynamic section when there is no segment. */
	for (i = 0;
	     i < file->section_count;
	     i++) {
		if (file->sections[i].type != ELF_FILE_SHT_DYNAMIC)
			continue;
		*base = file->data + file->sections[i].offset;
		*length = file->sections[i].size;

		/* Succeeded: the dynamic section is the array. */
		return 1;
	}

	/* The file has no dynamic array. */
	return 0;
}

/*
 * Counts the entries of a dynamic array up to and including the first
 * DT_NULL.
 *
 * An array with no DT_NULL has as many entries as fit in its length.
 */
static size_t
dynamic_entries(
	const struct elf_file *file,
	const unsigned char *base,
	uint64_t length)
{
	uint64_t entry_size;
	uint64_t whole;
	uint64_t tag;
	uint64_t i;

	/* Finds how many whole entries the array holds. */
	entry_size = ELF32_DYNAMIC_SIZE;
	if (file->is64)
		entry_size = ELF64_DYNAMIC_SIZE;
	whole = length / entry_size;

	/* Stops after the first entry whose tag is DT_NULL. */
	for (i = 0;
	     i < whole;
	     i++) {
		if (file->is64)
			tag = get64(base + i * entry_size, file->big_endian);
		else
			tag = get32(base + i * entry_size, file->big_endian);
		if (tag == ELF_FILE_DT_NULL) {
			i++;
			break;
		}
	}

	/* Succeeded: the number of entries up to the terminator. */
	return (size_t)i;
}
