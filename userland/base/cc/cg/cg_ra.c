/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Linear scan register allocation with spilling.
 *
 * Instructions are numbered, every virtual register gets one live interval
 * over those positions, and the intervals are scanned in order of their
 * start; physical registers a calling convention fixes are fixed ranges
 * that intervals must avoid.  When no register is free, the interval that
 * ends last is spilled to a slot and its uses are rewritten to reload
 * through the class's two scratch registers.  Copies between registers that
 * end up equal are removed only for instructions the target marks as
 * copies.
 *
 * Procedure referenced: [LSRA] section 2, the linear scan algorithm.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/*
 * One range of positions where a register is live: start and end.
 */
struct ra_range;

/*
 * The live interval of one virtual register: the register and its class,
 * start and end, the assigned physical register or spill slot, the hint,
 * and whether it was spilled.
 */
struct ra_interval;

/*
 * The fixed ranges of one physical register (sorted ranges), where no
 * interval may take it.
 */
struct ra_fixed;

/*
 * The state of one allocation: the function, the target, the liveness, the
 * instruction positions, the intervals, the fixed ranges, the active list
 * and the diagnostics.  It lives for one cg_allocate call.
 */
struct ra_state;

ZC_STUB_STATIC static void number_positions(struct ra_state *state);
ZC_STUB_STATIC static void build_intervals(struct ra_state *state);
ZC_STUB_STATIC static void build_fixed_ranges(struct ra_state *state);
ZC_STUB_STATIC static void collect_hints(struct ra_state *state);
ZC_STUB_STATIC static void sort_intervals(struct ra_interval **items, size_t count);
ZC_STUB_STATIC static void linear_scan(struct ra_state *state, unsigned reg_class);
ZC_STUB_STATIC static void expire_old(struct ra_state *state, struct ra_interval *current);
ZC_STUB_STATIC static int preg_free_for(struct ra_state *state, cg_reg preg, const struct ra_interval *interval);
ZC_STUB_STATIC static cg_reg choose_preg(struct ra_state *state, const struct ra_interval *interval);
ZC_STUB_STATIC static void spill_at(struct ra_state *state, struct ra_interval *current);
ZC_STUB_STATIC static int fixed_overlaps(const struct ra_fixed *fixed, uint32_t start, uint32_t end);
ZC_STUB_STATIC static void rewrite(struct ra_state *state);
ZC_STUB_STATIC static int rewrite_inst(struct ra_state *state, struct cg_block *block, uint32_t *position);
ZC_STUB_STATIC static void record_callee_saved(struct ra_state *state);
ZC_STUB_STATIC static void remove_identity_copies(struct ra_state *state);

/*
 * 0, or -1.
 */
int
cg_allocate(
	struct cg_func *func,
	const struct cg_target_ops *ops,
	int optimize,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(optimize);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Numbers every instruction position in block order. */
ZC_STUB_STATIC static void
number_positions(
	struct ra_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
}

/* Builds the live interval of every virtual register. */
ZC_STUB_STATIC static void
build_intervals(
	struct ra_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
}

/* Builds the ranges where each physical register is fixed by an instruction. */
ZC_STUB_STATIC static void
build_fixed_ranges(
	struct ra_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
}

/* Records the copy partners of intervals as allocation hints. */
ZC_STUB_STATIC static void
collect_hints(
	struct ra_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
}

/* Stable merge sort by (start, vreg) */
ZC_STUB_STATIC static void
sort_intervals(
	struct ra_interval **items,
	size_t count)
{
	ZC_UNUSED_PARAMETER(items);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
}

/* Allocates the intervals of one register class in start order. */
ZC_STUB_STATIC static void
linear_scan(
	struct ra_state *state,
	unsigned reg_class)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(reg_class);

	ZC_STUB();
}

/* Retires the active intervals that end before the current one starts. */
ZC_STUB_STATIC static void
expire_old(
	struct ra_state *state,
	struct ra_interval *current)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(current);

	ZC_STUB();
}

/* Tells whether a physical register is free for the whole interval. */
ZC_STUB_STATIC static int
preg_free_for(
	struct ra_state *state,
	cg_reg preg,
	const struct ra_interval *interval)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(preg);
	ZC_UNUSED_PARAMETER(interval);

	ZC_STUB();
	return 0;
}

/* Chooses a free physical register for an interval, preferring its hint. */
ZC_STUB_STATIC static cg_reg
choose_preg(
	struct ra_state *state,
	const struct ra_interval *interval)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(interval);

	ZC_STUB();
	return 0;
}

/* Spills the current interval or the active one that ends last. */
ZC_STUB_STATIC static void
spill_at(
	struct ra_state *state,
	struct ra_interval *current)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(current);

	ZC_STUB();
}

/* Tells whether a fixed range overlaps start..end. */
ZC_STUB_STATIC static int
fixed_overlaps(
	const struct ra_fixed *fixed,
	uint32_t start,
	uint32_t end)
{
	ZC_UNUSED_PARAMETER(fixed);
	ZC_UNUSED_PARAMETER(start);
	ZC_UNUSED_PARAMETER(end);

	ZC_STUB();
	return 0;
}

/* Rewrites every instruction to physical registers and inserts the spill code. */
ZC_STUB_STATIC static void
rewrite(
	struct ra_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
}

/* Rewrites one instruction, with reloads before and stores after it. */
ZC_STUB_STATIC static int
rewrite_inst(
	struct ra_state *state,
	struct cg_block *block,
	uint32_t *position)
{
	ZC_UNUSED_PARAMETER(state);
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(position);

	ZC_STUB();
	return 0;
}

/* Records the callee-saved registers the allocation used. */
ZC_STUB_STATIC static void
record_callee_saved(
	struct ra_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
}

/* Removes copies whose source and destination became one register. */
ZC_STUB_STATIC static void
remove_identity_copies(
	struct ra_state *state)
{
	ZC_UNUSED_PARAMETER(state);

	ZC_STUB();
}
