/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The elfdump tool: an ELF dump written from the generic ABI and the
 * psABIs' relocation tables alone, independently of the tools' own ELF
 * reader, so that the tests of the assembler and the linker check their
 * output against a second reading.  It includes none of the tools' headers
 * and reads every field byte by byte.  It reads both classes (ELF32 and
 * ELF64) in both data encodings (least and most significant byte first),
 * and both kinds of relocation section (SHT_REL and SHT_RELA).
 *
 * Usage: elfdump [-h] [-S] [-s] [-r] [-l] [-d] [-x NAME] FILE.  The output
 * has one line per item ("header ...", "section ...", "symbol ...",
 * "reloc ...", "segment ...", "dynamic ...", "hash ...", "hex ...").  The
 * file is untrusted: every offset and size is checked against the file
 * size, and a bad one ends the dump with "elfdump: bad <what>" and status 1.
 *
 * Without an option the tool prints -h -S -s -r -l -d.  The lines come in
 * a fixed order: the header, the sections, the symbol tables, the
 * relocation sections, the segments, the dynamic sections and hash tables,
 * the hex dump.  The line forms are:
 *
 *   header class=64 data=lsb version=1 type=REL machine=62 entry=0x0 flags=0x0 phnum=0 shnum=8 shstrndx=7
 *   header class=32 data=msb version=1 type=REL machine=20 entry=0x0 flags=0x0 phnum=0 shnum=8 shstrndx=7
 *   section <index> .text type=PROGBITS flags=AX addr=0x0 size=0x1a align=16 link=0 info=0 entsize=0
 *   symbol 5 "main" value=0x0 size=26 bind=GLOBAL type=FUNC vis=DEFAULT shndx=1
 *   dynsym 1 "foo" value=0x0 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=UNDEF
 *   reloc .rela.text offset=0x7 type=R_X86_64_PLT32(4) symbol="printf" addend=-4
 *   reloc .rel.text offset=0x7 type=R_386_PC32(2) symbol="printf"
 *   segment LOAD offset=0x0 vaddr=0x400000 paddr=0x400000 filesz=0x1c8 memsz=0x1c8 flags=R align=0x1000
 *   interp "/lib/ld.so"
 *   dynamic NEEDED "libc.so"
 *   hash nbucket=3 nchain=7
 *   hex .text 0000: 55 48 89 e5
 *
 * "symbol" lines come from a SHT_SYMTAB section and "dynsym" lines from a
 * SHT_DYNSYM section.  A "reloc" line of a SHT_REL section has no addend
 * field, because the entry holds none: the addend is stored in the bytes
 * the relocation patches, and -x shows those bytes.  The class decides the
 * field positions and sizes (the Elf32 and Elf64 structures of the generic
 * ABI differ in the order of the symbol and program header fields, not only
 * in their widths); the data encoding decides the byte order of every
 * multi-byte field, including the words of a SysV hash table.  A section flag or segment flag word that is zero is
 * written "0"; the letters of the known bits come first and unknown bits
 * follow as "+0x<mask>".  A relocation whose symbol is a section symbol
 * with no name shows the name of that section.  The section line leaves out
 * the file offset, so a test does not fix the layout of the file.
 *
 * The -d dump also checks the SysV hash table: every named symbol of the
 * linked symbol table must be found by the hash function of the generic ABI.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* The size in bytes of the ELF64 header (Elf64_Ehdr). */
#define ED_HEADER_SIZE 64

/* The size in bytes of the ELF32 header (Elf32_Ehdr). */
#define ED_HEADER_SIZE32 52

/* The size in bytes of one ELF32 section header (Elf32_Shdr). */
#define ED_SECTION_SIZE32 40

/* The size in bytes of one ELF32 program header (Elf32_Phdr). */
#define ED_PROGRAM_SIZE32 32

/* The size in bytes of one ELF32 symbol (Elf32_Sym). */
#define ED_SYMBOL_SIZE32 16

/* The size in bytes of one ELF32 relocation with an addend (Elf32_Rela). */
#define ED_RELA_SIZE32 12

/* The size in bytes of one ELF32 relocation without an addend (Elf32_Rel). */
#define ED_REL_SIZE32 8

/* The size in bytes of one ELF32 dynamic entry (Elf32_Dyn). */
#define ED_DYNAMIC_SIZE32 8

/* The class byte of a 32-bit file (ELFCLASS32). */
#define ED_ELFCLASS32 1

/* The class byte of a 64-bit file (ELFCLASS64). */
#define ED_ELFCLASS64 2

/* The data encoding byte of a file with the least significant byte first (ELFDATA2LSB). */
#define ED_ELFDATA2LSB 1

/* The data encoding byte of a file with the most significant byte first (ELFDATA2MSB). */
#define ED_ELFDATA2MSB 2

/* The size in bytes of one ELF64 section header (Elf64_Shdr). */
#define ED_SECTION_SIZE 64

/* The size in bytes of one ELF64 program header (Elf64_Phdr). */
#define ED_PROGRAM_SIZE 56

/* The size in bytes of one ELF64 symbol (Elf64_Sym). */
#define ED_SYMBOL_SIZE 24

/* The size in bytes of one ELF64 relocation with an addend (Elf64_Rela). */
#define ED_RELA_SIZE 24

/* The size in bytes of one ELF64 relocation without an addend (Elf64_Rel). */
#define ED_REL_SIZE 16

/* The size in bytes of one ELF64 dynamic entry (Elf64_Dyn). */
#define ED_DYNAMIC_SIZE 16

/* The largest file the tool reads, so a hostile size cannot exhaust memory. */
#define ED_MAX_FILE_SIZE 0x40000000UL

/* The section header index that means "no section" (SHN_UNDEF). */
#define ED_SHN_UNDEF 0

/* The first reserved section header index (SHN_LORESERVE). */
#define ED_SHN_LORESERVE 0xff00

/* The section header index of an absolute symbol (SHN_ABS). */
#define ED_SHN_ABS 0xfff1

/* The section header index of a common symbol (SHN_COMMON). */
#define ED_SHN_COMMON 0xfff2

/* The section header index that says the real index is in the extended table (SHN_XINDEX). */
#define ED_SHN_XINDEX 0xffff

/* The count that says the real number of program headers is in the first section header (PN_XNUM). */
#define ED_PN_XNUM 0xffff

/* The section type of the symbol table (SHT_SYMTAB). */
#define ED_SHT_SYMTAB 2

/* The section type of a string table (SHT_STRTAB). */
#define ED_SHT_STRTAB 3

/* The section type of relocations with addends (SHT_RELA). */
#define ED_SHT_RELA 4

/* The section type of the symbol hash table (SHT_HASH). */
#define ED_SHT_HASH 5

/* The section type of the dynamic linking information (SHT_DYNAMIC). */
#define ED_SHT_DYNAMIC 6

/* The section type of a section that takes no space in the file (SHT_NOBITS). */
#define ED_SHT_NOBITS 8

/* The section type of relocations without addends (SHT_REL). */
#define ED_SHT_REL 9

/* The section type of the dynamic symbol table (SHT_DYNSYM). */
#define ED_SHT_DYNSYM 11

/* The section type of the extended section index table (SHT_SYMTAB_SHNDX). */
#define ED_SHT_SYMTAB_SHNDX 18

/* The symbol type of a section symbol (STT_SECTION). */
#define ED_STT_SECTION 3

/* The segment type of the interpreter path (PT_INTERP). */
#define ED_PT_INTERP 3

/* The dynamic tag that ends the dynamic section (DT_NULL). */
#define ED_DT_NULL 0

/* The dynamic tag of a needed library name (DT_NEEDED). */
#define ED_DT_NEEDED 1

/* The dynamic tag of the shared object's own name (DT_SONAME). */
#define ED_DT_SONAME 14

/* The dynamic tag of the library search path (DT_RPATH). */
#define ED_DT_RPATH 15

/* The dynamic tag of the library search path that follows the environment (DT_RUNPATH). */
#define ED_DT_RUNPATH 29

/* The machine number of the Intel 80386 (EM_386). */
#define ED_EM_386 3

/* The machine number of the Motorola 68000 family (EM_68K). */
#define ED_EM_68K 4

/* The machine number of 32-bit PowerPC (EM_PPC). */
#define ED_EM_PPC 20

/* The machine number of 64-bit PowerPC (EM_PPC64). */
#define ED_EM_PPC64 21

/* The machine number of x86-64 (EM_X86_64). */
#define ED_EM_X86_64 62

/* The machine number of AArch64 (EM_AARCH64). */
#define ED_EM_AARCH64 183

/* The machine number of RISC-V (EM_RISCV). */
#define ED_EM_RISCV 243

/*
 * One number and the name the specifications give it.
 *
 * The tables of this type are searched linearly and end with an entry whose
 * name is NULL.
 */
struct name_entry {
	uint64_t value;
	const char *name;
};

/*
 * One bit of a flag word and the letter the dump shows for it.
 *
 * The tables of this type end with an entry whose letter is zero.
 */
struct flag_entry {
	uint64_t bit;
	char letter;
};

/*
 * The fields of the ELF header the dump needs, with the counts already
 * resolved through the extended-numbering rules.
 */
struct dump_header {
	uint64_t type;
	uint64_t machine;
	uint64_t entry;
	uint64_t program_offset;
	uint64_t section_offset;
	uint64_t flags;
	uint64_t program_count;
	uint64_t section_count;
	uint64_t name_index;
};

/*
 * One section header of the file under dump.
 *
 * The array of them lives as long as the program; its entries are read
 * once from the section header table.
 */
struct dump_section {
	uint64_t name;
	uint64_t type;
	uint64_t flags;
	uint64_t address;
	uint64_t offset;
	uint64_t size;
	uint64_t link;
	uint64_t info;
	uint64_t align;
	uint64_t entry_size;
};

/*
 * The sizes in bytes of the entries of one class of ELF file.
 *
 * Values referenced: [GABI] the Elf32 and Elf64 structure declarations of
 * the ELF Header, Sections, Symbol Table, Relocation, Program Header and
 * Dynamic Section chapters.
 */
struct class_layout {
	uint64_t header_size;
	uint64_t section_size;
	uint64_t program_size;
	uint64_t symbol_size;
	uint64_t rel_size;
	uint64_t rela_size;
	uint64_t dynamic_size;
	unsigned int word_size;
};

/*
 * One symbol of a symbol table, with the fields at the positions of the
 * class of the file.
 */
struct dump_symbol {
	uint64_t name;
	uint64_t value;
	uint64_t size;
	uint64_t info;
	uint64_t other;
	uint64_t shndx;
};

/*
 * One program header of the file under dump.
 */
struct dump_segment {
	uint64_t type;
	uint64_t flags;
	uint64_t offset;
	uint64_t vaddr;
	uint64_t paddr;
	uint64_t file_size;
	uint64_t memory_size;
	uint64_t align;
};

/*
 * What the command line asked for.
 *
 * Each flag is non-zero when the matching part is dumped; hex_name is the
 * section named by -x, or NULL.
 */
struct dump_options {
	int header;
	int sections;
	int symbols;
	int relocations;
	int segments;
	int dynamic;
	const char *hex_name;
	const char *path;
};

/*
 * The bytes of the file under dump.
 *
 * It is read once at the start and never changes; every reader below
 * checks its offsets against image_size.
 */
static unsigned char *image;

/* The number of bytes in image. */
static uint64_t image_size;

/* The ELF header of the file under dump, filled by parse_header. */
static struct dump_header header;

/* The sizes of the entries of the class of the file under dump, filled by parse_header. */
static struct class_layout layout;

/* Non-zero when the file under dump is a 64-bit (ELFCLASS64) file. */
static int file_is_64;

/* Non-zero when the file under dump has the most significant byte first (ELFDATA2MSB). */
static int file_is_msb;

/*
 * The section headers of the file under dump, section_count of them, or
 * NULL when the file has no section header table.
 */
static struct dump_section *sections;

/* The command line's choices, filled by parse_arguments. */
static struct dump_options options;

/*
 * The line being written.
 *
 * A line is kept here until it is complete and only then handed to the
 * standard output, so a damaged part found in the middle of a line leaves
 * the output with whole lines only.  The buffer grows as needed.
 */
static char *line_buffer;

/* The number of characters of the line being written. */
static size_t line_length;

/* The number of characters line_buffer has room for. */
static size_t line_capacity;

/*
 * The names of the section types.
 *
 * Values referenced: [GABI] Figure 4-9 (Section Types, sh_type).
 */
static const struct name_entry section_type_names[] = {
	{ 0, "NULL" },
	{ 1, "PROGBITS" },
	{ 2, "SYMTAB" },
	{ 3, "STRTAB" },
	{ 4, "RELA" },
	{ 5, "HASH" },
	{ 6, "DYNAMIC" },
	{ 7, "NOTE" },
	{ 8, "NOBITS" },
	{ 9, "REL" },
	{ 10, "SHLIB" },
	{ 11, "DYNSYM" },
	{ 14, "INIT_ARRAY" },
	{ 15, "FINI_ARRAY" },
	{ 16, "PREINIT_ARRAY" },
	{ 17, "GROUP" },
	{ 18, "SYMTAB_SHNDX" },
	{ 0, NULL }
};

/*
 * The letters of the section flag bits.
 *
 * Values referenced: [GABI] Figure 4-11 (Section Attribute Flags, sh_flags).
 */
static const struct flag_entry section_flag_letters[] = {
	{ 0x1, 'W' },
	{ 0x2, 'A' },
	{ 0x4, 'X' },
	{ 0x10, 'M' },
	{ 0x20, 'S' },
	{ 0x40, 'I' },
	{ 0x80, 'L' },
	{ 0x100, 'O' },
	{ 0x200, 'G' },
	{ 0x400, 'T' },
	{ 0x800, 'C' },
	{ 0, 0 }
};

/*
 * The letters of the segment flag bits.
 *
 * Values referenced: [GABI] Figure 5-3 (Segment Flag Bits, p_flags).
 */
static const struct flag_entry segment_flag_letters[] = {
	{ 0x4, 'R' },
	{ 0x2, 'W' },
	{ 0x1, 'X' },
	{ 0, 0 }
};

/*
 * The names of the object file types.
 *
 * Values referenced: [GABI] the e_type table of the ELF Header section.
 */
static const struct name_entry file_type_names[] = {
	{ 0, "NONE" },
	{ 1, "REL" },
	{ 2, "EXEC" },
	{ 3, "DYN" },
	{ 4, "CORE" },
	{ 0, NULL }
};

/*
 * The names of the symbol bindings.
 *
 * Values referenced: [GABI] Figure 4-19 (Symbol Binding).
 */
static const struct name_entry symbol_bind_names[] = {
	{ 0, "LOCAL" },
	{ 1, "GLOBAL" },
	{ 2, "WEAK" },
	{ 0, NULL }
};

/*
 * The names of the symbol types.
 *
 * Values referenced: [GABI] Figure 4-20 (Symbol Types).
 */
static const struct name_entry symbol_type_names[] = {
	{ 0, "NOTYPE" },
	{ 1, "OBJECT" },
	{ 2, "FUNC" },
	{ 3, "SECTION" },
	{ 4, "FILE" },
	{ 5, "COMMON" },
	{ 6, "TLS" },
	{ 0, NULL }
};

/*
 * The names of the symbol visibilities.
 *
 * Values referenced: [GABI] Figure 4-21 (Symbol Visibility).
 */
static const struct name_entry symbol_visibility_names[] = {
	{ 0, "DEFAULT" },
	{ 1, "INTERNAL" },
	{ 2, "HIDDEN" },
	{ 3, "PROTECTED" },
	{ 0, NULL }
};

/*
 * The names of the segment types.
 *
 * Values referenced: [GABI] Figure 5-2 (Segment Types, p_type).
 */
static const struct name_entry segment_type_names[] = {
	{ 0, "NULL" },
	{ 1, "LOAD" },
	{ 2, "DYNAMIC" },
	{ 3, "INTERP" },
	{ 4, "NOTE" },
	{ 5, "SHLIB" },
	{ 6, "PHDR" },
	{ 7, "TLS" },
	{ 0, NULL }
};

/*
 * The names of the dynamic section tags.
 *
 * Values referenced: [GABI] Figure 5-10 (Dynamic Array Tags, d_tag).
 */
static const struct name_entry dynamic_tag_names[] = {
	{ 0, "NULL" },
	{ 1, "NEEDED" },
	{ 2, "PLTRELSZ" },
	{ 3, "PLTGOT" },
	{ 4, "HASH" },
	{ 5, "STRTAB" },
	{ 6, "SYMTAB" },
	{ 7, "RELA" },
	{ 8, "RELASZ" },
	{ 9, "RELAENT" },
	{ 10, "STRSZ" },
	{ 11, "SYMENT" },
	{ 12, "INIT" },
	{ 13, "FINI" },
	{ 14, "SONAME" },
	{ 15, "RPATH" },
	{ 16, "SYMBOLIC" },
	{ 17, "REL" },
	{ 18, "RELSZ" },
	{ 19, "RELENT" },
	{ 20, "PLTREL" },
	{ 21, "DEBUG" },
	{ 22, "TEXTREL" },
	{ 23, "JMPREL" },
	{ 24, "BIND_NOW" },
	{ 25, "INIT_ARRAY" },
	{ 26, "FINI_ARRAY" },
	{ 27, "INIT_ARRAYSZ" },
	{ 28, "FINI_ARRAYSZ" },
	{ 29, "RUNPATH" },
	{ 30, "FLAGS" },
	{ 32, "PREINIT_ARRAY" },
	{ 33, "PREINIT_ARRAYSZ" },
	{ 34, "SYMTAB_SHNDX" },
	{ 0, NULL }
};

/*
 * The names of the x86-64 relocation types.
 *
 * Values referenced: [X64] Table 4.9 (Relocation Types) and Table 4.10
 * (Large Model Relocation Types).
 */
static const struct name_entry x86_64_relocation_names[] = {
	{ 0, "R_X86_64_NONE" },
	{ 1, "R_X86_64_64" },
	{ 2, "R_X86_64_PC32" },
	{ 3, "R_X86_64_GOT32" },
	{ 4, "R_X86_64_PLT32" },
	{ 5, "R_X86_64_COPY" },
	{ 6, "R_X86_64_GLOB_DAT" },
	{ 7, "R_X86_64_JUMP_SLOT" },
	{ 8, "R_X86_64_RELATIVE" },
	{ 9, "R_X86_64_GOTPCREL" },
	{ 10, "R_X86_64_32" },
	{ 11, "R_X86_64_32S" },
	{ 12, "R_X86_64_16" },
	{ 13, "R_X86_64_PC16" },
	{ 14, "R_X86_64_8" },
	{ 15, "R_X86_64_PC8" },
	{ 16, "R_X86_64_DTPMOD64" },
	{ 17, "R_X86_64_DTPOFF64" },
	{ 18, "R_X86_64_TPOFF64" },
	{ 19, "R_X86_64_TLSGD" },
	{ 20, "R_X86_64_TLSLD" },
	{ 21, "R_X86_64_DTPOFF32" },
	{ 22, "R_X86_64_GOTTPOFF" },
	{ 23, "R_X86_64_TPOFF32" },
	{ 24, "R_X86_64_PC64" },
	{ 25, "R_X86_64_GOTOFF64" },
	{ 26, "R_X86_64_GOTPC32" },
	{ 27, "R_X86_64_GOT64" },
	{ 28, "R_X86_64_GOTPCREL64" },
	{ 29, "R_X86_64_GOTPC64" },
	{ 31, "R_X86_64_PLTOFF64" },
	{ 32, "R_X86_64_SIZE32" },
	{ 33, "R_X86_64_SIZE64" },
	{ 34, "R_X86_64_GOTPC32_TLSDESC" },
	{ 35, "R_X86_64_TLSDESC_CALL" },
	{ 36, "R_X86_64_TLSDESC" },
	{ 37, "R_X86_64_IRELATIVE" },
	{ 38, "R_X86_64_RELATIVE64" },
	{ 41, "R_X86_64_GOTPCRELX" },
	{ 42, "R_X86_64_REX_GOTPCRELX" },
	{ 43, "R_X86_64_CODE_4_GOTPCRELX" },
	{ 44, "R_X86_64_CODE_4_GOTTPOFF" },
	{ 45, "R_X86_64_CODE_4_GOTPC32_TLSDESC" },
	{ 46, "R_X86_64_CODE_5_GOTPCRELX" },
	{ 47, "R_X86_64_CODE_5_GOTTPOFF" },
	{ 48, "R_X86_64_CODE_5_GOTPC32_TLSDESC" },
	{ 49, "R_X86_64_CODE_6_GOTPCRELX" },
	{ 50, "R_X86_64_CODE_6_GOTTPOFF" },
	{ 51, "R_X86_64_CODE_6_GOTPC32_TLSDESC" },
	{ 0, NULL }
};

/*
 * The names of the AArch64 relocation types.
 *
 * Values referenced: [AAELF64] the relocation tables of the static and
 * dynamic relocations (the ELF Code column).
 */
static const struct name_entry aarch64_relocation_names[] = {
	{ 0, "R_AARCH64_NONE" },
	{ 257, "R_AARCH64_ABS64" },
	{ 258, "R_AARCH64_ABS32" },
	{ 259, "R_AARCH64_ABS16" },
	{ 260, "R_AARCH64_PREL64" },
	{ 261, "R_AARCH64_PREL32" },
	{ 262, "R_AARCH64_PREL16" },
	{ 263, "R_AARCH64_MOVW_UABS_G0" },
	{ 264, "R_AARCH64_MOVW_UABS_G0_NC" },
	{ 265, "R_AARCH64_MOVW_UABS_G1" },
	{ 266, "R_AARCH64_MOVW_UABS_G1_NC" },
	{ 267, "R_AARCH64_MOVW_UABS_G2" },
	{ 268, "R_AARCH64_MOVW_UABS_G2_NC" },
	{ 269, "R_AARCH64_MOVW_UABS_G3" },
	{ 270, "R_AARCH64_MOVW_SABS_G0" },
	{ 271, "R_AARCH64_MOVW_SABS_G1" },
	{ 272, "R_AARCH64_MOVW_SABS_G2" },
	{ 273, "R_AARCH64_LD_PREL_LO19" },
	{ 274, "R_AARCH64_ADR_PREL_LO21" },
	{ 275, "R_AARCH64_ADR_PREL_PG_HI21" },
	{ 276, "R_AARCH64_ADR_PREL_PG_HI21_NC" },
	{ 277, "R_AARCH64_ADD_ABS_LO12_NC" },
	{ 278, "R_AARCH64_LDST8_ABS_LO12_NC" },
	{ 279, "R_AARCH64_TSTBR14" },
	{ 280, "R_AARCH64_CONDBR19" },
	{ 282, "R_AARCH64_JUMP26" },
	{ 283, "R_AARCH64_CALL26" },
	{ 284, "R_AARCH64_LDST16_ABS_LO12_NC" },
	{ 285, "R_AARCH64_LDST32_ABS_LO12_NC" },
	{ 286, "R_AARCH64_LDST64_ABS_LO12_NC" },
	{ 287, "R_AARCH64_MOVW_PREL_G0" },
	{ 288, "R_AARCH64_MOVW_PREL_G0_NC" },
	{ 289, "R_AARCH64_MOVW_PREL_G1" },
	{ 290, "R_AARCH64_MOVW_PREL_G1_NC" },
	{ 291, "R_AARCH64_MOVW_PREL_G2" },
	{ 292, "R_AARCH64_MOVW_PREL_G2_NC" },
	{ 293, "R_AARCH64_MOVW_PREL_G3" },
	{ 299, "R_AARCH64_LDST128_ABS_LO12_NC" },
	{ 300, "R_AARCH64_MOVW_GOTOFF_G0" },
	{ 301, "R_AARCH64_MOVW_GOTOFF_G0_NC" },
	{ 302, "R_AARCH64_MOVW_GOTOFF_G1" },
	{ 303, "R_AARCH64_MOVW_GOTOFF_G1_NC" },
	{ 304, "R_AARCH64_MOVW_GOTOFF_G2" },
	{ 305, "R_AARCH64_MOVW_GOTOFF_G2_NC" },
	{ 306, "R_AARCH64_MOVW_GOTOFF_G3" },
	{ 307, "R_AARCH64_GOTREL64" },
	{ 308, "R_AARCH64_GOTREL32" },
	{ 309, "R_AARCH64_GOT_LD_PREL19" },
	{ 310, "R_AARCH64_LD64_GOTOFF_LO15" },
	{ 311, "R_AARCH64_ADR_GOT_PAGE" },
	{ 312, "R_AARCH64_LD64_GOT_LO12_NC" },
	{ 313, "R_AARCH64_LD64_GOTPAGE_LO15" },
	{ 314, "R_AARCH64_PLT32" },
	{ 315, "R_AARCH64_GOTPCREL32" },
	{ 316, "R_AARCH64_PATCHINST" },
	{ 317, "R_AARCH64_FUNCINIT64" },
	{ 512, "R_AARCH64_TLSGD_ADR_PREL21" },
	{ 513, "R_AARCH64_TLSGD_ADR_PAGE21" },
	{ 514, "R_AARCH64_TLSGD_ADD_LO12_NC" },
	{ 515, "R_AARCH64_TLSGD_MOVW_G1" },
	{ 516, "R_AARCH64_TLSGD_MOVW_G0_NC" },
	{ 517, "R_AARCH64_TLSLD_ADR_PREL21" },
	{ 518, "R_AARCH64_TLSLD_ADR_PAGE21" },
	{ 519, "R_AARCH64_TLSLD_ADD_LO12_NC" },
	{ 520, "R_AARCH64_TLSLD_MOVW_G1" },
	{ 521, "R_AARCH64_TLSLD_MOVW_G0_NC" },
	{ 522, "R_AARCH64_TLSLD_LD_PREL19" },
	{ 523, "R_AARCH64_TLSLD_MOVW_DTPREL_G2" },
	{ 524, "R_AARCH64_TLSLD_MOVW_DTPREL_G1" },
	{ 525, "R_AARCH64_TLSLD_MOVW_DTPREL_G1_NC" },
	{ 526, "R_AARCH64_TLSLD_MOVW_DTPREL_G0" },
	{ 527, "R_AARCH64_TLSLD_MOVW_DTPREL_G0_NC" },
	{ 528, "R_AARCH64_TLSLD_ADD_DTPREL_HI12" },
	{ 529, "R_AARCH64_TLSLD_ADD_DTPREL_LO12" },
	{ 530, "R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC" },
	{ 531, "R_AARCH64_TLSLD_LDST8_DTPREL_LO12" },
	{ 532, "R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC" },
	{ 533, "R_AARCH64_TLSLD_LDST16_DTPREL_LO12" },
	{ 534, "R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC" },
	{ 535, "R_AARCH64_TLSLD_LDST32_DTPREL_LO12" },
	{ 536, "R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC" },
	{ 537, "R_AARCH64_TLSLD_LDST64_DTPREL_LO12" },
	{ 538, "R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC" },
	{ 539, "R_AARCH64_TLSIE_MOVW_GOTTPREL_G1" },
	{ 540, "R_AARCH64_TLSIE_MOVW_GOTTPREL_G0_NC" },
	{ 541, "R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21" },
	{ 542, "R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC" },
	{ 543, "R_AARCH64_TLSIE_LD_GOTTPREL_PREL19" },
	{ 544, "R_AARCH64_TLSLE_MOVW_TPREL_G2" },
	{ 545, "R_AARCH64_TLSLE_MOVW_TPREL_G1" },
	{ 546, "R_AARCH64_TLSLE_MOVW_TPREL_G1_NC" },
	{ 547, "R_AARCH64_TLSLE_MOVW_TPREL_G0" },
	{ 548, "R_AARCH64_TLSLE_MOVW_TPREL_G0_NC" },
	{ 549, "R_AARCH64_TLSLE_ADD_TPREL_HI12" },
	{ 550, "R_AARCH64_TLSLE_ADD_TPREL_LO12" },
	{ 551, "R_AARCH64_TLSLE_ADD_TPREL_LO12_NC" },
	{ 552, "R_AARCH64_TLSLE_LDST8_TPREL_LO12" },
	{ 553, "R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC" },
	{ 554, "R_AARCH64_TLSLE_LDST16_TPREL_LO12" },
	{ 555, "R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC" },
	{ 556, "R_AARCH64_TLSLE_LDST32_TPREL_LO12" },
	{ 557, "R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC" },
	{ 558, "R_AARCH64_TLSLE_LDST64_TPREL_LO12" },
	{ 559, "R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC" },
	{ 560, "R_AARCH64_TLSDESC_LD_PREL19" },
	{ 561, "R_AARCH64_TLSDESC_ADR_PREL21" },
	{ 562, "R_AARCH64_TLSDESC_ADR_PAGE21" },
	{ 563, "R_AARCH64_TLSDESC_LD64_LO12" },
	{ 564, "R_AARCH64_TLSDESC_ADD_LO12" },
	{ 565, "R_AARCH64_TLSDESC_OFF_G1" },
	{ 566, "R_AARCH64_TLSDESC_OFF_G0_NC" },
	{ 567, "R_AARCH64_TLSDESC_LDR" },
	{ 568, "R_AARCH64_TLSDESC_ADD" },
	{ 569, "R_AARCH64_TLSDESC_CALL" },
	{ 570, "R_AARCH64_TLSLE_LDST128_TPREL_LO12" },
	{ 571, "R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC" },
	{ 572, "R_AARCH64_TLSLD_LDST128_DTPREL_LO12" },
	{ 573, "R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC" },
	{ 580, "R_AARCH64_AUTH_ABS64" },
	{ 581, "R_AARCH64_AUTH_MOVW_GOTOFF_G0" },
	{ 582, "R_AARCH64_AUTH_MOVW_GOTOFF_G0_NC" },
	{ 583, "R_AARCH64_AUTH_MOVW_GOTOFF_G1" },
	{ 584, "R_AARCH64_AUTH_MOVW_GOTOFF_G1_NC" },
	{ 585, "R_AARCH64_AUTH_MOVW_GOTOFF_G2" },
	{ 586, "R_AARCH64_AUTH_MOVW_GOTOFF_G2_NC" },
	{ 587, "R_AARCH64_AUTH_MOVW_GOTOFF_G3" },
	{ 588, "R_AARCH64_AUTH_GOT_LD_PREL19" },
	{ 589, "R_AARCH64_AUTH_LD64_GOTOFF_LO15" },
	{ 590, "R_AARCH64_AUTH_ADR_GOT_PAGE" },
	{ 591, "R_AARCH64_AUTH_LD64_GOT_LO12_NC" },
	{ 592, "R_AARCH64_AUTH_LD64_GOTPAGE_LO15" },
	{ 593, "R_AARCH64_AUTH_GOT_ADD_LO12_NC" },
	{ 594, "R_AARCH64_AUTH_GOT_ADR_PREL_LO21" },
	{ 595, "R_AARCH64_AUTH_TLSDESC_ADR_PAGE21" },
	{ 596, "R_AARCH64_AUTH_TLSDESC_LD64_LO12" },
	{ 597, "R_AARCH64_AUTH_TLSDESC_ADD_LO12" },
	{ 598, "R_AARCH64_AUTH_TLSDESC_CALL" },
	{ 1024, "R_AARCH64_COPY" },
	{ 1025, "R_AARCH64_GLOB_DAT" },
	{ 1026, "R_AARCH64_JUMP_SLOT" },
	{ 1027, "R_AARCH64_RELATIVE" },
	{ 1028, "R_AARCH64_TLS_IMPDEF1" },
	{ 1029, "R_AARCH64_TLS_IMPDEF2" },
	{ 1030, "R_AARCH64_TLS_TPREL" },
	{ 1031, "R_AARCH64_TLSDESC" },
	{ 1032, "R_AARCH64_IRELATIVE" },
	{ 1041, "R_AARCH64_AUTH_RELATIVE" },
	{ 1042, "R_AARCH64_AUTH_GLOB_DAT" },
	{ 1043, "R_AARCH64_AUTH_TLSDESC" },
	{ 1044, "R_AARCH64_AUTH_IRELATIVE" },
	{ 0, NULL }
};

/*
 * The names of the RISC-V relocation types.
 *
 * Values referenced: [RVPSABI] the relocation table (Enum column).
 */
static const struct name_entry riscv_relocation_names[] = {
	{ 0, "R_RISCV_NONE" },
	{ 1, "R_RISCV_32" },
	{ 2, "R_RISCV_64" },
	{ 3, "R_RISCV_RELATIVE" },
	{ 4, "R_RISCV_COPY" },
	{ 5, "R_RISCV_JUMP_SLOT" },
	{ 6, "R_RISCV_TLS_DTPMOD32" },
	{ 7, "R_RISCV_TLS_DTPMOD64" },
	{ 8, "R_RISCV_TLS_DTPREL32" },
	{ 9, "R_RISCV_TLS_DTPREL64" },
	{ 10, "R_RISCV_TLS_TPREL32" },
	{ 11, "R_RISCV_TLS_TPREL64" },
	{ 16, "R_RISCV_BRANCH" },
	{ 17, "R_RISCV_JAL" },
	{ 18, "R_RISCV_CALL" },
	{ 19, "R_RISCV_CALL_PLT" },
	{ 20, "R_RISCV_GOT_HI20" },
	{ 21, "R_RISCV_TLS_GOT_HI20" },
	{ 22, "R_RISCV_TLS_GD_HI20" },
	{ 23, "R_RISCV_PCREL_HI20" },
	{ 24, "R_RISCV_PCREL_LO12_I" },
	{ 25, "R_RISCV_PCREL_LO12_S" },
	{ 26, "R_RISCV_HI20" },
	{ 27, "R_RISCV_LO12_I" },
	{ 28, "R_RISCV_LO12_S" },
	{ 29, "R_RISCV_TPREL_HI20" },
	{ 30, "R_RISCV_TPREL_LO12_I" },
	{ 31, "R_RISCV_TPREL_LO12_S" },
	{ 32, "R_RISCV_TPREL_ADD" },
	{ 33, "R_RISCV_ADD8" },
	{ 34, "R_RISCV_ADD16" },
	{ 35, "R_RISCV_ADD32" },
	{ 36, "R_RISCV_ADD64" },
	{ 37, "R_RISCV_SUB8" },
	{ 38, "R_RISCV_SUB16" },
	{ 39, "R_RISCV_SUB32" },
	{ 40, "R_RISCV_SUB64" },
	{ 43, "R_RISCV_ALIGN" },
	{ 44, "R_RISCV_RVC_BRANCH" },
	{ 45, "R_RISCV_RVC_JUMP" },
	{ 46, "R_RISCV_RVC_LUI" },
	{ 51, "R_RISCV_RELAX" },
	{ 52, "R_RISCV_SUB6" },
	{ 53, "R_RISCV_SET6" },
	{ 54, "R_RISCV_SET8" },
	{ 55, "R_RISCV_SET16" },
	{ 56, "R_RISCV_SET32" },
	{ 57, "R_RISCV_32_PCREL" },
	{ 58, "R_RISCV_IRELATIVE" },
	{ 0, NULL }
};

/*
 * The names of the Intel386 relocation types.
 *
 * Values referenced: [I386ABI] Table 3.6 (Relocation Types).
 */
static const struct name_entry i386_relocation_names[] = {
	{ 0, "R_386_NONE" },
	{ 1, "R_386_32" },
	{ 2, "R_386_PC32" },
	{ 3, "R_386_GOT32" },
	{ 4, "R_386_PLT32" },
	{ 5, "R_386_COPY" },
	{ 6, "R_386_GLOB_DAT" },
	{ 7, "R_386_JUMP_SLOT" },
	{ 8, "R_386_RELATIVE" },
	{ 9, "R_386_GOTOFF" },
	{ 10, "R_386_GOTPC" },
	{ 14, "R_386_TLS_TPOFF" },
	{ 15, "R_386_TLS_IE" },
	{ 16, "R_386_TLS_GOTIE" },
	{ 17, "R_386_TLS_LE" },
	{ 18, "R_386_TLS_GD" },
	{ 19, "R_386_TLS_LDM" },
	{ 20, "R_386_16" },
	{ 21, "R_386_PC16" },
	{ 22, "R_386_8" },
	{ 23, "R_386_PC8" },
	{ 24, "R_386_TLS_GD_32" },
	{ 25, "R_386_TLS_GD_PUSH" },
	{ 26, "R_386_TLS_GD_CALL" },
	{ 27, "R_386_TLS_GD_POP" },
	{ 28, "R_386_TLS_LDM_32" },
	{ 29, "R_386_TLS_LDM_PUSH" },
	{ 30, "R_386_TLS_LDM_CALL" },
	{ 31, "R_386_TLS_LDM_POP" },
	{ 32, "R_386_TLS_LDO_32" },
	{ 33, "R_386_TLS_IE_32" },
	{ 34, "R_386_TLS_LE_32" },
	{ 35, "R_386_TLS_DTPMOD32" },
	{ 36, "R_386_TLS_DTPOFF32" },
	{ 37, "R_386_TLS_TPOFF32" },
	{ 38, "R_386_SIZE32" },
	{ 39, "R_386_TLS_GOTDESC" },
	{ 40, "R_386_TLS_DESC_CALL" },
	{ 41, "R_386_TLS_DESC" },
	{ 42, "R_386_IRELATIVE" },
	{ 0, NULL }
};

/*
 * The names of the 32-bit PowerPC relocation types.
 *
 * Values referenced: [PPCABI] Table 4-8 (Relocation Types) and [PPC32ABI] Table 4-9 (REL16 and its halves, 249..252).
 */
static const struct name_entry ppc_relocation_names[] = {
	{ 0, "R_PPC_NONE" },
	{ 1, "R_PPC_ADDR32" },
	{ 2, "R_PPC_ADDR24" },
	{ 3, "R_PPC_ADDR16" },
	{ 4, "R_PPC_ADDR16_LO" },
	{ 5, "R_PPC_ADDR16_HI" },
	{ 6, "R_PPC_ADDR16_HA" },
	{ 7, "R_PPC_ADDR14" },
	{ 8, "R_PPC_ADDR14_BRTAKEN" },
	{ 9, "R_PPC_ADDR14_BRNTAKEN" },
	{ 10, "R_PPC_REL24" },
	{ 11, "R_PPC_REL14" },
	{ 12, "R_PPC_REL14_BRTAKEN" },
	{ 13, "R_PPC_REL14_BRNTAKEN" },
	{ 14, "R_PPC_GOT16" },
	{ 15, "R_PPC_GOT16_LO" },
	{ 16, "R_PPC_GOT16_HI" },
	{ 17, "R_PPC_GOT16_HA" },
	{ 18, "R_PPC_PLTREL24" },
	{ 19, "R_PPC_COPY" },
	{ 20, "R_PPC_GLOB_DAT" },
	{ 21, "R_PPC_JMP_SLOT" },
	{ 22, "R_PPC_RELATIVE" },
	{ 23, "R_PPC_LOCAL24PC" },
	{ 24, "R_PPC_UADDR32" },
	{ 25, "R_PPC_UADDR16" },
	{ 26, "R_PPC_REL32" },
	{ 27, "R_PPC_PLT32" },
	{ 28, "R_PPC_PLTREL32" },
	{ 29, "R_PPC_PLT16_LO" },
	{ 30, "R_PPC_PLT16_HI" },
	{ 31, "R_PPC_PLT16_HA" },
	{ 32, "R_PPC_SDAREL16" },
	{ 33, "R_PPC_SECTOFF" },
	{ 34, "R_PPC_SECTOFF_LO" },
	{ 35, "R_PPC_SECTOFF_HI" },
	{ 36, "R_PPC_SECTOFF_HA" },
	{ 37, "R_PPC_ADDR30" },
	{ 249, "R_PPC_REL16" },
	{ 250, "R_PPC_REL16_LO" },
	{ 251, "R_PPC_REL16_HI" },
	{ 252, "R_PPC_REL16_HA" },
	{ 0, NULL }
};

/*
 * The names of the 64-bit PowerPC (ELFv2) relocation types.
 *
 * Values referenced: [ELFV2] 3.5.3 Table 3.2 (Relocation Table).
 */
static const struct name_entry ppc64_relocation_names[] = {
	{ 0, "R_PPC64_NONE" },
	{ 1, "R_PPC64_ADDR32" },
	{ 2, "R_PPC64_ADDR24" },
	{ 3, "R_PPC64_ADDR16" },
	{ 4, "R_PPC64_ADDR16_LO" },
	{ 5, "R_PPC64_ADDR16_HI" },
	{ 6, "R_PPC64_ADDR16_HA" },
	{ 7, "R_PPC64_ADDR14" },
	{ 10, "R_PPC64_REL24" },
	{ 11, "R_PPC64_REL14" },
	{ 14, "R_PPC64_GOT16" },
	{ 15, "R_PPC64_GOT16_LO" },
	{ 16, "R_PPC64_GOT16_HI" },
	{ 17, "R_PPC64_GOT16_HA" },
	{ 19, "R_PPC64_COPY" },
	{ 20, "R_PPC64_GLOB_DAT" },
	{ 21, "R_PPC64_JMP_SLOT" },
	{ 22, "R_PPC64_RELATIVE" },
	{ 24, "R_PPC64_UADDR32" },
	{ 25, "R_PPC64_UADDR16" },
	{ 26, "R_PPC64_REL32" },
	{ 27, "R_PPC64_PLT32" },
	{ 28, "R_PPC64_PLTREL32" },
	{ 29, "R_PPC64_PLT16_LO" },
	{ 30, "R_PPC64_PLT16_HI" },
	{ 31, "R_PPC64_PLT16_HA" },
	{ 33, "R_PPC64_SECTOFF" },
	{ 34, "R_PPC64_SECTOFF_LO" },
	{ 35, "R_PPC64_SECTOFF_HI" },
	{ 36, "R_PPC64_SECTOFF_HA" },
	{ 37, "R_PPC64_REL30" },
	{ 38, "R_PPC64_ADDR64" },
	{ 39, "R_PPC64_ADDR16_HIGHER" },
	{ 40, "R_PPC64_ADDR16_HIGHERA" },
	{ 41, "R_PPC64_ADDR16_HIGHEST" },
	{ 42, "R_PPC64_ADDR16_HIGHESTA" },
	{ 43, "R_PPC64_UADDR64" },
	{ 44, "R_PPC64_REL64" },
	{ 45, "R_PPC64_PLT64" },
	{ 46, "R_PPC64_PLTREL64" },
	{ 47, "R_PPC64_TOC16" },
	{ 48, "R_PPC64_TOC16_LO" },
	{ 49, "R_PPC64_TOC16_HI" },
	{ 50, "R_PPC64_TOC16_HA" },
	{ 51, "R_PPC64_TOC" },
	{ 52, "R_PPC64_PLTGOT16" },
	{ 53, "R_PPC64_PLTGOT16_LO" },
	{ 54, "R_PPC64_PLTGOT16_HI" },
	{ 55, "R_PPC64_PLTGOT16_HA" },
	{ 56, "R_PPC64_ADDR16_DS" },
	{ 57, "R_PPC64_ADDR16_LO_DS" },
	{ 58, "R_PPC64_GOT16_DS" },
	{ 59, "R_PPC64_GOT16_LO_DS" },
	{ 60, "R_PPC64_PLT16_LO_DS" },
	{ 61, "R_PPC64_SECTOFF_DS" },
	{ 62, "R_PPC64_SECTOFF_LO_DS" },
	{ 63, "R_PPC64_TOC16_DS" },
	{ 64, "R_PPC64_TOC16_LO_DS" },
	{ 65, "R_PPC64_PLTGOT16_DS" },
	{ 66, "R_PPC64_PLTGOT16_LO_DS" },
	{ 67, "R_PPC64_TLS" },
	{ 68, "R_PPC64_DTPMOD64" },
	{ 69, "R_PPC64_TPREL16" },
	{ 70, "R_PPC64_TPREL16_LO" },
	{ 71, "R_PPC64_TPREL16_HI" },
	{ 72, "R_PPC64_TPREL16_HA" },
	{ 73, "R_PPC64_TPREL64" },
	{ 74, "R_PPC64_DTPREL16" },
	{ 75, "R_PPC64_DTPREL16_LO" },
	{ 76, "R_PPC64_DTPREL16_HI" },
	{ 77, "R_PPC64_DTPREL16_HA" },
	{ 78, "R_PPC64_DTPREL64" },
	{ 79, "R_PPC64_GOT_TLSGD16" },
	{ 80, "R_PPC64_GOT_TLSGD16_LO" },
	{ 81, "R_PPC64_GOT_TLSGD16_HI" },
	{ 82, "R_PPC64_GOT_TLSGD16_HA" },
	{ 83, "R_PPC64_GOT_TLSLD16" },
	{ 84, "R_PPC64_GOT_TLSLD16_LO" },
	{ 85, "R_PPC64_GOT_TLSLD16_HI" },
	{ 86, "R_PPC64_GOT_TLSLD16_HA" },
	{ 87, "R_PPC64_GOT_TPREL16_DS" },
	{ 88, "R_PPC64_GOT_TPREL16_LO_DS" },
	{ 89, "R_PPC64_GOT_TPREL16_HI" },
	{ 90, "R_PPC64_GOT_TPREL16_HA" },
	{ 91, "R_PPC64_GOT_DTPREL16_DS" },
	{ 92, "R_PPC64_GOT_DTPREL16_LO_DS" },
	{ 93, "R_PPC64_GOT_DTPREL16_HI" },
	{ 94, "R_PPC64_GOT_DTPREL16_HA" },
	{ 95, "R_PPC64_TPREL16_DS" },
	{ 96, "R_PPC64_TPREL16_LO_DS" },
	{ 97, "R_PPC64_TPREL16_HIGHER" },
	{ 98, "R_PPC64_TPREL16_HIGHERA" },
	{ 99, "R_PPC64_TPREL16_HIGHEST" },
	{ 100, "R_PPC64_TPREL16_HIGHESTA" },
	{ 101, "R_PPC64_DTPREL16_DS" },
	{ 102, "R_PPC64_DTPREL16_LO_DS" },
	{ 103, "R_PPC64_DTPREL16_HIGHER" },
	{ 104, "R_PPC64_DTPREL16_HIGHERA" },
	{ 105, "R_PPC64_DTPREL16_HIGHEST" },
	{ 106, "R_PPC64_DTPREL16_HIGHESTA" },
	{ 107, "R_PPC64_TLSGD" },
	{ 108, "R_PPC64_TLSLD" },
	{ 109, "R_PPC64_TOCSAVE" },
	{ 110, "R_PPC64_ADDR16_HIGH" },
	{ 111, "R_PPC64_ADDR16_HIGHA" },
	{ 112, "R_PPC64_TPREL16_HIGH" },
	{ 113, "R_PPC64_TPREL16_HIGHA" },
	{ 114, "R_PPC64_DTPREL16_HIGH" },
	{ 115, "R_PPC64_DTPREL16_HIGHA" },
	{ 116, "R_PPC64_REL24_NOTOC" },
	{ 117, "R_PPC64_ADDR64_LOCAL" },
	{ 118, "R_PPC64_ENTRY" },
	{ 119, "R_PPC64_PLTSEQ" },
	{ 120, "R_PPC64_PLTCALL" },
	{ 121, "R_PPC64_PLTSEQ_NOTOC" },
	{ 122, "R_PPC64_PLTCALL_NOTOC" },
	{ 123, "R_PPC64_PCREL_OPT" },
	{ 128, "R_PPC64_D34" },
	{ 129, "R_PPC64_D34_LO" },
	{ 130, "R_PPC64_D34_HI30" },
	{ 131, "R_PPC64_D34_HA30" },
	{ 132, "R_PPC64_PCREL34" },
	{ 133, "R_PPC64_GOT_PCREL34" },
	{ 134, "R_PPC64_PLT_PCREL34" },
	{ 135, "R_PPC64_PLT_PCREL34_NOTOC" },
	{ 136, "R_PPC64_ADDR16_HIGHER34" },
	{ 137, "R_PPC64_ADDR16_HIGHERA34" },
	{ 138, "R_PPC64_ADDR16_HIGHEST34" },
	{ 139, "R_PPC64_ADDR16_HIGHESTA34" },
	{ 140, "R_PPC64_REL16_HIGHER34" },
	{ 141, "R_PPC64_REL16_HIGHERA34" },
	{ 142, "R_PPC64_REL16_HIGHEST34" },
	{ 143, "R_PPC64_REL16_HIGHESTA34" },
	{ 144, "R_PPC64_D28" },
	{ 145, "R_PPC64_PCREL28" },
	{ 146, "R_PPC64_TPREL34" },
	{ 147, "R_PPC64_DTPREL34" },
	{ 148, "R_PPC64_GOT_TLSGD_PCREL34" },
	{ 149, "R_PPC64_GOT_TLSLD_PCREL34" },
	{ 150, "R_PPC64_GOT_TPREL_PCREL34" },
	{ 151, "R_PPC64_GOT_DTPREL_PCREL34" },
	{ 240, "R_PPC64_REL16_HIGH" },
	{ 241, "R_PPC64_REL16_HIGHA" },
	{ 242, "R_PPC64_REL16_HIGHER" },
	{ 243, "R_PPC64_REL16_HIGHERA" },
	{ 244, "R_PPC64_REL16_HIGHEST" },
	{ 245, "R_PPC64_REL16_HIGHESTA" },
	{ 246, "R_PPC64_REL16DX_HA" },
	{ 248, "R_PPC64_IRELATIVE" },
	{ 249, "R_PPC64_REL16" },
	{ 250, "R_PPC64_REL16_LO" },
	{ 251, "R_PPC64_REL16_HI" },
	{ 252, "R_PPC64_REL16_HA" },
	{ 253, "R_PPC64_GNU_VTINHERIT" },
	{ 254, "R_PPC64_GNU_VTENTRY" },
	{ 0, NULL }
};

/*
 * The names of the Motorola 68000 family relocation types.
 *
 * Values referenced: GNU binutils 2.46.1 m68k-elf-as, relocation type numbers in objects
 * assembled with .reloc (no published psABI text exists for this machine).
 */
static const struct name_entry m68k_relocation_names[] = {
	{ 0, "R_68K_NONE" },
	{ 1, "R_68K_32" },
	{ 2, "R_68K_16" },
	{ 3, "R_68K_8" },
	{ 4, "R_68K_PC32" },
	{ 5, "R_68K_PC16" },
	{ 6, "R_68K_PC8" },
	{ 7, "R_68K_GOT32" },
	{ 8, "R_68K_GOT16" },
	{ 9, "R_68K_GOT8" },
	{ 10, "R_68K_GOT32O" },
	{ 11, "R_68K_GOT16O" },
	{ 12, "R_68K_GOT8O" },
	{ 13, "R_68K_PLT32" },
	{ 14, "R_68K_PLT16" },
	{ 15, "R_68K_PLT8" },
	{ 16, "R_68K_PLT32O" },
	{ 17, "R_68K_PLT16O" },
	{ 18, "R_68K_PLT8O" },
	{ 19, "R_68K_COPY" },
	{ 20, "R_68K_GLOB_DAT" },
	{ 21, "R_68K_JMP_SLOT" },
	{ 22, "R_68K_RELATIVE" },
	{ 23, "R_68K_GNU_VTINHERIT" },
	{ 24, "R_68K_GNU_VTENTRY" },
	{ 25, "R_68K_TLS_GD32" },
	{ 26, "R_68K_TLS_GD16" },
	{ 27, "R_68K_TLS_GD8" },
	{ 28, "R_68K_TLS_LDM32" },
	{ 29, "R_68K_TLS_LDM16" },
	{ 30, "R_68K_TLS_LDM8" },
	{ 31, "R_68K_TLS_LDO32" },
	{ 32, "R_68K_TLS_LDO16" },
	{ 33, "R_68K_TLS_LDO8" },
	{ 34, "R_68K_TLS_IE32" },
	{ 35, "R_68K_TLS_IE16" },
	{ 36, "R_68K_TLS_IE8" },
	{ 37, "R_68K_TLS_LE32" },
	{ 38, "R_68K_TLS_LE16" },
	{ 39, "R_68K_TLS_LE8" },
	{ 40, "R_68K_TLS_DTPMOD32" },
	{ 41, "R_68K_TLS_DTPREL32" },
	{ 42, "R_68K_TLS_TPREL32" },
	{ 0, NULL }
};

/*
 * The digits of a number in any base up to sixteen, in lower case.
 */
static const char digit_characters[] = "0123456789abcdef";

static void fail(const char *what);
static void usage(void);
static void parse_arguments(int argc, char **argv);
static void load_file(const char *path);
static void require_range(const char *what, uint64_t offset, uint64_t length);
static uint64_t read_u8(uint64_t offset);
static uint64_t read_u16(uint64_t offset);
static uint64_t read_u32(uint64_t offset);
static uint64_t read_u64(uint64_t offset);
static uint64_t read_word(uint64_t offset);
static void read_symbol(uint64_t base, struct dump_symbol *symbol);
static void read_segment(uint64_t base, struct dump_segment *segment);
static uint64_t read_rel_info_symbol(uint64_t info);
static uint64_t read_rel_info_type(uint64_t info);
static void parse_header(void);
static void load_sections(void);
static const char *section_string(uint64_t table_index, uint64_t name_offset, const char *what);
static const char *section_name(uint64_t index);
static const struct dump_section *symbol_table_section(uint64_t index, const char *what);
static const char *find_name(const struct name_entry *table, uint64_t value);
static const struct name_entry *relocation_table(uint64_t machine);
static void format_number(char *buffer, uint64_t value, unsigned int base, unsigned int width);
static void emit_text(const char *text);
static void emit_char(int character);
static void emit_newline(void);
static void emit_label(const char *label);
static void emit_hex(uint64_t value);
static void emit_dec(uint64_t value);
static void emit_signed(int64_t value);
static void emit_escaped(const char *text);
static void emit_quoted(const char *text);
static void emit_named(const struct name_entry *table, uint64_t value);
static void emit_flags(const struct flag_entry *letters, uint64_t flags);
static void emit_symbol_section(uint64_t table_index, uint64_t symbol_index, uint64_t shndx);
static void dump_header(void);
static void dump_sections(void);
static void dump_symbols(void);
static void dump_symbol_table(uint64_t index);
static const char *relocation_symbol_name(uint64_t table_index, uint64_t symbol_index);
static void dump_relocations(void);
static void dump_relocation_section(uint64_t index);
static void dump_segments(void);
static void dump_dynamic(void);
static void dump_dynamic_section(uint64_t index);
static uint64_t hash_name(const char *name);
static int hash_lookup(const struct dump_section *hash, const struct dump_section *symbols, const char *name, uint64_t nbucket, uint64_t nchain);
static void dump_hash_section(uint64_t index);
static void dump_hex(void);

/*
 * Dumps the ELF file named on the command line.
 *
 * It reads the file whole, checks the ELF header, loads the section
 * headers and writes the parts the options ask for.  The status is 0 for a
 * dump that ended well, 1 when the file is damaged or unreadable, and 2 for
 * a wrong command line.
 */
int
main(
	int argc,
	char **argv)
{
	/* Reads the options and the file name from the command line. */
	parse_arguments(argc, argv);

	/* Reads the whole file into memory. */
	load_file(options.path);

	/* Checks and reads the ELF header. */
	parse_header();

	/* Reads the section header table, which also settles the extended counts. */
	load_sections();

	/* Writes the header line when it was asked for. */
	if (options.header)
		dump_header();

	/* Writes the section lines when they were asked for. */
	if (options.sections)
		dump_sections();

	/* Writes the symbol tables when they were asked for. */
	if (options.symbols)
		dump_symbols();

	/* Writes the relocation sections when they were asked for. */
	if (options.relocations)
		dump_relocations();

	/* Writes the segment lines when they were asked for. */
	if (options.segments)
		dump_segments();

	/* Writes the dynamic sections and hash tables when they were asked for. */
	if (options.dynamic)
		dump_dynamic();

	/* Writes the bytes of the section named by -x. */
	if (options.hex_name != NULL)
		dump_hex();

	/* Succeeded: the file was dumped without finding a damaged part. */
	return 0;
}

/*
 * Reports the damaged part of the file and ends the program with status 1.
 */
static void
fail(
	const char *what)
{
	/* Flushes the complete lines already written so the report follows them; a partial line is dropped. */
	fflush(stdout);

	/* Names the part of the file that cannot be trusted. */
	fprintf(stderr, "elfdump: bad %s\n", what);

	/* Ends the program: nothing after a damaged part can be trusted. */
	exit(1);
}

/*
 * Reports the command-line form and ends the program with status 2.
 */
static void
usage(void)
{
	/* Tells the caller the accepted command line. */
	fprintf(stderr, "usage: elfdump [-h] [-S] [-s] [-r] [-l] [-d] [-x NAME] FILE\n");

	/* Ends the program: a wrong command line is not a damaged file. */
	exit(2);
}

/*
 * Reads the options and the file name into the options record.
 *
 * Without any option that selects a part, every part but the hex dump is
 * selected.
 */
static void
parse_arguments(
	int argc,
	char **argv)
{
	int i;
	const char *argument;

	/* Walks the arguments: single-letter options, then the one file name. */
	for (i = 1; i < argc; i++) {
		argument = argv[i];

		/* Takes an option, which is a dash and one letter. */
		if (argument[0] == '-' && argument[1] != '\0' && argument[2] == '\0') {
			/* Selects the part the letter names. */
			switch (argument[1]) {
			case 'h':
				options.header = 1;
				break;
			case 'S':
				options.sections = 1;
				break;
			case 's':
				options.symbols = 1;
				break;
			case 'r':
				options.relocations = 1;
				break;
			case 'l':
				options.segments = 1;
				break;
			case 'd':
				options.dynamic = 1;
				break;
			case 'x':
				/* Takes the section name that follows -x. */
				i++;
				if (i >= argc)
					usage();
				options.hex_name = argv[i];
				break;
			default:
				usage();
				break;
			}
		} else if (options.path == NULL) {
			/* Takes the first plain argument as the file name. */
			options.path = argument;
		} else {
			/* Refuses a second file name. */
			usage();
		}
	}

	/* Requires the file name. */
	if (options.path == NULL)
		usage();

	/* Selects the default parts when no option chose one. */
	if (!options.header &&
	    !options.sections &&
	    !options.symbols &&
	    !options.relocations &&
	    !options.segments &&
	    !options.dynamic &&
	    options.hex_name == NULL) {
		options.header = 1;
		options.sections = 1;
		options.symbols = 1;
		options.relocations = 1;
		options.segments = 1;
		options.dynamic = 1;
	}
}

/*
 * Reads the whole file into the image buffer.
 */
static void
load_file(
	const char *path)
{
	FILE *file;
	long length;
	int status;
	size_t count;

	/* Opens the file for reading. */
	file = fopen(path, "rb");
	if (file == NULL) {
		fprintf(stderr, "elfdump: cannot open %s\n", path);
		exit(1);
	}

	/* Measures the file by seeking to its end. */
	status = fseek(file, 0, SEEK_END);
	if (status != 0)
		fail("file size");
	length = ftell(file);
	if (length < 0)
		fail("file size");

	/* Refuses a file larger than the tool reads. */
	if ((unsigned long)length > ED_MAX_FILE_SIZE)
		fail("file size");

	/* Returns to the start of the file. */
	status = fseek(file, 0, SEEK_SET);
	if (status != 0)
		fail("file size");

	/* Allocates the buffer, with one spare byte so an empty file has a buffer. */
	image = malloc((size_t)length + 1);
	if (image == NULL)
		fail("file size");

	/* Reads the file into the buffer. */
	count = fread(image, 1, (size_t)length, file);
	if (count != (size_t)length)
		fail("file size");

	/* Records the size every later offset is checked against. */
	image_size = (uint64_t)length;

	/* Closes the file; the bytes are in memory. */
	fclose(file);
}

/*
 * Ends the program unless the range lies inside the file.
 *
 * The comparison is written so that a huge offset or length cannot wrap.
 */
static void
require_range(
	const char *what,
	uint64_t offset,
	uint64_t length)
{
	/* Refuses an offset past the end of the file. */
	if (offset > image_size)
		fail(what);

	/* Refuses a length that runs past the end of the file. */
	if (length > image_size - offset)
		fail(what);
}

/*
 * Reads one byte of the file.
 */
static uint64_t
read_u8(
	uint64_t offset)
{
	/* Refuses a read outside the file. */
	require_range("offset", offset, 1);

	/* Reports the byte. */
	return image[offset];
}

/*
 * Reads a 16-bit value of the file in the byte order of its data encoding.
 */
static uint64_t
read_u16(
	uint64_t offset)
{
	uint64_t value;

	/* Refuses a read outside the file. */
	require_range("offset", offset, 2);

	/* Joins the two bytes, the most significant first for ELFDATA2MSB and the least significant first otherwise. */
	if (file_is_msb)
		value = ((uint64_t)image[offset] << 8) | image[offset + 1];
	else
		value = image[offset] | ((uint64_t)image[offset + 1] << 8);

	/* Reports the 16-bit value. */
	return value;
}

/*
 * Reads a 32-bit value of the file in the byte order of its data encoding.
 */
static uint64_t
read_u32(
	uint64_t offset)
{
	uint64_t value;
	unsigned int i;

	/* Refuses a read outside the file. */
	require_range("offset", offset, 4);

	/* Joins the four bytes in the byte order of the file. */
	value = 0;
	for (i = 0; i < 4; i++) {
		if (file_is_msb)
			value = (value << 8) | image[offset + i];
		else
			value = value | ((uint64_t)image[offset + i] << (8 * i));
	}

	/* Reports the 32-bit value. */
	return value;
}

/*
 * Reads a 64-bit value of the file in the byte order of its data encoding.
 */
static uint64_t
read_u64(
	uint64_t offset)
{
	uint64_t low;
	uint64_t high;
	uint64_t value;

	/* Reads the two 32-bit halves; the half that comes first in the file is the high one for ELFDATA2MSB. */
	if (file_is_msb) {
		high = read_u32(offset);
		low = read_u32(offset + 4);
	} else {
		low = read_u32(offset);
		high = read_u32(offset + 4);
	}

	/* Joins the halves. */
	value = low | (high << 32);

	/* Reports the 64-bit value. */
	return value;
}

/*
 * Reads a field that is as wide as an address of the file's class: 4 bytes
 * in an ELF32 file (Elf32_Addr, Elf32_Off) and 8 bytes in an ELF64 file
 * (Elf64_Addr, Elf64_Off, Elf64_Xword).
 */
static uint64_t
read_word(
	uint64_t offset)
{
	uint64_t value;

	/* Reads the width of the class. */
	if (file_is_64)
		value = read_u64(offset);
	else
		value = read_u32(offset);

	/* Reports the value. */
	return value;
}

/*
 * Reads the symbol that starts at the offset, with the field positions of
 * the class of the file.
 *
 * Values referenced: [GABI] Symbol Table: Elf32_Sym has st_name 0,
 * st_value 4, st_size 8, st_info 12, st_other 13, st_shndx 14; Elf64_Sym
 * has st_name 0, st_info 4, st_other 5, st_shndx 6, st_value 8, st_size 16.
 */
static void
read_symbol(
	uint64_t base,
	struct dump_symbol *symbol)
{
	/* Reads the fields of an ELF64 symbol. */
	if (file_is_64) {
		symbol->name = read_u32(base);
		symbol->info = read_u8(base + 4);
		symbol->other = read_u8(base + 5);
		symbol->shndx = read_u16(base + 6);
		symbol->value = read_u64(base + 8);
		symbol->size = read_u64(base + 16);
		return;
	}

	/* Reads the fields of an ELF32 symbol, whose value and size come before the info byte. */
	symbol->name = read_u32(base);
	symbol->value = read_u32(base + 4);
	symbol->size = read_u32(base + 8);
	symbol->info = read_u8(base + 12);
	symbol->other = read_u8(base + 13);
	symbol->shndx = read_u16(base + 14);
}

/*
 * Reads the program header that starts at the offset, with the field
 * positions of the class of the file.
 *
 * Values referenced: [GABI] Program Header: Elf32_Phdr has p_type 0,
 * p_offset 4, p_vaddr 8, p_paddr 12, p_filesz 16, p_memsz 20, p_flags 24,
 * p_align 28; Elf64_Phdr has p_type 0, p_flags 4, p_offset 8, p_vaddr 16,
 * p_paddr 24, p_filesz 32, p_memsz 40, p_align 48.
 */
static void
read_segment(
	uint64_t base,
	struct dump_segment *segment)
{
	/* Reads the fields of an ELF64 program header. */
	if (file_is_64) {
		segment->type = read_u32(base);
		segment->flags = read_u32(base + 4);
		segment->offset = read_u64(base + 8);
		segment->vaddr = read_u64(base + 16);
		segment->paddr = read_u64(base + 24);
		segment->file_size = read_u64(base + 32);
		segment->memory_size = read_u64(base + 40);
		segment->align = read_u64(base + 48);
		return;
	}

	/* Reads the fields of an ELF32 program header, whose flags come after the sizes. */
	segment->type = read_u32(base);
	segment->offset = read_u32(base + 4);
	segment->vaddr = read_u32(base + 8);
	segment->paddr = read_u32(base + 12);
	segment->file_size = read_u32(base + 16);
	segment->memory_size = read_u32(base + 20);
	segment->flags = read_u32(base + 24);
	segment->align = read_u32(base + 28);
}

/*
 * Reports the symbol index of a relocation's r_info.
 *
 * Values referenced: [GABI] Relocation: ELF32_R_SYM(i) is i >> 8 and
 * ELF64_R_SYM(i) is i >> 32.
 */
static uint64_t
read_rel_info_symbol(
	uint64_t info)
{
	/* Takes the bits above the type field of the class. */
	if (file_is_64)
		return info >> 32;
	return info >> 8;
}

/*
 * Reports the relocation type of a relocation's r_info.
 *
 * Values referenced: [GABI] Relocation: ELF32_R_TYPE(i) is i & 0xff and
 * ELF64_R_TYPE(i) is i & 0xffffffff.
 */
static uint64_t
read_rel_info_type(
	uint64_t info)
{
	/* Takes the bits of the type field of the class. */
	if (file_is_64)
		return info & 0xffffffffUL;
	return info & 0xff;
}

/*
 * Checks the identification bytes and reads the fields of the ELF header.
 *
 * The class and the data encoding come from the identification bytes and
 * decide how every later field is read.  The counts of program and section
 * headers are settled later, by load_sections, because the extended forms
 * keep the real count in section header 0.
 *
 * Values referenced: [GABI] ELF Header: e_ident indexes EI_CLASS 4,
 * EI_DATA 5, EI_VERSION 6; Elf32_Ehdr has e_type 16, e_machine 18,
 * e_version 20, e_entry 24, e_phoff 28, e_shoff 32, e_flags 36, e_ehsize
 * 40, e_phentsize 42, e_phnum 44, e_shentsize 46, e_shnum 48, e_shstrndx
 * 50; Elf64_Ehdr has e_type 16, e_machine 18, e_version 20, e_entry 24,
 * e_phoff 32, e_shoff 40, e_flags 48, e_ehsize 52, e_phentsize 54, e_phnum
 * 56, e_shentsize 58, e_shnum 60, e_shstrndx 62.
 */
static void
parse_header(void)
{
	uint64_t program_entry_size;
	uint64_t section_entry_size;
	uint64_t header_size_field;

	/* Requires room for the identification bytes and the fields up to the class-dependent part. */
	require_range("ELF header", 0, ED_HEADER_SIZE32);

	/* Requires the four magic bytes 0x7f, 'E', 'L', 'F'. */
	if (image[0] != 0x7f ||
	    image[1] != 'E' ||
	    image[2] != 'L' ||
	    image[3] != 'F')
		fail("magic");

	/* Takes the class: ELFCLASS32 is 1 and ELFCLASS64 is 2. */
	if (image[4] == ED_ELFCLASS32)
		file_is_64 = 0;
	else if (image[4] == ED_ELFCLASS64)
		file_is_64 = 1;
	else
		fail("class");

	/* Takes the data encoding: ELFDATA2LSB is 1 and ELFDATA2MSB is 2. */
	if (image[5] == ED_ELFDATA2LSB)
		file_is_msb = 0;
	else if (image[5] == ED_ELFDATA2MSB)
		file_is_msb = 1;
	else
		fail("data encoding");

	/* Requires the current identification version (EV_CURRENT is 1). */
	if (image[6] != 1)
		fail("identification version");

	/* Sets the entry sizes of the class. */
	if (file_is_64) {
		layout.header_size = ED_HEADER_SIZE;
		layout.section_size = ED_SECTION_SIZE;
		layout.program_size = ED_PROGRAM_SIZE;
		layout.symbol_size = ED_SYMBOL_SIZE;
		layout.rel_size = ED_REL_SIZE;
		layout.rela_size = ED_RELA_SIZE;
		layout.dynamic_size = ED_DYNAMIC_SIZE;
		layout.word_size = 8;
	} else {
		layout.header_size = ED_HEADER_SIZE32;
		layout.section_size = ED_SECTION_SIZE32;
		layout.program_size = ED_PROGRAM_SIZE32;
		layout.symbol_size = ED_SYMBOL_SIZE32;
		layout.rel_size = ED_REL_SIZE32;
		layout.rela_size = ED_RELA_SIZE32;
		layout.dynamic_size = ED_DYNAMIC_SIZE32;
		layout.word_size = 4;
	}

	/* Requires room for the whole ELF header of the class. */
	require_range("ELF header", 0, layout.header_size);

	/* Reads the fields that do not move between the classes. */
	header.type = read_u16(16);
	header.machine = read_u16(18);

	/* Requires the current object file version (EV_CURRENT is 1). */
	if (read_u32(20) != 1)
		fail("version");

	/* Reads the fields that follow, whose positions depend on the class. */
	if (file_is_64) {
		header.entry = read_u64(24);
		header.program_offset = read_u64(32);
		header.section_offset = read_u64(40);
		header.flags = read_u32(48);
		header_size_field = read_u16(52);
		program_entry_size = read_u16(54);
		header.program_count = read_u16(56);
		section_entry_size = read_u16(58);
		header.section_count = read_u16(60);
		header.name_index = read_u16(62);
	} else {
		header.entry = read_u32(24);
		header.program_offset = read_u32(28);
		header.section_offset = read_u32(32);
		header.flags = read_u32(36);
		header_size_field = read_u16(40);
		program_entry_size = read_u16(42);
		header.program_count = read_u16(44);
		section_entry_size = read_u16(46);
		header.section_count = read_u16(48);
		header.name_index = read_u16(50);
	}

	/* Requires the header size of the class. */
	if (header_size_field != layout.header_size)
		fail("header size");

	/* Requires the program header entry size of the class when a table exists. */
	if (header.program_offset != 0 && program_entry_size != layout.program_size)
		fail("program header size");

	/* Requires the section header entry size of the class when a table exists. */
	if (header.section_offset != 0 && section_entry_size != layout.section_size)
		fail("section header size");
}

/*
 * Reads the section header table and settles the program and section
 * header counts and the section name table index.
 *
 * A section count of 0 with a table present means the real count is the
 * size field of section header 0; a name index of SHN_XINDEX means the
 * real index is its link field; a program count of PN_XNUM means the real
 * count is its info field.
 *
 * Values referenced: [GABI] Sections: Elf32_Shdr has sh_name 0, sh_type 4,
 * sh_flags 8, sh_addr 12, sh_offset 16, sh_size 20, sh_link 24, sh_info 28,
 * sh_addralign 32, sh_entsize 36; Elf64_Shdr has sh_name 0, sh_type 4,
 * sh_flags 8, sh_addr 16, sh_offset 24, sh_size 32, sh_link 40, sh_info 44,
 * sh_addralign 48, sh_entsize 56.
 */
static void
load_sections(void)
{
	uint64_t count;
	uint64_t i;
	uint64_t base;
	uint64_t size_position;
	uint64_t link_position;
	uint64_t info_position;

	/* Settles a file with no section header table: no sections, no names. */
	if (header.section_offset == 0) {
		header.section_count = 0;
		header.name_index = 0;
		if (header.program_count == ED_PN_XNUM)
			fail("program header count");
		return;
	}

	/* Requires room for section header 0, which holds the extended counts. */
	require_range("section header table", header.section_offset, layout.section_size);

	/* Finds the sh_size, sh_link and sh_info fields of section header 0. */
	size_position = header.section_offset + 32;
	link_position = header.section_offset + 40;
	info_position = header.section_offset + 44;
	if (!file_is_64) {
		size_position = header.section_offset + 20;
		link_position = header.section_offset + 24;
		info_position = header.section_offset + 28;
	}

	/* Takes the real section count from section header 0 when the header's count is 0. */
	count = header.section_count;
	if (count == 0)
		count = read_word(size_position);

	/* Refuses an empty table, or one with more entries than the file has room for. */
	if (count == 0)
		fail("section header count");
	if (count > image_size / layout.section_size)
		fail("section header count");

	/* Requires the whole table to lie inside the file. */
	require_range("section header table", header.section_offset, count * layout.section_size);

	/* Takes the real name table index from the sh_link of section header 0 when the header's index is SHN_XINDEX. */
	if (header.name_index == ED_SHN_XINDEX)
		header.name_index = read_u32(link_position);

	/* Takes the real program header count from the sh_info of section header 0 when the header's count is PN_XNUM. */
	if (header.program_count == ED_PN_XNUM)
		header.program_count = read_u32(info_position);

	/* Requires the name table index to name a section. */
	if (header.name_index >= count)
		fail("section name table index");

	/* Allocates the section array. */
	sections = malloc((size_t)count * sizeof(struct dump_section));
	if (sections == NULL)
		fail("section header count");

	/* Reads every section header field by field. */
	for (i = 0; i < count; i++) {
		base = header.section_offset + i * layout.section_size;
		sections[i].name = read_u32(base);
		sections[i].type = read_u32(base + 4);
		sections[i].flags = read_word(base + 8);
		if (file_is_64) {
			sections[i].address = read_u64(base + 16);
			sections[i].offset = read_u64(base + 24);
			sections[i].size = read_u64(base + 32);
			sections[i].link = read_u32(base + 40);
			sections[i].info = read_u32(base + 44);
			sections[i].align = read_u64(base + 48);
			sections[i].entry_size = read_u64(base + 56);
		} else {
			sections[i].address = read_u32(base + 12);
			sections[i].offset = read_u32(base + 16);
			sections[i].size = read_u32(base + 20);
			sections[i].link = read_u32(base + 24);
			sections[i].info = read_u32(base + 28);
			sections[i].align = read_u32(base + 32);
			sections[i].entry_size = read_u32(base + 36);
		}
	}

	/* Records the settled count only now that every header was read. */
	header.section_count = count;
}

/*
 * Finds a string of a string table section.
 *
 * The table must be a string table that lies inside the file, the offset
 * must lie inside it, and the string must end with a NUL byte before the
 * table does.  The returned pointer points into the file image.
 */
static const char *
section_string(
	uint64_t table_index,
	uint64_t name_offset,
	const char *what)
{
	const struct dump_section *table;
	uint64_t position;
	uint64_t end;

	/* Refuses an index that names no section. */
	if (table_index >= header.section_count)
		fail(what);

	/* Refuses a section that is not a string table. */
	table = &sections[table_index];
	if (table->type != ED_SHT_STRTAB)
		fail(what);

	/* Refuses a table that does not lie inside the file. */
	require_range(what, table->offset, table->size);

	/* Refuses an offset past the end of the table. */
	if (name_offset >= table->size)
		fail(what);

	/* Looks for the NUL byte that ends the string. */
	position = table->offset + name_offset;
	end = table->offset + table->size;
	while (position < end && image[position] != 0)
		position++;

	/* Refuses a string that runs to the end of the table. */
	if (position >= end)
		fail(what);

	/* Reports the string, which lies inside the file image. */
	return (const char *)(image + table->offset + name_offset);
}

/*
 * Reports the name of a section, or "" when the file has no section name table.
 */
static const char *
section_name(
	uint64_t index)
{
	const char *name;

	/* Refuses an index that names no section. */
	if (index >= header.section_count)
		fail("section index");

	/* Reports an empty name for a file whose header names no name table. */
	if (header.name_index == 0)
		return "";

	/* Looks the name up in the section name table. */
	name = section_string(header.name_index, sections[index].name, "section name");

	/* Reports the name. */
	return name;
}

/*
 * Reports the section at the index after checking that it is a symbol table.
 */
static const struct dump_section *
symbol_table_section(
	uint64_t index,
	const char *what)
{
	const struct dump_section *table;

	/* Refuses an index that names no section. */
	if (index == 0 || index >= header.section_count)
		fail(what);

	/* Refuses a section that is neither the symbol table nor the dynamic symbol table. */
	table = &sections[index];
	if (table->type != ED_SHT_SYMTAB && table->type != ED_SHT_DYNSYM)
		fail(what);

	/* Refuses a table of the wrong entry size, a size that is not whole entries, or a table outside the file. */
	if (table->entry_size != layout.symbol_size)
		fail(what);
	if (table->size % layout.symbol_size != 0)
		fail(what);
	require_range(what, table->offset, table->size);

	/* Reports the table. */
	return table;
}

/*
 * Reports the name a table gives a value, or NULL when the table has none.
 */
static const char *
find_name(
	const struct name_entry *table,
	uint64_t value)
{
	uint64_t i;

	/* Searches the table up to its terminating entry. */
	for (i = 0; table[i].name != NULL; i++) {
		if (table[i].value == value)
			return table[i].name;
	}

	/* Reports that the table has no name for the value. */
	return NULL;
}

/*
 * Reports the relocation name table of a machine, or NULL for a machine
 * whose relocations the tool does not name.
 */
static const struct name_entry *
relocation_table(
	uint64_t machine)
{
	/* Chooses the table of the machine the header names. */
	switch (machine) {
	case ED_EM_386:
		return i386_relocation_names;
	case ED_EM_68K:
		return m68k_relocation_names;
	case ED_EM_PPC:
		return ppc_relocation_names;
	case ED_EM_PPC64:
		return ppc64_relocation_names;
	case ED_EM_X86_64:
		return x86_64_relocation_names;
	case ED_EM_AARCH64:
		return aarch64_relocation_names;
	case ED_EM_RISCV:
		return riscv_relocation_names;
	default:
		break;
	}

	/* Reports that the machine's relocations are not named. */
	return NULL;
}

/*
 * Writes a number into the buffer in the base, with at least width digits.
 *
 * The buffer holds at least 24 bytes; the width is at most 16.
 */
static void
format_number(
	char *buffer,
	uint64_t value,
	unsigned int base,
	unsigned int width)
{
	char reversed[24];
	unsigned int count;
	unsigned int i;

	/* Collects the digits, least significant first; zero has one digit. */
	count = 0;
	do {
		reversed[count] = digit_characters[value % base];
		count++;
		value = value / base;
	} while (value != 0);

	/* Pads the digits with zeros up to the width. */
	while (count < width) {
		reversed[count] = '0';
		count++;
	}

	/* Writes the digits most significant first. */
	for (i = 0; i < count; i++)
		buffer[i] = reversed[count - 1 - i];

	/* Ends the string. */
	buffer[count] = '\0';
}

/*
 * Writes a string to the line being built.
 */
static void
emit_text(
	const char *text)
{
	/* Writes each character of the string. */
	for (; *text != '\0'; text++)
		emit_char(*text);
}

/*
 * Writes one character to the line being built.
 */
static void
emit_char(
	int character)
{
	char *grown;
	size_t capacity;

	/* Makes room for one more character by doubling the buffer when it is full. */
	if (line_length >= line_capacity) {
		capacity = line_capacity * 2;
		if (capacity == 0)
			capacity = 256;
		grown = realloc(line_buffer, capacity);
		if (grown == NULL) {
			fflush(stdout);
			fprintf(stderr, "elfdump: out of memory\n");
			exit(1);
		}
		line_buffer = grown;
		line_capacity = capacity;
	}

	/* Appends the character. */
	line_buffer[line_length] = (char)character;
	line_length++;
}

/*
 * Ends the line being built and writes it to the standard output.
 */
static void
emit_newline(void)
{
	/* Appends the newline and hands the whole line to the output. */
	emit_char('\n');
	fwrite(line_buffer, 1, line_length, stdout);

	/* Starts the next line empty. */
	line_length = 0;
}

/*
 * Writes " label=" to the line being built, which starts the next field of a line.
 */
static void
emit_label(
	const char *label)
{
	/* Writes a space, the label and the equals sign. */
	emit_char(' ');
	emit_text(label);
	emit_char('=');
}

/*
 * Writes an unsigned number in hexadecimal with a 0x prefix.
 */
static void
emit_hex(
	uint64_t value)
{
	char buffer[24];

	/* Formats the number, then writes the prefix and the digits. */
	format_number(buffer, value, 16, 1);
	emit_text("0x");
	emit_text(buffer);
}

/*
 * Writes an unsigned number in decimal.
 */
static void
emit_dec(
	uint64_t value)
{
	char buffer[24];

	/* Formats the number, then writes the digits. */
	format_number(buffer, value, 10, 1);
	emit_text(buffer);
}

/*
 * Writes a signed number in decimal.
 */
static void
emit_signed(
	int64_t value)
{
	uint64_t magnitude;

	/* Writes the sign of a negative number and takes its magnitude without overflow. */
	if (value < 0) {
		emit_char('-');
		magnitude = (uint64_t)0 - (uint64_t)value;
	} else {
		magnitude = (uint64_t)value;
	}

	/* Writes the magnitude. */
	emit_dec(magnitude);
}

/*
 * Writes a string with every byte outside the printable ASCII range, the
 * double quote and the backslash written as a backslash and its code.
 */
static void
emit_escaped(
	const char *text)
{
	char buffer[24];
	const unsigned char *position;

	/* Writes each byte of the string, escaping the ones a reader cannot see. */
	for (position = (const unsigned char *)text; *position != '\0'; position++) {
		if (*position < 0x20 || *position >= 0x7f || *position == '"' || *position == '\\') {
			/* Writes the byte as \xHH. */
			format_number(buffer, *position, 16, 2);
			emit_text("\\x");
			emit_text(buffer);
		} else {
			/* Writes the byte as it is. */
			emit_char(*position);
		}
	}
}

/*
 * Writes a string between double quotes, escaped.
 */
static void
emit_quoted(
	const char *text)
{
	/* Writes the opening quote, the escaped text and the closing quote. */
	emit_char('"');
	emit_escaped(text);
	emit_char('"');
}

/*
 * Writes the name a table gives a value, or the value in hexadecimal when
 * the table has no name for it.
 */
static void
emit_named(
	const struct name_entry *table,
	uint64_t value)
{
	const char *name;

	/* Looks the value up in the table. */
	name = find_name(table, value);

	/* Writes the number of a value the table does not name. */
	if (name == NULL) {
		emit_hex(value);
		return;
	}

	/* Writes the name the table gives the value. */
	emit_text(name);
}

/*
 * Writes a flag word as the letters of its known bits, "0" for no bit at
 * all, and "+0x<mask>" for the bits the table does not know.
 */
static void
emit_flags(
	const struct flag_entry *letters,
	uint64_t flags)
{
	uint64_t remaining;
	unsigned int i;

	/* Writes a flag word of no bits as "0". */
	if (flags == 0) {
		emit_text("0");
		return;
	}

	/* Writes the letter of each known bit that is set and clears the bit. */
	remaining = flags;
	for (i = 0; letters[i].letter != 0; i++) {
		if ((flags & letters[i].bit) != 0) {
			emit_char(letters[i].letter);
			remaining = remaining & ~letters[i].bit;
		}
	}

	/* Writes the bits the table does not know. */
	if (remaining != 0) {
		emit_text("+");
		emit_hex(remaining);
	}
}

/*
 * Writes the section index of a symbol: UNDEF, ABS, COMMON, the real index
 * a SHN_XINDEX symbol keeps in the extended table, or the index itself.
 */
static void
emit_symbol_section(
	uint64_t table_index,
	uint64_t symbol_index,
	uint64_t shndx)
{
	uint64_t i;
	uint64_t position;
	uint64_t real_index;

	/* Writes the names of the special indexes and the number of an ordinary one. */
	if (shndx == ED_SHN_UNDEF) {
		emit_text("UNDEF");
		return;
	}
	if (shndx == ED_SHN_ABS) {
		emit_text("ABS");
		return;
	}
	if (shndx == ED_SHN_COMMON) {
		emit_text("COMMON");
		return;
	}
	if (shndx != ED_SHN_XINDEX) {
		/* Writes a reserved index in hexadecimal and an ordinary one after checking it. */
		if (shndx >= ED_SHN_LORESERVE) {
			emit_hex(shndx);
			return;
		}
		if (shndx >= header.section_count)
			fail("symbol section index");
		emit_dec(shndx);
		return;
	}

	/* Looks for the extended index table that belongs to this symbol table. */
	for (i = 1; i < header.section_count; i++) {
		if (sections[i].type == ED_SHT_SYMTAB_SHNDX && sections[i].link == table_index) {
			/* Reads the symbol's word of the extended table. */
			position = sections[i].offset + symbol_index * 4;
			if (symbol_index * 4 + 4 > sections[i].size)
				fail("extended section index");
			require_range("extended section index", position, 4);
			real_index = read_u32(position);
			if (real_index >= header.section_count)
				fail("symbol section index");
			emit_dec(real_index);
			return;
		}
	}

	/* Refuses a SHN_XINDEX symbol in a table that has no extended index table. */
	fail("extended section index");
}

/*
 * Writes the header line.
 */
static void
dump_header(void)
{
	/* Writes the class and the data encoding the identification bytes gave, and the version, which parse_header required to be 1. */
	emit_text("header class=");
	emit_text(file_is_64 ? "64" : "32");
	emit_text(file_is_msb ? " data=msb" : " data=lsb");
	emit_text(" version=1 type=");

	/* Writes the file type and the machine number. */
	emit_named(file_type_names, header.type);
	emit_label("machine");
	emit_dec(header.machine);

	/* Writes the entry address and the processor flags. */
	emit_label("entry");
	emit_hex(header.entry);
	emit_label("flags");
	emit_hex(header.flags);

	/* Writes the settled counts and the name table index. */
	emit_label("phnum");
	emit_dec(header.program_count);
	emit_label("shnum");
	emit_dec(header.section_count);
	emit_label("shstrndx");
	emit_dec(header.name_index);

	/* Ends the line. */
	emit_newline();
}

/*
 * Writes one line for each section but the null section.
 */
static void
dump_sections(void)
{
	uint64_t i;
	const char *name;

	/* Writes the line of each section. */
	for (i = 1; i < header.section_count; i++) {
		/* Refuses a section whose contents lie outside the file. */
		if (sections[i].type != 0 && sections[i].type != ED_SHT_NOBITS)
			require_range("section data", sections[i].offset, sections[i].size);

		/* Looks the name up and writes the number and the name. */
		name = section_name(i);
		emit_text("section ");
		emit_dec(i);
		emit_text(" ");
		emit_escaped(name);

		/* Writes the type and the flags. */
		emit_label("type");
		emit_named(section_type_names, sections[i].type);
		emit_label("flags");
		emit_flags(section_flag_letters, sections[i].flags);

		/* Writes the address, the size and the alignment. */
		emit_label("addr");
		emit_hex(sections[i].address);
		emit_label("size");
		emit_hex(sections[i].size);
		emit_label("align");
		emit_dec(sections[i].align);

		/* Writes the link, the info and the entry size. */
		emit_label("link");
		emit_dec(sections[i].link);
		emit_label("info");
		emit_dec(sections[i].info);
		emit_label("entsize");
		emit_dec(sections[i].entry_size);

		/* Ends the line. */
		emit_newline();
	}
}

/*
 * Writes the lines of every symbol table and dynamic symbol table.
 */
static void
dump_symbols(void)
{
	uint64_t i;

	/* Writes the table of each symbol or dynamic symbol section. */
	for (i = 1; i < header.section_count; i++) {
		if (sections[i].type == ED_SHT_SYMTAB || sections[i].type == ED_SHT_DYNSYM)
			dump_symbol_table(i);
	}
}

/*
 * Writes one line for each symbol of a symbol table section.
 *
 * Lines of the symbol table start with "symbol" and lines of the dynamic
 * symbol table with "dynsym".
 */
static void
dump_symbol_table(
	uint64_t index)
{
	const struct dump_section *table;
	const char *label;
	const char *name;
	struct dump_symbol symbol;
	uint64_t count;
	uint64_t i;
	uint64_t base;

	/* Checks the table's entry size and bounds. */
	table = symbol_table_section(index, "symbol table");

	/* Chooses the label of the lines by the kind of table. */
	label = "symbol";
	if (table->type == ED_SHT_DYNSYM)
		label = "dynsym";

	/* Writes the line of each symbol. */
	count = table->size / layout.symbol_size;
	for (i = 0; i < count; i++) {
		/* Reads the symbol and looks its name up in the string table the section links to. */
		base = table->offset + i * layout.symbol_size;
		read_symbol(base, &symbol);
		name = section_string(table->link, symbol.name, "symbol name");

		/* Writes the label, the index and the quoted name. */
		emit_text(label);
		emit_text(" ");
		emit_dec(i);
		emit_text(" ");
		emit_quoted(name);

		/* Writes the value and the size. */
		emit_label("value");
		emit_hex(symbol.value);
		emit_label("size");
		emit_dec(symbol.size);

		/* Writes the binding, the type and the visibility. */
		emit_label("bind");
		emit_named(symbol_bind_names, symbol.info >> 4);
		emit_label("type");
		emit_named(symbol_type_names, symbol.info & 0xf);
		emit_label("vis");
		emit_named(symbol_visibility_names, symbol.other & 3);

		/* Writes the section the symbol is defined in. */
		emit_label("shndx");
		emit_symbol_section(index, i, symbol.shndx);

		/* Ends the line. */
		emit_newline();
	}
}

/*
 * Reports the name shown for the symbol of a relocation.
 *
 * Symbol 0 has no name.  A section symbol without a name of its own is
 * shown with the name of the section it stands for.
 */
static const char *
relocation_symbol_name(
	uint64_t table_index,
	uint64_t symbol_index)
{
	const struct dump_section *table;
	struct dump_symbol symbol;
	const char *name;
	uint64_t base;

	/* Reports the empty name of symbol 0, which relocations use for "no symbol". */
	if (symbol_index == 0)
		return "";

	/* Checks the symbol table the relocation section links to. */
	table = symbol_table_section(table_index, "relocation symbol table");

	/* Refuses a symbol number past the end of the table. */
	if (symbol_index >= table->size / layout.symbol_size)
		fail("relocation symbol");

	/* Reads the symbol and looks its name up in the table's string table. */
	base = table->offset + symbol_index * layout.symbol_size;
	read_symbol(base, &symbol);
	name = section_string(table->link, symbol.name, "symbol name");

	/* Shows a nameless section symbol by the name of its section. */
	if (name[0] == '\0' &&
	    (symbol.info & 0xf) == ED_STT_SECTION &&
	    symbol.shndx != 0 &&
	    symbol.shndx < header.section_count)
		name = section_name(symbol.shndx);

	/* Reports the name. */
	return name;
}

/*
 * Writes the lines of every relocation section.
 */
static void
dump_relocations(void)
{
	uint64_t i;

	/* Writes the entries of each relocation section, with or without addends. */
	for (i = 1; i < header.section_count; i++) {
		if (sections[i].type == ED_SHT_RELA || sections[i].type == ED_SHT_REL)
			dump_relocation_section(i);
	}
}

/*
 * Writes one line for each entry of a relocation section.
 */
static void
dump_relocation_section(
	uint64_t index)
{
	const struct dump_section *section;
	const struct name_entry *names;
	const char *section_label;
	const char *symbol;
	const char *type_name;
	uint64_t entry_size;
	uint64_t count;
	uint64_t i;
	uint64_t base;
	uint64_t info;
	uint64_t type;

	/* Chooses the entry size by the kind of relocation section. */
	section = &sections[index];
	entry_size = layout.rel_size;
	if (section->type == ED_SHT_RELA)
		entry_size = layout.rela_size;

	/* Refuses a section of the wrong entry size, a size that is not whole entries, or a section outside the file. */
	if (section->entry_size != entry_size)
		fail("relocation entry size");
	if (section->size % entry_size != 0)
		fail("relocation section size");
	require_range("relocation section", section->offset, section->size);

	/* Chooses the table that names the machine's relocation types. */
	names = relocation_table(header.machine);

	/* Writes the line of each relocation. */
	section_label = section_name(index);
	count = section->size / entry_size;
	for (i = 0; i < count; i++) {
		/* Reads the place and the packed symbol and type: r_offset then r_info, each a word of the class. */
		base = section->offset + i * entry_size;
		info = read_word(base + layout.word_size);
		type = read_rel_info_type(info);

		/* Looks the symbol's name up. */
		symbol = relocation_symbol_name(section->link, read_rel_info_symbol(info));

		/* Writes the section's name and the place being relocated. */
		emit_text("reloc ");
		emit_escaped(section_label);
		emit_label("offset");
		emit_hex(read_word(base));

		/* Writes the type, as its name and number when the machine names it. */
		type_name = NULL;
		if (names != NULL)
			type_name = find_name(names, type);
		if (type_name == NULL)
			type_name = "UNKNOWN";
		emit_label("type");
		emit_text(type_name);
		emit_text("(");
		emit_dec(type);
		emit_text(")");

		/* Writes the quoted symbol name. */
		emit_label("symbol");
		emit_quoted(symbol);

		/* Writes the addend of a relocation that has one, as a signed value of the class's word size; a REL entry has none. */
		if (section->type == ED_SHT_RELA) {
			emit_label("addend");
			if (file_is_64)
				emit_signed((int64_t)read_u64(base + 16));
			else
				emit_signed((int64_t)(int32_t)read_u32(base + 8));
		}

		/* Ends the line. */
		emit_newline();
	}
}

/*
 * Writes one line for each segment, and the interpreter path of an
 * interpreter segment.
 */
static void
dump_segments(void)
{
	struct dump_segment segment;
	uint64_t i;
	uint64_t base;
	const char *path;
	uint64_t position;
	uint64_t end;

	/* Writes nothing for a file with no program header table. */
	if (header.program_count == 0)
		return;

	/* Requires the table to have an offset, and to lie inside the file. */
	if (header.program_offset == 0)
		fail("program header offset");
	require_range("program header table", header.program_offset, header.program_count * layout.program_size);

	/* Writes the line of each segment. */
	for (i = 0; i < header.program_count; i++) {
		/* Reads the program header and writes its type. */
		base = header.program_offset + i * layout.program_size;
		read_segment(base, &segment);
		emit_text("segment ");
		emit_named(segment_type_names, segment.type);

		/* Writes where the segment is in the file and in memory. */
		emit_label("offset");
		emit_hex(segment.offset);
		emit_label("vaddr");
		emit_hex(segment.vaddr);
		emit_label("paddr");
		emit_hex(segment.paddr);
		emit_label("filesz");
		emit_hex(segment.file_size);
		emit_label("memsz");
		emit_hex(segment.memory_size);

		/* Writes the permissions and the alignment. */
		emit_label("flags");
		emit_flags(segment_flag_letters, segment.flags);
		emit_label("align");
		emit_hex(segment.align);

		/* Ends the line. */
		emit_newline();

		/* Writes the interpreter path of an interpreter segment. */
		if (segment.type == ED_PT_INTERP) {
			require_range("interpreter path", segment.offset, segment.file_size);
			position = segment.offset;
			end = segment.offset + segment.file_size;
			while (position < end && image[position] != 0)
				position++;
			if (position >= end)
				fail("interpreter path");
			path = (const char *)(image + segment.offset);
			emit_text("interp ");
			emit_quoted(path);
			emit_newline();
		}
	}
}

/*
 * Writes the dynamic sections and the hash tables.
 */
static void
dump_dynamic(void)
{
	uint64_t i;

	/* Writes each dynamic section, then each hash table. */
	for (i = 1; i < header.section_count; i++) {
		if (sections[i].type == ED_SHT_DYNAMIC)
			dump_dynamic_section(i);
	}
	for (i = 1; i < header.section_count; i++) {
		if (sections[i].type == ED_SHT_HASH)
			dump_hash_section(i);
	}
}

/*
 * Writes one line for each entry of a dynamic section, up to and
 * including the DT_NULL entry that must end it.
 */
static void
dump_dynamic_section(
	uint64_t index)
{
	const struct dump_section *section;
	const char *text;
	uint64_t count;
	uint64_t i;
	uint64_t base;
	uint64_t tag;
	uint64_t value;

	/* Refuses a section of the wrong entry size, a size that is not whole entries, or a section outside the file. */
	section = &sections[index];
	if (section->entry_size != layout.dynamic_size)
		fail("dynamic entry size");
	if (section->size % layout.dynamic_size != 0)
		fail("dynamic section size");
	require_range("dynamic section", section->offset, section->size);

	/* Writes the line of each entry until the DT_NULL entry. */
	count = section->size / layout.dynamic_size;
	for (i = 0; i < count; i++) {
		/* Reads the tag and the value, each a word of the class, and writes the tag's name. */
		base = section->offset + i * layout.dynamic_size;
		tag = read_word(base);
		value = read_word(base + layout.word_size);
		emit_text("dynamic ");
		emit_named(dynamic_tag_names, tag);
		emit_text(" ");

		/* Writes the value: a quoted string for a library or path name, a number for the rest. */
		if (tag == ED_DT_NEEDED ||
		    tag == ED_DT_SONAME ||
		    tag == ED_DT_RPATH ||
		    tag == ED_DT_RUNPATH) {
			text = section_string(section->link, value, "dynamic string");
			emit_quoted(text);
		} else {
			emit_hex(value);
		}

		/* Ends the line. */
		emit_newline();

		/* Stops after the entry that ends the section. */
		if (tag == ED_DT_NULL)
			return;
	}

	/* Refuses a dynamic section that has no DT_NULL entry. */
	fail("dynamic terminator");
}

/*
 * Reports the hash of a symbol name by the function of the generic ABI.
 *
 * Procedure referenced: [GABI] Figure 5-13 (Hashing Function), written
 * with 32-bit arithmetic.
 */
static uint64_t
hash_name(
	const char *name)
{
	uint64_t hash;
	uint64_t high;
	const unsigned char *position;

	/* Folds each byte into the hash, four bits at a time. */
	hash = 0;
	for (position = (const unsigned char *)name; *position != '\0'; position++) {
		hash = ((hash << 4) + *position) & 0xffffffffUL;
		high = hash & 0xf0000000UL;
		if (high != 0)
			hash = hash ^ (high >> 24);
		hash = hash & ~high & 0xffffffffUL;
	}

	/* Reports the hash. */
	return hash;
}

/*
 * Reports whether the hash table finds a symbol of that name: the bucket
 * the name hashes to is followed through the chain until a symbol of the
 * same name turns up.
 */
static int
hash_lookup(
	const struct dump_section *hash,
	const struct dump_section *symbols,
	const char *name,
	uint64_t nbucket,
	uint64_t nchain)
{
	uint64_t index;
	uint64_t steps;
	uint64_t chain_offset;
	const char *candidate;
	int different;

	/* Starts at the first symbol of the bucket the name hashes to. */
	index = read_u32(hash->offset + 8 + (hash_name(name) % nbucket) * 4);
	chain_offset = hash->offset + 8 + nbucket * 4;

	/* Follows the chain, at most as long as the table, so a loop cannot hang the tool. */
	for (steps = 0; index != 0 && steps <= nchain; steps++) {
		candidate = section_string(symbols->link, read_u32(symbols->offset + index * layout.symbol_size), "symbol name");
		different = strcmp(candidate, name);

		/* Reports a hit when the names are the same. */
		if (different == 0)
			return 1;

		/* Moves to the next symbol of the chain. */
		index = read_u32(chain_offset + index * 4);
	}

	/* Reports that the chain ended without the symbol. */
	return 0;
}

/*
 * Writes the line of a hash table and checks it.
 *
 * The table must lie inside the file, every bucket and chain value must be
 * a symbol number, the chain count must equal the number of symbols of the
 * linked symbol table, and every named symbol must be found.
 */
static void
dump_hash_section(
	uint64_t index)
{
	const struct dump_section *section;
	const struct dump_section *symbols;
	const char *name;
	uint64_t nbucket;
	uint64_t nchain;
	uint64_t i;
	int found;

	/* Requires room for the two counts, then reads them. */
	section = &sections[index];
	require_range("hash table", section->offset, 8);
	nbucket = read_u32(section->offset);
	nchain = read_u32(section->offset + 4);

	/* Requires the buckets and the chain to lie inside the section and the file. */
	if (8 + (nbucket + nchain) * 4 > section->size)
		fail("hash table");
	require_range("hash table", section->offset, section->size);

	/* Writes the line. */
	emit_text("hash");
	emit_label("nbucket");
	emit_dec(nbucket);
	emit_label("nchain");
	emit_dec(nchain);
	emit_newline();

	/* Requires every bucket and chain value to be a symbol number. */
	for (i = 0; i < nbucket + nchain; i++) {
		if (read_u32(section->offset + 8 + i * 4) >= nchain)
			fail("hash entry");
	}

	/* Checks the linked symbol table and requires it to have one symbol for each chain entry. */
	symbols = symbol_table_section(section->link, "hash symbol table");
	if (symbols->size / layout.symbol_size != nchain)
		fail("hash chain count");

	/* Looks every named symbol up through the table. */
	for (i = 1; i < nchain; i++) {
		name = section_string(symbols->link, read_u32(symbols->offset + i * layout.symbol_size), "symbol name");
		if (name[0] != '\0') {
			/* Refuses a table with no buckets that has named symbols. */
			if (nbucket == 0)
				fail("hash lookup");
			found = hash_lookup(section, symbols, name, nbucket, nchain);
			if (!found)
				fail("hash lookup");
		}
	}
}

/*
 * Writes the bytes of the first section whose name is options.hex_name,
 * sixteen to a line.
 */
static void
dump_hex(void)
{
	uint64_t i;
	uint64_t found;
	uint64_t offset;
	uint64_t length;
	uint64_t line;
	uint64_t column;
	int different;
	const char *name;
	char buffer[24];

	/* Looks for the section by name. */
	found = 0;
	for (i = 1; i < header.section_count && found == 0; i++) {
		name = section_name(i);
		different = strcmp(name, options.hex_name);
		if (different == 0)
			found = i;
	}

	/* Refuses a name no section has, after the lines already written. */
	if (found == 0) {
		fflush(stdout);
		fprintf(stderr, "elfdump: no section %s\n", options.hex_name);
		exit(1);
	}

	/* Writes a section that takes no space in the file as a single line saying so. */
	if (sections[found].type == ED_SHT_NOBITS) {
		emit_text("hex ");
		emit_escaped(options.hex_name);
		emit_text(" nobits");
		emit_newline();
		return;
	}

	/* Requires the section's bytes to lie inside the file. */
	require_range("section data", sections[found].offset, sections[found].size);

	/* Writes the section's bytes, sixteen to a line, each line with its offset. */
	length = sections[found].size;
	for (line = 0; line < length; line += 16) {
		format_number(buffer, line, 16, 4);
		emit_text("hex ");
		emit_escaped(options.hex_name);
		emit_text(" ");
		emit_text(buffer);
		emit_text(":");
		for (column = 0; column < 16 && line + column < length; column++) {
			offset = sections[found].offset + line + column;
			format_number(buffer, image[offset], 16, 2);
			emit_text(" ");
			emit_text(buffer);
		}
		emit_newline();
	}
}
