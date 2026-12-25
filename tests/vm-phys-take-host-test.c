/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the claims of physical memory on the host.
 *
 * The kernel sources src/kern/vm/phys.c and vm-commit-logic.c are included
 * into this file, so the book of the free memory, the lock around it, the
 * floors and the helpers of the kernel's own allocations run as they are
 * built.  Only what they call outside those files is replaced: the HAL's
 * memory statistics and its calls that take memory, the commit books' pin,
 * unpin and statistics, the clock, the log, the current thread and the
 * interrupt state.
 *
 * It checks that a claim is refused below its floor and accepted at it, that
 * claims running at the same time see each other, that a claim is ended by
 * settle or cancel, that a page taken by another CPU while the HAL is read is
 * not missed, that a low reading does not outlive memory that was freed
 * while nothing was taken, that the pair of the book is written under an odd
 * sequence number, that a refusal is noted in the thread with the count of
 * pages freed, that the helpers of the kernel's own allocations count and
 * claim together and undo each other, that the pages a map or a fork run may
 * take are those the table arithmetic gives, and that the calls of the HAL
 * that take memory are preceded by a claim and followed by its end.  A run
 * of maps (fault-around's window) claims once at its first map and settles
 * once at its end, also when the HAL fails in its midst, and claims for each
 * map in a build with VM_SPACE_MAP_RUN_PER_PAGE (sparcv9); a debug build
 * stops a run's map of more than a page or outside the run's block.  A
 * refused kernel allocation writes one line that names the refusal (the
 * floor, or the pinned or the total limit of the books), less often while
 * the refusals go on, with the count of those that got no line.
 *
 * Build and run through tests/vm-phys-take-host-test.sh.  The last line is
 * "vm-phys-take-host-test: PASS".
 */

#include "../src/kern/vm/phys.c"
#include "../src/kern/vm/vm-commit-logic.c"
#include <kern/vm-phys-hal.h>

int printf(const char *, ...);
int strcmp(const char *, const char *);
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* A machine of 1 GiB: its old reserve is 512 pages. */
#define RAM_PAGES	262144ULL
#define PAGE_BYTES	4096ULL

/* The floors the tests publish. */
#define FLOOR_FRAME	1200U
#define FLOOR_KERNEL	800U

/* What the stubs say and count. */
static uint64_t stub_free_pages;
static void (*stub_memstat_hook)(void);
static unsigned stub_memstat_reads;
static struct thread *stub_thread;
static unsigned stub_irq_depth;
static bool stub_in_interrupt;
static void **stub_fatal_jump;
static unsigned stub_fatal_seen;
static uint64_t stub_pinned;
static int stub_pin_refuses;
static unsigned stub_pin_calls;
static unsigned stub_unpin_calls;
static struct vm_commit_stats stub_stats;
static uint64_t stub_ticks;
static unsigned stub_log_lines;
static char stub_log_reason[16];
static unsigned stub_log_pages;
static unsigned long long stub_log_available;
static unsigned long long stub_log_free;
static unsigned stub_log_more;

/* What the HAL calls did. */
static unsigned stub_map_calls;
static unsigned stub_map_fail_at;	/* the map call that fails, 0 for none */
static unsigned stub_space_creates;
static unsigned stub_task_creates;
static unsigned stub_task_forks;
static uint64_t stub_inflight_seen;
static struct thread test_thread;

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	/* A stop a test expects comes back to the test. */
	if (stub_fatal_jump != NULL) {
		stub_fatal_seen++;
		__builtin_longjmp(stub_fatal_jump, 1);
	}
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

void
hal_assert(
	const char *file,
	int line,
	const char *expression)
{
	hal_fatal(file, line, expression);
}

bool
hal_irq_disable(void)
{
	stub_irq_depth++;
	return true;
}

void
hal_irq_enable(void)
{
	CHECK(stub_irq_depth > 0U);
	stub_irq_depth--;
}

void
hal_get_memstat(
	struct hal_memstat *stat)
{
	uint64_t reading;

	/* The HAL is read outside the lock of the book. */
	CHECK(atomic_load_acquire(&phys_lock) == 0U);
	stub_memstat_reads++;
	reading = stub_free_pages;
	if (stub_memstat_hook != NULL)
		stub_memstat_hook();
	kern_memset(stat, 0, sizeof(*stat));
	stat->physical_total = RAM_PAGES * PAGE_BYTES;
	stat->physical_free = reading * PAGE_BYTES;
}

bool
kern_in_interrupt(void)
{
	return stub_in_interrupt;
}

struct thread *
thread_current(void)
{
	return stub_thread;
}

int
vm_commit_pin(
	enum vm_commit_pin_kind kind,
	size_t pages)
{
	CHECK(kind == VM_COMMIT_PIN_KERNEL);
	stub_pin_calls++;
	if (stub_pin_refuses)
		return ENOMEM;
	stub_pinned += pages;
	return 0;
}

void
vm_commit_unpin(
	enum vm_commit_pin_kind kind,
	size_t pages)
{
	CHECK(kind == VM_COMMIT_PIN_KERNEL);
	CHECK(stub_pinned >= pages);
	stub_unpin_calls++;
	stub_pinned -= pages;
}

void
vm_commit_get_stats(
	struct vm_commit_stats *output)
{
	/* The books are read outside the lock of the free memory. */
	CHECK(atomic_load_acquire(&phys_lock) == 0U);
	*output = stub_stats;
}

uint64_t
clock_ticks(void)
{
	return stub_ticks;
}

/* One tick is a millisecond here. */
uint64_t
kern_ticks_to_ms(
	uint64_t ticks)
{
	return ticks;
}

int
kern_log_write_unblocked(
	const char *bytes,
	size_t length)
{
	char text[256];
	int fields;
	int used;

	/* The line is written outside the lock of the free memory. */
	CHECK(atomic_load_acquire(&phys_lock) == 0U);

	/* It is one whole line, whose figures are kept for the test. */
	CHECK(length > 0 && length < sizeof(text));
	memcpy(text, bytes, length);
	text[length] = '\0';
	used = 0;
	fields = sscanf(text, "kern: kernel memory refused (%15[^)]): %u pages; available=%llu free=%llu KiB (%u more)%n",
	    stub_log_reason, &stub_log_pages, &stub_log_available, &stub_log_free, &stub_log_more, &used);
	CHECK(fields == 5);
	CHECK((size_t)used + 1U == length && text[used] == '\n');
	stub_log_lines++;
	return 0;
}

int
hal_space_map(
	hal_space_t space,
	void *vaddr,
	hal_physaddr_t paddr,
	size_t size,
	uint32_t attr)
{
	(void)space;
	(void)vaddr;
	(void)paddr;
	(void)size;
	(void)attr;
	stub_map_calls++;

	/* The pages the call may take are claimed while it runs. */
	stub_inflight_seen = phys_book.inflight;
	if (stub_map_calls == stub_map_fail_at)
		return HAL_ERR_NOMEM;
	return HAL_OK;
}

hal_space_t
hal_space_create(void)
{
	stub_space_creates++;
	stub_inflight_seen = phys_book.inflight;
	return (hal_space_t)&stub_space_creates;
}

hal_task_t
hal_task_create(
	hal_space_t space,
	void (*start)(void *p),
	void *arg,
	void *user_stack_pointer)
{
	(void)space;
	(void)start;
	(void)arg;
	(void)user_stack_pointer;
	stub_task_creates++;
	stub_inflight_seen = phys_book.inflight;
	return (hal_task_t)&stub_task_creates;
}

hal_task_t
hal_task_fork_current(
	hal_space_t child_space,
	intptr_t child_syscall_result)
{
	(void)child_space;
	(void)child_syscall_result;
	stub_task_forks++;
	stub_inflight_seen = phys_book.inflight;
	return (hal_task_t)&stub_task_forks;
}

/* Puts the book, the floors and the stubs back as they were at the boot. */
static void
reset(
	uint64_t free_pages)
{
	kern_memset(&phys_book, 0, sizeof(phys_book));
	phys_freed_pages = 0;
	atomic_store_release(&phys_lock, 0U);
	atomic_store_release(&free_min_old_pages, 0U);
	atomic_store_release(&floor_frame_pages, 0U);
	atomic_store_release(&floor_kernel_pages, 0U);
	vm_phys_floor_frame_set(FLOOR_FRAME);
	vm_phys_floor_kernel_set(FLOOR_KERNEL);

	stub_free_pages = free_pages;
	stub_memstat_hook = NULL;
	stub_memstat_reads = 0;
	stub_irq_depth = 0;
	stub_in_interrupt = false;
	stub_fatal_jump = NULL;
	stub_fatal_seen = 0;
	stub_pinned = 0;
	stub_pin_refuses = 0;
	stub_pin_calls = 0;
	stub_unpin_calls = 0;
	stub_map_calls = 0;
	stub_map_fail_at = 0;
	stub_space_creates = 0;
	stub_task_creates = 0;
	stub_task_forks = 0;
	stub_inflight_seen = 0;
	kern_memset(&test_thread, 0, sizeof(test_thread));
	stub_thread = &test_thread;

	phys_refusal_log_ms = 0;
	phys_refusal_gap_ms = 0;
	phys_refusal_unlogged = 0;
	kern_memset(&stub_stats, 0, sizeof(stub_stats));
	stub_ticks = 0;
	stub_log_lines = 0;
	stub_log_reason[0] = '\0';
	stub_log_pages = 0;
	stub_log_available = 0;
	stub_log_free = 0;
	stub_log_more = 0;
}

/* The floors: the frame floor is the larger of the old reserve and the published one, the kernel floor is its own, a token has none. */
static void
test_floors(void)
{
	reset(100000);
	CHECK(phys_floor_pages(VM_PHYS_FLOOR_FRAME) == FLOOR_FRAME);
	CHECK(phys_floor_pages(VM_PHYS_FLOOR_KERNEL) == FLOOR_KERNEL);
	CHECK(phys_floor_pages(VM_PHYS_FLOOR_TOKEN) == 0);

	/* Before the books publish anything the frame floor is the old reserve (a 512th of the RAM) and the kernel has none. */
	vm_phys_floor_frame_set(0);
	vm_phys_floor_kernel_set(0);
	CHECK(phys_floor_pages(VM_PHYS_FLOOR_FRAME) == RAM_PAGES / 512);
	CHECK(phys_floor_pages(VM_PHYS_FLOOR_KERNEL) == 0);
	CHECK(stub_irq_depth == 0U);
}

/* A claim is accepted at its floor and refused one page below; the claim of a refused one is not left. */
static void
test_floor_boundary(void)
{
	reset(1000);

	/* 1000 free, 200 taken leaves 800: the floor of the kernel, which is allowed. */
	CHECK(vm_phys_take(200, VM_PHYS_FLOOR_KERNEL) == 0);
	CHECK(phys_book.inflight == 200);

	/* One page more would leave 799, and the claim of the refused one is not kept. */
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_KERNEL) == ENOMEM);
	CHECK(phys_book.inflight == 200);

	/* The allocation ran: the pages move to taken, and the HAL now reports 800. */
	vm_phys_settle(200);
	CHECK(phys_book.inflight == 0);
	CHECK(phys_book.taken == 200);
	stub_free_pages = 800;
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_KERNEL) == ENOMEM);

	/* One more page free and the same claim leaves exactly the floor. */
	stub_free_pages = 801;
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_KERNEL) == 0);

	/* An allocation that did not run gives its claim back. */
	vm_phys_cancel(1);
	CHECK(phys_book.inflight == 0);
	CHECK(phys_book.taken == 200);

	/* The frame floor is higher: 1000 free is not enough for even a page. */
	stub_free_pages = 1000;
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_FRAME) == ENOMEM);

	/* A token's claim has no floor. */
	CHECK(vm_phys_take(1000, VM_PHYS_FLOOR_TOKEN) == 0);
	vm_phys_cancel(1000);

	/* Nothing to claim is never refused and asks nothing. */
	stub_memstat_reads = 0;
	CHECK(vm_phys_take(0, VM_PHYS_FLOOR_FRAME) == 0);
	CHECK(stub_memstat_reads == 0);
	CHECK(stub_irq_depth == 0U);
}

/* Claims that run at the same time see each other. */
static void
test_concurrent_claims(void)
{
	reset(1000);

	/* 150 alone would leave 850; with another 60 claimed beside it the second would leave 790. */
	CHECK(vm_phys_take(150, VM_PHYS_FLOOR_KERNEL) == 0);
	CHECK(vm_phys_take(60, VM_PHYS_FLOOR_KERNEL) == ENOMEM);

	/* Once the first has ended without taking, the second fits. */
	vm_phys_cancel(150);
	CHECK(vm_phys_take(60, VM_PHYS_FLOOR_KERNEL) == 0);
	vm_phys_cancel(60);
	CHECK(phys_book.inflight == 0);
}

/* Another CPU allocated while the HAL was read: its page is counted. */
static void
hook_other_cpu_takes_100(void)
{
	/* The other CPU's claim ran and ended after the reading of the HAL, which does not include it. */
	phys_book.taken += 100;
}

static void
test_reading_race(void)
{
	reset(1000);

	/* The reading is 1000, 100 pages were taken after it, and 150 are asked for: 750 would be left, below 800. */
	stub_memstat_hook = hook_other_cpu_takes_100;
	CHECK(vm_phys_take(150, VM_PHYS_FLOOR_KERNEL) == ENOMEM);
	CHECK(phys_book.inflight == 0);
}

/* A low reading does not hold after memory is freed with nothing taken in between. */
static void
test_stale_low_reading(void)
{
	reset(1000);

	/* Refused, with the HAL's reading of 1000 below the frame floor of 1200. */
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_FRAME) == ENOMEM);

	/* Memory is freed; nothing was taken, so the count of taken pages has not moved. */
	stub_free_pages = 5000;
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_FRAME) == 0);
	vm_phys_settle(1);

	/* The larger reading, taken at the same count as the low one, is the one the book holds. */
	CHECK(phys_book.snapshot == 5000);

	/* The book keeps a reading that is newer by the count of taken pages. */
	stub_free_pages = 4999;
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_FRAME) == 0);
	vm_phys_cancel(1);
}

/*
 * Another CPU stored a newer pair, with a low reading, while the HAL was
 * read.  The frame floor reads the HAL first, so the pair is stored at the
 * second reading, the one that judges the claim.
 */
static unsigned low_pair_reads;

static void
hook_other_cpu_stores_low_pair(void)
{
	low_pair_reads++;
	if (low_pair_reads != 2U)
		return;
	phys_book.snapshot = 100;
	phys_book.base = 7;
	phys_book.taken = 7;
}

/* A fresh reading is judged by itself, whatever pair the book keeps after another CPU's newer one. */
static void
test_newer_low_pair(void)
{
	reset(5000);

	/* The book had no reading, so the claim asks the HAL; meanwhile the book gets a newer pair that is low (100 pages at count 7). */
	low_pair_reads = 0;
	stub_memstat_hook = hook_other_cpu_stores_low_pair;
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_FRAME) == 0);
	vm_phys_settle(1);

	/* The fresh reading was older by count than the book's pair and was dropped from the book; the claim was judged by the fresh reading (5000, less the 7 taken since). */
	CHECK(phys_book.snapshot == 100);
	CHECK(phys_book.base == 7);
}

/* The estimate is believed while it is well clear of the floor: the HAL is not asked each time. */
static void
test_estimate_is_used(void)
{
	unsigned reads;
	unsigned index;

	reset(100000);

	/* The first claim reads the HAL, which the book has no reading of yet; then taking a page settles and moves the count. */
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_KERNEL) == 0);
	vm_phys_settle(1);
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_KERNEL) == 0);
	vm_phys_settle(1);
	reads = stub_memstat_reads;

	/* From now the book's pair (a reading and the count it was read at) is newer than the count of taken pages and holds. */
	for (index = 0; index < 50; index++) {
		CHECK(vm_phys_take(1, VM_PHYS_FLOOR_KERNEL) == 0);
		vm_phys_settle(1);
	}
	CHECK(stub_memstat_reads <= reads + 1U);
}

/* The pair is written under an odd sequence number, and the number is even again after. */
static void
test_pair_sequence(void)
{
	uint64_t before;

	reset(100000);
	CHECK((phys_book.sequence & 1U) == 0);
	before = phys_book.sequence;
	CHECK(vm_phys_take(1, VM_PHYS_FLOOR_KERNEL) == 0);
	vm_phys_settle(1);
	CHECK((phys_book.sequence & 1U) == 0);
	CHECK(phys_book.sequence == before + 2U);

	/*
	 * A refusal that read the HAL wrote the pair as well.  The book holds
	 * the first reading (100000 pages), so a claim of that many pages is
	 * not settled by the book and asks the HAL, which has 10 free.
	 */
	stub_free_pages = 10;
	before = phys_book.sequence;
	CHECK(vm_phys_take(100000, VM_PHYS_FLOOR_FRAME) == ENOMEM);
	CHECK(phys_book.sequence == before + 2U);
}

/* A refusal is noted in the thread: the floor, the pages and the count of pages freed at that moment. */
static void
test_shortage_note(void)
{
	reset(1000);
	vm_phys_freed(7);
	vm_phys_freed(5);
	CHECK(vm_phys_freed_mark() == 12);

	CHECK(vm_phys_take(33, VM_PHYS_FLOOR_FRAME) == ENOMEM);
	CHECK(test_thread.vm_last_shortage.floor == VM_PHYS_FLOOR_FRAME);
	CHECK(test_thread.vm_last_shortage.pages == 33);
	CHECK(test_thread.vm_last_shortage.freed_mark == 12);

	vm_phys_freed(3);
	CHECK(vm_phys_take(9, VM_PHYS_FLOOR_KERNEL) == 0);
	vm_phys_cancel(9);
	/* The free memory fell without a claim: the book holds a reading that is too high, so it is cleared and the claim asks the HAL. */
	stub_free_pages = 800;
	kern_memset(&phys_book, 0, sizeof(phys_book));
	CHECK(vm_phys_take(4, VM_PHYS_FLOOR_KERNEL) == ENOMEM);
	CHECK(test_thread.vm_last_shortage.floor == VM_PHYS_FLOOR_KERNEL);
	CHECK(test_thread.vm_last_shortage.pages == 4);
	CHECK(test_thread.vm_last_shortage.freed_mark == 15);

	/*
	 * A refusal inside an interrupt is a refusal, and does not write into
	 * the thread the interrupt came on.
	 */
	stub_in_interrupt = true;
	CHECK(vm_phys_take(77, VM_PHYS_FLOOR_FRAME) == ENOMEM);
	CHECK(test_thread.vm_last_shortage.floor == VM_PHYS_FLOOR_KERNEL);
	CHECK(test_thread.vm_last_shortage.pages == 4);
	CHECK(test_thread.vm_last_shortage.freed_mark == 15);
	stub_in_interrupt = false;
	CHECK(vm_phys_take(77, VM_PHYS_FLOOR_FRAME) == ENOMEM);
	CHECK(test_thread.vm_last_shortage.pages == 77);

	/* Without a thread (early in the boot) a refusal is still a refusal. */
	stub_thread = NULL;
	CHECK(vm_phys_take(4, VM_PHYS_FLOOR_KERNEL) == ENOMEM);
	stub_thread = &test_thread;
	CHECK(stub_irq_depth == 0U);
}

/* The helpers of the kernel's own allocations count and claim together and undo each other. */
static void
test_kernel_helpers(void)
{
	reset(100000);

	/* A claim that is allowed counts the pages as pinned and claims them. */
	CHECK(vm_phys_kernel_take(10) == 0);
	CHECK(stub_pinned == 10);
	CHECK(phys_book.inflight == 10);
	vm_phys_kernel_settle(10);
	CHECK(phys_book.inflight == 0);
	CHECK(phys_book.taken == 10);
	CHECK(stub_pinned == 10);

	/* Giving the memory back takes the count back and notes the pages freed. */
	vm_phys_kernel_freed(10);
	CHECK(stub_pinned == 0);
	CHECK(vm_phys_freed_mark() == 10);

	/* A failed allocation takes the count and the claim back. */
	CHECK(vm_phys_kernel_take(7) == 0);
	vm_phys_kernel_cancel(7);
	CHECK(stub_pinned == 0);
	CHECK(phys_book.inflight == 0);
	CHECK(phys_book.taken == 10);

	/* The books refusing the count claims nothing. */
	stub_pin_refuses = 1;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(phys_book.inflight == 0);
	CHECK(stub_pinned == 0);
	stub_pin_refuses = 0;

	/* The floor refusing the claim takes the count back: 805 free less 6 is 799, below 800. */
	reset(805);
	CHECK(vm_phys_kernel_take(6) == ENOMEM);
	CHECK(stub_pinned == 0);
	CHECK(phys_book.inflight == 0);
	CHECK(stub_pin_calls == 1);
	CHECK(stub_unpin_calls == 1);
}

/*
 * Books of 1000 pages with a superuser's reserve of 100 and a kernel's
 * share of 32: 150 pages of the anonymous side (200 reserved, 50 of them
 * locked) and 300 pinned are held, so an ordinary user can map 418 pages
 * more, and of the pinned limit of 800 with a reserve of 40, pin 460.
 */
static void
set_stats(void)
{
	stub_stats.limit_pages = 1000;
	stub_stats.root_reserve_t_pages = 100;
	stub_stats.kernel_share_pages = 32;
	stub_stats.used_pages = 200;
	stub_stats.lock_anon_pages = 50;
	stub_stats.pinned_used_pages = 300;
	stub_stats.pinned_limit_pages = 800;
	stub_stats.root_reserve_p_pages = 40;
}

/* A refused kernel allocation says why, less often while the refusals go on, and how many were not said. */
static void
test_refusal_report(void)
{
	/* The books refuse, with room left in the pinned limit: the total limit is what refused. */
	reset(805);
	set_stats();
	stub_pin_refuses = 1;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 1U);
	CHECK(strcmp(stub_log_reason, "commit T") == 0);
	CHECK(stub_log_pages == 5U);
	CHECK(stub_log_available == 418U * 4U);
	CHECK(stub_log_free == 805U * 4U);
	CHECK(stub_log_more == 0U);
	CHECK(stub_irq_depth == 0U);

	/* Within the second no line is written and the refusals are counted. */
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	stub_ticks = 999;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 1U);

	/* At the second the next one is written with their count, and the count starts again. */
	stub_ticks = 1000;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 2U);
	CHECK(stub_log_more == 2U);

	/* The next gap is ten seconds, and every later one a minute. */
	stub_ticks = 10999;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 2U);
	stub_ticks = 11000;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 3U);
	CHECK(stub_log_more == 1U);
	stub_ticks = 70999;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 3U);
	stub_ticks = 71000;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 4U);
	stub_ticks = 130999;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 4U);

	/* A line two minutes after the one before starts again at a second; one just short of that does not. */
	stub_ticks = 190999;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 5U);
	stub_ticks = 191999;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 5U);
	stub_ticks = 310999;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 6U);
	stub_ticks = 311999;
	CHECK(vm_phys_kernel_take(5) == ENOMEM);
	CHECK(stub_log_lines == 7U);
	CHECK(stub_log_more == 0U);

	/* A request past the room of the pinned limit (460 pages) names it. */
	reset(805);
	set_stats();
	stub_pin_refuses = 1;
	CHECK(vm_phys_kernel_take(461) == ENOMEM);
	CHECK(strcmp(stub_log_reason, "commit P") == 0);
	stub_ticks = 1000;
	CHECK(vm_phys_kernel_take(460) == ENOMEM);
	CHECK(strcmp(stub_log_reason, "commit T") == 0);

	/* The floor's refusal names the floor, after the count is taken back. */
	reset(805);
	set_stats();
	CHECK(vm_phys_kernel_take(6) == ENOMEM);
	CHECK(stub_unpin_calls == 1U);
	CHECK(stub_log_lines == 1U);
	CHECK(strcmp(stub_log_reason, "floor") == 0);
	CHECK(stub_log_pages == 6U);
}

/* The pages the HAL may take to map a range and the pages a fork must have taken for a run are those of the table arithmetic. */
static void
test_map_pages(void)
{
	/* One page needs a table and a record at each of the three levels. */
	CHECK(vm_phys_map_pages_for_range(0, 4096) == 6);

	/* Two pages across a 2 MiB boundary touch two leaf tables, one of the next level and one above: four tables, two pages each. */
	CHECK(vm_phys_map_pages_for_range(2097152 - 4096, 2097152 + 4096) == 8);
	CHECK(vm_phys_fork_run_pages(2097152 - 4096, 2097152 + 4096) == 8);

	/* A run of a single page costs the six pages the map of a page does, whichever bound is smaller. */
	CHECK(vm_phys_fork_run_pages(8192, 12288) == 6);

	/* A run of 4 MiB from a 4 MiB boundary: two leaf tables and one of each upper level, not 1024 pages' worth. */
	CHECK(vm_phys_fork_run_pages(4194304, 8388608) == 8);

	/* An empty run takes nothing. */
	CHECK(vm_phys_fork_run_pages(4096, 4096) == 0);

	/* The constant for one page is the same six. */
	CHECK(VM_PHYS_MAP_PAGES == 6U);
}

/* The calls of the HAL that take memory are preceded by a claim, which is held while they run and ended after. */
static void
test_hal_wrappers(void)
{
	hal_space_t space;
	hal_task_t task;

	reset(100000);
	CHECK(vm_space_map((hal_space_t)&space, (void *)0x1000, 0x2000, 4096, 0,
	    VM_PHYS_MAP_PAGES) == HAL_OK);
	CHECK(stub_map_calls == 1);
	CHECK(stub_inflight_seen == VM_PHYS_MAP_PAGES);
	CHECK(phys_book.inflight == 0);
	CHECK(phys_book.taken == VM_PHYS_MAP_PAGES);

	space = vm_space_create();
	CHECK(space != NULL);
	CHECK(stub_inflight_seen == VM_SPACE_HAL_PAGES);
	CHECK(phys_book.inflight == 0);

	task = vm_task_create(space, NULL, NULL, NULL);
	CHECK(task != NULL);
	CHECK(stub_inflight_seen == KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES);
	CHECK(phys_book.inflight == 0);
	task = vm_task_fork_current(space, 0);
	CHECK(task != NULL);
	CHECK(stub_inflight_seen == KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES);
	CHECK(phys_book.inflight == 0);

	/* A claim the floor refuses stops the call: the HAL is not asked, and the answer is the HAL's own failure to find memory. */
	reset(801);
	CHECK(vm_space_map((hal_space_t)&space, (void *)0x1000, 0x2000, 4096, 0,
	    VM_PHYS_MAP_PAGES) == HAL_ERR_NOMEM);
	CHECK(vm_space_create() == NULL);
	CHECK(vm_task_create(NULL, NULL, NULL, NULL) == NULL);
	CHECK(vm_task_fork_current(NULL, 0) == NULL);
	CHECK(stub_map_calls == 0);
	CHECK(stub_space_creates == 0);
	CHECK(stub_task_creates == 0);
	CHECK(stub_task_forks == 0);
	CHECK(phys_book.inflight == 0);
}

/*
 * A run of maps inside one block claims once, at its first map, holds the
 * claim of one map while each runs, and settles it once at its end: the book
 * is entered twice for the run, where one wrapper per page enters it twice
 * for each page.  A HAL that fails in the midst of the run leaves the claim
 * to the end.  With VM_SPACE_MAP_RUN_PER_PAGE each map claims and settles
 * its own, as the wrapper does.
 */
static void
test_map_run(void)
{
	struct vm_space_map_run run;
	hal_space_t space;
	unsigned index;
	int status;

	/* Fifteen neighbours of a window take one claim of one map. */
	reset(100000);
	vm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);
	CHECK(phys_book.inflight == 0);
	for (index = 0; index < 15; index++) {
		CHECK(vm_space_map_run_page(&run, (hal_space_t)&space,
		    (void *)(uintptr_t)(0x10000 + index * 4096), 0x2000, 4096,
		    0) == HAL_OK);
		CHECK(stub_inflight_seen == VM_PHYS_MAP_PAGES);
#ifdef VM_SPACE_MAP_RUN_PER_PAGE
		CHECK(phys_book.inflight == 0);
		CHECK(phys_book.taken == (index + 1U) * VM_PHYS_MAP_PAGES);
#else
		CHECK(phys_book.inflight == VM_PHYS_MAP_PAGES);
#endif
	}
	vm_space_map_run_end(&run);
	CHECK(stub_map_calls == 15);
	CHECK(phys_book.inflight == 0);
#ifdef VM_SPACE_MAP_RUN_PER_PAGE
	CHECK(phys_book.taken == 15U * VM_PHYS_MAP_PAGES);
#else
	CHECK(phys_book.taken == VM_PHYS_MAP_PAGES);
#endif

	/* The same pages one wrapper each settle fifteen claims. */
	reset(100000);
	for (index = 0; index < 15; index++) {
		CHECK(vm_space_map((hal_space_t)&space,
		    (void *)(uintptr_t)(0x10000 + index * 4096), 0x2000, 4096,
		    0, VM_PHYS_MAP_PAGES) == HAL_OK);
	}
	CHECK(phys_book.taken == 15U * VM_PHYS_MAP_PAGES);

	/* A HAL that fails at the fifth map leaves the claim to the end. */
	reset(100000);
	stub_map_fail_at = 5;
	vm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);
	for (index = 0; index < 15; index++) {
		status = vm_space_map_run_page(&run, (hal_space_t)&space,
		    (void *)(uintptr_t)(0x10000 + index * 4096), 0x2000, 4096,
		    0);
		if (status != HAL_OK)
			break;
	}
	CHECK(index == 4);
	CHECK(status == HAL_ERR_NOMEM);
	CHECK(stub_map_calls == 5);
#ifdef VM_SPACE_MAP_RUN_PER_PAGE
	CHECK(phys_book.inflight == 0);
	CHECK(phys_book.taken == 5U * VM_PHYS_MAP_PAGES);
#else
	CHECK(phys_book.inflight == VM_PHYS_MAP_PAGES);
	CHECK(phys_book.taken == 0);
#endif
	vm_space_map_run_end(&run);
	CHECK(phys_book.inflight == 0);
#ifdef VM_SPACE_MAP_RUN_PER_PAGE
	CHECK(phys_book.taken == 5U * VM_PHYS_MAP_PAGES);
#else
	CHECK(phys_book.taken == VM_PHYS_MAP_PAGES);
#endif

	/* A run that maps nothing claims nothing and ends nothing. */
	reset(100000);
	vm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);
	vm_space_map_run_end(&run);
	CHECK(phys_book.inflight == 0);
	CHECK(phys_book.taken == 0);

	/* A claim the floor refuses stops the run's map before the HAL. */
	reset(801);
	vm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);
	CHECK(vm_space_map_run_page(&run, (hal_space_t)&space,
	    (void *)0x10000, 0x2000, 4096, 0) == HAL_ERR_NOMEM);
	vm_space_map_run_end(&run);
	CHECK(stub_map_calls == 0);
	CHECK(phys_book.inflight == 0);
	CHECK(phys_book.taken == 0);

	/* The span of a run is the 68040's leaf table, aligned. */
	CHECK(VM_SPACE_MAP_RUN_SPAN == 256U * 1024U);
}

#ifdef CONFIG_VM_COMMIT_VERIFY
/* Runs one call that must stop the kernel; reports whether it did. */
#define EXPECT_FATAL(call)						\
	({								\
		void *jump[5];						\
		unsigned seen_before = stub_fatal_seen;			\
		stub_fatal_jump = jump;					\
		if (__builtin_setjmp(jump) == 0) {			\
			call;						\
		}							\
		stub_fatal_jump = NULL;					\
		stub_irq_depth = 0;					\
		atomic_store_release(&phys_lock, 0U);			\
		stub_fatal_seen != seen_before;				\
	})

/* A debug build stops a settle or a cancel of more than is in flight. */
static void
test_inflight_assert(void)
{
	reset(100000);

	/* Nothing is in flight: any settle or cancel is beyond it. */
	CHECK(EXPECT_FATAL(vm_phys_settle(1)));
	CHECK(EXPECT_FATAL(vm_phys_cancel(1)));
	CHECK(EXPECT_FATAL(vm_phys_kernel_settle(1)));

	/* A claim ended twice is stopped the second time. */
	reset(100000);
	CHECK(vm_phys_take(8, VM_PHYS_FLOOR_KERNEL) == 0);
	vm_phys_settle(8);
	CHECK(EXPECT_FATAL(vm_phys_settle(8)));
	reset(100000);
	CHECK(vm_phys_take(8, VM_PHYS_FLOOR_KERNEL) == 0);
	vm_phys_cancel(8);
	CHECK(EXPECT_FATAL(vm_phys_cancel(8)));

	/* A claim larger than the one made is stopped; an exact one and a partial one are not. */
	reset(100000);
	CHECK(vm_phys_take(8, VM_PHYS_FLOOR_KERNEL) == 0);
	CHECK(EXPECT_FATAL(vm_phys_settle(9)));
	reset(100000);
	CHECK(vm_phys_take(8, VM_PHYS_FLOOR_KERNEL) == 0);
	vm_phys_settle(5);
	vm_phys_cancel(3);
	CHECK(phys_book.inflight == 0);
	CHECK(stub_fatal_seen == 0);
}

/*
 * A debug build stops a run's map of more than a page and one outside the
 * aligned block of the run's first map, before the HAL is asked.
 */
static void
test_map_run_assert(void)
{
	struct vm_space_map_run run;
	hal_space_t space;

	/* Two pages in one map are stopped. */
	reset(100000);
	vm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);
	CHECK(EXPECT_FATAL(vm_space_map_run_page(&run, (hal_space_t)&space,
	    (void *)0x10000, 0x2000, 8192, 0)));
	CHECK(stub_map_calls == 0);

	/* The last page of the block is in it; the first of the next is not. */
	reset(100000);
	vm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);
	CHECK(vm_space_map_run_page(&run, (hal_space_t)&space,
	    (void *)0x40000, 0x2000, 4096, 0) == HAL_OK);
	CHECK(vm_space_map_run_page(&run, (hal_space_t)&space,
	    (void *)0x7f000, 0x2000, 4096, 0) == HAL_OK);
	CHECK(stub_fatal_seen == 0);
	CHECK(EXPECT_FATAL(vm_space_map_run_page(&run, (hal_space_t)&space,
	    (void *)0x80000, 0x2000, 4096, 0)));
	CHECK(stub_map_calls == 2);
	vm_space_map_run_end(&run);
	CHECK(phys_book.inflight == 0);
}
#endif

int
main(void)
{
	test_floors();
	test_floor_boundary();
	test_concurrent_claims();
	test_reading_race();
	test_stale_low_reading();
	test_newer_low_pair();
	test_estimate_is_used();
	test_pair_sequence();
	test_shortage_note();
	test_kernel_helpers();
	test_refusal_report();
	test_map_pages();
	test_hal_wrappers();
	test_map_run();
#ifdef CONFIG_VM_COMMIT_VERIFY
	test_inflight_assert();
	test_map_run_assert();
#endif

	printf("vm-phys-take-host-test: PASS\n");
	return 0;
}
