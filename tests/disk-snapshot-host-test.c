/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for disk_snapshot() (cut from src/kern/block/disk.c):
 * verifies single-lock acquisition, reference counting, and overflow
 * truncation when more live disks exist than the caller's array capacity.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct refcount {
	unsigned value;
};

struct disk {
	struct disk *d_next;
	struct refcount d_refs;
};

static struct disk *disk_head;
static unsigned lock_acquires;
static unsigned lock_releases;
static int lock_held;
static unsigned failures;

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			fprintf(stderr, "FAIL %s:%d: %s\n",		\
			    __FILE__, __LINE__, #condition);		\
			failures++;					\
		}							\
	} while (0)

static bool
disk_lock(
	void)
{
	CHECK(!lock_held);
	lock_held = 1;
	lock_acquires++;
	return true;
}

static void
disk_unlock(
	bool enabled)
{
	CHECK(enabled);
	CHECK(lock_held);
	lock_held = 0;
	lock_releases++;
}

static void
refcount_get(
	struct refcount *ref)
{
	CHECK(lock_held);
	ref->value++;
}

#include "disk-snapshot.inc"

int
main(
	void)
{
	struct disk d[5];
	struct disk *out[5];
	unsigned count;
	unsigned i;

	memset(d, 0, sizeof(d));
	for (i = 0; i < 4U; i++)
		d[i].d_next = &d[i + 1U];

	/* Empty registry returns 0 under one lock hold. */
	disk_head = NULL;
	lock_acquires = 0;
	lock_releases = 0;
	count = disk_snapshot(out, 5U);
	CHECK(count == 0U);
	CHECK(lock_acquires == 1U && lock_releases == 1U);

	/* NULL out or zero capacity returns 0 without taking the lock. */
	disk_head = &d[0];
	lock_acquires = 0;
	lock_releases = 0;
	CHECK(disk_snapshot(NULL, 5U) == 0U);
	CHECK(disk_snapshot(out, 0U) == 0U);
	CHECK(lock_acquires == 0U && lock_releases == 0U);

	/* Full snapshot collects all 5 disks in order under a single lock hold. */
	count = disk_snapshot(out, 5U);
	CHECK(count == 5U);
	CHECK(lock_acquires == 1U && lock_releases == 1U);
	for (i = 0; i < 5U; i++) {
		CHECK(out[i] == &d[i]);
		CHECK(d[i].d_refs.value == 1U);
	}

	/* Overflow: capacity 3 references only the first 3 disks, leaving d[3..4] untouched. */
	for (i = 0; i < 5U; i++)
		d[i].d_refs.value = 0U;
	lock_acquires = 0;
	lock_releases = 0;
	count = disk_snapshot(out, 3U);
	CHECK(count == 3U);
	CHECK(lock_acquires == 1U && lock_releases == 1U);
	for (i = 0; i < 3U; i++) {
		CHECK(out[i] == &d[i]);
		CHECK(d[i].d_refs.value == 1U);
	}
	CHECK(d[3].d_refs.value == 0U);
	CHECK(d[4].d_refs.value == 0U);

	if (failures != 0U) {
		printf("disk-snapshot-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	printf("disk-snapshot-host-test: PASS\n");
	return 0;
}
