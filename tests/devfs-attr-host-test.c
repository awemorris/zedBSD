/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the device attribute records in src/kern/dev/devfs-attr.c.
 *
 * Every device that chown or chmod changed has its own record, however many
 * there are, and the allocator failing leaves no record behind.  The kernel
 * primitives are stubbed in one thread.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/devfs-attr-host-test.c -o <out> && <out>
 *
 * -DDEVFS_ATTR_TEST_SOURCE=\"path\" tests another copy of devfs-attr.c
 * (mutations).  A relative path is read from the directory of this file.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/errno.h>
#include <uapi/types.h>

/* Host stubs for the kernel headers used by src/kern/dev/devfs-attr.c. */
#define KERN_KERN_KMEM_H
#define KERN_KERN_LOCK_H

#define LOCK_RANK_DEVICE 0

struct spinlock {
	struct {
		int held;
	} state;
	int rank;
	const char *name;
	int a;
	int b;
};

/* The lock must be taken and released in pairs, and never around an allocation. */
static int lock_depth;
static int allocation_under_lock;

static unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	lock->state.held = 1;
	lock_depth++;
	return 0;
}

static void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	(void)irq;
	lock->state.held = 0;
	lock_depth--;
}

/* The allocator stub counts what it hands out and can be made to fail. */
static int allocations;
static int frees;
static int fail_allocations;

/* Runs inside the next allocation, as another thread would between its steps. */
static void (*allocation_hook)(void);

static void *
kern_calloc(size_t count, size_t size)
{
	void (*hook)(void);

	if (lock_depth != 0)
		allocation_under_lock = 1;

	hook = allocation_hook;
	if (hook != NULL) {
		allocation_hook = NULL;
		hook();
	}

	if (fail_allocations)
		return NULL;

	allocations++;
	return calloc(count, size);
}

static void
kern_free(void *pointer)
{
	if (pointer != NULL)
		frees++;
	free(pointer);
}

#ifndef DEVFS_ATTR_TEST_SOURCE
#define DEVFS_ATTR_TEST_SOURCE "../src/kern/dev/devfs-attr.c"
#endif
#include DEVFS_ATTR_TEST_SOURCE

static int failures;

static void
check(int condition, const char *what)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* A device the kernel has never changed has no record. */
static void
test_empty_lookup(void)
{
	struct devfs_attr attr;
	int found;

	attr.uid = 7;
	attr.gid = 8;
	attr.mode = 9;
	found = devfs_attr_lookup(0x00010003U, &attr);
	check(found == 0, "an empty table has no record");
	check(attr.uid == 7 && attr.gid == 8 && attr.mode == 9,
	    "a failed lookup leaves the output alone");
}

/* A change of one field keeps the other two as they were. */
static void
test_partial_update(void)
{
	struct devfs_attr initial;
	struct devfs_attr result;
	struct devfs_attr attr;
	uid_t uid;
	int error;
	int found;

	initial.uid = 0;
	initial.gid = 5;
	initial.mode = 0666;
	uid = 1000;

	error = devfs_attr_update(0x00020001U, &initial, &uid, NULL, NULL,
	    &result);
	check(error == 0, "a first update succeeds");
	check(result.uid == 1000, "the new owner is reported");
	check(result.gid == 5, "the group stays as the node showed");
	check(result.mode == 0666, "the mode stays as the node showed");

	found = devfs_attr_lookup(0x00020001U, &attr);
	check(found == 1, "the update made a record");
	check(attr.uid == 1000 && attr.gid == 5 && attr.mode == 0666,
	    "the record holds the result");
}

/* Only the permission bits of a mode are kept. */
static void
test_mode_mask(void)
{
	struct devfs_attr initial;
	struct devfs_attr result;
	mode_t mode;
	int error;

	/* The file type bits of the node's mode are dropped from initial. */
	initial.uid = 0;
	initial.gid = 0;
	initial.mode = 020000U | 0644U;

	error = devfs_attr_update(0x00020002U, &initial, NULL, NULL, NULL,
	    &result);
	check(error == 0, "an update with nothing to change succeeds");
	check(result.mode == 0644, "the file type bits of initial are dropped");

	/* The file type bits of a requested mode are dropped too. */
	mode = 0100000U | 04755U;
	error = devfs_attr_update(0x00020002U, &initial, NULL, NULL, &mode,
	    &result);
	check(error == 0, "a mode change succeeds");
	check(result.mode == 04755, "the upper bits of a mode are dropped");
}

/* Far more than 32 devices can each have a record of their own. */
static void
test_many_devices(void)
{
	struct devfs_attr initial;
	struct devfs_attr result;
	struct devfs_attr attr;
	uid_t uid;
	gid_t gid;
	mode_t mode;
	unsigned index;
	int error;
	int found;

	initial.uid = 0;
	initial.gid = 0;
	initial.mode = 0666;

	/* Gives each of 100 devices its own owner, group and mode. */
	for (index = 0; index < 100; index++) {
		uid = 1000 + index;
		gid = 2000 + index;
		mode = 0600 + (index & 077);
		error = devfs_attr_update(0x00400000U + index, &initial, &uid,
		    &gid, &mode, &result);
		check(error == 0, "each of 100 devices can be recorded");
	}

	/* Reads every record back and finds its own values. */
	for (index = 0; index < 100; index++) {
		found = devfs_attr_lookup(0x00400000U + index, &attr);
		check(found == 1, "each of 100 records is found");
		check(attr.uid == 1000 + index, "the owner is the device's own");
		check(attr.gid == 2000 + index, "the group is the device's own");
		check(attr.mode == 0600 + (index & 077),
		    "the mode is the device's own");
	}
}

/* Changing a device again does not allocate again. */
static void
test_update_reuses_record(void)
{
	struct devfs_attr initial;
	struct devfs_attr result;
	uid_t uid;
	int before;
	int error;

	initial.uid = 0;
	initial.gid = 0;
	initial.mode = 0666;

	uid = 1;
	error = devfs_attr_update(0x00500000U, &initial, &uid, NULL, NULL,
	    &result);
	check(error == 0, "the first update succeeds");

	before = allocations;
	uid = 2;
	error = devfs_attr_update(0x00500000U, &initial, &uid, NULL, NULL,
	    &result);
	check(error == 0, "a repeated update succeeds");
	check(allocations == before, "a repeated update allocates nothing");
	check(result.uid == 2, "a repeated update changes the record");
}

/* An allocation failure reports ENOMEM and leaves nothing behind. */
static void
test_allocation_failure(void)
{
	struct devfs_attr initial;
	struct devfs_attr result;
	struct devfs_attr attr;
	uid_t uid;
	int error;
	int found;

	initial.uid = 0;
	initial.gid = 0;
	initial.mode = 0666;
	uid = 42;

	fail_allocations = 1;
	error = devfs_attr_update(0x00600000U, &initial, &uid, NULL, NULL,
	    &result);
	fail_allocations = 0;

	check(error == ENOMEM, "a failed allocation is ENOMEM");
	check(lock_depth == 0, "the lock is released after the failure");

	found = devfs_attr_lookup(0x00600000U, &attr);
	check(found == 0, "a failed update leaves no record");
}

/* Another thread records the same device while this one allocates. */
static void
rival_update(void)
{
	struct devfs_attr initial;
	uid_t uid;

	initial.uid = 0;
	initial.gid = 0;
	initial.mode = 0666;
	uid = 77;
	devfs_attr_update(0x00700000U, &initial, &uid, NULL, NULL, NULL);
}

/* A record made by another thread meanwhile is changed and the spare freed. */
static void
test_rival_record(void)
{
	struct devfs_attr initial;
	struct devfs_attr result;
	struct devfs_attr attr;
	gid_t gid;
	int freed_before;
	int error;
	int found;

	initial.uid = 0;
	initial.gid = 0;
	initial.mode = 0666;
	gid = 88;
	freed_before = frees;

	allocation_hook = rival_update;
	error = devfs_attr_update(0x00700000U, &initial, NULL, &gid, NULL,
	    &result);
	check(error == 0, "the update beside a rival succeeds");
	check(result.uid == 77, "the rival's owner is kept");
	check(result.gid == 88, "this thread's group is added");
	check(frees == freed_before + 1, "the spare record is freed");

	found = devfs_attr_lookup(0x00700000U, &attr);
	check(found == 1, "the device has its record");
	check(attr.uid == 77 && attr.gid == 88, "there is one record, with both");
}

int
main(void)
{
	test_empty_lookup();
	test_partial_update();
	test_mode_mask();
	test_many_devices();
	test_update_reuses_record();
	test_allocation_failure();
	test_rival_record();

	check(lock_depth == 0, "every lock is released");
	check(allocation_under_lock == 0, "no allocation happens under the lock");

	/* Only the spare of the rival case is freed; records live on. */
	check(frees == 1, "only the spare record is freed");

	if (failures != 0) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}

	printf("PASS devfs-attr-host-test\n");
	return 0;
}
