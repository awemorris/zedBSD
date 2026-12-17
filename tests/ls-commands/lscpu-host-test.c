/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of lscpu's CPUID decoding (userland/base/lscpu/x86-cpuid.c) and
 * its calculations (userland/base/lscpu/summary.c).
 *
 * The CPUID values are recorded by hand and every expected value is worked
 * out from the Intel SDM tables the specification names, not taken from the
 * output of the code under test.
 */

#include "userland/base/lscpu/lscpu.h"
#include "userland/base/lscpu/x86-cpuid.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"

/* The groups the Intel example is expected to fill. */
#define INTEL_KNOWN (LSCPU_KNOWN_VENDOR | LSCPU_KNOWN_MODEL_NAME | LSCPU_KNOWN_SIGNATURE | LSCPU_KNOWN_OP_MODES | LSCPU_KNOWN_ADDRESS_SIZES | LSCPU_KNOWN_FLAGS | LSCPU_KNOWN_VIRTUALIZATION | LSCPU_KNOWN_CACHES)

/* The groups the AMD example is expected to fill. */
#define AMD_KNOWN (LSCPU_KNOWN_VENDOR | LSCPU_KNOWN_SIGNATURE | LSCPU_KNOWN_OP_MODES | LSCPU_KNOWN_FLAGS | LSCPU_KNOWN_VIRTUALIZATION | LSCPU_KNOWN_CACHES)

/* The flags of the Intel example, worked out from its registers. */
#define INTEL_FLAGS "fpu tsc sse sse2 pni vmx ssse3 sse4_1 sse4_2 syscall nx pdpe1gb rdtscp lm lahf_lm abm 3dnowprefetch bmi1 avx2 bmi2"

/* The number of random dumps decoded by the fuzz test. */
#define FUZZ_COUNT 100000U

static struct lscpu_cpuid_leaf *dump_find(struct lscpu_cpuid_dump *dump, uint32_t leaf, uint32_t subleaf);
static void dump_add(struct lscpu_cpuid_dump *dump, uint32_t leaf, uint32_t subleaf, uint32_t eax, uint32_t ebx, uint32_t ecx, uint32_t edx);
static void brand_pack(struct lscpu_cpuid_dump *dump, const char *text);
static void build_intel(struct lscpu_cpuid_dump *dump);
static void build_amd(struct lscpu_cpuid_dump *dump);
static void decode_fresh(const struct lscpu_cpuid_dump *dump, struct lscpu_identity *identity);
static void signature_of(const char *vendor, uint32_t eax, struct lscpu_identity *identity);
static void check_cache(const struct lscpu_identity *identity, size_t index, unsigned int level, unsigned int type, unsigned int sharing, unsigned int ways, unsigned int sets, uint64_t size);
static uint32_t random_next(void);
static struct lscpu_cpu make_cpu(unsigned int package, unsigned int core, unsigned int thread, unsigned int core_class);
static void test_intel(void);
static void test_hypervisor(void);
static void test_amd(void);
static void test_signatures(void);
static void test_untrusted(void);
static void test_fuzz(void);
static void test_lookup(void);
static void test_capture(void);
static void test_topology(void);
static void test_cache_name_and_instances(void);
static void test_range_text(void);

/* The state of the random number generator of the fuzz test. */
static uint32_t random_state = 0x12345678U;

/*
 * Finds a leaf of a dump so that a test can change one of its registers.
 */
static struct lscpu_cpuid_leaf *
dump_find(
	struct lscpu_cpuid_dump *dump,
	uint32_t leaf,
	uint32_t subleaf)
{
	size_t index;

	/* Looks for the leaf. */
	for (index = 0U; index < dump->count; index++) {
		if (dump->leaves[index].leaf == leaf && dump->leaves[index].subleaf == subleaf)
			return &dump->leaves[index];
	}

	/* The test asked for a leaf it did not add. */
	CHECK(0);
	return &dump->leaves[0];
}

/*
 * Adds one recorded leaf to a dump.
 */
static void
dump_add(
	struct lscpu_cpuid_dump *dump,
	uint32_t leaf,
	uint32_t subleaf,
	uint32_t eax,
	uint32_t ebx,
	uint32_t ecx,
	uint32_t edx)
{
	struct lscpu_cpuid_leaf *entry;

	/* Takes the next free place. */
	entry = &dump->leaves[dump->count];
	dump->count++;

	/* Fills it. */
	entry->leaf = leaf;
	entry->subleaf = subleaf;
	entry->eax = eax;
	entry->ebx = ebx;
	entry->ecx = ecx;
	entry->edx = edx;
}

/*
 * Adds the three brand string leaves for a text of up to 48 characters,
 * padded with NULs: byte n of the string is byte n % 4 (least significant
 * first) of register (n / 4) % 4 of leaf 80000002H + n / 16.
 */
static void
brand_pack(
	struct lscpu_cpuid_dump *dump,
	const char *text)
{
	unsigned char bytes[48];
	uint32_t registers[12];
	size_t length;
	size_t index;

	/* Pads the text with NULs. */
	memset(bytes, 0, sizeof(bytes));
	length = strlen(text);
	memcpy(bytes, text, length);

	/* Packs four bytes into each register, the first byte lowest. */
	for (index = 0U; index < 12U; index++) {
		registers[index] = (uint32_t)bytes[index * 4U];
		registers[index] |= (uint32_t)bytes[index * 4U + 1U] << 8;
		registers[index] |= (uint32_t)bytes[index * 4U + 2U] << 16;
		registers[index] |= (uint32_t)bytes[index * 4U + 3U] << 24;
	}

	/* Adds the three leaves. */
	dump_add(dump, 0x80000002U, 0U, registers[0], registers[1], registers[2], registers[3]);
	dump_add(dump, 0x80000003U, 0U, registers[4], registers[5], registers[6], registers[7]);
	dump_add(dump, 0x80000004U, 0U, registers[8], registers[9], registers[10], registers[11]);
}

/*
 * Records the CPUID values of an Intel Core i5-1245U-like processor.
 */
static void
build_intel(
	struct lscpu_cpuid_dump *dump)
{
	/* Starts with an empty dump. */
	memset(dump, 0, sizeof(*dump));

	/* Leaf 0: "GenuineIntel" in EBX, EDX, ECX. */
	dump_add(dump, 0x0U, 0U, 0x20U, 0x756e6547U, 0x6c65746eU, 0x49656e69U);

	/* Leaf 1: signature, features. */
	dump_add(dump, 0x1U, 0U, 0x000906a4U, 0x00100800U, 0x00180221U, 0x06000011U);

	/* Leaf 4: four caches and the end. */
	dump_add(dump, 0x4U, 0U, 0x00004121U, 0x02c0003fU, 0x3fU, 0U);
	dump_add(dump, 0x4U, 1U, 0x00004122U, 0x01c0003fU, 0x3fU, 0U);
	dump_add(dump, 0x4U, 2U, 0x00004143U, 0x0240003fU, 0x7ffU, 0U);
	dump_add(dump, 0x4U, 3U, 0x0003c163U, 0x02c0003fU, 0x3fffU, 0U);
	dump_add(dump, 0x4U, 4U, 0U, 0U, 0U, 0U);

	/* Leaf 7: structured features. */
	dump_add(dump, 0x7U, 0U, 0U, 0x128U, 0U, 0U);

	/* The extended leaves. */
	dump_add(dump, 0x80000000U, 0U, 0x80000008U, 0U, 0U, 0U);
	dump_add(dump, 0x80000001U, 0U, 0U, 0U, 0x121U, 0x2c100800U);
	brand_pack(dump, "  12th Gen Intel(R) Core(TM) i5-1245U  ");
	dump_add(dump, 0x80000008U, 0U, 0x00003027U, 0U, 0U, 0U);
}

/*
 * Records the CPUID values of an AMD processor of family 19H.
 */
static void
build_amd(
	struct lscpu_cpuid_dump *dump)
{
	/* Starts with an empty dump. */
	memset(dump, 0, sizeof(*dump));

	/* Leaf 0: "AuthenticAMD" in EBX, EDX, ECX. */
	dump_add(dump, 0x0U, 0U, 0x10U, 0x68747541U, 0x444d4163U, 0x69746e65U);

	/* Leaf 1: signature only. */
	dump_add(dump, 0x1U, 0U, 0x00a50f00U, 0U, 0U, 0U);

	/* The extended leaves, with AMD's cache leaf. */
	dump_add(dump, 0x80000000U, 0U, 0x8000001dU, 0U, 0U, 0U);
	dump_add(dump, 0x80000001U, 0U, 0U, 0U, 0x00400004U, 0x20000000U);
	dump_add(dump, 0x8000001dU, 0U, 0x00004121U, 0x01c0003fU, 0x3fU, 0U);
	dump_add(dump, 0x8000001dU, 1U, 0U, 0U, 0U, 0U);
}

/*
 * Decodes a dump into a zeroed identity and checks that the decoding says
 * it worked.
 */
static void
decode_fresh(
	const struct lscpu_cpuid_dump *dump,
	struct lscpu_identity *identity)
{
	int error;

	/* Starts with nothing known, as a caller does. */
	memset(identity, 0, sizeof(*identity));

	/* Decodes. */
	error = lscpu_cpuid_decode(dump, identity);
	CHECK_UNSIGNED(error, 0);
}

/*
 * Decodes a dump that holds only a vendor and a version register.
 */
static void
signature_of(
	const char *vendor,
	uint32_t eax,
	struct lscpu_identity *identity)
{
	struct lscpu_cpuid_dump dump;
	unsigned char bytes[12];
	uint32_t registers[3];
	size_t index;

	/* Spells the vendor in the three registers, the first character lowest. */
	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, vendor, strlen(vendor));
	for (index = 0U; index < 3U; index++) {
		registers[index] = (uint32_t)bytes[index * 4U];
		registers[index] |= (uint32_t)bytes[index * 4U + 1U] << 8;
		registers[index] |= (uint32_t)bytes[index * 4U + 2U] << 16;
		registers[index] |= (uint32_t)bytes[index * 4U + 3U] << 24;
	}

	/* EBX holds the first four characters, EDX the next four, ECX the last four. */
	memset(&dump, 0, sizeof(dump));
	dump_add(&dump, 0x0U, 0U, 1U, registers[0], registers[2], registers[1]);
	dump_add(&dump, 0x1U, 0U, eax, 0U, 0U, 0U);
	decode_fresh(&dump, identity);
}

/*
 * Checks one cache of an identity against the values worked out by hand.
 */
static void
check_cache(
	const struct lscpu_identity *identity,
	size_t index,
	unsigned int level,
	unsigned int type,
	unsigned int sharing,
	unsigned int ways,
	unsigned int sets,
	uint64_t size)
{
	/* Compares each field. */
	CHECK_UNSIGNED(identity->caches[index].level, level);
	CHECK_UNSIGNED(identity->caches[index].type, type);
	CHECK_UNSIGNED(identity->caches[index].sharing, sharing);
	CHECK_UNSIGNED(identity->caches[index].ways, ways);
	CHECK_UNSIGNED(identity->caches[index].sets, sets);
	CHECK_UNSIGNED(identity->caches[index].size, size);
	CHECK_UNSIGNED(identity->caches[index].line_size, 64);
	CHECK_UNSIGNED(identity->caches[index].partitions, 1);
}

/*
 * Gives the next number of a fixed pseudo-random sequence (xorshift32).
 */
static uint32_t
random_next(
	void)
{
	/* Mixes the state. */
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;

	/* The new state is the number. */
	return random_state;
}

/*
 * The Intel example, decoded and compared with the values worked out from
 * the SDM tables.
 */
static void
test_intel(
	void)
{
	struct lscpu_cpuid_dump dump;
	struct lscpu_identity identity;

	/* Decodes. */
	build_intel(&dump);
	decode_fresh(&dump, &identity);

	/* The groups known are every one except the hypervisor. */
	CHECK_UNSIGNED(identity.known, INTEL_KNOWN);

	/* The vendor is EBX, EDX, ECX of leaf 0. */
	CHECK_STRING(identity.vendor, "GenuineIntel");

	/* Leaf 1 EAX 0x000906A4: stepping 4, model 0xA, family 6, extended model 9: model (9 << 4) + 0xA = 154. */
	CHECK_UNSIGNED(identity.stepping, 4);
	CHECK_UNSIGNED(identity.family, 6);
	CHECK_UNSIGNED(identity.model, 154);

	/* The brand string has its padding spaces removed. */
	CHECK_STRING(identity.model_name, "12th Gen Intel(R) Core(TM) i5-1245U");

	/* Long mode is bit 29 of 80000001H:EDX; 0x27 and 0x30 are 39 and 48. */
	CHECK_UNSIGNED(identity.op_modes, LSCPU_OP_MODE_32 | LSCPU_OP_MODE_64);
	CHECK_UNSIGNED(identity.physical_bits, 39);
	CHECK_UNSIGNED(identity.virtual_bits, 48);

	/* VMX is bit 5 of 01H:ECX; no hypervisor leaf is there. */
	CHECK_STRING(identity.virtualization, "VT-x");
	CHECK_STRING(identity.hypervisor, "");

	/* The names of the bits set, register by register, bit by bit. */
	CHECK_STRING(identity.flags, INTEL_FLAGS);

	/* The caches: size is ways x partitions x line x sets. */
	CHECK_UNSIGNED(identity.cache_count, 4);
	check_cache(&identity, 0U, 1U, LSCPU_CACHE_DATA, 2U, 12U, 64U, 49152U);
	check_cache(&identity, 1U, 1U, LSCPU_CACHE_INSTRUCTION, 2U, 8U, 64U, 32768U);
	check_cache(&identity, 2U, 2U, LSCPU_CACHE_UNIFIED, 2U, 10U, 2048U, 1310720U);
	check_cache(&identity, 3U, 3U, LSCPU_CACHE_UNIFIED, 16U, 12U, 16384U, 12582912U);

	/* A second decoding of the same identity gives the same flags, not a longer list. */
	CHECK_UNSIGNED(lscpu_cpuid_decode(&dump, &identity), 0);
	CHECK_STRING(identity.flags, INTEL_FLAGS);
	CHECK_UNSIGNED(identity.cache_count, 4);
}

/*
 * The hypervisor leaf and the hypervisor bit.
 */
static void
test_hypervisor(
	void)
{
	struct lscpu_cpuid_dump dump;
	struct lscpu_identity identity;
	struct lscpu_cpuid_leaf *leaf;

	/* Adds bit 31 of 01H:ECX and the KVM signature. */
	build_intel(&dump);
	leaf = dump_find(&dump, 0x1U, 0U);
	leaf->ecx = 0x80180221U;
	dump_add(&dump, 0x40000000U, 0U, 0x40000001U, 0x4b4d564bU, 0x564b4d56U, 0x0000004dU);
	decode_fresh(&dump, &identity);

	/* The hypervisor bit comes after sse4_2, the last of the bits below it. */
	CHECK_STRING(identity.flags, "fpu tsc sse sse2 pni vmx ssse3 sse4_1 sse4_2 hypervisor syscall nx pdpe1gb rdtscp lm lahf_lm abm 3dnowprefetch bmi1 avx2 bmi2");

	/* The signature "KVMKVMKVM" and three NULs is KVM. */
	CHECK_STRING(identity.hypervisor, "KVM");
	CHECK_UNSIGNED(identity.known, INTEL_KNOWN | LSCPU_KNOWN_HYPERVISOR);

	/* An unknown signature shows its printable bytes: "ABCD", "EF G", and no more. */
	leaf = dump_find(&dump, 0x40000000U, 0U);
	leaf->ebx = 0x44434241U;
	leaf->ecx = 0x47204645U;
	leaf->edx = 0U;
	decode_fresh(&dump, &identity);
	CHECK_STRING(identity.hypervisor, "ABCDEFG");
	CHECK_UNSIGNED(identity.known & LSCPU_KNOWN_HYPERVISOR, LSCPU_KNOWN_HYPERVISOR);

	/* An empty signature names nothing. */
	leaf->ebx = 0U;
	leaf->ecx = 0U;
	leaf->edx = 0U;
	decode_fresh(&dump, &identity);
	CHECK_STRING(identity.hypervisor, "");
	CHECK_UNSIGNED(identity.known & LSCPU_KNOWN_HYPERVISOR, 0);

	/* The other signatures of the table. */
	leaf->ebx = 0x7263694dU;
	leaf->ecx = 0x666f736fU;
	leaf->edx = 0x76482074U;
	decode_fresh(&dump, &identity);
	CHECK_STRING(identity.hypervisor, "Microsoft");
}

/*
 * The AMD example: its own cache leaf, its reading of the signature and
 * its virtualization bit.
 */
static void
test_amd(
	void)
{
	struct lscpu_cpuid_dump dump;
	struct lscpu_identity identity;

	/* Decodes. */
	build_amd(&dump);
	decode_fresh(&dump, &identity);

	/* The vendor and signature: family 0xF + 0xA = 25, model (5 << 4) + 0 = 80. */
	CHECK_STRING(identity.vendor, "AuthenticAMD");
	CHECK_UNSIGNED(identity.family, 25);
	CHECK_UNSIGNED(identity.model, 80);
	CHECK_UNSIGNED(identity.stepping, 0);

	/* SVM is bit 2 and TOPOEXT bit 22 of 80000001H:ECX, long mode bit 29 of EDX. */
	CHECK_STRING(identity.virtualization, "AMD-V");
	CHECK_STRING(identity.flags, "lm svm topoext");

	/* Without the brand leaves and the address leaf these stay unknown. */
	CHECK_UNSIGNED(identity.known, AMD_KNOWN);
	CHECK_STRING(identity.model_name, "");

	/* One cache from 8000001DH, 8 ways x 1 x 64 x 64 sets. */
	CHECK_UNSIGNED(identity.cache_count, 1);
	check_cache(&identity, 0U, 1U, LSCPU_CACHE_DATA, 2U, 8U, 64U, 32768U);

	/* Hygon's processors read the same leaf. */
	build_amd(&dump);
	dump_find(&dump, 0x0U, 0U)->ebx = 0x6f677948U;
	dump_find(&dump, 0x0U, 0U)->edx = 0x6e65476eU;
	dump_find(&dump, 0x0U, 0U)->ecx = 0x656e6975U;
	decode_fresh(&dump, &identity);
	CHECK_STRING(identity.vendor, "HygonGenuine");
	CHECK_UNSIGNED(identity.cache_count, 1);
}

/*
 * The rules for the family and model of each vendor.
 */
static void
test_signatures(
	void)
{
	struct lscpu_identity identity;

	/* Intel, family 0FH, no extended fields. */
	signature_of("GenuineIntel", 0x00000f43U, &identity);
	CHECK_UNSIGNED(identity.family, 15);
	CHECK_UNSIGNED(identity.model, 4);
	CHECK_UNSIGNED(identity.stepping, 3);

	/* Intel, family 0FH, extended model 1: model 0x14. */
	signature_of("GenuineIntel", 0x00010f43U, &identity);
	CHECK_UNSIGNED(identity.family, 15);
	CHECK_UNSIGNED(identity.model, 20);

	/* AMD uses the extended model only for family 0FH. */
	signature_of("AuthenticAMD", 0x00010661U, &identity);
	CHECK_UNSIGNED(identity.family, 6);
	CHECK_UNSIGNED(identity.model, 6);

	/* Intel prepends it for family 06H as well: 0x16. */
	signature_of("GenuineIntel", 0x00010661U, &identity);
	CHECK_UNSIGNED(identity.family, 6);
	CHECK_UNSIGNED(identity.model, 22);

	/* Neither does for family 5. */
	signature_of("GenuineIntel", 0x00000521U, &identity);
	CHECK_UNSIGNED(identity.family, 5);
	CHECK_UNSIGNED(identity.model, 2);
}

/*
 * Dumps that are wrong or hostile.
 */
static void
test_untrusted(
	void)
{
	struct lscpu_cpuid_dump dump;
	struct lscpu_identity identity;
	struct lscpu_identity before;
	size_t index;
	char text[49];

	/* Refuses a count larger than a dump holds. */
	build_intel(&dump);
	dump.count = LSCPU_CPUID_DUMP_MAX + 1U;
	memset(&identity, 0, sizeof(identity));
	CHECK_UNSIGNED(lscpu_cpuid_decode(&dump, &identity), EINVAL);

	/* Refuses missing arguments. */
	CHECK_UNSIGNED(lscpu_cpuid_decode(NULL, &identity), EINVAL);
	CHECK_UNSIGNED(lscpu_cpuid_decode(&dump, NULL), EINVAL);

	/* A dump without leaf 0 is ENOENT and leaves the identity as it was. */
	memset(&dump, 0, sizeof(dump));
	dump_add(&dump, 0x1U, 0U, 0x000906a4U, 0U, 0U, 0U);
	memset(&identity, 0xa5, sizeof(identity));
	memcpy(&before, &identity, sizeof(identity));
	CHECK_UNSIGNED(lscpu_cpuid_decode(&dump, &identity), ENOENT);
	CHECK(memcmp(&identity, &before, sizeof(identity)) == 0);

	/* A reserved cache type ends the list at once, so no caches are known. */
	build_intel(&dump);
	dump_find(&dump, 0x4U, 0U)->eax = 7U;
	decode_fresh(&dump, &identity);
	CHECK_UNSIGNED(identity.known & LSCPU_KNOWN_CACHES, 0);
	CHECK_UNSIGNED(identity.cache_count, 0);

	/* A cache whose size does not fit 64 bits is the largest number; 2^32 sets are cut to the field. */
	build_intel(&dump);
	dump_find(&dump, 0x4U, 0U)->eax = 0x00000021U;
	dump_find(&dump, 0x4U, 0U)->ebx = 0xffffffffU;
	dump_find(&dump, 0x4U, 0U)->ecx = 0xffffffffU;
	decode_fresh(&dump, &identity);
	CHECK_UNSIGNED(identity.caches[0].size, UINT64_MAX);
	CHECK_UNSIGNED(identity.caches[0].sets, 0xffffffffU);
	CHECK_UNSIGNED(identity.caches[0].ways, 1024);

	/* A dump full of data caches stops at the most an identity holds. */
	build_intel(&dump);
	dump.count = 1U;
	for (index = 0U; index < 16U; index++)
		dump_add(&dump, 0x4U, (uint32_t)index, 0x00004121U, 0x02c0003fU, 0x3fU, 0U);
	decode_fresh(&dump, &identity);
	CHECK_UNSIGNED(identity.cache_count, LSCPU_CACHE_MAX);

	/* A brand string of spaces is no name. */
	build_intel(&dump);
	memset(text, ' ', 48U);
	text[48] = '\0';
	dump.count -= 4U;
	brand_pack(&dump, text);
	decode_fresh(&dump, &identity);
	CHECK_UNSIGNED(identity.known & LSCPU_KNOWN_MODEL_NAME, 0);

	/* A brand string of 48 characters without a NUL is all kept. */
	build_intel(&dump);
	dump.count -= 4U;
	memset(text, 'A', 48U);
	text[48] = '\0';
	brand_pack(&dump, text);
	decode_fresh(&dump, &identity);
	CHECK_UNSIGNED(strlen(identity.model_name), 48);
	CHECK_UNSIGNED(identity.known & LSCPU_KNOWN_MODEL_NAME, LSCPU_KNOWN_MODEL_NAME);

	/* A control character in the name is not passed to the terminal. */
	build_intel(&dump);
	dump.count -= 4U;
	brand_pack(&dump, "A\x1b[31mB");
	decode_fresh(&dump, &identity);
	CHECK_STRING(identity.model_name, "A?[31mB");
}

/*
 * A hundred thousand random dumps, decoded under the sanitizers.
 */
static void
test_fuzz(
	void)
{
	static const uint32_t leaves[] = {
		0x0U, 0x1U, 0x4U, 0x7U, 0x40000000U, 0x80000000U, 0x80000001U,
		0x80000002U, 0x80000003U, 0x80000004U, 0x80000008U, 0x8000001dU, 0x5U
	};
	static const uint32_t vendors[3][3] = {
		{ 0x756e6547U, 0x6c65746eU, 0x49656e69U },
		{ 0x68747541U, 0x444d4163U, 0x69746e65U },
		{ 0x6f677948U, 0x656e6975U, 0x6e65476eU }
	};
	struct lscpu_cpuid_dump dump;
	struct lscpu_identity identity;
	unsigned int round;
	unsigned int index;
	unsigned int count;
	unsigned int pick;
	unsigned int failures;
	int error;

	/* Decodes random dumps; leaf 0 is always there, with a real vendor most of the time. */
	failures = 0U;
	for (round = 0U; round < FUZZ_COUNT; round++) {
		memset(&dump, 0, sizeof(dump));
		pick = random_next() % 4U;
		if (pick < 3U)
			dump_add(&dump, 0x0U, 0U, random_next(), vendors[pick][0], vendors[pick][2], vendors[pick][1]);
		else
			dump_add(&dump, 0x0U, 0U, random_next(), random_next(), random_next(), random_next());

		/* Adds random leaves; the sub-leaves of the cache leaves run on so that long lists happen. */
		count = random_next() % 40U;
		for (index = 0U; index < count; index++) {
			dump_add(&dump, leaves[random_next() % (sizeof(leaves) / sizeof(leaves[0]))], random_next() % 18U, random_next(), random_next(), random_next(), random_next());
		}

		/* The decoding always works, and every text it writes is terminated. */
		memset(&identity, 0, sizeof(identity));
		error = lscpu_cpuid_decode(&dump, &identity);
		if (error != 0)
			failures++;
		if (memchr(identity.vendor, 0, sizeof(identity.vendor)) == NULL)
			failures++;
		if (memchr(identity.model_name, 0, sizeof(identity.model_name)) == NULL)
			failures++;
		if (memchr(identity.flags, 0, sizeof(identity.flags)) == NULL)
			failures++;
		if (memchr(identity.hypervisor, 0, sizeof(identity.hypervisor)) == NULL)
			failures++;
		if (memchr(identity.virtualization, 0, sizeof(identity.virtualization)) == NULL)
			failures++;
		if (identity.cache_count > LSCPU_CACHE_MAX)
			failures++;
	}

	/* Counts the whole run as one check. */
	CHECK_UNSIGNED(failures, 0);
}

/*
 * The lookup of a leaf.
 */
static void
test_lookup(
	void)
{
	struct lscpu_cpuid_dump dump;
	struct lscpu_cpuid_leaf leaf;

	/* A sub-leaf that is there. */
	build_intel(&dump);
	CHECK_UNSIGNED(lscpu_cpuid_lookup(&dump, 0x4U, 2U, &leaf), 0);
	CHECK_UNSIGNED(leaf.ecx, 0x7ff);
	CHECK_UNSIGNED(leaf.leaf, 4);
	CHECK_UNSIGNED(leaf.subleaf, 2);

	/* One that is not. */
	CHECK_UNSIGNED(lscpu_cpuid_lookup(&dump, 0x4U, 9U, &leaf), ENOENT);

	/* Missing arguments. */
	CHECK_UNSIGNED(lscpu_cpuid_lookup(NULL, 0x4U, 2U, &leaf), EINVAL);
	CHECK_UNSIGNED(lscpu_cpuid_lookup(&dump, 0x4U, 2U, NULL), EINVAL);
}

/*
 * The capture on the host, where the host is an x86_64.
 */
static void
test_capture(
	void)
{
	struct lscpu_cpuid_dump dump;
	struct lscpu_identity identity;
	struct lscpu_cpuid_leaf leaf;
	size_t first;
	size_t second;
	int error;

	/* A NULL dump is refused. */
	CHECK_UNSIGNED(lscpu_cpuid_capture(NULL), EINVAL);

	/* Captures. */
	memset(&dump, 0xff, sizeof(dump));
	error = lscpu_cpuid_capture(&dump);
#if defined(__x86_64__)
	CHECK_UNSIGNED(error, 0);

	/* Leaf 0, leaf 1 and leaf 80000000H at least; no more than a dump holds. */
	CHECK(dump.count >= 3U);
	CHECK(dump.count <= LSCPU_CPUID_DUMP_MAX);
	CHECK_UNSIGNED(lscpu_cpuid_lookup(&dump, 0x0U, 0U, &leaf), 0);
	CHECK_UNSIGNED(lscpu_cpuid_lookup(&dump, 0x1U, 0U, &leaf), 0);
	CHECK_UNSIGNED(lscpu_cpuid_lookup(&dump, 0x80000000U, 0U, &leaf), 0);

	/* No (leaf, sub-leaf) pair is recorded twice. */
	for (first = 0U; first < dump.count; first++) {
		for (second = first + 1U; second < dump.count; second++) {
			CHECK(dump.leaves[first].leaf != dump.leaves[second].leaf || dump.leaves[first].subleaf != dump.leaves[second].subleaf);
		}
	}

	/* The vendor is twelve characters. */
	memset(&identity, 0, sizeof(identity));
	CHECK_UNSIGNED(lscpu_cpuid_decode(&dump, &identity), 0);
	CHECK_UNSIGNED(identity.known & LSCPU_KNOWN_VENDOR, LSCPU_KNOWN_VENDOR);
	CHECK_UNSIGNED(strlen(identity.vendor), 12);
#else
	/* Another processor has no CPUID. */
	CHECK_UNSIGNED(error, ENOTSUP);
	CHECK_UNSIGNED(dump.count, 0);
	(void)identity;
	(void)leaf;
	(void)first;
	(void)second;
#endif
}

/*
 * Builds a CPU record for the topology tests.
 */
static struct lscpu_cpu
make_cpu(
	unsigned int package,
	unsigned int core,
	unsigned int thread,
	unsigned int core_class)
{
	struct lscpu_cpu cpu;

	/* Fills the place and class; the rates are for the tests that need them. */
	memset(&cpu, 0, sizeof(cpu));
	cpu.package = package;
	cpu.core = core;
	cpu.thread = thread;
	cpu.core_class = core_class;
	cpu.online = 1;

	/* The record. */
	return cpu;
}

/*
 * The topology counts, each worked out by hand.
 */
static void
test_topology(
	void)
{
	struct lscpu_cpu cpus[4];
	struct lscpu_topology topology;

	/* One package, two cores of two threads. */
	cpus[0] = make_cpu(0U, 0U, 0U, LSCPU_CORE_UNKNOWN);
	cpus[1] = make_cpu(0U, 0U, 1U, LSCPU_CORE_UNKNOWN);
	cpus[2] = make_cpu(0U, 1U, 0U, LSCPU_CORE_UNKNOWN);
	cpus[3] = make_cpu(0U, 1U, 1U, LSCPU_CORE_UNKNOWN);
	CHECK_UNSIGNED(lscpu_topology_summarize(cpus, 4U, &topology), 0);
	CHECK_UNSIGNED(topology.cpus, 4);
	CHECK_UNSIGNED(topology.online, 4);
	CHECK_UNSIGNED(topology.sockets, 1);
	CHECK_UNSIGNED(topology.cores_per_socket, 2);
	CHECK_UNSIGNED(topology.threads_per_core, 2);
	CHECK_UNSIGNED(topology.performance_cores, 0);
	CHECK_UNSIGNED(topology.efficiency_cores, 0);

	/* A hybrid: three cores, one performance with two threads, two efficiency. */
	cpus[0] = make_cpu(0U, 0U, 0U, LSCPU_CORE_PERFORMANCE);
	cpus[1] = make_cpu(0U, 0U, 1U, LSCPU_CORE_PERFORMANCE);
	cpus[2] = make_cpu(0U, 1U, 0U, LSCPU_CORE_EFFICIENCY);
	cpus[3] = make_cpu(0U, 2U, 0U, LSCPU_CORE_EFFICIENCY);
	CHECK_UNSIGNED(lscpu_topology_summarize(cpus, 4U, &topology), 0);
	CHECK_UNSIGNED(topology.sockets, 1);
	CHECK_UNSIGNED(topology.cores_per_socket, 3);
	CHECK_UNSIGNED(topology.threads_per_core, 2);
	CHECK_UNSIGNED(topology.performance_cores, 1);
	CHECK_UNSIGNED(topology.efficiency_cores, 2);

	/* Two packages of two single-thread cores: four pairs over two sockets. */
	cpus[0] = make_cpu(0U, 0U, 0U, LSCPU_CORE_UNKNOWN);
	cpus[1] = make_cpu(0U, 1U, 0U, LSCPU_CORE_UNKNOWN);
	cpus[2] = make_cpu(1U, 0U, 0U, LSCPU_CORE_UNKNOWN);
	cpus[3] = make_cpu(1U, 1U, 0U, LSCPU_CORE_UNKNOWN);
	CHECK_UNSIGNED(lscpu_topology_summarize(cpus, 4U, &topology), 0);
	CHECK_UNSIGNED(topology.sockets, 2);
	CHECK_UNSIGNED(topology.cores_per_socket, 2);
	CHECK_UNSIGNED(topology.threads_per_core, 1);

	/* One CPU placed and one not: the topology is unknown. */
	cpus[0] = make_cpu(0U, 0U, 0U, LSCPU_CORE_UNKNOWN);
	cpus[1] = make_cpu(LSCPU_UNKNOWN, LSCPU_UNKNOWN, LSCPU_UNKNOWN, LSCPU_CORE_UNKNOWN);
	CHECK_UNSIGNED(lscpu_topology_summarize(cpus, 2U, &topology), 0);
	CHECK_UNSIGNED(topology.cpus, 2);
	CHECK_UNSIGNED(topology.sockets, 0);
	CHECK_UNSIGNED(topology.cores_per_socket, 0);
	CHECK_UNSIGNED(topology.threads_per_core, 0);

	/* The rates: the largest highest, the smallest known lowest. */
	cpus[0] = make_cpu(0U, 0U, 0U, LSCPU_CORE_UNKNOWN);
	cpus[1] = make_cpu(0U, 1U, 0U, LSCPU_CORE_UNKNOWN);
	cpus[0].highest_mhz = 4400U;
	cpus[1].highest_mhz = 3300U;
	cpus[0].lowest_mhz = 400U;
	cpus[1].lowest_mhz = 0U;
	cpus[1].online = 0;
	CHECK_UNSIGNED(lscpu_topology_summarize(cpus, 2U, &topology), 0);
	CHECK_UNSIGNED(topology.max_mhz, 4400);
	CHECK_UNSIGNED(topology.min_mhz, 400);
	CHECK_UNSIGNED(topology.cpus, 2);
	CHECK_UNSIGNED(topology.online, 1);

	/* No records: all zero. */
	memset(&topology, 0xff, sizeof(topology));
	CHECK_UNSIGNED(lscpu_topology_summarize(NULL, 0U, &topology), 0);
	CHECK_UNSIGNED(topology.cpus, 0);
	CHECK_UNSIGNED(topology.sockets, 0);
	CHECK_UNSIGNED(topology.max_mhz, 0);

	/* Wrong arguments. */
	CHECK_UNSIGNED(lscpu_topology_summarize(cpus, 2U, NULL), EINVAL);
	CHECK_UNSIGNED(lscpu_topology_summarize(NULL, 1U, &topology), EINVAL);
}

/*
 * The names of caches and the number of their instances.
 */
static void
test_cache_name_and_instances(
	void)
{
	struct lscpu_cache cache;
	char text[LSCPU_CACHE_NAME_MAX];
	char small[3];

	/* A data cache, an instruction cache and two unified caches. */
	memset(&cache, 0, sizeof(cache));
	cache.level = 1U;
	cache.type = LSCPU_CACHE_DATA;
	CHECK_UNSIGNED(lscpu_cache_name(&cache, text, sizeof(text)), 0);
	CHECK_STRING(text, "L1d");
	cache.type = LSCPU_CACHE_INSTRUCTION;
	CHECK_UNSIGNED(lscpu_cache_name(&cache, text, sizeof(text)), 0);
	CHECK_STRING(text, "L1i");
	cache.level = 2U;
	cache.type = LSCPU_CACHE_UNIFIED;
	CHECK_UNSIGNED(lscpu_cache_name(&cache, text, sizeof(text)), 0);
	CHECK_STRING(text, "L2");
	cache.level = 3U;
	CHECK_UNSIGNED(lscpu_cache_name(&cache, text, sizeof(text)), 0);
	CHECK_STRING(text, "L3");

	/* Level 0 and missing arguments are refused. */
	cache.level = 0U;
	CHECK_UNSIGNED(lscpu_cache_name(&cache, text, sizeof(text)), EINVAL);
	CHECK_UNSIGNED(lscpu_cache_name(NULL, text, sizeof(text)), EINVAL);
	CHECK_UNSIGNED(lscpu_cache_name(&cache, NULL, sizeof(text)), EINVAL);
	CHECK_UNSIGNED(lscpu_cache_name(&cache, text, 0U), EINVAL);

	/* "L1d" does not fit three bytes. */
	cache.level = 1U;
	cache.type = LSCPU_CACHE_DATA;
	memset(small, 'x', sizeof(small));
	CHECK_UNSIGNED(lscpu_cache_name(&cache, small, sizeof(small)), ENOBUFS);
	CHECK_STRING(small, "");

	/* Instances: 8 online CPUs sharing by 2, 16, 3 and 0, and no online CPU. */
	cache.sharing = 2U;
	CHECK_UNSIGNED(lscpu_cache_instances(&cache, 8U), 4);
	cache.sharing = 16U;
	CHECK_UNSIGNED(lscpu_cache_instances(&cache, 8U), 1);
	cache.sharing = 3U;
	CHECK_UNSIGNED(lscpu_cache_instances(&cache, 8U), 3);
	cache.sharing = 0U;
	CHECK_UNSIGNED(lscpu_cache_instances(&cache, 8U), 0);
	cache.sharing = 2U;
	CHECK_UNSIGNED(lscpu_cache_instances(&cache, 0U), 0);
}

/*
 * The CPU lists.
 */
static void
test_range_text(
	void)
{
	uint64_t mask[2];
	char text[32];
	char small[3];

	/* Eight CPUs in a row. */
	mask[0] = 0xffU;
	CHECK_UNSIGNED(lscpu_range_text(mask, 8U, text, sizeof(text)), 0);
	CHECK_STRING(text, "0-7");

	/* Bits 0, 2, 3, 4, 5 and 7. */
	mask[0] = 0xbdU;
	CHECK_UNSIGNED(lscpu_range_text(mask, 8U, text, sizeof(text)), 0);
	CHECK_STRING(text, "0,2-5,7");

	/* Two CPUs are a range. */
	mask[0] = 0x30U;
	CHECK_UNSIGNED(lscpu_range_text(mask, 8U, text, sizeof(text)), 0);
	CHECK_STRING(text, "4-5");

	/* Nothing set. */
	mask[0] = 0U;
	CHECK_UNSIGNED(lscpu_range_text(mask, 8U, text, sizeof(text)), 0);
	CHECK_STRING(text, "");

	/* A run across two words: bit 63 and bit 64. */
	mask[0] = (uint64_t)1U << 63;
	mask[1] = 1U;
	CHECK_UNSIGNED(lscpu_range_text(mask, 128U, text, sizeof(text)), 0);
	CHECK_STRING(text, "63-64");

	/* A list that does not fit is refused and empty. */
	mask[0] = 0xffU;
	memset(small, 'x', sizeof(small));
	CHECK_UNSIGNED(lscpu_range_text(mask, 8U, small, sizeof(small)), ENOBUFS);
	CHECK_STRING(small, "");

	/* Bits beyond the count are not read. */
	CHECK_UNSIGNED(lscpu_range_text(mask, 4U, text, sizeof(text)), 0);
	CHECK_STRING(text, "0-3");

	/* Wrong arguments. */
	CHECK_UNSIGNED(lscpu_range_text(NULL, 8U, text, sizeof(text)), EINVAL);
	CHECK_UNSIGNED(lscpu_range_text(mask, 8U, NULL, sizeof(text)), EINVAL);
	CHECK_UNSIGNED(lscpu_range_text(mask, 8U, text, 0U), EINVAL);
}

/*
 * Runs every case.
 */
int
main(
	int argc,
	char **argv)
{
	(void)argc;
	(void)argv;

	/* The CPUID decoding. */
	test_intel();
	test_hypervisor();
	test_amd();
	test_signatures();
	test_untrusted();
	test_fuzz();
	test_lookup();
	test_capture();

	/* The calculations. */
	test_topology();
	test_cache_name_and_instances();
	test_range_text();

	/* Reports the result. */
	return check_finish("lscpu");
}
