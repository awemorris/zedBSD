/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the token source with pragma lines: struct fe_pragma
 * attached to the next ordinary token (EOF included), lookahead that does
 * not change it, the diagnostics of fe_advance, fe_skip_token and
 * fe_pragma_claim, and the pp token array source of fe_lexer_push_array and
 * fe_lexer_pop ([OMP52] 3.1).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. The arrays pushed are the tokens of a real pragma line of
 * the source, claimed before the push.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. "#pragma omp parallel" then "x;": x carries one pragma (FE_PRAGMA_OMP,
 *    name omp, one token parallel, loc on line 1, end_loc at parallel); ";"
 *    carries none.
 * 2. Two pragma lines before x: two pragmas in source order.
 * 3. A pragma after the last declaration: attached to EOF; peeks past EOF
 *    give EOF.
 * 4. "#pragma omp" alone: tokens NULL, token_count 0.
 * 5. A loop pragma between two string literals: one token "ab" (bytes a, b,
 *    0) carrying the pragma, then ")".
 * 6. The input of 1 peeked to distance 3 first: attached the same way.
 * 7. Reading the input of 1 with fe_advance only: one error "OpenMP
 *    directive cannot appear here" at the pragma line.
 * 8. The same with "#pragma ivdep" (loop pragmas on, openmp off): one
 *    warning "pragma ignored here", no error.
 * 9. The input of 7 read with fe_skip_token: no diagnostic, pragmas_claimed
 *    grows by 1.
 * 10. fe_pragma_claim before fe_advance: no diagnostic.
 * 11. Array "n + 1" pushed after peeking 4 tokens: n, +, 1, then FE_T_EOF
 *     at end_loc and EOF again; after the pop the ring is a b c d, then e
 *     and ";".
 * 12. Array "sizeof ( \"ab\" )": sizeof, (, "ab", ), FE_T_EOF (the ")"
 *     pending after the string is not lost).
 * 13. An array pushed while the pp END is pending at EOF: barrier, then
 *     FE_T_EOF; after the pop EOF again and the EOF token's pragma
 *     unchanged.
 * 14. An array of 0 tokens: the first read is FE_T_EOF.
 * 15. openmp 0: no pragma attached, no diagnostic (as before).
 * 16. A pragma using a macro: the tokens are the expanded ones.
 * 17. A stray character after a pragma line: the stray diagnostic, and the
 *     pragma is attached to the next token.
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
	status = check_report("test_fe_omp_tok");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
