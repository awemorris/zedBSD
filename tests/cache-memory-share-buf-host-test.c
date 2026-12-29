/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for reserve_bytes() in src/kern/block/buf.c under shared-cache
 * over-target pressure.
 *
 * Links the real src/kern/block/cache.c, src/kern/block/buf.c,
 * src/kern/block/disk.c, and src/kern/block/io.c over an in-memory leaf
 * disk.  When mandatory file pages keep total cache ownership above the soft
 * target and vm_object_reclaim_clean() retires one clean file page on each
 * reclaim call without bringing total ownership back under the target,
 * reserve_bytes() must evict clean buffer lines directly on its third try
 * so optional multi-line reads and read-ahead prefetches keep rotating
 * within the buffer share instead of stalling.
 */

#include <hal/hal.h>
#include <kern/atomic.h>
#include <kern/backing-claim.h>
#include <kern/buf.h>
#include <kern/cache-memory.h>
#include <kern/clock.h>
#include <kern/disk.h>
#include <kern/file.h>
#include <kern/inode.h>
#include <kern/io-scratch.h>
#include <kern/io-stats.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/page.h>
#include <kern/pmem.h>
#include <kern/sched.h>
#include <kern/thread.h>
#include <kern/vm-lock.h>
#include <kern/vm-phys.h>
#include <kern/vm-reclaim.h>
#include <kern/waitq.h>
#include <uapi/errno.h>
#include <stdio.h>

void abort(void);
void *malloc(size_t);
void *calloc(size_t, size_t);
void free(void *);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
int pthread_join(unsigned long, void **);
void pthread_exit(void *);
int usleep(unsigned);

#define ONE_KIB			((uint64_t)1024U)
#define ONE_MIB			(ONE_KIB * 1024U)
#define TEST_SECTOR_BYTES	512U
#define TEST_MANAGED_BYTES	(64U * ONE_MIB)
#define TEST_TARGET_BYTES	(32U * ONE_MIB)
#define TEST_FLOOR_BYTES	(1U * ONE_MIB)
#define TEST_FILE_INIT_BYTES	(44U * ONE_MIB)
#define TEST_FILE_MIN_BYTES	(36U * ONE_MIB)
#define TEST_DISK_BYTES		(8U * ONE_MIB)
#define TEST_DISK_SECTORS	(TEST_DISK_BYTES / TEST_SECTOR_BYTES)
#define TEST_READ_RUN_BYTES	(32U * ONE_KIB)
#define TEST_READ_RUN_SECTORS	(TEST_READ_RUN_BYTES / TEST_SECTOR_BYTES)
#define TEST_SCAN_BYTES		(4U * ONE_MIB)
#define TEST_SCAN_RUNS		(TEST_SCAN_BYTES / TEST_READ_RUN_BYTES)
#define TEST_PREFETCH_START	(TEST_SCAN_BYTES / TEST_SECTOR_BYTES)
#define TEST_PREFETCH_SECTORS	(TEST_SCAN_BYTES / TEST_SECTOR_BYTES)
#define TEST_PREFETCH_JOBS	16U

/* Checks one invariant, printing its location and aborting on failure. */
#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* Start parameters handed to a host pthread running a kernel worker entry. */
struct host_thread_start {
	void (*entry)(void *);
	void *argument;
};

/* Simulated disk image bytes; read-only after initialization. */
static uint8_t *disk_image;

/* Simulated free physical memory tracked atomically across alloc and free. */
static volatile uint64_t stub_free_bytes;

/* Mandatory file-page bytes still held in cache.c; guarded by file_reclaim_lock. */
static struct spinlock file_reclaim_lock;
static uint64_t stub_file_resident_bytes;

/* Number of times vm_object_reclaim_clean retired one file page. */
static volatile uint64_t stub_file_reclaim_calls;

/* Number of page-vector disk read bytes completed by the simulated driver. */
static volatile uint64_t stub_vector_read_bytes;

/* Number of read-ahead jobs completed by the background worker. */
static volatile uint64_t stub_ra_jobs_finished;

/* Signals the read-ahead worker stub to exit cleanly when a test finishes. */
static volatile int stub_stop_workers;

/* Host thread handle and thread structs for the single read-ahead worker. */
static unsigned long stub_worker_tid;
static int stub_worker_started;
static struct thread stub_main_thread;
static struct thread stub_worker_thread;

/* Monotonic tick counter used by clock_ticks and sched_ticks. */
static volatile uint64_t stub_ticks;

/* Count of checks executed in the test binary. */
static uint64_t total_checks;

static int disk_submit(struct disk *disk, struct bio *bio);
static void *host_thread_trampoline(void *argument);
static uint8_t sector_pattern(uint64_t sector, unsigned offset);
static void fill_disk_image(void);
static void verify_sector_data(uint64_t start_sector, uint32_t sector_count, const uint8_t *buffer);
static void test_run_rotate(struct disk *disk);
static void test_prefetch_rotate(struct disk *disk);

/* Simulated disk operations backed by the in-memory image. */
static const struct disk_ops test_disk_ops = {
	NULL,
	NULL,
	disk_submit,
	NULL
};

/*
 * Reports simulated 64 MiB physical memory and live free bytes to cache.c.
 */
void
hal_get_memstat(
	struct hal_memstat *memory)
{
	/* Fills physical totals and current free memory. */
	kern_memset(memory, 0, sizeof(*memory));
	memory->physical_total = TEST_MANAGED_BYTES;
	memory->physical_free = atomic_u64_load_acquire(&stub_free_bytes);
}

/*
 * Reports simulated physical RAM total to buf_init().
 */
size_t
hal_pmem_get_total_size(
	void)
{
	/* Gives buf_init() an 8 MiB component cap, eight times the 1 MiB share. */
	return (size_t)TEST_MANAGED_BYTES;
}

/*
 * Allocates page-backed host memory and deducts it from simulated free bytes.
 */
int
hal_pmem_alloc(
	size_t size,
	size_t align,
	hal_physaddr_t *paddr)
{
	void *memory;
	uint64_t current;
	uint64_t next;
	int updated;

	/* Uses host heap storage for simulated physical frames. */
	(void)align;
	memory = malloc(size);
	if (memory == NULL)
		return HAL_ERR_NOMEM;

	/* Decrements simulated free bytes atomically without underflow. */
	current = atomic_u64_load_acquire(&stub_free_bytes);
	for (;;) {
		if (current >= size) {
			next = current - size;
		} else {
			next = 0;
		}

		/* Attempts to publish the decremented free-byte counter. */
		updated = atomic_u64_compare_exchange(&stub_free_bytes, &current, next);
		if (updated)
			break;
	}

	/* Returns the host pointer as the simulated physical address. */
	*paddr = (hal_physaddr_t)(uintptr_t)memory;

	/* Succeeded. */
	return HAL_OK;
}

/*
 * Frees simulated physical memory and returns its bytes to free memory.
 */
int
hal_pmem_free(
	hal_physaddr_t *paddr,
	size_t size)
{
	/* Returns the frame to the host allocator and restores simulated free bytes. */
	free((void *)(uintptr_t)*paddr);
	*paddr = 0;
	(void)atomic_u64_fetch_add_release(&stub_free_bytes, size);

	/* Succeeded. */
	return HAL_OK;
}

/*
 * Converts a simulated physical address back to a host pointer.
 */
void *
hal_pmem_to_kernel(
	hal_physaddr_t paddr)
{
	/* Physical addresses store host pointers directly in the host harness. */
	return (void *)(uintptr_t)paddr;
}

/*
 * Stubs interrupt disable for host execution.
 */
bool
hal_irq_disable(
	void)
{
	/* Host threads rely on atomic spinlocks rather than hardware IRQ masks. */
	return false;
}

/*
 * Stubs interrupt enable for host execution.
 */
void
hal_irq_enable(
	void)
{
	/* Host threads have no hardware interrupts to unmask. */
}

/*
 * Aborts immediately on any kernel fatal error.
 */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	/* Prints the fatal site and terminates the process. */
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

/*
 * Aborts immediately on any kernel assertion or panic.
 */
void
kern_fatal(
	const char *file,
	int line,
	const char *message)
{
	/* Prints the fatal site and terminates the process. */
	printf("FAIL kern_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

/*
 * Discards informational kernel log lines during the host test.
 */
void
kern_logf(
	const char *format,
	...)
{
	/* Suppresses periodic log chatter while keeping test output clean. */
	(void)format;
}

/*
 * Allocates kernel heap memory from the host allocator.
 */
void *
kern_malloc(
	size_t size)
{
	/* Delegates directly to host malloc. */
	return malloc(size);
}

/*
 * Allocates zeroed kernel heap memory from the host allocator.
 */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	/* Delegates directly to host calloc. */
	return calloc(count, size);
}

/*
 * Frees kernel heap memory back to the host allocator.
 */
void
kern_free(
	void *memory)
{
	/* Delegates directly to host free. */
	free(memory);
}

/*
 * Allocates page-rounded physical storage for read-ahead bucket pages.
 */
int
kern_pmem_alloc(
	size_t size,
	size_t alignment,
	struct kern_pmem *run)
{
	size_t rounded;
	hal_physaddr_t paddr;
	int error;

	/* Rounds up to whole pages and delegates to hal_pmem_alloc. */
	rounded = (size + KERN_PAGE_SIZE - 1U) & ~(size_t)(KERN_PAGE_SIZE - 1U);
	error = hal_pmem_alloc(rounded, alignment, &paddr);
	if (error != HAL_OK)
		return ENOMEM;

	/* Publishes the allocated run address and rounded byte size. */
	run->paddr = paddr;
	run->size = rounded;

	/* Succeeded. */
	return 0;
}

/*
 * Frees page-rounded physical storage allocated by kern_pmem_alloc.
 */
int
kern_pmem_free(
	struct kern_pmem *run)
{
	hal_physaddr_t paddr;

	/* Releases the backing pages and clears the descriptor. */
	paddr = run->paddr;
	(void)hal_pmem_free(&paddr, run->size);
	run->paddr = 0;
	run->size = 0;

	/* Succeeded. */
	return 0;
}

/*
 * Converts a simulated kernel physical address back to a host pointer.
 */
void *
kern_pmem_to_kernel(
	kern_physaddr_t paddr)
{
	/* Physical addresses store host pointers directly. */
	return (void *)(uintptr_t)paddr;
}

/*
 * Initializes an atomic spinlock for host threads.
 */
void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	/* Clears the lock word and records lock metadata. */
	kern_memset(lock, 0, sizeof(*lock));
	lock->rank = rank;
	lock->name = name;
}

/*
 * Acquires a spinlock using kernel atomic operations.
 */
void
spin_lock(
	struct spinlock *lock)
{
	volatile unsigned *word;
	unsigned spins;
	int acquired;

	/* Spins until the lock word transitions from zero to one. */
	word = (volatile unsigned *)(void *)&lock->held;
	spins = 0;
	for (;;) {
		acquired = atomic_raw_try_acquire_zero(word);
		if (acquired)
			break;

		/* Backs off briefly after spinning so the holder can finish. */
		spins++;
		if (spins > 64U) {
			(void)usleep(10U);
			spins = 0;
		} else {
			atomic_spin_hint();
		}
	}
}

/*
 * Releases a spinlock with release semantics.
 */
void
spin_unlock(
	struct spinlock *lock)
{
	volatile unsigned *word;

	/* Publishes all writes made inside the critical section. */
	word = (volatile unsigned *)(void *)&lock->held;
	atomic_raw_store_release(word, 0U);
}

/*
 * Acquires a spinlock with stubbed interrupt save.
 */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	/* Takes the underlying spinlock. */
	spin_lock(lock);

	/* Reports a dummy interrupt state. */
	return 0;
}

/*
 * Releases a spinlock with stubbed interrupt restore.
 */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	/* Releases the underlying spinlock. */
	(void)enabled;
	spin_unlock(lock);
}

/*
 * Initializes a host mutex backed by its internal spinlock guard.
 */
int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	/* Initializes the internal guard lock and clears owner state. */
	kern_memset(mutex, 0, sizeof(*mutex));
	spin_init(&mutex->guard, rank, name);

	/* Succeeded. */
	return 0;
}

/*
 * Acquires a host mutex.
 */
void
mutex_lock(
	struct mutex *mutex)
{
	/* Serializes holders using the mutex's guard spinlock. */
	spin_lock(&mutex->guard);
	mutex->locked = 1;
}

/*
 * Releases a host mutex.
 */
void
mutex_unlock(
	struct mutex *mutex)
{
	/* Clears the held mark and drops the guard spinlock. */
	mutex->locked = 0;
	spin_unlock(&mutex->guard);
}

/*
 * Reports whether the mutex is currently locked.
 */
int
mutex_owned(
	struct mutex *mutex)
{
	/* Reports whether the lock flag is set. */
	if (mutex->locked != 0)
		return 1;

	/* Reports an unlocked mutex. */
	return 0;
}

/*
 * Initializes a wait queue with zero sequence number.
 */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	/* Clears the queue record and stores its diagnostic name. */
	kern_memset(queue, 0, sizeof(*queue));
	queue->name = name;
}

/*
 * Samples the wait queue sequence number atomically.
 */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	/* Returns the monotonically increasing wake generation. */
	return atomic_u64_load_acquire(&queue->sequence);
}

/*
 * Wakes waiters on a wait queue and counts finished read-ahead jobs.
 */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	int is_ra_stop;
	int match;

	/* Advances the sequence so sleeping threads observe the wakeup. */
	(void)atomic_u64_fetch_add_release(&queue->sequence, 1U);

	/* Counts each completed read-ahead job signaled on readahead_changed. */
	is_ra_stop = 0;
	if (queue->name != NULL) {
		match = kern_strcmp(queue->name, "buffer read-ahead stop");
		if (match == 0)
			is_ra_stop = 1;
	}

	/* Records one completed read-ahead job for the test waiter. */
	if (is_ra_stop)
		(void)atomic_u64_fetch_add_release(&stub_ra_jobs_finished, 1U);
}

/*
 * Wakes one waiter by advancing the wait queue sequence.
 */
void
waitq_wake_one(
	struct wait_queue *queue)
{
	/* Delegates to waitq_wake_all in the host harness. */
	waitq_wake_all(queue);
}

/*
 * Sleeps until the wait queue sequence changes, or exits a stopping worker.
 */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	uint64_t current;
	int stopping;
	int is_ra_work;
	int match;

	/* Polls briefly while releasing the spinlock between checks. */
	(void)deadline;
	(void)flags;
	for (;;) {
		current = waitq_sequence(queue);
		if (current != observed)
			break;

		/* Allows the background read-ahead worker to exit cleanly at test teardown. */
		stopping = atomic_int_load_acquire(&stub_stop_workers);
		is_ra_work = 0;
		if (stopping != 0 && queue->name != NULL) {
			match = kern_strcmp(queue->name, "buffer read-ahead work");
			if (match == 0)
				is_ra_work = 1;
		}

		/* Drops the spinlock and exits the host worker thread when asked to stop. */
		if (is_ra_work) {
			spin_unlock(lock);
			pthread_exit(NULL);
		}

		/* Releases the spinlock briefly before checking the sequence again. */
		spin_unlock(lock);
		(void)usleep(100U);
		spin_lock(lock);
	}

	/* Succeeded: wait queue sequence advanced. */
	return 0;
}

/*
 * Returns a valid thread pointer for kernel paths that inspect thread_current.
 */
struct thread *
thread_current(
	void)
{
	/* Supplies a non-null thread structure. */
	return &stub_main_thread;
}

/*
 * Stubs thread start because kthread_create already launched the host thread.
 */
void
thread_start(
	struct thread *thread)
{
	/* Nothing left to do after pthread_create. */
	(void)thread;
}

/*
 * Creates a single host pthread for the first read-ahead worker only.
 */
int
kthread_create(
	void (*entry)(void *),
	void *argument,
	int priority,
	struct thread **result)
{
	struct host_thread_start *start;
	int created;

	/* Allows one read-ahead worker so queued prefetch jobs execute in strict FIFO order. */
	(void)priority;
	if (stub_worker_started != 0)
		return ENOMEM;

	/* Allocates the startup record passed to the new host thread. */
	start = malloc(sizeof(*start));
	CHECK(start != NULL);
	start->entry = entry;
	start->argument = argument;

	/* Launches the worker pthread and publishes its thread handle. */
	created = pthread_create(&stub_worker_tid, NULL, host_thread_trampoline, start);
	CHECK(created == 0);
	stub_worker_started = 1;
	*result = &stub_worker_thread;

	/* Succeeded. */
	return 0;
}

/*
 * Reports a monotonically increasing host tick count.
 */
uint64_t
clock_ticks(
	void)
{
	/* Advances the simulated clock by one tick per read. */
	return atomic_u64_fetch_add_release(&stub_ticks, 1U) + 1U;
}

/*
 * Reports the scheduler tick count.
 */
uint64_t
sched_ticks(
	void)
{
	/* Shares the simulated clock with clock_ticks. */
	return clock_ticks();
}

/*
 * Stubs scheduler sleep for host tests.
 */
void
sched_sleep(
	uint64_t deadline)
{
	/* Yields briefly without stalling the host test. */
	(void)deadline;
	(void)usleep(100U);
}

/*
 * Converts milliseconds to ticks at one tick per millisecond.
 */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	/* Uses 1 ms ticks in the host test. */
	return milliseconds;
}

/*
 * Converts ticks to milliseconds.
 */
uint64_t
kern_ticks_to_ms(
	uint64_t count)
{
	/* Uses 1 ms ticks in the host test. */
	return count;
}

/*
 * Converts ticks to microseconds.
 */
uint64_t
kern_ticks_to_us(
	uint64_t count)
{
	/* Scales milliseconds to microseconds. */
	return count * 1000U;
}

/*
 * Converts ticks to nanoseconds.
 */
uint64_t
kern_ticks_to_ns(
	uint64_t count)
{
	/* Scales milliseconds to nanoseconds. */
	return count * 1000000U;
}

/*
 * Stubs the high-resolution counter so read-ahead timing stays zeroed.
 */
bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency)
{
	/* No hardware counter is needed in the host test. */
	(void)counter;
	(void)frequency;
	return false;
}

/*
 * Reports live free physical bytes to cache_memory_reserve().
 */
uint64_t
vm_free_bytes_estimate(
	void)
{
	/* Returns the current simulated free-memory level. */
	return atomic_u64_load_acquire(&stub_free_bytes);
}

/*
 * Retires one clean file page per call while keeping total cache above target.
 */
size_t
vm_object_reclaim_clean(
	size_t target)
{
	unsigned long irq;
	size_t retired;

	/* Ignores an empty reclaim target. */
	if (target == 0)
		return 0;

	/* Retires at most one page while keeping file ownership above TEST_FILE_MIN_BYTES. */
	retired = 0;
	irq = spin_lock_irqsave(&file_reclaim_lock);

	if (stub_file_resident_bytes >= TEST_FILE_MIN_BYTES + KERN_PAGE_SIZE) {
		stub_file_resident_bytes -= KERN_PAGE_SIZE;
		retired = KERN_PAGE_SIZE;
	}

	spin_unlock_irqrestore(&file_reclaim_lock, irq);

	/* Reports zero when no reclaimable file page remains above the floor. */
	if (retired == 0)
		return 0;

	/* Releases the retired file page from cache.c and restores simulated free bytes. */
	cache_memory_release(CACHE_MEMORY_FILE_DATA, retired);
	(void)atomic_u64_fetch_add_release(&stub_free_bytes, retired);
	(void)atomic_u64_fetch_add_release(&stub_file_reclaim_calls, 1U);

	/* Succeeded: reports one page retired, satisfying a one-page reclaim batch. */
	return retired;
}

/*
 * Stubs backing-claim checks as always clear in the standalone buffer test.
 */
int
backing_claim_check_mount(
	struct disk *disk,
	unsigned flags)
{
	/* No active mount claims exist in this test. */
	(void)disk;
	(void)flags;
	return 0;
}

/*
 * Stubs extent-owner lookups as unclaimed.
 */
int
backing_claim_find_extent_owner(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	const struct backing_claim *self,
	const struct backing_claim **owner)
{
	/* Reports no conflicting claim owner. */
	(void)disk;
	(void)block;
	(void)count;
	(void)self;
	*owner = NULL;
	return 0;
}

/*
 * Stubs disk backing-mutation begin as a no-op.
 */
int
backing_mutation_begin_disk(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	const struct backing_claim *claim,
	struct backing_mutation_guard *guard)
{
	/* No mount coordination is active. */
	(void)disk;
	(void)block;
	(void)count;
	(void)claim;
	(void)guard;
	return 0;
}

/*
 * Stubs filesystem backing-mutation begin as a no-op.
 */
int
backing_mutation_begin_disk_filesystem(
	struct disk *disk,
	uint64_t block,
	uint64_t count,
	struct backing_mutation_guard *guard)
{
	/* No mount coordination is active. */
	(void)disk;
	(void)block;
	(void)count;
	(void)guard;
	return 0;
}

/*
 * Stubs backing-mutation end as a no-op.
 */
void
backing_mutation_end(
	struct backing_mutation_guard *guard)
{
	/* Nothing to release. */
	(void)guard;
}

/*
 * Stubs VM metadata ownership as false.
 */
int
vm_metadata_owned(
	void)
{
	/* No VM object lock is held. */
	return 0;
}

/*
 * Stubs physical-frame admission as succeeding while cache.c enforces the budget.
 */
int
vm_phys_take(
	size_t pages,
	enum vm_phys_floor floor)
{
	/* Physical floor enforcement is tested through cache.c directly. */
	(void)pages;
	(void)floor;
	return 0;
}

/*
 * Stubs physical-frame settle as a no-op.
 */
void
vm_phys_settle(
	size_t pages)
{
	/* Nothing to settle. */
	(void)pages;
}

/*
 * Stubs physical-frame cancel as a no-op.
 */
void
vm_phys_cancel(
	size_t pages)
{
	/* Nothing to cancel. */
	(void)pages;
}

/*
 * Stubs physical-frame free accounting as a no-op.
 */
void
vm_phys_freed(
	size_t pages)
{
	/* Nothing to record. */
	(void)pages;
}

/*
 * Stubs page-out thread detection as false.
 */
int
vm_reclaim_current_is_pageout(
	void)
{
	/* No page-out worker runs in this host test. */
	return 0;
}

/*
 * Stubs page-out wait as a short pause.
 */
void
vm_reclaim_wait_free(
	void)
{
	/* Pauses briefly without stalling. */
	(void)usleep(100U);
}

/*
 * Exercises reserve_bytes() rotation over real cache.c and buf.c.
 */
int
main(
	void)
{
	struct disk *disk;
	struct cache_memory_stats cache_stats;
	unsigned long irq;
	uint64_t remaining_file;
	int error;

	/* Sets up simulated physical memory and populates the disk image. */
	spin_init(&file_reclaim_lock, LOCK_RANK_BUFCACHE, "test file reclaim");
	atomic_u64_store_release(&stub_free_bytes, 20U * ONE_MIB);
	fill_disk_image();

	/* Initializes the shared cache budget and checks its derived target and floor. */
	cache_memory_init();
	cache_memory_get_stats(&cache_stats);
	CHECK(cache_stats.target_bytes == TEST_TARGET_BYTES);
	CHECK(cache_stats.reserve_bytes == TEST_FLOOR_BYTES);
	total_checks += 2;

	/* Initializes the buffer cache subsystem. */
	error = buf_init();
	CHECK(error == 0);
	total_checks++;

	/* Creates a page-vector-capable leaf disk over the 8 MiB in-memory image. */
	disk = disk_alloc();
	CHECK(disk != NULL);
	kern_strcpy(disk->d_name, "ram0");
	disk->d_block_size = TEST_SECTOR_BYTES;
	disk->d_block_count = TEST_DISK_SECTORS;
	disk->d_max_transfer_blocks = 2048U;
	disk->d_ops = &test_disk_ops;
	disk->d_flags |= DISK_PAGE_VECTOR;
	error = disk_create(disk);
	CHECK(error == 0);
	total_checks += 2;

	/* Drives total cache ownership above the 32 MiB soft target with 44 MiB of file pages. */
	error = cache_memory_reserve(CACHE_MEMORY_FILE_DATA, TEST_FILE_INIT_BYTES, 0);
	CHECK(error == 0);
	cache_memory_commit(CACHE_MEMORY_FILE_DATA, TEST_FILE_INIT_BYTES);
	irq = spin_lock_irqsave(&file_reclaim_lock);

	stub_file_resident_bytes = TEST_FILE_INIT_BYTES;

	spin_unlock_irqrestore(&file_reclaim_lock, irq);

	/* Records the mandatory file-page reservation check. */
	total_checks++;

	/* Runs the synchronous multi-line read rotation test and the async buf_prefetch test. */
	test_run_rotate(disk);
	test_prefetch_rotate(disk);

	/* Stops the read-ahead worker cleanly before dropping cache state. */
	if (stub_worker_started != 0) {
		atomic_int_store_release(&stub_stop_workers, 1);
		(void)buf_readahead_stop(disk, 1);
		(void)pthread_join(stub_worker_tid, NULL);
	}

	/* Drops every cached buffer and checks that buffer data accounting returns to zero. */
	error = buf_invalidate(disk, 0, TEST_DISK_SECTORS, BUF_INVALIDATE_DISCARD);
	CHECK(error == 0);

	/* Drains remaining mandatory file pages from the shared budget. */
	irq = spin_lock_irqsave(&file_reclaim_lock);

	remaining_file = stub_file_resident_bytes;
	stub_file_resident_bytes = 0;

	spin_unlock_irqrestore(&file_reclaim_lock, irq);

	/* Releases the remaining file-data charge when non-zero. */
	if (remaining_file != 0)
		cache_memory_release(CACHE_MEMORY_FILE_DATA, remaining_file);

	/* Verifies buffer-data and file-data accounting returned cleanly to zero. */
	cache_memory_get_stats(&cache_stats);
	CHECK(cache_stats.usage[CACHE_MEMORY_BUF_DATA].resident_bytes == 0);
	CHECK(cache_stats.usage[CACHE_MEMORY_BUF_DATA].pending_bytes == 0);
	CHECK(cache_stats.usage[CACHE_MEMORY_FILE_DATA].resident_bytes == 0);
	CHECK(cache_stats.usage[CACHE_MEMORY_FILE_DATA].pending_bytes == 0);
	total_checks += 5;

	/* Frees the simulated disk backing image. */
	free(disk_image);

	/* Prints final check count and PASS marker. */
	printf("checks: %llu\n", (unsigned long long)total_checks);
	printf("cache-memory-share-buf-host-test: PASS\n");
	fflush(NULL);

	/* Succeeded. */
	return 0;
}

/* Services simulated disk reads (contiguous and page-vector) from disk_image. */
static int
disk_submit(
	struct disk *disk,
	struct bio *bio)
{
	uint64_t first;
	uint32_t count;
	uint32_t index;
	uint64_t page_index;
	uint64_t page_offset;
	uint8_t *destination;
	uint8_t *source;

	/* Handles flush as an immediate no-op. */
	(void)disk;
	if (bio->b_op == BIO_FLUSH) {
		bio_complete(bio, 0, 0);
		return 0;
	}

	/* Rejects unexpected writes in this read-only scenario. */
	if (bio->b_op != BIO_READ) {
		bio_complete(bio, EROFS, 0);
		return 0;
	}

	/* Copies every requested sector into either the page list or contiguous buffer. */
	first = bio->b_mapped_block;
	count = bio->b_block_count;
	for (index = 0; index < count; index++) {
		source = disk_image + (first + (uint64_t)index) * TEST_SECTOR_BYTES;
		if (bio->b_pages != NULL) {
			page_index = ((uint64_t)index * TEST_SECTOR_BYTES) / KERN_PAGE_SIZE;
			page_offset = ((uint64_t)index * TEST_SECTOR_BYTES) % KERN_PAGE_SIZE;
			destination = (uint8_t *)(uintptr_t)bio->b_pages[page_index] + page_offset;
		} else {
			destination = (uint8_t *)bio->b_data + (size_t)index * TEST_SECTOR_BYTES;
		}

		/* Copies one sector into the caller's target frame or buffer. */
		kern_memcpy(destination, source, TEST_SECTOR_BYTES);
	}

	/* Tracks page-vector transfer bytes for the read-ahead assertion. */
	if (bio->b_pages != NULL) {
		(void)atomic_u64_fetch_add_release(&stub_vector_read_bytes,
						   (uint64_t)count * TEST_SECTOR_BYTES);
	}

	/* Completes the simulated I/O synchronously. */
	bio_complete(bio, 0, (size_t)count * TEST_SECTOR_BYTES);

	/* Succeeded. */
	return 0;
}

/* Runs a kernel thread entry point inside a host pthread. */
static void *
host_thread_trampoline(
	void *argument)
{
	struct host_thread_start start;

	/* Copies and frees the startup box before entering the kernel loop. */
	start = *(struct host_thread_start *)argument;
	free(argument);
	start.entry(start.argument);

	/* Succeeded: worker returned. */
	return NULL;
}

/* Computes a deterministic byte value for one sector and byte offset. */
static uint8_t
sector_pattern(
	uint64_t sector,
	unsigned offset)
{
	/* Mixes sector number and byte offset so stale or shifted reads are caught. */
	return (uint8_t)((sector * 37U + (uint64_t)offset * 13U + 0x5AU) & 0xFFU);
}

/* Allocates and populates the 8 MiB simulated disk image. */
static void
fill_disk_image(
	void)
{
	uint64_t sector;
	unsigned offset;
	uint8_t *slot;

	/* Allocates the full image in host memory. */
	disk_image = malloc((size_t)TEST_DISK_BYTES);
	CHECK(disk_image != NULL);

	/* Fills every sector with a position-dependent pattern. */
	for (sector = 0; sector < TEST_DISK_SECTORS; sector++) {
		slot = disk_image + sector * TEST_SECTOR_BYTES;
		for (offset = 0; offset < TEST_SECTOR_BYTES; offset++)
			slot[offset] = sector_pattern(sector, offset);
	}
}

/* Verifies that a read buffer matches the deterministic pattern of its sectors. */
static void
verify_sector_data(
	uint64_t start_sector,
	uint32_t sector_count,
	const uint8_t *buffer)
{
	uint32_t sector_index;
	unsigned offset;
	uint8_t expected;
	uint8_t actual;

	/* Checks every byte of every sector in the range. */
	for (sector_index = 0; sector_index < sector_count; sector_index++) {
		for (offset = 0; offset < TEST_SECTOR_BYTES; offset++) {
			expected = sector_pattern(start_sector + (uint64_t)sector_index, offset);
			actual = buffer[(size_t)sector_index * TEST_SECTOR_BYTES + offset];
			CHECK(actual == expected);
		}
	}

	/* Counts the verified read run. */
	total_checks++;
}

/* Verifies multi-line optional buf_read() keeps rotating clean lines past the 1 MiB share. */
static void
test_run_rotate(
	struct disk *disk)
{
	uint8_t read_buffer[TEST_READ_RUN_BYTES];
	struct io_stats io_before;
	struct io_stats io_after;
	struct bufcache_stats buf_before;
	struct bufcache_stats buf_after;
	struct cache_memory_stats cache_stats;
	uint64_t reclaim_before;
	uint64_t reclaim_after;
	uint64_t run;
	uint64_t sector;
	int error;

	/* Captures baseline I/O, buffer-cache, and file-reclaim counters. */
	io_stats_snapshot(&io_before);
	buf_get_stats(&buf_before);
	reclaim_before = atomic_u64_load_acquire(&stub_file_reclaim_calls);

	/* Sequentially reads 4 MiB in 32 KiB runs (four times the 1 MiB buffer share). */
	for (run = 0; run < TEST_SCAN_RUNS; run++) {
		sector = run * TEST_READ_RUN_SECTORS;
		error = buf_read(disk, sector, TEST_READ_RUN_SECTORS, read_buffer);
		CHECK(error == 0);
		verify_sector_data(sector, TEST_READ_RUN_SECTORS, read_buffer);
	}

	/* Samples counters after the 4 MiB sequential scan. */
	io_stats_snapshot(&io_after);
	buf_get_stats(&buf_after);
	cache_memory_get_stats(&cache_stats);
	reclaim_after = atomic_u64_load_acquire(&stub_file_reclaim_calls);

	/*
	 * Every 32 KiB run must complete through the optional multi-line path
	 * without falling back for memory, evicting clean lines once the 1 MiB
	 * share fills even though file-page reclaim returned one page per call
	 * and total cache stayed above target.
	 */
	CHECK(io_after.events[IO_BUF_SINGLE_MEMORY].calls ==
	      io_before.events[IO_BUF_SINGLE_MEMORY].calls);
	CHECK(io_after.events[IO_BUF_RUN_READ].bytes -
	      io_before.events[IO_BUF_RUN_READ].bytes == TEST_SCAN_BYTES);
	CHECK(buf_after.evictions - buf_before.evictions >= 768U);
	CHECK(reclaim_after - reclaim_before >= 768U);
	CHECK(cache_stats.resident_bytes > TEST_TARGET_BYTES);
	CHECK(cache_stats.usage[CACHE_MEMORY_BUF_DATA].resident_bytes <= TEST_FLOOR_BYTES);
	total_checks += 6;
}

/* Verifies asynchronous buf_prefetch() keeps rotating clean lines across 4 MiB above target. */
static void
test_prefetch_rotate(
	struct disk *disk)
{
	struct bufcache_stats buf_before;
	struct bufcache_stats buf_after;
	struct cache_memory_stats cache_stats;
	uint64_t vector_before;
	uint64_t vector_after;
	uint64_t reclaim_before;
	uint64_t reclaim_after;
	uint64_t finished;
	uint32_t queued;
	unsigned waited;

	/* Samples counters before queuing 4 MiB of read-ahead over uncached sectors. */
	buf_get_stats(&buf_before);
	vector_before = atomic_u64_load_acquire(&stub_vector_read_bytes);
	reclaim_before = atomic_u64_load_acquire(&stub_file_reclaim_calls);

	/* Queues 16 read-ahead jobs of 256 KiB each (4 MiB total, four times the 1 MiB share). */
	queued = buf_prefetch(disk, TEST_PREFETCH_START, TEST_PREFETCH_SECTORS);
	CHECK(queued == TEST_PREFETCH_SECTORS);
	total_checks++;

	/* Waits for the single worker thread to complete all 16 queued jobs. */
	for (waited = 0; waited < 50000U; waited++) {
		finished = atomic_u64_load_acquire(&stub_ra_jobs_finished);
		if (finished >= TEST_PREFETCH_JOBS)
			break;

		/* Waits briefly before polling the completed job counter again. */
		(void)usleep(200U);
	}

	/* Verifies every queued read-ahead job finished before the timeout. */
	finished = atomic_u64_load_acquire(&stub_ra_jobs_finished);
	CHECK(finished == TEST_PREFETCH_JOBS);
	total_checks++;

	/* Samples post-prefetch counters before asserting transfer and eviction counts. */
	buf_get_stats(&buf_after);
	cache_memory_get_stats(&cache_stats);
	vector_after = atomic_u64_load_acquire(&stub_vector_read_bytes);
	reclaim_after = atomic_u64_load_acquire(&stub_file_reclaim_calls);

	/* Verifies all 4 MiB were read ahead while rotating clean lines within the 1 MiB share. */
	CHECK(vector_after - vector_before == TEST_SCAN_BYTES);
	CHECK(buf_after.evictions - buf_before.evictions >= 1024U);
	CHECK(reclaim_after - reclaim_before >= 1024U);
	CHECK(cache_stats.resident_bytes > TEST_TARGET_BYTES);
	CHECK(cache_stats.usage[CACHE_MEMORY_BUF_DATA].resident_bytes <= TEST_FLOOR_BYTES);
	total_checks += 5;
}
