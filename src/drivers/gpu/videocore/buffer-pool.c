/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VideoCore driver's buffer pool.
 *
 * The HVS, the CPU views and the video engines need one contiguous run, and
 * the display and the V3D ask for it in the first GiB.  After a long run of
 * the machine that GiB is broken into short free runs, so a large buffer
 * fails although much RAM is free.  Once the render node is registered the
 * driver takes one run of the first GiB, sized by the machine's RAM, and keeps
 * it for the life of the kernel.  buffer.c asks the kernel's allocator first
 * and takes from here only when that has no run.  The pool is cut in units of
 * 64 KiB, first fit.
 *
 * With the pool the driver has the kernel set its reserve for large
 * allocations aside (kern_memory_reserve()), since the shader compiler's
 * tables are kernel memory and need long runs too.
 */

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/sysctl.h>
#include <uapi/errno.h>

#include "drivers/gpu/videocore/buffer-pool.h"

/* The bytes of one mebibyte. */
#define POOL_MIB (1024ULL * 1024ULL)

/* The unit the pool is cut in. */
#define POOL_UNIT (64ULL * 1024U)

/* The largest pool, which sizes the bitmap: 384 MiB, 6144 units. */
#define POOL_BYTES_MAX (384ULL * POOL_MIB)
#define POOL_UNITS_MAX ((uint32_t)(POOL_BYTES_MAX / POOL_UNIT))
#define POOL_WORDS (POOL_UNITS_MAX / 32U)

/* The alignment of the pool's run, and the highest address its bytes may reach. */
#define POOL_ALIGNMENT (2U * 1024U * 1024U)
#define POOL_LIMIT 0x3fffffffULL

/* How far a refused size is cut, and the smallest pool worth keeping. */
#define POOL_STEP (32ULL * POOL_MIB)
#define POOL_BYTES_MIN (64ULL * POOL_MIB)

/*
 * The kernel's reserve for large allocations, which the shader compiler's
 * tables come from once RAM has broken up.  The browser's largest shader
 * holds about 2.4 MiB at once, in runs of up to 780 KiB.
 */
#define POOL_KERNEL_RESERVE (8U * 1024U * 1024U)

/*
 * The pool's size by the machine's RAM: the first row whose bound holds the
 * RAM gives the size.  These are first values, to be corrected from the peak
 * use seen on real machines.  A row may not exceed POOL_BYTES_MAX.
 */
static const struct {
	uint64_t ram_below;
	uint64_t bytes;
} pool_sizes[] = {
	{ 1536ULL * POOL_MIB, 128ULL * POOL_MIB },
	{ 3072ULL * POOL_MIB, 256ULL * POOL_MIB },
	{ UINT64_MAX, POOL_BYTES_MAX },
};

/*
 * The one pool.
 *
 * ready is set with release order once the run and the bitmap are in place,
 * and a reader loads it with acquire order before it touches anything else.
 * A set bit of map marks a unit taken; lock keeps the bits and the counts.
 * used and peak count whole units.  Nothing is ever given back to the
 * kernel.
 */
static struct {
	struct kern_pmem run;
	struct spinlock lock;
	atomic_uint_t ready;
	uint32_t units;
	uint32_t used;
	uint32_t peak;
	uint32_t map[POOL_WORDS];
} pool;

/*
 * The KiB the renderer's texture snapshots hold, wherever their runs came
 * from.  The renderer stores it after each change and hw.gpu.v3d.pool reads
 * it, without a lock; 0 until the first snapshot.
 */
static atomic_uint_t snapshot_kib;

static size_t pool_text(char *text, size_t capacity);
static uint64_t pool_wanted(void);
static uint32_t pool_longest(void);
static int unit_taken(uint32_t unit);

/*
 * Sets the pool aside.
 *
 * Called once, after the render node is registered, so that a board without a
 * working V3D keeps all its RAM.  A size the first GiB cannot hold is cut in
 * steps; if none fits, the driver runs without a pool.
 */
void
bcm2711_buffer_pool_start(
	void)
{
	uint64_t bytes;
	int error;

	/* Lets hw.gpu.v3d.pool report the pool, which reads as empty until it is published below. */
	kern_gpu_pool_set(pool_text);

	/* Sets kernel memory aside for the shader compiler, which works as far as the RAM allows without it. */
	error = kern_memory_reserve(POOL_KERNEL_RESERVE);
	if (error != 0)
		kern_logf("v3d: no kernel memory reserve (%d)\n", error);

	/* Takes the run, cutting the size while the first GiB has no run that long. */
	bytes = pool_wanted();
	error = ENOMEM;
	while (bytes >= POOL_BYTES_MIN) {
		error = kern_pmem_alloc_limited((size_t)bytes, POOL_ALIGNMENT, POOL_LIMIT, 0, &pool.run);
		if (error != ENOMEM)
			break;
		bytes -= POOL_STEP;
	}

	/* Without a pool every placement is the kernel allocator's, as before. */
	if (error != 0) {
		kern_logf("v3d: no buffer pool (%d)\n", error);
		return;
	}

	/* Sets up the units and publishes the pool last. */
	spin_init(&pool.lock, LOCK_RANK_DEVICE, "v3d-buffer-pool");
	pool.units = (uint32_t)(pool.run.size / POOL_UNIT);
	atomic_store_release(&pool.ready, 1U);

	/* Says where the pool lies and how large it came out. */
	kern_logf_debug(KERN_LOG_CLASS_VIDEOCORE,
			"v3d: buffer pool %llu MiB at 0x%llx\n", (unsigned long long)(pool.run.size / POOL_MIB), (unsigned long long)pool.run.paddr);

	/* Succeeded: the pool serves placements. */
	return;
}

/*
 * Takes a contiguous run of bytes at the alignment from the pool, wholly at or
 * below limit (0: any).  ENOMEM when there is no pool, when the pool lies
 * above the limit, or when no run of units fits.
 */
int
bcm2711_buffer_pool_take(
	size_t bytes,
	size_t alignment,
	uint64_t limit,
	struct kern_pmem *run)
{
	unsigned long enabled;
	uint32_t count;
	uint32_t first;
	uint32_t index;
	uint64_t address;
	unsigned ready;

	/* A request the pool could never hold is refused before the lock. */
	ready = atomic_load_acquire(&pool.ready);
	if (ready == 0U)
		return ENOMEM;
	if (bytes == 0 || bytes > pool.run.size)
		return ENOMEM;

	/* A device that cannot reach the pool's end cannot be given any of it. */
	if (limit != 0 && pool.run.paddr + pool.run.size - 1U > limit)
		return ENOMEM;
	count = (uint32_t)((bytes + POOL_UNIT - 1U) / POOL_UNIT);

	/* Finds the first aligned run of free units, and claims it. */
	enabled = spin_lock_irqsave(&pool.lock);

	first = 0;
	while (first + count <= pool.units) {
		/* The unit's address must meet the alignment. */
		address = (uint64_t)pool.run.paddr + (uint64_t)first * POOL_UNIT;
		if ((address & ((uint64_t)alignment - 1U)) != 0) {
			first++;
			continue;
		}

		/* Looks for a taken unit in the run; the next start lies past it. */
		for (index = 0; index < count; index++) {
			if (unit_taken(first + index))
				break;
		}
		if (index == count)
			break;
		first += index + 1U;
	}

	/* No start was left, so no run of free units is long enough. */
	if (first + count > pool.units) {
		spin_unlock_irqrestore(&pool.lock, enabled);
		return ENOMEM;
	}

	/* Claims the run's units and keeps the counts. */
	for (index = first; index < first + count; index++)
		pool.map[index >> 5] |= 1U << (index & 31U);
	pool.used += count;
	if (pool.used > pool.peak)
		pool.peak = pool.used;

	spin_unlock_irqrestore(&pool.lock, enabled);

	/* Succeeded: the run is the caller's, with the size it asked for. */
	run->paddr = pool.run.paddr + (kern_physaddr_t)((uint64_t)first * POOL_UNIT);
	run->size = bytes;
	return 0;
}

/*
 * Returns a run bcm2711_buffer_pool_take() gave.  A run that is not wholly
 * taken units of the pool from a unit's start is refused with EINVAL and
 * nothing changes.  On success run->size is 0.
 */
int
bcm2711_buffer_pool_give(
	struct kern_pmem *run)
{
	unsigned long enabled;
	uint64_t offset;
	uint32_t first;
	uint32_t count;
	uint32_t index;
	unsigned ready;

	/* Only a run inside the pool, starting on a unit, can be the pool's. */
	ready = atomic_load_acquire(&pool.ready);
	if (ready == 0U || run == NULL)
		return EINVAL;
	if (run->size == 0 || run->size > pool.run.size || run->paddr < pool.run.paddr)
		return EINVAL;
	offset = (uint64_t)(run->paddr - pool.run.paddr);
	if (offset % POOL_UNIT != 0 || offset / POOL_UNIT >= pool.units)
		return EINVAL;
	first = (uint32_t)(offset / POOL_UNIT);
	count = (uint32_t)((run->size + POOL_UNIT - 1U) / POOL_UNIT);
	if (count > pool.units - first)
		return EINVAL;

	/* Frees the units only when every one of them is taken. */
	enabled = spin_lock_irqsave(&pool.lock);

	/* Looks at every unit before any is changed. */
	for (index = first; index < first + count; index++) {
		if (!unit_taken(index)) {
			spin_unlock_irqrestore(&pool.lock, enabled);
			return EINVAL;
		}
	}

	/* Returns the units and the count. */
	for (index = first; index < first + count; index++)
		pool.map[index >> 5] &= ~(1U << (index & 31U));
	pool.used -= count;

	spin_unlock_irqrestore(&pool.lock, enabled);

	/* Succeeded: the units are free and the run no longer owns them. */
	run->size = 0;
	return 0;
}

/*
 * Reads what the pool holds; every figure is 0 without a pool.
 */
void
bcm2711_buffer_pool_state(
	struct bcm2711_buffer_pool_state *state)
{
	unsigned long enabled;
	unsigned ready;

	/* Without a pool there is nothing to count. */
	kern_memset(state, 0, sizeof(*state));
	ready = atomic_load_acquire(&pool.ready);
	if (ready == 0U)
		return;

	/* Samples the counts and the longest free run together. */
	enabled = spin_lock_irqsave(&pool.lock);

	state->bytes = (uint64_t)pool.units * POOL_UNIT;
	state->used = (uint64_t)pool.used * POOL_UNIT;
	state->peak = (uint64_t)pool.peak * POOL_UNIT;
	state->longest = (uint64_t)pool_longest() * POOL_UNIT;

	spin_unlock_irqrestore(&pool.lock, enabled);

	/* Succeeded: the figures are filled. */
	return;
}

/*
 * Records the bytes the renderer's texture snapshots hold.
 */
void
bcm2711_buffer_pool_snapshots(
	uint64_t bytes)
{
	/* Published in KiB for a reader that takes no lock. */
	atomic_store_release(&snapshot_kib, (unsigned)(bytes / 1024U));
}

/* Writes the text of hw.gpu.v3d.pool, every size in KiB. */
static size_t
pool_text(
	char *text,
	size_t capacity)
{
	struct bcm2711_buffer_pool_state state;
	int length;

	/* Reads the figures at one instant, then formats them. */
	bcm2711_buffer_pool_state(&state);
	length = kern_snprintf(text, capacity, "pool_kib=%llu used_kib=%llu peak_kib=%llu longest_kib=%llu snapshot_kib=%u",
	    (unsigned long long)(state.bytes / 1024U),
	    (unsigned long long)(state.used / 1024U),
	    (unsigned long long)(state.peak / 1024U),
	    (unsigned long long)(state.longest / 1024U),
	    atomic_load_acquire(&snapshot_kib));

	/* A formatting failure leaves an empty text. */
	if (length < 0)
		return 0;

	/* Succeeded: the text's length. */
	return (size_t)length;
}

/* Gives the size the table holds for this machine's RAM, or half of what is free now when that is less. */
static uint64_t
pool_wanted(
	void)
{
	struct kern_memstat memory;
	uint64_t ram;
	uint64_t half;
	uint64_t bytes;
	unsigned row;

	/* Reads how much RAM the machine has. */
	kern_memstat(&memory);
	ram = (uint64_t)memory.physical_total;

	/* The last row holds any amount. */
	bytes = POOL_BYTES_MAX;
	for (row = 0; row < sizeof(pool_sizes) / sizeof(pool_sizes[0]); row++) {
		if (ram < pool_sizes[row].ram_below) {
			bytes = pool_sizes[row].bytes;
			break;
		}
	}

	/* A row past the bitmap's reach is held to it. */
	if (bytes > POOL_BYTES_MAX)
		bytes = POOL_BYTES_MAX;

	/* The rest of the system keeps at least half of what is free, in whole steps of the cut. */
	half = (uint64_t)memory.physical_free / 2U;
	if (bytes > half)
		bytes = half - half % POOL_STEP;

	/* Succeeded: the size to try first. */
	return bytes;
}

/* Gives the length of the longest free run in units; the caller holds the lock. */
static uint32_t
pool_longest(
	void)
{
	uint32_t unit;
	uint32_t run;
	uint32_t longest;

	/* Walks every unit, restarting the run at a taken one. */
	run = 0;
	longest = 0;
	for (unit = 0; unit < pool.units; unit++) {
		if (unit_taken(unit)) {
			run = 0;
			continue;
		}

		run++;
		if (run > longest)
			longest = run;
	}

	/* Succeeded: the longest free run. */
	return longest;
}

/* Tells whether a unit is taken; the caller holds the lock. */
static int
unit_taken(
	uint32_t unit)
{
	/* One bit a unit. */
	if ((pool.map[unit >> 5] & (1U << (unit & 31U))) != 0)
		return 1;

	/* Succeeded: the unit is free. */
	return 0;
}
