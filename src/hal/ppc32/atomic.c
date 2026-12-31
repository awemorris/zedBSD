/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The 32-bit PowerPC atomic-operation guard.
 */

#include <hal/hal.h>

#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * The serialization region's entry points, declared as the macros of
 * <hal/atomic.h> declare them, so that a definition which drifts from the
 * macros does not compile.
 */
HAL_ATOMIC_ENTER_DECLARE();

/*
 * The compiler's atomic runtime for 64-bit objects (the libatomic interface).
 *
 * The 32-bit PowerPC has no 64-bit reservation, so the compiler turns every
 * 64-bit atomic operation into a call to one of these.  Each does its work
 * inside the region below, whose entry and exit are the only ordering a
 * uniprocessor needs, so the memory order arguments are not looked at.
 *
 * Only the functions the kernel calls are here; a new one is added when the
 * kernel's link names it as undefined.  The C names differ from the names the
 * compiler reserves, and assembler labels give the interface names.
 */
uint64_t hal_atomic_runtime_load_8(const volatile void *object, int order) __asm__("__atomic_load_8");
uint64_t hal_atomic_runtime_fetch_add_8(volatile void *object, uint64_t operand, int order) __asm__("__atomic_fetch_add_8");

/*
 * Takes the guard of the read-modify-write and 64-bit operations.  The
 * port is uniprocessor, so turning interrupts off excludes every other
 * context.
 */
uintptr_t
hal_atomic_enter(
	void)
{
	uintptr_t cookie;
	bool enabled;

	/* Keeps the caller's interrupt state as the cookie. */
	enabled = hal_irq_disable();
	cookie = 0U;
	if (enabled)
		cookie = 1U;
	__asm__ volatile("" ::: "memory");

	/* Succeeded: the saved interrupt state. */
	return cookie;
}

/*
 * Releases the guard and turns interrupts back on when they were on.
 */
void
hal_atomic_leave(
	uintptr_t cookie)
{
	/* Orders the guarded accesses before interrupts can come in. */
	__asm__ volatile("" ::: "memory");
	if (cookie != 0U)
		hal_irq_enable();
}

/*
 * Loads a 64-bit object in one piece.
 */
uint64_t
hal_atomic_runtime_load_8(
	const volatile void *object,
	int order)
{
	uintptr_t cookie;
	uint64_t value;

	UNUSED_PARAMETER(order);

	/* Reads both halves while nothing can change them. */
	cookie = hal_atomic_enter();
	value = *(const volatile uint64_t *)object;
	hal_atomic_leave(cookie);

	/* Reports the value the object held. */
	return value;
}

/*
 * Adds to a 64-bit object.
 */
uint64_t
hal_atomic_runtime_fetch_add_8(
	volatile void *object,
	uint64_t operand,
	int order)
{
	volatile uint64_t *word;
	uintptr_t cookie;
	uint64_t previous;

	UNUSED_PARAMETER(order);

	word = object;

	/* Reads and updates both halves as one operation. */
	cookie = hal_atomic_enter();
	previous = *word;
	*word = previous + operand;
	hal_atomic_leave(cookie);

	/* Reports the value the object held before. */
	return previous;
}
