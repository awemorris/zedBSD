/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for include/kern/tls-range.h: which TLS values a program may
 * hand to the kernel.  The same file is built twice by
 * tests/tls-range-host-test.sh, once for a processor whose TLS value is the
 * control block's address and once with __aarch64__ defined, where the value
 * lies 4096 bytes above the control block.
 *
 * The expected answers are written out by hand from the rule "the control
 * block lies below the end of user space; 0 is accepted".
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <kern/tls-range.h>

#define LIMIT 0x00007ffffffff000ULL

static int failures;

/* Records a failed expectation. */
static void
expect(
	uint64_t value,
	int want,
	const char *what)
{
	int got;

	got = kern_tls_value_valid((uintptr_t)value, (uintptr_t)LIMIT);
	if (got != want) {
		printf("FAIL %s: value=%016llx want=%d got=%d\n", what,
		    (unsigned long long)value, want, got);
		failures++;
	}
}

int
main(void)
{
	/* A thread without a control block, and the smallest values. */
	expect(0, 1, "zero");
	expect(1, 1, "one");
	expect(4095, 1, "below the reserve");

	/* The addresses in the middle of user space. */
	expect(0x10000ULL, 1, "low page");
	expect(0x00007fffffffe000ULL, 1, "page below the top");

	/* The ends of the user range. */
	expect(LIMIT - 1, 1, "last byte of user space");

	/* The values the processor would refuse in the thread-pointer register. */
	expect(0x0000800000000000ULL, 0, "first non-canonical");
	expect(0x0000800000000001ULL, 0, "non-canonical");
	expect(0xffff800000000000ULL, 0, "first kernel half");
	expect(0xffffffff80000000ULL, 0, "kernel image");
	expect(UINT64_MAX, 0, "all ones");

#if defined(__aarch64__)
	/* The control block lies 4096 bytes below the value. */
	expect(LIMIT + 4095, 1, "offset: control block in the last page");
	expect(LIMIT + 4096, 0, "offset: control block at the limit");
	expect(4096, 1, "offset: control block at 0");
	expect(LIMIT - 4096, 1, "offset: control block below the last page");
	expect(LIMIT, 1, "offset: value at the limit, control block below it");
#else
	expect(LIMIT, 0, "no offset: first byte past user space");
	/* The value is the control block's address. */
	expect(LIMIT + 4095, 0, "no offset: value past the limit");
	expect(LIMIT + 4096, 0, "no offset: value past the limit by a page");
#endif

	if (failures != 0) {
		printf("tls-range-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("tls-range-host-test: PASS\n");
	return 0;
}
