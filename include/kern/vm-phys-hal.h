/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of the HAL that take physical memory (kernel's own header)
 *
 * The HAL takes memory for tables, records and stacks inside some of its
 * calls.  The kernel claims the most such a call may take before it makes
 * the call, so that the floors of vm-phys.h hold for the HAL's memory too.
 */

#ifndef KERN_KERN_VM_PHYS_HAL_H
#define KERN_KERN_VM_PHYS_HAL_H

#include <kern/page.h>
#include <kern/vm-phys.h>
#include <hal/hal.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The most pages the HAL may take from the allocator for one call, by kind
 * of call, for the machine this is built for.  Each is what the caller takes
 * from the books of the floor before it makes the call.
 *
 * A map of one page needs a table and a record for each level of the space
 * (three levels on x86_64 and arm64, two on riscv64).  A space needs its
 * root and a record.  A task needs its kernel stack, its records and, on
 * x86_64, the areas of the floating-point state; the leaf table of the
 * stack window and the stack sink of the first stack are a few more.
 */
#if defined(__riscv)
#define VM_PHYS_PT_LEVELS	2U
#else
#define VM_PHYS_PT_LEVELS	3U
#endif
#define VM_PHYS_MAP_PAGES	(2U * VM_PHYS_PT_LEVELS)
#define VM_SPACE_HAL_PAGES	2U

/*
 * What a run of maps (vm_space_map_run_page() below) may span, and the HALs
 * a run cannot share one claim on.
 *
 * A HAL that hangs its maps from tables takes nothing for a page beyond the
 * tables and records on its way down, and the pages of one leaf table share
 * them, so one claim of a map covers a run inside one leaf table.
 * VM_SPACE_MAP_RUN_SPAN is the smallest reach of a leaf table of any such
 * HAL (the 68040's table of 64 pages, 256 KiB); a run stays inside one
 * aligned block of it.  sparcv9 keeps no tables but a record for each page
 * it maps, so a run there claims for each page (VM_SPACE_MAP_RUN_PER_PAGE).
 */
#define VM_SPACE_MAP_RUN_SPAN	(256U * 1024U)
#if defined(__sparc__) && !defined(VM_SPACE_MAP_RUN_PER_PAGE)
#define VM_SPACE_MAP_RUN_PER_PAGE	1
#endif

/*
 * The pages of a task by machine: what the HAL takes for the record, the
 * kernel stack and the state of the processor (KERN_THREAD_HAL_PAGES), and
 * what the tables of the stack window and the sink of the first stack may
 * add (KERN_THREAD_HAL_WINDOW_PAGES).  x86_64 takes the areas of the
 * floating-point state and the signal frames too, a table of the window and
 * no sink.  arm64 may take three tables of the window and a sink of four
 * pages; riscv64 one table and a sink of four.  Any other machine is built
 * but not guaranteed, and takes a default of 23 and the largest window claim
 * of any machine (7).
 */
#if defined(__x86_64__)
#define KERN_THREAD_HAL_PAGES		23U
#define KERN_THREAD_HAL_WINDOW_PAGES	1U
#elif defined(__aarch64__)
#define KERN_THREAD_HAL_PAGES		12U
#define KERN_THREAD_HAL_WINDOW_PAGES	7U
#elif defined(__riscv) && defined(__LP64__)
#define KERN_THREAD_HAL_PAGES		12U
#define KERN_THREAD_HAL_WINDOW_PAGES	5U
#else
#define KERN_THREAD_HAL_PAGES		23U
#define KERN_THREAD_HAL_WINDOW_PAGES	7U
#endif

/*
 * The calls of the HAL that may take physical memory for tables and records,
 * each preceded by a claim of what the call may take at most and followed by
 * the end of the claim.  A claim the floor refuses is a failure of the same
 * kind as the HAL's own (no memory) and the HAL is not called.
 */
static inline int
vm_space_map(
	hal_space_t space,
	void *address,
	hal_physaddr_t paddr,
	size_t size,
	uint32_t attributes,
	size_t table_pages)
{
	int status;

	/* Claims what the tables of the map may take. */
	if (vm_phys_take(table_pages, VM_PHYS_FLOOR_KERNEL) != 0)
		return HAL_ERR_NOMEM;

	/* Maps, and ends the claim whether or not the HAL took the pages. */
	status = hal_space_map(space, address, paddr, size, attributes);
	vm_phys_settle(table_pages);

	/* Reports the HAL's answer. */
	return status;
}

/*
 * One claim for a run of maps of single pages inside one aligned block of
 * VM_SPACE_MAP_RUN_SPAN, such as the window of fault-around.
 *
 * On a HAL with leaf tables the tables and records on the way down to the
 * leaf table are the same for every page of the run, and a leaf entry takes
 * nothing more, so what one map of a page may take covers the whole run.
 * The run claims at its first map, so a run that maps nothing claims
 * nothing, and holds the claim until vm_space_map_run_end(); the global book
 * of the floor is then entered twice for the run rather than twice for each
 * page.  On a HAL that takes a record for each page
 * (VM_SPACE_MAP_RUN_PER_PAGE) each map claims and ends its own claim, as
 * vm_space_map() does, and the end of the run has nothing to end.  A debug
 * build stops a map of more than a page and one outside the block of the
 * run's first map.
 */
struct vm_space_map_run {
	size_t table_pages;	/* what one map may take; the claim of the run */
	int claimed;		/* the claim is held */
	size_t pages;		/* maps asked for so far */
	uintptr_t block;	/* the aligned block of the first map */
};

static inline void
vm_space_map_run_begin(
	struct vm_space_map_run *run,
	size_t table_pages)
{
	/* Starts with nothing claimed or mapped until the first map. */
	run->table_pages = table_pages;
	run->claimed = 0;
	run->pages = 0;
	run->block = 0;
}

static inline int
vm_space_map_run_page(
	struct vm_space_map_run *run,
	hal_space_t space,
	void *address,
	hal_physaddr_t paddr,
	size_t size,
	uint32_t attributes)
{
	uintptr_t block;
	int status;

	/* Names the aligned block of the map and counts it in the run. */
	block = (uintptr_t)address & ~(uintptr_t)(VM_SPACE_MAP_RUN_SPAN - 1U);
	if (run->pages == 0)
		run->block = block;
	run->pages++;

#ifdef CONFIG_VM_COMMIT_VERIFY
	/* A map the claim of the run does not cover is a mistake in the caller. */
	if (size != KERN_PAGE_SIZE)
		HAL_FATAL("run of maps given more than one page");
	if (block != run->block)
		HAL_FATAL("run of maps leaves the block of its first map");
#endif

#ifdef VM_SPACE_MAP_RUN_PER_PAGE
	/* A HAL that takes a record for each page is claimed for each map. */
	status = vm_space_map(space, address, paddr, size, attributes,
	    run->table_pages);

	/* Reports the HAL's answer. */
	return status;
#else
	/* Claims what the tables of the run may take, at its first map. */
	if (!run->claimed) {
		status = vm_phys_take(run->table_pages, VM_PHYS_FLOOR_KERNEL);
		if (status != 0)
			return HAL_ERR_NOMEM;
		run->claimed = 1;
	}

	/* Maps under the claim of the run. */
	status = hal_space_map(space, address, paddr, size, attributes);

	/* Reports the HAL's answer. */
	return status;
#endif
}

static inline void
vm_space_map_run_end(
	struct vm_space_map_run *run)
{
	/* A run that mapped nothing, or claimed for each map, has none to end. */
	if (!run->claimed)
		return;

	/* Ends the claim whether or not the HAL took the pages. */
	vm_phys_settle(run->table_pages);
	run->claimed = 0;
}

static inline hal_space_t
vm_space_create(void)
{
	hal_space_t space;

	/* Claims the root of the space and its record. */
	if (vm_phys_take(VM_SPACE_HAL_PAGES, VM_PHYS_FLOOR_KERNEL) != 0)
		return NULL;

	/* Creates the space, and ends the claim. */
	space = hal_space_create();
	vm_phys_settle(VM_SPACE_HAL_PAGES);

	/* Reports the space, or none. */
	return space;
}

static inline hal_task_t
vm_task_create(
	hal_space_t space,
	void (*start)(void *p),
	void *argument,
	void *user_stack_pointer)
{
	hal_task_t task;

	/* Claims what a task may take. */
	if (vm_phys_take(KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES,
	    VM_PHYS_FLOOR_KERNEL) != 0)
		return NULL;

	/* Creates the task, and ends the claim. */
	task = hal_task_create(space, start, argument, user_stack_pointer);
	vm_phys_settle(KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES);

	/* Reports the task, or none. */
	return task;
}

static inline hal_task_t
vm_task_fork_current(
	hal_space_t child_space,
	intptr_t child_syscall_result)
{
	hal_task_t task;

	/* Claims what a task may take. */
	if (vm_phys_take(KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES,
	    VM_PHYS_FLOOR_KERNEL) != 0)
		return NULL;

	/* Forks the task, and ends the claim. */
	task = hal_task_fork_current(child_space, child_syscall_result);
	vm_phys_settle(KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES);

	/* Reports the task, or none. */
	return task;
}

#endif
