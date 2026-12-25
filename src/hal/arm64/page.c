/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arm64 HAL's physical page allocator.
 *
 * One bitmap covers every page of RAM the device tree lists; a set bit is
 * occupied, either reserved at boot (firmware, the kernel image, the device
 * tree) or handed out.  hal_pmem_alloc_limited() serves callers that hand an
 * address to a device: it searches from the bottom of RAM up to the
 * caller's limit.  hal_pmem_alloc() serves memory only the CPUs touch, so
 * once the kernel's final tables are live it searches RAM above the first
 * GiB first, then the first GiB from its top down, and last for a run that
 * lies across the GiB's end.  This leaves the first GiB, the only RAM that
 * the Raspberry Pi's V3D, display and firmware mailbox reach, to the
 * allocations that need it, rather than to kernel, user and page-cache
 * pages.  Before the final tables are live, every allocation comes from the
 * bottom, because locore.S's boot tables map only the first GiB and the
 * page-table pages a board allocates then are written through that map.
 *
 * Each of these searches remembers where it need not look again; those
 * positions and the bitmaps are guarded by pmem_lock, which holds off
 * interrupts, so the searches pass occupied stretches a bitmap word at a
 * time.
 */

#include <hal/hal.h>
#include "asm.h"
#include "bsp.h"
#include "defs.h"
#include "space.h"
#include "spin.h"

#define ARM64_MAX_PHYS (8ULL * 1024ULL * 1024ULL * 1024ULL)
#define MAX_PHYS_PAGES (ARM64_MAX_PHYS / ARM64_PAGE_SIZE)
#define BITMAP_WORDS (MAX_PHYS_PAGES / 32U)
#define BIT_GET(map, n) ((map)[(n) >> 5] & (1U << ((n) & 31U)))
#define BIT_SET(map, n) ((map)[(n) >> 5] |= 1U << ((n) & 31U))
#define BIT_CLEAR(map, n) ((map)[(n) >> 5] &= ~(1U << ((n) & 31U)))

/*
 * Where hal_pmem_alloc() starts looking once the final tables are live.
 * RAM below it is what a device with a 30-bit view of memory reaches.
 */
#define PMEM_HIGH_FIRST_BASE 0x40000000ULL

/* The page number of PMEM_HIGH_FIRST_BASE. */
#define PMEM_HIGH_FIRST_PAGE ((uint32_t)(PMEM_HIGH_FIRST_BASE / ARM64_PAGE_SIZE))

/* The least time between two lines about a refused device placement. */
#define LIMITED_REPORT_SECONDS 5U

/* How many of those lines a machine without a counter prints at all. */
#define LIMITED_REPORT_UNTIMED 32U

/* The pages one hold of pmem_lock walks while that line counts the free runs. */
#define LIMITED_WALK_PAGES 8192U

extern char __kernel_vma_start[], __kernel_vma_end[];
static uint32_t page_bitmap[BITMAP_WORDS];
static uint32_t reserved_bitmap[BITMAP_WORDS];
static uint32_t phys_pages;
static uint32_t reserved_pages;
static uint32_t allocated_pages;

/*
 * All pages below this candidate are occupied.  Allocation advances it only
 * across occupied bits; freeing an earlier run rewinds it.  Kept under
 * pmem_lock with the bitmaps and counters.
 */
static uint32_t first_free_candidate;

/*
 * Guards the bitmaps, the counters and the three search positions
 * (first_free_candidate, first_free_high_candidate and low_free_end) after
 * boot, when any CPU may allocate or free.  Zero when free.
 */
static volatile unsigned pmem_lock;

/*
 * The state that spaces the lines about refused device placements: the
 * counter value of the last line, how many lines were printed (zero before
 * the first), and how many refusals were left out since the last one.  Kept
 * under pmem_lock.
 */
static uint64_t limited_reported_at;
static uint32_t limited_reports;
static uint32_t limited_left_out;

/*
 * All pages from PMEM_HIGH_FIRST_BASE below this candidate are occupied.
 * It plays the role of first_free_candidate for the search above the
 * first GiB, so that the high region is not rescanned from its start for
 * every small allocation.  Kept under pmem_lock.
 */
static uint32_t first_free_high_candidate;

/*
 * All pages from this one up to PMEM_HIGH_FIRST_BASE are occupied, so that
 * the search down the first GiB does not start at its top every time.  Each
 * such search first lowers it to just above the highest free page, and
 * freeing a page there raises it.  Kept under pmem_lock.
 */
static uint32_t low_free_end;

/*
 * Nonzero once the boot CPU runs on the kernel's final tables, which map
 * all of RAM.  Until then hal_pmem_alloc() takes pages from the bottom,
 * inside the boot map.  Written once by the boot CPU, before the
 * secondary CPUs start, and never cleared.
 */
static volatile unsigned pmem_tables_live;

static int alloc_ram(size_t size, size_t alignment, uint32_t floor, hal_physaddr_t max_paddr, size_t boundary, hal_physaddr_t *block);
static int alloc_low_down(size_t size, size_t alignment, hal_physaddr_t *block);
static int alloc_across(size_t size, size_t alignment, hal_physaddr_t *block);
static void check_boot_reach(hal_physaddr_t block, size_t size);
static uint32_t free_end(uint32_t end);
static uint32_t next_free(uint32_t page, uint32_t end);
static uint32_t next_occupied(uint32_t page, uint32_t end);
static void claim_run(uint32_t first, uint32_t count);
static void limited_failure_report(size_t size, size_t alignment, hal_physaddr_t max_paddr);
static bool limited_report_due(uint32_t *left_out);
static void measure_free_runs(uint32_t end, uint32_t *free_pages, uint32_t *longest);

static void
release_range(uint64_t base, uint64_t size)
{
	uint64_t limit = (uint64_t)phys_pages * ARM64_PAGE_SIZE;
	uint64_t end;
	uint32_t first, last, page;
	if (size == 0 || base >= limit) return;
	end = size > limit - base ? limit : base + size;
	first = (uint32_t)((base + ARM64_PAGE_SIZE - 1) / ARM64_PAGE_SIZE);
	last = (uint32_t)(end / ARM64_PAGE_SIZE);
	for (page = first; page < last; page++) {
		if (BIT_GET(page_bitmap, page)) {
			BIT_CLEAR(page_bitmap, page);
			BIT_CLEAR(reserved_bitmap, page);
			reserved_pages--;
		}
	}
}

static void
reserve_range(uint64_t base, uint64_t size)
{
	uint64_t limit = (uint64_t)phys_pages * ARM64_PAGE_SIZE, end;
	uint32_t first, last, page;
	if (size == 0 || base >= limit) return;
	end = size > limit - base ? limit : base + size;
	first = (uint32_t)(base / ARM64_PAGE_SIZE);
	last = (uint32_t)((end + ARM64_PAGE_SIZE - 1) / ARM64_PAGE_SIZE);
	if (last > phys_pages) last = phys_pages;
	for (page = first; page < last; page++) {
		if (!BIT_GET(page_bitmap, page)) {
			BIT_SET(page_bitmap, page);
			BIT_SET(reserved_bitmap, page);
			reserved_pages++;
		}
	}
}

void
arm64_page_init(void)
{
	const struct arm64_fdt_info *info;
	uint64_t top;
	unsigned i;

	/* Finds the top of RAM the device tree lists. */
	info = arm64_boot_info();
	top = 0;
	for (i = 0; i < info->memory_count; i++) {
		uint64_t end = info->memory[i].base + info->memory[i].size;
		if (end > top) top = end;
	}
	/* An unpatched standalone DTB has a zero-sized memory node in QEMU. */
	if (top == 0) {
		top = 2ULL * 1024ULL * 1024ULL * 1024ULL;
		hal_puts("hal: the device tree has no memory; assuming 2 GiB (QEMU)\n");
	}
	if (top > ARM64_MAX_PHYS) top = ARM64_MAX_PHYS;
	phys_pages = (uint32_t)(top / ARM64_PAGE_SIZE);
	hal_memset(page_bitmap, 0xff, sizeof(page_bitmap));
	hal_memset(reserved_bitmap, 0xff, sizeof(reserved_bitmap));
	reserved_pages = phys_pages;
	allocated_pages = 0;
	if (info->memory_count == 0) release_range(0, top);
	for (i = 0; i < info->memory_count; i++)
		release_range(info->memory[i].base, info->memory[i].size);
	reserve_range(0, 0x100000);
	reserve_range(arm64_direct_to_phys(__kernel_vma_start),
	    (uintptr_t)(__kernel_vma_end - __kernel_vma_start));
	reserve_range(arm64_boot_fdt_phys(), info->totalsize);
	for (i = 0; i < info->reserved_count; i++)
		reserve_range(info->reserved[i].base, info->reserved[i].size);

	/* The first allocation skips the reserved prefix once, after boot reservations. */
	first_free_candidate = 1;
	first_free_high_candidate = PMEM_HIGH_FIRST_PAGE;
	low_free_end = PMEM_HIGH_FIRST_PAGE;
	hal_printf("hal: memory map is ready: %llu MiB total, %llu MiB free\n",
	    (uint64_t)phys_pages * ARM64_PAGE_SIZE / (1024 * 1024),
	    ((uint64_t)phys_pages - reserved_pages) * ARM64_PAGE_SIZE / (1024 * 1024));
}

/*
 * Lets hal_pmem_alloc() prefer RAM above the first GiB.
 *
 * arm64_space_init() calls this once the boot CPU runs on the final
 * tables, which map all of RAM; the secondary CPUs start later on the
 * same tables.
 */
void
arm64_page_tables_live(void)
{
	/* From now on a fresh page is reachable through the direct map wherever it lies. */
	pmem_tables_live = 1;
}

/*
 * Finds and claims an aligned run of free pages.
 *
 * floor is the first page the search may return, max_paddr is the
 * highest byte the caller can address, and boundary, when not zero, is a
 * power-of-two block the run must not cross.
 */
static int
alloc_ram(
	size_t size,
	size_t alignment,
	uint32_t floor,
	hal_physaddr_t max_paddr,
	size_t boundary,
	hal_physaddr_t *block)
{
	uint32_t need, end, start, align_pages, boundary_pages, occupied;
	uint64_t state, first_byte, last_byte;
	uintptr_t limit = (uintptr_t)phys_pages * ARM64_PAGE_SIZE;

	/* Requires a destination and a representable request. */
	if (block == NULL || size == 0 ||
	    size > SIZE_MAX - (ARM64_PAGE_SIZE - 1) ||
	    alignment < ARM64_PAGE_SIZE)
		return HAL_ERR_INVALID;

	/* Rejects a boundary which is not a power of two. */
	if (boundary != 0 && (boundary & (boundary - 1U)) != 0)
		return HAL_ERR_INVALID;

	/* Rounds the request up so the free path can repeat this. */
	need = (uint32_t)((size + ARM64_PAGE_SIZE - 1) / ARM64_PAGE_SIZE);
	align_pages = (uint32_t)(alignment / ARM64_PAGE_SIZE);

	/* Limits the search to pages the caller can address. */
	end = (uint32_t)(limit / ARM64_PAGE_SIZE);
	if (max_paddr < (hal_physaddr_t)limit)
		end = (uint32_t)((max_paddr + 1U) / ARM64_PAGE_SIZE);
	if (need == 0 || need >= end)
		return HAL_ERR_NOMEM;

	/* A floor at or above the end leaves nothing to search. */
	if (floor >= end || need > end - floor)
		return HAL_ERR_NOMEM;

	/* A run longer than the boundary block crosses it wherever it starts. */
	boundary_pages = 0;
	if (boundary != 0) {
		if ((uint64_t)need * ARM64_PAGE_SIZE > boundary)
			return HAL_ERR_NOMEM;
		boundary_pages = (uint32_t)(boundary / ARM64_PAGE_SIZE);
	}

	state = arm64_irq_save();

	/* Reuses the known occupied prefix rather than rescanning it for every small allocation. */
	first_free_candidate = next_free(first_free_candidate, phys_pages);
	first_free_high_candidate = next_free(first_free_high_candidate, phys_pages);

	/*
	 * Finds the lowest fitting run, skipping only candidates that cannot
	 * fit: occupied pages a word at a time, unaligned starts, starts whose
	 * run crosses a boundary (every later start in the same block does
	 * too), and every start whose run holds the occupied page found.
	 */
	start = first_free_candidate;
	if (start < floor)
		start = floor;
	if (floor == PMEM_HIGH_FIRST_PAGE && start < first_free_high_candidate)
		start = first_free_high_candidate;
	for (;;) {
		/* The lowest free page at or above the candidate, then the alignment (a power of two rounds up at once). */
		start = next_free(start, end);
		if (align_pages != 0 && (align_pages & (align_pages - 1U)) == 0) {
			start = (start + align_pages - 1U) & ~(align_pages - 1U);
		} else {
			while (start < end && (start & (align_pages - 1U)) != 0)
				start++;
		}
		if (start >= end || need > end - start)
			break;

		/* A run crossing a boundary moves to the next boundary block. */
		if (boundary_pages != 0) {
			first_byte = (uint64_t)start * ARM64_PAGE_SIZE;
			last_byte = first_byte + (uint64_t)need * ARM64_PAGE_SIZE - 1U;
			if (first_byte / boundary != last_byte / boundary) {
				start = (start / boundary_pages + 1U) * boundary_pages;
				continue;
			}
		}

		/* The run fits when it holds no occupied page; otherwise the next candidate follows that page. */
		occupied = next_occupied(start, start + need);
		if (occupied == start + need)
			break;
		start = occupied + 1U;
	}

	/* Reports exhaustion when no candidate run remains. */
	if (start >= end || need > end - start) {
		arm64_irq_restore(state);
		return HAL_ERR_NOMEM;
	}

	/* Claims and accounts for every page in the selected run. */
	claim_run(start, need);
	allocated_pages += need;
	arm64_irq_restore(state);

	/* Publishes the allocated physical address. */
	*block = (hal_physaddr_t)start * ARM64_PAGE_SIZE;
	return HAL_OK;
}

/* Claims the highest fitting run of the first GiB; the caller holds pmem_lock and alloc_ram() has checked the request. */
static int
alloc_low_down(
	size_t size,
	size_t alignment,
	hal_physaddr_t *block)
{
	uint32_t need, align_pages, start, end, occupied;

	/* Rounds the request as alloc_ram() does. */
	need = (uint32_t)((size + ARM64_PAGE_SIZE - 1) / ARM64_PAGE_SIZE);
	align_pages = (uint32_t)(alignment / ARM64_PAGE_SIZE);

	/* Drops the remembered end to the highest free page, whatever the request's length. */
	low_free_end = free_end(low_free_end);

	/* Moves the run down until it holds no occupied page; page 0 is always reserved. */
	start = 0;
	end = low_free_end;
	while (end > need) {
		/* The highest aligned run that ends at or below the end. */
		start = end - need;
		start -= start % align_pages;

		/* The run fits when it holds no occupied page. */
		occupied = next_occupied(start, start + need);
		if (occupied == start + need)
			break;

		/* No run may hold the occupied page, so the next one ends at or below the free page next under it. */
		end = free_end(occupied);
	}

	/* Reports exhaustion when no run remains. */
	if (end <= need)
		return HAL_ERR_NOMEM;

	/* Succeeded: the run is claimed and accounted for. */
	claim_run(start, need);
	allocated_pages += need;
	*block = (hal_physaddr_t)start * ARM64_PAGE_SIZE;
	return HAL_OK;
}

/*
 * Claims the lowest fitting run that lies across the first GiB's end; the
 * caller holds pmem_lock, alloc_ram() has checked the request, and no run
 * that lies wholly on one side of the end fits.
 */
static int
alloc_across(
	size_t size,
	size_t alignment,
	hal_physaddr_t *block)
{
	uint32_t need, floor;
	uint64_t window_end;
	hal_physaddr_t last;
	int error;

	/* Rounds the request as alloc_ram() does. */
	need = (uint32_t)((size + ARM64_PAGE_SIZE - 1) / ARM64_PAGE_SIZE);

	/* One page cannot lie on both sides. */
	if (need <= 1U)
		return HAL_ERR_NOMEM;

	/* A run holding pages on both sides lies within need - 1 pages of the end, so only that window is searched. */
	floor = 0;
	if (need <= PMEM_HIGH_FIRST_PAGE)
		floor = PMEM_HIGH_FIRST_PAGE - need + 1U;
	window_end = (uint64_t)PMEM_HIGH_FIRST_PAGE + need - 1U;
	last = (hal_physaddr_t)(window_end * ARM64_PAGE_SIZE - 1U);
	error = alloc_ram(size, alignment, floor, last, 0, block);

	/* Reports that no run across the end fits. */
	if (error != HAL_OK)
		return error;

	/* Succeeded: the run is claimed and accounted for. */
	return HAL_OK;
}

/*
 * Finds the highest free page below end and reports the number of the page
 * after it, or 0 when every page below end is occupied; whole occupied words
 * are skipped at once.
 */
static uint32_t
free_end(
	uint32_t end)
{
	uint32_t word;
	uint32_t base;

	/* No page lies below page 0. */
	if (end == 0)
		return 0;

	/* Bits at and above the end count as occupied in the word that holds the page below it. */
	base = (end - 1U) & ~31U;
	word = page_bitmap[base >> 5] | ~(UINT32_MAX >> (31U - ((end - 1U) & 31U)));

	/* Skips whole occupied words down to page 0. */
	while (word == UINT32_MAX) {
		if (base == 0)
			return 0;
		base -= 32U;
		word = page_bitmap[base >> 5];
	}

	/* Succeeded: the page after the highest clear bit. */
	return base + 32U - (uint32_t)__builtin_clz(~word);
}

/* Finds the lowest free page in [page, end), or end; whole occupied words are skipped at once. */
static uint32_t
next_free(
	uint32_t page,
	uint32_t end)
{
	uint32_t word;
	uint32_t found;

	/* Bits below the page in its first word count as occupied. */
	if (page >= end)
		return end;
	word = page_bitmap[page >> 5] | ((1U << (page & 31U)) - 1U);
	page &= ~31U;

	/* Skips whole occupied words up to the end. */
	while (word == UINT32_MAX) {
		page += 32U;
		if (page >= end)
			return end;
		word = page_bitmap[page >> 5];
	}

	/* The lowest clear bit, unless it lies at or past the end. */
	found = page + (uint32_t)__builtin_ctz(~word);
	if (found >= end)
		return end;

	/* Succeeded: found is free. */
	return found;
}

/* Finds the lowest occupied page in [page, end), or end; whole free words are skipped at once. */
static uint32_t
next_occupied(
	uint32_t page,
	uint32_t end)
{
	uint32_t word;
	uint32_t found;

	/* Bits below the page in its first word count as free. */
	if (page >= end)
		return end;
	word = page_bitmap[page >> 5] & ~((1U << (page & 31U)) - 1U);
	page &= ~31U;

	/* Skips whole free words up to the end. */
	while (word == 0) {
		page += 32U;
		if (page >= end)
			return end;
		word = page_bitmap[page >> 5];
	}

	/* The lowest set bit, unless it lies at or past the end. */
	found = page + (uint32_t)__builtin_ctz(word);
	if (found >= end)
		return end;

	/* Succeeded: found is occupied. */
	return found;
}

/* Marks a free run occupied, whole words at a time; the caller holds the IRQ exclusion. */
static void
claim_run(
	uint32_t first,
	uint32_t count)
{
	uint32_t end;

	/* Single pages up to the first word boundary, whole words, then the tail's pages. */
	end = first + count;
	while (first < end && (first & 31U) != 0) {
		BIT_SET(page_bitmap, first);
		first++;
	}
	while (end - first >= 32U) {
		page_bitmap[first >> 5] = UINT32_MAX;
		first += 32U;
	}
	while (first < end) {
		BIT_SET(page_bitmap, first);
		first++;
	}

	/* Succeeded: every page of the run is occupied. */
	return;
}

/*
 * Stops the kernel on a block allocated before the final tables that the
 * boot tables do not map.
 *
 * A board's early code writes such a block through the direct map at
 * once; outside the boot map that write faults before the exception
 * vectors exist and the CPU stops without a word.  The check turns that
 * silent stop into a message.
 */
static void
check_boot_reach(
	hal_physaddr_t block,
	size_t size)
{
	/* The final tables map all of RAM, so any block is reachable. */
	if (pmem_tables_live)
		return;

	/* Stops on a block that ends past the boot map's first GiB. */
	if (block >= ARM64_BOOT_RAM_LIMIT || size > ARM64_BOOT_RAM_LIMIT - block)
		HAL_FATAL("arm64 page allocated before the final tables lies outside the boot map");
}

/*
 * Releases the pages of one allocation.
 *
 * size is the size the matching allocation requested, so the same
 * rounding is repeated here and a smaller size splits the block.
 */
static int
free_ram(
	hal_physaddr_t *block,
	size_t size)
{
	uint32_t first, count, i, high_first, low_end;
	uint64_t state;

	/* Rejects an empty or misaligned release. */
	if (block == NULL || size == 0 ||
	    ((uintptr_t)*block & (ARM64_PAGE_SIZE - 1)) != 0)
		return HAL_ERR_INVALID;

	/* Repeats the rounding the allocation applied. */
	first = (uint32_t)((uintptr_t)*block / ARM64_PAGE_SIZE);
	count = (uint32_t)((size + ARM64_PAGE_SIZE - 1) / ARM64_PAGE_SIZE);
	if (first >= phys_pages || count > phys_pages - first)
		return HAL_ERR_INVALID;
	state = arm64_irq_save();

	/* Verifies ownership of every page before changing the bitmap. */
	for (i = 0; i < count; i++) {
		if (!BIT_GET(page_bitmap, first + i) ||
		    BIT_GET(reserved_bitmap, first + i)) {
			arm64_irq_restore(state);
			return HAL_ERR_STATE;
		}
	}

	/* Releases and accounts for every page in the interval. */
	for (i = 0; i < count; i++)
		BIT_CLEAR(page_bitmap, first + i);
	allocated_pages -= count;

	/* A later allocation must revisit newly released low pages, including constrained DMA requests. */
	if (first < first_free_candidate)
		first_free_candidate = first;

	/* The search above the first GiB must revisit them too, also the upper pages of a run that starts below the GiB's end. */
	if (first + count > PMEM_HIGH_FIRST_PAGE) {
		high_first = first;
		if (high_first < PMEM_HIGH_FIRST_PAGE)
			high_first = PMEM_HIGH_FIRST_PAGE;
		if (high_first < first_free_high_candidate)
			first_free_high_candidate = high_first;
	}

	/* The search down the first GiB must revisit them as well, up to the GiB's end at most. */
	if (first < PMEM_HIGH_FIRST_PAGE) {
		low_end = first + count;
		if (low_end > PMEM_HIGH_FIRST_PAGE)
			low_end = PMEM_HIGH_FIRST_PAGE;
		if (low_end > low_free_end)
			low_free_end = low_end;
	}
	arm64_irq_restore(state);

	/* Clears the caller address so a double free is visible. */
	*block = 0;
	return HAL_OK;
}

/*
 * Allocates one physical RAM block.
 */
int
hal_pmem_alloc(
	size_t req_size,
	size_t req_align,
	hal_physaddr_t *block)
{
	size_t alignment;
	bool enabled;
	int error;

	/* No alignment asked means page alignment. */
	alignment = req_align;
	if (alignment == 0)
		alignment = ARM64_PAGE_SIZE;

	/* Refuses a size or an alignment larger than RAM, whose page number may not fit the searches' 32 bits. */
	if (req_size > (size_t)phys_pages * ARM64_PAGE_SIZE ||
	    alignment > (size_t)phys_pages * ARM64_PAGE_SIZE)
		return HAL_ERR_NOMEM;

	/* Allocates with no reachability or boundary constraint. */
	enabled = arm64_spin_lock(&pmem_lock);

	/* RAM above the first GiB is usable only once the final tables map it. */
	if (pmem_tables_live) {
		/* Looks above the first GiB first, so that the first GiB stays for devices. */
		error = alloc_ram(req_size, alignment, PMEM_HIGH_FIRST_PAGE, UINT64_MAX, 0, block);

		/* Then takes the top of the first GiB, away from the devices' runs at its bottom. */
		if (error == HAL_ERR_NOMEM)
			error = alloc_low_down(req_size, alignment, block);

		/* Looks last for a run across the GiB's end, the only kind not looked for yet. */
		if (error == HAL_ERR_NOMEM)
			error = alloc_across(req_size, alignment, block);
	} else {
		/* Only the boot map is there yet, so takes the lowest fitting run. */
		error = alloc_ram(req_size, alignment, 0, UINT64_MAX, 0, block);
	}

	arm64_spin_unlock(&pmem_lock, enabled);

	/* Reports why the block could not be allocated. */
	if (error != HAL_OK)
		return error;

	/* Stops on a block the boot tables cannot reach. */
	check_boot_reach(*block, req_size);

	/* Succeeded: the block is the caller's. */
	return HAL_OK;
}

/*
 * Allocates one physical RAM block a device can reach.
 */
int
hal_pmem_alloc_limited(
	size_t req_size,
	size_t req_align,
	hal_physaddr_t max_paddr,
	size_t boundary,
	hal_physaddr_t *block)
{
	size_t alignment;
	bool enabled;
	int error;

	/* No alignment asked means page alignment. */
	alignment = req_align;
	if (alignment == 0)
		alignment = ARM64_PAGE_SIZE;

	/* Refuses a size or an alignment larger than RAM, whose page number may not fit the searches' 32 bits. */
	if (req_size > (size_t)phys_pages * ARM64_PAGE_SIZE ||
	    alignment > (size_t)phys_pages * ARM64_PAGE_SIZE)
		return HAL_ERR_NOMEM;

	/* Applies the caller's reachability and boundary constraints. */
	enabled = arm64_spin_lock(&pmem_lock);

	error = alloc_ram(req_size, alignment, 0, max_paddr, boundary, block);

	arm64_spin_unlock(&pmem_lock, enabled);

	/* Reports why the block could not be allocated. */
	if (error != HAL_OK) {
		/* A device placement that found no run says what was free below its limit. */
		if (error == HAL_ERR_NOMEM)
			limited_failure_report(req_size, alignment, max_paddr);
		return error;
	}

	/* Stops on a block the boot tables cannot reach. */
	check_boot_reach(*block, req_size);

	/* Succeeded: the block is the caller's. */
	return HAL_OK;
}

/*
 * Frees one physical RAM block.
 */
int
hal_pmem_free(
	hal_physaddr_t *block,
	size_t size)
{
	bool enabled;
	int error;

	/* Releases the pages the matching allocation claimed. */
	enabled = arm64_spin_lock(&pmem_lock);

	error = free_ram(block, size);

	arm64_spin_unlock(&pmem_lock, enabled);

	/* Reports a block that was not the caller's to free. */
	if (error != HAL_OK)
		return error;

	/* Succeeded: the pages are free again. */
	return HAL_OK;
}

/*
 * Translates a physical RAM address to its direct-map address.
 */
void *
hal_pmem_to_kernel(
	hal_physaddr_t paddr)
{
	/* Reports no alias for an address outside managed RAM. */
	if (paddr >= (hal_physaddr_t)phys_pages * ARM64_PAGE_SIZE)
		return NULL;

	/* Managed RAM is direct-mapped into the kernel half. */
	return arm64_phys_to_direct((uintptr_t)paddr);
}

/*
 * Reports the total managed physical-memory size.
 */
size_t
hal_pmem_get_total_size(void)
{
	/* Returns the managed page count in bytes. */
	return (size_t)phys_pages * ARM64_PAGE_SIZE;
}

void __attribute__((weak)) hal_arm64_task_memory_stats(uint32_t *c,size_t *s)
{ if(c)*c=0; if(s)*s=0; }
void hal_arm64_space_memory_stats(uint32_t *,uint32_t *);

/*
 * Collects arm64 physical, task, and address-space statistics.
 */
void
hal_get_memstat(
	struct hal_memstat *s)
{
	bool enabled;

	/* Ignores requests without result storage. */
	if (!s)
		return;

	/* Samples the physical-page counters together. */
	hal_memset(s, 0, sizeof(*s));
	enabled = arm64_spin_lock(&pmem_lock);

	s->physical_total = (size_t)phys_pages * ARM64_PAGE_SIZE;
	s->physical_reserved = (size_t)reserved_pages * ARM64_PAGE_SIZE;
	s->physical_allocated = (size_t)allocated_pages * ARM64_PAGE_SIZE;

	arm64_spin_unlock(&pmem_lock, enabled);

	s->physical_free = s->physical_total - s->physical_reserved -
	    s->physical_allocated;

	/* Adds task-stack and page-table ownership counters. */
	hal_arm64_task_memory_stats(&s->task_count, &s->task_stack_bytes);
	hal_arm64_space_memory_stats(&s->space_count, &s->page_table_count);
}

/*
 * Says why a device placement found no run: how much is free up to the
 * caller's limit and how long the longest free run is.  The caller holds no
 * lock of this file.
 */
static void
limited_failure_report(
	size_t size,
	size_t alignment,
	hal_physaddr_t max_paddr)
{
	uint64_t pages;
	uint64_t limit;
	uint32_t end;
	uint32_t free_pages;
	uint32_t longest;
	uint32_t left_out;
	bool due;

	/* Spaces the lines out, so that a retrying caller does not flood the console. */
	due = limited_report_due(&left_out);
	if (!due)
		return;

	/* Counts up to the same end as alloc_ram() searched. */
	end = phys_pages;
	limit = (uint64_t)phys_pages * ARM64_PAGE_SIZE;
	if (max_paddr < (hal_physaddr_t)limit)
		end = (uint32_t)((max_paddr + 1U) / ARM64_PAGE_SIZE);
	measure_free_runs(end, &free_pages, &longest);

	/* Prints the line without a lock, the size rounded to pages as the search did. */
	pages = ((uint64_t)size + ARM64_PAGE_SIZE - 1U) / ARM64_PAGE_SIZE;
	hal_printf("hal: no run of %llu KiB aligned to %llu KiB up to 0x%llx: %llu KiB free, longest %llu KiB (%u more not shown)\n",
	    (unsigned long long)(pages * ARM64_PAGE_SIZE / 1024U),
	    (unsigned long long)(alignment / 1024U),
	    (unsigned long long)max_paddr,
	    (unsigned long long)free_pages * ARM64_PAGE_SIZE / 1024U,
	    (unsigned long long)longest * ARM64_PAGE_SIZE / 1024U,
	    left_out);

	/* Succeeded: the refusal is on the console. */
	return;
}

/*
 * Decides whether this refusal prints a line.  A line is due at most once in
 * LIMITED_REPORT_SECONDS, or, without a counter, for the first
 * LIMITED_REPORT_UNTIMED refusals; a due line takes the count of the ones
 * left out.
 */
static bool
limited_report_due(
	uint32_t *left_out)
{
	uint64_t counter;
	uint64_t frequency;
	bool available;
	bool enabled;
	bool due;

	/* Samples the state and the counter together, so no other CPU can move the time back. */
	enabled = arm64_spin_lock(&pmem_lock);

	counter = 0;
	frequency = 0;
	available = hal_rtc_read_counter(&counter, &frequency);

	/* The first line is always due; later ones wait for the time, or for the count without a counter. */
	due = false;
	if (available && frequency != 0U) {
		if (limited_reports == 0 || counter - limited_reported_at >= LIMITED_REPORT_SECONDS * frequency)
			due = true;
	} else if (limited_reports < LIMITED_REPORT_UNTIMED) {
		due = true;
	}

	/* A due line takes the left-out count with it; any other refusal adds to it. */
	*left_out = 0;
	if (due) {
		limited_reports++;
		limited_reported_at = counter;
		*left_out = limited_left_out;
		limited_left_out = 0;
	} else {
		limited_left_out++;
	}

	arm64_spin_unlock(&pmem_lock, enabled);

	/* Reports the decision. */
	return due;
}

/*
 * Counts the free pages below end and the longest run of them.
 *
 * It walks LIMITED_WALK_PAGES at a time and takes pmem_lock again for each
 * part, so that interrupts are not held off for the whole walk.  Pages may
 * be taken and freed between parts, so the two figures are a sample, not one
 * instant of the machine.
 */
static void
measure_free_runs(
	uint32_t end,
	uint32_t *free_pages,
	uint32_t *longest)
{
	uint32_t base;
	uint32_t limit;
	uint32_t page;
	uint32_t start;
	uint32_t stop;
	uint32_t run;
	uint32_t total;
	uint32_t best;
	bool enabled;

	/* Walks the parts in order; a run that reaches the end of one goes on in the next. */
	run = 0;
	total = 0;
	best = 0;
	for (base = 0; base < end; base = limit) {
		limit = end;
		if (end - base > LIMITED_WALK_PAGES)
			limit = base + LIMITED_WALK_PAGES;

		/* Adds up the free runs of this part. */
		enabled = arm64_spin_lock(&pmem_lock);

		page = base;
		while (page < limit) {
			/* An occupied page before the next free one ends the run carried so far. */
			start = next_free(page, limit);
			if (start != page)
				run = 0;
			if (start == limit)
				break;

			/* The free run lasts to the next occupied page or to the end of the part. */
			stop = next_occupied(start, limit);
			run += stop - start;
			total += stop - start;
			if (run > best)
				best = run;
			page = stop;
		}

		arm64_spin_unlock(&pmem_lock, enabled);
	}

	/* Succeeded: both figures are filled. */
	*free_pages = total;
	*longest = best;
}
