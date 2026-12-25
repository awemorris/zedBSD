/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The serial console of the loader: characters, strings and numbers, by
 * polling.  The boot ROM has set the speed and the format, and they are left
 * as they are.
 */

#include "mp1.h"

/*
 * The NS16550A registers the console uses, four bytes apart.
 *
 * Values referenced: Lumiere GPU b74b1723 rtl/soc/mp1/uart/mp_uart16550.v
 * (the register map).
 */
#define UART_THR		(MP1_UART_BASE + 0x00UL)
#define UART_LSR		(MP1_UART_BASE + 0x14UL)
#define UART_LSR_THRE		0x20U

/* How long one character waits for room before it is dropped. */
#define UART_ROOM_TICKS		(2ULL * MP1_TICKS_PER_MILLISECOND)

/* The digits of a number in base 16. */
static const char uart_digits[] = "0123456789abcdef";

/*
 * Writes one character.
 *
 * A console that makes no room in time loses the character, so that a broken
 * line cannot stop the boot.
 */
void
mp1_uart_putc(
	char character)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t status;

	/* Waits for room in the transmitter, but not for long. */
	deadline = mp1_time() + UART_ROOM_TICKS;
	for (;;) {
		status = mp1_read32(UART_LSR);
		if ((status & UART_LSR_THRE) != 0U)
			break;
		now = mp1_time();
		if (now >= deadline)
			return;
	}

	mp1_write32(UART_THR, (uint32_t)(uint8_t)character);
}

/*
 * Writes a string, ending each line with a carriage return and a line feed.
 */
void
mp1_uart_puts(
	const char *text)
{
	size_t index;

	/* Sends the characters up to the terminator. */
	for (index = 0; text[index] != '\0'; index++) {
		if (text[index] == '\n')
			mp1_uart_putc('\r');
		mp1_uart_putc(text[index]);
	}
}

/*
 * Writes a number in decimal.
 */
void
mp1_uart_put_decimal(
	uint64_t value)
{
	char digits[20];
	uint32_t count;

	/* Takes the digits from the least significant one up. */
	count = 0;
	do {
		digits[count] = uart_digits[value % 10U];
		value /= 10U;
		count++;
	} while (value != 0U);

	/* Sends them from the most significant one down. */
	while (count != 0U) {
		count--;
		mp1_uart_putc(digits[count]);
	}
}

/*
 * Writes a number as 0x and a fixed count of hexadecimal digits.
 */
void
mp1_uart_put_hex(
	uint64_t value,
	uint32_t digits)
{
	uint32_t index;
	uint32_t shift;

	/* Sends the prefix. */
	mp1_uart_putc('0');
	mp1_uart_putc('x');

	/* Sends the digits from the most significant one down. */
	for (index = digits; index != 0U; index--) {
		shift = (index - 1U) * 4U;
		mp1_uart_putc(uart_digits[(value >> shift) & 15U]);
	}
}
