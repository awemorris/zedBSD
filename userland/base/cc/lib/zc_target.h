/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The description of a target CPU: the sizes and alignments of the C types,
 * the signedness of char and wchar_t, the long double format, and the ELF
 * values every object for the target carries.  All three targets are LP64
 * and little endian.
 */

#ifndef ZCC_LIB_ZC_TARGET_H
#define ZCC_LIB_ZC_TARGET_H

#include <stdint.h>

#include "lib/zc_num.h"

/*
 * The CPUs the tools generate code for.
 */
enum zc_arch {
	ZC_ARCH_X86_64,
	ZC_ARCH_ARM64,
	ZC_ARCH_RISCV64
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
};

/*
 * The three targets.  Each is an object of its own, so that constant tables
 * elsewhere (the code generators', assemblers' and linkers' operation
 * tables) can hold its address.
 */
extern const struct zc_target zc_target_x86_64;
extern const struct zc_target zc_target_arm64;
extern const struct zc_target zc_target_riscv64;

/*
 * Looks up a target by name: NULL when unknown.
 *
 * Accepts "x86_64", "amd64", "arm64", "aarch64" and "riscv64", case
 * sensitive.
 */
const struct zc_target *zc_target_find(const char *name);

/*
 * Returns the target this build of the tools runs on.
 *
 * Decided by the predefined macros of the compiler that built the tools
 * (__x86_64__, __aarch64__, __riscv with __riscv_xlen 64); NULL when the
 * host CPU has no back end.
 */
const struct zc_target *zc_target_default(void);

/*
 * Looks up a target by its ELF e_machine value: NULL when unknown.
 */
const struct zc_target *zc_target_for_machine(uint16_t machine);

#endif
