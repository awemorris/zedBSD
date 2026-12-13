/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/bsp-pcat/early-init-policy.c: how the amd64
 * HAL classifies a CPU's local APIC mode.  An xAPIC that matches the MADT is
 * taken as before; an x2APIC is taken with or without the legacy-xAPIC lock,
 * without regard to the MADT base, and only with a 32-bit identifier the
 * I/O APIC and MSI can still address.  Also the pure helpers that map a
 * register offset to its x2APIC MSR and build the 64-bit command.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-apic-policy-host-test.c -o build/amd64-apic-policy-host-test && \
 *     ./build/amd64-apic-policy-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/hal/x86_64/bsp-pcat/early-init-policy.c"

#define EDX_APIC          (1U << 9)
#define ECX_X2APIC        (1U << 21)
#define BASE_XAPIC        0xfee00900ULL
#define BASE_X2APIC       0xfee00d00ULL
#define BASE_EN_WRONG     0xfed00800ULL
#define MADT              0xfee00000ULL

static void expect(int condition, const char *what);
static void fill_xapic(struct amd64_apic_policy_input *input);
static void fill_x2apic(struct amd64_apic_policy_input *input);
static void test_x2apic(void);
static void test_xapic(void);
static void test_accepted(void);
static void test_names(void);
static void test_msr_map(void);
static void test_icr(void);

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_x2apic();
	test_xapic();
	test_accepted();
	test_names();
	test_msr_map();
	test_icr();

	/* Reports a failed check. */
	if (failures != 0) {
		printf("amd64-apic-policy-host-test: %d FAILED\n", failures);
		return EXIT_FAILURE;
	}

	/* Succeeded: every check passed. */
	printf("amd64-apic-policy-host-test: PASS\n");
	return EXIT_SUCCESS;
}

/* Counts and names a failed check. */
static void
expect(
	int condition,
	const char *what)
{
	/* Reports the failed check. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Fills the input of a CPU an xAPIC at the MADT base, identifier 3 from CPUID. */
static void
fill_xapic(
	struct amd64_apic_policy_input *input)
{
	memset(input, 0, sizeof(*input));
	input->cpuid1_ebx = 3U << 24;
	input->cpuid1_ecx = ECX_X2APIC;
	input->cpuid1_edx = EDX_APIC;
	input->apic_base = BASE_XAPIC;
	input->madt_base = MADT;
	input->expected_apic_id = AMD64_APIC_EXPECT_ANY;
}

/* Fills the input of the CPU of a Lunar Lake machine: x2APIC, legacy xAPIC locked, identifier 0. */
static void
fill_x2apic(
	struct amd64_apic_policy_input *input)
{
	fill_xapic(input);
	input->cpuid1_ebx = 0U;
	input->apic_base = BASE_X2APIC;
	input->xapic_disable_status = 1U;
	input->lock_status_valid = 1;
	input->x2apic_id = 0U;
	input->x2apic_id_valid = 1;
}

/* Checks the x2APIC classification, which does not look at the lock or the MADT base. */
static void
test_x2apic(void)
{
	struct amd64_apic_policy_input input;
	uint32_t id;

	/* The Lunar Lake input: x2APIC with the legacy page locked off. */
	fill_x2apic(&input);
	id = 99U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_X2APIC, "x2apic locked is accepted");
	expect(id == 0U, "x2apic locked id is 0");

	/* Not locked: the same. */
	fill_x2apic(&input);
	input.xapic_disable_status = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_X2APIC, "x2apic unlocked is accepted");

	/* Lock status absent: the same. */
	fill_x2apic(&input);
	input.xapic_disable_status = 0U;
	input.lock_status_valid = 0;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_X2APIC, "x2apic without lock status is accepted");

	/* A zero MADT base does not matter: the registers are MSRs. */
	fill_x2apic(&input);
	input.madt_base = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_X2APIC, "x2apic ignores a zero MADT base");

	/* A MADT base unlike the APIC base does not matter either. */
	fill_x2apic(&input);
	input.madt_base = 0xfed00000ULL;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_X2APIC, "x2apic ignores a different MADT base");

	/* The enumeration must say x2APIC. */
	fill_x2apic(&input);
	input.cpuid1_ecx = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_X2APIC_UNSUPPORTED,
	    "x2apic without CPUID bit");

	/* The identifier must have been read. */
	fill_x2apic(&input);
	input.x2apic_id_valid = 0;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_INVALID_MODE, "x2apic without id is invalid");

	/* The 32-bit identifier is published; one over 255 is out of range. */
	fill_x2apic(&input);
	input.x2apic_id = 300U;
	id = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_ID_RANGE, "x2apic id 300 is out of range");
	expect(id == 300U, "x2apic id 300 is published");

	/* The largest accepted identifier. */
	fill_x2apic(&input);
	input.x2apic_id = 255U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_X2APIC, "x2apic id 255 is accepted");
	input.x2apic_id = 256U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_ID_RANGE, "x2apic id 256 is out of range");

	/* The expected identifier is compared with the MSR's, not CPUID's. */
	fill_x2apic(&input);
	input.x2apic_id = 4U;
	input.expected_apic_id = 5U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_ID_MISMATCH, "x2apic expected 5 got 4");
	input.expected_apic_id = 300U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_ID_RANGE, "x2apic expected 300");
	input.expected_apic_id = 256U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_ID_RANGE, "x2apic expected 256");
	input.expected_apic_id = 255U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_ID_MISMATCH, "x2apic expected 255 got 4");
	input.x2apic_id = 9U;
	input.expected_apic_id = 9U;
	input.cpuid1_ebx = 0xffU << 24;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_X2APIC, "x2apic expected 9 got 9");
	expect(id == 9U, "x2apic expected id published");

	/* CPUID without APIC support is rejected before the mode is read. */
	fill_x2apic(&input);
	input.cpuid1_edx = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_NO_CPUID_APIC, "x2apic without CPUID APIC");

	/* Missing arguments. */
	expect(amd64_apic_policy_evaluate(NULL, &id) ==
	    AMD64_APIC_POLICY_INVALID_MODE, "null input");
	expect(amd64_apic_policy_evaluate(&input, NULL) ==
	    AMD64_APIC_POLICY_INVALID_MODE, "null id");
}

/* Checks that an xAPIC is classified as it was before x2APIC was taken. */
static void
test_xapic(void)
{
	struct amd64_apic_policy_input input;
	uint32_t id;

	/* The SV7, 5330 and desktop shape: xAPIC at the MADT base. */
	fill_xapic(&input);
	id = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_OK, "xapic is accepted");
	expect(id == 3U, "xapic id is CPUID's");

	/* The same with the lock readable and clear. */
	input.lock_status_valid = 1;
	input.xapic_disable_status = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_OK, "xapic with clear lock");

	/* A locked legacy xAPIC that is not in x2APIC mode is inconsistent. */
	input.xapic_disable_status = 1U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_LEGACY_LOCKED, "xapic locked");

	/* The lock outranks a disabled APIC, as before. */
	input.apic_base = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_LEGACY_LOCKED, "disabled and locked");

	/* Neither enable nor extended bit. */
	fill_xapic(&input);
	input.apic_base = MADT;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_DISABLED, "apic disabled");

	/* The extended bit alone is not a mode. */
	input.apic_base = MADT | (1ULL << 10);
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_INVALID_MODE, "extended bit alone");

	/* A MADT base of zero or unaligned. */
	fill_xapic(&input);
	input.madt_base = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_INVALID_MADT_BASE, "madt base zero");
	input.madt_base = MADT + 0x10U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_INVALID_MADT_BASE, "madt base unaligned");

	/* A MADT base that is not the hardware's. */
	input.madt_base = 0xfed00000ULL;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_BASE_MISMATCH, "madt base mismatch");

	/* CPUID without APIC support. */
	fill_xapic(&input);
	input.cpuid1_edx = 0U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_NO_CPUID_APIC, "xapic without CPUID APIC");

	/* The expected identifier of an xAPIC is CPUID's and at most 255. */
	fill_xapic(&input);
	input.expected_apic_id = 3U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_OK, "xapic expected 3");
	input.expected_apic_id = 4U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_ID_MISMATCH, "xapic expected 4");
	input.expected_apic_id = 256U;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_ID_RANGE, "xapic expected 256");

	/* An xAPIC ignores whatever x2APIC identifier the caller left in the input. */
	fill_xapic(&input);
	input.x2apic_id = 77U;
	input.x2apic_id_valid = 1;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_OK && id == 3U, "xapic ignores x2apic id");

	/* Enabled xAPIC at a base that is not the MADT's, kept as before. */
	fill_xapic(&input);
	input.apic_base = BASE_EN_WRONG;
	expect(amd64_apic_policy_evaluate(&input, &id) ==
	    AMD64_APIC_POLICY_BASE_MISMATCH, "enable bit with a wrong base");
}

/* Checks which results the kernel drives. */
static void
test_accepted(void)
{
	/* Only an xAPIC and an x2APIC are driven. */
	expect(amd64_apic_policy_accepted(AMD64_APIC_POLICY_OK), "ok accepted");
	expect(amd64_apic_policy_accepted(AMD64_APIC_POLICY_X2APIC),
	    "x2apic accepted");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_NO_CPUID_APIC),
	    "no-cpuid-apic rejected");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_DISABLED),
	    "disabled rejected");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_INVALID_MODE),
	    "invalid-mode rejected");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_X2APIC_UNSUPPORTED),
	    "x2apic-unsupported rejected");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_LEGACY_LOCKED),
	    "locked rejected");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_INVALID_MADT_BASE),
	    "madt-base rejected");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_BASE_MISMATCH),
	    "base-mismatch rejected");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_ID_RANGE),
	    "id-range rejected");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_ID_MISMATCH),
	    "id-mismatch rejected");
	expect(!amd64_apic_policy_accepted(AMD64_APIC_POLICY_MODE_MISMATCH),
	    "mode-mismatch rejected");
	expect(!amd64_apic_policy_accepted((enum amd64_apic_policy_result)99),
	    "unknown rejected");
}

/* Checks every diagnostic name. */
static void
test_names(void)
{
	/* Compares each name. */
	expect(strcmp(amd64_apic_policy_result_name(AMD64_APIC_POLICY_OK),
	    "active-xapic") == 0, "name ok");
	expect(strcmp(amd64_apic_policy_result_name(
	    AMD64_APIC_POLICY_NO_CPUID_APIC), "cpuid-no-apic") == 0,
	    "name no-cpuid-apic");
	expect(strcmp(amd64_apic_policy_result_name(AMD64_APIC_POLICY_DISABLED),
	    "apic-disabled") == 0, "name disabled");
	expect(strcmp(amd64_apic_policy_result_name(
	    AMD64_APIC_POLICY_INVALID_MODE), "apic-mode-invalid") == 0,
	    "name invalid-mode");
	expect(strcmp(amd64_apic_policy_result_name(AMD64_APIC_POLICY_X2APIC),
	    "x2apic-active") == 0, "name x2apic");
	expect(strcmp(amd64_apic_policy_result_name(
	    AMD64_APIC_POLICY_X2APIC_UNSUPPORTED), "x2apic-not-enumerated") == 0,
	    "name x2apic-unsupported");
	expect(strcmp(amd64_apic_policy_result_name(
	    AMD64_APIC_POLICY_LEGACY_LOCKED), "legacy-xapic-locked") == 0,
	    "name locked");
	expect(strcmp(amd64_apic_policy_result_name(
	    AMD64_APIC_POLICY_INVALID_MADT_BASE), "madt-base-invalid") == 0,
	    "name madt-base");
	expect(strcmp(amd64_apic_policy_result_name(
	    AMD64_APIC_POLICY_BASE_MISMATCH), "apic-base-mismatch") == 0,
	    "name base-mismatch");
	expect(strcmp(amd64_apic_policy_result_name(AMD64_APIC_POLICY_ID_RANGE),
	    "apic-id-over-255") == 0, "name id-range");
	expect(strcmp(amd64_apic_policy_result_name(
	    AMD64_APIC_POLICY_ID_MISMATCH), "apic-id-mismatch") == 0,
	    "name id-mismatch");
	expect(strcmp(amd64_apic_policy_result_name(
	    AMD64_APIC_POLICY_MODE_MISMATCH), "apic-mode-mismatch") == 0,
	    "name mode-mismatch");
	expect(strcmp(amd64_apic_policy_result_name(
	    (enum amd64_apic_policy_result)99), "unknown") == 0, "name unknown");

	/* The new value comes after every earlier one, which keep their numbers. */
	expect(AMD64_APIC_POLICY_OK == 0, "ok is 0");
	expect(AMD64_APIC_POLICY_ID_MISMATCH == 10, "id-mismatch stays 10");
	expect(AMD64_APIC_POLICY_MODE_MISMATCH == 11, "mode-mismatch is last");
}

/* Checks the register offset to MSR mapping. */
static void
test_msr_map(void)
{
	/* Each register the driver uses. */
	expect(amd64_x2apic_msr(0x020U) == 0x802U, "msr id");
	expect(amd64_x2apic_msr(0x030U) == 0x803U, "msr version");
	expect(amd64_x2apic_msr(0x0b0U) == 0x80bU, "msr eoi");
	expect(amd64_x2apic_msr(0x0f0U) == 0x80fU, "msr svr");
	expect(amd64_x2apic_msr(0x280U) == 0x828U, "msr esr");
	expect(amd64_x2apic_msr(0x2f0U) == 0x82fU, "msr cmci");
	expect(amd64_x2apic_msr(0x300U) == 0x830U, "msr icr");
	expect(amd64_x2apic_msr(0x320U) == 0x832U, "msr lvt timer");
	expect(amd64_x2apic_msr(0x330U) == 0x833U, "msr thermal");
	expect(amd64_x2apic_msr(0x340U) == 0x834U, "msr perf");
	expect(amd64_x2apic_msr(0x350U) == 0x835U, "msr lint0");
	expect(amd64_x2apic_msr(0x360U) == 0x836U, "msr lint1");
	expect(amd64_x2apic_msr(0x370U) == 0x837U, "msr error");
	expect(amd64_x2apic_msr(0x380U) == 0x838U, "msr initial count");
	expect(amd64_x2apic_msr(0x390U) == 0x839U, "msr current count");
	expect(amd64_x2apic_msr(0x3e0U) == 0x83eU, "msr divide");
}

/* Checks the 64-bit command. */
static void
test_icr(void)
{
	/* Destination in the upper half, command in the lower half. */
	expect(amd64_x2apic_icr(3U, 0x4608U) == 0x0000000300004608ULL,
	    "icr startup to 3");
	expect(amd64_x2apic_icr(0U, 0xc0400U) == 0xc0400ULL, "icr panic");

	/* A 32-bit destination uses the whole upper half. */
	expect(amd64_x2apic_icr(0xffffffffU, 0U) == 0xffffffff00000000ULL,
	    "icr full destination");
	expect(amd64_x2apic_icr(0U, 0xffffffffU) == 0x00000000ffffffffULL,
	    "icr full command");
}
