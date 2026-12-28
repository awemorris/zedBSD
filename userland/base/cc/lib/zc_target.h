/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The description of a target CPU: the sizes and alignments of the C types,
 * the signedness of char and wchar_t, the long double format, and the ELF
 * values every object for the target carries, and the object file form
 * (class, byte order, REL or RELA) and the CPU features the code generator
 * may use.
 */

#ifndef ZCC_LIB_ZC_TARGET_H
#define ZCC_LIB_ZC_TARGET_H

#include <stdint.h>
#include <stdio.h>

#include "lib/zc_num.h"

/*
 * The CPUs the tools generate code for.
 */
enum zc_arch {
	ZC_ARCH_X86_64,
	ZC_ARCH_ARM64,
	ZC_ARCH_RISCV64,
	ZC_ARCH_I386,
	ZC_ARCH_PPC32,
	ZC_ARCH_PPC64,
	ZC_ARCH_M68K
};

/*
 * The CPU whose issue rules the code generator orders instructions for, chosen by -mtune= or by -mcpu=.  It changes
 * only the order of instructions, never which instructions the code may use (the ZC_FEAT_* bits say that).
 */
enum zc_tune {
	ZC_TUNE_NONE,		/* no CPU: the order of the instructions is left as it is */
	ZC_TUNE_SUKUNA		/* the Sukuna RISC processor, a riscv64 CPU */
};

/*
 * The C types whose size and alignment a target fixes.
 */
enum zc_ctype {
	ZC_CT_CHAR, ZC_CT_SHORT, ZC_CT_INT, ZC_CT_LONG, ZC_CT_LONG_LONG,
	ZC_CT_POINTER, ZC_CT_FLOAT, ZC_CT_DOUBLE, ZC_CT_LONG_DOUBLE,
	ZC_CT_COUNT
};

/*
 * One target: a constant table entry that every part of the tools reads.
 */
struct zc_target {
	enum zc_arch arch;
	const char *name;		/* "x86_64", "arm64", "riscv64" */
	unsigned size[ZC_CT_COUNT];	/* bytes */
	unsigned align[ZC_CT_COUNT];	/* bytes */
	int char_is_signed;
	enum zc_ctype wchar_type;	/* ZC_CT_INT */
	int wchar_is_signed;
	enum zc_fp_format long_double_format;
	unsigned max_align;		/* largest fundamental alignment, 16 */
	uint16_t elf_machine;		/* EM_X86_64, EM_AARCH64, EM_RISCV */
	uint32_t elf_flags;		/* e_flags of every object */
	uint64_t page_size;		/* 4096 */
	uint64_t static_base;		/* first address of an ET_EXEC, 0x400000 */
	const char *dynamic_linker;	/* "/lib/ld.so" */
	const char *const *runtime_functions;	/* NULL-terminated: functions backends may call (memcpy, memset; binary128 helpers on arm64 and riscv64) */
	unsigned elf_class;		/* ZC_ELFCLASS32 or ZC_ELFCLASS64 */
	int big_endian;			/* 1 for ppc32, ppc64 and m68k */
	int rel_objects;		/* 1 when relocatable objects use SHT_REL with implicit addends (i386) */
	enum zc_ctype size_type;	/* ZC_CT_LONG (LP64) or ZC_CT_INT (ILP32): size_t is its unsigned type, ptrdiff_t its signed */
	unsigned default_features;	/* ZC_FEAT_* when the driver is given none */
	unsigned allowed_features;	/* ZC_FEAT_* this target accepts */
	int atomic_align_to_size;	/* 1 when an atomic type of 1, 2, 4, 8 or 16 bytes is aligned to its size; 0 (m68k) when it keeps the alignment of its type */
	int has_int128;			/* 1 when the front end offers __int128 and unsigned __int128: x86_64, arm64 and riscv64 */
};

/*
 * The CPU features a CPU level or a floating-point choice allows the code
 * generator to use.
 */
#define ZC_FEAT_SOFT_FLOAT	0x0001U	/* no floating-point instructions: helper calls, integer-register returns */
#define ZC_FEAT_X86_486		0x0002U	/* BSWAP, XADD, CMPXCHG */
#define ZC_FEAT_X86_586		0x0004U	/* CMPXCHG8B, RDTSC (implies 486) */
#define ZC_FEAT_X86_686		0x0008U	/* CMOVcc, FCOMI/FUCOMI, FCMOVcc (implies 586) */
#define ZC_FEAT_PPC_FSQRT	0x0010U	/* the optional fsqrt (970); not used by C89 code */
#define ZC_FEAT_M68K_040	0x0020U	/* 68040 FPU subset: no FINTRZ and the other trapped instructions */
#define ZC_FEAT_M68K_881	0x0040U	/* a 68881/68882 coprocessor with a 68030 */
#define ZC_FEAT_GENERAL_REGS_ONLY	0x0080U	/* no floating-point or vector register (-mgeneral-regs-only) */
#define ZC_FEAT_LONG_DOUBLE_64	0x0100U	/* x86_64: long double is binary64, the same as double (-mlong-double-64) */
#define ZC_FEAT_RISCV_NO_C	0x0200U	/* riscv64: no compressed instruction (-march without c, or a CPU that has none) */

/*
 * The targets.  Each is an object of its own, so that constant tables
 * elsewhere (the code generators', assemblers' and linkers' operation
 * tables) can hold its address.
 */
extern const struct zc_target zc_target_x86_64;
extern const struct zc_target zc_target_arm64;
extern const struct zc_target zc_target_riscv64;
extern const struct zc_target zc_target_i386;
extern const struct zc_target zc_target_ppc32;
extern const struct zc_target zc_target_ppc64;
extern const struct zc_target zc_target_m68k;

/*
 * The x86_64 target with a binary64 long double.  It is not a member of the
 * lookup table: zc_target_find, zc_target_for_machine and zc_target_default
 * never return it.
 */
extern const struct zc_target zc_target_x86_64_ld64;

/*
 * The riscv64 target of the soft-float ABI (-mabi=lp64).  Like the one
 * above it is not a member of the lookup table.
 */
extern const struct zc_target zc_target_riscv64_soft;

/*
 * Looks up a target by name: NULL when unknown.
 *
 * Accepts "x86_64", "amd64", "arm64", "aarch64" and "riscv64", case
 * sensitive.
 */
const struct zc_target *zc_target_find(const char *name);

/*
 * Looks up a target by a CPU name or by a triple, such as
 * "x86_64-unknown-zedbsd": NULL when unknown.
 *
 * Only the part before the first hyphen is read, as zc_target_find reads a
 * name.
 */
const struct zc_target *zc_target_find_triple(const char *triple);

/*
 * Returns the target this build of the tools runs on.
 *
 * Decided by the predefined macros of the compiler that built the tools
 * (__x86_64__, __aarch64__, __riscv with __riscv_xlen 64); NULL when the
 * host CPU has no back end.
 */
const struct zc_target *zc_target_default(void);

/*
 * Returns the CPU of target (not NULL) in the spelling of a triple such as
 * x86_64-unknown-zedbsd: a string that lives as long as the program.
 */
const char *zc_target_triple_cpu(const struct zc_target *target);

/*
 * Writes what --version prints: a line with the program's name and the
 * version, then a line with the target triple unless target is NULL.
 */
void zc_print_identity(FILE *stream, const char *program, const struct zc_target *target);

/*
 * Writes the line -v prints: the program's name, the version and the name of
 * the target, which is left out when target is NULL.
 */
void zc_print_version_line(FILE *stream, const char *program, const struct zc_target *target);

/*
 * Looks up a target by its ELF e_machine value: NULL when unknown.
 */
const struct zc_target *zc_target_for_machine(uint16_t machine);

/*
 * Returns the target the features ask for: the target itself, the binary64 long
 * double variant of x86_64 when the features have ZC_FEAT_LONG_DOUBLE_64, or
 * the soft-float variant of riscv64 (e_flags without a floating-point ABI) when
 * they have ZC_FEAT_SOFT_FLOAT.  The front end, the preprocessor and the
 * assembler use it; the linker takes its ABI from its inputs.
 */
const struct zc_target *zc_target_for_features(const struct zc_target *target, unsigned features);

/*
 * Returns the widest atomic access, in bytes, that code for the target with
 * the features does with its own instructions: 0, 4 or 8.  An atomic object
 * of 1, 2, 4 or 8 bytes no wider than this is lock-free; a wider one is
 * reached through the sized __atomic_* functions of the C library.
 *
 * Values referenced: [SDM2] CMPXCHG, XADD (486) and CMPXCHG8B (586); [PEM32] 8
 * (lwarx, stwcx.); [PEM64] 8 (ldarx, stdcx.); [M68KPRM] CAS.
 */
unsigned zc_target_atomic_inline_max(const struct zc_target *target, unsigned features);

#endif
