/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the page-table bound of src/hal/x86_64/space.c (see
 * hal_space_unmap() in hal.h): the non-root page-table pages of a user space
 * never outlive the mappings beneath them.  When hal_space_unmap() returns,
 * and when hal_space_map() returns whether it succeeded or failed, every
 * table of the space maps at least one present page, and the number of
 * tables is exactly what the mapped pages need.
 *
 * The test includes the real space.c and replaces what is outside the file
 * (the physical allocator, the CPU and APIC services) with a host model.
 * Table pages are host memory and their "physical address" is the host
 * address.  It is a property test: random map and unmap operations over
 * regions that straddle 2 MiB, 1 GiB and 512 GiB boundaries, with
 * allocation failures injected, against a model of the mapped pages.
 * After every operation it checks that
 *   - the tables reachable from the root, the HAL's page-table counter and
 *     the live allocations all agree and equal the number the model's
 *     mapped pages need (the hardware tree is the only record of a space's
 *     tables, so map and unmap allocate no kernel memory);
 *   - each table's present count equals the entries it really holds and is
 *     not zero;
 *   - a failed map changed nothing;
 *   - a table page is freed only after a full shootdown that came after its
 *     parent entry was cleared.  The test models a second CPU that runs the
 *     space, and the shootdown stub notes which pages the root no longer
 *     reaches when a full shootdown of the space is requested.
 *
 * A cleared leaf must also be flushed: a range or full request that covers
 * its address reaches the second CPU after the leaf left the tree, for an
 * unmap and for a map that failed after it set some leaves.  A space whose
 * count of a table is wrong must stop the release of its tables (the
 * hal_fatal stub returns to the test).
 *
 * Directed cases also cover the counts a detached path lowers, a list of
 * detached tables that fills, the pruning of the path of a failed map, the
 * destruction of a space that still holds tables, and many tables at once.
 *
 * Build and run (the mutation script passes the same flags):
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-type-limits -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-space-table-bound-host-test.c \
 *     -o build/amd64-space-table-bound-host-test && \
 *     ./build/amd64-space-table-bound-host-test [SEED [OPERATIONS]]
 */

#define _GNU_SOURCE
#include <asm/prctl.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <hal/hal.h>
#include "../src/hal/x86_64/defs.h"
#include "../src/hal/x86_64/ram-map.h"

/*
 * Table pages live in an arena at a fixed host address, and the physical
 * address of a page is its host address: the direct map then starts at 0.
 */
#undef AMD64_DIRECT_BASE
#define AMD64_DIRECT_BASE 0
#undef AMD64_RAM_BASE
#define AMD64_RAM_BASE UINT64_C(0)

#include "../src/hal/x86_64/space.c"

/* ---- Host model of everything outside space.c ---- */

static unsigned long pmem_live;
static unsigned long kalloc_live;
static unsigned long pmem_allocs;
static unsigned long kalloc_allocs;
static unsigned long kalloc_calls;
static unsigned long kalloc_calls_at_op;
static long pmem_fail_at = -1;
static long kalloc_fail_at = -1;
static int check_free_after_shootdown;
static unsigned long violations;
static unsigned long map_ok, map_nomem, map_invalid, tables_max;
static unsigned long full_shootdowns, range_shootdowns;
static char percpu_area[4096] __attribute__((aligned(4096)));
static char percpu_area1[4096] __attribute__((aligned(4096)));
static struct amd64_space *other_space;
static struct amd64_space *space;

#define FAIL(...) do { \
	fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
	fprintf(stderr, __VA_ARGS__); \
	fprintf(stderr, "\n"); \
	violations++; \
} while (0)

/* Registers the structures the real space.c reaches for. */
char __kernel_rodata_phys_end[1], __kernel_rodata_phys_start[1];
char __kernel_text_phys_end[1], __kernel_text_phys_start[1];
char __kernel_virt_end[1], __kernel_virt_start[1];

/*
 * A test that expects a stop of the HAL arms fatal_jump: hal_fatal() then
 * records the message and returns to the test instead of aborting.
 */
static jmp_buf fatal_jump;
static int fatal_armed;
static char fatal_message[128];

void
hal_fatal(const char *file, int line, const char *message)
{
	if (fatal_armed) {
		fatal_armed = 0;
		snprintf(fatal_message, sizeof(fatal_message), "%s", message);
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

void *
kernel_alloc(size_t size)
{
	void *pointer;

	kalloc_calls++;
	if (kalloc_fail_at >= 0 && (long)kalloc_allocs++ >= kalloc_fail_at)
		return NULL;
	pointer = calloc(1, size);
	if (pointer != NULL)
		kalloc_live++;
	return pointer;
}

void
kernel_free(void *pointer)
{
	if (pointer == NULL)
		return;
	if (kalloc_live == 0)
		FAIL("kernel_free without a live allocation");
	kalloc_live--;
	free(pointer);
}

#define ARENA_BASE ((uintptr_t)0x200000000000ULL)
#define ARENA_PAGES 8192U
static unsigned char arena_used[ARENA_PAGES];

/*
 * Set for a page which a full shootdown of its space found in use but no
 * longer reachable from the root: the page was detached, and every CPU has
 * dropped its cached view of the tree since.
 */
static unsigned char flushed_detached[ARENA_PAGES];

static void dirty_capture_failed_map(void);
static void dirty_note_request(const struct amd64_shootdown_request *request);

int
hal_pmem_alloc(size_t size, size_t align, hal_physaddr_t *block)
{
	unsigned index;

	if (size != PAGE_SIZE || align != PAGE_SIZE)
		FAIL("unexpected allocation %zu/%zu", size, align);
	if (pmem_fail_at >= 0 && (long)pmem_allocs++ >= pmem_fail_at) {
		dirty_capture_failed_map();
		return HAL_ERR_NOMEM;
	}
	for (index = 0; index < ARENA_PAGES; index++) {
		if (!arena_used[index])
			break;
	}
	if (index == ARENA_PAGES)
		return HAL_ERR_NOMEM;
	arena_used[index] = 1;
	flushed_detached[index] = 0;
	memset((void *)(ARENA_BASE + (uintptr_t)index * PAGE_SIZE), 0xa5, PAGE_SIZE);
	pmem_live++;
	*block = (hal_physaddr_t)(ARENA_BASE + (uintptr_t)index * PAGE_SIZE);
	return HAL_OK;
}

int
hal_pmem_free(hal_physaddr_t *block, size_t size)
{
	unsigned index;

	(void)size;

	/* Stops at a page outside the arena before any write to it. */
	if (*block < ARENA_BASE ||
	    *block >= ARENA_BASE + (uint64_t)ARENA_PAGES * PAGE_SIZE ||
	    (*block - ARENA_BASE) % PAGE_SIZE != 0) {
		FAIL("hal_pmem_free of a page outside the arena: %#llx",
		    (unsigned long long)*block);
		return HAL_OK;
	}
	index = (unsigned)((*block - ARENA_BASE) / PAGE_SIZE);
	if (pmem_live == 0 || !arena_used[index]) {
		FAIL("hal_pmem_free of a page that is not live");
		return HAL_OK;
	}
	arena_used[index] = 0;
	if (check_free_after_shootdown && !flushed_detached[index])
		FAIL("page table freed without a full shootdown after its parent entry was cleared");
	flushed_detached[index] = 0;
	pmem_live--;
	/* Poisons the page, so a walk that still reaches it finds garbage. */
	memset((void *)(uintptr_t)*block, 0xdd, PAGE_SIZE);
	*block = 0;
	return HAL_OK;
}

void *
hal_pmem_to_kernel(hal_physaddr_t paddr)
{
	return (void *)(uintptr_t)paddr;
}

int
amd64_ram_lookup(const struct amd64_ram_builder *builder, uint64_t physical, uint64_t *entry)
{
	(void)builder;
	(void)physical;
	*entry = AMD64_PTE_WRITE;
	return 1;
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

hal_cpu_id_t
hal_cpu_count(void)
{
	return 2;
}

/* Both CPUs are ready: CPU 0 runs the code, CPU 1 is a model of a remote CPU. */
void
hal_cpu_ready_mask(struct hal_cpu_mask *result)
{
	memset(result, 0, sizeof(*result));
	hal_cpu_mask_set(result, 0);
	hal_cpu_mask_set(result, 1);
}

struct amd64_percpu *
amd64_percpu_current(void)
{
	return (struct amd64_percpu *)percpu_area;
}

struct amd64_percpu *
amd64_percpu_get(hal_cpu_id_t cpu)
{
	return (struct amd64_percpu *)(cpu == 0 ? percpu_area : percpu_area1);
}

uint32_t
amd64_smp_apic_id(hal_cpu_id_t cpu)
{
	return cpu;
}

/* Marks the page-table page behind an entry, when the entry is present. */
static int
mark_table(uint64_t entry, unsigned char *seen)
{
	uint64_t physical;
	unsigned index;

	if (!(entry & AMD64_PTE_PRESENT))
		return 0;
	physical = entry & AMD64_PTE_ADDR_MASK;
	if (physical < ARENA_BASE ||
	    physical >= ARENA_BASE + (uint64_t)ARENA_PAGES * PAGE_SIZE) {
		FAIL("tree entry %#llx points outside the arena", (unsigned long long)entry);
		return 0;
	}
	index = (unsigned)((physical - ARENA_BASE) / PAGE_SIZE);
	if (!arena_used[index]) {
		FAIL("tree entry points at a page that is not live");
		return 0;
	}
	seen[index] = 1;
	return 1;
}

/* Marks the pages the root of a space reaches, without reading a leaf table. */
static void
mark_reachable(const struct amd64_space *sp, unsigned char *seen)
{
	const uint64_t *pdpt;
	const uint64_t *pd;
	unsigned first, second, third;

	seen[(sp->pml4_paddr - ARENA_BASE) / PAGE_SIZE] = 1;
	for (first = 0; first < 256U; first++) {
		if (!mark_table(sp->pml4[first], seen))
			continue;
		pdpt = (const uint64_t *)(uintptr_t)(sp->pml4[first] & AMD64_PTE_ADDR_MASK);
		for (second = 0; second < 512U; second++) {
			if (!mark_table(pdpt[second], seen))
				continue;
			pd = (const uint64_t *)(uintptr_t)(pdpt[second] & AMD64_PTE_ADDR_MASK);
			for (third = 0; third < 512U; third++)
				(void)mark_table(pd[third], seen);
		}
	}
}

/*
 * The second CPU acknowledges at once.  A full shootdown of a space (no
 * range, not global) is the point after which no CPU holds the old tree:
 * every page in use that no space reaches any more is then safe to free.
 */
int
amd64_lapic_send_vector(uint32_t apic_id, uint8_t vector)
{
	static unsigned char seen[ARENA_PAGES];
	struct amd64_shootdown_request *request;
	unsigned slot;
	unsigned index;

	(void)vector;
	for (slot = 0; slot < AMD64_SHOOTDOWN_REQUESTS; slot++) {
		request = &shootdowns[slot];
		if (request->active != 1U ||
		    (request->pending & ((uint64_t)1U << apic_id)) == 0) {
			continue;
		}
		dirty_note_request(request);
		if (request->vaddr == NULL && request->global == 0) {
			full_shootdowns++;
			memset(seen, 0, sizeof(seen));
			mark_reachable(request->space, seen);
			if (other_space != NULL && other_space != request->space)
				mark_reachable(other_space, seen);
			if (space != NULL && space != request->space)
				mark_reachable(space, seen);
			for (index = 0; index < ARENA_PAGES; index++) {
				if (arena_used[index] && !seen[index])
					flushed_detached[index] = 1;
			}
		} else {
			range_shootdowns++;
		}
		(void)__atomic_fetch_and(&request->pending,
		    ~((uint64_t)1U << apic_id), __ATOMIC_RELEASE);
	}
	return HAL_OK;
}

void
asm_flush_tlb(void)
{
}

/* Every other symbol space.c names is only reached by code this test does not run. */
/* Trapping stand-ins: ud2 stops the test if one of them is ever reached. */
#define UNUSED_STUB(name) \
	__asm__(".text\n.globl " #name "\n" #name ":\n\tud2\n")
UNUSED_STUB(name);
UNUSED_STUB(amd64_acpi_window_init);
UNUSED_STUB(amd64_acpi_window_reserve);
UNUSED_STUB(amd64_early_reservation);
UNUSED_STUB(amd64_early_table_page);
UNUSED_STUB(amd64_framebuffer_map);
UNUSED_STUB(amd64_irq_ack_begin);
UNUSED_STUB(amd64_kernel_image);
UNUSED_STUB(amd64_kernel_image_owns);
UNUSED_STUB(amd64_ram_map);
UNUSED_STUB(asm_get_cr4);
UNUSED_STUB(asm_load_cr3);
UNUSED_STUB(asm_load_cr4);
UNUSED_STUB(asm_read_msr);
UNUSED_STUB(asm_write_msr);
UNUSED_STUB(bsp_boot_framebuffer);
UNUSED_STUB(bsp_mem_attributes);
UNUSED_STUB(bsp_memory_source);
UNUSED_STUB(bsp_mem_range);
UNUSED_STUB(bsp_mem_range_count);
UNUSED_STUB(bsp_physical_range_mappable);
UNUSED_STUB(amd64_hal_debugf);
UNUSED_STUB(hal_irq_send_eoi);
UNUSED_STUB(hal_printf);
UNUSED_STUB(hal_puts);
UNUSED_STUB(kernel_putc);
UNUSED_STUB(pcat_cons_framebuffer_release);
UNUSED_STUB(pcat_cons_paging_ready);

/* ---- Model ---- */

#define REGIONS 5U
#define REGION_PAGES 1300U

/* Each region starts a little below a boundary, so its pages straddle it. */
static const uintptr_t region_base[REGIONS] = {
	0x00001000U,
	0x200000U * 3U - 100U * PAGE_SIZE,
	0x40000000U - 600U * PAGE_SIZE,
	0x8000000000ULL - 700U * PAGE_SIZE,
	0x7f0000000000ULL - 1025U * PAGE_SIZE,
};

static unsigned char mapped[REGIONS][REGION_PAGES];
static hal_physaddr_t sentinel_pml4;

static uintptr_t
page_address(unsigned region, unsigned page)
{
	return region_base[region] + (uintptr_t)page * PAGE_SIZE;
}

/*
 * Leaves cleared by an operation and not yet flushed.  A leaf is flushed
 * when a request that covers its address (a range over it, or a full one)
 * reaches the second CPU at a time when the leaf is no longer present in
 * the tree: a request sent before the leaf was cleared does not count.
 * Every cleared leaf must be flushed when the operation returns.
 */
struct dirty_page {
	unsigned region;
	unsigned page;
	int flushed;
};

static struct dirty_page dirty[REGIONS * REGION_PAGES];
static unsigned dirty_count;
static unsigned char dirty_marked[REGIONS][REGION_PAGES];
static int track_map_active;
static unsigned track_map_region, track_map_first, track_map_count;

/* Tells whether the tree of a space holds a present leaf for an address. */
static int
leaf_present(const struct amd64_space *sp, uintptr_t address)
{
	const uint64_t *pdpt;
	const uint64_t *pd;
	const uint64_t *pt;
	uint64_t entry;

	entry = sp->pml4[(address >> 39) & 511U];
	if (!(entry & AMD64_PTE_PRESENT))
		return 0;
	pdpt = (const uint64_t *)(uintptr_t)(entry & AMD64_PTE_ADDR_MASK);
	entry = pdpt[(address >> 30) & 511U];
	if (!(entry & AMD64_PTE_PRESENT))
		return 0;
	pd = (const uint64_t *)(uintptr_t)(entry & AMD64_PTE_ADDR_MASK);
	entry = pd[(address >> 21) & 511U];
	if (!(entry & AMD64_PTE_PRESENT))
		return 0;
	pt = (const uint64_t *)(uintptr_t)(entry & AMD64_PTE_ADDR_MASK);
	return (pt[(address >> 12) & 511U] & AMD64_PTE_PRESENT) != 0;
}

static void
dirty_add(unsigned region, unsigned page)
{
	if (dirty_marked[region][page])
		return;
	dirty_marked[region][page] = 1;
	dirty[dirty_count].region = region;
	dirty[dirty_count].page = page;
	dirty[dirty_count].flushed = 0;
	dirty_count++;
}

/* A shootdown request reached the second CPU: flushes the covered leaves that are gone. */
static void
dirty_note_request(const struct amd64_shootdown_request *request)
{
	uintptr_t address;
	unsigned index;
	int covered;

	if (request->space != space)
		return;
	for (index = 0; index < dirty_count; index++) {
		if (dirty[index].flushed)
			continue;
		address = page_address(dirty[index].region, dirty[index].page);
		covered = request->vaddr == NULL ||
		    ((uintptr_t)request->vaddr <= address &&
		    address < (uintptr_t)request->vaddr + request->size);
		if (covered && !leaf_present(space, address))
			dirty[index].flushed = 1;
	}
}

/* Notes the leaves the model holds in a range, which an unmap is about to clear. */
static void
dirty_begin_unmap(unsigned region, unsigned first, unsigned count)
{
	unsigned index;

	for (index = 0; index < count; index++) {
		if (mapped[region][first + index])
			dirty_add(region, first + index);
	}
}

/* A map fails: the leaves it set so far are about to be rolled back. */
static void
dirty_capture_failed_map(void)
{
	unsigned index;

	if (!track_map_active)
		return;
	for (index = 0; index < track_map_count; index++) {
		if (!mapped[track_map_region][track_map_first + index] &&
		    leaf_present(space, page_address(track_map_region, track_map_first + index))) {
			dirty_add(track_map_region, track_map_first + index);
		}
	}
}

/* Requires that every cleared leaf was flushed, then forgets them. */
static void
dirty_check(const char *what)
{
	unsigned index;

	for (index = 0; index < dirty_count; index++) {
		if (!dirty[index].flushed) {
			FAIL("%s: no shootdown after the leaf of region %u page %u was cleared",
			    what, dirty[index].region, dirty[index].page);
		}
		dirty_marked[dirty[index].region][dirty[index].page] = 0;
	}
	dirty_count = 0;
}

/* Counts the distinct spans at one level the mapped pages fall in. */
static unsigned long
needed_tables(unsigned shift)
{
	unsigned long count;
	unsigned region;
	unsigned page;
	uintptr_t previous;
	uintptr_t current;
	unsigned long total;

	/* Each region is ascending, and regions are far apart: compare neighbours. */
	count = 0;
	total = 0;
	previous = 0;
	for (region = 0; region < REGIONS; region++) {
		for (page = 0; page < REGION_PAGES; page++) {
			if (!mapped[region][page])
				continue;
			current = page_address(region, page) >> shift;
			if (total == 0 || current != previous)
				count++;
			previous = current;
			total++;
		}
	}
	return count;
}

/* Counts the present entries of a table, and checks the entry's count. */
static unsigned
real_entries(const uint64_t *table)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < 512U; index++) {
		if (table[index] & AMD64_PTE_PRESENT)
			count++;
	}
	return count;
}

/* Walks the hardware tree below one entry; returns the tables found. */
static unsigned long
check_subtree(const uint64_t *table, unsigned level, uintptr_t base, unsigned long *leaves)
{
	unsigned long tables;
	unsigned index;
	uint64_t entry;
	const uint64_t *child;
	unsigned shift;

	/* level 0: table is the root; 3: table is a leaf table. */
	tables = 0;
	shift = 39U - 9U * level;
	for (index = 0; index < 512U; index++) {
		entry = table[index];
		if (level == 0 && index >= 256U)
			break;
		if (!(entry & AMD64_PTE_PRESENT))
			continue;
		if (level == 3) {
			(*leaves)++;
			continue;
		}
		child = (const uint64_t *)(uintptr_t)(entry & AMD64_PTE_ADDR_MASK);
		tables++;
		if (real_entries(child) == 0)
			FAIL("empty table at level %u base %#lx", level + 1, (unsigned long)(base + ((uintptr_t)index << shift)));
		if (table_count_get(&table[index]) != real_entries(child)) {
			FAIL("count %u but %u entries, level %u base %#lx",
			    table_count_get(&table[index]), real_entries(child),
			    level + 1, (unsigned long)(base + ((uintptr_t)index << shift)));
		}
		tables += check_subtree(child, level + 1,
		    base + ((uintptr_t)index << shift), leaves);
	}
	return tables;
}

static void
verify(const char *what, unsigned long step)
{
	unsigned long expected;
	unsigned long reachable;
	unsigned long leaves;
	unsigned long model_leaves;
	unsigned region;
	unsigned index;
	uint64_t *leaf;
	unsigned long before;

	before = violations;
	expected = needed_tables(39) + needed_tables(30) + needed_tables(21);
	leaves = 0;
	reachable = check_subtree(space->pml4, 0, 0, &leaves);
	model_leaves = 0;
	for (region = 0; region < REGIONS; region++) {
		for (index = 0; index < REGION_PAGES; index++) {
			leaf = walk_leaf(space, page_address(region, index), 0, NULL);
			if (mapped[region][index]) {
				model_leaves++;
				if (leaf == NULL || !(*leaf & AMD64_PTE_PRESENT))
					FAIL("page %u/%u not mapped", region, index);
			} else if (leaf != NULL && (*leaf & AMD64_PTE_PRESENT)) {
				FAIL("page %u/%u mapped but not in the model", region, index);
			}
		}
	}
	if (reachable != expected)
		FAIL("%lu tables reachable, the model's pages need %lu", reachable, expected);
	if (page_table_count != expected)
		FAIL("page_table_count %u, expected %lu", page_table_count, expected);
	if (pmem_live != expected + 1U)
		FAIL("%lu physical pages live, expected %lu", pmem_live, expected + 1U);
	if (kalloc_live != 1U)
		FAIL("%lu kernel allocations live, expected only the space record", kalloc_live);
	if (leaves != model_leaves)
		FAIL("%lu leaves in the tree, %lu in the model", leaves, model_leaves);
	if (violations != before) {
		fprintf(stderr, "  after %s (step %lu)\n", what, step);
		exit(1);
	}
}

static uint64_t rng_state;

static uint64_t
rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 7;
	rng_state ^= rng_state << 17;
	return rng_state;
}

static void
begin_op(void)
{
	kalloc_calls_at_op = kalloc_calls;
	check_free_after_shootdown = 1;
}

static void
end_op(void)
{
	if (kalloc_calls != kalloc_calls_at_op)
		FAIL("map or unmap called kernel_alloc %lu times", kalloc_calls - kalloc_calls_at_op);
	check_free_after_shootdown = 0;
	pmem_fail_at = -1;
	kalloc_fail_at = -1;
	pmem_allocs = 0;
	kalloc_allocs = 0;
}

static int
do_map(unsigned region, unsigned first, unsigned count, int inject)
{
	unsigned index;
	int overlap;
	int result;
	int expect;

	overlap = 0;
	for (index = 0; index < count; index++) {
		if (mapped[region][first + index])
			overlap = 1;
	}
	if (inject == 1)
		pmem_fail_at = (long)(rng() % 6U);
	/* A failing kernel_alloc must change nothing: map and unmap never call it. */
	if (inject == 2)
		kalloc_fail_at = 0;
	track_map_active = inject == 1;
	track_map_region = region;
	track_map_first = first;
	track_map_count = count;
	begin_op();
	result = hal_space_map(space, (void *)page_address(region, first),
	    0x1000000U + first * PAGE_SIZE, (size_t)count * PAGE_SIZE,
	    HAL_SPACE_READ | HAL_SPACE_WRITE);
	end_op();
	track_map_active = 0;
	dirty_check("map");
	expect = overlap ? HAL_ERR_INVALID : HAL_OK;
	if (result == HAL_OK && expect != HAL_OK)
		FAIL("map over a mapped page succeeded");
	if (result == HAL_ERR_NOMEM && inject != 1)
		FAIL("map failed without an injected page allocation failure");
	if (result == HAL_OK)
		map_ok++;
	else if (result == HAL_ERR_NOMEM)
		map_nomem++;
	else
		map_invalid++;
	if (page_table_count > tables_max)
		tables_max = page_table_count;
	if (result == HAL_OK) {
		for (index = 0; index < count; index++)
			mapped[region][first + index] = 1;
	} else if (result != HAL_ERR_NOMEM && result != expect) {
		FAIL("map returned %d", result);
	}
	return result;
}

static void
do_unmap(unsigned region, unsigned first, unsigned count)
{
	unsigned index;
	int result;

	dirty_begin_unmap(region, first, count);
	begin_op();
	result = hal_space_unmap(space, (void *)page_address(region, first),
	    (size_t)count * PAGE_SIZE);
	end_op();
	dirty_check("unmap");
	if (result != HAL_OK)
		FAIL("unmap returned %d", result);
	for (index = 0; index < count; index++)
		mapped[region][first + index] = 0;
}

static void directed_counts(unsigned long *step);
static void directed_batch(void);
static void directed_failed_path(void);
static void directed_destroy(void);
static void directed_destroy_counts(void);
static void directed_scale(void);

/* Directed cases: the sparse pattern the old code left tables behind for. */
static void
directed(void)
{
	unsigned long expect;
	unsigned long step;
	unsigned long fail_at;
	int result;

	step = 0;
	memset(mapped, 0, sizeof(mapped));

	/* One page in, the same page out: no table is left. */
	do_map(0, 5, 1, 0);
	verify("map one page", step++);
	if (page_table_count != 3U)
		FAIL("one page needs 3 tables, found %u", page_table_count);
	do_unmap(0, 5, 1);
	verify("unmap one page", step++);
	if (page_table_count != 0U)
		FAIL("a table was left after the only page left: %u", page_table_count);

	/* Two pages in one leaf table: the table goes with the second one. */
	do_map(0, 5, 1, 0);
	do_map(0, 6, 1, 0);
	do_unmap(0, 5, 1);
	verify("unmap first of two", step++);
	if (page_table_count != 3U)
		FAIL("the table left early: %u", page_table_count);
	do_unmap(0, 6, 1);
	verify("unmap second of two", step++);
	if (page_table_count != 0U)
		FAIL("tables left: %u", page_table_count);

	/* A range over the 1 GiB boundary, then one page at a time out of it. */
	do_map(1, 0, 1200, 0);
	verify("map across 1 GiB", step++);
	do_unmap(1, 100, 1);
	verify("unmap one inside", step++);
	do_unmap(1, 0, 1200);
	verify("unmap all", step++);
	if (page_table_count != 0U)
		FAIL("tables left after unmapping all: %u", page_table_count);

	/* A request over the range with a hole; the unmap of the hole clears nothing. */
	do_unmap(2, 10, 20);
	verify("unmap of nothing", step++);

	directed_counts(&step);
	directed_batch();
	verify("batch", step++);
	directed_failed_path();
	verify("failed first page", step++);
	directed_scale();
	verify("scale", step++);
	directed_destroy();
	verify("destroy of a second space", step++);
	directed_destroy_counts();
	verify("destroy with a wrong count", step++);

	/* Each allocation of a map that crosses table levels fails in turn. */
	for (fail_at = 0; fail_at < 12; fail_at++) {
		pmem_fail_at = (long)fail_at;
		begin_op();
		result = hal_space_map(space, (void *)page_address(2, 500),
		    0x1000000U, 400U * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
		end_op();
		if (result == HAL_OK) {
			expect = 1;
			do_unmap(2, 500, 400);
			(void)expect;
		}
		verify("map failing at each allocation (pmem)", step++);
		if (result != HAL_OK && page_table_count != 0U)
			FAIL("failed map left %u tables at %lu", page_table_count, fail_at);
		/* A kernel_alloc failure is not an input of map: it must succeed. */
		kalloc_fail_at = 0;
		begin_op();
		result = hal_space_map(space, (void *)page_address(3, 500),
		    0x1000000U, 400U * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
		end_op();
		if (result != HAL_OK)
			FAIL("map failed with only kernel_alloc failing: %d", result);
		else
			do_unmap(3, 500, 400);
		verify("map with kernel_alloc failing", step++);
	}
}

/* Reads the number of live tables and pages, for before-and-after checks. */
struct snapshot {
	unsigned tables;
	unsigned long pages;
	unsigned long records;
};

static struct snapshot
snapshot(void)
{
	struct snapshot value;

	value.tables = page_table_count;
	value.pages = pmem_live;
	value.records = kalloc_live;
	return value;
}

static void
expect_delta(const char *what, struct snapshot before, int tables)
{
	if ((int)page_table_count - (int)before.tables != tables) {
		FAIL("%s: %d tables changed, expected %d", what,
		    (int)page_table_count - (int)before.tables, tables);
	}
	if ((long)pmem_live - (long)before.pages != tables)
		FAIL("%s: %ld pages changed, expected %d", what, (long)pmem_live - (long)before.pages, tables);
	if (kalloc_live != before.records)
		FAIL("%s: kernel allocations changed", what);
}

/* How many tables does each unmap return when a path empties from the bottom. */
static void
directed_counts(unsigned long *step)
{
	struct snapshot before;

	before = snapshot();

	/* Two leaf tables under one directory: the first unmap returns one. */
	do_map(1, 0, 1, 0);
	do_map(1, 100, 1, 0);
	expect_delta("two leaf tables", before, 4);
	verify("two leaf tables", (*step)++);
	do_unmap(1, 0, 1);
	expect_delta("one of two leaf tables", before, 3);
	verify("one of two leaf tables", (*step)++);
	do_unmap(1, 100, 1);
	expect_delta("last leaf table", before, 0);
	verify("last leaf table", (*step)++);

	/* Two directories under one level-3 table: 2 tables go with the first. */
	do_map(2, 0, 1, 0);
	do_map(2, 700, 1, 0);
	expect_delta("two directories", before, 5);
	verify("two directories", (*step)++);
	do_unmap(2, 700, 1);
	expect_delta("one of two directories", before, 3);
	verify("one of two directories", (*step)++);
	do_unmap(2, 0, 1);
	expect_delta("last directory", before, 0);
	verify("last directory", (*step)++);

	/* Two level-3 tables: the unmap of the second returns all 3 of its path. */
	do_map(3, 0, 1, 0);
	do_map(3, 700, 1, 0);
	expect_delta("two level-3 tables", before, 6);
	verify("two level-3 tables", (*step)++);
	do_unmap(3, 700, 1);
	expect_delta("one of two level-3 tables", before, 3);
	verify("one of two level-3 tables", (*step)++);
	do_unmap(3, 0, 1);
	expect_delta("last level-3 table", before, 0);
	verify("last level-3 table", (*step)++);
}

/* Addresses outside the model's regions, for cases that do not use verify(). */
#define FAR_BASE 0x100000000000ULL
#define FAR_BASE_D3 0x400000000000ULL
#define FAR_BASE_D5 0x500000000000ULL

/* A list of detached tables that fills: one full shootdown per batch. */
static void
directed_batch(void)
{
	struct snapshot before;
	unsigned long full_before;
	uintptr_t base;
	unsigned index;
	int result;

	before = snapshot();

	/* 40 leaf tables over a 1 GiB boundary: 40 + 2 directories + 1 level-3 table. */
	base = (uintptr_t)FAR_BASE + 0x40000000U - 20U * 0x200000U;
	for (index = 0; index < 40U; index++) {
		result = hal_space_map(space, (void *)(base + (uintptr_t)index * 0x200000U),
		    0x1000000U, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
		if (result != HAL_OK)
			FAIL("batch map %u returned %d", index, result);
	}
	expect_delta("batch map", before, 43);

	full_before = full_shootdowns;
	begin_op();
	result = hal_space_unmap(space, (void *)base, 39U * 0x200000U + PAGE_SIZE);
	end_op();
	if (result != HAL_OK)
		FAIL("batch unmap returned %d", result);
	expect_delta("batch unmap", before, 0);
	if (full_shootdowns - full_before < 3U) {
		FAIL("43 tables went with %lu full shootdowns, expected at least 3",
		    full_shootdowns - full_before);
	}
}

/* A failed map prunes the upper tables of the path it could not finish. */
static void
directed_failed_path(void)
{
	struct snapshot before;
	long fail_at;
	int result;

	before = snapshot();
	for (fail_at = 0; fail_at < 4; fail_at++) {
		pmem_fail_at = fail_at;
		begin_op();
		result = hal_space_map(space, (void *)(uintptr_t)FAR_BASE_D3,
		    0x1000000U, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
		end_op();
		if (fail_at < 3) {
			if (result != HAL_ERR_NOMEM)
				FAIL("map with allocation %ld failing returned %d", fail_at, result);
			expect_delta("failed first-page map", before, 0);
		} else {
			if (result != HAL_OK)
				FAIL("map with no failing allocation returned %d", result);
			expect_delta("map of a fresh path", before, 3);
			begin_op();
			result = hal_space_unmap(space, (void *)(uintptr_t)FAR_BASE_D3, PAGE_SIZE);
			end_op();
			expect_delta("unmap of a fresh path", before, 0);
		}
	}
}

/* Destroys a space that still holds tables, next to a page that is not one. */
static void
directed_destroy(void)
{
	/* The last page of the arena, which no table uses: not live, so freeing it is caught. */
	uint64_t *guard_page = (uint64_t *)(ARENA_BASE + (uintptr_t)(ARENA_PAGES - 1U) * PAGE_SIZE);
	struct snapshot before;
	unsigned region;
	unsigned index;
	int result;
	static const unsigned pages[] = { 0, 1, 300, 511, 512, 700, 1299 };

	before = snapshot();
	other_space = hal_space_create();
	if (other_space == NULL) {
		FAIL("second space was not created");
		return;
	}
	for (region = 0; region < REGIONS; region++) {
		for (index = 0; index < sizeof(pages) / sizeof(pages[0]); index++) {
			result = hal_space_map(other_space,
			    (void *)page_address(region, pages[index]),
			    0x1000000U, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
			if (result != HAL_OK)
				FAIL("second space map returned %d", result);
		}
	}

	/* An entry the destroy must not follow: the upper half is not user tables. */
	if (arena_used[ARENA_PAGES - 1U])
		FAIL("the guard page is in use");
	other_space->pml4[300] = (uint64_t)(uintptr_t)guard_page |
	    AMD64_PTE_PRESENT | AMD64_PTE_WRITE;
	hal_space_destroy(other_space);
	other_space = NULL;
	if (page_table_count != before.tables)
		FAIL("destroy left %d tables", (int)page_table_count - (int)before.tables);
	if (pmem_live != before.pages)
		FAIL("destroy left %ld pages", (long)pmem_live - (long)before.pages);
	if (kalloc_live != before.records)
		FAIL("destroy left %ld records", (long)kalloc_live - (long)before.records);
}

/*
 * A space whose present count of a table is wrong: the release of its tables
 * stops with a message instead of freeing on a count it cannot trust.  The
 * test then repairs the space and destroys it.
 */
static void
directed_destroy_counts(void)
{
	struct snapshot before;
	uint64_t *pdpt;
	uint64_t *pd;
	volatile int variant;
	int stopped;
	unsigned pml4_index;

	before = snapshot();
	for (variant = 0; variant < 2; variant++) {
		other_space = hal_space_create();
		if (other_space == NULL) {
			FAIL("count test: space was not created");
			return;
		}
		if (hal_space_map(other_space, (void *)page_address(0, 5), 0x1000000U,
		    PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE) != HAL_OK) {
			FAIL("count test: map failed");
			return;
		}
		pml4_index = (unsigned)((page_address(0, 5) >> 39) & 511U);
		pdpt = (uint64_t *)(uintptr_t)(other_space->pml4[pml4_index] & AMD64_PTE_ADDR_MASK);
		pd = (uint64_t *)(uintptr_t)(pdpt[0] & AMD64_PTE_ADDR_MASK);

		/* Variant 0 breaks the count of the directory, variant 1 that of the level-3 table. */
		if (variant == 0)
			table_count_adjust(&pdpt[0], 1);
		else
			table_count_adjust(&other_space->pml4[pml4_index], 1);

		fatal_message[0] = '\0';
		stopped = 0;
		if (setjmp(fatal_jump) == 0) {
			fatal_armed = 1;
			free_user_tables(other_space);
			fatal_armed = 0;
		} else {
			stopped = 1;
		}
		if (!stopped || strstr(fatal_message, "count mismatch") == NULL) {
			FAIL("a wrong count of variant %d did not stop the release (%s)",
			    variant, fatal_message);
			return;
		}

		/*
		 * Repairs the part the stopped release had already freed: the
		 * leaf table (and in variant 1 the directory) is gone, so its
		 * entry is cleared and the count below it set to what is left.
		 */
		if (variant == 0) {
			pd[(page_address(0, 5) >> 21) & 511U] = 0;
			table_count_adjust(&pdpt[0], -2);
		} else {
			pdpt[0] = 0;
			table_count_adjust(&other_space->pml4[pml4_index], -2);
		}
		hal_space_destroy(other_space);
		other_space = NULL;
		if (page_table_count != before.tables || pmem_live != before.pages)
			FAIL("count test variant %d left %d tables, %ld pages", variant,
			    (int)page_table_count - (int)before.tables,
			    (long)pmem_live - (long)before.pages);
	}
}

/* Many tables, released in random order. */
static void
directed_scale(void)
{
	enum { PAGES = 3000 };
	static unsigned order[PAGES];
	static unsigned directory_count[8];
	struct snapshot before;
	unsigned long leaves;
	unsigned long walked;
	unsigned remaining;
	unsigned index;
	unsigned other;
	unsigned swap;
	unsigned expected;
	unsigned long tables_before;
	int result;

	before = snapshot();
	for (index = 0; index < PAGES; index++) {
		result = hal_space_map(space,
		    (void *)((uintptr_t)FAR_BASE_D5 + (uintptr_t)index * 0x200000U),
		    0x1000000U, PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
		if (result != HAL_OK)
			FAIL("scale map %u returned %d", index, result);
		directory_count[index / 512U]++;
		order[index] = index;
	}
	expect_delta("scale map", before, PAGES + 6 + 1);

	for (index = PAGES - 1U; index > 0; index--) {
		other = (unsigned)(rng() % (index + 1U));
		swap = order[index];
		order[index] = order[other];
		order[other] = swap;
	}

	remaining = PAGES;
	for (index = 0; index < PAGES; index++) {
		tables_before = page_table_count;
		begin_op();
		result = hal_space_unmap(space,
		    (void *)((uintptr_t)FAR_BASE_D5 + (uintptr_t)order[index] * 0x200000U),
		    PAGE_SIZE);
		end_op();
		if (result != HAL_OK)
			FAIL("scale unmap returned %d", result);
		remaining--;
		directory_count[order[index] / 512U]--;
		expected = 1U;
		if (directory_count[order[index] / 512U] == 0)
			expected++;
		if (remaining == 0)
			expected++;
		if (tables_before - page_table_count != expected) {
			FAIL("unmap %u returned %lu tables, expected %u", index,
			    tables_before - page_table_count, expected);
		}
		if (index % 100U == 99U) {
			leaves = 0;
			walked = check_subtree(space->pml4, 0, 0, &leaves);
			if (walked != page_table_count - before.tables || leaves != remaining) {
				FAIL("after %u unmaps: %lu tables and %lu leaves in the tree, expected %u and %u",
				    index + 1U, walked, leaves, page_table_count - before.tables, remaining);
			}
		}
	}
	expect_delta("scale unmap", before, 0);
}

static void
random_run(unsigned long operations)
{
	unsigned long step;
	unsigned region;
	unsigned first;
	unsigned count;
	unsigned choice;
	unsigned span;

	memset(mapped, 0, sizeof(mapped));
	for (step = 0; step < operations; step++) {
		region = (unsigned)(rng() % REGIONS);
		choice = (unsigned)(rng() % 10U);
		/* Mostly short ranges, sometimes one that spans several tables. */
		span = (rng() % 8U == 0) ? 700U : 6U;
		count = 1U + (unsigned)(rng() % span);
		first = (unsigned)(rng() % (REGION_PAGES - count + 1U));
		if (choice < 5U) {
			(void)do_map(region, first, count, (int)(rng() % 3U));
		} else if (choice < 9U) {
			do_unmap(region, first, count);
		} else {
			/* A big unmap now and then, so the tree empties out. */
			do_unmap(region, 0, REGION_PAGES);
		}
		verify("random operation", step);
	}
}

int
main(int argc, char **argv)
{
	unsigned long seed;
	unsigned long operations;
	unsigned region;
	unsigned index;

	seed = argc > 1 ? strtoul(argv[1], NULL, 0) : 20261216UL;
	operations = argc > 2 ? strtoul(argv[2], NULL, 0) : 4000UL;
	rng_state = seed * 2654435761UL + 88172645463325252ULL;

	/* Maps the arena of table pages at its fixed address. */
	if (mmap((void *)ARENA_BASE, (size_t)ARENA_PAGES * PAGE_SIZE,
	    PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) {
		perror("mmap");
		return 2;
	}
	ram_active = 1;

	/* current_space_load() reads the per-CPU area through GS. */
	if (syscall(SYS_arch_prctl, ARCH_SET_GS, percpu_area) != 0) {
		perror("arch_prctl");
		return 2;
	}
	acpi_physical_max = AMD64_DIRECT_LIMIT - 1U;

	space = hal_space_create();
	if (space == NULL) {
		fprintf(stderr, "hal_space_create failed\n");
		return 2;
	}
	sentinel_pml4 = space->pml4_paddr;
	(void)sentinel_pml4;

	/* The second CPU runs the space, so a shootdown has someone to wait for. */
	((struct amd64_percpu *)percpu_area1)->current_space = space;

	directed();
	random_run(operations);

	/* Empties the space and checks that destroying leaves nothing behind. */
	for (region = 0; region < REGIONS; region++) {
		for (index = 0; index < REGION_PAGES; index++)
			mapped[region][index] = 0;
		do_unmap(region, 0, REGION_PAGES);
	}
	verify("final unmap", operations);
	if (page_table_count != 0U)
		FAIL("tables left at the end: %u", page_table_count);
	((struct amd64_percpu *)percpu_area1)->current_space = NULL;
	hal_space_destroy(space);
	if (pmem_live != 0 || kalloc_live != 0)
		FAIL("leak after destroy: %lu pages, %lu records", pmem_live, kalloc_live);

	if (violations != 0) {
		printf("FAILED: %lu checks (seed %lu)\n", violations, seed);
		return 1;
	}
	printf("PASS: seed %lu, %lu operations (maps ok %lu, nomem %lu, overlap %lu; most tables %lu)\n",
	    seed, operations, map_ok, map_nomem, map_invalid, tables_max);
	return 0;
}
