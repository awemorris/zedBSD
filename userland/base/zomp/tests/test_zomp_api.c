/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the <omp.h> routines of devices, affinity, teams, tasking, pause,
 * interoperability, memory management, tool control and display.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand:
 *  1. Every routine's documented value on the host-only runtime.
 *  2. Device memory routines with valid and invalid device numbers; the
 *    rectangular copy of 1, 2 and 3 dimensions against a hand-made copy.
 *  3. Allocators: predefined ones, omp_init_allocator accepted and refused
 *    traits, alignment, calloc overflow, realloc, the fallbacks.
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include "../omp.h"
#include "../zomp.h"
#include "../zomp_icv.h"
#include "../zomp_test.h"
#include "../zomp_thr.h"

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Stops the program if a case hangs. */
	check_watchdog(60);

	/* Counts the cases that are not written yet. */
	CHECK_TODO();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_api");
	return status;
}
