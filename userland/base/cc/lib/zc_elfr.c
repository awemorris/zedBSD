/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ELF reader for relocatable and shared objects, 32 or 64 bits wide,
 * little or big endian.
 *
 * The bytes are untrusted: every offset and size is checked against the
 * file size before it is used, with overflow-safe arithmetic, and every
 * name must end inside its string table.  A relocatable keeps the file's
 * section and symbol numbering; a shared object contributes only its
 * dynamic symbols and its DT_SONAME.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"

static int check_range(size_t size, uint64_t offset, uint64_t length);
static const char *string_at(const unsigned char *bytes, uint64_t table_offset, uint64_t table_size, uint32_t offset);
static int read_section_headers(const unsigned char *bytes, size_t size, const struct zc_elf_form *form, const struct zc_elf_ehdr *ehdr, struct zc_elf_shdr **headers, const char *name, struct zc_diag *diag);
static int read_relocatable(const unsigned char *bytes, size_t size, const struct zc_elf_form *form, const struct zc_elf_ehdr *ehdr, const struct zc_elf_shdr *headers, const char *name, struct zc_obj *obj, struct zc_diag *diag);
static int read_symbols(const unsigned char *bytes, const struct zc_elf_form *form, const struct zc_elf_shdr *headers, uint16_t shnum, uint32_t symtab, const char *name, struct zc_obj *obj, struct zc_diag *diag);
static int read_relocations(const unsigned char *bytes, const struct zc_elf_form *form, const struct zc_elf_shdr *headers, uint16_t shnum, uint32_t rel, const char *name, struct zc_obj *obj, struct zc_diag *diag);
static int read_addend(const struct zc_obj *obj, const struct zc_obj_section *target, const struct zc_obj_reloc *reloc, const char *name, uint32_t rel, struct zc_diag *diag, int64_t *addend);
static int read_group(const unsigned char *bytes, const struct zc_elf_form *form, const struct zc_elf_shdr *headers, uint16_t shnum, uint32_t group, const char *name, struct zc_obj *obj, struct zc_diag *diag);
static int read_shared(const unsigned char *bytes, size_t size, const struct zc_elf_form *form, const struct zc_elf_shdr *headers, uint16_t shnum, const char *name, struct zc_obj *obj, struct zc_diag *diag);
static void add_file_symbol(struct zc_obj *obj, const char *name, const struct zc_elf_sym *sym, uint32_t section);

/*
 * Reads an ELF relocatable or shared object into obj.
 *
 * The class and byte order are read from the file and must be those of the
 * CPU it names.  A target whose objects use REL has REL sections, whose
 * addends are taken from the contents at each relocation's place (a 4-byte
 * field is a signed 32-bit value, a narrower one is signed only for the
 * PC-relative types); the other targets have RELA sections.  The other
 * form is an error.
 */
int
zc_elf_read(
	const unsigned char *bytes,
	size_t size,
	const char *name,
	const struct zc_target *expected,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	struct zc_elf_form form;
	struct zc_elf_ehdr ehdr;
	struct zc_elf_shdr *headers;
	const struct zc_target *target;
	int status;

	/* A file shorter than the identification cannot be an ELF file. */
	if (size < ZC_EI_NIDENT) {
		zc_error(diag, NULL, "%s: file is too short to be an ELF file", name);
		return -1;
	}

	/* Refuses what is not an ELF file: the magic, then the class and the byte order, which say how the rest is laid out. */
	if (bytes[0] != ZC_ELFMAG0 ||
	    bytes[1] != ZC_ELFMAG1 ||
	    bytes[2] != ZC_ELFMAG2 ||
	    bytes[3] != ZC_ELFMAG3) {
		zc_error(diag, NULL, "%s: not an ELF file", name);
		return -1;
	}
	if (bytes[ZC_EI_CLASS] != ZC_ELFCLASS32 && bytes[ZC_EI_CLASS] != ZC_ELFCLASS64) {
		zc_error(diag, NULL, "%s: unsupported ELF class", name);
		return -1;
	}
	if (bytes[ZC_EI_DATA] != ZC_ELFDATA2LSB && bytes[ZC_EI_DATA] != ZC_ELFDATA2MSB) {
		zc_error(diag, NULL, "%s: unsupported ELF byte order", name);
		return -1;
	}
	form.elf_class = bytes[ZC_EI_CLASS];
	form.big_endian = (bytes[ZC_EI_DATA] == ZC_ELFDATA2MSB);

	/* The file must hold a file header of that form. */
	if (size < zc_elf_ehdr_size(&form)) {
		zc_error(diag, NULL, "%s: file is too short to be an ELF file", name);
		return -1;
	}

	/* Decodes the file header; every field is checked before it is used. */
	zc_elf_get_ehdr_form(&form, bytes, &ehdr);
	if (ehdr.ident[ZC_EI_VERSION] != ZC_EV_CURRENT || ehdr.version != ZC_EV_CURRENT) {
		zc_error(diag, NULL, "%s: unsupported ELF version", name);
		return -1;
	}

	/* Only relocatable and shared objects can be linked; an executable cannot. */
	if (ehdr.type == ZC_ET_EXEC) {
		zc_error(diag, NULL, "%s: an executable file is not input to a link", name);
		return -1;
	}
	if (ehdr.type != ZC_ET_REL && ehdr.type != ZC_ET_DYN) {
		zc_error(diag, NULL, "%s: unsupported ELF file type", name);
		return -1;
	}

	/* Finds the target the file is for, and refuses a file for another CPU than the one asked for. */
	target = zc_target_for_machine(ehdr.machine);
	if (target == NULL) {
		zc_error(diag, NULL, "%s: unsupported machine %lu", name, (unsigned long)ehdr.machine);
		return -1;
	}
	if (expected != NULL && expected->elf_machine != ehdr.machine) {
		zc_error(diag, NULL, "%s: the object is for a different CPU than the target", name);
		return -1;
	}

	/* The file's class and byte order must be the ones that CPU's files have. */
	if (target->elf_class != form.elf_class || target->big_endian != form.big_endian) {
		zc_error(diag, NULL, "%s: the ELF form does not match the CPU", name);
		return -1;
	}

	/* Records what the header says about the object. */
	obj->target = target;
	obj->elf_type = ehdr.type;
	obj->elf_flags = ehdr.flags;

	/* Reads and checks the section headers. */
	headers = NULL;
	status = read_section_headers(bytes, size, &form, &ehdr, &headers, name, diag);
	if (status != 0)
		return -1;

	/* Reads the sections, symbols and relocations of a relocatable, or the dynamic symbols of a shared object. */
	if (ehdr.type == ZC_ET_REL)
		status = read_relocatable(bytes, size, &form, &ehdr, headers, name, obj, diag);
	else
		status = read_shared(bytes, size, &form, headers, ehdr.shnum, name, obj, diag);
	free(headers);
	if (status != 0)
		return -1;

	/* Succeeded: obj holds the file's contents. */
	return 0;
}

/*
 * Decompresses every SHF_COMPRESSED section of obj that uses ELFCOMPRESS_ZLIB
 * in place, clearing SHF_COMPRESSED and reading implicit REL addends when the
 * target uses REL.  Other compression types are left untouched.
 */
int
zc_elf_expand(
	struct zc_obj *obj,
	const char *name,
	struct zc_diag *diag)
{
	struct zc_obj_section *section;
	struct zc_obj_reloc *reloc;
	struct zc_elf_form form;
	struct zc_buf expanded;
	uint32_t index;
	size_t rel_index;
	size_t chdr_size;
	uint32_t ch_type;
	uint64_t ch_size;
	uint64_t ch_align;
	int is_64;
	int big_endian;
	int power_of_two;
	int status;

	/* Walks every real section looking for SHF_COMPRESSED with ZLIB. */
	zc_elf_form_of(obj->target, &form);
	is_64 = form.elf_class == ZC_ELFCLASS64;
	big_endian = obj->target->big_endian;
	chdr_size = is_64 ? ZC_ELF64_CHDR_SIZE : ZC_ELF32_CHDR_SIZE;
	for (index = 1; index < obj->sections.count; index++) {
		section = zc_obj_section_at(obj, index);
		if ((section->flags & ZC_SHF_COMPRESSED) == 0)
			continue;

		/* Reads the ELF compression header (Elf32_Chdr or Elf64_Chdr). */
		if (section->data.length < chdr_size) {
			zc_error(diag, NULL, "%s(%s): compressed section header is cut short", name, section->name);
			return -1;
		}
		ch_type = (uint32_t)zc_get_endian(section->data.data, 4, big_endian);
		if (is_64 != 0) {
			ch_size = zc_get_endian(section->data.data + 8U, 8, big_endian);
			ch_align = zc_get_endian(section->data.data + 16U, 8, big_endian);
		} else {
			ch_size = zc_get_endian(section->data.data + 4U, 4, big_endian);
			ch_align = zc_get_endian(section->data.data + 8U, 4, big_endian);
		}

		/* Leaves non-zlib compression (such as zstd) untouched for later refusal. */
		if (ch_type != ZC_ELFCOMPRESS_ZLIB)
			continue;

		/* The alignment the section takes once expanded is 0 (none) or a power of two, as sh_addralign is. */
		power_of_two = zc_is_power_of_two(ch_align);
		if (ch_align != 0 && power_of_two == 0) {
			zc_error(diag, NULL, "%s(%s): compressed section has an alignment that is not a power of two", name, section->name);
			return -1;
		}

		/* Refuses absurdly large uncompressed sizes before allocating. */
		if (ch_size > ZC_INFLATE_MAX_SIZE) {
			zc_error(diag, NULL, "%s(%s): compressed section uncompressed size is too large", name, section->name);
			return -1;
		}

		/* Inflates the zlib payload after the compression header. */
		zc_buf_init(&expanded);
		status = zc_inflate_zlib(section->data.data + chdr_size, section->data.length - chdr_size, (size_t)ch_size, &expanded);
		if (status != 0) {
			zc_buf_free(&expanded);
			zc_error(diag, NULL, "%s(%s): compressed section data is invalid", name, section->name);
			return -1;
		}

		/* Replaces the section's compressed bytes with the expanded bytes and updates its header fields. */
		zc_buf_free(&section->data);
		section->data = expanded;
		section->size = ch_size;
		section->align = ch_align != 0 ? ch_align : 1U;
		section->flags &= ~(uint64_t)ZC_SHF_COMPRESSED;

		/* On REL targets, implicit addends were skipped while compressed; reads them now. */
		if (obj->target->elf_machine == ZC_EM_386) {
			for (rel_index = 0; rel_index < section->relocs.count; rel_index++) {
				reloc = zc_vec_at(&section->relocs, rel_index);
				status = read_addend(obj, section, reloc, name, index, diag, &reloc->addend);
				if (status != 0)
					return -1;
			}
		}
	}

	/* Succeeded: all zlib-compressed sections are expanded. */
	return 0;
}

/* Tells whether offset + length <= size without overflow. */
static int
check_range(
	size_t size,
	uint64_t offset,
	uint64_t length)
{
	/* The offset must be inside the file, and the length must fit in what is left after it. */
	if (offset > size)
		return 0;
	if (length > size - offset)
		return 0;

	/* Succeeded: the range lies inside the file. */
	return 1;
}

/* Returns the NUL-terminated name inside the table, or NULL. */
static const char *
string_at(
	const unsigned char *bytes,
	uint64_t table_offset,
	uint64_t table_size,
	uint32_t offset)
{
	const unsigned char *start;
	const void *terminator;

	/* The name must start inside the table. */
	if (offset >= table_size)
		return NULL;

	/* The name must end with a NUL before the table does. */
	start = bytes + table_offset + offset;
	terminator = memchr(start, 0, (size_t)(table_size - offset));
	if (terminator == NULL)
		return NULL;

	/* Succeeded: the name. */
	return (const char *)start;
}

/* Reads and checks the section headers: 0 or -1. */
static int
read_section_headers(
	const unsigned char *bytes,
	size_t size,
	const struct zc_elf_form *form,
	const struct zc_elf_ehdr *ehdr,
	struct zc_elf_shdr **headers,
	const char *name,
	struct zc_diag *diag)
{
	struct zc_elf_shdr *table;
	const struct zc_elf_shdr *names_header;
	const struct zc_elf_shdr *header;
	const char *section_name;
	uint64_t table_size;
	uint32_t index;
	int in_range;
	int power_of_two;

	/* The header table entries must be the size this reader decodes. */
	if (ehdr->shentsize != zc_elf_shdr_size(form)) {
		zc_error(diag, NULL, "%s: section header size is not %lu", name, (unsigned long)zc_elf_shdr_size(form));
		return -1;
	}

	/* A count of 0 means either extended numbering (not supported) or no sections at all. */
	if (ehdr->shnum == 0) {
		if (ehdr->shoff != 0)
			zc_error(diag, NULL, "%s: too many sections", name);
		else
			zc_error(diag, NULL, "%s: file has no sections", name);
		return -1;
	}

	/* The whole header table must lie inside the file. */
	table_size = (uint64_t)ehdr->shnum * zc_elf_shdr_size(form);
	in_range = check_range(size, ehdr->shoff, table_size);
	if (in_range == 0) {
		zc_error(diag, NULL, "%s: section header table is outside the file", name);
		return -1;
	}

	/* The section that holds the names must exist. */
	if (ehdr->shstrndx == ZC_SHN_XINDEX || ehdr->shstrndx >= ehdr->shnum) {
		zc_error(diag, NULL, "%s: section name table index is out of range", name);
		return -1;
	}

	/* Decodes every section header. */
	table = zc_xcalloc(ehdr->shnum, sizeof(struct zc_elf_shdr));
	for (index = 0; index < ehdr->shnum; index++)
		zc_elf_get_shdr_form(form, bytes + ehdr->shoff + (uint64_t)index * zc_elf_shdr_size(form), &table[index]);

	/* The name table must be a string table that lies inside the file. */
	names_header = &table[ehdr->shstrndx];
	in_range = check_range(size, names_header->offset, names_header->size);
	if (names_header->type != ZC_SHT_STRTAB || in_range == 0) {
		zc_error(diag, NULL, "%s: section name table is not a string table inside the file", name);
		free(table);
		return -1;
	}

	/* Checks each section's name, its contents and its alignment. */
	for (index = 0; index < ehdr->shnum; index++) {
		header = &table[index];

		/* The null section at index 0 has no defined fields, so nothing in it is read. */
		if (index == 0 && header->type == ZC_SHT_NULL)
			continue;

		/* The name must end inside the name table. */
		section_name = string_at(bytes, names_header->offset, names_header->size, header->name);
		if (section_name == NULL) {
			zc_error(diag, NULL, "%s: name of section %lu is outside the name table", name, (unsigned long)index);
			free(table);
			return -1;
		}

		/* Contents lie in the file unless the section occupies no space in it. */
		if (header->type != ZC_SHT_NOBITS) {
			in_range = check_range(size, header->offset, header->size);
			if (in_range == 0) {
				zc_error(diag, NULL, "%s: contents of section %lu are outside the file", name, (unsigned long)index);
				free(table);
				return -1;
			}
		}

		/* An alignment is 0 (none) or a power of two. */
		power_of_two = zc_is_power_of_two(header->addralign);
		if (header->addralign != 0 && power_of_two == 0) {
			zc_error(diag, NULL, "%s: section %lu has an alignment that is not a power of two", name, (unsigned long)index);
			free(table);
			return -1;
		}
	}

	/* Succeeded: the checked headers go to the caller. */
	*headers = table;
	return 0;
}

/* Reads the sections of an ET_REL: 0 or -1. */
static int
read_relocatable(
	const unsigned char *bytes,
	size_t size,
	const struct zc_elf_form *form,
	const struct zc_elf_ehdr *ehdr,
	const struct zc_elf_shdr *headers,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	const struct zc_elf_shdr *names_header;
	const struct zc_elf_shdr *header;
	struct zc_obj_section *section;
	const char *section_name;
	uint32_t symtab_count;
	uint32_t symtab;
	uint32_t index;
	uint32_t added;
	int status;

	ZC_UNUSED_PARAMETER(size);

	/* Copies the sections in the file's numbering, so every index in the file means the same here. */
	names_header = &headers[ehdr->shstrndx];
	symtab_count = 0;
	symtab = 0;
	for (index = 1; index < ehdr->shnum; index++) {
		header = &headers[index];

		/* A file has the relocation form its CPU uses, not the other: REL keeps addends in the contents, RELA in the entries. */
		if (header->type == ZC_SHT_REL && obj->target->rel_objects == 0) {
			zc_error(diag, NULL, "%s: REL relocations are not supported for this CPU", name);
			return -1;
		}
		if (header->type == ZC_SHT_RELA && obj->target->rel_objects != 0) {
			zc_error(diag, NULL, "%s: RELA relocations are not supported for this CPU", name);
			return -1;
		}

		/* The extended symbol indexes are not made. */
		if (header->type == ZC_SHT_SYMTAB_SHNDX) {
			zc_error(diag, NULL, "%s: extended symbol section indexes are not supported", name);
			return -1;
		}

		/* Creates the section with the header's values. */
		section_name = string_at(bytes, names_header->offset, names_header->size, header->name);
		if (section_name == NULL)
			zc_internal_error(__FILE__, __LINE__, "section name was checked");
		added = zc_obj_add_section(obj, section_name, header->type, header->flags, header->addralign, header->entsize);
		if (added != index)
			zc_internal_error(__FILE__, __LINE__, "section numbering moved");
		section = zc_obj_section_at(obj, added);
		section->link = header->link;
		section->info = header->info;

		/* Tables the reader decodes itself and sections without contents keep only their size. */
		if (header->type == ZC_SHT_SYMTAB ||
		    header->type == ZC_SHT_STRTAB ||
		    header->type == ZC_SHT_RELA ||
		    header->type == ZC_SHT_REL ||
		    header->type == ZC_SHT_NOBITS) {
			section->size = header->size;
		} else {
			/* Anything else keeps a copy of its contents, so the bytes can be freed at once. */
			zc_buf_append(&section->data, bytes + header->offset, (size_t)header->size);
			section->size = section->data.length;
		}

		/* Remembers the symbol table; one object has at most one. */
		if (header->type == ZC_SHT_SYMTAB) {
			symtab_count++;
			symtab = index;
		}
	}
	if (symtab_count > 1) {
		zc_error(diag, NULL, "%s: more than one symbol table", name);
		return -1;
	}

	/* Reads the symbols first: relocations and groups name them by number. */
	if (symtab_count == 1) {
		status = read_symbols(bytes, form, headers, ehdr->shnum, symtab, name, obj, diag);
		if (status != 0)
			return -1;
	}

	/* Reads the relocation sections and the groups. */
	for (index = 1; index < ehdr->shnum; index++) {
		header = &headers[index];
		if (header->type == ZC_SHT_RELA || header->type == ZC_SHT_REL) {
			status = read_relocations(bytes, form, headers, ehdr->shnum, index, name, obj, diag);
			if (status != 0)
				return -1;
		} else if (header->type == ZC_SHT_GROUP) {
			status = read_group(bytes, form, headers, ehdr->shnum, index, name, obj, diag);
			if (status != 0)
				return -1;
		}
	}

	/* Succeeded: the object holds the file's sections, symbols and relocations. */
	return 0;
}

/* Reads the symbol table: 0 or -1. */
static int
read_symbols(
	const unsigned char *bytes,
	const struct zc_elf_form *form,
	const struct zc_elf_shdr *headers,
	uint16_t shnum,
	uint32_t symtab,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	const struct zc_elf_shdr *header;
	const struct zc_elf_shdr *strtab;
	struct zc_elf_sym sym;
	const char *symbol_name;
	uint64_t count;
	uint64_t index;
	uint32_t section;
	int power_of_two;

	/* The table must hold whole entries and name a string table for its names. */
	header = &headers[symtab];
	if (header->entsize != zc_elf_sym_size(form) || header->size % zc_elf_sym_size(form) != 0) {
		zc_error(diag, NULL, "%s: symbol table entries are malformed", name);
		return -1;
	}
	if (header->link >= shnum || headers[header->link].type != ZC_SHT_STRTAB) {
		zc_error(diag, NULL, "%s: symbol table has no string table", name);
		return -1;
	}
	strtab = &headers[header->link];

	/* Entry 0 is the null symbol, which obj already has; the rest are added in the file's numbering. */
	count = header->size / zc_elf_sym_size(form);
	for (index = 1; index < count; index++) {
		zc_elf_get_sym_form(form, bytes + header->offset + index * zc_elf_sym_size(form), &sym);

		/* The name must end inside the string table. */
		symbol_name = string_at(bytes, strtab->offset, strtab->size, sym.name);
		if (symbol_name == NULL) {
			zc_error(diag, NULL, "%s: name of symbol %lu is outside the string table", name, (unsigned long)index);
			return -1;
		}

		/* The section index is a section of the file, or one of the three special values in use. */
		if (sym.shndx == ZC_SHN_XINDEX) {
			zc_error(diag, NULL, "%s: symbol %lu uses an extended section index", name, (unsigned long)index);
			return -1;
		}
		if (sym.shndx >= ZC_SHN_LORESERVE && sym.shndx != ZC_SHN_ABS && sym.shndx != ZC_SHN_COMMON) {
			zc_error(diag, NULL, "%s: symbol %lu has a reserved section index", name, (unsigned long)index);
			return -1;
		}
		if (sym.shndx < ZC_SHN_LORESERVE && sym.shndx >= shnum) {
			zc_error(diag, NULL, "%s: symbol %lu is in a section that does not exist", name, (unsigned long)index);
			return -1;
		}

		/* A common symbol's value is its alignment, which must be a power of two. */
		if (sym.shndx == ZC_SHN_COMMON) {
			power_of_two = zc_is_power_of_two(sym.value);
			if (power_of_two == 0) {
				zc_error(diag, NULL, "%s: common symbol %lu has an alignment that is not a power of two", name, (unsigned long)index);
				return -1;
			}
		}

		/* Adds the symbol; the special indexes keep the numbers the object model uses for them. */
		section = sym.shndx;
		add_file_symbol(obj, symbol_name, &sym, section);
	}

	/* Succeeded: obj has every symbol of the file. */
	return 0;
}

/* Reads one REL or RELA section: 0 or -1. */
static int
read_relocations(
	const unsigned char *bytes,
	const struct zc_elf_form *form,
	const struct zc_elf_shdr *headers,
	uint16_t shnum,
	uint32_t rel,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	const struct zc_elf_shdr *header;
	struct zc_obj_section *target;
	struct zc_obj_reloc reloc;
	uint64_t count;
	uint64_t index;
	unsigned entry_size;
	int with_addend;
	int status;

	/* The section must hold whole entries. */
	header = &headers[rel];
	with_addend = (header->type == ZC_SHT_RELA);
	entry_size = zc_elf_rel_size(form, with_addend);
	if (header->entsize != entry_size || header->size % entry_size != 0) {
		zc_error(diag, NULL, "%s: relocation section %lu entries are malformed", name, (unsigned long)rel);
		return -1;
	}

	/* Its symbols come from the file's symbol table. */
	if (header->link >= shnum || headers[header->link].type != ZC_SHT_SYMTAB) {
		zc_error(diag, NULL, "%s: relocation section %lu does not name the symbol table", name, (unsigned long)rel);
		return -1;
	}

	/* It applies to a section of the file that has contents to patch. */
	if (header->info == 0 || header->info >= shnum) {
		zc_error(diag, NULL, "%s: relocation section %lu applies to a section that does not exist", name, (unsigned long)rel);
		return -1;
	}
	if (headers[header->info].type == ZC_SHT_NOBITS ||
	    headers[header->info].type == ZC_SHT_RELA ||
	    headers[header->info].type == ZC_SHT_REL) {
		zc_error(diag, NULL, "%s: relocation section %lu applies to a section without contents", name, (unsigned long)rel);
		return -1;
	}

	/* Adds each relocation to its section, after checking its symbol number. */
	target = zc_obj_section_at(obj, header->info);
	count = header->size / entry_size;
	for (index = 0; index < count; index++) {
		zc_elf_get_rel_form(form, bytes + header->offset + index * entry_size, with_addend, &reloc);
		if (reloc.symbol >= obj->symbols.count) {
			zc_error(diag, NULL, "%s: relocation %lu of section %lu names a symbol that does not exist", name, (unsigned long)index, (unsigned long)rel);
			return -1;
		}

		/* A REL entry has no addend of its own: it is read from the contents at the place the relocation patches, unless they are compressed. */
		if (with_addend == 0 && (target->flags & ZC_SHF_COMPRESSED) == 0) {
			status = read_addend(obj, target, &reloc, name, rel, diag, &reloc.addend);
			if (status != 0)
				return -1;
		}
		zc_obj_add_reloc(obj, header->info, reloc.offset, reloc.type, reloc.symbol, reloc.addend);
	}

	/* Succeeded: the section's relocations are in the object. */
	return 0;
}

/* Reads the implicit addend of a REL relocation from the target section's contents: 0 or -1. */
static int
read_addend(
	const struct zc_obj *obj,
	const struct zc_obj_section *target,
	const struct zc_obj_reloc *reloc,
	const char *name,
	uint32_t rel,
	struct zc_diag *diag,
	int64_t *addend)
{
	uint64_t value;
	uint64_t sign_bit;
	unsigned width;

	/* The relocation that patches nothing has no addend; a type that patches no field of the contents is otherwise refused. */
	width = zc_elf_rel_field_size(obj->target->elf_machine, reloc->type);
	if (width == 0) {
		if (reloc->type != 0) {
			zc_error(diag, NULL, "%s: REL relocation section %lu has a relocation type with no field to read its addend from", name, (unsigned long)rel);
			return -1;
		}
		*addend = 0;
		return 0;
	}

	/* The field must lie inside the section's contents. */
	if (reloc->offset > target->data.length || width > target->data.length - reloc->offset) {
		zc_error(diag, NULL, "%s: REL relocation section %lu patches a place outside its section", name, (unsigned long)rel);
		return -1;
	}
	value = zc_get_endian(target->data.data + reloc->offset, width, obj->target->big_endian);

	/* A 4-byte field is read as a signed 32-bit value; a narrower one is signed only for the PC-relative types. */
	if (width < 8 && (width == 4 || zc_elf_rel_field_signed(obj->target->elf_machine, reloc->type) != 0)) {
		sign_bit = (uint64_t)1 << (width * 8 - 1);
		if ((value & sign_bit) != 0)
			value |= ~((sign_bit << 1) - 1);
	}
	*addend = (int64_t)value;

	/* Succeeded: the addend. */
	return 0;
}

/* Reads one COMDAT group: 0 or -1. */
static int
read_group(
	const unsigned char *bytes,
	const struct zc_elf_form *form,
	const struct zc_elf_shdr *headers,
	uint16_t shnum,
	uint32_t group,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	const struct zc_elf_shdr *header;
	struct zc_obj_section *member;
	uint64_t count;
	uint64_t index;
	uint32_t flags;
	uint32_t member_index;

	/* The section must hold whole 4-byte words, with at least the flags word. */
	header = &headers[group];
	if (header->entsize != 4 || header->size < 4 || header->size % 4 != 0) {
		zc_error(diag, NULL, "%s: group section %lu is malformed", name, (unsigned long)group);
		return -1;
	}

	/* Its signature symbol comes from the file's symbol table. */
	if (header->link >= shnum || headers[header->link].type != ZC_SHT_SYMTAB) {
		zc_error(diag, NULL, "%s: group section %lu does not name the symbol table", name, (unsigned long)group);
		return -1;
	}
	if (header->info >= obj->symbols.count) {
		zc_error(diag, NULL, "%s: group section %lu names a signature symbol that does not exist", name, (unsigned long)group);
		return -1;
	}

	/* The only flag in use is COMDAT. */
	flags = (uint32_t)zc_get_endian(bytes + header->offset, 4, form->big_endian);
	if ((flags & ~ZC_GRP_COMDAT) != 0) {
		zc_error(diag, NULL, "%s: group section %lu has unsupported flags", name, (unsigned long)group);
		return -1;
	}

	/* Marks each member section as belonging to the group. */
	count = header->size / 4;
	for (index = 1; index < count; index++) {
		member_index = (uint32_t)zc_get_endian(bytes + header->offset + index * 4, 4, form->big_endian);
		if (member_index == 0 || member_index >= shnum || member_index == group) {
			zc_error(diag, NULL, "%s: group section %lu has a member that is not a section of the file", name, (unsigned long)group);
			return -1;
		}
		member = zc_obj_section_at(obj, member_index);
		member->group = group;
	}

	/* Succeeded: the members point at their group. */
	return 0;
}

/* Reads the dynamic symbols and soname of an ET_DYN: 0 or -1. */
static int
read_shared(
	const unsigned char *bytes,
	size_t size,
	const struct zc_elf_form *form,
	const struct zc_elf_shdr *headers,
	uint16_t shnum,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	const struct zc_elf_shdr *dynsym;
	const struct zc_elf_shdr *dynamic;
	const struct zc_elf_shdr *strtab;
	const unsigned char *versions;
	struct zc_obj_symbol *added;
	struct zc_elf_sym sym;
	const char *symbol_name;
	uint64_t count;
	uint64_t index;
	uint64_t tag;
	uint64_t value;
	uint64_t version;
	uint32_t section;
	uint32_t dynsym_index;
	uint32_t dynamic_index;
	uint32_t number;

	ZC_UNUSED_PARAMETER(size);

	/* Finds the dynamic symbol table and the dynamic section, the first of each. */
	dynsym_index = 0;
	dynamic_index = 0;
	for (number = 1; number < shnum; number++) {
		if (headers[number].type == ZC_SHT_DYNSYM && dynsym_index == 0)
			dynsym_index = number;
		if (headers[number].type == ZC_SHT_DYNAMIC && dynamic_index == 0)
			dynamic_index = number;
	}
	if (dynsym_index == 0) {
		zc_error(diag, NULL, "%s: shared object has no dynamic symbol table", name);
		return -1;
	}

	/* The table must hold whole entries and name a string table for its names. */
	dynsym = &headers[dynsym_index];
	if (dynsym->entsize != zc_elf_sym_size(form) || dynsym->size % zc_elf_sym_size(form) != 0) {
		zc_error(diag, NULL, "%s: dynamic symbol table entries are malformed", name);
		return -1;
	}
	if (dynsym->link >= shnum || headers[dynsym->link].type != ZC_SHT_STRTAB) {
		zc_error(diag, NULL, "%s: dynamic symbol table has no string table", name);
		return -1;
	}
	strtab = &headers[dynsym->link];
	count = dynsym->size / zc_elf_sym_size(form);

	/*
	 * The version numbers, 2 bytes for each dynamic symbol (Linux Standard Base Core Specification 5.0, "Symbol
	 * Versioning"), from a table of this symbol table that holds them all; without one, no name asks for a version.
	 */
	versions = NULL;
	for (number = 1; number < shnum; number++) {
		if (headers[number].type != ZC_SHT_GNU_VERSYM || headers[number].link != dynsym_index)
			continue;
		if (headers[number].size / 2U < count)
			continue;
		versions = bytes + headers[number].offset;
		break;
	}

	/* Adds the dynamic symbols; a defined one is placed in the first section number, since only whether it is defined matters. */
	for (index = 1; index < count; index++) {
		zc_elf_get_sym_form(form, bytes + dynsym->offset + index * zc_elf_sym_size(form), &sym);
		symbol_name = string_at(bytes, strtab->offset, strtab->size, sym.name);
		if (symbol_name == NULL) {
			zc_error(diag, NULL, "%s: name of dynamic symbol %lu is outside the string table", name, (unsigned long)index);
			return -1;
		}
		section = ZC_OBJ_UNDEF;
		if (sym.shndx == ZC_SHN_ABS)
			section = ZC_OBJ_ABS;
		else if (sym.shndx != ZC_SHN_UNDEF)
			section = 1;
		add_file_symbol(obj, symbol_name, &sym, section);

		/* An undefined name asks for a version when its number, the top bit aside, is past local (0) and global (1). */
		if (versions != NULL && section == ZC_OBJ_UNDEF) {
			version = zc_get_endian(versions + index * 2U, 2, form->big_endian);
			if ((version & 0x7fffU) > 1U) {
				added = zc_obj_symbol_at(obj, (uint32_t)index);
				added->versioned = 1;
			}
		}
	}

	/* Without a dynamic section there is no soname. */
	if (dynamic_index == 0)
		return 0;

	/* The dynamic section holds whole entries and names the string table its names are in. */
	dynamic = &headers[dynamic_index];
	if (dynamic->entsize != zc_elf_dyn_size(form) || dynamic->size % zc_elf_dyn_size(form) != 0) {
		zc_error(diag, NULL, "%s: dynamic section entries are malformed", name);
		return -1;
	}
	if (dynamic->link >= shnum || headers[dynamic->link].type != ZC_SHT_STRTAB) {
		zc_error(diag, NULL, "%s: dynamic section has no string table", name);
		return -1;
	}
	strtab = &headers[dynamic->link];

	/* Looks for the shared object's own name, up to the end marker. */
	count = dynamic->size / zc_elf_dyn_size(form);
	for (index = 0; index < count; index++) {
		tag = zc_elf_get_dyn_word(form, bytes + dynamic->offset + index * zc_elf_dyn_size(form), 0);
		value = zc_elf_get_dyn_word(form, bytes + dynamic->offset + index * zc_elf_dyn_size(form), 1);
		if (tag == ZC_DT_NULL)
			break;
		if (tag != ZC_DT_SONAME)
			continue;

		/* The value is an offset into the string table. */
		if (value > UINT32_MAX) {
			zc_error(diag, NULL, "%s: shared object name is outside the string table", name);
			return -1;
		}
		symbol_name = string_at(bytes, strtab->offset, strtab->size, (uint32_t)value);
		if (symbol_name == NULL) {
			zc_error(diag, NULL, "%s: shared object name is outside the string table", name);
			return -1;
		}
		obj->soname = zc_arena_strndup(&obj->arena, symbol_name, strlen(symbol_name));
		break;
	}

	/* Succeeded: the object has the dynamic symbols and the soname, when there is one. */
	return 0;
}

/* Adds a symbol read from a file, with the visibility its st_other carries. */
static void
add_file_symbol(
	struct zc_obj *obj,
	const char *name,
	const struct zc_elf_sym *sym,
	uint32_t section)
{
	struct zc_obj_symbol *symbol;
	unsigned binding;
	uint32_t index;

	/*
	 * The info byte holds the binding in its high nibble and the type in its low one.  A unique name is a global one that
	 * the loader may give to a process only once, however its libraries were opened.  It is as strong as a global name,
	 * and the system's loader finds only global and weak definitions, so it is read as a global one.
	 */
	binding = (unsigned)(sym->info >> 4);
	if (binding == ZC_STB_GNU_UNIQUE)
		binding = ZC_STB_GLOBAL;
	index = zc_obj_add_symbol(obj, name, binding, (unsigned)(sym->info & 0xf), section, sym->value, sym->size);

	/* The two low bits of st_other are the visibility; the whole byte is kept for the targets that use the rest. */
	symbol = zc_obj_symbol_at(obj, index);
	symbol->visibility = (unsigned char)(sym->other & 3);
	symbol->other = sym->other;
}
