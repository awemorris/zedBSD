/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware's console: a 16550-compatible UART.
 *
 * The baud rate and FIFO are left as whoever started the machine set them;
 * the firmware only waits for the transmit holding register to be empty and
 * writes a byte.  A UART that stays busy loses the byte rather than hang the
 * hart, and a machine with no UART loses all of them.
 */

#include "sbi.h"

/*
 * The registers the firmware touches.
 *
 * Values referenced: NS16550A data sheet (the transmit holding register at
 * offset 0, the line status register at offset 5 and its THR-empty bit).
 */
#define UART_REGISTER_THR		0U
#define UART_REGISTER_LSR		5U
#define UART_LSR_THRE			0x20U

/* How long one byte may wait, as a fraction of a second, and the loop count used before there is a clock. */
#define UART_WAIT_DIVISOR		100U
#define UART_WAIT_SPINS			1000000U

/*
 * The UART, set once by the boot hart before any other hart prints: the base
 * address (0: none), the register stride as a shift and the bytes of an
 * access.
 */
static uint64_t uart_base;
static uint32_t uart_shift;
static uint32_t uart_width;

/* The counter ticks one byte may wait; 0 until the clock is known. */
static uint64_t uart_wait_ticks;

/*
 * Nonzero once a second trap came on the way of saying why a hart failed: the
 * console is taken to be what trapped, and no hart uses it again.  That hart
 * writes the word once.  It is read at the start of each string and of each
 * console call, not at each byte, so a hart already past the reading can
 * still trap once on the console.  It lives in .bss, which a restart clears.
 */
static uint32_t uart_given_up;

static uint32_t uart_read(uint32_t number);
static void uart_write(uint32_t number, uint32_t byte);
static int uart_wait_empty(void);

/*
 * Records where the UART is and how its registers are spaced.
 */
void
sbi_uart_init(
	uint64_t base,
	uint32_t shift,
	uint32_t width)
{
	int ready;

	/* Keeps the three facts the accesses use. */
	uart_base = base;
	uart_shift = shift;
	uart_width = width;

	/* The wait is measured by the clock when it has been set up. */
	uart_wait_ticks = 0;
	ready = sbi_timer_ready();
	if (ready)
		uart_wait_ticks = sbi_machine.timebase / UART_WAIT_DIVISOR;
}

/*
 * Sends one byte, or drops it when the UART is missing or stays busy.
 */
void
sbi_uart_putc(
	char byte)
{
	int empty;

	/* A machine with no UART has nowhere to send it. */
	if (uart_base == 0)
		return;

	/* Waits for room, and drops the byte that finds none. */
	empty = uart_wait_empty();
	if (!empty)
		return;

	/* Hands the byte to the transmitter. */
	uart_write(UART_REGISTER_THR, (uint8_t)byte);
}

/*
 * Gives the console up for every hart.
 *
 * A hart calls it on the way to stop after a second trap, so it is one store
 * and takes no lock.
 */
void
sbi_uart_drop(
	void)
{
	__atomic_store_n(&uart_given_up, 1U, __ATOMIC_RELEASE);
}

/*
 * Tells whether the console was given up.
 */
int
sbi_uart_dropped(
	void)
{
	uint32_t given_up;

	/* Reads the word the failing hart writes. */
	given_up = __atomic_load_n(&uart_given_up, __ATOMIC_ACQUIRE);

	/* Succeeded: whether it is set. */
	return given_up != 0;
}

/*
 * Sends a string, ending each line with a carriage return and a line feed.
 */
void
sbi_uart_puts(
	const char *text)
{
	int dropped;

	/* A console given up is not touched. */
	dropped = sbi_uart_dropped();
	if (dropped)
		return;

	/* Sends the bytes in order, adding the return before each feed. */
	for (; *text != '\0'; text++) {
		/* A terminal needs the return as well as the feed. */
		if (*text == '\n')
			sbi_uart_putc('\r');

		/* Sends the byte itself. */
		sbi_uart_putc(*text);
	}
}

/*
 * Sends a number as 16 hexadecimal digits.
 */
void
sbi_uart_puthex(
	uint64_t number)
{
	int shift;
	unsigned digit;
	int dropped;

	/* A console given up is not touched. */
	dropped = sbi_uart_dropped();
	if (dropped)
		return;

	/* Writes the digits from the most significant. */
	for (shift = 60; shift >= 0; shift -= 4) {
		digit = (unsigned)(number >> shift) & 0xfU;
		if (digit < 10U)
			sbi_uart_putc((char)('0' + digit));
		else
			sbi_uart_putc((char)('a' + digit - 10U));
	}
}

/* Reads register number of the UART. */
static uint32_t
uart_read(
	uint32_t number)
{
	uint64_t address;
	uint32_t word;

	/* Finds the register by the tree's stride. */
	address = uart_base + ((uint64_t)number << uart_shift);

	/* Makes the access the width the tree asks. */
	if (uart_width == 4U)
		word = *(volatile uint32_t *)(uintptr_t)address;
	else
		word = *(volatile uint8_t *)(uintptr_t)address;

	/* Succeeded: the register's value. */
	return word;
}

/* Writes register number of the UART. */
static void
uart_write(
	uint32_t number,
	uint32_t byte)
{
	uint64_t address;

	/* Finds the register by the tree's stride. */
	address = uart_base + ((uint64_t)number << uart_shift);

	/* Makes the access the width the tree asks. */
	if (uart_width == 4U)
		*(volatile uint32_t *)(uintptr_t)address = byte;
	else
		*(volatile uint8_t *)(uintptr_t)address = (uint8_t)byte;
}

/* Waits for the transmit holding register to empty; returns 0 if it did not in time. */
static int
uart_wait_empty(
	void)
{
	uint64_t deadline;
	uint64_t now;
	uint64_t last;
	uint32_t spins;
	uint32_t status;

	/* Without a clock the wait is a count of reads. */
	if (uart_wait_ticks == 0) {
		/* Reads the status a bounded number of times. */
		for (spins = 0; spins < UART_WAIT_SPINS; spins++) {
			status = uart_read(UART_REGISTER_LSR);
			if ((status & UART_LSR_THRE) != 0)
				return 1;
		}

		/* The transmitter stayed busy. */
		return 0;
	}

	/* With one, polls until the byte's time is up, or the counter stays where it is. */
	last = sbi_timer_now();
	deadline = last + uart_wait_ticks;
	spins = 0;
	for (;;) {
		status = uart_read(UART_REGISTER_LSR);
		if ((status & UART_LSR_THRE) != 0)
			break;

		/* Gives up when the time is up. */
		now = sbi_timer_now();
		if (now >= deadline)
			return 0;

		/* A clock that moves is waited for. */
		if (now != last) {
			last = now;
			spins = 0;
			continue;
		}

		/* One that has stopped is not: the count stands in for it. */
		spins++;
		if (spins >= UART_WAIT_SPINS)
			return 0;
	}

	/* Succeeded: there is room. */
	return 1;
}
