/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canonical loops of OpenMP loop constructs: the form check, the
 * iteration count and the value of the loop variable.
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
 * Checks the canonical loop of a loop construct and fills its description.
 *
 * Not written yet: does nothing and returns 0.
 */
int
fe_omp_loop_check(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(omp);

	/* Nothing is checked yet. */
	return 0;
}

/*
 * Builds the expression of the iteration count.
 */
struct fe_expr *
fe_omp_loop_count(
	struct fe_ctx *ctx,
	const struct fe_omp_loop *loop,
	struct fe_expr *lbv,
	struct fe_expr *ubv,
	struct fe_expr *stv)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(loop);
	ZC_UNUSED_PARAMETER(lbv);
	ZC_UNUSED_PARAMETER(ubv);
	ZC_UNUSED_PARAMETER(stv);

	ZC_STUB();
	return NULL;
}

/*
 * Builds the expression of the loop variable at a logical iteration.
 */
struct fe_expr *
fe_omp_loop_value(
	struct fe_ctx *ctx,
	const struct fe_omp_loop *loop,
	struct fe_expr *lbv,
	struct fe_expr *stv,
	struct fe_expr *index)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(loop);
	ZC_UNUSED_PARAMETER(lbv);
	ZC_UNUSED_PARAMETER(stv);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}
