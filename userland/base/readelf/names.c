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
 * The i386 relocation types.
 *
 * Values referenced: [I386ABI] 1.0, 4.4.1 Table 4.9 (Relocation Types), with the thread-local
 * storage relocations (TLS_TPOFF to TLS_DESC and IRELATIVE) and GOT32X of the later
 * revisions of the table.
 */
static const struct name_entry relocation_i386_names[] = {
	{0, "R_386_NONE"},
	{1, "R_386_32"},
	{2, "R_386_PC32"},
	{3, "R_386_GOT32"},
	{4, "R_386_PLT32"},
	{5, "R_386_COPY"},
	{6, "R_386_GLOB_DAT"},
	{7, "R_386_JUMP_SLOT"},
	{8, "R_386_RELATIVE"},
	{9, "R_386_GOTOFF"},
	{10, "R_386_GOTPC"},
	{14, "R_386_TLS_TPOFF"},
	{15, "R_386_TLS_IE"},
	{16, "R_386_TLS_GOTIE"},
	{17, "R_386_TLS_LE"},
	{18, "R_386_TLS_GD"},
	{19, "R_386_TLS_LDM"},
	{20, "R_386_16"},
	{21, "R_386_PC16"},
	{22, "R_386_8"},
	{23, "R_386_PC8"},
	{24, "R_386_TLS_GD_32"},
	{25, "R_386_TLS_GD_PUSH"},
	{26, "R_386_TLS_GD_CALL"},
	{27, "R_386_TLS_GD_POP"},
	{28, "R_386_TLS_LDM_32"},
	{29, "R_386_TLS_LDM_PUSH"},
	{30, "R_386_TLS_LDM_CALL"},
	{31, "R_386_TLS_LDM_POP"},
	{32, "R_386_TLS_LDO_32"},
	{33, "R_386_TLS_IE_32"},
	{34, "R_386_TLS_LE_32"},
	{35, "R_386_TLS_DTPMOD32"},
	{36, "R_386_TLS_DTPOFF32"},
	{37, "R_386_TLS_TPOFF32"},
	{38, "R_386_SIZE32"},
	{39, "R_386_TLS_GOTDESC"},
	{40, "R_386_TLS_DESC_CALL"},
	{41, "R_386_TLS_DESC"},
	{42, "R_386_IRELATIVE"},
	{43, "R_386_GOT32X"}
};

/*
 * The AArch64 relocation types.
 *
 * Values referenced: [AAELF64] 2026Q3, the Relocation section: static data,
 * static miscellaneous, static AArch64 (instruction), thread-local storage and
 * dynamic relocations.  Both 0 and 256 name the null relocation.
 */
static const struct name_entry relocation_aarch64_names[] = {
	{0, "R_AARCH64_NONE"},
	{256, "R_AARCH64_NONE"},
	{257, "R_AARCH64_ABS64"},
	{258, "R_AARCH64_ABS32"},
	{259, "R_AARCH64_ABS16"},
	{260, "R_AARCH64_PREL64"},
	{261, "R_AARCH64_PREL32"},
	{262, "R_AARCH64_PREL16"},
	{263, "R_AARCH64_MOVW_UABS_G0"},
	{264, "R_AARCH64_MOVW_UABS_G0_NC"},
	{265, "R_AARCH64_MOVW_UABS_G1"},
	{266, "R_AARCH64_MOVW_UABS_G1_NC"},
	{267, "R_AARCH64_MOVW_UABS_G2"},
	{268, "R_AARCH64_MOVW_UABS_G2_NC"},
	{269, "R_AARCH64_MOVW_UABS_G3"},
	{270, "R_AARCH64_MOVW_SABS_G0"},
	{271, "R_AARCH64_MOVW_SABS_G1"},
	{272, "R_AARCH64_MOVW_SABS_G2"},
	{273, "R_AARCH64_LD_PREL_LO19"},
	{274, "R_AARCH64_ADR_PREL_LO21"},
	{275, "R_AARCH64_ADR_PREL_PG_HI21"},
	{276, "R_AARCH64_ADR_PREL_PG_HI21_NC"},
	{277, "R_AARCH64_ADD_ABS_LO12_NC"},
	{278, "R_AARCH64_LDST8_ABS_LO12_NC"},
	{279, "R_AARCH64_TSTBR14"},
	{280, "R_AARCH64_CONDBR19"},
	{282, "R_AARCH64_JUMP26"},
	{283, "R_AARCH64_CALL26"},
	{284, "R_AARCH64_LDST16_ABS_LO12_NC"},
	{285, "R_AARCH64_LDST32_ABS_LO12_NC"},
	{286, "R_AARCH64_LDST64_ABS_LO12_NC"},
	{287, "R_AARCH64_MOVW_PREL_G0"},
	{288, "R_AARCH64_MOVW_PREL_G0_NC"},
	{289, "R_AARCH64_MOVW_PREL_G1"},
	{290, "R_AARCH64_MOVW_PREL_G1_NC"},
	{291, "R_AARCH64_MOVW_PREL_G2"},
	{292, "R_AARCH64_MOVW_PREL_G2_NC"},
	{293, "R_AARCH64_MOVW_PREL_G3"},
	{299, "R_AARCH64_LDST128_ABS_LO12_NC"},
	{300, "R_AARCH64_MOVW_GOTOFF_G0"},
	{301, "R_AARCH64_MOVW_GOTOFF_G0_NC"},
	{302, "R_AARCH64_MOVW_GOTOFF_G1"},
	{303, "R_AARCH64_MOVW_GOTOFF_G1_NC"},
	{304, "R_AARCH64_MOVW_GOTOFF_G2"},
	{305, "R_AARCH64_MOVW_GOTOFF_G2_NC"},
	{306, "R_AARCH64_MOVW_GOTOFF_G3"},
	{307, "R_AARCH64_GOTREL64"},
	{308, "R_AARCH64_GOTREL32"},
	{309, "R_AARCH64_GOT_LD_PREL19"},
	{310, "R_AARCH64_LD64_GOTOFF_LO15"},
	{311, "R_AARCH64_ADR_GOT_PAGE"},
	{312, "R_AARCH64_LD64_GOT_LO12_NC"},
	{313, "R_AARCH64_LD64_GOTPAGE_LO15"},
	{314, "R_AARCH64_PLT32"},
	{512, "R_AARCH64_TLSGD_ADR_PREL21"},
	{513, "R_AARCH64_TLSGD_ADR_PAGE21"},
	{514, "R_AARCH64_TLSGD_ADD_LO12_NC"},
	{515, "R_AARCH64_TLSGD_MOVW_G1"},
	{516, "R_AARCH64_TLSGD_MOVW_G0_NC"},
	{517, "R_AARCH64_TLSLD_ADR_PREL21"},
	{518, "R_AARCH64_TLSLD_ADR_PAGE21"},
	{519, "R_AARCH64_TLSLD_ADD_LO12_NC"},
	{520, "R_AARCH64_TLSLD_MOVW_G1"},
	{521, "R_AARCH64_TLSLD_MOVW_G0_NC"},
	{522, "R_AARCH64_TLSLD_LD_PREL19"},
	{523, "R_AARCH64_TLSLD_MOVW_DTPREL_G2"},
	{524, "R_AARCH64_TLSLD_MOVW_DTPREL_G1"},
	{525, "R_AARCH64_TLSLD_MOVW_DTPREL_G1_NC"},
	{526, "R_AARCH64_TLSLD_MOVW_DTPREL_G0"},
	{527, "R_AARCH64_TLSLD_MOVW_DTPREL_G0_NC"},
	{528, "R_AARCH64_TLSLD_ADD_DTPREL_HI12"},
	{529, "R_AARCH64_TLSLD_ADD_DTPREL_LO12"},
	{530, "R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC"},
	{531, "R_AARCH64_TLSLD_LDST8_DTPREL_LO12"},
	{532, "R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC"},
	{533, "R_AARCH64_TLSLD_LDST16_DTPREL_LO12"},
	{534, "R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC"},
	{535, "R_AARCH64_TLSLD_LDST32_DTPREL_LO12"},
	{536, "R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC"},
	{537, "R_AARCH64_TLSLD_LDST64_DTPREL_LO12"},
	{538, "R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC"},
	{539, "R_AARCH64_TLSIE_MOVW_GOTTPREL_G1"},
	{540, "R_AARCH64_TLSIE_MOVW_GOTTPREL_G0_NC"},
	{541, "R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21"},
	{542, "R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC"},
	{543, "R_AARCH64_TLSIE_LD_GOTTPREL_PREL19"},
	{544, "R_AARCH64_TLSLE_MOVW_TPREL_G2"},
	{545, "R_AARCH64_TLSLE_MOVW_TPREL_G1"},
	{546, "R_AARCH64_TLSLE_MOVW_TPREL_G1_NC"},
	{547, "R_AARCH64_TLSLE_MOVW_TPREL_G0"},
	{548, "R_AARCH64_TLSLE_MOVW_TPREL_G0_NC"},
	{549, "R_AARCH64_TLSLE_ADD_TPREL_HI12"},
	{550, "R_AARCH64_TLSLE_ADD_TPREL_LO12"},
	{551, "R_AARCH64_TLSLE_ADD_TPREL_LO12_NC"},
	{552, "R_AARCH64_TLSLE_LDST8_TPREL_LO12"},
	{553, "R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC"},
	{554, "R_AARCH64_TLSLE_LDST16_TPREL_LO12"},
	{555, "R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC"},
	{556, "R_AARCH64_TLSLE_LDST32_TPREL_LO12"},
	{557, "R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC"},
	{558, "R_AARCH64_TLSLE_LDST64_TPREL_LO12"},
	{559, "R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC"},
	{560, "R_AARCH64_TLSDESC_LD_PREL19"},
	{561, "R_AARCH64_TLSDESC_ADR_PREL21"},
	{562, "R_AARCH64_TLSDESC_ADR_PAGE21"},
	{563, "R_AARCH64_TLSDESC_LD64_LO12"},
	{564, "R_AARCH64_TLSDESC_ADD_LO12"},
	{565, "R_AARCH64_TLSDESC_OFF_G1"},
	{566, "R_AARCH64_TLSDESC_OFF_G0_NC"},
	{567, "R_AARCH64_TLSDESC_LDR"},
	{568, "R_AARCH64_TLSDESC_ADD"},
	{569, "R_AARCH64_TLSDESC_CALL"},
	{570, "R_AARCH64_TLSLE_LDST128_TPREL_LO12"},
	{571, "R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC"},
	{572, "R_AARCH64_TLSLD_LDST128_DTPREL_LO12"},
	{573, "R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC"},
	{1024, "R_AARCH64_COPY"},
	{1025, "R_AARCH64_GLOB_DAT"},
	{1026, "R_AARCH64_JUMP_SLOT"},
	{1027, "R_AARCH64_RELATIVE"},
	{1028, "R_AARCH64_TLS_DTPMOD"},
	{1029, "R_AARCH64_TLS_DTPREL"},
	{1030, "R_AARCH64_TLS_TPREL"},
	{1031, "R_AARCH64_TLSDESC"},
	{1032, "R_AARCH64_IRELATIVE"}
};

/*
 * The RISC-V relocation types.
 *
 * Values referenced: [RVPSABI] v1.0, Relocations, Table 9 (ELF relocation types),
 * with the TLS descriptor relocations and the later additions (PLT32, SET_ULEB128,
 * SUB_ULEB128) of the later revisions.
 */
static const struct name_entry relocation_riscv_names[] = {
	{0, "R_RISCV_NONE"},
	{1, "R_RISCV_32"},
	{2, "R_RISCV_64"},
	{3, "R_RISCV_RELATIVE"},
	{4, "R_RISCV_COPY"},
	{5, "R_RISCV_JUMP_SLOT"},
	{6, "R_RISCV_TLS_DTPMOD32"},
	{7, "R_RISCV_TLS_DTPMOD64"},
	{8, "R_RISCV_TLS_DTPREL32"},
	{9, "R_RISCV_TLS_DTPREL64"},
	{10, "R_RISCV_TLS_TPREL32"},
	{11, "R_RISCV_TLS_TPREL64"},
	{12, "R_RISCV_TLSDESC"},
	{16, "R_RISCV_BRANCH"},
	{17, "R_RISCV_JAL"},
	{18, "R_RISCV_CALL"},
	{19, "R_RISCV_CALL_PLT"},
	{20, "R_RISCV_GOT_HI20"},
	{21, "R_RISCV_TLS_GOT_HI20"},
	{22, "R_RISCV_TLS_GD_HI20"},
	{23, "R_RISCV_PCREL_HI20"},
	{24, "R_RISCV_PCREL_LO12_I"},
	{25, "R_RISCV_PCREL_LO12_S"},
	{26, "R_RISCV_HI20"},
	{27, "R_RISCV_LO12_I"},
	{28, "R_RISCV_LO12_S"},
	{29, "R_RISCV_TPREL_HI20"},
	{30, "R_RISCV_TPREL_LO12_I"},
	{31, "R_RISCV_TPREL_LO12_S"},
	{32, "R_RISCV_TPREL_ADD"},
	{33, "R_RISCV_ADD8"},
	{34, "R_RISCV_ADD16"},
	{35, "R_RISCV_ADD32"},
	{36, "R_RISCV_ADD64"},
	{37, "R_RISCV_SUB8"},
	{38, "R_RISCV_SUB16"},
	{39, "R_RISCV_SUB32"},
	{40, "R_RISCV_SUB64"},
	{41, "R_RISCV_GNU_VTINHERIT"},
	{42, "R_RISCV_GNU_VTENTRY"},
	{43, "R_RISCV_ALIGN"},
	{44, "R_RISCV_RVC_BRANCH"},
	{45, "R_RISCV_RVC_JUMP"},
	{46, "R_RISCV_RVC_LUI"},
	{51, "R_RISCV_RELAX"},
	{52, "R_RISCV_SUB6"},
	{53, "R_RISCV_SET6"},
	{54, "R_RISCV_SET8"},
	{55, "R_RISCV_SET16"},
	{56, "R_RISCV_SET32"},
	{57, "R_RISCV_32_PCREL"},
	{58, "R_RISCV_IRELATIVE"},
	{59, "R_RISCV_PLT32"},
	{60, "R_RISCV_SET_ULEB128"},
	{61, "R_RISCV_SUB_ULEB128"},
	{62, "R_RISCV_TLSDESC_HI20"},
	{63, "R_RISCV_TLSDESC_LOAD_LO12"},
	{64, "R_RISCV_TLSDESC_ADD_LO12"},
	{65, "R_RISCV_TLSDESC_CALL"}
};

/*
 * The 32-bit PowerPC relocation types.
 *
 * Values referenced: [PPC32ABI] 1.0, 4.13.5 (Table 4-9: Relocation Types), with the
 * thread-local storage relocations (Table 4-36), R_PPC_REL16* and R_PPC_IRELATIVE.
 */
static const struct name_entry relocation_ppc_names[] = {
	{0, "R_PPC_NONE"},
	{1, "R_PPC_ADDR32"},
	{2, "R_PPC_ADDR24"},
	{3, "R_PPC_ADDR16"},
	{4, "R_PPC_ADDR16_LO"},
	{5, "R_PPC_ADDR16_HI"},
	{6, "R_PPC_ADDR16_HA"},
	{7, "R_PPC_ADDR14"},
	{8, "R_PPC_ADDR14_BRTAKEN"},
	{9, "R_PPC_ADDR14_BRNTAKEN"},
	{10, "R_PPC_REL24"},
	{11, "R_PPC_REL14"},
	{12, "R_PPC_REL14_BRTAKEN"},
	{13, "R_PPC_REL14_BRNTAKEN"},
	{14, "R_PPC_GOT16"},
	{15, "R_PPC_GOT16_LO"},
	{16, "R_PPC_GOT16_HI"},
	{17, "R_PPC_GOT16_HA"},
	{18, "R_PPC_PLTREL24"},
	{19, "R_PPC_COPY"},
	{20, "R_PPC_GLOB_DAT"},
	{21, "R_PPC_JMP_SLOT"},
	{22, "R_PPC_RELATIVE"},
	{23, "R_PPC_LOCAL24PC"},
	{24, "R_PPC_UADDR32"},
	{25, "R_PPC_UADDR16"},
	{26, "R_PPC_REL32"},
	{27, "R_PPC_PLT32"},
	{28, "R_PPC_PLTREL32"},
	{29, "R_PPC_PLT16_LO"},
	{30, "R_PPC_PLT16_HI"},
	{31, "R_PPC_PLT16_HA"},
	{32, "R_PPC_SDAREL16"},
	{33, "R_PPC_SECTOFF"},
	{34, "R_PPC_SECTOFF_LO"},
	{35, "R_PPC_SECTOFF_HI"},
	{36, "R_PPC_SECTOFF_HA"},
	{37, "R_PPC_ADDR30"},
	{67, "R_PPC_TLS"},
	{68, "R_PPC_DTPMOD32"},
	{69, "R_PPC_TPREL16"},
	{70, "R_PPC_TPREL16_LO"},
	{71, "R_PPC_TPREL16_HI"},
	{72, "R_PPC_TPREL16_HA"},
	{73, "R_PPC_TPREL32"},
	{74, "R_PPC_DTPREL16"},
	{75, "R_PPC_DTPREL16_LO"},
	{76, "R_PPC_DTPREL16_HI"},
	{77, "R_PPC_DTPREL16_HA"},
	{78, "R_PPC_DTPREL32"},
	{79, "R_PPC_GOT_TLSGD16"},
	{80, "R_PPC_GOT_TLSGD16_LO"},
	{81, "R_PPC_GOT_TLSGD16_HI"},
	{82, "R_PPC_GOT_TLSGD16_HA"},
	{83, "R_PPC_GOT_TLSLD16"},
	{84, "R_PPC_GOT_TLSLD16_LO"},
	{85, "R_PPC_GOT_TLSLD16_HI"},
	{86, "R_PPC_GOT_TLSLD16_HA"},
	{87, "R_PPC_GOT_TPREL16"},
	{88, "R_PPC_GOT_TPREL16_LO"},
	{89, "R_PPC_GOT_TPREL16_HI"},
	{90, "R_PPC_GOT_TPREL16_HA"},
	{91, "R_PPC_GOT_DTPREL16"},
	{92, "R_PPC_GOT_DTPREL16_LO"},
	{93, "R_PPC_GOT_DTPREL16_HI"},
	{94, "R_PPC_GOT_DTPREL16_HA"},
	{95, "R_PPC_TLSGD"},
	{96, "R_PPC_TLSLD"},
	{248, "R_PPC_IRELATIVE"},
	{249, "R_PPC_REL16"},
	{250, "R_PPC_REL16_LO"},
	{251, "R_PPC_REL16_HI"},
	{252, "R_PPC_REL16_HA"}
};

/*
 * The 64-bit PowerPC relocation types.
 *
 * Values referenced: [ELFV2] 1.5, 3.5.3 (Table 3.2: Relocation Types), including the
 * thread-local storage, TOC-relative, REL16* and prefixed-instruction (34-bit)
 * relocations.
 */
static const struct name_entry relocation_ppc64_names[] = {
	{0, "R_PPC64_NONE"},
	{1, "R_PPC64_ADDR32"},
	{2, "R_PPC64_ADDR24"},
	{3, "R_PPC64_ADDR16"},
	{4, "R_PPC64_ADDR16_LO"},
	{5, "R_PPC64_ADDR16_HI"},
	{6, "R_PPC64_ADDR16_HA"},
	{7, "R_PPC64_ADDR14"},
	{8, "R_PPC64_ADDR14_BRTAKEN"},
	{9, "R_PPC64_ADDR14_BRNTAKEN"},
	{10, "R_PPC64_REL24"},
	{11, "R_PPC64_REL14"},
	{12, "R_PPC64_REL14_BRTAKEN"},
	{13, "R_PPC64_REL14_BRNTAKEN"},
	{14, "R_PPC64_GOT16"},
	{15, "R_PPC64_GOT16_LO"},
	{16, "R_PPC64_GOT16_HI"},
	{17, "R_PPC64_GOT16_HA"},
	{19, "R_PPC64_COPY"},
	{20, "R_PPC64_GLOB_DAT"},
	{21, "R_PPC64_JMP_SLOT"},
	{22, "R_PPC64_RELATIVE"},
	{24, "R_PPC64_UADDR32"},
	{25, "R_PPC64_UADDR16"},
	{26, "R_PPC64_REL32"},
	{27, "R_PPC64_PLT32"},
	{28, "R_PPC64_PLTREL32"},
	{29, "R_PPC64_PLT16_LO"},
	{30, "R_PPC64_PLT16_HI"},
	{31, "R_PPC64_PLT16_HA"},
	{33, "R_PPC64_SECTOFF"},
	{34, "R_PPC64_SECTOFF_LO"},
	{35, "R_PPC64_SECTOFF_HI"},
	{36, "R_PPC64_SECTOFF_HA"},
	{37, "R_PPC64_ADDR30"},
	{38, "R_PPC64_ADDR64"},
	{39, "R_PPC64_ADDR16_HIGHER"},
	{40, "R_PPC64_ADDR16_HIGHERA"},
	{41, "R_PPC64_ADDR16_HIGHEST"},
	{42, "R_PPC64_ADDR16_HIGHESTA"},
	{43, "R_PPC64_UADDR64"},
	{44, "R_PPC64_REL64"},
	{45, "R_PPC64_PLT64"},
	{46, "R_PPC64_PLTREL64"},
	{47, "R_PPC64_TOC16"},
	{48, "R_PPC64_TOC16_LO"},
	{49, "R_PPC64_TOC16_HI"},
	{50, "R_PPC64_TOC16_HA"},
	{51, "R_PPC64_TOC"},
	{52, "R_PPC64_PLTGOT16"},
	{53, "R_PPC64_PLTGOT16_LO"},
	{54, "R_PPC64_PLTGOT16_HI"},
	{55, "R_PPC64_PLTGOT16_HA"},
	{56, "R_PPC64_ADDR16_DS"},
	{57, "R_PPC64_ADDR16_LO_DS"},
	{58, "R_PPC64_GOT16_DS"},
	{59, "R_PPC64_GOT16_LO_DS"},
	{60, "R_PPC64_PLT16_LO_DS"},
	{61, "R_PPC64_SECTOFF_DS"},
	{62, "R_PPC64_SECTOFF_LO_DS"},
	{63, "R_PPC64_TOC16_DS"},
	{64, "R_PPC64_TOC16_LO_DS"},
	{65, "R_PPC64_PLTGOT16_DS"},
	{66, "R_PPC64_PLTGOT16_LO_DS"},
	{67, "R_PPC64_TLS"},
	{68, "R_PPC64_DTPMOD64"},
	{69, "R_PPC64_TPREL16"},
	{70, "R_PPC64_TPREL16_LO"},
	{71, "R_PPC64_TPREL16_HI"},
	{72, "R_PPC64_TPREL16_HA"},
	{73, "R_PPC64_TPREL64"},
	{74, "R_PPC64_DTPREL16"},
	{75, "R_PPC64_DTPREL16_LO"},
	{76, "R_PPC64_DTPREL16_HI"},
	{77, "R_PPC64_DTPREL16_HA"},
	{78, "R_PPC64_DTPREL64"},
	{79, "R_PPC64_GOT_TLSGD16"},
	{80, "R_PPC64_GOT_TLSGD16_LO"},
	{81, "R_PPC64_GOT_TLSGD16_HI"},
	{82, "R_PPC64_GOT_TLSGD16_HA"},
	{83, "R_PPC64_GOT_TLSLD16"},
	{84, "R_PPC64_GOT_TLSLD16_LO"},
	{85, "R_PPC64_GOT_TLSLD16_HI"},
	{86, "R_PPC64_GOT_TLSLD16_HA"},
	{87, "R_PPC64_GOT_TPREL16_DS"},
	{88, "R_PPC64_GOT_TPREL16_LO_DS"},
	{89, "R_PPC64_GOT_TPREL16_HI"},
	{90, "R_PPC64_GOT_TPREL16_HA"},
	{91, "R_PPC64_GOT_DTPREL16_DS"},
	{92, "R_PPC64_GOT_DTPREL16_LO_DS"},
	{93, "R_PPC64_GOT_DTPREL16_HI"},
	{94, "R_PPC64_GOT_DTPREL16_HA"},
	{95, "R_PPC64_TPREL16_DS"},
	{96, "R_PPC64_TPREL16_LO_DS"},
	{97, "R_PPC64_TPREL16_HIGHER"},
	{98, "R_PPC64_TPREL16_HIGHERA"},
	{99, "R_PPC64_TPREL16_HIGHEST"},
	{100, "R_PPC64_TPREL16_HIGHESTA"},
	{101, "R_PPC64_DTPREL16_DS"},
	{102, "R_PPC64_DTPREL16_LO_DS"},
	{103, "R_PPC64_DTPREL16_HIGHER"},
	{104, "R_PPC64_DTPREL16_HIGHERA"},
	{105, "R_PPC64_DTPREL16_HIGHEST"},
	{106, "R_PPC64_DTPREL16_HIGHESTA"},
	{107, "R_PPC64_TLSGD"},
	{108, "R_PPC64_TLSLD"},
	{109, "R_PPC64_TOCSAVE"},
	{110, "R_PPC64_ADDR16_HIGH"},
	{111, "R_PPC64_ADDR16_HIGHA"},
	{112, "R_PPC64_TPREL16_HIGH"},
	{113, "R_PPC64_TPREL16_HIGHA"},
	{114, "R_PPC64_DTPREL16_HIGH"},
	{115, "R_PPC64_DTPREL16_HIGHA"},
	{116, "R_PPC64_REL24_NOTOC"},
	{117, "R_PPC64_ADDR64_LOCAL"},
	{118, "R_PPC64_ENTRY"},
	{119, "R_PPC64_PLTSEQ"},
	{120, "R_PPC64_PLTCALL"},
	{121, "R_PPC64_PLTSEQ_NOTOC"},
	{122, "R_PPC64_PLTCALL_NOTOC"},
	{123, "R_PPC64_PCREL_OPT"},
	{128, "R_PPC64_D34"},
	{129, "R_PPC64_D34_LO"},
	{130, "R_PPC64_D34_HI30"},
	{131, "R_PPC64_D34_HA30"},
	{132, "R_PPC64_PCREL34"},
	{133, "R_PPC64_GOT_PCREL34"},
	{134, "R_PPC64_PLT_PCREL34"},
	{135, "R_PPC64_PLT_PCREL34_NOTOC"},
	{136, "R_PPC64_ADDR16_HIGHER34"},
	{137, "R_PPC64_ADDR16_HIGHERA34"},
	{138, "R_PPC64_ADDR16_HIGHEST34"},
	{139, "R_PPC64_ADDR16_HIGHESTA34"},
	{140, "R_PPC64_REL16_HIGHER34"},
	{141, "R_PPC64_REL16_HIGHERA34"},
	{142, "R_PPC64_REL16_HIGHEST34"},
	{143, "R_PPC64_REL16_HIGHESTA34"},
	{144, "R_PPC64_D28"},
	{145, "R_PPC64_PCREL28"},
	{146, "R_PPC64_TPREL34"},
	{147, "R_PPC64_DTPREL34"},
	{148, "R_PPC64_GOT_TLSGD_PCREL34"},
	{149, "R_PPC64_GOT_TLSLD_PCREL34"},
	{150, "R_PPC64_GOT_TPREL_PCREL34"},
	{151, "R_PPC64_GOT_DTPREL_PCREL34"},
	{240, "R_PPC64_REL16_HIGH"},
	{241, "R_PPC64_REL16_HIGHA"},
	{242, "R_PPC64_REL16_HIGHER"},
	{243, "R_PPC64_REL16_HIGHERA"},
	{244, "R_PPC64_REL16_HIGHEST"},
	{245, "R_PPC64_REL16_HIGHESTA"},
	{246, "R_PPC64_REL16DX_HA"},
	{248, "R_PPC64_IRELATIVE"},
	{249, "R_PPC64_REL16"},
	{250, "R_PPC64_REL16_LO"},
	{251, "R_PPC64_REL16_HI"},
	{252, "R_PPC64_REL16_HA"}
};

/*
 * The m68k relocation types.
 *
 * Values referenced: [M68KABI] the relocation types table of the Motorola 68000
 * processor supplement, with the thread-local storage relocations.
 */
static const struct name_entry relocation_m68k_names[] = {
	{0, "R_68K_NONE"},
	{1, "R_68K_32"},
	{2, "R_68K_16"},
	{3, "R_68K_8"},
	{4, "R_68K_PC32"},
	{5, "R_68K_PC16"},
	{6, "R_68K_PC8"},
	{7, "R_68K_GOT32"},
	{8, "R_68K_GOT16"},
	{9, "R_68K_GOT8"},
	{10, "R_68K_GOT32O"},
	{11, "R_68K_GOT16O"},
	{12, "R_68K_GOT8O"},
	{13, "R_68K_PLT32"},
	{14, "R_68K_PLT16"},
	{15, "R_68K_PLT8"},
	{16, "R_68K_PLT32O"},
	{17, "R_68K_PLT16O"},
	{18, "R_68K_PLT8O"},
	{19, "R_68K_COPY"},
	{20, "R_68K_GLOB_DAT"},
	{21, "R_68K_JMP_SLOT"},
	{22, "R_68K_RELATIVE"},
	{23, "R_68K_GNU_VTINHERIT"},
	{24, "R_68K_GNU_VTENTRY"},
	{25, "R_68K_TLS_GD32"},
	{26, "R_68K_TLS_GD16"},
	{27, "R_68K_TLS_GD8"},
	{28, "R_68K_TLS_LDM32"},
	{29, "R_68K_TLS_LDM16"},
	{30, "R_68K_TLS_LDM8"},
	{31, "R_68K_TLS_LDO32"},
	{32, "R_68K_TLS_LDO16"},
	{33, "R_68K_TLS_LDO8"},
	{34, "R_68K_TLS_IE32"},
	{35, "R_68K_TLS_IE16"},
	{36, "R_68K_TLS_IE8"},
	{37, "R_68K_TLS_LE32"},
	{38, "R_68K_TLS_LE16"},
	{39, "R_68K_TLS_LE8"},
	{40, "R_68K_TLS_DTPMOD32"},
	{41, "R_68K_TLS_DTPREL32"},
	{42, "R_68K_TLS_TPREL32"}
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
	const struct name_entry *table;
	size_t count;
	const char *name;

	/* Picks the relocation table of the machine; a machine with none has no names. */
	switch (machine) {
	case ELF_FILE_EM_386:
		table = relocation_i386_names;
		count = sizeof(relocation_i386_names) / sizeof(relocation_i386_names[0]);
		break;
	case ELF_FILE_EM_68K:
		table = relocation_m68k_names;
		count = sizeof(relocation_m68k_names) / sizeof(relocation_m68k_names[0]);
		break;
	case ELF_FILE_EM_PPC:
		table = relocation_ppc_names;
		count = sizeof(relocation_ppc_names) / sizeof(relocation_ppc_names[0]);
		break;
	case ELF_FILE_EM_PPC64:
		table = relocation_ppc64_names;
		count = sizeof(relocation_ppc64_names) / sizeof(relocation_ppc64_names[0]);
		break;
	case ELF_FILE_EM_X86_64:
		table = relocation_x86_64_names;
		count = sizeof(relocation_x86_64_names) / sizeof(relocation_x86_64_names[0]);
		break;
	case ELF_FILE_EM_AARCH64:
		table = relocation_aarch64_names;
		count = sizeof(relocation_aarch64_names) / sizeof(relocation_aarch64_names[0]);
		break;
	case ELF_FILE_EM_RISCV:
		table = relocation_riscv_names;
		count = sizeof(relocation_riscv_names) / sizeof(relocation_riscv_names[0]);
		break;
	default:
		return NULL;
	}

	/* Looks the relocation type up in the table of the machine. */
	name = lookup_name(table, count, type);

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
