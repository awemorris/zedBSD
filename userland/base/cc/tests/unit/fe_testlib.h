/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The helpers the front end's unit tests share: one translation unit
 * opened from a string, with the tree's libc headers as system headers and
 * the host's /usr/include never searched, diagnostics collected in memory,
 * and shortcuts to parse, compile, run in the IR interpreter and print
 * types.
 */

#ifndef ZCC_TESTS_UNIT_FE_TESTLIB_H
#define ZCC_TESTS_UNIT_FE_TESTLIB_H

#include "lib/zc.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/* fe_test_open flags. */
#define FE_TEST_SYNTAX_ONLY	1U	/* parse and scope only */
#define FE_TEST_NO_CODEGEN	2U	/* parse, sema, constants, initializers; no IR */
#define FE_TEST_PEDANTIC	4U	/* -pedantic */
#define FE_TEST_NO_BOOL		8U	/* allow_bool = 0 */
#define FE_TEST_WALL		16U	/* -Wall */
#define FE_TEST_FREESTANDING	32U	/* -ffreestanding */
#define FE_TEST_GNU		64U	/* the GNU dialect, as -std=gnu89 */

/*
 * One translation unit opened from a string, for tests.
 */
struct fe_test_unit {
	struct zc_diag diag;
	struct zc_buf diag_text;	/* everything written to diag (a memory stream) */
	struct pp_options pp_options;
	struct pp_state *pp;
	struct fe_options options;
	struct fe_ctx ctx;
	struct ir_module module;
	const struct zc_target *target;
};

/*
 * Opens source with the preprocessor and a lexer only (unit->ctx.lexer):
 * 0, or -1.
 */
int fe_test_lexer_open(struct fe_test_unit *unit, const char *target, const char *source);

/*
 * Opens source with the preprocessor and an initialized context, with
 * fe_test flags: 0, or -1.
 */
int fe_test_open(struct fe_test_unit *unit, const char *target, const char *source, unsigned flags);

/*
 * Parses the whole translation unit: 0, or -1 when errors were reported.
 */
int fe_test_parse(struct fe_test_unit *unit);

/*
 * Returns the body of the file-scope function name after fe_test_parse, or
 * NULL.
 */
const struct fe_stmt *fe_test_function_body(struct fe_test_unit *unit, const char *name);

/*
 * Translates the unit into unit->module: 0, or -1.
 */
int fe_test_compile(struct fe_test_unit *unit);

/*
 * Compiles source, verifies the IR and runs main in the interpreter.
 *
 * *exit_status gets exit_code & 255 and output what the program printed.
 * Returns 0, or -1 unless the run ended with IR_INTERP_EXIT.
 */
int fe_test_run(const char *target, const char *source, int *exit_status, struct zc_buf *output);

/*
 * Returns the printed type of the visible symbol name (a static buffer).
 */
const char *fe_test_type_of(struct fe_test_unit *unit, const char *name);

/*
 * Types "(expression);" inside a function after declarations and writes
 * the printed type of its root and the diagnostics: 0, or -1.
 */
int fe_test_expr_type(const char *target, const char *declarations, const char *expression, struct zc_buf *type_text, struct zc_buf *diagnostics);

/*
 * Returns the number of errors the unit reported.
 */
unsigned long fe_test_error_count(const struct fe_test_unit *unit);

/*
 * Tells whether the unit's diagnostics contain text: 1 or 0.
 */
int fe_test_diag_contains(const struct fe_test_unit *unit, const char *text);

/*
 * Frees everything the unit holds.
 */
void fe_test_close(struct fe_test_unit *unit);

#endif
