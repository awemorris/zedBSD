/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The intermediate code as text (ir.h), for the tests and for debugging.
 *
 * The text holds nothing that differs between two runs: no address, no time
 * and nothing from the environment.  A flow's text is a line for its sizes
 * and a line for each block, with its range, its successors and the
 * registers alive at its start and its end.
 */

#include "vm/jit/ir.h"
#include "vm/bytecode.h"

#include <errno.h>

/* The registers of one word of a set. */
#define DUMP_BITS	32U

static int dump_flow_block(const struct vm_jit_flow *flow, uint32_t index, struct wb_buffer *out);
static int dump_set(const struct vm_jit_flow *flow, const uint32_t *set, struct wb_buffer *out);

/*
 * Writes a flow as text.  Returns 0 or the error of a buffer that could not
 * grow.
 */
int
vm_jit_flow_dump(
	const struct vm_jit_flow *flow,
	struct wb_buffer *out)
{
	uint32_t index;
	int error;

	/* The unit's sizes and the passes the sets took. */
	error = wb_buffer_printf(out, "flow length=%u registers=%u blocks=%u reached=%u rounds=%u\n",
				 flow->code->word_count, flow->code->register_count, flow->block_count, flow->order_count, flow->rounds);

	/* Each block in the order of the bytecode. */
	for (index = 0; error == 0 && index < flow->block_count; index++)
		error = dump_flow_block(flow, index, out);
	if (error != 0)
		return error;

	/* Succeeded: the flow is written. */
	return 0;
}

/* Writes one block's line. */
static int
dump_flow_block(
	const struct vm_jit_flow *flow,
	uint32_t index,
	struct wb_buffer *out)
{
	const struct vm_jit_flow_block *block;
	const struct vm_handler *handler;
	const uint32_t *live;
	uint32_t successor;
	int error;

	block = &flow->blocks[index];

	/* The block's range. */
	error = wb_buffer_printf(out, "f%u %u..%u", index, block->start, block->end);

	/* A block nothing reaches has no edges or sets to show. */
	if (error == 0 && block->number == VM_JIT_IR_NONE) {
		error = wb_buffer_append_string(out, " unreached\n");
		if (error != 0)
			return error;
		return 0;
	}

	/* A loop's head, then where it goes. */
	if (error == 0 && (block->flags & VM_JIT_FLOW_LOOP) != 0U)
		error = wb_buffer_append_string(out, " loop");
	if (error == 0)
		error = wb_buffer_append_string(out, " ->");
	for (successor = 0; error == 0 && successor < block->succ_count; successor++)
		error = wb_buffer_printf(out, " f%u", block->succ[successor]);

	/* The registers alive at its start and end. */
	if (error == 0)
		error = wb_buffer_append_string(out, " in ");
	live = &flow->live_in[(size_t)index * flow->words];
	if (error == 0)
		error = dump_set(flow, live, out);
	if (error == 0)
		error = wb_buffer_append_string(out, " out ");
	live = &flow->live_out[(size_t)index * flow->words];
	if (error == 0)
		error = dump_set(flow, live, out);

	/* The handler that takes its throws. */
	if (error == 0 && block->handler != VM_JIT_IR_NONE) {
		handler = &flow->code->handlers[block->handler];
		error = wb_buffer_printf(out, " handler f%u r%u", flow->block_of[handler->handler], handler->exception_register);
	}

	/* The line's end. */
	if (error == 0)
		error = wb_buffer_append_string(out, "\n");
	if (error != 0)
		return error;

	/* Succeeded: the block is written. */
	return 0;
}

/* Writes a set of registers as {r0 r2}. */
static int
dump_set(
	const struct vm_jit_flow *flow,
	const uint32_t *set,
	struct wb_buffer *out)
{
	uint32_t reg;
	uint32_t count;
	uint32_t registers;
	int error;

	/* The registers of the set in rising order, a space between two. */
	error = wb_buffer_append_string(out, "{");
	registers = flow->code->register_count;
	count = 0;
	for (reg = 0; error == 0 && reg < registers; reg++) {
		if ((set[reg / DUMP_BITS] & (1U << (reg % DUMP_BITS))) == 0U)
			continue;
		if (count > 0)
			error = wb_buffer_append_string(out, " ");
		if (error == 0)
			error = wb_buffer_printf(out, "r%u", reg);
		count++;
	}

	/* The set's end. */
	if (error == 0)
		error = wb_buffer_append_string(out, "}");
	if (error != 0)
		return error;

	/* Succeeded: the set is written. */
	return 0;
}
