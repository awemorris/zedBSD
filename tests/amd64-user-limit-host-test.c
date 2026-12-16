/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the end of user space on amd64.  The limit is passed in with
 * -DUSER_LIMIT_VALUE by tests/amd64-user-limit-host-test.sh, which reads it
 * from src/hal/x86_64/space.c.
 *
 * The limit must keep every return address that the processor pushes for a
 * trap, a system call or an interrupt in user space canonical: the last
 * instruction of a program may end at the limit, and a return address that
 * is not canonical makes IRETQ fault in ring 0.  The checks are the
 * architecture's canonical form (bits 63..47 all equal) and the page grain
 * of the address-space code.
 */

#include <stdint.h>
#include <stdio.h>

#define PAGE 4096ULL
#define LIMIT ((uint64_t)(USER_LIMIT_VALUE))

static int failures;

/* Tells whether the address is canonical: bits 63..47 equal bit 47. */
static int
canonical(
	uint64_t address)
{
	uint64_t high;

	high = address >> 47;
	return high == 0 || high == 0x1ffffULL;
}

/* Records a failed expectation. */
static void
expect(
	int condition,
	const char *what)
{
	if (!condition) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

int
main(void)
{
	uint64_t length;

	/* The limit is a page boundary, so no page is partly user space. */
	expect(LIMIT % PAGE == 0, "limit is a multiple of the page size");

	/* A page of the canonical lower half is left out above the limit. */
	expect(LIMIT <= 0x0000800000000000ULL - PAGE, "a page is left below the hole");

	/* The limit itself, the return address after the last byte, is canonical. */
	expect(canonical(LIMIT), "the limit is canonical");

	/* An instruction of 1 to 15 bytes that starts in the last byte of user space returns canonical. */
	for (length = 1; length <= 15; length++)
		expect(canonical(LIMIT - 1 + length), "return after an instruction starting in the last byte of user space");

	if (failures != 0) {
		printf("amd64-user-limit-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("amd64-user-limit-host-test: PASS\n");
	return 0;
}
