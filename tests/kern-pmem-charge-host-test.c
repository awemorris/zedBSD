/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the way kern_pmem runs go back, on the host (BUG-819 S4a).
 *
 * kern_pmem_free() gives back a run kern_pmem_alloc*() took; a frame that
 * another allocator took (the VM's vm_reclaim_frame_private()) goes back
 * through kern_pmem_free_uncharged().  The kernel source src/kern/dev/pmem.c
 * and src/kern/tmpfs/tmpfs-pages.c are included into this file, so both run
 * as they are built, over a pool of host memory in place of the HAL.  The
 * function return_frames() of src/kern/tmpfs/tmpfs.c is cut out of that file
 * by tests/kern-pmem-charge-host-test.sh and included as well (the file
 * "return-frames.inc" in the include path).
 *
 * It checks that
 *  - kern_pmem_free_uncharged() releases a run and empties the record;
 *  - a debug build (CONFIG_VM_COMMIT_VERIFY) stops kern_pmem_free() on a run
 *    kern_pmem_alloc*() never took, a second free of a hand-built copy, and a
 *    size that is not the one taken, while a run it did take, built by hand
 *    or not, is accepted;
 *  - the table of runs forgets what is freed, takes a run again at an
 *    address that was freed, and does not stop on a missing run once it has
 *    had to drop one;
 *  - the tmpfs page tree returns its table pages through kern_pmem_free()
 *    and its data pages (VM frames) through kern_pmem_free_uncharged(),
 *    whatever the shape of the tree and the way it is truncated, so that no
 *    run is left in the table and the pool is empty;
 *  - return_frames() of tmpfs returns VM frames through
 *    kern_pmem_free_uncharged() and gives back one charge for each;
 *  - a run is counted in the kernel books when it is taken and leaves them
 *    when kern_pmem_free() gives it back; a refusal of the kernel floor is
 *    ENOMEM without a HAL call, a HAL failure cancels the count, and a VM
 *    frame is only noted freed.
 *
 * Build and run through tests/kern-pmem-charge-host-test.sh.  The last line
 * is "kern-pmem-charge-host-test: PASS".
 */

#include "../src/kern/dev/pmem.c"
#include "../src/kern/tmpfs/tmpfs-pages.c"

int printf(const char *, ...);
void abort(void);
int fork(void);
int waitpid(int, int *, int);
void _exit(int);
void *aligned_alloc(unsigned long, unsigned long);
void free(void *);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

#define FATAL_MATCHED	42

/*
 * A child of the test sets fatal_message to the message it must stop with;
 * it leaves with FATAL_MATCHED only for that one.
 */
static const char *fatal_message;

/* The HAL's pool: the runs it holds, and a source of fake addresses. */
static long hal_live;
static unsigned long hal_frees;
static int hal_fake;
static int hal_refuse;
static uintptr_t hal_fake_next;

void
hal_fatal(const char *file, int line, const char *message)
{
	const char *left;
	const char *right;

	if (fatal_message != NULL) {
		left = message;
		right = fatal_message;
		while (*left != '\0' && *left == *right) {
			left++;
			right++;
		}
		if (*left == *right)
			_exit(FATAL_MATCHED);
	}
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

/* Takes a run: host memory, or a made-up address in the fake mode. */
int
hal_pmem_alloc(size_t size, size_t alignment, hal_physaddr_t *address)
{
	void *memory;
	size_t rounded;

	if (hal_refuse)
		return HAL_ERR_NOMEM;
	hal_live++;
	if (hal_fake) {
		hal_fake_next += KERN_PAGE_SIZE;
		*address = hal_fake_next;
		return HAL_OK;
	}
	if (alignment < sizeof(void *))
		alignment = sizeof(void *);
	rounded = (size + alignment - 1U) / alignment * alignment;
	memory = aligned_alloc(alignment, rounded);
	if (memory == NULL)
		return HAL_ERR_NOMEM;
	*address = (hal_physaddr_t)(uintptr_t)memory;
	return HAL_OK;
}

int
hal_pmem_alloc_limited(size_t size, size_t alignment, hal_physaddr_t max_address,
    size_t boundary, hal_physaddr_t *address)
{
	(void)max_address;
	(void)boundary;
	return hal_pmem_alloc(size, alignment, address);
}

int
hal_pmem_free(hal_physaddr_t *address, size_t size)
{
	(void)size;
	hal_live--;
	hal_frees++;
	if (!hal_fake)
		free((void *)(uintptr_t)*address);
	*address = 0;
	return HAL_OK;
}

void *
hal_pmem_to_kernel(hal_physaddr_t address)
{
	return (void *)(uintptr_t)address;
}

/* What the HAL's device and firmware mapping stubs answer, and what they were asked. */
static int stub_map_status = HAL_ERR_UNSUPPORTED;
static void *stub_map_result;
static unsigned long stub_map_calls;

int
hal_space_map_device(hal_physaddr_t address, size_t size, uint32_t flags, void **mapped)
{
	(void)address; (void)size; (void)flags;
	stub_map_calls++;
	if (stub_map_status == HAL_OK)
		*mapped = stub_map_result;
	return stub_map_status;
}

int
hal_space_unmap_device(void *mapped, size_t size)
{
	(void)mapped; (void)size;
	return stub_map_status;
}

int
hal_space_map(hal_space_t space, void *virt, hal_physaddr_t address, size_t size, uint32_t flags)
{
	(void)space; (void)virt; (void)address; (void)size; (void)flags;
	stub_map_calls++;
	return stub_map_status;
}

/* What the window ledger was asked, and what it answers to a begin. */
static int stub_begin_error;
static unsigned long window_begin_calls;
static unsigned long window_end_calls;
static unsigned long window_unmapped_calls;
static int window_begin_window;
static uint64_t window_begin_address;
static uint64_t window_begin_length;
static int window_end_status;
static uint64_t window_end_address;
static int window_unmapped_window;
static uint64_t window_unmapped_address;
static int window_unmapped_status;

int
kern_hal_window_begin(int window, uint64_t address, uint64_t length, struct kern_hal_window_ticket *ticket)
{
	window_begin_calls++;
	window_begin_window = window;
	window_begin_address = address;
	window_begin_length = length;
	(void)ticket;
	return stub_begin_error;
}

void
kern_hal_window_end(struct kern_hal_window_ticket *ticket, int hal_status, uint64_t address)
{
	(void)ticket;
	window_end_calls++;
	window_end_status = hal_status;
	window_end_address = address;
}

void
kern_hal_window_unmapped(int window, uint64_t address, int hal_status)
{
	window_unmapped_calls++;
	window_unmapped_window = window;
	window_unmapped_address = address;
	window_unmapped_status = hal_status;
}

void
kern_hal_window_tables(uint64_t *total, uint64_t *inflight)
{
	*total = 0;
	*inflight = 0;
}

size_t
hal_space_get_page_size(int level)
{
	(void)level;
	return KERN_PAGE_SIZE;
}

void
hal_get_memstat(struct hal_memstat *statistics)
{
	statistics->physical_total = 0;
	statistics->physical_reserved = 0;
	statistics->physical_allocated = 0;
	statistics->physical_free = 0;
	statistics->task_stack_bytes = 0;
	statistics->task_count = 0;
	statistics->space_count = 0;
	statistics->page_table_count = 0;
}
void *hal_get_arch_handoff(const char *name) { (void)name; return NULL; }
bool hal_rtc_read_counter(uint64_t *counter, uint64_t *frequency) { (void)counter; (void)frequency; return false; }
void kern_log_console_putc(int character) { (void)character; }
void kern_logf(const char *format, ...) { (void)format; }

unsigned long spin_lock_irqsave(struct spinlock *lock)
{ (void)lock; return 0; }
void spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{ (void)lock; (void)irq; }


/*
 * The books: what the kernel helpers of vm-phys count.  pinned is the pages
 * counted as kernel memory, inflight the pages claimed and not yet settled;
 * freed_plain counts the pages noted freed that were never in the books.
 */
static long books_pinned;
static long books_inflight;
static long books_freed_plain;
static unsigned long books_takes;
static unsigned long books_cancels;
static int books_refuse;

int
vm_phys_kernel_take(size_t pages)
{
	if (books_refuse)
		return ENOMEM;
	books_takes++;
	books_pinned += (long)pages;
	books_inflight += (long)pages;
	return 0;
}

void
vm_phys_kernel_settle(size_t pages)
{
	books_inflight -= (long)pages;
}

void
vm_phys_kernel_cancel(size_t pages)
{
	books_cancels++;
	books_inflight -= (long)pages;
	books_pinned -= (long)pages;
}

void
vm_phys_kernel_freed(size_t pages)
{
	books_pinned -= (long)pages;
}

void
vm_phys_freed(size_t pages)
{
	books_freed_plain += (long)pages;
}

/* The part of tmpfs.c's state return_frames() touches, and its uncharge. */
struct tmpfs_state {
	unsigned long uncharged;
};

static void __attribute__((unused))
uncharge_page(struct tmpfs_state *state)
{
	state->uncharged++;
}

#include "return-frames.inc"

/* Takes a frame the way the VM's private allocator does: not through kern_pmem. */
static void
vm_frame(struct kern_pmem *frame)
{
	CHECK(hal_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, &frame->paddr) == HAL_OK);
	frame->size = KERN_PAGE_SIZE;
}

#ifdef CONFIG_VM_COMMIT_VERIFY
static const int verify_build = 1;
#else
static const int verify_build = 0;
#endif

/* The runs the debug table holds. */
static unsigned long
table_live(void)
{
	unsigned long live;
	unsigned index;

	live = 0;
#ifdef CONFIG_VM_COMMIT_VERIFY
	for (index = 0; index < PMEM_VERIFY_SLOTS; index++)
		if (pmem_verify_table[index].size != 0 &&
		    pmem_verify_table[index].size != PMEM_VERIFY_DELETED)
			live++;
#else
	(void)index;
#endif
	return live;
}

#ifdef CONFIG_VM_COMMIT_VERIFY
/*
 * Runs call in a child and reports whether it stopped in hal_fatal with the
 * message.  The child frees the run `run` with the call named by which.
 */
static int
stops_with(const char *message, int which, struct kern_pmem *run)
{
	int status;
	int child;

	fflush(NULL);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		fatal_message = message;
		if (which == 0)
			(void)kern_pmem_free(run);
		else
			(void)kern_pmem_free_uncharged(run);
		_exit(0);
	}
	CHECK(waitpid(child, &status, 0) == child);
	return ((status >> 8) & 0xff) == FATAL_MATCHED;
}
#endif

/* The release of an empty or absent run, and of a VM frame. */
static void
test_uncharged(void)
{
	struct kern_pmem run;
	struct kern_pmem copy;
	unsigned long frees;

	/* An absent run is refused and an empty one is a no-op. */
	CHECK(kern_pmem_free_uncharged(NULL) == EINVAL);
	run.paddr = 0;
	run.size = 0;
	frees = hal_frees;
	CHECK(kern_pmem_free_uncharged(&run) == 0);
	CHECK(hal_frees == frees);

	/* A VM frame is released, the record is emptied and a second call is a no-op. */
	vm_frame(&run);
	CHECK(hal_live == 1);
	CHECK(kern_pmem_free_uncharged(&run) == 0);
	CHECK(run.size == 0);
	CHECK(hal_live == 0);
	CHECK(hal_frees == frees + 1);
	CHECK(kern_pmem_free_uncharged(&run) == 0);
	CHECK(hal_frees == frees + 1);

	/* A run kern_pmem took goes back through kern_pmem_free(). */
	CHECK(kern_pmem_alloc(2 * KERN_PAGE_SIZE, KERN_PAGE_SIZE, &run) == 0);
	CHECK(run.size == 2 * KERN_PAGE_SIZE);
	CHECK(table_live() == (verify_build ? 1UL : 0UL));
	copy = run;
	CHECK(kern_pmem_free(&run) == 0);
	CHECK(run.size == 0);
	CHECK(hal_live == 0);
	CHECK(table_live() == 0);
	CHECK(kern_pmem_free(&run) == 0);
	CHECK(kern_pmem_free(NULL) == EINVAL);
	(void)copy;
}

#ifdef CONFIG_VM_COMMIT_VERIFY
/* What the debug table stops. */
static void
test_verify(void)
{
	struct kern_pmem run;
	struct kern_pmem hand;
	struct kern_pmem frame;
	struct kern_pmem many[64];
	unsigned index;
	long live;

	/* A run kern_pmem took is accepted, also as a copy built by hand. */
	CHECK(kern_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, &run) == 0);
	hand.paddr = run.paddr;
	hand.size = KERN_PAGE_SIZE;
	CHECK(kern_pmem_free(&hand) == 0);
	CHECK(table_live() == 0);

	/* A second free of a hand-built copy of the same run stops. */
	run.size = KERN_PAGE_SIZE;
	CHECK(stops_with("kern_pmem_free of a run kern_pmem_alloc did not take", 0, &run));

	/* A VM frame freed as a kern_pmem run stops; as uncharged it does not. */
	vm_frame(&frame);
	CHECK(stops_with("kern_pmem_free of a run kern_pmem_alloc did not take", 0, &frame));
	CHECK(!stops_with("kern_pmem_free of a run kern_pmem_alloc did not take", 1, &frame));
	CHECK(kern_pmem_free_uncharged(&frame) == 0);

	/* A size other than the one taken stops. */
	CHECK(kern_pmem_alloc(2 * KERN_PAGE_SIZE, KERN_PAGE_SIZE, &run) == 0);
	hand = run;
	hand.size = KERN_PAGE_SIZE;
	CHECK(stops_with("kern_pmem_free of a run kern_pmem_alloc did not take", 0, &hand));
	CHECK(kern_pmem_free(&run) == 0);

	/* Runs freed in another order than taken leave nothing behind. */
	live = hal_live;
	for (index = 0; index < 64; index++)
		CHECK(kern_pmem_alloc_limited(KERN_PAGE_SIZE, KERN_PAGE_SIZE,
		    (uint64_t)-1, 0, &many[index]) == 0);
	CHECK(table_live() == 64);
	for (index = 0; index < 64; index += 2)
		CHECK(kern_pmem_free(&many[index]) == 0);
	CHECK(table_live() == 32);
	for (index = 1; index < 64; index += 2)
		CHECK(kern_pmem_free(&many[index]) == 0);
	CHECK(table_live() == 0);
	CHECK(hal_live == live);

	/* An address freed and taken again is recorded again. */
	for (index = 0; index < 200; index++) {
		CHECK(kern_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, &run) == 0);
		CHECK(table_live() == 1);
		CHECK(kern_pmem_free(&run) == 0);
	}
	CHECK(table_live() == 0);
}

/* A table that fills drops runs, and then a missing run is not an error. */
static void
test_overflow(void)
{
	static struct kern_pmem runs[PMEM_VERIFY_SLOTS + 8U];
	struct kern_pmem stranger;
	unsigned index;

	hal_fake = 1;
	hal_fake_next = 0x100000;
	CHECK(pmem_verify_dropped == 0);
	for (index = 0; index < PMEM_VERIFY_SLOTS + 8U; index++)
		CHECK(kern_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, &runs[index]) == 0);
	CHECK(pmem_verify_dropped == 8);
	CHECK(table_live() == PMEM_VERIFY_SLOTS);

	/* A run the table lost, and one nobody took, are both let through. */
	stranger.paddr = 0xdead0000;
	stranger.size = KERN_PAGE_SIZE;
	hal_live++;
	CHECK(kern_pmem_free(&stranger) == 0);
	for (index = 0; index < PMEM_VERIFY_SLOTS + 8U; index++)
		CHECK(kern_pmem_free(&runs[index]) == 0);
	CHECK(table_live() == 0);
	hal_fake = 0;
	pmem_verify_dropped = 0;
}
#endif

/* The pages of one tmpfs tree, and what truncating it frees. */
static void
test_tree(uint64_t first_cut, int whole)
{
	static const uint64_t indexes[] = {
		0, 1, 2, 511, 512, 513, 1023, 1024, 5000, 262143, 262144,
		262145, 300000
	};
	struct tmpfs_pages pages;
	struct kern_pmem frame;
	size_t expect;
	size_t freed;
	unsigned index;
	long live;

	live = hal_live;
	tmpfs_pages_init(&pages);
	expect = 0;
	for (index = 0; index < sizeof(indexes) / sizeof(indexes[0]); index++) {
		vm_frame(&frame);
		CHECK(tmpfs_pages_insert(&pages, indexes[index], frame.paddr) == 0);
		if (whole || indexes[index] >= first_cut)
			expect++;
	}
	CHECK(pages.count == sizeof(indexes) / sizeof(indexes[0]));

	/* A cut frees the data pages from it on and the tables it empties. */
	freed = tmpfs_pages_truncate(&pages, whole ? 0 : first_cut);
	CHECK(freed == expect);
	if (!whole) {
		CHECK(pages.count == sizeof(indexes) / sizeof(indexes[0]) - freed);
		freed = tmpfs_pages_truncate(&pages, 0);
		CHECK(freed + expect == sizeof(indexes) / sizeof(indexes[0]));
	}
	CHECK(pages.count == 0);
	CHECK(pages.height == 0);

	/* Every table went back through kern_pmem_free and every frame through the other. */
	CHECK(table_live() == 0);
	CHECK(hal_live == live);
}

/* The frames a write step did not use, and their charges. */
static void
test_return_frames(void)
{
	struct tmpfs_state state;
	struct kern_pmem frames[5];
	unsigned index;
	long live;

	live = hal_live;
	state.uncharged = 0;
	for (index = 0; index < 5; index++)
		vm_frame(&frames[index]);

	/* The last three are returned; the first two stay the caller's. */
	return_frames(&state, frames, 2, 3);
	CHECK(state.uncharged == 3);
	CHECK(frames[2].size == 0 && frames[3].size == 0 && frames[4].size == 0);
	CHECK(frames[0].size != 0 && frames[1].size != 0);
	CHECK(hal_live == live + 2);
	CHECK(table_live() == 0);
	CHECK(kern_pmem_free_uncharged(&frames[0]) == 0);
	CHECK(kern_pmem_free_uncharged(&frames[1]) == 0);
	CHECK(hal_live == live);
}

/* The books follow the runs: counted at the take, settled, and left at the free. */
static void
test_books(void)
{
	struct kern_pmem run;
	struct kern_pmem frame;
	long live;
	unsigned long takes;
	unsigned long cancels;

	live = hal_live;
	takes = books_takes;
	cancels = books_cancels;
	books_freed_plain = 0;

	/* A run is counted and settled by whole pages, rounded up. */
	CHECK(books_pinned == 0 && books_inflight == 0);
	CHECK(kern_pmem_alloc(2 * KERN_PAGE_SIZE + 1U, KERN_PAGE_SIZE, &run) == 0);
	CHECK(books_pinned == 3);
	CHECK(books_inflight == 0);
	CHECK(books_takes == takes + 1);

	/* Giving it back takes its pages out of the books and notes nothing plain. */
	CHECK(kern_pmem_free(&run) == 0);
	CHECK(books_pinned == 0);
	CHECK(books_freed_plain == 0);

	/* A limited run is counted the same way. */
	CHECK(kern_pmem_alloc_limited(KERN_PAGE_SIZE, KERN_PAGE_SIZE, 0xffffffffU, 0, &run) == 0);
	CHECK(books_pinned == 1 && books_inflight == 0);
	CHECK(kern_pmem_free(&run) == 0);
	CHECK(books_pinned == 0);

	/* A refusal of the floor is ENOMEM, and the HAL is not asked. */
	books_refuse = 1;
	run.size = 0;
	CHECK(kern_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, &run) == ENOMEM);
	CHECK(kern_pmem_alloc_limited(KERN_PAGE_SIZE, KERN_PAGE_SIZE, 0xffffffffU, 0, &run) == ENOMEM);
	CHECK(run.size == 0);
	CHECK(hal_live == live);
	books_refuse = 0;

	/* A HAL failure cancels the claim and leaves nothing counted. */
	hal_refuse = 1;
	CHECK(kern_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, &run) != 0);
	CHECK(kern_pmem_alloc_limited(KERN_PAGE_SIZE, KERN_PAGE_SIZE, 0xffffffffU, 0, &run) != 0);
	hal_refuse = 0;
	CHECK(books_cancels == cancels + 2);
	CHECK(books_pinned == 0 && books_inflight == 0);

	/* A VM frame is not in the books: only the plain free is noted. */
	vm_frame(&frame);
	CHECK(kern_pmem_free_uncharged(&frame) == 0);
	CHECK(books_pinned == 0);
	CHECK(books_freed_plain == 1);
	books_freed_plain = 0;
	CHECK(hal_live == live);
}

/* The device and firmware mappings go through the window ledger as the kernel's callers must. */
static void
test_window_calls(void)
{
	static char view[4];
	void *mapped;
	unsigned long maps;

	/* A device map: the length is the pages touched, the partial pages at both ends included (0x234 + 0x2000 reaches 0x3000). */
	stub_map_status = HAL_OK;
	stub_map_result = view;
	stub_begin_error = 0;
	CHECK(kern_device_map(0x1234, 0x2000, KERN_DEVICE_UNCACHED, &mapped) == 0);
	CHECK(window_begin_calls == 1);
	CHECK(window_begin_window == KERN_HAL_WINDOW_DEVICE);
	CHECK(window_begin_length == 0x3000);
#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_ARM64
	/* On arm64 the view is at the direct-map alias, which the ledger is told as the address. */
	CHECK(window_begin_address == 0xffff000000000000ULL + 0x1000ULL);
#else
	CHECK(window_begin_address == 0);
#endif
	CHECK(window_end_calls == 1);
	CHECK(window_end_status == HAL_OK);
	CHECK(window_end_address == (uint64_t)(uintptr_t)view);

	/* A range that starts inside the last page of a gigabyte: the view is counted from the page, so it ends where the range does. */
	CHECK(kern_device_map(0x7ffff800, 0x800, KERN_DEVICE_UNCACHED, &mapped) == 0);
	CHECK(window_begin_length == 0x1000);
#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_ARM64
	CHECK(window_begin_address == 0xffff000000000000ULL + 0x7ffff000ULL);
#else
	CHECK(window_begin_address == 0);
#endif

	/* A range an exact number of pages long, at a page: no more. */
	CHECK(kern_device_map(0x4000, 0x1000, KERN_DEVICE_UNCACHED, &mapped) == 0);
	CHECK(window_begin_length == 0x1000);

	/* A range too long to count is told as the longest. */
	CHECK(kern_device_map(0x4000, (size_t)-1, KERN_DEVICE_UNCACHED, &mapped) == 0);
	CHECK(window_begin_length == UINT64_MAX);

	/* A refused map ends the call with the status and no address. */
	stub_map_status = HAL_ERR_NOMEM;
	CHECK(kern_device_map(0x4000, 0x1000, KERN_DEVICE_UNCACHED, &mapped) == ENOMEM);
	CHECK(window_end_status == HAL_ERR_NOMEM);
	CHECK(window_end_address == 0);

	/* A call the ledger refuses never reaches the HAL. */
	stub_begin_error = ENOMEM;
	maps = stub_map_calls;
	CHECK(kern_device_map(0x4000, 0x1000, KERN_DEVICE_UNCACHED, &mapped) == ENOMEM);
	CHECK(stub_map_calls == maps);
	stub_begin_error = 0;

	/* A refused attribute is refused before the ledger is asked. */
	window_begin_calls = 0;
	CHECK(kern_device_map(0x4000, 0x1000, 0x40000000U, &mapped) == EINVAL);
	CHECK(window_begin_calls == 0);

	/* Unmapping tells the ledger the window, the view and the HAL's answer. */
	stub_map_status = HAL_OK;
	CHECK(kern_device_unmap(view, 0x1000) == 0);
	CHECK(window_unmapped_calls == 1);
	CHECK(window_unmapped_window == KERN_HAL_WINDOW_DEVICE);
	CHECK(window_unmapped_address == (uint64_t)(uintptr_t)view);
	CHECK(window_unmapped_status == HAL_OK);
	stub_map_status = HAL_ERR_STATE;
	CHECK(kern_device_unmap(view, 0x1000) != 0);
	CHECK(window_unmapped_status == HAL_ERR_STATE);

	/* A firmware map: the ledger is told the address the view is to have and the length asked, and the status at the end. */
	stub_map_status = HAL_OK;
	CHECK(kern_firmware_map(0x1000, view, 0x3000, KERN_PROT_READ, KERN_FIRMWARE_CACHED) == 0);
	CHECK(window_begin_window == KERN_HAL_WINDOW_FIRMWARE);
	CHECK(window_begin_address == (uint64_t)(uintptr_t)view);
	CHECK(window_begin_length == 0x3000);
	CHECK(window_end_status == HAL_OK);
	CHECK(window_end_address == (uint64_t)(uintptr_t)view);
	stub_map_status = HAL_ERR_INVALID;
	CHECK(kern_firmware_map(0x1000, view, 0x3000, KERN_PROT_READ, KERN_FIRMWARE_CACHED) != 0);
	CHECK(window_end_status == HAL_ERR_INVALID);
	stub_map_status = HAL_ERR_UNSUPPORTED;
}

int
main(void)
{
	test_window_calls();
	test_uncharged();
	test_books();
#ifdef CONFIG_VM_COMMIT_VERIFY
	test_verify();
	test_overflow();
#endif
	test_tree(0, 1);
	test_tree(513, 0);
	test_tree(1, 0);
	test_tree(262144, 0);
	test_return_frames();
	CHECK(hal_live == 0);
	printf("kern-pmem-charge-host-test: PASS\n");
	return 0;
}
