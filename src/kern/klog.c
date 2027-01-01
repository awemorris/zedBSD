/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel log.
 *
 * Log records are appended to a fixed ring buffer that drops its oldest
 * bytes when full and counts what it dropped, and every record is mirrored
 * to the platform debug console, and to the kernel console unless the log is
 * quiet (the boot parameter kmsg=quiet: the records are kept for dmesg only,
 * until the console is revealed).  kern_logf() renders a record with the
 * kcrt printf subset (kern_vsnprintf()) without a heap or floating point.
 *
 * The HAL prints its own text a character at a time through kernel_putc,
 * which this file publishes together with the routine that draws the
 * console (kern_log_console_publish()).  Those characters are put into the
 * line of their CPU without a lock and reach the ring when the line is
 * complete, so the ring holds what the HAL printed whether the log is quiet
 * or not.  The console is drawn directly by the log's own records, so a
 * character is recorded once.
 *
 * A diagnostic record (kern_logf_debug()) goes to the ring and the debug
 * port as every record does, and to the console only when the boot parameter
 * kmsg.debug= names its class.  The log counts what the console costs it, so
 * that a boot can say how much of its time the drawing took.
 *
 * The log can be held off a loud console (kern_log_hold_console(), asked for
 * once the boot is over): a record or a character of the HAL then goes to the
 * ring only, not to the console and not to the debug port, unless its class
 * was named by kmsg.debug=.  With every class named (kmsg=console) the hold
 * has no effect.  The hold is apart from the quiet log: revealing a quiet
 * console does not end it.
 */

#include "kern/klog.h"
#include "kern/klog-hal-line.h"
#include "kern/atomic.h"
#include "kern/lock.h"
#include "kern/platform.h"
#include "kern/text-display.h"
#include "kern/clock.h"
#include <stdarg.h>
#include <kern/kcrt.h>
#include <uapi/errno.h>
#include <hal/hal.h>

/*
 * The size of the ring.  amd64 keeps 512 KiB, so a driver's long start log
 * (the i915's, read over SSH after a start root asked for) is
 * still whole when dmesg reads it.  The Raspberry Pi 4 and 5 keep 256 KiB, so
 * the start of a boot that failed is still there when the bootlog service
 * keeps the log on the boot FAT.  The smaller machines keep
 * 32 KiB.
 */
#if defined(__x86_64__)
#define KLOG_CAPACITY (512U * 1024U)
#elif defined(HAL_BOARD_RPI4) || defined(HAL_BOARD_RPI5)
#define KLOG_CAPACITY (256U * 1024U)
#else
#define KLOG_CAPACITY (32U * 1024U)
#endif

/*
 * How long a record waits for another CPU's record to reach the consoles
 * before it is written anyway: a CPU that stopped in the middle of one (a
 * panic) must not stop every other CPU's output.
 */
#define KLOG_MIRROR_SPIN_MAX 50000000U

/*
 * How many times a record that must not wait (kern_log_write_unblocked())
 * tries the ring's lock before it is dropped: a few milliseconds, far
 * longer than any append holds the lock, and short enough that a report
 * of many lines does not keep its CPU waiting long on a ring a stopped CPU
 * holds.
 */
#define KLOG_UNBLOCKED_SPIN_MAX 100000U

/*
 * The longest name of a class, in bytes, that the note of a name the log does
 * not know holds.
 */
#define KLOG_DEBUG_NAME_MAX 15U

/*
 * Whether the log times what the consoles cost it.  The count is read from
 * the HAL's monotonic counter, which x86_64 reads without a lock, so a
 * record logged under any lock may read it; the other platforms are not
 * checked and do not count time.  The host test turns it on.
 */
#if defined(HAL_ARCH_X86_64) || defined(KERN_TEST_KLOG_COST)
#define KLOG_TIMED 1
#else
#define KLOG_TIMED 0
#endif

/*
 * Whether a held log holds the HAL's characters off the console too.  Only a
 * HAL that hands its stops to kernel_fatal_handler() does, because that is
 * what draws them again; elsewhere the HAL's own text of a stop would never
 * be on the screen.  The host test turns it on.
 */
#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_I386) || defined(HAL_ARCH_ARM64) || \
	defined(HAL_ARCH_RISCV64) || defined(KERN_TEST_KLOG_HELD)
#define KLOG_HAL_STOP_HANDED 1
#else
#define KLOG_HAL_STOP_HANDED 0
#endif

/*
 * What the consoles have cost the log since it started.  Written only by
 * the CPU that holds the consoles (klog_mirror_owner), so a record's
 * counts go in whole.
 */
struct klog_cost {
	/* The records drawn on the console, and their bytes. */
	unsigned drawn_records;
	uint64_t drawn_bytes;

	/* The counter ticks spent drawing them, waiting for the consoles, and writing the debug port. */
	uint64_t draw_ticks;
	uint64_t wait_ticks;
	uint64_t port_ticks;

	/* The diagnostics not drawn, by class, those of no class, and their bytes. */
	unsigned hidden_records[KERN_LOG_CLASS_COUNT];
	unsigned hidden_other;
	uint64_t hidden_bytes;

	/* The counter's rate in hertz, 0 until it is first read. */
	uint64_t frequency;
};

/*
 * One class's name for the boot parameter kmsg.debug=, and the classes it
 * adds (a bit for each class, by its number).  A name that adds nothing
 * (off) is still a known name.
 */
struct klog_class_name {
	const char *name;
	unsigned bits;
};

#define KLOG_CLASS_BIT(class_number) (1U << (unsigned)(class_number))
#define KLOG_CLASSES_GPU (KLOG_CLASS_BIT(KERN_LOG_CLASS_I915) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_XE) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_NVRTX) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_AMDRDNA) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_VIDEOCORE) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_POWERVR) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_MALI) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_GHCI) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_VENUS))
#define KLOG_CLASSES_ALL (KLOG_CLASSES_GPU | KLOG_CLASS_BIT(KERN_LOG_CLASS_BOOT) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_HAL) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_UCSI) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_PLATFORM) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_STORAGE) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_USB) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_NET) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_INPUT) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_ACPI) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_AUDIO) | \
			  KLOG_CLASS_BIT(KERN_LOG_CLASS_POWER))

/*
 * The names kmsg.debug= knows.  Adding a class adds a row to
 * klog-classes.def, its bit to KLOG_CLASSES_ALL above and a line in the
 * table of docs/specs/kernel-boot-parameters.md.
 */
static const struct klog_class_name klog_class_names[] = {
#define KERN_LOG_CLASS_ROW(key, name, menu) { name, KLOG_CLASS_BIT(KERN_LOG_CLASS_##key) },
#define KERN_LOG_CLASS_GROUP(name, bits, menu) { name, bits },
#include "kern/klog-classes.def"
};

static struct spinlock klog_lock;
static char klog_buffer[KLOG_CAPACITY];
static size_t klog_oldest;
static size_t klog_used;
static uint64_t klog_dropped;

/*
 * The CPU (its number plus one) writing a record to the consoles, or 0.
 *
 * The consoles take one character at a time, so two CPUs logging at once
 * mixed their records character by character.  A record is
 * written whole while its CPU holds this.  It is not a lock of the rank
 * order: a record may be logged under any lock, and the console takes its
 * own locks per character, as before.
 */
static volatile unsigned klog_mirror_owner;

/*
 * Nonzero while the log is quiet: set from the boot parameters before the
 * first driver logs, cleared when the console is revealed (a reader on the
 * console, a diagnostic that bypasses the log).  Read without the lock.
 */
static volatile int klog_quiet;

/*
 * Nonzero while the log is held off a loud console: set and cleared by
 * kern_log_hold_console() only, and apart from klog_quiet.  It has no effect
 * while every class is named.  Read without the lock; a record reads it while
 * its CPU holds the consoles, which is what lets the one who sets it wait
 * until no record is being drawn.
 */
static volatile int klog_held;

/*
 * The routine that draws one character of the kernel's console, or NULL
 * until a console publishes it.  Read without the lock.
 */
static kern_log_console_fn klog_console_draw;

/*
 * The routine that draws the characters the HAL prints, or NULL when the
 * console draws them with klog_console_draw.  It may run in an NMI, so it
 * never waits for a lock this CPU holds.  Read without the lock.
 */
static kern_log_console_fn klog_console_draw_hal;

/*
 * The lines the HAL printed that wait for the ring, the line each CPU is
 * putting together (one for its own text, one for a fault or an interrupt
 * that comes in the middle of it), and how deep each CPU is in this.
 */
static struct klog_hal_pool klog_hal_pool;
static uint8_t klog_hal_open[KERN_CPU_MAX][2];
static uint8_t klog_hal_depth[KERN_CPU_MAX];

/*
 * The classes whose diagnostic records are drawn on the console, a bit for
 * each class.  Set by kern_log_debug_configure() on the boot CPU before
 * another CPU starts, and only read after; 0 (no class) until then.
 */
static unsigned klog_debug_shown;

/*
 * What the consoles have cost so far.  Written only by the CPU that holds
 * the consoles, and read by the report while it holds them too.
 */
static struct klog_cost klog_cost;

/*
 * How many records the log could not time: one logged while its CPU held
 * the consoles already or past the wait's bound, or one whose counter could
 * not be read.  Added to atomically, by any CPU.
 */
static unsigned klog_cost_untimed;

/*
 * Nonzero once a record or a character of the HAL has been kept off a loud
 * console: a diagnostic of a class not named, or one the hold kept back.  The
 * panic reads it to decide whether to draw the ring's last lines again.
 */
static int klog_debug_hidden_any;

/*
 * How many names the last kmsg.debug= held that the log does not know, and
 * the first of them (cut at KLOG_DEBUG_NAME_MAX bytes).  Written by
 * kern_log_debug_configure() only.
 */
static unsigned klog_debug_unknown;
static char klog_debug_unknown_first[KLOG_DEBUG_NAME_MAX + 1U];

static void append_locked(const char *bytes, size_t length);
static void append_line(void *context, const char *bytes, size_t length);
static void drain_locked(void);
static int take_bounded(void);
static int take_fatal(void);
static void try_drain(void);
static int mirror_enter(void);
static void mirror_leave(int owned);
static int slot_before(uint32_t first, uint32_t second);
static void log_write(const char *bytes, size_t length, int diagnostic, enum kern_log_class log_class);
static int log_class_shown(enum kern_log_class log_class);
static int log_held_back(int named);
static int log_class_bits(const char *name, size_t length, unsigned *bits);
static int log_counter(uint64_t *ticks, uint64_t *frequency);
static uint64_t log_ticks_between(uint64_t first, uint64_t second);
#if KLOG_TIMED
static uint64_t log_ticks_to_us(uint64_t ticks, uint64_t frequency);
#endif
static void log_render(enum kern_log_class log_class, int diagnostic, const char *format, va_list args);

/*
 * Initializes an empty kernel log.
 */
void
kern_log_init(
	void)
{
	/* Starts with an empty ring and no dropped bytes. */
	spin_init(&klog_lock, LOCK_RANK_KLOG, "kernel log");
	klog_oldest = 0;
	klog_used = 0;
	klog_dropped = 0;
}

/*
 * Appends one record to the log and mirrors it to the debug console.
 */
void
kern_log_write(
	const char *bytes,
	size_t length)
{
	/* A record of the kernel is drawn whenever the log is loud. */
	log_write(bytes, length, 0, KERN_LOG_CLASS_COUNT);
}

/*
 * Appends one record to the ring, draws it on the console when it is
 * to be drawn, and writes it to the debug port.
 *
 * diagnostic: nonzero for a diagnostic record, which is drawn only when
 * log_class is one kmsg.debug= named; a record of the kernel (zero) is drawn
 * whenever the log is loud.  A held log draws neither of them, unless the
 * class was named or every class is, and such a record is not written to the
 * debug port either.  The order is the ring, the consoles whole, the
 * console, the progress of a quiet log, the debug port.
 */
static void
log_write(
	const char *bytes,
	size_t length,
	int diagnostic,
	enum kern_log_class log_class)
{
	char chunk[257];
	unsigned long irq;
	kern_log_console_fn console_output;
	uint64_t ticks[6];
	uint64_t frequency;
	size_t at;
	size_t n;
	int owned;
	int quiet;
	int shown;
	int named;
	int held_back;
	int draw;
	int timed;
	int read_ok;

	/* Ignores an empty record. */
	if (bytes == NULL || length == 0)
		return;

	/* A record of the kernel is always meant for the console; a diagnostic only when its class is named. */
	shown = 1;
	if (diagnostic)
		shown = log_class_shown(log_class);

	/* Appends the record to the ring buffer. */
	irq = spin_lock_irqsave(&klog_lock);

	/* The HAL's lines that came before this record go first. */
	drain_locked();
	append_locked(bytes, length);

	spin_unlock_irqrestore(&klog_lock, irq);

	/* Reads the counter before and after waiting for the consoles, where the log is timed. */
	timed = KLOG_TIMED;
	frequency = 0;
	ticks[0] = 0;
	ticks[1] = 0;
	ticks[2] = 0;
	ticks[3] = 0;
	ticks[4] = 0;
	ticks[5] = 0;
	read_ok = 1;
	if (timed) {
		if (!log_counter(&ticks[0], &frequency))
			read_ok = 0;
	}

	/* Writes the record to the consoles whole, apart from other CPUs' records. */
	owned = mirror_enter();
	if (timed) {
		if (!log_counter(&ticks[1], &frequency))
			read_ok = 0;
	}

	/*
	 * Mirrors the record to the console the kernel has published, so a
	 * driver diagnostic is visible on screen and not only in the ring.
	 * The routine draws only: kernel_putc would record the text again.
	 */
	console_output = kern_log_console_current();
	quiet = __atomic_load_n(&klog_quiet, __ATOMIC_ACQUIRE);

	/*
	 * A loud console is held off unless the record's class was named.  The
	 * hold is read after the consoles were taken, which is what lets the one
	 * who sets it wait for this record.
	 */
	named = 0;
	if (diagnostic && shown)
		named = 1;
	held_back = 0;
	if (!quiet)
		held_back = log_held_back(named);

	/* Draws the record when a console is there and nothing keeps it off. */
	draw = 0;
	if (console_output != NULL && !quiet && shown && !held_back)
		draw = 1;
	if (draw) {
		if (timed) {
			if (!log_counter(&ticks[2], &frequency))
				read_ok = 0;
		}
		for (at = 0; at < length; at++)
			console_output((unsigned char)bytes[at]);
		if (timed) {
			if (!log_counter(&ticks[3], &frequency))
				read_ok = 0;
		}
	}

	/* A quiet console shows only that the boot goes on. */
	if (quiet)
		kern_text_progress();

	/*
	 * Mirrors the record to the debug console in terminated chunks.  A record
	 * the hold keeps off the console is not written there either: on some
	 * machines the debug console is the screen.
	 */
	if (timed) {
		if (!log_counter(&ticks[4], &frequency))
			read_ok = 0;
	}
	at = 0;
	if (held_back)
		at = length;
	while (at < length) {
		n = length - at;
		if (n > sizeof(chunk) - 1U)
			n = sizeof(chunk) - 1U;
		kern_memcpy(chunk, bytes + at, n);
		chunk[n] = 0;
		kern_platform_debug_write(chunk);
		at += n;
	}
	if (timed) {
		if (!log_counter(&ticks[5], &frequency))
			read_ok = 0;
	}

	/* Notes that a record was kept off a loud console, for a panic to draw again. */
	if (!quiet && (held_back || (diagnostic && !shown)))
		__atomic_store_n(&klog_debug_hidden_any, 1, __ATOMIC_RELAXED);

	/* Counts the record while the consoles are held, so that a record's counts go in whole. */
	if (owned) {
		if (draw) {
			klog_cost.drawn_records++;
			klog_cost.drawn_bytes += (uint64_t)length;
		} else if (diagnostic && !shown) {
			if ((unsigned)log_class < (unsigned)KERN_LOG_CLASS_COUNT)
				klog_cost.hidden_records[log_class]++;
			else
				klog_cost.hidden_other++;
			klog_cost.hidden_bytes += (uint64_t)length;
		}
		if (timed && read_ok) {
			klog_cost.frequency = frequency;
			klog_cost.wait_ticks += log_ticks_between(ticks[0], ticks[1]);
			if (draw)
				klog_cost.draw_ticks += log_ticks_between(ticks[2], ticks[3]);
			klog_cost.port_ticks += log_ticks_between(ticks[4], ticks[5]);
		}
	}

	/* A record that could not be timed is counted as such. */
	if (timed && (!owned || !read_ok))
		(void)__atomic_fetch_add(&klog_cost_untimed, 1U, __ATOMIC_RELAXED);

	/* Lets another CPU's record reach the consoles. */
	mirror_leave(owned);
}

/*
 * Makes the log quiet (records for dmesg only) or loud again.
 */
void
kern_log_set_quiet(
	int quiet)
{
	/* The next record sees it. */
	__atomic_store_n(&klog_quiet, quiet != 0, __ATOMIC_RELEASE);
}

/*
 * Reports whether the log is quiet.
 */
int
kern_log_quiet(
	void)
{
	int quiet;

	/* The current state. */
	quiet = __atomic_load_n(&klog_quiet, __ATOMIC_ACQUIRE);
	return quiet;
}

/*
 * Holds the log off a loud console, or lets it draw there again.
 *
 * A record that read the hold before it was set may still be drawing; the
 * consoles are taken and given back, so that it has finished on return.
 */
int
kern_log_hold_console(
	int hold)
{
	int owned;

	/* The next record that takes the consoles sees it. */
	__atomic_store_n(&klog_held, hold != 0, __ATOMIC_RELEASE);

	/* Letting go waits for nothing: it is also called on the way to a stop. */
	if (hold == 0)
		return 1;

	/* Waits for the record that holds the consoles, within the bound every record waits. */
	owned = mirror_enter();
	mirror_leave(owned);

	/* Succeeded: tells whether no record is being drawn any more. */
	return owned;
}

/*
 * Reports whether the hold of the log was asked for.
 */
int
kern_log_console_held(
	void)
{
	int held;

	/* The wish, whether or not it has an effect. */
	held = __atomic_load_n(&klog_held, __ATOMIC_ACQUIRE);
	return held;
}

/*
 * Formats one record with the kernel printf subset and logs it.
 *
 * The subset is kern_vsnprintf()'s.  Output is truncated to the internal
 * 512-byte buffer.
 */
void
kern_logf(
	const char *format,
	...)
{
	va_list args;

	/* Ignores a missing format. */
	if (format == NULL)
		return;

	/* Renders and records the text; a record of the kernel is drawn whenever the log is loud. */
	va_start(args, format);
	log_render(KERN_LOG_CLASS_COUNT, 0, format, args);
	va_end(args);
}

/*
 * Formats one diagnostic record of a class with the kernel printf subset
 * and logs it.
 *
 * The record is cut as kern_logf()'s is.  It is drawn on the console only
 * when kmsg.debug= named its class.
 */
void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	va_list args;

	/* Ignores a missing format. */
	if (format == NULL)
		return;

	/* Renders and records the text as a diagnostic of its class. */
	va_start(args, format);
	log_render(log_class, 1, format, args);
	va_end(args);
}

/*
 * Renders a record into a buffer, cut as kern_logf() cuts it, and logs it.
 */
static void
log_render(
	enum kern_log_class log_class,
	int diagnostic,
	const char *format,
	va_list args)
{
	char text[512];
	int rendered;
	size_t used;

	/* Renders the record into the buffer. */
	rendered = kern_vsnprintf(text, sizeof(text), format, args);

	/* Keeps only the text that fits, and nothing for a failed rendering. */
	used = 0;
	if (rendered > 0)
		used = (size_t)rendered;
	if (used > sizeof(text) - 1U)
		used = sizeof(text) - 1U;

	/* Records the rendered text. */
	log_write(text, used, diagnostic, log_class);
}

/*
 * Takes the classes of the boot parameter kmsg.debug= from its value.
 */
void
kern_log_debug_configure(
	const char *value,
	size_t length,
	int all)
{
	char name[KLOG_DEBUG_NAME_MAX + 1U];
	unsigned mask;
	unsigned bits;
	size_t position;
	size_t start;
	size_t name_length;
	size_t copied;
	int known;

	/* Starts from no class, or from every class when the console is to show everything. */
	mask = 0;
	if (all)
		mask = KLOG_CLASSES_ALL;
	klog_debug_unknown = 0;
	klog_debug_unknown_first[0] = '\0';

	/* Takes each name between the commas; an empty one adds nothing. */
	position = 0;
	if (value == NULL)
		length = 0;
	while (position < length) {
		start = position;
		while (position < length && value[position] != ',')
			position++;
		name_length = position - start;

		/* The comma ends the name. */
		if (position < length)
			position++;
		if (name_length == 0U)
			continue;

		/* Adds the classes of a known name, and notes a name that is not known. */
		bits = 0;
		known = log_class_bits(value + start, name_length, &bits);
		if (known) {
			mask |= bits;
			continue;
		}
		copied = name_length;
		if (copied > KLOG_DEBUG_NAME_MAX)
			copied = KLOG_DEBUG_NAME_MAX;
		kern_memcpy(name, value + start, copied);
		name[copied] = '\0';
		if (klog_debug_unknown == 0U) {
			kern_memcpy(klog_debug_unknown_first, name, copied + 1U);
		}
		klog_debug_unknown++;
		kern_logf("kmsg: kmsg.debug= names no class %s; it is ignored\n", name);
	}

	/* The classes are in force for every record from here on. */
	__atomic_store_n(&klog_debug_shown, mask, __ATOMIC_RELEASE);
}

/*
 * Reports how many names the last kmsg.debug= held that the log does not
 * know, and the first of them.
 */
unsigned
kern_log_debug_unknown(
	const char **first)
{
	/* The first name stays valid until the next configure. */
	if (first != NULL)
		*first = klog_debug_unknown_first;

	/* Reports the count. */
	return klog_debug_unknown;
}

/*
 * Reports whether a record or a character of the HAL has been kept off a
 * loud console.
 */
int
kern_log_debug_hidden(void)
{
	int hidden;

	/* A flag the fatal path may read without a lock. */
	hidden = __atomic_load_n(&klog_debug_hidden_any, __ATOMIC_RELAXED);
	return hidden;
}

/*
 * Logs what the consoles have cost the log, as one record of the boot class.
 */
void
kern_log_console_report(
	const char *step)
{
	struct klog_cost cost;
	unsigned untimed;
	unsigned hidden_records;
	unsigned index;
	int owned;

	/* A step that is not named is written as a dash. */
	if (step == NULL)
		step = "-";

	/* Copies the counts while the consoles are held, then gives them back before the record is written. */
	owned = mirror_enter();
	cost = klog_cost;
	mirror_leave(owned);
	untimed = __atomic_load_n(&klog_cost_untimed, __ATOMIC_RELAXED);

	/* The records kept off the console, all classes together. */
	hidden_records = cost.hidden_other;
	for (index = 0; index < (unsigned)KERN_LOG_CLASS_COUNT; index++)
		hidden_records += cost.hidden_records[index];

#if KLOG_TIMED
	/* The cost with its times. */
	kern_logf_debug(KERN_LOG_CLASS_BOOT,
	    "kmsg: %s: console drew %u records, %llu bytes in %llu us; "
	    "waited %llu us; debug port %llu us; "
	    "kept off the console %u records, %llu bytes "
	    "(i915 %u, xe %u, nvrtx %u, amdrdna %u, videocore %u, powervr %u, "
	    "mali %u, ghci %u, venus %u, boot %u, hal %u, ucsi %u, "
	    "platform %u, storage %u, usb %u, net %u, input %u, acpi %u, audio %u, power %u); "
	    "%u records not timed\n",
	    step,
	    cost.drawn_records,
	    (unsigned long long)cost.drawn_bytes,
	    (unsigned long long)log_ticks_to_us(cost.draw_ticks, cost.frequency),
	    (unsigned long long)log_ticks_to_us(cost.wait_ticks, cost.frequency),
	    (unsigned long long)log_ticks_to_us(cost.port_ticks, cost.frequency),
	    hidden_records,
	    (unsigned long long)cost.hidden_bytes,
	    cost.hidden_records[KERN_LOG_CLASS_I915],
	    cost.hidden_records[KERN_LOG_CLASS_XE],
	    cost.hidden_records[KERN_LOG_CLASS_NVRTX],
	    cost.hidden_records[KERN_LOG_CLASS_AMDRDNA],
	    cost.hidden_records[KERN_LOG_CLASS_VIDEOCORE],
	    cost.hidden_records[KERN_LOG_CLASS_POWERVR],
	    cost.hidden_records[KERN_LOG_CLASS_MALI],
	    cost.hidden_records[KERN_LOG_CLASS_GHCI],
	    cost.hidden_records[KERN_LOG_CLASS_VENUS],
	    cost.hidden_records[KERN_LOG_CLASS_BOOT],
	    cost.hidden_records[KERN_LOG_CLASS_HAL],
	    cost.hidden_records[KERN_LOG_CLASS_UCSI],
	    cost.hidden_records[KERN_LOG_CLASS_PLATFORM],
	    cost.hidden_records[KERN_LOG_CLASS_STORAGE],
	    cost.hidden_records[KERN_LOG_CLASS_USB],
	    cost.hidden_records[KERN_LOG_CLASS_NET],
	    cost.hidden_records[KERN_LOG_CLASS_INPUT],
	    cost.hidden_records[KERN_LOG_CLASS_ACPI],
	    cost.hidden_records[KERN_LOG_CLASS_AUDIO],
	    cost.hidden_records[KERN_LOG_CLASS_POWER],
	    untimed);
#else
	/* The cost without times, which this platform does not count. */
	(void)untimed;
	kern_logf_debug(KERN_LOG_CLASS_BOOT,
	    "kmsg: %s: console drew %u records, %llu bytes; "
	    "kept off the console %u records, %llu bytes "
	    "(i915 %u, xe %u, nvrtx %u, amdrdna %u, videocore %u, powervr %u, "
	    "mali %u, ghci %u, venus %u, boot %u, hal %u, ucsi %u, "
	    "platform %u, storage %u, usb %u, net %u, input %u, acpi %u, audio %u, power %u)\n",
	    step,
	    cost.drawn_records,
	    (unsigned long long)cost.drawn_bytes,
	    hidden_records,
	    (unsigned long long)cost.hidden_bytes,
	    cost.hidden_records[KERN_LOG_CLASS_I915],
	    cost.hidden_records[KERN_LOG_CLASS_XE],
	    cost.hidden_records[KERN_LOG_CLASS_NVRTX],
	    cost.hidden_records[KERN_LOG_CLASS_AMDRDNA],
	    cost.hidden_records[KERN_LOG_CLASS_VIDEOCORE],
	    cost.hidden_records[KERN_LOG_CLASS_POWERVR],
	    cost.hidden_records[KERN_LOG_CLASS_MALI],
	    cost.hidden_records[KERN_LOG_CLASS_GHCI],
	    cost.hidden_records[KERN_LOG_CLASS_VENUS],
	    cost.hidden_records[KERN_LOG_CLASS_BOOT],
	    cost.hidden_records[KERN_LOG_CLASS_HAL],
	    cost.hidden_records[KERN_LOG_CLASS_UCSI],
	    cost.hidden_records[KERN_LOG_CLASS_PLATFORM],
	    cost.hidden_records[KERN_LOG_CLASS_STORAGE],
	    cost.hidden_records[KERN_LOG_CLASS_USB],
	    cost.hidden_records[KERN_LOG_CLASS_NET],
	    cost.hidden_records[KERN_LOG_CLASS_INPUT],
	    cost.hidden_records[KERN_LOG_CLASS_ACPI],
	    cost.hidden_records[KERN_LOG_CLASS_AUDIO],
	    cost.hidden_records[KERN_LOG_CLASS_POWER]);
#endif
}

/*
 * Logs one step of the boot with the milliseconds since the kernel's clock
 * started.
 *
 * The clock is the one user space reads as CLOCK_MONOTONIC, so the steps
 * line up with init's timeline (/var/log/init.log).  A step logged before
 * the clock runs shows 0.
 */
void
kern_log_boot_step(
	const char *step)
{
	uint64_t ticks;
	uint64_t milliseconds;

	/* The time since the clock started. */
	ticks = clock_ticks();
	milliseconds = kern_ticks_to_ms(ticks);

	/* One line that a reader of dmesg can find among the others. */
	kern_logf_debug(KERN_LOG_CLASS_BOOT, "boot: at %llu ms: %s\n", (unsigned long long)milliseconds, step);
}

/*
 * Copies the retained log into a caller buffer.
 *
 * The retained length is always reported; the copy happens only when the
 * buffer can hold all of it.
 */
size_t
kern_log_snapshot(
	char *buffer,
	size_t capacity,
	uint64_t *dropped)
{
	unsigned long irq;
	size_t needed;
	size_t first;

	irq = spin_lock_irqsave(&klog_lock);

	/* The HAL's lines that wait for the ring are part of the log. */
	drain_locked();

	/* Reports the retained length and the dropped byte count. */
	needed = klog_used;
	if (dropped)
		*dropped = klog_dropped;

	/*
	 * Copies the ring contents in order when the buffer is large enough:
	 * the part from the oldest byte to the end of the ring, then the part
	 * that wrapped to its start.  Interrupts are off for the copy, so it
	 * is two block copies rather than one division per byte.
	 */
	if (buffer && capacity >= needed) {
		first = KLOG_CAPACITY - klog_oldest;
		if (first > needed)
			first = needed;
		kern_memcpy(buffer, klog_buffer + klog_oldest, first);
		kern_memcpy(buffer + first, klog_buffer, needed - first);
	}

	spin_unlock_irqrestore(&klog_lock, irq);

	/* Reports the retained length. */
	return needed;
}

/*
 * Reports the ring buffer capacity in bytes.
 */
size_t
kern_log_capacity(
	void)
{
	/* Reports the fixed capacity. */
	return KLOG_CAPACITY;
}

/*
 * Keeps the text of a fatal stop in the ring, and nowhere else.
 *
 * The stop prints its own text on the console; this copy is what a debugger
 * reads from klog_buffer, or what dmesg shows when the stop was survived by
 * nothing but memory.  A stop can begin while this CPU holds the ring's lock
 * (a fault inside a log record), and spin_trylock() traps on that recursion,
 * so the owner is checked first and the text is then written without the
 * lock: the machine is stopping and nothing else on this CPU runs again.
 * With the lock, the HAL's complete lines that wait for the ring go first,
 * so that the ring keeps the order they were printed in.
 */
void
kern_log_record_fatal(
	const char *text)
{
	size_t length;
	int locked;

	/* Ignores a missing text. */
	if (text == NULL)
		return;

	/* Measures the text. */
	length = 0;
	while (text[length] != '\0')
		length++;

	/* Nothing to keep. */
	if (length == 0)
		return;

	/* Takes the ring's lock unless this CPU holds it already or another holds it too long. */
	locked = take_fatal();

	/* Brings the HAL's waiting lines in first, when the lock is held for the ring. */
	if (locked)
		drain_locked();

	/* Appends the text to the ring. */
	append_locked(text, length);

	/* Gives the lock back when it was taken. */
	if (locked)
		spin_unlock(&klog_lock);

	/* Succeeded: the text is in the ring. */
	return;
}

/*
 * Takes the ring's lock for a stop, within a bound.
 *
 * Reports 1 with the lock held, or 0 when this CPU holds it already
 * (taking it again would trap) or another CPU keeps it past the bound.
 */
static int
take_fatal(
	void)
{
	unsigned spins;
	unsigned cpu;
	unsigned held;
	unsigned owner_valid;
	int locked;

	/* Tries the lock for a bounded time. */
	cpu = (unsigned)hal_cpu_current();
	locked = 0;
	for (spins = 0; spins < KLOG_MIRROR_SPIN_MAX; spins++) {
		/* This CPU stopped inside a record: writing without the lock is all that is left. */
		held = atomic_load_acquire(&klog_lock.held);
		owner_valid = atomic_raw_load_acquire(&klog_lock.owner_valid);
		if (held != 0 && owner_valid && klog_lock.owner_cpu == cpu)
			break;

		/* Takes the lock when it is free. */
		locked = spin_trylock(&klog_lock);
		if (locked)
			break;

		/* Lets the holder's release be seen on the next try. */
		hal_compiler_barrier();
	}

	/* Reports whether the lock is held. */
	return locked;
}

/*
 * Lists the complete lines of the HAL that wait in the pool, the oldest
 * first, without moving them.  Reports how many there are.
 */
static size_t
pool_ready_order(
	uint32_t *order)
{
	uint32_t index;
	uint32_t other;
	uint32_t state;
	size_t count;

	/* Takes each ready slot into its place by sequence. */
	count = 0;
	for (index = 0; index < KLOG_HAL_SLOTS; index++) {
		state = __atomic_load_n(&klog_hal_pool.slots[index].state, __ATOMIC_ACQUIRE);
		if (state != KLOG_HAL_SLOT_READY)
			continue;

		/* Moves the later lines up for it. */
		other = (uint32_t)count;
		while (other > 0U && slot_before(klog_hal_pool.slots[index].sequence,
						 klog_hal_pool.slots[order[other - 1U]].sequence)) {
			order[other] = order[other - 1U];
			other--;
		}
		order[other] = index;
		count++;
	}

	/* Reports the number of ready slots. */
	return count;
}

/*
 * Draws the last lines of the ring again, for a console that was quiet.
 */
size_t
kern_log_replay_fatal(
	kern_log_console_fn put,
	unsigned lines,
	size_t bytes)
{
	uint32_t order[KLOG_HAL_SLOTS];
	const struct klog_hal_slot *slot;
	size_t ready;
	size_t first;
	size_t pool_bytes;
	size_t length;
	size_t start;
	size_t position;
	size_t skip;
	size_t drawn;
	size_t index;
	size_t at;
	unsigned remaining;
	int locked;

	/* Nothing to draw with, or nothing asked for. */
	if (put == NULL || lines == 0U || bytes == 0U)
		return 0;

	/* Takes the ring the way a stop's record does, and brings the HAL's waiting lines in. */
	locked = take_fatal();
	if (locked)
		drain_locked();

	/* Without the lock the waiting lines stay where they are and are drawn after the ring. */
	ready = 0;
	if (!locked)
		ready = pool_ready_order(order);

	/* The waiting lines are the newest, so the lines asked for are counted from them first. */
	first = 0;
	if (ready > (size_t)lines)
		first = ready - (size_t)lines;
	remaining = lines - (unsigned)(ready - first);
	pool_bytes = 0;
	for (index = first; index < ready; index++) {
		length = klog_hal_pool.slots[order[index]].used;
		if (length > KLOG_HAL_LINE_BYTES)
			length = KLOG_HAL_LINE_BYTES;
		pool_bytes += length;
	}

	/* The ring's last lines that are still wanted: a last line without its newline counts as one. */
	start = klog_used;
	position = klog_used;
	if (position > 0U && klog_buffer[(klog_oldest + position - 1U) % KLOG_CAPACITY] == '\n')
		position--;
	while (remaining > 0U && start > 0U) {
		/* Finds where the line that ends at position begins. */
		while (position > 0U && klog_buffer[(klog_oldest + position - 1U) % KLOG_CAPACITY] != '\n')
			position--;
		start = position;
		remaining--;

		/* The newline before it ends the line before. */
		if (position > 0U)
			position--;
	}

	/* The oldest bytes are cut when the lines are longer than the bytes asked for. */
	skip = 0;
	if ((klog_used - start) + pool_bytes > bytes)
		skip = (klog_used - start) + pool_bytes - bytes;

	/* Draws what is left of the ring's lines, then the waiting lines. */
	drawn = 0;
	for (at = start; at < klog_used; at++) {
		if (skip > 0U) {
			skip--;
			continue;
		}
		put((unsigned char)klog_buffer[(klog_oldest + at) % KLOG_CAPACITY]);
		drawn++;
	}
	for (index = first; index < ready; index++) {
		slot = &klog_hal_pool.slots[order[index]];
		length = slot->used;
		if (length > KLOG_HAL_LINE_BYTES)
			length = KLOG_HAL_LINE_BYTES;
		for (at = 0; at < length; at++) {
			if (skip > 0U) {
				skip--;
				continue;
			}
			put((unsigned char)slot->text[at]);
			drawn++;
		}
	}

	/* Gives the lock back when it was taken. */
	if (locked)
		spin_unlock(&klog_lock);

	/* Reports how many bytes were drawn. */
	return drawn;
}

/*
 * Appends one record to the ring without waiting for a CPU that holds it.
 *
 * For a report written where waiting could stop this CPU too: a CPU
 * waiting for a spinlock with interrupts off, or a thread telling of a
 * CPU that stopped, perhaps holding the ring.  The ring's lock is tried
 * within a bound and the record dropped when it stays taken, or when this
 * CPU holds it already.  The consoles are not written: one may be what a
 * stopped CPU holds.  Reports 0, or EBUSY when the record was dropped.
 */
int
kern_log_write_unblocked(
	const char *bytes,
	size_t length)
{
	unsigned long irq;
	bool enabled;
	int locked;

	/* Ignores an empty record. */
	if (bytes == NULL || length == 0)
		return 0;

	/* Takes the ring's lock with interrupts off, unless this CPU holds it or another keeps it. */
	enabled = hal_irq_disable();
	irq = 0UL;
	if (enabled)
		irq = 1UL;
	locked = take_bounded();

	/* Drops the record when the ring could not be taken. */
	if (!locked) {
		if (irq != 0UL)
			hal_irq_enable();
		return EBUSY;
	}

	/* Appends the record to the ring, after the HAL's lines that came before it. */
	drain_locked();
	append_locked(bytes, length);

	spin_unlock_irqrestore(&klog_lock, irq);

	/* Succeeded: the record is in the ring. */
	return 0;
}

/*
 * Publishes the routine that draws the kernel's console, and makes the HAL
 * print through the log from now on.
 */
void
kern_log_console_publish(
	kern_log_console_fn draw,
	kern_log_console_fn draw_hal)
{
	/* Ignores a missing routine. */
	if (draw == NULL)
		return;

	/* The routines are visible before the HAL starts to call into the log. */
	__atomic_store_n(&klog_console_draw, draw, __ATOMIC_RELEASE);
	__atomic_store_n(&klog_console_draw_hal, draw_hal, __ATOMIC_RELEASE);
	__atomic_store_n(&kernel_putc, kern_log_hal_putc, __ATOMIC_RELEASE);
}

/*
 * Reports the published routine, or NULL while the HAL's early console is
 * the only console.
 */
kern_log_console_fn
kern_log_console_current(
	void)
{
	kern_log_console_fn draw;

	/* The routine a console published, if any. */
	draw = __atomic_load_n(&klog_console_draw, __ATOMIC_ACQUIRE);
	return draw;
}

/*
 * Draws one character on the kernel's console without recording it.
 */
void
kern_log_console_putc(
	int character)
{
	kern_log_console_fn draw;

	/* The published routine draws; before one exists the HAL's early console does. */
	draw = kern_log_console_current();
	if (draw != NULL) {
		draw(character);
		return;
	}
	hal_putc(character);
}

/*
 * Takes one character that the HAL prints.
 *
 * The line of this CPU takes the character; a complete line is moved to the
 * ring when its lock is free.  Nothing here waits for another CPU, and a
 * fault or an interrupt that comes in while this runs puts its characters
 * into a line of its own.  The console draws it with its routine for the
 * HAL's characters when it has one: that routine does not wait for a lock
 * this CPU holds, which an NMI or a fault may have interrupted.
 */
void
kern_log_hal_putc(
	int character)
{
	kern_log_console_fn draw;
	kern_log_console_fn draw_hal;
	char text[2];
	unsigned cpu;
	unsigned depth;
	bool enabled;
	int complete;
	int quiet;
	int named;
	int held_back;

	/* Nothing on this CPU interleaves while the character is put into its line. */
	enabled = hal_irq_disable();
	cpu = (unsigned)hal_cpu_current();
	if (cpu >= KERN_CPU_MAX)
		cpu = 0;

	/* A third level means the drawing printed again and again: the character is lost. */
	depth = __atomic_load_n(&klog_hal_depth[cpu], __ATOMIC_RELAXED);
	if (depth >= 2U) {
		(void)__atomic_fetch_add(&klog_hal_pool.lost, 1U, __ATOMIC_RELAXED);
		if (enabled)
			hal_irq_enable();
		return;
	}
	__atomic_store_n(&klog_hal_depth[cpu], (uint8_t)(depth + 1U), __ATOMIC_RELAXED);

	/* Puts the character into the line of this CPU, and moves the line on when it is complete. */
	complete = klog_hal_line_putc(&klog_hal_pool, &klog_hal_open[cpu][depth], character);
	if (complete)
		try_drain();

	/* Reads what keeps the character off the screen: a quiet log, or a held one. */
	quiet = __atomic_load_n(&klog_quiet, __ATOMIC_ACQUIRE);
	held_back = 0;
	if (!quiet && KLOG_HAL_STOP_HANDED != 0) {
		named = log_class_shown(KERN_LOG_CLASS_HAL);
		held_back = log_held_back(named);
	}

	/*
	 * A quiet console keeps the character off the screen, on the debug console
	 * only; a held one keeps it off both, and notes it for a panic to draw
	 * again.
	 */
	if (quiet) {
		text[0] = (char)character;
		text[1] = '\0';
		kern_platform_debug_write(text);
	} else if (held_back) {
		__atomic_store_n(&klog_debug_hidden_any, 1, __ATOMIC_RELAXED);
	} else {
		draw = kern_log_console_current();
		draw_hal = __atomic_load_n(&klog_console_draw_hal, __ATOMIC_ACQUIRE);
		if (draw_hal != NULL)
			draw = draw_hal;
		if (draw != NULL)
			draw(character);
	}

	/* Leaves this level and lets interrupts in again. */
	__atomic_store_n(&klog_hal_depth[cpu], (uint8_t)depth, __ATOMIC_RELAXED);
	if (enabled)
		hal_irq_enable();

	/* Succeeded: the character is in a line, or was lost and counted. */
	return;
}

/*
 * Takes the ring's lock within a bound, for a caller that has interrupts off.
 *
 * Reports 1 with the lock held, or 0 when this CPU holds it already (taking
 * it again would trap) or another CPU keeps it for too long.
 */
static int
take_bounded(
	void)
{
	unsigned spins;
	unsigned cpu;
	unsigned held;
	unsigned owner_valid;
	int locked;

	/* Tries the lock for a bounded time. */
	cpu = (unsigned)hal_cpu_current();
	locked = 0;
	for (spins = 0; spins < KLOG_UNBLOCKED_SPIN_MAX; spins++) {
		/* This CPU holds the ring already: taking it again would trap. */
		held = atomic_load_acquire(&klog_lock.held);
		owner_valid = atomic_raw_load_acquire(&klog_lock.owner_valid);
		if (held != 0 && owner_valid && klog_lock.owner_cpu == cpu)
			break;

		/* Takes the lock when it is free. */
		locked = spin_trylock(&klog_lock);
		if (locked)
			break;

		/* Lets the holder's release be seen on the next try. */
		hal_atomic_relax();
	}

	/* Reports whether the lock is held. */
	return locked;
}

/*
 * Moves the lines of the HAL that wait to the ring, when its lock is free.
 *
 * A line that finds the lock taken stays where it is for the next record
 * or reader of the log.  The caller has interrupts off.
 */
static void
try_drain(
	void)
{
	int locked;

	/* Leaves the lines for later when the ring cannot be taken. */
	locked = take_bounded();
	if (!locked)
		return;

	/* Moves the lines, and gives the lock back with interrupts as they are. */
	drain_locked();
	spin_unlock(&klog_lock);
}

/*
 * Moves the complete lines of the HAL to the ring.  The ring's lock is held.
 */
static void
drain_locked(
	void)
{
	uint32_t lost;

	/* Appends the lines oldest first. */
	lost = 0;
	(void)klog_hal_line_drain(&klog_hal_pool, append_line, NULL, &lost);

	/* The characters that found no line count as dropped. */
	if (lost != 0U) {
		if (UINT64_MAX - klog_dropped < (uint64_t)lost)
			klog_dropped = UINT64_MAX;
		else
			klog_dropped += (uint64_t)lost;
	}
}

/* Appends one line of the HAL to the ring; the line drain's callback. */
static void
append_line(
	void *context,
	const char *bytes,
	size_t length)
{
	/* The context is not used. */
	(void)context;

	/* The ring's lock is held by the drain's caller. */
	append_locked(bytes, length);
}

/* Appends bytes to the ring, dropping the oldest bytes when it is full. */
static void
append_locked(
	const char *bytes,
	size_t length)
{
	size_t i;
	uint64_t lost;
	size_t evicted;

	/* Keeps only the tail of a record larger than the whole ring. */
	if (length >= KLOG_CAPACITY) {
		lost = (uint64_t)klog_used + (uint64_t)(length - KLOG_CAPACITY);
		if (UINT64_MAX - klog_dropped < lost)
			klog_dropped = UINT64_MAX;
		else
			klog_dropped += lost;
		bytes += length - KLOG_CAPACITY;
		length = KLOG_CAPACITY;
		klog_oldest = 0;
		klog_used = 0;
	} else if (length > KLOG_CAPACITY - klog_used) {
		/* Evicts just enough of the oldest bytes to fit the record. */
		evicted = length - (KLOG_CAPACITY - klog_used);
		klog_oldest = (klog_oldest + evicted) % KLOG_CAPACITY;
		klog_used -= evicted;
		if (UINT64_MAX - klog_dropped < (uint64_t)evicted)
			klog_dropped = UINT64_MAX;
		else
			klog_dropped += (uint64_t)evicted;
	}

	/* Copies the record after the retained bytes, wrapping around. */
	for (i = 0; i < length; i++)
		klog_buffer[(klog_oldest + klog_used + i) % KLOG_CAPACITY] = bytes[i];
	klog_used += length;
}

/*
 * Takes the consoles for one record of this CPU.
 *
 * Reports whether it took them: a record logged while this CPU already
 * writes one (an interrupt, a nested diagnostic) goes out at once, and so
 * does a record that waited too long for another CPU.
 */
static int
mirror_enter(
	void)
{
	unsigned me;
	unsigned expected;
	unsigned spins;
	int taken;

	/* Names this CPU, zero meaning nobody. */
	me = (unsigned)hal_cpu_current() + 1U;

	/* Waits for the consoles to be free, within a bound. */
	for (spins = 0; spins < KLOG_MIRROR_SPIN_MAX; spins++) {
		expected = 0;
		taken = atomic_raw_compare_exchange(&klog_mirror_owner,
		    &expected, me);
		if (taken)
			return 1;

		/* This CPU is already writing a record; nesting goes out at once. */
		if (expected == me)
			return 0;
		hal_compiler_barrier();
	}

	/* Another CPU held them too long; the record goes out anyway. */
	return 0;
}

/* Gives the consoles back after a record that took them. */
static void
mirror_leave(
	int owned)
{
	/* A record that did not take them has nothing to give back. */
	if (!owned)
		return;
	atomic_raw_store_release(&klog_mirror_owner, 0);
}

/*
 * Reports whether the console draws the diagnostics of a class.
 *
 * A value that names no class is never drawn.
 */
static int
log_class_shown(
	enum kern_log_class log_class)
{
	unsigned shown;

	/* A value past the classes names none. */
	if ((unsigned)log_class >= (unsigned)KERN_LOG_CLASS_COUNT)
		return 0;

	/* The classes kmsg.debug= named. */
	shown = __atomic_load_n(&klog_debug_shown, __ATOMIC_ACQUIRE);
	if ((shown & KLOG_CLASS_BIT(log_class)) != 0U)
		return 1;

	/* This class is not drawn. */
	return 0;
}

/*
 * Reports whether the hold keeps something off a loud console.
 *
 * named: nonzero when kmsg.debug= named the class of what is to be written.
 * Reports 1 while the log is held, not every class is named and this one is
 * not.
 */
static int
log_held_back(
	int named)
{
	unsigned shown;
	int held;

	/* Nothing is held until somebody asks. */
	held = __atomic_load_n(&klog_held, __ATOMIC_ACQUIRE);
	if (!held)
		return 0;

	/* A console that is to show every class shows everything (kmsg=console). */
	shown = __atomic_load_n(&klog_debug_shown, __ATOMIC_ACQUIRE);
	if (shown == KLOG_CLASSES_ALL)
		return 0;

	/* A class the boot named stays on the console. */
	if (named)
		return 0;

	/* Held back: the ring alone keeps it. */
	return 1;
}

/*
 * Finds the classes a name of kmsg.debug= adds.
 *
 * Reports 1 with the bits (0 for off) when the log knows the name, or 0
 * when it does not.
 */
static int
log_class_bits(
	const char *name,
	size_t length,
	unsigned *bits)
{
	size_t index;
	size_t at;
	const char *word;
	int same;

	/* Compares the name with each known name, whole. */
	for (index = 0; index < sizeof(klog_class_names) / sizeof(klog_class_names[0]); index++) {
		word = klog_class_names[index].name;
		same = 1;
		for (at = 0; at < length; at++) {
			if (word[at] == '\0' || word[at] != name[at]) {
				same = 0;
				break;
			}
		}
		if (same && word[length] != '\0')
			same = 0;
		if (same) {
			*bits = klog_class_names[index].bits;
			return 1;
		}
	}

	/* The log does not know the name. */
	return 0;
}

/*
 * Reads the HAL's monotonic counter, where the log is timed.
 *
 * Reports 1 with the ticks and the rate, or 0 when the counter cannot be
 * read (and always on a platform whose counter is not read here).
 */
static int
log_counter(
	uint64_t *ticks,
	uint64_t *frequency)
{
#if KLOG_TIMED
	uint64_t counter;
	uint64_t rate;
	bool read;

	/* Reads the counter without a lock. */
	counter = 0;
	rate = 0;
	read = hal_rtc_read_counter(&counter, &rate);
	if (!read)
		return 0;
	if (rate == 0U)
		return 0;

	/* Succeeded: the ticks and the rate. */
	*ticks = counter;
	*frequency = rate;
	return 1;
#else
	/* This platform's counter is not read by the log. */
	(void)ticks;
	(void)frequency;
	return 0;
#endif
}

/*
 * Measures the ticks from one reading of the counter to a later one.
 *
 * A later reading below the earlier (the counter is monotonic, so it
 * should not be) counts as no time.
 */
static uint64_t
log_ticks_between(
	uint64_t first,
	uint64_t second)
{
	/* The counter went backwards: nothing is added. */
	if (second < first)
		return 0;

	/* The ticks between the readings. */
	return second - first;
}

#if KLOG_TIMED
/*
 * Converts ticks of the counter to whole microseconds, rounded down, without
 * overflowing for a long boot.  A rate of 0 gives 0.
 */
static uint64_t
log_ticks_to_us(
	uint64_t ticks,
	uint64_t frequency)
{
	uint64_t seconds;
	uint64_t rest;

	/* No rate, no time. */
	if (frequency == 0U)
		return 0;

	/* Whole seconds first, then the part of a second, so that no product overflows. */
	seconds = ticks / frequency;
	rest = ticks % frequency;
	return seconds * 1000000U + (rest * 1000000U) / frequency;
}
#endif

/*
 * Puts one character into the line a CPU is building.
 */
int
klog_hal_line_putc(
	struct klog_hal_pool *pool,
	uint8_t *open,
	int character)
{
	struct klog_hal_slot *slot;
	uint32_t index;
	uint32_t expected;
	uint32_t sequence;
	int taken;

	/* Refuses a missing pool or line. */
	if (pool == NULL || open == NULL)
		return 0;

	/* Looks for a free slot when this CPU has no line open. */
	if (*open == 0U) {
		taken = 0;
		for (index = 0; index < KLOG_HAL_SLOTS; index++) {
			expected = KLOG_HAL_SLOT_FREE;
			taken = __atomic_compare_exchange_n(&pool->slots[index].state,
							    &expected,
							    KLOG_HAL_SLOT_OPEN,
							    0,
							    __ATOMIC_ACQUIRE,
							    __ATOMIC_RELAXED);
			if (taken)
				break;
		}

		/* Counts the character as lost when every slot is in use. */
		if (!taken) {
			(void)__atomic_fetch_add(&pool->lost, 1U, __ATOMIC_RELAXED);
			return 0;
		}

		/* Starts the line empty. */
		slot = &pool->slots[index];
		slot->used = 0;
		*open = (uint8_t)(index + 1U);
	}

	/* Adds the character to the open line. */
	slot = &pool->slots[*open - 1U];
	slot->text[slot->used] = (char)character;
	slot->used++;

	/* The line goes on until a newline or until the slot is full. */
	if (character != '\n' && slot->used < KLOG_HAL_LINE_BYTES)
		return 0;

	/*
	 * Publishes the complete line: the sequence says where it stands among
	 * the lines, and the release makes the text visible to the drain.
	 */
	sequence = __atomic_fetch_add(&pool->next_sequence, 1U, __ATOMIC_RELAXED);
	slot->sequence = sequence;
	__atomic_store_n(&slot->state, KLOG_HAL_SLOT_READY, __ATOMIC_RELEASE);
	*open = 0U;

	/* Succeeded: the line is complete and waits for the ring. */
	return 1;
}

/*
 * Hands every complete line, the oldest first, to append, and frees it.
 */
size_t
klog_hal_line_drain(
	struct klog_hal_pool *pool,
	void (*append)(void *context, const char *bytes, size_t length),
	void *context,
	uint32_t *lost)
{
	struct klog_hal_slot *slot;
	uint32_t index;
	uint32_t best;
	uint32_t state;
	size_t round;
	size_t handed;
	int found;

	/* Refuses a missing pool or destination. */
	if (pool == NULL || append == NULL)
		return 0;

	/* Takes the lines one at a time, each time the oldest of those that are ready. */
	handed = 0;
	for (round = 0; round < KLOG_HAL_SLOTS; round++) {
		found = 0;
		best = 0;
		for (index = 0; index < KLOG_HAL_SLOTS; index++) {
			state = __atomic_load_n(&pool->slots[index].state, __ATOMIC_ACQUIRE);
			if (state != KLOG_HAL_SLOT_READY)
				continue;

			/* The first ready line is the oldest so far. */
			if (!found) {
				best = index;
				found = 1;
				continue;
			}

			/* A line completed earlier replaces the oldest so far. */
			if (slot_before(pool->slots[index].sequence, pool->slots[best].sequence))
				best = index;
		}

		/* Nothing is ready any more. */
		if (!found)
			break;

		/* Hands the line over and gives the slot back for the next line. */
		slot = &pool->slots[best];
		append(context, slot->text, slot->used);
		__atomic_store_n(&slot->state, KLOG_HAL_SLOT_FREE, __ATOMIC_RELEASE);
		handed++;
	}

	/* Takes the count of the lost characters, so that each is reported once. */
	if (lost != NULL)
		*lost = __atomic_exchange_n(&pool->lost, 0U, __ATOMIC_ACQ_REL);

	/* Succeeded: reports how many lines were handed over. */
	return handed;
}

/*
 * Tells whether the first sequence number was given before the second,
 * also after the numbers wrapped around.
 */
static int
slot_before(
	uint32_t first,
	uint32_t second)
{
	int32_t distance;

	/* The signed distance is right while the two are within half the range. */
	distance = (int32_t)(first - second);
	if (distance < 0)
		return 1;

	/* Not before: the same or later. */
	return 0;
}
