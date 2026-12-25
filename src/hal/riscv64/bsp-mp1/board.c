/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Moonphaser SoC v1 board (mp1).
 *
 * The addresses and interrupts of the machine all come from the device
 * tree, and the board has no screen of its own.  What the tree cannot say
 * is how the harts' caches and the devices see memory: the second-level
 * cache is write-back, and the devices that read and write memory
 * themselves do not go through it.  The harts have cache-block operations
 * (cbo.clean, cbo.flush and cbo.inval) that write back and discard lines,
 * which supervisor mode may use only when the firmware allows them in
 * menvcfg; this code does not use them yet.  Memory is therefore not
 * shared with such a device: the allocation of memory shared with one is
 * refused, and the drivers that need it do not start.
 */

#include <hal/hal.h>
#include "../bsp.h"
#include "../defs.h"

static void fence_all(void);

/*
 * Sets up the board: nothing, as the console's UART and the interrupt
 * controller that the device tree names are set up by the common code.
 */
void
riscv64_board_init(
	const struct riscv64_fdt_info *info)
{
	UNUSED_PARAMETER(info);
}

/*
 * Answers a handoff name the common names do not cover; the board has
 * none of its own.
 */
void *
riscv64_board_handoff(
	const char *name)
{
	UNUSED_PARAMETER(name);

	/* An unknown handoff. */
	return NULL;
}

/*
 * Reports no screen the kernel can take over: the board has none.
 */
int
riscv64_board_screen(
	uint64_t *physical,
	uint64_t *size)
{
	UNUSED_PARAMETER(physical);
	UNUSED_PARAMETER(size);

	/* No screen is named to the kernel. */
	return 0;
}

/*
 * Ignores the early console's window of a screen: the board has none.
 */
void
riscv64_board_screen_window(
	uintptr_t address)
{
	UNUSED_PARAMETER(address);
}

/*
 * Writes to the boot log what the board cannot do with its devices.
 */
void
riscv64_board_describe(
	void)
{
	/* Says why no memory can be shared with a device. */
	hal_printf("hal: mp1: devices do not see the L2 cache, whose lines are not written back yet; memory shared with a device is not available\n");
}

/*
 * Reports that the board has no uncached alias of RAM.
 */
uint64_t
riscv64_board_uncached_offset(
	void)
{
	/* No alias exists. */
	return 0;
}

/*
 * Orders the accesses to a physical range; its cache lines are not written
 * back, as the cache-block operations are not used yet.
 */
void
riscv64_board_flush_physical(
	uint64_t physical,
	uint64_t size)
{
	UNUSED_PARAMETER(physical);
	UNUSED_PARAMETER(size);

	/*
	 * A fence orders the accesses but writes nothing back.  Callers that
	 * would share memory with a device do not reach this point, because
	 * the allocation of such memory is refused.
	 */
	fence_all();
}

/*
 * Orders the accesses to a range that is to be cleaned; its lines are not
 * written back, as cbo.clean is not used yet.
 */
void
hal_dcache_clean_range(
	uintptr_t address,
	size_t size)
{
	UNUSED_PARAMETER(address);
	UNUSED_PARAMETER(size);

	/* The same fence as for a physical range. */
	fence_all();
}

/*
 * Orders the accesses to a range that is to be invalidated; its lines are
 * not discarded, as cbo.inval is not used yet.
 */
void
hal_dcache_invalidate_range(
	uintptr_t address,
	size_t size)
{
	UNUSED_PARAMETER(address);
	UNUSED_PARAMETER(size);

	/* The same fence as for a physical range. */
	fence_all();
}

/*
 * Orders the accesses to a range that is to be cleaned and invalidated;
 * its lines are neither written back nor discarded, as cbo.flush is not
 * used yet.
 */
void
hal_dcache_clean_invalidate_range(
	uintptr_t address,
	size_t size)
{
	UNUSED_PARAMETER(address);
	UNUSED_PARAMETER(size);

	/* The same fence as for a physical range. */
	fence_all();
}

/* Orders every earlier memory and device access before every later one. */
static void
fence_all(
	void)
{
	/* A fence over device input and output and memory reads and writes. */
	__asm__ volatile("fence iorw, iorw" : : : "memory");
}
