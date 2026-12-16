/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/cr4-policy.c: the CR4 every amd64 CPU runs
 * with is built from the kernel's allow-list, so the boot CPU's leftover
 * firmware bits (OSXSAVE, FSGSBASE, SMEP, ...) never differ from an
 * application CPU that starts from CR4 = PAE only.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-cr4-policy-host-test.c -o build/amd64-cr4-policy-host-test && \
 *     ./build/amd64-cr4-policy-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/hal/x86_64/cr4-policy.c"

#define CR4_PSE      ((uint64_t)1U << 4)
#define CR4_MCE      ((uint64_t)1U << 6)
#define CR4_PGE      ((uint64_t)1U << 7)
#define CR4_FSGSBASE ((uint64_t)1U << 16)
#define CR4_PCIDE    ((uint64_t)1U << 17)
#define CR4_SMEP     ((uint64_t)1U << 20)
#define CR4_SMAP     ((uint64_t)1U << 21)
#define CR4_PKE      ((uint64_t)1U << 22)
#define CR4_CET      ((uint64_t)1U << 23)
#define CR4_UMIP     ((uint64_t)1U << 11)

static void expect(int condition, const char *what);
static void test_ap_and_bsp_match(void);
static void test_osxsave_dropped(void);
static void test_required_and_keep(void);
static void test_other_bits_dropped(void);
static void test_osxsave_requested(void);
static void test_mce_added(void);
static void test_fsgsbase_never(void);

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
	test_ap_and_bsp_match();
	test_osxsave_dropped();
	test_required_and_keep();
	test_other_bits_dropped();
	test_osxsave_requested();
	test_mce_added();
	test_fsgsbase_never();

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
 * The boot CPU (firmware CR4) and an application CPU (CR4 = PAE) end equal.
 */
static void
test_ap_and_bsp_match(void)
{
	uint64_t firmware;
	uint64_t ap;
	uint64_t bsp;
	uint64_t ovmf;

	/* Models a Lunar Lake style firmware CR4 with OSXSAVE and more. */
	firmware = AMD64_CR4_PAE | CR4_PSE | CR4_MCE | CR4_PGE |
	    AMD64_CR4_OSFXSR | AMD64_CR4_OSXMMEXCPT | CR4_UMIP |
	    CR4_FSGSBASE | CR4_PCIDE | AMD64_CR4_OSXSAVE | CR4_SMEP |
	    CR4_SMAP | CR4_PKE | CR4_CET;
	ap = amd64_cr4_compose(AMD64_CR4_PAE, 0);
	bsp = amd64_cr4_compose(firmware, 0);
	expect(ap == bsp, "boot CPU and application CPU get the same CR4");

	/* Models the CR4 a typical emulator firmware leaves. */
	ovmf = amd64_cr4_compose(0x668U, 0);
	expect(ovmf == ap, "OVMF-style CR4 matches too");
}

/*
 * OSXSAVE is never produced without a request, whatever the input.
 */
static void
test_osxsave_dropped(void)
{
	uint64_t out;

	/* Checks the bit that made the AVX state differ between CPUs. */
	out = amd64_cr4_compose(AMD64_CR4_OSXSAVE | AMD64_CR4_PAE, 0);
	expect((out & AMD64_CR4_OSXSAVE) == 0U, "OSXSAVE dropped");

	/* Checks that an all-ones input does not bring it back. */
	out = amd64_cr4_compose(~(uint64_t)0, 0);
	expect((out & AMD64_CR4_OSXSAVE) == 0U, "OSXSAVE dropped from all-ones");
}

/*
 * FXSAVE and SSE exception support are always on, and the long-mode bits
 * carried over from the current value.
 */
static void
test_required_and_keep(void)
{
	uint64_t out;

	/* Requires FXSAVE and SIMD exception support even from zero. */
	out = amd64_cr4_compose(0, 0);
	expect((out & AMD64_CR4_OSFXSR) != 0U, "OSFXSR set from zero");
	expect((out & AMD64_CR4_OSXMMEXCPT) != 0U, "OSXMMEXCPT set from zero");

	/* Keeps PAE and LA57 when the current CR4 has them. */
	out = amd64_cr4_compose(AMD64_CR4_PAE | AMD64_CR4_LA57, 0);
	expect((out & AMD64_CR4_PAE) != 0U, "PAE kept");
	expect((out & AMD64_CR4_LA57) != 0U, "LA57 kept");
	out = amd64_cr4_compose(AMD64_CR4_PAE, 0);
	expect((out & AMD64_CR4_LA57) == 0U, "LA57 not invented");
}

/*
 * Every bit the kernel does not use is dropped.
 */
static void
test_other_bits_dropped(void)
{
	uint64_t allowed;
	uint64_t firmware_only;
	uint64_t out;

	/* Checks that nothing outside the allow-list survives. */
	allowed = AMD64_CR4_PAE | AMD64_CR4_LA57 | AMD64_CR4_OSFXSR |
	    AMD64_CR4_OSXMMEXCPT;
	out = amd64_cr4_compose(~(uint64_t)0, 0);
	expect((out & ~allowed) == 0U, "only allow-listed bits remain");

	/* Checks that the bits only firmware leaves are dropped. */
	firmware_only = CR4_FSGSBASE | CR4_SMEP | CR4_SMAP | CR4_PKE |
	    CR4_CET | CR4_PCIDE | CR4_UMIP | CR4_PGE;
	out = amd64_cr4_compose(firmware_only, 0);
	expect((out & ~(AMD64_CR4_OSFXSR | AMD64_CR4_OSXMMEXCPT)) == 0U,
	    "firmware-only bits dropped");
}

/*
 * OSXSAVE appears exactly when the caller asks for it, and nothing else changes.
 */
static void
test_osxsave_requested(void)
{
	uint64_t state;
	uint64_t input;
	uint64_t out;
	uint64_t without;
	uint64_t with;
	int bad_set;
	int bad_other;
	int index;

	/* Checks the bit from zero input. */
	out = amd64_cr4_compose(0, 1);
	expect((out & AMD64_CR4_OSXSAVE) != 0U, "OSXSAVE set on request from zero");

	/* Checks the bit from all-ones input. */
	out = amd64_cr4_compose(~(uint64_t)0, 1);
	expect((out & AMD64_CR4_OSXSAVE) != 0U, "OSXSAVE set on request from all-ones");

	/* Checks that the bit in the input does not survive without a request. */
	out = amd64_cr4_compose(AMD64_CR4_OSXSAVE, 0);
	expect((out & AMD64_CR4_OSXSAVE) == 0U,
	    "OSXSAVE in the input does not survive without a request");

	/* Checks that any nonzero request counts as one. */
	with = amd64_cr4_compose(AMD64_CR4_PAE, 5);
	without = amd64_cr4_compose(AMD64_CR4_PAE, 0);
	expect(with == (without | AMD64_CR4_OSXSAVE), "any nonzero request counts");

	/* Compares the two outcomes of 10000 pseudo-random CR4 values. */
	state = 0x9e3779b97f4a7c15ULL;
	bad_set = 0;
	bad_other = 0;
	for (index = 0;
	     index < 10000;
	     index++) {
		state ^= state << 13;
		state ^= state >> 7;
		state ^= state << 17;
		input = state;
		without = amd64_cr4_compose(input, 0);
		with = amd64_cr4_compose(input, 1);

		/* The request must show as the OSXSAVE bit. */
		if ((with & AMD64_CR4_OSXSAVE) == 0U)
			bad_set++;

		/* The request must add that bit and change nothing else. */
		if (with != (without | AMD64_CR4_OSXSAVE))
			bad_other++;
	}

	/* Reports whether any random input broke either property. */
	expect(bad_set == 0, "OSXSAVE set for every random input");
	expect(bad_other == 0, "request adds OSXSAVE and nothing else");
}

/*
 * MCE is added as a second step, only for a CPU that has the exception, and
 * nothing else changes; the compose step never lets the firmware's MCE
 * bit through.
 */
static void
test_mce_added(void)
{
	uint64_t state;
	uint64_t input;
	uint64_t out;
	int bad_set;
	int bad_other;
	int bad_keep;
	int index;

	/* Checks that the machine-check bit is bit 6. */
	expect(AMD64_CR4_MCE == CR4_MCE, "AMD64_CR4_MCE is CR4 bit 6");

	/* The compose step drops the firmware's MCE, so the second step is what sets it. */
	out = amd64_cr4_compose(CR4_MCE | AMD64_CR4_PAE, 0);
	expect((out & AMD64_CR4_MCE) == 0U, "compose does not carry the firmware MCE");

	/* Adds the bit on request from zero and from all-ones input. */
	out = amd64_cr4_with_mce(0, 1);
	expect(out == AMD64_CR4_MCE, "MCE added to zero");
	out = amd64_cr4_with_mce(~(uint64_t)0, 1);
	expect(out == ~(uint64_t)0, "MCE added to all-ones changes nothing");

	/* Leaves CR4 as it was for a CPU without the exception, even the bit it already has. */
	out = amd64_cr4_with_mce(AMD64_CR4_PAE, 0);
	expect(out == AMD64_CR4_PAE, "no MCE leaves CR4 as it was");
	out = amd64_cr4_with_mce(CR4_MCE, 0);
	expect(out == CR4_MCE, "no MCE does not clear the bit either");

	/* Counts any nonzero request. */
	out = amd64_cr4_with_mce(AMD64_CR4_PAE, 7);
	expect(out == (AMD64_CR4_PAE | AMD64_CR4_MCE), "any nonzero request counts");

	/* Every CPU ends the same: compose then MCE, whatever the firmware left. */
	out = amd64_cr4_with_mce(amd64_cr4_compose(AMD64_CR4_PAE, 0), 1);
	expect(out == amd64_cr4_with_mce(amd64_cr4_compose(0x668U | CR4_FSGSBASE, 0), 1),
	    "boot CPU and application CPU end with the same CR4");

	/* Checks 10000 pseudo-random CR4 values. */
	state = 0x2545f4914f6cdd1dULL;
	bad_set = 0;
	bad_other = 0;
	bad_keep = 0;
	for (index = 0;
	     index < 10000;
	     index++) {
		state ^= state << 13;
		state ^= state >> 7;
		state ^= state << 17;
		input = state;

		/* The request must show as the MCE bit and change nothing else. */
		out = amd64_cr4_with_mce(input, 1);
		if ((out & AMD64_CR4_MCE) == 0U)
			bad_set++;
		if ((out & ~AMD64_CR4_MCE) != (input & ~AMD64_CR4_MCE))
			bad_other++;

		/* No request must leave CR4 exactly as it was. */
		if (amd64_cr4_with_mce(input, 0) != input)
			bad_keep++;
	}

	/* Reports whether any random input broke a property. */
	expect(bad_set == 0, "MCE set for every random input");
	expect(bad_other == 0, "request adds MCE and nothing else");
	expect(bad_keep == 0, "no request leaves CR4 alone for every random input");
}

/*
 * CR4.FSGSBASE is never set: the entry paths take a negative GS base for the
 * kernel's, which only holds while a user program cannot write its own GS
 * base with WRGSBASE.
 */
static void
test_fsgsbase_never(void)
{
	uint64_t state;
	uint64_t input;
	uint64_t out;
	int bad_compose;
	int bad_mce;
	int index;

	/* Checks that the bit under test is CR4 bit 16. */
	expect(CR4_FSGSBASE == ((uint64_t)1U << 16), "FSGSBASE is CR4 bit 16");

	/* Drops the firmware's bit, on its own and with every other bit. */
	out = amd64_cr4_compose(CR4_FSGSBASE, 0);
	expect((out & CR4_FSGSBASE) == 0U, "compose drops the firmware's FSGSBASE");
	out = amd64_cr4_compose(~(uint64_t)0, 0);
	expect((out & CR4_FSGSBASE) == 0U, "compose drops FSGSBASE from all-ones");
	out = amd64_cr4_compose(~(uint64_t)0, 1);
	expect((out & CR4_FSGSBASE) == 0U, "compose drops FSGSBASE with OSXSAVE requested");

	/* Does not let the machine-check step add it either. */
	out = amd64_cr4_with_mce(amd64_cr4_compose(~(uint64_t)0, 1), 1);
	expect((out & CR4_FSGSBASE) == 0U, "the final CR4 has no FSGSBASE");

	/* Checks 10000 pseudo-random inputs through both steps. */
	state = 0x8f1bbcdc6a09e667ULL;
	bad_compose = 0;
	bad_mce = 0;
	for (index = 0;
	     index < 10000;
	     index++) {
		state ^= state << 13;
		state ^= state >> 7;
		state ^= state << 17;
		input = state | CR4_FSGSBASE;
		if ((amd64_cr4_compose(input, 0) & CR4_FSGSBASE) != 0U ||
		    (amd64_cr4_compose(input, 1) & CR4_FSGSBASE) != 0U)
			bad_compose++;
		if ((amd64_cr4_with_mce(amd64_cr4_compose(input, 1), 1) &
		    CR4_FSGSBASE) != 0U)
			bad_mce++;
	}

	/* Reports whether any random input left the bit set. */
	expect(bad_compose == 0, "compose clears FSGSBASE for every random input");
	expect(bad_mce == 0, "the final CR4 clears FSGSBASE for every random input");
}
