/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs kern_root_mounted() and kern_root_wait() of src/kern/vfs/mount.c on
 * the host.
 *
 * The two functions are cut out of mount.c (tests/root-wait-host-test.sh
 * passes the cut file in ROOT_TEST_SOURCE) and compiled as they are.  The
 * clock, the sleep, the current thread and the root mount are stubs.  The
 * stub clock counts 4 ticks to a millisecond, so a wait step of 10 ms is 40
 * ticks; a sleep moves the clock to the tick it was asked to wake at, as a
 * sleep that ends on its deadline does.  The root becomes live when the
 * clock reaches a tick the case chooses.
 *
 * Each case states its expected sleeps and looks from the contract in
 * kern/vfs.h: a look at the root, a sleep of one step (never past the
 * deadline), and a look again, until the root is live or the deadline has
 * come; a deadline that has come, 0 included, allows the one look only.
 *
 * Build and run: sh tests/root-wait-host-test.sh
 * The last line is "root-wait-host-test: PASS".
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kern/clock.h"
#include "kern/mount.h"
#include "kern/sched.h"
#include "kern/thread.h"
#include "kern/vfs.h"
#include <uapi/errno.h>

#ifndef ROOT_TEST_SOURCE
#error ROOT_TEST_SOURCE names the extracted part of mount.c
#endif

/* The stub clock's rate. */
#define TICKS_PER_MS 4U

static uint64_t stub_now;
static uint64_t root_live_at;
static int root_ever;
static struct thread stub_thread;
static struct thread *stub_current;
static struct mount stub_mount;

static unsigned looks;
static unsigned releases;
static unsigned sleeps;
static uint64_t wake_ticks[16];

uint64_t
clock_ticks(void)
{
	return stub_now;
}

uint64_t
kern_ms_to_ticks(uint64_t milliseconds)
{
	return milliseconds * TICKS_PER_MS;
}

struct thread *
thread_current(void)
{
	return stub_current;
}

void
sched_sleep(uint64_t timeout_tick)
{
	if (sleeps < 16U)
		wake_ticks[sleeps] = timeout_tick;
	sleeps++;

	/* A sleep with no deadline would wait for ever; no case may make one. */
	if (timeout_tick == 0U) {
		fprintf(stderr, "FAIL: sleep with deadline 0\n");
		exit(2);
	}
	if (sleeps > 100U) {
		fprintf(stderr, "FAIL: wait does not end\n");
		exit(2);
	}
	stub_now = timeout_tick;
}

struct mount *
mount_root_get_ref(void)
{
	looks++;
	if (root_ever && (int64_t)(stub_now - root_live_at) >= 0)
		return &stub_mount;
	return NULL;
}

void
mount_release(struct mount *mount)
{
	(void)mount;
	releases++;
}

#include ROOT_TEST_SOURCE

static int failures;

static void
check(int condition, const char *what)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* Starts a case: the clock at now, a sleeping thread, and a root that never comes. */
static void
reset(uint64_t now)
{
	stub_now = now;
	root_ever = 0;
	root_live_at = 0;
	memset(&stub_thread, 0, sizeof(stub_thread));
	stub_current = &stub_thread;
	looks = 0;
	releases = 0;
	sleeps = 0;
	memset(wake_ticks, 0, sizeof(wake_ticks));
}

/* The mounted check gives its reference back and answers 1 or 0. */
static void
test_mounted(void)
{
	reset(1000);
	check(kern_root_mounted() == 0, "no root is 0");
	check(looks == 1 && releases == 0, "no root holds no reference");
	root_ever = 1;
	check(kern_root_mounted() == 1, "a live root is 1");
	check(releases == 1, "the reference is given back");
}

/* A root that is there answers at once, whatever the deadline. */
static void
test_present(void)
{
	reset(1000);
	root_ever = 1;
	check(kern_root_wait(0) == 0, "a live root with deadline 0 is 0");
	check(kern_root_wait(1) == 0, "a live root with a past deadline is 0");
	check(kern_root_wait(5000) == 0, "a live root with a future deadline is 0");
	check(sleeps == 0, "a live root never sleeps");
	check(looks == 3 && releases == 3, "one look each, each given back");
}

/* A deadline that has come allows one look and no sleep. */
static void
test_passed_deadline(void)
{
	reset(1000);
	check(kern_root_wait(0) == ETIMEDOUT, "deadline 0 is ETIMEDOUT");
	check(looks == 1 && sleeps == 0, "deadline 0 is one look, no sleep");

	reset(1000);
	check(kern_root_wait(500) == ETIMEDOUT, "a past deadline is ETIMEDOUT");
	check(looks == 1 && sleeps == 0, "a past deadline is one look, no sleep");

	reset(1000);
	check(kern_root_wait(1000) == ETIMEDOUT, "a deadline of now is ETIMEDOUT");
	check(looks == 1 && sleeps == 0, "a deadline of now is one look, no sleep");
}

/* A root that comes while waiting ends the wait on the first look that sees it. */
static void
test_root_arrives(void)
{
	/*
	 * Now 1000, step 40 ticks, root live at 1100: looks at 1000, 1040,
	 * 1080 see nothing, each followed by a sleep to the next step (1040,
	 * 1080, 1120); the look at 1120 sees it.
	 */
	reset(1000);
	root_ever = 1;
	root_live_at = 1100;
	check(kern_root_wait(2000) == 0, "a root that arrives ends the wait with 0");
	check(sleeps == 3, "three sleeps until the look at 1120");
	check(wake_ticks[0] == 1040 && wake_ticks[1] == 1080 && wake_ticks[2] == 1120, "each sleep is one step on");
	check(looks == 4, "four looks");
	check(releases == 1, "the one reference is given back");
}

/* A root that never comes ends the wait at the deadline, never sleeping past it. */
static void
test_deadline_reached(void)
{
	/*
	 * Now 1000, deadline 1100, step 40: sleeps to 1040 and 1080, then the
	 * step would be 1120, past the deadline, so it is cut to 1100; the
	 * look at 1100 finds the deadline come.
	 */
	reset(1000);
	check(kern_root_wait(1100) == ETIMEDOUT, "no root by the deadline is ETIMEDOUT");
	check(sleeps == 3, "three sleeps");
	check(wake_ticks[0] == 1040 && wake_ticks[1] == 1080 && wake_ticks[2] == 1100, "the last sleep stops at the deadline");
	check(looks == 4, "four looks");
	check(stub_now == 1100, "the wait ends at the deadline, not after it");
}

/* The idle thread, and a boot without a thread, look once and never sleep. */
static void
test_no_sleep_contexts(void)
{
	reset(1000);
	stub_thread.flags = THREAD_FLAG_IDLE;
	check(kern_root_wait(5000) == ETIMEDOUT, "idle with no root is ETIMEDOUT");
	check(looks == 1 && sleeps == 0, "idle looks once and never sleeps");

	reset(1000);
	stub_current = NULL;
	check(kern_root_wait(5000) == ETIMEDOUT, "no thread with no root is ETIMEDOUT");
	check(looks == 1 && sleeps == 0, "no thread looks once and never sleeps");

	/* A root that is there is still found in those contexts. */
	reset(1000);
	root_ever = 1;
	stub_thread.flags = THREAD_FLAG_IDLE;
	check(kern_root_wait(5000) == 0, "idle with a root is 0");
	stub_current = NULL;
	check(kern_root_wait(5000) == 0, "no thread with a root is 0");
}

/* A deadline past the end of the tick counter's range is still compared in order. */
static void
test_wrap(void)
{
	/*
	 * Now is 50 below the largest tick, the deadline 49 after the wrap, so
	 * 100 ticks away.  Steps of 40: wake at max-10 (50 + 40 = 90 below
	 * wrap... computed as now + 40), then at 29, then the third step
	 * would be 69, past 49, and is cut to 49.
	 */
	reset(UINT64_MAX - 50U);
	check(kern_root_wait(49) == ETIMEDOUT, "a wrapped deadline times out");
	check(sleeps == 3, "three sleeps across the wrap");
	check(wake_ticks[0] == UINT64_MAX - 10U, "the first step is before the wrap");
	check(wake_ticks[1] == 29, "the second step is after the wrap");
	check(wake_ticks[2] == 49, "the third step is cut to the deadline");
}

int
main(void)
{
	test_mounted();
	test_present();
	test_passed_deadline();
	test_root_arrives();
	test_deadline_reached();
	test_no_sleep_contexts();
	test_wrap();

	if (failures != 0) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}

	printf("root-wait-host-test: PASS\n");
	return 0;
}
