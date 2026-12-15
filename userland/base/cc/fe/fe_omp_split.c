/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The split of combined OpenMP constructs into their leaf constructs.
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
 * Splits a combined construct into its leaves.
 *
 * Not written yet: does nothing and returns 0.
 */
int
fe_omp_split(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(omp);

	/* Nothing is checked yet. */
	return 0;
}
