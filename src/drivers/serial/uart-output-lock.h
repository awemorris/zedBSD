/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The output line's lock of a polled UART, for the serial drivers.
 *
 * Taking it waits a bounded time for another processor to let go.  A holder
 * that never does (one stopped on a fatal error) must not cost every byte of
 * a panic's report that whole time, so once the wait has run out after a
 * panic began, the driver remembers it and tries no more: the bytes go out
 * without the line from then on.  Before a panic the wait is the same for
 * every byte, and nothing is remembered.
 *
 * Each driver keeps one remembered flag of its own, a static, since after a
 * panic its ports need not be told apart.
 */

#ifndef DRIVERS_SERIAL_UART_OUTPUT_LOCK_H
#define DRIVERS_SERIAL_UART_OUTPUT_LOCK_H

#include <stdbool.h>

#include <drivers/kapi/panic.h>

/* How many times the line is tried before the wait gives up. */
#ifndef UART_OUTPUT_LOCK_SPINS
#define UART_OUTPUT_LOCK_SPINS		1000000U
#endif

/* Sets the lock and returns what it held; a test replaces it to count the tries. */
#ifndef UART_OUTPUT_LOCK_EXCHANGE
#define UART_OUTPUT_LOCK_EXCHANGE(lock)	\
	__atomic_exchange_n((lock), 1U, __ATOMIC_ACQUIRE)
#endif

/*
 * Takes the line from the other processors, for a bounded time.
 *
 * lock: the port's output lock.
 * fatal_lockless: the driver's flag; nonzero once a wait ran out after a
 * panic began.
 *
 * Returns whether this processor holds the line now; the caller passes it
 * to uart_output_lock_give().  A false answer means the byte goes out
 * without the line.
 */
static inline bool
uart_output_lock_take(
	unsigned *lock,
	unsigned *fatal_lockless)
{
	unsigned spins;

	/* After a panic's wait ran out, no more is waited. */
	if (__atomic_load_n(fatal_lockless, __ATOMIC_RELAXED) != 0U)
		return false;

	/* Waits a bounded time for the line. */
	for (spins = 0; spins < UART_OUTPUT_LOCK_SPINS; spins++) {
		/* Stops once this processor holds the line. */
		if (UART_OUTPUT_LOCK_EXCHANGE(lock) == 0U)
			return true;
	}

	/* Remembers the failure only once a panic has begun; it never ends. */
	if (kern_panic_started() != 0)
		__atomic_store_n(fatal_lockless, 1U, __ATOMIC_RELAXED);

	/* Failed: the line is not held. */
	return false;
}

/*
 * Lets the other processors have the line, when it was taken.
 *
 * lock: the port's output lock.
 * owned: what uart_output_lock_take() returned.
 */
static inline void
uart_output_lock_give(
	unsigned *lock,
	bool owned)
{
	/* Lets the other processors at the line. */
	if (owned)
		__atomic_store_n(lock, 0U, __ATOMIC_RELEASE);
}

#endif
