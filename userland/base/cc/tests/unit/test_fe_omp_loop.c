/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the canonical loop check, the iteration count and the loop
 * variable's value ([OMP52] 4.4.1, printed pages 85 to 90; 4.4.2, printed
 * page 91).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. The count expression from fe_omp_loop_count and the value
 * expression from fe_omp_loop_value are evaluated with fe_const_eval and
 * compared with hand computations on i386, ppc32 (ILP32) and x86_64 (LP64).
 * Each loop that ends is also run as a plain program with fe_test_run
 * (printing the count and the last value with %lu and %ld), and must agree.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. i = 0; i < 10; i++: 10 iterations, value after the last 10.
 * 2. i <= 10: 11, 11.
 * 3. i < 10; i += 3: 4 ((10 - 1) / 3 + 1), 12.
 * 4. i <= 9; i += 3: 4 (9 / 3 + 1), 12.
 * 5. i = 10; i > 0; i -= 3: 4, -2.
 * 6. i = 10; i > 0; i += -3: 4, -2.
 * 7. i = 10; i != 0; i--: 10, 0.
 * 8. i = 0; i != 10; ++i: 10, 10.
 * 9. unsigned u = 10; u > 0; u -= 2: 5, 0.
 * 10. u = 0xFFFFFFF0u; u != 0x10u; u++: 32 (distance 0x20 in UW), 0x10.
 * 11. i = 5; i < 5 and i = 5; i > 5: 0, 5.
 * 12. long i = -1; i < (unsigned)3u: ILP32 0 (C is unsigned long), LP64 4
 *     (C is long); values -1 and 3.
 * 13. long i = 0; i < (unsigned)5u: 5, 5.
 * 14. int i = 0; i < 5ul: 5 (W unsigned int), 5.
 * 15. int i = -2; i < 3ul: 0 (C unsigned long), -2.
 * 16. int i from INT_MIN to INT_MAX: 4294967295; not run.
 * 17. signed char c = 0; c < 100; c += 7: 15, 105.
 * 18. unsigned char uc = 250; uc != 4; uc++: 10 (distance in UW), 4.
 * 18b. signed char c = 100; c > -50; c -= 7: 22, -54.
 * 18c. signed char c = 100; c > 0; c += -7: 15, -5.
 * 18d. unsigned short us = 65530; us != 4; us++: 10, 4.
 * 19. long long ll = 0; ll < 10; ll += 4: 3, 12.
 * 20. i = i + 2 and i = 2 + i: 5, 10.
 * 21. i = 10; i > 0; i = i - 5: 2, 0.
 * 22. 10 > i and 10 >= i: 10 and 11.
 * 23. The types of 12: ILP32 C, W and UW unsigned long; LP64 C long, W
 *     long, UW unsigned long.
 * 24. The types of 14: C unsigned long, W and UW unsigned int on all
 *     targets.
 * 25. A step of 0 at run time: the divisor becomes 1, count 10, no division
 *     by zero.
 * E1. for followed by while: "must be followed by a for loop".
 * E2. No init or an init that is not an assignment: "the init of a
 *     canonical loop".
 * E3. An explicit cast on the loop variable in the test: "the test of a
 *     canonical loop".
 * E4. No increment, *=, var * 2, another variable: "the increment of a
 *     canonical loop".
 * E5. An increment away from the bound or 0: "toward the bound".
 * E6. != with a step of 2: "with '!='".
 * E7. double, pointer to an incomplete type, _Bool and enum loop variables:
 *     their errors.
 * E8. Pointer bound of another type: "must point to the same type".
 * E9. parallel for followed by a block: "must be followed by a for loop".
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"
#include "tests/unit/fe_testlib.h"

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
	status = check_report("test_fe_omp_loop");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
