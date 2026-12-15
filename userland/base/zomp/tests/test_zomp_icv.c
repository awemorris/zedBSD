/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the ICVs and the environment variables (zomp_icv.h),
 * and of the timing routines of <omp.h>.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand:
 *  1. zomp_icv_load with a table lookup: the defaults with nothing set; each
 *    variable of [OMP52] 21 with good values (keywords in any case, blanks)
 *    and every malformed form of the table (empty, sign, overflow, unknown
 *    keyword, list too long, trailing junk): the default stays, the return
 *    value counts it.
 *  2. The order that decides max_active_levels: OMP_MAX_ACTIVE_LEVELS,
 *    then OMP_NESTED, then a list in OMP_NUM_THREADS, then 1 (each pair
 *    and the three together; a malformed one counts as unset).
 *  3. zomp_icv_child: level and active_level by team size, the nthreads list
 *    rule (two or more elements drop the first, one element is kept).
 *  4. omp_get_wtime increases; omp_get_wtick is above 0.
 *  5. zomp_icv_display: the BEGIN and END lines and one line per variable
 *    (OMP_NESTED included).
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
	status = check_report("test_zomp_icv");
	return status;
}
