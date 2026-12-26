/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for vmspace_brk() fault waiting and batched unmap in
 * src/kern/vm/vmspace-unmap.c.
 */

#define VMSPACE_TEST_OWN_STUBS
#define PTE_COUNT	4096
#define SWAP_SLOTS	16
#define SPACE_COUNT	64
#include "vmspace-protect-host-test.c"

#include <kern/vm-commit.h>

/* Base address for the test program break and a separate mmap region. */
#define BRK_BASE	((uintptr_t)0x20000000U)
#define OTHER_BASE	((uintptr_t)0x10000000U)

/* Tracking for locks, committed bytes, sleeps, and unmap-before-free checks. */
static int vm_rwlock_depth;
static uint64_t committed_bytes;
static unsigned sleep_calls;
static void (*sleep_hook)(void);
static int check_unmapped_on_free;
static hal_space_t check_unmapped_space;
static uintptr_t check_unmapped_start;
static uintptr_t check_unmapped_end;
static unsigned frees_checked;
static unsigned unmapped_violations;

/* Hook state for concurrent brk modifications during a shrink wait. */
static struct vmspace *hook_vm;
static struct vm_region *hook_region;
static uintptr_t hook_new_brk;

/* Forward declarations. */
static struct vmspace *make_brk_space(void);
static void fault_brk_page(struct vmspace *vm, uintptr_t address);
static void hook_grow_during_wait(void);
static void hook_shrink_below_during_wait(void);
static void hook_shrink_all_during_wait(void);
static void hook_release_hold_only(void);
static void case_batched_unmap_and_order(void);
static void case_holes_empty_and_remainder(void);
static void case_fault_wait_scoping(void);
static void hook_end_fork(void);
static void case_wait_reread_grow(void);
static void case_wait_reread_shrink_below(void);
static void case_wait_reread_shrink_all(void);

int
hal_pmem_alloc(
	size_t size,
	size_t alignment,
	hal_physaddr_t *block)
{
	void *frame;

	CHECK(size == PAGE_SIZE && alignment <= PAGE_SIZE);
	frame = frame_new();
	*block = (hal_physaddr_t)(uintptr_t)frame;
	return HAL_OK;
}

void
mutex_lock(
	struct mutex *lock)
{
	uintptr_t addr;

	(void)lock;

	/*
	 * vm_page_untrack() takes reclaim_lock before releasing a private page's
	 * physical frame; every PTE in [start, end) must already be unmapped.
	 */
	if (check_unmapped_on_free != 0) {
		frees_checked++;
		for (addr = check_unmapped_start;
		     addr < check_unmapped_end;
		     addr += PAGE_SIZE) {
			if (pte_find(check_unmapped_space, addr) != NULL) {
				unmapped_violations++;
				break;
			}
		}
	}
}

void
mutex_unlock(
	struct mutex *lock)
{
	(void)lock;
}

void
rwlock_rlock(
	struct rwlock *lock)
{
	(void)lock;
	vm_rwlock_depth++;
}

void
rwlock_runlock(
	struct rwlock *lock)
{
	(void)lock;
	CHECK(vm_rwlock_depth > 0);
	vm_rwlock_depth--;
}

void
rwlock_wlock(
	struct rwlock *lock)
{
	(void)lock;
	vm_rwlock_depth++;
}

void
rwlock_wunlock(
	struct rwlock *lock)
{
	(void)lock;
	CHECK(vm_rwlock_depth > 0);
	vm_rwlock_depth--;
}

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *interlock,
	uint64_t sequence,
	uint64_t deadline,
	unsigned flags)
{
	(void)queue;
	(void)interlock;
	(void)sequence;
	(void)deadline;
	(void)flags;

	/* Both VM locks must be dropped before sleeping. */
	CHECK(metadata_depth == 0);
	CHECK(vm_rwlock_depth == 0);

	sleep_calls++;
	CHECK(sleep_calls < 64U);

	if (sleep_hook != NULL) {
		void (*fn)(void);

		fn = sleep_hook;
		sleep_hook = NULL;
		fn();
	}

	return 0;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	uintptr_t addr;

	/* Verifies every PTE in the shrinking range is gone before any page is freed. */
	if (check_unmapped_on_free != 0 && pointer != NULL) {
		frees_checked++;
		for (addr = check_unmapped_start;
		     addr < check_unmapped_end;
		     addr += PAGE_SIZE) {
			if (pte_find(check_unmapped_space, addr) != NULL) {
				unmapped_violations++;
				break;
			}
		}
	}

	free(pointer);
}

int
vm_commit_reserve(
	size_t bytes)
{
	committed_bytes += bytes;
	return 0;
}

void
vm_commit_release(
	size_t bytes)
{
	CHECK(committed_bytes >= bytes);
	committed_bytes -= bytes;
}

struct thread *
thread_current(
	void)
{
	return NULL;
}

int
vm_commit_lock(
	uint64_t pages,
	uint64_t anon,
	int exempt)
{
	(void)pages;
	(void)anon;
	(void)exempt;
	return 0;
}

void
vm_commit_unlock(
	uint64_t pages,
	uint64_t anon)
{
	(void)pages;
	(void)anon;
}

enum signal_fatal
signal_fatal_pending(
	const struct thread *thread)
{
	(void)thread;
	return SIGNAL_FATAL_NONE;
}

int
swap_alloc_slot(
	struct swap_backend *backend,
	uint32_t *slot)
{
	(void)backend;
	CHECK(swap_next_slot < SWAP_SLOTS);
	*slot = swap_next_slot;
	swap_next_slot++;
	return 0;
}

void
swap_free_slot(
	struct swap_backend *backend,
	uint32_t slot)
{
	(void)backend;
	(void)slot;
}

int
swap_read_page(
	struct swap_backend *backend,
	uint32_t slot,
	void *buffer)
{
	(void)backend;
	(void)slot;
	(void)buffer;
	return 0;
}

/* Creates a fresh user vmspace with brk initialized at BRK_BASE. */
static struct vmspace *
make_brk_space(
	void)
{
	struct vmspace *vm;

	committed_bytes = 0;
	sleep_calls = 0;
	sleep_hook = NULL;
	check_unmapped_on_free = 0;
	frees_checked = 0;
	unmapped_violations = 0;
	call_count = 0;

	vm = space_new();
	CHECK(vmspace_set_brk_start(vm, BRK_BASE, 0) == 0);
	return vm;
}

/* Demand-faults one anonymous page in the break region. */
static void
fault_brk_page(
	struct vmspace *vm,
	uintptr_t address)
{
	fault(vm, address, HAL_SPACE_WRITE);
	CHECK(pte_find(vm->space, address) != NULL);
}

/* Clears the simulated fault hold while growing brk concurrently. */
static void
hook_grow_during_wait(
	void)
{
	uintptr_t out;

	CHECK(hook_region->hold_count > 0);
	hook_region->hold_count--;
	CHECK(vmspace_brk(hook_vm, hook_new_brk, &out) == 0);
	CHECK(out == hook_new_brk);
}

/* Clears the simulated fault hold while shrinking brk below the waiter's target. */
static void
hook_shrink_below_during_wait(
	void)
{
	uintptr_t out;

	CHECK(hook_region->hold_count > 0);
	hook_region->hold_count--;
	CHECK(vmspace_brk(hook_vm, hook_new_brk, &out) == 0);
	CHECK(out == hook_new_brk);
}

/* Clears the simulated fault hold while shrinking brk all the way to BRK_BASE. */
static void
hook_shrink_all_during_wait(
	void)
{
	uintptr_t out;

	CHECK(hook_region->hold_count > 0);
	hook_region->hold_count--;
	CHECK(vmspace_brk(hook_vm, BRK_BASE, &out) == 0);
	CHECK(out == BRK_BASE);
}

/* Simply clears the simulated fault hold during a shrink wait. */
static void
hook_release_hold_only(
	void)
{
	CHECK(hook_region->hold_count > 0);
	hook_region->hold_count--;
}

/* Verifies >512-page shrink splits into 512-page batches and unmaps before freeing. */
static void
case_batched_unmap_and_order(
	void)
{
	struct vmspace *vm;
	uintptr_t out;
	uintptr_t end;
	uintptr_t target;
	unsigned i;
	unsigned unmap_calls;

	vm = make_brk_space();

	/* Grows brk by 1030 pages and faults sparse pages across all batches. */
	end = BRK_BASE + 1030U * PAGE_SIZE;
	CHECK(vmspace_brk(vm, end, &out) == 0);
	CHECK(out == end);
	CHECK(committed_bytes == 1030U * PAGE_SIZE);

	fault_brk_page(vm, BRK_BASE + 0U * PAGE_SIZE);
	fault_brk_page(vm, BRK_BASE + 1U * PAGE_SIZE);
	fault_brk_page(vm, BRK_BASE + 512U * PAGE_SIZE);
	fault_brk_page(vm, BRK_BASE + 513U * PAGE_SIZE);
	fault_brk_page(vm, BRK_BASE + 1025U * PAGE_SIZE);
	fault_brk_page(vm, BRK_BASE + 1029U * PAGE_SIZE);

	/* Shrinks by 1029 pages (leaving 1 page): must split into 512 + 512 + 5. */
	target = BRK_BASE + 1U * PAGE_SIZE;
	call_count = 0;
	recording = 1;
	check_unmapped_on_free = 1;
	check_unmapped_space = vm->space;
	check_unmapped_start = target;
	check_unmapped_end = end;
	frees_checked = 0;
	unmapped_violations = 0;

	CHECK(vmspace_brk(vm, target, &out) == 0);
	recording = 0;
	check_unmapped_on_free = 0;

	CHECK(out == target);
	CHECK(committed_bytes == 1U * PAGE_SIZE);
	CHECK(frees_checked > 0);
	CHECK(unmapped_violations == 0);

	/* Verifies exact 512 + 512 + 5 batch unmap calls covering [target, end). */
	unmap_calls = 0;
	for (i = 0; i < call_count; i++) {
		if (calls[i].call != CALL_UNMAP)
			continue;
		CHECK(calls[i].size <= 512U * PAGE_SIZE);
		unmap_calls++;
	}
	CHECK(unmap_calls == 3U);
	CHECK(calls[0].call == CALL_UNMAP);
	CHECK(calls[0].address == target);
	CHECK(calls[0].size == 512U * PAGE_SIZE);
	CHECK(calls[1].call == CALL_UNMAP);
	CHECK(calls[1].address == target + 512U * PAGE_SIZE);
	CHECK(calls[1].size == 512U * PAGE_SIZE);
	CHECK(calls[2].call == CALL_UNMAP);
	CHECK(calls[2].address == target + 1024U * PAGE_SIZE);
	CHECK(calls[2].size == 5U * PAGE_SIZE);

	/* Confirms the surviving page at BRK_BASE is still mapped. */
	CHECK(pte_find(vm->space, BRK_BASE) != NULL);

	vmspace_put(vm);
}

/* Verifies empty region skips unmap, holes work, and non-page-aligned shrink works. */
static void
case_holes_empty_and_remainder(
	void)
{
	struct vmspace *vm;
	uintptr_t out;

	vm = make_brk_space();

	/* Grows brk by 10 pages without faulting any page, then shrinks: 0 unmaps. */
	CHECK(vmspace_brk(vm, BRK_BASE + 10U * PAGE_SIZE, &out) == 0);
	call_count = 0;
	recording = 1;
	CHECK(vmspace_brk(vm, BRK_BASE + 2U * PAGE_SIZE, &out) == 0);
	recording = 0;
	CHECK(call_count == 0);
	CHECK(committed_bytes == 2U * PAGE_SIZE);

	/* Grows to 8 pages, faults pages 0, 2, 7 (holes at 1, 3..6), shrinks to unaligned offset. */
	CHECK(vmspace_brk(vm, BRK_BASE + 8U * PAGE_SIZE, &out) == 0);
	fault_brk_page(vm, BRK_BASE + 0U * PAGE_SIZE);
	fault_brk_page(vm, BRK_BASE + 2U * PAGE_SIZE);
	fault_brk_page(vm, BRK_BASE + 7U * PAGE_SIZE);

	/* Shrinking to BRK_BASE + 2*PAGE_SIZE + 123 rounds new_end to 3*PAGE_SIZE. */
	call_count = 0;
	recording = 1;
	check_unmapped_on_free = 1;
	check_unmapped_space = vm->space;
	check_unmapped_start = BRK_BASE + 3U * PAGE_SIZE;
	check_unmapped_end = BRK_BASE + 8U * PAGE_SIZE;
	unmapped_violations = 0;

	CHECK(vmspace_brk(vm, BRK_BASE + 2U * PAGE_SIZE + 123U, &out) == 0);
	recording = 0;
	check_unmapped_on_free = 0;

	CHECK(out == BRK_BASE + 2U * PAGE_SIZE + 123U);
	CHECK(committed_bytes == 3U * PAGE_SIZE);
	CHECK(unmapped_violations == 0);
	CHECK(call_count == 1U);
	CHECK(calls[0].call == CALL_UNMAP);
	CHECK(calls[0].address == BRK_BASE + 3U * PAGE_SIZE);
	CHECK(calls[0].size == 5U * PAGE_SIZE);
	CHECK(pte_find(vm->space, BRK_BASE + 2U * PAGE_SIZE) != NULL);
	CHECK(pte_find(vm->space, BRK_BASE + 7U * PAGE_SIZE) == NULL);

	vmspace_put(vm);
}

/* Verifies non-brk faults never block brk, and brk faults block only shrink. */
static void
case_fault_wait_scoping(
	void)
{
	struct vmspace *vm;
	struct vm_region *other;
	struct vm_region *brk_region;
	uintptr_t out;

	vm = make_brk_space();

	/* Maps an unrelated region and marks a fault in progress on it. */
	other = map_private(vm, OTHER_BASE, 4, HAL_SPACE_READ | HAL_SPACE_WRITE);
	CHECK(other != NULL);
	other->hold_count = 1U;

	/* Query, grow, and shrink must NOT wait for a fault in another region. */
	sleep_calls = 0;
	CHECK(vmspace_brk(vm, 0, &out) == 0);
	CHECK(out == BRK_BASE);
	CHECK(sleep_calls == 0);

	CHECK(vmspace_brk(vm, BRK_BASE + 4U * PAGE_SIZE, &out) == 0);
	CHECK(sleep_calls == 0);

	CHECK(vmspace_brk(vm, BRK_BASE + 2U * PAGE_SIZE, &out) == 0);
	CHECK(sleep_calls == 0);

	other->hold_count = 0U;

	/* Marks a fault in progress on the brk region itself. */
	brk_region = region_of(vm, BRK_BASE);
	CHECK(brk_region != NULL);
	brk_region->hold_count = 1U;

	/* Query and grow must NOT wait even when the brk region has a fault. */
	sleep_calls = 0;
	CHECK(vmspace_brk(vm, 0, &out) == 0);
	CHECK(sleep_calls == 0);

	CHECK(vmspace_brk(vm, BRK_BASE + 6U * PAGE_SIZE, &out) == 0);
	CHECK(sleep_calls == 0);

	/* Shrink MUST wait for the brk region fault to drain. */
	hook_vm = vm;
	hook_region = brk_region;
	sleep_hook = hook_release_hold_only;
	CHECK(vmspace_brk(vm, BRK_BASE + 3U * PAGE_SIZE, &out) == 0);
	CHECK(sleep_calls == 1U);
	CHECK(out == BRK_BASE + 3U * PAGE_SIZE);
	CHECK(committed_bytes == (4U + 3U) * PAGE_SIZE);

	/* A fork copying the space holds growth and shrinking off, and neither a query nor a move within a page. */
	vm->forking = 1;
	sleep_calls = 0;
	CHECK(vmspace_brk(vm, 0, &out) == 0);
	CHECK(vmspace_brk(vm, BRK_BASE + 3U * PAGE_SIZE - 8U, &out) == 0);
	CHECK(sleep_calls == 0);
	sleep_hook = hook_end_fork;
	CHECK(vmspace_brk(vm, BRK_BASE + 5U * PAGE_SIZE, &out) == 0);
	CHECK(sleep_calls == 1U);
	vm->forking = 1;
	sleep_hook = hook_end_fork;
	CHECK(vmspace_brk(vm, BRK_BASE + 3U * PAGE_SIZE, &out) == 0);
	CHECK(sleep_calls == 2U);
	CHECK(committed_bytes == (4U + 3U) * PAGE_SIZE);

	vmspace_put(vm);
}

/* Ends the fork the space is copied by. */
static void
hook_end_fork(
	void)
{
	hook_vm->forking = 0;
}

/* Verifies shrink re-reads state when another thread grows brk during wait. */
static void
case_wait_reread_grow(
	void)
{
	struct vmspace *vm;
	struct vm_region *brk_region;
	uintptr_t out;

	vm = make_brk_space();
	CHECK(vmspace_brk(vm, BRK_BASE + 4U * PAGE_SIZE, &out) == 0);
	fault_brk_page(vm, BRK_BASE + 3U * PAGE_SIZE);

	brk_region = region_of(vm, BRK_BASE);
	CHECK(brk_region != NULL);
	brk_region->hold_count = 1U;

	/* While waiting to shrink to 2 pages, another thread grows brk to 8 pages. */
	hook_vm = vm;
	hook_region = brk_region;
	hook_new_brk = BRK_BASE + 8U * PAGE_SIZE;
	sleep_hook = hook_grow_during_wait;

	CHECK(vmspace_brk(vm, BRK_BASE + 2U * PAGE_SIZE, &out) == 0);
	CHECK(sleep_calls == 1U);
	CHECK(out == BRK_BASE + 2U * PAGE_SIZE);
	CHECK(vm->brk_current == BRK_BASE + 2U * PAGE_SIZE);
	CHECK(committed_bytes == 2U * PAGE_SIZE);
	CHECK(brk_region->size == 2U * PAGE_SIZE);

	vmspace_put(vm);
}

/* Verifies shrink re-reads state when another thread shrinks brk below requested. */
static void
case_wait_reread_shrink_below(
	void)
{
	struct vmspace *vm;
	struct vm_region *brk_region;
	uintptr_t out;

	vm = make_brk_space();
	CHECK(vmspace_brk(vm, BRK_BASE + 8U * PAGE_SIZE, &out) == 0);

	brk_region = region_of(vm, BRK_BASE);
	CHECK(brk_region != NULL);
	brk_region->hold_count = 1U;

	/* While waiting to shrink to 4 pages, another thread shrinks to 1 page. */
	hook_vm = vm;
	hook_region = brk_region;
	hook_new_brk = BRK_BASE + 1U * PAGE_SIZE;
	sleep_hook = hook_shrink_below_during_wait;

	CHECK(vmspace_brk(vm, BRK_BASE + 4U * PAGE_SIZE, &out) == 0);
	CHECK(sleep_calls == 1U);
	CHECK(out == BRK_BASE + 4U * PAGE_SIZE);
	CHECK(vm->brk_current == BRK_BASE + 4U * PAGE_SIZE);
	CHECK(committed_bytes == 4U * PAGE_SIZE);
	CHECK(brk_region->size == 4U * PAGE_SIZE);

	vmspace_put(vm);
}

/* Verifies shrink re-reads state when another thread frees the entire brk region. */
static void
case_wait_reread_shrink_all(
	void)
{
	struct vmspace *vm;
	struct vm_region *brk_region;
	uintptr_t out;

	vm = make_brk_space();
	CHECK(vmspace_brk(vm, BRK_BASE + 6U * PAGE_SIZE, &out) == 0);

	brk_region = region_of(vm, BRK_BASE);
	CHECK(brk_region != NULL);
	brk_region->hold_count = 1U;

	/* While waiting to shrink to 3 pages, another thread shrinks all to BRK_BASE. */
	hook_vm = vm;
	hook_region = brk_region;
	sleep_hook = hook_shrink_all_during_wait;

	CHECK(vmspace_brk(vm, BRK_BASE + 3U * PAGE_SIZE, &out) == 0);
	CHECK(sleep_calls == 1U);
	CHECK(out == BRK_BASE + 3U * PAGE_SIZE);
	CHECK(vm->brk_current == BRK_BASE + 3U * PAGE_SIZE);
	CHECK(committed_bytes == 3U * PAGE_SIZE);
	brk_region = region_of(vm, BRK_BASE);
	CHECK(brk_region != NULL);
	CHECK(brk_region->size == 3U * PAGE_SIZE);

	vmspace_put(vm);
}

/*
 * Dispatches one named test case per process invocation.
 */
int
main(
	int argc,
	char **argv)
{
	const char *name;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <case>\n", argv[0]);
		return 2;
	}

	name = argv[1];
	if (strcmp(name, "batched-unmap-and-order") == 0) {
		case_batched_unmap_and_order();
	} else if (strcmp(name, "holes-empty-and-remainder") == 0) {
		case_holes_empty_and_remainder();
	} else if (strcmp(name, "fault-wait-scoping") == 0) {
		case_fault_wait_scoping();
	} else if (strcmp(name, "wait-reread-grow") == 0) {
		case_wait_reread_grow();
	} else if (strcmp(name, "wait-reread-shrink-below") == 0) {
		case_wait_reread_shrink_below();
	} else if (strcmp(name, "wait-reread-shrink-all") == 0) {
		case_wait_reread_shrink_all();
	} else {
		fprintf(stderr, "unknown case: %s\n", name);
		return 2;
	}

	return 0;
}
