/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of worksharing (zomp_ws.h and the __zomp_ws_* entries).
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand:
 *  1. zomp_ws_static_block, zomp_ws_static_chunk, zomp_ws_guided_take against
 *    hand-computed tables, including count 2^64 - 1 with chunk 2^63.
 *  2. Every schedule with counts 0, 1, small, prime and large, chunks 0, 1,
 *    3, above count, teams 1 to 4: every iteration exactly once (marks for
 *    small counts, the union of the intervals for large ones).
 *  3. 20 nowait constructs in a row, each dynamic, guided or a single (the
 *    kinds that make a descriptor; static makes none), so descriptors
 *    are made, freed and reused; single elects one thread each time.
 *  4. Worksharing inside a nested serialized region.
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
	status = check_report("test_zomp_ws");
	return status;
}
