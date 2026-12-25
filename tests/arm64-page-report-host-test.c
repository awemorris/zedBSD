/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the line src/hal/arm64/page.c prints when
 * hal_pmem_alloc_limited() finds no run.
 *
 * The test includes the real page.c and replaces what is outside the file.
 * It lays out free and occupied pages by writing the bitmap, asks for a run
 * that cannot fit, and reads the line that comes out.  Every expected figure
 * is counted page by page from the test's own copy of the layout.
 *
 * It checks:
 *   - the free total and the longest run agree with a page-by-page count, for
 *     many random layouts, for runs that lie across the parts the walk takes,
 *     for a machine all free or all occupied, and for limits inside a run,
 *     past RAM and at its end;
 *   - the walk takes the lock once per 8192 pages and prints without it;
 *   - success and a refusal other than "no memory" print nothing;
 *   - a second refusal within five seconds prints nothing and the next line
 *     carries how many were left out;
 *   - without a counter only the first 32 refusals print.
 *
 * Build and run:
 *   sh tests/arm64-page-report-host-test.sh [WORKDIR]
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <hal/hal.h>

#ifndef PAGE_SOURCE
#define PAGE_SOURCE "../src/hal/arm64/page.c"
#endif
#include PAGE_SOURCE

/* The bytes of a page and of a KiB. */
#define PAGE_BYTES 4096ULL
#define KIB 1024ULL

/* The pages of the largest machine the cases lay out: more than four walk parts. */
#define MODEL_PAGES 70000U

/* The counter's rate and the ticks of five seconds at that rate. */
#define COUNTER_HZ 1000ULL
#define FIVE_SECONDS 5000ULL

#define FAIL(...) do { \
	fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
	fprintf(stderr, __VA_ARGS__); \
	fprintf(stderr, "\n"); \
	exit(1); \
} while (0)

/* What one printed line said, decoded. */
struct report {
	unsigned long long size_kib;
	unsigned long long alignment_kib;
	unsigned long long limit;
	unsigned long long free_kib;
	unsigned long long longest_kib;
	unsigned left_out;
};

/* Symbols the real page.c reaches for; arm64_page_init() is not called. */
char __kernel_vma_start[4096];
__asm__(".globl __kernel_vma_end\n.set __kernel_vma_end, __kernel_vma_start + 4096\n");

/* The layout under test: nonzero where a page is free. */
static unsigned char model_free[MODEL_PAGES];

/* How many pages the layout's machine has. */
static uint32_t model_pages;

/* The counter the HAL reads, and whether there is one. */
static uint64_t counter_value;
static int counter_present;

/* The last line printed and how many have been printed since the last reset. */
static char last_line[512];
static unsigned line_count;

/* How often the HAL's locks have been taken since the last reset. */
static unsigned lock_count;

/* The state of the test's own random numbers; the same seed repeats a run. */
static uint64_t random_state;

/* How many checks ran, for the summary. */
static unsigned check_count;

static uint32_t random_below(uint32_t limit);
static void reset_report_state(void);
static void load_layout(uint32_t pages);
static void layout_range(uint32_t first, uint32_t count, int is_free);
static void count_model(uint32_t end, uint64_t *free_pages, uint64_t *longest);
static uint32_t model_end_for(uint64_t max_paddr);
static struct report refuse(uint32_t need, uint64_t max_paddr, int expect_line);
static void check_figures(uint64_t max_paddr);
static void test_random_layouts(void);
static void test_chosen_layouts(void);
static void test_silence(void);
static void test_spacing(void);
static void test_untimed(void);

/* Answers page.c's question for a machine; nothing here asks. */
const struct arm64_fdt_info *
arm64_boot_info(void)
{
	/* No device tree is needed. */
	return NULL;
}

/* Names where the device tree would lie. */
uintptr_t
arm64_boot_fdt_phys(void)
{
	/* Not used. */
	return 0;
}

/* Places the kernel image; not used. */
uintptr_t
arm64_direct_to_phys(
	const void *address)
{
	(void)address;

	/* Not used. */
	return 0;
}

/* Gives a direct-map address; nothing uses it. */
void *
arm64_phys_to_direct(
	uintptr_t address)
{
	/* The number itself is enough. */
	return (void *)address;
}

/* Stands for the interrupt mask, which a single thread does not need. */
uint64_t
arm64_irq_save(void)
{
	/* No state to give back. */
	return 0;
}

/* Stands for the end of the interrupt mask. */
void
arm64_irq_restore(
	uint64_t state)
{
	(void)state;
}

/* Counts the HAL's locks, which disable interrupts first. */
bool
hal_irq_disable(void)
{
	/* Interrupts were on. */
	lock_count++;
	return true;
}

/* Stands for the interrupt switch of the HAL's locks. */
void
hal_irq_enable(void)
{
}

/* Stands for the stall watch a spinning CPU looks at. */
void
arm64_watch_self_check(void)
{
	/* One thread never waits, so the lock was left held. */
	FAIL("the page lock is held forever");
}

/* Drops the boot messages. */
int
hal_puts(
	const char *text)
{
	(void)text;

	/* Succeeded: nothing was printed. */
	return 0;
}

/* Keeps the line the HAL printed, and checks that no lock of page.c is held. */
int
hal_printf(
	const char *format,
	...)
{
	va_list arguments;

	/* A console that waits must not hold the allocator up. */
	if (pmem_lock != 0)
		FAIL("printed with the page lock held");

	va_start(arguments, format);
	vsnprintf(last_line, sizeof(last_line), format, arguments);
	va_end(arguments);
	line_count++;

	/* Succeeded: the line is kept. */
	return 0;
}

/* Gives the counter the HAL spaces its lines by. */
bool
hal_rtc_read_counter(
	uint64_t *value,
	uint64_t *freq_hz)
{
	/* A machine without one refuses. */
	if (!counter_present)
		return false;

	*value = counter_value;
	*freq_hz = COUNTER_HZ;
	return true;
}

/* Fills memory as the HAL's own routine does. */
void *
hal_memset(
	void *destination,
	int value,
	size_t size)
{
	/* The host's routine has the same meaning. */
	return memset(destination, value, size);
}

/* Stops the test if the allocator declares a fatal error. */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	/* No case here runs before the final tables with RAM above the boot map. */
	FAIL("hal_fatal %s:%d %s", file, line, message);
}

/* Reports no page tables; only the memory statistics ask. */
void
hal_arm64_space_memory_stats(
	uint32_t *spaces,
	uint32_t *tables)
{
	*spaces = 0;
	*tables = 0;
}

/* Runs every case. */
int
main(void)
{
	/* The final tables are live, so no allocation stops on the boot map. */
	pmem_tables_live = 1;
	random_state = 0x9e3779b97f4a7c15ULL;

	test_chosen_layouts();
	test_random_layouts();
	test_silence();
	test_spacing();
	test_untimed();

	/* Succeeded: no case failed. */
	printf("PASS (%u checks)\n", check_count);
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

/* Forgets the lines printed before, so that the next refusal is the first one. */
static void
reset_report_state(void)
{
	/* The HAL's spacing state goes back to its boot values. */
	limited_reported_at = 0;
	limited_reports = 0;
	limited_left_out = 0;
	line_count = 0;
	lock_count = 0;
	counter_present = 1;
	counter_value = 100;
}

/* Gives the model's layout to page.c's bitmap: a set bit is occupied. */
static void
load_layout(
	uint32_t pages)
{
	uint32_t page;

	/* Publishes the size and clears the bitmap to all occupied. */
	model_pages = pages;
	phys_pages = pages;
	memset(page_bitmap, 0xff, sizeof(page_bitmap));

	/* Frees each page the model has free. */
	for (page = 0; page < pages; page++) {
		if (model_free[page])
			BIT_CLEAR(page_bitmap, page);
	}

	/* Nothing below the search positions is remembered as occupied. */
	first_free_candidate = 0;
	first_free_high_candidate = PMEM_HIGH_FIRST_PAGE;
}

/* Marks a range of the model free or occupied. */
static void
layout_range(
	uint32_t first,
	uint32_t count,
	int is_free)
{
	/* The same value for every page of the range. */
	memset(model_free + first, is_free, count);
}

/* Counts the model's free pages below end and its longest run, one page at a time. */
static void
count_model(
	uint32_t end,
	uint64_t *free_pages,
	uint64_t *longest)
{
	uint32_t page;
	uint64_t run;

	/* Walks every page below the end. */
	run = 0;
	*free_pages = 0;
	*longest = 0;
	for (page = 0; page < end; page++) {
		if (!model_free[page]) {
			run = 0;
			continue;
		}

		run++;
		(*free_pages)++;
		if (run > *longest)
			*longest = run;
	}
}

/* Gives the number of pages whose last byte the device can address. */
static uint32_t
model_end_for(
	uint64_t max_paddr)
{
	uint32_t end;

	/* A page counts when it is RAM and ends at or below the highest address. */
	end = 0;
	while (end < model_pages && (uint64_t)(end + 1U) * PAGE_BYTES - 1U <= max_paddr)
		end++;

	/* Succeeded: end is the first page out of reach. */
	return end;
}

/* Asks for a run of need pages that does not fit and returns what the line said. */
static struct report
refuse(
	uint32_t need,
	uint64_t max_paddr,
	int expect_line)
{
	struct report report;
	hal_physaddr_t block;
	unsigned before;
	int error;
	int fields;

	/* The request must be refused for want of memory. */
	before = line_count;
	last_line[0] = '\0';
	block = 0;
	error = hal_pmem_alloc_limited((size_t)need * PAGE_BYTES, PAGE_BYTES, max_paddr, 0, &block);
	if (error != HAL_ERR_NOMEM)
		FAIL("need %u: error %d, not NOMEM", need, error);

	/* The line came out exactly when expected. */
	memset(&report, 0, sizeof(report));
	if (!expect_line) {
		if (line_count != before)
			FAIL("an unexpected line: %s", last_line);
		check_count++;
		return report;
	}

	if (line_count != before + 1U)
		FAIL("no line for need %u", need);
	fields = sscanf(last_line, "hal: no run of %llu KiB aligned to %llu KiB up to 0x%llx: %llu KiB free, longest %llu KiB (%u more not shown)",
	    &report.size_kib, &report.alignment_kib, &report.limit, &report.free_kib, &report.longest_kib, &report.left_out);
	if (fields != 6)
		FAIL("cannot read the line: %s", last_line);
	if (report.size_kib != (uint64_t)need * PAGE_BYTES / KIB)
		FAIL("size: %s", last_line);
	if (report.alignment_kib != 4)
		FAIL("alignment: %s", last_line);
	if (report.limit != max_paddr)
		FAIL("limit: %s", last_line);
	check_count++;

	/* Succeeded: the figures of the line. */
	return report;
}

/*
 * Asks for one page more than the longest run below the limit, then compares
 * the line with the page-by-page count and the lock's use with the parts.
 */
static void
check_figures(
	uint64_t max_paddr)
{
	struct report report;
	uint64_t free_pages;
	uint64_t longest;
	uint32_t end;
	uint32_t need;
	unsigned parts;

	/* The model's figures up to the limit. */
	end = model_end_for(max_paddr);
	count_model(end, &free_pages, &longest);

	/*
	 * A request longer than all of RAM need not reach the search.  When the
	 * whole of RAM is one free run, the limit is drawn one page in, so that
	 * the request made is one the search itself refuses.
	 */
	if (longest == model_pages) {
		max_paddr = (uint64_t)(model_pages - 1U) * PAGE_BYTES - 1U;
		end = model_end_for(max_paddr);
		count_model(end, &free_pages, &longest);
	}

	/* A run one page longer than the longest cannot be placed. */
	need = (uint32_t)longest + 1U;

	/* A new first line each time. */
	counter_value += FIVE_SECONDS;
	lock_count = 0;
	report = refuse(need, max_paddr, 1);
	if (report.free_kib != free_pages * PAGE_BYTES / KIB)
		FAIL("free %llu KiB, counted %llu pages: %s", report.free_kib, (unsigned long long)free_pages, last_line);
	if (report.longest_kib != longest * PAGE_BYTES / KIB)
		FAIL("longest %llu KiB, counted %llu pages: %s", report.longest_kib, (unsigned long long)longest, last_line);

	/* One lock for the search, one for the spacing, one for each part of 8192 pages. */
	parts = (end + 8191U) / 8192U;
	if (lock_count != 2U + parts)
		FAIL("locks %u for %u parts", lock_count, parts);
}

/* Lays out the cases that matter at the edges of the walk's parts. */
static void
test_chosen_layouts(void)
{
	uint32_t pages;

	/* A machine of four parts and a bit. */
	pages = 40000U;
	reset_report_state();

	/* All free: the run goes across every part. */
	layout_range(0, pages, 1);
	load_layout(pages);
	check_figures(~0ULL);

	/* All occupied: nothing free and no run. */
	layout_range(0, pages, 0);
	load_layout(pages);
	check_figures(~0ULL);

	/* One run lies across the first part's end, a longer one across the second's. */
	layout_range(8000, 400, 1);
	layout_range(16000, 900, 1);
	load_layout(pages);
	check_figures(~0ULL);

	/* The last page of a part occupied, and the first of the next one. */
	layout_range(0, pages, 1);
	layout_range(8191, 1, 0);
	layout_range(16384, 1, 0);
	load_layout(pages);
	check_figures(~0ULL);

	/* A limit inside a free run, at the end of RAM and past it. */
	layout_range(0, pages, 1);
	layout_range(100, 1, 0);
	load_layout(pages);
	check_figures(12345ULL * PAGE_BYTES - 1U);
	check_figures(12345ULL * PAGE_BYTES + 5U);
	check_figures((uint64_t)pages * PAGE_BYTES - 1U);
	check_figures((uint64_t)pages * PAGE_BYTES);
	check_figures((uint64_t)pages * PAGE_BYTES + (1ULL << 30));
}

/* Lays out random machines of mixed short and long runs. */
static void
test_random_layouts(void)
{
	uint32_t round;
	uint32_t pages;
	uint32_t page;
	uint32_t length;
	uint32_t scale;
	int is_free;
	uint64_t max_paddr;

	/* A thousand layouts, each with runs of one scale and a limit of one kind. */
	reset_report_state();
	for (round = 0; round < 1000U; round++) {
		pages = 1000U + random_below(MODEL_PAGES - 1000U);
		scale = 1U << random_below(15U);
		is_free = (int)random_below(2U);
		page = 0;
		while (page < pages) {
			length = 1U + random_below(scale);
			if (length > pages - page)
				length = pages - page;
			layout_range(page, length, is_free);
			page += length;
			is_free = !is_free;
		}

		load_layout(pages);
		max_paddr = ~0ULL;
		if (random_below(2U) != 0)
			max_paddr = (uint64_t)random_below(pages + 100U) * PAGE_BYTES + random_below(2U) * 4095U;
		check_figures(max_paddr);
	}
}

/* Checks that only a refusal for want of memory says anything. */
static void
test_silence(void)
{
	hal_physaddr_t block;
	int error;

	/* A free machine. */
	layout_range(0, 2000U, 1);
	load_layout(2000U);
	reset_report_state();

	/* A request that fits prints nothing. */
	error = hal_pmem_alloc_limited(16U * PAGE_BYTES, PAGE_BYTES, ~0ULL, 0, &block);
	if (error != HAL_OK)
		FAIL("allocation: %d", error);

	/* Arguments the allocator refuses print nothing either. */
	error = hal_pmem_alloc_limited(0, PAGE_BYTES, ~0ULL, 0, &block);
	if (error != HAL_ERR_INVALID)
		FAIL("size 0: %d", error);
	error = hal_pmem_alloc_limited(PAGE_BYTES, 100, ~0ULL, 0, &block);
	if (error != HAL_ERR_INVALID)
		FAIL("alignment 100: %d", error);
	error = hal_pmem_alloc_limited(PAGE_BYTES, PAGE_BYTES, ~0ULL, 3, &block);
	if (error != HAL_ERR_INVALID)
		FAIL("boundary 3: %d", error);
	if (line_count != 0)
		FAIL("a line: %s", last_line);
	if (limited_reports != 0 || limited_left_out != 0)
		FAIL("the spacing state moved");
	check_count++;
}

/* Checks the five seconds between lines and the count of the ones left out. */
static void
test_spacing(void)
{
	struct report report;

	/* A full machine refuses everything. */
	layout_range(0, 2000U, 0);
	load_layout(2000U);
	reset_report_state();

	/* The first line has left nothing out. */
	report = refuse(1, ~0ULL, 1);
	if (report.left_out != 0)
		FAIL("first: %s", last_line);

	/* Three refusals inside five seconds, the last one a tick before the end. */
	counter_value += 1;
	refuse(1, ~0ULL, 0);
	counter_value += 1;
	refuse(1, ~0ULL, 0);
	counter_value = 100 + FIVE_SECONDS - 1U;
	refuse(1, ~0ULL, 0);

	/* At five seconds the next line carries the three. */
	counter_value = 100 + FIVE_SECONDS;
	report = refuse(1, ~0ULL, 1);
	if (report.left_out != 3)
		FAIL("after five seconds: %s", last_line);

	/* The new line starts the next five seconds. */
	refuse(1, ~0ULL, 0);
	counter_value += FIVE_SECONDS;
	report = refuse(1, ~0ULL, 1);
	if (report.left_out != 1)
		FAIL("second wait: %s", last_line);
}

/* Checks that a machine without a counter prints the first 32 lines only. */
static void
test_untimed(void)
{
	unsigned index;

	/* A full machine, no counter. */
	layout_range(0, 2000U, 0);
	load_layout(2000U);
	reset_report_state();
	counter_present = 0;

	/* 32 lines, then silence. */
	for (index = 0; index < 32U; index++)
		refuse(1, ~0ULL, 1);
	for (index = 0; index < 8U; index++)
		refuse(1, ~0ULL, 0);
	if (line_count != 32U)
		FAIL("%u lines", line_count);
}
