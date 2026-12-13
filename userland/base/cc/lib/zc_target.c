/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the targets and its lookups.
 *
 * The values are the C type sizes and alignments, the signedness of char
 * and wchar_t, the long double format and the ELF values of each target's
 * psABI, and the run-time helper functions code generators may call.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"

/*
 * The run-time functions an x86_64 back end may call: block copy and fill
 * only, since x86_64 code does every other operation with instructions.
 */
static const char *const zc_x86_64_runtime[] = {
	"memcpy",
	"memset",
	NULL
};

/*
 * The run-time functions an arm64 or riscv64 back end may call: block copy
 * and fill, and the binary128 long double helpers the C library provides
 * (static link: libzedbsd-compiler-rt.a; dynamic link: libc.so).
 *
 * Values referenced: the function names of the tree's src/libc/compiler-runtime128.c.
 */
static const char *const zc_binary128_runtime[] = {
	"memcpy",
	"memset",
	"__addtf3",
	"__subtf3",
	"__multf3",
	"__divtf3",
	"__extendsftf2",
	"__extenddftf2",
	"__trunctfsf2",
	"__trunctfdf2",
	"__floatsitf",
	"__floatunsitf",
	"__floatditf",
	"__floatunditf",
	"__fixtfsi",
	"__fixtfdi",
	"__fixunstfsi",
	"__fixunstfdi",
	"__eqtf2",
	"__netf2",
	"__getf2",
	"__gttf2",
	"__letf2",
	"__lttf2",
	"__cmptf2",
	"__unordtf2",
	NULL
};

/*
 * The x86_64 target.
 *
 * Values referenced: [X64] 1.0, 3.1.2 "Data Representation", Figure 3.1 (Scalar Types);
 * [GABI] "ELF Header" e_machine EM_X86_64 62.  The page size is the tree's
 * (src/hal/x86_64/defs.h), the static base the tree's user link address
 * (mk/platform-x86_64/user.ld), the dynamic linker the kernel's interpreter path
 * (include/kern/exec.h).
 */
const struct zc_target zc_target_x86_64 = {
	ZC_ARCH_X86_64, "x86_64",
	{ 1, 2, 4, 8, 8, 8, 4, 8, 16 },
	{ 1, 2, 4, 8, 8, 8, 4, 8, 16 },
	1, ZC_CT_INT, 1, ZC_FP_X87_80, 16,
	ZC_EM_X86_64, 0, 4096, 0x400000, "/lib/ld.so",
	zc_x86_64_runtime,
	ZC_ELFCLASS64, 0, 0, ZC_CT_LONG, 0, 0
};

/*
 * The arm64 target.
 *
 * Values referenced: [AAPCS64] 2026Q3, "Fundamental Data Types" and "Arithmetic Types" (char
 * and wchar_t unsigned, long double binary128); [GABI] e_machine EM_AARCH64 183.
 */
const struct zc_target zc_target_arm64 = {
	ZC_ARCH_ARM64, "arm64",
	{ 1, 2, 4, 8, 8, 8, 4, 8, 16 },
	{ 1, 2, 4, 8, 8, 8, 4, 8, 16 },
	0, ZC_CT_INT, 0, ZC_FP_BINARY128, 16,
	ZC_EM_AARCH64, 0, 4096, 0x400000, "/lib/ld.so",
	zc_binary128_runtime,
	ZC_ELFCLASS64, 0, 0, ZC_CT_LONG, 0, 0
};

/*
 * The riscv64 target.
 *
 * Values referenced: [RVPSABI] v1.0, "C/C++ type details" (char unsigned, wchar_t int, long
 * double binary128) and "File Header" (EF_RISCV_FLOAT_ABI_DOUBLE); [GABI] e_machine EM_RISCV 243.
 */
const struct zc_target zc_target_riscv64 = {
	ZC_ARCH_RISCV64, "riscv64",
	{ 1, 2, 4, 8, 8, 8, 4, 8, 16 },
	{ 1, 2, 4, 8, 8, 8, 4, 8, 16 },
	0, ZC_CT_INT, 1, ZC_FP_BINARY128, 16,
	ZC_EM_RISCV, ZC_EF_RISCV_FLOAT_ABI_DOUBLE, 4096, 0x400000, "/lib/ld.so",
	zc_binary128_runtime,
	ZC_ELFCLASS64, 0, 0, ZC_CT_LONG, 0, 0
};

/*
 * The targets in enum zc_arch order, for the lookups.
 */
static const struct zc_target *const zc_targets[3] = {
	&zc_target_x86_64,
	&zc_target_arm64,
	&zc_target_riscv64
};

/*
 * Looks up a target by name: NULL when unknown.
 */
const struct zc_target *
zc_target_find(
	const char *name)
{
	size_t index;
	int different;

	/* A missing name is not any target's name. */
	if (name == NULL)
		return NULL;

	/* Accepts the target's own name, case sensitive. */
	for (index = 0; index < ZC_COUNTOF(zc_targets); index++) {
		different = strcmp(name, zc_targets[index]->name);
		if (different == 0)
			return zc_targets[index];
	}

	/* Accepts the names the platforms and toolchains use for the same CPUs. */
	different = strcmp(name, "amd64");
	if (different == 0)
		return &zc_target_x86_64;
	different = strcmp(name, "aarch64");
	if (different == 0)
		return &zc_target_arm64;

	/* Reports an unknown name. */
	return NULL;
}

/*
 * Returns the target this build of the tools runs on.
 */
const struct zc_target *
zc_target_default(void)
{
	/*
	 * The compiler that built the tools names the CPU it targets through a
	 * predefined macro; a CPU without a back end has none of them.
	 */
#if defined(__x86_64__)
	return &zc_target_x86_64;
#elif defined(__aarch64__)
	return &zc_target_arm64;
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 64)
	return &zc_target_riscv64;
#else
	return NULL;
#endif
}

/*
 * Looks up a target by its ELF e_machine value: NULL when unknown.
 */
const struct zc_target *
zc_target_for_machine(
	uint16_t machine)
{
	size_t index;

	/* Finds the table entry that carries the machine number. */
	for (index = 0; index < ZC_COUNTOF(zc_targets); index++) {
		if (zc_targets[index]->elf_machine == machine)
			return zc_targets[index];
	}

	/* Reports a machine none of the targets has. */
	return NULL;
}
