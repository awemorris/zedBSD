/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The identity values and the combiners of reductions.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * Stores the identity value of a reduction.
 */
void
om_reduce_init(
	struct ir_builder *b,
	enum om_op op,
	const struct om_type *t,
	struct ir_operand priv)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(t);
	ZC_UNUSED_PARAMETER(priv);

	ZC_STUB();
}

/*
 * Emits the entry of the reduction lock.
 */
void
om_reduce_lock(
	struct ir_builder *b)
{
	ZC_UNUSED_PARAMETER(b);

	ZC_STUB();
}

/*
 * Emits the exit of the reduction lock.
 */
void
om_reduce_unlock(
	struct ir_builder *b)
{
	ZC_UNUSED_PARAMETER(b);

	ZC_STUB();
}

/*
 * Emits the combination of a private copy into the original.
 */
void
om_reduce_combine(
	struct ir_builder *b,
	enum om_op op,
	const struct om_type *t,
	struct ir_operand orig,
	struct ir_operand priv)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(t);
	ZC_UNUSED_PARAMETER(orig);
	ZC_UNUSED_PARAMETER(priv);

	ZC_STUB();
}
