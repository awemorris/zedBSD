/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for where src/hal/arm64/page.c places physical memory.
 *
 * The test includes the real page.c and replaces what is outside the file
 * (the device tree's answer, the interrupt switch, the console).  Nothing
 * reads or writes the memory handed out, so a machine is only a list of
 * RAM and reserved ranges.
 *
 * It checks:
 *   - before the final tables are live, every allocation comes from the
 *     bottom, whatever RAM lies above the first GiB;
 *   - afterwards hal_pmem_alloc() returns the lowest fitting run above the
 *     first GiB, then the highest one that ends inside it, then the lowest
 *     one anywhere (one that lies across the GiB's end), and NOMEM only
 *     when no run fits; hal_pmem_alloc_limited() always returns the lowest
 *     fitting run below its limit.  A plain search over a model of the
 *     pages gives the expected answer for random requests of one to many
 *     pages, with alignments, boundaries, limits, partial frees and bad
 *     frees;
 *   - no page is handed out twice, a reserved page never is, and the
 *     counters agree with the model;
 *   - the three remembered search positions keep their promise after every
 *     operation: every page they skip is occupied;
 *   - filling RAM to the last page returns each free page once, then
 *     NOMEM, and a page freed anywhere is found again;
 *   - on a 2 GiB machine whose kernel pages have spilled into the first
 *     GiB, frame buffers of about 7 MiB can be freed and allocated again
 *     while kernel pages come and go, and two more fit at the end.
 *
 * The frame buffer case prints the frame buffers refused and the longest free run,
 * so that two versions of page.c can be compared.  To build another
 * version, define PAGE_SOURCE as its path; one from before the search down
 * the first GiB also needs PAGE_WITHOUT_LOW_FREE_END and runs with the
 * argument "report", which runs only that case.
 *
 * Build and run:
 *   sh tests/arm64-page-placement-host-test.sh [WORKDIR]
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <hal/hal.h>

#ifndef PAGE_SOURCE
#define PAGE_SOURCE "../src/hal/arm64/page.c"
#endif
#include PAGE_SOURCE

#define MIB (1024ULL * 1024ULL)
#define GIB (1024ULL * MIB)

/* The first page number above the first GiB, written down apart from page.c's own. */
#define GIB_PAGE 0x40000U

/* The highest address the V3D and the display reach. */
#define DEVICE_LIMIT 0x3fffffffULL

/* A frame buffer of a 1080p picture as the V3D driver asks for it. */
#define FRAME_BYTES 7311360U
#define FRAME_PAGES 1785U

/* How many allocations the random case and the frame buffer case keep. */
#define LIVE_MAX 4096U
#define FRAMES 20U
#define SPILL_MAX 270000U

/* What a page is in the model. */
#define PAGE_ABSENT 0
#define PAGE_FREE 1
#define PAGE_TAKEN 2

#define FAIL(...) do { \
	fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
	fprintf(stderr, __VA_ARGS__); \
	fprintf(stderr, "\n"); \
	exit(1); \
} while (0)

/*
 * One allocation the test holds: what it must free, and with which size.
 */
struct held {
	hal_physaddr_t block;
	size_t size;
};

/* Symbols the real page.c reaches for: a kernel image of 16 MiB, whose end is set from its start. */
char __kernel_vma_start[16 * 1024 * 1024];
__asm__(".globl __kernel_vma_end\n.set __kernel_vma_end, __kernel_vma_start + 16777216\n");

/* The machine under test, as its device tree would tell. */
static struct arm64_fdt_info machine;

/* The model: what each page is, filled by machine_start() and followed by every operation. */
static unsigned char model[MAX_PHYS_PAGES];

/* The model's first page past the machine's RAM. */
static uint32_t model_end;

/* The allocations the random case holds. */
static struct held live[LIVE_MAX];
static unsigned live_count;

/* The kernel pages the frame buffer case holds. */
static hal_physaddr_t spilled[SPILL_MAX];

/* The state of the test's own random numbers; the same seed repeats a run. */
static uint64_t random_state;

/* Nonzero when the stop of an allocation outside the boot map is expected. */
static int fatal_seen;

static uint32_t random_below(uint32_t limit);
static void machine_add(uint64_t base, uint64_t size);
static void machine_reserve(uint64_t base, uint64_t size);
static void machine_start(int tables_live);
static void model_range(uint64_t base, uint64_t size, int kind);
static uint32_t model_free_pages(void);
static uint32_t model_longest_low_run(void);
static int model_fits(uint32_t start, uint32_t need, uint32_t align, uint32_t end, uint32_t boundary);
static uint32_t model_lowest(uint32_t floor, uint32_t end, uint32_t need, uint32_t align, uint32_t boundary);
static uint32_t model_highest(uint32_t end, uint32_t need, uint32_t align);
static void model_take(hal_physaddr_t block, size_t size);
static void model_give(hal_physaddr_t block, size_t size);
static void check_state(uint32_t first, uint32_t last);
static hal_physaddr_t take_page(void);
static void give(hal_physaddr_t block, size_t size);
static void test_boot_order(void);
static void test_rewind_across(void);
static void test_random(const char *name, uint32_t first, uint32_t last, unsigned operations);
static void test_random_machines(unsigned operations);
static void test_fill(const char *name);
static void test_fill_machines(void);
static void test_frames(uint32_t spare_mib, uint32_t peak_mib, int must_hold);
static void test_cost(void);

/*
 * Answers page.c's question for the machine the firmware described.
 */
const struct arm64_fdt_info *
arm64_boot_info(void)
{
	/* The machine the running case has built. */
	return &machine;
}

/*
 * Names where the device tree lies: right after the kernel image.
 */
uintptr_t
arm64_boot_fdt_phys(void)
{
	/* 32 MiB, clear of the image. */
	return 0x02000000U;
}

/*
 * Places the kernel image at 2 MiB.
 */
uintptr_t
arm64_direct_to_phys(
	const void *address)
{
	(void)address;

	/* The only address page.c asks about is the image's start. */
	return 0x00200000U;
}

/*
 * Gives a direct-map address; nothing uses it.
 */
void *
arm64_phys_to_direct(
	uintptr_t address)
{
	/* The number itself is enough. */
	return (void *)address;
}

/*
 * Stands for the interrupt mask, which a single thread does not need.
 */
uint64_t
arm64_irq_save(void)
{
	/* No state to give back. */
	return 0;
}

/*
 * Stands for the end of the interrupt mask.
 */
void
arm64_irq_restore(
	uint64_t state)
{
	(void)state;
}

/*
 * Stands for the interrupt switch of the HAL's locks.
 */
bool
hal_irq_disable(void)
{
	/* Interrupts were on. */
	return true;
}

/*
 * Stands for the interrupt switch of the HAL's locks.
 */
void
hal_irq_enable(void)
{
}

/*
 * Stands for the stall watch a spinning CPU looks at.
 */
void
arm64_watch_self_check(void)
{
	/* One thread never waits, so the lock was left held. */
	FAIL("the page lock is held forever");
}

/*
 * Drops the boot messages.
 */
int
hal_puts(
	const char *text)
{
	(void)text;

	/* Succeeded: nothing was printed. */
	return 0;
}

/*
 * Drops the boot messages.
 */
int
hal_printf(
	const char *format,
	...)
{
	(void)format;

	/* Succeeded: nothing was printed. */
	return 0;
}

/*
 * Fills memory as the HAL's own routine does.
 */
void *
hal_memset(
	void *destination,
	int value,
	size_t size)
{
	void *filled;

	/* The host's routine has the same meaning. */
	filled = memset(destination, value, size);
	return filled;
}

/*
 * Notes the stop of an allocation the boot map does not reach.
 */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	(void)file;
	(void)line;
	(void)message;

	/* The case that expects the stop looks at this. */
	fatal_seen = 1;
}

/*
 * Reports no page tables; only the memory statistics ask.
 */
void
hal_arm64_space_memory_stats(
	uint32_t *spaces,
	uint32_t *tables)
{
	*spaces = 0;
	*tables = 0;
}

/*
 * Runs every case, or only the comparison of two versions.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned operations;

	/* The comparison alone, which an older page.c can run too. */
	if (argc > 1 && strcmp(argv[1], "report") == 0) {
		test_frames(300, 300, 0);
		test_frames(60, 60, 0);
		test_frames(300, 40, 0);
		return 0;
	}

	/* The random cases' length can be raised. */
	operations = 6000;
	if (argc > 1)
		operations = (unsigned)strtoul(argv[1], NULL, 10);

	/* Runs the cases; the first failure ends the program. */
	test_boot_order();
	test_rewind_across();
	test_random_machines(operations);
	test_fill_machines();
	test_frames(300, 300, 1);
	test_frames(60, 60, 1);
	test_frames(300, 40, 0);
	test_cost();

	/* Succeeded: no case failed. */
	printf("PASS\n");
	return 0;
}

/* Gives a repeatable random number below limit. */
static uint32_t
random_below(
	uint32_t limit)
{
	/* An xorshift step. */
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;

	/* Succeeded: the high half is the better one. */
	return (uint32_t)(random_state >> 32) % limit;
}

/* Adds a range of RAM to the machine being built. */
static void
machine_add(
	uint64_t base,
	uint64_t size)
{
	machine.memory[machine.memory_count].base = base;
	machine.memory[machine.memory_count].size = size;
	machine.memory_count++;
}

/* Adds a range the firmware keeps to the machine being built. */
static void
machine_reserve(
	uint64_t base,
	uint64_t size)
{
	machine.reserved[machine.reserved_count].base = base;
	machine.reserved[machine.reserved_count].size = size;
	machine.reserved_count++;
}

/* Boots the allocator on the machine built, and the model beside it. */
static void
machine_start(
	int tables_live)
{
	uint64_t end;
	unsigned index;

	/* Starts page.c from its boot state. */
	machine.totalsize = 0x10000U;
	pmem_tables_live = 0;
	arm64_page_init();

	/* Marks the RAM free in the model, up to what the allocator manages. */
	memset(model, PAGE_ABSENT, sizeof(model));
	model_end = 0;
	for (index = 0; index < machine.memory_count; index++) {
		end = machine.memory[index].base + machine.memory[index].size;
		if (end > ARM64_MAX_PHYS)
			end = ARM64_MAX_PHYS;
		model_range(machine.memory[index].base, end - machine.memory[index].base, PAGE_FREE);
		if (end / ARM64_PAGE_SIZE > model_end)
			model_end = (uint32_t)(end / ARM64_PAGE_SIZE);
	}

	/* Takes out the first MiB, the kernel image, the device tree and the firmware's ranges. */
	model_range(0, MIB, PAGE_ABSENT);
	model_range(0x00200000U, (uintptr_t)(__kernel_vma_end - __kernel_vma_start), PAGE_ABSENT);
	model_range(0x02000000U, machine.totalsize, PAGE_ABSENT);
	for (index = 0; index < machine.reserved_count; index++)
		model_range(machine.reserved[index].base, machine.reserved[index].size, PAGE_ABSENT);

	/* Announces the final tables when the case runs after them. */
	if (tables_live)
		arm64_page_tables_live();
}

/* Sets what a range of the model is. */
static void
model_range(
	uint64_t base,
	uint64_t size,
	int kind)
{
	uint64_t page;

	/* The ranges are page-aligned, and a kernel image's end rounds up. */
	for (page = base / ARM64_PAGE_SIZE;
	     page < (base + size + ARM64_PAGE_SIZE - 1) / ARM64_PAGE_SIZE && page < MAX_PHYS_PAGES;
	     page++)
		model[page] = (unsigned char)kind;
}

/* Counts the model's free pages. */
static uint32_t
model_free_pages(void)
{
	uint32_t page;
	uint32_t count;

	/* Looks at every page. */
	count = 0;
	for (page = 0; page < model_end; page++) {
		if (model[page] == PAGE_FREE)
			count++;
	}

	/* Succeeded: the count is the model's. */
	return count;
}

/* Measures the longest run of free pages in the first GiB. */
static uint32_t
model_longest_low_run(void)
{
	uint32_t page;
	uint32_t run;
	uint32_t longest;

	/* Counts each run and keeps the longest. */
	run = 0;
	longest = 0;
	for (page = 0; page < GIB_PAGE; page++) {
		run++;
		if (model[page] != PAGE_FREE)
			run = 0;
		if (run > longest)
			longest = run;
	}

	/* Succeeded: the length is in pages. */
	return longest;
}

/* Reports whether a run of free pages may start at a page; boundary is in pages, or 0. */
static int
model_fits(
	uint32_t start,
	uint32_t need,
	uint32_t align,
	uint32_t end,
	uint32_t boundary)
{
	uint32_t page;

	/* The run is aligned and ends inside the range. */
	if (start % align != 0)
		return 0;
	if (start + need > end)
		return 0;

	/* It does not cross a boundary. */
	if (boundary != 0 && start / boundary != (start + need - 1U) / boundary)
		return 0;

	/* Every page of it is free. */
	for (page = start; page < start + need; page++) {
		if (model[page] != PAGE_FREE)
			return 0;
	}

	/* Succeeded: the run fits. */
	return 1;
}

/* Finds the lowest fitting run in [floor, end), or UINT32_MAX. */
static uint32_t
model_lowest(
	uint32_t floor,
	uint32_t end,
	uint32_t need,
	uint32_t align,
	uint32_t boundary)
{
	uint32_t start;
	int fits;

	/* Tries every start from the bottom. */
	for (start = floor; start < end; start++) {
		fits = model_fits(start, need, align, end, boundary);
		if (fits)
			return start;
	}

	/* No run fits. */
	return UINT32_MAX;
}

/* Finds the highest fitting run in [0, end), or UINT32_MAX. */
static uint32_t
model_highest(
	uint32_t end,
	uint32_t need,
	uint32_t align)
{
	uint32_t start;
	int fits;

	/* Tries every start from the top. */
	for (start = end; start > 0; start--) {
		fits = model_fits(start - 1U, need, align, end, 0);
		if (fits)
			return start - 1U;
	}

	/* No run fits. */
	return UINT32_MAX;
}

/* Marks a block handed out in the model; each of its pages must have been free. */
static void
model_take(
	hal_physaddr_t block,
	size_t size)
{
	uint32_t page;
	uint32_t last;

	/* A page handed out twice, or one that is reserved, is not free here. */
	last = (uint32_t)((block + size + ARM64_PAGE_SIZE - 1) / ARM64_PAGE_SIZE);
	for (page = (uint32_t)(block / ARM64_PAGE_SIZE); page < last; page++) {
		if (page >= model_end || model[page] != PAGE_FREE)
			FAIL("page 0x%x was handed out but is not free", page);
		model[page] = PAGE_TAKEN;
	}
}

/* Marks a block free in the model. */
static void
model_give(
	hal_physaddr_t block,
	size_t size)
{
	uint32_t page;
	uint32_t last;

	/* Each of its pages was taken. */
	last = (uint32_t)((block + size + ARM64_PAGE_SIZE - 1) / ARM64_PAGE_SIZE);
	for (page = (uint32_t)(block / ARM64_PAGE_SIZE); page < last; page++) {
		if (model[page] != PAGE_TAKEN)
			FAIL("the test frees page 0x%x, which it does not hold", page);
		model[page] = PAGE_FREE;
	}
}

/* Compares the bitmap of a range, the counters and the search positions with the model. */
static void
check_state(
	uint32_t first,
	uint32_t last)
{
	struct hal_memstat stats;
	uint32_t page;
	uint32_t free_pages;
	int occupied;

	/* The bitmap says what the model says, and no search position skips a free page. */
	free_pages = 0;
	for (page = first; page < last; page++) {
		occupied = BIT_GET(page_bitmap, page) != 0;
		if (occupied != (model[page] != PAGE_FREE))
			FAIL("page 0x%x: the bitmap says %d", page, occupied);
		if (occupied)
			continue;
		free_pages++;
		if (page < first_free_candidate)
			FAIL("free page 0x%x lies below the bottom candidate 0x%x", page, first_free_candidate);
		if (page >= GIB_PAGE && page < first_free_high_candidate)
			FAIL("free page 0x%x lies below the high candidate 0x%x", page, first_free_high_candidate);
#ifndef PAGE_WITHOUT_LOW_FREE_END
		if (page < GIB_PAGE && page >= low_free_end)
			FAIL("free page 0x%x lies above the low end 0x%x", page, low_free_end);
#endif
	}

	/* The counters agree; the range holds all of the machine's free pages. */
	hal_get_memstat(&stats);
	if (stats.physical_free != (size_t)free_pages * ARM64_PAGE_SIZE)
		FAIL("the free count is %zu, the model has %u pages", stats.physical_free, free_pages);
}

/* Takes one kernel page, or 0 when there is none. */
static hal_physaddr_t
take_page(void)
{
	hal_physaddr_t block;
	int error;

	/* Asks as the kernel's page-in path does. */
	block = 0;
	error = hal_pmem_alloc(ARM64_PAGE_SIZE, ARM64_PAGE_SIZE, &block);
	if (error == HAL_ERR_NOMEM)
		return 0;
	if (error != HAL_OK)
		FAIL("one page: error %d", error);

	/* Succeeded: the page is the caller's. */
	model_take(block, ARM64_PAGE_SIZE);
	return block;
}

/* Frees a block the test holds. */
static void
give(
	hal_physaddr_t block,
	size_t size)
{
	int error;

	/* The model first, because the allocator clears the address. */
	model_give(block, size);
	error = hal_pmem_free(&block, size);
	if (error != HAL_OK || block != 0)
		FAIL("free: error %d", error);
}

/* Shows that nothing but the bottom is used before the final tables, and the high RAM right after. */
static void
test_boot_order(void)
{
	hal_physaddr_t block;
	uint32_t expected;
	unsigned index;

	/* A 2 GiB machine that still runs on the boot tables. */
	memset(&machine, 0, sizeof(machine));
	machine_add(0, 2 * GIB);
	machine_start(0);

	/* Each page is the lowest free one. */
	for (index = 0; index < 5000; index++) {
		expected = model_lowest(0, model_end, 1, 1, 0);
		block = take_page();
		if (block != (hal_physaddr_t)expected * ARM64_PAGE_SIZE)
			FAIL("before the tables: 0x%llx, expected page 0x%x", (unsigned long long)block, expected);
	}

	/* The first page after the switch is the first one above the GiB. */
	arm64_page_tables_live();
	block = take_page();
	if (block != GIB)
		FAIL("after the tables: 0x%llx", (unsigned long long)block);

	/* A machine without RAM in the first GiB still stops with a message. */
	memset(&machine, 0, sizeof(machine));
	machine_add(GIB, GIB);
	machine_start(0);
	fatal_seen = 0;
	block = take_page();
	if (!fatal_seen)
		FAIL("no stop for 0x%llx before the final tables", (unsigned long long)block);

	/* Succeeded: the order holds on both sides of the switch. */
	printf("boot order: ok\n");
}

/* Shows that freeing a run across the GiB's end rewinds the search above it. */
static void
test_rewind_across(void)
{
	hal_physaddr_t run;
	hal_physaddr_t block;
	uint32_t page;
	int error;

	/* A machine with 2 MiB on each side of the GiB's end, filled to the last page. */
	memset(&machine, 0, sizeof(machine));
	machine_add(GIB - 2 * MIB, 4 * MIB);
	machine_start(1);
	for (;;) {
		block = take_page();
		if (block == 0)
			break;
	}

	/* Makes a hole of 32 pages that lies half below the GiB's end and half above it. */
	for (page = GIB_PAGE - 16U; page < GIB_PAGE + 16U; page++)
		give((hal_physaddr_t)page * ARM64_PAGE_SIZE, ARM64_PAGE_SIZE);
	error = hal_pmem_alloc(32U * ARM64_PAGE_SIZE, ARM64_PAGE_SIZE, &run);
	if (error != HAL_OK || run != (hal_physaddr_t)(GIB_PAGE - 16U) * ARM64_PAGE_SIZE)
		FAIL("the run across the GiB's end: error %d, 0x%llx", error, (unsigned long long)run);
	model_take(run, 32U * ARM64_PAGE_SIZE);

	/* A search that finds the machine full moves every search position past the run. */
	block = take_page();
	if (block != 0)
		FAIL("a page came out of a full machine: 0x%llx", (unsigned long long)block);

	/* Once the run is freed, the next page is the first one above the GiB, not the last one below it. */
	give(run, 32U * ARM64_PAGE_SIZE);
	check_state(GIB_PAGE - 512U, GIB_PAGE + 512U);
	block = take_page();
	if (block != GIB)
		FAIL("after the run across the GiB's end: 0x%llx", (unsigned long long)block);

	/* Succeeded: the pages above the GiB are used again. */
	printf("rewind across the GiB's end: ok\n");
}

/* Compares random operations with the model on the machine built; [first, last) holds all of its free pages. */
static void
test_random(
	const char *name,
	uint32_t first,
	uint32_t last,
	unsigned operations)
{
	hal_physaddr_t block;
	hal_physaddr_t limit;
	size_t size;
	uint32_t need;
	uint32_t align;
	uint32_t boundary;
	uint32_t expected;
	uint32_t end;
	unsigned low;
	unsigned across;
	unsigned refused;
	unsigned operation;
	unsigned index;
	unsigned share;
	int limited;
	int error;

	/* Starts with nothing held; share is how many of 100 operations allocate, and swings between filling and draining. */
	machine_start(1);
	live_count = 0;
	low = 0;
	across = 0;
	refused = 0;
	share = 70;
	for (operation = 0; operation < operations; operation++) {
		if (operation % 1000U == 999U)
			share = 100U - share;

		/* Frees a held block, whole or its tail. */
		if (live_count == LIVE_MAX || (live_count != 0 && random_below(100) >= share)) {
			index = random_below(live_count);
			size = live[index].size;
			block = live[index].block;
			if (size > ARM64_PAGE_SIZE * 2U && random_below(4) == 0) {
				live[index].size = ARM64_PAGE_SIZE * (size_t)(1U + random_below((uint32_t)(size / ARM64_PAGE_SIZE) - 1U));
				block += live[index].size;
				size -= live[index].size;
			} else {
				live_count--;
				live[index] = live[live_count];
			}
			give(block, size);

			/* A second free of the same block is refused and changes nothing. */
			error = hal_pmem_free(&block, size);
			if (error != HAL_ERR_STATE)
				FAIL("%s: a second free gave %d", name, error);
			check_state(first, last);
			continue;
		}

		/* Draws a request: mostly single pages, sometimes long, aligned or not a whole page. */
		need = 1;
		if (random_below(3) == 0)
			need = 1U + random_below(40);
		if (random_below(40) == 0)
			need = 1U + random_below(900);
		align = 1;
		if (random_below(4) == 0)
			align = 1U << random_below(8);
		size = (size_t)need * ARM64_PAGE_SIZE - random_below(ARM64_PAGE_SIZE);
		limited = random_below(3) == 0;
		block = 0;
		if (limited) {
			/* A device's request: the lowest run below its limit, inside a boundary block. */
			limit = DEVICE_LIMIT;
			if (random_below(3) == 0)
				limit = UINT64_MAX;
			boundary = 0;
			if (random_below(3) == 0)
				boundary = 64U << random_below(5);
			end = model_end;
			if (limit == DEVICE_LIMIT && end > GIB_PAGE)
				end = GIB_PAGE;
			expected = UINT32_MAX;
			if (boundary == 0 || need <= boundary)
				expected = model_lowest(first, end, need, align, boundary);
			error = hal_pmem_alloc_limited(size, (size_t)align * ARM64_PAGE_SIZE, limit, (size_t)boundary * ARM64_PAGE_SIZE, &block);
		} else {
			/* The kernel's request: above the GiB, then its top, then anywhere. */
			expected = model_lowest(GIB_PAGE, model_end, need, align, 0);
			if (expected == UINT32_MAX) {
				end = last;
				if (end > GIB_PAGE)
					end = GIB_PAGE;
				expected = model_highest(end, need, align);
				if (expected != UINT32_MAX)
					low++;
			}
			if (expected == UINT32_MAX) {
				expected = model_lowest(first, model_end, need, align, 0);
				if (expected != UINT32_MAX)
					across++;
			}
			error = hal_pmem_alloc(size, (size_t)align * ARM64_PAGE_SIZE, &block);
		}

		/* The allocator's answer is the model's. */
		if (expected == UINT32_MAX) {
			refused++;
			if (error != HAL_ERR_NOMEM)
				FAIL("%s: operation %u: error %d where nothing fits", name, operation, error);
		} else {
			if (error != HAL_OK || block != (hal_physaddr_t)expected * ARM64_PAGE_SIZE)
				FAIL("%s: operation %u: need %u align %u limited %d: error %d, 0x%llx, expected page 0x%x",
				     name, operation, need, align, limited, error, (unsigned long long)block, expected);
			model_take(block, size);
			live[live_count].block = block;
			live[live_count].size = size;
			live_count++;
		}
		check_state(first, last);
	}

	/* Everything goes back. */
	while (live_count != 0) {
		live_count--;
		give(live[live_count].block, live[live_count].size);
	}
	check_state(first, last);

	/* Succeeded: the counts show that the interesting answers happened. */
	printf("random %s: ok (%u from the top of the first GiB, %u across its end, %u refused)\n", name, low, across, refused);
}

/* Runs the random case on small machines around the end of the first GiB. */
static void
test_random_machines(
	unsigned operations)
{
	/* 8 MiB on each side of the GiB's end, in one piece. */
	random_state = 0x9e3779b97f4a7c15ULL;
	memset(&machine, 0, sizeof(machine));
	machine_add(GIB - 8 * MIB, 16 * MIB);
	test_random("both sides", GIB_PAGE - 2048U, GIB_PAGE + 2048U, operations);

	/* The same with firmware ranges, one of them at the GiB's very end and one not on a word of the bitmap. */
	machine_reserve(GIB - 0x5000U, 0x5000U);
	machine_reserve(GIB - 4 * MIB + 0x3000U, 0x9000U);
	machine_reserve(GIB + MIB, 0x1000U);
	test_random("both sides with reserved ranges", GIB_PAGE - 2048U, GIB_PAGE + 2048U, operations);

	/* 2 MiB on each side: a long run fits only across the GiB's end. */
	memset(&machine, 0, sizeof(machine));
	machine_add(GIB - 2 * MIB, 4 * MIB);
	test_random("2 MiB on both sides", GIB_PAGE - 512U, GIB_PAGE + 512U, operations);

	/* A little RAM above the GiB, so that nearly all of the kernel's pages spill. */
	memset(&machine, 0, sizeof(machine));
	machine_add(GIB - 12 * MIB, 12 * MIB + 0x7000U);
	test_random("nearly all low", GIB_PAGE - 3072U, GIB_PAGE + 7U, operations);

	/* RAM that ends below the GiB, not on a word of the bitmap, as on a machine of 1 GiB or less. */
	memset(&machine, 0, sizeof(machine));
	machine_add(948 * MIB - 12 * MIB, 12 * MIB - 0xb000U);
	test_random("RAM ends at 948 MiB", 936U * 256U, 948U * 256U, operations);

	/* RAM that starts where the first GiB ends, and one that starts at 2 GiB. */
	memset(&machine, 0, sizeof(machine));
	machine_add(GIB, 12 * MIB);
	test_random("RAM starts at 1 GiB", GIB_PAGE, GIB_PAGE + 3072U, operations);
	memset(&machine, 0, sizeof(machine));
	machine_add(2 * GIB, 12 * MIB);
	test_random("RAM starts at 2 GiB", 2U * GIB_PAGE, 2U * GIB_PAGE + 3072U, operations);
}

/* Takes every page of the machine built, one at a time, then finds freed ones again. */
static void
test_fill(
	const char *name)
{
	hal_physaddr_t block;
	uint32_t total;
	uint32_t taken;
	uint32_t page;
	unsigned index;
	int spilled_before;
	hal_physaddr_t previous;

	/* The kernel gets every free page once: rising above the GiB, then falling in it. */
	machine_start(1);
	total = model_free_pages();
	previous = 0;
	spilled_before = 0;
	for (taken = 0; ; taken++) {
		block = take_page();
		if (block == 0)
			break;
		if (block >= GIB && (spilled_before || block <= previous))
			FAIL("%s: 0x%llx after 0x%llx", name, (unsigned long long)block, (unsigned long long)previous);
		if (block < GIB && spilled_before && block >= previous)
			FAIL("%s: 0x%llx after 0x%llx", name, (unsigned long long)block, (unsigned long long)previous);
		if (block < GIB)
			spilled_before = 1;
		previous = block;
	}

	/* None is left behind, and a full machine refuses every kind of request. */
	if (taken != total)
		FAIL("%s: %u of %u pages were handed out", name, taken, total);
	if (hal_pmem_alloc(FRAME_BYTES, 0, &block) != HAL_ERR_NOMEM)
		FAIL("%s: a long run came out of a full machine", name);
	if (hal_pmem_alloc_limited(ARM64_PAGE_SIZE, 0, DEVICE_LIMIT, 0, &block) != HAL_ERR_NOMEM)
		FAIL("%s: a device's page came out of a full machine", name);
#ifndef PAGE_WITHOUT_LOW_FREE_END
	if (low_free_end > 1U)
		FAIL("%s: a full machine is searched again from page 0x%x", name, low_free_end);
#endif

	/* A page freed anywhere is the next one handed out. */
	random_state = 0x2545f4914f6cdd1dULL;
	for (index = 0; index < 20000; index++) {
		do {
			page = random_below(model_end);
		} while (model[page] != PAGE_TAKEN);
		give((hal_physaddr_t)page * ARM64_PAGE_SIZE, ARM64_PAGE_SIZE);
		block = take_page();
		if (block != (hal_physaddr_t)page * ARM64_PAGE_SIZE)
			FAIL("%s: page 0x%x was freed, 0x%llx came back", name, page, (unsigned long long)block);
	}
	check_state(0, model_end);

	/* Succeeded: every page went out once. */
	printf("fill %s: ok (%u pages)\n", name, total);
}

/* Fills machines of the sizes the boards have. */
static void
test_fill_machines(void)
{
	/* 1 GiB with the firmware's part at its end. */
	memset(&machine, 0, sizeof(machine));
	machine_add(0, 948 * MIB);
	test_fill("1 GiB");

	/* 2 GiB with the display's buffer and a firmware range. */
	memset(&machine, 0, sizeof(machine));
	machine_add(0, GIB - 4 * MIB);
	machine_add(GIB, GIB);
	machine_reserve(0, 0x80000U);
	machine_reserve(0x3e000000U, 8 * MIB);
	test_fill("2 GiB");

	/* 4 GiB with a hole for the peripherals. */
	memset(&machine, 0, sizeof(machine));
	machine_add(0, 948 * MIB);
	machine_add(GIB, 0xfc000000ULL - GIB);
	test_fill("4 GiB");

	/* 8 GiB, and one that has more than the allocator manages. */
	memset(&machine, 0, sizeof(machine));
	machine_add(0, 948 * MIB);
	machine_add(GIB, 0xfc000000ULL - GIB);
	machine_add(4 * GIB, 4 * GIB);
	test_fill("8 GiB");
	memset(&machine, 0, sizeof(machine));
	machine_add(0, 16 * GIB);
	test_fill("16 GiB");
}

/*
 * Runs frame buffers against kernel pages on a 2 GiB machine.
 *
 * The kernel's pages fill the high RAM and spill until spare_mib MiB of the
 * first GiB is left.  When peak_mib is less, they first spill further, down
 * to that much, and go back at random: that leaves holes no placement can
 * close at once, so the case is printed and not judged.  Then, round after round, one of the frame buffers goes and
 * some kernel pages come and go before the next frame buffer is asked for.
 * The kernel's total stays the same, so there is always room for the frame
 * buffer; only the placement decides whether it is in one piece.
 */
static void
test_frames(
	uint32_t spare_mib,
	uint32_t peak_mib,
	int must_hold)
{
	hal_physaddr_t frames[FRAMES];
	hal_physaddr_t block;
	uint32_t longest;
	uint32_t page;
	unsigned spill;
	unsigned round;
	unsigned index;
	unsigned victim;
	unsigned refused;
	int error;

	/* The machine, with its display buffer. */
	random_state = 0xda942042e4dd58b5ULL;
	memset(&machine, 0, sizeof(machine));
	machine_add(0, 2 * GIB);
	machine_reserve(0x3e000000U, 8 * MIB);
	machine_start(1);

	/* The first frame buffers, before memory is short. */
	for (index = 0; index < FRAMES; index++) {
		error = hal_pmem_alloc_limited(FRAME_BYTES, ARM64_PAGE_SIZE, DEVICE_LIMIT, 0, &frames[index]);
		if (error != HAL_OK)
			FAIL("the first frame buffers: error %d", error);
		model_take(frames[index], FRAME_BYTES);
	}

	/* The kernel fills the high RAM, then spills. */
	do {
		block = take_page();
	} while (block >= GIB && block + ARM64_PAGE_SIZE < 2 * GIB);
	spill = 0;
	while (model_free_pages() > peak_mib * 256U) {
		for (index = 0; index < 1024; index++) {
			spilled[spill] = take_page();
			spill++;
		}
	}

	/* What was taken beyond the lasting amount goes back, from random places. */
	while (model_free_pages() < (spare_mib - 4U) * 256U) {
		for (index = 0; index < 1024; index++) {
			victim = random_below(spill);
			give(spilled[victim], ARM64_PAGE_SIZE);
			spill--;
			spilled[victim] = spilled[spill];
		}
	}

	/* Frame buffers and kernel pages come and go. */
	refused = 0;
	for (round = 0; round < 2000; round++) {
		/* One frame buffer goes. */
		victim = random_below(FRAMES);
		if (frames[victim] != 0)
			give(frames[victim], FRAME_BYTES);

		/* The kernel takes 256 pages and lets as many others go. */
		for (index = 0; index < 256; index++) {
			spilled[spill] = take_page();
			spill++;
		}
		for (index = 0; index < 256; index++) {
			page = random_below(spill);
			give(spilled[page], ARM64_PAGE_SIZE);
			spill--;
			spilled[page] = spilled[spill];
		}

		/* The next frame buffer is asked for. */
		frames[victim] = 0;
		error = hal_pmem_alloc_limited(FRAME_BYTES, ARM64_PAGE_SIZE, DEVICE_LIMIT, 0, &frames[victim]);
		if (error == HAL_OK) {
			model_take(frames[victim], FRAME_BYTES);
		} else {
			frames[victim] = 0;
			refused++;
		}
	}

	/* What is left for the next long run. */
	longest = model_longest_low_run();
	check_state(0, model_end);
	printf("frame buffers, %u MiB spare after a low of %u: %u of 2000 refused, the longest free run of the first GiB is %u pages (%u MiB) of %u free\n",
	       spare_mib, peak_mib, refused, longest, longest / 256U, model_free_pages());

	/* A version that is only measured ends here. */
	if (!must_hold)
		return;

	/* No frame buffer was refused, and two more fit. */
	if (refused != 0)
		FAIL("%u frame buffers were refused", refused);
	for (index = 0; index < 2; index++) {
		error = hal_pmem_alloc_limited(FRAME_BYTES, ARM64_PAGE_SIZE, DEVICE_LIMIT, 0, &block);
		if (error != HAL_OK)
			FAIL("one more frame buffer: error %d", error);
		model_take(block, FRAME_BYTES);
	}
}

/* Prints what one page costs on a nearly full machine; a number for the reader, not a limit. */
static void
test_cost(void)
{
	struct timespec before;
	struct timespec after;
	hal_physaddr_t block;
	unsigned index;
	double nanoseconds;

	/* Fills 2 GiB down to its last 100000 pages. */
	memset(&machine, 0, sizeof(machine));
	machine_add(0, 2 * GIB);
	machine_start(1);
	while (allocated_pages + reserved_pages + 100000U < phys_pages)
		(void)hal_pmem_alloc(ARM64_PAGE_SIZE, 0, &block);

	/* Times the next pages, which all come from the first GiB. */
	(void)clock_gettime(CLOCK_MONOTONIC, &before);
	for (index = 0; index < 99000; index++)
		(void)hal_pmem_alloc(ARM64_PAGE_SIZE, 0, &block);
	(void)clock_gettime(CLOCK_MONOTONIC, &after);
	nanoseconds = (double)(after.tv_sec - before.tv_sec) * 1e9 + (double)(after.tv_nsec - before.tv_nsec);
	printf("cost: %.0f ns a page over the last 99000 pages of the first GiB\n", nanoseconds / 99000.0);
}
