/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's CPU detection for x86_64 and i386.
 *
 * clang turns __builtin_cpu_init into a call of __cpu_indicator_init, and __builtin_cpu_supports and __builtin_cpu_is into
 * reads of __cpu_model and __cpu_features2.  This file defines the three.  __cpu_indicator_init reads the processor's
 * CPUID answers, and for the features that use registers beyond the base set it reads XCR0 to see which register state the
 * operating system saves.  A feature is reported only when both the processor and the operating system allow it.  It also
 * runs as a constructor, so the record is filled before a program's own constructors read it.  It uses no library
 * function, thread-local storage, heap or floating point, because it may run while the C library is still starting.
 *
 * The following are reported as absent even when the processor has them, because the kernel does not let a program use
 * them or does not save their state: fsgsbase (the kernel leaves CR4.FSGSBASE clear, so the instructions fault), the
 * amx features, apxf, uintr, shstk, kl, widekl, enqcmd, pconfig, hreset, usermsr and sgx.  The following are reported as
 * absent because they are obsolete or have not shipped: lwp, raoint, prefetchi, avx10.2, movrs and avx512bmm.  The vendor
 * is told, but no processor model: the type and the subtype stay 0.
 *
 * The instructions are the platform's own glue, which the coding standard allows to be written in assembly.
 *
 * Procedure referenced: Intel 64 and IA-32 Architectures Software Developer's Manual, Volume 2 (CPUID and XGETBV) and
 * Volume 1, chapters 13 and 14 (the detection of AVX and AVX-512); AMD64 Architecture Programmer's Manual, Volume 3,
 * Appendix E; the micro-architecture levels of the x86-64 psABI.  Values referenced: the names and numbers the compiler
 * clang emits, and the GCC manual "x86 Built-in Functions".
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stddef.h>
#include <stdint.h>

/*
 * An ISO C translation unit holds at least one declaration, and on a target that is not x86 the rest of this file is left
 * out.
 */
typedef int rt_cpu_x86_unit;

#if defined(__x86_64__) || defined(__i386__)

/* The bit of leaf 1 ECX that says the operating system has enabled XSAVE, which is what makes XGETBV legal. */
#define OSXSAVE_BIT ((uint32_t)1 << 27)

/* The bit of EFLAGS that a processor with CPUID lets a program change. */
#define EFLAGS_ID_BIT 0x200000U

/* The CPUID answer words the features are decided from, as indices into the array that holds them. */
enum cpu_leaf_word {
	LEAF_1_ECX,
	LEAF_1_EDX,
	LEAF_7_EBX,
	LEAF_7_ECX,
	LEAF_7_EDX,
	LEAF_7_1_EAX,
	LEAF_7_1_EDX,
	LEAF_D_1_EAX,
	LEAF_14_EBX,
	LEAF_E1_ECX,
	LEAF_E1_EDX,
	LEAF_E8_EBX,
	LEAF_WORDS
};

/* The register state a feature needs the operating system to save; each state includes the ones before it. */
enum cpu_state {
	STATE_NONE,
	STATE_XSAVE,
	STATE_AVX,
	STATE_AVX512
};

/* The vendor numbers the compiler compares against. */
enum cpu_vendor {
	VENDOR_INTEL = 1,
	VENDOR_AMD = 2,
	VENDOR_OTHER = 5
};

/* The feature numbers of the micro-architecture levels, which no single CPUID bit stands for. */
enum cpu_level {
	LEVEL_X86_64 = 95,
	LEVEL_X86_64_V2 = 96,
	LEVEL_X86_64_V3 = 97,
	LEVEL_X86_64_V4 = 98
};

/*
 * One feature of a processor: the number the compiler asks about, the CPUID bit that tells it, and the register state
 * the operating system must save for it to be usable.
 */
struct cpu_feature {
	unsigned char number;
	unsigned char word;
	unsigned char bit;
	unsigned char state;
};

/*
 * The record the compiler reads for __builtin_cpu_is and for the features numbered 0 to 31.
 *
 * The one instance is __cpu_model below.  The layout is fixed by the code the compiler emits.
 */
struct cpu_model {
	unsigned int vendor;
	unsigned int type;
	unsigned int subtype;
	unsigned int features[1];
};

/* The names the compiler refers to.  They are hidden because the compiler reads them without the global offset table, so each program and each shared object holds its own copy. */
extern __attribute__((visibility("hidden"))) struct cpu_model __cpu_model;
extern __attribute__((visibility("hidden"))) unsigned int __cpu_features2[3];

/*
 * The vendor and the first 32 features, as __cpu_indicator_init left them.
 *
 * It is all zero until the constructor has run, which the compiler's queries take to mean no vendor and no feature.  Each
 * write of it stores the same values, so no lock protects it.
 */
struct cpu_model __cpu_model;

/*
 * The features numbered 32 to 127, as __cpu_indicator_init left them.
 *
 * Number n is bit n % 32 of word (n - 32) / 32.  It is filled and read in the same way as __cpu_model.
 */
unsigned int __cpu_features2[3];

/*
 * The features told by one CPUID bit each, by the compiler's numbers.
 *
 * The table is read only.  xsave and pku use the bits that say the operating system has enabled them, not the bits that say
 * the processor has them.
 */
static const struct cpu_feature cpu_features[] = {
	{ 0, LEAF_1_EDX, 15, STATE_NONE },	/* cmov */
	{ 1, LEAF_1_EDX, 23, STATE_NONE },	/* mmx */
	{ 2, LEAF_1_ECX, 23, STATE_NONE },	/* popcnt */
	{ 3, LEAF_1_EDX, 25, STATE_NONE },	/* sse */
	{ 4, LEAF_1_EDX, 26, STATE_NONE },	/* sse2 */
	{ 5, LEAF_1_ECX, 0, STATE_NONE },	/* sse3 */
	{ 6, LEAF_1_ECX, 9, STATE_NONE },	/* ssse3 */
	{ 7, LEAF_1_ECX, 19, STATE_NONE },	/* sse4.1 */
	{ 8, LEAF_1_ECX, 20, STATE_NONE },	/* sse4.2 */
	{ 9, LEAF_1_ECX, 28, STATE_AVX },	/* avx */
	{ 10, LEAF_7_EBX, 5, STATE_AVX },	/* avx2 */
	{ 11, LEAF_E1_ECX, 6, STATE_NONE },	/* sse4a */
	{ 12, LEAF_E1_ECX, 16, STATE_AVX },	/* fma4 */
	{ 13, LEAF_E1_ECX, 11, STATE_AVX },	/* xop */
	{ 14, LEAF_1_ECX, 12, STATE_AVX },	/* fma */
	{ 15, LEAF_7_EBX, 16, STATE_AVX512 },	/* avx512f */
	{ 16, LEAF_7_EBX, 3, STATE_NONE },	/* bmi */
	{ 17, LEAF_7_EBX, 8, STATE_NONE },	/* bmi2 */
	{ 18, LEAF_1_ECX, 25, STATE_NONE },	/* aes */
	{ 19, LEAF_1_ECX, 1, STATE_NONE },	/* pclmul */
	{ 20, LEAF_7_EBX, 31, STATE_AVX512 },	/* avx512vl */
	{ 21, LEAF_7_EBX, 30, STATE_AVX512 },	/* avx512bw */
	{ 22, LEAF_7_EBX, 17, STATE_AVX512 },	/* avx512dq */
	{ 23, LEAF_7_EBX, 28, STATE_AVX512 },	/* avx512cd */
	{ 26, LEAF_7_ECX, 1, STATE_AVX512 },	/* avx512vbmi */
	{ 27, LEAF_7_EBX, 21, STATE_AVX512 },	/* avx512ifma */
	{ 30, LEAF_7_ECX, 14, STATE_AVX512 },	/* avx512vpopcntdq */
	{ 31, LEAF_7_ECX, 6, STATE_AVX512 },	/* avx512vbmi2 */
	{ 32, LEAF_7_ECX, 8, STATE_NONE },	/* gfni */
	{ 33, LEAF_7_ECX, 10, STATE_AVX },	/* vpclmulqdq */
	{ 34, LEAF_7_ECX, 11, STATE_AVX512 },	/* avx512vnni */
	{ 35, LEAF_7_ECX, 12, STATE_AVX512 },	/* avx512bitalg */
	{ 36, LEAF_7_1_EAX, 5, STATE_AVX512 },	/* avx512bf16 */
	{ 37, LEAF_7_EDX, 8, STATE_AVX512 },	/* avx512vp2intersect */
	{ 40, LEAF_7_EBX, 19, STATE_NONE },	/* adx */
	{ 42, LEAF_7_ECX, 25, STATE_NONE },	/* cldemote */
	{ 43, LEAF_7_EBX, 23, STATE_NONE },	/* clflushopt */
	{ 44, LEAF_7_EBX, 24, STATE_NONE },	/* clwb */
	{ 45, LEAF_E8_EBX, 0, STATE_NONE },	/* clzero */
	{ 46, LEAF_1_ECX, 13, STATE_NONE },	/* cx16 */
	{ 49, LEAF_1_ECX, 29, STATE_AVX },	/* f16c */
	{ 54, LEAF_E1_ECX, 0, STATE_NONE },	/* sahf */
	{ 55, LEAF_E1_EDX, 29, STATE_NONE },	/* 64bit */
	{ 57, LEAF_E1_ECX, 5, STATE_NONE },	/* lzcnt */
	{ 58, LEAF_1_ECX, 22, STATE_NONE },	/* movbe */
	{ 59, LEAF_7_ECX, 28, STATE_NONE },	/* movdir64b */
	{ 60, LEAF_7_ECX, 27, STATE_NONE },	/* movdiri */
	{ 61, LEAF_E1_ECX, 29, STATE_NONE },	/* mwaitx */
	{ 64, LEAF_7_ECX, 4, STATE_NONE },	/* pku */
	{ 66, LEAF_E1_ECX, 8, STATE_NONE },	/* prfchw */
	{ 67, LEAF_14_EBX, 4, STATE_NONE },	/* ptwrite */
	{ 68, LEAF_7_ECX, 22, STATE_NONE },	/* rdpid */
	{ 69, LEAF_1_ECX, 30, STATE_NONE },	/* rdrnd */
	{ 70, LEAF_7_EBX, 18, STATE_NONE },	/* rdseed */
	{ 71, LEAF_7_EBX, 11, STATE_NONE },	/* rtm */
	{ 72, LEAF_7_EDX, 14, STATE_NONE },	/* serialize */
	{ 74, LEAF_7_EBX, 29, STATE_NONE },	/* sha */
	{ 76, LEAF_E1_ECX, 21, STATE_NONE },	/* tbm */
	{ 77, LEAF_7_EDX, 16, STATE_NONE },	/* tsxldtrk */
	{ 78, LEAF_7_ECX, 9, STATE_AVX },	/* vaes */
	{ 79, LEAF_7_ECX, 5, STATE_NONE },	/* waitpkg */
	{ 80, LEAF_E8_EBX, 9, STATE_NONE },	/* wbnoinvd */
	{ 81, LEAF_1_ECX, 27, STATE_NONE },	/* xsave */
	{ 82, LEAF_D_1_EAX, 1, STATE_XSAVE },	/* xsavec */
	{ 83, LEAF_D_1_EAX, 0, STATE_XSAVE },	/* xsaveopt */
	{ 84, LEAF_D_1_EAX, 3, STATE_XSAVE },	/* xsaves */
	{ 93, LEAF_7_1_EAX, 4, STATE_AVX },	/* avxvnni */
	{ 94, LEAF_7_EDX, 23, STATE_AVX512 },	/* avx512fp16 */
	{ 99, LEAF_7_1_EAX, 23, STATE_AVX },	/* avxifma */
	{ 100, LEAF_7_1_EDX, 4, STATE_AVX },	/* avxvnniint8 */
	{ 101, LEAF_7_1_EDX, 5, STATE_AVX },	/* avxneconvert */
	{ 102, LEAF_7_1_EAX, 7, STATE_NONE },	/* cmpccxadd */
	{ 107, LEAF_7_1_EDX, 10, STATE_AVX },	/* avxvnniint16 */
	{ 108, LEAF_7_1_EAX, 1, STATE_AVX },	/* sm3 */
	{ 109, LEAF_7_1_EAX, 0, STATE_AVX },	/* sha512 */
	{ 110, LEAF_7_1_EAX, 2, STATE_AVX },	/* sm4 */
	{ 114, LEAF_7_1_EDX, 19, STATE_AVX512 },	/* avx10.1 */
};

/* The features a processor needs for the baseline level of x86-64. */
static const unsigned char level_x86_64_needs[] = { 55, 0, 1, 3, 4 };

/* The features the second level needs: the baseline and what it adds. */
static const unsigned char level_x86_64_v2_needs[] = { LEVEL_X86_64, 46, 54, 2, 5, 6, 7, 8 };

/* The features the third level needs: the second and what it adds. */
static const unsigned char level_x86_64_v3_needs[] = { LEVEL_X86_64_V2, 9, 10, 16, 17, 49, 14, 57, 58 };

/* The features the fourth level needs: the third and what it adds. */
static const unsigned char level_x86_64_v4_needs[] = { LEVEL_X86_64_V3, 15, 20, 21, 22, 23 };

__attribute__((visibility("hidden"), constructor(101))) void __cpu_indicator_init(void);

static int cpuid_exists(void);
static void read_cpuid(uint32_t leaf, uint32_t subleaf, uint32_t registers[4]);
static uint32_t read_xcr0(void);
static unsigned int read_leaves(uint32_t leaves[LEAF_WORDS]);
static int has_features(const uint32_t words[4], const unsigned char *numbers, size_t count);
static void decide_features(const uint32_t leaves[LEAF_WORDS], uint32_t xcr0, uint32_t words[4]);

/*
 * Fills the record of the processor's vendor and features that the compiler's queries read.
 *
 * It runs as a constructor ahead of a program's own, and __builtin_cpu_init calls it again; every run stores the same
 * values.
 */
void
__cpu_indicator_init(void)
{
	uint32_t leaves[LEAF_WORDS];
	uint32_t words[4];
	uint32_t xcr0;
	unsigned int vendor;
	int present;

	/* A processor without CPUID has none of the features, and only its vendor is told. */
	present = cpuid_exists();
	if (present == 0) {
		__cpu_model.vendor = VENDOR_OTHER;
		return;
	}

	/* Reads the processor's answers. */
	vendor = read_leaves(leaves);

	/* Reads the register state the operating system saves; XGETBV faults unless the operating system has enabled XSAVE. */
	xcr0 = 0;
	if ((leaves[LEAF_1_ECX] & OSXSAVE_BIT) != 0)
		xcr0 = read_xcr0();

	/* Decides which features a program may use. */
	decide_features(leaves, xcr0, words);

	/* Publishes the vendor and the features where the compiler reads them. */
	__cpu_model.vendor = vendor;
	__cpu_model.features[0] = words[0];
	__cpu_features2[0] = words[1];
	__cpu_features2[1] = words[2];
	__cpu_features2[2] = words[3];
}

/* Tells whether the processor has the CPUID instruction. */
static int
cpuid_exists(void)
{
#if defined(__i386__)
	uint32_t changed;
	uint32_t original;

	/* Flips the ID bit of EFLAGS, reads the flags back and restores them. */
	__asm__ volatile("pushfl\n\tpopl %0\n\tmovl %0, %1\n\txorl $0x200000, %0\n\tpushl %0\n\tpopfl\n\t"
			 "pushfl\n\tpopl %0\n\tpushl %1\n\tpopfl" : "=&r"(changed), "=&r"(original) : : "cc");

	/* A processor without CPUID keeps the bit as it was. */
	if (((changed ^ original) & EFLAGS_ID_BIT) != 0)
		return 1;

	/* The bit did not move. */
	return 0;
#else
	/* Every x86_64 processor has CPUID. */
	return 1;
#endif
}

/* Runs CPUID for one leaf and subleaf and stores EAX, EBX, ECX and EDX in that order. */
static void
read_cpuid(
	uint32_t leaf,
	uint32_t subleaf,
	uint32_t registers[4])
{
	/* Asks the processor. */
	__asm__ volatile("cpuid" : "=a"(registers[0]), "=b"(registers[1]), "=c"(registers[2]), "=d"(registers[3]) : "a"(leaf), "c"(subleaf));
}

/* Reads the low half of XCR0, which says which register state the operating system saves. */
static uint32_t
read_xcr0(void)
{
	uint32_t low;
	uint32_t high;

	/* Reads the extended control register 0. */
	__asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));

	/* The state bits this file looks at are all in the low half. */
	return low;
}

/* Reads every CPUID word the features are decided from, and reports the vendor's number. */
static unsigned int
read_leaves(
	uint32_t leaves[LEAF_WORDS])
{
	uint32_t registers[4];
	uint32_t basic_max;
	uint32_t subleaf_max;
	uint32_t extended_max;
	unsigned int vendor;
	int word;

	/* A leaf the processor does not answer leaves its features absent. */
	for (word = 0; word < LEAF_WORDS; word++)
		leaves[word] = 0;

	/* Reads the highest basic leaf and the vendor's name. */
	read_cpuid(0, 0, registers);
	basic_max = registers[0];

	/* Recognizes the name, which EBX, EDX and ECX spell in that order: "GenuineIntel" or "AuthenticAMD". */
	vendor = VENDOR_OTHER;
	if (registers[1] == 0x756e6547U &&
	    registers[3] == 0x49656e69U &&
	    registers[2] == 0x6c65746eU) {
		vendor = VENDOR_INTEL;
	} else if (registers[1] == 0x68747541U &&
		   registers[3] == 0x69746e65U &&
		   registers[2] == 0x444d4163U) {
		vendor = VENDOR_AMD;
	}

	/* Reads the processor's basic feature words. */
	if (basic_max >= 1) {
		read_cpuid(1, 0, registers);
		leaves[LEAF_1_ECX] = registers[2];
		leaves[LEAF_1_EDX] = registers[3];
	}

	/* Reads the structured extended features, whose second subleaf exists only when the first one says so. */
	if (basic_max >= 7) {
		read_cpuid(7, 0, registers);
		subleaf_max = registers[0];
		leaves[LEAF_7_EBX] = registers[1];
		leaves[LEAF_7_ECX] = registers[2];
		leaves[LEAF_7_EDX] = registers[3];

		/* Reads the second subleaf. */
		if (subleaf_max >= 1) {
			read_cpuid(7, 1, registers);
			leaves[LEAF_7_1_EAX] = registers[0];
			leaves[LEAF_7_1_EDX] = registers[3];
		}
	}

	/* Reads the XSAVE instructions' features. */
	if (basic_max >= 0xd) {
		read_cpuid(0xd, 1, registers);
		leaves[LEAF_D_1_EAX] = registers[0];
	}

	/* Reads the processor trace features. */
	if (basic_max >= 0x14) {
		read_cpuid(0x14, 0, registers);
		leaves[LEAF_14_EBX] = registers[1];
	}

	/* Reads the highest extended leaf. */
	read_cpuid(0x80000000U, 0, registers);
	extended_max = registers[0];

	/* Reads the extended feature words. */
	if (extended_max >= 0x80000001U) {
		read_cpuid(0x80000001U, 0, registers);
		leaves[LEAF_E1_ECX] = registers[2];
		leaves[LEAF_E1_EDX] = registers[3];
	}

	/* Reads the extended capacity and feature word. */
	if (extended_max >= 0x80000008U) {
		read_cpuid(0x80000008U, 0, registers);
		leaves[LEAF_E8_EBX] = registers[1];
	}

	/* Reports whose processor this is. */
	return vendor;
}

/* Tells whether every one of a list of feature numbers is set in the feature words. */
static int
has_features(
	const uint32_t words[4],
	const unsigned char *numbers,
	size_t count)
{
	size_t index;

	/* Looks for a number whose bit is clear. */
	for (index = 0; index < count; index++) {
		if ((words[numbers[index] / 32] & ((uint32_t)1 << (numbers[index] % 32))) == 0)
			return 0;
	}

	/* Every number is set. */
	return 1;
}

/* Sets the feature words from the processor's answers and the register state the operating system saves. */
static void
decide_features(
	const uint32_t leaves[LEAF_WORDS],
	uint32_t xcr0,
	uint32_t words[4])
{
	const struct cpu_feature *feature;
	size_t index;
	int state;
	int met;

	/* No feature is reported until a row or a level grants it. */
	for (index = 0; index < 4; index++)
		words[index] = 0;

	/* Finds how much register state the operating system saves; XCR0 means something only when it has enabled XSAVE. */
	state = STATE_NONE;
	if ((leaves[LEAF_1_ECX] & OSXSAVE_BIT) != 0) {
		state = STATE_XSAVE;

		/* The XMM and YMM state together let the 256-bit features work. */
		if ((xcr0 & 0x6U) == 0x6U) {
			state = STATE_AVX;

			/* The mask, upper ZMM and high ZMM state together let the 512-bit features work. */
			if ((xcr0 & 0xe0U) == 0xe0U)
				state = STATE_AVX512;
		}
	}

	/* Grants every feature the processor has and the operating system supports. */
	for (index = 0; index < sizeof(cpu_features) / sizeof(cpu_features[0]); index++) {
		feature = &cpu_features[index];

		/* Passes over a feature the processor lacks. */
		if ((leaves[feature->word] & ((uint32_t)1 << feature->bit)) == 0)
			continue;

		/* Passes over a feature whose registers the operating system does not save. */
		if (state < feature->state)
			continue;

		words[feature->number / 32] |= (uint32_t)1 << (feature->number % 32);
	}

	/* Grants the baseline level, which the higher levels build on. */
	met = has_features(words, level_x86_64_needs, sizeof(level_x86_64_needs));
	if (met != 0)
		words[LEVEL_X86_64 / 32] |= (uint32_t)1 << (LEVEL_X86_64 % 32);

	/* Grants the second level. */
	met = has_features(words, level_x86_64_v2_needs, sizeof(level_x86_64_v2_needs));
	if (met != 0)
		words[LEVEL_X86_64_V2 / 32] |= (uint32_t)1 << (LEVEL_X86_64_V2 % 32);

	/* Grants the third level. */
	met = has_features(words, level_x86_64_v3_needs, sizeof(level_x86_64_v3_needs));
	if (met != 0)
		words[LEVEL_X86_64_V3 / 32] |= (uint32_t)1 << (LEVEL_X86_64_V3 % 32);

	/* Grants the fourth level. */
	met = has_features(words, level_x86_64_v4_needs, sizeof(level_x86_64_v4_needs));
	if (met != 0)
		words[LEVEL_X86_64_V4 / 32] |= (uint32_t)1 << (LEVEL_X86_64_V4 % 32);
}

#endif
