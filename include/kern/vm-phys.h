/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The floors of physical memory (kernel's own header)
 *
 * Whoever takes physical memory first asks how much stays free afterwards.
 * A user frame leaves the frame floor, so that the page tables and records
 * the same fault needs next can still be allocated; the kernel's own
 * allocations leave the kernel floor, which is lower, so that the kernel can
 * go on when frames can no longer be had.
 */

#ifndef KERN_KERN_VM_PHYS_H
#define KERN_KERN_VM_PHYS_H

#include <stddef.h>
#include <stdint.h>

/* The floors a taker of physical memory may ask for. */
enum vm_phys_floor {
	VM_PHYS_FLOOR_FRAME,
	VM_PHYS_FLOOR_KERNEL,
	VM_PHYS_FLOOR_TOKEN
};

/*
 * What the last refusal of vm_phys_take() of a thread was: the floor, the
 * pages asked and the count of pages freed at that moment.  The thread's own
 * record, written by the thread that was refused.
 */
struct vm_phys_shortage {
	enum vm_phys_floor floor;
	size_t pages;
	uint64_t freed_mark;
};

/*
 * Reports the free pages a user frame may not take.
 *
 * It is the larger of the reserve the kernel has always kept (a share of
 * the physical memory, at least 1 MiB) and the frame floor the commit
 * books publish when they start.  Until they do, it is the first alone.
 */
size_t
vm_free_min_pages(void);

/*
 * Publishes the frame floor, in pages.  Only the commit books call it, once
 * when they start; 0 withdraws it.
 */
void
vm_phys_floor_frame_set(
	size_t pages);

/*
 * Publishes the kernel floor, in pages (0 until the commit books start).
 */
void
vm_phys_floor_kernel_set(
	size_t pages);

/*
 * Claims pages of physical memory for an allocation that is about to run.
 *
 * It asks whether the free memory, counting the claims of the allocations
 * running at the same time, stays at or above the floor after these pages.
 * Returns 0 with the pages claimed, or ENOMEM with nothing claimed and the
 * refusal noted in the calling thread.  The caller allocates and then calls
 * vm_phys_settle(), or vm_phys_cancel() when it did not allocate.
 */
int
vm_phys_take(
	size_t pages,
	enum vm_phys_floor floor);

/*
 * Ends a claim whose allocation ran (it succeeded or the HAL took some of
 * the pages and then failed).
 */
void
vm_phys_settle(
	size_t pages);

/* Ends a claim whose allocation did not run. */
void
vm_phys_cancel(
	size_t pages);

/*
 * Notes that pages went back to the allocator.  Whoever gives physical
 * memory back to the HAL calls it, so that a thread that waits for memory
 * can see that the pages freed have moved.
 */
void
vm_phys_freed(
	size_t pages);

/* Gives the count of pages freed so far. */
uint64_t
vm_phys_freed_mark(void);

/*
 * The books of memory the kernel allocates for itself: pages are counted as
 * pinned kernel memory and claimed from the kernel floor.
 *
 * vm_phys_kernel_take() counts and claims, and returns 0 or ENOMEM with
 * nothing counted.  After the allocation the caller calls
 * vm_phys_kernel_settle(), or vm_phys_kernel_cancel() when the allocation
 * failed.  When the memory goes back to the HAL the caller calls
 * vm_phys_kernel_freed().
 */
int
vm_phys_kernel_take(
	size_t pages);

void
vm_phys_kernel_settle(
	size_t pages);

void
vm_phys_kernel_cancel(
	size_t pages);

void
vm_phys_kernel_freed(
	size_t pages);

/*
 * Gives the pages the HAL may take for the tables of mapping a range of the
 * address space that is [start, end), and the pages a fork must have taken
 * before it maps a run of its parent's pages.
 */
size_t
vm_phys_map_pages_for_range(
	uint64_t start,
	uint64_t end);

size_t
vm_phys_fork_run_pages(
	uint64_t run_start,
	uint64_t run_end);

#endif
