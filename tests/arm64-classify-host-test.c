/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for arm64_classify() in src/hal/arm64/int.c.
 *
 * The test script cuts arm64_classify() out of src/hal/arm64/int.c into
 * "arm64-classify.inc" and includes it here, so the classification logic
 * runs unchanged on the host.  It checks data aborts with and without the
 * WnR (bit 6) and CM (bit 8) syndrome bits, instruction aborts, alignment
 * faults, and non-page-fault status codes.
 *
 * Build and run:
 *   sh tests/arm64-classify-host-test.sh [WORKDIR]
 */

#include <hal/hal.h>
#include "int.h"

#include <stdio.h>
#include <string.h>

#define ESR_ISS_WNR	(1ULL << 6)
#define ESR_ISS_CM	(1ULL << 8)
#define DFSC_TRANS_L3	0x07ULL
#define DFSC_PERM_L3	0x0fULL
#define DFSC_ALIGN	0x21ULL
#define DFSC_EXT_ABORT	0x10ULL

/* Number of checks executed and number of failures recorded. */
static unsigned checks;
static unsigned failures;

static void check_case(const char *name, uint32_t ec, uint64_t esr, uint64_t far, int want_cause, int want_mode, uintptr_t want_address);
static void test_data_aborts(void);
static void test_instruction_aborts(void);
static void test_other_exceptions(void);

#include "arm64-classify.inc"

/*
 * Runs all arm64_classify() host checks.
 */
int
main(
	void)
{
	/* Runs each group of exception classification checks. */
	test_data_aborts();
	test_instruction_aborts();
	test_other_exceptions();

	/* Reports the summary and exits nonzero on any failure. */
	printf("arm64-classify-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0U) {
		printf("arm64-classify-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: every classification matched. */
	printf("arm64-classify-host-test: PASS\n");
	return 0;
}

/* Classifies one synthetic frame and verifies cause, mode, and address. */
static void
check_case(
	const char *name,
	uint32_t ec,
	uint64_t esr,
	uint64_t far,
	int want_cause,
	int want_mode,
	uintptr_t want_address)
{
	struct arm64_exception_frame frame;
	int cause;
	int mode;
	uintptr_t address;

	/* Builds the synthetic exception frame. */
	memset(&frame, 0, sizeof(frame));
	frame.esr = esr;
	frame.far = far;
	frame.elr = 0x40001000ULL;

	/* Runs the HAL classifier. */
	cause = -1;
	mode = -1;
	address = 1;
	arm64_classify(&frame, ec, &cause, &mode, &address);

	/* Verifies all three outputs. */
	checks++;
	if (cause != want_cause ||
	    mode != want_mode ||
	    address != want_address) {
		failures++;
		printf("FAIL: %s: got cause=%d mode=%d addr=0x%lx, want cause=%d mode=%d addr=0x%lx\n",
		       name,
		       cause,
		       mode,
		       (unsigned long)address,
		       want_cause,
		       want_mode,
		       (unsigned long)want_address);
	}
}

/* Verifies EL0 and EL1 data abort classification across WnR, CM, and DFSC. */
static void
test_data_aborts(
	void)
{
	static const uint32_t ecs[2] = { 0x24U, 0x25U };
	size_t index;
	uint32_t ec;

	/* Tests both lower-EL (0x24) and same-EL (0x25) data aborts. */
	for (index = 0U; index < 2U; index++) {
		ec = ecs[index];

		/* Ordinary read translation fault. */
		check_case("data abort read",
			   ec,
			   DFSC_TRANS_L3,
			   0x1234000ULL,
			   HAL_TRAP_CAUSE_PAGE_FAULT,
			   HAL_TRAP_MODE_READ,
			   (uintptr_t)0x1234000ULL);

		/* Ordinary write translation fault (WnR=1, CM=0). */
		check_case("data abort write",
			   ec,
			   DFSC_TRANS_L3 | ESR_ISS_WNR,
			   0x1235000ULL,
			   HAL_TRAP_CAUSE_PAGE_FAULT,
			   HAL_TRAP_MODE_WRITE,
			   (uintptr_t)0x1235000ULL);

		/* Cache maintenance translation fault (WnR=1, CM=1) must be READ. */
		check_case("data abort cache maintenance translation",
			   ec,
			   DFSC_TRANS_L3 | ESR_ISS_WNR | ESR_ISS_CM,
			   0x1236000ULL,
			   HAL_TRAP_CAUSE_PAGE_FAULT,
			   HAL_TRAP_MODE_READ,
			   (uintptr_t)0x1236000ULL);

		/* Cache maintenance permission fault (WnR=1, CM=1) must be READ. */
		check_case("data abort cache maintenance permission",
			   ec,
			   DFSC_PERM_L3 | ESR_ISS_WNR | ESR_ISS_CM,
			   0x1237000ULL,
			   HAL_TRAP_CAUSE_PAGE_FAULT,
			   HAL_TRAP_MODE_READ,
			   (uintptr_t)0x1237000ULL);

		/* Cache maintenance with WnR=0, CM=1 stays READ. */
		check_case("data abort cm only",
			   ec,
			   DFSC_TRANS_L3 | ESR_ISS_CM,
			   0x1238000ULL,
			   HAL_TRAP_CAUSE_PAGE_FAULT,
			   HAL_TRAP_MODE_READ,
			   (uintptr_t)0x1238000ULL);

		/* Alignment fault does not become a page fault. */
		check_case("data abort alignment",
			   ec,
			   DFSC_ALIGN | ESR_ISS_WNR,
			   0x1239001ULL,
			   HAL_TRAP_CAUSE_ALIGNMENT,
			   HAL_TRAP_MODE_NONE,
			   (uintptr_t)0x1239001ULL);

		/* Non-page-fault status code (external abort) maps to OTHER. */
		check_case("data abort external",
			   ec,
			   DFSC_EXT_ABORT | ESR_ISS_WNR,
			   0x123a000ULL,
			   HAL_TRAP_CAUSE_OTHER,
			   HAL_TRAP_MODE_NONE,
			   (uintptr_t)0x123a000ULL);
	}
}

/* Verifies EL0 and EL1 instruction aborts classify as EXEC page faults. */
static void
test_instruction_aborts(
	void)
{
	/* Lower-EL instruction abort. */
	check_case("insn abort el0",
		   0x20U,
		   DFSC_TRANS_L3,
		   0x2000000ULL,
		   HAL_TRAP_CAUSE_PAGE_FAULT,
		   HAL_TRAP_MODE_EXEC,
		   (uintptr_t)0x2000000ULL);

	/* Same-EL instruction abort. */
	check_case("insn abort el1",
		   0x21U,
		   DFSC_PERM_L3 | ESR_ISS_WNR | ESR_ISS_CM,
		   0x2001000ULL,
		   HAL_TRAP_CAUSE_PAGE_FAULT,
		   HAL_TRAP_MODE_EXEC,
		   (uintptr_t)0x2001000ULL);
}

/* Verifies non-abort exception classes remain intact. */
static void
test_other_exceptions(
	void)
{
	/* Breakpoint. */
	check_case("breakpoint",
		   0x3cU,
		   0ULL,
		   0ULL,
		   HAL_TRAP_CAUSE_BREAKPOINT,
		   HAL_TRAP_MODE_NONE,
		   (uintptr_t)0);

	/* Unknown exception class 0 maps to illegal instruction. */
	check_case("illegal insn",
		   0x00U,
		   0ULL,
		   0ULL,
		   HAL_TRAP_CAUSE_ILLEGAL_INSN,
		   HAL_TRAP_MODE_NONE,
		   (uintptr_t)0);

	/* Watchpoint write. */
	check_case("watchpoint write",
		   0x34U,
		   ESR_ISS_WNR,
		   0x3000000ULL,
		   HAL_TRAP_CAUSE_DEBUG_POINT,
		   HAL_TRAP_MODE_WRITE,
		   (uintptr_t)0x3000000ULL);
}
