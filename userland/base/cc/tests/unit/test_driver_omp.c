/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the driver's OpenMP options: -fopenmp, -fno-openmp,
 * -Wunknown-pragmas, -Wno-unknown-pragmas, passing them on to the
 * preprocessor, the front end, the module and the link line (-lzomp), and
 * where the outlining pass runs.
 *
 * The driver's functions are tested in process with the OpenMP switch on
 * (CCD_OPENMP_ENABLED defined as 1 before including driver/ccd_run.c); the
 * cc program the runner builds keeps the switch off and is run from outside
 * in case 12. Cases 9 to 12 need the target's sysroot and count as todo
 * without it.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. "-fopenmp a.c", "-fopenmp -fno-openmp a.c", "-fno-openmp -fopenmp
 *    a.c", none: openmp 1, 0, 1, 0.
 * 2. -Wunknown-pragmas, -Wno-unknown-pragmas, -Wall, -Wall
 *    -Wno-unknown-pragmas, -Wall -Wunknown-pragmas, -Wunknown-pragmas
 *    -Wno-unknown-pragmas, none: warn_unknown_pragmas 1, 0, -1, 0, 1, 0,
 *    -1; the preprocessor's value after open_preprocessor 1, 0, 0, 0, 1, 0,
 *    0 (-Wall alone does not warn).
 * 3. Every utility (cc, c89, c99, c11, c17, c23) accepts "-fopenmp a.c".
 * 4. openmp_in_effect with openmp 1 and 0: 1 and 0.
 * 5. open_preprocessor with and without -fopenmp: pp openmp 1 and 0,
 *    loop_pragmas 0.
 * 6. set_module_options: module openmp equals options openmp.
 * 7. In process, -fopenmp -S of a source with no pragma: succeeds without
 *    reaching the outlining pass, output byte for byte the same as without
 *    -fopenmp.
 * 8. module_has_omp: no function, a function with no region, a function
 *    with one region pushed, no region but omp_runtime_used 1: 0, 0, 1, 1.
 * 9. The ld line with -v and an empty libzomp.so and libzomp.a under -L:
 *    libzomp.so just before libc for dynamic and shared links, libzomp.a
 *    before the static group with -static, none with -nodefaultlibs,
 *    -nostdlib or -fno-openmp after -fopenmp.
 * 10. -fopenmp with a sysroot that has no libzomp: nonzero status, "cannot
 *     find -lzomp", no ld line.
 * 11. -fopenmp -nodefaultlibs and -fopenmp -nostdlib with that sysroot: no
 *     "cannot find -lzomp".
 * 12. The cc program with the switch off: with and without -fopenmp, the
 *     same ld line, the same -E output of _OPENMP and the same -S output
 *     and diagnostics of a function holding "#pragma omp parallel" and "{
 *     }".
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"

/*
 * The stages' own functions are tested where they are static, with the
 * OpenMP switch on.
 */
#define CCD_OPENMP_ENABLED 1
#include "driver/ccd_run.c"

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Counts the cases that are not written yet. */
	CHECK_TODO();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_driver_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
