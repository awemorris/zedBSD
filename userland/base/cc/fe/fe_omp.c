/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The OpenMP directives of the C front end: reading a directive and its
 * clauses from a pragma line, the construct's scope and shadows, the
 * implicit binding of names inside constructs, the symbol sets and the
 * dump.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"

/*
 * Tells whether the current token carries an unclaimed OpenMP pragma.
 */
int
fe_omp_pending(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Processes the first unclaimed pragma of the current token at place.
 */
struct fe_stmt *
fe_omp_parse_pragma(
	struct fe_ctx *ctx,
	enum fe_omp_place place)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(place);

	ZC_STUB();
	return NULL;
}

/*
 * Processes the unclaimed pragmas of the EOF token as at file scope.
 */
void
fe_omp_eof_pragmas(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/*
 * Appends the S-expression of a construct.
 */
void
fe_omp_dump(
	const struct fe_omp *omp,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(omp);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Adds a symbol to a set unless it is there.
 */
void
fe_omp_symbols_add(
	struct fe_ctx *ctx,
	struct fe_omp_symbols *set,
	struct fe_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
}

/*
 * Tells whether a set holds a symbol.
 */
int
fe_omp_symbols_has(
	const struct fe_omp_symbols *set,
	const struct fe_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Runs the checking passes over a construct after its statement.
 */
void
fe_omp_finish(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(omp);

	ZC_STUB();
}

/*
 * Declares the shadows of the clause variables and of the loop variable.
 */
void
fe_omp_declare_shadows(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(omp);

	ZC_STUB();
}

/*
 * Binds a looked-up name through the open constructs.
 */
struct fe_symbol *
fe_omp_bind_implicit(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/*
 * Reads the next loop of a collapse nest.
 */
struct fe_stmt *
fe_omp_collapse_body(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}
