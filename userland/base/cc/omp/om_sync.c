/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The synchronization builders: thread number, barrier, flush, single,
 * the end of worksharing, critical and copyprivate.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * Emits the call that gives the thread number.
 */
ir_vreg
om_thread_num(
	struct ir_builder *b)
{
	ZC_UNUSED_PARAMETER(b);

	ZC_STUB();
	return 0;
}

/*
 * Emits a barrier.
 */
void
om_barrier(
	struct ir_builder *b)
{
	ZC_UNUSED_PARAMETER(b);

	ZC_STUB();
}

/*
 * Emits a flush.
 */
void
om_flush(
	struct ir_builder *b)
{
	ZC_UNUSED_PARAMETER(b);

	ZC_STUB();
}

/*
 * Emits the start of a single construct.
 */
ir_vreg
om_single_begin(
	struct ir_builder *b)
{
	ZC_UNUSED_PARAMETER(b);

	ZC_STUB();
	return 0;
}

/*
 * Emits the end of a worksharing construct.
 */
void
om_ws_end(
	struct ir_builder *b,
	int nowait)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(nowait);

	ZC_STUB();
}

/*
 * Emits the entry of a critical construct.
 */
void
om_critical_enter(
	struct ir_builder *b,
	const char *name)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
}

/*
 * Emits the exit of a critical construct.
 */
void
om_critical_exit(
	struct ir_builder *b,
	const char *name)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
}

/*
 * Emits the exchange of copyprivate.
 */
ir_vreg
om_copyprivate(
	struct ir_builder *b,
	struct ir_operand own,
	struct ir_operand executed)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(own);
	ZC_UNUSED_PARAMETER(executed);

	ZC_STUB();
	return 0;
}
