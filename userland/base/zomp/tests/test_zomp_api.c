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
 *  0. The thread team routines outside a region against the defaults;
 *    omp_set_* then omp_get_* (schedule kinds with and without
 *    omp_sched_monotonic, chunk below 1, an unknown kind);
 *    omp_set_nested(0) keeps max-active-levels-var 0; omp_get_nested.
 *  1. Every routine's documented value on the host-only runtime.
 *  2. Device memory routines with valid and invalid device numbers; the
 *    rectangular copy of 1, 2 and 3 dimensions against a hand-made copy.
 *  3. Allocators: predefined ones, omp_init_allocator accepted and refused
 *    traits, alignment, calloc overflow, realloc, the fallbacks; four
 *    threads making and destroying allocators at once while a fifth calls
 *    fork() (the child uses every handle made before).
 *  4. The device ICVs: one thread sets the affinity format, the number of
 *    teams and the teams thread limit over and over while others read
 *    them (whole strings only; no data race under ThreadSanitizer);
 *    omp_display_env still shows the initial values.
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
