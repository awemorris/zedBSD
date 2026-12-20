/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares a reader for ELF files held in memory.
 *
 * The reader never trusts its input: every offset, size and count of the
 * file is checked against the size of the buffer before it is used, so a
 * damaged or truncated file is refused instead of being followed out of
 * range.  It works for both ELF classes and both byte orders, whatever
 * the byte order of the host.  It only reads; the buffer stays the
 * caller's and is never changed.
 */

#ifndef USERLAND_BASE_COMMON_ELF_FILE_H
#define USERLAND_BASE_COMMON_ELF_FILE_H

#include <stddef.h>
#include <stdint.h>

/*
 * The classes of an ELF file, the values of e_ident[EI_CLASS].
 *
 * Values referenced: [GABI] the e_ident[EI_CLASS] table of the ELF Header
 * section (ELFCLASS32 and ELFCLASS64).
 */
#define ELF_FILE_CLASS32 1
#define ELF_FILE_CLASS64 2

/*
 * The byte orders of an ELF file, the values of e_ident[EI_DATA].
 *
 * Values referenced: [GABI] the e_ident[EI_DATA] table of the ELF Header
 * section (ELFDATA2LSB and ELFDATA2MSB).
 */
#define ELF_FILE_DATA2LSB 1
#define ELF_FILE_DATA2MSB 2

/*
 * The object file types, the values of e_type.
 *
 * Values referenced: [GABI] the e_type table of the ELF Header section.
 */
#define ELF_FILE_ET_NONE 0
#define ELF_FILE_ET_REL 1
#define ELF_FILE_ET_EXEC 2
#define ELF_FILE_ET_DYN 3
#define ELF_FILE_ET_CORE 4

/*
 * The machines the tools know by name, the values of e_machine.
 *
 * Values referenced: [GABI] the e_machine table of the ELF Header section
 * (EM_386, EM_68K, EM_PPC, EM_PPC64), [X64] the ELF Header section
 * (EM_X86_64), [AAELF64] the ELF Header section (EM_AARCH64) and
 * [RVPSABI] the ELF Header section (EM_RISCV).
 */
#define ELF_FILE_EM_386 3
#define ELF_FILE_EM_68K 4
#define ELF_FILE_EM_PPC 20
#define ELF_FILE_EM_PPC64 21
#define ELF_FILE_EM_X86_64 62
#define ELF_FILE_EM_AARCH64 183
#define ELF_FILE_EM_RISCV 243

/*
 * The escape values of the ELF header: a section count of 0 or a section
 * name table index of 0xffff means the real value is kept in section 0, and
 * a program header count of 0xffff means the real value is kept in the
 * sh_info of section 0.
 *
 * Values referenced: [GABI] the ELF Header section (e_shnum, e_shstrndx and
 * e_phnum, PN_XNUM) and the Sections section (section 0, SHN_XINDEX).
 */
#define ELF_FILE_PN_XNUM 0xffff

/*
 * The section types, the values of sh_type.
 *
 * Values referenced: [GABI] Figure 4-9 (Section Types, sh_type).
 */
#define ELF_FILE_SHT_NULL 0
#define ELF_FILE_SHT_PROGBITS 1
#define ELF_FILE_SHT_SYMTAB 2
#define ELF_FILE_SHT_STRTAB 3
#define ELF_FILE_SHT_RELA 4
#define ELF_FILE_SHT_HASH 5
#define ELF_FILE_SHT_DYNAMIC 6
#define ELF_FILE_SHT_NOTE 7
#define ELF_FILE_SHT_NOBITS 8
#define ELF_FILE_SHT_REL 9
#define ELF_FILE_SHT_SHLIB 10
#define ELF_FILE_SHT_DYNSYM 11
#define ELF_FILE_SHT_INIT_ARRAY 14
#define ELF_FILE_SHT_FINI_ARRAY 15
#define ELF_FILE_SHT_PREINIT_ARRAY 16
#define ELF_FILE_SHT_GROUP 17
#define ELF_FILE_SHT_SYMTAB_SHNDX 18

/*
 * The section attribute flags, the bits of sh_flags.
 *
 * Values referenced: [GABI] Figure 4-11 (Section Attribute Flags, sh_flags).
 */
#define ELF_FILE_SHF_WRITE 0x1
#define ELF_FILE_SHF_ALLOC 0x2
#define ELF_FILE_SHF_EXECINSTR 0x4
#define ELF_FILE_SHF_MERGE 0x10
#define ELF_FILE_SHF_STRINGS 0x20
#define ELF_FILE_SHF_INFO_LINK 0x40
#define ELF_FILE_SHF_LINK_ORDER 0x80
#define ELF_FILE_SHF_OS_NONCONFORMING 0x100
#define ELF_FILE_SHF_GROUP 0x200
#define ELF_FILE_SHF_TLS 0x400
#define ELF_FILE_SHF_COMPRESSED 0x800

/*
 * The special section indexes, the values of st_shndx and e_shstrndx.
 *
 * Values referenced: [GABI] the Sections section (Special Section Indexes:
 * SHN_UNDEF, SHN_LORESERVE, SHN_ABS, SHN_COMMON, SHN_XINDEX).
 */
#define ELF_FILE_SHN_UNDEF 0
#define ELF_FILE_SHN_LORESERVE 0xff00
#define ELF_FILE_SHN_ABS 0xfff1
#define ELF_FILE_SHN_COMMON 0xfff2
#define ELF_FILE_SHN_XINDEX 0xffff

/*
 * The symbol bindings, the high half of st_info.
 *
 * Values referenced: [GABI] Figure 4-19 (Symbol Binding).
 */
#define ELF_FILE_STB_LOCAL 0
#define ELF_FILE_STB_GLOBAL 1
#define ELF_FILE_STB_WEAK 2

/*
 * The symbol types, the low half of st_info.
 *
 * Values referenced: [GABI] Figure 4-20 (Symbol Types).
 */
#define ELF_FILE_STT_NOTYPE 0
#define ELF_FILE_STT_OBJECT 1
#define ELF_FILE_STT_FUNC 2
#define ELF_FILE_STT_SECTION 3
#define ELF_FILE_STT_FILE 4
#define ELF_FILE_STT_COMMON 5
#define ELF_FILE_STT_TLS 6

/*
 * The symbol visibilities, the low two bits of st_other.
 *
 * Values referenced: [GABI] Figure 4-21 (Symbol Visibility).
 */
#define ELF_FILE_STV_DEFAULT 0
#define ELF_FILE_STV_INTERNAL 1
#define ELF_FILE_STV_HIDDEN 2
#define ELF_FILE_STV_PROTECTED 3

/*
 * The segment types, the values of p_type.
 *
 * Values referenced: [GABI] Figure 5-2 (Segment Types, p_type).
 */
#define ELF_FILE_PT_NULL 0
#define ELF_FILE_PT_LOAD 1
#define ELF_FILE_PT_DYNAMIC 2
#define ELF_FILE_PT_INTERP 3
#define ELF_FILE_PT_NOTE 4
#define ELF_FILE_PT_SHLIB 5
#define ELF_FILE_PT_PHDR 6
#define ELF_FILE_PT_TLS 7

/*
 * The segment permission bits, the bits of p_flags.
 *
 * Values referenced: [GABI] Figure 5-3 (Segment Flag Bits, p_flags).
 */
#define ELF_FILE_PF_X 0x1
#define ELF_FILE_PF_W 0x2
#define ELF_FILE_PF_R 0x4

/*
 * The dynamic array tags, the values of d_tag.
 *
 * Values referenced: [GABI] Figure 5-10 (Dynamic Array Tags, d_tag).
 */
#define ELF_FILE_DT_NULL 0
#define ELF_FILE_DT_NEEDED 1
#define ELF_FILE_DT_PLTRELSZ 2
#define ELF_FILE_DT_PLTGOT 3
#define ELF_FILE_DT_HASH 4
#define ELF_FILE_DT_STRTAB 5
#define ELF_FILE_DT_SYMTAB 6
#define ELF_FILE_DT_RELA 7
#define ELF_FILE_DT_RELASZ 8
#define ELF_FILE_DT_RELAENT 9
#define ELF_FILE_DT_STRSZ 10
#define ELF_FILE_DT_SYMENT 11
#define ELF_FILE_DT_INIT 12
#define ELF_FILE_DT_FINI 13
#define ELF_FILE_DT_SONAME 14
#define ELF_FILE_DT_RPATH 15
#define ELF_FILE_DT_SYMBOLIC 16
#define ELF_FILE_DT_REL 17
#define ELF_FILE_DT_RELSZ 18
#define ELF_FILE_DT_RELENT 19
#define ELF_FILE_DT_PLTREL 20
#define ELF_FILE_DT_DEBUG 21
#define ELF_FILE_DT_TEXTREL 22
#define ELF_FILE_DT_JMPREL 23
#define ELF_FILE_DT_BIND_NOW 24
#define ELF_FILE_DT_INIT_ARRAY 25
#define ELF_FILE_DT_FINI_ARRAY 26
#define ELF_FILE_DT_INIT_ARRAYSZ 27
#define ELF_FILE_DT_FINI_ARRAYSZ 28
#define ELF_FILE_DT_RUNPATH 29
#define ELF_FILE_DT_FLAGS 30
#define ELF_FILE_DT_PREINIT_ARRAY 32
#define ELF_FILE_DT_PREINIT_ARRAYSZ 33

/*
 * The ELF header of an open file.  The addresses and offsets are widened to
 * 64 bits; the other fields keep the size they have in the file.
 *
 * The count fields (shnum, phnum) and shstrndx hold what the file says;
 * the escape values are resolved in struct elf_file (section_count,
 * segment_count) and by elf_file_section_name.
 */
struct elf_file_header {
	uint16_t type, machine;
	uint32_t version, flags;
	uint64_t entry, phoff, shoff;
	uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
	unsigned char osabi, abiversion;
};

/*
 * One section header of an open file.  Fields that are 32 bits in one class
 * and 64 bits in the other are widened to the larger.
 */
struct elf_file_section {
	uint32_t name, type;
	uint64_t flags, addr, offset, size;
	uint32_t link, info;
	uint64_t addralign, entsize;
};

/*
 * One program header of an open file.  Fields that are 32 bits in one class
 * and 64 bits in the other are widened to the larger.
 */
struct elf_file_segment {
	uint32_t type, flags;
	uint64_t offset, vaddr, paddr, filesz, memsz, align;
};

/*
 * One symbol of a symbol table, decoded.
 */
struct elf_file_symbol {
	uint32_t name;		/* offset in the linked string table */
	uint64_t value, size;
	unsigned char bind, type, visibility;
	uint32_t shndx;		/* SHN_XINDEX is resolved through SHT_SYMTAB_SHNDX when present */
};

/*
 * One relocation entry of a relocation table, decoded.
 */
struct elf_file_relocation {
	uint64_t offset;
	uint32_t type, symbol;
	int64_t addend;		/* 0 for SHT_REL */
	int has_addend;
};

/*
 * One ELF file read into memory: ELFCLASS32/64, ELFDATA2LSB/MSB.
 *
 * The data is the caller's and must stay unchanged and alive until
 * elf_file_close; the section and segment tables are copies owned by this
 * structure, so elf_file_close is what releases them.
 */
struct elf_file {
	const unsigned char *data;	/* the whole file, owned by the caller */
	size_t size;
	int is64;			/* 1 for ELFCLASS64 */
	int big_endian;			/* 1 for ELFDATA2MSB */
	struct elf_file_header header;	/* e_type .. e_shstrndx, as in the file */
	struct elf_file_section *sections;	/* e_shnum entries, malloc'd */
	size_t section_count;
	struct elf_file_segment *segments;	/* e_phnum entries, malloc'd */
	size_t segment_count;
	size_t *shndx_sections;		/* per section: its SHT_SYMTAB_SHNDX section, or (size_t)-1; malloc'd */
};

/*
 * Opens an ELF file held in memory.
 *
 * Returns 0 and fills file, or an error number and leaves file zeroed: EINVAL
 * when the data is not an ELF file or any offset, size or count of it lies
 * outside the data, ENOMEM when the tables cannot be allocated.  The data
 * of every section other than SHT_NOBITS and every segment must lie inside
 * the data.  When e_shnum is 0 and e_shoff is not, the section count is
 * the sh_size of section 0; when e_phnum is PN_XNUM, the segment count is
 * the sh_info of section 0.
 */
int elf_file_open(const unsigned char *data, size_t size, struct elf_file *file);

/*
 * Releases what elf_file_open allocated and zeroes file.
 *
 * It is harmless on a file that is already closed or never opened.
 */
void elf_file_close(struct elf_file *file);

/*
 * Returns the name of a section, read from the section name string table.
 *
 * It never returns NULL: the result is "" when the index is out of range, the
 * file has no usable string table, or the name lies outside it.  The
 * section name string table is e_shstrndx, or the sh_link of section 0 when
 * e_shstrndx is SHN_XINDEX.
 */
const char *elf_file_section_name(const struct elf_file *file, size_t index);

/*
 * Reads one symbol of a SHT_SYMTAB or SHT_DYNSYM section.
 *
 * Returns 0 and fills symbol, or EINVAL when the section is not a symbol
 * table, its entry size is smaller than a symbol, or the index is out of
 * range.  A shndx of SHN_XINDEX is replaced by the entry of the
 * SHT_SYMTAB_SHNDX section that links to this table when there is one, and
 * stays SHN_XINDEX when there is none; the symbol is refused with EINVAL when
 * that section has no entry for the index.  The resolved value is kept whole,
 * so it can be 0xff00 or more.
 */
int elf_file_symbol(const struct elf_file *file, size_t section, size_t index, struct elf_file_symbol *symbol);

/*
 * Reads one relocation of a SHT_REL or SHT_RELA section.
 *
 * Returns 0 and fills relocation, or EINVAL when the section is not a
 * relocation table, its entry size is smaller than an entry, or the index
 * is out of range.
 */
int elf_file_relocation(const struct elf_file *file, size_t section, size_t index, struct elf_file_relocation *relocation);

/*
 * Reads one entry of the dynamic array.
 *
 * The array is the PT_DYNAMIC segment, or the SHT_DYNAMIC section when
 * there is no segment.  Returns 0 and fills tag and value, or EINVAL when
 * the file has no dynamic array or the index is out of range.  The entries
 * are counted up to and including the first DT_NULL, so the terminator is
 * the last one returned; an array that has no DT_NULL ends with its last
 * whole entry.
 */
int elf_file_dynamic(const struct elf_file *file, size_t index, int64_t *tag, uint64_t *value);

/*
 * Returns the string at an offset of a string table section.
 *
 * Returns NULL when the section is not a SHT_STRTAB, the offset is outside
 * it, or the string is not terminated inside it.
 */
const char *elf_file_string(const struct elf_file *file, size_t string_section, uint64_t offset);

/*
 * Returns the load address of a section: LMA, p_paddr + (sh_addr - p_vaddr)
 * of the PT_LOAD that holds the section, else sh_addr.
 *
 * Only an allocated section (SHF_ALLOC) is looked up in the segments, and
 * it is held by a segment when its whole memory range lies in the memory
 * range (p_vaddr, p_memsz) of the segment; a section of size 0 must also
 * start before the end of the segment.  The first such segment wins.
 * Returns 0 when the index is out of range.
 */
uint64_t elf_file_section_load_address(const struct elf_file *file, size_t index);

/*
 * Returns the number of entries of a section: sh_size / sh_entsize.
 *
 * Returns 0 when the entry size is 0 or the section is out of range.
 */
size_t elf_file_entry_count(const struct elf_file *file, size_t section);

/*
 * Returns the number of entries of the dynamic array, the first DT_NULL
 * included; 0 when the file has no dynamic array.  An array that has no
 * DT_NULL counts all its whole entries.
 */
size_t elf_file_dynamic_count(const struct elf_file *file);

#endif
