/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Kernel panic and the console sink used by the kernel's libc subset.
 */

#include "hal/hal.h"
#include "kern/klog.h"
#include "kern/panic.h"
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

static int panic_is_separator(char byte);
static int panic_token_next(const char *line, size_t capacity, size_t *position, const char **token, size_t *length);
static int panic_token_value(const char *token, size_t token_length, const char *name, const char **value, size_t *value_length);
static int panic_text_equals(const char *text, size_t length, const char *literal);
static int panic_digits_value(const char *text, size_t length, uint32_t *number);
static int panic_test_split(const char *value, size_t length, uint32_t *seconds, enum kern_panic_test_kind *kind);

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
 * Writes a terminated string through the console character path.
 */
static void
panic_puts(
	const char *string)
{
	/* Emits every byte in order; the fatal record keeps the text in the ring. */
	while (*string != '\0')
		kern_log_console_putc((unsigned char)*string++);
}

/*
 * Reports a fatal kernel error and halts the machine.
 */
__attribute__((noreturn)) void
__libc_panic(
	const char *message)
{
	char record[256];
	const char *reason;

	/* Nothing on this CPU interrupts the stop from here on. */
	(void)hal_irq_disable();

	/* Names a panic that came without a message. */
	reason = message;
	if (reason == NULL)
		reason = "unknown";

	/* Keeps the reason in the ring, where a debugger or a later dmesg reads it (BUG-158). */
	(void)kern_snprintf(record, sizeof(record), "kernel panic: %s\n", reason);
	kern_log_record_fatal(record);

	/* The console is shown for the panic, over a quiet boot or a graphics mode. */
	kern_text_reveal_fatal();

	/* Prints the panic message, substituting a marker for a missing one. */
	panic_puts("kernel panic: ");
	panic_puts(reason);
	panic_puts("\n");

	/* Halts permanently with interrupts disabled. */
	(void)hal_irq_disable();
	for (;;)
		hal_halt();
}

/*
 * Reports a fatal kernel condition and stops the machine.
 */
void
kern_fatal(
	const char *file,
	int line,
	const char *message)
{
	char record[256];
	const char *site;
	const char *reason;

	/* Nothing on this CPU interrupts the stop from here on. */
	(void)hal_irq_disable();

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

	/* The console is shown for the stop, over a quiet boot or a graphics mode. */
	kern_text_reveal_fatal();

	/* The HAL owns the stop; it records the site and never returns. */
	hal_fatal(file, line, message);

	/* The HAL does not return; this keeps the stop in place if it ever did. */
	(void)hal_irq_disable();
	for (;;)
		hal_halt();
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

	case KERN_PANIC_STAGE_STOP:
	case KERN_PANIC_STAGE_WAIT:
		return KERN_PANIC_REENTRY_RESET;

	default:
		return KERN_PANIC_REENTRY_HALT;
	}
}

/*
 * Reads the panic policy from the loader's line.
 */
void
kern_panic_init(
	const char *line)
{
	/* Nothing is read. */
	(void)line;
}

/*
 * Starts the thread that panics on purpose when panic.test= asks for one.
 */
int
kern_panic_test_start(void)
{
	/* No test is started. */
	return 0;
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
	/* The stop is left to the HAL. */
	(void)vector;
	(void)pc;
	(void)address;
	(void)error_code;
}

/*
 * Parks this CPU when a panic on another CPU asked every other CPU to stop.
 */
void
kern_panic_check_stop(void)
{
	/* No panic stops the others. */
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

	/* After a comma only fatal or fault is allowed. */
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

	return 0;
}
