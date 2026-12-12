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

/*
 * Initializes an empty object for target (NULL until zc_elf_read fills it).
 */
void
zc_obj_init(
	struct zc_obj *obj,
	const struct zc_target *target)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(target);

	ZC_STUB();
}

/*
 * Frees the sections' data and relocations, the arrays and the arena.
 */
void
zc_obj_free(
	struct zc_obj *obj)
{
	ZC_UNUSED_PARAMETER(obj);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(flags);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(entry_size);

	ZC_STUB();
	return 0;
}

/*
 * Returns the index of the first section named name, or ZC_OBJ_NONE.
 */
uint32_t
zc_obj_find_section(
	const struct zc_obj *obj,
	const char *name)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(binding);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(section);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}

/*
 * Returns the index of the first symbol (from 1) named name, or ZC_OBJ_NONE.
 */
uint32_t
zc_obj_find_symbol(
	const struct zc_obj *obj,
	const char *name)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(section);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(addend);

	ZC_STUB();
}

/*
 * Returns the section at index; out of range is an internal error.
 */
struct zc_obj_section *
zc_obj_section_at(
	const struct zc_obj *obj,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the symbol at index; out of range is an internal error.
 */
struct zc_obj_symbol *
zc_obj_symbol_at(
	const struct zc_obj *obj,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Reads a file header from bytes, which has ZC_EHDR_SIZE readable bytes.
 */
void
zc_elf_get_ehdr(
	const unsigned char *bytes,
	struct zc_elf_ehdr *ehdr)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(ehdr);

	ZC_STUB();
}

/*
 * Writes a file header as ZC_EHDR_SIZE bytes.
 */
void
zc_elf_put_ehdr(
	unsigned char *bytes,
	const struct zc_elf_ehdr *ehdr)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(ehdr);

	ZC_STUB();
}

/*
 * Reads a section header from ZC_SHDR_SIZE bytes.
 */
void
zc_elf_get_shdr(
	const unsigned char *bytes,
	struct zc_elf_shdr *shdr)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(shdr);

	ZC_STUB();
}

/*
 * Writes a section header as ZC_SHDR_SIZE bytes.
 */
void
zc_elf_put_shdr(
	unsigned char *bytes,
	const struct zc_elf_shdr *shdr)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(shdr);

	ZC_STUB();
}

/*
 * Reads a program header from ZC_PHDR_SIZE bytes.
 */
void
zc_elf_get_phdr(
	const unsigned char *bytes,
	struct zc_elf_phdr *phdr)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(phdr);

	ZC_STUB();
}

/*
 * Writes a program header as ZC_PHDR_SIZE bytes.
 */
void
zc_elf_put_phdr(
	unsigned char *bytes,
	const struct zc_elf_phdr *phdr)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(phdr);

	ZC_STUB();
}

/*
 * Reads a symbol from ZC_SYM_SIZE bytes.
 */
void
zc_elf_get_sym(
	const unsigned char *bytes,
	struct zc_elf_sym *sym)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(sym);

	ZC_STUB();
}

/*
 * Writes a symbol as ZC_SYM_SIZE bytes.
 */
void
zc_elf_put_sym(
	unsigned char *bytes,
	const struct zc_elf_sym *sym)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(sym);

	ZC_STUB();
}

/*
 * Reads a RELA entry from ZC_RELA_SIZE bytes into offset, symbol, type and addend.
 */
void
zc_elf_get_rela(
	const unsigned char *bytes,
	struct zc_obj_reloc *reloc)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(reloc);

	ZC_STUB();
}

/*
 * Writes a RELA entry as ZC_RELA_SIZE bytes, r_info = symbol << 32 | type.
 */
void
zc_elf_put_rela(
	unsigned char *bytes,
	const struct zc_obj_reloc *reloc)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(reloc);

	ZC_STUB();
}
