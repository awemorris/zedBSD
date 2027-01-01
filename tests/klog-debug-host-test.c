/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel log's diagnostic records and its cost count on the host.
 *
 * The kernel source src/kern/klog.c is included into this file, so the log
 * runs as it is built, with the count of the console's cost turned on
 * (KERN_TEST_KLOG_COST).  Everything the log calls outside the file is
 * replaced here: the console's routine and the debug console record what they
 * are given, the HAL's counter moves by 1000 ticks of a 1 MHz counter at
 * every reading (a reading can be made to fail), and the spin lock takes and
 * gives without waiting.
 *
 * What the cases check, in the order of the file:
 *   - a diagnostic record reaches the ring and the debug console, and the
 *     console only when kmsg.debug= named its class;
 *   - the names of kmsg.debug= (a class, gpu, all, off, a list, none), a name
 *     the log does not know (left out, noted once, counted), the length that
 *     is read, a value that is not a class, and the kmsg=console flag;
 *   - a quiet log draws no record and shows progress for each;
 *   - a missing format logs nothing, and a long record is cut as kern_logf()
 *     cuts it;
 *   - the report of the console's cost, with the counts worked out by hand
 *     from the readings of the counter each record makes: four for a record
 *     that is not drawn (before and after the wait for the consoles, before
 *     and after the debug port) and six for one that is (and before and after
 *     the drawing), at 1000 ticks, so 1000 us, a reading apart;
 *   - a record logged while its CPU holds the consoles, a console that is not
 *     published, and a counter that cannot be read are counted as not timed;
 *   - kern_log_debug_hidden() and kern_log_debug_unknown();
 *   - a held log (kern_log_hold_console()) keeps records off the console and
 *     the debug console, except the classes kmsg.debug= named, and holds
 *     nothing when every class is named; it is apart from the quiet log, the
 *     records held back are never drawn later, and setting it reports
 *     whether a record could still be drawing.
 *
 * Build and run from the top of the tree:
 *   cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -DKERN_UAPI_NATIVE \
 *      -DKERN_TEST_KLOG_COST -fsanitize=address,undefined \
 *      -fno-sanitize-recover=all -Iinclude -Isrc tests/klog-debug-host-test.c \
 *      -o build/tmp/klog-debug-host-test
 *   build/tmp/klog-debug-host-test
 *
 * The last line is "klog-debug-host-test: PASS".
 */

#include "../src/kern/klog.c"

/* The host's allocator, declared here because its headers clash with the kernel's types. */
void *malloc(size_t size);
void free(void *pointer);


#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			__builtin_abort();				\
		}							\
	} while (0)

/* The one CPU of the host test. */
static int irq_enabled = 1;

/* What the console's routine and the debug console were given. */
static char drawn[8192];
static size_t drawn_length;
static char debug[8192];
static size_t debug_length;
static unsigned progress_calls;

/* The HAL's counter: its value, whether a reading works, and how many were made. */
static uint64_t counter_value;
static int counter_works = 1;
static unsigned counter_reads;

/* A record the console's routine writes when it draws its first character. */
static int draw_logs_inside;

/* The hold the console's routine sets when it draws its first character (-1 sets none), and what that reported. */
static int draw_holds_inside = -1;
static int inside_reported;

bool
hal_irq_disable(void)
{
	bool was;

	was = irq_enabled != 0;
	irq_enabled = 0;
	return was;
}

void
hal_irq_enable(void)
{
	irq_enabled = 1;
}

unsigned
hal_cpu_current(void)
{
	return 0;
}

void
spin_init(struct spinlock *lock, enum lock_rank rank, const char *name)
{
	memset(lock, 0, sizeof(*lock));
	lock->rank = rank;
	lock->name = name;
}

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	unsigned long irq;

	irq = (unsigned long)hal_irq_disable();
	CHECK(lock->held.value == 0);
	lock->held.value = 1;
	return irq;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	CHECK(lock->held.value != 0);
	lock->held.value = 0;
	if (irq != 0UL)
		hal_irq_enable();
}

int
spin_trylock(struct spinlock *lock)
{
	if (lock->held.value != 0)
		return 0;
	lock->held.value = 1;
	return 1;
}

void
spin_unlock(struct spinlock *lock)
{
	CHECK(lock->held.value != 0);
	lock->held.value = 0;
}

void
kern_text_progress(void)
{
	progress_calls++;
}

void
kern_platform_debug_write(const char *text)
{
	size_t length;

	length = strlen(text);
	CHECK(debug_length + length < sizeof(debug));
	memcpy(debug + debug_length, text, length);
	debug_length += length;
}

void (*kernel_putc)(int c);

void
hal_putc(int character)
{
	(void)character;
}

uint64_t
clock_ticks(void)
{
	return 0;
}

uint64_t
kern_ticks_to_ms(uint64_t ticks)
{
	return ticks;
}

bool
hal_rtc_read_counter(uint64_t *counter, uint64_t *freq_hz)
{
	counter_reads++;
	if (!counter_works)
		return false;
	counter_value += 1000U;
	*counter = counter_value;
	*freq_hz = 1000000U;
	return true;
}

/* The console's routine: records what it draws, and may log from inside. */
static void
draw_record(int character)
{
	int again;

	CHECK(drawn_length < sizeof(drawn));
	drawn[drawn_length++] = (char)character;
	if (draw_logs_inside) {
		again = draw_logs_inside;
		draw_logs_inside = 0;
		if (again != 0)
			kern_logf("in\n");
	}
	if (draw_holds_inside >= 0) {
		again = draw_holds_inside;
		draw_holds_inside = -1;
		inside_reported = kern_log_hold_console(again);
	}
}

/* Starts a case: an empty log, no class, a console that draws, a counter that works. */
static void
reset(void)
{
	kern_log_init();
	kern_log_set_quiet(0);
	klog_held = 0;
	klog_console_draw = NULL;
	klog_mirror_owner = 0;
	memset(&klog_cost, 0, sizeof(klog_cost));
	klog_cost_untimed = 0;
	klog_debug_hidden_any = 0;
	klog_debug_shown = 0;
	klog_debug_unknown = 0;
	klog_debug_unknown_first[0] = '\0';
	drawn_length = 0;
	debug_length = 0;
	progress_calls = 0;
	counter_value = 0;
	counter_works = 1;
	counter_reads = 0;
	draw_logs_inside = 0;
	draw_holds_inside = -1;
	inside_reported = -1;
	memset(drawn, 0, sizeof(drawn));
	memset(debug, 0, sizeof(debug));
	kern_log_console_publish(draw_record, NULL);
}

/* The ring's text, in a buffer the caller frees. */
static char *
ring_text(size_t *length)
{
	char *buffer;
	size_t needed;
	uint64_t dropped;

	buffer = malloc(KLOG_CAPACITY + 1U);
	CHECK(buffer != NULL);
	needed = kern_log_snapshot(buffer, KLOG_CAPACITY, &dropped);
	buffer[needed] = '\0';
	*length = needed;
	return buffer;
}

/* Whether the ring's text is exactly the given text. */
static int
ring_is(const char *text)
{
	char *buffer;
	size_t length;
	int same;

	buffer = ring_text(&length);
	same = length == strlen(text) && memcmp(buffer, text, length) == 0;
	free(buffer);
	return same;
}

/* Whether the ring's last line (with its newline) is exactly the given line. */
static int
last_line_is(const char *line)
{
	char *buffer;
	size_t length;
	size_t line_length;
	int same;

	buffer = ring_text(&length);
	line_length = strlen(line);
	same = length >= line_length &&
	    memcmp(buffer + length - line_length, line, line_length) == 0;
	if (same && length > line_length)
		same = buffer[length - line_length - 1U] == '\n';
	free(buffer);
	return same;
}

/* Whether the console drew exactly the text. */
static int
drawn_is(const char *text)
{
	return drawn_length == strlen(text) && memcmp(drawn, text, drawn_length) == 0;
}

/* Whether the debug console was written exactly the text. */
static int
debug_is(const char *text)
{
	return debug_length == strlen(text) && memcmp(debug, text, debug_length) == 0;
}

/* Logs one record of each class, and tells which of them the console drew. */
static void
log_each_class(void)
{
	kern_logf_debug(KERN_LOG_CLASS_I915, "i\n");
	kern_logf_debug(KERN_LOG_CLASS_XE, "x\n");
	kern_logf_debug(KERN_LOG_CLASS_NVRTX, "n\n");
	kern_logf_debug(KERN_LOG_CLASS_AMDRDNA, "a\n");
	kern_logf_debug(KERN_LOG_CLASS_VIDEOCORE, "v\n");
	kern_logf_debug(KERN_LOG_CLASS_POWERVR, "p\n");
	kern_logf_debug(KERN_LOG_CLASS_MALI, "m\n");
	kern_logf_debug(KERN_LOG_CLASS_GHCI, "g\n");
	kern_logf_debug(KERN_LOG_CLASS_VENUS, "e\n");
	kern_logf_debug(KERN_LOG_CLASS_BOOT, "b\n");
	kern_logf_debug(KERN_LOG_CLASS_HAL, "h\n");
	kern_logf_debug(KERN_LOG_CLASS_PLATFORM, "f\n");
	kern_logf_debug(KERN_LOG_CLASS_STORAGE, "s\n");
	kern_logf_debug(KERN_LOG_CLASS_USB, "u\n");
	kern_logf_debug(KERN_LOG_CLASS_NET, "t\n");
	kern_logf_debug(KERN_LOG_CLASS_INPUT, "k\n");
	kern_logf_debug(KERN_LOG_CLASS_ACPI, "c\n");
	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "d\n");
	kern_logf_debug(KERN_LOG_CLASS_POWER, "w\n");
}

/* Case 1: with no class named, a diagnostic is kept and a record of the kernel is drawn. */
static void
test_default(void)
{
	reset();
	kern_logf_debug(KERN_LOG_CLASS_I915, "a\n");
	CHECK(ring_is("a\n"));
	CHECK(debug_is("a\n"));
	CHECK(drawn_length == 0U);
	kern_logf("b\n");
	CHECK(ring_is("a\nb\n"));
	CHECK(drawn_is("b\n"));
}

/* Case 2 and 3: the names that pick classes. */
static void
test_names(void)
{
	/* One class. */
	reset();
	kern_log_debug_configure("i915", 4, 0);
	log_each_class();
	CHECK(drawn_is("i\n"));

	/* gpu: the nine drivers, not the boot class. */
	reset();
	kern_log_debug_configure("gpu", 3, 0);
	log_each_class();
	CHECK(drawn_is("i\nx\nn\na\nv\np\nm\ng\ne\n"));

	/* all: every class. */
	reset();
	kern_log_debug_configure("all", 3, 0);
	log_each_class();
	CHECK(drawn_is("i\nx\nn\na\nv\np\nm\ng\ne\nb\nh\nf\ns\nu\nt\nk\nc\nd\nw\n"));

	/* off and no value: no class. */
	reset();
	kern_log_debug_configure("off", 3, 0);
	log_each_class();
	CHECK(drawn_length == 0U);
	reset();
	kern_log_debug_configure(NULL, 0, 0);
	log_each_class();
	CHECK(drawn_length == 0U);

	/* A list is the sum of its names; off adds nothing. */
	reset();
	kern_log_debug_configure("off,xe", 6, 0);
	log_each_class();
	CHECK(drawn_is("x\n"));
	reset();
	kern_log_debug_configure("nvrtx,boot", 10, 0);
	log_each_class();
	CHECK(drawn_is("n\nb\n"));
	reset();
	kern_log_debug_configure("hal", 3, 0);
	log_each_class();
	CHECK(drawn_is("h\n"));
	reset();
	kern_log_debug_configure("amdrdna", 7, 0);
	log_each_class();
	CHECK(drawn_is("a\n"));
	reset();
	kern_log_debug_configure("videocore", 9, 0);
	log_each_class();
	CHECK(drawn_is("v\n"));
	reset();
	kern_log_debug_configure("powervr", 7, 0);
	log_each_class();
	CHECK(drawn_is("p\n"));
	reset();
	kern_log_debug_configure("mali", 4, 0);
	log_each_class();
	CHECK(drawn_is("m\n"));
	reset();
	kern_log_debug_configure("ghci", 4, 0);
	log_each_class();
	CHECK(drawn_is("g\n"));
	reset();
	kern_log_debug_configure("venus", 5, 0);
	log_each_class();
	CHECK(drawn_is("e\n"));
	reset();
	kern_log_debug_configure("platform", 8, 0);
	log_each_class();
	CHECK(drawn_is("f\n"));
	reset();
	kern_log_debug_configure("storage", 7, 0);
	log_each_class();
	CHECK(drawn_is("s\n"));
	reset();
	kern_log_debug_configure("usb", 3, 0);
	log_each_class();
	CHECK(drawn_is("u\n"));
	reset();
	kern_log_debug_configure("net", 3, 0);
	log_each_class();
	CHECK(drawn_is("t\n"));
	reset();
	kern_log_debug_configure("input", 5, 0);
	log_each_class();
	CHECK(drawn_is("k\n"));
	reset();
	kern_log_debug_configure("acpi", 4, 0);
	log_each_class();
	CHECK(drawn_is("c\n"));
	reset();
	kern_log_debug_configure("audio", 5, 0);
	log_each_class();
	CHECK(drawn_is("d\n"));
	reset();
	kern_log_debug_configure("power", 5, 0);
	log_each_class();
	CHECK(drawn_is("w\n"));

	/* A step of the boot is a diagnostic of the class boot. */
	reset();
	kern_log_boot_step("step");
	CHECK(ring_is("boot: at 0 ms: step\n"));
	CHECK(drawn_length == 0U);
	reset();
	kern_log_debug_configure("boot", 4, 0);
	kern_log_boot_step("step");
	CHECK(drawn_is("boot: at 0 ms: step\n"));
}

/* Case 4 and 14: a name the log does not know is left out, noted, and counted. */
static void
test_unknown(void)
{
	const char *first;

	/* One unknown name: the known one still draws, and the note is exact. */
	reset();
	kern_log_debug_configure("xe,nosuch", 9, 0);
	log_each_class();
	CHECK(drawn_is("kmsg: kmsg.debug= names no class nosuch; it is ignored\n"
	    "x\n"));
	CHECK(ring_is("kmsg: kmsg.debug= names no class nosuch; it is ignored\n"
	    "i\nx\nn\na\nv\np\nm\ng\ne\nb\nh\nf\ns\nu\nt\nk\nc\nd\nw\n"));
	CHECK(kern_log_debug_unknown(&first) == 1U);
	CHECK(strcmp(first, "nosuch") == 0);

	/* Two unknown names: two notes. */
	reset();
	kern_log_debug_configure("x,y", 3, 0);
	CHECK(ring_is("kmsg: kmsg.debug= names no class x; it is ignored\n"
	    "kmsg: kmsg.debug= names no class y; it is ignored\n"));
	CHECK(kern_log_debug_unknown(&first) == 2U);
	CHECK(strcmp(first, "x") == 0);

	/* A name of 16 bytes is written as its first 15. */
	reset();
	kern_log_debug_configure("abcdefghijklmnop", 16, 0);
	CHECK(ring_is("kmsg: kmsg.debug= names no class abcdefghijklmno; it is ignored\n"));
	CHECK(kern_log_debug_unknown(&first) == 1U);
	CHECK(strcmp(first, "abcdefghijklmno") == 0);

	/* A name that begins like a class is not that class. */
	reset();
	kern_log_debug_configure("i9151,xee", 9, 0);
	drawn_length = 0;
	log_each_class();
	CHECK(drawn_length == 0U);
	CHECK(kern_log_debug_unknown(&first) == 2U);

	/* A later configure forgets the count. */
	reset();
	kern_log_debug_configure("xe,nosuch,bad", 13, 0);
	CHECK(kern_log_debug_unknown(&first) == 2U);
	CHECK(strcmp(first, "nosuch") == 0);
	kern_log_debug_configure("xe", 2, 0);
	CHECK(kern_log_debug_unknown(&first) == 0U);
	CHECK(kern_log_debug_unknown(NULL) == 0U);
}

/* Case 5: the length is the end of the value. */
static void
test_length(void)
{
	char *value;

	/* A value cut by its length: the bytes after it are not read (AddressSanitizer sees them). */
	reset();
	value = malloc(4);
	CHECK(value != NULL);
	memcpy(value, "i915", 4);
	kern_log_debug_configure(value, 4, 0);
	log_each_class();
	CHECK(drawn_is("i\n"));
	free(value);

	/* The text goes on past the length, with another class. */
	reset();
	kern_log_debug_configure("i915,xe", 4, 0);
	log_each_class();
	CHECK(drawn_is("i\n"));

	/* A length that ends in the middle of a name makes it another name. */
	reset();
	kern_log_debug_configure("i915,xe", 6, 0);
	drawn_length = 0;
	log_each_class();
	CHECK(drawn_is("i\n"));
	CHECK(kern_log_debug_unknown(NULL) == 1U);
}

/* Case 6: a value that names no class is never drawn. */
static void
test_out_of_range(void)
{
	reset();
	kern_log_debug_configure("all", 3, 0);
	kern_logf_debug(KERN_LOG_CLASS_COUNT, "c\n");
	kern_logf_debug((enum kern_log_class)99, "d\n");
	CHECK(ring_is("c\nd\n"));
	CHECK(debug_is("c\nd\n"));
	CHECK(drawn_length == 0U);
}

/* Case 7: a quiet log draws nothing, and shows progress for each record. */
static void
test_quiet(void)
{
	reset();
	kern_log_debug_configure("i915", 4, 0);
	kern_log_set_quiet(1);
	kern_logf_debug(KERN_LOG_CLASS_I915, "a\n");
	CHECK(drawn_length == 0U);
	CHECK(progress_calls == 1U);
	kern_logf_debug(KERN_LOG_CLASS_XE, "b\n");
	CHECK(drawn_length == 0U);
	CHECK(progress_calls == 2U);
	CHECK(ring_is("a\nb\n"));
	CHECK(debug_is("a\nb\n"));
}

/* Case 8: a missing format, and a long record. */
static void
test_format(void)
{
	char *text;
	char *buffer;
	size_t length;
	size_t at;
	const char *missing;

	/* A missing format logs nothing. */
	reset();
	missing = NULL;
	kern_logf_debug(KERN_LOG_CLASS_I915, missing, 0);
	CHECK(ring_is(""));

	/* A record of 600 bytes is cut at 511, as kern_logf() cuts it. */
	reset();
	text = malloc(601);
	CHECK(text != NULL);
	for (at = 0; at < 600; at++)
		text[at] = 'k';
	text[600] = '\0';
	kern_logf_debug(KERN_LOG_CLASS_I915, "%s", text);
	buffer = ring_text(&length);
	CHECK(length == 511U);
	CHECK(buffer[510] == 'k');
	free(buffer);
	free(text);
}

/* The first report of case 9, worked out by hand. */
#define FIRST_REPORT \
	"kmsg: step: console drew 3 records, 30 bytes in 3000 us; " \
	"waited 5000 us; debug port 5000 us; " \
	"kept off the console 2 records, 10 bytes " \
	"(i915 1, xe 1, nvrtx 0, amdrdna 0, videocore 0, powervr 0, mali 0, ghci 0, venus 0, boot 0, hal 0, ucsi 0, platform 0, storage 0, usb 0, net 0, input 0, acpi 0, audio 0, power 0); " \
	"0 records not timed\n"

/* Case 9: the report, with the counts worked out by hand. */
static void
test_report(void)
{
	char second[512];

	/*
	 * Three records of ten bytes are drawn (six readings each: 1000 us for
	 * the wait, 1000 us for the drawing and 1000 us for the debug port),
	 * and two diagnostics of five bytes are not (four readings each: 1000
	 * us for the wait and 1000 us for the port).  So the wait is 5000 us, the
	 * drawing 3000 us and the port 5000 us.
	 */
	reset();
	kern_logf("123456789\n");
	kern_logf("123456789\n");
	kern_logf("123456789\n");
	kern_logf_debug(KERN_LOG_CLASS_I915, "abcd\n");
	kern_logf_debug(KERN_LOG_CLASS_XE, "abcd\n");
	CHECK(counter_reads == 3U * 6U + 2U * 4U);
	kern_log_console_report("step");
	CHECK(last_line_is(FIRST_REPORT));

	/*
	 * The report is a diagnostic of the boot class, kept off the console, so
	 * the second report counts it: a wait and a port of 1000 us more, and one
	 * more record of the boot class that was not drawn, with the bytes of the
	 * first report's text.
	 */
	CHECK(drawn_length == 30U);
	kern_log_console_report(NULL);
	snprintf(second, sizeof(second),
	    "kmsg: -: console drew 3 records, 30 bytes in 3000 us; "
	    "waited 6000 us; debug port 6000 us; "
	    "kept off the console 3 records, %zu bytes "
	    "(i915 1, xe 1, nvrtx 0, amdrdna 0, videocore 0, powervr 0, mali 0, ghci 0, venus 0, boot 1, hal 0, ucsi 0, platform 0, storage 0, usb 0, net 0, input 0, acpi 0, audio 0, power 0); "
	    "0 records not timed\n",
	    10U + strlen(FIRST_REPORT));
	CHECK(last_line_is(second));
	CHECK(drawn_length == 30U);
}

/*
 * Case 10: a record written while its CPU holds the consoles is not timed.
 *
 * The outer record reads the counter at 1000, 2000 and 3000 (the wait and
 * before the drawing); the record the drawing writes reads six times
 * (4000 to 9000); the outer then reads 10000 after the drawing, so the
 * drawing took 7000 us, and 11000 and 12000 around the debug port.
 */
static void
test_nested(void)
{
	reset();
	draw_logs_inside = 1;
	kern_logf("outer\n");
	kern_log_console_report("nested");
	CHECK(last_line_is("kmsg: nested: console drew 1 records, 6 bytes in 7000 us; "
	    "waited 1000 us; debug port 1000 us; "
	    "kept off the console 0 records, 0 bytes "
	    "(i915 0, xe 0, nvrtx 0, amdrdna 0, videocore 0, powervr 0, mali 0, ghci 0, venus 0, boot 0, hal 0, ucsi 0, platform 0, storage 0, usb 0, net 0, input 0, acpi 0, audio 0, power 0); "
	    "1 records not timed\n"));
}

/* Case 11: with no console published, nothing is drawn or counted as drawn. */
static void
test_no_console(void)
{
	reset();
	klog_console_draw = NULL;
	kern_logf("x\n");
	kern_log_console_report("none");
	CHECK(last_line_is("kmsg: none: console drew 0 records, 0 bytes in 0 us; "
	    "waited 1000 us; debug port 1000 us; "
	    "kept off the console 0 records, 0 bytes "
	    "(i915 0, xe 0, nvrtx 0, amdrdna 0, videocore 0, powervr 0, mali 0, ghci 0, venus 0, boot 0, hal 0, ucsi 0, platform 0, storage 0, usb 0, net 0, input 0, acpi 0, audio 0, power 0); "
	    "0 records not timed\n"));
}

/* Case 12: when a diagnostic is known to have been kept off the screen. */
static void
test_hidden(void)
{
	reset();
	CHECK(kern_log_debug_hidden() == 0);

	/* A drawn diagnostic and a record of the kernel hide nothing. */
	kern_log_debug_configure("i915", 4, 0);
	kern_logf_debug(KERN_LOG_CLASS_I915, "a\n");
	kern_logf("b\n");
	CHECK(kern_log_debug_hidden() == 0);

	/* A diagnostic of a class not named, on a loud log, does. */
	kern_logf_debug(KERN_LOG_CLASS_XE, "c\n");
	CHECK(kern_log_debug_hidden() == 1);

	/* On a quiet log it does not (a panic draws a quiet log again anyway). */
	reset();
	kern_log_set_quiet(1);
	kern_logf_debug(KERN_LOG_CLASS_XE, "d\n");
	CHECK(kern_log_debug_hidden() == 0);
}

/* Case 13: kmsg=console adds every class to the names. */
static void
test_console_flag(void)
{
	reset();
	kern_log_debug_configure("xe", 2, 1);
	log_each_class();
	CHECK(drawn_is("i\nx\nn\na\nv\np\nm\ng\ne\nb\nh\nf\ns\nu\nt\nk\nc\nd\nw\n"));
	reset();
	kern_log_debug_configure(NULL, 0, 1);
	log_each_class();
	CHECK(drawn_is("i\nx\nn\na\nv\np\nm\ng\ne\nb\nh\nf\ns\nu\nt\nk\nc\nd\nw\n"));
}

/* Case 15: a counter that cannot be read leaves the times out and counts the record. */
static void
test_counter_fails(void)
{
	reset();
	counter_works = 0;
	kern_logf("12345\n");
	kern_log_console_report("blind");
	CHECK(last_line_is("kmsg: blind: console drew 1 records, 6 bytes in 0 us; "
	    "waited 0 us; debug port 0 us; "
	    "kept off the console 0 records, 0 bytes "
	    "(i915 0, xe 0, nvrtx 0, amdrdna 0, videocore 0, powervr 0, mali 0, ghci 0, venus 0, boot 0, hal 0, ucsi 0, platform 0, storage 0, usb 0, net 0, input 0, acpi 0, audio 0, power 0); "
	    "1 records not timed\n"));
}

/* Case 16: a held log keeps a record off the console and off the debug console. */
static void
test_held(void)
{
	reset();
	CHECK(kern_log_console_held() == 0);
	CHECK(kern_log_hold_console(1) == 1);
	CHECK(kern_log_console_held() == 1);
	CHECK(kern_log_debug_hidden() == 0);
	kern_logf("a\n");
	CHECK(drawn_length == 0U);
	CHECK(debug_length == 0U);
	CHECK(ring_is("a\n"));
	CHECK(kern_log_debug_hidden() == 1);
	CHECK(progress_calls == 0U);
}

/* Case 17: a held log still draws the classes kmsg.debug= named, and nothing else. */
static void
test_held_named(void)
{
	reset();
	kern_log_debug_configure("net", 3, 0);
	(void)kern_log_hold_console(1);
	kern_logf_debug(KERN_LOG_CLASS_NET, "t\n");
	kern_logf_debug(KERN_LOG_CLASS_XE, "x\n");
	kern_logf("k\n");
	CHECK(drawn_is("t\n"));
	CHECK(debug_is("t\n"));
	CHECK(ring_is("t\nx\nk\n"));
}

/* Logs a record of the kernel and one of each class, on a held log, and checks that all are drawn. */
static void
check_held_all(void)
{
	(void)kern_log_hold_console(1);
	kern_logf("K\n");
	log_each_class();
	CHECK(drawn_is("K\ni\nx\nn\na\nv\np\nm\ng\ne\nb\nh\nf\ns\nu\nt\nk\nc\nd\nw\n"));
	CHECK(debug_is("K\ni\nx\nn\na\nv\np\nm\ng\ne\nb\nh\nf\ns\nu\nt\nk\nc\nd\nw\n"));
	CHECK(kern_log_debug_hidden() == 0);
}

/* Case 18: with every class named, the hold has no effect (kmsg=console, all, or every name). */
static void
test_held_all(void)
{
	static const char names[] = "i915,xe,nvrtx,amdrdna,videocore,powervr,mali,ghci,venus,"
	    "boot,hal,ucsi,platform,storage,usb,net,input,acpi,audio,power";

	reset();
	kern_log_debug_configure(NULL, 0, 1);
	check_held_all();

	reset();
	kern_log_debug_configure("all", 3, 0);
	check_held_all();

	reset();
	kern_log_debug_configure(names, sizeof(names) - 1U, 0);
	check_held_all();
}

/* Case 19: quiet and held together: nothing is drawn, progress is shown, and loud again stays held. */
static void
test_held_quiet(void)
{
	reset();
	kern_log_set_quiet(1);
	(void)kern_log_hold_console(1);
	kern_logf("a\n");
	kern_logf("b\n");
	CHECK(drawn_length == 0U);
	CHECK(progress_calls == 2U);
	CHECK(debug_is("a\nb\n"));

	kern_log_set_quiet(0);
	kern_logf("c\n");
	CHECK(drawn_length == 0U);
	CHECK(progress_calls == 2U);
	CHECK(debug_is("a\nb\n"));
	CHECK(ring_is("a\nb\nc\n"));
}

/* Case 20: let go and held again; only what came while let go is drawn. */
static void
test_held_let_go(void)
{
	reset();
	(void)kern_log_hold_console(1);
	kern_logf("a\n");
	CHECK(kern_log_hold_console(0) == 1);
	CHECK(kern_log_console_held() == 0);
	kern_logf("b\n");
	(void)kern_log_hold_console(1);
	kern_logf("c\n");
	CHECK(drawn_is("b\n"));
	CHECK(debug_is("b\n"));
	CHECK(ring_is("a\nb\nc\n"));
}

/* Case 21: what was drawn before the hold stays drawn; what came after is never drawn. */
static void
test_held_order(void)
{
	reset();
	kern_logf("A\n");
	(void)kern_log_hold_console(1);
	kern_logf("B\n");
	CHECK(drawn_is("A\n"));
	CHECK(ring_is("A\nB\n"));
}

/* Case 22: holding while this CPU draws cannot wait for the record; letting go never waits. */
static void
test_held_while_drawing(void)
{
	reset();
	draw_holds_inside = 1;
	kern_logf("abc\n");
	CHECK(inside_reported == 0);
	CHECK(kern_log_console_held() == 1);

	/* The record being drawn is finished, and the next one is not drawn. */
	kern_logf("d\n");
	CHECK(drawn_is("abc\n"));
	CHECK(ring_is("abc\nd\n"));

	reset();
	draw_holds_inside = 0;
	kern_logf("e\n");
	CHECK(inside_reported == 1);
}

int
main(void)
{
	test_default();
	test_names();
	test_unknown();
	test_length();
	test_out_of_range();
	test_quiet();
	test_format();
	test_report();
	test_nested();
	test_no_console();
	test_hidden();
	test_console_flag();
	test_counter_fails();
	test_held();
	test_held_named();
	test_held_all();
	test_held_quiet();
	test_held_let_go();
	test_held_order();
	test_held_while_drawing();
	printf("klog-debug-host-test: PASS\n");
	return 0;
}
