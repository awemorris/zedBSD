/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic the UART drivers share for the console's line.
 *
 * A UART's speed is its input clock divided by a divisor, and the divisor
 * is an integer, so a speed asked for is only ever approximated.  Each
 * UART's function here finds the divisor nearest the speed and refuses one
 * whose speed is too far off, and the reverse function tells what speed a
 * divisor read back from the hardware gives.  Nothing here touches
 * hardware.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/serial/uart-line.h>

#include <uapi/errno.h>
#include <uapi/termios.h>

/*
 * The widest divisors the registers hold: a 16550's latch and a PL011's
 * integer part are 16 bits, and a Cadence UART's generator is 16 bits.
 */
#define UART_LINE_DIVISOR_MAX		65535ULL

/*
 * The range of a Cadence UART's divider register.
 *
 * Values referenced: Linux 7.2 drivers/tty/serial/xilinx_uartps.c (the
 * baud rate divider register holds 4 to 255).
 */
#define UART_LINE_CDNS_DIVIDER_MIN	4U
#define UART_LINE_CDNS_DIVIDER_MAX	255U

/* How many bits the integer part of a PL011 divisor is shifted left of its fraction. */
#define UART_LINE_PL011_FRACTION_BITS	6U

/*
 * The cycles a 16550 spends on one bit, and the bit times of one
 * character on the wire: a start bit, eight data bits, a parity bit and a
 * stop bit, with one more for a second stop bit.
 */
#define UART_LINE_16550_OVERSAMPLE	16ULL
#define UART_LINE_CHARACTER_BITS	11ULL

/*
 * The characters a drain allows for besides the ones in the FIFO: the one
 * in the shift register and one more that was written as it was read.
 */
#define UART_LINE_DRAIN_EXTRA		2U

/*
 * The speeds the terminal interface names, which a line's speed is
 * matched against.  B0 is not one: it asks for a hangup, not a speed.
 */
static const uint32_t uart_line_named_speeds[] = {
	B50,
	B75,
	B110,
	B134,
	B150,
	B200,
	B300,
	B600,
	B1200,
	B1800,
	B2400,
	B4800,
	B9600,
	B19200,
	B38400,
	B57600,
	B115200,
	B230400
};

static int speed_within_tolerance(uint64_t speed, uint64_t baud);

/*
 * Names a speed by the terminal interface's speed it is within the
 * tolerance of.
 */
uint32_t
drv_uart_named_baud(
	uint64_t actual)
{
	size_t index;
	int within;

	/* Looks for the named speed that actual is close enough to. */
	for (index = 0;
	     index < sizeof(uart_line_named_speeds) / sizeof(uart_line_named_speeds[0]);
	     index++) {
		/* Takes the first speed actual is within the tolerance of. */
		within = speed_within_tolerance(actual, uart_line_named_speeds[index]);
		if (within)
			return uart_line_named_speeds[index];
	}

	/* No name is near enough, or the speed is not known. */
	return 0;
}

/*
 * Works out how long a transmitter takes to send what it holds.
 */
unsigned
drv_uart_drain_milliseconds(
	uint32_t baud,
	unsigned depth)
{
	uint64_t bits;
	uint64_t milliseconds;
	uint64_t speed;

	/* A speed that is not known is taken to be the default. */
	speed = baud;
	if (speed == 0)
		speed = DRV_UART_BAUD_DEFAULT;

	/* Counts the bit times of the characters, rounding up the time they take. */
	bits = ((uint64_t)depth + UART_LINE_DRAIN_EXTRA) * UART_LINE_CHARACTER_BITS;
	milliseconds = (bits * 1000ULL + speed - 1ULL) / speed;

	/* A transmitter always gets at least a millisecond. */
	if (milliseconds < 1ULL)
		milliseconds = 1ULL;

	/* Succeeded: the time the drain waits at most. */
	return (unsigned)milliseconds;
}

/*
 * Finds the 16550 divisor nearest a speed.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/serial_core.c
 * (uart_get_divisor rounds the input clock over sixteen times the speed
 * to the nearest integer).
 */
uint32_t
drv_uart_16550_divisor(
	uint32_t clock_hz,
	uint32_t baud)
{
	uint64_t divisor;
	uint64_t speed;
	int within;

	/* A clock or a speed that is not known has no divisor. */
	if (clock_hz == 0 || baud == 0)
		return 0;

	/* Rounds the clock over sixteen times the speed to the nearest integer. */
	divisor = ((uint64_t)clock_hz + UART_LINE_16550_OVERSAMPLE / 2ULL * baud) /
	    (UART_LINE_16550_OVERSAMPLE * baud);

	/* The latch holds 16 bits and zero stops the baud generator. */
	if (divisor < 1ULL || divisor > UART_LINE_DIVISOR_MAX)
		return 0;

	/* Refuses a divisor whose speed is too far from the one asked for. */
	speed = drv_uart_16550_baud(clock_hz, (uint32_t)divisor);
	within = speed_within_tolerance(speed, baud);
	if (!within)
		return 0;

	/* Succeeded: the divisor latch value. */
	return (uint32_t)divisor;
}

/*
 * Works out the speed a 16550 divisor gives.
 */
uint64_t
drv_uart_16550_baud(
	uint32_t clock_hz,
	uint32_t divisor)
{
	/* A zero divisor gives no speed. */
	if (divisor == 0)
		return 0;

	/* Succeeded: the clock over sixteen cycles a bit times the divisor. */
	return (uint64_t)clock_hz / (UART_LINE_16550_OVERSAMPLE * divisor);
}

/*
 * Finds the PL011 divisor nearest a speed.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/amba-pl011.c
 * (pl011_set_termios rounds four times the clock over the speed to the
 * nearest integer, its low six bits the fraction register and the rest
 * the integer register).
 */
uint32_t
drv_uart_pl011_divisor(
	uint32_t clock_hz,
	uint32_t baud)
{
	uint64_t quotient;
	uint64_t speed;
	uint64_t integer;
	int within;

	/* A clock or a speed that is not known has no divisor. */
	if (clock_hz == 0 || baud == 0)
		return 0;

	/* Rounds four times the clock over the speed to the nearest integer. */
	quotient = (4ULL * clock_hz + baud / 2ULL) / baud;

	/* The integer register holds 16 bits and zero is no divisor. */
	integer = quotient >> UART_LINE_PL011_FRACTION_BITS;
	if (integer < 1ULL || integer > UART_LINE_DIVISOR_MAX)
		return 0;

	/* Refuses a divisor whose speed is too far from the one asked for. */
	speed = drv_uart_pl011_baud(clock_hz, (uint32_t)quotient);
	within = speed_within_tolerance(speed, baud);
	if (!within)
		return 0;

	/* Succeeded: the integer part shifted left of the fraction. */
	return (uint32_t)quotient;
}

/*
 * Works out the speed a PL011 divisor gives.
 */
uint64_t
drv_uart_pl011_baud(
	uint32_t clock_hz,
	uint32_t divisor)
{
	/* A zero divisor gives no speed. */
	if (divisor == 0)
		return 0;

	/* Succeeded: four times the clock over the divisor. */
	return 4ULL * clock_hz / divisor;
}

/*
 * Finds the Cadence generator value and divider nearest a speed.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/xilinx_uartps.c
 * (cdns_uart_calc_baud_divs tries each divider, rounds the clock over the
 * speed times the divider plus one, and keeps the pair with the least
 * error).
 */
int
drv_uart_cdns_divisors(
	uint32_t clock_hz,
	uint32_t baud,
	uint32_t *generator,
	uint32_t *divider)
{
	uint64_t denominator;
	uint64_t candidate;
	uint64_t speed;
	uint64_t product;
	uint64_t best_product;
	uint64_t error;
	uint64_t best_error;
	uint32_t best_generator;
	uint32_t best_divider;
	uint32_t trial;
	int found;
	int within;

	/* Refuses a missing result. */
	if (generator == NULL || divider == NULL)
		return EINVAL;

	/* A clock or a speed that is not known has no divisors. */
	if (clock_hz == 0 || baud == 0)
		return ERANGE;

	/* Tries each divider and keeps the pair whose speed is nearest. */
	found = 0;
	best_error = 0;
	best_product = 1;
	best_generator = 0;
	best_divider = 0;
	for (trial = UART_LINE_CDNS_DIVIDER_MIN;
	     trial <= UART_LINE_CDNS_DIVIDER_MAX;
	     trial++) {
		/* Rounds the clock over the speed times the divider plus one. */
		denominator = (uint64_t)baud * ((uint64_t)trial + 1ULL);
		candidate = ((uint64_t)clock_hz + denominator / 2ULL) / denominator;

		/* Skips a generator value the register cannot hold. */
		if (candidate < 1ULL || candidate > UART_LINE_DIVISOR_MAX)
			continue;

		/*
		 * Measures how far the pair's speed is from the one asked for as
		 * the clock's distance from the speed times the divisor product.
		 * The speed's error is that distance over the product, so two
		 * pairs are compared by cross multiplication, without a division
		 * that would round the speeds.
		 */
		product = candidate * (trial + 1ULL);
		if ((uint64_t)clock_hz > (uint64_t)baud * product) {
			error = (uint64_t)clock_hz - (uint64_t)baud * product;
		} else {
			error = (uint64_t)baud * product - (uint64_t)clock_hz;
		}

		/* Keeps the pair nearest so far; the smaller divider wins a tie. */
		if (!found || error * best_product < best_error * product) {
			found = 1;
			best_error = error;
			best_product = product;
			best_generator = (uint32_t)candidate;
			best_divider = trial;
		}
	}

	/* No divider gives a generator value the register holds. */
	if (!found)
		return ERANGE;

	/* Refuses a pair whose speed is too far from the one asked for. */
	speed = drv_uart_cdns_baud(clock_hz, best_generator, best_divider);
	within = speed_within_tolerance(speed, baud);
	if (!within)
		return ERANGE;

	/* Succeeded: the nearest pair. */
	*generator = best_generator;
	*divider = best_divider;
	return 0;
}

/*
 * Works out the speed a Cadence generator value and divider give.
 */
uint64_t
drv_uart_cdns_baud(
	uint32_t clock_hz,
	uint32_t generator,
	uint32_t divider)
{
	/* A zero generator value gives no speed. */
	if (generator == 0)
		return 0;

	/* Succeeded: the clock over the generator value times the divider plus one. */
	return (uint64_t)clock_hz / ((uint64_t)generator * ((uint64_t)divider + 1ULL));
}

/* Reports whether a speed is within the tolerance of the one asked for. */
static int
speed_within_tolerance(
	uint64_t speed,
	uint64_t baud)
{
	uint64_t difference;

	/* A speed that is not known is never near. */
	if (speed == 0 || baud == 0)
		return 0;

	/* Measures how far apart the two speeds are. */
	if (speed > baud) {
		difference = speed - baud;
	} else {
		difference = baud - speed;
	}

	/* Refuses a speed more than the tolerance away. */
	if (difference * 100ULL > (uint64_t)DRV_UART_BAUD_TOLERANCE_PERCENT * baud)
		return 0;

	/* Succeeded: the speed is near enough. */
	return 1;
}
