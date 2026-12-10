/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 address spaces and the kernel's tables.
 */

#ifndef KERN_HAL_RISCV64_SPACE_H
#define KERN_HAL_RISCV64_SPACE_H

#include <hal/hal.h>

/* The tag a live user space carries, so that a stale handle is caught. */
#define RISCV64_SPACE_MAGIC	0x52563634U

/*
 * The geometry of a kernel stack in the kernel stack window.  Every stack
 * has a slot of its own.  From the bottom: the sink, a few pages mapped in
 * every slot to the same shared pages; the guard, never mapped; and the
 * stack, whose pages are allocated one at a time, so that a new task never
 * needs a run of free physical pages.  A stack that grows past its bottom
 * faults on the guard.  The trap entry saves its frame below the stack
 * pointer, so it faults again and again, each time lower, until the frame
 * lands in the sink, where the handler runs and stops the kernel.
 */
#define RISCV64_STACK_SLOT_SIZE		0x10000U
#define RISCV64_STACK_SINK_SIZE		0x4000U
#define RISCV64_STACK_GUARD_SIZE	0x4000U
#define RISCV64_STACK_SIZE		(RISCV64_STACK_SLOT_SIZE - RISCV64_STACK_SINK_SIZE - RISCV64_STACK_GUARD_SIZE)

/*
 * One page-table page of a user space below its root.
 *
 * The record remembers the entry that points at the page, so that an empty
 * page can be unlinked, and the user addresses it translates, so that an
 * unmapping looks only at the pages of the range it cleared.  It lives from
 * the mapping that needed the page to the unmapping that emptied it, or to
 * the space's destruction.
 */
struct riscv64_table_page {
	hal_physaddr_t memory;
	uint64_t *parent;
	unsigned parent_index;
	uintptr_t base;
	uintptr_t span;
	struct riscv64_table_page *next;
};

/*
 * One user address space: its root table and the pages below it.
 *
 * The root's upper half is a copy of the kernel's, made when the space is
 * created; the kernel never changes its half after boot, so the copy stays
 * right.  A space lives from hal_space_create() to hal_space_destroy(); it
 * is found through the registry before its own lock is taken.
 */
struct riscv64_space {
	uint32_t magic;
	int space_id;

	/* Held while an operation changes or installs the space; zero when free. */
	volatile unsigned lock;

	/* The holding hart's number plus one, or zero; catches a nested operation. */
	unsigned lock_owner;

	/* Nonzero once destruction began, so no new operation can lock it. */
	unsigned destroying;

	struct riscv64_space *registry_next;
	hal_physaddr_t root_memory;
	uint64_t *root;
	struct riscv64_table_page *tables;
};

void
riscv64_kernel_image_init(
	uint64_t kernel_phys_start);

uint64_t
riscv64_kernel_phys_start(
	void);

uint64_t
riscv64_virt_to_phys(
	const void *address);

void *
riscv64_phys_to_direct(
	uint64_t physical);

uint64_t
riscv64_boot_satp(
	void);

void
riscv64_space_init(
	void);

bool
riscv64_space_checked(
	void);

bool
riscv64_space_in_direct_map(
	uint64_t physical,
	uint64_t size);

void
riscv64_space_select_system(
	void);

void
riscv64_space_memory_stats(
	uint32_t *spaces,
	uint32_t *tables);

void
riscv64_tlb_flush_everywhere(
	void);

int
riscv64_space_map_alias(
	uint64_t physical,
	uint64_t size);

int
riscv64_stack_map(
	void **bottom);

void
riscv64_stack_unmap(
	void *bottom);

int
riscv64_stack_guard_contains(
	uintptr_t address);

#endif
