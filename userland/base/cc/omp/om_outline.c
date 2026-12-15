/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The outlining pass: every OpenMP region becomes a function of its own
 * that the runtime runs on each thread of the team.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * Outlines every region of the module.
 */
int
om_outline_run(
	struct ir_module *m,
	struct om_outline_report *r)
{
	ZC_UNUSED_PARAMETER(m);
	ZC_UNUSED_PARAMETER(r);

	ZC_STUB();
	return -1;
}

/*
 * Initializes an empty report.
 */
void
om_outline_report_init(
	struct om_outline_report *r)
{
	ZC_UNUSED_PARAMETER(r);

	ZC_STUB();
}

/*
 * Frees a report.
 */
void
om_outline_report_free(
	struct om_outline_report *r)
{
	ZC_UNUSED_PARAMETER(r);

	ZC_STUB();
}
