/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the commit books on the host.
 *
 * The kernel sources src/kern/vm/commit.c, phys.c and vm-commit-logic.c are
 * included into this file, so the books, the lock around them, the question
 * of who is asking and the frame floor run as they are built.  Only what
 * they call outside those files is replaced here: the HAL's memory
 * statistics, the swap backend, the current thread and its credential, the
 * clock and the log.
 *
 * It checks that everything counted before the books start is counted
 * without a check and without being noted as forced, that the start takes
 * the free memory and what the kernel has already counted for itself, that
 * a second start and a swap that does not match the backend are refused,
 * that an ordinary user stops short of the limits by the reserve of the
 * superuser and the superuser and the kernel do not, that a user's
 * anonymous memory and pins of more than 17 pages also leave the kernel's
 * share free while smaller pins draw on it, which rows of the rule
 * for who is asking decide, that the metadata pools charge the larger of
 * the reservation and the slabs and count a slab beyond it, that a thread's
 * pin reserve cannot be overdrawn, that the swap can shrink only to what
 * the books hold, that a stall is logged at most once a minute and the
 * audit at most once in ten minutes, and that the frame floor follows what
 * the books publish, and that the statistics carry the counts of the
 * interrupt depth.  Locked memory is counted in the pinned book, the
 * anonymous part of it not twice against T, an ordinary user's share of it
 * stops at half of P, and it cannot be given back before it is taken.  Every programming error stops the kernel; the stub
 * of the HAL's fatal stop jumps back to the check that expects it.
 *
 * Build and run from the top of the tree:
 *   clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *      -isystem $(clang -print-resource-dir)/include -DKERN_UAPI_NATIVE \
 *      -Iinclude -Iinclude/libc -Isrc -fsanitize=address,undefined \
 *      -ffunction-sections -fdata-sections tests/vm-commit-host-test.c \
 *      -Wl,--gc-sections -o build/tmp/vm-commit-host-test
 *   build/tmp/vm-commit-host-test
 *
 * The last line is "vm-commit-host-test: PASS".
 */

#include "../src/kern/vm/commit.c"
#include "../src/kern/vm/phys.c"
#include "../src/kern/vm/vm-commit-logic.c"

#include <kern/cred.h>

int printf(const char *, ...);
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

/*
 * Runs a statement that must stop the kernel with a message that holds the
 * given text.  The stop of the HAL jumps back here.
 */
static void *fatal_jump[5];
static const char *fatal_message;
static unsigned fatal_count;
#define EXPECT_FATAL(statement, text)					\
	do {								\
		fatal_message = NULL;					\
		if (__builtin_setjmp(fatal_jump) == 0) {		\
			statement;					\
			printf("FAIL %s:%d: no stop for: %s\n",		\
			    __FILE__, __LINE__, #statement);		\
			fflush(NULL);					\
			abort();					\
		}							\
		CHECK(fatal_message != NULL);				\
		CHECK(contains(fatal_message, text));			\
		CHECK(atomic_load_acquire(&commit_lock) == 0U);		\
	} while (0)

/*
 * The CPUs of the machine, and the floors and the reserve worked out by hand
 * for it and its RAM (1 GiB): 10 tokens of faults and 4 of writes give a
 * line reserve of 10 x 51 + 3 x 52 + 51 + 51 = 768, the HAL's share is 4 x 8
 * = 32, the kernel floor 800, the gap above it 400, the frame floor 1200
 * (the old reserve is 512), and the reserve 1200 + 32 + 1 = 1233.
 */
#define STUB_CPUS	4U
#define EXPECT_LK	800ULL
#define EXPECT_LF	1200ULL
#define EXPECT_RRES	1233ULL

/* What the stubs say and count. */
static struct hal_memstat stub_memory;

/* Runs while the memory is read, to stand for another CPU that allocates or frees. */
static void (*stub_memstat_hook)(void);
static uint32_t stub_swap_total;
static int stub_have_swap;
static struct thread *stub_thread;
static uint64_t stub_ticks;
static unsigned stub_irq_depth;
static bool stub_in_interrupt;
static unsigned stub_irq_records;
static unsigned stub_irq_switches;
static unsigned log_stall_lines;
static unsigned log_swap_none;
static unsigned log_swap_full;
static unsigned log_swap_slots;
static unsigned log_cost_lines;
static const char *log_waiter_name;
static long log_waiter_pid;

/* What the swap and the reclaim report to a stall. */
static int stub_can_store;
static unsigned log_audit_lines;
static struct swap_backend *stub_backend = (struct swap_backend *)0x1000;

/* The window books the stub reports, and what the stubs of the barrier and the window books were asked. */
static uint64_t stub_window_total;
static uint64_t stub_window_inflight;
static unsigned stub_window_reads;
static unsigned stub_barriers;

/* Runs while the window books are read, to stand for a window call that races with the start. */
static void (*stub_window_hook)(void);

/* The pieces the thread's rows look at. */
static struct thread test_thread;
static struct ucred test_cred;
struct process process0;
static struct process test_process;

/* Tells whether a text holds another. */
static int
contains(
	const char *text,
	const char *part)
{
	size_t length;
	size_t at;

	length = kern_strlen(part);
	for (at = 0; text[at] != '\0'; at++)
		if (kern_strncmp(text + at, part, length) == 0)
			return 1;
	return 0;
}

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	(void)file;
	(void)line;
	fatal_message = message;
	fatal_count++;
	__builtin_longjmp(fatal_jump, 1);
}

void
hal_assert(
	const char *file,
	int line,
	const char *expression)
{
	hal_fatal(file, line, expression);
}

/* Stands for the kernel's count of interrupts: the test sets the answer. */
bool
kern_in_interrupt(void)
{
	return stub_in_interrupt;
}

unsigned
kern_irq_trampoline_records(void)
{
	return stub_irq_records;
}

unsigned
kern_irq_depth_switches(void)
{
	return stub_irq_switches;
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
	/* The books read the memory outside their lock. */
	CHECK(atomic_load_acquire(&commit_lock) == 0U);
	if (stub_memstat_hook != NULL)
		stub_memstat_hook();
	*stat = stub_memory;
}

unsigned
hal_cpu_count(void)
{
	return STUB_CPUS;
}

void
hal_mb(void)
{
	/* The books' lock is never held across a barrier of the start. */
	CHECK(atomic_load_acquire(&commit_lock) == 0U);
	stub_barriers++;
}

void
kern_hal_window_tables(
	uint64_t *total,
	uint64_t *inflight)
{
	/* The window books are read outside the books' lock. */
	CHECK(atomic_load_acquire(&commit_lock) == 0U);
	stub_window_reads++;
	if (stub_window_hook != NULL)
		stub_window_hook();
	*total = stub_window_total;
	*inflight = stub_window_inflight;
}

struct swap_backend *
swap_system_backend(void)
{
	return stub_have_swap ? stub_backend : NULL;
}

int
swap_get_stats(
	struct swap_backend *backend,
	uint32_t *total,
	uint32_t *free_slots)
{
	CHECK(backend == stub_backend);
	*total = stub_swap_total;
	*free_slots = stub_swap_total;
	return 0;
}

struct thread *
thread_current(void)
{
	return stub_thread;
}

int
swap_can_store(void)
{
	return stub_can_store;
}

void
vm_reclaim_get_shortage_stats(
	struct vm_shortage_stats *output)
{
	kern_memset(output, 0, sizeof(*output));
	output->waits = 7;
}

int
cred_is_superuser(
	const struct ucred *cred)
{
	return cred != NULL && cred->euid == 0;
}

uint64_t
sched_ticks(void)
{
	/* The clock is read outside the books' lock. */
	CHECK(atomic_load_acquire(&commit_lock) == 0U);
	return stub_ticks;
}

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
	(void)bytes;
	(void)length;
	return 0;
}

void
kern_logf(
	const char *format,
	...)
{
	__builtin_va_list arguments;

	/* Counts the first line of each report, and keeps who it names. */
	if (contains(format, "VM STALL: a thread has waited")) {
		log_stall_lines++;
		__builtin_va_start(arguments, format);
		(void)__builtin_va_arg(arguments, unsigned long long);
		(void)__builtin_va_arg(arguments, const char *);
		log_waiter_name = __builtin_va_arg(arguments, const char *);
		log_waiter_pid = __builtin_va_arg(arguments, long);
		__builtin_va_end(arguments);
	}
	if (contains(format, "swap: none"))
		log_swap_none++;
	if (contains(format, "swap: full"))
		log_swap_full++;
	if (contains(format, "swap: %u of %u slots free"))
		log_swap_slots++;
	if (contains(format, "waits=%llu"))
		log_cost_lines++;
	if (contains(format, "VM AUDIT:"))
		log_audit_lines++;
}

/* A count of pages no machine has, that fits a size_t of 32 bits. */
#define HUGE_PAGES	((size_t)SIZE_MAX / 4U)

/* The memory of the machine: 1 GiB of RAM with the given pages free. */
#define RAM_PAGES	262144ULL

#define PAGE_BYTES	4096ULL

/* Puts the books back as they were at the boot, and the stubs with them. */
static void
reset(
	uint64_t free_pages)
{
	kern_memset(&commit_stats, 0, sizeof(commit_stats));
	kern_memset(&commit_pinned, 0, sizeof(commit_pinned));
	kern_memset(&commit_limits, 0, sizeof(commit_limits));
	commit_r0_pages = 0;
	commit_rres_pages = 0;
	commit_ram_pages = 0;
	kern_memset(commit_meta_slots, 0, sizeof(commit_meta_slots));
	kern_memset(commit_meta_slabs, 0, sizeof(commit_meta_slabs));
	commit_halfix_tables = 0;
	commit_page_table_base = 0;
	commit_window_tables_base = 0;
	commit_init_generation = 0;
	commit_stall_log_ms = 0;
	commit_stall_logged = 0;
	commit_audit_log_ms = 0;
	commit_audit_logged = 0;
	atomic_store_release(&commit_lock, 0U);
	atomic_store_release(&commit_initialized, 0U);
	commit_swap_seeded = 0;
	atomic_store_release(&free_min_old_pages, 0U);
	atomic_store_release(&floor_frame_pages, 0U);
	atomic_store_release(&floor_kernel_pages, 0U);
	kern_memset(&phys_book, 0, sizeof(phys_book));
	phys_freed_pages = 0;
	atomic_store_release(&phys_lock, 0U);

	kern_memset(&stub_memory, 0, sizeof(stub_memory));
	stub_memory.physical_total = RAM_PAGES * PAGE_BYTES;
	stub_memory.physical_free = free_pages * PAGE_BYTES;
	stub_memstat_hook = NULL;
	stub_window_total = 0;
	stub_window_inflight = 0;
	stub_window_reads = 0;
	stub_barriers = 0;
	stub_window_hook = NULL;
	stub_have_swap = 0;
	stub_swap_total = 0;
	stub_ticks = 1000000;
	log_stall_lines = 0;
	log_swap_none = 0;
	log_swap_full = 0;
	log_swap_slots = 0;
	log_cost_lines = 0;
	log_waiter_name = NULL;
	log_waiter_pid = 0;
	stub_can_store = 0;
	log_audit_lines = 0;
	stub_irq_depth = 0;
	stub_in_interrupt = false;
	stub_irq_records = 0;
	stub_irq_switches = 0;

	/* A kernel thread of process0 asks, until a check says otherwise. */
	kern_memset(&test_thread, 0, sizeof(test_thread));
	kern_memset(&test_cred, 0, sizeof(test_cred));
	test_thread.proc = &process0;
	stub_thread = &test_thread;
}

/* Makes the thread an ordinary user's, a superuser's, or none. */
static void
actor_user(void)
{
	test_thread.proc = &test_process;
	test_cred.euid = 1000;
	test_thread.cred = &test_cred;
}

static void
actor_root(void)
{
	test_thread.proc = &test_process;
	test_cred.euid = 0;
	test_thread.cred = &test_cred;
}

static void
actor_kernel(void)
{
	test_thread.proc = &process0;
	test_thread.cred = NULL;
}

/* Checks that the books' lock is free and interrupts are as they were. */
static void
check_quiet(void)
{
	CHECK(atomic_load_acquire(&commit_lock) == 0U);
	CHECK(stub_irq_depth == 0U);
}

/* The books before they start count without a check and without a note. */
static void
test_before_start(void)
{
	struct vm_commit_stats stats;

	reset(200000);

	/* Memory counted by the kernel and by others goes in whatever the size. */
	CHECK(vm_commit_pin(VM_COMMIT_PIN_KERNEL, 10) == 0);
	CHECK(vm_commit_pin(VM_COMMIT_PIN_META, HUGE_PAGES) == 0);
	vm_commit_pin_forced(VM_COMMIT_PIN_PT, 7);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_KERNEL] == 10);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == HUGE_PAGES);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_PT] == 7);
	CHECK(stats.forced_after_init == 0);
	CHECK(!vm_commit_initialized());
	check_quiet();

	/* An anonymous reservation or a release before the start stops the kernel. */
	EXPECT_FATAL((void)vm_commit_reserve(4096), "before initialization");
	EXPECT_FATAL(vm_commit_release(4096), "before initialization");

	/* A kind or a pool that does not exist stops it too. */
	EXPECT_FATAL((void)vm_commit_pin(VM_COMMIT_PIN_KIND_COUNT, 1), "pin kind");
	EXPECT_FATAL(vm_commit_unpin((enum vm_commit_pin_kind)99, 1), "pin kind");
	EXPECT_FATAL(vm_commit_pin_forced(VM_COMMIT_PIN_KIND_COUNT, 1), "pin kind");
	EXPECT_FATAL((void)vm_commit_meta_reserve(VM_META_POOL_COUNT, 1), "metadata pool");

	/* The swap resized before the start only seeds the books. */
	CHECK(vm_commit_resize_swap(1, 5) == EAGAIN);
	CHECK(vm_commit_resize_swap(0, 100) == 0);
	CHECK(commit_swap_seeded == 1);
	vm_commit_get_stats(&stats);
	CHECK(stats.swap_pages == 100);
	CHECK(stats.limit_pages == 100);
	check_quiet();
}

/* Another CPU allocates while the memory is read: the kernel's pages count once. */
static void
hook_kernel_grows(void)
{
	vm_commit_pin_forced(VM_COMMIT_PIN_KERNEL, 5);
}

/* Another CPU frees while the memory is read. */
static void
hook_kernel_shrinks(void)
{
	vm_commit_unpin(VM_COMMIT_PIN_KERNEL, 5);
}

/* The start counts the smaller of what the kernel held before and after it read the memory. */
static void
test_start_race(void)
{
	reset(200000);
	CHECK(vm_commit_pin(VM_COMMIT_PIN_KERNEL, 10) == 0);
	stub_memstat_hook = hook_kernel_grows;
	CHECK(vm_commit_init() == 0);
	CHECK(commit_r0_pages == 200010);

	reset(200000);
	CHECK(vm_commit_pin(VM_COMMIT_PIN_KERNEL, 10) == 0);
	stub_memstat_hook = hook_kernel_shrinks;
	CHECK(vm_commit_init() == 0);
	CHECK(commit_r0_pages == 200005);
	check_quiet();
}

/* The start takes the free memory and what the kernel has counted for itself. */
static void
test_start(void)
{
	struct vm_commit_stats stats;

	reset(200000);

	/* The kernel's own pages were free once, so they are in the memory the books manage. */
	CHECK(vm_commit_pin(VM_COMMIT_PIN_KERNEL, 10) == 0);
	CHECK(vm_commit_pin(VM_COMMIT_PIN_THREAD, 500) == 0);
	CHECK(vm_commit_init() == 0);
	CHECK(vm_commit_initialized());
	vm_commit_get_stats(&stats);

	/* R0 = 200000 + 10, less the reserve kept (1233 pages, worked out by hand: see EXPECT_RRES): the pinned kinds other than the kernel's do not add. */
	CHECK(commit_r0_pages == 200010);
	CHECK(stats.physical_pages == 200010 - EXPECT_RRES);
	CHECK(stats.limit_pages == 200010 - EXPECT_RRES);
	CHECK(stats.reserve_pages == EXPECT_RRES);
	CHECK(stats.used_pages == 0);

	/* Worked out from the rules: Wmin is a sixteenth of the RAM, the reserve a thirty-second. */
	CHECK(stats.working_min_pages == 16384);
	CHECK(stats.pinned_limit_pages == 200010 - EXPECT_RRES - 16384);
	CHECK(stats.root_reserve_t_pages == 8192);
	CHECK(stats.root_reserve_p_pages == 2048);
	CHECK(stats.pinned_used_pages == 510);
	CHECK(stats.floor_frame_pages == EXPECT_LF);

	/* A second start is refused and changes nothing. */
	CHECK(vm_commit_init() == EBUSY);
	vm_commit_get_stats(&stats);
	CHECK(stats.limit_pages == 200010 - EXPECT_RRES);
	check_quiet();

	/* A machine with nothing to commit is refused. */
	reset(0);
	CHECK(vm_commit_init() == ENOMEM);
	CHECK(!vm_commit_initialized());

	/* A machine with no more than the reserve free has only its swap. */
	reset(EXPECT_RRES);
	stub_have_swap = 1;
	stub_swap_total = 1000;
	CHECK(vm_commit_init() == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.physical_pages == 0);
	CHECK(stats.limit_pages == 1000);
	check_quiet();
}

/* The swap the books were seeded with must match the backend. */
static void
test_swap_match(void)
{
	struct vm_commit_stats stats;

	reset(200000);
	stub_have_swap = 1;
	stub_swap_total = 50;
	CHECK(vm_commit_resize_swap(0, 100) == 0);

	/* A backend that disagrees keeps the books from starting. */
	CHECK(vm_commit_init() == EAGAIN);
	CHECK(!vm_commit_initialized());

	/* One that agrees lets them start with the swap that was prepared. */
	stub_swap_total = 100;
	CHECK(vm_commit_init() == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.swap_pages == 100);
	CHECK(stats.limit_pages == 200000 - EXPECT_RRES + 100);

	/* Without a seed the backend's capacity is taken. */
	reset(200000);
	stub_have_swap = 1;
	stub_swap_total = 77;
	CHECK(vm_commit_init() == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.swap_pages == 77);
	check_quiet();
}

/* An ordinary user stops short of the limits; the superuser and the kernel go on. */
static void
test_limits_by_actor(void)
{
	struct vm_commit_stats stats;
	uint64_t t_limit;
	uint64_t root_t;
	uint64_t share;
	uint64_t user_room;
	uint64_t small_pins;
	uint64_t index;

	reset(200000);
	CHECK(vm_commit_init() == 0);
	vm_commit_get_stats(&stats);
	t_limit = stats.limit_pages;
	root_t = stats.root_reserve_t_pages;
	share = stats.kernel_share_pages;
	CHECK(share == 4096);
	user_room = t_limit - root_t - share;

	/* An ordinary user can reserve up to the limit less the reserve and the share, and not a page more. */
	actor_user();
	CHECK(vm_commit_reserve((user_room - 1) * 4096) == 0);
	CHECK(vm_commit_reserve(4096) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.used_pages == user_room);
	CHECK(vm_commit_reserve(4096) == ENOMEM);
	vm_commit_get_stats(&stats);
	CHECK(stats.used_pages == user_room);
	CHECK(stats.user_refused == 1);

	/* A pin of more than 17 pages is held to the same line as user memory. */
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PIN, 18) == ENOMEM);
	vm_commit_get_stats(&stats);
	CHECK(stats.user_refused == 2);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_PIN] == 0);

	/* Pins of up to 17 pages draw on the kernel's share, until it is spent. */
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PIN, 17) == 0);
	vm_commit_unpin(VM_COMMIT_PIN_PIN, 17);
	small_pins = share / 16;
	for (index = 0; index < small_pins; index++)
		CHECK(vm_commit_pin(VM_COMMIT_PIN_PIN, 16) == 0);
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PIN, 1) == ENOMEM);
	vm_commit_get_stats(&stats);
	CHECK(stats.user_refused == 3);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_PIN] == share);
	CHECK(vm_commit_reserve(4096) == ENOMEM);
	vm_commit_get_stats(&stats);
	CHECK(stats.user_refused == 4);
	vm_commit_unpin(VM_COMMIT_PIN_PIN, share);

	/* A superuser's system call goes on into the share and the reserve to the limit. */
	actor_root();
	CHECK(vm_commit_reserve((root_t + share) * 4096) == 0);
	CHECK(vm_commit_reserve(4096) == ENOMEM);
	vm_commit_get_stats(&stats);
	CHECK(stats.used_pages == t_limit);

	/* A refusal of the superuser is not the reserve's doing. */
	CHECK(stats.user_refused == 4);

	/* The kernel's thread is held to the limit as well. */
	actor_kernel();
	CHECK(vm_commit_reserve(4096) == ENOMEM);
	vm_commit_release((root_t + share) * 4096);
	CHECK(vm_commit_reserve(4096) == 0);

	/* Giving back more than was reserved stops the kernel. */
	EXPECT_FATAL(vm_commit_release((t_limit + 1) * 4096), "underflow");
	EXPECT_FATAL(vm_commit_release(0), "invalid");
	EXPECT_FATAL(vm_commit_release(100), "invalid");

	/* An empty or unaligned reservation is refused. */
	CHECK(vm_commit_reserve(0) == EINVAL);
	CHECK(vm_commit_reserve(100) == EINVAL);
	check_quiet();
}

/* What an ordinary user may still take is what the user's own limit leaves. */
static void
test_available(void)
{
	struct vm_commit_stats stats;
	uint64_t room;

	/* The limit less the superuser's reserve and what is held. */
	CHECK(vm_commit_available_pages(1000, 100, 200, 300) == 400);
	CHECK(vm_commit_available_pages(1000, 0, 0, 0) == 1000);
	CHECK(vm_commit_available_pages(1000, 100, 0, 0) == 900);

	/* Past the limit, as the superuser may take the books, it is zero. */
	CHECK(vm_commit_available_pages(1000, 100, 900, 0) == 0);
	CHECK(vm_commit_available_pages(1000, 100, 500, 400) == 0);
	CHECK(vm_commit_available_pages(1000, 100, 500, 401) == 0);
	CHECK(vm_commit_available_pages(1000, 100, 0, 901) == 0);

	/* A sum that would wrap does not. */
	CHECK(vm_commit_available_pages(10, 0, UINT64_MAX, 5) == 0);
	CHECK(vm_commit_available_pages(UINT64_MAX, UINT64_MAX, 1, 1) == 0);

	/* It is what a user can really reserve: that much, and no more. */
	reset(200000);
	CHECK(vm_commit_init() == 0);
	actor_user();
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PAGES, 700) == 0);
	CHECK(vm_commit_reserve(300 * 4096) == 0);
	vm_commit_get_stats(&stats);
	room = vm_commit_available_pages(stats.limit_pages,
	    stats.root_reserve_t_pages + stats.kernel_share_pages,
	    stats.used_pages, stats.pinned_used_pages);
	CHECK(room == 200000 - EXPECT_RRES - 8192 - 4096 - 700 - 300);
	CHECK(vm_commit_reserve((room + 1) * 4096) == ENOMEM);
	CHECK(vm_commit_reserve(room * 4096) == 0);
	CHECK(vm_commit_reserve(4096) == ENOMEM);
	check_quiet();
}

/* The pinned limit and the combined limit both bind. */
static void
test_pinned_limits(void)
{
	struct vm_commit_stats stats;
	uint64_t p_room;

	reset(200000);
	CHECK(vm_commit_init() == 0);
	vm_commit_get_stats(&stats);
	p_room = stats.pinned_limit_pages - stats.root_reserve_p_pages;

	/* A user may pin up to P less its reserve. */
	actor_user();
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PAGES, p_room) == 0);
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PAGES, 1) == ENOMEM);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_used_pages == p_room);
	CHECK(stats.user_refused == 1);

	/* The superuser may pin on to P. */
	actor_root();
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PAGES, stats.root_reserve_p_pages) == 0);
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PAGES, 1) == ENOMEM);

	/* Memory counted by force passes the limit and is noted. */
	vm_commit_pin_forced(VM_COMMIT_PIN_KERNEL, 5);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_used_pages == stats.pinned_limit_pages + 5);
	CHECK(stats.forced_after_init == 1);

	/* A pin of nothing is nothing. */
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PIN, 0) == 0);

	/* Giving back works by kind; more than the kind holds stops the kernel. */
	vm_commit_unpin(VM_COMMIT_PIN_KERNEL, 5);
	EXPECT_FATAL(vm_commit_unpin(VM_COMMIT_PIN_KERNEL, 1), "underflow");
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_KERNEL] == 0);
	CHECK(stats.pinned_used_pages == stats.pinned_limit_pages);
	vm_commit_unpin(VM_COMMIT_PIN_PAGES, stats.pinned_limit_pages);
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PAGES, 1) == 0);
	check_quiet();
}

/* Which row of the rule decides who is asking. */
static void
test_actor_rows(void)
{
	struct vm_commit_stats stats;
	uint64_t user_room;

	reset(200000);
	CHECK(vm_commit_init() == 0);
	vm_commit_get_stats(&stats);
	user_room = stats.limit_pages - stats.root_reserve_t_pages;

	/* Row 1: no thread, the early boot. */
	stub_thread = NULL;
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_PRIV);
	CHECK(vm_commit_reserve((user_room + 1) * 4096) == 0);
	vm_commit_release((user_room + 1) * 4096);
	stub_thread = &test_thread;

	/* Row 2: a handler of an interrupt works for the kernel, whoever it interrupted. */
	actor_user();
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_USER);
	stub_in_interrupt = true;
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_PRIV);
	CHECK(vm_commit_reserve((user_room + 1) * 4096) == 0);
	vm_commit_release((user_room + 1) * 4096);
	test_thread.cred = NULL;
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_PRIV);
	stub_in_interrupt = false;
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_USER);
	CHECK(vm_commit_reserve((user_room + 1) * 4096) == ENOMEM);
	actor_kernel();

	/* Row 3: a kernel thread belongs to process0, with or without a credential that is not root's. */
	actor_kernel();
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_PRIV);
	test_thread.cred = &test_cred;
	test_cred.euid = 1000;
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_PRIV);

	/* Row 4: the superuser's credential of a system call. */
	actor_root();
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_PRIV);

	/* Row 5: an ordinary credential, and a thread without one (a fault), are users. */
	actor_user();
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_USER);
	test_thread.cred = NULL;
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_USER);

	/* A user thread that is root by its process but has taken no credential is a user. */
	test_cred.euid = 0;
	CHECK(vm_commit_actor() == VM_COMMIT_ACTOR_USER);
	CHECK(vm_commit_reserve((user_room + 1) * 4096) == ENOMEM);
	check_quiet();
}

/* The statistics carry the interrupt depth's own counts. */
static void
test_irq_stats(void)
{
	struct vm_commit_stats stats;

	reset(200000);
	CHECK(vm_commit_init() == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.irq_trampoline_records == 0);
	CHECK(stats.irq_depth_switches == 0);

	/* Each count comes from its own getter. */
	stub_irq_records = 7;
	stub_irq_switches = 3;
	vm_commit_get_stats(&stats);
	CHECK(stats.irq_trampoline_records == 7);
	CHECK(stats.irq_depth_switches == 3);
	check_quiet();
}

/* The pools charge the larger of the reservation and the slabs. */
static void
test_meta(void)
{
	struct vm_commit_stats stats;

	reset(200000);
	CHECK(vm_commit_init() == 0);
	actor_kernel();

	/* 33 records of 32 to a slab fill two slabs. */
	CHECK(vm_commit_meta_reserve(VM_META_PAGE_R, 33) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 2);

	/* Another pool is charged on its own: 25 of 24 make two slabs. */
	CHECK(vm_commit_meta_reserve(VM_META_PRIVATE_R, 25) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 4);

	/*
	 * The object pool is charged by the descriptors a slab really holds,
	 * which the descriptor and slab structures give.
	 */
	CHECK(commit_meta_per_slab[VM_META_OBJECT_R] ==
	    (4096U - VM_OBJECT_PAGE_SLAB_HEADER) / sizeof(struct vm_object_page));
	CHECK(commit_meta_per_slab[VM_META_OBJECT_R] > 1);
	CHECK(vm_commit_meta_reserve(VM_META_OBJECT_R, 3) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 4 + 1);
	CHECK(vm_commit_meta_reserve(VM_META_OBJECT_R, commit_meta_per_slab[VM_META_OBJECT_R]) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 4 + 2);
	vm_commit_meta_unreserve(VM_META_OBJECT_R, commit_meta_per_slab[VM_META_OBJECT_R]);
	vm_commit_meta_unreserve(VM_META_OBJECT_R, 3);

	/* Slabs the reservation covers add nothing. */
	vm_commit_meta_slab_added(VM_META_PAGE_R);
	vm_commit_meta_slab_added(VM_META_PAGE_R);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 4);
	CHECK(stats.meta_overrun == 0);
	CHECK(stats.forced_after_init == 0);

	/* A slab beyond it is counted by force and noted. */
	vm_commit_meta_slab_added(VM_META_PAGE_R);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 5);
	CHECK(stats.meta_overrun == 1);
	CHECK(stats.forced_after_init == 1);

	/* The reservation given back leaves the slabs that exist charged. */
	vm_commit_meta_unreserve(VM_META_PAGE_R, 33);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 3 + 2);
	vm_commit_meta_slab_removed(VM_META_PAGE_R);
	vm_commit_meta_slab_removed(VM_META_PAGE_R);
	vm_commit_meta_slab_removed(VM_META_PAGE_R);
	vm_commit_meta_unreserve(VM_META_PRIVATE_R, 25);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 0);

	/* More given back than was reserved or added stops the kernel. */
	EXPECT_FATAL(vm_commit_meta_unreserve(VM_META_PAGE_R, 1), "underflow");
	EXPECT_FATAL(vm_commit_meta_slab_removed(VM_META_PAGE_R), "underflow");

	/* A reservation that does not fit the limits is refused and leaves the pool as it was. */
	actor_user();
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PAGES, 1) == 0);
	vm_commit_get_stats(&stats);
	CHECK(vm_commit_meta_reserve(VM_META_PAGE_R, 32ULL * stats.limit_pages) == ENOMEM);
	CHECK(commit_meta_slots[VM_META_PAGE_R] == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 0);

	/* A reservation of nothing is nothing, and one that overflows the count is refused. */
	CHECK(vm_commit_meta_reserve(VM_META_PAGE_R, 0) == 0);
	actor_kernel();
	commit_meta_slots[VM_META_PAGE_R] = UINT64_MAX;
	CHECK(vm_commit_meta_reserve(VM_META_PAGE_R, 1) == ENOMEM);
	commit_meta_slots[VM_META_PAGE_R] = 0;

	/* Before the books start a slab without a reservation is counted and not noted. */
	reset(200000);
	vm_commit_meta_slab_added(VM_META_PAGE_R);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 1);
	CHECK(stats.meta_overrun == 0);
	CHECK(stats.forced_after_init == 0);

	/* A reservation before the start is counted without a check. */
	CHECK(vm_commit_meta_reserve(VM_META_PAGE_R, 64) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_META] == 2);
	check_quiet();
}

/* A thread's pin reserve cannot be overdrawn or overfilled. */
static void
test_thread_pin(void)
{
	reset(200000);

	/* A thread without a reserve has nothing to take. */
	CHECK(vm_commit_thread_pin_take(1) == ENOSPC);

	/* One that has it takes what fits and nothing more. */
	test_thread.vm_pin_spare = VM_COMMIT_PIN_THREAD_PAGES;
	CHECK(vm_commit_thread_pin_take(5) == 0);
	CHECK(test_thread.vm_pin_spare == 3);
	CHECK(vm_commit_thread_pin_take(4) == ENOSPC);
	CHECK(test_thread.vm_pin_spare == 3);
	CHECK(vm_commit_thread_pin_take(3) == 0);
	CHECK(test_thread.vm_pin_spare == 0);

	/* Giving back fills it up to what it was. */
	vm_commit_thread_pin_give(8);
	CHECK(test_thread.vm_pin_spare == 8);
	EXPECT_FATAL(vm_commit_thread_pin_give(1), "overflow");
	CHECK(test_thread.vm_pin_spare == 8);
	EXPECT_FATAL(vm_commit_thread_pin_give(100), "overflow");

	/* No thread has no reserve. */
	stub_thread = NULL;
	CHECK(vm_commit_thread_pin_take(1) == ENOSPC);
	EXPECT_FATAL(vm_commit_thread_pin_give(1), "outside a thread");
	stub_thread = &test_thread;
	check_quiet();
}

/* The window's high-water mark counts the tables above it. */
static void
test_halfix(void)
{
	struct vm_commit_stats stats;

	reset(200000);
	CHECK(vm_commit_init() == 0);
	actor_kernel();

	/* Each table is a page and the record the HAL keeps of it. */
	CHECK(vm_commit_halfix_high_water(3) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_HALFIX] == 3 * VM_PT_PAGES_PER_TABLE);

	/* A mark that is not higher counts nothing. */
	CHECK(vm_commit_halfix_high_water(3) == 0);
	CHECK(vm_commit_halfix_high_water(1) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_HALFIX] == 3 * VM_PT_PAGES_PER_TABLE);

	/* A higher mark counts the difference. */
	CHECK(vm_commit_halfix_high_water(5) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_HALFIX] == 5 * VM_PT_PAGES_PER_TABLE);

	/* A mark the limits do not allow is refused and does not move. */
	CHECK(vm_commit_halfix_high_water(HUGE_PAGES) == ENOMEM);
	CHECK(commit_halfix_tables == 5);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_HALFIX] == 5 * VM_PT_PAGES_PER_TABLE);
	check_quiet();
}

/* The swap may shrink only to what the books hold, pinned memory included. */
static void
test_resize_swap(void)
{
	struct vm_commit_stats stats;

	reset(200000);
	stub_have_swap = 1;
	stub_swap_total = 1000;
	CHECK(vm_commit_init() == 0);
	actor_kernel();
	vm_commit_get_stats(&stats);
	CHECK(stats.limit_pages == 200000 - EXPECT_RRES + 1000);

	/* A stale capacity is refused. */
	CHECK(vm_commit_resize_swap(999, 2000) == EAGAIN);

	/* A capacity that overflows the limit is refused. */
	CHECK(vm_commit_resize_swap(1000, UINT64_MAX) == EOVERFLOW);

	/* The books hold the anonymous reservation and the pinned memory. */
	CHECK(vm_commit_reserve((200000 - EXPECT_RRES + 400) * 4096) == 0);
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PAGES, 300) == 0);

	/* The books hold 200336 + 300 pages; the memory gives 199936, so the swap must give 700. */
	CHECK(vm_commit_resize_swap(1000, 0) == ENOMEM);
	CHECK(vm_commit_resize_swap(1000, 699) == ENOMEM);
	CHECK(vm_commit_resize_swap(1000, 700) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.swap_pages == 700);
	CHECK(stats.limit_pages == 200000 - EXPECT_RRES + 700);

	/* The reserve of the superuser follows the new limit. */
	CHECK(stats.root_reserve_t_pages == 8192);

	/* Growing is always allowed, and the old capacity is the one to state. */
	CHECK(vm_commit_resize_swap(700, 5000) == 0);
	CHECK(vm_commit_resize_swap(700, 5000) == EAGAIN);
	vm_commit_get_stats(&stats);
	CHECK(stats.limit_pages == 200000 - EXPECT_RRES + 5000);
	check_quiet();
}

/* On a machine smaller than the reserve the swap is judged by the limit the derivation gives. */
static void
test_resize_swap_small(void)
{
	struct vm_commit_stats stats;

	/* 30 pages free is far below the reserve: the limit is 30 + 2000 - 1233 = 797. */
	reset(30);
	stub_have_swap = 1;
	stub_swap_total = 2000;
	CHECK(vm_commit_init() == 0);
	actor_kernel();
	vm_commit_get_stats(&stats);
	CHECK(stats.limit_pages == 30 + 2000 - EXPECT_RRES);
	CHECK(vm_commit_reserve(760 * 4096) == 0);

	/* The plain sum would allow 760 pages of swap; the limit the derivation gives needs 1963. */
	CHECK(vm_commit_resize_swap(2000, 760) == ENOMEM);
	CHECK(vm_commit_resize_swap(2000, 1962) == ENOMEM);
	CHECK(vm_commit_resize_swap(2000, 1963) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.limit_pages == 760);
	check_quiet();
}

/* A stall is logged at most once a minute. */
static void
test_stall(void)
{
	struct vm_commit_stats stats;

	reset(200000);
	CHECK(vm_commit_init() == 0);

	/* A wait shorter than 10 s is not a stall. */
	vm_commit_stall_note(VM_STALL_ANON_FRAME, VM_STALL_REPORT_MS - 1);
	vm_commit_get_stats(&stats);
	CHECK(stats.stalls == 0);
	CHECK(log_stall_lines == 0);

	/* The first stall is counted and logged. */
	vm_commit_stall_note(VM_STALL_ANON_FRAME, VM_STALL_REPORT_MS);
	vm_commit_get_stats(&stats);
	CHECK(stats.stalls == 1);
	CHECK(log_stall_lines == 1);

	/* A kernel thread is named so, and there is no swap to report. */
	CHECK(contains(log_waiter_name, "kernel"));
	CHECK(log_waiter_pid == 0);
	CHECK(log_swap_none == 1);
	CHECK(log_swap_full == 0 && log_swap_slots == 0);
	CHECK(log_cost_lines == 1);

	/* Later ones are counted, and logged once a minute. */
	stub_ticks += 59999;
	vm_commit_stall_note(VM_STALL_OBJECT_FRAME, 20000);
	vm_commit_stall_note(VM_STALL_MAP, 20000);
	vm_commit_get_stats(&stats);
	CHECK(stats.stalls == 3);
	CHECK(log_stall_lines == 1);
	stub_ticks += 1;
	vm_commit_stall_note(VM_STALL_RETRY_MEMORY, 70000);
	vm_commit_get_stats(&stats);
	CHECK(stats.stalls == 4);
	CHECK(log_stall_lines == 2);
	vm_commit_stall_note(VM_STALL_BUF_LINE, 70000);
	vm_commit_stall_note(VM_STALL_IO_TOKEN, 70000);
	CHECK(log_stall_lines == 2);

	/* A process that waited is named, and a swap with no room is full. */
	kern_memset(&test_process, 0, sizeof(test_process));
	kern_memcpy(test_process.command, "editor", sizeof("editor"));
	test_process.pid = 42;
	test_thread.proc = &test_process;
	stub_have_swap = 1;
	stub_swap_total = 1000;
	stub_ticks += 60000;
	vm_commit_stall_note(VM_STALL_ANON_FRAME, 70000);
	CHECK(contains(log_waiter_name, "editor"));
	CHECK(log_waiter_pid == 42);
	CHECK(log_swap_full == 1);
	CHECK(log_swap_slots == 0);

	/* With room in the swap, its free slots are told. */
	stub_can_store = 1;
	stub_ticks += 60000;
	vm_commit_stall_note(VM_STALL_ANON_FRAME, 70000);
	CHECK(log_swap_slots == 1);
	CHECK(log_swap_full == 1);
	CHECK(log_cost_lines == 4);
	check_quiet();
}

/* The audit reports a difference at most once in ten minutes. */
static void
test_audit(void)
{
	reset(200000);
	stub_memory.page_table_count = 100;
	CHECK(vm_commit_init() == 0);
	actor_kernel();

	/* Nothing differs: nothing is logged. */
	vm_commit_audit();
	CHECK(log_audit_lines == 0);

	/* Page tables nobody paid for are reported. */
	stub_memory.page_table_count = 100 + 5;
	vm_commit_audit();
	CHECK(log_audit_lines == 1);

	/* Not again within ten minutes, whatever else differs. */
	vm_commit_meta_slab_added(VM_META_PAGE_R);
	stub_ticks += 599999;
	vm_commit_audit();
	CHECK(log_audit_lines == 1);

	/* Then again, with a line for each difference: the tables, the slab and the force. */
	stub_ticks += 1;
	vm_commit_audit();
	CHECK(log_audit_lines == 1 + 3);

	/* Tables the reservation and the window cover are not a difference. */
	reset(200000);
	stub_memory.page_table_count = 100;
	CHECK(vm_commit_init() == 0);
	actor_kernel();
	CHECK(vm_commit_pin(VM_COMMIT_PIN_PT, 6) == 0);
	CHECK(vm_commit_halfix_high_water(2) == 0);
	stub_memory.page_table_count = 100 + 3 + 2;
	vm_commit_audit();
	CHECK(log_audit_lines == 0);
	stub_memory.page_table_count = 100 + 3 + 2 + 1;
	vm_commit_audit();
	CHECK(log_audit_lines == 1);

	/* Memory counted by force is a difference. */
	reset(200000);
	CHECK(vm_commit_init() == 0);
	vm_commit_pin_forced(VM_COMMIT_PIN_KERNEL, 1);
	vm_commit_audit();
	CHECK(log_audit_lines == 1);
	check_quiet();
}

/* Records how many times the window books were read when the memory is read. */
static unsigned window_reads_at_memory;
static void
hook_window_read_before_memory(void)
{
	window_reads_at_memory = stub_window_reads;
}

/* Records the generation as the window books are read. */
static unsigned generation_seen;
static void
hook_generation_odd(void)
{
	if ((vm_commit_init_generation() & 1U) != 0U)
		generation_seen = 1;
}

/* The window tables join the books at the start and the audit allows what comes after. */
static void
test_window_books(void)
{
	/* An attempt that succeeds keeps the tables the window books held when it read them. */
	reset(200000);
	stub_memory.page_table_count = 100;
	stub_window_total = 7;
	CHECK(vm_commit_init() == 0);
	CHECK(commit_window_tables_base == 7);
	actor_kernel();

	/* Seven tables of the base are in the memory's count of 100 and need no allowance. */
	vm_commit_audit();
	CHECK(log_audit_lines == 0);

	/* Three tables made after the start are allowed, and a fourth is not. */
	stub_window_total = 7 + 3;
	stub_memory.page_table_count = 100 + 3;
	vm_commit_audit();
	CHECK(log_audit_lines == 0);
	stub_memory.page_table_count = 100 + 4;
	vm_commit_audit();
	CHECK(log_audit_lines == 1);

	/* Tables that calls in flight hold are allowed too, and separately from the high-water mark. */
	reset(200000);
	stub_memory.page_table_count = 100;
	stub_window_total = 5;
	CHECK(vm_commit_init() == 0);
	actor_kernel();
	stub_window_total = 5;
	stub_window_inflight = 2;
	stub_memory.page_table_count = 100 + 2;
	vm_commit_audit();
	CHECK(log_audit_lines == 0);
	stub_memory.page_table_count = 100 + 3;
	vm_commit_audit();
	CHECK(log_audit_lines == 1);
	CHECK(commit_halfix_tables == 0);

	/* A total that is below the base (a read before the start) allows nothing. */
	reset(200000);
	stub_memory.page_table_count = 100;
	stub_window_total = 9;
	CHECK(vm_commit_init() == 0);
	actor_kernel();
	stub_window_total = 4;
	stub_memory.page_table_count = 100 + 1;
	vm_commit_audit();
	CHECK(log_audit_lines == 1);

	/* The audit reads the window books after the memory, outside the lock. */
	reset(200000);
	CHECK(vm_commit_init() == 0);
	stub_window_reads = 0;
	vm_commit_audit();
	CHECK(stub_window_reads == 1);
	check_quiet();
}

/* The generation of the start is odd while an attempt reads and even after every return. */
static void
test_init_generation(void)
{
	/* The window books are read after the generation opens, and the memory after the barrier. */
	reset(200000);
	CHECK(vm_commit_init_generation() == 0);
	CHECK(vm_commit_init() == 0);
	CHECK(vm_commit_init_generation() == 2);
	CHECK(stub_window_reads == 1);
	CHECK(stub_barriers == 1);

	/* The window books are read before the memory, so that a table in both is counted twice rather than in neither. */
	reset(200000);
	stub_memstat_hook = hook_window_read_before_memory;
	window_reads_at_memory = 99;
	CHECK(vm_commit_init() == 0);
	CHECK(window_reads_at_memory == 1);

	/* The generation is odd while the window books are read. */
	reset(200000);
	stub_window_hook = hook_generation_odd;
	generation_seen = 0;
	CHECK(vm_commit_init() == 0);
	CHECK(generation_seen == 1);

	/* A second start that is refused closes the generation too. */
	CHECK(vm_commit_init() == EBUSY);
	CHECK(vm_commit_init_generation() == 4);
	CHECK((vm_commit_init_generation() & 1U) == 0U);

	/* A start that fails for lack of memory closes it, and keeps no window tables. */
	reset(0);
	stub_window_total = 11;
	CHECK(vm_commit_init() == ENOMEM);
	CHECK((vm_commit_init_generation() & 1U) == 0U);
	CHECK(vm_commit_init_generation() == 2);
	CHECK(commit_window_tables_base == 0);
	CHECK(!vm_commit_initialized());

	/* A start that sees a swap that does not match closes it and keeps none either. */
	reset(200000);
	commit_swap_seeded = 1;
	commit_stats.swap_pages = 5;
	stub_have_swap = 1;
	stub_swap_total = 9;
	stub_window_total = 13;
	CHECK(vm_commit_init() == EAGAIN);
	CHECK((vm_commit_init_generation() & 1U) == 0U);
	CHECK(commit_window_tables_base == 0);

	/* A retry after a failure keeps the tables of the attempt that succeeds, not the first. */
	reset(0);
	stub_window_total = 3;
	CHECK(vm_commit_init() == ENOMEM);
	stub_memory.physical_free = 200000ULL * PAGE_BYTES;
	stub_window_total = 8;
	CHECK(vm_commit_init() == 0);
	CHECK(commit_window_tables_base == 8);
	CHECK(vm_commit_init_generation() == 4);

	/* An attempt that begins while the generation is odd stops the kernel in a verify build. */
	reset(200000);
	commit_init_generation = 1;
#ifdef CONFIG_VM_COMMIT_VERIFY
	EXPECT_FATAL((void)vm_commit_init(), "overlap");
#else
	CHECK(vm_commit_init() == 0);
#endif
	check_quiet();
}

/* The pin that counts whatever the limits say tells whether it went over, and the excess is noted. */
static void
test_pin_unchecked(void)
{
	struct vm_commit_stats stats;

	/* Before the books start nothing is over and nothing is forced. */
	reset(200000);
	CHECK(vm_commit_pin_unchecked(VM_COMMIT_PIN_HALFIX, 5) == 0);
	CHECK(commit_pinned.kind[VM_PINNED_HALFIX] == 5);

	/* After the start a pin within the limit is not over, and one past it is, and both are counted. */
	CHECK(vm_commit_init() == 0);
	vm_commit_get_stats(&stats);
	CHECK(vm_commit_pin_unchecked(VM_COMMIT_PIN_HALFIX, 7) == 0);
	CHECK(commit_pinned.kind[VM_PINNED_HALFIX] == 12);

	/* The kernel's own limit is asked, not an ordinary user's: one page below it is not over. */
	CHECK(vm_commit_pin_unchecked(VM_COMMIT_PIN_HALFIX, (size_t)stats.pinned_limit_pages - 13U) == 0);
	CHECK(commit_pinned.kind[VM_PINNED_HALFIX] == stats.pinned_limit_pages - 1U);

	/* Two pages more go past it, and are counted all the same. */
	CHECK(vm_commit_pin_unchecked(VM_COMMIT_PIN_HALFIX, 2) == 1);
	CHECK(commit_pinned.kind[VM_PINNED_HALFIX] == stats.pinned_limit_pages + 1U);

	/* The pin alone refuses nothing and notes nothing: the caller notes what it keeps. */
	vm_commit_get_stats(&stats);
	CHECK(stats.forced_after_init == 0);
	CHECK(stats.user_refused == 0);
	vm_commit_forced_note();
	vm_commit_get_stats(&stats);
	CHECK(stats.forced_after_init == 1);

	/* An empty pin counts nothing and is not over. */
	CHECK(vm_commit_pin_unchecked(VM_COMMIT_PIN_HALFIX, 0) == 0);

	/* A kind that does not exist stops the kernel. */
	EXPECT_FATAL((void)vm_commit_pin_unchecked((enum vm_commit_pin_kind)VM_COMMIT_PIN_KIND_COUNT, 1), "pin kind");
	check_quiet();
}

/* The frame floor follows what the books publish and is never cached. */
static void
test_frame_floor(void)
{
	struct vm_commit_stats stats;

	/* Before the books start it is the old reserve: a 512th of the RAM. */
	reset(200000);
	CHECK(vm_free_min_pages() == RAM_PAGES / 512);

	/* The books starting publishes the frame floor and the kernel floor they worked out. */
	CHECK(vm_commit_init() == 0);
	CHECK(vm_free_min_pages() == EXPECT_LF);
	CHECK(phys_floor_pages(VM_PHYS_FLOOR_FRAME) == EXPECT_LF);
	CHECK(phys_floor_pages(VM_PHYS_FLOOR_KERNEL) == EXPECT_LK);
	CHECK(phys_floor_pages(VM_PHYS_FLOOR_TOKEN) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.floor_frame_pages == EXPECT_LF);

	/* A floor the books publish above it wins, and the answer is not held on to. */
	vm_phys_floor_frame_set(5000);
	CHECK(vm_free_min_pages() == 5000);
	vm_commit_get_stats(&stats);
	CHECK(stats.floor_frame_pages == 5000);

	/* A floor below it does not lower it. */
	vm_phys_floor_frame_set(100);
	CHECK(vm_free_min_pages() == RAM_PAGES / 512);

	/* Withdrawn, it is the old reserve again. */
	vm_phys_floor_frame_set(0);
	CHECK(vm_free_min_pages() == RAM_PAGES / 512);

	/* A small machine keeps at least 256 pages. */
	reset(1000);
	stub_memory.physical_total = 16ULL * 1048576ULL;
	CHECK(vm_free_min_pages() == 256);
	vm_phys_floor_frame_set(300);
	CHECK(vm_free_min_pages() == 300);
	check_quiet();
}

/* The books started on 200000 free pages: T is 198767 pages, P 182383, half of P 91191. */
#define EXPECT_T	(200000ULL - EXPECT_RRES)
/* The superuser's reserve of 8192 pages and the kernel's share of 4096, which a user's anonymous memory leaves. */
#define EXPECT_USER_T	(EXPECT_T - 8192ULL - 4096ULL)
#define EXPECT_P	(EXPECT_T - 16384ULL)
#define EXPECT_HALF_P	(EXPECT_P / 2ULL)

/* Starts the books on 200000 free pages, with no swap. */
static void
start_books(void)
{
	reset(200000);
	CHECK(vm_commit_init() == 0);
}

/* A lock is counted in the pinned book and in the anonymous part of it, and leaves the commit as it was. */
static void
test_lock_books(void)
{
	struct vm_commit_stats stats;

	start_books();
	actor_kernel();
	CHECK(vm_commit_reserve(10 * 4096) == 0);
	CHECK(vm_commit_lock(10, 10, 0) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_LOCK] == 10);
	CHECK(stats.pinned_used_pages == 10);
	CHECK(stats.lock_anon_pages == 10);
	CHECK(stats.used_pages == 10);

	vm_commit_unlock(10, 10);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_LOCK] == 0);
	CHECK(stats.pinned_used_pages == 0);
	CHECK(stats.lock_anon_pages == 0);
	CHECK(stats.used_pages == 10);

	/* A lock of nothing is nothing. */
	CHECK(vm_commit_lock(0, 0, 0) == 0);
	check_quiet();
}

/* The committed memory that is locked is not counted twice against T. */
static void
test_lock_no_double(void)
{
	struct vm_commit_stats stats;
	uint64_t user_room;

	start_books();
	actor_user();
	user_room = EXPECT_USER_T;

	/* With no room left the anonymous memory can still be locked, twice over. */
	CHECK(vm_commit_reserve((size_t)user_room * 4096) == 0);
	CHECK(vm_commit_reserve(4096) == ENOMEM);
	CHECK(vm_commit_lock(1000, 1000, 0) == 0);
	CHECK(vm_commit_lock(1000, 1000, 0) == 0);
	CHECK(vm_commit_reserve(4096) == ENOMEM);

	/* What is released is what a user can reserve again: the lock took no room. */
	vm_commit_release(100 * 4096);
	CHECK(vm_commit_reserve(101 * 4096) == ENOMEM);
	CHECK(vm_commit_reserve(100 * 4096) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.lock_anon_pages == 2000);
	check_quiet();
}

/* Locked file pages are new pinned memory: they take that much of T. */
static void
test_lock_file_counts(void)
{
	struct vm_commit_stats stats;
	uint64_t user_room;

	start_books();
	actor_user();
	user_room = EXPECT_USER_T;
	CHECK(vm_commit_lock(1000, 0, 0) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.lock_anon_pages == 0);
	CHECK(vm_commit_reserve((size_t)(user_room - 1000ULL + 1ULL) * 4096) == ENOMEM);
	CHECK(vm_commit_reserve((size_t)(user_room - 1000ULL) * 4096) == 0);
	check_quiet();
}

/* A caller that is not exempt locks up to half of P and not one page more. */
static void
test_lock_half(void)
{
	struct vm_commit_stats stats;

	start_books();
	actor_user();
	CHECK(vm_commit_lock(EXPECT_HALF_P, 0, 0) == 0);
	CHECK(vm_commit_lock(1, 0, 0) == ENOMEM);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_LOCK] == EXPECT_HALF_P);
	CHECK(stats.user_refused == 1);

	/* One page too many at once is refused too, with nothing counted. */
	start_books();
	actor_user();
	CHECK(vm_commit_lock(EXPECT_HALF_P + 1ULL, 0, 0) == ENOMEM);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_used_pages == 0);
	CHECK(stats.lock_anon_pages == 0);
	CHECK(stats.user_refused == 1);
	check_quiet();
}

/* An exempt caller goes past half of P, and stops at P. */
static void
test_lock_exempt(void)
{
	struct vm_commit_stats stats;

	start_books();
	actor_kernel();
	CHECK(vm_commit_lock(EXPECT_HALF_P + 1ULL, 0, 1) == 0);
	CHECK(vm_commit_lock(EXPECT_P - EXPECT_HALF_P - 1ULL, 0, 1) == 0);
	CHECK(vm_commit_lock(1, 0, 1) == ENOMEM);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_used_pages == EXPECT_P);
	CHECK(stats.user_refused == 0);
	check_quiet();
}

/* The caller says whether it is exempt: the thread that asks does not decide. */
static void
test_lock_actor(void)
{
	start_books();
	actor_user();

	/* Past the part of P an ordinary user may take (182383 - 2048 = 180335): only an exempt one gets it. */
	CHECK(vm_commit_lock(181000, 0, 1) == 0);

	start_books();
	actor_root();
	CHECK(vm_commit_lock(EXPECT_HALF_P + 1ULL, 0, 0) == ENOMEM);
	check_quiet();
}

/* The commit that is locked cannot be released before the lock is given back. */
static void
test_lock_release_order(void)
{
	struct vm_commit_stats stats;

	start_books();
	actor_kernel();
	CHECK(vm_commit_reserve(10 * 4096) == 0);
	CHECK(vm_commit_lock(10, 10, 1) == 0);
	EXPECT_FATAL(vm_commit_release(10 * 4096), "VM commit accounting underflow");

	vm_commit_unlock(10, 10);
	vm_commit_release(10 * 4096);
	vm_commit_get_stats(&stats);
	CHECK(stats.used_pages == 0);
	check_quiet();
}

/* Every mistake of a caller about locked memory stops the kernel and changes nothing. */
static void
test_lock_fatal(void)
{
	struct vm_commit_stats stats;

	start_books();
	actor_kernel();
	CHECK(vm_commit_reserve(10 * 4096) == 0);
	CHECK(vm_commit_lock(5, 5, 1) == 0);

	/* More given back than was locked, of the pages or of the anonymous ones. */
	EXPECT_FATAL(vm_commit_unlock(6, 5), "VM lock accounting underflow");
	EXPECT_FATAL(vm_commit_unlock(5, 6), "VM lock accounting underflow");

	/* More anonymous pages than pages, and more than is committed and not locked. */
	EXPECT_FATAL((void)vm_commit_lock(1, 2, 1), "more anonymous");
	EXPECT_FATAL((void)vm_commit_lock(6, 6, 1), "not committed");
	CHECK(vm_commit_lock(5, 5, 1) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_LOCK] == 10);
	CHECK(stats.lock_anon_pages == 10);

	/*
	 * With every locked page anonymous, giving back pages without their
	 * anonymous part would leave more anonymous pages than locked ones,
	 * and no page stands for more than one anonymous page.
	 */
	EXPECT_FATAL(vm_commit_unlock(10, 0), "VM lock accounting underflow");
	EXPECT_FATAL(vm_commit_unlock(5, 10), "VM lock accounting underflow");
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_LOCK] == 10);
	CHECK(stats.lock_anon_pages == 10);
	check_quiet();
}

/* The swap shrinks without seeing the locked anonymous memory twice. */
static void
test_lock_resize_swap(void)
{
	start_books();
	stub_have_swap = 1;
	CHECK(vm_commit_resize_swap(0, 1000) == 0);
	actor_kernel();

	/* 400 pages of the reservation are past physical memory; 200 of them are locked. */
	CHECK(vm_commit_reserve((size_t)(EXPECT_T + 400ULL) * 4096) == 0);
	CHECK(vm_commit_lock(200, 200, 1) == 0);
	CHECK(vm_commit_resize_swap(1000, 399) == ENOMEM);
	CHECK(vm_commit_resize_swap(1000, 400) == 0);
	check_quiet();
}

/* Before the books start only memory that is not committed can be locked. */
static void
test_lock_before_start(void)
{
	struct vm_commit_stats stats;

	reset(200000);
	CHECK(vm_commit_lock(5, 0, 0) == 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_kind_pages[VM_COMMIT_PIN_LOCK] == 5);
	EXPECT_FATAL((void)vm_commit_lock(1, 1, 0), "before initialization");
	vm_commit_unlock(5, 0);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_used_pages == 0);
	CHECK(stats.lock_anon_pages == 0);
	check_quiet();
}

/* Each operation leaves the lock free and interrupts as they were, over a long random run. */
static void
test_random_run(void)
{
	struct vm_commit_stats stats;
	uint64_t seed;
	uint64_t anon;
	uint64_t kind_pages[VM_COMMIT_PIN_KIND_COUNT];
	unsigned step;
	unsigned kind;
	unsigned amount;
	uint64_t total;

	reset(200000);
	CHECK(vm_commit_init() == 0);
	actor_kernel();
	seed = 0x5eed0819ULL;
	anon = 0;
	kern_memset(kind_pages, 0, sizeof(kind_pages));

	/* The books are moved at random and compared with a count kept here. */
	for (step = 0; step < 20000; step++) {
		seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
		kind = (unsigned)(seed >> 33) % 4U;
		amount = (unsigned)(seed >> 40) % 5000U + 1U;
		switch (kind) {
		case 0:
			if (vm_commit_reserve((size_t)amount * 4096U) == 0)
				anon += amount;
			break;
		case 1:
			if (amount <= anon) {
				vm_commit_release((size_t)amount * 4096U);
				anon -= amount;
			}
			break;
		case 2:
			kind = (unsigned)(seed >> 20) % (unsigned)VM_COMMIT_PIN_KIND_COUNT;
			if (vm_commit_pin((enum vm_commit_pin_kind)kind, amount) == 0)
				kind_pages[kind] += amount;
			break;
		default:
			kind = (unsigned)(seed >> 20) % (unsigned)VM_COMMIT_PIN_KIND_COUNT;
			if (amount <= kind_pages[kind]) {
				vm_commit_unpin((enum vm_commit_pin_kind)kind, amount);
				kind_pages[kind] -= amount;
			}
			break;
		}

		/* The books agree with the count, the total is inside the limit. */
		vm_commit_get_stats(&stats);
		total = 0;
		for (kind = 0; kind < (unsigned)VM_COMMIT_PIN_KIND_COUNT; kind++) {
			CHECK(stats.pinned_kind_pages[kind] == kind_pages[kind]);
			total += kind_pages[kind];
		}
		CHECK(stats.used_pages == anon);
		CHECK(stats.pinned_used_pages == total);
		CHECK(anon + total <= stats.limit_pages);
		CHECK(total <= stats.pinned_limit_pages);
	}
	check_quiet();
}

int
main(void)
{
	test_before_start();
	test_start();
	test_start_race();
	test_swap_match();
	test_limits_by_actor();
	test_available();
	test_pinned_limits();
	test_actor_rows();
	test_irq_stats();
	test_meta();
	test_thread_pin();
	test_halfix();
	test_resize_swap();
	test_resize_swap_small();
	test_stall();
	test_audit();
	test_window_books();
	test_init_generation();
	test_pin_unchecked();
	test_frame_floor();
	test_lock_books();
	test_lock_no_double();
	test_lock_file_counts();
	test_lock_half();
	test_lock_exempt();
	test_lock_actor();
	test_lock_release_order();
	test_lock_fatal();
	test_lock_resize_swap();
	test_lock_before_start();
	test_random_run();

	printf("%u programming errors stopped the kernel as expected\n",
	    fatal_count);
	printf("vm-commit-host-test: PASS\n");
	return 0;
}
