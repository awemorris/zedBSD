/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the panic path's state machine in src/kern/panic.c: which
 * CPU owns a panic, what a second entry on the owner or on another CPU
 * does, that the stage only moves forward, how the other CPUs are asked to
 * stop and counted, and where the reset or the halt is reached; what
 * kernel_fatal_handler() does with a stop the HAL has already printed and
 * propagated; and that kern_fatal() and kern_panic_fault() draw the ring's
 * last lines again when the screen missed some.
 *
 * The kernel source is included, and everything it calls outside it is a
 * stand-in defined here: the CPU identity, the stop of a CPU (which jumps
 * back to the test with longjmp, as the real one never returns), the
 * platform reset, the clock counter (which advances a fixed step at each
 * read, so a wait is a count of reads), the ring's record and the console.
 *
 * The expected values are worked out by hand from the rules of the panic
 * path, not taken from what the code answers.
 *
 * Build and run from the top of the tree (clang the same way):
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/panic-state-host-test.c -o build/tmp/panic-state-host-test && \
 *     build/tmp/panic-state-host-test
 *
 * The last line is "PASS" or "FAIL".
 */

#include "../src/kern/panic.c"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* How a scenario ended. */
enum exit_kind {
	EXIT_RETURN = 0,	/* the function returned */
	EXIT_PARK,		/* hal_cpu_park() */
	EXIT_PANIC_ALL,		/* hal_cpu_panic_all() */
	EXIT_HALT,		/* hal_halt() */
	EXIT_HAL_FATAL,		/* hal_fatal() */
	EXIT_RESET		/* kern_platform_panic_reset() */
};

/* The counter's rate and step: 1000 counts a second, 10 counts a read. */
#define CLOCK_FREQUENCY	1000U
#define CLOCK_STEP	10U

/* The most output and records a scenario keeps. */
#define OUT_SIZE	4096U
#define RECORDS_MAX	8U
#define RECORD_SIZE	256U

static int failures;
static int checks;

static jmp_buf env;

/* The world the stand-ins model. */
static unsigned cpu_total;
static struct hal_cpu_mask cpu_ready;
static hal_cpu_id_t cpu_now;
static unsigned park_on_notify;		/* bit for each CPU that parks when notified */
static unsigned notified[8];
static unsigned park_calls;
static unsigned reset_calls;
static unsigned halt_calls;
static unsigned fatal_calls;
static const char *fatal_file;		/* the arguments of the last hal_fatal() */
static int fatal_line;
static const char *fatal_message;
static unsigned reveal_calls;
static int counter_available;
static uint64_t clock_now;
static unsigned clock_reads;
static char out[OUT_SIZE];
static size_t out_length;
static char log_text[OUT_SIZE];
static char records[RECORDS_MAX][RECORD_SIZE];
static unsigned record_count;
static unsigned last_stage;
static int console_published;		/* kern_log_console_current() answers the kernel's console */
static int log_quiet;			/* kern_log_quiet() answers this */
static int hal_fatal_calls_handler;	/* hal_fatal() goes on into kernel_fatal_handler() */
static int stage_seen_wait;		/* a stand-in was called with the stage at WAIT */
static unsigned reveal_stage[4];	/* the stage at each reveal */
static size_t reveal_out_length[4];	/* how much output there was at each reveal */
static int text_dropped;		/* kern_text_try_dropped() answers this */
static int debug_hidden;		/* kern_log_debug_hidden() answers this */
static unsigned fatal_begins;		/* how many begins there were at hal_fatal() */
static unsigned begin_calls;		/* kern_text_fatal_draw_begin() */
static unsigned begin_reveals;		/* how many reveals there were at the first begin */
static size_t begin_out_length;		/* how much output there was at the first begin */
static unsigned replay_calls;		/* kern_log_replay_fatal() */
static unsigned replay_lines;		/* its arguments, the last call */
static size_t replay_bytes;
static unsigned replay_reveals;		/* how many reveals there were at the call */
static unsigned replay_begins;		/* how many begins there were at the call */
static kern_log_console_fn replay_put;
#define REPLAY_TEXT "replayed\n"

/* Hooks a scenario sets to cause a nested panic or a late park. */
static void (*record_hook)(void);
static void (*notify_hook)(void);
static void (*reset_hook)(void);
static void (*counter_hook)(void);
static void (*reveal_hook)(void);
static unsigned counter_hook_at;

static void expect(int condition, const char *what);
static void note_stage(const char *where);
static int run(void (*function)(void));
static void world_reset(void);
static void world_cpus(unsigned total, hal_cpu_id_t current, unsigned parking);
static void ring_reset(void);

/*
 * Stand-ins for what panic.c calls.
 */

hal_cpu_id_t
hal_cpu_current(void)
{
	return cpu_now;
}

unsigned
hal_cpu_count(void)
{
	return cpu_total;
}

void
hal_cpu_ready_mask(
	struct hal_cpu_mask *result)
{
	*result = cpu_ready;
}

int
hal_cpu_notify(
	hal_cpu_id_t cpu)
{
	note_stage("notify");
	notified[cpu]++;

	/* A CPU that parks when notified does so as the interrupt handler would. */
	if ((park_on_notify & (1U << cpu)) != 0U)
		(void)panic_bit_set(panic_parked_bits, cpu);

	if (notify_hook != NULL) {
		void (*hook)(void) = notify_hook;

		notify_hook = NULL;
		hook();
	}
	return 0;
}

_Noreturn void
hal_cpu_park(void)
{
	note_stage("park");
	park_calls++;
	longjmp(env, EXIT_PARK);
}

_Noreturn void
hal_cpu_panic_all(void)
{
	note_stage("panic_all");
	longjmp(env, EXIT_PANIC_ALL);
}

void
hal_halt(void)
{
	note_stage("halt");
	halt_calls++;
	longjmp(env, EXIT_HALT);
}

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	note_stage("hal_fatal");
	fatal_calls++;
	fatal_begins = begin_calls;
	fatal_file = file;
	fatal_line = line;
	fatal_message = message;

	/* The HAL of P9 finishes its stop in the kernel; a scenario asks for that. */
	if (hal_fatal_calls_handler)
		kernel_fatal_handler(file, line, message);
	longjmp(env, EXIT_HAL_FATAL);
}

bool
hal_irq_disable(void)
{
	note_stage("irq_disable");
	return true;
}

void
hal_putc(
	int c)
{
	if (out_length + 1U < sizeof(out)) {
		out[out_length++] = (char)c;
		out[out_length] = '\0';
	}
}

kern_log_console_fn
kern_log_console_current(void)
{
	return console_published ? kern_text_kernel_putc : NULL;
}

int
kern_log_quiet(void)
{
	return log_quiet;
}

void
kern_log_console_putc(
	int character)
{
	note_stage("putc");
	hal_putc(character);
}

void
kern_text_kernel_putc(
	int character)
{
	hal_putc(character);
}

void
kern_text_putc_fatal(
	int character)
{
	hal_putc(character);
}

void
kern_text_reveal_fatal(void)
{
	void (*hook)(void);

	note_stage("reveal");
	if (reveal_calls < 4U) {
		reveal_stage[reveal_calls] = panic_stage;
		reveal_out_length[reveal_calls] = out_length;
	}
	reveal_calls++;

	/* The real one ends the quiet boot's silence. */
	log_quiet = 0;
	if (reveal_hook != NULL) {
		hook = reveal_hook;
		reveal_hook = NULL;
		hook();
	}
}

int
kern_text_try_dropped(void)
{
	return text_dropped;
}

int
kern_log_debug_hidden(void)
{
	return debug_hidden;
}

void
kern_text_fatal_draw_begin(void)
{
	note_stage("begin");
	if (begin_calls == 0U) {
		begin_reveals = reveal_calls;
		begin_out_length = out_length;
	}
	begin_calls++;
}

size_t
kern_log_replay_fatal(
	kern_log_console_fn put,
	unsigned lines,
	size_t bytes)
{
	size_t index;

	note_stage("replay");
	replay_calls++;
	replay_lines = lines;
	replay_bytes = bytes;
	replay_reveals = reveal_calls;
	replay_begins = begin_calls;
	replay_put = put;

	/* Draws with the routine it was given, as the log does. */
	for (index = 0U; index < sizeof(REPLAY_TEXT) - 1U; index++)
		put((unsigned char)REPLAY_TEXT[index]);
	return sizeof(REPLAY_TEXT) - 1U;
}

void
kern_log_record_fatal(
	const char *text)
{
	void (*hook)(void);

	note_stage("record");
	if (record_count < RECORDS_MAX) {
		strncpy(records[record_count], text, RECORD_SIZE - 1U);
		records[record_count][RECORD_SIZE - 1U] = '\0';
	}
	record_count++;
	if (record_hook != NULL) {
		hook = record_hook;
		record_hook = NULL;
		hook();
	}
}

void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;
	size_t used;

	used = strlen(log_text);
	va_start(arguments, format);
	(void)vsnprintf(log_text + used, sizeof(log_text) - used, format, arguments);
	va_end(arguments);
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	(void)milliseconds;
	return 0U;
}

uint64_t
sched_ticks(void)
{
	return 1U;
}

void
sched_sleep(
	uint64_t timeout_tick)
{
	(void)timeout_tick;
}

bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	void (*hook)(void);

	note_stage("counter");
	if (!counter_available)
		return false;

	/* A scenario's hook fires when the read it names comes. */
	if (counter_hook != NULL && clock_reads == counter_hook_at) {
		hook = counter_hook;
		counter_hook = NULL;
		hook();
	}
	*counter = clock_now;
	*frequency_hz = CLOCK_FREQUENCY;
	clock_now += CLOCK_STEP;
	clock_reads++;
	return true;
}

void
kern_platform_panic_reset(void)
{
	void (*hook)(void);

	note_stage("reset");
	reset_calls++;
	if (reset_hook != NULL) {
		hook = reset_hook;
		reset_hook = NULL;
		hook();
	}
	longjmp(env, EXIT_RESET);
}

/*
 * The test.
 */

static void
expect(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Checks that the stage only moved forward since the last stand-in was called. */
static void
note_stage(
	const char *where)
{
	checks++;
	if (panic_stage < last_stage) {
		failures++;
		printf("FAIL: the stage went back from %u to %u at %s\n",
		       last_stage, (unsigned)panic_stage, where);
	}
	last_stage = panic_stage;
	if (panic_stage == KERN_PANIC_STAGE_WAIT)
		stage_seen_wait = 1;
}

/* Runs a scenario; returns how it ended. */
static int
run(
	void (*function)(void))
{
	int how;

	how = setjmp(env);
	if (how == 0) {
		function();
		return EXIT_RETURN;
	}
	return how;
}

/* Clears the panic path's state and the stand-ins, for a new scenario. */
static void
world_reset(void)
{
	unsigned index;

	panic_owner = 0U;
	panic_stage = KERN_PANIC_STAGE_NONE;
	panic_depth = 0U;
	panic_quiet = 0U;
	panic_stop_request = 0U;
	for (index = 0U; index < PANIC_CPU_WORDS; index++) {
		panic_parked_bits[index] = 0U;
		panic_entered_bits[index] = 0U;
	}
	kern_panic_policy_default(&panic_policy);
	panic_test_fault_address = KERN_PANIC_TEST_FAULT_ADDRESS;

	memset(notified, 0, sizeof(notified));
	park_calls = 0U;
	reset_calls = 0U;
	halt_calls = 0U;
	fatal_calls = 0U;
	fatal_file = NULL;
	fatal_line = 0;
	fatal_message = NULL;
	reveal_calls = 0U;
	counter_available = 1;
	clock_now = 0U;
	clock_reads = 0U;
	record_hook = NULL;
	notify_hook = NULL;
	reset_hook = NULL;
	counter_hook = NULL;
	counter_hook_at = 0U;
	reveal_hook = NULL;
	text_dropped = 0;
	debug_hidden = 0;
	fatal_begins = 0U;
	begin_calls = 0U;
	begin_reveals = 0U;
	begin_out_length = 0U;
	replay_calls = 0U;
	replay_lines = 0U;
	replay_bytes = 0U;
	replay_reveals = 0U;
	replay_begins = 0U;
	replay_put = NULL;
	panic_takeover_cpu = 0U;
	last_stage = 0U;
	console_published = 1;
	log_quiet = 0;
	hal_fatal_calls_handler = 0;
	stage_seen_wait = 0;
	memset(reveal_stage, 0, sizeof(reveal_stage));
	memset(reveal_out_length, 0, sizeof(reveal_out_length));
	ring_reset();
	world_cpus(3U, 0U, 0x6U);
}

static void
ring_reset(void)
{
	out[0] = '\0';
	out_length = 0U;
	log_text[0] = '\0';
	memset(records, 0, sizeof(records));
	record_count = 0U;
}

/* total CPUs, all up; current is this CPU; parking is the bits that park when notified. */
static void
world_cpus(
	unsigned total,
	hal_cpu_id_t current,
	unsigned parking)
{
	unsigned cpu;

	cpu_total = total;
	cpu_now = current;
	park_on_notify = parking;
	memset(&cpu_ready, 0, sizeof(cpu_ready));
	for (cpu = 0U; cpu < total; cpu++)
		cpu_ready.bits[0] |= (uint64_t)1 << cpu;
}

/* Position of text in the output, or -1. */
static long
out_find(
	const char *text)
{
	const char *at;

	at = strstr(out, text);
	return at == NULL ? -1L : (long)(at - out);
}

static void
call_fatal(void)
{
	kern_fatal("file.c", 42, "boom");
}

static void
call_fatal_nested(void)
{
	kern_fatal("nested.c", 7, "again");
}

static void
call_handler(void)
{
	kernel_fatal_handler("f.c", 1, "m");
}

static void
call_handler_null(void)
{
	kernel_fatal_handler(NULL, 7, NULL);
}

static void
call_set_no_counter(void)
{
	counter_available = 0;
}

static void
call_handler_nested(void)
{
	kernel_fatal_handler("n.c", 9, "again");
}

static void
call_hal_fatal(void)
{
	hal_fatal("h.c", 3, "hal");
}

static void
call_fault(void)
{
	kern_panic_fault(14U, 0x1000U, 0x10U, 2U);
}

static void
call_stop_others(void)
{
	panic_stop_others();
}

static void
park_cpu_two(void)
{
	(void)panic_bit_set(panic_parked_bits, 2U);
}

static void
call_check_stop(void)
{
	kern_panic_check_stop();
}

static void
call_test_main(void)
{
	kern_panic_test_main(NULL);
}

/* The owner, the policy reboots: record, caller, stop, countdown, reset, in that order. */
static void
test_owner_reboot(void)
{
	int how;

	world_reset();
	how = run(call_fatal);

	/* Three CPUs; this one is the owner, the two others park when notified. */
	expect(how == EXIT_RESET, "reboot: ends in the platform reset");
	expect(reset_calls == 1U, "reboot: the reset is called once");
	expect(panic_stage == KERN_PANIC_STAGE_RESET, "reboot: the stage is RESET");
	expect(panic_owner == 1U, "reboot: CPU 0 owns the panic");
	expect(notified[0] == 0U && notified[1] == 1U && notified[2] == 1U,
	       "reboot: every other CPU is notified once, this one not");

	/* The ring keeps the record first and the caller after it. */
	expect(record_count == 2U, "reboot: two records");
	expect(strncmp(records[0], "fatal: file.c:42: boom\n", 24) == 0,
	       "reboot: the first record names the site");
	expect(strncmp(records[1], "fatal: caller ", 14) == 0,
	       "reboot: the second record names the caller");

	/* The screen shows them in the same order, then the stop, the countdown and the last line. */
	expect(out_find("fatal: file.c:42: boom\n") == 0L, "reboot: the record is printed first");
	expect(out_find("fatal: caller ") > out_find("boom"), "reboot: the caller is printed after the record");
	expect(out_find("panic: 2 of 2 other CPUs stopped\n") > out_find("fatal: caller "),
	       "reboot: the stop count follows the caller");
	expect(out_find("): 10 9 8 7 6 5 4 3 2 1 \n") > out_find("2 of 2"),
	       "reboot: the countdown follows the stop count");
	expect(out_find("panic: rebooting now\n") > out_find("1 \n"),
	       "reboot: the last line closes the countdown");
	expect(reveal_calls == 2U, "reboot: the console is revealed before the report and after the stop");
	expect(begin_calls == 1U && begin_reveals == 1U && begin_out_length == 0U,
	       "reboot: the fatal drawing begins once, after the first reveal and before any output");
	expect(replay_calls == 0U, "reboot: nothing is drawn again");

	/* The countdown took 10 s of the counter: 10000 counts, in 10 count steps. */
	expect(clock_now >= 10000U, "reboot: the wait lasted 10 s of counter");
}

/* panic.wait=0 resets without a countdown. */
static void
test_wait_zero(void)
{
	world_reset();
	panic_policy.wait_seconds = 0U;
	expect(run(call_fatal) == EXIT_RESET, "wait=0: resets");
	expect(out_find("rebooting in") < 0L, "wait=0: no countdown");
	expect(out_find("panic: rebooting now\n") >= 0L, "wait=0: the last line is printed");
	expect(clock_now < 1000U, "wait=0: no second of waiting after the stop");
}

/* panic.action=halt: the others stop, then the HAL owns the stop; no reset. */
static void
test_owner_halt(void)
{
	world_reset();
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	expect(run(call_fatal) == EXIT_HAL_FATAL, "halt: leaves the stop to hal_fatal");
	expect(reset_calls == 0U, "halt: no reset");
	expect(panic_stage == KERN_PANIC_STAGE_HALTING, "halt: the stage is HALTING");
	expect(out_find("panic: 2 of 2 other CPUs stopped\n") >= 0L, "halt: the stop count is printed");
	expect(out_find("fatal: caller ") >= 0L, "halt: the caller is printed");
	expect(out_find("rebooting") < 0L, "halt: no reboot line");
	expect(notified[1] == 1U && notified[2] == 1U, "halt: the others are notified");
	expect(begin_calls == 1U && begin_reveals == 1U && begin_out_length == 0U,
	       "halt: the fatal drawing begins before the HAL's stop, after the reveal");
	expect(fatal_calls == 1U && fatal_begins == 1U, "halt: the HAL's stop comes after the begin");
}

/* No counter: a reboot policy halts, and the stop is not waited for. */
static void
test_no_counter(void)
{
	world_reset();
	counter_available = 0;
	expect(run(call_fatal) == EXIT_HAL_FATAL, "no counter: halts through hal_fatal");
	expect(reset_calls == 0U, "no counter: no reset");
	expect(out_find("panic: asked 2 other CPUs to stop\n") >= 0L, "no counter: says it asked, not how many stopped");
	expect(out_find("of 2 other CPUs stopped") < 0L, "no counter: no count of stopped CPUs");
}

/* A panic.test=fault load that does not fault is reported as such. */
static void
test_fault_no_fault(void)
{
	static volatile uint32_t readable;

	world_reset();
	panic_policy.test_kind = KERN_PANIC_TEST_FAULT;
	panic_test_fault_address = (uintptr_t)&readable;
	expect(run(call_test_main) == EXIT_RESET, "fault test: a load that works still panics");
	expect(strstr(records[0], "panic.test=fault: the load did not fault") != NULL,
	       "fault test: the record says the load did not fault");

	world_reset();
	panic_policy.test_kind = KERN_PANIC_TEST_FATAL;
	expect(run(call_test_main) == EXIT_RESET, "fatal test: panics");
	expect(strstr(records[0], "test panic requested by panic.test=") != NULL,
	       "fatal test: the record is the test's own");
	expect(fatal_calls == 0U, "fatal test: the HAL is not called directly");

	/* The hal kind calls hal_fatal() itself, with the test's own file, line and message. */
	world_reset();
	panic_policy.test_kind = KERN_PANIC_TEST_HAL;
	expect(run(call_test_main) == EXIT_HAL_FATAL, "hal test: ends in hal_fatal");
	expect(fatal_calls == 1U, "hal test: hal_fatal is called once");
	expect(fatal_message != NULL &&
	       strcmp(fatal_message, "test panic requested by panic.test=,hal") == 0,
	       "hal test: the message is the test's own");
	expect(fatal_file != NULL && strlen(fatal_file) >= 7U &&
	       strcmp(fatal_file + strlen(fatal_file) - 7U, "panic.c") == 0,
	       "hal test: the file is panic.c");
	expect(fatal_line > 0, "hal test: the line is set");

	/* None of kern_fatal()'s work happens: no record, no report, no stop, no reset. */
	expect(record_count == 0U, "hal test: nothing is recorded by the kernel");
	expect(out_length == 0U, "hal test: the kernel prints nothing");
	expect(panic_stage == KERN_PANIC_STAGE_NONE, "hal test: the panic stage is untouched");
	expect(park_calls == 0U && reset_calls == 0U && halt_calls == 0U,
	       "hal test: no park, reset or halt of the kernel's");
}

/* The stop wait: how it counts and when it ends early. */
static void
test_stop_count(void)
{
	world_reset();

	/* Both others park at once: the wait is not entered, one read of the counter. */
	panic_stop_request = 0U;
	(void)run(call_stop_others);
	expect(strcmp(out, "panic: 2 of 2 other CPUs stopped\n") == 0, "stop: both stop");
	expect(clock_reads == 1U, "stop: all stopped, so the wait ends at once");

	/* Only CPU 1 parks: waits the whole second, 1 start read and 100 reads of 10 counts. */
	world_reset();
	world_cpus(3U, 0U, 0x2U);
	(void)run(call_stop_others);
	expect(strcmp(out, "panic: 1 of 2 other CPUs stopped\n") == 0, "stop: one of two stops");
	expect(clock_reads == 101U, "stop: a CPU that does not stop costs one second");
	expect(clock_now == 1010U, "stop: the counter is 1010 after 101 reads");

	/* A CPU that is not in the mask read and parked does not count, and does not end the wait. */
	world_reset();
	world_cpus(3U, 0U, 0x2U);
	cpu_ready.bits[0] = 0x3U;
	cpu_total = 4U;
	(void)panic_bit_set(panic_parked_bits, 3U);
	(void)run(call_stop_others);
	expect(strcmp(out, "panic: 1 of 1 other CPUs stopped\n") == 0, "stop: a CPU outside the mask is not counted");
	expect(clock_reads == 1U, "stop: and the one asked stopped, so the wait ends at once");

	/* The second CPU not asked: the parked bit of CPU 3 alone must not end the wait for CPU 2. */
	world_reset();
	world_cpus(4U, 0U, 0x2U);
	cpu_ready.bits[0] = 0x7U;
	(void)panic_bit_set(panic_parked_bits, 3U);
	(void)run(call_stop_others);
	expect(strcmp(out, "panic: 1 of 2 other CPUs stopped\n") == 0, "stop: a stray parked CPU does not stand in for a missing one");
	expect(clock_reads == 101U, "stop: the missing CPU costs the second");

	/* A CPU that parks during the wait ends it at the next check: reads 0..3, then the count is 2. */
	world_reset();
	world_cpus(3U, 0U, 0x2U);
	counter_hook_at = 3U;
	counter_hook = park_cpu_two;
	(void)run(call_stop_others);
	expect(strcmp(out, "panic: 2 of 2 other CPUs stopped\n") == 0, "stop: a late CPU is counted");
	expect(clock_reads == 4U, "stop: the wait ends as soon as the last CPU parks");

	/* No counter: nothing waited, so only the request is reported. */
	world_reset();
	counter_available = 0;
	(void)run(call_stop_others);
	expect(strcmp(out, "panic: asked 2 other CPUs to stop\n") == 0, "stop: without a counter only the request is reported");

	/* One CPU alone: nobody to ask, nothing said. */
	world_reset();
	world_cpus(1U, 0U, 0U);
	(void)run(call_stop_others);
	expect(out[0] == '\0', "stop: a machine of one CPU says nothing");
	expect(panic_stop_request == 1U, "stop: the request is marked");
}

/* A CPU that enters while another owns the panic keeps one line and parks, once. */
static void
test_non_owner(void)
{
	world_reset();
	world_cpus(3U, 1U, 0U);
	panic_owner = 1U;
	panic_stage = KERN_PANIC_STAGE_REPORT;
	panic_depth = 1U;

	expect(run(call_fatal) == EXIT_PARK, "non-owner: parks");
	expect(record_count == 1U, "non-owner: keeps one record");
	expect(strncmp(records[0], "fatal: file.c:42: boom\n", 24) == 0, "non-owner: the record is its own");
	expect(out[0] == '\0', "non-owner: prints nothing");
	expect(reveal_calls == 0U, "non-owner: does not reveal the console");
	expect(reset_calls == 0U, "non-owner: does not reset");
	expect(panic_owner == 1U, "non-owner: the owner is unchanged");
	expect(panic_stage == KERN_PANIC_STAGE_REPORT, "non-owner: the stage is unchanged");
	expect(panic_stopped_count(&cpu_ready, 0U) == 1U, "non-owner: CPU 1 is counted as stopped");

	/* The same CPU entering again records nothing and parks at once. */
	expect(run(call_fatal_nested) == EXIT_PARK, "non-owner again: parks");
	expect(record_count == 1U, "non-owner again: records nothing more");
	expect(park_calls == 2U, "non-owner again: parked twice in all");

	/* A fault in the record on a non-owner is that second entry. */
	world_reset();
	world_cpus(3U, 1U, 0U);
	panic_owner = 1U;
	panic_stage = KERN_PANIC_STAGE_REPORT;
	record_hook = call_fatal_nested;
	expect(run(call_fatal) == EXIT_PARK, "non-owner fault: parks");
	expect(record_count == 1U, "non-owner fault: does not record again");
	expect(park_calls == 1U, "non-owner fault: parks once");

	/* A fault entry of a non-owner behaves the same. */
	world_reset();
	world_cpus(3U, 2U, 0U);
	panic_owner = 1U;
	panic_stage = KERN_PANIC_STAGE_STOP;
	expect(run(call_fault) == EXIT_PARK, "non-owner fault entry: parks");
	expect(strstr(records[0], "fatal: supervisor fault vector=14 pc=0x1000 address=0x10 error=0x2\n") != NULL,
	       "non-owner fault entry: keeps the fault's line");
}

/* A second entry on the owner, by the stage it came in. */
static void
test_reentry(void)
{
	/* During the report: nothing more is printed; a reboot policy still resets. */
	world_reset();
	record_hook = call_fatal_nested;
	expect(run(call_fatal) == EXIT_RESET, "report: nested entry still resets");
	expect(panic_quiet == 1U, "report: the nested entry silences the output");
	expect(out[0] == '\0', "report: nothing is printed");
	expect(reveal_calls == 0U, "report: the console is not revealed again");
	expect(reset_calls == 1U, "report: reset once");
	expect(notified[1] == 1U && notified[2] == 1U, "report: the others are still stopped");

	/* During the report, with a halt policy: stops every CPU through the HAL, silently. */
	world_reset();
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	record_hook = call_fatal_nested;
	expect(run(call_fatal) == EXIT_PANIC_ALL, "report halt: stops all CPUs through the HAL");
	expect(out[0] == '\0', "report halt: nothing is printed");
	expect(fatal_calls == 0U, "report halt: the HAL does not print again");
	expect(reset_calls == 0U, "report halt: no reset");
	expect(panic_stop_request == 1U && notified[1] == 1U, "report halt: the others were asked to stop");
	expect(panic_stage == KERN_PANIC_STAGE_HALTING, "report halt: the stage is HALTING");

	/* Without a counter a reboot policy halts, the same way. */
	world_reset();
	counter_available = 0;
	record_hook = call_fatal_nested;
	expect(run(call_fatal) == EXIT_PANIC_ALL, "report no counter: stops all CPUs through the HAL");
	expect(out[0] == '\0', "report no counter: nothing is printed");

	/* During the stop: resets at once. */
	world_reset();
	notify_hook = call_fatal_nested;
	expect(run(call_fatal) == EXIT_RESET, "stop: nested entry resets at once");
	expect(reset_calls == 1U, "stop: reset once");
	expect(panic_stage == KERN_PANIC_STAGE_RESET, "stop: the stage is RESET");
	expect(out_find("rebooting") < 0L, "stop: no countdown after the nested entry");

	/* During the wait: resets at once, with the countdown not finished. */
	world_reset();
	counter_hook = call_fatal_nested;
	counter_hook_at = 40U;
	expect(run(call_fatal) == EXIT_RESET, "wait: nested entry resets at once");
	expect(reset_calls == 1U, "wait: reset once");
	expect(clock_now < 10000U, "wait: the countdown was cut short");
	expect(out_find("rebooting now") < 0L, "wait: the last line is not reached");

	/* Inside the reset: the CPU halts. */
	world_reset();
	reset_hook = call_fatal_nested;
	expect(run(call_fatal) == EXIT_HALT, "reset: nested entry halts");
	expect(reset_calls == 1U, "reset: the reset is not called again");

	/* Past the depth limit: halts without anything else. */
	world_reset();
	panic_owner = 1U;
	panic_stage = KERN_PANIC_STAGE_REPORT;
	panic_depth = KERN_PANIC_REENTRY_MAX;
	expect(run(call_fatal) == EXIT_HALT, "depth: past the limit halts");
	expect(reset_calls == 0U && record_count == 0U, "depth: nothing else is done");
	expect(panic_stage == KERN_PANIC_STAGE_HALTING, "depth: the stage is HALTING");
}

/* The supervisor fault entry. */
static void
test_fault(void)
{
	world_reset();
	expect(run(call_fault) == EXIT_RESET, "fault: resets with a reboot policy");
	expect(strncmp(records[0], "fatal: supervisor fault vector=14 pc=0x1000 address=0x10 error=0x2\n", 67) == 0,
	       "fault: the record is the fault");
	expect(out_find("fatal: supervisor fault") == 0L, "fault: printed first");
	expect(out_find("panic: 2 of 2 other CPUs stopped\n") > 0L, "fault: the others stop");
	expect(begin_calls == 1U && begin_reveals == 1U && begin_out_length == 0U,
	       "fault: the fatal drawing begins once, after the reveal and before any output");

	/* With a halt policy it returns, having asked the others to stop, and the caller leaves the rest to the HAL. */
	world_reset();
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	expect(run(call_fault) == EXIT_RETURN, "fault halt: returns to the caller");
	expect(panic_stage == KERN_PANIC_STAGE_HALTING, "fault halt: the stage is HALTING");
	expect(panic_stop_request == 1U, "fault halt: the others were asked to stop");
	expect(reset_calls == 0U, "fault halt: no reset");
	expect(begin_calls == 1U && begin_reveals == 1U && begin_out_length == 0U,
	       "fault halt: the fatal drawing begins before the others stop and the HAL prints");
}

/* The check the timer and notification handlers make. */
static void
test_check_stop(void)
{
	world_reset();
	world_cpus(3U, 1U, 0U);
	expect(run(call_check_stop) == EXIT_RETURN, "check: no request, no stop");

	panic_owner = 1U;
	panic_stop_request = 1U;
	expect(run(call_check_stop) == EXIT_PARK, "check: another CPU parks");
	expect(panic_stopped_count(&cpu_ready, 0U) == 1U, "check: and is counted");

	world_cpus(3U, 0U, 0U);
	expect(run(call_check_stop) == EXIT_RETURN, "check: the owner goes on");
}

/* Whether a panic has an owner. */
static void
test_started(void)
{
	world_reset();
	world_cpus(3U, 1U, 0U);
	expect(kern_panic_started() == 0, "started: 0 before any entry");

	expect(panic_enter(0) == 1, "started: the first entry owns the panic");
	expect(kern_panic_started() == 1, "started: 1 once an owner is named");

	/* A second entry on the owner does not return, so the owner is set by hand. */
	world_reset();
	panic_owner = 2U;
	expect(kern_panic_started() == 1, "started: 1 for any owner");
}

/* What the policy line in the log says about the counter. */
static void
test_init_message(void)
{
	world_reset();
	kern_panic_init("");
	expect(strstr(log_text, "a panic reboots the machine after 10 s (panic.action=halt") != NULL,
	       "init: a counter, so a reboot after 10 s");

	world_reset();
	counter_available = 0;
	kern_panic_init("");
	expect(strstr(log_text, "after 10 s once the clock counter runs") != NULL,
	       "init: no counter yet, so the reboot waits for it");
	expect(strstr(log_text, "reboots the machine after 10 s (") == NULL,
	       "init: no counter, so no plain promise of a reboot");

	world_reset();
	kern_panic_init("panic.action=halt");
	expect(strstr(log_text, "a panic halts the machine (panic.action=halt)") != NULL,
	       "init: panic.action=halt says so");
}


/* The reboot policy's full report, as the HAL's stop leaves it to the kernel. */
#define HANDLER_COUNTDOWN \
	"panic: rebooting in 10 s (boot parameter panic.action=halt keeps the machine stopped): " \
	"10 9 8 7 6 5 4 3 2 1 \npanic: rebooting now\n"

/* K1-K8: what the handler does with a stop, by policy, console and quiet. */
static void
test_handler(void)
{
	/* K1: before the policy is read the CPU parks and nothing else is touched. */
	world_reset();
	memset(&panic_policy, 0, sizeof(panic_policy));
	expect(run(call_handler) == EXIT_PARK, "handler unset: parks");
	expect(record_count == 0U && reveal_calls == 0U, "handler unset: no record, no reveal");
	expect(panic_owner == 0U, "handler unset: takes no ownership");
	expect(panic_stop_request == 0U, "handler unset: no stop request");
	expect(out[0] == '\0', "handler unset: prints nothing");

	/* K2: reboot, no console published, loud: record, one reveal before and one after, countdown, reset. */
	world_reset();
	console_published = 0;
	expect(run(call_handler) == EXIT_RESET, "handler reboot: resets");
	expect(reset_calls == 1U, "handler reboot: reset once");
	expect(record_count == 1U, "handler reboot: one record");
	expect(strcmp(records[0], "fatal: f.c:1: m\n") == 0, "handler reboot: the record is the stop's line");
	expect(reveal_calls == 2U, "handler reboot: the console is shown before and after");
	expect(reveal_out_length[0] == 0U && reveal_out_length[1] == 0U,
	       "handler reboot: both showings come before any output");
	expect(reveal_stage[1] < KERN_PANIC_STAGE_WAIT, "handler reboot: the second showing is before the wait");
	expect(notified[0] == 0U && notified[1] == 0U && notified[2] == 0U,
	       "handler reboot: no CPU is notified; the HAL stopped them");
	expect(panic_stop_request == 1U, "handler reboot: the stop request is marked");
	expect(strcmp(out, HANDLER_COUNTDOWN) == 0, "handler reboot: only the countdown is printed (loud)");
	expect(stage_seen_wait == 1, "handler reboot: the wait stage is passed");
	expect(panic_stage == KERN_PANIC_STAGE_RESET, "handler reboot: the stage is RESET");
	expect(clock_now >= 10000U, "handler reboot: the wait lasted 10 s of counter");
	expect(out_find("other CPUs") < 0L, "handler reboot: no line about the other CPUs");
	expect(begin_calls == 1U && begin_reveals == 1U && begin_out_length == 0U,
	       "handler reboot: the fatal drawing begins after the first reveal");
	expect(replay_calls == 0U, "handler reboot: a loud console with nothing dropped is not drawn again");

	/* K3: a published console already has the HAL's text in the ring: no record. */
	world_reset();
	console_published = 1;
	expect(run(call_handler) == EXIT_RESET, "handler published: resets");
	expect(record_count == 0U, "handler published: no record");
	expect(strcmp(out, HANDLER_COUNTDOWN) == 0, "handler published: loud draws nothing again");
	expect(reveal_calls == 2U, "handler published: two showings");
	expect(replay_calls == 0U, "handler published: nothing was dropped, nothing is drawn again");

	/* K3b: loud, but the screen skipped a character of the HAL's: the ring's last lines are drawn again. */
	world_reset();
	console_published = 1;
	text_dropped = 1;
	expect(run(call_handler) == EXIT_RESET, "handler dropped: resets");
	expect(replay_calls == 1U, "handler dropped: the ring is drawn again once");
	expect(replay_lines == 16U && replay_bytes == 2048U, "handler dropped: sixteen lines, two kilobytes");
	expect(replay_put != NULL && replay_reveals == 1U && replay_begins == 1U,
	       "handler dropped: after the reveal and the begin of the fatal drawing");
	expect(strcmp(out, REPLAY_TEXT HANDLER_COUNTDOWN) == 0,
	       "handler dropped: the lines come out through the panic path, before the countdown");
	expect(record_count == 0U, "handler dropped: the ring has the HAL's text already");

	/* K3d: loud and nothing dropped, but diagnostics were kept off the screen: the ring's last lines are drawn again. */
	world_reset();
	console_published = 1;
	debug_hidden = 1;
	expect(run(call_handler) == EXIT_RESET, "handler hidden: resets");
	expect(replay_calls == 1U, "handler hidden: the ring is drawn again once");
	expect(replay_lines == 16U && replay_bytes == 2048U, "handler hidden: sixteen lines, two kilobytes");
	expect(strcmp(out, REPLAY_TEXT HANDLER_COUNTDOWN) == 0,
	       "handler hidden: the lines come out through the panic path, before the countdown");

	/* K3e: diagnostics were kept off the screen but no console exists: nothing to draw on. */
	world_reset();
	console_published = 0;
	debug_hidden = 1;
	expect(run(call_handler) == EXIT_RESET, "handler hidden early: resets");
	expect(replay_calls == 0U, "handler hidden early: no console, no drawing again");

	/* K3c: not loud and not dropped is not drawn again before a console exists. */
	world_reset();
	console_published = 0;
	text_dropped = 1;
	expect(run(call_handler) == EXIT_RESET, "handler dropped early: resets");
	expect(replay_calls == 0U, "handler dropped early: no console, no drawing again");

	/* K4: quiet with a published console draws the stop's line, after the first showing. */
	world_reset();
	console_published = 1;
	log_quiet = 1;
	expect(run(call_handler) == EXIT_RESET, "handler quiet: resets");
	expect(replay_calls == 1U, "handler quiet: the ring is drawn again once");
	expect(replay_lines == 16U && replay_bytes == 2048U, "handler quiet: sixteen lines, two kilobytes");
	expect(replay_reveals == 1U && replay_begins == 1U,
	       "handler quiet: after the first showing and the begin of the fatal drawing");
	expect(strncmp(out, REPLAY_TEXT, sizeof(REPLAY_TEXT) - 1U) == 0,
	       "handler quiet: the lines come out through the panic path first");
	expect(strcmp(out + sizeof(REPLAY_TEXT) - 1U, HANDLER_COUNTDOWN) == 0, "handler quiet: the countdown follows");
	expect(out_find("fatal: f.c:1: m") < 0L, "handler quiet: the kernel does not draw its own line, the ring has the HAL's");
	expect(reveal_calls == 2U, "handler quiet: two showings");
	expect(reveal_out_length[0] == 0U, "handler quiet: the first showing is before the drawing");
	expect(reveal_out_length[1] == sizeof(REPLAY_TEXT) - 1U, "handler quiet: the second showing is after it");
	expect(log_quiet == 0, "handler quiet: the log is no longer quiet");
	expect(record_count == 0U, "handler quiet: the ring has the HAL's text already");

	/* K5: quiet before a console was published: the HAL's text is on the early console, so no drawing; recorded. */
	world_reset();
	console_published = 0;
	log_quiet = 1;
	expect(run(call_handler) == EXIT_RESET, "handler quiet early: resets");
	expect(out_find("fatal:") < 0L, "handler quiet early: nothing is drawn");
	expect(replay_calls == 0U, "handler quiet early: nothing is drawn again");
	expect(record_count == 1U, "handler quiet early: the line is recorded");

	/* K6: a stop without a site or a message is named. */
	world_reset();
	console_published = 0;
	expect(run(call_handler_null) == EXIT_RESET, "handler null: resets");
	expect(strcmp(records[0], "fatal: ?:7: unknown\n") == 0, "handler null: the record names the unknowns");

	/* K7: halt policy: the others are stopped already, so this CPU parks; the request is still marked. */
	world_reset();
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	expect(run(call_handler) == EXIT_PARK, "handler halt: parks");
	expect(reset_calls == 0U, "handler halt: no reset");
	expect(panic_stage == KERN_PANIC_STAGE_HALTING, "handler halt: the stage is HALTING");
	expect(reveal_calls == 1U, "handler halt: one showing");
	expect(panic_stop_request == 1U, "handler halt: the stop request is marked");
	expect(notified[1] == 0U && notified[2] == 0U, "handler halt: nobody is notified");
	expect(out[0] == '\0', "handler halt: nothing is printed (loud)");

	/* K8: no counter, so no wait can be kept: halts like the halt policy. */
	world_reset();
	counter_available = 0;
	expect(run(call_handler) == EXIT_PARK, "handler no counter: parks");
	expect(reset_calls == 0U, "handler no counter: no reset");
	expect(panic_stage == KERN_PANIC_STAGE_HALTING, "handler no counter: the stage is HALTING");
	expect(reveal_calls == 1U, "handler no counter: one showing");
}

/* K9: a CPU that enters while another owns the panic keeps its line and parks, once (the policy halts). */
static void
test_handler_non_owner(void)
{
	world_reset();
	console_published = 0;
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	world_cpus(3U, 1U, 0U);
	panic_owner = 3U;
	panic_stage = KERN_PANIC_STAGE_REPORT;
	panic_depth = 1U;
	expect(run(call_handler) == EXIT_PARK, "handler non-owner: parks");
	expect(record_count == 1U, "handler non-owner: keeps its line");
	expect(reveal_calls == 0U, "handler non-owner: does not show the console");
	expect(out[0] == '\0', "handler non-owner: prints nothing");
	expect(panic_owner == 3U && panic_stage == KERN_PANIC_STAGE_REPORT, "handler non-owner: the owner's state is unchanged");
	expect(panic_stop_request == 0U, "handler non-owner: does not mark the request");
	expect(run(call_handler) == EXIT_PARK, "handler non-owner again: parks");
	expect(record_count == 1U, "handler non-owner again: records nothing more");
}

/* K10-K14: the handler after a stop that the panic path or the wait already has under way. */
static void
test_handler_nested(void)
{
	/* K10: kern_fatal left the stop to the HAL (halt policy); the HAL's callback is a second entry and halts. */
	world_reset();
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	hal_fatal_calls_handler = 1;
	expect(run(call_fatal) == EXIT_HALT, "handler after kern_fatal: halts");
	expect(fatal_calls == 1U, "handler after kern_fatal: the HAL was reached once");
	expect(record_count == 2U, "handler after kern_fatal: only kern_fatal's records");
	expect(reveal_calls == 1U, "handler after kern_fatal: one showing");
	expect(panic_stage == KERN_PANIC_STAGE_HALTING, "handler after kern_fatal: the stage is HALTING");
	expect(reset_calls == 0U, "handler after kern_fatal: no reset");

	/* K11: a fault left to the HAL, then the HAL's own stop after its print: a second entry and a halt. */
	world_reset();
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	hal_fatal_calls_handler = 1;
	expect(run(call_fault) == EXIT_RETURN, "handler after fault: the fault returns to the HAL");
	expect(run(call_hal_fatal) == EXIT_HALT, "handler after fault: the HAL's stop halts");
	expect(fatal_calls == 1U, "handler after fault: the HAL was reached once");
	expect(record_count == 1U, "handler after fault: only the fault's record");
	expect(reset_calls == 0U, "handler after fault: no reset");

	/* K12: a stop in the wait of kern_fatal's reboot resets at once. */
	world_reset();
	counter_hook = call_handler_nested;
	counter_hook_at = 40U;
	expect(run(call_fatal) == EXIT_RESET, "handler in kern_fatal wait: resets");
	expect(reset_calls == 1U, "handler in kern_fatal wait: reset once");
	expect(clock_now < 10000U, "handler in kern_fatal wait: the countdown was cut short");

	/* K13: a stop while the handler shows the console is a nested entry that goes on silently to the reset. */
	world_reset();
	reveal_hook = call_handler_nested;
	expect(run(call_handler) == EXIT_RESET, "handler in reveal: resets");
	expect(panic_quiet == 1U, "handler in reveal: the nested entry silences the output");
	expect(out[0] == '\0', "handler in reveal: nothing is printed");
	expect(reset_calls == 1U, "handler in reveal: reset once");
	expect(notified[1] == 1U && notified[2] == 1U, "handler in reveal: the others are asked to stop by the panic path");

	/* K14: a stop in the handler's own wait resets at once. */
	world_reset();
	counter_hook = call_handler_nested;
	counter_hook_at = 40U;
	expect(run(call_handler) == EXIT_RESET, "handler in its wait: resets");
	expect(reset_calls == 1U, "handler in its wait: reset once");
	expect(clock_now < 10000U, "handler in its wait: the countdown was cut short");
	expect(out_find("rebooting now") < 0L, "handler in its wait: the last line is not reached");
}

#define TAKEOVER_LINE "panic: the CPU that owned the panic stopped; resetting in 2 s\n"

/* Sets the world for a CPU 1 that enters while CPU 2 owns the panic, the policy resets. */
static void
takeover_world(void)
{
	world_reset();
	console_published = 0;
	world_cpus(3U, 1U, 0U);
	panic_owner = 3U;
	panic_stage = KERN_PANIC_STAGE_REPORT;
	panic_depth = 1U;
}

/* A HAL stop while this CPU draws in the owner's place: the HAL's callback is called again. */
static void
call_handler_again(void)
{
	kernel_fatal_handler("g.c", 2, "n");
}

/* T1-T11: a CPU that the HAL stops while another CPU owns the panic. */
static void
test_takeover(void)
{
	/* T1: the owner is another CPU, reboot, wait 10: waits 15 s, draws two lines, waits 2 s, resets. */
	takeover_world();
	expect(run(call_handler) == EXIT_RESET, "takeover: resets");
	expect(reset_calls == 1U, "takeover: reset once");
	expect(clock_now >= 17000U && clock_now < 17040U, "takeover: reset 17 s after the first reading");
	expect(strcmp(out, "fatal: f.c:1: m\n" TAKEOVER_LINE) == 0, "takeover: its line, then the takeover line");
	expect(reveal_calls == 1U && reveal_out_length[0] == 0U, "takeover: one showing, before any output");
	expect(record_count == 1U && strcmp(records[0], "fatal: f.c:1: m\n") == 0, "takeover: keeps its line in the ring");
	expect(panic_owner == 3U && panic_stage == KERN_PANIC_STAGE_REPORT, "takeover: the owner's state is unchanged");
	expect(panic_takeover_cpu == 2U, "takeover: the mark is this CPU plus 1");
	expect(notified[0] == 0U && notified[2] == 0U, "takeover: nobody is notified");
	expect(panic_stop_request == 0U, "takeover: does not mark the stop request");

	/* T2: wait 0: 5 s of slack, then 2 s. */
	takeover_world();
	panic_policy.wait_seconds = 0U;
	expect(run(call_handler) == EXIT_RESET, "takeover wait 0: resets");
	expect(clock_now >= 7000U && clock_now < 7040U, "takeover wait 0: reset 7 s after the first reading");

	/* T3: a halt policy parks, reads no counter, draws nothing. */
	takeover_world();
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	expect(run(call_handler) == EXIT_PARK, "takeover halt: parks");
	expect(clock_reads == 0U, "takeover halt: reads no counter");
	expect(out[0] == '\0' && reveal_calls == 0U, "takeover halt: draws nothing");
	expect(panic_takeover_cpu == 0U, "takeover halt: no mark");

	/* T4: no counter: parks. */
	takeover_world();
	counter_available = 0;
	expect(run(call_handler) == EXIT_PARK, "takeover no counter: parks");
	expect(reset_calls == 0U, "takeover no counter: no reset");

	/* T4b: the counter stops answering during the wait: parks. */
	takeover_world();
	counter_hook = call_set_no_counter;
	counter_hook_at = 100U;
	expect(run(call_handler) == EXIT_PARK, "takeover counter lost: parks");
	expect(reset_calls == 0U && out[0] == '\0', "takeover counter lost: no reset, nothing drawn");

	/* T5: the longest wait does not overflow the seconds. */
	takeover_world();
	panic_policy.wait_seconds = KERN_PANIC_WAIT_MAX_SECONDS;
	expect(run(call_handler) == EXIT_RESET, "takeover wait max: resets");
	expect(clock_now >= 3607000U && clock_now < 3607040U, "takeover wait max: reset 3607 s after the first reading");

	/* T6: the owner's report had gone wrong: nothing is drawn, and no 2 s. */
	takeover_world();
	panic_quiet = 1U;
	expect(run(call_handler) == EXIT_RESET, "takeover broken report: resets");
	expect(out[0] == '\0' && reveal_calls == 0U, "takeover broken report: draws nothing");
expect(clock_now >= 15000U && clock_now < 15040U, "takeover broken report: reset right after the wait");
	/* T11: the mark is set on this branch too. */
	expect(panic_takeover_cpu == 2U, "takeover broken report: the mark is set");

	/* T7: the counter fails during the 2 s: resets at once, the lines are drawn. */
	takeover_world();
	counter_hook = call_set_no_counter;
	counter_hook_at = 1600U;
	expect(run(call_handler) == EXIT_RESET, "takeover display counter fails: resets");
	expect(strcmp(out, "fatal: f.c:1: m\n" TAKEOVER_LINE) == 0, "takeover display counter fails: both lines drawn");
	expect(clock_now < 16700U, "takeover display counter fails: reset before the 2 s");

	/* T8: a quiet boot with a published console is drawn the same, and the boot is no longer quiet. */
	takeover_world();
	console_published = 1;
	log_quiet = 1;
	expect(run(call_handler) == EXIT_RESET, "takeover quiet: resets");
	expect(strcmp(out, "fatal: f.c:1: m\n" TAKEOVER_LINE) == 0, "takeover quiet: drawn as when loud");
	expect(log_quiet == 0, "takeover quiet: the boot is no longer quiet");
	expect(record_count == 0U, "takeover quiet: the ring has the HAL's text already");

	/* T9: the HAL stops this CPU again while it draws: the callback resets at once. */
	takeover_world();
	reveal_hook = call_handler_again;
	expect(run(call_handler) == EXIT_RESET, "takeover nested: resets");
	expect(reset_calls == 1U, "takeover nested: reset once");
	expect(clock_now >= 15000U && clock_now < 15040U, "takeover nested: reset before the 2 s");
	expect(out[0] == '\0', "takeover nested: nothing is drawn");
	expect(record_count == 1U, "takeover nested: the inner stop records nothing");
	expect(panic_owner == 3U && panic_stage == KERN_PANIC_STAGE_REPORT, "takeover nested: the owner's state is unchanged");
	expect(park_calls == 0U, "takeover nested: does not park");

	/* T10: the mark of another CPU is not this CPU's. */
	takeover_world();
	panic_takeover_cpu = 4U;
	expect(run(call_handler) == EXIT_RESET, "takeover other mark: resets");
	expect(clock_now >= 17000U && clock_now < 17040U, "takeover other mark: the same 17 s");
	expect(strcmp(out, "fatal: f.c:1: m\n" TAKEOVER_LINE) == 0, "takeover other mark: the same output");

	/* A second entry of the same CPU without a mark parks (the entered bit). */
	takeover_world();
	panic_bit_set(panic_entered_bits, 1U);
	expect(run(call_handler) == EXIT_PARK, "takeover second entry: parks");
	expect(clock_reads == 0U, "takeover second entry: does not wait");
}

/* Arms a nested HAL stop for the next showing of the console. */
static void
arm_reveal_nested(void)
{
	reveal_hook = call_handler_nested;
}

/* kern_fatal whose second showing of the console (the handler's, after the take-back) meets a nested HAL stop. */
static void
call_fatal_reveal_nested(void)
{
	reveal_hook = arm_reveal_nested;
	kern_fatal("file.c", 42, "boom");
}

/* H1-H7: a reset before a console is published is handed to the HAL, which gives it back. */
static void
test_handed(void)
{
	/* H1: kern_fatal hands the stop to the HAL, whose callback goes on as the owner and resets after the countdown. */
	world_reset();
	console_published = 0;
	log_quiet = 1;
	hal_fatal_calls_handler = 1;
	expect(run(call_fatal) == EXIT_RESET, "handed fatal: resets");
	expect(reset_calls == 1U, "handed fatal: reset once");
	expect(fatal_calls == 1U, "handed fatal: the HAL is reached once");
	expect(fatal_file != NULL && strcmp(fatal_file, "file.c") == 0 && fatal_line == 42 &&
	       fatal_message != NULL && strcmp(fatal_message, "boom") == 0,
	       "handed fatal: the HAL gets the site and the message");
	expect(record_count == 2U, "handed fatal: the record and the caller, once each");
	expect(strcmp(records[0], "fatal: file.c:42: boom\n") == 0, "handed fatal: the first record names the site");
	expect(strncmp(records[1], "fatal: caller ", 14) == 0, "handed fatal: the second record names the caller");
	expect(out_find("fatal: file.c:42: boom") < 0L, "handed fatal: the kernel does not print the record");
	expect(out_find("fatal: caller ") == 0L, "handed fatal: the caller is printed first");
	expect(out_find("): 10 9 8 7 6 5 4 3 2 1 \n") > 0L, "handed fatal: the countdown is printed");
	expect(out_find("panic: rebooting now\n") > out_find("1 \n"), "handed fatal: the last line closes the countdown");
	expect(out_find("other CPUs") < 0L, "handed fatal: the kernel does not stop the others; the HAL did");
	expect(notified[1] == 0U && notified[2] == 0U, "handed fatal: nobody is notified");
	expect(panic_stop_request == 1U, "handed fatal: the stop request is marked");
	expect(stage_seen_wait == 1, "handed fatal: the wait stage is passed");
	expect(panic_stage == KERN_PANIC_STAGE_RESET, "handed fatal: the stage is RESET");
	expect(panic_depth == 2U, "handed fatal: the HAL's callback is the second entry");
	expect(clock_now >= 10000U, "handed fatal: the wait lasted 10 s of counter");

	/* H2: a published console is not handed over (as before). */
	world_reset();
	hal_fatal_calls_handler = 1;
	expect(run(call_fatal) == EXIT_RESET, "published fatal: resets");
	expect(fatal_calls == 0U, "published fatal: the HAL is not reached");
	expect(out_find("fatal: file.c:42: boom\n") == 0L, "published fatal: the record is printed first");

	/* H3: the halt policy is not changed: the HAL's callback is a second entry and halts. */
	world_reset();
	console_published = 0;
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	hal_fatal_calls_handler = 1;
	expect(run(call_fatal) == EXIT_HALT, "early halt: halts");
	expect(panic_stage == KERN_PANIC_STAGE_HALTING, "early halt: the stage is HALTING");
	expect(reset_calls == 0U, "early halt: no reset");

	/* H4: a supervisor fault returns to the HAL, whose stop goes on as the owner and resets. */
	world_reset();
	console_published = 0;
	hal_fatal_calls_handler = 1;
	expect(run(call_fault) == EXIT_RETURN, "handed fault: returns to the HAL");
	expect(panic_stage == KERN_PANIC_STAGE_HANDED, "handed fault: the stage is HANDED");
	expect(panic_stop_request == 0U && notified[1] == 0U && notified[2] == 0U,
	       "handed fault: the others are left to the HAL");
	expect(out[0] == '\0', "handed fault: nothing is printed by the kernel yet");
	expect(run(call_hal_fatal) == EXIT_RESET, "handed fault: the HAL's stop resets");
	expect(reset_calls == 1U, "handed fault: reset once");
	expect(record_count == 1U, "handed fault: only the fault's record");
	expect(out_find("): 10 9 8 7 6 5 4 3 2 1 \n") >= 0L, "handed fault: the countdown is printed");

	/* H5: a kernel fault while the HAL prints the handed stop: the report went wrong, so the rest is silent. */
	world_reset();
	console_published = 0;
	panic_owner = 1U;
	panic_depth = 1U;
	panic_stage = KERN_PANIC_STAGE_HANDED;
	expect(run(call_fault) == EXIT_RESET, "fault in handed: resets");
	expect(panic_quiet == 1U, "fault in handed: the output is silenced");
	expect(record_count == 0U, "fault in handed: no record");
	expect(notified[1] == 1U && notified[2] == 1U, "fault in handed: the panic path asks the others to stop");

	/* H6: a stop in the wait after the take-back resets at once. */
	world_reset();
	console_published = 0;
	hal_fatal_calls_handler = 1;
	counter_hook = call_handler_nested;
	counter_hook_at = 40U;
	expect(run(call_fatal) == EXIT_RESET, "handed wait: resets");
	expect(reset_calls == 1U, "handed wait: reset once");
	expect(clock_now < 10000U, "handed wait: the countdown was cut short");

	/* H7: a stop while the handler shows the console after the take-back resets at once. */
	world_reset();
	console_published = 0;
	hal_fatal_calls_handler = 1;
	expect(run(call_fatal_reveal_nested) == EXIT_RESET, "handed reveal: resets");
	expect(reset_calls == 1U, "handed reveal: reset once");
	expect(out_find("rebooting in") < 0L, "handed reveal: no countdown");
}

/* K1-K8: the kernel's own stops draw the ring's last lines again on a screen that missed some. */
static void
test_missed_lines(void)
{
	/* K1: records kept off the screen: drawn again once, and the record not a second time. */
	world_reset();
	debug_hidden = 1;
	expect(run(call_fatal) == EXIT_RESET, "fatal hidden: resets");
	expect(replay_calls == 1U && replay_lines == 16U && replay_bytes == 2048U,
	       "fatal hidden: sixteen lines, two kilobytes, once");
	expect(replay_reveals == 1U && replay_begins == 1U, "fatal hidden: after the reveal and the begin");
	expect(out_find("replayed\n") == 0L, "fatal hidden: the ring's lines come first");
	expect(out_find("fatal: file.c:42: boom") < 0L, "fatal hidden: the record is not printed a second time");
	expect(out_find("fatal: caller ") > 0L, "fatal hidden: the caller follows");

	/* K2: a quiet log, read before the reveal ends it. */
	world_reset();
	log_quiet = 1;
	expect(run(call_fatal) == EXIT_RESET, "fatal quiet: resets");
	expect(replay_calls == 1U, "fatal quiet: drawn again once");
	expect(out_find("fatal: file.c:42: boom") < 0L, "fatal quiet: the record is not printed a second time");

	/* K3: characters of the HAL the screen skipped. */
	world_reset();
	text_dropped = 1;
	expect(run(call_fatal) == EXIT_RESET, "fatal dropped: resets");
	expect(replay_calls == 1U, "fatal dropped: drawn again once");

	/* K4: a halt draws it before the stop is left to the HAL. */
	world_reset();
	debug_hidden = 1;
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	expect(run(call_fatal) == EXIT_HAL_FATAL, "fatal hidden halt: leaves the stop to the HAL");
	expect(replay_calls == 1U, "fatal hidden halt: drawn again once");
	expect(out_find("replayed\n") == 0L, "fatal hidden halt: the ring's lines come first");

	/* K5: a fault, with a reboot. */
	world_reset();
	debug_hidden = 1;
	expect(run(call_fault) == EXIT_RESET, "fault hidden: resets");
	expect(replay_calls == 1U && replay_reveals == 1U && replay_begins == 1U,
	       "fault hidden: drawn again once, after the reveal and the begin");
	expect(out_find("replayed\n") == 0L, "fault hidden: the ring's lines come first");
	expect(out_find("fatal: supervisor fault") < 0L, "fault hidden: the record is not printed a second time");

	/* K6: a fault with a halt. */
	world_reset();
	log_quiet = 1;
	panic_policy.action = KERN_PANIC_ACTION_HALT;
	expect(run(call_fault) == EXIT_RETURN, "fault quiet halt: returns to the caller");
	expect(replay_calls == 1U, "fault quiet halt: drawn again once");

	/* K7: a screen that missed nothing gets the record as before. */
	world_reset();
	expect(run(call_fault) == EXIT_RESET, "fault loud: resets");
	expect(replay_calls == 0U, "fault loud: nothing is drawn again");
	expect(out_find("fatal: supervisor fault") == 0L, "fault loud: the record is printed");

	/* K8: before a console is published there is nothing to draw on. */
	world_reset();
	console_published = 0;
	log_quiet = 1;
	debug_hidden = 1;
	expect(run(call_fatal) == EXIT_HAL_FATAL, "fatal early hidden: handed to the HAL");
	expect(replay_calls == 0U, "fatal early hidden: nothing is drawn again");

	world_reset();
	console_published = 0;
	debug_hidden = 1;
	expect(run(call_fault) == EXIT_RETURN, "fault early hidden: returns to the HAL");
	expect(replay_calls == 0U, "fault early hidden: nothing is drawn again");
}

int
main(void)
{
	/* Runs the scenarios. */
	test_owner_reboot();
	test_wait_zero();
	test_owner_halt();
	test_no_counter();
	test_fault_no_fault();
	test_stop_count();
	test_non_owner();
	test_reentry();
	test_fault();
	test_check_stop();
	test_started();
	test_init_message();
	test_handler();
	test_handler_non_owner();
	test_handler_nested();
	test_takeover();
	test_handed();
	test_missed_lines();

	/* Reports. */
	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
