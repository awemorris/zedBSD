/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The front end's test helpers: translation units opened from strings with
 * the tree's libc headers as system headers and diagnostics collected in a
 * memory stream.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/*
 * Opens source with the preprocessor and a lexer only (unit->ctx.lexer): 0, or -1.
 */
int
fe_test_lexer_open(
	struct fe_test_unit *unit,
	const char *target,
	const char *source)
{
	ZC_UNUSED_PARAMETER(unit);
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(source);

	ZC_STUB();
	return -1;
}

/*
 * Opens source with the preprocessor and an initialized context, with fe_test flags: 0, or -1.
 */
int
fe_test_open(
	struct fe_test_unit *unit,
	const char *target,
	const char *source,
	unsigned flags)
{
	ZC_UNUSED_PARAMETER(unit);
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(flags);

	ZC_STUB();
	return -1;
}

/*
 * Parses the whole translation unit: 0, or -1 when errors were reported.
 */
int
fe_test_parse(
	struct fe_test_unit *unit)
{
	ZC_UNUSED_PARAMETER(unit);

	ZC_STUB();
	return -1;
}

/*
 * Returns the body of the file-scope function name after fe_test_parse, or NULL.
 */
const struct fe_stmt *
fe_test_function_body(
	struct fe_test_unit *unit,
	const char *name)
{
	ZC_UNUSED_PARAMETER(unit);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/*
 * Translates the unit into unit->module: 0, or -1.
 */
int
fe_test_compile(
	struct fe_test_unit *unit)
{
	ZC_UNUSED_PARAMETER(unit);

	ZC_STUB();
	return -1;
}

/*
 * Compiles source, verifies the IR and runs main in the interpreter.
 */
int
fe_test_run(
	const char *target,
	const char *source,
	int *exit_status,
	struct zc_buf *output)
{
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(exit_status);
	ZC_UNUSED_PARAMETER(output);

	ZC_STUB();
	return -1;
}

/*
 * Returns the printed type of the visible symbol name (a static buffer).
 */
const char *
fe_test_type_of(
	struct fe_test_unit *unit,
	const char *name)
{
	ZC_UNUSED_PARAMETER(unit);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/*
 * Types "(expression);" inside a function after declarations and writes the printed type of its root and the diagnostics: 0, or -1.
 */
int
fe_test_expr_type(
	const char *target,
	const char *declarations,
	const char *expression,
	struct zc_buf *type_text,
	struct zc_buf *diagnostics)
{
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(declarations);
	ZC_UNUSED_PARAMETER(expression);
	ZC_UNUSED_PARAMETER(type_text);
	ZC_UNUSED_PARAMETER(diagnostics);

	ZC_STUB();
	return -1;
}

/*
 * Returns the number of errors the unit reported.
 */
unsigned long
fe_test_error_count(
	const struct fe_test_unit *unit)
{
	ZC_UNUSED_PARAMETER(unit);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether the unit's diagnostics contain text: 1 or 0.
 */
int
fe_test_diag_contains(
	const struct fe_test_unit *unit,
	const char *text)
{
	ZC_UNUSED_PARAMETER(unit);
	ZC_UNUSED_PARAMETER(text);

	ZC_STUB();
	return 0;
}

/*
 * Frees everything the unit holds.
 */
void
fe_test_close(
	struct fe_test_unit *unit)
{
	ZC_UNUSED_PARAMETER(unit);

	ZC_STUB();
}
