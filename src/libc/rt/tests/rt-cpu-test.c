/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the compiler runtime's x86 CPU detection.
 *
 * The file under test is included, so that its decision function can be driven with made-up CPUID answers.  The arguments of
 * a run are the names of the features the host's kernel lists for its processor, in the compiler's spelling, and each name
 * the builtin knows is compared with what __builtin_cpu_supports reports for it.
 *
 * The last line is "rt-cpu-test: PASS" when every check holds.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../rt-cpu-x86.c"

/* The bit of leaf 1 ECX that says the OS has enabled XSAVE. */
#define TEST_OSXSAVE_BIT ((uint32_t)1 << 27)

/* One made-up state of the OS, and the four words the decision must give for a processor that has everything. */
struct decision_case {
	int osxsave;
	uint32_t xcr0;
	uint32_t words[4];
};

/* One feature name and what the compiler's builtin reports for it. */
struct host_feature {
	const char *name;
	int reported;
};

/*
 * What a constructor with no priority saw of SSE2 before main ran.
 *
 * It is written once by read_early and read once by main; 0 means the runtime had not filled its record by then.
 */
static int early_sse2;

static void read_early(void) __attribute__((constructor));
static int check_decisions(void);
static int check_empty_leaves(void);
static int check_host(const struct host_feature *features, size_t count, char **listed, int listed_count);
static int is_listed(const char *name, char **listed, int listed_count);
static int is_skipped(const char *name);
static int check_repeated_init(void);

/*
 * Runs every check of the CPU detection and reports the outcome.
 */
int
main(
	int argc,
	char **argv)
{
	const struct host_feature features[] = {
		{ "cmov", __builtin_cpu_supports("cmov") != 0 },
		{ "mmx", __builtin_cpu_supports("mmx") != 0 },
		{ "popcnt", __builtin_cpu_supports("popcnt") != 0 },
		{ "sse", __builtin_cpu_supports("sse") != 0 },
		{ "sse2", __builtin_cpu_supports("sse2") != 0 },
		{ "sse3", __builtin_cpu_supports("sse3") != 0 },
		{ "ssse3", __builtin_cpu_supports("ssse3") != 0 },
		{ "sse4.1", __builtin_cpu_supports("sse4.1") != 0 },
		{ "sse4.2", __builtin_cpu_supports("sse4.2") != 0 },
		{ "avx", __builtin_cpu_supports("avx") != 0 },
		{ "avx2", __builtin_cpu_supports("avx2") != 0 },
		{ "sse4a", __builtin_cpu_supports("sse4a") != 0 },
		{ "fma4", __builtin_cpu_supports("fma4") != 0 },
		{ "xop", __builtin_cpu_supports("xop") != 0 },
		{ "fma", __builtin_cpu_supports("fma") != 0 },
		{ "avx512f", __builtin_cpu_supports("avx512f") != 0 },
		{ "bmi", __builtin_cpu_supports("bmi") != 0 },
		{ "bmi2", __builtin_cpu_supports("bmi2") != 0 },
		{ "aes", __builtin_cpu_supports("aes") != 0 },
		{ "pclmul", __builtin_cpu_supports("pclmul") != 0 },
		{ "avx512vl", __builtin_cpu_supports("avx512vl") != 0 },
		{ "avx512bw", __builtin_cpu_supports("avx512bw") != 0 },
		{ "avx512dq", __builtin_cpu_supports("avx512dq") != 0 },
		{ "avx512cd", __builtin_cpu_supports("avx512cd") != 0 },
		{ "avx512vbmi", __builtin_cpu_supports("avx512vbmi") != 0 },
		{ "avx512ifma", __builtin_cpu_supports("avx512ifma") != 0 },
		{ "avx512vpopcntdq", __builtin_cpu_supports("avx512vpopcntdq") != 0 },
		{ "avx512vbmi2", __builtin_cpu_supports("avx512vbmi2") != 0 },
		{ "gfni", __builtin_cpu_supports("gfni") != 0 },
		{ "vpclmulqdq", __builtin_cpu_supports("vpclmulqdq") != 0 },
		{ "avx512vnni", __builtin_cpu_supports("avx512vnni") != 0 },
		{ "avx512bitalg", __builtin_cpu_supports("avx512bitalg") != 0 },
		{ "avx512bf16", __builtin_cpu_supports("avx512bf16") != 0 },
		{ "avx512vp2intersect", __builtin_cpu_supports("avx512vp2intersect") != 0 },
		{ "adx", __builtin_cpu_supports("adx") != 0 },
		{ "cldemote", __builtin_cpu_supports("cldemote") != 0 },
		{ "clflushopt", __builtin_cpu_supports("clflushopt") != 0 },
		{ "clwb", __builtin_cpu_supports("clwb") != 0 },
		{ "clzero", __builtin_cpu_supports("clzero") != 0 },
		{ "cx16", __builtin_cpu_supports("cx16") != 0 },
		{ "f16c", __builtin_cpu_supports("f16c") != 0 },
		{ "sahf", __builtin_cpu_supports("sahf") != 0 },
		{ "64bit", __builtin_cpu_supports("64bit") != 0 },
		{ "lzcnt", __builtin_cpu_supports("lzcnt") != 0 },
		{ "movbe", __builtin_cpu_supports("movbe") != 0 },
		{ "movdir64b", __builtin_cpu_supports("movdir64b") != 0 },
		{ "movdiri", __builtin_cpu_supports("movdiri") != 0 },
		{ "mwaitx", __builtin_cpu_supports("mwaitx") != 0 },
		{ "pku", __builtin_cpu_supports("pku") != 0 },
		{ "prfchw", __builtin_cpu_supports("prfchw") != 0 },
		{ "ptwrite", __builtin_cpu_supports("ptwrite") != 0 },
		{ "rdpid", __builtin_cpu_supports("rdpid") != 0 },
		{ "rdrnd", __builtin_cpu_supports("rdrnd") != 0 },
		{ "rdseed", __builtin_cpu_supports("rdseed") != 0 },
		{ "rtm", __builtin_cpu_supports("rtm") != 0 },
		{ "serialize", __builtin_cpu_supports("serialize") != 0 },
		{ "sha", __builtin_cpu_supports("sha") != 0 },
		{ "tbm", __builtin_cpu_supports("tbm") != 0 },
		{ "tsxldtrk", __builtin_cpu_supports("tsxldtrk") != 0 },
		{ "vaes", __builtin_cpu_supports("vaes") != 0 },
		{ "waitpkg", __builtin_cpu_supports("waitpkg") != 0 },
		{ "wbnoinvd", __builtin_cpu_supports("wbnoinvd") != 0 },
		{ "xsave", __builtin_cpu_supports("xsave") != 0 },
		{ "xsavec", __builtin_cpu_supports("xsavec") != 0 },
		{ "xsaveopt", __builtin_cpu_supports("xsaveopt") != 0 },
		{ "xsaves", __builtin_cpu_supports("xsaves") != 0 },
		{ "avxvnni", __builtin_cpu_supports("avxvnni") != 0 },
		{ "avx512fp16", __builtin_cpu_supports("avx512fp16") != 0 },
		{ "avxifma", __builtin_cpu_supports("avxifma") != 0 },
		{ "avxvnniint8", __builtin_cpu_supports("avxvnniint8") != 0 },
		{ "avxneconvert", __builtin_cpu_supports("avxneconvert") != 0 },
		{ "cmpccxadd", __builtin_cpu_supports("cmpccxadd") != 0 },
		{ "avxvnniint16", __builtin_cpu_supports("avxvnniint16") != 0 },
		{ "sm3", __builtin_cpu_supports("sm3") != 0 },
		{ "sha512", __builtin_cpu_supports("sha512") != 0 },
		{ "sm4", __builtin_cpu_supports("sm4") != 0 },
		{ "avx10.1", __builtin_cpu_supports("avx10.1") != 0 },
	};
	int failures;

	/* Drives the decision with made-up answers. */
	failures = check_decisions();
	failures += check_empty_leaves();

	/* Compares the real processor with the kernel's list of its features. */
	failures += check_host(features, sizeof(features) / sizeof(features[0]), argv + 1, argc - 1);

	/* A constructor with no priority must already have seen the features. */
	if (early_sse2 != 1) {
		printf("early constructor: sse2 is %d\n", early_sse2);
		failures++;
	}

	/* Filling the record again must not change it. */
	failures += check_repeated_init();

	/* Reports a failed run. */
	if (failures != 0) {
		printf("rt-cpu-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("rt-cpu-test: PASS\n");
	return 0;
}

/* Reads SSE2 in a constructor that has no priority, before main. */
static void
read_early(void)
{
	/* Keeps what the builtin reports this early. */
	if (__builtin_cpu_supports("sse2") != 0)
		early_sse2 = 1;
}

/* Counts the made-up OS states for which the decision gives the wrong words. */
static int
check_decisions(void)
{
	static const struct decision_case cases[] = {
		{ 0, 0xe7U, { 0x000f09ffU, 0x3ec07d01U, 0x8001b5fdU, 0x00000041U } },
		{ 1, 0x3U, { 0x000f09ffU, 0x3ec07d01U, 0x801fb5fdU, 0x00000041U } },
		{ 1, 0x7U, { 0x000f7fffU, 0x3ec27d03U, 0xa01ff5fdU, 0x0000787bU } },
		{ 1, 0xe7U, { 0xccffffffU, 0x3ec27d3fU, 0xe01ff5fdU, 0x0004787fU } },
	};
	uint32_t leaves[LEAF_WORDS];
	uint32_t words[4];
	size_t row;
	int word;
	int failures;

	/* Decides each state for a processor that answers every bit. */
	failures = 0;
	for (row = 0; row < sizeof(cases) / sizeof(cases[0]); row++) {
		/* Starts from a processor that answers every bit. */
		for (word = 0; word < LEAF_WORDS; word++)
			leaves[word] = 0xffffffffU;

		/* Takes the OS's enabling of XSAVE away for the row that says so. */
		if (cases[row].osxsave == 0)
			leaves[LEAF_1_ECX] &= ~TEST_OSXSAVE_BIT;

		decide_features(leaves, cases[row].xcr0, words);

		/* Reports every word that differs. */
		for (word = 0; word < 4; word++) {
			if (words[word] != cases[row].words[word]) {
				printf("decision osxsave %d xcr0 0x%x word %d: 0x%08x, expected 0x%08x\n",
				       cases[row].osxsave,
				       (unsigned int)cases[row].xcr0,
				       word,
				       (unsigned int)words[word],
				       (unsigned int)cases[row].words[word]);
				failures++;
			}
		}
	}

	/* Reports how many words were wrong. */
	return failures;
}

/* Counts the words that are not 0 for a processor that answers no bit. */
static int
check_empty_leaves(void)
{
	uint32_t leaves[LEAF_WORDS];
	uint32_t words[4];
	int word;
	int failures;

	/* Decides for a processor with nothing, under an OS that would save everything. */
	for (word = 0; word < LEAF_WORDS; word++)
		leaves[word] = 0;
	decide_features(leaves, 0xe7U, words);

	/* Reports every word that claims a feature. */
	failures = 0;
	for (word = 0; word < 4; word++) {
		if (words[word] != 0) {
			printf("empty leaves word %d: 0x%08x\n", word, (unsigned int)words[word]);
			failures++;
		}
	}

	/* Reports how many words were wrong. */
	return failures;
}

/* Counts the names for which the builtin and the kernel's list disagree, in either direction. */
static int
check_host(
	const struct host_feature *features,
	size_t count,
	char **listed,
	int listed_count)
{
	size_t index;
	int skipped;
	int expected;
	int failures;

	/* Compares every name the kernel can spell. */
	failures = 0;
	for (index = 0; index < count; index++) {
		skipped = is_skipped(features[index].name);
		if (skipped != 0)
			continue;

		/* Reports a feature the two tell apart. */
		expected = is_listed(features[index].name, listed, listed_count);
		if (features[index].reported != expected) {
			printf("host %s: reported %d, listed %d\n", features[index].name, features[index].reported, expected);
			failures++;
		}
	}

	/* Reports how many names differed. */
	return failures;
}

/* Tells whether the kernel listed a name. */
static int
is_listed(
	const char *name,
	char **listed,
	int listed_count)
{
	int index;
	int order;

	/* Looks for the name among the arguments. */
	for (index = 0; index < listed_count; index++) {
		order = strcmp(name, listed[index]);
		if (order == 0)
			return 1;
	}

	/* The kernel did not list the name. */
	return 0;
}

/* Tells whether the kernel cannot be asked about a name, because it does not list it or spells it another way. */
static int
is_skipped(
	const char *name)
{
	static const char *const skipped[] = {
		"ptwrite",
		"avx10.1",
		"avxvnniint8",
		"avxvnniint16",
		"avxneconvert",
	};
	size_t index;
	int order;

	/* Looks for the name among the ones left out. */
	for (index = 0; index < sizeof(skipped) / sizeof(skipped[0]); index++) {
		order = strcmp(name, skipped[index]);
		if (order == 0)
			return 1;
	}

	/* The name is compared. */
	return 0;
}

/* Tells whether filling the record twice more changes it. */
static int
check_repeated_init(void)
{
	struct cpu_model model;
	unsigned int features2[3];
	int model_order;
	int features2_order;

	/* Keeps the record as the constructor left it. */
	memcpy(&model, &__cpu_model, sizeof(model));
	memcpy(features2, __cpu_features2, sizeof(features2));

	/* Asks for the record twice, as a program may. */
	__builtin_cpu_init();
	__builtin_cpu_init();

	/* Reports a record that changed. */
	model_order = memcmp(&model, &__cpu_model, sizeof(model));
	features2_order = memcmp(features2, __cpu_features2, sizeof(features2));
	if (model_order != 0 || features2_order != 0) {
		printf("repeated init changed the record\n");
		return 1;
	}

	/* The record is the same. */
	return 0;
}
