/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the books of the HAL's window page tables on the host.
 *
 * src/kern/dev/hal-window.c is included here together with the commit
 * books (commit.c, phys.c and vm-commit-logic.c), so the ledger of the
 * tables, the pins of the HAL's fixed memory, the claims of physical memory
 * and the start of the books run as they are built.  Only what they call
 * outside those files is replaced: the HAL's memory statistics, the clock,
 * the log and the question whether the caller holds an I/O token.
 *
 * The window functions of the HAL are not run.  A call is made by the test
 * as the kernel makes it: begin, then the HAL's part (the test says how many
 * tables the HAL made, the status it answered and the address it returned,
 * and the stub of the HAL's memory statistics moves with them), then end.
 * Every expected number below was worked out by hand from the shape of the
 * windows, which this file spells out again.
 *
 * The machine whose windows are read is chosen by the compiler flag
 * KERN_HAL_WINDOW_ARCH (1 x86_64, 2 arm64, 3 riscv64, 4 any other), and the
 * checks of a debug build by CONFIG_VM_COMMIT_VERIFY; tests/hal-window-host-test.sh
 * builds every combination.  The last line is "hal-window-host-test: PASS".
 */

#define KERN_HAL_WINDOW_HOST_TEST 1

#include "../src/kern/vm/commit.c"
#include "../src/kern/vm/phys.c"
#include "../src/kern/vm/vm-commit-logic.c"
#include "../src/kern/dev/hal-window.c"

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

/* Runs a statement that must stop the kernel with a message that holds the text. */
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
	} while (0)

#define STUB_CPUS	4U
#define RAM_PAGES	262144ULL
#define PAGE_BYTES	4096ULL

/* What the stubs say and count. */
static struct hal_memstat stub_memory;
static uint64_t stub_ticks;
static unsigned stub_irq_depth;
static int stub_token;
static void (*stub_token_hook)(void);
static void (*stub_memstat_hook)(void);
static unsigned log_tables;
static unsigned log_left;
static unsigned log_lost;
static unsigned log_calls;
static unsigned log_audit;
static struct thread test_thread;
static struct ucred test_cred;
struct process process0;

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

bool
kern_in_interrupt(void)
{
	return false;
}

unsigned
kern_irq_trampoline_records(void)
{
	return 0;
}

unsigned
kern_irq_depth_switches(void)
{
	return 0;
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
hal_mb(void)
{
}

void
hal_get_memstat(
	struct hal_memstat *stat)
{
	/* The books and the ledger read the memory outside every lock they own. */
	CHECK(atomic_load_acquire(&commit_lock) == 0U);
	if (stub_memstat_hook != NULL) {
		void (*hook)(void);

		hook = stub_memstat_hook;
		stub_memstat_hook = NULL;
		hook();
	}
	*stat = stub_memory;
}

unsigned
hal_cpu_count(void)
{
	return STUB_CPUS;
}

struct swap_backend *
swap_system_backend(void)
{
	return NULL;
}

int
swap_get_stats(
	struct swap_backend *backend,
	uint32_t *total,
	uint32_t *free_slots)
{
	(void)backend;
	*total = 0;
	*free_slots = 0;
	return 0;
}

struct thread *
thread_current(void)
{
	return &test_thread;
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
	if (contains(format, "tables %+lld counted"))
		log_tables++;
	if (contains(format, "failed call left tables"))
		log_left++;
	if (contains(format, "failed call lost memory"))
		log_lost++;
	if (contains(format, "calls=%llu"))
		log_calls++;
	if (contains(format, "VM AUDIT:"))
		log_audit++;
}

/* Stands for the question whether the caller holds an I/O token; a hook may run between the reads of a call's begin. */
static int
window_caller_has_io_token(
	void)
{
	if (stub_token_hook != NULL)
		stub_token_hook();
	return stub_token;
}

/* The pages the HAL's fixed memory holds, as the commit books count them. */
#define HALFIX()	((uint64_t)commit_pinned.kind[VM_PINNED_HALFIX])

/* The tables and the in-progress tables of all windows, read as the books read them. */
static uint64_t
ledger_total(void)
{
	uint64_t total;
	uint64_t inflight;

	kern_hal_window_tables(&total, &inflight);
	return total;
}

static uint64_t
ledger_inflight(void)
{
	uint64_t total;
	uint64_t inflight;

	kern_hal_window_tables(&total, &inflight);
	return inflight;
}

/* Puts the books, the ledger and the stubs back as they were at the boot. */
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

	kern_memset(window_books, 0, sizeof(window_books));
	kern_memset(window_bits_device0, 0, sizeof(window_bits_device0));
	kern_memset(window_bits_device1, 0, sizeof(window_bits_device1));
	kern_memset(window_bits_device2, 0, sizeof(window_bits_device2));
	kern_memset(window_bits_firmware0, 0, sizeof(window_bits_firmware0));
	kern_memset(window_bits_firmware1, 0, sizeof(window_bits_firmware1));
	kern_memset(window_bits_firmware2, 0, sizeof(window_bits_firmware2));
	kern_memset(window_bits_uncached0, 0, sizeof(window_bits_uncached0));
	kern_memset(window_bits_uncached1, 0, sizeof(window_bits_uncached1));
	kern_memset(window_bits_uncached2, 0, sizeof(window_bits_uncached2));
#ifdef CONFIG_VM_COMMIT_VERIFY
	window_verify_word = 0;
	kern_memset(window_verify_log_ms, 0, sizeof(window_verify_log_ms));
	kern_memset(window_verify_logged, 0, sizeof(window_verify_logged));
#endif

	kern_memset(&stub_memory, 0, sizeof(stub_memory));
	stub_memory.physical_total = RAM_PAGES * PAGE_BYTES;
	stub_memory.physical_free = free_pages * PAGE_BYTES;
	stub_memory.page_table_count = 1000;
	stub_ticks = 1000000;
	stub_irq_depth = 0;
	stub_token = 0;
	stub_token_hook = NULL;
	stub_memstat_hook = NULL;
	log_tables = 0;
	log_left = 0;
	log_lost = 0;
	log_calls = 0;
	log_audit = 0;

	kern_memset(&test_thread, 0, sizeof(test_thread));
	kern_memset(&test_cred, 0, sizeof(test_cred));
	test_thread.proc = &process0;
}

/* Resets and starts the books, as the kernel does after the VFS is up. */
static void
start_books(
	uint64_t free_pages)
{
	reset(free_pages);
	CHECK(vm_commit_init() == 0);
	CHECK(vm_commit_initialized());
}

/*
 * Makes one call of a window as the kernel does, with the HAL's part played
 * by the test: the HAL links made_tables tables and loses lost_pages pages of
 * memory besides, answers status and returns returned.  Returns what begin
 * returned.
 */
static int
call(
	int window,
	uint64_t address,
	uint64_t length,
	int status,
	uint64_t returned,
	unsigned made_tables,
	unsigned lost_pages)
{
	struct kern_hal_window_ticket ticket;
	int error;

	error = kern_hal_window_begin(window, address, length, &ticket);
	if (error != 0)
		return error;
	stub_memory.page_table_count += made_tables;
	stub_memory.physical_free -= ((uint64_t)made_tables + lost_pages) * PAGE_BYTES;
	kern_hal_window_end(&ticket, status, returned);
	return 0;
}

/* Checks that no lock is held, no claim is open and interrupts are as they were. */
static void
check_quiet(void)
{
	CHECK(atomic_load_acquire(&commit_lock) == 0U);
	CHECK(stub_irq_depth == 0U);
	CHECK(ledger_inflight() == 0);
	CHECK(phys_book.inflight == 0);
}

#if KERN_HAL_WINDOW_ARCH != KERN_HAL_WINDOW_ARCH_OTHER
/* Every status but success leaves nothing: no mark, no pin and no tables in flight. */
static void
check_failed_statuses(
	int window,
	uint64_t address,
	uint64_t length,
	uint64_t returned)
{
	static const int statuses[] = {
		HAL_ERR_INVALID, HAL_ERR_UNSUPPORTED, HAL_ERR_BUSY, HAL_ERR_NOMEM,
		HAL_ERR_TIMEOUT, HAL_ERR_STATE, HAL_ERR_IO, 99
	};
	uint64_t halfix;
	uint64_t total;
	unsigned index;

	halfix = HALFIX();
	total = ledger_total();
	for (index = 0; index < sizeof(statuses) / sizeof(statuses[0]); index++) {
		CHECK(call(window, address, length, statuses[index], returned, 0, 0) == 0);
		CHECK(HALFIX() == halfix);
		CHECK(ledger_total() == total);
		CHECK(ledger_inflight() == 0);
	}
}

#endif

#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_X86_64

static struct process test_process;

/* The windows of the x86_64 machine, spelled out again by hand. */
#define X_DEVICE	0xfffffffec0000000ULL
#define X_FIRMWARE	0xfffffffe80000000ULL
#define X_OUTSIDE	0xffffffff80000000ULL
#define MIB2		0x200000ULL

/* Device window: one key for each 2 MiB, bounded by the length, and a record kept for a view that is in the window. */
static void
test_x86_device(void)
{
	start_books(200000);
	CHECK(HALFIX() == 0);

	/* A page, anywhere: ceil(4096 / 2 MiB) + 1 = 2 tables are counted, and the record: 3 pins. */
	{
		struct kern_hal_window_ticket ticket;

		CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
		CHECK(HALFIX() == 3);
		CHECK(ledger_inflight() == 2);
		stub_memory.page_table_count += 1;
		kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1010);
	}

	/* The HAL made 1 table in key 0: it and the record stay, the other table is given back. */
	CHECK(HALFIX() == 2);
	CHECK(ledger_total() == 1);
	CHECK(window_books[KERN_HAL_WINDOW_DEVICE].marked[0] == 1);
	check_quiet();

	/* The same key again: the HAL made none, so only the record stays. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_DEVICE + 0x2000, 0, 0) == 0);
	CHECK(HALFIX() == 3);
	CHECK(ledger_total() == 1);

	/* 2 MiB and 8 KiB from the last page of key 0 reach byte 0x400fff: keys 0, 1 and 2; key 0 is marked: 2 new, 3 counted first. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x202000, HAL_OK, X_DEVICE + 0x1ff000, 2, 0) == 0);
	CHECK(HALFIX() == 3 + 3);
	CHECK(ledger_total() == 3);

	/*
	 * A view of one page that begins in the middle of a page: the range is
	 * the page, [a - a % 4096, + length), so it stays in key 3 and is
	 * counted once (a range from the byte address would reach key 4).
	 */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_DEVICE + 0x7ff800, 1, 0) == 0);
	CHECK(HALFIX() == 6 + 2);
	CHECK(ledger_total() == 4);
	CHECK(window_books[KERN_HAL_WINDOW_DEVICE].marked[0] == 4);

	/* Every status but success: no mark, no pin, nothing in flight, even for a key not yet marked. */
	check_failed_statuses(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, X_DEVICE + 0xa01000);
	CHECK(window_books[KERN_HAL_WINDOW_DEVICE].marked[0] == 4);

	/* A view outside the window (a fixed one the HAL answers for): no key is marked and no record is kept. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_OUTSIDE, 0, 0) == 0);
	CHECK(HALFIX() == 8);
	CHECK(ledger_total() == 4);

	/* Unmapping a view outside the window gives nothing back, however often; a refused unmap gives nothing back either. */
	kern_hal_window_unmapped(KERN_HAL_WINDOW_DEVICE, X_OUTSIDE, HAL_OK);
	kern_hal_window_unmapped(KERN_HAL_WINDOW_DEVICE, X_OUTSIDE, HAL_OK);
	CHECK(HALFIX() == 8);
	kern_hal_window_unmapped(KERN_HAL_WINDOW_DEVICE, X_DEVICE + 0x1010, HAL_ERR_STATE);
	CHECK(HALFIX() == 8);

	/* A view inside the window that is unmapped gives its record back; the tables stay. */
	kern_hal_window_unmapped(KERN_HAL_WINDOW_DEVICE, X_DEVICE + 0x1010, HAL_OK);
	CHECK(HALFIX() == 7);
	CHECK(ledger_total() == 4);
	check_quiet();
}

/* Firmware window: the address is known, so the tables counted are exactly the keys not yet marked; no record. */
static void
test_x86_firmware(void)
{
	struct kern_hal_window_ticket first;
	struct kern_hal_window_ticket second;

	start_books(200000);

	/* Three pages over the end of key 0: keys 0 and 1, 2 tables. */
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE + 0x1ff000, 0x3000, &first) == 0);
	CHECK(HALFIX() == 2);
	CHECK(ledger_inflight() == 2);
	stub_memory.page_table_count += 2;
	kern_hal_window_end(&first, HAL_OK, X_FIRMWARE + 0x1ff000);
	CHECK(HALFIX() == 2);
	CHECK(ledger_total() == 2);
	CHECK(window_books[KERN_HAL_WINDOW_FIRMWARE].marked[0] == 2);

	/* The same range again: nothing is counted and nothing is made. */
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE + 0x1ff000, 0x3000, &first) == 0);
	CHECK(HALFIX() == 2);
	CHECK(ledger_inflight() == 0);
	kern_hal_window_end(&first, HAL_OK, X_FIRMWARE + 0x1ff000);
	CHECK(HALFIX() == 2);

	/* A range that runs past the end of the window is cut at the last key: key 511 only. */
	CHECK(call(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE + 0x40000000ULL - 0x1000, 0x4000, HAL_OK,
	    X_FIRMWARE + 0x40000000ULL - 0x1000, 1, 0) == 0);
	CHECK(HALFIX() == 3);
	CHECK(window_books[KERN_HAL_WINDOW_FIRMWARE].marked[0] == 3);

	/* A view the HAL put somewhere else than it was asked for marks nothing. */
	CHECK(call(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE + 0x10000000ULL, 0x1000, HAL_OK, 0, 0, 0) == 0);
	CHECK(HALFIX() == 3);
	CHECK(ledger_total() == 3);

	/* Every status but success leaves nothing, for a key that is not marked. */
	check_failed_statuses(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE + 0x10000000ULL, 0x1000, X_FIRMWARE + 0x10000000ULL);

	/* Two calls of the same key at once: both count the table, one marks it, the other gives its share back. */
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE + 0x20000000ULL, 0x1000, &first) == 0);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE + 0x20000000ULL, 0x1000, &second) == 0);
	CHECK(ledger_inflight() == 2);
	CHECK(HALFIX() == 3 + 2);
	stub_memory.page_table_count += 1;
	kern_hal_window_end(&first, HAL_OK, X_FIRMWARE + 0x20000000ULL);
	CHECK(ledger_inflight() == 1);
	kern_hal_window_end(&second, HAL_OK, X_FIRMWARE + 0x20000000ULL);
	CHECK(ledger_inflight() == 0);
	CHECK(ledger_total() == 4);
	CHECK(HALFIX() == 4);
	check_quiet();
}

/* The call of a thread that holds an I/O token is never refused for want of the books, and is noted when it goes over. */
static void
test_x86_token(void)
{
	struct vm_commit_stats stats;
	struct kern_hal_window_ticket ticket;
	uint64_t room;

	/* Fills the pinned limit exactly, by force, so that every ordinary pin is refused. */
	start_books(200000);
	vm_commit_get_stats(&stats);
	room = stats.pinned_limit_pages - stats.pinned_used_pages;
	(void)vm_commit_pin_unchecked(VM_COMMIT_PIN_KERNEL, (size_t)room);
	vm_commit_get_stats(&stats);
	CHECK(stats.pinned_used_pages == stats.pinned_limit_pages);
	CHECK(stats.forced_after_init == 0);
	room = HALFIX();

	/* An ordinary caller is refused and nothing stays counted. */
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == ENOMEM);
	CHECK(HALFIX() == room);
	CHECK(ledger_inflight() == 0);
	check_quiet();

	/* A caller that holds a token goes on: 2 tables and the record are counted over the limit. */
	stub_token = 1;
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	CHECK(HALFIX() == room + 3);
	CHECK(ticket.over == 1);
	stub_memory.page_table_count += 1;
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);

	/* The table and the record that stayed are over the limit, and the audit hears of it. */
	CHECK(HALFIX() == room + 2);
	vm_commit_get_stats(&stats);
	CHECK(stats.forced_after_init == 1);
	CHECK(stats.user_refused == 0);

	/* A call that keeps nothing (a fixed view outside the window) is not noted, though it went over the limit. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_OUTSIDE, 0, 0) == 0);
	CHECK(HALFIX() == room + 2);
	vm_commit_get_stats(&stats);
	CHECK(stats.forced_after_init == 1);

	/*
	 * A token holder who works for an ordinary user is still judged as the
	 * kernel: with the books 10 pages short of the limit, 3 pages and a
	 * table do not go over the kernel's limit though they would go over a
	 * user's.
	 */
	start_books(200000);
	vm_commit_get_stats(&stats);
	room = stats.pinned_limit_pages - stats.pinned_used_pages - 10U;
	(void)vm_commit_pin_unchecked(VM_COMMIT_PIN_KERNEL, (size_t)room);
	test_thread.proc = &test_process;
	test_cred.euid = 1000;
	test_thread.cred = &test_cred;
	stub_token = 1;
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	CHECK(ticket.over == 0);
	stub_memory.page_table_count += 1;
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	vm_commit_get_stats(&stats);
	CHECK(stats.forced_after_init == 0);
	CHECK(HALFIX() == 2);

	/* The same actor without a token is refused by the user's limit once the books are a few pages short of it. */
	stub_token = 0;
	room = stats.pinned_limit_pages - stats.pinned_used_pages;
	(void)vm_commit_pin_unchecked(VM_COMMIT_PIN_KERNEL, (size_t)room);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == ENOMEM);
	check_quiet();
}

/* The kernel floor refuses a call that the token floor lets through. */
static void
test_x86_floors(void)
{
	struct kern_hal_window_ticket ticket;

	/* Fewer free pages than the kernel floor (800 for four CPUs, see the commit test), more than the 3 asked. */
	start_books(200000);
	stub_memory.physical_free = 790ULL * PAGE_BYTES;
	kern_memset(&phys_book, 0, sizeof(phys_book));
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == ENOMEM);
	CHECK(HALFIX() == 0);
	CHECK(ledger_inflight() == 0);
	check_quiet();

	/* The token goes down to nothing. */
	stub_token = 1;
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	kern_hal_window_end(&ticket, HAL_ERR_NOMEM, 0);
	check_quiet();
	CHECK(HALFIX() == 0);
}

/* Hooks that stand for an attempt to start the books while a call of the window is in progress. */
static void
hook_set_odd(void)
{
	commit_init_generation = 1;
}

static void
hook_start_and_fill(void)
{
	struct vm_commit_stats stats;
	uint64_t room;

	CHECK(vm_commit_init() == 0);
	vm_commit_get_stats(&stats);
	room = stats.pinned_limit_pages - stats.pinned_used_pages;
	(void)vm_commit_pin_unchecked(VM_COMMIT_PIN_KERNEL, (size_t)room);
	stub_token_hook = NULL;
}

/* A call of a window that begins while an attempt to start the books is reading the memory. */
static struct kern_hal_window_ticket interleave_ticket;
static int interleave_error;

static void
hook_begin_in_attempt(void)
{
	interleave_error = kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &interleave_ticket);
}

/* A call that begins before the books start pins only its record, and counts its tables only if the start may have read them. */
static void
test_x86_before_start(void)
{
	struct kern_hal_window_ticket ticket;

	/* (a) No attempt at all: the record is pinned and kept, the table is not, it is in the base of the start. */
	reset(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	CHECK(ticket.before_start == 1);
	CHECK(HALFIX() == 1);
	CHECK(ledger_inflight() == 2);
	stub_memory.page_table_count += 1;
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 1);
	CHECK(ledger_total() == 1);
	CHECK(ledger_inflight() == 0);

	/* The start that follows takes the table of the window into its base. */
	CHECK(vm_commit_init() == 0);
	CHECK(commit_window_tables_base == 1);
	check_quiet();

	/* (b) An attempt was reading when the call began (the generation is odd) and has failed since: its read may hold the table. */
	reset(200000);
	commit_init_generation = 1;
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	CHECK(ticket.generation_begin == 1);
	stub_memory.page_table_count += 1;
	commit_init_generation = 2;
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 1 + 1);

	/* (b2) The attempt is still reading when the call ends: the generation is odd and the same. */
	reset(200000);
	commit_init_generation = 1;
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	stub_memory.page_table_count += 1;
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 1 + 1);

	/* (b3) An attempt that began after the call read the generation and published before the call read whether the books started: the generation did not change, the books started. */
	reset(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	stub_memory.page_table_count += 1;
	atomic_store_release(&commit_initialized, 1U);
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 1 + 1);

	/*
	 * Interleave: the attempt has read the window books and is reading the
	 * memory (the generation is odd) when the call begins; the attempt
	 * publishes, and then the HAL makes the table and the call ends.  The
	 * attempt read no table of the call, and the memory it read does not
	 * hold it either, yet the call began after the books' read: the
	 * generation it saw was odd, so the call counts its table.
	 */
	reset(200000);
	stub_memstat_hook = hook_begin_in_attempt;
	CHECK(vm_commit_init() == 0);
	CHECK(interleave_error == 0);
	CHECK(interleave_ticket.before_start == 1);
	CHECK(interleave_ticket.generation_begin == 1);
	stub_memory.page_table_count += 1;
	kern_hal_window_end(&interleave_ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 1 + 1);
	CHECK(ledger_total() == 1);
	CHECK(commit_window_tables_base == 0);

	/* Interleave: an attempt that fails (the swap does not match) while the call is in progress still makes the call count its table. */
	reset(200000);
	commit_swap_seeded = 1;
	commit_stats.swap_pages = 5;
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	CHECK(vm_commit_init() == EAGAIN);
	CHECK(commit_window_tables_base == 0);
	stub_memory.page_table_count += 1;
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 1 + 1);

	/* (c) An attempt began and failed during the call (the generation changed). */
	reset(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	stub_memory.page_table_count += 1;
	commit_init_generation = 2;
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 1 + 1);

	/* (d) The books started during the call. */
	reset(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	stub_memory.page_table_count += 1;
	CHECK(vm_commit_init() == 0);
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 1 + 1);
	CHECK(commit_window_tables_base == 0);

	/* A call that overlapped but failed made no table and pins none. */
	reset(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	CHECK(vm_commit_init() == 0);
	kern_hal_window_end(&ticket, HAL_ERR_NOMEM, 0);
	CHECK(HALFIX() == 0);

	/* (e) The generation is odd at the start of the call and nothing else changes: still overlapped, though the end sees it even. */
	reset(200000);
	stub_token_hook = hook_set_odd;
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	stub_token_hook = NULL;
	CHECK(ticket.before_start == 1);
	stub_memory.page_table_count += 1;
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 1 + 1);

	/* (f) The books start between the read of the flag and the pin, and the limit is full: the pin of the record is refused and the call stops there. */
	reset(200000);
	stub_token_hook = hook_start_and_fill;
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == ENOMEM);
	CHECK(ticket.before_start == 1);
	CHECK(ledger_inflight() == 0);
	CHECK(phys_book.inflight == 0);
	CHECK(HALFIX() == 0);
	check_quiet();
}

#ifdef CONFIG_VM_COMMIT_VERIFY

/* The checks of a debug build compare the HAL's count of tables around a call that nothing else disturbed. */
static void
test_x86_verify(void)
{
	struct kern_hal_window_ticket a;
	struct kern_hal_window_ticket b;
	struct window_book *book;

	book = &window_books[KERN_HAL_WINDOW_DEVICE];

	/* A call that made what the books counted is compared and says nothing. */
	start_books(200000);
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_DEVICE + 0x1000, 1, 0) == 0);
	CHECK(book->calls == 1);
	CHECK(book->compared == 1);
	CHECK(log_tables == 0);

	/* A call that made more than the books counted is said, and then not again within a minute. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_DEVICE + 0x1000, 3, 0) == 0);
	CHECK(log_tables == 1);
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_DEVICE + 0x1000, 3, 0) == 0);
	CHECK(log_tables == 1);
	stub_ticks += 60000;
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_DEVICE + 0x1000, 3, 0) == 0);
	CHECK(log_tables == 2);
	CHECK(book->compared == 4);

	/* A call the HAL refused that left tables is counted and said; the books count no table for it. */
	start_books(200000);
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_ERR_NOMEM, 0, 2, 0) == 0);
	CHECK(book->failed == 1);
	CHECK(book->failed_compared == 1);
	CHECK(book->failed_left == 1);
	CHECK(log_left == 1);
	/* The two tables took two pages of memory, which the call did not give back either. */
	CHECK(book->failed_lost == 1);
	CHECK(log_lost == 1);
	CHECK(ledger_total() == 0);

	/* A call the HAL refused that kept memory it took is counted and said, whatever the tables did. */
	start_books(200000);
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_ERR_NOMEM, 0, 0, 5) == 0);
	CHECK(book->failed_compared == 1);
	CHECK(book->failed_left == 0);
	CHECK(book->failed_lost == 1);
	CHECK(log_lost == 1);

	/* A refused call that is clean says nothing. */
	start_books(200000);
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_ERR_NOMEM, 0, 0, 0) == 0);
	CHECK(book->failed_compared == 1);
	CHECK(book->failed_left == 0);
	CHECK(book->failed_lost == 0);
	CHECK(log_left == 0);
	CHECK(log_lost == 0);

	/* Two calls that overlap are not compared: the first one's word changed, the second's entry saw a call in progress. */
	start_books(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &a) == 0);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE, 0x1000, &b) == 0);
	kern_hal_window_end(&b, HAL_OK, X_FIRMWARE);
	kern_hal_window_end(&a, HAL_OK, X_DEVICE + 0x1000);
	CHECK(book->calls == 1);
	CHECK(book->compared == 0);
	CHECK(window_books[KERN_HAL_WINDOW_FIRMWARE].calls == 1);
	CHECK(window_books[KERN_HAL_WINDOW_FIRMWARE].compared == 0);

	/* A call that began and ended before another began is compared: it overlapped nothing. */
	start_books(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE, 0x1000, &b) == 0);
	kern_hal_window_end(&b, HAL_OK, X_FIRMWARE);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &a) == 0);
	kern_hal_window_end(&a, HAL_OK, X_DEVICE + 0x1000);
	CHECK(window_books[KERN_HAL_WINDOW_FIRMWARE].compared == 1);
	CHECK(book->compared == 1);

	/*
	 * A call that enters while another is in progress and leaves first
	 * sees the word it expects at its end (one call begun, one in
	 * progress more than at its entry) though the other call was there the
	 * whole time: only the count of calls in progress at its entry tells.
	 */
	start_books(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &a) == 0);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE, 0x1000, &b) == 0);
	kern_hal_window_end(&b, HAL_OK, X_FIRMWARE);
	CHECK(window_books[KERN_HAL_WINDOW_FIRMWARE].compared == 0);
	kern_hal_window_end(&a, HAL_OK, X_DEVICE + 0x1000);
	CHECK(book->compared == 0);

	/* A call that made more tables than it counted stops the kernel in a debug build. */
	start_books(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &a) == 0);
	a.pinned = 1;
	EXPECT_FATAL(kern_hal_window_end(&a, HAL_OK, X_DEVICE + 0x1000), "made more tables");
	CHECK(atomic_load_acquire(&window_books[KERN_HAL_WINDOW_DEVICE].lock) == 0U);

	/* The report of a window comes with the 1024th call. */
	start_books(200000);
	stub_ticks = 5;
	{
		unsigned index;

		for (index = 0; index < 1024; index++)
			CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_DEVICE + 0x1000, index == 0 ? 1 : 0, 0) == 0);
	}
	CHECK(log_calls == 1);
	CHECK(book->calls == 1024);
	CHECK(book->compared == 1024);
}

#endif /* CONFIG_VM_COMMIT_VERIFY */

#ifndef CONFIG_VM_COMMIT_VERIFY

/* A call that made more tables than it counted is counted by force when no checks are built. */
static void
test_x86_made_more(void)
{
	struct kern_hal_window_ticket ticket;

	start_books(200000);
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, &ticket) == 0);
	vm_commit_unpin(VM_COMMIT_PIN_HALFIX, 2);
	ticket.pinned = 1;
	kern_hal_window_end(&ticket, HAL_OK, X_DEVICE + 0x1000);
	CHECK(HALFIX() == 2);
	check_quiet();
}

#endif

/* The audit allows the tables of the windows apart from the high-water mark of the tables the HAL fixes. */
static void
test_x86_audit(void)
{
	start_books(200000);
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x1000, HAL_OK, X_DEVICE + 0x1000, 1, 0) == 0);
	CHECK(call(KERN_HAL_WINDOW_FIRMWARE, X_FIRMWARE, 0x1000, HAL_OK, X_FIRMWARE, 1, 0) == 0);
	CHECK(commit_halfix_tables == 0);
	stub_ticks += 1;
	vm_commit_audit();
	CHECK(log_audit == 0);
	CHECK(commit_halfix_tables == 0);

	/* A third table that nobody counted is a difference. */
	stub_memory.page_table_count += 1;
	vm_commit_audit();
	CHECK(log_audit == 1);
}

#endif /* x86_64 */

#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_ARM64

#define A_DIRECT	0xffff000000000000ULL
#define A_UNCACHED	(0xffff000000000000ULL + (1ULL << 39))
#define GIB		0x40000000ULL

/* The device window of arm64: the address is the direct-map alias, one table for each gigabyte, no record. */
static void
test_arm64_device(void)
{
	start_books(200000);

	/* Physical 256 MiB, 2 MiB long: key 0, one table. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, A_DIRECT + 0x10000000ULL, 0x200000, HAL_OK, A_DIRECT + 0x10000000ULL, 1, 0) == 0);
	CHECK(HALFIX() == 1);
	CHECK(ledger_total() == 1);

	/* The same gigabyte again: nothing to count. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, A_DIRECT + 0x20000000ULL, 0x200000, HAL_OK, A_DIRECT + 0x20000000ULL, 0, 0) == 0);
	CHECK(HALFIX() == 1);

	/* A view over a gigabyte boundary: keys 1 and 2, two tables. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, A_DIRECT + 2 * GIB - 0x1000, 0x2000, HAL_OK, A_DIRECT + 2 * GIB - 0x1000, 2, 0) == 0);
	CHECK(HALFIX() == 3);
	CHECK(ledger_total() == 3);

	/*
	 * A view that starts inside a page and ends at the end of a gigabyte: the
	 * kernel counts it from the page it starts in, and the HAL answers with
	 * the address inside that page.  Only the gigabyte it ends in is marked.
	 */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, A_DIRECT + 8 * GIB - 0x1000, 0x1000, HAL_OK, A_DIRECT + 8 * GIB - 0x800, 1, 0) == 0);
	CHECK(HALFIX() == 4);
	CHECK(ledger_total() == 4);

	/* The next gigabyte was not marked by it: its table is counted when it is made. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, A_DIRECT + 8 * GIB, 0x1000, HAL_OK, A_DIRECT + 8 * GIB, 1, 0) == 0);
	CHECK(HALFIX() == 5);
	CHECK(ledger_total() == 5);

	/* The framebuffer window the HAL gives to the console is not the direct-map alias: nothing is marked. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, A_DIRECT + 5 * GIB, 0x200000, HAL_OK, A_DIRECT + 0x7000000000ULL, 0, 0) == 0);
	CHECK(HALFIX() == 5);
	CHECK(ledger_total() == 5);

	/* A later map of that gigabyte counts its table: it was never marked. */
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE, A_DIRECT + 5 * GIB, 0x200000, &(struct kern_hal_window_ticket){ 0 }) == 0);
	CHECK(ledger_inflight() == 1);
	CHECK(HALFIX() == 6);
}

/* The uncached window of arm64: three levels, bounded by the length and by the keys not yet made. */
static void
test_arm64_uncached(void)
{
	unsigned index;
	struct kern_hal_window_ticket ticket;

	start_books(200000);

	/* 64 KiB: 2 at 2 MiB (ceil 1, +1), 2 at 1 GiB, 2 at 512 GiB but the window has 1 key there: 5 in all. */
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_UNCACHED, 0, 0x10000, &ticket) == 0);
	CHECK(HALFIX() == 5);
	CHECK(ledger_inflight() == 5);
	stub_memory.page_table_count += 3;
	kern_hal_window_end(&ticket, HAL_OK, A_UNCACHED + 0x1000);
	CHECK(HALFIX() == 3);
	CHECK(ledger_total() == 3);

	/* The next call: key 0 of each level is marked, so 2 + 2 + 0 = 4 are counted, none made. */
	CHECK(kern_hal_window_begin(KERN_HAL_WINDOW_UNCACHED, 0, 0x10000, &ticket) == 0);
	CHECK(ledger_inflight() == 4);
	kern_hal_window_end(&ticket, HAL_OK, A_UNCACHED + 0x11000);
	CHECK(HALFIX() == 3);

	/* A view in the window's second 2 MiB: one new table. */
	CHECK(call(KERN_HAL_WINDOW_UNCACHED, 0, 0x1000, HAL_OK, A_UNCACHED + 0x200000, 1, 0) == 0);
	CHECK(HALFIX() == 4);

	/* A view the HAL put outside the window marks nothing. */
	CHECK(call(KERN_HAL_WINDOW_UNCACHED, 0, 0x1000, HAL_OK, A_DIRECT, 0, 0) == 0);
	CHECK(HALFIX() == 4);
	check_failed_statuses(KERN_HAL_WINDOW_UNCACHED, 0, 0x1000, A_UNCACHED + 0x800000);

	/* A bump sequence of 10000 views, each in a 2 MiB block of its own: 10000 tables at 2 MiB, 20 at 1 GiB (512 blocks each) and the one at 512 GiB. */
	start_books(200000);
	for (index = 0; index < 10000; index++) {
		unsigned made;

		made = 1;
		if (index % 512U == 0U)
			made++;
		if (index == 0)
			made++;
		CHECK(call(KERN_HAL_WINDOW_UNCACHED, 0, 0x1000, HAL_OK, A_UNCACHED + (uint64_t)index * 0x200000ULL, made, 0) == 0);
	}
	CHECK(ledger_total() == 10000 + 20 + 1);
	CHECK(HALFIX() == 10000 + 20 + 1);
	check_quiet();
}

#endif /* arm64 */

#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_RISCV64

#define R_UNCACHED	0xffffffe000000000ULL

/* The windows of riscv64: the device window makes no table, the alias window makes one for each 2 MiB. */
static void
test_riscv64(void)
{
	start_books(200000);

	/* The device window counts nothing. */
	CHECK(call(KERN_HAL_WINDOW_DEVICE, 0, 0x100000, HAL_OK, R_UNCACHED, 0, 0) == 0);
	CHECK(HALFIX() == 0);
	CHECK(ledger_total() == 0);

	/* A page of the alias: 2 tables are counted (ceil + 1), one is made. */
	CHECK(call(KERN_HAL_WINDOW_UNCACHED, 0, 0x1000, HAL_OK, R_UNCACHED + 0x1000, 1, 0) == 0);
	CHECK(HALFIX() == 1);
	CHECK(ledger_total() == 1);

	/* The same 2 MiB again: none. */
	CHECK(call(KERN_HAL_WINDOW_UNCACHED, 0, 0x1000, HAL_OK, R_UNCACHED + 0x2000, 0, 0) == 0);
	CHECK(HALFIX() == 1);
	check_failed_statuses(KERN_HAL_WINDOW_UNCACHED, 0, 0x1000, R_UNCACHED + 0x400000);
	check_quiet();
}

#endif

#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_OTHER

/* A machine whose windows have no shape: every claim is given back at the end of its call. */
static void
test_other(void)
{
	struct kern_hal_window_ticket ticket;
	unsigned index;

	start_books(200000);

	/* A page: 2 + 1 + 1 tables for the three levels and the record, 5 pins in all while the call is open. */
	CHECK(kern_hal_window_begin(0, 0, 0x1000, &ticket) == 0);
	CHECK(HALFIX() == 5);
	kern_hal_window_end(&ticket, HAL_OK, 0x1000);
	CHECK(HALFIX() == 0);

	/* Ten thousand maps and unmaps leave the pins where they were, whatever the status. */
	for (index = 0; index < 10000; index++) {
		CHECK(call(0, 0, 0x1000, (index % 2) == 0 ? HAL_OK : HAL_ERR_NOMEM, 0x1000, 0, 0) == 0);
		kern_hal_window_unmapped(0, 0x1000, HAL_OK);
	}
	CHECK(HALFIX() == 0);
	CHECK(ledger_total() == 0);
	check_quiet();
}

#endif

int
main(void)
{
#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_X86_64
	test_x86_device();
	test_x86_firmware();
	test_x86_token();
	test_x86_floors();
	test_x86_before_start();
#ifdef CONFIG_VM_COMMIT_VERIFY
	test_x86_verify();
#else
	test_x86_made_more();
#endif
	test_x86_audit();
#endif
#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_ARM64
	test_arm64_device();
	test_arm64_uncached();
#endif
#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_RISCV64
	test_riscv64();
#endif
#if KERN_HAL_WINDOW_ARCH == KERN_HAL_WINDOW_ARCH_OTHER
	test_other();
#endif

	printf("%u programming errors stopped the kernel as expected\n", fatal_count);
	printf("hal-window-host-test: PASS\n");
	return 0;
}
