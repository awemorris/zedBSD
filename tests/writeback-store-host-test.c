/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the accounting of stores through a mapping on the host.
 *
 * The kernel source src/kern/block/writeback.c is included as it is.  One
 * device with a live writer and one mount it serves are laid out by hand,
 * and the clock, the wait and the writer's progress are stubs: every sleep
 * moves the clock to its deadline and may clean pages or deliver a signal.
 *
 * The page cache's target is 256 MiB, so a device may hold 32 MiB dirty and
 * a storing thread is held back from 24 MiB on.
 *
 * Build and run it with tests/writeback-store-host-test.sh.  The last line
 * of a run that passes is "writeback-store-host-test: PASS".
 */

#include "../src/kern/block/writeback.c"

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

/* What one device may hold dirty here, and from where a storing thread waits. */
#define TEST_DEVICE_HIGH	(32U * 1024U * 1024U)
#define TEST_HOLD_FROM		(24U * 1024U * 1024U)

/* The one disk, the mount the writer serves, and one it does not. */
static struct disk leaf;
static struct mount served;
static struct mount unserved;

/*
 * The clock in milliseconds, the sleeps so far, the wakes of the writer, the
 * bytes each sleep lets the writer clean, and the sleep a signal ends (0 for
 * none).
 */
static uint64_t now = 1;
static unsigned sleeps;
static unsigned wakes;
static uint64_t clean_per_sleep;
static unsigned signal_at;

static void setup(void);
static void fill(uint64_t bytes);
static void test_charge(void);
static void test_uncounted(void);
static void test_room(void);
static void test_hold(void);
static void test_hold_ends(void);
static void test_ticket_wait(void);

/*
 * Runs every test in one process, each from an empty budget.
 */
int
main(
	void)
{
	setup();

	test_charge();
	test_uncounted();
	test_room();
	test_hold();
	test_hold_ends();
	test_ticket_wait();

	/* Succeeded. */
	printf("writeback-store-host-test: PASS\n");
	return 0;
}

/* Lays out a live writer with its device and the mount it serves. */
static void
setup(void)
{
	refcount_init(&leaf.d_refs, 1);
	CHECK(writeback_budget_attach(&workers[0].budget, &leaf) == 0);
	workers[0].leaf = &leaf;
	workers[0].state = WB_LIVE;
	policies[0].mount = &served;
	policies[0].worker = &workers[0];
	atomic_store_release(&policy_initialized, 2);
}

/* Makes the device hold exactly this much dirty. */
static void
fill(
	uint64_t bytes)
{
	/* Empties it first. */
	if (workers[0].budget.dirty != 0)
		writeback_budget_clean(&workers[0].budget, workers[0].budget.dirty);
	if (bytes != 0)
		CHECK(writeback_store_charge(&served, bytes) == &workers[0].budget);

	/* Starts the counters over. */
	workers[0].requested = 0;
	clean_per_sleep = 0;
	signal_at = 0;
	sleeps = 0;
	wakes = 0;
}

/* A charge is counted for the device and for all, past the limits too. */
static void
test_charge(void)
{
	struct writeback_budget_stats stats;

	/* One page. */
	fill(0);
	CHECK(writeback_store_charge(&served, KERN_PAGE_SIZE) == &workers[0].budget);
	writeback_budget_snapshot(&stats);
	CHECK(stats.dirty == KERN_PAGE_SIZE);
	CHECK(workers[0].budget.dirty == KERN_PAGE_SIZE);

	/* A full device does not refuse a store. */
	fill(TEST_DEVICE_HIGH);
	CHECK(writeback_store_charge(&served, KERN_PAGE_SIZE) == &workers[0].budget);
	CHECK(workers[0].budget.dirty == TEST_DEVICE_HIGH + KERN_PAGE_SIZE);
	CHECK(sleeps == 0);

	/* Cleaning gives everything back. */
	fill(0);
	writeback_budget_snapshot(&stats);
	CHECK(stats.dirty == 0);
}

/* A store that no writer would clean is not counted. */
static void
test_uncounted(void)
{
	fill(0);

	/* No mount, and a mount without delayed writes. */
	CHECK(writeback_store_charge(NULL, KERN_PAGE_SIZE) == NULL);
	CHECK(writeback_store_charge(&unserved, KERN_PAGE_SIZE) == NULL);

	/* A writer that is paused, and a budget that drains. */
	workers[0].state = WB_PAUSED;
	CHECK(writeback_store_charge(&served, KERN_PAGE_SIZE) == NULL);
	workers[0].state = WB_LIVE;
	workers[0].budget.quiescing = 1;
	CHECK(writeback_store_charge(&served, KERN_PAGE_SIZE) == NULL);
	workers[0].budget.quiescing = 0;

	/* A shutdown, and a system before its first delayed mount. */
	atomic_store_release(&policy_shutdown, 1);
	CHECK(writeback_store_charge(&served, KERN_PAGE_SIZE) == NULL);
	atomic_store_release(&policy_shutdown, 0);
	atomic_store_release(&policy_initialized, 0);
	CHECK(writeback_store_charge(&served, KERN_PAGE_SIZE) == NULL);
	atomic_store_release(&policy_initialized, 2);
	CHECK(workers[0].budget.dirty == 0);
	CHECK(dirty_bytes == 0);
}

/* A store with room goes on at once, and starts the writer from the low water on. */
static void
test_room(void)
{
	/* Nothing was charged. */
	fill(TEST_DEVICE_HIGH);
	writeback_store_wait(NULL);
	CHECK(sleeps == 0 && wakes == 0);

	/* Little is dirty: the writer is left to its age. */
	fill(KERN_PAGE_SIZE);
	writeback_store_wait(&workers[0].budget);
	CHECK(sleeps == 0 && wakes == 0);

	/* The last byte before the hold: the writer is asked, the store is not held. */
	fill(TEST_HOLD_FROM);
	writeback_store_wait(&workers[0].budget);
	CHECK(sleeps == 0);
	CHECK(wakes != 0 && workers[0].requested != 0);
}

/* A store past the hold waits until the writer made room, and no longer. */
static void
test_hold(void)
{
	fill(TEST_HOLD_FROM + 8U * KERN_PAGE_SIZE);
	clean_per_sleep = 2U * KERN_PAGE_SIZE;
	writeback_store_wait(&workers[0].budget);
	CHECK(sleeps == 4);
	CHECK(workers[0].budget.dirty == TEST_HOLD_FROM);
}

/* The wait ends by itself when the writer makes no progress, at a signal, and at a pause. */
static void
test_hold_ends(void)
{
	uint64_t before;

	/* A writer that stands still. */
	fill(TEST_DEVICE_HIGH);
	before = now;
	writeback_store_wait(&workers[0].budget);
	CHECK(now - before == WB_STORE_WAIT_MS);

	/* A signal. */
	fill(TEST_DEVICE_HIGH);
	signal_at = 3;
	writeback_store_wait(&workers[0].budget);
	CHECK(sleeps == 3);

	/* A writer that is paused. */
	fill(TEST_DEVICE_HIGH);
	workers[0].state = WB_PAUSED;
	writeback_store_wait(&workers[0].budget);
	workers[0].state = WB_LIVE;
	CHECK(sleeps == 0);
}

/* A writer that reserves first still waits its own time and learns why. */
static void
test_ticket_wait(void)
{
	struct writeback_ticket ticket;
	uint64_t before;

	kern_memset(&ticket, 0, sizeof(ticket));
	CHECK(writeback_ticket_wait(&ticket, KERN_PAGE_SIZE) == EINVAL);

	/* No room within its time. */
	fill(TEST_DEVICE_HIGH);
	CHECK(writeback_mount_admit(&served, &ticket) == 0);
	before = now;
	CHECK(writeback_ticket_wait(&ticket, KERN_PAGE_SIZE) == ETIMEDOUT);
	CHECK(now - before == WB_ROOM_WAIT_MS);

	/* A signal. */
	sleeps = 0;
	signal_at = 1;
	CHECK(writeback_ticket_wait(&ticket, KERN_PAGE_SIZE) == EINTR);

	/* Room after one page was cleaned, although a store would still be held. */
	sleeps = 0;
	signal_at = 0;
	clean_per_sleep = KERN_PAGE_SIZE;
	CHECK(writeback_ticket_wait(&ticket, KERN_PAGE_SIZE) == 0);
	CHECK(sleeps == 1);
	CHECK(workers[0].budget.dirty > TEST_HOLD_FROM);
	writeback_ticket_release(&ticket);

	/* A paused writer. */
	fill(TEST_DEVICE_HIGH);
	CHECK(writeback_mount_admit(&served, &ticket) == 0);
	workers[0].state = WB_PAUSED;
	CHECK(writeback_ticket_wait(&ticket, KERN_PAGE_SIZE) == EAGAIN);
	workers[0].state = WB_LIVE;
	writeback_ticket_release(&ticket);
	fill(0);
}

/* Sleeps by moving the clock, and lets the writer clean or a signal come meanwhile. */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)observed;

	/* Only the registry is held, and a signal may end it. */
	CHECK(lock == &policy_registry);
	CHECK(flags == WAITQ_INTERRUPTIBLE);
	CHECK(deadline > now);
	now = deadline;
	sleeps++;
	if (signal_at == sleeps)
		return EINTR;

	/* The writer's progress. */
	if (clean_per_sleep != 0)
		writeback_budget_clean(&workers[0].budget, clean_per_sleep);

	/* The deadline passed. */
	return ETIMEDOUT;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
	wakes++;
}

void
cache_memory_get_stats(
	struct cache_memory_stats *stats)
{
	kern_memset(stats, 0, sizeof(*stats));
	stats->target_bytes = 256U * 1024U * 1024U;
}

void
hal_fatal(
	const char *file,
	int line,
	const char *text)
{
	printf("FAIL: hal_fatal %s:%d: %s\n", file, line, text);
	fflush(NULL);
	abort();
}

/* The small services of the kernel, which do nothing here. */
uint64_t clock_ticks(void) { return now; }
uint64_t kern_ms_to_ticks(uint64_t milliseconds) { return milliseconds; }
uint64_t waitq_sequence(const struct wait_queue *queue) { (void)queue; return 0; }
unsigned long spin_lock_irqsave(struct spinlock *lock) { (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long enabled) { (void)lock; (void)enabled; }
bool hal_irq_disable(void) { return false; }
void hal_irq_enable(void) { }
void disk_ref(struct disk *disk) { refcount_get(&disk->d_refs); }
void disk_release(struct disk *disk) { (void)refcount_put_not_last(&disk->d_refs); }
