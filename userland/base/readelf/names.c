/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the name tables of the zedBSD readelf command.
 */

#include "userland/base/common/elf_file.h"
#include "userland/base/readelf/readelf.h"

#include <stddef.h>
#include <stdint.h>

/*
 * One row of a name table: a number of an ELF file and the name the
 * specifications give it.
 */
struct name_entry {
	int64_t value;
	const char *name;
};

/*
 * The machines the tool describes.
 *
 * Values referenced: [GABI] the e_machine table of the ELF Header section
 * (EM_386, EM_68K, EM_PPC, EM_PPC64), [X64] the ELF Header section
 * (EM_X86_64), [AAELF64] the ELF Header section (EM_AARCH64) and
 * [RVPSABI] the ELF Header section (EM_RISCV).  The descriptions are the
 * ones the build files look for.
 */
static const struct name_entry machine_names[] = {
	{ELF_FILE_EM_386, "Intel 80386"},
	{ELF_FILE_EM_68K, "MC68000"},
	{ELF_FILE_EM_PPC, "PowerPC"},
	{ELF_FILE_EM_PPC64, "PowerPC64"},
	{ELF_FILE_EM_X86_64, "Advanced Micro Devices X86-64"},
	{ELF_FILE_EM_AARCH64, "AArch64"},
	{ELF_FILE_EM_RISCV, "RISC-V"}
};

/*
 * The section types.
 *
 * Values referenced: [GABI] Figure 4-9 (Section Types, sh_type).
 */
static const struct name_entry section_type_names[] = {
	{ELF_FILE_SHT_NULL, "NULL"},
	{ELF_FILE_SHT_PROGBITS, "PROGBITS"},
	{ELF_FILE_SHT_SYMTAB, "SYMTAB"},
	{ELF_FILE_SHT_STRTAB, "STRTAB"},
	{ELF_FILE_SHT_RELA, "RELA"},
	{ELF_FILE_SHT_HASH, "HASH"},
	{ELF_FILE_SHT_DYNAMIC, "DYNAMIC"},
	{ELF_FILE_SHT_NOTE, "NOTE"},
	{ELF_FILE_SHT_NOBITS, "NOBITS"},
	{ELF_FILE_SHT_REL, "REL"},
	{ELF_FILE_SHT_SHLIB, "SHLIB"},
	{ELF_FILE_SHT_DYNSYM, "DYNSYM"},
	{ELF_FILE_SHT_INIT_ARRAY, "INIT_ARRAY"},
	{ELF_FILE_SHT_FINI_ARRAY, "FINI_ARRAY"},
	{ELF_FILE_SHT_PREINIT_ARRAY, "PREINIT_ARRAY"},
	{ELF_FILE_SHT_GROUP, "GROUP"},
	{ELF_FILE_SHT_SYMTAB_SHNDX, "SYMTAB_SHNDX"}
};

/*
 * The segment types.
 *
 * Values referenced: [GABI] Figure 5-2 (Segment Types, p_type).
 */
static const struct name_entry segment_type_names[] = {
	{ELF_FILE_PT_NULL, "NULL"},
	{ELF_FILE_PT_LOAD, "LOAD"},
	{ELF_FILE_PT_DYNAMIC, "DYNAMIC"},
	{ELF_FILE_PT_INTERP, "INTERP"},
	{ELF_FILE_PT_NOTE, "NOTE"},
	{ELF_FILE_PT_SHLIB, "SHLIB"},
	{ELF_FILE_PT_PHDR, "PHDR"},
	{ELF_FILE_PT_TLS, "TLS"}
};

/*
 * The dynamic array tags.
 *
 * Values referenced: [GABI] Figure 5-10 (Dynamic Array Tags, d_tag).
 */
static const struct name_entry dynamic_tag_names[] = {
	{ELF_FILE_DT_NULL, "NULL"},
	{ELF_FILE_DT_NEEDED, "NEEDED"},
	{ELF_FILE_DT_PLTRELSZ, "PLTRELSZ"},
	{ELF_FILE_DT_PLTGOT, "PLTGOT"},
	{ELF_FILE_DT_HASH, "HASH"},
	{ELF_FILE_DT_STRTAB, "STRTAB"},
	{ELF_FILE_DT_SYMTAB, "SYMTAB"},
	{ELF_FILE_DT_RELA, "RELA"},
	{ELF_FILE_DT_RELASZ, "RELASZ"},
	{ELF_FILE_DT_RELAENT, "RELAENT"},
	{ELF_FILE_DT_STRSZ, "STRSZ"},
	{ELF_FILE_DT_SYMENT, "SYMENT"},
	{ELF_FILE_DT_INIT, "INIT"},
	{ELF_FILE_DT_FINI, "FINI"},
	{ELF_FILE_DT_SONAME, "SONAME"},
	{ELF_FILE_DT_RPATH, "RPATH"},
	{ELF_FILE_DT_SYMBOLIC, "SYMBOLIC"},
	{ELF_FILE_DT_REL, "REL"},
	{ELF_FILE_DT_RELSZ, "RELSZ"},
	{ELF_FILE_DT_RELENT, "RELENT"},
	{ELF_FILE_DT_PLTREL, "PLTREL"},
	{ELF_FILE_DT_DEBUG, "DEBUG"},
	{ELF_FILE_DT_TEXTREL, "TEXTREL"},
	{ELF_FILE_DT_JMPREL, "JMPREL"},
	{ELF_FILE_DT_BIND_NOW, "BIND_NOW"},
	{ELF_FILE_DT_INIT_ARRAY, "INIT_ARRAY"},
	{ELF_FILE_DT_FINI_ARRAY, "FINI_ARRAY"},
	{ELF_FILE_DT_INIT_ARRAYSZ, "INIT_ARRAYSZ"},
	{ELF_FILE_DT_FINI_ARRAYSZ, "FINI_ARRAYSZ"},
	{ELF_FILE_DT_RUNPATH, "RUNPATH"},
	{ELF_FILE_DT_FLAGS, "FLAGS"},
	{ELF_FILE_DT_PREINIT_ARRAY, "PREINIT_ARRAY"},
	{ELF_FILE_DT_PREINIT_ARRAYSZ, "PREINIT_ARRAYSZ"}
};

/*
 * The x86_64 relocation types.
 *
 * Values referenced: [X64] Section 4.4.1 Table 4.10 (Relocation Types),
 * including R_X86_64_RELATIVE64 (the ILP32 form of RELATIVE) and
 * R_X86_64_GOTPCRELX and R_X86_64_REX_GOTPCRELX of the later revisions of the
 * table.
 */
static const struct name_entry relocation_x86_64_names[] = {
	{0, "R_X86_64_NONE"},
	{1, "R_X86_64_64"},
	{2, "R_X86_64_PC32"},
	{3, "R_X86_64_GOT32"},
	{4, "R_X86_64_PLT32"},
	{5, "R_X86_64_COPY"},
	{6, "R_X86_64_GLOB_DAT"},
	{7, "R_X86_64_JUMP_SLOT"},
	{8, "R_X86_64_RELATIVE"},
	{9, "R_X86_64_GOTPCREL"},
	{10, "R_X86_64_32"},
	{11, "R_X86_64_32S"},
	{12, "R_X86_64_16"},
	{13, "R_X86_64_PC16"},
	{14, "R_X86_64_8"},
	{15, "R_X86_64_PC8"},
	{16, "R_X86_64_DTPMOD64"},
	{17, "R_X86_64_DTPOFF64"},
	{18, "R_X86_64_TPOFF64"},
	{19, "R_X86_64_TLSGD"},
	{20, "R_X86_64_TLSLD"},
	{21, "R_X86_64_DTPOFF32"},
	{22, "R_X86_64_GOTTPOFF"},
	{23, "R_X86_64_TPOFF32"},
	{24, "R_X86_64_PC64"},
	{25, "R_X86_64_GOTOFF64"},
	{26, "R_X86_64_GOTPC32"},
	{27, "R_X86_64_GOT64"},
	{28, "R_X86_64_GOTPCREL64"},
	{29, "R_X86_64_GOTPC64"},
	{30, "R_X86_64_GOTPLT64"},
	{31, "R_X86_64_PLTOFF64"},
	{32, "R_X86_64_SIZE32"},
	{33, "R_X86_64_SIZE64"},
	{34, "R_X86_64_GOTPC32_TLSDESC"},
	{35, "R_X86_64_TLSDESC_CALL"},
	{36, "R_X86_64_TLSDESC"},
	{37, "R_X86_64_IRELATIVE"},
	{38, "R_X86_64_RELATIVE64"},
	{41, "R_X86_64_GOTPCRELX"},
	{42, "R_X86_64_REX_GOTPCRELX"}
};

/*
 * The symbol types.
 *
 * Values referenced: [GABI] Figure 4-20 (Symbol Types).
 */
static const struct name_entry symbol_type_names[] = {
	{ELF_FILE_STT_NOTYPE, "NOTYPE"},
	{ELF_FILE_STT_OBJECT, "OBJECT"},
	{ELF_FILE_STT_FUNC, "FUNC"},
	{ELF_FILE_STT_SECTION, "SECTION"},
	{ELF_FILE_STT_FILE, "FILE"},
	{ELF_FILE_STT_COMMON, "COMMON"},
	{ELF_FILE_STT_TLS, "TLS"}
};

/*
 * The symbol bindings.
 *
 * Values referenced: [GABI] Figure 4-19 (Symbol Binding).
 */
static const struct name_entry symbol_bind_names[] = {
	{ELF_FILE_STB_LOCAL, "LOCAL"},
	{ELF_FILE_STB_GLOBAL, "GLOBAL"},
	{ELF_FILE_STB_WEAK, "WEAK"}
};

/*
 * The symbol visibilities.
 *
 * Values referenced: [GABI] Figure 4-21 (Symbol Visibility).
 */
static const struct name_entry visibility_names[] = {
	{ELF_FILE_STV_DEFAULT, "DEFAULT"},
	{ELF_FILE_STV_INTERNAL, "INTERNAL"},
	{ELF_FILE_STV_HIDDEN, "HIDDEN"},
	{ELF_FILE_STV_PROTECTED, "PROTECTED"}
};

static const char *lookup_name(const struct name_entry *table, size_t count, int64_t value);

/*
 * Names a machine, the value of e_machine.
 */
const char *
readelf_name_machine(
	uint16_t machine)
{
	const char *name;

	/* Looks the machine up in the table of described machines. */
	name = lookup_name(machine_names,
			   sizeof(machine_names) / sizeof(machine_names[0]),
			   machine);

	/* Succeeded: reports the description, or NULL for an unknown machine. */
	return name;
}

/*
 * Names a section type, the value of sh_type.
 */
const char *
readelf_name_section_type(
	uint32_t type)
{
	const char *name;

	/* Looks the section type up in the table of section types. */
	name = lookup_name(section_type_names,
			   sizeof(section_type_names) / sizeof(section_type_names[0]),
			   type);

	/* Succeeded: reports the name, or NULL for an unknown type. */
	return name;
}

/*
 * Names a segment type, the value of p_type.
 */
const char *
readelf_name_segment_type(
	uint32_t type)
{
	const char *name;

	/* Looks the segment type up in the table of segment types. */
	name = lookup_name(segment_type_names,
			   sizeof(segment_type_names) / sizeof(segment_type_names[0]),
			   type);

	/* Succeeded: reports the name, or NULL for an unknown type. */
	return name;
}

/*
 * Names a dynamic array tag, the value of d_tag.
 */
const char *
readelf_name_dynamic_tag(
	int64_t tag)
{
	const char *name;

	/* Looks the tag up in the table of dynamic array tags. */
	name = lookup_name(dynamic_tag_names,
			   sizeof(dynamic_tag_names) / sizeof(dynamic_tag_names[0]),
			   tag);

	/* Succeeded: reports the name, or NULL for an unknown tag. */
	return name;
}

/*
 * Names a relocation type of a machine, the low half of r_info.
 */
const char *
readelf_name_relocation(
	uint16_t machine,
	uint32_t type)
{
	const char *name;

	/* Refuses a machine that has no relocation table here. */
	if (machine != ELF_FILE_EM_X86_64)
		return NULL;

	/* Looks the relocation type up in the x86_64 table. */
	name = lookup_name(relocation_x86_64_names,
			   sizeof(relocation_x86_64_names) / sizeof(relocation_x86_64_names[0]),
			   type);

	/* Succeeded: reports the name, or NULL for an unknown type. */
	return name;
}

/*
 * Names a symbol type, the low half of st_info.
 */
const char *
readelf_name_symbol_type(
	unsigned type)
{
	const char *name;

	/* Looks the symbol type up in the table of symbol types. */
	name = lookup_name(symbol_type_names,
			   sizeof(symbol_type_names) / sizeof(symbol_type_names[0]),
			   type);

	/* Succeeded: reports the name, or NULL for an unknown type. */
	return name;
}

/*
 * Names a symbol binding, the high half of st_info.
 */
const char *
readelf_name_symbol_bind(
	unsigned bind)
{
	const char *name;

	/* Looks the binding up in the table of symbol bindings. */
	name = lookup_name(symbol_bind_names,
			   sizeof(symbol_bind_names) / sizeof(symbol_bind_names[0]),
			   bind);

	/* Succeeded: reports the name, or NULL for an unknown binding. */
	return name;
}

/*
 * Names a symbol visibility, the low two bits of st_other.
 */
const char *
readelf_name_visibility(
	unsigned visibility)
{
	const char *name;

	/* Looks the visibility up in the table of visibilities. */
	name = lookup_name(visibility_names,
			   sizeof(visibility_names) / sizeof(visibility_names[0]),
			   visibility);

	/* Succeeded: reports the name, or NULL for an unknown visibility. */
	return name;
}

/* Finds the name of a value in a table, or NULL when the table lacks it. */
static const char *
lookup_name(
	const struct name_entry *table,
	size_t count,
	int64_t value)
{
	size_t index;

	/* Searches the table for a row of this value. */
	for (index = 0;
	     index < count;
	     index++) {
		if (table[index].value == value)
			return table[index].name;
	}

	/* No row has this value. */
	return NULL;
}
