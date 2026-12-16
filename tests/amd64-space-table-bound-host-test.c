/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the page-table bound of src/hal/x86_64/space.c (BUG-819,
 * hal.h hal_space_unmap()): the non-root page-table pages of a user space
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
 *   - the tables reachable from the root, the space's table list, the
 *     HAL's page-table counter and the live allocations all agree and equal
 *     the number the model's mapped pages need;
 *   - each table's present count equals the entries it really holds and is
 *     not zero;
 *   - a failed map changed nothing;
 *   - no table page was freed before a shootdown of the operation.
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
static long pmem_fail_at = -1;
static long kalloc_fail_at = -1;
static unsigned long ready_calls;
static unsigned long ready_calls_at_op;
static int check_free_after_shootdown;
static unsigned long violations;
static unsigned long map_ok, map_nomem, map_invalid, tables_max;
static char percpu_area[4096] __attribute__((aligned(4096)));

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

void
hal_fatal(const char *file, int line, const char *message)
{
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

int
hal_pmem_alloc(size_t size, size_t align, hal_physaddr_t *block)
{
	unsigned index;

	if (size != PAGE_SIZE || align != PAGE_SIZE)
		FAIL("unexpected allocation %zu/%zu", size, align);
	if (pmem_fail_at >= 0 && (long)pmem_allocs++ >= pmem_fail_at)
		return HAL_ERR_NOMEM;
	for (index = 0; index < ARENA_PAGES; index++) {
		if (!arena_used[index])
			break;
	}
	if (index == ARENA_PAGES)
		return HAL_ERR_NOMEM;
	arena_used[index] = 1;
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
	index = (unsigned)((*block - ARENA_BASE) / PAGE_SIZE);
	if (pmem_live == 0 || index >= ARENA_PAGES || !arena_used[index])
		FAIL("hal_pmem_free of a page that is not live");
	else
		arena_used[index] = 0;
	if (check_free_after_shootdown && ready_calls == ready_calls_at_op)
		FAIL("a page table was freed before any shootdown of the operation");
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
	return 1;
}

/* Counts the shootdown requests: shootdown_request() asks for the ready mask. */
void
hal_cpu_ready_mask(struct hal_cpu_mask *result)
{
	ready_calls++;
	memset(result, 0, sizeof(*result));
}

struct amd64_percpu *
amd64_percpu_current(void)
{
	return (struct amd64_percpu *)percpu_area;
}

struct amd64_percpu *
amd64_percpu_get(hal_cpu_id_t cpu)
{
	(void)cpu;
	return (struct amd64_percpu *)percpu_area;
}

uint32_t
amd64_smp_apic_id(hal_cpu_id_t cpu)
{
	(void)cpu;
	return 0;
}

int
amd64_lapic_send_vector(uint32_t apic_id, uint8_t vector)
{
	(void)apic_id;
	(void)vector;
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
static struct amd64_space *space;
static hal_physaddr_t sentinel_pml4;

static uintptr_t
page_address(unsigned region, unsigned page)
{
	return region_base[region] + (uintptr_t)page * PAGE_SIZE;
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
	unsigned long listed;
	unsigned long leaves;
	unsigned long model_leaves;
	struct amd64_table_page *page;
	unsigned region;
	unsigned index;
	uint64_t *leaf;
	unsigned long before;

	before = violations;
	expected = needed_tables(39) + needed_tables(30) + needed_tables(21);
	leaves = 0;
	reachable = check_subtree(space->pml4, 0, 0, &leaves);
	listed = 0;
	for (page = space->tables; page != NULL; page = page->next)
		listed++;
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
	if (listed != expected)
		FAIL("%lu tables listed, the model's pages need %lu", listed, expected);
	if (page_table_count != expected)
		FAIL("page_table_count %u, expected %lu", page_table_count, expected);
	if (pmem_live != expected + 1U)
		FAIL("%lu physical pages live, expected %lu", pmem_live, expected + 1U);
	if (kalloc_live != expected + 1U)
		FAIL("%lu records live, expected %lu", kalloc_live, expected + 1U);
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
	ready_calls_at_op = ready_calls;
	check_free_after_shootdown = 1;
}

static void
end_op(void)
{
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
	if (inject == 2)
		kalloc_fail_at = (long)(rng() % 6U);
	begin_op();
	result = hal_space_map(space, (void *)page_address(region, first),
	    0x1000000U + first * PAGE_SIZE, (size_t)count * PAGE_SIZE,
	    HAL_SPACE_READ | HAL_SPACE_WRITE);
	end_op();
	expect = overlap ? HAL_ERR_INVALID : HAL_OK;
	if (result == HAL_OK && expect != HAL_OK)
		FAIL("map over a mapped page succeeded");
	if (result == HAL_ERR_NOMEM && !inject)
		FAIL("map failed without an injected failure");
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

	begin_op();
	result = hal_space_unmap(space, (void *)page_address(region, first),
	    (size_t)count * PAGE_SIZE);
	end_op();
	if (result != HAL_OK)
		FAIL("unmap returned %d", result);
	for (index = 0; index < count; index++)
		mapped[region][first + index] = 0;
}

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
		kalloc_fail_at = (long)fail_at;
		begin_op();
		result = hal_space_map(space, (void *)page_address(3, 500),
		    0x1000000U, 400U * PAGE_SIZE, HAL_SPACE_READ | HAL_SPACE_WRITE);
		end_op();
		if (result == HAL_OK)
			do_unmap(3, 500, 400);
		verify("map failing at each allocation (record)", step++);
		if (result != HAL_OK && page_table_count != 0U)
			FAIL("failed map left %u tables at %lu", page_table_count, fail_at);
	}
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
