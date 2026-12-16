/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The private i386 contract for giving up the atomic-operation guard.
 */

#ifndef HAL_I386_ATOMIC_GUARD_H
#define HAL_I386_ATOMIC_GUARD_H

/*
 * Gives up the atomic-operation guard when the calling CPU holds it, and
 * leaves it alone otherwise.  Called with interrupts disabled, only on a
 * path that never returns to the code it interrupted.  A uniprocessor
 * build takes no guard, so there it does nothing.
 */
#if defined(HAL_CPU_UP)
static inline void
i386_atomic_guard_abandon(
	void)
{
	/* A uniprocessor build has no guard to give up. */
}
#else
void i386_atomic_guard_abandon(void);
#endif

#endif
