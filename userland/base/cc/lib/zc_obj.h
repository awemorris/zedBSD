/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The object model the assembler builds and the linker reads: sections,
 * symbols and RELA relocations, and the ELF64 relocatable writer and the
 * ELF reader (relocatable and shared objects).  Untrusted object bytes are
 * read with every offset and size checked first.
 */

#ifndef ZCC_LIB_ZC_OBJ_H
#define ZCC_LIB_ZC_OBJ_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"

#define ZC_OBJ_NONE	0xffffffffU	/* "no such section / symbol" */
#define ZC_OBJ_UNDEF	0U		/* section index of an undefined symbol (SHN_UNDEF) */
#define ZC_OBJ_ABS	0xfff1U		/* SHN_ABS */
#define ZC_OBJ_COMMON	0xfff2U		/* SHN_COMMON */

/*
 * One section of an object, input or output.
 */
struct zc_obj_section {
	const char *name;		/* arena */
	uint32_t type;			/* ZC_SHT_* */
	uint64_t flags;			/* ZC_SHF_* */
	uint64_t align;			/* power of two, >= 1 */
	uint64_t entry_size;		/* sh_entsize */
	uint32_t link;			/* sh_link as read (the writer computes its own, except for a section with SHF_LINK_ORDER, which keeps this index) */
	uint32_t info;			/* sh_info as read */
	struct zc_buf data;		/* contents; empty for ZC_SHT_NOBITS */
	uint64_t size;			/* data.length, or the NOBITS size */
	struct zc_vec relocs;		/* struct zc_obj_reloc applying to this section */
	uint32_t group;			/* index of the SHT_GROUP section holding it, or ZC_OBJ_NONE */
};

/*
 * One symbol.  Index 0 is the null symbol.
 */
struct zc_obj_symbol {
	const char *name;		/* arena; "" for none */
	uint64_t value;			/* section offset (ET_REL) or address (ET_DYN) */
	uint64_t size;
	unsigned char binding;		/* ZC_STB_* */
	unsigned char type;		/* ZC_STT_* */
	unsigned char visibility;	/* ZC_STV_* */
	unsigned char other;		/* st_other as read (the visibility is its low two bits); the writer takes bits 2..7 from here and the low two from visibility; 0 when added by the model */
	uint32_t section;		/* section index in this object, or ZC_OBJ_UNDEF / ZC_OBJ_ABS / ZC_OBJ_COMMON */
	int versioned;			/* an undefined entry of a shared object asks for a version of the name; 0 otherwise */
};

/*
 * One relocation with an explicit addend (RELA).
 */
struct zc_obj_reloc {
	uint64_t offset;		/* within the section */
	uint32_t type;			/* the machine's R_* number */
	uint32_t symbol;		/* symbol index; 0 for none */
	int64_t addend;
};

/*
 * A whole object: what as builds and writes, and what ld reads.
 */
struct zc_obj {
	const struct zc_target *target;
	uint16_t elf_type;		/* ZC_ET_REL or ZC_ET_DYN (read only) */
	uint32_t elf_flags;
	struct zc_vec sections;		/* struct zc_obj_section; index 0 is the null section */
	struct zc_vec symbols;		/* struct zc_obj_symbol; for ET_DYN, the .dynsym */
	const char *soname;		/* ET_DYN: DT_SONAME, or NULL */
	struct zc_arena arena;		/* names and other small data */
};

/*
 * Initializes an empty object for target (NULL until zc_elf_read fills it).
 *
 * Index 0 holds the null section (ZC_SHT_NULL, name "") and the null
 * symbol (name "", ZC_OBJ_UNDEF).  elf_type is ZC_ET_REL and elf_flags the
 * target's flags (0 without a target).
 */
void zc_obj_init(struct zc_obj *obj, const struct zc_target *target);

/*
 * Frees the sections' data and relocations, the arrays and the arena.
 */
void zc_obj_free(struct zc_obj *obj);

/*
 * Adds a section and returns its index.
 *
 * The name is copied into the arena; align 0 means 1, and an align that is
 * not a power of two is an internal error.  group starts as ZC_OBJ_NONE.
 * Duplicate names are allowed.
 */
uint32_t zc_obj_add_section(struct zc_obj *obj, const char *name, uint32_t type, uint64_t flags, uint64_t align, uint64_t entry_size);

/*
 * Returns the index of the first section named name, or ZC_OBJ_NONE.
 */
uint32_t zc_obj_find_section(const struct zc_obj *obj, const char *name);

/*
 * Adds a symbol with default visibility and returns its index.
 *
 * The name is copied into the arena; duplicates are not checked (the
 * assembler and the linker keep their own tables).
 */
uint32_t zc_obj_add_symbol(struct zc_obj *obj, const char *name, unsigned binding, unsigned type, uint32_t section, uint64_t value, uint64_t size);

/*
 * Returns the index of the first symbol (from 1) named name, or ZC_OBJ_NONE.
 */
uint32_t zc_obj_find_symbol(const struct zc_obj *obj, const char *name);

/*
 * Adds a relocation to a section's list.
 *
 * A section or symbol index out of range is an internal error.
 */
void zc_obj_add_reloc(struct zc_obj *obj, uint32_t section, uint64_t offset, uint32_t type, uint32_t symbol, int64_t addend);

/*
 * Returns the section at index; out of range is an internal error.
 */
struct zc_obj_section *zc_obj_section_at(const struct zc_obj *obj, uint32_t index);

/*
 * Returns the symbol at index; out of range is an internal error.
 */
struct zc_obj_symbol *zc_obj_symbol_at(const struct zc_obj *obj, uint32_t index);

/*
 * Writes the object as an ELF64 relocatable file appended to out.
 *
 * Locals are put first and relocation symbol numbers are renumbered
 * ([GABI] "Symbol Table": sh_info is the first non-local).  The writer
 * makes the .rela sections, .symtab, .strtab and .shstrtab itself, and an
 * empty .note.GNU-stack when the object has none.  An object holding a
 * section of type GROUP, SYMTAB, STRTAB, RELA or REL, a relocation outside
 * its section, a symbol section index out of range or ZC_SHN_LORESERVE
 * sections or more is an error.  The output is deterministic.  Returns 0,
 * or -1 after a diagnostic (out then holds a partial image to discard).
 */
int zc_elf_write_rel(const struct zc_obj *obj, struct zc_buf *out, struct zc_diag *diag);

/*
 * Reads an ELF64 relocatable or shared object into obj.
 *
 * obj was initialized with zc_obj_init(obj, NULL).  bytes is untrusted:
 * every offset and size is checked before use, and the function ends on
 * any input.  For ET_REL the sections keep the file's numbering, data is
 * copied, and symbols and relocations are read; for ET_DYN only .dynsym
 * and DT_SONAME are read.  expected, when not NULL, is the target the
 * object must be for.  name is used in messages.  Returns 0, or -1 after
 * one diagnostic (the caller frees obj).
 */
int zc_elf_read(const unsigned char *bytes, size_t size, const char *name, const struct zc_target *expected, struct zc_obj *obj, struct zc_diag *diag);

/* Maximum uncompressed size accepted by zc_inflate_zlib (256 MiB). */
#define ZC_INFLATE_MAX_SIZE	0x10000000U

/*
 * Decompresses a zlib stream (RFC 1950 / RFC 1951) into out, requiring the
 * output length to equal expected_size.  Returns 0, or -1 on any error.
 */
int zc_inflate_zlib(const unsigned char *src, size_t src_len, size_t expected_size, struct zc_buf *out);

/*
 * Decompresses every SHF_COMPRESSED section of obj that uses ELFCOMPRESS_ZLIB
 * in place, clearing SHF_COMPRESSED and reading implicit REL addends when the
 * target uses REL.  Other compression types are left untouched.  Returns 0, or
 * -1 after a diagnostic.
 */
int zc_elf_expand(struct zc_obj *obj, const char *name, struct zc_diag *diag);

#endif
