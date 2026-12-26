/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ELF relocatable writer.
 *
 * The file's class (32 or 64 bits) and byte order come from the object's
 * target.  The header table keeps the object's section numbering, followed
 * by the .rela (or, for a target whose objects keep their addends in the
 * contents, .rel) sections, .note.GNU-stack when absent, .symtab, .strtab
 * and .shstrtab.  Local symbols come first and relocations are renumbered
 * accordingly.  A section of type GROUP in the object makes a COMDAT group
 * of the sections that point at it.  Names are not shared in the string
 * tables: the output is simple and depends only on the object.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

static void build_symbol_order(const struct zc_obj *obj, uint32_t *renumber, uint32_t *order, uint32_t *first_global);
static uint32_t add_string(struct zc_buf *table, const char *name);
static int check_object(const struct zc_obj *obj, const struct zc_elf_form *form, struct zc_diag *diag);
static int check_section(const struct zc_obj *obj, const struct zc_elf_form *form, const struct zc_obj_section *section, struct zc_diag *diag);
static int check_relocations(const struct zc_obj *obj, const struct zc_elf_form *form, const struct zc_obj_section *section, struct zc_diag *diag);
static int fits_form(const struct zc_elf_form *form, uint64_t value);
static int addend_fits(int64_t addend, unsigned width, int is_signed);
static uint64_t output_section_count(const struct zc_obj *obj);
static int has_retained_section(const struct zc_obj *obj);
static void pad_to(struct zc_buf *out, size_t base, uint64_t align);

/*
 * Writes the object as an ELF relocatable file appended to out.
 *
 * The class and byte order of the file are the target's.  For a target
 * whose objects use REL, the relocation sections are .rel and the addends
 * are written into a copy of the section's contents at the place each
 * relocation patches (zc_elf_rel_field_size gives the width); an addend a
 * field cannot hold, or a type without a field given a nonzero addend, is an
 * error.  A section of type GROUP is written as a COMDAT group of the sections whose group
 * field names it and of their relocation sections, signed by the symbol in
 * its info; the members get SHF_GROUP.  A group without a signature symbol,
 * a section whose group is not a group section, and a value that does not
 * fit a 32-bit file are errors.
 *
 * File offsets are counted from where the image starts in out, so the image
 * is the same wherever out already holds bytes.
 */
int
zc_elf_write_rel(
	const struct zc_obj *obj,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	struct zc_elf_form form;
	struct zc_elf_ehdr ehdr;
	struct zc_elf_shdr *headers;
	struct zc_elf_shdr *header;
	struct zc_elf_sym sym;
	struct zc_obj_reloc reloc;
	const struct zc_obj_section *section;
	const struct zc_obj_section *member;
	const struct zc_obj_symbol *symbol;
	const struct zc_obj_reloc *reloc_item;
	struct zc_buf symtab;
	struct zc_buf strtab;
	struct zc_buf shstrtab;
	struct zc_buf scratch;
	struct zc_buf patched;
	unsigned char entry[ZC_SYM_SIZE];
	unsigned char header_bytes[ZC_SHDR_SIZE];
	unsigned char file_header[ZC_EHDR_SIZE];
	const unsigned char *data;
	uint32_t *renumber;
	uint32_t *order;
	uint32_t *names;
	uint32_t *rel_targets;
	uint32_t section_count;
	uint32_t symbol_count;
	uint32_t rel_count;
	uint32_t total;
	uint32_t first_global;
	uint32_t stack_index;
	uint32_t symtab_index;
	uint32_t strtab_index;
	uint32_t shstrtab_index;
	uint32_t target_index;
	uint32_t index;
	uint32_t next;
	uint32_t header_index;
	uint64_t length;
	uint32_t stack_found;
	uint64_t shoff;
	uint64_t word_align;
	size_t base;
	size_t reloc_index;
	unsigned field;
	unsigned sym_size;
	unsigned rel_size;
	int with_addend;
	int add_stack;
	int nobits;
	int retained;
	int status;

	/* A writer needs the target to know the machine and the flags of the file. */
	if (obj->target == NULL)
		zc_internal_error(__FILE__, __LINE__, "object has no target");

	/* The target says whether the file is 32 or 64 bits, which byte order it has, and whether it keeps addends in the contents. */
	zc_elf_form_of(obj->target, &form);
	sym_size = zc_elf_sym_size(&form);
	with_addend = (obj->target->rel_objects == 0);
	rel_size = zc_elf_rel_size(&form, with_addend);
	word_align = (form.elf_class == ZC_ELFCLASS32) ? 4 : 8;

	/* Refuses an object the format cannot carry, before anything is written. */
	status = check_object(obj, &form, diag);
	if (status != 0)
		return -1;

	/* Counts the sections of the file: the object's, the relocation ones and the three tables. */
	section_count = (uint32_t)obj->sections.count;
	symbol_count = (uint32_t)obj->symbols.count;
	rel_count = 0;
	for (index = 1; index < section_count; index++) {
		section = zc_vec_at(&obj->sections, index);
		if (section->relocs.count > 0)
			rel_count++;
	}
	add_stack = 0;
	stack_found = zc_obj_find_section(obj, ".note.GNU-stack");
	if (stack_found == ZC_OBJ_NONE)
		add_stack = 1;
	stack_index = section_count + rel_count;
	symtab_index = stack_index + (uint32_t)add_stack;
	strtab_index = symtab_index + 1;
	shstrtab_index = symtab_index + 2;
	total = shstrtab_index + 1;

	/* Orders the symbols with the locals first, and keeps both directions of the numbering. */
	renumber = zc_xcalloc(symbol_count, sizeof(uint32_t));
	order = zc_xcalloc(symbol_count, sizeof(uint32_t));
	build_symbol_order(obj, renumber, order, &first_global);

	/* Builds .symtab and .strtab: the null symbol, then every symbol in its new place. */
	zc_buf_init(&symtab);
	zc_buf_init(&strtab);
	zc_buf_putc(&strtab, 0);
	zc_buf_zero(&symtab, sym_size);
	for (index = 1; index < symbol_count; index++) {
		symbol = zc_vec_at(&obj->symbols, order[index]);
		memset(&sym, 0, sizeof(sym));
		sym.name = add_string(&strtab, symbol->name);
		sym.info = (unsigned char)((symbol->binding << 4) | (symbol->type & 0xf));
		sym.other = (unsigned char)((symbol->visibility & 3) | (symbol->other & 0xfc));
		sym.shndx = (uint16_t)symbol->section;
		sym.value = symbol->value;
		sym.size = symbol->size;
		zc_elf_put_sym_form(&form, entry, &sym);
		zc_buf_append(&symtab, entry, sym_size);
	}

	/* Builds .shstrtab and records every section's name offset; the relocation section names follow the object's sections. */
	names = zc_xcalloc(total, sizeof(uint32_t));
	rel_targets = zc_xcalloc(rel_count + 1, sizeof(uint32_t));
	zc_buf_init(&shstrtab);
	zc_buf_init(&scratch);
	zc_buf_init(&patched);
	zc_buf_putc(&shstrtab, 0);
	next = section_count;
	for (index = 1; index < section_count; index++) {
		section = zc_vec_at(&obj->sections, index);
		names[index] = add_string(&shstrtab, section->name);
		if (section->relocs.count == 0)
			continue;

		/* A relocation section is named after the section it applies to. */
		zc_buf_reset(&scratch);
		zc_buf_printf(&scratch, with_addend != 0 ? ".rela%s" : ".rel%s", section->name);
		names[next] = add_string(&shstrtab, (const char *)scratch.data);
		rel_targets[next - section_count] = index;
		next++;
	}
	if (add_stack != 0)
		names[stack_index] = add_string(&shstrtab, ".note.GNU-stack");
	names[symtab_index] = add_string(&shstrtab, ".symtab");
	names[strtab_index] = add_string(&shstrtab, ".strtab");
	names[shstrtab_index] = add_string(&shstrtab, ".shstrtab");

	/* Leaves room for the file header, which is filled in once the layout is known. */
	base = out->length;
	zc_buf_zero(out, zc_elf_ehdr_size(&form));

	/* Writes each section's contents in header-table order and records its header. */
	headers = zc_xcalloc(total, sizeof(struct zc_elf_shdr));
	for (index = 1; index < total; index++) {
		header = &headers[index];
		header->name = names[index];
		nobits = 0;
		data = NULL;
		length = 0;

		/* Describes this section by what produces it. */
		if (index < section_count) {
			/* A section of the object keeps its own header values; the writer sets no link or info for it, except a group's and the link of a section ordered by its link. */
			section = zc_vec_at(&obj->sections, index);
			header->type = section->type;
			header->flags = section->flags;
			header->addralign = section->align;
			header->entsize = section->entry_size;
			data = section->data.data;
			length = section->data.length;
			if (section->type == ZC_SHT_NOBITS) {
				nobits = 1;
				header->size = section->size;
				length = 0;
			}

			/* A member of a group carries the group flag. */
			if (section->group != ZC_OBJ_NONE)
				header->flags |= ZC_SHF_GROUP;

			/* A section ordered by its link names the section of its place, which is a section of the object. */
			if ((section->flags & ZC_SHF_LINK_ORDER) != 0 && section->link < section_count)
				header->link = section->link;

			/* A group lists the flags word and then its members (the object's, then their relocation sections), in the file's byte order. */
			if (section->type == ZC_SHT_GROUP) {
				zc_buf_reset(&scratch);
				zc_buf_put_endian(&scratch, ZC_GRP_COMDAT, 4, form.big_endian);
				for (target_index = 1; target_index < section_count; target_index++) {
					member = zc_vec_at(&obj->sections, target_index);
					if (member->group == index)
						zc_buf_put_endian(&scratch, target_index, 4, form.big_endian);
				}
				for (reloc_index = 0; reloc_index < rel_count; reloc_index++) {
					member = zc_vec_at(&obj->sections, rel_targets[reloc_index]);
					if (member->group == index)
						zc_buf_put_endian(&scratch, section_count + (uint32_t)reloc_index, 4, form.big_endian);
				}
				header->addralign = 4;
				header->entsize = 4;
				header->link = symtab_index;
				header->info = renumber[section->info];
				data = scratch.data;
				length = scratch.length;
			}

			/* Addends of a REL target go into a copy of the contents, at the place each relocation patches. */
			if (obj->target->rel_objects != 0 && section->relocs.count > 0) {
				zc_buf_reset(&patched);
				zc_buf_append(&patched, section->data.data, section->data.length);
				for (reloc_index = 0; reloc_index < section->relocs.count; reloc_index++) {
					reloc_item = zc_vec_at(&section->relocs, reloc_index);
					field = zc_elf_rel_field_size(obj->target->elf_machine, reloc_item->type);
					if (field == 0)
						continue;
					zc_put_endian(patched.data + reloc_item->offset, (uint64_t)reloc_item->addend, field, form.big_endian);
				}
				data = patched.data;
				length = patched.length;
			}
		} else if (index < section_count + rel_count) {
			/* A relocation section lists the target section's relocations with renumbered symbols. */
			target_index = rel_targets[index - section_count];
			section = zc_vec_at(&obj->sections, target_index);
			zc_buf_reset(&scratch);
			for (reloc_index = 0; reloc_index < section->relocs.count; reloc_index++) {
				reloc_item = zc_vec_at(&section->relocs, reloc_index);
				reloc = *reloc_item;
				reloc.symbol = renumber[reloc.symbol];
				zc_elf_put_rel_form(&form, entry, with_addend, &reloc);
				zc_buf_append(&scratch, entry, rel_size);
			}
			header->type = (with_addend != 0) ? ZC_SHT_RELA : ZC_SHT_REL;
			header->flags = ZC_SHF_INFO_LINK;
			if (section->group != ZC_OBJ_NONE)
				header->flags |= ZC_SHF_GROUP;
			header->link = symtab_index;
			header->info = target_index;
			header->addralign = word_align;
			header->entsize = rel_size;
			data = scratch.data;
			length = scratch.length;
		} else if (add_stack != 0 && index == stack_index) {
			/* The empty .note.GNU-stack tells linkers the object does not need an executable stack. */
			header->type = ZC_SHT_PROGBITS;
			header->addralign = 1;
		} else if (index == symtab_index) {
			/* The symbol table: sh_info is the number of the first non-local symbol. */
			header->type = ZC_SHT_SYMTAB;
			header->link = strtab_index;
			header->info = first_global;
			header->addralign = word_align;
			header->entsize = sym_size;
			data = symtab.data;
			length = symtab.length;
		} else if (index == strtab_index) {
			/* The symbol names. */
			header->type = ZC_SHT_STRTAB;
			header->addralign = 1;
			data = strtab.data;
			length = strtab.length;
		} else {
			/* The section names. */
			header->type = ZC_SHT_STRTAB;
			header->addralign = 1;
			data = shstrtab.data;
			length = shstrtab.length;
		}

		/* Places the contents at the section's alignment; empty and NOBITS sections take no room. */
		if (length > 0)
			pad_to(out, base, header->addralign);
		header->offset = out->length - base;
		if (nobits == 0)
			header->size = length;
		zc_buf_append(out, data, (size_t)length);
	}

	/* Puts the section header table after the contents, on a word boundary. */
	pad_to(out, base, word_align);
	shoff = out->length - base;
	for (header_index = 0; header_index < total; header_index++) {
		zc_elf_put_shdr_form(&form, header_bytes, &headers[header_index]);
		zc_buf_append(out, header_bytes, zc_elf_shdr_size(&form));
	}

	/* A 32-bit file's offsets are 32 bits wide: the whole image must be below 4 GiB. */
	status = 0;
	if (fits_form(&form, out->length - base) == 0) {
		zc_error(diag, NULL, "the object is too large for a 32-bit ELF file");
		status = -1;
	}

	/* Fills in the file header: nothing in it depends on the host or the time. */
	if (status == 0) {
		memset(&ehdr, 0, sizeof(ehdr));
		ehdr.ident[0] = ZC_ELFMAG0;
		ehdr.ident[1] = ZC_ELFMAG1;
		ehdr.ident[2] = ZC_ELFMAG2;
		ehdr.ident[3] = ZC_ELFMAG3;
		ehdr.ident[ZC_EI_CLASS] = (unsigned char)form.elf_class;
		ehdr.ident[ZC_EI_DATA] = (form.big_endian != 0) ? ZC_ELFDATA2MSB : ZC_ELFDATA2LSB;
		ehdr.ident[ZC_EI_VERSION] = ZC_EV_CURRENT;

		/* SHF_GNU_RETAIN is an extension of the GNU OS ABI: a linker may read the flag only in a file that names that ABI. */
		retained = has_retained_section(obj);
		if (retained != 0)
			ehdr.ident[ZC_EI_OSABI] = ZC_ELFOSABI_GNU;

		/* The kind of file, the machine and where the section headers are. */
		ehdr.type = ZC_ET_REL;
		ehdr.machine = obj->target->elf_machine;
		ehdr.version = ZC_EV_CURRENT;
		ehdr.shoff = shoff;
		ehdr.flags = obj->elf_flags;
		ehdr.ehsize = (uint16_t)zc_elf_ehdr_size(&form);
		ehdr.shentsize = (uint16_t)zc_elf_shdr_size(&form);
		ehdr.shnum = (uint16_t)total;
		ehdr.shstrndx = (uint16_t)shstrtab_index;
		zc_elf_put_ehdr_form(&form, file_header, &ehdr);
		memcpy(out->data + base, file_header, zc_elf_ehdr_size(&form));
	}

	/* Releases the temporary tables. */
	free(headers);
	free(rel_targets);
	free(names);
	free(order);
	free(renumber);
	zc_buf_free(&patched);
	zc_buf_free(&scratch);
	zc_buf_free(&shstrtab);
	zc_buf_free(&strtab);
	zc_buf_free(&symtab);

	/* Succeeded or refused: out holds the whole image, or a partial one to discard. */
	return status;
}

/* Order[new] = old, renumber[old] = new; first_global is the new number of the first non-local symbol. */
static void
build_symbol_order(
	const struct zc_obj *obj,
	uint32_t *renumber,
	uint32_t *order,
	uint32_t *first_global)
{
	const struct zc_obj_symbol *symbol;
	uint32_t count;
	uint32_t next;
	uint32_t index;

	/* The null symbol keeps number 0. */
	count = (uint32_t)obj->symbols.count;
	order[0] = 0;
	renumber[0] = 0;
	next = 1;

	/* Numbers the local symbols first, in the object's order. */
	for (index = 1; index < count; index++) {
		symbol = zc_vec_at(&obj->symbols, index);
		if (symbol->binding != ZC_STB_LOCAL)
			continue;
		order[next] = index;
		renumber[index] = next;
		next++;
	}

	/* The first number after the locals is what .symtab records as its first non-local. */
	*first_global = next;

	/* Numbers the global and weak symbols after them, in the object's order. */
	for (index = 1; index < count; index++) {
		symbol = zc_vec_at(&obj->symbols, index);
		if (symbol->binding == ZC_STB_LOCAL)
			continue;
		order[next] = index;
		renumber[index] = next;
		next++;
	}
}

/* Appends name and NUL, returns its offset (0 for ""). */
static uint32_t
add_string(
	struct zc_buf *table,
	const char *name)
{
	uint32_t offset;
	size_t length;

	/* The empty name is the table's first byte, a NUL. */
	if (name[0] == '\0')
		return 0;

	/* Appends the name with its NUL; names are not shared, so the output depends only on the object. */
	offset = (uint32_t)table->length;
	length = strlen(name);
	zc_buf_append(table, name, length + 1);

	/* Succeeded: where the name starts in the table. */
	return offset;
}

/* Rejects what the writer cannot write: 0 or -1 after a diagnostic. */
static int
check_object(
	const struct zc_obj *obj,
	const struct zc_elf_form *form,
	struct zc_diag *diag)
{
	const struct zc_obj_section *section;
	const struct zc_obj_symbol *symbol;
	uint64_t total;
	size_t index;
	int status;

	/* The section count in the file header is 16 bits and the extended numbering is not made. */
	total = output_section_count(obj);
	if (total >= ZC_SHN_LORESERVE) {
		zc_error(diag, NULL, "too many sections to write (%lu)", (unsigned long)total);
		return -1;
	}

	/* A 32-bit file numbers its symbols in the 24 bits of r_info. */
	if (form->elf_class == ZC_ELFCLASS32 && obj->symbols.count > 0x1000000U) {
		zc_error(diag, NULL, "too many symbols for a 32-bit ELF file");
		return -1;
	}

	/* Checks each section: its type, its group, its size and where its relocations point. */
	for (index = 1; index < obj->sections.count; index++) {
		section = zc_vec_at(&obj->sections, index);
		status = check_section(obj, form, section, diag);
		if (status != 0)
			return -1;
		status = check_relocations(obj, form, section, diag);
		if (status != 0)
			return -1;
	}

	/* A symbol is undefined, absolute, common or defined in a section of the object. */
	for (index = 1; index < obj->symbols.count; index++) {
		symbol = zc_vec_at(&obj->symbols, index);
		if (fits_form(form, symbol->value) == 0 || fits_form(form, symbol->size) == 0) {
			zc_error(diag, NULL, "symbol %s does not fit a 32-bit ELF file", symbol->name);
			return -1;
		}
		if (symbol->section == ZC_OBJ_ABS || symbol->section == ZC_OBJ_COMMON)
			continue;
		if (symbol->section >= obj->sections.count) {
			zc_error(diag, NULL, "symbol %s is in a section that does not exist", symbol->name);
			return -1;
		}
	}

	/* Succeeded: the object can be written. */
	return 0;
}

/* Checks one section's type, group and sizes: 0 or -1 after a diagnostic. */
static int
check_section(
	const struct zc_obj *obj,
	const struct zc_elf_form *form,
	const struct zc_obj_section *section,
	struct zc_diag *diag)
{
	const struct zc_obj_section *group;

	/* These types are made by the writer, so an object that holds one is wrong. */
	if (section->type == ZC_SHT_SYMTAB ||
	    section->type == ZC_SHT_STRTAB ||
	    section->type == ZC_SHT_RELA ||
	    section->type == ZC_SHT_REL) {
		zc_error(diag, NULL, "section %s has a type the writer cannot write", section->name);
		return -1;
	}

	/* A group is signed by a symbol of the object, and is itself in no group. */
	if (section->type == ZC_SHT_GROUP) {
		if (section->info == 0 || section->info >= obj->symbols.count) {
			zc_error(diag, NULL, "group section %s has no signature symbol", section->name);
			return -1;
		}
		if (section->group != ZC_OBJ_NONE) {
			zc_error(diag, NULL, "group section %s is a member of a group", section->name);
			return -1;
		}
	}

	/* A member's group is a section of type GROUP. */
	if (section->group != ZC_OBJ_NONE) {
		if (section->group >= obj->sections.count) {
			zc_error(diag, NULL, "section %s is in a group that does not exist", section->name);
			return -1;
		}
		group = zc_vec_at(&obj->sections, section->group);
		if (group->type != ZC_SHT_GROUP) {
			zc_error(diag, NULL, "section %s is in a group that is not a group section", section->name);
			return -1;
		}
	}

	/* The sizes, flags and alignment of a section of a 32-bit file are 32 bits wide. */
	if (fits_form(form, section->size) == 0 ||
	    fits_form(form, section->flags) == 0 ||
	    fits_form(form, section->align) == 0 ||
	    fits_form(form, section->entry_size) == 0) {
		zc_error(diag, NULL, "section %s does not fit a 32-bit ELF file", section->name);
		return -1;
	}

	/* Succeeded: the section can be written. */
	return 0;
}

/* Checks where one section's relocations point, and for a REL target that their addends fit: 0 or -1 after a diagnostic. */
static int
check_relocations(
	const struct zc_obj *obj,
	const struct zc_elf_form *form,
	const struct zc_obj_section *section,
	struct zc_diag *diag)
{
	const struct zc_obj_reloc *reloc;
	size_t reloc_index;
	unsigned width;
	int is_signed;

	/* A relocation must apply inside its section and name a symbol that exists. */
	for (reloc_index = 0; reloc_index < section->relocs.count; reloc_index++) {
		reloc = zc_vec_at(&section->relocs, reloc_index);
		if (reloc->offset >= section->size) {
			zc_error(diag, NULL, "relocation in section %s is outside the section", section->name);
			return -1;
		}
		if (reloc->symbol >= obj->symbols.count) {
			zc_error(diag, NULL, "relocation in section %s names a symbol that does not exist", section->name);
			return -1;
		}

		/* A 32-bit file's r_info holds an 8-bit type. */
		if (form->elf_class == ZC_ELFCLASS32 && reloc->type > 0xff) {
			zc_error(diag, NULL, "relocation type %lu in section %s does not fit a 32-bit ELF file", (unsigned long)reloc->type, section->name);
			return -1;
		}

		/* A RELA entry of a 32-bit file holds a signed 32-bit addend. */
		if (obj->target->rel_objects == 0) {
			if (form->elf_class == ZC_ELFCLASS32 && addend_fits(reloc->addend, 4, 1) == 0) {
				zc_error(diag, NULL, "relocation addend in section %s does not fit a 32-bit ELF file", section->name);
				return -1;
			}
			continue;
		}

		/* A REL target keeps the addend in the contents: a field the type has, inside the contents, wide enough for the value. */
		width = zc_elf_rel_field_size(obj->target->elf_machine, reloc->type);
		if (width == 0) {
			if (reloc->addend != 0) {
				zc_error(diag, NULL, "relocation type %lu in section %s cannot hold an addend in a REL relocation", (unsigned long)reloc->type, section->name);
				return -1;
			}
			continue;
		}
		if (section->type == ZC_SHT_NOBITS || reloc->offset + width > section->data.length) {
			zc_error(diag, NULL, "the field of a relocation in section %s is outside its contents", section->name);
			return -1;
		}
		is_signed = zc_elf_rel_field_signed(obj->target->elf_machine, reloc->type);
		if (addend_fits(reloc->addend, width, is_signed) == 0) {
			zc_error(diag, NULL, "relocation addend in section %s does not fit its field", section->name);
			return -1;
		}
	}

	/* Succeeded: the relocations can be written. */
	return 0;
}

/* Tells whether the value fits a field of the file: always in a 64-bit file, within 32 bits in a 32-bit one. */
static int
fits_form(
	const struct zc_elf_form *form,
	uint64_t value)
{
	/* A 64-bit file holds any value. */
	if (form->elf_class != ZC_ELFCLASS32)
		return 1;

	/* A 32-bit file holds 32 bits. */
	return value <= UINT32_MAX;
}

/* Tells whether the addend fits width bytes: a signed field holds the signed range, an unsigned one up to the unsigned maximum as well. */
static int
addend_fits(
	int64_t addend,
	unsigned width,
	int is_signed)
{
	int64_t minimum;
	int64_t maximum;
	unsigned bits;

	/* An 8-byte field holds any addend. */
	if (width >= 8)
		return 1;

	/* The range of a field of that width. */
	bits = width * 8;
	minimum = -((int64_t)1 << (bits - 1));
	if (is_signed != 0)
		maximum = ((int64_t)1 << (bits - 1)) - 1;
	else
		maximum = ((int64_t)1 << bits) - 1;

	/* Succeeded: whether the addend is in the range. */
	return addend >= minimum && addend <= maximum;
}

/* Counts the sections of the file: the object's, one relocation section per section with relocations, .note.GNU-stack when absent, and the three tables. */
static uint64_t
output_section_count(
	const struct zc_obj *obj)
{
	const struct zc_obj_section *section;
	uint64_t total;
	uint32_t stack_found;
	size_t index;

	/* Counts the object's own sections and a relocation section for each that has relocations. */
	total = obj->sections.count;
	for (index = 1; index < obj->sections.count; index++) {
		section = zc_vec_at(&obj->sections, index);
		if (section->relocs.count > 0)
			total++;
	}

	/* Adds the stack note when the object has none, and .symtab, .strtab and .shstrtab. */
	stack_found = zc_obj_find_section(obj, ".note.GNU-stack");
	if (stack_found == ZC_OBJ_NONE)
		total++;
	total += 3;

	/* Succeeded: the section count of the file. */
	return total;
}

/* Appends zero bytes until the image (counted from base) is a multiple of align long. */
static void
pad_to(
	struct zc_buf *out,
	size_t base,
	uint64_t align)
{
	uint64_t current;
	uint64_t padded;

	/* The padding is the distance to the next multiple of the alignment; the image is far below the overflow point. */
	current = out->length - base;
	padded = zc_align_up(current, align);
	if (padded < current)
		zc_internal_error(__FILE__, __LINE__, "image alignment overflows");
	zc_buf_zero(out, (size_t)(padded - current));
}

/* Reports whether the object has a section that is marked SHF_GNU_RETAIN. */
static int
has_retained_section(
	const struct zc_obj *obj)
{
	const struct zc_obj_section *section;
	size_t index;

	/* Section 0 is the null section. */
	for (index = 1; index < obj->sections.count; index++) {
		section = zc_vec_at(&obj->sections, index);
		if ((section->flags & ZC_SHF_GNU_RETAIN) != 0)
			return 1;
	}

	/* No section has the flag. */
	return 0;
}
