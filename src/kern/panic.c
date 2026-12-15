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
	/* Nothing is written. */
	(void)policy;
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
	/* Nothing is read. */
	(void)line;
	(void)capacity;
	(void)policy;

	return 0;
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
	/* Nothing is checked. */
	(void)parameter;
	(void)value;
	(void)length;

	return 0;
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
	/* Nothing is measured. */
	(void)start;
	(void)now;
	(void)frequency_hz;
	(void)seconds;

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
	/* Nothing is measured. */
	(void)start;
	(void)now;
	(void)frequency_hz;
	(void)seconds;

	return 0;
}

/*
 * Decides what a second entry into the panic path does on its own CPU.
 */
enum kern_panic_reentry
kern_panic_reentry_step(
	enum kern_panic_stage stage,
	unsigned depth)
{
	/* Nothing is decided. */
	(void)stage;
	(void)depth;

	return KERN_PANIC_REENTRY_HALT;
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
