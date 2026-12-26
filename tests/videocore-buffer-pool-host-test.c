/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the VideoCore driver's buffer pool and for buffer.c's use of
 * it.
 *
 * The test includes the real buffer-pool.c and buffer.c and replaces the
 * kernel's allocator, its CPU views, the locks and the log.  The expected
 * sizes are worked out by hand from the RAM table, and the random case
 * compares the pool with a plain array of units that the test searches one
 * unit at a time.
 *
 * It checks:
 *   - the size for each amount of RAM and of free RAM, the steps down when the first GiB has
 *     no run that long, running without a pool, and the log lines;
 *   - the kernel's reserve is asked for once at a start, before the pool, and a
 *     refusal is logged and leaves the pool as it is;
 *   - hw.gpu.v3d.pool's text;
 *   - random takes and gives against the model: first fit, alignment, no
 *     overlap, and the used, peak and longest figures;
 *   - a limit the pool's end lies above, and every kind of bad give;
 *   - buffer.c takes from the pool only when the allocator has no run, keeps
 *     the allocator's answer when both have none, never hands a pool run to
 *     the allocator's free, and returns a run to its source when a later step
 *     fails;
 *   - a new buffer's run is zero to its last byte, from both sources, and no
 *     lock is taken that was not readied.
 *
 * Build and run:
 *   sh tests/videocore-buffer-pool-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/drivers/gpu/videocore/buffer-pool.c"
#include "../src/drivers/gpu/videocore/buffer.c"

#define FAIL(...) do { \
	fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
	fprintf(stderr, __VA_ARGS__); \
	fprintf(stderr, "\n"); \
	exit(1); \
} while (0)

#define CHECK(condition) do { \
	check_count++; \
	if (!(condition)) \
		FAIL("%s", #condition); \
} while (0)

#define MIB (1024ULL * 1024ULL)
#define GIB (1024ULL * MIB)

/* The unit, written down apart from the pool's own. */
#define UNIT 65536ULL

/* Where the fake pool and the fake direct allocations start. */
#define POOL_BASE 0x10000000ULL
#define DIRECT_BASE 0x30000000ULL

/* The device limit buffer.c's callers use. */
#define DEVICE_LIMIT 0x3fffffffULL

/* The units of a 128 MiB pool. */
#define MODEL_UNITS 2048U

/* What the fake spin_init() fills a lock with. */
#define LOCK_READY_BYTE 0x5a

/* How many runs the tests keep at once. */
#define LIVE_MAX 256U

/* The kernel memory every fake address maps to; large enough for the largest request below. */
static unsigned char arena[16U * 1024U * 1024U];

/* The RAM the fake machine has. */
static uint64_t machine_bytes;
static uint64_t machine_free;

/* The next pool allocation succeeds up to this size; a larger one is refused with ENOMEM. */
static uint64_t pool_room;

/* A refusal the next pool allocations give instead, or 0. */
static int pool_error;

/* Set while bcm2711_buffer_pool_start() runs, so the fake knows which allocation it serves. */
static int starting;

/* The kernel's reserve: the bytes asked for, how often, and the refusal to give or 0. */
static size_t reserve_bytes;
static unsigned reserve_calls;
static int reserve_error;

/* The sizes tried for the pool, in MiB. */
static uint64_t tried[32];
static unsigned tried_count;

/* The refusal the direct allocator gives, or 0 to succeed. */
static int direct_error;

/* The runs the direct allocator handed out and has not had back. */
static kern_physaddr_t direct_live[LIVE_MAX];
static unsigned direct_count;
static kern_physaddr_t direct_next = (kern_physaddr_t)DIRECT_BASE;

/* Failures of the steps after the allocation. */
static int view_missing;
static int uncached_error;
static unsigned uncached_views;

/* The reader the pool installed for hw.gpu.v3d.pool. */
static kern_gpu_pool_read_t pool_reader;

/* The last line logged. */
static char last_line[512];

/* How deep the pool's and buffers' locks are held. */
static int lock_depth;

/* The model of the random case: nonzero where a unit is taken. */
static unsigned char model[MODEL_UNITS];

/* How many checks ran, for the summary. */
static unsigned long check_count;

/* The state of the test's own random numbers; the same seed repeats a run. */
static uint64_t random_state = 0x9e3779b97f4a7c15ULL;

static uint32_t random_below(uint32_t limit);
static void reset(uint64_t ram);
static void start_pool(uint64_t ram);
static void expect_state(uint64_t bytes, uint64_t used, uint64_t peak, uint64_t longest);
static void test_sizes(void);
static void test_reserve(void);
static void test_without_pool(void);
static void test_random(void);
static void test_limit_and_bad_gives(void);
static void test_buffers(void);
static void test_later_failures(void);
static void test_zeroed(void);
static void test_text(void);

/* The kernel's account of its RAM. */
void
kern_memstat(
	struct kern_memstat *statistics)
{
	memset(statistics, 0, sizeof(*statistics));
	statistics->physical_total = (size_t)machine_bytes;
	statistics->physical_free = (size_t)machine_free;
}

/* The kernel's reserve for large allocations, asked for before the pool's run. */
int
kern_memory_reserve(
	size_t size)
{
	CHECK(starting);
	CHECK(tried_count == 0);
	CHECK(lock_depth == 0);
	reserve_bytes = size;
	reserve_calls++;
	return reserve_error;
}

/* Keeps the reader for hw.gpu.v3d.pool. */
void
kern_gpu_pool_set(
	kern_gpu_pool_read_t read)
{
	pool_reader = read;
}

/* The kernel's allocator: the pool's run and every direct run. */
int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	kern_physaddr_t address;

	CHECK(boundary == 0);
	CHECK(lock_depth == 0);

	/* The pool's one run. */
	if (starting) {
		CHECK(alignment == 2U * MIB);
		CHECK(max_address == DEVICE_LIMIT);
		tried[tried_count++] = size / MIB;
		if (pool_error != 0)
			return pool_error;
		if (size > pool_room)
			return ENOMEM;
		run->paddr = (kern_physaddr_t)POOL_BASE;
		run->size = size;
		return 0;
	}

	/* A buffer's direct run. */
	if (direct_error != 0)
		return direct_error;
	address = (kern_physaddr_t)(((uint64_t)direct_next + alignment - 1U) & ~((uint64_t)alignment - 1U));
	direct_next = address + size;
	run->paddr = address;
	run->size = size;
	direct_live[direct_count++] = address;
	return 0;
}

/* Releases a direct run; a pool run must never come here. */
int
kern_pmem_free(
	struct kern_pmem *run)
{
	unsigned index;

	CHECK(lock_depth == 0);
	if (run->paddr >= (kern_physaddr_t)POOL_BASE && run->paddr < (kern_physaddr_t)DIRECT_BASE)
		FAIL("a pool run reached kern_pmem_free");
	for (index = 0; index < direct_count; index++) {
		if (direct_live[index] == run->paddr) {
			direct_live[index] = direct_live[--direct_count];
			run->size = 0;
			return 0;
		}
	}

	FAIL("freeing an unknown run");
}

/* The kernel view of RAM: one scratch arena, which buffer.c only clears. */
void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	(void)address;
	if (view_missing)
		return NULL;
	return arena;
}

/* The uncached view. */
int
kern_pmem_map_uncached(
	const struct kern_pmem *run,
	void **mapped)
{
	(void)run;
	if (uncached_error != 0)
		return uncached_error;
	uncached_views++;
	*mapped = arena;
	return 0;
}

/* Removes it. */
int
kern_pmem_unmap_uncached(
	void *mapped,
	size_t size)
{
	(void)mapped;
	(void)size;
	CHECK(uncached_views > 0);
	uncached_views--;
	return 0;
}

/* The kernel heap. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

/* Returns memory to it. */
void
kern_free(
	void *memory)
{
	free(memory);
}

/* The kernel log, kept in one line. */
void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(last_line, sizeof(last_line), format, arguments);
	va_end(arguments);
}

/* Readies a lock and marks it; the pool's lock is ready before the pool is published. */
void
spin_init(
	struct spinlock *lock,
	unsigned rank,
	const char *name)
{
	(void)rank;
	(void)name;
	if (lock == &pool.lock)
		CHECK(atomic_load_acquire(&pool.ready) == 0U);
	memset(lock, LOCK_READY_BYTE, sizeof(*lock));
}

/* Takes it; the test has one thread, so it only counts the depth. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	/* Only a lock spin_init() readied may be taken. */
	CHECK(*(const unsigned char *)lock == LOCK_READY_BYTE);

	/* The pool and a buffer share a rank, so neither is held while the other is taken. */
	CHECK(lock_depth == 0);
	lock_depth++;
	return 0;
}

/* Releases it. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
	CHECK(lock_depth == 1);
	lock_depth--;
}

/* Runs every case. */
int
main(void)
{
	test_sizes();
	test_reserve();
	test_without_pool();
	test_random();
	test_limit_and_bad_gives();
	test_buffers();
	test_later_failures();
	test_zeroed();
	test_text();

	/* Succeeded: no case failed. */
	printf("PASS (%lu checks)\n", check_count);
	return 0;
}

/* Gives a repeatable random number below limit. */
static uint32_t
random_below(
	uint32_t limit)
{
	/* An xorshift step. */
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;

	/* Succeeded: the high half is the better one. */
	return (uint32_t)(random_state >> 32) % limit;
}

/* Forgets the pool and every fake answer, for a machine with ram bytes. */
static void
reset(
	uint64_t ram)
{
	memset(&pool, 0, sizeof(pool));
	machine_bytes = ram;
	machine_free = ram;
	pool_room = UINT64_MAX;
	pool_error = 0;
	reserve_bytes = 0;
	reserve_calls = 0;
	reserve_error = 0;
	tried_count = 0;
	direct_error = 0;
	direct_count = 0;
	view_missing = 0;
	uncached_error = 0;
	pool_reader = NULL;
	last_line[0] = '\0';
}

/* Starts the pool on a machine with ram bytes, keeping the fake's answers. */
static void
start_pool(
	uint64_t ram)
{
	machine_bytes = ram;
	starting = 1;
	bcm2711_buffer_pool_start();
	starting = 0;
}

/* Checks the four figures. */
static void
expect_state(
	uint64_t bytes,
	uint64_t used,
	uint64_t peak,
	uint64_t longest)
{
	struct bcm2711_buffer_pool_state state;

	bcm2711_buffer_pool_state(&state);
	if (state.bytes != bytes || state.used != used || state.peak != peak || state.longest != longest) {
		FAIL("state %llu %llu %llu %llu, wanted %llu %llu %llu %llu",
		    (unsigned long long)state.bytes, (unsigned long long)state.used,
		    (unsigned long long)state.peak, (unsigned long long)state.longest,
		    (unsigned long long)bytes, (unsigned long long)used,
		    (unsigned long long)peak, (unsigned long long)longest);
	}

	check_count++;
}

/* Checks the size for each amount of RAM, the steps down and the log lines. */
static void
test_sizes(void)
{
	static const struct {
		uint64_t ram;
		uint64_t mib;
	} cases[] = {
		{ 1ULL * GIB, 128 },
		{ 1536ULL * MIB - 4096U, 128 },
		{ 1536ULL * MIB, 256 },
		{ 2ULL * GIB, 256 },
		{ 3ULL * GIB - 4096U, 256 },
		{ 3ULL * GIB, 384 },
		{ 8ULL * GIB, 384 },
	};
	char wanted[128];
	unsigned index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		reset(cases[index].ram);
		start_pool(cases[index].ram);
		CHECK(tried_count == 1);
		CHECK(tried[0] == cases[index].mib);
		snprintf(wanted, sizeof(wanted), "v3d: buffer pool %llu MiB at 0x10000000\n", (unsigned long long)cases[index].mib);
		CHECK(strcmp(last_line, wanted) == 0);
		expect_state(cases[index].mib * MIB, 0, 0, cases[index].mib * MIB);
	}

	/* Half of 400 MiB free is 200, so 192 is the first size asked for; just under 128 MiB free leaves no pool. */
	reset(2ULL * GIB);
	machine_free = 400ULL * MIB;
	start_pool(2ULL * GIB);
	CHECK(tried_count == 1);
	CHECK(tried[0] == 192);
	reset(2ULL * GIB);
	machine_free = 512ULL * MIB;
	start_pool(2ULL * GIB);
	CHECK(tried[0] == 256);
	reset(2ULL * GIB);
	machine_free = 128ULL * MIB;
	start_pool(2ULL * GIB);
	CHECK(tried[0] == 64);
	reset(2ULL * GIB);
	machine_free = 128ULL * MIB - 4096U;
	start_pool(2ULL * GIB);
	CHECK(tried_count == 0);
	expect_state(0, 0, 0, 0);

	/* Room for 200 MiB on a 2 GiB machine: 256 and 224 are refused, 192 fits. */
	reset(2ULL * GIB);
	pool_room = 200ULL * MIB;
	start_pool(2ULL * GIB);
	CHECK(tried_count == 3);
	CHECK(tried[0] == 256 && tried[1] == 224 && tried[2] == 192);
	CHECK(strcmp(last_line, "v3d: buffer pool 192 MiB at 0x10000000\n") == 0);
	expect_state(192ULL * MIB, 0, 0, 192ULL * MIB);

	/* No room at all: 128, 96, 64, then no pool. */
	reset(GIB);
	pool_room = 0;
	start_pool(GIB);
	CHECK(tried_count == 3);
	CHECK(tried[0] == 128 && tried[1] == 96 && tried[2] == 64);
	/* The number is the errno of whichever headers this host build has. */
	snprintf(wanted, sizeof(wanted), "v3d: no buffer pool (%d)\n", ENOMEM);
	CHECK(strcmp(last_line, wanted) == 0);
	expect_state(0, 0, 0, 0);

	/* From 384 MiB there are eleven sizes down to 64. */
	reset(8ULL * GIB);
	pool_room = 0;
	start_pool(8ULL * GIB);
	CHECK(tried_count == 11);
	CHECK(tried[10] == 64);

	/* A refusal that is not a shortage stops at once. */
	reset(2ULL * GIB);
	pool_error = ENOTSUP;
	start_pool(2ULL * GIB);
	CHECK(tried_count == 1);
	CHECK(strncmp(last_line, "v3d: no buffer pool (", 21) == 0);
	expect_state(0, 0, 0, 0);
}

/* The kernel's reserve, and a machine that cannot have it. */
static void
test_reserve(void)
{
	/* One request of 8 MiB. */
	reset(2ULL * GIB);
	start_pool(2ULL * GIB);
	CHECK(reserve_calls == 1);
	CHECK(reserve_bytes == 8U * MIB);

	/* A refusal is not the pool's. */
	reset(2ULL * GIB);
	reserve_error = ENOMEM;
	start_pool(2ULL * GIB);
	CHECK(reserve_calls == 1);
	CHECK(strcmp(last_line, "v3d: buffer pool 256 MiB at 0x10000000\n") == 0);
	expect_state(256ULL * MIB, 0, 0, 256ULL * MIB);
}

/* Without a pool nothing is taken or given. */
static void
test_without_pool(void)
{
	struct kern_pmem run;

	reset(2ULL * GIB);
	CHECK(bcm2711_buffer_pool_take(4096, 4096, 0, &run) == ENOMEM);
	run.paddr = (kern_physaddr_t)POOL_BASE;
	run.size = 4096;
	CHECK(bcm2711_buffer_pool_give(&run) == EINVAL);
	expect_state(0, 0, 0, 0);
}

/* Takes and gives at random against the model. */
static void
test_random(void)
{
	static struct kern_pmem live[LIVE_MAX];
	static uint32_t live_first[LIVE_MAX];
	static uint32_t live_units[LIVE_MAX];
	unsigned live_count;
	uint64_t peak;
	uint64_t used;
	uint64_t run;
	uint64_t longest;
	uint32_t operation;
	uint32_t index;
	uint32_t first;
	uint32_t count;
	uint32_t other;
	size_t bytes;
	size_t alignment;
	struct kern_pmem got;
	int found;
	int error;

	reset(GIB);
	start_pool(GIB);
	memset(model, 0, sizeof(model));
	live_count = 0;
	used = 0;
	peak = 0;

	for (operation = 0; operation < 100000U; operation++) {
		/* Gives a random run back, or takes one. */
		if (live_count == LIVE_MAX || (live_count > 0 && random_below(100) < 48)) {
			index = random_below(live_count);
			for (other = 0; other < live_units[index]; other++)
				model[live_first[index] + other] = 0;
			used -= live_units[index] * UNIT;
			CHECK(bcm2711_buffer_pool_give(&live[index]) == 0);
			CHECK(live[index].size == 0);
			live_count--;
			live[index] = live[live_count];
			live_first[index] = live_first[live_count];
			live_units[index] = live_units[live_count];
		} else {
			bytes = (size_t)(1U + random_below(random_below(16) == 0 ? 8192U : 512U)) * 4096U;
			alignment = (size_t)4096U << random_below(10);
			count = (uint32_t)((bytes + UNIT - 1U) / UNIT);

			/* The model's first aligned free run. */
			found = 0;
			for (first = 0; first + count <= MODEL_UNITS; first++) {
				if ((POOL_BASE + first * UNIT) % alignment != 0)
					continue;
				for (other = 0; other < count; other++) {
					if (model[first + other])
						break;
				}
				if (other == count) {
					found = 1;
					break;
				}
			}

			error = bcm2711_buffer_pool_take(bytes, alignment, DEVICE_LIMIT, &got);
			if (!found) {
				CHECK(error == ENOMEM);
			} else {
				CHECK(error == 0);
				CHECK((uint64_t)got.paddr == POOL_BASE + first * UNIT);
				CHECK(got.size == bytes);
				for (other = 0; other < count; other++)
					model[first + other] = 1;
				used += count * UNIT;
				if (used > peak)
					peak = used;
				live[live_count] = got;
				live_first[live_count] = first;
				live_units[live_count] = count;
				live_count++;
			}
		}

		/* The figures against the model, now and then. */
		if (operation % 64U == 0 || operation > 99900U) {
			run = 0;
			longest = 0;
			for (index = 0; index < MODEL_UNITS; index++) {
				if (model[index]) {
					run = 0;
					continue;
				}
				run++;
				if (run > longest)
					longest = run;
			}
			expect_state(128ULL * MIB, used, peak, longest * UNIT);
		}
	}

	/* Every run goes back and the whole pool is free again. */
	while (live_count > 0) {
		live_count--;
		CHECK(bcm2711_buffer_pool_give(&live[live_count]) == 0);
	}
	expect_state(128ULL * MIB, 0, peak, 128ULL * MIB);
}

/* Checks the limit and each kind of bad give. */
static void
test_limit_and_bad_gives(void)
{
	struct kern_pmem run;
	struct kern_pmem bad;
	uint64_t end;

	reset(GIB);
	start_pool(GIB);
	end = POOL_BASE + 128ULL * MIB;

	/* The limit is the highest address the device can reach: the pool's last byte must be within it. */
	CHECK(bcm2711_buffer_pool_take(4096, 4096, end - 2U, &run) == ENOMEM);
	CHECK(bcm2711_buffer_pool_take(4096, 4096, POOL_BASE + 64ULL * MIB, &run) == ENOMEM);
	CHECK(bcm2711_buffer_pool_take(4096, 4096, end - 1U, &run) == 0);
	CHECK(bcm2711_buffer_pool_give(&run) == 0);
	CHECK(bcm2711_buffer_pool_take(4096, 4096, 0, &run) == 0);
	CHECK(bcm2711_buffer_pool_give(&run) == 0);

	/* A request the pool cannot hold, and none at all. */
	CHECK(bcm2711_buffer_pool_take((size_t)(128ULL * MIB) + 4096U, 4096, 0, &run) == ENOMEM);
	CHECK(bcm2711_buffer_pool_take(0, 4096, 0, &run) == ENOMEM);

	/* Three units taken. */
	CHECK(bcm2711_buffer_pool_take(3U * UNIT, 4096, 0, &run) == 0);
	expect_state(128ULL * MIB, 3U * UNIT, 3U * UNIT, 128ULL * MIB - 3U * UNIT);

	/* Below the pool, above it, off a unit, partly free, too long, empty: nothing changes. */
	bad.paddr = (kern_physaddr_t)(POOL_BASE - UNIT);
	bad.size = UNIT;
	CHECK(bcm2711_buffer_pool_give(&bad) == EINVAL);
	bad.paddr = (kern_physaddr_t)end;
	CHECK(bcm2711_buffer_pool_give(&bad) == EINVAL);
	bad.paddr = run.paddr + 4096U;
	CHECK(bcm2711_buffer_pool_give(&bad) == EINVAL);
	bad.paddr = run.paddr + 2U * UNIT;
	bad.size = 2U * UNIT;
	CHECK(bcm2711_buffer_pool_give(&bad) == EINVAL);
	bad.paddr = (kern_physaddr_t)(end - UNIT);
	CHECK(bcm2711_buffer_pool_give(&bad) == EINVAL);
	bad.paddr = run.paddr;
	bad.size = 0;
	CHECK(bcm2711_buffer_pool_give(&bad) == EINVAL);
	CHECK(bcm2711_buffer_pool_give(NULL) == EINVAL);
	CHECK(bad.paddr == run.paddr);
	expect_state(128ULL * MIB, 3U * UNIT, 3U * UNIT, 128ULL * MIB - 3U * UNIT);

	/* A second give of the same run is refused. */
	bad = run;
	CHECK(bcm2711_buffer_pool_give(&run) == 0);
	CHECK(bcm2711_buffer_pool_give(&bad) == EINVAL);
	expect_state(128ULL * MIB, 0, 3U * UNIT, 128ULL * MIB);
}

/* Checks where buffer.c places a run and where it returns it. */
static void
test_buffers(void)
{
	struct bcm2711_buffer *direct;
	struct bcm2711_buffer *pooled;
	struct bcm2711_buffer *buffer;
	struct kern_pmem all;

	reset(GIB);
	start_pool(GIB);

	/* While the allocator has runs, the pool is left alone. */
	CHECK(bcm2711_buffer_create(1U * MIB, DEVICE_LIMIT, 4096, &direct) == 0);
	CHECK(!direct->pooled);
	expect_state(128ULL * MIB, 0, 0, 128ULL * MIB);

	/* Without a run it comes from the pool: 1 MiB is 16 units. */
	direct_error = ENOMEM;
	CHECK(bcm2711_buffer_create(1U * MIB, DEVICE_LIMIT, 4096, &pooled) == 0);
	CHECK(pooled->pooled);
	CHECK((uint64_t)pooled->memory.paddr == POOL_BASE);
	CHECK(pooled->memory.size == 1U * MIB);
	expect_state(128ULL * MIB, 1U * MIB, 1U * MIB, 127ULL * MIB);

	/* Any other refusal is passed on and the pool is not touched. */
	direct_error = EINVAL;
	CHECK(bcm2711_buffer_create(1U * MIB, DEVICE_LIMIT, 4096, &buffer) == EINVAL);
	CHECK(buffer == NULL);
	direct_error = ENOTSUP;
	CHECK(bcm2711_buffer_create(1U * MIB, DEVICE_LIMIT, 4096, &buffer) == ENOTSUP);
	expect_state(128ULL * MIB, 1U * MIB, 1U * MIB, 127ULL * MIB);

	/* Both without room: the allocator's answer. */
	CHECK(bcm2711_buffer_pool_take((size_t)(127ULL * MIB), 4096, 0, &all) == 0);
	direct_error = ENOMEM;
	CHECK(bcm2711_buffer_create(1U * MIB, DEVICE_LIMIT, 4096, &buffer) == ENOMEM);
	CHECK(bcm2711_buffer_pool_give(&all) == 0);

	/* Each release goes back to its source. */
	CHECK(direct_count == 1);
	bcm2711_buffer_release(direct);
	CHECK(direct_count == 0);
	bcm2711_buffer_release(pooled);
	expect_state(128ULL * MIB, 0, 128ULL * MIB, 128ULL * MIB);
}

/* Checks the steps after an allocation that fail, for both sources. */
static void
test_later_failures(void)
{
	struct bcm2711_buffer *buffer;
	unsigned pooled;

	for (pooled = 0; pooled < 2U; pooled++) {
		reset(GIB);
		start_pool(GIB);
		direct_error = pooled != 0 ? ENOMEM : 0;

		/* No kernel view of the run. */
		view_missing = 1;
		CHECK(bcm2711_buffer_create(1U * MIB, DEVICE_LIMIT, 4096, &buffer) == EFAULT);
		view_missing = 0;
		CHECK(direct_count == 0);
		expect_state(128ULL * MIB, 0, pooled != 0 ? 1U * MIB : 0, 128ULL * MIB);

		/* No uncached view. */
		uncached_error = ENOMEM;
		CHECK(bcm2711_buffer_create_uncached(1U * MIB, DEVICE_LIMIT, 4096, &buffer) == ENOMEM);
		uncached_error = 0;
		CHECK(direct_count == 0);
		expect_state(128ULL * MIB, 0, pooled != 0 ? 1U * MIB : 0, 128ULL * MIB);

		/* A full uncached life: the view is removed, then the run goes back. */
		CHECK(bcm2711_buffer_create_uncached(1U * MIB, DEVICE_LIMIT, 4096, &buffer) == 0);
		CHECK(buffer->uncached);
		CHECK(buffer->pooled == (pooled != 0));
		bcm2711_buffer_retain(buffer);
		bcm2711_buffer_release(buffer);
		CHECK(uncached_views == 1);
		bcm2711_buffer_release(buffer);
		CHECK(uncached_views == 0);
		CHECK(direct_count == 0);
		expect_state(128ULL * MIB, 0, pooled != 0 ? 1U * MIB : 0, 128ULL * MIB);
	}
}

/*
 * Checks that a new buffer's run is zero to its last byte and nothing past it
 * is written, from both sources.  A pool's run is used again and again without
 * going back to the kernel, so a byte left over would show one process what
 * another drew.
 */
static void
test_zeroed(void)
{
	struct bcm2711_buffer *buffer;
	size_t rounded;
	size_t index;
	unsigned pooled;

	/* 1 MiB and 100 bytes round up to one page more than 1 MiB. */
	rounded = 1U * MIB + 4096U;
	for (pooled = 0; pooled < 2U; pooled++) {
		reset(GIB);
		start_pool(GIB);
		direct_error = pooled != 0 ? ENOMEM : 0;

		/* The run holds other bytes before it is given out. */
		memset(arena, 0xa5, sizeof(arena));
		CHECK(bcm2711_buffer_create(1U * MIB + 100U, DEVICE_LIMIT, 4096, &buffer) == 0);
		CHECK(buffer->pooled == (pooled != 0));
		CHECK(buffer->memory.size == rounded);
		for (index = 0; index < rounded; index++) {
			if (arena[index] != 0)
				FAIL("byte %zu is not zero (pooled %u)", index, pooled);
		}
		CHECK(arena[rounded] == 0xa5);
		bcm2711_buffer_release(buffer);
	}
}

/* Checks the text hw.gpu.v3d.pool reports. */
static void
test_text(void)
{
	struct kern_pmem run;
	char text[KERN_GPU_POOL_MAX];
	size_t length;

	/* Without a pool every figure is 0. */
	reset(GIB);
	pool_room = 0;
	start_pool(GIB);
	CHECK(pool_reader != NULL);
	length = pool_reader(text, sizeof(text));
	CHECK(strcmp(text, "pool_kib=0 used_kib=0 peak_kib=0 longest_kib=0 snapshot_kib=0") == 0);
	CHECK(length == strlen(text));

	/* Three units of a 128 MiB pool are 192 KiB; 131072 - 192 is 130880. */
	reset(GIB);
	start_pool(GIB);
	CHECK(bcm2711_buffer_pool_take(3U * UNIT, 4096, 0, &run) == 0);

	/* The renderer's copies are told beside the pool, rounded down to KiB. */
	bcm2711_buffer_pool_snapshots(2U * MIB + 100U);
	length = pool_reader(text, sizeof(text));
	CHECK(strcmp(text, "pool_kib=131072 used_kib=192 peak_kib=192 longest_kib=130880 snapshot_kib=2048") == 0);
	CHECK(length == strlen(text));
	CHECK(bcm2711_buffer_pool_give(&run) == 0);
}
