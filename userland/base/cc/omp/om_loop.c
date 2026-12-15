/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The worksharing loop (also the shape of sections) and ordered.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * Begins a worksharing loop.
 */
void
om_loop_begin(
	struct ir_builder *b,
	struct om_loop *l,
	const struct om_loop_options *o)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(l);
	ZC_UNUSED_PARAMETER(o);

	ZC_STUB();
}

/*
 * Makes the inner loop header and the body block.
 */
void
om_loop_body(
	struct ir_builder *b,
	struct om_loop *l)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(l);

	ZC_STUB();
}

/*
 * Moves the builder to the latch block.
 */
void
om_loop_latch(
	struct ir_builder *b,
	struct om_loop *l)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(l);

	ZC_STUB();
}

/*
 * Ends a worksharing loop.
 */
void
om_loop_end(
	struct ir_builder *b,
	struct om_loop *l)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(l);

	ZC_STUB();
}

/*
 * Emits the entry of an ordered region.
 */
void
om_ordered_enter(
	struct ir_builder *b,
	struct ir_operand iteration)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(iteration);

	ZC_STUB();
}

/*
 * Emits the exit of an ordered region.
 */
void
om_ordered_exit(
	struct ir_builder *b,
	struct ir_operand iteration)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(iteration);

	ZC_STUB();
}

/*
 * Emits the skip of an ordered region.
 */
void
om_ordered_skip(
	struct ir_builder *b,
	struct ir_operand iteration)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(iteration);

	ZC_STUB();
}
