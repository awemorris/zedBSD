/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of amdrdna_space_settle(): what a session gives back waits for
 * the session's work on every ring, so the memory can be used again.  The
 * rings are fences the test moves; a wait on one lets it pass.
 *
 * Build and run:
 *   sh tests/amdrdna-settle-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <string.h>

#include "drivers/gpu/amdrdna/space.c"

/* The space under test and the context it holds. */
#define TEST_SPACE		7U
#define TEST_CONTEXT		3U

static struct amdrdna_device test_device;
static struct amdrdna_space test_space;

/* Each ring's fence, and the waits made. */
static uint32_t test_fence[AMDRDNA_TRACKED_RINGS];
static unsigned test_waits;

static void test_start(void);
static void test_run(unsigned tracked, uint32_t sequence);
static unsigned test_ring_number(const struct amdrdna_ring *ring);
static unsigned test_check(const char *name, bool quiet, bool want_quiet, unsigned want_waits);

/* Runs every check. */
int
main(void)
{
	unsigned failures;
	bool quiet;

	/* Two rings with work still running: both are waited for, and nothing runs then. */
	test_start();
	quiet = amdrdna_space_settle(&test_space);
	failures = test_check("running work", quiet, true, 2U);

	/* Nothing running: nothing is waited for. */
	quiet = amdrdna_space_settle(&test_space);
	failures += test_check("no work", quiet, true, 2U);

	/* The video engine holds the space: no fence ends that. */
	test_start();
	test_space.video_held = true;
	quiet = amdrdna_space_settle(&test_space);
	failures += test_check("the video engine's hold", quiet, false, 0U);

	/* A lost space whose work never ended. */
	test_start();
	test_space.lost = true;
	quiet = amdrdna_space_settle(&test_space);
	failures += test_check("a lost space", quiet, false, 0U);

	/* A failed device. */
	test_start();
	test_device.spaces.faulted = true;
	quiet = amdrdna_space_settle(&test_space);
	failures += test_check("a failed device", quiet, false, 0U);

	/* The context has gone to another space, the work in it done. */
	test_start();
	test_device.spaces.pool.slots[TEST_CONTEXT].owner = TEST_SPACE + 1U;
	test_fence[AMDRDNA_TRACKED_GRAPHICS] = 5U;
	test_fence[AMDRDNA_TRACKED_COMPUTE] = 9U;
	quiet = amdrdna_space_settle(&test_space);
	failures += test_check("a context handed on", quiet, true, 0U);

	/* A failure is the exit status. */
	if (failures != 0U)
		return 1;

	/* Succeeded: only work that can end is waited for. */
	printf("amdrdna settle ok\n");
	return 0;
}

/* Puts work of the space on two rings, not done yet. */
static void
test_start(void)
{
	struct amdrdna_context_slot *slot;

	/* A device whose rings run. */
	memset(&test_device, 0, sizeof(test_device));
	memset(&test_space, 0, sizeof(test_space));
	memset(test_fence, 0, sizeof(test_fence));
	test_device.spaces.ready = true;
	test_device.engines.graphics_running = true;
	test_device.engines.compute_running = true;
	test_device.engines.compute_count = 1U;
	test_waits = 0U;

	/* The space holds a context with a run on the graphics and one on the compute ring. */
	test_space.device = &test_device;
	test_space.id = TEST_SPACE;
	test_space.context = TEST_CONTEXT;
	slot = &test_device.spaces.pool.slots[TEST_CONTEXT];
	slot->owner = TEST_SPACE;
	slot->used[AMDRDNA_TRACKED_GRAPHICS] = true;
	slot->last[AMDRDNA_TRACKED_GRAPHICS] = 5U;
	slot->used[AMDRDNA_TRACKED_COMPUTE] = true;
	slot->last[AMDRDNA_TRACKED_COMPUTE] = 9U;
	test_run(AMDRDNA_TRACKED_GRAPHICS, 5U);
	test_run(AMDRDNA_TRACKED_COMPUTE, 9U);
}

/* Keeps a run of the space on a ring, as its submission does. */
static void
test_run(
	unsigned tracked,
	uint32_t sequence)
{
	struct amdrdna_pending_run *pending;

	/* The run at its fence value's place. */
	pending = &test_device.spaces.pending[tracked][sequence % AMDRDNA_RING_HISTORY];
	pending->sequence = sequence;
	pending->space = TEST_SPACE;
	pending->context = TEST_CONTEXT;
}

/* Compares an answer and the count of waits with what they should be. */
static unsigned
test_check(
	const char *name,
	bool quiet,
	bool want_quiet,
	unsigned want_waits)
{
	/* Both as expected. */
	if (quiet == want_quiet && test_waits == want_waits)
		return 0U;

	/* Says which is not. */
	printf("FAIL %s: quiet %d after %u waits\n", name, (int)quiet, test_waits);
	return 1U;
}

/* A ring's number is its tracked number: the engines' rings are an array of the test's. */
static unsigned
test_ring_number(
	const struct amdrdna_ring *ring)
{
	unsigned tracked;

	/* Looks the ring up as the driver names it. */
	for (tracked = 0U; tracked < AMDRDNA_TRACKED_RINGS; tracked++) {
		if (space_ring(&test_device, tracked) == ring)
			return tracked;
	}

	/* Not one of the device's. */
	return 0U;
}

/* Stands in for the fence word of a ring. */
uint32_t
amdrdna_ring_fence(
	struct amdrdna_device *device,
	const struct amdrdna_ring *ring)
{
	unsigned tracked;

	(void)device;

	/* The fence the test moves. */
	tracked = test_ring_number(ring);
	return test_fence[tracked];
}

/* Stands in for a wait: the fence passes the run. */
int
amdrdna_ring_wait(
	struct amdrdna_device *device,
	struct amdrdna_ring *ring,
	uint32_t sequence,
	unsigned milliseconds)
{
	unsigned tracked;

	(void)device;
	(void)milliseconds;

	/* Succeeded: the run is done. */
	test_waits++;
	tracked = test_ring_number(ring);
	test_fence[tracked] = sequence;
	return 0;
}

/* Stands in for the host path, which the test has none of. */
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
