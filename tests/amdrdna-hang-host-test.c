/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a run that does not end: the session that put it on the
 * ring is lost and its context reset, whoever waited, and the runs of the
 * other sessions are done.  The graphics ring is a clock and the time each
 * run takes, and has room whatever is on it; a wait moves the clock.
 *
 * Build and run:
 *   sh tests/amdrdna-hang-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <string.h>

#include "drivers/gpu/amdrdna/space.c"

/* How long a run that never ends takes, and the most runs of a check. */
#define TEST_NEVER		0xffffffffU
#define TEST_RUNS		128U

static struct amdrdna_device test_device;
static struct amdrdna_space test_first;
static struct amdrdna_space test_second;

/* The ring: each run's time left, its newest run, the last one done, and the clock. */
static uint32_t test_left[TEST_RUNS];
static uint32_t test_newest;
static uint32_t test_fence;
static uint32_t test_now;

/* The time the next run takes. */
static uint32_t test_next;

/* The resets made, the context of the last one, and what a reset reports. */
static unsigned test_resets;
static unsigned test_reset_context;
static int test_reset_error;

static void test_start(void);
static void test_space_start(struct amdrdna_space *space, uint32_t id);
static int test_submit(struct amdrdna_space *space, uint32_t milliseconds, struct amdrdna_space_ticket *ticket);
static void test_pass(uint32_t milliseconds);
static unsigned test_other_waits(void);
static unsigned test_own_wait(void);
static unsigned test_slow(void);
static unsigned test_behind(void);
static unsigned test_reset_fails(void);
static unsigned test_handed_on(void);
static unsigned test_restart(void);
static unsigned test_most(void);
static unsigned test_most_behind(void);
static unsigned test_expect(const char *name, int ok);

/* Runs every check. */
int
main(void)
{
	unsigned failures;

	/* Each check starts from an idle ring. */
	failures = test_other_waits();
	failures += test_own_wait();
	failures += test_slow();
	failures += test_behind();
	failures += test_reset_fails();
	failures += test_handed_on();
	failures += test_restart();
	failures += test_most();
	failures += test_most_behind();

	/* A failure is the exit status. */
	if (failures != 0U)
		return 1;

	/* Succeeded: only the session that hung the ring pays for it. */
	printf("amdrdna hang ok\n");
	return 0;
}

/* The first session's run never ends and only the second waits. */
static unsigned
test_other_waits(void)
{
	struct amdrdna_space_ticket hung;
	struct amdrdna_space_ticket ticket;
	unsigned failures;
	int submitted;
	int waited;

	/* The second session's run comes after the one that never ends. */
	test_start();
	(void)test_submit(&test_first, TEST_NEVER, &hung);
	submitted = test_submit(&test_second, 10U, &ticket);
	waited = amdrdna_space_wait(&test_second, &ticket, SPACE_RUN_MS);

	/* The first is lost with its context reset; the second's run is done. */
	failures = test_expect("other waits: the run is done", submitted == 0 && waited == 0);
	failures += test_expect("other waits: who is lost", test_first.lost && !test_second.lost);
	failures += test_expect("other waits: the reset", test_resets == 1U && test_reset_context == hung.context);

	/* Succeeded: the count. */
	return failures;
}

/* The session whose run never ends waits itself. */
static unsigned
test_own_wait(void)
{
	struct amdrdna_space_ticket hung;
	unsigned failures;
	int waited;

	/* One wait of a run's time. */
	test_start();
	(void)test_submit(&test_first, TEST_NEVER, &hung);
	waited = amdrdna_space_wait(&test_first, &hung, SPACE_RUN_MS);

	/* It is lost after that time. */
	failures = test_expect("own wait: the run failed", waited == EIO && test_first.lost);
	failures += test_expect("own wait: the reset", test_resets == 1U && test_reset_context == hung.context);
	failures += test_expect("own wait: the time", test_now == SPACE_RUN_MS);

	/* Succeeded: the count. */
	return failures;
}

/* The first session's runs are many and slow, but each ends. */
static unsigned
test_slow(void)
{
	struct amdrdna_space_ticket ticket;
	unsigned failures;
	unsigned count;
	int waited;

	/* Nine seconds of work ahead of the second session's run. */
	test_start();
	for (count = 0U; count < 6U; count++)
		(void)test_submit(&test_first, 1500U, &ticket);
	(void)test_submit(&test_second, 10U, &ticket);
	waited = amdrdna_space_wait(&test_second, &ticket, SPACE_RUN_MS);

	/* Nobody is lost and nothing reset. */
	failures = test_expect("slow: the run is done", waited == 0);
	failures += test_expect("slow: nobody is lost", !test_first.lost && !test_second.lost && test_resets == 0U);

	/* Succeeded: the count. */
	return failures;
}

/* The second session's run is already behind when the ring comes to the run that never ends. */
static unsigned
test_behind(void)
{
	struct amdrdna_space_ticket hung;
	struct amdrdna_space_ticket ticket;
	unsigned failures;
	unsigned count;
	int waited;

	/* Three slow runs keep the ring going past the wait before the submission. */
	test_start();
	for (count = 0U; count < 3U; count++)
		(void)test_submit(&test_first, 1900U, &ticket);
	(void)test_submit(&test_first, TEST_NEVER, &hung);
	(void)test_submit(&test_second, 10U, &ticket);
	waited = amdrdna_space_wait(&test_second, &ticket, SPACE_RUN_MS);

	/* The reset dropped the second's run, but only the first is lost. */
	failures = test_expect("behind: the run was dropped", waited == EIO);
	failures += test_expect("behind: who is lost", test_first.lost && !test_second.lost);
	failures += test_expect("behind: the reset", test_resets == 1U && test_reset_context == hung.context);

	/* Succeeded: the count. */
	return failures;
}

/* The queue does not come back from its reset. */
static unsigned
test_reset_fails(void)
{
	struct amdrdna_space_ticket ticket;
	unsigned failures;
	int submitted;

	/* The second session meets the run that never ends. */
	test_start();
	test_reset_error = ETIMEDOUT;
	(void)test_submit(&test_first, TEST_NEVER, &ticket);
	submitted = test_submit(&test_second, 10U, &ticket);

	/* The device takes no more work, and the reset is tried once. */
	failures = test_expect("reset fails: refused", submitted == EIO && test_device.spaces.faulted);
	failures += test_expect("reset fails: once", test_resets == 1U);

	/* Succeeded: the count. */
	return failures;
}

/* A session's context goes to another while its run is still on the ring. */
static unsigned
test_handed_on(void)
{
	struct amdrdna_space_ticket ticket;
	unsigned failures;
	bool quiet;

	/* The run is on the ring, and its context another's. */
	test_start();
	(void)test_submit(&test_first, 100U, &ticket);
	test_device.spaces.pool.slots[test_first.context].owner = test_second.id;
	quiet = amdrdna_space_quiet(&test_first);
	failures = test_expect("handed on: still running", !quiet);

	/* Its run ends. */
	test_pass(100U);
	quiet = amdrdna_space_quiet(&test_first);
	failures += test_expect("handed on: done", quiet);

	/* Succeeded: the count. */
	return failures;
}

/* The GPU is reset and its rings count from 0 again. */
static unsigned
test_restart(void)
{
	struct amdrdna_space_ticket ticket;
	unsigned failures;
	int error;

	/* A session's run is the newest when the GPU is reset. */
	test_start();
	(void)test_submit(&test_first, 10U, &ticket);
	(void)test_submit(&test_first, 10U, &ticket);
	test_pass(100U);
	test_device.spaces.list = NULL;
	test_device.spaces.count = 0U;
	error = amdrdna_spaces_restart(&test_device);
	test_newest = 0U;
	test_fence = 0U;
	test_now = 0U;

	/* A new session's first run waits for nothing of before. */
	test_space_start(&test_second, 2U);
	if (error == 0)
		error = test_submit(&test_second, 10U, &ticket);
	failures = test_expect("restart: the run is taken at once", error == 0 && test_now == 0U && test_resets == 0U);

	/* Succeeded: the count. */
	return failures;
}

/*
 * The engine reads every run, so the ring always has room, but none is
 * done: only as many as the driver keeps are taken.
 */
static unsigned
test_most(void)
{
	struct amdrdna_space_ticket ticket;
	unsigned failures;
	unsigned count;
	int error;
	bool quiet;

	/* As many runs as are kept, then one more. */
	test_start();
	error = 0;
	for (count = 0U; count < AMDRDNA_RING_HISTORY && error == 0; count++)
		error = test_submit(&test_first, 10U, &ticket);
	failures = test_expect("most: the kept runs are taken", error == 0);
	error = test_submit(&test_first, 10U, &ticket);
	failures += test_expect("most: one more is refused", error == EBUSY && !ticket.issued);
	quiet = amdrdna_space_quiet(&test_first);
	failures += test_expect("most: still running", !quiet && !test_first.lost);

	/* The oldest ends, which makes room for one. */
	test_pass(10U);
	error = test_submit(&test_first, 10U, &ticket);
	failures += test_expect("most: room again", error == 0);

	/* Succeeded: the count. */
	return failures;
}

/* A session's slow runs are not done while another's many runs pile up behind them. */
static unsigned
test_most_behind(void)
{
	struct amdrdna_space_ticket ticket;
	unsigned failures;
	unsigned count;
	int error;
	bool quiet;

	/* Two of the first session's runs are left when the second's is put behind them. */
	test_start();
	for (count = 0U; count < 4U; count++)
		(void)test_submit(&test_first, 1900U, &ticket);

	/* The second session goes on until the ring takes no more. */
	error = 0;
	for (count = 0U; count < AMDRDNA_RING_HISTORY && error == 0; count++)
		error = test_submit(&test_second, 10U, &ticket);
	failures = test_expect("most behind: refused", error == EBUSY);

	/* The first's runs are still known to run. */
	quiet = amdrdna_space_quiet(&test_first);
	failures += test_expect("most behind: still running", !quiet && test_fence < 4U && !test_first.lost);

	/* They end, and nothing of the first runs. */
	test_pass(10000U);
	quiet = amdrdna_space_quiet(&test_first);
	failures += test_expect("most behind: done", quiet);

	/* Succeeded: the count. */
	return failures;
}

/* Says a check that failed, and counts it. */
static unsigned
test_expect(
	const char *name,
	int ok)
{
	/* As expected. */
	if (ok)
		return 0U;

	/* Says which is not. */
	printf("FAIL %s\n", name);
	return 1U;
}

/* An idle graphics ring and two sessions. */
static void
test_start(void)
{
	/* The device and the ring. */
	memset(&test_device, 0, sizeof(test_device));
	memset(test_left, 0, sizeof(test_left));
	test_newest = 0U;
	test_fence = 0U;
	test_now = 0U;
	test_resets = 0U;
	test_reset_context = 0U;
	test_reset_error = 0;

	/* The graphics ring runs, with no context handed out. */
	amdrdna_context_pool_init(&test_device.spaces.pool);
	test_device.spaces.ready = true;
	test_device.engines.graphics_running = true;

	/* The two sessions. */
	test_space_start(&test_first, 1U);
	test_space_start(&test_second, 2U);
}

/* Lists a session's space, with nothing of it run yet. */
static void
test_space_start(
	struct amdrdna_space *space,
	uint32_t id)
{
	/* Its identifier stands for its root table too. */
	memset(space, 0, sizeof(*space));
	space->device = &test_device;
	space->id = id;
	space->root_word = id;
	space->generation = 1U;
	space->next = test_device.spaces.list;
	test_device.spaces.list = space;
	test_device.spaces.count++;
}

/* Puts a run that takes milliseconds on the graphics ring. */
static int
test_submit(
	struct amdrdna_space *space,
	uint32_t milliseconds,
	struct amdrdna_space_ticket *ticket)
{
	int error;

	/* One block of commands. */
	test_next = milliseconds;
	error = amdrdna_space_submit(space, AMDRDNA_TRACKED_GRAPHICS, 0x1000U, 4U, ticket);
	if (error != 0)
		return error;

	/* Succeeded: the run is on the ring. */
	return 0;
}

/* Lets the ring work for a time. */
static void
test_pass(
	uint32_t milliseconds)
{
	uint32_t *left;

	/* The run the ring is at takes its time; the next follows it. */
	test_now += milliseconds;
	while (test_fence != test_newest) {
		left = &test_left[test_fence + 1U];
		if (*left == TEST_NEVER)
			return;
		if (*left > milliseconds) {
			*left -= milliseconds;
			return;
		}
		milliseconds -= *left;
		test_fence++;
	}
}

/* Stands in for the ring's writer: one run more. */
int
amdrdna_ring_submit(
	struct amdrdna_device *device,
	struct amdrdna_ring *ring,
	const uint32_t *words,
	unsigned count,
	bool interrupt,
	uint32_t *sequence)
{
	(void)device;
	(void)ring;
	(void)words;
	(void)count;
	(void)interrupt;

	/* Succeeded: the run is the newest. */
	test_newest++;
	test_left[test_newest] = test_next;
	*sequence = test_newest;
	return 0;
}

/* Stands in for the wait: the clock runs until the run is done or the time is up. */
int
amdrdna_ring_wait(
	struct amdrdna_device *device,
	struct amdrdna_ring *ring,
	uint32_t sequence,
	unsigned milliseconds)
{
	unsigned step;

	(void)device;
	(void)ring;

	/* A millisecond at a time. */
	for (step = 0U; step < milliseconds; step++) {
		if ((int32_t)(test_fence - sequence) >= 0)
			return 0;
		test_pass(1U);
	}

	/* The run may have ended with the last one. */
	if ((int32_t)(test_fence - sequence) >= 0)
		return 0;

	/* The time is up. */
	return ETIMEDOUT;
}

/* Stands in for the fence word. */
uint32_t
amdrdna_ring_fence(
	struct amdrdna_device *device,
	const struct amdrdna_ring *ring)
{
	(void)device;
	(void)ring;

	/* The last run done. */
	return test_fence;
}

/* Stands in for the newest run's fence value. */
uint32_t
amdrdna_ring_sequence(
	struct amdrdna_ring *ring)
{
	(void)ring;

	/* The newest run. */
	return test_newest;
}

/* Stands in for the reset of the graphics queue: every run on it is dropped. */
int
amdrdna_cp_graphics_reset(
	struct amdrdna_device *device,
	unsigned context)
{
	(void)device;

	/* Counts it. */
	test_resets++;
	test_reset_context = context;
	if (test_reset_error != 0)
		return test_reset_error;

	/* Succeeded: the ring is empty. */
	test_fence = test_newest;
	return 0;
}

/* Stands in for the compute queues' reset, which no check reaches. */
int
amdrdna_cp_compute_reset(
	struct amdrdna_device *device,
	unsigned index,
	unsigned context)
{
	(void)device;
	(void)index;
	(void)context;
	return ENOTSUP;
}

/* Stands in for the report of a failed device. */
void
amdrdna_node_device_failed(
	struct amdrdna_device *device,
	int error)
{
	(void)error;

	/* No run is taken any more. */
	amdrdna_spaces_fault(device);
}

/* Stands in for the log. */
void
amdrdna_mark(
	const char *format,
	...)
{
	(void)format;
}

/* Stands in for the clock the reset is timed with. */
uint64_t
clock_milliseconds(
	void *context)
{
	(void)context;
	return test_now;
}

/* Stands in for the registers: every one reads 0. */
uint32_t
amdrdna_block_read(
	struct amdrdna_device *device,
	enum amdrdna_block block,
	unsigned window,
	uint32_t index)
{
	(void)device;
	(void)block;
	(void)window;
	(void)index;
	return 0U;
}

/* Takes a register's write. */
void
amdrdna_block_write(
	struct amdrdna_device *device,
	enum amdrdna_block block,
	unsigned window,
	uint32_t index,
	uint32_t value)
{
	(void)device;
	(void)block;
	(void)window;
	(void)index;
	(void)value;
}

/* Stands in for a register's place, which the commands only carry. */
int
amdrdna_block_index(
	struct amdrdna_device *device,
	enum amdrdna_block block,
	unsigned window,
	uint32_t index,
	uint32_t *result)
{
	(void)device;
	(void)block;
	(void)window;
	*result = index;
	return 0;
}

/* Stands in for a hub register's place. */
uint32_t
amdrdna_hub_register(
	struct amdrdna_device *device,
	enum amdrdna_hub hub,
	enum amdrdna_hub_register which,
	unsigned instance)
{
	(void)device;
	(void)hub;
	(void)which;
	return instance;
}

/* Stands in for the address of the fence word. */
uint64_t
amdrdna_ring_fence_address(
	const struct amdrdna_device *device,
	const struct amdrdna_ring *ring)
{
	(void)device;
	(void)ring;
	return 0x2000U;
}

/* Stands in for the power side. */
void
amdrdna_power_busy(
	struct amdrdna_device *device)
{
	(void)device;
}

/* Stands in for the host path's flush. */
void
amdrdna_host_path_flush(
	struct amdrdna_device *device)
{
	(void)device;
}

/* Stands in for the host path's drop. */
void
amdrdna_host_path_drop(
	struct amdrdna_device *device)
{
	(void)device;
}

/* Stands in for the locks: the test has one thread. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0UL;
}

/* Gives the lock back. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)lock;
	(void)irq;
}

/* Stands in for the submissions' lock. */
void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

/* Gives it back. */
void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}
