/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How the loader stops: it says why on the console, shows a code on the LEDs
 * and waits.  It does not reset the machine, which would repeat the same
 * failure for ever.
 */

#include "mp1.h"

/* Set while a stop or an exception is being reported; it is never cleared. */
static uint32_t stop_reporting;

/*
 * Waits for ever without touching any device.
 */
void
mp1_wait(void)
{
	/* Sleeps again after every wake-up. */
	for (;;)
		__asm__ volatile ("wfi");
}

/*
 * Shows a code on the LEDs and waits for ever.
 */
void
mp1_halt(
	uint32_t led)
{
	/* Takes the LEDs from the hardware and shows the code. */
	mp1_write32(MP1_SYSREGS_LED, MP1_LED_SOFTWARE | led);

	mp1_wait();
}

/*
 * Reports one line, "loader: what: how", and stops with a code.
 */
void
mp1_stop(
	uint32_t led,
	const char *what,
	const char *how)
{
	/* An exception while this line goes out must not report on top of it. */
	stop_reporting = 1;

	/* Writes the line. */
	mp1_uart_puts("loader: ");
	mp1_uart_puts(what);
	mp1_uart_puts(": ");
	mp1_uart_puts(how);
	mp1_uart_puts("\n");

	mp1_halt(led);
}

/*
 * Reports an exception and stops; the trap entry of either stage calls this.
 */
void
mp1_trap(
	uint64_t cause,
	uint64_t pc,
	uint64_t value)
{
	/* An exception inside a report stops silently, without another access. */
	if (stop_reporting != 0U)
		mp1_wait();
	stop_reporting = 1;

	/* Writes the cause, the instruction and the address. */
	mp1_uart_puts("loader: exception: cause ");
	mp1_uart_put_hex(cause, 16);
	mp1_uart_puts(" at ");
	mp1_uart_put_hex(pc, 16);
	mp1_uart_puts(" value ");
	mp1_uart_put_hex(value, 16);
	mp1_uart_puts("\n");

	mp1_halt(MP1_LED_EXCEPTION);
}
