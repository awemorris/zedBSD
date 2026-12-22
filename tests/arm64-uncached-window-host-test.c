/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the uncached window of src/hal/arm64/space.c
 * (hal_pmem_map_uncached() and hal_pmem_unmap_uncached()): the addresses of
 * a view that was removed are used again, the window's page tables are made
 * once and stay, and a map that fails leaves nothing behind.
 *
 * The test includes the real space.c and replaces what is outside the file
 * (the physical allocator, the cache and TLB maintenance, the board's memory
 * map) with a host model.  The direct map starts at a host address below
 * the table arena, so a table page's host address is its "physical
 * address" plus the direct map's base, and the "RAM" the views point at
 * is a range of numbers nothing reads.  The arena is made small with
 * ARM64_UNCACHED_ARENA_SIZE so that it fills and is reused within a short
 * run.
 *
 * It is a property test: random map and unmap operations (views of 1 to
 * about 1100 pages, with sizes around the 512 pages of one level-3 table,
 * partial unmaps, bad requests and allocation failures injected), against a
 * model of which pages are mapped to what.  After every operation it checks
 * that
 *   - every mapped page's level-3 entry holds its physical page and the
 *     non-cacheable, never-executable attributes, and every other entry is
 *     invalid, so views never overlap;
 *   - a map returns the lowest place the first-fit rule gives, and reports
 *     NOMEM for want of a place only when the model has none;
 *   - the tables reachable from the window's level-0 entry, the HAL's
 *     page-table counter and the live allocations agree, and the number of
 *     level-3 tables equals the chunks ever used, which is the HAL's top;
 *   - the room the HAL keeps for each chunk equals the longest run of free
 *     entries the model counts from the entries, and no chunk above the top
 *     has a table;
 *   - a failed map changed no table, no entry and no record;
 *   - the second CPU of the model holds no translation of a page when a map
 *     hands the page out again, and the records are not raised before the
 *     TLB flush that makes a freed page safe to reuse;
 *   - a map that succeeds has flushed after writing every entry of its view,
 *     so the walker sees them before the address is returned;
 *   - bad requests (unaligned, outside the arena, a live page's address a
 *     window higher, holes, a second unmap) return INVALID and change nothing.
 *
 * Directed cases map and unmap one page a million times, and a small view
 * and a large one in turn, and show that the tables and the top stay put.
 *
 * Another directed case counts the instruction stream synchronizations of
 * user mappings (sync_executable()): an executable map and a prot that
 * adds execution synchronize, unless HAL_SPACE_ISYNCED is given and the
 * cache type lets an earlier synchronization hold; a mapping that does not
 * execute, or is uncached or a device's, never does; the range it
 * synchronizes is the frames' direct map address; where the instruction
 * caches are invalidated whole, a map or a prot of several pages does that
 * once.  The rules drawn from
 * the cache type (cache-type.h) are checked on their own: how CPUs' types
 * merge, that a CPU whose instruction cache type differs makes the merged
 * type VIPT, and that with no DIC only a PIPT instruction cache is
 * invalidated by address and any other type whole.
 *
 * A second build with an arena of more than a gigabyte (see the define of
 * ARM64_UNCACHED_ARENA_SIZE below) runs the cases that cross the end of a
 * gigabyte, with allocation failures at each table, and a short random run.
 *
 * Build and run (the mutation script passes the same flags, and adds
 * -DARM64_UNCACHED_ARENA_SIZE='(1088ULL<<21)' for the second build):
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-type-limits -I. -Iinclude \
 *     -Isrc/hal/arm64 -Isrc/hal/arm64/bsp-rpi5 -Isrc/hal/arm64/bsp-rpi-common \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/arm64-uncached-window-host-test.c \
 *     -o build/arm64-uncached-window-host-test && \
 *     ./build/arm64-uncached-window-host-test [SEED [OPERATIONS]]
 */

#define _GNU_SOURCE
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <hal/hal.h>
#include "../src/hal/arm64/defs.h"

/*
 * The direct map starts at a base that is not zero, so that a physical
 * address passed where a direct map address belongs shows: a table page's
 * host address is its physical address plus the base.  The base is a
 * multiple of a level-0 entry's span, so a window's indexes stay.
 */
#undef ARM64_DIRECT_BASE
#define ARM64_DIRECT_BASE ((uintptr_t)0x100000000000ULL)

/*
 * A small arena: 32 chunks of one level-3 table, 64 MiB.  A build with
 * -DARM64_UNCACHED_ARENA_SIZE=(1088ULL<<21) makes an arena of more than a
 * gigabyte, whose chunks 511 to 513 lie on both sides of a gigabyte's end.
 */
#ifndef ARM64_UNCACHED_ARENA_SIZE
#define ARM64_UNCACHED_ARENA_SIZE (32ULL << 21)
#endif

#include "../src/hal/arm64/space.c"
#include "../src/hal/arm64/cache-type.h"

#define ARENA_PAGES (ARM64_UNCACHED_CHUNKS * ARM64_UNCACHED_CHUNK_PAGES)

/* An arena that reaches into a second gigabyte of the window. */
#define ARENA_BIG (ARM64_UNCACHED_ARENA_SIZE > (1ULL << 30))
#define FILL_BYTE 0xa5

/* ---- Host model of everything outside space.c ---- */

static unsigned long pmem_live;
static long pmem_fail_at = -1;
static unsigned long pmem_allocs;
static int pmem_failed;
static unsigned long violations;
static unsigned long flush_count;
static unsigned long invalidate_calls;
static unsigned long map_ok, map_nomem, map_invalid, unmap_ok, unmap_invalid;
static unsigned long tables_max;

/* The instruction stream synchronizations asked for, and the last range. */
static unsigned long sync_calls;
static uintptr_t sync_last_address;
static size_t sync_last_size;

/*
 * Which ranges leave the whole invalidation, bit i for the i-th since
 * sync_calls was cleared, and the whole invalidations.
 */
static unsigned sync_whole_answer;
static unsigned long sync_whole_calls;

/* What arm64_isync_holds_for_frame() answers, and how often it was asked. */
static int isync_holds_answer;
static unsigned long isync_holds_calls;

/* The size of RAM hal_space_map() checks frames against; none until a case sets it. */
static size_t pmem_total_size;

/* The CPUs' records: no CPU has a user space selected. */
static struct arm64_percpu percpu_model[ARM64_CPU_MAX];

#define FAIL(...) do { \
	fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
	fprintf(stderr, __VA_ARGS__); \
	fprintf(stderr, "\n"); \
	violations++; \
} while (0)

/* Symbols the real space.c reaches for. */
char __kernel_data_end[1], __kernel_data_start[1];
char __kernel_rodata_end[1], __kernel_rodata_start[1];
char __kernel_text_end[1], __kernel_text_start[1];
void (*kernel_putc)(int c);

/*
 * A test that expects a stop of the HAL arms fatal_jump: hal_fatal() then
 * records the message and returns to the test instead of aborting.
 */
static jmp_buf fatal_jump;
static int fatal_armed;

void
hal_fatal(const char *file, int line, const char *message)
{
	if (fatal_armed) {
		fatal_armed = 0;
		longjmp(fatal_jump, 1);
	}
	fprintf(stderr, "HAL_FATAL %s:%d: %s\n", file, line, message);
	abort();
}

void *
hal_memset(void *dest, int value, size_t size)
{
	return memset(dest, value, size);
}

/* Table pages live in an arena at a fixed host address. */
#define TABLE_BASE ((uintptr_t)0x200000000000ULL)
#define TABLE_PHYS ((uint64_t)(TABLE_BASE - ARM64_DIRECT_BASE))
#define TABLE_PAGES 2048U
static unsigned char table_used[TABLE_PAGES];

/* The host address of a physical address, through the direct map's base. */
static void *
table_host(uint64_t physical)
{
	return (void *)(uintptr_t)(physical + ARM64_DIRECT_BASE);
}

int
hal_pmem_alloc(size_t size, size_t align, hal_physaddr_t *block)
{
	unsigned index;

	if (size != ARM64_PAGE_SIZE || align != ARM64_PAGE_SIZE)
		FAIL("unexpected allocation %zu/%zu", size, align);
	if (pmem_fail_at >= 0 && (long)pmem_allocs++ >= pmem_fail_at) {
		pmem_failed = 1;
		return HAL_ERR_NOMEM;
	}
	for (index = 0; index < TABLE_PAGES; index++) {
		if (!table_used[index])
			break;
	}
	if (index == TABLE_PAGES)
		return HAL_ERR_NOMEM;
	table_used[index] = 1;
	memset((void *)(TABLE_BASE + (uintptr_t)index * ARM64_PAGE_SIZE), FILL_BYTE, ARM64_PAGE_SIZE);
	pmem_live++;
	*block = (hal_physaddr_t)(TABLE_BASE - ARM64_DIRECT_BASE + (uintptr_t)index * ARM64_PAGE_SIZE);
	return HAL_OK;
}

int
hal_pmem_free(hal_physaddr_t *block, size_t size)
{
	unsigned index;

	(void)size;
	if (*block < TABLE_PHYS || *block >= TABLE_PHYS + (uint64_t)TABLE_PAGES * ARM64_PAGE_SIZE ||
	    (*block - TABLE_PHYS) % ARM64_PAGE_SIZE != 0) {
		FAIL("hal_pmem_free of a page outside the arena: %#llx", (unsigned long long)*block);
		return HAL_OK;
	}
	index = (unsigned)((*block - TABLE_PHYS) / ARM64_PAGE_SIZE);
	if (pmem_live == 0 || !table_used[index]) {
		FAIL("hal_pmem_free of a page that is not live");
		return HAL_OK;
	}
	table_used[index] = 0;
	pmem_live--;

	/* Poisons the page, so a walk that still reaches it finds garbage. */
	memset(table_host(*block), 0xdd, ARM64_PAGE_SIZE);
	*block = 0;
	return HAL_OK;
}

/* The "RAM" the views point at: a range of numbers nothing reads. */
#define RAM_BASE UINT64_C(0x100000000)
#define RAM_SIZE (UINT64_C(1) << 39)
static struct arm64_fdt_info boot_info;

const struct arm64_fdt_info *
arm64_boot_info(void)
{
	boot_info.memory_count = 1;
	boot_info.memory[0].base = RAM_BASE;
	boot_info.memory[0].size = RAM_SIZE;
	return &boot_info;
}

/* The model of the second CPU's TLB: the physical page it still translates each arena page to. */
static uint64_t tlb[ARENA_PAGES];

/* The model of the pages mapped: the physical page each arena page maps, or 0. */
static uint64_t mapped[ARENA_PAGES];

/* The records of the HAL as they were when the call began, to find a change before the flush. */
static uint16_t room_before[ARM64_UNCACHED_CHUNKS];
static uint64_t top_before;
static int in_call;

/* In a map: how many entries were valid at the last flush, and how many flushes there were. */
static int map_call;
static unsigned long map_flush_count;
static unsigned long map_flush_valid;

static unsigned long model_valid_leaves(void);

void
arm64_flush_tlb(void)
{
	unsigned chunk;

	flush_count++;

	/* Notes how many entries the walker could see at this flush, for the publish check of a map. */
	if (map_call) {
		map_flush_count++;
		map_flush_valid = model_valid_leaves();
	}

	/* The records must not say a page is free until the flush has dropped the translations. */
	if (in_call) {
		if (uncached_top != top_before)
			FAIL("the top changed before the TLB flush");
		for (chunk = 0; chunk < ARM64_UNCACHED_CHUNKS; chunk++) {
			if (uncached_room[chunk] != room_before[chunk]) {
				FAIL("the room of chunk %u changed before the TLB flush", chunk);
				break;
			}
		}
	}
	memset(tlb, 0, sizeof(tlb));
}

void
arm64_flush_tlb_pages(uintptr_t address, size_t pages)
{
	(void)address;
	(void)pages;
}

void
hal_dcache_invalidate_range(uintptr_t addr, size_t size)
{
	(void)addr;
	(void)size;
	invalidate_calls++;
}

bool
hal_irq_disable(void)
{
	return false;
}

void
hal_irq_enable(void)
{
}

hal_cpu_id_t
hal_cpu_current(void)
{
	return 0;
}

void
hal_mb(void)
{
}

void
hal_wmb(void)
{
}

int
hal_puts(const char *text)
{
	(void)text;
	return 0;
}

void *
kernel_alloc(size_t size)
{
	return calloc(1, size);
}

void
kernel_free(void *pointer)
{
	free(pointer);
}

size_t
hal_pmem_get_total_size(void)
{
	return pmem_total_size;
}

void *
hal_pmem_to_kernel(hal_physaddr_t paddr)
{
	return table_host(paddr);
}

int
arm64_sync_instruction_stream_part(void *addr, size_t size)
{
	sync_calls++;
	sync_last_address = (uintptr_t)addr;
	sync_last_size = size;
	return (int)((sync_whole_answer >> ((sync_calls - 1U) % 32U)) & 1U);
}

void
arm64_sync_instruction_stream_whole(void)
{
	sync_whole_calls++;
}

int
arm64_isync_holds_for_frame(void)
{
	isync_holds_calls++;
	return isync_holds_answer;
}

void
arm64_publish_tables(void)
{
}

void
arm64_flush_tlb_local(void)
{
}

void
arm64_write_ttbr0(uintptr_t physical)
{
	(void)physical;
}

void
arm64_write_ttbr1(uintptr_t physical)
{
	(void)physical;
}

void
arm64_watch_self_check(void)
{
}

struct arm64_percpu *
arm64_percpu_current(void)
{
	return &percpu_model[0];
}

struct arm64_percpu *
arm64_percpu_get(hal_cpu_id_t cpu)
{
	return &percpu_model[cpu];
}

void
arm64_page_tables_live(void)
{
}

void
arm64_bsp_map_devices(void)
{
}

void
arm64_cons_framebuffer_release(void)
{
}

int
arm64_boot_is_no_map(uint64_t base, uint64_t size)
{
	(void)base;
	(void)size;
	return 0;
}

int
arm64_framebuffer_extent(uint64_t *phys, uint64_t *size)
{
	(void)phys;
	(void)size;
	return 0;
}

void
arm64_framebuffer_move(volatile uint8_t *address, int cached)
{
	(void)address;
	(void)cached;
}

/* ---- The model ---- */

/* One view the test holds: where it starts in the arena and how many pages are still mapped. */
struct view {
	uint64_t first;
	uint64_t pages;
};

#define VIEWS_MAX (ARENA_PAGES + 16U)
static struct view views[VIEWS_MAX];
static unsigned view_count;

/* The next physical page number handed to a view; each view gets its own range. */
static uint64_t next_physical = RAM_BASE;

static uint64_t rng_state = 1;

static uint64_t
rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 7;
	rng_state ^= rng_state << 17;
	return rng_state;
}

static uint64_t
rng_below(uint64_t limit)
{
	return rng() % limit;
}

/* The level-3 table of one chunk, walked from the window's level-0 entry, or NULL. */
static const uint64_t *
model_table(uint64_t chunk)
{
	const uint64_t *level1;
	const uint64_t *level2;
	uint64_t address;
	uint64_t entry;

	address = ARM64_UNCACHED_BASE + chunk * ARM64_UNCACHED_CHUNK_SIZE;
	entry = system_kernel_l0[ARM64_UNCACHED_L0_INDEX];
	if ((entry & PTE_VALID) == 0)
		return NULL;
	level1 = table_host(entry & PTE_ADDR);
	entry = level1[(address >> 30) & 511U];
	if ((entry & PTE_VALID) == 0)
		return NULL;
	level2 = table_host(entry & PTE_ADDR);
	entry = level2[(address >> 21) & 511U];
	if ((entry & PTE_VALID) == 0)
		return NULL;
	return table_host(entry & PTE_ADDR);
}

/* What a view's level-3 entry must hold for a physical page. */
static uint64_t
model_entry(uint64_t physical)
{
	return physical | PAGE_FLAGS | PTE_ATTR(ARM64_ATTR_NORMAL_NC) | PTE_PXN | PTE_UXN;
}

/* The number of valid level-3 entries reachable from the window's level-0 entry. */
static unsigned long
model_valid_leaves(void)
{
	const uint64_t *level3;
	uint64_t chunk;
	unsigned index;
	unsigned long count;

	count = 0;
	for (chunk = 0; chunk < ARM64_UNCACHED_CHUNKS; chunk++) {
		level3 = model_table(chunk);
		if (level3 == NULL)
			continue;
		for (index = 0; index < ARM64_UNCACHED_CHUNK_PAGES; index++) {
			if ((level3[index] & PTE_VALID) != 0)
				count++;
		}
	}
	return count;
}

/* Counts the tables reachable from the window's level-0 entry. */
static unsigned
model_tables(unsigned *level3_count)
{
	const uint64_t *level1;
	const uint64_t *level2;
	uint64_t entry;
	unsigned count;
	unsigned first;
	unsigned second;

	*level3_count = 0;
	entry = system_kernel_l0[ARM64_UNCACHED_L0_INDEX];
	if ((entry & PTE_VALID) == 0)
		return 0;
	count = 1;
	level1 = table_host(entry & PTE_ADDR);
	for (first = 0; first < 512; first++) {
		if ((level1[first] & PTE_VALID) == 0)
			continue;
		count++;
		level2 = table_host(level1[first] & PTE_ADDR);
		for (second = 0; second < 512; second++) {
			if ((level2[second] & PTE_VALID) == 0)
				continue;
			count++;
			(*level3_count)++;
		}
	}
	return count;
}

/* The longest run of pages the model says are free in one chunk. */
static unsigned
model_room(uint64_t chunk)
{
	unsigned index;
	unsigned length;
	unsigned longest;

	longest = 0;
	length = 0;
	for (index = 0; index < ARM64_UNCACHED_CHUNK_PAGES; index++) {
		if (mapped[chunk * ARM64_UNCACHED_CHUNK_PAGES + index] != 0) {
			length = 0;
			continue;
		}
		length++;
		if (length > longest)
			longest = length;
	}
	return longest;
}

/*
 * The first page index of the lowest place the first-fit rule gives a view
 * of some pages, or ARENA_PAGES when the arena has none.  A view of one
 * chunk or less stays in a chunk; a larger one starts at a chunk's start and
 * needs wholly free chunks.
 */
static uint64_t
model_place(uint64_t pages)
{
	uint64_t chunk;
	uint64_t need;
	uint64_t run;
	uint64_t first;
	uint64_t index;
	uint64_t length;

	if (pages <= ARM64_UNCACHED_CHUNK_PAGES) {
		for (chunk = 0; chunk < ARM64_UNCACHED_CHUNKS; chunk++) {
			length = 0;
			for (index = 0; index < ARM64_UNCACHED_CHUNK_PAGES; index++) {
				first = chunk * ARM64_UNCACHED_CHUNK_PAGES + index;
				if (mapped[first] != 0) {
					length = 0;
					continue;
				}
				length++;
				if (length == pages)
					return first + 1 - pages;
			}
		}
		return ARENA_PAGES;
	}
	need = (pages + ARM64_UNCACHED_CHUNK_PAGES - 1) / ARM64_UNCACHED_CHUNK_PAGES;
	for (chunk = 0; chunk + need <= ARM64_UNCACHED_CHUNKS; chunk++) {
		for (run = 0; run < need; run++) {
			if (model_room(chunk + run) != ARM64_UNCACHED_CHUNK_PAGES)
				break;
		}
		if (run == need)
			return chunk * ARM64_UNCACHED_CHUNK_PAGES;
	}
	return ARENA_PAGES;
}

/* A copy of everything a failed or refused call must leave alone. */
struct snapshot {
	uint64_t top;
	uint16_t room[ARM64_UNCACHED_CHUNKS];
	uint64_t entries[ARENA_PAGES];
	unsigned tables;
	unsigned level3;
	unsigned long live;
	uint32_t counter;
};

static void
take_snapshot(struct snapshot *snap)
{
	const uint64_t *level3;
	uint64_t chunk;

	snap->top = uncached_top;
	memcpy(snap->room, uncached_room, sizeof(snap->room));
	for (chunk = 0; chunk < ARM64_UNCACHED_CHUNKS; chunk++) {
		level3 = model_table(chunk);
		if (level3 == NULL)
			memset(&snap->entries[chunk * ARM64_UNCACHED_CHUNK_PAGES], 0, ARM64_UNCACHED_CHUNK_PAGES * sizeof(uint64_t));
		else
			memcpy(&snap->entries[chunk * ARM64_UNCACHED_CHUNK_PAGES], level3, ARM64_UNCACHED_CHUNK_PAGES * sizeof(uint64_t));
	}
	snap->tables = model_tables(&snap->level3);
	snap->live = pmem_live;
	snap->counter = page_table_count;
}

static int
snapshot_same(const struct snapshot *snap)
{
	static struct snapshot now;

	take_snapshot(&now);
	return now.top == snap->top && memcmp(now.room, snap->room, sizeof(now.room)) == 0 &&
	    memcmp(now.entries, snap->entries, sizeof(now.entries)) == 0 &&
	    now.tables == snap->tables && now.live == snap->live && now.counter == snap->counter;
}

/* Checks every property that must hold between two calls. */
static void
check_all(void)
{
	const uint64_t *level3;
	uint64_t chunk;
	uint64_t index;
	uint64_t page;
	uint64_t entry;
	unsigned tables;
	unsigned level3_count;

	/* Every entry is a mapped page's, or invalid; no chunk above the top has a table. */
	for (chunk = 0; chunk < ARM64_UNCACHED_CHUNKS; chunk++) {
		level3 = model_table(chunk);
		if (level3 == NULL && chunk < uncached_top)
			FAIL("chunk %llu below the top has no table", (unsigned long long)chunk);
		if (level3 != NULL && chunk >= uncached_top)
			FAIL("chunk %llu at or above the top has a table", (unsigned long long)chunk);
		for (index = 0; index < ARM64_UNCACHED_CHUNK_PAGES; index++) {
			page = chunk * ARM64_UNCACHED_CHUNK_PAGES + index;
			entry = (level3 == NULL) ? 0 : level3[index];
			if (mapped[page] == 0 && entry != 0)
				FAIL("page %llu is not mapped but its entry is %#llx", (unsigned long long)page, (unsigned long long)entry);
			if (mapped[page] != 0 && entry != model_entry(mapped[page]))
				FAIL("page %llu entry %#llx, wanted %#llx", (unsigned long long)page, (unsigned long long)entry,
				    (unsigned long long)model_entry(mapped[page]));
			if (tlb[page] != 0 && entry != 0 && (entry & PTE_ADDR) != tlb[page])
				FAIL("page %llu has a stale translation for another page", (unsigned long long)page);
		}
		if (chunk < uncached_top && uncached_room[chunk] != model_room(chunk))
			FAIL("room of chunk %llu is %u, entries say %u", (unsigned long long)chunk,
			    (unsigned)uncached_room[chunk], model_room(chunk));
	}

	/* The tables, the counter and the live allocations agree. */
	tables = model_tables(&level3_count);
	if (tables != page_table_count)
		FAIL("tables reachable %u, counter %u", tables, (unsigned)page_table_count);
	if (tables != pmem_live)
		FAIL("tables reachable %u, live allocations %lu", tables, pmem_live);
	if (level3_count != uncached_top)
		FAIL("level-3 tables %u, top %llu", level3_count, (unsigned long long)uncached_top);
	if (tables > tables_max)
		tables_max = tables;
}

/* Marks the pages of a view mapped and returns its physical start. */
static void
model_map(uint64_t first, uint64_t pages, uint64_t physical)
{
	uint64_t index;

	for (index = 0; index < pages; index++) {
		if (mapped[first + index] != 0)
			FAIL("a map returned page %llu, which is in use", (unsigned long long)(first + index));
		mapped[first + index] = physical + index * ARM64_PAGE_SIZE;
	}
}

static void
model_unmap(uint64_t first, uint64_t pages)
{
	uint64_t index;

	for (index = 0; index < pages; index++)
		mapped[first + index] = 0;
}

/* Maps a view of some pages, checks the answer against the model, and records the view. */
static int
do_map(uint64_t pages, int fail_at)
{
	void *address;
	uint64_t first;
	uint64_t expected;
	uint64_t physical;
	uint64_t index;
	unsigned long valid_before;
	int error;
	bool arena_full;

	static struct snapshot before;

	take_snapshot(&before);
	valid_before = model_valid_leaves();
	expected = model_place(pages);
	physical = next_physical;
	pmem_failed = 0;
	pmem_allocs = 0;
	pmem_fail_at = fail_at;
	memcpy(room_before, uncached_room, sizeof(room_before));
	top_before = uncached_top;
	in_call = 1;
	map_call = 1;
	map_flush_count = 0;
	map_flush_valid = 0;
	address = NULL;
	error = hal_pmem_map_uncached(physical, pages * ARM64_PAGE_SIZE, &address);
	map_call = 0;
	in_call = 0;
	pmem_fail_at = -1;
	arena_full = (expected == ARENA_PAGES);

	if (error == HAL_OK) {
		if (pmem_failed)
			FAIL("a map succeeded after an allocation failed");
		first = ((uint64_t)(uintptr_t)address - ARM64_UNCACHED_BASE) / ARM64_PAGE_SIZE;
		if ((uint64_t)(uintptr_t)address < ARM64_UNCACHED_BASE || first + pages > ARENA_PAGES) {
			FAIL("a map returned %p, outside the arena", address);
			return error;
		}

		/* The entries are published to the walker once the whole view is written, before the call returns. */
		if (map_flush_count == 0)
			FAIL("a map returned without a flush that publishes its entries");
		else if (map_flush_valid != valid_before + pages)
			FAIL("the last flush of a map saw %lu valid entries, wanted %lu", map_flush_valid, valid_before + pages);
		if (first != expected)
			FAIL("a map of %llu pages returned page %llu, the lowest place is %llu", (unsigned long long)pages,
			    (unsigned long long)first, (unsigned long long)expected);
		for (index = 0; index < pages; index++) {
			if (tlb[first + index] != 0)
				FAIL("page %llu was handed out again while the second CPU still translated it",
				    (unsigned long long)(first + index));
		}
		model_map(first, pages, physical);
		next_physical += (pages + 1) * ARM64_PAGE_SIZE;
		if (next_physical > RAM_BASE + RAM_SIZE - (UINT64_C(1) << 30))
			next_physical = RAM_BASE;
		if (view_count < VIEWS_MAX) {
			views[view_count].first = first;
			views[view_count].pages = pages;
			view_count++;
		}

		/* The second CPU may use the new view and cache its translations. */
		if (rng_below(4) != 0) {
			for (index = 0; index < pages; index++)
				tlb[first + index] = mapped[first + index];
		}
		map_ok++;
	} else if (error == HAL_ERR_NOMEM) {
		map_nomem++;
		if (!pmem_failed && !arena_full)
			FAIL("a map of %llu pages failed with NOMEM though the arena has a place", (unsigned long long)pages);
		if (!snapshot_same(&before))
			FAIL("a failed map changed the tables, the entries or the records");
	} else {
		FAIL("a map returned %d", error);
	}
	check_all();
	return error;
}

/* Unmaps a range and checks it against the model; expects INVALID when the model says some page is free. */
static int
do_unmap(uint64_t first, uint64_t pages)
{
	static struct snapshot before;
	uint64_t index;
	bool expected_ok;
	int error;

	expected_ok = true;
	for (index = 0; index < pages; index++) {
		if (first + index >= ARENA_PAGES || mapped[first + index] == 0)
			expected_ok = false;
	}
	take_snapshot(&before);
	memcpy(room_before, uncached_room, sizeof(room_before));
	top_before = uncached_top;
	in_call = 1;
	error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE + first * ARM64_PAGE_SIZE),
	    pages * ARM64_PAGE_SIZE);
	in_call = 0;
	if (expected_ok) {
		if (error != HAL_OK)
			FAIL("unmap of %llu pages at %llu returned %d", (unsigned long long)pages, (unsigned long long)first, error);
		else
			model_unmap(first, pages);
		unmap_ok++;
	} else {
		if (error != HAL_ERR_INVALID)
			FAIL("unmap of a range with a hole returned %d", error);
		if (!snapshot_same(&before))
			FAIL("a refused unmap changed the tables, the entries or the records");
		unmap_invalid++;
	}
	check_all();
	return error;
}

/* Removes the view at one slot of the list, or part of it. */
static void
unmap_view_part(unsigned slot, int partial)
{
	struct view view;
	uint64_t offset;
	uint64_t length;

	view = views[slot];
	offset = 0;
	length = view.pages;
	if (partial && view.pages > 1) {
		offset = rng_below(view.pages);
		length = 1 + rng_below(view.pages - offset);
	}
	if (do_unmap(view.first + offset, length) != HAL_OK) {
		/* The list and the model disagree; drop the view so the run goes on. */
		views[slot] = views[view_count - 1];
		view_count--;
		return;
	}

	/* Keeps what is left of the view, in up to two pieces. */
	views[slot] = views[view_count - 1];
	view_count--;
	if (offset != 0 && view_count < VIEWS_MAX) {
		views[view_count].first = view.first;
		views[view_count].pages = offset;
		view_count++;
	}
	if (offset + length < view.pages && view_count < VIEWS_MAX) {
		views[view_count].first = view.first + offset + length;
		views[view_count].pages = view.pages - offset - length;
		view_count++;
	}
}

/* A size of view that favors the edges of a chunk. */
static uint64_t
random_pages(void)
{
	switch (rng_below(8)) {
	case 0:
		return 1 + rng_below(8);
	case 1:
		return 505 + rng_below(16);
	case 2:
		return 1017 + rng_below(16);
	case 3:
		return 1 + rng_below(1100);
	case 4:
		return (rng_below(2) == 0) ? 512 : 1024;
	case 5:
		return 1 + rng_below(64);
	case 6:
		return 250 + rng_below(20);
	default:
		return 1 + rng_below(700);
	}
}

/* A request that must be refused: tries each way a call can be wrong. */
static void
do_bad_request(void)
{
	static struct snapshot before;
	uint64_t first;
	int error;

	take_snapshot(&before);
	first = rng_below(ARENA_PAGES);
	switch (rng_below(9)) {
	case 8:
		/* A live page's address a whole window higher, where the table walk would wrap onto it. */
		if (view_count != 0) {
			first = views[rng_below(view_count)].first;
			error = hal_pmem_unmap_uncached(
			    (void *)(uintptr_t)(ARM64_UNCACHED_BASE + first * ARM64_PAGE_SIZE + ARM64_UNCACHED_SIZE), ARM64_PAGE_SIZE);
			break;
		}
		error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE + ARM64_UNCACHED_SIZE), ARM64_PAGE_SIZE);
		break;
	case 0:
		/* Unaligned address. */
		error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE + first * ARM64_PAGE_SIZE + 8),
		    ARM64_PAGE_SIZE);
		break;
	case 1:
		/* Unaligned size. */
		error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE + first * ARM64_PAGE_SIZE), 100);
		break;
	case 2:
		/* Below the window. */
		error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE - ARM64_PAGE_SIZE), ARM64_PAGE_SIZE);
		break;
	case 3:
		/* Just past the arena. */
		error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE + ARM64_UNCACHED_ARENA_SIZE),
		    ARM64_PAGE_SIZE);
		break;
	case 4:
		/* Runs off the end of the arena. */
		error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE + ARM64_UNCACHED_ARENA_SIZE - ARM64_PAGE_SIZE),
		    2 * ARM64_PAGE_SIZE);
		break;
	case 5:
		/* Far outside, in the part of the window the arena does not use. */
		error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE + ARM64_UNCACHED_SIZE - ARM64_PAGE_SIZE),
		    ARM64_PAGE_SIZE);
		break;
	case 6:
		/* A size that wraps the address space. */
		error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE + ARM64_PAGE_SIZE), (size_t)0 - ARM64_PAGE_SIZE);
		break;
	default:
		/* Empty. */
		error = hal_pmem_unmap_uncached((void *)(uintptr_t)(ARM64_UNCACHED_BASE + first * ARM64_PAGE_SIZE), 0);
		break;
	}
	if (error != HAL_ERR_INVALID)
		FAIL("a bad unmap returned %d", error);
	if (!snapshot_same(&before))
		FAIL("a bad unmap changed something");
	unmap_invalid++;

	/* Bad maps: unaligned, empty, not RAM, no destination. */
	take_snapshot(&before);
	{
		void *address;

		address = NULL;
		if (hal_pmem_map_uncached(RAM_BASE + 8, ARM64_PAGE_SIZE, &address) != HAL_ERR_INVALID)
			FAIL("a map of an unaligned address was taken");
		if (hal_pmem_map_uncached(RAM_BASE, 100, &address) != HAL_ERR_INVALID)
			FAIL("a map of an unaligned size was taken");
		if (hal_pmem_map_uncached(RAM_BASE, 0, &address) != HAL_ERR_INVALID)
			FAIL("an empty map was taken");
		if (hal_pmem_map_uncached(0x1000, ARM64_PAGE_SIZE, &address) != HAL_ERR_INVALID)
			FAIL("a map of memory that is not RAM was taken");
		if (hal_pmem_map_uncached(RAM_BASE, ARM64_PAGE_SIZE, NULL) != HAL_ERR_INVALID)
			FAIL("a map without a destination was taken");
		if (hal_pmem_map_uncached(RAM_BASE, ARM64_UNCACHED_ARENA_SIZE + ARM64_PAGE_SIZE, &address) != HAL_ERR_NOMEM)
			FAIL("a view larger than the arena was not refused with NOMEM");
	}
	if (!snapshot_same(&before))
		FAIL("a bad map changed something");
	map_invalid++;
}

/* Unmaps a short range the model says holds a free page, which must be refused. */
static void
do_hole_unmap(void)
{
	uint64_t first;
	uint64_t pages;
	uint64_t index;
	int hole;

	first = rng_below(ARENA_PAGES - 4);
	pages = 1 + rng_below(4);
	hole = 0;
	for (index = 0; index < pages; index++) {
		if (mapped[first + index] == 0)
			hole = 1;
	}
	if (hole)
		(void)do_unmap(first, pages);
}

/* Runs random operations. */
static void
random_run(unsigned long operations)
{
	unsigned long op;
	unsigned long kind;
	int fail_at;

	for (op = 0; op < operations; op++) {
		kind = rng_below(100);
		if (kind < 52 || view_count == 0) {
			fail_at = -1;
			if (rng_below(6) == 0)
				fail_at = (int)rng_below(4);
			(void)do_map(random_pages(), fail_at);
		} else if (kind < 70) {
			unmap_view_part((unsigned)rng_below(view_count), 0);
		} else if (kind < 90) {
			unmap_view_part((unsigned)rng_below(view_count), 1);
		} else if (kind < 94) {
			/* A range with a hole: a free run, or one that straddles a view's end. */
			do_hole_unmap();
		} else {
			do_bad_request();
		}
	}
}

/* Removes every view the test holds. */
static void
drain(void)
{
	while (view_count != 0)
		unmap_view_part(view_count - 1, 0);
}

/* The arena filled, then refused, then emptied and filled again. */
static void
directed_exhaustion(void)
{
	void *address;
	uint64_t index;

	drain();

	/* One view as large as the arena fits, and the next page does not. */
	if (do_map(ARENA_PAGES, -1) != HAL_OK)
		FAIL("the whole arena could not be mapped as one view");
	if (do_map(1, -1) != HAL_ERR_NOMEM)
		FAIL("a page was mapped in a full arena");
	if (do_map(ARENA_PAGES, -1) != HAL_ERR_NOMEM)
		FAIL("a second whole-arena view was mapped");
	drain();

	/* The same arena in single pages, then freed. */
	for (index = 0; index < ARENA_PAGES; index++) {
		if (do_map(1, -1) != HAL_OK)
			FAIL("page %llu could not be mapped in an arena that has room", (unsigned long long)index);
	}
	if (do_map(1, -1) != HAL_ERR_NOMEM)
		FAIL("a page was mapped in a full arena of single pages");
	drain();
	if (do_map(ARENA_PAGES, -1) != HAL_OK)
		FAIL("the arena could not be mapped again after it was emptied");
	drain();

	/* A hole between two views is not one view's to unmap. */
	if (do_map(4, -1) != HAL_OK || do_map(4, -1) != HAL_OK)
		FAIL("two small views could not be mapped");
	(void)do_unmap(2, 6);
	(void)address;
	drain();
}

/*
 * A map that needs the window's tables made from nothing, refused for want of
 * a page at each place in the series of table allocations: no table is left
 * behind, whichever allocation fails.  Five tables are needed: level 1, level
 * 2 and three of level 3.
 */
static void
directed_table_failures(void)
{
	unsigned fail_at;

	for (fail_at = 0; fail_at < 5; fail_at++) {
		if (do_map(1100, (int)fail_at) != HAL_ERR_NOMEM)
			FAIL("the map did not fail when allocation %u failed", fail_at);
		if (!pmem_failed)
			FAIL("allocation %u was never asked for", fail_at);
		if (page_table_count != 0 || pmem_live != 0)
			FAIL("a refused map left %u tables and %lu pages", (unsigned)page_table_count, pmem_live);
	}
}

/*
 * Addresses a window or more above a live view's are not the view's: the
 * unmap must refuse them and leave the view's entries alone.
 */
static void
directed_outside_arena(void)
{
	static struct snapshot before;
	void *address;
	uint64_t high;

	drain();
	address = NULL;
	if (do_map(3, -1) != HAL_OK)
		FAIL("the view could not be made");
	address = (void *)(uintptr_t)(ARM64_UNCACHED_BASE + views[0].first * ARM64_PAGE_SIZE);
	take_snapshot(&before);
	for (high = ARM64_UNCACHED_ARENA_SIZE; high <= ARM64_UNCACHED_SIZE * 2; high += ARM64_UNCACHED_SIZE / 2) {
		if (hal_pmem_unmap_uncached((void *)((uintptr_t)address + high), ARM64_PAGE_SIZE) != HAL_ERR_INVALID)
			FAIL("an unmap %#llx above a live view was not refused", (unsigned long long)high);
	}
	if (!snapshot_same(&before))
		FAIL("an unmap outside the arena changed something");
	check_all();
	drain();
}

/*
 * Views across the end of a gigabyte of the window (chunk 512 starts the
 * second gigabyte): the map must count the level-2 table of the new
 * gigabyte, take every table before linking any, and leave none behind when
 * an allocation fails, whichever one.
 */
static void
directed_gigabyte_cross(void)
{
	unsigned fail_at;
	uint64_t chunks_below;

	if (!ARENA_BIG)
		return;
	chunks_below = 511;
	drain();

	/* Chunks 0 to 510 in use; a view of chunks 511 to 513 needs a new level-2 table and three level-3 tables. */
	if (do_map(chunks_below * ARM64_UNCACHED_CHUNK_PAGES, -1) != HAL_OK)
		FAIL("the first gigabyte's chunks could not be mapped");
	for (fail_at = 0; fail_at < 4; fail_at++) {
		if (do_map(3 * ARM64_UNCACHED_CHUNK_PAGES, (int)fail_at) != HAL_ERR_NOMEM)
			FAIL("the map across the gigabyte did not fail when allocation %u failed", fail_at);
		if (!pmem_failed)
			FAIL("allocation %u of the map across the gigabyte was never asked for", fail_at);
	}
	if (do_map(3 * ARM64_UNCACHED_CHUNK_PAGES, -1) != HAL_OK)
		FAIL("the map across the gigabyte failed");
	if (uncached_top != 514)
		FAIL("the top is %llu after a view of chunks 511 to 513", (unsigned long long)uncached_top);

	/* The same range again after its view is gone: the tables stay and are used, with none to make. */
	unmap_view_part(view_count - 1, 0);
	if (do_map(2 * ARM64_UNCACHED_CHUNK_PAGES, -1) != HAL_OK)
		FAIL("a view of chunks 511 and 512 could not be made again");

	/* A view of 513 pages takes chunks 513 and 514, and needs the level-3 table of chunk 514 only. */
	if (do_map(ARM64_UNCACHED_CHUNK_PAGES + 1, 0) != HAL_ERR_NOMEM)
		FAIL("a view that needs one table was made though its allocation failed");
	drain();

	/* A page in the first chunk of the third gigabyte (chunk 1024) needs a level-2 and a level-3 table. */
	if (do_map(1024 * ARM64_UNCACHED_CHUNK_PAGES, -1) != HAL_OK)
		FAIL("chunks 0 to 1023 could not be mapped");
	for (fail_at = 0; fail_at < 2; fail_at++) {
		if (do_map(1, (int)fail_at) != HAL_ERR_NOMEM)
			FAIL("a page in the third gigabyte was mapped though allocation %u failed", fail_at);
	}
	if (do_map(1, -1) != HAL_OK)
		FAIL("a page in the third gigabyte could not be mapped");
	drain();

	/* The whole arena as one view, then the same in two views that meet at a gigabyte's end. */
	if (do_map(ARENA_PAGES, -1) != HAL_OK)
		FAIL("the whole arena could not be mapped");
	drain();
	if (do_map(512 * ARM64_UNCACHED_CHUNK_PAGES, -1) != HAL_OK ||
	    do_map(ARENA_PAGES - 512 * ARM64_UNCACHED_CHUNK_PAGES, -1) != HAL_OK)
		FAIL("the two halves of the arena could not be mapped");
	drain();
}

/* One page mapped and unmapped a million times: the tables and the address stay. */
static void
directed_one_page(unsigned long rounds)
{
	void *address;
	void *first_address;
	unsigned long round;
	unsigned tables;
	unsigned level3_count;
	unsigned long counter_first;

	drain();
	first_address = NULL;
	counter_first = 0;
	for (round = 0; round < rounds; round++) {
		address = NULL;
		if (hal_pmem_map_uncached(RAM_BASE, ARM64_PAGE_SIZE, &address) != HAL_OK) {
			FAIL("round %lu: map failed", round);
			return;
		}
		if (round == 0) {
			first_address = address;
			counter_first = page_table_count;
		}
		if (address != first_address)
			FAIL("round %lu: the address changed from %p to %p", round, first_address, address);

		/* The second CPU uses the page every time, so a missing flush would show. */
		tlb[((uint64_t)(uintptr_t)address - ARM64_UNCACHED_BASE) / ARM64_PAGE_SIZE] = RAM_BASE;
		if (hal_pmem_unmap_uncached(address, ARM64_PAGE_SIZE) != HAL_OK) {
			FAIL("round %lu: unmap failed", round);
			return;
		}
		if (tlb[((uint64_t)(uintptr_t)address - ARM64_UNCACHED_BASE) / ARM64_PAGE_SIZE] != 0)
			FAIL("round %lu: the second CPU still translates the unmapped page", round);
		if (round % 100000 == 0 || round + 1 == rounds) {
			tables = model_tables(&level3_count);
			if (tables != 3 || level3_count != 1)
				FAIL("round %lu: %u tables (%u of level 3), wanted 3 and 1", round, tables, level3_count);
			if (page_table_count != counter_first)
				FAIL("round %lu: the table counter moved", round);
			if (uncached_top != 1)
				FAIL("round %lu: the top is %llu", round, (unsigned long long)uncached_top);
		}
	}
	check_all();
}

/* A page and a larger view in turn: the top stays at what the two need. */
static void
directed_small_and_large(unsigned long rounds, unsigned long large_pages, int keep_small)
{
	void *small;
	void *large;
	unsigned long round;
	uint64_t top_first;
	unsigned long tables_first;

	drain();
	top_first = 0;
	tables_first = 0;
	small = NULL;
	if (keep_small) {
		if (hal_pmem_map_uncached(RAM_BASE, ARM64_PAGE_SIZE, &small) != HAL_OK)
			FAIL("the small view could not be made");
	}
	for (round = 0; round < rounds; round++) {
		if (!keep_small) {
			if (hal_pmem_map_uncached(RAM_BASE, ARM64_PAGE_SIZE, &small) != HAL_OK) {
				FAIL("round %lu: small map failed", round);
				return;
			}
		}
		if (hal_pmem_map_uncached(RAM_BASE + (1ULL << 30), large_pages * ARM64_PAGE_SIZE, &large) != HAL_OK) {
			FAIL("round %lu: large map failed", round);
			return;
		}
		if (!keep_small && hal_pmem_unmap_uncached(small, ARM64_PAGE_SIZE) != HAL_OK)
			FAIL("round %lu: small unmap failed", round);
		if (hal_pmem_unmap_uncached(large, large_pages * ARM64_PAGE_SIZE) != HAL_OK)
			FAIL("round %lu: large unmap failed", round);
		if (round == 0) {
			top_first = uncached_top;
			tables_first = page_table_count;
		}
		if (uncached_top != top_first || page_table_count != tables_first) {
			FAIL("round %lu: top %llu (first %llu), tables %u (first %lu)", round,
			    (unsigned long long)uncached_top, (unsigned long long)top_first,
			    (unsigned)page_table_count, tables_first);
			return;
		}
	}
	if (keep_small && hal_pmem_unmap_uncached(small, ARM64_PAGE_SIZE) != HAL_OK)
		FAIL("the small view could not be unmapped");
	check_all();
}

/*
 * Expects a number of instruction stream synchronizations since the counter
 * was cleared, the last one over a range of RAM by the direct map.
 */
static void
expect_syncs(const char *what, unsigned long wanted, hal_physaddr_t paddr, size_t size)
{
	if (sync_calls != wanted) {
		FAIL("%s: %lu synchronizations, wanted %lu", what, sync_calls, wanted);
		return;
	}
	if (wanted != 0 &&
	    (sync_last_address != (uintptr_t)(ARM64_DIRECT_BASE + paddr) || sync_last_size != size))
		FAIL("%s: synchronized %#llx+%zu, wanted %#llx+%zu", what,
		    (unsigned long long)sync_last_address, sync_last_size,
		    (unsigned long long)(ARM64_DIRECT_BASE + paddr), size);
}

/* Synchronizes one range as sync_executable() decides, and counts. */
static void
check_sync_attr(const char *what, uint32_t attr, int holds, unsigned long wanted, unsigned long holds_asked)
{
	sync_calls = 0;
	isync_holds_calls = 0;
	isync_holds_answer = holds;
	sync_executable(RAM_BASE, 2 * ARM64_PAGE_SIZE, attr);
	expect_syncs(what, wanted, RAM_BASE, 2 * ARM64_PAGE_SIZE);
	if (isync_holds_calls != holds_asked)
		FAIL("%s: the cache type was asked %lu times, wanted %lu", what, isync_holds_calls, holds_asked);
}

/*
 * Maps one page of RAM into a user space and counts the synchronizations;
 * a map that succeeds is removed again.
 */
static void
check_sync_map(hal_space_t space, const char *what, uint32_t attr, int holds, unsigned long wanted)
{
	void *address;
	int error;

	address = (void *)(uintptr_t)0x400000U;
	sync_calls = 0;
	isync_holds_answer = holds;
	error = hal_space_map(space, address, RAM_BASE, ARM64_PAGE_SIZE, attr);
	if (error != HAL_OK) {
		FAIL("%s: the map failed with %d", what, error);
		return;
	}
	expect_syncs(what, wanted, RAM_BASE, ARM64_PAGE_SIZE);
	if (hal_space_unmap(space, address, ARM64_PAGE_SIZE) != HAL_OK)
		FAIL("%s: the unmap failed", what);
}

/*
 * The instruction stream of user mappings: who synchronizes, by which
 * address, and when the hint lets it be skipped.  The space made here is
 * gone afterwards, with every table it took.
 */
static void
directed_instruction_stream(void)
{
	hal_space_t space;
	unsigned long live_before;
	unsigned tables_before;
	void *address;

	/* The attributes alone, through the rule every map and prot follows. */
	check_sync_attr("read only", HAL_SPACE_READ, 0, 0, 0);
	check_sync_attr("read and write", HAL_SPACE_READ | HAL_SPACE_WRITE, 0, 0, 0);
	check_sync_attr("hint without execution", HAL_SPACE_READ | HAL_SPACE_ISYNCED, 1, 0, 0);
	check_sync_attr("executable", HAL_SPACE_READ | HAL_SPACE_EXEC, 0, 1, 0);
	check_sync_attr("executable, holds but no hint", HAL_SPACE_READ | HAL_SPACE_EXEC, 1, 1, 0);
	check_sync_attr("executable with the hint, holds",
	    HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_ISYNCED, 1, 0, 1);
	check_sync_attr("executable with the hint, does not hold",
	    HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_ISYNCED, 0, 1, 1);
	check_sync_attr("uncached executable", HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_NOCACHE, 0, 0, 0);
	check_sync_attr("uncached executable with the hint",
	    HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_NOCACHE | HAL_SPACE_ISYNCED, 1, 0, 0);
	check_sync_attr("device executable", HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_DEVICE, 0, 0, 0);
	check_sync_attr("device executable with the hint",
	    HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_DEVICE | HAL_SPACE_ISYNCED, 1, 0, 0);

	/* The same through hal_space_map() and hal_space_prot() of a user space. */
	pmem_total_size = (size_t)(RAM_BASE + RAM_SIZE);
	live_before = pmem_live;
	tables_before = page_table_count;
	space = hal_space_create();
	if (space == NULL) {
		FAIL("no user space could be made");
		pmem_total_size = 0;
		return;
	}
	check_sync_map(space, "map read only", HAL_SPACE_READ, 0, 0);
	check_sync_map(space, "map executable", HAL_SPACE_READ | HAL_SPACE_EXEC, 0, 1);
	check_sync_map(space, "map executable with the hint, holds",
	    HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_ISYNCED, 1, 0);
	check_sync_map(space, "map executable with the hint, does not hold",
	    HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_ISYNCED, 0, 1);
	check_sync_map(space, "map uncached executable", HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_NOCACHE, 0, 0);

	/* Two pages made executable by prot, each synchronized; with the hint and holding, none. */
	address = (void *)(uintptr_t)0x800000U;
	if (hal_space_map(space, address, RAM_BASE, 2 * ARM64_PAGE_SIZE, HAL_SPACE_READ) != HAL_OK) {
		FAIL("the pages for prot could not be mapped");
	} else {
		sync_calls = 0;
		isync_holds_answer = 0;
		if (hal_space_prot(space, address, 2 * ARM64_PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_EXEC) != HAL_OK)
			FAIL("prot to executable failed");
		expect_syncs("prot to executable", 2, RAM_BASE + ARM64_PAGE_SIZE, ARM64_PAGE_SIZE);
		sync_calls = 0;
		isync_holds_answer = 1;
		if (hal_space_prot(space, address, 2 * ARM64_PAGE_SIZE,
		    HAL_SPACE_READ | HAL_SPACE_EXEC | HAL_SPACE_ISYNCED) != HAL_OK)
			FAIL("prot to executable with the hint failed");
		expect_syncs("prot to executable with the hint, holds", 0, RAM_BASE, ARM64_PAGE_SIZE);
		sync_calls = 0;
		if (hal_space_prot(space, address, 2 * ARM64_PAGE_SIZE, HAL_SPACE_READ) != HAL_OK)
			FAIL("prot to read only failed");
		expect_syncs("prot to read only", 0, RAM_BASE, ARM64_PAGE_SIZE);

		/* Caches invalidated whole: once for the two pages, by prot and by map. */
		sync_calls = 0;
		sync_whole_calls = 0;
		isync_holds_answer = 0;
		sync_whole_answer = ~0U;
		if (hal_space_prot(space, address, 2 * ARM64_PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_EXEC) != HAL_OK)
			FAIL("prot to executable, whole, failed");
		expect_syncs("prot to executable, whole", 2, RAM_BASE + ARM64_PAGE_SIZE, ARM64_PAGE_SIZE);
		if (sync_whole_calls != 1)
			FAIL("prot of two pages invalidated whole %lu times, wanted 1", sync_whole_calls);
		sync_whole_calls = 0;
		if (hal_space_prot(space, address, 2 * ARM64_PAGE_SIZE, HAL_SPACE_READ) != HAL_OK ||
		    sync_whole_calls != 0)
			FAIL("prot to read only invalidated whole %lu times", sync_whole_calls);
		sync_calls = 0;
		sync_whole_answer = 1U;
		if (hal_space_prot(space, address, 2 * ARM64_PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_EXEC) != HAL_OK ||
		    sync_whole_calls != 1)
			FAIL("prot whose first page left it invalidated whole %lu times", sync_whole_calls);
		sync_whole_calls = 0;
		sync_whole_answer = 0;
		if (hal_space_prot(space, address, 2 * ARM64_PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_EXEC) != HAL_OK ||
		    sync_whole_calls != 0)
			FAIL("prot by address invalidated whole %lu times", sync_whole_calls);
		if (hal_space_unmap(space, address, 2 * ARM64_PAGE_SIZE) != HAL_OK)
			FAIL("the prot pages could not be unmapped");
	}

	/* A map whose range leaves it invalidates whole once; none without it. */
	sync_whole_answer = ~0U;
	sync_whole_calls = 0;
	check_sync_map(space, "map executable, whole", HAL_SPACE_READ | HAL_SPACE_EXEC, 0, 1);
	if (sync_whole_calls != 1)
		FAIL("an executable map invalidated whole %lu times, wanted 1", sync_whole_calls);
	sync_whole_calls = 0;
	check_sync_map(space, "map read only, whole", HAL_SPACE_READ, 0, 0);
	if (sync_whole_calls != 0)
		FAIL("a map that does not execute invalidated whole %lu times", sync_whole_calls);
	sync_whole_answer = 0;

	/* The space goes with every table it took. */
	hal_space_destroy(space);
	pmem_total_size = 0;
	isync_holds_answer = 0;
	if (pmem_live != live_before || page_table_count != tables_before)
		FAIL("the user space left %lu pages and %u tables (before %lu and %u)",
		    pmem_live, (unsigned)page_table_count, live_before, tables_before);
}

/* The rules drawn from the cache type: the merge of CPUs and what may be skipped. */
static void
directed_cache_type(void)
{
	uint64_t pipt;
	uint64_t vipt;
	uint64_t merged;

	/* RES1, IDC, DIC, lines of 16 words, PIPT; the same with VIPT. */
	pipt = ((uint64_t)1U << 31) | CTR_IDC | CTR_DIC | ((uint64_t)4U << CTR_DMINLINE_SHIFT) | 4U | CTR_L1IP_PIPT;
	vipt = (pipt & ~CTR_L1IP_MASK) | CTR_L1IP_VIPT;

	/* Like types stay as they are. */
	if (arm64_cache_type_merge(pipt, pipt) != pipt)
		FAIL("two PIPT CPUs merged into %#llx", (unsigned long long)arm64_cache_type_merge(pipt, pipt));
	if (arm64_cache_type_merge(vipt, vipt) != vipt)
		FAIL("two VIPT CPUs merged into %#llx", (unsigned long long)arm64_cache_type_merge(vipt, vipt));

	/* A CPU whose instruction cache type differs, whichever comes first, makes it VIPT. */
	merged = arm64_cache_type_merge(pipt, vipt);
	if ((merged & CTR_L1IP_MASK) != CTR_L1IP_VIPT)
		FAIL("PIPT then VIPT merged into L1Ip %#llx", (unsigned long long)(merged & CTR_L1IP_MASK));
	merged = arm64_cache_type_merge(vipt, pipt);
	if ((merged & CTR_L1IP_MASK) != CTR_L1IP_VIPT)
		FAIL("VIPT then PIPT merged into L1Ip %#llx", (unsigned long long)(merged & CTR_L1IP_MASK));
	merged = arm64_cache_type_merge(pipt, pipt & ~CTR_L1IP_MASK);
	if ((merged & CTR_L1IP_MASK) != CTR_L1IP_VIPT)
		FAIL("PIPT then type 0 merged into L1Ip %#llx", (unsigned long long)(merged & CTR_L1IP_MASK));

	/* IDC and DIC stay only if both have them; each line is the smaller. */
	merged = arm64_cache_type_merge(pipt, pipt & ~CTR_IDC);
	if ((merged & CTR_IDC) != 0 || (merged & CTR_DIC) == 0)
		FAIL("IDC or DIC wrong after a CPU without IDC: %#llx", (unsigned long long)merged);
	merged = arm64_cache_type_merge(pipt & ~CTR_DIC, pipt);
	if ((merged & CTR_DIC) != 0 || (merged & CTR_IDC) == 0)
		FAIL("IDC or DIC wrong after a CPU without DIC: %#llx", (unsigned long long)merged);
	merged = arm64_cache_type_merge(pipt, pipt & ~CTR_DIC);
	if ((merged & CTR_DIC) != 0 || (merged & CTR_IDC) == 0)
		FAIL("IDC or DIC wrong after a later CPU without DIC: %#llx", (unsigned long long)merged);
	merged = arm64_cache_type_merge(pipt & ~CTR_IDC, pipt);
	if ((merged & CTR_IDC) != 0 || (merged & CTR_DIC) == 0)
		FAIL("IDC or DIC wrong after a later CPU with IDC: %#llx", (unsigned long long)merged);

	/* A later CPU's smaller instruction line and larger data line: the first goes down, the second stays. */
	merged = arm64_cache_type_merge(pipt, (pipt & ~(CTR_IMINLINE_MASK | CTR_DMINLINE_MASK)) |
	    3U | ((uint64_t)5U << CTR_DMINLINE_SHIFT));
	if ((merged & CTR_IMINLINE_MASK) != 3U ||
	    (merged & CTR_DMINLINE_MASK) != ((uint64_t)4U << CTR_DMINLINE_SHIFT))
		FAIL("the lines merged into %#llx", (unsigned long long)merged);

	/* A later CPU's larger instruction line and smaller data line: the first stays, the second goes down. */
	merged = arm64_cache_type_merge(pipt, (pipt & ~(CTR_IMINLINE_MASK | CTR_DMINLINE_MASK)) |
	    5U | ((uint64_t)3U << CTR_DMINLINE_SHIFT));
	if ((merged & CTR_IMINLINE_MASK) != 4U ||
	    (merged & CTR_DMINLINE_MASK) != ((uint64_t)3U << CTR_DMINLINE_SHIFT))
		FAIL("the lines merged the other way into %#llx", (unsigned long long)merged);

	/* Before every CPU is up, neither IDC, DIC nor PIPT is used. */
	merged = arm64_cache_type_unconfirmed(pipt);
	if ((merged & (CTR_IDC | CTR_DIC)) != 0 || (merged & CTR_L1IP_MASK) != CTR_L1IP_VIPT)
		FAIL("the unconfirmed type is %#llx", (unsigned long long)merged);
	if (arm64_cache_type_isync_holds(merged) ||
	    arm64_cache_type_icache_sync(merged) != ARM64_ICACHE_SYNC_WHOLE)
		FAIL("the unconfirmed type lets a synchronization hold or is not invalidated whole");

	/* DIC needs no invalidation whatever the type; then only PIPT is invalidated by address. */
	if (arm64_cache_type_icache_sync(pipt) != ARM64_ICACHE_SYNC_NONE ||
	    arm64_cache_type_icache_sync(vipt) != ARM64_ICACHE_SYNC_NONE ||
	    arm64_cache_type_icache_sync(pipt & ~CTR_L1IP_MASK) != ARM64_ICACHE_SYNC_NONE)
		FAIL("an instruction cache with DIC is invalidated");
	if (arm64_cache_type_icache_sync(pipt & ~CTR_DIC) != ARM64_ICACHE_SYNC_BY_ADDRESS)
		FAIL("a PIPT instruction cache is not invalidated by address");
	if (arm64_cache_type_icache_sync(vipt & ~CTR_DIC) != ARM64_ICACHE_SYNC_WHOLE ||
	    arm64_cache_type_icache_sync(pipt & ~(CTR_DIC | CTR_L1IP_MASK)) != ARM64_ICACHE_SYNC_WHOLE ||
	    arm64_cache_type_icache_sync((pipt & ~(CTR_DIC | CTR_L1IP_MASK)) | ((uint64_t)1U << 14)) !=
	    ARM64_ICACHE_SYNC_WHOLE)
		FAIL("an instruction cache that is not PIPT is not invalidated whole");
	if (arm64_cache_type_icache_sync(arm64_cache_type_merge(pipt & ~CTR_DIC, vipt & ~CTR_DIC)) !=
	    ARM64_ICACHE_SYNC_WHOLE)
		FAIL("a PIPT and a VIPT CPU are not invalidated whole");
	if (!arm64_cache_type_isync_holds(pipt & ~CTR_DIC))
		FAIL("a synchronization does not hold with PIPT");
	if (!arm64_cache_type_isync_holds(vipt))
		FAIL("a synchronization does not hold with DIC");
	if (arm64_cache_type_isync_holds(vipt & ~CTR_DIC))
		FAIL("a synchronization holds with VIPT and no DIC");
	if (arm64_cache_type_isync_holds(arm64_cache_type_merge(pipt & ~CTR_DIC, vipt & ~CTR_DIC)))
		FAIL("a synchronization holds after a PIPT and a VIPT CPU");

	/* The Raspberry Pi 5's Cortex-A76: PIPT, IDC, no DIC. */
	if (!arm64_cache_type_isync_holds(UINT64_C(0x9444c004)) ||
	    arm64_cache_type_icache_sync(UINT64_C(0x9444c004)) != ARM64_ICACHE_SYNC_BY_ADDRESS)
		FAIL("the Cortex-A76's type does not let a synchronization hold");
}

int
main(int argc, char **argv)
{
	unsigned long operations;
	unsigned long seed;
	void *base;

	seed = (argc > 1) ? strtoul(argv[1], NULL, 0) : 1;
	operations = (argc > 2) ? strtoul(argv[2], NULL, 0) : 3000;
	rng_state = seed * 0x9e3779b97f4a7c15ULL + 1;

	/* The table pages live at a fixed host address, the direct map's view of their physical addresses. */
	base = mmap((void *)TABLE_BASE, (size_t)TABLE_PAGES * ARM64_PAGE_SIZE, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (base != (void *)TABLE_BASE) {
		fprintf(stderr, "cannot map the table arena at %p\n", (void *)TABLE_BASE);
		return 2;
	}

	/* The directed cases run first, while the window has no table, so they see the tables made. */
	check_all();
	directed_table_failures();
	if (ARENA_BIG) {
		/*
		 * Every operation checks the whole arena, so a big arena takes
		 * the cases that need its size and a short random run.
		 */
		directed_gigabyte_cross();
		directed_outside_arena();
		random_run(operations / 8);
		drain();
	} else {
		directed_outside_arena();
		directed_one_page(1000000);
		directed_small_and_large(10000, 768, 0);
		directed_small_and_large(10000, 768, 1);
		directed_small_and_large(10000, 1100, 0);
		random_run(operations);
		drain();
		directed_exhaustion();
		random_run(operations);
		drain();
	}
	directed_cache_type();
	directed_instruction_stream();
	check_all();

	printf("map ok %lu nomem %lu invalid %lu; unmap ok %lu invalid %lu; flushes %lu; tables max %lu; top %llu\n",
	    map_ok, map_nomem, map_invalid, unmap_ok, unmap_invalid, flush_count, tables_max,
	    (unsigned long long)uncached_top);
	if (violations != 0) {
		printf("FAILED: %lu violations\n", violations);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
