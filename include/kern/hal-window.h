/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The books of the page tables the HAL makes for the kernel's windows
 *
 * The kernel maps device memory, the memory of the firmware's runtime
 * services and uncached views of RAM into windows of its own address space.
 * The HAL makes the page tables of a window when a view first needs them and
 * never gives them back.  A table that is never given back is, from outside
 * the HAL, one key of a set: the level of the table and the part of the
 * window it covers.  The kernel keeps that set for each window as a fixed
 * bitmap, counts its size as pinned memory of the HAL (HALFIX), and claims
 * the physical memory a call may take before it makes the call.
 *
 * The shape of each window below is a copy of how the HAL builds it.  The
 * HAL's window functions say so in their comments; change the two together.
 *   - x86_64: src/hal/x86_64/space.c, device_window_populate() (the device
 *     window: one leaf table for each 2 MiB, and one record of the view that
 *     is returned when the view is removed) and firmware_window_map() (the
 *     window of the firmware's runtime services: one leaf table for each
 *     2 MiB).  There is no uncached window.
 *   - arm64: src/hal/arm64/space.c, hal_space_map_device() (one table of
 *     2 MiB blocks for each 1 GiB of the direct map) and
 *     hal_pmem_map_uncached() (tables at 2 MiB, 1 GiB and 512 GiB of an arena
 *     of 64 GiB).  There is no firmware window.
 *   - riscv64: src/hal/riscv64/space.c, riscv64_space_map_alias() (one table
 *     for each 2 MiB of the alias of RAM).  The other windows take no tables.
 * A call that fails leaves no table behind: the HAL counts the tables a view
 * lacks, takes them all first and links them only when all were taken.
 */

#ifndef KERN_KERN_HAL_WINDOW_H
#define KERN_KERN_HAL_WINDOW_H

#include <stddef.h>
#include <stdint.h>

/* The machines whose windows have a shape; any other machine is built but not guaranteed. */
#define KERN_HAL_WINDOW_ARCH_X86_64	1
#define KERN_HAL_WINDOW_ARCH_ARM64	2
#define KERN_HAL_WINDOW_ARCH_RISCV64	3
#define KERN_HAL_WINDOW_ARCH_OTHER	4

/* The machine of the build; a host test names another one to read its shape. */
#ifndef KERN_HAL_WINDOW_ARCH
#if defined(__x86_64__)
#define KERN_HAL_WINDOW_ARCH	KERN_HAL_WINDOW_ARCH_X86_64
#elif defined(__aarch64__)
#define KERN_HAL_WINDOW_ARCH	KERN_HAL_WINDOW_ARCH_ARM64
#elif defined(__riscv) && defined(__LP64__)
#define KERN_HAL_WINDOW_ARCH	KERN_HAL_WINDOW_ARCH_RISCV64
#else
#define KERN_HAL_WINDOW_ARCH	KERN_HAL_WINDOW_ARCH_OTHER
#endif
#endif

/* The windows whose tables the books follow. */
enum kern_hal_window {
	KERN_HAL_WINDOW_DEVICE,
	KERN_HAL_WINDOW_FIRMWARE,
	KERN_HAL_WINDOW_UNCACHED,
	KERN_HAL_WINDOW_COUNT
};

/* The most levels of tables a window has, and the largest page that a table covers 512 of. */
#define KERN_HAL_WINDOW_LEVELS_MAX	3U

/* The bytes a view's first and last table levels cover: 2 MiB, 1 GiB and 512 GiB. */
#define KERN_HAL_WINDOW_SHIFT_2M	21U
#define KERN_HAL_WINDOW_SHIFT_1G	30U
#define KERN_HAL_WINDOW_SHIFT_512G	39U

#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_X86_64

/* The device window: 2 GiB from its base, a leaf table for each 2 MiB, and one record of the view. */
#define KERN_HAL_WINDOW_DEVICE_BASE		0xfffffffec0000000ULL
#define KERN_HAL_WINDOW_DEVICE_SPAN		0x80000000ULL
#define KERN_HAL_WINDOW_DEVICE_LEVELS		1U
#define KERN_HAL_WINDOW_DEVICE_SHIFT0		KERN_HAL_WINDOW_SHIFT_2M
#define KERN_HAL_WINDOW_DEVICE_KEYS0		1024U
#define KERN_HAL_WINDOW_DEVICE_SHIFT1		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS1		0U
#define KERN_HAL_WINDOW_DEVICE_SHIFT2		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS2		0U
#define KERN_HAL_WINDOW_DEVICE_RECORD_PAGES	1U
#define KERN_HAL_WINDOW_DEVICE_KNOWN		0

/* The window of the firmware's runtime services: 1 GiB from its base, a leaf table for each 2 MiB. */
#define KERN_HAL_WINDOW_FIRMWARE_BASE		0xfffffffe80000000ULL
#define KERN_HAL_WINDOW_FIRMWARE_SPAN		0x40000000ULL
#define KERN_HAL_WINDOW_FIRMWARE_LEVELS		1U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT0		KERN_HAL_WINDOW_SHIFT_2M
#define KERN_HAL_WINDOW_FIRMWARE_KEYS0		512U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT1		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS1		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT2		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS2		0U
#define KERN_HAL_WINDOW_FIRMWARE_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_FIRMWARE_KNOWN		1

/* There is no uncached window. */
#define KERN_HAL_WINDOW_UNCACHED_BASE		0ULL
#define KERN_HAL_WINDOW_UNCACHED_SPAN		0ULL
#define KERN_HAL_WINDOW_UNCACHED_LEVELS		0U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT0		0U
#define KERN_HAL_WINDOW_UNCACHED_KEYS0		0U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT1		0U
#define KERN_HAL_WINDOW_UNCACHED_KEYS1		0U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT2		0U
#define KERN_HAL_WINDOW_UNCACHED_KEYS2		0U
#define KERN_HAL_WINDOW_UNCACHED_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_UNCACHED_KNOWN		0

#elif KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_ARM64

/* The base of the direct map, where a device view is given an address. */
#define KERN_HAL_WINDOW_ARM64_DIRECT_BASE	0xffff000000000000ULL

/* Where the HAL puts a view of device memory at a physical address: the direct map, at a fixed offset. */
#define KERN_HAL_WINDOW_DEVICE_ADDRESS(physical)	(KERN_HAL_WINDOW_ARM64_DIRECT_BASE + (physical))

/* The device window: 512 GiB of the direct map, a table of 2 MiB blocks for each 1 GiB. */
#define KERN_HAL_WINDOW_DEVICE_BASE		KERN_HAL_WINDOW_ARM64_DIRECT_BASE
#define KERN_HAL_WINDOW_DEVICE_SPAN		0x8000000000ULL
#define KERN_HAL_WINDOW_DEVICE_LEVELS		1U
#define KERN_HAL_WINDOW_DEVICE_SHIFT0		KERN_HAL_WINDOW_SHIFT_1G
#define KERN_HAL_WINDOW_DEVICE_KEYS0		512U
#define KERN_HAL_WINDOW_DEVICE_SHIFT1		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS1		0U
#define KERN_HAL_WINDOW_DEVICE_SHIFT2		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS2		0U
#define KERN_HAL_WINDOW_DEVICE_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_DEVICE_KNOWN		1

/* There is no firmware window. */
#define KERN_HAL_WINDOW_FIRMWARE_BASE		0ULL
#define KERN_HAL_WINDOW_FIRMWARE_SPAN		0ULL
#define KERN_HAL_WINDOW_FIRMWARE_LEVELS		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT0		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS0		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT1		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS1		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT2		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS2		0U
#define KERN_HAL_WINDOW_FIRMWARE_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_FIRMWARE_KNOWN		0

/*
 * The uncached window: an arena of 64 GiB at the second entry of the
 * system half, tables at 2 MiB (32768), 1 GiB (64) and 512 GiB (1).  The
 * HAL gives a view the lowest free place of the arena, so the tables are
 * the ones of the most views that were ever mapped at once.
 */
#define KERN_HAL_WINDOW_UNCACHED_BASE		(KERN_HAL_WINDOW_ARM64_DIRECT_BASE + (1ULL << 39))
#define KERN_HAL_WINDOW_UNCACHED_SPAN		0x1000000000ULL
#define KERN_HAL_WINDOW_UNCACHED_LEVELS		3U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT0		KERN_HAL_WINDOW_SHIFT_2M
#define KERN_HAL_WINDOW_UNCACHED_KEYS0		32768U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT1		KERN_HAL_WINDOW_SHIFT_1G
#define KERN_HAL_WINDOW_UNCACHED_KEYS1		64U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT2		KERN_HAL_WINDOW_SHIFT_512G
#define KERN_HAL_WINDOW_UNCACHED_KEYS2		1U
#define KERN_HAL_WINDOW_UNCACHED_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_UNCACHED_KNOWN		0

#elif KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_RISCV64

/* The device window and the firmware window take no tables of their own. */
#define KERN_HAL_WINDOW_DEVICE_BASE		0xffffffe000000000ULL
#define KERN_HAL_WINDOW_DEVICE_SPAN		0x1000000000ULL
#define KERN_HAL_WINDOW_DEVICE_LEVELS		0U
#define KERN_HAL_WINDOW_DEVICE_SHIFT0		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS0		0U
#define KERN_HAL_WINDOW_DEVICE_SHIFT1		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS1		0U
#define KERN_HAL_WINDOW_DEVICE_SHIFT2		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS2		0U
#define KERN_HAL_WINDOW_DEVICE_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_DEVICE_KNOWN		0

#define KERN_HAL_WINDOW_FIRMWARE_BASE		0ULL
#define KERN_HAL_WINDOW_FIRMWARE_SPAN		0ULL
#define KERN_HAL_WINDOW_FIRMWARE_LEVELS		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT0		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS0		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT1		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS1		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT2		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS2		0U
#define KERN_HAL_WINDOW_FIRMWARE_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_FIRMWARE_KNOWN		0

/*
 * The uncached window: the alias of RAM in the device window, 64 GiB from
 * its base, a table of page leaves for each 2 MiB.  Only the alias of RAM
 * the HAL manages is ever touched, so the tables are bounded by that RAM.
 */
#define KERN_HAL_WINDOW_UNCACHED_BASE		0xffffffe000000000ULL
#define KERN_HAL_WINDOW_UNCACHED_SPAN		0x1000000000ULL
#define KERN_HAL_WINDOW_UNCACHED_LEVELS		1U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT0		KERN_HAL_WINDOW_SHIFT_2M
#define KERN_HAL_WINDOW_UNCACHED_KEYS0		32768U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT1		0U
#define KERN_HAL_WINDOW_UNCACHED_KEYS1		0U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT2		0U
#define KERN_HAL_WINDOW_UNCACHED_KEYS2		0U
#define KERN_HAL_WINDOW_UNCACHED_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_UNCACHED_KNOWN		0

#else

/* Another machine keeps no books: a call claims what it may take and gives all of it back at its end. */
#define KERN_HAL_WINDOW_UNTRACKED		1

#define KERN_HAL_WINDOW_DEVICE_BASE		0ULL
#define KERN_HAL_WINDOW_DEVICE_SPAN		0ULL
#define KERN_HAL_WINDOW_DEVICE_LEVELS		0U
#define KERN_HAL_WINDOW_DEVICE_SHIFT0		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS0		0U
#define KERN_HAL_WINDOW_DEVICE_SHIFT1		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS1		0U
#define KERN_HAL_WINDOW_DEVICE_SHIFT2		0U
#define KERN_HAL_WINDOW_DEVICE_KEYS2		0U
#define KERN_HAL_WINDOW_DEVICE_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_DEVICE_KNOWN		0

#define KERN_HAL_WINDOW_FIRMWARE_BASE		0ULL
#define KERN_HAL_WINDOW_FIRMWARE_SPAN		0ULL
#define KERN_HAL_WINDOW_FIRMWARE_LEVELS		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT0		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS0		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT1		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS1		0U
#define KERN_HAL_WINDOW_FIRMWARE_SHIFT2		0U
#define KERN_HAL_WINDOW_FIRMWARE_KEYS2		0U
#define KERN_HAL_WINDOW_FIRMWARE_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_FIRMWARE_KNOWN		0

#define KERN_HAL_WINDOW_UNCACHED_BASE		0ULL
#define KERN_HAL_WINDOW_UNCACHED_SPAN		0ULL
#define KERN_HAL_WINDOW_UNCACHED_LEVELS		0U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT0		0U
#define KERN_HAL_WINDOW_UNCACHED_KEYS0		0U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT1		0U
#define KERN_HAL_WINDOW_UNCACHED_KEYS1		0U
#define KERN_HAL_WINDOW_UNCACHED_SHIFT2		0U
#define KERN_HAL_WINDOW_UNCACHED_KEYS2		0U
#define KERN_HAL_WINDOW_UNCACHED_RECORD_PAGES	0U
#define KERN_HAL_WINDOW_UNCACHED_KNOWN		0

#endif

/* Where the HAL puts a view of device memory when the caller cannot tell before the call: nowhere known. */
#ifndef KERN_HAL_WINDOW_DEVICE_ADDRESS
#define KERN_HAL_WINDOW_DEVICE_ADDRESS(physical)	0ULL
#endif

/*
 * The length of a view of the device window that the HAL's failure test
 * (a build with the commit checks) makes fail on every third table it takes,
 * and the length the window test of the kernel maps in its failure phase.
 * The HAL keeps the same value in its own header (HAL_WINDOW_FAULT_SIZE of
 * src/hal/window-fault.h), and the window test of the kernel keeps it too
 * (src/drivers/pci/pci-vm-window-test.c); change the three together.
 */
#define KERN_HAL_WINDOW_FAULT_SIZE	(0x200000ULL + 0x2000ULL)

/*
 * What a call of a window function keeps from its beginning to its end.
 *
 * The caller makes one on its own stack, passes it to
 * kern_hal_window_begin(), calls the HAL and ends with
 * kern_hal_window_end().
 */
struct kern_hal_window_ticket {
	/* The window the call goes through, and the length of the view the books are told. */
	int window;
	uint64_t length;

	/* The address the call asks for (0 when the HAL chooses) and the tables and records it claimed. */
	uint64_t address;
	uint64_t tables;
	uint64_t records;

	/* What the call counted as pinned memory of the HAL, and whether the count went over the limit. */
	uint64_t pinned;
	int over;

	/* Whether the call began before the commit books started, and the generation of their start it saw. */
	int before_start;
	uint64_t generation_begin;

	/* Whether the caller holds an I/O token, which takes memory down to nothing. */
	int io;

	/* The reading the commit checks of a debug build take before the HAL call. */
	uint64_t verify_word;
	uint64_t verify_tables;
	uint64_t verify_free;
	int verify_active;
};

/*
 * Counts the tables a call of a window function may make and claims the
 * memory for them.  Returns 0, or ENOMEM with nothing held and the HAL not to
 * be called.  address is where the HAL will put the view when the caller
 * knows it before the call (0 when it does not), and length is the length of
 * the view in bytes.
 */
int
kern_hal_window_begin(
	int window,
	uint64_t address,
	uint64_t length,
	struct kern_hal_window_ticket *ticket);

/*
 * Ends a call: settles the claim, marks the tables the HAL made, and keeps
 * as pinned memory what stays and gives back the rest.  hal_status is what
 * the HAL returned and address where it put the view.
 */
void
kern_hal_window_end(
	struct kern_hal_window_ticket *ticket,
	int hal_status,
	uint64_t address);

/*
 * Ends the use of a view, which gives back the record of the view where the
 * window has one.  Tables stay.
 */
void
kern_hal_window_unmapped(
	int window,
	uint64_t address,
	int hal_status);

/*
 * Reads how many tables the books of all windows count (total) and how many
 * of the tables that calls in progress may be making (inflight).  Each
 * window is read under its own lock; two are never held together.
 */
void
kern_hal_window_tables(
	uint64_t *total,
	uint64_t *inflight);

#endif
