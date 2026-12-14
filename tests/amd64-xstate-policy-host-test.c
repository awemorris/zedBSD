/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/xstate-policy.c: the extended-state layout
 * every amd64 CPU runs with is decided from CPUID values alone, so each
 * case here is a set of CPUID values (a "fixture") and an expectation worked
 * out by hand from the XSAVE rules, never read back from the code under
 * test.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-xstate-policy-host-test.c -o build/amd64-xstate-policy-host-test && \
 *     ./build/amd64-xstate-policy-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/hal/x86_64/xstate-policy.c"

/* The CPUID.1:ECX bits the fixtures build their leaf 1 value from. */
#define FIXTURE_ECX_XSAVE_AVX \
	(AMD64_CPUID1_ECX_XSAVE | AMD64_CPUID1_ECX_AVX)

/* How many pseudo-random CPUID value sets the invariant test runs. */
#define RANDOM_CASES 200000

static void expect(int condition, const char *what);
static void expect_layout(const char *label, const struct amd64_xstate_layout *layout, enum amd64_xstate_mode mode, uint64_t xcr0, uint32_t size, uint32_t alloc_size, uint32_t dropped, const uint32_t *places);
static void expect_range(const char *label, const uint8_t *area, uint32_t from, uint32_t to, uint8_t value);
static void expect_compatible(const struct amd64_xstate_layout *boot, const struct amd64_xstate_cpuid *cpuid, int expected, const char *what);
static void expect_header_valid(const struct amd64_xstate_layout *layout, const uint8_t *area, int expected, const char *what);
static void expect_mode_name(enum amd64_xstate_mode mode, const char *expected, const char *what);
static void fixture_f1(struct amd64_xstate_cpuid *cpuid);
static void fixture_f2(struct amd64_xstate_cpuid *cpuid);
static void choose_ok(const char *label, const struct amd64_xstate_cpuid *cpuid, int allow_avx512, struct amd64_xstate_layout *layout);
static void test_choose_basic(void);
static void test_choose_avx512_refusals(void);
static void test_choose_bounds(void);
static void test_choose_no_avx_no_xsave(void);
static void test_choose_null_and_fxsave(void);
static void test_compatible(void);
static void test_init_image(void);
static void test_header_valid(void);
static void test_materialize(void);
static void test_mode_name(void);
static void test_random(void);
static uint64_t random_next(void);
static void random_perturb(struct amd64_xstate_cpuid *cpuid);
static void random_cpuid(struct amd64_xstate_cpuid *cpuid);
static void check_invariants(const struct amd64_xstate_cpuid *cpuid, int allow_avx512, const struct amd64_xstate_layout *layout);

/* How many checks failed. */
static int failures;

/* The state of the pseudo-random generator, an xorshift64 started from 1. */
static uint64_t random_state = 1U;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_choose_basic();
	test_choose_avx512_refusals();
	test_choose_bounds();
	test_choose_no_avx_no_xsave();
	test_choose_null_and_fxsave();
	test_compatible();
	test_init_image();
	test_header_valid();
	test_materialize();
	test_mode_name();
	test_random();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL: %d checks failed\n", failures);
		return 1;
	}

	/* Reports that every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Records one failed check without stopping the run.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Names the failed check so a run shows every failure. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Compares a whole layout with the expected one.
 *
 * places holds offset and size for components 2, 5, 6 and 7 in that order;
 * every other component must be zero.
 */
static void
expect_layout(
	const char *label,
	const struct amd64_xstate_layout *layout,
	enum amd64_xstate_mode mode,
	uint64_t xcr0,
	uint32_t size,
	uint32_t alloc_size,
	uint32_t dropped,
	const uint32_t *places)
{
	static const uint32_t indexes[4] = { 2U, 5U, 6U, 7U };
	uint32_t expected_offset[8];
	uint32_t expected_size[8];
	uint32_t index;
	char what[160];

	/* Builds the expected place of every component, zero by default. */
	for (index = 0;
	     index < 8U;
	     index++) {
		expected_offset[index] = 0U;
		expected_size[index] = 0U;
	}

	/* Fills in the places given for components 2, 5, 6 and 7. */
	for (index = 0;
	     index < 4U;
	     index++) {
		expected_offset[indexes[index]] = places[index * 2U];
		expected_size[indexes[index]] = places[index * 2U + 1U];
	}

	/* Compares the scalar fields. */
	snprintf(what, sizeof(what), "%s: mode", label);
	expect(layout->mode == mode, what);
	snprintf(what, sizeof(what), "%s: xcr0 %llx", label,
	    (unsigned long long)layout->xcr0);
	expect(layout->xcr0 == xcr0, what);
	snprintf(what, sizeof(what), "%s: size %u", label, layout->size);
	expect(layout->size == size, what);
	snprintf(what, sizeof(what), "%s: alloc_size %u", label,
	    layout->alloc_size);
	expect(layout->alloc_size == alloc_size, what);
	snprintf(what, sizeof(what), "%s: dropped %x", label, layout->dropped);
	expect(layout->dropped == dropped, what);

	/* Compares the place of every component. */
	for (index = 0;
	     index < 8U;
	     index++) {
		snprintf(what, sizeof(what), "%s: component %u offset %u",
		    label, index, layout->component_offset[index]);
		expect(layout->component_offset[index] == expected_offset[index],
		    what);
		snprintf(what, sizeof(what), "%s: component %u size %u",
		    label, index, layout->component_size[index]);
		expect(layout->component_size[index] == expected_size[index],
		    what);
	}
}

/*
 * Checks that every byte of a range holds one value.
 */
static void
expect_range(
	const char *label,
	const uint8_t *area,
	uint32_t from,
	uint32_t to,
	uint8_t value)
{
	uint32_t offset;
	uint32_t wrong;
	char what[160];

	/* Counts the bytes that differ. */
	wrong = 0;
	for (offset = from;
	     offset < to;
	     offset++) {
		if (area[offset] != value)
			wrong++;
	}

	/* Fails when any byte of the range differs. */
	snprintf(what, sizeof(what), "%s: bytes %u..%u are %02x", label,
	    from, to, value);
	expect(wrong == 0U, what);
}

/*
 * Checks the answer of the application CPU check for one pair.
 */
static void
expect_compatible(
	const struct amd64_xstate_layout *boot,
	const struct amd64_xstate_cpuid *cpuid,
	int expected,
	const char *what)
{
	int answer;

	/* Asks whether the CPU can run the boot CPU's layout. */
	answer = amd64_xstate_compatible(boot, cpuid);
	expect(answer == expected, what);
}

/*
 * Checks the answer of the header check for one area.
 */
static void
expect_header_valid(
	const struct amd64_xstate_layout *layout,
	const uint8_t *area,
	int expected,
	const char *what)
{
	int answer;

	/* Asks whether XRSTOR would accept the area's header. */
	answer = amd64_xstate_header_valid(layout, area);
	expect(answer == expected, what);
}

/*
 * Checks the log name of one mode.
 */
static void
expect_mode_name(
	enum amd64_xstate_mode mode,
	const char *expected,
	const char *what)
{
	const char *name;
	int difference;

	/* Asks for the name the boot log prints. */
	name = amd64_xstate_mode_name(mode);
	difference = strcmp(name, expected);
	expect(difference == 0, what);
}

/*
 * A Lunar Lake style CPU: XSAVE, AVX and XSAVEOPT, no AVX-512.  XCR0 bit 9
 * (the protection-key component) is supported but the policy never enables it.
 */
static void
fixture_f1(
	struct amd64_xstate_cpuid *cpuid)
{
	/* Starts from all zero so no field is left over. */
	memset(cpuid, 0, sizeof(*cpuid));

	/* Describes the CPU. */
	cpuid->max_basic_leaf = 0x23U;
	cpuid->leaf1_ecx = FIXTURE_ECX_XSAVE_AVX;
	cpuid->leaf7_ebx = 0U;
	cpuid->leafd0_eax = 0x207U;
	cpuid->leafd0_edx = 0U;
	cpuid->leafd1_eax = AMD64_CPUIDD1_EAX_XSAVEOPT;
	cpuid->component_size[2] = 256U;
	cpuid->component_offset[2] = 576U;
}

/*
 * The same CPU with AVX-512: opmask 64 bytes at 1088, ZMM_Hi256 512 bytes at
 * 1152, Hi16_ZMM 1024 bytes at 1664, so the area ends at 2688.
 */
static void
fixture_f2(
	struct amd64_xstate_cpuid *cpuid)
{
	/* Starts from the AVX-only CPU. */
	fixture_f1(cpuid);

	/* Adds the AVX-512 feature and its three components. */
	cpuid->leaf7_ebx = AMD64_CPUID7_EBX_AVX512F;
	cpuid->leafd0_eax = 0x2e7U;
	cpuid->component_size[5] = 64U;
	cpuid->component_offset[5] = 1088U;
	cpuid->component_size[6] = 512U;
	cpuid->component_offset[6] = 1152U;
	cpuid->component_size[7] = 1024U;
	cpuid->component_offset[7] = 1664U;
}

/*
 * Runs choose and requires that it succeeds.
 */
static void
choose_ok(
	const char *label,
	const struct amd64_xstate_cpuid *cpuid,
	int allow_avx512,
	struct amd64_xstate_layout *layout)
{
	int status;
	char what[160];

	/* Asks for the decision. */
	status = amd64_xstate_choose(cpuid, allow_avx512, layout);
	snprintf(what, sizeof(what), "%s: choose returns 0", label);
	expect(status == 0, what);
}

/*
 * Fixtures F1 to F5, F9: the ordinary CPUs and the refusals of AVX-512 that
 * are not about the layout.
 */
static void
test_choose_basic(void)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout layout;
	uint32_t avx_only[8] = { 576, 256, 0, 0, 0, 0, 0, 0 };
	uint32_t all[8] = { 576, 256, 1088, 64, 1152, 512, 1664, 1024 };
	uint32_t shifted[8] = { 576, 256, 1088, 64, 1152, 512, 1672, 1024 };

	/* F1: AVX without AVX-512 is 576 + 256 = 832 bytes, the size X9 reports. */
	fixture_f1(&cpuid);
	choose_ok("F1", &cpuid, 1, &layout);
	expect_layout("F1", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x7U, 832U,
	    832U, AMD64_XSTATE_DROP_AVX512_ABSENT, avx_only);

	/* F2: AVX-512 adds the three components, ending at 1664 + 1024. */
	fixture_f2(&cpuid);
	choose_ok("F2", &cpuid, 1, &layout);
	expect_layout("F2", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0xe7U, 2688U,
	    2688U, 0U, all);

	/* F3: the caller can switch AVX-512 off. */
	choose_ok("F3", &cpuid, 0, &layout);
	expect_layout("F3", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x7U, 832U,
	    832U, AMD64_XSTATE_DROP_AVX512_DISABLED, avx_only);

	/* F4: AVX512F missing from leaf 7 leaves AVX-512 absent. */
	fixture_f2(&cpuid);
	cpuid.leaf7_ebx = 0U;
	choose_ok("F4", &cpuid, 1, &layout);
	expect_layout("F4", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x7U, 832U,
	    832U, AMD64_XSTATE_DROP_AVX512_ABSENT, avx_only);

	/* F5: XCR0 bit 7 unsupported leaves AVX-512 absent. */
	fixture_f2(&cpuid);
	cpuid.leafd0_eax = 0x267U;
	choose_ok("F5", &cpuid, 1, &layout);
	expect_layout("F5", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x7U, 832U,
	    832U, AMD64_XSTATE_DROP_AVX512_ABSENT, avx_only);

	/* F5b: bits 5 and 6 are checked the same way. */
	fixture_f2(&cpuid);
	cpuid.leafd0_eax = 0x2c7U;
	choose_ok("F5b", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x7U, "F5b: XCR0 bit 6 missing drops AVX-512");
	fixture_f2(&cpuid);
	cpuid.leafd0_eax = 0x2a7U;
	choose_ok("F5c", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x7U, "F5c: XCR0 bit 5 missing drops AVX-512");

	/* F9: 1672 is not 64-byte aligned, so the end is 2696 and 2752 allocated. */
	fixture_f2(&cpuid);
	cpuid.component_offset[7] = 1672U;
	choose_ok("F9", &cpuid, 1, &layout);
	expect_layout("F9", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0xe7U, 2696U,
	    2752U, 0U, shifted);

	/* F14: without XSAVEOPT the mode is plain XSAVE and nothing else moves. */
	fixture_f1(&cpuid);
	cpuid.leafd1_eax = 0U;
	choose_ok("F14", &cpuid, 1, &layout);
	expect_layout("F14", &layout, AMD64_XSTATE_MODE_XSAVE, 0x7U, 832U, 832U,
	    AMD64_XSTATE_DROP_AVX512_ABSENT, avx_only);

	/* F14b: other leaf 0DH subleaf 1 bits do not make it XSAVEOPT. */
	fixture_f1(&cpuid);
	cpuid.leafd1_eax = 0xfffffffeU;
	choose_ok("F14b", &cpuid, 1, &layout);
	expect(layout.mode == AMD64_XSTATE_MODE_XSAVE,
	    "F14b: only bit 0 selects XSAVEOPT");
}

/*
 * Fixtures F6 to F8: AVX-512 components the policy refuses, each setting
 * exactly the LAYOUT bit.
 */
static void
test_choose_avx512_refusals(void)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout layout;
	uint32_t avx_only[8] = { 576, 256, 0, 0, 0, 0, 0, 0 };

	/* F6: Hi16_ZMM must be 1024 bytes. */
	fixture_f2(&cpuid);
	cpuid.component_size[7] = 512U;
	choose_ok("F6", &cpuid, 1, &layout);
	expect_layout("F6", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x7U, 832U,
	    832U, AMD64_XSTATE_DROP_AVX512_LAYOUT, avx_only);

	/* F6b: opmask must be 64 bytes and ZMM_Hi256 512 bytes. */
	fixture_f2(&cpuid);
	cpuid.component_size[5] = 32U;
	choose_ok("F6b", &cpuid, 1, &layout);
	expect_layout("F6b", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x7U, 832U,
	    832U, AMD64_XSTATE_DROP_AVX512_LAYOUT, avx_only);
	fixture_f2(&cpuid);
	cpuid.component_size[6] = 1024U;
	choose_ok("F6c", &cpuid, 1, &layout);
	expect_layout("F6c", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x7U, 832U,
	    832U, AMD64_XSTATE_DROP_AVX512_LAYOUT, avx_only);

	/* F7: ZMM_Hi256 at 700 overlaps the AVX component at 576 to 832. */
	fixture_f2(&cpuid);
	cpuid.component_offset[6] = 700U;
	choose_ok("F7", &cpuid, 1, &layout);
	expect_layout("F7", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x7U, 832U,
	    832U, AMD64_XSTATE_DROP_AVX512_LAYOUT, avx_only);

	/* F7b: the AVX-512 components must not overlap each other. */
	fixture_f2(&cpuid);
	cpuid.component_offset[5] = 1200U;
	choose_ok("F7b", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x7U && layout.dropped == AMD64_XSTATE_DROP_AVX512_LAYOUT,
	    "F7b: opmask inside ZMM_Hi256 is refused");
	fixture_f2(&cpuid);
	cpuid.component_offset[7] = 1600U;
	choose_ok("F7c", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x7U && layout.dropped == AMD64_XSTATE_DROP_AVX512_LAYOUT,
	    "F7c: Hi16_ZMM over the end of ZMM_Hi256 is refused");

	/* F8: Hi16_ZMM at 3200 would end at 4224, past the 4096-byte limit. */
	fixture_f2(&cpuid);
	cpuid.component_offset[7] = 3200U;
	choose_ok("F8", &cpuid, 1, &layout);
	expect_layout("F8", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x7U, 832U,
	    832U, AMD64_XSTATE_DROP_AVX512_LAYOUT, avx_only);

	/* A refused layout does not matter when the caller disallows AVX-512. */
	fixture_f2(&cpuid);
	cpuid.component_size[7] = 512U;
	choose_ok("F6d", &cpuid, 0, &layout);
	expect(layout.dropped == AMD64_XSTATE_DROP_AVX512_DISABLED,
	    "F6d: DISABLED, not LAYOUT, when AVX-512 is not allowed");
}

/*
 * Fixtures F10, F11 and F11a to F11d: the edges of the offset and end checks.
 */
static void
test_choose_bounds(void)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout layout;
	uint32_t none[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	uint32_t full4096[8] = { 576, 256, 1088, 64, 1152, 512, 3072, 1024 };
	uint32_t touching[8] = { 576, 256, 832, 64, 1152, 512, 1664, 1024 };

	/* F10: an offset inside the legacy region or header is refused. */
	fixture_f1(&cpuid);
	cpuid.component_offset[2] = 500U;
	choose_ok("F10", &cpuid, 1, &layout);
	expect_layout("F10", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x3U, 576U,
	    576U, AMD64_XSTATE_DROP_AVX_LAYOUT, none);

	/* F11: offset plus size wraps in 32 bits but must still be refused. */
	fixture_f1(&cpuid);
	cpuid.component_offset[2] = 0xffffff00U;
	choose_ok("F11", &cpuid, 1, &layout);
	expect_layout("F11", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x3U, 576U,
	    576U, AMD64_XSTATE_DROP_AVX_LAYOUT, none);

	/* F11c: 575 is one byte short of the end of the header. */
	fixture_f1(&cpuid);
	cpuid.component_offset[2] = 575U;
	choose_ok("F11c", &cpuid, 1, &layout);
	expect_layout("F11c", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x3U, 576U,
	    576U, AMD64_XSTATE_DROP_AVX_LAYOUT, none);

	/* F11e: 577 is accepted, so the offset check is "at least 576" exactly. */
	fixture_f1(&cpuid);
	cpuid.component_offset[2] = 577U;
	choose_ok("F11e", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x7U && layout.size == 833U && layout.alloc_size == 896U,
	    "F11e: offset 577 accepted, size 833, alloc 896");

	/* F11a: ending exactly at 4096 is accepted. */
	fixture_f2(&cpuid);
	cpuid.component_offset[7] = 3072U;
	choose_ok("F11a", &cpuid, 1, &layout);
	expect_layout("F11a", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0xe7U, 4096U,
	    4096U, 0U, full4096);

	/* F11b: ending at 4097 is refused even though nothing overlaps. */
	fixture_f2(&cpuid);
	cpuid.component_offset[7] = 3073U;
	choose_ok("F11b", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x7U && layout.dropped == AMD64_XSTATE_DROP_AVX512_LAYOUT,
	    "F11b: end 4097 refused");

	/* F11d: components that only touch end to start do not overlap. */
	fixture_f2(&cpuid);
	cpuid.component_offset[5] = 832U;
	choose_ok("F11d", &cpuid, 1, &layout);
	expect_layout("F11d", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0xe7U, 2688U,
	    2688U, 0U, touching);

	/* F11f: one byte of overlap is refused. */
	fixture_f2(&cpuid);
	cpuid.component_offset[5] = 831U;
	choose_ok("F11f", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x7U && layout.dropped == AMD64_XSTATE_DROP_AVX512_LAYOUT,
	    "F11f: one byte of overlap refused");

	/* F11i: a component with a higher number may sit before a lower one. */
	fixture_f2(&cpuid);
	cpuid.component_offset[2] = 3000U;
	choose_ok("F11i", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0xe7U && layout.size == 3256U && layout.alloc_size == 3264U,
	    "F11i: AVX after AVX-512 accepted, size 3256, alloc 3264");

	/* F11j: components in reverse order that only touch do not overlap. */
	fixture_f2(&cpuid);
	cpuid.component_offset[6] = 832U;
	cpuid.component_offset[5] = 1344U;
	cpuid.component_offset[7] = 1408U;
	choose_ok("F11j", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0xe7U && layout.size == 2432U && layout.alloc_size == 2432U,
	    "F11j: reversed touching components accepted, size 2432");

	/* F11k: reversed by one byte of overlap is refused. */
	cpuid.component_offset[5] = 1343U;
	choose_ok("F11k", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x7U && layout.dropped == AMD64_XSTATE_DROP_AVX512_LAYOUT,
	    "F11k: reversed overlap of one byte refused");

	/* F11g: an AVX-512 refusal is not tested when AVX itself was refused. */
	fixture_f2(&cpuid);
	cpuid.component_offset[2] = 500U;
	choose_ok("F11g", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x3U && layout.dropped == AMD64_XSTATE_DROP_AVX_LAYOUT,
	    "F11g: no AVX-512 bit once AVX is refused");

	/* F11h: a wrong size for AVX is a layout refusal too. */
	fixture_f1(&cpuid);
	cpuid.component_size[2] = 128U;
	choose_ok("F11h", &cpuid, 1, &layout);
	expect(layout.xcr0 == 0x3U && layout.dropped == AMD64_XSTATE_DROP_AVX_LAYOUT,
	    "F11h: AVX size 128 refused");
}

/*
 * Fixtures F12, F13, F15 to F17: CPUs without AVX or without XSAVE.
 */
static void
test_choose_no_avx_no_xsave(void)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout layout;
	uint32_t none[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

	/* F12: a Goldmont style CPU has XSAVE and XSAVEOPT but no AVX. */
	memset(&cpuid, 0, sizeof(cpuid));
	cpuid.max_basic_leaf = 0xdU;
	cpuid.leaf1_ecx = AMD64_CPUID1_ECX_XSAVE;
	cpuid.leafd0_eax = 0x3U;
	cpuid.leafd1_eax = AMD64_CPUIDD1_EAX_XSAVEOPT;
	choose_ok("F12", &cpuid, 1, &layout);
	expect_layout("F12", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x3U, 576U,
	    576U, AMD64_XSTATE_DROP_AVX_ABSENT, none);

	/* F13: AVX in leaf 1 but not in XCR0's supported set is absent. */
	fixture_f1(&cpuid);
	cpuid.leafd0_eax = 0x203U;
	choose_ok("F13", &cpuid, 1, &layout);
	expect_layout("F13", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x3U, 576U,
	    576U, AMD64_XSTATE_DROP_AVX_ABSENT, none);

	/* F13b: the component without the leaf 1 AVX bit is absent too. */
	fixture_f1(&cpuid);
	cpuid.leaf1_ecx = AMD64_CPUID1_ECX_XSAVE;
	choose_ok("F13b", &cpuid, 1, &layout);
	expect_layout("F13b", &layout, AMD64_XSTATE_MODE_XSAVEOPT, 0x3U, 576U,
	    576U, AMD64_XSTATE_DROP_AVX_ABSENT, none);

	/* F15: a CPU whose highest basic leaf is below 0DH uses FXSAVE. */
	fixture_f1(&cpuid);
	cpuid.max_basic_leaf = 0xcU;
	choose_ok("F15", &cpuid, 1, &layout);
	expect_layout("F15", &layout, AMD64_XSTATE_MODE_FXSAVE, 0U, 512U, 512U,
	    AMD64_XSTATE_DROP_NO_XSAVE, none);

	/* F16: no XSAVE bit in leaf 1. */
	fixture_f1(&cpuid);
	cpuid.leaf1_ecx = AMD64_CPUID1_ECX_AVX;
	choose_ok("F16", &cpuid, 1, &layout);
	expect_layout("F16", &layout, AMD64_XSTATE_MODE_FXSAVE, 0U, 512U, 512U,
	    AMD64_XSTATE_DROP_NO_XSAVE, none);

	/* F17: XCR0 bit 1 (SSE) not supported. */
	fixture_f1(&cpuid);
	cpuid.leafd0_eax = 0x1U;
	choose_ok("F17", &cpuid, 1, &layout);
	expect_layout("F17", &layout, AMD64_XSTATE_MODE_FXSAVE, 0U, 512U, 512U,
	    AMD64_XSTATE_DROP_NO_XSAVE, none);

	/* F17b: and XCR0 bit 0 (x87). */
	fixture_f1(&cpuid);
	cpuid.leafd0_eax = 0x206U;
	choose_ok("F17b", &cpuid, 1, &layout);
	expect(layout.mode == AMD64_XSTATE_MODE_FXSAVE, "F17b: x87 bit missing");

	/* F17c: the exact boundary leaf 0DH is enough. */
	fixture_f1(&cpuid);
	cpuid.max_basic_leaf = 0xdU;
	choose_ok("F17c", &cpuid, 1, &layout);
	expect(layout.mode == AMD64_XSTATE_MODE_XSAVEOPT && layout.xcr0 == 0x7U,
	    "F17c: leaf 0DH exactly is enough");
}

/*
 * Fixture F18 and the FXSAVE layout writer.
 */
static void
test_choose_null_and_fxsave(void)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout layout;
	struct amd64_xstate_layout pattern;
	uint32_t none[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	int status;

	/* F18: a missing argument returns -1 and leaves the layout untouched. */
	fixture_f1(&cpuid);
	memset(&layout, 0xa5, sizeof(layout));
	memset(&pattern, 0xa5, sizeof(pattern));
	status = amd64_xstate_choose(NULL, 1, &layout);
	expect(status == -1, "F18: NULL cpuid returns -1");
	expect(memcmp(&layout, &pattern, sizeof(layout)) == 0,
	    "F18: layout untouched for NULL cpuid");
	status = amd64_xstate_choose(&cpuid, 1, NULL);
	expect(status == -1, "F18: NULL layout returns -1");

	/* The FXSAVE layout writer overwrites everything and keeps dropped as given. */
	memset(&layout, 0xa5, sizeof(layout));
	amd64_xstate_fxsave_layout(&layout, 0x88U);
	expect_layout("fxsave_layout", &layout, AMD64_XSTATE_MODE_FXSAVE, 0U,
	    512U, 512U, 0x88U, none);
	amd64_xstate_fxsave_layout(&layout, 0xdeadbeefU);
	expect(layout.dropped == 0xdeadbeefU, "fxsave_layout: any dropped value");
}

/*
 * The application CPU check, with the boot CPU's layout from choose.
 */
static void
test_compatible(void)
{
	struct amd64_xstate_cpuid boot_cpuid;
	struct amd64_xstate_cpuid ap;
	struct amd64_xstate_layout boot_f1;
	struct amd64_xstate_layout boot_f14;
	struct amd64_xstate_layout boot_f2;
	struct amd64_xstate_layout boot_f15;

	/* Builds the four boot layouts. */
	fixture_f1(&boot_cpuid);
	choose_ok("compat boot F1", &boot_cpuid, 1, &boot_f1);
	boot_cpuid.leafd1_eax = 0U;
	choose_ok("compat boot F14", &boot_cpuid, 1, &boot_f14);
	fixture_f2(&boot_cpuid);
	choose_ok("compat boot F2", &boot_cpuid, 1, &boot_f2);
	fixture_f1(&boot_cpuid);
	boot_cpuid.max_basic_leaf = 0xcU;
	choose_ok("compat boot F15", &boot_cpuid, 1, &boot_f15);

	/* Boot F1: the same CPU passes. */
	fixture_f1(&ap);
	expect_compatible(&boot_f1, &ap, 1, "F1 on F1");

	/* Boot F1: a CPU without AVX does not. */
	memset(&ap, 0, sizeof(ap));
	ap.max_basic_leaf = 0xdU;
	ap.leaf1_ecx = AMD64_CPUID1_ECX_XSAVE;
	ap.leafd0_eax = 0x3U;
	ap.leafd1_eax = AMD64_CPUIDD1_EAX_XSAVEOPT;
	expect_compatible(&boot_f1, &ap, 0, "F12 on F1");

	/* Boot F1: AVX in a different place does not. */
	fixture_f1(&ap);
	ap.component_offset[2] = 600U;
	expect_compatible(&boot_f1, &ap, 0, "AVX at 600 on F1");

	/* Boot F1: AVX with a different size does not. */
	fixture_f1(&ap);
	ap.component_size[2] = 128U;
	expect_compatible(&boot_f1, &ap, 0, "AVX size on F1");

	/* Boot F1 uses XSAVEOPT, so a CPU without it does not pass. */
	fixture_f1(&ap);
	ap.leafd1_eax = 0U;
	expect_compatible(&boot_f1, &ap, 0, "F14 on F1");

	/* Boot F14 uses XSAVE: either an XSAVEOPT CPU or not passes. */
	fixture_f1(&ap);
	ap.leafd1_eax = 0U;
	expect_compatible(&boot_f14, &ap, 1, "F14 on F14");
	fixture_f1(&ap);
	expect_compatible(&boot_f14, &ap, 1, "F1 on F14");

	/* A CPU with more than the boot CPU enabled passes. */
	fixture_f2(&ap);
	expect_compatible(&boot_f1, &ap, 1, "F2 on F1");

	/* Boot F2: one AVX-512 component in a different place does not pass. */
	fixture_f2(&ap);
	expect_compatible(&boot_f2, &ap, 1, "F2 on F2");
	ap.component_offset[6] = 1216U;
	expect_compatible(&boot_f2, &ap, 0, "ZMM_Hi256 moved on F2");
	fixture_f2(&ap);
	ap.component_size[5] = 32U;
	expect_compatible(&boot_f2, &ap, 0, "opmask size on F2");
	fixture_f2(&ap);
	ap.component_offset[7] = 1672U;
	expect_compatible(&boot_f2, &ap, 0, "Hi16_ZMM moved on F2");

	/* Boot F2: no AVX512F in leaf 7 does not pass. */
	fixture_f2(&ap);
	ap.leaf7_ebx = 0U;
	expect_compatible(&boot_f2, &ap, 0, "F4 on F2");

	/* Boot F2: an XCR0 that cannot enable bit 6 does not pass. */
	fixture_f2(&ap);
	ap.leafd0_eax = 0x2a7U;
	expect_compatible(&boot_f2, &ap, 0, "XCR0 bit 6 on F2");

	/* Boot F2: the 64-bit supported set matters through leafd0_edx only above bit 31. */
	fixture_f2(&ap);
	ap.leafd0_edx = 0xffffffffU;
	expect_compatible(&boot_f2, &ap, 1, "high bits do no harm");

	/* Boot F1: a CPU that cannot do XSAVE at all does not pass. */
	fixture_f1(&ap);
	ap.leaf1_ecx = AMD64_CPUID1_ECX_AVX;
	expect_compatible(&boot_f1, &ap, 0, "F16 on F1");
	fixture_f1(&ap);
	ap.max_basic_leaf = 0xcU;
	expect_compatible(&boot_f1, &ap, 0, "F15 on F1");

	/* Boot F1: an AVX bit missing from leaf 1 does not pass. */
	fixture_f1(&ap);
	ap.leaf1_ecx = AMD64_CPUID1_ECX_XSAVE;
	expect_compatible(&boot_f1, &ap, 0, "no AVX in leaf 1");

	/* Boot F1: an XCR0 that cannot enable AVX does not pass. */
	fixture_f1(&ap);
	ap.leafd0_eax = 0x203U;
	expect_compatible(&boot_f1, &ap, 0, "XCR0 without AVX");

	/* A boot CPU in FXSAVE mode accepts anything, even all-zero CPUID. */
	memset(&ap, 0, sizeof(ap));
	expect_compatible(&boot_f15, &ap, 1, "zero CPU on F15");

	/* A missing argument is refused. */
	fixture_f1(&ap);
	expect_compatible(NULL, &ap, 0, "NULL boot");
	expect_compatible(&boot_f1, NULL, 0, "NULL cpuid");
}

/*
 * The initial save area for several layouts.
 */
static void
test_init_image(void)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout layout;
	uint8_t *area;
	uint32_t index;
	char label[32];

	/* Writes the image for each layout and checks every byte by hand. */
	for (index = 0;
	     index < 5U;
	     index++) {
		/* Round 0 is the AVX CPU, round 1 the AVX-512 one. */
		fixture_f1(&cpuid);
		if (index == 1U)
			fixture_f2(&cpuid);

		/* Round 2 moves Hi16_ZMM so the end is not 64-byte aligned. */
		if (index == 2U) {
			fixture_f2(&cpuid);
			cpuid.component_offset[7] = 1672U;
		}

		/* Round 3 is a CPU with XSAVE and no AVX. */
		if (index == 3U) {
			memset(&cpuid, 0, sizeof(cpuid));
			cpuid.max_basic_leaf = 0xdU;
			cpuid.leaf1_ecx = AMD64_CPUID1_ECX_XSAVE;
			cpuid.leafd0_eax = 0x3U;
			cpuid.leafd1_eax = AMD64_CPUIDD1_EAX_XSAVEOPT;
		}

		/* Round 4 is a CPU below leaf 0DH, which uses FXSAVE. */
		if (index == 4U)
			cpuid.max_basic_leaf = 0xcU;

		/* Decides the layout of this round's CPU. */
		snprintf(label, sizeof(label), "init image %u", index);
		choose_ok(label, &cpuid, 1, &layout);

		/* Fills the area and a trailing guard with a marker first. */
		area = malloc(layout.alloc_size + 64U);
		if (area == NULL) {
			printf("FAIL: malloc\n");
			failures++;
			return;
		}

		/* Writes the image over the marker. */
		memset(area, 0xcc, layout.alloc_size + 64U);
		amd64_xstate_init_image(&layout, area);

		/* The x87 control word 037FH and MXCSR 1F80H are the only data. */
		expect(area[0] == 0x7fU && area[1] == 0x03U,
		    "init image: FCW 037F");
		expect_range(label, area, 2U, 24U, 0U);
		expect(area[24] == 0x80U && area[25] == 0x1fU &&
		    area[26] == 0x00U && area[27] == 0x00U,
		    "init image: MXCSR 1F80");
		expect_range(label, area, 28U, layout.alloc_size, 0U);

		/* Nothing is written past the allocation unit. */
		expect_range(label, area, layout.alloc_size,
		    layout.alloc_size + 64U, 0xccU);

		/* The image is something XRSTOR accepts. */
		expect_header_valid(&layout, area, 1, "init image: header accepted");

		/* Releases this round's area. */
		free(area);
	}
}

/*
 * The header check: unknown components and nonzero reserved bytes are refused.
 */
static void
test_header_valid(void)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout layout_f1;
	struct amd64_xstate_layout layout_f2;
	struct amd64_xstate_layout layout_fx;
	uint8_t area[2688];
	uint8_t fx_area[576];

	/* Starts from the initial image of F1. */
	fixture_f1(&cpuid);
	choose_ok("header F1", &cpuid, 1, &layout_f1);
	fixture_f2(&cpuid);
	choose_ok("header F2", &cpuid, 1, &layout_f2);
	cpuid.max_basic_leaf = 0xcU;
	choose_ok("header FX", &cpuid, 1, &layout_fx);

	/* F1: the initial image and every XSTATE_BV inside XCR0 are accepted. */
	memset(area, 0, sizeof(area));
	amd64_xstate_init_image(&layout_f1, area);
	expect_header_valid(&layout_f1, area, 1, "header: init");
	area[512] = 0x07U;
	expect_header_valid(&layout_f1, area, 1, "header: BV 7");

	/* F1: a component XCR0 lacks is refused. */
	area[512] = 0x08U;
	expect_header_valid(&layout_f1, area, 0, "header: BV 8");
	area[512] = 0x00U;
	area[519] = 0x80U;
	expect_header_valid(&layout_f1, area, 0, "header: BV bit 63");
	area[519] = 0x00U;

	/* F1: every reserved byte of the header is checked, up to the last. */
	area[520] = 0x01U;
	expect_header_valid(&layout_f1, area, 0, "header: byte 520");
	area[520] = 0x00U;
	area[535] = 0x01U;
	expect_header_valid(&layout_f1, area, 0, "header: byte 535");
	area[535] = 0x00U;
	area[536] = 0x01U;
	expect_header_valid(&layout_f1, area, 0, "header: byte 536");
	area[536] = 0x00U;
	area[575] = 0x01U;
	expect_header_valid(&layout_f1, area, 0, "header: byte 575");
	area[575] = 0x00U;

	/* A byte past the header is data and not checked. */
	area[576] = 0xffU;
	expect_header_valid(&layout_f1, area, 1, "header: byte 576");

	/* F2: the AVX-512 bits are allowed, bit 8 is not. */
	memset(area, 0, sizeof(area));
	amd64_xstate_init_image(&layout_f2, area);
	area[512] = 0xe7U;
	expect_header_valid(&layout_f2, area, 1, "header F2: BV E7");
	area[513] = 0x01U;
	expect_header_valid(&layout_f2, area, 0, "header F2: BV 1E7");

	/* FXSAVE mode has no header: every byte is accepted. */
	memset(fx_area, 0xff, sizeof(fx_area));
	expect_header_valid(&layout_fx, fx_area, 1, "header: FXSAVE");

	/* A missing argument is refused. */
	expect_header_valid(NULL, area, 0, "header: NULL layout");
	expect_header_valid(&layout_f1, NULL, 0, "header: NULL area");
}

/*
 * The legacy region made real: only components in their initial state are
 * rewritten.
 */
static void
test_materialize(void)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout layout;
	struct amd64_xstate_layout layout_fx;
	uint8_t *area;
	uint8_t *before;
	uint8_t *copy;
	uint32_t alloc_size;
	uint32_t bv_cases[6] = { 0x0U, 0x1U, 0x2U, 0x7U, 0xe4U, 0xe7U };
	uint32_t state_bv;
	uint32_t index;
	char label[48];

	/* Uses the AVX-512 layout so the area is the largest one. */
	fixture_f2(&cpuid);
	choose_ok("materialize F2", &cpuid, 1, &layout);
	alloc_size = layout.alloc_size;
	area = malloc(alloc_size);
	before = malloc(alloc_size);

	/* Stops when the buffers could not be had. */
	if (area == NULL || before == NULL) {
		printf("FAIL: malloc\n");
		failures++;
		return;
	}

	/* Runs each XSTATE_BV with a recognizable stale pattern in the area. */
	for (index = 0;
	     index < 6U;
	     index++) {
		state_bv = bv_cases[index];
		memset(area, 0x5a, alloc_size);
		memset(area + 513U, 0x33, 63U);
		area[512] = (uint8_t)state_bv;
		memcpy(before, area, alloc_size);

		/* Materializes the area and names the case for the checks. */
		amd64_xstate_materialize_legacy(&layout, area);
		snprintf(label, sizeof(label), "materialize BV %x", state_bv);

		/* MXCSR and its mask, and the bytes after XMM15, never change. */
		expect_range(label, area, 24U, 32U, 0x5aU);
		expect_range(label, area, 416U, 512U, 0x5aU);

		/* The header gains exactly bits 0 and 1 and nothing else changes. */
		expect(area[512] == (uint8_t)(state_bv | 0x3U), "materialize: BV");
		expect_range(label, area, 513U, 576U, 0x33U);

		/* Data past the header is never touched. */
		expect_range(label, area, 576U, alloc_size, 0x5aU);

		/* x87: written to its initial value only when its bit was clear. */
		if ((state_bv & 0x1U) == 0U) {
			expect(area[0] == 0x7fU && area[1] == 0x03U,
			    "materialize: FCW init");
			expect_range(label, area, 2U, 24U, 0U);
			expect_range(label, area, 32U, 160U, 0U);
		} else {
			expect_range(label, area, 0U, 24U, 0x5aU);
			expect_range(label, area, 32U, 160U, 0x5aU);
		}

		/* SSE: the same for the sixteen XMM registers. */
		if ((state_bv & 0x2U) == 0U)
			expect_range(label, area, 160U, 416U, 0U);
		else
			expect_range(label, area, 160U, 416U, 0x5aU);

		/* XSTATE_BV 7 is the one case that is a complete no-op. */
		if (state_bv == 0x7U) {
			expect(memcmp(area, before, alloc_size) == 0,
			    "materialize: BV 7 changes nothing");
		}
	}

	/* A layout in FXSAVE mode changes nothing at all. */
	cpuid.max_basic_leaf = 0xcU;
	choose_ok("materialize FX", &cpuid, 1, &layout_fx);
	memset(area, 0x5a, alloc_size);
	memcpy(before, area, alloc_size);
	amd64_xstate_materialize_legacy(&layout_fx, area);
	expect(memcmp(area, before, alloc_size) == 0,
	    "materialize: FXSAVE mode changes nothing");

	/* A 576-byte copy of the head of a larger area is enough (checked by ASan). */
	copy = malloc(576U);
	if (copy == NULL) {
		printf("FAIL: malloc\n");
		failures++;
		return;
	}

	/* Materializes the copy, whose header is zero. */
	memset(copy, 0x5a, 576U);
	memset(copy + 512U, 0, 64U);
	amd64_xstate_materialize_legacy(&layout, copy);
	expect(copy[512] == 0x03U, "materialize: 576-byte copy");
	free(copy);

	/* A 512-byte copy is enough in FXSAVE mode. */
	copy = malloc(512U);
	if (copy == NULL) {
		printf("FAIL: malloc\n");
		failures++;
		return;
	}

	/* Materializes the copy, which must stay as it was. */
	memset(copy, 0x5a, 512U);
	amd64_xstate_materialize_legacy(&layout_fx, copy);
	expect_range("materialize FX copy", copy, 0U, 512U, 0x5aU);
	free(copy);

	/* Releases the buffers of the earlier cases. */
	free(before);
	free(area);
}

/*
 * The names the boot log prints.
 */
static void
test_mode_name(void)
{
	/* Checks the three defined modes and a value no mode has. */
	expect_mode_name(AMD64_XSTATE_MODE_FXSAVE, "fxsave", "name: fxsave");
	expect_mode_name(AMD64_XSTATE_MODE_XSAVE, "xsave", "name: xsave");
	expect_mode_name(AMD64_XSTATE_MODE_XSAVEOPT, "xsaveopt", "name: xsaveopt");
	expect_mode_name((enum amd64_xstate_mode)7, "unknown", "name: unknown");
}

/*
 * Advances the xorshift64 generator and reports its next value.
 */
static uint64_t
random_next(void)
{
	/* Applies the 13, 7, 17 xorshift step. */
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;

	/* Reports the new state as the random value. */
	return random_state;
}

/*
 * Changes one field of a set of CPUID values to something a faulty
 * processor might report.
 */
static void
random_perturb(
	struct amd64_xstate_cpuid *cpuid)
{
	static const uint32_t sizes[6] = { 0U, 64U, 256U, 512U, 1024U, 4096U };
	uint32_t field;
	uint32_t index;
	uint32_t kind;

	/* Picks the field and, for a component, which component. */
	field = (uint32_t)(random_next() % 9U);
	index = 2U + (uint32_t)(random_next() % 6U);
	kind = (uint32_t)(random_next() % 4U);

	/* Rewrites that field. */
	if (field == 0U) {
		cpuid->max_basic_leaf = (uint32_t)(random_next() % 0x30U);
	} else if (field == 1U) {
		cpuid->leaf1_ecx ^= (uint32_t)1U << (random_next() % 32U);
	} else if (field == 2U) {
		cpuid->leaf7_ebx ^= (uint32_t)1U << (random_next() % 32U);
	} else if (field == 3U) {
		cpuid->leafd0_eax ^= (uint32_t)1U << (random_next() % 12U);
	} else if (field == 4U) {
		cpuid->leafd0_edx = (uint32_t)random_next();
	} else if (field == 5U) {
		cpuid->leafd1_eax ^= (uint32_t)1U << (random_next() % 4U);
	} else if (field == 6U || field == 7U) {
		/* A component size: zero, a defined size, one off, or any. */
		if (kind == 0U)
			cpuid->component_size[index] = sizes[random_next() % 6U];
		else if (kind == 1U)
			cpuid->component_size[index] += 1U;
		else if (kind == 2U)
			cpuid->component_size[index] -= 1U;
		else
			cpuid->component_size[index] = (uint32_t)random_next();
	} else {
		/* A component offset: low, near the limit, or anywhere. */
		if (kind == 0U)
			cpuid->component_offset[index] = (uint32_t)(random_next() % 4300U);
		else if (kind == 1U)
			cpuid->component_offset[index] = 4096U - (uint32_t)(random_next() % 1100U);
		else if (kind == 2U)
			cpuid->component_offset[index] = 0xffffffffU - (uint32_t)(random_next() % 600U);
		else
			cpuid->component_offset[index] = (uint32_t)random_next();
	}
}

/*
 * Produces one pseudo-random set of CPUID values: half are F1 or F2 with
 * one to three fields spoiled, the rest are random but biased toward values
 * that reach the AVX and AVX-512 decisions.
 */
static void
random_cpuid(
	struct amd64_xstate_cpuid *cpuid)
{
	uint32_t count;
	uint32_t index;
	uint32_t shape;

	/* Chooses what the values start from. */
	shape = (uint32_t)(random_next() % 4U);
	if (shape == 0U) {
		fixture_f1(cpuid);
	} else if (shape == 1U) {
		fixture_f2(cpuid);
	} else {
		/* Random fields, with the XSAVE prerequisites usually present. */
		memset(cpuid, 0, sizeof(*cpuid));
		cpuid->max_basic_leaf = 0xdU + (uint32_t)(random_next() % 0x20U);
		cpuid->leaf1_ecx = (uint32_t)random_next() | AMD64_CPUID1_ECX_XSAVE;
		cpuid->leaf7_ebx = (uint32_t)random_next();
		cpuid->leafd0_eax = (uint32_t)random_next() | 0x3U;
		cpuid->leafd0_edx = (uint32_t)random_next();
		cpuid->leafd1_eax = (uint32_t)random_next();
		for (index = 2U;
		     index < 8U;
		     index++) {
			cpuid->component_size[index] = 64U << (random_next() % 5U);
			cpuid->component_offset[index] = 576U + (uint32_t)(random_next() % 3600U);
		}

		/* Shape 3 makes the leading fields random too, so most results are FXSAVE. */
		if (shape == 3U) {
			cpuid->max_basic_leaf = (uint32_t)random_next();
			cpuid->leaf1_ecx = (uint32_t)random_next();
			cpuid->leafd0_eax = (uint32_t)random_next();
		}

		/* A random set is used as it is, without spoiling. */
		return;
	}

	/* Spoils one to three fields of the fixture. */
	count = 1U + (uint32_t)(random_next() % 3U);
	for (index = 0;
	     index < count;
	     index++) {
		random_perturb(cpuid);
	}
}

/*
 * Checks every property the XSETBV rules and the layout promise for one result.
 */
static void
check_invariants(
	const struct amd64_xstate_cpuid *cpuid,
	int allow_avx512,
	const struct amd64_xstate_layout *layout)
{
	uint64_t end_i;
	uint64_t end_j;
	uint64_t supported;
	uint32_t i;
	uint32_t j;
	uint32_t furthest;
	int bad;

	/* The mode is one of the three. */
	bad = 0;
	if (layout->mode != AMD64_XSTATE_MODE_FXSAVE &&
	    layout->mode != AMD64_XSTATE_MODE_XSAVE &&
	    layout->mode != AMD64_XSTATE_MODE_XSAVEOPT)
		bad = 1;

	/* FXSAVE means no XCR0, 512 bytes and no component. */
	if (layout->mode == AMD64_XSTATE_MODE_FXSAVE) {
		if (layout->xcr0 != 0U || layout->size != 512U ||
		    layout->alloc_size != 512U)
			bad = 1;

		/* No component has a place in the FXSAVE layout. */
		for (i = 0;
		     i < 8U;
		     i++) {
			if (layout->component_offset[i] != 0U ||
			    layout->component_size[i] != 0U)
				bad = 1;
		}

		/* Reports a violated invariant. */
		if (bad) {
			printf("FAIL: random FXSAVE layout invariants\n");
			failures++;
		}

		/* The FXSAVE layout has nothing more to check. */
		return;
	}

	/* Only the three XCR0 values the kernel allows can come out. */
	if (layout->xcr0 != 0x3U && layout->xcr0 != 0x7U &&
	    layout->xcr0 != 0xe7U)
		bad = 1;

	/* XCR0 asks only for what the processor supports. */
	supported = ((uint64_t)cpuid->leafd0_edx << 32) | cpuid->leafd0_eax;
	if ((layout->xcr0 & ~supported) != 0U)
		bad = 1;

	/* XCR0 asks only for what the kernel allows. */
	if ((layout->xcr0 & ~AMD64_XFEATURE_KERNEL_ALLOWED) != 0U)
		bad = 1;

	/* XSETBV rule: bit 0 (x87) is always set. */
	if ((layout->xcr0 & 1U) == 0U)
		bad = 1;

	/* XSETBV rule: bits 2:1 are never 10b, so AVX needs SSE. */
	if ((layout->xcr0 & 6U) == 4U)
		bad = 1;

	/* XSETBV rule: bits 7:5 are all set or all clear. */
	if ((layout->xcr0 & 0xe0U) != 0U && (layout->xcr0 & 0xe0U) != 0xe0U)
		bad = 1;

	/* XSETBV rule: bits 7:5 need bits 2:1 both set. */
	if ((layout->xcr0 & 0xe0U) == 0xe0U && (layout->xcr0 & 6U) != 6U)
		bad = 1;

	/* AVX-512 is never enabled when the caller disallowed it. */
	if ((layout->xcr0 & 0xe0U) == 0xe0U && allow_avx512 == 0)
		bad = 1;

	/* The size is within the limits. */
	if (layout->size < 576U || layout->size > 4096U)
		bad = 1;

	/* The allocation unit is a multiple of 64 bytes. */
	if (layout->alloc_size % 64U != 0U)
		bad = 1;

	/* The allocation unit is the smallest multiple of 64 that holds the size. */
	if (layout->alloc_size < layout->size || layout->alloc_size >= layout->size + 64U)
		bad = 1;

	/* Each enabled component is inside the area and, apart from that, alone. */
	furthest = 576U;
	for (i = 2U;
	     i < 8U;
	     i++) {
		/* A component that is not enabled has no place. */
		if ((layout->xcr0 & ((uint64_t)1U << i)) == 0U) {
			if (layout->component_offset[i] != 0U ||
			    layout->component_size[i] != 0U)
				bad = 1;
			continue;
		}

		/* An enabled component lies after the header and inside the area. */
		end_i = (uint64_t)layout->component_offset[i] + layout->component_size[i];
		if (layout->component_offset[i] < 576U || end_i > layout->size)
			bad = 1;

		/* Keeps the end of the furthest component so far. */
		if (end_i > furthest)
			furthest = (uint32_t)end_i;

		/* No later enabled component overlaps this one. */
		for (j = i + 1U;
		     j < 8U;
		     j++) {
			/* A component that is not enabled cannot overlap. */
			if ((layout->xcr0 & ((uint64_t)1U << j)) == 0U)
				continue;

			/* Two enabled components must not share a byte. */
			end_j = (uint64_t)layout->component_offset[j] + layout->component_size[j];
			if ((uint64_t)layout->component_offset[i] < end_j &&
			    (uint64_t)layout->component_offset[j] < end_i)
				bad = 1;
		}
	}

	/* The size is exactly the end of the furthest component. */
	if (layout->size != furthest)
		bad = 1;

	/* Reports a violated invariant. */
	if (bad) {
		printf("FAIL: random layout invariants (xcr0 %llx size %u)\n",
		    (unsigned long long)layout->xcr0, layout->size);
		failures++;
	}
}

/*
 * Runs the pseudo-random CPUID values through choose and the functions that
 * consume its layout.
 */
static void
test_random(void)
{
	struct amd64_xstate_cpuid cpuid;
	struct amd64_xstate_layout layout;
	uint8_t *area;
	uint64_t seen[4];
	uint32_t count;
	uint32_t draw;
	uint32_t index;
	int allow_avx512;
	int compatible;
	int status;
	int valid;

	/* Counts how many results had each XCR0 so the test cannot be vacuous. */
	for (index = 0;
	     index < 4U;
	     index++)
		seen[index] = 0U;

	/* Runs every random case. */
	for (count = 0;
	     count < RANDOM_CASES;
	     count++) {
		/* Draws a set of CPUID values; AVX-512 is allowed in three cases of four. */
		random_cpuid(&cpuid);
		draw = (uint32_t)(random_next() % 4U);
		allow_avx512 = 0;
		if (draw != 0U)
			allow_avx512 = 1;

		/* Decides the layout over a marker so an untouched field shows. */
		memset(&layout, 0xa5, sizeof(layout));
		status = amd64_xstate_choose(&cpuid, allow_avx512, &layout);
		if (status != 0) {
			printf("FAIL: random choose returned %d\n", status);
			failures++;
			return;
		}

		/* Checks the properties every layout promises. */
		check_invariants(&cpuid, allow_avx512, &layout);

		/* Tallies the outcome. */
		if (layout.xcr0 == 0U)
			seen[0]++;
		else if (layout.xcr0 == 0x3U)
			seen[1]++;
		else if (layout.xcr0 == 0x7U)
			seen[2]++;
		else if (layout.xcr0 == 0xe7U)
			seen[3]++;

		/* The CPU that produced a layout is compatible with it. */
		compatible = amd64_xstate_compatible(&layout, &cpuid);
		if (compatible != 1) {
			printf("FAIL: random layout not compatible with its own CPU\n");
			failures++;
		}

		/* The initial image is accepted, before and after materializing. */
		area = malloc(layout.alloc_size);
		if (area == NULL) {
			printf("FAIL: malloc\n");
			failures++;
			return;
		}

		/* Writes the initial image and asks whether its header is accepted. */
		amd64_xstate_init_image(&layout, area);
		valid = amd64_xstate_header_valid(&layout, area);
		if (valid != 1) {
			printf("FAIL: random init image rejected\n");
			failures++;
		}

		/* Materializes the image and asks again. */
		amd64_xstate_materialize_legacy(&layout, area);
		valid = amd64_xstate_header_valid(&layout, area);
		if (valid != 1) {
			printf("FAIL: random materialized image rejected\n");
			failures++;
		}

		/* Releases this case's area. */
		free(area);
	}

	/* Shows how the random cases spread over the outcomes. */
	printf("random: %u cases, xcr0 0:%llu 3:%llu 7:%llu e7:%llu\n",
	    (unsigned)RANDOM_CASES, (unsigned long long)seen[0],
	    (unsigned long long)seen[1], (unsigned long long)seen[2],
	    (unsigned long long)seen[3]);

	/* Every kind of outcome occurred, or the fixtures stopped reaching it. */
	expect(seen[0] > 0U, "random: some FXSAVE outcomes");
	expect(seen[1] > 0U, "random: some XCR0 3 outcomes");
	expect(seen[2] > 0U, "random: some XCR0 7 outcomes");
	expect(seen[3] > 0U, "random: some XCR0 E7 outcomes");
}
