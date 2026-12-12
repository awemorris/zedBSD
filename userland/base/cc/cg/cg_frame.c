/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Frame helpers the targets' frame layouts share: slot offsets in a
 * deterministic order (larger alignment first, then index) and the
 * rewriting of slot operands to frame-register addresses.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

ZC_STUB_STATIC static void order_slots(const struct cg_func *func, uint32_t *order);

/*
 * Offsets upward from start; returns the end.
 */
uint64_t
cg_frame_assign(
	struct cg_func *func,
	uint64_t start,
	unsigned *max_align)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(start);
	ZC_UNUSED_PARAMETER(max_align);

	ZC_STUB();
	return 0;
}

/*
 * Rewrites every slot memory operand to frame_reg + slot offset + bias + displacement.
 */
void
cg_frame_resolve_slots(
	struct cg_func *func,
	cg_reg frame_reg,
	int64_t bias)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(frame_reg);
	ZC_UNUSED_PARAMETER(bias);

	ZC_STUB();
}

/*
 * Rounds value up to a multiple of align (a power of two).
 */
uint64_t
cg_align_up(
	uint64_t value,
	uint64_t align)
{
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return 0;
}

/* Insertion sort by (align desc, index) */
ZC_STUB_STATIC static void
order_slots(
	const struct cg_func *func,
	uint32_t *order)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(order);

	ZC_STUB();
}
