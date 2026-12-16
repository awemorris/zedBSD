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
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/* The schedule bits that may be set in the options (ORDERED comes from the ordered flag). */
#define LOOP_SCHED_ALLOWED \
	(OM_SCHED_KIND_MASK | OM_SCHED_MONOTONIC | OM_SCHED_NONMONOTONIC)

/* Static functions. */
static void loop_check_operand(const struct ir_builder *b, struct ir_operand value);
static void loop_check_options(const struct ir_builder *b, const struct om_loop_options *o);
static void loop_check_state(int ok);
static void loop_emit_last_or(struct ir_builder *b, const struct om_loop *l, struct ir_operand value);

/*
 * Checks that an operand is an I64 register or an immediate.
 *
 * Anything else is a front end that broke the rules of the builder.
 */
static void
loop_check_operand(
	const struct ir_builder *b,
	struct ir_operand value)
{
	/* An immediate is fine as it is. */
	if (value.kind == IR_OPD_IMM)
		return;

	/* A register must hold an I64. */
	if (value.kind == IR_OPD_VREG && value.u.vreg != 0 &&
	    value.u.vreg <= b->func->vreg_count &&
	    ir_vreg_type(b->func, value.u.vreg) == IR_I64)
		return;

	zc_internal_error(__FILE__, __LINE__, "OpenMP loop description is malformed");
}

/*
 * Checks the description of a loop.
 *
 * The front end reports the mistakes of the user first, so a schedule
 * outside the values of the runtime, a modifier combination that is not
 * allowed or an operand of another type is an internal error.
 *
 * Procedure referenced: [OMP52] 11.5.3 (the schedule kinds and the
 * monotonic and nonmonotonic modifiers, which exclude each other).
 */
static void
loop_check_options(
	const struct ir_builder *b,
	const struct om_loop_options *o)
{
	uint32_t kind;

	/* A description is needed. */
	if (o == NULL)
		zc_internal_error(__FILE__, __LINE__, "OpenMP loop description is malformed");

	/* The kind is one of the five, and no other bit is set (ORDERED is added from the flag). */
	kind = o->schedule & OM_SCHED_KIND_MASK;
	if (kind < OM_SCHED_STATIC || kind > OM_SCHED_RUNTIME)
		zc_internal_error(__FILE__, __LINE__, "OpenMP loop description is malformed");

	if ((o->schedule & ~LOOP_SCHED_ALLOWED) != 0)
		zc_internal_error(__FILE__, __LINE__, "OpenMP loop description is malformed");

	/* The two modifiers exclude each other. */
	if ((o->schedule & OM_SCHED_MONOTONIC) != 0 && (o->schedule & OM_SCHED_NONMONOTONIC) != 0)
		zc_internal_error(__FILE__, __LINE__, "OpenMP loop description is malformed");

	/* The count and the chunk size are 64-bit values. */
	loop_check_operand(b, o->count);
	loop_check_operand(b, o->chunk);
}

/*
 * Checks a condition on the state of a loop between the builders.
 *
 * A builder called in the wrong order is an internal error.
 */
static void
loop_check_state(
	int ok)
{
	if (!ok)
		zc_internal_error(__FILE__, __LINE__, "OpenMP loop builders called out of order");
}

/*
 * Emits last = last | value, where value is an I32 register of 0 or 1.
 *
 * The builder is at the block the update belongs to.
 */
static void
loop_emit_last_or(
	struct ir_builder *b,
	const struct om_loop *l,
	struct ir_operand value)
{
	ir_vreg address;
	ir_vreg old;
	ir_vreg merged;

	/* Loads the mark, sets it with or (the mark is 0 or 1, so it stays so) and stores it back. */
	address = ir_emit_slotaddr(b, l->last);
	old = ir_emit_load(b, IR_I32, ir_opd_vreg(address), 0, 4, 0);
	merged = ir_emit_binary(b, IR_OR, IR_I32, ir_opd_vreg(old), value);
	ir_emit_store(b, IR_I32, ir_opd_vreg(address), 0, ir_opd_vreg(merged), 4, 0);
}

/*
 * Begins a worksharing loop.
 *
 * Fills l and leaves the builder in the chunk block, where l->begin is the
 * first logical iteration of the chunk the runtime gave.
 *
 * Procedure referenced: [OMP52] 11.5 (worksharing-loop), 5.4.5 (lastprivate:
 * the last iteration, and the encountering thread with no iteration).
 */
void
om_loop_begin(
	struct ir_builder *b,
	struct om_loop *l,
	const struct om_loop_options *o)
{
	struct ir_operand args[3];
	struct ir_block *chunk;
	ir_vreg address;
	ir_vreg begin_address;
	ir_vreg end_address;
	ir_vreg more;

	/* The builder has a block, and the description follows the rules. */
	om_builder_ready(b);
	loop_check_options(b, o);

	/* The state starts empty and keeps the count. */
	memset(l, 0, sizeof(*l));
	l->count = o->count;

	/* The slots in a fixed order; the mark's address never escapes, so it can be promoted. */
	l->begin_slot = ir_slot_new(b->func, 8, 8, NULL);
	l->end_slot = ir_slot_new(b->func, 8, 8, NULL);
	l->last = ir_slot_new(b->func, 4, 4, NULL);
	ir_slot_at(b->func, l->last)->address_taken = 0;

	/* The mark is 0 until a chunk ends at the count. */
	address = ir_emit_slotaddr(b, l->last);
	ir_emit_store(b, IR_I32, ir_opd_vreg(address), 0, ir_opd_imm(0), 4, 0);

	/* The runtime is told the count, the schedule (with ordered) and the chunk size. */
	args[0] = o->count;
	args[1] = ir_opd_imm(o->schedule | (o->ordered ? OM_SCHED_ORDERED : 0));
	args[2] = o->chunk;
	om_rt_call(b, OM_RT_WS_LOOP, args, 3);

	/* The blocks in a fixed order, and the jump to the dispatch. */
	l->dispatch_block = ir_block_new(b->func);
	chunk = ir_block_new(b->func);
	l->done_block = ir_block_new(b->func);
	ir_emit_br(b, l->dispatch_block);

	/* The dispatch asks the runtime for the next chunk and ends the loop when there is none. */
	ir_builder_set_block(b, l->dispatch_block);
	begin_address = ir_emit_slotaddr(b, l->begin_slot);
	end_address = ir_emit_slotaddr(b, l->end_slot);
	args[0] = ir_opd_vreg(begin_address);
	args[1] = ir_opd_vreg(end_address);
	more = om_rt_call(b, OM_RT_WS_NEXT, args, 2);
	ir_emit_cbr(b, ir_opd_vreg(more), chunk, l->done_block);

	/* The chunk block reads where the chunk begins and is left to the front end. */
	ir_builder_set_block(b, chunk);
	address = ir_emit_slotaddr(b, l->begin_slot);
	l->begin = ir_emit_load(b, IR_I64, ir_opd_vreg(address), 0, 8, 0);
}

/*
 * Makes the inner loop header and the body block.
 *
 * Puts the builder in the body, where l->index is the logical iteration.
 */
void
om_loop_body(
	struct ir_builder *b,
	struct om_loop *l)
{
	struct ir_block *body;
	struct ir_operand end;
	ir_vreg address;
	ir_vreg less;

	/* The loop has begun and its body is not made yet. */
	om_builder_ready(b);
	loop_check_state(l->dispatch_block != NULL && l->header_block == NULL);

	/* The end of the chunk is read once, here in the chunk block, which dominates the header. */
	address = ir_emit_slotaddr(b, l->end_slot);
	end = ir_opd_vreg(ir_emit_load(b, IR_I64, ir_opd_vreg(address), 0, 8, 0));

	/* The index starts at the chunk's first iteration. */
	l->index = ir_emit_copy(b, IR_I64, ir_opd_vreg(l->begin));

	/* The blocks in a fixed order, and the jump to the header. */
	l->header_block = ir_block_new(b->func);
	body = ir_block_new(b->func);
	l->latch_block = ir_block_new(b->func);
	l->chunk_end_block = ir_block_new(b->func);
	ir_emit_br(b, l->header_block);

	/* The header runs the body while the index is below the end of the chunk. */
	ir_builder_set_block(b, l->header_block);
	less = ir_emit_compare(b, IR_ICMP, IR_ULT, IR_I64, ir_opd_vreg(l->index), end);
	ir_emit_cbr(b, ir_opd_vreg(less), body, l->chunk_end_block);

	/* The front end writes the body. */
	ir_builder_set_block(b, body);
}

/*
 * Moves the builder to the latch block.
 *
 * The current block, if it is still open, branches to the latch.
 */
void
om_loop_latch(
	struct ir_builder *b,
	struct om_loop *l)
{
	/* The body has been made. */
	om_builder_ready(b);
	loop_check_state(l->latch_block != NULL);

	/* The body falls into the latch, and the front end writes its step there. */
	ir_emit_br(b, l->latch_block);
	ir_builder_set_block(b, l->latch_block);
}

/*
 * Ends a worksharing loop.
 *
 * Closes the inner loop, makes the chunk end and the done block, and leaves
 * the builder in the done block.
 *
 * Procedure referenced: [OMP52] 11.5 (worksharing-loop), 5.4.5 (lastprivate:
 * the last iteration, and the encountering thread with no iteration).
 */
void
om_loop_end(
	struct ir_builder *b,
	struct om_loop *l)
{
	struct ir_inst *inst;
	struct ir_operand end_is_count;
	ir_vreg address;
	ir_vreg end;
	ir_vreg thread;
	ir_vreg is_zero;
	ir_vreg count_zero;

	/* The body has been made. */
	om_builder_ready(b);
	loop_check_state(l->header_block != NULL);

	/* The latch end: index = index + 1 into the same register, and back to the header. */
	inst = ir_emit(b, IR_ADD, IR_I64);
	inst->result = l->index;
	inst->a[0] = ir_opd_vreg(l->index);
	inst->a[1] = ir_opd_imm(1);
	ir_emit_br(b, l->header_block);

	/* The chunk end: the mark is set when the chunk ended at the count, then the next chunk is asked for. */
	ir_builder_set_block(b, l->chunk_end_block);
	address = ir_emit_slotaddr(b, l->end_slot);
	end = ir_emit_load(b, IR_I64, ir_opd_vreg(address), 0, 8, 0);
	end_is_count = ir_opd_vreg(ir_emit_compare(b, IR_ICMP, IR_EQ, IR_I64, ir_opd_vreg(end), l->count));
	loop_emit_last_or(b, l, end_is_count);
	ir_emit_br(b, l->dispatch_block);

	/* The done block: with no iteration the mark is set in thread 0 only. */
	ir_builder_set_block(b, l->done_block);
	if (l->count.kind == IR_OPD_IMM) {
		/* A constant count of 0 needs the thread test, any other count needs nothing. */
		if (l->count.u.imm == 0) {
			thread = om_thread_num(b);
			is_zero = ir_emit_compare(b, IR_ICMP, IR_EQ, IR_I32, ir_opd_vreg(thread), ir_opd_imm(0));
			loop_emit_last_or(b, l, ir_opd_vreg(is_zero));
		}
	} else {
		/* A count known at run time: the count is 0 and this is thread 0. */
		count_zero = ir_emit_compare(b, IR_ICMP, IR_EQ, IR_I64, l->count, ir_opd_imm(0));
		thread = om_thread_num(b);
		is_zero = ir_emit_compare(b, IR_ICMP, IR_EQ, IR_I32, ir_opd_vreg(thread), ir_opd_imm(0));
		loop_emit_last_or(b, l, ir_opd_vreg(ir_emit_binary(b, IR_AND, IR_I32, ir_opd_vreg(is_zero), ir_opd_vreg(count_zero))));
	}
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
