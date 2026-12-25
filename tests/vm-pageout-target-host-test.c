/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs one pass of the page-out worker on the host.
 *
 * pageout_pass() and vm_free_pages_exact() are cut out of
 * src/kern/vm/pageout.c by tests/vm-pageout-target-host-test.sh and included
 * as they are built ("pass.inc" in the include path); the frame floor comes
 * from src/kern/vm/phys.c.  What the pass calls outside them is replaced: the
 * reclaim of one page frees 100 pages, the HAL reports the free memory, and
 * the locks and the wake of the waiters are counted.
 *
 * It checks that a worker made before the commit books start, which has run
 * a pass with the old reserve, reclaims to the new high mark (three times the
 * frame floor the books publish) in the pass after they start; that a pass
 * reclaims nothing when the free memory is at the mark; that a pass stops
 * with the answer 1 when nothing more can be reclaimed; and that the waiters
 * are woken as it goes.
 *
 * Build and run through tests/vm-pageout-target-host-test.sh.  The last line is
 * "vm-pageout-target-host-test: PASS".
 */

#include "kern/vm-phys.h"
#include "kern/atomic.h"
#include "kern/lock.h"
#include "kern/waitq.h"
#include "vm-commit-logic.h"
#include <hal/hal.h>
#include <stddef.h>
#include <stdint.h>

#include <stdio.h>
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

#define PAGE_SIZE	4096U

/* What the pass uses of the rest of the page-out file. */
static struct spinlock pageout_lock;
static struct wait_queue free_waitq;
static size_t free_snapshot_pages;
static size_t free_snapshot_taken;

/* What the stubs say and count. */
static uint64_t stub_free_pages;
static unsigned stub_reclaims;
static unsigned stub_reclaim_budget;
static unsigned stub_wakes;

static int vm_reclaim_one(void *avoid);
static size_t vm_free_pages_exact(void);
static int pageout_pass(void);

#include "pass.inc"

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

void
hal_get_memstat(
	struct hal_memstat *stat)
{
	stat->physical_total = (size_t)262144U * PAGE_SIZE;
	stat->physical_free = (size_t)stub_free_pages * PAGE_SIZE;
}

/* Reclaims one page, which frees 100 pages, until the budget is spent. */
static int
vm_reclaim_one(
	void *avoid)
{
	(void)avoid;
	if (stub_reclaim_budget == 0)
		return 1;
	stub_reclaim_budget--;
	stub_reclaims++;
	stub_free_pages += 100;
	return 0;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
	stub_wakes++;
}

#include "../src/kern/vm/phys.c"
#include "../src/kern/vm/vm-commit-logic.c"

int
vm_commit_pin(
	enum vm_commit_pin_kind kind,
	size_t pages)
{
	(void)kind;
	(void)pages;
	return 0;
}

void
vm_commit_unpin(
	enum vm_commit_pin_kind kind,
	size_t pages)
{
	(void)kind;
	(void)pages;
}

/*
 * The statistics, the clock and the log that phys.c uses to report a refused
 * kernel allocation.  The pass refuses none; they are here for the link.
 */
void
vm_commit_get_stats(
	struct vm_commit_stats *output)
{
	(void)output;
}

uint64_t
clock_ticks(void)
{
	return 0;
}

uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

int
kern_log_write_unblocked(
	const char *bytes,
	size_t length)
{
	(void)bytes;
	(void)length;
	return 0;
}

bool
hal_irq_disable(void)
{
	return true;
}

void
hal_irq_enable(void)
{
}

bool
kern_in_interrupt(void)
{
	return false;
}

struct thread *
thread_current(void)
{
	return NULL;
}

/* Starts a pass with the given free pages and a budget of reclaims. */
static void
begin(
	uint64_t free_pages,
	unsigned budget)
{
	stub_free_pages = free_pages;
	stub_reclaim_budget = budget;
	stub_reclaims = 0;
	stub_wakes = 0;
}

int
main(void)
{
	int failed;

	/*
	 * A worker made before the books start works to the old reserve: a 512th
	 * of 262144 pages is 512, three times that 1536.  From 1000 free it
	 * reclaims 6 times (1600).
	 */
	vm_phys_floor_frame_set(0);
	begin(1000, 100);
	failed = pageout_pass();
	CHECK(failed == 0);
	CHECK(stub_reclaims == 6);

	/* At the mark it reclaims nothing. */
	begin(1536, 100);
	failed = pageout_pass();
	CHECK(failed == 0);
	CHECK(stub_reclaims == 0);

	/*
	 * The books start and publish the frame floor 1200; the same worker's next
	 * pass works to three times that, 3600, and from 1600 free reclaims 20
	 * times.
	 */
	vm_phys_floor_frame_set(1200);
	begin(1600, 100);
	failed = pageout_pass();
	CHECK(failed == 0);
	CHECK(stub_reclaims == 20);
	CHECK(stub_free_pages == 3600);

	/* The waiters are woken after every 16 reclaims: once in 20. */
	CHECK(stub_wakes == 1);

	/* A pass that cannot reclaim more stops and says so. */
	begin(1600, 3);
	failed = pageout_pass();
	CHECK(failed == 1);
	CHECK(stub_reclaims == 3);

	/* The floor withdrawn, the old reserve is the mark again. */
	vm_phys_floor_frame_set(0);
	begin(1600, 100);
	failed = pageout_pass();
	CHECK(failed == 0);
	CHECK(stub_reclaims == 0);

	printf("vm-pageout-target-host-test: PASS\n");
	return 0;
}
