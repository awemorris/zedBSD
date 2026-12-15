/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compiled, never run, by tests/sigqueue-value-cross-check.sh for each
 * user ABI.
 *
 * The compiler folds the whole path on constant values.  When the value
 * that comes out differs from the one that went in, the call to the
 * undefined function remains in the object, and the script finds it with
 * the symbol table.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
 * Lets the compiler see through the copies and fold the whole path.  A
 * freestanding build treats the library names as ordinary calls, which would
 * leave the value unknown at compile time.  The headers above have already
 * declared the library functions, so the names are free to point at the
 * compiler's own for the code that follows.
 */
#define memcpy __builtin_memcpy
#define memset __builtin_memset

#include "sigqueue-value-core.h"

/* Never defined: a reference left in the object means the value was lost. */
extern void sigqueue_value_mismatch(void);

/* Checks an int and a pointer that differ in every byte, then the edges. */
void
sigqueue_value_cross_check(void)
{
	union sigval sent;
	union sigval received;

	/* An int whose four bytes all differ, so a shifted word shows. */
	memset(&sent, 0, sizeof(sent));
	sent.sival_int = 0x11223344;
	received = sigqueue_value_received(sent);
	if (received.sival_int != 0x11223344)
		sigqueue_value_mismatch();

	/* A negative int. */
	memset(&sent, 0, sizeof(sent));
	sent.sival_int = -1;
	received = sigqueue_value_received(sent);
	if (received.sival_int != -1)
		sigqueue_value_mismatch();

	/* A pointer-wide value, with the rest of the union untouched. */
	memset(&sent, 0x5a, sizeof(sent));
	sent.sival_ptr = (void *)(uintptr_t)0x55667788U;
	received = sigqueue_value_received(sent);
	if (received.sival_ptr != (void *)(uintptr_t)0x55667788U)
		sigqueue_value_mismatch();
}
