/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The translation of OpenMP constructs to IR with the om_* builders.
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
#include "omp/om.h"

/*
 * Generates the IR of an OpenMP construct.
 */
int
fe_omp_irgen(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return -1;
}
