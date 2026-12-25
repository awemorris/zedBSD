/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the rows of the target table that the 32-bit and big-endian targets add (i386, ppc32,
 * ppc64, m68k), the new fields of the existing rows, the run-time function lists and the lookups.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"

/*
 * The expected row of one target, written out from the psABIs and the tree's link addresses.
 */
struct test_row {
	const struct zc_target *target;
	enum zc_arch arch;
	const char *name;
	unsigned size[ZC_CT_COUNT];
	unsigned align[ZC_CT_COUNT];
	int char_is_signed;
	enum zc_ctype wchar_type;
	int wchar_is_signed;
	enum zc_fp_format long_double_format;
	unsigned max_align;
	unsigned machine;
	unsigned flags;
	unsigned long static_base_low;
	unsigned long static_base_high;
	const char *dynamic_linker;
	unsigned elf_class;
	int big_endian;
	int rel_objects;
	enum zc_ctype size_type;
	unsigned default_features;
	unsigned allowed_features;
	unsigned runtime_count;
};

/* Returns how many names the NULL-terminated list holds. */
static unsigned
count_names(const char *const *names)
{
	unsigned count;

	/* Counts up to the terminator. */
	count = 0;
	while (names[count] != NULL)
		count++;

	/* Succeeded: the count. */
	return count;
}

/* Tells whether the list holds the name: 1 or 0. */
static int
has_name(const char *const *names, const char *name)
{
	unsigned index;

	/* Looks for the spelling. */
	for (index = 0; names[index] != NULL; index++) {
		if (strcmp(names[index], name) == 0)
			return 1;
	}

	/* Not in the list. */
	return 0;
}

/* Checks that no name of the list appears twice. */
static void
check_no_duplicates(const char *const *names)
{
	unsigned first;
	unsigned second;
	unsigned count;

	/* Compares every pair. */
	count = count_names(names);
	for (first = 0; first < count; first++) {
		for (second = first + 1; second < count; second++)
			CHECK(strcmp(names[first], names[second]) != 0);
	}
}

/* Checks one row against its expected values. */
static void
check_row(const struct test_row *row)
{
	const struct zc_target *target;
	unsigned type;
	uint64_t base;

	/* Every value of the table row. */
	target = row->target;
	CHECK_U64(target->arch, row->arch);
	CHECK_STR(target->name, row->name);
	for (type = 0; type < ZC_CT_COUNT; type++) {
		CHECK_U64(target->size[type], row->size[type]);
		CHECK_U64(target->align[type], row->align[type]);
	}
	CHECK(target->char_is_signed == row->char_is_signed);
	CHECK_U64(target->wchar_type, row->wchar_type);
	CHECK(target->wchar_is_signed == row->wchar_is_signed);
	CHECK_U64(target->long_double_format, row->long_double_format);
	CHECK_U64(target->max_align, row->max_align);
	CHECK_U64(target->elf_machine, row->machine);
	CHECK_U64(target->elf_flags, row->flags);
	CHECK_U64(target->page_size, 4096);
	base = ((uint64_t)row->static_base_high << 32) | (uint64_t)row->static_base_low;
	CHECK_U64(target->static_base, base);
	if (row->dynamic_linker == NULL)
		CHECK(target->dynamic_linker == NULL);
	else
		CHECK_STR(target->dynamic_linker, row->dynamic_linker);
	CHECK_U64(target->elf_class, row->elf_class);
	CHECK(target->big_endian == row->big_endian);
	CHECK(target->rel_objects == row->rel_objects);
	CHECK_U64(target->size_type, row->size_type);
	CHECK_U64(target->default_features, row->default_features);
	CHECK_U64(target->allowed_features, row->allowed_features);
	CHECK_U64(count_names(target->runtime_functions), row->runtime_count);
	CHECK(has_name(target->runtime_functions, "memcpy"));
	CHECK(has_name(target->runtime_functions, "memset"));
	check_no_duplicates(target->runtime_functions);
}

/* Checks the four new rows, from [I386ABI] 2.1.1, [PPCABI] 3, [ELFV2] 2.1.2.1 and the m68k probes. */
static void
test_new_rows(void)
{
	static const struct test_row rows[4] = {
		/* i386: long long and double are 8 bytes aligned to 4; char signed; ELF32 REL; page 4096; base 0x400000. */
		{
			&zc_target_i386, ZC_ARCH_I386, "i386",
			{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
			{ 1, 2, 4, 4, 4, 4, 4, 4, 4 },
			1, ZC_CT_INT, 1, ZC_FP_BINARY64, 16, 3, 0, 0x400000UL, 0, "/lib/ld.so",
			ZC_ELFCLASS32, 0, 1, ZC_CT_INT, 0,
			ZC_FEAT_SOFT_FLOAT | ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686 | ZC_FEAT_GENERAL_REGS_ONLY, 48
		},
		/* ppc32: char unsigned; long long and double aligned to 8; ELF32 big endian RELA. */
		{
			&zc_target_ppc32, ZC_ARCH_PPC32, "ppc32",
			{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
			{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
			0, ZC_CT_INT, 1, ZC_FP_BINARY64, 16, 20, 0, 0x40400000UL, 0, "/lib/ld.so",
			ZC_ELFCLASS32, 1, 0, ZC_CT_INT, 0, 0, 20
		},
		/* ppc64: long and pointer 8 bytes; ELFv2 flags 2; ELF64 big endian; size_t is unsigned long. */
		{
			&zc_target_ppc64, ZC_ARCH_PPC64, "ppc64",
			{ 1, 2, 4, 8, 8, 8, 4, 8, 8 },
			{ 1, 2, 4, 8, 8, 8, 4, 8, 8 },
			0, ZC_CT_INT, 1, ZC_FP_BINARY64, 16, 21, 2, 0x00400000UL, 1, "/lib/ld.so",
			ZC_ELFCLASS64, 1, 0, ZC_CT_LONG, 0, ZC_FEAT_PPC_FSQRT, 7
		},
		/* m68k: everything wider than a byte is aligned to 2; max alignment 2; no dynamic linker; the FPU by default. */
		{
			&zc_target_m68k, ZC_ARCH_M68K, "m68k",
			{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
			{ 1, 2, 2, 2, 2, 2, 2, 2, 2 },
			1, ZC_CT_INT, 1, ZC_FP_BINARY64, 2, 4, 0, 0x40400000UL, 0, NULL,
			ZC_ELFCLASS32, 1, 0, ZC_CT_INT, ZC_FEAT_M68K_881,
			ZC_FEAT_SOFT_FLOAT | ZC_FEAT_M68K_040 | ZC_FEAT_M68K_881, 48
		}
	};
	unsigned index;

	/* Each row. */
	for (index = 0; index < 4; index++)
		check_row(&rows[index]);

	/* Only m68k keeps the alignment of the type for an atomic type; the others align it to its size. */
	CHECK_I64(zc_target_i386.atomic_align_to_size, 1);
	CHECK_I64(zc_target_ppc32.atomic_align_to_size, 1);
	CHECK_I64(zc_target_ppc64.atomic_align_to_size, 1);
	CHECK_I64(zc_target_m68k.atomic_align_to_size, 0);
}

/* Checks that the three existing rows keep their behavior: the new fields say LP64, little endian, RELA, no features. */
static void
test_existing_rows(void)
{
	const struct zc_target *table[3];
	unsigned index;

	/* The three tables. */
	table[0] = &zc_target_x86_64;
	table[1] = &zc_target_arm64;
	table[2] = &zc_target_riscv64;

	/* The fields added for the other targets are the LP64, little-endian, RELA values. */
	for (index = 0; index < 3; index++) {
		CHECK_U64(table[index]->elf_class, ZC_ELFCLASS64);
		CHECK(table[index]->big_endian == 0);
		CHECK(table[index]->rel_objects == 0);
		CHECK_U64(table[index]->size_type, ZC_CT_LONG);
		CHECK_U64(table[index]->default_features, 0);
		CHECK_U64(table[index]->allowed_features, table[index]->arch == ZC_ARCH_RISCV64 ? ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY | ZC_FEAT_RISCV_NO_C : table[index]->arch == ZC_ARCH_X86_64 ? ZC_FEAT_GENERAL_REGS_ONLY | ZC_FEAT_LONG_DOUBLE_64 : ZC_FEAT_GENERAL_REGS_ONLY);
		CHECK_I64(table[index]->atomic_align_to_size, 1);
	}
}

/* Checks the x86_64 variant with a binary64 long double and the choice of a table by the features. */
static void
test_long_double_64(void)
{
	const struct zc_target *variant;
	unsigned type;

	/* The variant differs from x86_64 in long double only. */
	variant = &zc_target_x86_64_ld64;
	CHECK_U64(variant->size[ZC_CT_LONG_DOUBLE], 8);
	CHECK_U64(variant->align[ZC_CT_LONG_DOUBLE], 8);
	CHECK_U64(variant->long_double_format, ZC_FP_BINARY64);
	for (type = 0; type < ZC_CT_LONG_DOUBLE; type++) {
		CHECK_U64(variant->size[type], zc_target_x86_64.size[type]);
		CHECK_U64(variant->align[type], zc_target_x86_64.align[type]);
	}
	CHECK_U64(variant->arch, ZC_ARCH_X86_64);
	CHECK(strcmp(variant->name, zc_target_x86_64.name) == 0);
	CHECK_U64(variant->char_is_signed, zc_target_x86_64.char_is_signed);
	CHECK_U64(variant->wchar_type, zc_target_x86_64.wchar_type);
	CHECK_U64(variant->wchar_is_signed, zc_target_x86_64.wchar_is_signed);
	CHECK_U64(variant->max_align, zc_target_x86_64.max_align);
	CHECK_U64(variant->elf_machine, zc_target_x86_64.elf_machine);
	CHECK_U64(variant->elf_flags, zc_target_x86_64.elf_flags);
	CHECK_U64(variant->page_size, zc_target_x86_64.page_size);
	CHECK_U64(variant->static_base, zc_target_x86_64.static_base);
	CHECK(strcmp(variant->dynamic_linker, zc_target_x86_64.dynamic_linker) == 0);
	CHECK(variant->runtime_functions == zc_target_x86_64.runtime_functions);
	CHECK_U64(variant->elf_class, zc_target_x86_64.elf_class);
	CHECK_U64(variant->big_endian, zc_target_x86_64.big_endian);
	CHECK_U64(variant->rel_objects, zc_target_x86_64.rel_objects);
	CHECK_U64(variant->size_type, zc_target_x86_64.size_type);
	CHECK_U64(variant->default_features, zc_target_x86_64.default_features);
	CHECK_U64(variant->allowed_features, zc_target_x86_64.allowed_features);
	CHECK_U64(variant->atomic_align_to_size, zc_target_x86_64.atomic_align_to_size);

	/* The lookups return the table of x86_64, never the variant. */
	CHECK(zc_target_find("x86_64") == &zc_target_x86_64);
	CHECK(zc_target_for_machine(62) == &zc_target_x86_64);

	/* A triple names the CPU by its first part; a CPU alone is one too. */
	CHECK(zc_target_find_triple("x86_64-unknown-zedbsd") == &zc_target_x86_64);
	CHECK(zc_target_find_triple("aarch64-unknown-zedbsd") == &zc_target_arm64);
	CHECK(zc_target_find_triple("riscv64") == &zc_target_riscv64);
	CHECK(zc_target_find_triple("") == NULL);
	CHECK(zc_target_find_triple("-unknown-zedbsd") == NULL);
	CHECK(zc_target_find_triple("x86_64_v9-unknown-zedbsd") == NULL);
	CHECK(zc_target_find_triple("x86_64x86_64x86_64x86_64x86_64x86_64-zedbsd") == NULL);

	/* The features choose the variant of x86_64 and of riscv64. */
	CHECK(zc_target_for_features(&zc_target_x86_64, ZC_FEAT_LONG_DOUBLE_64) == &zc_target_x86_64_ld64);
	CHECK(zc_target_for_features(&zc_target_x86_64, 0) == &zc_target_x86_64);
	CHECK(zc_target_for_features(&zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY) == &zc_target_x86_64);
	CHECK(zc_target_for_features(&zc_target_arm64, ZC_FEAT_LONG_DOUBLE_64) == &zc_target_arm64);
	CHECK(zc_target_for_features(&zc_target_riscv64, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY) == &zc_target_riscv64_soft);
	CHECK(zc_target_for_features(&zc_target_riscv64, ZC_FEAT_GENERAL_REGS_ONLY) == &zc_target_riscv64);
	CHECK_U64(zc_target_riscv64_soft.arch, ZC_ARCH_RISCV64);
	CHECK_U64(zc_target_riscv64_soft.elf_flags, 0);
}

/* Checks the run-time function lists: the shared 32-bit soft-float list and the ppc lists. */
static void
test_runtime_lists(void)
{
	/* i386 and m68k may call the soft-float helpers, so they hold the whole comparison and conversion set. */
	CHECK(has_name(zc_target_i386.runtime_functions, "__divdi3"));
	CHECK(has_name(zc_target_i386.runtime_functions, "__ashrdi3"));
	CHECK(has_name(zc_target_i386.runtime_functions, "__addsf3"));
	CHECK(has_name(zc_target_i386.runtime_functions, "__divdf3"));
	CHECK(has_name(zc_target_i386.runtime_functions, "__gesf2"));
	CHECK(has_name(zc_target_i386.runtime_functions, "__nedf2"));
	CHECK(has_name(zc_target_i386.runtime_functions, "__extendsfdf2"));
	CHECK(has_name(zc_target_i386.runtime_functions, "__truncdfsf2"));
	CHECK(has_name(zc_target_i386.runtime_functions, "__floatunsidf"));
	CHECK(has_name(zc_target_i386.runtime_functions, "__fixunssfsi"));
	CHECK(has_name(zc_target_m68k.runtime_functions, "__fixunsdfdi"));
	CHECK(has_name(zc_target_m68k.runtime_functions, "__floatunsisf"));

	/* ppc32 has the 64-bit helpers and the unsigned 32-bit conversions, but no software arithmetic. */
	CHECK(has_name(zc_target_ppc32.runtime_functions, "__udivdi3"));
	CHECK(has_name(zc_target_ppc32.runtime_functions, "__fixunsdfsi"));
	CHECK(has_name(zc_target_ppc32.runtime_functions, "__floatundidf"));
	CHECK(!has_name(zc_target_ppc32.runtime_functions, "__addsf3"));

	/* ppc64 has only the five conversions the FPU lacks, and no 64-bit integer helper. */
	CHECK(has_name(zc_target_ppc64.runtime_functions, "__floatundisf"));
	CHECK(has_name(zc_target_ppc64.runtime_functions, "__floatundidf"));
	CHECK(has_name(zc_target_ppc64.runtime_functions, "__fixunssfdi"));
	CHECK(has_name(zc_target_ppc64.runtime_functions, "__fixunsdfdi"));
	CHECK(has_name(zc_target_ppc64.runtime_functions, "__floatdisf"));
	CHECK(!has_name(zc_target_ppc64.runtime_functions, "__divdi3"));
	CHECK(!has_name(zc_target_ppc64.runtime_functions, "__floatdidf"));
}

/* Checks that arm64 and riscv64 may call the thread-local address function of the general-dynamic model, beside the block helpers and the 24 binary128 helpers. */
static void
test_tls_runtime_function(void)
{
	/* The list is the two block helpers, the 24 long double helpers and the thread-local address function. */
	CHECK(has_name(zc_target_arm64.runtime_functions, "__tls_get_addr"));
	CHECK(has_name(zc_target_riscv64.runtime_functions, "__tls_get_addr"));
	CHECK_U64(count_names(zc_target_arm64.runtime_functions), 27);
	CHECK_U64(count_names(zc_target_riscv64.runtime_functions), 27);
	check_no_duplicates(zc_target_riscv64.runtime_functions);

	/* x86_64 does its own thread-local access by instructions and keeps its two helpers. */
	CHECK(!has_name(zc_target_x86_64.runtime_functions, "__tls_get_addr"));
}

/* Checks the widest atomic access the target does in instructions, for every target and every i386 feature set (the widths of the ISA documents). */
static void
test_atomic_inline_max(void)
{
	/* The 64-bit CPUs with their atomic instructions: 8 bytes, whatever the features. */
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_x86_64, 0), 8);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_arm64, 0), 8);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_riscv64, 0), 8);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_ppc64, ZC_FEAT_PPC_FSQRT), 8);

	/* i386: a 386 has no CMPXCHG and XADD, a 486 has them, a 586 has CMPXCHG8B too. */
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_i386, 0), 0);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_i386, ZC_FEAT_SOFT_FLOAT), 0);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_i386, ZC_FEAT_X86_486), 4);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_i386, ZC_FEAT_X86_486 | ZC_FEAT_SOFT_FLOAT), 4);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_i386, ZC_FEAT_X86_486 | ZC_FEAT_X86_586), 8);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_i386, ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686), 8);

	/* ppc32 has lwarx and stwcx. only, m68k has CAS on bytes, words and longs. */
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_ppc32, 0), 4);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_ppc32, ZC_FEAT_PPC_FSQRT), 4);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_m68k, ZC_FEAT_M68K_881), 4);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_m68k, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_M68K_040), 4);

	/* The defaults of each target give the same widths. */
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_i386, zc_target_i386.default_features), 0);
	CHECK_U64(zc_target_atomic_inline_max(&zc_target_m68k, zc_target_m68k.default_features), 4);
}

/* Checks the lookups by name, by ELF machine number and the default target. */
static void
test_lookups(void)
{
	/* The new names and their aliases. */
	CHECK(zc_target_find("i386") == &zc_target_i386);
	CHECK(zc_target_find("ppc32") == &zc_target_ppc32);
	CHECK(zc_target_find("powerpc") == &zc_target_ppc32);
	CHECK(zc_target_find("ppc64") == &zc_target_ppc64);
	CHECK(zc_target_find("powerpc64") == &zc_target_ppc64);
	CHECK(zc_target_find("m68k") == &zc_target_m68k);

	/* The old names still find the old targets. */
	CHECK(zc_target_find("x86_64") == &zc_target_x86_64);
	CHECK(zc_target_find("aarch64") == &zc_target_arm64);
	CHECK(zc_target_find("riscv64") == &zc_target_riscv64);

	/* CPU levels are -march values, not target names; other spellings and cases are not accepted. */
	CHECK(zc_target_find("i486") == NULL);
	CHECK(zc_target_find("i586") == NULL);
	CHECK(zc_target_find("i686") == NULL);
	CHECK(zc_target_find("ppc") == NULL);
	CHECK(zc_target_find("PPC32") == NULL);
	CHECK(zc_target_find("m68000") == NULL);
	CHECK(zc_target_find("sparc") == NULL);

	/* The ELF machine numbers: EM_386 3, EM_68K 4, EM_PPC 20, EM_PPC64 21. */
	CHECK(zc_target_for_machine(3) == &zc_target_i386);
	CHECK(zc_target_for_machine(4) == &zc_target_m68k);
	CHECK(zc_target_for_machine(20) == &zc_target_ppc32);
	CHECK(zc_target_for_machine(21) == &zc_target_ppc64);
	CHECK(zc_target_for_machine(62) == &zc_target_x86_64);
	CHECK(zc_target_for_machine(5) == NULL);
	CHECK(zc_target_for_machine(22) == NULL);
	CHECK(zc_target_for_machine(0) == NULL);

	/* The default target is the CPU this test program was built for. */
#if defined(__x86_64__)
	CHECK(zc_target_default() == &zc_target_x86_64);
#elif defined(__aarch64__)
	CHECK(zc_target_default() == &zc_target_arm64);
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 64)
	CHECK(zc_target_default() == &zc_target_riscv64);
#elif defined(__i386__)
	CHECK(zc_target_default() == &zc_target_i386);
#elif defined(__powerpc64__)
	CHECK(zc_target_default() == &zc_target_ppc64);
#elif defined(__powerpc__)
	CHECK(zc_target_default() == &zc_target_ppc32);
#elif defined(__m68k__)
	CHECK(zc_target_default() == &zc_target_m68k);
#else
	CHECK(zc_target_default() == NULL);
#endif
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_new_rows();
	test_existing_rows();
	test_long_double_64();
	test_runtime_lists();
	test_tls_runtime_function();
	test_atomic_inline_max();
	test_lookups();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_target");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
