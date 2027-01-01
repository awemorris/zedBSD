/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Kernel panic and the console sink used by the kernel's libc subset.
 *
 * What a panic does, and what each entry into the panic path does:
 *
 *   owner     The first CPU in takes panic_owner and is the only CPU that
 *             reports.  Any other CPU that enters keeps one line in the
 *             log's ring and parks; one that enters again parks at once.
 *   stage     The owner moves panic_stage forward only: REPORT, then HANDED
 *             (the HAL prints the report), STOP (asking the other CPUs to
 *             stop), WAIT (the countdown), RESET, or HALTING when the policy
 *             or the platform keeps the machine stopped.  A second entry on
 *             the owner reads the stage through kern_panic_reentry_step():
 *             during the report it prints no more and goes on, while the
 *             HAL prints it the HAL's own entry takes the stop back, during
 *             the stop or the wait it resets at once, and otherwise (or past
 *             the depth limit) it halts.
 *   reboot    With panic.action=reboot, a platform reset and a counter to
 *             time the wait, the owner prints the report, stops the other
 *             CPUs (waiting up to a second for each to park), counts down
 *             panic.wait= seconds and calls the platform's reset.  Before
 *             the kernel's console is published only the HAL can show its
 *             early console, so the owner hands the report to the HAL
 *             (stage HANDED) and kernel_fatal_handler() takes the stop back
 *             to count down and reset.
 *   halt      Otherwise the owner asks the other CPUs to stop and leaves the
 *             stop, with its own report, to the HAL.
 *   hal       A stop the HAL reported is received by kernel_fatal_handler().
 *             The HAL has printed and stopped the other CPUs, so the stop
 *             step is skipped; the rest is the same as for kern_fatal().
 *             A CPU that the HAL stops while another CPU owns the panic
 *             waits past the owner's wait and resets in its place.
 *   others    A CPU that sees panic_stop_request in a timer or notification
 *             handler parks through kern_panic_check_stop().
 *
 * A stop of the owner shows the console first.  When the screen may have
 * missed lines (a quiet boot, a held log, a character skipped), the ring's
 * last lines are drawn again, and the record that is among them is not
 * printed a second time.
 */

#include "hal/hal.h"
#include "kern/atomic.h"
#include "kern/boot.h"
#include "kern/clock.h"
#include "kern/klog.h"
#include "kern/panic.h"
#include "kern/platform.h"
#include "kern/sched.h"
#include "kern/text-display.h"
#include <stddef.h>
#include <kern/kcrt.h>

/* How many digits panic.wait= and panic.test= may have, so that their number fits in 32 bits. */
#define PANIC_DIGITS_MAX 6U

/* How many parameters the policy reads. */
#define PANIC_PARAMETER_COUNT 3U

/*
 * The names of the policy's parameters, without the '=', in the order of
 * enum kern_panic_parameter.  Read only; kern_panic_policy_read() looks a
 * token up in it.
 */
static const char *const panic_parameter_names[PANIC_PARAMETER_COUNT] = {
	"panic.action",
	"panic.wait",
	"panic.test"
};

/*
 * The policy, written once by kern_panic_init() before any other CPU runs
 * and only read after it.  Zero until then, which is an action of UNSET and
 * so a halt.
 */
static struct kern_panic_policy panic_policy;

/* 0 while no panic is under way, else the number of the CPU that owns it, plus 1. */
static volatile unsigned panic_owner;

/* The enum kern_panic_stage of the owner; only the owner writes it. */
static volatile unsigned panic_stage;

/* How many times the owner has entered the panic path; only the owner writes it. */
static volatile unsigned panic_depth;

/* 1 once the owner prints nothing more; only the owner writes it. */
static volatile unsigned panic_quiet;

/* 1 once the owner has asked every other CPU to stop. */
static volatile unsigned panic_stop_request;

/* 0, or the CPU that resets in the owner's place plus 1; written once, by that CPU only. */
static volatile unsigned panic_takeover_cpu;

/* How many seconds past the panic's wait a CPU that took over waits for the owner to reset. */
#define PANIC_TAKEOVER_SLACK_SECONDS 5U

/* How many seconds a CPU that took over leaves its report on the screen before it resets. */
#define PANIC_TAKEOVER_SHOW_SECONDS 2U

/* What panic_enter() returns for the HAL's entry of a stop that this CPU handed to the HAL. */
#define PANIC_ENTRY_TAKEN_BACK 2

/* How many of the ring's last lines a stop draws again on a screen that missed them. */
#define PANIC_REPLAY_LINES 16U

/* How many bytes of them at most. */
#define PANIC_REPLAY_BYTES 2048U

/* How many 32-bit words a mask of one bit for each possible CPU takes. */
#define PANIC_CPU_WORDS ((HAL_CPU_MAX + 31U) / 32U)

/* One bit for each CPU that has stopped for the panic. */
static volatile unsigned panic_parked_bits[PANIC_CPU_WORDS];

/* One bit for each CPU that has entered the panic path while another CPU owned it. */
static volatile unsigned panic_entered_bits[PANIC_CPU_WORDS];

/* The address the fault test loads from, held in a variable so the load is a real one. */
static volatile uintptr_t panic_test_fault_address = KERN_PANIC_TEST_FAULT_ADDRESS;

static void panic_puts(const char *string);
static void panic_putc(int character);
static void panic_put_number(unsigned number);
static int panic_replay_missed(int was_quiet);
static int panic_enter(int hal_stop);
static int panic_can_reboot(void);
static int panic_counter_runs(void);
static void panic_park_self(void) __attribute__((noreturn));
static void panic_halt_here(void) __attribute__((noreturn));
static void panic_takeover(const char *record) __attribute__((noreturn));
static void panic_takeover_reset(void) __attribute__((noreturn));
static int panic_takeover_wait(uint32_t seconds);
static void panic_stop_others(void);
static unsigned panic_bit_set(volatile unsigned *bits, hal_cpu_id_t cpu);
static unsigned panic_stopped_count(const struct hal_cpu_mask *asked, hal_cpu_id_t self);
static void panic_wait(void);
static void panic_finish(void) __attribute__((noreturn));
static void panic_finish_stopped(void) __attribute__((noreturn));
static void panic_reset_now(void) __attribute__((noreturn));
static int panic_is_separator(char byte);
static int panic_token_next(const char *line, size_t capacity, size_t *position, const char **token, size_t *length);
static int panic_token_value(const char *token, size_t token_length, const char *name, const char **value, size_t *value_length);
static int panic_text_equals(const char *text, size_t length, const char *literal);
static int panic_digits_value(const char *text, size_t length, uint32_t *number);
static int panic_test_split(const char *value, size_t length, uint32_t *seconds, enum kern_panic_test_kind *kind);
static const char *panic_test_kind_name(enum kern_panic_test_kind kind);

/*
 * Writes bytes from the kernel's stdio subset to the HAL console.
 */
size_t
__stdio_console_write(
	const char *bytes,
	size_t length)
{
	size_t index;

	/* Writes the bytes unmodified through the character path. */
	for (index = 0; index < length; index++)
		hal_putc((unsigned char)bytes[index]);

	/* Reports every byte as written. */
	return length;
}

/*
 * Writes a terminated string to the console on the panic path.
 *
 * Once the kernel's own console is the one drawn on, this goes through
 * the character write that takes its lock for a bounded time and never
 * wakes a reader, so that a lock held by a stopped CPU cannot keep the
 * report from reaching the reset.  A console another platform published
 * is written as before, which is only for one that takes no lock a CPU
 * could hold (the sun4u console, the x68k discard); the HAL's early
 * console is written as before too.  Nothing is written once a nested
 * panic has asked for silence.
 */
static void
panic_puts(
	const char *string)
{
	/* A nested panic prints nothing more. */
	if (panic_quiet != 0U)
		return;

	/* Emits every byte in order; the fatal record keeps the text in the ring. */
	while (*string != '\0') {
		panic_putc((unsigned char)*string);
		string++;
	}
}

/*
 * Writes one character to the console on the panic path, as panic_puts()
 * does for each of its bytes.
 */
static void
panic_putc(
	int character)
{
	/* A nested panic prints nothing more. */
	if (panic_quiet != 0U)
		return;

	/* The kernel's console takes it through its fatal form; any other console as before. */
	if (kern_log_console_current() == kern_text_kernel_putc)
		kern_text_putc_fatal(character);
	else
		kern_log_console_putc(character);
}

/*
 * Writes a number in decimal to the console on the panic path.
 */
static void
panic_put_number(
	unsigned number)
{
	char digits[16];

	/* Formats into a buffer on the stack; no allocation. */
	(void)kern_snprintf(digits, sizeof(digits), "%u", number);
	panic_puts(digits);
}

/*
 * Draws the ring's last lines again when the screen may have missed some
 * before the stop showed the console: a quiet log, a character of the HAL's
 * skipped, or lines kept off the console.  Nothing is drawn before a console
 * is published.
 *
 * was_quiet: whether the log was quiet, read before the console was shown.
 * Reports 1 when lines were drawn again.
 */
static int
panic_replay_missed(
	int was_quiet)
{
	size_t drawn;

	/* A screen that missed the HAL's text (a quiet boot, a character skipped while this CPU drew, or lines kept off it) gets the ring's last lines again. */
	drawn = 0U;
	if ((was_quiet || kern_text_try_dropped() || kern_log_debug_hidden()) && kern_log_console_current() != NULL)
		drawn = kern_log_replay_fatal(panic_putc, PANIC_REPLAY_LINES, PANIC_REPLAY_BYTES);

	/* Nothing was drawn again. */
	if (drawn == 0U)
		return 0;

	/* Succeeded: the screen has the ring's last lines. */
	return 1;
}

/*
 * Reports a fatal kernel error and halts the machine.
 */
__attribute__((noreturn)) void
__libc_panic(
	const char *message)
{
	/* A fatal condition of the libc subset is a fatal condition of the kernel. */
	kern_fatal("libc", 0, message);
}

/*
 * Finishes a stop the HAL reported (include/hal/hal.h).
 *
 * The HAL has printed its report, disabled interrupts on this CPU and
 * asked every other CPU that is up to stop.  Before kern_panic_init() this
 * parks the CPU at once and touches nothing else.  Otherwise it takes the
 * panic path's entry: a second entry on the CPU that owns the panic goes on
 * as kern_panic_reentry_step() says (a stop that kern_fatal() or
 * kern_panic_fault() handed to the HAL before a console was published is
 * taken back as the owner's, with the others already stopped, and goes on
 * to the countdown; a stop that either left to the HAL for a halt is such
 * an entry, and halts).  The first entry keeps "fatal: FILE:LINE: MESSAGE" in the ring when no console
 * had been published (the HAL's text then reached only its early console),
 * shows the console, and, when the console was quiet, draws the report
 * again (that line).  It marks the stop request so that a CPU still to
 * start parks.  It then shows the console once more, counts down and
 * resets; or it parks when the policy or the platform halts.  A CPU that
 * enters while another CPU owns the panic keeps the same line in the ring
 * and parks, or, when the policy resets, waits for the owner's reset and,
 * when none comes, resets in the owner's place: it first shows the console,
 * draws its own line and a line that it takes over and waits a short
 * while, but resets without drawing when the owner's report had gone wrong,
 * and at once when the HAL stops this CPU again while it draws.  Never
 * returns.
 */
void
kernel_fatal_handler(
	const char *file,
	int line,
	const char *message)
{
	char record[256];
	const char *site;
	const char *reason;
	int owner;
	int was_quiet;
	unsigned takeover;

	/* Nothing on this CPU interrupts the stop from here on. */
	(void)hal_irq_disable();

	/* A stop of the HAL while this CPU draws in the owner's place: the drawing is given up and the machine resets. */
	takeover = atomic_raw_load_acquire(&panic_takeover_cpu);
	if (takeover != 0U && takeover == (unsigned)hal_cpu_current() + 1U)
		panic_takeover_reset();

	/* Before the policy is read the ring, the console and the owner are not ready; this is the HAL's own halt. */
	if (panic_policy.action == KERN_PANIC_ACTION_UNSET)
		hal_cpu_park();

	/* Takes the entry first, so that a fault in the work below is a nested panic. */
	owner = panic_enter(1);

	/* Names a stop that came without a site or a message. */
	site = file;
	if (site == NULL)
		site = "?";
	reason = message;
	if (reason == NULL)
		reason = "unknown";

	/*
	 * The ring has the HAL's text once a console is published; before that
	 * only the early console has it.  A stop that this CPU handed to the
	 * HAL is in the ring already.
	 */
	(void)kern_snprintf(record, sizeof(record), "fatal: %s:%d: %s\n",
			    site, line, reason);
	if (owner != PANIC_ENTRY_TAKEN_BACK && kern_log_console_current() == NULL)
		kern_log_record_fatal(record);

	/* A CPU that is not the owner has left its line in the ring; it stops, or resets if the owner never does. */
	if (!owner)
		panic_takeover(record);

	/* Reads whether the boot was quiet before the console is shown, which ends it. */
	was_quiet = kern_log_quiet();

	/* The console is shown for the stop, over a quiet boot or a graphics mode. */
	kern_text_reveal_fatal();

	/* From here the HAL's characters are drawn without waiting for a lock a stopped CPU may hold. */
	kern_text_fatal_draw_begin();

	/* A screen that missed the HAL's text gets the ring's last lines again. */
	(void)panic_replay_missed(was_quiet);

	/* A CPU still to start, or one that opens its interrupts later, parks on the request. */
	atomic_raw_store_release(&panic_stop_request, 1U);

	/* Resets after the wait when the policy and the platform allow it; the HAL has stopped the others. */
	if (panic_can_reboot())
		panic_finish_stopped();

	/* Otherwise this CPU stays stopped too. */
	panic_stage = KERN_PANIC_STAGE_HALTING;
	hal_cpu_park();
}

/*
 * Reports a fatal kernel condition and stops the machine.
 *
 * The first CPU to get here owns the panic.  It records the stop in the
 * ring, shows the console, and then either resets the machine after the
 * wait the policy gives, or asks the other CPUs to stop and leaves the
 * stop to the HAL.  Before a console is published a reset is handed to
 * the HAL too, which prints the report where the early console shows it
 * and gives the stop to kernel_fatal_handler(), which counts down and
 * resets.
 */
void
kern_fatal(
	const char *file,
	int line,
	const char *message)
{
	char record[256];
	char caller[48];
	const char *site;
	const char *reason;
	int owner;
	int reboot;
	int handed;
	int was_quiet;
	int replayed;

	/* Nothing on this CPU interrupts the stop from here on. */
	(void)hal_irq_disable();

	/* Takes the entry first, so that a fault in the work below is a nested panic. */
	owner = panic_enter(0);

	/* Names a stop that came without a site or a message. */
	site = file;
	if (site == NULL)
		site = "?";
	reason = message;
	if (reason == NULL)
		reason = "unknown";

	/* Keeps the site and the reason in the ring (BUG-158). */
	(void)kern_snprintf(record, sizeof(record), "fatal: %s:%d: %s\n",
			    site, line, reason);
	kern_log_record_fatal(record);

	/* A CPU that is not the owner has left its line in the ring and stops. */
	if (!owner)
		panic_park_self();

	/* Reads whether the boot was quiet before the console is shown, which ends it. */
	was_quiet = kern_log_quiet();

	/* The console is shown for the stop, over a quiet boot or a graphics mode. */
	kern_text_reveal_fatal();

	/* From here the HAL's characters are drawn without waiting for a lock a stopped CPU may hold. */
	kern_text_fatal_draw_begin();

	/*
	 * Before a console is published only the HAL can show its early
	 * console, which a quiet boot keeps off the screen: a reset is then
	 * handed to the HAL, which prints the record and gives the stop back.
	 */
	reboot = panic_can_reboot();
	handed = reboot && kern_log_console_current() == NULL;

	/* A screen that missed lines gets the ring's last ones again, the record among them. */
	replayed = panic_replay_missed(was_quiet);

	/* A reset prints the record first, as the HAL would, and the caller after it, unless it was just drawn. */
	if (reboot && !handed && !replayed)
		panic_puts(record);

	/* Names the caller, which the HAL's own trace no longer starts with. */
	(void)kern_snprintf(caller, sizeof(caller), "fatal: caller %lx\n",
			    (unsigned long)(uintptr_t)__builtin_return_address(0));
	kern_log_record_fatal(caller);
	panic_puts(caller);

	/* The HAL prints the record and gives the stop to kernel_fatal_handler(), which resets. */
	if (handed) {
		panic_stage = KERN_PANIC_STAGE_HANDED;
		hal_fatal(file, line, message);
		panic_halt_here();
	}

	/* Resets after the wait when the policy and the platform allow it. */
	if (reboot)
		panic_finish();

	/* Otherwise the other CPUs stop first and the HAL owns the stop; it records the site and never returns. */
	panic_stage = KERN_PANIC_STAGE_HALTING;
	panic_stop_others();
	hal_fatal(file, line, message);

	/* The HAL does not return; this keeps the stop in place if it ever did. */
	panic_halt_here();
}
/*
 * Fills a policy with the defaults.
 */
void
kern_panic_policy_default(
	struct kern_panic_policy *policy)
{
	/* A panic reboots after the default wait, and no test panic is asked for. */
	policy->action = KERN_PANIC_ACTION_REBOOT;
	policy->wait_seconds = KERN_PANIC_WAIT_DEFAULT_SECONDS;
	policy->test_kind = KERN_PANIC_TEST_NONE;
	policy->test_seconds = 0U;
}

/*
 * Reads the panic parameters from a boot parameter line.
 */
unsigned
kern_panic_policy_read(
	const char *line,
	size_t capacity,
	struct kern_panic_policy *policy)
{
	const char *values[PANIC_PARAMETER_COUNT];
	size_t value_lengths[PANIC_PARAMETER_COUNT];
	unsigned counts[PANIC_PARAMETER_COUNT];
	const char *token;
	const char *value;
	size_t token_length;
	size_t value_length;
	size_t position;
	unsigned result;
	unsigned index;
	uint32_t number;
	enum kern_panic_test_kind kind;

	/* Starts from the defaults, which a parameter that is not given keeps. */
	kern_panic_policy_default(policy);
	result = 0U;

	/* A missing line gives the defaults. */
	if (line == NULL)
		return 0U;

	/* Forgets every parameter seen so far. */
	for (index = 0U; index < PANIC_PARAMETER_COUNT; index++) {
		values[index] = NULL;
		value_lengths[index] = 0U;
		counts[index] = 0U;
	}

	/* Walks the tokens of the line once and notes each panic parameter. */
	position = 0U;
	while (panic_token_next(line, capacity, &position, &token,
				&token_length)) {
		for (index = 0U; index < PANIC_PARAMETER_COUNT; index++) {
			if (!panic_token_value(token, token_length,
					       panic_parameter_names[index],
					       &value, &value_length))
				continue;

			/* The first occurrence is kept; a later one only counts. */
			if (counts[index] == 0U) {
				values[index] = value;
				value_lengths[index] = value_length;
			}
			if (counts[index] < 2U)
				counts[index]++;
		}
	}

	/* Takes panic.action=, refusing a form that is wrong or a second occurrence. */
	if (counts[KERN_PANIC_PARAMETER_ACTION] != 0U) {
		value = values[KERN_PANIC_PARAMETER_ACTION];
		value_length = value_lengths[KERN_PANIC_PARAMETER_ACTION];
		if (counts[KERN_PANIC_PARAMETER_ACTION] > 1U) {
			result |= KERN_PANIC_POLICY_BAD_ACTION;
		} else if (panic_text_equals(value, value_length, "reboot")) {
			policy->action = KERN_PANIC_ACTION_REBOOT;
		} else if (panic_text_equals(value, value_length, "halt")) {
			policy->action = KERN_PANIC_ACTION_HALT;
		} else {
			result |= KERN_PANIC_POLICY_BAD_ACTION;
		}
	}

	/* Takes panic.wait=, bringing a value above the maximum down to it. */
	if (counts[KERN_PANIC_PARAMETER_WAIT] != 0U) {
		value = values[KERN_PANIC_PARAMETER_WAIT];
		value_length = value_lengths[KERN_PANIC_PARAMETER_WAIT];
		if (counts[KERN_PANIC_PARAMETER_WAIT] > 1U) {
			result |= KERN_PANIC_POLICY_BAD_WAIT;
		} else if (!panic_digits_value(value, value_length, &number)) {
			result |= KERN_PANIC_POLICY_BAD_WAIT;
		} else if (number > KERN_PANIC_WAIT_MAX_SECONDS) {
			policy->wait_seconds = KERN_PANIC_WAIT_MAX_SECONDS;
			result |= KERN_PANIC_POLICY_CLAMPED_WAIT;
		} else {
			policy->wait_seconds = number;
		}
	}

	/* Takes panic.test=, refusing a delay of 0 or above the maximum. */
	if (counts[KERN_PANIC_PARAMETER_TEST] != 0U) {
		value = values[KERN_PANIC_PARAMETER_TEST];
		value_length = value_lengths[KERN_PANIC_PARAMETER_TEST];
		if (counts[KERN_PANIC_PARAMETER_TEST] > 1U) {
			result |= KERN_PANIC_POLICY_BAD_TEST;
		} else if (!panic_test_split(value, value_length, &number,
					     &kind)) {
			result |= KERN_PANIC_POLICY_BAD_TEST;
		} else if (number == 0U ||
			   number > KERN_PANIC_TEST_MAX_SECONDS) {
			result |= KERN_PANIC_POLICY_BAD_TEST;
		} else {
			policy->test_kind = kind;
			policy->test_seconds = number;
		}
	}

	/* Tells which parameters were not used as written. */
	return result;
}

/*
 * Reports whether a value has the form its parameter takes.
 */
int
kern_panic_value_check(
	enum kern_panic_parameter parameter,
	const char *value,
	size_t length)
{
	uint32_t number;
	enum kern_panic_test_kind kind;

	/* A value with bytes needs a place they are in. */
	if (value == NULL && length != 0U)
		return 0;

	/* Judges the form of the value by the parameter it belongs to. */
	switch (parameter) {
	case KERN_PANIC_PARAMETER_ACTION:
		if (panic_text_equals(value, length, "reboot"))
			return 1;
		if (panic_text_equals(value, length, "halt"))
			return 1;
		return 0;

	case KERN_PANIC_PARAMETER_WAIT:
		return panic_digits_value(value, length, &number);

	case KERN_PANIC_PARAMETER_TEST:
		return panic_test_split(value, length, &number, &kind);

	default:
		return 0;
	}
}

/*
 * Reports whether a wait has passed between two counter samples.
 */
int
kern_panic_wait_over(
	uint64_t start,
	uint64_t now,
	uint64_t frequency_hz,
	uint32_t seconds)
{
	uint64_t elapsed;
	uint64_t needed;

	/* Without a counter the caller cannot wait, so the wait is over. */
	if (frequency_hz == 0U)
		return 1;

	/* Counts the elapsed counts; unsigned arithmetic survives one wrap. */
	elapsed = now - start;

	/* Counts what the wait needs, saturating where the product would overflow. */
	if (seconds != 0U && frequency_hz > UINT64_MAX / seconds)
		needed = UINT64_MAX;
	else
		needed = frequency_hz * seconds;

	/* The wait is over once the elapsed counts reach what it needs. */
	if (elapsed >= needed)
		return 1;

	return 0;
}

/*
 * Counts the whole seconds left of a wait, rounded up.
 */
uint32_t
kern_panic_seconds_left(
	uint64_t start,
	uint64_t now,
	uint64_t frequency_hz,
	uint32_t seconds)
{
	uint64_t whole;

	/* Without a counter no time is left. */
	if (frequency_hz == 0U)
		return 0U;

	/* A wait that is over has nothing left. */
	if (kern_panic_wait_over(start, now, frequency_hz, seconds))
		return 0U;

	/*
	 * Counts the seconds that have wholly passed, by quotient so that no
	 * product overflows.  A part of a second that has passed still leaves
	 * the rest of that second, so rounding up gives seconds less the
	 * whole seconds in every case.
	 */
	whole = (now - start) / frequency_hz;
	if (whole >= seconds)
		return 0U;

	return seconds - (uint32_t)whole;
}

/*
 * Decides what a second entry into the panic path does on its own CPU.
 */
enum kern_panic_reentry
kern_panic_reentry_step(
	enum kern_panic_stage stage,
	unsigned depth)
{
	/* Past the depth limit the CPU only halts. */
	if (depth > KERN_PANIC_REENTRY_MAX)
		return KERN_PANIC_REENTRY_HALT;

	/* Each stage moves the panic on, never back. */
	switch (stage) {
	case KERN_PANIC_STAGE_REPORT:
		return KERN_PANIC_REENTRY_CONTINUE_QUIET;

	case KERN_PANIC_STAGE_HANDED:
		return KERN_PANIC_REENTRY_TAKE_BACK;

	case KERN_PANIC_STAGE_STOP:
	case KERN_PANIC_STAGE_WAIT:
		return KERN_PANIC_REENTRY_RESET;

	default:
		return KERN_PANIC_REENTRY_HALT;
	}
}

/*
 * Names a kind of test panic as panic.test= spells it.
 */
static const char *
panic_test_kind_name(
	enum kern_panic_test_kind kind)
{
	if (kind == KERN_PANIC_TEST_FAULT)
		return "fault";
	if (kind == KERN_PANIC_TEST_HAL)
		return "hal";

	return "fatal";
}

/*
 * Reads the panic policy from the loader's line.
 */
void
kern_panic_init(
	const char *line)
{
	unsigned bits;

	/* Reads the three parameters; one that is refused keeps its default. */
	bits = kern_panic_policy_read(line, KERN_BOOT_PARAMETERS_STORAGE_SIZE,
				      &panic_policy);

	/* Says what a panic will do. */
	if (panic_policy.action == KERN_PANIC_ACTION_HALT)
		kern_logf("panic: a panic halts the machine (panic.action=halt)\n");
	else if (kern_platform_panic_reset == NULL)
		kern_logf("panic: a panic halts the machine: this platform has no reset for it\n");
	else if (!panic_counter_runs())
		kern_logf("panic: a panic reboots the machine after %u s once the clock counter runs, and halts it until then (panic.action=halt keeps it stopped)\n",
			  (unsigned)panic_policy.wait_seconds);
	else
		kern_logf("panic: a panic reboots the machine after %u s (panic.action=halt keeps it stopped)\n",
			  (unsigned)panic_policy.wait_seconds);

	/* Says which parameters were not used as written. */
	if ((bits & KERN_PANIC_POLICY_BAD_ACTION) != 0U)
		kern_logf("panic: panic.action= is not reboot or halt, or is given twice; the default is used\n");
	if ((bits & KERN_PANIC_POLICY_BAD_WAIT) != 0U)
		kern_logf("panic: panic.wait= is not a number of seconds, or is given twice; the default is used\n");
	if ((bits & KERN_PANIC_POLICY_CLAMPED_WAIT) != 0U)
		kern_logf("panic: panic.wait= is above %u s; %u s is used\n",
			  (unsigned)KERN_PANIC_WAIT_MAX_SECONDS,
			  (unsigned)KERN_PANIC_WAIT_MAX_SECONDS);
	if ((bits & KERN_PANIC_POLICY_BAD_TEST) != 0U)
		kern_logf("panic: panic.test= is not SECONDS[,fatal|,fault|,hal] within %u s, or is given twice; no test panic\n",
			  (unsigned)KERN_PANIC_TEST_MAX_SECONDS);

	/* Says when a test panic comes. */
	if (panic_policy.test_kind != KERN_PANIC_TEST_NONE)
		kern_logf("panic: a test panic (%s) comes in %u s, as panic.test= asks\n",
			  panic_test_kind_name(panic_policy.test_kind),
			  (unsigned)panic_policy.test_seconds);
}

/*
 * Reports whether panic.test= asked for a test panic.
 */
int
kern_panic_test_pending(void)
{
	/* A valid panic.test= left a kind. */
	return panic_policy.test_kind != KERN_PANIC_TEST_NONE;
}

/*
 * Stops the machine for an unresolved supervisor fault.
 */
void
kern_panic_fault(
	uintptr_t vector,
	uintptr_t pc,
	uintptr_t address,
	uintptr_t error_code)
{
	char record[160];
	int owner;
	int was_quiet;
	int replayed;

	/* Nothing on this CPU interrupts the stop from here on. */
	(void)hal_irq_disable();

	/* Takes the entry first, so that a fault in the work below is a nested panic. */
	owner = panic_enter(0);

	/* Keeps the fault in the ring, where a debugger or a later dmesg reads it. */
	(void)kern_snprintf(record, sizeof(record),
			    "fatal: supervisor fault vector=%lu pc=0x%lx address=0x%lx error=0x%lx\n",
			    (unsigned long)vector,
			    (unsigned long)pc,
			    (unsigned long)address,
			    (unsigned long)error_code);
	kern_log_record_fatal(record);

	/* A CPU that is not the owner has left its line in the ring and stops. */
	if (!owner)
		panic_park_self();

	/* Reads whether the boot was quiet before the console is shown, which ends it. */
	was_quiet = kern_log_quiet();

	/* The console is shown for the stop, over a quiet boot or a graphics mode. */
	kern_text_reveal_fatal();

	/* From here the HAL's characters are drawn without waiting for a lock a stopped CPU may hold. */
	kern_text_fatal_draw_begin();

	/* A screen that missed lines gets the ring's last ones again, the fault's among them. */
	replayed = panic_replay_missed(was_quiet);

	/* Resets after the wait when the policy and the platform allow it. */
	if (panic_can_reboot()) {
		/*
		 * Before a console is published the HAL prints the registers
		 * over its early console and gives the stop back to
		 * kernel_fatal_handler(), which resets.
		 */
		if (kern_log_console_current() == NULL) {
			panic_stage = KERN_PANIC_STAGE_HANDED;
			return;
		}

		/* The record is printed unless it was just drawn again. */
		if (!replayed)
			panic_puts(record);
		panic_finish();
	}

	/* Otherwise the other CPUs stop and the HAL prints the registers and halts. */
	panic_stage = KERN_PANIC_STAGE_HALTING;
	panic_stop_others();
}

/*
 * Parks this CPU when a panic on another CPU asked every other CPU to stop.
 */
void
kern_panic_check_stop(void)
{
	/* Most of the time no panic is under way. */
	if (atomic_raw_load_acquire(&panic_stop_request) == 0U)
		return;

	/* The CPU that asked is the one that goes on. */
	if (atomic_raw_load_acquire(&panic_owner) == (unsigned)hal_cpu_current() + 1U)
		return;

	panic_park_self();
}

/*
 * Reports whether a panic has an owner.
 *
 * Once it is 1 it stays 1.  Takes no lock, so any context may call it.
 */
int
kern_panic_started(void)
{
	/* A named owner means the panic path is under way. */
	return atomic_raw_load_acquire(&panic_owner) != 0U;
}

/*
 * Takes the panic path's entry on this CPU.
 *
 * Returns 1 for the first entry of the panic, which then reports it, and
 * 0 for a CPU that entered while another CPU owns the panic: the caller
 * keeps its line in the ring and stops.  hal_stop is 1 for the HAL's entry
 * (kernel_fatal_handler()): it returns PANIC_ENTRY_TAKEN_BACK for a stop
 * that this CPU handed to the HAL.  A second entry on the owner never
 * returns otherwise; it goes on as kern_panic_reentry_step() says.
 */
static int
panic_enter(
	int hal_stop)
{
	enum kern_panic_reentry step;
	unsigned self;
	unsigned expected;

	/* Names this CPU as the owner when no CPU is. */
	self = (unsigned)hal_cpu_current() + 1U;
	expected = 0U;
	if (atomic_raw_compare_exchange(&panic_owner, &expected, self)) {
		panic_depth = 1U;
		panic_quiet = 0U;
		panic_stage = KERN_PANIC_STAGE_REPORT;
		return 1;
	}

	/* Another CPU is panicking; one that was here before parks without recording again. */
	if (expected != self) {
		if (panic_bit_set(panic_entered_bits, hal_cpu_current()) != 0U)
			panic_park_self();
		return 0;
	}

	/* This CPU is panicking already; the stage tells what the next entry does. */
	panic_depth++;
	step = kern_panic_reentry_step((enum kern_panic_stage)panic_stage,
				       panic_depth);

	/* The stop handed to the HAL comes back through its entry: the HAL has stopped the others. */
	if (step == KERN_PANIC_REENTRY_TAKE_BACK) {
		if (hal_stop) {
			panic_stage = KERN_PANIC_STAGE_STOP;
			return PANIC_ENTRY_TAKEN_BACK;
		}

		/* Any other entry means the HAL's report went wrong. */
		step = KERN_PANIC_REENTRY_CONTINUE_QUIET;
	}

	/* The report went wrong: nothing more is printed, and the panic goes on. */
	if (step == KERN_PANIC_REENTRY_CONTINUE_QUIET) {
		panic_quiet = 1U;
		if (panic_can_reboot())
			panic_finish();
		panic_stage = KERN_PANIC_STAGE_HALTING;
		panic_stop_others();

		/* Stops every CPU through the HAL, which prints nothing. */
		hal_cpu_panic_all();
	}

	/* The stop or the wait went wrong: resets at once. */
	if (step == KERN_PANIC_REENTRY_RESET)
		panic_reset_now();

	/* Nothing more can be done on this CPU. */
	panic_halt_here();
}

/*
 * Reports whether the panic ends in a reset: the policy says so, the
 * platform has a reset for it, and a counter can time the wait.
 */
static int
panic_can_reboot(void)
{
	/* Before the policy is read, or with panic.action=halt, the machine halts. */
	if (panic_policy.action != KERN_PANIC_ACTION_REBOOT)
		return 0;

	/* A platform without a reset for a panic halts. */
	if (kern_platform_panic_reset == NULL)
		return 0;

	/* Without a counter the wait cannot be kept; the machine halts as it did. */
	return panic_counter_runs();
}

/*
 * Reports whether the clock counter can be read now, with a rate.
 */
static int
panic_counter_runs(void)
{
	uint64_t counter;
	uint64_t frequency;

	/* A counter that answers with a rate times the wait. */
	counter = 0U;
	frequency = 0U;
	if (!kern_rtc_read_counter(&counter, &frequency) || frequency == 0U)
		return 0;

	return 1;
}

/*
 * Stops this CPU for a panic on another one.
 */
static void
panic_park_self(void)
{
	/* Counts this CPU among the stopped ones, then stops for good. */
	(void)panic_bit_set(panic_parked_bits, hal_cpu_current());
	hal_cpu_park();
}

/*
 * Halts this CPU for good.
 */
static void
panic_halt_here(void)
{
	/* Nothing brings this CPU back. */
	panic_stage = KERN_PANIC_STAGE_HALTING;
	(void)hal_irq_disable();
	for (;;)
		hal_halt();
}

/*
 * Waits a number of seconds by the counter; returns 0 if the counter cannot be read.
 */
static int
panic_takeover_wait(
	uint32_t seconds)
{
	uint64_t start;
	uint64_t now;
	uint64_t frequency;

	/* Starts at the first reading. */
	start = 0U;
	frequency = 0U;
	if (!kern_rtc_read_counter(&start, &frequency) || frequency == 0U)
		return 0;

	/* Reads until the wait is over. */
	for (;;) {
		now = 0U;
		if (!kern_rtc_read_counter(&now, &frequency) || frequency == 0U)
			return 0;
		if (kern_panic_wait_over(start, now, frequency, seconds))
			return 1;
		hal_compiler_barrier();
	}
}

/*
 * Resets the machine in the place of the owner, and halts if that does not take effect.
 *
 * The stage is the owner's, so it is not written.
 */
static void
panic_takeover_reset(void)
{
	/* Nothing on this CPU interrupts the reset. */
	(void)hal_irq_disable();
	if (kern_platform_panic_reset != NULL)
		kern_platform_panic_reset();

	/* The reset did not take effect; nothing more can be done. */
	for (;;)
		hal_halt();
}

/*
 * Ends a CPU that entered while another CPU owns the panic.
 *
 * The HAL stopped the owner, or the owner is still reporting.  When the
 * policy resets, waits past the owner's own wait and then resets in its
 * place, after showing why; otherwise parks.
 */
static void
panic_takeover(
	const char *record)
{
	uint32_t seconds;

	/* A machine that stays stopped keeps this CPU stopped too. */
	if (!panic_can_reboot())
		panic_park_self();

	/* The owner resets within its wait; one that did not is taken to have stopped. */
	seconds = panic_policy.wait_seconds + PANIC_TAKEOVER_SLACK_SECONDS;
	if (!panic_takeover_wait(seconds))
		panic_park_self();

	/* Marks this CPU before drawing, so that a stop of the HAL while it draws resets. */
	atomic_raw_store_release(&panic_takeover_cpu, (unsigned)hal_cpu_current() + 1U);

	/* The owner's report went wrong, so a report is not drawn; the reset comes at once. */
	if (panic_quiet == 0U) {
		kern_text_reveal_fatal();
		panic_puts(record);
		panic_puts("panic: the CPU that owned the panic stopped; resetting in 2 s\n");
		(void)panic_takeover_wait(PANIC_TAKEOVER_SHOW_SECONDS);
	}

	panic_takeover_reset();
}

/*
 * Asks every other CPU to stop, and waits a second for them.
 */
static void
panic_stop_others(void)
{
	struct hal_cpu_mask ready;
	struct hal_cpu_mask asked;
	hal_cpu_id_t self;
	hal_cpu_id_t cpu;
	unsigned others;
	uint64_t start;
	uint64_t now;
	uint64_t frequency;
	int counted;

	/* Marks the request before the notifications, which the handlers answer. */
	atomic_raw_store_release(&panic_stop_request, 1U);

	/* Notifies each CPU that is up, one at a time, so that one failure does not spare the rest. */
	hal_cpu_ready_mask(&ready);
	self = hal_cpu_current();
	others = 0U;
	asked = ready;
	for (cpu = 0U; cpu < hal_cpu_count(); cpu++) {
		if (cpu == self || !hal_cpu_mask_test(&ready, cpu)) {
			hal_cpu_mask_clear(&asked, cpu);
			continue;
		}
		others++;
		(void)hal_cpu_notify(cpu);
	}

	/* A machine of one CPU has no one to wait for. */
	if (others == 0U)
		return;

	/* Waits a second for them, by the counter; without one the wait is skipped. */
	start = 0U;
	frequency = 0U;
	counted = kern_rtc_read_counter(&start, &frequency) && frequency != 0U;
	while (counted && panic_stopped_count(&asked, self) < others) {
		now = 0U;
		if (!kern_rtc_read_counter(&now, &frequency) || frequency == 0U)
			break;
		if (kern_panic_wait_over(start, now, frequency, 1U))
			break;
		hal_compiler_barrier();
	}

	/* Without a counter nothing was waited for, so only the request is reported. */
	if (!counted) {
		panic_puts("panic: asked ");
		panic_put_number(others);
		panic_puts(" other CPUs to stop\n");
		return;
	}

	/* A CPU that did not stop is a diagnosis by its absence from the count. */
	panic_puts("panic: ");
	panic_put_number(panic_stopped_count(&asked, self));
	panic_puts(" of ");
	panic_put_number(others);
	panic_puts(" other CPUs stopped\n");
}

/*
 * Sets the bit of a CPU in a mask of words, and returns what it was before
 * (0 or 1; a CPU beyond the mask is never set).
 */
static unsigned
panic_bit_set(
	volatile unsigned *bits,
	hal_cpu_id_t cpu)
{
	unsigned bit;
	unsigned before;

	/* A CPU number the masks cannot hold has no bit. */
	if (cpu >= HAL_CPU_MAX)
		return 0U;

	bit = 1U << (cpu % 32U);
	before = atomic_raw_fetch_or_release(&bits[cpu / 32U], bit);
	return (before & bit) != 0U ? 1U : 0U;
}

/*
 * Counts the CPUs of a mask that have stopped for the panic.
 */
static unsigned
panic_stopped_count(
	const struct hal_cpu_mask *asked,
	hal_cpu_id_t self)
{
	hal_cpu_id_t cpu;
	unsigned count;

	/* Only a CPU that was asked counts, so one that stopped on its own does not. */
	count = 0U;
	for (cpu = 0U; cpu < hal_cpu_count() && cpu < HAL_CPU_MAX; cpu++) {
		if (cpu == self || !hal_cpu_mask_test(asked, cpu))
			continue;
		if ((atomic_raw_load_acquire(&panic_parked_bits[cpu / 32U]) &
		     (1U << (cpu % 32U))) != 0U)
			count++;
	}
	return count;
}

/*
 * Waits the policy's seconds with the report on the screen, counting down.
 */
static void
panic_wait(void)
{
	uint64_t start;
	uint64_t now;
	uint64_t frequency;
	uint32_t seconds;
	uint32_t left;
	uint32_t shown;

	/* Marks the stage before the wait so that a nested panic resets. */
	panic_stage = KERN_PANIC_STAGE_WAIT;

	/* A wait of 0 s, or no counter to keep it with, goes straight to the reset. */
	seconds = panic_policy.wait_seconds;
	start = 0U;
	frequency = 0U;
	if (seconds != 0U && kern_rtc_read_counter(&start, &frequency) &&
	    frequency != 0U) {
		panic_puts("panic: rebooting in ");
		panic_put_number(seconds);
		panic_puts(" s (boot parameter panic.action=halt keeps the machine stopped): ");

		/* Prints each second left once, on one line. */
		shown = 0U;
		for (;;) {
			now = 0U;
			if (!kern_rtc_read_counter(&now, &frequency) ||
			    frequency == 0U)
				break;
			left = kern_panic_seconds_left(start, now, frequency,
						       seconds);
			if (left == 0U)
				break;
			if (left != shown) {
				panic_put_number(left);
				panic_puts(" ");
				shown = left;
			}
			hal_compiler_barrier();
		}
		panic_puts("\n");
	}

	panic_puts("panic: rebooting now\n");
}

/*
 * Stops the others, waits, and resets.
 */
static void
panic_finish(void)
{
	/* Each step moves the stage forward, so that a nested panic knows where this one was. */
	panic_stage = KERN_PANIC_STAGE_STOP;
	panic_stop_others();

	/* Shows the console again: until the others stopped, one of them may have drawn over it or suspended it. */
	if (panic_quiet == 0U)
		kern_text_reveal_fatal();

	panic_wait();
	panic_reset_now();
}

/*
 * Waits and resets after the HAL has stopped the other CPUs.
 */
static void
panic_finish_stopped(void)
{
	/* Shows the console again, for a CPU that opened its interrupts after the first showing. */
	if (panic_quiet == 0U)
		kern_text_reveal_fatal();

	panic_wait();
	panic_reset_now();
}

/*
 * Resets the machine through the platform, and halts if that does not take effect.
 */
static void
panic_reset_now(void)
{
	/* A platform without a panic reset never gets here, but a halt is the safe answer. */
	panic_stage = KERN_PANIC_STAGE_RESET;
	if (kern_platform_panic_reset != NULL)
		kern_platform_panic_reset();

	panic_halt_here();
}

/*
 * The body of the thread that panics on purpose.
 */
void
kern_panic_test_main(
	void *argument)
{
	uint64_t deadline;

	(void)argument;

	/* Sleeps until the time panic.test= gave, waking again if it is called early. */
	deadline = sched_ticks() +
		   kern_ms_to_ticks((uint64_t)panic_policy.test_seconds * 1000U);
	while (sched_ticks() < deadline)
		sched_sleep(deadline);

	/* A fault in this thread is a supervisor fault, since it has no user side. */
	if (panic_policy.test_kind == KERN_PANIC_TEST_FAULT) {
		(void)*(volatile uint32_t *)panic_test_fault_address;

		/* Reaching here means the load did not fault, which the test must not pass as a fault. */
		KERN_FATAL("panic.test=fault: the load did not fault");
	}

	/* hal_fatal() is the stop the HAL reports; kernel code calls it directly in many places. */
	if (panic_policy.test_kind == KERN_PANIC_TEST_HAL) {
		hal_fatal(__FILE__, __LINE__, "test panic requested by panic.test=,hal");

		/* Reaching here means the HAL returned, which a stop must not do. */
		KERN_FATAL("panic.test=hal: hal_fatal() returned");
	}

	KERN_FATAL("test panic requested by panic.test=");
}

/*
 * Reports whether a byte separates the tokens of a boot parameter line.
 */
static int
panic_is_separator(
	char byte)
{
	/* The same four bytes the common parser separates tokens by. */
	if (byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n')
		return 1;

	return 0;
}

/*
 * Finds the next token of a line, never reading at or past capacity.
 */
static int
panic_token_next(
	const char *line,
	size_t capacity,
	size_t *position,
	const char **token,
	size_t *length)
{
	size_t at;
	size_t start;

	/* Skips the separators before the token. */
	at = *position;
	while (at < capacity && panic_is_separator(line[at]))
		at++;

	/* The terminator or the end of the capacity ends the line. */
	if (at >= capacity || line[at] == '\0') {
		*position = at;
		return 0;
	}

	/* Takes the bytes up to the next separator, terminator or the capacity. */
	start = at;
	while (at < capacity && line[at] != '\0' &&
	       !panic_is_separator(line[at]))
		at++;

	*position = at;
	*token = line + start;
	*length = at - start;

	return 1;
}

/*
 * Splits a token that starts with name and '=' into the value after it.
 */
static int
panic_token_value(
	const char *token,
	size_t token_length,
	const char *name,
	const char **value,
	size_t *value_length)
{
	size_t name_length;
	size_t index;

	/* Measures the name. */
	name_length = 0U;
	while (name[name_length] != '\0')
		name_length++;

	/* A token that is not longer than the name has no room for '='. */
	if (token_length <= name_length)
		return 0;

	/* The token must start with the name. */
	for (index = 0U; index < name_length; index++) {
		if (token[index] != name[index])
			return 0;
	}

	/* The name must end at a '=', so panic.actionx= is another parameter. */
	if (token[name_length] != '=')
		return 0;

	/* Hands back what follows the '='. */
	*value = token + name_length + 1U;
	*value_length = token_length - name_length - 1U;

	return 1;
}

/*
 * Reports whether length bytes are exactly the characters of a literal.
 */
static int
panic_text_equals(
	const char *text,
	size_t length,
	const char *literal)
{
	size_t index;

	/* Compares byte by byte, reading no more than length bytes of text. */
	for (index = 0U; index < length; index++) {
		if (literal[index] == '\0')
			return 0;
		if (text[index] != literal[index])
			return 0;
	}

	/* The literal must end where the text does. */
	if (literal[length] != '\0')
		return 0;

	return 1;
}

/*
 * Reads one to six decimal digits as a number.
 */
static int
panic_digits_value(
	const char *text,
	size_t length,
	uint32_t *number)
{
	size_t index;
	uint32_t total;

	/* Six digits at most keeps the number below 1000000. */
	if (length == 0U || length > PANIC_DIGITS_MAX)
		return 0;

	/* Adds the digits from the most significant one. */
	total = 0U;
	for (index = 0U; index < length; index++) {
		if (text[index] < '0' || text[index] > '9')
			return 0;
		total = total * 10U + (uint32_t)(text[index] - '0');
	}

	*number = total;

	return 1;
}

/*
 * Splits a panic.test= value into its delay and the kind of panic.
 */
static int
panic_test_split(
	const char *value,
	size_t length,
	uint32_t *seconds,
	enum kern_panic_test_kind *kind)
{
	size_t digits;

	/* The digits run up to a comma or the end. */
	digits = 0U;
	while (digits < length && value[digits] != ',')
		digits++;

	/* The delay is one to six digits. */
	if (!panic_digits_value(value, digits, seconds))
		return 0;

	/* Without a comma the test is a KERN_FATAL() one. */
	if (digits == length) {
		*kind = KERN_PANIC_TEST_FATAL;
		return 1;
	}

	/* After a comma only fatal, fault or hal is allowed. */
	if (panic_text_equals(value + digits + 1U, length - digits - 1U,
			      "fatal")) {
		*kind = KERN_PANIC_TEST_FATAL;
		return 1;
	}
	if (panic_text_equals(value + digits + 1U, length - digits - 1U,
			      "fault")) {
		*kind = KERN_PANIC_TEST_FAULT;
		return 1;
	}
	if (panic_text_equals(value + digits + 1U, length - digits - 1U,
			      "hal")) {
		*kind = KERN_PANIC_TEST_HAL;
		return 1;
	}

	return 0;
}
