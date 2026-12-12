/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ELF64 relocatable writer.
 *
 * The header table keeps the object's section numbering, followed by the
 * .rela sections, .note.GNU-stack when absent, .symtab, .strtab and
 * .shstrtab.  Local symbols come first and relocations are renumbered
 * accordingly.  Names are not shared in the string tables: the output is
 * simple and depends only on the object.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

static void build_symbol_order(const struct zc_obj *obj, uint32_t *renumber, uint32_t *order, uint32_t *first_global);
static uint32_t add_string(struct zc_buf *table, const char *name);
static int check_object(const struct zc_obj *obj, struct zc_diag *diag);
static uint64_t output_section_count(const struct zc_obj *obj);
static void pad_to(struct zc_buf *out, size_t base, uint64_t align);

/*
 * Writes the object as an ELF64 relocatable file appended to out.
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
	struct zc_elf_ehdr ehdr;
	struct zc_elf_shdr *headers;
	struct zc_elf_shdr *header;
	struct zc_elf_sym sym;
	struct zc_obj_reloc reloc;
	const struct zc_obj_section *section;
	const struct zc_obj_symbol *symbol;
	const struct zc_obj_reloc *reloc_item;
	struct zc_buf symtab;
	struct zc_buf strtab;
	struct zc_buf shstrtab;
	struct zc_buf scratch;
	unsigned char entry[ZC_SYM_SIZE];
	unsigned char header_bytes[ZC_SHDR_SIZE];
	const unsigned char *data;
	uint32_t *renumber;
	uint32_t *order;
	uint32_t *names;
	uint32_t *rela_targets;
	uint32_t section_count;
	uint32_t symbol_count;
	uint32_t rela_count;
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
	size_t base;
	size_t reloc_index;
	int add_stack;
	int nobits;
	int status;

	/* A writer needs the target to know the machine and the flags of the file. */
	if (obj->target == NULL)
		zc_internal_error(__FILE__, __LINE__, "object has no target");

	/* Refuses an object the format cannot carry, before anything is written. */
	status = check_object(obj, diag);
	if (status != 0)
		return -1;

	/* Counts the sections of the file: the object's, the .rela ones and the three tables. */
	section_count = (uint32_t)obj->sections.count;
	symbol_count = (uint32_t)obj->symbols.count;
	rela_count = 0;
	for (index = 1; index < section_count; index++) {
		section = zc_vec_at(&obj->sections, index);
		if (section->relocs.count > 0)
			rela_count++;
	}
	add_stack = 0;
	stack_found = zc_obj_find_section(obj, ".note.GNU-stack");
	if (stack_found == ZC_OBJ_NONE)
		add_stack = 1;
	stack_index = section_count + rela_count;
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
	zc_buf_zero(&symtab, ZC_SYM_SIZE);
	for (index = 1; index < symbol_count; index++) {
		symbol = zc_vec_at(&obj->symbols, order[index]);
		memset(&sym, 0, sizeof(sym));
		sym.name = add_string(&strtab, symbol->name);
		sym.info = (unsigned char)((symbol->binding << 4) | (symbol->type & 0xf));
		sym.other = (unsigned char)(symbol->visibility & 3);
		sym.shndx = (uint16_t)symbol->section;
		sym.value = symbol->value;
		sym.size = symbol->size;
		zc_elf_put_sym(entry, &sym);
		zc_buf_append(&symtab, entry, ZC_SYM_SIZE);
	}

	/* Builds .shstrtab and records every section's name offset; the .rela names follow the object's sections. */
	names = zc_xcalloc(total, sizeof(uint32_t));
	rela_targets = zc_xcalloc(rela_count + 1, sizeof(uint32_t));
	zc_buf_init(&shstrtab);
	zc_buf_init(&scratch);
	zc_buf_putc(&shstrtab, 0);
	next = section_count;
	for (index = 1; index < section_count; index++) {
		section = zc_vec_at(&obj->sections, index);
		names[index] = add_string(&shstrtab, section->name);
		if (section->relocs.count == 0)
			continue;

		/* A relocation section is named after the section it applies to. */
		zc_buf_reset(&scratch);
		zc_buf_printf(&scratch, ".rela%s", section->name);
		names[next] = add_string(&shstrtab, (const char *)scratch.data);
		rela_targets[next - section_count] = index;
		next++;
	}
	if (add_stack != 0)
		names[stack_index] = add_string(&shstrtab, ".note.GNU-stack");
	names[symtab_index] = add_string(&shstrtab, ".symtab");
	names[strtab_index] = add_string(&shstrtab, ".strtab");
	names[shstrtab_index] = add_string(&shstrtab, ".shstrtab");

	/* Leaves room for the file header, which is filled in once the layout is known. */
	base = out->length;
	zc_buf_zero(out, ZC_EHDR_SIZE);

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
			/* A section of the object keeps its own header values; the writer sets no link or info for it. */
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
		} else if (index < section_count + rela_count) {
			/* A relocation section lists the target section's relocations with renumbered symbols. */
			target_index = rela_targets[index - section_count];
			section = zc_vec_at(&obj->sections, target_index);
			zc_buf_reset(&scratch);
			for (reloc_index = 0; reloc_index < section->relocs.count; reloc_index++) {
				reloc_item = zc_vec_at(&section->relocs, reloc_index);
				reloc = *reloc_item;
				reloc.symbol = renumber[reloc.symbol];
				zc_elf_put_rela(entry, &reloc);
				zc_buf_append(&scratch, entry, ZC_RELA_SIZE);
			}
			header->type = ZC_SHT_RELA;
			header->flags = ZC_SHF_INFO_LINK;
			header->link = symtab_index;
			header->info = target_index;
			header->addralign = 8;
			header->entsize = ZC_RELA_SIZE;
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
			header->addralign = 8;
			header->entsize = ZC_SYM_SIZE;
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

	/* Puts the section header table after the contents, on an 8-byte boundary. */
	pad_to(out, base, 8);
	shoff = out->length - base;
	for (header_index = 0; header_index < total; header_index++) {
		zc_elf_put_shdr(header_bytes, &headers[header_index]);
		zc_buf_append(out, header_bytes, ZC_SHDR_SIZE);
	}

	/* Fills in the file header: nothing in it depends on the host or the time. */
	memset(&ehdr, 0, sizeof(ehdr));
	ehdr.ident[0] = ZC_ELFMAG0;
	ehdr.ident[1] = ZC_ELFMAG1;
	ehdr.ident[2] = ZC_ELFMAG2;
	ehdr.ident[3] = ZC_ELFMAG3;
	ehdr.ident[ZC_EI_CLASS] = ZC_ELFCLASS64;
	ehdr.ident[ZC_EI_DATA] = ZC_ELFDATA2LSB;
	ehdr.ident[ZC_EI_VERSION] = ZC_EV_CURRENT;
	ehdr.type = ZC_ET_REL;
	ehdr.machine = obj->target->elf_machine;
	ehdr.version = ZC_EV_CURRENT;
	ehdr.shoff = shoff;
	ehdr.flags = obj->elf_flags;
	ehdr.ehsize = ZC_EHDR_SIZE;
	ehdr.shentsize = ZC_SHDR_SIZE;
	ehdr.shnum = (uint16_t)total;
	ehdr.shstrndx = (uint16_t)shstrtab_index;
	zc_elf_put_ehdr(out->data + base, &ehdr);

	/* Releases the temporary tables. */
	free(headers);
	free(rela_targets);
	free(names);
	free(order);
	free(renumber);
	zc_buf_free(&scratch);
	zc_buf_free(&shstrtab);
	zc_buf_free(&strtab);
	zc_buf_free(&symtab);

	/* Succeeded: out holds the whole image. */
	return 0;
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
	struct zc_diag *diag)
{
	const struct zc_obj_section *section;
	const struct zc_obj_symbol *symbol;
	const struct zc_obj_reloc *reloc;
	uint64_t total;
	size_t index;
	size_t reloc_index;

	/* The section count in the file header is 16 bits and the extended numbering is not made. */
	total = output_section_count(obj);
	if (total >= ZC_SHN_LORESERVE) {
		zc_error(diag, NULL, "too many sections to write (%lu)", (unsigned long)total);
		return -1;
	}

	/* Checks each section: its type, and where its relocations point. */
	for (index = 1; index < obj->sections.count; index++) {
		section = zc_vec_at(&obj->sections, index);

		/* These types are made by the writer, so an object that holds one is wrong. */
		if (section->type == ZC_SHT_GROUP ||
		    section->type == ZC_SHT_SYMTAB ||
		    section->type == ZC_SHT_STRTAB ||
		    section->type == ZC_SHT_RELA ||
		    section->type == ZC_SHT_REL) {
			zc_error(diag, NULL, "section %s has a type the writer cannot write", section->name);
			return -1;
		}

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
		}
	}

	/* A symbol is undefined, absolute, common or defined in a section of the object. */
	for (index = 1; index < obj->symbols.count; index++) {
		symbol = zc_vec_at(&obj->symbols, index);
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

/* Counts the sections of the file: the object's, one .rela per section with relocations, .note.GNU-stack when absent, and the three tables. */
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
