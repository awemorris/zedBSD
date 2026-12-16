/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86/mce-policy.c: how the x86 HAL reads a machine
 * check (BUG-890).  CR4.MCE is set only for a CPU whose CPUID says it has the
 * exception; the bank count is bounded; each bank's registers are found at
 * 0x400 + 4 * bank + field; and only a bank whose status has VAL is printed,
 * with its address and miscellaneous registers read only when ADDRV and MISCV
 * say they hold something.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/x86-mce-policy-host-test.c -o build/x86-mce-policy-host-test && \
 *     ./build/x86-mce-policy-host-test
 *
 * The last line is "PASS" or "FAIL".  The expected numbers are the Intel and
 * AMD architectural values (CPUID.1:EDX bit 7 MCE and bit 14 MCA, MCG_CAP at
 * 0x179, bank registers from 0x400, MCi_STATUS bits 57 to 63), written out by
 * hand below.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/hal/x86/mce-policy.c"

static void expect(int condition, const char *what);
static void test_cpuid(void);
static void test_bank_count(void);
static void test_bank_msr(void);
static void test_status(void);
static void test_cr4(void);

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
	test_cpuid();
	test_bank_count();
	test_bank_msr();
	test_status();
	test_cr4();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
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
 * CPUID.1:EDX bit 7 is MCE and bit 14 is MCA; nothing else counts.
 */
static void
test_cpuid(void)
{
	/* Reads the two bits apart. */
	expect(x86_mce_cpuid_has_mce(0x80U) == 1, "bit 7 is MCE");
	expect(x86_mce_cpuid_has_mca(0x4000U) == 1, "bit 14 is MCA");
	expect(x86_mce_cpuid_has_mce(0x4000U) == 0, "MCA is not MCE");
	expect(x86_mce_cpuid_has_mca(0x80U) == 0, "MCE is not MCA");

	/* A CPU with neither reports neither. */
	expect(x86_mce_cpuid_has_mce(~(0x80U)) == 0, "no MCE bit, no MCE");
	expect(x86_mce_cpuid_has_mca(~(0x4000U)) == 0, "no MCA bit, no MCA");
	expect(x86_mce_cpuid_has_mce(0) == 0, "zero has no MCE");
	expect(x86_mce_cpuid_has_mca(0) == 0, "zero has no MCA");

	/* Both set report both. */
	expect(x86_mce_cpuid_has_mce(0xffffffffU) == 1, "all ones has MCE");
	expect(x86_mce_cpuid_has_mca(0xffffffffU) == 1, "all ones has MCA");
}

/*
 * The bank count is the low byte of MCG_CAP, bounded.
 */
static void
test_bank_count(void)
{
	/* Reads the low byte. */
	expect(x86_mce_bank_count(0) == 0, "no banks");
	expect(x86_mce_bank_count(5) == 5, "5 banks");
	expect(x86_mce_bank_count(32) == 32, "32 banks");

	/* Bounds a count no CPU has. */
	expect(x86_mce_bank_count(33) == 32, "33 banks are bounded to 32");
	expect(x86_mce_bank_count(0xff) == 32, "255 banks are bounded to 32");

	/* Ignores the capability bits above the count. */
	expect(x86_mce_bank_count(0xffffff00ULL | 7U) == 7, "capability bits above the count are ignored");
	expect(x86_mce_bank_count((uint64_t)0x100 | 3U) == 3, "MCG_CTL_P is not part of the count");
}

/*
 * Each bank's registers are four apart from 0x400.
 */
static void
test_bank_msr(void)
{
	/* Names the first bank's four registers. */
	expect(x86_mce_bank_msr(0, X86_MCE_BANK_CTL) == 0x400U, "bank 0 CTL");
	expect(x86_mce_bank_msr(0, X86_MCE_BANK_STATUS) == 0x401U, "bank 0 STATUS");
	expect(x86_mce_bank_msr(0, X86_MCE_BANK_ADDR) == 0x402U, "bank 0 ADDR");
	expect(x86_mce_bank_msr(0, X86_MCE_BANK_MISC) == 0x403U, "bank 0 MISC");

	/* Steps by four per bank. */
	expect(x86_mce_bank_msr(1, X86_MCE_BANK_CTL) == 0x404U, "bank 1 CTL");
	expect(x86_mce_bank_msr(3, X86_MCE_BANK_ADDR) == 0x40eU, "bank 3 ADDR");
	expect(x86_mce_bank_msr(31, X86_MCE_BANK_MISC) == 0x47fU, "bank 31 MISC");
}

/*
 * What a bank's status word says.
 */
static void
test_status(void)
{
	uint64_t all;
	uint64_t status;

	/* A status with VAL holds an error; one without does not. */
	expect(x86_mce_status_valid((uint64_t)1U << 63) == 1, "VAL is bit 63");
	expect(x86_mce_status_valid(~((uint64_t)1U << 63)) == 0, "no VAL, no error");
	expect(x86_mce_status_valid(0) == 0, "zero holds no error");

	/* An uncorrectable error with an address and misc data (UC|EN|MISCV|ADDRV|PCC|VAL). */
	status = 0xbe00000000000000ULL;
	expect(x86_mce_status_valid(status) == 1, "the QEMU example is valid");
	expect(x86_mce_status_has_addr(status) == 1, "the QEMU example has an address");
	expect(x86_mce_status_has_misc(status) == 1, "the QEMU example has misc data");
	expect(x86_mce_status_uncorrected(status) == 1, "the QEMU example is uncorrected");

	/* The address and misc registers matter only when the bits say so. */
	status = ((uint64_t)1U << 63) | ((uint64_t)1U << 58);
	expect(x86_mce_status_has_addr(status) == 1, "ADDRV is bit 58");
	expect(x86_mce_status_has_misc(status) == 0, "no MISCV, no misc data");
	status = ((uint64_t)1U << 63) | ((uint64_t)1U << 59);
	expect(x86_mce_status_has_misc(status) == 1, "MISCV is bit 59");
	expect(x86_mce_status_has_addr(status) == 0, "no ADDRV, no address");

	/* A status without VAL says nothing, whatever its other bits. */
	all = ~((uint64_t)1U << 63);
	expect(x86_mce_status_has_addr(all) == 0, "ADDRV without VAL is nothing");
	expect(x86_mce_status_has_misc(all) == 0, "MISCV without VAL is nothing");
	expect(x86_mce_status_uncorrected(all) == 0, "UC without VAL is nothing");

	/* UC alone and PCC alone each make an error uncorrected; neither makes it corrected. */
	expect(x86_mce_status_uncorrected(((uint64_t)1U << 63) | ((uint64_t)1U << 61)) == 1, "UC is bit 61");
	expect(x86_mce_status_uncorrected(((uint64_t)1U << 63) | ((uint64_t)1U << 57)) == 1, "PCC is bit 57");
	expect(x86_mce_status_uncorrected((uint64_t)1U << 63) == 0, "VAL alone is a corrected error");
	expect(x86_mce_status_uncorrected(((uint64_t)1U << 63) | ((uint64_t)1U << 62)) == 0, "OVER alone is corrected");
}

/*
 * CR4.MCE is set only for a CPU that has the exception.
 */
static void
test_cr4(void)
{
	/* The bit is bit 6. */
	expect(X86_CR4_MCE == 0x40U, "CR4.MCE is bit 6");

	/* A CPU with MCE and MCA gets the bit and loses nothing. */
	expect(x86_mce_cr4(0, 0x4080U) == 0x40U, "MCE set from zero");
	expect(x86_mce_cr4(0x20U, 0x4080U) == 0x60U, "other bits kept");
	expect(x86_mce_cr4(0x40U, 0x4080U) == 0x40U, "already set stays set");

	/* A CPU without MCE is left alone (the bit would be a #GP). */
	expect(x86_mce_cr4(0, 0) == 0, "no MCE, no bit");
	expect(x86_mce_cr4(0x20U, ~(0x80U)) == 0x20U, "no MCE leaves CR4 as it was");
	expect(x86_mce_cr4(0x40U, 0) == 0x40U, "no MCE does not clear the bit either");

	/* A CPU with MCE but without MCA (a Pentium, a K6) is left alone too. */
	expect(x86_mce_cr4(0, 0x80U) == 0, "MCE without MCA leaves CR4 as it was");
	expect(x86_mce_cr4(0x20U, 0x80U) == 0x20U, "MCE without MCA keeps the other bits only");
	expect(x86_mce_cr4(0, ~(0x4000U)) == 0, "all features but MCA leave CR4 as it was");

	/* MCA without MCE cannot set the bit either (it would be a #GP). */
	expect(x86_mce_cr4(0, 0x4000U) == 0, "MCA without MCE leaves CR4 as it was");
}
