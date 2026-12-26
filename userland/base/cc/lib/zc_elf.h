/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ELF definitions of the tools under names of their own (ZC_...), so
 * that the host's <elf.h> is never needed and never collides, and the
 * helpers that read and write the ELF structures field by field.  The
 * structures are never overlaid on file bytes: every field is read and
 * written at its offset in the byte order of the file's form, independent
 * of the host's byte order and alignment.
 */

#ifndef ZCC_LIB_ZC_ELF_H
#define ZCC_LIB_ZC_ELF_H

#include <stdint.h>

/*
 * ELF identification (e_ident).
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "ELF Header", e_ident[] Identification Indexes and the EI_CLASS, EI_DATA and EI_VERSION values.
 */
#define ZC_ELFMAG0	0x7f
#define ZC_ELFMAG1	'E'
#define ZC_ELFMAG2	'L'
#define ZC_ELFMAG3	'F'
#define ZC_EI_CLASS	4
#define ZC_EI_DATA	5
#define ZC_EI_VERSION	6
#define ZC_EI_OSABI	7
#define ZC_EI_NIDENT	16
#define ZC_ELFCLASS32	1
#define ZC_ELFCLASS64	2
#define ZC_ELFDATA2LSB	1
#define ZC_ELFDATA2MSB	2
#define ZC_EV_CURRENT	1

/*
 * OS ABI value (e_ident[EI_OSABI]).
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "ELF Header", e_ident[EI_OSABI]: ELFOSABI_GNU 3.
 */
#define ZC_ELFOSABI_GNU	3

/*
 * Object file types (e_type).
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "ELF Header", e_type.
 */
#define ZC_ET_NONE	0
#define ZC_ET_REL	1
#define ZC_ET_EXEC	2
#define ZC_ET_DYN	3

/*
 * Machines (e_machine).
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "ELF Header", e_machine: EM_386 3, EM_68K 4, EM_PPC 20, EM_PPC64 21, EM_X86_64 62, EM_AARCH64 183, EM_RISCV 243.
 */
#define ZC_EM_386	3
#define ZC_EM_68K	4
#define ZC_EM_PPC	20
#define ZC_EM_PPC64	21
#define ZC_EM_X86_64	62
#define ZC_EM_AARCH64	183
#define ZC_EM_RISCV	243

/*
 * RISC-V e_flags bits.
 *
 * Values referenced: [RVPSABI] v1.0, "ELF Object Files", File Header (e_flags): EF_RISCV_RVC 0x0001,
 * EF_RISCV_FLOAT_ABI_DOUBLE 0x0004.
 */
#define ZC_EF_RISCV_RVC	0x0001U
#define ZC_EF_RISCV_FLOAT_ABI_MASK	0x0006U
#define ZC_EF_RISCV_FLOAT_ABI_DOUBLE	0x0004U

/*
 * 64-bit PowerPC e_flags.
 *
 * Values referenced: [ELFV2] 3.1 "ELF Header", e_flags: the low two bits hold the ABI version, 2 for ELFv2.
 */
#define ZC_EF_PPC64_ABI_V2	2U

/*
 * Special section indexes.
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "Sections", Special Section Indexes.
 */
#define ZC_SHN_UNDEF	0U
#define ZC_SHN_LORESERVE	0xff00U
#define ZC_SHN_ABS	0xfff1U
#define ZC_SHN_COMMON	0xfff2U
#define ZC_SHN_XINDEX	0xffffU

/*
 * Section types (sh_type).
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "Sections", Section Types, sh_type.
 * Values referenced: [X64] 1.0, 4.2.2 "Section types" (SHT_X86_64_UNWIND 0x70000001); Linux Standard Base Core Specification 5.0, "Symbol Versioning" (SHT_GNU_verdef and SHT_GNU_versym).
 */
#define ZC_SHT_NULL	0U
#define ZC_SHT_PROGBITS	1U
#define ZC_SHT_SYMTAB	2U
#define ZC_SHT_STRTAB	3U
#define ZC_SHT_RELA	4U
#define ZC_SHT_HASH	5U
#define ZC_SHT_DYNAMIC	6U
#define ZC_SHT_NOTE	7U
#define ZC_SHT_NOBITS	8U
#define ZC_SHT_REL	9U
#define ZC_SHT_SHLIB	10U
#define ZC_SHT_DYNSYM	11U
#define ZC_SHT_INIT_ARRAY	14U
#define ZC_SHT_FINI_ARRAY	15U
#define ZC_SHT_PREINIT_ARRAY	16U
#define ZC_SHT_GROUP	17U
#define ZC_SHT_SYMTAB_SHNDX	18U
#define ZC_SHT_LOOS	0x60000000U
#define ZC_SHT_GNU_VERDEF	0x6ffffffdU
#define ZC_SHT_GNU_VERSYM	0x6fffffffU
#define ZC_SHT_HIOS	0x6fffffffU
#define ZC_SHT_LOPROC	0x70000000U
#define ZC_SHT_HIPROC	0x7fffffffU
#define ZC_SHT_X86_64_UNWIND	0x70000001U

/*
 * Section flags (sh_flags) and the group flag.
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "Sections", Section Attribute Flags and Section Groups (GRP_COMDAT).
 */
#define ZC_SHF_WRITE	0x1U
#define ZC_SHF_ALLOC	0x2U
#define ZC_SHF_EXECINSTR	0x4U
#define ZC_SHF_MERGE	0x10U
#define ZC_SHF_STRINGS	0x20U
#define ZC_SHF_INFO_LINK	0x40U
#define ZC_SHF_LINK_ORDER	0x80U
#define ZC_SHF_OS_NONCONFORMING	0x100U
#define ZC_SHF_GROUP	0x200U
#define ZC_SHF_TLS	0x400U
#define ZC_SHF_COMPRESSED	0x800U
#define ZC_SHF_GNU_RETAIN	0x200000U
#define ZC_SHF_MASKOS	0x0ff00000U
#define ZC_SHF_MASKPROC	0xf0000000U
#define ZC_GRP_COMDAT	0x1U

/*
 * ELF compression header types (ch_type) and sizes ([GABI] "Compression Header").
 */
#define ZC_ELFCOMPRESS_ZLIB	1U
#define ZC_ELFCOMPRESS_ZSTD	2U
#define ZC_ELF32_CHDR_SIZE	12U
#define ZC_ELF64_CHDR_SIZE	24U

/*
 * Symbol binding, type and visibility.
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "Symbol Table", Symbol Binding, Symbol Types and Symbol Visibility.
 * Binding 10 is the first of the range the gABI leaves to the operating system, and is the one g++ gives to the variables
 * a process may have only once (the value is the one that readelf shows as UNIQUE).
 */
#define ZC_STB_LOCAL	0U
#define ZC_STB_GLOBAL	1U
#define ZC_STB_WEAK	2U
#define ZC_STB_GNU_UNIQUE	10U
#define ZC_STT_NOTYPE	0U
#define ZC_STT_OBJECT	1U
#define ZC_STT_FUNC	2U
#define ZC_STT_SECTION	3U
#define ZC_STT_FILE	4U
#define ZC_STT_COMMON	5U
#define ZC_STT_TLS	6U
#define ZC_STT_LOOS	10U
#define ZC_STV_DEFAULT	0U
#define ZC_STV_INTERNAL	1U
#define ZC_STV_HIDDEN	2U
#define ZC_STV_PROTECTED	3U

/*
 * Segment types and flags.
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "Program Header", Segment Types and Segment Flag Bits.
 * PT_GNU_STACK and PT_GNU_RELRO are OS-specific values outside [GABI]; these are the values the tree's
 * kernel loader (src/kern/exec/elf.c) and mk/tools/check-dynamic-elf.py read.
 */
#define ZC_PT_NULL	0U
#define ZC_PT_LOAD	1U
#define ZC_PT_DYNAMIC	2U
#define ZC_PT_INTERP	3U
#define ZC_PT_NOTE	4U
#define ZC_PT_SHLIB	5U
#define ZC_PT_PHDR	6U
#define ZC_PT_TLS	7U
#define ZC_PT_GNU_STACK	0x6474e551U
#define ZC_PT_GNU_RELRO	0x6474e552U
#define ZC_PF_X	1U
#define ZC_PF_W	2U
#define ZC_PF_R	4U

/*
 * Dynamic array tags and DT_FLAGS values.
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), "Dynamic Section", Dynamic Array Tags, d_tag, and DT_FLAGS values; Linux Standard Base Core Specification 5.0, "Symbol Versioning" (DT_VERSYM, DT_VERDEF and DT_VERDEFNUM).
 */
#define ZC_DT_NULL	0
#define ZC_DT_NEEDED	1
#define ZC_DT_PLTRELSZ	2
#define ZC_DT_PLTGOT	3
#define ZC_DT_HASH	4
#define ZC_DT_STRTAB	5
#define ZC_DT_SYMTAB	6
#define ZC_DT_RELA	7
#define ZC_DT_RELASZ	8
#define ZC_DT_RELAENT	9
#define ZC_DT_STRSZ	10
#define ZC_DT_SYMENT	11
#define ZC_DT_INIT	12
#define ZC_DT_FINI	13
#define ZC_DT_SONAME	14
#define ZC_DT_RPATH	15
#define ZC_DT_SYMBOLIC	16
#define ZC_DT_REL	17
#define ZC_DT_RELSZ	18
#define ZC_DT_RELENT	19
#define ZC_DT_PLTREL	20
#define ZC_DT_DEBUG	21
#define ZC_DT_TEXTREL	22
#define ZC_DT_JMPREL	23
#define ZC_DT_BIND_NOW	24
#define ZC_DT_INIT_ARRAY	25
#define ZC_DT_FINI_ARRAY	26
#define ZC_DT_INIT_ARRAYSZ	27
#define ZC_DT_FINI_ARRAYSZ	28
#define ZC_DT_RUNPATH	29
#define ZC_DT_FLAGS	30
#define ZC_DT_PREINIT_ARRAY	32
#define ZC_DT_PREINIT_ARRAYSZ	33
#define ZC_DT_VERSYM	0x6ffffff0
#define ZC_DT_VERDEF	0x6ffffffc
#define ZC_DT_VERDEFNUM	0x6ffffffd
#define ZC_DF_ORIGIN	0x1U
#define ZC_DF_SYMBOLIC	0x2U
#define ZC_DF_TEXTREL	0x4U
#define ZC_DF_BIND_NOW	0x8U
#define ZC_DF_STATIC_TLS	0x10U

/*
 * Sizes of the ELF64 structures in a file.
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), the Elf64_Ehdr, Elf64_Phdr, Elf64_Shdr, Elf64_Sym, Elf64_Rela and Elf64_Dyn declarations.
 */
#define ZC_EHDR_SIZE	64U
#define ZC_PHDR_SIZE	56U
#define ZC_SHDR_SIZE	64U
#define ZC_SYM_SIZE	24U
#define ZC_RELA_SIZE	24U
#define ZC_DYN_SIZE	16U
#define ZC_REL64_SIZE	16U

/*
 * Sizes of the ELF32 structures in a file.
 *
 * Values referenced: [GABI] 2013 draft (10 June 2013), the Elf32_Ehdr, Elf32_Phdr, Elf32_Shdr, Elf32_Sym, Elf32_Rel, Elf32_Rela and Elf32_Dyn declarations.
 */
#define ZC_EHDR32_SIZE	52U
#define ZC_PHDR32_SIZE	32U
#define ZC_SHDR32_SIZE	40U
#define ZC_SYM32_SIZE	16U
#define ZC_REL32_SIZE	8U
#define ZC_RELA32_SIZE	12U
#define ZC_DYN32_SIZE	8U

/*
 * x86_64 relocation types.
 *
 * Values referenced: [X64] 1.0, 4.4.1 "Relocation Types", Table 4.9 (Relocation Types) and
 * Table 4.10 (Large Model Relocation Types).
 */
#define ZC_R_X86_64_NONE	0
#define ZC_R_X86_64_64	1
#define ZC_R_X86_64_PC32	2
#define ZC_R_X86_64_GOT32	3
#define ZC_R_X86_64_PLT32	4
#define ZC_R_X86_64_COPY	5
#define ZC_R_X86_64_GLOB_DAT	6
#define ZC_R_X86_64_JUMP_SLOT	7
#define ZC_R_X86_64_RELATIVE	8
#define ZC_R_X86_64_GOTPCREL	9
#define ZC_R_X86_64_32	10
#define ZC_R_X86_64_32S	11
#define ZC_R_X86_64_16	12
#define ZC_R_X86_64_PC16	13
#define ZC_R_X86_64_8	14
#define ZC_R_X86_64_PC8	15
#define ZC_R_X86_64_DTPMOD64	16
#define ZC_R_X86_64_DTPOFF64	17
#define ZC_R_X86_64_TPOFF64	18
#define ZC_R_X86_64_TLSGD	19
#define ZC_R_X86_64_TLSLD	20
#define ZC_R_X86_64_DTPOFF32	21
#define ZC_R_X86_64_GOTTPOFF	22
#define ZC_R_X86_64_TPOFF32	23
#define ZC_R_X86_64_PC64	24
#define ZC_R_X86_64_GOTOFF64	25
#define ZC_R_X86_64_GOTPC32	26
#define ZC_R_X86_64_GOT64	27
#define ZC_R_X86_64_GOTPCREL64	28
#define ZC_R_X86_64_GOTPC64	29
#define ZC_R_X86_64_PLTOFF64	31
#define ZC_R_X86_64_SIZE32	32
#define ZC_R_X86_64_SIZE64	33
#define ZC_R_X86_64_GOTPC32_TLSDESC	34
#define ZC_R_X86_64_TLSDESC_CALL	35
#define ZC_R_X86_64_TLSDESC	36
#define ZC_R_X86_64_IRELATIVE	37
#define ZC_R_X86_64_RELATIVE64	38
#define ZC_R_X86_64_GOTPCRELX	41
#define ZC_R_X86_64_REX_GOTPCRELX	42

/*
 * AArch64 relocation types.
 *
 * Values referenced: [AAELF64] 2026Q3, "Relocation types": the static and dynamic relocation tables.
 * [AAELF64] numbers 1028 and 1029 R_AARCH64_TLS_IMPDEF1 and R_AARCH64_TLS_IMPDEF2 and leaves
 * to the platform which one is DTPMOD and which DTPREL; the names here follow the tree's
 * run-time loader (src/rtld/elf.h): 1028 is the module and 1029 the offset.
 */
#define ZC_R_AARCH64_NONE	0
#define ZC_R_AARCH64_ABS64	257
#define ZC_R_AARCH64_ABS32	258
#define ZC_R_AARCH64_ABS16	259
#define ZC_R_AARCH64_PREL64	260
#define ZC_R_AARCH64_PREL32	261
#define ZC_R_AARCH64_PREL16	262
#define ZC_R_AARCH64_MOVW_UABS_G0	263
#define ZC_R_AARCH64_MOVW_UABS_G0_NC	264
#define ZC_R_AARCH64_MOVW_UABS_G1	265
#define ZC_R_AARCH64_MOVW_UABS_G1_NC	266
#define ZC_R_AARCH64_MOVW_UABS_G2	267
#define ZC_R_AARCH64_MOVW_UABS_G2_NC	268
#define ZC_R_AARCH64_MOVW_UABS_G3	269
#define ZC_R_AARCH64_MOVW_SABS_G0	270
#define ZC_R_AARCH64_LD_PREL_LO19	273
#define ZC_R_AARCH64_ADR_PREL_LO21	274
#define ZC_R_AARCH64_ADR_PREL_PG_HI21	275
#define ZC_R_AARCH64_ADR_PREL_PG_HI21_NC	276
#define ZC_R_AARCH64_ADD_ABS_LO12_NC	277
#define ZC_R_AARCH64_LDST8_ABS_LO12_NC	278
#define ZC_R_AARCH64_TSTBR14	279
#define ZC_R_AARCH64_CONDBR19	280
#define ZC_R_AARCH64_JUMP26	282
#define ZC_R_AARCH64_CALL26	283
#define ZC_R_AARCH64_LDST16_ABS_LO12_NC	284
#define ZC_R_AARCH64_LDST32_ABS_LO12_NC	285
#define ZC_R_AARCH64_LDST64_ABS_LO12_NC	286
#define ZC_R_AARCH64_LDST128_ABS_LO12_NC	299
#define ZC_R_AARCH64_ADR_GOT_PAGE	311
#define ZC_R_AARCH64_LD64_GOT_LO12_NC	312
#define ZC_R_AARCH64_TLSGD_ADR_PREL21	512
#define ZC_R_AARCH64_TLSGD_ADR_PAGE21	513
#define ZC_R_AARCH64_TLSGD_ADD_LO12_NC	514
#define ZC_R_AARCH64_TLSLD_ADD_DTPREL_LO12	529
#define ZC_R_AARCH64_TLSLD_LDST8_DTPREL_LO12	531
#define ZC_R_AARCH64_TLSLD_LDST16_DTPREL_LO12	533
#define ZC_R_AARCH64_TLSLD_LDST32_DTPREL_LO12	535
#define ZC_R_AARCH64_TLSLD_LDST64_DTPREL_LO12	537
#define ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21	541
#define ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC	542
#define ZC_R_AARCH64_TLSIE_LD_GOTTPREL_PREL19	543
#define ZC_R_AARCH64_TLSLE_MOVW_TPREL_G2	544
#define ZC_R_AARCH64_TLSLE_MOVW_TPREL_G1	545
#define ZC_R_AARCH64_TLSLE_MOVW_TPREL_G1_NC	546
#define ZC_R_AARCH64_TLSLE_MOVW_TPREL_G0	547
#define ZC_R_AARCH64_TLSLE_MOVW_TPREL_G0_NC	548
#define ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12	549
#define ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12	550
#define ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC	551
#define ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12	552
#define ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC	553
#define ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12	554
#define ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC	555
#define ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12	556
#define ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC	557
#define ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12	558
#define ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC	559
#define ZC_R_AARCH64_TLSDESC_ADR_PAGE21	562
#define ZC_R_AARCH64_TLSDESC_LD64_LO12	563
#define ZC_R_AARCH64_TLSDESC_ADD_LO12	564
#define ZC_R_AARCH64_TLSDESC_CALL	569
#define ZC_R_AARCH64_COPY	1024
#define ZC_R_AARCH64_GLOB_DAT	1025
#define ZC_R_AARCH64_JUMP_SLOT	1026
#define ZC_R_AARCH64_RELATIVE	1027
#define ZC_R_AARCH64_TLS_DTPMOD64	1028
#define ZC_R_AARCH64_TLS_DTPREL64	1029
#define ZC_R_AARCH64_TLS_TPREL64	1030
#define ZC_R_AARCH64_TLSDESC	1031
#define ZC_R_AARCH64_IRELATIVE	1032

/*
 * RISC-V relocation types.
 *
 * Values referenced: [RVPSABI] v1.0, "Relocations", the relocation table (Enum, ELF Reloc Type).
 */
#define ZC_R_RISCV_NONE	0
#define ZC_R_RISCV_32	1
#define ZC_R_RISCV_64	2
#define ZC_R_RISCV_RELATIVE	3
#define ZC_R_RISCV_COPY	4
#define ZC_R_RISCV_JUMP_SLOT	5
#define ZC_R_RISCV_TLS_DTPMOD32	6
#define ZC_R_RISCV_TLS_DTPMOD64	7
#define ZC_R_RISCV_TLS_DTPREL32	8
#define ZC_R_RISCV_TLS_DTPREL64	9
#define ZC_R_RISCV_TLS_TPREL32	10
#define ZC_R_RISCV_TLS_TPREL64	11
#define ZC_R_RISCV_BRANCH	16
#define ZC_R_RISCV_JAL	17
#define ZC_R_RISCV_CALL	18
#define ZC_R_RISCV_CALL_PLT	19
#define ZC_R_RISCV_GOT_HI20	20
#define ZC_R_RISCV_TLS_GOT_HI20	21
#define ZC_R_RISCV_TLS_GD_HI20	22
#define ZC_R_RISCV_PCREL_HI20	23
#define ZC_R_RISCV_PCREL_LO12_I	24
#define ZC_R_RISCV_PCREL_LO12_S	25
#define ZC_R_RISCV_HI20	26
#define ZC_R_RISCV_LO12_I	27
#define ZC_R_RISCV_LO12_S	28
#define ZC_R_RISCV_TPREL_HI20	29
#define ZC_R_RISCV_TPREL_LO12_I	30
#define ZC_R_RISCV_TPREL_LO12_S	31
#define ZC_R_RISCV_TPREL_ADD	32
#define ZC_R_RISCV_ADD8	33
#define ZC_R_RISCV_ADD16	34
#define ZC_R_RISCV_ADD32	35
#define ZC_R_RISCV_ADD64	36
#define ZC_R_RISCV_SUB8	37
#define ZC_R_RISCV_SUB16	38
#define ZC_R_RISCV_SUB32	39
#define ZC_R_RISCV_SUB64	40
#define ZC_R_RISCV_ALIGN	43
#define ZC_R_RISCV_RVC_BRANCH	44
#define ZC_R_RISCV_RVC_JUMP	45
#define ZC_R_RISCV_RVC_LUI	46
#define ZC_R_RISCV_RELAX	51
#define ZC_R_RISCV_SUB6	52
#define ZC_R_RISCV_SET6	53
#define ZC_R_RISCV_SET8	54
#define ZC_R_RISCV_SET16	55
#define ZC_R_RISCV_SET32	56
#define ZC_R_RISCV_32_PCREL	57
#define ZC_R_RISCV_IRELATIVE	58

/*
 * Intel386 relocation types.
 *
 * Values referenced: [I386ABI] 3.3.1 "Relocation Types", Table 3.6 (Name and Value).
 */
#define ZC_R_386_NONE	0
#define ZC_R_386_32	1
#define ZC_R_386_PC32	2
#define ZC_R_386_GOT32	3
#define ZC_R_386_PLT32	4
#define ZC_R_386_COPY	5
#define ZC_R_386_GLOB_DAT	6
#define ZC_R_386_JUMP_SLOT	7
#define ZC_R_386_RELATIVE	8
#define ZC_R_386_GOTOFF	9
#define ZC_R_386_GOTPC	10
#define ZC_R_386_TLS_TPOFF	14
#define ZC_R_386_TLS_IE	15
#define ZC_R_386_TLS_GOTIE	16
#define ZC_R_386_TLS_LE	17
#define ZC_R_386_TLS_GD	18
#define ZC_R_386_TLS_LDM	19
#define ZC_R_386_16	20
#define ZC_R_386_PC16	21
#define ZC_R_386_8	22
#define ZC_R_386_PC8	23
#define ZC_R_386_TLS_GD_32	24
#define ZC_R_386_TLS_GD_PUSH	25
#define ZC_R_386_TLS_GD_CALL	26
#define ZC_R_386_TLS_GD_POP	27
#define ZC_R_386_TLS_LDM_32	28
#define ZC_R_386_TLS_LDM_PUSH	29
#define ZC_R_386_TLS_LDM_CALL	30
#define ZC_R_386_TLS_LDM_POP	31
#define ZC_R_386_TLS_LDO_32	32
#define ZC_R_386_TLS_IE_32	33
#define ZC_R_386_TLS_LE_32	34
#define ZC_R_386_TLS_DTPMOD32	35
#define ZC_R_386_TLS_DTPOFF32	36
#define ZC_R_386_TLS_TPOFF32	37
#define ZC_R_386_SIZE32	38
#define ZC_R_386_TLS_GOTDESC	39
#define ZC_R_386_TLS_DESC_CALL	40
#define ZC_R_386_TLS_DESC	41
#define ZC_R_386_IRELATIVE	42
#define ZC_R_386_GOT32X	43

/*
 * PowerPC (32-bit) relocation types.
 *
 * Values referenced: [PPCABI] 4 "Relocation Types" (0..37, the table's names and values) and
 * [PPC32ABI] 4.13.5 "Relocation Types Table", Table 4-9 (the same values; R_PPC_PLTREL24 and
 * R_PPC_LOCAL24PC at 18 and 23; R_PPC_REL16, R_PPC_REL16_LO, R_PPC_REL16_HI and R_PPC_REL16_HA at
 * 249..252 for the Secure PLT) and 4.15 "TLS Relocation Table", Table 4-36 (67..90, 95, 96).
 * Numbers the tables do not list are not defined here.
 */
#define ZC_R_PPC_NONE	0
#define ZC_R_PPC_ADDR32	1
#define ZC_R_PPC_ADDR24	2
#define ZC_R_PPC_ADDR16	3
#define ZC_R_PPC_ADDR16_LO	4
#define ZC_R_PPC_ADDR16_HI	5
#define ZC_R_PPC_ADDR16_HA	6
#define ZC_R_PPC_ADDR14	7
#define ZC_R_PPC_ADDR14_BRTAKEN	8
#define ZC_R_PPC_ADDR14_BRNTAKEN	9
#define ZC_R_PPC_REL24	10
#define ZC_R_PPC_REL14	11
#define ZC_R_PPC_REL14_BRTAKEN	12
#define ZC_R_PPC_REL14_BRNTAKEN	13
#define ZC_R_PPC_GOT16	14
#define ZC_R_PPC_GOT16_LO	15
#define ZC_R_PPC_GOT16_HI	16
#define ZC_R_PPC_GOT16_HA	17
#define ZC_R_PPC_PLTREL24	18
#define ZC_R_PPC_COPY	19
#define ZC_R_PPC_GLOB_DAT	20
#define ZC_R_PPC_JMP_SLOT	21
#define ZC_R_PPC_RELATIVE	22
#define ZC_R_PPC_LOCAL24PC	23
#define ZC_R_PPC_UADDR32	24
#define ZC_R_PPC_UADDR16	25
#define ZC_R_PPC_REL32	26
#define ZC_R_PPC_PLT32	27
#define ZC_R_PPC_PLTREL32	28
#define ZC_R_PPC_PLT16_LO	29
#define ZC_R_PPC_PLT16_HI	30
#define ZC_R_PPC_PLT16_HA	31
#define ZC_R_PPC_SECTOFF	33
#define ZC_R_PPC_SECTOFF_LO	34
#define ZC_R_PPC_SECTOFF_HI	35
#define ZC_R_PPC_SECTOFF_HA	36
#define ZC_R_PPC_ADDR30	37
#define ZC_R_PPC_TLS	67
#define ZC_R_PPC_DTPMOD32	68
#define ZC_R_PPC_TPREL16	69
#define ZC_R_PPC_TPREL16_LO	70
#define ZC_R_PPC_TPREL16_HI	71
#define ZC_R_PPC_TPREL16_HA	72
#define ZC_R_PPC_TPREL32	73
#define ZC_R_PPC_DTPREL16	74
#define ZC_R_PPC_DTPREL16_LO	75
#define ZC_R_PPC_DTPREL16_HI	76
#define ZC_R_PPC_DTPREL16_HA	77
#define ZC_R_PPC_DTPREL32	78
#define ZC_R_PPC_GOT_TLSGD16	79
#define ZC_R_PPC_GOT_TLSGD16_LO	80
#define ZC_R_PPC_GOT_TLSGD16_HI	81
#define ZC_R_PPC_GOT_TLSGD16_HA	82
#define ZC_R_PPC_GOT_TLSLD16	83
#define ZC_R_PPC_GOT_TLSLD16_LO	84
#define ZC_R_PPC_GOT_TLSLD16_HI	85
#define ZC_R_PPC_GOT_TLSLD16_HA	86
#define ZC_R_PPC_GOT_TPREL16	87
#define ZC_R_PPC_GOT_TPREL16_LO	88
#define ZC_R_PPC_GOT_TPREL16_HI	89
#define ZC_R_PPC_GOT_TPREL16_HA	90
#define ZC_R_PPC_TLSGD	95
#define ZC_R_PPC_TLSLD	96
#define ZC_R_PPC_REL16	249
#define ZC_R_PPC_REL16_LO	250
#define ZC_R_PPC_REL16_HI	251
#define ZC_R_PPC_REL16_HA	252

/*
 * 64-bit PowerPC relocation types (ELF V2).
 *
 * Values referenced: [ELFV2] 3.5.3 "Relocation Types Table", Table 3.2 (Name and Value), 0..252.
 * Numbers the table does not list are not defined here.
 */
#define ZC_R_PPC64_NONE	0
#define ZC_R_PPC64_ADDR32	1
#define ZC_R_PPC64_ADDR24	2
#define ZC_R_PPC64_ADDR16	3
#define ZC_R_PPC64_ADDR16_LO	4
#define ZC_R_PPC64_ADDR16_HI	5
#define ZC_R_PPC64_ADDR16_HA	6
#define ZC_R_PPC64_ADDR14	7
#define ZC_R_PPC64_REL24	10
#define ZC_R_PPC64_REL14	11
#define ZC_R_PPC64_GOT16	14
#define ZC_R_PPC64_GOT16_LO	15
#define ZC_R_PPC64_GOT16_HI	16
#define ZC_R_PPC64_GOT16_HA	17
#define ZC_R_PPC64_COPY	19
#define ZC_R_PPC64_GLOB_DAT	20
#define ZC_R_PPC64_JMP_SLOT	21
#define ZC_R_PPC64_RELATIVE	22
#define ZC_R_PPC64_UADDR32	24
#define ZC_R_PPC64_UADDR16	25
#define ZC_R_PPC64_REL32	26
#define ZC_R_PPC64_PLT32	27
#define ZC_R_PPC64_PLTREL32	28
#define ZC_R_PPC64_PLT16_LO	29
#define ZC_R_PPC64_PLT16_HI	30
#define ZC_R_PPC64_PLT16_HA	31
#define ZC_R_PPC64_SECTOFF	33
#define ZC_R_PPC64_SECTOFF_LO	34
#define ZC_R_PPC64_SECTOFF_HI	35
#define ZC_R_PPC64_SECTOFF_HA	36
#define ZC_R_PPC64_REL30	37
#define ZC_R_PPC64_ADDR64	38
#define ZC_R_PPC64_ADDR16_HIGHER	39
#define ZC_R_PPC64_ADDR16_HIGHERA	40
#define ZC_R_PPC64_ADDR16_HIGHEST	41
#define ZC_R_PPC64_ADDR16_HIGHESTA	42
#define ZC_R_PPC64_UADDR64	43
#define ZC_R_PPC64_REL64	44
#define ZC_R_PPC64_PLT64	45
#define ZC_R_PPC64_PLTREL64	46
#define ZC_R_PPC64_TOC16	47
#define ZC_R_PPC64_TOC16_LO	48
#define ZC_R_PPC64_TOC16_HI	49
#define ZC_R_PPC64_TOC16_HA	50
#define ZC_R_PPC64_TOC	51
#define ZC_R_PPC64_PLTGOT16	52
#define ZC_R_PPC64_PLTGOT16_LO	53
#define ZC_R_PPC64_PLTGOT16_HI	54
#define ZC_R_PPC64_PLTGOT16_HA	55
#define ZC_R_PPC64_ADDR16_DS	56
#define ZC_R_PPC64_ADDR16_LO_DS	57
#define ZC_R_PPC64_GOT16_DS	58
#define ZC_R_PPC64_GOT16_LO_DS	59
#define ZC_R_PPC64_PLT16_LO_DS	60
#define ZC_R_PPC64_SECTOFF_DS	61
#define ZC_R_PPC64_SECTOFF_LO_DS	62
#define ZC_R_PPC64_TOC16_DS	63
#define ZC_R_PPC64_TOC16_LO_DS	64
#define ZC_R_PPC64_PLTGOT16_DS	65
#define ZC_R_PPC64_PLTGOT16_LO_DS	66
#define ZC_R_PPC64_TLS	67
#define ZC_R_PPC64_DTPMOD64	68
#define ZC_R_PPC64_TPREL16	69
#define ZC_R_PPC64_TPREL16_LO	70
#define ZC_R_PPC64_TPREL16_HI	71
#define ZC_R_PPC64_TPREL16_HA	72
#define ZC_R_PPC64_TPREL64	73
#define ZC_R_PPC64_DTPREL16	74
#define ZC_R_PPC64_DTPREL16_LO	75
#define ZC_R_PPC64_DTPREL16_HI	76
#define ZC_R_PPC64_DTPREL16_HA	77
#define ZC_R_PPC64_DTPREL64	78
#define ZC_R_PPC64_GOT_TLSGD16	79
#define ZC_R_PPC64_GOT_TLSGD16_LO	80
#define ZC_R_PPC64_GOT_TLSGD16_HI	81
#define ZC_R_PPC64_GOT_TLSGD16_HA	82
#define ZC_R_PPC64_GOT_TLSLD16	83
#define ZC_R_PPC64_GOT_TLSLD16_LO	84
#define ZC_R_PPC64_GOT_TLSLD16_HI	85
#define ZC_R_PPC64_GOT_TLSLD16_HA	86
#define ZC_R_PPC64_GOT_TPREL16_DS	87
#define ZC_R_PPC64_GOT_TPREL16_LO_DS	88
#define ZC_R_PPC64_GOT_TPREL16_HI	89
#define ZC_R_PPC64_GOT_TPREL16_HA	90
#define ZC_R_PPC64_GOT_DTPREL16_DS	91
#define ZC_R_PPC64_GOT_DTPREL16_LO_DS	92
#define ZC_R_PPC64_GOT_DTPREL16_HI	93
#define ZC_R_PPC64_GOT_DTPREL16_HA	94
#define ZC_R_PPC64_TPREL16_DS	95
#define ZC_R_PPC64_TPREL16_LO_DS	96
#define ZC_R_PPC64_TPREL16_HIGHER	97
#define ZC_R_PPC64_TPREL16_HIGHERA	98
#define ZC_R_PPC64_TPREL16_HIGHEST	99
#define ZC_R_PPC64_TPREL16_HIGHESTA	100
#define ZC_R_PPC64_DTPREL16_DS	101
#define ZC_R_PPC64_DTPREL16_LO_DS	102
#define ZC_R_PPC64_DTPREL16_HIGHER	103
#define ZC_R_PPC64_DTPREL16_HIGHERA	104
#define ZC_R_PPC64_DTPREL16_HIGHEST	105
#define ZC_R_PPC64_DTPREL16_HIGHESTA	106
#define ZC_R_PPC64_TLSGD	107
#define ZC_R_PPC64_TLSLD	108
#define ZC_R_PPC64_TOCSAVE	109
#define ZC_R_PPC64_ADDR16_HIGH	110
#define ZC_R_PPC64_ADDR16_HIGHA	111
#define ZC_R_PPC64_TPREL16_HIGH	112
#define ZC_R_PPC64_TPREL16_HIGHA	113
#define ZC_R_PPC64_DTPREL16_HIGH	114
#define ZC_R_PPC64_DTPREL16_HIGHA	115
#define ZC_R_PPC64_REL24_NOTOC	116
#define ZC_R_PPC64_ADDR64_LOCAL	117
#define ZC_R_PPC64_ENTRY	118
#define ZC_R_PPC64_PLTSEQ	119
#define ZC_R_PPC64_PLTCALL	120
#define ZC_R_PPC64_PLTSEQ_NOTOC	121
#define ZC_R_PPC64_PLTCALL_NOTOC	122
#define ZC_R_PPC64_PCREL_OPT	123
#define ZC_R_PPC64_D34	128
#define ZC_R_PPC64_D34_LO	129
#define ZC_R_PPC64_D34_HI30	130
#define ZC_R_PPC64_D34_HA30	131
#define ZC_R_PPC64_PCREL34	132
#define ZC_R_PPC64_GOT_PCREL34	133
#define ZC_R_PPC64_PLT_PCREL34	134
#define ZC_R_PPC64_PLT_PCREL34_NOTOC	135
#define ZC_R_PPC64_ADDR16_HIGHER34	136
#define ZC_R_PPC64_ADDR16_HIGHERA34	137
#define ZC_R_PPC64_ADDR16_HIGHEST34	138
#define ZC_R_PPC64_ADDR16_HIGHESTA34	139
#define ZC_R_PPC64_REL16_HIGHER34	140
#define ZC_R_PPC64_REL16_HIGHERA34	141
#define ZC_R_PPC64_REL16_HIGHEST34	142
#define ZC_R_PPC64_REL16_HIGHESTA34	143
#define ZC_R_PPC64_D28	144
#define ZC_R_PPC64_PCREL28	145
#define ZC_R_PPC64_TPREL34	146
#define ZC_R_PPC64_DTPREL34	147
#define ZC_R_PPC64_GOT_TLSGD_PCREL34	148
#define ZC_R_PPC64_GOT_TLSLD_PCREL34	149
#define ZC_R_PPC64_GOT_TPREL_PCREL34	150
#define ZC_R_PPC64_GOT_DTPREL_PCREL34	151
#define ZC_R_PPC64_REL16_HIGH	240
#define ZC_R_PPC64_REL16_HIGHA	241
#define ZC_R_PPC64_REL16_HIGHER	242
#define ZC_R_PPC64_REL16_HIGHERA	243
#define ZC_R_PPC64_REL16_HIGHEST	244
#define ZC_R_PPC64_REL16_HIGHESTA	245
#define ZC_R_PPC64_REL16DX_HA	246
#define ZC_R_PPC64_IRELATIVE	248
#define ZC_R_PPC64_REL16	249
#define ZC_R_PPC64_REL16_LO	250
#define ZC_R_PPC64_REL16_HI	251
#define ZC_R_PPC64_REL16_HA	252

/*
 * Motorola 68000 family relocation types.
 *
 * Values referenced: GNU binutils 2.46.1 m68k-elf-as, relocation type numbers
 * (0..42) of the objects it assembles from .reloc directives naming each type.
 */
#define ZC_R_68K_NONE	0
#define ZC_R_68K_32	1
#define ZC_R_68K_16	2
#define ZC_R_68K_8	3
#define ZC_R_68K_PC32	4
#define ZC_R_68K_PC16	5
#define ZC_R_68K_PC8	6
#define ZC_R_68K_GOT32	7
#define ZC_R_68K_GOT16	8
#define ZC_R_68K_GOT8	9
#define ZC_R_68K_GOT32O	10
#define ZC_R_68K_GOT16O	11
#define ZC_R_68K_GOT8O	12
#define ZC_R_68K_PLT32	13
#define ZC_R_68K_PLT16	14
#define ZC_R_68K_PLT8	15
#define ZC_R_68K_PLT32O	16
#define ZC_R_68K_PLT16O	17
#define ZC_R_68K_PLT8O	18
#define ZC_R_68K_COPY	19
#define ZC_R_68K_GLOB_DAT	20
#define ZC_R_68K_JMP_SLOT	21
#define ZC_R_68K_RELATIVE	22
#define ZC_R_68K_GNU_VTINHERIT	23
#define ZC_R_68K_GNU_VTENTRY	24
#define ZC_R_68K_TLS_GD32	25
#define ZC_R_68K_TLS_GD16	26
#define ZC_R_68K_TLS_GD8	27
#define ZC_R_68K_TLS_LDM32	28
#define ZC_R_68K_TLS_LDM16	29
#define ZC_R_68K_TLS_LDM8	30
#define ZC_R_68K_TLS_LDO32	31
#define ZC_R_68K_TLS_LDO16	32
#define ZC_R_68K_TLS_LDO8	33
#define ZC_R_68K_TLS_IE32	34
#define ZC_R_68K_TLS_IE16	35
#define ZC_R_68K_TLS_IE8	36
#define ZC_R_68K_TLS_LE32	37
#define ZC_R_68K_TLS_LE16	38
#define ZC_R_68K_TLS_LE8	39
#define ZC_R_68K_TLS_DTPMOD32	40
#define ZC_R_68K_TLS_DTPREL32	41
#define ZC_R_68K_TLS_TPREL32	42

/*
 * Field codecs.
 *
 * Values referenced: [GABI] 2013 draft, the Elf64_Ehdr, Elf64_Shdr, Elf64_Phdr, Elf64_Sym and
 * Elf64_Rela declarations (field order and sizes, hence the byte offsets):
 * Ehdr ident 0(16) type 16 machine 18 version 20 entry 24 phoff 32 shoff 40 flags 48 ehsize 52
 * phentsize 54 phnum 56 shentsize 58 shnum 60 shstrndx 62; Shdr name 0 type 4 flags 8 addr 16
 * offset 24 size 32 link 40 info 44 addralign 48 entsize 56; Phdr type 0 flags 4 offset 8
 * vaddr 16 paddr 24 filesz 32 memsz 40 align 48; Sym name 0 info 4 other 5 shndx 6 value 8
 * size 16; Rela offset 0 info 8 addend 16; Dyn tag 0 val 8.
 */

struct zc_obj_reloc;
struct zc_target;

/*
 * An ELF64 file header in host form.
 */
struct zc_elf_ehdr {
	unsigned char ident[16];
	uint16_t type, machine;
	uint32_t version;
	uint64_t entry, phoff, shoff;
	uint32_t flags;
	uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

/*
 * An ELF64 section header in host form.
 */
struct zc_elf_shdr {
	uint32_t name, type;
	uint64_t flags, addr, offset, size;
	uint32_t link, info;
	uint64_t addralign, entsize;
};

/*
 * An ELF64 program header in host form.
 */
struct zc_elf_phdr {
	uint32_t type, flags;
	uint64_t offset, vaddr, paddr, filesz, memsz, align;
};

/*
 * An ELF64 symbol in host form.
 */
struct zc_elf_sym {
	uint32_t name;
	unsigned char info, other;
	uint16_t shndx;
	uint64_t value, size;
};

/*
 * Reads a file header from bytes, which has ZC_EHDR_SIZE readable bytes.
 */
void zc_elf_get_ehdr(const unsigned char *bytes, struct zc_elf_ehdr *ehdr);

/*
 * Writes a file header as ZC_EHDR_SIZE bytes.
 */
void zc_elf_put_ehdr(unsigned char *bytes, const struct zc_elf_ehdr *ehdr);

/*
 * Reads a section header from ZC_SHDR_SIZE bytes.
 */
void zc_elf_get_shdr(const unsigned char *bytes, struct zc_elf_shdr *shdr);

/*
 * Writes a section header as ZC_SHDR_SIZE bytes.
 */
void zc_elf_put_shdr(unsigned char *bytes, const struct zc_elf_shdr *shdr);

/*
 * Reads a program header from ZC_PHDR_SIZE bytes.
 */
void zc_elf_get_phdr(const unsigned char *bytes, struct zc_elf_phdr *phdr);

/*
 * Writes a program header as ZC_PHDR_SIZE bytes.
 */
void zc_elf_put_phdr(unsigned char *bytes, const struct zc_elf_phdr *phdr);

/*
 * Reads a symbol from ZC_SYM_SIZE bytes.
 */
void zc_elf_get_sym(const unsigned char *bytes, struct zc_elf_sym *sym);

/*
 * Writes a symbol as ZC_SYM_SIZE bytes.
 */
void zc_elf_put_sym(unsigned char *bytes, const struct zc_elf_sym *sym);

/*
 * Reads a RELA entry from ZC_RELA_SIZE bytes into offset, symbol, type and addend.
 *
 * r_info carries the symbol in its high 32 bits and the type in its low 32.
 */
void zc_elf_get_rela(const unsigned char *bytes, struct zc_obj_reloc *reloc);

/*
 * Writes a RELA entry as ZC_RELA_SIZE bytes, r_info = symbol << 32 | type.
 */
void zc_elf_put_rela(unsigned char *bytes, const struct zc_obj_reloc *reloc);

/*
 * Field codecs of the ELF32 structures and of the byte orders.
 *
 * Values referenced: [GABI] 2013 draft, the Elf32_Ehdr, Elf32_Shdr, Elf32_Phdr, Elf32_Sym, Elf32_Rel,
 * Elf32_Rela and Elf32_Dyn declarations (byte offsets):
 * Ehdr ident 0(16) type 16(2) machine 18(2) version 20 entry 24 phoff 28 shoff 32 flags 36 ehsize 40(2)
 * phentsize 42(2) phnum 44(2) shentsize 46(2) shnum 48(2) shstrndx 50(2); Shdr name 0 type 4 flags 8
 * addr 12 offset 16 size 20 link 24 info 28 addralign 32 entsize 36; Phdr type 0 offset 4 vaddr 8
 * paddr 12 filesz 16 memsz 20 flags 24 align 28; Sym name 0 value 4 size 8 info 12(1) other 13(1)
 * shndx 14(2); Rel offset 0 info 4 (info = symbol << 8 | type); Rela adds addend 8; Dyn tag 0 val 4.
 */

/*
 * The byte form of an ELF file: class and data encoding.
 */
struct zc_elf_form {
	unsigned elf_class;		/* ZC_ELFCLASS32 or ZC_ELFCLASS64 */
	int big_endian;
};

/*
 * Fills form from the target's elf_class and big_endian.
 */
void zc_elf_form_of(const struct zc_target *target, struct zc_elf_form *form);

/*
 * Returns the size in a file of a file header: 52 or 64.
 */
unsigned zc_elf_ehdr_size(const struct zc_elf_form *form);

/*
 * Returns the size in a file of a section header: 40 or 64.
 */
unsigned zc_elf_shdr_size(const struct zc_elf_form *form);

/*
 * Returns the size in a file of a program header: 32 or 56.
 */
unsigned zc_elf_phdr_size(const struct zc_elf_form *form);

/*
 * Returns the size in a file of a symbol: 16 or 24.
 */
unsigned zc_elf_sym_size(const struct zc_elf_form *form);

/*
 * Returns the size in a file of a relocation entry: REL 8 or 16, RELA 12 or 24.
 */
unsigned zc_elf_rel_size(const struct zc_elf_form *form, int with_addend);

/*
 * Returns the size in a file of a dynamic entry: 8 or 16.
 */
unsigned zc_elf_dyn_size(const struct zc_elf_form *form);

/*
 * Reads a file header from zc_elf_ehdr_size(form) bytes; ELF32 fields are widened into the host structure.
 */
void zc_elf_get_ehdr_form(const struct zc_elf_form *form, const unsigned char *bytes, struct zc_elf_ehdr *ehdr);

/*
 * Writes a file header as zc_elf_ehdr_size(form) bytes.
 */
void zc_elf_put_ehdr_form(const struct zc_elf_form *form, unsigned char *bytes, const struct zc_elf_ehdr *ehdr);

/*
 * Reads a section header from zc_elf_shdr_size(form) bytes.
 */
void zc_elf_get_shdr_form(const struct zc_elf_form *form, const unsigned char *bytes, struct zc_elf_shdr *shdr);

/*
 * Writes a section header as zc_elf_shdr_size(form) bytes.
 */
void zc_elf_put_shdr_form(const struct zc_elf_form *form, unsigned char *bytes, const struct zc_elf_shdr *shdr);

/*
 * Reads a program header from zc_elf_phdr_size(form) bytes.
 */
void zc_elf_get_phdr_form(const struct zc_elf_form *form, const unsigned char *bytes, struct zc_elf_phdr *phdr);

/*
 * Writes a program header as zc_elf_phdr_size(form) bytes.
 */
void zc_elf_put_phdr_form(const struct zc_elf_form *form, unsigned char *bytes, const struct zc_elf_phdr *phdr);

/*
 * Reads a symbol from zc_elf_sym_size(form) bytes.
 */
void zc_elf_get_sym_form(const struct zc_elf_form *form, const unsigned char *bytes, struct zc_elf_sym *sym);

/*
 * Writes a symbol as zc_elf_sym_size(form) bytes.
 */
void zc_elf_put_sym_form(const struct zc_elf_form *form, unsigned char *bytes, const struct zc_elf_sym *sym);

/*
 * Reads a REL or RELA entry in the form into offset, symbol, type and addend.
 *
 * The addend is 0 for a REL entry (it lives in the section's data).
 */
void zc_elf_get_rel_form(const struct zc_elf_form *form, const unsigned char *bytes, int with_addend, struct zc_obj_reloc *reloc);

/*
 * Writes a REL or RELA entry in the form; a REL entry carries no addend.
 */
void zc_elf_put_rel_form(const struct zc_elf_form *form, unsigned char *bytes, int with_addend, const struct zc_obj_reloc *reloc);

/*
 * Reads a dynamic entry's tag (field 0) or value (field 1).
 */
uint64_t zc_elf_get_dyn_word(const struct zc_elf_form *form, const unsigned char *bytes, unsigned field);

/*
 * Writes a dynamic entry.
 */
void zc_elf_put_dyn(const struct zc_elf_form *form, unsigned char *bytes, int64_t tag, uint64_t value);

/*
 * Returns the width in bytes of the field a REL relocation of this machine patches, where its implicit
 * addend is stored; 0 when the type has no field or is unknown.
 */
unsigned zc_elf_rel_field_size(uint16_t machine, uint32_t type);

/*
 * Tells whether the addend stored in that field is sign-extended (PC-relative types): 1 or 0.
 */
int zc_elf_rel_field_signed(uint16_t machine, uint32_t type);

#endif
