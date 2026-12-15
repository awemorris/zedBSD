/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the OpenMP entries of statements, block items and external
 * declarations, the directive and clause syntax, the recovery after errors,
 * the construct scopes and shadows, and the implicit binding of
 * default(private), default(firstprivate) and default(none) ([OMP52] 3.1,
 * 4.3, 5.1.1, 5.4.1, 10.1, 11.1, 11.3, 11.5, 10.5, 15.2, 15.3.1, 15.8.4,
 * 15.8.5, 8.2, 17.3).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. The body of f is dumped with fe_stmt_dump and compared with
 * a tree written by hand. A case that a later checking pass turns into an
 * error does not count errors; it only checks that its own diagnostics are
 * absent and the tree. Every accepted case uses input that every later pass
 * accepts too (a canonical loop of int i, the right atomic forms, no nowait
 * on a combined construct, right nesting).
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. "#pragma omp parallel" then "{ g(); }": (omp parallel item (block
 *    ...)), no error.
 * 2. A barrier after an if statement: a separate block item.
 * 3. parallel for after "if (n) { }": the next item is (omp parallel-for
 *    item (for ...)).
 * 4. A barrier before "}": the last item of the inner block.
 * 5. A barrier between the then statement and else: one error "OpenMP
 *    directive cannot appear here".
 * 6. _Pragma("omp barrier") inside an expression (C99): one error, the
 *    same.
 * 7. A barrier after a label (C17): the label's statement is (omp barrier
 *    label -); errors not counted.
 * 8. A barrier as the then statement: (omp barrier substmt -), then the
 *    next item; errors not counted.
 * 9. A barrier as the body of parallel: (omp barrier body -).
 * 10. parallel followed by a declaration (C99): "expected a statement after
 *     the OpenMP directive", the declaration is read.
 * 11. A barrier at the end of the file: "OpenMP directive 'barrier' cannot
 *     appear at file scope".
 * 12. A file that ends inside a body after a barrier: two errors, the
 *     pragma diagnosed once.
 * 13. "barrier nowait" then "x = 1;": one error, x = 1 stays an item.
 * 14. parallel before "}" then another function h: one error, h is
 *     declared.
 * 15. threadprivate(undeclared) at file scope then "int w;": one error (not
 *     supported), w is int.
 * 16. C89: a barrier between declarations: "a declaration after a statement
 *     is not allowed in C90".
 * 17. C89: a parallel construct between declarations: the same error.
 * 18. C89: an unknown directive between declarations: only the unknown
 *     directive error.
 * 19. C23: a label, a barrier and a declaration: the tree of 7 (the
 *     shortcut to a null statement is not taken for an omp pragma); the
 *     same tree in C17.
 * 20. C23: a label before a declaration with no pragma: as before.
 * 21. num_threads(sizeof("ab")): no error, the clause holds the sizeof
 *     expression.
 * 22. Every directive of the supported set alone and with each clause: the
 *     dump of each, no error.
 * 23. Combined constructs with clauses of both leaves, parallel master,
 *     parallel masked filter(1): kind and clause order, no error.
 * 24. Unsupported directives (task, simd, for simd, parallel loop, ordered,
 *     target) and clauses (copyin, collapse, linear, allocate,
 *     schedule(simd: static), lastprivate(conditional: x), reduction(task,
 *     +: x), atomic compare): one error each; the associated statement
 *     stays an ordinary statement.
 * 25. Unknown directive and unknown clause: "unknown OpenMP directive
 *     'foo'", "clause 'foo' cannot appear on directive 'parallel'".
 * 26. Repeated clauses, two atomic clauses, two memory orders, read with
 *     capture, both monotonic and nonmonotonic: one error each.
 * 27. requires inside a function, parallel at file scope, section outside
 *     sections: one error each.
 * 28. num_threads(0), num_threads(-1), num_threads(1.5), schedule(dynamic,
 *     0), schedule(auto, 4), default(foo), proc_bind(x), reduction(foo: x),
 *     if(task: n): one error each.
 * 29. private(nosuch) and private(g) for a function g: "undeclared
 *     identifier 'nosuch'", "'g' is not a variable".
 * 30. critical(lk), critical, critical hint(0), critical(lk) hint(1): no
 *     error (name lk or none); critical hint(1): one error.
 * 31. flush, flush acquire, flush(x, y): no error; flush relaxed, flush
 *     release (x): one error each.
 * 32. atomic with x++ gets (atomic update); atomic update capture gets
 *     (atomic capture).
 * 33. requires atomic_default_mem_order(acq_rel) at file scope, then atomic
 *     read: the clause (mem_order acq_rel implicit) is added, no error.
 * 34. requires given twice with different orders, requires
 *     unified_shared_memory, atomic_default_mem_order(acquire) and
 *     (release): one error each.
 * 35. sections with an undirected first sequence, a section of two
 *     statements and an empty last section: three section statements; the
 *     body of each FE_S_OMP is omp->body.
 * 36. sections followed by a statement that is not "{": "expected '{' after
 *     the sections directive".
 * 37. "section nowait": one error (extra tokens).
 * 38. "barrier )": one error (extra tokens).
 * 39. Commas between clauses: no error.
 * 40. num_threads(NT) with "#define NT 4": the clause holds 4.
 * 41. The inputs of 1 to 4 with openmp 0: the trees as before, no error.
 * 42. A construct scope: "int i;", parallel with "{ int i; i = 1; }", then
 *     "i = 2;": no error and the scope depth is back.
 * 43. num_threads(2, 3), if(n, 1), schedule(dynamic, 2, 3): one error each
 *     ("expected ')'"), the statement is read.
 * 44. reduction(+: a[0:10]): "OpenMP clause 'reduction' with an array
 *     section is not supported".
 * 45. stmt->body equals stmt->omp->body for the trees of 1 and 9; NULL for
 *     a barrier.
 * 46. C99 goto into a block of a parallel construct that declares a
 *     variable length array: the existing "jump into the scope of a
 *     variable length array" error is given; errors not counted.
 * 47. FE_TEST_SYNTAX_ONLY: clauses with expressions and critical hint(1)
 *     give no error.
 * S1. Shadows: parallel for over an outer "int i": the for init uses a
 *     shadow (own holds it) and "i = 5;" after the loop the outer i.
 * S2. for inside parallel over the outer i: the shadow is in the for
 *     construct's own, the parallel's own is empty.
 * S3. parallel private(x): x inside is the shadow, after the construct the
 *     original.
 * S4. firstprivate(x) lastprivate(x): one shadow shared by both items.
 * S5. for with a declaration in its init (C99): own is empty.
 * S6. for private(i) over i: one shadow (the clause's).
 * S7. A _Thread_local loop variable (C11): "the loop iteration variable 't'
 *     cannot be threadprivate", own empty.
 * S8. default(private) and two uses of x: the same deferred shadow, own
 *     holds one, implicit_firstprivate empty.
 * S9. default(firstprivate): own and implicit_firstprivate hold the same
 *     shadow.
 * S10. default(none) and two uses of x: one error.
 * S11. default(none) shared(x): no error, x is the original.
 * S12. default(private) and a file scope variable: "must be listed in a
 *      data-sharing clause".
 * S13. Outer default(firstprivate), inner default(shared): the inner x is
 *      the outer deferred shadow.
 * S14. Outer default(private), inner private(x): the inner shadow's
 *      original is the original x; the outer own is empty.
 * S15. default(private) num_threads(n): n in the clause is the original, n
 *      inside a deferred shadow.
 * S16. Outer default(none), inner firstprivate(x): one error; inner
 *      private(x): none.
 * S17. default(none) and __func__: no error.
 * S18. An undeclared loop variable: only the usual undeclared identifier
 *      error.
 * S19. firstprivate of a const int: the shadow has the same type pointer.
 * S20. default(private) around sections: both uses of x are the parallel's
 *      deferred shadow.
 * S21. parallel for lastprivate(i): one shadow, the for init uses the
 *      item's shadow.
 * S22. original_depth of a body variable: 1 (file scope 0, the parameters
 *      and the body share depth 1).
 * S23. openmp 0 with the inputs of S1, S8 and S10: as before.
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
	status = check_report("test_fe_omp_parse");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
