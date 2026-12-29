/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the minimum buffer-cache share in src/kern/block/cache.c.
 *
 * Links the real src/kern/block/cache.c with host stubs for the HAL,
 * locking, VM free-memory estimate, and clean-cache reclaimers.  Verifies
 * that buffer data and metadata classes retain their minimum reserve share
 * when mandatory allocations push total cache ownership above the soft
 * target, that the physical free-memory floor continues to govern every
 * optional reservation unchanged, that share exhaustion and release behave
 * consistently, that random sequences never admit a reservation below the
 * physical floor, and that below-target, mandatory, and overflow behavior
 * remain unchanged.
 */

#include <hal/hal.h>
#include <kern/buf.h>
#include <kern/cache-memory.h>
#include <kern/io-scratch.h>
#include <kern/kcrt.h>
#include <kern/lock.h>
#include <kern/page.h>
#include <kern/vm-reclaim.h>
#include <uapi/errno.h>
#include <stdio.h>

void abort(void);

#define ONE_KIB			((uint64_t)1024U)
#define ONE_MIB			(ONE_KIB * 1024U)
#define MANAGED_BYTES		(2048U * ONE_MIB)
#define EXPECTED_TARGET		(1024U * ONE_MIB)
#define EXPECTED_FLOOR		(32U * ONE_MIB)
#define READAHEAD_LINE		(32U * ONE_KIB)
#define MAX_ADMIT_PROBE		(64U * ONE_MIB)
#define RANDOM_STEPS		100000U
#define MAX_PENDING_ENTRIES	16U
#define MAX_RESIDENT_ENTRIES	128U

/* One pending or resident allocation tracked by the randomized shadow model. */
struct tracked_entry {
	enum cache_memory_kind kind;
	size_t bytes;
};

/* Checks one invariant, aborting with its source location on failure. */
#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* Total physical RAM reported by hal_get_memstat during initialization. */
static uint64_t stub_managed_bytes;

/* Current free physical bytes reported by both the HAL and the VM estimate. */
static uint64_t stub_free_bytes;

/* Count of checks executed across all scenarios. */
static uint64_t total_checks;

/* State for the deterministic pseudo-random generator used by the fuzz test. */
static uint64_t rng_state;

static uint64_t next_random(void);
static void check_all_zero(void);
static void check_stats_match(const uint64_t resident[CACHE_MEMORY_KINDS], const uint64_t pending[CACHE_MEMORY_KINDS], uint64_t refusals);
static uint64_t drain_optional_lines(enum cache_memory_kind kind, size_t line_bytes, uint64_t free_start, uint64_t cap);
static void test_above_target_share(void);
static void test_low_memory_unchanged(void);
static void test_random_floor_invariants(void);
static void test_within_target_and_mandatory(void);

/*
 * Reports simulated physical RAM totals and free bytes to cache.c.
 */
void
hal_get_memstat(
	struct hal_memstat *memory)
{
	/* Fills only the physical totals read by the cache budget code. */
	kern_memset(memory, 0, sizeof(*memory));
	memory->physical_total = stub_managed_bytes;
	memory->physical_free = stub_free_bytes;
}

/*
 * Aborts immediately when cache.c reports an internal accounting invariant break.
 */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	/* Prints the kernel fatal location and stops the test run. */
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

/*
 * Stubs interrupt disable for single-threaded host execution.
 */
bool
hal_irq_disable(
	void)
{
	/* Reports interrupts previously disabled so unlock does nothing. */
	return false;
}

/*
 * Stubs interrupt enable for single-threaded host execution.
 */
void
hal_irq_enable(
	void)
{
	/* Single-threaded host runs have no hardware interrupts. */
}

/*
 * Initializes a mutex record without kernel scheduler state.
 */
int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	/* Clears the mutex and records its metadata. */
	kern_memset(mutex, 0, sizeof(*mutex));
	mutex->guard.rank = rank;
	mutex->guard.name = name;

	/* Succeeded. */
	return 0;
}

/*
 * Acquires a stub mutex in single-threaded host execution.
 */
void
mutex_lock(
	struct mutex *mutex)
{
	/* Marks the mutex held to detect accidental recursion. */
	CHECK(mutex->locked == 0);
	mutex->locked = 1;
}

/*
 * Releases a stub mutex in single-threaded host execution.
 */
void
mutex_unlock(
	struct mutex *mutex)
{
	/* Verifies the mutex was held before clearing it. */
	CHECK(mutex->locked == 1);
	mutex->locked = 0;
}

/*
 * Returns the simulated physical free-memory estimate to cache.c.
 */
uint64_t
vm_free_bytes_estimate(
	void)
{
	/* Reports the current free-memory level set by the active test case. */
	return stub_free_bytes;
}

/*
 * Stubs clean file-page reclaim for standalone cache.c host testing.
 */
size_t
vm_object_reclaim_clean(
	size_t target)
{
	/* Standalone cache-share unit checks do not reclaim VM objects. */
	(void)target;
	return 0;
}

/*
 * Stubs clean buffer reclaim for standalone cache.c host testing.
 */
size_t
buf_reclaim(
	size_t target,
	unsigned flags)
{
	/* Standalone cache-share unit checks do not reclaim buffers. */
	(void)target;
	(void)flags;
	return 0;
}

/*
 * Stubs worker scratch allocation for standalone cache.c linkage.
 */
int
io_scratch_alloc(
	size_t size,
	struct io_scratch *result)
{
	/* Unused by cache-share tests; fails cleanly if ever reached. */
	(void)size;
	(void)result;
	return HAL_ERR_NOMEM;
}

/*
 * Stubs worker scratch release for standalone cache.c linkage.
 */
int
io_scratch_free(
	struct io_scratch *scratch)
{
	/* Unused by cache-share tests; reports success. */
	(void)scratch;
	return HAL_OK;
}

/*
 * Runs every cache-share admission and floor test scenario.
 */
int
main(
	void)
{
	struct cache_memory_stats stats;

	/* Initializes the real cache budget for a 2048 MiB machine. */
	stub_managed_bytes = MANAGED_BYTES;
	stub_free_bytes = 512U * ONE_MIB;
	cache_memory_init();

	/* Verifies the derived target (1024 MiB) and reserve floor (32 MiB). */
	cache_memory_get_stats(&stats);
	CHECK(stats.initialized == 1);
	CHECK(stats.managed_bytes == MANAGED_BYTES);
	CHECK(stats.target_bytes == EXPECTED_TARGET);
	CHECK(stats.reserve_bytes == EXPECTED_FLOOR);
	total_checks += 4;

	/* Verifies over-target buffer share admission and release. */
	test_above_target_share();
	check_all_zero();

	/* Verifies low-memory admission and refusals stay unchanged. */
	test_low_memory_unchanged();
	check_all_zero();

	/* Verifies floor and accounting invariants over 100,000 random operations. */
	test_random_floor_invariants();
	check_all_zero();

	/* Verifies below-target, mandatory, overflow, and target-resize paths. */
	test_within_target_and_mandatory();
	check_all_zero();

	/* Reports check count and overall PASS line. */
	printf("checks: %llu\n", (unsigned long long)total_checks);
	printf("cache-memory-share-host-test: PASS\n");
	fflush(NULL);

	/* Succeeded. */
	return 0;
}

/* Advances the 64-bit xorshift generator and returns the next value. */
static uint64_t
next_random(
	void)
{
	uint64_t value;

	/* Mixes the state with standard xorshift64 shifts. */
	value = rng_state;
	value ^= value << 13;
	value ^= value >> 7;
	value ^= value << 17;
	rng_state = value;

	/* Succeeded: returns the next pseudo-random word. */
	return value;
}

/* Verifies that every resident and pending cache counter has returned to zero. */
static void
check_all_zero(
	void)
{
	struct cache_memory_stats stats;
	unsigned kind;

	/* Reads the full accounting snapshot. */
	cache_memory_get_stats(&stats);
	CHECK(stats.resident_bytes == 0);
	CHECK(stats.pending_bytes == 0);
	total_checks += 2;

	/* Verifies every individual cache class has zero resident and pending bytes. */
	for (kind = 0; kind < CACHE_MEMORY_KINDS; kind++) {
		CHECK(stats.usage[kind].resident_bytes == 0);
		CHECK(stats.usage[kind].pending_bytes == 0);
		total_checks += 2;
	}
}

/* Compares cache.c's live stats against the shadow model's exact totals. */
static void
check_stats_match(
	const uint64_t resident[CACHE_MEMORY_KINDS],
	const uint64_t pending[CACHE_MEMORY_KINDS],
	uint64_t refusals)
{
	struct cache_memory_stats stats;
	uint64_t total_resident;
	uint64_t total_pending;
	unsigned kind;

	/* Samples the live accounting state. */
	cache_memory_get_stats(&stats);

	/* Sums each class and checks per-class values. */
	total_resident = 0;
	total_pending = 0;
	for (kind = 0; kind < CACHE_MEMORY_KINDS; kind++) {
		CHECK(stats.usage[kind].resident_bytes == resident[kind]);
		CHECK(stats.usage[kind].pending_bytes == pending[kind]);
		total_resident += resident[kind];
		total_pending += pending[kind];
	}

	/* Verifies aggregate totals and refusal count. */
	CHECK(stats.resident_bytes == total_resident);
	CHECK(stats.pending_bytes == total_pending);
	CHECK(stats.refusals == refusals);
	total_checks += (uint64_t)CACHE_MEMORY_KINDS * 2U + 3U;
}

/* Repeatedly reserves and commits optional lines until refused or capped. */
static uint64_t
drain_optional_lines(
	enum cache_memory_kind kind,
	size_t line_bytes,
	uint64_t free_start,
	uint64_t cap)
{
	uint64_t admitted;
	int error;

	/* Starts from the requested physical free-memory level. */
	stub_free_bytes = free_start;
	admitted = 0;

	/* Reserves and commits one line at a time until optional admission refuses. */
	while (admitted < cap) {
		error = cache_memory_reserve(kind, line_bytes, 1);
		if (error != 0) {
			CHECK(error == ENOMEM);
			total_checks++;
			break;
		}

		/* Commits the admitted line and deducts its physical backing. */
		cache_memory_commit(kind, line_bytes);
		CHECK(stub_free_bytes >= line_bytes);
		stub_free_bytes -= line_bytes;
		admitted += line_bytes;
		total_checks++;
	}

	/* Succeeded: reports total optional bytes admitted. */
	return admitted;
}

/* Verifies buffer share admission above target, class isolation, and share reuse. */
static void
test_above_target_share(
	void)
{
	static const uint64_t free_cases[3] = { 278U, 146U, 40U };
	static const uint64_t expect_cases[3] = { 32U, 32U, 8U };
	static const enum cache_memory_kind non_buffer[5] = {
		CACHE_MEMORY_FILE_DATA,
		CACHE_MEMORY_FILE_META,
		CACHE_MEMORY_IO_POOL,
		CACHE_MEMORY_DMA,
		CACHE_MEMORY_WORKER
	};
	struct cache_memory_stats before;
	struct cache_memory_stats after;
	uint64_t admitted;
	uint64_t meta_admitted;
	uint64_t free_start;
	uint64_t expected;
	unsigned index;
	unsigned other;
	int error;

	/* Drives total ownership above the 1024 MiB target with 1100 MiB of file pages. */
	error = cache_memory_reserve(CACHE_MEMORY_FILE_DATA, 1100U * ONE_MIB, 0);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_FILE_DATA, 1100U * ONE_MIB);
	total_checks++;

	/* Verifies admitted read-ahead lines at 278, 146, and 40 MiB free. */
	for (index = 0; index < 3U; index++) {
		free_start = free_cases[index] * ONE_MIB;
		expected = expect_cases[index] * ONE_MIB;

		/* Admits 32 KiB buffer-data read-ahead lines up to share or floor. */
		admitted = drain_optional_lines(CACHE_MEMORY_BUF_DATA,
						READAHEAD_LINE,
						free_start,
						MAX_ADMIT_PROBE);
		CHECK(admitted == expected);
		CHECK(stub_free_bytes >= EXPECTED_FLOOR);
		total_checks += 2;

		/* Verifies non-buffer optional requests are still refused above target. */
		for (other = 0; other < 5U; other++) {
			cache_memory_get_stats(&before);
			error = cache_memory_reserve(non_buffer[other], KERN_PAGE_SIZE, 1);
			CHECK(error == ENOMEM);
			cache_memory_get_stats(&after);
			CHECK(after.refusals == before.refusals + 1U);
			total_checks += 2;
		}

		/* Tests buffer-metadata independence and share exhaustion at 278 MiB free. */
		if (index == 0U) {
			/* Refuses a buffer-data request once its 32 MiB share is full. */
			cache_memory_get_stats(&before);
			error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, KERN_PAGE_SIZE, 1);
			CHECK(error == ENOMEM);
			cache_memory_get_stats(&after);
			CHECK(after.refusals == before.refusals + 1U);
			CHECK(after.usage[CACHE_MEMORY_BUF_DATA].resident_bytes == EXPECTED_FLOOR);
			total_checks += 3;

			/* Releases 64 KiB and admits two fresh 32 KiB lines back into the share. */
			cache_memory_release(CACHE_MEMORY_BUF_DATA, 2U * READAHEAD_LINE);
			stub_free_bytes += 2U * READAHEAD_LINE;
			error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, READAHEAD_LINE, 1);
			CHECK(error == 0);
			cache_memory_commit(CACHE_MEMORY_BUF_DATA, READAHEAD_LINE);
			stub_free_bytes -= READAHEAD_LINE;

			/* Fills the remaining 32 KiB of the released space. */
			error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, READAHEAD_LINE, 1);
			CHECK(error == 0);
			cache_memory_commit(CACHE_MEMORY_BUF_DATA, READAHEAD_LINE);
			stub_free_bytes -= READAHEAD_LINE;

			/* Refuses the next page once the share is full again. */
			error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, KERN_PAGE_SIZE, 1);
			CHECK(error == ENOMEM);
			total_checks += 3;

			/* Reserves 64 KiB as pending and verifies pending bytes consume the share. */
			cache_memory_release(CACHE_MEMORY_BUF_DATA, 2U * READAHEAD_LINE);
			stub_free_bytes += 2U * READAHEAD_LINE;
			error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, 2U * READAHEAD_LINE, 1);
			CHECK(error == 0);

			/* Refuses an additional page while the 64 KiB reservation stays pending. */
			error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, KERN_PAGE_SIZE, 1);
			CHECK(error == ENOMEM);

			/* Cancels the pending reservation and re-admits it cleanly. */
			cache_memory_cancel(CACHE_MEMORY_BUF_DATA, 2U * READAHEAD_LINE);
			error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, 2U * READAHEAD_LINE, 1);
			CHECK(error == 0);
			cache_memory_commit(CACHE_MEMORY_BUF_DATA, 2U * READAHEAD_LINE);
			stub_free_bytes -= 2U * READAHEAD_LINE;
			total_checks += 3;

			/* Verifies buffer metadata has its own independent 32 MiB share. */
			meta_admitted = drain_optional_lines(CACHE_MEMORY_BUF_META,
							     READAHEAD_LINE,
							     stub_free_bytes,
							     MAX_ADMIT_PROBE);
			CHECK(meta_admitted == EXPECTED_FLOOR);
			cache_memory_release(CACHE_MEMORY_BUF_META, meta_admitted);
			stub_free_bytes += meta_admitted;
			total_checks++;
		}

		/* Releases all buffer-data lines admitted in this free-memory case. */
		cache_memory_release(CACHE_MEMORY_BUF_DATA, admitted);
	}

	/* Releases the mandatory file pages. */
	cache_memory_release(CACHE_MEMORY_FILE_DATA, 1100U * ONE_MIB);
}

/* Verifies low-memory admission and refusals at 33, 32, 20, 5, and 0 MiB free. */
static void
test_low_memory_unchanged(
	void)
{
	static const uint64_t free_levels[5] = { 33U, 32U, 20U, 5U, 0U };
	static const uint64_t below_expect[5] = { 1U, 0U, 0U, 0U, 0U };
	static const enum cache_memory_kind kinds[4] = {
		CACHE_MEMORY_BUF_DATA,
		CACHE_MEMORY_BUF_META,
		CACHE_MEMORY_FILE_DATA,
		CACHE_MEMORY_FILE_META
	};
	struct cache_memory_stats before;
	struct cache_memory_stats after;
	uint64_t admitted;
	uint64_t free_start;
	unsigned level;
	unsigned kind_index;
	int error;

	/* Establishes below-target ownership so low-memory behavior matches baseline. */
	error = cache_memory_reserve(CACHE_MEMORY_FILE_DATA, 512U * ONE_MIB, 0);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_FILE_DATA, 512U * ONE_MIB);
	total_checks++;

	/* Checks each low-memory free level below target. */
	for (level = 0; level < 5U; level++) {
		free_start = free_levels[level] * ONE_MIB;

		/* Tests buffer and file classes at this low-memory level. */
		for (kind_index = 0; kind_index < 4U; kind_index++) {
			admitted = drain_optional_lines(kinds[kind_index],
							READAHEAD_LINE,
							free_start,
							MAX_ADMIT_PROBE);
			CHECK(admitted == below_expect[level] * ONE_MIB);
			if (free_start >= EXPECTED_FLOOR)
				CHECK(stub_free_bytes >= EXPECTED_FLOOR);

			/* Confirms the next page is refused with ENOMEM and counted. */
			cache_memory_get_stats(&before);
			error = cache_memory_reserve(kinds[kind_index], KERN_PAGE_SIZE, 1);
			CHECK(error == ENOMEM);
			cache_memory_get_stats(&after);
			CHECK(after.refusals == before.refusals + 1U);
			total_checks += 3;

			/* Returns any admitted bytes before the next class. */
			if (admitted != 0)
				cache_memory_release(kinds[kind_index], admitted);
		}
	}

	/* Reserves half of the 1 MiB headroom above floor as pending. */
	stub_free_bytes = 33U * ONE_MIB;
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, 512U * ONE_KIB, 1);
	CHECK(error == 0);

	/* Refuses a second pending reservation that would cross below floor. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, 512U * ONE_KIB + KERN_PAGE_SIZE, 1);
	CHECK(error == ENOMEM);

	/* Admits a second pending reservation that fills the remaining 512 KiB exactly. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, 512U * ONE_KIB, 1);
	CHECK(error == 0);

	/* Refuses any further page once pending bytes reach free minus floor. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, KERN_PAGE_SIZE, 1);
	CHECK(error == ENOMEM);

	/* Cancels the pending reservations and releases the below-target file pages. */
	cache_memory_cancel(CACHE_MEMORY_BUF_DATA, 512U * ONE_KIB);
	cache_memory_cancel(CACHE_MEMORY_BUF_DATA, 512U * ONE_KIB);
	total_checks += 4;
	cache_memory_release(CACHE_MEMORY_FILE_DATA, 512U * ONE_MIB);

	/* Checks above-target low memory with completely empty buffer shares. */
	error = cache_memory_reserve(CACHE_MEMORY_FILE_DATA, 1100U * ONE_MIB, 0);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_FILE_DATA, 1100U * ONE_MIB);
	total_checks++;

	/* Refuses buffer-data requests crossing 32 MiB floor at 33 MiB free with empty share. */
	stub_free_bytes = 33U * ONE_MIB;
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, ONE_MIB + KERN_PAGE_SIZE, 1);
	CHECK(error == ENOMEM);

	/* Refuses buffer-metadata requests crossing 32 MiB floor at 33 MiB free with empty share. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_META, 2U * ONE_MIB, 1);
	CHECK(error == ENOMEM);
	total_checks += 2;

	/* At 33 MiB free above target, buffer data admits at most 1 MiB (never below floor). */
	admitted = drain_optional_lines(CACHE_MEMORY_BUF_DATA,
					READAHEAD_LINE,
					33U * ONE_MIB,
					MAX_ADMIT_PROBE);
	CHECK(admitted == ONE_MIB);
	CHECK(stub_free_bytes == EXPECTED_FLOOR);
	cache_memory_release(CACHE_MEMORY_BUF_DATA, admitted);
	total_checks += 2;

	/* At 32, 20, 5, and 0 MiB free above target, every class admits zero bytes. */
	for (level = 1U; level < 5U; level++) {
		free_start = free_levels[level] * ONE_MIB;

		/* Refuses one optional page for every class even with empty shares. */
		for (kind_index = 0; kind_index < 4U; kind_index++) {
			stub_free_bytes = free_start;
			cache_memory_get_stats(&before);
			error = cache_memory_reserve(kinds[kind_index], KERN_PAGE_SIZE, 1);
			CHECK(error == ENOMEM);
			cache_memory_get_stats(&after);
			CHECK(after.refusals == before.refusals + 1U);
			total_checks += 2;
		}
	}

	/* Releases the mandatory file pages. */
	cache_memory_release(CACHE_MEMORY_FILE_DATA, 1100U * ONE_MIB);
}

/* Exercises 100,000 random reserve/commit/cancel/release steps against all invariants. */
static void
test_random_floor_invariants(
	void)
{
	struct tracked_entry pending_list[MAX_PENDING_ENTRIES];
	struct tracked_entry resident_list[MAX_RESIDENT_ENTRIES];
	uint64_t shadow_resident[CACHE_MEMORY_KINDS];
	uint64_t shadow_pending[CACHE_MEMORY_KINDS];
	struct cache_memory_stats initial_stats;
	uint64_t shadow_total_resident;
	uint64_t shadow_total_pending;
	uint64_t shadow_refusals;
	uint64_t above_buf_admits;
	uint64_t above_buf_share_refusals;
	uint64_t above_other_refusals;
	uint64_t floor_refusals;
	uint64_t below_admits;
	uint64_t mandatory_admits;
	uint64_t step;
	uint64_t word;
	uint64_t choice;
	uint64_t current;
	uint64_t own;
	size_t bytes;
	unsigned pending_count;
	unsigned resident_count;
	unsigned action;
	unsigned slot;
	unsigned drain_index;
	unsigned free_bucket;
	enum cache_memory_kind kind;
	enum cache_memory_kind drain_kind;
	int optional;
	int expect_refused;
	int over_target;
	int is_buffer;
	int within_share;
	int floor_blocked;
	int error;

	/* Seeds the generator and initializes the shadow accounting model. */
	rng_state = 0x5A3D19C7B24E8F11ULL;
	kern_memset(shadow_resident, 0, sizeof(shadow_resident));
	kern_memset(shadow_pending, 0, sizeof(shadow_pending));
	cache_memory_get_stats(&initial_stats);
	shadow_total_resident = 0;
	shadow_total_pending = 0;
	shadow_refusals = initial_stats.refusals;
	pending_count = 0;
	resident_count = 0;
	above_buf_admits = 0;
	above_buf_share_refusals = 0;
	above_other_refusals = 0;
	floor_refusals = 0;
	below_admits = 0;
	mandatory_admits = 0;

	/* Runs 100,000 mixed reserve, commit, cancel, and release operations. */
	for (step = 0; step < RANDOM_STEPS; step++) {
		word = next_random();

		/* Selects a wide distribution of free-memory levels including near-floor edges. */
		free_bucket = (unsigned)(word % 10U);
		word = next_random();
		if (free_bucket == 0U) {
			stub_free_bytes = 0;
		} else if (free_bucket == 1U) {
			stub_free_bytes = (word % 32U) * ONE_MIB;
		} else if (free_bucket == 2U) {
			stub_free_bytes = EXPECTED_FLOOR;
		} else if (free_bucket == 3U) {
			stub_free_bytes = EXPECTED_FLOOR + (word % 64U) * KERN_PAGE_SIZE;
		} else if (free_bucket == 4U) {
			stub_free_bytes = 33U * ONE_MIB;
		} else if (free_bucket == 5U) {
			stub_free_bytes = 40U * ONE_MIB;
		} else if (free_bucket == 6U) {
			stub_free_bytes = 146U * ONE_MIB;
		} else if (free_bucket == 7U) {
			stub_free_bytes = 278U * ONE_MIB;
		} else {
			stub_free_bytes = (word % 1536U) * ONE_MIB;
		}

		/* Picks a balanced reserve, commit, cancel, or release action. */
		action = (unsigned)(next_random() % 10U);
		if (action < 4U && pending_count < MAX_PENDING_ENTRIES) {
			/* Chooses a random class and optionality. */
			kind = (enum cache_memory_kind)(next_random() % CACHE_MEMORY_KINDS);
			choice = next_random();
			optional = 1;
			if (kind == CACHE_MEMORY_FILE_DATA && (choice % 3U) == 0U)
				optional = 0;
			else if ((choice % 16U) == 0U)
				optional = 0;

			/* Selects request sizes tuned to cross target, share, and floor boundaries. */
			word = next_random();
			if ((word % 25U) == 0U) {
				bytes = 0;
			} else if (kind == CACHE_MEMORY_FILE_DATA && !optional) {
				bytes = (size_t)(((word >> 4) % 900U + 512U) * ONE_MIB);
			} else if ((kind == CACHE_MEMORY_BUF_DATA || kind == CACHE_MEMORY_BUF_META) &&
				   (word % 4U) == 0U) {
				bytes = (size_t)(((word >> 4) % 40U + 1U) * ONE_MIB);
			} else if (kind == CACHE_MEMORY_BUF_DATA || kind == CACHE_MEMORY_BUF_META) {
				bytes = (size_t)(((word >> 4) % 1024U + 1U) * KERN_PAGE_SIZE);
			} else if ((word % 4U) == 0U) {
				bytes = (size_t)(((word >> 4) % 16U + 1U) * ONE_MIB);
			} else {
				bytes = (size_t)(((word >> 4) % 128U + 1U) * KERN_PAGE_SIZE);
			}

			/* Computes the expected admission result under the buffer-share policy. */
			current = shadow_total_resident + shadow_total_pending;
			expect_refused = 0;
			over_target = 0;
			within_share = 0;
			floor_blocked = 0;
			is_buffer = 0;
			if (kind == CACHE_MEMORY_BUF_DATA || kind == CACHE_MEMORY_BUF_META)
				is_buffer = 1;

			/* Checks total counter overflow. */
			if (bytes > UINT64_MAX - current)
				expect_refused = 1;

			/* Evaluates optional target, minimum share, and physical floor gates. */
			if (optional) {
				if (current > EXPECTED_TARGET ||
				    bytes > EXPECTED_TARGET - current)
					over_target = 1;

				/* Computes whether a buffer class stays within its minimum share. */
				own = shadow_resident[kind] + shadow_pending[kind];
				if (is_buffer &&
				    own <= EXPECTED_FLOOR &&
				    bytes <= EXPECTED_FLOOR - own)
					within_share = 1;

				/* Marks over-target requests outside the buffer share refused. */
				if (over_target && !within_share)
					expect_refused = 1;

				/* Marks any request breaching the physical free-memory floor refused. */
				if (stub_free_bytes < EXPECTED_FLOOR ||
				    shadow_total_pending > stub_free_bytes - EXPECTED_FLOOR ||
				    bytes > stub_free_bytes - EXPECTED_FLOOR - shadow_total_pending) {
					floor_blocked = 1;
					expect_refused = 1;
				}
			}

			/* Calls the real cache_memory_reserve and validates both policy and floor. */
			error = cache_memory_reserve(kind, bytes, optional);
			if (expect_refused) {
				CHECK(error == ENOMEM);
				shadow_refusals++;
				if (floor_blocked)
					floor_refusals++;
				else if (over_target && is_buffer)
					above_buf_share_refusals++;
				else if (over_target)
					above_other_refusals++;
			} else {
				CHECK(error == 0);

				/* Guarantees no admitted optional reservation can dip below floor. */
				if (optional) {
					CHECK(stub_free_bytes >= EXPECTED_FLOOR);
					CHECK(shadow_total_pending <= stub_free_bytes - EXPECTED_FLOOR);
					CHECK(bytes <= stub_free_bytes - EXPECTED_FLOOR - shadow_total_pending);
					if (over_target)
						above_buf_admits++;
					else
						below_admits++;
				} else {
					mandatory_admits++;
				}

				/* Records the admitted pending entry in the shadow table. */
				pending_list[pending_count].kind = kind;
				pending_list[pending_count].bytes = bytes;
				pending_count++;
				shadow_pending[kind] += bytes;
				shadow_total_pending += bytes;
			}

			/* Accounts the reservation step in the check total. */
			total_checks++;
		} else if (action < 7U && pending_count > 0 && resident_count < MAX_RESIDENT_ENTRIES) {
			/* Commits a randomly chosen pending entry and moves it to the resident list. */
			slot = (unsigned)(next_random() % pending_count);
			kind = pending_list[slot].kind;
			bytes = pending_list[slot].bytes;
			cache_memory_commit(kind, bytes);
			pending_count--;
			pending_list[slot] = pending_list[pending_count];
			resident_list[resident_count].kind = kind;
			resident_list[resident_count].bytes = bytes;
			resident_count++;
			shadow_pending[kind] -= bytes;
			shadow_total_pending -= bytes;
			shadow_resident[kind] += bytes;
			shadow_total_resident += bytes;
		} else if (action < 8U && pending_count > 0) {
			/* Cancels a randomly chosen pending entry and removes it from the shadow list. */
			slot = (unsigned)(next_random() % pending_count);
			kind = pending_list[slot].kind;
			bytes = pending_list[slot].bytes;
			cache_memory_cancel(kind, bytes);
			pending_count--;
			pending_list[slot] = pending_list[pending_count];
			shadow_pending[kind] -= bytes;
			shadow_total_pending -= bytes;
		} else if (resident_count > 0) {
			/* Releases a randomly chosen resident entry and removes it from the shadow list. */
			slot = (unsigned)(next_random() % resident_count);
			kind = resident_list[slot].kind;
			bytes = resident_list[slot].bytes;
			cache_memory_release(kind, bytes);
			resident_count--;
			resident_list[slot] = resident_list[resident_count];
			shadow_resident[kind] -= bytes;
			shadow_total_resident -= bytes;
		}

		/* Periodically drains one random class to sweep across share and target boundaries. */
		if ((step & 511U) == 511U) {
			drain_kind = (enum cache_memory_kind)(next_random() % CACHE_MEMORY_KINDS);
			drain_index = 0;
			while (drain_index < resident_count) {
				if (resident_list[drain_index].kind == drain_kind) {
					bytes = resident_list[drain_index].bytes;
					cache_memory_release(drain_kind, bytes);
					resident_count--;
					resident_list[drain_index] = resident_list[resident_count];
					shadow_resident[drain_kind] -= bytes;
					shadow_total_resident -= bytes;
				} else {
					drain_index++;
				}
			}
		}

		/* Periodically verifies full per-class accounting equality. */
		if ((step & 1023U) == 0U)
			check_stats_match(shadow_resident, shadow_pending, shadow_refusals);
	}

	/* Prints randomized regime counts for test log inspection. */
	printf("random: above_buf_admits=%llu above_buf_share_refusals=%llu "
	       "above_other_refusals=%llu floor_refusals=%llu below_admits=%llu "
	       "mandatory_admits=%llu\n",
	       (unsigned long long)above_buf_admits,
	       (unsigned long long)above_buf_share_refusals,
	       (unsigned long long)above_other_refusals,
	       (unsigned long long)floor_refusals,
	       (unsigned long long)below_admits,
	       (unsigned long long)mandatory_admits);

	/* Confirms the randomized run exercised every major admission and refusal path. */
	CHECK(above_buf_admits > 0);
	CHECK(above_buf_share_refusals > 0);
	CHECK(above_other_refusals > 0);
	CHECK(floor_refusals > 0);
	CHECK(below_admits > 0);
	CHECK(mandatory_admits > 0);
	total_checks += 6;

	/* Drains every remaining pending entry back to zero. */
	while (pending_count > 0) {
		pending_count--;
		kind = pending_list[pending_count].kind;
		bytes = pending_list[pending_count].bytes;
		cache_memory_cancel(kind, bytes);
		shadow_pending[kind] -= bytes;
	}

	/* Drains every remaining resident entry back to zero. */
	while (resident_count > 0) {
		resident_count--;
		kind = resident_list[resident_count].kind;
		bytes = resident_list[resident_count].bytes;
		cache_memory_release(kind, bytes);
		shadow_resident[kind] -= bytes;
	}

	/* Checks that the final accounting matches the emptied shadow model. */
	check_stats_match(shadow_resident, shadow_pending, shadow_refusals);
}

/* Verifies below-target admission, mandatory reservations, overflow guards, and target updates. */
static void
test_within_target_and_mandatory(
	void)
{
	struct cache_memory_stats stats;
	int error;

	/* Fills file data below the 1024 MiB target. */
	stub_free_bytes = 1500U * ONE_MIB;
	error = cache_memory_reserve(CACHE_MEMORY_FILE_DATA, 500U * ONE_MIB, 1);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_FILE_DATA, 500U * ONE_MIB);

	/* Allows buffer data well past its 32 MiB minimum share while total stays within target. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, 500U * ONE_MIB, 1);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_BUF_DATA, 500U * ONE_MIB);

	/* Fills the remaining 24 MiB to hit the 1024 MiB target exactly. */
	error = cache_memory_reserve(CACHE_MEMORY_FILE_META, 24U * ONE_MIB, 1);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_FILE_META, 24U * ONE_MIB);
	total_checks += 3;

	/* Refuses file metadata once total ownership reaches the 1024 MiB target. */
	error = cache_memory_reserve(CACHE_MEMORY_FILE_META, KERN_PAGE_SIZE, 1);
	CHECK(error == ENOMEM);

	/* Refuses buffer data because its own usage already exceeds its 32 MiB minimum share. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, KERN_PAGE_SIZE, 1);
	CHECK(error == ENOMEM);

	/* Still admits buffer metadata within its empty 32 MiB minimum share. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_META, KERN_PAGE_SIZE, 1);
	CHECK(error == 0);
	cache_memory_cancel(CACHE_MEMORY_BUF_META, KERN_PAGE_SIZE);
	total_checks += 3;

	/* Rejects arithmetic overflow for an optional reservation. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, SIZE_MAX, 1);
	CHECK(error == ENOMEM);

	/* Rejects arithmetic overflow for a mandatory reservation. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, SIZE_MAX, 0);
	CHECK(error == ENOMEM);
	total_checks += 2;

	/* Releases below-target allocations. */
	cache_memory_release(CACHE_MEMORY_FILE_META, 24U * ONE_MIB);
	cache_memory_release(CACHE_MEMORY_BUF_DATA, 500U * ONE_MIB);
	cache_memory_release(CACHE_MEMORY_FILE_DATA, 500U * ONE_MIB);

	/* Allows mandatory file-data reservations even with zero free memory above target. */
	stub_free_bytes = 0;
	error = cache_memory_reserve(CACHE_MEMORY_FILE_DATA, 1200U * ONE_MIB, 0);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_FILE_DATA, 1200U * ONE_MIB);

	/* Allows mandatory buffer-data reservations past both target and share. */
	error = cache_memory_reserve(CACHE_MEMORY_BUF_DATA, 64U * ONE_MIB, 0);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_BUF_DATA, 64U * ONE_MIB);

	/* Allows mandatory worker reservations with zero free memory. */
	error = cache_memory_reserve(CACHE_MEMORY_WORKER, 1U * ONE_MIB, 0);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_WORKER, 1U * ONE_MIB);
	total_checks += 3;

	/* Releases mandatory reservations. */
	cache_memory_release(CACHE_MEMORY_WORKER, 1U * ONE_MIB);
	cache_memory_release(CACHE_MEMORY_BUF_DATA, 64U * ONE_MIB);
	cache_memory_release(CACHE_MEMORY_FILE_DATA, 1200U * ONE_MIB);

	/* Shrinks the ownership target when the cache is empty. */
	error = cache_memory_set_target(512U * ONE_MIB);
	CHECK(error == 0);
	cache_memory_get_stats(&stats);
	CHECK(stats.target_bytes == 512U * ONE_MIB);

	/* Restores the original 1024 MiB ownership target. */
	error = cache_memory_set_target(EXPECTED_TARGET);
	CHECK(error == 0);
	cache_memory_get_stats(&stats);
	CHECK(stats.target_bytes == EXPECTED_TARGET);
	total_checks += 4;
}
