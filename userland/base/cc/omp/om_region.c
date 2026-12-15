/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The beginning and the end of OpenMP regions.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * Begins a region and returns its index.
 */
uint32_t
om_region_begin(
	struct ir_builder *b,
	enum ir_omp_kind kind,
	const struct om_region_options *o)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(o);

	ZC_STUB();
	return 0;
}

/*
 * Ends a region.
 */
void
om_region_end(
	struct ir_builder *b,
	uint32_t region)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(region);

	ZC_STUB();
}
