/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The object model (sections, symbols, relocations) and the field codecs of
 * the ELF64 structures.
 *
 * Indexes are what the rest of the tools hold: vectors move when they grow,
 * so no pointer into an object outlives the next addition.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

static void init_section(struct zc_obj_section *section, const char *name, uint32_t type, uint64_t flags, uint64_t align, uint64_t entry_size);

/*
 * Initializes an empty object for target (NULL until zc_elf_read fills it).
 */
void
zc_obj_init(
	struct zc_obj *obj,
	const struct zc_target *target)
{
	struct zc_obj_section *null_section;
	struct zc_obj_symbol *null_symbol;

	/* Records the target and the header values a new object starts with. */
	obj->target = target;
	obj->elf_type = ZC_ET_REL;
	obj->elf_flags = 0;
	if (target != NULL)
		obj->elf_flags = target->elf_flags;
	obj->soname = NULL;

	/* Prepares the empty arrays and the arena that owns the names. */
	zc_vec_init(&obj->sections, sizeof(struct zc_obj_section));
	zc_vec_init(&obj->symbols, sizeof(struct zc_obj_symbol));
	zc_arena_init(&obj->arena, 0);

	/* Puts the null section at index 0, where an ELF file keeps its reserved header. */
	null_section = zc_vec_push(&obj->sections);
	init_section(null_section, "", ZC_SHT_NULL, 0, 1, 0);

	/* Puts the null symbol at index 0: the "no symbol" a relocation names. */
	null_symbol = zc_vec_push(&obj->symbols);
	null_symbol->name = "";
	null_symbol->section = ZC_OBJ_UNDEF;
}

/*
 * Frees the sections' data and relocations, the arrays and the arena.
 */
void
zc_obj_free(
	struct zc_obj *obj)
{
	struct zc_obj_section *section;
	size_t index;

	/* Releases what each section owns: its contents and its relocations. */
	for (index = 0; index < obj->sections.count; index++) {
		section = zc_vec_at(&obj->sections, index);
		zc_buf_free(&section->data);
		zc_vec_free(&section->relocs);
	}

	/* Releases the arrays, and the arena with every name in it. */
	zc_vec_free(&obj->sections);
	zc_vec_free(&obj->symbols);
	zc_arena_free(&obj->arena);
	obj->soname = NULL;
}

/*
 * Adds a section and returns its index.
 */
uint32_t
zc_obj_add_section(
	struct zc_obj *obj,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	uint64_t entry_size)
{
	struct zc_obj_section *section;
	const char *copy;
	uint32_t index;
	int power_of_two;

	/* An alignment other than 0 (meaning 1) and a power of two cannot be laid out. */
	power_of_two = zc_is_power_of_two(align);
	if (align != 0 && power_of_two == 0)
		zc_internal_error(__FILE__, __LINE__, "section alignment is not a power of two");

	/* Copies the name first: the arena does not move when the array does. */
	copy = zc_arena_strndup(&obj->arena, name, strlen(name));

	/* Appends the section; its index is the number of sections before it. */
	index = (uint32_t)obj->sections.count;
	section = zc_vec_push(&obj->sections);
	init_section(section, copy, type, flags, align, entry_size);

	/* Succeeded: the index of the new section. */
	return index;
}

/*
 * Returns the index of the first section named name, or ZC_OBJ_NONE.
 */
uint32_t
zc_obj_find_section(
	const struct zc_obj *obj,
	const char *name)
{
	const struct zc_obj_section *section;
	size_t index;
	int different;

	/* Compares the names in section order, so the first match wins. */
	for (index = 0; index < obj->sections.count; index++) {
		section = zc_vec_at(&obj->sections, index);
		different = strcmp(section->name, name);
		if (different == 0)
			return (uint32_t)index;
	}

	/* Reports that no section has the name. */
	return ZC_OBJ_NONE;
}

/*
 * Adds a symbol with default visibility and returns its index.
 */
uint32_t
zc_obj_add_symbol(
	struct zc_obj *obj,
	const char *name,
	unsigned binding,
	unsigned type,
	uint32_t section,
	uint64_t value,
	uint64_t size)
{
	struct zc_obj_symbol *symbol;
	const char *copy;
	uint32_t index;

	/* Copies the name first: the arena does not move when the array does. */
	copy = zc_arena_strndup(&obj->arena, name, strlen(name));

	/* Appends the symbol; its index is the number of symbols before it. */
	index = (uint32_t)obj->symbols.count;
	symbol = zc_vec_push(&obj->symbols);
	symbol->name = copy;
	symbol->value = value;
	symbol->size = size;
	symbol->binding = (unsigned char)binding;
	symbol->type = (unsigned char)type;
	symbol->visibility = ZC_STV_DEFAULT;
	symbol->section = section;

	/* Succeeded: the index of the new symbol. */
	return index;
}

/*
 * Returns the index of the first symbol (from 1) named name, or ZC_OBJ_NONE.
 */
uint32_t
zc_obj_find_symbol(
	const struct zc_obj *obj,
	const char *name)
{
	const struct zc_obj_symbol *symbol;
	size_t index;
	int different;

	/* Compares the names in symbol order, leaving out the null symbol. */
	for (index = 1; index < obj->symbols.count; index++) {
		symbol = zc_vec_at(&obj->symbols, index);
		different = strcmp(symbol->name, name);
		if (different == 0)
			return (uint32_t)index;
	}

	/* Reports that no symbol has the name. */
	return ZC_OBJ_NONE;
}

/*
 * Adds a relocation to a section's list.
 */
void
zc_obj_add_reloc(
	struct zc_obj *obj,
	uint32_t section,
	uint64_t offset,
	uint32_t type,
	uint32_t symbol,
	int64_t addend)
{
	struct zc_obj_section *target_section;
	struct zc_obj_reloc *reloc;

	/* The indexes come from the tools themselves, so a bad one is a bug. */
	if (section >= obj->sections.count)
		zc_internal_error(__FILE__, __LINE__, "relocation section is out of range");
	if (symbol >= obj->symbols.count)
		zc_internal_error(__FILE__, __LINE__, "relocation symbol is out of range");

	/* Appends the relocation to the list of the section it applies to. */
	target_section = zc_vec_at(&obj->sections, section);
	reloc = zc_vec_push(&target_section->relocs);
	reloc->offset = offset;
	reloc->type = type;
	reloc->symbol = symbol;
	reloc->addend = addend;
}

/*
 * Returns the section at index; out of range is an internal error.
 */
struct zc_obj_section *
zc_obj_section_at(
	const struct zc_obj *obj,
	uint32_t index)
{
	struct zc_obj_section *section;

	/* The vector reports an index past the end as an internal error. */
	section = zc_vec_at(&obj->sections, index);

	/* Succeeded: the section at the index. */
	return section;
}

/*
 * Returns the symbol at index; out of range is an internal error.
 */
struct zc_obj_symbol *
zc_obj_symbol_at(
	const struct zc_obj *obj,
	uint32_t index)
{
	struct zc_obj_symbol *symbol;

	/* The vector reports an index past the end as an internal error. */
	symbol = zc_vec_at(&obj->symbols, index);

	/* Succeeded: the symbol at the index. */
	return symbol;
}

/*
 * Reads a file header from bytes, which has ZC_EHDR_SIZE readable bytes.
 */
void
zc_elf_get_ehdr(
	const unsigned char *bytes,
	struct zc_elf_ehdr *ehdr)
{
	/* The identification bytes are copied as they are. */
	memcpy(ehdr->ident, bytes, ZC_EI_NIDENT);

	/* The fields follow in the order of the Elf64_Ehdr declaration. */
	ehdr->type = (uint16_t)zc_get_le(bytes + 16, 2);
	ehdr->machine = (uint16_t)zc_get_le(bytes + 18, 2);
	ehdr->version = (uint32_t)zc_get_le(bytes + 20, 4);
	ehdr->entry = zc_get_le(bytes + 24, 8);
	ehdr->phoff = zc_get_le(bytes + 32, 8);
	ehdr->shoff = zc_get_le(bytes + 40, 8);
	ehdr->flags = (uint32_t)zc_get_le(bytes + 48, 4);
	ehdr->ehsize = (uint16_t)zc_get_le(bytes + 52, 2);
	ehdr->phentsize = (uint16_t)zc_get_le(bytes + 54, 2);
	ehdr->phnum = (uint16_t)zc_get_le(bytes + 56, 2);
	ehdr->shentsize = (uint16_t)zc_get_le(bytes + 58, 2);
	ehdr->shnum = (uint16_t)zc_get_le(bytes + 60, 2);
	ehdr->shstrndx = (uint16_t)zc_get_le(bytes + 62, 2);
}

/*
 * Writes a file header as ZC_EHDR_SIZE bytes.
 */
void
zc_elf_put_ehdr(
	unsigned char *bytes,
	const struct zc_elf_ehdr *ehdr)
{
	/* The identification bytes are copied as they are. */
	memcpy(bytes, ehdr->ident, ZC_EI_NIDENT);

	/* The fields follow in the order of the Elf64_Ehdr declaration. */
	zc_put_le(bytes + 16, ehdr->type, 2);
	zc_put_le(bytes + 18, ehdr->machine, 2);
	zc_put_le(bytes + 20, ehdr->version, 4);
	zc_put_le(bytes + 24, ehdr->entry, 8);
	zc_put_le(bytes + 32, ehdr->phoff, 8);
	zc_put_le(bytes + 40, ehdr->shoff, 8);
	zc_put_le(bytes + 48, ehdr->flags, 4);
	zc_put_le(bytes + 52, ehdr->ehsize, 2);
	zc_put_le(bytes + 54, ehdr->phentsize, 2);
	zc_put_le(bytes + 56, ehdr->phnum, 2);
	zc_put_le(bytes + 58, ehdr->shentsize, 2);
	zc_put_le(bytes + 60, ehdr->shnum, 2);
	zc_put_le(bytes + 62, ehdr->shstrndx, 2);
}

/*
 * Reads a section header from ZC_SHDR_SIZE bytes.
 */
void
zc_elf_get_shdr(
	const unsigned char *bytes,
	struct zc_elf_shdr *shdr)
{
	/* The fields follow in the order of the Elf64_Shdr declaration. */
	shdr->name = (uint32_t)zc_get_le(bytes + 0, 4);
	shdr->type = (uint32_t)zc_get_le(bytes + 4, 4);
	shdr->flags = zc_get_le(bytes + 8, 8);
	shdr->addr = zc_get_le(bytes + 16, 8);
	shdr->offset = zc_get_le(bytes + 24, 8);
	shdr->size = zc_get_le(bytes + 32, 8);
	shdr->link = (uint32_t)zc_get_le(bytes + 40, 4);
	shdr->info = (uint32_t)zc_get_le(bytes + 44, 4);
	shdr->addralign = zc_get_le(bytes + 48, 8);
	shdr->entsize = zc_get_le(bytes + 56, 8);
}

/*
 * Writes a section header as ZC_SHDR_SIZE bytes.
 */
void
zc_elf_put_shdr(
	unsigned char *bytes,
	const struct zc_elf_shdr *shdr)
{
	/* The fields follow in the order of the Elf64_Shdr declaration. */
	zc_put_le(bytes + 0, shdr->name, 4);
	zc_put_le(bytes + 4, shdr->type, 4);
	zc_put_le(bytes + 8, shdr->flags, 8);
	zc_put_le(bytes + 16, shdr->addr, 8);
	zc_put_le(bytes + 24, shdr->offset, 8);
	zc_put_le(bytes + 32, shdr->size, 8);
	zc_put_le(bytes + 40, shdr->link, 4);
	zc_put_le(bytes + 44, shdr->info, 4);
	zc_put_le(bytes + 48, shdr->addralign, 8);
	zc_put_le(bytes + 56, shdr->entsize, 8);
}

/*
 * Reads a program header from ZC_PHDR_SIZE bytes.
 */
void
zc_elf_get_phdr(
	const unsigned char *bytes,
	struct zc_elf_phdr *phdr)
{
	/* The fields follow in the order of the Elf64_Phdr declaration. */
	phdr->type = (uint32_t)zc_get_le(bytes + 0, 4);
	phdr->flags = (uint32_t)zc_get_le(bytes + 4, 4);
	phdr->offset = zc_get_le(bytes + 8, 8);
	phdr->vaddr = zc_get_le(bytes + 16, 8);
	phdr->paddr = zc_get_le(bytes + 24, 8);
	phdr->filesz = zc_get_le(bytes + 32, 8);
	phdr->memsz = zc_get_le(bytes + 40, 8);
	phdr->align = zc_get_le(bytes + 48, 8);
}

/*
 * Writes a program header as ZC_PHDR_SIZE bytes.
 */
void
zc_elf_put_phdr(
	unsigned char *bytes,
	const struct zc_elf_phdr *phdr)
{
	/* The fields follow in the order of the Elf64_Phdr declaration. */
	zc_put_le(bytes + 0, phdr->type, 4);
	zc_put_le(bytes + 4, phdr->flags, 4);
	zc_put_le(bytes + 8, phdr->offset, 8);
	zc_put_le(bytes + 16, phdr->vaddr, 8);
	zc_put_le(bytes + 24, phdr->paddr, 8);
	zc_put_le(bytes + 32, phdr->filesz, 8);
	zc_put_le(bytes + 40, phdr->memsz, 8);
	zc_put_le(bytes + 48, phdr->align, 8);
}

/*
 * Reads a symbol from ZC_SYM_SIZE bytes.
 */
void
zc_elf_get_sym(
	const unsigned char *bytes,
	struct zc_elf_sym *sym)
{
	/* The fields follow in the order of the Elf64_Sym declaration. */
	sym->name = (uint32_t)zc_get_le(bytes + 0, 4);
	sym->info = bytes[4];
	sym->other = bytes[5];
	sym->shndx = (uint16_t)zc_get_le(bytes + 6, 2);
	sym->value = zc_get_le(bytes + 8, 8);
	sym->size = zc_get_le(bytes + 16, 8);
}

/*
 * Writes a symbol as ZC_SYM_SIZE bytes.
 */
void
zc_elf_put_sym(
	unsigned char *bytes,
	const struct zc_elf_sym *sym)
{
	/* The fields follow in the order of the Elf64_Sym declaration. */
	zc_put_le(bytes + 0, sym->name, 4);
	bytes[4] = sym->info;
	bytes[5] = sym->other;
	zc_put_le(bytes + 6, sym->shndx, 2);
	zc_put_le(bytes + 8, sym->value, 8);
	zc_put_le(bytes + 16, sym->size, 8);
}

/*
 * Reads a RELA entry from ZC_RELA_SIZE bytes into offset, symbol, type and addend.
 */
void
zc_elf_get_rela(
	const unsigned char *bytes,
	struct zc_obj_reloc *reloc)
{
	uint64_t info;

	/* Splits r_info: the symbol index is its high half, the type its low half. */
	info = zc_get_le(bytes + 8, 8);
	reloc->offset = zc_get_le(bytes + 0, 8);
	reloc->symbol = (uint32_t)(info >> 32);
	reloc->type = (uint32_t)(info & 0xffffffffU);

	/* The addend is signed: its 64 bits are the two's complement value. */
	reloc->addend = (int64_t)zc_get_le(bytes + 16, 8);
}

/*
 * Writes a RELA entry as ZC_RELA_SIZE bytes, r_info = symbol << 32 | type.
 */
void
zc_elf_put_rela(
	unsigned char *bytes,
	const struct zc_obj_reloc *reloc)
{
	uint64_t info;

	/* Joins the symbol index and the type into r_info. */
	info = ((uint64_t)reloc->symbol << 32) | (uint64_t)reloc->type;

	/* Stores the fields in the order of the Elf64_Rela declaration. */
	zc_put_le(bytes + 0, reloc->offset, 8);
	zc_put_le(bytes + 8, info, 8);
	zc_put_le(bytes + 16, (uint64_t)reloc->addend, 8);
}

/* Fills a new section's fields, with an empty data buffer and relocation list. */
static void
init_section(
	struct zc_obj_section *section,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	uint64_t entry_size)
{
	/* Records the header fields; an alignment of 0 means no constraint, which is 1. */
	section->name = name;
	section->type = type;
	section->flags = flags;
	section->align = align;
	if (align == 0)
		section->align = 1;
	section->entry_size = entry_size;
	section->link = 0;
	section->info = 0;
	section->size = 0;

	/* Starts without contents, relocations or group. */
	zc_buf_init(&section->data);
	zc_vec_init(&section->relocs, sizeof(struct zc_obj_reloc));
	section->group = ZC_OBJ_NONE;
}

/*
 * Fills form from the target's elf_class and big_endian.
 */
void
zc_elf_form_of(
	const struct zc_target *target,
	struct zc_elf_form *form)
{
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(form);

	ZC_STUB();
}

/*
 * Returns the size in a file of a file header: 52 or 64.
 */
unsigned
zc_elf_ehdr_size(
	const struct zc_elf_form *form)
{
	ZC_UNUSED_PARAMETER(form);

	ZC_STUB();
	return 0;
}

/*
 * Returns the size in a file of a section header: 40 or 64.
 */
unsigned
zc_elf_shdr_size(
	const struct zc_elf_form *form)
{
	ZC_UNUSED_PARAMETER(form);

	ZC_STUB();
	return 0;
}

/*
 * Returns the size in a file of a program header: 32 or 56.
 */
unsigned
zc_elf_phdr_size(
	const struct zc_elf_form *form)
{
	ZC_UNUSED_PARAMETER(form);

	ZC_STUB();
	return 0;
}

/*
 * Returns the size in a file of a symbol: 16 or 24.
 */
unsigned
zc_elf_sym_size(
	const struct zc_elf_form *form)
{
	ZC_UNUSED_PARAMETER(form);

	ZC_STUB();
	return 0;
}

/*
 * Returns the size in a file of a relocation entry: REL 8 or 16, RELA 12 or 24.
 */
unsigned
zc_elf_rel_size(
	const struct zc_elf_form *form,
	int with_addend)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(with_addend);

	ZC_STUB();
	return 0;
}

/*
 * Returns the size in a file of a dynamic entry: 8 or 16.
 */
unsigned
zc_elf_dyn_size(
	const struct zc_elf_form *form)
{
	ZC_UNUSED_PARAMETER(form);

	ZC_STUB();
	return 0;
}

/*
 * Reads a file header from zc_elf_ehdr_size(form) bytes; ELF32 fields are widened into the host structure.
 */
void
zc_elf_get_ehdr_form(
	const struct zc_elf_form *form,
	const unsigned char *bytes,
	struct zc_elf_ehdr *ehdr)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(ehdr);

	ZC_STUB();
}

/*
 * Writes a file header as zc_elf_ehdr_size(form) bytes.
 */
void
zc_elf_put_ehdr_form(
	const struct zc_elf_form *form,
	unsigned char *bytes,
	const struct zc_elf_ehdr *ehdr)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(ehdr);

	ZC_STUB();
}

/*
 * Reads a section header from zc_elf_shdr_size(form) bytes.
 */
void
zc_elf_get_shdr_form(
	const struct zc_elf_form *form,
	const unsigned char *bytes,
	struct zc_elf_shdr *shdr)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(shdr);

	ZC_STUB();
}

/*
 * Writes a section header as zc_elf_shdr_size(form) bytes.
 */
void
zc_elf_put_shdr_form(
	const struct zc_elf_form *form,
	unsigned char *bytes,
	const struct zc_elf_shdr *shdr)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(shdr);

	ZC_STUB();
}

/*
 * Reads a program header from zc_elf_phdr_size(form) bytes.
 */
void
zc_elf_get_phdr_form(
	const struct zc_elf_form *form,
	const unsigned char *bytes,
	struct zc_elf_phdr *phdr)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(phdr);

	ZC_STUB();
}

/*
 * Writes a program header as zc_elf_phdr_size(form) bytes.
 */
void
zc_elf_put_phdr_form(
	const struct zc_elf_form *form,
	unsigned char *bytes,
	const struct zc_elf_phdr *phdr)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(phdr);

	ZC_STUB();
}

/*
 * Reads a symbol from zc_elf_sym_size(form) bytes.
 */
void
zc_elf_get_sym_form(
	const struct zc_elf_form *form,
	const unsigned char *bytes,
	struct zc_elf_sym *sym)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(sym);

	ZC_STUB();
}

/*
 * Writes a symbol as zc_elf_sym_size(form) bytes.
 */
void
zc_elf_put_sym_form(
	const struct zc_elf_form *form,
	unsigned char *bytes,
	const struct zc_elf_sym *sym)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(sym);

	ZC_STUB();
}

/*
 * Reads a REL or RELA entry in the form into offset, symbol, type and addend.
 *
 * The addend is 0 for a REL entry (it lives in the section's data).
 */
void
zc_elf_get_rel_form(
	const struct zc_elf_form *form,
	const unsigned char *bytes,
	int with_addend,
	struct zc_obj_reloc *reloc)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(with_addend);
	ZC_UNUSED_PARAMETER(reloc);

	ZC_STUB();
}

/*
 * Writes a REL or RELA entry in the form; a REL entry carries no addend.
 */
void
zc_elf_put_rel_form(
	const struct zc_elf_form *form,
	unsigned char *bytes,
	int with_addend,
	const struct zc_obj_reloc *reloc)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(with_addend);
	ZC_UNUSED_PARAMETER(reloc);

	ZC_STUB();
}

/*
 * Reads a dynamic entry's tag (field 0) or value (field 1).
 */
uint64_t
zc_elf_get_dyn_word(
	const struct zc_elf_form *form,
	const unsigned char *bytes,
	unsigned field)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(field);

	ZC_STUB();
	return 0;
}

/*
 * Writes a dynamic entry.
 */
void
zc_elf_put_dyn(
	const struct zc_elf_form *form,
	unsigned char *bytes,
	int64_t tag,
	uint64_t value)
{
	ZC_UNUSED_PARAMETER(form);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(tag);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}

/*
 * Returns the width in bytes of the field a REL relocation of this machine patches, where its implicit
 * addend is stored; 0 when the type has no field or is unknown.
 */
unsigned
zc_elf_rel_field_size(
	uint16_t machine,
	uint32_t type)
{
	ZC_UNUSED_PARAMETER(machine);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether the addend stored in that field is sign-extended (PC-relative types): 1 or 0.
 */
int
zc_elf_rel_field_signed(
	uint16_t machine,
	uint32_t type)
{
	ZC_UNUSED_PARAMETER(machine);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}
