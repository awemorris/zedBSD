/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the System V shared-memory decisions on the host.
 *
 * It checks the attach address (zero for the kernel's choice, rounding
 * with the round flag, alignment without it), the size a get asks for
 * against the limits and against an existing segment, and which piece of
 * a split region keeps the attach mark.  Every expected value is derived
 * by hand from the interface rules.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -Iinclude src/kern/ipc/sysv-shm-logic.c \
 *      tests/sysv-shm-logic-host-test.c -o build/tmp/sysv-shm-logic-host-test
 *   build/tmp/sysv-shm-logic-host-test
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>

#include <kern/ipc-logic.h>

/*
 * The number of checks made and the number that failed.
 *
 * Every check adds to the first; a check that does not hold also adds to
 * the second.  main reports both at the end.
 */
static unsigned test_total;
static unsigned test_failures;

static void test_expect(int condition, const char *what);
static void test_address(void);
static void test_size(void);
static void test_split(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_address();
	test_size();
	test_split();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("sysv-shm-logic-host-test: FAIL %u/%u\n", test_failures, test_total);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("sysv-shm-logic-host-test: PASS %u\n", test_total);
	return 0;
}

/* Counts a check and names it when it did not hold. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* Counts the check. */
	test_total++;

	/* Names a check that failed. */
	if (condition == 0) {
		test_failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Checks the attach address. */
static void
test_address(
	void)
{
	uintptr_t start;
	int error;

	/* Zero lets the kernel choose. */
	start = 99U;
	error = ipc_logic_shm_address(0, 0, 4096U, &start);
	test_expect(error == 0, "address 0 is accepted");
	test_expect(start == 0U, "address 0 stays 0");

	/* The round flag takes 0x12345 down to 0x12000. */
	start = 99U;
	error = ipc_logic_shm_address(0x12345U, KERN_SHM_RND, 4096U, &start);
	test_expect(error == 0, "0x12345 with the round flag is accepted");
	test_expect(start == 0x12000U, "0x12345 rounds down to 0x12000");

	/* An unaligned address without the flag is refused. */
	error = ipc_logic_shm_address(0x12345U, 0, 4096U, &start);
	test_expect(error == EINVAL, "unaligned address without the flag: EINVAL");

	/* An aligned address without the flag is taken as it is. */
	start = 99U;
	error = ipc_logic_shm_address(0x12000U, 0, 4096U, &start);
	test_expect(error == 0, "aligned address is accepted");
	test_expect(start == 0x12000U, "aligned address is unchanged");

	/* An address that rounds to zero is refused. */
	error = ipc_logic_shm_address(0x0fffU, KERN_SHM_RND, 4096U, &start);
	test_expect(error == EINVAL, "0xfff with the round flag rounds to 0: EINVAL");

	/* The read-only flag does not change the address rule. */
	start = 99U;
	error = ipc_logic_shm_address(0x34567U, KERN_SHM_RND | KERN_SHM_RDONLY, 4096U, &start);
	test_expect(error == 0 && start == 0x34000U, "another flag beside the round flag does not matter");
}

/* Checks the size a get asks for. */
static void
test_size(
	void)
{
	int error;

	/* A new segment of size 0 is below the minimum. */
	error = ipc_logic_shm_size(0, 1U, 0);
	test_expect(error == EINVAL, "create size 0: EINVAL");

	/* A new segment past the maximum is refused. */
	error = ipc_logic_shm_size((uint64_t)KERN_SYSV_SHMMAX + 1U, 1U, 0);
	test_expect(error == EINVAL, "create size above the maximum: EINVAL");

	/* The limits themselves are allowed. */
	error = ipc_logic_shm_size(KERN_SYSV_SHMMIN, 1U, 0);
	test_expect(error == 0, "create size at the minimum");
	error = ipc_logic_shm_size(KERN_SYSV_SHMMAX, 1U, 0);
	test_expect(error == 0, "create size at the maximum");

	/* An existing segment smaller than the request is refused. */
	error = ipc_logic_shm_size(8192U, 0, 4096U);
	test_expect(error == EINVAL, "8192 asked of a 4096 segment: EINVAL");

	/* Zero and the exact size use the existing segment. */
	error = ipc_logic_shm_size(0, 0, 4096U);
	test_expect(error == 0, "size 0 asked of an existing segment");
	error = ipc_logic_shm_size(4096U, 0, 4096U);
	test_expect(error == 0, "the exact size asked of an existing segment");

	/* A smaller size is allowed. */
	error = ipc_logic_shm_size(1U, 0, 4096U);
	test_expect(error == 0, "a smaller size asked of an existing segment");
}

/* Checks which piece of a split keeps the attach mark. */
static void
test_split(
	void)
{
	/* The piece that starts where the region started keeps the mark. */
	test_expect(ipc_logic_shm_split_keeps(0x1000U, 0x1000U) == 1U, "the left piece keeps the mark");

	/* A piece that starts later loses it. */
	test_expect(ipc_logic_shm_split_keeps(0x1000U, 0x3000U) == 0U, "the right piece loses the mark");
}
