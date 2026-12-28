/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Moonphaser SoC v1 board (mp1).
 *
 * The addresses and interrupts of the machine come from the device tree,
 * and the board has no screen of its own.  What the tree cannot say is how
 * the harts' caches and the devices see memory: the second-level cache is
 * write-back, and the devices that read and write memory themselves do not
 * go through it.
 *
 * The harts have cache-block operations (cbo.clean, cbo.flush and
 * cbo.inval) that write back and discard lines, which supervisor mode may
 * use only when the firmware allows them in menvcfg.  The code uses them
 * only when every hart the kernel runs on names Zicbom in the tree; a tree
 * that does not is taken to mean that they must not be executed.
 *
 * A SoC whose system controller says so also has an uncached alias of its
 * DDR: a window in which the harts read and write memory without caching,
 * so what a device sees and what a hart sees there are the same.  Without
 * the alias, or without the cache-block operations that keep it coherent,
 * memory is not shared with such a device: the allocation of memory shared
 * with one is refused, and the drivers that need it do not start.
 */

#include <hal/hal.h>
#include "../bsp.h"
#include "../defs.h"

/*
 * The size in bytes of the line the cache-block operations work on.
 *
 * Values referenced: moonphaser-soc fw/mp1-bootloader/dts/mp1.dts (each cpu
 * node: riscv,cbom-block-size 64).
 */
#define MP1_CACHE_LINE_SIZE		64U

/*
 * The physical address of the system controller's capability register, and
 * the bit of it that says the SoC has the uncached alias of its DDR.
 *
 * Values referenced: moonphaser-soc fw/mp1-bootloader/dts/mp1.dts (the
 * system-controller@10010000 node) and rtl/mp1/sysregs/mp_sysregs.v
 * (CAPS at offset 0x40).
 */
#define MP1_SYSREGS_CAPS		0x10010040U
#define MP1_SYSREGS_CAPS_UNCACHED_ALIAS	0x10U

/*
 * The DDR, and the window the harts see the same DDR through without
 * caching: one gigabyte each, byte for byte.
 *
 * Values referenced: moonphaser-soc fw/mp1-bootloader/dts/mp1.dts (the memory
 * node) and rtl/mp1/axi/mp_soc_xbar.v (the DDR alias window).
 */
#define MP1_DDR_BASE			0x80000000ULL
#define MP1_UNCACHED_WINDOW_BASE	0x840000000ULL

/* The distance from a byte of DDR to the same byte in the window. */
#define MP1_UNCACHED_ALIAS_OFFSET	(MP1_UNCACHED_WINDOW_BASE - MP1_DDR_BASE)

/* The three cache-block operations of Zicbom. */
enum board_cache_operation {
	BOARD_CACHE_CLEAN,
	BOARD_CACHE_INVALIDATE,
	BOARD_CACHE_FLUSH
};

/*
 * Whether the cache-block operations may be executed: true when every hart
 * the kernel runs on has Zicbom, false until riscv64_board_init() finds so.
 * Set once on the boot hart before any other hart runs, and read only
 * afterwards.
 */
static bool board_cache_blocks;

/*
 * The distance from DDR to its uncached alias, or zero when the board has
 * none it can use.  It is nonzero only when board_cache_blocks is true,
 * since the alias is kept coherent by those operations.  Set once with
 * board_cache_blocks, and read only afterwards.
 */
static uint64_t board_uncached_offset;

static bool harts_have_cache_blocks(const struct riscv64_fdt_info *info);
static void cache_range(uintptr_t address, size_t size, enum board_cache_operation operation);
static void cache_block(uintptr_t line, enum board_cache_operation operation);
static void fence_all(void);

/*
 * Sets up the board: finds whether the cache-block operations may be used
 * and whether the SoC has the uncached alias of its DDR.
 *
 * The console's UART and the interrupt controller that the device tree
 * names are set up by the common code.
 */
void
riscv64_board_init(
	const struct riscv64_fdt_info *info)
{
	const volatile void *capabilities_register;
	uint32_t capabilities;

	/* A tree without Zicbom leaves the cache alone, and no alias is used. */
	board_cache_blocks = harts_have_cache_blocks(info);
	if (!board_cache_blocks)
		return;

	/* Reads what the system controller says the SoC has. */
	capabilities_register = (const volatile void *)(uintptr_t)(RISCV64_DEVICE_BASE + MP1_SYSREGS_CAPS);
	capabilities = hal_mmio_read32(capabilities_register);

	/* A SoC without the alias has nothing to offer for shared memory. */
	if ((capabilities & MP1_SYSREGS_CAPS_UNCACHED_ALIAS) == 0)
		return;

	/* Offers the alias from now on. */
	board_uncached_offset = MP1_UNCACHED_ALIAS_OFFSET;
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
 * Writes to the boot log whether memory can be shared with a device.
 */
void
riscv64_board_describe(
	void)
{
	/* Names the alias's window, or says why no memory can be shared. */
	if (!board_cache_blocks) {
		hal_printf("hal: mp1: devices do not see the L2 cache, whose lines are not written back yet; memory shared with a device is not available\n");
	} else if (board_uncached_offset == 0) {
		hal_printf("hal: mp1: cache lines can be written back, but the SoC has no uncached alias of memory; memory shared with a device is not available\n");
	} else {
		hal_printf("hal: mp1: uncached alias of memory at %lx\n", (uint64_t)MP1_UNCACHED_WINDOW_BASE);
	}
}

/*
 * Reports the distance from RAM to its uncached alias.
 *
 * It is zero on a SoC without the alias, or with a tree that does not name
 * the cache-block operations.
 */
uint64_t
riscv64_board_uncached_offset(
	void)
{
	/* Succeeded: what riscv64_board_init() found. */
	return board_uncached_offset;
}

/*
 * Writes back and discards every cached line of a physical range.
 *
 * The lines are reached through the direct map; a range outside its reach
 * has no address to work on, so its accesses are only ordered.
 */
void
riscv64_board_flush_physical(
	uint64_t physical,
	uint64_t size)
{
	uintptr_t address;

	/* Orders the accesses to a range the direct map cannot name. */
	if (physical >= RISCV64_DIRECT_LIMIT || size > RISCV64_DIRECT_LIMIT - physical) {
		fence_all();
		return;
	}

	/* Flushes the range's lines through their direct-map addresses. */
	address = (uintptr_t)(RISCV64_DIRECT_BASE + physical);
	cache_range(address, (size_t)size, BOARD_CACHE_FLUSH);
}

/*
 * Writes the cached lines of a range back to memory.
 */
void
hal_dcache_clean_range(
	uintptr_t address,
	size_t size)
{
	/* Cleans every line of the range. */
	cache_range(address, size, BOARD_CACHE_CLEAN);
}

/*
 * Discards the cached lines of a range.
 *
 * The firmware has cbo.inval write a dirty line back before discarding it,
 * so bytes sharing an edge line with the range are kept.
 */
void
hal_dcache_invalidate_range(
	uintptr_t address,
	size_t size)
{
	/* Invalidates every line of the range. */
	cache_range(address, size, BOARD_CACHE_INVALIDATE);
}

/*
 * Writes back and discards the cached lines of a range.
 */
void
hal_dcache_clean_invalidate_range(
	uintptr_t address,
	size_t size)
{
	/* Flushes every line of the range. */
	cache_range(address, size, BOARD_CACHE_FLUSH);
}

/* Reports whether every hart the kernel runs on has the cache-block operations. */
static bool
harts_have_cache_blocks(
	const struct riscv64_fdt_info *info)
{
	unsigned index;
	unsigned usable_count;

	/* Looks at each hart the tree lists that the kernel may run on. */
	usable_count = 0;
	for (index = 0; index < info->cpu_count; index++) {
		/* A hart the kernel never runs on executes no operation. */
		if (!info->cpus[index].usable)
			continue;

		/* One hart without Zicbom would trap on the first operation. */
		if ((info->cpus[index].extensions & RISCV64_FDT_EXT_ZICBOM) == 0)
			return false;

		/* Counts the hart, which has them. */
		usable_count++;
	}

	/* A tree that names no hart to run on says nothing about them. */
	if (usable_count == 0)
		return false;

	/* Succeeded: every hart has the operations. */
	return true;
}

/*
 * Applies a cache-block operation to every line a kernel range touches,
 * with a fence before the first and after the last; where the operations
 * may not be executed, only the fence is made.
 */
static void
cache_range(
	uintptr_t address,
	size_t size,
	enum board_cache_operation operation)
{
	uintptr_t line;
	uintptr_t end;

	/* Orders the accesses without writing anything back where the operations are not used. */
	if (!board_cache_blocks) {
		fence_all();
		return;
	}

	/* An empty range has no line. */
	if (size == 0)
		return;

	/* Refuses a range that wraps the address space. */
	if (address > UINTPTR_MAX - size)
		return;

	/* Starts at the line that holds the first byte. */
	line = address & ~((uintptr_t)MP1_CACHE_LINE_SIZE - 1U);
	end = address + size;

	/* Orders the earlier accesses before the first line's operation. */
	fence_all();

	/* Applies the operation to each line of the range. */
	while (line < end) {
		cache_block(line, operation);

		/* Stops at the top of the address space. */
		if (line > UINTPTR_MAX - MP1_CACHE_LINE_SIZE)
			break;
		line += MP1_CACHE_LINE_SIZE;
	}

	/* Orders the operations before the later accesses, a device's start among them. */
	fence_all();
}

/*
 * Executes one cache-block operation on the line that holds an address.
 *
 * The system is not built for Zicbom, so the assembler has no names for the
 * instructions: each is written as its word, which takes the line's address
 * from a0.
 *
 * Values referenced: RISC-V Base Cache Management Operation ISA Extensions
 * (riscv/riscv-CMOs), the cbo.inval, cbo.clean and cbo.flush encodings
 * (MISC-MEM, funct3 2, rs1 the address, the operation in the immediate).
 */
static void
cache_block(
	uintptr_t line,
	enum board_cache_operation operation)
{
	register uintptr_t a0 __asm__("a0");

	/* Puts the line's address where the instruction words read it. */
	a0 = line;

	/* Executes the word of the operation asked for. */
	switch (operation) {
	case BOARD_CACHE_CLEAN:
		/* cbo.clean (a0): writes a dirty line back and keeps it. */
		__asm__ volatile(".word 0x0015200f" : : "r"(a0) : "memory");
		break;
	case BOARD_CACHE_INVALIDATE:
		/* cbo.inval (a0): discards the line. */
		__asm__ volatile(".word 0x0005200f" : : "r"(a0) : "memory");
		break;
	case BOARD_CACHE_FLUSH:
		/* cbo.flush (a0): writes a dirty line back and discards it. */
		__asm__ volatile(".word 0x0025200f" : : "r"(a0) : "memory");
		break;
	}
}

/* Orders every earlier memory and device access before every later one. */
static void
fence_all(
	void)
{
	/* A fence over device input and output and memory reads and writes. */
	__asm__ volatile("fence iorw, iorw" : : : "memory");
}
