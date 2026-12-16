/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The books of the page tables the HAL makes for the kernel's windows.
 *
 * The HAL makes the tables of a window (device memory, the memory of the
 * firmware's runtime services, uncached views of RAM) when a view first
 * needs them and keeps them for the life of the kernel.  Seen from outside,
 * a table is a key: the level it belongs to and the part of the window it
 * covers.  Each window has a bitmap of the keys that have a table, a count
 * of them, and a count of the tables that the calls in progress may be
 * making.  include/kern/hal-window.h gives the shape of each window.
 *
 * A call is made in three parts.  kern_hal_window_begin() works out how
 * many tables the call may make, counts them as pinned memory of the HAL and
 * claims the physical memory.  The caller then calls the HAL.
 * kern_hal_window_end() settles the claim, marks the keys the view covers
 * when the HAL succeeded, keeps what stays pinned and gives back the rest.
 * A call the HAL refuses leaves no table, so a call that fails marks
 * nothing and gives everything back.
 *
 * A build with the commit checks (CONFIG_VM_COMMIT_VERIFY) also compares the
 * HAL's own count of its tables around each call with what the books say
 * the call made, and logs a difference; see window_verify_enter().
 */

#include "kern/hal-window.h"
#include "kern/atomic.h"
#include "kern/clock.h"
#include "kern/klog.h"
#include "kern/sched.h"
#include "kern/vm-commit.h"
#include "kern/vm-phys.h"
#include <hal/hal.h>
#include <kern/kcrt.h>
#include <uapi/errno.h>
#include <stdint.h>

/* The words of a bitmap of that many keys; a level that has none still keeps one so that the array exists. */
#define WINDOW_WORDS(keys)	((keys) == 0U ? 1U : (((keys) + 63U) / 64U))

/*
 * Whether this machine keeps no books of the windows' tables (a machine
 * whose windows have no shape).  A call claims what it may take and gives
 * all of it back at its end.
 */
#ifdef KERN_HAL_WINDOW_UNTRACKED
#define WINDOW_UNTRACKED	1
#else
#define WINDOW_UNTRACKED	0
#endif

/* The size of the page a window's address is aligned down to. */
#define WINDOW_PAGE_SIZE	4096ULL

/* The log of a difference the checks find is written at most once in this many milliseconds. */
#define WINDOW_VERIFY_LOG_INTERVAL_MS	60000ULL

/* Every this many calls of a window the checks of a debug build say how many calls they saw. */
#define WINDOW_VERIFY_REPORT_CALLS	1024ULL

/* The word of the checks: the calls in progress in the low 32 bits, the calls begun in the high 32. */
#define WINDOW_VERIFY_GEN_ONE		(1ULL << 32)
#define WINDOW_VERIFY_ACTIVE_MASK	(WINDOW_VERIFY_GEN_ONE - 1ULL)

/*
 * The shape of one window as the books use it.
 *
 * The tables are keys, a table of a level for each 2^shift bytes of the
 * window.  A window whose address the caller knows before the call (known)
 * is counted exactly by the keys the view covers that are not marked; one
 * whose address the HAL chooses is bounded by the keys the view's length may
 * touch and the keys that are not marked.
 */
struct window_shape {
	uint64_t base;
	uint64_t span;
	unsigned levels;
	unsigned shift[KERN_HAL_WINDOW_LEVELS_MAX];
	uint64_t keys[KERN_HAL_WINDOW_LEVELS_MAX];
	uint64_t *bitmap[KERN_HAL_WINDOW_LEVELS_MAX];
	unsigned record_pages;
	int known;
};

/*
 * The books of one window.
 *
 * The lock guards every field.  total is the number of keys marked and
 * inflight is the number of tables the calls in progress may make; marked is
 * the number of keys marked in each level.  The counts below them belong to
 * the checks of a debug build.
 */
struct window_book {
	atomic_uint_t lock;
	uint64_t total;
	uint64_t inflight;
	uint64_t marked[KERN_HAL_WINDOW_LEVELS_MAX];
	uint64_t calls;
	uint64_t compared;
	uint64_t failed;
	uint64_t failed_compared;
	uint64_t failed_left;
	uint64_t failed_lost;
};

#ifdef CONFIG_VM_COMMIT_VERIFY
/*
 * What the checks of one call decided to log, which is decided under the
 * lock of the window and said after it is released.
 */
struct window_verify_report {
	int tables;
	int left;
	int lost;
	int calls;
	int64_t difference;
	uint64_t call_count;
	uint64_t compared_count;
	uint64_t failed_count;
	uint64_t failed_compared_count;
	uint64_t failed_left_count;
	uint64_t failed_lost_count;
};
#endif

/*
 * The bitmaps of the keys that have a table, one for each level of each
 * window, in static storage so that the books work from the first moment of
 * the boot and cannot fail to allocate.  A bit is set once and never cleared,
 * because the HAL never gives a table back.
 */
static uint64_t window_bits_device0[WINDOW_WORDS(KERN_HAL_WINDOW_DEVICE_KEYS0)];
static uint64_t window_bits_device1[WINDOW_WORDS(KERN_HAL_WINDOW_DEVICE_KEYS1)];
static uint64_t window_bits_device2[WINDOW_WORDS(KERN_HAL_WINDOW_DEVICE_KEYS2)];
static uint64_t window_bits_firmware0[WINDOW_WORDS(KERN_HAL_WINDOW_FIRMWARE_KEYS0)];
static uint64_t window_bits_firmware1[WINDOW_WORDS(KERN_HAL_WINDOW_FIRMWARE_KEYS1)];
static uint64_t window_bits_firmware2[WINDOW_WORDS(KERN_HAL_WINDOW_FIRMWARE_KEYS2)];
static uint64_t window_bits_uncached0[WINDOW_WORDS(KERN_HAL_WINDOW_UNCACHED_KEYS0)];
static uint64_t window_bits_uncached1[WINDOW_WORDS(KERN_HAL_WINDOW_UNCACHED_KEYS1)];
static uint64_t window_bits_uncached2[WINDOW_WORDS(KERN_HAL_WINDOW_UNCACHED_KEYS2)];

/* The shape of each window on this machine, from include/kern/hal-window.h. */
static const struct window_shape window_shapes[KERN_HAL_WINDOW_COUNT] = {
	{
		KERN_HAL_WINDOW_DEVICE_BASE,
		KERN_HAL_WINDOW_DEVICE_SPAN,
		KERN_HAL_WINDOW_DEVICE_LEVELS,
		{ KERN_HAL_WINDOW_DEVICE_SHIFT0, KERN_HAL_WINDOW_DEVICE_SHIFT1, KERN_HAL_WINDOW_DEVICE_SHIFT2 },
		{ KERN_HAL_WINDOW_DEVICE_KEYS0, KERN_HAL_WINDOW_DEVICE_KEYS1, KERN_HAL_WINDOW_DEVICE_KEYS2 },
		{ window_bits_device0, window_bits_device1, window_bits_device2 },
		KERN_HAL_WINDOW_DEVICE_RECORD_PAGES,
		KERN_HAL_WINDOW_DEVICE_KNOWN
	},
	{
		KERN_HAL_WINDOW_FIRMWARE_BASE,
		KERN_HAL_WINDOW_FIRMWARE_SPAN,
		KERN_HAL_WINDOW_FIRMWARE_LEVELS,
		{ KERN_HAL_WINDOW_FIRMWARE_SHIFT0, KERN_HAL_WINDOW_FIRMWARE_SHIFT1, KERN_HAL_WINDOW_FIRMWARE_SHIFT2 },
		{ KERN_HAL_WINDOW_FIRMWARE_KEYS0, KERN_HAL_WINDOW_FIRMWARE_KEYS1, KERN_HAL_WINDOW_FIRMWARE_KEYS2 },
		{ window_bits_firmware0, window_bits_firmware1, window_bits_firmware2 },
		KERN_HAL_WINDOW_FIRMWARE_RECORD_PAGES,
		KERN_HAL_WINDOW_FIRMWARE_KNOWN
	},
	{
		KERN_HAL_WINDOW_UNCACHED_BASE,
		KERN_HAL_WINDOW_UNCACHED_SPAN,
		KERN_HAL_WINDOW_UNCACHED_LEVELS,
		{ KERN_HAL_WINDOW_UNCACHED_SHIFT0, KERN_HAL_WINDOW_UNCACHED_SHIFT1, KERN_HAL_WINDOW_UNCACHED_SHIFT2 },
		{ KERN_HAL_WINDOW_UNCACHED_KEYS0, KERN_HAL_WINDOW_UNCACHED_KEYS1, KERN_HAL_WINDOW_UNCACHED_KEYS2 },
		{ window_bits_uncached0, window_bits_uncached1, window_bits_uncached2 },
		KERN_HAL_WINDOW_UNCACHED_RECORD_PAGES,
		KERN_HAL_WINDOW_UNCACHED_KNOWN
	}
};

/* The books of each window; the lock of one is a leaf, so no window's books are held with another's or with the commit books. */
static struct window_book window_books[KERN_HAL_WINDOW_COUNT];

#ifdef CONFIG_VM_COMMIT_VERIFY
/*
 * The word that tells a call of the checks whether another call of any
 * window was in progress while it looked.  Every call adds one to the
 * calls in progress and one to the calls begun when it enters, and takes
 * the first away when it leaves, so the word equals what the call saw at its
 * entry plus one begun call and one in progress exactly when nothing else
 * entered or left.  See window_verify_leave().
 */
static uint64_t window_verify_word;

/*
 * When each kind of difference was last logged, and whether it ever was.
 * They only limit the rate of the log, so they are read and written
 * without a lock; a race writes one line more.
 */
static uint64_t window_verify_log_ms[3];
static int window_verify_logged[3];

/* The names of the windows in the log. */
static const char *const window_names[KERN_HAL_WINDOW_COUNT] = {
	"device",
	"firmware",
	"uncached"
};
#endif

static const struct window_shape *window_shape(int window);
static bool window_lock_enter(struct window_book *book);
static void window_lock_leave(struct window_book *book, bool enabled);
static int window_key_range(const struct window_shape *shape, unsigned level, uint64_t start, uint64_t length, uint64_t *first, uint64_t *last);
static uint64_t window_known_tables(const struct window_shape *shape, uint64_t address, uint64_t length);
static uint64_t window_bounded_tables(const struct window_shape *shape, const struct window_book *book, uint64_t length);
static uint64_t window_mark_range(const struct window_shape *shape, struct window_book *book, uint64_t start, uint64_t length);
static int window_caller_has_io_token(void);
static void window_count_overlap(const struct kern_hal_window_ticket *ticket, uint64_t made);
#ifdef CONFIG_VM_COMMIT_VERIFY
static void window_verify_enter(struct kern_hal_window_ticket *ticket);
static void window_verify_leave(struct kern_hal_window_ticket *ticket, uint64_t *tables_after, uint64_t *free_after, int *compared);
static int window_verify_may_log(int kind, uint64_t now);
static void window_verify_count(const struct kern_hal_window_ticket *ticket, struct window_book *book, int hal_status, uint64_t made, int compared, uint64_t tables_after, uint64_t free_after, uint64_t now, struct window_verify_report *report);
static void window_verify_log(const struct kern_hal_window_ticket *ticket, uint64_t made, uint64_t free_after, const struct window_verify_report *report);
#endif

/*
 * Counts the tables a call of a window function may make and claims the
 * memory for them.
 */
int
kern_hal_window_begin(
	int window,
	uint64_t address,
	uint64_t length,
	struct kern_hal_window_ticket *ticket)
{
	const struct window_shape *shape;
	struct window_book *book;
	enum vm_phys_floor floor;
	uint64_t tables;
	uint64_t records;
	bool enabled;
	int error;

	enabled = false;
	shape = window_shape(window);
	book = &window_books[window];

	/* Starts the ticket from nothing, so that no field of an earlier call is left. */
	kern_memset(ticket, 0, sizeof(*ticket));
	ticket->window = window;
	ticket->address = address;
	ticket->length = length;

	/*
	 * Reads the generation of the attempts to start the books before it
	 * asks whether they started: an attempt that begins between the two
	 * reads is then seen by the check at the end, whichever way it went.
	 */
	ticket->generation_begin = vm_commit_init_generation();
	ticket->before_start = !vm_commit_initialized();

	/* Asks whether the caller holds an I/O token, which must not be refused for want of the books. */
	ticket->io = window_caller_has_io_token();

	/* Works out the tables the call may make, and the record of the view it may keep. */
	records = shape->record_pages;
	if (WINDOW_UNTRACKED) {
		/*
		 * A machine whose windows have no shape claims the tables of
		 * all three levels for the length of the view, and a record, and
		 * gives them all back at the end.
		 */
		tables = (length >> KERN_HAL_WINDOW_SHIFT_2M) + 1ULL;
		if ((length & ((1ULL << KERN_HAL_WINDOW_SHIFT_2M) - 1ULL)) != 0ULL)
			tables++;
		tables += (length >> KERN_HAL_WINDOW_SHIFT_1G) + 1ULL;
		tables += (length >> KERN_HAL_WINDOW_SHIFT_512G) + 1ULL;
		records = 1ULL;
	} else {
		enabled = window_lock_enter(book);
		if (shape->known)
			tables = window_known_tables(shape, address, length);
		else
			tables = window_bounded_tables(shape, book, length);
		window_lock_leave(book, enabled);
	}
	ticket->tables = tables;
	ticket->records = records;

	/*
	 * Counts the memory as pinned memory of the HAL.  Before the books
	 * start only the record is counted: the tables the HAL made before
	 * the start are outside the memory the books were started with.  A
	 * call that holds an I/O token is counted without a refusal, because
	 * it must go on.
	 */
	if (ticket->before_start) {
		error = vm_commit_pin(VM_COMMIT_PIN_HALFIX, (size_t)records);
		if (error != 0)
			return ENOMEM;
		ticket->pinned = records;
	} else if (ticket->io) {
		ticket->over = vm_commit_pin_unchecked(VM_COMMIT_PIN_HALFIX, (size_t)(tables + records));
		ticket->pinned = tables + records;
	} else {
		error = vm_commit_pin(VM_COMMIT_PIN_HALFIX, (size_t)(tables + records));
		if (error != 0)
			return ENOMEM;
		ticket->pinned = tables + records;
	}

	/* Claims the physical memory; a call that holds an I/O token goes down to nothing. */
	floor = VM_PHYS_FLOOR_KERNEL;
	if (ticket->io)
		floor = VM_PHYS_FLOOR_TOKEN;
	error = vm_phys_take((size_t)(tables + records), floor);
	if (error != 0) {
		vm_commit_unpin(VM_COMMIT_PIN_HALFIX, (size_t)ticket->pinned);
		ticket->pinned = 0;
		return ENOMEM;
	}

	/* Tells the audit that the HAL may be making these tables now. */
	if (!WINDOW_UNTRACKED) {
		enabled = window_lock_enter(book);
		book->inflight += tables;
		window_lock_leave(book, enabled);
	}

#ifdef CONFIG_VM_COMMIT_VERIFY
	/* Takes the first reading of the checks as late as it can be, just before the HAL is called. */
	if (!WINDOW_UNTRACKED)
		window_verify_enter(ticket);
#endif

	/* Succeeded: the caller may call the HAL. */
	return 0;
}

/*
 * Ends a call of a window function.
 */
void
kern_hal_window_end(
	struct kern_hal_window_ticket *ticket,
	int hal_status,
	uint64_t address)
{
	const struct window_shape *shape;
	struct window_book *book;
	uint64_t made;
	uint64_t kept_records;
	uint64_t kept;
	uint64_t start;
	bool enabled;
#ifdef CONFIG_VM_COMMIT_VERIFY
	struct window_verify_report report;
	uint64_t tables_after;
	uint64_t free_after;
	uint64_t now;
	int compared;
#endif

	shape = window_shape(ticket->window);
	book = &window_books[ticket->window];
	made = 0;
	kept_records = 0;

#ifdef CONFIG_VM_COMMIT_VERIFY
	/* Takes the second reading of the checks as early as it can be, just after the HAL was called. */
	tables_after = 0;
	free_after = 0;
	compared = 0;
	window_verify_leave(ticket, &tables_after, &free_after, &compared);
	now = kern_ticks_to_ms(sched_ticks());
#endif

	/* Ends the claim: the HAL took what it took, which is no more than was claimed, whether or not it succeeded. */
	vm_phys_settle((size_t)(ticket->tables + ticket->records));

	/* Gives back everything the call counted when the machine keeps no books. */
	if (WINDOW_UNTRACKED) {
		if (ticket->pinned != 0U)
			vm_commit_unpin(VM_COMMIT_PIN_HALFIX, (size_t)ticket->pinned);
		return;
	}

	/*
	 * Marks the keys the view covers when the HAL succeeded, and tells the
	 * audit the call is no longer making tables.  A call the HAL refused
	 * made no table (the HAL takes them all or none), so it marks nothing,
	 * whatever the status was.
	 */
	enabled = window_lock_enter(book);
	book->inflight -= ticket->tables;
	if (hal_status == HAL_OK) {
		if (shape->known) {
			/* A view of a window whose address is known is counted where it was asked for, if the HAL put it there (from the page the view begins in). */
			if (address - (address % WINDOW_PAGE_SIZE) == ticket->address - (ticket->address % WINDOW_PAGE_SIZE))
				made = window_mark_range(shape, book, ticket->address, ticket->length);
		} else if (address >= shape->base && address - shape->base < shape->span) {
			/* A view of the other windows is counted where the HAL put it, from the page it begins in. */
			start = address - (address % WINDOW_PAGE_SIZE);
			made = window_mark_range(shape, book, start, ticket->length);
			kept_records = shape->record_pages;
		}
	}
#ifdef CONFIG_VM_COMMIT_VERIFY
	/* Counts the call for the checks and decides what they log. */
	window_verify_count(ticket, book, hal_status, made, compared, tables_after, free_after, now, &report);
#endif
	window_lock_leave(book, enabled);

#ifdef CONFIG_VM_COMMIT_VERIFY
	/* Says what the checks found, outside the lock. */
	window_verify_log(ticket, made, free_after, &report);
#endif

	/*
	 * A call that began before the books started took no pins for its
	 * tables.  If an attempt to start the books read the window books or
	 * the memory while the call was in progress, its tables may be in
	 * the memory the books were started with, so they are counted now.
	 */
	if (ticket->before_start)
		window_count_overlap(ticket, made);

	/* Works out what stays pinned: the record of a view that was kept and, after the start, the tables the call made. */
	if (ticket->before_start)
		kept = kept_records;
	else
		kept = made + kept_records;

	/*
	 * Keeps what stays and gives back the rest.  A call that made more
	 * than it counted has a window shape that does not match the HAL; a
	 * debug build stops, any other counts the difference by force.
	 */
	if (ticket->pinned < kept) {
#ifdef CONFIG_VM_COMMIT_VERIFY
		HAL_FATAL("VM window made more tables than it counted");
#else
		vm_commit_pin_forced(VM_COMMIT_PIN_HALFIX, (size_t)(kept - ticket->pinned));
		return;
#endif
	}

	/* Gives back the pages that stay no longer, and notes the ones that stay above the limit. */
	if (ticket->pinned > kept)
		vm_commit_unpin(VM_COMMIT_PIN_HALFIX, (size_t)(ticket->pinned - kept));
	if (ticket->over && kept != 0U)
		vm_commit_forced_note();
}

/*
 * Ends the use of a view of a window.
 */
void
kern_hal_window_unmapped(
	int window,
	uint64_t address,
	int hal_status)
{
	const struct window_shape *shape;

	shape = window_shape(window);

	/* A window that keeps no record of a view has nothing to give back. */
	if (shape->record_pages == 0U)
		return;

	/* A view the HAL refused to remove is still there. */
	if (hal_status != HAL_OK)
		return;

	/* A view outside the window (a fixed one the HAL answers for again and again) kept no record. */
	if (address < shape->base || address - shape->base >= shape->span)
		return;

	/* Gives back the record of the view; the tables stay. */
	vm_commit_unpin(VM_COMMIT_PIN_HALFIX, (size_t)shape->record_pages);
}

/*
 * Reads the tables of all windows.
 */
void
kern_hal_window_tables(
	uint64_t *total,
	uint64_t *inflight)
{
	struct window_book *book;
	uint64_t sum_total;
	uint64_t sum_inflight;
	bool enabled;
	int window;

	/* Adds the books of the windows one at a time, each under its own lock. */
	sum_total = 0;
	sum_inflight = 0;
	for (window = 0; window < (int)KERN_HAL_WINDOW_COUNT; window++) {
		book = &window_books[window];
		enabled = window_lock_enter(book);
		sum_total += book->total;
		sum_inflight += book->inflight;
		window_lock_leave(book, enabled);
	}

	/* Hands the sums back. */
	*total = sum_total;
	*inflight = sum_inflight;
}

/*
 * Finds the shape of a window; a window that does not exist is a mistake.
 */
static const struct window_shape *
window_shape(
	int window)
{
	/* Stops on a window the table does not have. */
	if (window < 0 || window >= (int)KERN_HAL_WINDOW_COUNT)
		HAL_FATAL("invalid HAL window");

	/* Succeeded: the shape of the window. */
	return &window_shapes[window];
}

/* Takes the lock of one window's books with interrupts off; reports whether they were on. */
static bool
window_lock_enter(
	struct window_book *book)
{
	bool enabled;

	enabled = hal_irq_disable();

	/* Spins for the lock. */
	while (!atomic_try_acquire_zero(&book->lock))
		hal_compiler_barrier();

	/* Reports the interrupt state to restore. */
	return enabled;
}

/* Releases the lock of one window's books and restores the interrupt state. */
static void
window_lock_leave(
	struct window_book *book,
	bool enabled)
{
	atomic_store_release(&book->lock, 0U);

	/* Turns interrupts on only when they were on before. */
	if (enabled)
		hal_irq_enable();
}

/*
 * Finds the keys of one level that a range of the window covers.
 *
 * Returns 1 with the first and last key, or 0 when the range touches none
 * (it begins outside the window or the level has no keys it reaches).  A
 * range that runs past the last key is cut there.
 */
static int
window_key_range(
	const struct window_shape *shape,
	unsigned level,
	uint64_t start,
	uint64_t length,
	uint64_t *first,
	uint64_t *last)
{
	uint64_t offset;
	uint64_t end_offset;

	/* A range outside the window covers no key. */
	if (length == 0ULL || start < shape->base || start - shape->base >= shape->span)
		return 0;

	/* Works out the keys from the offsets of the first and of the last byte. */
	offset = start - shape->base;
	if (length - 1ULL > UINT64_MAX - offset)
		end_offset = UINT64_MAX;
	else
		end_offset = offset + (length - 1ULL);
	*first = offset >> shape->shift[level];
	*last = end_offset >> shape->shift[level];

	/* A level whose keys the range begins beyond covers none. */
	if (*first >= shape->keys[level])
		return 0;

	/* Cuts the range at the last key of the level. */
	if (*last >= shape->keys[level])
		*last = shape->keys[level] - 1ULL;

	/* Succeeded: the keys of the range. */
	return 1;
}

/*
 * Counts the tables a view of a window whose address is known may make: the
 * keys of its range that are not marked.  The lock is held.
 */
static uint64_t
window_known_tables(
	const struct window_shape *shape,
	uint64_t address,
	uint64_t length)
{
	uint64_t first;
	uint64_t last;
	uint64_t key;
	uint64_t count;
	unsigned level;
	int any;

	/* Counts the keys of every level that the range covers and that have no table yet. */
	count = 0;
	for (level = 0; level < shape->levels; level++) {
		any = window_key_range(shape, level, address, length, &first, &last);
		if (!any)
			continue;
		for (key = first; key <= last; key++) {
			if ((shape->bitmap[level][key / 64U] & (1ULL << (key % 64U))) == 0ULL)
				count++;
		}
	}

	/* Succeeded: the tables the view may make. */
	return count;
}

/*
 * Counts the tables a view of a window whose address the HAL chooses may
 * make: at each level, one more than the keys its length spans, but no
 * more than the keys that are not marked.  The lock is held.
 */
static uint64_t
window_bounded_tables(
	const struct window_shape *shape,
	const struct window_book *book,
	uint64_t length)
{
	uint64_t spans;
	uint64_t room;
	uint64_t count;
	uint64_t unit;
	unsigned level;

	/* Counts what each level may take. */
	count = 0;
	for (level = 0; level < shape->levels; level++) {
		unit = 1ULL << shape->shift[level];
		spans = length / unit;
		if ((length % unit) != 0ULL)
			spans++;
		spans++;
		room = shape->keys[level] - book->marked[level];
		if (spans < room)
			count += spans;
		else
			count += room;
	}

	/* Succeeded: the tables the view may make. */
	return count;
}

/*
 * Marks the keys a view covers that were not marked, and returns how many.
 * The lock is held.
 */
static uint64_t
window_mark_range(
	const struct window_shape *shape,
	struct window_book *book,
	uint64_t start,
	uint64_t length)
{
	uint64_t first;
	uint64_t last;
	uint64_t key;
	uint64_t count;
	unsigned level;
	int any;

	/* Marks the keys of every level that the range covers and that were not marked. */
	count = 0;
	for (level = 0; level < shape->levels; level++) {
		any = window_key_range(shape, level, start, length, &first, &last);
		if (!any)
			continue;
		for (key = first; key <= last; key++) {
			if ((shape->bitmap[level][key / 64U] & (1ULL << (key % 64U))) != 0ULL)
				continue;

			/*
			 * A key marked stays marked: the HAL never gives a table
			 * back, so a key that has a table has it for good.
			 */
			shape->bitmap[level][key / 64U] |= 1ULL << (key % 64U);
			book->marked[level]++;
			book->total++;
			count++;
		}
	}

	/* Succeeded: the tables the call is counted to have made. */
	return count;
}

/*
 * Counts the tables of a call that began before the books started, when an
 * attempt to start them may have read the tables while the call was in
 * progress.
 */
static void
window_count_overlap(
	const struct kern_hal_window_ticket *ticket,
	uint64_t made)
{
	uint64_t generation_end;
	int initialized;
	int overlapped;
	int error;

	/* Orders the call's marks before the look at the generation. */
	hal_mb();

	/* Reads the generation and whether the books started, in the order that lets each guard the other. */
	generation_end = vm_commit_init_generation();
	initialized = vm_commit_initialized();

	/*
	 * An attempt was reading when the call began (odd), began or ended since
	 * (changed), or the books have started.
	 */
	overlapped = 0;
	if ((ticket->generation_begin & 1U) != 0U)
		overlapped = 1;
	else if (generation_end != ticket->generation_begin)
		overlapped = 1;
	else if (initialized)
		overlapped = 1;

	/* A call the attempt did not read has its tables in the base already. */
	if (!overlapped || made == 0U)
		return;

	/* Counts the tables the call made, by force if the limit is already passed. */
	error = vm_commit_pin(VM_COMMIT_PIN_HALFIX, (size_t)made);
	if (error != 0)
		vm_commit_pin_forced(VM_COMMIT_PIN_HALFIX, (size_t)made);
}

#ifndef KERN_HAL_WINDOW_HOST_TEST
/*
 * Tells whether the calling thread holds an I/O token.
 *
 * No thread holds one yet; the answer changes when the tokens exist.
 */
static int
window_caller_has_io_token(
	void)
{
	/* Succeeded: no I/O token is held. */
	return 0;
}
#endif

#ifdef CONFIG_VM_COMMIT_VERIFY
/*
 * Takes the first reading of the checks, just before the HAL is called.
 *
 * The checks compare the HAL's count of its page tables before and after
 * the call with what the books say the call made.  The count moves for
 * reasons that are not this call's (another window's call, a user's page
 * tables), so a call is compared only when nothing else of the windows
 * entered or left while it looked.  That is told by one word: its low half
 * counts the calls in progress and its high half the calls begun.
 * hal_mb() orders the entry before the reading and the reading before the
 * leave, because the count of the HAL is not ordered with the word.
 */
static void
window_verify_enter(
	struct kern_hal_window_ticket *ticket)
{
	struct hal_memstat memory;

	/* Enters: one more call in progress, one more begun. */
	ticket->verify_word = atomic_u64_fetch_add_relaxed(&window_verify_word,
	    WINDOW_VERIFY_GEN_ONE + 1ULL);

	/* Orders the entry before the reading. */
	hal_mb();

	/* Reads the HAL's count of its tables and its free memory. */
	hal_get_memstat(&memory);
	ticket->verify_tables = memory.page_table_count;
	ticket->verify_free = memory.physical_free;
	ticket->verify_active = 1;
}

/*
 * Takes the second reading of the checks, just after the HAL was called,
 * and leaves.  Reports whether the call may be compared.
 */
static void
window_verify_leave(
	struct kern_hal_window_ticket *ticket,
	uint64_t *tables_after,
	uint64_t *free_after,
	int *compared)
{
	struct hal_memstat memory;
	uint64_t word;

	*compared = 0;

	/* A call that never entered has nothing to compare. */
	if (!ticket->verify_active)
		return;

	/* Reads the HAL's count and its free memory again. */
	hal_get_memstat(&memory);
	*tables_after = memory.page_table_count;
	*free_after = memory.physical_free;

	/* Orders the reading before the look at the word. */
	hal_mb();

	/* Looks at the word before leaving it. */
	word = atomic_u64_load_acquire(&window_verify_word);

	/*
	 * The call is compared when no other call was in progress when it
	 * entered and none entered or left while it looked: the word is then
	 * what it was at the entry plus the call's own begun and its own
	 * in-progress.
	 */
	if ((ticket->verify_word & WINDOW_VERIFY_ACTIVE_MASK) == 0ULL &&
	    word == ticket->verify_word + WINDOW_VERIFY_GEN_ONE + 1ULL)
		*compared = 1;

	/* Leaves: one call less in progress, which cannot borrow from the calls begun, for this call is one of them. */
	(void)atomic_u64_fetch_add_release(&window_verify_word, UINT64_MAX);
}

/*
 * Tells whether a difference of a kind may be logged now, and notes that it
 * was if so.
 */
static int
window_verify_may_log(
	int kind,
	uint64_t now)
{
	/* Allows the first of a kind, and then one in each interval. */
	if (window_verify_logged[kind] &&
	    now - window_verify_log_ms[kind] < WINDOW_VERIFY_LOG_INTERVAL_MS)
		return 0;

	/* Notes the log, so that the next one waits for the interval. */
	window_verify_logged[kind] = 1;
	window_verify_log_ms[kind] = now;

	/* Succeeded: the caller logs. */
	return 1;
}

/*
 * Counts a call for the checks and decides what they say.  The lock of the
 * window is held.
 */
static void
window_verify_count(
	const struct kern_hal_window_ticket *ticket,
	struct window_book *book,
	int hal_status,
	uint64_t made,
	int compared,
	uint64_t tables_after,
	uint64_t free_after,
	uint64_t now,
	struct window_verify_report *report)
{
	/* Starts from nothing to say. */
	kern_memset(report, 0, sizeof(*report));
	report->difference = (int64_t)tables_after - (int64_t)ticket->verify_tables;
	book->calls++;

	/* A call the HAL accepted made some tables, of which the books count made. */
	if (hal_status == HAL_OK) {
		if (compared) {
			book->compared++;
			if (report->difference > (int64_t)made)
				report->tables = window_verify_may_log(0, now);
		}
	} else {
		/* A call the HAL refused made none: its tables and its memory must be where they were. */
		book->failed++;
		if (compared) {
			book->failed_compared++;
			if (report->difference > 0) {
				book->failed_left++;
				report->left = window_verify_may_log(1, now);
			}
			if (free_after < ticket->verify_free) {
				book->failed_lost++;
				report->lost = window_verify_may_log(2, now);
			}
		}
	}

	/* Copies the counts for the report, which is said after the lock is released. */
	report->calls = (book->calls % WINDOW_VERIFY_REPORT_CALLS) == 0ULL;
	report->call_count = book->calls;
	report->compared_count = book->compared;
	report->failed_count = book->failed;
	report->failed_compared_count = book->failed_compared;
	report->failed_left_count = book->failed_left;
	report->failed_lost_count = book->failed_lost;
}

/* Says what the checks of a call decided to say. */
static void
window_verify_log(
	const struct kern_hal_window_ticket *ticket,
	uint64_t made,
	uint64_t free_after,
	const struct window_verify_report *report)
{
	/* Says that the HAL made more tables than the books counted. */
	if (report->tables) {
		kern_logf("kern: VM VERIFY: window %s tables %+lld counted %llu\n",
		    window_names[ticket->window], (long long)report->difference,
		    (unsigned long long)made);
	}

	/* Says that a call the HAL refused left tables. */
	if (report->left) {
		kern_logf("kern: VM VERIFY: window %s failed call left tables %+lld\n",
		    window_names[ticket->window], (long long)report->difference);
	}

	/* Says that a call the HAL refused kept memory it took. */
	if (report->lost) {
		kern_logf("kern: VM VERIFY: window %s failed call lost memory %llu bytes\n",
		    window_names[ticket->window],
		    (unsigned long long)(ticket->verify_free - free_after));
	}

	/* Says how many calls the checks have seen, which tells that the window is in use. */
	if (report->calls) {
		kern_logf("kern: VM VERIFY: window %s calls=%llu compared=%llu failed=%llu failed_compared=%llu failed_left=%llu failed_lost=%llu\n",
		    window_names[ticket->window],
		    (unsigned long long)report->call_count,
		    (unsigned long long)report->compared_count,
		    (unsigned long long)report->failed_count,
		    (unsigned long long)report->failed_compared_count,
		    (unsigned long long)report->failed_left_count,
		    (unsigned long long)report->failed_lost_count);
	}
}
#endif
