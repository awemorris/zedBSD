/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs mlock() and munlock() of an address space on the host, with the
 * paths they meet: faults, copy-on-write, fork, reclaim, swap drain, unmap,
 * MAP_FIXED, brk, mprotect, the end of the space and the limits.
 *
 * The HAL and most of the kernel come from the stubs of
 * tests/vmspace-protect-host-test.c, which this file includes.  The stubs
 * replaced here keep the books of committed and locked pages, check the
 * order of the locks and that nothing sleeps or looks for signals with a
 * lock held, and run a hook where another thread could act: before each
 * batch of an mlock, while a thread sleeps, while a frame is allocated and
 * while a page is read from swap.
 *
 * The expected values follow from the rules: locked pages stay in memory
 * and are counted while they are locked, locking does not nest, a failed
 * mlock leaves what was locked before, and a limit refuses only growth.
 *
 * Each case runs in its own process, named by the argument.  Build and run
 * from the top of the tree:
 *   sh tests/vmspace-lock-host-test.sh
 */

#define VMSPACE_TEST_OWN_STUBS
#define PTE_COUNT	8192
#define SWAP_SLOTS	128
#define SPACE_COUNT	4096
#define OBJECT_PAGES	1200
#include "vmspace-protect-host-test.c"

#include "../src/kern/vm/vm-lock-table.h"
#include "../src/kern/vm/object-internal.h"
#include <kern/klog.h>
#include <kern/process.h>
#include <kern/resource-limit.h>
#include <kern/vm-commit.h>

void vm_reclaim_copy_scan_stats(struct vm_shortage_stats *output);

char *strstr(const char *, const char *);
void __asan_poison_memory_region(const volatile void *, size_t);
void __asan_unpoison_memory_region(const volatile void *, size_t);

/* The address of page n of the mappings. */
#define AT(n)		(BASE + (uintptr_t)(n) * PAGE_SIZE)

/* Where the cases of brk put the break. */
#define BRK_BASE	((uintptr_t)0x20000000U)

/* The sleeps a case may take before it is taken to be stuck. */
#define SLEEP_LIMIT	1000U

/* The paths of a fault that the shortage cases walk. */
enum short_path {
	SHORT_ANON,
	SHORT_SWAPPED,
	SHORT_COPY,
	SHORT_FILE,
	SHORT_CACHE_COPY,
	SHORT_OBJECT,
	SHORT_TABLES,
	SHORT_PATHS,
};

/* The depths of the VM lock and of the reclaim lock. */
static int vm_depth;
static int reclaim_depth;
static unsigned reclaim_locks;

/* The commit books, in pages: committed, locked, and the anonymous ones locked. */
static uint64_t committed;
static uint64_t locked_pages;
static uint64_t locked_anon;
static int commit_lock_refuse;
static int commit_exempt_seen;

/* The sleeps: how many, the flags of the last, and what another thread does meanwhile. */
static unsigned sleep_calls;
static unsigned sleep_flags;
static void (*sleep_hook)(void);

/* The signal checks: how many, the hook before one of them, and a kill. */
static unsigned fatal_checks;
static void (*batch_hook)(void);
static unsigned batch_hook_at;
static int kill_pending;

/* The frames: a hook before one is handed out with no lock held, or none left then. */
static void (*alloc_hook)(void);
static int alloc_refuse;

/* The swap: a hook and an error for the next read, and the slots in use. */
static void (*read_hook)(void);
static int read_error;
static unsigned read_count;
static unsigned char slot_used[SWAP_SLOTS];

/* The allocation of this size fails, after this many of it succeeded. */
static size_t calloc_fail_size;
static unsigned calloc_fail_skip;

/* The wakes of one wait queue. */
static struct wait_queue *watched_queue;
static unsigned watched_wakes;

/* The reports that the statistics disagree with the pages. */
static unsigned stats_disagreements;

/* The memory whose release a case watches for, and how often it was released. */
static const void *watched_memory;
static unsigned watched_frees;

/* The records of locked ranges allocated since a case began counting them. */
static unsigned record_allocs;

/* The space, the page and the backing the hooks work on. */
static struct vmspace *hook_vm;
static struct vm_page *hook_page;
static struct vm_private_page *hook_backing;
static struct vm_private_page *hook_saved_backing;
static int hook_error;

/* A thread for the code that asks which one it is. */
static struct thread fake_thread;

/*
 * The waits for memory a fault makes: how many, how the last was asked for,
 * what they answer, what a hook does while one sleeps, and the space whose
 * mappings must hold nothing then.
 */
static unsigned short_waits;
static unsigned short_fresh;
static unsigned short_refused;
static unsigned short_flags;
static int short_answer = ENOMEM;
static void (*short_hook)(void);
static struct vmspace *short_vm;
static unsigned short_outer_active;

/* The waits left before a hook gives the memory back, and what gave it. */
static unsigned short_left;

/* The pages of the large region that is measured, and the space that has it. */
#define MEASURE_PAGES	3000U
static struct vmspace *measured_vm;

/* The calls to write a file's page back. */
static unsigned object_reclaims;

/* Whether a refused frame was asked for with the thread marked as faulting. */
static unsigned short_active_seen;

static struct vmspace *setup(size_t pages);
static void fault_pages(struct vmspace *vm, unsigned first, unsigned past);
static int lock_pages(struct vmspace *vm, unsigned first, unsigned past);
static int lock_as_user(struct vmspace *vm, unsigned first, unsigned past);
static int unlock_pages(struct vmspace *vm, unsigned first, unsigned past);
static int unmap_pages(struct vmspace *vm, unsigned first, unsigned past);
static int fixed_pages(struct vmspace *vm, unsigned first, unsigned past);
static int protect_pages(struct vmspace *vm, unsigned first, unsigned past, uint32_t prot);
static struct vm_page *page_at(struct vmspace *vm, uintptr_t address);
static unsigned wired(struct vmspace *vm, unsigned page);
static unsigned wired_count(struct vmspace *vm);
static struct vm_private_page *backing_at(struct vmspace *vm, unsigned page);
static uint32_t stats_wired(void);
static void expect_range(struct vmspace *vm, size_t index, uintptr_t start, uintptr_t end, int line);
static void at_batch(unsigned number, void (*hook)(void));
static void wire_by_hand(struct vmspace *vm, struct vm_page *page, int wire);
static void short_begin(struct vmspace *vm, int answer);
static void hook_give_memory(void);
static struct vmspace *short_path_begin(enum short_path path);
static void file_begin(unsigned resident);
static void file_end(void);
static void hook_sync_while_read(void);
static int sync_pages(struct vmspace *vm, unsigned first, unsigned past, int flags);
static void hook_enter_object(struct vm_object *object, struct vm_object_page *page);
static void expect_marks(unsigned first, unsigned past);
static void expect_marks_but_hole(unsigned past, unsigned hole, unsigned hole_past);
static void map_shared_file(struct vmspace *vm, unsigned at, unsigned pages, unsigned first);
static void map_private_file(struct vmspace *vm, unsigned at, unsigned pages, unsigned first);
static void expect_memory(struct vmspace *vm, unsigned private_pages, unsigned object_pages, int line);
static void count_memory(struct vmspace *vm, unsigned *private_pages, unsigned *object_pages);
static void check_memory(struct vmspace *vm);
static void expect_measure(struct vmspace *vm, uint64_t proportional, uint64_t unique, uint64_t swapped, int line);
static void hook_grow_index(void);

#define EXPECT_RANGE(vm, index, first, past) \
	expect_range(vm, index, AT(first), AT(past), __LINE__)

#define EXPECT_MEMORY(vm, private_pages, object_pages) \
	expect_memory(vm, private_pages, object_pages, __LINE__)

#define EXPECT_MEASURE(vm, proportional, unique, swapped) \
	expect_measure(vm, proportional, unique, swapped, __LINE__)
#define CHECK_BOOKS(pages, anon) \
	do { \
		CHECK(locked_pages == (uint64_t)(pages)); \
		CHECK(locked_anon == (uint64_t)(anon)); \
	} while (0)

/* The stubs replaced. */

void
rwlock_rlock(
	struct rwlock *lock)
{
	(void)lock;

	/* The VM lock is taken under the metadata lock, or for a read of the mappings. */
	vm_depth++;
}

void
rwlock_runlock(
	struct rwlock *lock)
{
	(void)lock;
	CHECK(vm_depth > 0);
	vm_depth--;
}

void
rwlock_wlock(
	struct rwlock *lock)
{
	(void)lock;

	/* The VM lock is taken under the metadata lock. */
	CHECK(metadata_depth > 0);
	vm_depth++;
}

void
rwlock_wunlock(
	struct rwlock *lock)
{
	(void)lock;
	CHECK(vm_depth > 0);
	vm_depth--;
}

void
mutex_lock(
	struct mutex *lock)
{
	(void)lock;

	/* The reclaim lock is taken under the metadata lock and not again. */
	CHECK(metadata_depth > 0);
	CHECK(reclaim_depth == 0);
	reclaim_depth++;
	reclaim_locks++;
}

void
mutex_unlock(
	struct mutex *lock)
{
	(void)lock;
	CHECK(reclaim_depth == 1);
	reclaim_depth--;
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *interlock,
	uint64_t sequence,
	uint64_t deadline,
	unsigned flags)
{
	void (*hook)(void);

	(void)queue;
	(void)interlock;
	(void)sequence;
	(void)deadline;

	/* Nothing sleeps holding the locks. */
	CHECK(vm_depth == 0);
	CHECK(reclaim_depth == 0);
	sleep_calls++;
	CHECK(sleep_calls < SLEEP_LIMIT);
	sleep_flags = flags;
	hook = sleep_hook;
	if (hook != NULL)
		hook();
	if ((flags & WAITQ_KILLABLE) != 0 && kill_pending)
		return EINTR;
	return 0;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	if (queue == watched_queue)
		watched_wakes++;
}

enum signal_fatal
signal_fatal_pending(
	const struct thread *thread)
{
	void (*hook)(void);

	(void)thread;

	/* The check takes the process lock in the kernel, so no lock is held. */
	CHECK(vm_depth == 0);
	CHECK(metadata_depth == 0);
	CHECK(reclaim_depth == 0);
	fatal_checks++;
	if (batch_hook != NULL && fatal_checks == batch_hook_at) {
		hook = batch_hook;
		batch_hook = NULL;
		hook();
	}
	if (kill_pending)
		return SIGNAL_FATAL_KILL;
	return SIGNAL_FATAL_NONE;
}

int
signal_kill_pending(
	const struct thread *thread)
{
	(void)thread;

	/* A frame refused is given up at once. */
	return 1;
}

struct thread *
thread_current(
	void)
{
	return &fake_thread;
}

int
hal_pmem_alloc(
	size_t size,
	size_t alignment,
	hal_physaddr_t *block)
{
	void (*hook)(void);
	void *frame;

	CHECK(size == PAGE_SIZE && alignment <= PAGE_SIZE);

	/* A fault gets its frame with no lock held. */
	if (vm_depth == 0 && metadata_depth == 0) {
		hook = alloc_hook;
		alloc_hook = NULL;
		if (hook != NULL)
			hook();
		if (alloc_refuse) {
			short_active_seen |= fake_thread.vm_fault_active;
			return HAL_ERR_NOMEM;
		}
	}

	frame = frame_new();
	*block = (hal_physaddr_t)(uintptr_t)frame;
	return HAL_OK;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	if (calloc_fail_size != 0 && count * size == calloc_fail_size) {
		if (calloc_fail_skip == 0) {
			calloc_fail_size = 0;
			return NULL;
		}
		calloc_fail_skip--;
	}
	if (count * size == sizeof(struct vm_lock_range))
		record_allocs++;
	pointer = calloc(count, size);
	return pointer;
}

void
kern_free(
	void *pointer)
{
	if (pointer != NULL && pointer == watched_memory)
		watched_frees++;
	free(pointer);
}

int
vm_commit_reserve(
	size_t bytes)
{
	CHECK(bytes % PAGE_SIZE == 0);
	committed += bytes / PAGE_SIZE;
	return 0;
}

void
vm_commit_release(
	size_t bytes)
{
	uint64_t pages;

	/* What is locked of the committed memory is given back first. */
	CHECK(bytes % PAGE_SIZE == 0);
	pages = bytes / PAGE_SIZE;
	CHECK(locked_anon <= committed);
	CHECK(pages <= committed - locked_anon);
	committed -= pages;
}

int
vm_commit_lock(
	uint64_t pages,
	uint64_t anon,
	int exempt)
{
	if (pages == 0)
		return 0;
	commit_exempt_seen = exempt;
	if (commit_lock_refuse > 0) {
		commit_lock_refuse--;
		return ENOMEM;
	}
	CHECK(anon <= pages);
	CHECK(locked_anon <= committed);
	CHECK(anon <= committed - locked_anon);
	locked_pages += pages;
	locked_anon += anon;
	CHECK(locked_anon <= locked_pages);
	return 0;
}

void
vm_commit_unlock(
	uint64_t pages,
	uint64_t anon)
{
	CHECK(anon <= pages);
	CHECK(pages <= locked_pages);
	CHECK(anon <= locked_anon);
	locked_pages -= pages;
	locked_anon -= anon;

	/* The locked anonymous pages stay some of the locked pages. */
	CHECK(locked_anon <= locked_pages);
}

int
swap_alloc_slot(
	struct swap_backend *backend,
	uint32_t *slot)
{
	uint32_t index;

	(void)backend;
	for (index = 0; index < SWAP_SLOTS; index++) {
		if (!slot_used[index])
			break;
	}
	CHECK(index < SWAP_SLOTS);
	slot_used[index] = 1;
	*slot = index;
	return 0;
}

void
swap_free_slot(
	struct swap_backend *backend,
	uint32_t slot)
{
	(void)backend;
	CHECK(slot < SWAP_SLOTS && slot_used[slot]);
	slot_used[slot] = 0;
}

int
swap_write_page(
	struct swap_backend *backend,
	uint32_t slot,
	const void *page)
{
	(void)backend;
	CHECK(slot < SWAP_SLOTS && slot_used[slot]);
	swap_writes++;
	if (swap_write_error != 0)
		return swap_write_error;
	kern_memcpy(swap_pages[slot], page, PAGE_SIZE);
	return 0;
}

int
swap_read_page(
	struct swap_backend *backend,
	uint32_t slot,
	void *page)
{
	void (*hook)(void);
	int error;

	(void)backend;
	CHECK(slot < SWAP_SLOTS && slot_used[slot]);
	read_count++;
	hook = read_hook;
	if (hook != NULL)
		hook();
	error = read_error;
	read_error = 0;
	if (error != 0)
		return error;
	kern_memcpy(page, swap_pages[slot], PAGE_SIZE);
	return 0;
}

int
swap_slot_decode(
	uint32_t slot,
	unsigned *source_id,
	uint32_t *local_slot)
{
	if (source_id != NULL)
		*source_id = slot >> SWAP_SLOT_SOURCE_SHIFT;
	if (local_slot != NULL)
		*local_slot = slot & SWAP_SLOT_LOCAL_MASK;
	return 0;
}

int
swap_source_get_stats(
	struct swap_backend *backend,
	unsigned source_id,
	struct swap_source_stats *stats)
{
	(void)backend;
	kern_memset(stats, 0, sizeof(*stats));
	stats->source_id = source_id;
	stats->state = SWAP_SOURCE_STATE_DRAINING;
	return 0;
}

unsigned
vm_object_page_count(
	void)
{
	return 0;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/* The calls of the object reclaim, in order: 'o' the writeback one, '0' and '1' the mapped one. */
static char object_order[16];
static unsigned object_orders;

/* What the mapped reclaim answers, by its urgent argument; no page unless a case says so. */
static int mapped_answers[2] = { ENOMEM, ENOMEM };

/* No object page can be reclaimed, and the calls are counted. */
int
vm_object_reclaim_one(
	void)
{
	object_reclaims++;
	if (object_orders < sizeof(object_order))
		object_order[object_orders++] = 'o';
	return EAGAIN;
}

/* Records the call and answers what the case set for its urgency. */
int
vm_object_reclaim_mapped(
	int urgent)
{
	CHECK(urgent == 0 || urgent == 1);
	if (object_orders < sizeof(object_order))
		object_order[object_orders++] = (char)('0' + urgent);
	return mapped_answers[urgent];
}

/* The fake file is open for reading only. */
int
file_access_writable(
	int flags)
{
	(void)flags;
	return 0;
}

void
kern_logf(
	const char *format,
	...)
{
	if (strstr(format, "statistics counters disagree") != NULL)
		stats_disagreements++;
}

/* A wait for memory is made with nothing held, and answers as the case says. */
int
vm_reclaim_wait_retry(
	uint64_t *started,
	enum vm_stall_site site,
	unsigned flags)
{
	struct vm_region *region;
	struct vm_page *page;

	CHECK(vm_depth == 0);
	CHECK(metadata_depth == 0);
	CHECK(reclaim_depth == 0);

	/* The kernel refuses a thread that is inside a fault. */
	CHECK(fake_thread.vm_fault_active == short_outer_active);
	if (fake_thread.vm_fault_active != 0) {
		short_refused++;
		return ENOMEM;
	}

	CHECK(site == VM_STALL_ANON_FRAME);
	if (*started == 0)
		short_fresh++;
	*started = 1;
	short_waits++;
	CHECK(short_waits < SLEEP_LIMIT);
	short_flags = flags;

	/* No mapping is BUSY, no region held, and no backing owned. */
	if (short_vm != NULL) {
		for (region = short_vm->regions; region != NULL; region = region->next) {
			CHECK(region->hold_count == 0);
			for (page = region->pages; page != NULL; page = page->next) {
				CHECK((page->flags & VM_MAPPING_BUSY) == 0);
				if (page->object_page != NULL)
					CHECK(page->object_page->hold_count == 0);
				if (page->private_page == NULL)
					continue;
				CHECK((page->private_page->flags & VM_PAGE_BUSY) == 0);
				CHECK(page->private_page->active_operations == 0);
			}
		}
	}

	if (short_hook != NULL)
		short_hook();
	return short_answer;
}

/* Hooks. */

static void
hook_unlock_two(
	void)
{
	CHECK(unlock_pages(hook_vm, 0, 100) == 0);
	CHECK(unlock_pages(hook_vm, 400, 500) == 0);
}

static void
hook_unmap_middle(
	void)
{
	CHECK(unmap_pages(hook_vm, 300, 350) == 0);
}

static void
hook_fixed_middle(
	void)
{
	CHECK(fixed_pages(hook_vm, 300, 350) == 0);
}

static void
hook_protect_none(
	void)
{
	CHECK(protect_pages(hook_vm, 300, 600, 0) == 0);
}

static void
hook_protect_first_none(
	void)
{
	CHECK(protect_pages(hook_vm, 0, 1, 0) == 0);
}

static void
hook_unlock_during_read(
	void)
{
	read_hook = NULL;
	CHECK(unlock_pages(hook_vm, 0, 1) == 0);
	read_error = EIO;
}

static void
hook_write_only_during_read(
	void)
{
	struct vm_region *region;

	read_hook = NULL;
	region = region_of(hook_vm, AT(0));
	region->prot = HAL_SPACE_WRITE;
	read_error = EIO;
}

static void
hook_unmap_then_refuse(
	void)
{
	CHECK(unmap_pages(hook_vm, 100, 150) == 0);
	alloc_refuse = 1;
	swap_absent = 1;
}

static void
hook_kill_sleeper(
	void)
{
	kill_pending = 1;
}

static void
hook_second_mlock(
	void)
{
	struct vmspace *child;
	unsigned sleeps;
	int error;

	/* A second mlock waits for the first, and only its end lets it go. */
	sleep_hook = hook_kill_sleeper;
	hook_error = lock_pages(hook_vm, 0, 1);
	sleep_hook = NULL;
	kill_pending = 0;
	CHECK((sleep_flags & WAITQ_KILLABLE) != 0);

	/* munlock and fork do not wait for it. */
	sleeps = sleep_calls;
	error = unlock_pages(hook_vm, 599, 600);
	CHECK(error == 0);
	child = tail_fork(hook_vm);
	CHECK(child->lock_table.count == 0);
	CHECK(wired_count(child) == 0);
	CHECK(sleep_calls == sleeps);
	vmspace_put(child);
}

static void
hook_release_busy_mapping(
	void)
{
	if ((sleep_flags & WAITQ_KILLABLE) != 0) {
		kill_pending = 1;
		return;
	}
	hook_page->flags &= ~VM_MAPPING_BUSY;
}

static void
hook_restore_mapping(
	void)
{
	hook_page->private_page = hook_saved_backing;
	hook_page->flags &= ~VM_MAPPING_BUSY;
	sleep_hook = NULL;
}

static void
hook_release_backing(
	void)
{
	sleep_hook = NULL;
	vm_private_page_io_release(hook_backing);
}

static void
hook_kill(
	void)
{
	kill_pending = 1;
}

static void
hook_expect_eight_marks(
	void)
{
	CHECK(file_object.locked_pages == 8);
}

static void
hook_file_unlock(
	void)
{
	/* One batch of pages is marked when the middle is unlocked. */
	CHECK(file_object.locked_pages == 512);
	CHECK(unlock_pages(hook_vm, 400, 700) == 0);
}

static void
hook_file_unmap(
	void)
{
	CHECK(file_object.locked_pages == 512);
	CHECK(unmap_pages(hook_vm, 400, 700) == 0);
}

static void
hook_file_kill_batch(
	void)
{
	CHECK(file_object.locked_pages == 512);
	kill_pending = 1;
}

static void
hook_file_kill_marked(
	void)
{
	CHECK(file_object.locked_pages == 1100);
	kill_pending = 1;
}

static void
hook_sync_while_read(
	void)
{
	/* The range being locked refuses an invalidation already. */
	CHECK(sync_pages(hook_vm, 1, 2, MS_SYNC | MS_INVALIDATE) == EBUSY);
}

static void
hook_end_fork(
	void)
{
	hook_vm->forking = 0;
}

static void
hook_fork(
	void)
{
	struct vmspace *child;

	child = tail_fork(hook_vm);
	CHECK(wired_count(child) == 0);
	CHECK(child->lock_table.count == 0);
	vmspace_put(child);
}

static void
hook_check_wired_on_read(
	void)
{
	/* The pages are read in order; each is wired before its read. */
	CHECK(wired(hook_vm, read_count - 1U) == 1);
}

/* Cases. */

/* Reclaim passes the locked pages by and takes the one that is not. */
static void
run_queue_skips_wired(
	void)
{
	struct vmspace *vm;
	int error;

	vm = setup(5001);
	CHECK(lock_pages(vm, 0, 5000) == 0);
	CHECK_BOOKS(5000, 5000);
	CHECK(stats_wired() == 5000);
	fault(vm, AT(5000), HAL_SPACE_WRITE);

	error = vm_reclaim_private_one(NULL);
	CHECK(error == 0);
	CHECK(swap_writes == 1);
	CHECK((backing_at(vm, 5000)->flags & VM_PAGE_SWAPPED) != 0);
	CHECK((backing_at(vm, 0)->flags & VM_PAGE_RESIDENT) != 0);
	CHECK((backing_at(vm, 4999)->flags & VM_PAGE_RESIDENT) != 0);
	CHECK(vm_reclaim_private_one(NULL) == EAGAIN);
	vmspace_put(vm);
	CHECK_BOOKS(0, 0);
	CHECK(committed == 0);
}

/* A backing two spaces wire stays on the wired list until both let go. */
static void
run_two_mappings(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	struct vm_private_page *backing;

	vm = setup(1);
	fault_pages(vm, 0, 1);
	CHECK(lock_pages(vm, 0, 1) == 0);
	child = tail_fork(vm);
	CHECK(wired(child, 0) == 0);
	backing = backing_at(vm, 0);
	CHECK(backing == backing_at(child, 0));
	CHECK(backing->mapping_count == 2);
	CHECK(backing->wired_mappings == 1);
	CHECK(backing->queue_kind == VM_QUEUE_WIRED);
	CHECK(stats_wired() == 1);

	CHECK(lock_pages(child, 0, 1) == 0);
	CHECK(backing->wired_mappings == 2);
	CHECK(stats_wired() == 1);
	CHECK(unlock_pages(vm, 0, 1) == 0);
	CHECK(backing->wired_mappings == 1);
	CHECK(backing->queue_kind == VM_QUEUE_WIRED);
	CHECK(unlock_pages(child, 0, 1) == 0);
	CHECK(backing->wired_mappings == 0);
	CHECK(backing->queue_kind == VM_QUEUE_RECLAIM);
	CHECK(stats_wired() == 0);

	/* The one wired mapping goes with its space while the other maps on. */
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK(backing->wired_mappings == 1);
	CHECK(unmap_pages(vm, 0, 1) == 0);
	CHECK(backing->mapping_count == 1);
	CHECK(backing->wired_mappings == 0);
	CHECK(backing->queue_kind == VM_QUEUE_RECLAIM);
	CHECK(stats_wired() == 0);
	CHECK(wired(child, 0) == 0);
	CHECK_BOOKS(0, 0);
}

/* A store into a locked page shared with a child takes the lock to the new copy. */
static void
run_cow_moves_wire(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	struct vm_private_page *old;
	struct vm_private_page *fresh;

	vm = setup(1);
	fault_pages(vm, 0, 1);
	CHECK(lock_pages(vm, 0, 1) == 0);
	child = tail_fork(vm);
	old = backing_at(child, 0);
	fault(vm, AT(0), HAL_SPACE_WRITE);
	fresh = backing_at(vm, 0);
	CHECK(fresh != old);
	CHECK(wired(vm, 0) == 1);
	CHECK(fresh->wired_mappings == 1);
	CHECK(fresh->queue_kind == VM_QUEUE_WIRED);
	CHECK(old->wired_mappings == 0);
	CHECK(old->queue_kind == VM_QUEUE_RECLAIM);
	CHECK(stats_wired() == 1);
	CHECK(unlock_pages(vm, 0, 1) == 0);
	CHECK(fresh->queue_kind == VM_QUEUE_RECLAIM);
	CHECK(stats_wired() == 0);
}

/* A child's store into a page its parent locked leaves the parent's locked. */
static void
run_cow_unwired(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	struct vm_private_page *old;
	struct vm_private_page *fresh;

	vm = setup(1);
	fault_pages(vm, 0, 1);
	CHECK(lock_pages(vm, 0, 1) == 0);
	child = tail_fork(vm);
	fault(child, AT(0), HAL_SPACE_WRITE);
	old = backing_at(vm, 0);
	fresh = backing_at(child, 0);
	CHECK(fresh != old);
	CHECK(old->mapping_count == 1);
	CHECK(old->wired_mappings == 1);
	CHECK(old->queue_kind == VM_QUEUE_WIRED);
	CHECK(fresh->wired_mappings == 0);
	CHECK(fresh->queue_kind == VM_QUEUE_RECLAIM);
	CHECK(wired(child, 0) == 0);
	CHECK(stats_wired() == 1);
}

/* A fork child inherits the limit and none of the locks. */
static void
run_fork_child(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;

	vm = setup(4);
	CHECK(vmspace_set_lock_limit(vm, 8U * PAGE_SIZE) == 0);
	CHECK(lock_pages(vm, 0, 2) == 0);
	child = tail_fork(vm);
	CHECK(child->lock_table.count == 0);
	CHECK(child->lock_limit == 8U * PAGE_SIZE);
	CHECK(wired_count(child) == 0);
	CHECK_BOOKS(2, 2);

	/* The child's munlock is its own. */
	CHECK(unlock_pages(child, 0, 4) == 0);
	CHECK(vm->lock_table.count == 1);
	CHECK(wired(vm, 0) == 1 && wired(vm, 1) == 1);
	CHECK_BOOKS(2, 2);
	vmspace_put(child);
	CHECK_BOOKS(2, 2);
}

/* Pages on swap are wired before they are read back, and are not taken again. */
static void
run_swapped_then_locked(
	void)
{
	struct vmspace *vm;
	unsigned index;

	vm = setup(2);
	fault_pages(vm, 0, 2);
	reclaim_all();
	CHECK((backing_at(vm, 0)->flags & VM_PAGE_SWAPPED) != 0);
	CHECK((backing_at(vm, 1)->flags & VM_PAGE_SWAPPED) != 0);
	hook_vm = vm;
	read_hook = hook_check_wired_on_read;
	CHECK(lock_pages(vm, 0, 2) == 0);
	read_hook = NULL;
	CHECK(read_count == 2);
	for (index = 0; index < 2; index++) {
		CHECK(wired(vm, index) == 1);
		CHECK((backing_at(vm, index)->flags & VM_PAGE_RESIDENT) != 0);
		CHECK(backing_at(vm, index)->queue_kind == VM_QUEUE_WIRED);
		CHECK(!slot_used[index]);
	}
	CHECK(stats_wired() == 2);
	CHECK(vm_reclaim_private_one(NULL) == EAGAIN);
}

/* A wire on a page that is on swap counts once it is back in memory. */
static void
run_wire_swapped(
	void)
{
	struct vmspace *vm;
	struct vm_page *page;
	struct vm_private_page *backing;

	vm = setup(1);
	fault_pages(vm, 0, 1);
	reclaim_all();
	page = page_of(vm, AT(0));
	backing = page->private_page;
	wire_by_hand(vm, page, 1);
	CHECK(page->wire_count == 1);
	CHECK(backing->wired_mappings == 1);
	CHECK(backing->queue_kind == VM_QUEUE_SWAPPED);
	CHECK(stats_wired() == 0);

	fault(vm, AT(0), HAL_SPACE_READ);
	CHECK(backing->queue_kind == VM_QUEUE_WIRED);
	CHECK(stats_wired() == 1);
	wire_by_hand(vm, page, 0);
	CHECK(backing->queue_kind == VM_QUEUE_RECLAIM);
	CHECK(stats_wired() == 0);
}

/* A backing under I/O is wired, and mlock waits for the I/O to end. */
static void
run_wire_backing_busy(
	void)
{
	struct vmspace *vm;

	vm = setup(1);
	fault_pages(vm, 0, 1);
	hook_backing = backing_at(vm, 0);
	CHECK(vm_private_page_io_acquire(hook_backing) == 0);
	sleep_hook = hook_release_backing;
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK(sleep_calls >= 1);
	CHECK(wired(vm, 0) == 1);
	CHECK(hook_backing->queue_kind == VM_QUEUE_WIRED);
}

/* A mapping a fault or reclaim owns is not looked into until it is let go. */
static void
run_busy_not_read(
	void)
{
	struct vmspace *vm;

	vm = setup(1);
	fault_pages(vm, 0, 1);
	hook_page = page_of(vm, AT(0));
	hook_saved_backing = hook_page->private_page;
	hook_page->flags |= VM_MAPPING_BUSY;
	hook_page->private_page = (struct vm_private_page *)(uintptr_t)1;
	sleep_hook = hook_restore_mapping;
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK(sleep_calls == 1);
	CHECK((sleep_flags & WAITQ_KILLABLE) != 0);
	CHECK(wired(vm, 0) == 1);
}

/* A page a system call pins is wired without waiting. */
static void
run_pinned_no_wait(
	void)
{
	struct vmspace *vm;

	vm = setup(1);
	fault_pages(vm, 0, 1);
	backing_at(vm, 0)->pin_count = 1;
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK(sleep_calls == 0);
	CHECK(wired(vm, 0) == 1);
	backing_at(vm, 0)->pin_count = 0;
}

/* A private page tracked after its range was unlocked is not wired. */
static void
run_track_after_unlock(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	unsigned char *source;
	int error;

	source = frame_new();
	file_page.owner = &file_object;
	file_page.pmem.paddr = (hal_physaddr_t)(uintptr_t)source;
	file_page.pmem.size = PAGE_SIZE;
	vm = space_new();
	error = vmspace_map_file(vm, AT(0), PAGE_SIZE,
	    HAL_SPACE_READ | HAL_SPACE_WRITE, &fake_file, 0, AT(0), PAGE_SIZE,
	    &region);
	CHECK(error == 0);
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK(page_of(vm, AT(0))->object_page != NULL);
	CHECK(unlock_pages(vm, 0, 1) == 0);
	fault(vm, AT(0), HAL_SPACE_WRITE);
	CHECK(page_of(vm, AT(0))->private_page != NULL);
	CHECK(wired(vm, 0) == 0);
	CHECK(stats_wired() == 0);
}

/* A fault that finds no memory fails mlock and leaves nothing behind. */
static void
run_fault_fails_untracked(
	void)
{
	struct vmspace *vm;

	vm = setup(2);
	fault_pages(vm, 0, 1);
	alloc_refuse = 1;
	swap_absent = 1;
	CHECK(lock_pages(vm, 0, 2) == EAGAIN);
	CHECK(vm->lock_table.count == 0);
	CHECK(vm->lock_busy == 0);
	CHECK(wired_count(vm) == 0);
	CHECK(page_at(vm, AT(1)) == NULL);
	CHECK(stats_wired() == 0);
	CHECK_BOOKS(0, 0);
	alloc_refuse = 0;
	swap_absent = 0;
	CHECK(lock_pages(vm, 0, 2) == 0);
	CHECK_BOOKS(2, 2);
}

/* Locking does not nest: what is locked twice counts once and one unlock removes it. */
static void
run_lock_twice(
	void)
{
	struct vmspace *vm;

	vm = setup(3);
	CHECK(lock_pages(vm, 0, 2) == 0);
	CHECK(lock_pages(vm, 0, 2) == 0);
	CHECK(vm->lock_table.count == 1);
	CHECK_BOOKS(2, 2);
	CHECK(stats_wired() == 2);
	CHECK(lock_pages(vm, 0, 3) == 0);
	CHECK(vm->lock_table.count == 1);
	EXPECT_RANGE(vm, 0, 0, 3);
	CHECK_BOOKS(3, 3);
	CHECK(unlock_pages(vm, 0, 3) == 0);
	CHECK(vm->lock_table.count == 0);
	CHECK(wired_count(vm) == 0);
	CHECK_BOOKS(0, 0);
	CHECK(unlock_pages(vm, 0, 3) == 0);
}

/* A failed mlock takes back what it added and keeps what was locked. */
static void
run_rollback(
	void)
{
	struct vmspace *vm;

	vm = setup(6);
	fault_pages(vm, 0, 4);
	CHECK(lock_pages(vm, 0, 2) == 0);
	alloc_refuse = 1;
	swap_absent = 1;
	CHECK(lock_pages(vm, 0, 6) == EAGAIN);
	CHECK(vm->lock_table.count == 1);
	EXPECT_RANGE(vm, 0, 0, 2);
	CHECK_BOOKS(2, 2);
	CHECK(wired(vm, 0) == 1 && wired(vm, 1) == 1);
	CHECK(wired(vm, 2) == 0 && wired(vm, 3) == 0);
	CHECK(page_at(vm, AT(4)) == NULL);
	CHECK(stats_wired() == 2);
}

/* munlock while mlock runs removes what it names, and mlock succeeds. */
static void
run_race_unlock(
	void)
{
	struct vmspace *vm;

	vm = setup(600);
	fault_pages(vm, 0, 600);
	hook_vm = vm;
	at_batch(2, hook_unlock_two);
	CHECK(lock_pages(vm, 0, 600) == 0);
	CHECK(vm->lock_table.count == 2);
	EXPECT_RANGE(vm, 0, 100, 400);
	EXPECT_RANGE(vm, 1, 500, 600);
	CHECK_BOOKS(400, 400);
	CHECK(wired(vm, 0) == 0 && wired(vm, 99) == 0);
	CHECK(wired(vm, 100) == 1 && wired(vm, 399) == 1);
	CHECK(wired(vm, 400) == 0 && wired(vm, 499) == 0);
	CHECK(wired(vm, 500) == 1 && wired(vm, 599) == 1);
	CHECK(wired_count(vm) == 400);
	CHECK(stats_wired() == 400);
}

/* A range unmapped while mlock runs, and a page unlocked while it is read in. */
static void
run_race_unmap(
	void)
{
	struct vmspace *vm;

	vm = setup(600);
	fault_pages(vm, 0, 600);
	hook_vm = vm;
	at_batch(2, hook_unmap_middle);
	CHECK(lock_pages(vm, 0, 600) == 0);
	CHECK(vm->lock_table.count == 2);
	EXPECT_RANGE(vm, 0, 0, 300);
	EXPECT_RANGE(vm, 1, 350, 600);
	CHECK_BOOKS(550, 550);
	CHECK(committed == 550);
	CHECK(wired_count(vm) == 550);
	CHECK(stats_wired() == 550);
	vmspace_put(vm);

	/* The read fails for a page that was unlocked meanwhile: no failure. */
	vm = setup(2);
	fault_pages(vm, 0, 1);
	reclaim_all();
	hook_vm = vm;
	read_hook = hook_unlock_during_read;
	CHECK(lock_pages(vm, 0, 2) == 0);
	CHECK(vm->lock_table.count == 1);
	EXPECT_RANGE(vm, 0, 1, 2);
	CHECK_BOOKS(1, 1);
	CHECK(wired(vm, 0) == 0);
	CHECK((backing_at(vm, 0)->flags & VM_PAGE_SWAPPED) != 0);
	CHECK(wired(vm, 1) == 1);
}

/* A fixed mapping made while mlock runs is not locked. */
static void
run_race_fixed(
	void)
{
	struct vmspace *vm;

	vm = setup(600);
	fault_pages(vm, 0, 600);
	hook_vm = vm;
	at_batch(2, hook_fixed_middle);
	CHECK(lock_pages(vm, 0, 600) == 0);
	CHECK(vm->lock_table.count == 2);
	EXPECT_RANGE(vm, 0, 0, 300);
	EXPECT_RANGE(vm, 1, 350, 600);
	CHECK_BOOKS(550, 550);
	CHECK(page_at(vm, AT(300)) == NULL && page_at(vm, AT(349)) == NULL);
	CHECK(wired_count(vm) == 550);
}

/* A protection changed while mlock runs, between pages and during a read. */
static void
run_race_protect(
	void)
{
	struct vmspace *vm;

	vm = setup(600);
	fault_pages(vm, 0, 256);
	hook_vm = vm;
	at_batch(2, hook_protect_none);
	CHECK(lock_pages(vm, 0, 600) == 0);
	CHECK(vm->lock_table.count == 1);
	EXPECT_RANGE(vm, 0, 0, 600);
	CHECK_BOOKS(600, 600);
	CHECK(wired_count(vm) == 300);
	CHECK(page_at(vm, AT(300)) == NULL && page_at(vm, AT(599)) == NULL);

	/* A page faulted in later in a locked range is wired at once. */
	CHECK(protect_pages(vm, 300, 600, HAL_SPACE_READ | HAL_SPACE_WRITE) == 0);
	fault(vm, AT(300), HAL_SPACE_WRITE);
	CHECK(wired(vm, 300) == 1);
	CHECK(stats_wired() == 301);
	vmspace_put(vm);

	/* Read access taken away during a read is not a failure. */
	vm = setup(1);
	fault_pages(vm, 0, 1);
	reclaim_all();
	hook_vm = vm;
	read_count = 0;
	read_hook = hook_write_only_during_read;
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK(read_count == 2);
	CHECK(wired(vm, 0) == 1);
	region_of(vm, AT(0))->prot = HAL_SPACE_READ | HAL_SPACE_WRITE;
}

/* A failed mlock takes back only its own additions. */
static void
run_race_unmap_then_fail(
	void)
{
	struct vmspace *vm;

	vm = setup(600);
	fault_pages(vm, 0, 256);
	CHECK(lock_pages(vm, 0, 2) == 0);
	hook_vm = vm;
	at_batch(2, hook_unmap_then_refuse);
	CHECK(lock_pages(vm, 0, 600) == EAGAIN);
	CHECK(vm->lock_table.count == 1);
	EXPECT_RANGE(vm, 0, 0, 2);
	CHECK_BOOKS(2, 2);
	CHECK(wired(vm, 0) == 1 && wired(vm, 1) == 1);
	CHECK(wired_count(vm) == 2);
	CHECK(page_at(vm, AT(120)) == NULL);
	CHECK(stats_wired() == 2);
}

/* A second mlock waits for the first; munlock and fork do not. */
static void
run_busy_serializes(
	void)
{
	struct vmspace *vm;

	vm = setup(600);
	fault_pages(vm, 0, 600);
	hook_vm = vm;
	at_batch(2, hook_second_mlock);
	CHECK(lock_pages(vm, 0, 600) == 0);
	CHECK(hook_error == EINTR);
	CHECK(vm->lock_busy == 0);
	CHECK(vm->lock_table.count == 1);
	EXPECT_RANGE(vm, 0, 0, 599);
	CHECK_BOOKS(599, 599);
}

/* A kill ends the wait for a mapping, and mlock leaves nothing. */
static void
run_kill_waiting(
	void)
{
	struct vmspace *vm;

	vm = setup(1);
	fault_pages(vm, 0, 1);
	hook_page = page_of(vm, AT(0));
	hook_page->flags |= VM_MAPPING_BUSY;
	sleep_hook = hook_release_busy_mapping;
	CHECK(lock_pages(vm, 0, 1) == EINTR);
	CHECK(vm->lock_table.count == 0);
	CHECK(vm->lock_busy == 0);
	CHECK(hook_page->wire_count == 0);
	CHECK_BOOKS(0, 0);
	hook_page->flags &= ~VM_MAPPING_BUSY;
}

/* A kill between batches ends mlock and takes back what it did. */
static void
run_kill_populating(
	void)
{
	struct vmspace *vm;

	vm = setup(600);
	fault_pages(vm, 0, 600);
	watched_queue = &vm->fault_waitq;
	at_batch(2, hook_kill);
	CHECK(lock_pages(vm, 0, 600) == EINTR);
	CHECK(vm->lock_table.count == 0);
	CHECK(vm->lock_busy == 0);
	CHECK(wired_count(vm) == 0);
	CHECK(stats_wired() == 0);
	CHECK_BOOKS(0, 0);

	/* The waiting mlocks are woken. */
	CHECK(watched_wakes == 1);
}

/* mlock and munlock leave the generation a fork watches; a fork holds faults off. */
static void
run_fork_during_lock(
	void)
{
	struct vmspace *vm;
	uint64_t generation;

	vm = setup(4);
	fault_pages(vm, 0, 4);
	generation = vm->generation;
	CHECK(lock_pages(vm, 0, 4) == 0);
	CHECK(vm->generation == generation);
	CHECK(unlock_pages(vm, 0, 4) == 0);
	CHECK(vm->generation == generation);
	vmspace_put(vm);

	/* A fault of mlock waits for a fork to end. */
	vm = setup(1);
	hook_vm = vm;
	vm->forking = 1;
	sleep_hook = hook_end_fork;
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK(sleep_calls >= 1);
	CHECK(wired(vm, 0) == 1);
	sleep_hook = NULL;
	vmspace_put(vm);

	/* A fork in the middle of an mlock. */
	vm = setup(600);
	fault_pages(vm, 0, 600);
	hook_vm = vm;
	at_batch(2, hook_fork);
	CHECK(lock_pages(vm, 0, 600) == 0);
	CHECK(wired_count(vm) == 600);
	CHECK(stats_wired() == 600);
}

/* The limit refuses growth only, and an exempt caller is not held to it. */
static void
run_rlimit(
	void)
{
	struct vmspace *vm;

	vm = setup(8);
	CHECK(vmspace_set_lock_limit(vm, 4U * PAGE_SIZE) == 0);
	CHECK(lock_as_user(vm, 0, 4) == 0);
	CHECK_BOOKS(4, 4);
	CHECK(lock_as_user(vm, 4, 5) == ENOMEM);
	CHECK(vm->lock_table.count == 1);
	CHECK(page_at(vm, AT(4)) == NULL);
	CHECK_BOOKS(4, 4);
	CHECK(lock_as_user(vm, 0, 4) == 0);
	CHECK(unlock_pages(vm, 2, 4) == 0);
	CHECK(lock_as_user(vm, 1, 4) == 0);
	CHECK_BOOKS(4, 4);
	CHECK(lock_as_user(vm, 4, 6) == ENOMEM);

	/* A limit below what is locked adds nothing but keeps it. */
	CHECK(vmspace_set_lock_limit(vm, 2U * PAGE_SIZE) == 0);
	CHECK(lock_as_user(vm, 6, 7) == ENOMEM);
	CHECK(lock_as_user(vm, 0, 1) == 0);
	CHECK_BOOKS(4, 4);

	/* A limit of nothing refuses all but the exempt. */
	CHECK(vmspace_set_lock_limit(vm, 0) == 0);
	CHECK(lock_as_user(vm, 0, 1) == EPERM);
	CHECK(lock_pages(vm, 6, 7) == 0);
	CHECK_BOOKS(5, 5);
	CHECK(vmspace_set_lock_limit(vm, 6U * PAGE_SIZE) == 0);
	CHECK(lock_as_user(vm, 7, 8) == 0);
	CHECK_BOOKS(6, 6);
}

/* The system's limit refuses with EAGAIN and changes nothing. */
static void
run_system_limit(
	void)
{
	struct vmspace *vm;

	vm = setup(4);
	commit_lock_refuse = 1;
	commit_exempt_seen = -1;
	CHECK(lock_as_user(vm, 0, 4) == EAGAIN);
	CHECK(commit_exempt_seen == 0);
	CHECK(vm->lock_table.count == 0);
	CHECK(vm->lock_busy == 0);
	CHECK(page_at(vm, AT(0)) == NULL);
	CHECK_BOOKS(0, 0);
	CHECK(lock_pages(vm, 0, 4) == 0);
	CHECK(commit_exempt_seen == 1);
	CHECK_BOOKS(4, 4);
}

/*
 * A full table takes no new range, but a part of one can still be unlocked,
 * and what stays locked can be locked again.
 */
static void
run_ranges_max(
	void)
{
	struct vmspace *vm;
	struct vm_lock_range *range;
	struct vm_lock_range **ranges;
	uintptr_t far;
	uint64_t bytes;
	size_t capacity;
	unsigned n;

	vm = setup(3);
	(void)map_private(vm, AT(10), 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(lock_pages(vm, 0, 3) == 0);

	/* Fills the table with ranges far away that count nothing. */
	far = (uintptr_t)0x700000000000U;
	for (n = 1; n < VM_LOCK_RANGES_MAX; n++) {
		CHECK(vm_lock_table_room(&vm->lock_table, 1) == 0);
		range = kern_calloc(1, sizeof(*range));
		CHECK(range != NULL);
		range->start = far + (uintptr_t)n * 2U * PAGE_SIZE;
		range->size = PAGE_SIZE;
		range->charge = 0;
		vm_lock_table_insert(&vm->lock_table, range);
	}
	CHECK(vm->lock_table.count == VM_LOCK_RANGES_MAX);

	CHECK(lock_pages(vm, 10, 11) == EAGAIN);
	CHECK(vm->lock_table.count == VM_LOCK_RANGES_MAX);
	CHECK_BOOKS(3, 3);
	CHECK(unlock_pages(vm, 1, 2) == 0);
	CHECK(vm->lock_table.count == VM_LOCK_RANGES_MAX + 1U);
	CHECK_BOOKS(2, 2);

	/* Past the limit, what is already locked adds no record. */
	ranges = vm->lock_table.ranges;
	capacity = vm->lock_table.capacity;
	bytes = vm->lock_table.bytes;
	record_allocs = 0;
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK(lock_as_user(vm, 2, 3) == 0);
	CHECK(record_allocs == 0);

	/* A page that is not locked still needs one, alone or with others. */
	CHECK(lock_pages(vm, 1, 2) == EAGAIN);
	CHECK(lock_as_user(vm, 0, 3) == EAGAIN);
	CHECK(lock_pages(vm, 10, 11) == EAGAIN);

	CHECK(vm->lock_table.count == VM_LOCK_RANGES_MAX + 1U);
	CHECK(vm->lock_table.ranges == ranges);
	CHECK(vm->lock_table.capacity == capacity);
	CHECK(vm->lock_table.bytes == bytes);
	EXPECT_RANGE(vm, 0, 0, 1);
	EXPECT_RANGE(vm, 1, 2, 3);
	CHECK(vm->lock_busy == 0);
	CHECK_BOOKS(2, 2);
	vmspace_put(vm);
	CHECK_BOOKS(0, 0);
}

/* munmap() of a part of a locked range unlocks that part. */
static void
run_unmap_locked(
	void)
{
	struct vmspace *vm;

	vm = setup(4);
	CHECK(lock_pages(vm, 0, 4) == 0);
	CHECK(unmap_pages(vm, 1, 3) == 0);
	CHECK(vm->lock_table.count == 2);
	EXPECT_RANGE(vm, 0, 0, 1);
	EXPECT_RANGE(vm, 1, 3, 4);
	CHECK_BOOKS(2, 2);
	CHECK(committed == 2);
	CHECK(wired(vm, 0) == 1 && wired(vm, 3) == 1);
	CHECK(stats_wired() == 2);
}

/* A fixed mapping over a part of a locked range is not locked. */
static void
run_fixed_locked(
	void)
{
	struct vmspace *vm;

	vm = setup(4);
	CHECK(lock_pages(vm, 0, 4) == 0);
	CHECK(fixed_pages(vm, 1, 3) == 0);
	CHECK(vm->lock_table.count == 2);
	EXPECT_RANGE(vm, 0, 0, 1);
	EXPECT_RANGE(vm, 1, 3, 4);
	CHECK_BOOKS(2, 2);
	CHECK(page_at(vm, AT(1)) == NULL);
	fault(vm, AT(1), HAL_SPACE_WRITE);
	CHECK(wired(vm, 1) == 0);
	CHECK(stats_wired() == 2);
}

/* Without a record for a split, unmap, MAP_FIXED and munlock change nothing. */
static void
run_spare_nomem(
	int which)
{
	struct vmspace *vm;
	int error;

	vm = setup(4);
	CHECK(lock_pages(vm, 0, 4) == 0);
	calloc_fail_size = sizeof(struct vm_lock_range);
	if (which == 0)
		error = unmap_pages(vm, 1, 2);
	else if (which == 1)
		error = fixed_pages(vm, 1, 2);
	else
		error = unlock_pages(vm, 1, 2);
	CHECK(error == ENOMEM);
	CHECK(calloc_fail_size == 0);
	CHECK(vm->lock_table.count == 1);
	EXPECT_RANGE(vm, 0, 0, 4);
	CHECK(vm->regions->next == NULL);
	CHECK(vm->regions->size == 4U * PAGE_SIZE);
	CHECK(wired_count(vm) == 4);
	CHECK_BOOKS(4, 4);

	/* With memory again it goes through. */
	if (which == 0)
		error = unmap_pages(vm, 1, 2);
	else if (which == 1)
		error = fixed_pages(vm, 1, 2);
	else
		error = unlock_pages(vm, 1, 2);
	CHECK(error == 0);
	CHECK(vm->lock_table.count == 2);
	CHECK_BOOKS(3, 3);
}

static void
run_spare_nomem_unmap(
	void)
{
	run_spare_nomem(0);
}

static void
run_spare_nomem_fixed(
	void)
{
	run_spare_nomem(1);
}

static void
run_spare_nomem_unlock(
	void)
{
	run_spare_nomem(2);
}

/* A space with a break of four pages. */
static struct vmspace *
brk_new(
	void)
{
	struct vmspace *vm;
	uintptr_t result;

	vm = space_new();
	CHECK(vmspace_set_brk_start(vm, BRK_BASE, 0) == 0);
	CHECK(vmspace_brk(vm, BRK_BASE + 4U * PAGE_SIZE, &result) == 0);
	return vm;
}

/* A break that shrinks unlocks what it releases before the commit goes. */
static void
run_brk_shrink(
	void)
{
	struct vmspace *vm;
	uintptr_t result;

	vm = brk_new();
	CHECK(vmspace_lock(vm, BRK_BASE, 4U * PAGE_SIZE, 1) == 0);
	CHECK_BOOKS(4, 4);
	CHECK(vmspace_brk(vm, BRK_BASE + 2U * PAGE_SIZE, &result) == 0);
	CHECK(vm->lock_table.count == 1);
	expect_range(vm, 0, BRK_BASE, BRK_BASE + 2U * PAGE_SIZE, __LINE__);
	CHECK_BOOKS(2, 2);
	CHECK(committed == 2);
	CHECK(stats_wired() == 2);
}

/* A break that shrinks out of the middle of a merged range cuts it in two. */
static void
run_brk_shrink_middle(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	uintptr_t result;
	int error;

	vm = brk_new();
	error = vmspace_map_anon_fixed(vm, BRK_BASE + 4U * PAGE_SIZE,
	    2U * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE, 0, &region);
	CHECK(error == 0);
	CHECK(vmspace_lock(vm, BRK_BASE, 6U * PAGE_SIZE, 1) == 0);
	CHECK(vm->lock_table.count == 1);
	CHECK_BOOKS(6, 6);

	/* Without the record the break stays. */
	calloc_fail_size = sizeof(struct vm_lock_range);
	CHECK(vmspace_brk(vm, BRK_BASE + 2U * PAGE_SIZE, &result) == ENOMEM);
	CHECK(vm->lock_table.count == 1);
	CHECK_BOOKS(6, 6);
	CHECK(vmspace_brk(vm, BRK_BASE + 2U * PAGE_SIZE, &result) == 0);
	CHECK(vm->lock_table.count == 2);
	expect_range(vm, 0, BRK_BASE, BRK_BASE + 2U * PAGE_SIZE, __LINE__);
	expect_range(vm, 1, BRK_BASE + 4U * PAGE_SIZE,
	    BRK_BASE + 6U * PAGE_SIZE, __LINE__);
	CHECK_BOOKS(4, 4);
	CHECK(committed == 4);
	CHECK(stats_wired() == 4);
}

/* Checks that pages [first, past) of the break are there with their mappings, or are all gone. */
static void
expect_brk_pages(
	struct vmspace *vm,
	unsigned first,
	unsigned past,
	int there)
{
	uintptr_t address;
	struct vm_page *page;
	struct fake_pte *entry;
	unsigned index;

	for (index = first; index < past; index++) {
		address = BRK_BASE + (uintptr_t)index * PAGE_SIZE;
		page = vmspace_find_page(vm->regions, address);
		entry = pte_find(vm->space, address);
		CHECK((page != NULL) == there);
		CHECK((entry != NULL) == there);
	}
}

/*
 * A small shrink of a large break frees the tail alone, without a look at
 * the pages that stay: one of them cannot be read while the break shrinks.
 */
static void
run_brk_shrink_large(
	void)
{
	struct vmspace *vm;
	struct vm_page *low;
	uintptr_t result;
	unsigned index;

	/* A break of 200 pages with every page but one of the tail touched. */
	vm = space_new();
	CHECK(vmspace_set_brk_start(vm, BRK_BASE, 0) == 0);
	CHECK(vmspace_brk(vm, BRK_BASE + 200U * PAGE_SIZE, &result) == 0);
	for (index = 0; index < 200U; index++) {
		if (index != 197U)
			fault(vm, BRK_BASE + (uintptr_t)index * PAGE_SIZE,
			    HAL_SPACE_WRITE);
	}
	CHECK(vm->regions->page_index != NULL);
	CHECK(vm->regions->page_count == 199);

	/* Four pages go; the first page is far from them on the list and in the index. */
	low = vmspace_find_page(vm->regions, BRK_BASE);
	CHECK(low != NULL);
	__asan_poison_memory_region(low, sizeof(*low));
	CHECK(vmspace_brk(vm, BRK_BASE + 196U * PAGE_SIZE, &result) == 0);
	__asan_unpoison_memory_region(low, sizeof(*low));
	CHECK(vm->regions->size == 196U * PAGE_SIZE);
	CHECK(vm->regions->page_count == 196);
	CHECK(committed == 196);
	expect_brk_pages(vm, 0, 196, 1);
	expect_brk_pages(vm, 196, 200, 0);

	/* A tail larger than what is touched goes by the list. */
	CHECK(vmspace_brk(vm, BRK_BASE + 1000U * PAGE_SIZE, &result) == 0);
	fault(vm, BRK_BASE + 999U * PAGE_SIZE, HAL_SPACE_WRITE);
	CHECK(vm->regions->page_index != NULL);
	CHECK(vmspace_brk(vm, BRK_BASE + 100U * PAGE_SIZE, &result) == 0);
	CHECK(vm->regions->page_count == 100);
	CHECK(committed == 100);
	expect_brk_pages(vm, 0, 100, 1);
	expect_brk_pages(vm, 100, 200, 0);
	expect_brk_pages(vm, 999, 1000, 0);

	/* The whole break goes with its region. */
	CHECK(vmspace_brk(vm, BRK_BASE, &result) == 0);
	CHECK(vm->regions == NULL);
	CHECK(committed == 0);
}

/* The end of a space gives back its locked pages before its commit. */
static void
run_destroy(
	void)
{
	struct vmspace *vm;
	struct vmspace *other;

	vm = setup(4);
	other = setup(2);
	CHECK(lock_pages(vm, 0, 4) == 0);
	CHECK(lock_pages(other, 0, 2) == 0);
	CHECK_BOOKS(6, 6);
	vmspace_put(vm);
	CHECK_BOOKS(2, 2);
	CHECK(committed == 2);
	CHECK(stats_wired() == 2);
	vmspace_put(other);
	CHECK_BOOKS(0, 0);
	CHECK(committed == 0);
}

/* A page with no access is not locked anew, and can be unlocked. */
static void
run_prot_none(
	void)
{
	struct vmspace *vm;

	vm = setup(2);
	CHECK(protect_pages(vm, 0, 2, 0) == 0);
	CHECK(lock_pages(vm, 0, 2) == ENOMEM);
	CHECK(protect_pages(vm, 0, 2, HAL_SPACE_READ | HAL_SPACE_WRITE) == 0);
	CHECK(lock_pages(vm, 0, 2) == 0);
	CHECK(protect_pages(vm, 0, 2, 0) == 0);
	CHECK(unlock_pages(vm, 0, 2) == 0);
	CHECK(wired_count(vm) == 0);
	CHECK_BOOKS(0, 0);
	vmspace_put(vm);

	/* A page on swap whose access is taken away meanwhile is wired all the same. */
	vm = setup(1);
	fault_pages(vm, 0, 1);
	reclaim_all();
	hook_vm = vm;
	at_batch(1, hook_protect_first_none);
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK(wired(vm, 0) == 1);
	CHECK(backing_at(vm, 0)->queue_kind == VM_QUEUE_SWAPPED);
	CHECK(stats_wired() == 0);
}

/* A shared mapping counts its pages once, a private object mapping twice. */
static void
run_shared_file(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	unsigned char *source;
	int error;

	source = frame_new();
	file_page.owner = &file_object;
	file_page.pmem.paddr = (hal_physaddr_t)(uintptr_t)source;
	file_page.pmem.size = PAGE_SIZE;
	vm = space_new();
	error = vmspace_map_file(vm, AT(0), PAGE_SIZE,
	    HAL_SPACE_READ | HAL_SPACE_WRITE, &fake_file, 0, AT(0), PAGE_SIZE,
	    &region);
	CHECK(error == 0);
	CHECK((region->flags & VM_REGION_PRIVATE_OBJECT) != 0);
	/* The fake file is not writable, so the shared mapping only reads. */
	error = vmspace_map_file_shared(vm, AT(16), PAGE_SIZE,
	    HAL_SPACE_READ, &fake_file, 0, PAGE_SIZE, &region);
	CHECK(error == 0);

	CHECK(lock_pages(vm, 16, 17) == 0);
	CHECK_BOOKS(1, 0);
	CHECK(lock_pages(vm, 0, 1) == 0);
	CHECK_BOOKS(3, 1);
	CHECK(page_of(vm, AT(0))->object_page != NULL);
	CHECK(wired(vm, 0) == 0);

	/* A store makes a private page, which is wired as it is tracked. */
	fault(vm, AT(0), HAL_SPACE_WRITE);
	CHECK(page_of(vm, AT(0))->private_page != NULL);
	CHECK(wired(vm, 0) == 1);
	CHECK(stats_wired() == 1);
	CHECK(unlock_pages(vm, 0, 1) == 0);
	CHECK(unlock_pages(vm, 16, 17) == 0);
	CHECK_BOOKS(0, 0);
	CHECK(stats_wired() == 0);
}

/* Of the main stack only the committed top can be locked, and no guard. */
static void
run_stack_deep(
	void)
{
	struct vmspace *vm;
	uintptr_t top;

	vm = space_new();
	top = vm_layout.stack_top;
	CHECK(vmspace_map_stack(vm, top, 64U * PAGE_SIZE, PAGE_SIZE,
	    16U * PAGE_SIZE) == 0);
	CHECK(vmspace_lock(vm, top - 16U * PAGE_SIZE, 16U * PAGE_SIZE, 1) == 0);
	CHECK_BOOKS(16, 16);
	CHECK(stats_wired() == 16);
	CHECK(vmspace_lock(vm, top - 17U * PAGE_SIZE, PAGE_SIZE, 1) == ENOMEM);
	CHECK(vmspace_lock(vm, top - 65U * PAGE_SIZE, PAGE_SIZE, 1) == ENOMEM);
	CHECK(vmspace_unlock(vm, top - 65U * PAGE_SIZE, PAGE_SIZE) == ENOMEM);
	CHECK_BOOKS(16, 16);
	CHECK(vmspace_unlock(vm, top - 16U * PAGE_SIZE, 16U * PAGE_SIZE) == 0);
	CHECK_BOOKS(0, 0);
}

/* The checks of the arguments of mlock and munlock. */
static void
run_ranges_args(
	void)
{
	struct vmspace *vm;

	vm = setup(2);
	(void)map_private(vm, AT(3), 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(vmspace_lock(NULL, AT(0), PAGE_SIZE, 1) == EINVAL);
	CHECK(vmspace_lock(&kernel_vmspace, AT(0), PAGE_SIZE, 1) == EINVAL);
	CHECK(vmspace_unlock(&kernel_vmspace, AT(0), PAGE_SIZE) == EINVAL);
	CHECK(vmspace_lock(vm, AT(50), 0, 1) == 0);
	CHECK(vmspace_unlock(vm, AT(50), 0) == 0);

	/* The range is rounded out to whole pages. */
	CHECK(vmspace_lock(vm, AT(0) + 100U, 10, 1) == 0);
	EXPECT_RANGE(vm, 0, 0, 1);
	CHECK(vmspace_unlock(vm, AT(0) + 100U, 10) == 0);
	CHECK(vmspace_lock(vm, AT(1) - 1U, 2, 1) == 0);
	EXPECT_RANGE(vm, 0, 0, 2);
	CHECK(vmspace_unlock(vm, AT(1) - 1U, 2) == 0);

	CHECK(vmspace_lock(vm, UINTPTR_MAX - 10U, 100, 1) == ENOMEM);
	CHECK(vmspace_unlock(vm, UINTPTR_MAX - 10U, 100) == ENOMEM);
	CHECK(lock_pages(vm, 0, 4) == ENOMEM);
	CHECK(unlock_pages(vm, 0, 4) == ENOMEM);
	CHECK(vm->lock_table.count == 0);
	CHECK_BOOKS(0, 0);

	/* Device memory is locked without a record. */
	region_of(vm, AT(3))->backing = VM_BACKING_DEVICE;
	CHECK(lock_pages(vm, 3, 4) == 0);
	CHECK(vm->lock_table.count == 0);
	CHECK(page_at(vm, AT(3)) == NULL);
	CHECK_BOOKS(0, 0);
	region_of(vm, AT(3))->backing = VM_BACKING_ANON;
}

/* A drain of the swap source brings a wired page back. */
static void
run_drain(
	void)
{
	struct vmspace *vm;
	struct vm_page *page;
	int error;

	vm = setup(1);
	fault_pages(vm, 0, 1);
	reclaim_all();
	page = page_of(vm, AT(0));
	wire_by_hand(vm, page, 1);
	error = vm_reclaim_drain_swap_source_cancelable(0, NULL, NULL);
	CHECK(error == 0);
	CHECK((page->private_page->flags & VM_PAGE_RESIDENT) != 0);
	CHECK(page->private_page->queue_kind == VM_QUEUE_WIRED);
	CHECK(stats_wired() == 1);
	wire_by_hand(vm, page, 0);
	CHECK(stats_wired() == 0);
}

/* The locks are taken in order and all let go on a mix of the paths. */
static void
run_lock_order(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;

	vm = setup(300);
	CHECK(lock_pages(vm, 0, 300) == 0);
	child = tail_fork(vm);
	fault(vm, AT(5), HAL_SPACE_WRITE);
	CHECK(lock_pages(child, 0, 10) == 0);
	CHECK(unlock_pages(vm, 0, 100) == 0);
	CHECK(unmap_pages(vm, 200, 250) == 0);
	vmspace_put(child);
	vmspace_put(vm);
	CHECK_BOOKS(0, 0);
	CHECK(committed == 0);
}

/* The settings of the lock limit, by hand, by fork and by exec. */
static void
run_lock_limit(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	struct process *process;

	vm = space_new();
	CHECK(vm->lock_limit == UINT64_MAX);
	CHECK(vmspace_set_lock_limit(NULL, 1) == EINVAL);
	CHECK(vmspace_set_lock_limit(&kernel_vmspace, 1) == EINVAL);
	CHECK(vmspace_set_lock_limit(vm, 12345) == 0);
	CHECK(vm->lock_limit == 12345);
	child = tail_fork(vm);
	CHECK(child->lock_limit == 12345);
	vmspace_put(child);

	/* exec gives the new space the process's limit. */
	process = calloc(1, sizeof(*process));
	CHECK(process != NULL);
	process->limits.values[RLIMIT_AS].current = vmspace_address_cap();
	process->limits.values[RLIMIT_DATA].current = UINT64_MAX;
	process->limits.values[RLIMIT_STACK].current = UINT64_MAX;
	process->limits.values[RLIMIT_MEMLOCK].current = 5U * PAGE_SIZE;
	vmspace_put(vm);
	vm = space_new();
	CHECK(resource_limit_apply_vm(process, vm) == 0);
	CHECK(vm->lock_limit == 5U * PAGE_SIZE);
}

/* What a refused mlock leaves is given back when the space ends. */
static void
run_refused_destroy(
	void)
{
	struct vmspace *vm;

	/* Refused by the lock limit, before any room is made for it. */
	vm = setup(4);
	CHECK(vmspace_set_lock_limit(vm, PAGE_SIZE) == 0);
	CHECK(lock_as_user(vm, 0, 4) == ENOMEM);
	CHECK(vm->lock_table.count == 0);
	CHECK(vm->lock_table.ranges == NULL);
	CHECK_BOOKS(0, 0);
	vmspace_put(vm);

	/* Refused by the system-wide limit, after room was made. */
	vm = setup(4);
	commit_lock_refuse = 1;
	CHECK(lock_as_user(vm, 0, 4) == EAGAIN);
	CHECK(vm->lock_table.count == 0);
	watched_memory = vm->lock_table.ranges;
	CHECK(watched_memory != NULL);
	vmspace_put(vm);
	CHECK(watched_frees == 1);
	CHECK_BOOKS(0, 0);
}

/* Fills a space's table with ranges far away that count nothing, up to a count. */
static void
fill_table(
	struct vmspace *vm,
	size_t count)
{
	struct vm_lock_range *range;
	uintptr_t far;
	size_t n;

	far = (uintptr_t)0x700000000000U;
	for (n = vm->lock_table.count; n < count; n++) {
		CHECK(vm_lock_table_room(&vm->lock_table, 1) == 0);
		range = kern_calloc(1, sizeof(*range));
		CHECK(range != NULL);
		range->start = far + (uintptr_t)n * 2U * PAGE_SIZE;
		range->size = PAGE_SIZE;
		vm_lock_table_insert(&vm->lock_table, range);
	}
}

/*
 * A range that the table or the limit cannot take is refused with the same
 * error as if all of it had been recorded, and no more records are made than
 * there is room for.
 */
static void
run_over_room(
	void)
{
	struct vmspace *vm;

	/* Past the records of the table: a hole further on is still the answer. */
	vm = setup(3);
	CHECK(lock_pages(vm, 1, 2) == 0);
	fill_table(vm, VM_LOCK_RANGES_MAX - 1U);
	record_allocs = 0;
	CHECK(lock_pages(vm, 0, 4) == ENOMEM);
	CHECK(record_allocs == 1);
	record_allocs = 0;
	CHECK(lock_pages(vm, 0, 3) == EAGAIN);
	CHECK(record_allocs == 1);

	/* Past both the records and the limit, the records answer. */
	CHECK(vmspace_set_lock_limit(vm, vm->lock_table.bytes + PAGE_SIZE) == 0);
	record_allocs = 0;
	CHECK(lock_as_user(vm, 0, 3) == EAGAIN);
	CHECK(record_allocs == 1);
	CHECK(vm->lock_table.count == VM_LOCK_RANGES_MAX - 1U);
	CHECK(vm->lock_busy == 0);
	CHECK_BOOKS(1, 1);
	vmspace_put(vm);
	CHECK_BOOKS(0, 0);

	/* Room for exactly the gaps takes them all. */
	vm = setup(3);
	CHECK(lock_pages(vm, 1, 2) == 0);
	fill_table(vm, VM_LOCK_RANGES_MAX - 2U);
	record_allocs = 0;
	CHECK(lock_pages(vm, 0, 3) == 0);
	CHECK(record_allocs == 2);
	CHECK(wired_count(vm) == 3);
	CHECK_BOOKS(3, 3);
	vmspace_put(vm);
	CHECK_BOOKS(0, 0);

	/* Past the limit: the records stop at the last page it allows. */
	vm = setup(8);
	CHECK(lock_pages(vm, 1, 2) == 0);
	CHECK(lock_pages(vm, 3, 4) == 0);
	CHECK(lock_pages(vm, 5, 6) == 0);
	CHECK(lock_pages(vm, 7, 8) == 0);
	CHECK(vmspace_set_lock_limit(vm, 6U * PAGE_SIZE) == 0);
	record_allocs = 0;
	CHECK(lock_as_user(vm, 0, 8) == ENOMEM);
	CHECK(record_allocs == 2);
	CHECK(vm->lock_table.count == 4);
	CHECK_BOOKS(4, 4);

	/* A limit with room for every gap takes them. */
	CHECK(vmspace_set_lock_limit(vm, 8U * PAGE_SIZE) == 0);
	record_allocs = 0;
	CHECK(lock_as_user(vm, 0, 8) == 0);
	CHECK(record_allocs == 4);
	CHECK(wired_count(vm) == 8);
	CHECK_BOOKS(8, 8);
	vmspace_put(vm);
	CHECK_BOOKS(0, 0);
}

/* The model of the random case: one entry per page. */
#define RANDOM_PAGES	64U
#define RANDOM_STEPS	4000U

struct model {
	unsigned char mapped;
	unsigned char locked;
	unsigned char none;
	unsigned char writable;
	unsigned char committed;	/* private memory the space committed */
	unsigned char file;		/* a private mapping of the file */
	unsigned char written;		/* a store made the file page private */
	unsigned char charge;		/* what a locked page counts, when locked */
	unsigned char anon;
};

static struct model model[RANDOM_PAGES];
static uint64_t random_state = 0x2545f4914f6cdd1dULL;

static unsigned
next_random(
	unsigned below)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return (unsigned)((random_state >> 11) % below);
}

/* Compares the space with the model. */
static void
random_check(
	struct vmspace *vm,
	unsigned step)
{
	struct vm_region *region;
	struct vm_page *page;
	uint64_t count;
	uint64_t pages;
	uint64_t anon;
	uint64_t held;
	unsigned file_locked;
	unsigned index;
	size_t n;

	count = 0;
	pages = 0;
	anon = 0;
	held = 0;
	file_locked = 0;
	for (index = 0; index < RANDOM_PAGES; index++) {
		region = vmspace_find_region_locked(vm, AT(index), 1);
		CHECK((region != NULL) == model[index].mapped);
		page = page_at(vm, AT(index));
		if (model[index].locked) {
			count++;
			pages += model[index].charge;
			anon += model[index].anon;
			if (model[index].file)
				file_locked = 1;

			/* A file page not written stays the file's; others are wired. */
			if (model[index].file && !model[index].written) {
				if (page == NULL || page->object_page == NULL ||
				    page->private_page != NULL ||
				    page->wire_count != 0) {
					printf("step %u page %u: file page not held\n",
					    step, index);
					CHECK(0);
				}
			} else {
				held++;
				if (page == NULL || page->private_page == NULL ||
				    page->wire_count != 1 ||
				    (page->private_page->flags &
				    VM_PAGE_RESIDENT) == 0) {
					printf("step %u page %u: locked page not held\n",
					    step, index);
					CHECK(0);
				}
			}
		} else {
			CHECK(page == NULL || page->wire_count == 0);
		}
		CHECK(vm_lock_table_covers(&vm->lock_table, AT(index)) ==
		    model[index].locked);
	}
	for (n = 0; n < vm->lock_table.count; n++)
		CHECK(vm->lock_table.ranges[n]->flags == 0);
	CHECK(vm->lock_table.bytes == count * PAGE_SIZE);
	CHECK_BOOKS(pages, anon);
	CHECK(stats_wired() == held);

	/* The one page of the file is marked while a range that shows it is locked. */
	CHECK(file_page.locked == file_locked);
	CHECK(file_object.locked_pages == file_locked);
	CHECK((file_object.lock_tree != NULL) == (file_locked != 0));
}

/* A page of the model that is newly mapped: no lock and no store yet. */
static void
model_map(
	unsigned index,
	uint32_t prot,
	int file)
{
	memset(&model[index], 0, sizeof(model[index]));
	model[index].mapped = 1;
	model[index].none = prot == 0;
	model[index].writable = (prot & HAL_SPACE_WRITE) != 0;
	model[index].file = file;

	/* Private memory is committed once it can be used, a file's once written to. */
	model[index].committed = file ? model[index].writable : prot != 0;
}

/* mlock marks the cached pages of a file, and the last munlock takes the marks off. */
static void
run_file_marks(
	void)
{
	struct vmspace *vm;

	file_begin(2);
	vm = space_new();
	map_shared_file(vm, 0, 4, 0);
	map_private_file(vm, 16, 4, 0);

	/* The pages cached before and the pages read in are marked. */
	CHECK(lock_pages(vm, 0, 4) == 0);
	expect_marks(0, 4);
	CHECK(file_object.locked_pages == 4);
	CHECK(vm->lock_table.count == 1);
	CHECK(vm->lock_table.ranges[0]->object == &file_object);
	CHECK(vm->lock_table.ranges[0]->offset == 0);
	CHECK(vm->lock_table.ranges[0]->counted == 4U * PAGE_SIZE);

	/* The private mapping keeps the same pages of the file. */
	CHECK(lock_pages(vm, 16, 20) == 0);
	expect_marks(0, 4);
	CHECK(file_object.locked_pages == 4);
	CHECK(vm->lock_table.count == 2);
	CHECK(vm->lock_table.ranges[1]->object == &file_object);
	CHECK(vm->lock_table.ranges[1]->counted == 4U * PAGE_SIZE);

	/* One of two mappings keeps the marks. */
	CHECK(unlock_pages(vm, 0, 4) == 0);
	expect_marks(0, 4);
	CHECK(file_object.locked_pages == 4);

	CHECK(unlock_pages(vm, 19, 20) == 0);
	expect_marks(0, 3);
	CHECK(file_object.locked_pages == 3);

	CHECK(unlock_pages(vm, 16, 19) == 0);
	expect_marks(0, 0);
	CHECK(file_object.lock_tree == NULL);
	CHECK_BOOKS(0, 0);
}

/* A mapping that starts inside the file marks the pages it shows. */
static void
run_file_offset(
	void)
{
	struct vmspace *vm;
	struct vm_object_page *page;

	file_begin(8);
	vm = space_new();
	map_shared_file(vm, 0, 6, 2);
	CHECK(lock_pages(vm, 1, 3) == 0);
	expect_marks(3, 5);
	CHECK(file_object.locked_pages == 2);

	/* A page that enters the object again is marked as it enters. */
	page = object_page_at(&file_object, (off_t)3 * PAGE_SIZE);
	vm_object_page_index_remove(&file_object, page);
	CHECK(file_object.locked_pages == 1);
	CHECK(page->locked == 0);
	vm_object_page_index_insert(&file_object, page);
	expect_marks(3, 5);
	CHECK(file_object.locked_pages == 2);

	CHECK(unlock_pages(vm, 1, 3) == 0);
	expect_marks(0, 0);
}

/* munmap, MAP_FIXED and the end of the space take the marks off. */
static void
run_file_leave(
	void)
{
	struct vmspace *vm;

	file_begin(4);
	vm = space_new();
	map_shared_file(vm, 0, 8, 0);
	CHECK(lock_pages(vm, 0, 8) == 0);
	expect_marks(0, 8);
	CHECK(file_object.locked_pages == 8);

	CHECK(unmap_pages(vm, 6, 8) == 0);
	expect_marks(0, 6);
	CHECK(file_object.locked_pages == 6);

	CHECK(fixed_pages(vm, 0, 2) == 0);
	expect_marks(2, 6);
	CHECK(file_object.locked_pages == 4);

	vmspace_put(vm);
	expect_marks(0, 0);
	CHECK(file_object.lock_tree == NULL);
	CHECK_BOOKS(0, 0);
}

/* A page two spaces locked stays marked until both let it go. */
static void
run_file_two_spaces(
	void)
{
	struct vmspace *first;
	struct vmspace *second;

	file_begin(5);
	first = space_new();
	map_shared_file(first, 0, 4, 0);
	second = space_new();
	map_private_file(second, 0, 4, 1);
	CHECK(lock_pages(first, 0, 4) == 0);
	CHECK(lock_pages(second, 0, 4) == 0);
	expect_marks(0, 5);
	CHECK(file_object.locked_pages == 5);

	vmspace_put(first);
	expect_marks(1, 5);
	CHECK(file_object.locked_pages == 4);

	vmspace_put(second);
	expect_marks(0, 0);
	CHECK(file_object.lock_tree == NULL);
	CHECK_BOOKS(0, 0);
}

/* A file of more pages than one hold of the lock counts is marked whole. */
static void
run_file_large(
	void)
{
	struct vmspace *vm;

	file_begin(1100);
	vm = space_new();
	map_shared_file(vm, 0, 1200, 0);
	CHECK(lock_pages(vm, 0, 1200) == 0);
	expect_marks(0, 1200);
	CHECK(file_object.locked_pages == 1200);
	CHECK(vm->lock_table.count == 1);
	CHECK(vm->lock_table.ranges[0]->counted == 1200U * PAGE_SIZE);

	CHECK(unlock_pages(vm, 0, 1200) == 0);
	expect_marks(0, 0);
	CHECK(file_object.lock_tree == NULL);
}

/* munlock or munmap between two batches leaves the marks of what stays. */
static void
run_file_race(
	void)
{
	struct vmspace *vm;

	file_begin(1100);
	vm = space_new();
	map_shared_file(vm, 0, 1100, 0);
	hook_vm = vm;
	at_batch(2, hook_file_unlock);
	CHECK(lock_pages(vm, 0, 1100) == 0);
	expect_marks_but_hole(1100, 400, 700);
	CHECK(file_object.locked_pages == 800);
	CHECK(vm->lock_table.count == 2);
	vmspace_put(vm);
	expect_marks(0, 0);
	file_end();

	file_begin(1100);
	vm = space_new();
	map_shared_file(vm, 0, 1100, 0);
	hook_vm = vm;
	at_batch(2, hook_file_unmap);
	CHECK(lock_pages(vm, 0, 1100) == 0);
	expect_marks_but_hole(1100, 400, 700);
	CHECK(file_object.locked_pages == 800);
	CHECK(vm->lock_table.count == 2);
	vmspace_put(vm);
	expect_marks(0, 0);
	CHECK(file_object.lock_tree == NULL);
	CHECK_BOOKS(0, 0);
}

/* A kill while the pages are marked or read takes back every mark. */
static void
run_file_kill(
	void)
{
	struct vmspace *vm;

	file_begin(1100);
	vm = space_new();
	map_shared_file(vm, 0, 1100, 0);
	at_batch(2, hook_file_kill_batch);
	CHECK(lock_pages(vm, 0, 1100) == EINTR);
	CHECK(fatal_checks == 2);
	expect_marks(0, 0);
	CHECK(file_object.lock_tree == NULL);
	CHECK(vm->lock_table.count == 0);
	CHECK(vm->lock_busy == 0);
	CHECK_BOOKS(0, 0);

	/* Three batches and one that finds no more come before the pages are read. */
	kill_pending = 0;
	at_batch(5, hook_file_kill_marked);
	CHECK(lock_pages(vm, 0, 1100) == EINTR);
	CHECK(fatal_checks == 5);
	expect_marks(0, 0);
	CHECK(file_object.lock_tree == NULL);
	CHECK(vm->lock_table.count == 0);
	CHECK(vm->lock_busy == 0);
	CHECK_BOOKS(0, 0);
	kill_pending = 0;
}

/* A failed read takes back the marks of its mlock and keeps the older ones. */
static void
run_file_rollback(
	void)
{
	struct vmspace *vm;

	file_begin(8);
	vm = space_new();
	map_shared_file(vm, 0, 8, 0);
	CHECK(lock_pages(vm, 2, 4) == 0);
	expect_marks(2, 4);
	CHECK(file_object.locked_pages == 2);

	/* The new ranges are marked before the first read fails. */
	object_fault_shortage = 1;
	short_begin(vm, ENOMEM);
	at_batch(3, hook_expect_eight_marks);
	CHECK(lock_pages(vm, 0, 8) == EAGAIN);
	expect_marks(2, 4);
	CHECK(file_object.locked_pages == 2);
	CHECK(vm->lock_table.count == 1);
	EXPECT_RANGE(vm, 0, 2, 4);
	CHECK_BOOKS(1U * 2U, 0);
}

/* MS_INVALIDATE refuses a range the space itself locked a page of. */
static void
run_sync_locked(
	void)
{
	static const int waits[2] = { MS_SYNC, MS_ASYNC };
	struct vmspace *vm;
	struct vmspace *other;
	unsigned index;
	int flags;

	/* Shared pages at 0 to 3, private pages of the file at 4 and 5, anonymous at 6 and 7. */
	file_begin(6);
	vm = space_new();
	map_shared_file(vm, 0, 4, 0);
	map_private_file(vm, 4, 2, 4);
	CHECK(fixed_pages(vm, 6, 8) == 0);
	other = space_new();
	map_shared_file(other, 0, 4, 0);
	CHECK(lock_pages(vm, 3, 5) == 0);
	CHECK(lock_pages(vm, 7, 8) == 0);

	for (index = 0; index < 2; index++) {
		/* Every kind of locked page refuses the call, and nothing is written. */
		flags = waits[index] | MS_INVALIDATE;
		object_syncs = 0;
		CHECK(sync_pages(vm, 2, 4, flags) == EBUSY);
		CHECK(sync_pages(vm, 4, 5, flags) == EBUSY);
		CHECK(sync_pages(vm, 6, 8, flags) == EBUSY);
		CHECK(sync_pages(vm, 7, 10, flags) == EBUSY);
		CHECK(object_syncs == 0);

		/* Ranges next to locked pages, no invalidation or another space go through. */
		CHECK(sync_pages(vm, 0, 3, flags) == 0);
		CHECK(sync_pages(vm, 5, 7, flags) == 0);
		CHECK(sync_pages(vm, 0, 8, waits[index]) == 0);
		CHECK(sync_pages(other, 0, 4, flags) == 0);
		CHECK(object_syncs == 3);
		CHECK(sync_pages(vm, 9, 10, flags) == ENOMEM);
	}

	CHECK(unlock_pages(vm, 3, 5) == 0);
	CHECK(unlock_pages(vm, 7, 8) == 0);
	CHECK(sync_pages(vm, 0, 8, MS_SYNC | MS_INVALIDATE) == 0);

	/* The third check of an mlock of one range comes before its pages are read. */
	hook_vm = vm;
	at_batch(3, hook_sync_while_read);
	CHECK(lock_pages(vm, 0, 2) == 0);
	CHECK(batch_hook == NULL);
}

/*
 * Random calls against a model: anonymous and private file mappings, with
 * protections that commit memory after the mapping.
 */
static void
run_random(
	void)
{
	static const uint32_t prots[3] = {
		HAL_SPACE_READ | HAL_SPACE_WRITE, HAL_SPACE_READ, 0
	};
	struct vmspace *vm;
	struct vmspace *child;
	struct vm_region *region;
	unsigned char *source;
	unsigned step;
	unsigned first;
	unsigned past;
	unsigned index;
	uint32_t prot;
	int holes;
	int refused;
	int error;

	source = frame_new();
	file_page.owner = &file_object;
	file_page.pmem.paddr = (hal_physaddr_t)(uintptr_t)source;
	file_page.pmem.size = PAGE_SIZE;
	vm_object_page_index_insert(&file_object, &file_page);

	vm = setup(RANDOM_PAGES);
	for (index = 0; index < RANDOM_PAGES; index++)
		model_map(index, HAL_SPACE_READ | HAL_SPACE_WRITE, 0);

	for (step = 0; step < RANDOM_STEPS; step++) {
		first = next_random(RANDOM_PAGES);
		past = first + 1U + next_random(RANDOM_PAGES - first < 8U ?
		    RANDOM_PAGES - first : 8U);
		holes = 0;
		refused = 0;
		for (index = first; index < past; index++) {
			if (!model[index].mapped)
				holes = 1;
			if (!model[index].mapped || model[index].none)
				refused = 1;
		}
		switch (next_random(9)) {
		case 0:
			error = lock_pages(vm, first, past);
			CHECK(error == (refused ? ENOMEM : 0));
			if (refused)
				break;
			for (index = first; index < past; index++) {
				if (model[index].locked)
					continue;
				model[index].locked = 1;
				model[index].charge = model[index].file ? 2 : 1;
				model[index].anon = model[index].committed;
			}
			break;
		case 1:
			error = unlock_pages(vm, first, past);
			CHECK(error == (holes ? ENOMEM : 0));
			if (!holes)
				for (index = first; index < past; index++)
					model[index].locked = 0;
			break;
		case 2:
			CHECK(unmap_pages(vm, first, past) == 0);
			for (index = first; index < past; index++)
				memset(&model[index], 0, sizeof(model[index]));
			break;
		case 3:
			prot = prots[next_random(3)];
			error = vmspace_map_anon_fixed(vm, AT(first),
			    (size_t)(past - first) * PAGE_SIZE, prot, 0, &region);
			CHECK(error == 0);
			for (index = first; index < past; index++)
				model_map(index, prot, 0);
			break;
		case 4:
			prot = prots[next_random(3)];
			error = protect_pages(vm, first, past, prot);
			CHECK(error == (holes ? ENOMEM : 0));
			if (holes)
				break;
			for (index = first; index < past; index++) {
				model[index].none = prot == 0;
				model[index].writable =
				    (prot & HAL_SPACE_WRITE) != 0;
				if (model[index].file ? model[index].writable :
				    prot != 0)
					model[index].committed = 1;
			}
			break;
		case 5:
			if (model[first].mapped && model[first].writable) {
				fault(vm, AT(first), HAL_SPACE_WRITE);
				if (model[first].file)
					model[first].written = 1;
			}
			break;
		case 6:
			error = vm_reclaim_private_one(NULL);
			CHECK(error == 0 || error == EAGAIN);
			break;
		case 7:
			/* Each file mapping is one page: the fake file has one. */
			prot = prots[next_random(2)];
			CHECK(unmap_pages(vm, first, first + 1U) == 0);
			error = vmspace_map_file(vm, AT(first), PAGE_SIZE, prot,
			    &fake_file, 0, AT(first), PAGE_SIZE, &region);
			CHECK(error == 0);
			model_map(first, prot, 1);
			break;
		default:
			child = tail_fork(vm);
			CHECK(wired_count(child) == 0);
			check_memory(child);
			vmspace_put(child);
			break;
		}
		random_check(vm, step);
		check_memory(vm);
	}
	vmspace_put(vm);
	CHECK_BOOKS(0, 0);
	CHECK(committed == 0);
}

/* Takes memory away: no frame, and no swap to make one with. */
static void
short_begin(
	struct vmspace *vm,
	int answer)
{
	short_vm = vm;
	short_answer = answer;
	short_waits = 0;
	short_fresh = 0;
	short_refused = 0;
	short_flags = 0;
	short_active_seen = 0;
	short_left = 0;
	short_hook = NULL;
}

/* Gives everything back once the waits left are over. */
static void
hook_give_memory(
	void)
{
	if (short_left == 0 || --short_left != 0)
		return;
	alloc_refuse = 0;
	swap_absent = 0;
	only_space_maps = NULL;
}

/* Builds the mapping one path of a fault needs, and starts the shortage. */
static struct vmspace *
short_path_begin(
	enum short_path path)
{
	struct vm_region *region;
	struct vmspace *vm;
	void *source;
	int error;

	switch (path) {
	case SHORT_ANON:
		vm = setup(1);
		alloc_refuse = 1;
		swap_absent = 1;
		break;
	case SHORT_SWAPPED:
		vm = setup(1);
		fault_pages(vm, 0, 1);
		reclaim_all();
		CHECK((backing_at(vm, 0)->flags & VM_PAGE_SWAPPED) != 0);
		/* The swap stays, to be read from: nothing is left to take. */
		alloc_refuse = 1;
		break;
	case SHORT_COPY:
		vm = setup(1);
		fault_pages(vm, 0, 1);
		(void)tail_fork(vm);
		alloc_refuse = 1;
		swap_absent = 1;
		break;
	case SHORT_FILE:
		file_uncached = 1;
		vm = space_new();
		error = vmspace_map_file(vm, AT(0), PAGE_SIZE, HAL_SPACE_READ,
		    &fake_file, 0, AT(0), PAGE_SIZE, &region);
		CHECK(error == 0);
		pread_error = ENOMEM;
		break;
	case SHORT_CACHE_COPY:
		source = frame_new();
		file_page.owner = &file_object;
		file_page.pmem.paddr = (hal_physaddr_t)(uintptr_t)source;
		file_page.pmem.size = PAGE_SIZE;
		vm = space_new();
		error = vmspace_map_file(vm, AT(0), PAGE_SIZE,
		    HAL_SPACE_READ | HAL_SPACE_WRITE, &fake_file, 0, AT(0),
		    PAGE_SIZE, &region);
		CHECK(error == 0);
		fault(vm, AT(0), HAL_SPACE_READ);
		alloc_refuse = 1;
		swap_absent = 1;
		break;
	case SHORT_OBJECT:
		vm = space_new();
		(void)map_shared(vm, AT(0), 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
		object_fault_shortage = 1;
		break;
	default:
		vm = setup(1);
		only_space_maps = (hal_space_t)(uintptr_t)1;
		break;
	}
	return vm;
}

/* A user fault waits until memory comes back and then maps the page. */
static void
run_short_user_waits(
	void)
{
	struct vmspace *vm;

	vm = setup(2);
	short_begin(vm, 0);
	alloc_refuse = 1;
	swap_absent = 1;
	short_left = 3;
	short_hook = hook_give_memory;
	CHECK(vmspace_fault_user(vm, AT(0), HAL_SPACE_WRITE) == 0);
	CHECK(short_waits == 3);
	/* One clock times the whole fault. */
	CHECK(short_fresh == 1);
	CHECK(short_flags == WAITQ_INTERRUPTIBLE);
	CHECK(short_active_seen == 1);
	CHECK(fake_thread.vm_fault_active == 0);
	CHECK(page_at(vm, AT(0)) != NULL && page_at(vm, AT(0))->private_page != NULL);
}

/* Every path of a fault lets go of everything before it waits. */
static void
run_short_nothing_held(
	void)
{
	struct vmspace *vm;
	enum short_path path;
	int write;

	for (path = SHORT_ANON; path < SHORT_PATHS; path++) {
		vm = short_path_begin(path);
		short_vm = vm;
		short_answer = 0;
		short_waits = 0;
		short_left = 1;
		short_hook = hook_give_memory;
		write = path != SHORT_FILE;
		CHECK(vmspace_fault_user(vm, AT(0),
		    write ? HAL_SPACE_WRITE : HAL_SPACE_READ) == 0);
		CHECK(short_waits == 1);
		CHECK(page_at(vm, AT(0)) != NULL);
		CHECK(vm_depth == 0 && metadata_depth == 0 && reclaim_depth == 0);
		CHECK(alloc_refuse == 0 && only_space_maps == NULL);
		short_vm = NULL;
		short_hook = NULL;
		file_uncached = 0;
	}
}

/* A wait cut short by a signal or given up returns with nothing mapped. */
static void
run_short_user_eintr(
	void)
{
	struct vmspace *vm;
	int answers[2];
	unsigned index;

	answers[0] = EINTR;
	answers[1] = ENOMEM;
	for (index = 0; index < 2; index++) {
		vm = setup(1);
		short_begin(vm, answers[index]);
		alloc_refuse = 1;
		swap_absent = 1;
		CHECK(vmspace_fault_user(vm, AT(0), HAL_SPACE_WRITE) == 0);
		CHECK(short_waits == 1);
		CHECK(page_at(vm, AT(0)) == NULL);
		alloc_refuse = 0;
		swap_absent = 0;
		vmspace_put(vm);
	}
}

/* A kernel path waits and then gets ENOMEM, and a copy reports it as such. */
static void
run_short_copy_enomem(
	void)
{
	struct vmspace *vm;
	char bytes[16];

	vm = setup(1);
	short_begin(vm, ENOMEM);
	alloc_refuse = 1;
	swap_absent = 1;
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_WRITE) == ENOMEM);
	CHECK(short_waits == 1);
	CHECK(short_flags == 0);
	kern_memset(bytes, 1, sizeof(bytes));
	CHECK(vmspace_copy_to(vm, AT(0), bytes, sizeof(bytes)) == ENOMEM);
	CHECK(vmspace_copy_from(vm, bytes, AT(0), sizeof(bytes)) == ENOMEM);

	/* Memory that comes back lets the same call through. */
	short_begin(vm, 0);
	short_left = 2;
	short_hook = hook_give_memory;
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_WRITE) == 0);
	CHECK(short_waits == 2);
	CHECK(vmspace_copy_to(vm, AT(0), bytes, sizeof(bytes)) == 0);
}

/* Only a lack of memory at a map is waited for. */
static void
run_map_other_error(
	void)
{
	struct vmspace *vm;

	vm = setup(1);
	short_begin(vm, 0);
	fail_map_address = AT(0);
	fail_map_status = HAL_ERR_INVALID;
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_WRITE) == EFAULT);
	CHECK(short_waits == 0);
	CHECK(fail_map_address == 0);
	CHECK(page_at(vm, AT(0)) == NULL);
	vmspace_put(vm);

	/* The map of a page of an object. */
	vm = space_new();
	(void)map_shared(vm, AT(0), 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
	short_begin(vm, 0);
	fail_map_address = AT(0);
	fail_map_status = HAL_ERR_INVALID;
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_WRITE) == EFAULT);
	CHECK(short_waits == 0);
	CHECK(fail_map_address == 0);
	CHECK(page_at(vm, AT(0)) == NULL);
}

/* A fault inside a fault gives up at once and leaves the outer mark as it was. */
static void
run_fault_flag_nested(
	void)
{
	struct vmspace *vm;

	vm = setup(1);
	short_begin(vm, 0);
	fake_thread.vm_fault_active = 1;
	short_outer_active = 1;
	alloc_refuse = 1;
	swap_absent = 1;
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_WRITE) == ENOMEM);
	CHECK(short_refused == 1);
	CHECK(fake_thread.vm_fault_active == 1);
	alloc_refuse = 0;
	swap_absent = 0;
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_WRITE) == 0);
	CHECK(fake_thread.vm_fault_active == 1);
}

/* A file read that comes back short is read on, and only a lack of memory is retried. */
static void
run_short_file_read(
	void)
{
	struct vm_region *region;
	struct vmspace *vm;
	struct fake_pte *pte;
	const unsigned char *frame;
	size_t index;
	int error;

	file_uncached = 1;
	vm = space_new();
	error = vmspace_map_file(vm, AT(0), 4U * PAGE_SIZE, HAL_SPACE_READ,
	    &fake_file, 0, AT(0), 4U * PAGE_SIZE, &region);
	CHECK(error == 0);

	/* The rest of a short read is read for. */
	short_begin(vm, 0);
	pread_short = 100;
	CHECK(vmspace_fault(vm, AT(1), HAL_SPACE_READ) == 0);
	pte = pte_find(vm->space, AT(1));
	CHECK(pte != NULL);
	frame = (const unsigned char *)(uintptr_t)pte->paddr;
	for (index = 0; index < PAGE_SIZE; index++)
		CHECK(frame[index] == 1);
	CHECK(short_waits == 0);
	pread_short = 0;

	/* A read short of memory is waited for and made again. */
	pread_error = ENOMEM;
	short_answer = 0;
	CHECK(vmspace_fault(vm, AT(2), HAL_SPACE_READ) == 0);
	CHECK(short_waits == 1);

	/* A read that fails for another reason is an error at once. */
	pread_error = EIO;
	CHECK(vmspace_fault(vm, AT(3), HAL_SPACE_READ) == EIO);
	CHECK(short_waits == 1);
	file_uncached = 0;
}

/* A fault that finds no frame never writes a file's page back. */
static void
run_short_no_object_reclaim(
	void)
{
	struct vmspace *vm;

	vm = setup(2);
	short_begin(vm, EINTR);
	alloc_refuse = 1;
	swap_absent = 1;
	CHECK(vmspace_fault_user(vm, AT(0), HAL_SPACE_WRITE) == 0);
	CHECK(short_waits == 1);
	CHECK(object_reclaims == 0);
}

/*
 * A fork that copies a pinned page at once holds the locks, and takes a
 * frame or gives up without reclaiming.
 */
static void
run_short_fork_owned(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;
	int error;

	vm = setup(2);
	fault_pages(vm, 0, 2);
	backing_at(vm, 0)->pin_count = 1;
	short_begin(vm, ENOMEM);
	phys_modelled = 1;
	phys_free_pages = 0;
	child = NULL;
	error = vmspace_fork(vm, &child);
	CHECK(error == ENOMEM);
	CHECK(child == NULL);
	CHECK(swap_writes == 0);
	CHECK(object_reclaims == 0);
	CHECK(vm_depth == 0 && metadata_depth == 0 && reclaim_depth == 0);
	phys_modelled = 0;
	backing_at(vm, 0)->pin_count = 0;
}

/* A page that cannot be written is passed over by the next reclaim. */
static void
run_write_fails_moves_on(
	void)
{
	struct vmspace *vm;

	vm = setup(2);
	fault_pages(vm, 0, 2);
	swap_write_error = EIO;
	CHECK(vm_reclaim_private_one(NULL) == EIO);
	swap_write_error = 0;
	CHECK(vm_reclaim_private_one(NULL) == 0);
	CHECK((backing_at(vm, 0)->flags & VM_PAGE_RESIDENT) != 0);
	CHECK((backing_at(vm, 1)->flags & VM_PAGE_SWAPPED) != 0);
}

/* A frame allocation with nothing to take back reports it and never sleeps. */
static void
run_short_frame_no_sleep(
	void)
{
	struct kern_pmem memory;
	unsigned sleeps;

	(void)setup(2);
	swap_absent = 1;
	alloc_refuse = 1;
	sleeps = sleep_calls;
	CHECK(vm_reclaim_frame(&memory, NULL) == ENOMEM);
	CHECK(sleep_calls == sleeps);
	alloc_refuse = 0;
}

/* Inside the metadata lock a frame allocation takes no page back. */
static void
run_short_frame_metadata_owned(
	void)
{
	struct kern_pmem memory;
	struct vmspace *vm;

	vm = setup(2);
	fault_pages(vm, 0, 2);
	phys_modelled = 1;
	phys_free_pages = 0;
	vm_metadata_enter();
	CHECK(vm_reclaim_frame(&memory, NULL) == ENOMEM);
	vm_metadata_leave();
	CHECK(swap_writes == 0);
	CHECK((backing_at(vm, 0)->flags & VM_PAGE_RESIDENT) != 0);
	phys_modelled = 0;
}

/*
 * With no swap the page-out worker goes on to a file's object page and takes
 * no anonymous page back; it goes on too when a write to swap fails.
 */
static void
run_no_swap_file_page(
	void)
{
	struct vmspace *vm;

	vm = setup(2);
	fault_pages(vm, 0, 2);
	swap_absent = 1;
	object_reclaims = 0;
	CHECK(vm_reclaim_one() == ENOMEM);
	CHECK(object_reclaims == 1);
	CHECK(swap_writes == 0);
	CHECK(pte_find(vm->space, AT(0)) != NULL);
	CHECK(pte_find(vm->space, AT(1)) != NULL);

	swap_absent = 0;
	swap_write_error = EIO;
	CHECK(vm_reclaim_one() == ENOMEM);
	CHECK(object_reclaims == 2);
	swap_write_error = 0;
}

/* Checks the object reclaim calls made since the last check, in order. */
static void
expect_object_order(
	const char *order)
{
	unsigned count;

	for (count = 0; order[count] != '\0'; count++) {
		CHECK(count < object_orders);
		CHECK(object_order[count] == order[count]);
	}
	CHECK(object_orders == count);
	object_orders = 0;
}

/*
 * The page-out worker looks for an unused file page before it swaps, again
 * only when no private page could be taken, and writes a file page back last.
 */
static void
run_vm_reclaim_one_order(
	void)
{
	struct vm_reclaim_stats before;
	struct vm_reclaim_stats after;
	struct vmspace *vm;

	vm = setup(4);
	fault_pages(vm, 0, 4);

	/* An unused file page ends the call: nothing goes to swap. */
	mapped_answers[0] = 0;
	vm_reclaim_get_stats(&before);
	CHECK(vm_reclaim_one() == 0);
	vm_reclaim_get_stats(&after);
	CHECK(swap_writes == 0);
	CHECK(after.reclaims == before.reclaims + 1U);
	expect_object_order("0");

	/* No such page: a private page goes to swap, and nothing more is asked. */
	mapped_answers[0] = ENOMEM;
	CHECK(vm_reclaim_one() == 0);
	CHECK(swap_writes == 1);
	expect_object_order("0");

	/* Without swap the urgent search follows, and the writeback last. */
	swap_absent = 1;
	CHECK(vm_reclaim_one() == ENOMEM);
	expect_object_order("01o");

	/* The urgent search finding a page ends the call. */
	mapped_answers[1] = 0;
	vm_reclaim_get_stats(&before);
	CHECK(vm_reclaim_one() == 0);
	vm_reclaim_get_stats(&after);
	CHECK(after.reclaims == before.reclaims + 1U);
	expect_object_order("01");
	CHECK(swap_writes == 1);
}

/* How many anonymous pages stand before the one that can be given back. */
#define SCAN_ANONYMOUS	1000U

/*
 * With no swap one walk looks at a few pages and the next goes on from
 * there, until the clean page is reached; with no clean page there is no
 * walk.  With a swap the oldest page is taken, as before.
 */
static void
run_no_swap_scan_bound(
	void)
{
	struct vm_shortage_stats before;
	struct vm_shortage_stats after;
	struct vm_region *region;
	struct vmspace *vm;
	unsigned locks;
	unsigned tries;
	int result;

	file_uncached = 1;
	vm = setup(SCAN_ANONYMOUS);
	fault_pages(vm, 0, SCAN_ANONYMOUS);
	result = vmspace_map_file(vm, AT(SCAN_ANONYMOUS), PAGE_SIZE,
	    HAL_SPACE_READ, &fake_file, 0, AT(SCAN_ANONYMOUS), PAGE_SIZE,
	    &region);
	CHECK(result == 0);
	CHECK(vmspace_fault(vm, AT(SCAN_ANONYMOUS), HAL_SPACE_READ) == 0);

	/* With a swap the oldest page goes to it. */
	CHECK(vm_reclaim_private_one(NULL) == 0);
	CHECK((backing_at(vm, 0)->flags & VM_PAGE_SWAPPED) != 0);
	CHECK(swap_writes == 1);

	/* Without one a walk is short, and the clean page is reached. */
	swap_absent = 1;
	result = EAGAIN;
	for (tries = 0; tries < 16 && result != 0; tries++) {
		vm_reclaim_copy_scan_stats(&before);
		result = vm_reclaim_private_one(NULL);
		vm_reclaim_copy_scan_stats(&after);
		CHECK(after.scans == before.scans + 1);
		CHECK(after.scanned - before.scanned <= 128U);
		CHECK(after.scan_us > before.scan_us);
	}

	CHECK(result == 0);
	CHECK(tries >= 8);
	CHECK(pte_find(vm->space, AT(SCAN_ANONYMOUS)) == NULL);
	CHECK(pte_find(vm->space, AT(1)) != NULL);
	CHECK(pte_find(vm->space, AT(SCAN_ANONYMOUS - 1U)) != NULL);
	CHECK(swap_writes == 1);

	/* With nothing clean left nothing is walked and no lock is taken. */
	locks = reclaim_locks;
	vm_reclaim_copy_scan_stats(&before);
	CHECK(vm_reclaim_private_one(NULL) == EAGAIN);
	vm_reclaim_copy_scan_stats(&after);
	CHECK(reclaim_locks == locks);
	CHECK(after.scans == before.scans);
	swap_absent = 0;
	file_uncached = 0;
}

/* How many pinned pages a short walk is filled with. */
#define SCAN_PINNED	128U

/*
 * With no swap, pinned clean pages at the old end are passed over and the
 * clean page beyond them is reached.
 */
static void
run_no_swap_pinned_clean(
	void)
{
	struct vm_region *region;
	struct vmspace *vm;
	unsigned index;
	unsigned tries;
	int result;

	file_uncached = 1;
	vm = space_new();
	result = vmspace_map_file(vm, AT(0), (SCAN_PINNED + 1U) * PAGE_SIZE,
	    HAL_SPACE_READ, &fake_file, 0, AT(0),
	    (SCAN_PINNED + 1U) * PAGE_SIZE, &region);
	CHECK(result == 0);
	for (index = 0; index <= SCAN_PINNED; index++)
		CHECK(vmspace_fault(vm, AT(index), HAL_SPACE_READ) == 0);
	for (index = 0; index < SCAN_PINNED; index++)
		backing_at(vm, index)->pin_count = 1;

	swap_absent = 1;
	result = EAGAIN;
	for (tries = 0; tries < 4 && result != 0; tries++)
		result = vm_reclaim_private_one(NULL);
	CHECK(result == 0);
	CHECK(pte_find(vm->space, AT(SCAN_PINNED)) == NULL);

	for (index = 0; index < SCAN_PINNED; index++)
		backing_at(vm, index)->pin_count = 0;
	swap_absent = 0;
	file_uncached = 0;
}

/*
 * A thread marked as ending takes a page under the floor of the frames, down
 * to the floor of the kernel, and no other thread does.
 */
static void
run_short_ending_floor(
	void)
{
	struct vmspace *vm;

	vm = setup(2);
	short_begin(vm, ENOMEM);
	swap_absent = 1;
	/*
	 * Under the floor of the frames, and under the count the reclaim
	 * takes a frame at (vm_free_min_pages()), with room for the page
	 * tables above the floor of the kernel.
	 */
	phys_floor_frame = 20;
	phys_floor_kernel = 2;
	phys_free_pages = 15;
	phys_modelled = 1;
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_WRITE) == ENOMEM);
	fake_thread.vm_exit_deadline = UINT64_MAX;
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_WRITE) == 0);
	phys_free_pages = 2;
	CHECK(vmspace_fault(vm, AT(1), HAL_SPACE_WRITE) == ENOMEM);
	fake_thread.vm_exit_deadline = 0;
	phys_modelled = 0;
}

/* The counts of a space follow its private pages through a fork, a copy, swap and an unmap. */
static void
run_memory_counts(
	void)
{
	struct vmspace *vm;
	struct vmspace *child;

	vm = setup(4);
	EXPECT_MEMORY(vm, 0, 0);
	fault_pages(vm, 0, 3);
	EXPECT_MEMORY(vm, 3, 0);

	/* A shared page counts in both spaces, and a copy leaves the number as it was. */
	child = tail_fork(vm);
	EXPECT_MEMORY(vm, 3, 0);
	EXPECT_MEMORY(child, 3, 0);
	fault(child, AT(0), HAL_SPACE_WRITE);
	EXPECT_MEMORY(vm, 3, 0);
	EXPECT_MEMORY(child, 3, 0);

	/* Pages on swap leave every count, and one read back by one space is in both again. */
	reclaim_all();
	EXPECT_MEMORY(vm, 0, 0);
	EXPECT_MEMORY(child, 0, 0);
	fault(vm, AT(1), HAL_SPACE_READ);
	EXPECT_MEMORY(vm, 1, 0);
	EXPECT_MEMORY(child, 1, 0);

	/* A fork of pages on swap has the one page that is in memory. */
	vmspace_put(child);
	child = tail_fork(vm);
	EXPECT_MEMORY(child, 1, 0);

	/* A store to a page on swap that the two share is a page of one space. */
	fault(child, AT(2), HAL_SPACE_WRITE);
	EXPECT_MEMORY(child, 2, 0);
	check_memory(vm);

	/* An unmap takes the pages of its own space only. */
	CHECK(unmap_pages(vm, 0, 4) == 0);
	EXPECT_MEMORY(vm, 0, 0);
	EXPECT_MEMORY(child, 2, 0);
	vmspace_put(child);
	EXPECT_MEMORY(vm, 0, 0);
}

/* The pages of a file count apart, until a store copies one or the page is dropped. */
static void
run_memory_counts_file(
	void)
{
	struct vmspace *vm;
	struct vm_region *region;
	int error;

	/* Two mappings of one page of the file are two pages of the space; nothing is locked. */
	file_begin(1);
	object_fault_hook = NULL;
	vm = space_new();
	error = vmspace_map_file(vm, AT(0), PAGE_SIZE,
	    HAL_SPACE_READ | HAL_SPACE_WRITE, &fake_file, 0, AT(0), PAGE_SIZE,
	    &region);
	CHECK(error == 0);
	map_shared_file(vm, 16, 1, 0);
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_READ) == 0);
	CHECK(vmspace_fault(vm, AT(16), HAL_SPACE_READ) == 0);
	EXPECT_MEMORY(vm, 0, 2);

	/* A store to the private one makes it a page of the space's own. */
	fault(vm, AT(0), HAL_SPACE_WRITE);
	EXPECT_MEMORY(vm, 1, 1);
	CHECK(unmap_pages(vm, 0, 17) == 0);
	EXPECT_MEMORY(vm, 0, 0);

	/* A clean page of a file that is not cached is dropped, not swapped. */
	file_uncached = 1;
	swap_absent = 1;
	error = vmspace_map_file(vm, AT(32), PAGE_SIZE, HAL_SPACE_READ,
	    &fake_file, 0, AT(32), PAGE_SIZE, &region);
	CHECK(error == 0);
	CHECK(vmspace_fault(vm, AT(32), HAL_SPACE_READ) == 0);
	EXPECT_MEMORY(vm, 1, 0);
	CHECK(vm_reclaim_private_one(NULL) == 0);
	EXPECT_MEMORY(vm, 0, 0);
}

/* A page is divided among its mappings, and the parts of all spaces make the pages in memory. */
static void
run_memory_measure(
	void)
{
	struct vm_reclaim_stats stats;
	struct vm_memory_usage usage;
	struct vmspace *vm;
	struct vmspace *child;
	struct vmspace *third;

	/* Alone, every page is the space's own. */
	vm = setup(4);
	fault_pages(vm, 0, 3);
	EXPECT_MEASURE(vm, 3U * PAGE_SIZE, 3U * PAGE_SIZE, 0);

	/* After a fork and one store, two pages are shared by two. */
	child = tail_fork(vm);
	EXPECT_MEASURE(vm, 3U * PAGE_SIZE / 2U, 0, 0);
	fault(child, AT(0), HAL_SPACE_WRITE);
	EXPECT_MEASURE(vm, 2U * PAGE_SIZE, PAGE_SIZE, 0);
	EXPECT_MEASURE(child, 2U * PAGE_SIZE, PAGE_SIZE, 0);

	/* With a third space: one page by two, and two by three. */
	third = tail_fork(vm);
	EXPECT_MEASURE(vm, PAGE_SIZE / 2U + 2U * PAGE_SIZE / 3U, 0, 0);
	EXPECT_MEASURE(child, PAGE_SIZE + 2U * PAGE_SIZE / 3U, PAGE_SIZE, 0);

	/* The parts of the three make the pages in memory, but for less than a byte each. */
	stats_wired();
	vm_reclaim_get_stats(&stats);
	CHECK(stats.resident == 4);
	CHECK(vmspace_memory_measure(vm, &usage) == 0);
	CHECK(usage.proportional * 2U + PAGE_SIZE + 2U * PAGE_SIZE / 3U + 3U >= 4U * PAGE_SIZE);
	CHECK(usage.proportional * 2U + PAGE_SIZE + 2U * PAGE_SIZE / 3U <= 4U * PAGE_SIZE);

	/* On swap a page is in no measure but that of swap. */
	vmspace_put(third);
	reclaim_all();
	EXPECT_MEASURE(vm, 0, 0, 3U * PAGE_SIZE);
	fault(vm, AT(1), HAL_SPACE_READ);
	EXPECT_MEASURE(vm, PAGE_SIZE / 2U, 0, 2U * PAGE_SIZE);

	/* The pages of a space that ends are the other's own again. */
	vmspace_put(child);
	EXPECT_MEASURE(vm, PAGE_SIZE, PAGE_SIZE, 2U * PAGE_SIZE);
}

/* A page of a file that one space maps twice has two mappings, so neither is the only one. */
static void
run_memory_measure_file(
	void)
{
	struct vmspace *vm;
	struct vmspace *other;

	file_begin(1);
	object_fault_hook = NULL;
	vm = space_new();
	map_shared_file(vm, 0, 1, 0);
	CHECK(vmspace_fault(vm, AT(0), HAL_SPACE_READ) == 0);
	EXPECT_MEASURE(vm, PAGE_SIZE, PAGE_SIZE, 0);

	/* The second mapping of the same space. */
	map_shared_file(vm, 16, 1, 0);
	CHECK(vmspace_fault(vm, AT(16), HAL_SPACE_READ) == 0);
	EXPECT_MEMORY(vm, 0, 2);
	EXPECT_MEASURE(vm, PAGE_SIZE, 0, 0);

	/* Another space has a third of the page. */
	other = space_new();
	map_shared_file(other, 0, 1, 0);
	CHECK(vmspace_fault(other, AT(0), HAL_SPACE_READ) == 0);
	EXPECT_MEASURE(vm, 2U * PAGE_SIZE / 3U, 0, 0);
	EXPECT_MEASURE(other, PAGE_SIZE / 3U, 0, 0);
}

/* A large region takes many batches, is right when its index changes between them, and can be stopped. */
static void
run_memory_measure_large(
	void)
{
	struct vm_memory_usage usage;
	struct vmspace *vm;

	/* More pages than one hold of the locks measures, and a region after them. */
	vm = setup(MEASURE_PAGES);
	(void)map_private(vm, AT(MEASURE_PAGES + 8U), 1, HAL_SPACE_READ | HAL_SPACE_WRITE);
	fault(vm, AT(MEASURE_PAGES + 8U), HAL_SPACE_WRITE);
	fault_pages(vm, 0, MEASURE_PAGES / 4U);
	EXPECT_MEASURE(vm, (MEASURE_PAGES / 4U + 1U) * PAGE_SIZE,
	    (MEASURE_PAGES / 4U + 1U) * PAGE_SIZE, 0);
	CHECK(fatal_checks > 2);

	/* The rest of the pages come between two batches, and the index is made again. */
	measured_vm = vm;
	at_batch(3, hook_grow_index);
	CHECK(vmspace_memory_measure(vm, &usage) == 0);
	CHECK(batch_hook == NULL);
	CHECK(usage.resident == (MEASURE_PAGES + 1U) * PAGE_SIZE);
	CHECK(usage.unique == usage.resident);
	check_memory(vm);

	/* A caller that is killed stops at the next batch. */
	at_batch(2, hook_kill);
	CHECK(vmspace_memory_measure(vm, &usage) == EINTR);
	kill_pending = 0;
	CHECK(fatal_checks == 2);
}

static const struct test_case lock_cases[] = {
	{ "queue_skips_wired", run_queue_skips_wired },
	{ "two_mappings", run_two_mappings },
	{ "cow_moves_wire", run_cow_moves_wire },
	{ "cow_unwired", run_cow_unwired },
	{ "fork_child", run_fork_child },
	{ "memory_counts", run_memory_counts },
	{ "memory_counts_file", run_memory_counts_file },
	{ "memory_measure", run_memory_measure },
	{ "memory_measure_file", run_memory_measure_file },
	{ "memory_measure_large", run_memory_measure_large },
	{ "swapped_then_locked", run_swapped_then_locked },
	{ "wire_swapped", run_wire_swapped },
	{ "wire_backing_busy", run_wire_backing_busy },
	{ "busy_not_read", run_busy_not_read },
	{ "pinned_no_wait", run_pinned_no_wait },
	{ "track_after_unlock", run_track_after_unlock },
	{ "fault_fails_untracked", run_fault_fails_untracked },
	{ "lock_twice", run_lock_twice },
	{ "rollback", run_rollback },
	{ "race_unlock", run_race_unlock },
	{ "race_unmap", run_race_unmap },
	{ "race_fixed", run_race_fixed },
	{ "race_protect", run_race_protect },
	{ "race_unmap_then_fail", run_race_unmap_then_fail },
	{ "busy_serializes", run_busy_serializes },
	{ "kill_waiting", run_kill_waiting },
	{ "kill_populating", run_kill_populating },
	{ "fork_during_lock", run_fork_during_lock },
	{ "rlimit", run_rlimit },
	{ "system_limit", run_system_limit },
	{ "ranges_max", run_ranges_max },
	{ "unmap_locked", run_unmap_locked },
	{ "fixed_locked", run_fixed_locked },
	{ "spare_nomem_unmap", run_spare_nomem_unmap },
	{ "spare_nomem_fixed", run_spare_nomem_fixed },
	{ "spare_nomem_unlock", run_spare_nomem_unlock },
	{ "brk_shrink", run_brk_shrink },
	{ "brk_shrink_middle", run_brk_shrink_middle },
	{ "brk_shrink_large", run_brk_shrink_large },
	{ "destroy", run_destroy },
	{ "prot_none", run_prot_none },
	{ "shared_file", run_shared_file },
	{ "stack_deep", run_stack_deep },
	{ "ranges_args", run_ranges_args },
	{ "drain", run_drain },
	{ "lock_order", run_lock_order },
	{ "lock_limit", run_lock_limit },
	{ "refused_destroy", run_refused_destroy },
	{ "over_room", run_over_room },
	{ "file_marks", run_file_marks },
	{ "file_offset", run_file_offset },
	{ "file_leave", run_file_leave },
	{ "file_two_spaces", run_file_two_spaces },
	{ "file_large", run_file_large },
	{ "file_race", run_file_race },
	{ "file_kill", run_file_kill },
	{ "file_rollback", run_file_rollback },
	{ "sync_locked", run_sync_locked },
	{ "random", run_random },
	{ "short_user_waits", run_short_user_waits },
	{ "short_nothing_held", run_short_nothing_held },
	{ "short_user_eintr", run_short_user_eintr },
	{ "short_copy_enomem", run_short_copy_enomem },
	{ "map_other_error", run_map_other_error },
	{ "fault_flag_nested", run_fault_flag_nested },
	{ "short_file_read", run_short_file_read },
	{ "short_no_object_reclaim", run_short_no_object_reclaim },
	{ "short_fork_owned", run_short_fork_owned },
	{ "write_fails_moves_on", run_write_fails_moves_on },
	{ "short_ending_floor", run_short_ending_floor },
	{ "short_frame_no_sleep", run_short_frame_no_sleep },
	{ "short_frame_metadata_owned", run_short_frame_metadata_owned },
	{ "no_swap_file_page", run_no_swap_file_page },
	{ "no_swap_scan_bound", run_no_swap_scan_bound },
	{ "no_swap_pinned_clean", run_no_swap_pinned_clean },
	{ "vm_reclaim_one_order", run_vm_reclaim_one_order },
};

/*
 * Runs the one case the argument names.
 */
int
main(
	int argc,
	char **argv)
{
	size_t index;
	int differs;

	/* The stubs this file replaces leave these unused. */
	(void)cases;
	(void)swap_next_slot;

	CHECK(argc == 2);
	for (index = 0; index < sizeof(lock_cases) / sizeof(lock_cases[0]); index++) {
		differs = strcmp(argv[1], lock_cases[index].name);
		if (differs != 0)
			continue;
		vm_reclaim_init();
		lock_cases[index].run();
		CHECK(zero_refused == 0);
		CHECK(vm_depth == 0);
		CHECK(metadata_depth == 0);
		CHECK(reclaim_depth == 0);
		CHECK(stats_disagreements == 0);
		printf("%s: PASS\n", argv[1]);
		return 0;
	}

	printf("FAIL: no case %s\n", argv[1]);
	return 1;
}

/* The counts a space keeps, which must be the numbers given and the ones of its pages. */
static void
expect_memory(
	struct vmspace *vm,
	unsigned private_pages,
	unsigned object_pages,
	int line)
{
	struct vm_memory_usage usage;

	check_memory(vm);
	vmspace_memory_counts(vm, &usage);
	if (usage.shared != (uint64_t)object_pages * PAGE_SIZE ||
	    usage.resident != (uint64_t)(private_pages + object_pages) * PAGE_SIZE) {
		printf("FAIL line %d: %lu bytes in memory, %lu of them shared\n",
		    line, (unsigned long)usage.resident,
		    (unsigned long)usage.shared);
		fflush(NULL);
		exit(1);
	}
}

/* Counts the pages of a space that are in memory, one by one. */
static void
count_memory(
	struct vmspace *vm,
	unsigned *private_pages,
	unsigned *object_pages)
{
	struct vm_region *region;
	struct vm_page *page;
	unsigned flags;

	*private_pages = 0;
	*object_pages = 0;
	for (region = vm->regions; region != NULL; region = region->next) {
		for (page = region->pages; page != NULL; page = page->next) {
			if (page->object_link != NULL)
				(*object_pages)++;
			if (page->private_page == NULL)
				continue;
			flags = page->private_page->flags;
			if ((flags & VM_PAGE_RESIDENT) != 0)
				(*private_pages)++;
		}
	}
}

/* The counts a space keeps, which must be the ones of its pages. */
static void
check_memory(
	struct vmspace *vm)
{
	struct vm_memory_usage measured;
	struct vm_memory_usage usage;
	unsigned private_pages;
	unsigned object_pages;

	count_memory(vm, &private_pages, &object_pages);
	vmspace_memory_counts(vm, &usage);
	CHECK(usage.shared == (uint64_t)object_pages * PAGE_SIZE);
	CHECK(usage.resident == (uint64_t)(private_pages + object_pages) * PAGE_SIZE);

	/* A walk finds the same, and its parts are in order. */
	CHECK(vmspace_memory_measure(vm, &measured) == 0);
	CHECK(measured.resident == usage.resident);
	CHECK(measured.shared == usage.shared);
	CHECK(measured.unique <= measured.proportional);
	CHECK(measured.proportional <= measured.resident);
}

/* What a walk of a space gives, the divided field to the byte below. */
static void
expect_measure(
	struct vmspace *vm,
	uint64_t proportional,
	uint64_t unique,
	uint64_t swapped,
	int line)
{
	struct vm_memory_usage usage;

	fatal_checks = 0;
	CHECK(vmspace_memory_measure(vm, &usage) == 0);
	if (usage.proportional != proportional || usage.unique != unique ||
	    usage.swapped != swapped) {
		printf("FAIL line %d: proportional %lu, unique %lu, swapped %lu\n",
		    line, (unsigned long)usage.proportional,
		    (unsigned long)usage.unique, (unsigned long)usage.swapped);
		fflush(NULL);
		exit(1);
	}
}

/* Brings in the pages that are left of the large region. */
static void
hook_grow_index(
	void)
{
	fault_pages(measured_vm, MEASURE_PAGES / 4U, MEASURE_PAGES);
}

/* A new space with one private read-write mapping of the pages at AT(0). */
static struct vmspace *
setup(
	size_t pages)
{
	struct vmspace *vm;

	vm = space_new();
	(void)map_private(vm, BASE, pages, HAL_SPACE_READ | HAL_SPACE_WRITE);
	return vm;
}

static void
fault_pages(
	struct vmspace *vm,
	unsigned first,
	unsigned past)
{
	unsigned index;

	for (index = first; index < past; index++)
		fault(vm, AT(index), HAL_SPACE_WRITE);
}

static int
lock_pages(
	struct vmspace *vm,
	unsigned first,
	unsigned past)
{
	return vmspace_lock(vm, AT(first), (size_t)(past - first) * PAGE_SIZE, 1);
}

static int
lock_as_user(
	struct vmspace *vm,
	unsigned first,
	unsigned past)
{
	return vmspace_lock(vm, AT(first), (size_t)(past - first) * PAGE_SIZE, 0);
}

static int
unlock_pages(
	struct vmspace *vm,
	unsigned first,
	unsigned past)
{
	return vmspace_unlock(vm, AT(first), (size_t)(past - first) * PAGE_SIZE);
}

static int
unmap_pages(
	struct vmspace *vm,
	unsigned first,
	unsigned past)
{
	return vmspace_unmap(vm, AT(first), (size_t)(past - first) * PAGE_SIZE);
}

static int
fixed_pages(
	struct vmspace *vm,
	unsigned first,
	unsigned past)
{
	struct vm_region *region;

	return vmspace_map_anon_fixed(vm, AT(first),
	    (size_t)(past - first) * PAGE_SIZE,
	    HAL_SPACE_READ | HAL_SPACE_WRITE, 0, &region);
}

static int
protect_pages(
	struct vmspace *vm,
	unsigned first,
	unsigned past,
	uint32_t prot)
{
	return vmspace_protect(vm, AT(first), (size_t)(past - first) * PAGE_SIZE,
	    prot);
}

/* The mapping of an address, or NULL when nothing is mapped or no page is there. */
static struct vm_page *
page_at(
	struct vmspace *vm,
	uintptr_t address)
{
	struct vm_region *region;

	region = vmspace_find_region_locked(vm, address, 1);
	if (region == NULL)
		return NULL;
	return vmspace_find_page(region, address);
}

static unsigned
wired(
	struct vmspace *vm,
	unsigned page)
{
	struct vm_page *mapping;

	mapping = page_at(vm, AT(page));
	if (mapping == NULL)
		return 0;
	return mapping->wire_count;
}

static unsigned
wired_count(
	struct vmspace *vm)
{
	struct vm_region *region;
	struct vm_page *page;
	unsigned count;

	count = 0;
	for (region = vm->regions; region != NULL; region = region->next)
		for (page = region->pages; page != NULL; page = page->next)
			count += page->wire_count;
	return count;
}

static struct vm_private_page *
backing_at(
	struct vmspace *vm,
	unsigned page)
{
	struct vm_page *mapping;

	mapping = page_at(vm, AT(page));
	CHECK(mapping != NULL && mapping->private_page != NULL);
	return mapping->private_page;
}

/* The wired count of the statistics, which must agree with the pages. */
static uint32_t
stats_wired(
	void)
{
	struct vm_reclaim_stats stats;

	vm_reclaim_get_stats(&stats);
	CHECK(stats_disagreements == 0);
	return stats.wired;
}

static void
expect_range(
	struct vmspace *vm,
	size_t index,
	uintptr_t start,
	uintptr_t end,
	int line)
{
	if (index >= vm->lock_table.count ||
	    vm->lock_table.ranges[index]->start != start ||
	    vm->lock_table.ranges[index]->size != end - start) {
		printf("FAIL line %d: range %zu is not [%lx, %lx)\n", line,
		    index, (unsigned long)start, (unsigned long)end);
		fflush(NULL);
		exit(1);
	}
}

/* Runs a hook before the numbered signal check from now. */
static void
at_batch(
	unsigned number,
	void (*hook)(void))
{
	fatal_checks = 0;
	batch_hook_at = number;
	batch_hook = hook;
}

/* Wires or unwires a mapping as the lock code does. */
static void
wire_by_hand(
	struct vmspace *vm,
	struct vm_page *page,
	int wire)
{
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);
	if (wire)
		vm_page_wire(page);
	else
		vm_page_unwire(page);
	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();
}

/* Puts the first pages of the file in the cache, as reads of them would. */
static void
file_begin(
	unsigned resident)
{
	struct vm_object_page *page;
	unsigned index;

	/* The first page is the one filled by hand. */
	file_page.owner = &file_object;
	if (file_page.pmem.size == 0) {
		file_page.pmem.paddr = (hal_physaddr_t)(uintptr_t)frame_new();
		file_page.pmem.size = PAGE_SIZE;
	}

	for (index = 0; index < resident; index++) {
		page = object_page_at(&file_object, (off_t)index * PAGE_SIZE);
		vm_object_page_index_insert(&file_object, page);
	}

	object_fault_hook = hook_enter_object;
}

/* msync() of the pages [first, past) of a space. */
static int
sync_pages(
	struct vmspace *vm,
	unsigned first,
	unsigned past,
	int flags)
{
	return vmspace_sync(vm, AT(first), (size_t)(past - first) * PAGE_SIZE, flags);
}

/* Takes every page of the file out of the cache. */
static void
file_end(
	void)
{
	struct vm_object_page *page;

	page = vm_object_page_at_or_after(&file_object, 0);
	while (page != NULL) {
		vm_object_page_index_remove(&file_object, page);
		page = vm_object_page_at_or_after(&file_object, 0);
	}
}

/*
 * A page a fault reads in enters the cache, and it is marked by then: every
 * fault of these cases comes from mlock.
 */
static void
hook_enter_object(
	struct vm_object *object,
	struct vm_object_page *page)
{
	struct vm_object_page *cached;

	cached = vm_object_page_at_or_after(object, (uint64_t)page->offset);
	if (cached != page)
		vm_object_page_index_insert(object, page);

	CHECK(page->locked == 1);
}

/* The cached pages of the file in [first, past) are marked, and no other. */
static void
expect_marks(
	unsigned first,
	unsigned past)
{
	struct vm_object_page *page;
	uint64_t number;
	unsigned expected;
	unsigned marked;

	marked = 0;
	page = vm_object_page_at_or_after(&file_object, 0);
	while (page != NULL) {
		number = (uint64_t)page->offset / PAGE_SIZE;
		expected = 0;
		if (number >= first && number < past)
			expected = 1;
		if (page->locked != expected) {
			printf("FAIL: file page %lu mark %u, not %u\n",
			    (unsigned long)number, page->locked, expected);
			CHECK(0);
		}
		marked += page->locked;
		page = vm_object_page_at_or_after(&file_object,
		    (uint64_t)page->offset + 1U);
	}
	CHECK(file_object.locked_pages == marked);
}

/* The cached pages below past are marked but those in [hole, hole_past). */
static void
expect_marks_but_hole(
	unsigned past,
	unsigned hole,
	unsigned hole_past)
{
	struct vm_object_page *page;
	uint64_t number;
	unsigned expected;
	unsigned marked;

	marked = 0;
	page = vm_object_page_at_or_after(&file_object, 0);
	while (page != NULL) {
		number = (uint64_t)page->offset / PAGE_SIZE;
		expected = 0;
		if (number < past && (number < hole || number >= hole_past))
			expected = 1;
		if (page->locked != expected) {
			printf("FAIL: file page %lu mark %u, not %u\n",
			    (unsigned long)number, page->locked, expected);
			CHECK(0);
		}
		marked += page->locked;
		page = vm_object_page_at_or_after(&file_object,
		    (uint64_t)page->offset + 1U);
	}
	CHECK(file_object.locked_pages == marked);
}

/* A shared read-only mapping of the file from its page first. */
static void
map_shared_file(
	struct vmspace *vm,
	unsigned at,
	unsigned pages,
	unsigned first)
{
	struct vm_region *region;
	size_t size;
	int error;

	size = (size_t)pages * PAGE_SIZE;
	error = vmspace_map_file_shared(vm, AT(at), size, HAL_SPACE_READ,
	    &fake_file, (off_t)first * PAGE_SIZE, size, &region);
	CHECK(error == 0);
}

/* A private read-only mapping of the file from its page first. */
static void
map_private_file(
	struct vmspace *vm,
	unsigned at,
	unsigned pages,
	unsigned first)
{
	struct vm_region *region;
	size_t size;
	int error;

	size = (size_t)pages * PAGE_SIZE;
	error = vmspace_map_file(vm, AT(at), size, HAL_SPACE_READ, &fake_file,
	    (off_t)first * PAGE_SIZE, AT(at), size, &region);
	CHECK(error == 0);
	CHECK(region->object == &file_object);
}
