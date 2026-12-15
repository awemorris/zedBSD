/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the data-sharing decisions (bindings), the clause
 * restrictions, and the references of each construct ([OMP52] 5.1, 5.3,
 * 5.4.1 to 5.4.5, 5.5.5, 5.5.8, 17.2).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. Each rule has an accepted example and an erroneous one with
 * one error of its own.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. A _Thread_local variable read inside parallel is accepted; private(t)
 *    and shared(t) are errors (threadprivate).
 * 2. Variables declared inside the construct (automatic and static) get no
 *    binding.
 * 3. The loop variable in private and lastprivate is accepted, and shared
 *    on parallel for (the parallel leaf); firstprivate and reduction of it
 *    are errors.
 * 4. firstprivate of a const int is accepted; private, lastprivate and
 *    reduction of it and private of a const array are errors.
 * 5. private of an incomplete array: error.
 * 6. private of a variable length array (C99): the not supported error.
 * 7. Reduction types: + on double, & on unsigned, max on double, && on
 *    _Bool accepted; & on double, max on a complex, + on a pointer and a
 *    struct, and an array (not supported) are errors.
 * 8. firstprivate with lastprivate of the same variable is accepted;
 *    private(x) shared(x), private(x, x) and parallel for shared(x)
 *    firstprivate(x) give one error each.
 * 9. Worksharing firstprivate of a variable shared in the enclosing
 *    parallel, and an orphaned one, are accepted; of a private one, and
 *    single firstprivate of a variable declared in the parallel, are
 *    errors.
 * 10. The same for lastprivate.
 * 11. Worksharing reduction of an implicitly shared variable is accepted;
 *     of a private one "must be shared in the enclosing parallel region".
 * 12. parallel for lastprivate(c): no error from the worksharing rule (c is
 *     shared on the parallel leaf).
 * 13. parallel private(a) firstprivate(b) shared(c) reduction(+:d):
 *     bindings PRIVATE, FIRSTPRIVATE, SHARED, REDUCTION (ADD), not
 *     implicit.
 * 14. for firstprivate(x) lastprivate(x) over i: FIRSTLASTPRIVATE for x and
 *     PRIVATE for i (implicit, original the outer i).
 * 15. default(firstprivate) and a use of y: FIRSTPRIVATE, implicit,
 *     original the outer y.
 * 16. After an error in a construct the next statements are parsed as
 *     usual.
 * R1. refs of parallel { a = b; }: a, b.
 * R2. parallel private(a) { a = b; }: b.
 * R3. parallel firstprivate(a) { a++; }: a (the original).
 * R4. A variable declared inside: not in refs.
 * R5. File scope and static variables: not in refs.
 * R6. parallel around for schedule(dynamic, ch): parallel ch, n; for none.
 * R7. parallel around for lastprivate(x) private(y): parallel x, n; for x.
 * R8. Outer parallel private(s), inner parallel reduction(+:s): inner refs
 *     the outer shadow, outer refs none.
 * R9. Outer default(private), inner parallel for lastprivate(x)
 *     schedule(dynamic, ch): the inner outer leaf refs the deferred shadows
 *     of x and ch, the inner leaf x, the outer parallel none.
 * R10. parallel sections over a and b: both leaves a, b.
 * R11. flush(a) inside parallel: a.
 * R12. Inner parallel if(a) num_threads(b): the outer refs a, b; the inner
 *      none.
 * R13. A parameter used inside parallel: the parameter.
 * R14. critical { a = 1; }: a; atomic a++: none.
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
	status = check_report("test_fe_omp_sema");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
