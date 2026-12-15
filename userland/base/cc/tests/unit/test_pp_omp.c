/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the pragma lines the preprocessor passes to the front end:
 * PRAGMA_BEGIN and PRAGMA_END, the expansion of OpenMP directives and not
 * of loop pragmas, the pragma lines set aside around a macro invocation,
 * -E, .i input, -Wunknown-pragmas and _OPENMP ([OMP52] 3.1 directive
 * format, 3.2 conditional compilation and _OPENMP).
 *
 * The harness opens the source with pp_open_memory and writes the tokens
 * pp_next returns as one string ("<omp" for PRAGMA_BEGIN with its name, ">"
 * for PRAGMA_END); include files go under TMPDIR.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. "#pragma omp parallel num_threads(N)" then "x;" with openmp 0: only "x
 *    ;", no warning.
 * 2. "#define N 4", the same pragma, openmp 1: "<omp parallel num_threads (
 *    4 ) > x ;".
 * 3. "#pragma omp" alone: "<omp > x ;" (no tokens).
 * 4. A pragma line continued with a backslash: one BEGIN...END with 5
 *    tokens.
 * 5. _Pragma("omp barrier") x; in C99: "<omp barrier > x ;", BEGIN at the
 *    place of _Pragma.
 * 6. The same in C89: _Pragma is an identifier, the tokens are unchanged.
 * 7. "#define P _Pragma("omp for")" and "P for (;;) ;": "<omp for > for ( ;
 *    ; ) ;".
 * 8. _Pragma in a macro argument: resolved after the replacement, "<omp
 *    barrier > y ;".
 * 9. A pragma line between a function-like macro name and its "(": set
 *    aside and read after the replacement, "2 + 1 <omp barrier > ;".
 * 10. The same when the name is not followed by "(": the order is kept, "f
 *     <omp barrier > ;".
 * 11. _Pragma inside the expansion of a pragma line: one error "'_Pragma'
 *     cannot appear in a pragma directive", one BEGIN only.
 * 12. An unterminated macro argument list on a pragma line: one error, END
 *     before the next line, no stop.
 * 13. loop_pragmas 1: "#pragma ivdep" and "#pragma GCC unroll N" pass
 *     unexpanded (NO_EXPAND), "GCC diagnostic" is dropped.
 * 14. The same with loop_pragmas 0 and openmp 1: nothing passes.
 * 15. warn_unknown_pragmas 1, openmp 0: foo, omp and STDC lines warn (3),
 *     once does not.
 * 16. The same with the warning off: no warning.
 * 17. An unknown pragma in a system header (-isystem): no warning.
 * 18. A pragma in a skipped #if 0 group is not processed: one BEGIN.
 * 19. A pragma in an included header: "<omp barrier >" with depth 1.
 * 20. _OPENMP with openmp 1 in C89, C99, C17 and C23: 200505.
 * 21. _OPENMP with openmp 0: stays an identifier.
 * 22. _OPENMP with openmp 1 and -U _OPENMP: an identifier.
 * 23. -E with openmp 1: the pragma line written with its expanded tokens,
 *     _Pragma written as a #pragma line (line breaks from the rules of
 *     begins_line).
 * 24. The same input with openmp 0: the line as before (no expansion, one
 *     space where LEADING_SPACE was).
 * 25. -E of loop pragmas with loop_pragmas 1: the lines as before, no
 *     warning.
 * 26. .i round trip: the -E text of the inputs of 2, 5 and 9 read with
 *     preprocessed 1 gives the same kinds and spellings.
 * 27. .i input with a pragma using N: N is not expanded.
 * 28. 1000 random pragma lines from a fixed-seed xorshift under ASan: no
 *     crash, it ends, BEGIN and END pair up and never nest.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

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
	status = check_report("test_pp_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
