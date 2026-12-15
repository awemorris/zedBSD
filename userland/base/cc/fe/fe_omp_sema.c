/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The data-sharing attributes of OpenMP constructs and the restrictions
 * of their clauses.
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
 * Decides the data-sharing attributes and checks the clauses.
 *
 * Not written yet: does nothing and returns 0.
 */
int
fe_omp_sema(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(omp);

	/* Nothing is checked yet. */
	return 0;
}
