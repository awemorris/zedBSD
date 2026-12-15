/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The atomic construct.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * Emits one atomic operation.
 */
ir_vreg
om_atomic(
	struct ir_builder *b,
	const struct om_atomic *a)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(a);

	ZC_STUB();
	return 0;
}

/*
 * Begins an atomic operation the front end emits as ordinary code.
 */
void
om_atomic_lock_enter(
	struct ir_builder *b,
	enum ir_memory_order order)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(order);

	ZC_STUB();
}

/*
 * Ends an atomic operation the front end emitted as ordinary code.
 */
void
om_atomic_lock_exit(
	struct ir_builder *b,
	enum ir_memory_order order)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(order);

	ZC_STUB();
}
