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
#include <stdio.h>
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
 * and fill, the binary128 long double helpers the C library provides
 * (static link: libzedbsd-compiler-rt.a; dynamic link: libc.so), and the
 * thread-local address function of the general-dynamic access model.
 *
 * Values referenced: the function names of the tree's src/libc/compiler-runtime128.c;
 * [RVPSABI] "Thread Local Storage" (the call of __tls_get_addr in the general-dynamic sequence).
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
	"__tls_get_addr",
	NULL
};

/*
 * The run-time functions an i386 or m68k back end may call: block copy and
 * fill, the 64-bit integer helpers every 32-bit target needs, and the
 * software floating-point helpers (single and double arithmetic,
 * comparisons, and conversions to and from 32- and 64-bit integers) that
 * -msoft-float and the conversions the hardware lacks use.
 *
 * Values referenced: the function names of the tree's src/libc/compiler-runtime.c and
 * src/libc/softfloat.c (libzedbsd-compiler-rt.a), which follow the libgcc and compiler-rt names.
 */
static const char *const zc_soft32_runtime[] = {
	"memcpy",
	"memset",
	"__divdi3",
	"__udivdi3",
	"__moddi3",
	"__umoddi3",
	"__muldi3",
	"__ashldi3",
	"__lshrdi3",
	"__ashrdi3",
	"__addsf3",
	"__subsf3",
	"__mulsf3",
	"__divsf3",
	"__adddf3",
	"__subdf3",
	"__muldf3",
	"__divdf3",
	"__eqsf2",
	"__nesf2",
	"__ltsf2",
	"__lesf2",
	"__gtsf2",
	"__gesf2",
	"__eqdf2",
	"__nedf2",
	"__ltdf2",
	"__ledf2",
	"__gtdf2",
	"__gedf2",
	"__extendsfdf2",
	"__truncdfsf2",
	"__floatsisf",
	"__floatsidf",
	"__floatdisf",
	"__floatdidf",
	"__floatunsisf",
	"__floatunsidf",
	"__floatundisf",
	"__floatundidf",
	"__fixsfsi",
	"__fixdfsi",
	"__fixsfdi",
	"__fixdfdi",
	"__fixunssfsi",
	"__fixunsdfsi",
	"__fixunssfdi",
	"__fixunsdfdi",
	NULL
};

/*
 * The run-time functions a ppc32 back end may call: block copy and fill,
 * the 64-bit integer helpers, and the conversions to unsigned 32-bit and
 * to and from 64-bit integers that the FPU has no instruction for.
 *
 * Values referenced: the function names of the tree's src/libc/compiler-runtime.c and the libgcc names.
 */
static const char *const zc_ppc32_runtime[] = {
	"memcpy",
	"memset",
	"__divdi3",
	"__udivdi3",
	"__moddi3",
	"__umoddi3",
	"__muldi3",
	"__ashldi3",
	"__lshrdi3",
	"__ashrdi3",
	"__floatdisf",
	"__floatdidf",
	"__floatundisf",
	"__floatundidf",
	"__fixsfdi",
	"__fixdfdi",
	"__fixunssfdi",
	"__fixunsdfdi",
	"__fixunssfsi",
	"__fixunsdfsi",
	NULL
};

/*
 * The run-time functions a ppc64 back end may call: block copy and fill,
 * and the conversions between 64-bit integers and floating point that
 * the FPU does one rounding too many for, or has no instruction for.
 *
 * Values referenced: the function names of the tree's src/libc/compiler-runtime.c and the libgcc names.
 */
static const char *const zc_ppc64_runtime[] = {
	"memcpy",
	"memset",
	"__floatundisf",
	"__floatundidf",
	"__fixunssfdi",
	"__fixunsdfdi",
	"__floatdisf",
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
	ZC_ELFCLASS64, 0, 0, ZC_CT_LONG, 0, ZC_FEAT_GENERAL_REGS_ONLY | ZC_FEAT_LONG_DOUBLE_64,
	1, 1
};

/*
 * The x86_64 target with a binary64 long double, the layout of
 * -mlong-double-64: the table of x86_64 except that long double is 8 bytes,
 * aligned to 8, in the format of double.
 */
const struct zc_target zc_target_x86_64_ld64 = {
	ZC_ARCH_X86_64, "x86_64",
	{ 1, 2, 4, 8, 8, 8, 4, 8, 8 },
	{ 1, 2, 4, 8, 8, 8, 4, 8, 8 },
	1, ZC_CT_INT, 1, ZC_FP_BINARY64, 16,
	ZC_EM_X86_64, 0, 4096, 0x400000, "/lib/ld.so",
	zc_x86_64_runtime,
	ZC_ELFCLASS64, 0, 0, ZC_CT_LONG, 0, ZC_FEAT_GENERAL_REGS_ONLY | ZC_FEAT_LONG_DOUBLE_64,
	1, 1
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
	ZC_ELFCLASS64, 0, 0, ZC_CT_LONG, 0, ZC_FEAT_GENERAL_REGS_ONLY,
	1, 1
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
	ZC_ELFCLASS64, 0, 0, ZC_CT_LONG, 0, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY | ZC_FEAT_RISCV_NO_C,
	1, 1
};

/*
 * The riscv64 target of the soft-float ABI (-mabi=lp64): the table of
 * riscv64 except that e_flags names no floating-point ABI.
 *
 * Values referenced: [RVPSABI] v1.0, "ELF Object Files", File Header (e_flags):
 * EF_RISCV_FLOAT_ABI_SOFT 0.
 */
const struct zc_target zc_target_riscv64_soft = {
	ZC_ARCH_RISCV64, "riscv64",
	{ 1, 2, 4, 8, 8, 8, 4, 8, 16 },
	{ 1, 2, 4, 8, 8, 8, 4, 8, 16 },
	0, ZC_CT_INT, 1, ZC_FP_BINARY128, 16,
	ZC_EM_RISCV, 0, 4096, 0x400000, "/lib/ld.so",
	zc_binary128_runtime,
	ZC_ELFCLASS64, 0, 0, ZC_CT_LONG, 0, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY | ZC_FEAT_RISCV_NO_C,
	1, 1
};

/*
 * The i386 target.
 *
 * Values referenced: [I386ABI] 2.1.1 Table 2.1 (Scalar Types: long long and double are 8 bytes
 * aligned to 4; char is signed; wchar_t is long, 4 bytes), 4.4.1 (the object file uses Elf32_Rel);
 * [GABI] "ELF Header" e_machine EM_386 3; long double is binary64 as the tree's llvm patch makes it.
 * The page size is the tree's (src/hal/i386/defs.h), the static base the tree's user link address
 * (mk/platform-i386/user.ld), the dynamic linker the kernel's interpreter path (include/kern/exec.h).
 */
const struct zc_target zc_target_i386 = {
	ZC_ARCH_I386, "i386",
	{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
	{ 1, 2, 4, 4, 4, 4, 4, 4, 4 },
	1, ZC_CT_INT, 1, ZC_FP_BINARY64, 16,
	ZC_EM_386, 0, 4096, 0x400000, "/lib/ld.so",
	zc_soft32_runtime,
	ZC_ELFCLASS32, 0, 1, ZC_CT_INT, 0,
	ZC_FEAT_SOFT_FLOAT | ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686 | ZC_FEAT_GENERAL_REGS_ONLY,
	1, 0
};

/*
 * The ppc32 target.
 *
 * Values referenced: [PPCABI] 3 "Fundamental Types" (char unsigned, long 4 bytes, long long and
 * double aligned to 8, wchar_t long); [GABI] "ELF Header" e_machine EM_PPC 20; long double is
 * binary64 as the tree's clang makes it.  The page size is the tree's (src/hal/ppc32/defs.h), the
 * static base the tree's user link address (mk/platform-macppc32/user.ld), the dynamic linker the
 * kernel's interpreter path (include/kern/exec.h).
 */
const struct zc_target zc_target_ppc32 = {
	ZC_ARCH_PPC32, "ppc32",
	{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
	{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
	0, ZC_CT_INT, 1, ZC_FP_BINARY64, 16,
	ZC_EM_PPC, 0, 4096, 0x40400000, "/lib/ld.so",
	zc_ppc32_runtime,
	ZC_ELFCLASS32, 1, 0, ZC_CT_INT, 0, 0,
	1, 0
};

/*
 * The ppc64 target.
 *
 * Values referenced: [ELFV2] 2.1.2.1 Table 2.1 (char unsigned, long and pointer 8 bytes, wchar_t
 * int) and 3.1 "ELF Header" (e_flags 2 for ELFv2); [GABI] "ELF Header" e_machine EM_PPC64 21; long
 * double is binary64 as the tree's clang makes it.  The page size is the tree's
 * (src/hal/ppc64/defs.h), the static base the tree's user link address
 * (mk/platform-macppc64/user.ld), the dynamic linker the kernel's interpreter path
 * (include/kern/exec.h).
 */
const struct zc_target zc_target_ppc64 = {
	ZC_ARCH_PPC64, "ppc64",
	{ 1, 2, 4, 8, 8, 8, 4, 8, 8 },
	{ 1, 2, 4, 8, 8, 8, 4, 8, 8 },
	0, ZC_CT_INT, 1, ZC_FP_BINARY64, 16,
	ZC_EM_PPC64, ZC_EF_PPC64_ABI_V2, 4096, ((uint64_t)0x1UL << 32) | 0x00400000UL, "/lib/ld.so",
	zc_ppc64_runtime,
	ZC_ELFCLASS64, 1, 0, ZC_CT_LONG, 0, ZC_FEAT_PPC_FSQRT,
	1, 0
};

/*
 * The m68k target.
 *
 * Values referenced: the tree's GCC m68k-elf probe and the GCC manual's M680x0 options
 * (-malign-int: the default aligns int, long, long long, float and double to 16 bits; char is
 * signed; the largest alignment is 2); long double is binary64 by decision.  [GABI] "ELF Header"
 * e_machine EM_68K 4.  The page size is the kernel's (include/kern/page.h).  The static base is
 * inside both the mac68k and the virt user ranges.  No dynamic linker: a dynamic link is refused.
 * The default features are the 68881/68882 coprocessor with a 68030.  An atomic type keeps the
 * alignment of its type, as [C17] 6.2.5p27 allows and as the System V practice of m68k does (the
 * largest alignment is 2, so an atomic int is 2-aligned); every other target aligns it to its size.
 */
const struct zc_target zc_target_m68k = {
	ZC_ARCH_M68K, "m68k",
	{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
	{ 1, 2, 2, 2, 2, 2, 2, 2, 2 },
	1, ZC_CT_INT, 1, ZC_FP_BINARY64, 2,
	ZC_EM_68K, 0, 4096, 0x40400000, NULL,
	zc_soft32_runtime,
	ZC_ELFCLASS32, 1, 0, ZC_CT_INT, ZC_FEAT_M68K_881,
	ZC_FEAT_SOFT_FLOAT | ZC_FEAT_M68K_040 | ZC_FEAT_M68K_881,
	0, 0
};

/*
 * The targets in enum zc_arch order, for the lookups.
 */
static const struct zc_target *const zc_targets[7] = {
	&zc_target_x86_64,
	&zc_target_arm64,
	&zc_target_riscv64,
	&zc_target_i386,
	&zc_target_ppc32,
	&zc_target_ppc64,
	&zc_target_m68k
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
	different = strcmp(name, "powerpc");
	if (different == 0)
		return &zc_target_ppc32;
	different = strcmp(name, "powerpc64");
	if (different == 0)
		return &zc_target_ppc64;

	/* Reports an unknown name. */
	return NULL;
}

/*
 * Looks up a target by a CPU name or by a triple: NULL when unknown.
 */
const struct zc_target *
zc_target_find_triple(
	const char *triple)
{
	char name[32];
	const struct zc_target *target;
	size_t length;

	/* The CPU is what comes before the first hyphen; no target has a name that long. */
	length = strcspn(triple, "-");
	if (length >= sizeof(name))
		return NULL;

	/* Looks the CPU up. */
	memcpy(name, triple, length);
	name[length] = '\0';
	target = zc_target_find(name);

	/* The target, or NULL. */
	return target;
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
#elif defined(__i386__)
	return &zc_target_i386;
#elif defined(__powerpc64__)
	return &zc_target_ppc64;
#elif defined(__powerpc__)
	return &zc_target_ppc32;
#elif defined(__m68k__)
	return &zc_target_m68k;
#else
	return NULL;
#endif
}

/*
 * Returns the CPU of target in the spelling of a triple.
 */
const char *
zc_target_triple_cpu(
	const struct zc_target *target)
{
	const char *cpu;

	/* The toolchains spell some CPUs otherwise than the targets are named. */
	cpu = target->name;
	if (target->arch == ZC_ARCH_ARM64)
		cpu = "aarch64";
	if (target->arch == ZC_ARCH_PPC32)
		cpu = "powerpc";
	if (target->arch == ZC_ARCH_PPC64)
		cpu = "powerpc64";

	/* Succeeded: the name is a string that lives as long as the program. */
	return cpu;
}

/*
 * Writes what --version prints: the name and the version, then the target triple when there is a target.
 */
void
zc_print_identity(
	FILE *stream,
	const char *program,
	const struct zc_target *target)
{
	/* The name and the version, known on every CPU. */
	fprintf(stream, "zedBSD %s %s\n", program, ZC_VERSION);

	/* Every target makes code for the one operating system. */
	if (target != NULL)
		fprintf(stream, "Target: %s-unknown-zedbsd\n", zc_target_triple_cpu(target));
}

/*
 * Writes the line -v prints.
 */
void
zc_print_version_line(
	FILE *stream,
	const char *program,
	const struct zc_target *target)
{
	/* One line, so that it can come before the messages of the run. */
	fprintf(stream, "zedBSD %s %s", program, ZC_VERSION);
	if (target != NULL)
		fprintf(stream, " (target %s)", target->name);
	fputc('\n', stream);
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

/*
 * Returns the target the features ask for: its type layout is the one the
 * front end and the preprocessor use, its e_flags the one the objects get.
 */
const struct zc_target *
zc_target_for_features(
	const struct zc_target *target,
	unsigned features)
{
	/* The binary64 long double of x86_64 has a layout of its own. */
	if (target != NULL && target->arch == ZC_ARCH_X86_64 && (features & ZC_FEAT_LONG_DOUBLE_64) != 0)
		return &zc_target_x86_64_ld64;

	/* The objects of the soft-float ABI of riscv64 say so in their e_flags. */
	if (target != NULL && target->arch == ZC_ARCH_RISCV64 && (features & ZC_FEAT_SOFT_FLOAT) != 0)
		return &zc_target_riscv64_soft;

	/* Every other choice keeps the target. */
	return target;
}

/*
 * Returns the widest atomic access, in bytes, that code for the target with
 * the features does with its own instructions: 0, 4 or 8.
 */
unsigned
zc_target_atomic_inline_max(
	const struct zc_target *target,
	unsigned features)
{
	/* The widths follow the instructions each CPU has: no default, so a new CPU is a compiler warning. */
	switch (target->arch) {
	case ZC_ARCH_X86_64:
	case ZC_ARCH_ARM64:
	case ZC_ARCH_RISCV64:
	case ZC_ARCH_PPC64:
		/* Succeeded: the 64-bit CPUs do 8 bytes. */
		return 8;

	case ZC_ARCH_I386:
		/* CMPXCHG8B is from the 586, CMPXCHG and XADD from the 486; a 386 has neither. */
		if ((features & ZC_FEAT_X86_586) != 0)
			return 8;

		if ((features & ZC_FEAT_X86_486) != 0)
			return 4;

		/* Succeeded: the 386 does none in its own instructions. */
		return 0;

	case ZC_ARCH_PPC32:
	case ZC_ARCH_M68K:
		/* lwarx and stwcx. (PowerPC) and CAS (m68k) reach 4 bytes. */
		return 4;
	}

	/* An arch outside the enumeration is a broken table. */
	zc_internal_error(__FILE__, __LINE__, "target with an unknown arch");
	return 0;
}
