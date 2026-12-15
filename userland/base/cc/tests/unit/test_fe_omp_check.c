/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the placement, nesting, branch, va_start, order(concurrent)
 * and atomic checks ([OMP52] 3.1, 4.3, 4.3.1.3, 10.3, 15.8.4, 17.1).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. Each case fixes the number of errors and checks part of the
 * message.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. A barrier as the then statement: 1 (stand-alone directive).
 * 2. A barrier after a label in C17 and in C23: 1 each.
 * 3. A flush as a while body: 1.
 * 4. A barrier as a block item and as the body of parallel: 0.
 * 5. single inside for: 1.
 * 6. barrier inside parallel for: 1.
 * 7. barrier inside critical: 1.
 * 8. for inside masked: 1.
 * 9. masked inside for: 1.
 * 10. single inside a section: 1.
 * 11. single inside a parallel inside for: 0.
 * 12. critical(a) in critical(a), critical in critical, critical(b) in
 *     critical(a): 1, 1, 0.
 * 13. return inside parallel: 1.
 * 14. break and continue leaving parallel: 1 each.
 * 15. break and continue of loops and a switch inside parallel: 0.
 * 16. break of the loop of for: 1.
 * 17. continue of that loop and break of an inner loop: 0.
 * 18. A case label of an enclosing switch inside parallel: 1.
 * 19. A switch of its own inside parallel: 0.
 * 20. goto into parallel: 1.
 * 21. goto out of parallel: 1.
 * 22. goto inside parallel: 0.
 * 23. goto between two sections: 1.
 * 24. va_start inside parallel: 1.
 * 25. va_start before parallel, va_arg inside: 0.
 * 26. omp_get_thread_num() inside for order(concurrent): 1.
 * 27. Every accepted atomic form for int, double and int pointer x: 0.
 * 28. Atomic form errors: read of a non-lvalue, write of x++, update
 *     without x, update whose expression uses x, capture of another
 *     variable, read of a struct: 1 each.
 * 29. atomic read release and atomic write acquire: 1 each.
 * 30. requires atomic_default_mem_order(acq_rel) then atomic read and
 *     write: 0.
 * 31. Compare forms: 1 each (not supported).
 * 32. return inside an inner construct: 1 (not repeated by the outer).
 * 33. openmp 0 with the inputs of 13, 20 and 24: as before.
 * 34. return inside a section: 1.
 * 35. A case label of an enclosing switch inside a section: 1.
 * 36. break and continue leaving sections from a section: 1 each.
 * 37. break of a loop inside a section: 0.
 * 38. Capture with a write (v = x = 5, { v = x; x = 5; }, { x = y; v = x;
 *     }): 1 each "OpenMP atomic capture with a write is not supported".
 * 39. Capture with an update (v = x = x + 1, { v = x; x = x * 2; }, { x +=
 *     2; v = x; }): 0.
 * 40. atomic on a bit-field and on a _BitInt (C23): 1 each.
 * 41. atomic on long double and _Complex double, read into a bit-field v:
 *     0.
 * 42. va_start in single inside parallel: 1 (found through the parent
 *     chain).
 * 43. omp_get_thread_num() in parallel inside for order(concurrent): 1.
 * 44. critical, atomic and single inside for order(concurrent): 1 each.
 * 45. barrier inside for order(concurrent), masked inside parallel for
 *     order(concurrent): 1 each.
 * 46. parallel and parallel for inside for order(concurrent): 0.
 * 47. single inside parallel inside for order(concurrent): 1.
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
	status = check_report("test_fe_omp_check");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
