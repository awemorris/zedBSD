/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The placement, nesting, branch and atomic form checks of OpenMP
 * constructs.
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
 * Checks the placement and the structured block of a construct.
 *
 * Not written yet: does nothing and returns 0.
 */
int
fe_omp_check(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(omp);

	/* Nothing is checked yet. */
	return 0;
}

/*
 * Checks the branches of a function body against its constructs.
 *
 * Not written yet: does nothing.
 */
void
fe_omp_check_function(
	struct fe_ctx *ctx,
	struct fe_function *function)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(function);

	/* Nothing is checked yet. */
}
