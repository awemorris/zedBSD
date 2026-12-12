/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ELF reader for relocatable and shared objects.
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

ZC_STUB_STATIC static int check_range(size_t size, uint64_t offset, uint64_t length);
ZC_STUB_STATIC static const char *string_at(const unsigned char *bytes, uint64_t table_offset, uint64_t table_size, uint32_t offset);
ZC_STUB_STATIC static int read_section_headers(const unsigned char *bytes, size_t size, const struct zc_elf_ehdr *ehdr, struct zc_elf_shdr **headers, const char *name, struct zc_diag *diag);
ZC_STUB_STATIC static int read_relocatable(const unsigned char *bytes, size_t size, const struct zc_elf_ehdr *ehdr, const struct zc_elf_shdr *headers, const char *name, struct zc_obj *obj, struct zc_diag *diag);
ZC_STUB_STATIC static int read_symbols(const unsigned char *bytes, const struct zc_elf_shdr *headers, uint16_t shnum, uint32_t symtab, const char *name, struct zc_obj *obj, struct zc_diag *diag);
ZC_STUB_STATIC static int read_relocations(const unsigned char *bytes, const struct zc_elf_shdr *headers, uint16_t shnum, uint32_t rela, const char *name, struct zc_obj *obj, struct zc_diag *diag);
ZC_STUB_STATIC static int read_group(const unsigned char *bytes, const struct zc_elf_shdr *headers, uint16_t shnum, uint32_t group, const char *name, struct zc_obj *obj, struct zc_diag *diag);
ZC_STUB_STATIC static int read_shared(const unsigned char *bytes, size_t size, const struct zc_elf_shdr *headers, uint16_t shnum, const char *name, struct zc_obj *obj, struct zc_diag *diag);

/*
 * Reads an ELF64 relocatable or shared object into obj.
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
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(expected);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Tells whether offset + length <= size without overflow. */
ZC_STUB_STATIC static int
check_range(
	size_t size,
	uint64_t offset,
	uint64_t length)
{
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return 0;
}

/* Returns the NUL-terminated name inside the table, or NULL. */
ZC_STUB_STATIC static const char *
string_at(
	const unsigned char *bytes,
	uint64_t table_offset,
	uint64_t table_size,
	uint32_t offset)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(table_offset);
	ZC_UNUSED_PARAMETER(table_size);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return NULL;
}

/* Reads and checks the section headers: 0 or -1. */
ZC_STUB_STATIC static int
read_section_headers(
	const unsigned char *bytes,
	size_t size,
	const struct zc_elf_ehdr *ehdr,
	struct zc_elf_shdr **headers,
	const char *name,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(ehdr);
	ZC_UNUSED_PARAMETER(headers);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Reads the sections of an ET_REL: 0 or -1. */
ZC_STUB_STATIC static int
read_relocatable(
	const unsigned char *bytes,
	size_t size,
	const struct zc_elf_ehdr *ehdr,
	const struct zc_elf_shdr *headers,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(ehdr);
	ZC_UNUSED_PARAMETER(headers);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Reads the symbol table: 0 or -1. */
ZC_STUB_STATIC static int
read_symbols(
	const unsigned char *bytes,
	const struct zc_elf_shdr *headers,
	uint16_t shnum,
	uint32_t symtab,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(headers);
	ZC_UNUSED_PARAMETER(shnum);
	ZC_UNUSED_PARAMETER(symtab);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Reads one RELA section: 0 or -1. */
ZC_STUB_STATIC static int
read_relocations(
	const unsigned char *bytes,
	const struct zc_elf_shdr *headers,
	uint16_t shnum,
	uint32_t rela,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(headers);
	ZC_UNUSED_PARAMETER(shnum);
	ZC_UNUSED_PARAMETER(rela);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Reads one COMDAT group: 0 or -1. */
ZC_STUB_STATIC static int
read_group(
	const unsigned char *bytes,
	const struct zc_elf_shdr *headers,
	uint16_t shnum,
	uint32_t group,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(headers);
	ZC_UNUSED_PARAMETER(shnum);
	ZC_UNUSED_PARAMETER(group);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Reads the dynamic symbols and soname of an ET_DYN: 0 or -1. */
ZC_STUB_STATIC static int
read_shared(
	const unsigned char *bytes,
	size_t size,
	const struct zc_elf_shdr *headers,
	uint16_t shnum,
	const char *name,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(headers);
	ZC_UNUSED_PARAMETER(shnum);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}
