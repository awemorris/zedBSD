/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the polled UARTs' output line in
 * src/drivers/serial/uart-output-lock.h: that a free line is taken and
 * given back, that a held line is waited for a bounded time, and that after
 * a panic began a wait that ran out is remembered and not repeated, while
 * before a panic nothing is remembered.
 *
 * The header is included as it is, with a short wait and a stand-in for the
 * kernel's panic state and for the lock's exchange (which counts the tries).
 * The expected values are worked out by hand from the rules, not taken from
 * what the code answers.
 *
 * Run through tests/uart-output-lock-host-test.sh; the last line is
 * "PASS" or "FAIL".
 */

#include <stdio.h>

/* The kernel's panic interface is a stand-in. */
#define KERN_DRIVERS_KAPI_PANIC_H
static int panic_began;
static int
kern_panic_started(void)
{
	return panic_began;
}

#define UART_OUTPUT_LOCK_SPINS	1000U
static unsigned tries;
#define UART_OUTPUT_LOCK_EXCHANGE(lock)	\
	(tries++, __atomic_exchange_n((lock), 1U, __ATOMIC_ACQUIRE))

#include "../src/drivers/serial/uart-output-lock.h"

static int failures;
static int checks;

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

/* Gives a scenario a new line and flag. */
static void
reset(
	unsigned *lock,
	unsigned *flag,
	int panic,
	unsigned held)
{
	*lock = held;
	*flag = 0U;
	panic_began = panic;
	tries = 0U;
}

int
main(void)
{
	unsigned lock;
	unsigned flag;
	bool owned;

	/* U1: a free line is taken and given back. */
	reset(&lock, &flag, 0, 0U);
	owned = uart_output_lock_take(&lock, &flag);
	expect(owned, "U1: a free line is taken");
	expect(lock == 1U, "U1: and held");
	expect(tries == 1U, "U1: at the first try");
	uart_output_lock_give(&lock, owned);
	expect(lock == 0U, "U1: given back, the line is free");

	/* U2: a held line without a panic is waited for every time and nothing is remembered. */
	reset(&lock, &flag, 0, 1U);
	owned = uart_output_lock_take(&lock, &flag);
	expect(!owned, "U2: a held line is not taken");
	expect(tries == 1000U, "U2: 1000 tries");
	expect(flag == 0U, "U2: nothing remembered without a panic");
	tries = 0U;
	owned = uart_output_lock_take(&lock, &flag);
	expect(!owned && tries == 1000U, "U2: the second wait is as long");
	uart_output_lock_give(&lock, owned);
	expect(lock == 1U, "U2: giving without owning leaves the holder's line");

	/* U3: a held line after a panic: the first wait runs out and is remembered, the next does not wait. */
	reset(&lock, &flag, 1, 1U);
	owned = uart_output_lock_take(&lock, &flag);
	expect(!owned && tries == 1000U, "U3: the first wait is 1000 tries");
	expect(flag == 1U, "U3: remembered");
	tries = 0U;
	owned = uart_output_lock_take(&lock, &flag);
	expect(!owned, "U3: the second take fails");
	expect(tries == 0U, "U3: and does not try");

	/* U4: a panic and a free line: taken, nothing remembered. */
	reset(&lock, &flag, 1, 0U);
	owned = uart_output_lock_take(&lock, &flag);
	expect(owned && tries == 1U, "U4: taken at the first try");
	expect(flag == 0U, "U4: nothing remembered");
	uart_output_lock_give(&lock, owned);
	expect(lock == 0U, "U4: given back");

	/* U5: a remembered failure never tries, even for a free line. */
	reset(&lock, &flag, 1, 0U);
	flag = 1U;
	owned = uart_output_lock_take(&lock, &flag);
	expect(!owned, "U5: not taken");
	expect(tries == 0U, "U5: no try");
	expect(lock == 0U, "U5: the free line is left alone");

	/* U6: the failure of a wait before a panic is not remembered by one after it. */
	reset(&lock, &flag, 0, 1U);
	owned = uart_output_lock_take(&lock, &flag);
	panic_began = 1;
	tries = 0U;
	owned = uart_output_lock_take(&lock, &flag);
	expect(!owned && tries == 1000U, "U6: the wait after the panic began is full");
	expect(flag == 1U, "U6: and remembered");

	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
