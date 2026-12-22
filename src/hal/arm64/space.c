/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <hal/hal.h>
#include "asm.h"
#include "bsp.h"
#include "defs.h"
#include "space.h"
#include "percpu.h"
#include "spin.h"
#include "framebuffer.h"

#define ARM64_USER_LIMIT 0x0001000000000000ULL

_Static_assert(ARM64_USER_LIMIT - 1U <= (uintptr_t)INTPTR_MAX,
    "user pointers must not overlap the negative syscall errno window");

#define PTE_VALID (1ULL << 0)
#define PTE_TABLE (1ULL << 1)
#define PTE_ATTR(n) ((uint64_t)(n) << 2)
#define PTE_USER (1ULL << 6)
#define PTE_RO (1ULL << 7)
#define PTE_SH_INNER (3ULL << 8)
#define PTE_AF (1ULL << 10)
#define PTE_SW_DIRTY (1ULL << 55)
#define PTE_PXN (1ULL << 53)
#define PTE_UXN (1ULL << 54)
#define PTE_ADDR 0x0000fffffffff000ULL
#define BLOCK_FLAGS (PTE_VALID | PTE_AF | PTE_SH_INNER)
#define PAGE_FLAGS (PTE_VALID | PTE_TABLE | PTE_AF | PTE_SH_INNER)

/* Most pages a change drops from the TLBs one by one before it flushes them all. */
#define ARM64_TLBI_PAGES_MAX 64U

static uint64_t system_user_l0[512] __attribute__((aligned(ARM64_PAGE_SIZE)));
static uint64_t system_kernel_l0[512] __attribute__((aligned(ARM64_PAGE_SIZE)));
static uint64_t system_kernel_l1[512] __attribute__((aligned(ARM64_PAGE_SIZE)));
static uint64_t system_kernel_l2_low[512] __attribute__((aligned(ARM64_PAGE_SIZE)));

/*
 * The most 2 MiB blocks of RAM the kernel image (text through bss) may
 * touch.  Each block gets one level-3 table so that W^X holds page by page
 * over the whole image; arm64_space_init() stops the boot if the image
 * outgrows it.
 */
#define ARM64_KERNEL_L3_TABLES 16U

/*
 * The level-3 tables of the blocks the kernel image touches, in block
 * order from the block that holds the image's first byte.
 */
static uint64_t system_kernel_l3_image[ARM64_KERNEL_L3_TABLES][512] __attribute__((aligned(ARM64_PAGE_SIZE)));

static uint64_t system_kernel_l2_high[512] __attribute__((aligned(ARM64_PAGE_SIZE)));
static uintptr_t system_ttbr0;

/*
 * How many buckets the live user spaces are spread over, as a power of two.
 *
 * A handle is checked by walking its own bucket only, so a map, unmap or
 * switch costs a step or two however many processes there are, and a
 * handle that names no live space is refused without reading through it.
 */
#define ARM64_SPACE_BUCKET_SHIFT 8U
#define ARM64_SPACE_BUCKETS (1U << ARM64_SPACE_BUCKET_SHIFT)

/*
 * One bucket of live user spaces, linked through registry_next.  The lock
 * is held while the list is walked or changed, while a space's own lock is
 * taken and while a destruction marks the space, so a destroyed space is
 * never locked.  Zero when free.
 */
struct arm64_space_bucket {
	struct arm64_space *head;
	volatile unsigned lock;
};

/* Every user space that exists, by the hash of its handle. */
static struct arm64_space_bucket space_buckets[ARM64_SPACE_BUCKETS];

/* The number the next user space gets, and how many there are; changed atomically. */
static int next_space_id = 1;
static uint32_t space_count;

/*
 * How many page-table pages the user spaces and the kernel's extra tables
 * hold, for the memory statistics.  Changed with atomic adds, since each
 * space's tables are changed under that space's own lock.
 */
static uint32_t page_table_count;

/*
 * Guards the kernel's own tables after boot: the device blocks of the
 * direct map and the uncached window.  Zero when free.
 */
static volatile unsigned kernel_table_lock;

/* The size of one level-2 block of the kernel's direct map. */
#define ARM64_DEVICE_BLOCK_SIZE 0x200000ULL

/* The physical span one level-1 entry of the direct map covers. */
#define ARM64_DIRECT_L1_SPAN 0x40000000ULL

/* The physical span the direct map's level-1 table can reach. */
#define ARM64_DIRECT_LIMIT (512ULL * ARM64_DIRECT_L1_SPAN)

/* The system half's level-0 entry that holds the uncached window. */
#define ARM64_UNCACHED_L0_INDEX 1U

/* Where the uncached window starts and how large it is (one level-0 entry). */
#define ARM64_UNCACHED_BASE (ARM64_DIRECT_BASE + ((uint64_t)ARM64_UNCACHED_L0_INDEX << 39))
#define ARM64_UNCACHED_SIZE (1ULL << 39)

/* The MAIR index locore.S gives Normal non-cacheable memory. */
#define ARM64_ATTR_NORMAL_NC 3U

/*
 * How much of the uncached window views are placed in, from its start.
 *
 * A build for a host test may set a smaller size.  It is a whole number of
 * level-3 tables' spans.
 */
#ifndef ARM64_UNCACHED_ARENA_SIZE
#define ARM64_UNCACHED_ARENA_SIZE (64ULL << 30)
#endif

/* The span of one level-3 table, the unit the arena is tracked in, and its entries. */
#define ARM64_UNCACHED_CHUNK_SIZE 0x200000ULL
#define ARM64_UNCACHED_CHUNK_PAGES 512U

/* How many chunks the arena has. */
#define ARM64_UNCACHED_CHUNKS ((uint64_t)(ARM64_UNCACHED_ARENA_SIZE / ARM64_UNCACHED_CHUNK_SIZE))

/* Ends a list of level-3 tables taken ahead of a map. */
#define ARM64_UNCACHED_SPARE_NONE ((hal_physaddr_t)-1)

_Static_assert(ARM64_UNCACHED_ARENA_SIZE != 0 && ARM64_UNCACHED_ARENA_SIZE <= ARM64_UNCACHED_SIZE,
    "the uncached arena lies within the window");
_Static_assert(ARM64_UNCACHED_ARENA_SIZE % ARM64_UNCACHED_CHUNK_SIZE == 0,
    "the uncached arena is a whole number of level-3 spans");

/*
 * The longest run of free pages each chunk of the uncached arena holds,
 * from 0 to a whole chunk.
 *
 * A page is free when its level-3 entry is not valid, so the entries are
 * the only record of which pages are in use; this is kept equal to what
 * they say, and a map looks here to skip a chunk that cannot hold its view.
 * The record of a chunk at or above uncached_top is not kept: such a chunk
 * is wholly free and has no table.  Changed only under kernel_table_lock.
 */
static uint16_t uncached_room[ARM64_UNCACHED_CHUNKS];

/*
 * How many chunks of the uncached arena have ever held a view: the index of
 * the highest chunk used, plus one.
 *
 * No chunk at or above it has a level-3 table.  The tables below it stay
 * for the kernel's life and are used again, so the tables never outnumber
 * the most chunks the views needed at one time.  Zero means the window is
 * not yet in use.  Changed only under kernel_table_lock.
 */
static uint64_t uncached_top;

/* The system half's level-0 entry that holds the early console's window of the framebuffer. */
#define ARM64_FB_WINDOW_L0_INDEX 2U

/* Where the window starts, and the most it reaches: one level-2 table's gigabyte. */
#define ARM64_FB_WINDOW_BASE (ARM64_DIRECT_BASE + ((uint64_t)ARM64_FB_WINDOW_L0_INDEX << 39))
#define ARM64_FB_WINDOW_SPAN ARM64_DIRECT_L1_SPAN

/*
 * The system half's level-0 entry that holds the kernel stack window, and
 * the window: 4 GiB at its start, divided into slots of
 * ARM64_STACK_SLOT_SIZE bytes.  Its tables are allocated when a slot of
 * their span is first used and stay for the kernel's life.
 */
#define ARM64_STACK_L0_INDEX 3U
#define ARM64_STACK_WINDOW_BASE (ARM64_DIRECT_BASE + ((uint64_t)ARM64_STACK_L0_INDEX << 39))
#define ARM64_STACK_WINDOW_SIZE 0x100000000ULL
#define ARM64_STACK_SLOT_COUNT 65536U
#define ARM64_STACK_SLOT_WORDS (ARM64_STACK_SLOT_COUNT / 64U)
#define ARM64_STACK_SINK_PAGES (ARM64_STACK_SINK_SIZE / ARM64_PAGE_SIZE)
#define ARM64_STACK_GUARD_PAGES (ARM64_STACK_GUARD_SIZE / ARM64_PAGE_SIZE)
#define ARM64_STACK_PAGES (ARM64_STACK_SIZE / ARM64_PAGE_SIZE)

/*
 * How many stacks of destroyed tasks stay mapped for the next new task.
 * Reusing one needs neither page allocation nor a TLB invalidation.
 */
#define ARM64_STACK_CACHE_MAX 16U

/*
 * How many released stacks wait, unmapped, for one TLB invalidation that
 * covers them all before their pages and slots are given back.
 */
#define ARM64_STACK_RETIRE_BATCH 16U

_Static_assert((uint64_t)ARM64_STACK_SLOT_COUNT * ARM64_STACK_SLOT_SIZE ==
    ARM64_STACK_WINDOW_SIZE, "stack slots fill the stack window");
_Static_assert(512U % (ARM64_STACK_SLOT_SIZE / ARM64_PAGE_SIZE) == 0,
    "a stack slot lies within one level-3 table");
_Static_assert(ARM64_STACK_L0_INDEX != ARM64_UNCACHED_L0_INDEX &&
    ARM64_STACK_L0_INDEX != ARM64_FB_WINDOW_L0_INDEX,
    "the stack window has a level-0 entry of its own");

/*
 * The states of the early console's window of the framebuffer: none (no
 * framebuffer, or one the window cannot reach), held by the early console,
 * given to the kernel's console (one mapping request of exactly the
 * framebuffer once the kernel prints), and removed.
 */
enum arm64_fb_window_state {
	ARM64_FB_WINDOW_NONE,
	ARM64_FB_WINDOW_HELD,
	ARM64_FB_WINDOW_GIVEN,
	ARM64_FB_WINDOW_REMOVED
};

/*
 * The early console's window of the framebuffer: its state, the
 * framebuffer's physical base and size as the kernel reads them, the
 * kernel address of its first byte, and whether the window is cached
 * memory (a framebuffer in RAM) rather than device memory.
 */
struct arm64_fb_window {
	enum arm64_fb_window_state state;
	uint64_t physical;
	uint64_t size;
	uintptr_t address;
	int cached;
};

/*
 * The window's tables: the level-1 table of its level-0 entry, the
 * level-2 table of its gigabyte, and the level-3 tables of the two 2 MiB
 * blocks at the framebuffer's ends that it shares with other memory, so
 * that the window reaches the framebuffer's pages and no others.  Filled
 * by arm64_space_init(), and unlinked from the level-0 entry when the
 * window is removed.
 */
static uint64_t fb_window_l1[512] __attribute__((aligned(ARM64_PAGE_SIZE)));
static uint64_t fb_window_l2[512] __attribute__((aligned(ARM64_PAGE_SIZE)));
static uint64_t fb_window_l3[2][512] __attribute__((aligned(ARM64_PAGE_SIZE)));

/*
 * The early console's window of the framebuffer.  Set while the kernel's
 * tables are built; its state changes under kernel_table_lock.
 */
static struct arm64_fb_window fb_window;

/*
 * One bit for each slot of the kernel stack window, set while the slot is
 * taken: by a live task's stack, by a cached stack, or by a released stack
 * that waits for its TLB invalidation.  The stack lock protects it.
 */
static uint64_t stack_slot_used[ARM64_STACK_SLOT_WORDS];

/*
 * The first word of stack_slot_used that may have a clear bit.  Every word
 * before it is full.  The stack lock protects it.
 */
static unsigned stack_slot_hint;

/*
 * The slots of stacks that destroyed tasks left mapped, kept for the next
 * new tasks; stack_cache_count of them are valid.  The stack lock protects
 * both.
 */
static unsigned stack_cache[ARM64_STACK_CACHE_MAX];
static unsigned stack_cache_count;

/*
 * The slots of released stacks whose entries are no longer valid but may
 * still be in a CPU's TLB.  Each entry still holds its page's physical
 * address, which is freed after the invalidation.  The stack lock protects
 * both.
 */
static unsigned stack_retired[ARM64_STACK_RETIRE_BATCH];
static unsigned stack_retired_count;

/*
 * The pages every slot's sink maps, allocated with the first slot and kept
 * for the kernel's life; zero until then.  Only a stack overflow writes
 * them, and nothing reads them.  The stack lock protects them.
 */
static hal_physaddr_t stack_sink_pages[ARM64_STACK_SINK_PAGES];

/*
 * The lock of the kernel stack window's bookkeeping and of its tables.  It
 * is taken with interrupts off, and the physical allocator is the only lock
 * taken inside it.
 */
static volatile unsigned stack_lock;

extern char __kernel_text_start[], __kernel_text_end[];
extern char __kernel_rodata_start[], __kernel_rodata_end[];
extern char __kernel_data_start[], __kernel_data_end[];

static void fb_window_build(void);
static void fb_window_device_direct(uint64_t physical, uint64_t size);
static void fb_window_fill(uint64_t physical, uint64_t size, uint64_t flags);
static int fb_window_give(hal_physaddr_t physical, size_t size, uint32_t attr, void **address);
static int fb_window_remove(void *address, size_t size, int *matched);
static bool range_touches_ram(uint64_t physical, uint64_t size);
static int uncached_leaf(uint64_t address, uint64_t **leaf);
static int uncached_table(uint64_t *table, unsigned index, bool create, uint64_t **next);
static uint64_t *uncached_table_install(uint64_t *table, unsigned index, hal_physaddr_t memory);
static uint64_t *uncached_table_lookup(uint64_t *table, unsigned index);
static uint64_t *uncached_chunk_table(uint64_t chunk);
static unsigned uncached_tables_missing(uint64_t first_chunk, uint64_t last_chunk);
static int uncached_spare_fill(unsigned count, hal_physaddr_t *spare);
static void uncached_spare_release(hal_physaddr_t *spare);
static uint64_t *uncached_spare_link(uint64_t *table, unsigned index, hal_physaddr_t *spare);
static void uncached_chunk_table_make(uint64_t chunk, hal_physaddr_t *spare);
static unsigned uncached_chunk_run(const uint64_t *level3, uint64_t pages);
static unsigned uncached_chunk_room(uint64_t chunk);
static void uncached_rooms_refresh(uint64_t first_chunk, uint64_t last_chunk);
static int uncached_place(uint64_t pages, uint64_t *first_chunk, unsigned *first_page);
static bool range_is_ram(uint64_t physical, uint64_t size);
static int device_tables_missing(uint64_t first, uint64_t end, unsigned *missing);
static void map_one_device_block(uint64_t *table, unsigned l2_index, uint64_t physical);
static bool space_active_anywhere(hal_space_t handle);
static uint64_t kernel_image_page_flags(uint64_t physical);
static bool kernel_image_wx_valid(uint64_t first_block, uint64_t last_block);
static int stack_cache_take(unsigned *slot);
static int stack_slot_claim(unsigned *slot, uint64_t **table);
static int stack_leaf_table(unsigned slot, bool create, uint64_t **table);
static int stack_slot_fill(unsigned slot, uint64_t *table);
static void stack_slot_empty(unsigned slot);
static void stack_slot_release(unsigned slot);
static void stack_retire_drain(void);
static unsigned stack_slot_first_page(unsigned slot);
static void *stack_slot_bottom(unsigned slot);

/* Allocates one zero-owner physical page for page-table use. */
static int alloc_page(hal_physaddr_t *memory)
{
	return hal_pmem_alloc(ARM64_PAGE_SIZE, ARM64_PAGE_SIZE, memory);
}


uintptr_t
arm64_direct_to_phys(
	const void *p)
{
	return (uintptr_t)p - ARM64_DIRECT_BASE;
}

void *
arm64_phys_to_direct(
	uintptr_t p)
{
	return (void *)(ARM64_DIRECT_BASE + p);
}

static uint64_t
table_desc(
	const void *table)
{
	return arm64_direct_to_phys(table) | PTE_VALID|PTE_TABLE;
}

/*
 * Maps the 2 MiB block that holds a peripheral as Device-nGnRE memory, in
 * the 3-4 GiB window of the tables arm64_space_init() builds.
 *
 * Only a board whose peripherals lie in that window calls it, from
 * arm64_bsp_map_devices(); an address outside the window is left alone.
 */
void
arm64_space_map_device_block(
	uint64_t physical)
{
	unsigned index;

	/* An address outside the window has no entry here. */
	if (physical < 0xc0000000ULL || physical >= 0x100000000ULL)
		return;

	/* Replaces the window's 2 MiB block with a device block, never executable. */
	index = (unsigned)((physical - 0xc0000000ULL) >> 21);
	system_kernel_l2_high[index] = (physical & ~0x1fffffULL) | BLOCK_FLAGS | PTE_ATTR(1) | PTE_PXN | PTE_UXN;
}

/*
 * Builds the kernel's final tables and switches the boot CPU to them.
 *
 * TTBR1 maps all RAM through the direct map, every 2 MiB block the kernel
 * image touches page by page with W^X for its sections, and the firmware's
 * peripheral blocks as device memory; TTBR0 gets an empty user table.  The secondary CPUs load
 * the same TTBR1 when they come up (smp.c).
 */
void
arm64_space_init(
	void)
{
	uint64_t total;
	uint64_t physical;
	uint64_t first_block;
	uint64_t last_block;
	uint64_t block;
	uint64_t *table;
	uintptr_t image_start;
	uintptr_t image_end;
	unsigned index;
	bool wx_valid;
	int no_map;

	/* Locates the 2 MiB blocks the kernel image touches, from text through bss. */
	total = hal_pmem_get_total_size();
	image_start = arm64_direct_to_phys(__kernel_text_start);
	image_end = arm64_direct_to_phys(__kernel_data_end);
	first_block = image_start / ARM64_DEVICE_BLOCK_SIZE;
	last_block = (image_end - 1U) / ARM64_DEVICE_BLOCK_SIZE;

	/* Stops the boot when the image touches more blocks than there are level-3 tables. */
	if (last_block - first_block >= ARM64_KERNEL_L3_TABLES)
		HAL_FATAL("arm64 kernel image exceeds its level-3 tables");

	/* Starts from no user space and empty tables. */
	hal_memset(space_buckets, 0, sizeof(space_buckets));
	hal_memset(system_user_l0, 0, sizeof(system_user_l0));
	hal_memset(system_kernel_l0, 0, sizeof(system_kernel_l0));
	hal_memset(system_kernel_l1, 0, sizeof(system_kernel_l1));
	hal_memset(system_kernel_l2_low, 0, sizeof(system_kernel_l2_low));
	hal_memset(system_kernel_l3_image, 0, sizeof(system_kernel_l3_image));
	hal_memset(system_kernel_l2_high, 0, sizeof(system_kernel_l2_high));

	/* Maps RAM in 1 GiB blocks, never executable. */
	system_kernel_l0[0] = table_desc(system_kernel_l1);
	for (index = 0; index < 512U; index++) {
		physical = (uint64_t)index << 30;
		if (physical >= total)
			break;
		system_kernel_l1[index] = physical | BLOCK_FLAGS | PTE_PXN | PTE_UXN;
	}

	/*
	 * Does not turn the complete 3--4 GiB aperture into Device memory: a
	 * 4 GiB Pi has ordinary RAM there.  Splits that L1 entry and replaces
	 * only the FDT-discovered peripheral blocks with Device-nGnRE mappings.
	 */
	system_kernel_l1[3] = table_desc(system_kernel_l2_high);
	for (index = 0; index < 512U; index++) {
		physical = 0xc0000000ULL + ((uint64_t)index << 21);
		if (physical < total)
			system_kernel_l2_high[index] = physical | BLOCK_FLAGS | PTE_PXN | PTE_UXN;
	}

	/* Maps the peripherals the HAL itself uses, where the board has them. */
	arm64_bsp_map_devices();

	/*
	 * Splits the first GiB into 2 MiB blocks, leaving out the blocks of
	 * memory the device tree says may not be mapped (the secure
	 * monitor's), so that no speculative access reaches them.
	 */
	system_kernel_l1[0] = table_desc(system_kernel_l2_low);
	for (index = 0; index < 512U; index++) {
		physical = (uint64_t)index << 21;

		/* Asks whether the device tree forbids this block, except for block zero. */
		no_map = 0;
		if (index != 0)
			no_map = arm64_boot_is_no_map(physical, (uint64_t)1 << 21);

		/* Leaves a forbidden block unmapped. */
		if (no_map) {
			system_kernel_l2_low[index] = 0;
			continue;
		}

		/* Maps the block as normal memory, never executable. */
		system_kernel_l2_low[index] = physical | BLOCK_FLAGS | PTE_PXN | PTE_UXN;
	}

	/*
	 * Maps every block the kernel image touches page by page: text
	 * read-only and executable, rodata read-only, the rest writable and
	 * never executable.  The linker keeps the image in the first GiB.
	 */
	for (block = first_block; block <= last_block; block++) {
		table = system_kernel_l3_image[block - first_block];
		system_kernel_l2_low[block] = table_desc(table);

		/* Installs each page of the block with the permissions chosen for it. */
		for (index = 0; index < 512U; index++) {
			physical = block * ARM64_DEVICE_BLOCK_SIZE + (uint64_t)index * ARM64_PAGE_SIZE;
			table[index] = physical | kernel_image_page_flags(physical);
		}
	}

	/* Gives the early console its own window of the framebuffer, which the kernel's console can remove. */
	fb_window_build();

	/* Switches the boot CPU to the final tables, with the kernel alone selected. */
	system_ttbr0 = arm64_direct_to_phys(system_user_l0);
	arm64_write_ttbr1(arm64_direct_to_phys(system_kernel_l0));
	arm64_write_ttbr0(system_ttbr0);
	arm64_flush_tlb();
	arm64_percpu_current()->current_space = HAL_SPACE_SYS;

	/* Every page of RAM is reachable now, so fresh pages may come from above the first GiB. */
	arm64_page_tables_live();

	/* The early console paints the framebuffer through its window from now on. */
	if (fb_window.state == ARM64_FB_WINDOW_HELD)
		arm64_framebuffer_move((volatile uint8_t *)fb_window.address, fb_window.cached);

	/* Checks W^X on every page of the kernel image, through the tables now in use. */
	wx_valid = kernel_image_wx_valid(first_block, last_block);
	if (!wx_valid)
		HAL_FATAL("arm64 kernel W^X table validation failed");
	hal_puts("hal: paging is ready\nhal: write-xor-execute check passed\n");
}

/*
 * Chooses the level-3 permissions of one page in a block the kernel image
 * touches: text read-only and executable, rodata read-only and never
 * executable, any other page (data, bss, and RAM around the image)
 * writable and never executable.
 */
static uint64_t
kernel_image_page_flags(
	uint64_t physical)
{
	uint64_t text_start;
	uint64_t text_end;
	uint64_t rodata_start;
	uint64_t rodata_end;

	/* Locates text and rodata physically. */
	text_start = arm64_direct_to_phys(__kernel_text_start);
	text_end = arm64_direct_to_phys(__kernel_text_end);
	rodata_start = arm64_direct_to_phys(__kernel_rodata_start);
	rodata_end = arm64_direct_to_phys(__kernel_rodata_end);

	/* A text page is read-only and executable by the kernel alone. */
	if (physical >= text_start && physical < text_end)
		return PAGE_FLAGS | PTE_RO | PTE_UXN;

	/* A rodata page is read-only and never executable. */
	if (physical >= rodata_start && physical < rodata_end)
		return PAGE_FLAGS | PTE_RO | PTE_PXN | PTE_UXN;

	/* Any other page is writable and never executable. */
	return PAGE_FLAGS | PTE_PXN | PTE_UXN;
}

/*
 * Checks W^X on every page of the kernel image by walking the kernel's
 * tables from the level-1 entry down: each page must be a page entry of
 * its own physical address, text executable and read-only, every other
 * page never executable, rodata read-only and data and bss writable.
 */
static bool
kernel_image_wx_valid(
	uint64_t first_block,
	uint64_t last_block)
{
	uint64_t *level2;
	uint64_t *level3;
	uint64_t entry;
	uint64_t physical;
	uint64_t page_start;
	uint64_t image_end;
	uint64_t text_start;
	uint64_t text_end;
	uint64_t rodata_start;
	uint64_t rodata_end;
	uint64_t data_start;
	uint64_t block;
	bool in_text;
	bool in_rodata;
	bool in_data;
	bool executable;
	bool read_only;

	/* Locates the sections physically. */
	text_start = arm64_direct_to_phys(__kernel_text_start);
	text_end = arm64_direct_to_phys(__kernel_text_end);
	rodata_start = arm64_direct_to_phys(__kernel_rodata_start);
	rodata_end = arm64_direct_to_phys(__kernel_rodata_end);
	data_start = arm64_direct_to_phys(__kernel_data_start);
	image_end = arm64_direct_to_phys(__kernel_data_end);

	/* The first GiB must be split into a level-2 table. */
	entry = system_kernel_l1[0];
	if ((entry & (PTE_VALID | PTE_TABLE)) != (PTE_VALID | PTE_TABLE))
		return false;
	level2 = arm64_phys_to_direct((uintptr_t)(entry & PTE_ADDR));

	/* Each block the image touches must be split into its own level-3 table. */
	for (block = first_block; block <= last_block; block++) {
		entry = level2[block];
		if ((entry & (PTE_VALID | PTE_TABLE)) != (PTE_VALID | PTE_TABLE))
			return false;
		if ((entry & PTE_ADDR) != arm64_direct_to_phys(system_kernel_l3_image[block - first_block]))
			return false;
	}

	/* Checks each page from the first page of text to the end of bss. */
	page_start = text_start & ~(uint64_t)(ARM64_PAGE_SIZE - 1U);
	for (physical = page_start; physical < image_end; physical += ARM64_PAGE_SIZE) {
		/* Reads the page's entry through its block's table. */
		level3 = arm64_phys_to_direct((uintptr_t)(level2[physical / ARM64_DEVICE_BLOCK_SIZE] & PTE_ADDR));
		entry = level3[(physical / ARM64_PAGE_SIZE) & 511U];

		/* The entry must be a valid page entry of the page itself. */
		if ((entry & (PTE_VALID | PTE_TABLE)) != (PTE_VALID | PTE_TABLE))
			return false;
		if ((entry & PTE_ADDR) != physical)
			return false;

		/* Locates the page among the sections. */
		in_text = physical >= text_start && physical < text_end;
		in_rodata = physical >= rodata_start && physical < rodata_end;
		in_data = physical >= data_start;
		executable = (entry & PTE_PXN) == 0;
		read_only = (entry & PTE_RO) != 0;

		/* Text is executable and read-only; no other page is executable. */
		if (executable != in_text)
			return false;
		if (in_text && !read_only)
			return false;

		/* Rodata is read-only, and data and bss stay writable. */
		if (in_rodata && !read_only)
			return false;
		if (in_data && read_only)
			return false;

		/* User code may execute no page of the kernel. */
		if ((entry & PTE_UXN) == 0)
			return false;
	}

	/* Every page of the image keeps W^X. */
	return true;
}

/*
 * Picks the bucket a space's handle lives in.
 *
 * The handle's address is multiplied by the 64-bit golden ratio and the
 * top bits kept, so records the allocator places at a fixed stride still
 * spread over every bucket.
 */
static struct arm64_space_bucket *
space_bucket(
	const void *handle)
{
	uint64_t key;

	key = (uint64_t)(uintptr_t)handle * 0x9e3779b97f4a7c15ULL;
	return &space_buckets[key >> (64U - ARM64_SPACE_BUCKET_SHIFT)];
}

/*
 * Takes the lock of a live user space named by its handle.
 *
 * The handle is looked for in its bucket, under the bucket's lock, which
 * the space's destruction takes to unlink and mark it, so a space being
 * destroyed is never locked and a handle that names no live space is
 * refused without being read through.  Interrupts stay off until
 * space_unlock(); *irq_enabled tells it whether to turn them back on.
 * Reports 0 for a handle that names no live space.
 */
static int
space_lock_handle(
	hal_space_t handle,
	struct arm64_space **result,
	bool *irq_enabled)
{
	struct arm64_space_bucket *bucket;
	struct arm64_space *space;
	unsigned me;
	bool enabled;
	bool acquired;

	/* The kernel alone is no user space. */
	if (handle == NULL)
		return 0;

	/* Looks the handle up among the live spaces of its bucket. */
	bucket = space_bucket(handle);
	enabled = arm64_spin_lock(&bucket->lock);
	for (space = bucket->head; space != NULL; space = space->registry_next) {
		if ((hal_space_t)space == handle)
			break;
	}

	/* A handle that names no live space is refused. */
	if (space == NULL || space->magic != ARM64_SPACE_MAGIC || space->destroying) {
		arm64_spin_unlock(&bucket->lock, enabled);
		return 0;
	}

	/* A second operation on the same space from the same CPU is a fault. */
	me = hal_cpu_current() + 1U;
	if (space->lock_owner == me)
		HAL_FATAL("recursive arm64 space operation");

	/* Waits for another CPU's operation on the space to end. */
	for (;;) {
		acquired = hal_atomic_uint_try_acquire(&space->lock);
		if (acquired)
			break;
		hal_atomic_relax();
	}
	space->lock_owner = me;

	/* Leaves the bucket with interrupts still off for the space's operation. */
	__atomic_store_n(&bucket->lock, 0U, __ATOMIC_RELEASE);

	/* Succeeded: the caller holds the space. */
	*result = space;
	*irq_enabled = enabled;
	return 1;
}

/*
 * Releases a space taken by space_lock_handle() and restores interrupts.
 */
static void
space_unlock(
	struct arm64_space *space,
	bool enabled)
{
	unsigned me;

	/* Only the CPU that holds the space may release it. */
	me = hal_cpu_current() + 1U;
	if (space->lock == 0 || space->lock_owner != me)
		HAL_FATAL("invalid arm64 space unlock");

	/* Releases the space, publishing every change made under it. */
	space->lock_owner = 0;
	arm64_spin_unlock(&space->lock, enabled);
}

/*
 * Drops the stale translations of a space after its tables changed.
 *
 * The kernel's tables are used by every CPU, and a user space's by every
 * CPU that has it selected; both are flushed on every CPU at once.  A
 * user space selected nowhere has nothing cached to drop, since a CPU
 * flushes its TLB whenever it selects a space.
 */
static void
flush_locked(
	hal_space_t handle)
{
	bool active;

	/* The kernel's tables are cached on every CPU. */
	if (handle == HAL_SPACE_SYS) {
		arm64_flush_tlb();
		return;
	}

	/* A user space is flushed where it is selected. */
	active = space_active_anywhere(handle);
	if (active)
		arm64_flush_tlb();
}

/*
 * Drops the stale translations of some pages of a space whose entries the
 * caller has written invalid, on every CPU that has the space selected.
 *
 * The pages are named one by one; a range longer than that is worth, or one
 * whose tables were unlinked, flushes everything, since a last-level
 * invalidation leaves the cached walks that lead to an unlinked table.
 */
static void
flush_pages_locked(
	hal_space_t handle,
	uintptr_t address,
	size_t size,
	bool tables_unlinked)
{
	bool active;

	/* A space selected nowhere has nothing cached. */
	active = space_active_anywhere(handle);
	if (!active)
		return;

	/* An unlinked table or a long range: everything. */
	if (tables_unlinked || size > ARM64_TLBI_PAGES_MAX * ARM64_PAGE_SIZE) {
		arm64_flush_tlb();
		return;
	}

	/* The pages alone. */
	if (size != 0)
		arm64_flush_tlb_pages(address, size / ARM64_PAGE_SIZE);
}

/*
 * Reports whether any CPU has a space selected.
 *
 * The caller has just changed the space's tables; the full barrier
 * orders those stores before the reads, so a CPU that selects the space
 * after the reads walks the new tables.
 */
static bool
space_active_anywhere(
	hal_space_t handle)
{
	struct arm64_percpu *cpu;
	hal_space_t selected;
	hal_cpu_id_t index;

	/* Orders the table stores before the reads of the selections. */
	hal_mb();

	/* Looks at every CPU's selection. */
	for (index = 0; index < ARM64_CPU_MAX; index++) {
		cpu = arm64_percpu_get(index);
		selected = __atomic_load_n(&cpu->current_space, __ATOMIC_ACQUIRE);
		if (selected == handle)
			return true;
	}

	/* No CPU has the space selected. */
	return false;
}

/* Reports whether a range is page-aligned, non-empty and inside the user half. */
static int
valid_user(
	uintptr_t address,
	size_t size)
{
	/* An empty or unaligned range is refused. */
	if (size == 0)
		return 0;
	if ((address & 4095U) != 0)
		return 0;
	if ((size & 4095U) != 0)
		return 0;

	/* The first page is never mapped, and the range must end inside the user half. */
	if (address < 4096U)
		return 0;
	if (address >= ARM64_USER_LIMIT)
		return 0;
	if (size > ARM64_USER_LIMIT - address)
		return 0;

	/* Succeeded: the range can be mapped. */
	return 1;
}

/* Allocates a zeroed page-table page and records it as the space's. */
static struct arm64_table_page *
allocate_table(
	struct arm64_space *space,
	uint64_t *parent,
	unsigned index)
{
	struct arm64_table_page *page;
	int error;

	/* Allocates the record of the table. */
	page = kernel_alloc(sizeof(*page));
	if (page == NULL)
		return NULL;

	/* Allocates the table itself. */
	error = alloc_page(&page->memory);
	if (error != HAL_OK) {
		kernel_free(page);
		return NULL;
	}

	/* Clears the table and remembers the entry that will point at it. */
	hal_memset(hal_pmem_to_kernel(page->memory), 0, ARM64_PAGE_SIZE);
	page->parent = parent;
	page->parent_index = index;

	/* Lists the table with the space's and counts it. */
	page->next = space->tables;
	space->tables = page;
	(void)__atomic_fetch_add(&page_table_count, 1U, __ATOMIC_RELAXED);

	/* Succeeded: the table, not yet linked into the tree. */
	return page;
}

/*
 * Finds the level-3 entry of a user address, making the tables on the way
 * when asked to.  Reports NULL when a table is missing and not to be made,
 * cannot be made, or a block sits where a table should be.
 */
static uint64_t *
walk_leaf(
	struct arm64_space *space,
	uintptr_t address,
	int create)
{
	static const unsigned shifts[3] = {39, 30, 21};
	struct arm64_table_page *page;
	uint64_t *table;
	uint64_t entry;
	unsigned level;
	unsigned index;

	/* Descends from level 0 to the level-3 table. */
	table = space->l0;
	for (level = 0; level < 3; level++) {
		index = (unsigned)(address >> shifts[level]) & 511U;
		entry = table[index];

		/* A missing table is made only when asked to. */
		if ((entry & PTE_VALID) == 0) {
			if (!create)
				return NULL;
			page = allocate_table(space, table, index);
			if (page == NULL)
				return NULL;
			entry = (uintptr_t)page->memory | PTE_VALID | PTE_TABLE;

			/*
			 * Another CPU may walk the space meanwhile: the cleared
			 * table must be visible before the entry leading to it.
			 */
			hal_wmb();
			table[index] = entry;
		}

		/* Anything but a table entry ends the walk. */
		if ((entry & (PTE_VALID | PTE_TABLE)) != (PTE_VALID | PTE_TABLE))
			return NULL;
		table = arm64_phys_to_direct((uintptr_t)(entry & PTE_ADDR));
	}

	/* Succeeded: the entry of the page. */
	return &table[(address >> 12) & 511U];
}

/*
 * Reports whether a table has no valid entry.  The search starts at one
 * index, next to a cleared entry, where a table still in use most likely
 * has its other entries.
 */
static int
table_empty(
	const uint64_t *table,
	unsigned start)
{
	unsigned count;
	unsigned index;

	/* Looks for any valid entry, from the start round to the one before. */
	index = start & 511U;
	for (count = 0; count < 512U; count++) {
		if ((table[index] & PTE_VALID) != 0)
			return 0;
		index = (index + 1U) & 511U;
	}

	/* The table is empty. */
	return 1;
}

/* Takes the record of one of a space's tables out of the space's list. */
static struct arm64_table_page *
take_table_record(
	struct arm64_space *space,
	hal_physaddr_t memory)
{
	struct arm64_table_page **link;
	struct arm64_table_page *page;

	/* Finds the record of the table. */
	link = &space->tables;
	while (*link != NULL && (*link)->memory != memory)
		link = &(*link)->next;
	if (*link == NULL)
		HAL_FATAL("detaching an unknown arm64 page table");

	/* Unlinks it from the list. */
	page = *link;
	*link = page->next;
	page->next = NULL;

	/* Succeeded: the record, in no list. */
	return page;
}

/*
 * Unlinks the tables on the path to a user address that hold no valid
 * entry, deepest first, prepends them to a list to free after the flush and
 * reports how many went.  A table is looked for in the space's list only
 * once it is found empty, so a path that keeps its tables reads one table.
 */
static unsigned
detach_path(
	struct arm64_space *space,
	uintptr_t address,
	struct arm64_table_page **detached)
{
	static const unsigned shifts[3] = {39, 30, 21};
	struct arm64_table_page *page;
	hal_physaddr_t memory;
	uint64_t *entry[3];
	uint64_t *table;
	unsigned depth;
	unsigned count;
	unsigned start;
	int empty;

	/* Collects the table entries on the path, from level 0 down. */
	table = space->l0;
	for (depth = 0; depth < 3; depth++) {
		entry[depth] = &table[(address >> shifts[depth]) & 511U];
		if ((*entry[depth] & (PTE_VALID | PTE_TABLE)) != (PTE_VALID | PTE_TABLE))
			break;
		table = arm64_phys_to_direct((uintptr_t)(*entry[depth] & PTE_ADDR));
	}

	/* Unlinks the empty tables the entries lead to, deepest first. */
	count = 0;
	while (depth > 0) {
		depth--;

		/* A table that still maps something keeps the ones above it. */
		memory = (hal_physaddr_t)(*entry[depth] & PTE_ADDR);
		start = (unsigned)(address >> (shifts[depth] - 9U)) & 511U;
		empty = table_empty(arm64_phys_to_direct((uintptr_t)memory), start);
		if (!empty)
			break;

		/* The record must name this very entry as the table's parent. */
		page = take_table_record(space, memory);
		if (&page->parent[page->parent_index] != entry[depth])
			HAL_FATAL("detaching an unlinked arm64 page table");

		/* Unlinks the table and queues it. */
		*entry[depth] = 0;
		page->next = *detached;
		*detached = page;
		count++;
	}

	/* Succeeded: the number of tables unlinked. */
	return count;
}

/*
 * Unlinks the tables of a cleared range that hold no valid entry, prepends
 * them to a list to free after the flush and reports how many went.  Only
 * the tables on the range's paths can have become empty, one path for each
 * last-level table the range touches.
 */
static unsigned
detach_range_tables(
	struct arm64_space *space,
	uintptr_t address,
	size_t size,
	struct arm64_table_page **detached)
{
	uintptr_t end;
	unsigned count;

	/* Walks one path in each 2 MiB the range touches. */
	count = 0;
	end = address + size;
	while (address < end) {
		count += detach_path(space, address, detached);
		address = (address | (uintptr_t)0x1fffffU) + 1U;
	}

	/* Succeeded: the number of tables unlinked. */
	return count;
}

/* Frees tables detached by detach_range_tables(). */
static void
free_detached_tables(
	struct arm64_table_page *page)
{
	struct arm64_table_page *next;

	/* Frees each table and its record, and stops counting it. */
	while (page != NULL) {
		next = page->next;
		(void)hal_pmem_free(&page->memory, ARM64_PAGE_SIZE);
		kernel_free(page);
		(void)__atomic_fetch_sub(&page_table_count, 1U, __ATOMIC_RELAXED);
		page = next;
	}
}

/*
 * Creates an empty user space.
 */
hal_space_t
hal_space_create(
	void)
{
	struct arm64_space_bucket *bucket;
	struct arm64_space *space;
	bool enabled;
	int error;

	/* Allocates the record. */
	space = kernel_alloc(sizeof(*space));
	if (space == NULL)
		return NULL;
	hal_memset(space, 0, sizeof(*space));

	/* Allocates and clears the level-0 table. */
	error = alloc_page(&space->l0_memory);
	if (error != HAL_OK) {
		kernel_free(space);
		return NULL;
	}
	space->l0 = hal_pmem_to_kernel(space->l0_memory);
	hal_memset(space->l0, 0, ARM64_PAGE_SIZE);
	space->magic = ARM64_SPACE_MAGIC;

	/* Numbers the space, counts it and makes it live in its bucket. */
	space->space_id = __atomic_fetch_add(&next_space_id, 1, __ATOMIC_RELAXED);
	(void)__atomic_fetch_add(&space_count, 1U, __ATOMIC_RELAXED);
	bucket = space_bucket(space);
	enabled = arm64_spin_lock(&bucket->lock);

	space->registry_next = bucket->head;
	bucket->head = space;

	arm64_spin_unlock(&bucket->lock, enabled);

	/* Succeeded: the space, with nothing mapped. */
	return space;
}

/*
 * Destroys a user space that no CPU has selected and no operation holds.
 */
void
hal_space_destroy(
	hal_space_t handle)
{
	struct arm64_space_bucket *bucket;
	struct arm64_space *space;
	struct arm64_space **link;
	struct arm64_table_page *page;
	bool enabled;
	bool active;

	/* A missing space is nothing to destroy. */
	space = handle;
	if (space == NULL)
		return;

	/* Takes the space out of its bucket, so nothing can lock it any more. */
	bucket = space_bucket(space);
	enabled = arm64_spin_lock(&bucket->lock);

	link = &bucket->head;
	while (*link != NULL && *link != space)
		link = &(*link)->registry_next;
	if (*link == NULL || space->destroying)
		HAL_FATAL("invalid arm64 space destroy");
	active = space_active_anywhere(space);
	if (active)
		HAL_FATAL("destroying an active arm64 space");
	if (space->lock != 0)
		HAL_FATAL("destroying a busy arm64 space");
	space->destroying = 1U;
	*link = space->registry_next;

	arm64_spin_unlock(&bucket->lock, enabled);

	/* Stops counting the space. */
	(void)__atomic_fetch_sub(&space_count, 1U, __ATOMIC_RELAXED);

	/* Frees every table, then the level-0 table and the record. */
	while (space->tables != NULL) {
		page = space->tables;
		space->tables = page->next;
		(void)hal_pmem_free(&page->memory, ARM64_PAGE_SIZE);
		kernel_free(page);
		(void)__atomic_fetch_sub(&page_table_count, 1U, __ATOMIC_RELAXED);
	}
	space->magic = 0;
	(void)hal_pmem_free(&space->l0_memory, ARM64_PAGE_SIZE);
	kernel_free(space);
}

/*
 * Selects a user space, or the kernel alone, on the calling CPU.
 *
 * The selection is published before TTBR0 changes, so a CPU that changes
 * the space's tables afterwards sees it and flushes this CPU too.  Only
 * this CPU's TLB is emptied: without ASIDs, what it cached of the space
 * it leaves must go, and no other CPU holds entries for its selection.
 */
void
hal_space_switch(
	hal_space_t handle)
{
	struct arm64_percpu *cpu;
	struct arm64_space *space;
	uintptr_t ttbr;
	bool enabled;
	bool space_enabled;
	int locked;

	/*
	 * Names the CPU with interrupts off, so that a caller outside a task
	 * switch (an exec) cannot move to another CPU between reading the
	 * record and installing the table, which would publish the selection
	 * in the old CPU's record.
	 */
	enabled = hal_irq_disable();
	cpu = arm64_percpu_current();

	/* The space already selected here needs nothing. */
	if (handle == cpu->current_space) {
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* The kernel alone: the empty user table. */
	if (handle == HAL_SPACE_SYS) {
		__atomic_store_n(&cpu->current_space, handle, __ATOMIC_RELEASE);
		hal_mb();
		arm64_write_ttbr0(system_ttbr0);
		arm64_flush_tlb_local();
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* A user space is held while its table is installed. */
	locked = space_lock_handle(handle, &space, &space_enabled);
	if (!locked)
		HAL_FATAL("invalid arm64 space switch");

	__atomic_store_n(&cpu->current_space, handle, __ATOMIC_RELEASE);
	hal_mb();
	ttbr = (uintptr_t)space->l0_memory;
	arm64_write_ttbr0(ttbr);
	arm64_flush_tlb_local();

	space_unlock(space, space_enabled);

	/* Restores the caller's interrupt state. */
	if (enabled)
		hal_irq_enable();
}

/*
 * Reports the physical address of the kernel's level-0 table, which every
 * CPU loads into TTBR1 once arm64_space_init() has built it.
 */
uintptr_t
arm64_space_kernel_ttbr1(
	void)
{
	uintptr_t physical;

	/* The table lives in the kernel image, inside the direct map. */
	physical = arm64_direct_to_phys(system_kernel_l0);

	/* Succeeded: the table's physical address. */
	return physical;
}

/*
 * Makes a secondary CPU select the kernel alone, as the boot CPU does
 * after arm64_space_init(); it arrives with the boot identity map.
 */
void
arm64_space_select_system(
	void)
{
	struct arm64_percpu *cpu;

	/* Publishes the selection, then installs the empty user table. */
	cpu = arm64_percpu_current();
	__atomic_store_n(&cpu->current_space, HAL_SPACE_SYS, __ATOMIC_RELEASE);
	hal_mb();
	arm64_write_ttbr0(system_ttbr0);
	arm64_flush_tlb_local();
}

/*
 * Makes code written through the data side visible to instruction fetch
 * before a user page becomes executable.  The Cortex-A72's instruction
 * cache does not snoop its data cache, so a page filled by ordinary stores
 * (a file read into memory, or code patched before mprotect) must be
 * cleaned to the point of unification and dropped from the instruction
 * cache, or the CPU fetches stale bytes.
 *
 * The earlier synchronization of a frame holds for every address it is
 * later fetched through: by address only where every CPU's instruction
 * cache is PIPT, whole otherwise.  So a caller that knows the bytes have
 * not changed since an earlier synchronization (HAL_SPACE_ISYNCED) needs
 * none again.  A CPU that comes up later runs ic iallu at its entry, so it
 * holds no line older than that synchronization.
 *
 * Returns 1 when the instruction caches are still to be invalidated whole
 * (arm64_sync_instruction_stream_whole()), which the caller does once for
 * every frame it synchronizes.
 */
static int
sync_executable(
	hal_physaddr_t physical,
	size_t size,
	uint32_t attr)
{
	/* Only cacheable memory that is to be executed. */
	if ((attr & HAL_SPACE_EXEC) == 0)
		return 0;
	if ((attr & (HAL_SPACE_DEVICE | HAL_SPACE_NOCACHE)) != 0)
		return 0;

	/* Bytes already in step with instruction fetch since an earlier synchronization. */
	if ((attr & HAL_SPACE_ISYNCED) != 0)
		return 0;

	/* Its bytes through the kernel's direct map. */
	return arm64_sync_instruction_stream_part(arm64_phys_to_direct((uintptr_t)physical), size);
}

static uint64_t leaf_flags(uint32_t attr)
{
	uint64_t f=PAGE_FLAGS|PTE_USER|PTE_PXN;
	if(!(attr&HAL_SPACE_WRITE))f|=PTE_RO;else f|=PTE_SW_DIRTY;
	if(!(attr&HAL_SPACE_EXEC))f|=PTE_UXN;
	/*
	 * Uncached user pages are managed RAM a device reads without snooping: they are
	 * Normal non-cacheable, as the kernel's view of the same RAM is, so that user code
	 * may access them at any alignment; Device memory would fault those accesses.
	 */
	if(attr&HAL_SPACE_DEVICE)f|=PTE_ATTR(1);else if(attr&HAL_SPACE_NOCACHE)f|=PTE_ATTR(ARM64_ATTR_NORMAL_NC);
	return f;
}
/*
 * Maps managed RAM into a user space.
 *
 * Every entry the map writes was invalid, and no TLB holds a translation
 * that faults, so no translation is dropped: the entries are only made
 * visible to the table walkers before the caller goes on.
 */
int
hal_space_map(
	hal_space_t handle,
	void *vaddr,
	hal_physaddr_t paddr,
	size_t size,
	uint32_t attr)
{
	struct arm64_table_page *detached;
	struct arm64_space *space;
	uint64_t *leaf;
	uintptr_t address;
	uintptr_t offset;
	uintptr_t rollback;
	unsigned unlinked;
	bool enabled;
	int locked;

	/* Requires a user range, a page-aligned range of RAM and some access. */
	address = (uintptr_t)vaddr;
	if (handle == NULL || !valid_user(address, size))
		return HAL_ERR_INVALID;
	if ((paddr & 4095U) != 0 || paddr >= hal_pmem_get_total_size() ||
	    size > hal_pmem_get_total_size() - paddr)
		return HAL_ERR_INVALID;
	if ((attr & (HAL_SPACE_READ | HAL_SPACE_WRITE | HAL_SPACE_EXEC)) == 0)
		return HAL_ERR_INVALID;

	/* Holds the space for the whole change. */
	locked = space_lock_handle(handle, &space, &enabled);
	if (!locked)
		return HAL_ERR_STATE;

	/* Refuses a range of which any page is mapped already. */
	for (offset = 0; offset < size; offset += ARM64_PAGE_SIZE) {
		leaf = walk_leaf(space, address + offset, 0);
		if (leaf != NULL && (*leaf & PTE_VALID) != 0) {
			space_unlock(space, enabled);
			return HAL_ERR_INVALID;
		}
	}

	/* Code in the pages is fetched correctly once they are executable. */
	if (sync_executable(paddr, size, attr))
		arm64_sync_instruction_stream_whole();

	/* Writes a leaf for each page, unwinding them all if a table cannot be made. */
	for (offset = 0; offset < size; offset += ARM64_PAGE_SIZE) {
		leaf = walk_leaf(space, address + offset, 1);
		if (leaf == NULL) {
			/* Clears the leaves written so far. */
			for (rollback = 0; rollback < offset; rollback += ARM64_PAGE_SIZE) {
				leaf = walk_leaf(space, address + rollback, 0);
				if (leaf != NULL)
					*leaf = 0;
			}

			/*
			 * Unlinks the tables left empty, the failed page's own
			 * among them, drops what another CPU of the space may
			 * have cached of the leaves meanwhile, and fails.
			 */
			detached = NULL;
			unlinked = detach_range_tables(space, address,
			    offset + ARM64_PAGE_SIZE, &detached);
			flush_pages_locked(space, address, offset, unlinked != 0);
			free_detached_tables(detached);
			space_unlock(space, enabled);
			return HAL_ERR_NOMEM;
		}
		*leaf = (paddr + offset) | leaf_flags(attr);
	}

	/* Makes the leaves visible to every table walker; none was cached. */
	arm64_publish_tables();
	space_unlock(space, enabled);

	/* Succeeded: the range is mapped. */
	return HAL_OK;
}
int hal_space_prot_query(hal_space_t h,void *v,size_t n,uint32_t attr,uint32_t *flags)
{
	struct arm64_space *s=h;uintptr_t a=(uintptr_t)v,o;uint32_t observed=0;bool enabled;int whole=0;if(!s||!valid_user(a,n)||
	 !(attr&(HAL_SPACE_READ|HAL_SPACE_WRITE|HAL_SPACE_EXEC)))return HAL_ERR_INVALID;
	if(!space_lock_handle(h,&s,&enabled))return HAL_ERR_STATE;
	for(o=0;o<n;o+=4096){uint64_t *l=walk_leaf(s,a+o,0);if(!l||!(*l&PTE_VALID)){space_unlock(s,enabled);return HAL_ERR_INVALID;}}
	/* Use break-before-make for the complete range.  This also covers callers
	 * which change the AttrIndx, not merely the permission bits. */
	for(o=0;o<n;o+=4096){uint64_t *l=walk_leaf(s,a+o,0),old=*l;observed|=HAL_SPACE_PAGE_PRESENT;if(old&PTE_AF)observed|=HAL_SPACE_PAGE_ACCESSED;
		/* This profile has no hardware dirty management.  Any writable
		 * translation is conservatively dirty, including stores made before
		 * the TLB invalidation completes. */
		if((old&PTE_RO)==0)old|=PTE_SW_DIRTY;
		if(old&PTE_SW_DIRTY)observed|=HAL_SPACE_PAGE_DIRTY;
		*l=old&~PTE_VALID;}
	flush_pages_locked(s,a,n,false);
	/* Pages that become executable get their code synchronized first; whole caches once for all. */
	for(o=0;o<n;o+=4096){uint64_t *l=walk_leaf(s,a+o,0);whole|=sync_executable((hal_physaddr_t)(*l&PTE_ADDR),4096,attr);}
	if(whole)arm64_sync_instruction_stream_whole();
	for(o=0;o<n;o+=4096){uint64_t *l=walk_leaf(s,a+o,0),old=*l;*l=(old&PTE_ADDR)|leaf_flags(attr)|(old&PTE_SW_DIRTY);}
	/* The entries were invalid and are dropped from every TLB: only made visible. */
	arm64_publish_tables();
	for(o=0;o<n;o+=4096){uint64_t *l=walk_leaf(s,a+o,0),entry=*l;if(entry&PTE_AF)observed|=HAL_SPACE_PAGE_ACCESSED;if(entry&PTE_SW_DIRTY)observed|=HAL_SPACE_PAGE_DIRTY;}
	if(flags)*flags=observed;
	space_unlock(s,enabled);return HAL_OK;
}
int hal_space_prot(hal_space_t h,void *v,size_t n,uint32_t attr){return hal_space_prot_query(h,v,n,attr,NULL);}
/*
 * Removes a user range's mappings.
 *
 * Only the tables on the range's paths are looked at for emptiness, and the
 * TLBs drop the range's pages alone unless a table went with them.
 */
int
hal_space_unmap(
	hal_space_t handle,
	void *vaddr,
	size_t size)
{
	struct arm64_table_page *detached;
	struct arm64_space *space;
	uint64_t *leaf;
	uintptr_t address;
	uintptr_t offset;
	unsigned unlinked;
	bool enabled;
	int locked;

	/* An empty range is nothing to remove. */
	if (size == 0)
		return HAL_OK;

	/* Requires a user range. */
	address = (uintptr_t)vaddr;
	if (handle == NULL || !valid_user(address, size))
		return HAL_ERR_INVALID;

	/* Holds the space for the whole change. */
	locked = space_lock_handle(handle, &space, &enabled);
	if (!locked)
		return HAL_ERR_STATE;

	/* Clears each leaf. */
	for (offset = 0; offset < size; offset += ARM64_PAGE_SIZE) {
		leaf = walk_leaf(space, address + offset, 0);
		if (leaf != NULL)
			*leaf = 0;
	}

	/* Unlinks the tables that became empty, then drops the stale translations. */
	detached = NULL;
	unlinked = detach_range_tables(space, address, size, &detached);
	flush_pages_locked(space, address, size, unlinked != 0);

	/* Frees the tables once no walker can reach them. */
	free_detached_tables(detached);
	space_unlock(space, enabled);

	/* Succeeded: the range is unmapped. */
	return HAL_OK;
}
int hal_space_query(hal_space_t h,void *v,uint32_t *flags)
{
	struct arm64_space *s=h;uint64_t *l;bool enabled;if(!s||!flags||!valid_user((uintptr_t)v,4096))return HAL_ERR_INVALID;
	if(!space_lock_handle(h,&s,&enabled))return HAL_ERR_STATE;
	l=walk_leaf(s,(uintptr_t)v,0);*flags=l&&(*l&PTE_VALID)?HAL_SPACE_PAGE_PRESENT|HAL_SPACE_PAGE_ACCESSED:0;if(l&&(*l&PTE_SW_DIRTY))*flags|=HAL_SPACE_PAGE_DIRTY;space_unlock(s,enabled);return HAL_OK;
}
int hal_space_clear_flags(hal_space_t h,void *v,uint32_t flags)
{
	struct arm64_space *s=h;uint64_t *l;bool enabled;if(!s||!valid_user((uintptr_t)v,4096)||(flags&~(HAL_SPACE_PAGE_ACCESSED|HAL_SPACE_PAGE_DIRTY)))return HAL_ERR_INVALID;
	if(!space_lock_handle(h,&s,&enabled))return HAL_ERR_STATE;
	l=walk_leaf(s,(uintptr_t)v,0);if(!l||!(*l&PTE_VALID)){space_unlock(s,enabled);return HAL_ERR_INVALID;}
	/* AF is deliberately conservative.  DIRTY can become clean only after
	 * write permission has already been revoked. */
	if((flags&HAL_SPACE_PAGE_DIRTY)&&(*l&PTE_RO))*l&=~PTE_SW_DIRTY;
	flush_pages_locked(s,(uintptr_t)v,4096,false);space_unlock(s,enabled);return HAL_OK;
}
/*
 * Drops the stale translations of a space on every CPU that may hold them.
 */
void
hal_space_flush_tlb(
	hal_space_t handle)
{
	struct arm64_space *space;
	bool enabled;
	int locked;

	/* The kernel's tables need no space lock. */
	if (handle == HAL_SPACE_SYS) {
		enabled = hal_irq_disable();
		flush_locked(handle);
		if (enabled)
			hal_irq_enable();
		return;
	}

	/* A user space is flushed under its lock. */
	locked = space_lock_handle(handle, &space, &enabled);
	if (!locked)
		HAL_FATAL("invalid arm64 space flush");
	flush_locked(space);
	space_unlock(space, enabled);
}

/*
 * Drops the stale translations of a range of a space on every CPU that may
 * hold them; the kernel's tables are flushed whole.
 */
void
hal_space_flush_tlb_range(
	hal_space_t handle,
	void *vaddr,
	size_t size)
{
	struct arm64_space *space;
	uintptr_t first;
	uintptr_t end;
	bool enabled;
	int locked;

	/* An empty range has nothing stale. */
	if (size == 0)
		return;

	/* The kernel's tables, and a range past the user half, go whole. */
	first = (uintptr_t)vaddr & ~(uintptr_t)(ARM64_PAGE_SIZE - 1U);
	end = (uintptr_t)vaddr + size;
	if (handle == HAL_SPACE_SYS || end < first || end > ARM64_USER_LIMIT) {
		hal_space_flush_tlb(handle);
		return;
	}
	end = (end + ARM64_PAGE_SIZE - 1U) & ~(uintptr_t)(ARM64_PAGE_SIZE - 1U);

	/* A user space is flushed under its lock, its pages alone. */
	locked = space_lock_handle(handle, &space, &enabled);
	if (!locked)
		HAL_FATAL("invalid arm64 space flush");
	flush_pages_locked(space, first, end - first, false);
	space_unlock(space, enabled);
}
size_t hal_space_get_page_size(int level){if(level==1)return 4096;if(level==2)return 0x200000;if(level==3)return 0x40000000;return 0;}
void hal_space_get_user_range(uintptr_t *minimum,uintptr_t *limit){if(minimum)*minimum=4096;if(limit)*limit=ARM64_USER_LIMIT;}
/*
 * Reports how many user spaces and page-table pages exist.
 */
void
hal_arm64_space_memory_stats(
	uint32_t *spaces,
	uint32_t *tables)
{
	/* Both counts move atomically. */
	if (spaces != NULL)
		*spaces = __atomic_load_n(&space_count, __ATOMIC_RELAXED);
	if (tables != NULL)
		*tables = __atomic_load_n(&page_table_count, __ATOMIC_RELAXED);
}

/*
 * Maps one device range into the kernel's direct map.
 *
 * arm64 aliases physical space into the kernel half at a fixed offset, so
 * the address the caller receives is always the direct-map alias.  RAM is
 * already mapped there as cacheable memory and is returned as it is.  A
 * device range gets Device-nGnRE, never-execute entries for every 2 MiB
 * block it touches; the boot mapping covers only the peripherals the HAL
 * itself uses, and on a Pi with 4 GiB or more the peripheral hole below
 * 4 GiB starts out mapped as cacheable memory.
 *
 * The level-2 tables of the direct map, one for each gigabyte that holds no
 * RAM, are made on demand and never given back.  include/kern/hal-window.h
 * mirrors this layout, so that the kernel counts the tables of a call;
 * change the two together.  A call that fails links no table: the missing
 * tables are counted and taken first, and linked only when all were taken.
 */
int
hal_space_map_device(
	hal_physaddr_t paddr,
	size_t size,
	uint32_t attr,
	void **vaddr)
{
	hal_physaddr_t spare;
	uint64_t *table;
	uint64_t entry;
	uint64_t first;
	uint64_t end;
	uint64_t block;
	unsigned missing;
	bool ram;
	bool touches_ram;
	bool enabled;
	int given;
	int error;

	/* Requires a destination and a non-empty range the direct map reaches. */
	if (vaddr == NULL || size == 0)
		return HAL_ERR_INVALID;
	if ((uint64_t)paddr >= ARM64_DIRECT_LIMIT)
		return HAL_ERR_INVALID;
	if ((uint64_t)size > ARM64_DIRECT_LIMIT - (uint64_t)paddr)
		return HAL_ERR_INVALID;

	/* Refuses an executable device window and a write-combining one. */
	if ((attr & HAL_SPACE_EXEC) != 0)
		return HAL_ERR_INVALID;
	if ((attr & HAL_SPACE_WC) != 0)
		return HAL_ERR_UNSUPPORTED;

	/* The early console's window of exactly the framebuffer goes to the kernel's console once it prints. */
	given = fb_window_give(paddr, size, attr, vaddr);
	if (given)
		return HAL_OK;

	/* Returns RAM's existing cacheable alias. */
	ram = range_is_ram((uint64_t)paddr, (uint64_t)size);
	if (ram) {
		*vaddr = arm64_phys_to_direct((uintptr_t)paddr);
		return HAL_OK;
	}

	/* Refuses a range that mixes RAM and device space. */
	touches_ram = range_touches_ram((uint64_t)paddr, (uint64_t)size);
	if (touches_ram)
		return HAL_ERR_INVALID;

	/* Counts the tables the range lacks and takes them all before linking any, with interrupts held off. */
	first = (uint64_t)paddr & ~(ARM64_DEVICE_BLOCK_SIZE - 1U);
	end = (uint64_t)paddr + (uint64_t)size;
	enabled = arm64_spin_lock(&kernel_table_lock);
	error = device_tables_missing(first, end, &missing);
	if (error != HAL_OK) {
		arm64_spin_unlock(&kernel_table_lock, enabled);
		return error;
	}
	spare = ARM64_UNCACHED_SPARE_NONE;
	error = uncached_spare_fill(missing, &spare);
	if (error != HAL_OK) {
		arm64_spin_unlock(&kernel_table_lock, enabled);

		/* Reports why the tables could not be made; nothing was linked. */
		return error;
	}

	/* Links the tables of the gigabytes that lacked one, from the pages taken. */
	for (block = first / ARM64_DIRECT_L1_SPAN; block <= (end - 1U) / ARM64_DIRECT_L1_SPAN; block++) {
		if ((system_kernel_l1[block] & PTE_VALID) == 0)
			(void)uncached_spare_link(system_kernel_l1, (unsigned)block, &spare);
	}
	uncached_spare_release(&spare);

	/* Maps every 2 MiB block the range touches. */
	for (block = first; block < end; block += ARM64_DEVICE_BLOCK_SIZE) {
		/* Finds the level-2 table that holds the block. */
		entry = system_kernel_l1[block / ARM64_DIRECT_L1_SPAN];
		table = arm64_phys_to_direct((uintptr_t)(entry & PTE_ADDR));

		/* Points the block at the device. */
		map_one_device_block(table, (unsigned)((block % ARM64_DIRECT_L1_SPAN) / ARM64_DEVICE_BLOCK_SIZE), block);
	}

	/* Makes the new entries visible to the table walker and drops stale ones. */
	arm64_flush_tlb();
	arm64_spin_unlock(&kernel_table_lock, enabled);

	/* Succeeded: the device is reachable at its direct-map alias. */
	*vaddr = arm64_phys_to_direct((uintptr_t)paddr);
	return HAL_OK;
}

/*
 * Maps managed RAM a second time, uncached, for a device that does not snoop.
 *
 * The view lives in its own level-0 entry of the system half, so making it
 * never touches a live translation.  The direct map's cached lines of the
 * range are written back and discarded first.
 *
 * The view takes the lowest free place of the window's arena, so the address
 * of a view that was removed is used again.  Every table the view needs is
 * taken before any is linked, so a map that fails leaves no table behind.
 */
int
hal_pmem_map_uncached(
	hal_physaddr_t paddr,
	size_t size,
	void **vaddr)
{
	uint64_t *level3;
	uint64_t start;
	uint64_t pages;
	uint64_t done;
	uint64_t chunk;
	uint64_t first_chunk;
	uint64_t last_chunk;
	hal_physaddr_t spare;
	unsigned first_page;
	unsigned index;
	unsigned missing;
	bool ram;
	bool enabled;
	int error;

	/* Requires a destination and a page-aligned, non-empty range. */
	if (vaddr == NULL || size == 0)
		return HAL_ERR_INVALID;
	if (((uint64_t)paddr & (ARM64_PAGE_SIZE - 1U)) != 0)
		return HAL_ERR_INVALID;
	if (((uint64_t)size & (ARM64_PAGE_SIZE - 1U)) != 0)
		return HAL_ERR_INVALID;

	/* Refuses anything but RAM. */
	ram = range_is_ram((uint64_t)paddr, (uint64_t)size);
	if (!ram)
		return HAL_ERR_INVALID;

	/* Reports a view larger than the whole arena. */
	if ((uint64_t)size > ARM64_UNCACHED_ARENA_SIZE)
		return HAL_ERR_NOMEM;

	/* Writes back and drops the direct map's lines before they could shadow the view. */
	hal_dcache_invalidate_range((uintptr_t)arm64_phys_to_direct((uintptr_t)paddr), size);

	/* Takes a place for the view from the arena. */
	pages = (uint64_t)size / ARM64_PAGE_SIZE;
	enabled = arm64_spin_lock(&kernel_table_lock);
	error = uncached_place(pages, &first_chunk, &first_page);
	if (error != HAL_OK) {
		arm64_spin_unlock(&kernel_table_lock, enabled);

		/* Reports an arena that is used up. */
		return error;
	}

	/* Counts the tables the place lacks and takes them all before linking any. */
	last_chunk = first_chunk + ((uint64_t)first_page + pages - 1U) / ARM64_UNCACHED_CHUNK_PAGES;
	missing = uncached_tables_missing(first_chunk, last_chunk);
	spare = ARM64_UNCACHED_SPARE_NONE;
	error = uncached_spare_fill(missing, &spare);
	if (error != HAL_OK) {
		arm64_spin_unlock(&kernel_table_lock, enabled);

		/* Reports why the view could not be made; nothing was linked. */
		return error;
	}

	/* Links the tables of every chunk the view touches, from the ones taken. */
	for (chunk = first_chunk; chunk <= last_chunk; chunk++)
		uncached_chunk_table_make(chunk, &spare);
	uncached_spare_release(&spare);

	/* Maps each page as Normal non-cacheable, never executable. */
	done = 0;
	for (chunk = first_chunk; chunk <= last_chunk; chunk++) {
		level3 = uncached_chunk_table(chunk);
		index = (chunk == first_chunk) ? first_page : 0;
		for (; index < ARM64_UNCACHED_CHUNK_PAGES && done < pages; index++) {
			/* Points the page at the RAM. */
			level3[index] = ((uint64_t)paddr + done * ARM64_PAGE_SIZE) | PAGE_FLAGS | PTE_ATTR(ARM64_ATTR_NORMAL_NC) | PTE_PXN | PTE_UXN;
			done++;
		}
	}

	/* Publishes the entries to the walker. */
	arm64_flush_tlb();

	/* Takes the pages: the chunks the view reaches are in use now. */
	while (uncached_top <= last_chunk) {
		uncached_room[uncached_top] = ARM64_UNCACHED_CHUNK_PAGES;
		uncached_top++;
	}
	uncached_rooms_refresh(first_chunk, last_chunk);
	arm64_spin_unlock(&kernel_table_lock, enabled);

	/* Succeeded: the RAM is reachable uncached at the view. */
	start = ARM64_UNCACHED_BASE + first_chunk * ARM64_UNCACHED_CHUNK_SIZE + (uint64_t)first_page * ARM64_PAGE_SIZE;
	*vaddr = (void *)(uintptr_t)start;
	return HAL_OK;
}

/*
 * Removes an uncached view made by hal_pmem_map_uncached().
 *
 * The direct map's lines of the range are discarded afterwards, so a line a
 * speculative read brought in while the view existed is not read later.
 * The pages are free for a later view only after every CPU has dropped its
 * translations of them.
 */
int
hal_pmem_unmap_uncached(
	void *vaddr,
	size_t size)
{
	uint64_t *leaf;
	uint64_t start;
	uint64_t offset;
	uint64_t physical;
	uint64_t run_start;
	uint64_t run_size;
	bool enabled;
	int error;

	/* Requires a page-aligned range inside the arena. */
	start = (uint64_t)(uintptr_t)vaddr;
	if (size == 0)
		return HAL_ERR_INVALID;
	if ((start & (ARM64_PAGE_SIZE - 1U)) != 0 || ((uint64_t)size & (ARM64_PAGE_SIZE - 1U)) != 0)
		return HAL_ERR_INVALID;
	if (start < ARM64_UNCACHED_BASE || start - ARM64_UNCACHED_BASE >= ARM64_UNCACHED_ARENA_SIZE)
		return HAL_ERR_INVALID;
	if ((uint64_t)size > ARM64_UNCACHED_ARENA_SIZE - (start - ARM64_UNCACHED_BASE))
		return HAL_ERR_INVALID;

	/* Refuses a hole in the view before any page is unmapped. */
	enabled = arm64_spin_lock(&kernel_table_lock);
	for (offset = 0; offset < (uint64_t)size; offset += ARM64_PAGE_SIZE) {
		error = uncached_leaf(start + offset, &leaf);
		if (error != HAL_OK || (*leaf & PTE_VALID) == 0) {
			arm64_spin_unlock(&kernel_table_lock, enabled);

			/* Reports the hole in the view. */
			return HAL_ERR_INVALID;
		}
	}

	/*
	 * Unmaps every page and drops the direct map's lines of it, one
	 * physically contiguous run at a time, then drops the translations
	 * once: a whole TLB flush per page made freeing a large GPU buffer
	 * take tens of milliseconds (ws141-p013, 2026-10-12).  The view is
	 * Normal non-cacheable, so its stale translations until the flush
	 * allocate no line that the invalidation could miss.
	 */
	run_start = 0;
	run_size = 0;
	for (offset = 0; offset < (uint64_t)size; offset += ARM64_PAGE_SIZE) {
		(void)uncached_leaf(start + offset, &leaf);
		physical = *leaf & PTE_ADDR;
		*leaf = 0;
		if (run_size != 0 && physical == run_start + run_size) {
			run_size += ARM64_PAGE_SIZE;
			continue;
		}
		if (run_size != 0)
			hal_dcache_invalidate_range((uintptr_t)arm64_phys_to_direct((uintptr_t)run_start), (size_t)run_size);
		run_start = physical;
		run_size = ARM64_PAGE_SIZE;
	}
	hal_dcache_invalidate_range((uintptr_t)arm64_phys_to_direct((uintptr_t)run_start), (size_t)run_size);
	arm64_flush_tlb();

	/* Frees the pages for a later view, now that no CPU holds a translation of them. */
	uncached_rooms_refresh((start - ARM64_UNCACHED_BASE) / ARM64_UNCACHED_CHUNK_SIZE,
	    (start - ARM64_UNCACHED_BASE + (uint64_t)size - 1U) / ARM64_UNCACHED_CHUNK_SIZE);

	/* Lets interrupts in again. */
	arm64_spin_unlock(&kernel_table_lock, enabled);

	/* Succeeded: the RAM is reachable through the direct map only. */
	return HAL_OK;
}

/*
 * Allocates and maps one kernel stack in the kernel stack window.
 *
 * *bottom receives the lowest byte of the ARM64_STACK_SIZE bytes of the
 * stack; the guard below it is never mapped.  The pages of the stack are
 * allocated one at a time, so physical memory too fragmented to give a
 * run of their number still gives a stack.  The stack's contents are left
 * as they were.
 */
int
arm64_stack_map(
	void **bottom)
{
	uint64_t *table;
	unsigned slot;
	int cached;
	int error;

	/* Takes a stack a destroyed task left mapped, which needs no page and no invalidation. */
	cached = stack_cache_take(&slot);
	if (cached) {
		*bottom = stack_slot_bottom(slot);
		return HAL_OK;
	}

	/* Claims a free slot and the level-3 table that maps it. */
	error = stack_slot_claim(&slot, &table);
	if (error != HAL_OK)
		return error;

	/* Gives the slot its pages. */
	error = stack_slot_fill(slot, table);

	/* On a shortage, frees the pages of released stacks and tries once more. */
	if (error == HAL_ERR_NOMEM) {
		stack_retire_drain();
		error = stack_slot_fill(slot, table);
	}

	/* Gives the slot back when no pages could be had. */
	if (error != HAL_OK) {
		stack_slot_release(slot);
		return error;
	}

	/* Succeeded: the caller owns the stack until arm64_stack_unmap(). */
	*bottom = stack_slot_bottom(slot);
	return HAL_OK;
}

/*
 * Releases a kernel stack made by arm64_stack_map().
 *
 * No CPU may run on the stack any more.  The stack is kept mapped for a
 * later task while the cache has room; otherwise its entries are made
 * invalid, and its pages are freed only after one broadcast TLB
 * invalidation that covers a batch of released stacks, so no CPU can reach
 * a freed page through a stale translation.
 */
void
arm64_stack_unmap(
	void *bottom)
{
	uint64_t *table;
	uintptr_t offset;
	unsigned slot;
	unsigned first;
	unsigned index;
	int full;
	bool enabled;

	/* Refuses an address that is not the bottom of a stack in the window. */
	offset = (uintptr_t)bottom - (uintptr_t)ARM64_STACK_WINDOW_BASE;
	if ((uintptr_t)bottom < (uintptr_t)ARM64_STACK_WINDOW_BASE ||
	    offset >= ARM64_STACK_WINDOW_SIZE ||
	    offset % ARM64_STACK_SLOT_SIZE != ARM64_STACK_SINK_SIZE + ARM64_STACK_GUARD_SIZE)
		HAL_FATAL("arm64 kernel stack release outside the stack window");

	/* Resolves the slot and its level-3 table, which exists while the stack does. */
	slot = (unsigned)(offset / ARM64_STACK_SLOT_SIZE);
	first = stack_slot_first_page(slot);
	enabled = arm64_spin_lock(&stack_lock);
	(void)stack_leaf_table(slot, false, &table);
	arm64_spin_unlock(&stack_lock, enabled);
	if (table == NULL)
		HAL_FATAL("arm64 kernel stack release without a table");

	/* Keeps the stack, or queues it, once the retired batch has room. */
	full = 0;
	for (;;) {
		enabled = arm64_spin_lock(&stack_lock);

		/* Keeps the stack mapped for the next task while the cache has room. */
		if (stack_cache_count < ARM64_STACK_CACHE_MAX) {
			stack_cache[stack_cache_count] = slot;
			stack_cache_count++;
			arm64_spin_unlock(&stack_lock, enabled);
			return;
		}

		/* Leaves the loop to queue the stack once the batch has room. */
		if (stack_retired_count < ARM64_STACK_RETIRE_BATCH)
			break;

		/* A full batch is drained first, by whichever releaser finds it full. */
		arm64_spin_unlock(&stack_lock, enabled);
		stack_retire_drain();
	}

	/*
	 * Clears the valid bit of each stack page and keeps its physical
	 * address in the entry, where the drain finds the page to free once
	 * no CPU can hold a translation of it.
	 */
	for (index = 0; index < ARM64_STACK_PAGES; index++)
		table[first + index] &= ~PTE_VALID;

	/* Queues the slot for the next drain. */
	stack_retired[stack_retired_count] = slot;
	stack_retired_count++;

	/* The stack that fills the batch is the one whose releaser drains it. */
	if (stack_retired_count == ARM64_STACK_RETIRE_BATCH)
		full = 1;

	arm64_spin_unlock(&stack_lock, enabled);

	/* Gives a full batch's pages back after one invalidation for all of them. */
	if (full)
		stack_retire_drain();
}

/*
 * Reports whether an address lies in the unmapped guard of a kernel stack
 * slot, where a kernel stack that has grown past its bottom faults.
 */
int
arm64_stack_guard_contains(
	uintptr_t address)
{
	uintptr_t offset;
	uintptr_t inside;

	/* An address outside the stack window is no stack's guard. */
	if (address < (uintptr_t)ARM64_STACK_WINDOW_BASE)
		return 0;

	offset = address - (uintptr_t)ARM64_STACK_WINDOW_BASE;
	if (offset >= ARM64_STACK_WINDOW_SIZE)
		return 0;

	/* The sink lies below the guard, and the stack above it. */
	inside = offset % ARM64_STACK_SLOT_SIZE;
	if (inside < ARM64_STACK_SINK_SIZE)
		return 0;
	if (inside >= ARM64_STACK_SINK_SIZE + ARM64_STACK_GUARD_SIZE)
		return 0;

	/* Succeeded: the address is in the guard below a stack. */
	return 1;
}

/*
 * Releases a caller's use of the shared direct device mapping.
 *
 * Device blocks are permanent kernel aliases shared by boot code and drivers.
 * Removing a whole block for one caller would revoke other live peripherals.
 */
int
hal_space_unmap_device(
	void *vaddr,
	size_t size)
{
	uint64_t address;
	uint64_t physical;
	int matched;
	int error;

	/* The early console's window, given to the kernel's console, goes. */
	error = fb_window_remove(vaddr, size, &matched);
	if (matched) {
		if (error != HAL_OK)
			return error;

		/* Succeeded: no CPU keeps a translation of the framebuffer through the window. */
		return HAL_OK;
	}

	/* Requires a nonempty range in the device mapping's direct window. */
	address = (uint64_t)(uintptr_t)vaddr;
	if (size == 0 || address < ARM64_DIRECT_BASE)
		return HAL_ERR_INVALID;

	/* Excludes uncached RAM views and ranges extending beyond the direct map. */
	physical = address - ARM64_DIRECT_BASE;
	if (physical >= ARM64_DIRECT_LIMIT)
		return HAL_ERR_INVALID;

	/* Checks the length without wrapping the address at the window's end. */
	if ((uint64_t)size > ARM64_DIRECT_LIMIT - physical)
		return HAL_ERR_INVALID;

	/* Succeeded: this caller has released its handle; shared aliases remain. */
	return HAL_OK;
}

/*
 * Builds the early console's window of the framebuffer into the kernel's
 * tables before they are switched to.
 *
 * The window is the same memory type the direct map gives the framebuffer,
 * so that no page is mapped with two types: cached for a framebuffer in
 * RAM, as the direct map holds all RAM, and Device-nGnRE for one outside
 * RAM, as hal_space_map_device() gives device memory, with the direct
 * map's blocks of it made device blocks too.  A framebuffer the window
 * cannot reach is left out: the early console keeps painting it through
 * the direct map, and it is never given.
 */
static void
fb_window_build(
	void)
{
	uint64_t physical;
	uint64_t size;
	uint64_t aligned;
	uint64_t end;
	uint64_t flags;
	bool ram;
	int present;

	/* Nothing to hold without a framebuffer. */
	fb_window.state = ARM64_FB_WINDOW_NONE;
	present = arm64_framebuffer_extent(&physical, &size);
	if (!present)
		return;

	/* Refuses a framebuffer that wraps or that one gigabyte of window does not hold. */
	if (physical + size < physical)
		return;
	aligned = physical & ~(ARM64_DEVICE_BLOCK_SIZE - 1U);
	end = (physical + size + ARM64_PAGE_SIZE - 1U) & ~((uint64_t)ARM64_PAGE_SIZE - 1U);
	if (end - aligned > ARM64_FB_WINDOW_SPAN)
		return;

	/* The direct map's memory type for the framebuffer. */
	ram = range_is_ram(physical, size);
	if (ram) {
		/* RAM: cached, inner shareable like the direct map. */
		flags = PTE_ATTR(0) | PTE_PXN | PTE_UXN;
	} else {
		/*
		 * Device memory: the boot tables' cached lines of it go first, then
		 * the direct map's blocks of it become device blocks.
		 */
		hal_dcache_invalidate_range((uintptr_t)arm64_phys_to_direct((uintptr_t)physical), (size_t)size);
		fb_window_device_direct(physical, size);
		flags = PTE_ATTR(1) | PTE_PXN | PTE_UXN;
	}

	/* Maps the framebuffer's pages into the window. */
	fb_window_fill(physical, size, flags);

	/* The early console holds it, and paints through it until the kernel prints. */
	fb_window.physical = physical;
	fb_window.size = size;
	fb_window.address = (uintptr_t)(ARM64_FB_WINDOW_BASE + (physical - aligned));
	fb_window.cached = 0;
	if (ram)
		fb_window.cached = 1;
	fb_window.state = ARM64_FB_WINDOW_HELD;
}

/*
 * Makes the direct map's 2 MiB blocks of a framebuffer outside RAM device
 * blocks, in the tables being built.  Only blocks of the two split
 * gigabytes are made so, and only those that hold no RAM; another block
 * keeps its mapping (a gigabyte block of RAM is not split).
 */
static void
fb_window_device_direct(
	uint64_t physical,
	uint64_t size)
{
	uint64_t *table;
	uint64_t block;
	uint64_t end;
	unsigned l1_index;
	unsigned l2_index;
	bool touches;

	/* Each 2 MiB block the framebuffer touches. */
	end = physical + size;
	for (block = physical & ~(ARM64_DEVICE_BLOCK_SIZE - 1U); block < end; block += ARM64_DEVICE_BLOCK_SIZE) {
		/* Only the first gigabyte and the 3--4 GiB one are split into blocks. */
		l1_index = (unsigned)(block / ARM64_DIRECT_L1_SPAN);
		l2_index = (unsigned)((block % ARM64_DIRECT_L1_SPAN) / ARM64_DEVICE_BLOCK_SIZE);
		if (l1_index == 0U) {
			table = system_kernel_l2_low;
		} else if (l1_index == 3U) {
			table = system_kernel_l2_high;
		} else {
			continue;
		}

		/* A block left unmapped stays so, and one that holds RAM stays cached. */
		if ((table[l2_index] & PTE_VALID) == 0)
			continue;
		touches = range_touches_ram(block, ARM64_DEVICE_BLOCK_SIZE);
		if (touches)
			continue;

		/* The tables are not in use yet: the entry changes without a break. */
		table[l2_index] = block | BLOCK_FLAGS | PTE_ATTR(1) | PTE_PXN | PTE_UXN;
	}
}

/*
 * Writes the window's entries for a framebuffer: a 2 MiB block entry where
 * the framebuffer's pages fill the block, and a level-3 table of only its
 * pages at either end where they do not.
 */
static void
fb_window_fill(
	uint64_t physical,
	uint64_t size,
	uint64_t flags)
{
	uint64_t *table;
	uint64_t aligned;
	uint64_t first;
	uint64_t end;
	uint64_t block;
	uint64_t page;
	uint64_t stop;
	unsigned edge;
	unsigned index;

	/* Links the window's level-1 and level-2 tables under its level-0 entry. */
	system_kernel_l0[ARM64_FB_WINDOW_L0_INDEX] = table_desc(fb_window_l1);
	fb_window_l1[0] = table_desc(fb_window_l2);

	/* The framebuffer's first and past-the-end pages, and the block the window starts at. */
	first = physical & ~((uint64_t)ARM64_PAGE_SIZE - 1U);
	end = (physical + size + ARM64_PAGE_SIZE - 1U) & ~((uint64_t)ARM64_PAGE_SIZE - 1U);
	aligned = physical & ~(ARM64_DEVICE_BLOCK_SIZE - 1U);

	/* Each block the framebuffer touches, at most two of them partly. */
	edge = 0;
	for (block = aligned; block < end; block += ARM64_DEVICE_BLOCK_SIZE) {
		index = (unsigned)((block - aligned) / ARM64_DEVICE_BLOCK_SIZE);

		/* A block the framebuffer fills is one entry. */
		if (first <= block && end - block >= ARM64_DEVICE_BLOCK_SIZE) {
			fb_window_l2[index] = block | BLOCK_FLAGS | flags;
			continue;
		}

		/* A block it fills partly gets an edge table with its pages alone. */
		table = fb_window_l3[edge];
		edge++;
		page = block;
		if (page < first)
			page = first;
		stop = block + ARM64_DEVICE_BLOCK_SIZE;
		if (stop > end)
			stop = end;

		/* Maps each page of the framebuffer inside this block. */
		for (; page < stop; page += ARM64_PAGE_SIZE)
			table[(page - block) / ARM64_PAGE_SIZE] = page | PAGE_FLAGS | flags;
		fb_window_l2[index] = table_desc(table);
	}
}

/*
 * Gives the early console's window to the kernel's console: the first
 * mapping request of exactly the framebuffer (its physical base and size,
 * uncached and writable) once the kernel prints through kernel_putc, when
 * the early console paints no more.  Returns 1 with address set, or 0 for
 * every other request.
 */
static int
fb_window_give(
	hal_physaddr_t physical,
	size_t size,
	uint32_t attr,
	void **address)
{
	void (*printer)(int);
	bool enabled;
	int given;

	/* Only the uncached writable mapping a console asks for. */
	if (attr != (HAL_SPACE_READ | HAL_SPACE_WRITE | HAL_SPACE_NOCACHE))
		return 0;

	/* Only once the kernel prints, so that the early console no longer paints. */
	printer = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);
	if (printer == NULL)
		return 0;

	/* Gives only the framebuffer itself, exactly, while the early console holds it. */
	enabled = arm64_spin_lock(&kernel_table_lock);

	given = 0;
	if (fb_window.state == ARM64_FB_WINDOW_HELD &&
	    fb_window.physical == (uint64_t)physical &&
	    fb_window.size == (uint64_t)size) {
		/* GIVEN: the one holder's release removes it; no other request gets it. */
		fb_window.state = ARM64_FB_WINDOW_GIVEN;
		*address = (void *)fb_window.address;
		given = 1;
	}

	arm64_spin_unlock(&kernel_table_lock, enabled);

	/* Reports whether the request took the window. */
	return given;
}

/*
 * Removes the early console's window once it was given and its holder
 * releases it (address and size as given): the early console gives the
 * framebuffer up, the window's level-0 entry goes, and every CPU drops
 * every translation of it.  matched says whether the release was of the
 * window.
 */
static int
fb_window_remove(
	void *address,
	size_t size,
	int *matched)
{
	bool enabled;

	/* Takes only a release of the window as it was given. */
	enabled = arm64_spin_lock(&kernel_table_lock);

	*matched = 0;
	if (fb_window.state != ARM64_FB_WINDOW_GIVEN ||
	    fb_window.address != (uintptr_t)address ||
	    fb_window.size != (uint64_t)size) {
		arm64_spin_unlock(&kernel_table_lock, enabled);
		return HAL_OK;
	}

	/* REMOVED: the window is the remover's alone from here. */
	*matched = 1;
	fb_window.state = ARM64_FB_WINDOW_REMOVED;

	arm64_spin_unlock(&kernel_table_lock, enabled);

	/* The early console gives the framebuffer up first. */
	arm64_cons_framebuffer_release();

	/* Unlinks the window, then every CPU drops its translations. */
	enabled = arm64_spin_lock(&kernel_table_lock);

	__atomic_store_n(&system_kernel_l0[ARM64_FB_WINDOW_L0_INDEX], 0U, __ATOMIC_RELEASE);
	arm64_flush_tlb();

	arm64_spin_unlock(&kernel_table_lock, enabled);

	/* Succeeded: the window is gone. */
	return HAL_OK;
}

/* Reports whether a physical range overlaps any RAM the firmware described. */
static bool
range_touches_ram(
	uint64_t physical,
	uint64_t size)
{
	const struct arm64_fdt_info *info;
	uint64_t ram_end;
	uint64_t end;
	unsigned i;

	/* Compares the range with every memory range of the firmware's tree. */
	info = arm64_boot_info();
	end = physical + size;
	for (i = 0; i < info->memory_count; i++) {
		/* Skips a memory range that ends before the range starts. */
		ram_end = info->memory[i].base + info->memory[i].size;
		if (ram_end <= physical)
			continue;

		/* Skips a memory range that starts after the range ends. */
		if (info->memory[i].base >= end)
			continue;

		/* Reports the overlap. */
		return true;
	}

	/* Reports a range entirely outside RAM. */
	return false;
}

/* Reports whether a physical range lies entirely inside one RAM range. */
static bool
range_is_ram(
	uint64_t physical,
	uint64_t size)
{
	const struct arm64_fdt_info *info;
	uint64_t ram_end;
	unsigned i;

	/* Looks for a memory range of the firmware's tree that holds it all. */
	info = arm64_boot_info();
	for (i = 0; i < info->memory_count; i++) {
		/* Skips a memory range that starts after the range. */
		if (info->memory[i].base > physical)
			continue;

		/* Skips a bank below this address before subtracting its end. */
		ram_end = info->memory[i].base + info->memory[i].size;
		if (physical >= ram_end)
			continue;

		/* Skips a bank that contains the start but not the entire range. */
		if (ram_end - physical < size)
			continue;

		/* Reports the memory range that holds it. */
		return true;
	}

	/* Reports a range that is not wholly RAM. */
	return false;
}

/*
 * Counts the level-2 tables of the direct map a device range lacks.
 *
 * A level-1 entry that is empty lies beyond RAM and needs a fresh table.  An
 * entry that maps a whole gigabyte of RAM as one block cannot hold a device,
 * and the range is refused.  include/kern/hal-window.h mirrors this layout
 * (one table for each gigabyte of the direct map), so that the kernel counts
 * the tables of a call; change the two together.
 *
 * Input: first and end, the range rounded to its 2 MiB blocks.
 * Output: *missing is the number of gigabytes whose table must be made.
 * Precondition: kernel_table_lock is held.
 * Errors: HAL_ERR_INVALID for a gigabyte of RAM held as one block.
 */
static int
device_tables_missing(
	uint64_t first,
	uint64_t end,
	unsigned *missing)
{
	uint64_t entry;
	uint64_t index;
	uint64_t last;

	/* Looks at every gigabyte the range touches. */
	*missing = 0;
	last = (end - 1U) / ARM64_DIRECT_L1_SPAN;
	for (index = first / ARM64_DIRECT_L1_SPAN; index <= last; index++) {
		entry = system_kernel_l1[index];
		if ((entry & (PTE_VALID | PTE_TABLE)) == (PTE_VALID | PTE_TABLE))
			continue;

		/* Refuses to split a gigabyte block of RAM. */
		if ((entry & PTE_VALID) != 0)
			return HAL_ERR_INVALID;

		/* An empty entry needs one table. */
		(*missing)++;
	}

	/* Succeeded: the count of tables to make. */
	return HAL_OK;
}

/*
 * Makes one level-2 entry a Device-nGnRE block for the given physical block.
 *
 * An entry that already maps the block that way is left alone.  An entry
 * that maps anything else is broken before it is remade, as the
 * architecture requires when attributes change.
 */
static void
map_one_device_block(
	uint64_t *table,
	unsigned l2_index,
	uint64_t physical)
{
	uint64_t wanted;

	/* Keeps a block that is already the wanted device mapping. */
	wanted = physical | BLOCK_FLAGS | PTE_ATTR(1) | PTE_PXN | PTE_UXN;
	if (table[l2_index] == wanted)
		return;

	/* Breaks a valid entry and drops its translation before remaking it. */
	if ((table[l2_index] & PTE_VALID) != 0) {
		table[l2_index] = 0;
		arm64_flush_tlb();
	}

	/* Makes the block a device mapping. */
	table[l2_index] = wanted;
}

/*
 * Finds the level-3 entry of one page of the uncached window.
 *
 * Fails when the page is outside the arena or its table does not exist.
 *
 * The kernel's include/kern/hal-window.h copies how the window's tables are
 * made (the levels at bits 21, 30 and 39, and that a table once made stays
 * and is used again).  Change the two together.
 */
static int
uncached_leaf(
	uint64_t address,
	uint64_t **leaf)
{
	uint64_t *level3;
	uint64_t chunk;

	/* Finds the page's table, which only exists for a chunk that has held a view. */
	chunk = (address - ARM64_UNCACHED_BASE) / ARM64_UNCACHED_CHUNK_SIZE;
	if (address < ARM64_UNCACHED_BASE || chunk >= ARM64_UNCACHED_CHUNKS)
		return HAL_ERR_INVALID;
	level3 = uncached_chunk_table(chunk);
	if (level3 == NULL)
		return HAL_ERR_INVALID;

	/* Succeeded: the page's entry in its level-3 table. */
	*leaf = &level3[(address >> 12) & 511U];
	return HAL_OK;
}

/*
 * Finds the table one entry points at, creating it when asked.
 *
 * A new table is cleared before it is linked, so no stale entry is ever
 * visible to the walker.
 *
 * The kernel's include/kern/hal-window.h copies how these tables are made;
 * change the two together.
 */
static int
uncached_table(
	uint64_t *table,
	unsigned index,
	bool create,
	uint64_t **next)
{
	hal_physaddr_t memory;
	int error;

	/* Uses the table the entry already points at. */
	if ((table[index] & (PTE_VALID | PTE_TABLE)) == (PTE_VALID | PTE_TABLE)) {
		*next = arm64_phys_to_direct((uintptr_t)(table[index] & PTE_ADDR));
		return HAL_OK;
	}

	/* Refuses an entry that is a block, or a missing one without create. */
	if ((table[index] & PTE_VALID) != 0 || !create)
		return HAL_ERR_INVALID;

	/* Allocates the table. */
	error = alloc_page(&memory);
	if (error != HAL_OK)
		return HAL_ERR_NOMEM;

	/* Succeeded: the caller continues into the new table. */
	*next = uncached_table_install(table, index, memory);
	return HAL_OK;
}

/*
 * Clears a page for use as a table and links it at one entry.
 *
 * The entry was invalid, so nothing stale can be cached.
 */
static uint64_t *
uncached_table_install(
	uint64_t *table,
	unsigned index,
	hal_physaddr_t memory)
{
	uint64_t *fresh;

	/* Clears it so every entry starts invalid. */
	fresh = arm64_phys_to_direct((uintptr_t)memory);
	hal_memset(fresh, 0, ARM64_PAGE_SIZE);
	(void)__atomic_fetch_add(&page_table_count, 1U, __ATOMIC_RELAXED);

	/* Links it. */
	table[index] = (uint64_t)memory | PTE_VALID | PTE_TABLE;

	/* Succeeded: the new table. */
	return fresh;
}

/*
 * Finds the table one entry of a window table points at, or NULL if there is none.
 *
 * A block in the window's tables is never made, so one stops the boot.
 */
static uint64_t *
uncached_table_lookup(
	uint64_t *table,
	unsigned index)
{
	/* Reports an entry that points at nothing. */
	if ((table[index] & PTE_VALID) == 0)
		return NULL;

	/* Stops at a block, which the window never holds. */
	if ((table[index] & PTE_TABLE) == 0)
		HAL_FATAL("arm64 uncached window holds a block");

	/* Succeeded: the table the entry points at. */
	return arm64_phys_to_direct((uintptr_t)(table[index] & PTE_ADDR));
}

/*
 * Finds the level-3 table of one chunk of the arena, or NULL if the chunk never held a view.
 *
 * The kernel's include/kern/hal-window.h copies how the window's tables are
 * laid out; change the two together.
 */
static uint64_t *
uncached_chunk_table(
	uint64_t chunk)
{
	uint64_t *level1;
	uint64_t *level2;
	uint64_t address;

	/* Walks from the window's level-0 entry down to the chunk's table. */
	address = ARM64_UNCACHED_BASE + chunk * ARM64_UNCACHED_CHUNK_SIZE;
	level1 = uncached_table_lookup(system_kernel_l0, ARM64_UNCACHED_L0_INDEX);
	if (level1 == NULL)
		return NULL;

	/* Descends to the gigabyte's table. */
	level2 = uncached_table_lookup(level1, (unsigned)((address >> 30) & 511U));
	if (level2 == NULL)
		return NULL;

	/* Succeeded: the chunk's level-3 table, if it has one. */
	return uncached_table_lookup(level2, (unsigned)((address >> 21) & 511U));
}

/* Counts the tables the chunks of a range lack, from the window's level-1 table down. */
static unsigned
uncached_tables_missing(
	uint64_t first_chunk,
	uint64_t last_chunk)
{
	uint64_t *level1;
	uint64_t *level2;
	uint64_t *level3;
	uint64_t chunk;
	uint64_t address;
	unsigned missing;
	unsigned gigabyte;
	bool new_gigabyte;

	/* Counts the level-1 table, if the window has none yet. */
	missing = 0;
	level1 = uncached_table_lookup(system_kernel_l0, ARM64_UNCACHED_L0_INDEX);
	if (level1 == NULL)
		missing++;

	/* Counts each gigabyte's level-2 table once, and each chunk's level-3 table. */
	level2 = NULL;
	gigabyte = 0;
	new_gigabyte = true;
	for (chunk = first_chunk; chunk <= last_chunk; chunk++) {
		address = ARM64_UNCACHED_BASE + chunk * ARM64_UNCACHED_CHUNK_SIZE;
		if (!new_gigabyte && gigabyte != (unsigned)((address >> 30) & 511U))
			new_gigabyte = true;
		if (new_gigabyte) {
			gigabyte = (unsigned)((address >> 30) & 511U);
			level2 = NULL;
			if (level1 != NULL)
				level2 = uncached_table_lookup(level1, gigabyte);
			if (level2 == NULL)
				missing++;
			new_gigabyte = false;
		}
		level3 = NULL;
		if (level2 != NULL)
			level3 = uncached_table_lookup(level2, (unsigned)((address >> 21) & 511U));
		if (level3 == NULL)
			missing++;
	}

	/* Succeeded: how many tables the range needs made. */
	return missing;
}

/*
 * Takes pages for tables ahead of a map and lists them through their first words.
 *
 * Takes all of them or none: a shortage gives back what was taken.
 */
static int
uncached_spare_fill(
	unsigned count,
	hal_physaddr_t *spare)
{
	hal_physaddr_t memory;
	uint64_t *page;
	unsigned taken;
	int error;

	/* Takes each page and puts it at the head of the list. */
	for (taken = 0; taken < count; taken++) {
		error = alloc_page(&memory);
		if (error != HAL_OK) {
			/* Gives back the pages taken before the shortage. */
			uncached_spare_release(spare);

			/* Reports why the page could not be taken. */
			return error;
		}
		page = arm64_phys_to_direct((uintptr_t)memory);
		page[0] = (uint64_t)*spare;
		*spare = memory;
	}

	/* Succeeded: the list holds every page asked for. */
	return HAL_OK;
}

/* Gives back the pages of a list of taken pages that no table used. */
static void
uncached_spare_release(
	hal_physaddr_t *spare)
{
	hal_physaddr_t memory;
	uint64_t *page;

	/* Frees each page of the list. */
	while (*spare != ARM64_UNCACHED_SPARE_NONE) {
		memory = *spare;
		page = arm64_phys_to_direct((uintptr_t)memory);
		*spare = (hal_physaddr_t)page[0];
		if (hal_pmem_free(&memory, ARM64_PAGE_SIZE) != HAL_OK)
			HAL_FATAL("arm64 uncached window table page free failed");
	}
}

/* Links the next page of a list of taken pages as the table of one entry, and returns it. */
static uint64_t *
uncached_spare_link(
	uint64_t *table,
	unsigned index,
	hal_physaddr_t *spare)
{
	hal_physaddr_t memory;
	uint64_t *page;

	/* Stops if the count of missing tables was short. */
	if (*spare == ARM64_UNCACHED_SPARE_NONE)
		HAL_FATAL("arm64 uncached window ran out of table pages");

	/* Takes the head of the list. */
	memory = *spare;
	page = arm64_phys_to_direct((uintptr_t)memory);
	*spare = (hal_physaddr_t)page[0];

	/* Succeeded: the page is cleared and linked as the table. */
	return uncached_table_install(table, index, memory);
}

/* Makes the tables down to one chunk's level-3 table from a list of taken pages, where they are missing. */
static void
uncached_chunk_table_make(
	uint64_t chunk,
	hal_physaddr_t *spare)
{
	uint64_t *level1;
	uint64_t *level2;
	uint64_t address;
	unsigned index;

	/* Makes the window's level-1 table, if it is missing. */
	address = ARM64_UNCACHED_BASE + chunk * ARM64_UNCACHED_CHUNK_SIZE;
	level1 = uncached_table_lookup(system_kernel_l0, ARM64_UNCACHED_L0_INDEX);
	if (level1 == NULL)
		level1 = uncached_spare_link(system_kernel_l0, ARM64_UNCACHED_L0_INDEX, spare);

	/* Makes the gigabyte's level-2 table, if it is missing. */
	index = (unsigned)((address >> 30) & 511U);
	level2 = uncached_table_lookup(level1, index);
	if (level2 == NULL)
		level2 = uncached_spare_link(level1, index, spare);

	/* Makes the chunk's level-3 table, if it is missing. */
	index = (unsigned)((address >> 21) & 511U);
	if (uncached_table_lookup(level2, index) == NULL)
		(void)uncached_spare_link(level2, index, spare);
}

/* Finds the lowest run of pages free entries in a level-3 table, or a whole table's entries if there is none. */
static unsigned
uncached_chunk_run(
	const uint64_t *level3,
	uint64_t pages)
{
	unsigned index;
	unsigned first;
	unsigned length;

	/* Looks for the first run of invalid entries that is long enough. */
	first = 0;
	length = 0;
	for (index = 0; index < ARM64_UNCACHED_CHUNK_PAGES; index++) {
		if ((level3[index] & PTE_VALID) != 0) {
			length = 0;
			continue;
		}
		if (length == 0)
			first = index;
		length++;
		if (length == pages)
			return first;
	}

	/* Reports that no run is long enough. */
	return ARM64_UNCACHED_CHUNK_PAGES;
}

/* Works out the longest run of free pages one chunk holds from its level-3 entries. */
static unsigned
uncached_chunk_room(
	uint64_t chunk)
{
	const uint64_t *level3;
	unsigned index;
	unsigned length;
	unsigned longest;

	/* A chunk that never held a view is wholly free. */
	level3 = uncached_chunk_table(chunk);
	if (level3 == NULL)
		return ARM64_UNCACHED_CHUNK_PAGES;

	/* Measures every run of invalid entries. */
	longest = 0;
	length = 0;
	for (index = 0; index < ARM64_UNCACHED_CHUNK_PAGES; index++) {
		if ((level3[index] & PTE_VALID) != 0) {
			length = 0;
			continue;
		}
		length++;
		if (length > longest)
			longest = length;
	}

	/* Succeeded: the longest run. */
	return longest;
}

/* Works out again the room of each chunk of a range, after the entries in them changed. */
static void
uncached_rooms_refresh(
	uint64_t first_chunk,
	uint64_t last_chunk)
{
	uint64_t chunk;

	/* Replaces each chunk's record with what its entries say. */
	for (chunk = first_chunk; chunk <= last_chunk; chunk++)
		uncached_room[chunk] = (uint16_t)uncached_chunk_room(chunk);
}

/*
 * Chooses the lowest place in the arena for a view of some pages.
 *
 * A view of one chunk or less stays inside one chunk, in the lowest chunk
 * that has a run long enough.  A larger view starts at the start of a chunk
 * and takes whole chunks, the lowest series of wholly free ones, which may
 * run on past the chunks ever used.  Fails when no place is left.
 */
static int
uncached_place(
	uint64_t pages,
	uint64_t *first_chunk,
	unsigned *first_page)
{
	const uint64_t *level3;
	uint64_t chunk;
	uint64_t need;
	uint64_t run_first;
	uint64_t run_length;
	unsigned index;

	/* Looks in the chunks already used for room for a view of one chunk or less. */
	if (pages <= ARM64_UNCACHED_CHUNK_PAGES) {
		for (chunk = 0; chunk < uncached_top; chunk++) {
			if (uncached_room[chunk] < pages)
				continue;

			/* Finds the run in the chunk's entries; a chunk with no table is free. */
			level3 = uncached_chunk_table(chunk);
			index = 0;
			if (level3 != NULL)
				index = uncached_chunk_run(level3, pages);
			if (index == ARM64_UNCACHED_CHUNK_PAGES)
				HAL_FATAL("arm64 uncached window room disagrees with its entries");
			*first_chunk = chunk;
			*first_page = index;
			return HAL_OK;
		}

		/* Starts a chunk that was never used. */
		if (uncached_top >= ARM64_UNCACHED_CHUNKS)
			return HAL_ERR_NOMEM;
		*first_chunk = uncached_top;
		*first_page = 0;
		return HAL_OK;
	}

	/* Looks for the lowest series of wholly free chunks for a larger view. */
	need = (pages + ARM64_UNCACHED_CHUNK_PAGES - 1U) / ARM64_UNCACHED_CHUNK_PAGES;
	if (need > ARM64_UNCACHED_CHUNKS)
		return HAL_ERR_NOMEM;
	run_first = 0;
	run_length = 0;
	for (chunk = 0; chunk < uncached_top; chunk++) {
		if (uncached_room[chunk] != ARM64_UNCACHED_CHUNK_PAGES) {
			run_length = 0;
			continue;
		}
		if (run_length == 0)
			run_first = chunk;
		run_length++;
		if (run_length == need) {
			*first_chunk = run_first;
			*first_page = 0;
			return HAL_OK;
		}
	}

	/* Continues a series that reaches the top into the chunks never used. */
	if (run_length == 0)
		run_first = uncached_top;
	if (run_first + need > ARM64_UNCACHED_CHUNKS)
		return HAL_ERR_NOMEM;
	*first_chunk = run_first;
	*first_page = 0;
	return HAL_OK;
}

/* Takes one mapped stack from the cache of destroyed tasks' stacks. */
static int
stack_cache_take(
	unsigned *slot)
{
	int taken;
	bool enabled;

	/* Pops the most recently cached stack, whose lines are likeliest still cached. */
	enabled = arm64_spin_lock(&stack_lock);

	/* An empty cache leaves the caller to make a stack. */
	taken = 0;
	if (stack_cache_count != 0) {
		stack_cache_count--;
		*slot = stack_cache[stack_cache_count];
		taken = 1;
	}

	arm64_spin_unlock(&stack_lock, enabled);

	/* Reports whether a stack was taken. */
	return taken;
}

/* Claims the lowest free slot of the stack window and its level-3 table. */
static int
stack_slot_claim(
	unsigned *slot,
	uint64_t **table)
{
	uint64_t free_bits;
	unsigned word;
	unsigned bit;
	unsigned index;
	int error;
	bool enabled;

	/* Finds a free slot, makes its tables and the sink, and marks the slot taken. */
	enabled = arm64_spin_lock(&stack_lock);

	/* Allocates the sink's shared pages with the first slot ever claimed. */
	for (index = 0; index < ARM64_STACK_SINK_PAGES; index++) {
		if (stack_sink_pages[index] != 0)
			continue;

		error = alloc_page(&stack_sink_pages[index]);
		if (error != HAL_OK) {
			stack_sink_pages[index] = 0;
			arm64_spin_unlock(&stack_lock, enabled);
			return HAL_ERR_NOMEM;
		}
	}

	/* Skips the full words below the first that may have a free slot. */
	for (word = stack_slot_hint; word < ARM64_STACK_SLOT_WORDS; word++) {
		if (stack_slot_used[word] != UINT64_MAX)
			break;
	}

	/* Refuses a full window. */
	if (word == ARM64_STACK_SLOT_WORDS) {
		stack_slot_hint = word;
		arm64_spin_unlock(&stack_lock, enabled);
		return HAL_ERR_NOMEM;
	}

	/* Picks the lowest free slot of the word, which keeps the tables few. */
	free_bits = ~stack_slot_used[word];
	bit = (unsigned)__builtin_ctzll(free_bits);
	*slot = word * 64U + bit;

	/* Makes the tables of the slot's span when no slot of it was used before. */
	error = stack_leaf_table(*slot, true, table);
	if (error != HAL_OK) {
		arm64_spin_unlock(&stack_lock, enabled);
		return error;
	}

	/* The set bit keeps the slot from every other claim until it is released. */
	stack_slot_used[word] |= (uint64_t)1U << bit;
	stack_slot_hint = word;

	arm64_spin_unlock(&stack_lock, enabled);

	/* Succeeded: the caller owns the slot, whose stack entries are all clear. */
	return HAL_OK;
}

/*
 * Finds the level-3 table that maps a slot of the stack window, making the
 * missing tables on the way when create is set.  The caller holds the
 * stack lock.  *table is NULL when a table does not exist and is not made.
 */
static int
stack_leaf_table(
	unsigned slot,
	bool create,
	uint64_t **table)
{
	uint64_t address;
	uint64_t *level1;
	uint64_t *level2;
	int error;

	/* The tables are walked like the uncached window's, under the window's own level-0 entry. */
	*table = NULL;
	address = ARM64_STACK_WINDOW_BASE + (uint64_t)slot * ARM64_STACK_SLOT_SIZE;
	error = uncached_table(system_kernel_l0, ARM64_STACK_L0_INDEX, create, &level1);
	if (error != HAL_OK)
		return create ? error : HAL_OK;

	/* Descends to the gigabyte's table. */
	error = uncached_table(level1, (unsigned)((address >> 30) & 511U), create, &level2);
	if (error != HAL_OK)
		return create ? error : HAL_OK;

	/* Descends to the 2 MiB span's table. */
	error = uncached_table(level2, (unsigned)((address >> 21) & 511U), create, table);
	if (error != HAL_OK) {
		*table = NULL;
		return create ? error : HAL_OK;
	}

	/* Succeeded: the level-3 table of the slot. */
	return HAL_OK;
}

/* Allocates the pages of a claimed slot's stack and maps them, and the sink, around its guard. */
static int
stack_slot_fill(
	unsigned slot,
	uint64_t *table)
{
	hal_physaddr_t pages[ARM64_STACK_PAGES];
	uint64_t flags;
	unsigned first;
	unsigned sink;
	unsigned index;
	int error;

	/* Allocates each page alone; a run of free pages is not needed. */
	for (index = 0; index < ARM64_STACK_PAGES; index++) {
		error = hal_pmem_alloc(ARM64_PAGE_SIZE, ARM64_PAGE_SIZE, &pages[index]);
		if (error == HAL_OK)
			continue;

		/* Gives back the pages taken before the shortage. */
		while (index > 0) {
			index--;
			if (hal_pmem_free(&pages[index], ARM64_PAGE_SIZE) != HAL_OK)
				HAL_FATAL("arm64 kernel stack page free failed");
		}

		return HAL_ERR_NOMEM;
	}

	/*
	 * Maps the sink's shared pages and the stack's own pages as normal
	 * cached memory, writable, never executable.  The entries were
	 * invalid, so no CPU holds a translation to replace; the barrier makes
	 * the new entries visible to every CPU's table walk before the stack
	 * can be used anywhere.
	 */
	flags = PAGE_FLAGS | PTE_ATTR(0) | PTE_PXN | PTE_UXN;
	sink = stack_slot_first_page(slot) - ARM64_STACK_GUARD_PAGES - ARM64_STACK_SINK_PAGES;
	for (index = 0; index < ARM64_STACK_SINK_PAGES; index++)
		table[sink + index] = (uint64_t)stack_sink_pages[index] | flags;
	first = stack_slot_first_page(slot);
	for (index = 0; index < ARM64_STACK_PAGES; index++)
		table[first + index] = (uint64_t)pages[index] | flags;
	arm64_publish_tables();

	/* Succeeded: the slot's stack is mapped. */
	return HAL_OK;
}

/*
 * Frees the pages of a released slot and clears its stack entries.  Every
 * CPU has dropped its translations of the slot since the entries lost
 * their valid bit.  The sink's entries stay.
 */
static void
stack_slot_empty(
	unsigned slot)
{
	hal_physaddr_t physical;
	uint64_t *table;
	unsigned first;
	unsigned index;
	bool enabled;

	/* Resolves the level-3 table, which a released slot always has. */
	enabled = arm64_spin_lock(&stack_lock);
	(void)stack_leaf_table(slot, false, &table);
	arm64_spin_unlock(&stack_lock, enabled);
	if (table == NULL)
		HAL_FATAL("arm64 retired kernel stack without a table");

	/* Frees each page the entry still names, and clears the entry. */
	first = stack_slot_first_page(slot);
	for (index = 0; index < ARM64_STACK_PAGES; index++) {
		physical = (hal_physaddr_t)(table[first + index] & PTE_ADDR);
		table[first + index] = 0;
		if (hal_pmem_free(&physical, ARM64_PAGE_SIZE) != HAL_OK)
			HAL_FATAL("arm64 kernel stack page free failed");
	}
}

/* Gives a slot whose stack entries are all clear back to the window. */
static void
stack_slot_release(
	unsigned slot)
{
	unsigned word;
	bool enabled;

	/* Clears the slot's bit and lets the search start at its word again. */
	word = slot / 64U;
	enabled = arm64_spin_lock(&stack_lock);

	stack_slot_used[word] &= ~((uint64_t)1U << (slot % 64U));

	/* The word has a clear bit now, so the search may not start past it. */
	if (word < stack_slot_hint)
		stack_slot_hint = word;

	arm64_spin_unlock(&stack_lock, enabled);
}

/*
 * Frees the pages and slots of every released stack, after one broadcast
 * TLB invalidation removes their translations from every CPU.
 */
static void
stack_retire_drain(
	void)
{
	unsigned slots[ARM64_STACK_RETIRE_BATCH];
	unsigned count;
	unsigned index;
	bool enabled;

	/* Takes the whole batch, so that each released stack is drained once. */
	enabled = arm64_spin_lock(&stack_lock);

	count = stack_retired_count;
	for (index = 0; index < count; index++)
		slots[index] = stack_retired[index];
	stack_retired_count = 0;

	arm64_spin_unlock(&stack_lock, enabled);

	/* Nothing waits for an invalidation. */
	if (count == 0)
		return;

	/* Drops every CPU's translations of the released stacks. */
	arm64_flush_tlb();

	/* Frees each released stack's pages and gives its slot back. */
	for (index = 0; index < count; index++) {
		stack_slot_empty(slots[index]);
		stack_slot_release(slots[index]);
	}
}

/* Reports the index, in its level-3 table, of the first page of a slot's stack. */
static unsigned
stack_slot_first_page(
	unsigned slot)
{
	unsigned page;

	/* The stack starts after the sink and the guard. */
	page = (slot * (ARM64_STACK_SLOT_SIZE / ARM64_PAGE_SIZE)) % 512U;

	/* Reports the stack's first entry. */
	return page + ARM64_STACK_SINK_PAGES + ARM64_STACK_GUARD_PAGES;
}

/* Reports the lowest byte of the stack in a slot, just above its guard. */
static void *
stack_slot_bottom(
	unsigned slot)
{
	uint64_t address;

	/* The stack starts where the slot's guard ends. */
	address = ARM64_STACK_WINDOW_BASE + (uint64_t)slot * ARM64_STACK_SLOT_SIZE +
	    ARM64_STACK_SINK_SIZE + ARM64_STACK_GUARD_SIZE;

	/* Reports the stack's lowest byte. */
	return (void *)(uintptr_t)address;
}
