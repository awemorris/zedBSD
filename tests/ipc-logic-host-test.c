/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the System V interprocess-communication decisions on the host.
 *
 * It checks the permission rule (the first matching class decides and the
 * superuser always passes), the choice a get makes between finding and
 * creating, the identifier arithmetic of a table slot, the all-or-nothing
 * trial of a semaphore operation list, and the adjustments of an undo.
 * Every expected value is derived by hand from the interface rules.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -Iinclude src/kern/ipc/ipc-logic.c \
 *      tests/ipc-logic-host-test.c -o build/tmp/ipc-logic-host-test
 *   build/tmp/ipc-logic-host-test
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
static void test_mode(void);
static void test_access(void);
static void test_get_action(void);
static void test_identifier(void);
static void test_sem_try(void);
static void test_semadj(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_mode();
	test_access();
	test_get_action();
	test_identifier();
	test_sem_try();
	test_semadj();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("ipc-logic-host-test: FAIL %u/%u\n", test_failures, test_total);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("ipc-logic-host-test: PASS %u\n", test_total);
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

	/* A check that holds needs no report. */
	if (condition)
		return;

	/* Names the failed check. */
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* Checks the mode-bit rule: one class decides, the superuser passes. */
static void
test_mode(
	void)
{
	unsigned both;

	/* The owner bits of 0640 grant read and write. */
	both = IPC_LOGIC_READ | IPC_LOGIC_WRITE;
	test_expect(ipc_logic_mode_allows(0640U, 1U, 1U, 0U, both) == 1U,
	    "owner bits of 0640 grant read and write");

	/* A matching owner never falls through to the group bits. */
	test_expect(ipc_logic_mode_allows(0040U, 1U, 1U, 0U, IPC_LOGIC_READ) == 0U,
	    "an owner with empty owner bits is refused despite the group bits");

	/* A matching group never falls through to the other bits. */
	test_expect(ipc_logic_mode_allows(0004U, 0U, 1U, 0U, IPC_LOGIC_READ) == 0U,
	    "a group member with empty group bits is refused despite the other bits");

	/* The superuser passes with no bits at all. */
	test_expect(ipc_logic_mode_allows(0000U, 0U, 0U, 1U, both) == 1U,
	    "the superuser passes an empty mode");

	/* A stranger uses the other bits. */
	test_expect(ipc_logic_mode_allows(0004U, 0U, 0U, 0U, IPC_LOGIC_READ) == 1U,
	    "a stranger reads with the other read bit");
	test_expect(ipc_logic_mode_allows(0004U, 0U, 0U, 0U, IPC_LOGIC_WRITE) == 0U,
	    "a stranger cannot write with only the other read bit");
}

/* Checks the identity matching of a System V permission. */
static void
test_access(
	void)
{
	struct kern_sysv_perm perm;

	/* An object owned by 5/7 and created by 6/8 that only the group may write. */
	perm.uid = 5U;
	perm.gid = 7U;
	perm.cuid = 6U;
	perm.cgid = 8U;
	perm.mode = 0060U;
	perm.key = 0;
	perm.seq = 1U;
	perm.reserved = 0U;

	/* The creator's group matches through the creator group ID. */
	test_expect(ipc_logic_sysv_access(&perm, 9U, 8U, 0U, IPC_LOGIC_WRITE) == 0,
	    "the creator's group may write through its group bits");

	/* The creator user matches as the owner, whose bits are empty. */
	test_expect(ipc_logic_sysv_access(&perm, 6U, 8U, 0U, IPC_LOGIC_READ) == EACCES,
	    "the creator user is judged by the owner bits alone");

	/* Another user in no group falls to the other bits, which are empty. */
	test_expect(ipc_logic_sysv_access(&perm, 9U, 9U, 0U, IPC_LOGIC_READ) == EACCES,
	    "a stranger is refused by the empty other bits");

	/* The superuser passes. */
	test_expect(ipc_logic_sysv_access(&perm, 9U, 9U, 1U, IPC_LOGIC_WRITE) == 0,
	    "the superuser passes");
}

/* Checks what a get does with a key. */
static void
test_get_action(
	void)
{
	unsigned create;
	int error;

	/* Exclusive creation of an existing key fails. */
	create = 7U;
	error = ipc_logic_get_action(1U, 42, KERN_IPC_CREAT | KERN_IPC_EXCL, &create);
	test_expect(error == EEXIST, "create-exclusive finds an existing key: EEXIST");

	/* A missing key without creation fails. */
	create = 7U;
	error = ipc_logic_get_action(0U, 42, 0U, &create);
	test_expect(error == ENOENT, "a missing key without create: ENOENT");

	/* The private key always makes a new object. */
	create = 7U;
	error = ipc_logic_get_action(1U, KERN_IPC_PRIVATE, 0U, &create);
	test_expect(error == 0, "the private key succeeds");
	test_expect(create == 1U, "the private key makes a new object");

	/* An existing key with plain creation is used as it is. */
	create = 7U;
	error = ipc_logic_get_action(1U, 42, KERN_IPC_CREAT, &create);
	test_expect(error == 0, "an existing key with create succeeds");
	test_expect(create == 0U, "an existing key with create is used, not remade");

	/* A missing key with creation makes a new object. */
	create = 7U;
	error = ipc_logic_get_action(0U, 42, KERN_IPC_CREAT, &create);
	test_expect(error == 0, "a missing key with create succeeds");
	test_expect(create == 1U, "a missing key with create makes a new object");
}

/* Checks the identifier arithmetic. */
static void
test_identifier(
	void)
{
	uint32_t slot;
	uint32_t generation;
	uint32_t last;
	int id;
	int error;

	/* Slot 3 in generation 1 of 128 slots is 1 * 128 + 3. */
	id = ipc_logic_id_make(3U, 1U, 128U);
	test_expect(id == 131, "slot 3 generation 1 makes 131");
	error = ipc_logic_id_split(131, 128U, &slot, &generation);
	test_expect(error == 0, "131 splits");
	test_expect(slot == 3U, "131 is slot 3");
	test_expect(generation == 1U, "131 is generation 1");

	/* A number with no generation, zero, and a negative are refused. */
	error = ipc_logic_id_split(5, 128U, &slot, &generation);
	test_expect(error == EINVAL, "5 has generation 0: EINVAL");
	error = ipc_logic_id_split(0, 128U, &slot, &generation);
	test_expect(error == EINVAL, "0 is not an identifier");
	error = ipc_logic_id_split(-1, 128U, &slot, &generation);
	test_expect(error == EINVAL, "-1 is not an identifier");

	/* The generation wraps before the largest identifier overflows. */
	last = (uint32_t)INT32_MAX / 128U;
	test_expect(ipc_logic_generation_next(last, 128U) == 1U,
	    "the generation at the limit wraps to 1");
	test_expect(ipc_logic_generation_next(1U, 128U) == 2U,
	    "the generation after 1 is 2");
	id = ipc_logic_id_make(127U, last, 128U);
	test_expect(id > 0 && id <= INT32_MAX, "the largest identifier stays positive");
}

/* Checks the all-or-nothing trial of a semaphore operation list. */
static void
test_sem_try(
	void)
{
	uint16_t values[2];
	struct kern_sembuf sops[2];
	uint32_t blocked;
	int error;

	/* A decrease then a zero wait both apply in order. */
	values[0] = 1U;
	values[1] = 0U;
	sops[0].num = 0U;
	sops[0].op = -1;
	sops[0].flg = 0;
	sops[1].num = 1U;
	sops[1].op = 0;
	sops[1].flg = 0;
	error = ipc_logic_sem_try(values, 2U, sops, 2U, &blocked);
	test_expect(error == 0, "decrease then zero-wait applies");
	test_expect(values[0] == 0U && values[1] == 0U, "the trial copy holds 0 and 0");

	/* A decrease below zero must wait. */
	values[0] = 0U;
	sops[0].num = 0U;
	sops[0].op = -1;
	blocked = 99U;
	error = ipc_logic_sem_try(values, 1U, sops, 1U, &blocked);
	test_expect(error == EAGAIN, "a decrease below zero waits");
	test_expect(blocked == 0U, "the first operation is the one that waits");

	/* The second of two decreases is the one that waits. */
	values[0] = 1U;
	sops[0].num = 0U;
	sops[0].op = -1;
	sops[1].num = 0U;
	sops[1].op = -1;
	blocked = 99U;
	error = ipc_logic_sem_try(values, 1U, sops, 2U, &blocked);
	test_expect(error == EAGAIN, "two decreases of one unit wait");
	test_expect(blocked == 1U, "the second decrease is the one that waits");

	/* A semaphore number past the set is out of range. */
	values[0] = 0U;
	sops[0].num = 1U;
	sops[0].op = 1;
	error = ipc_logic_sem_try(values, 1U, sops, 1U, &blocked);
	test_expect(error == EFBIG, "a number past the set: EFBIG");

	/* An increase past the maximum value is out of range. */
	values[0] = 32767U;
	sops[0].num = 0U;
	sops[0].op = 1;
	error = ipc_logic_sem_try(values, 1U, sops, 1U, &blocked);
	test_expect(error == ERANGE, "an increase past 32767: ERANGE");

	/* A zero wait on a nonzero value waits. */
	values[0] = 5U;
	sops[0].num = 0U;
	sops[0].op = 0;
	blocked = 99U;
	error = ipc_logic_sem_try(values, 1U, sops, 1U, &blocked);
	test_expect(error == EAGAIN, "a zero wait on 5 waits");
	test_expect(blocked == 0U, "the zero wait is the one that waits");
}

/* Checks the undo adjustments. */
static void
test_semadj(
	void)
{
	int32_t next;
	int error;

	/* Undoing a decrease of 3 from nothing recorded adds 3 back. */
	error = ipc_logic_semadj_next(0, -3, &next);
	test_expect(error == 0, "adjustment after -3 succeeds");
	test_expect(next == 3, "adjustment after -3 from 0 is 3");

	/* An adjustment past the maximum either way is out of range. */
	error = ipc_logic_semadj_next(32767, -1, &next);
	test_expect(error == ERANGE, "adjustment past +32767: ERANGE");
	error = ipc_logic_semadj_next(-32767, 1, &next);
	test_expect(error == ERANGE, "adjustment past -32767: ERANGE");

	/* An adjustment is applied clamped to the range of a semaphore. */
	test_expect(ipc_logic_semadj_apply(2U, -5) == 0U, "2 adjusted by -5 clamps to 0");
	test_expect(ipc_logic_semadj_apply(32760U, 100) == 32767U, "32760 adjusted by 100 clamps to 32767");
	test_expect(ipc_logic_semadj_apply(4U, 3) == 7U, "4 adjusted by 3 is 7");
}
